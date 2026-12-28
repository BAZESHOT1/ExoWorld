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
* **Chunk column**: 32 × 32 cells in XY (32 m) with a vertical layer range
  `[floor((H_centre − VerticalBelowCm)/100), floor((H_centre + VerticalAboveCm)/100)]`, where
  `H_centre` is `UExoChunkSubsystem::GetTerrainHeightCm` at the column centre. Defaults
  (Above 200, Below 800) → 11 layers → 11,264 cells per column (max 64 layers clamped).
  * `ActiveRadiusChunks = 1` → 3×3 columns → 101,376 cells.
  * `ActiveRadiusChunks = 2` (default) → 5×5 columns → 281,600 cells.
  * 3D render/persistence chunk coords: `CellToChunkCoord(cell)` (32 cells per axis) — used for
    dirty sets, deltas and events.
* **Cells** are pooled per active column (`FCell`, ~110 B each) and indexed through the column’s
  dense grid `Grid[(ly*32+lx)*Layers + (z − ZMin)]` (cell index ≥ 0, −1 empty/unloaded). Solid cells
  are stored as cells with `CF_Solid` (no volume) so neighbour lookups need no extra solid set.
  * `Volume` (double, 0..1e6), `BaseVol` (baseline hydrology volume, float), `Vel[3]` (smoothed
    cm/s), `OutFlux[3]` / `AbsFlux` / `StepStartVol` (per-step scratch), `BoundBase[6]` (cached
    baseline volume of the neighbour in each direction), flags (`Solid`, `Barrier`, `Provisional`,
    `Waterfall`, `Fluent`, `DeltaStored`, `Changed`), `BodyType`, `RegionId`.
* **Fluent working set**: only cells that can take part in flow are simulated — water cells
  (`Volume > 0`) and frontier cells (air neighbours of water cells, plus border air cells facing a
  baseline reservoir). `Fluent` is a **key-sorted vector** (`FluentSet` for dedupe, `PendingFluent`
  merged sorted once per step) → deterministic sweep order and no hashing in the edge loop.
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
   cell examine directions `+X, −X, +Y, −Y, +Z, −Z`:
   * neighbour inside active grid and direction positive (`+X,+Y,+Z`) → `ProcessEdge`;
   * neighbour inside grid and direction negative → skipped (that pair is processed from the
     neighbour’s positive-direction sweep);
   * neighbour outside the grid / unloaded → `ProcessBoundary` (reservoir or wall).
   A pair is therefore visited exactly once, in deterministic order. Sleeping columns are skipped
   entirely unless they touch an awake column (`bHasAwakeNeighbour`, cost O(1) per cell).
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

A neighbour outside the active grid (outside the active columns, outside the column Z range, or in
an unloaded chunk slot) is:

* a **wall** if its baseline hydrology fill is 0 (land outside the active region);
* a **fixed-head reservoir** otherwise: virtual cell at the neighbour position with volume
  `GetBaselineFill(Seed, Neighbour) · 1e6`, head `H_res = 100·Z_n + fill·100`. Because the
  hydrology fill is “fraction of the cell below the water surface”, the aggregate of per-cell
  reservoirs reproduces the true baseline surface: a full deep cell has head at its top, the
  topmost partial cell has head equal to the actual surface.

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
    < 5 % filled → donor and receiver flagged; boundary inflow with the same head drop into an
    empty cell flags that cell.
  * Flags are cleared at sleep or when the condition stops.

### 3.4 Trim, tiny volumes

`effectiveTrim = min(MinFillToKeep · CellVolume, 1 cm³)` (default settings: `0.0005 → 500` is clamped
to 1 cm³; `MinFillToKeep = 0` disables trimming). A cell below the threshold is set to 0 and the
remainder is booked as `Outflow` (not debug/boundary), keeping the ledger exact. This implements the
“snap only below 1 cm³” rule while honouring the settings field.

---

## 4. Activation, region focus and terrain coupling

* `SetFocus(FocusCm)` stores the focus; if the **focus 32 m chunk column** changes the desired
  `(2R+1)²` columns are recomputed immediately: columns outside the radius are deactivated
  immediately (deltas preserved), new columns are queued in `PendingColumns` and materialised
  **incrementally, one column per Tick** (and fully by `ForceSimulateSteps` / edits). `Tick` also
  re-checks the focus every 0.3 s as a safety net and retries activation while the chunk subsystem
  is not initialised yet. Without an explicit `SetFocus` the subsystem follows the spawn point
  until the first `SetFocus` (the manager calls `SetFocus` every tick).
* **Fresh activation** of a cell (`InitCellFresh`):
  1. terrain via `UExoChunkSubsystem::SampleLoadedSdfCm(cell centre)`: loaded & SDF < 0 → solid;
     loaded & SDF ≥ 0 → air; not loaded → **provisional solid** (`CF_Provisional`), re-evaluated on
     `OnChunkReady`;
  2. barrier flag if the cell is in `Barriers`;
  3. air cells: volume = `DeltaVolumes[cell]` if an override exists, else
     `ExoHydrology::GetBaselineFill(Seed, cell) · 1e6` (body type / region id from the sample);
  4. ledger `Initial += v; Current += v`; `DeltaVolumes`/flags synchronised.
  After the column’s 11k cells are materialised, water cells + their air neighbours are marked
  fluent, and border air cells facing a baseline reservoir are marked fluent (frontier against the
  outside).
* **Deactivation** of a column: deltas synced exactly, water volume removed from `Current`/`Initial`
  (the water becomes a delta / boundary reservoir again, not an outflow), cells freed, fluent list
  compacted, and the border cells of the four neighbouring active columns are re-checked for new
  reservoir-facing frontier cells (and woken if needed).
* **`OnChunkReady(ChunkCoord)`**: every materialised cell in that 32 m chunk layer is re-evaluated
  (`ReevaluateCell`): provisional/real solid → air initialises from any saved override (or dry) and
  marks itself + neighbours fluent; air → solid displaces its water (`Outflow`), clears flags,
  syncs deltas; air → air refreshes the body classification without waking the column.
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
| `ActiveRadiusChunks` | 2 | (2R+1)² columns: R=1 → 9 columns/101k cells, R=2 → 25 columns/282k cells, R=0 → 1 column. Clamped 0..4. Changing it re-queues columns. |
| `FixedStepSeconds` | 0.10 | Fixed dt, clamped 1/240..1 s. β scales with dt (and is clamped). |
| `MaxStepsPerTick` | 2 | Clamped 1..16; also bounds the accumulator. |
| `TickBudgetMs` | 3.0 | Wall-clock ms per tick after the first step (0..100). |
| `VerticalAboveCm` / `VerticalBelowCm` | 200 / 800 | Column layer range around the column-centre terrain height. Changing them rebuilds all columns (deltas kept). |
| `Relaxation` | 0.55 | Under-relaxation, clamped 0..1; β = Relaxation·Rate·dt clamped to 0.22/0.42/0.35 (H/V/boundary). |
| `HeadEpsilonCm` | 0.05 | Dead-band. Lower = more accurate statics, more awake steps; higher = earlier sleep, larger residual gradient. |
| `MinFillToKeep` | 0.0005 | Trim threshold = min(MinFillToKeep·1e6, 1) cm³; 0 disables trimming. |
| `VelocitySmoothing` | 0.35 | EMA weight of new outgoing-flux velocity per step. |
| `MaxFlowSpeedCmS` | 600 | Clamp for reported velocity. |
| `bGravityEnabled` | true | Disables vertical edges + vertical boundary transfer; enabling wakes all columns. |
| `SpeedScale` | 1.0 | Accumulator speed multiplier (0..8). |

Internal constants (`ExoWaterCore::FTuning`, edit in `ExoWaterSimCore.h`):
`RateHorizontal = 3.5`, `RateVertical = 7.0`, `RateBoundary = 3.6` s⁻¹;
`BetaMaxH/V/B = 0.22/0.42/0.35`; `MaxHorizontal/Vertical/BoundaryTransferFrac = 0.5/1.0/0.5`;
`WaterfallMinFluxCm3 = 20,000`, `WaterfallLateralHeadCm = 80`;
`SleepQuietSteps = 6`, `SleepChangeThresholdCm3 = 10`;
`DeltaEpsilonCm3 = 1`, `DeltaSyncStepCm3 = 250`, `RenderDeltaThresholdCm3 = 0.5`,
`EventCellThresholdCm3 = 20,000`.

To speed up long-range filling, lower `Relaxation` only if raising the rate is desired — the rate
only matters while `Relaxation·Rate·dt` is below the β clamp. Alternatively scale `SpeedScale` in
debug or raise `MaxStepsPerTick`.

---

## 11. Complexity and performance

* **Memory**: `FCell` ≈ 110 B → R=1: 101k cells ≈ 11 MB (+grids ~0.4 MB); R=2: 282k cells ≈ 31 MB.
  `DeltaVolumes`/`AppliedDeltas` grow with cells that actually changed (≈ 40–60 B per entry).
* **Step**: O(F) where F = fluent cells (water + frontier). Each fluent cell: 3 dense-grid neighbour
  lookups, ≤ 6 boundary checks (cached), arithmetic. Sleeping columns cost O(1) per fluent cell in
  the reset/velocity loops, and `IsIdle()` skips the step entirely when everything sleeps.
  Prune pass adds ≤ 6 neighbour lookups per empty frontier cell per step.
* **Activation**: one column per Tick = 11,264 cells, each one `SampleLoadedSdfCm` (+ one
  `GetBaselineFill` for air cells when a chunk is loaded). Measured with the synthetic host (no
  hydrology): 9 columns = 101,376 cells in **8.4–9.8 ms** (≈ 1 ms/column). Real hydrology calls add
  tile-cache lookups per air cell.
* **Deactivation**: 11k cells: delta sync only where needed, ledger update, fluent compaction; the
  four neighbours’ borders are re-checked.

Measured (harness, MSVC `/O2`, Windows, one core of the dev machine; see
`Tools/WaterHarness/harness_output.txt`):

| Case | Fluent cells F | Result |
|---|---|---|
| 5×5 basin (25 water cells) | 25 | 2.5 µs/step; 56 steps to sleep |
| 9 columns, 9216 water cells at Z=0 (18,432 fluent incl. frontier), awake | 18,432 | **1.06–1.16 ms/step** (avg over 400 steps, 226 awake) |
| same, all columns asleep, raw `Step()` | 18,432 | 0.54–0.81 ms/step (skipped in UE by `IsIdle()`; only reachable in mixed awake/asleep situations) |
| single awake column after corner perturbation | — | 0.58–0.63 ms/step avg, peak 0.68 ms/step |

In-engine smoke run (real `UExoChunkSubsystem` + `ExoHydrology`, seed 12345, spawn focus, R=2):
25 active columns, 281,600 materialised cells, 159 baseline water cells; `ForceSimulateSteps(120)`
after an injection + 36-cell barrier: **12.74 ms for 120 steps ≈ 0.11 ms/step** with 656 water cells;
budget 3 ms → `MaxStepsPerTick = 2` is comfortably met even for much larger floods. Activation of
25 columns is spread over 25 ticks (≈ 1 s at 30–60 fps including hydrology queries). Typical
rivers/lakes only touch a few hundred to a few thousand fluent cells, so the 2–3 ms per-step target
is met with a wide margin; the 9k-cell full-basin stress case stays around 1 ms in the harness.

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
3. **Vertical range is per 32 m column around the column-centre terrain height** (default −8 m/+2 m).
   Deep cave floors or cliffs inside a column more than 8 m below the centre height act as walls
   (no cells are materialised there); water hitting the bottom layer is held by the bottom boundary
   (unless a baseline reservoir is below). Raise `VerticalBelowCm` (rebuilds columns, more cells).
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
7. **Memory/activation**: R=2 means 25 columns / 282k cells (≈ 31 MB) and ~25 ticks to materialise
   after a world start or large focus jump; R=1 (9 columns) is cheaper and is what the “3×3 region”
   estimates assumed. Activation is spread over ticks to avoid hitches, but each column activation
   costs ~1 ms plus hydrology/terrain lookups on the tick it runs.
8. **Unloaded chunks**: cells activated while their chunk is not loaded are provisional solid and
   re-evaluated on `OnChunkReady`. If a chunk never becomes ready inside the active region, its
   baseline water is absent (cells stay solid). `OnChunkUnloading` keeps cached live state and does
   not re-query SDF until the chunk reloads.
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
