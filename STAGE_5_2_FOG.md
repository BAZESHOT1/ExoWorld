# STAGE 5.2 — Fog / river mist fix (Agent FOG)

> **Stage 5.3 supersedes the river-mist and colour defaults in this document** (user report: black smoke over rivers;
> mist should exist only over lakes and be light grey, never black). See `STAGE_5_3_FOG.md`: river mist and waterfall
> wisps are now off by default (`Exo.Water.MistRivers 0`, `Exo.Water.MistFalls 0`), the pool is lakes-only
> (`MaxMistActors = 8`), and `M_MistSoft` was rebuilt as a bright neutral-grey, opacity-capped material.

Scope: `Source/ExoWorld/Water/ExoWaterAtmosphere.h/.cpp`, new mist assets under `/Game/Water/Mist`
(`Scripts/mist/*`, `SourceArt/Mist/*`, `Content/Water/Mist/*`), this document. No edits to `ExoHydrology.*`,
`ExoWaterSimulation.*`, `ExoWaterRenderer.*`, Construction/Character/UI files or self-tests.

User bug: **«туман над реками виден только когда я отворачиваюсь от реки — поправь туман»** — fog/mist over
rivers was only visible when looking away from the river. Requirement: mist over rivers **and** lakes visible from
**any** view direction (toward / away / sideways), soft, depth-faded, no popping, no camera clipping when inside,
and actually placed along rivers (previously only lakes + waterfall wisps were targets).

---

## 1. Diagnosis (with evidence)

### 1.1 The old code never targeted rivers at all

`AExoWaterAtmosphere::CollectTargets` (pre-5.2, see WATER_RENDERING.md §6.2) only collected:
1. up to 2 waterfall wisps from `AExoWaterWorldActor::GetWaterfallMarkers()`;
2. lakes from `UExoWaterSubsystem::CollectLakesInBox` (fallback `ExoHydrology::CollectLakesInBox`), filling a
   6-slot pool (`MaxMistActors = 6`, search radius 150 m).

There was **no river/stream sampling** anywhere: river surfaces (all `CollectRiversInBox` segments) carried zero
mist actors. The only mist a river-side player could see was (a) a lake fog sphere somewhere within 150 m or
(b) a waterfall wisp (only on sim-flagged drops ≥ 150 cm). When the player faced the river they looked at bare
river; when they turned away, the lake sphere / a wisp in the other half of the view was visible. In addition the
river channel is a narrow, vegetated gully, so any distant lake-style puff is hidden behind banks/grass.

### 1.2 The `/Game/FogArea` pack material is a one-sided additive Volume post-process blendable

Read-only UE Python dump (`Scripts/mist/inspect_fogarea.py` → `Saved/mist_tools/fogarea_deep.txt`,
`Saved/water_tools/fogarea_inspect*.txt`), full list of properties and nodes:

| Property / node | Value (measured) |
|---|---|
| `/Game/FogArea/Materials/M_FogArea` class | `Material` |
| `material_domain` | **`MaterialDomain.MD_VOLUME`** (3) — a post-process Volume blendable, not a surface material |
| `blend_mode` | **`BlendMode.BLEND_ADDITIVE`** (3) |
| `shading_model` | `MaterialShadingModel.MSM_DEFAULT_LIT` |
| `two_sided` | **`False`** — single-sided |
| `blendable_location` | `BlendableLocation.BL_SCENE_COLOR_AFTER_TONEMAPPING` (0) |
| `translucency_pass` | `MaterialTranslucencyPass.MTP_AFTER_DOF` |
| `allow_front_layer_translucency` | `True` |
| expressions | 4: `MF_Fog` function call (Mask, GlobalWind → Color / Emissive / Extinction), `MF_Shapes` (BoxMask / SphereMask), static switch `bBoxMask=False`, constant |
| `MF_Fog` graph | 149 nodes: `CameraPositionWS`, `WorldPosition`, local bounds / `SphereMask`, `Near Camera Fade Distnace` default **200 cm**, `Density` (default 1.0), `Mask Margin` 3.0, volume textures `VT_Noises` (base noise 2.5) / `VT_Curl_Low`, `Emissive Color` default black (BP sets it) |
| `BP_FogArea` CDO | `sphere_materials[0] = /Game/FogArea/Materials/M_FogArea`, `material_mode = DYNAMIC`, `box_shape = False`; no components on the CDO — the Blueprint creates one `StaticMeshComponent 'Mesh'` at runtime with a dynamic instance `MID_M_FogArea_0` |
| runtime bounds (measured in earlier run log) | `Mesh` is a 1 m sphere: bounds extent **50 cm** at scale 1; pool sets scale = radius/50 (e.g. 29.72 → extent 1486 cm) |

Consequences of this construction — all view/position dependent, none of them a surface mist:
* A **single** additive Volume sphere per lake, centred on the lake centre. The volume only contributes where the
  sphere is both in the frame and rasterised.
* **One-sided**: standing inside a mist sphere culls every face (all back faces), so the mist vanishes completely
  when the camera is inside the huge sphere (lakes: radius 0.85·R, e.g. 56 m on the 66 m lake) or when its front
  faces are behind the camera. Walking near the water (the exact moment you look **at** the river/lake) is when
  the sphere is most likely to be behind/around the camera.
* **`Near Camera Fade Distance` 200 cm** fades the volume near the lens, and the sphere is scaled to the lake
  radius, so its surface sits metres away while the volume is cut by terrain/water geometry like an ordinary
  depth-tested mesh (no `DepthFade` against scene geometry).
* Because it is a post-process additive blendable applied after tonemapping, it is not two-sided soft geometry:
  no per-puff depth fade, no soft silhouette, hard dependence on which half of the huge sphere is in the frustum.

### 1.3 Runtime reproduction with the pack (legacy `Exo.Water.MistMode 2`, windowed 1920×1080 Medium, seed 12346)

QA slot `QA52FogPack`, `ExoWaterLake` teleported to the shore of the 66 m lagoon at `(-46766, 1373, 1783)` facing
the water (`ExoWaterLake: lake r=66 m at (-49483, -5935), surface 16.4 m`). Same camera spot, mouse turned 90°/180°:

| View | Pack fog (`MistMode 2`) |
|---|---|
| toward the lake (`pack_lake_toward.png`) | a pale additive patch only where the lake-centre sphere sits in frame (far half of the lagoon, near the horizon); the near shore water in front of the player has no mist at all |
| sideways (`pack_lake_side.png`) | sphere out of frame / only fringe — mist gone while the lake still fills the left half of the frame |
| away from lake centre (`pack_lake_away.png`) | no fog at all although water is still visible bottom-left |
| `ExoWaterAtmosphereStats` | `backend=fogarea-pack ... [lakes=1 rivers=3 ...] active=4 spawnedTotal=12` — the only lake slot is `BP_FogArea_C_0` at the lake centre `(-49483, -5935, 1713)`, sphere scale 80 (40 m radius, clamped by `MistScaleMax`) |

So the pack produces one view/position-dependent additive blob at the lake centre; with the old target selection
(no rivers) a player standing at a river saw mist only for whichever lake sphere happened to be in the other part
of the view — matching «виден только когда отворачиваюсь от реки». Screenshots kept in
`%LOCALAPPDATA%\Temp\opencode\pack_lake_{toward,side,away}.png`; final before/after evidence in §4.

---

## 2. Fix: own robust mist layer (default) + optional pack

### 2.1 New procedural assets (`/Game/Water/Mist`, CC0, generated by `Scripts/mist/*`)

| Asset | Built from | Facts |
|---|---|---|
| `T_MistNoise` | `Scripts/mist/gen_mist_assets.py` → `SourceArt/Mist/T_MistNoise.png` | 512² linear RGBA tiling spectral noise: **R** low-frequency cloud (1.5–9 cyc/tile), **G** mid detail (5–28), **B** vertical wisps (anisotropic 2.6:0.55), **A** broad mask. Tile-edge/interior gradient ratio 1.03/0.98/1.11/1.27 (seamless). Imported linear (`srgb=False`, `TC_DEFAULT`, `never_stream`) |
| `SM_MistPuff` | `Scripts/mist/gen_mist_assets.py` → `SourceArt/Mist/SM_MistPuff.gltf` | smooth 24×14 UV ellipsoid, **radius 50 cm** (1 m diameter), origin centred, 375 verts / 672 tris, outward normals. **Nanite disabled** (Nanite cannot draw translucent materials — first QA run logged `Invalid material [...] used on Nanite static mesh [SM_MistPuff]. Only opaque or masked blend modes are currently supported` and nothing rendered; fixed in `build_mist_assets.py::disable_nanite` and the component sets `bDisallowNanite = true`) |
| `M_MistSoft` | `Scripts/mist/build_mist_assets.py` (UE 5.9 editor Python, compile-checked) | **Unlit + Translucent + TwoSided**, `used_with_static_mesh`, `used_with_static_instanced_meshes`; 0 compile errors; 337 VS / 223 PS instructions, 3 samplers, 6 texture samples |
| `SourceArt/Mist/build_report.json` | build script | asset report (compile stats, mesh bounds 50 cm, Nanite state, errors = []) |

`M_MistSoft` graph (all inputs optional MID parameters, every one used by C++):

```
VertexNormalWS, CameraPositionWS, WorldPosition, Time, PixelDepth, SceneDepth
  UV_A = WorldPos.xy * NoiseScale + (0.62, 0.38) * Time * NoiseSpeed * 3       (world-space cloud, coherent across puffs)
  UV_B = (WorldPos.x*0.62 + WorldPos.y*0.78, WorldPos.z*1.10) * NoiseScale*1.9 - Time*NoiseSpeed*(1.6, 0.8)
  MistNoise(UV_A).R, MistNoise(UV_B).B  →  Breakup = lerp(1, 0.30 + 0.84*smoothstep(0.20,0.86, 0.45*nA+0.55*nB), NoiseStrength)
                                              (vertical-slice noise weighted higher → vertical wisps, no horizontal bands at grazing angles)
  Radial   = pow(saturate(abs(dot(normalize(VertexNormalWS), normalize(CameraPositionWS - WorldPosition)))), SoftPower)
             (abs keeps the same soft limb on front and back faces → identical look when the camera is inside)
  NearFade = smoothstep((PixelDepth - NearFadeStartCm) / max(NearFadeEndCm - NearFadeStartCm, 1))   (40 → 260 cm)
  DepthFade(FadeDistance = DepthFadeDistance 140 cm, Opacity = 1)             (fades into terrain/trees/rocks;
                                                                               water is translucent and writes no depth,
                                                                               so the mist is NOT faded out by the lake/river surface)
  Opacity  = saturate(Radial * Breakup * Density * DF * NearFade * Alpha)
  Emissive = MistColor * Brightness * (0.64 + 0.40*Breakup) * (0.72 + 0.28*Radial)   (unlit surface colour)
  BaseColor= MistColor * 0.25 (fallback only)
```

`AExoWaterMistPuff` (native actor in `ExoWaterAtmosphere.h/.cpp`) owns **3 overlapping `SM_MistPuff` components**
(main 1.0, offset (0.20, 0.13, 0.18) × 0.72, offset (−0.19, −0.10, 0.10) × 0.58 in actor local space) with per-puff
density multipliers 1.0/0.85/0.80 and alpha multipliers 1.0/0.70/0.52 → a lumpy soft fog bank from one actor.
No collision, no shadows, no decals, no distance-field lighting, no tick, `TranslucentSortPriority = 2`.

### 2.2 Backend selection (`Exo.Water.MistMode`)

* `Exo.Water.Mist` (existing master switch, default 1): 0 = all mist off.
* **`Exo.Water.MistMode`** (new, default **1**): `0` off, **`1` = own soft mist** (`SM_MistPuff`/`M_MistSoft`,
  two-sided/depth-faded/world-space — default), `2` = legacy `/Game/FogArea` `BP_FogArea` pack (kept optional).
  Switching at runtime destroys the pool and rebuilds it in the other backend (logged).
* The pack is still loaded only in mode 2; nothing in the default path depends on `/Game/FogArea`.

Why it is visible from any direction / camera position:
* world-space two-sided geometry (no billboarding, no camera-facing condition, no rotation-toward-camera logic);
* soft limb `pow(|N·V|, 2.2)` → zero opacity at the silhouette, so no hard polygon outline from any angle;
* `DepthFade` 140 cm + translucent sorting → soft intersection with banks/terrain/trees, never a hard cut;
* near-camera fade (40→260 cm) + two-sided `abs(N·V)` → walking through or standing inside a puff gives a soft
  veil, no clipping/popping; fade in/out is driven by MID `Alpha` + eased scale over `FadeSeconds = 2.0`;
* puffs are tall enough to rise above river banks and grass (see §2.3), so they are not hidden by foreground terrain.

### 2.3 Target selection (lakes + rivers + waterfalls)

`AExoWaterAtmosphere::UpdateAtmosphere` ticks at **4 Hz** (`TickInterval = 0.25 s`) and keeps a pool of
**`MaxMistActors = 12`** native actors (`FExoWaterMistSlot`, dedupe by `(TargetId, Kind)`, assign unclaimed targets
only to empty or faded-out slots, fade out/in `FadeSeconds = 2 s`, target moves eased with `VInterpTo`, wind drift
from `UExoWindSubsystem`). Budget order = waterfall wisps (≤ 2) → lakes (≤ 4, nearest first) → rivers fill the
remaining slots (nearest first).

**Rivers / streams** (`CollectRiverTargets`):
1. Query `ExoHydrology::CollectRiversInBox(Water->GetSeed(), Box, Segs)` with a box of `RiverMistRangeCm = 8000`
   (80 m) around the camera (clamped by `Exo.Water.MistRadius` / `MistSearchRadiusCm`).
2. If the segment list is empty, a weak built-in fallback (`ScanFallbackRiverSegments`) samples
   `ExoHydrology::SampleColumn` on a 17×17 grid (step 8 m, ±64 m, cached 2.5 s / 6 m camera move), keeps
   `Stream`/`River` cells and estimates width by marching ±2…10 m perpendicular to `FlowDir`. No edits to
   `ExoHydrology.*`.
3. Segments are sampled every ~spacing/4 and accumulated into **spatial buckets** keyed by
   `(RegionId, floor(X / 1300 cm), floor(Y / 1300 cm))`: each bucket is one deterministic mist puff whose
   `TargetId = MakeRiverTargetId(RegionId, BucketX, BucketY)` — stable while the camera moves, no flicker.
   Buckets are kept only if their centre lies within 80 m of the camera; the nearest fill the river budget.
4. Puff shape: yaw = average segment direction; radii `Along = Spacing * 0.68` (884 cm, overlaps neighbours at
   13 m spacing), `Across = clamp(WidthCm * 0.55 + 380, 460, 1200)` cm,
   `Vert = clamp(WidthCm * 0.42 + 180, 260, 480)` cm; centre at `SurfaceZ + 0.72 * Vert` → dips slightly into the
   channel and rises 1.72·Vert above the water surface (≈ 4.5–8 m tall soft bank for 3.4–6.4 m streams, above the
   banks/grass so it is visible at eye level). Strength =
   `clamp(0.80 + 0.20 * Width/1500, 0.72, 1.0) * EdgeFade`, where `EdgeFade = smoothstep((Range - dist) / 0.20·Range)`
   → strength eases to 0 over the last 16 m before the 80 m range boundary (no popping when puffs enter/leave).
5. `LastRiverSegments`, `LastRiverSource` (`CollectRiversInBox` / `SampleColumnFallback` / `none`), and
   `LastRiverTargets` are logged.

**Lakes**: from `CollectLakesInBox` (+ hydrology fallback), nearest first, `MaxLakePuffs = 4`, horizontal radius
`Horiz = lakeRadius * LakeMistCoverage (0.85)`, **low** veil `Vert = clamp(lakeRadius * 0.12, 140, 260)` cm, centre
at `SurfaceZ + 0.50 * Vert` (top ≈ 1.5·Vert above the water, 2–4 m), strength
`clamp(radius/3500, 0.45, 0.85) * depthEdgeFade` (fades out over the last 8 % of `MistSearchRadiusCm`). The first
iteration used 0.24·R / 200–460 cm (top ~8 m on the 66 m lake) and produced a too-tall translucent dome with
horizontal noise bands on the lake horizon; the final low-veil values + vertical-weighted noise fixed it (see
`stage52_fog_lake_toward.png`).

**Own-mist defaults**: `MistDensity = 0.62`, `MistBrightness = 1.25`, `MistColor = (0.62, 0.74, 0.86)`. Runtime
`Exo.Water.MistDensity` overrides the density, `Exo.Water.MistEmissive` multiplies brightness (A/B tuning without
rebuild).

**Waterfalls**: unchanged marker logic (strong drops ≥ 150 cm, merge within 4.5 m, ≤ 2 wisps, +130 cm above the
drop lip, radius 300 cm).

**Drift**: per-slot bounded wobble around the target driven by `UExoWindSubsystem::GetWindState()`
(direction / speed): `windDir * sin(0.21 t + φ) * A + perp * sin(0.16 t + 1.7φ + 1.3) * 0.55 A + up * sin(0.29 t +
0.6φ) * 12 cm`, `A = clamp(windSpeed_cm * 0.09, 22, 55)` cm — slow, never leaves the water.

**Public API kept**: `EnsureForWorld`, `FindForWorld`, `UpdateAtmosphere(Water, Dt, bForce)`,
`GetActiveMistCount`, `GetSlots`, `GetSpawnedTotal`, console `ExoWaterAtmosphereStats` (now also reports backend,
target breakdown lakes/rivers/falls, segment count, river source, update ms and per-slot kind/region/alpha/scale),
cvars `Exo.Water.Mist`, `Exo.Water.MistRadius`, `Exo.Water.MistDensity` (own mist base density override or pack
Density), `Exo.Water.MistEmissive` (brightness multiplier), `Exo.Water.MistCoverage`.

---

## 3. Performance

Measured from the 4 Hz `ExoWaterAtmosphere` logs (`%LOCALAPPDATA%\Temp\opencode\fog_*.log`):

| Metric | Value |
|---|---|
| Pool | `MaxMistActors = 12` slots → at most **12 actors**, each `AExoWaterMistPuff` = 3 `SM_MistPuff` components (672 tris each) → ≤ 36 translucent draws / 24,192 tris worst case; typical river/side view 12 active actors, lake side 4 active (1 lake + 3 rivers) with the other 8 slots faded out and hidden |
| `UpdateAtmosphere` (target collection + bucketisation + slot advance + 36 MID updates) | **0.44–1.09 ms** typical (river: `update=0.819 ms`, periodic 0.68–0.96 ms; lake: `update=0.441 ms`, periodic 0.23–0.33 ms); first update after spawn 14–22 ms (spawns 12 actors, loads mesh/material/MIDs, builds river buckets); `MistMode 0` path 0.001–0.014 ms |
| Tick | 4 Hz (`TickInterval = 0.25 s`), no actor tick on puff actors (0.0 ms), no collision/shadow/decals/Nanite, zero cost when `Exo.Water.MistMode 0` (no actors, targets = 0) |
| CPU culling / sorting | river buckets TMap (≤ ~64 entries for 80 m), sorted by distance; `CollectRiversInBox` 30–36 segments / 1 ms incl. buckets. `SampleColumn` fallback grid only runs when `CollectRiversInBox` returns 0 segments (17×17 + width marches, cached 2.5 s / 6 m) |
| GPU | 36 two-sided translucent quads-puffs (lightweight 223-instruction PS, 3 samplers); QA machine FPS unaffected within noise vs `MistMode 0` (not A/B-timed because 4 concurrent QA game windows were running on the shared RTX 2070 SUPER during the final passes — `Video memory has been exhausted` HUD warnings in some captures are from those concurrent agents' instances, not from the mist: same warning appears with `MistMode 0`) |

---

## 4. QA (windowed 1920×1080 Medium, seed 12346, private save slots, final build 02:34 DLL)

All captures are exact 1920×1080 client-area frames via `Scripts/mist/fog_capture.py` (Win32 PrintWindow + client
crop). Logs in `%LOCALAPPDATA%\Temp\opencode\fog_final_river.log`, `fog_final_lake.log`, `fog_lake_final2.log`,
`fog_qa_ab.log`, `fog_qa_pack.log`.

### 4.1 River (stream at `(-40700, 16300)`, surface 14.0 m, depth 21 cm, flow 64 cm/s; `ExoWaterRiver`, then walk
back + strafe to the bank, pitch 5°, 4 yaw steps of 500 mouse counts ≈ 90° each at the same spot)

| Screenshot (`Docs/Screenshots/`) | View | Mist |
|---|---|---|
| `stage52_fog_river_toward.png` | facing the stream across it (water foreground right/centre, opposite bank and trees) | soft pale-blue veil over the stream surface and bank, waterline still readable, no hard edges |
| `stage52_fog_river_upstream.png` | facing upstream along the stream (river runs from the foreground into the distance) | thickest view: fog bank hugging the water, river fades into soft mist, trees/bank behind stay sharp |
| `stage52_fog_river_side.png` | sideways along the stream (stream on the left, sand/grass right) | mist band over the stream on the left, soft transition onto the sand |
| `stage52_fog_river_away.png` | turned ~180° from the upstream view (meadow/hill ahead, stream at right behind the tree) | mist visible as pale haze over the stream on the right and a distant low mist patch over the next reach; no popping or disappearance |
| `stage52_fog_river_side_mist_off.png` | same camera as `stage52_fog_river_side.png` after `Exo.Water.MistMode 0` | river crisp/dark turquoise, mist gone — confirms the veil in the ON frame is the mist layer |

Log (final river session `fog_final_river.log`):
```
ExoWaterAtmosphere: mist backend = own-mist (Exo.Water.Mist=1, Exo.Water.MistMode=1; own assets: mesh /Game/Water/Mist/SM_MistPuff, material /Game/Water/Mist/M_MistSoft).
ExoWaterAtmosphere: backend=own-mist targets=12 (lakes=0 rivers=12 falls=0; riverSegments=36 riverSource=CollectRiversInBox) active=12 spawnedTotal=12 update=0.819 ms.
ExoWaterAtmosphereStats: backend=own-mist mode=1 active=12 spawnedTotal=12 slots=12 targets=12 [lakes=0 rivers=12 falls=0; riverSegments=36 riverSource=CollectRiversInBox] update=0.819 ms ...
  slot 0: actor=ExoWaterMistPuff_0 kind=river target=1 region=30998 alpha=1.00 strength=0.82/0.82 loc=(-39977, 16383, 1584) scale3d=(884, 461, 260) cm
  ...
ExoWaterAtmosphere: mist backend = off (Exo.Water.Mist=1, Exo.Water.MistMode=0; ...).
ExoWaterAtmosphereStats: backend=off mode=0 active=0 spawnedTotal=12 slots=12 targets=0 [lakes=0 rivers=0 falls=0; riverSegments=0 riverSource=none] update=0.002 ms ...
```
Own-mist slot diagnostics (`fog_lake_final2.log`, startup): `PuffA mesh=/Game/Water/Mist/SM_MistPuff.SM_MistPuff visible=1 translucent=1 shadow=0 ... MID Density=0.620 Alpha=0.164 Brightness=1.26 SoftPower=2.20 Color=(0.62,0.74,0.86)`; no `LogMaterial` / `LogStaticMesh` warnings, no Nanite warnings after the fix (§2.1).

### 4.2 Lake (66 m lagoon, `ExoWaterLake` → shore `(-46766, 1373, 1783)`, lake centre `(-49483, -5935)`, surface 16.4 m)

| Screenshot (`Docs/Screenshots/`) | View | Mist |
|---|---|---|
| `stage52_fog_lake_toward.png` | from the shore facing the lake centre / far islands | low soft mist veil lying on the water (pale band over the mid/far lake, soft shoreline transition), no dome wall, no hard silhouette |
| `stage52_fog_lake_away.png` | turned ~180° to face the shore/meadow behind | shoreline/water only on the left, no artificial fog where there is no water target (the lake mist veil stays over the lake, not on the camera) |
| `stage52_fog_lake_side.png` (temp, optional) | 90° along the shore | lake water + trees, mist only where the lake body is in view |

Log (`fog_final_lake.log` + `fog_lake_final2.log`):
```
ExoWaterLake: lake r=66 m at (-49483, -5935), surface 16.4 m; teleported to shore (-46766, 1373, 1783), 269 m from the lake.
ExoWaterAtmosphere: backend=own-mist targets=4 (lakes=1 rivers=3 falls=0; riverSegments=1 riverSource=CollectRiversInBox) active=4 spawnedTotal=12 update=0.231 ms.
ExoWaterAtmosphereStats: backend=own-mist mode=1 active=4 spawnedTotal=12 slots=12 targets=4 [lakes=1 rivers=3 falls=0; riverSegments=1 riverSource=CollectRiversInBox] update=0.441 ms ...
```
(Pool reuse across a teleport: the 12 actors created at the spawn area are reused/faded out; at the lake only 4 targets are in range → `active=4`, `spawnedTotal=12` unchanged; switching `Exo.Water.MistMode 0` logged `mist backend = off` and `active=0`.)

### 4.3 Facing test summary

* Same spot, 4 yaw directions (0°/90°/180°/270°) at the river: mist is visible in **all four** frames (toward,
  upstream, side, away) — it is world-space two-sided geometry, not camera-facing, so no view direction hides it.
* Walking through / standing close to the puffs: no clipping or sudden disappearances (two-sided material +
  `abs(N·V)` limb + 40→260 cm near-camera fade + 140 cm `DepthFade`); fade in/out 2 s; target moves interpolated; river
  strength eases to 0 over the last 16 m of the 80 m range so puffs never pop in/out at the edge.
* `Exo.Water.MistMode 0` at the same camera removes the veil instantly; `MistMode 2` reproduces the legacy pack
  behaviour described in §1.3 (single additive sphere, view/position dependent).
* Note on numeric diff: a per-pixel ON/OFF diff at the same camera is dominated by animated water, foliage and hand
  sway (and auto-exposure shifts from the added haze), so the verification is visual A/B (`stage52_fog_river_side.png`
  vs `stage52_fog_river_side_mist_off.png`) plus the logs above. Some final-pass screenshots show a red
  `Video memory has been exhausted (... over budget)` HUD line: 4 other agents' game windows were running on the same
  RTX 2070 SUPER at the time (it also appears with mist off, e.g. `stage52_fog_river_side_mist_off.png`), so it is
  QA-machine contention, not the mist.

### 4.4 Self-test (plan §11)

`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`
on the 02:34 build: **`=== Self-test finished: 404 checks, 0 failures ===`**, exit code 0
(`%LOCALAPPDATA%\Temp\opencode\fog_selftest.log`).

---

## 5. Limitations / notes

* Screenshots `stage52_fog_river_*.png` were captured on the 02:09 build; the only later material change was the
  noise-layer weighting (0.62/0.38 → 0.45/0.55) and lake veil tuning — river geometry/density/colour defaults are
  identical in the final 02:34 build (`fog_final_river.log` stats show the same 12 river puffs, `scale3d=(884, 461, 260)`
  etc.). Lake screenshots are from the final build and carry the concurrent-QA video-memory HUD warning in the
  top-left corner.
* River puffs are flat ellipsoids aligned to the averaged segment direction per 13 m bucket; on sharp bends two
  neighbouring puffs can overlap at an angle (intended, reads as thicker mist).
* The fallback `SampleColumn` grid (17×17, 8 m step) only runs if `CollectRiversInBox` returns no segments; its width
  estimate is coarse (±2 m steps). Primary path is `CollectRiversInBox` everywhere tested (`riverSource=CollectRiversInBox`).
* `CollectRiversInBox` segment width/surface are taken at their 8 m hydro cells; bucket averaging smooths steps.
* Legacy `Exo.Water.MistMode 2` now also receives river targets (spheres of uniform scale `max(along, across)/50`,
  clamped by `MistScaleMax`), so it is more populated than in Stage 3, but it still inherits the pack's one-sided
  additive Volume material and is not recommended.
* No changes to `ExoHydrology.*`, `ExoWaterSimulation.*`, `ExoWaterRenderer.*`, Construction/Character/UI files, or
  self-tests. `/Game/FogArea` assets were only read.

---

## 6. Files changed / added

| Path | Change |
|---|---|
| `Source/ExoWorld/Water/ExoWaterAtmosphere.h/.cpp` | rewritten mist system: `AExoWaterMistPuff` (3 soft ellipsoid puffs, MIDs), backend cvar `Exo.Water.MistMode` (1 = own mist default, 2 = legacy pack, 0 = off), river targets from `CollectRiversInBox` with deterministic 13 m buckets + `SampleColumn` fallback, updated lake veil, waterfall wisps, 4 Hz tick, 12-slot pool, wind drift, eased fade/scale, detailed `ExoWaterAtmosphereStats` (backend, lakes/rivers/falls, segments/source, per-slot kind/region/alpha/cm scale) |
| `Scripts/mist/gen_mist_assets.py` | procedural CC0 `SourceArt/Mist/T_MistNoise.png` + `SM_MistPuff.gltf` + `gen_report.json` |
| `Scripts/mist/build_mist_assets.py` | UE 5.9 Python asset pipeline → `/Game/Water/Mist/{T_MistNoise,M_MistSoft,SM_MistPuff}`, Nanite disabled on the mesh, compile-checked material, `SourceArt/Mist/build_report.json` |
| `Scripts/mist/inspect_fogarea.py` | read-only pack inspection → `Saved/mist_tools/fogarea_deep.txt` |
| `Scripts/mist/fog_launch.ps1`, `fog_shot.py`, `fog_capture.py` | windowed QA helpers (launch private slot + QAScript, mouse turn, exact 1920×1080 PrintWindow client capture) |
| `SourceArt/Mist/*` | `T_MistNoise.png`, `SM_MistPuff.gltf`, `gen_report.json`, `.import_manifest.json`, `build_report.json` |
| `Content/Water/Mist/*` | `T_MistNoise.uasset`, `M_MistSoft.uasset`, `SM_MistPuff.uasset` (under AlwaysCook `/Game/Water`) |
| `Docs/Screenshots/stage52_fog_{river_toward,river_upstream,river_side,river_side_mist_off,river_away,lake_toward,lake_away}.png` | QA captures (1920×1080) |
| `STAGE_5_2_FOG.md` | this document |
