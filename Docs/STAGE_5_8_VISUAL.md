# Stage 5.8 VISUAL — cinematic look: HDR cubemap backdrop, lens fisheye, composed grade, camera feel (Agent VISUAL-CINE)

Task (RU): «Добавь реализма в картинку. Используй HDRBackdrop и Cubemap в нем (можно использовать готовые HDR карты),
post-processing, небольшое искажение камеры игрока по краям (рыбий глаз) и другие способы достижения кинематографичности картинки».

Everything is purely visual and local-only (never replicated, nothing spawned on dedicated servers, movement /
collision / physics / `AExoWorldEnvironment` / `UExoQualitySubsystem` / `ExoSkyVisuals` untouched).

## 0. Files (owned / added)

| File | Role |
|---|---|
| `Source/ExoWorld/Rendering/ExoCineLook.h/.cpp` | **new**: `namespace ExoCine` pure helpers + `ExoCine::SelfTests`, `AExoHDRBackdrop` (HDR cubemap sky dome actor), `UExoCineSubsystem` (world subsystem: PP grade volume, lens blendable on the player camera, camera feel, backdrop spawn), all `Exo.Cine.*` cvars, QA console command `Exo.Cine.SelfTest`. |
| `Scripts/cine/build_cine_assets.py` | **new**: headless UE 5.9 Python asset pipeline (HDR → `TextureCube`, `M_ExoCineSky`, `PP_ExoCineLens`, load-check, report). Idempotent. |
| `Scripts/cine/run_cine_selftest.py` | **new**: headless verification — load-checks the 4 assets + runs `Exo.Cine.SelfTest`. |
| `SourceArt/Cine/kloppenheim_06_puresky_2k.hdr`, `venice_sunset_2k.hdr` | CC0 source HDRIs (Poly Haven, 4.4 MB + 5.7 MB). Not packaged. |
| `Content/Exo/Cine/T_ExoHDRDay.uasset` (2.2 MB), `T_ExoHDRSunset.uasset` (4.3 MB), `M_ExoCineSky.uasset` (13 KB), `PP_ExoCineLens.uasset` (15 KB), `LICENSE.txt` | **new** assets + license record. |
| `Config/DefaultGame.ini` | one targeted line: `+DirectoriesToAlwaysCook=(Path="/Game/Exo/Cine")` (runtime `LoadObject` paths like `/Game/Sky/*`). |
| `SourceArt/Cine/build_report.json` (+ mirror `Saved/cine_tools/build_report.json`), `.import_manifest.json` | build report / import digests. |
| This doc | design, cvars, tuning, perf, unverified items. |

Not touched: `Rendering/ExoWorldEnvironment.*`, `Rendering/ExoQualitySubsystem.*`, `Rendering/ExoSkyVisuals.*`,
`Construction/*`, `UI/*`, `Tests/ExoSelfTestCommandlet.cpp`, `Config/DefaultEngine.ini`, `ExoWorld.uproject`
(**no plugin was enabled** — see §1), `Character/ExoPlayerCharacter.*` (**not edited**: the camera feel uses the
engine's public `UCameraComponent::AddAdditiveOffset` / `ClearAdditiveOffset` API from the subsystem).

## 1. HDR backdrop — real HDR cubemaps, UE HDRIBackdrop technique

**Chosen approach: (B) own `AExoHDRBackdrop` actor + own unlit `TextureCube` material** — no plugin, no Blueprint, no
hard reference to `/HDRIBackdrop/...` content. The engine `HDRIBackdrop` plugin is content-only (a Blueprint actor +
`HDRI_Projection_Sky/Floor` materials) and would require enabling the plugin in `ExoWorld.uproject`, cooking plugin
content and poking BP properties; the concept is identical: inverted sphere + unlit cubemap sample along the view ray.
C++ + two generated `.uasset` materials keep packaging/cooking identical to the existing `/Game/Sky/*` pattern
(`LoadObject<...>(nullptr, "/Game/Exo/Cine/...")` + `DirectoriesToAlwaysCook`).

### HDR source / license (CC0, Poly Haven)

| Asset | Source file | Poly Haven page | License | MD5 |
|---|---|---|---|---|
| `/Game/Exo/Cine/T_ExoHDRDay` | `kloppenheim_06_puresky_2k.hdr` (4 434 394 B) | https://polyhaven.com/a/kloppenheim_06_puresky | CC0 1.0 | `590A829B3CF71216451655E601D542C6` |
| `/Game/Exo/Cine/T_ExoHDRSunset` | `venice_sunset_2k.hdr` (5 723 224 B) | https://polyhaven.com/a/venice_sunset | CC0 1.0 | `0108EDB9B1096FF64B47D257C1849C` |

`Content/Exo/Cine/LICENSE.txt` records the same. Import (`Scripts/cine/build_cine_assets.py`): latlong `.hdr` →
**`UTextureCube`** (asset class verified: `TextureCube`), `TC_HDR_COMPRESSED` (BC6H), sRGB off, `MaxTextureSize = 1024`
(cube faces 1024², ~2.2 / 4.3 MB on disk), `TEXTUREGROUP_SKYBOX`, `NeverStream = true`. The 2k latlong sources stay in
`SourceArt/` (not cooked). No night HDRI: the night sky is the day cubemap tinted navy + the existing star dome / moon
disc in front (a real night HDRI would bring its own stars that would fight `AExoStarDome`).

Measured raw radiance statistics (python RGBE decode, linear):
- Day: upper hemisphere mean 0.78 / median 0.57 / p90 1.38, zenith 0.35, horizon band 1.06, max 33 (small sun spot); upper RGB mean (0.65, 0.79, 1.04).
- Sunset: upper mean 0.69 / median 0.51 / p90 1.29, horizon band p90 2.29, max 2638 (sun disc, blow-out → bloom); upper RGB mean (0.64, 0.68, 0.99).

### How it is rendered

- Actor `AExoHDRBackdrop` (spawned by `UExoCineSubsystem::OnWorldBeginPlay`, `RF_Transient`, local only) with one
  `UStaticMeshComponent` using the existing **`/Game/Sky/SM_SkyDome`** UV sphere (radius 100 cm), scaled **×20000 →
  radius 20 km (2 000 000 cm)**, material **`/Game/Exo/Cine/M_ExoCineSky`** via one MID.
- **`M_ExoCineSky`**: Unlit, Opaque, TwoSided, Surface domain (compiled: 133 pixel instructions, 2 cube samplers).
  Graph: `CameraVectorWS` → outward ray (`-ViewDir`) rotated by `YawDeg`/`PitchDeg` → two
  `TextureSampleParameterCube` (`DayCube`, `SunsetCube`) → `lerp(Day, Sunset, SunsetBlend)` → luminance saturation
  (`Saturation`) → `* Brightness * Tint` → Emissive. No lights, no shadow, 1 draw call.
- **Depth ordering**: radius 20 km. `AExoHDRBackdrop::InitBackdrop()` asserts `r.SetFarClipPlane >= 3 000 000` (30 km,
  same guard as `AExoStarDome`, which already sets it). Everything else is nearer and therefore drawn in front /
  depth-tested against the opaque backdrop depth: far terrain rim 3.6 km, volumetric clouds 0.85–5.45 km, star dome
  7.5 km (additive translucent, depth-tested), moon disc 9 km (translucent). The sky atmosphere pass is simply covered.
  The sphere follows the active camera position every frame (only when moved > 1 cm; `TG_PostUpdateWork`).
- **Isolation**: `CastShadow=false`, `bAffectDistanceFieldLighting=false`, `bAffectDynamicIndirectLighting=false`,
  `bUseAsOccluder=false`, `bReceivesDecals=false`, `SetVisibleInRayTracing(false)`,
  **`bVisibleInRealTimeSkyCaptures=false`** (the Stage 5.6 real-time sky-light capture still sees the SkyAtmosphere →
  ambient / Lumen GI / interior lighting unchanged), `bVisibleInReflectionCaptures=false`, no collision.
- **Time-of-day modulation** (pure `ExoCine::EvalBackdrop`, uses `AExoWorldEnvironment` public getters only:
  `GetSunElevationDegrees()`, `GetNightAmount01()`; `GoldenAmt = 1 − smoothstep(0|11, |Elev − 2|)` = the env's own
  formula): `NightBlend = smoothstep(0.15, 0.95, NightAmt)`, `SunsetBlend = GoldenAmt · (1 − NightBlend)`;
  `Brightness = lerp(Day, Sunset, SunsetBlend)` blended **geometrically** (log space) to `Night` by `NightBlend`
  (constant ratio fade through twilight instead of collapsing at the end); `Tint = lerp(lerp(Day, Sunset, SunsetBlend), Night, NightBlend)`.
  Refresh at **≤ 5 Hz** (0.2 s timer), values quantised, MID writes skipped unless the quantised value changed.
- **Why these brightness numbers** (radiance multipliers on raw HDRI values, scene-referred "nits" under UE auto exposure):
  - Day `4000` → upper-hemisphere mean ≈ 3100 nits, horizon ≈ 4200, zenith ≈ 1400, sun spot ≈ 130 k (bloom only). At the
    Stage 5.6 day exposure (EV clamp 8.5–15.5, bias −0.5 EV) that renders as a saturated but not blown-out blue sky and
    keeps the histogram (and therefore terrain exposure) close to the SkyAtmosphere sky it replaces.
  - Sunset `1200` → mean ≈ 830 nits, horizon glow 2–3 k nits, sun disc ≈ 3 M nits (white hot + bloom).
  - Night `18` with tint `(0.20, 0.32, 0.78)` → mean ≈ 4.8 nits, zenith blue ≈ 8 nits. At the night exposure band
    (EV 9.6–10.2) that is a dark navy sky comparable to the Stage 5.6 moonlit atmosphere sky, while additive stars
    (emissive 38) and the moon disc (110) still read on top.
  - These are **estimates** (no visual check possible headlessly) — see §6 for the tuning recipe.

### Should the skylight use the HDRI?
Not by default. Replacing the real-time sky-light capture with `SLS_SpecifiedCubemap` would change the Stage 5.6
ambient and the Stage 5.8 interior-probe lighting (both owned by other agents) — skipped deliberately
(`bVisibleInRealTimeSkyCaptures=false` keeps the capture identical to before).

## 2. Post-processing — dedicated, composed PP layer

`UExoCineSubsystem` spawns **one unbound `APostProcessVolume`** (`bEnabled`, `BlendWeight 1`, **`Priority 2.0`** > env
volume `Priority 1.0`) with `RF_Transient`. Environment PP volume untouched. Instead of pushing constants, every
0.2 s it **re-reads the environment volume's LIVE `Settings`** (after day/night blending, underwater, pressure tunnel
vision, interior exposure caps) and composes (`ExoCine::ComposePost`):

| Field | Composition | Effect on Medium (day) |
|---|---|---|
| `VignetteIntensity` | `max(env, CineVignette)` | 0.12 → 0.26 (underwater 0.48+ / pressure pulse still wins) |
| `ColorSaturation` | `env × grade` (1.02–1.05 depending on Golden/Night, × GradeAmount) | 1.04 → ≈ 1.077 |
| `ColorContrast` | `env × grade` (1.02–1.05) | 1.10 → ≈ 1.134 |
| `BloomIntensity` | `env × BloomScale` (clamped ≤ 2) | 0.15 → 0.168 |
| `FilmGrainIntensity` | `env + CineGrain` (clamped ≤ 1) | +0 (Medium), +0.10 High, +0.14 Ultra |
| `WhiteTemp` | `env + ΔK` (golden −320 K warmer, night +320 K cooler, clamped 1500–15000) | unchanged at day |
| `ColorGainMidtones` | golden `(1.025, 1.005, 0.975)` / night `(0.965, 0.990, 1.035)` (lerped by grade amount) | neutral at day |

Because saturation/contrast/bloom/grain are **relative to the env's current values**, underwater (sat ×0.72, contrast
×0.86, bloom −0.10, AO +0.35), ear-pressure, day/night and GLASS/QA exposure changes all compose; nothing is reset or
overridden with constants. The volume is disabled (`bEnabled=false`) and no field is overridden when the master switch
is off or all resolved amounts are neutral (auto on Low / «Минимум»). Film grain stays 0 on Medium (clarity contract),
only High/Ultra add a subtle amount. No motion blur, no DOF, no lens flare (`r.MotionBlurQuality 0`,
`r.SceneColorFringeQuality 0`, `r.LensFlareQuality 0` remain in force).

## 3. Fisheye edge distortion + edge chromatic aberration — `PP_ExoCineLens`

Post-process material (Domain = Post Process, Blendable Location = **Scene Color After Tonemapping**, compiled: 91 pixel
instructions, 1 sampler, 3 `SceneTexture(PostProcessInput0, Coordinates=…)` samples). Built by
`Scripts/cine/build_cine_assets.py`:

```
r2   = dot((uv-0.5)*float2(Aspect,1), (uv-0.5)*float2(Aspect,1)) / (0.25*(Aspect²+1))   // 0 centre … 1 corners
s(r²)= (1 + (FisheyeK + ChannelK) * r2) / (1 + FisheyeK)
uv'  = saturate(0.5 + (uv - 0.5) * s)      G: ChannelK = 0,  R: +ChromaK,  B: −ChromaK
out  = float3(R.r, G.g, B.b)
```

- Centre maps to centre (unchanged); **corners stay pinned** (s = 1 at r² = 1) → no out-of-screen sampling / black
  corners; mid radii sample closer to the centre, so content is squeezed toward the frame border relative to the
  centre magnification `1/(1+K)` → **barrel / fisheye**, growing with r² (≈ 1.5 % extra squeeze at the corners,
  ≈ 0.1 % at half radius for K = 0.03). `FisheyeK = Strength × 0.06`, `ChromaK = Strength × 0.006`.
  Aspect is pushed from the live viewport size (`APlayerController::GetViewportSize`) at 5 Hz, so the distortion is
  isotropic at any resolution / aspect.
- **Applied on the local player camera** as a `WeightedBlendables` entry (`FWeightedBlendable(1, LensMID)`), with
  `PostProcessBlendWeight = 1` (the camera's `FPostProcessSettings` has no field overrides, so this only enables the
  blendable on top of the volumes). When `FisheyeK` and `ChromaK` are both 0 (Low / «Минимум», `Exo.Cine.Enable 0`,
  `Exo.Cine.Fisheye 0`, `Exo.Cine.Chroma 0`) the blendable is **removed** and `PostProcessBlendWeight` restored to 0 →
  **zero GPU cost, no pass runs**. Because it's scene PP, the Slate HUD is unaffected. Handles pawn respawn / camera
  change (blendable moved to the new camera).
- Cost when active: one fullscreen pass, 3 texture samples (RT read) at 100 % screen percentage, after tonemapping.

## 4. Camera feel (purely visual, no movement changes)

`UExoCineSubsystem::ApplyCameraFeel` (per frame, trivial float math) reads the local `AExoPlayerCharacter` (velocity,
`IsSprinting()`, `IsSwimming()`, dead/seated flags, `CharacterMovement::MaxWalkSpeed/IsMovingOnGround`) and drives the
engine's **additive view offset** on the character's `UCameraComponent`:
`Cam->ClearAdditiveOffset(); Cam->AddAdditiveOffset(FTransform(FRotator(0, 0, Roll), FVector(0, 0, OffsetZ)), FovOffset)`.
That offset is applied inside `UCameraComponent::GetCameraView` *after* `bUsePawnControlRotation`, so the character's
camera transform, control rotation, collision and movement math are untouched. Writes are skipped unless a value
changed by > 0.01° / 0.02 cm; `ClearAdditiveOffset()` restores the stock camera when disabled / on Low / dead / seated.

| Effect | Formula (pure integrator `ExoCine::UpdateCameraFeel`, dt clamped 0.1 s) | Bound |
|---|---|---|
| Strafe lean (roll) | `clamp(LateralSpeed / MaxWalkSpeed, −1, 1) × 2.2°`, FInterpTo 6/s | ±2.2° |
| Sprint FOV kick | `+4.0°` when sprinting (not swimming), FInterpTo 4.5/s | 0…+4° |
| Step bob | `−sin(2·phase) × amp`, phase += dt·2π·1.85 Hz·clamp(speed/walk, 0.35, 1.5); amp 1.15 cm·speed ratio (×1.35 sprint), FInterpTo 8/s; grounded & not swimming | ≤ 2.1 cm |
| Landing dip | air→ground edge: downward velocity impulse `clamp(fallSpeed·0.55, 0, 110) cm/s` into a damped spring (k 220, c 17 → ω≈14.8, ζ≈0.57); | dip ≤ 7 cm, combined Z clamped ±9 cm |

## 5. Console variables, defaults and per-preset table

All cvars are polled live at the 5 Hz refresh (no restart). Negative = **auto by quality preset** (`UExoWorldSettings::Quality` CDO,
same pattern as `ExoVegPerf`; 0 Low, 1 Medium, 2 High, 3 Ultra); any explicit `>= 0` value wins, including `0` = off.

| Cvar | Default | Low | Medium | High | Ultra | Notes |
|---|---|---|---|---|---|---|
| `Exo.Cine.Enable` | `1` | – | – | – | – | master switch; 0 = environment look untouched |
| `Exo.Cine.Backdrop` | `-1` | 0 | 1 | 1 | 1 | 0/1 HDR cubemap backdrop |
| `Exo.Cine.BackdropBrightnessDay` | `4000` | – | 4000 | 4000 | 4000 | radiance multiplier |
| `Exo.Cine.BackdropBrightnessSunset` | `1200` | – | 1200 | 1200 | 1200 | radiance multiplier at golden hour |
| `Exo.Cine.BackdropBrightnessNight` | `18` | – | 18 | 18 | 18 | radiance multiplier at deep night |
| `Exo.Cine.BackdropTintDay` | `1,1,1` | – | – | – | – | `R,G,B` linear |
| `Exo.Cine.BackdropTintSunset` | `1.0,0.90,0.80` | – | – | – | – | warm |
| `Exo.Cine.BackdropTintNight` | `0.20,0.32,0.78` | – | – | – | – | dark navy |
| `Exo.Cine.BackdropSaturation` | `1.05` | – | – | – | – | |
| `Exo.Cine.BackdropRotationDeg` | `0` | – | – | – | – | sky yaw (deg) |
| `Exo.Cine.BackdropPitchDeg` | `0` | – | – | – | – | sky pitch (deg) |
| `Exo.Cine.Fisheye` | `-1` (auto) | 0 | 0.50 | 0.60 | 0.70 | strength 0..1 → K = 0.03 / 0.036 / 0.042 |
| `Exo.Cine.Chroma` | `-1` (auto) | 0 | 0.35 | 0.50 | 0.60 | strength 0..1 → ChromaK 0.0021 / 0.003 / 0.0036 |
| `Exo.Cine.Vignette` | `-1` (auto) | 0 | 0.26 | 0.28 | 0.30 | vignette floor (max with env) |
| `Exo.Cine.Grain` | `-1` (auto) | 0 | 0 | 0.10 | 0.14 | added to env grain (0) |
| `Exo.Cine.Grade` | `-1` (auto) | 0 | 1.0 | 1.1 | 1.2 | amount of the saturation/contrast/white-balance/midtone grade |
| `Exo.Cine.BloomScale` | `-1` (auto) | 1.0 | 1.12 | 1.18 | 1.22 | × env bloom |
| `Exo.Cine.CameraFeel` | `-1` (auto) | 0 | 1 | 1 | 1 | 0..1 strength |

Low / «Минимум (слабый ПК)»: every auto value is off/neutral → no backdrop actor work, PP volume disabled, lens
blendable removed, no additive camera offset → **exactly the Stage 5.7 look**.

## 6. Performance

- HDR backdrop: **1 opaque unlit draw call** (sphere ~2k tris, 2 cubemap samples), no shadows / DF / Lumen / sky
  capture, transform updated only when the camera moves > 1 cm, 6 quantised MID scalars/vectors at ≤ 5 Hz (usually
  none in steady state).
- PP grade: native `FPostProcessSettings` fields on the existing tonemapper/bloom/vignette stages → free.
- Fisheye/chroma: one fullscreen After-Tonemapping pass with 3 `PostProcessInput0` samples — only when strength > 0
  (Medium/High/Ultra or explicit cvar). No extra RT allocation; no per-frame render-state churn (MID/mask updates
  quantised at 5 Hz).
- Camera feel: a few floats per frame + `Clear/AddAdditiveOffset` (2 assignments) only when changed.
- Estimate: **+0.2–0.5 ms on Medium @1920×1080** (one opaque sphere + one fullscreen pass with 3 samples; no extra
  bloom passes, no Lumen work). **Not measured here** — the integrator should A/B with `Scripts/perf/qa_perf_ab.py`
  and for a pure attribute test use `Exo.Cine.Enable 0` vs `1` and `Exo.Cine.Fisheye 0` vs auto.
- If the budget is tight: `Exo.Cine.Fisheye 0` + `Exo.Cine.Chroma 0` removes the fullscreen pass; `Exo.Cine.Backdrop 0`
  removes the sphere (sky falls back to SkyAtmosphere, the env look is untouched).

## 7. Self-tests

- Canonical wiring (not edited here — owned by the integrator/glass agent):
  `#include "Rendering/ExoCineLook.h"` then `ExoCine::SelfTests(Pass, Fail);` next to `ExoSky::SelfTests(P55, F55);`
  in `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp`. Labels are prefixed `Cine:`; **32 checks** + 1 summary line.
  Signature: `EXOWORLD_API void ExoCine::SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);`
- Ad-hoc QA: console command **`Exo.Cine.SelfTest`** (logs `[ExoCineSelfTest] PASS/FAIL …` + `DONE pass=.. fail=..`);
  headless: `powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\cine\run_cine_selftest.py -LogName cine_selftest -NoRendering`
  (also load-checks the 4 assets + `SM_SkyDome`).

Checks: fisheye centre unchanged; strength→K linear (0 at 0); aspect-corrected r² is 0 at centre / 1 at corners;
corners pinned; edges distorted inward (barrel) at mid strength; distortion strongest at the edges, ~0 near centre;
mapping monotonic, bounded [0,1], finite across aspects/K; chroma splits R/G/B radially at edges and is zero at centre;
Low preset disables every extra; Medium/High/Ultra enable backdrop + lens and strengths are monotonic; grain only from
High; preset index clamped; ResolveAuto explicit wins (incl. 0) & auto follows preset; golden curve peaks at 2°;
backdrop day / sunset / night states (cubemap blend, brightness, tint); 24 h backdrop modulation continuous/bounded
(≤ 45 % brightness ratio & ≤ 0.12 tint per game minute = 50 real s at the default 20-min day, log-space night ramp);
grade amount 0 neutral; grade day lift / golden warm / night cool + midtone tint; compose preserves underwater
sat/contrast/vignette and scales bloom; day vignette floor + mild lift, grain 0 on Medium; grain adds; all outputs
clamped/finite under extreme inputs; camera feel rest state; strafe lean direction + bound; sprint FOV kick; 20 s
mixed run bounded + finite; per-frame step smoothness incl. 0.5 s hitch; landing dip + spring-back; walking bob only.

Verified headless on this machine: `Exo.Cine.SelfTest` → `DONE pass=33 fail=0` (32 checks + summary), assets load OK.
Full `ExoSelfTest` run after the change: 649 checks, 1 failure — the failing check is
`Stage 5.8 dynamics: structure-vs-structure landing` (Construction/physics agent, unrelated to this work; the Cine
checks are not wired into the commandlet yet).

## 8. Build / asset commands

```
# assets (idempotent; rewrites materials, re-imports HDR only when the source digest changes)
powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\cine\build_cine_assets.py -LogName build_cine
# verification (asset load + Exo.Cine.SelfTest)
powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\cine\run_cine_selftest.py -LogName cine_selftest -NoRendering
# editor build
$env:UE_SDKS_ROOT='D:\BuildTools'; & 'D:\Epic Games\UE_5.9\Engine\Build\BatchFiles\Build.bat' ExoWorldEditor Win64 Development "-Project=C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReload
```
Material compile check (`-AllowCommandletRendering`): `M_ExoCineSky` 0 errors (133 px instr, 2 samplers);
`PP_ExoCineLens` 0 errors (91 px instr, 1 sampler, 6 counted texture samples). Report: `SourceArt/Cine/build_report.json`.

## 9. What is NOT verified at runtime (windowed game was not launched) + tuning recipe

Nothing below was observed on screen — the user/integrator was running `ExoWorld.exe`. All numbers are data-driven
cvars, changeable live from the console (≤ 0.2 s delay):

1. **Absolute sky brightness vs. terrain / auto exposure (most likely thing to tune).** The HDRI sky is now part of the
   histogram, so if it is much brighter or darker than the SkyAtmosphere sky it replaces, the auto exposure shifts
   (terrain gets darker when the backdrop is bright, brighter when it is dim).
   - Day sky too bright / washed-out or terrain suddenly darker than before → `Exo.Cine.BackdropBrightnessDay 2000` … `2500`.
   - Day sky too dark / navy at noon → `Exo.Cine.BackdropBrightnessDay 6000` … `8000`.
   - Night sky invisible (black) → raise `Exo.Cine.BackdropBrightnessNight` (e.g. `30`–`60`); milky/grey night → lower
     (e.g. `6`–`10`). Night colour is `Exo.Cine.BackdropTintNight` (`0.20,0.32,0.78`); whiter stars/moon → keep backdrop dim.
   - Sunset too hot/orange or sun bloom floods the frame → lower `Exo.Cine.BackdropBrightnessSunset` (e.g. `500`–`800`);
     tint via `Exo.Cine.BackdropTintSunset` (`1.0,0.75,0.6` = warmer/more orange, `1,1,1` = neutral).
   - If a visible brightness "step" appears at sunset/sunrise, the transition spans NightAmt 0.15–0.95 (sun ≈ −1° …
     −8°); it is geometric in brightness.
2. **SkyAtmosphere aerial perspective on the backdrop.** The opaque sphere sits at 20 km inside the SkyAtmosphere
   aerial-perspective range, so the engine may mix atmospheric in-scattering into it (subtle day haze, strong orange
   tint at sunset, dark at night). Not verified; looks like free aerial perspective if mild. If it washes out the HDRI
   at sunset, lower the sunset brightness or reduce distance (not recommended: stars/moon must stay in front, so keep
   radius > 9 km; far clip ≥ 30 km).
3. **HDRI orientation.** The default rotation (`BackdropRotationDeg 0`, `BackdropPitchDeg 0`) may show an unflattering
   azimuth (e.g. the sunset HDRI's sun disc behind the player at 18:30) or a visible bright sun spot in the day cubemap
   (max 33 → ~130 k nits). Rotate the sky with `Exo.Cine.BackdropRotationDeg <deg>` so sunrise/sunset line up with the
   env sun azimuth (env: +X = east, −Y = south noon side, sunrise ~06:00, sunset ~18:30) and so the horizon of the HDRI
   (the cubemap horizon is the equator of the latlong, mapped to world Z = 0 by `CameraVectorWS`) sits on the terrain
   horizon. `BackdropPitchDeg` can nudge it if the terrain horizon is higher/lower.
4. **Depth ordering with clouds / stars / moon.** Expected correct (clouds ≤ 5.45 km, stars 7.5 km additive, moon 9 km
   translucent, all in front of the 20 km opaque sphere within the 30 km far clip; sparse volumetric clouds may draw
   thin or dithered against the far sphere depth as they did against the atmosphere depth). If stars or the moon
   disappear, check `r.SetFarClipPlane` in the log and `Exo.Cine.Backdrop 0` to compare.
5. **Sky-light capture / ambient / interior lighting** is expected unchanged (`bVisibleInRealTimeSkyCaptures=false`);
   verify the Stage 5.6 night/cave look did not shift and Lumen reflections don't pick up bright HDRI pixels (sphere
   hidden in ray tracing and reflection captures).
6. **Fisheye feel.** Medium default K = 0.03 (subtle barrel at the frame edges, ≤ 1.5 % extra squeeze at the corners,
   ~3 % zoom-in at the centre). If it's invisible in screenshots → `Exo.Cine.Fisheye 0.8`–`1.0` (K 0.048–0.06); if
   nauseating or the HUD-alignment feels off → `0.3`–`0.4`; turn chroma off with `Exo.Cine.Chroma 0`. To disable the
   whole lens pass: `Exo.Cine.Fisheye 0` (pass removed).
7. **PP material sampling correctness.** `PP_ExoCineLens` compiles cleanly and uses the 5.9 `SceneTexture Coordinates`
   pin; if the image ever looks black/shifted when the lens is active, set `Exo.Cine.Fisheye 0` and `Exo.Cine.Chroma 0`
   to isolate, and compare against `Exo.Cine.Enable 0`.
8. **Grade amount.** Medium adds ≈ +3.5 % saturation, +3 % contrast, vignette 0.12 → 0.26, bloom ×1.12, warm/cool
   white-balance ±320 K at golden hour/night, subtle midtone tint. If it reads too stylised → `Exo.Cine.Grade 0.6` or
   `Exo.Cine.Vignette 0.18`; if flat → `Exo.Cine.Grade 1.4`. High/Ultra add film grain 0.10/0.14 (`Exo.Cine.Grain 0` =
   back to the Stage 5.7 clarity contract).
9. **Camera feel.** Strafe roll ±2.2°, sprint FOV +4°, step bob ≈ 1.15 cm, landing dip up to 7 cm. Unverified feel;
   `Exo.Cine.CameraFeel 0` disables it instantly (also recommended for QA screenshot/camera tests). The offsets are
   clamped and spring-relaxed; it does not touch movement, collision or the character camera transform, so movement
   self-tests are unaffected.
10. **Packaging/cook.** `/Game/Exo/Cine` added to `DirectoriesToAlwaysCook`; the materials reference the cubemaps and
    the C++ references `M_ExoCineSky`, `PP_ExoCineLens`, `/Game/Sky/SM_SkyDome` by path (same pattern as `/Game/Sky`).
    No plugin/`.uproject` change; `M_ExoCineSky` uses `SM_SkyDome` already cooked for stars. **Not verified in a
    packaged build** — check that `T_ExoHDRDay`, `T_ExoHDRSunset`, `M_ExoCineSky`, `PP_ExoCineLens` are in the pak/iostore
    and that the log shows `ExoCine: HDR backdrop initialized …` / `ExoCine: PP layer active …`.
11. **Not implemented:** sun shafts / god rays (skipped: would need an extra radial-blur pass + depth mask, cost > budget);
    night-specific HDRI; skylight HDRI capture hook (deliberately off); speed-dependent fisheye boost (not needed,
    FOV kick covers sprint feel).

## 10. Runtime log lines to look for

- `LogExoRender: ExoCine: subsystem active (preset 1, backdrop spawned, lens material lazy)`
- `LogExoRender: ExoCine: HDR backdrop initialized (sphere radius 20.0 km, material /Game/Exo/Cine/M_ExoCineSky, cubes T_ExoHDRDay + T_ExoHDRSunset).`
- `LogExoRender: ExoCine: PP layer active (vignette 0.26, sat x1.035, contrast x1.030, bloom x1.12, grain +0.00, whiteTemp +0 K; env base vig 0.12 sat 1.04 con 1.10).`
- Warnings `ExoCine: HDR backdrop disabled, missing assets …` / `ExoCine: /Game/Exo/Cine/PP_ExoCineLens missing …` mean
  the assets were not cooked/loaded.
