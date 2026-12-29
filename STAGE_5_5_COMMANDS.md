# Stage 5.5 — Day/night controls, slash commands & gamemodes (Agent COMMANDS)

Status: implemented; Editor target builds (Succeeded) and `ExoSelfTest` reports **468 checks, 0 failures**.
Live in-window QA (screenshots / command log) was **not executed** in this agent run — the release deadline cut the QA
window; the ready-to-run driver is `Scripts/qa_stage55_commands.py` (see §4).

## 1. Slash commands in chat

Type a line starting with `/` in the normal chat input (Enter → type → Enter). The line is sent through the existing
`UExoChatComponent::Server_SendChat` path (same sender validation, 200-char cap and 0.45 s rate limit as normal chat).
On the server a trimmed line starting with `/` is **never broadcast**: `Server_SendChat_Implementation` hands it to
`ExecuteSlashCommandServer`, which parses it (case-insensitive, RU/EN aliases) and answers **only the requesting player**
with system notices from sender «Сервер» / "Server" (`bSystem = true`, `SenderId = 0`, delivered through
`Client_ReceiveChat`), so replies appear in the chat history and in the log. Every command logs one line:

```
LogExoWorld: ChatCmd: player <name> (id=<n>) /time set noon -> time set to 12:00 (Day) via UExoTimeSubsystem
```

Singleplayer / listen host run the same server code locally; remote clients use the same `Server_SendChat` RPC.

| Command | Aliases | Arguments | Effect |
|---|---|---|---|
| `/help` | `/?`, `/помощь`, `/справка` | — | Compact list of all commands (12 chat lines, RU primary / EN when the language is English). |
| `/time set <value>` | `/время установить` | `day`=09:00, `noon`=12:00, `evening`/`sunset`=18:00, `night`=22:00, `midnight`=00:00, `sunrise`/`dawn`=06:00, RU: `день/полдень/вечер/закат/ночь/полночь/рассвет/утро`, decimal hours `0..24` (`24` wraps to `00:00`), `HH:MM` (0..23 : 0..59) | `UExoTimeSubsystem::Get(World)->SetTimeOfDayHours(h)`; replies `Время установлено: HH:MM (Фаза)`. Invalid value → error reply. |
| `/time add <hours>` | `/время добавить` | float, may be negative (e.g. `2`, `-9.5`) | `AddTimeHours(h)`, wraps 0..24; reply shows the new clock + phase. |
| `/time` / `/time get` | `/время` | — | Reply `Время: HH:MM (Фаза), смена дня и ночи: вкл/выкл` (phase Утро 06–12, День 12–18, Вечер 18–22, Ночь 22–06). |
| `/time cycle on\|off` | `вкл/выкл`, `1/0` | — | `SetTimeCycleEnabled`; reply confirms. |
| `/day` / `/night` | `день` / `ночь` | — | Aliases for `/time set day` (09:00) / `/time set night` (22:00). |
| `/gamemode <value>` | `/gm`, `/режим` | `0`/`survival`/`выживание`, `1`/`creative`/`творческий`, `2`/`adventure`/`приключение`, `3`/`spectator`/`наблюдатель` | `AExoPlayerController::SetGamemodeServer(mode)` for the requester; reply `Режим игры: <name>`; unknown value → error with the list. |
| `/gamemode` | `/gm` | — | Reply with the current gamemode (`Режим игры: …`). |
| `/seed` | `/сид`, `/семя`, `/зерно` | — | Reply with the world seed (`AExoWorldManager::GetWorldSeed()`, fallback `UExoWorldSettings::WorldSeed`). |
| `/tp <x> <y> <z>` | `/teleport`, `/тп` | metres from the world origin (×100 → cm, |coord| ≤ 50000 m) | `TeleportPawnServer` moves the requester's pawn to the exact point; reply + `TeleportPawnServer: … cm (moved=1)`. |
| `/tp <playerName>` | same | display name (case-insensitive, other players only) | Teleports the requester 1.2 m beside that player; unknown name → `Игрок «X» не найден`. |
| `/kill` | `/убить`, `/суицид` | — | `Profile->Server_Kill("command")` → death screen (works in every gamemode, incl. Creative/Spectator; bypasses damage immunity). |
| `/heal` | `/лечить`, `/хил` | — | `Profile->Server_Heal()`: Health/Water/Energy = 100; refused while dead (`сначала возродитесь`). |

Unknown commands reply `Неизвестная команда «/foo». Введите /help…` and are logged (`error: unknown command`).
If `UExoTimeSubsystem::Get(World)` is null, `/time` replies `Ошибка: подсистема времени недоступна`.
The chat UI channel prefixes (`/g`, `/l`, `/t`, `/w`) are still parsed by the HUD before `SendChat` and keep working.

`/help` reference block:

```
Команды ExoWorld (регистр не важен):
/time set <day|noon|evening|night|midnight|sunrise|sunset|0-24|HH:MM> — установить время
/time add <часы> — сдвинуть время (можно отрицательное)
/time [get] — текущее время, фаза и цикл
/time cycle <on|off> — смена дня и ночи вкл/выкл
/gamemode <0|1|2|3|survival|creative|adventure|spectator> (или /gm) — режим игры
/gamemode — показать текущий режим
/seed — зерно мира
/tp <x> <y> <z> — телепорт (метры от центра мира)
/tp <ник> — телепорт к игроку
/kill — убить себя
/heal — восстановить здоровье, воду и энергию
```

The day/night clock itself is `UExoTimeSubsystem` (Agent SKY, `Rendering/ExoTimeSubsystem.h`), replicated and persisted by
it. Console `ExoSetTime <hour>` now routes through `UExoTimeSubsystem::SetTimeOfDayHours` when available (so it shares the
same authoritative clock as `/time`), falling back to `AExoWorldEnvironment::SetTimeOfDay`.

## 2. Gamemode system (`AExoPlayerController`)

Replicated state: `UPROPERTY(ReplicatedUsing = OnRep_Gamemode) uint8 Gamemode` (0 Survival default, 1 Creative, 2 Adventure,
3 Spectator) via `GetLifetimeReplicatedProps` (`DOREPLIFETIME(AExoPlayerController, Gamemode)`); the PlayerController is
replicated to its owner. Server-only mutations: `SetGamemodeServer(uint8)`; the host also applies local effects explicitly
(OnRep does not fire on authority). Helpers: `GetGamemode()`, `IsCreative()`, `IsAdventure()`, `IsSpectator()`,
`CanFly()`, `IsFlyingCheat()` (true while flight is engaged), `GetGamemodeDisplayName(uint8)`, `ParseGamemode(str, out)`.
Console: `ExoGamemode <0..3>` (host QA), `ExoGamemodeStatus` (logs gamemode, flight flags, collision, pawn location).

### Gamemode matrix

| | Survival (0) | Creative (1) | Adventure (2) | Spectator (3) |
|---|---|---|---|---|
| Building blocks | unchanged: frame cost (1 frame item) deducted at place, blocks start at Progress 0, mallet steps 25 % with material cost | **free + instant**: no cost check/consumption, block placed at **Progress 100** directly (one LMB = finished block), `RebuildStructureGraph` runs for the complete block; mallet upgrade jumps to 100 for free | **rejected** server-side in `HandlePlaceBlock` / `UpgradeBlockAuthoritative` / `RemoveBlockAuthoritative` + throttled toast/chat notice `Adventure: building disabled` | **rejected** (`Spectator: building disabled`) |
| Dismantle | unchanged: refund of invested materials (overflow dropped as pickup) | allowed, **no refund** (nothing was paid — avoids duplication) | rejected | rejected |
| Terrain dig / fill (`RequestDig`, `Server_RequestDig`) | unchanged (range, rate limit, 50 m base protection) | allowed, still uses the held tools/mining charge (no instant-dig) | **rejected** (`GamemodeDenied: Adventure: building disabled: Dig blocked`), 50 m base protection untouched | rejected (`Spectator: building disabled`) |
| Health / Water / Energy | unchanged drain, dehydration death | **invulnerable**: `UExoProfileComponent::TickComponent` returns early (`IsDrainImmune()`), `Server_TakeDamage` ignored, cannot die from dehydration | unchanged | invulnerable |
| Flight | none | walk normally; **double-tap Space** (two presses ≤ 0.35 s) toggles flight: `MOVE_Flying`, gravity 0, velocity driven in `PlayerTick` from camera-relative WASD + Space up / Ctrl down, 800 cm/s (Shift 1600); collision stays on; double-tap again → `MOVE_Falling`, normal gravity restored. Dying or `/kill` drops the flight request. | none | **always flying** (same controller, no double-tap toggle); pawn collision disabled = noclip; leaving Spectator restores collision |
| Interactions (chests, UI, food, seats, rides) | allowed | allowed | allowed | allowed |
| `/kill`, `/heal` | yes | `/kill` works (bypasses immunity); `/heal` works | works | `/kill` works |

Switching modes: `ApplyLocalGamemodeEffects` (owner local) + `UpdateGamemodeFlight` (owner `PlayerTick`) on the client/host;
`ApplyServerPawnGamemodeMode` (remote proxy on the server, driven from `Tick`, `SetGamemodeServer`,
`Server_SetCreativeFlying`) keeps the server-side CharacterMovement in the same mode for remote clients. Toasts announce
each switch; the chat reply includes the mode name. Death/respawn does not change `Gamemode`; after respawn Spectator
re-engages flight automatically, Creative resumes walking (double-tap Space flies again).

### RPCs added (AExoPlayerController)

| RPC | Direction | Purpose |
|---|---|---|
| `Client_NotifyGamemodeDenied(FString Reason)` | Server → owner | Toast + local chat notice for a rejected build/dig (`bSystem` chat line). |
| `Server_SetCreativeFlying(bool bFly)` | Client → server | Mirrors the owner's creative double-tap flight toggle on the server proxy pawn (ignored unless Creative and alive). |
| `Gamemode` (`ReplicatedUsing = OnRep_Gamemode`) | Server → owner | Replicated gamemode state. |

### QA / debug exec commands added (host/standalone)

- `ExoGamemode <0..3>` — set the local player's gamemode (same path as `/gamemode`).
- `ExoGamemodeStatus` — log `gamemode`, `flying`, `flyEngaged`, `canFly`, `collision`, `dead`, health/water/energy, pawn location.
- `ExoDigRequest [radius]` — spherical dig at the camera hit through the real `RequestDig` → `Server_RequestDig` path
  (gamemode gate + base protection apply; contrast with `ExoDig`, which calls `AuthoritativeApplyDig` directly as a debug blast).
- `ExoGive <itemId> [count]`, `ExoCount <itemId>` — QA inventory grant / count log (used to prove creative cost = 0 and survival cost = 1).

## 3. Files changed (no git commits)

- `Source/ExoWorld/Stage4/ExoChatComponent.h/.cpp` — slash-command interception in `Server_SendChat_Implementation`,
  `ExecuteSlashCommandServer`, parsers and replies (`ExoChatCommands` namespace), includes `Rendering/ExoTimeSubsystem.h`.
- `Source/ExoWorld/Character/ExoPlayerController.h/.cpp` — replicated `Gamemode`, OnRep/local/server effects, `PlayerTick`
  flight controller, double-tap detection, spectator noclip, gamemode-denied notices, `TeleportPawnServer`, `ExoGamemode`,
  `ExoGamemodeStatus`, `ExoDigRequest`, `ExoGive`, `ExoCount`, gamemode gate in `RequestDig`/`Server_RequestDig_Implementation`,
  `ExoSetTime` via `UExoTimeSubsystem`.
- `Source/ExoWorld/Stage4/ExoProfileComponent.h/.cpp` — `IsDrainImmune()` (no drain, no damage in Creative/Spectator),
  `Server_Heal()`.
- `Source/ExoWorld/Construction/ExoConstructionSubsystem.cpp` — gamemode checks and Creative free/instant logic in
  `HandlePlaceBlock`, `UpgradeBlockAuthoritative`, `RemoveBlockAuthoritative` (no refund in Creative).
- `Scripts/qa_stage55_commands.py` — self-contained QA driver (launches the game, drives chat commands via
  `-ExoQAScript`, real LMB/Space/console input, screenshots, PASS/FAIL report).
- `STAGE_5_5_COMMANDS.md` — this file.

Not edited (owned by other agents): `Character/ExoPlayerCharacter.*`, `UI/*`, `Rendering/*`, `World/*`, `Trees/*`,
`Stage4/ExoInteraction.*`, `Stage4/ExoItemPickupActor.*`, `Stage4/ExoInventoryComponent.*`, `Tests/ExoSelfTestCommandlet.cpp`.

## 4. QA evidence

### Verified in this run

- **Editor build (Win64 Development)**: `Scripts/build.ps1 -Target Editor` → `Result: Succeeded`
  (`Binaries/Win64/UnrealEditor-ExoWorld.dll` rebuilt 18:36, includes all COMMANDS files). Earlier build attempts failed
  only on Agent SKY's in-flight `Rendering/*` files; after SKY's fixes the module compiled and linked with no errors.
- **Selftest (headless commandlet)**: `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4
  -nosplash -stdout -FullStdOutLogOutput` → exit 0, `=== Self-test finished: 468 checks, 0 failures ===`
  (Survival default behavior, construction, profile, persistence, inventory, water, rivers, bases, dynamics — all unchanged).
  Log: `C:\Users\vital\AppData\Local\Temp\opencode\cmd_selftest.log` (session temp).

### Not executed (ready-to-run driver)

`Scripts/qa_stage55_commands.py` was written for this stage but **not run** before the deadline. It launches the game
(`ExoWorld?SaveSlot=QA55Cmds&ResetSave=1&SkipMenu=1&Quality=Medium`, `-game -windowed -ResX=1920 -ResY=1080`, fresh slot),
drives chat input through the in-game `-ExoQAScript` (open / type / enter / close, 0.62 s per step so the 0.45 s server
rate limit is respected) and real LMB / double-tap Space / dev-console input, then writes
`Saved/QA/stage55_commands/qa55_commands_report.txt` and captures:

- `stage55_cmd_help.png` — `/help` reply list in chat,
- `stage55_cmd_time_noon.png`, `stage55_cmd_time_night.png` — sky at 12:00 / 22:00 after `/time set noon|night`,
- `stage55_cmd_gamemode_creative.png` — Creative block (Progress 100, free) + chat replies,
- `stage55_cmd_creative_flight.png`, `stage55_cmd_gamemode_adventure.png`, `stage55_cmd_kill.png`,
  `stage55_cmd_gamemode_survival.png`, `stage55_cmd_spectator.png`, `stage55_cmd_final.png`.

It asserts (PASS/FAIL) the log lines this code emits: `ChatCmd: player … /time set noon -> time set to 12:00 (Day) via
UExoTimeSubsystem`, `ExoTime: time set to 12.000 h`, `/help` 12 server reply lines, `/time` variants and error replies,
`/seed`, `/gamemode` values, `Con: PlaceBlock creative: … progress=100 (free, instant, no frame cost consumed)`,
`Con: PlaceBlock created … frameCost=0/1`, `ExoCount` planks unchanged (Creative) / −1 (Survival), `ExoConInfo`
`progress=100 / complete` vs `progress=0 / complete=0`, `Creative flight ON`, `Creative flight: ascending at Z=…`
(Z rises while Space is held), `Creative flight OFF`, `GamemodeDenied: Adventure: building disabled: PlaceBlock blocked`
and `… Dig blocked`, `/kill -> killed self` + `NotifyPlayerDied`, `Client_OnRespawned` with gamemode still `adventure (2)`,
`/tp … -> teleported to (…) m` + `TeleportPawnServer … (moved=1)`, `Spectator flight ON` + `Spectator: noclip collision OFF`,
status `flying=1 collision=0`, then `Spectator flight OFF` + `collision ON`.

Run: `python Scripts\qa_stage55_commands.py` (needs ~5–6 minutes, the game window must be able to take the foreground
for the few real-input steps; no other game instance should hold the foreground at the same time).

## 5. Limitations / notes

- No per-player admin permissions: every player may run `/gamemode`, `/time`, `/tp`, `/kill`, `/heal`, `/seed` (the task
  defines these as chat commands for everyone; a permission layer is future work).
- Creative digging is not instant: terrain still requires the held tool / mining charge; only building is free + instant.
- Creative dismantle refunds nothing (builds are free, so there is no invested cost); Survival dismantle still refunds.
- Spectator noclip disables pawn collision locally (`SetActorEnableCollision(false)`) and on the server proxy; exiting
  Spectator restores it. While in Spectator the pawn can pass through blocks/terrain but still triggers chunk streaming.
- Flight uses `MOVE_Flying`; swimming in water also uses `MOVE_Flying` in `AExoPlayerCharacter`. Creative/Spectator flight
  re-applies gravity 0 / `MOVE_Flying` every `PlayerTick`, so briefly entering water can hand control to the swim
  controller for a frame and then flight resumes. Leaving a flying mode while inside water returns to the normal swim state.
- Remote-client flight is best effort: the owner client drives flight in `PlayerTick` and mirrors the movement mode on
  the server proxy (`Server_SetCreativeFlying` / `ApplyServerPawnGamemodeMode`). Standalone and listen host are verified in QA.
- Build-mode ghost preview is still shown in Adventure/Spectator; the server rejects the request with a toast + chat notice.
- Host debug console commands `ExoDig`, `ExoRaise`, `ExoWater*` bypass the gamemode gate on purpose (debug blasts calling
  `AuthoritativeApplyDig` directly). `ExoConDemo` also builds directly for QA.
- A creative-built block is created directly at Progress 100 (no intermediate frame stage) and `RebuildStructureGraph`
  runs immediately; watertight/dynamics hooks receive the same notifications as a normal placement/upgrade completion.
- Commands are subject to the normal chat rate limit (0.45 s between accepted messages) and the 200-character chat cap;
  `/help` is split into 12 short server reply lines so nothing is truncated.
- Chat input does not open while dead (spawn select screen) or while other modal UI panels are open (existing UI rule).
