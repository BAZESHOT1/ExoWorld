# Stage 6.0 — Pilot seat: hidden hands, camera look fix, cockpit HUD (Agent SEAT-HUD)

Status: code + pure self-tests done; Editor build verified as far as concurrent agents' in-flight files allow (see "Build / tests").
No windowed run was made by this agent (integrator does live screenshots; QA steps below).

## 1. Hands / tool hidden while seated in the pilot seat

**Root cause.** The first-person viewmodel is two owner-only, camera-attached components on `AExoPlayerCharacter`:
`FpArmSkeletal` (bare-hand FP arm; `UExoFpArmComponent`) and `ToolMesh` (held tool / item / block mesh). Both are
updated every frame by `UExoCharacterVisuals::UpdateHeldVisual` from `AExoPlayerCharacter::Tick → UpdateToolVisual`.
While `bSeatedState == true` `Tick` early-returns before `UpdateToolVisual`, so the viewmodel kept its last pose and
stayed frozen in front of the seat camera (visible arm + tool in the pilot seat).

**Fix (only `Character/ExoPlayerCharacter.h/.cpp`).**
- New `AExoPlayerCharacter::ApplySeatedViewmodelHidden(true)`: hides `ToolMesh` and `FpArmSkeletal` with
  `SetVisibility(false, true)` and only writes visibility when it is currently visible (no per-frame churn).
- Called from `SetSeatedState(true)` (the frame the player sits down), and re-asserted (cheap, visibility-checked) in
  the `bSeatedState` branch of `Tick` and at the top of `UpdateToolVisual` as a safety net (e.g. if any path re-shows
  the mesh through `RefreshHeldVisual`).
- Stand-up: `SetSeatedState(false)` returns the character to the normal Tick path; the same frame
  `UpdateToolVisual → UpdateHeldVisual` restores arm / held-item visibility from the current held state (empty hand,
  hotbar item, pinned block, build preview), so nothing else had to be duplicated.
- Third-person body (`RemoteBodySkeletal` / `RemoteBodyMesh`, shown to other players) and all movement / tool logic are
  untouched. The pilot panel, physics and interaction prompts are untouched.

## 2. Inverted seated camera look — root cause & fix

**On-foot path (reference).** `DefaultInput.ini`: `Turn = MouseX * +1`, `LookUp = MouseY * -1`, `bEnableLegacyInputScales=True`.
`BaseGame.ini` `[/Script/Engine.PlayerController]`: `InputYawScale=2.5`, `InputPitchScale=-2.5`.
`AExoPlayerCharacter::TurnInput/LookUpInput` call `AddControllerYawInput(Value * Sens)` /
`AddControllerPitchInput(Value * Sens)` and `APlayerController` multiplies by those scales
(`RotationInput.Yaw += Val * InputYawScale_DEPRECATED`, `RotationInput.Pitch += Val * InputPitchScale_DEPRECATED`).
So on foot: mouse right → `Turn > 0` → view yaw +`Value*Sens*2.5` (looks right);
mouse up → `MouseY > 0` → `LookUp = -MouseY < 0` → view pitch +`|Value|*Sens*2.5` (looks up).

**Bug.** The seated branch passed the raw axis value straight into `AddSeatedLookInput(Value*Sens)` (pitch & yaw),
bypassing both legacy scales:
- pitch: mouse up (`Value < 0`) added a NEGATIVE pitch offset → camera looked **down**: inverted vs on foot;
- speed: seated yaw/pitch were **2.5× slower** than on foot (no `2.5` yaw / `-2.5` pitch multiplier).

**Fix.**
- `Character/ExoSeatControl.h`: new pure helper
  `ExoSeat::ComposeMouseLookDelta(TurnAxisValue, LookUpAxisValue, Sensitivity, YawScale, PitchScale)` →
  `{Yaw = Turn*Sens*YawScale, Pitch = LookUp*Sens*PitchScale}` (non-finite values → 0).
- `AExoPlayerCharacter::TurnInput/LookUpInput` seated branches now read
  `bEnableLegacyInputScales ? PC->InputYawScale_DEPRECATED / InputPitchScale_DEPRECATED : 1.0` (the exact factors
  `APlayerController::AddYawInput/AddPitchInput` use) and pass the resulting delta (deg, +yaw = right, +pitch = up) to
  `AExoPlayerController::AddSeatedLookInput`. On-foot code path is unchanged.
- `AddSeatedLookInput`, `ComputeSeatedWorldYaw`, `UpdateSeatedCamera`, `BeginSeatedView/EndSeatedView` keep their
  contract: look is an offset relative to the seat frame (turns with the vehicle), pitch clamped ±85°, roll 0,
  sensitivity = Settings → Controls × same legacy scale as on foot.

**Tests (`ExoSeat::SelfTests`, now 15 checks, +2):** seated mouse look matches on-foot sign & speed (mouse up →
positive pitch = up; mouse right → positive yaw = right; exact values with scale 2.5 / -2.5), accumulated pitch clamps
to ±85°, roll stays 0, non-finite axis values ignored.

## 3. Pilot-seat cockpit HUD

**Files.** `UI/ExoSeatedHudModel.h/.cpp` (new, pure model + self-tests), `UI/SExoHud.cpp` (`PaintSeatedHint` rewritten
into the cockpit card, new cvar `Exo.Hud.Seated`), `Tests/ExoSelfTestCommandlet.cpp` (wires `ExoSeatedHud::SelfTests`).

**Cvar.** `Exo.Hud.Seated` (0/1, default 1): 1 = cockpit HUD while seated; 0 = off.

**Visibility.** Drawn only when seated (`IsSeated()`), gameplay input not blocked and the pilot panel is **closed**
(`!U->IsPilotPanelOpen()`) — the panel uses the screen; the cockpit card replaces the old F/Esc hint strip and the old
driving strip (no duplicate UI). Hotbar stays visible below the card; card is anchored above the hotbar, bottom-center,
so it never covers the crosshair / horizon. Refreshes every frame from the replicated `FExoStructure` snapshot (cheap
block scan, pure model, no caching state / no flicker).

### Layout (1920×1080 reference px × S; card 660·S wide, ~200–240·S tall, bottom-center above hotbar)

```
+----------------------------------------------------------------------+
| КРЕСЛО ПИЛОТА                                           (● Активен) |
|  42 км/ч  [Вперёд]                              ГАЗ ▬▬  РУЛЬ ▬|▬  ТОРМОЗ ▭ |
|----------------------------------------------------------------------|
| ЗАРЯД  68 %  1.20 / 2.00 кВт·ч                           [ Разряд ]  |
| [███████████████░░░░░░░░░░░]   (ticks at 20 % / 50 %)                |
| Выработка 1.20 кВт                                  Расход 900 Вт    |
| Баланс +300 Вт                              Предел отдачи 2.50 кВт   |
| Солнце 800 Вт · Ветер 300 Вт · Гидро 100 Вт                          |
|----------------------------------------------------------------------|
| ● Нет опоры: колёса/гусеницы в воздухе (0/4)                         |
| ● Не хватает мощности: приводам нужно 3.00 кВт, доступно 1.20 кВт (40 %) |
| Привод 1.20 кВт / 3.00 кВт (40 %)            Опоры 3/4  ·  Крен 12°  |
|----------------------------------------------------------------------|
| F/Esc — выйти · K — панель · W/S — газ · A/D — руль · Пробел — тормоз|
+----------------------------------------------------------------------+
```

- Colours: dark glass card `rgba(0.040,0.045,0.056,0.90)` + `ColBorderHi` + orange accent line; charge bar & %:
  **orange `ColAccentHi` > 50 %**, **amber (1.0,0.72,0.18) 20–50 %**, **red `ColRed` < 20 %**; net balance green > 0 /
  amber < 0; diagnostics: critical red bold, warning amber, info dim, healthy green; contact text red at 0, amber at
  partial, dim at full.
- EN secondary (`ExoLoc::GetLanguage()`): all labels / diagnostics / units switch to English.
- Plain base pilot seat (no wheels / tracks / incomplete drives): header title + energy section only, no drivetrain
  diagnostics.

### Fields read (server-replicated, `FExoStructure`)

| HUD item | Source |
|---|---|
| stored / capacity Wh | `S.StoredWh`, `S.CapacityWh` |
| generation total W | `S.TotalGenW` |
| generation breakdown | sum `Block.OutPowerW` of complete blocks by `Def.Family` = `Solar` / `WindTurbine` / `HydroTurbine` |
| consumption W | `S.TotalUseW` |
| battery charge / discharge W | `S.TotalChargeW`, `S.TotalDischargeW` |
| net balance | `Gen + Discharge − Use − Charge` (same formula as `S.BalanceW`) |
| battery discharge limit | sum `Def.MaxDischargeW` of complete, enabled batteries (`bStoresPower`, `PowerCapWh > 0`) |
| supply limit | `GenW + (battery has energy ? discharge limit : 0)` |
| speed / direction | `S.Vehicle.SpeedKmh` (+ forward / − reverse) |
| throttle / steer / brake | `S.Vehicle.Throttle / Steer / Brake` |
| drive request / supplied W | per complete wheel / track: `Block.RequestedPowerW`, `Block.InPowerW` |
| units / contacts | complete wheel/track count; `Block.VehicleState.bContact` |
| incomplete drives | wheel/track blocks with `Progress < 100` |
| fixed-steer wheels | complete wheels with `Vehicle.SteerMode == 2` or `MaxSteerDeg <= 0.5°` |
| steering hinge actuator | complete `Hinge` with `Block.Joint.SteerActuator != 0` |
| auto-hold setting | any complete drive unit with `Vehicle.AutoHold != 0 && DriveMode != 3` |
| tilt | `acos(S.Rotation.RotateVector(Up).Z)` |
| mass / est. max drive power | `S.TotalMassKg` (fallback `BlockMassKg`), `S.Vehicle.EstMaxPowerW` |
| vehicle section on/off | `S.Vehicle.bHasVehicleParts` (or units / incomplete / request > 0) |

### Diagnostics (prioritized; lower `Priority` shown first; HUD shows top ≤ 3 warnings, or green healthy line + 1 info)

| Prio | Id | Trigger (constants in `ExoSeatedHud`) | Severity | Text (RU / EN) |
|---|---|---|---|---|
| 0 | NoPower | `GenW < 0.5 && usable battery discharge < 0.5` (and drive section active) | Critical | «Нет энергии…» (no battery / 0 % battery / no discharge variants) / "No power…" |
| 1 | NoContacts | `UnitCount > 0 && ContactCount == 0` | Critical if throttle applied, else Warn | «Нет опоры: колёса/гусеницы в воздухе (0/N)» |
| 2 | Inverted | `UpZ < 0.50` | Critical | «Крафт перевёрнут — переверните его» |
| 3 | PowerDeficit | `DriveRequestW > 5 W && DriveSuppliedW < 0.95 × DriveRequestW` | Critical if ratio < 50 %, else Warn | «Не хватает мощности: приводам нужно X, доступно Y (Z %)» |
| 4 | SteerDisabled | `WheelCount > 0 && FixedSteerWheelCount == WheelCount && !bSteerActuatorPresent` | Warn | «Руль отключён у всех колёс — назначьте рулевой шарнир во вкладке «Движение»» |
| 5 | NoUnits | drive section active, `UnitCount == 0` | Critical (Warn if unfinished units exist) | «Нет движителей — установите колёса или гусеницы» |
| 6 | IncompleteDrives | `IncompleteDriveCount > 0` | Warn (Critical if no complete unit) | «Движители не достроены: N» |
| 7 | SteepTilt | `0.50 ≤ UpZ < 0.85` (~32°) | Warn | «Сильный крен: N° — крафт может опрокинуться» |
| 8 | LowPowerPerMass | `UnitCount > 0 && MassKg > 1 && (EstMaxPowerW else SupplyLimitW)/MassKg < 4.0 W/kg` | Warn | «Тяжёлый крафт: X Вт/кг (X кВт/т) — мало мощности на массу» |
| 9 | ParkingBrake | `Brake > 0.50` | Info | «Стояночный тормоз включён (Пробел)» |
| 10 | AutoHold | `AutoHold setting && Brake ≤ 0.5 && |Throttle| < 0.05 && |Speed| < 1 km/h` | Info | «Автоудержание: крафт удерживается на месте (нажмите W/S для движения)» |

If the drive section is active and there are no Warn/Critical diagnostics: green «Ходовая в норме — готов к движению»
("Drivetrain OK — ready to drive"). Base seat without drivetrain: «Ходовая не установлена» (not a warning).

### Model self-tests (`ExoSeatedHud::SelfTests`, 20 checks)

charge %/clamp · colour buckets (51/50/20/19/0 %) · capacity 0 · generation breakdown sum + text · balance sign +
discharge/charge states · supply limit (with/without stored energy) + EN labels · healthy empty diagnostics RU/EN ·
no-power first (priority 0, critical) · power deficit threshold (40 % vs 96.7 %) and texts · no contacts (critical under
throttle, warning coasting) · inverted / steep tilt / upright · fixed steering without and with hinge actuator + partial
fixed wheels · no drive units · unfinished drive units · low power per mass (2.0 vs 8.0 W/kg) · parking brake /
auto-hold infos · full priority ordering of 7 simultaneous diagnostics · speed/direction/tilt/input clamps · formatting
helpers (W/kW/MW, Wh/kWh, signed power, W/kg + kW/t, RU/EN) · NaN / inf sanitization + plain-seat (no drivetrain) state.

## Build / tests

- **Editor build: Succeeded** (`ExoWorldEditor Win64 Development`, 2026-12-30; earlier attempts failed only on other
  agents' in-flight files — `ExoVehiclePanel.cpp`, `ExoGridMath.cpp`, `ExoWaterRenderer.cpp`, `ExoWorldGenerator.cpp`,
  `ExoWaterAtmosphere.cpp` — none edited by this agent).
- **Headless `ExoSelfTest`: `=== Self-test finished: 971 checks, 12 failures ===`** (baseline was 906 / 0; other agents'
  suites landed meanwhile). **This agent's checks: 35/35 PASS, 0 FAIL** — `ExoSeat` 15/15 (was 13, +2 seated look sign /
  clamp) and `ExoSeatedHud` 20/20. The 12 failures are all in other agents' mid-flight suites: blockmerge (1), grid
  yaw-aware side mount (1), lake mist placement (2), 5.9.4 track RideHeight / circle-on-heightfield / terrain contact
  (4), Stage 6.0 joints (4) — none in Character or UI.

## QA steps (live, by integrator)

1. Editor build; run headless `ExoSelfTest` → 0 failures; count should be baseline+35 (906 → 941, plus other agents' adds).
2. Sit in a pilot seat (`F`) — with empty hand, with a tool/axe in hand, with a hotbar block/item selected, and while a
   build preview was active: no arm, no tool, no held block in view; third-person view of the seated player unchanged.
3. Stand up (`F`/`Esc`) → the viewmodel reappears for the current held state; move / build / mine still work.
4. Seated look: mouse right → view turns right; mouse up → view looks up; pitch clamps ±85°; feel/speed identical to
   on-foot with the same mouse sensitivity; turning the vehicle carries the camera without snapping; no roll.
5. HUD screenshots at 1600×900, 1920×1080, 1280×720 (RU and EN): readable, no overlap with crosshair/horizon/hotbar;
   hidden when pilot panel (K) open or pause/chat/inventory open; returns when closed; `Exo.Hud.Seated 0` hides it.
6. Diagnostic pass on a test rover: (a) battery empty / no gen → red "Нет энергии"; (b) battery present but drive power
   starved (raise wheel DrivePowerKW / limit battery) → "Не хватает мощности"; (c) lift craft (or remove wheels' ground
   clearance) → "Нет опоры"; (d) flip upside down → "Крафт перевёрнут"; (e) set all wheels SteerMode = Fixed → steering
   warning; add hinge with SteerActuator → warning disappears; (f) remove all wheels → "Нет движителей"; (g) unfinished
   wheel → "Движители не достроены"; (h) heavy craft with small drive power → "Тяжёлый крафт"; (i) park with Space →
   "Стояночный тормоз"; idle with auto-hold → "Автоудержание"; healthy moving rover → green "Ходовая в норме".
7. Base pilot seat (no wheels): energy section + charge bar shown, no drivetrain diagnostics.

## Unverified runtime aspects

- Live visual look / readability at 1600×900, 1920×1080, 1280×720, in bright and dark scenes (card is dark glass at 90 %
  alpha with shadow; not screenshotted by this agent).
- Actual hands/viewmodel hidden in every seated entry path (normal sit, deferred seat data, respawn, death while
  seated) and restored after stand-up — code-covered, not yet observed in a windowed run.
- Camera feel in the seat with the legacy-scale fix at various sensitivities (expected to match on-foot exactly).
- Live power field values / generation breakdown on a real structure (fields read as documented from
  `ExoPowerNetwork.cpp` / `ExoVehiclePhysicsExt.cpp`, no windowed check).
- Message ellipsizing for long RU diagnostics at 1280×720 (Ellipsize clamps to the card width; check full text fits or
  ends with "…" gracefully).
