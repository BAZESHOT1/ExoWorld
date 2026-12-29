# Stage 5.4 — Build snapping rework + Ctrl+wheel projection distance (Agent BUILDSNAP)

User requests:
* **#2** «Улучши строительство — сейчас не очень удобно ставить блоки друг на друга, они не всегда и не во всех гранях магнитятся между собой — исправь это».
* **#4 (placement part)** «Добавь возможность зажатием ctrl и вращением колеса мыши отдалить или приблизить проекцию строительства блока, а так же поставить блок над землей если игрок явно не направляет поверхность в сторону земли».

All changes are client-side (`UExoBuildComponent` + pure math in `ExoGrid`). The `FExoConRequest{PlaceBlock}`
contract is unchanged: `Key = block id`, `A = grid kind`, `B = align mode`, `Loc = world origin (min corner)`,
`Rot = world rotation`, `C = target structure id (0 = new structure)`, `D/E/F = target cell` — exactly what
`HandlePlaceBlock` already consumes (`Req.C != 0` → adds to `S` at cell `(D,E,F)` with `LocalRot = S.Rotation⁻¹ * Rot`;
`Req.C == 0` → creates a new structure at `Loc` with rotation `Rot`). No server changes were needed.

---

## A. Magnetic snapping to all faces of existing blocks (#2)

### What was wrong before

`RefreshPreview()` used `UExoConstructionSubsystem::TraceBlock()` (ray vs cell boxes) and then
`ExoGrid::SnapPreviewToStructureMode()`, which derived the face from the hit point offset inside the aimed block
(`EstimateBlockFaceNormalLocal`: dominant axis of the normalised offset). Problems:

* the world trace (`ECC_WorldStatic`, 700 cm) competed with the block trace: if terrain (or the frame/ISM collision)
  was hit 2 cm earlier than the cell box, the preview silently fell back to terrain placement — no magnetism;
* a crosshair that missed the block box by a few cm hit nothing → terrain/ghost 400 cm ahead instead of the face;
* at edges/corners the dominant-offset normal tie-break could pick a side face when aiming at the top face near an edge
  (block placed beside instead of on top);
* no notion of the ray direction or of the actual hit face; `AutoFace` fell back to Center/Edge/Corner candidates
  of the *same* face only.

### New algorithm (`Construction/ExoGridMath.h/.cpp`, pure + selftested)

1. **`ExoGrid::FindMagneticBlockPick(Structures, RayOrigin, RayDir, MaxDist, Tolerance, OutPick)`**
   scans **every block of every structure** as a cell box in the structure's local lattice (`OriginCm + Rotation`,
   Big 1 m or Small 0.25 m cells, any footprint size — 2×1×1 machines, 1×1×2 wind turbine, stairs, frames, …).
   * The ray is transformed into the structure's local space, so any lattice rotation (45° yaw, arbitrary first basis)
     is handled exactly like an axis-aligned one.
   * **Hit**: ray vs box slab clip → nearest entry point, `bHit = true`, `Miss = 0`, outward normal = entry face.
     Hits always win over near misses; ties break on distance along the ray.
   * **Near miss (magnetic assist)**: when the ray intersects no box, the closest approach between the ray and each box
     is computed (alternating projection ray↔box, 16 iterations, box clipped to `[0, MaxDist]`). If the distance is
     `<= ExoGrid::MagneticToleranceCm` (**30 cm**, inside the requested 25–45 cm window) the box is a candidate with
     `bHit = false`, `Miss = distance`, normal = box face nearest to the closest point. Candidates rank by `Miss`, then
     by distance along the ray.
   * Range: `GBlockAimRangeCm = 1000 cm` (mirrors the server reach `900 + half diagonal + 100 cm`).
   * Output carries the world hit point/normal **and** the structure-local hit point / normal / ray direction.

2. **`ExoGrid::SnapMagneticFace(S, AimedBlockIndex, Pick, SizeCells, bHorizontalSnap, SnapMode, OutCell, OutSnapKind, OutFaceAxis, OutFaceSign)`**
   * Considers the **6 faces of the aimed block's cell box** in structure-local axes: top `+Z`, bottom `−Z`, `±X`, `±Y`.
     Each face is scored `2·(N·LocalHitNormal) + (−LocalDir)·N` → the face that was actually hit wins; the ray
     direction breaks ties.
   * **`bHorizontalSnap` (V key)** keeps the old behaviour: only the top (`+Z` local) face is considered, so aiming at a
     side/bottom face still stacks on top.
   * **Adjacent cell**: the face-axis min corner is flush against the aimed block (`Base + AimedSize` for positive
     normals, `Base − GhostSize` for negative ones). Tangential axes:
     * `FaceAligned`: min-aligned to the aimed block when the ghost is at least as large as the aimed block on that
       axis; when the ghost is **smaller** than a multi-cell face it aligns to the cell under the hit point (a 1×1
       ghost aimed at the right half of a 2×1 refiner lands at `(1,0,1)`, left half at `(0,0,1)`);
     * `Center` / `Edge` / `Corner`: same semantics as the old snap modes, computed on the chosen face.
   * **Cap preference**: if the hit lands within `ExoGrid::CapFacePreferenceCm` (**14 cm**) of the top face while
     looking down (`LocalDir.Z < -0.1`) and the top-face candidate is free → the top face is used even if the ray
     entered through a side face (aiming near the top edge stacks on top). Symmetric for the bottom face while looking
     up (`LocalDir.Z > 0.1`) — aiming under a ceiling/overhang while looking up places below it.
   * **Snap modes** (H key): `AutoFace` probes FaceAligned → Center → Edge → Corner on the chosen face and takes the
     first free candidate; if all overlap it returns the FaceAligned cell (occupied) so the preview shows red
     «Занято / Occupied». It never jumps to an unrelated face. `Face`, `Center`, `Edge`, `Corner` force that
     candidate. `Free` still uses the legacy lattice projection.
   * Face / kind / axis / sign are returned for logging and QA.

3. **Preview** (`UExoBuildComponent::RefreshPreview`)
   * World trace length is now `max(1000, ProjectionDistance + 1)` cm.
   * Block pick is used when the pick is a real hit at least as near as the world hit (`+2 cm`), or a near miss whose
     closest approach is not clearly behind the world hit along the ray (`+10 cm`). This makes the face snap win over
     terrain in every reasonable configuration (block standing on/in terrain, frame blocks, rotated lattices, …).
   * **Ghost transform**: `PreviewLocation = S.CellToWorldCm(cell)`, `PreviewRotation = S.Rotation * UserRot`
     (R/T/Y/Z/Shift+Z rotate the block locally inside the lattice, unchanged), `TargetStructureId = S.Id`,
     `PreviewCell = cell`, `PreviewGridKind = S.GridKind` → the place request is the existing
     `C = structure, D/E/F = cell, Loc/Rot = world transform` contract.
   * **Rotated footprint**: `ExoGrid::RotatedFootprintSize(BaseSize, UserRot)` swaps/inflates the lattice footprint for
     local rotations near a multiple of 90° (2×1 → 1×2 at 90° yaw; a 5° nudge of a 1×1 stays 1×1). The inflated
     footprint is validated with `S.IsCellFree(cell, size)`; arbitrary tilts keep the unrotated footprint because the
     server validates occupancy with the unrotated footprint. A rotated 2×1 ghost that collides falls back through
     Center/Edge/Corner (AutoFace) to a free shifted cell or stays red.
   * Reach check now mirrors the server formula: `CenterDist <= 900 + halfDiagonal(SizeCells) + 100 cm`
     (`BuildReachLimit`, mirrors `GConBlockOpReachCm`/`GConReachSlackCm`).
   * Preview log line extended (same `Con: preview` prefix):
     `Con: preview block='…' target=… cell=(x,y,z) snap=… face=… grid=… valid=… air=… dist=… reason='…' loc=(…) rot=(…)`.
     `face`: `0=−X, 1=+X, 2=−Y, 3=+Y, 4=−Z, 5=+Z`, `-1` = not a structure-face snap. `dist` = projection distance (cm).

---

## B. Ctrl + mouse wheel projection distance + air placement (#4a)

### State & API (`Stage4/ExoBuildComponent.h`)

| Member | Value / behaviour |
|---|---|
| `ProjectionDistanceCm` | default **600 cm**, clamped **150…3000 cm** |
| `GetProjectionDistanceCm()` | current distance (cm) |
| `AdjustProjectionDistance(float WheelDelta)` | steps **±50 cm per wheel notch** (`+` = farther; raw 120-based wheel deltas are normalised, `|delta| >= 60` → `/120`), clamps, logs `Con: projection distance %.0f cm (was %.0f, wheel %.2f).`, refreshes the preview |
| `SetProjectionDistanceCm(float)` | QA/console setter (clamped, same log/refresh) |
| `IsAirProjectionActive()` | `bBuildMode && bHasPreview && bPreviewAir` |
| `IsPreviewAirProjection()`, `GetPreviewSnapKind()`, `GetPreviewFaceAxis()`, `GetPreviewFaceSign()` | preview introspection for HUD/QA |
| `SnapKindAir = 20` | `snap=` value logged for air projections |

Pure math (selftested): `ExoGrid::AdjustProjectionDistanceCm`, `ShouldUseAirProjection`, `AirProjectionTarget`,
`SnapPointToLattice` (`Constants`: `MinProjectionDistanceCm = 150`, `MaxProjectionDistanceCm = 3000`,
`DefaultProjectionDistanceCm = 600`, `ProjectionWheelStepCm = 50`, `GroundAimPitchDeg = -10`).

### Ctrl + wheel (UI branch)

`UI/ExoUISubsystem.cpp::OnMouseWheel(Delta)` (minimal change, UI-BASE's surrounding code untouched):

```cpp
if (UExoBuildComponent* Build = PC->GetBuildSystem())
{
    const bool bCtrlDown = PC->IsInputKeyDown(EKeys::LeftControl) || PC->IsInputKeyDown(EKeys::RightControl);
    if (bCtrlDown && Build->IsInBuildMode() && !IsGameplayInputBlocked())
    {
        Build->AdjustProjectionDistance(Delta);
        return; // never switches the hotbar
    }
}
// unchanged: wheel without Ctrl cycles the hotbar
```

> **Known integration gap (outside BUILDSNAP ownership):** in the current build the real OS mouse wheel in gameplay is
> also bound directly in `Character/ExoPlayerController.cpp` (`HandleUIHotbarPrev/Next`, lines 1854–1870) which calls
> `PreviewSelectHotbar()` **without** checking Ctrl or `UExoUISubsystem::OnMouseWheel`. `Character/` is owned by
> another agent, so BUILDSNAP did not edit it. For Ctrl+wheel to reach the build component with *real* wheel events the
> integrator has to either route the wheel through `UExoUISubsystem::OnMouseWheel` (removing/guarding the controller's
> `MouseScrollUp/Down` bindings) or add
> `if (IsInputKeyDown(EKeys::LeftControl) && Build && Build->IsInBuildMode() && !Build->... ) { Build->AdjustProjectionDistance(Wheel); return; }`
> to both handlers. Until then real Ctrl+wheel changes the hotbar slot (not the projection distance); the QA console
> hooks below drive the same `AdjustProjectionDistance`/`SetProjectionDistanceCm` code path.

### Placement decision (`RefreshPreview`, no structure snap)

Let `GroundDist` = distance to the `ECC_WorldStatic` hit (traced up to `max(1000, ProjDist + 1)` cm), `Pitch` = view pitch
(negative = looking down), `Proj` = `ProjectionDistanceCm`.

```
bGroundInRange = bWorldHit && GroundDist <= Proj + 0.5
UseAir = ShouldUseAirProjection(Pitch, GroundDist, Proj, bGroundInRange)
       = !bGroundInRange || Pitch > -10°
```

* **Surface placement (old behaviour)** — view pitch **≤ −10°** *and* the ground hit lies **within the projection
  distance**: `ComputeFirstBasis(GroundHit, GroundNormal, ViewQ, EffectiveAlign, GridKind)` exactly as before
  (Surface / World / Free / Structure→World, horizontal snap → World). Increasing the projection distance until it
  reaches the ground therefore lands the ghost on the terrain.
* **Air projection** — aiming horizontally/upward (`Pitch > −10°`), ground hit farther than the projection distance, or
  no hit:
  * `AirPoint = AirProjectionTarget(ViewLoc, Dir, ProjectionDistanceCm)` = camera + viewDir × distance (clamped);
  * basis = `ComputeFirstBasis(AirPoint, Up, ViewQ, EffectiveAlign, GridKind)` (World → identity axes; Surface/Free →
    player-yaw lattice; `Structure` without target → World; horizontal snap V → World), then
    `Origin = SnapPointToLattice(AirPoint, Basis, GridKind)` → the ghost sits in the grid cell (1 m or 0.25 m step)
    containing the projected point, with `PreviewRotation = Basis.Rotation * UserRot`;
  * `PreviewSnapKind = SnapKindAir (20)`, `bPreviewAir = true`, `TargetStructureId = 0` → LMB sends a normal
    `PlaceBlock` with `C = 0, Loc = PreviewLocation, Rot = PreviewRotation, A = GridKind, B = AlignMode` → the server
    creates a new structure there (and BACKEND's dynamics may let an unsupported structure fall if it is not grounded);
  * validity: red «Слишком далеко / Too far» when the ghost centre exceeds the server reach formula; red
    «Занято / Occupied» when the ghost box overlaps any structure block; red «Мешает рельеф / Terrain in the way» when
    the world ray hits something before the projection point or the ghost box bottom is below the terrain height field
    at its centre. Otherwise valid (orange ghost) even with nothing underneath it.
* Ghost visuals/materials are unchanged (orange translucent valid, red invalid).
* `IsAirProjectionActive()` exposes the state; the preview log carries `air=1` and `dist=<cm>`.

### QA console hooks (registered in `Stage4/ExoBuildComponent.cpp`)

| Command | Effect |
|---|---|
| `ExoBuildDist [cm]` | no arg: logs projection distance + preview state; with arg: `SetProjectionDistanceCm(cm)` then logs |
| `ExoBuildSnapInfo` | logs the current preview: block, target structure, cell, snap kind, face axis/sign, grid, valid, air, projection, loc, reason |
| `ExoBuildPlace` | logs the preview and calls `ConfirmPlacement()` (same code path as LMB in build mode) |

---

## C. Self-tests (`Tests/ExoSelfTestCommandlet.cpp`, block «Stage 5.4 build snapping + air projection (Agent BUILDSNAP)»)

12 checks appended at the very end of the commandlet (unique block, nothing else touched):

1. 6-face snap on a 1×1×1 block in a world-aligned lattice (top, bottom, ±X, ±Y → cell = face normal, free, correct face axis/sign).
2. 6 structure-local faces on a **45° yawed** lattice + ghost min corner = `CellToWorldCm` + top stacking cell `(0,0,1)` exactly one cell above in the rotated lattice.
3. Small grid (25 cm) 30°-yawed lattice on all 6 faces.
4. Multi-cell footprints: 2×1×1 refiner — 2×1×1 ghost above → `(0,0,1)`; 1×1 ghost over the aimed half (right `(1,0,1)`, left `(0,0,1)`), bottom `(1,0,-1)`, side `(1,1,0)`; 2×1×1 ghost beside a 1×1 block → `(1,0,0)`.
5. Magnetic assist: ray 25 cm above the top face → near miss (25 cm ≤ 30 cm tolerance), normal +Z, snaps to `(0,0,1)`; 45 cm → nothing; a real hit on another block beats a near miss.
6. Cap preference: side hit 10 cm below the top edge while looking down → top `(0,0,1)`; mid-height → side `(1,0,0)`; side hit 10 cm above the bottom edge while looking up → bottom `(0,0,-1)`.
7. Horizontal snap (V) forces the top face from side and bottom hits; `RotatedFootprintSize` (2×1 → 1×2 at 90°, unchanged at 180°/45°, 1×1 at 5°); occupied rotated footprint rejected → FaceAligned reported as Occupied; AutoFace Edge slides a 2×1 ghost to a free cell; rotated 1×2 ghost blocked above → Occupied while the unrotated 2×1 fits.
8. Projection distance math: 50 cm/notch, raw 120/240 wheel deltas, clamps at 150/3000, default 600.
9. Surface vs air decision table (pitch / ground distance / projection distance / hit).
10. Air target = origin + dir × distance (clamped 3000), snapped to the lattice min corner (1 m world, 25 cm small, yaw-90 axes).
11. End-to-end: −20° view with ground at 497 cm → surface at projection 600 (origin `(400,0,0)`, +Z up) and air at projection 300 (origin `(200,0,0)`).
12. Build component constants / `SnapKindAir` exposed.

---

## D. Verification (build, selftest, in-game QA)

### Build

`powershell -File Scripts/build.ps1 -Target Editor` → **Result: Succeeded** (`ExoWorldEditor Win64 Development`, binary `Binaries/Win64/UnrealEditor-ExoWorld.dll` built 15:31 after the last source edit; other agents' concurrent edits were green at that moment).

### Self-test

* After the BUILDSNAP changes: `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`
  → **`=== Self-test finished: 450 checks, 0 failures ===`** (includes the 12 new BUILDSNAP checks).
* Final re-run at 15:32 after other agents added more tests: **467 checks, 11 failures — all 11 are RIVERS' checks**
  (`Stage 5.2 rivers: …` ×1 and `Stage 5.4 rivers: …` ×10, another agent's in-progress work); **all 12 BUILDSNAP checks PASS**
  (filter `Stage 5.4 build snap|Stage 5.4 air projection|Stage 5.4 build component` → 12 PASS / 0 FAIL).
* Log: `%TEMP%\selftest_buildsnap.log`.

### In-game QA (windowed 1920×1080, `-game`, `SkipMenu=1`, `Quality=Medium`, `SaveSlot=QA54BuildSnap&ResetSave=1`)

Launch:

```
UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?SaveSlot=QA54BuildSnap&ResetSave=1&SkipMenu=1&Quality=Medium"
  -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=Saved/Logs/qa54_build_snap.log
  -ExecCmds="Exo.UI.QAScript 'wait 8; exec ExoConBuild wood_block; wait 6; exec ExoBuildSnapInfo; wait 61; exec ExoBuildDist 800; wait 12; exec ExoBuildDist 1200; wait 12; exec ExoBuildDist 500; wait 13; exec ExoBuildSnapInfo; wait 4; mark end'"
```

Driver: `Scripts/stage54/qa_build_snap.py <pid> Saved/QA/stage54 Saved/Logs/qa54_build_snap.log Docs/Screenshots`
(real OS mouse look via `mouse_event` relative moves + real LMB clicks for every placement, focus-verified; QAScript
`exec` steps run the `ExoBuildDist` / `ExoBuildSnapInfo` console hooks at fixed offsets; the driver reacts to the game
log). QA report: `Saved/QA/stage54/qa_report.txt`.

Evidence from `Saved/Logs/qa54_build_snap.log` (UTF-8 shown; the raw log is CP1251):

```
world ready -> Gameplay (skip menu).
Con: preview block='wood_block' target=0 cell=(0,0,0) snap=20 face=-1 grid=0 valid=1 air=1 dist=600 ... loc=(-39739,19658,2000)   <- build mode entered, looking horizontally: air projection
Con: preview ... valid=0 air=1 dist=600 reason='Мешает рельеф' loc=(-39739,19658,1900)                                             <- ghost cell would be inside the rising slope -> red
Con: preview ... target=0 ... valid=1 air=0 dist=600 loc=(-39795,19577,1884) rot=(P12,Y42,R-8)                                   <- aimed down (pitch <= -10 deg, ground within 600 cm): surface landing (sloped lattice)
real LMB -> Con: PlaceBlock created structure=1 'wood_block' grid=0 align=0 owner=256 at (-39795,19577,1884) ...
Con: preview ... target=1 cell=(-1,0,0) snap=0 face=0 grid=0 valid=1 air=0 ...                                                  <- crosshair on the front face of the new block -> front face cell
Con: preview ... target=1 cell=(0,0,1) snap=0 face=5 grid=0 valid=1 ...                                                          <- looked up slightly: TOP face (face=5 = +Z), cell = below + (0,0,1)
real LMB -> Con: PlaceBlock structure=1 + 'wood_block' block=1 cell=(0,0,1) blocks=2 (player 256).
Con: preview ... target=1 cell=(0,0,2) snap=0 face=5 grid=0 valid=1 ...
real LMB -> Con: PlaceBlock structure=1 + 'wood_block' block=2 cell=(0,0,2) blocks=3 (player 256).
Con: preview ... target=1 cell=(-1,0,2) snap=0 face=0 grid=0 valid=1 ...                                                         <- front face of the top block -> cell (-1,0,2)
real LMB -> Con: PlaceBlock structure=1 + 'wood_block' block=3 cell=(-1,0,2) blocks=4 (player 256).
Con: preview ... target=0 cell=(0,0,0) snap=20 face=-1 grid=0 valid=1 air=1 dist=600 loc=(-39810,19587,2400) rot=(P0,Y45,R-0)     <- looking up: air projection along the view ray
Con: projection distance 800 cm (was 600, set).
Con: preview ... valid=1 air=1 dist=800 loc=(-39669,19728,2500)                                                                  <- far projection (8 m), valid
Con: projection distance 1200 cm (was 800, set).
Con: preview ... valid=0 air=1 dist=1200 reason='Слишком далеко' loc=(-39457,19940,2700)                                         <- beyond the server reach -> red "Too far"
Con: projection distance 500 cm (was 1200, set).
Con: preview ... valid=1 air=1 dist=500 loc=(-39881,19516,2300) rot=(P0,Y45,R-0)                                                 <- closer projection, floating cell 4+ m above the ground block
real LMB -> Con: PlaceBlock created structure=2 'wood_block' grid=0 align=0 owner=256 at (-39881,19516,2300) rot=(P0,Y45,R-0) frameCost=1.
Con: preview ... target=2 cell=(0,0,-1) snap=0 face=4 grid=0 valid=1 air=0 ...                                                   <- after placing in the air the preview snaps to the BOTTOM face (face=4 = -Z) of the new floating block
ExoBuildSnapInfo: build=1 block='wood_block' projection=600 cm air=0 target=1 cell=(-1,0,0) snap=0 faceAxis=0 faceSign=-1 grid=0 valid=1 ...
```

Summary of the run (`Saved/QA/stage54/qa_report.txt`):

| Check | Result |
|---|---|
| build mode on (`ExoConBuild wood_block`) | ✅ |
| ground block at surface (0,0,0) → `PlaceBlock created structure=1` | ✅ `(-39795,19577,1884)` |
| stack #2 on top face → cell `(0,0,1)` (+ `face=5`, `snap=0`) | ✅ `block=1 blocks=2` |
| stack #3 on top face → cell `(0,0,2)` | ✅ `block=2 blocks=3` |
| side face of the top block → cell `(-1,0,2)` (+ `face=0`) | ✅ `block=3 blocks=4` |
| air projection at 600 cm (`air=1 snap=20`) | ✅ |
| projection distance 800 cm → `air=1 dist=800 valid=1` | ✅ |
| projection distance 1200 cm → `valid=0 reason='Слишком далеко'` (beyond server reach) | ✅ |
| projection distance 500 cm → `air=1 dist=500 valid=1` | ✅ |
| place in the air (no ground contact) → `PlaceBlock created structure=2` at z=2300 (ground block z=1884, +416 cm) | ✅ |
| ghost after air placement snaps to the bottom face of the floating block (`target=2 cell=(0,0,-1) face=4`) | ✅ |
| **real Ctrl + wheel (2 notches up with Ctrl held, `mouse_event(0x0800)`)** | ❌ **does not change the projection distance** — see the integration gap above: `AExoPlayerController::HandleUIHotbarPrev/Next` binds `MouseScrollUp/Down` directly and bypasses `UExoUISubsystem::OnMouseWheel` (which also has no callers in the current Character code). The distance changes were driven through `exec ExoBuildDist <cm>` → the same `SetProjectionDistanceCm` → `RefreshPreview` path that `AdjustProjectionDistance` (the OnMouseWheel branch) uses. |

Screenshots (`Docs/Screenshots/`, 1936×1119 PrintWindow captures; intermediates in `Saved/QA/stage54/`):

| File | What it shows |
|---|---|
| `stage54_build_snap_stack3.png` | 3 stacked frame blocks of structure #1 (cells 0,0,0 / 0,0,1 / 0,0,2) with the build panel: «Цель: Постройка #1», «Можно установить», «Дистанция 6.0 м · Поверхность · Ctrl+колесо» (the HUD row added by UI-BASE reads `GetProjectionDistanceCm`/`IsAirProjectionActive`) |
| `stage54_build_snap_side.png` | the 4th block attached to the front side face (cell -1,0,2) of the stack, ghost still snapped to the structure |
| `stage54_build_projection_far.png` | air projection at 8.0 m: panel shows «Дистанция 8.0 м · Воздух · Ctrl+колесо», «Цель: Новая постройка», ghost floating high in the tree line above the ground stack |
| `stage54_build_air_block.png` | after placing the floating block: panel shows «Дистанция 5.0 м · Поверхность», «Цель: Постройка #2», ghost now snapped to the new air block (bottom face) |
| `00_build_enter.png` … `10_air_placed.png` (`Saved/QA/stage54/`) | the step-by-step sequence (build enter, real Ctrl+wheel probe, ground preview, stack3 preview, side preview, air 600 / 800 / 1200 / 500 previews, air placed) |

Honest notes:
* Every **placement** in the run (ground, two top stacks, side face, air block) was done with a **real LMB click** after
  real mouse-look aiming; the **distance changes** were done through the QAScript `exec ExoBuildDist` hook because real
  Ctrl+wheel does not reach the build component in the current input wiring (the fix is a 2-line guard in
  `Character/ExoPlayerController.cpp::HandleUIHotbarPrev/Next`, outside BUILDSNAP ownership).
* The QA blocks are frames (Progress 0), so placed blocks and the orange ghost share the frame look in the screenshots;
  cells/faces/validity are proven by the log lines above.

---

## Files changed

| File | Change |
|---|---|
| `Source/ExoWorld/Construction/ExoGridMath.h/.cpp` | new pure helpers: `FindMagneticBlockPick`, `SnapMagneticFace`, `RotatedFootprintSize`, `AdjustProjectionDistanceCm`, `ShouldUseAirProjection`, `AirProjectionTarget`, `SnapPointToLattice`, Stage 5.4 constants |
| `Source/ExoWorld/Stage4/ExoBuildComponent.h/.cpp` | projection distance state/API, magnetic structure snap + cap preference + rotated footprint + server-mirrored reach, surface-vs-air placement, extended preview log (`air=`, `dist=`, `face=`), QA console commands |
| `Source/ExoWorld/UI/ExoUISubsystem.cpp` | `OnMouseWheel`: Ctrl + wheel in build mode → `AdjustProjectionDistance(Delta)` and return (hotbar wheel unchanged without Ctrl) |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | `#include`s + appended Stage 5.4 BUILDSNAP block (12 checks) at the end of the commandlet |
| `STAGE_5_4_BUILDING.md` | this document |

Not touched: `ExoConstructionSubsystem`, persistence, structure actor, `ExoStructure.*`, Water, Trees, Character,
block registry, `SExoHud`/`SExoBasePanel`/`ExoUISubsystem.h` (other than the `OnMouseWheel` branch).

## Limitations

* **Real Ctrl+wheel input** needs the `AExoPlayerController::HandleUIHotbarPrev/Next` guard described above
  (`Character/ExoPlayerController.cpp`, not owned by BUILDSNAP).
* **Placement reach** is bounded by the server (`HandlePlaceBlock`: centre ≤ 900 cm + half block diagonal + 100 cm).
  The projection distance goes up to 3000 cm, but a ghost farther than that reach shows red «Слишком далеко / Too far»
  (client mirrors the server formula; no silent failures). At the default 600 cm an air block is within reach.
* **Air blocks are created as new structures with `C = 0`**; the server then applies its own dynamic-structure rules
  (Stage 5.4): an unsupported block may start falling (BACKEND). Air projection never attaches to a structure it does
  not touch.
* **Arbitrary (non-90°-multiple) preview tilts** keep the unrotated lattice footprint (server occupancy semantics);
  only rotations near multiples of 90° swap/inflate the footprint.
* **Magnetic tolerance 30 cm** means aiming at terrain within 30 cm of an existing block snaps to that block's side
  face instead of placing a new structure on the ground (closest-approach rule; ground hits clearly in front of the
  block along the ray are not magnetised).
* The **cap preference** only applies to the top/bottom (local `±Z`) faces and only when the candidate is free.
* The old `EstimateBlockFaceNormal*` / `SnapPreviewToStructureMode` functions remain (still used for `Free` snap mode
  and their existing selftests).
