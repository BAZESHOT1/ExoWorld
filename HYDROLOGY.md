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
| `HPad` | 20 cells (160 m) | compute padding ring sampled around every tile |
| `QPad` | 2 cells | query ring stored in the cached tile (core + 2 cells) |
| `HBlockCells` | 64 (512 m) | base-height block cache (64 × 64 samples of `GetHeightCm`) |

* Tile `(TX, TY)` owns world cells `[TX*32, TX*32+32) × [TY*32, TY*32+32)`; cell `g` centre is
  `((g + 0.5) * 800)` cm on both axes, so coordinates are globally consistent and independent of the tile.
* Each tile is **computed** on a `(32 + 2*20)² = 72² = 5184` grid, i.e. with 160 m of context on every side, and
  only the `36² = 1296` cells of the core + 2-cell query ring are stored. The large compute pad is what makes
  flow accumulation, lake levels and backwater consistent across tile borders (a 5-cell pad reset major rivers
  at every border; see §7).
* Base heights come from `FExoWorldGenerator::GetHeightCm` (thread-safe `const`). One generator per seed is
  created lazily in `GetSeedState()` (`Initialize(Seed, 32, 100)`) and cached behind a mutex. Heights are
  additionally cached in 512 m blocks (`FHeightBlock`, 64×64 floats) with a 48-block LRU, so neighbouring
  tiles share samples instead of re-evaluating the generator 6×.

### Caches, memory, eviction

| Cache | Key | Entry size | Capacity | Eviction |
|---|---|---|---|---|
| Seed states | `WorldSeed` | generator + noise tables (~ a few KB) | unbounded (1 per seed) | – |
| Height blocks | `(blockX, blockY)` | 16 KB | 48 (768 KB) | LRU |
| Hydro tiles | `(tileX, tileY)` | ~67 KB (1296 × 52 B) | 64 (≈ 4.3 MB, covers 4 km × 4 km) | LRU |

All caches are guarded by `FCriticalSection`s; tile/height building happens outside the lock and the result is
re-checked on insertion (duplicate work is discarded, results are identical because the build is pure). A
caller may hold a `TSharedPtr` to an evicted tile safely. Tiles are rebuilt deterministically after eviction
(covered by the self-test).

---

## 2. Per-tile pipeline

Let `N = 72²` be the compute grid.

1. **Heights + tie-break noise.** `H0` = base terrain; `Hp = H0 + 6 cm · Noise2D(X/1400, Y/1400)` (seeded from
   `WorldSeed`, 14 m wavelength). The smooth 6 cm perturbation removes exact ties / axis-aligned bias of D8
   without disturbing valleys; it is used consistently by every tile because it depends only on world XY.
2. **Priority-Flood + ε** (Barnes et al. 2014) on `Hp` with `ε = 0.05 cm`: boundary cells of the compute grid
   are seeded with their own height; every cell receives `FE[c] = max(Hp[c], FE[parent] + ε)`. `FE` is a
   drainable routing surface: every cell has a strictly lower neighbour, and inside a filled depression `FE`
   rises by `ε` per flood step away from the spill, so D8 routes lake interior flow to the spill/outlet.
   `Filled[c] = FE[c] - Hp[c]` is the fill depth over the spill level.
3. **D8 steepest descent** on `FE`: receiver = neighbour with the most negative `(FE[n] - FE[c]) / dist`
   (`dist` = 1 or √2 cells). Because `FE` strictly decreases along the receiver, the graph is acyclic and every
   cell drains to the compute-grid boundary. Boundary cells may drain inward when terrain slopes inward (open
   boundary).
4. **Flow accumulation.** Cells sorted by descending `FE` (topological order, upstream first); `Acc = 1` per
   cell, `Acc[receiver] += Acc[c]`. `Acc` is the inclusive number of upstream 8 m cells (1 cell = 64 m²).
5. **Lakes.** 8-connected components of filled cells (`FE - Hp > 0.5 cm`).
   * A component becomes a lake only if (a) its bounding box is ≤ `LakeMaxBasinSpan = 16` cells (128 m) on both
     axes, (b) at least `LakeMinCells = 12` cells are deeper than `LakeMinDepthCm = 350 cm`, and (c) its
     deepest point is at most `LakeMaxDepthCm = 650 cm` below the level (deep pit basins with natural terraced
     "quarry" walls are rejected).
   * Condition (a) is a **seam-safety guarantee**: a compact basin plus its spill rim fits inside the 20-cell
     compute pad of *every* tile that contains any of its cells, so all tiles compute the same level.
   * Lake surface (level) = `min(FE over component) - ε` (the spill elevation, flat across the body);
     region root = cell of the component with minimal `FE`; `RegionId = hash(seed, root global cell)`.
   * **All** cells of an accepted basin (depth > 0) become `Lake` cells with
     `LevelOrDepth = max(0.5, level - H0)`, so the bilinear depth field used for rendering/carving reaches the
     natural shoreline at the basin rim.
   * Gap cells (`Filled > 0.5` but shallow, or part of a rejected basin) are simply routed through by D8/Acc.
6. **Streams and rivers.** Non-lake cells with `Acc ≥ StreamAcc = 110` are flowing water; `Acc ≥ RiverAcc = 200`
   turns the type from `Stream` to `River`. Width/depth grow concavely and saturate quickly (see
   `RIVERS_AND_LAKES.md` §1). The surface target is
   `Smax = min(H0 - Freeboard, perpendicular bank terrain at ±half-width - 25 cm)`,
   `Freeboard = clamp(15 + 0.025·W, 15, 35) cm`, so the channel is embedded below its banks at the cell centre
   by construction (4 extra `GetHeightCm` probes at `±hw` and `±0.6·hw`). Headwater rills (< 110 cells ≈ 7040 m²)
   stay dry.
7. **Surface smoothing and monotonicity.**
   * Smoothing (downstream-weighted, ascending `FE`): `Sm = min(Smax, 0.65·Smax + 0.35·Sdown)`.
   * Pass A (upstream → downstream): `S[c] = min(Sm[c], min S[upstream water cells])` – a cell never sits above
     water that flows into it; uphill terrain steps become flat pools behind the step.
   * Pass B (downstream → upstream): `S[c] = max(S[c], S[receiver])` – backwater from lakes and downstream
     pools raises upstream reaches.
   * **Backwater absorption:** a flow cell whose raised surface reaches its terrain (`S > H0 - 1 cm`) becomes a
     flat `Lake` cell at that level (shallow flooded arm / inlet of the downstream lake). This keeps every
     remaining flowing cell at least 1 cm below its local terrain, so the carved channel is always contained;
     absorbed cells inherit the lake region id in the region pass.
8. **Region ids.** Downstream-first: original lake cells keep their component id; every other cell copies its
   receiver's id; outlets (no receiver) hash their own global cell. Flowing cells that drain into a lake share
   the lake's id. `RegionId` is 16-bit, non-zero.
9. **Flow direction.** Upstream-first blend: `V = Acc[c] · dirD8(c) + 0.5 · Σ Acc[u] · dir(u)` over upstream
   flow cells, normalised. This hides the 45° quantisation of D8 and is stored as `DirX/DirY`.
10. **Flow speed / waterfalls / bed material.** See `RIVERS_AND_LAKES.md`. Flow `BedMaterial` is chosen from a
    5×5-smoothed terrain gradient (`Stone` if > `BankStoneSlope = 0.48`, else `Sand`), so the material changes
    over tens of metres instead of flickering per cell.
11. **Smooth river centreline (`OffX/OffY`, `TanX/TanY`).** Five Laplacian smoothing iterations over the flow
    graph (each flow cell averages itself with its receiver and upstream flow cells) move the channel centre
    off the 8 m D8 cell grid into a smooth curve. Per flow cell the tile stores the offset of the smoothed
    point from the cell centre and the downstream tangent. Both are evaluated with cubic Hermite segments in
    the query/carve code, which removes the 8 m zigzag and gives smooth curved banks and waterlines.

---

## 3. Thresholds and measured coverage (seed 20261227, spawn at (-44600, 12700) cm)

Final numbers after the visual-QA carve rework (same flow thresholds as before):

| Metric | Value |
|---|---|
| 1 m water cells, 5×5 chunks (160 m × 160 m) around spawn | 453 = **1.77 %** (150 stream, 303 river, 0 lake, 0 waterfall) |
| Lakes inside the 2 km box (`CollectLakesInBox`) | 10 (7×7 tile block: 434 lake cells ≈ 0.87 % of hydro cells, 10 tiles with lakes, max depth 7.11 m, max radius 52 m) |
| Nearest lake to spawn | centre (-59739, 8485) cm, level 1897 cm, radius ≈ 39 m, 157 m W/SW of spawn |

Before the visual-QA lake rework (no `LakeMaxDepthCm` cap) the 7×7 tile block had 19 lakes / 742 lake cells and
the 5×5 spawn scan had 528 water cells (2.06 %).

Thresholds are expressed in upstream 8 m cells (1 cell = 64 m²): `StreamAcc = 110` ≈ 7040 m² catchment,
`RiverAcc = 200` ≈ 12 800 m².

---

## 4. Determinism and thread safety

* No `FMath::Rand`, no time/order/cache dependence: heights, tie noise, hashes (`ExoNoise::FNoise::Hash`),
  sorting (ties broken by grid index) and priority-queue order (ties broken by index) are deterministic.
* Every cache lookup returns an immutable `TSharedPtr` entry. Tile building uses only local buffers and
  read-only generator/noise calls (`const`).
* The smoothed centreline offsets/tangents and material choices are computed inside the pure tile build, and
  every query/carve column depends only on world XY (Hermite segments are a pure function of the surrounding
  cells), so chunk borders stay bit-identical.
* Self-test checks: repeated `SampleColumn` bit-identical for 128 points (64 of them straddling the tile edge
  X = 25600 cm), identical again after forcing LRU eviction (70 fresh tiles), `CollectLakesInBox` identical on
  repeat, carved chunks identical to a fresh generation and shared sample planes identical to the east neighbour,
  `SampleField` identical to the carved chunk sample.

---

## 5. Performance (development machine, Development Editor, seed 20261227)

| Operation | Time |
|---|---|
| `FExoWorldGenerator::GetHeightCm` | 0.41–0.43 µs/call |
| 512 m height block build (4096 heights) | ≈ 1.7 ms (amortised over up to ~9 tiles) |
| Hydro tile build, fresh area (12-tile average) | **3.65 ms**, max 9.38 ms (includes height-block builds) |
| Hydro tile build, steady state (heights cached) | ≈ 2.2 ms |
| `ChunkNeedsCarve` (dry chunk) | < 0.01 ms after its tile is cached |
| `GenerateChunk` 32³, surface chunks, dry | 4.89 ms average (carve skipped, unchanged from base generator) |
| `GenerateChunk` 32³, chunk with a river (carve columns active) | **3.57 ms** average over 10 repeats of the carved river chunk (same range as dry chunks; carve columns cost well under 1 ms) |
| `SampleColumn` (tile cached) | ≈ 0.1–0.5 µs/call (Hermite 4-subsegment projection + 25-cell scan) |

The 160 m compute pad is deliberate: a 3-cell pad (1.2 ms/tile) made every major river reset its accumulation
and vanish for 16–40 m after every 256 m tile border.

---

## 6. Tuning guide (top of `ExoHydrology.cpp` / `ExoHydrologyInternal.h`)

| Constant | Current | Effect |
|---|---|---|
| `HPad` | 20 | upstream context / seam quality vs compute cost (N = (32+2·HPad)²) |
| `TieAmpCm`, `TieFreq` | 6 cm, 1/1400 cm⁻¹ | D8 tie-break perturbation amplitude / wavelength |
| `FloodEpsilonCm` | 0.05 cm | Priority-Flood ε (routing gradient inside filled areas; lake level = min FE − ε) |
| `LakeMinDepthCm`, `LakeMinCells`, `LakeMaxBasinSpan`, `LakeMaxDepthCm` | 350 cm, 12, 16, 650 cm | lake filter; span must stay ≤ `HPad − 4` for border safety |
| `StreamAcc`, `RiverAcc`, `RiverAccSat` | 110, 200, 45 | channel initiation / river threshold / accumulation span to full size |
| `StreamWidth*`, `RiverWidth*`, `StreamDepth*`, `RiverDepth*` | 1.4–2.7 m, 2.7–6.2 m, 20–45 cm, 45–115 cm | channel geometry |
| `Freeboard*`, `BankMarginCm` | 15–35 cm, 25 cm | surface embedding below local / bank terrain |
| `BankRise`, `BankBlendStartCm`, `BankBlendEndCm` | 0.40, 60 cm, 260 cm | gentle bank slope and its smooth fade into the natural terrain |
| `BankStoneSlope` | 0.48 | smoothed terrain slope above which channels/banks use Stone instead of Sand/Soil |
| `WaterfallDropCm`, `WaterfallSlopeMin` | 150 cm, 0.45 | waterfall classification |
| `LakeShoreCutCm`, `LakeBedOffsetCm`, `LakeShoreNaturalRampCm`, `LakeShaveRampCm`, `LakeSandDepthCm` | 8 cm, 24 cm, 6, 30, 90 cm | lake shoreline depth field, bed offset and sand-ring depth |
| `CarveMaterialShellCm`, `CarveBedMinDepthCm` | 250 cm, 24 cm | depth range of the bed/bank material shell; minimum water depth for bed (sand) material |

---

## 7. Known limitations

* **Tile borders.** D8/priority-flood/lake levels are consistent across borders thanks to the 20-cell pad and the
  compact-lake rule. Channels entering a tile derive width/depth from 160 m of upstream context; major rivers
  keep their width thanks to fast saturation (`RiverAccSat = 45`). A river passing diagonally across a tile
  corner can still show a few single-sided 1 m columns.
* **Lakes** are limited to compact basins (≤ 128 m bounding box, ≤ 6.5 m deep). Larger or deeper flooded lows
  stay dry / river-fed.
* **Material boundaries are per 1 m voxel sample.** The bed/bank material is chosen per column (see
  `RIVERS_AND_LAKES.md` §3), so the soil/sand boundary follows the underwater `24 cm` depth contour and is
  covered by the water mesh; in close-up from inside a shallow river bed the boundary can still show the
  generic voxel stair-step (majority-voted material per 1 m cell).
* **Steep natural cross-slopes** (> ~22°) are cut only within the `BankBlendEndCm = 2.6 m` bank band; beyond
  that the natural terrain is untouched. Cliffs steeper than the 0.4 bank slope cannot hold a bank on the
  downhill side (carving is subtractive only); water follows the terrain step as a steep reach/waterfall.
* Tile build is ≈ 2–3.7 ms, not sub-millisecond (see §5).

---

## 8. Where to look near spawn (seed 20261227)

* Spawn: `(-44600, 12700, 2349)` cm (on a dry meadow, clear of water for > 9 m).
* River: the main river passes ≈ 35 m south-west of the spawn; self-test carved cell `(-474, 113)` at
  `X = -47350, Y = 11350 cm`, surface `Z = 1794 cm`, bed `Z = 1727 cm` (depth 67 cm, type River; bank sample at
  390 cm lateral is solid at surface + 15 cm with SDF −27.6 cm).
* `ExoWaterRiver` teleports to the nearest baseline water cell (seed 20261227: stream at (-44600, 10900);
  seed 12346: stream at (-40700, 16300)). `ExoTeleport X Y` jumps to any world XY (e.g. the QA coordinates
  `ExoTeleport -43100 15100` in seed 12346).
* Lakes: 10 lakes inside the 2 km box around spawn (`ExoHydrology::CollectLakesInBox`). Nearest lake: centre
  `(-59739, 8485)` cm, surface `1897 cm`, radius ≈ 39 m, 157 m west/south-west of spawn. `ExoWaterLake`
  teleports to the nearest lake shore (seed 12346: lake at `(14000, -55289)` cm, r = 9 m, 0.4 m level).
