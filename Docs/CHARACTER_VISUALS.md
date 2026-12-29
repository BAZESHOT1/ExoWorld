# Character visuals — third-person Survival Character, procedural crouch, first-person Survival-Character arm + held item

Stage 5.1 → **Stage 5.2** (Agent CHAR). Code: `Source/ExoWorld/Character/ExoCharacterVisuals.h/.cpp`
(`UExoRemoteBodyComponent`, `UExoFpArmComponent`, `UExoCharacterVisuals`, QA hooks), targeted edits in
`Character/ExoPlayerCharacter.h/.cpp` (constructor subobjects `RemoteBodySkeletal` / `FpArmSkeletal`, `BeginPlay`
init, `ApplyToolMeshForMode`, `UpdateToolVisual`, one `UpdateRemoteBody` call in `Tick`, `friend class
UExoCharacterVisuals`). Helper scripts: `Scripts/character/*` (QA driver, mesh generator, Stage 5.1 import scripts).

> **Stage 5.2 replaces the Stage 5.1 KinemIQ mannequin remote body and the static-mesh first-person hand.** The old
> KinemIQ assets stay on disk under `Content/Characters/KinemIQ/` (unused; no code references them anymore) and the
> Stage 5.1 generated item meshes / drills / materials under `Content/Characters/Items|Materials` and
> `Content/Construction/Meshes/SM_Tool_Drill_1..4` are still used as held items.

---

## 1. Third-person remote body — user-supplied Survival Character

### 1.1 Asset (user-provided, not modified)

| | |
|---|---|
| Asset | **Survival Character** by Arberry (Fab pack dropped into the project by the user at `Content/Survival_Character/`, gitignored — read-only for this work) |
| Mesh used | `/Game/Survival_Character/Meshes/SK_Survival_Character` (skeleton `SKEL_Survival_Character`, 161 bones; 1.87 m tall, bounds origin (0.1, −3.2, 93.3) extent (56.1, 31.4, 93.8) **in cm**; 11 authored PBR material slots: Body1, EyeBrows, EyeLeash, Eye1, Hair, Hair_Cap1, Gloves1, Jacket1, Jeans1, Shoes1, Backpack1; physics asset set) |
| Reference pose | **A-pose** (not a T-pose): arms hanging down-forward. Facing **+Y**, right arm on −X (`hand_r` at (−47.8, 15.7, 104.5) cm, forearm dir (−0.47, 0.65, −0.60)). These numbers are read from the reference skeleton at runtime (`CacheRefPose`), nothing is hard-coded. |
| Clips used | `/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/` — `MM_Idle` (7.567 s), `MM_Walk_InPlace` (2.733 s), `MM_Run_Fwd` (1.900 s), `MM_Jump` (0.867 s), `MM_Fall_Loop` (3.000 s), `MM_Land` (0.867 s). All are already bound to `SKEL_Survival_Character`. |
| Not used | `MM_Walk_Fwd`, `MM_T_Pose`, Quinn `MF_*`, BlendSpaces, AnimBlueprints, the Demo maps/meshes. |

Component setup (`InitRemoteBody`): `RemoteBodySkeletal` is a `UExoRemoteBodyComponent` (subclass of
`USkeletalMeshComponent`, default subobject on the capsule, so it exists on host and clients). `SetSkeletalMesh(SK_Survival_Character)`,
`AnimationSingleNode`, collision/nav/decals off, casts shadows, relative rotation **yaw −90°** (mesh +Y → pawn forward +X),
scale **1.0** (cm mesh), relative Z = `−Capsule->GetScaledCapsuleHalfHeight()` every frame (feet on the capsule bottom;
follows the smoothed crouch capsule). Materials are the authored pack materials — no overrides. The old cylinder
`RemoteBodyMesh` remains only as a fallback and is hidden whenever the skeletal mesh loaded.

Visibility: rendered when `!IsLocallyControlled()` (other players' pawns on host and clients). Owner hidden unless the QA
cvar `Exo.Char.ShowRemoteBody 1`.

### 1.2 Clip selection (`UpdateRemoteBodyAnimation`, every Tick)

| State (priority order) | Condition | Clip | Play rate (1/s) | Loop |
|---|---|---|---|---|
| Swimming | `IsSwimming()` | `MM_Fall_Loop` | 0.70 | yes (manual wrap) |
| Jump rising | falling && `Velocity.Z > 40` | `MM_Jump` | 1.00 | no (holds last frame, then switches when `Vz ≤ 40`) |
| Falling | falling && `Velocity.Z ≤ 40` | `MM_Fall_Loop` | 1.00 | yes |
| Crouch walk | `bIsCrouched` && speed > 25 | `MM_Walk_InPlace` (+ procedural crouch) | `clamp(speed / 110, 0.6, 1.6)` | yes |
| Crouch idle | `bIsCrouched` && speed ≤ 25 | `MM_Idle` (+ procedural crouch) | 0.85 | yes |
| Landing | grounded 0.40 s after being airborne | `MM_Land` | 1.50 | no (timer 0.40 s) |
| Sprint | speed > 680 cm/s | `MM_Run_Fwd` | `clamp(speed / 470 * 1.12, 0.9, 2.0)` | yes |
| Run | speed > 350 cm/s | `MM_Run_Fwd` | `clamp(speed / 470, 0.8, 1.55)` | yes |
| Walk | speed > 25 cm/s | `MM_Walk_InPlace` | `clamp(speed / 150, 0.65, 1.75)` | yes |
| Idle | otherwise | `MM_Idle` | 1.00 | yes |

* Game speeds: walk 560 cm/s → `MM_Run_Fwd` (rate 1.19), sprint 880 → `MM_Run_Fwd` (rate 1.90), crouch 260 →
  `MM_Walk_InPlace` (rate 1.6) + crouch pose, slow analog movement (~196 cm/s) → `MM_Walk_InPlace` (rate 1.3).
* **Looping**: the imported clips have `loop = false`. The single-node wrapper calls `Play(true)` /
  `SingleNodeInstance->SetLooping(true)` **and** wraps the play position manually every frame
  (`Body->GetPosition() ≥ ClipLength → SetPosition(fmod(pos, len))`), so looping does not depend on the asset flag.
* **Phase continuity**: the normalised stride phase (`GaitPhase01`) is tracked while a gait clip plays
  (`MM_Walk_InPlace` / `MM_Run_Fwd`) and carried over when the clip switches between them (`SetPosition(phase * len)`).
  Clips still switch directly (no cross-fade; single-node playback has no built-in blend).

### 1.3 Procedural crouch (the pack has **no crouch clip**)

`UExoRemoteBodyComponent` is a `USkeletalMeshComponent` subclass. `UExoCharacterVisuals::UpdateRemoteBody` blends
`CrouchAlpha = FInterpTo(CrouchAlpha, bIsCrouched ? 1 : 0, dt, 9)` and passes it to the component. In
`TickComponent`, after `Super::TickComponent`:

1. If the engine is still evaluating the pose as a parallel task (`a.ParallelAnimEvaluation=1`), the component waits for
   it with `HandleExistingParallelEvaluationTask(true, true)` so the pose is finalised (buffer flipped) before we touch it.
2. `ApplyCrouchPose()` edits the **current component-space pose** (`GetComponentSpaceTransforms()`, the buffer the
   renderer / GPU skin cache consumes in `SendRenderDynamicData_Concurrent` later in the same frame) and calls
   `MarkRenderDynamicDataDirty()`:
   * **Upper body** (pelvis + every descendant of pelvis that is not in a leg chain: spine, neck, head, arms, hands,
     fingers, backpack, corrective/twist bones — 107 bones): rigid transform about the pelvis pivot — lowered by
     `CrouchDropCm × α` (30 cm), shifted backwards along the facing axis by `CrouchBackShiftCm × α` (7 cm) and pitched
     forward by `CrouchLeanDeg × α` (17°). The facing axis is derived from the reference pose (`foot_l → ball_l`).
   * **Legs** (`thigh_l/r`, `calf_l/r` + 44 descendants): a two-bone IK from the moved hip to the **original animated
     ankle position** (knee pole = character forward). Thigh and calf are rotated about hip / knee
     (`FQuat::FindBetweenNormals`), so the feet (`foot_*`, `ball_*`, toes) stay exactly where the idle / walk clip
     planted them — no floating, no ground penetration, no scaling/stretching.
   * The pose is solved per frame from the live animated pose, so it works over `MM_Idle` (crouch idle) and
     `MM_Walk_InPlace` (crouch walk) and blends smoothly in/out in ~0.3 s.
3. Bone indices / leg sets / facing are cached once (`CacheCrouchBones`): log line
   `RemoteBodySkeletal procedural crouch rig: bones=161 upper=107 legBones=44 forward=(0.11,0.99) pelvisZ=95.9 hipZ=93.5 kneeZ=50.3 ankleZ=8.2`.

Result (QA screenshots): lowered head/shoulders, forward lean, clearly bent knees, foot planted on the ground.

---

## 2. First-person hand = the Survival Character's right arm/hand

`FpArmSkeletal` (`UExoFpArmComponent : USkeletalMeshComponent`, a default subobject attached to `Camera`, owner-only:
`SetOnlyOwnerSee(true)`, no shadow, no collision, no decals, `AlwaysTickPoseAndRefreshBones`).

### 2.1 Hiding everything except the right arm

The Survival Character's reference pose is an **A-pose**, and the engine's `HideBoneByName` propagates hidden parents to
their children (hiding `clavicle_r` would hide `upperarm_r`), so bone hiding cannot keep a descendant of hidden torso
bones visible. Instead `SetupArmMask()` finds `upperarm_r` in the reference skeleton and marks its whole subtree
(43 of 161 bones: `upperarm_r`, `lowerarm_r` + twist/corrective bones, `hand_r`, fingers). Every frame
`ApplyArmMask()` collapses every *other* bone by setting its component-space **scale to 0.0001** (the skinning
matrices degenerate, so torso/head/legs/backpack render nothing) and marks the dynamic data dirty. The component has no
anim instance and `SetForceRefPose(true)` so the arm always shows the reference A-pose. Log:
`FpArmSkeletal FP arm mask: 43 of 161 bones visible (upperarm_r chain from bone 57)`.

### 2.2 Placement / orientation

Computed at init from the reference skeleton (`InitFpArm`), not guessed axes:

* Reference geometry: `hand_r` CS (−47.8, 15.7, 104.5), forearm dir `X = hand_r − lowerarm_r` = (−0.47, 0.65, −0.60),
  finger dir `middle_01_r − hand_r`, facing = `ball_l − foot_l` horizontal (+Y).
* **Arm frame** in component space: `X` = along the forearm toward the hand, `Z` = up perpendicular to X, `Y = Z × X`
  (`FRotationMatrix::MakeFromXZ`). `FpArmFrameInHand = HandCS⁻¹ · ArmFrame`.
* **Camera-space base pose**: the arm frame is mapped onto `GFpArmForward = (0.87, −0.31, 0.16)` (forearm pointing
  forward-left-slightly-up from the lower right) with `GFpArmUp = (0.12, 0.36, 0.92)`, and the hand bone is put at
  `GFpArmHandTarget = (50, 20, −18)` cm from the camera. `ArmRestRotation = QDesired · QArmFrame⁻¹`,
  `ArmRestLocation = Target − QRest · HandP`. Log: `FP arm ready=1: ... handCS=(-47.8,15.7,104.5) forearmDir=(-0.47,0.65,-0.60) ... armRelLoc=(69.4,-59.9,-99.7) armRelRot=(P-5.4,Y-137.1,R-51.3)`.
* Result: leather jacket sleeve + glove with exposed fingertips enter from the lower right, the hand sits around
  (screen) centre-right; no torso/head/legs are visible.

### 2.3 Holding the item in the hand bone frame

`UpdateHeldVisual` computes the hand-bone world transform `HandWorld = FpHandCS · Arm->GetComponentTransform()` and
places `ToolMesh` at `HandWorld · GripOffset`:

* grip position in hand-local space = `palmAnchorHand + ArmFrameInHand · Grip.Pos`
  (palm anchor = `hand_r + 5.5 cm` along the forearm, i.e. the centre of the fist),
* grip rotation in hand-local space = `ArmFrameInHand · Grip.Rot`,
* world scale = per-category normalisation (tools: authored real size × per-tool scale; blocks/items: largest bound
  dimension normalised to the held size, bounds origin subtracted after rotation so the mesh pivots around its centre).

`Grip.Pos/Rot` are expressed in the **arm frame** (X along the forearm toward the fingers, Z up, Y = Z×X):

| Style | Target size / scale | Grip.Pos (cm) | Grip.Rot (Pitch, Yaw, Roll) | Notes |
|---|---|---|---|---|
| Axe (`tool_axe`, SM_Axe) | scale 0.75 | (1.5, −1.2, 2.5) | (−34, 0, −16) | handle rises out of the fist, head up/forward; diameter sits in the glove |
| Mallet / pickaxe | 0.82 / 0.70 | (1.0, −0.8, 2.0) | (−38, 0, 8) | barrel up-forward |
| Drills (`tool_borer/widebore/tunnel/directional`) | 0.62 / 0.56 / 0.52 / 0.46 | (1.0, −0.6, 2.0) | (−72, 0, 10) | barrel pointing forward-up out of the fist |
| Blocks / blueprints (`SM_Con_*`) | 16 cm | (11.0, −5.2, 6.4) | (−24, 24, −10) | held above/in front of the fingers; + preview yaw & ghost glow in build mode |
| Small items / food / resources | 9–19 cm (table) | (5.0, −3.5, 6.0) | (−20, 15, 8) | sits in front of the knuckles; + sway / preview-independent dip |

Swing / kick / bob: `UpdateHeldVisual` still computes the axe swing envelope (`bAxeSwinging`, `AxeSwingTimer`), the
mining vibration + drill recoil (when in mining mode, LMB on a mineable target) and the walk bob, and applies them to
the **arm component** (`FpArmSkeletal` relative loc/rot around the base pose: ±27° pitch swing, ±16° roll, forward /
down dips, jitter). Because the item is derived from the hand transform every frame, arm and item move together.
Blocks/items keep the arm steadier and add their sway/swing-dip/preview-yaw to the grip rotation instead. In the QA
third-person camera (`Exo.Char.DebugThirdPerson 1`) the arm and held item are hidden for clean body captures.

### 2.4 What is shown (selection priority, unchanged from Stage 5.1)

1. **Build mode** (`BuildSystem->IsInBuildMode()`) → block `ExoBlocks::Find(GetSelectedBlockId())->MeshCompletePath`,
   16 cm, preview yaw applied, faint warm `EmissiveColor (0.085, 0.038, 0.010)` MID on every slot (blueprint glow).
2. **Pinned hotbar block** (`Inventory->GetHotbarBlockId(SelectedHotbar)`) → same block, full PBR, no glow.
   (Note: selecting a pinned cell auto-enters build mode, so in practice it is usually shown as the build-mode ghost;
   after `build off` the solid pinned block is shown.)
3. **Selected hotbar stack** (`GetSelectedHotbarStack()`):
   * tools: `tool_axe` → `SM_Axe` (darkened walnut / gunmetal MIDs), `tool_mallet` → `SM_Tool_Mallet`, `tool_pickaxe` →
     `SM_Tool_Pickaxe`, `tool_borer/widebore/tunnel/directional` → `SM_Tool_Drill_1..4`;
   * blocks: `wood_block_item` / `stone_block_item` → `SM_Con_wood_block` / `SM_Con_stone_block`;
   * Stage 5.1 item meshes: `berries`, `mushroom`, `wood_log`, `plank`, `stick`, `frame`, `stone`, `plant_fiber`,
     `nail`, `wire`, `circuit`, `motor`, `gear`, `steel_plate`, `water_skin`, `soil`/`sand` (tinted pile),
     `*_ore` (tinted ore, matte), `*_ingot` (tinted ingot, metallic) — table in `BuildItemDesc`;
   * **Stage 5.2 components / any item with a registry world mesh**: when the table has no row, the item's
     `ExoItems::Find(ItemId)->WorldMeshPath` is loaded (e.g. `/Game/Components/Meshes/SM_Comp_*`), normalised to 12 cm;
   * generic fallback: tinted cube (8 cm, `BasicShapeMaterial` MID in the item `Tint`).
4. **Empty cell** → no item mesh; the Survival Character's arm/hand itself is shown (empty hand). The old static
   `SM_Item_Hand` mesh is only used if the arm asset fails to load or `Exo.Char.NoFpArm 1` (QA) is set.

---

## 3. QA

### 3.1 Console variables / commands (QA only, `ECVF_Cheat`)

| Name | Default | Effect |
|---|---|---|
| `Exo.Char.ShowRemoteBody 1` | 0 | Also show the remote body on the locally controlled pawn. |
| `Exo.Char.DebugThirdPerson 1` | 0 | Camera 250/80/28 cm in front of the pawn looking back at the body; hides the first-person arm + item. |
| `Exo.Char.NoFpArm 1` | 0 | Disables the Survival-Character FP arm (verifies the old static-mesh hand fallback). |
| `Exo.Char.QAInfo` | – | Logs held viewmodel, FP arm, body state, bone counts, camera-space item/hand positions. |
| `Exo.Char.QAPinBlock <cell> [blockId]` | – | Pins / clears a construction block on a hotbar cell and selects it. |
| `-ExoCharQAFile=<file>` | – | Deferred QA script runner (one command per line): `wait`, `hotbar`, `give`, `clear`, `pin`, `item`, `build`, `rotate_yaw`, `yaw`, `remote`, `thirdperson`, `move <fwd> <right>`, `sprint 0/1`, `crouch 0/1`, `jump`, `log <tag>`. `log` prints `[ExoChar] QA MARK <tag> ...`. Movement/sprint/crouch/jump are injected through the pawn's public input handlers every frame by the runner, so **no desktop focus is needed** (other agents' UE windows may be open). |

### 3.2 Driver

`Scripts/character/run_qa_char.ps1 -Mode <hand1|hand2|body> -Slot <save>` prepares the QA script, launches
`UnrealEditor.exe … -game -windowed -ResX=1920 -ResY=1080 … -SkipMenu=1 -Quality=Medium -ExoCharQAFile=…`, waits for
`[ExoChar] … remote body ready`, then runs `Scripts/character/qa_character_visuals.py run <mode> <pid> <log>`
(log-marker-synced PrintWindow screenshots; the QA script keeps each hand state static for 2.4 s after its marker and
the driver settles 1.0 s before capturing, because PrintWindow can present a frame lagging up to ~1 s under load).
Logs: `Saved/Logs/qa51_char_<mode>.log`; QA scripts: `SourceArt/Characters/QA/qa_char_<mode>.txt`.

### 3.3 Screenshots (`Docs/Screenshots/`)

Third-person (Survival Character, QA camera, `Exo.Char.ShowRemoteBody 1` + `Exo.Char.DebugThirdPerson 1`):

| File | State | Log evidence (`qa51_char_body.log`) |
|---|---|---|
| `stage52_character_idle.png` | standing, `MM_Idle` (clip 0) | `remote body clip -> MM_Idle (speed=0 … rate=1.00 loop=1)` |
| `stage52_character_walk.png` | walking, `MM_Walk_InPlace` (clip 1) | `MM_Walk_InPlace (speed=30..253, rate 0.65..1.6)` |
| `stage52_character_run.png` | jog 560 cm/s, `MM_Run_Fwd` (clip 2) | `MM_Run_Fwd (speed=355..560, rate 0.8..1.19)` |
| `stage52_character_sprint.png` | sprint 880 cm/s, `MM_Run_Fwd` faster (clip 2) | `MM_Run_Fwd (speed≈800, rate≈1.9)` |
| `stage52_character_crouch_idle.png` | crouched, `MM_Idle` + procedural crouch (clip 0, crouch=1.00) | `crouch=1.00`, `MM_Idle (speed=10..21 crouch=1 rate=0.85..1.0)` |
| `stage52_character_crouch_walk.png` | crouched walking (clip 1, crouch=1.00) | `MM_Walk_InPlace (speed=176..260 crouch=1 rate=1.6)` |
| `stage52_character_jump_rise.png` | jump take-off (clip 3, air=1, vz=434..459) | `MM_Jump (speed=0 crouch=0 air=1 vz=459 rate=1.00 loop=0)` |
| `stage52_character_jump_fall.png` | falling (clip 4, air=1, vz=−153) | `MM_Fall_Loop (… air=1 vz=-153 rate=1.00 loop=1)` |
| (`_stage52_character_land_done.png`) | landing recovery, extra frame | `MM_Land (rate=1.50 loop=0)` → `MM_Idle` |

Observations: the Survival Character (dark leather jacket, dark trousers, gloves, backpack straps) stands on the
capsule bottom facing the camera, animates with real walk/run/jump clips (never T-pose in-game), the crouch frames
show a clearly lowered, forward-leaning pose with bent knees and planted feet, the jump frames show the airborne
take-off / tucked fall poses. No missing materials / pink surfaces.

First-person hand (Survival Character right arm + held item, normal first-person view):

| File | Held state (from `QA MARK` log) | Observation |
|---|---|---|
| `stage52_hand_empty.png` | `empty_hand` (hotbar 7, mesh empty) | jacket sleeve + fingerless glove + bare fingers from lower right; no torso/head |
| `stage52_hand_axe.png` | `tool_axe` → `SM_Axe` | axe handle passes through the gloved fist, head raised up-right |
| `stage52_hand_pickaxe.png` | `tool_pickaxe` → `SM_Tool_Pickaxe` | handle in fist, pick head up-right |
| `stage52_hand_mallet.png` | `tool_mallet` → `SM_Tool_Mallet` | handle in fist, mallet head up |
| `stage52_hand_food.png` | `berries` → `SM_Item_Berries` | red berry cluster at the knuckles |
| `stage52_hand_drill.png` | `tool_borer` → `SM_Tool_Drill_1` | drill pointing up-forward out of the fist |
| `stage52_hand_blueprint_block.png` | `build_block` `stone_wall` (ghost, yaw 45°) | ghost-tinted stone wall block held above the hand next to the build panel |
| `stage52_hand_extra_*.png` | extras from the hand2 run (wide bore / tunnel / directional drills, circuit, ingot, log, plank, wire, motor, frame, gear, stone, berries-in-hotbar, wood_frame & container blueprints, pinned stone wall) | every item sits in the hand; no missing meshes |
| `stage52_hand_extra_blueprint_rot90.png` | `build_block` `stone_wall` ghost after `rotate_yaw 1` (yaw 135°) | block visibly rotated in the hand |

### 3.4 Build & selftest

* `Build.bat ExoWorldEditor Win64 Development … -NoHotReload` → **Result: Succeeded** (retried while other agents
  held locks / had transient compile errors in files outside `Character/`).
* `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`
  → **`=== Self-test finished: 415 checks, 0 failures ===`** (Stage 5.1 baseline was 319 checks; other agents added
  checks in parallel).

---

## 4. Limitations (honest)

* The handedness / arm orientation is derived from the asset's **A-pose** reference skeleton; the arm is static (no
  first-person animation clip exists in the pack) and follows only the procedural swing / kick / bob envelope applied
  to the whole arm component. Finger bones are visible but never posed (open/relaxed hand); held items are positioned
  in the palm/fist rather than wrapped by animated fingers (tools pass through the closed glove, small items sit in
  front of the knuckles).
* The right-arm mask collapses non-arm bones by zero-scaling their component-space transforms; shoulder-blend vertices
  near the hidden clavicle/torso are off-screen in the current pose, but a very wide custom FOV or Camera offset could
  reveal collapsed geometry near the elbow.
* No crouch clip exists in the Survival Character asset: crouch is a procedural IK pose on top of `MM_Idle` /
  `MM_Walk_InPlace` (30 cm pelvis drop, 17° lean, two-bone leg IK keeping the feet planted). It is solved per frame in
  `UExoRemoteBodyComponent::TickComponent` and relies on blocking/finalising parallel animation evaluation
  (`HandleExistingParallelAnimationTask(true, true)`) before editing the read-buffer component-space transforms; with
  physics-blended bodies (`ShouldBlendPhysicsBones()` true) the flip timing would differ (not used for this character).
* Clips switch directly in single-node playback (no AnimBlueprint / cross-fade); gait clips carry the normalised
  stride phase over, and play rates scale with speed, but there is still some foot sliding and a hard pose change on
  idle↔walk↔run transitions and on landing.
* The remote body faces the pawn's control yaw (first-person pawn), not its movement direction, so strafing shows
  forward-walking legs. Clips are chosen locally from replicated movement state (no animation RPCs).
* There is no swim clip (the falling / float loop is reused while swimming). `MM_Jump` is played as a one-shot while
  rising and holds its last frame until falling starts.
* PrintWindow screenshots can lag up to ~1 s behind the game under heavy background load; the QA scripts hold static
  states long enough for that reason.
* Stage 5.1 leftovers: `Content/Characters/KinemIQ/*`, the cloth/region material `M_Char_Clothed`, the old generated
  item/hand meshes (`SM_Item_*`) and the `SM_Item_Hand` fallback mesh are still on disk (KinemIQ and `M_Char_Clothed`
  are unused by code now).

---

## 5. Rebuild / re-import commands

```powershell
# held item / drill meshes (Stage 5.1 generator, still used)
python Scripts\character\gen_character_assets.py
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\character\import_character_assets.py -LogName char_import

# inspect the user-supplied Survival Character asset
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\character\inspect_survival_character.py -LogName char_surv_inspect
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\character\run_qa_char.ps1 -Mode hand1 -Slot QACharHand52
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\character\run_qa_char.ps1 -Mode hand2 -Slot QACharHand52B
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\character\run_qa_char.ps1 -Mode body  -Slot QACharBody52
```
