# Stage 5.6 — LIGHTING: only the sun or the moon illuminates the world (Agent SKY)

User request (RU): *«Окружение (Мир, растительность и постройки игроков) должны освещаться только солнцем или луной (При
освещении луной должен быть слегка синеватый оттенок и почти кромешная тьма), но при этом даже в тени они должны быть
видимы. То есть мне нужно, чтобы солнце и луна реально двигались на небе и сменяли друг друга, при этом освещая весь
мир.»*

Follow-up of `STAGE_5_5_SKY.md` (root copy; also copied to `Docs/STAGE_5_5_SKY.md`). Files changed (no git commits):
`Source/ExoWorld/Rendering/ExoWorldEnvironment.h/.cpp`, `Rendering/ExoSkyVisuals.cpp` (star/moon emissive calibration),
`Rendering/ExoSkyQA.h/.cpp` (new modes `light`, `evtest`; `Bodies`, `ShotSun` steps; `ExoTeleport` via console so QA no
longer depends on `Character/*`), `Scripts/sky/measure_sky_qa.py` (new), `Docs/Screenshots/stage56_light_*.png` + refreshed
`stage55_sky_*`. No edits to `Construction/*`, `UI/*`, `Character/*`, `World/*`, `Config/DefaultEngine.ini`,
`Tests/*`.

---

## 1. Root causes of the "not lit by sun/moon" feeling in Stage 5.5

| Symptom | Root cause (measured) | Fix |
|---|---|---|
| World looked ambient-lit; shadows weak | Day **sky light was 1.30** with real-time capture — ambient + GI bounce filled everything; sun was only one of two comparable sources. | Day **sky light 0.38** (29 % of before); the sun (60000 lux) is the dominant light; only a faint fill + Lumen GI bounce remain. |
| Night still too bright in terrain-heavy frames | In Stage 5.5 night the **moon was an atmosphere light** (1080 lux) and the sky light 0.22 of a bright moonlit sky; the night EV clamp had to sit below the metered EV, which was framing-dependent (landscape 49 % of noon). | **Moon split into two lights**: `MoonLight` = atmosphere index 1 at only **150 lux** (`MoonIntensityRatio 0.0025`, no shadows, disc disabled) for a faint navy sky + ambient tint; new **`MoonKeyLight`** = plain shadow-casting directional light at **1320 lux** (`MoonKeyIntensityRatio 0.022`), the only meaningful light at night (terrain, vegetation, blocks, hand, water, fog, clouds). Night sky light **0.06**. |
| Night exposure unpredictable | Histogram auto exposure normalised the dim night whenever EV* was inside the clamp. | Night auto-exposure **pinned to a narrow band [9.6 .. 10.2] EV** (vs day [8.5 .. 15.5]); measured with the `evtest` QA mode: [15.2..15.9] → 0 % of noon (black), [12..13] → 0.6 %, [10..11] → 7.3 %, [8..9] → 37 %. |
| Night tint too neutral/green | Moon colour (0.58,0.72,1.0) and 7000 K night white balance. | Moon colour **(0.42, 0.60, 1.0)**, night white balance **9500 K**, saturation 0.82, blue split-tone (0.82,0.92,1.18)/(0.88,0.96,1.16). |
| Stars/moon dim at the new night EV | Unlit emissives are calibrated against the exposure: at EV ~10 the previous values (200 / 260 for EV 13.4) were far too high. | `Exo.Sky.StarIntensity 24 → 38`, `Exo.Sky.MoonBrightness 30 → 110` (final, calibrated at the 9.6–10.2 EV band). |
| Far terrain kept a constant teal haze at night | `M_FarTerrain` (DefaultLit) had a constant `HazeColor (0.07,0.23,0.32)` and `Brightness 1.0`. | `AExoWorldEnvironment::UpdateFarTerrainTint` drives the far actor's MID `HazeColor` / `Brightness` from the clock: day (0.07,0.23,0.32)×1.0 → golden (0.36,0.23,0.12)×0.90 → night (0.018,0.032,0.070)×0.80. No edit to FARTERRAIN files. |

Kept from Stage 5.5: `UExoTimeSubsystem` (authoritative clock, replication, `worldtime.exot`, `Exo.Time.*`), celestial
model (sunrise 06:00 east, transit ~12:15 at 61.5°, sunset 18:30 west; moon on the tilted antipodal arc), explicit moon
disc mesh (9 km, 2.3°, limb-darkened), star dome (7.5 km, rotates about the celestial pole), volumetric clouds
(`MI_ExoClouds` coverage −0.36 / density 0.0085, quality profiles), mountain fog, golden-hour Mie boost, underwater
override/restore against the live `TimeLook`.

## 2. Final lighting values (Stage 5.6)

| Parameter | Day | Golden (sun ≈ 2°) | Night |
|---|---|---|---|
| Sun light (atmosphere index 0, shadows) | 60000 lux × smoothstep(−8°..36°); amber at horizon → neutral (1.0, 0.985, 0.96) ≥ 55°; ramp ends cool blue-grey (0.40,0.50,0.80) below −9° | 5–9k lux, warm (1.0, 0.55, 0.27) | 0 lux |
| Moon atmosphere light (index 1, no shadows, disc scale 0) | 0 | fades in below −2° | **150 lux**, colour (0.42, 0.60, 1.0) |
| **Moon key light** (plain directional, shadows 140 m, 3 cascades, volumetric 0.7) | 0 | fades in below −2° | **1320 lux**, colour (0.42, 0.60, 1.0) |
| Sky light intensity | **0.38** | 0.38 | **0.06** |
| Height fog density | 0.0026 | ×1.65 | ×1.15 (inscattering from SkyAtmosphere → dark navy) |
| Mie scale | 0.0025 | ×40 = 0.10 | 0.0025 |
| Auto exposure EV100 | [8.5 .. 15.5], bias −0.5 | blends | **[9.6 .. 10.2]**, bias −0.10 |
| Grade | sat 1.04, contrast 1.10, vignette 0.12, bloom 0.15, 6300 K | blends | sat 0.82, contrast 1.07, vignette 0.18, bloom 0.40, 9500 K, blue split-tone |
| Far terrain haze / brightness | (0.07,0.23,0.32) / 1.0 | (0.36,0.23,0.12) / 0.90 | (0.018,0.032,0.070) / 0.80 |
| Stars / moon disc emissive | hidden | fades in | 38 / 110 (`Exo.Sky.StarIntensity`, `Exo.Sky.MoonBrightness`) |

Tuning cvars (new, live): `Exo.Sky.NightMinEV`, `Exo.Sky.NightMaxEV` (overrides of the night EV band, −1 = use defaults),
`Exo.Sky.MoonKeyMul` (override of the moon key ratio). They were used for the night calibration (`evtest` mode) and stay as
diagnostics.

## 3. QA — final run (`Scripts\sky\qa_sky.ps1 -Mode full`, 251 s, log `Saved\Logs\qa55_sky_full.log`, summary
`Saved\QA\stage55_sky\summary_full.txt`; measurements by `Scripts\sky\measure_sky_qa.py`)

The player stands at ground level on the spawn meadow (surrounded by trees, flowers and grass) — the `ExoTeleport` inside
the QA sequence goes through the console, so the vantage is the natural spawn area. Screenshots copied to
`Docs/Screenshots/` (`stage56_light_*.png`, refreshed `stage55_sky_*.png`).

| Screenshot | Mean RGB | Mean luma | p25 / p50 / p90 luma | Brightest-10 % RGB | Note |
|---|---|---:|---|---|---|
| `stage56_light_noon_sunlit.png` | (102.3, 116.5, 63.2) | **109.7** | 48.7 / 128.8 / 182.7 | (193.6, 207.6, 143.2) | noon meadow, sun + tree shadows |
| `stage56_light_noon_shadow.png` (shaded close-up, pitch −22°) | (107.4, 110.6, 67.6) | 106.8 | **22.3** / 107.2 / 213.0 | (225.2, 226.9, 189.7) | **shadow/sun luma ratio p25/p90 = 0.10** (target 0.08–0.25); shaded pixels RGB (5, 7, 3) — dark but present |
| `stage56_light_noon_sky.png` | (96.4, 110.0, 108.9) | 107.0 | 0 / 123 / 209 | — | blue sky, clouds, sunlit canopy |
| `stage56_light_night_landscape.png` (23:00) | (4.2, 8.9, 4.7) | **7.6 = 6.9 % of noon** | 0.1 / 4.1 / 18.4 | (19.5, 31.5, 18.0) | moonlit grass/trees readable, rest near black; 38 % non-black pixels |
| `stage56_light_night_shadow.png` (23:00, shaded side) | (4.8, 8.5, 5.4) | 7.5 = 6.8 % | 0.8 / 2.9 / 21.2 | (24.2, 34.0, 24.0) | shaded side darker but still visible silhouettes |
| `stage56_light_night_moon.png` (aimed along `MoonDir`) | (0.6, 0.7, 1.4) | 0.8 | 0.0 / 0.1 / 0.1 | (0.9, 1.0, 2.0) | **moon disc visible (195 px > 150 luma, max ~ (221,227,236))**, sky faint navy (B > R) |
| `stage56_light_night_stars.png` (aimed away from moon) | (0.9, 1.4, 1.4) | 1.3 | 0.0 / 0.0 / 3.8 | (7.3, 11.6, 10.6) | stars visible: ~246–300 px > 60 luma |
| `stage56_light_night_clouds.png` | (2.8, 3.6, 3.4) | 3.5 | 0 / 0 / 25 | — | dark cloud silhouettes, no grey overcast |
| `stage56_light_sunset_land.png` (18:00, sun el 5.4°, aimed at sun azimuth −6° pitch offset) | (30.2, 40.5, 30.3) | 37.6 | 12.9 / 24.5 / 94.5 | **(141.5, 134.8, 107.9) warm (R > G > B)** | golden-hour warm tint on the land; frame is dark because the meter looks into the bright western sky |
| `stage56_light_dawn_land.png` (06:18) | (48.9, 54.9, 44.6) | 52.9 | 12.3 / 31.1 / 141.1 | (168.2, 159.7, 132.6) warm | sunrise warm tint |
| `stage55_clouds_noon.png` | (94.2, 108.3, 107.7) | 105.2 | — | — | blue sky + cumulus |

Sun / moon arc (logged by `ExoSkyQA: bodies`, azimuth/elevation in degrees; every capture aims at the body):

| Time | Sun az / el | Moon az / el | Lighting | Shot (`stage56_light_seq_*.png`) |
|---|---|---|---|---|
| 07:00 | −7.5 / 13.5 | 175.3 / −14.9 | sun | 0700 — morning sun low in the east, sunlit meadow (luma 92.4) |
| 10:00 | −38.1 / 48.6 | 141.0 / −53.3 | sun | 1000 — sun high, strong blue sky (luma 108.2) |
| 12:00 | −85.7 / 61.4 | 83.4 / −64.2 | sun | noon (above) |
| 15:00 | −150.9 / 41.8 | 22.6 / −39.9 | sun | 1500 — sun in the west (luma 110.7) |
| 18:00 | −177.1 / 5.4 | −0.2 / −5.0 | sun (moon rising opposite) | 1800 — sun at the western horizon, dark frame vs bright sky (luma 34.0) |
| 21:00 | 157.9 / −34.7 | −23.3 / 31.7 | moon | 2100 — moon risen in the east (−23°), moonlit land |
| 00:00 | 95.6 / −61.4 | −76.1 / 58.0 | moon | 0000 — moon high in the west |
| 03:00 | 26.1 / −39.0 | −147.1 / 40.7 | moon | 0300 — moon moved to the south-west |

The sun and moon azimuths/elevations follow `ExoTime::GetSunDirection/GetMoonDirection` (pure celestial model), the two
moon lights and the moon disc all use the same `MoonDir`, and the active lighting source switches at the sun's horizon
crossing (sun light + atmosphere sun → dim atmosphere moon + moon key light; both are cross-faded by the sun elevation
ramps −2°..−9°).

Functional: clock `10.0402 → 10.4435 h` in 20.16 s (+0.403 h, expected +0.40 h at 20 min/day). Underwater override/restore
check passed in the same run (restored to the current time-of-day baseline). `ExoSelfTest` (final binary):
**`=== Self-test finished: 542 checks, 0 failures ===`** (exit 0, includes the 30 `Sky:` checks). Editor build:
**Succeeded**.

## 4. Honest limitations / notes

* **Night grass reads dark green, not blue**: the meadow is saturated green foliage; under the blue moon (0.42, 0.60, 1.0)
  it becomes a dim green-blue (brightest 10 % RGB ≈ (20, 32, 18)), while sky/rock/clouds read blue-grey. The 9500 K night
  white balance + blue split-tone push the whole frame cooler, but green albedo stays green-dominant. Raising the blue of
  `MoonColor` further (e.g. (0.34, 0.52, 1.0)) or lowering `NightColorSaturation` are the knobs.
* **Night is very dark**: mean luma 7.6 (6.9 % of noon) on the meadow, 3.2–3.5 % for sky/cloud framings; the lower part
  of the 6–14 % target. Deep-shadow pixels hit near-black (0–3) — silhouettes (trees, flowers, hand) are readable, but
  this is "almost pitch dark" by design. Raising the night EV band by ~0.3–0.4 EV (e.g. [9.9..10.5]) brightens it ~25–35 %.
* **Auto-exposure framing sensitivity in golden hour / sunset**: shots aimed into the bright western sky at 18:00 come out
  dark (luma 34–38) because the histogram meter is dominated by the sky/sun; the land on the opposite side is lit
  normally. This is a histogram auto-exposure trait, not a light-level bug; a cap on the golden-hour max EV or a longer
  settle would even it out.
* **Stars are visible but modest** (~250–300 px above 60 luma in the star view; no prominent Milky Way). `Exo.Sky.StarIntensity`
  (38) can be raised ~1.5–2×. The night sky is nearly black (faint navy (0.9,1.0,2.0) in the brightest 10 %); the
  atmosphere moon at 150 lux is kept only for this hint of navy and a tiny ambient tint.
* **Moon disc is a plain limb-darkened pale disc** (no crater texture; the textured variant rendered black earlier).
  At the calibrated 110 emissive it reads as a soft grey-white disc (max ~ (221,227,236)) rather than a glaring moon.
* **Vantage**: the QA teleport lands on the natural spawn meadow (trees/grass/flower shadows) instead of a hilltop, so
  the old hill panoramas (`stage55_sky_noon.png` etc.) now show the meadow; the far horizon is mostly hidden by trees in
  these frames — the far-terrain haze tint hook is implemented and logged (`farBright`), but its visual effect is not
  measured in a dedicated far-horizon shot this round.
* **Indoor/shaded structures**: block/construction materials are DefaultLit (lit by sun/moon + faint skylight), but no
  screenshot with a player-built structure was captured in this pass (QA runs at spawn); a shadowed block face receives
  only the 0.38 skylight + GI bounce by day and the moon key + 0.06 skylight at night.
* Cloud lighting is the engine's physical sun/moon/sky-light response (no separate night dimmer): night clouds are
  near-black/dark navy silhouettes (view luma 3.5).
* Water surface/reflections and fog/mist were not separately measured; they use the same lights/skylight.
* Replication and the `/time` command path were not re-exercised on two processes; `ExoSky::SelfTests` still pass.
* During this round the Editor build was blocked for ~15 minutes by another agent's in-flight
  `Construction/ExoVehicleTypes.h` / `ExoVehiclePhysics.cpp`; the final full build Succeeded once those files compiled.
