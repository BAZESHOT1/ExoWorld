# Stage 5.6: прыжки из воды и подъём на постройки из воды (Agent MOVEMENT)

User request: *«Так же добавь возможность реалистичных прыжков из воды, чтобы игроки могли взбираться на постройки даже если они в воде»* — realistic jumps out of the water so players can climb onto structures (player-built block platforms/walls, 1 m block lips, ...) even while in the water.
platforms/walls, 1 m block lips, …) even while in the water.

Files touched (only this agent's Stage 5.5 files):
* `Source/ExoWorld/Character/ExoCharacterMovement.h` — `namespace ExoMovement::Water` constants, 6 pure functions,
  `UExoCharacterMovementComponent::WadingJumpScale`, new self-tests.
* `Source/ExoWorld/Character/ExoCharacterMovement.cpp` — pure functions, wading jump scale in `DoJump`, 20 new
  `ExoMovement::SelfTests` checks (total `ExoMovement` checks 20 → 40).
* `Source/ExoWorld/Character/ExoPlayerCharacter.h/.cpp` — water leap / water → ledge mantle state and tunables,
  `JumpPressed`, `Tick`, `UpdateMantle`, `FindMantleTarget(..., bFromWater)`, `StartMantle(..., bFromWater)`,
  `FinishMantle`, `ResetWaterState`, `UpdateWaterMovement`, new `UpdateWaterLeap`.
* Also copied/updated: `STAGE_5_5_MOVEMENT.md` (root) and `Docs/STAGE_5_5_MOVEMENT.md` with the Stage 5.6 section.

No changes to visuals, tools, mining, mallet, seat, dead-state or UI code.

---

## 1. Constants and thresholds (all overridable UPROPERTYs on `AExoPlayerCharacter`, defaults in `ExoMovement::Water`)

| Constant | Default | Meaning |
|---|---|---|
| `WadingJumpScale` (CMC) | **0.90** | Shallow-wading jump take-off multiplier while the feet are ≥ 10 cm under water (430 → 387 cm/s, apex 76.4 cm). Dry jumps unchanged (430 → 94.3 cm). |
| `WaterLeapVelocityCmS` | **470 cm/s** | One-shot surface leap vertical impulse (apex **112.7 cm** above the take-off point at g = −980). |
| `WaterLeapForwardBoostCmS` | **90 cm/s** | Small horizontal boost along the movement input, else along the control-yaw facing direction (normalised). |
| `WaterLeapCooldownSeconds` | **0.45 s** | Minimum time between two leaps (spam guard). |
| `WaterLeapMaxHeadDepthCm` | **55 cm** | "At the surface" if the head (capsule top) is at most 55 cm below the surface (negative = above water). |
| `WaterLeapMaxFeetDepthCm` | **135 cm** | … or the feet are at most 135 cm below the surface (float equilibrium: feet 110 cm below, capsule centre 20 cm below, camera ~48 cm above). |
| `WaterLeapMinHeadroomCm` | **120 cm** | Vertical line trace from the capsule top: a ceiling/bridge above blocks the leap. |
| `WaterLeapMaxDurationSeconds` | **2.5 s** | Safety timeout of the leap state. |
| `WaterMantleReachAboveSurfaceCm` | **122 cm** | Water → ledge mantle: the lip may be at most 122 cm **above the water surface** (a 1 m block lip qualifies; a 3 m wall does not). |
| `WaterMantleMinLipAboveSurfaceCm` | **35 cm** | Lower lips (banks, beaches) are not water-mantled (they are walked / waded out of). |
| `WaterMantleMinWadingDepthCm` | **50 cm** | While wading, the water-anchored mantle is only used at ≥ 50 cm depth (shallower wading uses the ground-anchored Stage 5.5 mantle). |
| Water mantle duration | 0.34 s + 1.4 ms/cm, clamp **0.46 – 0.66 s** | `ComputeWaterMantleDurationSeconds(HeightCm)`; 110 cm depth + 100 cm lip = 210 cm → **0.634 s** (land 100 cm mantle is 0.40 s). |

Water sampling used by the logic is the existing `UpdateWaterMovement` data: `WaterState` (Swimming/Wading/Dry),
`WaterSurfaceZcm`, `WaterColumnDepthCm`, `WaterFeetSubmersionCm`. Head/feet depth are computed from the capsule
(`HeadDepth = SurfaceZ − (Loc.Z + HH)`, `FeetDepth = SurfaceZ − (Loc.Z − HH)`).

---

## 2. State machine changes (`AExoPlayerCharacter`)

New state fields: `bWaterLeaping` (leap in flight, bypasses the swim velocity controller), `bWaterLeapPressed`
(edge-triggered Space press in water: set by `JumpPressed`, consumed in the same Tick, cleared after `UpdateWaterLeap`),
`WaterLeapTime`, `LastWaterLeapTime`.

### 2.1 `JumpPressed()` (Space)
| Water state | Before (5.5) | Now (5.6) |
|---|---|---|
| Dry | buffered jump | unchanged (buffered jump + coyote / cut) |
| Wading, feet ≤ 55 cm under (`WadingNoJumpSubmersionCm`) | buffered jump | unchanged **plus** ×0.90 take-off in `DoJump` (`ComputeWadingJumpVelocity`) → apex 76.4 cm; the 1 m lip is still reachable via the grounded mantle (≤ 125 cm) or jump + air mantle (≤ 118 cm) |
| Wading, feet > 55 cm under ("chest-deep") | **nothing** | `bWaterLeapPressed = true` → water → ledge mantle or surface leap (below) |
| Swimming | Space = swim up only | `bWaterLeapPressed = true` → water → ledge mantle or one-shot surface leap near the surface; **deep underwater nothing changes** (Space keeps swimming up with `SwimVerticalSpeed 200`) |

### 2.2 `Tick()` order
`UpdateWaterMovement` → `UpdateMantle(…, FrameMoveInput)` → **`UpdateWaterLeap(…, FrameMoveInput)`** → clear
`bWaterLeapPressed` → `UpdateMovementSpeed` → …

### 2.3 Water → ledge mantle (the key goal) — `UpdateMantle` + `FindMantleTarget(…, bFromWater=true)`
Trigger while in water (Swimming, or Wading at ≥ 50 cm depth) and `WaterSurfaceZcm` is valid:
* Direction: the movement input (`WishDir`) **or**, when there is no move input and a fresh Space press is pending,
  the control-yaw facing direction ("swim to the wall and press Space pulls you up").
* At-surface gate: Swimming requires `HeadDepth ≤ 55 cm` (head above or just below the surface); Wading always.
* Wall probes: horizontal line traces from the capsule axis along Dir at **14 / 30 / 48 / 66 / 84 / 102 / 118 cm
  above the WATER SURFACE** (instead of above the feet) against `ECC_WorldStatic` (same collision channel that already
  hits terrain chunks, rocks and `AExoStructureActor` ISM block meshes on land); same surface-gap rule (closest gap
  ≤ 12 cm → pressed against the wall).
* Top surface: capsule shape (`R−1.5`, `HH−2.5`) dropped from `surface + 122 + 30 cm` down to `surface + 35 cm`;
  the first hit must be a walkable top (`normal.Z ≥ cos 52°`) with lip height in **[35, 122] cm above the surface**.
* Free space: the pull-up column above the head at the current XY (`TopZ + 3`) and the landing capsule at the inward
  offsets `{R+8, R, R−10}` from the wall face must be free of `WorldStatic` overlap (walls without space on top, low
  bridges/ceilings above the lip are rejected).
* Feet depth: `WaterMantleReachOk(lip, feetDepth)` requires `feetDepth ≤ 135 cm` → **no water mantle from deep
  underwater** (there Space only swims up until the head reaches the surface zone; then the next press can pull up/leap).
* `StartMantle(Target, bFromAir=false, bFromWater=true)`: sets `bMantling = true`, **clears `bWaterLeaping`**, stops
  motion, `MOVE_None` (so `UpdateWaterMovement` early-outs and neither swim buoyancy nor wading gravity touches the
  capsule), and runs the existing `AdvanceMantle` arc (`EvaluateMantleFeet`: ease-out rise straight up along the wall
  from the submerged feet to `TopZ + 3`, then smoothstep slide over the lip onto the validated landing point with the
  6 cm hop arc) with the longer water duration (0.46–0.66 s). Rotation untouched. Logs
  `ExoMove: mantle start … fromWater=1 lip=<cm above surface> water=<state> …` and `ExoMove: mantle done …`.
* `FinishMantle()`: places the capsule on the top (feet `TopZ + 0.8`), velocity 0; if `WaterState != Dry` calls
  `ResetWaterState(false)` (WaterState = Dry, GravityScale 1.0, GroundFriction / Braking / MaxAcceleration restored from
  `Base*`, leap flags cleared), then `SetMovementMode(MOVE_Falling)` → the stock floor check switches to Walking on the
  ledge; the next water tick re-samples the dry spot. The player ends standing on the structure with normal land
  movement (land mantle, jump, coyote, buffer all work again).
* Wading: `UpdateMantle` first tries the water-anchored path (when ≥ 50 cm deep), then the normal Stage 5.5 feet-anchored
  path (grounded 125 cm / air 118 cm) — so a block sitting on the bed next to a wading player is handled by the land
  mantle as before.

### 2.4 One-shot surface leap — `UpdateWaterLeap` + `UpdateWaterMovement`
`UpdateWaterLeap` runs after the mantle in the Tick; it acts only when the Space press did **not** start a mantle:
1. `CanWaterLeap(true, headDepth, feetDepth, bUnderCeiling, Now, LastLeapTime)`:
   `!bUnderCeiling && (headDepth ≤ 55 || feetDepth ≤ 135) && (Now − LastLeapTime ≥ 0.45 s)`.
   Deep underwater / under a ceiling / during the cooldown → returns; Space keeps its swim-up behaviour (`bJumpHeld`).
2. Leap: `Velocity = ComputeWaterLeapVelocity(Dir, 90, 470)` (mostly vertical, small boost along input or facing),
   `GravityScale = 1.0`, `BrakingDecelerationFlying` / `MaxFlySpeed` restored, `SetMovementMode(MOVE_Falling)`,
   `ResetJumpAssist()` before and after (no variable-height cut, no air jump / double jump out of a leap),
   `bWaterLeaping = true` while `WaterState` is still `Swimming` (deep water), `LastWaterLeapTime = Now`.
   Logs `ExoMove: waterleap … vz=470 vy=.. vx=.. apex=113 cm headDepth=.. feetDepth=.. surfaceZ=.. feetZ=..`.
3. While `bWaterLeaping` and `WaterState == Swimming`, the swim branch of `UpdateWaterMovement` skips the manual
   buoyancy / swim velocity controller and lets normal `PhysFalling` (9.81 m/s² gravity, air control 0.36) run; it only
   keeps the water sampling / bob decay. The leap ends when
   * the capsule falls back to the float line (`Loc.Z ≤ SurfaceZ − 20 + 4` and `Vz ≤ 20`) → `EnterSwimming(Move)`
     (MOVE_Flying, GravityScale 0, impact absorb ↓330 cm/s, 12 % horizontal bleed) and the normal swim logic continues
     in the same frame; or
   * Ctrl/C is held (dive) → `EnterSwimming`; or
   * the 2.5 s safety timeout expires → `EnterSwimming`; or
   * the water state machine leaves `Swimming` (flying over / landing on a shallow shelf, a bank or the top of a
     structure): every `NewState != PrevState` transition clears `bWaterLeaping`, so the leap simply becomes normal
     Falling / Walking physics on land (`ExitSwimming` restores GravityScale and caps stored upward swim velocity).
4. Wading leap (chest-deep, feet on the bed): `bWaterLeaping` stays false; the impulse leaves the ground through
   `MOVE_Falling` and the normal wading branch handles gravity (slightly buoyant) and water drag on descent, then the
   stock floor check lands the player back on the bed. The same `CanWaterLeap` gate applies (feet ≤ 135 cm under).
5. Chaining with the mantle: a leap next to a wall can trigger the **air mantle** when the feet come within reach of the
   lip — the existing Stage 5.5 air path (≤ 118 cm above the feet) for dry/shallow columns and the water-anchored path
   (≤ 122 cm above the surface) while still over deep water (`WaterState == Swimming`). Feet at the leap apex are
   ≈ 3 cm above the surface (float feet −110 cm + 112.7 cm), i.e. the apex head is ≈ 1.8 m above the water, and a 1 m
   lip is 97 cm above the apex feet → inside both reaches.
6. Guards: `JumpPressed` requires `CanProcessInput()` and `!bMovementFrozen` (dead / seated / menu excluded);
   `UpdateWaterLeap` also returns while `bMantling` / dead / seated / frozen; `ResetWaterState` (teleport, respawn,
   freeze, seat, death) clears `bWaterLeaping`, `bWaterLeapPressed`, `WaterLeapTime`, `LastWaterLeapTime`.
   Swimming speed, buoyancy, currents, dive, swim-up and the wading slowdown / current push are unchanged.

---

## 3. Selftests (`ExoMovement::SelfTests`, wired in `Tests/ExoSelfTestCommandlet.cpp`)

New pure functions (all in `namespace ExoMovement`):
`CanWaterLeap(...)`, `ComputeWaterLeapVelocity(...)`, `WaterLeapApexHeightCm(...)`, `WaterMantleReachOk(...)`,
`ComputeWaterMantleDurationSeconds(...)`, `ComputeWadingJumpVelocity(...)`.

20 new checks (20 → 40 `ExoMovement` checks), among them:
* `Water math: surface float (head -70 cm, feet +110 cm) can leap`; `head 30 cm under the surface … can still leap`;
  `deep underwater (head 90 / 150 cm under, feet 270 / 330 cm) cannot leap`; `no leap under a ceiling … and no leap
  outside water`; `leap cooldown 0.45 s (blocked at 0.30 / 0.44 s, allowed at 0.45 s; world-time reset never blocks)`.
* `leap impulse 470 cm/s -> apex 112.7 cm above the take-off point (~1.1 m)`; `leap velocity = 470 cm/s up + 90 cm/s
  along the normalised facing/input direction`; `leap with no input/facing is purely vertical`; `leap boost stays small
  (<= 120 cm/s) and the leap apex exceeds the normal 430 cm/s jump apex`.
* `a 1 m block lip (100 cm above the surface) is a valid water-mantle target`; `water-mantle lip range is 35 .. 122 cm
  above the surface (34 / 123 rejected)`; `no water mantle from deep underwater (feet 170 cm under) / for a 3 m wall
  (300 cm lip); chest-deep wading (feet 60 cm under) qualifies`; `water pull-up duration for 110 cm feet depth + 100 cm
  lip = 0.634 s (slower than the 0.40 s land mantle, clamped 0.46..0.66 s)`.
* `wading jump (60 cm deep) = 430 x 0.90 = 387 cm/s -> apex 76.4 cm`; `dry feet keep the full 430 cm/s jump; a 1 m lip
  is reachable from wading by jump + air mantle (100 <= 118) and by the water-anchored mantle`.

Verification run:
* Editor build `ExoWorldEditor Win64 Development` (`$env:UE_SDKS_ROOT='D:\BuildTools'; Build.bat … -WaitMutex -FromMsBuild
  -NoHotReload`): **Succeeded**.
* Headless `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash`: **614 checks,
  0 failures** (all `Water math` checks PASS).

---

## 4. Limitations / not runtime-verified

* **No windowed / in-game QA was run for Stage 5.6** (the packaged game may be in use by the player; per instruction no
  game windows were launched). Only the pure math is covered by the headless self-test; the runtime paths
  (`UpdateWaterLeap`, water-anchored `FindMantleTarget`, `bWaterLeaping` bypass in `UpdateWaterMovement`, `JumpPressed`
  routing, `FinishMantle` water exit) compile and were reviewed but are **unverified at runtime**.
* Mantle still runs on the locally controlled pawn only (standalone / listen host / owning client); dedicated-server
  remote-pawn behaviour is untested, exactly as in Stage 5.5.
* Water → ledge mantle only accepts a **walkable** top surface 35–122 cm above the water surface while the body is at
  the surface (feet ≤ 135 cm under). A 3 m wall, a lip > 1.22 m above the water, deep-underwater presses (head > 55 cm
  and feet > 135 cm under) and low ceilings over the lip are rejected by design. A 1 m block lip sitting on a deep bed
  qualifies; a lip only 20–30 cm above the water is left to the normal wade/step-out rules.
* The leap lifts the feet only ≈ 3 cm above the water surface at the apex (float feet are 110 cm under water + 112.7 cm
  impulse); getting onto a 1 m structure therefore relies on the mantle (direct water-anchored pull-up, or leap → air
  mantle at the apex), not on landing on top by ballistic flight alone.
* Wading jumps are scaled ×0.90 while the feet are ≥ 10 cm under water; chest-deep wading (feet > 55 cm under) has no
  ground jump (same rule as before) — Space there triggers the surface leap / water mantle instead.
* The existing QA console hooks (`ExoMove.Trace/Info/QAPad/QASwim`) and the windowed driver
  `Scripts/movement/qa_movement.py` are unchanged; new log lines `ExoMove: waterleap …` and
  `ExoMove: mantle start … fromWater=1 lip=…` are emitted for future QA (e.g. `QASwim` + `QAPad` next to water).
