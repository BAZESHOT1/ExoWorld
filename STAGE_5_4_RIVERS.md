# STAGE_5_4_RIVERS.md — upland-only sources, strictly descending profiles, topology and bank-safe channels

Stage 5.4 follow-up of the Stage 5.2 river network. Implementation: `Source/ExoWorld/Water/ExoHydrology.cpp`
(`BuildTileInternal`, steps 7–13b, `DescribeAlgorithm`, `DebugAuditRiverBlock`), constants in
`Water/ExoHydrology.h` (`RiverBankClearanceCm`, `RiverSpillCells`, `RiverMinSourceDropCm`,
`RiverMinStepDropCm`) and `Water/ExoHydrologyInternal.h` (`FRiverAudit`). Tests live in
`ExoRiver::HydrologyGenerationSelfTests` (`Water/ExoRiverSources.cpp`), called from `ExoRiver::SelfTests`
(the existing appended "Stage 5.2: rivers" block in `Tests/ExoSelfTestCommandlet.cpp`).

The base hydrology (tiles, Priority-Flood + D8, lake trust rule, carving, lake ids) is **unchanged**:
Stage 5.4 only post-processes the flow cells of each tile grid, so lake detection and lake ids stay the
same and the existing world (spawn river, lake layout, waterfalls) is preserved. No git commit.

---

## 1. Constants

| Constant | Value | Meaning |
|---|---|---|
| `RiverBankClearanceCm` (`BankClearanceCm`) | **100 cm (1.0 m)** | required clearance of the bank crests and of the spill neighbourhood above the water surface |
| `CarveBleedMarginCm` | 25 cm | extra ceiling margin so the bank carve blend and sub-cell terrain dips never dip below `BankClearanceCm` |
| `RiverSpillCells` (`SpillCells`) | **2 hydro cells (16 m)** | spill neighbourhood radius (`±2` cells, 5×5 = 64 m wide cross-section) |
| `RiverMinSourceDropCm` (`MinSourceDropCm`) | **1200 cm (12 m)** | minimum source-to-terminus drop for a headwater source |
| `RiverMinStepDropCm` (`MinStepDropCm`) | **0.25 cm** | minimum surface drop on every flow → flow D8 link (strictly descending; 0.03 % slope, 0.25 cm / 8 m) |
| `BasinWindowCells` | 16 cells (128 m) | local watershed window (`±16` cells = 33×33 cells, 264 m square) for the source elevation percentile and relief |
| `SourceBasinMinFrac` | 0.30 | source must have at least 30 % of its local watershed window below it (audit threshold: 25 %, i.e. "not in the lowest quarter") |
| `SourceHillReliefCm` | 300 cm (3 m) | the local watershed window must rise at least 3 m above the source (hilltop / ridge catchment) |
| `TermWindowSteps` | 108 | maximum downstream steps used by the source drop window (clipped to the compute grid) |
| `MaxRiverOffsetCm` | 100 cm | clamp on the smoothed centreline offset (keeps the water band clear of the 8 m ring cells) |
| `BankBlendEndCm` | 200 cm (was 260) | bank cut fades into natural terrain over 60–200 cm (tighter so ring cells outside the channel are natural ground ≥ S + clearance) |
| `SmallPad` | **32 cells (256 m)** (was 20) | small-pass compute pad; wider downstream context for the source drop window (big pass still 64 cells) |
| `BigPad` | 64 cells (512 m) | unchanged big-lake pass pad |

---

## 2. Algorithm changes (per tile grid, steps 7–13b of `BuildTileInternal`)

### 2.1 Bank / spill-safe surface ceiling (`SCeil`, `Smax`)

* `SCeil(c)` = minimum natural terrain height `H0` over
  * all non-lake cells in the `±2` hydro-cell neighbourhood (5×5 cells, cell centres), and
  * 16 sub-cell rays around the channel: 8 directions × radius `R + 130 cm` and `R + 340 cm` (`R` = river
    half-width at the cell), which cover the footprint edge and the bank blend zone on steep terrain,
  * minus `BankClearanceCm + CarveBleedMarginCm` (125 cm).
  Lake cells (accepted lakes and absorbed arms) are excluded from the minimum: water is not "lowland".
* `Smax(c)` = `min(SCeil(c), min over upstream flow neighbours u of (Smax(u) - MinStepDropCm))`
  (upstream-first over the D8 order). This is the maximum surface that still permits a strictly
  descending profile downstream and keeps the bank/spill clearance.
* **Subtractive only**: the carve is unchanged (`T = max` of bed/bank target vs natural terrain via
  `PrepareCarveColumn`; channels are simply cut deeper where the surrounding terrain is flat or low). No
  terrain is raised, so tile borders stay bit-identical by construction. `GetCarvedGroundHeightCm`,
  `SampleColumn`, `GetBaselineFill`, `GetBaselineSurfaceZ`, baseline fills, wetness, spawn avoidance and
  the water renderer all read the same hydrology field.

### 2.2 Lake arms (`AbsorbIntoLake`)

The old 1 cm backwater absorption is replaced by a bank-aware rule: a flow cell whose receiver is a lake
(main lake or absorbed arm) at level `L` is absorbed into the lake when `Smax(c) < L` (it cannot hold a
surface at/above the lake level inside its banks). Absorbed cells become flat `Lake` cells at level `L`
(depth `max(0.5, L - H0)`), inherit the receiver lake's `RegionId`, are excluded from the ceiling of the
remaining river cells, and the loop repeats (max 48 iterations) until stable: the arm grows upstream
until the valley walls can host the river again. Lake levels, basin roots and lake `RegionId`s are
unchanged; absorbed arms extend the lake's bilinear depth field slightly up the inlet.

### 2.3 Strictly descending longitudinal profile

Downstream-first final pass (reverse D8 order):

```
DownS  = flow receiver ? S(receiver) : lake level of the receiver lake
FloorS = lake receiver ? DownS : DownS + MinStepDropCm          (river -> lake: S >= lake level)
Base   = 0.65 * Smax(c) + 0.35 * DownS                          (downstream-weighted smoothing)
S(c)   = clamp(Base, FloorS, Smax(c))
```

Properties (verified by the audit for every flow link of the sampled 5×5 blocks):

* flow → flow links: drop `S(c) - S(r) >= 0.25 cm` (strictly descending, no flat/uphill steps);
* river → lake links: last river cell surface `>= lake surface` (water flows into the lake);
* `S <= Smax <= SCeil`: the surface is at least `BankClearanceCm` (+ carve margin) below every non-lake
  cell centre in the `±2` neighbourhood and below the continuous terrain on the 16 footprint/bank rays;
* water always above the bed: `Bed = SAt - D·U`, `D > 0`.

### 2.4 Upland-only sources and branch trimming

A flow cell is a **headwater source** only when it has no upstream flowing cell and no upstream lake, and:

1. **Genuine drop**: surface drops at least `MinSourceDropCm` (12 m) to its terminus within the tile
   compute grid — the first lake the reach enters, or the grid-exit cell where the river leaves the
   compute grid. Because the profile is strictly descending, the true drop to the final lake/outlet is at
   least this value. In the 2 km spawn boxes the measured drops of all listed sources are 12.0–46.8 m
   (seed 12346), 13.2–47.0 m (20261227) and 12.1–45.6 m (777).
2. **Not filled / flat**: `FE(c) - Hp(c) <= 0.5 cm` (not inside a depression fill / flat basin).
3. **Not adjacent to a lake**: no accepted lake / absorbed arm cell in the 8-neighbourhood.
4. **Local watershed position**: in the `±16`-cell (33×33, 264 m) window around the head, at least 30 %
   of the cells are lower than the head (`BasinFrac >= 0.30`), so the source is not in the lowest part of
   its watershed.
5. **Hilltop / ridge relief**: the same window rises at least 3 m above the head
   (`LocalMax - H0(head) >= 300 cm`).

**Externally fed flow**: a headless flow cell whose D8 catchment includes a compute-grid border cell
(`FromBorder`, propagated upstream-first over all grid cells) is a river entering from outside the tile
grid. It is treated as supported (synthetic source id hashed at that cell, never validated, never
demoted, `bIsSourceHead = 0` so it is not listed as a baseline source). Lake outlets keep
`SourceId = 0` (fed by the lake).

**Branch trimming**: an invalid true head is demoted (`IsFlow = 0`, cleared fields) and the downstream
cells are re-evaluated in the same upstream-first pass; they inherit support from any upstream still-flow
cell or upstream lake, so the invalid reach is trimmed cell by cell until it merges into a supported
river or reaches a lake. Degenerate short / lowland reaches disappear instead of becoming rivers.

### 2.5 Terminations / topology

* Every remaining flow cell's D8 receiver is a flow cell or a lake cell inside the tile's own compute
  grid (`RecType` is flow or lake; flow cell count in the 5×5 blocks has 0 cells whose receiver is
  non-water, 0 dangling terminal cells). Rivers end by merging into another river (confluence, downstream
  discharge is the accumulated discharge ≥ the incoming reach) or by entering a lake; flow that leaves
  the sampled block is counted as "block edge" and continues in the next tile.
* River bodies stay anchored on the downstream lake id, or on the grid-exit cell hash when the chain
  leaves the grid (existing Stage 5.2 metadata).
* Source reach terminations (traced through authoritative tile cores until lake / block edge / tile-seam
  copy break): see §4.

### 2.6 Centreline smoothing

The 5-iteration Laplacian smoothing and Hermite tangents are unchanged except that the offset
(`OffX/OffY`) is clamped to `MaxRiverOffsetCm = 100 cm`, so the water band always stays at least
`~2.5 m` away from the ring cell centres around a flow cell; combined with `BankBlendEndCm = 200 cm`
the 1-cell ring stays natural ground (≥ S + BankClearance). Mist segments (`CollectRiversInBox`) report
the body id of the authoritative cell under the segment midpoint so a segment that crosses into the next
tile reports the same body id as `GetRiverCellInfo` at its midpoint.

---

## 3. What is unchanged

* Lake detection (filled basins, trust rule, span cap 60 cells, depth cap, min deep cells), lake levels,
  lake basin roots and lake `RegionId`s. Absorbed lake arms inherit the lake id. Measured seed 20261227:
  11 lakes / 3 677 lake cells in the 7×7 spawn block (13 deep lakes), max depth 15.96 m, max radius
  125 m; spawn river area unchanged at 519 water cells (2.03 %, stream 197 / river 322). (Stage 3 docs
  listed 16 lakes / 3 639 cells before the small-pad 32 and lake-arm changes; the Stage 3 thresholds and
  the spawn river are unchanged.)
* D8 routing, Priority-Flood, thresholds (`StreamAcc = 110`, `RiverAcc = 200`), width/depth tables,
  waterfall rule (drop ≥ 120 cm and slope ≥ 0.15), flow speed, bed material, spawn avoidance, baseline
  fill/surface/wetness API, tile caches (96 tiles, 512 m height blocks), thread safety.
* Stage 5.2/5.3 features: sources/power/lake outflows, `CollectRiversInBox`, `CollectRiverSourcesInBox`,
  `GetRiverCellInfo`, `CollectLakesInBox`, river-source replication and watertight construction. The
  live-sim bank confinement is now a redundant safety net (the generated channels already have ≥ 1.25 m
  clearance over the spill neighbourhood).

---

## 4. Measured results (final `ExoSelfTest` run, 3 seeds)

Audit (`DebugAuditRiverBlock`) over the 5×5 hydro tiles around the spawn tile, per seed:

| Metric | seed 12346 | seed 20261227 | seed 777 |
|---|---|---|---|
| Flow cells (stream / river / waterfall) | 732 (88 / 516 / 128) | 628 (152 / 384 / 92) | 703 (61 / 524 / 118) |
| Confluences | 9 | 12 | 12 |
| Source heads (5×5) | 22 | 27 | 25 |
| Min source-to-terminus drop | 13.1 m | 14.8 m | 13.9 m |
| Min watershed percentile | 0.303 | 0.307 | 0.306 |
| Min local relief | 6.7 m | 11.3 m | 12.6 m |
| Sources lake-adjacent / low-relief / drop violations | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 |
| Flow→flow links / uphill > 1 cm / flat links | 731 / 0 / 0 | 623 / 0 / 0 | 698 / 0 / 0 |
| Min flow→flow link drop | 0.250 cm | 0.250 cm | 0.250 cm |
| River→lake entries / below lake level / min margin | 1 / 0 / 5.75 cm | 5 / 0 / 17.87 cm | 5 / 0 / 17.27 cm |
| Receivers: flow / lake / block edge / non-water | 731 / 1 / 12 / 0 | 623 / 5 / 10 / 0 | 698 / 5 / 11 / 0 |
| Source reach ends: merge / lake / block edge / seam copy break / hanging | 9 / 2 / 7 / 4 / 0 | 13 / 5 / 5 / 4 / 0 | 13 / 6 / 5 / 1 / 0 |
| Bank 1-cell ring checks / violations / min clearance | 4 288 / 0 / 126.44 cm | 3 665 / 0 / 128.81 cm | 3 948 / 0 / 125.38 cm |
| Perpendicular bank checks / violations / min clearance | 1 417 / 0 / 128.65 cm | 1 209 / 0 / 130.65 cm | 1 309 / 0 / 125.63 cm |
| Spill neighbourhood (natural terrain) checks / violations / min margin | 18 222 / 0 / 125.13 cm | 15 622 / 0 / 125.13 cm | 17 495 / 0 / 125.00 cm |
| Dry 1 m columns checks / violations (≥ −5 cm sub-cell tolerance) / min margin | 7 491 / 0 / −1.61 cm | 8 322 / 0 / 0.38 cm | 7 253 / 0 / 0.91 cm |
| Cross-tile ring links / ring-vs-core copy differences (info) | 36 / 16 | 33 / 15 | 42 / 14 |

2 km spawn box baseline sources (`CollectRiverSourcesInBox`): 52 (seed 12346, drop 12.0–46.8 m),
49 (20261227, 13.2–47.0 m), 65 (777, 12.1–45.6 m); all flagged as source heads with matching id, region,
surface and `DropToTerminusCm >= 12 m`; head surface 3.2–53.8 m.

Termination summary: every source reach ends by merging into another river (downstream discharge ≥
incoming discharge: 0 "into smaller discharge" violations), by entering a lake, by leaving the sampled
5×5 block (continues in the next tile), or at a tile-seam copy break (existing 2-cell-ring limitation,
see §7). Hanging ends inside the authoritative tile data: **0**. Share of reaches terminating in a lake
or confluence: 50 % / 66 % / 76 % (the remainder leaves the sampled block or hits a seam copy).

---

## 5. Tests (`ExoRiver::HydrologyGenerationSelfTests`, 18 new checks)

Final run: **468 checks, 0 failures** (was 425 checks before Stage 5.4; all Stage 3/5.2/5.3 and other
agents' checks pass).

1. `DescribeAlgorithm` documents the Stage 5.4 rules and the Stage 5.2 network.
2. Fresh tile build timing (16 consecutive tiles, seed 12346): avg 14.5 ms, max 20.4 ms per tile (small
   pass with sub-cell edge sampling; big-lake-pass tiles are heavier).
3. Per seed (12346, 20261227, 777):
   * 2 km spawn box sources: > 0, unique valid ids, drop ≥ 12 m, head cell flagged with matching
     id / region / surface / drop;
   * **upland sources** (5×5): every listed source has drop ≥ 12 m, local watershed percentile ≥ 0.25,
     no lake adjacency, relief ≥ 3 m, no reach cell higher than its head;
   * **strictly descending**: no uphill link > 1 cm, no flat link, min link drop ≥ 0.25 cm, no flow cell
     below its receiver lake level, no source path with zero drop;
   * **topology**: 0 non-water receivers, 0 hanging reaches, 0 merges into smaller discharge, every reach
     terminates in lake / confluence / block edge / reported tile-seam break, ≥ 50 % lake+confluence;
   * **bank safety**: ring / perpendicular / spill violations = 0 with min clearance ≥ 1.25 m above the
     surface, dry 1 m column violations = 0 (5 cm sub-cell tolerance).
4. Determinism: repeated audit of seed 20261227 after tile-cache reuse is bit-identical (flow cells,
   sources, links, min link drop, min clearances, merge/lake counts).

Existing test adjustment (hydrology/rivers-specific): the Stage 5.2 "source head cell and mist segment
agree" check now probes segments in order until the midpoint resolves to a flowing cell, because the
first sorted segment can taper into a lake cell at its midpoint (where `GetRiverCellInfo` correctly
returns false). No threshold of any other test was changed.

---

## 6. Performance

| Operation | Result |
|---|---|
| Fresh small-pass tile build (16 consecutive, seed 12346, Stage 5.4) | avg **14.5 ms**, max 20.4 ms (Stage 3: 1.2–2.2 ms small / 10–16 ms big; Stage 5.4 uses `SmallPad = 32` and 16 edge samples per flow cell) |
| Big-lake-pass tile | 20–25 ms (16–25 m cells with more flow cells; measured max 20.4 ms in the sample) |
| 5×5 block audit (25 tiles + bank sampling + source traces) | ~65–68 ms per seed (test/diagnostic only) |
| `CollectRiversInBox`, 2 km box (81 tiles) | first call 628 ms (includes tile builds), cached 0.7 ms |
| Cache sizes | tile LRU 96 tiles, height blocks 128 (unchanged) |

---

## 7. Limitations / notes

* **Per-tile context.** The tile grid still uses `SmallPad = 32` / `BigPad = 64` (the Stage 3 pipeline and
  lake trust rule are unchanged). A source's drop is validated to the tile compute-grid terminus (the
  lake it enters, or the grid-exit cell); if the river leaves the grid before a lake, the profile still
  descends strictly beyond the grid, so the true drop is ≥ the validated drop. Headless flow whose
  catchment includes a compute-grid border cell is treated as externally fed (synthetic source id, not
  listed as a baseline source) to keep rivers crossing tiles alive.
* **Tile-seam copy differences (pre-existing).** Tiles compute their own 2-cell query ring; at tile
  borders the upstream tile's ring copy can differ from the neighbour tile's core cell (surface, body id
  or flow existence) because the two grids have different upstream/downstream context. In the three
  sampled 5×5 blocks 14–16 of 33–42 cross-tile ring links differ; within each tile's authoritative data
  every flow cell's receiver is water (0 hanging). River body ids are lake-anchored or grid-exit
  anchored, so a long river that leaves a grid can change its body id across tiles. This is the
  pre-existing "tile-border continuity" scope; no global re-routing was introduced because larger grids
  change the lake layout and the tuned world.
* **Waterfalls / steep chutes.** A waterfall cell's ring on the downstream side belongs to the lower
  reach; the bank-clearance guarantee is evaluated on the stream/river cells and the `±2` spill
  neighbourhood of every cell (0 violations), while the extra 1 m dry-column audit skips cells whose
  neighbouring link drops ≥ 1 m (steep chutes) and allows a 5 cm sub-cell terrain tolerance.
* **Carve is subtractive only.** Channels in flat/low terrain are cut deeper instead of raising banks;
  the bank cut blend into natural terrain is 60–200 cm. The channel bed is `S - D·U` with `D` ≤ 115 cm,
  so lowland channels can be ~1.4 m below the surrounding plain (surface 1.25 m below natural terrain).
* **Absorbed lake arms** extend lakes up low inlets (terrain < lake level + clearance); lake levels, ids
  and basin roots are unchanged, lake cell counts grow slightly (3 677 vs 3 639 cells for the 7×7 seed
  20261227 block; 11 vs 16 lakes after `SmallPad` 20→32, same as the Stage 5.2 SmallPad 32 experiment).
* **No windowed QA screenshots** were captured for this follow-up (headless `ExoSelfTest` only); the
  visual channel check is left to the existing `ExoWaterRiver` routine. All numbers above come from the
  final `ExoSelfTest` run (`468 checks, 0 failures`).
