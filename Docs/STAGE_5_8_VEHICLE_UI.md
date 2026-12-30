# ExoWorld Stage 5.9 — Vehicle tuning UI redesign (Agent VEH-UI)

Complete UX rework of the vehicle running-gear tuning tab «Движение» / "Movement" (tab 4 of the base / pilot panel).
The tab used to be a flat list of every unit × every slider/chip; it is now a structured tuning console with a live
status card, unit selector, presets, global quick sliders, grouped per-unit rows with hints, reset-to-default,
wheel stepping, fine tuning and a proper scroll view.

## Files

| File | What |
|---|---|
| `Source/ExoWorld/UI/ExoVehiclePanel.h` | **New.** Pure helpers (field range/discrete detection/snap/section/labels/hints/format/chip labels, preset table + `BuildPreset`, `RunSelfTests`) and `ExoVehPanel::FVehiclePanel` (all state, layout, painting, input, throttled `SetVehicleSettings` sends for the tab). |
| `Source/ExoWorld/UI/ExoVehiclePanel.cpp` | **New.** Implementation of the above (~2100 lines). Self-contained: only depends on `ExoVeh::IsFieldApplicable/FieldRange/FieldLabel/FormatFieldValue/ClampFieldValue/ApplyDefaultSettings`, `EExoVehicleField::Count`, `FExoVehicleSettings::Get/Set`, `FExoVehicleState`, `FExoVehicleBlockState`, `ExoBlocks`, `ExoUI::*` style helpers and `UExoConstructionSubsystem::SendRequest`. |
| `Source/ExoWorld/UI/SExoBasePanel.cpp` | Removed the old vehicle block (helpers `Veh*`, `FMove*`, `PaintMovement`, `SendVehicleValue`, old members, old `FBPLayout::Move*`). The widget now owns `mutable ExoVehPanel::FVehiclePanel VehPanel;` and forwards: `Tick` → `SetContext` / `OnPanelOpened` / `CancelDrag` / `Tick`; `OnPaint` case 4 → `VehPanel.Paint`; `ComputeLayout` tab 4 → `VehPanel.BuildLayout(Struct, Content, S, IsPilotMode())`; `OnMouseButtonDown` tab 4 → `VehPanel.OnMouseDown` (returns `Capture` → `CaptureMouse`); `OnMouseUp` / `OnMouseMove` while `VehPanel.IsCapturing()`; `OnMouseWheel` tab 4 → `VehPanel.OnMouseWheel`; `OnKeyDown` 1..5 → `VehPanel.CancelDrag()`; footer hint on tab 4 updated. Nothing else in the widget changed (tabs 0..3, sidebar, header, drag ghost, tooltip, Esc/close logic untouched). |
| `Docs/STAGE_5_8_VEHICLE_UI.md` | This document. |

Not edited: `Construction/*`, `Character/*`, `Stage4/*`, `Config/*`, `Tests/*`, `ExoVehicleTypes.h`, `ExoVehiclePhysics*`.
No git commits.

## 1. Old UX problems

- One flat list: for the selected unit only — 9–13 identical rows with tiny labels, no grouping, no explanation what a
  field does; picking another unit required scrolling a separate list with 3-line rows.
- No presets, no way to change all wheels/tracks at once (e.g. "make all wheels faster" needed N × clicks).
- No live feedback besides the unit row: no warnings ("no power", "airborne", "flipped"), no contacts count, no
  available power supply vs. estimated max draw, no per-unit steer/slip/travel telemetry.
- Slider UX: only the narrow 14 px track band started a drag (the row looked pressable but was not), no wheel step, no
  fine adjustment, no reset to default, no default marker, no double-click reset.
- Discrete modes shared one ambiguous row ("Режим руля: [chips]" right of nothing) and had inconsistent labels
  (`VehChipLabelDisp` duplicated in the panel vs. `ExoVeh::FormatFieldValue` in the backend).
- The settings column was clipped, not scrollable; new backend fields would not show up (hard `switch` copies of
  labels/ranges/formats in the panel were already drifting from `ExoVehiclePhysics.cpp`).
- Throttle/dedup state was a single (block, field) slot — impossible to drag a multi-unit control.

## 2. New layout (inside the panel content rect 1186×732·S; identical in S-units at 1920×1080 and 1280×720 because every
size is multiplied by `ExoUI::Scale(LocalSize)` = min(W/1920, H/1080))

```
┌──────────────────────────────────────────────────────────────────────────────────────────────────────────────┐
│ [vehicle] Колёсная · 4 колеса          │ УПРАВЛЕНИЕ        │ ЭНЕРГИЯ               [⚠ Нет опоры][⚠ Нет энергии]│
│   55 км/ч [D]                          │ ГАЗ      ▓▓▓░░  +45% │ Сейчас  Средняя  Пик  Макс.оценка  Запас      │
│ Масса: 1 250 кг · Опор: 4/4 · активны  │ РУЛЬ   ░░▓▓░░   +20% │ 420 Вт  380 Вт  900 Вт  1.6 кВт   1.0 кВт     │
│                                        │ ТОРМОЗ  ░░░░░     0% │ ▓▓▓▓▓▓▓▓│▓▓▓░░░░░  Запаса хватает…  Батареи: …│
├──────────────────────────────────────────────────────────────────────────────────────────────────────────────┤
│ ДВИЖИТЕЛИ        [W/S] газ / назад [A/D] поворот [Пробел] тормоз [F] встать [K] панель [T] фонарик           │
│ [Все (4)] [●К1] [●К2] [●К3] [●К4] …                                     (chips wrap to extra rows if needed)  │
├───────────────────────────────────────────────────────────── scroll view ────────────────────────────────── ▐█ │
│ ┌ ПРЕСЕТЫ  [✓Стандарт] [Быстрый] [Внедорожник] [Маневренный]        пресеты и быстрые ползунки — для всех ┐ │
│ │ КОЛЁСА   Макс. скорость   55 км/ч │ Мощность    2.0 кВт │ Давление шин 1.00 │ Угол руля  30°            │ │
│ │          [−] ▓▓▓▓▓●░░░ [+]        │ [−] ▓▓▓▓●░░░ [+]    │ [−] ▓▓▓▓▓●░░ [+]  │ [−] ▓▓▓●░░░ [+]           │ │
│ └──────────────────────────────────────────────────────────────────────────────────────────────────────────┘ │
│ ┌ [icon] Колесо 3×3 [К2] [Переднее левое] [Рулевое (авто)]                          диаметр 3 бл. [Блок #12] ┐ │
│ │   ● Опора В опоре  Нагрузка 1.20 кН  Ход +3.4 см  Руль +12°  Скольжение +4%  Ток 120 Вт   Оценка макс.: …│ │
│ │ ──────────────────────────────────────────────────────────────────────────────────────────────────────── │ │
│ │ ХОДОВАЯ ────────────────────────────────────────────────────────────────────────────────────────          │ │
│ │ Жёсткость подвески         1.25                [↺] │ [−] ▓▓▓▓▓▓●░░░░░░░ [+]   (│ = default marker)       │ │
│ │ Выше — меньше крен, но…                            │                                                       │ │
│ │ Нелинейность               0.30                [↺] │ [−] ▓▓▓●░░░░░░░░░░░ [+]                             │ │
│ │ …                                                  │                                                       │ │
│ │ ПРИВОД ──────────────────────────────────────────────────────────────────────────────────────────          │ │
│ │ … Макс. скорость / Мощность привода / [Режим привода: Авто|Вперёд|Реверс|Откл] [↺]                        │ │
│ │ РУЛЕНИЕ ─────────────────────────────────────────────────────────────────────────────────────────         │ │
│ │ … Режим руля chips / Макс. угол поворота (wheels) / Сила поворота, Разворот на месте, Режим гусениц       │ │
│ │ ДОПОЛНИТЕЛЬНО ────────────────────────────────────────────────────────────────────────────────────         │ │
│ │ … every field appended to EExoVehicleField (auto)                                                         │ │
│ │ Питание: движители потребляют энергию… (wrapped note, ≤3 lines)                                            │ │
│ └──────────────────────────────────────────────────────────────────────────────────────────────────────────┘ │
└──────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

- **Status card** (fixed, 116·S high, `FExoVehiclePanel::Paint`): class pill with unit counts (`Колёсная · 4 колеса`,
  `Гусеничная · 2 гусеницы`, `Смешанная · 4 колеса + 2 гусеницы`; RU plural forms + EN), big speed + `км/ч` +
  direction badge `D`/`N`/`R` (green / grey / orange), mass `кг`, `Опор: N/M` (green all / orange partial / red zero),
  active status; input bars ГАЗ/РУЛЬ (bipolar) and ТОРМОЗ from `S.Vehicle.Throttle/Steer/Brake`; energy column:
  `Сейчас / Средняя / Пик / Макс. оценка / Запас` (`PowerW / AvgPowerW / PeakPowerW / EstMaxPowerW / SupplyW`),
  power bar (now fill, supply tick, cyan `EstMax` tick), battery line `Батареи: stored / capacity (N%)`, and warning
  chips: `Нет опоры` (0 contacts), `Перевёрнут` (`Rotation.GetUpVector().Z < 0.35`), `Нет энергии`
  (supply < 1 W while est. max > 1 W, or batteries empty without generation), `Не хватает N Вт` (supply < est. max),
  `Низкий заряд` (<15 % charge and generation < est. max).
  `SupplyW = TotalGenW + Σ Def.MaxDischargeW` over complete `bStoresPower` blocks with `ChargeWh > 1` (an estimate of
  what the grid can deliver to the drivetrain).
- **Unit selector card** (fixed, 62·S + 31·S per extra chip row): caption «ДВИЖИТЕЛИ» + driving key legend right-aligned
  on the caption row (`W/S — газ / назад`, `A/D — поворот`, `Пробел — тормоз`, `F — встать`, `K — панель`,
  `T — фонарик`; the legend row is dropped whole only if it does not fit) + chips: `Все (N)` then `К1..Кn` (wheels) and
  `Г1..Гn` (tracks; EN `W1..`, `T1..`). Each unit chip carries a status dot: green = contact, orange = contact with
  `|slip| > 0.35`, grey = airborne; the selected chip is orange.
- **Scroll view** (rest of the content, clipped, wheel + draggable thin scrollbar at the right edge, scroll clamped):
  - **Quick card**: `ПРЕСЕТЫ` buttons (✓ check + orange border when the preset is currently applied to all target
    units) and, per unit kind present, a row of 4 global quick sliders (label + value + `[−] track [+]`):
    wheels → `Макс. скорость`, `Мощность`, `Давление шин`, `Угол руля`; tracks → `Макс. скорость`, `Мощность`,
    `Сцепление`, `Сила поворота`. A quick slider reads the value of the first unit of the kind, shows an orange dot
    when units of that kind differ, and writes to **every unit of that kind** (each with its own applicable field).
  - **«Все» mode** (chip `Все`): telemetry table of every unit — `#` chip, name, position, contact, load (кН), travel
    (см), steer (°, wheels) or compression (%, tracks), slip (%), power. Hover highlight; clicking a row selects the unit.
  - **Unit card** (selected unit): header with icon, name, orange unit chip (`К2`), position pill (computed from the
    seat frame `S.Vehicle.ForwardLocal`, seat block centre and the spread of all unit positions: `Переднее левое`,
    `Заднее правое`, `Среднее`, `По центру`; tracks: `Левая гусеница` / `Правая гусеница` / `Гусеница · центр`), role
    pill (wheel: `Рулевое (авто)` / `Ведомое (авто)` / `Рулевое` / `Фиксированное` / `Инверсное` from `SteerMode`;
    track: steering mode), size text, `Блок #N` pill; live telemetry line (contact dot, load кН, travel см, steer °
    or compression %, slip %, current power W, estimated max power of this block). Then field sections:
    `ХОДОВАЯ` (Stiffness, Nonlinearity, RideHeight, TirePressure, Grip) → `ПРИВОД` (MaxSpeedKmh, DrivePowerKW,
    DriveMode) → `РУЛЕНИЕ` (SteerMode, MaxSteerDeg, TrackSteerStrength, TrackPivotSteer, TrackSteerMode) →
    `ДОПОЛНИТЕЛЬНО` (any field id not in the known sets). Only fields passing `ExoVeh::IsFieldApplicable(Part, Field)`
    are generated.

## 3. Interactions

| Element | Action |
|---|---|
| Slider band (unit row, height 32·S; quick cell 26·S) | LMB anywhere → value from cursor X (`SnapFieldValue`), captured mouse; drag keeps working outside the row vertically; sent immediately on press, then throttled (~12 Hz, trailing value flushed by `Tick` while the button is held still and always on mouse-up). |
| Shift while dragging / clicking `−` `+` | Fine grid = step / 5 (e.g. speed 5 → 1 km/h, power 0.25 → 0.05 kW, stiffness 0.05 → 0.01), so the step stays on the field range. |
| Mouse wheel over a slider band | One step up/down (Shift = fine step). |
| Double-click on a slider band | Reset that field to the block default (`ExoVeh::ApplyDefaultSettings` on a temp struct); for quick sliders every unit of the kind resets to its own default. |
| `−` / `+` steppers | `current ∓ step` snapped (Shift = fine). |
| Reset button `↺` (right of each continuous row; on discrete rows only when modified) | Send the default value. Bright icon = modified, dim = already default. |
| Discrete rows | Pill chips generated from the field range (0..3 or 0..1), labels from `ExoVeh::FormatFieldValue` on a temp struct (fallback: number); active chip = orange fill. |
| Value text | Orange when the value differs from the default or is being dragged; a tick on the track marks the default position. |
| Preset buttons | Apply the preset bundle to all units targeted by the preset (wheels / tracks / both). |
| Quick sliders | Edit all units of that kind (drag, steppers, wheel, double-click reset). |
| Unit chips / table rows | Select a unit or «Все». Selection is validated in `BuildLayout` (invalid → first unit). |
| Scroll | Mouse wheel anywhere over the scroll view (not over a slider band) or over the content below the header; draggable scrollbar thumb/track; clamped to `[0, MaxScroll]`. |
| Tabs `1..5`, Esc, K | Unchanged: switching tabs / closing cancels an active drag (`VehPanel.CancelDrag`); `5` still selects tab 4. |

### Request path / throttling
`ExoVehPanel::FVehiclePanel::SendValue(Block, Field, Value, bThrottle)`:
`FExoConRequest { Type = SetVehicleSettings (20), A = StructureId, B = BlockIndex, C = (int32)Field, FloatA = Value }`
via `UExoConstructionSubsystem::SendRequest(PC, Req)` (server-authoritative, same as before; works on listen host and
clients). Discrete values are rounded + clamped; continuous values are clamped to the field range.
Dedup table `LastSent[(block, field)] → {value, time}`: identical value (|Δ| < 0.004) is not re-sent. With
`bThrottle = true` (drags) a send within 0.08 s is parked in `Pending[(block, field)]` (newest value wins) and flushed
by `Tick` (called from `SExoBasePanel::Tick` while tab 4 is active) or by mouse-up (`bThrottle = false`).
Steppers, chips, presets and resets send immediately (`bThrottle = false`). The dedup table supports multi-unit drags
(quick sliders) — the old single-slot throttle could not.

Logs (`LogExoWorld`): `ExoUI: SetVehicleSettings request struct=%d block=%d field=%d value=%.3f.` (unchanged format),
`ExoUI: movement slider drag start/end …`, `ExoUI: movement slider reset-to-default …`,
`ExoUI: movement field reset-to-default …`, `ExoUI: vehicle preset %d applied struct=%d units=%d.`,
`ExoUI: movement tab selected unit block=%d (#%d).` (block = -1 for «Все»).

## 4. Presets (`ExoVehPanel::BuildPreset`)

Every preset starts from `ExoVeh::ApplyDefaultSettings(Def, Base)`; overrides use `FExoVehicleSettings::Set` (clamped
via `ExoVeh::ClampFieldValue`), are skipped when `!ExoVeh::IsFieldApplicable(Part, Field)`, and are snapped with
`SnapFieldValue` (range/step from `ExoVeh::FieldRange`). `Стандарт` emits every applicable field with its exact
default. Only values differing from the base are emitted for the other presets.

| Preset | RU / EN | Targets | Overrides (relative to block defaults) |
|---|---|---|---|
| Standard | Стандарт / Standard | wheels + tracks | none — all applicable fields = defaults |
| Fast | Быстрый / Fast | wheels + tracks | MaxSpeed ×1.45, DrivePowerKW ×1.75, Stiffness ×1.25, Nonlinearity 0.30, RideHeight −0.20, TirePressure 1.05 (wheels), Grip 1.00 (tracks), MaxSteerDeg 26° (wheels), TrackSteerStrength 1.05 (tracks), modes Auto, pivot On |
| Offroad | Внедорожник / Off-road | wheels + tracks | RideHeight +0.40, Stiffness ×0.80, Nonlinearity 0.75, TirePressure 0.85 (wheels), Grip 1.40 (tracks), MaxSpeed ×0.75, DrivePowerKW ×1.35, MaxSteerDeg 38° (wheels), TrackSteerStrength 1.40 (tracks), modes Auto, pivot On |
| Agile | Маневренный / Agile | wheels only | MaxSteerDeg 42°, SteerMode Auto, DriveMode Auto, MaxSpeed ×0.85, DrivePowerKW ×1.10, Stiffness ×1.05, RideHeight −0.10, TirePressure 1.10, Nonlinearity 0.40 |
| Tank | Тягач / Tank | tracks only | TrackSteerStrength 1.60, TrackPivotSteer On, TrackSteerMode Differential, DriveMode Auto, Grip 1.45, Stiffness ×1.20, RideHeight +0.10, Nonlinearity 0.50, MaxSpeed ×0.85, DrivePowerKW ×1.45 |

Example (wheel 3×3 defaults 55 km/h, 2.0 kW): Fast → 80 km/h, 3.5 kW, stiffness 1.25, ride −0.2; Offroad → 40 km/h,
2.75 kW, ride +0.4. Preset buttons shown: `Agile` only when the structure has wheels, `Tank` only when it has tracks.
The `✓` state compares each target unit's live settings with `BuildPreset(..., &Target)` (tolerance 0.015 continuous,
0.01 discrete).

## 5. Localization

All strings go through `EXOLOC(Ru, En)` (RU primary/default, EN secondary via `Exo.UI.QAScript "lang en"` or the
settings). Field labels/formats/chips come from `ExoVeh::FieldLabel` / `FormatFieldValue` with `bRu =
(ExoLoc::GetLanguage() == Russian)`, so the backend owns their RU/EN wording. Position/role badges, warnings, hints,
preset names, quick-slider captions, legend, empty state and the power note are localized in `ExoVehiclePanel.cpp`.
Number formatting uses the panel's existing compact style (`FmtNum`, `FmtPower`, `FmtWh`, `CountNoun` with RU plural
rules). English strings are slightly longer; labels/values are ellipsized to their column so nothing overlaps.

## 6. How new backend fields appear automatically

- Rows are generated in `BuildLayout` by iterating `for (f = 0; f < (int32)EExoVehicleField::Count; ++f)` and keeping
  fields where `ExoVeh::IsFieldApplicable(Def->VehiclePart, f)` is true. There is no per-field code in the layout.
- **Range / step**: `ExoVeh::FieldRange`; if it reports an empty range (new field not configured yet) `GetFieldRange`
  falls back to `0..1 step 0.05` so the row still renders and sends values.
- **Discrete vs continuous** is inferred from the range: step ≥ 1 on an integer range ≤ 3.5 → chips for every value from
  `round(Min)` to `round(Max)` (0..3 modes, 0..1 toggles). Anything else → slider. Chip captions come from
  `ExoVeh::FormatFieldValue` on a temp settings struct with `Set(Field, v)` (fallback: the number).
- **Label**: `ExoVeh::FieldLabel(Field, bRu)` → other language → `Параметр #id` / `Parameter #id`.
- **Formatted value**: `ExoVeh::FormatFieldValue(Field, settings, bRu)` → fallback `%.2f`.
- **Section**: known Stage 5.6/5.8 field ids map to Ходовая/Привод/Руление; every other id (i.e. anything appended to
  the enum by VEH-CORE, e.g. SteerResponse / BrakeStrength / AutoHold) goes to `ДОПОЛНИТЕЛЬНО` / `ADDITIONAL` with the
  generic hint «Дополнительный параметр ходовой». The layout is a vertical stack, so 10–15 fields per unit simply
  extend the scroll content (wheel: 9 rows + extra; track: 10 rows + extra).
- **Defaults** for reset / double-click / `Стандарт` come from `ExoVeh::ApplyDefaultSettings(Def, Tmp).Get(Field)`.
- **Presets** only touch the 13 known fields; new fields keep their defaults when a preset is applied and are not part
  of the preset's `✓` comparison.

Assumption: new fields are appended after the Stage 5.8 values and `FExoVehicleSettings::Get/Set` + the three
`ExoVeh::` export functions know about them (as agreed with VEH-CORE). New continuous fields are not added to the 4
global quick sliders (they stay MaxSpeed / DrivePowerKW / TirePressure|Grip / MaxSteerDeg|TrackSteerStrength); they are
always available per unit, and via «Все» → select unit.

## 7. QA hooks preserved

- `ExoPilotPanel [StructureId] [BlockIndex]`, `ExoBasePanel`, `ExoBasePanelTab 4`, `Exo.UI.QABaseTab 4` — unchanged
  (tab 4 still «Движение», tab strip, focus, Esc/K/keys `1..5` untouched).
- `Exo.UI.QAScript` commands (`pilotpanel <id>`, `basetab 4`, `lang en|ru`, `wait`, …) unchanged — no UI subsystem
  edits were needed.
- Log lines listed in §3 keep the old grep names (`SetVehicleSettings request`, `movement tab selected unit block=`,
  `movement slider drag start/end`) and add `vehicle preset … applied`, `movement slider reset-to-default`,
  `movement field reset-to-default`.
- `SExoBasePanel` public surface (`CreateBasePanelWidget`, `IsBasePanelOpen`/`IsPilotPanelOpen` usage, `UExoUISubsystem`
  panel state) untouched; tabs 0..3 code paths untouched.

## 8. Self-tests

`ExoVehPanel::RunSelfTests(TArray<FString>& OutFailures)` returns the number of checks (pure helpers: discrete
detection incl. 0..1 toggles such as `TrackPivotSteer`, `AutoHold`, `SpeedSteerLimit`, snapping/clamping/fine grid,
unknown-field range/label/format/section fallbacks, chip labels, appended Stage 5.9 backend fields landing in `Extra`,
Standard/Fast/Offroad/Agile/Tank preset bundles on synthetic wheel 3×3 / track 2×9 defs, applicability, target masks).
It is **not wired** into `Tests/ExoSelfTestCommandlet.cpp` (not owned by VEH-UI). It runs through a console command
registered in `ExoVehiclePanel.cpp`:

- `ExoVehPanelSelfTest` (console / `Exo.UI.QAScript "exec ExoVehPanelSelfTest"` / `-ExecCmds`) → logs
  `ExoVehPanelSelfTest: N checks, M failures.` and one `[FAIL] …` line per failed check.

The integrator can also call it from the UI suite in one line: `Checks += ExoVehPanel::RunSelfTests(Failures);`
(include `UI/ExoVehiclePanel.h`).

## 9. What VEH-QA should capture / verify

1. Rover (4 wheels, battery + pilot seat), pilot panel (`ExoPilotPanel <sid>` → `ExoBasePanelTab 4`) at 1920×1080:
   status card (class «Колёсная · 4 колеса», speed/D badge, power stats, bar), legend row, unit chips `Все (4) К1..К4`
   with green dots, presets row, wheels quick row, unit card with pills and telemetry.
2. Click `Быстрый` → values change (speed ≈ ×1.45 snapped, power ×1.75), button gets ✓; `Стандарт` restores.
3. Drag the `Мощность` quick slider → all 4 wheels get the same value (log shows 4 `SetVehicleSettings request`
   lines per throttle tick, block ids of all wheels); steppers on the unit row; Shift-drag (fine) e.g. speed step 1.
4. Mouse wheel over a slider → one step; double-click → reset to default; `↺` button → reset; wheel over card body →
   scroll; scrollbar drag; content scrolled to the bottom shows the power note and the last section.
5. `Все` chip → table of 4 units with live telemetry; click a row → switches to that unit. `К2` chip → rear/left
   position pill if the layout allows.
6. Tracked vehicle (2 tracks `track_2x9` or `track_3x16` + pilot seat): class «Гусеничная · 2 гусеницы», chips
   `Все (2) Г1 Г2`, presets `Стандарт / Быстрый / Внедорожник / Тягач` (no `Маневренный`), quick row `… Сцепление,
   Сила поворота`, unit card shows `Левая/Правая гусеница`, section РУЛЕНИЕ with `Сила поворота гусениц`,
   `Разворот на месте` (2 chips Выкл/Вкл) and `Режим поворота гусениц` (4 chips).
7. Warning chips: remove batteries / drain → `Нет энергии` / `Не хватает N Вт`; airborne structure → `Нет опоры`;
   flipped structure → `Перевёрнут`.
8. 1280×720: same layout scaled ×0.667 — check text legibility and that nothing overlaps/clips; scrolling works.
9. EN (`Exo.UI.QAScript "lang en"`): class «Wheeled · 4 wheels», chips `W1..`, legend `W/S throttle …`, hints and
   roles in English; quick labels «Max speed / Power / Tire pressure / Steer angle».
10. Empty state (structure without wheels/tracks on tab 4): icon + text as before.
11. Drive with the panel open/closed: telemetry updates live, values read back from the server snapshot after edits
    (optimistic local preview only during an active drag).

## 10. Unverified / limitations

- No windowed run by VEH-UI (per instructions); compile + headless self-test only. Everything visual is verified by
  VEH-QA's screenshots.
- SupplyW is an estimate (`TotalGenW + Σ MaxDischargeW` of non-empty batteries); it does not subtract other consumers
  (machines/lights) and does not account for a charge-only battery mode.
- Vehicle class direction badge is `D`/`N`/`R` with colour only (no separate arrow glyph).
- With very many units (e.g. > 20) the selector chips wrap to extra rows and shrink the scroll view (the view has a
  40·S minimum).
- Preset double-click/undo: n/a — presets are plain action buttons; `Стандарт` is the reset-all.
- Position pills rely on unrotated block cell bounds (`CellToLocalCm` + half size) and the seat frame; a rotated
  track/wheel block may be classified slightly off along the 60 cm axle spread threshold.
- Quick sliders show the first unit's value with an orange `*` / dot when units differ; they overwrite all units of the
  kind on edit (no "relative" edit).
- `RunSelfTests` is not called by `ExoSelfTestCommandlet` (file not owned).
- If VEH-CORE's `ExoVeh::FieldRange/FieldLabel/FormatFieldValue` do not yet handle a newly appended field, the UI
  falls back gracefully (0..1 slider, `Параметр #id`, `%.2f`), but the row will be meaningful only once the backend
  exports its range/label/format.
- Backend physics / drive feel (`ExoVehiclePhysicsExt.*`, `ExoVehicleTypes.h` additions) is owned by VEH-CORE and was
  in flux during this work; the UI uses only the exported contract listed above.

## 11. Build / verification status (VEH-UI)

- Editor build: **Succeeded** (`Build.bat ExoWorldEditor Win64 Development -Project=… -WaitMutex -FromMsBuild -NoHotReload`;
  last successful link 02:12 local after the final `ExoVehiclePanel.cpp` edit; chunk `Module.ExoWorld.9.cpp` =
  `ExoVehiclePanel.cpp` + `SExoBasePanel.cpp` compiled with no errors). Earlier failures during the session came from
  concurrently edited files of other agents (`Construction/ExoVehiclePhysicsExt.cpp`, `Water/ExoWater*.cpp`), not from
  UI files; `UnrealEditor` was checked before every build and never killed.
- `ExoVehPanelSelfTest` (new console command, run headless via `UnrealEditor-Cmd.exe … -ExecCmds=ExoVehPanelSelfTest
  -nullrhi -unattended`): **49 checks, 0 failures** (against the live Stage 5.9 backend: 17 fields incl. SteerResponse /
  BrakeStrength / AutoHold / SpeedSteerLimit).
- Headless `ExoSelfTest` after the final link: **898 checks, 6 failures** — all 6 are vehicle-physics / water checks
  owned by VEH-CORE / the water agent (braking, 15° slope, bumps, reverse interlock, ford + bank exit, sloped chute);
  **0 UI/panel failures**.
- Backend state at the time of the final UI build: `EExoVehicleField::Count = 17` (13 Stage 5.6/5.8 + SteerResponse,
  BrakeStrength, AutoHold, SpeedSteerLimit); the UI picks all four up automatically (2 sliders + 2 toggles under
  `ДОПОЛНИТЕЛЬНО`) with labels/ranges/formats from `ExoVeh::*` and dedicated hints in `FieldHint`.
- Not done by VEH-UI: windowed visual QA (left to VEH-QA, checklist in §9).
