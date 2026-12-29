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

---

# Stage 5.3 — hand grip / palm posing & keyframe tool animations

Follow-up on the user's three requests: (#4) the character must really grip tools and present blocks on the open palm,
(#5) a less crude tree-chopping animation, (#6) a real pickaxe digging animation. Only the character visuals code was
touched: `Source/ExoWorld/Character/ExoCharacterVisuals.h/.cpp` (no gameplay/tool/input edits; `ExoPlayerCharacter.*`
was not changed in this stage) and `Scripts/character/*`. **Section 2.3 of the Stage 5.2 notes above (arm-frame grip
table, simple swing envelope) is superseded by this section.**

## 5.3.1 Finger posing (Survival Character right hand)

* **Skeleton facts** (dumped from `SKEL_Survival_Character` with `Scripts/character/inspect_fingers.py` →
  `SourceArt/Characters/QA/survival_fingers.txt`; 161 bones): below `hand_r` the right hand has thumb = `thumb_01_r`,
  `thumb_02_r`, `thumb_03_r`; index / middle / ring / pinky = `<name>_metacarpal_r`, `<name>_01_r`, `_02_r`, `_03_r`
  (hand subtree = 23 bones, 3 + 4×4 + hand + wrist-side helpers). The chains are derived at runtime from the reference
  skeleton (names with the prefixes `thumb/index/middle/ring/pinky`, ending `_r`, below `hand_r`, sorted along the
  parent chain) — nothing is hard-coded as an index.
* **Palm frame** (computed at `UExoFpArmComponent::SetupArmMask`): palm normal `N` = direction in which the middle finger
  bends from phalanx 1 → phalanx 2 in the reference A-pose (`(0.82, −0.48, −0.30)` component space); fingers direction
  `FingerDir`; palm anchor = 55 % of the way from the wrist to the knuckle line + 2 cm along `N`; axes
  **X = wrist→knuckles, Y = Z×X (across the palm, pinky→index), Z = palm normal**. Log:
  `FpArmSkeletal FP arm mask: 43 of 161 bones (hand subtree 23); fingers thumb=3 index=4 middle=4 ring=4 pinky=4; palmN=(0.82,-0.48,-0.30) ... supinateRoll=-153.2 anchor=(-48.8,18.0,99.9)`.
  At the camera rest pose the palm axes are `palmXCam=(0.95,-0.30,0.09) palmYCam=(-0.27,-0.63,0.73) palmNCam=(-0.17,-0.71,-0.68)`.
* **Per-frame application** (`UExoFpArmComponent::ApplyArmPose`, called from `TickComponent` after `Super`, which first
  refreshes the forced reference pose; the pose is rebuilt deterministically every frame so nothing accumulates):
  1. all 43 arm-chain bones are reset to the cached reference component-space transforms, every other bone is collapsed
     (scale 0.0001 → nothing drawn);
  2. **wrist rotation** `Q_hand = ExtraWristRot · HandRot` (arm-frame quaternion) is applied about the wrist joint to
     `hand_r` and all descendants;
  3. **thumb opposition**: the whole thumb chain is rotated about the palm normal at the thumb base (`ThumbOppose`);
  4. **finger curls**: for each finger, from the distal phalanx back to the proximal one, the phalanx is rotated about
     `axis = dir × palmNormal` (rotated with the hand) at its joint, carrying the more distal phalanges; curls per
     phalanx = group curl × weight (`_01_` 0.85, `_02_` 1.15, `_03_` 0.80, metacarpal 0 = rigid with the palm).
  The component exposes `GetPalmFrameCS()` (current palm frame with the wrist rotation applied about the wrist); the
  held mesh is attached as `ToolWorld = GripInPalm · PalmFrameCS · ArmComponentWorld`, so hand, fingers and item stay
  consistent. `MarkRenderDynamicDataDirty()` each frame feeds the GPU skin cache.

### Hand poses (`UExoCharacterVisuals::GetHeldHandSpec`)

The wrist is oriented by `MakeWrist(SourceArmAxis, DesiredCameraDir, Twist)` which maps a palm axis onto a camera-space
direction (rotating the hand about the wrist joint), so poses are defined by where the palm should face rather than by
trial-and-error euler angles:

| Category | Fingers (thumb, index, middle, ring, pinky curls ° / thumb oppose °) | Wrist orientation (palm axis → camera-space direction) | Item placement in the palm frame |
|---|---|---|---|
| **Tools** (axe, pickaxe, mallet, drills) — closed hammer grip | 46, 62, 66, 68, 70 / oppose 30 | palm +Y (knuckle axis) → axe `(0.52, 0.22, 0.83)` (up-forward-right), pickaxe `(0.52, 0.16, 0.84)`, mallet `(0.34, 0.08, 0.94)`, drills `(0.86, −0.02, 0.51)` (barrel forward-up) | handle axis (tool local +Z) = palm +Y through the fist; grip pivot at `(0.4, 0, 1.8)` cm (just out of the palm between palm and curled fingers). Axe: cutting edge → `−Z_p·0.75 + X_p·0.35` (head in profile, edge forward); pickaxe/mallet: working axis (+Y) → fingers; drills: top (+X) → out of the back of the hand |
| **Blocks / blueprints** (build-mode block and pinned-hotbar block ghost) — open palm | 10, 18, 20, 22, 24 / oppose 10 (gently cupped) | palm normal +Z → `(0.10, 0.30, 0.95)` (palm up, tilted slightly toward the viewer) | block +Z along the palm normal (up), footprint yaw = build-preview yaw (ghost) or 0 (solid pinned block), −8° tilt toward the viewer; centre = palm anchor + palm normal × (2.0 + block half-height + **2.5 cm hover**) → sits on/above the open palm |
| **Small items** (berries, mushroom, stone, components, ingots, …) | 30, 44, 48, 52, 56 / oppose 24 | palm normal → `(0.12, 0.60, 0.79)` (palm up toward the camera) | item centre = anchor + palm normal × (3.6 + half-height·0.5) cm, rotated −18°/22°/6° → held in the cupped fingers |
| **Empty hand** | 12, 22, 26, 28, 30 / oppose 8 | rest (no extra wrist rotation) | no mesh (the arm itself) |

The grips were tuned against screenshots: the fist closes around the handle with the thumb wrapped over it
(`stage53_hand_grip_mallet.png` shows the handle emerging from between thumb and curled fingers), the axe/pickaxe
heads are in frame at rest, and the block hovers visibly above the open palm (`stage53_hand_palm_block.png`).

## 5.3.2 Keyframe swing tracks (tool animations)

`UExoCharacterVisuals::SampleActiveSwing` selects a track every frame from the pawn state; each track is a list of keys
`(T, ArmPos cm, ArmRot°, WristRot°, CurlAdd°)` sampled with **Catmull-Rom** interpolation (C1 continuous, no velocity
jumps), then smoothed (`FInterpTo / RInterpTo`, rate 26/s ≈ 40 ms) so interrupted releases/mode changes never snap.

* `ArmRot` rotates the whole arm component **about the shoulder joint** (`FpShoulderCam`, the reference
  `upperarm_r` position) — not about the mesh root (which sits ~1.2 m behind the camera) — so the arm arcs naturally and
  the sleeve is never dragged across the lens.
* `WristRot` is an extra rotation **about the wrist joint** composed on top of the base hand pose; it is authored in
  camera-space axes (Pitch = raise/lower the tool in the view plane, Roll = sideways sweep) and converted to the arm
  frame (`ExtraWristRot = QDesired⁻¹ · WristCam · QDesired`). `CurlAdd` tightens the grip through the strike.
* The impact key sits exactly at `Hit = AxeHitTime / AxeSwingDuration` (0.24 / 0.52 = **0.4615**) for the mouse-swing
  tracks, i.e. the visual impact coincides with the authoritative hit moment (`AxeHitTime` / `GetAxeSwingProgress()`),
  with no gameplay change.

| Track | Driven by | Duration | Keys (T: arm pitch°, wrist pitch°, notes) |
|---|---|---|---|
| **Axe chop** (`tool_axe`, LMB in axe mode — trees, shrubs and air) | `bAxeSwinging`, `AxeSwingTimer / AxeSwingDuration` | 0.52 s | 0.00 rest → 0.16 lift (arm +8, wrist +8; elbow leads) → 0.30 cocked overhead-right (arm +14, wrist +18, pos −2/+3/−3; tool +32°) → 0.38 start of drop (arm +11, wrist +12) → 0.42 fast down-strike (arm +2, wrist −24) → **0.4615 impact** (arm −6, wrist −84, roll −22, pos +4/−3/+9, grip +14; tool −90°: the head sweeps from overhead to the lower-centre in front, handle dir `(0.85, 0.01, −0.53)`) → 0.52 overshoot / recoil (arm −8, wrist −88, roll −25; head `(0.78, −0.02, −0.63)`) → 0.66 follow-through (wrist −42) → 0.84 eased return (wrist −12, head `(0.70, 0.16, 0.70)`) → 1.00 rest |
| **Mallet tap** (`tool_mallet`, LMB in axe mode) | same envelope | 0.52 s (same keys scaled) | 0.00 rest → 0.18/0.34 short raise (arm +6→+11, wrist +8→+16) → 0.4615 impact (arm −13, wrist −42, roll −10; tool −55°) → 0.53 bounce (wrist −46) → 0.68 recover → 1.00 rest |
| **Pickaxe mining** (`tool_pickaxe` in mining mode, LMB on a mineable target) | `bMiningHeld && bTargetMineable` + `MiningProgress` / `ToolKick` | charge pose held; strike 0.42 s | **Charge**: raised pose (arm +6/−8/+7, wrist +10/0/+5, pos −3/+4/−6, grip +8 → handle `(0.31, 0.29, 0.91)` overhead, pick head in frame). **Strike** (`PickStrikeTimer` 0…0.42 s, started when `MiningProgress ≥ 0.92`, i.e. ≈0.09 s before the dig fires): 0.00 raised → 0.14 (arm +2, wrist −22) → **0.215 impact** (arm −7, wrist −86, roll −20, pos +4/−3/+8; tool −93°, handle `(0.81, −0.02, −0.58)`) → 0.36 recoil bounce (arm −4, wrist −58; handle `(1.00, 0.05, −0.07)`) → 0.62 swinging back up (wrist −12; handle `(0.69, 0.10, 0.71)`) → 1.00 raised again (chains straight into the next charge / strike with no snap) |
| **Pickaxe swing** (`tool_pickaxe` in axe mode) | `bAxeSwinging` | 0.52 s | same structure as the axe: raise 0.30 (arm +7, wrist +10, pos −3/+4/−6) → 0.41 (wrist −24) → 0.4615 impact (arm −7, wrist −85, roll −20) → 0.53 overshoot → 0.70 recover → 1.00 rest |
| **Drills** (`tool_borer/widebore/tunnel/directional`, mining) | `bMiningHeld && bTargetMineable` | continuous | label `drill`: sustained high-frequency barrel chatter (`sin(71t)`, `sin(1.7·71t)`), forward push growing with charge (`0.35 + 0.65·MiningProgress`) and a **backward recoil pulse + pitch kick on every dig** (`ToolKick`: −4.5 cm X, +3° pitch); when swung in axe mode the mallet track is used at 55 % amplitude |
| Blocks / small items / empty hand | – | – | no swing track: arm bob + idle breathing (±0.35 cm, ±0.55° pitch), item sway (`Sway/Sway2`), kick dip on dig/swing (`ToolKick`), preview yaw handled in the palm grip |

QA override: console command `qapose <track>:<phase>` (cvar `Exo.Char.QAPose`) freezes the arm on an exact track frame
(`axe:0.30`, `mallet:0.4615`, `pickswing:0.30`, `pickstrike:0.215`, `pickcharge:1`; empty clears) — the same
`SampleActiveSwing` evaluation the live swing uses, so static PrintWindow captures are reliable. Additional QA script
commands used for the live test: `mine 0/1` (calls the pawn's `MinePressed/MineReleased`), `mode axe|mine`, `aim <pitch> [yawΔ]`.

## 5.3.3 QA screenshots (`Docs/Screenshots/`, 1920×1080 Medium, SkipMenu=1; logs `Saved/Logs/qa51_char_*.log`)

Hand poses (`-Mode hand1`, log `qa51_char_hand1.log`):

| File | QA MARK (held source/item) | Observation |
|---|---|---|
| `stage53_hand_grip_axe.png` | `tool_axe`, handPose=grip | glove fist closed around the handle, thumb wrapped across, axe head in profile at upper-left (`itemZ` rest `(0.51,0.21,0.83)`) |
| `stage53_hand_grip_pickaxe.png` | `tool_pickaxe` | handle rises out of the closed fist, pick head at the top of the frame |
| `stage53_hand_grip_mallet.png` | `tool_mallet` | mallet head fully visible, handle held inside the fist between thumb and curled fingers |
| `stage53_hand_grip_drill.png` | `tool_borer` | compact drill pointing forward-up out of the fist |
| `stage53_hand_small_item.png` | `berries` | cupped hand, red berry cluster with leaves held above the palm/fingers, palm tilted up toward the camera |
| `stage53_hand_empty.png` | `empty_hand` | relaxed, slightly curled empty hand |
| `stage53_hand_palm_block.png` | `build_block` `stone_wall` (ghost, yaw 45°) | supinated open palm, fingers cupped upward, ghost-tinted stone wall block hovering above the palm, world ghost preview behind |
| `stage53_hand_palm_block_rot90.png` | ghost yaw 135° | block rotated about the palm normal (90° preview yaw) while staying above the palm |
| `stage53_hand_palm_blueprint_wood_frame.png`, `stage53_hand_palm_blueprint_solar_panel.png` | other blocks | frame cube / tilted solar panel resting above the open palm (slab shown with its top face) |
| `stage53_hand_palm_blueprint_pinned.png` | `pin 4 stone_wall` → build mode via pinned cell | pinned-hotbar block blueprint presented on the palm |
| `stage53_hand_palm_pinned_solid.png` | `pinned_block` after `build off` | solid pinned block (no ghost glow) on the palm |
| `stage53_hand_extra_*` | `-Mode hand2` | wide bore / tunnel / directional drills, circuit, ingot, log, plank, wire, motor, frame, gear, stone, berries-in-hotbar, wood_frame / container blueprints, pinned block — every item sits in the cupped hand |

Axe swing frames (`-Mode anim_axe`, log `qa51_char_anim_axe.log`; `qapose` = exact track frames, converged values):

| File | Phase (T) | Logged handle axis `itemZ` / item centre cam | Observation |
|---|---|---|---|
| `stage53_anim_axe_1_windup.png` | 0.16 | `(0.29, 0.28, 0.92)` / (55.6, 17.1, −10.0) | axe lifting, head up-right |
| `stage53_anim_axe_2_raise.png` | 0.30 | `(0.06, 0.38, 0.92)` / (52.7, 14.3, −5.3) | axe cocked overhead-right, wrist cocked, head at the top of the frame |
| `stage53_anim_axe_3_impact.png` | 0.4615 (Hit) | `(0.85, 0.01, −0.53)` / (50.5, 22.2, −21.7) | head swept down to the lower-centre in front of the player, handle diagonal across the fist (impact) |
| `stage53_anim_axe_4_follow.png` | 0.52 | `(0.78, −0.02, −0.63)` / (49.2, 22.6, −23.3) | overshoot / recoil slightly lower-left |
| `stage53_anim_axe_5_recover.png` | 0.84 | `(0.70, 0.16, 0.70)` / (56.5, 20.0, −22.2) | axe rising back to rest |
| (rest) | 1.00 | `(0.51, 0.21, 0.83)` | ready pose |

Pickaxe frames (`-Mode anim_pick`, log `qa51_char_anim_pick.log`):

| File | Phase (T) | `itemZ` | Observation |
|---|---|---|---|
| `stage53_anim_pick_5_charge.png` / `stage53_anim_pick_1_raise.png` | charge / 0.00 | `(0.31, 0.29, 0.91)` | pickaxe raised overhead, head in frame at the top |
| `stage53_anim_pick_2_impact.png` | 0.215 | `(0.81, −0.02, −0.58)` | pick head driven down-forward toward the ground point; at the bottom edge of the frame the grey pick blade is visible at centre, the closed fist above it |
| `stage53_anim_pick_3_recoil.png` | 0.36 | `(1.00, 0.05, −0.07)` | recoil bounce (handle horizontal forward) |
| `stage53_anim_pick_4_recover.png` | 0.62 | `(0.69, 0.10, 0.71)` | pick swinging back up toward the raised pose |

Live gameplay test (`-Mode anim_live`, log `qa51_char_anim_live.log`): the QA script holds LMB at air with the axe
(markers show `swing=axe_chop` at different phases: `itemZ (0.91,0.11,0.40) → (0.81,0.13,0.58) → (0.66,0.18,0.73)`,
`stage53_live_axe_a/b/c.png`), then switches to mining mode with the pickaxe, aims at the ground and holds LMB for ~5 s:
the log records five `pickaxe strike start (MiningProgress=0.93..0.95)` cycles and the screenshots
(`stage53_live_pick_a..d.png`) show a real dug pit with debris and the pickaxe cycling charge (raised) → strike →
recover while the HUD shows "Камень 35 %".

## 5.3.4 Files changed / build / selftest

* `Source/ExoWorld/Character/ExoCharacterVisuals.h/.cpp`: `FExoFpHandPose` (+ `ExtraWristRot`), `UExoFpArmComponent`
  finger chains / palm frame / `ApplyArmPose` / `GetPalmFrameCS`, `GetHeldHandSpec`, keyframe tracks in
  `SampleActiveSwing`, shoulder-pivot arm motion in `UpdateHeldVisual`, cvars `Exo.Char.QAPose`, QA diag (hand pose,
  swing label, item axes), QA commands `qapose`, `mine`, `mode`, `aim`.
* `Scripts/character/inspect_fingers.py` (bone hierarchy dump), `qa_sheet.py` (contact sheets), `qa_character_visuals.py`
  (modes `anim_axe`, `anim_pick`, `anim_live`; `stage53_*` names; pose-settle wait before the QA MARK log).
* `Docs/CHARACTER_VISUALS.md` (this section). `ExoPlayerCharacter.h/.cpp` and gameplay/tool/input code: **not modified**.
* Build Editor: **Succeeded**. `ExoSelfTest`: **`=== Self-test finished: 425 checks, 0 failures ===`**.

## 5.3.5 Limitations (honest)

* The fingers are posed on a rigid reference-pose arm: the grip is a static closed fist / cupped palm; the thumb and
  fingers wrap the handle visually (handle passes between the palm and the curled finger pads, thumb over it), but the
  finger bones do not re-conform to every handle diameter (mallet/pickaxe/axe/drills all use the same curl with
  ±2 cm grip offsets).
* The swing is fully procedural (no mocap clip, as requested): arm rotation about the shoulder + wrist snap about the
  wrist joint. The wrist exceeds anatomical range at the impact key (≈ −85° vs the rest pose) to give the axe/pick a
  full 90–120° arc while keeping the hand in frame; as the glove/wrist sleeve is mostly outside the view this reads
  fine in first person but is not anatomically exact.
* During the axe impact/overshoot frames the axe head passes close to the camera (large on screen); no motion blur,
  no hit-stop and no screen shake are applied (gameplay hit timing is unchanged).
* Pickaxe mining is a two-state loop (raised charge pose + 0.42 s strike triggered at 92 % charge progress) rather than
  a continuous cyclic swing; the actual dig still fires from the existing `MiningProgress` logic, so the down-strike
  lands ~0.09 s before the dig completes.
* The `qapose` QA captures are frozen track frames (the smoothing has converged); the live screenshots are subject to
  PrintWindow frame lag (~0.2–1 s under load) and therefore only sample the live swings.
