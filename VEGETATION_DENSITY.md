# Vegetation density model + Stage 3 flooding (Agent H)

`ExoTurf::Sample` (`WorldGen/ExoTurfField.h`) is the single source of truth for ground cover: the
mesher writes the same `Green`/`Dry` to terrain UV1, and the vegetation generator multiplies
grass/shrub density by it, so the ground shader turns green exactly where grass is dense.

## Grass generation (`ExoVegetationGenerator.cpp`) — Stage 3.1 lush pass

- Grid: 50 cm world-aligned candidate cells (64x64 = 4096 owned cells per 32 m chunk),
  `MaxGrassPerChunk = 3800` (densest measured chunk 2101 in the UE spawn sample / ~3075 projected
  in a pure LUSH Grassland chunk, so the cap rarely or never truncates and density scaling stays a
  strict subset), `MaxGrassAccept = 0.95`.
- Acceptance:
  `GrassAccept = min(0.95, BiomeFactor * TurfResponse(Green, Dry) * ClumpFactor(Clump, NZ) * Density)`
  - `TurfResponse = max(SmoothStep(0.05, 0.74, Green) * (1 - 0.30 * Dry), 0.022 * SmoothStep(0.45, 0.90, Dry) * (1 - 0.7*SmoothStep(0.05,0.25,Green)))`
    -> 0 on bare brown dirt (Green < 0.05), ~1 on lush ground (Green >= 0.8); the second term is a
    rare Dry-driven weed tuft (~2 % of lush density); sand `Green` is capped at 0.55 by the turf
    field and `BiomeFactor *= 0.12`.
  - `ClumpFactor = 0.34 + SmoothStep(0.20, 0.80, 0.56*ExoTurf.Clump + 0.26*NZ.Fine + 0.18*NZ.Tuft)`
    (~0.34 gaps .. ~1.34 thick clumps, scales ~1.9 m / ~9 m / ~2.3 m). Unchanged by Stage 3.
  - `BiomeFactor` (Stage 3.1 lush values; Stage 3 reduced pass in brackets): Grassland **1.10** (0.72),
    Woodland **0.72 - 0.08*Core** (0.45 - 0.06*Core), Deciduous **Lerp(0.92, 0.12, Core)**
    (0.64, 0.085), Mixed **Lerp(0.86, 0.11, Core)** (0.58, 0.075), Conifer **Lerp(0.66, 0.08, Core)**
    (0.44, 0.055), Shrubland **0.92** (0.60), DryScrub **0.36** (0.30), Rocky **0.34** (0.26), Alpine
    **0.50** (0.40); `* 0.12` on sand. The procedural grass clumps (42-104 cm, 86-173 tris) replaced
    the wide 95 cm Frostscape clumps, so acceptance was raised ~1.5x over the reduced pass to restore
    lush meadows (LUSH Grassland ~2300-3300, Woodland ~1500-2300, forest cores ~250-550, bare dirt
    <20-35). Green->grass pattern, clumping, species mix, determinism and strict-subset density
    scaling are unchanged; trees and shrubs are unchanged.
- Pre-roll: `ExoTurf::Sample` with flat slope, soil and the climate column height is an upper bound;
  cells failing `Roll < PreAccept` never pay for `ResolveSurface`. After resolve the turf is
  re-evaluated on the real surface and `ExactAccept = min(Compute(exact), PreAccept)` is enforced.
- Species: `SelectGrassSpecies` (meadow dominant on lush moist Green, tall grass in thick clumps/wet
  spots, dry grass in straw/sand patches, tall+meadow at woodland edges). Per-plant `Scale`
  **0.80..1.45** (Stage 3: 0.70..1.35, so clumps cover ~8 % more ground),
  `ColorVariation` from Clump/Dry/lush + per-cell hash.

## Shrubs blended with grass (unchanged in Stage 3)

- 300 cm grid, `MaxShrubAccept = 0.36`, pre-roll + exact turf like grass.
- `TurfMod = (Floor + (1-Floor)*Ecotone(Green)) * (0.78+0.44*NZ.Edge) * (0.72+0.56*ClumpEdge)`,
  `Ecotone = SmoothStep(0.06,0.32,G)*(1-0.55*SmoothStep(0.68,0.97,G))` (peak Green 0.25-0.75),
  `ClumpEdge = 1-|2*Clump-1|`. Floors: DryScrub/Rocky/Alpine 0.55, forests 0.16, mesic 0.09.
- `shrub_low`/`shrub_broad` boosted in lush open grass; thicket/tall stay at Shrubland/Woodland
  edges. Scale 0.72..1.28. Trees: logic/densities/IDs/ownership untouched.

## Runtime density scales (0..1)

- `SetDensityScales(Tree, Shrub, Grass)` clamps each to [0, 1] (NaN-safe), default 1.0; 0 = absent,
  1 = very dense / full generation. `GetGenerationParams()` passes `clamp(qualityMul * scale, 0, 1)`
  (Low/Medium thinner presets; High/Ultra = full generation). Density enters every acceptance
  linearly, so a chunk generated at scale s is a strict subset of the scale-1 dataset (same IDs,
  positions, species, look). Loaded chunks use `PassesDensityFilter` (ID-hash removal only) and
  `SetDensityScales` refreshes visuals. Flooded plants stay hidden across density refreshes.
- `ExoVegDensity` help text in `Character/ExoPlayerController.cpp` should say `0..1` (not owned here).

## LOD / cull distances (`ExoVegetationSubsystem.cpp`, `EnsureWorldActor`)

Stage 3 cut (ground material fades beyond ~32-36 m grass via WPO; far grass is static):

| Preset | Trees (detailed/far) | Shrubs (detailed/far) | Grass (detailed/far) |
|---|---|---|---|
| High (default) | 9500 / 22000 | 4200 / 11000 | 1900 / 5500 |
| Medium | 8000 / 18500 | 3600 / 9500 (was 4500/11500) | 1600 / 3800 (was 2200/6500) |
| Low | 6500 / 15000 | 3000 / 8000 (was 3500/9000) | 1200 / 2800 (was 1600/5000) |
| Ultra | 11000 / 27000 | 4800 / 12000 (was 6500/16500) | 2400 / 6000 (was 3600/9500) |

## Stage 3 flooding: vegetation <-> water (`ExoVegetationSubsystem`)

Contract: `Water/ExoWaterSimulation.h` (`UExoWaterSubsystem::Get`, `IsWorldInitialized`,
`GetStats().WaterCells`, `GetColumnSurface(X, Y, OutSurfaceZ, OutBodyType, OutSpeed)`).

- `UVegetationSubsystem` is already a `UTickableWorldSubsystem`; `Tick` calls `TickFloodUpdate(DeltaSeconds)`
  every `FloodUpdateIntervalSeconds = 0.25 s` (accumulator; a terrain edit in
  `OnTerrainEditedAuthoritative` nudges the accumulator so the next tick sweeps promptly).
- Skip: returns immediately when the water subsystem is missing/not initialized, or when
  `WaterCells <= 0` and no plant is currently marked flooded (restore pass still runs while anything
  is flooded).
- Budget per tick: up to `400` plant evaluations across at most `2` wet chunks, plus up to `64`
  cheap chunk probes. Round-robin order is `FloodChunkOrder` (keys of `Chunks`, maintained on
  `OnChunkReady` / `OnChunkUnloading`); a partially scanned chunk resumes at `FloodPlantCursor`
  (grass first, then shrubs, then trees). Dry chunks without flooded plants are rejected by a 5x5
  column probe (`ChunkHasWaterNearby`, ~6.4 m spacing) and cost zero per-plant water queries, so a
  full sweep of ~40-50 loaded chunks completes in ~1 s and a wet 1500-tuft chunk is scanned in 4
  ticks (~1 s) -> water changes / digs catch up in ~1-2 s.
- Per plant: `GetColumnSurface(X, Y, SurfaceZ, BodyType, Speed)`.
  - Grass: flooded when `SurfaceZ > BasePos.Z + 15 cm`.
  - Shrubs: flooded when `SurfaceZ > BasePos.Z + 25 cm`.
  - Flooded grass/shrubs: ID added to `Chunk.FloodedIds`; the chunk's shrub+grass HISM instances are
    rebuilt via `RefreshFloodedChunkVisuals` (remove old shrub/grass handles, then
    `BuildShrubAndGrassVisuals` which skips `FloodedIds` and still applies `PassesDensityFilter` and
    shrub removal mods; tree visuals and damaged/felled tree actors are untouched). Rebuild happens
    only for chunks whose flood set actually changed. Spawn data, IDs and `LoadedPlants` stay intact;
    when the water recedes below the threshold the plant is removed from `FloodedIds` and its
    instances reappear on the next rebuild for that chunk.
  - Trees: only `RootFloodDepthCm = max(0, SurfaceZ - BasePos.Z)` is stored (`TreeFloodDepthCm`,
    entries > 0.5 cm), exposed via additive `FExoPlantInfo::FloodDepthCm`. No death/damage simulation:
    hook for a future prolonged-inundation system (per-tree depth is available every sweep plus
    `Chunk.FloodedTreeCount`).
- Stats: additive `FExoVegetationStats::FloodedPlants` (hidden grass+shrub count) and
  `FloodedTrees` (trees with root flood depth > 0). On chunk unload its flooded ids / tree depths
  are dropped; `ShutdownWorld` resets the flood state.
- Safe with density changes: `ClearChunkVisuals` keeps `FloodedIds`, so a `SetDensityScales` refresh
  or `RefreshAllChunkVisuals` never makes a flooded plant visible before the water recedes.
- Performance: dry world -> no per-plant queries and the sweep exits on `WaterCells <= 0` (one
  `GetStats` call per 0.25 s). With water active: at most 2 wet chunks x (probe + <=400 column
  queries + at most 2 shrub/grass visual rebuilds) per 0.25 s tick, plus <=64 dry-chunk probes.

## Measurements — Stage 3.1 lush pass

Base table: offline harness, seed 12346, 11x11 chunk region (121 surface chunks), 50 cm turf
lattice, **Stage 3 factors (Grassland 0.72)**, pre-hydrology WorldGen:

| Turf class | chunks | mean Green | Grass mean [min-max] | Shrub mean (max) | Tree mean | veg ms |
|---|---|---|---|---|---|---|
| LUSH (Green>0.6 on >=45 %) | 68 | 0.79 | 815 [45-2013] | 5.6 (15) | 4.3 | 2.57 |
| PATCHY (Green>0.05 on 15-85 %) | 46 | 0.25 | 246 [4-886] | 4.4 (16) | 4.2 | 2.17 |
| BARE (Green>0.05 on <15 %) | 7 | 0.01 | 7.3 [0-13] | 2.4 (4) | 3.9 | 2.00 |

| Chunk biome label | chunks | Stage 3 Grass mean [min-max] | Stage 3.1 projected (factor ratio, clamp-aware) |
|---|---|---|---|
| Grassland | 9 | 1325 [298-2013]; LUSH **1555 [983-2013]** | ~1325 -> **~2300-2400 mean, max ~3000** (x1.53; target 2300-3300, <=3800) |
| Woodland | 25 | 697 [11-1945]; LUSH **1108 [427-1945]** | LUSH **~1700-1800** (x1.6; target 1500-2300) |
| Shrubland | 17 | 1046 [13-1979]; LUSH 1398 | LUSH ~2100 |
| Mixed forest | 44 | 323 [4-1011]; LUSH 448 (core ~220) | LUSH ~640; core ~320 (target 250-550) |
| Conifer forest | 18 | 226 [0-573]; LUSH 348 (core ~170) | LUSH ~520; core ~250 (target 250-550) |
| Deciduous forest | 4 | 218 [8-434]; LUSH 418 | LUSH ~600; core ~300 |
| BARE | 7 | 7.3 [0-13] | ~10-15 (fringe BARE-class up to ~35) |

Trees and shrubs are unchanged (Stage 3 identical to Stage 2.5: 604 shrubs / 509 trees in the
121-chunk region, species identical; pure-biome shrub density Grassland 1.45, Rocky 1.85,
Deciduous 3.3, Conifer 4.8, Mixed 5.0, Woodland 7.7, Shrubland 8.6 per chunk).

**UE `ExoSelfTest` measurements (Stage 3.1, hydrology-carved world, seed 20261227):**
- 5x5x2 spawn sample, 50 chunks (36 non-empty, 14 empty layers): **trees 182, shrubs 161, grass
  16,377** (Stage 3: 10,763 -> **x1.52**; Stage 2.5: 16,212), **max/chunk 2101**, 5 chunks >= 1000;
  6.14 ms/chunk avg incl. terrain gen. Grass species meadow/tall/dry 8422/5620/2335.
- Green correlation: grass anchors (n=8188) mean Green 0.892 (Dry 0.263, 0.3 % at Green<0.05) vs
  random soil 0.512; 250 cm quadrats: lush 8.30, mid 7.30, bare 0.24 tufts.
- Strict subset (densest chunk, 2101 tufts): density 0.5 keeps 1064 identically (missing 0,
  mismatched 0), scale 0 removes all.
- 25 surface chunks around spawn (100 cm turf lattice, temporary diagnostic run at 16,329 tufts):
  LUSH 15 chunks Green 0.74, grass 822 [235-2101]; PATCHY 8 chunks 330 [43-984]; BARE 2 chunks
  21 [9-33]. By chunk biome label: LUSH Woodland **1617 [1255-2101]**, LUSH Mixed 768 [260-1705]
  (edge 1705, core ~260), LUSH Deciduous 421 [235-597] (forest, target 250-550) — the spawn region
  has no Grassland-labelled chunk (spawn prefers dry woodland/meadow edge clearings).
- **72 checks, 0 failures, exit 0.**

Timing: Stage 3 harness 2.39 ms/chunk avg for 815-mean LUSH; Stage 3.1 is ~1.5x the grass calls
(UE selftest 6.07 ms/chunk incl. terrain gen vs 5.98 ms in Stage 3 — within noise; budget <= 6-8 ms).

## Stage 3.2 — grass surface coupling + terrain-edit refresh

**Bug 2 (tufts hovering / not following relief) — `ExoVegetationGenerator.cpp`, `ExoVegetationSubsystem.cpp`:**
- `FExoGrassSpawn` gained additive fields (end of struct in `ExoVegetationTypes.h`):
  `FVector SurfaceNormal = FVector::UpVector;` and `int32 CellX = 0, CellY = 0` (50 cm candidate
  cell, used for exact edit-box membership).
- `ResolveSurface` (grass profile): max slope tan 0.85 -> **0.80**; slope-aware embed
  `Embed = 4 + min(16, SlopeTan * 30)` cm (flat 4 cm, slope tan 0.5 -> 19 cm, max 20 cm) instead of a
  fixed 3 cm; support probe 15 -> 22 cm deep; **footprint support**: the 4 diagonal corners
  (38 cm radius) of the tilted base plane (perpendicular to the surface normal through the embedded
  base) are probed in the same trilinear SDF - the tuft is rejected when a corner has > 3 cm of air
  under the base plane (bank / cliff edge / overhang) or when the ground rises more than
  24 cm + embed through the footprint (wall).
- Exact acceptance additionally thins steep cells: `SlopeThin = 1 - 0.70 * SmoothStep(0.45, 0.80, SlopeTan)`
  (inside `min(Exact, Pre)`, so the strict-subset/density semantics are unchanged).
- Subsystem visual transform: `MakeGrassTransform` = `TiltQuat(FindBetweenNormals(Up, N_clamped)) * YawQuat`
  with the tilt clamped to 32 deg, so each HISM clump follows the local terrain slope without ever
  lying flat; legacy spawns with `SurfaceNormal = Up` stay upright.
- Effect on the selftest spawn sample: grass 16,377 -> **13,406** (-18 %: steep banks / overhang
  edges rejected or thinned, flat-meadow density unchanged); mean embed below the surface 4.96 cm,
  0 tufts floating (SDF(base) > 1.5 cm) or with bad normals.

**Bug 1 (grass stays after digging) — generator API + subsystem edit refresh:**
- New reusable generator API: `FExoVegetationGenerator::GenerateGrassCellsForChunk(Coord, Terrain,
  WorldGenerator, Params, WorldXYBox, Out)` and `GetGrassCellAnchor(Seed, CellX, CellY, OutX, OutY)`.
  Grass cell evaluation was factored into `EvaluateGrassCell(Ctx, Cx, Cy, Spawn)` shared by the
  full-chunk pass and the boxed pass; `GenerateGrassCellsForChunk` builds the context on the given
  (post-edit) `FExoChunkData`, scans only the box (+400 cm) climate cache and returns the identical
  plants/IDs/fields that a full `GenerateChunk` would produce on the same terrain for the box cells.
- `UVegetationSubsystem`:
  - `OnTerrainEditedAuthoritative(Ops)` (server/standalone, dig + collapse + fill ops) and new
    `OnTerrainEdited(Ops)` (clients, called from a single new hook in
    `UExoChunkSubsystem::ApplyRemoteBatch`) enqueue the op bounds + 250 cm XY margin / 150 cm Z
    margin per overlapping loaded vegetation chunk (`QueueGrassRegenForOps`, boxes merged per chunk).
  - `Tick` -> `ProcessPendingGrassRegen` drains the queue with a budget of 700 candidate cells/tick
    (a typical 100-300 cm dig box costs 0.5-1 ms, measured 0.93 ms for 216 box tufts); huge collapse
    batches spread over several ticks. Missing chunks are skipped (a later chunk load replays ops
    before generating vegetation, so it is already consistent).
  - `RegenerateGrassChunk`: removes old tufts whose cell anchor lies in the box (data, per-tuft
    HISM handles, flood marks) and appends the regenerated tufts using the CURRENT chunk SDF from
    `UExoChunkSubsystem::FindLoadedChunkData` (updated synchronously by `ApplyDigOpInternal` before
    the hook, ghosts included). Per-tuft handle list: `FChunkVegetationRuntime::GrassRefs` (aligned
    1:1 with `Data->Grass`, detailed + low LOD handles) enables incremental removal/addition instead
    of rebuilding the whole chunk's HISM instances. New tufts respect the density filter, are
    immediately checked against the water subsystem (hidden + added to `FloodedIds` when water is
    > base + 15 cm), keep `SurfaceNormal`/tilt, and never duplicate IDs.
- Selftest additions (vegetation block): unit normal / embedded-base checks over all tufts and a
  dig-regeneration test on the densest chunk: apply a 260 cm sphere dig at a tuft, regenerate the
  affected box - 216 tufts in 0.93 ms, bit-deterministic, identical to a full `GenerateChunk` on the
  dug terrain (mismatch 0), none floating (SDF(base) <= 1.5 cm) or inside the carved air, untouched
  tufts outside the box keep their exact IDs (changed 0). Final run: **90 checks, 0 failures, exit 0**.

## Files changed (Stage 3.1)

- `Source/ExoWorld/Vegetation/ExoVegetationGenerator.cpp` — Stage 3.1 lush grass factors (Grassland
  1.10, Woodland 0.72-0.08*Core, Shrubland 0.92, forest edge/core 0.92/0.12, 0.86/0.11, 0.66/0.08,
  DryScrub 0.36, Rocky 0.34, Alpine 0.50), `MaxGrassPerChunk` 3800, per-tuft Scale 0.80..1.45.
  (Stage 3 pass: grass factors + cap 2800; Stage 2.5: turf-driven model, 50 cm grid, flooding hook.)
- `Source/ExoWorld/Vegetation/ExoVegetationSubsystem.h/.cpp` — Stage 3 LOD defaults (grass High
  1900/5500, Medium 1600/3800, Low 1200/2800, Ultra 2400/6000; shrubs 4200/11000, 3600/9500,
  3000/8000, 4800/12000; trees unchanged) and flooding (`TickFloodUpdate`, flood bookkeeping,
  shrub/grass-only rebuild, `FExoPlantInfo::FloodDepthCm`,
  `FExoVegetationStats::FloodedPlants/FloodedTrees`). `ComputeFelledRestTransform` untouched.
- `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` — vegetation block only: dense-cover check
  `VegGrass > 8000 && MaxGrassInChunk >= 1500 && DenseGrassChunks >= 3`, lush quadrat mean >= 4.0;
  strict-subset check on the densest chunk with a 40-62 % kept window.
- `Source/ExoWorld/Vegetation/ExoVegetationTypes.h` — additive fields on `FExoGrassSpawn`
  (`SurfaceNormal`, `CellX`, `CellY`); no enum/ID changes.
- `Source/ExoWorld/Vegetation/ExoVegetationGenerator.h/.cpp` — Stage 3.2 slope embed / footprint
  support / slope thinning in `ResolveSurface` + `EvaluateGrassCell`; new
  `GenerateGrassCellsForChunk` and `GetGrassCellAnchor`.
- `Source/ExoWorld/Vegetation/ExoVegetationSubsystem.h/.cpp` — Stage 3.2 per-tuft `GrassRefs`,
  tilted `MakeGrassTransform`, `OnTerrainEdited`, queued/budgeted grass regeneration
  (`QueueGrassRegenForOps` / `ProcessPendingGrassRegen` / `RegenerateGrassChunk`).
- `Source/ExoWorld/World/ExoChunkSubsystem.cpp` — ONE targeted hook in `ApplyRemoteBatch` calling
  `Veg->OnTerrainEdited(Ops)` so clients refresh grass too (water block already there).
- `VEGETATION_DENSITY.md`.

## Notes for integrator / Agent G / Agent K

- Additive shared-header fields for HUD/QA: `FExoPlantInfo::FloodDepthCm` and
  `FExoVegetationStats::FloodedPlants/FloodedTrees` (subsystem-owned header).
- Flooding relies on `UExoWaterSubsystem::GetColumnSurface` reporting both live and far baseline
  water; when no live water cells exist and nothing is flooded the sweep idles. A debug readout can
  show `FloodedPlants/FloodedTrees` in `ExoVegInfo`.
- `ExoVegDensity` help should read `0..1`; far grass LOD unloads at 55 m (High) to pair with the
  WPO grass fade beyond ~32-36 m.
- `ExoTurf::Sample` still paints soil green in dry-sand provinces (SandMask ignored), so soil-topped
  DryScrub chunks carry sparse grass; a SandMask/dryness factor there would need Agent G's header.
- Stage 3.2 grass surface coupling: `FExoGrassSpawn::SurfaceNormal/CellX/CellY` are additive
  (legacy spawns default to Up / cell 0). The edit refresh costs ~1 ms per dig box and is drained in
  `Tick` (700 cells/tick); for client refreshes `UExoChunkSubsystem::ApplyRemoteBatch` has one new
  `Veg->OnTerrainEdited(Ops)` call next to the existing water call (A8's fill ops go through
  `ApplyDigOp` on the server and `ApplyRemoteBatch` on clients, so both dig and fill refresh grass).
- LOD note for P1/M: grass far cull must stay <= terrain LOD0 radius (chunks * 3200 cm). High 5500 cm
  needs LOD0 >= 2 chunks (6400 cm); Medium 3800 cm needs LOD0 >= 1.2 chunks; Low 2800 cm >= 1 chunk.
  If Medium/Low LOD0 radius is reduced below that, trim GrassFar accordingly (filtered in
  `ExoVegetationSubsystem.cpp::EnsureWorldActor`).
- Optional density compensation: the footprint/slope fix trims ~18 % of tufts in hilly spawn chunks
  (flat meadows unchanged: 13,406 vs 16,377 in the selftest sample). If QA wants the previous lush
  count back on rolling terrain, raise `GrassBiomeFactor` Grassland 1.10 -> ~1.20 and Woodland
  0.72 -> ~0.78 in `ExoVegetationGenerator.cpp`.
- Manual QA steps for the fixes: (1) walk to green grass on a slope/bank - clumps tilt with the
  ground and sink into the bank, no hovering clumps over the lip; (2) dig with LMB (sphere) into
  grass: the tufts in/around the hole disappear at once and only regrow on the new (lower) surface;
  if the hole exposes stone/rock, no grass appears on the hole floor; (3) join as a client / host a
  second window: remote digs update grass the same way; (4) dig a hole next to water: new grass in
  the flooded zone stays hidden until the water recedes.

## Stage 4 addendum — Light Foliage grass/shrub layer (Agent LF)

Full details: `STAGE_4_VEGETATION.md`. Summary of what changed in the density model on top of Stage 3.2:

- **Meshes/materials**: grass and shrub/small-plant species now render Light Foliage pack meshes
  (`/Game/Light_Foliage/Meshes`) with pack master `M_Master_Foliage` via derived MIs under
  `/Game/Vegetation/LF` (`MI_LF_*` near, `MI_LF_*_Far` static far ring). Old procedural grass
  clumps and Frostscape ferns/bushes are no longer spawned; old trees are disabled (Agent ALDER owns
  the new Black Alder tree system in `Trees/`). Species keys, gameplay (HP, timer, radii, axe
  targets, shrub removal, flooding hide) and ID hashing are unchanged.
- **Density**: pack clumps are 0.8–2.2 m wide (vs 0.42–1.04 m procedural clumps), so
  `LightFoliageGrassDensityScale = 0.22` multiplies the grass acceptance inside `ComputeGrassAccept`
  (pre-roll, exact acceptance and strict-subset density semantics unchanged). `MaxGrassPerChunk`
  1600. Shrub density logic unchanged (300 cm grid, `MaxShrubAccept = 0.36`).
- **Grass look**: spawn scale range 0.72..1.20 (was 0.80..1.45). Species mapping by measured pack
  mesh height: meadow → SM_Grass_01/05/04/07, tall → SM_Grass_03/02/06/08, dry → SM_Grass_07/04/08/01
  with `MI_LF_Dry_Grass_*` straw palette. Sparse decorative `SM_Flowers_01` = GrassMeadow variant 4
  (deterministic 6.5 % of meadow tufts where Green ≥ 0.55 and Dry ≤ 0.35).
- **Shrubs**: shrub_low → SM_Bush_04@0.62 / SM_Bush_03@0.55; shrub_thicket → SM_Bush_01@0.80 /
  SM_Bush_05@0.80; shrub_tall → SM_Bush_02@0.92 / SM_Shrub_02@0.55; shrub_broad → SM_Shrub_01@0.85 /
  SM_Bush_04@1.15. Shrub axe-trace proxy: radius = clamp(0.85·TrunkRadiusCm + 5, 20, 150) cm, height
  = min(Plant.HeightCm, 240) cm.
- **Ground coupling (Stage 3.2 kept)**: `SurfaceNormal` tilt ≤32°, slope-aware embed 4–20 cm,
  footprint corner support radius widened 38 → 55 cm (new clump footprint), slope thinning, strict
  subset, dig/fill regeneration (identical IDs/fields), flooding hide.
- **Selftest measurements (seed 20261227, 5×5×2 spawn sample, 50 chunks, 36 non-empty)**:
  trees **0** (old layer disabled), shrubs 161, grass **2966** clumps (max/chunk 403, 4 chunks ≥ 250);
  species meadow/tall/dry 1527/1027/412 (flowers 68); anchor Green 0.891 vs random soil 0.512
  (0.4 % on Green<0.05); 250 cm quadrats lush 1.58 vs bare 0.06 clumps; density 0.5 keeps 195 of 403
  dated identically (strict subset, 0 mismatches), scale 0 removes all; shrub 121/161 on green,
  101 in lush with 49 low/broad small shrubs; mean embed 4.96–4.98 cm, normal bad 0, floating 0;
  dig test: 42 tufts regenerated in 0.64 ms, identical to full generation (0 mismatch, 0 dup,
  0 untouched changed), none floating/in air.
- **Hitch/streaming**: HISM instance insertion is batched per chunk (`AddInstances` once per
  species/variant/LOD group), chunk applies/removals are budgeted per frame and the streaming focus
  leads the pawn by up to 1 s — see `STAGE_3_1_PERFORMANCE.md` Stage 4 addendum.
