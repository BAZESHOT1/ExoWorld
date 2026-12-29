# Stage 5.5 — Player movement rework (Agent MOVEMENT)

Scope: `Source/ExoWorld/Character/ExoPlayerCharacter.h/.cpp` (movement / jump / fall / ledge-climb sections only) and
the new `Source/ExoWorld/Character/ExoCharacterMovement.h/.cpp` (custom `UExoCharacterMovementComponent` + pure
`namespace ExoMovement` math + self-tests). No tool / mallet / mining / seat / dead-state / visuals code was changed.
QA driver: `Scripts/movement/qa_movement.py`.

User request #2: *«Доработай систему передвижения. Сейчас персонаж не может взобраться на скалы, резко падает с
построек (как будто примагничивается к земле) — доработай её, чтобы подвижность и физика игрока была как в реальной
жизни»*.

**Status:** Editor build `Succeeded` (18:36, includes all code below); `ExoSelfTest` **468 checks, 0 failures**
(log `%TEMP%\exo_selftest_move2.log`); windowed QA `scripts/movement/qa_movement.py --baseline`: **10/11 tests OK**
at the last full run (the 11th, `swim`, failed only on a check label — see §4.11; the behaviour itself is verified) plus
7 legacy-baseline entries. Screenshots: `Docs/Screenshots/stage55_move_*.png`. Report JSON:
`Saved/Logs/qa55_movement_report.json`.

---

## 1. What was wrong before (diagnosis)

From the Stage 1–5.4 source (`ExoPlayerCharacter.cpp` constructor + handlers), the engine code it drives
(`UCharacterMovementComponent::PhysFalling / PhysWalking / FindFloor / AdjustFloorHeight / ApplyVelocityBraking`, UE 5.9)
and the same-build A/B run with `ExoMove.Legacy 1` (original values restored at runtime, §5).

### 1.1 Can't climb rocks / blocks / cliffs

| Item | Before | Effect |
|---|---|---|
| `Move->MaxStepHeight` | **48 cm** | `MoveAlongFloor -> StepUp` only climbs ≤ 48 cm. Voxel terrain cells, placed blocks and rock meshes are ≥ 100 cm, so every cliff / 1 m block stops the capsule dead (`HandleImpact` + `SlideAlongSurface`, velocity along the wall → 0). Measured legacy: walking into a 1 m block for 1.6 s → 94 trace frames blocked at the wall, feet stay at pad height (1952.5), **0 mantle lines**. |
| `Move->SetWalkableFloorAngle` | **48°** | `FindFloor` rejects floors with normal Z < cos 48° = 0.669; rocky slopes steeper than that become walls. |
| Mantle / vault logic | **none** | Nothing in the character moved the capsule up a ledge; `JumpZVelocity 470` only gave a ~106–113 cm apex and no way to pull up. |
| Input while blocked | — | `MoveForward` keeps calling `AddMovementInput`; the stock component just slides along the wall forever. |

### 1.2 «Резко падает с построек, как будто примагничивается к земле»

| Item | Before | Effect (measured legacy where possible) |
|---|---|---|
| `Move->BrakingDecelerationFalling` | **300 cm/s²** | Airborne `PhysFalling -> CalcVelocity` brakes horizontal speed by 300 cm/s² whenever no input is held: in a 1 m walk-off fall (0.39 s) 560 → 448 cm/s (−20 %, retention 0.80); a 4 m fall loses ~270 cm/s → the player drops almost straight down onto the spot below the ledge instead of carrying momentum. |
| `Move->AirControl` | 0.28 | Weak mid-air steering. |
| `Move->GroundFriction` / `BrakingDecelerationWalking` / `MaxAcceleration` | **8.0 / 2048 cm/s² / 2400 cm/s²** | `ApplyVelocityBraking` uses `GroundFriction × BrakingFrictionFactor(2)` + constant braking = 16/s × v + 2048: a 560 cm/s walk is killed in **~0.07–0.10 s**. Measured legacy: after a 4 m tower landing Vxy 560 → 358 → 234 → 127 → 61 → 0 in **0.09 s**; release-while-walking 560 → 0 in 0.07 s — the horizontal velocity vanishes almost instantly on touchdown (hard stop / "magnet" feel). |
| `Move->PerchAdditionalHeight` (+40 cm on top of `MaxStepHeight` 48) | **40 cm** | UE's `FindFloor` "perches" the capsule on an edge and `AdjustFloorHeight` snaps it down to a floor up to `MaxStepHeight + PerchAdditionalHeight` ≈ **88 cm** below without ever entering Falling (sticky step-down); drops of 0.6–0.88 m glued the capsule to the ground. |
| `GravityScale` | 1.0 (–980 cm/s² = 9.81 m/s²) | Already real gravity — kept. Terminal velocity is the physics volume default (4000 cm/s) — kept, no artificial downward forces. |
| Jump | `JumpZVelocity 470`, fixed height | Measured legacy: apex **106.4 cm**, air time **0.96 s** (theoretical 112.7 cm). No coyote time: pressing Space just after leaving a ledge did nothing in **4/4 attempts** (`ACharacter::CheckJumpInput` sees `IsFalling()` and has no `CanJumpWhileFalling()`); no jump buffer (a press before landing is consumed mid-air); no variable jump height (tap = hold). |
| Camera on landing | none | Hard landings gave no physical feedback. |

---

## 2. New movement model

### 2.1 Tuning (old → new)

| Parameter | Old | New | Where |
|---|---|---|---|
| Gravity | –980 (scale 1.0) | –980 (scale 1.0) | unchanged; `UExoCharacterMovementComponent` swapped in via `SetDefaultSubobjectClass` |
| Terminal velocity | 4000 | 4000 (physics volume default) | unchanged |
| `JumpZVelocity` | 470 | **430 cm/s** (apex 94.3 cm, air time 0.88 s) | `JumpVelocity` / `Move->JumpZVelocity` |
| Variable jump height (release while rising) | – | **× 0.50** once | `JumpCutScale` (CMC) |
| Coyote time | – | **0.14 s** | `JumpCoyoteSeconds` (CMC) + `AExoPlayerCharacter::CanJumpWhileFalling()` |
| Jump input buffer | – | **0.14 s** | `JumpBufferSeconds` (CMC) |
| `AirControl` | 0.28 | **0.36** | `AirControl` |
| `BrakingDecelerationFalling` | 300 | **60 cm/s²** (≈ 4–5 % speed loss over a 1 m fall, none in 4 m with W) | `ExoMovement::Defaults::BrakingDecelerationFalling` |
| `GroundFriction` / `BrakingDecelerationWalking` / `MaxAcceleration` | 8.0 / 2048 / 2400 | **3.0 / 900 / 2000** (560 cm/s walk stops in ~0.21–0.26 s; 880 sprint in ~0.28–0.32 s) | same |
| `PerchAdditionalHeight` | 40 | **12 cm** (sticky step-down only to ~64 cm; ≥ 1 m ledges are real falls) | same |
| `MaxStepHeight` | 48 | **52 cm** | `MaxStepHeightCm` |
| Walkable floor angle | 48° | **52°** | `MaxWalkableFloorAngle` |
| Mantle reach (ledge top above the feet) | – | **125 cm grounded / 118 cm airborne** | `MantleReachGroundCm` / `MantleReachAirCm` |
| Mantle minimum ledge height | – | **58 cm** (lower ledges are regular steps) | `MantleMinHeightCm` |
| Mantle duration | – | 0.27 s + 0.13 s/m, clamped **0.30–0.44 s** (1 m → 0.40 s) | `MantleBaseDurationSeconds`, `MantleDurationPerMeter` |
| Mantle cooldown | – | **0.25 s** | `MantleCooldownSeconds` |
| Mantle hop arc | – | 6 cm | `MantleArcHeightCm` |
| Landing camera dip | – | ≤ **7 cm**, spring back 11/s | `LandingDipMaxCm` |

Water, crouch, seated, dead and freeze logic is untouched: `BaseGroundFriction / BaseBrakingDecelerationWalking /
BaseMaxAcceleration` (used by `ResetWaterState` and the dry branch of `UpdateWaterMovement`) are captured from the new
values in the constructor, `GravityScale` is still owned by the water code, and the mantle never changes it outside
`MOVE_None` (which ignores gravity).

### 2.2 Jump feel (`UExoCharacterMovementComponent`, `ExoCharacterMovement.cpp`)

* `RequestJump()` (from `JumpPressed`) sets `bJumpHeld` and a 0.14 s buffer (minimum one frame even when the buffer is
  configured to 0 for the legacy A/B baseline).
* Every `TickComponent` **before** `Super::TickComponent` (i.e. before `ControlledCharacterMove -> CheckJumpInput ->
  DoJump`): `UpdateJumpAssist()` refreshes the coyote window on the ground, counts it down in the air, counts down the
  buffer, applies the variable-height cut when the key was already released, and — when a buffered press exists while
  grounded or inside the coyote window and the pawn is not crouched/swimming/mantling/frozen — calls the regular
  `ACharacter::Jump()`. The jump itself therefore still runs through the stock `CheckJumpInput / DoJump` path.
* **Coyote**: `AExoPlayerCharacter::CanJumpWhileFalling()` returns `CanCoyoteJump()`; `CheckJumpInput` then allows the
  first jump while `IsFalling()` inside the window. `DoJump` sets `CoyoteRemaining = 0`, clears the buffer and arms the
  cut, so there is **no double jump** (a second press mid-air only refills the buffer, which expires within 0.14 s
  unless it lands).
* **Variable height**: `ReleaseJump()` / the next Tick cuts `Velocity.Z *= 0.50` once while `IsFalling() && Vz > 0`;
  the cut is cleared at the apex or on landing.
* **Landing**: `AExoPlayerCharacter::Landed()` reads the peak downward speed tracked by the CMC and adds a short
  camera dip (`LandingDipCm`, decayed in `UpdateCameraHeight`). Horizontal momentum is kept by CharacterMovement and
  then decays with the softer ground braking; the mantle-finished landing (0.8 cm drop) does not dip.

### 2.3 Mantle / vault (`AExoPlayerCharacter::UpdateMantle / FindMantleTarget / StartMantle / AdvanceMantle / FinishMantle`)

Trigger: the local pawn is alive / not seated / not frozen, not swimming, not crouched, cooldown elapsed, and the
world-space move input (`PendingMoveInput`, accumulated by `MoveForward/MoveRight`) points into an obstacle. No
axis-aligned assumption anywhere — everything is world collision against `ECC_WorldStatic` (voxel chunk trimesh, rock
meshes, `AExoStructureActor` ISM blocks, rotated blocks).

1. **Wall probe** — horizontal line traces from the capsule axis along the input direction at 18/46/76/106/136 cm above
   the feet. Hits with a walkable normal (ramp) or starting inside geometry are ignored. For each hit the perpendicular
   surface gap is computed; the closest gap must be ≤ 12 cm (the capsule is pressed against the obstacle). This also
   matches rounded boulders at the height where the capsule actually touches them, and diagonal approaches.
2. **Top surface** — for inward offsets `{R+8, R, R−10}` cm measured from the wall face (deepest landing first) a
   capsule shape (`R−1.5`, `HH−2.5`) is dropped from `feet + reach + 30 cm` down to `feet + 58 cm`. A wall taller than
   the reach starts penetrating (rejected). The first blocking hit must have a walkable normal (`cos ≥ cos 52°`); the
   ledge height `TopZ − feetZ` must lie in `[58 cm, reach]` (`reach = 125` grounded, `118` airborne).
3. **Free space** — the pull-up column above the current feet (`footprint at TopZ + 3 cm`) and the landing capsule at
   the destination (`TopZ + 0.8 cm`, at the inward offset) must both be free of `WorldStatic` overlap. Walls without
   free space on top, overhangs or narrow pillars are rejected; the next inward offset is tried.
4. **Arc** (`ExoMovement::EvaluateMantleFeet`, pure function, unit-tested):
   * phase 1 (α 0 → 0.58): ease-out (`1 − (1−t)³`) vertical pull-up straight along the wall from the start feet to
     `TopZ + 3 cm`, XY fixed;
   * phase 2 (α 0.42 → 1): smoothstep (`t²(3−2t)`) horizontal slide over the lip to the validated landing point, with
     a `sin(π·moveEase) · 6 cm` hop arc, settling to `TopZ + 0.8 cm`.
   During the arc the pawn is in `MOVE_None` with zero velocity (normal falling locked) and the capsule is moved with
   `MoveUpdatedComponent(..., bSweep=false)`; rotation / facing is untouched. `GravityScale` is not modified.
5. **Finish** — cooldown 0.25 s, velocity 0, `MOVE_Falling`; the stock floor check switches to walking on the next
   frame on the validated top. A new jump requires a fresh press (jump assist reset).
6. Mantle is cancelled by `SetSeatedState(true)`, `SetDeadState(true)`, world-readiness freeze, respawn and teleport.
   Jump input while mantling is ignored; crouch keys are ignored while the capsule shape is locked by the arc.

Resulting reach: grounded push into a 1 m block / voxel cliff → automatic mantle (measured height 98 cm); a 2 m block
stack needs a jump first (measured: mantle starts 118 cm above the air feet at the jump apex; total reach from the
take-off ground ≈ 2.1 m). Steep slopes with a flat-enough top within reach are climbable, pure steep slopes are not
(mantle requires a walkable top surface); too-high cliffs require stairs/blocks.

### 2.4 Preserved systems

* Swimming / wading: `UpdateWaterMovement`, `EnterSwimming`, `ExitSwimming`, `ResetWaterState` code untouched; mantle
  is skipped while `WaterState == Swimming`/`MOVE_Flying` and while mantling `UpdateWaterMovement` early-outs on
  `MOVE_None` (as it already did when frozen). Wading out of shallow water onto a bank still works (mantle allows
  wading). `FinishMantle` hands back to `MOVE_Falling`; the next water tick restores GravityScale/friction.
* Crouch: unchanged (`CrouchPressed/CrouchTogglePressed` ignore input while `bMantling`; mantle itself is never
  triggered crouched). Capsule heights and camera interpolation unchanged.
* Seated (`MOVE_None`), dead state, world freeze: early-outs kept; they now also clear the mantle and the jump assist.
* Input bindings, `CanProcessInput()`, `bMovementFrozen` gates, tool/axe/mining/mallet logic: untouched.

### 2.5 QA / console hooks (only in `ExoPlayerCharacter.cpp`)

| Command | Purpose |
|---|---|
| `ExoMove.Trace 0\|1` | per-frame telemetry `ExoMove: T t=.. mode=.. feetZ=.. Vz=.. Vxy=.. gnd=.. coy=.. buf=.. cut=.. mantle=.. water=.. crouch=..` |
| `ExoMove.Info` | state dump + final tuning (`ExoMove: info ...`, `ExoMove: params ...`) |
| `ExoMove.Mark <tag>` | trace segment marker |
| `ExoMove.Mantle 0\|1` | enable/disable the automatic mantle |
| `ExoMove.Legacy 0\|1` | switch between the original Stage 1–5.4 tuning and Stage 5.5 (A/B baseline) |
| `ExoMove.QAPad <flat\|back\|block1\|stack2\|stack3\|tower4\|fall1\|fall2\|fall3\|...>` | builds a flat 9×9 `wood_block` platform (81 blocks) at the flattest free spot near the player, with a 1×1 column on its +X edge (height by kind; the column is grown/shrunk to the requested height), and teleports the player (`flat`: 400 cm in front of the wall; `back`: 600 cm runway facing −X; `fallN`/`tower4`: on top of the N-block column facing −X) |
| `ExoMove.QASwim` | teleports the player above the nearest ≥ 180 cm deep water column (swim regression) |

---

## 3. QA harness (`Scripts/movement/qa_movement.py`)

`python Scripts/movement/qa_movement.py [--baseline] [--skip-swim] [--keep]`

* Launches `UnrealEditor.exe ... -game -windowed -ResX=1920 -ResY=1080` with `/Game/Maps/ExoWorld?SaveSlot=QA55Move&ResetSave=1&SkipMenu=1&Quality=Medium`
  (log `Saved/Logs/qa55_movement.log`); waits for a quiet desktop (no other QA game window — other agents' scripts inject
  real keys into the foreground window), for `world ready -> Gameplay` + the spawn landing, then focuses the game and
  verifies the world clock advances (`ExoMove.Info` ×2).
* Console commands are typed with **real synthetic input** into the UE dev console (tilde, Ctrl+A, Backspace, Ctrl+V
  clipboard paste, Enter — UE 5.9 closes the single-line console itself on Enter; no Esc is ever sent, because a stray
  Esc on the viewport opens the pause menu and pauses the world) and every command is verified against its log line.
* Movement input is **real `keybd_event`** W / Shift / Ctrl / Space to the focused game window (no simulated movement
  API, no code path other than the normal input handlers).
* Trace lines are read live (`log.flushInterval 0.02`); the coyote and jump-buffer reactions press Space when the trace
  shows the ledge exit / the 27 cm descent window.
* Screenshots via `PrintWindow` → `Docs/Screenshots/stage55_move_*.png`; numbers → `Saved/Logs/qa55_movement_report.json`.

---

## 4. QA results (1920×1080 windowed, real input; run of 18:24–18:28, `--baseline`)

| Test | OK | Key measurements (from `qa55_movement_report.json`) |
|---|---|---|
| `params` | yes | gravityZ −980, gravityScale 1.00, jumpZ 430, coyote 0.14 s, buffer 0.14 s, cutScale 0.50, airControl 0.36, brakingFalling 60, maxAccel 2000, groundFriction 3.0, brakingWalk 900, walk 560 / sprint 880 / crouch 260, stepHeight 52, floorAngle 52°, perchAdd 12, terminalVel 4000, reach 125/118, minLedge 58 (15/15 checks) |
| `jump_full` (held Space 0.62 s) | yes | apex **94.3 cm** (standing feet 1952.5 → 2046.8; first airborne frame Vz 416 cm/s), air time **0.87 s**, landing `impactVz 425–426 cm/s`, dip 1.4 cm, lands at feet 1952.5 (pad top 1950.3 + engine 2.2 cm floor offset), ends grounded. 6/6 checks |
| `jump_short` (Space held 58 ms) | yes | apex **40.5–41.2 cm** = **0.43–0.47** of the full jump, air time 0.54–0.55 s, `jumpcut … vz 375 → 187 cm/s` (ratio 0.50). 4/4 checks |
| `coyote` | yes | walked off the 1 m block; `ExoMove: jump t=93.725 kind=coyote age=0.036 vz -17 -> 430 cm/s mode=3` — jumps while falling 36 ms after leaving the ledge; a second Space press in mid-air produced no jump (no double jump). First attempt |
| `fall_block1` (1 m walk-off) | yes | drop **100.0 cm**; UE rolls off the corner 25.4 cm in Walking (0.08 s) then falls 0.40 s; total drop time **0.49 s** vs √(2h/g) 0.4518 s; impact Vz **371 cm/s** (0.84 × vacuum 443, because of the roll-off); W released at the edge: Vxy 560 → 548 → 537 (**retention 0.96**, momentum carried with no input); landing Vxy 525→450→381→326→270→227→186→150→117→88→62→40→19→0 over **0.22 s**; 22 falling frames, no snap |
| `mantle_block1` (walk into 1 m block) | yes | no jump: `mantle start height=98 cm air=0 dur=0.40 s forward=103 cm wallDist=59` → `mantle done dur=0.40 s feetZ=2051.1` → settled feet 2052.5 (pad top + 100 + 2.2); 30 trace frames in MOVE_None (mode 0 throughout), smooth path 1952.5 → 2058.2 (hop peak) → 2051.2, max per-frame step 15 cm; ends grounded standing. 9/9 checks |
| `mantle_stack2` (walk into 2 m stack + Space) | yes | `jump kind=ground vz 0 -> 430` at the wall → at the apex `mantle start height=118 cm air=1 dur=0.42 s forward=80 cm` → `mantle done dur=0.42 s feetZ=2151.1` → settled **2152.5** = pad top + 200 + 2.2; ends grounded. 6/6 checks |
| `fall_tower4` (walk off a 4 m tower) | yes | starts on top (feet 2352.5); roll-off 28.7 cm in Walking (0.08 s); free fall **400.0 cm**, 52 frames, Vz samples −66, −132, −198, −265, −332, −399, −466, −534, −601, −669, −735, −802, −852 cm/s (≈ +67 cm/s per sampled frame, 9.8 m/s²); drop time **0.97 s** vs 0.9035 s (+7.4 %, the roll-off phase), Falling phase 0.89 s; impact Vz **852–874 cm/s** (0.96–0.99 × 885); horizontal momentum **560 → 560 → 560 cm/s (retention 100 %)** while W is held; landing dip **6.1 cm**; after releasing W on landing Vxy 560→485→419→361→308→260→219→180→147→116→89→64→42→23→0 in **0.24 s**. 10/10 checks |
| `buffer` (jump, Space pressed 86 ms before touchdown) | yes | `ExoMove: jump t=… kind=buffer age=0.086 vz 0 -> 430 cm/s` fires on the landing frame. First attempt |
| `locomotion` | yes | walk 560 cm/s, release → stop in **0.21 s**; sprint 880 cm/s → stop **0.28 s**; hold Ctrl → crouch active (73 trace frames, Vxy 260 cm/s), release → `crouch=0`. 7/7 checks |
| `swim` | behaviour yes; check label outdated (see note) | `QASwim` teleport above a 189–207 cm deep column → entered Swimming (`mode=5 water=2`, 264 trace frames); W → forward **267 cm/s** (swim 290); Ctrl → dive **Vz −307 cm/s** (feet down to 1055 cm ≈ 134 cm below the 1189 surface); Space → rise **+84 cm/s** and back to the float line; touching the shallow shelf leaves Swimming for Wading (`water=1 mode=1`) — the designed exit rule; teleport back to the pad: `water=0 grounded=1`, params restored **gravityScale 1.00, groundFriction 3.0, brakingWalk 900, maxAccel 2000**. The run marked `entered_swimming=False` only because the old check also required `info_water == "2"` at the end (the pawn had surfaced into Wading); the check was corrected afterwards (not re-run, per wrap-up instruction) |

Screenshots (from the 18:24 run, `Docs/Screenshots/`): `stage55_move_mantle_block1_mid.png`,
`stage55_move_mantle_block1_top.png`, `stage55_move_mantle_stack2_mid.png`, `stage55_move_mantle_stack2_top.png`,
`stage55_move_fall_tower4_top.png`, `stage55_move_fall_tower4_mid.png`, `stage55_move_fall_tower4_after.png`,
`stage55_move_swim.png`.

Note: an earlier plain run (18:12–18:15, same code) passed the same 10 tests with identical numbers (jump apex 94.3 cm,
mantle 0.40/0.42 s, tower drop 0.93 s at 560 cm/s carried, 874 cm/s impact, 0.22 s stop). A later run (18:32) was
abandoned because other agents' QA windows were starting games/hitches and the release freeze requested no more
interactive runs.

---

## 5. Same-build A/B baseline (`ExoMove.Legacy 1` = original Stage 1–5.4 tuning, measured in the same run)

| Metric | Legacy (Stage 1–5.4) | New (Stage 5.5) |
|---|---|---|
| Tuning reported by `ExoMove.Info` | jumpZ 470, airControl 0.28, brakingFalling 300, maxAccel 2400, friction 8.0, brakingWalk 2048, step 48, angle 48°, perchAdd 40, coyote 0, buffer 0, cut 0.98, mantle off | jumpZ 430, airControl 0.36, brakingFalling 60, maxAccel 2000, friction 3.0, brakingWalk 900, step 52, angle 52°, perchAdd 12, coyote 0.14, buffer 0.14, cut 0.50, mantle on |
| Held jump: apex / air time | **106.4 cm** / **0.96 s** (theoretical 112.7 cm) | **94.3 cm** / 0.87 s |
| Tap jump (58 ms) | = held jump (no variable height) | 40.5–41.2 cm (cut 0.50) |
| Walk into a 1 m block | **blocked at the wall** (94 blocked frames, feet stay at 1952.5, no mantle) | mantle 0.40 s → standing at 2052.5 |
| Walk into a 2 m stack + jump | impossible (no mantle; apex ≈ 113–131 cm from ground < 200 cm) | jump → air mantle 0.42 s from 118 cm → standing at 2152.5 |
| Space pressed just after leaving a ledge | **no jump** in 4/4 attempts | `kind=coyote age=0.036`, vz −17 → 430 |
| Space pressed just before landing | ignored | `kind=buffer age=0.086` |
| 1 m fall, W released at the edge | Vxy 560 → 503 → 448 (**retention 0.80**) in 0.39 s (air braking 300) | 560 → 548 → 537 (**retention 0.96**) |
| Landing stop from 560 cm/s (4 m tower, W released on touchdown) | 0.09 s (560→358→234→127→61→0) | 0.24 s (560→485→419→361→308→260→219→180→147→116→89→64→42→23→0) |
| Walk release: 560 → 0 | 0.07 s | 0.21 s |
| 4 m drop time (incl. roll-off) / impact | 0.96 s / 855 cm/s | 0.97 s / 852–874 cm/s |
| 1 m drop time / impact | 0.46 s / 366 cm/s | 0.49 s / 371 cm/s |

(The legacy entries are expected to fail the new-tuning checks; `legacy_wall_block1` — the only legacy entry with
"legacy" expectations — passes: no mantle, blocked at the wall.)

---

## 6. Limitations / notes

* **Mantle runs on the locally controlled pawn only** (standalone, listen-server host, or the owning client). A
  dedicated server does not simulate a remote client pawn's mantle (stock client-predicted CMC like the rest of the
  movement); dedicated-server play was not part of the QA and is untested.
* Mantle requires a **walkable top surface** within reach (58–125 cm grounded, 58–118 cm above the air feet). Smooth
  cliffs steeper than 52° without a flat-enough lip are not climbed; ledges > 2.1 m above the take-off ground are
  unreachable (no free climbing).
* **UE ledge roll-off**: leaving a ledge the stock capsule stays in Walking while rolling over the corner (up to
  ~25–29 cm drop in ~0.08 s, bounded by the capsule radius 36 cm) before `Falling` starts. That is engine `FindFloor`
  behaviour (not a custom snap; `PerchAdditionalHeight` was reduced 40 → 12 and no custom velocity is injected). It is
  why the 1 m fall's impact speed is ~16 % below vacuum free fall and the total drop time is a few % above √(2h/g).
* Landing camera dip is purely visual (≤ 7 cm, ~0.3 s).
* At 60 fps the measured jump apex varies 88–94 cm depending on where the take-off frame lands (theoretical 94.3 cm;
  the jump log's first airborne frame already carries one tick of gravity, Vz 416 instead of 430).
* QA harness caveat: it needs the game window in the foreground and injects real keys. Other agents' QA windows steal
  focus and inject keys into whatever is foreground, so the driver waits for a quiet desktop and retries commands; a
  run started during concurrent QA can log `console retry` lines / `recovery: closing the chat overlay` (a command
  landing in the viewport opens the chat on Enter) and may need a re-run. `log.flushInterval 0` must not be used in
  this engine build (it stops the periodic log flush); the driver uses 0.02 s.
* `ExoSelfTest` run of 18:36: first invocation reported 3 failures in the chunk-delta persistence checks caused by a
  stale locked `Saved/SelfTestWorlds/SelfTest/c_0_0_0.exod` from a concurrent run (`MoveFile was unable to move …tmp`);
  after deleting that file the re-run reported **468 checks, 0 failures**.
* `ExoMovement::SelfTests` (20 checks: jump apex / free fall vs √(2h/g), variable cut, coyote & buffer windows, mantle
  reach / duration table, trajectory start/end/monotonicity/arc/arbitrary-yaw direction) is implemented in
  `ExoCharacterMovement.cpp` but **not yet wired** into `Tests/ExoSelfTestCommandlet.cpp` (not owned by this agent).

---

## 7. Files & integration notes

* `Source/ExoWorld/Character/ExoCharacterMovement.h/.cpp` — new: `UExoCharacterMovementComponent` (coyote, buffer,
  variable jump cut, landing / telemetry), `namespace ExoMovement` pure math + **`ExoMovement::SelfTests(TArray<FString>&
  OutPass, TArray<FString>& OutFail)`**.
  Integrator wiring: `#include "Character/ExoCharacterMovement.h"`, then
  `TArray<FString> P, F; ExoMovement::SelfTests(P, F);` and log `Check`-style pass/fail per label.
* `Source/ExoWorld/Character/ExoPlayerCharacter.h/.cpp` — constructor (`SetDefaultSubobjectClass<UExoCharacterMovementComponent>`
  + tuning, signature `AExoPlayerCharacter(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get())`),
  `CanJumpWhileFalling()`, `Landed()`, `UpdateCameraHeight` dip, `MoveForward/MoveRight` wish input,
  `JumpPressed/JumpReleased`, mantle (`UpdateMantle`, `FindMantleTarget`, `StartMantle`, `AdvanceMantle`, `FinishMantle`,
  `ResetMantleState`), `QATeleportToFeet`, `QASetLegacyMovementTuning`, QA console commands; mantle/jump assist are
  cancelled on seat / death / freeze / respawn / teleport. `AExoPlayerCharacter` remains the `DefaultPawnClass`; no
  Blueprint / asset changes.
* `Scripts/movement/qa_movement.py` — QA driver (+ `Saved/Logs/qa55_movement.log`, `qa55_movement_report.json`,
  `Docs/Screenshots/stage55_move_*.png`).
* Shared-build note: during the session several intermediate Editor builds failed in other agents' in-flight files
  (`Stage4/ExoBuildComponent.cpp` duplicate `SafeSize`, `World/ExoFarTerrainActor.cpp`,
  `Rendering/ExoMountainFog.cpp / ExoSkyVisuals.cpp / ExoTimeSubsystem.cpp`); all were resolved by their owners and the
  final `Scripts/build.ps1 -Target Editor` at 18:36 **Succeeded** (DLL newer than every Character source file).

---

## 8. Stage 5.6: прыжки из воды и подъём на постройки из воды (water jumps + water -> ledge mantle)

Follow-up request: *«Так же добавь возможность реалистичных прыжков из воды, чтобы игроки могли взбираться на постройки даже если они в воде»*. Full design, constants, state machine, self-tests and limitations: **`Docs/STAGE_5_6_WATER_MOVEMENT.md`**. Summary:

**Summary:**

* **Wading (feet <= 55 cm under)**: normal buffered / coyote / variable-height jump; take-off scaled x0.90 while the
  feet are under water (430 -> 387 cm/s, apex 76.4 cm). The 1 m lip is reachable by grounded mantle (<= 125 cm),
  water-anchored mantle or jump + air mantle (<= 118 cm).
* **Chest-deep wading (feet > 55 cm under)** and **swimming**: a fresh Space press is edge-triggered
  (`bWaterLeapPressed`). First the **water -> ledge mantle** runs (reach anchored at the WATER SURFACE: lip 35-122 cm
  above the surface, wall probes 14-118 cm above the surface, feet depth <= 135 cm, free pull-up column + landing
  capsule; arc 0.46-0.66 s in `MOVE_None`; `FinishMantle` resets the water state and hands back to `MOVE_Falling` on
  top). If no lip is grabbed, `UpdateWaterLeap` fires the one-shot **surface leap**: impulse 470 cm/s up
  (apex 112.7 cm) + 90 cm/s forward along input / facing, cooldown 0.45 s, only at the surface (head <= 55 cm under OR
  feet <= 135 cm under) and with >= 120 cm headroom; deep underwater Space still only swims up. `bWaterLeaping` makes
  `UpdateWaterMovement` skip the swim buoyancy controller while flying (normal gravity / air control); the leap ends at
  the float line, on dive, on timeout (2.5 s) or when the water state leaves Swimming. A leap next to a wall chains into
  the air / water-anchored mantle at the apex.
* Logs: `ExoMove: waterleap ...`, `ExoMove: mantle start ... fromWater=1 lip=...`.
* Self-tests: +20 `ExoMovement` checks (water leap gate / cooldown / velocities / apex, water mantle reach + duration,
  wading jump). `ExoSelfTest`: **614 checks, 0 failures**; Editor build **Succeeded**.
* **Runtime (windowed) verification was not performed** for Stage 5.6 (no game windows launched - the packaged game may
  be in use); the runtime paths are unverified in-game.
