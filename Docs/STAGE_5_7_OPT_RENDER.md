# Stage 5.7 — OPT-RENDER: sky / clouds / mountain fog / skylight / star dome GPU + update cost

Agent: **OPT-RENDER**. Scope (files owned and edited):

- `Source/ExoWorld/Rendering/ExoSkyVisuals.h/.cpp` (`AExoStarDome`, `AExoCloudField`)
- `Source/ExoWorld/Rendering/ExoMountainFog.h/.cpp` (`AExoMountainFog`)
- `Source/ExoWorld/Rendering/ExoWorldEnvironment.h/.cpp` (`AExoWorldEnvironment`)
- `Source/ExoWorld/Rendering/ExoTimeSubsystem.*` — inspected, no change needed
- `Source/ExoWorld/Rendering/ExoSkyQA.*` — inspected, no change needed (self-tests untouched)
- Not edited: `ExoQualitySubsystem.*`, preset tables, materials / `Scripts/sky/*`, `Tests/*`

No feature was removed. Lighting look (sun/moon key, night exposure band, 6.9 % noon luma), cloud coverage/density
(`-0.36` / `0.0085`), fog colour/brightness ramps and the `Exo.Sky.Clouds` 3-state contract (0 off, 1 volumetric-lite,
2 volumetric) are unchanged. Every saving below is a cheaper per-preset budget or a skipped redundant update.

## 1. Volumetric clouds — `AExoCloudField` (`ExoSkyVisuals.cpp`)

### What was wrong before

- Every profile (Medium/High/Ultra) ran the **cloud shadow map** (`r.VolumetricCloud.ShadowMap`) and the
  **cloud sky AO** map (`r.VolumetricCloud.SkyAO`) at full 2048 resolution. Baseline measured **1.88 ms +
  1.50 ms = 3.38 ms** on the 2070 SUPER Medium frame (24 % of the frame), Medium included.
- The code tried to cap samples with `r.VolumetricCloud.ViewRaySampleCountMax` / `...Shadow.ViewRaySampleCountMax`,
  **cvars that do not exist in UE 5.9** (the engine names are `ViewRaySampleMaxCount` /
  `Shadow.ViewRaySampleMaxCount`), so the caps never applied and the Medium view was traced at 48 samples over 22 km.
- `ApplySettings` polled only `Exo.Sky.Clouds` and `Exo.Sky.CloudQuality`; **switching `Exo.Quality` with both at
  `-1` never re-applied the cloud profile** (preset was read but not compared).

### New profiles (`GCloudProfiles`, index = Low 0 / Medium 1 / High 2 / Ultra 3)

| Field | Low (off) | Medium old → **new** | High old → **new** | Ultra old → **new** |
|---|---|---|---|---|
| enabled | false | true | true | true |
| tracing max (km) | – | 22 → **14** | 32 → **24** | 45 (same) |
| shadow tracing (km) | – | 8 → **6** | 11 → **8** | 15 (same) |
| view sample scale (96 base) | – | 0.50 → **0.45** (43 max samples) | 0.75 → **0.65** | 1.00 (same) |
| reflection scale | – | 0.25 → **0.20** | 0.50 → **0.35** | 0.75 (same) |
| shadow scale | – | 0.50 → **0.00** | 0.75 → **0.50** | 1.00 (same) |
| shadow reflection scale | – | 0.25 → **0.00** | 0.50 → **0.35** | 0.75 (same) |
| stop-tracing transmittance | – | 0.020 → **0.030** | 0.010 → **0.015** | 0.005 (same) |
| view ray sample cap (`ViewRaySampleMaxCount`) | – | **64** (real cvar) | **96** | **128** |
| reflection ray sample cap | – | **32** | **48** | **80** |
| shadow ray sample cap (`Shadow.ViewRaySampleMaxCount`) | – | **12** | **24** | **32** |
| `DistanceToSampleMaxCount` (km) | – | **10** | **12** | **15** |
| `SampleMinCount` | – | **1** | 2 | 2 |
| **cloud shadow map** (`r.VolumetricCloud.ShadowMap`) | off | **OFF** | **ON, MaxResolution 512** (was 2048), RaySampleMaxCount **48** (was 128) | ON, 2048, 128 |
| **cloud sky AO** (`r.VolumetricCloud.SkyAO`) | off | **OFF** | **ON, MaxResolution 1024** (was 2048), TraceSampleCount **8** (was 10) | ON, 2048, 10 |
| sky-light cloud bottom occlusion | – | 0.50 | 0.50 | 0.50 |
| coverage / density | – | -0.36 / 0.0085 | -0.36 / 0.0085 | -0.36 / 0.0085 |

Expected savings at 1920x1080 Medium (2070 SUPER, baseline GPU 14.16 ms):

| Change | Expected saving |
|---|---|
| Medium: cloud shadow map OFF | **≈ 1.88 ms** (measured pass cost) |
| Medium: cloud sky AO OFF | **≈ 1.50 ms** (measured pass cost) |
| Medium: tracing 22 → 14 km, view scale 0.50 → 0.45, real `ViewRaySampleMaxCount` 64 cap, reflection caps, earlier transmittance exit | ≈ 0.05–0.15 ms of the residual cloud view trace (0.24 ms baseline) |
| **Medium total (expected)** | **≈ 3.4–3.5 ms GPU (≈ 24 % of the frame)** |
| High: shadow map 2048 → 512 + 128 → 48 rays | ≈ 1.5–1.7 ms (of 1.88 ms) |
| High: sky AO 2048 → 1024 + 10 → 8 trace samples | ≈ 0.9–1.1 ms (of 1.50 ms) |
| Ultra | unchanged full quality |

Look: on Medium clouds stay fully volumetric and lit (same coverage/density material, same layer altitudes, same
directional-light scattering); only the ground **cloud shadow map** (dark cloud shadows on the terrain) and the
**sky AO map** (per-direction sky-light occlusion inside clouds, which darkens cloud undersides from the sky light)
are skipped. The cloud material's own hemisphere shadow term (`SkyLightCloudBottomOcclusion = 0.50`) still shades
cloud bottoms, and the moon/sun single scattering is untouched. With `SkyAO 0` the sky-light capture also skips the
low-res cloud AO texture (`bCloudAmbientOcclusion` becomes a no-op).

### New cvars (all optional, `-1` = auto by profile)

| CVar | Default | Meaning |
|---|---|---|
| `Exo.Sky.CloudShadowMap` | `-1` | `-1` auto (Low/Medium off, High/Ultra on), `0` force off, `1` force on (uses the profile resolution / ray budget) |
| `Exo.Sky.CloudSkyAO` | `-1` | `-1` auto (Low/Medium off, High/Ultra on), `0` force off, `1` force on |
| `Exo.Sky.CloudTracingMaxKm` | `-1` | Override `TracingMaxDistance` in km (2..100), e.g. `10` or `8` for a thinner sky distance |
| `Exo.Sky.CloudViewSampleScale` | `-1` | Override the component view sample scale (0.05..2.0) |
| `Exo.Sky.CloudShadowMapRes` | `-1` | Override `r.VolumetricCloud.ShadowMap.MaxResolution` (64..4096) |

Forcing `Exo.Sky.CloudShadowMap 1` on the Medium profile turns the shadow map back ON at the profile's
`ShadowMapMaxRes` (512) — enough for an A/B without switching profile.

Existing cvars kept: `Exo.Sky.Clouds` (-1 auto / 0 off / 1 volumetric-lite = Medium budget / 2 volumetric),
`Exo.Sky.CloudQuality` (-1 auto / 0..3). `ApplySettings` now polls **preset + all of the above** (2 Hz, integer
compare, no work when unchanged) so `Exo.Quality` switches, cvar overrides and preset changes apply within 0.5 s.
When clouds are off the code now also forces `r.VolumetricCloud.ShadowMap 0` and `r.VolumetricCloud.SkyAO 0` (in
addition to `r.VolumetricCloud 0`), so no cloud pass can linger.

## 2. Mountain fog — `AExoMountainFog` (`ExoMountainFog.cpp`)

- **Puff budget**: new cvar `Exo.Sky.MountainFog.MaxPuffs` (default `-1` = auto by `UExoQualitySubsystem::GetPreset()`):
  **Low 0, Medium 10, High 16, Ultra 20** (same as `MaxBanks = 20`). Pool stays 20 components; the selection loop,
  the slot assignment and the render visibility all obey the budget.
- Slots above the budget are hidden **immediately** (no fade-out) in the tick the budget drops → the saving is
  instant on a preset switch / `Exo.Sky.MountainFog.MaxPuffs` change; a budget of 0 skips the 15x15 terrain scan too.
- The 20 translucent `M_MountainFog` cards (depth fade + noise + near fade, `MaxOpacity 0.42`) are pure translucency
  overdraw: Medium drops from 20 → 10 cards worst case, High 20 → 16. Material and puff sizes unchanged (no asset
  regeneration needed).
- Per-frame CPU clean-up: the candidate lookup (`FindByPredicate` per bank per frame) is replaced by a score cached
  in `FBankState` during the 0.8 s scan; `Density` MID writes are skipped when the change is < 0.0015. The 0.8 s scan
  cadence and `Exo.Sky.MountainFog`, `Exo.Sky.MountainFogStrength` are unchanged.
- Expected GPU saving: proportional to removed cards (part of RasterPasses 1.67 ms, unverified standalone — A/B with
  `Exo.Sky.MountainFog 0` vs `Exo.Sky.MountainFog.MaxPuffs 10`).

## 3. Sky-light capture cadence — `AExoWorldEnvironment::UpdateSkyLightMotion` (`ExoWorldEnvironment.cpp`)

Baseline mechanism (verified in UE 5.9 `ReflectionEnvironmentRealTimeCapture.cpp` /
`SkyLightComponent.cpp`): with `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles=4` (set by the quality
subsystem for every preset), a re-arm does **one full single-frame 6-face sky+cloud capture + full convolution**
(`RenderCubeFaces_SkyCloud(true, true, ...)`, the hitch) and then up to **4 time-sliced cycles** (~16 frames each:
2 cloud cube faces per frame, then specular convolution + diffuse irradiance) before freezing. At 20 min/day the sun
moves 0.72 °/s, so the old cadence (angle **0.9°**, interval **1.25 s**) re-armed every 1.25 s ≈ every 75 frames at
60 fps while 64 frames were spent capturing ≈ **85 % duty cycle**.

Changes:

| CVar | Old | New default |
|---|---|---|
| `Exo.Sky.CaptureAngleDegrees` | `0.9` | **`2.2`** |
| `Exo.Sky.CaptureIntervalSeconds` | `1.25` | **`3.0`** |
| `Exo.Sky.SkyLightRecapture` (new) | – | **`1`** (`0` = no periodic re-arm at all, initial capture only — A/B hook) |

- **Look-preserving cadence shaping** in code (no cvar needed):
  - Golden hour (`TimeLook.GoldenAmt`, sunrise/sunset where the horizon glow re-tints ambient fastest): effective
    angle and interval are **x0.55** → ≈ **1.2° / 1.65 s** (matches the old cadence where it matters visually).
  - Deep night (`NightAmt` 0.6 → 1.0, smoothstep): **x2.0** → ≈ **4.4° / 6.0 s** (dim navy sky, ambient change is
    negligible; the sun is below the horizon, only the moon moves).
  - Day: 2.2° / 3.0 s. The intensity/sun-lux triggers (`|ΔSkyLightIntensity| > 0.03`, `|ΔSunIntensity| > 4 %`) are
    unchanged, so the day↔twilight ambient ramp still recaptures whenever it actually shifts.
- Expected saving: capture duty cycle drops from ~85 % to ~33 % at 60 fps during the day (≈ **-60 % of the
  real-time sky capture cost**, i.e. the periodic hitch every ~1.25 s becomes one every ~3 s and is followed by fewer
  active capture frames). Not metered on its own in the baseline profile because the capture runs inside the frame
  outside the named cloud passes — A/B it.
- Recommendation to OPT-CONFIG for `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` (common table currently
  `4`): **Low 2, Medium 2, High 3, Ultra 4** → duty cycle on Medium drops to ~17 % (≈ 32 frames of capture per
  3.0 s re-arm). One cycle already publishes a complete new cubemap; the extra cycles only refine it.
- Alternative that was **not** shipped (needs measurement): `r.SkyLight.RealTimeReflectionCapture 0` after the first
  capture + explicit `USkyLightComponent::RecaptureSky()` on the same cadence. In UE 5.9 `RecaptureSky()` on a
  real-time-capture skylight only sets the dirty flag, which `UpdateSkyCaptureContents` strips while real-time
  capture is enabled, so that path needs disabling real-time capture first; the freeze + re-arm path above is the
  engine-supported one.

## 4. Star dome and moon disc — `AExoStarDome::ApplySkyTime` (`ExoSkyVisuals.cpp`)

- Daylight early-out: visibility of the dome (`StarIntensity > 0.004`, fade 0.10..0.82 of `NightAmt`) and the moon
  opacity are evaluated first; when both are hidden **no camera query, no actor transform, no MID write** happens.
- MID writes only on change: `StarIntensity` when it moved > 0.002; `HorizonFade` / `TwinkleAmount` pushed once;
  moon `MoonOpacity` > 0.002, `MoonBrightness` > 0.4 %.
- Actor transform only when needed: dome `SetActorLocationAndRotation` (one call instead of two) only if the camera
  moved > 0.25 cm or the hour-angle rotation changed > 0.05°; moon mirror position only if moved > 1 cm or yaw
  changed > 0.05°. State resets when the actor is hidden so it always re-syncs on show.
- GPU unchanged (the dome is already hidden in day and its pass is tiny); this removes per-frame MID/transform churn.

## 5. `AExoWorldEnvironment` per-frame writes (`ExoWorldEnvironment.cpp`)

`ApplyWorldTime` runs every frame while the clock advances (time subsystem pushes whenever the hour changed).

- **Light transforms**: `SetActorRotation` on Sun / Moon / MoonKey is skipped unless the desired rotation differs
  from the component's actual rotation by > 0.05° (≈ 2.6 cm at the 30 m shadow distance; updates ~14x/s instead of
  every frame). `SetIntensity` / `SetLightColor` are already no-ops in the engine when unchanged. Comparing with
  the actual rotation keeps `SetSunRotation` manual overrides and jumps safe.
- **Height fog density**: `SetFogDensity` calls `MarkRenderStateDirty()`; it is now quantised to 0.15 % steps
  (no longer re-registering the fog proxy every frame through dusk/night).
- **Sky-light intensity**: quantised to 0.0015 (≈ 0.4 % of day, 2.5 % of night) before `SetIntensity`.
- `RestoreUnderwaterBaseline()` calls the new `InvalidateBaselinePushCache()` so the full baseline (fog density,
  sky-light intensity, Mie, far-terrain tint) is re-pushed on surfacing, exactly as before.
- `UpdateFarTerrainTint` / Mie quantisation kept as is. `LogRenderState` now prints the real cloud cvars
  (`r.VolumetricCloud.ShadowMap/SkyAO/MaxResolution/ViewRaySampleMaxCount`) and a second line with the sky-capture
  and mountain-fog budget state.
- `ExoTimeSubsystem.*`: no change (already skips `ApplyWorldTime` when the hour is unchanged, clamps dt, saves
  throttled).

## Recommended preset cvars for OPT-CONFIG / integrator

The cloud and fog budgets are **auto-derived from `UExoQualitySubsystem::GetPreset()`**, so no table change is
required for them to work. Optional explicit overrides (identical values, useful for `ExoQuality.Report` visibility):

| CVar | Low | Medium | High | Ultra |
|---|---|---|---|---|
| `Exo.Sky.CloudShadowMap` | (auto 0) | `0` | `-1` (512) | `-1` (2048) |
| `Exo.Sky.CloudSkyAO` | (auto 0) | `0` | `-1` (1024) | `-1` (2048) |
| `Exo.Sky.CloudTracingMaxKm` | (auto) | `14` | `24` | `45` |
| `Exo.Sky.MountainFog.MaxPuffs` | (auto 0) | `10` | `16` | `20` |
| `Exo.Sky.CaptureAngleDegrees` | `2.6` | `2.2` | `2.2` | `2.0` |
| `Exo.Sky.CaptureIntervalSeconds` | `3.6` | `3.0` | `3.0` | `2.6` |
| `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` | `2` | `2` | `3` | `4` |
| `r.VolumetricCloud.ShadowMap.MaxResolution` | `256` | `512` | `512` | `2048` |
| `r.VolumetricCloud.SkyAO.MaxResolution` | `256` | `512` | `1024` | `2048` |

(Cloud cvars are re-written by `AExoCloudField::ApplySettings` from the profile whenever the profile or an override
changes, so prefer leaving the cloud rows to the profile unless a test needs a fixed value. Preset-specific capture
cadence is optional; the in-code golden-hour / night shaping already covers look preservation.)

## Verification

- **Editor build** (`Build.bat ExoWorldEditor Win64 Development "-Project=...\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReload`):
  **Result: Succeeded** (Module.ExoWorld.5 with all four Rendering files compiled clean; first attempt hit a transient
  compile error in OPT-WORLD's in-flight `Construction/ExoGridMath.cpp` (`std::fmod`), which resolved on retry).
- **Headless `ExoSelfTest`** (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout
  -FullStdOutLogOutput`, log `Saved/Logs/qa57_opt_render_selftest.log`): **`Sky:` 30 / 30 PASS, 0 FAIL**.
  Overall commandlet: `621 checks, 4 failures` — all 4 are outside Rendering and caused by concurrent in-flight work
  of other agents (three `Stage 5.6 vehicle yaw` / `Stage 5 grid` checks in `Construction/ExoGridMath.cpp` +
  `ExoVehiclePhysics.cpp`, edited at 22:56–22:57 during the build, and `Manifest/chunk file listing returns 0 saved
  chunks`). Two other agents' parallel selftest runs on the same binaries reported the same 4–6 failures, so the
  integrator needs a final rebuild/selftest after OPT-WORLD/OPT-CONFIG settle.
- No windowed / `-game` / `UnrealEditor.exe` run was launched by this agent; `ExoWorld.exe` / `ExoWorldLauncher.exe`
  were never touched.

## Unverified at runtime (needs the integrator's windowed A/B)

1. **Cloud Medium profile GPU** — expected ≈ -3.4 ms (shadow map 1.88 + sky AO 1.50 + trace savings). A/B:
   `Saved/QA/perf` baseline vs new build at Medium (and `Exo.Sky.CloudShadowMap 1` / `Exo.Sky.CloudSkyAO 1` to
   isolate each pass on the new profile). Visual check: noon + sunset clouds look (bright cloud tops / shaded
   undersides), absence of terrain cloud shadows at Medium is intended.
2. **High profile** — shadow map 512 + 48 rays, sky AO 1024 + 8 samples: verify cloud shadows are not visibly
   blocky/blurry at 1080p; raise `Exo.Sky.CloudShadowMapRes 1024` if they are.
3. **Sky-light recapture cadence** — no ambient pop / lag during sunrise/sunset (golden-hour x0.55 keeps the old
   cadence there) and no brightness drift at midday/night. Frame-time spikes every 3 s at Medium should be smaller
   and rarer; with OPT-CONFIG setting `FreezeAfterCycles 2` they should shrink further. `Exo.Sky.SkyLightRecapture 0`
   gives an "initial capture only" reference for A/B.
4. **Mountain fog puffs** — Medium 10 / High 16: check meadow/forest/hill views keep the valley-mist look; compare
   `Exo.Sky.MountainFog.MaxPuffs 10` vs `20` vs `Exo.Sky.MountainFog 0` for the GPU delta.
5. **Star dome / moon** — night look should be identical (stars, wheel rotation, moon opacity); the only change is
   fewer MID/transform writes. Check `ExoSkyQA` night shots if convenient.
6. **Lighting look** — sun/moon rotations are quantised to 0.05° and fog/sky-light values to the stated steps:
   noon luma / night EV / shadow direction should be unchanged within noise.
