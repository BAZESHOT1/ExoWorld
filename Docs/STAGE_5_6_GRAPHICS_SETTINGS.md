# Stage 5.6 — Expanded graphics settings + default borderless-fullscreen launch

Agent SETTINGS-GFX. Two user requests:

1. **«Улучши настройки графики — добавь больше видов настроек — отключение теней и анимаций, дальность прорисовки, ограничение фпс и так далее. Нужно, чтобы пользователь мог поставить любые важные настройки даже на полный минимум или отключить их (Если у него слабый ПК).»**
2. **«При запуске игры она запускается в оконном режиме — исправь это. Игра должна запускаться по умолчанию в полноэкранном режиме без рамок или в соответствии с сохранёнными настройками пользователя.»**

---

## 1. Files changed

| File | What |
|---|---|
| `Source/ExoWorld/UI/ExoUISubsystem.h` | `namespace ExoGraphics` (pure helpers + `FValues` + preset defaults); `ApplyDisplaySettings` shadow param is now a 0..3 level; new `ApplyGraphicsSettings()`, `GetStoredGraphicsValues()`, `LogGraphicsSettingsReport()`, `GetDesktopResolution()`; `bGraphicsSettingsPending` one-shot flag. |
| `Source/ExoWorld/UI/ExoUISubsystem.cpp` | `ExoGraphics` implementation; `LoadUserSettings` (migration, new keys, first-run borderless-fullscreen at desktop resolution, applies display + graphics at startup; honours explicit `-windowed` dev override); `SaveUserSettings` (normalises + persists every key, legacy `AA` key); `ApplyQualityPreset` (re-aligns all keys from `ExoGraphics::DefaultsForPreset`); `ApplyDisplaySettings` (GUS resolution/window mode/VSync + `ApplyResolutionSettings(false)` + `ApplyNonResolutionSettings()` + `SaveSettings()` + `ApplyGraphicsSettings()`); `ApplyGraphicsSettings` (all renderer/sky/water/far-terrain/veg/wind/FPS/VSync cvars + camera FOV); `LogGraphicsSettingsReport`; **`ExoGraphicsReport`** console command; `StartGameplay` uses `ApplyGraphicsSettings()`; `Tick` one-shot re-apply after world begin play. |
| `Source/ExoWorld/UI/SExoMainMenu.cpp` | Graphics page rewritten: 4 preset chips + **«Минимум (слабый ПК)»** chip, clipped wheel-scrollable list (PushClip + slim orange scrollbar + hit clipping, same pattern as the Saves list), 23 rows in 4 sections, all bilingual with hint line. `EHit::PresetMin`; new `ESlider` ids 4/5/6; `EToggle` ids; `DrawToggle` takes a toggle id; `FSettingsDraft` extended; `ApplyPresetToDraft`; `SyncDraftFromUI`/`ResetDraft`/`ApplyDraft`/`ApplySliderValue`/`CycleControl`/`HandleClick` updated; QA `Exo.UI.QASettingsAction` accepts `minimum`; QA docs updated. No changes to Multiplayer/Pause/Network pages. |
| `Source/ExoWorld/Vegetation/ExoWindSubsystem.cpp` | New cvar **`Exo.Wind.Enable`** (default 1): when 0 the wind state strength/gust are zeroed, grass/bush `WindPower` = 0, SpeedTree wind source strength/speed/gust = 0. |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | 5 pure `ExoGraphics` self-tests (presets, minimum preset, clamping, FPS options, cvar mappings). |
| `Launcher/ExoWorldLauncher.cs` | `LaunchGame()` starts `ExoWorld.exe` with **no arguments** (`new ProcessStartInfo(exe)`); `Install()` writes `Play_ExoWorld.bat` without `-windowed/-ResX/-ResY/-WinX/-WinY`. |
| `Launcher/ExoWorldLauncher.exe` | Rebuilt launcher (`Launcher\build_launcher.ps1`): first attempt wrote `ExoWorldLauncher.new.exe` (default output locked by the running launcher); the retry at the end of the session built the default `Launcher\ExoWorldLauncher.exe` OK (48,640 bytes, same source). The `.new.exe` copy was removed. |
| `Packaging/Development/Windows/Play_ExoWorld.bat` | Same: plain `start "" "ExoWorld.exe"` (the packaged `ExoWorld\Play_ExoWorld.bat` inside the install dir is regenerated on next install / must be updated on repackaging). |
| `Config/DefaultGameUserSettings.ini` | New lowest config layer for `[/Script/Engine.GameUserSettings]`: `bUseVSync=False`, `bUseDynamicResolution=False`, `FullscreenMode=1`, `LastConfirmedFullscreenMode=1`, `PreferredFullscreenMode=1` (1 = WindowedFullscreen). |

No changes to `Rendering/ExoQualitySubsystem.*` (preset tables, `ExoQuality`, `Quality=` URL, `ExoQuality.Report` untouched; the 4 presets and save key `QualityPreset` 0..3 are unchanged).

---

## 2. Settings table (all persisted in `GameUserSettings.ini` → `[ExoWorld.Settings]`)

| Key (ini) | UI label (RU / EN) | Values / range | Default (first run) | Applied cvar / API |
|---|---|---|---|---|
| `ResX`, `ResY` | Разрешение / Resolution | 640..7680 × 360..4320 (cycler list + desktop) | desktop resolution | `GUS->SetScreenResolution` + `ApplyResolutionSettings(false)` |
| `WindowMode` | Режим экрана / Window mode | 0 windowed, **1 borderless fullscreen**, 2 exclusive fullscreen | **1** | `GUS->SetFullscreenMode(Windowed / WindowedFullscreen / Fullscreen)` |
| `VSync` | Вертикальная синхронизация (VSync) | 0 / 1 | 0 | `GUS->SetVSyncEnabled`, `ApplyNonResolutionSettings()`, `r.VSync` |
| `MaxFPS` | Ограничение FPS / FPS limit | 0 = Off, 30, 60, 75, 90, 120, 144, 165, 240 (other values snap to nearest cap ≥ 30) | 0 | `GEngine->SetMaxFPS(n)`, `t.MaxFPS` |
| `FOV` | Угол обзора (FOV) | 60..120 (UI slider 80..110) | 92 | camera `SetFieldOfView` |
| `ScreenPercentage` | Масштаб разрешения / Resolution scale | 50..100 % | 100 | `r.ScreenPercentage`, `r.ScreenPercentage.Default` |
| `ShadowQuality` | Тени / Shadows | 0 Off, 1 Low, 2 Medium, 3 High | Medium preset → 2 | `r.ShadowQuality` 0..3, `r.Shadow.Virtual.Enable` 0/1, `r.DistanceFieldShadowing` (0 only when Off), `r.ContactShadows` (1 for Medium/High), VSM `ResolutionLodBiasDirectional`/`...Moving` = 2.0 / 2.0 / 0.5 / 0 |
| `AntiAliasing` | Сглаживание / Anti-aliasing | 0 Off, 1 FXAA, 2 TAA, 3 TSR | Medium → 2 | `r.AntiAliasingMethod` 0 / 1 / 2 / 4 |
| `AA` (legacy) | — | 0/1 (1 = TAA, 0 = other) | derived | written for backward compatibility; migration source |
| `LumenGI` | Глобальное освещение (Lumen) | 0 / 1 | Medium → 1 | `r.DynamicGlobalIlluminationMethod` 0/1, `r.Lumen.DiffuseIndirect.Allow` 0/1 |
| `Reflections` | Отражения (Lumen) | 0 / 1 | Medium → 0 | `r.Lumen.Reflections.Allow` 0/1, `r.ReflectionMethod` 2 (SSR) / 1 (Lumen), `r.SSR.Quality` 2 / 3 |
| `Bloom` | Свечение (Bloom) | 0 / 1 | 1 | `r.BloomQuality` 0 (off) or preset value (Low 2, Medium 3, High 4, Ultra 5) |
| `MotionBlur` | Размытие в движении / Motion blur | 0 / 1 | 0 | `r.MotionBlurQuality` 0 / 2 |
| `LensFlare` | Блики объектива / Lens flare | 0 / 1 | 0 | `r.LensFlareQuality` 0 / 2 |
| `Clouds` | Облака / Clouds | 0 Off, 1 Lite, 2 Full | Medium/High/Ultra → 2, Low → 0 | `Exo.Sky.Clouds` 0 / 1 / 2 (`-1 auto` default of the cvar is overridden) |
| `MountainFog` | Туман в горах / Mountain fog | 0 / 1 | 1 | `Exo.Sky.MountainFog` |
| `SkyBodies` | Звёзды и луна / Stars & moon | 0 / 1 | 1 | `Exo.Sky.Stars`, `Exo.Sky.Moon` |
| `WaterQuality` | Качество воды / Water quality | 0 Low, 1 Medium, 2 High, 3 Ultra | Medium → 1 | `Exo.Water.Quality` (polled by the water renderer every frame) |
| `WaterMist` | Дымка над водой / Water mist | 0 / 1 | Medium → 1, Low → 0 | `Exo.Water.Mist` |
| `FarTerrain` | Дальний план / Far terrain | 0 / 1 | 1 | `Exo.FarTerrain` |
| `FarTerrainDistance` | Дистанция дальнего плана / Far terrain distance | 400..4000 m (100 m steps) | 2800 m | `Exo.FarTerrain.Distance` = meters × 100 (cm) |
| `GrassDensity` | Трава и кусты / Grass & shrubs | 0..100 % (0 = fully off) | 1.0 | `UVegetationSubsystem::SetDensityScales(1.0, G, G)` (trees stay at 1.0 — gameplay resource; rebuilds chunk visuals) |
| `Animations` | Анимации (ветер, появление) / Animations (wind, spawn-in) | 0 / 1 | 1 | `Exo.Veg.SpawnAnim`, `Exo.Tree.SpawnAnim`, `Exo.Rock.SpawnAnim`, **`Exo.Wind.Enable`** (new: freezes grass/tree sway, foliage WindPower, wind source, player push) |
| `ViewDistance` | Дальность прорисовки / View distance | 0.20..1.50 (20 %..150 %) | Medium → 0.6 | `r.ViewDistanceScale` |
| `QualityPreset` | (preset chips) | 0 Low, 1 Medium, 2 High, 3 Ultra | 1 (Medium) | `UExoQualitySubsystem::ApplyPreset` |
| `MinPreset` | «Минимум (слабый ПК)» active | 0 / 1 | 0 | UI state only (QualityPreset stays 0 = Low) |
| `SettingsVersion` | — | 2 | 2 | migration marker |
| `Volume`, `MouseSensitivity` | unchanged (Sound / Controls pages) | 0..100 / 0.2..3.0 | 80 / 1.0 | existing |

### Preset mapping (`ExoGraphics::DefaultsForPreset`)

| Preset | ViewDist | Shadow | AA | Lumen GI | Refl | Bloom | Clouds | WaterQ | Mist | Anim | ScreenPct | MaxFPS | FarTerrain |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Low (0) | 0.50 | Low (1) | TAA | 0 | 0 | 1 | Off (0) | 0 | 0 | 1 | 100 | 0 | 1 |
| Medium (1) | 0.60 | Medium (2) | TAA | 1 | 0 | 1 | Full (2) | 1 | 1 | 1 | 100 | 0 | 1 |
| High (2) | 1.00 | High (3) | TSR | 1 | 1 | 1 | Full (2) | 2 | 1 | 1 | 100 | 0 | 1 |
| Ultra (3) | 1.00 | High (3) | TSR | 1 | 1 | 1 | Full (2) | 3 | 1 | 1 | 100 | 0 | 1 |
| **Minimum (weak PC)** | **0.20** | **Off (0)** | **Off (0)** | **0** | **0** | **0** | **Off (0)** | **0** | **0** | **0** | **50** | **60** | **0 (400 m)** |

Minimum also forces `MountainFog=0`, `SkyBodies=0`, `GrassDensity=0`, `MotionBlur=0`, `LensFlare=0`, `VSync=0`; it keeps the chosen resolution and window mode and the current FOV. Its `QualityPreset` = Low and `MinPreset` = 1, so `ExoQuality` / `QualityPreset` stay consistent; `ExoQuality.Report` reports `Low`, `ExoGraphicsReport` reports `minPreset=1` and every stored value + effective cvar.

### Migration from pre-5.6 settings (`SettingsVersion` missing → 1)
* old `ShadowQuality` 0..2 (0 = cheap VSM, 1 = 0.5, 2 = high) → +1 (1 Low, 2 Medium, 3 High), so existing configs do not accidentally turn shadows **Off** (0 is now a real "Off").
* old binary `AA` (0 = TSR, 1 = TAA) → `AntiAliasing` 3 (TSR) / 2 (TAA).
* all other new keys are seeded from the active preset defaults; existing keys (ResX/ResY/WindowMode/FOV/Volume/MouseSensitivity/ViewDistance/QualityPreset) are kept.

### Apply / Reset semantics
* **«Применить»** (`ApplyDraft`): `ApplyQualityPreset` → writes every key → `ApplyDisplaySettings` (GUS resolution/window mode/VSync + `ApplyResolutionSettings(false)` + `ApplyNonResolutionSettings()` + `SaveSettings()` + `ApplyGraphicsSettings()`) → volume/sensitivity → `SaveUserSettings()` (normalises + `GConfig->Flush`).
* **«Сбросить»** (`ResetDraft`): draft = Medium preset defaults + borderless fullscreen at the desktop resolution + Russian language; takes effect on Apply (existing behaviour).
* Closing/reopening the Settings page reloads the draft from `[ExoWorld.Settings]` (`SyncDraftFromUI`).

### Startup / application timeline
1. Engine loads `Config/DefaultGameUserSettings.ini` (lowest layer) then the user `GameUserSettings.ini` → borderless fullscreen by default, user values win.
2. `UExoUISubsystem::Initialize()` → `LoadUserSettings()`: migration, defaults (WindowMode=1, ResX/ResY=desktop), applies display + graphics (`ApplyDisplaySettings` → `ApplyGraphicsSettings`). An explicit `-windowed` / `-WinWindowed` on the command line (e.g. `Scripts/run_game.ps1` dev runs) is honoured: the window mode is not forced, only the graphics cvars are applied.
3. `UExoQualitySubsystem::OnWorldBeginPlay()` applies the preset cvar table.
4. First `UExoUISubsystem::Tick()` after `World->HasBegunPlay()` (and again in `StartGameplay()`): one-shot `ApplyGraphicsSettings()` re-applies the persisted individual keys on top of the preset cvars (including vegetation density once subsystems exist).
5. Note: a runtime `Exo.Quality` / `ExoQuality <preset>` console change re-applies the preset cvar table and overwrites the individual overrides until Settings → Apply (or `ExoGraphicsReport` can be used to inspect the difference).

---

## 3. UI layout / scrolling (Graphics page)

* Header (pinned): 4 preset chips (Low / Medium / High / Ultra) + **«Минимум (слабый ПК)» / "Minimum (weak PC)"**; a two-line faint hint explains the Minimum preset.
* List viewport: from under the divider to `FY - 6·S` (above the pinned Reset/Apply footer). Rendered inside `C.Out.PushClip(...)`; hits created inside the list are clipped to the viewport (outside → `EHit::None`), so hovering/clicking/dragging works correctly at any scroll offset.
* Scroll: mouse wheel in `OnMouseWheel` (`Settings → any state`, step 72·S px, clamped to `SettingsScrollMax` which `PaintSettings` computes each frame). Slim 5·S orange scrollbar on the right edge when content overflows. Scroll resets when opening Settings or switching category.
* Rows (`RowH = 50·S`, section headers `34·S`, controls `340·S` wide on the right, sliders `250·S` track): 4 sections, 23 controls (see table). Text/slider/drag hit-testing reuse the existing widget helpers (`DrawCycler`, `DrawSliderRow`, `DrawToggle`, `DrawChipButton`).
* Sound / Controls / Network / Interface pages are untouched (Sound/Controls sliders keep ids 1–3; `Exo.UI.QASliderDrag`, `Exo.UI.QASettingsAction`, `Exo.UI.QASettingsCat` keep working; new slider ids 4 = Screen percentage, 5 = Far terrain distance, 6 = Grass density; new action `minimum`).
* Approximate visible rows at 1920×1080: ~10; at 1280×720: ~10 (S = 0.667) — the list scrolls ~800 units.

---

## 4. Launcher / bat changes

* `Launcher/ExoWorldLauncher.cs` → `LaunchGame()`: `ProcessStartInfo(exe)` with `WorkingDirectory = installDir`, no `-windowed -ResX=1600 -ResY=900 -WinX=40 -WinY=40`. Log line mentions "no windowed override".
* `Install()` writes `Play_ExoWorld.bat` with `start "" "ExoWorld.exe"` (no args).
* `Packaging/Development/Windows/Play_ExoWorld.bat` updated on disk the same way.
* Rebuild: `powershell -NoProfile -ExecutionPolicy Bypass -File Launcher\build_launcher.ps1` → **LAUNCHER_BUILD_OK `Launcher\ExoWorldLauncher.exe` (48,640 bytes, 10:23:54 PM)**. The first attempt wrote `Launcher\ExoWorldLauncher.new.exe` because the default output was momentarily locked by the running launcher; that file was removed after the successful default build. Repackage / rerun the installer so the installed `Play_ExoWorld.bat` is refreshed.
* `Scripts/run_game.ps1` intentionally keeps `-windowed` (dev only; honoured by `LoadUserSettings`).

---

## 5. Verification

* Editor build (`Build.bat ExoWorldEditor Win64 Development ... -WaitMutex -FromMsBuild -NoHotReload`): **Succeeded** (after retrying past two unrelated in-flight edits from other agents in `Construction/ExoGridMath.cpp` and `Character/ExoCharacterMovement.cpp`).
* Headless `ExoSelfTest` (final run): **`=== Self-test finished: 614 checks, 0 failures ===`** (586 baseline checks at the start of the session + 5 new `ExoGraphics` checks + other agents' checks added in parallel; all 5 `Stage 5.6 graphics/FPS` checks PASS). Earlier transient failures seen during the session came from another agent's in-flight edits (`ExoGridMath` vehicle test) and a concurrent second `ExoSelfTest` sharing `Saved/SelfTestWorlds`; a clean rerun passed.
* `ExoGraphicsReport` console command logs every stored key and effective cvar (QA hook).

## 6. NOT verified at runtime (explicit limitations)

* **No windowed/runtime launch QA was performed** (the user was playing the packaged `ExoWorld.exe`; processes were never closed). Therefore the following are unverified at runtime and rely on engine API contracts / code review:
  * actual first-run borderless-fullscreen at desktop resolution and its switch to the saved mode on later launches;
  * visual effect of `r.ShadowQuality 0` + `r.Shadow.Virtual.Enable 0` + `r.DistanceFieldShadowing 0` + `r.ContactShadows 0` (no runtime screenshot comparison; sun/moon light `CastShadows` flags were not changed);
  * `Exo.Wind.Enable 0` freezing all wind-driven materials (cvar logic verified by code; not visually checked);
  * `r.ScreenPercentage` below 100 with TSR/TAA/Off, `r.DynamicGlobalIlluminationMethod 0`, `r.ReflectionMethod 2`, `Exo.Sky.Clouds 1/2`, `Exo.Water.Quality`, `Exo.FarTerrain.Distance` runtime visuals;
  * scrolling/hit-testing of the new Graphics list on screen (geometry math follows the existing Saves list `PushClip` pattern; not clicked in a live UI);
  * `Config/DefaultGameUserSettings.ini` being picked up by the 5.9 config hierarchy (game-side defaults in `LoadUserSettings()` enforce the same result independently);
  * whether `r.VSync` set by `ApplyNonResolutionSettings`/`r.VSync` cvar is effective on the user's driver; `t.MaxFPS` via `GEngine->SetMaxFPS`.
* `ExoSelfTest` commandlet runs with `-windowed`? No — it runs headless without a game viewport, so `ApplyDisplaySettings` was not exercised in it.
* The packaged install (`Packaging/Development/Windows/...`) was not repackaged; only the on-disk `Play_ExoWorld.bat` and the launcher source/new exe were updated.
* Runtime `ExoQuality <preset>` / `Exo.Quality` changes overwrite the individual graphics overrides (preset table wins) until the next Apply.
* Grass/shrub density changes rebuild chunk visuals (`RefreshAllChunkVisuals`), which can hitch briefly on a large loaded world.
