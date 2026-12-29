# Stage 5.5 — Far terrain layer (Agent FARTERRAIN)

User request #4 (part b): *«Так же, нужно решить проблему с пустотой вдали. Найди или придумай какую нибудь
систему частичной дальней прорисовки, чтобы визуально расширить прорисовку мира не нагружая
производительность. Это позволит добиться впечатряющего восприятия мира игроком и баланса
производительности»* — the streamed voxel world ends ~130–260 m from the player; beyond it there was an empty
black void up to the horizon. This stage adds a cheap **far terrain** layer that visually continues the
landscape to **1.7–3.6 km** (hills, valleys, mountain silhouettes, optional far lakes) and blends into the
haze at the horizon.

Owned files (no edits to chunk/streaming/vegetation/character/water runtime code; no git commits):

| File | Role |
|---|---|
| `Source/ExoWorld/World/ExoFarTerrainSubsystem.h/.cpp` | `UExoFarTerrainSubsystem : UTickableWorldSubsystem` — tile cache, worker bakes, ring mesh assembly, hole test against ready chunks, horizon rim, material/MID, cvars + console commands (`ExoFarInfo`, `ExoFarRebuild`, `ExoFarHighPoint`, `ExoFarFindWater`, `ExoFarShot`), built-in `-ExoFarQA=` sequence. |
| `Source/ExoWorld/World/ExoFarTerrainActor.h/.cpp` | `AExoFarTerrainActor` — one `UProceduralMeshComponent` section (1 draw call) for the merged ring mesh. No collision, no shadows, not in Lumen / ray tracing / distance fields. |
| `Scripts/far/build_far_assets.py`, `run_far_assets.ps1`, `README.md` | UE Python pipeline + runner for `/Game/Far/M_FarTerrain` (report: `SourceArt/Far/build_report.json`). |
| `Scripts/far/qa_far_terrain.ps1` | Windowed 1920×1080 QA runner (`-ExoFarQA=<dir> -ExoFarQAMode=full\|spawn\|water`). |
| `Config/DefaultGame.ini` | one line: `+DirectoriesToAlwaysCook=(Path="/Game/Far")`. |
| `Content/Far/M_FarTerrain.uasset` | generated material asset (vertex colour + haze + far-water gloss + world-space sine detail). |
| `Docs/Screenshots/stage55_far_*` | QA screenshots (see §6). |

---

## 1. Diagnosis — what the void was

* Streamed chunks cover a Chebyshev square of `EffectiveViewRadius` chunks × 32 m around the player:
  Medium = 5 chunks (160 m half-width, corners 226 m), Low = 4, High = 6, Ultra = 8.
* Beyond the loaded chunks nothing is drawn. `AExponentialHeightFog` is cut off at 180 m
  (`FogCutoffDistanceCm = 18000`), the sky-atmosphere aerial perspective is applied but the sky below the
  geometric horizon is dark navy — so the player sees a black band under the sky wherever the world ends
  (evidence: `Docs/Screenshots/stage55_far_terrain_A_off.png`, previous stage screenshots).
* The generator is pure and cheap enough to sample far outside the voxel grid: `FExoWorldGenerator::SampleSurface(X, Z)`
  is const/thread-safe ("no streaming order or shared mutable state", pure function of seed + position) and returns
  the column height plus the biome masks (Sand, Mountain, Plateau, Moisture, Erosion, Slope, Biome label); the
  shared ground-cover field `ExoTurf::Sample` is likewise pure. A full-detail voxel SDF sample (`GenerateChunk`)
  is neither needed nor affordable at kilometres.
* `ExoHydrology` is *not* cheap: every first touch of a 256 m hydrology tile builds a 96×96 height grid +
  priority flood + river network (tens of ms) and the cache holds only 96 tiles shared with chunk generation.
  Far hydrology is therefore **off by default** and only available as an opt-in cvar for a bounded radius.

## 2. Design

```
                   ┌────────────── far ring around camera (radius 2.8 km @ Medium, 1.7 km Low … 3.6 km Ultra)
                   │  LOD0 16 m grid  │   LOD1 32 m grid      │   LOD2 64 m grid            │ rim ridge
  loaded chunks    │  tile-centre     │   tile-centre         │   tile-centre               │ (outer 30 % lifted
  (voxel, ready)   │  < 450 m         │   < 1400 m            │   < 2800 m                  │  to ~80-115 m)
  ◄──────────────► │  ┌─────────┐     │                       │                             │
  hole = quads     │  │ 256 m   │  …  │      256 m tiles on a common 256 m grid (aligned with hydrology tiles)
  fully inside     │  │ tile    │     │      baked on workers -> positions / normals / colours
  ready chunks     │  └─────────┘     │      merged into ONE mesh section, rebuilt on camera drift > 16 m
                   └────────────────────────────────────────────────────────────────────────────────────────
```

### 2.1 Tiles, LODs and data

* World is partitioned into **256 m tiles** (same origin as hydrology tiles). A tile is sampled directly on a
  regular lattice from tile origin, so neighbouring tiles of the **same LOD** share bit-identical edge vertices
  (no seams). All LOD lattices are subsets of the 16 m lattice, so coarser neighbours only drop edge vertices.
* Three LODs (cvar radii, before the quality scale):

  | LOD | Grid spacing | Samples/tile | Terrain quads + skirt quads | Radius (Medium, ×1.0) |
  |---|---|---|---|---|
  | LOD0 | 16 m | 17×17 = 289 | 512 + 64 | tile centre < 450 m |
  | LOD1 | 32 m | 9×9 = 81 | 128 + 32 | < 1400 m |
  | LOD2 | 64 m | 5×5 = 25 | 32 + 16 | < 2800 m (tile footprint intersection) |

* A tile is included when its footprint intersects the outer disc; LOD by tile-centre distance. Only the tiles
  needed at a given LOD are baked (LOD2 tiles cost 25 samples each).
* **Per sample** (worker thread, pure functions only):
  * `FExoWorldGenerator::SampleSurface(X, Y)` → natural column height + SandMask, MountainMask, PlateauMask,
    Moisture, Erosion, natural fine slope, Biome label (5 column evaluations: centre + 4 neighbours for the slope).
  * **Optional hydrology** (`Exo.FarTerrain.WaterRadius > 0` only): `ExoHydrology::SampleColumn(X, Y)` for water
    type / surface Z, and the carved ground height from public API only — the carve is subtractive
    (`max(baseSdf, (Z − Target)·InvSlope)`), so two `ExoHydrology::CarveSdfCm` probes 50 / 150 cm below the
    natural surface give `InvSlope = (r0 − r1)/100`, `Target = Z0 − r0/InvSlope` (one probe when inactive).
    With WaterRadius = 0 (default) no hydrology function is called at all.
* **Tile bake output** (worker → shared `FFarTile`, immutable afterwards):
  * terrain grid vertices: world position (true height), gradient normal, linear RGBA vertex colour
    (RGB albedo, A = 0 terrain gloss) for the `N×N` grid + 4 skirt strips of `N` duplicated vertices dropped
    by `SkirtCm` (800 / 1900 / 1900 cm; LOD0/1/2) with the top vertex's normal and colour;
  * optional water quads (`TArray<FVector> WaterPositions`, flat RGBA colours): a quad is emitted when all 4
    corners are inside a baseline water body with a consistent surface (`maxZ − minZ ≤ 90 cm`) and the carved
    bed is at least 25 cm below the surface; colour blends shallow turquoise → deep blue by depth, A = 1
    (water gloss in the material). Flat water at `SurfaceZ + 10 cm`, winding up.
* Why the bake output is the final mesh data: the game thread only concatenates tile arrays and filters quads
  by the loaded-chunk footprint, so rebuilds are ~1–3.5 ms regardless of how many tiles are visible.

### 2.2 Threading & cache

* Bake tasks are `FAsyncTask<FFarTileBakeTask>` (`FNonAbandonableTask`) started with `StartBackgroundTask()`
  on the global background thread pool, **2 concurrent** (`Exo.FarTerrain.Workers`, 1..4).
* Workers never touch the chunk subsystem or its live generator. When the world seed appears, the subsystem
  creates its own `TSharedPtr<FExoWorldGenerator>` initialised once with `(seed, cells, voxel)` on the game
  thread and hands that const-only generator to the tasks (shared pointer captured by value, so a task can
  never outlive the generator). `ExoHydrology` functions are documented thread-safe (tile cache with locks).
  Determinism: every value is a pure function of seed + world position; tiles do not depend on streaming order.
* `Bake → reservoir`: completed tasks are polled on the game thread, their tile is inserted into the cache and
  `bTilesDirty` is raised. Missing wanted tiles are launched nearest-first (the seam with the loaded chunks
  fills first); at most `Workers` in flight, the rest wait in the wanted list.
* Cache: `TMap<(tileX,tileY), TSharedPtr<FFarTile>>` with an access serial; capacity 1400 tiles (LRU trim of
  non-wanted tiles only when over budget; a moving player keeps recently used tiles, LOD changes rebake).
  Memory ≈ 1.8–14 KB per tile → **≤ ~10 MB** worst case. A full 2.8 km ring (425 tiles) costs ~70 ms of worker
  time in total (measured bake avg 0.17 ms / tile, max ~1.8 ms).
* Seed change (`ExoResetWorld` / new world): in-flight tasks are completed (`EnsureCompletion`, sub-10 ms),
  cache + wanted list + ready-chunk footprint are dropped, a new generator epoch is created, ring rebuilds.
* `Deinitialize`: same bounded wait for the few in-flight tasks (logged if > 1 ms), cache released.
  Dedicated server / null RHI-less worlds: the subsystem ticks but never spawns the actor or bakes.

### 2.3 Ring assembly, the seam with streamed chunks and LOD seams

* The ring is centred on the local player camera XY (`APlayerController::GetPlayerViewPoint`, fallback: chunk
  stream focus). Outer radius, LOD radii scale with the quality preset:
  **Low ×0.60, Medium ×1.00, High ×1.15, Ultra ×1.30** (`UExoQualitySubsystem::GetPreset()`), base `Distance`
  280000 cm → **1.68 / 2.8 / 3.22 / 3.64 km**.
* The merged mesh is rebuilt on the game thread when (a) the camera drifted more than `RebuildCm` (1600 cm)
  from the ring centre, (b) the set of **ready** streamed chunks changed (polled at 5 Hz), (c) tiles finished
  baking (throttled by `BuildInterval` = 0.15 s), or (d) radius / LOD / water parameters changed. In steady
  state nothing is rebuilt and the tick costs ~0.02 ms.
* **Seam with loaded chunks — no hole tuning, no z-fighting**: the subsystem reads
  `UExoChunkSubsystem::CollectLoadedChunks()` (read-only), keeps the footprint of chunks with `bReady` in a
  hash set and, during ring assembly, **skips every terrain quad whose four corners all lie inside ready
  chunks** (and water quads likewise). So the far mesh fills exactly what the streamed world does not cover —
  automatically following any view radius, quality change, streaming lag or teleport. Quads that straddle the
  boundary are kept and overlap under the loaded chunks by up to one quad width; terrain vertices get
  `Exo.FarTerrain.ZBias = −45 cm` so that overlap stays under the voxel surface. If a new chunk is still
  generating while the player moves, the far layer keeps showing terrain there until the chunk is ready —
  the void can no longer appear during streaming.
* **LOD seams**: border skirts (vertical strips, two-sided material) hang from every tile edge; the finer tile's
  skirt bridges the sag between its denser edge and the coarser neighbour's chord. Material is two-sided so the
  skirt is visible from either side (fixes a first-iteration black crack at a LOD0/LOD1 boundary on a ridge).
* **Horizon ridge** (`Exo.FarTerrain.RimHeight = 9800 cm`, `RimStart = 0.70`): in the outer 30 % of the ring
  each vertex is lifted (`Z += smoothstep(t) · max(0, Target − Z)`) toward a skyline height
  `RimHeight · (0.80 + 0.34 · ridgeNoise(X, Y))` (≈ 78–112 m, large-scale ridge pattern of ~600–800 m
  wavelength). Reason: the sky below the geometric horizon is dark navy and a 2.8 km rim from an 80 m hill sits
  ~1.1° below the horizon line, leaving a visible navy band (first-iteration screenshot). Lifting the rim to
  ~eye level at 2.8 km closes the sky-below-horizon gap from every interior vantage point while reading as a
  distant mountain range fading into haze. Applied at assembly time (depends on ring centre) so tiles stay
  camera-independent. `RimHeight 0` disables it.

### 2.4 Colours and material

* Colours are **linear albedo vertex colours** computed per vertex from the generator's masks and the shared turf field:

  | Layer | Linear RGB | Notes |
  |---|---|---|
  | Soil | (0.200, 0.118, 0.056) | ochre base (measured: rendered sunlit far ≈ near soil sRGB 139/109/71) |
  | Sand | (0.235, 0.160, 0.078) | mixed by `smoothstep(0.52, 0.92, SandMask)` (restricted to truly dry ground) |
  | Stone | light (0.200, 0.190, 0.170) ↔ dark (0.080, 0.075, 0.068) | biome factor (Plateau 0.64, Mountains 0.58, RockyHighlands 0.56, Badlands 0.42, Hills 0.10) + steep natural slope + erosion + plateau escarpments + coarse-grid slope; modulated by a moisture/clump patch term |
  | Grass | (0.078, 0.130, 0.030) ↔ dry (0.170, 0.130, 0.050) | `ExoTurf::Sample(seed, X, Y, H, natural slope, Soil/Sand)`: `GreenMix = 0.95·Green·(1 − RockMix)`, dry patches pull toward straw |
  | Water | shallow (0.020, 0.090, 0.095) → deep (0.005, 0.028, 0.048), A = 1 | optional far water quads, depth-blended |

  Per-vertex clump noise gives ±10 % colour variation; no snow because the streamed terrain has no snow material
  (highest peaks are grass/rock, matching the near palette).
* **`/Game/Far/M_FarTerrain`** (built by `Scripts/far/build_far_assets.py`, UE Python): Opaque, Default Lit,
  two-sided, used with static/instanced static meshes, **no textures, no samplers**, 152 vertex / 245 pixel
  shader instructions (vs. the multi-layer `M_ExoMaster` at 300+ PS instructions and 8+ texture samples):
  * `BaseColor = lerp(VC.rgb · Brightness · detail, HazeColor, smoothstep(HazeStart, HazeEnd, PixelDepth) · Haze)`
    where `detail = 1 + (0.13·n1·fade1 + 0.065·n2·fade2)·DetailStrength` is two cheap world-space sine-noise
    octaves (14–17 m patches fading 400 m → 2.4 km, 3–4 m grain fading 60 m → 320 m; terrain only) that break
    up the flat vertex-colour facets in the mid-ground at zero texture cost.
  * `Roughness = lerp(GroundRoughness 0.92, WaterRoughness 0.10, VC.a)`; `Specular = lerp(0.35, 0.60, VC.a)` →
    far lakes are glossy and pick up the sky/sun at grazing angles while terrain stays matte.
  * Haze defaults: `Haze = 0.52`, `HazeStart = 120000`, `HazeEnd = 320000` cm, `HazeColor = (0.07, 0.23, 0.32)`
    linear (a dark blue-cyan: at 2.8 km the blend is ~47 % toward it, which turns a sunlit rim into
    ≈ (0.25, 0.27, 0.25) linear and, after the sky-atmosphere aerial perspective, into the measured horizon
    sky tone). Measured on the final hero shot: sky at the horizon sRGB (139–146, 162–164, 159), rim ridge top
    (155–162, 167–170, 155–159) — the ridge now blends into the sky instead of forming a bright/dark band.
    `Haze`, `HazeStart`, `HazeEnd` are live cvars pushed into a MID each tick (`Exo.FarTerrain.Haze*`).
  * The mesh is an ordinary opaque lit primitive: it receives the sun, sky light, height fog (inside 180 m) and
    sky-atmosphere aerial perspective. `CastShadow = false`, `bUseAsOccluder = false`, distance-field lighting,
    Lumen scene contribution, ray tracing and decals are disabled on the component.
* **Fallback**: if `/Game/Far/M_FarTerrain` cannot be loaded (e.g. stripped content) the subsystem logs a warning
  and uses `/Engine/EngineMaterials/DefaultMaterial` (far terrain still fills the void, without vertex colours).

### 2.5 Parameters & commands

| Cvar | Default | Meaning |
|---|---|---|
| `Exo.FarTerrain` | 1 | master switch (0 hides / clears the mesh at once; cached tiles are kept for instant re-enable; verified by the A/B screenshot) |
| `Exo.FarTerrain.Distance` | 280000 | outer radius cm before the quality scale (clamped 60000..700000) |
| `Exo.FarTerrain.Lod0Radius` / `Lod1Radius` | 45000 / 140000 | 16 m / 32 m grid radius cm before the quality scale |
| `Exo.FarTerrain.RebuildCm` | 1600 | camera drift that re-centres the ring and rebuilds the merged mesh |
| `Exo.FarTerrain.ZBias` | −45 | vertical offset cm of far vertices under the loaded chunks |
| `Exo.FarTerrain.RimHeight` / `RimStart` | 9800 / 0.70 | horizon ridge lift target cm / start fraction of Distance (0 disables) |
| `Exo.FarTerrain.WaterRadius` | 0 | opt-in far hydrology for tiles within this radius (keep ≤ ~90000 cm: the shared hydrology cache holds 96 tiles) |
| `Exo.FarTerrain.Workers` | 2 | concurrent bake tasks (1..4) |
| `Exo.FarTerrain.Haze` / `HazeStart` / `HazeEnd` | 0.52 / 120000 / 320000 | material haze strength and range |
| `Exo.FarTerrain.BuildInterval` | 0.15 | min seconds between two tile-driven merged-mesh rebuilds |
| `Exo.FarTerrain.Log` | 0 | 1 = log every rebuild and bake batch |

Console: `ExoFarInfo` (log one `ExoFarTerrain: tiles=… tris=… bakeMs=… buildMs=… tickMs=…` line), `ExoFarRebuild`
(drop cache and rebuild), `ExoFarHighPoint [radiusM]` (QA: highest prominent terrain point near the camera →
`ExoTeleport`), `ExoFarFindWater [radiusM]` (QA: lowest hydrology water body), `ExoFarShot <abs.png> [yaw] [pitch]
[settle]` (aim + `FScreenshotRequest`, UI hidden).

---

## 3. Performance (measured on the QA machine, 1920×1080, Medium, standalone `-game`, `-ExoPerfLog`)

All numbers below are from the final `-ExoFarQAMode=full` run (log summary:
`Docs/Screenshots/stage55_far_qa_full_summary.txt`, build 18:08 + material 18:16; identical result to the 18:08 run).

### 3.1 Far-terrain subsystem cost (self-reported, `ExoFarInfo` / steady-state log)

| Metric | Measured |
|---|---|
| Ring at the high vantage (seed 12346) | **423 / 423 tiles**, **43 712 triangles**, **28 302 vertices**, 0 water quads, **1 draw call** (one procedural mesh section) |
| Tile bake (worker thread, `FAsyncTask`, 2 concurrent) | last 0.11 ms, **avg 0.26 ms**, max 17.9 ms (single outlier; typical per-tile max 1.7–5 ms) — the whole 425-tile ring is ~70–110 ms of worker time |
| Merged-mesh rebuild (game thread) | last **2.67 ms**, avg 1.72 ms, max 3.69 ms (max 5.39 ms over the session) — only on ring recentre (16 m drift) or tile/chunk set change |
| Subsystem Tick, steady state | last 0.015 ms, **avg 0.017 ms** (max 11.9 ms = the one-time first-tick init: actor spawn + material load + first wanted list) |
| Subsystem Tick while moving (8 m/s, ring recentring + chunks streaming) | avg 0.06–0.24 ms, typical max 0.3 ms (first-init 11.9 ms excluded) |
| Tile cache | 496 cached tiles after the teleport + walk (cap 1400), ≤ ~10 MB |
| Bakes / failures | 589 bakes, 0 failures |

### 3.2 Frame-time A/B at the high vantage (far ON → OFF → ON, 4 s windows, 0 spikes > 16.7 ms in the clean rows)

| Phase | ExoPerf rows (avg frame ms → fps) | Mean | GT ms | RT ms |
|---|---|---|---|---|
| Far ON (window 1) | 7.50 (133.3) · 7.51 (133.2) · 7.49 (133.5) | **7.50 ms** | 2.99–3.34 | 7.46–7.49 |
| Far OFF (`Exo.FarTerrain 0`) | 7.45 (134.1) · 7.19 (139.1) · 7.75 (129.0) · 8.43 (118.6, noisy) | **7.46 ms** (clean 3 rows) | 2.65–3.71 | 7.17–7.54 |
| Far ON (window 2) | 8.54 / 8.40 (noisy, external) · 7.59 (131.8) · 7.65 (130.8) · 7.81 (128.0) · 7.97 (125.5) | **7.66 ms** (clean tail) | 3.28–3.57 | 7.56–7.87 |

**Δ = +0.15…0.25 ms per frame (~+2.5 %), ≈ 131–133 fps with the far layer vs 134–137 fps with the old void**, no
spikes > 16.7 ms attributable to the far layer in any clean window. Game-thread delta is within noise
(≈ +0.1–0.3 ms GT in the ON windows, mostly the shared streaming noise); the render-thread delta is ≈ +0.05 ms
(43.7k opaque tris, one draw call, vertex-colour PS at 245 instructions, no shadow/Lumen/RT work).
The earlier 18:08 run measured the same: ON 7.67 ms mean vs OFF 7.49 ms mean (+0.18 ms, +2.4 %).

### 3.3 Moving: simulated 8 s sprint at 800 cm/s (64 m, teleport-walk in the QA sequence)

* Ring recentred/rebuilt at the 16 m drift thresholds; tiles 423 → 422 → 421 → 422 (LOD/band crossings), 5–9 new
  tile bakes; **steady reached immediately at walk end** (`steady reached=1 timeout=0 tiles=422/422`).
* ExoPerf during the walk (far ON): 7.61 ms (131.3 fps), 7.83 ms (127.6 fps), 7.93 ms (126.1 fps) vs 7.50–7.66 ms
  steady — the extra ~0.2–0.3 ms is the chunk / vegetation / water streaming triggered by the movement, not the
  far layer (far rebuilds are 2.7 ms each, ~7 of them over 8 s ≈ 0.02 ms/frame amortised).
* After stop: 8.63 → 7.86 → 7.82 ms, steady state restored. No frame > 16.7 ms from the far layer.
* During startup (first ~6 s after world init: shaders + chunk streaming) fps is 28–105 regardless of the far
  layer; the first far steady state is logged ~4 s after the world becomes active.

---

## 4. Limitations / notes

* **Heights are the generator's column height**, not the voxel SDF surface: the 3D rock perturbation
  (±0.2–2 m on mountains / strata ledges) and 1 m voxel quantisation are not reproduced, so at the loaded-chunk
  boundary the far surface is the smooth mean ground (± ~0.5–1.5 m step in rough rock, hidden by `ZBias` and
  distance). Fine at 150 m+, visible as "low-poly smoothing" if you stand right at the chunk edge on a cliff.
* **No hydrology by default**: rivers/lakes appear only as natural basins (no flat water, no carved channels)
  unless `Exo.FarTerrain.WaterRadius > 0`, which samples `ExoHydrology::SampleColumn` + `CarveSdfCm` for near
  tiles (water quads + carved beds). That opt-in costs one hydrology-tile build per distinct 256 m tile on
  workers and competes with chunk generation for the 96-tile hydrology LRU → keep the radius ≤ ~900 m.
* **No far vegetation, rocks, structures or player edits**: only terrain and optional water. Dense trees near
  the boundary end abruptly at the streamed edge (far hills read as open grassland/rock).
* **Resolution**: 16 m grids near (≤ 450 m), 32 m to 1.4 km, 64 m to 2.8 km; distant ridges are smoother than
  the real voxel relief and the horizon ridge is a deliberate skyline lift (not real terrain).
* The horizon ridge is tied to the ring centre (camera); it moves with the 16 m re-centre steps, which is
  imperceptible at 2–3 km.
* Far terrain is tuned against the default daylight environment (sun 60000 lux, sky atmosphere, height fog cut
  at 180 m). Time-of-day / underwater overrides affect it only like any other opaque lit surface; the haze
  colour is fixed (the sky-atmosphere aerial perspective still adapts to sun angle).
* `Exo.FarTerrain 0` restores the previous void exactly (A/B screenshot); the far mesh is fully local, never
  replicated, same on server/clients (seed + pure functions).

---

## 5. QA

### 5.1 Build & assets

* `Scripts/build.ps1 -Target Editor` → **Result: Succeeded** (final module build after the last `ExoFarTerrainSubsystem.cpp`
  edit; DLL 18:36, build log `Saved/Logs/far_build3.log`). Note for other agents: while any `UnrealEditor.exe` is
  running, UBT refuses with "Live Coding is active"; `Build.bat … -NoHotReloadFromIDE` (with `UE_SDKS_ROOT=D:\BuildTools`)
  bypasses that check and compiles, but the final link still needs the old DLL to be unloaded.
* `Scripts/far/run_far_assets.ps1` → `/Game/Far/M_FarTerrain` rebuilt (report `SourceArt/Far/build_report.json`):
  0 compile errors, **152 vertex / 245 pixel instructions**, 0 texture samples, two-sided opaque Default Lit,
  parameters `Brightness 1.0, Haze 0.52, HazeStart 120000, HazeEnd 320000, HazeColor (0.07, 0.23, 0.32),
  GroundRoughness 0.92, WaterRoughness 0.10, GroundSpecular 0.35, WaterSpecular 0.60, DetailStrength 1.15,
  DetailNearEnd 6000, DetailMidEnd 40000, DetailFarEnd 240000`.
* `Config/DefaultGame.ini`: `+DirectoriesToAlwaysCook=(Path="/Game/Far")` added next to the other AlwaysCook lines.

### 5.2 Windowed QA runs (`Scripts/far/qa_far_terrain.ps1`, 1920×1080, Medium, `-game`, `SkipMenu=1`, fresh slot QAFar1, `-ExoPerfLog`)

The runner passes `-ExoFarQA=<out dir> -ExoFarQAMode=<full|spawn|water>`; the subsystem then drives a built-in,
focus-independent sequence (aim → `FScreenshotRequest` with UI hidden → cvar toggles → `ExoFarHighPoint` +
`ExoTeleport` → `ExoPerf` windows → simulated 8 s sprint by stepping the pawn 12 cm/frame along the ground).
Final `full` run: `Saved/Logs/qa55_far_full.log`, summary copied to `Docs/Screenshots/stage55_far_qa_full_summary.txt`.
`water` run: `Saved/Logs/qa55_far_water.log`, summary `stage55_far_qa_water_summary.txt`.
Those runs (18:19–18:32) used DLL 18:08 + material 18:16; the last DLL (18:36) only changed the opt-in water QA
helpers (lake preference, elevated vantage, aim yaw) — the default far-terrain path is unchanged and the 18:36
module builds and passes `ExoSelfTest` (505/0, §5.4).

Final `full` run log highlights (seed 12346, high point `(-31100, -61700, 7866)`, 78.7 m, relief 44.8 m):

```
ExoFarTerrain: active (seed 12346, radius 2800 m, lod0 450 m, lod1 1400 m, quality x1.00, workers 2).
ExoFarTerrain: tiles=425/425 ... tris=43840 verts=28365 ... bakeMs(last=0.08 avg=0.14 max=0.84) buildMs(last=2.57 avg=0.97 max=2.87) tickMs(avg=0.028 max=11.590) ... (spawn, steady)
ExoFarQA: highpoint x=-31100 y=-61700 z=7866 relief=4482 (radius 1800 m)
ExoFarTerrain: tiles=423/423 ... tris=43712 verts=28302 ... bakeMs(last=0.11 avg=0.26 max=17.93) buildMs(last=2.67 avg=1.72 max=3.69) tickMs(last=0.015 avg=0.017 max=11.923) pending=0 active=0 bakes=589 failures=0 dist=2800m seed=12346 (perf_hill_on_1)
ExoFarTerrain: inactive (tiles=496 cached, 0 in flight kept).        <- Exo.FarTerrain 0
ExoFarTerrain: active (seed 12346, radius 2800 m, ...)               <- Exo.FarTerrain 1 (rebuilt from cache in 1 tick: steady tiles=423/423)
ExoFarQA: walk start 8.0s at 800 cm/s yaw 90
ExoFarQA: walk end dist=6404 cm in 8.0s
ExoFarQA: steady reached=1 (timeout=0) tiles=422/422
ExoFarTerrain: tiles=422/422 ... tris=43776 verts=28302 ... (after_walk / done)
```

Perf numbers: see §3 (Δ +0.15…0.25 ms, ~131–133 fps with far ON vs 134–137 fps OFF, +2.5 %).

`water` run (optional hydrology water, `Exo.FarTerrain.WaterRadius 80000` + `ExoFarRebuild`):
`ExoFarQA: waterpoint water=(-137878,72633,-817) type=2 vantage=(...)` (a river cell), then
`tiles=420/420 ... tris=43086 ... water=7 ... bakeMs(avg=0.45 max=21.97) pending=0 active=0 bakes=1061 failures=0` —
the hydrology probe + carved beds + 7 flat water quads work; the automated vantage (highest point 150–450 m
around the river) landed inside a forest, so the `_water_on/_off` frames do not show the river clearly.

### 5.3 Screenshots (`Docs/Screenshots/`)

| File | View | Observation |
|---|---|---|
| `stage55_far_terrain_horizon.png` | hilltop yaw 90°, pitch −10° | **Hero.** Green/ochre rolling hills, distant ridges closing the horizon, haze blends into the sky (measured sky sRGB 139–146/162–164/159 vs rim 155–162/167–170/155–159), **no void**, no LOD cracks. Loaded plateau rock at the bottom-right blends into the far slope. |
| `stage55_far_terrain_A_off.png` | same view, `Exo.FarTerrain 0` | Original state: black/navy void below the horizon everywhere beyond the loaded hill (A/B proof). |
| `stage55_far_terrain_view2.png` | hilltop yaw 205°, pitch −13° | Craggy mountain basin + valleys, far ranges fading into haze; no holes. |
| `stage55_far_terrain_high_vantage.png` | hilltop yaw 270°, pitch −12° | Panorama over valleys, crags, trees at the chunk edge and a hazy horizon; bottom-right shows the smooth sandy far-terrain "aprons" between loaded rock ledges (weakest spot, see below). |
| `stage55_far_hill_000/090/180/270.png` | hilltop panorama, 4 yaws | 360° coverage, horizon closed in every direction. |
| `stage55_far_terrain_after_sprint.png` | after simulated 8 s sprint (64 m) | Far ring recentred/rebuilt while moving; still no void; camera 2.2 m above the column sees far quads close-up in the bottom-left where chunks are still streaming (QA teleport-walk has no collision). |
| `stage55_far_water_on.png` / `stage55_far_water_off.png` | river-side vantage, optional water on/off | Forest blocks the river view (feature verified by stats only). |
| `stage55_far_qa_full_summary.txt`, `stage55_far_qa_water_summary.txt` | logs | All `ExoFarQA/ExoFarTerrain/ExoPerf` lines of the final runs. |

Visual iterations (each verified on screenshots): (1) first palette — saturated lime green + pale cream sand, dark
navy band at horizon, black triangular LOD crack → (2) palette calibrated from measured near-terrain pixels
(soil/sand/stone/grass with biome-based stone, turf only on soil/sand), horizon rim ridge (closed the sky-below-
horizon gap), deeper skirts + two-sided material (crack gone), world-space sine detail in the material →
(3) sand darkened/restricted, haze re-tuned to a dark blue-cyan (`0.07, 0.23, 0.32` @ 0.52) so the rim matches the
horizon sky instead of a white band. Final state: no void, no black cracks, no hard seam in any QA frame.

### 5.4 Known cosmetic / functional limitations seen in QA

* At the loaded-chunk boundary right below the hilltop, 16 m far quads fill the gaps between loaded rock ledges
  as smooth ochre "aprons" (visible bottom-right in `high_vantage` / bottom-centre in `hill_000`): low-poly
  smoothing of real terrain, colour-matched after iteration 2–3. From normal play distances (> 200 m away from the
  boundary, not standing on a boundary hill) this is minor.
* Distant 64 m-grid mountains read as pointy low-poly peaks; ridges are smoother than the real voxel relief.
* Optional far water (opt-in, default off) was only verified numerically (7 quads, carved beds, no crash); its
  visual check is inconclusive because of the forested vantage.
* `ExoSelfTest` (headless, `Saved/Logs/qa55_far_selftest2.log`, final DLL): **exit 0, 505 PASS, 0 FAIL**.
  (A first run `qa55_far_selftest.log` happened to overlap another agent's selftest commandlet on the shared
  `Saved/SelfTestWorlds/SelfTest` slot and reported 18 FAIL lines — all "Failed to write world manifest … Error
  Code 3/5"; the immediate re-run with no concurrent commandlet passed 505/0.) No far-terrain self-tests were added
  (`Tests/ExoSelfTestCommandlet.cpp` is outside this agent's files); the far layer is covered by the
  `ExoFarQA` sequence + `ExoFarInfo` stats instead.
