# Stage 5.5 — Dynamic sky, day/night cycle, volumetric clouds, stars/moon and mountain fog (Agent SKY)

User request: *«сделаем красивое динамическое небо и реальные облака, а так же добавим туманы над горами (Как в реальной
жизни) … нужна смена дня и ночи с поддержкой перемотки командами… Нужно сделать реалистичное небо с движением солнца и
облаками»*.

**Follow-up round (user report after the first QA):** night world looked like a bright overcast day, night sky had a red
tint in some views, there was no recognizable moon (only a giant white atmosphere glow), clouds were a grey overcast sheet at
noon, and world lighting did not follow the time of day. §5 documents the root causes, the changed values and the measured
results of the fix; §1–§4 describe the architecture (constants updated to the final values).

Owned files (no git commits): `Source/ExoWorld/Rendering/{ExoTimeSubsystem,ExoWorldEnvironment,ExoSkyVisuals,ExoMountainFog,ExoSkyQA}.h/.cpp`,
`Source/ExoWorld/Construction/ExoConstructionSubsystem.cpp` (power-env daylight lines only), `Scripts/sky/*`,
`SourceArt/Sky/*`, `Content/Sky/*`, `Docs/Screenshots/stage55_sky_*` / `stage55_clouds_*` / `stage55_mountain_fog_*`, this doc.

---

## 1. Architecture

### 1.1 Clock — `UExoTimeSubsystem` (API for COMMANDS)

```
static UExoTimeSubsystem* Get(const UObject* WorldContextObject);
float GetTimeOfDayHours() const;                 // 0..24, continuous
void  SetTimeOfDayHours(float Hours);            // authority: wrap [0,24), apply, replicate, save; clients: log + ignore
void  AddTimeHours(float DeltaHours);
bool  IsTimeCycleEnabled() const;  void SetTimeCycleEnabled(bool bEnabled);
float GetDayLengthMinutes() const; void SetDayLengthMinutes(float Minutes);
float GetDaylight01() const;                     // smooth 0..1 (0 sun at/below horizon, 1 above ~10 deg)
FVector GetSunDirectionWorld() const;            // unit vector towards the sun (below horizon at night)
float GetMoonStrength01() const;                 // 0..1 moon visibility
```

* Authority advances `Hours += dt / (DayLengthMinutes*60) * 24 * TimeScale` (dt ≤ 0.25 s), applies
  `AExoWorldEnvironment::ApplyWorldTime`, replicates ~4×/s, saves on explicit changes, every 10 s and on shutdown.
* `AExoWorldTimeSync` (`bReplicates`, `bAlwaysRelevant`, `bNetLoadOnClient=false`, `ReplicatedUsing`): `Hours`,
  `DayLengthMinutes`, `bCycleEnabled`, `TimeScale`; late joiners get the clock on first replication. Clients advance
  locally at the replicated rate and blend the error (`ClientErrorHours`, snap only on > 1.5 h jump).
* Persistence `Saved/WorldSaves/<slot>/worldtime.exot` = `hour=…;dayLength=…;enabled=1` (slot from
  `AExoWorldManager::GetSaveSlot()` / `UExoChunkSubsystem::GetEffectiveSaveSlot()`); `ResetSave` deletes it.
* CVars `Exo.Time.Enabled` (1), `Exo.Time.DayLengthMinutes` (20), `Exo.Time.Scale` (1); console `ExoTimeInfo`.
* `AExoWorldEnvironment::SetTimeOfDay` (ExoSetTime) clears the manual override and forwards to the subsystem on the
  authority (local apply on clients / without subsystem). `SetSunRotation` = manual light override until next
  SetTimeOfDay or clock jump > 0.2 h.

### 1.2 Celestial model (`namespace ExoTime`, pure)

Equinox sun, latitude 28.5°: sunrise **06:00** due east (+X, el 0°) → transit ~12:15 at **61.5°** towards −Y (12:00 =
61.3°) → sunset **18:30** due west (−X, el 0°) → nadir −61.5° (~00:15). `SunDir = (-sin ha, -sin28.5°·cos ha,
cos28.5°·cos ha)`, hour angle piecewise linear (14.4°/h day, 15.65°/h night). `MoonDir = normalize(-SunDir +
(0.085,-0.055,0))` — antipodal arc (rises as the sun sets, el ≈ 52° at 23:00), tilted ~7°. `GetCelestialPoleAxis() =
(0, cos28.5°, sin28.5°)`.

### 1.3 Environment look (`ComputeTimeLook` → `ApplyBaselineLook`)

| Quantity | Day | Golden hour (sun ≈ 2°) | Night (final values) |
|---|---|---|---|
| Sun light (index 0, AtmosphereSunLight) | 60000 lux × smoothstep(−8°..36°), colour amber at horizon → neutral (1.0, 0.985, 0.96) at ≥ 55°; ramp ends **cool blue-grey (0.40, 0.50, 0.80)** below −9° | 5–9k lux, warm (1.0, 0.55, 0.27) | **0 lux**, colour (0.40, 0.50, 0.80) — no red light source exists at night |
| Moon light (index 1, AtmosphereSunLight, **AtmosphereSunDiskColorScale = 0**) | 0 | fades in below −2° | **1080 lux** (`MoonIntensityRatio 0.018`), colour (0.66, 0.78, 1.0) |
| Sky light intensity | 1.30 | 1.30 | **0.22** (17 % of day; ambient must drop at night) |
| SkyAtmosphere Mie scale | 0.0025 | **×40 (0.10)** (`GoldenHourMieBoost`) → warm bright horizon glow | 0.0025 |
| Height fog density | 0.0026 | ×1.65 | ×1.15 |
| Auto exposure EV100 clamp | [8.5 .. 15.5] | blends | **[8.5 .. 13.4]**, bias −0.5 → −0.25 |
| Grade | sat 1.04, contrast 1.10, vignette 0.12, bloom 0.15, 6300 K | blends | sat 0.88, contrast 1.07, vignette 0.18, bloom 0.30, 7000 K, cool split-tone shadows (0.86,0.94,1.12) / highlights (0.92,0.98,1.10) |

`GetSunPitch()/GetSunYaw()` = live sun light rotation, so `ExoPower`'s `-rot.Vector()` is the real sun direction. The power
env (`ExoConstructionSubsystem.cpp` ~263–308) uses `ExoEnv->GetDaylight01()` (smoothstep 0..10°, 0 at/below horizon;
fallback `smoothstep(0, 0.12, SunDir.Z)`): solar output is 0 at night.
Sky light real-time capture is re-armed when sun/moon moved ≥ 0.9° / ≥ 1.25 s (`Exo.Sky.CaptureAngleDegrees`,
`Exo.Sky.CaptureIntervalSeconds`), so the captured ambient follows the clock (colour + intensity).
**Underwater**: `ApplyUnderwaterVisuals` layers the teal/depth/pressure grade over `TimeLook`;
`RestoreUnderwaterBaseline()` re-applies the current time-of-day `TimeLook` (verified in QA at 18:46 h: "underwater
overrides restored to the current time-of-day baseline …, skylight 1.26, EV [8.50..15.42]").

### 1.4 Stars, moon disc — `AExoStarDome` (`Rendering/ExoSkyVisuals.*`)

* **Star dome**: `/Game/Sky/T_SkyStars` (4096×2048 equirect: 5.4k field + 220 bright + ~42k Milky Way stars, haze/dust) +
  `M_SkyStars` (Unlit/Additive/TwoSided, `use_translucency_vertex_fog=false`, equirect lookup from −CameraVectorWS,
  horizon fade, twinkle, `StarIntensity`). `SM_SkyDome` (48×24 sphere) scaled ×7500 → **7.5 km radius**, follows the
  camera, rotates `FQuat(PoleAxis, -HourAngle)`, casts no shadow, not in DF / Lumen / reflections / real-time sky
  captures; hidden in daylight. `StarIntensity` = `Exo.Sky.StarIntensity` (**200**) × `smoothstep(0.10..0.82, NightAmt)`.
* **Moon disc**: separate `MoonComponent` on the same actor — `SM_SkyDome` reused as a small sphere **9 km** away along
  `MoonDir`, angular radius **2.3°** (`Exo.Sky.Moon` cvar 0/1, `Exo.Sky.MoonBrightness` **260**), material
  `/Game/Sky/M_MoonDisc` (Unlit/Translucent, no translucency fog, limb darkening `0.70 + 0.30·ndv^0.6`, cool tint
  (0.93,0.96,1.0)); texcoords yaw towards the camera. Fades in with `MoonStrength01` (hidden when the moon is below the
  horizon). The second atmosphere light's own giant disc is disabled (`SetAtmosphereSunDiskColorScale(0)`); its scattering
  still yields the dim blue moonlit sky captured by the sky light. Clouds composite after translucency, so clouds occlude
  the moon/stars naturally.

### 1.5 Clouds — `AExoCloudField`

`AVolumetricCloud` + `/Game/Sky/MI_ExoClouds` (parent `m_SimpleVolumetricCloud_Inst`; **`Cloud_GlobalCoverage −0.36`,
`Cloud_GlobalDensity 0.0085`**, albedo (0.97,0.97,0.985)), layer 0.85–5.45 km.

| Profile | Used by | View | Shadow | Reflection | Tracing max | Shadow tracing |
|---|---|---|---|---|---|---|
| off | Low preset / `Exo.Sky.Clouds 0` | — | — | — | — | — |
| medium | Medium preset, volumetric-lite (`Clouds 1`) | 0.50 | 0.50 | 0.25 | 22 km | 8 km |
| high | High preset | 0.75 | 0.75 | 0.50 | 32 km | 11 km |
| ultra | Ultra preset | 1.00 | 1.00 | 0.75 | 45 km | 15 km |

`Exo.Sky.Clouds` (−1 auto, 0 off, 1 lite, 2 volumetric) and `Exo.Sky.CloudQuality` (−1 auto, 0..3) polled 2 Hz; `r.VolumetricCloud`
toggled accordingly. Cloud lighting is physical (sun / moon / captured sky light), so clouds are warm at dusk and dark
blue-grey at night.

### 1.6 Mountain fog — `AExoMountainFog`

Local actor spawned by the environment. Every 0.8 s samples `GetTerrainHeightCm` on a 15×15 world-anchored grid (48 m
cells, 672 m span): valley banks (relief ≥ 15 m, depth below 5×5 mean ≥ 5 m, wide flat ellipsoids 22–44 m × 6.8–13 m) and
peak caps (relief ≥ 22 m, prominence ≥ 2.5 m, 15–27 m × 8.2–14.5 m, centre `h + 0.22·Rz`), deterministic cell hash,
≥ 2 cells apart, ≤ 20 pooled `SM_FogPuff` + `M_MountainFog` MIDs (Stage 5.3 light-grey soft-mist graph, `MaxOpacity 0.42`,
`MinEmissive` floor, depth/near fade), wind drift (±7.5 m oscillation), edge/near fades. Strength: dawn (06:45) / evening
(20:30) peaks 1.0, midday 0.52, 23:00 ≈ 0.65; unlit colour day (0.83,0.85,0.88)×2.0, golden (1.0,0.86,0.70), night
(0.46,0.58,0.82)×0.42 floor 0.30 (dim, pre-exposure). CVars `Exo.Sky.MountainFog`, `Exo.Sky.MountainFogStrength`;
console `ExoMountainFogStats`. QA at the hill vantage: `maxRelief=66.5 m valleys=37 peaks=5 selected=14 region=peaks+valleys
scanMs=0.16–0.24`.

---

## 2. Assets (`/Game/Sky`, `Scripts/sky/gen_sky_assets.py` + `build_sky_assets.py`, 0 errors / 0 warnings)

| Asset | Details |
|---|---|
| `T_SkyStars` | 4096×2048 sRGB equirect star field (U wrap, V clamp). |
| `T_MoonAlbedo` | 512×256 procedural lunar albedo (imported and kept for a future textured moon; **not used** by the final `M_MoonDisc`). |
| `T_CloudNoise` | 512×512 linear RGBA tiling noise (mountain fog breakup). |
| `M_SkyStars` | Unlit / Additive / TwoSided, no translucency fog; 0 errors, 129 PS instr, 2 samplers. |
| `M_MoonDisc` | Unlit / Translucent, no translucency fog, limb-darkened emissive disc (`MoonTint`, `MoonBrightness`, `MoonOpacity`); 0 errors, 108 PS instr, 1 sampler. |
| `M_MountainFog` | Unlit / Translucent / TwoSided soft mist; 0 errors, 169 PS instr, 3 samplers. |
| `SM_SkyDome` | 48×24 UV sphere, radius 100 cm, 2304 tris, non-Nanite (used for star dome + moon disc). |
| `SM_FogPuff` | 20×12 UV sphere, radius 50 cm, 480 tris, slot `M_MountainFog`. |
| `MI_ExoClouds` | Instance of engine `m_SimpleVolumetricCloud_Inst`, coverage −0.36 / density 0.0085 / albedo. |

---

## 3. QA — final run (windowed 1920×1080 Medium, `Scripts\sky\qa_sky.ps1 -Mode full`, 181 s, log `Saved\Logs\qa55_sky_full.log`, summary `Saved\QA\stage55_sky\summary_full.txt`)

QA sequence: wait world ready → hill vantage (`-24800, 66400, 6948`) → chunks settled → clock sets 12.00 / 6.05 / 18.30
/ 18.50 / 23.00 → captures (incl. `ShotMoon` aiming along `ExoTime::GetMoonDirection`, and clouds-off variants `Exo.Sky.Clouds 0`)
→ 3 ExoPerf windows → 20 s clock progression → underwater debug override/restore → noon.

### 3.1 Screenshot measurements (1920×1080 PNG, sRGB pixel values; top = upper 42 % of the frame)

| Screenshot (copied to `Docs/Screenshots/`) | Clock | Mean RGB | Mean luma | Top-band RGB | Reddish sky px (top) | Note |
|---|---|---|---|---|---|---|
| `stage55_sky_noon.png` | 12:00 | (88.6, 98.4, 101.1) | **96.5** | (74.4, 114.5, 150.5) | 0.00 % | deep blue sky, distinct white cumulus |
| `stage55_clouds_noon.png` | 12:00 | (73.8, 97.1, 114.0) | 93.4 | (37.0, 80.3, 128.8) | 0.00 % | blue sky dominant between clouds |
| `stage55_sky_dawn.png` | 06:05 | (98.2, 89.5, 77.2) | 90.4 | (84.9, 57.0, 32.1) | sunrise warm (expected) | orange sunrise sky + warm-lit clouds (no longer dark maroon) |
| `stage55_clouds_sunset.png` | 18:18 | (84.6, 70.5, 58.7) | 72.7 | (48.1, 24.8, 11.1) | golden (expected) | golden-hour clouds |
| `stage55_sky_sunset.png` | 18:30 | (61.4, 60.4, 61.4) | 60.7 | (17.6, 1.9, 0.6) | horizon only | sun on the horizon: dark red horizon band, mostly dark sky (limitation §6) |
| `stage55_sky_night.png` | 23:00 | (10.9, 31.9, 65.3) | **29.8 (30.9 % of noon)** | (3.0, 21.7, 57.0) | **0.00 %** | moon above the horizon line, deep blue sky |
| `stage55_sky_moon.png` (clouds on) | 23:00 | (4.1, 21.7, 54.4) | **20.3 (21.0 %)** | (0.9, 15.7, 48.5) | **0.00 %** | **moon disc visible: 4257 px > 150 luma**, max (189,189,187) |
| `stage55_sky_moon_clear.png` (clouds off) | 23:00 | (4.0, 21.5, 54.3) | 20.2 (20.9 %) | (0.9, 15.8, 48.7) | 0.00 % | 4277 px > 150 |
| `stage55_sky_night_stars.png` | 23:00 | (8.2, 23.3, 51.0) | **22.1 (22.9 %)** | (0.5, 11.0, 39.1) | 0.00 % | stars: 395 px > 70 luma in the top 700 rows (dim, see limitations) |
| `stage55_sky_night_clear.png` (clouds off) | 23:00 | (27.3, 42.0, 60.9) | 40.2 (41.7 %) | (2.8, 20.3, 52.6) | 0.00 % | includes lit terrain/sea horizon |
| `stage55_sky_night_landscape.png` | 23:00 | (37.7, 49.5, 60.4) | **47.8 (49.5 %)** | (22.0, 44.8, 74.4) | 0.00 % | blue-tinted terrain, dark clouds — brighter than the 15–25 % target (limitation §6) |
| `stage55_mountain_fog_morning.png` | 06:05 | (100.4, 97.7, 84.7) | 97.3 | (101.5, 70.7, 36.4) | sunrise | mountain fog banks + orange dawn sky |
| `stage55_sky_after_underwater_restore.png` | 18:28 | (72.0, 62.6, 60.0) | 64.4 | (30.9, 7.5, 2.4) | golden | after `Exo.Water.DebugUnderwaterCm 0` |

Before → after (same QA rig): night landscape luma **109.3 → 47.8** (noon 106.9 → 96.5); night-sky top band
(94,111,139) → (3,22,57); moon-view luma **23.0 → 20.3** with a real moon disc (4257 bright px vs none before); clouds
at noon: 85–90 % overcast → blue sky + distinct cumulus; night sky red pixels: 0.00 % in every night capture (top band
R < B by 40–55 levels).

### 3.2 Perf (RTX 2070 SUPER, 1920×1080 Medium, ExoPerfLog 3 s rows averaged per window)

| Window (9.9 s, 3 rows) | Avg FPS | GT | RT | RHIT |
|---|---|---|---|---|
| `perf_noon_all_on` (hill, yaw 90, pitch −3, clouds + mountain fog + stars) | **98.5** | 2.33 ms | 10.14 ms | 1.90 ms |
| `perf_noon_clouds_off` (`Exo.Sky.Clouds 0`) | 120.9 | 2.82 ms | 8.27 ms | 1.76 ms |
| `perf_night_all_on` (23:00, yaw 310, pitch 22, moon direction) | 104.2 | 2.30 ms | 9.57 ms | 1.84 ms |

→ volumetric clouds at the Medium profile cost **≈ 1.9 ms/frame** (98.5 vs 120.9 fps); night is ~6 % faster than noon.

### 3.3 Functional checks

* Clock advances by itself: `10.0401 h → 10.4432 h` in 20.16 s = **+0.403 h** (expected 20 s / (20 min·60) · 24 = +0.40 h).
* `ExoSetTime` path: implemented through `SetTimeOfDayHours`; QA sets the clock via the time subsystem (same function
  `AExoSetTime` calls) at 12.00 / 6.05 / 18.30 / 18.50 / 23.00 and logs `ExoTime: time set to …`.
* Underwater: `Exo.Water.DebugUnderwaterCm 200` → camera UNDERWATER; back to 0 → "camera ABOVE water" → "underwater
  overrides restored to the current time-of-day baseline at 18.46 h (… skylight 1.26, EV [8.50..15.42])".
* `ExoSelfTest` (final build): **`=== Self-test finished: 540 checks, 0 failures ===`**, exit 0
  (`Saved\Logs\sky_selftest_final.log`), including all 30 `Sky:` checks (`ExoSky::SelfTests`, wired by the integrator).
* Editor build (`Scripts\build.ps1 -Target Editor`): **Succeeded** on the final sources.

---

## 4. (reserved)

---

## 5. Follow-up fixes — root causes and changed values

| Report | Root cause (measured / derived) | Fix |
|---|---|---|
| Night world as bright as day | (1) The histogram auto-exposure was **never clamped at night**: with the 0.085 moon the night needed ≈ EV 17.5–19 but even at 0.02 it needed ≈ EV 16.3, so the clamps 14.55 / 15.8 / 16.6 all let the meter normalise the night to day brightness. (2) Moon light was **5100 lux** (0.085×sun). (3) Sky light at night was **1.45** (higher than the day's 1.30). (4) Clouds were 85–90 % overcast and lit by the bright moon/sky. | Moon **1080 lux** (ratio 0.018); night sky light **0.22**; night EV clamp **[8.5 .. 13.4]** (≈ 2.9 stops below the night's metered EV ~16.3); night bias −0.25; cloud coverage/density lowered; night grade cooler/darker. Night views: 20–31 % of noon luma (moon/star/night-sky framings), landscape framing 49.5 % (§6). |
| Red night sky | The sun light kept the deep-red colour (1.0, 0.28, 0.09) at low elevation; combined with the sun still feeding the atmosphere down to −6° and the giant second-light disc, evening/night views carried a red/orange cast. | Sun colour ramp ends in **cool blue-grey (0.40, 0.50, 0.80) below −9°**; sun light is 0 lux below −8°; golden-hour Mie boost only within ±11° of the sun's horizon crossing; night grade cool-tinted. Night top-band R ≈ 1–3 vs B ≈ 48–57, red pixels 0.00 %. |
| No moon, giant white glow | The **second atmosphere light** rendered its disc as a huge white sun-like glow; the explicit moon sphere was at 60 km (and the star dome at 80 km, then 12 km) — **beyond the camera far clip plane (~10–21 km)**, so neither rendered; then the moon material with `TextureCoordinate` rendered black, and its emissive scale (6) was ~400× too small for the night exposure. | Moon disc moved to **9 km** (dome **7.5 km**, above the 5.45 km cloud top and 3.6 km far terrain), angular radius 2.3°, `AtmosphereSunDiskColorScale = 0` on the moon light, node-minimal `M_MoonDisc` (tint × brightness × limb darkening, no texture sampling), `MoonBrightness` 260, cvar `Exo.Sky.Moon`. |
| Grey overcast noon | `Cloud_GlobalCoverage 0.12` / density 0.011 in `MI_ExoClouds` / profile → near-total cover. | Coverage **−0.36**, density **0.0085** (MI + all volumetric profiles) → blue sky with distinct white cumulus (noon top band (74,115,151) blue-dominant). |
| Stars invisible | Star emissive scale 2.4–3.5 was ~100× too small for the night exposure, and overcast clouds hid the sky. | `Exo.Sky.StarIntensity` **200**; reduced cloud cover. Stars measurable in `stage55_sky_night_stars.png` (395 px > 70 luma in the top 700 rows) — still dim (§6). |
| World lighting should follow the clock | Sun/moon/sky-light/fog/exposure already blended, but the night values were wrong (above); warm dusk tones were dark maroon because Mie was almost zero; underwater restore now uses the live `TimeLook`. | Final look table in §1.3; sky-light capture re-armed every ≥ 0.9° / 1.25 s; golden Mie ×40; underwater baseline verified (§3.3). Far-terrain haze colour: see §6. |

Changed constants: `MoonIntensityRatio 0.085 → 0.018`; `NightSkyLightIntensity 1.45 → 0.22`; `NightAutoExposureMaxEV100
14.55 → 13.4` (tried 15.8, 16.6 — both let auto exposure normalise the night); `NightExposureCompensation −0.15 → −0.25`;
`NightColorSaturation 0.95 → 0.88`; `NightBloomIntensity 0.26 → 0.30`; `NightWhiteTemperature 6500 → 7000`;
night split-tone gains (0.86,0.94,1.12)/(0.92,0.98,1.10); sun lux curve `smoothstep(−6..42) → smoothstep(−8..36)`; sun
colour ramp first stop `(−6, 1.0,0.28,0.09) → (−9, 0.40,0.50,0.80)`; new `GoldenHourMieBoost 40`; `Exo.Sky.StarIntensity
2.4 → 200`; new `Exo.Sky.Moon` (1) and `Exo.Sky.MoonBrightness 260`; cloud coverage `0.12 → −0.36`, density `0.011 →
0.0085`; star dome radius `80 km → 7.5 km`; moon disc `60 km / 2.0° → 9 km / 2.3°`; new cvar `r.SetFarClipPlane` safety
set (3,000,000) when present.

---

## 6. Remaining limitations (honest)

* **Night landscape framing is brighter than the 15–25 % target**: shots dominated by terrain (`stage55_sky_night_landscape.png`
  47.8 luma = 49.5 % of noon, `stage55_sky_night_clear.png` 41.7 %) — the histogram meter in those framings sits at/below the
  13.4 EV clamp, so the terrain is exposed close to normal while the sky stays dark navy. Night sky/moon/star framings are
  21–31 % of noon. Lowering `NightAutoExposureMaxEV100` further (e.g. 11.8–12.2) darkens all night views (then raise
  `Exo.Sky.StarIntensity` / `Exo.Sky.MoonBrightness` accordingly, they were calibrated at 13.4 EV).
* **Moon disc has no crater texture**: the textured variant rendered black at runtime; the final moon is a limb-darkened
  pale disc (2.3° radius). `T_MoonAlbedo` is generated/imported but unused; a textured material needs a working UV path.
* **Stars are dim**: visible as faint specks (395 px > 70 luma in the star shot) but far from a vivid star field; raise
  `Exo.Sky.StarIntensity` or the star density in `gen_sky_assets.py` (and re-run the asset build) for a stronger look.
  At the tested 23:00 framing the Milky Way band is not prominent.
* **Sunset at 18:30** (sun exactly on the horizon): the horizon band is dark red with the rest of the sky already dark
  (`stage55_sky_sunset.png`, top-band luma 5); `stage55_clouds_sunset.png` at 18:18 is the better golden-hour image.
  Dawn (06:05) is warm orange across the whole sky (monotone, Mars-like) and the terrain takes a cool tint from the sky light.
* **Far terrain haze**: `M_FarTerrain` is FARTERRAIN's material (not edited); its haze colour is a constant
  (0.07,0.23,0.32) and its far ring stays relatively bright/teal at night (visible as a light horizon band in
  `stage55_sky_night_landscape.png` / `night_clear.png`). It needs a tint/colour parameter driven from the clock in
  `Scripts/far/build_far_assets.py` + `UExoFarTerrainSubsystem`.
* **Night terrain is still fairly lit in terrain-heavy framings** (see the first bullet): moon light 1080 lux
  (= 0.018 × 60000) + sky-light ambient 0.22 of the moonlit sky is a compromise between "physically dark" (real full
  moon ≈ 0.1–0.3 lux) and readable silhouettes/highlights; the night sky itself is deep navy.
* Mountain fog at night is unlit with emissive floor 0.30 → essentially invisible/dim under the night clamp (not
  re-tuned after the exposure change); daytime/dawn fog unchanged from the first pass.
* Cloud coverage −0.36 is a single weather setting: noon shows scattered cumulus with large blue gaps; overcast weather
  variety is not implemented (the engine material's weather texture is untouched). Cloud wind comes from the engine
  graph, not `UExoWindSubsystem`. `Exo.Sky.Clouds 1` is volumetric-lite, not a layered dome.
* Sky-light capture is re-armed ~1/s while the clock runs (cost of a moving sun; see `Exo.Sky.CaptureIntervalSeconds`).
* Replication (listen server + client) and `/time` command integration were not exercised on two processes in QA.
* QA screenshots are taken 0.9–1.5 s after aiming; with the histogram auto exposure and 20-min days the exposure may
  still be settling in some frames (e.g. night shots right after the 12:00 perf window).
