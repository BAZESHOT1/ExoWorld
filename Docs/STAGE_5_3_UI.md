# Stage 5.3 — UI: build-menu categories by purpose + world-seed selection for a new game

User requests:
* **#7** «Раздели блоки по типам: Строительные блоки (Стены, полы, Деревянный блок и так далее), Хранение (хранилища, конвейеры, порты соединения), Производство (Очистители, сборщики), Энергия (Все генераторы энергии), Управление (Панель управления базой, кресло пилота и так далее)».
* **#8** «При создании новой игры в меню "Загрузить игру" невозможно выбрать сид - исправь это».

Build: `ExoWorldEditor Win64 Development` — **Succeeded** (final link `s53_final_build.log`, 11:05).
Self-test: `UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest …` → **425 checks, 0 failures** (`s53_selftest2.log`; a first run reported 1 failure — "Failed to delete vegetation delta file" — caused by another selftest process running concurrently on the shared `Saved/SelfTestWorlds/SelfTest` slot; the immediate re-run is clean).

---

## A. Build menu categories by purpose (`UI/SExoInventory.cpp`)

The integrator changed `EExoBlockCategory` in `Construction/ExoConstructionTypes.h` to
`Construction = 0, Storage = 1, Production = 2, Energy = 3, Control = 4`; Agent DATA re-categorised the 32 registry blocks
and updated `ExoBlocks::CategoryLabel`. The Inventory → «Строительство» tab (also used by the quick-build **B** menu) now follows
that enum end-to-end:

* **`BlockCategoryLabelDisp(EExoBlockCategory)`** — new labels (fallback if `ExoBlocks::CategoryLabel` is empty, plus the EN mapping):
  `Construction → «Строительные блоки» / “Construction blocks”`, `Storage → «Хранение» / “Storage”`, `Production → «Производство» / “Production”`,
  `Energy → «Энергия» / “Energy”`, `Control → «Управление» / “Control”`, default «Прочее» / “Other”.
* **Chips row**: «Все» + one chip per enum value `0 .. (int32)EExoBlockCategory::Control` → 6 chips in the 696·S wide inner row:
  «Все · Строительные блоки · Хранение · Производство · Энергия · Управление» (the existing two-pass auto-shrink of chip padding
  still applies). Fits at 1920×1080 and at 1280×720 without truncation.
* **Filtering** (unchanged pattern): `BuildFilter` 0 = all, `1..5` = category `BuildFilter − 1`; all clamps now use
  `(int32)EExoBlockCategory::Control + 1` (paint/click, QA override, `bfilter` QA script op).
* The Stage 5.2 **3D block previews** (`UExoBlockPreviewSubsystem`: 128×128 real-mesh thumbnails in the list rows + rotating
  real-mesh preview card) work unchanged for every category; verifying screenshots below show the thumbnails and cards for
  all five categories.

Resulting category contents (registry-driven; from the QA screenshots / registry source, 32 blocks total):

| Chip | QA `bfilter` | Blocks |
|---|---|---|
| Строительные блоки / Construction blocks | 1 | 18: 16 wood/stone family blocks (block, wall, floor, ceiling, corner, stairs, slope, frame × wood/stone) + `iron_sheathing`, `iron_frame` |
| Хранение / Storage | 2 | 6: `conveyor`, `container`, `pipe_corner`, `pipe_t`, `pipe_x`, `pipe_corner_t` |
| Производство / Production | 3 | 3: `refiner`, `assembler`, `assembler_advanced` |
| Энергия / Energy | 4 | 4: `battery_large`, `battery_small`, `solar_panel`, `wind_turbine_small` |
| Управление / Control | 5 | 1: `base_panel` |

No other UI file referenced the old category constants (grep for `EExoBlockCategory::` across `Source/ExoWorld/UI` → only `SExoInventory.cpp`).

### QA screenshots (`Docs/Screenshots/`, windowed 1920×1080, `QA53Cats`)

* `stage53_build_cat_all.png` — «Все»: 6 chips visible, list starts with wooden/stone blocks, 3D thumbnails + preview card.
* `stage53_build_cat_construction.png` — «Строительные блоки»: wooden block, stone block, wooden wall, stone wall, wooden floor, stone slab floor, wooden ceiling, … (18 blocks, scrollable).
* `stage53_build_cat_storage.png` — «Хранение»: conveyor pipe, container, pipe corner, T-pipe, X-pipe, corner-T pipe (6 rows, all 3D thumbnails).
* `stage53_build_cat_production.png` — «Производство»: refiner, assembler, advanced assembler (3 rows).
* `stage53_build_cat_energy.png` — «Энергия»: large battery, small battery, solar panel, small wind turbine (4 rows).
* `stage53_build_cat_control.png` — «Управление»: base control panel (1 row).
* `stage53_build_categories_1280x720.png` — 1280×720 windowed, «Хранение» filter: all 6 chips fit, list + preview card scale correctly
  (`S = 0.667`). (The red "Video memory has been exhausted" engine overlay in this capture comes from several other QA game
  instances running in parallel on this machine, not from the UI.)

Log: `Saved/Logs/qa53_cats.log` (`Exo.UI.PreviewLog 1` → `thumbs=32 pending=0`).

---

## B. World-seed selection for a new game on the Saves page («Загрузить игру»)

### `UI/ExoUISubsystem.h/.cpp`
* New overload **`void StartNewWorld(uint32 Seed)`**: builds the map options
  `Seed=%u&SaveSlot=World_<YYYYMMDD_HHMMSS>&ResetSave=1&SkipMenu=1&Quality=<preset>` (same pattern as `HostGame`, non-listen),
  logs `ExoUI: starting new single-player world (seed=%u, slot=%s).` and calls `ReopenLevelWithOptions(Options, false)`.
  `AExoGameMode::InitGame` parses `Seed=` from the URL options (verified in the log, see below).
* The old **`StartNewWorld()`** remains and delegates to `StartNewWorld(UExoWorldSettings::Get()->WorldSeed)` (default seed), so
  existing callers / QA scripts keep working.

### `UI/SExoMainMenu.cpp` (Saves page, `EExoMainMenuPage::Saves`)
* **«Новый мир» row is now a taller card (142·S instead of 88·S)** with a divider and a seed strip embedded directly in the row:
  label «Сид мира» / “World seed”, a real text field (216·S × 36·S, digits only, max 10 chars, orange focus frame + blinking caret,
  placeholder `12346`), a «Случайный» / “Random” chip button, and a dim range hint `0…4294967295`.
  The «Новый мир» sub-line now reads «Создать новый мир · выберите сид ниже» / “Create a new world · pick a seed below”.
* **Seed value**: `GetSeedFromText()` parses the digits as int64 and clamps to `uint32` (max 4294967295); an empty or all-zero
  value falls back to `UExoWorldSettings::Get()->WorldSeed`. Before launching, `StartNewWorldFromSeed()` writes the effective
  (clamped) seed back into the field.
* **«Случайный»**: `ApplyRandomSeed()` sets a random seed in `[1 .. 999 999 999]`, selects the «Новый мир» row and keeps the caret
  blinking; the preview column and field update immediately.
* **Editing**: clicking the field sets `ActiveField = EField::Seed` and selects the «Новый мир» row; digits are appended via
  `OnKeyChar` (existing `EField::Seed` branch: only `0–9`, max 10), Backspace deletes the last digit, **Esc now only drops the
  text-field focus** (a second Esc leaves the page as before — small behaviour change, previously Esc always navigated back even
  while a field was being edited). While the field is focused, digits edit the field instead of triggering menu hotkeys.
* **Starting the world**: the footer primary button «Создать мир» / “Create world” (`EHit::SavePrimary`, `SelectedSave == 0`)
  calls `StartNewWorldFromSeed()`; **Enter** with the «Новый мир» row selected and no field focused also starts it; Enter while
  the field is focused commits the field (drops focus). `LoadSave` / double-click / Delete are unchanged.
* **Seed persistence/sharing**: `SeedText` is shared with the Network (host) page. It is initialised once from
  `UExoWorldSettings::Get()->WorldSeed` the first time the Saves or Network page is opened (`bSeedInit`) and is no longer reset
  when re-entering the Network page — a seed typed on either page stays when switching pages and when reopening the Saves page.
* **Preview column («Новый мир» selected)**: shows an orange chip «Сид мира: N» with the effective (clamped) seed, the world
  description, the auto-generated slot name and the hint «Одинаковый сид — одинаковый мир. Измените сид слева и нажмите
  «Создать мир» или Enter.».
* **Scrolling**: the Saves list is now pixel-scrolled (`SaveScroll` float) because the first row is taller; the list is clipped
  to its viewport (`PushClip`/`PopClip`), wheel scrolling steps by one row, the scrollbar thumb is proportional to the total
  content height, and all hits created inside the list (rows, seed field, Random button) are clamped to the list viewport after
  painting (so a scrolled-out field can never be clicked in the header). The empty-state hint moved below the taller first card.

### QA evidence (windowed 1920×1080, main menu → «Загрузить»; real OS mouse drags/clicks and real key presses)

`Saved/Logs/qa53_seed_click.log` (`qa53_seed.py click`):
```
AExoGameMode::InitGame map='ExoWorld' options='?Name=Player?SaveSlot=QA53SeedC&ResetSave=1&Quality=Medium' -> seed=12346 slot='QA53SeedC' … netMode=0
Authoritative world ready: seed=12346 slot=QA53SeedC …
ExoUI: world ready -> MainMenu.
ExoUI: main menu opened (camera=yes, saves=213).
ExoUI: starting new single-player world (seed=777, slot=World_20261229_104715).
AExoGameMode::InitGame map='ExoWorld' options='?Seed=777&SaveSlot=World_20261229_104715&ResetSave=1&SkipMenu=1&Quality=Medium' -> seed=777 slot='World_20261229_104715' resetSave=1 quality=Medium (option) netMode=0
ExoNet: Authoritative world ready: seed=777 slot=World_20261229_104715 opLog=0 seq=0
ExoUI: world ready -> Gameplay (skip menu).
ExoUI: gameplay started (HUD widget ready).
```
Steps performed: clicked «Загрузить» in the root menu → Saves page; clicked «Случайный» (seed became a random 9-digit value);
clicked the «Сид мира» field, 10× Backspace, typed `777`; clicked «Создать мир» → new world started with seed 777.

`Saved/Logs/qa53_seed_enter.log` (`qa53_seed.py enter`): clicked the field, cleared it, typed `424242`, pressed **Enter**
(field committed) then **Enter** again (row selected) →
`ExoUI: starting new single-player world (seed=424242, slot=World_20261229_105306).` →
`AExoGameMode::InitGame … '?Seed=424242&SaveSlot=World_20261229_105306&ResetSave=1&SkipMenu=1&Quality=Medium' -> seed=424242 …` →
`Authoritative world ready: seed=424242 slot=World_20261229_105306`.

«Случайный» button (`qa53_seed.py random`, three captures of the field strip): `12346` → `478926945` → `401196321` (each click
produces a new random seed).

Screenshots (`Docs/Screenshots/`):

| File | Content |
|---|---|
| `stage53_saves_seed_field.png` | Saves page opened from the main menu: «Новый мир» card with «Сид мира» field (`12346`), «Случайный» button, range hint; save list below, preview column, footer |
| `stage53_new_world_seed_typed.png` | «Новый мир» row selected, field focused (orange frame, caret) with `777`; preview column shows chip «Сид мира: 777», slot preview and hint; footer «Создать мир» |
| `stage53_new_world_seed_777.png` | the new world actually booted with seed 777 (first-person gameplay, HUD, different terrain than the default seed) |

---

## Files changed

| File | Changes |
|---|---|
| `Source/ExoWorld/UI/SExoInventory.cpp` | `BlockCategoryLabelDisp` → 5 new categories (+ EN fallback), chips loop over `EExoBlockCategory::Control`, filter clamps / `bfilter` QA op updated to 0..5 |
| `Source/ExoWorld/UI/ExoUISubsystem.h/.cpp` | `StartNewWorld(uint32 Seed)` overload (Seed= map option + log), `StartNewWorld()` delegates with the settings seed |
| `Source/ExoWorld/UI/SExoMainMenu.cpp` | Saves page: taller «Новый мир» card with seed field + «Случайный» button; pixel-scrolled/clipped list; `SeedRandom` hit; `GetSeedFromText`/`ApplyRandomSeed`/`StartNewWorldFromSeed`; Enter-to-start; Esc drops field focus; «Новый мир» preview column with seed chip & hints; shared `SeedText` initialised from settings once and kept across Saves/Network pages; `#include "Layout/Clipping.h"` |
| `Docs/STAGE_5_3_UI.md`, `Docs/Screenshots/stage53_*.png` | this document + QA screenshots |

Not touched: `Construction/*`, `Character/*`, `Water/*`, `Trees/*`, `ExoUIStyle.*`, `SExoHud.cpp`, `SExoControlPanel.cpp`, `SExoBasePanel.cpp`, `SExoSpawnSelect.cpp`, tests. No git commits.

## Limitations / notes

* A seed of `0` (or an empty field) is treated as "use the default seed" (`UExoWorldSettings::WorldSeed`, 12346 in this project);
  «Случайный» produces 1..999 999 999. The field accepts up to 10 digits; values above 4 294 967 295 are clamped.
* The seed editor lives on the Saves page (opened from the main menu «Загрузить»); the Network page keeps its own seed/slot fields
  sharing the same remembered seed. The pause-menu Settings sub-pages have no Saves page, so nothing changes there.
* Enter inside the seed field commits the field; a second Enter (or «Создать мир») starts the world. This avoids accidental
  world creation while typing.
* `Saved/WorldSaves` on this QA machine contains 200+ slots from all agents' runs, so the Saves list shows a scrollbar; the
  new-world row is always the first entry and is visible at scroll 0.
* QA driver scripts are temporary files under `C:\Users\vital\AppData\Local\Temp\opencode\` (`qa53_seed.py`, `qa53_720.py`,
  `qa51_marks.py`); logs in `Saved/Logs/qa53_*.log`.
