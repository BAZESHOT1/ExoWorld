# ExoWorld Stage 5.6 — Vehicle UI (Agent VEH-UI)

Build-menu category «Движение» / "Movement", vehicle part vector icons, the shared base/pilot panel Movement tab
(per-unit telemetry + settings) and the seated driving HUD strip.

## Files changed

| File | What |
|---|---|
| `Source/ExoWorld/UI/SExoInventory.cpp` | `BlockCategoryLabelDisp`: `EExoBlockCategory::Movement` → «Движение»/"Movement" (+ EN fallback). Category chip loop / build filter clamps / QA `bfilter` range extended from `Control` to `Movement` (chips 0=Все … 5=Управление, 6=Движение). |
| `Source/ExoWorld/UI/ExoUIStyle.cpp` | Vector icons in `DrawIcon`: `block_wheel_1x1/3x3/5x5`, `block_track_1x5/2x9/3x16`, UI glyph `vehicle`. |
| `Source/ExoWorld/UI/ExoUIStyle.h` | Doc comment for the new icon ids. |
| `Source/ExoWorld/UI/ExoUISubsystem.h/.cpp` | `SetBasePanelTab` clamps to 0..4; `ExoBasePanelTab` QA command/help text accepts 0..4. |
| `Source/ExoWorld/UI/SExoBasePanel.cpp` | 5th tab «Движение»/"Movement" (index 4) in base panel and pilot panel modes: layout, painting, mouse/wheel/key handling, slider drag state, `SetVehicleSettings` requests. Sidebar: Wheel/Track family labels + contact/power state for vehicle blocks. |
| `Source/ExoWorld/UI/SExoHud.cpp` | Driving strip in `PaintSeatedHint`: speed, power, active pill, driving key hints when the seated structure has vehicle parts and the pilot panel is closed. |
| `Docs/STAGE_5_6_VEHICLE_UI.md` | This document. |

No files outside the VEH-UI ownership list were edited.

## 1. Build menu — «Движение»

- The category chip row on the Build tab is generated from the `EExoBlockCategory` enum up to `Movement`, so the chips are
  now: Все / Строительные блоки / Хранение / Производство / Энергия / Управление / Движение (7 chips; `FRect Chips[8]` already
  had room, the row fits the 1500·S panel on one line — padding shrinks to 6·S/4·S if a translation is wider).
- All 6 blocks (`wheel_1x1`, `wheel_3x3`, `wheel_5x5`, `track_1x5`, `track_2x9`, `track_3x16`) show up under «Движение» when
  `ExoBlocks` registry supplies them, and under «Все». Listing is registry-driven (`ExoBlocks::All()` filtered by
  `B.Category`), previews use `ExoBlockPreviewSubsystem` (`MeshCompletePath`) which has no category filter — nothing to change.
- Icons (`ExoUIStyle.cpp`, `DrawIcon`, 24×24 normalised pen, stroke ≈ 1.8):
  - `block_wheel_1x1`: thin tire + rim + 4 spokes + hub + small suspension strut.
  - `block_wheel_3x3`: larger tire, 6 spokes, 8 sidewall tread ticks.
  - `block_wheel_5x5`: heavy tire (double stroke), 8 spokes, lugs + bead-lock dots.
  - `block_track_1x5`: slim caterpillar belt loop (double outline) with 3 road rollers + top notches.
  - `block_track_2x9`: medium loop with 5 rollers + top/bottom tread bars.
  - `block_track_3x16`: tall loop with 7 small road wheels, 2 raised sprockets/idlers, tread bars.
  - `vehicle`: wheel + motion lines, used for the Movement tab glyph and empty-state icon.
  - Unknown ids keep falling back to the neutral rounded square + dot (`DrawIcon` else branch), and `DrawItemIcon`
    falls back to the rounded tile + vector glyph for any id missing from the atlas (`block_*` icons are not in the atlas).
  - Icon ids are compared lowercase (`DrawIcon` lowercases `IconId`); all new ids are lowercase.

## 2. Base / pilot panel — 5th tab «Движение» (index 4)

`SExoBasePanel` serves both the base control panel and the pilot seat panel. The tab strip now has 5 tabs
(`TabRect[5]`, widths 228/306/196/176/172·S; the tab row total is 1072·S + gaps ≈ 1120·S, fits the 1500·S panel).
The tab is visible in both modes. Keyboard shortcut `5` switches to it (`1..4` unchanged).

The page reads the live client-synced structure snapshot each frame (`ComputeLayout` runs on every paint / mouse event).

### Data source
- Vehicle units = complete blocks whose `FExoBlockDef::VehiclePart` is `Wheel` or `Track`, in block order.
- Telemetry: `S.Vehicle` (`bHasVehicleParts, bVehicleActive, Throttle, Steer, Brake, SpeedKmh, PowerW, AvgPowerW,
  PeakPowerW, EstMaxPowerW, UnitCount, AvgPowerByBlock, PeakPowerByBlock, EstMaxPowerByBlock`).
- Per-unit runtime: `Block.VehicleState` (`bContact, LoadN, PowerW`).
- Per-unit settings: `Block.Vehicle` (`FExoVehicleSettings::Get/Set`).

### Layout
- **Summary strip** (top, 92·S high):
  - speed `NN км/ч` (big) + status dot/text «Движители активны / не активны»;
  - three input bars: ГАЗ / РУЛЬ (centre-zero bipolar, −100…+100 %) and ТОРМОЗ (0…100 %);
  - power block: Сейчас / Средняя / Пик / Макс. оценка (`Вт` below 1000 W, `кВт` otherwise) + «Движителей: N».
- **Left card «ДВИЖИТЕЛИ»** (width `clamp(0.34·C.W, 230·S, 360·S)`): one row per unit (58·S row, 62·S stride):
  - icon (`Def.IconId`, 31·S), localized name (`ExoBlocks::DisplayName`), `#index`;
  - line 2: contact dot + «Контакт»/"Contact" or «В воздухе»/"Airborne" · load `LoadN / 9.81` кг · current `PowerW`;
  - line 3: «Средняя: X Вт · Макс. оценка: Y Вт» (`AvgPowerByBlock`, `EstMaxPowerByBlock`).
  - Selected row = orange border + soft orange fill + left accent bar. Click selects the unit. Default selection = first
    unit; selection is validated in `ComputeLayout` whenever blocks change (also reset when the panel opens).
  - Clipped list with mouse-wheel scroll + thin scroll indicator when rows exceed the view (≈9 rows at 900·S panel).
- **Right card — settings of the selected unit**:
  - header: icon badge, name + `#index`, footprint line («Колесо · диаметр N бл.» / «Гусеница · W×L бл.»), `Блок #index`
    pill, per-unit power line (now / avg / peak / est.);
  - clipped settings area; rows are generated per applicable field (`ExoVeh::IsFieldApplicable(Part, Field)`):
    - Wheel (9 rows): Stiffness, Nonlinearity, RideHeight, TirePressure, MaxSpeedKmh, DrivePowerKW, DriveMode, SteerMode, MaxSteerDeg.
    - Track (7 rows): Stiffness, Nonlinearity, RideHeight, Grip, MaxSpeedKmh, DrivePowerKW, DriveMode (tracks have no TirePressure / SteerMode / MaxSteerDeg).
  - continuous row (50·S): label left, formatted value right-aligned bold, `−`/`+` stepper buttons (24·S) at the ends, dark-glass track bar (14·S high) with orange fill + round handle. Pressing anywhere on the row band starts a drag.
  - discrete row (38·S): label right-aligned before the chips + 4 pill chips (active = orange filled, dark text).
  - footer: power note («Питание: колёса и гусеницы потребляют энергию от батарей/генераторов постройки; без энергии тяга пропадает.»), and in pilot mode the key hints row `W/S газ · A/D руль · Пробел тормоз`.
- **Empty state** (no complete wheel/track blocks): centered `vehicle` icon + «Установите колёса или гусеницы под корпусом постройки» + sub-hint about the «Движение» build category.
- Footer right hint on tab 4: «Движители: выберите строку слева · ползунок тянется ЛКМ · − / + шаг».

### Settings table (UI-side helpers; not calling `ExoVeh::FormatFieldValue/FieldLabel/FieldRange`)

| Field | RU / EN label | Range / step | Format |
|---|---|---|---|
| Stiffness | Жёсткость подвески / Suspension stiffness | 0.30..3.00 / 0.05 | `1.20` |
| Nonlinearity | Нелинейность пружины / Progressive rate | 0.00..1.00 / 0.05 | `0.45` |
| RideHeight | Высота подвески / Ride height | −0.50..+2.00 / 0.05 | `+0.50 бл.` / `+0.50 blk` |
| TirePressure (wheel) | Давление в шинах / Tire pressure | 0.50..1.50 / 0.05 | `1.00 бар` / `1.00 bar` |
| Grip (track) | Сцепление / Grip | 0.30..2.00 / 0.05 | `1.00` |
| MaxSpeedKmh | Макс. скорость / Max speed | 5..200 / 5 | `45 км/ч` / `45 km/h` |
| DrivePowerKW | Мощность привода / Drive power | 0..300 / 5 | `12 кВт` / `12 kW` |
| MaxSteerDeg (wheel) | Макс. угол поворота / Max steering angle | 0..45 / 1 | `30°` |
| DriveMode | Режим привода / Drive mode | chips: Авто/Auto, Вперёд/Forward, Реверс/Reverse, Откл/Off | — |
| SteerMode (wheel) | Режим руля / Steering mode | chips: Авто/Auto, Рулевое/Steer, Фиксир./Fixed, Инверт./Inverted | — |

All limits come from the inline `ExoVeh::Min*/Max*` constants and `ExoVeh::ClampFieldValue` / `IsFieldApplicable` from
`Construction/ExoVehicleTypes.h`. Helpers live in `ExoBasePanelPrivate` (`VehFieldRange`, `VehSnapValue`,
`VehFieldLabelDisp`, `VehFormatValueDisp`, `VehChipLabelDisp`, `VehIsDiscrete`).

### Controls & request flow
- **Slider drag**: LMB down on a slider row (any X within the row band, not on `−`/`+`) → `OnMouseButtonDown` captures the
  mouse (`CaptureMouse`) and calls `BeginMoveDrag` + `ApplyMoveDragAt`. `OnMouseMove` keeps updating while the button is
  held: value is computed only from the cursor **X** relative to the track (`Frac = (X − Track.X) / Track.W`, clamped 0..1),
  so leaving the bar vertically does not break the drag. Value is snapped to the field grid (`Min + round((v−Min)/Step)·Step`)
  and clamped. `OnMouseButtonUp` flushes the final value, logs `movement slider drag end` and releases capture.
- **Steppers**: `−` / `+` send `current ± step` (snapped) immediately; one click = one grid step.
- **Chips**: click sends the chip value immediately.
- **Read-back**: displayed values always come from the live snapshot (`Block.Vehicle.Get(Field)`), except the field being
  actively dragged: it shows the local snapped drag value (`MoveDragValue`) until mouse-up so remote clients (which receive
  `StructureSync` later) do not see the handle jump back while dragging.
- **Request**: `FExoConRequest Req; Req.Type = EExoConRequestType::SetVehicleSettings (20); Req.A = StructureId;
  Req.B = BlockIndex; Req.C = (int32)Field; Req.FloatA = Value; Con->SendRequest(PC, Req);` via the panel's existing
  `GetCon()` / `GetPC()` / `PanelStructureId()` (same path as `SetAccess`, `SetVehicleSettings` server authority).
- **Throttling / dedup** (`SendVehicleValue`): remembers last sent (block, field, value, time).
  - Same value (|Δ| < 0.004) as already sent for that block+field → not sent again (duplicate suppression for drags, steppers, chips).
  - Slider drags (`bThrottle = true`) are limited to ~10 Hz (0.1 s); the newest skipped value is stored as *pending* and
    flushed by `TickMoveDrag()` (called from `Tick`, so a cursor held still still delivers the last value) or on mouse-up.
  - Steppers and chips are sent instantly (`bThrottle = false`).
- **Logs**: `ExoUI: SetVehicleSettings request struct=%d block=%d field=%d value=%.3f.`, `ExoUI: movement tab selected unit block=%d (#%d).`, `ExoUI: movement slider drag start/end ...`.
- **Wheel / keyboard**: mouse wheel over the unit list scrolls it; keys `1..5` select tabs (`Esc` closes panel as before).
- **Tab switches / panel close / reopen / leaving tab 4** cancel an active drag (`CancelMoveDrag`) and reset the unit scroll.
- No existing tab behaviour, access checks, owner checks, QA logs or `ExoBasePanelTab` hooks were changed; the previously
  read-only-for-non-owners Access tab is untouched. Server validates access for `SetVehicleSettings`.
- Sidebar (all tabs): vehicle blocks are grouped under `Wheel`/`Track` families now labelled «Колёса»/"Wheels" /
  «Гусеницы»/"Tracks"; `PBStateOfBlock` reports Контакт/В воздухе + current power for vehicle blocks.

## 3. HUD driving strip (seated, gameplay)

In `SExoHud::PaintSeatedHint` (same gating as the seated hint: `HudPCIsSeated && !IsGameplayInputBlocked && !IsPilotPanelOpen`):
- When the seated structure (`PC->GetSeatedStructureId()` via `UExoConstructionSubsystem::FindStructure`) has
  `S.Vehicle.bHasVehicleParts`, a dark-glass strip (min 392·S × 70·S, centred) is drawn 10·S above the existing
  `F / Esc — покинуть кресло` pill (which stays intact above the hotbar):
  - top row: big `NN` + `км/ч`, separator, «МОЩНОСТЬ» caption + `N.NN кВт` (≥1000 W) or `N Вт`, and an
    «Активен»/"Active" / «Не активен»/"Inactive" status pill on the right;
  - bottom row: «W/S — газ · A/D — руль · Пробел — тормоз · F — встать» (EN: "W/S — throttle · A/D — steer · Space — brake · F — stand up").
- Hidden while the pilot panel is open (the Movement tab shows full telemetry) and whenever other modals block gameplay input.
- Uses the existing `Fade()` helper (not `WithA`) to avoid unity-build overload ambiguity with `SExoControlPanel.cpp`.

## 4. QA hooks

- `ExoBasePanel [StructureId] [BlockIndex]` — open the base panel (existing). Then `ExoBasePanelTab 4` (now accepts 0..4;
  logs `ExoUI QA: ExoBasePanelTab -> 4 (...)`, `ExoUI QA: base panel tab -> 4 (...)`), or `Exo.UI.QABaseTab 4` cvar.
- `ExoPilotPanel [StructureId] [BlockIndex]` — open the pilot panel; `ExoBasePanelTab 4` jumps to Movement in pilot mode
  (shows the W/S · A/D · Пробел hints row).
- Build menu QA: `Exo.UI.QAScript "bfilter 6"` (chip index 6 = Движение) / `bfilter 5` (Управление), `"bselect wheel_3x3"`,
  `"bselect track_2x9"`; `GQABuildFilterOverride` clamps 0..6.
- Logs to grep: `SetVehicleSettings request`, `movement tab selected unit`, `movement slider drag start/end`.
- Key shortcut: `5` on the panel = Movement tab.

## 5. Build / verification status

- Editor build: **Succeeded** (`Build.bat ExoWorldEditor Win64 Development ... -WaitMutex -FromMsBuild -NoHotReload`;
  Result: Succeeded after retrying once past a transient `LNK1104` where another process held `UnrealEditor-ExoWorld.dll`).
  The three unity chunks containing VEH-UI files (chunk 7: `ExoUIStyle.cpp`, `ExoUISubsystem.cpp`, `SExoBasePanel.cpp`;
  chunk 8: `SExoHud.cpp`; chunk 9: `SExoInventory.cpp`) compiled through UBT with no errors or warnings from VEH-UI files.
- Earlier during the session the build was temporarily blocked by other agents' in-flight work (fixed by them before the final
  build): `ExoVehicleTypes.h` missing forward declarations (`EExoBlockFamily` / `FExoStructure`) in some include orders, and
  `ExoConstructionSubsystem.cpp` calling `ExoVeh::ApplyDefaultSettings` with a stale signature.
- Headless `ExoSelfTest`
  (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`):
  **542 checks, 1 failure**. The single failure is the Stage 5 blocks / vehicle-part registry check
  (`EExoVehiclePart counts None 33 / Wheel 3 / Track 3 (3 bad)` — VEH-ASSETS registry + integrator self-test scope), not a
  UI check; all UI, grid, power, industry, itemnet and crafting suites passed (0 failures).

## 6. Limitations / unverified visual aspects (no windowed QA by instruction)

- No interactive visual QA was performed. Unverified visually: exact spacing/alignment of the 5-tab strip at 1280×720 and
  ultrawide, icon legibility at 19–30 px, slider handle feel, note line wrapping at narrow panels, driving strip overlap
  with other HUD elements (compass/pickup feed/chat) in unusual aspect ratios.
- Continuous sliders snap to the field step (0.05 / 5 / 1); no free-text value entry.
- Right-column settings do not scroll (9 wheel rows + header + note fit 900·S panel: ≈486·S of 524·S view); if the panel is
  forced much shorter than 900·S the rows are clipped by the card clip zone (no scrollbar).
- Selection is stored on the widget (not in `UExoUISubsystem`), so it resets when the panel is reopened; it survives tab switches
  while the panel stays open.
- Throttled drag sends at most 10 requests/s per drag; final value always flushed on mouse-up / Tick.
- The power note is drawn on one line (ellipsized if the card is extremely narrow); it is not soft-wrapped.
- `ExoUIStyle` vehicle icons are vector glyphs tinted by `Def.Tint` via the existing `DrawItemIcon` fallback (block icons are
  not in the procedural atlas); no dedicated atlas cells were added.
- The existing overview dynamics-card hint mentioning movers "in upcoming updates" was left untouched.

## Stage 5.6 integration follow-up (integrator)

* DrivePowerKW slider range is now **0..20 kW, step 0.25 kW** (display %.2f кВт / %.2f kW), following the power-network
  balance (battery_large = 500 W discharge). Defaults: wheels 0.6 / 2.0 / 5.0 kW, tracks 1.2 / 3.0 / 6.0 kW.
* Movement tab and HUD strip were not visually verified in a window (the windowed QA run was stopped early on the user's
  request); they compile, the QA hooks (Exo.UI.QABaseTab 4 + ExoPilotPanel <id>, Exo.UI.QAInvScript "bfilter 6" /
  "bselect wheel_3x3", key 5 on the open panel) are wired in Scripts/qa_stage56_vehicle.py for a later run.
* Sidebar labels for Wheel/Track families: «Колёса»/Wheels, «Гусеницы»/Tracks (contact + power quick metrics).
