# STAGE 4 — Light Foliage vegetation layer, old-tree removal & streaming hitch fix (Agent LF)

Scope: all small vegetation (grass, shrubs/bushes, flowers) rendered with the user-provided
**Light Foliage** pack (`Content/Light_Foliage`, read-only, git-ignored); old tree layer removed from the
old vegetation system (Agent ALDER owns the new Black Alder tree system under `Source/ExoWorld/Trees`);
walking micro-stutters at chunk boundaries fixed in `UExoChunkSubsystem` + `AExoVegetationWorldActor`.
Contract: `STAGE_4_UI_ARCHITECTURE.md` §2/§5.

## 1. Light Foliage pack inspection (UE 5.9 Python, read-only probe)

Probe scripts were run in `UnrealEditor-Cmd.exe -run=pythonscript` (results also in
`SourceArt/LightFoliage/light_foliage_build_report.json` for the derived assets).

### Meshes (`/Game/Light_Foliage/Meshes`) — all Nanite OFF, 2–4 LODs, 1–2 material slots

| Mesh | Height cm | Footprint X×Y cm | base Z (min) cm | LOD tris (L0/L1/L2/L3) | Slots (materials) |
|---|---:|---:|---:|---|---|
| SM_Grass_01 | 54.2 | 86×81 | −7.7 | 77 / 39 / 20 | MI_Grass_01 |
| SM_Grass_02 | 95.7 | 127×130 | −7.2 | 108 / 54 / 27 | MI_Grass_02 |
| SM_Grass_03 | 109.4 | 155×158 | −8.2 | 108 / 54 / 27 | MI_Grass_03 |
| SM_Grass_04 | 66.6 | 80×70 | −4.9 | 60 / 30 | MI_Grass_04 |
| SM_Grass_05 | 55.2 | 130×146 | −6.1 | 71 / 18 / 4 | MI_Grass_05 |
| SM_Grass_06 | 89.0 | 141×170 | −9.7 | 71 / 18 / 4 | MI_Grass_06 |
| SM_Grass_07 | 65.9 | 130×122 | −1.4 | 104 / 52 / 26 / 13 | MI_Grass_07 |
| SM_Grass_08 | 82.9 | 220×211 | −2.1 | 156 / 78 / 39 / 20 | MI_Grass_08 |
| SM_Bush_01 | 154.9 | 224×275 | −11.4 | 816 / 408 / 82 | MI_Bush_01, MI_Branch |
| SM_Bush_02 | 195.2 | 349×333 | −11.4 | 1304 / 652 / 326 / 66 | MI_Bush_02, MI_Branch |
| SM_Bush_03 | 176.9 | 184×165 | −11.4 | 304 / 152 / 76 | MI_Bush_03 |
| SM_Bush_04 | 120.3 | 220×208 | −11.4 | 304 / 152 / 76 | MI_Bush_04 |
| SM_Bush_05 | 154.9 | 224×275 | −11.4 | 816 / 408 / 204 / 41 | MI_Bush_05, MI_Branch |
| SM_Shrub_01 | 162.8 | 364×393 | −11.4 | 772 / 386 / 193 | MI_Branch, MI_Shrub |
| SM_Shrub_02 | 321.4 | 650×629 | −15.0 | 1190 / 595 / 298 | MI_Branch, MI_Shrub |
| SM_Flowers_01 | 90.9 | 80×77 | −0.2 | 312 / 155 / 78 | MI_Flower_02, MI_Flower_01 |

`SM_Rock_01..08` exist (optional pack decoration; unused — the voxel rock is untouched). Pivots sit at
ground level: geometry dips 1–15 cm below the pivot (root skirt), so `ground_offset_cm = 0`; our Stage 3.2
slope-aware embed (4–20 cm) sinks the root skirt below the terrain naturally. Measured heights (not the
names) drive the grass mapping: 03 > 02 > 06 > 08 > 04 ≈ 07 > 05 ≈ 01.

### Materials

* **Master** `/Game/Light_Foliage/Materials/Master_Materials/M_Master_Foliage`: Masked, Two-Sided Foliage,
  TwoSided, `UsedWithInstancedStaticMeshes = True`, Nanite off. Parameters:
  * scalar: `Specular, Roughnes, SSS_BaseColor_Amount, SSS_Amount, Opacity_Amount, WindPower, WindSpeed,
    FakeShadowDistance, NNN`
  * vector: `Tint_1, Tint_2, Tint_3, SSS_Color`
  * texture: `Normal, Mask` (base colour is composed from the Mask texture + the three tint colours;
    opacity from the mask + a radial fake-shadow gradient)
  * static switches: `is Shrub, Billboard, Grass, FacingLeaf`
  * **No MPC reference** (no `CollectionParameter`, no MPC_ExoWind/MPC_GlobalWind dependency).
* **WPO graph** (MaterialEditingLibrary): `Billboard` → `FacingLeaf` → `Grass` switch chain.
  * `Grass = True` (pack `MI_Grass_*`, `MI_Bush_*`): `Lerp(VertexColor, SimpleGrassWind(WindPower, 0.25,
    WindSpeed, 1.0))` — the engine's `SimpleGrassWind` function driven by the **WindPower** (amplitude) and
    **WindSpeed** (phase speed) material parameters. This is the pack's intended grass/bush animation.
  * `Grass = False` → `MaterialExpressionSpeedTree` (`STW_BEST_PLUS`; `FacingLeaf=True` for `MI_Shrub`):
    reads the engine global `SpeedTreeData` uniform buffer. That buffer is only bound for static meshes
    that carry SpeedTree wind data; these pack static meshes were not imported as SpeedTree assets, so the
    SpeedTree branch evaluates with zero wind on them (no motion).
* **Pack MIs** (25): `MI_Grass_01..08`, `MI_Bush_01..05`, `MI_Shrub` (is Shrub=True, FacingLeaf=True),
  `MI_Branch`, `MI_Flower_01/02`; `MI_Rock_01..08` parent `M_Master_Rock`. `WindPower` only overridden on
  `MI_Bush_*` (0.5) or `MI_Grass_08` (0.2); defaults 0.1.
* **Textures** (`/Game/Light_Foliage/Textures`): all **≤ 2K** — 2048×2048 or 1024×2048 masks/normals for
  grass/bush/shrub, 1024×2048 branch masks (no mipmaps), small flower normals, 2048 rocks. No 4K/8K
  textures → no downscaling needed; the used grass/shrub/flower/branch masks+normals are ~55 MB on disk.

### Derived material instances (`/Game/Vegetation/LF`, built by `Scripts/vegetation/build_light_foliage_assets.py`)

The pack stays read-only. The script reads each pack MI's effective parameters (textures, tints, scalars,
switches) and creates 50 `MaterialInstanceConstant`s parented to `M_Master_Foliage`:

* Near gallery (25): `MI_LF_Grass_01..08`, `MI_LF_Dry_Grass_01..08`, `MI_LF_Bush_01..05`, `MI_LF_Shrub`,
  `MI_LF_Branch`, `MI_LF_Flower_01/02`.
  * switches `Grass=True, FacingLeaf=False, Billboard=False` → every foliage piece (including the
    shrub/branch/flower materials that use the static SpeedTree branch in the pack) animates through the
    pack's own `SimpleGrassWind` branch.
  * calm wind defaults: `WindPower` 0.09 (grass), 0.07 (dry, flowers), 0.16 (bush), 0.11 (shrub leaf),
    0.10 (branch); `WindSpeed` 0.32–0.36 (pack defaults 0.10–0.50 / 0.40).
  * dry palette (`MI_LF_Dry_Grass_*`): `MI_Grass_*` with straw tints `Tint_1=(0.34,0.29,0.115)`,
    `Tint_2=(0.215,0.175,0.060)`, `Tint_3=(0.125,0.100,0.036)`, `SSS_Color=(0.046,0.038,0.018)`.
* Far ring (25, `MI_LF_*_Far`): same textures/tints/opacity, `SSS_Amount=0`, `SSS_BaseColor_Amount=0`,
  `Specular=0`, `Roughnes=1`, static WPO (`Grass=False, FacingLeaf=False`; SpeedTree node without wind data
  = zero offset) — cheaper shading for the 88 %-far cull ring. Used for every low LOD component.

If a derived asset is missing the world actor silently falls back to the pack's own material slots.

## 2. Mapping: species → Light Foliage meshes

`FExoVegetationRenderLibrary::GetLightFoliageEntries(Species)` (C++ table, `ExoVegetationRenderLibrary.*`).
Tree species have **no** entries (old tree layer disabled). `render_manifest.json` was not rewritten
(ALDER owns tree entries; the new mapping is pure C++).

| Species | Variant | Mesh | EntryScale | Notes |
|---|---|---:|---:|---|
| GrassMeadow | 0 | SM_Grass_01 | 1.00 | short meadow |
| | 1 | SM_Grass_05 | 1.00 | 55 cm, broad |
| | 2 | SM_Grass_04 | 1.00 | 67 cm |
| | 3 | SM_Grass_07 | 1.00 | 66 cm |
| | 4 | SM_Flowers_01 | 0.85 | decorative flowers (lush meadow only, ~6.5 % of meadow tufts) |
| GrassTall | 0 | SM_Grass_03 | 1.00 | tallest 109 cm |
| | 1 | SM_Grass_02 | 1.00 | 96 cm |
| | 2 | SM_Grass_06 | 1.00 | 89 cm |
| | 3 | SM_Grass_08 | 1.00 | 83 cm, wide 220 cm |
| GrassDry | 0 | SM_Grass_07 | 1.00 | `MI_LF_Dry_Grass_07` straw palette |
| | 1 | SM_Grass_04 | 1.00 | `MI_LF_Dry_Grass_04` |
| | 2 | SM_Grass_08 | 1.00 | `MI_LF_Dry_Grass_08` |
| | 3 | SM_Grass_01 | 1.00 | `MI_LF_Dry_Grass_01` |
| ShrubLow | 0 | SM_Bush_04 | 0.62 | 120→74 cm, ~136 cm wide, 304 tris |
| | 1 | SM_Bush_03 | 0.55 | 177→97 cm, ~101 cm wide, 304 tris |
| ShrubThicket | 0 | SM_Bush_01 | 0.80 | 155→124 cm, ~180×220 cm |
| | 1 | SM_Bush_05 | 0.80 | same size, alternate textures |
| ShrubTall | 0 | SM_Bush_02 | 0.92 | 195→180 cm, wide |
| | 1 | SM_Shrub_02 | 0.55 | 321→177 cm, tall branchy shrub |
| ShrubBroad | 0 | SM_Shrub_01 | 0.85 | 163→138 cm, 310×334 cm |
| | 1 | SM_Bush_04 | 1.15 | 120→138 cm, broad |

* `FExoVegetationSpeciesRegistry` keeps all 13 species and gameplay values (HP, axe damage scale, radii,
  collision flags); only the grass `VariantCount` was set to 4 (meadow also emits variant 4 = flowers).
* No old procedural grass (`/Game/Meshes/Vegetation/SM_Grass_grass_*`) or Frostscape ferns/bushes are
  spawned anymore; tree species resolve to no mesh and `AExoVegetationWorldActor::AddTreeVisuals` is a
  no-op.

## 3. Placement, density & ground coupling

* **Density**: pack clumps are 0.8–2.2 m wide vs the old 0.42–1.04 m procedural clumps, so
  `LightFoliageGrassDensityScale = 0.22` multiplies the grass acceptance (inside `ComputeGrassAccept` —
  pre-roll, exact acceptance and the density strict-subset semantics are unchanged). `MaxGrassPerChunk`
  1600 (rarely reached; densest spawn chunk 403). Meadow/tall/dry species logic, biome factors, shrub
  ecotone logic and the 300 cm shrub grid are unchanged.
* **Spawn scale**: grass 0.72..1.20 (was 0.80..1.45); shrubs 0.72..1.28 (unchanged).
* **Stage 3.2 ground coupling kept**: `SurfaceNormal` tilt clamped to 32° (`MakeGrassTransform`), slope-
  aware embed 4–20 cm, footprint corner support check widened from 38 → **55 cm** radius (new clump
  footprint; 4 diagonal corners ≤3 cm air, ground rise ≤24 cm), slope thinning, strict subset density,
  dig/fill regeneration (`OnTerrainEdited` → `QueueGrassRegenForOps` → `RegenerateGrassChunk`, identical
  IDs/fields), flooding hide (`TickFloodUpdate`, grass hidden > base+15 cm, shrubs > base+25 cm),
  `PassesDensityFilter` on chunk build.
* **Flowers**: deterministic `HashToUnit01(SubHash(HLook, 5)) < 0.065` for `GrassMeadow` when
  `Green ≥ 0.55 && Dry ≤ 0.35 && !sandy`; variant 4 = SM_Flowers_01 (spawn scale × entry scale 0.85).
  Same ID/density-hash stream: density scaling stays a strict subset; flowers counted as meadow grass.

## 4. Wind: driving the pack animation from `UExoWindSubsystem`

* `UExoWindSubsystem::PushToLightFoliageWind()` (called from `PushToMaterialParameterCollection`, every tick):
  * **Grass/shrub/branch/flower WPO**: every near HISM component gets a MID per derived MI slot
    (`Comp->CreateDynamicMaterialInstance`). The actor reads the calm base `WindPower`/`WindSpeed` of the
    material and calls `UExoWindSubsystem::RegisterFoliageMID(MID, BasePower, BaseSpeed)`. At ~20 Hz the
    subsystem sets `WindPower = BasePower * (0.45 + 1.10 * EffectiveStrength/1.5)` and
    `WindSpeed = BaseSpeed * (0.80 + 0.35 * EffectiveStrength/1.5)` — calm breeze ≈0.55–0.75× base, gusts
    ≤1.2×; no twitching (SimpleGrassWind is a smooth world-space wave; `WindSpeed` barely modulates).
    MIDs are weak-referenced and pruned; destroyed components drop out automatically.
  * **SpeedTree global wind**: one hidden `AWindDirectionalSource` actor is spawned lazily and synced
    (direction via actor yaw, `SetStrength/SetSpeed/SetMinimumGustAmount/SetMaximumGustAmount`,
    strength 0.55–0.95, speed 0.36–0.86, gust 0.25–0.75) so any mesh/material using the engine SpeedTree
    node follows the same wind state. (The LF pack meshes carry no SpeedTree wind data, so this is a
    harmless extension; MPС_ExoWind still drives the old/custom materials.)
  * Far ring (`bLow`) components use the static `MI_LF_*_Far` materials — no MIDs, no per-frame cost.

## 5. Rendering, LOD and performance

* HISM per (species, mapping entry, detailed/low); detailed components blend to the far ring at 88 % of
  the detailed cull distance. Cull distances (cm) unchanged from Stage 3.1 and scaled by the engine
  `r.ViewDistanceScale 0.6` on Medium:

| Preset | Shrubs detailed/far | Grass detailed/far |
|---|---|---|
| High (default non-Medium) | 4200 / 11000 | 1900 / 5500 |
| Medium (default) | 3600 / 9500 | 1600 / 3800 |
| Low | 3000 / 8000 | 1200 / 2800 |
| Ultra | 4800 / 12000 | 2400 / 6000 |

* Grass components: no shadows, no DF, no ray tracing, no Lumen dynamic indirect lighting, no collision.
  Shrubs: shadows + DF, no collision. Pack mesh LODs are used inside each HISM (LOD0→LOD3 automatic).
* `Scripts/vegetation/build_light_foliage_assets.py` is idempotent and writes
  `SourceArt/LightFoliage/light_foliage_build_report.json`.
* Packing: `/Game/Light_Foliage` is already listed in `Config/DefaultGame.ini` `DirectoriesToAlwaysCook`
  (plus `/Game/Vegetation` covers the derived `/Game/Vegetation/LF` MIs).

## 6. Old tree layer removed from the old vegetation system

* `FExoVegetationGenerator::GenerateChunk`: `GenerateTrees()` is an empty hook (its old body is
  disabled with `#if 0`); no tree spawns are emitted (`Out.Trees` stays empty). The chunk biome label
  is evaluated at the chunk centre from the climate/noise fields instead of the tree-cell histogram.
  Shrub placement (`IsNearPotentialTree` clearance) is untouched, so the shrub/shrub-ecotone pattern
  and all strict-subset/determinism semantics are unchanged.
* `UVegetationSubsystem`: ignores `VegData->Trees` (no old tree `LoadedPlants`, no `TreeIds`); chunk
  visuals are shrub/grass only; `TraceAxeTarget` only hits shrubs (tree targets return false),
  `FindNearestTree` returns false, `AuthoritativeAxeHit` returns false for `Tree` targets (shrubs work
  exactly as before: HP, damage scaling, `ShrubRemoved` event, visuals removal), `DebugFellTree` only
  removes shrubs, `ApplyClientVegEvents` / `ApplyBaselineVegEvent` skip old tree events,
  `SyncTreeActor` / `StartFellingServer` are no-ops (old `AExoTreeActor` is never spawned by this
  subsystem). `ExoTreeActor.*` is untouched (Agent ALDER owns it); all API signatures still compile
  because Character/Manager still call them until ALDER integrates.
* `AExoVegetationWorldActor`: `AddTreeVisuals` is a no-op; tree species have no mapping entries;
  Frostscape hemlock/fern/bush and `M_ExoTree*` material-override code paths were removed (no
  Frostscape or procedural tree materials are referenced anymore).
* Old tree `render_manifest.json` tree/shrub/grass sections are left as-is (ALDER owns tree changes);
  the new game path uses the C++ Light Foliage table + generated `.uasset`s under
  `/Game/Vegetation/LF`. Old `content` assets are simply no longer spawned.

## 7. Streaming hitch fix (walking micro-stutters)

### What was measured before

* `STAGE_3_1_PERFORMANCE.md` §5 (same machine, Medium 1080p, walking `game_input.py hold w`):
  walking avg 8.6–10.5 ms (95–116 FPS), 1 % low 45–69 FPS at chunk crossings (81–96 standing),
  **1–2 frames of 25–35 ms per crossing**, and stepping back over a boundary: 5 frames >25 ms,
  2 >33 ms, max **42.6 ms**; GT avg 6.07 ms.
* Re-measured with the old binary before this pass (Medium 1080p, `-ExoPerfLog`, 8 s `w` holds):
  walking windows avg 11.0–11.8 ms (85–91 FPS), 1 % low 42–50, **3–12 frames >16.7 ms and 1–2
  frames >25 ms per 3 s window, max 23–41.5 ms** (the 3rd walk window was contaminated by another
  agent's UE process and is excluded).

### Changes (owned files)

* `AExoVegetationWorldActor` (`ExoVegetationWorldActor.*`): **batched HISM insertion**.
  `AddGrassBatch` / `AddShrubBatch` collect the chunk's plants, group their transforms per
  `(species, mapping entry, LOD)` component and call `HISM->AddInstances(Transforms, false, true)`
  once per group (≈10 calls per chunk instead of one `AddInstance` per plant, 400–800 per chunk before).
  `IndexToHandle` / `Handles` mirrors are filled for the added range in the same order; single
  `AddGrassVisuals` / `AddShrubVisuals` remain for incremental edits (dig refresh, flood rebuild).
* `UExoChunkSubsystem` (`World/ExoChunkSubsystem.*`):
  * **Apply queue + per-frame budget**: `PollJobs()` no longer applies finished results inline; it
    moves them into `PendingApplies` (keeping `ActiveJobKeys`/`ActiveJobOpCount` so no duplicate job
    is launched). `PumpPendingApplies(Budget)` validates each result (same stale rules as before:
    desired/LOD/ops count for generation, record serial for remesh), picks the most important one
    (lowest priority: nearest to the focus; collision remeshes first) and applies at most **1 chunk
    per frame while moving** (IsStreamMoving: focus velocity >100 cm/s or moved in the last 0.75 s) or
    `MaxChunkApplyPerTick` (2) while idle.
  * **Deferred unload**: `RemoveUndesiredChunks()` only queues keys; `PumpPendingRemovals(Budget)`
    unloads at most one chunk per frame while moving (vegetation HISM removals, chunk actor/PMC
    destroy, water unload). Applies and removals share the same per-frame heavy budget.
  * **Predictive streaming focus (pre-warm)**: `SetStreamFocus()` estimates the horizontal focus
    velocity (smoothed over ~0.12 s, reset on teleports) and leads the desired-chunk disc centre by
    `velocity * 1 s` (clamped to 700 cm). `RefreshDesiredChunks()` builds the XY disc around this view
    centre (LOD/priority relative to it), so the chunks the pawn is about to enter are generated,
    meshed and applied **before** the boundary crossing. The Z window per column, the hydrology
    water-surface/bed fix, the 3×3×2 pawn-gate Z window, collision radius and priorities stay anchored
    to the actual focus chunk (`Focus = StreamFocusChunk`); the 3×3×2 guard tests the column's
    distance from the actual focus chunk. `RefreshAllChunkCollision` / `PrimeArea` are unchanged
    (spawn still primes synchronously).
  * `MaxChunkApplyPerTick` (default 2) is now actually honoured; idle budget = that value.
* Integrator's `RefreshDesiredChunks` fix is intact (hydrology 5-point column samples for water
  surface/bed Z bounds + 3×3×2 focus neighbourhood Z window). No persistence/collision/water code was
  changed; their per-apply cost is simply spread across frames. `UExoChunkMeshComponent` (voxel-owned)
  is untouched.

### Measurements after (RTX 2070 SUPER, i5-13490F, 1920×1080 windowed, seed 12346, Medium preset)

Method: `UnrealEditor.exe ... -game -windowed -ResX=1920 -ResY=1080 -ExoPerfLog`, warm until stable,
then 3 × `hold w 6000 ms` + 1 × `hold s 5000 ms` (back-step over a boundary) with 1.2 s pauses;
CSV `Saved/Profiling/ExoPerf.csv` (`ExoPerf:` lines). **Important**: the new UI settings layer
(`UExoUISubsystem::StartGameplay`, UI-FOUNDATION) overrides `r.ViewDistanceScale` → 1.0,
`r.Shadow.Virtual.ResolutionLodBiasDirectional` → 0 and `r.AntiAliasingMethod` → 4 (TSR) by default
(from `Saved/Config/.../GameUserSettings.ini [ExoWorld.Settings]`), undoing the Medium renderer
preset (0.6 / 2.0 / TAA) and dropping the frame rate to ~20–57 FPS. For the measurements below the
three `[ExoWorld.Settings]` values were set to the Medium equivalents (`ViewDistance=0.6`,
`ShadowQuality=0` → VSM bias 2.0, `AA=1` → TAA) so `r.AntiAliasingMethod=2`, `viewScale=0.6`,
VSM bias 2/2 in the log. This UI default mismatch still needs a fix in `UI/*` (not owned by LF).

| Window (world s) | State | avg ms | FPS | 1 % low | p99 ms | max ms | >16.7 ms | >25 ms | GT ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 13.55 | walking (w 6 s) | 8.25 | **121.2** | 105.0 | 9.52 | 14.21 | **0** | **0** | 2.44 |
| 16.55 | walking | 8.58 | **116.6** | 100.8 | 9.92 | 11.58 | **0** | **0** | 2.41 |
| 19.56 | walking | 9.35 | **107.0** | 92.9 | 10.77 | 11.84 | **0** | **0** | 2.78 |
| 22.56 | walking | 8.92 | **112.1** | 100.5 | 9.95 | 10.86 | **0** | **0** | 2.32 |
| 25.57 | walking | 9.16 | **109.2** | 91.5 | 10.93 | 11.82 | **0** | **0** | 2.83 |
| 28.57 | walking | 8.82 | **113.5** | 96.7 | 10.34 | 12.63 | **0** | **0** | 2.76 |
| 31.58 | walking | 7.88 | **127.0** | 101.6 | 9.84 | 10.61 | **0** | **0** | 3.13 |
| 34.58 | walking (back-step s 5 s) | 6.70 | **149.3** | 114.6 | 8.72 | 11.74 | **0** | **0** | 3.05 |
| 37.59 | walking / settle | 7.83 | **127.7** | 85.9 | 11.64 | 14.23 | **0** | **0** | 4.07 |
| 40.60 | settle | 7.63 | **131.1** | 79.0 | 12.66 | 14.86 | **0** | **0** | 4.02 |

* **Hitch result**: across ~28 s of continuous walking including 3 forward chunk-boundary crossings
  and a 5 s back-step crossing: **0 frames >16.7 ms, 0 >25 ms**, max frame 14.86 ms (was 25–43 ms,
  1–2 frames >25 ms and 8–12 frames >16.7 ms per 3 s before). 1 % low while walking 86–115 FPS
  (was 42–69). Game thread 2.3–4.1 ms while walking (was 5.4–6.1 ms).
* **Spawn FPS** (Medium 1080p, standing): avg 8.0–9.3 ms → **107–121 FPS** (target ≥100; old Medium
  pass: 101.6 FPS). Overall run average at spawn 7.6–9.3 ms = 107–131 FPS.
* Windows at world t=4.5–7.5 s are startup/shader/texture streaming (0.4–1 FPS for the first frames,
  as before; the start-up banner disappears after ~8 s). One isolated 80.4 ms frame appears at the
  t=43.6 s window (>2 s after the last back-step ended, during stop/kill / other agent QA process),
  not during walking.
* Caveat: other agents' UE QA processes were running during part of the session (the run started in a
  quiet window; one other game process appeared ~17 s later and was still loading, so the numbers are
  at worst conservative). A repeat run is reported in `STAGE_3_1_PERFORMANCE.md` §8 (the repeat was
  started while two other agents' QA processes were active and is therefore not used for numbers).
* **Far-from-spawn check** (integrator's `RefreshDesiredChunks` hydrology/focus Z-window fix kept):
  launched with `-ExecCmds` teleport to (0, 0) — 43 km from spawn (`ExoTeleport: (0, 0, 4525)`,
  terrain height 4385 + 140). After the teleport the HUD showed normal gameplay (no
  "Generating world..." banner/frozen pawn), terrain/grass/trees rendered and a 5 s `W` walk worked;
  no lasting desired-chunk hole. (Player was not frozen; `-ExoPerfLog` kept reporting windows, GT
  4–5 ms, during the concurrent QA load.)

## 8. Selftest (Vegetation block, `Tests/ExoSelfTestCommandlet.cpp`)

`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout`:
vegetation block updated for the pack-driven layer (no old trees):

* Species registry: all 13 species defined; kinds classify trees/shrubs/grass (unchanged).
* New check: Light Foliage mapping covers grass/shrubs only — 21 entries (13 grass incl. 1 flower
  variant, 8 shrub), no entries for the 6 old tree species, derived MI path resolution
  (`MI_Grass_04` → `MI_LF_Grass_04`, dry far → `MI_LF_Dry_Grass_04_Far`, `MI_Shrub`,
  `MI_Branch_Far`, unknown → empty).
* Spawn sample (seed 20261227, 5×5×2 = 50 chunks, 36 non-empty):
  * **0 trees** (old layer disabled), 161 shrubs, **2966** grass clumps (max/chunk 403, 4 chunks ≥ 250),
    9.55 ms/chunk incl. terrain gen; ownership errors 0, air/ground violations 0 (161 shrub probes).
  * Species mix: meadow/tall/dry 1527/1027/412; decorative flowers (meadow variant 4) 68.
  * Green correlation: grass anchors (n=1483) mean Green 0.891 (Dry 0.273, 0.4 % at Green<0.05) vs
    random soil 0.512; 250 cm quadrats: lush 1.58 vs bare 0.06 clumps.
  * Strict subset: densest chunk (403 clumps) at grass density 0.5 keeps 195 identically (0 missing,
    0 field mismatch), density 0 removes all.
  * Shrubs: low/thicket/tall/broad 31/42/33/55; on green 121, in lush 101, of which 49 low/broad.
  * Surface coupling: unit normals, mean embed 4.98 cm, 0 floating (SDF(base) ≤ 1.5 cm), 0 bad normals.
  * Dig test: 260 cm sphere dig at a tuft; regenerate box → 42 tufts in 0.64 ms, identical to full
    `GenerateChunk` on the dug terrain (0 mismatch), bit-deterministic (0), no dup IDs, 0 floating /
    in carved air, 0 untouched tufts changed; regrowth lowered on the crater floor.
* Result of the last run (log `Saved/Logs/ExoWorld_selftest_lf3.log`, binary rebuilt 17:46):
  **116 checks, 0 failures** (exit 0); generation 6.27 ms/chunk avg in the final run (9.55 ms/chunk
  in the earlier concurrent-QA run). The vegetation block contributes 4 new/first checks (mapping,
  old-tree removal, dense cover/flowers) plus the updated green-correlation/quadrat/shrub/
  surface-coupling/dig checks; total grew from 90 → 116 together with the other agents' blocks
  (Stage 4 core, Stage 4 trees).

## 9. QA artifacts (windowed 1920×1080, Medium, `SkipMenu=1`, seed 12346)

* `Docs/Screenshots/stage4_light_foliage_spawn_1080p.png` — spawn view: HUD (compass, network pill,
  stats, hotbar, axe), Black Alder trees, Light Foliage meadow/straw/flowers, clean frame (no
  "Preparing textures" banner).
* `Docs/Screenshots/stage4_light_foliage_spawn_b_1080p.png` — same camera 0.4 s later (wind check).
* `Docs/Screenshots/stage4_light_foliage_walk1..3_1080p.png`, `stage4_light_foliage_backstep_1080p.png`
  — after 6 s `W` walks (forest edge, under canopy, hillside) and after the 5 s `S` back-step.
* Animation check (stationary camera, 0.4 s apart, PNG diff): HUD area mean |Δ| = 0.11 (capture is
  pixel-stable); grass region lower-right mean |Δ| = 3.48 (9.4 % pixels >8/255, p99 41); close
  foreground clumps/flowers mean |Δ| = 6.4–8.7; 0.8 s pair similar (2.86) — continuous gentle sway,
  no twitch, trees (Black Alder) also move. Far ring is static.
* Log warnings/errors: none from vegetation/materials (all 7/7 species loaded pack meshes, 21
  entries; no "default material" or missing-asset warnings). `LogExoWorld: ExoWind: Light Foliage
  SpeedTree wind source spawned` once.
* Game thread hitch / FPS numbers: §7 above (and `STAGE_3_1_PERFORMANCE.md` §8).

## 10. Known limitations / notes for integrator

* **UI display settings override Medium renderer preset** (cross-agent, not owned by LF):
  `UExoUISubsystem::StartGameplay()` pushes `r.ViewDistanceScale`, VSM LOD bias and
  `r.AntiAliasingMethod` from `[ExoWorld.Settings]` with defaults 1.0 / 2.0→"0" / 4 (TSR), which
  undoes `UExoQualitySubsystem` Medium (0.6 / 2.0 / TAA). Until UI-FOUNDATION aligns those defaults
  with the quality preset (or `ExoQuality` re-applies afterwards), Medium 1080p will be ~20–57 FPS
  instead of 107–149 FPS. For my measurements `[ExoWorld.Settings]` was set to `ViewDistance=0.6`,
  `ShadowQuality=0`, `AA=1`.
* **VRAM**: the pack's 2K masks/normals for 13 near MIs + far variants add ~150 MB of texture memory
  on top of the old foliage textures (which are no longer loaded). Running 3–4 UE game instances at
  once on the 8 GB QA card triggered "Video memory has been exhausted" (232 MB over budget) — not an
  issue for a single game instance (no such warning in the clean run).
* The pack's SpeedTree-node materials (`MI_Shrub`, `MI_Branch`, `MI_Flower_*` in the pack) are static
  on these meshes (no SpeedTree wind data); the derived MIs enable the pack's `SimpleGrassWind` branch
  for them instead. The hidden `AWindDirectionalSource` is kept in sync for completeness.
* Derived MIs are generated assets under `/Game/Vegetation/LF` (git-tracked or regenerate with
  `Scripts/vegetation/build_light_foliage_assets.py`, idempotent; report in
  `SourceArt/LightFoliage/light_foliage_build_report.json`). `/Game/Light_Foliage` must stay in
  `DirectoriesToAlwaysCook` (already present in `Config/DefaultGame.ini`).
* Shrub visual footprint is larger than the old gameplay proxy; axe trace proxy was widened to
  radius `clamp(0.85·Radius + 5, 20, 150)` cm / height `min(Height, 240)` cm so the inner bush
  foliage is hittable. Species HP/damage/radius tables are unchanged.
* Old `render_manifest.json` shrub/grass sections and old assets remain on disk (unused); the new
  mapping is in code + derived MIs. Reverting is possible by restoring the old actor/manifest path.
* Streaming: startup still has the first-seconds shader/texture compile stalls (same as before);
  the hitches at chunk crossings while walking are gone in the measured run. If `ViewDistance`/
  `CollisionRadiusChunks` are raised far above defaults, the per-frame apply budget (1 while moving)
  may cause brief pop-in instead of spikes.
* Selftest: 116 checks / 0 failures at the last run (vegetation block + other agents' blocks).
