# Stage 5.8 POWER-GEN — realistic solar / wind generation + Hydro Generator

Agent POWER-GEN. Scope: `Construction/ExoPowerGen.h/.cpp` (new, pure math), `Construction/ExoPowerNetwork.h/.cpp`
(power tick + selftests), `Construction/ExoBlockRegistry.h/.cpp` (new block def + counts), `Construction/ExoConstructionTypes.h`
(`EExoBlockFamily::HydroTurbine` appended at the enum end, `FExoBlockDef::bBigGridOnly`), `Construction/ExoConstructionSubsystem.cpp`
(world samplers in `SimTick`, small-grid placement rejection), `Construction/ExoStructureActor.cpp` (one-line rotor family
enablement), `UI/ExoUIStyle.cpp` (`block_hydro` glyph), `UI/SExoBasePanel.cpp` + `UI/SExoControlPanel.cpp` (family labels),
`Tests/ExoSelfTestCommandlet.cpp` (counts + wind-formula expectations), `Scripts/construction/gen_power_assets.py` +
`import_power_assets.py`, `SourceArt/Construction/Generated/SM_Con_hydro_generator*.gltf`,
`Content/Construction/Meshes/SM_Con_hydro_generator*.uasset`.

## 1. Solar panels — old vs new

Old (Stage 5): `OutPowerW = PowerPeakW * max(0, dot(N, SunDir)) * Daylight` — cosine + a scalar daylight, no atmosphere,
no diffuse, no clouds. Clear noon with panel normal = sun = 500 W; at a 45° sun it gave 353.6 W; at dawn it was only scaled by
the daylight scalar.

New (pure function `ExoPowerGen::SolarFactor`, see `ExoPowerGen.h`):
```
N        = normalize(Structure.Rotation * LocalRot * Up)      (panel normal, world)
L        = normalize(SunDirWorld)                             (sun direction, towards the sun)
sinElev  = clamp(L.Z, 0, 1);  elev = asin(sinElev)
AM       = 1 / (sinElev + 0.50572 * (elevDeg + 6.07995)^-1.6364)        (Kasten-Young air mass, 1 at zenith)
Attn     = 0.7^(AM^0.678) / 0.7                                        (Meinel clear-sky direct transmittance, normalised to 1 at zenith)
Direct   = (1 - D) * max(0, N·L) * Attn * (1 - CloudAtten * Cloud)
Diffuse  = D * SkyView(N) * Attn * (1 + 0.25 * Cloud),   SkyView(N) = (1 + N.Z) / 2
Factor   = Daylight * (Direct + Diffuse) * SolarScale    (0 when L.Z <= 0: sun at/below horizon)
OutPowerW = PowerPeakW * Factor                          (gross; line loss 2 % applied once on delivery)
```
Defaults: `D = 0.12` (`Exo.Power.SolarDiffuse`), `CloudAtten = 0.75` (`Exo.Power.SolarCloudAtten`),
`Cloud = max(Env.CloudCover01, Exo.Power.CloudCover)`, `SolarScale = 1.0` (`Exo.Power.SolarScale`).
The model is normalised so that clear noon (N = L = Up, Daylight 1, cloud 0) returns exactly `PowerPeakW` (500 W), which keeps the
existing solar/battery/lights expectations (`ExoStructureLights` noon tests) valid.

Reference points (500 W panel, clear sky, Daylight 1):
- overhead sun, horizontal panel: 500 W
- sun 45° from vertical, horizontal panel: (0.88·cos45 + 0.12)·0.910 = 0.6755 → 338 W
- sun 45°, panel tilted 45° toward the sun: (0.88 + 0.12·0.854)·0.910 = 0.894 → 447 W (orientation matters: +32 %)
- low sun 17° elevation, horizontal vs tilted toward sun: 117 W vs 300 W
- dawn (14° elevation, Daylight 0.7): ~46 W; night (Daylight 0 or sun below horizon): 0 W
- vertical panel under zenith sun: direct 0, diffuse 0.12·0.5 = 0.06 → 30 W
- overcast (Cloud 1.0) at noon: 0.88·0.25 + 0.12·1.25 = 0.37 → 185 W
- panel rotated by `LocalRot` or `Structure.Rotation` follows the normal (tilted structures/panels track the sun better).

No cloud-cover value is exported by the sky rig; cloud cover is a cvar (`Exo.Power.CloudCover`, default 0 = clear) plus the
optional `FExoPowerEnv::CloudCover01` field (defaults 0).

## 2. Wind turbines — old vs new

Old: `Out = PowerPeakW * clamp((V-2.5)/8.5, 0, 1)^1.5 * clamp(1 + (HubZcm-200)/2000*0.45, 0.55, 1.75) * 0.98`, with `V`
used directly as the hub wind and an ad-hoc absolute-Z height factor (peaked at 1.75 around 42 m, gave 771 W > rated power).

New (`ExoPowerGen::WindShearFactor / WindPowerCurve / WindTurbineOutputW`):
```
h_ground = terrain height at the hub XY (Env.GroundZAt from UExoChunkSubsystem; fallback: structure OriginCm.Z)
h_hub    = HubWorldZ - h_ground                       (Hub = block cell corner + LocalRot * RotorOffsetCm)
shear    = clamp((h_hub / 10 m)^0.143, 0.55, 1.50)    (power law, h_ref = 10 m, alpha = 0.143)
v_hub    = v_ref * shear                              (v_ref = ExoWindSubsystem SpeedMetersPerSecond at 10 m)
cubic    = clamp((v_hub - 2.5) / (10.5 - 2.5), 0, 1)^3
Curve    = cubic * smoothstep(2.0, 3.0, v_hub) * (1 - smoothstep(22.0, 25.0, v_hub))
OutPowerW = PowerPeakW * Curve * (1 - LineLoss_rel) * WindScale      (net of line loss, delivered as-is)
```
Constants: cut-in 2.5 m/s, rated 10.5 m/s, cut-out 25 m/s (smooth ramps at both ends), `WindScale` 1.0
(`Exo.Power.WindScale`), alpha `Exo.Power.WindShearAlpha` (0.143). Reference: 450 W def, 441 W net at rated hub wind.
The old model's absolute-Z height factor (0.55..1.75) is gone; height only enters through the physically correct shear
of the hub wind, so output never exceeds the rated power.

Reference points (450 W def):
- 6 m/s at 10 m, hub 1.85 m: shear 0.786, v_hub 4.71 → 0.0212 → 9.3 W
- 6 m/s at 10 m, hub 42 m: shear 1.228, v_hub 7.37 → 0.225 → 99 W (> 10× the 1.85 m hub)
- 11 m/s at 10 m, hub 1.85 m: v_hub 8.65 → 0.458 → 202 W; 11 m/s at a 10 m hub: 441 W
- 13.85 m/s at 10 m, hub 1.85 m: v_hub 10.9 → 1.0 → 441 W
- v_hub ≤ 2.5 m/s → 0; v_hub ≥ 25 m/s → 0 (smooth drop 22→25)
The wind direction / rotor yaw is not modelled (turbines are assumed to face the wind).

## 3. Hydro Generator (`hydro_generator`, RU «Гидрогенератор», EN «Hydro Generator»)

Block def (`ExoBlockRegistry.cpp`):
- Family `EExoBlockFamily::HydroTurbine` (appended at the enum end), Category `Energy`, icon `block_hydro` (new vector glyph).
- **Big grid only**: `bBigGridOnly = true`, `IsAllowedOnGrid(Def, 1) == false`. `HandlePlaceBlock` and
  `AddBlockAuthoritative` reject placement on Small-grid structures/new Small-grid structures with a log message; the block has
  no Small-grid cost table (`CostSmall` empty). The build menu still lists it (the menu is grid-agnostic) — placement on small
  grid is rejected server-side.
- Size `SizeCellsBig = (5, 3, 3)` → 5 m along the flow axis (local **+X**, intake at −X, outlet at +X) × 3 m wide × 3 m tall
  (45 m³ bbox). Mesh authored 500×300×300 cm, pivot at the min corner, flow through a throat tube centred at (Y 150, Z 140).
- `PowerPeakW = 3000 W`, `bGeneratesPower = true`, functional, conductive, no storage/ports, no consumption.
- Mass 3200 kg, `BuoyancyVolumeCm3 = 2,400,000` (open-flow housing, 2.4 m³ < 3.2 m³ → **sinks**).
- Cost (Big, built from the blueprint like every block — blocks are constructed by cost, not by a machine recipe):
  `steel_plate ×6, motor ×2, metal_grid ×4, wire ×4, circuit ×2, fasteners ×8` (26 units).
- Rotor (runner): `RotorMeshPath = SM_Con_hydro_generator_rotor`, `RotorOffsetCm = (160, 150, 140)` (centre of the throat),
  `RotorAxis = +X`, `RotorMaxRadPerSec = 6.0` (scales with `OutPowerW / PowerPeakW` like the wind turbine; `ExoStructureActor`
  rotors now accept `HydroTurbine` too). The runner spins visibly through the open intake/outlet when generating.

Power model (`ExoPowerGen::HydroTurbineOutputW`, pure math; sampling in `ExoPower::SampleHydro`):
```
Requires: both faces wet (upstream & downstream columns) AND higher water surface >= block bottom + 0.5 m (intake submerged)
H  [m]  = |Z_sideA - Z_sideB| / 100                       (higher side is treated as upstream, so a reversed block also works)
P_head  = PowerPeakW * (H / RatedHead)^1.5                (orifice law P = eta*rho*g*Cd*A*sqrt(2g)*H^1.5, RatedHead = 4.0 m)
          -> implied runner nozzle area A = 0.0169 m² for 3000 W at 4 m (pico-hydro runner, not the full 3 m channel)
v  [m/s] = max current speed around the block / 100
A_kin   = 0.3 * WidthM(3 m) * min(1 m, depth below higher surface)     (0.9 m² at >= 1 m depth)
P_kin   = 0.25 * 0.5 * 1000 * A_kin * v^3
OutNetW = min(PowerPeakW, P_head + P_kin) * HydroScale * (1 - LineLoss)
```
Reference points (3000 W def, net = ×0.98):
- 1 m head, still water: 375 W → 367.5 W net
- 2 m head: 1060.7 W → 1039.4 W net
- 3 m head: 1948.6 W → 1909.6 W net
- 4 m head: rated 3000 W → 2940 W net; deeper head (8 m) clamps at 2940 W net
- swapped faces (higher water on +X): same output
- flat river, no head, 2 m/s current: 900 W kinetic; 3 m/s: 3037 W → clamped to 2940 W net
- still lake (same level, no current): 0 W; one dry side: 0 W; intake < 0.5 m submerged: 0 W; no water: 0 W.

Sampling (`SampleHydro`, called from `ExoPower::TickStructure` only for `HydroTurbine` blocks):
- world block centre = structure transform × (block cell local min corner + LocalRot × half size); flow axis = world-rotated
  local +X, width axis = local +Y, up = local +Z; block bottom Z = centre Z − oriented half extent along world Z.
- per side (±X face): 3 columns across the inner 70 % of the block width (fractions −0.35, 0, +0.35) at 60 cm outside the face;
  if fewer than 2 columns are wet, retry at 160 cm, then 260 cm (one sample is enough at the last ring). Median of the valid
  columns = side surface; `MaxFlowSpeedCmS` = strongest current among the accepted samples. The block body itself is never probed
  (it is solid to the water simulation).
- In game `Env.WaterColumnAt` wraps `UExoWaterSubsystem::GetColumnSurface` (live cells when the column is active, baseline
  hydrology otherwise: rivers, lakes, waterfall faces) — filled in `UExoConstructionSubsystem::SimTick`. `Env.GroundZAt`
  wraps `UExoChunkSubsystem::GetTerrainHeightCm` for wind hub-height shear.
- In pure-logic tests no samplers are installed → hydro produces 0 W unless the test supplies its own lambdas.
- Cost: 2 sides × up to 3 rings × 3 columns = at most 18 column queries per hydro block per power tick (10 Hz), only for
  hydro blocks.

## 4. Cvars (`ExoPowerGen.cpp`, `Exo.Power.*`)

| Cvar | Default | Meaning |
|---|---|---|
| `Exo.Power.SolarScale` | 1.0 | global solar output multiplier |
| `Exo.Power.SolarDiffuse` | 0.12 | diffuse sky fraction of clear-noon irradiance (0..0.5) |
| `Exo.Power.SolarCloudAtten` | 0.75 | direct-beam fraction removed at 100 % cloud cover |
| `Exo.Power.CloudCover` | 0.0 | global cloud cover 0..1 (0 = clear) |
| `Exo.Power.WindScale` | 1.0 | global wind turbine output multiplier |
| `Exo.Power.WindShearAlpha` | 0.143 | power-law shear exponent |
| `Exo.Power.HydroScale` | 1.0 | global hydro generator output multiplier |

## 5. Assets & scripts

- `Scripts/construction/gen_power_assets.py` → `SourceArt/Construction/Generated/SM_Con_hydro_generator.gltf`
  (5556 tris: skid, steel casing with open flow throat tube + intake/outlet flanges, intake trash rack −X, outlet guide vanes +X,
  roof generator house with cooling fins and orange status strip, junction box, ribs, hazard stripes; slots MetalDark, MetalPanel,
  MetalLight, DeviceMetal, MetalOrange, Rubber) and `SM_Con_hydro_generator_rotor.gltf` (1272 tris: hub, 4 blades, orange shroud
  ring; pivot at hub centre, axis +X), plus `manifest_power.json`.
- `Scripts/construction/import_power_assets.py` (headless `-run=pythonscript`) imports both meshes into
  `/Game/Construction/Meshes/SM_Con_hydro_generator` (box collision, Nanite off) and `..._rotor` (no collision, Nanite off),
  mapping slots to the existing `MI_Con_*` material instances; writes `SourceArt/Construction/power_import_report.json`.
  Both scripts are idempotent; the shared manifests are untouched.
- Existing wind turbine assets are unchanged (`SM_Con_wind_turbine` / `_rotor`).

## 6. Selftests

- `Stage 5 power` (`ExoPower::SelfTests`): 113 checks — 84 ExoPower (existing a–l updated for the new solar model: c2 45° = 338 W,
  c3/c7/c8 diffuse residuals; m1–m10 wind rewritten for cubic curve + shear + terrain-relative hub height; new n1–n5 solar
  physical model, o0–o8 hydro def + tick integration: 3 m head 1909.6 W net, battery 500 W charge cap, 1/3/4/8 m head curve,
  swapped faces, dry side, no sampler, rapid current, still lake, shallow intake, disabled, yaw 90° block, SampleHydro probe
  positions/median) + 29 `PowerGen` pure-math checks (solar air mass/attenuation/cosine/diffuse/cloud/dawn/overcast, wind curve
  cut-in/cubic/rated/cut-out/monotonic, shear, hub speed, output, hydro head curve/kinetic/nozzle area).
- `Stage 5 blocks`: 15 checks — 44 defs, 24 functional, Energy 7, `hydro_generator` contract (family/category/size/big-grid-only/
  cost/mass/buoyancy/rotor/mesh/icon), icon count 44, sinks.
- `ExoSelfTestCommandlet`: block registry 43→44, category table Energy 6→7 (+hydro_generator), physical defs 44 incl. hydro
  mass/buoyancy/big-grid-only/cost, wind-formula check rewritten for the Stage 5.8 model.
- Latest run: **791 checks, 6 failures** — all failures belong to other agents' in-flight work (5 `Stage 5.6/5.8 vehicle`
  braking/track/slope rows + 1 `Cine: backdrop day`); power 113/0, blocks 15/0, lights 15/0 green. Editor build Succeeded.

## 7. Notes for the integrator / unverified

- No `ExoIndustryRegistry` recipe was added: blocks in ExoWorld are built from their cost table (blueprint + mallet), not
  crafted by a machine; the 26-unit `CostBig` is the actual recipe. If a machine-crafted "hydro generator kit" item is wanted
  later, it needs a new item + recipe + wiring into placement.
- `ExoStructureActor.cpp` was touched with a single targeted line (rotor instances for `HydroTurbine` as well as `WindTurbine`);
  if VEH-TRACK edits that function concurrently, keep that condition.
- `SExoBasePanel.cpp` / `SExoControlPanel.cpp` only got one `HydroTurbine` family-label case each (RU/EN «Гидрогенераторы» /
  "Hydro generators"; the power breakdown groups by `Family`, so hydro shows as its own category and `bGeneratesPower` already
  routes it to the "Generating" status/metric).
- Unverified at runtime (no windowed game/editor runs allowed): actual water sampling at real rivers / waterfalls / dams
  (head values produced by the live water simulation around the 5×3×3 block; the block displaces water so samples are taken
  60–260 cm outside the faces), visual look of the generated meshes/runner inside the throat, rotor spin at real output, build
  menu ergonomics for a big-grid-only block, and power-balance tuning (wind output at natural 3–7.7 m/s winds is small by design
  — cubic law; use `Exo.Power.WindScale` / `Exo.Power.WindShearAlpha` to tune; hydro rated 3 kW is 6× a solar panel).
- `Exo.Power.CloudCover` defaults to 0 (clear) because the sky rig exposes no cloud-cover scalar to the power tick.
