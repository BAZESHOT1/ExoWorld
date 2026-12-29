NOT FOUND: * **Lakes** are capped to compact basins (≤ 128 m bbox, 0.35 # RIVERS_AND_LAKES.md — Stage 3 rivers, streams, lakes, waterfalls, carving & baseline water

Companion to `HYDROLOGY.md` (grid, priority-flood, thresholds, caches, determinism). This file describes what
the water bodies look like, how terrain is carved around them, how baseline fills/wetness are derived and how
spawn selection avoids them. Implementation: `Source/ExoWorld/Water/ExoHydrology.cpp`,
`Water/ExoHydrologyInternal.h`; hooks in `WorldGen/ExoWorldGenerator.cpp`.

All values are world centimetres; water cells are 1 m columns addressed by `FIntVector Cell` (cell centre
`(C.X + 0.5)·100, (C.Y + 0.5)·100`). Public API = `ExoHydrology.h` (`GetCellSample`, `IsBaselineWaterCell`,
`GetBaselineFill`, `GetBaselineSurfaceZ`, `SampleColumn`, `CarveSdfCm`, `GetBaselineWetness`,
`DescribeAlgorithm`, `CollectLakesInBox`).

> **Visual QA rework (Stage 3 follow-up).** The first carving pass cut steep (≈ 49°) banks along the raw 8 m D8
> polyline and switched material per sample, which produced sawtooth cliffs and sand/stone triangle checkers in
> close-up screenshots (`Docs/Screenshots/water_river_stream.png`, `water_lake_mist_final.png`). The carve was
> redesigned: smoothed spline centreline, cosine U bed, gentle 0.4 bank slope that fades smoothly into the
> natural terrain, per-column material with Soil banks and Sand only on the submerged bed and a smooth lake shore
> profile. See §3 and §8. A later follow-up removed the 6.5 m depth / 128 m size caps: lakes are now big deep
> basins (up to 480 m across, natural depth) with a small-pass / big-pass trust rule, and waterfalls are tuned to
> occur on steep river reaches (see §1, §2 and §6).

---

## 1. Water body types and geometry

| Type | Trigger (8 m hydro cell) | Footprint | Nominal centre depth | Width |
|---|---|---|---|---|
| `Stream` | `Acc ∈ [110, 200)` and not lake | band around the smoothed centreline, radius 0.7–1.35 m | 20–45 cm | 1.4–2.7 m |
| `River` | `Acc ≥ 200`, not lake | band around the smoothed centreline, radius 1.35–3.1 m | 45–115 cm | 2.7–6.2 m |
| `Waterfall` | flowing cell whose downstream D8 water cell surface drops ≥ 120 cm **and** drop/distance ≥ 0.15 (steep reach) | same as stream/river | same | same |
| `Lake` | cell of a trusted filled basin (fully inside the compute grid, bbox ≤ 60 cells / 480 m, ≥ 24 cells deeper than 900 cm, deepest point ≤ 8000 cm safety cap) or absorbed backwater arm | bilinear depth field, shoreline where interpolated depth = 8 cm | up to natural basin depth (observed 10–31 m; 80 m safety cap) | basin size, ≤ 480 m |

Formulas (A = inclusive upstream count, 1 cell = 64 m²):

* Stream (`A < RiverAcc`): `u = sat((A - 110) / 90)`; `W = 140 + 130·u` cm; `D = 20 + 25·u` cm.
* River (`A ≥ RiverAcc`): `t = sat((A - 200) / 45)`; `W = 270 + 350·t^0.65` cm; `D = 45 + 70·t^0.55` cm.
* `FlowSpeedCmS = clamp(20 + 650·sqrt(slope) + 9·ln(1 + A) + (Waterfall ? 60 : 0), 20, 250)`,
  `slope = max(0, S[c] - S[receiver]) / (800·{1, √2})`. Lakes: speed 0, direction (1, 0).

### Smoothed river centreline (Hermite spline band)

Rivers/streams/waterfalls are drawn along a **smooth curve** through the flow graph, not along straight 8 m D8
cell-to-cell segments:

1. During tile build each flow cell gets a smoothed centre (`OffX/OffY`): 5 Laplacian iterations over the flow
   graph (cell + flow receiver + upstream flow cells, uniform weights) starting from the cell centres. This
   removes the 8 m D8 zigzag (up to 45° kinks) into a smooth meandering curve.
2. Each flow cell also stores a downstream tangent (`TanX/TanY`): direction to the receiver's smoothed centre
   plus 0.45× the incoming upstream directions, normalised.
3. The segment from cell `c` to its receiver `r` is the cubic Hermite curve
   `P(t) = h00·Q_c + h10·(0.5·L·Tan_c) + h01·Q_r + h11·(0.5·L·Tan_r)`, `L = |Q_r - Q_c|`, evaluated as 4
   linear sub-segments (2 m each) for the nearest-point query. Adjacent segments share position and tangent →
   the centreline is C1 continuous.
4. Along the segment `t ∈ [0, 1]` (nearest point parameter): `R` (radius) and `D` (depth) interpolate with
   `smoothstep(t)` so width/depth have zero derivative at cell centres; `S` (surface) interpolates linearly
   (strictly non-increasing downstream). A flowing cell whose receiver is a `Lake` tapers `(R, D) → 0` into the
   lake cell centre; terminal cells become a smooth disc of radius `R`.
5. Cross-section inside the band (`q = d / R ∈ [0, 1]`): **cosine U bed** `U(q) = ½(1 + cos(π q)) = cos²(π q / 2)`;
   `bed Z = S - D·U(q)`. `U'(1) = 0`: the bed meets the water surface tangentially at the band edge, so there is
   no hard crease at the waterline. `FExoHydroSample`: `SurfaceZcm = S`, `BedZcm = S - D·U`, `DepthCm = D·U`.
6. Type = source cell's type (a `Waterfall` cell makes the whole downstream segment a waterfall chute);
   `RegionId` = source cell's id; flow direction/speed blend between both cells when the receiver flows.
7. Minimum stream width 140 cm → radius 70 cm ≥ half the 1 m lattice diagonal reach, so every segment covers a
   continuous chain of 1 m cells.

### Lake depth field

Lake cells carry `LevelOrDepth = level - H0`. For a query XY the four surrounding hydro cells give bilinear
weights `w`; `D = Σ w·depth_lake` (0 for non-lake corners), `Level = Σ w·level / Σ w`, gradient `|∇D|` from the
bilinear derivative. With `e = D - 8` (8 cm = `LakeShoreCutCm`):

```
S1 = smoothstep(0, 6, e)      S2 = smoothstep(0, 30, e)
depth(e) = D·S1 + 24·S2       (0 at the shoreline, slope 0 at e = 0; -> D + 24 cm for e >= 30)
```

* Water where `D ≥ 8 cm`. `SurfaceZcm = Level`, `BedZcm = Level - depth`, `DepthCm = depth`.
* Because *all* cells of an accepted basin are lake cells, `D → 0` at the basin rim; the 8 cm contour sits at the
  natural shoreline where terrain ≈ level.
* The zero-slope toe gives a smooth waterline; the 24 cm offset (`LakeBedOffsetCm`) shaves small bumps off the
  basin floor and gives the lake bed a uniform Soil/Sand lining.
* Lake `RegionId` = hash(seed, basin root = argmin FE cell); absorbed backwater arms inherit it.
* Basin depth is not capped (only a high 80 m safety guard, `LakeMaxDepthCm = 8000 cm`): priority-flood fills
  deep natural basins / valleys up to 480 m across (60-cell span cap) and ~31 m deep in the scanned areas. A lake is
  accepted only when ≥ 24 cells are deeper than 900 cm (`LakeMinDepthCm`/`LakeMinCells`), i.e. lakes are real deep
  basins; see `HYDROLOGY.md` §1–§3 for the small-pass / big-pass trust rule that keeps their flat levels seam-safe.

### Candidate selection

`EvaluateColumn(X, Y)` (shared by all queries) scans the 5×5 hydro cells around the containing cell for flowing
segments and evaluates the lake bilinear field. It picks:
* **inside**: the candidate with the greatest local depth (deepest water wins where river and lake footprints
  overlap); ties keep the earlier candidate.
* **nearest outside**: smallest lateral distance `lat = d - R` (≤ 10 m influence), used for wetness and banks.
* **carve**: candidate with the lowest carve target `T` (deepest cut), used by `PrepareCarveColumn`.

---

## 2. Surface construction (why water sits in its channel)

1. **Target:** `Smax = min(H0 - F, H_edge - 25 cm)` where `F = clamp(15 + 0.025·W, 15, 35)` and `H_edge` is the
   minimum base terrain at `±0.6·hw` and `±hw` perpendicular to the D8 direction (`hw = W/2`). The surface is
   therefore 15–35 cm below the ground at the channel centre and at least 25 cm below the natural terrain at
   the footprint edge.
2. **Smoothing:** `Sm = min(Smax, 0.65·Smax + 0.35·Sdown)`.
3. **Monotone passes:** upstream-min (a cell is never above any upstream water cell) and downstream-max
   (backwater from lakes raises inflowing channels). Result: along every D8 link from a flowing cell to water,
   `S[c] ≥ S[receiver]` (self-test: 0 uphill links over 377 links in 9 tiles). Larger terrain steps become
   drops ≥ 120 cm with slope ≥ 0.15 → `Waterfall` (the source cell is `Waterfall`, the downstream cell continues as
   `River`/`Stream`; a waterfall cell keeps its surface 15–35 cm below its *own* terrain, so the freeboard check still
   passes — the vertical drop is realised on the link to the lower downstream cell).
4. **Backwater absorption:** if the backwater pass raises a flow cell to within 1 cm of its terrain
   (`S > H0 - 1 cm`), it is reclassified as a flat `Lake` cell at that level (flooded inlet arm). After this
   step every flowing cell has `S ≤ H0 - 1 cm` (self-test: 0 freeboard violations).

---

## 3. Terrain carving

### 3.1 Carve profile per world XY (`FCarveColumn`)

For each column `EvaluateColumn` returns the lowest carve target `T(X,Y)` and an inverse slope normalisation
`InvSlope`, plus `bInsideFootprint`, `BedMaterial` (Sand/Soil/Stone) and `BankMaterial` (Soil, or Stone on steep
rock). Carving a sample is:

```
carveSdfCm = (Zcm - T(X,Y)) * InvSlope            // positive = air above the carved surface
finalSdfCm = max(BaseSdfCm, carveSdfCm)            // purely subtractive: air wins, solid is never added
```

* **River/stream/waterfall inside footprint:** `T = bed = S - D·U(q)` with the cosine U profile;
  `InvSlope = 1 / sqrt(1 + (D·(π/2R)·sin(π q))²)` (from the profile derivative, zero at the waterline).
* **Bank outside footprint (river or lake):** gentle profile `T_raw = S_surface + 0.40·lat`
  (`BankRise = 0.40`, ≈ 22°; `InvSlope = 1/sqrt(1+0.4²) = 0.928`). At the footprint edge `lat = 0` the bank
  starts at the water surface and rises above it immediately.
* **Bank blend into the natural terrain (`PrepareCarveColumn`):**
  `w = 1 - smoothstep(60, 260, lat)`; `T = NaturalHeight + (T_raw - NaturalHeight)·w`.
  The cut therefore fades out smoothly over 0.6–2.6 m laterally with zero step; steep hillsides are only cut
  within that band and never turned into wide terraces. If `w ≤ 0.001`, `T ≥ NaturalHeight - 0.5 cm` or
  `T` is above the natural ground, the column is **inactive** (no carve: strictly subtractive).
* **Inside footprint:** `T = bed`. Active only if `T < NaturalHeight - 0.5 cm` (otherwise the natural ground is
  already below the bed, e.g. in a gorge, and nothing is removed). The old `T ≤ natural + 100 cm` margin is kept
  as an extra guard.
* **Lake inside footprint:** `T = Level - depth(e)` with the ramp above; at the shoreline `T = Level` (continuous
  with the bank, zero slope inside, 0.4 bank outside).
* **Never raises terrain:** where the natural ground is already below `T`, `max()` keeps the natural air; the
  water surface simply sits above the real floor (deeper water / waterfall step).
* **Caves/overhangs:** anything below the bed inside the footprint stays solid (carve only removes solid above
  `T`; cave air is already air and stays air).

### 3.2 Material rules

A sample takes a carve material only when the carve wins (`carveSdfCm > baseSdfCm`), the sample is solid
(`carveSdfCm < 0`) and it lies within `CarveMaterialShellCm = 250 cm` of the carved surface. Deeper solid
samples keep the original geology (so strata/ores are preserved below the shell).

The choice between bed and bank material is made **per column** from the depth of the carved surface below the
water (`bUseBedMaterial`):

```
bUseBedMaterial = bInsideFootprint && (SurfaceZ - TargetZ) > CarveBedMinDepthCm (24 cm)
material        = bUseBedMaterial ? BedMaterial : BankMaterial
```

This is the key to the clean material look: every solid sample of a column (including the 1 m surface lattice
sample, which can lie up to 1 m below the actual terrain surface) gets the same material, and the boundary
follows the **underwater 24 cm depth contour** instead of zig-zagging on the dry bank.

* **Bed material (`BedMaterial`):**
  * rivers/streams/waterfalls: `Sand`, or `Stone` when the local terrain is steep. The decision uses the 5×5-
    smoothed terrain gradient of the cell (`SmoothSlope > BankStoneSlope = 0.48`), so it varies over tens of
    metres and never alternates per sample; waterfalls are no longer forced to stone.
  * lakes: `Sand` where the local depth is between 24 cm and 90 cm (`LakeSandDepthCm`), `Soil` deeper (and in
    the < 24 cm margin).
* **Bank material (`BankMaterial`):** `Soil` for rivers/streams (and always for lakes), or `Stone` on steep
  rocky terrain (same `SmoothSlope > 0.48` test) — classic earthen banks that match the meadow soil, no
  geology strata banding on the cut face.
* **Air:** carve wins with `carveSdfCm ≥ 0` → `Air`.
* When the carve does not win, the sample keeps the base geology classification and original SDF (unchanged
  terrain, grass, rock).

### 3.3 Hook in `FExoWorldGenerator::GenerateChunk`

* After the 2D column cache is built, `ChunkNeedsCarve(Seed, MinX, MaxX, MinY, MaxY)` checks the overlapping
  hydro tiles (XY bounds + 10 m influence radius) for any water cell (`Type != None`). **Dry chunks skip the
  carve entirely** (one hash lookup per overlapping tile; the tile is usually cached).
* For a chunk that does touch water, the 35×35 horizontal sample columns get one `FCarveColumn` each
  (`PrepareCarveColumn(Seed, X, Y, C.HeightCm, Col)`, world XY = `float(WX[ix])`, `float(WY[iy])`). The
  `iz` loop then applies `ExoHydrology::ApplyCarveColumnCm(CarveCol, float(WZ[iz]), SdfCm, MatByte)` — pure
  arithmetic per sample, no lookups.
* The base pipeline is unified to centimetres: `BaseSdfCm = EvaluateSdfMeters(...) * 100`, geology classified
  when `BaseSdfCm < 0`, carve applied, final units `ExoSdf::CmToUnits(finalSdfCm)` (1/256 m). Fast paths are
  unchanged and still valid (air fast path > 14.7 m above surface, solid fast path 68 m below surface).
* **`SampleField` / `CarveSdfCm`:** `SamplePoint` runs the same arithmetic via `ExoHydrology::ApplyCarveCm`
  and `CarveSdfCm(World, Seed, Pos, InSdfCm, Mat)` = `ApplyCarveCm(..., World.GetHeightCm(X, Y), ...)`.
  Self-test verifies `SampleField` equals the carved chunk sample bit for bit, and carved chunks are
  deterministic with bit-identical shared sample planes with the east neighbour.
* **Chunk borders:** every column/sample depends only on world `(X, Y, Z)` and the seed → identical at borders.

---

## 4. Baseline water fills, surface, wetness

| API | Definition |
|---|---|
| `SampleColumn(Seed, X, Y)` | deepest inside water candidate at XY; `Type = None` outside every footprint |
| `GetCellSample(Seed, Cell)` | `SampleColumn` at the 1 m cell centre `(C.X+0.5)·100, (C.Y+0.5)·100` |
| `GetBaselineFill(Seed, Cell, &Out)` | sample at the cell centre; `0` if `Type == None`; else `clamp((SurfaceZcm - Cell.Z·100) / 100, 0, 1)` |
| `IsBaselineWaterCell(Seed, Cell, &Out)` | `Type != None && Cell.Z·100 < SurfaceZcm` (i.e. fill > 0) |
| `GetBaselineSurfaceZ(Seed, X, Y)` | `SampleColumn(X, Y).SurfaceZcm`, or `-1e9` when dry |
| `GetBaselineWetness(Seed, X, Y, Z)` | inside: `fringe(Z - SurfaceZ)`; outside: `(1 - smoothstep(0, 300, lat)) · fringe(Z - nearestSurfaceZ)`; `0` if nearest water is > 300 cm away |

`fringe(h) = 1` for `h ≤ 0`, `1 - smoothstep(0, 60, h)` for `0 < h < 60 cm` (capillary fringe 60 cm), `0` above.

* Fill is purely a function of the water surface and the cell bottom; cells that lie fully below the carved bed
  inside solid ground also report positive fill/`IsBaselineWaterCell` and are expected to be rejected by the
  simulation's solid test (as agreed in the contract).
* Wetness fades laterally over 300 cm outside the footprint and vertically over 60 cm above the local water
  surface, giving damp banks for shading and vegetation/simulation hints.
* Self-test: 453 water columns in the spawn 5×5-chunk area — fill equals the formula, 1.0 one cell below the
  surface, 0 above, `IsBaselineWaterCell` consistent, wetness 1 below / 0 at +80 cm, all dry sampled columns
  empty (0 bad).

---

## 5. Spawn avoidance (`FExoWorldGenerator::EvaluateSpawnCandidate`)

After the slope / clearance / cave checks and before meadow scoring:

* `SampleColumn(spawn XY).Type != None` → water at the candidate: rejected in the normal pass.
* `GetBaselineWetness(X, Y, H0 + 15)` plus 8 ring probes at 10.5 m radius (wetness evaluated at `H0 - 80 cm`
  as a conservative ground estimate). If any probe exceeds 0.15 (water within ≈ 2 m of the probe, i.e. within
  ≈ 12 m of the candidate) the candidate is rejected in the normal pass.
* In the relaxed pass (only used when the normal spiral finds nothing) the candidate is kept but penalised by
  `3.0 + 2.0 · maxWetness`, so dry spots are still strongly preferred.

Result: the selftest spawn `(-44600, 12700, 2349)` cm (seed 20261227) passes the explicit check "no water /
wet bank within 9 m" (centre wetness 0, ring water 0, ring wet 0). Vegetation selftest numbers stayed within
their thresholds.

---

## 6. Test results (`ExoSelfTest`, seed 20261227, final build)

90 checks total (hydrology block: 11 checks; the rest are the existing tools/vegetation/persistence/fill checks
including A8's additions), 0 failures, exit code 0. Hydrology additions:

1. `DescribeAlgorithm` lists tile size, thresholds, body types.
2. 1 m scan (160 m × 160 m around spawn): 453 water cells = 1.77 % (stream 150, river 303, waterfall 0, lake 0);
   sample sanity 0 bad (bed < surface, depth > 0, speed 20–250 cm/s, non-zero region id).
3. Baseline fill / wetness / dry columns sane (453 fill checks, 0 bad).
4. D8 validation on 9 tiles: 338 links, 0 uphill (max 0), 0 bed errors, 0 freeboard violations (943 water cells),
   0 lake level steps (flat lakes, including multi-metre deep basins).
5. Lakes in the 2 km box: 16 lakes via `CollectLakesInBox` (deterministic on repeat), 3 639 lake cells in 7×7
   tiles (12 tiles with lakes), max depth 1885 cm, max radius 125 m.
6. **Deep/large lakes**: 13 lakes ≥ 6 m deep (max deep-lake radius 99 m); nearest lake / nearest deep lake
   centre `(-21119, -5367)` cm, radius 74 m, max depth 1022 cm, level 572 cm, 296 m from spawn (shoreline ≈ 212 m).
7. **Waterfalls** in 9×9 tiles: 522 cells, 330 within 1 km of spawn; nearest `(-53200, 17200)` cm (cell `(-67, 21)`):
   top 1728 cm → bottom 1418 cm, drop 310 cm, 97 m from spawn.
8. Determinism: 128 sample points bit-identical on immediate repeat and again after LRU eviction (100 fresh tiles).
9. Carved river channel: chunk at cell `(-474, 113)`, river depth 67 cm, bed 1727 cm, surface 1794 cm:
   SDF at `Bed+30` = +22.2 cm (air), at `Bed-45` = −46.9 cm (solid), bed material `Sand` (2), bank 390 cm
   lateral at `Surface+15` = −27.6 cm (solid) with bank material `Soil` (1, asserted Soil/Stone — not Sand),
   `SampleField` matches the chunk sample, chunk bit-deterministic and seams identical with the east neighbour.
10. Spawn point clear of water/wet banks within 9 m.

Seed 12346 clean scan (default game seed): 12 lakes in the 2 km box (all ≥ 6 m deep), max depth 31.4 m, max radius
100 m; nearest deep lake `(-49483, -5935)` cm, radius 66 m, max depth 12.0 m, level 1643 cm, 269 m from spawn;
`ExoWaterLake` in-game teleports to its shore at `(-46766, 1373, 1783)` and logs
`lake r=66 m at (-49483, -5935), surface 16.4 m; ... 269 m from the lake`. Nearest waterfall `(-42800, 15600)` cm
(cell `(-54, 19)`), top 1397 → bottom 1183 cm, drop 214 cm, 46 m from spawn (713 waterfall cells in 9×9 tiles, 445
within 1 km).

Timing (same build): small-pass tiles ≈ 1.2–2.2 ms, big-pass tiles ≈ 10–16 ms; 16 consecutive fresh tiles avg
5.95 ms / max 14.97 ms (seed 20261227) and avg 6.15 ms / max 16.30 ms (seed 12346); 2 km lake scan 150–330 ms;
carved river chunk `GenerateChunk` ≈ 3.6–4.9 ms (unchanged carve path); hydrology self-test block ≈ 1.6 s; whole
self-test wall ≈ 17 s.
## 7. Visual verification (QA follow-up)

Screenshots taken with the final build (`python Scripts\capture_window.py`), copied to
`C:\Users\vital\AppData\Local\Temp\opencode\`:

| File | Scene |
|---|---|
| `a3_river_v5_2.png`, `a3_river_v5_3.png` | seed 20261227, stream near (-44600, 10900) after `ExoWaterRiver` + walking to the bank: grassy swale, water in a shallow broad channel, smooth banks, no teeth, no checker |
| `a3_river_final_*.png`, `a3_river_qa_2.png`, `a3_river_qa_3.png` | seed 12346, `ExoWaterRiver` / `ExoTeleport -43100 15100` (the QA screenshot spot): smooth earthen/grassy river banks, water winding through a valley, no vertical walls |
| `a3_lake_def_1.png`, `a3_lake_def_2.png`, `a3_lake_v2_1.png` | seed 12346, `ExoWaterLake` shore: smooth pale basin banks rising to grass/trees, no stepped plates or floating ledges |
| `a3_river_v3_1.png`, `a3_river_v3_4.png` | long river valley view after the bank rework |

What changed versus `water_river_stream.png` / `water_lake_mist_final.png`:
* No sawtooth spikes / vertical walls: bank slope 0.40, cosine U bed with zero slope at the waterline, bank cut
  fading into natural terrain over 0.6–2.6 m.
* No sand/stone triangle checker on banks: banks are Soil (Stone only as a whole-body choice on steep slopes),
  bed material is Sand(Stone) selected per column from 5×5-smoothed terrain slope, and the Sand/Soil boundary
  moved to the underwater 24 cm depth contour.
* No stepped terrace plates around lakes: lake shore toe starts with zero slope, banks are gentle soil that
  merge into the surrounding terrain into the surrounding terrain (depth is no longer capped; the shallow carved bed
  ring is Sand, deeper carved bed Soil).

---

## 8. Limitations / notes for the integrator

* **Material boundaries are per 1 m voxel.** The bed/bank choice is per column and the boundary sits at the
  underwater 24 cm depth contour, but in close-up from inside a shallow river bed the last exposed sand patch
  can still show the generic 1 m voxel stair-step (the mesher majority-votes material per cell from 3D samples;
  only shader-level blending would remove it completely).
* **Footprint vs. simulation.** Water bodies are declared per 1 m column at the column centre. The carved bank
  rises outside the footprint so baseline water is contained; where natural terrain is steeper than the 0.4
  bank slope across the channel (cliff), subtractive carving cannot build a bank on the downhill side and the
  static baseline may extend slightly downhill — the live simulation will spill/move that water.
* **Bank cut width** is limited to 2.6 m laterally from the footprint edge; on very steep terrain the cut is a
  smooth 22°-ish shelf up to 2.6 m wide, not a cliff.
* **Lakes**: big deep basins up to 480 m across and natural basin depth (80 m safety cap) are flooded; lakes must
  have ≥ 24 cells deeper than 9 m (`LakeMinDepthCm`/`LakeMinCells`), so shallow ponds are not lakes with the
  final tuning. Basins larger than 60 cells / 480 m stay dry / river-fed. In the 7×7 spawn tile block lakes are
  ≈ 7 % of hydro cells (3 639 of 50 176); the 160 m spawn meadow scan itself has no lake cells.
* **Waterfalls** require a ≥ 120 cm surface drop and slope ≥ 0.15 over one D8 link; the drop is quantised to the
  8 m D8 link (source cell = top level, downstream cell = lower level). Basins larger than 480 m, tile corners and
  the 1 m voxel material boundary remain the known limitations listed in `HYDROLOGY.md` §7.
* **Tile borders.** Major rivers keep continuity thanks to the 160 m compute pad and the smoothed centreline;
  minor residual effects are listed in `HYDROLOGY.md` §7 (single corner cells where a river passes diagonally
  across a tile corner). Note: the smoothed centreline offsets/tangents of the 2-cell stored query ring are
  computed inside the owning tile, so the channel curve is continuous at every border up to a small shift where
  a channel runs exactly along a border.
* **Spawn filter** is only applied in `EvaluateSpawnCandidate`; the rare fallback point (no candidate found at
  all) is not water-checked.
* **Vegetation**: trees/shrubs/grass are placed from the carved chunk SDF and top material; banks are Soil so
  grass grows up to the grassy bank top, the submerged bed (Sand/Stone, depth > 24 cm) stays bare. Shallower
  exposed margins are Soil and may carry sparse grass right at the water edge. `GetBaselineWetness` is exposed
  if vegetation or shading wants to use it.

---

## 9. Stage 5.2 addendum — river network, sources and live-sim containment

Visual geometry, carving, basin levels, freeboard targets and waterfalls are unchanged. Stage 5.2
adds deterministic river metadata and a live-simulation rework; see **`STAGE_5_2_RIVERS.md`** for
the full description, formulas, commands, persistence and measurements. Summary:

* Every flowing branch starts at a **headwater source** on high ground (flow cell with no upstream
  flowing contributor and no upstream lake). Sources have stable ids and their own power
  `clamp(0.002 · Acc[head], 0.05, 25) m³/s`; downstream cells inherit the dominant source and
  accumulate discharge; tributaries merge, rivers end in lakes (lake-anchored river-body
  `RegionId`) or, with 0 measured cells in 5×5 tiles, an outlet/terminal pool. Lake outflows are
  fed by the lake (`SourceId = 0`).
* `ExoHydrology::CollectRiversInBox(Seed, Box, Out)` returns centreline segments (start/end,
  width cm, surface Z cm, river-body `RegionId`, source `Power` m³/s) from cached tiles (≈ 0.6 ms
  cached for a 2 km box, 2 660 segments); `CollectRiverSourcesInBox` lists headwater sources.
* **Live simulation**: sources feed the sim at the head (pressure-capped inlet at baseline + 10 cm,
  normal per-step cap ≈ 0.19 m³/s) and reaches whose source lies outside the active region are fed
  by the upstream baseline boundary reservoir; bank freeboard confinement (bank crest = carved
  ground + 25 cm, overflow only when the donor surface > crest + 30 cm) keeps normal flow inside
  the carved channel (dry meadow cells stay at exactly 0 volume), while a dam/barrier or raised
  level triggers the stagnation boost (after 8 quiet steps at the cap) and the water overtops and
  floods naturally (mass-conserving). Suppressing a baseline source (creative command
  `ExoRiverSourceRemove`, persisted in `rivers.exost`) drains and stops its river; restoring it
  refills it. Custom sources: `ExoRiverSourceAdd [powerM3s]`, `ExoRiverSourceRemove [radiusCm]`,
  `ExoRiverSourceList`, `ExoRiverInfo`.
* No change to lake levels/ids, spawn avoidance, baseline fills, lake collection or waterfall
  counts (self-test hydrology numbers identical: 453 water cells / 1.77 % in the spawn 5×5 chunks,
  16 lakes / 2 km, 13 deep lakes, 522 waterfall cells).

---

## 10. Stage 5.4 addendum - safe river generation

See `STAGE_5_4_RIVERS.md`. Rivers now start only on uplands (validated drop >= 12 m, local watershed
percentile, relief, not filled/flat, not lake-adjacent; invalid branches trimmed), descend strictly
(>= 0.25 cm per flow link, >= lake level at a lake inlet), end only by merging, entering a lake or
leaving the tile block, and sit inside their banks: the water surface is >= 100 cm (+ 25 cm carve
margin) below every non-lake terrain sample in the +/-2-cell (16 m) spill neighbourhood and on 16
footprint/bank edge rays, purely by cutting the channel deeper (no terrain raises). Lake detection,
levels and ids are unchanged; lake inlets gain absorbed flat arms with the same lake RegionId.
519 water cells / 2.03 % in the 5x5 spawn chunks (unchanged), 11 lakes in the 2 km box
(13 deep), 263 waterfall cells in 9x9 tiles; 628 flowing cells in the 5x5 spawn tile block (seed
20261227) with 27 sources, 0 hanging receivers, 0 bank/ring/spill violations (min clearance 1.25 m).
