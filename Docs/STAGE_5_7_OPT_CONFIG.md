# Stage 5.7 OPT-CONFIG — quality preset tables, stored-settings fix, config sync

Agent OPT-CONFIG. Scope: `Rendering/ExoQualitySubsystem.h/.cpp`, `UI/ExoUISubsystem.h/.cpp` (ExoGraphics helpers,
`DefaultsForPreset`, `LoadUserSettings`, `SaveUserSettings`, `ApplyQualityPreset`, `OnQualityPresetChanged`,
`ApplyGraphicsSettings`, `LogGraphicsSettingsReport`), `Config/DefaultEngine.ini` `[SystemSettings]`,
`Tests/ExoSelfTestCommandlet.cpp` (graphics self-tests). No other agent's files touched; `SExoMainMenu.cpp`,
`DefaultGameUserSettings.ini` unchanged (no new user-facing keys — the 23 graphics controls and «Минимум (слабый ПК)» are untouched).

## 1. Root causes fixed

1. **Stale per-key overrides beat the preset.** `UExoUISubsystem::LoadUserSettings` wrote first-run defaults from
   `DefaultsForPreset(active)` only when a key was *missing*; existing keys from an older session won. On the QA
   machine `[ExoWorld.Settings]` had `QualityPreset=1` (Medium) with High-ish keys (`ViewDistance=1`,
   `ShadowQuality=3`, `AntiAliasing=3`), so `ApplyGraphicsSettings` overrode the Medium table and the game ran
   1.0 / TSR / bias 0 without cloud/fog budgets actually matching Medium.
2. **`DefaultsForPreset` disagreed with the Medium table** in two places: `ShadowBiasForLevel(ShadowMedium)` was
   `0.5` while `GCVarsMedium` says `2.0` (half-resolution VSM); Low kept `MountainFog=1`. Ultra's `-0.5` VSM bias
   was clobbered to `0` by `ApplyGraphicsSettings` on the first tick.
3. **Preset tables did not carry the new Stage 5.7 budgets** (Lumen IFG budget/grid, translucency lighting volume,
   SSS sample set, per-preset sky-light freeze, capture cadence, veg/rock WPO + shadow cvars) and the common table
   force-set `FreezeAfterCycles=4` for every preset (applied *after* the preset table, so it would have overridden
   per-preset values).

## 2. Preset table diff (old → new)

All four tables restate their full state (switching `Exo.Quality` live is deterministic). `GCommonCVars` unchanged
except `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` moved out to the per-preset tables.

| CVar | Low | Medium | High | Ultra | Notes |
|---|---|---|---|---|---|
| `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` | **2** (was 4 common) | **2** (was 4) | **3** (was 4) | 4 | Engine cvar default 0; fewer time-sliced capture frames per re-arm (see STAGE_5_7_OPT_RENDER.md §3). |
| `r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget` | **50** (new) | **70** (was 100) | 400 | 400 | Engine default 100 (`LumenIrradianceFieldGather.cpp:47`). High/Ultra use SPG (FinalGatherMethod 1); 400 kept as IFG fallback. |
| `r.Lumen.IrradianceFieldGather.GridResolution` | **32** (new) | **48** (new) | 64 | 64 | Engine default 64 (`:54`). Fewer radiance-cache probes per clipmap; restated at High/Ultra so switching back restores 64. |
| `r.TranslucencyLightingVolume.Dim` | **32** (new) | **48** (new) | 64 | 64 | Engine default 64 (`TranslucentLighting.cpp:111`, replaced the 5.7-deprecated `r.TranslucencyLightingVolumeDim`). 48³ = 58 % of the voxels injected/blurred per frame; only water, mist and translucent puffs sample it. |
| `r.SSS.Quality` | 0 | 0 | 0 | **1** | Engine default 0 (`PostProcess/PostProcessSubsurface.cpp`). |
| `r.SSS.SampleSet` | **0** (new) | **1** (new) | 2 | 2 | Engine default 2 = 13×2+1 = 27 taps; 1 = 19 taps, 0 = 13 taps (only matters when a Subsurface Profile material is on screen — the player character's skin). `r.SubsurfaceScattering` stays 1. |
| `r.DynamicGlobalIlluminationMethod` | **0** (new) | **1** (new) | **1** | **1** | Restated so the tables and `DefaultsForPreset` (`LumenGI` key) agree. |
| `Exo.Sky.Clouds` | **0** (new) | **2** (new) | **2** | **2** | Matches `DefaultsForPreset` (`CloudsOff` / `CloudsFull`); the cloud *profile* (shadow map/AO/tracing/view cap) stays auto from `ExoSkyVisuals`. |
| `Exo.Sky.MountainFog` | **0** (new) | **1** (new) | **1** | **1** | Low = "no fog" preset (puffs were already 0 via the auto budget). |
| `Exo.Sky.CaptureAngleDegrees` | **2.6** (new) | **2.2** (new) | **2.2** (new) | **2.0** (new) | Matches code defaults (2.2) / recommended table (STAGE_5_7_OPT_RENDER §3). |
| `Exo.Sky.CaptureIntervalSeconds` | **3.6** (new) | **3.0** (new) | **3.0** (new) | **2.6** (new) | Code default 3.0. |
| `Exo.Veg.ShrubShadows` | **0** | **0** | **0** | **1** | = auto table in `ExoVegPerf` / `ExoVegetationWorldActor`. |
| `Exo.Veg.WPO.CullCm` | **1700** | **2600** | **3400** | **4200** | = auto table. |
| `Exo.Veg.WPO.Velocity` | **0** | **0** | **0** | **0** | = cvar default (grass/shrubs leave RenderVelocities). |
| `Exo.Tree.WPO.CullCm` | **6000** | **8500** | **11000** | **13000** | = auto table. |
| `Exo.Tree.WPO.Velocity` | **0** | **0** | **0** | **0** | = cvar default. |
| `Exo.Rock.Shadows` | **0** | **0** | **0** | **0** | = cvar default. |

Left **auto (-1)** on purpose: `Exo.Sky.CloudShadowMap`, `Exo.Sky.CloudSkyAO`, `Exo.Sky.CloudTracingMaxKm`,
`Exo.Sky.CloudViewSampleScale`, `Exo.Sky.CloudShadowMapRes`, `Exo.Sky.MountainFog.MaxPuffs` — the owning profiles
(Medium: shadow map OFF + sky AO OFF, 14 km, view 0.45, 64-ray cap, 10 puffs; High: 512/1024, 24 km, 0.65, 16 puffs;
Ultra unchanged, 20 puffs) resolve them from `UExoQualitySubsystem::GetPreset()`, and leaving them at `-1` keeps
per-cvar console A/B overrides alive (`Exo.Sky.CloudShadowMap 1`, ...).

Everything else (view distance, AA, VSM pages/bias/SMRT, Lumen SPG/SurfaceCache, fog, bloom, eye adaptation, TSR,
Nanite, AO, streaming pool, water) is unchanged from Stage 5.6.

## 3. Engine cvar verification (UE 5.9 source)

Every cvar in the tables was checked against `D:\Epic Games\UE_5.9\Engine\Source\Runtime`:

| CVar | Found in | Default |
|---|---|---|
| `r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget` | `Renderer/Private/Lumen/LumenIrradianceFieldGather.cpp` | 100 |
| `r.Lumen.IrradianceFieldGather.GridResolution` | same | 64 |
| `r.TranslucencyLightingVolume.Dim` | `Renderer/Private/TranslucentLighting.cpp` | 64 (`r.TranslucencyLightingVolumeDim` is deprecated since 5.7 → do not use) |
| `r.SSS.Quality`, `r.SSS.SampleSet` | `Renderer/Private/PostProcess/PostProcessSubsurface.cpp` | 0, 2 |
| `r.SubsurfaceScattering` | same | 1 (kept enabled; auto-skips when no Subsurface Profile object is on screen) |
| `r.DynamicGlobalIlluminationMethod` | `Renderer/Private/RendererScene.cpp` | — (0 None, 1 Lumen) |
| `r.SSR.Quality` | `Renderer/Private/ScreenSpaceRayTracing.cpp` | 3 (0 off, 1 low, 2 medium, 3 high, 4 very high) |
| `r.Shadow.Virtual.SMRT.RayCountDirectional` / `SamplesPerRayDirectional` | `Renderer/Private/.../VirtualShadowMapArray.cpp` | 7 / 8 (Low/Medium already 2 / 1) |
| `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` | `Renderer/Private/ReflectionEnvironmentRealTimeCapture.cpp` | 0 |
| all other `r.*` / `r.TSR.*` / `r.Lumen*` / `r.VolumetricFog*` / `Exo.Water.*` table entries | Renderer / Engine / project | verified present (no silent no-op entries) |

`r.TranslucencyLightingVolumeDim` (old name) and `r.VolumetricCloud.ViewRaySampleCountMax` (previous author's
mistake) are **not** used. `r.SSS.Quality`/`r.SSS.SampleSet` were chosen instead of disabling
`r.SubsurfaceScattering` because the player character's skin uses a Subsurface Profile material (the SSS pass
measured 1.65 ms in the rotated-camera profile).

## 4. DefaultsForPreset / UI mapping changes

- `DefaultsForPreset(Low)`: `MountainFog = 0` (Low is the no-fog preset; matches `Exo.Sky.MountainFog 0` and the
  0 puff budget).
- `ShadowBiasForLevel`: Off/Low/**Medium** → `"2.0"` (was Medium `0.5`), High → `"0"`. Medium now reproduces the
  Medium table's half-resolution VSM instead of silently costing more than the table.
- New `ShadowBiasForPresetLevel(Level, PresetIdx)`: Ultra + High shadows → `"-0.5"` (matches `GCVarsUltra`), else
  `ShadowBiasForLevel`. `ApplyGraphicsSettings` uses it, so Ultra keeps its sharp VSM bias instead of being
  rewritten to `0` on the first tick.
- `Medium/Low/High/Ultra` defaults for view distance, shadow level, AA, Lumen GI, reflections, bloom, clouds,
  mountain fog, water quality/mist are unchanged (0.5/1/2/3 etc.) and now equal the tables for every overlapping key.

## 5. Stored-settings ↔ preset reconciliation (Stage 5.7)

New `[ExoWorld.Settings]` keys (internal, no UI change):

| Key | Meaning |
|---|---|
| `GraphicsPresetApplied` | Preset whose defaults were last written into the individual keys: `0..3` = Low..Ultra, `+4` = «Минимум (слабый ПК)» (`EncodeAppliedGraphicsPreset`). Missing = legacy (pre-5.7) save. |
| `GraphicsTableVersion` | Revision of the stored key set (`ExoGraphics::GraphicsTableVersion() == 2`). Diagnostic only; logged by `ExoGraphicsReport`, never forces a re-seed (would overwrite user customisation on updates). |

Pure helper `ExoGraphics::ShouldReseedGraphicsKeys(bExplicitPresetApply, StoredQualityPreset, AppliedGraphicsPreset,
StoredMinPreset, ActivePresetIndex)` — re-seed (overwrite all 23 individual keys with `DefaultsForPreset(active)`) iff:

- `bExplicitPresetApply` (console `ExoQuality <preset>`, or `Exo.Quality` changed live) — **always**; or
- `QualityPreset` (stored) differs from the active preset (URL `?Quality=`, `-Quality=`, Exo.Quality cvar, ini); or
- `GraphicsPresetApplied` exists and its preset index differs from active, or its «Минимум» flag differs from `MinPreset`;
- otherwise **no** re-seed: first run (Ensure* already wrote defaults), steady state, **or a legacy save (no
  `GraphicsPresetApplied`) with the same preset → the user's keys are kept and only stamped** (`GraphicsPresetApplied` /
  `GraphicsTableVersion` / `QualityPreset` are aligned).

Where it runs:

- `LoadUserSettings` (UI `Initialize`): reconciles after the Stage 5.6 migration/Ensure block. Active preset = `Exo.Quality` cvar if 0..3, else `UExoWorldSettings::Quality`.
- `UExoUISubsystem::Tick`: polls `UExoQualitySubsystem::GetPresetApplySerial()` (incremented on every `ApplyPreset`)
  and calls `OnQualityPresetChanged(NewPreset, bExplicit)`. Decoupled — the renderer subsystem has no UI include.
  `UExoQualitySubsystem::ApplyPreset` takes `bool bExplicitPresetChange = false`; `ExoQuality` command and
  `Exo.Quality` polling pass `true`, world-begin passes `false`.
- `OnQualityPresetChanged`: re-seeds via `ExoGraphicsStore::WriteNormalizedValues` and calls `ApplyGraphicsSettings()`
  immediately (and clears `bGraphicsSettingsPending`); otherwise only keeps bookkeeping keys aligned.
- `ApplyQualityPreset` (Settings page Apply / preset chip): writes preset defaults + `GraphicsPresetApplied=idx`,
  `MinPreset=0`; `SExoMainMenu::ApplyDraft` then writes the draft (preset defaults + per-key edits, `MinPreset` from
  the «Минимум» chip) and `SaveUserSettings` persists everything through the same `ExoGraphicsStore::WriteNormalizedValues`
  with `GraphicsPresetApplied = encode(current preset, MinPreset)`. Explicit per-key edits therefore persist and win
  on every later launch (steady state → no re-seed).

Behaviour matrix:

| Situation | Result |
|---|---|
| First run (no keys) | defaults of active preset (Medium) written; `GraphicsPresetApplied=1`. |
| Returning 0.10.2 player, same preset as stored, custom keys | keys kept; stamped `GraphicsPresetApplied=<preset>`; next launch keeps them. |
| Returning player whose last session ended on another preset (`QualityPreset=2` while launch default is Medium) or launched with `?Quality=` / `-Quality=` | keys re-seeded from the active preset defaults. |
| Legacy QA save: `QualityPreset=1` + High-ish keys (`ViewDistance=1`, `ShadowQuality=3`, `AntiAliasing=3`), no `GraphicsPresetApplied` | **keys kept on first load** (migration compromise, keeps the A/B baseline reproducible); stamped `GraphicsPresetApplied=1`. |
| Console `ExoQuality medium` (or `low`/`high`/`ultra`), `Exo.Quality <n>` change, Settings preset chip + Apply | defaults of that preset overwrite all individual keys (stale keys gone), `MinPreset` cleared unless the chip was «Минимум». |
| Settings page: change any slider/toggle (not the preset) + Apply | draft starts from stored keys + preset defaults; edited keys persisted, `GraphicsPresetApplied` stays = active preset → next launch keeps them. |
| «Минимум (слабый ПК)» chip + Apply | keys = Min defaults, `MinPreset=1`, `GraphicsPresetApplied=4+0`; next launch keeps Min keys. |

`ExoGraphicsReport` first line now also prints `appliedPreset=<GraphicsPresetApplied> tableVer=<GraphicsTableVersion>
(stored QualityPreset=<n> GraphicsPresetApplied=<n>)`.

## 6. Config sync (`Config/DefaultEngine.ini` `[SystemSettings]`)

Medium baseline synced with `GCVarsMedium`: `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles=2` (was 4),
`r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget=70` (was 100), `r.Lumen.IrradianceFieldGather.GridResolution=48`,
`r.TranslucencyLightingVolume.Dim=48`, `r.SSS.Quality=0`, `r.SSS.SampleSet=1`, `Exo.Sky.CaptureAngleDegrees=2.2`,
`Exo.Sky.CaptureIntervalSeconds=3.0`, `Exo.Sky.Clouds=2`, `Exo.Sky.MountainFog=1`, `Exo.Veg.ShrubShadows=0`,
`Exo.Veg.WPO.CullCm=2600`, `Exo.Veg.WPO.Velocity=0`, `Exo.Tree.WPO.CullCm=8500`, `Exo.Tree.WPO.Velocity=0`,
`Exo.Rock.Shadows=0`. Comments updated. `Config/DefaultGameUserSettings.ini` has no `[ExoWorld.Settings]` keys (only
engine `[/Script/Engine.GameUserSettings]` defaults) → unchanged.

## 7. Expected savings (RTX 2070 SUPER, 1920x1080, spawn meadow/forest, baseline 14.16 ms ≈ 70 fps)

| Item | Old | New (Medium) | Expected GPU saving |
|---|---|---|---|
| Cloud shadow map + cloud sky AO | ON (1.88 + 1.50 ms) | OFF (cloud profile, already landed by OPT-RENDER; now actually reachable because stored keys no longer force High/TSR) | **≈ 3.4 ms** (measured pass cost; from OPT-RENDER) |
| TAA instead of TSR | TSR 3.12 ms (stale key `AntiAliasing=3`) | TAA | **≈ 2.4 ms** (measured, Stage 3.1/5.6) |
| `r.Lumen.IrradianceFieldGather` budget 100→70, grid 64→48 | 1.07 ms | fewer probes traced/updated per frame (≈ 30 % budget, ≈ 1.8× fewer grid probes) | 0.15–0.35 ms (est.) |
| `r.TranslucencyLightingVolume.Dim` 64→48 | init/inject/blur 64³ | 48³ (−42 % voxels) | 0.05–0.15 ms in the normal profile; the 2.51 ms `InitTranslucencyLightingVolumeTextures` seen in the rotated slow profile is mostly frame/alloc spikes of the same volume pass → should scale down with it (unverified) |
| `r.SSS.SampleSet` 2→1 | 27 taps; 1.65 ms in the rotated (character-visible) profile | 19 taps (−30 %) | up to ≈ 0.3–0.5 ms when the player skin is on screen (est.) |
| `FreezeAfterCycles` 4→2 + capture cadence 3.0 s (OPT-RENDER) | ~85 % duty cycle | ~17 % duty cycle | fewer / shorter sky-capture hitch frames (estimated, not metered separately) |
| Veg WPO culls / no WPO velocity / rock+shrub shadows (OPT-VEG) | — | auto (also explicit in tables) | 0.5–1.1 ms velocities + 0.2–0.6 ms VSM (OPT-VEG estimates) |

Medium is expected to move from ~14.2 ms (~70 fps, and worse with the stale High keys) toward the ~10 ms class at
1080p; the true Medium preset must be measured at runtime (not done here — see below). High/Ultra look is unchanged
(only shared defaults restated + the same Stage 5.7 profiles/budgets already landed by OPT-RENDER/OPT-VEG; High keeps
cloud shadow map 512/AO 1024, FreezeAfterCycles 3; Ultra unchanged with FreezeAfterCycles 4, bias −0.5, SSS quality 1).

## 8. Verification & what the integrator should A/B at runtime

Done here:
- Editor build `ExoWorldEditor Win64 Development` OK.
- Headless `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash`: **626 checks, 0 failures**
  (baseline 621 + 5 new Stage 5.7 checks; 2 Stage 5.6 checks updated: Low `MountainFog=0`, Medium VSM bias `2.0`).
  New self-tests: (a) `GraphicsPresetApplied` encode/decode incl. «Минимум», (b) `ShouldReseedGraphicsKeys` truth table,
  (c) all 4 tables define the full overlapping + Stage 5.7 cvar set, (d) preset table ↔ `DefaultsForPreset` overlap
  guard for all 4 presets (view distance, AA, Lumen GI/reflections, bloom, VSM enable + bias, clouds, mountain fog,
  capture cadence, freeze cycles, veg/rock WPO + shadows, IFG budget/grid, TLV dim, SSS, water quality/mist,
  screen percentage), (e) Medium/Low sanity + preset-aware VSM bias.

Not verified at runtime (no windowed game/editor launched — `ExoWorld.exe` was running):
1. **A/B clean config vs stale config.** (a) existing `Saved/Config/WindowsEditor/GameUserSettings.ini` (stale High
   keys, no `GraphicsPresetApplied`) → first launch keeps the keys (legacy migration) and logs `ExoGraphicsReport:
   ... appliedPreset=1 tableVer=2 ... viewDist=1.00 shadowLevel=3 aaMode=3`, same High-ish look as before;
   then run `ExoQuality medium` → log `ExoUI: graphics keys re-seeded from preset Medium (1) [explicit-preset]` +
   `ExoQuality: applied preset Medium ... IFGbudget=70 IFGgrid=48 TLVdim=48 SSSset=1 freeze=2` and `ExoGraphicsReport`
   must show `viewDist=0.60 shadowLevel=2 aaMode=2` (TAA) `clouds=2 mountainFog=1 waterQ=1`. Relaunch → keys persist
   (steady state). (b) delete/rename the Saved config → fresh launch writes Medium defaults directly
   (`appliedPreset=1`, 0.60 / 2 / TAA).
2. **A/B Medium true defaults vs stale/High keys with `Exo.PerfLog 1`** (`ExoQuality.Report` / `ExoPerf` avg + GT/RT):
   expected ≈ −3.4 ms cloud + ≈ −2.4 ms TSR→TAA + small Lumen/TLV/SSS deltas; check `PostProcessing` and
   `RenderDeferredLighting` lines. Rotate the camera to re-check the 36 ms slow-profile scene (SSS + TLV savings).
3. **Look checks:** Medium clouds still volumetric/lit without cloud shadows or sky AO (intended; no terrain cloud
   shadows at Medium, cloud-underside darkening gone), 10 mountain-fog puffs still read as valley mist, Lumen IFG
   convergence after camera turns (budget 70 / grid 48: may adapt slightly slower, must not darken), 48³ translucency
   volume (water/mist lighting slightly softer), player skin SSS at 19 taps (no banding).
4. **Preset switching live:** `ExoQuality low` → clouds off, no fog puffs, Lumen off, TAA, water 0; `ExoQuality high`
   → shadow map 512/AO 1024, 16 puffs, TSR, Lumen SPG + reflections, FreezeAfterCycles 3, bias 0; `ExoQuality ultra`
   → bias −0.5 kept after the UI tick, clouds 2048/2048, 20 puffs, FreezeAfterCycles 4, shrub shadows ON.
5. **Settings persistence:** change `ViewDistance`/`ShadowQuality` sliders only + Apply → relaunch → values kept,
   `GraphicsPresetApplied` unchanged; then change the preset chip + Apply → keys become the new preset defaults
   (+ edits), persisted; «Минимум (слабый ПК)» + Apply → relaunch keeps Min keys (`GraphicsPresetApplied=4`, `MinPreset=1`).
6. **High/Ultra regression check:** `ExoQuality high` / `ultra` look and frame time unchanged vs Stage 5.6 apart from
   the already-landed OPT-RENDER/OPT-VEG budgets and FreezeAfterCycles 3/4.
7. Visual side effects of IFG grid 48 / budget 70 and TLV dim 48 are estimates from engine
   source semantics (no GPU profile run here); if Medium looks worse than the saved frame time is worth, raise
   `GridResolution` back to 64 / `Dim` to 64 first (cheap A/B cvars via console: `r.Lumen.IrradianceFieldGather.GridResolution 64`,
   `r.TranslucencyLightingVolume.Dim 64`).
