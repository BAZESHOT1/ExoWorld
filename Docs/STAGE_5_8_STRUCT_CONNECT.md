# Stage 5.8 — STRUCT-CONNECT: block connection / split logic fix

Status: implemented; Editor build **Succeeded**; headless `ExoSelfTest`: `Stage 5 structures selftests: 15 passed, 0 failed`, `grid 34/0`, `blocks 14/0`, `power 70/0`, `industry 53/0`, no base/grid/structure failures. Full run still had 7 failures belonging to other agents' in-flight work (6× Stage 5.8 vehicle physics/driving checks, 1× Cine backdrop — their failure set changed between runs while VEH-TRACK/CINE agents were editing). No windowed/runtime QA (packaged game running).

## 1. Root causes found

### RC-1 — Occupied cells ignored `LocalRot` (visual box ≠ occupancy box)
The server stored a block's cell as the **unrotated** base footprint at `Block.Cell` (`ExoStructureOps::BlockSizeCells`)
while `AExoStructureActor` draws it at `FTransform(Block.LocalRot, Block.Cell * Cell)` (mesh pivot = cell min corner;
wheels/tracks use `PivotAboutCentre`, i.e. rotation about the cell box centre, since Stage 5.6 hotfix #2).

Consequences for any block with a quarter-turn local rotation (`LocalRot` yaw/pitch/roll 90/180/270 — reachable via the
rotate keys on generic blocks, the seat-aligned default yaw on tracks, etc.):

* a rotated **1x1x1 cube** (wall/floor/frame/glass etc.) is drawn in the cell **offset by one cell** per negative matrix
  column (e.g. yaw 90 at `Cell=(x,y,z)` is drawn at `(x-1,y,z)`), while occupancy, ray picking, face snapping and
  `IsCellFree` all used `Cell`.
* a rotated **2x1x1** block (solar panel / refiner / assembler; small grid 8x4x4) yaw 90 at `Cell=(x,y,z)` is drawn at
  `min = (x-1, y, z)`, size `(1,2,1)` (visual cells `(x-1,y),(x-1,y+1)`), while occupancy was `(x,y),(x+1,y)` — the
  visual box and the occupied cells did not even overlap. A wind turbine (1x1x2) pitched 90 has the same shift of 2 cells.
* a rotated **track** (5x1, 9x2, 16x3, centre pivot) is drawn rotated about the cell-box centre (e.g. track_1x5 yaw 90 at
  `(x,y,z)` → visual `min=(x+2,y-2)`, size `(1,5,1)`), while occupancy stayed the base `(x..x+4, y)` strip.

**Failing scenario (user report):** put a solar panel rotated 90° on a floor, then place a wall/block on top of or next to
the *visible* solar panel (the placement check accepts it because the occupied cells are elsewhere). Later break any
block in the base → `RemoveBlockAuthoritative` → `SplitDisconnected` walks base-footprint cells only → the block resting
on the rotated panel has **no face contact in occupancy** and is split off into a new structure → `TickDynamics`
classifies it as ungrounded → it falls, even though it visibly touches the rest of the build. The same happened for
rotated cubes: a neighbour attached at the visible cube was diagonal to the recorded cell and dropped on any break.
The old save may already contain such "visually attached but occupancy-disconnected" pairs; they stayed in one structure
until the next break, then fell apart.

### RC-2 — `SplitDisconnected` BFS lost blocks / expanded the wrong footprint on overlapping footprints
`Owner` was a `TMap<FIntVector,int32>` built with `Add` (last writer wins) and the BFS queue stored `Blocks[i].Cell` and
re-resolved the owner with `Owner.FindRef(Cell)`. If two footprints shared a cell (a rotated block placed inside an old
layout, a duplicate `Cell`, or the old rotated convention), the seed cell of block A could map to block B:
BFS expanded **B's** footprint instead of A's, so A's real neighbours were missed (false split) and A/B could be reported
in separate components despite sharing cells. The old code also had no overlap handling at all.

### RC-3 — Removal/reindex state
`RemoveBlockAuthoritative` called `S->Vacate(Removed, RemovedSize)` (unrotated base cells — wrong cells for rotated
blocks) and `FillOccupancyFromBlocks(*S)` which rebuilds `CellToBlock` from block footprints in array order but does
**not** fix `Blocks[i].Index` after `RemoveAt` (indices stayed stale by one for every block after the removed one).
`FillOccupancyFromBlocks` also used base footprints. `ExtractComponent`/split paths only re-seeded `Index` manually.

## 2. New rules

### 2.1 Visual footprint = occupied cells (`ExoStructureOps::FExoBlockFootprint`)
`MakeBlockFootprint(Cell, BaseSizeCells, LocalRot, bCentrePivot)`:
* identity rotation → base footprint at `Cell`;
* signed-permutation quarter-turn rotation (entries within 0.12 of 0 / 0.88 of ±1, same band as
  `ExoGrid::RotatedFootprintSize`, i.e. ~7° tilt; includes yaw/pitch/roll 90/180/270) →
  `Size[a] = Σ_b |M[a][b]|·Base[b]` and
  * generic blocks (pivot = cell min corner, matches actor `FTransform(LocalRot, Cell)`):
    `Min[a] = Cell[a] + Σ_{b: M[a][b] < 0} M[a][b]·Base[b]` (min of the rotated visual box);
  * vehicle parts (Wheel/Track, actor `PivotAboutCentre`): `Min[a] = Cell[a] + floor((Base[a] - Size[a]) / 2)`
    (rotated box centred on the cell-box centre; half-cell leftovers of odd/even sizes floor down, e.g. 9x2 yaw 90 →
    offset (3,-4), size (2,9));
* arbitrary tilt (45° nudge etc.) → legacy base footprint at `Cell` (unchanged behaviour, no save risk).

This footprint, not `Block.Cell` + base size, is now the single source of truth for:
* `FillOccupancyFromBlocks` / `RebuildOccupancy` (`CellToBlock` = visual cells only, mapped to array index),
* `BlockLocalBounds` / `BlockWorldBounds` (exact rotated visual box: 8 base-box corners transformed by `LocalRot` about
  the min corner or the box centre, then to world),
* placement: `IsCellFreeForBlock` / `BlockFootprintForPlacement` / `OccupyBlock` /
  `ExoBuildComponent::RefreshPreview` validity / `ExoGridMath::CentrePreservingFreeCell`,
* picking/snapping: `ExoConstructionSubsystem::TraceBlock`, `ExoGridMath::FindMagneticBlockPick`,
  `FindBlockAtLocalPoint` fallback, `SnapMagneticFace`, `SnapPreviewToStructureMode`, `EstimateBlockFaceNormalLocal`,
* reach centre `BlockCenterWorld` in the subsystem.

Placement (`HandlePlaceBlock` existing-structure path) now computes `LocalRot` before the free-cell check and checks /
occupies the visual footprint at the requested cell. Unrotated placement is byte-for-byte identical to before.

### 2.2 Connectivity = union of visual + legacy base footprints
`SplitDisconnected` uses a union-find over blocks; for each block it registers the cells of its **visual footprint plus
its legacy base footprint** (identical for unrotated / arbitrary-tilt blocks, so zero overhead there):
* cells shared by two blocks (overlap / duplicate `Cell`) union those blocks — no block can be lost, every block lands
  in exactly one component;
* any cell of block A face-adjacent (6-neighbourhood: ±X, ±Y, ±Z) to any cell of block B unions A and B; multi-cell
  footprints and partial face contact are handled naturally; diagonal-only contact is not a connection;
* result: components are sorted block-index arrays ordered by their lowest block index (component containing block 0
  first), deterministic, O(total occupied cells · 6).

Why keep the legacy base footprint too: old saves and lattice-snapped neighbours (block placed next to the recorded
`Cell` box of a rotated block, e.g. by the old client/raycast) stay attached; visual neighbours of rotated blocks are
attached through the visual footprint. The union is deliberately conservative: it can keep a block that only touches a
rotated block's old base cell attached (no false fall), but never splits a block that has any face contact in either
convention.

`AreStructuresTouching(Keeper, Other, Offset)` uses the same footprint union for both structures (an overlapping cell or
a 6-neighbour contact counts). `CanMergeStructures`, `MergeBlocksInto` (appends + `RebuildOccupancy`), `ExtractComponent`
(copy + `RebuildOccupancy`) are unchanged in signature and now footprint-aware.

### 2.3 Removal / split flow (`RemoveBlockAuthoritative`)
1. `S->Blocks.RemoveAt(BlockIndex); ExoStructureOps::RebuildOccupancy(*S);` — reindexes `Blocks[i].Index = i` and
   rebuilds `CellToBlock` from all remaining blocks' visual footprints (no manual `Vacate`; rotated and overlapping
   footprints are handled; a cell previously shadowed by the removed block maps to the remaining overlapping block).
2. last block → structure removed (unchanged).
3. `SplitDisconnected(*S)`; single component → keep structure, version++, power graph, broadcast, water, dynamics dirty.
4. split → component containing the lowest block index keeps the structure id; kept part and each new part get
   `RebuildOccupancy` (indices + occupancy), `ExoPower::RebuildComponents`, `BroadcastStructureSync`,
   `MarkDynamicsDirty`; new structures inherit `OwnerPlayerId`, `AccessMode`, `OriginCm`, `Rotation`, `GridKind`,
   respawn point and permission lists (unchanged); water notified for removed block + every resulting structure.
   New parts start with default static/grounded flags and are classified on the next dynamics tick (`MarkDynamicsDirty`);
   vehicles recompute `RefreshVehicleBasics` each tick in `TickDynamics` (VEH-TRACK region, untouched), so a split part
   without wheels/tracks does not keep vehicle physics.

## 3. Code changes

| File | Change |
|---|---|
| `Construction/ExoStructureOps.h` | `FExoBlockFootprint`, `MakeBlockFootprint`, `BlockFootprintCells`, `BlockFootprintForPlacement`, `BlockBaseFootprintCells`, `IsCellFreeForBlock`, `OccupyBlock`, `SelfTests` declarations; docs updated. |
| `Construction/ExoStructure.cpp` | Signed-permutation detection + footprint math; footprint-aware `BlockLocalBounds`/`FillOccupancyFromBlocks`/`SplitDisconnected` (union-find over visual+base cells, overlap-safe)/`AreStructuresTouching`; `ExtractComponent` uses `RebuildOccupancy`; new `ExoStructureOps::SelfTests` (~15 checks incl. transient-subsystem integration). |
| `Construction/ExoConstructionSubsystem.cpp` | `BlockCenterWorld` visual centre; `AddBlockAuthoritative` footprint free-check + `OccupyBlock`; `HandlePlaceBlock` computes `LocalRot` early, checks/occupies visual footprint (new-structure path also `OccupyBlock`), reach centre uses the visual centre; `RemoveBlockAuthoritative` remove → `RebuildOccupancy` → split → `RebuildOccupancy` for kept/new parts (no `Vacate`, no stale `Block.Index`); `TraceBlock` traces `BlockLocalBounds` (visual box). Vehicle branch of `HandlePlaceBlock`, `TickDynamics`, power/industry untouched. |
| `Construction/ExoGridMath.cpp` | Ray pick / point find / face normal / magnetic snap / legacy snap use `BlockFootprintCells`; `CentrePreservingFreeCell` checks the real footprint at each candidate cell. (Vehicle yaw/roller helpers untouched.) Grid selftest 20f adapted to the new occupancy convention: its blocker is now placed in the rotated candidate's actual footprint cell (`Rounded + (-1,0,0)`, size (1,2,1)) instead of the recorded base cell; assertion unchanged in meaning (skips occupied rounded cell, nearest free neighbour, centre error <= half-cell diagonal). |
| `Stage4/ExoBuildComponent.cpp` | Generic preview validity checks the rotated footprint at `PlaceCell` (`MakeBlockFootprint(..., false)`), matching the server. Vehicle branch untouched. |
| `Tests/ExoSelfTestCommandlet.cpp` | `RunAgentSuite(TEXT("structures"), &ExoStructureOps::SelfTests);` added after `grid`. |

## 4. Save compatibility

* Block structs unchanged: `Cell` + `LocalRot` are persisted exactly as before; no new fields, no save version bump.
* Occupancy (`CellToBlock`) is not serialized / is always rebuilt at load: `ExoConPersist::ImportStructureJson` and
  `InstallLoadedStructures` callers run `RebuildOccupancy` (persistence `LoadFromDisk` line ~3581), so old saves get the
  visual footprints for rotated blocks on load.
* Old layouts where blocks were placed inside the visual volume of a rotated block now overlap in occupancy:
  `FillOccupancyFromBlocks` keeps the last block per cell (collision = occupied), `SplitDisconnected` unions overlapping
  blocks (they stay in one component), and removing one of them rebuilds occupancy from the remaining blocks.
* Old layouts with blocks attached only to a rotated block's recorded base cell stay connected via the legacy base
  footprint in the connectivity union (test 14D).

## 5. Selftests (`ExoStructureOps::SelfTests`, suite label `structures` in `ExoSelfTest`)

15 checks (run after `grid`, before `power`):
1. rotated footprints for cube / 2x1x1 / 1x1x2 / small-grid 8x4x4 at 0/90/180/270 and 45° fallback, tracks 5x1/9x2/16x3 and wheel 3x3 centre pivot, `BlockLocalBounds`, `IsCellFreeForBlock`, occupancy map.
2. 2D 3x3 wall (`wood_wall`) removing the centre block → 8-block ring, 1 component.
3. 3D frame (floor + 4 pillars + roof, 30 blocks): removing a pillar block and a roof corner → still 1 component.
4. two rooms + single bridge: removing the bridge → exactly 2 components `{0..3}`, `{4..7}`.
5. T-junction: leaf removal keeps 1 component; hub removal → 3 components `{0,1} {2,3} {4,5}`.
6. diagonal-only contact separates; bridging blocks connect; partial face contact of a 1x1 on a 2x1 refiner side connects; gap chain.
7. wall with a 90° yawed cube (recorded cell vs visual cell): occupancy, end/neighbour removals, rotated-cube removal splits.
8. solar panel 2x1x1 at 0/90/180/270: neighbours around the visual footprint (sides + top) connected, occupancy cells, removals keep component.
9. tracks 1x5/2x9/3x16 and wheel 3x3 at yaw 0/90/180/270: visual footprint neighbours connected, side removal, legacy base-cell adjacency.
10. overlapping / duplicate-cell footprints (refiner+cube same cell, old BFS seed-cell scenario, rotated refiner overlapped by cube, 40-block mixed rotated layout) — every block in exactly one component.
11. `ExtractComponent` / `MergeBlocksInto` / `CanMergeStructures` / `AreStructuresTouching` round-trip with a yaw-90 solar panel (indices, `LocalRot`, occupancy, offsets).
12. removal at index 0 / middle / last: `Blocks[i].Index == i`, visual occupancy rebuilt, removed rotated refiner cells vacated, middle split.
13. 100-block chain: 1 component; removing block 50 → 2 sorted components of 50 and 49.
14. performance: 399-block slab with a hole split 20× in ~2.5 ms (threshold 2000 ms), always 1 component.
15. integration with transient `UExoConstructionSubsystem`: `InstallLoadedStructures` + `RemoveBlockAuthoritative` — rotated block break, bridge split to new id with inherited state (owner/access/origin/rotation/grid/respawn/permissions/version), last-block destroy, old-save rotated cube neighbours load connected and split cleanly when the cube is removed.

Final result: `Stage 5 structures selftests: 15 passed, 0 failed`.

## 6. Unverified / out of scope

* No windowed/runtime QA (packaged game is running): visual ghost placement with rotated blocks, live multi-block breaking, client/server sync and actor rebuild were not observed in-game; verified by build + pure/integration headless tests only.
* Other systems still use base footprints via `ExoBlockSizeCells`/`SizeCellsFor` for their own graphs, owned by other agents:
  `ExoBaseSummary.cpp` mass/CoM/inertia/buoyancy/grounding sampling (`BlockSizeCells`), `ExoPowerNetwork.cpp` power-component
  adjacency, `ExoInteraction.cpp` prompt boxes, `ExoUISubsystem.cpp` base-panel placement preview, vehicle mount check in
  `HandlePlaceBlock`'s vehicle branch (mount "cell above" probe uses base footprint columns; centre-cell aimed blocks still
  match for all yawed tracks). For rotated multi-cell blocks those physics/power boxes can still differ from the visual box
  — follow-up for PHYS-DYN / integrator.
* `TickDynamics` grounding/tipping logic (PHYS-DYN) untouched; new split parts are classified by it. A part that rests only
  on another structure is handled by PHYS-DYN's structure-vs-structure landing.
* `SplitDisconnected` keeps legacy base-cell adjacency in the connectivity union: a block that is only adjacent to a rotated
  block's old base cell (visually possibly a gap) stays attached by design (old-save safety).
* `FExoStructure::Occupy/Vacate` legacy helpers still take an explicit footprint at `Block.Cell`; all subsystem paths now use
  `OccupyBlock`/`RebuildOccupancy` (only a GridMath selftest calls `Occupy`).
