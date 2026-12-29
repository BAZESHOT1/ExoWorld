# ExoWorld Stage 5.6 — Multiplayer UI: Open world to LAN (pause) + host a saved local world (Multiplayer page) (Agent NET-UI)

Two ways to start a listen server without losing progress:

1. **In-game pause menu → «Открыть мир для сети» / "Open world to LAN"** — re-opens the *current* local
   standalone world as a listen server (same seed, same save slot, all progress kept).
2. **Main menu → «Сетевая игра» → «Создать сервер из сохранённого мира» / "Host a saved local world"** — loads any
   local save slot as a listen server (existing progress kept, slot unchanged).

## Files changed

| File | What |
|---|---|
| `Source/ExoWorld/UI/ExoUISubsystem.h` | New public API: `HostCurrentWorldAsLan()`, `HostSavedWorld(Slot)`, `GetLanHostAddress()`. New private helper `AnnounceHostInfoIfPending()`. |
| `Source/ExoWorld/UI/ExoUISubsystem.cpp` | Implementation of the three API functions + one-shot host notice; file-private helpers in `ExoUIFilePrivate` (`ReadSaveManifestHeader`, `DetectLanIPv4`, cached adapter probe via the socket subsystem, `GExoHostInfoPending`); QA console commands `ExoOpenLan`, `ExoHostSaved`, `ExoHostInfo`; `HostGame` now also sets the one-shot host notice flag; `HandleWorldReady` calls `AnnounceHostInfoIfPending()`. |
| `Source/ExoWorld/UI/SExoMainMenu.cpp` | Pause page: 6th row «Открыть мир для сети» (standalone) / status pill «Мир открыт для сети · <ip>:<port>» (listen host) / client hint; `EHit::PauseBtn` param 5. Network page: cards shortened to 372·S and a compact «Создать сервер из сохранённого мира» block added (save rows `EHit::NetSaveEntry`, button `EHit::NetHostSavedBtn`, 5 visible rows, wheel scroll + scrollbar, disabled button without a selection, selection state `SelectedNetSave` / `NetSaveScroll`). Settings → Network hints updated. |
| `Source/ExoWorld/ExoWorld.Build.cs` | `Sockets` added to `PrivateDependencyModuleNames` (links `ISocketSubsystem`; `SocketSubsystem.h` was already reachable through Engine's public dependency, the import lib was not). |
| `Docs/STAGE_5_6_MULTIPLAYER_UI.md` | This document. |

No save-format, game-mode, world-manager or pause-state code was modified. The Saves page (`PaintSaves`, `LoadSave`,
`ContinueGame`, `StartNewWorld`, delete) is untouched.

---

## 1. Pause menu — «Открыть мир для сети» / "Open world to LAN"

### UI (`SExoMainMenu::PaintPause`)

- Panel geometry unchanged (`568·S × 604·S`); the 5 standard buttons (`Resume / Settings / Character / Save & quit / Exit`)
  moved up by 4·S (`StartY = PY + 166·S`) and keep their `EHit::PauseBtn` params `0..4`.
- A 6th row at `StartY + 5·(BtnH + Gap)` (`EHit::PauseBtn` param `5`) depends on `World->GetNetMode()`:
  - `NM_Standalone`: button **«Открыть мир для сети» / "Open world to LAN"** (icon `globe`), with the sub-hint
    «Друзья подключатся по вашему IP:7777 (LAN / Radmin VPN)» / "Friends join via your IP:7777 (LAN / Radmin VPN)".
  - `NM_ListenServer`: orange status pill **«Мир открыт для сети · <ip>:<port>»** (no button, the world is already open;
    the subtitle reads «ПАУЗА · МИР ОТКРЫТ ДЛЯ СЕТИ»), with the hint «Друзья вводят этот адрес в «Сетевая игра» · «Подключиться»».
  - `NM_Client` / `NM_DedicatedServer`: no button; hint «Вы подключены к серверу · сессией управляет хост».
- Layout check (S = 1): last standard button ends at PY+466, LAN row PY+476..528, hint centre PY+543 (ends ≈552),
  world-info line centre PY+572 (starts ≈562), panel bottom PY+604 — no overlap. At 1280×720 S = 0.667 and every
  coordinate scales with S, so it fits identically.
- Pausing on a listen server never pauses the simulation: `SetPausedInternal` only calls `PC->SetPause(true)` when
  `World->GetNetMode() == NM_Standalone` (verified, unchanged). In a listen server / on clients `EnterPause()` only
  toggles the UI state + input mode, the world keeps ticking for everybody. `ResumeFromPause()` and Esc handling
  (`OnEscape`: subpage → pause root → resume) are unchanged.

### `UExoUISubsystem::HostCurrentWorldAsLan()`

- Rejects (log + return) anything that is not `NM_Standalone`:
  `ExoUI: HostCurrentWorldAsLan ignored (netMode=ListenServer|Client|DedicatedServer; world is already networked).`
  and an unready world manager.
- Reads `Manager->GetWorldSeed()` and `SanitizeSlotName(Manager->GetSaveSlot(), "Stage1")`.
- Builds options `Seed=%u&SaveSlot=%s&ResetSave=0&SkipMenu=1&Quality=%s` (quality = current preset name) and calls
  `ReopenLevelWithOptions(Options, true)` → `World->ServerTravel("/Game/Maps/ExoWorld?listen?<options>", true, false)`
  after `Manager->SaveNow()` + widget cleanup + config flush (existing behaviour of `ReopenLevelWithOptions`).
- Logs: `ExoUI: HostCurrentWorldAsLan slot=<slot> seed=<seed> -> ServerTravel /Game/Maps/ExoWorld?listen?Seed=..&SaveSlot=..&ResetSave=0&SkipMenu=1&Quality=..`
  followed by the existing `ExoUI: ServerTravel /Game/Maps/ExoWorld?listen?...`.

### Game mode verification (`Gameplay/ExoGameMode.cpp`, `World/ExoWorldManager.cpp`, `Persistence/ExoWorldPersistence.cpp`)

- `AExoGameMode::InitGame` → `ResolveConfiguration(Options)`: normalises `&` → `?`, then parses `Seed`, `SaveSlot`,
  `ResetSave`, `SkipMenu`, `Quality` case-insensitively (`ParseExoOption`), ignoring the bare `listen` token.
  With `SkipMenu=1` and NetMode `NM_ListenServer`, `ShouldSkipMainMenu()` returns true → straight into gameplay.
- `bReset` starts as `!UExoWorldSettings::bAutoLoadSave` (a **config** property, default `true`). Passing
  **`ResetSave=0`** explicitly makes `ParseBoolOption("0") == false` regardless of any config override, so an existing
  save can never be wiped by the travel. (This is the only deviation from the literal "no ResetSave" wording; it is
  semantically "do not reset".)
- `EnsureWorldBootstrapped()` → `AExoWorldManager::InitializeWorld(seed, slot, bResetSave=false)` →
  `UExoChunkSubsystem::InitializeWorld` → `FExoWorldPersistence::Open(..., bResetExisting=false)`:
  - manifest exists & disk seed == requested seed → opens the slot and loads all chunk / vegetation / water deltas;
  - disk seed != requested seed → `Open` fails and `InitializeWorld` silently falls back to a new `<slot>_seed<seed>`
    directory. **Therefore the seed must be the save's own seed** — `HostCurrentWorldAsLan` uses the live
    `Manager->GetWorldSeed()` (the seed the world was loaded/created with, which matches the slot manifest) and
    `HostSavedWorld` reads the seed from the slot's manifest.
  - slot missing → creates a fresh save (that is why `HostSavedWorld` refuses unknown slots).
- `ResetSave=1` remains only in `HostGame` (new world) and `StartNewWorld` (new world). `LoadSave` is unchanged
  (it does not pass `Seed`; the game mode then uses the settings seed — left as-is, out of scope).

### Host address notice (once per travel)

- `HostCurrentWorldAsLan`, `HostSavedWorld` and `HostGame` set the file-static `GExoHostInfoPending = true` right
  before travelling (the UI subsystem is re-created with the new world, so the flag is process-static and not a member).
- After the reload, `HandleWorldReady()` (called from `Tick` once world + pawn exist) calls
  `AnnounceHostInfoIfPending()`: only when `World->GetNetMode() == NM_ListenServer` it consumes the flag and
  1. logs `ExoUI: HostInfo: Мир открыт для сети · адрес для подключения: <ip>:<port> (Radmin VPN / LAN)`
     (EN locale: `World is open to LAN · friends connect to: <ip>:<port> (Radmin VPN / LAN)`);
  2. adds a local chat system line `PC->GetChat()->AddLocalNotice(<notice>)` (global channel, system sender, same
     mechanism as `/time` replies and gamemode notices);
  3. shows it as a HUD toast for 6 s (`PC->ShowToast`).
  On a client / dedicated / failed travel the flag is simply dropped. Game thread only, all pointers null-checked.

### Local IPv4 + port detection

`ExoUIFilePrivate::DetectLanIPv4()` (cached for the process lifetime; game thread):

1. `ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)` → `GetLocalAdapterAddresses(Out)` (Windows
   `GetAdaptersAddresses`); keeps IPv4-only (`GetRawIp().Num() == 4`) addresses, skipping `0.x`, `127.x`, `>= 224.x`
   and link-local `169.254.x.x`.
2. If no candidate was found: falls back to `GetLocalHostAddr(*GLog, bCanBindAll)` (guarded by `GLog != nullptr`).
3. Preference: first RFC1918 LAN address (`192.168/16`, `10/8`, `172.16–31/12`), else the first other routable IPv4
   (e.g. a Radmin VPN adapter), else `127.0.0.1`.
4. Port: `World->URL.Port` when > 0, otherwise `7777` (UE default listen port for `?listen`, same port the menu hints
   and `run_server.ps1` use). `GetLanHostAddress()` returns `"<ip>:<port>"`.

Limitation: the probe picks the first private-range adapter, which may be a virtual adapter (Hyper-V / VirtualBox)
rather than the LAN or Radmin NIC; `ExoHostInfo` logs every candidate so the right address can be read from the log
(`ExoUI: detected local IPv4 '...' (candidates: ...)`), and the UI hints mention that friends may need the Radmin VPN
address instead.

### Settings → Network (`Cat == 3`) hints

1. «Создать сервер или подключиться к другу можно в главном меню: «Сетевая игра», а также в игре: Esc, затем «Открыть мир для сети».»
2. «В «Сетевая игра» можно поднять новый сервер или открыть для сети сохранённый локальный мир — прогресс и слот сохраняются.»
3. RadminVPN / LAN port 7777 hint (unchanged).
4. `run_server.ps1` dedicated hint (unchanged).

---

## 2. Main menu «Сетевая игра» — «Создать сервер из сохранённого мира» / "Host a saved local world"

### Layout (`SExoMainMenu::PaintNetwork`, panel `1420·S × 830·S`, all coordinates × S)

| Block | Y range (panel-relative) | Notes |
|---|---|---|
| «Создать сервер» card (seed + slot + «Запустить сервер» → `HostGame`) | +100 … +472 | `CardH = 372·S` (was 404), fields 46·S, same fields/hit `EHit::HostBtn`. |
| «Подключиться» card (IP + «Подключиться» → `JoinGame`) | +100 … +472 | Same field/hit `EHit::JoinBtn`; example hint kept. |
| «Создать сервер из сохранённого мира» block | +488 … +728 | `BlockH = FY − 10 − BlockY ≈ 240·S`; old 4-line hint block removed (its key hints moved into the cards/block/network settings page). |
| Notice toast | centre +790 | Unchanged (`DrawNotice`). |

- Block header: icon tile + «Создать сервер из сохранённого мира» / "Host a saved local world" + right-aligned
  «Мир загрузится как есть · прогресс и слот сохраняются».
- Left: save list, **5 visible compact rows** (30·S high, 4·S gap → viewport 166·S), newest first (same order as
  `U->GetSaves()`, i.e. newest `Modified` first). Each row: name (bold, ellipsized 200·S), `сид <Seed>` (orange),
  date/time `%d.%m.%Y  %H:%M`, size right-aligned (`FormatBytes`). Selected row = Saves-page highlight
  (`FLinearColor(0.125,0.138,0.165)` fill + orange 1.6·S border + orange dot); hover lightens the row.
  More than 5 saves → mouse wheel scrolls the list (`NetSaveScroll`, hit rects clamped to the viewport) and a thin
  orange scrollbar is drawn. `EHit::NetSaveEntry` = row index into `U->GetSaves()`.
- Empty list: «Сохранённых миров нет» / "No saved worlds yet" + «Создайте мир на странице «Сохранения» или запустите
  новый сервер выше.» The button is disabled.
- Right column (316·S): selection summary «Выбран: <slot>» or «Сохранение не выбрано»; second line seed + IP hint or
  «Нажмите на строку слева, затем «Открыть для сети»»; button **«Открыть для сети» / "Host selected world"**
  (`EHit::NetHostSavedBtn`, 46·S high, rendered disabled when nothing is selected) + two small hints
  («Друзья подключатся по адресу <ваш IP>:7777 в «Подключиться»», «Прогресс сохраняется · слот не меняется ·
  Radmin VPN / LAN»).
- Selecting a row only selects; pressing «Открыть для сети» without a selection shows the error notice
  «Выберите сохранённый мир из списка» (ignored otherwise).
- `OnPageEntered(Network)`: `U->RefreshSaves()`, `SelectedNetSave = -1`, `NetSaveScroll = 0`.
- `OnMouseWheel`: the Saves page branch is unchanged; a new Network-page branch scrolls the compact list with the same
  step math as the paint code (Step 34·S, viewport 166·S).

### `UExoUISubsystem::HostSavedWorld(const FString& Slot)`

- Rejects clients / dedicated servers (`ExoUI: HostSavedWorld is only available on a standalone/listen host.`),
  invalid slots, and slots without a local save (`ExoUI: HostSavedWorld ignored (no local save in slot '...').`).
- Resolves the seed from `Saved/WorldSaves/<slot>/world.exom` (`ReadSaveManifestHeader`: magic `EXOW`, version, seed —
  the same 12-byte header `RebuildSaves` parses into `FExoSaveInfo::Seed`), with the cached `Saves` list as fallback
  (requires `Version > 0`).
- Options: `Seed=<manifest seed>&SaveSlot=<slot>&ResetSave=0&SkipMenu=1&Quality=<preset>`, then
  `ReopenLevelWithOptions(Options, true)` → `ServerTravel("/Game/Maps/ExoWorld?listen?<options>")` — i.e. the Saves
  page "continue" URL (`SaveSlot=<slot>&SkipMenu=1&Quality=<preset>`) **plus the save's own seed, explicit
  `ResetSave=0` and `?listen`**.
- Logs `ExoUI: HostSavedWorld slot=<slot> seed=<seed> (manifest v<version>) -> ServerTravel /Game/Maps/ExoWorld?listen?...`.
- Sets the one-shot host notice flag → the host gets the address chat line/toast/log after the reload (same as Task 1).

---

## QA / console hooks

| Command | Effect |
|---|---|
| `ExoOpenLan` | Calls `U->HostCurrentWorldAsLan()` (same code path as the pause-menu button). Works only in a standalone world. |
| `ExoHostSaved <slot>` | Calls `U->HostSavedWorld(<slot>)` (same code path as the Multiplayer-page button). `Warning` when the slot argument is missing. |
| `ExoHostInfo` | Logs `ExoUI QA: ExoHostInfo address=<ip>:<port> netMode=<n> candidates=[...]` without travelling. |

Also usable via `-ExecCmds="Exo.UI.QAScript '... exec ExoOpenLan ...'"` like the other UI QA commands.

## Verification

- **Editor build**: `Build.bat ExoWorldEditor Win64 Development -Project=...ExoWorld.uproject -WaitMutex -FromMsBuild -NoHotReload`
  → `Result: Succeeded` (first build failed to link `ISocketSubsystem::Get`; fixed by adding `Sockets` to
  `ExoWorld.Build.cs`; rebuild clean).
- **Headless self-test** (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`):
  `=== Self-test finished: 566 checks, 0 failures ===` after the first build and again after the `HostSavedWorld` edit;
  final run on the final binaries: `=== Self-test finished: 586 checks, 0 failures ===`, exit code 0 (the extra 20 checks
  come from another agent's concurrent work; 0 failures in every run).
- **Not verified at runtime** (the packaged game was in use by the player; no windowed / `-game` run was started):
  - pause page visuals (button/pill spacing, text clipping, icon rendering) at 1280×720 / 1920×1080 / 2560×1440;
  - the actual `ServerTravel` → listen-server reload for both new entry points, the `ExoUI: HostInfo` chat line/toast,
    and `World->URL.Port` after travel;
  - the Multiplayer page saved-world list (row hover/selection, wheel scroll, scrollbar, disabled button) and its
    interaction with the IP/seed/slot fields and the existing Start server / Connect buttons;
  - the detected IPv4 on the real machine / Radmin VPN adapter;
  - a second PC connecting via `JoinGame` to a world opened with either new action.
- **Recommended manual checks**:
  1. Load a local world → Esc → «Открыть мир для сети» → world reloads into gameplay, builds/inventory intact; chat
     shows «Мир открыт для сети · адрес для подключения: <ip>:7777 (Radmin VPN / LAN)» and the toast appears; log has
     `HostCurrentWorldAsLan`, `ServerTravel`, `AExoGameMode::InitGame ... resetSave=0`, `Persistence ready` with the same
     slot, `HostInfo`.
  2. Press Esc again in the listen-server session: pause page shows the orange pill «Мир открыт для сети · <ip>:7777»
     and no LAN button; the world keeps simulating behind the overlay (machines/time keep running); Resume/Esc closes it.
  3. From the main menu → «Сетевая игра»: rows list local saves, select one (orange highlight), «Открыть для сети»
     → same saved world loads as listen host, progress intact, log has `HostSavedWorld slot=... seed=...`.
     With no selection the button is greyed and clicking shows the error notice.
  4. Resistance check: «Запустить сервер» (new world, seed+slot) and «Подключиться» (IP) still work; Saves page
     Create/Load/Delete unchanged.
  5. Second PC (Radmin VPN or LAN): Multiplayer → «Подключиться» → `<host ip>:7777`; if the shown IP is a virtual
     adapter address, use `ipconfig` / the Radmin address; `ExoHostInfo` lists all candidates.
