# STAGE 5.3 — Fog follow-up: lakes-only light-grey mist (Agent FOG)

User report #1: «Почему-то над реками появился чёрный дым — исправь это, дым есть только над озёрами и он должен
быть серый, а не чёрный» — black smoke appeared over rivers; smoke exists only over lakes and must be grey, not black.

Scope (owned files only): `Source/ExoWorld/Water/ExoWaterAtmosphere.h/.cpp`, `Scripts/mist/*`,
`/Game/Water/Mist/{M_MistSoft,SM_MistPuff,T_MistNoise}` (rebuilt with `Scripts/mist/build_mist_assets.py`),
`SourceArt/Mist/*` reports, `Docs/Screenshots/stage53_fog_*`, this document. No git commit. No edits to
`ExoHydrology.*`, `ExoWaterSimulation.*`, `ExoRiverSources.*`, `ExoWaterRenderer.*`, Trees, Character, UI,
Construction or self-tests.

---

## 1. Root cause of the "black smoke" (with evidence)

### 1.1 What the material actually was (not a blown parameter / wrong name)

`Scripts/mist/inspect_mist_assets.py` → `Saved/mist_tools/mist_assets.txt` (stage-5.2 asset, 02:20):

* `M_MistSoft`: `MD_SURFACE`, **`BLEND_TRANSLUCENT`**, **`MSM_UNLIT`**, `two_sided = True`,
  `TLM_VOLUMETRIC_NON_DIRECTIONAL`, 0 compile errors.
* Scalar defaults: `Density 0.62`, `Brightness 1.15`, `SoftPower 2.2`, `NearFade 40/260 cm`, `DepthFade 140`,
  `NoiseStrength 0.62`; vector `MistColor = (0.58, 0.70, 0.82)` — **a dim cool blue-grey**.
* Emissive node: `Color * (Brightness * (0.64 + 0.40*Breakup) * (0.72 + 0.28*Radial))` → linear range
  ≈ (0.43, 0.48, 0.53) … (0.86, 1.04, 1.21); opacity `saturate(Radial * Breakup * Density * DF * NearFade * Alpha)`
  with **no cap**, 3 overlapping sub-puffs (`PuffAlphaMul 1.0/0.70/0.52`) × up to 12 tall river ellipsoids
  (884×~600×~400 cm, centre +0.72·V, top ≈ 6–8 m above the stream).
* `SM_MistPuff`: Nanite disabled, material slot `M_MistSoft`. `T_MistNoise`: linear RGBA 512².
* Runtime MID diagnostics (`fog_final_river.log`, stage 5.2):
  `PuffA ... visible=1 translucent=1 shadow=0 | MID Density=0.620 Alpha=0.164 Brightness=1.26 SoftPower=2.20
  Color=(0.62,0.74,0.86)` → parameters were wired correctly (param names match, MID overrides the material defaults);
  the problem is **the emissive is too dark relative to the HDR scene and the opacity stacking is uncapped**.

### 1.2 Runtime reproduction before the fix (`QA53FogPre`, `ExoWaterRiver`, current 04:11 DLL, `MistMode 1`)

`pre_river_90.png` (captured on the river bank, looking across the meadow; build menu was accidentally opened by
concurrent shared-desktop input, but the sky/trees above it are visible):

* The river mist appears as a **dark grey / black streaky bank across the bright sky** behind the trees
  (region x 360..760, y 300..430): **mean RGB (45, 58, 58), luma 55**, while the clear sky just above the same band
  is **(77, 104, 120), luma 99** and upper-left clear sky is **(114, 161, 197), luma 154**. So the mist layer
  **darkens the sky by ~45 %** instead of lightening it — exactly the user's "чёрный дым".
* Log: `backend=own-mist targets=12 (lakes=0 rivers=12 falls=0; riverSegments=36 riverSource=CollectRiversInBox)
  active=12 spawnedTotal=12` with slot scales `scale3d=(884, 461..630, 260..371)`.

Why it looks black (mechanism):
1. **Unlit emissive is a fixed linear grey (~0.5–1.0)**, while sunlit sky, foam and water in HDR are much brighter
   (several linear units, tonemapped near white). Overlaying a 50–70 % opaque layer of *darker than scene* grey at
   grazing angles over the sky/bright water replaces bright pixels with mid/dark grey → reads as dark smoke. In
   shadowed forest the same layer reads light, hence the river canyon (bright sky above, dark trees below) showed
   dark bands across the sky.
2. **Uncapped stacked opacity**: `Density 0.62` × 3 sub-puffs × overlapping 13 m-spaced huge ellipsoids → combined
   alpha often 0.6–0.8, so the smoke hides what is behind instead of being a soft veil.
3. **Rivers had 12 huge ellipsoids (17.7 m long, 6–8 m tall) hugging the camera** along the channel; at grazing view
   angles the ellipsoid silhouette + horizontal-biased noise produced streaky "smoke" shapes over the river.
4. The task itself was wrong for the user's expectation: the user wants mist **only over lakes**, not over rivers.

---

## 2. Changes

### 2.1 Rivers and waterfall wisps off by default (`ExoWaterAtmosphere.cpp/.h`)

| Change | Value |
|---|---|
| New cvar **`Exo.Water.MistRivers`** | default **0**. `CollectRiverTargets` / `ExoHydrology::CollectRiversInBox` / `SampleColumn` fallback are **not called at all** when 0 → zero river targets, zero river puffs. `1` re-enables the Stage 5.2 river buckets (13 m deterministic buckets, 80 m range, `RiverMist*` UPROPERTYs unchanged). |
| New cvar **`Exo.Water.MistFalls`** | default **0**. Waterfall wisp collection (`AExoWaterWorldActor::GetWaterfallMarkers`) is skipped when 0; `1` re-enables up to `MaxWaterfallWisps = 2`. |
| Target pool | **lakes only** by default: `MaxMistActors = 8`, `MaxLakePuffs = 8` (lakes fill the pool, nearest first, radius ≥ 7 m, 150 m search radius, 4 Hz); `LakeMistCoverage = 0.95` (was 0.85 — the lake veil now reaches close to the shore, so it is clearly visible from the bank and when standing in the shallows). |
| `Exo.Water.MistMode` | unchanged semantics: `0` off, `1` own soft mist (default), `2` legacy `/Game/FogArea` pack. `Exo.Water.Mist` master switch unchanged. |
| Stats | `ExoWaterAtmosphereStats` keeps its format and now also prints `Exo.Water.MistRivers=%d Exo.Water.MistFalls=%d`; with defaults at a river it reports `[lakes=0 rivers=0 falls=0; riverSegments=0 riverSource=none] active=0`. Backend log line logs `MixRivers`/`MistFalls` state. |
| API | `EnsureForWorld/FindForWorld/UpdateAtmosphere/GetActiveMistCount/GetSlots/GetSpawnedTotal/Get...TargetCount` unchanged. |

When a user toggles `Exo.Water.MistRivers 1` at runtime, river targets appear on the next 4 Hz update; when set back
to 0, river slots fade out over `FadeSeconds = 2 s` and are released (lake slots are untouched).

### 2.2 Light-grey, opacity-capped lake mist (`Scripts/mist/build_mist_assets.py` + C++ defaults)

`M_MistSoft` rebuilt (UE 5.9 commandlet, **0 compile errors**, 337 VS / 226 PS instructions, 3 samplers,
`SourceArt/Mist/build_report.json`):

```
MistColor    = (0.79, 0.81, 0.83)  linear neutral light grey (was cool blue-grey 0.58/0.70/0.82)
Brightness   = 2.0                 (was 1.15; C++ MID passes MistBrightness 2.0 × Exo.Water.MistEmissive)
MinEmissive  = 1.25                hard floor: Emissive = max(Color*Brightness*(0.92+0.10*Breakup)*(0.92+0.08*Radial), 1.25)
                                   -> emissive is always ~1.3–1.7 linear light grey, no noise/limb value can darken it
MaxOpacity   = 0.40                hard cap: Opacity = min(saturate(Radial*Breakup*Density*DF*NearFade*Alpha), MaxOpacity)
Density      = 0.62                (same as Stage 5.2 final; effective alpha is bounded by MaxOpacity / reduced sub-puff weights)
Noise breakup= 0.42 + 0.68*smoothstep(0.20,0.86,c)  -> gentle 0.42..1.10 (was 0.30..1.14; fewer harsh holes)
DepthFade    = 140 cm, NearFade 40..260 cm, SoftPower 2.2, TwoSided, Unlit, Translucent (kept)
BaseColor fallback = max(Color*0.75, 0.5)
```

C++ (`AExoWaterMistPuff` / `AExoWaterAtmosphere`):
* defaults `MistDensity = 0.62`, `MistColor = (0.79, 0.81, 0.83)`, `MistBrightness = 2.0`, new `MistMaxOpacity = 0.40`
  (set on every MID as `MaxOpacity`; `MinEmissive` uses the material default 1.25); `LakeMistCoverage = 0.95`;
* sub-puff stacking reduced: `PuffAlphaMul = {1.0, 0.55, 0.40}`, `PuffDensityMul = {1.0, 0.80, 0.70}`
  (was 1.0/0.70/0.52 and 1.0/0.85/0.80) → one actor's 3 ellipsoids overlap to α ≈ 0.25–0.5, never an opaque blob;
* lake veil geometry kept from final 5.2 (`Horiz = 0.85·R`, `Vert = clamp(0.12·R, 140, 260)`, centre `SurfaceZ +
  0.50·Vert`, strength `clamp(R/3500, 0.45, 0.85) × edge fade`), slow wind drift (`MistDriftMaxCm 55`), 2 s alpha+scale
  fade, eased moves, two-sided + near-camera fade + DepthFade for any view direction / standing inside.
* diagnostics now also log `MaxOpacity` and `MinEmissive` of the MID.

Expected at lake radius 66 m: mist emissive ≈ (1.35–1.65, 1.39–1.69, 1.42–1.73) linear → ~light grey sRGB; opacity
per puff ≤ 0.40; single lake target → 1 actor × 3 puffs. Over dark forest it is clearly lighter; over bright water/sky
it stays light grey instead of darkening the scene.

---

## 3. QA (windowed 1920×1080 Medium, seed 12346, private slots, own-mist `MistMode 1`, final build: sources 10:46, DLL 11:00–11:05)

All captures are exact 1920×1080 client-area frames (`Scripts/mist/fog_capture.py`). Logs in
`%LOCALAPPDATA%\Temp\opencode\fog53_{river,lake,lake2,lake_off}.log`. The red `Video memory has been exhausted`
HUD line in the final screenshots comes from other agents' concurrent game windows on the shared RTX 2070 SUPER
(also present in `stage53_fog_lake_grey_off_ab.png` where our mist is off); not caused by the mist.

### 3.1 River (`ExoWaterRiver` → stream at `(-40700, 16300)`, walked to the bank, 4 yaw steps)

Log (`fog53_river.log`, after teleport and at the stats command):
```
ExoWaterAtmosphere: mist backend = own-mist (Exo.Water.Mist=1, Exo.Water.MistMode=1, MixRivers=0, MistFalls=0; own assets: mesh /Game/Water/Mist/SM_MistPuff, material /Game/Water/Mist/M_MistSoft; lakes-only unless MistRivers/MistFalls enabled).
ExoWaterAtmosphere: backend=own-mist targets=0 (lakes=0 rivers=0 falls=0; riverSegments=0 riverSource=none) active=0 spawnedTotal=0 update=0.820 ms.
ExoWaterAtmosphereStats: backend=own-mist mode=1 active=0 spawnedTotal=0 slots=8 targets=0 [lakes=0 rivers=0 falls=0; riverSegments=0 riverSource=none] update=0.658 ms (Exo.Water.Mist=1 Exo.Water.MistMode=1 Exo.Water.MistRivers=0 Exo.Water.MistFalls=0 radius=15000 cm).
```
**No mist actors exist (spawnedTotal = 0), no river targets are collected, `CollectRiversInBox` is not called.**

| Screenshot (`Docs/Screenshots/`) | View | Observation |
|---|---|---|
| `stage53_fog_river_clean_toward.png` | facing the stream across it (water in front, islands/meadow behind) | clean river water, sharp banks and trees, bright sky; **zero smoke/mist**, no dark band, no particles |
| `stage53_fog_river_clean_away.png` | turned away over the meadow/hill (stream at right edge) | clean meadow/forest/sky, no smoke/mist anywhere |

(Extra yaw views `r53_90.png`, `r53_270.png` in temp show the same: clear stream, no mist.)

### 3.2 Lake (`ExoWaterLake` → 66 m lagoon, shore `(-46766, 1373, 1783)`, lake centre `(-49483, -5935)`, surface 16.4 m)

Log (`fog53_lake2.log`, final build):
```
ExoWaterAtmosphere: backend=own-mist targets=1 (lakes=1 rivers=0 falls=0; riverSegments=0 riverSource=none) active=1 spawnedTotal=1 update=22.209 ms.   (first update: spawns/loads the single actor)
ExoWaterAtmosphere:   component 'PuffA' mesh=/Game/Water/Mist/SM_MistPuff ... visible=1 translucent=1 shadow=0 boundsOrigin=(-49487, -5965, 1766) extent=(5714, 5714, 230) mat=...MID_M_MistSoft_0 | MID Density=0.620 Alpha=0.111 Brightness=2.01 SoftPower=2.20 MaxOpacity=0.40 MinEmissive=1.25 Color=(0.79,0.81,0.83)
ExoWaterAtmosphereStats: backend=own-mist mode=1 active=1 spawnedTotal=1 slots=8 targets=1 [lakes=1 rivers=0 falls=0; riverSegments=0 riverSource=none] update=0.274 ms (Exo.Water.Mist=1 Exo.Water.MistMode=1 Exo.Water.MistRivers=0 Exo.Water.MistFalls=0 radius=15000 cm).
  slot 0: actor=ExoWaterMistPuff_0 kind=lake target=1 region=0 alpha=1.00 strength=0.85/0.85 loc=(-49483, -5935, 1773) scale3d=(6316, 6316, 260) cm
ExoWaterAtmosphere: backend=own-mist targets=1 (lakes=1 rivers=0 falls=0; ...) active=1 spawnedTotal=1 update=0.498 ms.
```
**`lakes=1 rivers=0 falls=0`, one actor with one lake target, 0.27–0.50 ms update** (vs 22 ms only on the first spawn frame).
`MistMode 0` control run (`fog53_lake_off.log`): `backend=off ... targets=0 [lakes=0 rivers=0 falls=0] update=0.004 ms`.

| Screenshot (`Docs/Screenshots/`) | View | Observation |
|---|---|---|
| `stage53_fog_lake_grey_toward.png` | from the shore facing the lake centre / far islands | soft **light-grey** mist veil lying over the lake, thickest over the far half between the islands; pale grey/white, no dark blobs, tree silhouettes and turquoise water stay visible through it |
| `stage53_fog_lake_grey_side.png` | 90° along the lake, hill on the right | light-grey mist band over the water at left/far side; hill and trees clean (no mist over land) |
| `stage53_fog_lake_grey_side2.png` | 270° other side | same light-grey veil over the water; nothing over dry land |
| `stage53_fog_lake_grey_away.png` | 180° facing the shore/land behind | no mist on land; only water at left, no artificial smoke covering the camera |
| `stage53_fog_lake_grey_inside.png` | walked 2.2 s forward into the shallows (camera inside the puff footprint) | soft light-grey veil near the horizon/far water; **no screen blackening**, no clipping, foreground water and hand render normally |
| `stage53_fog_lake_grey_off_ab.png` | same spawn/shore view with `Exo.Water.MistMode 0` (A/B reference) | identical scene without the mist veil: crisp teal far water and clean horizon |

Pixel check (same camera, mist ON = `l53b_0.png` vs OFF = `l53_off_0.png`; region over the far-water/horizon gap
x 925..1095, y 445..505, masked to bright scene pixels that are not tree silhouettes, n = 7544):

| | Mean RGB | Mean luma | Min luma | Pixels with luma < 40 |
|---|---|---:|---:|---:|
| Stage 5.2 pre-fix "black smoke" over sky (`pre_river_90.png`, unmasked region 360..760 × 300..430) | (45, 58, 58) | **55.2** (vs clear sky above 99.3) | — | dark band |
| Stage 5.3 mist ON (`l53b_0.png`, same bright region) | **(150, 177, 181)** | **171.4** | **63.5** | **0 / 7544 (0.0 %)** |
| Stage 5.3 mist OFF (`l53_off_0.png`, same pixels) | (194, 210, 213) | 207.0 | — | 0 |

So the remaining lake mist is a high-luminance light grey (luma ≈ 171 over the bright horizon, neutral R/G/B
150/177/181 — slightly cool grey), never black/dark: no mist pixel below luma 40, minimum 63.5. Over the whole
far-water strip with trees/islands included the mean is RGB (114, 135, 139), luma ≈ 131 — still light grey
(the Stage 5.2 black smoke was RGB (45, 58, 58), luma 55). `Exo.Water.MistRivers 1` / `Exo.Water.MistFalls 1` still
re-enable river / waterfall targets for debugging; defaults create none.

### 3.3 Self-test (plan §11)

`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`
on the final build (DLL 11:05, our sources unchanged since 10:46): **`=== Self-test finished: 425 checks, 0 failures ===`**, exit code 0
(`%LOCALAPPDATA%\Temp\opencode\fog53_selftest.log`).

---

## 4. Limitations / notes

* Final screenshots carry the transient `Video memory has been exhausted (...MB over budget)` HUD warning from 3–4
  concurrent QA game instances run by other agents on the shared GPU; it appears with mist off too and does not
  affect the rendered scene. Some captures also show a different hand-held tool (model owned by another agent).
* Lake mist is one large, low ellipsoid per lake (up to 8 lakes in the pool) with 3 overlapping sub-puffs; on very
  large lakes it covers the inner 95 % of the radius from the lake centre, so the near shoreline water can be clear
  while the far water carries the grey veil. That is intentional (soft veil, not a full-screen overlay).
* The mist is unlit light grey: against the very brightest horizon/sky it is slightly darker than the sky
  (luma 171 vs 207 in the sampled gap) but always light grey, never black/dark smoke; against dark forest/water it
  is clearly lighter. Fixed emissive keeps it stable across day time/exposure (no lighting dependency).
* River / waterfall mist code remains in the file but is dormant by default (`Exo.Water.MistRivers 0`,
  `Exo.Water.MistFalls 0`). Enabling `MistRivers 1` re-introduces the Stage 5.2 river ellipsoids (now with the
  light-grey capped material, not re-tuned for river aesthetics).
* Legacy `Exo.Water.MistMode 2` (`/Game/FogArea` pack) is unchanged and still lake-only by default; it keeps its own
  old tuning (`FogDataEmissive` 0.050,0.068,0.080) and is not recommended.
* Stage 5.2 `MaxMistActors` was 12; Stage 5.3 default is 8 (lakes only), `MaxLakePuffs = 8`, `LakeMistCoverage = 0.95`.
* `LLM/agent` build churn: full builds occasionally failed on other agents' in-flight files (Construction types,
  Character visuals, RiverSources tests); `ExoWaterAtmosphere.cpp` was verified to compile standalone via
  `Build.bat ... -SingleFile=...\ExoWaterAtmosphere.cpp`, and the final full build + link succeeded at 11:00.

