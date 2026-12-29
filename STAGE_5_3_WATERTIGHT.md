# STAGE_5_3_WATERTIGHT.md — Watertight construction for the live water simulation

Follow-up request: “вода свободно проходит сквозь постройки игроков — исправь; постройки должны быть
герметичными (перекрыть реку, ГЭС), внутри не должно быть воды, если она не может попасть через щель
не меньше 0.5 м”. Placed construction blocks are now **solid for the water simulation** (server,
clients and render): sealed rooms stay dry, a wall across a river blocks the flow (level rises
upstream like a dam), and water passes a player structure only through openings of at least
**0.5 m × 0.5 m**; 0.25 m slits / single missing 0.25 m small-grid blocks stay sealed.

Files: `Water/ExoWaterSimCore.h`, `Water/ExoWaterSimulation.h/.cpp`, `Water/ExoWaterTypes.h`,
`Water/ExoRiverSources.h/.cpp` (self-tests), `STAGE_5_3_WATERTIGHT.md`. No Construction / Character /
UI / Atmosphere edits (the construction subsystem already calls `UExoWaterSubsystem::NotifyConstructionChanged`).
No git commits.

---

## 1. API

```cpp
// UExoWaterSubsystem (Water/ExoWaterSimulation.h) — public, callable on authority and clients
void NotifyConstructionChanged(const FBox& WorldBoxCm); // blocks placed/upgraded/removed/merged/split/loaded/synced in this world box
void RebuildConstructionMasks();                        // full re-read of all structures (world init / load)
void GetConstructionStats(int32& OutMaskCells, int32& OutSolidCells, uint32& OutSerial) const;
```

* `FExoWaterStats` gains `ConstructionMaskCells` (1 m cells with a non-zero occupancy mask),
  `ConstructionSolidCells` (live cells flagged construction-solid) and `ConstructionSerial`
  (incremented on every notify / rebuild).
* `IWaterHost` (`ExoWaterSimCore.h`) gains
  `virtual uint64_t QueryConstructionMask(int32_t X, int32_t Y, int32_t Z) const { return 0ull; }`
  (default 0 → the offline harness and water-only rooms behave exactly as before).
* The water subsystem calls `NotifyConstructionChanged` itself on world init
  (`RebuildConstructionMasks` after `InitializeWorld`), and the construction subsystem calls it after
  every block place / upgrade / remove / merge / split / save-load / client `StructureSync`
  (`ExoConstructionSubsystem.cpp: NotifyWaterConstructionChanged`, expanded by 100 cm there).

## 2. Occupancy model

* **Source of truth**: `UExoConstructionSubsystem::GetStructures()` (authority and synced clients).
  For every structure and block with **`Progress > 0`**, the world AABB is
  `ExoStructureOps::BlockWorldBounds(Structure, Block, ExoBlocks::Find(Block.DefId))` (handles Big
  1 m cells, Small 0.25 m cells and multi-cell functional devices; rotated structures use the
  world AABB of the block's cell box).
  * `Progress == 0` = walk-through frame / ghost → **not solid**.
  * `Progress 1..99` (partial grey) and `100` (complete) → **solid**.
  * `bEnabled == false` → still physically present → **solid**.
* **Sub-voxel sampling**: every 1 m water cell is split into **4×4×4 = 64 sub-voxels of 25 cm**
  (bit index `sx + 4*sy + 16*sz`, relative to the cell min corner). A block marks a sub-voxel when the
  sub-voxel **centre** (at +12.5 cm, +37.5, +62.5, +87.5 in the cell) lies inside the block AABB
  (±0.5 cm tolerance) — `ExoWaterCore::AddBoxToConstructionMask`. Because every construction block
  is at least 25 cm thick, it always marks at least one 25 cm layer; a 0.25 m wall marks exactly one
  layer regardless of how it is offset from the water lattice (no thickness smearing).
* **Cell solidity**: a 1 m cell is **construction-solid** when **≥ 32 of its 64 sub-voxels** are
  occupied (`IsConstructionSolidMask`). Such a cell acts like a barrier: it holds **no water**, no
  flux passes through it, and it blocks all six faces. Cells with fewer occupied sub-voxels keep a
  normal 1 m³ water capacity (free-volume scaling is not implemented, see limitations).
* **Cache**: `FImpl::ConstructionMasks` — `TMap<FIntVector, uint64>` of non-zero masks per 1 m cell;
  absent = no construction. The cache is updated from the structures for the affected cells only.

## 3. Face permeability and the 0.5 m minimum gap (`ExoWaterSimCore.h`, pure functions)

For a face between two adjacent cells A and B (shared 1 m × 1 m face, axis X, Y or Z):

1. **Project** each cell's 64-bit mask onto the face: a 4×4 grid of 25 cm × 25 cm sub-squares
   (16-bit mask). A face sub-square is blocked when **any of the 4 sub-voxels of A or B along the face
   normal** in that column is occupied (`ProjectConstructionFace`). This catches thin 0.25 m walls
   placed anywhere inside a cell (including mid-cell) as well as slabs at cell boundaries.
2. **Open mask** = `~(projA | projB) & 0xFFFF`.
3. **0.5 m gap rule**: the face is passable iff the open mask contains a **fully open 2×2 block of
   sub-squares** (`FaceHasHalfMeterOpening`) = a contiguous 0.5 m × 0.5 m opening. Consequences:
   * 0.25 m × 0.25 m pinhole (1 sub-square) → **sealed**;
   * 0.25 m wide vertical or horizontal slit (1×4 / 4×1 sub-squares) → **sealed**;
   * missing single 0.25 m small-grid block in a wall → **sealed**;
   * 0.5 m × 0.5 m door (2×2) → **open**; 0.5 m wide full-height door → open; missing 1 m block → open.
4. **Permeability**: if sealed → edge flux is hard-blocked in both directions (including vertical
   faces: ceiling/floor holes follow the same rule). If open → edge conductivity is scaled by
   `openSubSquares / 16` (`ConstructionFaceFactorFromProj`). An empty face (both masks 0) is 1.0.

Precomputed per-cell face projections (`FCell::ConProj[3]`) keep the per-edge cost to an OR + 9
four-bit tests behind a fast path `if ((D.ConMask | R.ConMask) != 0)`. Out-of-grid neighbours
(boundary reservoirs / active-region border) use the same rule with the host mask of the outside
cell (`GetOutsideConProj`, cached per cell/direction in `BoundConProj[6]` / `BoundConValid`).

## 4. Simulation integration (`ExoWaterSimCore.h`, `ExoWaterSimulation.cpp`)

* **Flags**: new `CF_ConSolid = 1 << 9`. All water/barrier/solid guards treat it like
  `CF_Solid | CF_Barrier` (fluent set, edge sweep, bank/source injection, edits, delta dropping,
  boundary), so construction-solid cells never hold water and block flow.
* **Activation / baseline**: `InitCellFresh` and `ReevaluateCell` read the cell mask from the host
  (`QueryConstructionMask`) and set `CF_ConSolid` when ≥ 32 sub-voxels are occupied. The host
  (`QueryTerrain`, `QueryBaselineVolCm3`) zeroes the **baseline hydrology fill** of construction-solid
  cells, so hydrology water (rivers/lakes) is not materialised inside walls on activation or reload.
* **`NotifyConstructionChanged(box)`** → `FImpl::NotifyConstructionChangedImpl`:
  1. Expands the box by 2 m, converts to 1 m cell coordinates and recomputes the masks of all cells in
     that range (`RecomputeConstructionCells`) from the solid block AABBs of all structures
     overlapping the range (chunked at 64 cells per axis for huge boxes).
  2. Calls `FSimulation::OnConstructionChanged(minCell-1 .. maxCell+1)`: for every live cell in the
     box + 1-cell ring it re-queries the host mask (`SetCellConMask`), updates `CF_ConSolid`
     (newly solid cells lose their water, booked exactly like a barrier edit: `DebugRemovedCm3`,
     `OutflowCm3`, `CurrentVolumeCm3`; deltas synced; render chunk dirty; event cell queued; water
     neighbours re-armed and columns woken; removed blocks clear `CF_ConSolid`, refresh the baseline
     of the reopened cell from the host, mark it + water neighbours fluent and wake columns),
     updates face projections and invalidates boundary / neighbour face caches.
  3. Marks stats dirty (`CachedMutation = ~0ull`) → renderer receives dirty chunks via
     `DrainDirtyRenderRegions`.
* **Cost**: a single-block notify with the construction subsystem's 100 cm margin → box + 2 m →
  at most ~7×7×7 water cells scanned (blocks filtered by AABB overlap); `OnConstructionChanged`
  visits only those active cells + ring and updates a handful of mask words. `RebuildConstructionMasks`
  iterates each structure's extents; masks are sparse (only cells with construction are stored).
* **Ledger**: construction-solid transitions book displaced water as outflow (exactly like placing a
  water barrier), so `Error = Initial + Inflow − Outflow − Current` stays at floating-point noise; the
  cell's override/delta is dropped (no water can live in a wall).

## 5. Client behaviour (mirror)

* Construction structures are synced to clients (`StructureSync` / `ExoConstructionSubsystem::HandleEvent`),
  which calls `NotifyConstructionChanged` on the client too. Clients run the same occupancy cache and
  the same local (non-authoritative) water prediction, so:
  * cells that become construction-solid are cleared on the client, their baseline is zeroed
    (`QueryTerrain`/`QueryBaselineVolCm3`), and server `WaterCellsDelta` events for those cells are
    dropped (`ApplyDeltaCell` refuses blocked cells) — sealed buildings stay dry visually;
  * sealed / open faces and sub-0.5 m gaps behave identically (client local simulation + renderer
    reads the same live cells);
  * the renderer gets dirty chunks from `SetCellConMask` / wake, so walls built in/near water update
    the water meshes immediately on clients.
* **No authoritative mass on clients**: client volumes are a local visual mirror; the server remains
  authoritative for saved water deltas. When the server removes water in a newly solid cell it emits
  the usual water delta events (cells drained), which clients apply.
* Far/static water outside active columns still uses the baseline hydrology (same limitation as
  before for river-source suppression): a wall in a non-active region only becomes watertight once
  its columns are active (the construction masks are cached, so activation applies them immediately).

## 6. Tests (`ExoRiver::ConstructionSelfTests`, called from `ExoRiver::SelfTests` → Stage 5.2/5.3 rivers block)

All tests are headless (pure mask rules + synthetic core hosts, no UWorld):

1. **Pure 25 cm sub-voxel rules**: empty face open (1.0); solid wall blocks X/Y/Z; one 0.25 m pinhole
   sealed; 0.25 m vertical and horizontal slits sealed; 0.5 m × 0.5 m door in a 0.25 m wall open with
   factor 0.25; 0.5 m wide door factor 0.5; mid-cell 0.25 m wall blocks the face; solidity threshold
   (0.25 m slab = 16 voxels not solid, half cell = 32 solid, door wall = 12, mid wall = 16).
2. **Sealed construction room with water inside**: 41 construction-solid wall/ceiling cells enclose a
   3×3×1 m room; 4.00 m³ injected water stays inside for 600 steps (no leak, ledger error 0); removing
   one wall block opens a 1 m face and drains the room (water escapes to the outside cells).
3. **Empty sealed room next to a 26 m³ pool**: interior stays exactly 0 for 500 steps; replacing one
   wall cell by a 0.25 m wall with a **0.25 m slit** stays sealed (interior 0, slit cell 0); replacing
   it by a 0.25 m wall with a **0.5 m × 0.5 m door** lets water into the room; total water conserved,
   ledger error ~0.
4. **Construction wall across the fed river channel**: a 3×2 m construction wall (cells X=10, Y=9..11,
   Z=10..11) blocks the step-channel river (source inlet on): upstream X0..9 volume rises (head above
   the 1055 cm inlet cap), downstream velocity drops to 0; removing the wall restores downstream flow
   and the upstream level; ledger error ~1e-7.
5. **Thin 0.25 m walls enclose a pool**: five pool cells (3.0 m³) surrounded only by 25 %-occupied
   wall cells keep all water inside for 500 steps (outside 0, no lateral leak); removing the +Y side
   walls releases the water into the meadow (mass conserved); making a wet cell construction-solid
   removes its water and books it exactly (`DebugRemoved` + `Outflow` = cell volume, ledger error 0
   before and after 200 steps).

### Measured results (final build + `ExoSelfTest` run)

* Build: `Build.bat ExoWorldEditor Win64 Development … -WaitMutex -FromMsBuild -NoHotReload` → **Result: Succeeded**.
* `ExoSelfTest`: **425 checks, 0 failures** (includes the 7 new Stage 5.3 checks: 2 river-net + 5 watertight;
  the rest are the existing Stage 1–5.2 checks plus other agents' Stage 5.3 checks).
* Pure rules check: all sub-cases passed (16 / 32 / 12 / 16 occupied sub-voxels, 0.25 / 0.5 factors).
* Sealed room: 41 wall cells; 4.00 m³ injected → 4.00 m³ still inside after 600 steps, outside cells
  0.0000 m³, ledger error 0; removing wall cell (10,12,9) drained the room to 0.11 m³ (1.77 m³ outside,
  opened cell 0.01 m³), ledger error 0.
* Sealed empty room next to the 26.25 m³ pool: interior 0.0000 m³ after 500 steps (total water
  conserved); 0.25 m slit → interior 0.0000 m³, slit cell 0.0000 m³; 0.5 m × 0.5 m door → interior
  0.51 m³, door cell 0.03 m³, total 26.25 m³, ledger errors 0 / 0 / 0.
* Construction wall across the fed channel (3×2 m, 6 solid cells at X=10): upstream X0..9 3.90 → 9.29 m³
  (head at X4 1093.1 cm, above the 1055 cm normal inlet cap), downstream speed at (24,10,9)
  8.06 → 0.29 cm/s (residual equalisation tail toward the 0.35 m³ lower boundary level; cell 24
  0.60 → 0.36 m³); wall removed → upstream 7.49 m³, downstream X15 speed 9.42 cm/s, cell 24 0.95 m³;
  ledger errors 6.7e-08 / 1.8e-07 cm³.
* Thin 0.25 m walls around a 5-cell pool (3.00 m³): pool 3.00 m³, outside 0.0000 m³ after 500 steps;
  walls removed → pool 0.05 m³, 0.13 m³ in the 15 meadow cells outside the pool (spread over the flat
  floor, total 3.00 m³, ledger error 0); making a wet cell (0.60 m³) solid → 0.00 m³, `DebugRemoved`
  0.60 / `Outflow` 0.60 m³, ledger error 0 before and after 200 more steps.

### In-engine QA (windowed standalone, slot QA53Tight, seed 12346)

`Exo.UI.QAScript 'wait 9; exec ExoWaterRiver; wait 10; exec ExoWaterConstructionStats; … exec ExoConDemo;
wait 28; exec ExoWaterConstructionStats; …'`:
* after teleport to the river: `ExoWaterConstructionStats: maskCells=0 solidCells=0 serial=1 | waterCells=1690 … massError=-1.61e-06 cm3`;
* `ExoConDemo` built structure #1 (16 blocks, Big grid) at (-41700, 16200, 1500) near the river:
  `ExoWaterConstructionStats: maskCells=20 solidCells=20 serial=97 | waterCells=1899 … massError=-2.86e-06 cm3`
  (20 water cells carry non-zero construction occupancy, 20 live cells are construction-solid; the
  serial grew with the 97 notify calls of placement/upgrade/sync), mass error stays ~1e-6 cm³.
  This verifies the real Construction subsystem → `NotifyConstructionChanged` → masks → core
  solid-cell pipeline end-to-end on the server. A manual sealed-room / river-dam build in a windowed
  session was not scripted (block placement needs mouse input); the synthetic core tests above cover
  the watertight behaviour headlessly.

**Performance**: a single-block notify expands the block box by the construction subsystem's 100 cm
margin + 2 m and recomputes masks for ~5×5×5–7×7×7 water cells while scanning only blocks whose AABB
overlaps the query box; `OnConstructionChanged` visits only those active cells + a 1-cell ring and
the face checks in `ProcessEdge`/`ProcessBoundary` are guarded by `(maskA | maskB) != 0`, so cells
without construction pay one OR per edge. Steady-state sim timings in the QA sessions stayed in the
same ~0.0–0.6 ms/tick range as before (25 active regions, `ExoWaterInfo`), with no construction
assets in the active region.

## 7. Limitations / notes

* **1 m water lattice / 25 cm construction resolution.** Wall faces are 4×4 sub-square grids; the
  gap rule is binary (sealed below 0.5 m, open at ≥ 0.5 m × 0.5 m with flux scaled by open fraction).
  A 0.5 m × 0.25 m opening is sealed (smallest dimension < 0.5 m).
* **Block bounding boxes.** A block occupies its full cell AABB (walls/floors/ceilings, stairs,
  frames, machines); visually thinner meshes still count as their cell box. Non-axis-aligned
  structures/blocks use the world AABB of the block cell box (slightly conservative).
* **Cells < 50 % occupied keep full 1 m³ water capacity** (free volume is not scaled): water may
  occupy the free part of a cell that contains a thin 0.25 m wall layer, but cannot cross its sealed
  faces along the wall normal.
* **Diagonal leak paths do not exist** (6-neighbour flux); a diagonal 0.25 m slot is never diagonally
  connected.
* **Moving/kinematic blocks, destroyed debris, trees/rocks are not considered**; only placed
  construction blocks with `Progress > 0`.
* **Reliance on notifications**: masks are refreshed on `NotifyConstructionChanged` (called by the
  construction subsystem on all mutation/sync paths) and at world init. Direct edits of
  `GetStructures()` without notifying would leave stale masks until `RebuildConstructionMasks()`.
* **Clients** mirror construction solids locally and drop deltas into solid cells; far/static water
  outside active columns is still baseline hydrology.
