# Stage 5.4 — UI-BASE: Pilot Seat («Кресло пилота») panel + seated UX + pilot icon + build HUD distance hint

User requests: **#3** «Кресло пилота» — a seat you can sit in and open its menu on F; it shows everything the base control
panel shows, but is meant mostly for mobile bases (wheels, tracks, humanoid or spider legs); **#4** UI bits — build HUD
projection-distance hint.

Files owned/changed: `UI/SExoBasePanel.cpp`, `UI/ExoUISubsystem.h/.cpp`, `UI/ExoUIStyle.h/.cpp`, `UI/SExoHud.cpp`,
`Docs/STAGE_5_4_UI.md` (+ `Docs/Screenshots/stage54_*.png`). No edits to Construction/Character/Water/Stage4/Tests.
No git commits.

Build: `ExoWorldEditor Win64 Development` — **Succeeded** (`s54_build15`, repeated cleanly afterwards).
Self-test (`UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`,
logs `%TEMP%\s54_selftest.log` / `%TEMP%\s54_selftest2.log`): **467 checks, 11 failures** at the final run (13 at the first
run a few minutes earlier) — **all failures are in the RIVERS agent's *rivers* sections** (`Stage 5.2 rivers` and
`Stage 5.4 rivers …` upland sources / descending profiles / topology / bank safety / DescribeAlgorithm, hydrology rework
still in progress by RIVERS); every base / industry / dynamics / pilot / UI-related check passes (0 UI failures; the UI
has no selftests of its own).

---

## 1. `UExoUISubsystem` API — pilot panel (called by BACKEND's `Client_OnPilotSeatChanged`)

```cpp
void  OpenPilotPanel(int32 StructureId, int32 BlockIndex);
void  ClosePilotPanel();
bool  IsPilotPanelOpen() const;            int32 GetPilotPanelStructureId() const;  int32 GetPilotPanelBlockIndex() const;
int32 GetActivePanelStructureId() const;   // structure of whichever shared panel (base or pilot) is open
```

* `OpenPilotPanel` (Gameplay only, ignored while the spawn-select screen is open): resolves the structure, resolves the
  seat block (requested index if it is a complete valid block → first complete `PilotSeat` block → first functional /
  storage block), closes inventory / chat / structure control panel / base control panel, sets `bPilotPanelOpen = true`,
  `PilotPanelStructureId`, `PilotPanelBlockIndex`, resets the shared tab to Обзор and picks the initial storages A/B with
  the shared `InitPanelSelection()` (extracted from `OpenBasePanel`). Requests the player list (`PC->Server_RequestPlayerList()`,
  host executes locally) and a fresh snapshot on clients (`Server_ConSyncRequest`), logs
  `ExoUI: pilot panel opened (structure=…, seat block=…, requested block=…, dynamic=…, selA=…, selB=…)`.
* `ClosePilotPanel`: clears the pilot modal (the player stays seated — BACKEND only calls it on `Client_OnPilotSeatChanged(false)`),
  syncs widgets/input, logs `ExoUI: pilot panel closed.`.
* **Modal integration**: `IsGameplayInputBlocked()` includes `bPilotPanelOpen`; `ApplyInputMode()` treats it exactly like the
  base panel (cursor visible, `FInputModeGameAndUI`, focus on the shared `BasePanelWidget`, move/look ignored); the viewport
  widget sync shows the shared widget when `IsBasePanelOpen() || IsPilotPanelOpen()` (same Z-order 24); inventory / build /
  chat / control-panel / base-panel openers and game keys are rejected while it is open; `EnterPause`, `StartMainMenu`,
  `StartGameplay`, `ShowSpawnSelect`, `SetPlayerDead(true)` close it.
* **`OnEscape()` priority** (Gameplay): spawn select → swallow Esc; **pilot panel open → `ClosePilotPanel()` (stay seated)**;
  base panel → close; chat → control panel → inventory; **seated with no modal → `PC->RequestSitSeat(GetSeatedStructureId(),
  GetSeatedBlockIndex(), false)` (stand up, Esc consumed, no pause menu)**; otherwise pause.
* **Seated F fallback**: in `Tick` (Gameplay) when seated, gameplay input is not blocked and the pilot panel is closed,
  `PC->WasInputKeyJustPressed(EKeys::F)` → `RequestSitSeat(false)`. (BACKEND's `HandleUIInteract()` also stands a seated
  player up on F; in the QA run that path handled the key first, so the UI fallback is dormant but harmless.)
* All calls into the seated API go through small helpers (`PCIsSeated`, `PCSeatedStructureId`, `PCSeatedBlockIndex`,
  `PCRequestSitSeat`) using the BACKEND-style detection idiom; since BACKEND's API is present the real calls are compiled in.
* `OnMouseWheel`: only `|| bPilotPanelOpen` was added to the modal guard; BUILDSNAP's Ctrl+wheel branch inside the function
  was left untouched (see §6 note).

### QA hooks

* Console command **`ExoPilotPanel [StructureId] [BlockIndex]`** — opens the pilot panel (auto: first structure with a complete
  `PilotSeat` block / its seat block, else first functional). Logs `ExoPilotPanel: open=… structure=… block=…`.
* Cvars **`Exo.UI.QAPilot`** (`-2` closed, `-1` auto open, `>=0` block index) + **`Exo.UI.QAPilotStruct`** (0 = auto),
  applied live in `Tick`.
* QAScript ops: **`pilotpanel [sid] [block]`**; `basetab <n>` / `baseselect` / `Exo.UI.QABaseTab` / `Exo.UI.QABaseSelectBlock`
  now also drive the pilot panel while it is open; `close` closes the pilot panel too.
* QA-only scene helper **`ExoPilotDynDemo [StructureId]`** (`ExoUISubsystem.cpp`): adds a completed `pilot_seat` on top of
  the newest structure without a seat (e.g. the 3×3 platform from BACKEND's `ExoDynTest`) using the authoritative helpers
  `AddBlockAuthoritative` + `RebuildStructureGraph` + a `StructureSync` event, so a floating dynamic platform can be given a
  seat for the dynamic pilot-panel screenshots. Never called by gameplay code.

## 2. Pilot mode in the shared panel widget (`UI/SExoBasePanel.cpp`)

One widget serves both modals; the mode is derived from `UExoUISubsystem::IsPilotPanelOpen()` (`IsPanelOpen`, `IsPilotMode`,
`PanelStructureId`, `ClosePanel` helpers replace the direct base-panel calls).

* **Header**: the icon tile shows the pilot-seat glyph (`block_pilot_seat`, orange) instead of the gear; the title is
  **«Кресло пилота» / "Pilot Seat"** with the orange subtitle **«Панель управления подвижной базой» / "Mobile base control panel"**;
  structure `#id`, owner badge, power-balance pill, Esc hint and close × are unchanged.
* **Tabs unchanged**: [Обзор] [Крафт компонентов] [Инвентари] [Доступ] — crafting (± queue, ingredient availability),
  inventories (A/B transfer, player grid, tooltips, drag & drop), access (mode chips, per-player rights, revoke) and the
  respawn block all behave identically to the base panel for the pilot seat's structure (same synced snapshot, same requests).
* **Sidebar** on every tab: the `pilot_seat` block is always listed individually («Кресло пилота», orange dot, metric
  «Дин.» when the structure is dynamic/not grounded), pipes/construction still go to the grouped rows.
* **Overview tab, pilot mode**: the **«Динамика и плавучесть» / "Dynamics & buoyancy"** card block (196·S high, full content
  width) is placed **first** (above the five summary cards); the summary cards tighten (132·S / 104·S) so the respawn and
  summary panels still fit. Base-panel (non-pilot) mode is unchanged.
  - Status chip: orange **«Динамическая структура (не связана с землёй)» / "Dynamic structure (not connected to ground)"**
    when `bDynamic || !bGrounded` (card gets an orange tinted background/border), else green
    **«Статическая структура (на земле)» / "Static structure (grounded)"**.
  - **ВЕС / WEIGHT**: `TotalMassKg` as «1705 кг», breakdown «блоки 1705 кг + инвентари 0 кг», a small stacked bar
    (orange = blocks, cyan = inventory) with a legend.
  - **ПЛАВУЧЕСТЬ / BUOYANCY**: big `%` = `SubmergedFraction`, `SubmergedVolumeCm3 / BuoyancyVolumeCm3` in m³
    (e.g. «1.76 м³ / 10 м³»), cyan progress bar, caption «Погружённый объём / полный объём корпуса»; «—» when the
    structure has no displacement volume.
  - **СИЛЫ / FORCES**: «Архимед: 17.2 кН» (cyan), «Тяжесть: 16.7 кН», «Баланс: +0.5 кН ↑» (green, «вверх») /
    «-0.4 кН ↓» (red, «вниз») / «0 кН ↔» («равновесие»).
  - **ЦЕНТР МАСС / CENTER OF MASS**: local X · Y · Z in cm (e.g. «X 145 · Y 145 · Z 55 см»), «Локальные координаты
    структуры», «Блоков: N · Машин: M».
  - Hint line: «Плавучесть считается по каждому блоку и центру масс; движители (колёса, гусеницы, ноги) — в следующих
    обновлениях» / EN equivalent.
  - Legacy snapshots without dynamic data show zeros gracefully (`0 кг`, `—`, `0.00 м³`, `0 кН`, chip static).
* Fix (applies to both modes): in the crafting tab rows without a capable assembler no longer draw the «В очереди ×0»
  column (it overlapped the «Нет сборщика» hint); the read-only marker of the respawn panel moved to the panel caption so
  it never collides with the button in the shorter pilot layout.

## 3. Seated UX / HUD (`UI/SExoHud.cpp`)

* **Seated hint pill**: while `PC->IsSeated()` and no modal is open, the HUD paints a centered-bottom pill above the hotbar
  **`[F] / [Esc] — покинуть кресло` / `[F] / [Esc] — leave seat`** (key badges F and Esc, orange border, dark glass);
  HUD compass / stats / hotbar keep rendering. Hidden while any modal (pilot panel, inventory, pause…) is open.
* **Prompt**: `EExoInteractKind::SitSeat` → key from `Info.KeyLabel` ("F"), action `Info.Action` («Сесть» / "Sit"),
  target `Info.Target` («Кресло пилота»), sub `Info.SubTarget` («Панель пилота» / "Pilot panel").
* While seated no gameplay interaction prompt is shown (`UpdatePromptState` treats it as invalid), so no `[F] Управление`
  / axe / pickaxe prompts appear in the seat.
* **Build HUD panel** (`PaintBuildPanel`): new info row **«Дистанция» / "Distance"** =
  `6.0 м · Воздух · Ctrl+колесо` (cyan when `IsAirProjectionActive()`, else «Поверхность» / "Surface", neutral colour),
  value = `GetProjectionDistanceCm()` in metres. The build panel is 376·S wide (was 344·S) so the row fits; no hotkey logic
  changed. Getters are accessed through detection helpers (real calls are compiled in now that BUILDSNAP's getters exist).

## 4. Icon `block_pilot_seat` (`UI/ExoUIStyle.h/.cpp`)

Vector glyph in `DrawIcon` (drawn on the rounded tile by `DrawItemIcon` like the other Stage 5 block icons): side-view
pilot chair facing right — tall backrest with ribs, headrest on a post, armrest bar, rounded cushion, pedestal + base,
and a joystick shaft with round knob. Rendered in the block tint (orange-brown `0.72, 0.30, 0.10` from the registry).
Verified in the build menu «Управление» category (2 items: «Панель управления базой», «Кресло пилота»), in the pilot panel
header tile, and in the base/pilot sidebar row (all screenshots below).

## 5. QA evidence (windowed 1920×1080, `SaveSlot=QA54Pilot*&ResetSave=1&SkipMenu=1&Quality=Medium`)

Driver: temporary `%TEMP%\opencode\exo_qa_driver.py` (QAScript marks + real Win32 clicks/keys + PrintWindow client-area
captures). Logs in `Saved/Logs/qa54_run*.log`.

| Log | Scenario | Evidence |
|---|---|---|
| `qa54_runE.log` / `qa54_runA.log` | **Static seat** (`ExoPilotTest` 3×3 wood platform + seat, falls & lands; `ExoSitSeat`) | `ExoPilotTest: created structure 1 … pilot_seat block=9`; `ExoUI: pilot panel opened (structure=1, seat block=9, …, dynamic=0, …)`; `Client_OnPilotSeatChanged: ExoPlayerController_0 seated=1 structure=1 block=9`; `Con: SitSeat player 256 sat in seat …`; tab switches `ExoUI QA: base panel tab -> 1 / 2 / 0 (open=1)`; Esc → `ExoUI: pilot panel closed.` (still seated, hint pill visible); F → `Client_OnPilotSeatChanged: … seated=0 …` + `Con: SitSeat player ExoPlayerController_0 stood up from seat structure=1 block=9 …`. |
| `qa54_runB2.log` | **Dynamic floating platform** (`ExoWaterLake` → `ExoDynTest 0 1` → `ExoPilotDynDemo` → `ExoDynInfo` → `ExoPilotPanel`) | `structure 1 became DYNAMIC (mass 1620.0 kg, buoyancy 9000000 cm3)`; `ExoPilotDynDemo: structure #1 seat block #9 complete=1 … dynamic=1 grounded=0`; `ExoDynInfo: struct #1 DYNAMIC/air/water mass=1705.0 kg … buoyVol=10000000 cm3 sub=1821811 (18.2%) Fbuoy=17872.0 Fgrav=16726.1 Fnet=1145.9 N …`; `ExoUI: pilot panel opened (structure=1, seat block=9, …, dynamic=1, …)`. |
| `qa54_runC.log` | **Pilot panel on the full demo base** (`ExoConDemo` → `ExoPilotDynDemo` → `ExoPilotPanel`; tabs Обзор / Крафт / Инвентари / Доступ; `close`) | `ExoPilotDynDemo: structure #1 seat block #16 complete=1 …`; `ExoUI: pilot panel opened (structure=1, seat block=16, …, selA=7:0, selB=12:0)`; `ExoUI: pilot panel closed.` |
| `qa54_runD2.log` | Build menu «Управление» category (B key + real click on the chip) | screenshot shows 2 items with icons. |
| `qa54_runF.log` | Build HUD with `ExoConBuild wood_wall` | screenshot shows the «Дистанция» row. |

Screenshots (`Docs/Screenshots/`):

| File | Content |
|---|---|
| `stage54_pilot_prompt.png` | 3×3 platform + pilot seat model, HUD prompt `[F] Сесть / Кресло пилота / Панель пилота`. |
| `stage54_pilot_panel_overview.png` | Pilot panel, static seat structure: header «Кресло пилота / Панель управления подвижной базой» + seat icon, «Динамика и плавучесть» card first (chip «Статическая структура (на земле)», 1705 кг = блоки 1705 + инвентари 0, 0 % · 0 м³ / 10 м³, Архимед 0 кН · Тяжесть 16.7 кН · Баланс 0 кН ↔ равновесие, центр масс X 150 · Y 150 · Z 55 см, Блоков 10 · Машин 0, hint), summary cards and respawn/info panels below. |
| `stage54_pilot_panel_rich_overview.png` | Pilot panel on the full demo base + seat: static chip, 2502.4 кг (блоки 2464 кг + инвентари 38.4 кг), 0 % · 0 м³ / 12.47 м³, Тяжесть 24.5 кН, CoM, Блоков 17 · Машин 2; summary cards (38.4 кг · 4 хранилища, 3 Вт·ч / 2250 Вт·ч, +167.4 Вт, 6 / 76 слотов) and sidebar incl. «Кресло пилота». |
| `stage54_pilot_panel_dynamic.png` | **Dynamic floating platform over a lake**: orange «Динамическая структура (не связана с землёй)», 1705 кг, **18 %** with filled cyan bar and «1.76 м³ / 10 м³», Архимед 17.2 кН · Тяжесть 16.7 кН · **Баланс: +0.5 кН ↑** «вверх», CoM, sidebar metric «Дин.». |
| `stage54_pilot_panel_craft.png` | Pilot mode, «Крафт компонентов» on the demo base: assemblers strip, recipes with availability and [−]/[+] (identical to the base panel). |
| `stage54_pilot_panel_craft_empty.png` | Pilot mode, craft tab on the seat-only test structure: «В базе нет сборщиков», rows disabled with «Нет сборщика / постройте сборщик» (no overlap after the fix). |
| `stage54_pilot_panel_inventory.png` | Pilot mode, «Инвентари»: containers A/B + player inventory. |
| `stage54_pilot_panel_access.png` | Pilot mode, «Доступ»: mode chips, owner row with rights chips, refresh button. |
| `stage54_seated_hint.png` | Seated, pilot panel closed by Esc: HUD pill `[F] / [Esc] — покинуть кресло` above the hotbar, gameplay HUD visible. |
| `stage54_after_stand.png` | After pressing F: standing again, pill gone, no panel. |
| `stage54_build_menu_all.png`, `stage54_build_menu_control.png` | Build menu with 6 category chips; «Управление» filter: «Панель управления базой» + «Кресло пилота» (pilot-seat icon + 3D preview for the selected row). |
| `stage54_build_hud_distance.png` | Build mode HUD: «Дистанция | 6.0 м · Воздух · Ctrl+колесо» (cyan) among the other info rows. |

(`qa54_runB.log` is an earlier dynamic attempt where the platform landed on the shore — superseded by `qa54_runB2.log`.)

## 6. Limitations / notes for the integrator

1. **Ctrl+wheel projection distance binding**: `UExoUISubsystem::OnMouseWheel` contains BUILDSNAP's Ctrl+wheel branch
   (`Build->AdjustProjectionDistance(Delta)`) and my modal guard now includes `bPilotPanelOpen`, but in the current
   `AExoPlayerController` the mouse-wheel keys are bound to `HandleUIHotbarPrev/Next`, which do not route to
   `UExoUISubsystem::OnMouseWheel`. As a result Ctrl+wheel does not reach the build component from gameplay yet — the build
   HUD row displays `GetProjectionDistanceCm()` / `IsAirProjectionActive()` correctly (shows 6.0 м · Воздух), but BACKEND
   needs to call `UI->OnMouseWheel(±1)` (or `Build->AdjustProjectionDistance`) from the hotbar handlers for the Ctrl+wheel
   step to change the distance. Not editable by UI (Character/ belongs to BACKEND).
2. **F to stand up**: implemented in the UI (`Tick` fallback + `OnEscape` for Esc); BACKEND's `HandleUIInteract()` also stands
   the seated player up on F and was the path that fired in QA (`Client_OnPilotSeatChanged seated=0`, `Con: SitSeat … stood up`).
3. **Sitting distance**: `ExoSitSeat`/`SitSeat` requires the player to be within 500 cm of the seat; in the `ExoDynTest`
   scenario the player stands ~8.5 m from the platform, so the dynamic screenshot uses `ExoPilotPanel` (QA) to open the
   panel rather than sitting; the seated → panel path is exercised in the static run (`ExoPilotSeat`).
4. **Dynamic screenshot scenario**: `ExoDynTest 0 1` picks the nearest wet column, which can be a shallow shore spot where the
   platform lands and becomes static (`qa54_runB.log`); teleporting to a lake first (`ExoWaterLake`) gives real water and a
   floating dynamic structure (`qa54_runB2.log`). `ExoPilotDynDemo` is a QA-only helper (authoritative add + sync event).
5. `ExoPilotPanel`/`Exo.UI.QAPilot` open the pilot panel without changing the seated state (QA preview only); in normal
   gameplay the panel is opened by BACKEND's `Client_OnPilotSeatChanged(true, …)` after `[F] Сесть`.
6. Self-test failures at the time of writing are exclusively in RIVERS' Stage 5.2/5.4 hydrology checks (11 of 467 at the
   final run, 13 a few minutes earlier); no failures in base/industry/dynamics/pilot sections.
