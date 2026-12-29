# STAGE_5_2_RIVERS.md — Stage 5.2 rivers rework (sources, network, bank freeboard, live simulation)

Owner: RIVERS agent. Files: `Source/ExoWorld/Water/ExoHydrology.h/.cpp`,
`Water/ExoHydrologyInternal.h`, `Water/ExoWaterSimCore.h`, `Water/ExoWaterSimulation.h/.cpp`,
`Water/ExoWaterTypes.h` (additive), NEW `Water/ExoRiverSources.h/.cpp`, hydrology/water checks +
new “Stage 5.2: rivers” block in `Tests/ExoSelfTestCommandlet.cpp`. No edits in
Construction / Character / UI / WorldGen (hydrology geometry and carving are unchanged).

---

## 1. Root cause of “rivers dry up and stop flowing”

1. **No source feed.** The live simulation only knew baseline water in active columns and fixed-head
   boundary reservoirs at the active-region border. Inside the active region a sloping river lost
   water downstream (and over 1 m head steps cascaded into the lower cell layer); the only replenishment
   was a head-equalising boundary reservoir on the border cells, which carries no discharge. Reaches
   whose headwater (or a step in the reach) lay inside the active region had nothing feeding them, so
   the upstream cells drained into the lower layers/downstream boundary and stopped flowing.
2. **No lateral bank confinement.** Every non-full air neighbour of a water cell is part of the
   simulation frontier. A river/stream cell at layer `Z` with surface `Z*100 + fill*100` next to a
   dry bank cell at the same layer (head `Z*100`) had a positive head difference and leaked water
   sideways into any low cell/meadow until levels equalised. That both lowered the river and flooded
   meadows/glades.
3. **No explicit sources / power.** Rivers were purely an accumulation threshold; there was no
   per-river source at the head, no power/discharge, and no way to add/remove/suppress a source.

The core tests in `ExoRiver::SelfTests` reproduce the drain (a synthetic step-channel reach with a
closed upstream loses 77 % of its upstream volume in 600 steps) and show the fix.

---

## 2. River network (`ExoHydrology`)

Geometry, width/depth formulas, surface construction, carving, waterfalls and lake basins are
**unchanged** (existing hydrology counts/timings are identical). Stage 5.2 adds metadata on top of
the existing deterministic D8 flow graph:

* **Flow graph** (unchanged): priority-flood + ε on 8 m cells, D8 steepest descent on `FE`,
  accumulation `Acc` (inclusive upstream cells, 1 cell = 64 m²), lakes from trusted filled basins
  (flat level, trust rule), backwater/backwater absorption, smoothed Hermite centreline.
* **Headwater source**: a flowing cell with **no upstream flowing contributor** and **no upstream
  lake**. It is flagged `bIsSourceHead`, gets
  `SourceId = 31-bit hash(seed, head GX, GY)` (never 0), `SourceGX/GY`, `SourceHeadZcm = surface`,
  and its own power
  `PowerM3s = clamp(RainM3sPerCell · Acc[head], 0.05, 25)` with
  `RainM3sPerCell = 0.002 m³/s` per 8 m cell (≈ 0.22–0.51 m³/s for observed headwaters).
* **Dominant source**: every downstream flow cell inherits the source of its upstream contributor
  with the largest accumulation (ties: lower index). Tributaries therefore merge: at a confluence
  the mainstem continues with its source, while the tributary keeps its own source up to the
  confluence; `DischargeM3s = clamp(RainM3sPerCell · Acc[c], 0, 1e5)` grows with every merged
  tributary.
* **Lake outflows** (flow cell directly downstream of a lake): `SourceId = 0` — the outflow is fed
  by the lake (no injected headwater source); it still carries a power value
  `clamp(Rain·Acc)` for mist/segment reporting and its head position is the outlet cell.
* **River body / `RegionId`**: all flow cells draining into the same lake share one river-body id
  `Hash16(seed, lakeRegionId | "river", salt)` — stable across tiles because lake ids are trusted;
  lake cells keep their own lake id (river ids are distinct from lake ids now). Rivers that leave
  the compute grid without reaching a lake (rare fallback) anchor on the exit cell
  (`Hash16(seed, outletCell | "outlet")`).
* **Capacity metadata**: downstream-first pass stores `HeadDropCm` (accumulated surface drop to the
  terminus), `TerminusSteps` (flow links to the terminus) and `SlopeCapacityCm` = 0.85 ·
  min over downstream cells j of `(drop_j + 8 cm) / steps_j` (per-cell steady gradient keeping a
  linear backwater-free profile within +8 cm of the baseline everywhere downstream; outlet/terminal
  cells use the 8 cm allowance per step). Used by `ExoRiverInfo` and as a reporting metric; the
  live source inlet is pressure-limited and does not depend on it.
* **Lakes collect rivers** because every flow path either reaches a lake cell (terminus) or the
  grid boundary/outlet. Measured in the 5×5 tiles around the spawn (seed 20261227): **1 056 flowing
  cells (4.1 % of 25 600 core cells): 98.7 % carry a headwater source, 14 lake-fed outflow cells,
  0 outlet/terminal cells, 99.2 % of cells flow into another flow cell (merge/continue) + 0.8 % into
  lake cells**; 56 local source heads merge into 30 river bodies with 36 confluences.

### Public additions (`ExoHydrology.h`)

| API | Meaning |
|---|---|
| `CollectRiversInBox(Seed, Box, Out)` | Mist/FX support: `FExoRiverMistSegment {StartCm, EndCm, WidthCm, SurfaceZcm, RegionId, Power}` for every flowing cell whose centreline segment intersects the box. Hermite smoothed start → receiver centre (lake centre at lake inflows, short tangent stub at terminal pools, stub fallback for degenerate collapsed smoothing). `Power` = the cell’s dominant source power at its source (m³/s). Sorted deterministically; uses the cached tiles only (≈ 0.6 ms cached for a 2 km box, 2 660 segments). |
| `CollectRiverSourcesInBox(Seed, Box, Out)` | `FExoRiverSourceInfo {SourceId, RegionId, XCm, YCm, SurfaceZcm, PowerM3s, StepsToTerminus, DropToTerminusCm, SlopeCapacityCm}` for headwater cells whose head centre lies in the box; deduped, sorted, deterministic. |
| `GetRiverCellInfo(Seed, GX, GY, Out)` | `FExoRiverCellInfo` for a global 8 m cell: type, receiver type/cell, surface/depth/width/speed, body `RegionId`, dominant `SourceId`, `bSourceHead`, `SourceGX/GY`, source surface, `SourcePowerM3s`, `DischargeM3s`, `StepsToTerminus`, `DropToTerminusCm`, `SlopeCapacityCm`. |
| `ExoHydrologyInternal.h: GetCarvedGroundHeightCm(Seed, X, Y)` | Carved ground elevation at XY (carve target when active, else natural height) — used for the bank crest and source head caps. |

`FExoHydroSample` gains `SourceId` (dominant river source of the column, 0 for lakes / non-water).
`DescribeAlgorithm()` now also describes the Stage 5.2 source network. All existing functions keep
their previous semantics; `RegionId` of flow cells is now a river-body id (no longer the lake id of
the receiving lake).

### Determinism / thread safety / caches

The new fields are computed inside `BuildTileInternal` from the same pure grid; no globals, no RNG.
Tiles are cached exactly as before (96-tile LRU, immutable `TSharedPtr`); `CollectRiversInBox` and
`CollectRiverSourcesInBox` only read cached tiles (and build missing ones through the same
thread-safe `GetTile`). **Residual caveat:** river bodies that end at an outlet/edge (not a lake)
anchor on the compute-grid exit cell; their body id can therefore differ between two tiles of the
same outlet river (lake-anchored bodies are stable). Source ids are always the hash of the actual
headwater cell and are stable. Source suppression is keyed by the headwater `SourceId` carried by
every dominated cell, so it is not affected by the outlet-body caveat.

---

## 3. River sources (`ExoRiverSources.h/.cpp`)

### Baseline sources
Every hydrology headwater cell is a baseline source: location = head cell centre at its baseline
water surface, `PowerM3s = 0.05…25 m³/s` from catchment runoff, `SourceId` stable, `RegionId` = its
river body. `ExoRiver::BuildSimFeed` queries `CollectRiverSourcesInBox` in a 480 m × 480 m window
around the focus (covers the 5×5 active chunk columns plus 128 m upstream margin).

### Custom sources (creative / console)
| Command | Behaviour |
|---|---|
| `ExoRiverSourceAdd [powerM3s]` | Adds a custom source at the camera aim (default power **2.0 m³/s**, clamped 0.01–100). If a baseline water column exists within 10 m of the aim the source snaps to its surface, otherwise it is a ground spring at aim XY, ground + 5 cm. Authoritative side only. |
| `ExoRiverSourceRemove [radiusCm]` | Removes/suppresses the **nearest** source (custom → deleted; baseline → added to the suppressed set) within radius (default **500 cm**) of the aim. If no source is within the radius but the aim is within 4 m of a river/stream, the source that feeds that river (the cell’s dominant `SourceId`) is suppressed instead (handy when standing mid-river). |
| `ExoRiverSourceList` | Logs slot, seed, focus, active feed count, all custom sources, all baseline sources in the 480 m window (id, head, power, suppressed flag). |
| `ExoRiverSourceRestore [all\|sourceId]` | Restores suppressed baseline source(s). No argument = nearest suppressed source in the 480 m window around the aim (fallback: the suppressed source feeding the river at the aim); `all` = every suppressed id. Restoring brings the baseline and inlet back, so the river refills and flows again. |
| `ExoRiverInfo` | Logs the nearest river/stream within 200 m of the player: body/region, position, depth, width, baseline flow speed, accumulated discharge, source id, head location + distance upstream, source power, active/suppressed/lake-fed, safe gradient, and the live sim state (wet/dry surface, flow speed). |

Commands are registered with `FAutoConsoleCommandWithWorldAndArgs` in `ExoRiverSources.cpp`, so no
Character/PlayerController edits were needed.

### Suppression semantics
Suppressing a baseline source id does two things:
1. Its source entry is excluded from the sim feed (`SetRiverSimState`).
2. The host marks every flow cell whose dominant `SourceId` equals a suppressed id as **no baseline
   water** (`UExoWaterSimulation.cpp: IsFlowSourceSuppressed` in `QueryTerrain` /
   `QueryBaselineVolCm3`; `IsCellBaselineSuppressed` / `IsSuppressedFlowCell` tell the core which
   columns are suppressed and which outside channels are dry drains), clears the cached boundary
   reservoirs and refreshes every live cell (`FSimulation::RefreshBaselines`):
   * live water in every column dominated by a suppressed source (including thin over-baseline
     surface films left by the inlet bulge) is drained to volume 0 — booked via
     `SetCellVolumeExternal` as outflow/removed, ledger exact — so the river visibly dries out at
     once instead of lingering as a stagnant puddle in the diffusive lattice;
   * a suppressed river channel that reaches the active-region border may also drain out through
     the host’s `IsSuppressedFlowCell` check (a dry baseline channel outside the active grid acts as
     a zero-head drain instead of a wall);
   * when the source is restored (`ExoRiverSourceRestore`), the baseline returns; empty channel
     cells get their baseline fill back through `SetCellVolumeExternal` (booked as inflow) and the
     inlet/boundary reservoir feeds the reach again, so it is full and flowing immediately.
   Tributary branches with their own (non-suppressed) source keep flowing; cells dominated by the
   suppressed source stay passable channels and still carry tributary water.

### Persistence
`Saved/WorldSaves/<slot>/rivers.exost` (UTF-8 JSON, atomic `.tmp` + move):
```json
{"version":1,"seed":20261227,"suppressed":[1638264272],"custom":[{"id":1,"x":-44000.0,"y":12800.0,"z":2360.0,"power":2.0}]}
```
Loaded in `UExoWaterSubsystem::InitializeWorld` (after the chunk subsystem opened the slot);
saved after every mutation. Foreign seed, wrong version, corrupt text are rejected (empty state);
unknown/duplicate custom ids are normalised; non-finite entries skipped. Reset save wipes the slot
folder before the water world initialises, so `rivers.exost` is removed with the other slot files
(`DeleteSaveForSlot` is also exposed for tools/tests).

### Source model & feed (pure, testable)
`FRiverSourceModel` (custom list, suppressed id set, add/remove/suppress/restore) and
`BuildSimFeed(Seed, Focus, Model, OutSources, OutSuppressedIds, OutBaselineWindow)` have no world
dependency. Each feed entry (`FExoRiverInflowSource`) carries:
`SourceId`, cell XY + injection layer (`floor((carvedGround + 50.01)/100)`), `PowerM3s`,
`BaseSurfaceZcm` (baseline head surface; for a custom source `max(z, ground)`), `MaxHeadCm`
(= `max(ground, base) + 25 + 30 + 10`), `bBaseline`.

---

## 4. Live simulation changes (`ExoWaterSimCore.h`, `ExoWaterSimulation.*`)

### 4.1 Source inflow (`FSimulation::InjectSources`, before the edge sweep)
* **Normal operation — pressure-capped inlet.** The source is a constant-head inlet at
  `NormalCapHead = BaseSurfaceZcm + SourceNormalHeadCm` (`SourceNormalHeadCm = 10 cm`). Each step it
  injects at most
  `min(Power·1e6·dt, BetaH·A·SourceNormalHeadCm, (NormalCapHead − columnHead)·A)` (`BetaH = 0.1925`,
  `A = 10 000 cm²`, `dt = 0.1 s` → per-step cap ≈ 19 250 cm³ ≈ **0.19 m³/s**). The source pool can
  never rise more than 10 cm above its baseline surface, so the inflow self-regulates to the local
  channel conveyance, stays inside the carved banks and keeps the reach full and flowing (no
  draining, no meadow flooding). Water is injected at the topmost water layer of the source column
  (or the source layer for a dry column) and may fill upward up to the cap.
* **Dam / backwater — stagnation boost.** If the source column sits at its normal cap and injects
  nothing for `SourceBoostStagnantSteps = 8` consecutive steps (only possible when the downstream
  reach is blocked, because any positive outflow lets the column drop and the inlet top it up
  again), the source switches to **boost**: full pressure `min(Power·1e6·dt, BetaH·A·10 cm)` up to
  the hard `MaxHeadCm` (bank crest + freeboard + overflow + 10 cm margin). The backed-up reach then
  rises above the bank crest and floods naturally. It returns to normal once the column falls to
  `BaseSurface + 4 cm`.
* **Sources outside the active region** are skipped by `InjectSources`; their reaches are fed by the
  existing fixed-head upstream boundary reservoirs (baseline surface of the outside cell), which
  keep the entry cell at its baseline level and therefore keep the reach flowing. `IsIdle()` treats
  an active source whose column is below `MaxHeadCm` as non-idle.
* **Ledger**: source inflow is booked to `InflowCm3` + new `SourceInflowCm3` + `CurrentVolumeCm3`
  (conservation identity unchanged: `Error = Initial + Inflow − Outflow − Current`).

### 4.2 Bank freeboard confinement (`ProcessEdge`, `ProcessBoundary`)
* Each non-solid cell gets `CF_Channel` when its baseline hydrology body is Stream / River /
  Waterfall. `CF_Channel` stays with the cell after flooding (flooded meadow cells are not
  channels and spread freely).
* A horizontal edge from a **channel donor** to a **non-channel, non-lake receiver** is blocked
  unless
  `head(donor) > bankCrest(receiver) + BankOverflowHeadCm`
  with `bankCrest = QueryGroundHeightCm(X, Y) + BankFreeboardCm`,
  `BankFreeboardCm = 25 cm`, `BankOverflowHeadCm = 30 cm`.
  `QueryGroundHeightCm` returns the carved ground elevation of the receiver column
  (`GetCarvedGroundHeightCm`), cached lazily per cell (`FCell::BankCrestCm`).
* Boundary reservoir inflow into an active **non-channel, non-lake** cell is blocked by the same
  rule (`ResHead > bankCrest + 30 cm`), so an outside baseline river cannot leak into dry border
  meadows. Outflow from a flooded meadow to a lower outside reservoir is still allowed.
* **Suppressed-channel drain:** an outside cell with zero baseline volume is normally a wall, but
  when the active cell is a channel and the host reports the outside cell as a suppressed baseline
  flow cell (`IWaterHost::IsSuppressedFlowCell`), the edge behaves as a zero-head drain (outflow
  only). Suppressed river reaches that leave the active region therefore really dry out instead of
  pooling against the border; the drained volume is booked as boundary outflow.
* Channel → lake and channel → channel fluxes are unrestricted (rivers feed lakes, tributaries mix);
  lake water can also leave into lower cells as before.
* Consequence: normal river flow never leaves its channel; a dam/barrier (or any edit that raises
  the upstream surface above the neighbour’s carved ground + 25 + 30 cm) overtops and spreads
  across the meadow with exact mass conservation.

### 4.3 Adapter (`ExoWaterSimulation.h/.cpp`)
* `UExoWaterSubsystem::SetRiverSimState(Sources, SuppressedSourceIds)` (authoritative, game thread)
  replaces the core source list, updates the suppressed id set, calls `RefreshBaselines` when the
  set changed and invalidates stats.
* `QueryGroundHeightCm` → `ExoHydrology::GetCarvedGroundHeightCm`.
* `QueryTerrain` / `QueryBaselineVolCm3`: flow cells with suppressed dominant source id get
  `BaselineVolCm3 = 0` (body type / region / channel flag kept); `IsCellBaselineSuppressed` /
  `IsSuppressedFlowCell` report the same to `RefreshBaselines` (full drain of suppressed columns +
  dry drain at the active-region border).
* `InitializeWorld` calls `ExoRiver::OnWorldInitialized` (loads `rivers.exost`); `ShutdownWorld`
  removes the runtime state; `Tick` calls `ExoRiver::OnWaterTick` (rebuilds the feed when the focus
  chunk changes or the model is dirty); `ForceSimulateSteps` refreshes it first.
* `FExoWaterStats` adds `RiverSources`, `SuppressedRivers`; `FExoWaterMassLedger` adds
  `SourceInflowCm3`.
* Lakes are unchanged (flat baseline level, trusted ids) and collect rivers because every river
  terminus is a lake inflow cell or an outlet; lake outflows are fed by the lake / its boundary
  reservoir (no injected headwater source, `SourceId = 0`).

### 4.4 Tunables (Stage 5.2)
| Constant | Value | Where | Effect |
|---|---|---|---|
| `RainM3sPerCell` | 0.002 m³/s | ExoHydrology.cpp | runoff per 8 m hydro cell; source power = runoff × catchment cells |
| `MinSourcePowerM3s` / `MaxSourcePowerM3s` | 0.05 / 25 m³/s | ExoHydrology.cpp | clamp of source power / segment power |
| `SourceSlopeAllowanceCm`, `SourceSlopeSafety` | 8 cm, 0.85 | ExoHydrology.cpp | capacity metric: safe steady gradient keeping reach within +8 cm of baseline |
| `BankFreeboardCm` | 25 cm | FTuning + ExoRiverSources.h | added to neighbour carved ground to form the bank crest |
| `BankOverflowHeadCm` | 30 cm | FTuning + ExoRiverSources.h | head above the crest needed to overtake a bank |
| `SourceNormalHeadCm` | 10 cm | FTuning | normal inlet pressure cap above the baseline surface and per-step cap `BetaH·A·10 cm` |
| `SourceBoostStagnantSteps` | 8 steps | FTuning | quiet steps at the cap before the dam boost switches on |
| `SourceBoostReleaseCm` | 4 cm | FTuning | boost releases when the source column falls to baseline + 4 cm |
| `SourceMaxHeadMarginCm` | 10 cm | ExoRiverSources.* | margin above bank crest + overflow for `MaxHeadCm` |
| `SourceWindowRadiusCm` | 24 000 cm | ExoRiverSources.h | hydrology/source feed query window around the focus |

---

## 5. Tests

`ExoRiver::SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)` lives in
`Water/ExoRiverSources.cpp` (declared in `ExoRiverSources.h`) and is called from the new
“Stage 5.2: rivers” block appended at the very end of `ExoSelfTestCommandlet.cpp` (same
pass/fail strings, counted by `Check`). It runs without a UWorld: hydrology queries directly and the
pure `FSimulation` core with a synthetic one-column step-channel host (32 cells: upstream reach on
a 1 m step, Z=10; downstream reach one layer lower, Z=9; meadow cells Y=9/11, carved ground 1040,
threshold 1040 + 25 + 30 = 1095 cm).

Checks (all pass in the final run — see log excerpt below):
1. **CollectRiversInBox**: non-empty near the spawn river (2 km box, 2 660 segments, 89 river
   bodies, width 140–620 cm, power 0.22–4.05 m³/s, segment length 100–2 483 cm), deterministic,
   segment fields valid, near-river probe non-empty.
2. **Baseline sources**: 139 headwater sources in the 2 km box, unique stable ids, every head cell
   is flagged `bSourceHead` with matching region/power, power 0.220–0.506 m³/s.
3. **Network properties**: 1 056 flowing cells in 5×5 tiles; 98.7 % carry a source, 14 lake-fed
   outflow cells, 56 sources merge into 30 bodies, 36 confluences, 99.2 % receiver flow + 0.8 %
   lake, 0 mid-land/outlet ends; route segment ↔ head cell consistency.
4. **Persistence round-trip**: JSON serialise/parse of suppressed ids + custom sources, id
   sequencing, foreign seed / corrupt text rejected, file save→load→delete with `.tmp` cleanup.
5. **BuildSimFeed**: suppressed baseline source excluded from the feed and listed in suppressed
   ids; custom source included with its power; heads within the 480 m window; deterministic.
6. **Core — source + bank confinement + no draining**: unfed closed reach drains (7.20 → 1.69 Mm³
   upstream in 600 steps = the original bug); adding the baseline source refills it
   (4.61 Mm³ steady, 0.0 % drift over 2 000 more steps) with flow 8.07 cm/s upstream and
   downstream, all dry meadow cells exactly 0 volume, source inflow 34.2 m³, ledger error 2.3e-7 cm³.
7. **Core — upstream boundary feed**: with no source inside the active column, an open upstream
   boundary reservoir keeps the reach at 3.57 Mm³ and 6.23 cm/s, meadow 0, ledger error 1.9e-9.
8. **Core — dam flood**: dam cell at (10,10,10) triggers the stagnation boost; the source column
   reaches 1078.7 cm (> bank threshold 1095 at the meadow via boost cap), water overtops after 795
   steps (0.18 Mm³ reach a meadow cell, pre-dam meadow 0), ledger error 4.3e-8; removing the dam
   resumes downstream flow (0.82 Mm³, 14.09 cm/s).
9. **Core — baseline source suppression**: suppress + `RefreshBaselines` → upstream volume
   4.61 → 0.00 Mm³ (drained), speed 8.07 → 0.00 cm/s, meadow 0; restore → 4.61 Mm³, 8.07 cm/s,
   ledger error 7.8e-8.
10. **Core — custom source add/remove**: a meadow spring source fills its cell (0.32 Mm³) and adds
    2.80 Mm³ to the region; removing it lets the water drain away (10.45 Mm³ left), ledger error ~0.
11. **DescribeAlgorithm** mentions the Stage 5.2 network, headwater sources and CollectRiversInBox.

### Final self-test run and performance

* Build: `Build.bat ExoWorldEditor Win64 Development … -WaitMutex -FromMsBuild -NoHotReload` → **Result: Succeeded**.
* `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`
  → **415 checks, 0 failures** (final run; the count includes the checks added by the other Stage 5.2
  agents in parallel; the Stage 5.2 rivers block contributes 12 checks).
* `Tools/WaterHarness/build_and_run.ps1` (pure C++ core harness, unchanged tests + new core code):
  **ALL TESTS PASSED (0 failures)**.
* Windowed QA (1024×640 `-game`, slot QA52Rivers, seed 12346, `Exo.UI.QAScript '… exec …'`):
  `ExoWaterRiver` teleported to the nearest stream `(-40700, 16300, 1584)`; `ExoWaterInfo` after
  ~65 s showed 1 584–2 054 live water cells, active sources 8, inflow 13–17 m³, outflow 10–14 m³,
  ledger error 0.0 cm³; `ExoRiverInfo` reported the stream at `(-40450, 16350, 1397.2)` with source
  `#1354626351` 17 m upstream, power 0.226 m³/s, capacity 6.80 cm/cell, live wet surface ≈ 1400.1 cm;
  `ExoRiverSourceAdd 2` created custom source #1 (2.0 m³/s at `(-41150, 16250, 1397)`, active
  sources 9), `ExoRiverSourceRemove 500` removed it (active 8); `ExoRiverSourceRemove 500` again
  suppressed baseline source `#1354626351` via the “source feeding the river at aim” fallback
  (active 7, suppressed 1, `rivers.exost` written, 53.6 m³ drained via `RefreshBaselines`), and
  `ExoRiverSourceRestore` restored it (active 8, suppressed 0, water refilled to 2 054 cells,
  ledger error 0.0 cm³).
  *Honest note:* in that QA run the inspected stream cell sits only ~17 m downstream of its
  headwater and another (non-suppressed) headwater branch joins nearby; after suppressing the
  dominant source its own inflow stopped (flow 0.00 cm/s) and the suppressed cells were drained,
  but a thin film was re-fed through the merged reach by the other source. The single-branch core
  test (item 9) shows the full dry-out when no other source joins.

Existing hydrology results are unchanged: 1 m spawn scan 453 water cells = 1.77 % (150 stream, 303
river), 0 bad; lakes 16 in 2 km, 3 639 lake cells, 13 deep lakes, max depth 18.85 m; 522 waterfall
cells in 9×9 tiles; carved river chunk check passes bit-identically.

Measured hydrology performance: `CollectRiversInBox` for the 2 km box: 151–186 ms first call
(includes building the missing tiles) and 0.5–1.4 ms cached (2 660 segments); the 480 m feed window
around the focus rebuilds only on focus-chunk change / source mutation and hits the tile cache.
`CollectRiverSourcesInBox` in the same box is tile-cache only (0.4 ms in the BuildSimFeed test).
The tile build adds two linear passes over the compute grid (river-body id + drop/steps/capacity,
and dominant-source propagation); no extra height or hydrology queries are made. Core tests run in
≈ 0.2 s for the whole synthetic suite.

---

## 6. Limitations / notes

* **Suppression is a live-simulation effect inside active regions.** Outside active columns the
  static baseline hydrology (mesh/water renderer fallback, far water, IA) still shows the river;
  it drains only once its columns are active. Rain/evaporation and client replication of river
  sources are not implemented (sources are authoritative-local, persisted in `rivers.exost`).
* **Source ids vs. body ids for outlet rivers.** Lake-anchored river bodies are stable across tiles;
  rivers that end at an outlet/edge anchor on the compute-grid exit cell and can receive a different
  `RegionId` in neighbouring tiles. Headwater `SourceId`s are always stable (hash of the head cell),
  and suppression is keyed on them.
* **Channel capacity** is enforced by the pressure-capped inlet (≤ +10 cm above baseline at the
  source), not by a precomputed discharge formula; reportable `SlopeCapacityCm` is a conservative
  gradient metric. Custom sources on dry ground are not channels — they pool and spread freely.
* **Bank crest uses carved ground** (+25 cm freeboard +30 cm overflow). A dam/raise must push the
  water surface above that; in tight valleys where the neighbour ground is only ~10 cm above the
  water surface the +10 cm inlet bulge can bring the surface close to the overtop threshold.
* **Backwater boost trigger** assumes a dam blocks outflow completely; a slowly leaking barrier
  still lets the inlet top up and the boost may need more time or a higher barrier. The 1 m lattice
  quantises head steps and bank heights.
* **Suppressed sources vs. neighbouring tributaries.** Suppression is keyed on the dominant
  headwater `SourceId` of each flow cell. In the dense headwater network the observed 2 km box has
  139 sources (mean headwater power ≈ 0.26 m³/s) that merge quickly; suppressing one source stops
  and drains its dominated reach, but if another (non-suppressed) source joins within a few metres
  the merged channel is still fed by that tributary and can carry a thin flow through the
  suppressed reach's cells (they remain passable channel cells). Only suppressing all sources
  feeding a reach (`ExoRiverSourceRestore all` restores them; remove each source or suppress the
  dominant branch upstream) dries the whole merged channel.
* **Shallow streams on the 1 m lattice.** A stream whose baseline surface lies below the bottom of
  the next air layer (e.g. surface 1397 cm, solid cell Z=13 with centre 1350 cm, air cell Z=14
  starting at 1400 cm) is represented in the live simulation only by the thin film the inlet pushes
  into Z=14; its nominal main water column sits inside the solid cell. This is a pre-existing
  property of the 1 m voxel water grid (the hydrology/carve itself is unchanged) and explains why
  `ExoRiverInfo` can report a live wet surface a few centimetres above the baseline surface while
  the reported live flow speed at that film is ~0.
* `ExoRiverSourceRemove` distance is 3D distance to the camera-aim point (aim ground + 20 cm); the
  fallback to the source of the river at the aim covers mid-reach suppression with the default
  500 cm radius.

---

## 10. Stage 5.3 addendum — network replication of river sources

The river-source state (suppressed baseline ids, custom sources, `nextCustomId`, monotonic `rev`) is
now **server-authoritative and replicated to clients** — full protocol, client mirror description,
tests and QA in **`STAGE_5_3_RIVER_NET.md`**. Summary of what changed relative to §3/§4 above:

* `ExoRiver::ExportSnapshot` / `ImportSnapshot` (JSON snapshot with `kind`, `version`, `seed`, `rev`,
  `nextCustomId`, `suppressed`, `custom`), `ClassifySnapshot` / `ModelsEqual` (stale / idempotent /
  apply), `BuildRuntimeSnapshot`, `BroadcastSnapshot`, `HandleSyncRequest`, `ApplyClientSnapshot`,
  `UExoWaterSubsystem::ApplyRiverSourceSnapshot`.
* `AExoPlayerController`: `Server_RequestRiverSourceSync()` (validated) and
  `Client_ReceiveRiverSources(const FString& Snapshot)` (reliable), client sync loop
  `UpdateRiverSourceSync` (waits for water sync, retries every 1.5 s until synced, 4 s keepalive
  re-check), getters `IsRiverSourceSyncComplete()`, `GetRiverSourceRevision()`,
  `GetRiverSourceSnapshotsReceived()`.
* Every authoritative mutation (`ExoRiverSourceAdd/Remove/Restore`) saves `rivers.exost`, applies
  locally, increments `rev` and broadcasts to all remote controllers; world init broadcasts the
  loaded/clean state once; late joiners request a snapshot.
* Clients no longer load `rivers.exost`; they import the server snapshot and push the same source
  feed into their local (non-authoritative) water mirror (baseline masking + drain/refill of
  suppressed river cells on the client render path, custom source inflow). Clients log
  `Client river sources SYNCED/updated …`; `ExoRiverSourceList` / `ExoRiverNetStatus` show role,
  revision, broadcasts and snapshots applied.
* Self-tests: the Stage 5.2 rivers block now also runs the two Stage 5.3 river-net checks (snapshot
  round-trip/guards/classification/payload change; client mirror: suppressed head excluded + masked,
  custom source fed, idempotent re-apply, foreign seed rejected, newer revision supersedes).
* Final totals after Stage 5.3: build Succeeded; `ExoSelfTest` **425 checks, 0 failures**.

---

## 11. Stage 5.4 addendum - safe generation of the river network

See `STAGE_5_4_RIVERS.md`. The Stage 5.2 source/network API (`CollectRiverSourcesInBox`,
`CollectRiversInBox`, `GetRiverCellInfo`, powers, lake anchoring, `rivers.exost` and the Stage
5.3 snapshot replication) is preserved. Changes: sources are validated upland heads (drop >= 12 m to
the lake/grid-exit terminus, local watershed percentile >= 0.30, local relief >= 3 m, not filled, not
lake-adjacent); flows entering a tile grid from outside are externally fed and never trimmed; invalid
branches are trimmed cell by cell. Surfaces are strictly descending (>= 0.25 cm per link) and capped
at 100 cm (+ 25 cm margin) below the non-lake terrain in the +/-2-cell spill neighbourhood and on 16
footprint/bank rays (subtractive deeper carve); lake inlet cells below the lake level's bank ceiling
become absorbed lake arms. `SmallPad` is 32; centreline offsets are clamped to 100 cm and the bank
blend ends at 200 cm. Mist segments report the body id of the authoritative cell under their midpoint.
Final self-test: 468 checks, 0 failures; 5x5 spawn block (seed 20261227): 628 flowing cells, 27
sources, min source drop 14.8 m, min link drop 0.25 cm, 0 hanging receivers, 0 bank/ring/spill
violations (min ring clearance 128.8 cm, min spill margin 125.1 cm).
