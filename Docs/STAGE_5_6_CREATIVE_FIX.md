# Stage 5.6 hotfix — creative flight crash, creative instant build, owner-only commands

## 1. CRASH: creative double-tap Space → EXCEPTION_STACK_OVERFLOW

### Root cause
`AExoPlayerController::UpdateGamemodeFlight()` detected the double Space tap and called `ToggleCreativeFlight()`, which
called `UpdateGamemodeFlight(0.0f)` to refresh the movement mode in the same frame **before** clearing
`LastSpaceTapTime`. In the nested call the engine still reported `WasInputKeyJustPressed(SpaceBar)` (the engine's
just-pressed edge cannot be cleared from game code) and `Now - LastSpaceTapTime` was still <= 0.35 s, so
`ToggleCreativeFlight()` was called again → `UpdateGamemodeFlight(0)` → … infinite mutual recursion until the stack
overflowed (packaged crash dump `CrashContext.runtime-xml`: hundreds of repeated `UpdateGamemodeFlight` frames).

### Fix (`Character/ExoPlayerController.h`, `Character/ExoPlayerController.cpp`)
- Added member `bool bInCreativeFlightToggle = false;` (header, ~line 980) as a re-entrancy guard.
- `ToggleCreativeFlight()` (cpp ~line 5547):
  - returns early if the guard is already set;
  - sets `LastSpaceTapTime = -100.0` **before** the refresh call (closes the double-tap window);
  - sets the guard around `UpdateGamemodeFlight(0.0f)` and clears it afterwards.
- `UpdateGamemodeFlight()` (cpp ~line 5608): double-tap detection is skipped while the guard is set, but the function
  does **not** return early — it still applies the flight state (engages / disengages MOVE_Flying, gravity, velocity,
  logs `Creative flight ON (...)` / `Creative flight OFF (...)`).
- Also reset `LastSpaceTapTime = -100.0` after the refresh calls in `SetGamemodeServer()` (host local branch) and
  `OnRep_Gamemode()` so a mode-switch refresh can never chain into a toggle.
- On a double-tap the detected window is cleared before toggling (`LastSpaceTapTime = -100.0`).

### Recursion audit (other paths)
- `ToggleCreativeFlight()` is only called from the double-tap detection in `UpdateGamemodeFlight()`; the guard blocks
  any nested call.
- `SetGamemodeServer()` → `UpdateGamemodeFlight(0)` is called from `/gamemode` / `ExoGamemode` (never from the tick's
  Space path); it only reaches `ToggleCreativeFlight()` if Space was just pressed in that same frame, and the guard is
  not entered from there — additionally `LastSpaceTapTime` is cleared right after, so no repeat.
- `OnRep_Gamemode()` → `UpdateGamemodeFlight(0)` runs on the owning client only (`IsLocalController()`); same as above.
- `ApplyServerPawnGamemodeMode()` is authority-only and returns for local controllers; it never calls
  `UpdateGamemodeFlight()`.
- `UpdateGamemodeFlight()` → `SetSpectatorNoClipLocal()` only toggles collision; no path back to the controller.
- `Server_SetCreativeFlying()` only sets the server flag + `ApplyServerPawnGamemodeMode()`; packets to the server
  (`Server_SetCreativeFlying`) are unchanged.

### Behaviour
- Double-tap Space in Creative toggles flight ON once (logs `Creative flight ON (...)` once and `Creative flight ON.`);
  the second double-tap toggles it OFF (logs `Creative flight OFF (...)` / `Creative flight OFF.`).
- Flight input (WASD / Space up / Ctrl down / Shift sprint) unchanged; works in standalone and on a listen host, and
  remote clients still notify the server via `Server_SetCreativeFlying`.

## 2. Creative blocks are placed already complete

### What was verified as already correct
- `UExoConstructionSubsystem::HandlePlaceBlock()` (Construction/ExoConstructionSubsystem.cpp):
  - new-structure path (~lines 1331–1448): `bCreative = PC->IsCreative()`; skips frame-cost check and consumption; creates
    the block with `MakeBlockInstance(..., bCreative ? 100 : 0, ...)`; `MakeBlockInstance` clamps/writes `Progress = 100`;
    rebuilds the power/power graph (`ExoPower::RebuildComponents` + `RebuildStructureGraph`); logs
    `Con: PlaceBlock creative: structure=%d '%s' block=0 progress=100 (free, instant, no frame cost consumed; player %d).`
  - existing-structure path (~lines 1451–1553): same `bCreative ? 100 : 0`, same log with the real block index;
  - `MergeAdjacentStructures()` → `BroadcastStructureSync()` (full StructureSync JSON snapshot including
    `progress`, see `ExoConstructionPersistence.cpp` line 347/622) is emitted on both paths, so the host actor
    (`SyncStructureActor`, follows `S->Version` each tick) and remote clients (`HandleEvent` → `SyncStructureActor`)
    receive Progress 100. `AExoStructureActor::SyncFromStructure()` renders `Progress == 100` with the complete mesh,
    real PBR materials and collision (only `Progress == 0` is the translucent frame ISM without collision).
  - `UpgradeBlockAuthoritative()` sets `Progress = 100` for free in creative (existing incomplete blocks finish in one
    hit); `RemoveBlockAuthoritative()` gives no refund in creative.
  - `ExoBuildComponent::ConfirmPlacement()` has no local echo/prediction structure: it only sends a `PlaceBlock`
    request (inline on authority, `Server_ConRequest` RPC on remote clients) and refreshes the local preview.

### Real gap found (fix in `Stage4/ExoBuildComponent.cpp` / `.h`)
The client-side build preview in `RefreshPreview()` unconditionally required at least one unit of the frame ingredient
in the inventory (independent of gamemode) and rejected the preview with "Нет материалов / Not enough materials".
Creative mode does not grant or consume frame materials, so in Creative the preview was invalid → `ConfirmPlacement()`
returned early via `if (!bPreviewValid || !bHasPreview)` and the server never received the `PlaceBlock` request; the
orange translucent **frame ghost preview** stayed in place (the "ghost/frame" the player saw), and nothing was built.
Additionally, the ghost preview always used the translucent frame material even in Creative.

Fixes:
- `RefreshPreview()` (~line 920): the frame-material preview check is skipped when `PC->IsCreative()` (the server also
  places the block complete for free).
- `UpdateGhostTransform()` (~line 377): in Creative with a valid preview the ghost drops its MID material override
  (`GhostMesh->SetMaterial(Slot, nullptr)`) and shows the block's own finished mesh/materials; invalid placements still
  turn red, and Survival keeps the orange frame ghost. New member `bGhostShowingComplete` (ExoBuildComponent.h ~line 180)
  tracks this and is reset in `EnsureGhost` / `DestroyGhost` / `ApplyGhostMesh`.

Result: in Creative every placement path (`ConfirmPlacement` → `SendRequest` → `HandleRequestBlock` inline on host or
`Server_ConRequest` on clients) creates `Progress == 100` blocks: finished mesh + collision immediately, no mallet, no
materials, ghost preview shows the finished block. Log evidence: `Con: PlaceBlock creative: ... progress=100 (free,
instant, no frame cost consumed; ...)`. `ExoGamemode 1` (console QA) / `/gamemode creative` are the ways to enter the
mode.

## 3. Only the server owner may execute slash commands (`Stage4/ExoChatComponent.cpp`)
- New helper `ExoChatCommands::IsServerOwnerController(const AExoPlayerController* Sender)` (~line 707):
  - requires `Sender->HasAuthority()`;
  - allowed when `Sender->IsLocalController()` (standalone single-player local player, or the listen host's own
    controller on the server);
  - otherwise (dedicated server / no local host controller) allowed only when the sender is the only player controller
    in the world (no other clients).
- `ExecuteSlashCommandServer()` (~line 1202): commands other than `/help` (and its aliases `/ ? помощь справка`) from a
  non-owner get only a system reply to the sender
  «Команды на сервере доступны только владельцу сервера» / "Server commands are only available to the server owner",
  plus one log line `ChatCmd: denied player <name> (id=<n>) <cmdline> -> server owner only`, and return without
  broadcasting or executing anything (so `/gamemode` and every other command can no longer be run by remote clients).
- `/help` stays readable for everyone and now includes the line «Команды выполняет только владелец сервера» / "Only the
  server owner can execute commands".
- Existing per-command validation, the 0.45 s rate limit and the allowed-command log format
  (`ChatCmd: player %s (id=%d) %s -> %s`) are unchanged. Console exec commands (`ExoGamemode`) are unchanged and remain
  host-side QA (the exec function checks `HasAuthority()` and runs on the server host).

## 4. Verification
- Editor build (`Build.bat ExoWorldEditor Win64 Development ... -NoHotReload`): **Succeeded** (ExoWorldEditor.dll linked).
- Headless `ExoSelfTest`: **=== Self-test finished: 586 checks, 0 failures ===**.
- Not verified at runtime (no windowed game/editor QA was launched because the user plays the packaged game): actual
  in-game double-tap flight feel / logs, visual look of the finished-block Creative preview (material slot reset via
  `SetMaterial(Slot, nullptr)`), and a live two-client listen-server test of the owner-only command denial. Those paths
  are covered by code inspection + compile only; the pure logic of the guard and permission helper is straightforward
  control flow without engine state dependence beyond `IsLocalController()` / player-controller count.
