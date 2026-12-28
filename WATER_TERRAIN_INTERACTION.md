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
- **Dams are real soil embankments (additive fill ops).** `ExoWaterDam` no longer adds water-only
  barrier cells: it raises real `Soil` voxels out of the terrain with additive fill operations
  (`EExoDigProfile::FillSphere` / `FillCapsule`), which travel through the exact same terrain edit
  pipeline as digs (overlay op record, persistence, delta-batch replication, synchronous remesh,
  vegetation hook, `Water->OnTerrainEditedAuthoritative(Op)` on the host and `Water->OnTerrainEdited`
  in `ApplyRemoteBatch` on clients). The water simulation re-tests solidity of the cells in the op
  bounds, so newly solid `Soil` cells displace/block water and the stream backs up upstream while
  the flow downstream drops; digging the embankment out (`ExoWaterUndam`, ordinary `Sphere` dig ops)
  removes the solid cells and flow restores. `FExoVoxelOps::GetDigBoundsCm` and
  `DigShapeSignedDistanceCm` handle fill profiles, so the water hook's AABB/margin test works
  unchanged. See section 6 for the fill-op semantics and commands.
- **Pure water barriers (debug/comparison only).** `UExoWaterSubsystem::AddBarrier` / `RemoveBarrier`
  still exist and are exposed as `ExoWaterBarrier [radius=200]` / `ExoWaterUnbarrier [radius=250]`
  for comparing the old water-only barrier behaviour (persisted in the water chunk deltas as
  `FExoWaterBarrierRecord`). These are not terrain and are invisible to mining/terrain queries; a
  player-facing building system is Stage 4.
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

## 6. Additive soil fill operations (real dams / embankments)

Terrain used to be subtractive only (digs/collapses). `EExoDigProfile` now also has additive fill
profiles appended after the existing mining values, so the persisted `uint8 Profile` byte in the
chunk delta op record and the replicated `FExoDigOp` struct keep their layout and stay
wire-compatible with old saves and clients:

| `EExoDigProfile` | Value | Meaning |
|---|---|---|
| `Sphere` | 0 | subtractive sphere dig (mining tool 0/1) |
| `Capsule` | 1 | subtractive capsule dig (mining tool 2) |
| `Directional` | 2 | subtractive rounded-cone dig (mining tool 3) |
| *(unused)* | 3 | reserved; decodes as `Sphere` |
| `FillSphere` | 4 | additive sphere fill |
| `FillCapsule` | 5 | additive capsule fill |

`FExoDigOp::GetProfile()` decodes 0/1/2/4/5 and maps any other byte (including the gap 3) to the
safe `Sphere` dig; `FExoDigOp::IsFillProfile()` identifies 4/5.

### Semantics (`FExoVoxelOps::ApplyDigOp`, `Voxel/ExoVoxelData.cpp`)

- Shared shape geometry: `EExoDigProfile::FillSphere` behaves like `Sphere`, `FillCapsule` like
  `Capsule` in `MakeDigShapeGeometry` / `DigShapeSignedDistanceCm` / `GetDigBoundsCm` (SDF positive
  inside the shape). Bounds are the same shape AABB padded by one sample.
- Inside the shape (`shapeSdf > 0`) the sample SDF moves toward solid, exactly symmetric to digging:
  `target = -CmToUnits(shapeSdf)` (clamped to the int16 SDF range), `Sdf = min(Sdf, target)`.
  Filling is monotonic (solid only grows), strictly idempotent (a second apply changes nothing and
  returns false) and purely a function of the sample's world position and the op, so replay after
  reload, on clients, or in background generation jobs is bit-identical across chunk borders.
- Material: only samples that become solid (`OldSdf >= 0 && FillSdf < 0`) are assigned
  `EExoMaterial::Soil`; samples that were already solid keep their existing material (Stone, Sand,
  ore, Soil) and are never overwritten by the fill. Air samples that remain air stay `Air`.
- Neighbour/ghost samples are updated by the same loop as digs (the per-chunk sample grid including
  ghost rows), so shared boundary planes between loaded chunks stay identical.
- `UExoChunkSubsystem::ApplyDigOp` needs no separate path: `ApplyDigOpInternal` already loops the
  touched chunks + ghost overlap, records the overlay op, marks the authoritative dirty persistence
  keys, rebuilds touched chunks and runs the vegetation (`OnTerrainEditedAuthoritative`) and water
  (`OnTerrainEditedAuthoritative` / `OnTerrainEdited`) hooks. Overhang/instability markers are
  skipped for fill ops (fills only add soil) and the manager skips stability evaluation/debris.
- **Authority / validation.** Fill profiles are host-authoritative: `AExoWorldManager::AuthoritativeApplyFill`
  clamps the shape (radius 20..800 cm, normalised axis, `FillSphere` forces Length 0), assigns
  `ServerSequence`, calls `Subsystem->ApplyDigOp`, and appends the op to `OpLog` so it replicates
  through the existing delta-batch stream and is restored on restart from the saved chunk deltas.
  Remote mining requests cannot create fills: `FExoMiningTools::SanitizeClientDigOp` explicitly
  rejects any profile > 2 (`FillSphere`/`FillCapsule` and gap/unknown bytes), in addition to the
  existing exact tool-profile match. `AuthoritativeApplyDig` (client dig RPC path) still clamps
  client requests to tool radii (20..160 cm) and resets invalid profiles to 0.
- **Persistence.** No file format or persistence code changed: the v3 chunk delta op record already
  stores `Profile` as a raw byte, so fill ops save/reload verbatim with their `Sequence` and replay
  through the normal op log.

### Console commands (`AExoPlayerController`)

- `ExoRaise [radius=220] [stacks=2] [heightStep=55]` — host/standalone. Aim = camera trace up to
  ~600 cm; without a hit, 3 m ahead of the camera lowered 80 cm. Applies `stacks` `FillSphere` ops
  (radius clamped 80..400, stacks 1..12, step clamped 10..200 cm, centred at `Aim + Up*i*step`).
  Logs `ExoRaise: placed N soil spheres (r=..., step=...) at (...)`.
- `ExoWaterDam [radius=220]` — host/standalone. Real soil dam: 3 stacked `FillSphere` ops (55 cm
  steps → ~1.1 m crest above the aim point, radius clamped 80..400) via `AuthoritativeApplyFill`.
  Logs `ExoWaterDam: placed soil dam (N spheres, r=..., step=...) at (...)`.
- `ExoWaterUndam [radius=260]` — host/standalone. Digs the dam back out with 3 stacked ordinary
  `Sphere` dig ops (profile `Sphere`, 55 cm steps, radius clamped 50..400) via
  `AuthoritativeApplyDig(Op, nullptr)`; the water hook opens the cells and flow restores. Logs
  `ExoWaterUndam: placed N sphere dig(s) ...`.
- `ExoWaterBarrier [radius=200]` / `ExoWaterUnbarrier [radius=250]` — old pure water-barrier cells
  (`AddBarrier`/`RemoveBarrier`), kept for comparison.
- `ExoWaterWaterfall` — teleports the local pawn to the nearest baseline
  `EExoWaterBody::Waterfall` cell found by scanning `ExoHydrology::SampleColumn` (4 m grid within
  160 m of the player and of spawn, then 8 m grids within 300 m of the player and spawn, then
  15 m within 600 m of spawn), standing on a dry bank 6–13 m lateral to the fall and facing it.
  Logs `ExoWaterWaterfall: teleporting to waterfall at (...)` or a warning when none exists.
- `ExoHelp`, the HUD menu hint lines (`Character/ExoHUD.cpp`) and `ExoWaterTest` list the new
  commands.

Note for scripted runs: the aim-based commands (`ExoRaise`, `ExoWaterDam`, `ExoWaterUndam`) need a
spawned pawn and streamed/collidable world; when called via `-ExecCmds` at startup before the world
is ready they log a warning and do nothing rather than crash.

### In-game verification (dam scenario)

1. Host/standalone, reach a stream/river (`ExoWaterRiver`) and aim at the bank or the channel edge
   close to the water; optionally `ExoWaterInfo` first to note `waterCells` / mass.
2. `ExoWaterDam` (default r=220) — the log shows the 3 fill spheres, the terrain remeshes with a
   visible soil mound (real voxels, minable with the normal pick, collision updated), and
   `ExoWaterInfo` / the water HUD shows water backing up on the upstream side (higher surface
   elevation / more water cells above the dam) while downstream thins out.
3. `ExoDebugView 9` shows the live water cells against the new soil; `ExoWaterMass` stays conserved.
4. Aim at the mound and `ExoWaterUndam` (default r=260) — the soil is dug out, the terrain hole is
   visible, and the water drains through the opening and restores flow.
5. `ExoRaise 220 3 60` anywhere builds a plain 3-sphere mound; `ExoWaterBarrier 200` /
   `ExoWaterUnbarrier 250` reproduce the old water-only barrier for side-by-side comparison.
6. `ExoWaterWaterfall` jumps to the nearest waterfall for QA of waterfalls.

### Tests (`Tests/ExoSelfTestCommandlet.cpp`, "Stage 3: additive soil fill ops / dams (Agent A8)")

14 checks appended after the Stage 3 hydrology block:

- Raw-byte profile decoding (4/5 = fills, 3/unknown fall back to Sphere dig) and the client mining
  sanitizer rejecting both fill profiles.
- `GetDigBoundsCm(FillSphere)` = sphere AABB + one-sample padding; `FillCapsule` bounds cover the
  capsule AABB.
- Synthetic all-air chunk: `FillSphere` makes the centre and an interior lattice sample solid with
  `Sdf = -CmToUnits(shapeSdf)` and material `Soil`, leaves outside samples untouched, replay is
  idempotent (second apply returns false, arrays unchanged) and deterministic across two chunks.
- `FillCapsule` along +Z: mid/end/cap SDF values match the capsule geometry; outside axial/lateral
  samples stay air.
- Air-over-Stone synthetic chunk: newly solidified samples get `Soil`, already-solid `Stone` keeps
  its material and deeper SDF.
- Generated chunk: fill in the air above the terrain becomes solid `Soil`; direct and replayed
  chunks are identical and the second replay is a no-op.
- Fill sphere straddling the west/east chunk boundary: a generated-chunk case fills both chunks and
  all shared sample planes (k = 0..2) match in SDF and material.
- Persistence round-trip (`SaveChunkOps`/`LoadChunkOps` on a temporary slot): `FillSphere` (×2) and
  `FillCapsule` reload with `Profile` 4/5, `Sequence`, `RadiusCm` and `LengthCm` preserved (chunk
  file layout unchanged), and replaying the loaded ops on a freshly generated chunk produces arrays
  identical to the direct in-memory ops.
