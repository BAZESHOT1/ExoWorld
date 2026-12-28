# ExoWorld — Rendering Quality (Stage 2.5 clarity / depth / performance pass)

Final report of the rendering-configuration workstream (Agent M) on the integrated Stage 2.5 build:
native-resolution clarity (no hidden upscaling, crisp anti-aliasing, sharpening, post-process grade), world shading
depth (sun / sky / fog / AO / shadows) and the GPU cost budget that pays for it at 1280×720 on the QA machine
(RTX 2070 SUPER 8 GB, i5-13490F, 2560×1080 desktop, windowed 1280×720).

Result at the integrator's reference view (seed 12346, slot reset, spawn Pos −40100, 19300, 1970 "Plains",
identical camera pose and HISM counts as `qa25c_spawn.png`): **48 FPS → 65 FPS**, native 1280×720 (100 %), no
VSM overflow warning, image visibly sharper and with deeper shadows.

> **STAGE 3.1 ADDENDUM (performance pass — see [STAGE_3_1_PERFORMANCE.md](STAGE_3_1_PERFORMANCE.md)).**
> The rendering *look* defined in §2.3 (post-process grade, sharpen 0.80, sun/sky/fog, 100 % screen percentage,
> no grain / fringe / motion blur) is unchanged. What changed in Stage 3.1 is **how the renderer is configured per
> quality preset** and what the default is:
> * Default quality is now **Medium** (`UExoWorldSettings::Quality = Medium`; `?Quality=Low|Medium|High|Ultra`,
>   `-Quality=`, console `ExoQuality` / `Exo.Quality 0..3`). `UExoQualitySubsystem`
>   (`Source/ExoWorld/Rendering/ExoQualitySubsystem.h/.cpp`) owns the Low/Medium/High/Ultra cvar tables, water quality
>   and a frame-time logger (`Exo.PerfLog 1` / `-ExoPerfLog` → `ExoPerf:` log lines + `Saved/Profiling/ExoPerf.csv`).
> * `[SystemSettings]` in `Config/DefaultEngine.ini` is now the **Medium baseline** (the engine boots straight into
>   Medium); **High** reproduces the Stage 2.5/3 values of §2.2 (TSR, Lumen Screen Probe Gather GI + reflections,
>   VSM LOD bias 0, 16 px volumetric fog, water High) — the tables in §2.2 below are the High preset reference.
> * Medium (100 FPS @ 1080p on RTX 2070 SUPER): **TAA** instead of TSR (−2.4 ms), **Lumen GI via Irradiance Field
>   Gather** (`r.Lumen.FinalGatherMethod 0`, −1.5 ms, GI kept on so shade is not flat), Lumen reflections off,
>   VSM LOD bias 2.0 (−1.0 ms), no volumetric fog, Nanite MaxPixelsPerEdge 3.0, `r.ViewDistanceScale 0.6`, water
>   quality 1, far-grass components (`MI_Grass_*_far`, no WPO, 1 sample) and grass excluded from Lumen cards.
> * TSR-crispness notes of §4 (history 100 %, sharpen sweep) still apply to High/Ultra; at Medium the TAA resolve is
>   0.57 ms vs 2.76 ms for TSR at 1080p and SHARPEN 0.80 keeps the image crisp.

Files changed by this workstream (Stage 2.5; Stage 3.1 files are listed in STAGE_3_1_PERFORMANCE.md §4):

| File | What changed |
|---|---|
| `Config/DefaultEngine.ini` | `[/Script/Engine.RendererSettings]` (streaming pool 3000 → 4096, explicit Lumen front-layer translucency off) and a commented `[SystemSettings]` block: native-resolution lock, TSR history/resurrection, post-process pass quality, VSM page/LOD/filter settings, sky-light capture freeze, volumetric fog grid, Lumen GI/reflection balance. |
| `Source/ExoWorld/Rendering/ExoWorldEnvironment.h/.cpp` | New defaults for sun / sky / fog / post-process / grade / sharpening; `FPostProcessSettings::Sharpen`, `LumenAmbientOcclusionIntensity`, split-tone gains; `LogRenderState()` one-shot diagnostic (viewport, dynamic-resolution status, effective cvars, 3 s after `BeginPlay`); `SetSunRotation()` re-arms the frozen real-time sky capture. |
| `RENDERING_QUALITY.md` | This file. |

No Character / Vegetation / World C++ and no Content assets were touched.

---

## 1. Symptom → cause → fix

| User complaint | What was actually happening (evidence) | Fix in this pass |
|---|---|---|
| «всё как будто мыльное и смазанное» (soapy, blurry) | `AExoWorldEnvironment` post-process had `FilmGrainIntensity = 0.15`, `BloomIntensity = 0.35`, `VignetteIntensity = 0.3`, `LensFlareIntensity = 0.1`, contrast only `1.06`, **no sharpen**. On top: `r.TSR.History.ScreenPercentage = 200` (from `[AntiAliasingQuality@3]`), `r.TSR.Resurrection = 1`, chromatic aberration (`r.SceneColorFringeQuality = 1`), bloom quality 5. Fog `0.0045` + Mie `0.004` + aerial perspective `1.0` veiled the distance. | Film grain **0**, bloom **0.15**, vignette **0.12**, lens flare **0**, sharpen **0.80** (tonemapper unsharp mask), contrast **1.10**, saturation 1.04, cool-shadow / warm-highlight split-tone, TSR history **100 %**, resurrection off, fringe / lens-flare / motion-blur / DoF passes off, fog `0.0026`, Mie `0.0025`, aerial perspective `0.65`. |
| Suspicion: TSR upscaling from a lowered internal resolution | `sg.ResolutionQuality=0` in the generated `Saved/Config/WindowsEditor/GameUserSettings.ini` means *“use the project default screen percentage”* (`Scalability::SetResolutionQualityLevel(0)` is a NOP). The project default was `r.ScreenPercentage.Default=100` with `Desktop.Mode = BasedOnDisplayResolution`: on this 2560×1080 desktop a 1280×720 window maps 1:1 to 720p → it was already **100 %**, but only implicitly and it would drop below 100 % for windows between 720p and 1280p. | `r.ScreenPercentage=100`, `r.ScreenPercentage.Default=100`, `r.ScreenPercentage.Default.Desktop.Mode=2` (manual), `r.DynamicRes.OperationMode=0` in `[SystemSettings]` (higher priority than any regenerated `sg.*`). `LogRenderState()` logs the viewport, the dynamic-resolution status and the effective cvars 3 s after `BeginPlay`. Runtime proof (both final runs): `viewport 1280x720 | dynamicResolutionStatus 1 (Disabled) | r.ScreenPercentage=100 r.ScreenPercentage.Default=100 Desktop.Mode=2 r.DynamicRes.OperationMode=0 | r.AntiAliasingMethod=4`, `stat unit`: `RenderRes: 100.0% (1280x720)`. |
| «мир кажется плоским» (world looks flat) | Sun at −38° (short shadows), skylight 1.0 with near-black lower hemisphere, heavy fog + bloom flattening mid-tone contrast, AO only 0.6, no colour depth. | Sun pitch **−32°** (≈1.6× object-height shadows), warmer sun colour (1.0, 0.92, 0.81), skylight **1.3** with moss-green ground bounce (0.045, 0.06, 0.04), AO 0.85 + Lumen short-range AO 1.0, contrast 1.10, split-tone gains, less haze, sharper leaf/grass micro-detail. Terrain material volume is Agent G's `M_ExoMaster` (already integrated). |
| Only ~40–48 FPS at 720p | VSM rasterised non-Nanite terrain PMC chunks + broadleaf trees into the huge coarse pages (`[VSM] Non-Nanite Marking Job Queue overflow`), VSM ran at Epic `-1.5` LOD bias with 8×4 SMRT filtering, sky light re-captured every frame, volumetric fog at 8 px / 128 Z over 80 m, Lumen at Epic probe density, TSR history at 200 %. | See §3 and §5 for the measured effect of each lever. |

---

## 2. Final configuration reference

### 2.1 `Config/DefaultEngine.ini` → `[/Script/Engine.RendererSettings]`

| Key | Old | Final | Why |
|---|---|---|---|
| `r.Streaming.PoolSize` | 3000 | **4096** | 4K Frostscape foliage/grass/bark textures — avoid mip demotion (blurry surfaces) under pool pressure. |
| `r.Lumen.TranslucencyReflections.FrontLayer.EnableForProject` | unset (0) | **0** | Explicit: no translucency front-layer reflection pass. |
| `r.AntiAliasingMethod` | 4 | 4 | TSR kept (§4). |
| `r.DynamicGlobalIlluminationMethod`, `r.ReflectionMethod`, `r.Shadow.Virtual.Enable`, `r.VolumetricFog`, `r.Nanite.ProjectEnabled`, `r.VirtualTextures`, `r.EyeAdaptation.CachedLightingPreExposure=14.0`, feature defaults | — | unchanged | Lumen GI + Lumen reflections + VSM + Nanite stay on. |

### 2.2 `Config/DefaultEngine.ini` → `[SystemSettings]`

`[SystemSettings]` is applied with `SetBySystemSettingsIni` priority, which outranks the `sg.*` scalability groups
(`SetByScalability`) and `[RendererSettings]` (`SetByProjectSetting`), so these values survive a regenerated
`Saved/Config/WindowsEditor/GameUserSettings.ini`.

| CVar | Old (effective) | Final | Purpose |
|---|---|---|---|
| `r.ScreenPercentage` | 0 (auto) | **100** | Native 1280×720 render target, no upscaling. |
| `r.ScreenPercentage.Default` / `.Desktop.Mode` | 100 / 0 (based on display) | 100 / **2** (manual) | Remove the display-resolution heuristic. |
| `r.DynamicRes.OperationMode` | 0 | 0 | Explicit dynamic resolution off. |
| `r.AntiAliasingMethod` | 4 | 4 | TSR. |
| `r.TSR.History.ScreenPercentage` | 200 | **100** | −0.6 ms; the small sharpness gain of 200 % is bought more cheaply by the sharpen filter (§4). |
| `r.TSR.Resurrection` | 1 | **0** | No 2-frame persistent resurrection textures (no measurable frame cost, saves memory). |
| `r.SceneColorFringeQuality` | 1 | **0** | Chromatic aberration off. |
| `r.LensFlareQuality` | 2 | **0** | Lens-flare pass off (PPV intensity is 0 too). |
| `r.MotionBlurQuality` | 4 | **0** | Motion blur pass off. |
| `r.DepthOfFieldQuality` | 2 | **0** | DoF pass off (focal distance 0 anyway). |
| `r.BloomQuality` | 5 | **4** | Subtle bloom kept, one cheaper quality step. |
| `r.Shadow.Virtual.NonNanite.IncludeInCoarsePages` | 1 | **0** | Non-Nanite casters (terrain PMC chunks) no longer rasterised into coarse pages → removes the marking-job queue overflow at 720p and is the largest VSM saving. Nanite hemlocks / broadleaf / ferns / bushes still shadow into coarse pages. |
| `r.Shadow.Virtual.CoarsePagePixelThresholdDynamic` | 16 | **32** | Culls small non-Nanite dynamic instances from coarse pages. |
| `r.Shadow.Virtual.ResolutionLodBiasDirectional` / `...Moving` | −1.5 | **0 / 0** | Epic's −1.5 is 2.8× texel density; −0.5 → 0 saves ~0.45 ms and is the engine default; shadows still crisp at 720p. |
| `r.Shadow.Virtual.SMRT.RayCountDirectional` / `SamplesPerRayDirectional` | 8 / 4 | **4 / 2** | Cheaper VSM soft-shadow filter (measured neutral, kept for headroom). |
| `r.Shadow.RadiusThreshold` | 0.01 | **0.02** | Culls sub-pixel non-Nanite shadow casters from VSM. |
| `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` | 0 (off) | **4** | UE 5.9 feature: static-sun sky light captures 4 time-sliced cycles, then freezes the converged cubemap + irradiance (log: `SKY_CAPTURE_FREEZE after 4 cycles (frame 66)`). Small GPU win (~0.07 ms) + no per-frame cube work; `SetSunRotation()` re-arms it. |
| `r.VolumetricFog.GridPixelSize` / `GridSizeZ` / `HistoryMissSupersampleCount` | 8 / 128 / 4 | **16 / 64 / 2** | Half-resolution froxels for the (low-frequency) light-shaft haze; pass is now 0.08–0.12 ms. |
| `r.Lumen.ScreenProbeGather.DownsampleFactor` | 16 | **32** | −0.4 ms GPU; High-preset probe density, visually equivalent in the forest (A/B crop diff = wind/TSR noise only). |
| `r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution` | 32 | **16** | −0.4 ms GPU; same visual A/B result. |
| `r.Lumen.Reflections.DownsampleFactor` | 1 | **2** | Half-res Lumen reflections. |
| `r.Lumen.Reflections.MaxRoughnessToTraceForFoliage` | 0.4 | **0.1** | Fewer dedicated reflection rays from foliage pixels. |
| `r.Lumen.ScreenProbeGather.NumAdaptiveProbes` | 8 | **4** | Fewer adaptive GI probes. |
| `r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget` | 150 | **100** | High-preset radiance-cache update budget. |
| `r.EyeAdaptation.CachedLightingPreExposure` / `r.Shadow.Virtual.Enable` / `r.Lumen.HardwareRayTracing` | 14.0 / 1 / False | unchanged | — |

> `r.Tonemapper.GrainQuantization` no longer exists in UE 5.9 (film grain is fully driven by the post-process
> volume; intensity is 0). `r.Tonemapper.Sharpen` stays at its default `-1` = “inherit from post-process volume”,
> so `AExoWorldEnvironment::Sharpness` is the single sharpen knob.

### 2.3 `AExoWorldEnvironment` tunables (`Source/ExoWorld/Rendering/ExoWorldEnvironment.h`)

| Category | Tunable | Old | Final |
|---|---|---|---|
| Sun | `SunIntensity` | 60000 lux | 60000 lux |
| Sun | `SunColor` | (1.0, 0.94, 0.84) | **(1.0, 0.92, 0.81)** |
| Sun | `SunPitchDegrees` / `SunYawDegrees` | −38 / 35 | **−32 / 35** |
| Sky | `SkyLightIntensity` | 1.0 | **1.3** |
| Sky | `SkyLowerHemisphereColor` | (0.018, 0.024, 0.04) | **(0.045, 0.06, 0.04)** (moss/turf bounce) |
| Sky | `AtmosphereMieScatteringScale` | 0.004 | **0.0025** |
| Sky | `AtmosphereAerialPerspectiveDistanceScale` | 1.0 | **0.65** |
| Fog | `FogDensity` | 0.0045 | **0.0026** |
| Fog | `FogMaxOpacity` | 0.85 | **0.65** |
| Fog | `FogStartDistanceCm` / `FogCutoffDistanceCm` | 3500 / 22000 | **4500 / 18000** |
| Fog | `FogVolumetricDistanceCm` | 8000 | **5000** |
| Fog | `FogVolumetricScatteringDistribution` / `ExtinctionScale` | 0.6 / 1.0 | **0.55 / 0.8** |
| Fog | `FogVolumetricAlbedo` | (196, 204, 214) | **(204, 213, 224)** |
| Fog | `FogVolumetricStartDistanceCm` | 400 | **800** |
| Post | `AutoExposureMinEV100` / `MaxEV100` | 8.5 / 15.5 | 8.5 / 15.5 |
| Post | `ExposureCompensation` | −0.4 | **−0.5** |
| Post | `BloomIntensity` | 0.35 | **0.15** |
| Post | `VignetteIntensity` | 0.3 | **0.12** |
| Post | `FilmGrainIntensity` | 0.15 | **0.0** |
| Post | `AmbientOcclusionIntensity` | 0.6 | **0.85** |
| Post | `LumenAmbientOcclusionIntensity` (new) | (1.0) | **1.0** (explicit override) |
| Post | `MotionBlurAmount` | 0.0 | 0.0 |
| Post | `LensFlareIntensity` | 0.1 | **0.0** |
| Post | `ColorSaturation` | 1.0 | **1.04** |
| Post | `ColorContrast` | 1.06 | **1.10** |
| Post | `WhiteTemperature` | 6300 | 6300 |
| Post | `Sharpness` (new → `FPostProcessSettings::Sharpen`) | 0.0 | **0.80** |
| Post | `ColorGainShadows` (new) | (1, 1, 1) | **(0.97, 0.99, 1.03)** |
| Post | `ColorGainHighlights` (new) | (1, 1, 1) | **(1.03, 1.01, 0.975)** |

---

## 3. Virtual Shadow Maps — the overflow warning and the page budget

`[VSM] Non-Nanite Marking Job Queue overflow` is raised by `VirtualShadowMapBuildPerPageDrawCommands.usf`: a
64-thread group has a shared queue of `MARKING_JOB_QUEUE_SIZE = 128` “large marking jobs”; one large job is queued
for every non-Nanite instance × clipmap level whose page rectangle needs dirty-flag marking and is larger than
`MAX_SINGLE_THREAD_MARKING_AREA`. Runtime terrain PMC chunks (32 m, several LOD rings) were requested as
coarse-page casters, so one workgroup could exceed the queue and fell back to per-thread marking.

With `r.Shadow.Virtual.NonNanite.IncludeInCoarsePages=0` non-Nanite geometry is removed from the coarse-page request
mask (`Cull.PageFlagMask`): terrain chunks only mark the fine pages that visible pixels request, while nanos
(hemlocks, broadleaf trees, ferns, bushes) keep covering coarse pages.

Result after the change (checked in every `qar_*.log`):

* 1280×720 runs (5 runs, including both final runs, 45 s+ each, several locations): **0 occurrences** of the
  warning.
* The only run where it still appeared once was an accidental 2560×1000 window (2.7× pixels, frame 151): at that
  resolution the visible terrain-chunk page set is large enough to overflow one workgroup once. If it ever shows up
  at higher resolution / review captures, the cheapest mitigations are `r.Shadow.Virtual.ResolutionLodBiasDirectional=0.5`
  or excluding far terrain LOD chunks from shadow casting in `ExoChunkMeshComponent` (World C++, not touched here).

VSM measured cost (`stat gpu`): `ShadowDepths` 2.6–3.2 ms + `ShadowProjection` 0.26–0.32 ms. Disabling VSM at
runtime (`r.Shadow.Virtual.Enable 0`) does **not** help: it falls back to CSM and was 1.2 ms *slower*
(17.19 → 18.41 ms GPU, 57 → 53 FPS). VSM stays on.

---

## 4. Crispness: AA and sharpening findings

**Anti-aliasing comparison** (same forest view, 1280×720, `stat unit` GPU ms; sheets `aa_fore.png`, `aa_mid.png`,
`aa_fol.png` in the QA folder):

| Mode | GPU Time | HUD FPS | Look |
|---|---|---|---|
| TSR (hist 100 %, current) | 17.01–17.12 ms | 57 | Smooth, stable foliage/grass edges, no visible jaggies. |
| TAA (`r.AntiAliasingMethod 2`) | 15.99 ms (−1.1 ms) | 61 | Static frame similar, canopy edges slightly noisier/dottier; higher ghosting/smear risk on wind-animated foliage. |
| FXAA (`r.AntiAliasingMethod 1`) | 15.81 ms (−1.25 ms) | 61 | Crispest static frame but clearly aliased leaf edges → will shimmer in motion. |

**Decision: TSR kept.** The 1.1 ms that TAA would save is not worth the motion-smear risk on the exact foliage-heavy
scene the user complained about; FXAA is rejected for aliasing. `r.ScreenPercentage=100` + TSR history 100 % +
tonemapper sharpen gives the crispness without upscaling.

**TSR history 200 % vs 100 %** (`cmp_fore.png`, `cmp_fol.png`): 200 % raises the Laplacian sharpness metric of the
grass crop by ~45 % (2931 → 4371) and looks a touch crisper, but costs +0.6 ms GPU (54 vs 56 FPS). 100 % + sharpen
0.8 reaches the same perceived crispness for free.

**Tonemapper sharpen sweep** (`r.Tonemapper.Sharpen` 0 / 0.4 / 0.65 / 0.9 / 1.2, sheet `sharp_cmp.png`,
foreground lap-var 1781 / 2512 / 3440 / 4178 / 3364 — the 1.2 sample is wind-noise limited): 0 is visibly soft,
0.4 mild, 0.65 crisp, 0.9 crisp+, 1.2 starts to crunch grass blades (halo/grainy look). **Chosen: 0.80** (between
0.65 and 0.9), baked into `AExoWorldEnvironment::Sharpness`.

**Native resolution proof** (logged by `LogRenderState()` in both final runs and shown by `stat unit`):
`viewport 1280x720`, `dynamicResolutionStatus 1` (= `EDynamicResolutionStatus::Disabled`, enum starts at
`Unsupported = 0`), `r.ScreenPercentage=100`, `Desktop.Mode=2`, `r.DynamicRes.OperationMode=0`,
`RenderRes: 100.0% (1280x720)`.

---

## 5. Measured performance

All numbers in this section come from windowed 1280×720 runs (`QARender*`, seed 12346, `ResetSave=1`) with
`stat unit` / `stat gpu` overlays and HUD FPS (smoothed 1/3 s).

### 5.1 Reference view, before → after

The integrator's before screenshot `qa25c_spawn.png` was taken at seed 12346, Pos −40100, 19300, 1970 "Plains",
HISM 36 / 249 222 instances, 123 121 grass instances, 48 FPS. Both final runs reproduced **the same view** (final2:
HISM 36 / 249 222 inst, grass 123 178 inst).

| | Before (`qa25c_spawn.png`) | After (`final1_spawn.png`, `final2_spawn.png`) |
|---|---|---|
| HUD FPS (3 consecutive reads) | 48 (user-reported 40–46 in forest/spawn) | **65 / 65 / 65** (and 65 in the second fresh run) |
| `stat unit` Frame | — | 15.42 ms |
| `stat unit` Game / Draw / RHIT | — | 3.54 / 15.42 / 1.80 ms (GPU bound) |
| `stat unit` GPU Time | — | **14.91 ms** |
| RenderRes | 1280×720 (implicit 100 %) | 100.0 % (1280×720), explicitly locked |
| VSM overflow warning | 1 per run | 0 |

That is **+35 % FPS** at the identical view (48 → 65), ~+50 % against the 40–46 FPS user report.

Other views in the final runs: forest edge 10 m ahead (Pos −39141, 20259): **68 FPS** (`final2_walk1b.png`);
valley / broadleaf meadow after ~25 m walk (Pos −37987, 21413): **60 FPS** (`final2_walk2c.png`).

### 5.2 `stat gpu` pass breakdown (final config, reference view, GPU Total avg 15.05 ms, max 15.70, 64–65 FPS)

| Pass | Avg ms | | Pass | Avg ms |
|---|---|---|---|---|
| RenderDeferredLighting | 3.25 | | LumenSceneLighting | 0.81 |
| ShadowDepths | 2.64 | | ShadowProjection | 0.26 |
| RenderVelocities | 3.12 (2.36–3.80) | | LumenSceneUpdate | 0.25 |
| LumenScreenProbeGather | 1.61 | | NaniteBasePass | 0.17 |
| Basepass | 1.54 | | Slate UI | 0.14 |
| Postprocessing | 1.44 | | VolumetricFog | 0.08 |
| TemporalSuperResolution | 1.28 | | LumenReflections | 0.09 |
| Lights | 0.94 | | Nanite Streaming / Readback | 0.08 / 0.08 |
| Nanite VisBuffer | 0.86 | | SkyAtmosphereLUTs / DFS / HZB / GPU Scene | 0.06 / 0.06 / 0.05 / 0.04 |

(At the heavier forest-edge view before the last Lumen/VSM tweaks, GPU Total was 16.3–16.4 ms: RenderDeferredLighting
4.05–4.65, ShadowDepths 3.07–3.15, LumenScreenProbeGather 1.79–2.62, RenderVelocities 2.2–2.5, Basepass 1.7–1.8,
Postprocessing 1.4–1.5, TSR 1.25–1.29, Lights 1.1–1.2, LumenSceneLighting 0.9.)

### 5.3 A/B lever table (live console toggles in one process, same heavy forest-edge view; GPU ms via `stat unit`)

| Lever | Change | GPU Time delta | FPS delta | Decision |
|---|---|---|---|---|
| Lumen GI (`r.Lumen.DiffuseIndirect.Allow`) | on → off | **−3.7 ms** (17.12 → 13.42) | 57 → 72 | **Keep ON** — this is the world depth/bounce lighting; largest single cost and the only big remaining lever. |
| Grass (`ExoVegDensity 1 1 0`) | visible → hidden | −1.9 ms (17.13 → 15.24) | 57 → 63 | Not ours — report to integrator (see §6). |
| VSM (`r.Shadow.Virtual.Enable`) | on → off (CSM) | **+1.2 ms** (17.19 → 18.41) | 57 → 53 | Keep VSM ON. |
| TAA instead of TSR | AA 4 → 2 | −1.1 ms (17.08 → 15.99) | 57 → 61 | Not adopted (foliage stability, §4). |
| FXAA instead of TSR | AA 4 → 1 | −1.25 ms (17.08 → 15.81) | 57 → 61 | Not adopted (aliasing). |
| TSR history 200 % | 100 → 200 | +0.6 ms (17.52 → 18.15) | 56 → 54 | Not adopted (sharpen gives crispness cheaper). |
| TSR resurrection | 0 → 1 | ±0.0 | — | Keep 0. |
| Lumen reflections (`r.Lumen.Reflections.Allow`) | on → off | −0.17 ms (17.49 → 17.32) | 56 → 56 | Keep ON (cheap, 0.09–0.23 ms). |
| VSM LOD bias | −0.5 → 0 | −0.45 ms (17.45–17.53 → 17.05–17.10) | 55–56 → 57 | **Adopted (0)**. |
| Lumen SPG `DownsampleFactor` | 16 → 32 | −0.4 ms (17.51 → 17.08) | 55 → 57 | **Adopted (32)**. |
| Lumen `RadianceCache.ProbeResolution` | 32 → 16 | −0.4 ms (17.55 → 17.12) | 55 → 57 | **Adopted (16)**. |
| Combined (three above) | — | Frame 17.99 → **16.68 ms** (GPU 17.45 → 16.17) | 55 → **60** | **Adopted**; A/B crops visually equivalent (`combo_cmp_fore/mid/fol.png` — diff = wind/TSR noise). |
| Lumen `TraceMeshSDFs` | 1 → 0 | −0.6 ms | +2 | **Rejected**: GI/brightness visibly shifts (crop mean 129 → 132), possible canopy light leaks. |
| SPG `TracingOctahedronResolution` | 8 → 6 | −0.06 ms | — | Rejected (no gain). |
| SPG `NumAdaptiveProbes` | 4 → 0 | −0.1 ms | — | Rejected (no gain). |
| ShortRangeAO `DownsampleFactor` | 1 → 2 | ±0.0 | — | Keep 1 (better AO). |
| SMRT rays | 4×2 → 2×1 | ±0.0 | — | Keep 4×2. |
| VSM `MaxPhysicalPages` | 4096 → 2048 | ±0.0 (VRAM −0.3 GB) | — | Keep 4096. |
| Volumetric fog | on → off | −0.06 ms | — | Keep on. |
| SkyLight capture `FreezeAfterCycles` | 4 → 0 | +0.07 ms | — | Keep 4 (free win, no per-frame cube capture). |
| Screen percentage | 100 → 75 (960×540) | −2.9 ms (17.05 → 14.16) | 57 → 68 | **Not adopted** — only +17 % GPU for −44 % pixels: most of the frame is resolution-independent, and the image gets blurry. Clarity stays at 100 %. |

> Measurement note: a headless *chunk* of the first dev process had W+Shift stuck at OS level from an earlier
> tool run (the player was sprinting through the world during early captures). All numbers above were taken with
> keys released and a stationary camera; the first-process captures were only used for the lever table after
> stabilisation, and the final 48 → 65 comparison comes from clean, freshly launched processes.

---

## 6. Remaining bottlenecks & recommendations (for the integrator)

1. **Lumen GI ≈ 3.7 ms GPU** (`LumenScreenProbeGather` 1.6–2.6 ms + `LumenSceneLighting` 0.8–0.9 ms + its part of
   `RenderDeferredLighting`). It is now at High-preset probe density (SPG 32, radiance probes 16, adaptive 4,
   100 probes/frame budget) and kept ON because it is what stops the world from looking flat. Going lower means
   `r.Lumen.TraceMeshSDFs 0` (−0.6 ms, brightness/leak risk) or disabling Lumen GI entirely (72 FPS, flat look).
   No further safe win found in the 100–200 ms-per-pass range.
2. **Grass HISM ≈ 1.9 ms GPU** (123 k instances, 3 grass species × detailed/low comps, plus its share of
   RenderVelocities 2.4–3.1 ms). With VSM already not rendering grass shadows, the remaining cost is pure
   geometry/overdraw + WPO velocities. Recommendations for H/K: trim `GrassFar` 75 m → ~60–65 m or the low-LOD
   share, or lower the detailed radius 28 m → 24–25 m; every −10 % grass instances is ~+0.2 ms. Not changed here
   (vegetation C++ is outside this workstream).
3. **RenderVelocities 2.4–3.1 ms + TSR 1.28 ms**: the velocity pass re-runs WPO foliage/grass/trees and Nanite for
   TSR. Switching to TAA saves 1.1 ms (61 FPS at the heavy view) if more FPS is ever needed at the cost of some
   foliage stability and ghosting risk. FXAA is not recommended.
4. **RenderDeferredLighting 3.3–4.6 ms** and **ShadowDepths 2.6–3.2 ms**: VSM is faster than CSM here; both are
   now at High/Epic-balanced settings (LOD bias 0, SMRT 4×2, non-Nanite coarse pages off). At higher resolutions
   (≥ 1440p) the non-Nanite terrain chunk marking can overflow once → see §3 mitigations.
5. **World/material items seen while testing (not rendering config):**
   * Tall grass in the valley view: the grass player-push field bends blades away within 190 cm of the camera,
     exposing a soft ground patch at grazing angle (`final2_walk2c.png`, bottom-left). If that reads as “blur”,
     lower `PlayerPushRadius`/`PlayerPushStrength` in the grass MPC material or make the turf ground less soft at
     grazing angles (K / G).
   * Sky gaps between foliage still clip to white with the histogram exposure ceiling at 15.5 EV (same as before);
     the white axe head/metal is the weapon material (not part of rendering config).
   * HUD toast “Generating world… Building nearby terrain chunks” stayed visible for minutes in long dev-process
     sessions with `Chunks 282/282 ready | jobs 0` (HUD/gameplay logic, not rendering).
   * During the long dev process, `stat unit` GPU time drifted by ~+0.4 ms over ~15 minutes (thermals/clocks);
     fresh-process numbers are the ones quoted in §5.1.

---

## 7. Screenshots & artifacts

All under `C:\Users\vital\AppData\Local\Temp\opencode\qar\` unless noted. Window captures are 1296×759
(1280×720 client area at (8, 31)).

| File | Content |
|---|---|
| `..\qa25c_spawn.png` | **Before** (integrator): seed 12346, Pos −40100, 19300, 1970, HUD **FPS 48**, soft/grainy. |
| `final1_spawn.png`, `final2_spawn.png` | **After**, identical view: HUD **FPS 65** (two independent fresh runs). |
| `final1_spawn_stat.png` | Same view + `stat unit`: Frame 15.42 ms, Game 3.54, Draw 15.42, RHIT 1.80, GPU 14.91, RenderRes 100.0 % (1280×720). |
| `final1_spawn_statgpu.png`, `final1_spawn_statgpu_crop.png` | Same view + `stat unit` + `stat gpu` (pass table of §5.2). |
| `final2_walk1b.png` | After walking ~10 m to the forest edge: HUD **FPS 68**, crisp leaf shadows on sand, sunlit grass. |
| `final2_walk2b.png`, `final2_walk2c.png`, `final2_walk2c_right.png` | After walking ~25 m into the valley: HUD **FPS 60**; `_right.png` is a 2× crop of the crisp grass/shadows. |
| `final2_walk2c_blur.png` | 2× crop of the soft ground patch exposed by the grass player-push (see §6.5). |
| `ba_full.png`, `ba_grass.png`, `ba_trees.png` | Before/after sheets from the identical spawn view. |
| `aa_fore.png`, `aa_mid.png`, `aa_fol.png` | TSR vs TAA vs FXAA crops. |
| `cmp_fore.png`, `cmp_fol.png` | TSR history 100 % vs 200 % vs TAA crops. |
| `sharp_cmp.png` | Tonemapper sharpen sweep 0 / 0.4 / 0.65 / 0.9 / 1.2. |
| `combo_cmp_fore.png`, `combo_cmp_mid.png`, `combo_cmp_fol.png` | Final Lumen/VSM combo vs pre-combo (crop + ×5 diff). |
| `montage_fps_perf1..6.png`, `montage_fps_combo.png`, `montage_fps_sharp.png` | HUD FPS strips of the console A/B runs. |
| `montage_stat_perf1..6*.png`, `montage_stat_combo.png` | `stat unit` panels of the same runs (GPU/Frame ms). |
| Logs | `C:\Users\vital\AppData\Local\Temp\opencode\qar_final1.log`, `qar_final2.log` (final runs), `qar_m*.log` (dev runs). |

---

## 8. How to tune

* **Sharper / softer image**: `AExoWorldEnvironment::Sharpness` (PPV `Sharpen`; 0.6–0.9 is the sane range) or live
  `r.Tonemapper.Sharpen <x>` in the console (`-1` returns to the PPV value). TSR history 200 % (`r.TSR.History.ScreenPercentage`)
  adds a little more detail at +0.6 ms.
* **Brightness / contrast / sky clipping**: `ExposureCompensation`, `AutoExposureMinEV100/MaxEV100`, `ColorContrast`,
  `ColorGainShadows/Highlights`, `SunIntensity`, `SkyLightIntensity`.
* **Haze / depth**: `FogDensity` (0.002–0.004), `AtmosphereMieScatteringScale` (0.002–0.004),
  `AtmosphereAerialPerspectiveDistanceScale` (0.5–1.0), `FogVolumetricDistanceCm`.
* **Sun angle / shadow length**: `SunPitchDegrees` (−28° … −38°; lower = longer shadows, more modelling) and
  `SunYawDegrees`; runtime `SetTimeOfDay()` / `SetSunRotation()` also re-arms the frozen sky capture.
* **More FPS without touching resolution** (in order of least visual cost): `r.Lumen.ScreenProbeGather.DownsampleFactor 48`
  (~−0.2 ms more), `r.TSR.History.ScreenPercentage` is already 100, `r.AntiAliasingMethod 2` (TAA, −1.1 ms, ghosting
  risk), `r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget 60`, `r.Lumen.Reflections.Allow 0` (−0.17 ms).
  All of these can be tried live through the console and then baked into `[SystemSettings]` in `Config/DefaultEngine.ini`
  (no rebuild needed; only `AExoWorldEnvironment` values need UBT + restart).
* **Verification**: `LogRenderState()` in `Saved`/temp log shows the effective viewport, screen percentage,
  TSR/VSM/Lumen/fog cvars 3 s after world start (`LogExoRender: ExoWorldEnvironment: render state: ...`).
  For live profiling use `stat unit` (Frame/Game/Draw/GPU ms, RenderRes) and `stat gpu` (per-pass ms); a console
  helper used for the A/B runs lives in the temp folder (`agentM_console.py`, `agentM_ab.py`) — it forces the
  English layout before typing, never sends Backspace (empty-input Backspace closes the UE console) and checks the
  console state before closing.
