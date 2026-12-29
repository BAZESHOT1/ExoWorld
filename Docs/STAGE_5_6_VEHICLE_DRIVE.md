# Stage 5.6 — Vehicle driving input from the pilot seat (Agent VEH-DRIVE)

Client-side driving input for wheel / track structures, entered from the existing pilot seat (`pilot_seat`).
Files touched: `Source/ExoWorld/Character/ExoPlayerController.h`, `Source/ExoWorld/Character/ExoPlayerController.cpp`.

## Controls (while seated in a structure that has at least one complete wheel or track block)

| Key | Action | Request field |
| --- | --- | --- |
| `W` / `Up` | Throttle forward (+1) | `FloatA = +1` |
| `S` / `Down` | Throttle reverse (-1) | `FloatA = -1` |
| `A` / `Left` | Steer left (+1) | `FloatB = +1` |
| `D` / `Right` | Steer right (-1) | `FloatB = -1` |
| `Space` | Brake / handbrake (0..1) | `FloatC = 1` |
| `F` | Stand up (existing seat interaction) → neutral request | — |

- Opposite keys together cancel out (W+S = 0, A+D = 0). `Shift` / `Ctrl` are intentionally NOT used (free for sprint/boost or flight).
- Keys are read with `IsInputKeyDown` in `AExoPlayerController::PlayerTick` → `UpdateVehicleDrivingInput(DeltaSeconds)` (runs even while the seated pawn is input-locked).
- Driving works while the pilot panel is open (the normal state when seated) and while no panel is open. Driving is blocked (and neutralized) only while chat input is open, the pause menu / main menu is visible, or the world is paused. `IsGameplayInputBlocked()` is deliberately not used because it includes the pilot panel.

## Request / send cadence

- Request: `FExoConRequest { Type = EExoConRequestType::VehicleInput (21); A = StructureId; FloatA = throttle (-1..1); FloatB = steer (-1..1, + = left); FloatC = brake (0..1); }` via `UExoConstructionSubsystem::SendRequest(this, Req)` (server RPC on clients, direct apply on the listen host / standalone).
- Any change of the `(throttle, steer, brake)` tuple is sent immediately.
- While any value is non-zero, a keepalive is sent every 0.15 s (well below the server timeout). While all values are zero, exactly one neutral request is sent on release and then silence (no neutral spam).
- Structure id `A` is always the currently seated structure (`SeatedStructureId`).
- `FloatB` / `FloatC` are written through a small detection helper (`SetVehRequestInput` in the anonymous namespace) so the controller keeps compiling while `FExoConRequest::FloatB/FloatC` are being added in parallel; once the fields exist they are always filled.

## Neutralization / lifecycle

- One neutral request (`FloatA = FloatB = FloatC = 0`) to the last structure that received non-neutral input is sent when:
  - the player stands up (`VehDrive: neutral (stood up) structure N`), dies (`neutral (dead)`), or dismounts;
  - chat input / pause / main menu captures the keyboard (`neutral (input blocked)`);
  - the seated structure changes (`neutral (seat changed)`);
  - the seated structure has no vehicle parts any more (`neutral (no vehicle parts)`).
- Cache: the seated structure is scanned for at least one complete block whose `ExoBlocks::Find(DefId)->Family` is `Wheel` or `Track` (equivalent to `ExoVeh::IsVehicleFamily`; inlined to avoid a link dependency on the vehicle physics module). The cache refreshes every 0.5 s and immediately when the seated structure id changes.
- Structures without wheels/tracks (plain pilot seats) produce zero requests — existing creative-flight, seated and chat logic is unchanged. `UpdateGamemodeFlight` still returns early while seated.

## Logging (Log level, transitions only — no per-tick spam)

- `VehDrive: structure %d input throttle=%.0f steer=%.0f brake=%.0f (seated block %d)` — when the tuple changes to non-neutral.
- `VehDrive: structure %d input neutral (seated block %d)` — keys released while seated.
- `VehDrive: neutral (<reason>) structure %d` — stood up / dead / input blocked / seat changed / no vehicle parts.

## Validation & timeouts (server side, contract in `Construction/ExoVehicleTypes.h`)

- `ExoVeh::InputTimeoutSec = 0.45 s`: if no new `VehicleInput` request arrives for the seated driver, the server decays throttle / steer / brake to neutral. The 0.15 s keepalive keeps inputs alive while keys are held.
- The server validates that the sending controller is seated in structure `A` and applies the inputs; a client cannot drive a structure it is not seated in.

## Limitations / unverified

- Digital keyboard input only (throttle ∈ {-1, 0, +1}, steer ∈ {-1, 0, +1}, brake ∈ {0, 1}); no gamepad axis / analog ramping yet.
- No local prediction or HUD speedometer here — motion and telemetry come from the server (`VehicleSync` event, handled by the vehicle physics/UI agents).
- Runtime behavior (actual driving, panel focus edge cases) was not exercised in a windowed game session; only the Editor build was verified.
