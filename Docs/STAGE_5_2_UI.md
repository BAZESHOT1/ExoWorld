# Stage 5.2 — UI-BASE (base control panel, death spawn-select, advanced assembler panel, icons)

Owner: Agent UI-BASE. Files: NEW `UI/SExoBasePanel.cpp`, NEW `UI/SExoSpawnSelect.cpp`, `UI/ExoUIWidgets.h`,
`UI/ExoUISubsystem.h/.cpp`, `UI/ExoUIStyle.h/.cpp`, `UI/SExoControlPanel.cpp` (advanced assembler + recipe picker),
`Docs/STAGE_5_2_UI.md`. No gameplay/construction/character/stage4 files were touched.

Build: `ExoWorldEditor Win64 Development` — **Succeeded** (`ui_build334`, after the last edits; earlier iterations
`exo_ui_build1..311`). Selftest (`-run=ExoSelfTest`, log `%TEMP%\exo_ui_selftest.log`): **415 checks, 0 failures**.
Windowed QA: `UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?SaveSlot=QA52Base&ResetSave=1&SkipMenu=1&Quality=Medium"
-game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=<log>` with `-ExecCmds=Exo.UI.QAScript '...'`
plus a Win32 mouse-input / PrintWindow-capture driver (client-area crops 1920×1080).

---

## 1. ExoUISubsystem API (`UI/ExoUISubsystem.h/.cpp`)

New public methods (exact signatures used by BACKEND / widgets):

| Method | Behaviour |
|---|---|
| `OpenBasePanel(int32 StructureId, int32 BlockIndex)` | Gameplay only; ignored while the spawn select is open. Resolves the panel block (requested index → first complete `BasePanel` block → first functional/storage block). Replaces inventory/chat/control-panel modals, resets tab to 0, picks initial storages (A = first container, B = another container, else next storage, else A's machine output). Calls `PC->Server_RequestPlayerList()` (host executes locally, clients send the RPC) and `PC->Server_ConSyncRequest()` on clients to refresh the snapshot. Logs `ExoUI: base panel opened (...)`. |
| `CloseBasePanel()` / `IsBasePanelOpen()` / `GetBasePanelStructureId()` / `GetBasePanelBlockIndex()` | Modal state + log `ExoUI: base panel closed.` |
| `GetBasePanelTab()` / `SetBasePanelTab(0..3)` / `SetBasePanelQATab(n)` | 0 Обзор, 1 Крафт компонентов, 2 Инвентари, 3 Доступ. |
| `GetBasePanelSelA/SelB/SelAInv/SelBInv`, `SetBasePanelSelection`, `SelectBasePanelBlock(BlockIndex, bAsSecondary)` | A/B storage selection (block index + inventory kind 0 input/container, 1 output). `SelectBasePanelBlock` is the shared sidebar-click logic (plain = primary A with auto target B, `bAsSecondary` = target B). |
| `ShowSpawnSelect(const TArray<FExoSpawnOption>&)` | Stores the options, closes every gameplay modal, shows the death screen, logs `ExoUI: spawn select shown (N option(s))`. |
| `HideSpawnSelect()` / `IsSpawnSelectOpen()` / `SetPlayerDead(bool)` / `IsPlayerDead()` / `GetSpawnOptions()` | `SetPlayerDead(false)` hides the screen; `SetPlayerDead(true)` closes gameplay modals; `HideSpawnSelect` also clears the dead flag (the controller calls `Client_HideSpawnSelect` then `Client_OnRespawned` → `SetPlayerDead(false)`; the double hide is harmless). |
| `SetPlayerList(const TArray<FExoPlayerInfo>&)` / `GetPlayerList()` | Filled by `Client_ReceivePlayerList` (BACKEND uses `if constexpr` detection of `SetPlayerList`). |

- `IsGameplayInputBlocked()` now also includes `bBasePanelOpen || bSpawnSelectOpen`.
- `ApplyInputMode()`: the **spawn select** (highest) and the **base panel** branches set `FInputModeGameAndUI` with
  visible cursor, focus on `SpawnSelectWidget` / `BasePanelWidget`, move+look ignored. Inventory/Build/Chat/Control
  panel openers are rejected while the base panel or spawn select is open.
- `OnEscape()`: spawn select swallows Esc (stays until respawn); otherwise the **base panel closes first**
  (base panel → chat → control panel → inventory → pause). `EnterPause()` is ignored while dead.
- Viewport widgets: HUD 10, Inventory 20, Control panel 22, **Base panel 24**, **Spawn select 26**, Main menu 30
  (`SyncViewportWidgets`, `EnsureWidgets`, `Deinitialize`, `ReopenLevelWithOptions` all handle the two new widgets).
- `ExoUIWidgets.h`: `ExoUI::CreateBasePanelWidget(UExoUISubsystem*)`, `ExoUI::CreateSpawnSelectWidget(UExoUISubsystem*)`.

## 2. Base control panel (`UI/SExoBasePanel.cpp`, namespace `ExoBasePanelPrivate`)

Single custom-painted `SLeafWidget` (repaint every frame while open, all data read live from the client-synced
`UExoConstructionSubsystem::GetStructures()` snapshot and `ExoBase::GatherBase`). Dark glass + orange, 1500×900·S
centred panel clamped to the viewport (covers 1280×720 … 2560×1440; all sizes × `ExoUI::Scale`).

- **Header**: orange gear tile, «Панель управления базой» / "Base Control Panel", «Постройка #id», owner badge
  («Вы — владелец» orange, or «Владелец: <name>» from the player list), power-balance pill (green/red, signed W),
  Esc key hint + close button ×. Clicking outside the panel also closes it.
- **Top mode switch**: prominent segmented buttons **[Обзор] [Крафт компонентов]** (larger) + [Инвентари] [Доступ];
  selected tab filled orange. Keyboard 1–4 also switches tabs.
- **Sidebar (all tabs, scrollable with the wheel)**:
  - functional/storage blocks first (complete `bFunctional`/`bStoresItems` blocks except pipes): icon
    (`ExoUI::DrawItemIcon(Def->IconId, Def->Tint)`), name, state dot + state label, quick metric — charge `Wh` for
    batteries, output `W` for generators (solar + wind turbine), `+N` queue / `%` progress for assemblers/refiner,
    item count for storages, "Терминал базы" for the BasePanel block; `A` (orange) / `B` (cyan) badges mark the
    selected storages.
  - below a «ПОСТРОЙКИ · N шт» divider: construction blocks grouped by family with counts (Блоки, Стены, Полы,
    Потолки, Углы, Ступени, Скаты, Каркасы, Трубопровод, …), each with the representative block icon.
  - Click on a storage/machine row: selects it as A (Shift+click or right-click = target B) and switches to the
    «Инвентари» tab; non-storage functional blocks just highlight.
- **Tab «Обзор»** — cards from `ExoBase::GatherBase`:
  - «Вес инвентарей базы»: `123.4 кг` + `N шт · M хранилищ`;
  - «Накопленная энергия»: `%` + `Wh / Wh` + bar (or «—» / «В базе нет аккумуляторов»);
  - «Блоков базы»: total + functional + machines + structure #id/grid;
  - «Энергобаланс»: signed balance (green/red), generation, consumption;
  - «Хранилища»: storage block count, used/total slots, item count;
  - «Точка возрождения»: no point → big orange **«Добавить точку возрождения»**; active → green state, coordinates
    in metres + **«Удалить точку возрождения»** (red outline). Sends `SetRespawnPoint {A=StructureId, B=1|0}`.
    Disabled with «Только просмотр — нет доступа…» when the local player has no use access (`bCanUse` derived from
    `OwnerPlayerId/AccessMode/AllowedUsePlayers`; the server still validates authoritatively).
  - «Сводка по базе»: structure, owner, access mode label, your rights, respawn state, players with access.
- **Tab «Крафт компонентов»**:
  - «Сборщики базы» strip: every complete Assembler / AssemblerAdvanced — icon, name #idx, "Продвинутый" chip,
    state dot/label, current recipe + `%` + progress bar, queue total + entries, power (W of nominal). Scrolls.
  - Recipe list: `ExoIndustry::AssemblerRecipes()` — 16 rows = 10 regular (header «ОБЫЧНЫЙ СБОРЩИК · СТАНДАРТНЫЕ
    КОМПОНЕНТЫ») + 6 rare (header «ПРОДВИНУТЫЙ СБОРЩИК · РЕДКИЕ КОМПОНЕНТЫ», cyan `РЕДКИЙ` pill, cyan accent).
    Per row: output icon, name (×output count), ingredient chips with icon + `Name ×have/need` (Σ over the base
    storages from `GatherBase().Storages`; green when enough, red when missing), queue total `×N` = Σ over capable
    assemblers (regular recipe: Assembler or AssemblerAdvanced; rare: AssemblerAdvanced only), **[−] / [+]**
    buttons → `AdjustQueue {A=StructureId, B=-1, Key=RecipeId, C=±1}` (Shift or Ctrl = ±10). Rows without a capable
    assembler are dimmed, buttons disabled, hint «Нет сборщика» / «нужен продвинутый» / «постройте сборщик».
    Scrollable list with wheel, scroll indicator.
- **Tab «Инвентари»**:
  - optional machine strip (when A or B is a Refiner/Assembler/AssemblerAdvanced): icon, name, chip, state,
    current recipe + progress bar, «Очередь: N шт», «Питание: used / nominal W».
  - three cards: **ХРАНИЛИЩЕ A**, **ХРАНИЛИЩЕ B · ЦЕЛЬ** (with swap ⇄ button), **ИНВЕНТАРЬ** (player 8×6 grid,
    48 slots + 8-cell hotbar row bound to their slot indices). Card headers: block icon, name #idx, kind pill
    (Контейнер / Вход сборщика / Выход …), used/total slots, weight · item count.
  - A/B grids: 8 columns × 45 px cells, all slots of the block's `InputItems` (0) or `OutputItems` (1).
  - **Drag & drop** (mouse capture, ghost icon + count, Ctrl = half stack min 1):
    - base A/B → base A/B (different blocks) → `MoveItemBetween {A=StructureId, B=FromBlock, C=FromInv,
      D=FromSlot, E=ToBlock, F=ToInv, G=ToSlot, FloatA=count}` (0 = whole stack);
    - base → player → `MoveItem {A=StructureId, B=block, C=fromInv, D=slot, E=2, F=playerSlot, G=count, Key=ItemId}`;
    - player → base → `MoveItem {A=StructureId, B=toBlock, C=2, D=playerSlot, E=toInv, F=slot, G=count, Key=ItemId}`;
      client-side filter: only into input/container slots of complete blocks that accept the item
      (`ExoItemNetwork::BlockAcceptsItem`); player→player and same-block drops are rejected client-side.
    - valid targets highlight green while dragging, source slot orange; tooltip (name, ×count, category,
      `Масса: X кг (Y кг × N)`, description) on slot hover; Ctrl/Shift hints in the footer.
- **Tab «Доступ»**:
  - read-only for non-owners (controls disabled + orange «Только просмотр — управлять доступом может только
    владелец базы»), owners get the controls.
  - «Режим доступа» chips Частный (0) / Общий доступ (1) / Публичная стройка (2) → `SetAccess {A, C=mode}`.
  - hint line «Доступ к блокам постройки и строительству/разрушению в радиусе 50 м…».
  - player rows (owner first, then online, then offline from `GetPlayerList()`, then any granted id missing from
    the list as «Игрок #id» with an «Отозвать» button → `SetPlayerAccess {A, B=id, C=0, D=0}`): avatar, name,
    badges «Владелец» / «Вы» / «Не в сети», two toggle chips **[Использование]** (bit 0) and
    **[Стройка ±50 м]** (bit 1) filled orange when granted. Owner row chips are static. Each click sends
    `SetPlayerAccess {A=StructureId, B=PlayerId, C=bit, D=1|0}` (see §7 note on the flag protocol).
  - «Обновить» button re-requests the player list (`Server_RequestPlayerList` + client sync request); the list is
    also requested once on tab entry (throttled 1 s).
- All actions go through `UExoConstructionSubsystem::SendRequest` (server-authoritative, no optimistic mutation).
- Every action logs a line `ExoUI: <Request> request ...` right before/after sending; the server logs `Con: ...`.

## 3. Death / spawn-select screen (`UI/SExoSpawnSelect.cpp`, namespace `ExoSpawnSelectPrivate`)

Full-viewport `SLeafWidget` shown while `IsSpawnSelectOpen()`: dark translucent backdrop + red vignette over the
dimmed HUD, centred dark-glass panel 780·S wide with a red accent line and a drawn skull emblem, title
**«Вы погибли» / "You died"**, subtitle **«Выберите точку возрождения»**.

- Rows from `UExoUISubsystem::GetSpawnOptions()`: first «Точка старта» (compass glyph tile, "Начальная точка мира"),
  bases «База #id» (base-panel icon tile, "Ваша база" / «Владелец: Игрок #id» or the option's name when it adds
  information), distance (м / км) and rounded X/Y coordinates. Selected row = orange outline + accent-soft fill +
  check badge; hover highlight; wheel scroll + scroll indicator when the list overflows. If the list is empty a
  world-start fallback row is always shown.
- Footer: big orange **«Возродиться»** button with play icon → `PC->Server_RequestRespawn(Option.StructureId)`
  (logs `ExoUI: spawn select -> Server_RequestRespawn(structure=…, '…')`); hints «ЛКМ — выбрать» / «Двойной клик /
  Enter — возродиться». Click selects a row, double-click on a row respawns, Up/Down (W/S) move the selection,
  Enter/Space respawn, **Esc is swallowed** (the screen stays until the server hides it through
  `Client_HideSpawnSelect` / `Client_OnRespawned`), every other key is swallowed while dead.
- Hidden by `HideSpawnSelect()` / `SetPlayerDead(false)`; the widget resets its selection when the option list key
  changes.

## 4. Advanced assembler in the structure control panel (`UI/SExoControlPanel.cpp`)

- `DeviceKindOf`: `AssemblerAdvanced` → kind 4 (same machine panel as Assembler: queue, clear queue, ↑/↓/× buttons,
  recipe picker, input/output grids, ON/OFF toggle, progress card with power). `FamilyLabel` adds «Продвинутый
  сборщик», «Ветрогенератор», «Панель управления базой».
- Recipe picker: `PickerRecipes = ExoIndustry::RecipesForBlock(*Def)` — regular assembler: 10 recipes; advanced
  assembler: all 16 (10 regular + 6 rare, rare names in cyan); header «РЕЦЕПТЫ · N», picker scrolls.
- Picker click: sends `AdjustQueue {A=StructureId, B=selected block index, C=+1, Key=RecipeId}` on the selected block
  (works for both assembler families through `ExoIndustry::RecipeAllowedForBlock`; see §7 for why `QueueRecipe` is
  no longer used from the panel). Logs `ExoUI: control panel AdjustQueue request ...`.
- Power display: `Def.PowerUseW` (120 W for the advanced assembler) / recipe consumption in the progress card and the
  sidebar row; grids 12 input + 6 output slots; the 24-slot player inventory column is unchanged.
- Refiner unchanged.

## 5. Icons (`UI/ExoUIStyle.h/.cpp`)

- **Item icons** — atlas grew from 8×6 to **8×9 cells** (rows 6–7, cells 48–58) holding 11 new hand-authored SDF
  cells: `comp_metal_pipe`, `comp_metal_grid`, `comp_copper_coil`, `comp_bearing`, `comp_fasteners`,
  `comp_servo_drive`, `comp_energy_cell`, `comp_composite_plate`, `comp_philonite_core`, `comp_gyro_stabilizer`,
  `comp_ion_thruster` (own palettes: steel pipe/flange, grating bars on dark holes, stacked copper coil turns + leads,
  bearing races + cage + 10 balls, diagonal bolt + thread ridges + nut/washer rings, orange servo case + white output
  disc/horn + wires, metal frame + glowing green ring + lightning bolt + terminals, 3 stacked steel/cobalt laminates,
  steel ring with 4 clamps + violet halo + 4-facet crystal, 3 tilted gimbal rings + cyan core sphere, body with orange
  rims + bell outline + glowing throat + cyan ion plumes). `DrawItemIcon` skips the registry tint for `comp_*` (and
  `tool_drill_*`) so the palette stays vivid, and also has monochrome vector fallback glyphs for all 11 ids in
  `DrawIcon`.
- **Block icons** — vector glyphs in `DrawIcon` (drawn by `DrawItemIcon`'s rounded-tile fallback): `block_iron`
  (riveted steel cube), `frame_iron` (open steel cube skeleton + braces + gussets), `pipe_corner` (elbow with flanges),
  `pipe_t` (T), `pipe_x` (cross), `pipe_corner_t` (isometric 3-way Y), `block_turbine` (tower + nacelle + 3 blades),
  `block_advanced_assembler` (chassis + 2-link arm + effector + calibration spark), `block_base_panel` (terminal
  screen with text lines/button + stand + antenna).
- Existing ids (`steel_plate`, `gear`, `wire`, `circuit`, `motor` and all earlier items/blocks) are untouched.
- Preview: `Docs/Screenshots/stage52_icons_components.png` (4×4 contact sheet, 5× zoom of the in-game 36 px icons
  from `stage52_base_inventory.png`; `steel_plate` tile cropped from `stage52_base_craft.png`) and the new block
  icons in `stage52_build_menu_metal.png`, `stage52_build_menu_functional.png`.

## 6. QA hooks (harmless, console/cvar only)

- **Console commands** (`FAutoConsoleCommandWithWorldAndArgs`, work from `-ExecCmds`, the in-game console and
  QAScript `exec <cmd>`):
  - `ExoBasePanel [StructureId] [BlockIndex]` — opens the base panel. Omitted ids: first structure that has a
    complete `BasePanel` block (else the lowest structure id) and its first complete `BasePanel` block, else the
    first functional/storage block. Logs `ExoBasePanel: open=… structure=… block=…`.
  - `ExoBasePanelTab <0..3>` — calls `SetBasePanelQATab(n)` (also works through `Exo.UI.QABaseTab`).
  - `ExoBaseQADemo` — **QA-only scene helper** (host/standalone; see below).
- **Cvars**: `Exo.UI.QABaseTab` (-1..3, applied when the panel is open), `Exo.UI.QABaseSelectBlock` (block index
  applied as storage A once after opening), `Exo.UI.QASpawnSelect` (1 = preview the death screen with fake options
  built from `ExoBase::GetWorldSpawnLocation` + real/synthetic bases; 0 = hide the preview). Existing
  `Exo.UI.QAPanel/QAPanelStruct/QAPanelBlock/QABuild/QABuildStruct/QAState/QALang/QAScript` keep working.
- **`Exo.UI.QAScript` new ops**: `basepanel [sid] [block]`, `basetab <0..3>`, `baseselect <block>` (storage A +
  switches to the Inventories tab), `baseselectb <block>` (target B), `spawnselect <0|1>`; `close` also closes the
  base panel. Existing ops unchanged.
- **`ExoBaseQADemo`** (in `ExoUISubsystem.cpp`, QA-only, documented in the log): enriches the `-ExoConDemo` base
  through the real server pipeline — `PlaceBlock` + `UpgradeBlock` requests for `assembler_advanced`, `pipe_corner`,
  `pipe_t`, `pipe_x`, `pipe_corner_t`, `iron_sheathing`, `iron_frame` in free cells within mallet reach (cost
  ingredients granted to the player like ExoConDemo does); `MoveItem` requests that stock the first container with
  regular components/ingots (14 stacks) and the advanced assembler input with rare-recipe ingredients (12 stacks);
  `AdjustQueue` requests for 6 rare recipes (auto, B=-1) + `asm_gear ×3` / `asm_wire ×2`; grants one stack of all 16
  components to the player inventory (icon showcase); grants «Использование» to offline QA player id 777
  (`SetPlayerAccess` request) so the Access tab has an interactive second row in single-player. The demo base itself
  (updated by BACKEND) already contains `base_panel` and `wind_turbine_small`.
- The QA driver is a temporary script (`%TEMP%\opencode\exo_qa_driver.py`): launches the game with a QAScript, reacts
  to `ExoUI QA: MARK <name>` lines, performs real Win32 mouse clicks / Ctrl+clicks / drags / wheel / key presses at
  client pixel coordinates and captures client-area screenshots.

## 7. QA evidence (windowed 1920×1080 Medium, logs in `Saved/Logs/`)

| Log | What was exercised |
|---|---|
| `qa52_run1.log`, `qa52_run2.log` | First renders of the panel; player list request (`Client_ReceivePlayerList: 1 player(s)`), base panel opened. |
| `qa52_run3.log` | First interaction pass (found the SetPlayerAccess flag-protocol issue — fixed, see below). |
| `qa52_run4.log` | AdjustQueue `+1/-1` on regular rows, scrolled rows. |
| `qa52_run5.log` | Full interaction pass (before the final polish): AdjustQueue, MoveItem base→player half/whole, MoveItemBetween, swap, SetAccess, SetPlayerAccess, SetRespawnPoint add/remove/add. |
| `qa52_run6.log`, **`qa52_run7.log`** | **Final base-panel pass** (screenshots in `Docs/Screenshots/stage52_base_*.png`). |
| `qa52_run8.log`, **`qa52_run11.log`** | **Death → spawn select → respawn** (clean run 11 with the fixed driver). |
| `qa52_run9.log`, **`qa52_run10.log`** | Control panel on the advanced assembler (`ExoConPanel 1 16`), rare recipe picker scroll + queue. |
| `qa52_run12.log` | Build menu «Металл» / «Функциональные» categories (new block icons). |

Log excerpts from the final runs (UTC timestamps as in the logs):

- **Open + player list** (`qa52_run7.log`):
  `Client_ReceivePlayerList: 2 player(s) received by ExoPlayerController_0` → `Server_RequestPlayerList: 2 player(s) sent` →
  `ExoUI: base panel opened (structure=1, block=14, requested block=14, selA=7:0, selB=12:0)`.
- **AdjustQueue** (`qa52_run7.log`):
  `ExoUI: AdjustQueue request struct=1 auto block=-1 recipe=asm_composite_plate delta=1 (queue before=1)` +
  `Con: AdjustQueue structure=1 block=-1 recipe='asm_composite_plate' delta=+1 (player 256)`;
  Ctrl+click: `ExoUI: AdjustQueue request struct=1 auto block=-1 recipe=asm_philonite_core delta=10` +
  `Con: AdjustQueue structure=1 block=-1 recipe='asm_philonite_core' delta=+10`.
- **MoveItemBetween** (`qa52_run7.log`):
  `ExoUI: MoveItemBetween request struct=1 from=7:0:2 to=12:0:5 count=0 item=iron_ingot` +
  `Con: MoveItemBetween structure=1 block 7:0:2 -> 12:0:5 moved=57` (container #7 → container #12).
- **MoveItem** (`qa52_run7.log`):
  `ExoUI: MoveItem request structure=1 block=7 from=0:3 to=2:46 count=26 item=copper_ingot (base -> player)` +
  `Con: MoveItem structure=1 block=7 0:3 -> 2:46 'copper_ingot' moved=26` (Ctrl half of 52);
  whole stack: `from=0:3 to=2:47 count=0 ... moved=26`; back:
  `ExoUI: MoveItem request structure=1 block=7 from=2:46 to=0:16 count=0 item=copper_ingot (player -> base)` +
  `Con: MoveItem structure=1 block=7 2:46 -> 0:16 'copper_ingot' moved=26`.
- **Swap / sidebar** (`qa52_run7.log`): `ExoUI: base panel swap A/B -> selA=12:0 selB=7:0`,
  `ExoUI: base panel side click block=16 -> selA=16:0 selB=7:0`.
- **SetAccess / SetPlayerAccess** (`qa52_run7.log`):
  `ExoUI: SetAccess request struct=1 mode=0` → `Con: SetAccess structure=1 access=0`;
  `ExoUI: SetPlayerAccess request struct=1 player=777 flags=2 allow=1 (grant)` → `Con: SetPlayerAccess ... flags=2 allow=1 -> use=[777] build=[777]`;
  `... flags=1 allow=0 (revoke)` → `-> use=[] build=[777]`; `... flags=2 allow=0 (revoke)` → `-> use=[] build=[]`;
  `... flags=1 allow=1 (grant)` → `-> use=[777] build=[]`; `ExoUI: SetAccess request struct=1 mode=1`.
- **SetRespawnPoint** (`qa52_run7.log`): `flag=1` → `Con: SetRespawnPoint structure=1 added respawn=(-39400.0, 19980.0, 2152.5)`;
  `flag=0` → `removed respawn=(0.0, 0.0, 0.0)`; `flag=1` → added again.
- **Advanced assembler control panel** (`qa52_run10.log`): `ExoUI: control panel opened (structure=1, block=16, requested block=16)`;
  recipe picker click in the scrolled rare section → `ExoUI: control panel AdjustQueue request struct=1 block=16 recipe=asm_servo_drive delta=+1` +
  `Con: AdjustQueue structure=1 block=16 recipe='asm_servo_drive' delta=+1 (player 256)`.
- **Death / spawn select / respawn** (`qa52_run11.log`):
  `ExoUI: SetRespawnPoint request struct=1 flag=1` → `ExoUI: base panel closed.` (Esc) →
  `NotifyPlayerDied: ExoPlayerController_0 died -> spawn select with 2 option(s) (1 base(s) with a respawn point)` →
  `ExoUI: spawn select shown (2 option(s))` → `Client_ShowSpawnSelect: 2 option(s) shown to ExoPlayerController_0` →
  (row «База #1» selected + «Возродиться» clicked) `ExoUI: spawn select -> Server_RequestRespawn(structure=1, 'База #1 - Выживший')` →
  `Server_RequestRespawn: ExoPlayerController_0 respawned at option=1 location=(-39400.0, 19980.0, 2152.5) yaw=-90.0` →
  `ExoUI: spawn select hidden (was open=1)` → `Client_OnRespawned: ExoPlayerController_0 is alive again.`
  (`stage52_spawn_after_respawn.png` shows normal gameplay, health 100, screen hidden).

Screenshots (`Docs/Screenshots/`):

| File | Content |
|---|---|
| `stage52_base_overview.png` | Tab «Обзор» initial: 5 summary cards, «Точка возрождения не задана» + big orange «Добавить точку возрождения», «Сводка по базе», sidebar with 10 functional blocks + construction groups. |
| `stage52_base_overview_respawn.png` | After add/remove/add clicks: «Точка возрождения активна», coordinates, «Удалить точку возрождения», card «Активна». |
| `stage52_base_craft.png` | Tab «Крафт компонентов» top: assemblers strip (regular + advanced working with queues), regular recipe rows with ingredient availability + [−][+]. |
| `stage52_base_craft_rare.png` | Recipe list scrolled to «ПРОДВИНУТЫЙ СБОРЩИК · РЕДКИЕ КОМПОНЕНТЫ» (6 rare rows, РЕДКИЙ badges, new icons). |
| `stage52_base_craft_rare_after.png` | After clicking [+] on a rare row and Ctrl+[+] (queue totals increased — log above). |
| `stage52_base_inventory.png` | Tab «Инвентари» initial: container #7 (A) and container #12 (B) grids, player inventory with all 16 component icons. |
| `stage52_base_inventory_transfer.png` | After A→B, Ctrl-drag half, base→player, player→base: changed slot counts + item tooltip (name/count/category/weight/description). |
| `stage52_base_inventory_assembler.png` | Sidebar click on «Продвинутый сборщик #16»: machine strip (state, Композитная пластина 86 %, «Очередь: 4 шт», «Питание: 120 Вт / 120 Вт»), 12 input slots, container as B, tooltip. |
| `stage52_base_access.png` | Tab «Доступ» initial: mode chips, hint, owner row + offline «Игрок #777» (use granted). |
| `stage52_base_access_after.png` | After mode/right toggles: mode «Общий доступ», 777 has only «Использование». |
| `stage52_spawn_select.png` | Death screen: backdrop + skull, «Вы погибли», «Выберите точку возрождения», «Точка старта» (selected) + «База #1 — Ваша база» (7 м), «Возродиться». |
| `stage52_spawn_after_respawn.png` | Gameplay after respawn (screen hidden, HUD health 100). |
| `stage52_control_advanced_assembler.png` | Structure control panel on the advanced assembler: 120 W, progress card, queue (3 entries), picker «РЕЦЕПТЫ · 16», 12 input / 6 output slots. |
| `stage52_control_advanced_assembler_rare.png` | Picker scrolled to the 6 rare recipes (cyan names). |
| `stage52_control_advanced_assembler_rare_after.png` | After clicking a rare recipe in the picker (queued via AdjustQueue, see log). |
| `stage52_icons_components.png` | 4×4 contact sheet of all 16 component icons (in-game 36 px crops, 5× zoom, labels). |
| `stage52_build_menu_metal.png`, `stage52_build_menu_functional.png`, `stage52_build_menu_new_blocks.png` | Build menu «Металл» (iron sheathing/frame, 4 curved pipes), scrolled «Функциональные» (wind turbine, advanced assembler, base panel) — new block icons. |

## 8. Deviations / integration notes / limitations

1. **SetPlayerAccess flag protocol** — the task text suggested sending `C = newFlags, D = newFlags != 0`. BACKEND's
   actual `ExoBase::ApplySetPlayerAccess` (and its selftests) treat `C` as the bit mask to change: `D=1` adds the
   flagged bits, `D=0` removes the flagged bits, `C=0,D=0` removes everything; granting with `C = remaining bits`
   never removes the toggled bit. The Access tab therefore sends `C = bit (1 or 2), D = 1|0` per chip click
   (verified in `qa52_run7.log`), and `C=0, D=0` for «Отозвать».
2. **Control panel recipe picker** uses `AdjustQueue {B = selected block index, C = +1}` instead of `QueueRecipe`:
   BACKEND's `HandleQueueRecipe` still requires `Family == Assembler` and `Machine == "assembler"` and rejects
   `assembler_advanced` / rare recipes (`Con: QueueRecipe rejected: block 16 'assembler_advanced' is not an assembler`,
   seen in `qa52_run9.log`). `AdjustQueue` on an explicit block index validates against
   `ExoIndustry::RecipeAllowedForBlock` and works for both families. If BACKEND updates `HandleQueueRecipe`, the
   current request keeps working unchanged.
3. **`ExoBaseQADemo`** is a QA-only console command inside `ExoUISubsystem.cpp` (documented above); it is never called
   by gameplay code.
4. **Single-player QA only**: the Access tab's non-owner read-only presentation (chips without hover/click, disabled
   mode chips, «Только просмотр» hint, disabled respawn button when `!bCanUse`) is implemented from the synced
   `OwnerPlayerId / AccessMode / Allowed*` data but was not exercised with a second real client. A second row was
   produced with an offline granted player id (777) through a real `SetPlayerAccess` request.
5. **Spawn select keyboard navigation** (Up/Down/W/S, Enter/Space, Esc swallowed) is implemented in
   `OnKeyDown`; QA exercised mouse selection + «Возродиться» click and Esc-to-close the base panel with real input.
6. The respawn location returned by BACKEND (`ExoBase::ComputeRespawnLocation`) for the QA demo base is
   `(-39400, 19980, 2152.5)` — next to / on top of the 1-block-high demo base; this is server-side logic, not UI.
7. `ExoUISubsystem.h` includes `Construction/ExoBaseSummary.h` (BACKEND contract header for `FExoSpawnOption`,
   `FExoPlayerInfo`); the header is available in the tree and compiled in.
8. Other agents' files (`UI/ExoBlockPreviewSubsystem.*`, `Character/*`, `Water/*`) were being edited in parallel
   during the session and intermittently broke the build / held Live Coding; the final build (`ui_build334`) is green.
