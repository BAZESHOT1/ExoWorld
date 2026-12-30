# Stage 6.0 WATER-FX — lake mist rework + removal of the black cloud around structures in water

Owner: Agent **WATER-FX**. Scope: `Water/ExoWaterAtmosphere.*`, new `Water/ExoWaterMist.*`, mist/spray parts of
`Scripts/water/build_water_assets.py`, `Content/Water/Mist/M_LakeMist.uasset`; minimal targeted fixes in
`Water/ExoWaterSimCore.h`, `Water/ExoWaterSimulation.cpp`, `Water/ExoWaterTypes.h`, `Water/ExoWaterRenderer.cpp`
(false waterfall classification around moving constructions), and the `ExoWaterMist::SelfTests` hook in
`Tests/ExoSelfTestCommandlet.cpp`.

## 1. Root causes found

### 1.1 Huge dark cloud around a floating construction / vehicle in water

Two things combined:

1. **False waterfalls in the simulation around moving structures.**
   Constructions (including vehicles / rafts — `UExoConstructionSubsystem::TickDynamics` calls
   `NotifyWaterConstructionChanged` every 25 cm of travel for dynamic/floating structures) stamp their solid blocks into
   the water grid as `CF_ConSolid` cells (cell holds no water). When the structure moves away, `SetCellConMask` reopens
   those cells empty (`!bNowSolid && bWasSolid`). Neighbouring lake water then rushes into the freshly emptied cells:
   vertical down-spill (`D -> R` with the cell below `R` still air/empty) and lateral spill
   (`|Dh| > WaterfallLateralHeadCm && RecvVolBefore < 0.05 * cell`) both executed the *waterfall classification* block in
   `FSimulation::ProcessExchange` (`ExoWaterSimCore.h` ~L2040): `CF_WaterfallNext` was set on the donor (a normal lake
   column next to the structure) and the receiver, plus `AerationNext = PlungeAeration (1.0)` and `ImpactNext = v = sqrt(2 g dh)`.
   The same happened for columns adjacent to the dry hole left by the structure.
2. **The renderer + atmosphere turned those flags into giant mist plumes.**
   `AExoWaterWorldActor::RebuildChunk` emits a waterfall drop face for every `bWaterfall` column whose wet neighbour is
   > 45 cm lower or dry (`ShouldEmitDrop`; the dry hole under/next to a floating structure satisfies
   `A.DepthCm > 15`), and for every drop >= `MistDropCm` (150 cm) it records an `FExoWaterfallMarker`
   (`Drop` = 280..700 cm into air, `Strength = clamp(Drop/400)` -> ~1.0). Stage 5.9 `AExoWaterAtmosphere::CollectTargets`
   (enabled by `Exo.Water.Falls` AUTO = on at Medium+) merges all markers within 4.5 m into **one huge
   `AExoWaterMistPuff` plume** (radii up to 950 x 560 x 560 cm -> ~19 m across, i.e. ~3x the structure) and spawns it
   right on the structure. Rapid/churn `FExoSplashMarker`s / chute strips on the same disturbed columns additionally fed
   `M_Spray` droplets.
3. **Why the plume read as black.**
   `M_MistSoft` is unlit + translucent with a FIXED emissive: `MistColor (0.79,0.81,0.83) * Brightness 2.0` clamped by
   `MinEmissive = 1.25` linear. Against the HDR sky / sunlit lake (auto exposure driven by the bright scene, water/sky well
   above 2-4 linear after exposure) a ~1.25-1.58 linear grey veil blended with up to 0.40 opacity is **darker than the
   scene behind it** -> at day it reads as a dark grey / black translucent cloud. Nothing in the material followed the
   time of day.

### 1.2 Flat dark film over lakes

The Stage 5.3 lake mist was **one giant ellipsoid per lake** (`CollectTargets`: `HorizR = lakeRadius * 0.95`,
`VertR = 140..260 cm`, one target per lake, three stacked `SM_MistPuff` ellipsoids at `AExoWaterMistPuff`) with the same
`M_MistSoft` fixed-emissive material. That is literally a flat, lake-sized sheet; with the fixed low emissive it is
darker than the bright lake/sky and looks like a flat black film. It also inherited `use_translucency_vertex_fog = True`
on `M_MistSoft`, so height fog further tinted it. (Verified the live assets headless: `M_MistSoft` has
`MinEmissive 1.25 / Brightness 2.0 / MaxOpacity 0.40`; `M_Spray` is unlit near-white `Brightness 1.7 / MinEmissive 0.75`
and was not the cause.)

## 2. What changed

### 2.1 No more false waterfalls / plumes around structures in water

* `Water/ExoWaterSimCore.h`
  * New cell flag `CF_ConRefill = 1u << 12`: set in `SetCellConMask` when a `CF_ConSolid` cell is reopened; cleared when
    the cell becomes solid again, when it fills (`Volume >= CellVolumeCm3 - 0.5`, in `UpdateFlowFields`) or when its
    column settles (`SleepColumn`).
  * `ProcessExchange` waterfall classification is skipped while the receiver has `CF_ConRefill`
    (`Dv >= WaterfallMinFluxCm3 && !(R.Flags & CF_ConRefill)`): no `CF_Waterfall`, no plunge `Aeration` (1.0), no
    `ImpactSpeed` spike from construction refill. Real waterfalls / rapids elsewhere are untouched (their receivers
    are normal cells).
  * `IWaterHost::QueryConstructionMask/SetCellConMask` mass ledger untouched (water displaced by the solid is still
    booked exactly as before).
* `Water/ExoWaterTypes.h` + `Water/ExoWaterSimulation.cpp`: `FExoWaterCellView::bDisturbed = (Flags & CF_ConRefill) != 0`
  exported by `GetCellView` and `CollectCellsInBox`.
* `Water/ExoWaterRenderer.cpp`: `FColInfo::bDisturbed` read from the cell view and folded into the chunk input hash
  (bit `0x200`); disturbed columns are skipped by `ShouldEmitDrop` (no drop faces / `FExoWaterfallMarker`), lip foam,
  chute strips and rapid splash markers (`FExoSplashMarker`). Result: no waterfall mist plume, no spray and no chute
  sheet around a moving/floating construction.
* `Water/ExoWaterAtmosphere.cpp`: the own backend no longer creates lake ellipsoid targets at all (lake targets remain
  only for the legacy `Exo.Water.MistMode 2` BP_FogArea pack). Waterfall plumes now get the HDR-bright time-of-day look
  (see 2.3), so real waterfall mist is light white / warm / blue-grey, never dark.

### 2.2 New volumetric lake mist (`ExoWaterMist.*` + ISM pool + `M_LakeMist`)

* `Water/ExoWaterMist.h/.cpp` (new, pure helpers + self-tests):
  * `ComputeLook(SunElevationDeg, NightAmt01, BrightnessScale, OpacityScale)` -> HDR-bright unlit look:
    day `MistColor (0.90,0.94,0.99) * Brightness 2.9`, `MinEmissive 1.5`; golden hour (~2 deg sun) warm
    `(1.00,0.84,0.66) * ~3.0`, floor 1.38; deep night blue-grey `(0.38,0.52,0.86) * 0.58` with tinted emissive floor
    0.32 (never black, clearly dimmer than day). `MaxOpacity 0.30 * opacity scale`.
  * `ComputePlacement(seed, cellX, cellY, step, surfZ, ...)`: deterministic hashed placement inside a lake
    grid cell: sizes 3-8 m across, vertical half height 38..104 cm, body clamped to span roughly 0.2 .. 2.45 m above the
    water surface (smaller / lower / lighter near the shore via `Depth01`, taller / fuller / denser over deep water),
    slow bounded orbital drift (a few m/min) + vertical bob + slow yaw.
  * `ResolveBudget`, `ResolveEnabled`, `Hash01`.
* `Water/ExoWaterAtmosphere.h/.cpp`:
  * New pooled `UInstancedStaticMeshComponent LakeMistISM` (1 draw call, mesh `/Game/Water/Mist/SM_MistPuff`, new
    material `/Game/Water/Mist/M_LakeMist`, max 64 instances, `PerInstanceCustomData[0]` = per-puff opacity, allocated once
    in `BeginPlay`, no per-frame allocations).
  * Scan at ~2.8 Hz (`RefreshLakeMist`): grid of `LakeMistStepCm = clamp(Range/9, 320..760)` around the camera, up to
    384 candidates (member array, reserved once); `UExoWaterSubsystem::GetColumnSurface` must return finite
    `BodyType == Lake` and speed < 30 cm/s (no land, rivers, waterfalls); `QueryWaterAt(surface - 25)` gives column
    depth: depth < 14 cm skipped (puddles / shoreline rim), `Depth01 = clamp((depth-14)/170)`. Nearest cells with hash
    jitter are picked up to the budget; existing puffs on the same cell are kept (no popping), a stolen slot restarts
    its fade-in; distance fade over the outer 32 % of the range.
  * Every tick (~30 Hz): active puffs get transform from `ComputePlacement` (drift / bob / yaw / slow breathing pulse),
    alpha fades in 1.4 s (`FInterpConstantTo`); hidden slots collapse to scale 0.0001; ISM visibility toggles only
    when the active count crosses 0.
  * Look + wind update at ~3 Hz (`UpdateLakeMistLook`, also called from the 4 Hz `UpdateAtmosphere` so waterfall plumes
    are covered even when lake mist is off): reads `AExoWorldEnvironment::GetSunElevationDegrees()` /
    `GetNightAmount01()` (no edits to the environment), pushes `MistColor / Brightness / MinEmissive / MaxOpacity /
    Alpha (density) / WindDir` to the single `M_LakeMist` MID and the same look to all active waterfall
    `AExoWaterMistPuff` MIDs (`SetMistLook` on `AExoWaterMistPuff`, new). Wind drift UV comes from
    `UExoWindSubsystem` direction.
  * `ExoWaterAtmosphereStats` logs a new line:
    `lakeMist active=<n>/<budget> pool=<n> (Exo.Water.LakeMist=… LakeMistBudget=… LakeMistDensity=… LakeMistBrightness=… LakeMistRange=…)`.
* `Scripts/water/build_water_assets.py`: new `build_lake_mist_material()` -> `/Game/Water/Mist/M_LakeMist`
  (Unlit, Translucent, TwoSided, `use_translucency_vertex_fog = False`, `used_with_static_mesh` +
  `used_with_instanced_static_meshes`): two world-space UV layers on `T_MistNoise` (horizontal cloud drifting with
  `WindDir` + vertical billow layer scrolling the other way), soft radial limb `|dot(N,V)|^SoftPower`, noise breakup
  `0.30 + 0.95*smoothstep(0.16,0.82,c)`, `DepthFade` (90 cm soft particle vs opaque geometry), near-camera fade
  (140..520 cm), far fade (4200..6500 cm), per-instance `PerInstanceCustomData(0)` opacity, hard `MaxOpacity` cap,
  HDR emissive `MistColor * Brightness` with tinted `MinEmissive` floor. Compile stats: **VI 147 / PI 208 / samplers 3 /
  pixel samples 6, 0 errors**.
  Rebuilt assets: `Content/Water/Mist/M_LakeMist.uasset` (new); `M_ExoWater`, `MI_Water_*`, `M_Spray` were rebuilt by
  the same idempotent script with identical results (`M_ExoWater` VI 387 / PI 1678 / samplers 11; `M_Spray`
  VI 337 / PI 196; 0 errors). `M_MistSoft`, `SM_MistPuff`, `T_MistNoise` untouched.

### 2.3 Waterfall plumes

* `AExoWaterMistPuff::SetMistLook(...)`: pushes `MistColor / Brightness / MinEmissive / MaxOpacity` to its 3 MIDs.
  Look = `ComputeLook(...)` with brightness x0.92 and opacity cap `min(0.30*1.15*opacityScale, 0.38)`.
* Real waterfall plumes still work as before (same sizing/merging/caps), but are now HDR-bright white by day, warm at
  golden hour and readable blue-grey at night instead of fixed 1.25-1.58 linear.
* `CollectTargets` no longer builds own-backend lake ellipsoid targets; lake `FExoWaterMistTarget`s are only created for
  the legacy pack (`bForPack`, `Exo.Water.MistMode 2`). `MistRivers` / `MistFalls` / `MistMode 2` legacy paths are
  untouched.

## 3. Cvars (new / changed)

| Cvar | Default | AUTO by `Exo.Water.Quality` (Low / Medium / High / Ultra) | Meaning |
|---|---|---|---|
| `Exo.Water.LakeMist` (**new**, int) | -1 | off / on / on / on | Volumetric lake mist puffs. 0 = off, 1 = on, -1 = AUTO. Also gated by master `Exo.Water.Mist` (UI WaterMist toggle) and `Exo.Water.MistMode` != 0. |
| `Exo.Water.LakeMistBudget` (**new**, int) | -1 | 0 / 20 / 36 / 56 | Max live lake puffs (pooled ISM, 1 draw call; clamped 0..64). |
| `Exo.Water.LakeMistDensity` (**new**, float) | 1.0 | — | Opacity / density multiplier (clamped 0..3; 0 = invisible). |
| `Exo.Water.LakeMistBrightness` (**new**, float) | 1.0 | — | Multiplier on the time-of-day HDR brightness (clamped 0.2..3). |
| `Exo.Water.LakeMistRange` (**new**, float) | 5500 | — | Draw / scan radius around the camera in cm (clamped 1500..15000; default 55 m). |
| `Exo.Water.Mist*`, `Exo.Water.Falls`, `Exo.Water.Spray*`, `Exo.Water.MistBudget` | unchanged | — | Existing semantics kept; `Exo.Water.Mist 0` turns both lake mist and old mist pool off. |

## 4. Asset regeneration

```powershell
powershell -ExecutionPolicy Bypass -File Scripts\water\run_water_assets.ps1
#   or: powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\water\build_water_assets.py -LogName build_water
```
Result: `EXIT=0`, `errors=0 warnings=0`, `M_LakeMist` compile 0 errors (147 / 208 / 3 samplers / 6 samples);
`M_ExoWater` rebuild 0 errors (387 / 1678 / 11); `M_Spray` rebuild 0 errors (337 / 196); 3 MIs rebuilt.
Reports: `SourceArt/Water/build_report.json` (`lake_mist_material` block), `Saved/water_tools/build_report.json`.

## 5. Verification (final)

* **Editor build** (`Scripts\build.ps1 -Target Editor`, `UnrealEditor Win64 Development`): **Result: Succeeded**
  (`Binaries\Win64\UnrealEditor-ExoWorld.dll` rebuilt 13:16:20, newer than all edited water/mist sources; only
  `Character\ExoCharacterVisuals.cpp` truncation warnings from another agent; two intermediate retries failed on
  unrelated in-flight edits in `Construction\ExoStructureActor.cpp` / `ExoConstructionSubsystem.cpp` by concurrent
  Stage 6 agents and cleared once they finished; no errors or warnings in any WATER-FX file).
* **Headless `ExoSelfTest`** (first pass, `Saved\Logs\waterfx_selftest.log`): 971 checks, 9 failures outside WATER-FX
  (other agents' in-progress Construction/vehicle work; all 10 `Stage 6.0 lake mist` checks passed). After the
  live-QA visibility pass (§7) the same run reports **971 checks, 0 failures**.
* **Headless asset build** (`Scripts\water\run_water_assets.ps1`): `EXIT=0`, `errors=0 warnings=0`, `M_LakeMist`
  0 compile errors (147 / 208 / 3 samplers / 6 pixel samples), `M_ExoWater` 0 errors (387 / 1678 / 11),
  `M_Spray` 0 errors (337 / 196), 3 MIs rebuilt; report written to `SourceArt/Water/build_report.json`.
* No windowed game was launched (per constraints); live visuals are unverified (see §6).

## 6. Unverified in-engine / tuning guide (first pass — superseded by §7 values)

> Live QA (`Docs/STAGE_6_LIVE_QA.md` §2.5) confirmed: black cloud around a floating rover gone (`waterfalls=0`, clean)
> and no flat film — but the new lake mist was almost invisible on the day / morning / evening screenshots.
> The values below in §2-§6 are the first pass; **§7 lists the visibility pass that is now in the code/assets**.

* **Lake mist look** was not seen live. Knobs without rebuild: `Exo.Water.LakeMistBrightness 0.7..1.3` (day
  white-out vs too dim), `Exo.Water.LakeMistDensity 0.5..1.8` (opacity), `Exo.Water.LakeMistRange 3000..8000`,
  `Exo.Water.LakeMistBudget 0..64`, `Exo.Water.LakeMist 0/1`. If the day mist looks too bright / glowy lower
  `LakeMistBrightness` to 0.8; if night is too visible lower the `NightBright` constant in
  `ExoWaterMist.cpp::ComputeLook` (0.58 / floor 0.32); golden-hour warmth is `GoldCol (1.00,0.84,0.66)`.
* **Puff scale vs mesh**: `SM_MistPuff` radius is 50 cm; ISM scale = radii/50. If the puffs read too large / too
  "blobby", reduce `Wide` in `ComputePlacement` or raise `NoiseStrength`; if too sparse raise `LakeMistBudget`.
* **Noise texture**: `T_MistNoise` sampled twice per puff pixel (6 texture samples incl. depth fade) - ~208 pixel
  instructions, budget <= 56 instances, 1 draw call; estimated CPU cost of scan (<= 384 `GetColumnSurface` at 2.8 Hz)
  + <= 64 transform updates per tick is small (~0.05-0.15 ms game thread), GPU overdraw bounded by MaxOpacity 0.30;
  not profiled live.
* **Floating structures**: verify no mist cloud / spray / chute strip appears when a raft/vehicle moves through a lake
  (`ExoWaterRenderStats` should show `waterfalls=0 splash=0` on a calm lake; `ExoWaterAtmosphereStats` `falls=0`,
  `spray sources=0`). If a residual dark cloud appears, check `Exo.Water.Falls 0` to confirm it is a plume vs
  something else; `Exo.Water.Spray 0` for droplets. Real waterfalls / rapids keep their plumes and spray.
* **Legacy pack** `Exo.Water.MistMode 2` still uses the old flat lake ellipsoid + BP_FogArea pack (not touched; not
  default).
* **Toggling** `Exo.Water.Mist 0` or `ExoWaterQuality 0` hides the lake ISM pool immediately and clears slots.
* Height band of the new puffs: body sits ~0.0-0.4 m (bottom, dipping slightly into the water) up to ~2.0-2.5 m
  above the surface, denser/taller over deep water, smaller/lower near the shore.

## 7. Live-QA follow-up: visibility pass (lake mist was almost invisible on screenshots)

Live QA (`Docs/STAGE_6_LIVE_QA.md` §2.5) confirmed the black cloud around a floating rover is gone (clean lake,
`waterfalls=0`) and the flat film is gone, but the new lake mist barely read at 12:00 / 7:00 / 17:36 from the shore
(~10-20 m to the water). The first pass was too thin: `MaxOpacity 0.30`, `Density 1.0`, look brightness 2.9, clumps
3-8 m wide and <= 2.1 m tall, 20/36/56 puffs in a 55 m radius. A ~1.6-2.2x visibility pass was applied (same ISM,
1 draw call, 2.8 Hz scan, 3 Hz look update):

| Item | First pass | Now (live-QA follow-up) |
|---|---|---|
| `M_LakeMist` `MaxOpacity` | 0.30 | **0.50** (opacity scale 1.25 -> effective cap 0.50 via ComputeLook); `Density` 0.85 -> 0.95 |
| `M_LakeMist` `Brightness` / `MinEmissive` (defaults; C++ pushes look) | 2.9 / 1.5 | **3.15 / 1.65** day, golden 3.20 / 1.55, night 0.62 / **0.36** |
| `ComputeLook` `MaxOpacity` base | 0.30 * scale | **0.50** * scale (clamp 0.02..0.80) |
| `Exo.Water.LakeMistDensity` default | 1.0 | **1.25** |
| `Exo.Water.LakeMistRange` default | 5500 cm | **6500 cm** (candidate scan cap 384 -> 512, array reserved 512) |
| AUTO budget `Exo.Water.LakeMistBudget` (Low/Med/High/Ultra) | 0/20/36/56 | **0 / 28 / 48 / 64** |
| Clump size (half extents X/Y) | ~1.6-4.4 m | **~1.8-5.4 m** (clumps ~4-10 m across): `Wide = lerp(255,385)*lerp(0.72,1.10,Depth)`, X x0.95-1.40, Y x0.72-1.04 |
| Clump vertical half height | 38-104 cm | **50-150 cm** (`RadZ = lerp(64,122)*lerp(0.84,1.20,Depth)`, clamp 50..150) |
| Clump body height band | ~-8 .. 245 cm | **~-10 .. 300 cm** (top <= 300, bottom <= 150, cost: deeper/taller over deep water) |
| Opacity weights | PerClump 0.55-1.0, Depth 0.50-1.0 | PerClump 0.62-1.0, Depth 0.56-1.0 |
| Noise breakup / emissive modulation | 0.30+0.95*smoothstep(0.16,0.82); (0.86+0.20*brk)(0.86+0.14*rad) | **0.22+1.05*smoothstep(0.16,0.80)** (more wispy holes/clump contrast); (0.84+0.24*brk)(0.88+0.12*rad) |
| `SoftPower` / DepthFade / near fade / far fade | 1.35 / 90 cm / 140-520 / 4200-6500 | **1.25** / **110 cm** / **110-420 cm** / **6500-9000 cm** (CPU range fade at 6500 cm is the primary far fade) |
| Orbit drift radius | 34-92 * depth factor | 40-104 * depth factor (bounded, selftest <= 135) |

Note: `ComputeLook` multiplies `MaxOpacity` (0.50) by the density cvar (default 1.25) and clamps at 0.80, so the
material's hard cap stays 0.50 (passed as `MaxOpacity` param) while per-puff opacity = radial * breakup * Density *
DF * near/far * Alpha(1.25) * InstAlpha is capped at 0.50. Visual intent: brighter-than-scene white-blue mist in
day, warm at golden hour, readable blue-grey at night, clumps visible from the shore 15-40 m away, still soft
(no flat film, no black).

Self-test updates: day look requires brightness >= 2.6 / floor >= 1.4 / MaxOpacity >= 0.44; budget table updated to
24..32 / 40..56 / 56..64; height band check 110..320 cm top, -25..165 cm bottom, orbit <= 135; still 10 checks.

### Verification (follow-up)
* Assets: `Scripts\water\run_water_assets.ps1` -> EXIT=0, `errors=0 warnings=0`; `M_LakeMist` compile 0 errors
  (VI 147 / PI 208 / samplers 3 / pixel samples 6); `M_ExoWater` / `M_Spray` / 3 MIs rebuilt unchanged.
* Editor build (`Scripts\build.ps1 -Target Editor`): **Result: Succeeded** (106 s, 14 actions incl. link; no warnings
  from WATER-FX files).
* Headless `ExoSelfTest` (`Saved\Logs\waterfx_selftest.log`, after the build): **971 checks, 0 failures**;
  `Stage 6.0 lake mist` **10/10 PASS**.
* Still not verified live (windowed QA owned by integrator): whether 0.50 cap / 1.25 density / 28-64 puffs is the
  right level on screen; tune live with `Exo.Water.LakeMistDensity` (1.0 = first-pass opacity, 1.25 default, 1.6 =
  stronger), `Exo.Water.LakeMistBrightness` (0.8 for less day glow, 1.15 for more), `Exo.Water.LakeMistBudget`
  (e.g. `24` / `40` / `64`), `Exo.Water.LakeMistRange` (4500 = only near shore clumps, 8000 = wider veil),
  `Exo.Water.LakeMist 0` = off. Sizes/height band are constants in `ExoWaterMist.cpp::ComputePlacement` (`Wide`,
  `RadZ`, `DesiredH`); material opacity cap / noise contrast in `build_water_assets.py::build_lake_mist_material`
  (requires the headless asset rebuild after editing).
