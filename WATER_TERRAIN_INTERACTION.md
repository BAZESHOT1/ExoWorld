# Water <-> Terrain Interaction (Stage 3)

Agent A5 workstream. This document describes how the voxel terrain engine informs the water engine
(`UExoWaterSubsystem`, Stage 3) about chunk streaming and terrain edits, and how baseline hydrology
wetness is fed into terrain shading through mesh `UV2`.

Owned files:
- `Source/ExoWorld/World/ExoChunkSubsystem.h` / `.cpp` (water hooks only)
- `Source/ExoWorld/Voxel/ExoMeshTypes.h` (`FExoMeshSection::UV2`, `FExoMeshBuildStats::WetnessMs`)
- `Source/ExoWorld/Voxel/ExoChunkMesher.cpp` (UV2 emission, skirt copy, wetness timing)
- `Source/ExoWorld/Voxel/ExoChunkMeshComponent.cpp` (passes `Section.UV2` to the PMC)
- `WATER_TERRAIN_INTERACTION.md`

Contracts consumed (not owned here): `Water/ExoHydrology.h` (`GetBaselineWetness`,
`GetBaselineSurfaceZ`), `Water/ExoWaterSimulation.h` (`OnChunkReady`, `OnChunkUnloading`,
`OnTerrainEdited`, `OnTerrainEditedAuthoritative`).

## 1. Chunk streaming hooks (terrain -> water)

All hooks go through `UExoChunkSubsystem`; the water subsystem is looked up with
`GetWorld()->GetSubsystem<UExoWaterSubsystem>()` and guarded with `IsWorldInitialized()`.

| Terrain event | Location in `ExoChunkSubsystem.cpp` | Water call |
|---|---|---|
| Chunk mesh/data applied (async generation result, LOD remesh, synchronous `RebuildChunkNow`) | `ApplyJobResult` -> `NotifyWaterReadyForChunk(Record)` | `Water->OnChunkReady(Record.Coord)` once per chunk load |
| Prime area applied synchronously during `InitializeAuthoritative` | `PrimeArea` -> `ApplyJobResult` -> `NotifyWaterReadyForChunk` | `OnChunkReady` immediately if water is initialised, otherwise deferred (see below) |
| Chunk streamed out | `RemoveUndesiredChunks` | `Water->OnChunkUnloading(Record.Coord)` |
| Authoritative dig or collapse op (`ApplyDigOp`, called by the Manager for player digs and for each collapse op) | end of `ApplyDigOp`, inside `if (bChanged)` | `Water->OnTerrainEditedAuthoritative({Op})` on the server; `Water->OnTerrainEdited({Op})` on a non-authoritative local apply |
| Remote op batch on clients (`ApplyRemoteBatch`) | end of `ApplyRemoteBatch`, inside `if (bAny && Ops.Num() > 0)` | `Water->OnTerrainEdited(Ops)` with the whole applied batch |

Details:

- `FChunkRecord::bWaterNotified` (one flag per loaded chunk) guarantees `OnChunkReady` fires exactly
  once per chunk apply even when `VegData` is missing or the vegetation subsystem is not initialised.
  `ApplyJobResult` triggers it on the first ready apply; subsequent remeshes of the same record are
  no-ops. Water still receives later `OnTerrainEdited` notifications after a remesh, so no re-apply is
  needed on LOD changes.
- **Ordering vs. water init.** The intended Manager order (Agent A7) is: chunk subsystem
  `InitializeWorld` -> water subsystem `InitializeWorld` -> `PrimeArea`. If the water world is not
  initialised yet when a chunk is applied (defensive path for init-order changes or late clients),
  `NotifyWaterReadyForChunk` sets `bHasPendingWaterNotify`; `Tick()` (and the end of `PrimeArea`)
  flushes `OnChunkReady` for every ready record without `bWaterNotified` as soon as
  `Water->IsWorldInitialized()` becomes true. Nothing is lost when water init lags.
- **Edit order.** In `ApplyDigOp` the terrain chunks are updated (`ApplyDigOpInternal` ->
  `FExoVoxelOps::ApplyDigOp`), remeshed synchronously (`RebuildChunkNow`), instability markers and the
  vegetation authoritative hook run first, and only then is water notified. In `ApplyRemoteBatch`
  all ops are applied first, every touched chunk is remeshed once, and then water gets the full batch
  in a single `OnTerrainEdited(Ops)` call.
- **No full-world recompute.** The water subsystem is told *which* chunk or *which* ops changed; it
  re-reads solids from loaded terrain (via the chunk subsystem sampler / its own solid probe) and
  baseline hydrology only for the 1 m water cells in the affected chunk/op bounds. Cells whose
  supporting solid was removed (excavated cells, tunnel bores, cave ceilings) become open and water
  floods/settles into them through the normal 3D cell graph; cells whose solids were added (e.g. a
  collapse filling a basin) displace water to neighbours.
- **3D cells / caves / tunnels.** Because water cells are a full 3D lattice (`Water/ExoWaterTypes.h`),
  a dig through a hillside or cave roof simply opens the affected 3D cells; water above drains down
  into new cells. There is no 2D heightmap assumption in the terrain hook: `OnTerrainEdited` handles
  the bounding volume of each op.
- **Dams / barriers.** Terrain edits are separate from barriers. Dams are created with
  `UExoWaterSubsystem::AddBarrier` / `RemoveBarrier` (ray/sphere placement, persisted in the water
  chunk deltas as `FExoWaterBarrierRecord`) and rendered/used by the water subsystem; a player-facing
  building system is Stage 4. Digging underneath/through a barrier cell is handled by water's cell
  solid/barrier logic on the next `OnTerrainEdited` pass.
- **Vegetation flooding (Agent H).** The vegetation subsystem is also notified from the same hub
  (`Veg->OnChunkReady` / `Veg->OnChunkUnloading` / `Veg->OnTerrainEditedAuthoritative` unchanged).
  Flooding of plants is implemented by Agent H in `ExoVegetationSubsystem` using
  `UExoWaterSubsystem::GetColumnSurface`; this workstream does not touch vegetation code.

## 2. UV2 wetness contract (hydrology -> material)

`FExoMeshSection::UV2` is a per-vertex `FVector2D` added to `FExoMeshSection` and cleared in
`Reset()`. Contract shared with `M_ExoMaster` (Agent G, `Scripts/import_assets.py`):

```
UV2.x = Wetness         0..1   baseline hydrology wetness (water body + capillary fringe)
UV2.y = SubmergedDepth  0..1   clamp((BaselineSurfaceZ - VertexZ) / 100 cm, 0, 1)
```

- **Who gets it.** Only `Soil`, `Sand`, `Stone` vertex materials get hydrology values. Ores/metals
  (Iron, Copper, Gold, Silver, Uranium, Cobalt, Philonite) and any other material write
  `UV2 = (0, 0)`. `UsesWetnessShading()` in `ExoChunkMesher.cpp` is the single predicate.
- **Computation** (in `FExoChunkMesher::BuildWithStride`, inside `GetOrAddSectionVertex` for each emitted
  vertex, so LOD 0..3 and all remesh paths are covered):
  - `Wetness = clamp(ExoHydrology::GetBaselineWetness(Data.WorldSeed, X, Y, Z), 0, 1)`
    (non-finite -> 0).
  - `SurfaceZ = ExoHydrology::GetBaselineSurfaceZ(Data.WorldSeed, X, Y)` (cached per 1 m hydrology
    column `(floor(X/100), floor(Y/100))` in a local `TMap` per mesh build because surface, wall and
    cave vertices in a column share the same free surface). `SurfaceZ <= -1e8` (the `-1e9` "no water
    body" sentinel) yields `SubmergedDepth = 0`; otherwise
    `SubmergedDepth = clamp((SurfaceZ - Z) / 100.0f, 0, 1)`.
  - `Data.WorldSeed` is valid for all generated chunks and rebuild snapshots: Stage 2.5 populates
    `FExoChunkData::WorldSeed` in `FExoWorldGenerator::GenerateChunk` and copies preserve it.
  - Both hydrology functions are pure deterministic functions of `(seed, position)` with a
    thread-safe hydrology tile cache, so evaluating them in background chunk jobs is safe and
    produces identical values at chunk seams/ghost vertices.
- **Skirts / extruded vertices.** `AddExtrudedVertex` (LOD > 0 skirts) copies `UV2` from the source
  vertex exactly like `UV0`/`UV1`, so cracks show a continuous wet bank edge. There are no other
  vertex emission paths that duplicate vertices.
- **UV0/UV1 untouched.** UV0 (chunk-space material UV) and UV1 (Green, Dry from `ExoTurf`) are
  unchanged; UV2 is written alongside them.
- **Pipeline.** `UExoChunkMeshComponent::ApplyMesh` now calls
  `CreateMeshSection_LinearColor(..., UV0=Section.UV0, UV1=Section.UV1, UV2=Section.UV2,
  UV3=EmptyUVs, Colors, Tangents, false, false)` (verified against UE 5.9
  `ProceduralMeshComponent.h`). The PMC tolerates empty/short arrays, so materials or tests that
  produce sections without UV2 still work (missing values read as 0).
- **Material (Agent G).** `M_ExoMaster` reads `TextureCoordinate(2).R` for wet darkening/roughness
  and `.G` for submerged depth (or the subset it chooses). Because the data is static per vertex,
  `M_ExoMaster` applies wet shading wherever UV2 > 0; the live waterline (rising/falling dynamic
  water, flowing rivers) is rendered by A4's water surface actor, including edge foam.

### Baseline vs dynamic limitations

- UV2 describes **baseline hydrology** only (rivers/lakes/waterfalls as generated by
  `ExoHydrology`), not live simulation state. Dynamic water level changes (dams, floods, drained
  lakes, player-placed water) do **not** update terrain wetness until the chunk is re-meshed (digging
  already re-meshes synchronously via `RebuildChunkNow`; LOD changes re-mesh through the job queue).
- Digging changes geometry and triggers a synchronous remesh of the touched chunk, which recomputes
  UV2 for the new vertices from the same baseline hydrology (e.g. a fresh cut bank gets its baseline
  wetness). If A3's hydrology also carves beds during generation, those carved banks are already
  reflected in the baseline wetness of generated chunks.
- Live water surface visuals, underwater fog/post-process, physics queries and vegetation flooding
  read `UExoWaterSubsystem` queries (`QueryWaterAt`, `GetColumnSurface`, `IsUnderwater`, …), not UV2.
- A debug/benchmark console variable `exo.Water.UV2Wetness` (default 1) disables the UV2 hydrology
  lookups and writes `(0, 0)` when set to 0.

## 3. Performance

- The hydrology lookups run only for non-ore solid vertices (`Soil`/`Sand`/`Stone`); ores/metals skip
  them entirely.
- `GetBaselineSurfaceZ` is cached per 1 m column inside each `BuildWithStride` call, so columns with
  multiple vertices (walls, caves, overhangs) issue one lookup. `GetBaselineWetness` is evaluated per
  wet vertex (it varies with Z through the capillary fringe). Both rely on A3's thread-safe hydrology
  tile cache (one tile = 256 m, computed once per tile per process).
- Timing is instrumented: `FExoMeshBuildStats::WetnessMs` / `WetnessVertices` accumulate the cost of
  the UV2 block (including the two `FPlatformTime::Seconds()` calls around it, so the true cost is
  slightly lower), `FExoChunkJobResult::WetnessMs` carries it to the chunk subsystem, and `PrimeArea`
  logs `UV2 wetness <ms> ms / <verts> verts` together with the chunk mesh ms. At `LogExoVoxel
  Verbose` (`-LogCmds="LogExoVoxel Verbose"`) the mesher logs one line per built mesh:
  `Mesh UV2 wetness: stride S, <queried>/<total> verts queried, <wet> wet, <ms> ms of <ms> total meshing`.
- Measured on the default seed (headless self-test, Editor Development build): see section 5 below.

## 4. Testing

- `ExoSelfTest` (headless commandlet) covers chunk generation, meshing, digging/persistence and is
  the regression gate: `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4
  -nosplash -stdout -FullStdOutLogOutput` must finish with exit code 0 and the same check count as
  before this workstream.
- `FExoMeshSection::UV2` has the same length as `Vertices` for every non-empty section (filled in
  `GetOrAddSectionVertex` and copied in `AddExtrudedVertex`).
- Runtime features for manual verification in game: water shading near rivers/lakes (wet darkening
  and roughness change following UV2), digging a channel next to a river (water floods into the new
  cells via `OnTerrainEditedAuthoritative`), leaving the area and returning (chunks unload/reload
  while water deltas persist), and a second player client seeing dug terrain and water react
  (`ApplyRemoteBatch` -> `OnTerrainEdited`).

## 5. Measured results (this workstream)

Environment: Editor Development build (UBT + `UE_SDKS_ROOT=D:\BuildTools`), UE 5.9,
`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout
-FullStdOutLogOutput`, run 2026-12-28 after ExoWaterSimulation.cpp / ExoHydrology.cpp landed.

- **Self-test: exit code 0, `=== Self-test finished: 72 checks, 0 failures ===`** (includes A3's
  hydrology checks: rivers/streams near spawn, baseline fill/wetness sanity, carved channels, spawn
  avoidance, determinism/cache eviction; all pass).
- **Mesh timing (from the verbose UV2 log of the self-test chunk):**
  - LOD 0 chunk (4,538 tris, 2,494 verts): all 2,494 verts queried (all Soil/Sand/Stone), **479 wet**
    (UV2.x or UV2.y > 0); UV2 wetness **0.43 ms of 2.69 ms total meshing (~16%)**.
  - LOD 1 chunk (1,446 tris, 978 verts incl. skirts, 698 queried): **149 wet**; UV2 wetness
    **0.15 ms of 0.76 ms total meshing (~20%)**.
  - Per-vertex cost ≈ 0.17 µs for the two hydrology lookups (`GetBaselineSurfaceZ` cached per 1 m
    column + `GetBaselineWetness` per wet-material vertex); the number includes the timing calls
    themselves, so the true added meshing time is slightly below 0.43 ms for a full LOD 0 chunk.
- **Hooks/ordering:** `AExoWorldManager::InitializeAuthoritative` now calls
  `Water->InitializeWorld(InSeed, true)` right after `UExoChunkSubsystem::InitializeWorld` and before
  `PrimeArea` (and `InitializeAsClient` mirrors it), so `PrimeArea` chunks deliver `OnChunkReady`
  immediately; the `bHasPendingWaterNotify` deferral path in `Tick`/`PrimeArea` remains as a safety
  net for other init orders.
- **Limitations / notes for the integrator:**
  - UV2 carries baseline hydrology wetness only; live water-level changes update when a chunk is
    re-meshed (digging / LOD change), not continuously.
  - `UExoWaterSubsystem`'s `FImpl` unique pointer requires its out-of-line constructor/destructor in
    `ExoWaterSimulation.h` (A3 added these during integration); without them the UHT generated cpp
    fails with C4150.
