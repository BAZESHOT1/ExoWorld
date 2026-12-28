# Stage 3 — Water Simulation (Water Engine, Agent A2)

Implementation of `UExoWaterSubsystem` — the sparse volumetric, mass-conserving water simulation
behind dug pits, player dams, diverted channels, flooded caves and waterfalls.

| File | Role |
|---|---|
| `Source/ExoWorld/Water/ExoWaterSimCore.h` | Pure C++17 simulation core (no Unreal headers): chunk columns, fluent working set, flux, boundary reservoirs, sleep, ledger, events dirtiness. Shared by the adapter **and** the offline harness. |
| `Source/ExoWorld/Water/ExoWaterSimulation.cpp` | Unreal adapter: terrain + hydrology host, region focus/tick budget, world queries, debug edits, events, persistence deltas, stats. |
| `Source/ExoWorld/Water/ExoWaterSimulation.h` | Public contract (unchanged API). Private additions only: out-of-line ctor/dtor and raw `FImpl*` (see “Header changes”). |
| `Tools/WaterHarness/` | Offline harness (`WaterHarness.cpp`, `build_and_run.ps1`, `harness_output.txt`) that links **only** `ExoWaterSimCore.h` with synthetic terrain/hydrology. |
| `WATER_SIMULATION.md` | This document. |

> **Stage 3.1 update — deep-lake vertical range fix (A9 QA).** The active-column vertical range
> used to be derived from the column's natural terrain height only (`[H − 800, H + 200]`), so a
> deep hydrology lake whose natural terrain / carved bed lies far below its surface was truncated:
> the water surface stopped at the top of the range (e.g. 800 cm instead of 1643 cm), the column
> depth collapsed to a few metres, diving reported decreasing depth, and lateral spill at the
> truncation edge raised fake waterfall flags/sheets. The range is now **water-aware**
> (`ExoWaterCore::ComputeColumnRange`): every active column covers the full baseline water body
> (surface + air margin above, bed + margin below, water depth capped at 42 m) unioned with the
> terrain range, and out-of-range vertical neighbours are **walls**, never reservoirs. Deep full
> water cells are **dormant** (not in the fluent working set) so a 40 m lake costs O(surface) per
> step, not O(depth × 1024). Columns that activate before their chunks are loaded keep saved
> droplet overrides and materialise baseline water + overrides when `OnChunkReady` arrives. See
> §3.5, §4, §12 (tests 7–11 + in-engine evidence) and §13.

Quick start (offline validation, no Unreal):

```powershell
powershell -ExecutionPolicy Bypass -File Tools\WaterHarness\build_and_run.ps1
```

---

## 1. Algorithm choice and trade-offs

The engine is a **conservative sparse cellular free-surface solver**: 1 m cube cells on the integer
world lattice, volumes in cm³, pair-wise head-driven flux swept in deterministic Gauss-Seidel order.

| Candidate | Why not chosen |
|---|---|
| SWE / shallow-water grid | Needs a continuous thin film on every cell and CFL-limited advection (~cm/s × dt / dx); steep terrain, 1 m open pits and arbitrary dug caves are unstable or leak. Overkill for gameplay-level rivers/lakes/pits. |
| SPH / particle water | Expensive (10³–10⁴ particles per puddle), hard to make deterministic and persistent (needs particle state in saves/RPCs), and the contract is a cell-based volume/delta model. |
| Classical cellular automata (e.g. “1/4 of excess per step” to the lowest neighbour) | Simple, but non-symmetric and non-conservative unless carefully capped; level surfaces develop staircase artefacts and edges have no notion of head equalisation. |
| **This solver: cell volumes + free-surface head + capped pair-wise flux (Gauss-Seidel)** | Exactly conservative in double precision (ledger error ~1e-9), deterministic order, no CFL blow-up thanks to under-relaxation β < 0.5, handles vertical drops/caves directly, trivially supports solids/barriers/boundary reservoirs, sparse working set + sleeping gives ~0.1–1 ms steps. Trade-offs: 1 m resolution, free surface per cell (no sub-cell pressure term, see limitations), diffusive time scale (~2–4 cells²/s). |

Everything below is implemented twice-consistent: the UE adapter owns only terrain/hydrology queries
and DTO marshalling; all physics, region activation, ledger and delta bookkeeping are in
`ExoWaterSimCore.h` and are what the harness exercises.

---

## 2. Data model and units

* Units: world cm, Z-up; water cell = 100 cm cube aligned to the integer-metre lattice
  (`ExoWater::WorldToCell`); volume in cm³ (`CellVolumeCm3 = 1,000,000`), velocity cm/s.
* **Free-surface head** of a cell: `H = OriginZ + Volume / 10000` (cm). `Volume/A` is exactly
  `fill * 100 cm`, so `H` is the water surface inside the cell (`fill = Volume / 1e6`).
* **Chunk column**: 32 × 32 cells in XY (32 m) with a vertical layer range computed by
  `ExoWaterCore::ComputeColumnRange` from the terrain height `H` at the column centre
  (`UExoChunkSubsystem::GetTerrainHeightCm`) **and** the baseline hydrology water bodies of the
  column's 1024 cell columns (`ExoHydrology::SampleColumn` scan):
  * land column (no baseline water): `[H − BelowCm, H + AboveCm]` (defaults 800 / 200 → 11 layers);
  * water column: union of the terrain range and `[max(bed, surface − 4200) − bedMargin, surface + surfaceMargin]`
    where `surfaceMargin = clamp(AboveCm, 150, 600)` cm, `bedMargin = clamp(BelowCm, 400, 1200)` cm,
    `surface` = highest baseline water surface and `bed` = lowest baseline bed in the column.
    The water interval is always kept (at most 46 m tall); terrain-only extents are trimmed first so
    the range never exceeds `MaxLayersPerColumn = 64` layers.
  * Examples: the A9 basin (natural H = 600, lake surface 1643, bed 500) → `[-300, 1843]` = 23
    layers (Z −4..18) instead of the old `[-200, 800]` (11 layers, surface truncated at 800 cm);
    a 30 m lake → ~51 layers; an 80 m lake is capped to 42 m below the surface → 53 layers.
  * Activation order of magnitude: land columns 11,264 cells; deep lake columns 20–55k cells
    (max 65,536) → 1024 cells per layer.
  * `ActiveRadiusChunks = 1` → 3×3 columns; `ActiveRadiusChunks = 2` (default) → 5×5 columns.
    Land-only region: 101k / 282k cells. A 72 m radius deep lake inside an R=2 region measured
    431k cells (mixed lake + land columns), ~79k water cells of which only ~33k are fluent.
  * 3D render/persistence chunk coords: `CellToChunkCoord(cell)` (32 cells per axis) — used for
    dirty sets, deltas and events.
* **Cells** are pooled per active column (`FCell`, ~110 B each) and indexed through the column’s
  dense grid `Grid[(ly*32+lx)*Layers + (z − ZMin)]` (cell index ≥ 0, −1 empty/unloaded). Solid cells
  are stored as cells with `CF_Solid` (no volume) so neighbour lookups need no extra solid set.
  * `Volume` (double, 0..1e6), `BaseVol` (baseline hydrology volume, float), `Vel[3]` (smoothed
    cm/s), `OutFlux[3]` / `AbsFlux` / `StepStartVol` (per-step scratch), `BoundBase[6]` (cached
    baseline volume of the neighbour in each direction), flags (`Solid`, `Barrier`, `Provisional`,
    `Waterfall`, `Fluent`, `DeltaStored`, `Changed`), `BodyType`, `RegionId`.
* **Fluent working set / dormant deep water**: `Fluent` is a **key-sorted vector** (`FluentSet`
  for dedupe, `PendingFluent` merged sorted once per step) → deterministic sweep order and no
  hashing in the edge loop. It contains:
  * every **partial** water cell (`0 < Volume < 1e6 − 0.5`): the free surface, and
  * every **non-full air neighbour** of any water cell (empty frontier cells, partial neighbours),
    plus border empty air cells facing a horizontal baseline reservoir.
  * A **full** water cell (`Volume ≥ 1e6 − 0.5`) that was never disturbed — typical for the deep
    body of a lake/river — is **dormant**: it is not in the fluent list. A dormant cell cannot
    receive (it is full); it only needs to send when an adjacent non-full cell appears. Edge
    ownership therefore is: an edge between two fluent cells is processed by the lower-key cell
    (its `+X/+Y/+Z` sweep); an edge touching a non-fluent neighbour (dormant water, solid) is
    processed from the fluent side in whatever direction it lies (see §3). When a dormant cell
    loses water (donor in such an edge) it becomes partial and joins the fluent set together with
    its frontier; a partial cell that fills up stays fluent (only baseline-full cells start dormant).
    Dormant cells still count as water cells in stats/queries and are read by `CollectCellsInBox`,
    `GetColumnWater`, queries etc.
* **Barriers** (`TMap<FIntVector,uint8> Barriers` in the adapter, mirrored in core): barrier cells
  block all flux, hold no water; water present at placement time is removed and booked as
  `DebugRemoved`.
* **Deltas**: `DeltaVolumes` (cell → absolute volume, present only when `|Vol − baseline| > 1 cm³`),
  `AppliedDeltas` (cells known to have a record in the saved chunk files, see §8), `Barriers`.
  Columns can be deactivated and re-activated without losing state.

---

## 3. Simulation step

`FSimulation::Step()` (fixed `dt = FixedStepSeconds`), strict phases:

1. **Merge** `PendingFluent` into the sorted `Fluent` vector.
2. **Reset** scratch (`OutFlux`, `AbsFlux`, `StepStartVol`, `Changed`, `WaterfallNext`,
   per-column `StepChange`) for awake columns; precompute `bHasAwakeNeighbour` per sleeping column.
3. **Edge sweep**: iterate `Fluent` in sorted `(X,Y,Z)` order (Gauss-Seidel, in-place). For each
   cell examine directions `+X, −X, +Y, −Y, +Z, −Z` (6 dense-grid neighbour lookups):
   * neighbour outside the grid/unloaded → `ProcessBoundary` (horizontal: reservoir or wall;
     vertical: always wall, see §3.2);
   * neighbour inside the grid: the pair is processed if the direction is positive (`+X,+Y,+Z`) **or**
     the neighbour is not fluent (dormant full water or solid/barrier is skipped for negative
     directions, dormant water is processed from the fluent side in any direction). When both
     endpoints are fluent, only the lower-key cell owns the edge (its positive-direction sweep), so
     each pair is visited exactly once in deterministic order.
   Sleeping columns are skipped entirely unless they touch an awake column (`bHasAwakeNeighbour`,
   cost O(1) per cell).
4. **Per-cell finish** (awake columns): velocity from outgoing flux, waterfall commit, tiny-volume
   trim, delta/event/render dirtiness, net-volume render threshold.
5. **Sleep bookkeeping** per column: `StepChange < 10 cm³` for `SleepQuietSteps = 6` consecutive
   steps → column sleeps (velocities below 20 cm/s zeroed, waterfall flags cleared, deltas synced
   exactly, `StepStartVol` etc. reset). Sleeping columns are skipped in phases 2–4; any edit,
   barrier change, boundary/inflow or neighbouring awake column transfer wakes them immediately.
6. **Prune** frontier cells that no longer touch water or a reservoir.

`Tick()` additionally skips stepping completely when `IsIdle()` (all columns asleep, no pending
fluent cells), so an idle world costs ~0 simulation time.

### 3.1 Flux equation (internal edges)

For edge `(A, B)` (B = A + direction, `dirSign = ±1` on the axis):

```
H(c)   = 100·c.Z + Volume(c) / 10000                     [cm]
dh     = H(A) − H(B)
skip if |dh| < HeadEpsilonCm (0.05 cm)                   dead-band
donor  = head-high cell, receiver = other; skip if donor.Volume ≤ 0 or receiver full
dv     = β · A_cell · |dh|                               β = Relaxation · Rate · dt
dv     = min(dv, donor.Volume, CellVolume − receiver.Volume, CapFrac · CellVolume)
donor.Volume -= dv;  receiver.Volume += dv               (double precision, ledger unchanged)
```

*Horizontal*: `β_h = clamp(Relaxation · RateHorizontal · dt, 0, 0.22)`,
`RateHorizontal = 3.5 s⁻¹`, `CapFrac = 0.5` of a cell per step.
With defaults (Relaxation 0.55, dt 0.10 s): `β_h = 0.1925`.
At a 100 % head difference the nominal velocity is `Rate · dh = 350 cm/s` (capped by
`MaxFlowSpeedCmS = 600` for the reported velocity); typical 15–45 cm head differences give
50–160 cm/s.

*Vertical* (`+Z` edges only; disabled when gravity is off): `β_v = clamp(Relaxation · RateVertical · dt, 0, 0.42)`,
`RateVertical = 7.0 s⁻¹` → `β_v = 0.385`, `CapFrac = 1.0`. With `H = bottom + fill·100` a full lower
cell has exactly the head of an empty upper cell, so upward flux requires the lower head to exceed
the upper cell bottom; in practice vertical flux is **gravity-driven downward** (a sealed vertical
shaft settles bottom-up; water spreads sideways through horizontal edges and falls through open
cells). `Falling`: 1 m³ above an empty cell with 2 m drop transfers 60–77 % in the first step.

*Why these rates (stability)*: a two-cell exchange with `h = bottom + v/A` has
`Δ(v_A − v_B) = −2β (v_A − v_B)` per sweep, so `β < 0.5` is necessary for the pair and a 6-neighbour
3D Gauss-Seidel sweep is comfortably contractive with `β ≤ ~0.25`. Larger rates (e.g. 100 s⁻¹ as
“cm/s per cm head” without area scaling) correspond to `β ≈ 5.5`, which overshoots and sloshes
against the 50 % cap forever. The core therefore clamps β to `BetaMaxH = 0.22`,
`BetaMaxV = 0.42`, `BetaMaxB = 0.35` regardless of user settings — raising `RateHorizontal` without
lowering `Relaxation` or `FixedStepSeconds` saturates at the clamp (documented tuning guidance).
The harness confirms no limit cycle: 5×5 basin settles in 56 steps with ≤ 0.012 cm/step maximum
head change in the last 8 awake steps and a frozen state afterwards.

*Dead-band accuracy*: edges stop at `|dh| < 0.05 cm`, so a chain of N cells in equilibrium can hold
a residual gradient of up to `N · 0.05 cm` (5×5 basin spread 0.27 cm; 20-cell channel 59.04–59.95 cm
for a 60 cm reservoir). Lower `HeadEpsilonCm` for tighter statics at the cost of more awake steps.

### 3.2 Boundary reservoirs

A **horizontal** neighbour outside the active grid (outside the active columns, or in an unloaded
chunk slot) is:

* a **wall** if its baseline hydrology fill is 0 (land outside the active region);
* a **fixed-head reservoir** otherwise: virtual cell at the neighbour position with volume
  `GetBaselineFill(Seed, Neighbour) · 1e6`, head `H_res = 100·Z_n + fill·100`. Because the
  hydrology fill is “fraction of the cell below the water surface”, the aggregate of per-cell
  reservoirs reproduces the true baseline surface: a full deep cell has head at its top, the
  topmost partial cell has head equal to the actual surface.

A **vertical** out-of-grid neighbour (above the top layer or below the bottom layer of a column) is
always a **wall** (Stage 3.1). The column range always covers the whole baseline water body of that
column (surface + ≥ 1.5 m of air above, bed + ≥ 4 m below), so the only "water" that could sit
above/below the range would be the continuation of the same water body — treating it as a reservoir
created truncation artefacts: a full bottom cell drains into the same lake "below" (its per-cell
reservoir head is one cell lower), and inflow at the top edge fills fake layers. Both are gone.

With the water-aware range, a deep lake that extends past the active radius has **full** water
cells at the region border whose head equals the reservoir head of the outside baseline cell at the
same Z (both `100·Z + 100`), so a deep boundary is in equilibrium; only the partial surface layer
exchanges across the border (and dormant full border cells whose outside baseline neighbour is a
partial surface with a different head are made fluent at activation, see §4).

```
dh = H_res − H(A)
inflow  (dh > 0): dv = min(β_b·A_cell·dh, CellVolume − VolA, 0.5·CellVolume)
outflow (dh < 0): dv = min(β_b·A_cell·|dh|, VolA, 0.5·CellVolume)
β_b = clamp(Relaxation · RateBoundary · dt, 0, 0.35), RateBoundary = 3.6 s⁻¹ → β_b = 0.198
```

Inflow is booked to `BoundaryInflowCm3`/`InflowCm3`, outflow to `BoundaryOutflowCm3`/`OutflowCm3`.
A freshly dug empty cell next to the stream fills to the stream surface through repeated
reservoir transfers (harness test 1: 13×12 channel + 27-cell pit filled to 59.4–59.95 cm from a
60 cm stream, 120.1 m³ boundary inflow). The same mechanism drains a cell that is higher than the
adjacent baseline water surface (test 1b: 1 m³ cell → 300,482 cm³, 699,518 cm³ boundary outflow).

Boundary baseline values are cached per cell and direction (`BoundBase[6]`, baseline hydrology is a
pure function of seed) so boundary edges cost no hydrology calls after the first evaluation.

### 3.3 Velocity, waterfalls

* **Velocity**: each step every awake fluent cell integrates the signed outgoing volume per axis
  (`OutFlux`), converts `v = OutFlux / (dt · 10000)` [cm/s], clamps the magnitude to
  `MaxFlowSpeedCmS`, smooths `Vel += (v − Vel) · VelocitySmoothing` and zeroes tiny values. Using
  outgoing flux (not net momentum) gives correct flow-through velocity in rivers, and cells that do
  not send anywhere decay to zero. Sleeping columns zero velocities below 20 cm/s.
* **Waterfall flags** (`CF_Waterfall`, exposed via `FExoWaterCellView::bWaterfall` /
  `FExoWaterQueryResult::bWaterfall`, counted in stats): computed each step into scratch flags and
  committed only when they toggle (render chunk marked dirty).
  * Vertical: transfer ≥ `WaterfallMinFluxCm3` (0.02 · cell = 20,000 cm³ per step) downward into a
    cell that is not full while the cell below the receiver is air with < 50 % fill (“empty space
    below”, drop ≥ 2 cells) → donor and receiver flagged.
  * Lateral: a horizontal transfer with `|dh| > WaterfallLateralHeadCm` (80 cm) into a cell that was
    < 5 % filled **before** the transfer → donor and receiver flagged; boundary inflow with the
    same head drop into an empty cell flags that cell.
  * Flags are cleared at sleep or when the condition stops.
  * Stage 3.1: with correct vertical ranges there are no height steps at the range top/bottom; a
    flat deep lake produces **zero** `CF_Waterfall` flags (verified: 0 in the lake-centre chunks and
    in the whole water column; the only flags around the A9 basin are 9 cells in the lake's outlet
    cascade where water really drops > 80 cm in 3 cell layers).

### 3.4 Trim, tiny volumes

`effectiveTrim = min(MinFillToKeep · CellVolume, 1 cm³)` (default settings: `0.0005 → 500` is clamped
to 1 cm³; `MinFillToKeep = 0` disables trimming). A cell below the threshold is set to 0 and the
remainder is booked as `Outflow` (not debug/boundary), keeping the ledger exact. This implements the
“snap only below 1 cm³” rule while honouring the settings field.

### 3.5 Deep water: dormant cells, range and depth limits (Stage 3.1)

* **Vertical range never depends on focus Z.** `SetFocus` only changes the active XY chunk columns;
  the Z extent of a column is a pure function of `(seed, terrain height at column centre, baseline
  hydrology of its 32×32 cell columns, VerticalAboveCm/BelowCm)`. Diving/swimming therefore cannot
  change or truncate a lake.
* **Range** (`ExoWaterCore::ComputeColumnRange`): land columns keep `[H − Below, H + Above]`. A
  column containing baseline water additionally covers `[max(bed, surface − 4200) − clamp(Below,400,1200),
  surface + clamp(Above,150,600)]` with `surface`/`bed` = max surface / min bed over the column's
  1024 hydrology samples (`ExoHydrology::SampleColumn`). The water interval (≤ 46 m) is always kept;
  terrain-only extents are trimmed first so the column never exceeds 64 layers. Default settings
  (Above 200, Below 800) give: A9 basin (H 600, surface 1643, bed 500) → `[-300, 1843]` (23 layers,
  Z −4..18), 30 m lake → 51 layers, 80 m lake → capped at 42 m below the surface → 53 layers.
  Water deeper than the 42 m cap is simply not materialised below that depth (the range bottom acts
  as a wall, no drain); A3's current target depths (≤ 35 m) are fully covered.
* **Baseline scan cache**: the 1024 `FExoHydroSample`s sampled for the range scan are cached in the
  adapter (`FImpl::HydroCache`) and reused for every cell's baseline fill/type/region during
  activation: a 40 m deep column costs 1024 hydrology calls instead of ~40,000.
* **Dormant full cells**: baseline water cells that are completely full are not added to the fluent
  working set (a 40 m lake column has ~40k water cells but only ~2k fluent: the partial surface
  layer + the air frontier above it). They wake the moment a neighbour edge makes them lose water
  or an edit/external override touches them. `CollectCellsInBox`, `GetColumnWater`, `QueryWaterAt`,
  stats and deltas still see all cells.
* **Memory**: `FCell` ~110 B; deep lake columns cost up to ~55k cells (~6 MB) each; the measured A9
  lake region (R=2, 25 columns, 72 m radius lake) materialises 431,104 cells (~47 MB).

---

## 4. Activation, region focus and terrain coupling

* `SetFocus(FocusCm)` stores the focus; if the **focus 32 m chunk column** changes the desired
  `(2R+1)²` columns are recomputed immediately: columns outside the radius are deactivated
  immediately (deltas preserved), new columns are queued in `PendingColumns` and materialised
  **incrementally, one column per Tick** (and fully by `ForceSimulateSteps` / edits). `Tick` also
  re-checks the focus every 0.3 s as a safety net and retries activation while the chunk subsystem
  is not initialised yet. Without an explicit `SetFocus` the subsystem follows the spawn point
  until the first `SetFocus` (the manager calls `SetFocus` every tick).
* **Column range at activation**: `ActivateColumn` asks the host `QueryColumnRange(centreX,
  centreY)` → adapter scans the column's 1024 hydrology cell columns, takes the highest surface /
  lowest bed, gets the natural terrain height at the column centre and calls
  `ExoWaterCore::ComputeColumnRange` (§3.5). The core applies `floor(Z/100)` and the 64-layer guard
  (raising the bottom, never the top). `VerticalAboveCm/BelowCm` changes rebuild all columns.
* **Fresh activation** of a cell (`InitCellFresh`):
  1. terrain via `UExoChunkSubsystem::SampleLoadedSdfCm(cell centre)`: loaded & SDF < 0 → solid;
     loaded & SDF ≥ 0 → air; not loaded → **provisional solid** (`CF_Provisional`), re-evaluated on
     `OnChunkReady`. Provisional cells keep any saved `DeltaVolumes` override (nothing is erased);
  2. barrier flag if the cell is in `Barriers`;
  3. air cells: volume = `DeltaVolumes[cell]` if an override exists, else
     `ExoHydrology::GetBaselineFill(Seed, cell) · 1e6` (body type / region id from the sample);
  4. ledger `Initial += v; Current += v`; `DeltaVolumes`/flags synchronised.
  After the column's cells are materialised: partial water cells and all non-full air neighbours
  of water cells become fluent (frontier); full water cells stay dormant; border air cells facing a
  horizontal baseline reservoir become fluent; **dormant full water cells on an XY border become
  fluent when the out-of-range baseline neighbour at the same Z is a partial surface cell with a
  different head** (a spill point / lower water body across the border, e.g. a lake outlet or a
  waterfall step). Cells at XY borders facing a full baseline neighbour (same Z, same head) or land
  stay dormant.
* **Deactivation** of a column: deltas synced exactly, water volume removed from `Current`/`Initial`
  (the water becomes a delta / boundary reservoir again, not an outflow), cells freed, fluent list
  compacted, and the border cells of the four neighbouring active columns are re-checked for new
  reservoir-facing frontier cells (empty air → fluent; dormant full water → fluent when the removed
  column's baseline at that Z has a different head) and woken if needed.
* **`OnChunkReady(ChunkCoord)`**: every materialised cell in that 32 m chunk layer is re-evaluated
  (`ReevaluateCell`):
  * **provisional solid → air** (the column was activated before its chunks loaded — common after
    teleporting into a deep lake): behaves like a fresh activation — `BaseVol` is read from
    hydrology, volume = `DeltaVolumes` override if present, else the baseline fill (full cells for
    the deep body, partial for the surface layer); ledger `Initial/Current` += volume; full cells
    stay dormant, partial cells + air frontier become fluent; deltas synced.
  * **real solid → air** (dig / collapse): `BaseVol` is read from hydrology, the cell starts **dry**
    (volume 0 unless an override exists) and becomes frontier; if baseline > 0 a 0-volume delta is
    recorded so persistence knows the baseline water was removed.
  * **air → solid**: water displaced (`Outflow`), flags cleared, deltas synced, column woken.
  * **air → air**: body type / region id / BaseVol refreshed (baseline is pure, normally unchanged);
    no wake.
  (This closes a hole where provisional columns used to drop baseline water and erase saved
  overrides when they were materialised before their chunks arrived.)
* **`OnChunkUnloading(ChunkCoord)`** is a no-op: live cells already cache solidity and volume and
  keep simulating; `OnChunkReady` re-evaluates when the chunk reloads. `ReevaluateCell` ignores
  cells whose chunk is currently unloaded (no terrain information) instead of turning them solid.
* **`OnTerrainEdited(Ops)` / `OnTerrainEditedAuthoritative(Ops)`**: for each dig op the AABB from
  `FExoVoxelOps::GetDigBoundsCm` is padded by one cell (≤ 64 cells per axis) and every cell whose
  centre is within 1 m of the carved shape (`FExoVoxelOps::DigShapeSignedDistanceCm > −100`) is
  re-evaluated and touched (wake column + fluent). Idempotent. Dug solids become dry air cells that
  immediately start receiving water from fluent neighbours/reservoirs; added solids displace water.
  The authoritative variant also queues `WaterTerrainChanged { Cell = WorldToCell(Op.Center),
  Value = RadiusCm }` (authoritative side only).

---

## 5. Mass ledger

`FLedger` (double, 1 cm³ = 1 unit; `Error = Initial + Inflow − Outflow − Current`):

| Event | Initial | Inflow / Outflow | Boundary / Debug | Current |
|---|---|---|---|---|
| Cell activated with volume v | +v | — | — | +v |
| Column deactivated (volume v) | −v | — | — | −v |
| Internal flux dv | — | — | — | — (A −dv, B +dv) |
| Boundary inflow / outflow dv | — | +dv / +dv | BoundaryIn (+) / BoundaryOut (+); In/Out too | +dv / −dv |
| Trim below 1 cm³ (v) | — | Outflow +v | — | −v |
| Terrain becomes solid, water displaced (v) | — | Outflow +v | — | −v |
| Barrier placed on wet cell (v) | — | Outflow +v | DebugRemoved +v | −v |
| `InjectWater` (v) | — | Inflow +v | DebugInjected +v | +v |
| `DrainWater` (v) | — | Outflow +v | DebugRemoved +v | −v |
| External override (`ApplyChunkDelta`, `ApplyConfirmedEvent`, reset) Δ | — | In/Out by sign | DebugInjected/Removed by sign | +Δ |

Internal flux never touches the ledger (both cells are live), so the only rounding is float noise:
the harness reports **Error = 0.0 cm³** (or ~1e-10) in every test, relative error < 1e-12.
`GetMassLedger()` fills `FExoWaterMassLedger` (including `ErrorCm3`), `IsMassConserved(Tol)` compares
`|Error| ≤ Tol`, and `GetStats().MassErrorCells` counts steps where `|Error| > 100 cm³`
(0 in practice).

---

## 6. Queries

All queries work inside active columns from live cells and fall back to baseline hydrology outside
(`ExoHydrology::SampleColumn` at the cell centre XY), so distant rivers/lakes still answer
correctly without being simulated.

* `QueryWaterAt(P)`:
  * active column: `GetColumnWater(x,y)` scans the column top-down for the topmost cell with
    `Volume > 0` and walks down the contiguous water cells for the bed (`BedZ = bottom of the lowest
    water cell`). Fills `WaterSurfaceZcm`, `ColumnDepthCm = Surface − Bed`, `SubmersionCm =
    Surface − P.Z`, `bInWater = Bed ≤ P.Z ≤ Surface`, body type / region id / waterfall flag from
    the top cell (plus the cell at P if water), velocity from the cell at P or the top water cell
    when `P.Z ≥ Bed` (so floating bodies feel the current), `FlowSpeedCmS`.
  * active column without water → dry (simulated truth, no baseline fallback).
  * outside active columns → `SampleColumn`: surface/bed/type/region/baseline flow
    (`FlowDir · FlowSpeedCmS`), `bInWater = BedZcm ≤ P.Z ≤ SurfaceZcm`.
* `IsUnderwater(P)` = `QueryWaterAt(P).bInWater`.
* `GetWaterDepthAt(P)` = `ColumnDepthCm` when `bInWater`, else 0.
* `GetWaterVelocityAt(P)` = `QueryWaterAt(P).Velocity`.
* `GetColumnSurface(X,Y)` → top cell surface / body / `|velocity|`; baseline outside; false when dry.
* `GetCellView(Cell, Out)` → `FExoWaterCellView` for any materialised cell (including dry/solid with
  fill 0); `DepthCm` is the column depth at that XY, `bBarrier`, `bWaterfall`, `bBaseline`.
* `CollectCellsInBox(Box, Out)` → resets `Out`, returns every live water cell (`Volume > 0`) whose
  cell lies inside the box in deterministic order (column-ascending, `(Y,X,Z)` inside a column),
  with per-column depth. Used by the renderer (32 m chunk + 1 m margin, all Z).
* `CollectDebugCells(Center, Radius, MaxCount, Out)` → appends live water cells with centres within
  the sphere (columns sorted, deterministic) up to `MaxCount`.
* `RaycastWater(Start, Dir, MaxDist, …)` → samples `QueryWaterAt` every 25 cm along the normalised
  ray (max 4096 samples ≈ 102 m), returns the first submerged sample (`OutDist`, `OutHit`,
  `OutSurfaceZcm`).
* `GetActiveChunkBounds(Min, Max)` → chunk-column rectangle (Z = 0).
* `CollectLakesInBox` → `ExoHydrology::CollectLakesInBox(Seed, Box, OutLakes)`.

---

## 7. Edits (`InjectWater`, `DrainWater`, barriers, gravity/speed, touch)

All edits flush pending column activations first and operate on active cells whose **centre** is
within `RadiusCm` of the point (documented choice: a radius of 50–100 cm around a cell centre hits
that cell; the sphere test is on cell centres, geometry is deterministic and sorted by key).
Edits outside active columns are no-ops (baseline governs there). Each edit marks render chunks,
syncs deltas, wakes columns and queues event-candidate cells.

* `InjectWater(P, R, V)`: distributes `min(V, Σ free capacity)` proportionally to each air cell’s
  free capacity (capped per cell), books `DebugInjected/Inflow/Current`, returns added volume.
* `DrainWater(P, R)`: removes all water in the radius, returns removed volume, books
  `DebugRemoved/Outflow/Current`.
* `AddBarrier(P, R, Kind)`: adds barrier cells in the radius (air or solid), returns the number of
  newly added cells. Water in newly barrier cells is removed (`DebugRemoved/Outflow`). Emits one
  `WaterBarrierDelta { Cause = Kind, Value = 1 }` per changed cell and one
  `WaterDamCreated { Cell = WorldToCell(P), Value = R, Cause = Kind }` when ≥ 1 cell changed.
* `RemoveBarrier(P, R)`: removes barrier cells in the radius (even outside active columns),
  re-opens/wakes the cells, emits `WaterBarrierDelta { Value = 0 }` per cell and
  `WaterDamDestroyed { Cell = WorldToCell(P), Value = R }`.
* `SetGravityEnabled(false)` disables vertical edges/boundary transfer; re-enabling wakes all
  columns. `SetSpeedScale(s)` scales the accumulator (0..8, clamped). `ForceSimulateSteps(N)` runs
  N fixed steps immediately (flushes activations, flushes cell events, updates `LastSimMs`).
* `TouchCell(Cell)` wakes the cell’s column and marks the cell + air neighbours fluent (no-op
  outside active columns / for solid or barrier cells).

---

## 8. Events, dirty tracking and persistence deltas

### 8.1 Events (`DrainPendingEvents`)

Server/standalone only (`bAuthoritative`); sequences are assigned by the manager. `WorldSeed` and
`Sequence` are left 0. `DrainPendingEvents` appends and clears the queue; it does **not** flush
coalesced cell deltas (they flush on the 0.25 s timer, on `ForceSimulateSteps`, and after barrier
edits), so draining every tick does not flood the journal.

| Event | When | Fields |
|---|---|---|
| `WaterBarrierDelta` | barrier cell added / removed (debug edit or `ApplyConfirmedEvent`) | `Cell`, `Cause = Kind`, `Value = 1 add / 0 remove` |
| `WaterDamCreated` / `WaterDamDestroyed` | ≥ 1 barrier cell changed in `AddBarrier` / `RemoveBarrier` | `Cell = WorldToCell(P)`, `Value = RadiusCm` (+`Cause`) |
| `WaterCellsDelta` | coalesced cell volume change | `Cell`, `VolumeCm3 = absolute volume`, `Value = 0` |
| `WaterTerrainChanged` | `OnTerrainEditedAuthoritative` (one per op) | `Cell = WorldToCell(Op.Center)`, `Value = Op.RadiusCm` |

**Cell-delta coalescing**: during the step every changed cell is offered to `PendingEventCells`
(dedup set). Every 0.25 s (`EventFlushTimer`) `FlushCellEvents` iterates the set in key order:
`Cur` = live volume (0 for solid/barrier cells) or `DeltaVolumes`/baseline for non-live cells,
`Base` = effective baseline. Rules (`Threshold = EventCellThresholdCm3 = 20,000 cm³ = 0.02 m³`):
* no previous emitted value: emit `Cur` when `|Cur − Base| > Threshold`;
* previous emitted value exists: emit when `|Cur − lastEmitted| > Threshold` — either the new
  `Cur` if it still deviates from baseline, or exactly `Base` (and stop tracking) when the cell
  returned to baseline; tiny drift ≤ 1 cm³ just stops tracking.
The last emitted value per cell is kept in `LastEmittedVolumes`. Clients therefore converge to the
authoritative state with ≤ 2 cm level quantisation per event and always receive an explicit reset
when a cell returns to baseline.

### 8.2 Applying confirmed events

`ApplyConfirmedEvent` / `ApplyConfirmedEvents` (clients; also safe on server):
* `WaterCellsDelta` → `ApplyDeltaCell`: updates `AppliedDeltas[Cell]`, sets `DeltaVolumes` (erased if
  within 1 cm³ of baseline), updates the live cell if materialised (volume change booked as
  `DebugInjected/Removed` to keep the ledger identity), marks fluent/wake/render chunk dirty and the
  chunk dirty for deltas, records `LastEmittedVolumes`.
* `WaterBarrierDelta` → set/clear barrier cell (water displaced = `DebugRemoved`), marks render +
  delta chunk dirty.
* `WaterRegionReset` → **`Cell` field carries the 32 m chunk coordinate**; all live cells of that
  chunk are reset to baseline (external booking), non-live overrides dropped, `LastEmittedVolumes`
  of the chunk forgotten.
* `WaterTerrainChanged` → re-evaluates and touches live cells within `Value + 200 cm` of `Cell`
  (idempotent; primarily for client-side terrain coupling).
* Other event types are informational (applied count only).

`CaptureRegionSnapshot(ChunkCoord, OutEvents)` (server, late-join resync): emits
`WaterCellsDelta` for every live water cell / deviating cell of the 32 m chunk, for non-live
`DeltaVolumes` overrides of the chunk, and `WaterBarrierDelta (Value = 1)` for every barrier of the
chunk (sorted, deterministic).

### 8.3 Chunk deltas and dirty sets

* `CaptureChunkDelta(ChunkCoord)` (const; 3D 32 m chunk):
  1. every cell in `AppliedDeltas` of the chunk with its **current** volume (0 if solid/barrier),
     even when it is back at baseline (a “tombstone” record — see merge note below);
  2. live cells of the chunk with `|Vol − BaseVol| > 1 cm³` (skipped if already emitted) — these are
     added to `AppliedDeltas`;
  3. non-live `DeltaVolumes` overrides in the chunk (from deactivated columns or loaded saves) —
     also added to `AppliedDeltas`;
  4. all barriers of the chunk (complete barrier set, `Kind`).
  Cells and barriers are sorted by `(X,Y,Z)`. Records hold absolute volumes (float, cm³).
* **Manager merge note**: `AExoWorldManager::SaveWaterDirty_Internal` merges `CaptureChunkDelta`
  with the existing `w_*.exow` file by keeping existing cell records whose cell is not in the new
  capture and replacing same-cell records; barriers are taken from the capture. Because
  `AppliedDeltas` keeps every cell that was ever persisted, tombstone records (volume = baseline or
  0 for blocked cells) override stale file entries instead of letting a removed deviation
  resurrect after reload. File sizes grow only with cells that actually changed at least once.
* `ApplyChunkDelta(Delta)`: barriers are installed immediately (`SetBarrierCell`); cell records go
  to `AppliedDeltas` and `DeltaVolumes`/live cells via `ApplyDeltaCell`; render chunks marked dirty;
  delta chunks marked dirty unless the call is part of `RebuildDeltasFromPersistence` (which sets
  `bLoadingDeltas`). Non-live records are applied when the cell is activated
  (`InitCellFresh` reads `DeltaVolumes` first).
* `DrainDirtyChunkDeltas(OutCoords)` returns (appends, sorted, deduped) and clears the chunks whose
  delta state changed since the last call. Chunks are marked dirty when a cell’s delta entry is
  created/erased, when a stored delta moves by > 250 cm³ during motion (`DeltaSyncStepCm3`; exact
  sync happens at sleep and deactivation), on barrier changes, confirmed events / applied deltas,
  and row resets. The manager calls this every autosave / `SaveWaterDirty()`.
* `GetDirtyChunkCoords(OutCoords)` appends (sorted) all chunks holding any delta: chunks of
  `DeltaVolumes`, `Barriers`, `AppliedDeltas` plus the current dirty set.
* `RebuildDeltasFromPersistence()`: `ListSavedWaterChunks` + `LoadChunkWaterDelta` via
  `UExoChunkSubsystem::GetPersistence()` (persistence v5), applies each delta with
  `bLoadingDeltas = true` before columns activate; logs restored chunk/cell/barrier counts.
* `SaveDirtyDeltas()`: `AExoWorldManager::SaveWaterDirty()` (manager drains dirty chunk deltas, calls
  `CaptureChunkDelta`, merges and writes `w_x_y_z.exow` / deletes empty ones).

### 8.4 Render dirtiness

`Sim.DirtyRenderChunks` (3D chunk coords) is marked when: a cell’s net volume change over a step
exceeds `RenderDeltaThresholdCm3 = 0.5 cm³` (no marking for steady flow-through where net change ≈ 0,
so a settled river does not remesh every tick), a waterfall flag toggles, a barrier changes, a
terrain op touches a cell, a cell changes solidity, an external/confirmed change occurs, or a
column is deactivated while holding water. `DrainDirtyRenderRegions(Out)` appends sorted chunks and
clears the set (the renderer calls it every update). `ConsumeRenderRegionsDirty()` returns whether
any render chunk is dirty or the world-reset flag is pending and clears the reset flag (unused by
the current renderer).

---

## 9. Tick, budget and determinism

* `Tick(DeltaSeconds)`: region focus maintenance (~0.3 s + on-demand), at most one pending column
  activation, then
  `Accumulator = min(Accumulator + clamp(DeltaSeconds, 0, 0.25) · SpeedScale, FixedStep · MaxStepsPerTick)`
  and up to `MaxStepsPerTick` steps. After the first step of a tick, further steps only run while
  `elapsed ≥ TickBudgetMs` is false (the first step is always allowed so a slow machine still makes
  progress). `Accumulator` is clamped so the simulation slows down rather than spiral-bursting.
  `LastSimMs` covers the whole tick work (activation + steps); `AvgSimMs` is an EMA (0.9/0.1).
* The wall clock decides only **how many** fixed steps run per tick, never what a step does → the
  physics state is deterministic. `ForceSimulateSteps(N)` executes N steps regardless of budget.
* Harness check: two identical 5×5 basin runs produce bit-identical volumes, step counts and
  ledger.
* `Initialize` creates `FImpl`; `IsTickable()` ⇔ world initialised; `DoesSupportWorldType` = Game ||
  PIE; `InitializeWorld(seed, bAuthoritative)` resets everything (delta maps, events, stats,
  settings = defaults) and picks the spawn point as provisional focus; `ShutdownWorld` clears all
  state. `Deinitialize`/destructor call `ShutdownWorld` and delete `FImpl`.

---

## 10. Tuning knobs

`FExoWaterSimSettings` (public, see header) → mapped onto `ExoWaterCore::FTuning`:

| Setting | Default | Effect / notes |
|---|---|---|
| `ActiveRadiusChunks` | 2 | (2R+1)² columns: R=1 → 9 columns, R=2 → 25 columns, R=0 → 1 column. Cell count = land columns 11.3k + water columns up to ~55k (depth dependent): R=2 land-only 282k cells (~31 MB), around a 72 m deep lake 431k cells (~47 MB). Clamped 0..4. Changing it re-queues columns. |
| `FixedStepSeconds` | 0.10 | Fixed dt, clamped 1/240..1 s. β scales with dt (and is clamped). |
| `MaxStepsPerTick` | 2 | Clamped 1..16; also bounds the accumulator. |
| `TickBudgetMs` | 3.0 | Wall-clock ms per tick after the first step (0..100). |
| `VerticalAboveCm` / `VerticalBelowCm` | 200 / 800 | Layer range around the column-centre **terrain height**. For columns that contain baseline water the range is automatically extended to cover the water body: at least `max(Above, 150)` cm (capped 600) of air above the water surface and at least `max(Below, 400)` cm (capped 1200) below the bed, depth capped at 42 m, total ≤ 64 layers. Diving/focus Z never affects the range. Changing them rebuilds all columns (deltas kept). |
| `Relaxation` | 0.55 | Under-relaxation, clamped 0..1; β = Relaxation·Rate·dt clamped to 0.22/0.42/0.35 (H/V/boundary). |
| `HeadEpsilonCm` | 0.05 | Dead-band. Lower = more accurate statics, more awake steps; higher = earlier sleep, larger residual gradient. |
| `MinFillToKeep` | 0.0005 | Trim threshold = min(MinFillToKeep·1e6, 1) cm³; 0 disables trimming. |
| `VelocitySmoothing` | 0.35 | EMA weight of new outgoing-flux velocity per step. |
| `MaxFlowSpeedCmS` | 600 | Clamp for reported velocity. |
| `bGravityEnabled` | true | Disables vertical (in-grid) edges; enabling wakes all columns. Boundary exchange is horizontal only. |
| `SpeedScale` | 1.0 | Accumulator speed multiplier (0..8). |

Internal constants (`ExoWaterCore::FTuning`, edit in `ExoWaterSimCore.h`):
`RateHorizontal = 3.5`, `RateVertical = 7.0`, `RateBoundary = 3.6` s⁻¹;
`BetaMaxH/V/B = 0.22/0.42/0.35`; `MaxHorizontal/Vertical/BoundaryTransferFrac = 0.5/1.0/0.5`;
`WaterfallMinFluxCm3 = 20,000`, `WaterfallLateralHeadCm = 80`;
`SleepQuietSteps = 6`, `SleepChangeThresholdCm3 = 10`;
`DeltaEpsilonCm3 = 1`, `DeltaSyncStepCm3 = 250`, `RenderDeltaThresholdCm3 = 0.5`,
`EventCellThresholdCm3 = 20,000`.
Vertical-range constants (same header): `WaterDepthCapCm = 4200`, `WaterSurfaceMarginMin/MaxCm =
150/600`, `WaterBedMarginMin/MaxCm = 400/1200`, `MaxLayersPerColumn = 64`.

To speed up long-range filling, lower `Relaxation` only if raising the rate is desired — the rate
only matters while `Relaxation·Rate·dt` is below the β clamp. Alternatively scale `SpeedScale` in
debug or raise `MaxStepsPerTick`.

---

## 11. Complexity and performance

* **Memory**: `FCell` ≈ 110 B → land-only R=2 (25 × 11,264 cells) ≈ 31 MB; deep lake columns add up to
  ~44k extra cells each (~5 MB): measured 431,104 cells ≈ 47 MB for the A9 lake at R=2.
  `DeltaVolumes`/`AppliedDeltas` grow with cells that actually changed (≈ 40–60 B per entry).
* **Step**: O(F) where F = **fluent** cells (partial water + frontier), **not** O(depth × 1024).
  Each fluent cell: 6 dense-grid neighbour lookups, arithmetic; sleeping columns cost O(1) per
  fluent cell in the reset/velocity loops, and `IsIdle()` skips the step entirely when everything
  sleeps. A 40 m deep lake has 368k water cells but only 18k fluent cells (9 columns) → same cost
  as a 30 cm deep puddle of the same surface area. Prune pass adds ≤ 6 neighbour lookups per empty
  frontier cell per step.
* **Activation**: one column per Tick; each cell one `SampleLoadedSdfCm`; baseline queries come
  from the cached 1024-sample column scan (`HydroCache`), no extra hydrology per cell. Measured
  with the synthetic host (no hydrology): 9 land columns = 101,376 cells in **8–11 ms** (≈ 1 ms
  per land column); 9 deep (50-layer) lake columns = 460,800 cells in **45–63 ms** (≈ 5–7 ms per
  deep column; real SDF sampling in UE adds to that). Spread over ticks: 25 columns ≈ 0.4–1 s
  after a teleport.
* **Deactivation**: all column cells: delta sync only where needed (fast path skips untouched
  baseline cells), ledger update, fluent compaction; the four neighbours’ borders are re-checked.

Measured (harness, MSVC `/O2`, Windows, one core of the dev machine, some runs while other agents
were building → ±30 %; see `Tools/WaterHarness/harness_output.txt`):

| Case | Water cells | Fluent cells F | Result |
|---|---|---|---|
| 5×5 basin | 25 | 25 | ~2.5 µs/step; 56 steps to sleep |
| 9 columns, 9216 water cells at Z=0 (land range) | 9,216→27,648 after injection | 18,432 | **1.1–1.5 ms/step** awake |
| 9 columns, 40 m deep lake (Test 10) | **368,640** | **18,432** | **0.87–1.2 ms/step** raw (all awake→asleep); awake after corner perturbation avg 1.3–1.7 ms/step, peak 2.3–4.6 ms/step; without dormant cells F would be ~377k → ~20 ms/step |
| deep lake column at rest (Test 7) | 12,288 | 2,048 | 6 steps to sleep; raw flushing/sleep pass 1.1 ms total |
| all columns asleep, raw `Step()` | — | 18,432 | 0.6–0.8 ms/step (skipped in UE by `IsIdle()`) |

In-engine runs (real `UExoChunkSubsystem` + `ExoHydrology`, seed 12346):
* **Spawn region smoke** (earlier build, R=2): 25 columns / 281,600 cells / 159 baseline water
  cells; `ForceSimulateSteps(120)` after injection + 36-cell barrier: 12.74 ms ≈ **0.11 ms/step**
  with 656 water cells.
* **A9 deep basin** `(-49336, -5697)`, lake surface 1643 cm, bed 500 cm (Stage 3.1):
  25 columns, **431,104 cells**, **79,103 water cells**, **32,615 fluent** (lake surface cells of
  the 72 m lake + their air frontier; ~46k deep full cells dormant), 23 layers in the lake-centre
  column (`Z = −4..18`). `ForceSimulateSteps(120)`: **440 ms = 3.7 ms/step** in the Development
  Editor build while the lake is awake (budget loop runs 1 step per tick when a step exceeds 3 ms,
  still ≥ 60 steps/s ≥ the 10 steps/s real-time rate; once the surface settles the columns sleep
  and `Tick` skips stepping via `IsIdle()`). `ForceSimulateSteps(400)` after a 15 m³ deep drain:
  1.69 s ≈ 4.2 ms/step (sloshing until the surface settles; error −0.00002 cm³).

---

## 12. Test results (offline harness)

`Tools/WaterHarness/WaterHarness.cpp` compiles **only** `ExoWaterSimCore.h` (no Unreal) against
synthetic terrain/hydrology (`FTestWorld` lambdas) and uses the same `FSimulation` the subsystem
runs. Final run: **0 failures**. Key numbers:

| # | Scenario | Result |
|---|---|---|
| 1 | **Pit next to stream**: 12×13 channel at Z=0 + 3×3×3 pit at Z=−1..−3, active column R=0, stream boundary at X=−1 with 60 cm surface. Expected 120.6 m³. | Asleep after 1472 steps. Channel surfaces **59.42–59.95 cm**, all 27 pit cells **full (1e6)**; boundary inflow **120.116 m³**, outflow 0, **Error = 0.0 cm³**. Difference from ideal 120.6 m³ is the dead-band gradient (0.05 cm/cell over a 14-cell chain). |
| 1b | **Boundary outflow**: 1 m³ cell next to a 30 cm baseline reservoir. | Settles at **300,482 cm³**, boundary outflow **699,518 cm³**, Error 4e-10 cm³, 39 steps. |
| 2 | **Dam raises upstream**: 1-wide channel X=1..8, 2 m³ injected, barrier at X=5, then removed. | With dam (55 steps): X1..X4 = **500,660 / 500,210 / 499,790 / 499,340** (50 cm), X5 barrier, X6..X8 dry, conserved. After undam (156 steps): X1..X8 = **251,611 … 248,389** (25 cm); Error 0.0 cm³; barrier displacement/displacement events verified. |
| 3 | **Channel diversion from stream**: 20-cell 1-wide channel fed only through the boundary reservoir at 60 cm. | All 20 cells ≥ 98 % of 60 cm after **3100 steps (310 s sim)**; final **59.04–59.95 cm**; boundary inflow **11.899 m³** (vs 12.0 ideal); Error 0.0 cm³; sleeps. |
| 4 | **Cave shaft**: 1 m³ injected at the top of a 3-cell shaft into a 4-cell chamber at Z=−3. | Water falls 3 cells; 4 chamber cells = **249,270–250,731 cm³** (25 cm depth); shaft cells correctly dry (surface below the shaft floor); **waterfall flag raised at step 1** on (2,2,−1) (4 waterfall-cell-steps); Error 0.0 cm³. |
| 5 | **5×5 basin levelling, jitter, sleep, determinism**: 7.72 m³ injected asymmetrically. | 56 steps (5.6 s sim) to sleep; mean exact, surface spread **0.266 cm**, **max adjacent head diff 0.0495 cm** (< eps 0.05); max per-cell head change in last 8 awake steps **0.012 cm** (< 0.1 cm); velocities 0 after sleep; 100 further steps leave state bit-identical; second run bit-identical (volumes, step count, ledger). |
| 6 | **Gravity toggle + barrier displacement/removal + drain**: 1 m³ cell above a 3-cell shaft. | Gravity off: water stays. On: falls, bottom **999,795**, mid 205, top 0 (13 steps). Barrier on bottom displaces **999,795 cm³** booked exactly as `DebugRemoved`; 0.5 m³ injected on top is held above the barrier (mid 500,205, bottom 0); removing the barrier drops it (bottom **500,205**); `DrainWater` returns 500,205; **Error = 0.0 cm³** (1e-10 after drain). |
| 7 | **Deep lake, natural H=600 ≪ surface 1643, bed 500** (the A9 bug, Stage 3.1): `ComputeColumnRange` + dormant cells + dive queries + deep drain/refill. | Column `Z = −4..18` (**23 layers**, old terrain-only range was `[−2..8]`); `GetColumnWater` = **surface 1643.0 / bed 500.0 / depth 1143.0 cm**; "dive" at Z 1643/1500/1200/800/520 → inWater 1 with submersion 0/143/443/843/1123 (820/480 below/or at bed → dry). 12,288 water cells but only **2,048 fluent** (1,024 partial surface + 1,024 air frontier; deep full cells dormant). Still lake sleeps in **6 steps**, waterfalls **0**, Error 0.0. Draining one deep cell (1 m³) refills it to **1,000,000** in 134 steps; deep cells full, surface mean **429,100** (expected 429,023), waterfalls 0, Error −5.7e-6 cm³. |
| 8 | **Deep lake boundary**: 8a identical baseline outside; 8b outside surface +10 cm; 8c outside surface −83 cm (1560). | 8a: 0 boundary in/out, no change, sleeps in 6 steps, falls 0. 8b: fills to 530,000 (border cell 529,547), boundary in **99.6 m³** (ideal 102.4 minus dead-band gradient), out 0, falls 0. 8c: top layer empties (max 0), Z=15 layer mean **602,773** (ideal 600,000; spread 0.73 cm over 32 cells), boundary out **847.1 m³** (ideal 849.9), in 0, falls 0 (40 cm spill < 80 cm), Error 7e-5. |
| 9 | **`ComputeColumnRange` unit checks**: land, A9 basin, lake with high rim, extreme cliff H=9000, 30 m lake, 80 m lake. | land `[−200..800]` 11 layers; A9 `[−300..1843]` 22; rim 1700 → `[−300..1900]` 23; H=9000 → `[−300..6000]` **64 layers** (water interval kept, terrain top trimmed); 30 m lake `[−3000..2000]` 51; 80 m lake capped at 42 m: `[−3200..2000]` 53 layers. |
| 10 | **Deep-lake performance**: 9 columns (R=1), 40 m deep flat lake. | 9 columns, **460,800 cells**, **368,640 water cells**, only **18,432 fluent**; activation 45–63 ms synthetic (≈ 5–7 ms/column, 51k cells each); 400 raw steps **0.87–1.2 ms/step**; after 0.5 m³ perturbation 1.3–1.7 ms/step avg, peak 2.3–4.6 ms. |
| 11 | **Provisional activation + saved override**: lake column activates while chunk Z ≥ 0 is not loaded (provisional solid); a saved override (cell (10,10,10) = 400,000) is applied before activation; then `OnChunkReady(0,0,0)`. | Before load: 0 water, override **survives** (not erased). After `OnChunkReady`: **12,288 water cells** appear from baseline, surface **1643.0**, bed 500, depth 1143, override cell restored to **400,000** with `BaseVol` refreshed to 1,000,000, deep cell 1,000,000, surface cell 430,000, ledger = baseline − 600,000 **exactly** (Error 0.0), fluent 3,073 (deep cells dormant). Settles in 67 steps: surface mean **429,414.1** (expected 429,414.1), override cell refilled to 1,000,000, falls 0, Error 0.0. |

**Stage 3.1 in-engine evidence** (headless `-game -nullrhi`, seed 12346, R=2, lake centre
`(-49336, -5697)`, temporary hook removed afterwards; log excerpt):

```
[DEEPTEST] 0 stats: regions=25 activeCells=431104 waterCells=79089 waterfalls=9 fluent=32515
[DEEPTEST] 1 lake column (-16,-2): Z=[-4..18] layers=23 cells=23552 waterCells=11745 full=10721 waterfalls=0
           | centre column: surface=1643.2 bed=500.0 depth=1143.2
[DEEPTEST] 1b lake column fluent entries=2048
[DEEPTEST] 1c centre column: z-4..z4 solid | z5..z15 air 1000000/1000000 | z16 air 432396/432396 | z17,z18 air 0/0
[DEEPTEST] just under P=(-49336,-5697,1640): inWater=1 surface=1643.2 depth=1143.2 submersion=3.2
[DEEPTEST] 1.4 m down P=(-49336,-5697,1500): inWater=1 surface=1643.2 depth=1143.2 submersion=143.2
[DEEPTEST] 4.4 m down P=(-49336,-5697,1200): inWater=1 surface=1643.2 depth=1143.2 submersion=443.2
[DEEPTEST] 8.4 m down P=(-49336,-5697,803):  inWater=1 surface=1643.2 depth=1143.2 submersion=840.2
[DEEPTEST] 10.0 m dn  P=(-49336,-5697,640):  inWater=1 surface=1643.2 depth=1143.2 submersion=1003.2
[DEEPTEST] near bed   P=(-49336,-5697,480):  inWater=0 surface=1643.2 depth=1143.2
[DEEPTEST] 2 waterfall cells by chunk: [(-479,-111,15) vol=89848 col=(-15,-4) borderCol=1 baseType=3 surf=1643
           ... 9 cells total, all in column (-15,-4) at Z=12..16, volumes 3.6k..100k] {(-15,-4,0)=9}
[DEEPTEST] 3 after 120 steps: simMs=440.12 waterCells=79207 waterfalls=9 err=0.00003 bin=8.033 m3 bout=0.000 m3
[DEEPTEST] 4 drained deep sphere=15000000 cm3; after 400 steps: waterCells=79487 waterfalls=7 err=-0.00002
           post-drain P=(-49336,-5697,637): inWater=1 surface=1641.6 depth=1141.6 submersion=1004.6
```

Interpretation:
* lake-centre column range `[-4..18]` (23 layers) covers the surface 1643 cm and the bed 500 cm;
  the water column is **1143 cm** deep, and diving from just under the surface to 10 m reports the
  true submersion (3 → 1003 cm) with a constant column depth (previously the surface was cut to
  800 cm / depth 300 cm and submersion saturated around 166–200 cm);
* lake-centre chunks `(-16,-2)`, `(-17,-2)` have **0** waterfall flags; the only 9 flagged cells
  in the region are in column `(-15,-4)` at Z=12..16 with 3.6k–100k cm³ — a real > 80 cm cascade at
  the lake outlet/rim (border column), not a truncation artefact;
* after a deep 15 m³ drain (radius 150 cm at Z = 1150), the lake surface drops 1.6 cm
  (1643.2 → 1641.6, = 15 m³ over the ~9.4e6 cm² active lake surface), depth 1141.6, submersion at
  Z=637 is 1004.6, ledger error −0.00002 cm³, 2 waterfall flags cleared as the disturbance
  settled;
* cell states confirm `BaseVol == Volume` for every baseline cell; deep cells are dormant
  (`fluent entries = 2048` in the lake column vs 11,745 water cells);
* 25 columns = 431,104 cells materialised incrementally after teleporting into the lake.

In-engine end-to-end smoke run (temporary instrumentation, removed again; 30 s headless game
`-nullrhi`, real chunks/hydrology/persistence/manager/renderer/physics, seed 12345):
* world init → 25 columns / 281,600 cells activated incrementally; 159 baseline water cells; ledger
  error 0.
* `QueryWaterAt` dry at focus; after `InjectWater(3 m³, r=400)`: `inWater=1, surface=2102.1 cm,
  depth=202.1 cm, submersion=81.1 cm`; `AddBarrier` 36 cells; `DrainWater` removed 863,014 cm³;
  `ForceSimulateSteps(120)`: `steps=120, simMs=12.74, water=656, Error≈0, conserved=1`,
  `Inflow=7.62 m³ (boundary 4.62 + debug 3.0)`, `Outflow=1.44 m³ (debug)`.
* events drained: 72 `WaterBarrierDelta`, 1 `WaterDamCreated`, 1 `WaterDamDestroyed`, 403
  `WaterCellsDelta`; `CaptureChunkDelta` = 230 cells / 0 barriers; `CaptureRegionSnapshot` = 230
  events; `CaptureChunkDelta` + `GetDirtyChunkCoords`/`DrainDirtyChunkDeltas` = 6 chunks; 9 dirty
  render chunks; `GetCellView`, `CollectDebugCells`, `CollectCellsInBox`, `GetActiveChunkBounds`,
  `RaycastWater`, `GetColumnSurface`, `SetGravityEnabled`, `SetSpeedScale`, `TouchCell`,
  `SaveDirtyDeltas` all returned expected values.
* persistence round trip: run 1 saved 6 `w_*.exow` chunks (1521 cell records, 24+20 B each); run 2
  restored “6 saved delta chunk(s) (1521 cell record(s), 0 barrier(s))” via
  `RebuildDeltasFromPersistence`, re-ran the simulation and saved again (6 chunks, 1568 records,
  no errors/warnings from Exo modules). Autosaves keep file sizes stable (no record explosion).
* full editor build (`ExoWorldEditor Win64 Development`) succeeds with the final files.

---

## 13. Limitations and risks

1. **Dead-band residual gradient**: steady state holds up to `HeadEpsilonCm` per edge, so a chain
   of N cells can sit `N·0.05 cm` off the reservoir level (≈ 0.5 cm on a 10-cell channel, 1 cm on a
   20-cell channel). Not a leak (mass is exact) but visible only at the 1 % level; lower
   `HeadEpsilonCm` if needed.
2. **Free surface per cell — no pressure/upward flux**: a sealed vertical shaft fills bottom-up
   (bottom cell full, cells above dry) instead of sharing the level; water cannot be pushed upward
   into the cell above by a full lower cell. Horizontal connections behave like communicating
   vessels. Adequate for open terrain, pits, dams, channels and falling water, but a fully enclosed
   cave with a bottom inlet will not fill above the inlet level. Documented trade-off of the 1 m
   free-surface head model.
3. **Vertical range (Stage 3.1)**: land columns cover `[H − Below, H + Above]` (± defaults −8/+2 m
   around the column-centre terrain height); columns with baseline water additionally cover the
   whole baseline water body: surface + ≥ 1.5 m air above and bed + ≥ 4 m below, **water depth capped
   at 42 m**, total ≤ 64 layers. Consequences: (a) a lake deeper than the active water column
   reported by queries is capped at 42 m (still far above A3's 25–35 m target; A3's 80 m safety cap
   is not fully materialised); (b) deep cave floors below the bed margin (default 8 m under the bed
   or under the terrain height, whichever is lower) act as walls — raise `VerticalBelowCm` for
   deeper digging; (c) a column's Z range depends only on XY + seed + settings, never on the focus
   Z, so diving/swimming/focus jumps cannot truncate a lake; (d) for water columns the range is
   `H`-based only via the union with `[H − Below, H + Above]`: a very high natural terrain in the
   same 32 m column as a deep lake can push the range to the 64-layer cap, in which case the
   terrain-top part beyond the cap is dropped (the water interval is always kept).
4. **Baseline hydrology is not a hydraulic equilibrium**: drainage of sloped streams/waterfalls
   means that in the active region around a real spawn the solver redistributes baseline water into
   cascading pools within ~20–40 s (observed: ~1500 changed cells across 6 chunks around spawn on
   seed 12345, ~30 KB of deltas; still evolving slowly at 45 s). This is by design (deltas vs
   baseline) but the integrator should expect baseline rivers near the player to “pond up” and
   produce cell-delta events when first visited; `EventCellThresholdCm3` can be raised if the
   journal volume is too high, and `HeadEpsilonCm`/rates control how fast this relaxation happens.
5. **Event threshold**: client cell volumes are quantised to `EventCellThresholdCm3` (0.02 m³ ≈ 2 cm
   of a 1 m² cell) per delta; slow filling smaller than that is not mirrored to clients until it
   accumulates. Lower the threshold for tighter client sync at the cost of more events.
6. **Baseline fill below the bed**: `ExoHydrology::GetBaselineFill` returns “fraction of cell below
   surface” also for air cells deep below a water body (caves under a lake/river). Such cells are
   initialised with baseline water if they are air. If that is not desired, hydrology should return
   0 below the bed (or the integrator can confirm it is intended).
7. **Memory/activation**: R=2 means 25 columns; land-only regions are 282k cells (≈ 31 MB) and a
   region containing a 72 m radius deep lake is **431k cells (≈ 47 MB)** (79k water cells, 33k
   fluent). Activation is spread over ticks (one column per Tick): land columns take ~1 ms, deep
   lake columns ~5–7 ms each plus real SDF/hydrology lookups, so a teleport into a deep lake
   materialises over ~0.5–1 s. R=1 (9 columns) is cheaper and is what the “3×3 region” estimates
   assumed.
8. **Provisional activation / unloaded chunks**: cells activated while their chunk is not loaded
   are provisional solid and re-evaluated on `OnChunkReady` (which restores baseline water and any
   saved override). Fixed in Stage 3.1: previously a provisional→air transition kept `BaseVol = 0`,
   dropped the baseline volume and erased the saved override, which made columns activated before
   their chunks arrived stay dry and lost saved deltas. If a chunk never becomes ready inside the
   active region its cells stay solid. `OnChunkUnloading` keeps cached live state and does not
   re-query SDF until the chunk reloads.
8b. **Deep-lake step cost**: a 72 m radius lake fills most of an R=2 region → ~32.6k fluent cells
   (partial surface + air frontier) even with dormant deep cells; one step costs ~4 ms in the
   Development Editor build (budget loop then runs 1 step per tick, still ≥ 60 steps/s vs the
   10 steps/s real-time need) and ~1.5–2 ms in optimised builds. Idle lakes sleep and cost 0.
   The journal can also see a burst of `WaterCellsDelta` events when a large baseline lake
   relaxes (A7's manager trims at 50k events; threshold `EventCellThresholdCm3` is tunable).
8c. **Deep-lake outlets**: water spilling across an active-region border into a lower baseline
   surface (or through a rim gap) is a real lateral drop and raises `CF_Waterfall` (9 cells at the
   A9 lake outlet, 3–4 m cascade); lake-centre chunks have none. Dormant full border cells are
   made fluent at activation when the outside baseline surface at the same Z differs in head, so
   such spills are simulated; uniform-level borders stay dormant and exchange nothing.
9. **Edit radius test** uses cell centres; with very small radii only the containing cell is
   affected. `AddBarrier` also records barrier cells on solid cells (blocks flow if later dug).
10. **Persistence merge “tombstones”**: because the manager’s merge keeps existing cell records not
    present in the capture, `CaptureChunkDelta` emits baseline/0 records for every cell that was
    ever persisted in `AppliedDeltas`. Files keep these harmless records (not growing per save).
    On restore they synthesise baseline-valued `WaterCellsDelta` events (client applies a no-op).
11. **`WaterRegionReset` field convention**: `Cell` carries the 32 m chunk coordinate (documented
    in §8.2); the type header only says “resync of an area”.
12. **Determinism vs iteration order**: physics order is deterministic (sorted fluent vector, fixed
    column activation order, `unordered_map` only used for lookup/sync). Delta/event enumeration is
    sorted before emission. Floating-point results are identical run-to-run on the same binary
    (verified); different compilers/architectures may differ at the last bits.
13. **Renderer coupling**: the subsystem emits 3D chunk coords in `DrainDirtyRenderRegions`; the
    renderer maps them to XY columns (matches `ExoWaterRenderer.cpp`). `CollectCellsInBox` resets the
    output array.

---

## 14. Header changes (private/additive only)

`ExoWaterSimulation.h` public method signatures are unchanged. Changes:
* `UExoWaterSubsystem();` and `virtual ~UExoWaterSubsystem();` declared and defined out-of-line in
  the `.cpp` (UHT’s generated vtable-helper constructor would otherwise instantiate the destructor of
  an incomplete `FImpl`).
* Private member changed from `TUniquePtr<FImpl> Impl;` to `FImpl* Impl = nullptr;` (owned, deleted
  in the destructor/`Deinitialize`) for the same incomplete-type reason.
* No new public API was added.
