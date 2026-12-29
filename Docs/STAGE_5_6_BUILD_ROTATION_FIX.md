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

## 8. Follow-up #2 — vehicle yaw rotation, seat-aligned default, centre-pivot transforms

User feedback: wheel/track projections looked rotated sideways ("across the vehicle") and could not be rotated on the
structure. Cause: the vehicle branch forced `PreviewRotation = S.Rotation` with `LocalRot = Identity` and ignored
`UserRot`; the actor and track physics assumed structure +X as the rolling/length axis; vehicles were rendered with a
min-corner pivot while their placement now pivots about the footprint centre.

### 8.1 Pure helpers (`Construction/ExoGridMath.h/.cpp`, ~lines 1086-1163)
* `NormalizeYawSteps(Steps)` -> 0..3 (positive modulo), `VehicleYawQuat(Steps)` = `FQuat(Up, Steps*90 deg)`.
* `YawStepsFromQuat(LocalRot)` — quarter-turn yaw of `FRotator(LocalRot).Yaw` (nearest 90 deg, pitch/roll ignored).
* `VehicleDefaultYawSteps(S)` — facing of the first **complete** `PilotSeat` block (same scan order as
  `ExoVeh::ComputeSeatFrameLocal`), projected to structure-local XY, rounded to quarter turns (+X->0, +Y->1, -X->2,
  -Y->3); no complete seat -> 0.
* `PivotAboutCentre(CellMinLocalCm, SizeLocalCm, Yaw)` — `FTransform(Yaw, CellMin + Half - Yaw*Half, 1)` with
  `Half = SizeLocalCm * 0.5`: maps a mesh point `p` (pivot at the min corner) to `C + Yaw*(p - Half)` in cell-local
  space, `C = CellMin + Half`; the cell box centre is fixed, Identity returns the old min-corner transform.
* `TransformTrackPartAroundCentre(Base, CellMin, SizeLocal, Yaw)` — `Pos' = C + Yaw*(Pos - C)`, `Rot' = Yaw*Rot`.
* `TrackRollerLocal(BaseX, CellCentre, CellMinZ, RideHeightCm, Yaw)` —
  `(Cx, Cy, CellMinZ - RH) + Yaw*(BaseX - Cx, 0, 0)`.

### 8.2 Build component (`Stage4/ExoBuildComponent.cpp`)
* Vehicle branch in `RefreshPreview` (~lines 895-930): `TotalYawSteps = (VehicleDefaultYawSteps(S) + YawStepsFromQuat(UserRot)) mod 4`,
  `LocalRotYaw = VehicleYawQuat(TotalYawSteps)`, `PreviewRotation = (S.Rotation * LocalRotYaw).Normalized`.
  Pitch/roll steps are ignored for vehicles (they stay upright); **yaw rotate keys now visibly turn the ghost in 90 deg
  steps** (same `RotateYaw/RotatePitch/RotateRoll`/`ApplyRotationDelta` path, `UserRot` drives the yaw steps;
  `ResetPreviewRotation` returns to the seat-aligned default). Mount cell via `VehicleMountCell` is unchanged
  (yaw-independent, base footprint, cell directly under the aimed block).
* `PreviewCentreWorld` (new member) = cell box centre for vehicles (`CellToWorld(mount) + S.Rotation*(SizeLocal*0.5)`,
  yaw-independent) and the visual centre for all other blocks; used by the ghost, reach check and placement sound.
* `UpdateGhostTransform` (~lines 417-460): for `Wheel`/`Track` families the ghost equals the built transform:
  `GhostMesh` (mount/housing/track assembly) at `PreviewCentreWorld - PreviewRotation*(SizeLocal*0.5)`, rotation
  `PreviewRotation`, scale 1 (= `PivotAboutCentre`, reduces to `PreviewLocation` at yaw 0); `GhostMesh2` (wheel
  tire/rim/hub) at `PreviewCentreWorld` with `PreviewRotation` (wheel centre = cell centre for the D x D x D block on
  both grids, only the axle turns with the yaw). Fallback cube ghost uses `PreviewCentreWorld` for vehicles.
* `ConfirmPlacement`: `Req.Rot = PreviewRotation.Rotator()` = `S.Rotation * LocalRotYaw`; `Req.C = structure id`,
  `Req.D/E/F = PreviewCell` (mount cell). Server `HandlePlaceBlock` existing-structure path keeps the cell from
  `Req.D/E/F`, computes `LocalRot = S.Rotation^-1 * RotQ = LocalRotYaw` and stores that yaw quat as `Block.LocalRot`;
  upright check accepts pitch/roll 0 with yaw multiple of 90 deg; mounted check uses the base footprint + aimed block
  above (unchanged). Server side needed no edits.

### 8.3 Actor (`Construction/ExoStructureActor.h/.cpp`)
* `FExoWheelInstance::LocalYaw`, `FExoTrackInstance::SizeLocalCm` + `LocalYaw` (set in `BuildWheelInstance` /
  `BuildTrackInstance` from `Block.LocalRot` via `VehicleYawQuat(YawStepsFromQuat(...))`).
* Static mount/housing ISM batch in `SyncFromStructure` (~lines 1149-1160): Wheel/Track families use
  `ExoGrid::PivotAboutCentre(CellLocalCm, SizeLocalCm, Yaw)` (scale = `MeshScaleForBlock`); other families unchanged.
* `ComputeWheelTransform(..., BlockYaw)` returns `BlockYaw * SteerQ * SpinQ` at the same wheel centre
  (`CellLocal + (R, R, R - ride*100 + travel)`); at yaw 0 identical to before.
* Tracks: every sub-part (pads, rollers, sprocket, idler) is computed in the base min-corner track frame as before and
  wrapped with `ExoGrid::TransformTrackPartAroundCentre(..., CellLocalCm, SizeLocalCm=(LengthCm, WidthCm, 100), LocalYaw)`
  in both `BuildTrackInstance` (initial instances) and `UpdateVehicleDynamicTransforms` (runtime animation), so the whole
  belt loop rotates rigidly about the cell footprint centre with the block yaw.

### 8.4 Physics (`Construction/ExoVehiclePhysics.cpp`, ~lines 674-684)
* Track roller contact points: `G.RollerLocal[k] = ExoGrid::TrackRollerLocal(X, G.CellCenterLocal, G.CellMinLocal.Z, RH, BlockYaw)`
  with `BlockYaw` from `B.LocalRot` — the along-length offsets (75% of belt length around the cell centre) now lie
  along the block's yawed length axis; wheels are circles whose contact is the cell centre (unchanged, yaw-independent).
  Everything else (seat frame, front/lateral, differential) unchanged.

### 8.5 Selftests
Grid (`ExoGrid::SelfTests` 23a-23e, grid suite 32 passed / 0 failed): yaw steps <-> quaternion, `YawStepsFromQuat`
nearest-quarter rounding and pitch/roll ignore; `VehicleDefaultYawSteps` 0/90/180/270 -> 0/1/2/3, incomplete seats
ignored, first complete seat wins, no seat -> 0; `PivotAboutCentre` fixed centre + identity + yaw 0..3, track sub-part
helper; `TrackRollerLocal` yaw 0/90/180/270; `VehicleMountCell` yaw-independent.
Vehicle physics (`ExoVeh::SelfTests`, 2 new): track at 90 deg yaw (seat facing +Y) samples ground contact along
structure Y through the cell centre (`x = 250` constant, `y = 50 +/- 187.5`); 1x1 wheel at 90 deg yaw keeps its contact
ray at the cell centre (50, 50); default yaw from seat = 1 in both.
Full `ExoSelfTest`: 621 checks, 0 failures. Editor build: Succeeded. No windowed QA.

### 8.6 Limitations
* Occupancy box of a yawed wheel/track stays the unrotated base footprint at the mount cell (server
  `BlockSizeCells`, pre-existing convention for multi-cell rotated blocks); a 90 deg-yawed track's visual belt loop
  extends along structure Y from the cell box centre while its occupied cells remain the base X-length footprint.
* Vehicle yaw is quantized to 0/90/180/270 deg (pitch/roll steps ignored, `NudgeYaw` only snaps at 45 deg boundaries).
* The default seat-aligned yaw is computed when the ghost refreshes: if the player rotates/moves the pilot seat after
  placing wheels/tracks, already placed parts keep their stored `LocalRot` (no automatic re-orientation).
* Wheel/track physics inertia / mass box still use the unrotated base footprint (cell centre unchanged; fine for cubes,
  approximation for yawed track boxes).
* Build-menu thumbnails unchanged (icons show the base orientation).
