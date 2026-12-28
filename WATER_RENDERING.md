# ExoWorld — Water Rendering, Underwater Visual, Lake/Waterfall Mist (Stage 3, Agent A4)

Water surface visuals for the Stage 3 water engine: own procedural texture + material pipeline, a chunked
procedural-mesh renderer driven by `UExoWaterSubsystem`, an underwater post-process/fog blend inside
`AExoWorldEnvironment`, and lake/waterfall mist built on the user-supplied `/Game/FogArea` pack.

Status: integrated, Editor build green, windowed 1280×720 verified (seed 12346, 2026-12-28, three passes: first integration,
GO TEST white-out fix, and a second GO TEST pass `QAW*` that replaced the water-mesh generator to remove drop-face
"glass walls", checkerboard patches and the foam dot grid — see §7.1 and §7.6).

Files owned by this workstream:

| File | Purpose |
|---|---|
| `Scripts/water/gen_water_textures.py` | Deterministic (seed 20261228) numpy/Pillow generator for the four original CC0 water textures → `SourceArt/Water/*.png`. |
| `Scripts/water/build_water_assets.py` | UE 5.9 editor-Python pipeline: imports textures to `/Game/Water/Textures/`, builds `/Game/Water/M_ExoWater` (compile-checked), creates `MI_Water_Lake/River/Waterfall`, writes `SourceArt/Water/build_report.json`. |
| `Scripts/water/run_water_assets.ps1` | Serialised runner: waits until no `UnrealEditor*` process has been seen for 10 s, then calls `Scripts/vegetation/run_ue_python.ps1` (which adds `-AllowCommandletRendering`), retries once. |
| `Scripts/water/a4_launch.ps1` | Test helper: launches windowed 1280×720 in a private save slot with a properly quoted `-ExecCmds` list and waits for the first water chunks. |
| `Scripts/water/inspect_fogarea*.py`, `inspect_water_material.py` | Read-only asset probes used to reverse-engineer `/Game/FogArea` and verify `M_ExoWater` wiring. |
| `SourceArt/Water/` | `T_WaterNormal_A/B.png`, `T_WaterFoam.png`, `T_WaterDetail.png`, `README.md`, `gen_report.json`, `build_report.json`. |
| `Content/Water/` | `M_ExoWater`, `MI_Water_Lake`, `MI_Water_River`, `MI_Water_Waterfall`, `Textures/T_Water*`. |
| `Source/ExoWorld/Water/ExoWaterRenderer.h/.cpp` | `AExoWaterWorldActor`, cvars/commands for quality, debug and A/B (`Exo.Water.*`, `ExoWaterQuality`, `ExoWaterRenderStats`). |
| `Source/ExoWorld/Water/ExoWaterAtmosphere.h/.cpp` | `AExoWaterAtmosphere`, cvars `Exo.Water.Mist*`, command `ExoWaterAtmosphereStats`. |
| `Source/ExoWorld/Rendering/ExoWorldEnvironment.h/.cpp` | Underwater query/blend in `Tick`; spawns `AExoWaterWorldActor` + `AExoWaterAtmosphere` in `BeginPlay`; M's Stage 2.5 tuning untouched. |

Run the asset pipeline:

```
powershell -ExecutionPolicy Bypass -File Scripts\water\run_water_assets.ps1
# or directly (it adds -AllowCommandletRendering):
powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\water\build_water_assets.py -LogName build_water
```

---

## 1. Textures (`SourceArt/Water/` → `/Game/Water/Textures/`)

All four maps are original procedural CC0 works (see `SourceArt/Water/README.md`); every map is generated in the
periodic frequency domain (integer wave vectors / spectral noise) or with modulo-wrapped Worley cells, so it
tiles seamlessly. `gen_report.json` records wrap-edge vs interior-neighbour differences (ratio ≈ 1.0 everywhere).

| Texture | Size | UE settings | Contents |
|---|---|---|---|
| `T_WaterNormal_A` | 1024², RGB | `TC_Normalmap`, linear, no alpha, `never_stream`, DirectX green | Large wind swell: 16 integer-wave-vector sum-of-sines components (1–10 cycles/tile, wind-biased ±35°) + band-limited spectral ripple (+22 % slope). RMS slope 0.24. |
| `T_WaterNormal_B` | 512², RGB | `TC_Normalmap`, linear, `never_stream` | Fine cross ripples: isotropic spectral noise centred on 13 cycles/tile with mild crest sharpening, RMS slope 0.26. Second normal layer + waterfall streaks. |
| `T_WaterFoam` | 1024², RGBA | `TC_Default` linear (`SAMPLERTYPE_LINEAR_COLOR`), `never_stream` | **R** Voronoi/Worley foam web (9 + 19 cells, bubble dots, cloud clumping); **G** flow streaks elongated along V (anisotropic spectral noise, rank-equalised); **B** soft cloud breakup; **A** caustic-style thin wisps (zero-crossing ridges of two low-frequency fields). |
| `T_WaterDetail` | 512², RGB | `TC_Default` linear, `never_stream` | **R** low-frequency cloud (UV distortion); **G** mid-frequency noise; **B** high-frequency sparkle peaks (top 28 % of rank-equalised noise, squared). |

No external downloads are needed; optional Poly Haven / ambientCG replacement notes are in `SourceArt/Water/README.md`.

---

## 2. Material `/Game/Water/M_ExoWater`

Settings: **Translucent**, **DefaultLit**, **`TLM_Surface`**, **TwoSided**, `RefractionMethod = RM_IndexOfRefraction`
(physical IOR), SSR on, front-layer translucency off, `CastDynamicShadowAsMasked` off. The PMCs never cast shadows.

Compile result (`SourceArt/Water/build_report.json`, UE 5.9 commandlet with `-AllowCommandletRendering`):
**0 error expressions**; pixel shader instructions **1562**, vertex instructions **353**, pixel texture samples **8**,
vertex texture samples **3**, 4 unique texture parameters (NormalA 1024² BC5, NormalB 512² BC5, Foam 1024² BC3,
Detail 512²).

### 2.1 Graph (data flow)

```
UV0, UV1, UV2, VertexColor(R,G,B,A), VertexNormalWS, Time
   │
   ├─ UV builders (Custom HLSL):
   │    UV_A  = UV0*WaveScale − (FlowDir + perp*0.22) · SpeedA·t·(0.55 + SpeedScale·Speed01·FlowStrength)
   │    UV_B  = UV0*WaveScale*1.93 + (0.137,0.291) − dir2 · SpeedB·t·(0.55 + SpeedScale·Speed01·FlowStrength)
   │            dir2 = normalize(perp*0.85 + FlowDir*0.35)          (≈67° off the flow axis)
   │    UV_W0 = UV0*(WaveScale*0.85, WaveScale*0.42) − (0, SpeedB*2.1 + SpeedScale·Speed01·SpeedA*2.6)·t
   │    UV_W1 = UV0*(WaveScale*1.55, WaveScale*0.85) + (0.41,0.67) − (0, SpeedA*3.2 + SpeedScale·Speed01·SpeedB*2.4)·t
   │    UV_D  = UV0*DetailScale − FlowDir·t·(0.02 + 0.05·SpeedScale·Speed01)
   │    UV_F  = lerp(UV0*FoamScale − FlowDir·t·(0.02+0.09·SpeedScale·Speed01),           // flat water
   │                 UV0*(FoamScale*1.1, FoamScale*0.6) − (0, t·(0.20+0.35·SpeedScale·Speed01)), VC.G)   // waterfalls
   │    UV_FF = lerp((dot(UV0,perp)·FoamScale·2.4, dot(UV0,FlowDir)·FoamScale·0.55),       // flat: streak basis rotated to flow
   │                 (UV0.x·FoamScale·0.90, UV0.y·FoamScale·1.30), VC.G) − (0, t·(0.06+0.70·SpeedScale·Speed01+0.45·VC.G))
   │
   ├─ DetailTex(UV_D) → distortion = (Detail.rg−0.5)·WaveDistort + (Detail.gb−0.5)·WaveDistort·0.35
   │                    UV_A2 = UV_A + distortion, UV_B2 = UV_B + distortion
   │
   ├─ NormalATex(UV_A2), NormalBTex(UV_B2), NormalATex(UV_W0), NormalBTex(UV_W1)
   │    ── Custom "Water World Normal" ─► MP_NORMAL
   │    flat:      n = normalize(a.xy·Str + b.xy·StrB·SecondLayer,  sqrt(1 − 0.5·|xy|²))
   │    waterfall: nf = normalize(VertexNormalWS + up*0.0001);  refAxis = |WN.z| > 0.7 ? X : up   ← NaN guard (see §7.1)
   │               T = normalize(cross(refAxis, nf)); B = cross(nf, T)
   │               nW = normalize(nf·(1+0.3·aw.z) + T·wxy.x + B·(wxy.y*1.35)),  wxy = aw.xy·Str·1.15 + bw.xy·StrB·SecondLayer
   │    result = normalize(lerp(nFlat, nW, VertexColor.G))
   │
   ├─ Fresnel = (1 − saturate(dot(N, Parameters.CameraVector)))^4
   │
   ├─ FoamTex(UV_F)=FoamS, FoamTex(UV_FF)=FoamFlow (RGBA: R web, G streaks, B cloud, A caustic)
   │    Foam = saturate(FoamStrength · max(edgeFoam·(1−0.65·wf), streak, lace, wfFoam))
   │      edgeFoam  = smoothstep(0.24,0.74, saturate(VC.R·1.30·EdgeStrength − 0.52 + (FoamS.r−0.42)·0.85 + (FoamS.b−0.5)·0.70))
   │      flowing   = saturate((saturate(Speed01) − 0.20) · 2.2)      // 0 below 40 cm/s, 1 from ~97 cm/s
   │      flowAmt   = flowing · saturate(0.85 + 0.15·VC.B)            // calm lakes get NO flow foam
   │      streak    = smoothstep(FlowFoamThreshold, 0.97, FoamFlow.g·(0.55 + 0.45·FoamFlow.r)) · flowAmt
   │      lace      = smoothstep(0.68, 0.97, FoamS.a) · flowAmt · 0.40
   │      wfFoam    = wf · smoothstep(0.22, 0.92, 0.34 + 0.34·FoamFlow.g + 0.42·(FoamS.r−0.35) + 0.30·FoamS.a + 0.30·(FoamS.b−0.5))
   │
   ├─ DepthFade(FadeDistance=DepthFadeDistance) ─► DF (0..1)
   │
   ├─ BaseColor = lerp(lerp(TintShallow, TintDeep, 1 − exp(−saturate(DepthM/AbsorptionDepth)·2.8)) · (0.86 + 0.28·cloud),
   │                   FoamColor·(0.78+0.22·cloud), Foam)      (+ lift toward TintShallow·1.15 on waterfall faces, wf·0.55)
   │
   ├─ Opacity = lerp(op·DF, 1, saturate(Foam·1.15))
   │    op = BaseOpacity·lerp(0.62, 1.0, saturate(DepthM/0.65));  lerp(op, 0.94, Foam);  lerp(op, max(op, 0.80), Fres·0.20)
   │
   ├─ Roughness = lerp(Roughness, FoamRoughness, Foam)        (0.115–0.14 clear → 0.50 foam)
   ├─ Specular  = lerp(Specular, 0.12, Foam)                  (clear 0.28–0.32 = weak dielectric F0 ≈ 0.022–0.026)
   ├─ Emissive  = FoamColor·Foam·FoamEmissive (0) + FoamColor·Spark·(0.15+0.85·Fres)·(1−0.7·wf)·SparkleStrength·0.010
   └─ Refraction = RefractionStrength (1.33 IOR; 1.0 on Low quality / fully off on DebugFlat)
```

### 2.2 Parameter values (`MI_Water_*`, final after the glare fix)

| Parameter | Master | Lake | River | Waterfall |
|---|---:|---:|---:|---:|
| `TintShallow` (RGB) | (0.020, 0.17, 0.18) | (0.020, 0.180, 0.190) | (0.030, 0.190, 0.165) | (0.16, 0.27, 0.28) |
| `TintDeep` (RGB) | (0.004, 0.03, 0.05) | (0.004, 0.030, 0.055) | (0.007, 0.045, 0.040) | (0.05, 0.09, 0.11) |
| `FoamColor` (RGB, master) | (0.82, 0.87, 0.90) | — | — | — |
| `WaveScale` | 0.05 | 0.045 | 0.10 | 0.12 |
| `WaveSpeedA` / `WaveSpeedB` | 0.06 / 0.09 | 0.05 / 0.08 | 0.10 / 0.15 | 0.35 / 0.50 |
| `SpeedScale` / `FlowStrength` | 0.7 / 0.5 | 0.6 / 0.35 | 1.0 / 1.15 | 1.0 / 1.2 |
| `NormalStrength` / `NormalStrengthB` | 0.55 / 0.34 | 0.55 / 0.34 | 0.78 / 0.48 | 0.95 / 0.65 |
| `SecondLayerStrength` | 1.0 | 1.0 | 1.0 | 1.0 |
| `WaveDistort` / `DetailScale` | 0.035 / 0.06 | 0.035 / 0.05 | 0.04 / 0.08 | 0.05 / 0.10 |
| `SparkleStrength` | 0.2 | 0.15 | 0.20 | 0.25 |
| `AbsorptionDepth` | 4.0 | 4.0 | 1.1 | 0.9 |
| `BaseOpacity` | 0.72 | 0.74 | 0.84 | 0.80 |
| `FoamStrength` | 0.70 | 0.55 | 0.70 | 0.85 |
| `FoamScale` | 0.32 | 0.32 | 0.60 | 0.85 |
| `FoamEdgeStrength` | 1.0 | 1.0 | 1.0 | 1.0 |
| `FlowFoamThreshold` | 0.58 | 0.58 | 0.64 | 0.45 |
| `Roughness` / `FoamRoughness` | 0.13 / 0.50 | 0.115 / 0.50 | 0.14 / 0.50 | 0.22 / 0.50 |
| `Specular` | 0.32 | 0.32 | 0.32 | 0.28 |
| `RefractionStrength` | 1.33 | 1.33 | 1.33 | 1.33 |
| `DepthFadeDistance` | 14 cm | 16 | 12 | 10 |
| `FoamEmissive` | 0.0 | 0.0 | 0.0 | 0.0 |

Notes:

* Translucent + `TLM_Surface` + physical refraction was chosen over SingleLayerWater: it compiled cleanly in the
  headless commandlet and works with arbitrary PMC geometry (waterfalls, submerged camera). Lumen front-layer
  reflections are off project-wide (Agent M), so sky/sun response comes from the lit specular lobe + SSR.
* Refraction bends the opaque scene behind the surface using the perturbed normal; `DepthFade` fades the clear
  water body into banks while foam is exempt (`lerp(op·DF, 1, Foam·1.15)`) so the shoreline foam line hides the seam.
* No WPO; all motion is the two scrolling normal layers + UV distortion, so PMC bounds and TSR velocities are trivial.

---

## 3. Mesh generation contract (`AExoWaterWorldActor`, `ExoWaterRenderer.h/.cpp`)

One `AExoWaterWorldActor` per rendered world (spawned locally by `AExoWorldEnvironment::BeginPlay` →
`EnsureForWorld`; null on dedicated servers / `!FApp::CanEverRender()`; never replicated). It owns one
`UProceduralMeshComponent` per 32 m XY chunk column (movable, NoCollision, no shadows/decals, RF_Transient) with
three sections: **0 Lake** (`MI_Water_Lake`), **1 River** (`MI_Water_River`), **2 Waterfall** (`MI_Water_Waterfall`).

### 3.1 Per-vertex attributes

| Attribute | Flat quads | Waterfall drop quads |
|---|---|---|
| Position | `(X, Y, Z_vertex)` world cm | `(edge X/Y, Z)` from high surface `Ztop` down to `Zbot` |
| `UV0` | `(X/100, Y/100)` world metres | `(horizontal metres along the edge, −Z/100)` — V grows downward |
| `UV1` | Flow direction XY unit (calm lake = drift `(0.94, 0.342)`) | Horizontal flow dir of the high column (fallback = face outward normal) |
| `UV2` | `(clamp(SpeedCmS/200, 0, 1), column depth in metres)` | same, from the high column |
| `VertexColor.R` | `ShallowFoam01`: 1 at waterline rim, at waterfall lips, and shallow-depth ramp `1 − depth/0.45 m` | 1 |
| `VertexColor.G` | 0 (`Waterfall01`) | 1 |
| `VertexColor.B` | `BodyType01`: share of adjacent columns with Stream/River/Waterfall body | 1 |
| `VertexColor.A` | 1 | 1 |
| Normal / Tangent | `(0,0,1)` / `(1,0,0)` | horizontal outward / along-edge |
| Winding | `(v00, v01, v10)`, `(v10, v01, v11)` → front `+Z` | `(A0, B0, A1)`, `(A1, B0, B1)` → front = outward normal |

The material is two-sided (surface visible from below). All arrays are per-quad (4 vertices, 2 triangles).

### 3.2 Column extraction, smoothing & waterfall faces (rewritten in the QAW pass)

1. `CollectCellsInBox(FBox((X0−200, Y0−200, −1e6), (X0+3400, Y0+3400, +1e6)))` → live `FExoWaterCellView`s for the
   chunk **+ a 2 m margin** (36 × 36 columns, local `-2..33`).
2. Topmost cell with `Fill > 0.02` per XY column (max `SurfaceZcm`) supplies surface Z, depth, velocity, body type,
   `bWaterfall`, and `bFlowingBody` (Stream / River / Waterfall).
3. **Extended vertex grid 35 × 35** (local vertex coords `-1..33`, `v = i + 1`): raw `Z` = mean of the wet columns
   touching the vertex (2×2 block), flow dir / speed / depth / colours averaged over the same columns. `ShallowFoam01`
   = 1 for rim vertices (some touching column dry), waterfall-lip columns, and the shallow-depth ramp.
4. **3×3 smoothing pass** over the extended grid: `Z_smooth = (2·Z + Σ Z of wet 4-neighbours) / (2 + count)`.
   Deterministic from column data only; the 2-cell margin covers the full kernel, so two chunks compute
   **bit-identical border heights** → one continuous sheet, no cracks, no per-cell height steps.
5. Flat quads: chunk cell `(I,J)` uses chunk vertices `(I..I+1, J..J+1)` = extended indices `(I+1..I+2, J+1..J+2)`.
   Emitted when **≥ 2 of 4 corners are wet**; dry corners are clamped to the mean height/attributes of the quad's wet
   corners and flagged `ShallowFoam01 = 1`, so shoreline quads tuck ~0.5–1 m under the bank. `DepthFade` + the shore
   foam hide the waterline; **no vertical geometry is generated for ordinary shorelines / level steps**.
6. **Section choice is per column body**, not per speed: a cell takes section River only when its own column is a
   `bFlowingBody` (or `bWaterfall`) column, shoreline quads of dry cells take the wet-corner majority. No lake/river
   material alternation between neighbouring cells → no checkerboard patches.
7. **Waterfall drop faces (rewritten):** emitted **only** by columns where the simulation flagged the top cell
   `bWaterfall` (`CF_Waterfall`: a cell actually falling into air below, or spilling laterally over a large head).
   Per chunk cell × 4 neighbours (margin included → owned by the chunk containing the high column):
   * lower neighbour wet: emit only when `Z_A − Z_B > 45 cm`; top = `Z_A`, bottom = `max(Z_B − 15 cm, Z_A − 450 cm)`
     (15 cm tuck; **height capped at 450 cm**);
   * lower neighbour dry/air: only for `bWaterfall` columns, bottom = `Z_A − clamp(depth + 40, 100, 350)` cm (never
     down to the bed / world origin);
   * drops ≥ 150 cm (to the lower surface) become `FExoWaterfallMarker`s → `ExoWaterAtmosphere` waterfall wisps;
   * only waterfall columns (and their rim neighbors via `bLipFoam`) get the lip foam hint.
   Calm lake rims, partial-fill differences between simulation cells, `35–100 cm` level steps, fast-but-not-falling
   water and the edge of the active region therefore produce **zero** vertical quads (these were the "glass wall",
   checkerboard cubes, horizontal slab rows and dark slabs in the previous screenshots).
8. Sections with triangles are uploaded via `CreateMeshSection_LinearColor(..., bCreateCollision=false,
   bSRGBConversion=false)`; empty sections are cleared; empty chunks clear all sections (component kept pooled).

### 3.3 Update loop / chunk pool

`Tick` → `UpdateFromWater(Water)` (tick 0.1 s High, 0.2 s Low, 0.066 s Ultra):

1. Syncs `Exo.Water.Quality`, `Exo.Water.RenderRadius`, `Exo.Water.Render`, debug cvars (§3.5).
2. `!Water.IsWorldInitialized()` → `ClearAll()`.
3. Focus chunk = `floor(GetFocusCm().xy / 3200)`; when it changes, all chunks in the `(2R+1)²` square
   (R = 2 → 25 chunks, 160 m) are queued and chunks outside are destroyed (pool ≤ 25).
4. `DrainDirtyRenderRegions()` → dirty XY chunk columns inside the radius are queued.
5. **Throttled budgeted rebuild:** at most 2 chunks per tick (1 on Low); a chunk already rebuilt within the last
   `MinInterval` (0.10 s Ultra / 0.14 s High / 0.20 s Medium / 0.35 s Low) stays queued so flowing water does not
   recreate its PMC scene proxy every 0.1 s tick.
6. Logs: first mesh, first non-empty geometry per chunk (`chunk (cx,cy) built: lake V/T z[..], river …, waterfall …,
   markers N`), lakes within 300 m of focus, 10 s summaries, on-demand `ExoWaterRenderStats`.

### 3.4 Quality presets (`Exo.Water.Quality` / `ExoWaterQuality <0..3>`)

| Level | Name | Second normal layer | NormalStrength × | Sparkle × | RefractionStrength | Tick | Chunk budget |
|---|---|---|---:|---:|---:|---:|---:|
| 0 | Low | off | 0.85 | 0.20 | 1.0 (no bend) | 0.20 s | 1 (throttle 0.35 s) |
| 1 | Medium | on | 0.95 | 0.60 | 1.33 | 0.10 s | 2 (0.20 s) |
| 2 | **High (default)** | on | 1.00 | 1.00 | 1.33 | 0.10 s | 2 (0.14 s) |
| 3 | Ultra | on | 1.10 | 1.35 | 1.35 | 0.066 s | 2 (0.10 s) |

`Exo.Water.RenderRadius` (0..3, default 2) changes visible chunk count (1, 9, 25, 49).

### 3.5 Extra cvars (A/B performance, diagnostics, tuning)

| CVar | Default | Meaning |
|---|---|---|
| `Exo.Water.Render` | 1 | 0 hides/clears all water meshes (simulation keeps running) — water-on vs water-off FPS A/B. |
| `Exo.Water.Mist` | 1 | 0 disables the `/Game/FogArea` mist pool. |
| `Exo.Water.Sections` | 7 | Bitmask of rendered sections: 1 lake flats, 2 river flats, 4 waterfall faces. |
| `Exo.Water.DebugFlat` | 0 | 1 = fully rough, zero-specular, opaque, no normal maps/foam/refraction/emissive water (isolates glare sources). |
| `Exo.Water.Specular` / `.Roughness` / `.Foam` / `.Opacity` | -1 | `>= 0` overrides the corresponding scalar on all 3 MIDs. |
| `Exo.Water.Refraction` | 1 | 0 forces IOR 1.0 (no bend). |
| `Exo.Water.DebugUnderwaterCm` / `Exo.Water.DebugUnderwaterPulse` | 0 / 0 | Simulates camera submersion of N cm for underwater visual tests; with Pulse = 1 the force is released after 60 s of world time (verifies restore). |
| `Exo.Water.MistDensity` / `MistEmissive` / `MistCoverage` | -1 | Runtime overrides for the BP_FogArea data (see §6). |
| `ExoWaterQuality [0..3]`, `ExoWaterRenderStats`, `ExoWaterAtmosphereStats` | — | Console commands. |

`-ExecCmds` works for these at launch (e.g. `-ExecCmds="Exo.Water.Mist 0,ExoWaterLake"`); quote the whole argument.
The temporary pawn-teleport helper `ExoWaterCam` used for screenshot vantages during GO TEST has been removed.

---

## 4. Underwater visual (`AExoWorldEnvironment`)

Every frame (`Tick` → `UpdateUnderwater`): camera from `PlayerCameraManager` → `QueryWaterAt(camera)`; when
`bInWater && SubmersionCm > 0`: `TargetBlend = SmoothStep(0, 25 cm, SubmersionCm)`, `TargetDepth = SubmersionCm`.
Blend slews at 0.25 s; `IsCameraUnderwater()` exposes the raw state; toggles and restore are logged:
`ExoWorldEnvironment: camera UNDERWATER …`, `camera ABOVE water …`, `underwater overrides restored to the static
baseline (fog density 0.0026, falloff 0.200, maxOpacity 0.65, start 4500 cm, skylight 1.30, saturation 1.04,
contrast 1.10, vignette 0.12, bias -0.50)`.

| Target | Above water (static) | Underwater (blend = 1) |
|---|---|---|
| PPV `SceneColorTint` | override off (white) | `(0.55, 0.85, 0.80)` subtle teal-green |
| PPV `ColorSaturation` | 1.04 | × 0.72 |
| PPV `ColorContrast` | 1.10 | × 0.86 |
| PPV `VignetteIntensity` | 0.12 | 0.48 |
| PPV `AutoExposureBias` | −0.5 EV | −0.85 EV |
| PPV `BloomIntensity` | 0.15 | 0.27 |
| PPV `Sharpen` | 0.8 | × 0.65 |
| Height fog density | 0.0026 | `clamp(0.35 + 0.10·depth_m, 0.35, 1.25)` (transmittance = 2^(−density/1000·cm): ≈70 % visible at 20 m at the surface, ≈52 % at 10 m at 6 m depth) |
| Fog height falloff / max opacity / start | 0.2 /m, 0.65, 4500 cm | 0.004 /m, 1.0, 60 cm |
| Fog inscattering / volumetric albedo | captured baseline | `(0.08, 0.30, 0.32)` / `(120, 200, 195)` |
| SkyLight intensity | 1.3 | × 0.35 |

All tunables are `ExoWorld|Underwater` UPROPERTYs. Verified via `Exo.Water.DebugUnderwaterCm 180` +
`DebugUnderwaterPulse 1`: log toggled UNDERWATER at frame 1 and restored at world time 60 s; screenshots
`Docs/Screenshots/water_underwater.png` / `water_underwater_restored.png`. Natural in-game submersion requires
water deeper than the ~1.5 m eye height; the shallow lake near (-22.7 km, -0.7 km) is only ≈0.8–1.0 m deep, so the
pulse hook was used rather than walking on the lake bed.

---

## 5. Renderer ↔ subsystem API

Only the published contract (`Water/ExoWaterSimulation.h`) is used: `Get(this)`, `IsWorldInitialized()`,
`GetFocusCm()`, `DrainDirtyRenderRegions`, `CollectCellsInBox`, plus `CollectLakesInBox`, `GetSeed`, `GetStats`.
`DrainDirtyRenderRegions` returns 3D chunk coords (only X/Y used). Known model limits: single-valued surface per XY
(topmost water column only); region-edge wet columns read as a shoreline (foam ring at the active-radius edge);
cells with `Fill ≤ 0.02` ignored.

---

## 6. Lake / waterfall mist via `/Game/FogArea` (user-supplied pack)

### 6.1 Pack facts (measured)

* Generated class **`/Game/FogArea/Blueprints/BP_FogArea.BP_FogArea_C`** (parent `Actor`, loaded via
  `LoadClass<AActor>(nullptr, "/Game/FogArea/Blueprints/BP_FogArea.BP_FogArea_C")`).
* CDO has no components; at spawn the BP creates one **`StaticMeshComponent 'Mesh'`** (Static mobility by default)
  with a dynamic instance `MID_M_FogArea_0` of `/Game/FogArea/Materials/M_FogArea` (Volume domain, Additive,
  DefaultLit, Blendable Location SceneColorAfterTonemapping). **The mesh is a 1 m sphere: bounds extent = 50 cm at
  actor scale 1** (diagnostic log: scale 29.72 → extent 1486 cm). `box_shape = false` → sphere variant.
* BP data functions: `SetGeneralData`, `SetNoiseData`, `SetShaftsData`, `SetShadowsData`, `SetShapeData`,
  `SetDistanceFieldData` (BlueprintCallable). `SetGeneralData` is called from C++ via `ProcessEvent` with a
  reflection-built `S_FogAreaGeneral` (fields matched case/underscore-insensitively).

### 6.2 `AExoWaterAtmosphere` implementation

* Spawned locally by `AExoWorldEnvironment::BeginPlay` → `EnsureForWorld` (null on dedicated server / null RHI),
  1 Hz tick, visual only.
* Targets: up to 2 waterfall wisps from the strongest `FExoWaterfallMarker`s within 150 m (markers closer than
  4.5 m merged so one fall gets one wisp) + lakes from `CollectLakesInBox` (fallback `ExoHydrology::CollectLakesInBox`)
  within 150 m, radius ≥ 7 m, sorted by distance, filling the 6 pool slots.
* **Scale (fixed during GO TEST):** actor scale = radius / `MistMeshBaseRadiusCm` (50 cm). Lakes:
  `clamp(RadiusCm · 0.85 / 50, 2, 80)` → the 17.5 m lake gets scale **29.7** (14.9 m mist radius). Waterfall wisps:
  `300 / 50 = 6` (3 m radius puff, +130 cm above the plunge lip). The original task formula `radius/500`
  assumed a 10 m base mesh and produced 1.75 m puffs — invisible, hence the "mist not visible" symptom.
* Pool of `FExoWaterMistSlot` (UPROPERTY): dedupe by target id, reuse only empty/fully faded slots (never steal
  visible mist), fade-in/out by uniform scale × alpha (0→1 over 2 s) + `SetActorHiddenInGame`, snap hidden on
  retarget. Out-of-radius actors fade out and are released.
* **Mobility warning fix:** after spawning, every scene component is switched to `Movable` before the first
  move/scale → the `PIE: Warning: … Mesh has to be 'Movable' if you'd like to move` spam is gone (verified in
  logs: 0 occurrences in all GO TEST runs).
* **Data tuning** (`SetGeneralData`): `Density = FogDataDensity (0.75) · strength`, `EmissiveColor =
  (0.050, 0.068, 0.080)` (cool morning mist), `BaseColor = (0.88, 0.94, 1.0)`, `WindSpeed = 0.55`, `MaskMargin = 3`;
  all other pack data (noise, shafts, shadows, shape, distance field) left at pack defaults. Verified via
  `LogSlotDiagnostics`: MID `Density=0.750` (wisps) / `0.435` (lake, strength 0.58), `Emissive=(0.050,0.068,0.080)`,
  `Base=(0.88,0.94,1.00)`, bounds as expected.
* Runtime knobs: `Exo.Water.Mist 0/1`, `Exo.Water.MistRadius`, `Exo.Water.MistDensity`, `Exo.Water.MistEmissive`
  (multiplier), `Exo.Water.MistCoverage`. `ExoWaterAtmosphereStats` prints the pool; the first 20 s log dumps one
  diagnostic line per slot (actor, hidden, scale, component, world bounds, material, MID parameters).

---

## 7. GO TEST results (windowed 1280×720, seed 12346, RTX 2070 SUPER QA machine, 2026-12-28)

### 7.1 White-out diagnosis (what actually caused it)

Symptom: starting the QA river run (`ExoWaterRiver`) the view went white within a few seconds; `qa3b_river.png`
showed a white bloom blob; our lake/river tests showed the whole screen washing out to pure white with bloom on.

Evidence chain:

1. `Exo.Water.Mist 0` did not remove it; `Exo.Water.Render 0` (water PMCs destroyed) removed it completely →
   the source was the water mesh.
2. `Exo.Water.DebugFlat 1` and `Exo.Water.Opacity 0.02` did **not** change the white blob → the MID parameters
   were irrelevant; the water pixels were not producing sane PBR values.
3. `r.BloomQuality 0` removed the huge white cloud but left salt-and-pepper black/white pixels on the water region
   → NaN/Inf pixels in the water surface feeding the bloom pyramid (NaN → bloom spreads to a screen-covering
   white veil).
4. Material inspection (`inspect_water_material.py`) confirmed wiring was correct; the NaN was in
   `HLSL_NORMALS`: on flat quads `VertexNormalWS = (0,0,1)`, so `T = normalize(cross(up, nf))` normalized the
   **zero vector**, producing NaN in `nWf`, and `lerp(nFlat, nWf, 0)` propagates NaN. Every flat water quad was
   NaN.
5. Two independent secondary contributors were also addressed:
   * `HLSL_NORMALS` NaN guard: `refAxis = |WN.z| > 0.7 ? (1,0,0) : up` → `cross(refAxis, nf)` is never zero.
   * Geometry bug: shoreline quads with 2–3 wet corners assigned `Z = 0` to dry corners (cliff-down-to-origin
     triangles); dry corners are now clamped to the mean of the quad's wet corners.
   * Water glare hardening (kept so the watered surface can never blow out like a mirror under the 60000-lux
     sun): clear-water Specular 0.72 → 0.32 (F0 ≈ 0.026), Roughness 0.03 → 0.115–0.14 (lake/river) / 0.22
     (waterfall), FoamRoughness 0.42 → 0.50, FoamEmissive 0.015–0.035 → 0, emissive sparkle term ×0.010
     (negligible), Fresnel opacity boost capped at 0.82 with weight 0.25, foam colour (0.82, 0.87, 0.90).
     Tint colours were re-tuned afterwards (richer, darker: TintShallow (0.02, 0.18, 0.19) lake / (0.03, 0.18, 0.16)
     river, BaseOpacity 0.74/0.82) so the water is **not** dull after the fix.
   * The wet-terrain white glare visible in `qa3b_river.png` (terrain `M_ExoMaster` wetness: mirror glint from
     roughness ×0.45) was fixed separately by Agent G (`Content/Materials/M_ExoMaster.uasset` updated 11:36:54).
   * Waterfall foam UV fix: on drop faces `dot(UV0, FlowDir)` is ~0 (FlowDir is horizontal, UV0.y is vertical),
     so the streak layer collapsed to a constant row (white barcode). `UV_F`/`UV_FF` now have a dedicated
     waterfall branch keyed on `VertexColor.G` that scrolls down the fall; `wfFoam` mixes streak + bubble web +
     caustic lace instead of a flat white sheet.

### 7.2 Measured performance

HUD FPS (smoothed, same camera pose, private save slot, after chunks settled, GPU-exclusive runs of the first GO TEST
pass); water/mist A/B via launch cvars:

| View | Water + Mist | Water, Mist 0 | Water hidden (`Exo.Water.Render 0`) |
|---|---:|---:|---:|
| River stream from the bank (old canyon spot) | **80, 83** | — | **85, 85** |
| Lake shore overlook (old lake spot) | **87, 87** | **87, 88** | **89, 89** |
| Lake water-level view | **89–90** | — | — |

* Water surface + mist cost ≈ **2–5 FPS** (~0.3–0.7 ms) at these views; mist alone is within HUD noise (0–1 FPS).
* Renderer update time (`ExoWaterRender` logs): `lastMs` 0.5–1.7 ms, `peakMs` 1.1–2.8 ms when chunks rebuild,
  ≈0.06 ms idle; 4–6 active chunks with 1.1–4.6 k triangles; rebuild throttle ≈1 rebuild per chunk per 0.14 s.
* `AExoWaterAtmosphere::UpdateAtmosphere`: 0.25–1.0 ms per 1 Hz tick (1–6 slots).
* **QAW pass note (shared QA machine):** the second screenshot pass ran while other agents repeatedly ran their own
  windowed games and self-tests on the same GPU; HUD FPS in the QAW captures therefore reads 33–42 at the lake
  (two windowed games at once) and 79–85 at the river canyon when the GPU was free (QAW3/QAW6 logs). The geometry
  change removed triangles (no drop-face walls), so the clean-pass A/B table above remains the best estimate of the
  water cost (~2–5 FPS).
* **FPS-risk items** (cvars): full-screen coverage at Low (`ExoWaterQuality 0`) still uses the same translucent shader;
  `Exo.Water.RenderRadius 1` cuts chunks 25 → 9; `Exo.Water.Mist 0` removes the BP fog cost.

### 7.3 Screenshots (`Docs/Screenshots/`, QAW pass — current final geometry)

| File | Content |
|---|---|
| `water_lake_mist_final.png` | Final build (`QAW7`, `ExoWaterLake`): turquoise lagoon from the shore — one smooth continuous sheet, depth colour ramp, soft shoreline foam, tree shadows on the water, subtle `BP_FogArea` mist over the lake. No vertical slabs, no checkerboard, no slab bars. |
| `water_lake_surface.png` / `water_lake_shore_view.png` | Same run, mouse-look left: water surface at close range, foam wisps at the waterline where the sheet meets the sand. |
| `water_lake_crop.png` | Crop of the lagoon surface: smooth waves, depth gradient, clean bank intersection. |
| `water_lake_shore_foam_crop.png` | 1.75× crop of the shoreline: lacy shore foam, clean waterline (no drop faces). |
| `water_river_stream.png` | Final geometry, canyon stream (`QAW6`): clear shallow stream in the re-carved sandy gully, smooth sheet following the bed, foam lacing at the edges, no dot-grid foam, no jagged shore quads. |
| `water_river_crop.png` | 2.5× crop: transparent shallow water over sand, deeper green run at the far end, shore foam. |
| `water_underwater.png` / `water_underwater_restored.png` | Underwater tint/fog via `Exo.Water.DebugUnderwaterCm 180` and the restored static view after the 60 s pulse release (first GO TEST pass; underwater code unchanged). |

Superseded / diagnostic captures in `C:\Users\vital\AppData\Local\Temp\opencode\`: `qa3b_river.png` (integrator before
shot, white bloom), `a4_*` (first GO TEST pass incl. DebugFlat/Opacity tests, mist scale fix, underwater pulse, FPS
HUD strips), `qaw1_*`/`qaw2_*`/`qaw3_*`/`qaw4_*`/`qaw5_*`/`qaw6_*`/`qaw7_*` (QAW pass captures, incl. `qaw5_lake_*`,
`qaw6_river_a*`, `qaw7_hud_sheet.png`, `qaw3_river_*`).

### 7.4 Log verification

* No `Mobility … has to be 'Movable'` warnings in any run; no `LogExoRender` errors or warnings; no runtime material
  errors.
* Geometry diagnostics (QAW pass): lake chunks report `waterfall 0 v/0 t` (one 2-face sim-flagged cascade at the
  lagoon: `waterfall 8 v/4 t, markers 0`), lake/river Z ranges within a few cm (`river 556 v … z[1183..1194]`),
  `waterfalls=0` markers → atmosphere spawns only the lake mist sphere (`scale 15.35`, bounds extent 767 cm for the
  9 m lake). The old `waterfalls=47` / giant Z-range fall curtains are gone.
* `ExoWorldEnvironment: camera UNDERWATER / ABOVE water / overrides restored` verified in the first GO TEST pass.
* The final Editor build (after removing the temporary `ExoWaterCam` helper) was verified in run `QAW7`
  (`QAW7`, `ExoWaterLake`, PID identified by save slot; log has no ExoWater/ExoRender errors).

### 7.6 Second GO TEST pass (QAW) — water mesh geometry, foam & shoreline fix

Review of the first pass screenshots (`water_lake_mist_final.png`, `water_river_stream.png`) found: a huge vertical
"glass wall" of translucent cubes on the lake's right side, a checkerboard of square patches on the water surface,
long horizontal white slab bars in the background, a dark slab at top centre, and a flat grey river strip with a
regular dotted foam grid and jagged shore quads. Root causes and fixes (all in `ExoWaterRenderer.cpp` +
`Scripts/water/build_water_assets.py`):

| Symptom | Cause | Fix |
|---|---|---|
| Glass wall of cubes, horizontal white bars, dark slabs | Drop faces were emitted for every wet neighbour lower by > 35 cm (and for dry neighbours at speed > 60 cm/s), producing a 1 m-cell curtain of vertical quads around lake rims / outlet / region edge — including faces down to `Z_A − 900 cm`. | **Only sim-flagged `bWaterfall` columns emit vertical faces** (`CF_Waterfall`: cell falling into air below or spilling over a big lateral head). Wet neighbour needs drop > 45 cm; dry neighbour only for `bWaterfall` columns; height capped at **450 cm** (wet: `max(Z_B − 15, Z_A − 450)`; dry: `Z_A − clamp(depth+40, 100, 350)`). Lip foam only on those columns. All ordinary shoreline/level steps/fill differences/region edges → no vertical quads. |
| Checkerboard of square patches on the surface | (a) the drop-face quilt above; (b) per-cell section choice switched Lake/River material at a 12 cm/s speed threshold; (c) 2×2 vertex mean without smoothing. | (a) removed; (b) **section is chosen per column by body type** (River only when the cell's own column is a Stream/River/Waterfall body; dry shoreline quads use the wet-corner majority); (c) **2-cell margin (36×36 columns)** and a **3×3 height smoothing kernel** (`(2·Z + Σ wet 4-neighbours)/(2+n)`) over a 35×35 extended vertex grid, deterministic and bit-identical at chunk borders. Dry corners of shoreline quads still clamp to the wet-corner mean and tuck ~0.5–1 m under the bank. |
| Regular dotted foam grid on calm water / grey flat river | Flow foam was driven by `Speed01` from 0 with a web/lace texture, giving a regular dot grid even on calm water; foam gain was high; river was pale. | `flowing = saturate((Speed01 − 0.20)·2.2)` → **no flow foam below ~40 cm/s**, full from ~97 cm/s; `edgeFoam` threshold raised (`shallow·1.30 − 0.52`, cloud weight 0.70), lace weight 0.55 → 0.40; `FoamStrength` Lake 0.62 → 0.55, River 0.78 → 0.70; `FlowFoamThreshold` River 0.64; Fresnel opacity boost capped at 0.80 × 0.20; River tint deepened `(0.030, 0.19, 0.165)` / `(0.007, 0.045, 0.040)`, `BaseOpacity` 0.84. Compile stats after change: 1562 pixel instructions, 0 errors. |

Verification in the QAW runs (seed 12346; note hydrology/world-gen changed concurrently by A1/A3, so the old lake and
canyon coordinates no longer exist — `ExoWaterLake` now goes to a Lowlands lagoon at `(14000, −55289)`, surface 0.4 m,
9 m radius; `ExoWaterRiver` to a 21 cm stream at `(−40700, 16300)`):

* Lake lagoon (`QAW1`, `QAW5`, `QAW7`): one smooth turquoise sheet, no vertical slabs, no checkerboard, no horizontal
  bars; shoreline foam only at the waterline; the only waterfall geometry in the 5×5 chunk area is one 2-face
  sim-flagged cascade (8 verts); atmosphere lake mist sphere `scale 15.35` (7.67 m radius).
* Canyon stream (`QAW3`, `QAW6`): smooth narrow clear sheet following the gully, natural shore foam, no dot grid;
  HUD 79–85 FPS when the GPU was free.
* The old "glass wall" vantage (`−23300, −1200` at the old lake) is now dry highland after the hydrology re-carve, so
  that exact screenshot could not be re-taken; the underlying rule (only `bWaterfall` columns emit faces) was verified
  by the geometry logs above.
* Final build (temporary `ExoWaterCam` helper removed again): `QAW7` (`ExoWaterLake` + mouse look) shows the same
  clean lagoon; screenshots in §7.3 were captured from `QAW5`/`QAW6`/`QAW7`.

---

## 8. How to reach water for tests

* `ExoWaterLake` (A7 PC command): teleports to the nearest shore of the closest baseline lake (faces the lake).
* `ExoWaterRiver`: teleports to the nearest sampled river/stream column, facing downstream.
* `-ExecCmds="ExoWaterRiver"` / `-ExecCmds="Exo.Water.Mist 0,ExoWaterLake"` work at launch when the whole argument is
  quoted (PowerShell `Start-Process` splits on spaces otherwise). Console typing via `game_input.py` is unreliable;
  relative mouse moves (`game_input.py move <pid> <dx> <dy>`) rotate the camera and walking with `hold w` works.
* `Scripts/water/a4_launch.ps1` launches windowed 1280×720 in a private save slot, identifies its own process by the
  slot name (other agents may run games concurrently) and waits for the first water chunks.
* Waterfalls: the renderer logs `waterfall marker at (…)` through `ExoWaterRenderStats` and the atmosphere logs wisp
  positions. After the QAW rule change, markers only exist for sim-flagged `bWaterfall` columns with drops ≥ 150 cm;
  at seed 12346 near the default spawn the reachable water (`ExoWaterLake`/`ExoWaterRiver`) currently has none
  (`waterfalls=0`, atmosphere spawns only the lake mist sphere), so no waterfall screenshot was captured this pass.

---

## 9. Limitations & remaining risks

* **Waterfall visuals are now data-driven by `CF_Waterfall`**: sim-flagged fall columns do get faces (capped 450 cm),
  but with the current hydrology there is no large flagged fall near the default spawn to judge them up close; a
  smooth particle/cliff fall could replace the face-based cascade later if desired.
* **Hydrology / world-gen moving target**: A1/A3 keep tuning lakes/rivers/banks; the old lake outlet and canyon are
  gone in seed 12346, so comparison screenshots of the exact previous artifacts are not reproducible (the geometry
  logs prove the rule change).
* **Underwater in the shallow test lagoon**: natural submersion needs > ~1.5 m depth; the reachable lagoon/streams are
  0.2–1.0 m deep, so the underwater visual was verified with the `Exo.Water.DebugUnderwaterCm` pulse hook (same code
  path as a real `QueryWaterAt` hit). Deeper lakes/rivers should trigger it naturally.
* **FPS measurements**: the QAW pass had frequent concurrent windowed games on the shared QA machine, so clean FPS
  numbers are from the first GO TEST pass (§7.2); the new geometry has fewer triangles and should be equal or cheaper.
* **Single surface per XY column**, **region-edge foam ring** and **translucency sorting per PMC** as in §5.
* **Lumen reflections on water** stay off (project setting from Agent M); water uses lit specular + SSR.
* **Low quality** still samples both normal textures (one shader); a single-layer Low variant is left as an option.
* **BP_FogArea** is spawned as a dynamically scaled sphere; its internal animation/shafts/shadows remain at pack
  defaults, and density/emissive were tuned for "subtle cool morning mist" — further tuning is one cvar away
  (`Exo.Water.MistDensity`, `Exo.Water.MistEmissive`, `Exo.Water.MistCoverage`).

## 10. Coordination notes

* No changes were needed in `UExoWaterSubsystem` or the PlayerController. Temporary test command `ExoWaterCam` was
  removed after both capture passes; the debug cvars in §3.5 and `Exo.Water.DebugUnderwaterCm/Pulse` remain as
  documented test hooks (zero cost when unset).
* FPS numbers are HUD-smoothed FPS at 1280×720 windowed; `stat unit` was not scripted (console input unreliable),
  but the A/B table in §7.2 isolates water and mist costs at identical camera poses.
* Terrain bank jaggies visible in earlier screenshots are Agent A3's carving scope (concurrently being smoothed) and
  are not part of the water mesh.

---

## 11. Addendum — Agent A9: depth ear-pressure visuals, real-dive & waterfall QA (see `WATER_AUDIO.md`)

**Depth pressure in `AExoWorldEnvironment`** (extends §4, A4 tint/fog/restore logic untouched). `UpdateUnderwater`
also computes `Pressure = saturate((SubmersionCm - 70) / 1200)` (shared helper `ExoWaterAudio::ComputeEarPressureFromSubmersion`,
0 below 0.7 m, 0.11 at 2 m, 0.19 at 3 m, 0.36 at 5 m, 0.78 at 10 m, 1.0 at ≥ 12.7 m; see `WATER_AUDIO.md` §4.5),
slews it at 2.5/s and passes it to `ApplyUnderwaterVisuals(Blend, DepthVis, Pressure)`. On top of the A4 underwater
grade (`PB = Pressure * Blend`):

| Target | Above / A4 underwater (P = 0) | Added at P = 1 |
|---|---|---|
| PPV `VignetteIntensity` | 0.12 / 0.48 | **+0.30** → 0.78, plus ±0.03 throb at 2.2 Hz |
| PPV `SceneColorTint` | (1,1,1) off / (0.55, 0.85, 0.80) | × (0.78, 0.86, 0.98) — darker, bluer |
| PPV `ColorSaturation` | 1.04 / 0.749 | × 0.75 → 0.562 |
| PPV `AutoExposureBias` | −0.50 / −0.85 EV | −0.25 EV → −1.10 EV |
| PPV `BloomIntensity` | 0.15 / 0.27 | −0.10 → 0.17 |
| PPV `AmbientOcclusionIntensity` (SSAO) | 0.85 / 0.85 | +0.35 → 1.20 |
| Fog inscattering / volumetric albedo | A4 | × (0.72, 0.80, 0.94) / × 0.86 |

All gains are `ExoWorld|Underwater|Pressure` UPROPERTYs (`UnderwaterPressureVignetteGain`, `…PulseAmplitude`,
`…PulseHz`, `…SaturationDrop`, `…ExposureBias`, `…BloomDrop`, `…AOBoost`, `…Tint`); `GetEarPressure()` exposes the
smoothed factor. `RestoreUnderwaterBaseline()` now also restores `AmbientOcclusionIntensity` and resets the pressure,
so surfacing returns the exact static grade. New logs: `camera UNDERWATER depth=… pressure=…`, `underwater pressure
… at depth … cm (vignette …, saturation x…, exposure … EV, AO …, bloom …)` on ≥ 0.08 steps, and the unchanged A4
`camera ABOVE water` / `overrides restored to the static baseline (…)` lines.

**QA (windowed 1280×720, seed 12346, logs in `%LOCALAPPDATA%\Temp\opencode\a9_*.log`; full evidence in `WATER_AUDIO.md` §6).**
* **Real dive (no debug hook):** `ExoWaterLake` → walk into the lake → `Ctrl` dive: `DIVE: camera UNDERWATER -
  submersion 5 cm (column depth 300 cm)`, `DEPTH: camera submersion 166 cm -> ear pressure 0.08`, environment log
  `underwater pressure 0.08 at depth 166 cm (vignette 0.50 + throb, saturation x0.71, exposure -0.87 EV, AO 0.88,
  bloom 0.26)`, `SURFACE … dive time 5.6 s, max submersion 171 cm, max ear pressure 0.08`, followed by the baseline
  restore log. A transient real `QueryWaterAt` hit at 961 cm submersion (`ExoTeleport` into the deep basin before the
  active columns re-centred) logged `camera UNDERWATER depth=961 cm pressure=0.74` and the matching audio state (LPF
  356 Hz, surface loops ×0.2, underwater/ear layers) — `WATER_AUDIO.md` §6.3. Screenshots: `water_underwater_dive.png`,
  `water_underwater_deep.png`, `water_underwater_restored_a9.png`; the look at P = 0.77 (10 m) is captured with the
  existing A4 debug hook in `water_pressure_deep_10m_debug.png` (`Exo.Water.DebugUnderwaterCm 1000`).
* **Depth limit finding (outside A9 scope, for A8/A3):** on the current build real submersion tops out at ~1.7–2.0 m
  (`P ≤ 0.11`) because the active columns' vertical window `[focus.Z − 800, focus.Z + 200]` (`VerticalAboveCm = 200`)
  re-centres on the sinking player and clips the water column above `focus.Z + 200`; in the deep basin this also
  leaves the sim surface at 800 cm instead of the baseline 1643 cm and produces interior `CF_Waterfall` cells
  (`chunk (-17,-2) … waterfall 260 v / 130 t z[502..966], markers 48`). Raising `VerticalAboveCm` (~1500 cm) and/or
  anchoring the active Z range to the baseline surface is needed for ear pressure to reach deep values in normal play.
* **Waterfall:** `ExoWaterWaterfall` leads to the nearest baseline hydrology `Waterfall` reach — a shallow cascading
  stream (depth 60 cm, flow 154 cm/s, steps of 40–80 cm per cell), not a tall cliff fall. Close-up (`water_waterfall.png`):
  clean flat `MI_Water_River` sheet with foam on the fast steps, no vertical slabs / walls / broken quads; the sim does
  not flag `CF_Waterfall` there, so no waterfall mesh or mist marker is expected (`waterfall 0 v/0 t`, `markers 0`).
  The only vertical `CF_Waterfall` faces seen near the spawn lake are the small shoreline cascade into the lagoon
  (`water_waterfall_lakeshore_cascade.png`; `chunk (-14,-1) waterfall 132 v/66 t, markers 33`) and the deep-basin
  interior artefacts above. No renderer/atmosphere changes were required by A9; a genuinely tall waterfall does not
  exist near spawn in the current hydrology and close-up QA of one remains open.
* **Water quality preset:** new runs log `ExoQuality: applied preset Medium (1) from 'world-begin'` (another agent's
  quality subsystem), so the A9 screenshots show water at Medium quality (no Lumen GI/reflections, no volumetric fog).

---

## 12. Addendum — Stage 4 (Agent WATER): smooth surface geometry, real shoreline fit, upgraded water material

Status (2026-12-28): C++ built green (`UnrealEditor-ExoWorld.dll` 18:59 local, 0 errors); material compiled in the UE 5.9
commandlet (`SourceArt/Water/build_report.json`: **0 errors**, pixel instructions **1613**, vertex 353, pixel texture
samples **9**, 11 samplers) and deployed to `Content/Water/M_ExoWater.uasset` + `Content/Water/MI_Water_*.uasset`
(18:47 local); textures regenerated and imported (17:42 local). Windowed 1920×1080 Medium QA was performed for the
lake; river / cascade re-shoots after the final per-chunk section fix were **deferred** by the integrator's QA-window
freeze (see §12.5).

Files touched: `Source/ExoWorld/Water/ExoWaterRenderer.h/.cpp`, `Scripts/water/build_water_assets.py`,
`Scripts/water/gen_water_textures.py`, `Content/Water/*`, `SourceArt/Water/*` (textures + `.import_manifest.json` +
`build_report.json`), `Docs/Screenshots/stage4_water_*.png`, this document. Audio scripts, simulation physics,
`ExoWorldEnvironment`, `ExoWaterAtmosphere`, chunk subsystem and the UI/PC were not touched.

### 12.1 Root causes confirmed

1. **Stair-stepping / 1 m facets.** `RebuildChunk` sampled the water height on a 35×35 vertex grid (1 m spacing) and
   emitted one flat quad per 1 m cell. Per-column `SurfaceZcm` heights on sloped river/cascade reaches and curved lake
   rims therefore produced 1 m flat facets and visible gradient kinks.
2. **Shoreline gaps / hovering.** Quads were emitted only with ≥2 wet corners; dry corners were clamped to the mean wet
   height. One-wet-corner (diagonal) cells were dropped, 2-corner edges stopped ~0.5–1 m short or crossed the bank as a
   horizontal sheet, and the sheet never followed the real terrain waterline.
3. **Material realism.** The first-pass material had no real water thickness input (only vertex shallow hints): shore
   foam was a vertex-driven hard band or, on the flooded lake shelf (water 1–3 cm deep over metres of sand), a white
   blanket; River/Waterfall tints were pale; flow foam thresholds let 64 cm/s streams look milky; vertex Speed/Flow
   attributes changed per 1 m column producing triangular seams in streaks; and per-cell Lake/River section choice made
   rectangular material patches where the hydrology body type changed along a reach (seen in the stream close-up).

### 12.2 New geometry (`ExoWaterRenderer.cpp`)

* **Margin 4 columns** (`CollectCellsInBox` over a 40×40 column window; local columns −4..35).
* **Height smoothing:** two deterministic 3×3 passes on the 1 m column heights (centre 4, edges 2, corners 1, normalised
  over wet neighbours). Neighbours whose raw surface differs by **> 70 cm** are excluded, keeping waterfall lips and
  sharp rapid steps crisp. Pass 1 covers local columns −3..34, pass 2 (final `SmoothZ`) covers −2..33.
* **Attribute smoothing:** speed, flow vector (x,y), depth and body flag get one 3×3 wet-neighbour pass each
  (`SmSpeed/SmDepth/SmFlowX/SmFlowY/SmBody`) so flow streaks, normal panning and foam no longer jump between columns.
* **0.5 m sub-grid, indexed mesh:** a 67×67 sample lattice (`ks, ls = −1..65`; one ring outside the chunk for normals,
  global sub-grid coordinates so neighbouring chunks compute **bit-identical** border samples). Flat water is 64×64
  sub-quads per chunk with per-section vertex dedup (full chunk: 4225 v / 8192 t, 0.5 m spacing).
  * Height: **Catmull-Rom** over a fully wet 4×4 stencil (clamped to the 2×2 corner min/max; C1-continuous, no per-metre
    gradient kinks) when available, otherwise **normalised bilinear among wet columns only** (never sags to dry zeros).
  * Normals: finite differences of the sampled height field at ±50 cm (one-sided at wet boundaries), slope clamped to
    1.2 (~50°), Z clamped ≥ 0.25, sanitised and finite-checked (fallback `(0,0,1)`) — no NaN possible.
  * Attributes: UV0 = world metres, UV1 = smoothed flow dir (wind drift fallback), UV2 = (speed/200, depth m),
    VC.R = shoreline/shallow/lip foam hint (wet weight `W < 1` boundary factor, lip, `1 − depth/0.45`),
    VC.B = smoothed flowing-body share, VC.A = 1.
* **Shoreline resolution** (dry sub-vertices within 180 cm of a wet column): inverse-square-distance kernel
  extrapolation of water level + attributes from nearby wet columns; terrain surface sampled from the loaded chunk SDF
  (`UExoChunkSubsystem::SampleLoadedSdfCm`, 12 cm vertical march, ±144/288 cm window, linear zero-crossing; fallback
  `GetTerrainHeightCm`).
  * Terrain below water level − 0.5 cm **and** vertex within **100 cm** of a wet column → **extended water vertex** at
    the extrapolated water level (the sheet continues up to 1 m into the dry bank until the real waterline).
  * Otherwise → **bank vertex** at `min(terrain, level + 120 cm) − 3 cm`: slightly *below* the sampled bank surface so
    the terrain mesh hides the outer edge and the sheet visibly intersects the bank along the real waterline; cliffs
    are capped (buried inside the cliff).
  * Terrain far below water beyond the 1 m skirt (active-region edge / barrier drop) → gentle lip at `level − 2 cm`
    (never a curtain).
  * Quads are emitted with **≥ 1 water-bearing corner**; shoreline quads carry `ShallowFoam01 = 1` on bank corners.
* **Waterfalls:** logic unchanged — drop faces only for sim-flagged `CF_Waterfall` columns, drop > 45 cm, height capped
  at 450 cm, ≥ 150 cm → mist markers. Top edge now tucks +8 cm into the lip sheet; `VC.A` encodes 0 at the lip → 1 at
  the plunge (material fades the lower edge into the plunge).
* **Section choice:** one flat section per **chunk** — River when the majority of the chunk's wet columns are flowing
  bodies (Stream/River/Waterfall), Lake otherwise. Removes per-cell material seams inside a chunk.
* **Rebuild budget / fairness:** `MinInterval` 0.60 / 0.35 / 0.25 / 0.15 s (Low/Medium/High/Ultra); pending chunks are
  served least-recently-built first (no starvation under continuous dirtying); budget 2 chunks/update (1 Low), the
  update stops after **4.5 ms** (one chunk always allowed) and an **FNV-1a geometry hash** skips the PMC upload when the
  rebuilt data is identical. Logs: `ExoWaterRender: … rebuilds= skips= uploads= lastMs= peakMs= rebuildMs=` every 10 s.
* No geometric waves: undulation is normals/UV animation only in the material.

### 12.3 Material (`Scripts/water/build_water_assets.py`) and textures (`gen_water_textures.py`)

`M_ExoWater` (Translucent, DefaultLit, `TLM_Surface`, TwoSided, physical IOR refraction, SSR on) graph now:

| Stage | Nodes / HLSL | Notes |
|---|---|---|
| Real depth | `SceneDepth − PixelDepth` → `RealDepth` (m, clamp 0..60) | Drives shore foam, refraction fade, opacity/absorption. |
| UVs | UV_A, UV_B (distorted by Detail), UV_W0/W1 (falls), UV_D, UV_F, UV_FF | Same flow-map scheme; waterfall branches keyed on `VC.G`. |
| Normals | 4 normal samples + `HLSL_NORMALS` | Two wave layers + geometric slope (`WN.xy · GeoNormalStrength · 1.25`), slope-length normalisation, safe tangent basis (NaN guard kept), waterfall branch around face normal. |
| Fresnel | Schlick `F0 0.02 + 0.98·(1−N·V)^5` | Feeds opacity (grazing mirror) and the tiny sparkle term. |
| Foam | `HLSL_FOAM`: (1) real-depth shore ring `1 − smoothstep(0, ShoreFoamDepth, RealDepth)` broken by web/cloud/lace **patches**; (2) vertex hint rim (only `VC.R > 0.8`, weight 0.25); (3) flow streaks only where `Speed01 > 0.26` (≈52 cm/s; 0 at 64 cm/s ≈ 0.17), threshold `FlowFoamThreshold`; (4) waterfall whitewater (streak+web+lace) | Soft, no hard white stripe; calm lakes get no flow foam. |
| Colour | `HLSL_COLOR`: `depthCol = min(UV2.DepthM, RealDepth)`, `t = 1 − exp(−depthCol/AbsorptionDepth·2.6)`, `lerp(TintShallow, TintDeep, t)`, cloud variation, shallow caustic shimmer (`FoamS.a`), aerated waterfall lift, foam colour | Turquoise shallow → deep blue-green. |
| Opacity | `BaseOpacity·lerp(0.42,1,sat(depth/0.7))`, foam lift, `lerp(op, max(op,0.93), Fres·FresnelOpacity)`, `DepthFade`, waterfall plunge fade (`VC.A`) | |
| Roughness / Specular | `lerp(Rough, 0.50, Foam)`; `lerp(Specular 0.35, 0.12, Foam)` | `F0 = 0.16·0.35² ≈ 0.02`; clear roughness 0.085 lake / 0.10 river / 0.18 waterfall. |
| Refraction | `MP_REFRACTION = lerp(1.0, RefractionStrength, smoothstep(0, RefractionDepthFade, RealDepth))` | No bend at the waterline (avoids bank sampling seams), full 1.33 from 16–20 cm depth. |
| Emissive | `FoamColor·Foam·FoamEmissive` (0) + sparkle `·0.008` | White-out guard kept (no emissive foam/sparkle bloom). |

Parameter values (master / Lake / River / Waterfall; all 30 scalars + 2 vectors on each MI):

| Parameter | Lake | River | Waterfall |
|---|---:|---:|---:|
| `TintShallow` | (0.022, 0.155, 0.160) | (0.020, 0.118, 0.108) | (0.13, 0.23, 0.25) |
| `TintDeep` | (0.004, 0.028, 0.048) | (0.005, 0.030, 0.032) | (0.045, 0.08, 0.095) |
| `WaveScale` / `WaveSpeedA` / `WaveSpeedB` | 0.045 / 0.05 / 0.08 | 0.10 / 0.10 / 0.15 | 0.12 / 0.35 / 0.50 |
| `NormalStrength` / `NormalStrengthB` / `GeoNormalStrength` | 0.52 / 0.32 / 1.0 | 0.72 / 0.44 / 1.0 | 0.95 / 0.62 / 0.5 |
| `AbsorptionDepth` | 3.4 | 1.0 | 0.9 |
| `BaseOpacity` / `FresnelOpacity` | 0.76 / 0.50 | 0.86 / 0.50 | 0.82 / 0.30 |
| `Roughness` / `Specular` | 0.085 / 0.35 | 0.10 / 0.35 | 0.18 / 0.32 |
| `FoamStrength` / `FoamScale` / `FlowFoamThreshold` | 0.62 / 0.32 / 0.58 | 0.58 / 0.60 / 0.72 | 0.80 / 0.85 / 0.50 |
| `ShoreFoamDepth` (cm) / `ShoreFoamStrength` | 3.0 / 0.85 | 2.5 / 0.88 | 1.5 / 0.35 |
| `RefractionDepthFade` (cm) / `DepthFadeDistance` | 20 / 16 | 16 / 12 | 10 / 10 |
| `CausticStrength` / `SparkleStrength` | 0.30 / 0.15 | 0.22 / 0.20 | 0.10 / 0.20 |

New parameters (all optional, master defaults): `GeoNormalStrength 1.0`, `FresnelOpacity 0.50`, `FresnelF0 0.02`,
`ShoreFoamDepth 3.0`, `ShoreFoamStrength 0.85`, `RefractionDepthFade 20.0`, `CausticStrength 0.30`. Existing parameter
names used by `ApplyQualityToMaterials` (`SecondLayerStrength`, `NormalStrength`, `NormalStrengthB`, `SparkleStrength`,
`FoamEmissive`, `RefractionStrength`, `Roughness`, `Specular`, `FoamStrength`, `BaseOpacity`, plus overrides and
`Exo.Water.DebugFlat`) are unchanged; the renderer also sets `GeoNormalStrength` and `FresnelOpacity` per MID and mirrors
the MI base values (Lake 0.52/0.32/0.085/0.35/0.62/0.76/0.50, River 0.72/0.44/0.10/0.35/0.58/0.86/0.50, Waterfall
0.95/0.62/0.18/0.32/0.80/0.82/0.35).

Textures regenerated (deterministic, CC0, tiled by construction; `SourceArt/Water/gen_report.json`): `T_WaterNormal_A`
now 24 short-crested swell components (1–9 cycles/tile, RMS slope 0.22), `T_Normal_B` band centred on 15 cycles (RMS
0.28, crest sharpening), `T_WaterFoam` R web 11/23 Worley cells + sparser dots + stronger clumping, G streaks finer
(1.9/3.4 V-elongation, 16/34 cycles across), B cloud, A lace unchanged; `T_WaterDetail` unchanged. Import skips unchanged
PNGs via `SourceArt/Water/.import_manifest.json`; the material graph is saved before and after the commandlet compile
check (the post-compile save was required so the asset carries its compiled shader-map state; a pre-compile-only save
made the game recompile the material at first launch for minutes).

### 12.4 Measured performance (1920×1080 Medium, RTX 2070 SUPER, quiet QA machine, `-ExoPerfLog`, 18:53–18:57 local)

Same camera path (`ExoWaterLake` shore view, then walk 2.3 s into the water; `ExoPerf.csv` rows, per 3 s window):

| View | Water + mist ON | Water hidden (`Exo.Water.Render 0`) | Water cost |
|---|---:|---:|---:|
| Lake shore looking at water (`world_s` 9–24) | **142–145 FPS**, 6.9–7.0 ms avg, 1% low 88–100, p99 10–11 ms, GT 3.3–3.6 ms, RT 6.8–6.9 ms | ~150–156 FPS, 6.4–6.6 ms, RT 6.2–6.4 ms | ≈ 0.5–0.6 ms (~6–10 FPS) |
| In the shallow water looking across the lake (`world_s` 30–36) | **122–129 FPS**, 7.8–8.2 ms avg, 1% low 71–81, p99 12–14 ms, GT 3.3–3.5 ms, RT 7.6–8.0 ms | ~141–156 FPS, 6.4–7.2 ms | ≈ 1.0–1.5 ms (~14–25 FPS) |

* The 1080p Medium ~100 FPS target is met with margin in both views (earlier readings of 49–65 FPS were taken while
  other agents' game instances shared the GPU / while the material was still being compiled).
* Renderer rebuild (10 s summaries in `%LOCALAPPDATA%\Temp\opencode\w4_lake.log`, `w4_river.log`): per-chunk
  `rebuildMs` **0.55–2.8 ms** typical (max logged 3.54 ms; `first mesh` 0.39–0.45 ms), two-chunk update `peakMs`
  5.0–7.8 ms (hard stop at 4.5 ms for the second chunk), `lastMs` 1.7–4.4 ms while the lake-outlet cascade keeps
  11–13 chunks dirty at 10 Hz. Chunk budget 2 (1 Low); throttle 0.35 s Medium → ≤ ~3 chunk uploads/s per chunk.
* Geometry volume: a fully flooded chunk is 4225 v / 8192 t (indexed); lake test 12–15 chunks ≈ 40–44k v / 78–85k t;
  stream test 8 chunks 6.4k v / 11.5k t (river/cascade chunks are far lighter than the first sparse-grid pass: no
  drop-face walls). Geometry hash hit count is near zero under the continuously churning lake-outlet sim (`skips=1`);
  calm chunks do skip the PMC upload.
* Memory: PMC arrays are transient per rebuild; ≤ 25 chunks × (4225 v × ~96 B + 8192 × 4 B) ≈ 10 MB worst case.

### 12.5 QA (windowed 1920×1080, `?SaveSlot=QAW4*&ResetSave=1&SkipMenu=1&Quality=Medium`, seed 12346)

Final lake run (binary 18:47 build incl. v4 material, v4 attribute smoothing and rebuild throttle; screenshots cropped
from the 1920×1080 client area):

| Screenshot (`Docs/Screenshots/`) | Content |
|---|---|
| `stage4_water_lake_shore.png` | Lake shore panorama: thin clear water film meets the flooded sand/forest shelf, soft foam wisps at the waterline, turquoise-to-blue depth gradient, sky reflection, no gap/hovering sheet. |
| `stage4_water_lake_shoreline_closeup.png` | Shoreline close-up looking along the bank: sheet thins into the sand along the real waterline, foam laces broken by cloud noise, tree trunks emerging from water. |
| `stage4_water_lake_shoreline_swim.png` | Standing in water at the bank: waterline meets sand naturally left/right, shadows and reflections on the shallow sheet. |
| `stage4_water_lake_swim.png` | In-water view across the lake: ripples, refraction, depth colour, distant bank. |
| `stage4_water_lake_reflections.png` | Tree reflections (SSR) and foam wisps on the shallow flooded shelf. |
| `stage4_water_river_channel_prelim.png` | **Preliminary** stream reach (`ExoWaterRiver`, 21 cm deep, 64 cm/s): smooth channel gradient, water meets both eroded banks, no 1 m steps; captured with the 18:47 binary **before** the per-chunk section fix, so the rectangular material patches visible mid-right are the issue fixed in the 18:59 build. |
| `stage4_water_cascade_prelim.png` | **Preliminary** cascading stream reach (`ExoWaterWaterfall`, 60 cm deep, 154 cm/s) with the v3 material: no stair-stepping along the reach, banks meet water; tints/foam were reduced in v4 (not re-photographed). |

Before-state reference shots remain the Stage 3 / 3.1 captures: `stage31_deep_lake_1080p.png`,
`stage31_lake_surface_swim.png`, `water_lake_final.png`, `water_river_stream.png`, `stage31_waterfall_rapids.png`.

Log verification (final material `M_ExoWater` compile, lake/river runs): no material compile errors, no missing-asset
warnings for `/Game/Water/*` (textures, master, three MIs all load: `ExoWaterRenderer: water MIDs created`), no NaN /
white-out / bloom floods in any non-wireframe capture; `first mesh` / chunk-built logs report sensible vertex and Z
ranges (e.g. lake chunk `4225 v/8192 t z[1643..1643]`, shore chunk bank Z up to water + 118 cm; no `z[0..]` curtains).

Environment notes for the integrator:
* From ~17:48 to 18:57 local other agents' game instances were running almost continuously on the QA GPU and locking
  every loaded `Content/*.uasset` (sharing violation on SavePackage). `M_ExoWater`/MIs were therefore rebuilt in an
  isolated staging project (`%LOCALAPPDATA%\Temp\opencode\ExoWaterStage`, same package paths `/Game/Water/*`) and
  copied into `Content/Water` at 17:57, 18:09, 18:25 and 18:47 local; `run_water_assets.ps1` works normally once no
  game instance is running. Textures were imported in-place at 17:42.
* With the 18:20+ binaries `UnrealEditor.exe … -game` came up in **wireframe view mode** (all materials looked like the
  fallback cyan/magenta wireframe, no error logged). Launching with `-ExecCmds="viewmode lit,ExoWaterLake"` restores
  lit rendering; all Stage 4 captures above were taken that way. This is outside the water workstream (likely an
  in-flight debug/view-mode default) and worth fixing before the user plays.
* The UI hotbar crash at 17:00–17:03 (`ExoUIStyle.cpp` `RasteriseCell` index out of bounds) disappeared in later UI
  builds.

### 12.6 Limitations / deferred checks

* **Deferred visual checks (QA freeze):** final-binary river and cascade re-shoots (after the per-chunk section fix),
  a close-up of a tall `CF_Waterfall` vertical drop face (only the shallow lake-outlet cascades are flagged in this
  seed), and low-angle shoreline shots at the stream banks.
* **Per-chunk material:** a chunk containing both a calm lake and a fast stream uses the chunk-majority MI for its
  flat sheet (no seams inside the chunk; a material change can be visible at a chunk border in mixed regions).
* **Lake shore foam on flooded shelves:** real-depth foam is intentionally thin (`ShoreFoamDepth` 2.5–3 cm) and broken
  by noise patches; very shallow (1–3 cm) flooded shelves can still show scattered foam wisps across them.
* **Extended sheet:** up to 1 m beyond the last wet column when dry-bank terrain is below the water level, with a 2 cm
  lip beyond that (active-region edge / barrier drops). Bank vertices use the 1 m SDF trilinear field with a 3 cm sink;
  higher-LOD terrain meshes could deviate more (not observed at render radius 2).
* **Continuous sim churn** (lake-outlet cascades and active-region boundary flags) keeps 11–13 chunks dirty every tick;
  the 0.35 s Medium throttle and 4.5 ms frame guard bound the cost (lastMs 2–4 ms at 10 Hz, rebuild 0.5–2.8 ms/chunk)
  and geometry can lag the simulation by ≤ 0.35 s.
* **GPU timing** is inferred from render-thread time (`RT` column of `ExoPerf.csv`); pass-level GPU timings were not
  captured.
