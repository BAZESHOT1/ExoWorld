# Stage 5.6 hotfix — BUILD-ROT (rotation around the block centre), vehicle placement under structure blocks, wheel ghost assembly

Status: implemented + Editor build Succeeded; headless `ExoSelfTest`: all grid checks green (27/27, incl. 8 new checks below).
No windowed QA was run (user may be playing); runtime visual behaviour is unverified (see Limitations).

## 1. Root cause — blocks shifted when rotated

Mesh pivot of every placed block is the **cell min corner**: `AExoStructureActor` draws a block at
`S.CellToWorldCm(Block.Cell)` with rotation `S.Rotation * Block.LocalRot` (authored meshes have their origin at the
min corner; `ExoConVisuals::MeshScaleForDef`). The visual centre is therefore

```
CentreWorld(S, Cell, LocalRot) = S.CellToWorldCm(Cell) + S.Rotation * LocalRot * (SizeLocalCm * 0.5)
```

`UExoBuildComponent::RefreshPreview()` previously:

1. **New structure / first block**: kept `PreviewLocation = Basis.OriginCm` (the snapped min corner) and only changed
   `PreviewRotation = Basis.Rotation * UserRot` -> the block rotated **around its min corner**, so its centre swung on
   an arc (a 1x1x1 cube jumped by a full cell, multi-cell blocks/jump by half a cell + footprint swap).
2. **Attached to a structure**: used `SizeCells = RotatedFootprintSize(base, UserRot)` as input to
   `SnapMagneticFace` / `SnapPreviewToStructureMode`. Changing the rotation changed the footprint, which changed
   tangential alignment / AutoFace free-cell fallback -> the ghost **jumped to another cell/face**. The block again
   rotated around `CellToWorldCm(SnapCell)` (min corner), not its centre.
3. Reach/box centre computations used the rotated *footprint* without `LocalRot`, which was not the visual centre.
4. Client occupancy check used the rotated footprint while the server (`HandlePlaceBlock`) validates and occupies the
   **unrotated base footprint** (`ExoStructureOps::BlockSizeCells`) at the request cell.

## 2. Anchor math (pure helpers in `Construction/ExoGridMath.h/.cpp`)

* `BlockVisualCentreWorld(S, Cell, LocalRot, SizeLocalCm)` — the visual centre formula above.
* `CentrePreservingCell(S, CentreWorldCm, NewLocalRot, SizeLocalCm)` —
  `Cell' = round(( Unrotate(Centre - S.OriginCm) - NewLocalRot * (SizeLocalCm * 0.5) ) / CellCm)` per axis.
  Overload `CentrePreservingCell(S, OldCell, OldLocalRot, NewLocalRot, SizeCells)` computes the old centre first.
  Error: **0** for 1x1x1 cubes and for footprints whose half extents land on the lattice (e.g. 3x3 wheel yaw 90),
  at most **half a cell per structure axis** otherwise (2x1x1 yaw 90, 1x1x2 pitch 90).
* `CentrePreservingFreeCell(S, CentreWorldCm, NewLocalRot, SizeLocalCm, FootprintCells)` — same, but if the rounded
  cell is occupied it searches the 26 neighbouring cells and returns the free one with the smallest centre error
  (ties -> smallest |offset|). Falls back to the rounded cell when nothing is free (caller reports "Occupied").
* `FirstBlockOriginForCentre(CentreWorldCm, Rotation, SizeLocalCm, CellCm, LatticeRotation)` —
  `Origin = Centre - Rotation * (SizeLocalCm * 0.5)`, rounded to the nearest lattice point (multiples of `CellCm`
  along `LatticeRotation` axes, default world axes). For a world-aligned 1x1x1 cube yaw/pitch/roll 90 the origin stays
  on the lattice and the centre is preserved **exactly**; 2x1x1 yaw 90 stays within half a cell per axis.

### Build component changes (`Stage4/ExoBuildComponent.cpp` `RefreshPreview`, `Stage4/ExoBuildComponent.h`)

* **Attached to a structure (generic blocks)**: the face/cell snap now always uses the **unrotated** base footprint and
  `FQuat::Identity` for the candidate, so the face/cell depends only on the crosshair (rotation never switches the
  face). Anchor = `BlockVisualCentreWorld(S, SnapCell, Identity, SizeLocalCm)`. With `UserRot` = identity the cell is
  `SnapCell` (unchanged behaviour); otherwise `PlaceCell = CentrePreservingFreeCell(S, Anchor, UserRot, SizeLocalCm,
  SizeBase)`. `PreviewLocation = CellToWorldCm(PlaceCell)`, `PreviewRotation = S.Rotation * UserRot`.
  Validity (`IsCellFree`, reach, access) uses the same base footprint the server checks at `PlaceCell`.
* **New structure / first block (surface + air projection + alt-modes)**: base placement is computed unrotated from
  the same aim point (`ComputeFirstBasis` / `SnapPointToLattice`, as before). Anchor = centre of that unrotated
  block; `PreviewLocation = FirstBlockOriginForCentre(Anchor, FinalRot, SizeLocalCm, CellCm, Basis.Rotation)`;
  `PreviewRotation = Basis.Rotation * UserRot`; reach/box tests use the real rotated base-size box. For World
  alignment the rounded origin is an exact multiple of `CellCm`, so the server's `ComputeFirstBasis(Loc, Up,
  Identity, World, GridKind)` floor re-snap (`HandlePlaceBlock`, `Req.C == 0 && Align == World`) is the identity and
  client/server agree. For non-World alignments the server takes `Loc` verbatim (matches).
* **Server request** is unchanged in shape (`Loc = PreviewLocation`, `Rot = PreviewRotation.Rotator()`,
  `D/E/F = PreviewCell`, `C = TargetStructureId`). `HandlePlaceBlock` computes `LocalRot = S.Rotation^-1 * RotQ` and
  places at `Cell`, so the placed block's transform equals the ghost transform
  (`AExoStructureActor` instance `FTransform(LocalRot, CellLocalCm, Scale)` inside structure space).
* QA hooks (`Exo.UI.QAScript` `buildrot <yaw> <pitch> <roll>`, `ExoBuildSnapInfo`, `ExoBuildPlace`, HUD R/T/G/F/V keys)
  go through `RotateYaw/RotatePitch/RotateRoll` -> `ApplyRotationDelta` -> `RefreshPreview`; no changes needed there.

## 3. Vehicle placement (wheels / tracks) — `Stage 5.6` follow-up

Server rule (`ExoConstructionSubsystem.cpp::HandlePlaceBlock`, unchanged): vehicle parts are rejected as first block
(`Req.C == 0`); on an existing structure `LocalRot = S.Rotation^-1 * RotQ` must be upright (|pitch|,|roll| <= 1.5 deg,
yaw multiple of 90 deg) and at least one cell directly above the footprint (`Cell + (dx,dy,SizeCells.Z)`) must be
occupied in the same structure; the cell must be free.

Client (`RefreshPreview`, branch `Def->VehiclePart != EExoVehiclePart::None`):

* Aiming at **any** block (top / side / bottom face) of a structure picked by `FindMagneticBlockPick` mounts the
  wheel/track **under the aimed block** using the new pure helper
  `ExoGrid::VehicleMountCell(AimedBlockCell, AimedBlockSize, VehicleSizeCells, OutCell)`:
  `AimCentre = AimedBlockCell + (AimedBlockSize - 1) / 2` (integer, X/Y), `Out.XY = AimCentre.XY - (VehSize.XY - 1) / 2`,
  `Out.Z = AimedBlockCell.Z - VehSize.Z`. Examples (aimed 1x1x1 at (10,20,30)): wheel_1x1 -> (10,20,29), wheel_3x3 ->
  (9,19,27), wheel_5x5 -> (8,18,25), track_1x5 -> (8,20,29), track_2x9 -> (6,20,29), track_3x16 -> (3,19,29);
  small-grid wheel_3x3 (12x12x12 cells) -> aimed - (5,5,12).
* Rotation is forced upright: `PreviewRotation = S.Rotation` (`LocalRot = Identity`, pitch/roll = 0, yaw = 0 relative
  to the structure) - the rotate keys have no effect on vehicle parts.
* `Req` built by `ConfirmPlacement` for an existing structure: `C = TargetStructureId`, `D/E/F = PreviewCell`
  (mount cell), `Loc = CellToWorldCm(mount cell)`, `Rot = S.Rotation.Rotator()`, `A = S.GridKind` -> server sees
  `LocalRot = Identity` (upright), `IsCellFree(mount, base size)`, at least the aimed block cell directly above the
  footprint (`mount.Z + Size.Z == aimed.Z`, aimed centre cell inside the footprint column), same reach centre
  (`Origin + S.Rot*(CellLocal + Size*Cell/2)` = client `WorldCenter`), access/protection/cost checks as before.
* Invalid with reason «Колёса и гусеницы крепятся только под блоком постройки» / "Wheels and tracks attach only under a
  structure block" when no structure block is aimed (and `ConfirmPlacement` sends nothing, never a new-structure
  request); «Занято» / "Occupied" when the mount cell/footprint is occupied; «Слишком далеко» / "Too far" by reach.

## 4. Wheel ghost assembly (`ExoBuildComponent.cpp` `EnsureGhost`, `ApplyGhostMesh`, `UpdateGhostTransform`)

* New transient second mesh component `GhostMesh2` (`UStaticMeshComponent` on the ghost actor, attached to the ghost
  root, no collision).
* For `EExoBlockFamily::Wheel`: `GhostMesh` = suspension mount mesh (`Def.VehicleMountMeshPath`,
  `SM_Con_wheelsusp_*`, cell space, pivot at the cell min corner, scale 1) at `(PreviewLocation, PreviewRotation)`;
  `GhostMesh2` = wheel tire/rim/hub mesh (`Def.MeshCompletePath`, `SM_Con_wheel_*`, pivot at the wheel centre) at
  `PreviewLocation + PreviewRotation * (D/2, D/2, D/2)` (neutral pose, `D = VehicleSizeBlocks * 100 cm`, i.e.
  `D/2 = VehicleSizeBlocks * 50 cm`, scale 1) - identical to `AExoStructureActor::ComputeWheelTransform` at ride
  height 0 / no steer / no spin, composed with the same mount transform `AExoStructureActor` uses.
* Tracks and all other blocks: single `GhostMesh` as before (`SM_Con_track_*` is already the cell-space assembly).
* Both components share the ghost material state: survival -> orange/red `GhostMID`/`GhostInvalidMID` override on both,
  creative valid complete preview -> override removed on both (real PBR materials of mount + wheel).
* Fallback (assets missing): single engine cube `GhostMesh`, `GhostMesh2` hidden.

## 5. Selftests (`ExoGrid::SelfTests`, `ExoGridMath.cpp`; executed by `ExoSelfTest` -> "Stage 5 grid")

New checks (8):
1. 1x1x1 cube yaw/pitch/roll 90/180/270 about the cell centre keeps the exact visual centre (error < 1e-3); 4 yaw
   steps return to the original cell; the yaw-90 cell is the diagonal lattice neighbour.
2. 2x1x1 (solar panel / refiner) yaw 90: centre error <= half a cell per axis, cell re-derived.
3. 1x1x2 wind turbine pitched 90: centre error <= half a cell per axis.
4. 3x3 wheel block yaw 90: centre preserved exactly, cell (0,0,0) -> (3,0,0).
5. Centre-preserving cell works in structure-local axes on a yaw-90 rotated structure.
6. Centre-preserving free cell skips an occupied rounded cell and picks the nearest free neighbour (error <= half-cell
   diagonal); no blocker -> rounded cell.
7. First-block origin = centre - Rotation*(half size) on the lattice: 1x1x1 yaw/pitch/roll 90 exact anchor centre,
   2x1x1 yaw 90 within half a cell per axis, rotated basis lattice round-trips.
8. `VehicleMountCell`: wheel_1x1/3x3/5x5, track_1x5/2x9/3x16, small-grid wheel_3x3 12^3, multi-cell aimed blocks
   (2x3x1 with wheel_1x1 -> centre cell under the aimed footprint; 5x5x3 with wheel_3x3 -> centred, top face flush),
   invalid sizes rejected, aimed cell inside the footprint column directly above the mount cell.

Results: `Stage 5 grid selftests: 27 passed, 0 failed` (19 existing + 8 new). Full `ExoSelfTest`: 599 checks, 1 failure
remaining at the time of writing: `Stage 5.6 FPS cap: options Off/30/...` - belongs to another agent's graphics/FPS-cap
settings work, unrelated to the files touched here (no grid/rotation/build check fails).

## 6. Files touched

* `Source/ExoWorld/Construction/ExoGridMath.h` — declarations of the 5 pure helpers.
* `Source/ExoWorld/Construction/ExoGridMath.cpp` — implementations (~lines 979-1088) + selftests 20-22 (~lines 1400-1610).
* `Source/ExoWorld/Stage4/ExoBuildComponent.h` — `GhostMesh2` component pointer.
* `Source/ExoWorld/Stage4/ExoBuildComponent.cpp` — ghost assembly (EnsureGhost/ApplyGhostMesh/UpdateGhostTransform),
  centre-preserving RefreshPreview (structure snap, new-structure branch, vehicle branch, `PlaceCell` re-derivation),
  vehicle mount under aimed block.
* `Source/ExoWorld/Construction/ExoConstructionSubsystem.cpp` — NOT modified (server rule already accepts upright
  vehicle parts mounted under an occupied cell above the footprint; the client request now satisfies it).

## 7. Limitations / unverified at runtime

* Not verified in a live/windowed session (no windowed QA by instruction): ghost visuals, green/red tint on both wheel
  components, actual rotate keys / `buildui` flows, server acceptance logs (`VehPlace: rejected ...`) and placing a
  large track under a block in-game were reasoned from code + pure tests only.
* Lattice trade-off: keeping the origin/cell on the lattice means multi-cell blocks whose rotated half-extent is not a
  multiple of the cell (2x1x1 yaw 90, 1x1x2 pitch 90) land at the nearest lattice cell: up to half a cell per axis
  (0.707 cell diagonal) of centre error; 1x1x1 cubes and 3x3/5x5 wheels are exact. Arbitrary NudgeYaw 5 deg steps use
  the rounded centre-preserving cell (cell index can change at 45 deg boundaries).
* With the min-corner mesh pivot, a rotated multi-cell block's **server occupancy box** (base size, axis-aligned at the
  re-derived cell) is not identical to its rotated visual box; this is a pre-existing property of placed rotated
  multi-cell blocks (`BlockSizeCells` everywhere on the server) and was not changed. Ghost and placed block visuals
  match exactly; the client validity check now uses the same base footprint as the server.
* Wheel/track rotation is forced to structure yaw (LocalRot = Identity); user yaw steps are ignored for vehicle parts.
* Vehicle mount under multi-cell aimed blocks uses the aimed footprint's centre cell (integer); all cells of a large
  aimed block are not required to lie inside the vehicle footprint (server needs only one occupied cell above).
* Build-menu thumbnails / icons still show the tire-only mesh (`UI/ExoBlockPreviewSubsystem.cpp` uses `MeshCompletePath`);
  the vehicle gets a full suspension+wheel visual once in the world, so thumbnails were left unchanged.
* Fallback cube ghost (missing authored mesh assets) still ignores rotation on the placed block; not touched.
