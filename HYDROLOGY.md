# HYDROLOGY.md — Stage 3 deterministic global hydrology (Agent A3)

Implementation: `Source/ExoWorld/Water/ExoHydrology.cpp` + internal header `Water/ExoHydrologyInternal.h`.
Public contract (unchanged): `Source/ExoWorld/Water/ExoHydrology.h`; sample type `Water/ExoWaterTypes.h` (`FExoHydroSample`).
Consumers: `FExoWorldGenerator` (carve hook + spawn avoidance), `UExoWaterSubsystem`, mesher wetness, debug/tests.

Hydrology is a **pure function of `(WorldSeed, world position)`**. It never depends on chunk streaming order,
terrain edits, runtime state or call order, so chunks, water simulation baseline cells and far visuals agree
everywhere and can be evaluated from any worker thread.

---

## 1. Grid & tiles

| Constant | Value | Meaning |
|---|---|---|
| `TileSizeCm` | 25600 cm | hydrology tile side (256 m, 32 × 8 m cells per side) |
| `HCell` | 32 | hydro cells per tile side |
| `HCellCm` | 800 cm | hydro cell (8 m) |
| `SmallPad` | 20 cells (160 m) | compute pad of the fast normal pass (72 × 72 grid, 5 184 cells) |
| `BigPad` | 64 cells (512 m) | compute pad of the big-lake pass (160 × 160 grid, 25 600 cells) |
| `QPad` | 2 cells | query ring stored in the cached tile (core + 2 cells) |
| `HBlockCells` | 64 (512 m) | base-height block cache (64 × 64 samples of `GetHeightCm`) |

* Tile `(TX, TY)` owns world cells `[TX*32, TX*32+32) × [TY*32, TY*32+32)`; cell `g` centre is
  `((g + 0.5) * 800)` cm on both axes, so coordinates are globally consistent and independent of the tile.
* Each tile is computed on a padded grid and only the `36² = 1296` cells of the core + 2-cell query ring are
  stored in the cached tile (`FHydroTile`, ~67 KB).
* Base heights come from `FExoWorldGenerator::GetHeightCm` (thread-safe `const`). One generator per seed is
  created lazily in `GetSeedState()` and cached behind a mutex. Heights are additionally cached in 512 m blocks
  (`FHeightBlock`, 64×64 floats) with a 128-block-per-seed LRU, so neighbouring tiles share samples.

### Two-pass tile build: small fast pass + big lake pass

Lake surface levels must be **flat and identical in every tile that outputs any cell of the lake**. The pass
uses the following exact trust rule:

> A filled basin (8-connected component of `FE - Hp > 0.5 cm`) is **trusted** in a compute grid when it does
> not touch the grid border. Its level then follows from an internal spill rim and is identical in every larger
> grid that contains the basin; it is accepted as a lake when its bounding box spans ≤ `LakeMaxBasinSpan = 60`
> cells (480 m), ≥ `LakeMinCells = 24` cells are deeper than `LakeMinDepthCm = 900 cm` and its deepest point is
> ≤ `LakeMaxDepthCm = 8000 cm` (80 m safety cap only). A basin touching the grid border is *untrusted*: its
> level/extent depend on terrain outside the grid and it is never used for lakes in that pass.

* **Small pass (`SmallPad = 20`)** — the normal build (D8, accumulation, rivers, compact lakes). Filled
  components that are trusted and meet the thresholds become lakes (~2 ms/tile). If a border-touching
  (untrusted) filled basin reaches the core + query ring, the tile is flagged *suspicious*.
* **Big pass (`BigPad = 64`)** — suspicious tiles are transparently rebuilt on the 160×160 grid. With 512 m of
  context every basin up to the 480 m span cap fits completely inside the grid of every tile whose core touches
  it (core cell → grid margin ≥ 64 cells > 59 + rim), so all those tiles compute the same level, extent and
  root. Only tiles inside / at the edge of big basins pay this cost (≈ 10–16 ms); ordinary tiles stay on the
  small pass.

This replaces the previous single-pass 20-cell pad, which limited lakes to 16-cell / 128 m basins and capped
depth at 6.5 m. Lake count and depth are now governed only by the thresholds above (tuned so lakes are real
deep basins: see §3 and §6 for tuning).

### Caches, memory, eviction

| Cache | Key | Entry size | Capacity | Eviction |
|---|---|---|---|---|
| Seed states | `WorldSeed` | generator + noise tables | 1 per seed | – |
| Height blocks | `(WorldSeed, blockX, blockY)` | 16 KB | 128 blocks per seed (2 MB) | LRU per seed |
| Hydro tiles | `(WorldSeed, tileX, tileY)` | ~67 KB | 96 tiles per seed (≈ 6.4 MB) | LRU per seed |

All caches are **keyed by `WorldSeed` first** (nested maps), so several seeds can be evaluated in the same
process without mixing terrain/heights (important for tests and multi-world tooling). All caches are guarded by
`FCriticalSection`s; tile/height building happens outside the lock and the result is re-checked on insertion
(duplicate work is discarded, results are identical because the build is pure). A caller may hold a
`TSharedPtr` to an evicted tile safely. Tiles are rebuilt deterministically after eviction (self-test).

---

## 2. Per-tile pipeline

Let `Dim = 32 + 2*Pad` and `Count = Dim²`.

1. **Heights + tie-break noise.** `H0` = base terrain; `Hp = H0 + 6 cm · Noise2D(X/1400, Y/1400)` (seeded from
   `WorldSeed`, 14 m wavelength). The smooth 6 cm perturbation removes exact ties / axis-aligned bias of D8.
2. **Priority-Flood + ε** (Barnes et al. 2014) on `Hp` with `ε = 0.05 cm`: boundary cells of the compute grid
   are seeded with their own height; every cell receives `FE[c] = max(Hp[c], FE[parent] + ε)`. `FE` is a
   drainable routing surface (strictly lower neighbour, ε-gradient from the spill inside filled depressions).
   `Filled[c] = FE[c] - Hp[c]` is the fill depth over the spill level.
3. **D8 steepest descent** on `FE`: receiver = neighbour with the most negative `(FE[n] - FE[c]) / dist`.
   `FE` strictly decreases along the receiver → acyclic; boundary cells may drain inward (open boundary).
4. **Flow accumulation.** Cells sorted by descending `FE`; `Acc = 1` per cell, `Acc[receiver] += Acc[c]`
   (inclusive number of upstream 8 m cells, 1 cell = 64 m²).
5. **Lakes.** Components of filled cells (`FE - Hp > 0.5 cm`), accepted with the trust rule of §1:
   not touching the grid border, bbox span ≤ 60 cells (480 m), ≥ 24 cells deeper than 900 cm, deepest point
   ≤ 8000 cm (80 m cap). Level = `min(FE over component) - ε` (flat), root = argmin `FE`,
   `RegionId = hash(seed, root global cell)`. **All** cells of an accepted basin (depth > 0) become `Lake`
   cells with `LevelOrDepth = max(0.5, level - H0)`, so the bilinear depth field reaches the natural shoreline.
   In the small pass, a border-touching component that intersects core + query ring sets `bSuspicious`.
6. **Streams and rivers.** Non-lake cells with `Acc ≥ StreamAcc = 110` are flowing water; `Acc ≥ RiverAcc = 200`
   turns `Stream` into `River`. Width/depth grow concavely and saturate quickly (`RIVERS_AND_LAKES.md` §1).
   Surface target `Smax = min(H0 - Freeboard, perpendicular bank terrain at ±half-width - 25 cm)`,
   `Freeboard = clamp(15 + 0.025·W, 15, 35) cm`.
7. **Surface smoothing and monotonicity.** `Sm = min(Smax, 0.65·Smax + 0.35·Sdown)`; pass A (upstream →
   downstream) `S[c] = min(Sm[c], min S[upstream water cells])`; pass B (downstream → upstream)
   `S[c] = max(S[c], S[receiver])` (backwater from lakes and downstream pools; deep lake levels propagate up
   inflowing rivers). **Backwater absorption:** a flow cell whose raised surface reaches its terrain
   (`S > H0 - 1 cm`) becomes a flat `Lake` cell at that level (flooded valley arm / lake inlet); every
   remaining flowing cell stays at least 1 cm below its local terrain. Rivers entering a lake are raised to the
   lake level by pass B and never float above it; their last segment tapers into the lake cell centre.
8. **Region ids.** Downstream-first: lake cells keep the component id; other cells copy their receiver's id;
   outlets hash their own cell. Flowing cells draining into a lake share the lake id.
9. **Flow direction.** Upstream-first blend `V = Acc[c]·dirD8(c) + 0.5·Σ Acc[u]·dir(u)`, normalised.
10. **Flow speed / waterfalls / bed material.** `Waterfall`: flowing cell whose downstream water surface drops
    ≥ `WaterfallDropCm = 120 cm` **and** slope ≥ `WaterfallSlopeMin = 0.15` (steep reach). Speed 20–250 cm/s.
    Flow `BedMaterial` from a 5×5-smoothed terrain gradient (`Stone` if > 0.48 else `Sand`).
11. **Smooth river centreline (`OffX/OffY`, `TanX/TanY`).** Five Laplacian smoothing iterations over the flow
    graph move the channel centre off the 8 m D8 grid; per flow cell the tile stores the offset and downstream
    tangent, evaluated with cubic Hermite segments in query/carve code.

---

## 3. Thresholds and measured coverage (final build)

Seed 20261227 (self-test), spawn `(-44600, 12700)` cm:

| Metric | Value |
|---|---|
| 1 m water cells, 5×5 chunks (160 m × 160 m) around spawn | 453 = **1.77 %** (150 stream, 303 river, 0 lake, 0 waterfall) |
| D8 link validation, 9 tiles around spawn | 338 links, 0 uphill, 0 bed errors, 0 freeboard violations (943 water cells), 0 lake level steps |
| Lakes, 2 km box (`CollectLakesInBox`) | **16 lakes**; 7×7 tile block: 3 639 lake cells (12 of 49 tiles with lakes) |
| Lake depth / radius | **max depth 18.85 m**, max radius 125 m, **13 lakes ≥ 6 m deep** (max deep-lake radius 99 m) |
| Nearest lake (and nearest deep lake) | centre `(-21119, -5367)` cm, radius 74 m, **max depth 10.22 m**, level 572 cm, 296 m from spawn (shoreline ≈ 212 m) |
| Waterfalls, 9×9 tiles (768 m around the spawn tile) | **522 cells, 330 within 1 km**; nearest `(-53200, 17200)` cm: top 1728 cm → bottom 1418 cm (drop 310 cm), 97 m from spawn, cell `(-67, 21)` |

Seed 12346 (default game seed), spawn `(-40100, 19300)` cm (clean in-process scan):

| Metric | Value |
|---|---|
| Lakes, 2 km box | **12 lakes**, all ≥ 6 m deep; max depth 31.4 m, max radius 100 m |
| Nearest deep lake (`ExoWaterLake` target) | centre `(-49483, -5935)` cm, radius 66 m, **max depth 12.0 m**, level 1643 cm, 269 m from spawn (shoreline ≈ 193 m) |
| Waterfalls, 9×9 tiles | 713 cells, 445 within 1 km; nearest `(-42800, 15600)` cm, cell `(-54, 19)`: top 1397 → bottom 1183 cm (drop 214 cm), 46 m from spawn |

Threshold history (seed 20261227, 2 km box, 7×7 lake cells):
`LakeMinDepthCm/LakeMinCells = 350/12` (old code + 20-cell pad, no depth cap): 46 lakes, 7 775 cells, 15.5 % →
`500/24`: 46 → `600/24`: 38 → `700/24`: 32 → `800/24`: 27 lakes / 5 722 cells → **`900/24` (final): 16–17 lakes /
3 639 cells (≈ 7.3 % of the 50 176 hydro cells of the 7×7 block)**. Higher thresholds → fewer, deeper lakes;
`LakeMaxBasinSpan` (60 cells = 480 m) caps the size.

---

## 4. Determinism and thread safety

* No `FMath::Rand`, no time/order/cache dependence: heights, tie noise, hashes (`ExoNoise::FNoise::Hash`),
  sorting (ties broken by grid index) and priority-queue order (ties broken by index) are deterministic.
* Every cache lookup returns an immutable `TSharedPtr` entry. Tile building uses only local buffers and
  read-only generator/noise calls (`const`).
* Caches are keyed by `(WorldSeed, tile)` / `(WorldSeed, block)` so different seeds in the same process never
  share data (fixed in the lake/waterfall follow-up).
* Lake trust rule (§1) guarantees identical flat levels for accepted lakes in every tile; the self-test checks
  lake flatness (`DebugValidateTile`), zero uphill links and 0 freeboard violations.
* Self-test checks: repeated `SampleColumn` bit-identical for 128 points (64 straddling the tile edge
  X = 25600 cm), identical again after forcing LRU eviction (100 fresh tiles), `CollectLakesInBox` identical on
  repeat, carved chunks identical to a fresh generation, shared sample planes identical to the east neighbour,
  `SampleField` identical to the carved chunk sample.

---

## 5. Performance (development machine, Development Editor)

| Operation | Time |
|---|---|
| `FExoWorldGenerator::GetHeightCm` | 0.41–0.43 µs/call |
| 512 m height block build (4096 heights) | ≈ 1.7 ms (amortised over neighbouring tiles) |
| Tile build, small pass only (heights cached) | ≈ 1.2–2.2 ms |
| Tile build, big lake pass (160×160 = 25 600 cells) | ≈ 10–16 ms (only tiles inside / at the edge of large basins) |
| 16 consecutive fresh tiles, seed 20261227 | avg **5.95 ms**, max **14.97 ms** (some tiles need the big pass) |
| 16 consecutive fresh tiles, seed 12346 | avg **6.15 ms**, max **16.30 ms** |
| 2 km lake scan (`CollectLakesInBox` / `DebugCollectLakeInfos`, 121 tiles) | 150–330 ms |
| `GenerateChunk` 32³, surface chunks, dry (no water overlap) | ≈ 4.9 ms (unchanged base generator) |
| `GenerateChunk` 32³, carved river chunk | 3.57 ms measured earlier (same carve path; carve column pass < 1 ms) |
| `SampleColumn` (tile cached) | ≈ 0.1–0.5 µs/call |
| Full self-test (90 checks, incl. hydrology block) | ≈ 17 s wall; hydrology block ≈ 1.6 s |

Targets: fresh tile ≤ ~8–10 ms average (6 ms ✓; individual big-pass tiles reach ~15–16 ms), steady cache hits
O(1), `GenerateChunk` carve ≤ ~6 ms ✓. The small pass keeps ordinary tiles fast; only big-lake tiles pay the
25 600-cell pass and they are cached in the 96-tile LRU.

---

## 6. Tuning guide (top of `ExoHydrology.cpp` / `ExoHydrologyInternal.h`)

| Constant | Current | Effect |
|---|---|---|
| `SmallPad`, `BigPad` | 20, 64 | small-pass / big-lake-pass compute pads; `LakeMaxBasinSpan` must stay ≤ `BigPad − 4` |
| `TieAmpCm`, `TieFreq` | 6 cm, 1/1400 cm⁻¹ | D8 tie-break perturbation amplitude / wavelength |
| `FloodEpsilonCm` | 0.05 cm | Priority-Flood ε (lake level = min FE − ε) |
| `LakeMinDepthCm` | 900 cm | cells deeper than this count towards `LakeMinCells` (deep-basin filter) |
| `LakeMinCells` | 24 | minimum number of > `LakeMinDepthCm` cells (24 × 64 m² = 1 536 m² of deep water) |
| `LakeMaxBasinSpan` | 60 cells (480 m) | max filled-basin bounding box (seam-safe upper bound) |
| `LakeMaxDepthCm` | 8000 cm (80 m) | safety cap only; natural basin depth is preserved below |
| `StreamAcc`, `RiverAcc`, `RiverAccSat` | 110, 200, 45 | channel initiation / river threshold / accumulation span to full size |
| `StreamWidth*`, `RiverWidth*`, `StreamDepth*`, `RiverDepth*` | 1.4–2.7 m, 2.7–6.2 m, 20–45 cm, 45–115 cm | channel geometry |
| `Freeboard*`, `BankMarginCm` | 15–35 cm, 25 cm | surface embedding below local / bank terrain |
| `BankRise`, `BankBlendStartCm`, `BankBlendEndCm` | 0.40, 60 cm, 260 cm | gentle bank slope and smooth fade into the natural terrain |
| `BankStoneSlope` | 0.48 | smoothed terrain slope above which channels/banks use Stone |
| `WaterfallDropCm`, `WaterfallSlopeMin` | 120 cm, 0.15 | waterfall classification (drop over one D8 link / slope) |
| `LakeShoreCutCm`, `LakeBedOffsetCm`, `LakeShoreNaturalRampCm`, `LakeShaveRampCm`, `LakeSandDepthCm` | 8 cm, 24 cm, 6, 30, 90 cm | lake shoreline depth field, bed offset and sand-ring depth |
| `CarveMaterialShellCm`, `CarveBedMinDepthCm` | 250 cm, 24 cm | material shell depth; minimum water depth for bed (sand) material |

---

## 7. Known limitations

* **Basins larger than 480 m or spanning > 60 cells are not filled** (safety cap for seam-safe flat levels);
  cells in such basins stay dry/river-fed. The 80 m depth cap is only a safety limit.
* **Lake thresholds are deep-lake thresholds** (≥ 24 cells deeper than 9 m): shallow ponds are not lakes with
  the final tuning. Lower `LakeMinDepthCm`/`LakeMinCells` to bring them back (e.g. 600/24 → 38 lakes; 500/24
  → 46 lakes, ~15 % of hydro cells in the 7×7 block).
* **Lake coverage** in the 7×7 spawn block is ≈ 7.3 % of hydro cells (3 639 of 50 176) from 12 tiles with lake
  cells; the 5×5 spawn meadow scan itself has 0 lake cells and 1.77 % water (rivers).
* **Tile borders.** Lake levels/extents are seam-safe by the trust rule + 60-cell span cap. Rivers entering a
  tile derive width/depth from 160 m of upstream context in the small pass; the big-pass tiles have 512 m.
  A river passing diagonally across a tile corner can still show a few single-sided 1 m columns.
* **Material boundaries are per 1 m voxel.** Bed/bank material is chosen per column (boundary at the underwater
  24 cm depth contour); in close-up from inside a shallow river bed the last sand patch can still show the
  generic 1 m voxel stair-step.
* **Waterfalls**: 120 cm + slope 0.15 over one D8 link; the waterfall cell keeps its surface below its own
  terrain (freeboard check passes); the drop is realised on the link to the downstream cell (surface top →
  lower cell surface). Steeper/thinner falls may be quantised to 8 m links.
* Tile build is ≈ 1.2–2.2 ms (small pass) / ≈ 10–16 ms (big lake pass), see §5.

---

## 8. Where to look near spawn

* **Spawn** (seed 20261227): `(-44600, 12700, 2349)` cm, dry meadow.
* **River** (seed 20261227): main river ≈ 35 m SW of spawn; self-test carved cell `(-474, 113)` at
  `X = -47350, Y = 11350 cm`, surface 1794 cm, bed 1727 cm (depth 67 cm). `ExoWaterRiver` jumps to the nearest
  baseline stream.
* **Deep lake** (seed 20261227): nearest lake / nearest deep lake centre `(-21119, -5367)` cm, radius 74 m,
  max depth 10.22 m, level 572 cm (`Z = 572 cm`), 296 m from spawn (≈ 212 m to the shore).
* **Deep lake in the game** (seed 12346): `ExoWaterLake` teleports to the shore of the lake at
  `(-49483, -5935)` cm, radius 66 m, surface 16.4 m, 269 m from spawn (stand point `(-46766, 1373, 1783)`);
  max depth 12.0 m. Verified live (`ExoWaterLake: lake r=66 m at (-49483, -5935), surface 16.4 m; teleported to
  shore (-46766, 1373, 1783), 269 m from the lake.`).
* **Waterfalls**: seed 20261227 nearest `(-53200, 17200)` cm (cell `(-67, 21)`, top 1728 → bottom 1418 cm,
  drop 310 cm, 97 m from spawn); seed 12346 nearest `(-42800, 15600)` cm (cell `(-54, 19)`, top 1397 → bottom
  1183 cm, drop 214 cm, 46 m from spawn). Use `ExoTeleport X Y` (cm) to jump there.

---

## 9. Stage 5.2 addendum — river sources, bodies, `CollectRiversInBox`

The grid, priority-flood, lake trust rule, stream/river thresholds, surface construction, carving,
waterfalls and measured counts above are **unchanged**. Stage 5.2 adds metadata computed in the same
tile pass (full description, formulas and tests: `STAGE_5_2_RIVERS.md`):

* **Headwater sources.** A flowing cell with no upstream flowing contributor and no upstream lake is
  a baseline source (`SourceId = 31-bit hash(seed, head GX, GY)`, `SourcePowerM3s = clamp(0.002 ·
  Acc[head], 0.05, 25) m³/s`, `SourceHeadZcm`, `SourceGX/GY`, `bIsSourceHead`). Every flow cell
  inherits the dominant (largest `Acc`) upstream source; `DischargeM3s = 0.002 · Acc[c]` accumulates
  all merged tributaries. Lake outflows have `SourceId = 0` (fed by the lake) and report
  `clamp(0.002 · Acc)` as power.
* **River bodies (`RegionId`).** Flow cells get a river-body id distinct from lake ids:
  `Hash16(seed, lakeRegionId)` when the river reaches a lake in the padded grid (stable across tiles),
  otherwise `Hash16(seed, outletCell)` for the rare outlet/terminal pool. Tributaries that merge
  share the body id; lake cells keep their own ids. `FExoHydroSample::SourceId` carries the dominant
  source of a flowing column (0 for lakes / non-water).
* **Capacity metadata.** `HeadDropCm`, `TerminusSteps`, `SlopeCapacityCm` (safe per-cell steady
  gradient keeping the downstream reach within +8 cm of baseline; 0.85 safety factor).
* **New API.** `CollectRiversInBox` (mist segments: start/end centreline, width, surface Z, body
  id, source power), `CollectRiverSourcesInBox` (headwater sources whose head lies in a box),
  `GetRiverCellInfo` (flow-cell metadata), `ExoHydrologyInternal::GetCarvedGroundHeightCm`.
  All are tile-cache only, deterministic and thread-safe. Used by `ExoRiverSources.*`, the live
  simulation bank-confinement rule and source feed, and river mist (FOG).
* Measured (seed 20261227): 2 km box → 2 660 mist segments, 89 river bodies, 139 headwater sources
  (0.220–0.506 m³/s), segment power 0.220–4.048 m³/s; 5×5 tiles → 1 056 flowing cells, 98.7 % with a
  source, 56 heads merging into 30 bodies, 36 confluences, 0 outlet/terminal cells.
  `CollectRiversInBox` ≈ 150–200 ms first call (tile builds included), ≈ 0.6 ms cached.

---

## 10. Stage 5.4 addendum - upland sources, strictly descending profiles, bank-safe channels

Full description, constants, measurements and limitations: `STAGE_5_4_RIVERS.md`. Summary:
* Lake detection, lake levels/ids, Priority-Flood, D8, thresholds, carving rules, caches and the
  baseline API are unchanged; Stage 5.4 post-processes flow cells inside each tile grid (steps 7-13b).
* Surfaces are capped by a bank/spill ceiling: at least **100 cm** (plus 25 cm carve margin) below all
  non-lake terrain in the +/-2 hydro-cell (16 m) spill neighbourhood and below 16 sub-cell edge rays at
  R+130 / R+340 cm. Carving stays purely subtractive (channels cut deeper in flat/low terrain).
* Strictly descending profile: every flow->flow link drops >= **0.25 cm**; river->lake links keep the
  last river surface >= lake level; low inlet cells whose bank ceiling is below the lake level are
  absorbed as flat lake arms (inherit the lake RegionId). `SmallPad` is 32 cells (was 20) for a wider
  source drop window; big-pass pad stays 64.
* Sources are validated: drop >= **12 m** to the lake entered / grid-exit cell, not filled, not adjacent
  to a lake, >= 30 % of a +/-16-cell local watershed window lower than the head (audit threshold 25 %),
  local relief >= 3 m; headless flow whose catchment touches the compute-grid border is externally fed
  (not listed). Invalid true heads are trimmed cell by cell until a supported river or a lake.
* Centreline smoothing offsets are clamped to 100 cm and the bank blend fades over 60-200 cm.
* Self-test final totals: **468 checks, 0 failures** (18 new Stage 5.4 checks over seeds 12346 /
  20261227 / 777; fresh tile build avg 14.5 ms, max 20.4 ms for 16 consecutive tiles, seed 12346).
