# Stage 5.9 WATER-VIS — water look, waves, waterfalls, chutes/rapids, spray & mist

Owner: Agent **WATER-VIS**. Scope: visual / material / render-geometry / FX part of the user request
(«поработай над внешним видом и эффектами волн, водопадов и скатов воды»). Simulation / physics / processing
speed is owned by **WATER-SIM** (`ExoWaterSimulation.*`, `ExoWaterSimCore.h`, `ExoWaterTypes.h`, `ExoHydrology.*`,
`ExoRiverSources.*`, `ExoWaterPhysics.*`) and was not touched here.

Files / assets changed (all owned by WATER-VIS):

| Path | What |
|---|---|
| `Source/ExoWorld/Water/ExoWaterRenderer.h` | Contract comment (UV3, curved drops, chutes, WaveEnergy), `FExoWaterfallMarker` + `Dir/WidthCm`, new `FExoSplashMarker`, stats `ChuteStrips/SplashMarkers`, `GetSplashMarkers()`, per-chunk `Splash`/`NumChuteStrips`. |
| `Source/ExoWorld/Water/ExoWaterRenderer.cpp` | New cvars `Exo.Water.WaveHeight`, `Exo.Water.WaterfallDetail`; WPO/subsurface/refraction MID params; UV3 attributes; segmented curved waterfall drops; sloped chute strips; rapid splash markers; input-hash covers detail + sim aeration/wave energy. |
| `Source/ExoWorld/Water/ExoWaterAtmosphere.h/.cpp` | Waterfall mist plumes scaled by drop strength & merged width (`Exo.Water.Falls`), pooled ISM spray droplets (`Exo.Water.Spray`, `SprayBudget`, `SprayRange`), `Exo.Water.MistBudget`, ~30 Hz tick with 4 Hz mist refresh, stats log. |
| `Scripts/water/build_water_assets.py` | `M_ExoWater` graph extended (WPO waves, WPO wave slope normals, subsurface, 3-stop depth colour, lapping shore foam, aeration whitewater, foam scatter, roughness variation, UV3 aeration/chute/wave energy); MIs updated; new `/Game/Water/Mist/M_Spray` material. |
| `Scripts/water/gen_water_textures.py` | `T_WaterFoam` regenerated: 3-scale foam web (11/23/47 cells) + denser bubbles + 3-family flow streaks with higher contrast. |
| `SourceArt/Water/T_WaterFoam.png`, `gen_report.json`, `build_report.json`, `.import_manifest.json` | Regenerated texture + reports. |
| `Content/Water/M_ExoWater.uasset`, `MI_Water_Lake/River/Waterfall.uasset`, `Textures/T_WaterFoam.uasset`, `Mist/M_Spray.uasset` | Rebuilt headless (Content/Water is tracked, not git-ignored). |
| `Docs/STAGE_5_9_WATER_VIS.md` | This report. |

---

## 1. Material graph (`/Game/Water/M_ExoWater`, rebuilt by `build_water_assets.py`)

Compiled stats before → after (UE `MaterialEditingLibrary.get_statistics`):
**vertex instructions 353 → 387, pixel instructions 1613 → 1678, samplers 11 → 11, pixel texture samples 9 → 9,
vertex texture samples 3 → 3.** No new scene-color / depth sample was added; the upgrade is arithmetic + one
extra vertex attribute (UV3) on the existing translucent DefaultLit surface (TLM_Surface, physical IOR refraction,
SSR on, two-sided).

Graph changes (all in `build_water_assets.py`, HLSL custom nodes):

1. **WPO surface waves (`HLSL_WPO` → `MP_WORLD_POSITION_OFFSET`)** — vertex shader, flat water only:
   `h = sin(p·d1·1.45 + t·0.95)·1.0 + sin(p·d2·2.35 + t·1.35 + 1.7)·0.55·WaveChop + sin(p·d3·3.90 + t·1.85 + 0.4)·0.28·WaveChop`,
   `p = UV0 = world XY metres`, output `Z = h · WaveAmpCm · flatMask · 0.55` (cm).
   World-space phase → **identical displacement on both sides of every chunk border** (no silhouette cracks).
   `flatMask = (1 − VCG) · saturate(1 − VCR·0.92) · lerp(0.35, 1, saturate(DepthM/0.65)) · lerp(0.35, 1, UV3.y)`:
   zero on drop faces/chutes (`VCG = 1`), fades to 0 at the shoreline/shallow shelf (`VCR = ShallowFoam`), fades with
   depth, and scales with the WATER-SIM local wind-wave energy `WaveEnergy01` (`UV3.y`: calm lake 0.35×,
   windy lake 1×, rivers 0.35× baseline). `WaveAmpCm = 10 × Exo.Water.WaveHeight` → adaptive wave amplitude.
2. **WPO slope in the lit normal (`HLSL_WAVE_NORMAL`)** — analytic gradient of the same 3-sine field evaluated at the
   pixel world position (`WPos.xy·0.01`), masked identically, added to the flat-water normal (`WaveN`, scaled by
   `WpoNormal`) so sun glints / Fresnel track the moved vertices.
3. **Depth / absorption colour (`HLSL_COLOR`)** — 3-stop ramp `TintShallow (turquoise) → TintMid (teal) → TintDeep
   (deep blue)` driven by `min(DepthM, RealDepth)` optical depth; cloud variation; shallow caustic shimmer; aerated
   pale-teal lift on chutes/falls; foam white. New `TintMid` vector per MI (Lake teal, River green-teal, Waterfall
   pale).
4. **Subsurface scatter (`HLSL_SSS` → `MP_SUBSURFACE_COLOR`)** — TLM_Surface transmitted-light colour on wave crests
   (normal tilt) and foam, `SSSStrength` 0.30 Lake / 0.34 River / 0.22 Waterfall (×0.6 at Low), so back-lit crests
   glow slightly with the dynamic sun (no baked sky).
5. **Roughness variation (`HLSL_ROUGH`)** — clear-water roughness modulated 0.80..1.20× by the mid detail noise
   (`T_WaterDetail.G`) → sparkling glints instead of a uniform mirror; foam stays matte (`FoamRoughness`).
6. **Foam (`HLSL_FOAM`)** — (a) shoreline ring now **laps** (`lap = 0.74 + 0.34·sin(Time·1.9 + UV0.x·1.15 + UV0.y·0.85)`
   animates the band width); (b) shallow/rim + lip foam unchanged; (c) flow streaks from speed; (d) **rapids /
   chutes**: `UV3.x` aeration drives churned whitewater (`rapidFoam`, masked out on falls); (e) **waterfall / chute
   whitewater**: stronger, brighter toward the base via `VCA` and `Chute = UV3.y·VCG`, scrolling down via the
   existing waterfall UV builders (`HLSL_UV_W0/W1/F/FF` unchanged; chute strips use the same UV0 = (across m,
   −Z/100 + 0.9·t) semantics so streaks run downhill).
7. **Emissive (`HLSL_EMISSIVE`)** — unchanged tiny sparkle sheen + a very small linear foam/whitewater scatter lift
   (`wf·Foam·0.045 + Foam²·0.02`) so shaded falls stay bright without blooming. `FoamEmissive` remains 0 by default.
8. **Refraction (`HLSL_REFRA`)** — physical IOR, faded out at the waterline (`RefractionDepthFade`), **Medium+ only**:
   Low forces `RefractionStrength = 1.0` (no bend); Medium 1.33, High 1.35, Ultra 1.38; `Exo.Water.Refraction 0`
   forces 1.0. Same single refraction scene sample as before.
9. New master scalars: `WaveAmpCm`, `WaveChop`, `WaveSpeedW`, `WpoNormal`, `SSSStrength`; new vector `TintMid`.
   All 3 MIs rebuilt with the new params (35 scalars, 3 vectors each). New param names set live by the renderer
   MIDs in `ApplyQualityToMaterials()`.

**Textures** (`gen_water_textures.py`, CC0 procedural, deterministic seed unchanged for the other maps):
- `T_WaterFoam.png` (1024 RGBA, re-imported, md5 changed): R = 3-scale periodic Worley foam web (11/23/47 cells) +
  sparse bubble dots; G = 3-family flow streaks (broad/medium/fine, rank-equalised, higher contrast) for crisper
  whitewater streaks; B = cloud breakup; A = caustic wisps (unchanged).
- `T_WaterNormal_A/B`, `T_WaterDetail` unchanged source (reused by manifest), still imported in `/Game/Water/Textures`.

**`/Game/Water/Mist/M_Spray` (new, `build_spray_material`)** — Unlit, Translucent, TwoSided, used with static and
instanced static meshes; limb-soft `pow(|dot(N,V)|, 1.5)` droplet with near-camera fade, `DepthFade` (25 cm),
hard `MaxOpacity` 0.55, `SprayColor (0.90,0.94,0.97) × Brightness 1.7`, `MinEmissive 0.75` (never dark).
Compiled: 0 errors; VI 337, PI 196, samplers 2. Used by the ISM spray pool.

## 2. Mesh / vertex contract updates (`ExoWaterRenderer.*`)

Existing contract preserved (UV0/UV1/UV2, VertexColor R/G/B/A, Normals, Tangents, 0.5 m indexed sub-grid, two
smoothing passes, shoreline snapping, one section per chunk for flats). Additions:

* **UV3 = (Aeration01, Chute01 | WaveEnergy01)**
  * `Aeration01`: whitewater / air entrainment. Flat quads: `max((speed−90)/130 · saturate(0.28 + slope·1.6),
    sim cell Aeration01)` (WATER-SIM Stage 5.9 field). Drop faces / chute strips: `0.42 → 1.0` lip → base.
  * `UV3.y`: **Chute01** = 1 on drop faces / chute strips (VCG = 1); **WaveEnergy01** = smoothed WATER-SIM cell
    `WaveEnergy01` on flat quads (VCG = 0). The material masks UV3.y by VCG (`chute = UV3.y · wf`).
* **FExoWaterfallMarker** adds `Dir` (horizontal plunge/drift direction) and `WidthCm` (100 cm edge + widening);
  **FExoSplashMarker** { Location, Flow, SpeedCmS, RadiusCm, Strength, Kind (0 rapid churn / 1 chute plunge) }.
* **Waterfall drop faces (Section 2)** — now subdivided curved cascades: `Segs = clamp(ceil(Drop / SegLen), 3..9)`
  (SegLen 115 / 80 / 58 cm for detail 1 / 2 / 3; detail 0 = 2-segment straight drops), rows drift outward along
  `normalize(0.70·Nface + 0.55·Flow)` by `DriftCm·t^1.55` (DriftCm = clamp(0.11·Drop, 16, 60) cm), widen
  `50 cm · (1 + 0.18·t)` (0.06 at Low), lip overlaps the top sheet by 6 cm; normal tilts outward/down toward the
  base; UV0 = (edge horizontal m, −Z/100) (contract unchanged), UV3 = (aeration 0.42..1, 0), VCA = t (0 lip → 1
  plunge → material plunge fade + foam brightness). Spilling into air (dry neighbour) the fall sheet extends
  280..700 cm (was 100..350 cm); wet neighbour drops stay capped at 450 cm but are now handled seamlessly in
  segments. Markers only for drops ≥ 150 cm.
* **Chute strips (Section 2, `WfDetail ≥ 1`)** — steep non-waterfall flowing edges (both wet, level drop
  40..700 cm, either side flowing body or speed > 55 cm/s) get a 4-segment curved sloped strip from the high
  column centre to the low column centre (10 verts / 8 tris), accelerating profile `Z = ZA − Drop·t^1.32 + Lift`
  (Lift 1.6..4.0 cm by direction to avoid z-fighting between overlapping strips), steep slope normal, UV0 =
  (across-flow metres, −Z/100 + 0.9·t), UV1 = flow dir, UV2 = (speed/200, 0.6·depth), UV3 = (0.5..1 aeration, 1),
  VertexColor = (1, 1, 1, t), tangent = across-flow. Capped at **128 strips per chunk** (largest drop × speed
  kept) so steep rapids cannot explode vertex counts. Chutes drop >= 90 cm emit one chute-plunge splash marker.
* **Rapid churn splash markers** — up to 6 per chunk (deterministic sparse hash of cell coords, speed ≥ 140 cm/s,
  churn ≥ 0.45) at flat surface height; consumed by spray.

## 3. Atmosphere / FX (`ExoWaterAtmosphere.*`)

* **Waterfall mist plumes** (existing pooled `AExoWaterMistPuff` / `M_MistSoft`): `CollectTargets` now merges all
  waterfall markers of one fall (4.5 m cluster) and sizes the plume from the merged **width** (`Σ WidthCm·0.8`,
  180..1100 cm) and **drop** (`max DropCm`): along-radius `clamp(0.85·W+150, 280, 950)`, across-radius
  `clamp(0.5·W+140, 220, 560)`, vertical radius `clamp(0.62·Drop+70, 220, 560)·(0.85+0.25·Strength)`, centre at
  the plunge base shifted downstream (`70 + 0.14·Drop` cm) and yawed along the drift direction; strength
  `lerp(0.62, 1.0, Strength)·lerp(0.75, 1.0, W/500)`. Enable/auto: `Exo.Water.Falls` (AUTO on for Medium+, cap 2 / 3 / 4
  plumes at Medium / High / Ultra; legacy `Exo.Water.MistFalls 1` still forces them on with the old cap 2). Plumes
  share the mist pool; lakes fill the remainder (up to `MaxLakePuffs`, 8). Still gated by `Exo.Water.Mist` /
  `MistMode`.
* **Spray droplets** — new pooled `UInstancedStaticMeshComponent` `SprayISM` on `AExoWaterAtmosphere` (engine
  `/Engine/BasicShapes/Sphere`, `M_Spray`, Nanite disabled, no collision/shadow/decals), **1 draw call** for all
  droplets, fixed `TArray<FExoSprayParticle>` (128 slots, reserved once, no per-frame allocation). Sources cached at
  4 Hz from `AExoWaterWorldActor::GetWaterfallMarkers()` (merged 3.5 m plunge lines, rates 20/s) and
  `GetSplashMarkers()` (chute plunge 20/s, rapid churn 5/s), range `Exo.Water.SprayRange` (2400 cm), max 64 sources
  near camera. Spawn rate capped at `1.5 × budget`/s, ≤ 3 spawns per tick, recycles the oldest slot.
  Motion: `Vel.Z += −620·dt`, mild wind drag toward `UExoWindSubsystem` wind, tapering scale `size·sin(π·age/life)`,
  velocity-aligned ellipsoid (`X = size·(1 + min(|v|·0.0035, 1.6))`), gravity + downstream/upward initial velocity
  (falls: 70..220 out, 150..380 up, life 0.65..1.30 s, size 5..12 cm; churn: 85..205 up, life 0.38..0.76 s, size
  3..7 cm). Deterministic xorshift RNG. Low quality (`budget 0`) never loads the spray assets.
* **Tick** — actor tick interval 0.25 s → 0.033 s (~30 Hz): mist pool/target scans still run at 4 Hz
  (`SprayMistAccumulator`), spray integrates + writes ISM transforms every tick. `EndPlay` hides and clears spray.
* **Diagnostics** — `ExoWaterAtmosphereStats` logs a second line: `spray active=/budget sources= spawnedTotal=`
  plus the new cvars; `ExoWaterRenderStats` adds `chutes= splash=` and `skips= uploads=`.

## 4. Cvars, defaults, quality mapping

AUTO values are resolved against the live `Exo.Water.Quality` (0 Low, 1 Medium, 2 High, 3 Ultra; set by the
quality presets / `ExoWaterQuality`). Explicit value ≥ 0 / > 0 always wins and takes effect live.

| Cvar | Default | Low | Medium | High | Ultra | Meaning |
|---|---|---|---|---|---|---|
| `Exo.Water.Quality` (existing) | 2 | 0 | 1 | 2 | 3 | Master water quality preset. |
| `Exo.Water.WaveHeight` (**new**, float) | -1 AUTO | 0.35 | 0.70 | 0.90 | 1.00 | WPO wave amplitude multiplier ×10 cm (3.5 / 7 / 9 / 10 cm peak); 0 = no WPO (normals still scroll). |
| `Exo.Water.WaterfallDetail` (**new**, int) | -1 AUTO | 0 | 1 | 2 | 3 | 0 = 2-segment straight drops, no chutes; 1 = 3+ segs (115 cm) + chutes; 2 = 6+ segs (80 cm); 3 = 8+ segs (58 cm), strongest curvature. Geometry → rebuilds dirty chunks. |
| `Exo.Water.Foam` (existing) | -1 | MI | MI | MI | MI | Override FoamStrength. |
| `Exo.Water.Refraction` (existing) | 1 | forced IOR 1.0 | 1.33 | 1.35 | 1.38 | 0 = no bending on all levels. |
| `Exo.Water.Quality` sparkle/normal multipliers | — | 0.2×/0.85× | 0.6×/0.95× | 1.0×/1.0× | 1.35×/1.1× | Unchanged. Second normal layer on Medium+. |
| `Exo.Water.Spray` (**new**, int) | -1 AUTO | 0 | 1 | 1 | 1 | 0 = off, 1 = on. |
| `Exo.Water.SprayBudget` (**new**, int) | -1 AUTO | 0 | 24 | 48 | 72 | Max live spray droplets (ISM instances, clamped 0..128). |
| `Exo.Water.SprayRange` (**new**, float) | 2400 | — | — | — | — | Spray/plume spawn radius around camera (cm, 600..8000). |
| `Exo.Water.Falls` (**new**, int) | -1 AUTO | 0 | 1 (cap 2) | 1 (cap 3) | 1 (cap 4) | Waterfall mist plumes; explicit 1..4 = plume cap; legacy `Exo.Water.MistFalls 1` forces on (cap 2). |
| `Exo.Water.MistBudget` (**new**, int) | -1 AUTO | 8 | 8 | 8 | 12 | Mist pool slots (clamped 1..16; replaces `MaxMistActors` sizing when > 0). |
| `Exo.Water.Mist` / `MistMode` / `MistRivers` / `MistFalls` / `MistRadius` / `MistDensity` / `MistEmissive` / `MistCoverage` | unchanged | — | — | — | — | Existing semantics kept. |
| `Exo.Water.UpdateHz`, `RenderRadius`, `Sections`, `Render`, `DebugFlat`, `Specular`, `Roughness`, `Opacity` | unchanged | — | — | — | — | Existing semantics kept. |

**Name collision note**: **`Exo.Water.Waves` is already taken by WATER-SIM** (int 0/1 wind-wave energy toggle in
`ExoWaterSimulation.cpp`; both files share a unity translation unit, so a second registration was impossible). The
visual WPO amplitude is therefore exposed as **`Exo.Water.WaveHeight`** (float multiplier, AUTO per quality above).
`Exo.Water.WaveHeightCm` / `WaveRippleCm` / `WaveWindSpeed` also belong to WATER-SIM.

## 5. Renderer integration with WATER-SIM Stage 5.9 fields (read-only)

`FExoWaterCellView::Aeration01` and `WaveEnergy01` are read in `RebuildChunk` (smoothing pass 3b, bilinear samples,
extrapolation) and quantized (16 levels) into the existing input hash, so a change in sim aeration or wind-wave
energy rebuilds the chunk; unchanged quantized inputs still skip generation (OPT-WORLD input hash preserved), and an
identical geometry still skips the GPU upload (`GeometryHash`). `Exo.Water.UpdateHz` semantics unchanged.
`WaveEnergy01` drives WPO amplitude (calm lake 0.35× … windy 1×) and `Aeration01` boosts rapid whitewater + feeds
the sim's own foam concept consistently.

## 6. Performance notes (estimates; no windowed profiling by WATER-VIS)

| Item | Before | After | Cost note |
|---|---|---|---|
| `M_ExoWater` vertex instr / pixel instr / samplers / pixel samples | 353 / 1613 / 11 / 9 | **387 / 1678 / 11 / 9** | +34 vertex (3 sines WPO), +65 pixel (wave slope sines, 3-stop colour, foam aeration), **same samplers and texture samples** → no extra scene-color/depth fetches; refraction unchanged; estimated **+0.05–0.15 ms** on Medium at 1080p (RTX 2070 SUPER), well inside the +0.3–0.5 ms target. |
| `M_Spray` | — | VI 337 / PI 196 / samplers 2 | Only on spray instances (Medium+). |
| Draw calls | ≤ 3 per chunk (lake/river flat section + waterfall section) | unchanged (chutes & drops share the waterfall section) | Spray adds **+1** ISM draw call only while spray is enabled and active (Medium+); mist unchanged. |
| Flat sheet geometry | 65×65 verts / 64×64×2 tris max per chunk | unchanged | Chutes add ≤ 128 strips × (10 v / 8 t) = ≤ 1280 v / 1024 t per steep chunk (less on typical terrain; 0 at Low). |
| Drop faces | 4 v / 2 t per face | Low 6 v / 4 t; Medium 8–20 v / 12–18 t; High/Ultra up to 20 v / 18 t per face | Only on `bWaterfall` columns with a drop > 45 cm. |
| CPU rebuild (`LastRebuildMs`) | baseline | +2 float smooth arrays, 3b extra adds, chute candidate scan over owned 32×32 columns (detail ≥ 1), capped strip emission | Estimated +10–25% on chunks with steep rapids, ~unchanged on lakes; input hash skip prevents rebuilds when quantized inputs are stable; `UpdateHz`/`MaxChunksPerUpdate`/4.5 ms budget unchanged. |
| Spray CPU | — | ≤ 128 `UpdateInstanceTransform` per 30 Hz tick + marker scan at 4 Hz | ~0.02–0.05 ms game thread at Medium budget 24, no per-frame allocation. |
| Mist CPU | pool 8, 4 Hz | pool 8 / 8 / 8 / 12, 4 Hz + merged plume sizing | negligible (same 4 Hz update). |
| Low preset | — | WPO 3.5 cm, 2-segment drops, no chutes, no spray, Mist 0, IOR 1.0, 1 chunk/update | cheapest path; spray assets not even loaded. |

## 7. Asset regeneration steps

```powershell
# 1. Textures (system Python + numpy/Pillow) -> SourceArt/Water/T_Water*.png + gen_report.json
python Scripts\water\gen_water_textures.py
# 2. Headless UE Python build of /Game/Water/M_ExoWater, 3 MIs, T_WaterFoam import, /Game/Water/Mist/M_Spray
powershell -ExecutionPolicy Bypass -File Scripts\water\run_water_assets.ps1
#    (serialised against UnrealEditor; or directly when no editor is running:)
powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\water\build_water_assets.py -LogName build_water
```

Idempotent: textures are re-imported only when the PNG md5 changes (manifest `.import_manifest.json`); materials
are rebuilt in place; `SourceArt/Water/build_report.json` + `Saved/water_tools/build_report.json` hold compile stats.

## 8. Verification (this session)

* `python Scripts\water\gen_water_textures.py`: OK (T_WaterFoam regenerated, seam metrics ~1.0–1.3× interior).
* Headless asset build (`run_ue_python.ps1 -Script Scripts/water/build_water_assets.py`): **EXIT=0**, `errors=0
  warnings=0`; `M_ExoWater` compile **0 errors** (VI 387 / PI 1678 / samplers 11 / samples 9); `M_Spray` compile
  **0 errors** (VI 337 / PI 196); 3 MIs rebuilt; T_WaterFoam re-imported 1024×1024.
* Editor build (`ExoWorldEditor Win64 Development`, Build.bat `-WaitMutex -FromMsBuild -NoHotReload`):
  **Succeeded** (`Result: Succeeded`, `UnrealEditor-ExoWorld.dll` rebuilt 02:11:20 with the new cvars
  `Exo.Water.WaveHeight / WaterfallDetail / SprayBudget / Falls / MistBudget` and `M_Spray` string present;
  `Module.ExoWorld.12` = `ExoWaterAtmosphere.cpp` compiled 02:08:56, `Module.ExoWorld.13` =
  `ExoWaterRenderer.cpp` (+ WATER-SIM's `ExoWaterSimulation.cpp`) compiled 02:11:19, no errors/warnings in the
  WATER-VIS files). Note: `ExoWaterRenderer.cpp` and `ExoWaterSimulation.cpp` share unity module 13; the only
  failures seen during intermediate retries came from WATER-SIM's in-progress `ExoWaterSimulation.cpp` / vehicle
  test edits and cleared once those agents finished their pass. UHT was regenerated after the header edits
  (`ExoWaterRenderer.generated.h` 02:08:37). `Exo.Water.Waves` collision with WATER-SIM was found during the
  first unity compile and resolved by renaming the visual cvar to `Exo.Water.WaveHeight` (see §4).
* Headless `ExoSelfTest` (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash
  -stdout`, after the successful build): **898 checks, 11 failures**. None of the failures are in WATER-VIS code
  (no selftests target renderer/atmosphere; no new selftests added — no new pure helpers):
  * WATER-SIM Stage 5.9 sim checks (still being iterated by WATER-SIM at the time of the run): `Stage 5.9 slope:
    sloped chute flows faster than flat pool`, `Stage 5.9 waterfall: water injected above the drop`, `Stage 5.9
    waves: shoreline depth fades amplitude` (these are analytic wave/sim checks in the simulation, not the
    material WPO waves), `Stage 5.9 dormant working set`, `Stage 5.2 rivers: suppressing the baseline source`.
  * VEH / physics checks (other agents): `Stage 5.6/5.8 vehicle: braking`, `Stage 5.9 vehicle reverse interlock`,
    `bumps`, `15 deg slope`, `vehicle water (sink)`, `vehicle water (ford + bank exit)`.
  * The commandlet loaded the rebuilt `UnrealEditor-ExoWorld.dll` and all water/world systems initialised without
    any crash or new error in `ExoWaterRenderer` / `ExoWaterAtmosphere` (their static cvar registrations load at
    module init).
* No windowed visual QA was run by WATER-VIS (QA editor/vehicle sessions owned by other agents; constraint).

## 9. Unverified runtime visuals & tuning guide (live cvars unless noted)

* **WPO waves / border continuity**: check lake & river chunk borders while moving (`Exo.Water.WaveHeight 0` vs
  AUTO vs `1.5`): displacement is world-space coherent and fades to 0 at shore/shallow and where `WaveEnergy01 = 0.35`
  (calm); if crests look too strong/weak on Medium tune `Exo.Water.WaveHeight 0.5..0.9`; `Exo.Water.WaveHeight 0`
  reverts to flat sheet with normal-map waves only.
* **Sun glints / Fresnel / subsurface**: check dawn/noon/dusk; if glints are too harsh lower `Roughness` override
  or `Exo.Water.Specular 0.30`; if back-lit crests glow too much, `Exo.Water.DebugFlat 1` diagnoses; SSS is baked
  per MI (`SSSStrength`) and scaled 0.6× at Low.
* **Depth colour**: `TintShallow/TintMid/TintDeep` are MI parameters (edit in `/Game/Water/MI_Water_*` or rebuild
  script); deep lake should read saturated blue/teal, shallow water clear turquoise; `AbsorptionDepth` per MI.
* **Shoreline lapping foam**: check wave band opens/closes over time; `Exo.Water.Foam 0` disables all foam,
  `ShoreFoamDepth`/`ShoreFoamStrength` per MI tune the band.
* **Rapids / chutes**: verify on steep river reaches (`ExoWaterRenderStats` → `chutes=`, `Exo.Water.WaterfallDetail
  0` disables chutes for A/B). Possible artifacts to inspect: overlap seams when two downhill edges of one steep
  cell both emit strips (Lift differs 1.6–4.0 cm by direction to avoid z-fighting; if a visible step/shimmer appears,
  raise `MinChuteDropCm` or disable chutes by `Exo.Water.WaterfallDetail 0`); the flat sheet remains underneath
  (two-layer overdraw on those cells only).
* **Waterfalls**: tall drops now curve outward and widen; check for corner slivers between adjacent drop faces of a
  wide fall (drift direction blends 0.70 face normal + 0.55 flow; widening 18%, lip overlap 6 cm). `Exo.Water.
  WaterfallDetail 0..3` to compare. Markers ≥ 150 cm.
* **Mist plumes & spray**: `Exo.Water.Falls 0/1`, `Exo.Water.Spray 0/1`, `Exo.Water.SprayBudget 0..128`,
  `Exo.Water.SprayRange`, `ExoWaterAtmosphereStats` (spray active/budget/sources/spawned). If spray looks like white
  dots / too bright: tune `Brightness`/`MaxOpacity` in `/Game/Water/Mist/M_Spray` (or `Exo.Water.Spray 0`); if
  droplets are too large, reduce `P.Size` range in `ExoWaterAtmosphere.cpp` (5..12 cm falls, 3..7 cm churn) — sizes
  are unverified in-engine because the engine sphere base radius is 50 cm and scaled droplet size is 3–12 cm radius
  equivalent (tune if they read too big/small). Plume lean downstream (`DirN`) and height (0.62×Drop+70 cm) are
  estimates tuned from typical drop heights (150–450 cm).
* **Spray overdraw**: 24 spheres (Medium) are tiny (≤ ~12 cm) so fill cost is negligible; on Ultra 72 instances ×
  engine sphere (~1k tris) ≈ tens of thousands of tiny translucent triangles in one draw call; if Ultra GPU spikes,
  lower `Exo.Water.SprayBudget 48`.
* **Quality switching** (`ExoWaterQuality 0..3`): geometry detail changes rebuild visible chunks via `MarkAllDirty`;
  material params apply immediately; `Exo.Water.MistBudget` resize fades slots out cleanly (`DestroySlotActor`).
* **Perf check**: `stat unit` / `stat gpu` at Medium on a river with rapids and a waterfall, compare
  `Exo.Water.WaveHeight 0` + `Exo.Water.WaterfallDetail 0` + `Exo.Water.Spray 0` + `Exo.Water.Falls 0` (all new
  visuals off) against defaults to measure the real delta; `ExoWaterRenderStats` for verts/tris/chutes/splash and
  `lastRebuild`.
