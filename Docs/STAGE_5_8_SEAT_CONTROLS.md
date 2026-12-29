# Stage 5.8 — Pilot seat controls (Agent SEAT-CTRL)

Scope: pilot seat free mouse look, sitting facing the seat forward, `K` toggle for the pilot control panel + seated HUD
hint, and the input layer for WASD driving of both wheel and track vehicles. The vehicle physics / steering / tuning
backend (`Construction/ExoVehiclePhysics.*`, `ExoVehicleTypes.h`, `ExoGridMath.*`, `ExoStructureActor.*`,
`ExoBuildComponent.*`, vehicle regions of `ExoConstructionSubsystem.cpp`, vehicle tab of `SExoBasePanel.cpp`) belongs
to Agent VEH-TRACK and was not modified here.

## User feedback addressed

- «Я не могу крутить камерой в кресле пилота, а так же я сажусь в кресло пилота в таком же направлении что и было когда я стоял около него чтобы сесть»
- «добавь кнопку открытия меню управления когда я в кресле пилота на K»
- «Я не могу поворачивать гусеницами - исправь это (Нужно управление WASD и для построек с гусеницами, и для построек с колёсами…)»

## Root causes

1. **No mouse look while seated.** `AExoPlayerCharacter::TurnInput` / `LookUpInput` start with
   `if (Value == 0 || !CanProcessInput() || !Controller) return;` and `CanProcessInput()` returns `false` whenever
   `bSeatedState` is true (that gate exists so WASD / jump / mine / build do not fire while sitting). The look axes
   are bound to the same input component, so every mouse delta was dropped in the seat. The camera itself
   (`UCameraComponent` attached to the capsule, `bUsePawnControlRotation = true`) was never broken — it just never
   received rotation changes.
2. **Sitting kept the standing orientation.** The sit path (`UExoConstructionSubsystem::HandleRequestServer` →
   `SetActorLocation(SeatEye - CamZ)`) only moved the pawn; nothing set the control rotation or the actor yaw to the
   seat. The camera therefore kept looking in whatever direction the player had when pressing F near the seat.
3. **No K handling existed** (grep `EKeys::K`: no bindings anywhere). The pilot panel was auto-opened on sit by
   `Client_OnPilotSeatChanged` and could only be closed (Esc / panel X). With the panel open the UI is in
   `FInputModeGameAndUI` (cursor visible) and `SetIgnoreLookInput(true)` — expected while the panel is open; once
   closed, the input mode returns to `GameOnly`, but root cause 1 still blocked look.
4. **Tracks at the input layer.** `UpdateVehicleDrivingInput` already accepted `Wheel || Track` in its inlined scan and
   sent one `(throttle, steer, brake)` tuple for any seated structure; the input layer does not distinguish wheel and
   track vehicles and nothing in it gates tracks. The track complaint is a server physics / steering issue (VEH-TRACK),
   not an input gate. The scan / key combine were refactored onto pure, self-tested helpers so the input layer contract
   (complete Wheel **or** Track -> drivable, A/D reach the server for track-only structures) is pinned by tests.

## New look / snap logic

### Seat frame
Seat forward = the seat block's `+X` rotated by its `LocalRot`, then by the structure world rotation:
`SeatForwardWorld = S.Rotation * Block.LocalRot * (1,0,0)` — the same axis as `ExoVeh::ComputeSeatFrameLocal` /
`SeatFrameFromBlock`. Only the horizontal projection (yaw) is used, so the camera turns with the vehicle yaw while the
horizon stays level (suspension roll / pitch do not tilt the view).

### Relative look state (`AExoPlayerController`)
- `SeatedLookOffset` (`ExoSeat::FLookOffset{ YawDeg, PitchDeg }`) — mouse look relative to the seat forward.
- `SeatedSeatYawDeg` — current seat world yaw; `bSeatedViewActive` — view snapped to a valid seat frame.
- `AddSeatedLookInput(dYaw, dPitch)` — called from the character's look axes while seated; clamps pitch to ±85°
  (`ExoSeat::LookPitchLimitDeg`, same as `LookPitchLimitDegrees`), wraps yaw. Mouse sensitivity is the same
  `GetMouseSensitivityCached()` multiplier used by the walking look; `AddYawInput` multiplies by
  `InputYawScale_DEPRECATED = 1.0`, so `Value * sensitivity` is the identical angular delta.
- `UpdateSeatedCamera(DeltaSeconds)` — first call in `PlayerTick`, every frame while seated (owner local):
  1. reads the seat world yaw from the current structure transform (`S.Rotation`, which the vehicle physics updates
     every step, including yaw while steering);
  2. `SetControlRotation(ComposeSeatedView(SeatYaw, SeatedLookOffset))` → control rotation = **current** seat frame
     yaw + relative look offset. Rotating the vehicle rotates the camera with it; looking around never drifts in world
     space and never needs a per-tick delta accumulator;
  3. keeps the body capsule facing the seat forward (`SetActorRotation(0, SeatYaw, 0)`) — the capsule does not spin with
     the head;
  4. places the pawn at `ExoDyn::ComputeSeatEyeWorld(S, Block, Def) - CrouchedCameraZ` (threshold 0.5 cm) so the camera
     follows the moving / rotating seat eye point. On the listen host the server's `UpdateSeatedRiders` already does
     the same each tick (this is then a no-op); on a remote owning client it keeps the camera glued to the synced
     structure frame.
- Driving input is independent: `UpdateVehicleDrivingInput` reads raw `W/S/A/D` / arrows / Space and sends them in the
  seat/vehicle frame (`VehicleInput`), never through the camera yaw. Looking around while driving does not change
  throttle or steer.

### Sit snap (local owner and remote owner)
`Client_OnPilotSeatChanged(true, sid, bidx)` → `BeginSeatedView(Char)` (before `SetSeatedState(true)`):
- `SeatedLookOffset = (0, 0)`, control rotation = `FRotator(0, SeatYaw, 0)` (seat forward, level);
- `Char->SetSeatedViewFacing(true)`: saves and clears `bUseControllerRotationYaw` so
  `APlayerController::UpdateRotation → APawn::FaceRotation` no longer spins the actor with the look yaw;
- actor rotation = `(0, SeatYaw, 0)` — body faces the seat forward.
If the structure data is not available at that instant the snap is retried on the next `UpdateSeatedCamera` tick
("deferred sit snap" log line).

Server proxy of a remote client: `SetSeatedState_Server` / `Tick → UpdateSeatedProxyFacing` face the proxy pawn along
the seat forward (and keep it aligned while the vehicle turns) so other clients see the player seated facing the pilot
direction.

### Stand-up
`Client_OnPilotSeatChanged(false, …)` → `EndSeatedView(Char)` (before `SetSeatedState(false)`):
- control rotation = `ResolveStandView(SeatYaw, LookOffset)` = yaw `SeatYaw + LookYawOffset` (the last horizontal look
  direction; no sideways view jump), pitch levelled to 0, roll 0;
- `Char->SetSeatedViewFacing(false)` restores the saved `bUseControllerRotationYaw` (true) and the actor is rotated to
  that yaw, so the walking body follows the view again.
- `SetSeatedState(false)` also calls `SetSeatedViewFacing(false)` as a safety net (death / respawn / lost seat paths
  all go through `Client_OnPilotSeatChanged(false)`).
- `AExoPlayerCharacter::CanProcessInput()` still returns false while seated: walking input, jump, mine, build stay
  gated; only the look axes have a seated branch (`CanLookAroundSeated()` = local, not dead, seated, and
  `!PC->IsGameplayBlockedByUI()`). With the pilot panel open (or inventory / chat / pause / spawn select) look input is
  ignored, which matches the panel modal state (cursor visible, `SetIgnoreLookInput(true)`).

## K key: pilot panel toggle + HUD hint

`UExoUISubsystem::Tick` (Gameplay branch, next to the seated `F` stand-up poll):
- if the local player is seated and `PC->WasInputKeyJustPressed(EKeys::K)`:
  `ExoSeat::ResolvePilotPanelKey(Ctx)` → `OpenPilotPanel(SeatedStructureId, SeatedBlockIndex)` when closed,
  `ClosePilotPanel()` when open.
- Blocking rules in the pure state machine: not seated / key not pressed / dead → nothing; chat input (only gameplay
  text entry), pause menu, main menu, spawn select → nothing; panel open → Close; panel closed but inventory /
  control panel / base panel open → nothing; otherwise Open.
- K is not bound to any action in `SetupInputComponent` (no conflict with I/E/B/F/Enter/1..8/F1..F12).
- Key routing: with the pilot panel open the focused `SExoBasePanel` only consumes Esc and 1..5 and returns
  `FReply::Unhandled()` for K; the event bubbles to the viewport `SViewport` (ancestor of the viewport overlay widget
  tree) → `GameViewportClient::InputKey` → `PlayerInput`, so `WasInputKeyJustPressed(K)` is true in both states.
- `OpenPilotPanel` / `ClosePilotPanel` call `ApplyInputMode()`: panel open → `GameAndUI`, cursor visible, widget focus,
  `SetIgnoreLookInput/MoveInput(true)`, `FlushPressedKeys()`; panel closed → `GameOnly`, cursor hidden, look/move
  un-ignored, focus back on the game viewport. `FlushPressedKeys` clears the K press edge, so holding K cannot
  re-toggle on the next frame. Driving keys stay raw (`IsInputKeyDown`) and work with the panel open or closed, as
  before; chat / pause / main menu still neutralize and block driving.
- Sitting down still auto-opens the panel (`Client_OnPilotSeatChanged`); the player closes it with K (or Esc / X) and
  re-opens it with K.

HUD (`SExoHud::PaintSeatedHint`, shown only while seated with the panel closed and no other modal):
- seat pill now reads `F / Esc — покинуть кресло · K — панель управления` (EN: `leave seat · K — controls`);
- the driving strip hint adds `· K — панель` (`· K — panel`).

## WASD for wheels and tracks (input layer)

`AExoPlayerController::UpdateVehicleDrivingInput`:
- vehicle-part cache now built with `ExoSeat::HasCompleteVehicleParts(TArray<FVehiclePartProbe>)` — one complete
  `EExoBlockFamily::Wheel` **or** `EExoBlockFamily::Track` block makes the seated structure drivable; incomplete
  blocks, other families and plain pilot seats are rejected (cache refresh 0.5 s / on seat change, as before);
- keys combined with `ExoSeat::CombineDriveInput(FDriveKeys)` — W/Up `+1` throttle, S/Down `-1`, A/Left `+1` steer
  (left), D/Right `-1`, Space `1` brake, opposite keys cancel to 0 (brake still applies);
- the same tuple is sent for wheel and track vehicles with the 0.15 s keepalive, sent immediately on change, one
  neutral request on release / stand-up / seat change / death / UI capture (`ExoSeat::NeutralDriveInput()` = (0,0,0)),
  and no packets for a seat without complete wheel/track parts.
- Server-side integration of Steer for tracks (differential / pivot steering) is VEH-TRACK's `ExoVehiclePhysics` /
  `ExoConstructionSubsystem` region; this change guarantees the input layer never gates tracks out and delivers A/D.

## Pure helper + self-tests

New header `Source/ExoWorld/Character/ExoSeatControl.h` (`#pragma once`, `CoreMinimal.h` only, everything `inline`,
namespace `ExoSeat`):
- `NormalizeYawDeg`, `ForwardYawDeg`, `SeatWorldForwardYawDeg`
- `FLookOffset`, `ClampPitchDeg`, `ClampLookOffset`, `ComposeSeatedView`, `ExtractLookOffset`, `ApplyLookDelta`,
  `ResolveSitView`, `ResolveStandView`, `ResolveStandViewFromControl`
- `EPilotPanelKeyAction`, `FPilotPanelKeyContext`, `ResolvePilotPanelKey`
- `EVehiclePartFamily`, `IsVehiclePartFamily`, `FVehiclePartProbe`, `HasCompleteVehicleParts`
- `FDriveKeys`, `FDriveInput`, `CombineDriveInput`, `NeutralDriveInput`
- `ExoSeat::SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)` — 13 checks:
  1. seat forward yaw from seat `LocalRot` 0/90/180/270 → 0/90/180/-90 (seat mesh +X = look);
  2. seat world forward = structure yaw + seat local yaw (wraps ±180), tilted vectors project to horizontal, vertical falls back;
  3. sit snap = seat forward yaw, pitch 0, roll 0 (normalized);
  4. seated look = seat yaw + relative offset (compose/extract round-trip); vehicle yaw delta rotates the camera by the same delta;
  5. look deltas accumulate in the seat frame, yaw wraps, pitch clamps to ±85°;
  6. zero offset looks along the current seat forward, level;
  7. stand-up keeps the view yaw (seat yaw + look yaw), levels pitch to 0, wraps yaw (plus fallback from control rotation);
  8. K while seated toggles the panel (closed → Open, open → Close);
  9. K does nothing when not seated / not just pressed / dead;
  10. K blocked by chat / text entry / pause / main menu / spawn select / inventory / control panel / base panel;
  11. vehicle-part scan accepts complete Wheel and Track, rejects none / incomplete / other-family;
  12. WASD combine → W (1,0,0), S (-1,0,0), A (0,1,0), D (0,-1,0), W+A (1,1,0), S+D+Space (-1,-1,1);
  13. opposite keys cancel throttle/steer to 0 (brake still applies); no keys and stand-up neutralization give (0,0,0).

### Integrator wiring
`Tests/ExoSelfTestCommandlet.cpp` was **not** left modified (per the "avoid" rule). To include the checks in the
headless run, add:
```cpp
#include "Character/ExoSeatControl.h"
```
and inside the Stage 5.5 helper block (after `ExoVeh::SelfTests(P55, F55);`):
```cpp
ExoSeat::SelfTests(P55, F55); // Stage 5.8 pilot seat controls: look/snap/K toggle/vehicle parts/WASD
```
(Verified with this call added temporarily: 13/13 `ExoSeat:` checks PASS; the temporary lines were then removed.)

## Files changed

| File | Change |
| --- | --- |
| `Character/ExoSeatControl.h` (new) | pure helpers + `ExoSeat::SelfTests` (13 checks) |
| `Character/ExoPlayerController.h` | includes `ExoSeatControl.h`; `AddSeatedLookInput`, `IsSeatedViewActive`, `GetSeatedLook*OffsetDeg`; private `UpdateSeatedCamera`, `ComputeSeatedWorldYaw`, `BeginSeatedView`, `EndSeatedView`, `UpdateSeatedProxyFacing`; members `bSeatedViewActive`, `SeatedSeatYawDeg`, `SeatedLookOffset`, `SeatedLookPitchLimitDeg` |
| `Character/ExoPlayerController.cpp` | `PlayerTick` → `UpdateSeatedCamera`; `Tick` → `UpdateSeatedProxyFacing` (server proxy); `SetSeatedState_Server` / `Client_OnPilotSeatChanged` call `BeginSeatedView` / `EndSeatedView`; new seated view functions; `UpdateVehicleDrivingInput` parts scan + key combine via `ExoSeat` helpers |
| `Character/ExoPlayerCharacter.h` | `SetSeatedViewFacing`, `IsSeatedViewFacing`, `CanLookAroundSeated`, `bSeatedFacingActive`, `bSeatedSavedUseControllerYaw` |
| `Character/ExoPlayerCharacter.cpp` | `TurnInput` / `LookUpInput` seated branch → `AddSeatedLookInput(Value * sensitivity, …)`; `CanLookAroundSeated`, `SetSeatedViewFacing`; `SetSeatedState(false)` restores facing as a safety net |
| `UI/ExoUISubsystem.cpp` | include `ExoSeatControl.h`; `Tick` K toggle via `ExoSeat::ResolvePilotPanelKey` → `OpenPilotPanel` / `ClosePilotPanel` |
| `UI/SExoHud.cpp` | `PaintSeatedHint`: seat pill adds `K — панель управления` / `K — controls`; driving strip hint adds `K — панель` / `K — panel` |
| `Docs/STAGE_5_8_SEAT_CONTROLS.md` | this document |

Not changed: `Stage4/ExoInteraction.*` (sit prompt/rule already correct), `Character/ExoCharacterMovement.*`,
`Construction/*` (server sit / `UpdateSeatedRiders` / vehicle physics), `UI/SExoBasePanel.cpp` (K stays unhandled by
the panel and is handled in the subsystem).

## Verification

- Editor build (`Build.bat ExoWorldEditor Win64 Development …`): result recorded in the hand-off report; transient
  failures came from other agents' in-flight files (`Construction/ExoConstructionSubsystem.cpp` missing
  `FExoBlockFootprint` early on, then `Construction/ExoStructureLights.cpp` missing `LightsNoonEnv`), never from the
  files above (the unity chunks containing all six modified `.cpp` files compiled cleanly).
- Headless `ExoSelfTest` (with the temporary wiring): `ExoSeat:` 13/13 PASS; overall run `713 checks, 5 failures` —
  the 5 failures are other agents' in-flight rows: 3 × Stage 5 structures footprint tests
  (`ExoStructure*`/`ExoStructureOps*`), 1 × Stage 5.6 vehicle Ackermann steering test (`ExoVeh`), 1 × Cine backdrop day
  (`ExoCine`). None are in seat / pilot seat checks.

## Not verified at runtime (no windowed game / editor launched — user was playing)

- Actual mouse-look feel in the seat (sensitivity parity with walking, pitch clamp feel, no jitter while the vehicle
  moves/turns), and that the camera turns smoothly with the vehicle while steering.
- Visual sitting orientation (view and body facing the seat forward for seats rotated 0/90/180/270 in a structure, and
  for a rotated structure), stand-up view continuity (yaw kept, pitch levelled).
- K in every UI state on the real input stack: panel closed → opens; panel open (widget focused) → closes; K while
  chat / pause / inventory / control panel / base panel open ignores; K does not leak into any other action; cursor /
  mouse capture transitions behave as before.
- Driving while looking around (WASD tuple unchanged by camera yaw), driving with the panel open vs closed.
- Track-only vehicle receiving A/D from the input layer end-to-end (the input code path is covered by unit checks; the
  server-side track steering itself is VEH-TRACK's and its Ackermann selftest row was red in the last run).
- Remote client (non-host) seated camera follow and proxy body facing (logic is in place: `UpdateSeatedCamera` places
  the pawn from the synced structure and `UpdateSeatedProxyFacing` aligns the server proxy).
