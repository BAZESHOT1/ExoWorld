# ExoWorld Stage 2 — Graphics & Vegetation Asset Pipeline

Stage 2 («Растительность») graphics deliverables for Unreal Engine 5.9 (DX12 / SM6 / Lumen / VSM):
realistic CC0 vegetation meshes, wind-animated PBR master materials driven by `MPC_ExoWind`, 24 material
instances, `render_manifest.json` for the runtime, 15 synthesized SoundWaves, and the headless import +
verification scripts. Source provenance and licenses are in [`STAGE_2_ASSET_SOURCES.md`](../STAGE_2_ASSET_SOURCES.md).

> **Stage 2.5 update (see §12):** materials gained volume (bark detail normal + height cavity, Two-Sided
> Foliage subsurface transmission on foliage/grass, per-instance/world hue-value variation, root→tip grass
> gradient) and the render manifest is now a hybrid: the user-owned **Frostscape** pack (read-only
> `/Game/Frostscape/…`, native Nanite meshes + native materials) is the primary source for conifers, shrubs
> and grass, while Agent I's regenerated procedural glTFs remain the source for broadleaf trees (with our
> materials) and as imported fallbacks for the conifers/shrubs/grass. All 40 meshes under
> `/Game/Meshes/Vegetation` are still imported and verified.

All content was built and verified headlessly with `UnrealEditor-Cmd.exe … -run=pythonscript`.

---

## 1. Deliverables at a glance

| Item | Path | Count / details |
|---|---|---|
| Wind MPC | `/Game/Vegetation/MPC_ExoWind` | 2 vector + 5 scalar parameters (exact contract names, §3) |
| Master materials | `/Game/Materials/Vegetation/M_ExoTreeBark`, `M_ExoTreeFoliage`, `M_ExoGrass` | 3, compiled clean (DX12/SM6, `-AllowCommandletRendering`) |
| Material instances | `/Game/Materials/Vegetation/MI_*` | 24: 6 × `MI_Bark_<tree>`, 6 × `MI_Foliage_<tree>`, `MI_Bark_shrub`, `MI_CutWood`, `MI_VegetationDebris`, 6 × `MI_Foliage_shrub_*`, 3 × `MI_Grass_*` |
| Meshes | `/Game/Meshes/Vegetation/SM_*` | 40: 18 tree (6 keys × 2 variants + `_lod`), 12 shrub (4 keys × 2 + `_lod`), 9 grass (3 keys × 2 + `_lod`), `SM_Axe` |
| Manifest | `Content/Vegetation/render_manifest.json` | schema v1; 13 species, 26 detailed + 13 low entries (39 meshes) |
| Textures | `/Game/Textures/Vegetation/...` | 49 Texture2D: 22 Poly Haven shrub/grass, 1 dry grass, 9 Poly Haven bark, 9 ambientCG bark/wood, 6 leaf-card tiles, 3 utility |
| Sounds | `/Game/Audio/Vegetation/S_*` | 15 SoundWaves (WAV 44.1 kHz / 16-bit / mono, 0.46–1.90 s) |
| Source art | `SourceArt/Vegetation/{Raw,Prepared,Generated,Audio}/` | raw downloads 63.8 MB on disk, prepared GLBs + leaf tiles 12.9 MB, Agent 2 glTFs, WAVs 1.4 MB |
| Scripts | `Scripts/vegetation/` | `fetch_vegetation_assets.py`, `prepare_polyhaven_models.py`, `synthesize_vegetation_audio.py`, `import_vegetation_assets.py`, `verify_vegetation_assets.py`, `run_ue_python.ps1` (plus Agent 2's `gen_vegetation_meshes.py`) |
| Reports | `SourceArt/Vegetation/{source_manifest,import_report,verify_report}.json`, `Prepared/prepared_manifest.json`, `Audio/audio_manifest.json` | machine-readable build/verify records |

Content sizes: `Meshes/Vegetation` 11.4 MB (40 files), `Materials/Vegetation` 0.3 MB (27 files),
`Textures/Vegetation` 37.5 MB (49 files), `Audio/Vegetation` 0.9 MB (15 files), `Vegetation` MPC + manifest.

### 1.1 Real Poly Haven geometry vs. procedural fallback (what is actually in the game)

| Manifest group | Geometry source | Textures | Imported assets |
|---|---|---|---|
| **Shrubs** `shrub_low`, `shrub_thicket`, `shrub_tall`, `shrub_broad` | **Real Poly Haven scans** (`shrub_03`, `fern_02`, `shrub_02`, `shrub_01`, `nettle_plant`), prepared by `prepare_polyhaven_models.py` | original Poly Haven diff/nor_gl/arm | 12 meshes (8 detailed + 4 LOD) |
| **Grass** `grass_meadow`, `grass_tall`, `grass_dry` | **Real Poly Haven scans** (`grass_bermuda_01`, `grass_medium_02`, dry via `dry_diff`) | original Poly Haven + dry_diff; dry = straw tint | 9 meshes (6 detailed + 3 LOD) |
| **Trees** `spruce`, `fir`, `pine`, `birch`, `oak`, `beech` | **Agent 2 procedural glTFs** (`SourceArt/Vegetation/Generated/SM_Tree_<key>_<0|1|_lod>.gltf`) | our composed Poly Haven leaf-card tiles (`T_Leaf_*_D`, alpha-masked) + Poly Haven/ambientCG bark PBR sets | 18 meshes |
| **Axe** `SM_Axe` | Agent 2 procedural glTF | `MI_CutWood` (ambientCG Wood095) handle, Stage 1 `/Game/Materials/MI_iron` head | 1 mesh |

Why not Poly Haven tree meshes: the Poly Haven tree glTF packages are 1–17 M triangles and 46–960 MB
each (`fir_tree_01` 487 MB, `pine_tree_01` 958 MB, `tree_small_02` 101 MB, `jacaranda_tree` 215 MB);
they are unusable for HISM forests and would blow the download budget. Their **texture maps** are used
instead (twig/leaf/bark atlases, 1k) on the lightweight procedural trees (which carry proper vertex-colour
wind masks), so every game tree still shows real Poly Haven foliage/bark imagery. Agent 2's procedural
shrubs/grass and the Poly Haven raw shrub meshes are not used; the import script still supports the
`Generated/SM_Shrub_*` / `SM_Grass_*` files unchanged if a switch is ever needed (edit `build_mesh_specs`).

---

## 2. Pipeline & how to re-run

```powershell
# 0) (once / if raw downloads are missing) CC0 downloads: Poly Haven 1k glTF + maps, ambientCG 1K-JPG
& 'C:\Users\vital\AppData\Local\Programs\Python\Python312\python.exe' Scripts\vegetation\fetch_vegetation_assets.py

# 1) Prepare Poly Haven inputs: merged/decimated shrub & grass GLBs + leaf-card tiles + packed ARM + utility textures
& 'C:\Users\vital\AppData\Local\Programs\Python\Python312\python.exe' Scripts\vegetation\prepare_polyhaven_models.py

# 2) Synthesize the 15 sound placeholders (WAV)
& 'C:\Users\vital\AppData\Local\Programs\Python\Python312\python.exe' Scripts\vegetation\synthesize_vegetation_audio.py

# 3) (Agent 2) procedural fallback glTFs for trees + axe (already generated; needed by the importer)
& 'C:\Users\vital\AppData\Local\Programs\Python\Python312\python.exe' Scripts\vegetation\gen_vegetation_meshes.py

# 4) Import / build everything in Unreal + write render_manifest.json (idempotent; ~30 s on re-run, ~10 min first import)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 `
    -Script Scripts\vegetation\import_vegetation_assets.py -LogName import_veg
#   equivalent raw command:
#   UnrealEditor-Cmd.exe ExoWorld.uproject -run=pythonscript -script=Scripts/vegetation/import_vegetation_assets.py ^
#       -unattended -nop4 -nosplash -stdout -AllowCommandletRendering

# 5) Read-only verification (compiles the 3 masters, checks MPC/MIs/textures/manifest/meshes/sounds)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 `
    -Script Scripts\vegetation\verify_vegetation_assets.py -LogName verify_veg
```

Notes:

* `run_ue_python.ps1` wraps `UnrealEditor-Cmd.exe` with `-unattended -nop4 -nosplash -stdout -FullStdOutLogOutput
  -AllowCommandletRendering` and writes `Saved/Logs/ExoWorld_<LogName>.log`. (PowerShell execution policy may block
  `.ps1`; call it through `powershell -NoProfile -ExecutionPolicy Bypass -File …` as shown.)
* **Do not run the importer while another editor/game process (`UnrealEditor.exe -game …`) has the project open**:
  UE memory-maps loaded `.uasset` files, so re-saving an asset that another process has loaded fails with
  `Error moving file '<asset>.uasset' to 'Saved/…tmp'`. Close the running game/editor first.
* **Incremental mesh import:** the importer hashes each source glTF/GLB (SHA-1) and stores it in
  `SourceArt/Vegetation/import_report.json`; unchanged meshes are loaded and re-finalized (material remap,
  Nanite off, collision strip, bounds/offset re-measure) instead of re-imported. Set the environment variable
  `EXOWORLD_VEG_REIMPORT=1` or pass `-ExoVegReimport` on the command line to force a full re-import of all 40
  meshes (~8–9 min under `-AllowCommandletRendering`). First-time import of all 40 meshes took ~8.3 min.
* The script is idempotent: textures are re-imported with `replace_existing`, masters are rebuilt on the same
  asset (`delete_all_material_expressions`), MIs are cleared/re-applied, MPC is only rewritten if parameters
  differ, the manifest JSON is overwritten atomically by `write_text`.

### 2.1 Importer stages (`import_vegetation_assets.py`)

1. **MPC** — creates/updates `MPC_ExoWind` with the exact 7 parameters (§3).
2. **Textures (49)** — `AssetImportTask` + `configure_texture`:
   * `BC`: sRGB, `TC_DEFAULT`, `compression_no_alpha=True`;
   * `BC_ALPHA` (leaf tiles `T_Leaf_*_D`): sRGB, `TC_DEFAULT`, `compression_no_alpha=False` (keeps opacity mask);
   * `N_GL` (Poly Haven `*_nor_gl_*`): linear, `TC_NORMALMAP`, **`flip_green_channel=True`** (OpenGL → DirectX);
   * `N_DX` (ambientCG `NormalDX`, Poly Haven `nor_dx`, flat normal): linear, `TC_NORMALMAP`, no flip;
   * `DATA` (ARM packs, white): linear, `TC_DEFAULT`.
3. **Master materials** — graphs rebuilt via `MaterialEditingLibrary` with `Custom` HLSL nodes for WPO /
   colour math, `CollectionParameter` nodes bound to `MPC_ExoWind`, compiled through `recompile_material` +
   `get_material_error_expressions` + `get_statistics` (§4–§5).
4. **Material instances (24)** — `MaterialInstanceConstant`, parent set, all overrides cleared and reapplied,
   `update_material_instance`, saved (§6).
5. **Meshes (40)** — for each spec: `AssetImportTask` (Interchange glTF) into `…/Vegetation/_staging`, take the
   imported `StaticMesh`, rename it to the flat final path `/Game/Meshes/Vegetation/SM_…` (the runtime contract
   `ExoVegetationRenderLibrary` / naming fallback expects flat assets), delete the staging leftovers
   (`/Materials/*` placeholders), assign MIs to every material slot by slot-name heuristics, disable Nanite,
   strip collision (`EditorStaticMeshLibrary.remove_collisions`), save, measure `get_bounding_box()`; staging
   directory removed at the end.
6. **Manifest** — built from the list of meshes that actually exist and imported successfully (§7).
7. **Audio (15)** — `AssetImportTask` WAV → `SoundWave` at `/Game/Audio/Vegetation/S_*`, saved.
8. **Required-asset gate** — any missing mesh/MI/master/MPC/SoundWave is reported as an error and fails the run.

Slot → material mapping (per imported slot name, case-insensitive): `bark|trunk|wood|branch|stem` →
`MI_Bark_*`; `leaf|leaves|twig|needle|frond|foliage|grass` → `MI_Foliage_*` / `MI_Grass_*`; `handle` →
`MI_CutWood`; `head|metal` → `/Game/Materials/MI_iron`; fallback by slot index (trees: slot 0 bark, slot 1
foliage). Every tree mesh has exactly two slots: `Bark → MI_Bark_<key>` and `Foliage → MI_Foliage_<key>`.

### 2.2 Source preparation (`prepare_polyhaven_models.py`)

Pure Python 3.12 + numpy + Pillow (no UE). For each Poly Haven model: reads the raw 1k glTF, re-bases each
selected node on its own base (XZ bbox centre, lowest vertex at y=0), rotates/scales/translates it according
to the table in §8, merges nodes, optional vertex-clustering decimation (`cluster_decimate`: grid clustering
of positions/normals/UVs, degenerate and duplicate faces dropped, binary search on cell size for the tri
target), recomputes smooth normals, paints `COLOR_0`, recentres base to origin and writes a single-file
binary `.glb` (float32 POSITION/NORMAL/TEXCOORD_0/COLOR_0 + uint32 indices, no embedded textures).
Leaf-card tiles are built by extracting sprites from Poly Haven alpha masks (row-run connected components →
bounding boxes), tinting + filling transparent texels with mean leaf colour to avoid dark mip halos, then
alpha-compositing randomly rotated/scaled sprites into a 1024² RGBA tile.

---

## 3. Wind material parameter collection — `MPC_ExoWind`

Asset: `/Game/Vegetation/MPC_ExoWind.MPC_ExoWind` (created by the importer; loaded/written at runtime by
`UExoWindSubsystem`, path `ExoVegetationAssets::WindMpcPath`).

| Parameter | Type | Default | Meaning / runtime value (per `ExoWindSubsystem.cpp`) |
|---|---|---|---|
| `WindDir` | Vector | (1, 0, 0, 0) | Wind direction in XY. At runtime the subsystem writes **unit direction × EffectiveStrength** with Z=0. Materials normalise `WindDir.xy` and multiply by `WindStrength`, so WPO scales linearly with strength whether `WindDir` is a plain direction (asset default) or pre-scaled (runtime). |
| `WindStrength` | Scalar | 0.35 | 0…1.5 effective strength (`Strength + Gust*GustBoost`). Main amplitude scale for sway/bend/flutter. |
| `Gust` | Scalar | 0.2 | 0…1 slow gust envelope: adds sway ripple, raises flutter and grass gust factor. |
| `WindTime` | Scalar | 0.0 | Elapsed world seconds; all phases are driven by it (never by engine time), so wind can be paused/overridden deterministically. |
| `PlayerPos` | Vector | (0, 0, 0, 0) | Player/camera world position in cm (grass push only). |
| `PlayerPushRadius` | Scalar | 190.0 | Push radius in cm (grass only; 0 disables). |
| `PlayerPushStrength` | Scalar | 0.85 | 0…1 push strength multiplier (grass only). |

The verifier reads the saved collection back and checks names, types and defaults (float32 tolerance 1e-4).
Runtime log proof (`Saved/Logs/axe_smoke9.log`): `ExoWind: material parameter collection loaded
(/Game/Vegetation/MPC_ExoWind.MPC_ExoWind)` with no missing-parameter warnings.

---

## 4. Vertex colour & mesh contract

All vegetation meshes (procedural Agent 2 glTFs **and** Poly Haven prepared GLBs) share one `COLOR_0` contract
that the master materials read through `VertexColor`:

| Channel | Trees (bark / foliage) | Shrubs (Poly Haven) | Grass (Poly Haven) | Used by material |
|---|---|---|---|---|
| **R** | sway weight 0 base → 1 top (bark: trunk/branch height; foliage: leaf cards by height) | sway weight = height fraction | blade height factor 0 root → 1 tip | WPO weight `w = saturate(max(R, LocalZ / HeightCm))` |
| **G** | foliage flutter weight: 0 on bark/trunk → ≈1 on leaf/needle cards | smooth flutter weight (0.15 + 0.6·h + 0.25·radial) | per-blade random (or per-vertex variation noise) | Tree foliage: flutter weight (`fw = saturate(G)`). Never used for WPO in bark/grass. |
| **B** | ambient occlusion (0.56…1.0, inner/lower darker) | AO 0.55…1.0 | AO 0.50…1.0 | albedo AO (AOAlbedoStrength) and material AO (AOStrength) |
| **A** | 1 | 1 | 1 | unused (reserved) |

`G` in tree foliage is intentionally smooth per surface on Poly Haven shrubs (not per-vertex random), because
the foliage material displaces by `G × flutter` — a per-vertex random `G` would tear the mesh. Grass WPO
does not read `G`; its phase is per-instance (`PerInstanceRandom`) plus a spatial phase from local position.

**LocalPosition** (`MaterialExpressionLocalPosition`, outputs `XYZ`, `XY`, `Z`) is available in UE 5.9 and
works in WPO for HISM instances: it gives the vertex position in the instance's local space (cm, Z up,
origin at the plant base). It is the per-instance height fallback for meshes whose `R` mask is unusable
(raw/plain meshes): `w = saturate(max(VertexColor.r, LocalPosition.z / HeightCm))`. For our meshes `R`
already encodes the exact per-vertex weight and `LocalPosition.z / HeightCm` is the smooth normalised
height; the `max` makes the material robust for either.

Import verification of vertex colours: Interchange imports `COLOR_0` into the static mesh by default — an
A/B import of `SM_Grass_grass_tall_0.glb` with and without `COLOR_0` produced 156 842 vs 135 807 byte
`uasset`s (same geometry, 1 542 verts), i.e. the with-colour mesh carries an extra per-vertex colour
stream. All 21 prepared GLBs and all 33 Agent 2 glTFs written `COLOR_0` as float/unsigned-short RGBA
(checked in `prepared_manifest.json` → `vc_range`, `col` min/max in `manifest_generated.json`).

---

## 5. Master materials

Common settings: Material Domain Surface, Shading Model `MSM_DEFAULT_LIT`, `UsedWithStaticMesh` and
`UsedWithInstancedStaticMeshes` = true (HISM), localised colour math in `Custom` HLSL nodes, 3 texture samples
(BaseColor, Normal, ARM) + 4 MPC/parameter paths. All textures are true PBR samples from the source maps;
normal maps are tangent-space; metallic is 0 for all vegetation materials.

### 5.1 `M_ExoTreeBark` — opaque bark / wood

| Property | Value |
|---|---|
| Blend Mode / Two Sided | `BLEND_OPAQUE` / `False` |
| Expressions / Parameters | 27 expressions; 8 scalar + 2 vector + 3 texture parameters |
| Compiled stats (DX12/SM6) | 188 vertex instructions, 223 pixel instructions, 3 pixel samples, 3 vertex samples, 0 errors |

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `BaseColorTex` | Texture (color, sRGB) | `T_Bark012_D` | Bark/wood albedo |
| `NormalTex` | Texture (normal) | `T_Bark012_N` | Tangent-space normal (DirectX) |
| `ARMTex` | Texture (linear) | `T_Bark012_ARM` | R = AO, G = Roughness, B = Metallic (unused) |
| `BaseColorTint` | Vector | (1, 1, 1) | Linear albedo tint |
| `BarkTileUV` | Vector | (2, 12, 1) | UV tiling (U around trunk, V along height) |
| `BarkTextureScale` | Scalar | 1.0 | Global multiplier on `BarkTileUV`: `UV = UV0 · BarkTileUV.xy · BarkTextureScale` |
| `SwayAmplitudeCm` | Scalar | 55 | Max horizontal sway at weight = 1 and strength = 1 (cm) |
| `HeightCm` | Scalar | 1500 | Tree/plant height for the `LocalZ / HeightCm` fallback (cm) |
| `Desaturation` | Scalar | 0.0 | 0 = source colour, 1 = luminance |
| `AOAlbedoStrength` | Scalar | 0.45 | How much vertex AO (B) darkens albedo |
| `AOStrength` | Scalar | 0.8 | How much vertex AO (B) multiplies the AO output |
| `RoughnessScale`, `RoughnessBias` | Scalar | 1.0, 0.0 | `Roughness = saturate(ARM.G · Scale + Bias)` |

Graph equations:

```text
UV        = UV0.xy * BarkTileUV.xy * BarkTextureScale
BaseColor = lerp(Tex.rgb, lum(Tex.rgb), Desaturation) * BaseColorTint * lerp(1, VC.B, AOAlbedoStrength)
Normal    = NormalTex.rgb                       (tangent space, DirectX)
Roughness = saturate(ARM.G * RoughnessScale + RoughnessBias)
AO        = saturate(ARM.R * lerp(1, VC.B, AOStrength))
Metallic  = 0
WPO       = sway (§5.4)                         (0 when SwayAmplitudeCm = 0)
```

### 5.2 `M_ExoTreeFoliage` — masked two-sided foliage (trees + shrubs)

| Property | Value |
|---|---|
| Blend Mode / Two Sided | `BLEND_MASKED` (Opacity Mask Clip 0.333) / `True` |
| Expressions / Parameters | 28 expressions; 10 scalar + 1 vector + 3 texture parameters |
| Compiled stats (DX12/SM6) | 202 vertex instructions, 226 pixel instructions, 3 pixel samples, 3 vertex samples, 0 errors |

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `BaseColorTex` | Texture (color RGBA, sRGB) | `T_Leaf_Oak_D` | Albedo (+ alpha = leaf-card opacity mask) |
| `NormalTex` | Texture (normal) | `T_VegFlatNormal` | Tangent-space normal |
| `ARMTex` | Texture (linear) | `T_VegArmDefault` (AO 1, Rough 0.78) | R = AO, G = Roughness |
| `BaseColorTint` | Vector | (1, 1, 1) | Linear tint |
| `SwayAmplitudeCm` | Scalar | 44 | Trunk/branch sway amplitude (0.8 × bark default) |
| `HeightCm` | Scalar | 1500 | Height fallback for weight |
| `FlutterAmplitudeCm` | Scalar | 5.0 | Leaf/needle flutter amplitude |
| `FlutterFrequency` | Scalar | 3.5 | Flutter angular frequency (rad/s) |
| `OpacityMaskStrength` | Scalar | 1.0 | `OpacityMask = lerp(1, BaseColorTex.a, OpacityMaskStrength)`; 1.0 for alpha-masked leaf cards, 0.0 for opaque geometry leaves (Poly Haven shrubs; mask = 1) |
| `Desaturation`, `AOAlbedoStrength` (0.35), `AOStrength` (0.75), `RoughnessScale` (1.0), `RoughnessBias` (0.0) | Scalar | | As in §5.1 |

`BaseColor`/`Normal`/`Roughness`/`AO` follow the same equations as bark (with `VC.B` AO). No tiling on UV0:
card UVs are authored 0..1 across each leaf card; Poly Haven shrub UVs are the original atlas UVs.

### 5.3 `M_ExoGrass` — masked two-sided grass with bend, flutter and player push

| Property | Value |
|---|---|
| Blend Mode / Two Sided | `BLEND_MASKED` / `True` |
| Expressions / Parameters | 33 expressions; 11 scalar + 1 vector + 3 texture parameters |
| Compiled stats (DX12/SM6) | 229 vertex instructions, 230 pixel instructions, 3 pixel samples, 3 vertex samples, 0 errors |

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `BaseColorTex`, `NormalTex`, `ARMTex`, `BaseColorTint` | | grass_medium_02 maps / (1,1,1) | PBR inputs |
| `BendAmplitudeCm` | Scalar | 26 | Max bend at tip weight 1, strength 1 (cm) |
| `HeightCm` | Scalar | 40 | Clump height for `LocalZ / HeightCm` fallback |
| `FlutterAmplitudeCm` | Scalar | 3.0 | Extra tip flutter |
| `FlutterFrequency` | Scalar | 5.5 | Flutter angular frequency (rad/s) |
| `VariationStrength` | Scalar | 0.22 | Per-blade colour variation from `VC.G`: `0.80 + 0.40·VC.G` |
| `OpacityMaskStrength` | Scalar | 0.0 | 0 = opaque geometry blades (mask = 1); set 1.0 only for alpha-cut grass cards |
| `Desaturation`, `AOAlbedoStrength` (0.35), `AOStrength` (0.8), `RoughnessScale`, `RoughnessBias` | Scalar | | As in §5.1 |

Grass base colour:

```text
BaseColor = lerp(Tex.rgb, lum(Tex.rgb), Desat) * BaseColorTint * lerp(1, 0.80 + 0.40*VC.G, VariationStrength)
            * lerp(1, VC.B, AOAlbedoStrength)
```

### 5.4 WPO formulas (Custom HLSL)

All WPO offsets are **world-space** (cm), horizontal in XY (plus a small downward drop for grass so blades
appear to keep their length). `PerInstanceRandom` (0..1) gives every HISM instance its own phase
(`phase = Rand * 2π`), so a field never waves in lock-step. `WindDir.xy` is normalised to `dir`;
`perp = (-dir.y, dir.x)`; `WStr = WindStrength`; `WGust = Gust`; `WTime = WindTime`.

**Bark (`M_ExoTreeBark`)** — root fixed, quadratic height response:

```hlsl
w      = saturate(max(VCR, LocalPos.z / max(HeightCm, 1)));   // 1.0 for root vertices (R=0, Z=0)
sway   = w * w;
osc    = 1 + 0.25 * sin(WTime * 0.7 + phase + LocalPos.x * 0.0015 + LocalPos.y * 0.001);
ripple = 1 + 0.18 * WGust * sin(WTime * 1.9 + phase * 1.7 + LocalPos.z * 0.01);
WPO.xy = dir * SwayAmplitudeCm * WStr * sway * osc * ripple;
WPO.z  = 0;
```

**Tree foliage (`M_ExoTreeFoliage`)** — trunk/branch sway + leaf flutter:

```hlsl
w        = saturate(max(VCR, LocalPos.z / max(HeightCm, 1)));
swayPart = dir * SwayAmplitudeCm * WStr * w*w * osc * (1 + 0.20*WGust*sin(WTime*1.9 + phase*1.7 + LocalPos.z*0.01));
fl       = FlutterAmplitudeCm * WStr * (0.35 + 0.65 * WGust);      // WindStrength * (0.35 + 0.65*Gust)
fw       = saturate(VCG);                                         // 0 on bark/trunk vertices -> no flutter
fp       = WTime * FlutterFrequency + phase + dot(LocalPos.xy, float2(0.011, 0.007)) + LocalPos.z * 0.013;
fo       = sin(fp) + 0.5 * sin(fp * 1.73 + 1.3);
flutter  = dir * (fl * fw * fo * 0.65) + perp * (fl * fw * 0.45 * sin(fp * 0.83 + 2.1));
WPO.xy   = swayPart + flutter;   WPO.z = 0;
```

**Grass (`M_ExoGrass`)** — bend along the wind, secondary cross sway, tip flutter and player push:

```hlsl
w      = saturate(max(VCR, LocalPos.z / max(HeightCm, 1)));        // 0 at root -> 1 at tip
wave   = 0.5 + 0.5 * sin(WTime * 1.15 - dot(WorldPos.xy, dir) * 0.004 + phase);   // travelling gust wave
bend   = dir * BendAmplitudeCm * WStr * pow(w, 1.8) * (0.62 + 0.38 * wave) * (0.55 + 0.45 * WGust);
bend  += perp * BendAmplitudeCm * 0.16 * WStr * w*w * sin(WTime * 1.7 + phase * 1.3 + LocalPos.z * 0.02 + LocalPos.x * 0.03);
fl     = FlutterAmplitudeCm * WStr * (0.35 + 0.65 * WGust) * w;
fp     = WTime * FlutterFrequency + phase * 2.3 + LocalPos.x * 0.05 + LocalPos.y * 0.07 + LocalPos.z * 0.11;
bend  += dir * (fl * 0.8 * sin(fp)) + perp * (fl * 0.45 * sin(fp * 1.31 + 1.7));

// player push (radial in XY away from PlayerPos, per-vertex world position from WorldPosition node)
d      = distance(WorldPos.xy, PlayerPos.xy);
pw     = smoothstep(PlayerPushRadius, 0, d) * step(0.5, PlayerPushRadius);   // saturate(1 - d/radius) smoothed
pdir   = (WorldPos.xy - PlayerPos.xy) / max(d, 0.01);
push   = pw * PlayerPushStrength * 28.0 * pow(w, 1.5);
bend  += pdir * push;
WPO.xy = bend;
WPO.z  = -(0.30 * length(bend) * w + 0.25 * push * w);              // keeps bent blades from stretching
```

`WorldPosition` in the vertex stage provides each grass instance vertex's absolute world position (before
WPO), so the push is evaluated per blade tip/clump within `PlayerPushRadius` (190 cm default) and grass
bends away from the nearby player. With `PlayerPushStrength = 0` or radius 0 the push vanishes; with
`PlayerPos = (0,0,0)` and no player near grass there is no push. The whole graph is pure vertex/pixel math
on 3 texture samples; no vertex texture fetches, no scene reads.

### 5.5 Material limitations

* Shading is Default Lit (no Subsurface / Two-Sided Foliage model) to stay robust with Lumen + HISM; leaf
  cards use a flat normal and the default ARM (AO 1, rough ≈ 0.78·RoughnessScale→0.56–0.82) because the
  Poly Haven twig/leaf atlases only provide diff+alpha maps per card tile.
* Alpha-masked trees use `BLEND_MASKED` (early-Z disabled, clip 0.333). Poly Haven shrubs/grass are opaque
  geometry with the mask pinned to 1 by `OpacityMaskStrength = 0`.
* `WPO` is world-space; rotated/scaled HISM instances still bend toward the global wind direction (desired).
* Nanite is disabled on all vegetation meshes (`nanite_settings.enabled = False`) because vertex WPO +
  Nanite is risky/unsupported for this use; meshes are ordinary HISM geometry with 1 LOD (the `_lod` meshes
  are separate low-poly assets, swapped by the runtime).

---

## 6. Material instances

Bark / wood family (parent `M_ExoTreeBark`):

| Instance | Textures (D / N / ARM) | Tint | SwayAmp / HeightCm | BarkTileUV | Notes |
|---|---|---|---|---|---|
| `MI_Bark_spruce` | PH `pine_bark` | (0.66, 0.63, 0.60) | 52 / 2400 | (2, 14) | desat 0.15, dark grey-brown conifer bark |
| `MI_Bark_fir` | ambientCG `Bark014` | (0.88, 0.84, 0.80) | 48 / 1700 | (2, 12) | AOStrength 0.85 |
| `MI_Bark_pine` | PH `pine_bark` | (1.00, 0.86, 0.72) | 50 / 2000 | (2, 14) | warm reddish pine bark |
| `MI_Bark_birch` | PH `bark_willow_02` | (1.06, 1.05, 1.00) | 58 / 1250 | (2, 10) | light/white bark, highest sway frequency species |
| `MI_Bark_oak` | ambientCG `Bark012` | (0.82, 0.78, 0.72) | 46 / 1550 | (2.5, 12) | thick rough oak bark |
| `MI_Bark_beech` | PH `bark_brown_02` | (0.96, 0.94, 0.90) | 52 / 1700 | (2, 12) | smooth grey-brown beech |
| `MI_Bark_shrub` | PH `bark_brown_02` | (0.72, 0.64, 0.54) | 6 / 100 | (1, 1.5) | woody shrub stems (Agent 2 procedural shrub bark slot, if ever used) |
| `MI_CutWood` | ambientCG `Wood095` | (1.00, 0.90, 0.72) | **0** / 100 | (1.5, 1.5) | light fresh wood for the chop notch (`ExoTreeActor`, `ExoVegetationEffects`), RoughnessScale 0.9 |
| `MI_VegetationDebris` | ambientCG `Wood095` | (0.66, 0.53, 0.38) | **0** / 100 | (2.5, 2.5) | darker wood chips / bark debris, RoughnessScale 1.05 |

Foliage family (parent `M_ExoTreeFoliage`):

| Instance | BaseColorTex | Tint | SwayAmp / HeightCm | FlutterAmp / Freq | OpacityMaskStrength | RoughnessScale |
|---|---|---|---|---|---|---|
| `MI_Foliage_spruce` | `T_Leaf_Spruce_D` | (0.90, 0.96, 0.94) | 46 / 2400 | 4.0 / 3.2 | 1.0 | 0.82 |
| `MI_Foliage_fir` | `T_Leaf_Fir_D` | (0.95, 1.00, 0.92) | 44 / 1700 | 4.5 / 3.4 | 1.0 | 0.82 |
| `MI_Foliage_pine` | `T_Leaf_Pine_D` | (0.95, 1.00, 0.90) | 42 / 2000 | 4.0 / 3.6 | 1.0 | 0.82 |
| `MI_Foliage_birch` | `T_Leaf_Birch_D` | (1.00, 1.02, 0.90) | 50 / 1250 | 6.5 / 4.2 | 1.0 | 0.72 (AOStrength 0.65) |
| `MI_Foliage_oak` | `T_Leaf_Oak_D` | (0.94, 0.98, 0.90) | 40 / 1550 | 5.0 / 3.3 | 1.0 | 0.68 |
| `MI_Foliage_beech` | `T_Leaf_Beech_D` | (0.96, 1.00, 0.90) | 44 / 1700 | 5.5 / 3.5 | 1.0 | 0.68 |
| `MI_Foliage_shrub_low` | PH `shrub_03` D/N/ARM | (1.00, 1.02, 0.92) | 9 / 50 | 2.2 / 4.5 | 0.0 | 0.95 |
| `MI_Foliage_shrub_low_1` | PH `fern_02` D/N/ARM | (0.96, 1.02, 0.90) | 7 / 42 | 2.6 / 4.2 | 0.0 | 0.95 |
| `MI_Foliage_shrub_thicket` | PH `shrub_02` D/N/ARM | (0.96, 1.00, 0.90) | 14 / 120 | 3.0 / 3.8 | 0.0 | 0.95 |
| `MI_Foliage_shrub_tall` | PH `shrub_02` D/N/ARM | (0.92, 0.98, 0.86) | 18 / 175 | 3.8 / 3.6 | 0.0 | 0.95 |
| `MI_Foliage_shrub_broad` | PH `shrub_01` D/N/ARM | (1.00, 1.00, 0.95) | 8 / 40 | 2.6 / 4.0 | 0.0 | 0.95 |
| `MI_Foliage_shrub_broad_1` | PH `nettle_plant` D/N/ARM | (0.92, 1.00, 0.88) | 10 / 56 | 3.0 / 4.2 | 0.0 | 0.95 |

Grass family (parent `M_ExoGrass`):

| Instance | BaseColorTex | N / ARM | Tint | BendAmp / HeightCm | FlutterAmp / Freq | RoughnessScale | Variation |
|---|---|---|---|---|---|---|---|
| `MI_Grass_grass_meadow` | `T_grass_bermuda_01_D` | `T_grass_bermuda_01_N/_ARM` | (0.96, 1.02, 0.86) | 18 / 35 | 2.2 / 6.0 | 0.90 | 0.25 |
| `MI_Grass_grass_tall` | `T_grass_medium_02_D` | `T_grass_medium_02_N/_ARM` | (0.94, 1.02, 0.84) | 30 / 50 | 3.2 / 5.2 | 0.85 | 0.20 |
| `MI_Grass_grass_dry` | `T_grass_medium_02_dry_D` | `T_grass_medium_02_N/_ARM` | (1.06, 0.96, 0.72) | 26 / 46 | 2.8 / 5.0 | 1.05 | 0.22 |

All foliage MIs use `T_VegFlatNormal` as normal and `T_VegArmDefault` as ARM; all bark MIs keep the default
`BarkTextureScale = 1.0` and `BaseColorTint`/`BarkTileUV` listed above. `MI_Foliage_<species>` (trees) is the
required per-species instance; extra `_1` variants exist only where variant 1 uses a different source scan
(`shrub_low_1` = fern, `shrub_broad_1` = nettle).

---

## 7. Render manifest — `Content/Vegetation/render_manifest.json`

Written by the importer, read by `FExoVegetationRenderLibrary` (`ExoVegetationRenderLibrary.h/.cpp`); also
overridable at runtime via the `EXO_VEG_RENDER_MANIFEST` env var. Schema v1, exactly as declared in the header:

```json
{
  "version": 1,
  "trees": {
    "spruce": {
      "detailed": [
        { "mesh": "/Game/Meshes/Vegetation/SM_Tree_spruce_0.SM_Tree_spruce_0", "ground_offset_cm": 2.91 },
        { "mesh": "/Game/Meshes/Vegetation/SM_Tree_spruce_1.SM_Tree_spruce_1", "ground_offset_cm": 1.34 }
      ],
      "low": [
        { "mesh": "/Game/Meshes/Vegetation/SM_Tree_spruce_lod.SM_Tree_spruce_lod", "ground_offset_cm": 1.94 }
      ]
    }
  },
  "shrubs": { "shrub_low": { "detailed": [ "…_0", "…_1" ], "low": [ "…_lod" ] } },
  "grass":  { "grass_meadow": { "detailed": [ "…_0", "…_1" ], "low": [ "…_lod" ] } }
}
```

* Keys: trees `spruce, fir, pine, birch, oak, beech`; shrubs `shrub_low, shrub_thicket, shrub_tall,
  shrub_broad`; grass `grass_meadow, grass_tall, grass_dry` — 13 species, each with **2 detailed entries and
  1 low entry** (26 + 13 = 39 meshes). `SM_Axe` is intentionally not in the manifest.
* `ground_offset_cm = -bounds.min.z` of the imported mesh in cm (rounded to 0.01; `0.0` when |min.z| ≤ 0.05 cm).
  The runtime adds it to the placement Z (`InstanceLocation = BaseTransform.Location + (0,0,GroundOffsetCm)`)
  so the mesh base sits on the terrain. Trees from Agent 2 dip ~2–3 cm below their origin → +1.3…+2.9 cm;
  grass sits at 0; a few decimated shrubs have ±1–2 cm corrections (table in §8).
* Only meshes that exist in `/Game/Meshes/Vegetation` and imported successfully are included.
* Runtime proof (`Saved/Logs/axe_smoke9.log`): `Vegetation render manifest loaded …: 13 species from
  manifest, 0 from fallback (26 detailed + 13 low mesh entries)` and
  `AExoVegetationWorldActor: visuals initialized … 13/13 species with a loadable detailed mesh`.

---

## 8. Mesh inventory (40 imported static meshes)

`ground_offset_cm` = manifest value; size = imported bounds X × Y × Z (cm), Z = height.

| Mesh asset | Source (Prepared/… or Generated/…) | Slots → material instances | Size X×Y×Z cm | ground_offset_cm |
|---|---|---|---|---|
| `SM_Axe` | `Generated/SM_Axe.gltf` | `Handle` → `MI_CutWood`; `AxeHead` → `/Game/Materials/MI_iron` | 5.4 × 21.5 × 77.7 | (not in manifest) |
| `SM_Tree_spruce_0` | Generated | Bark → `MI_Bark_spruce`, Foliage → `MI_Foliage_spruce` | 844.9 × 895.8 × 2538.7 | 2.91 |
| `SM_Tree_spruce_1` | Generated | same | 939.1 × 1016.4 × 2713.7 | 1.34 |
| `SM_Tree_spruce_lod` | Generated | same | 829.2 × 829.0 × 2551.9 | 1.94 |
| `SM_Tree_fir_0` / `_1` / `_lod` | Generated | Bark → `MI_Bark_fir`, Foliage → `MI_Foliage_fir` | 781×776×1777 / 905×851×1876 / 750×799×1752 | 2.31 / 2.33 / 1.84 |
| `SM_Tree_pine_0` / `_1` / `_lod` | Generated | `MI_Bark_pine` / `MI_Foliage_pine` | 1154×805×1983 / 1117×971×2216 / 1245×1114×2002 | 2.26 / 2.09 / 1.91 |
| `SM_Tree_birch_0` / `_1` / `_lod` | Generated | `MI_Bark_birch` / `MI_Foliage_birch` | 439×348×1208 / 443×516×1381 / 538×522×1221 | 2.15 / 2.22 / 0.62 |
| `SM_Tree_oak_0` / `_1` / `_lod` | Generated | `MI_Bark_oak` / `MI_Foliage_oak` | 1025×1136×1460 / 1242×1242×1607 / 1245×1270×1462 | 2.38 / 1.90 / 1.85 |
| `SM_Tree_beech_0` / `_1` / `_lod` | Generated | `MI_Bark_beech` / `MI_Foliage_beech` | 749×824×1623 / 846×831×1828 / 962×905×1642 | 2.49 / 2.22 / 1.62 |
| `SM_Shrub_shrub_low_0` | `Prepared/…glb` ← PH `shrub_03` (4 nodes, ×1.25) | Foliage → `MI_Foliage_shrub_low` | 77.3 × 59.1 × 50.3 | 0.0 |
| `SM_Shrub_shrub_low_1` | ← PH `fern_02` (3 nodes) | `MI_Foliage_shrub_low_1` | 109.4 × 110.2 × 40.6 | 0.0 |
| `SM_Shrub_shrub_low_lod` | ← PH `shrub_03` (decimated 8.3k→0.65k tris) | `MI_Foliage_shrub_low` | 76.5 × 58.2 × 48.9 | 0.0 |
| `SM_Shrub_shrub_thicket_0` | ← PH `shrub_02` node b (dec. 5.2k→2.7k) | `MI_Foliage_shrub_thicket` | 136.8 × 136.0 × 117.9 | -0.68 |
| `SM_Shrub_shrub_thicket_1` | ← PH `shrub_02` node c (9.2k→3.5k) | `MI_Foliage_shrub_thicket` | 216.4 × 146.4 × 115.3 | 0.0 |
| `SM_Shrub_shrub_thicket_lod` | ← PH `shrub_02` node b (→0.69k) | `MI_Foliage_shrub_thicket` | 130.8 × 137.0 × 116.6 | 0.0 |
| `SM_Shrub_shrub_tall_0` | ← PH `shrub_02` node a ×1.05 (7.6k→3.0k) | `MI_Foliage_shrub_tall` | 162.0 × 132.2 × 178.4 | -0.85 |
| `SM_Shrub_shrub_tall_1` | ← PH `shrub_02` node d ×1.35 (5.2k→2.6k) | `MI_Foliage_shrub_tall` | 171.6 × 132.1 × 167.3 | 0.0 |
| `SM_Shrub_shrub_tall_lod` | ← PH `shrub_02` node a (→0.69k) | `MI_Foliage_shrub_tall` | 160.1 × 123.4 × 171.3 | -1.86 |
| `SM_Shrub_shrub_broad_0` | ← PH `shrub_01` 2 crossed strips ×0.72 (312k→5.5k) | `MI_Foliage_shrub_broad` | 185.8 × 185.8 × 28.0 | 0.0 |
| `SM_Shrub_shrub_broad_1` | ← PH `nettle_plant` 6 nodes ×2.6 (31k→6.5k) | `MI_Foliage_shrub_broad_1` | 57.9 × 50.9 × 55.5 | 0.0 |
| `SM_Shrub_shrub_broad_lod` | ← PH `shrub_01` 1 strip (156k→0.80k) | `MI_Foliage_shrub_broad` | 185.2 × 14.7 × 27.1 | 0.0 |
| `SM_Grass_grass_meadow_0` | ← PH `grass_bermuda_01` 9-node clump (774 tris) | `MI_Grass_grass_meadow` | 45.1 × 36.7 × 35.0 | 0.0 |
| `SM_Grass_grass_meadow_1` | ← PH `grass_bermuda_01` 9-node clump (637 tris) | `MI_Grass_grass_meadow` | 40.5 × 35.4 × 32.0 | 0.0 |
| `SM_Grass_grass_meadow_lod` | ← dec. clump (774→256 tris) | `MI_Grass_grass_meadow` | 45.1 × 36.2 × 34.9 | 0.0 |
| `SM_Grass_grass_tall_0` | ← PH `grass_medium_02` node e ×1.25 (1664 tris) | `MI_Grass_grass_tall` | 44.4 × 54.2 × 50.4 | 0.0 |
| `SM_Grass_grass_tall_1` | ← PH `grass_medium_02` node d ×1.8 (2489 tris) | `MI_Grass_grass_tall` | 57.1 × 65.1 × 46.9 | 0.0 |
| `SM_Grass_grass_tall_lod` | ← dec. node e (1664→379 tris) | `MI_Grass_grass_tall` | 36.5 × 50.4 × 49.9 | 0.0 |
| `SM_Grass_grass_dry_0` | ← PH `grass_medium_02` node e ×1.2 + `dry_diff` | `MI_Grass_grass_dry` | 42.7 × 52.0 × 48.4 | 0.0 |
| `SM_Grass_grass_dry_1` | ← PH `grass_medium_02` node d ×1.6 + `dry_diff` | `MI_Grass_grass_dry` | 50.8 × 57.9 × 41.7 | 0.0 |
| `SM_Grass_grass_dry_lod` | ← dec. node e + `dry_diff` (379 tris) | `MI_Grass_grass_dry` | 35.1 × 48.4 × 47.9 | 0.0 |

All 40 meshes: Nanite disabled, collision stripped, vertex colours present, material slots remapped to the
MIs above (verify script fails on any placeholder material, Nanite enabled, missing slot, implausible
height/axis or mismatched ground offset).

---

## 9. Audio (SoundWaves)

`SourceArt/Vegetation/Audio/*.wav` → `/Game/Audio/Vegetation/<name>` (15 SoundWave assets). Names:
`S_Chop_Wood_1..3`, `S_Chop_Break_1..2`, `S_TreeCreak_1..2`, `S_TreeFall_1..2`, `S_TreeImpact_1..2`,
`S_LeavesRustle_1..2`, `S_ShrubBreak_1..2`. All are original procedural synthesis (numpy: filtered noise,
damped sines, envelopes) — CC0; synthesis recipes and durations are in `STAGE_2_ASSET_SOURCES.md` §6 and
`SourceArt/Vegetation/Audio/audio_manifest.json`. 44.1 kHz, 16-bit PCM, mono, 0.46–1.90 s, 1.43 MB total.
Imported durations read back from the SoundWave assets match the WAVs (e.g. `S_Chop_Wood_1` 0.663 s,
`S_TreeFall_1` 1.829 s). They are intended as plausible gameplay placeholders.

---

## 10. Verification results

**Importer** — `Saved/Logs/ExoWorld_import_veg.log` (run with `-AllowCommandletRendering`):

```text
Imported 49 vegetation textures
[compile] /Game/Materials/Vegetation/M_ExoTreeBark: OK stats={'vertex_instructions': 188, 'pixel_instructions': 223, 'samplers': 4, ...}
[compile] /Game/Materials/Vegetation/M_ExoTreeFoliage: OK stats={'vertex_instructions': 202, 'pixel_instructions': 226, 'samplers': 4, ...}
[compile] /Game/Materials/Vegetation/M_ExoGrass: OK stats={'vertex_instructions': 229, 'pixel_instructions': 230, 'samplers': 4, ...}
Built 24 material instances
Imported/finalized 40/40 meshes (reused imports: 40) in 2.1s
manifest trees.spruce: detailed=2 low=1   ... (13 species)
Imported 15 SoundWave assets
=== ExoWorld Stage 2 vegetation asset pipeline: DONE in 16.5s (errors=0) ===
```

* First full run (fresh import of all 40 meshes + textures + masters): `DONE in 558.2s (errors=9)` — the 9
  errors were the bark MIs failing on a 2-component `BarkTileUV` tuple (fixed); the 40 mesh imports and
  masters were fine. After the fix: **0 errors, 0 warnings**, commandlet exit code 0.
* Re-runs (textures re-imported, 3 masters recompiled, 24 MIs rebuilt, 40 meshes reused & re-finalized, 15
  sounds re-imported): `DONE in 28.7s (errors=0)` and, after the incremental SHA-1 reuse was in place and
  nothing but audio changed, `DONE in 16.5s (errors=0)` — both **EXIT=0**.
* The final recorded importer run (`Saved/Logs/ExoWorld_import_veg.log`) and verifier run
  (`Saved/Logs/ExoWorld_verify_veg.log`) both exited with code 0; `SourceArt/Vegetation/import_report.json`
  lists `errors: []`, `warnings: []`; `SourceArt/Vegetation/verify_report.json` has `"pass": true`.

**Verifier** — `Saved/Logs/ExoWorld_verify_veg.log` (run with `-AllowCommandletRendering`):

```text
MPC OK: scalars={'WindStrength': 0.35, 'Gust': 0.2, 'WindTime': 0.0, 'PlayerPushRadius': 190.0, 'PlayerPushStrength': 0.85}
        vectors={'WindDir': (1.0, 0.0, 0.0), 'PlayerPos': (0.0, 0.0, 0.0)}
master M_ExoTreeBark: OK compile, stats={'vertex': 188, 'pixel': 223, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
master M_ExoTreeFoliage: OK compile, stats={'vertex': 202, 'pixel': 226, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
master M_ExoGrass: OK compile, stats={'vertex': 229, 'pixel': 230, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
material instances verified: 24/24
textures verified: 49 assets under /Game/Textures/Vegetation
manifest + meshes verified: 39 manifest meshes present, offsets consistent
SM_Axe OK: slots=[{'slot': 'Handle', 'mi': '.../MI_CutWood'}, {'slot': 'AxeHead', 'mi': '/Game/Materials/MI_iron'}]
SoundWaves verified: 15/15
RESULT: PASS - all vegetation assets verified (0 warnings)
=== ExoWorld vegetation asset verification: DONE ===      (EXIT=0)
```

What the verifier checks: MPC parameter names/types/defaults; each master's blend mode, two-sided flag,
required scalar/vector/texture parameters, `CollectionParameter` nodes all bound to `MPC_ExoWind` with the
required parameter names, WPO connected, clean compile + stats; every MI's parent, valid non-null texture
parameters and key scalar overrides (CutWood/Debris sway = 0, tree foliage mask = 1, bark sway > 0, grass bend
> 0); leaf tiles keep alpha, normal maps are linear with the right green-channel convention (Poly Haven
`nor_gl` flipped, `nor_dx` not); manifest schema/counts, every manifest mesh exists and `ground_offset_cm`
equals `-bounds.min.z`, trees have two slots `Bark → MI_Bark_*` and `Foliage → MI_Foliage_*`, no Nanite, no
placeholder materials, plausible sizes/axes, all 40 meshes present, `SM_Axe` present with `MI_CutWood`;
15 SoundWaves with valid durations. It writes `SourceArt/Vegetation/verify_report.json`.

**Runtime consumption** (from an integrator smoke run, `Saved/Logs/axe_smoke9.log`; not produced by this
agent's scripts): `ExoWind: material parameter collection loaded`, `Vegetation render manifest loaded … 13
species from manifest, 0 from fallback (26 detailed + 13 low mesh entries)`, `AExoVegetationWorldActor:
visuals initialized … 13/13 species with a loadable detailed mesh`, `SM_Axe` waiting/ready. No
missing-asset or MPC-mismatch warnings.

**Known log noise (not caused by this pipeline):** the two pre-existing `LoadConfig … PhysicsSettings`
config errors documented in `Docs/GRAPHICS.md` §9.2 still appear on some commandlet runs; the vegetation
importer/verifier commandlets themselves exited with code 0 in the recorded runs. During development one
import attempt failed with `Error moving file 'Content/Vegetation/MPC_ExoWind.uasset' to 'Saved/…tmp'`
because another agent's `UnrealEditor.exe -game` process had the project open and memory-mapped the asset
(see §2 notes: close running game/editor processes before re-importing; the final recorded runs were clean).

---

## 11. Known limitations & integrator notes

1. **Tree geometry is procedural, not Poly Haven scans** (their real tree packages are 46–960 MB / 1–17 M
   triangles). Trees use Poly Haven leaf/twig/bark **textures** (composed leaf-card tiles + bark sets) on
   Agent 2's glTFs. Shrubs and grass are real Poly Haven scanned meshes with original textures.
2. **Leaf-card fidelity**: `T_Leaf_*_D.png` are 1024² full-tile RGBA tiles of real Poly Haven leaf/twig
   sprites on transparent backgrounds. Birch/Needle tiles show some stretched/overlapping sprites at close
   range; they read well at gameplay distances and rely on alpha clipping (0.333). Foliage cards use a flat
   normal and a constant roughness, not per-species normal/roughness maps.
3. **No Subsurface / Two-Sided Foliage shading**; all materials Default Lit. Two-sided masking is enabled
   on foliage and grass; bark/cut wood/debris are opaque single-sided.
4. **`MI_Foliage_<species>` and `MI_Bark_<species>` are per-species, shared by both tree variants**; variant
   variety comes from geometry (cards/trunk layout), not tint. Shrub variants that use different source
   scans have extra `_1` instances (`MI_Foliage_shrub_low_1`, `MI_Foliage_shrub_broad_1`); `shrub_thicket`
   and `shrub_tall` share `shrub_02` textures and their MIs are named by species.
5. **`ground_offset_cm`** is measured from UE bounds at import (scale 1.0); if the runtime scales instances
   non-uniformly or tilts them to the surface normal (the HISM spawn code does), the offset is applied along
   world Z as implemented in `ExoVegetationWorldActor` — no drift for small offsets.
6. **`SM_Axe`** is vertical with its grip near the origin; its bounds min.z is not a ground offset and it is
   not listed in the manifest. Handle = `MI_CutWood`, head = Stage 1 `/Game/Materials/MI_iron`.
7. **Wind tuning** is entirely in `MPC_ExoWind` (runtime `UExoWindSubsystem`) plus the per-MI amplitudes
   (`SwayAmplitudeCm`, `BendAmplitudeCm`, `FlutterAmplitudeCm`, `FlutterFrequency`, `HeightCm`) and
   `HeightCm` fallback. At default MPC values (strength 0.35, gust 0.2): a 24 m spruce tip sways
   ≈ 46 cm·0.35 ≈ 16 cm; tall grass tips bend ≈ 30 cm·0.35·(0.62+0.38·wave)·0.64 ≈ 4–7 cm; flutter is
   ≈ 4–6.5 cm·0.35·(0.35+0.65·0.2) ≈ 0.6–1.1 cm; player push reaches 28·0.85 ≈ 24 cm at the blade tip
   right at the player, fading to 0 at 190 cm. Raising Gust/Strength scales all of it linearly.
8. **Import time**: Interchange GLB/glTF import with `-AllowCommandletRendering` takes ~12 s per mesh on
   first import (40 meshes ≈ 8.3 min); re-runs reuse unchanged imports by SHA-1 and finish in ~30 s.
   Texture import ~30 s cold / ~2 s warm; master compile ~10 s warm.
9. **No in-engine beauty screenshot was captured by this agent** (headless commandlet only): materials are
   verified by compile (no error expressions, stats), asset/parameter checks and the integrator's runtime
   load logs. Visual look-dev (tints/amplitudes) is exposed on the MIs for quick tuning in the editor.
10. **Running game/editor during re-import**: close `UnrealEditor.exe -game` processes first — they lock
    `.uasset` files against re-save (`Error moving file …tmp`). Importing while a game runs can leave a
    partially updated set; wait for the game to exit and re-run the importer (idempotent).
11. **Cross-agent files not modified**: nothing under `Source/`, `Config/` or Stage 1 assets was edited.
    This pipeline only adds `Content/Meshes/Vegetation`, `Content/Materials/Vegetation`,
    `Content/Textures/Vegetation`, `Content/Audio/Vegetation`, `Content/Vegetation/{MPC_ExoWind.uasset,
    render_manifest.json}`, `SourceArt/Vegetation/**`, `Scripts/vegetation/**` (my scripts), and the two
    docs (`STAGE_2_ASSET_SOURCES.md`, `Docs/STAGE2_GRAPHICS.md`). `SourceArt/Vegetation/Generated/**` and
    `Scripts/vegetation/gen_vegetation_meshes.py` belong to Agent I (Agent 2) and are only read here.

---

## 12. Stage 2.5 — volumetric materials, regenerated Agent I meshes, Frostscape-native hybrid manifest

Stage 2.5 (`STAGE_2_5_PLAN.md`) keeps the Stage 2 asset names and contracts for **our** assets (40 meshes at
`/Game/Meshes/Vegetation/SM_*`, 24 MIs, 3 masters, `MPC_ExoWind`, schema-v1 `render_manifest.json`,
15 SoundWaves). The user-owned **Frostscape** pack (`Content/Frostscape/`, read-only, never modified or
copied) is now the primary source for conifers, shrubs and grass in the manifest.

### 12.1 Hybrid render manifest (`Content/Vegetation/render_manifest.json`)

Written by `import_vegetation_assets.py` (`build_manifest`). Entries follow the schema-v1
`{"mesh": "/Game/…/SM_X.SM_X", "ground_offset_cm": …, "scale": …}` form; `"scale"` is optional and is
multiplied on top of the spawn scale by the runtime (`FExoVegetationRenderLibrary::GetMeshEntry` →
`FMeshEntry::Scale`, HISM world actor, `AExoTreeActor`). For Frostscape entries `scale = species nominal
height / measured mesh height` (nominal heights from `Generated/manifest_generated.json → species[*].
nominal_height_cm_ue`, so the existing species spawn-scale ranges keep working), measured live from the
read-only Frostscape assets at import time:

| Species | Detailed entries (source × scale) | Low entry | Nominal cm |
|---|---|---|---|
| `spruce` | `SM_Hemlock_E` ×1.081, `SM_Hemlock_B` ×1.191 (Frostscape) | `SM_Hemlock_E` ×1.081 | 2535.8 |
| `fir` | `SM_Hemlock_A` ×0.921, `SM_Hemlock_C` ×1.187 (Frostscape) | `SM_Hemlock_A` ×0.921 | 1774.6 |
| `pine` | `SM_Hemlock_F` ×1.029, `SM_Hemlock_D` ×2.239 (Frostscape) | `SM_Hemlock_F` ×1.029 | 1980.4 |
| `birch` | `SM_Tree_birch_0`, `SM_Tree_birch_1` (imported, our materials, no scale) | `SM_Tree_birch_lod` | 1205.6 |
| `oak` | `SM_Tree_oak_0`, `SM_Tree_oak_1` (imported) | `SM_Tree_oak_lod` | 1458.0 |
| `beech` | `SM_Tree_beech_0`, `SM_Tree_beech_1` (imported) | `SM_Tree_beech_lod` | 1621.0 |
| `shrub_low` | `SM_Fern_A` ×1.130, `SM_Fern_B` ×1.061 | `SM_Fern_C` ×1.233 | 62.0 |
| `shrub_thicket` | `SM_Bush_A` ×0.618, `SM_Bush_C` ×0.637 | `SM_Bush_A` ×0.618 | 110.0 |
| `shrub_tall` | `SM_Bush_B` ×1.078, `SM_Bush_D` ×0.940 | `SM_Bush_B` ×1.078 | 180.0 |
| `shrub_broad` | `SM_Bush_D` ×0.637, `SM_Bush_C` ×0.706 | `SM_Bush_D` ×0.637 | 122.0 |
| `grass_meadow` | `SM_Grass_grass_meadow_0`, `SM_Grass_grass_meadow_1` (imported, our `M_ExoGrass`, `scale` 1.143 / 1.0) | `SM_Grass_grass_meadow_lod` ×1.143 | 48.0 |
| `grass_tall` | `SM_Grass_grass_tall_0`, `SM_Grass_grass_tall_1` (imported, `M_ExoGrass`, ×1.096 / 1.0) | `SM_Grass_grass_tall_lod` ×1.089 | 103.7 |
| `grass_dry` | `SM_Grass_grass_dry_0`, `SM_Grass_grass_dry_1` (imported, `M_ExoGrass`, ×1.334 / 1.0) | `SM_Grass_grass_dry_lod` ×1.331 | 68.7 |

* Round 4 (wind fix): **grass is our imported procedural clumps** (86–173 tris detailed / 30–39 lod, heights
  42–103.7 cm, `M_ExoGrass`: slow rolling wave 0.127 Hz + soft flutter ≤ 0.57 Hz + player push, near-only WPO fade
  11→34 m); the Frostscape `SM_Grass_A/B` native Pivot Painter grass twitched too fast and is no longer referenced
  (kept imported as fallback). **Frostscape-native conifers/ferns/bushes stay in the manifest** (hemlocks,
  `SM_Fern_*`, `SM_Bush_*`) with their native materials, but their HISM components get
  `SetEvaluateWorldPositionOffset(false)` in `AExoVegetationWorldActor` (static conifers/shrubs — the pack's PP2
  hierarchy wind could not be tamed; see §12.9). `scale = nominal_cm / measured height` for both Frostscape and
  procedural grass entries.
* **Round 5 (wind fix for the Frostscape-native plants):** the 21 Frostscape-native manifest entries (hemlocks,
  `SM_Fern_*`, `SM_Bush_*`) keep their manifest mesh paths, scale, offsets and slot layout, but the runtime
  re-skins their material slots with **our calm-wind material instances** (`MI_Foliage_hemlock` / `MI_Bark_hemlock`,
  `MI_Foliage_fern`, `MI_Foliage_bush` / `MI_Bark_bush`, parents `M_ExoTreeFoliage` / `M_ExoTreeBark` + `MPC_ExoWind`;
  the `Snow` slot stays native and invisible at `WinterAmount = 0`; `MPC_GlobalWind` stays frozen at 0.0). WPO is
  on again for these components. The manifest itself did not change for this (39 entries / 31 unique meshes;
  grass already uses our procedural clumps since round 4). See §12.10. The low-LOD grass components are assigned
  the cheap static `MI_Grass_<meadow|tall|dry>_far` MIs by `AExoVegetationWorldActor` (Stage 3.1 performance pass,
  see §12.11).
* Entries: trees 12 detailed + 6 low, shrubs 8 + 4, grass 6 + 3 = 26 detailed + 13 low = 39 entries / 31 unique
  meshes (21 Frostscape native entries, all 21 Nanite: 6 hemlocks × (2+1) + 4 ferns/bushes × (2+1); 18 imported
  entries: 9 broadleaf trees + 9 procedural grass).
* Frostscape entries use their **native materials** and slot layout (`Leafs`/`Bark`/`Snow` for hemlocks and
  bushes, `Leafs` + `Snow` for ferns, `Leafs` = `MI_Grass_A/B` for grass); the `Snow` slot is kept
  (`MPC_Season.WinterAmount = 0` by default). `ground_offset_cm = 0.0` for all Frostscape entries (pack
  contract: pivot at the base); measured raw bounds are recorded in `import_report.json →
  manifest_mapping`.
* Measured Frostscape bounds (cm): hemlock heights A 1926.3, B 2129.3, C 1494.6, D 884.4, E 2345.0, F 1924.8;
  ferns A 54.9, B 58.4, C 50.3; bushes A 178.1, B 167.0, C 172.7, D 191.5; grass A 28.6, B 22.2.
  `min.z` outliers: `SM_Hemlock_B` = −237.97 cm and `SM_Bush_D` = −16.99 cm below the pivot (all others
  within −0.1…−3.4 cm); the manifest keeps `ground_offset_cm = 0.0` per the pack contract and flags them in
  `verify_report.json → stats.frostscape_bounds_notes`.
* Fallback: if a Frostscape mesh is missing at import time, that species' Frostscape mapping is replaced by
  the imported procedural entries (`SM_Tree_*`, `SM_Shrub_*`, `SM_Grass_*`) and a warning is recorded.

### 12.2 Imported meshes (`/Game/Meshes/Vegetation`, 40 assets, still all imported)

* The importer output is **0 errors / 0 warnings**. Current mesh source: Agent I's `.gen_v3_ready` revision 3
  (`revision: 3`, 46 files, 450 320 tris total; the 18 `SM_Tree_*` glTFs changed and were re-imported in
  263.4 s; grass/shrub/axe sources unchanged, reused by SHA-1). See §12.7 for the rev 3 changes and Nanite:
  * trees `Generated/SM_Tree_<key>_{0,1,lod}.gltf` — 18 meshes (variants 0/1 + lod; Agent I also writes an
    extra variant 2 that the manifest/import contract does not use), detailed 16 458–25 930 tris (3D rosette
    leaf clusters + outward-blended normals), lod 2 442–2 762 tris (3D volumetric card-star puffs);
    measured heights 1 205.8–2 712.7 cm match `manifest_generated.json` within 6 %.
    **Nanite is enabled on the 9 imported broadleaf trees** (`SM_Tree_{birch,oak,beech}_{0,1,lod}`) and
    disabled on the 9 conifer trees.
  * grass `Generated/SM_Grass_grass_{meadow,tall,dry}_{0,1,lod}.gltf` — 9 meshes, 86–173 tris detailed,
    30–39 tris lod, heights 42.0–103.7 cm, `ground_offset_cm = 0.0`, Nanite off.
  * shrubs `Prepared/SM_Shrub_*.glb` — 12 meshes (Poly Haven prepared scans, unchanged sources, reused from
    the previous import hash: 2 593–8 287 tris detailed, 649–798 lod), Nanite off.
  * `SM_Axe.gltf` — 1 mesh (408 tris, reused), Handle → `MI_CutWood`, AxeHead → `/Game/Materials/MI_iron`, Nanite off.
* `import_all_meshes` cross-checks every `Generated/` mesh height against `manifest_generated.json →
  assets[*].height_cm_ue` (warning if |Δ| > max(5 cm, 6 %)) and stores the manifest tri counts in
  `import_report.json → meshes[*].generated_manifest`.

### 12.3 Vertex colour contract (Stage 2.5)

| Mesh | R | G | B | A |
|---|---|---|---|---|
| Generated trees (bark) | sway weight 0 root → 1 tips | flutter weight 0 trunk → ~0.46 twigs | AO 0.55–1.0 | 1 |
| Generated trees (foliage) | supporting-twig sway weight ≥0.53 → 1 | flutter weight 0.8–1.0 | AO 0.6–1.0 | 1 |
| Prepared shrubs | sway weight = height fraction | smooth flutter weight | AO 0.5–1.0 | 1 |
| **Generated grass** | **height / bend weight** 0 root → 1 tip | **per-blade variation / flutter phase** 0.06–0.94 (stratified) | **blade shade/AO + colour variation** 0.64 root → 1.0 tip | 1 |

`M_ExoGrass` follows the Agent I manifest note: `VC.g` = per-blade hue/value variation, `VC.b` = blade
shade/AO (albedo + AO), `VC.r` = root→tip height gradient + WPO bend weight (WPO still uses
`saturate(max(R, LocalZ / HeightCm))`, so legacy Poly Haven grass GLBs with B = AO 0.5–1 stay compatible).

### 12.4 Master materials — what gives the volume

Same graph style as Stage 2 (MaterialEditingLibrary, `Custom` HLSL nodes, `MPC_ExoWind`
`CollectionParameter` nodes, SM6/DX12). WPO: §5.4 is the original Stage 2 contract; the current Stage 2.5
round-3 formulas (slow natural sway/flutter, near-only camera fade, `WindFadeStartCm`/`WindFadeEndCm`/
`SwayFrequencyScale`, `used_with_nanite`) are in **§12.8** and `WIND_ANIMATION.md` §9. Shading/colour parts
below are unchanged since round 2.

**`M_ExoTreeBark`** — Opaque, Default Lit, 1-sided. New parameters:

| Parameter | Default | Effect |
|---|---|---|
| `HeightTex` | `T_Bark012_H` | linear displacement/height map sampled at the tiled bark UV; 6 new `T_*_H` textures (one per bark/wood set) |
| `BarkNormalStrength` | 1.15 | slope strength of the base normal |
| `BarkDetailStrength` | 0.85 | strength of a second, high-frequency sample of `NormalTex` |
| `BarkDetailScale` | 3.5 | UV multiplier (+0.37, 0.61 offset) of the detail-normal sample |
| `BarkRelief` | 0.55 | height cavity strength: albedo × `lerp(1, smoothstep(0.12,0.88,H), Relief)`, AO × `lerp(1, cav, 0.85·Relief)`, roughness `+ (0.5−H)·0.45·Relief` (crevices darker/AO'd/rougher) |
| `BarkInstanceVariation` | 0.16 | `v = 0.6·PerInstanceRandom + 0.4·valueNoise(WorldPos.xy·0.0045 + z·0.0031)`; colour × `(1+k·V, 1+0.55k·V, 1−0.35k·V)`, `k=2v−1` (HISM instances use `PerInstanceRandom`, static actors like felled trees / axe handle / debris get world-noise patches) |

Normal = `normalize(float3(a.xy·NStr + b.xy·DStr, max(a.z·b.z, 0.05)))` from base (`a`) and detail (`b`)
normal samples. `MI_CutWood` / `MI_VegetationDebris` keep `SwayAmplitudeCm = 0` and use weak variation
(0.05 / 0.10). Per-species detail/relief: oak 1.30/1.00/3.0/0.72, spruce & pine 1.20–1.25/0.90–0.95/3.5/0.60–0.65,
fir 1.20/0.85/3.5/0.55, beech 1.10/0.65/3.5/0.42, birch 1.05/0.60/4.0/0.35.

**`M_ExoTreeFoliage`** — Masked (clip 0.333), Two Sided, shading model **`MSM_TWO_SIDED_FOLIAGE`**. New
parameters (applies to tree leaf-card MIs and the 6 Poly Haven shrub MIs):

| Parameter | Default | Effect |
|---|---|---|
| `SubsurfaceTint` | (1.00, 1.10, 0.45) | warm transmitted-light tint |
| `SubsurfaceStrength` | 0.85 | `Subsurface Color = BaseColor · SubsurfaceTint · SubsurfaceStrength · lerp(1 − SubsurfaceAOStrength, 1, VC.B)` (backlit leaf/shrub translucency, attenuated on inner/lower crown leaves; tree MIs conifers 0.55–0.60, broadleaf 0.80–0.85, shrubs 0.65) |
| `SubsurfaceAOStrength` | 0.60 | how strongly vertex AO (VC.B) suppresses transmission; keeps dense card/rosette crowns from glowing uniformly bright at distance |
| `InstanceVariation` | 0.18 | per-instance/world hue-value variation (same 0.6/0.4 formula; tree MIs 0.20–0.22, shrubs 0.20) |
| `TopLightBoost` | 0.14 | base colour × `(1 + TopLightBoost·(saturate(WN.z) − 0.45·saturate(−WN.z)))` — top-facing leaves/rosettes brighter, downward-facing darker (tree MIs 0.12–0.18, shrubs 0.10) |
| `NormalStrength` | 1.10 | tangent-normal slope strength (identity on `T_VegFlatNormal` leaf cards — those rely on Agent I's outward-blended vertex normals; 1.15 on shrub MIs, which have real normal maps) |

Base colour = texture → desat/tint → instance/world hue-value → top/down-facing lift → `lerp(1, VC.B, AOAlbedoStrength)`
(crown/inner AO from vertex colour B; tree MIs use 0.42, shrubs 0.35). Masked opacity, roughness, AO and
sway+flutter WPO unchanged.

**`M_ExoGrass`** — Masked, Two Sided, shading model **`MSM_TWO_SIDED_FOLIAGE`** (imported procedural grass
fallback MIs). New/changed parameters:

| Parameter | Default | Effect |
|---|---|---|
| `SubsurfaceTint` | (1.00, 1.06, 0.42) | transmitted-light tint |
| `SubsurfaceStrength` | 0.90 | `Subsurface Color = BaseColor · SubsurfaceTint · SubsurfaceStrength · lerp(0.55, 1.15, VC.r)` |
| `InstanceVariation` | 0.20 | per-instance + world-noise hue/value variation (tufts differ even though H varies VC.b) |
| `RootDarkening` | 0.42 | root→`0.8` smoothstep multiplier `lerp(1−RootDark, 1, …)` on VC.r |
| `TipWarmth` | 0.35 | tips (`VC.r²`) × `(1+T, 1+0.5T, 1−0.7T)` (lighter/yellower tips) |
| `TopLightBoost` | 0.10 | top-facing lift |
| `NormalStrength` | 1.0 | tangent-normal slope strength |
| `GrassUVTiling` / `GrassUVOffset` | (1, 1) / (0, 0) | base-colour UV remap `UV·Tiling + Offset` (identity on all 3 MIs: the mesh UVs already sit inside the verified opaque patches) |

Base colour = texture → desat/tint → per-blade hue/value from VC.g (`(1+0.90k·Var, 1+0.50k·Var, 1−0.40k·Var)`)
→ instance/world variation → top lift → root darkening + tip warmth (VC.r) → `lerp(1, VC.b, AOAlbedoStrength)`
(blade shade). AO = `ARM.r · lerp(1, VC.b, AOStrength) · lerp(1−0.35·AOStrength, 1, smoothstep(0, 0.75, VC.r))`.
WPO bend + flutter + player push is bit-identical to §5.4. MI `HeightCm` = 48 / 105 / 64 cm (matches the
taller clumps: measured 42–48 / 94.6–103.7 / 51.5–68.7 cm), `BendAmplitudeCm` = 20 / 42 / 26 cm,
`FlutterAmplitudeCm` = 2.2 / 4.0 / 2.8, `FlutterFrequency` = 6.0 / 5.0 / 5.4, `VariationStrength` =
0.25 / 0.20 / 0.22.

**Grass texture / UV mapping with Agent I's meshes.** The Poly Haven grass diffuse atlases are mostly black
around the blades. Agent I's procedural clumps therefore map UV0 (u across the blade, v = 0 root → 1 tip)
into a small analytically verified opaque patch of each species diffuse texture (`GRASS_UV_REGIONS` in
`gen_vegetation_meshes.py` = `manifest_generated.json → grass_uv_regions`; re-verified with PIL):

| Species MI | Base texture | Patch UV0 (u0..u1, v0..v1) | Patch px | Mean patch sRGB → linear | MI `BaseColorTint` | Mean final linear albedo (approx.) |
|---|---|---|---|---|---|---|
| `MI_Grass_grass_meadow` | `T_grass_bermuda_01_D` | 0.1055–0.1211, 0.5225–0.5381 | 16×16 | (0.486, 0.509, 0.293) → (0.20, 0.22, 0.07) | (0.68, 1.15, 0.78) | (0.12, 0.20, 0.04) lush fresh green |
| `MI_Grass_grass_tall` | `T_grass_medium_02_D` | 0.9131–0.9443, 0.5547–0.5859 | 32×32 | (0.556, 0.610, 0.387) → (0.27, 0.33, 0.12) | (0.52, 0.82, 0.46) | (0.12, 0.22, 0.04) deep lush green |
| `MI_Grass_grass_dry` | `T_grass_medium_02_dry_D` | 0.9131–0.9443, 0.5527–0.5840 | 32×32 | (0.707, 0.593, 0.474) → (0.46, 0.31, 0.19) | (0.95, 1.05, 0.68) | (0.38, 0.27, 0.09) golden straw |

The MIs keep their Stage 2 base textures; `BaseColorTint` was re-calibrated so the sampled patches grade to
lush green / straw once the material's variation, root-to-tip gradient and blade shade are applied. The
imported glTF UV ranges match these patches exactly (meadow u 0.105–0.121 / v 0.522–0.538; tall u 0.913–0.944 /
v 0.555–0.586; dry u 0.913–0.944 / v 0.553–0.584). N/ARM are sampled at UV0 against their own textures
(cheap micro-variation / roughness 0.37–0.59 → `RoughnessScale` 0.9 / 0.85 / 1.05).

### 12.5 Textures and verified results

* `/Game/Textures/Vegetation`: **55** textures = Stage 2's 49 + 6 linear height maps (`T_pine_bark_H`,
  `T_bark_willow_02_H`, `T_bark_brown_02_H`, `T_Bark012_H`, `T_Bark014_H`, `T_Wood095_H`, imported from the
  displacement JPGs already present in `SourceArt/Vegetation/Raw/Textures/`; CC0, no new downloads).
  Frostscape's textures (75 files, 4K) are read-only pack assets and are **not** copied or imported here.
* Importer runs (Stage 2.5, recorded logs):
  * Round 2 / rev 3 full pass — `Saved/Logs/ExoWorld_import_veg_v3.log` (copy:
    `Saved/Logs/stage25_v3_import_full.log`): 18 changed tree glTFs re-imported + 22 reused by SHA-1,
    `DONE in 263.4s (errors=0)`, `import_report.json` `errors: []`, `warnings: []`;
  * idempotent re-run (all 40 reused, Nanite states re-asserted) — `Saved/Logs/stage25_v3_import_final.log`:
    `DONE in 14.8s (errors=0)`, 0 warnings;
  * earlier rev 2 runs: first `DONE in 530.3s (errors=0)` (27 changed glTFs), incremental `22.3s (errors=0)`.

```text
Imported 55 vegetation textures
[compile] M_ExoTreeBark:    OK stats={'vertex_instructions': 188, 'pixel_instructions': 284, 'samplers': 5, 'pixel_samples': 5, 'vertex_samples': 3}
[compile] M_ExoTreeFoliage: OK stats={'vertex_instructions': 202, 'pixel_instructions': 284, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
[compile] M_ExoGrass:       OK stats={'vertex_instructions': 229, 'pixel_instructions': 306, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
Built 24 material instances
Imported/finalized 40/40 meshes (reused imports: 22) in 255.7s      # rev 3 pass: 18 tree glTFs re-imported
mesh SM_Tree_birch_0              ... nanite True  slots [('Bark', 'MI_Bark_birch'), ('Foliage', 'MI_Foliage_birch')]
mesh SM_Tree_oak_lod              ... nanite True  slots [('Bark', 'MI_Bark_oak'), ('Foliage', 'MI_Foliage_oak')]
mesh SM_Tree_spruce_0             ... nanite False slots [('Bark', 'MI_Bark_spruce'), ('Foliage', 'MI_Foliage_spruce')]
manifest trees.spruce: detailed=2 low=1 -> ['frost:SM_Hemlock_E x1.081', 'frost:SM_Hemlock_B x1.191']
... (13 species; 19 Frostscape entries + 9 imported procedural tree entries)
Imported 15 SoundWave assets
=== ExoWorld Stage 2 vegetation asset pipeline: DONE in 263.4s (errors=0) ===
```

* Final verifier run (`Saved/Logs/ExoWorld_verify_veg_v3.log`, copy: `Saved/Logs/stage25_v3_verify.log`):
  `RESULT: PASS - all vegetation assets verified (0 warnings)`, `verify_report.json` `"pass": true`, 0 fails,
  0 warns:

```text
MPC OK: 5 scalars + 2 vectors (unchanged defaults)
master M_ExoTreeBark:    OK compile, stats={'vertex': 188, 'pixel': 284, 'samplers': 5, 'pixel_samples': 5, 'vertex_samples': 3}
master M_ExoTreeFoliage: OK compile, stats={'vertex': 202, 'pixel': 284, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
master M_ExoGrass:       OK compile, stats={'vertex': 229, 'pixel': 306, 'samplers': 4, 'pixel_samples': 3, 'vertex_samples': 3}
material instances verified: 24/24
textures verified: 55 assets under /Game/Textures/Vegetation
imported vegetation meshes verified: 39/39 procedural/Prepared (18 tree + 12 shrub + 9 grass) + SM_Axe, 40 assets under /Game/Meshes/Vegetation
manifest verified: 28 entries / 24 unique meshes (trees {'detailed': 12, 'low': 6}, shrubs {'detailed': 8, 'low': 4}, grass {'detailed': 3, 'low': 3}); 19 entries use Frostscape native meshes (15 Nanite), 9 use imported procedural meshes; offsets/scales consistent
Frostscape MPC present: /Game/Frostscape/WorldSettings/MPC_GlobalWind, /Game/Frostscape/WorldSettings/MPC_Season
SM_Axe OK: slots=[{'slot': 'Handle', 'mi': '.../MI_CutWood'}, {'slot': 'AxeHead', 'mi': '/Game/Materials/MI_iron'}]
SoundWaves verified: 15/15
RESULT: PASS - all vegetation assets verified (0 warnings)
```

* Verifier checks added in Stage 2.5: shading model + connected Subsurface Color pin for foliage/grass
  masters, new master parameters, `HeightTex` on all bark-family MIs, exactly 40 imported meshes with the
  expected names, triangle budgets (trees 8 000–26 500 / lod 1 800–3 400 (rev 3 puffs); grass 60–190 / lod
  15–55; axe 200–600; imported Prepared shrubs 1 500–12 000 / lod 300–2 000), **Nanite expectations**
  (enabled + `has_valid_nanite_data()` on `SM_Tree_{birch,oak,beech}_{0,1,lod}`, disabled on the other 31
  imported meshes), hybrid manifest entries (Frostscape native MIs under `/Game/Frostscape/`,
  `ground_offset_cm = 0.0` for Frostscape / `-bounds.min.z` for imported meshes, optional `scale` 0.2–6.0),
  6 linear bark height textures, presence of the Frostscape MPCs (warn only).
* Frostscape MPC contents probed read-only: `MPC_GlobalWind` scalars `Wind Direction` 0.0, `Wind Noise` 5.0,
  `Wind Strength` 5.0, `Wind Speed` 0.3, `Wind Tiling` 0.5 (no vectors); `MPC_Season` scalar `WinterAmount`
  0.0. Native Frostscape MIs parent to `MI_Hemlock_Leaves_Master` / `MI_Hemlock_Bark_Master` /
  `MI_Snow_Master` / `MI_Fern_Master` / `MI_Bushes_Leaves_Master` / `MI_Grass_Master`.

### 12.6 Stage 2.5 integrator notes / visual risks to check in screenshots

1. **Frostscape `SM_Hemlock_B` pivot**: measured bounds `min.z = −237.97 cm` (`max.z = 1891.3`), so with
   `ground_offset_cm = 0` (pack contract) its lower 2.8 m (×1.191) sits below the terrain point at spawn
   scale 1.0 and the visible height is ≈ 2 253 cm instead of the 2 536 cm nominal. `SM_Bush_D` has
   `min.z = −16.99 cm` (≈ −11 cm visible sink at ×0.637). If this looks wrong in screenshots, either swap
   `SM_Hemlock_B` for another hemlock or add a per-entry `ground_offset_cm` (note: the C++ adds the offset
   unscaled, so lifting Hemlock_B will make it float at low spawn scales).
2. **Nanite inside HISM**: 15 of 19 Frostscape manifest entries are Nanite meshes (hemlocks, ferns, bushes).
   UE 5.9 supports Nanite in ISM/HISM, but this needs a runtime check (culling, LOD fallback, WPO wind from
   `MPC_GlobalWind`, shadows/VSM). Grass A/B are ordinary non-Nanite meshes.
3. **Two wind systems**: conifers/shrubs/grass use Frostscape's native materials reading `MPC_GlobalWind` /
   `MPC_Season`; broadleaf trees (birch/oak/beech) use our `M_ExoTreeBark` / `M_ExoTreeFoliage` reading
   `MPC_ExoWind`. Both must be driven by `UExoWindSubsystem` for a coherent look; the `Snow` slots stay
   active until `MPC_Season.WinterAmount` is 0 (default).
4. **Grass scale**: Frostscape `SM_Grass_A` is 28.6 cm tall × ~95 cm wide, `SM_Grass_B` 22.2 cm × ~93 cm.
   With `scale` 1.677 (meadow), 2.4 (tall), 3.092 (dry) the clumps become ~1.6–2.9 m wide and the blades
   1.7–3.1× thicker; check close-ups for oversized blades and tune the manifest scales if needed
   (`grass_dry` 3.092 is the most aggressive). Per-instance variety comes only from the runtime's
   random yaw/scale for the two grass species with a single detailed entry.
5. **Fallback procedural grass / materials**: the 9 imported `SM_Grass_*` meshes are not referenced by the
   manifest; if `grass_tall` is switched to Agent I's procedural tall clump, `MI_Grass_grass_tall` is ready
   (UVs already land in the opaque patch). The 32×32-px patch is 1/32 of the atlas width, so at very long
   distances mip levels > 5 average it with the black atlas background (anisotropic filtering hides this
   until the blades are sub-pixel); dedicated opaque blade tiles could be authored later if distant
   procedural grass darkens.
6. **Style split**: conifers/shrubs are Frostscape (their own masters/4K textures, snow-capable), broadleaf
   trees are Agent I procedural geometry with our leaf-card atlases and Two-Sided Foliage transmission;
   check that the two tree families read as one coherent forest (tint/roughness/transmission strength are
   all exposed on `MI_Foliage_*`).
7. **Texture streaming / memory**: Frostscape's 75 4K/2K textures are untouched and stream through the
   pack; dense HISM grass + Nanite trees + Lumen/VSM is the main GPU load risk, not our 1K materials.

### 12.7 Round 2 (rev 3) — volumetric tree crowns, broadleaf Nanite, foliage distance polish

1. **Agent I rev 3 tree meshes re-imported** (`.gen_v3_ready`: revision 3, 46 files, 450 320 tris total; the 18
   `SM_Tree_<key>_{0,1,lod}.gltf` changed, grass/shrub/axe reused by SHA-1):
   * detailed crowns 16 458–25 930 tris: 40–42 % of broadleaf leaf quads are paired into crossed 3D rosettes
     (second quad rolled 55–95°), conifers add rolled companion needles, vertex normals blended 58 % toward
     the crown-outward direction;
   * low LOD 2 442–2 762 tris: 3D volumetric puffs (6 cards on 6 differently oriented planes of a random
     rotation = 12 tris/puff, ~181–198 puffs per crown), vertex normals 68 % puff-outward + 32 %
     crown-outward, outer puffs brighter / interior filler puffs darker (AO in vertex colour B).
   * Vertex-colour contract unchanged (bark R sway / G flutter / B AO; foliage R sway / G flutter / B AO);
     verify tree-LOD budget raised to 1 800–3 400 tris (`BUDGETS` in `gen_vegetation_meshes.py`), detailed
     stays 8 000–26 500.
2. **Nanite on imported broadleaf trees — ENABLED and validated**:
   * enabled on `SM_Tree_birch_{0,1,lod}`, `SM_Tree_oak_{0,1,lod}`, `SM_Tree_beech_{0,1,lod}` (9 meshes);
     `SM_Tree_{spruce,fir,pine}_{0,1,lod}` (the conifer fallbacks) stay Nanite-off, as do shrubs, grass and
     `SM_Axe`.
   * how: `finalize_mesh` → `_apply_nanite(mesh, name, want)` sets `nanite_settings.enabled`; on fresh
     imports Interchange builds the Nanite data itself (`LogStaticMesh: NaniteBuild`, e.g. birch_0 0.82 s)
     and the mesh arrives with `nanite_settings.enabled = True` + `has_valid_nanite_data() = True`; for the
     conifers the flag is flipped off via `set_editor_property("nanite_settings", ns)` + `modify()` + save.
     `unreal.StaticMeshEditorSubsystem` is **not instantiated in the headless commandlet**
     (`get_editor_subsystem` returns `None`), so the subsystem `set_nanite_settings(..., apply=True)` path
     is attempted first and falls back to the property set + `post_edit_change()`; a post-save safety net
     reads the flag back and checks `has_valid_nanite_data()` / `get_num_nanite_triangles()` — if enabling
     ever fails validation the mesh is reverted to Nanite-off instead of shipping a broken asset.
   * persisted Nanite data (full source tris) vs LOD0 fallback tris: birch_0 17 314 / 8 878, birch_1 20 591 /
     10 501, birch_lod 2 538 / 2 480, oak_0 20 975 / 11 147, oak_1 23 558 / 13 763, oak_lod 2 762 / 2 686,
     beech_0 21 477 / 10 837, beech_1 24 256 / 13 143, beech_lod 2 762 / 2 708. `verify_report.json →
     stats.imported_meshes[*].nanite_info` records `valid_data: true` and the Nanite triangle counts for all 9.
   * the idempotent re-run (`stage25_v3_import_final.log`, 14.8 s, all 40 reused) keeps the states
     (`mode=unchanged`), and `verify_vegetation_assets.py` now fails if any of the 9 broadleaf meshes lacks
     Nanite/Nanite data or if any other imported mesh has Nanite on.
   * WPO wind (`MPC_ExoWind` sway + flutter) and masked two-sided foliage stay on the mesh's material, so
     Nanite renders the same `M_ExoTreeBark` / `M_ExoTreeFoliage`; the runtime still swaps to the `_lod`
     mesh at the far distance (`render_manifest.json` unchanged), which is now also Nanite + volumetric puffs.
3. **`M_ExoTreeFoliage` distance/volume polish** (compiles clean: 202 V / 284 P instructions, 4 samplers,
   3 pixel + 3 vertex samples; WPO/opacity/roughness unchanged):
   * `TopLightBoost` default 0.10 → 0.14 and top/down-facing shape shading:
     `×(1 + TopLightBoost·(saturate(WN.z) − 0.45·saturate(−WN.z)))` — top-facing rosette leaves lift,
     downward-facing ones darken, so puffs read as volumes instead of flat lit cards.
   * new `SubsurfaceAOStrength` (default 0.60):
     `Subsurface Color = BaseColor · SubsurfaceTint · SubsurfaceStrength · lerp(1 − SubsurfaceAOStrength, 1, VC.B)`
     — inner/lower crown leaves (low vertex AO) transmit less, so dense crowns no longer glow uniformly
     bright at distance.
   * `NormalStrength` master default 1.10; shrub MIs (real normal maps) use 1.15. Tree leaf-card MIs use the
     flat `T_VegFlatNormal`, so `NormalStrength` is identity there — their three-dimensionality comes from
     Agent I's outward-blended vertex normals through the `WN.z` shading and AO terms.
   * MI retune: conifers `SubsurfaceStrength` 0.65–0.70 → 0.55–0.60, broadleaf 0.85–0.95 → 0.80–0.85,
     `AOAlbedoStrength` 0.35 → 0.42 on tree MIs, `InstanceVariation` 0.18–0.20 → 0.20–0.22, `TopLightBoost`
     0.12 (conifers) / 0.16–0.18 (broadleaf) / 0.10 (shrubs); `SubsurfaceAOStrength` 0.6 on all foliage MIs.
4. **Runtime risks to check in screenshots**: Nanite-rendered broadleaf trees inside HISM with masked
   two-sided foliage + WPO (culling/pop, WPO bounds: sway reaches 40–58 cm at tips at `WindStrength` 1,
   verify no clipped crowns), Nanite masked-leaf shading/anti-aliasing vs the non-Nanite Frostscape look,
   far-distance puffs with `TopLightBoost`/AO-modulated transmission not too dark or too flat, and grass
   unchanged (Frostscape native).

### 12.8 Stage 2.5 round 3 — natural slow wind, near-only WPO, broadleaf Nanite WPO fix, calmer Frostscape mapping

Full formulas, parameter tables and the MPC mapping are in `WIND_ANIMATION.md` §9 (addendum).

1. **Broadleaf Nanite WPO — root cause & fix.** The round-2 QA log (`qa_final5.log`) showed
   `LogMaterial: Warning: Material /Game/Materials/Vegetation/MI_Bark_birch.MI_Bark_birch missing usage flag
   Nanite! Default Material will be used in game.` (same for `MI_Foliage_birch`, the oak and beech bark/foliage
   MIs). The masters were not marked `bUsedWithNanite`, so the engine replaced our materials with the default
   material on the Nanite broadleaf trees — no WPO, no leaf shading. Fix: `_prep_master(..., used_with_nanite=True)`
   on `M_ExoTreeBark` and `M_ExoTreeFoliage` (`False` on `M_ExoGrass`), plus
   `always_evaluate_world_position_offset = True` and `max_world_position_offset_displacement = 12 / 45 cm`
   (grass 65 cm) on the masters. `verify_vegetation_assets.py` now fails if `used_with_nanite` is wrong and
   records the WPO flags. Resulting masters compile clean: Bark 212 V / 285 P, Foliage 230 V / 284 P,
   Grass 246 V / 306 P instructions (same 5/4/4 samplers, 0 errors).
2. **WPO rework (all three masters, `HLSL_BARK_WPO` / `HLSL_FOLIAGE_WPO` / `HLSL_GRASS_WPO`)** — slow, smooth,
   non-jerky motion driven by `MPC_ExoWind` only (deterministic, frame-rate independent):
   * slow travelling sway wave (0.088 Hz + 0.15 Hz harmonic; cross sway 0.073 Hz) weighted by
     `saturate(max(VC.r, LocalZ/HeightCm))`; amplitude `SwayAmp · (0.30+0.70·saturate(WindStrength)) ·
     (0.72+0.38·smoothstep(Gust))` — no raw `sin × WindStrength` snapping;
   * gentle leaf flutter: `FlutterFrequency` 2.8–3.8 rad/s (0.45–0.6 Hz; ×1.37 component ≤ 0.82 Hz),
     `FlutterAmplitudeCm` 1.7–2.0 cm (worst-case ~2.5–3.0 cm at strong gust), masked by `VC.g` (fallback
     height fraction) and a smooth slow gust envelope;
   * bark: small lean 2.6–4.5 cm at the top (same wave/phase as foliage, quadratic profile); cut wood / debris 0;
   * grass: rolling meadow wave (0.127 Hz, ~10 m wavelength along the wind, `k = 0.0062 rad/cm`), soft cross
     sway, subtle flutter (3.4–3.6 rad/s ≈ 0.55 Hz, 2.0–2.2 cm), player push kept (radial, smooth falloff,
     radius 190 cm / strength 0.85 unchanged, ≤ 24 cm × PStr × w^1.5);
   * new MI parameters `WindFadeStartCm`, `WindFadeEndCm`, `SwayFrequencyScale`; amplitudes:
     tree crown `SwayAmplitudeCm` 13–19 cm (worst-case 19–27 cm in a strong gust, ≈ 8–12 cm at typical wind),
     shrubs 6–11 cm, grass `BendAmplitudeCm` 19 / 26 / 20 cm (strong gust 22–30 cm); typical breeze is ~0.45× of these.
3. **Near-only animation (camera-distance fade inside the vertex shader).** Using `CameraPositionWS` and
   absolute `WorldPosition`: `fade = 1 - smoothstep(WindFadeStartCm, WindFadeEndCm, distance(WPos, CamPos))`.
   Trees: full inside 40 m, zero at 100 m (60 m smoothstep); shrubs: 25 m → 85 m; grass: 11 m → 34 m (23 m
   smoothstep). Far HISM/Nanite trees and grass beyond the fade end are static (WPO = 0) — no pop.
4. **Frostscape `MPC_GlobalWind` calmer (conifers/grass/shrubs native Pivot Painter 2.0 materials)** in
   `UExoWindSubsystem::PushToFrostscapeWindCollection`: `Wind Speed = 0.06 + 0.05·Eff` (was `0.22 + 0.16·Eff`;
   ~3.5× slower), `Wind Strength = clamp(1.2 + 2.2·Eff, 0.5, 4.5)` (was `clamp(Eff·5, 0, 12)`; 2.3 typical,
   max 4.5 instead of 7.5), `Wind Noise = 4.0` (was 5.0), `Wind Tiling = 0.85` (was 0.5); `Wind Direction`
   unchanged; `MPC_Season.WinterAmount = 0` unchanged. The pack content is read-only, so its motion is calmed
   globally through the mapping and cannot be distance-faded from our materials.

### 12.9 Stage 2.5 round 4 — Frostscape Pivot Painter wind frozen, grass moved to our procedural clumps

User feedback after round 3: conifers still twitched (trunk included, "as if being chopped") and grass still
jerked fast. Diagnosis (read-only dump of the pack's graphs via `MaterialEditingLibrary.get_material_function_expressions`):
`M_Foliage` calls `MF_PivotPaint2_Wind`, which runs `MF_WindLevel` over 4 baked Pivot Painter 2 hierarchy levels
and `MF_WindGust` for the gust angle; the MPC `Wind Strength` is multiplied by per-level constants 0.05 / 0.1 /
0.1 / 0.1 × `Local Wind Strength 1..4` (1.0) into rotation angles around the PP2 pivots, `Wind Speed` /
`Wind Tiling` / `Wind Direction` feed the rotating gust angle, `Wind Noise` / `Stiffness 1..4` (2.0) the
turbulence — at Strength 2.3 a 20 m hemlock rotates trunk+boughs by up to ~0.1–0.2 rad per level (metres of tip
motion) with a fast noise-driven oscillation. Since the pack is read-only and the PP2 hierarchy wind could not be
tamed through the collection, it is now **disabled**:

1. **`AExoVegetationWorldActor::EnsureComponent`** (`Source/ExoWorld/Vegetation/ExoVegetationWorldActor.cpp/.h`):
   every component whose manifest mesh path starts with `/Game/Frostscape/` (hemlocks, ferns, bushes) gets
   `Comp->SetEvaluateWorldPositionOffset(false)`, `SetEvaluateWorldPositionOffsetInRayTracing(false)` and
   `MarkRenderStateDirty()` right after registration (logs once: "WPO disabled on Frostscape-native components…").
   In UE 5.9 this also switches Nanite off the vertex-programmable-raster WPO path → cheaper. Result: conifers and
   Frostscape shrubs render **static** (no trunk/crown twitching).
2. **`UExoWindSubsystem::PushToFrostscapeWindCollection`**: `Wind Strength = 0.0`, `Wind Speed = 0.02 + 0.02·Eff`,
   `Wind Noise = 4.0`, `Wind Tiling = 0.85`, `Wind Direction` unchanged, `MPC_Season.WinterAmount = 0` — freezes
   any other Frostscape-native mesh/material that might still read `MPC_GlobalWind` (deterministic, continuous).
3. **Manifest grass → our imported procedural grass clumps** (`SM_Grass_grass_{meadow,tall,dry}_{0,1,lod}` with
   `M_ExoGrass`: 0.127 Hz rolling wave, ≤ 0.57 Hz soft flutter, player push, near-only WPO fade 11→34 m). Entries:
   detailed `_0` + `_1`, low `_lod`, `ground_offset_cm` from mesh bounds (0.0), `scale = nominal height / mesh
   height` (meadow 1.143 / 1.0 / 1.143, tall 1.096 / 1.0 / 1.089, dry 1.334 / 1.0 / 1.331). The Frostscape
   `SM_Grass_A/B` (native `MI_Grass_A/B`, PP2 wind) are no longer referenced in the manifest (still imported).
   Manifest totals: 39 entries / 31 unique meshes (21 Frostscape native entries, all Nanite; 18 imported:
   9 broadleaf trees + 9 grass).
4. **`verify_vegetation_assets.py`**: min grass counts 6 detailed + 3 low; grass manifest entries must be our
   `SM_Grass_grass_*` imported meshes with scale 0.6–1.6; any `/Game/Frostscape/` mesh in the grass section fails.
5. Wind stays on **our** vegetation: broadleaf Nanite trees (`M_ExoTreeFoliage` / `M_ExoTreeBark`, slow sway 0.09 Hz
   + flutter ≤ 0.8 Hz, fade 40→100 m) and procedural grass (`M_ExoGrass`, fade 11→34 m).
6. **Verified (windowed, slot `QAWind4`, seed 12346, 1280×720, spawn view 40000/19900/1970, static camera)** — log
   `Saved/Logs/stage25_wind_game_r4.log`, screenshots `Saved/Screenshots/WindowsEditor/ScreenShot00002/3.png`
   (copies `Saved/Logs/stage25_wind_r4_frame0/1.png`), PrintWindow frames in `temp/opencode/windqa2/`. Runtime log:
   `ExoWind: Frostscape MPC_GlobalWind active (dir 159.0 deg, strength 0.00, speed 0.030, noise 4.0, tiling 0.85)`,
   `AExoVegetationWorldActor: WPO disabled on Frostscape-native components (first: '/Game/Frostscape/Meshes/SM_Fern_B.SM_Fern_B')…`,
   zero material/shader/usage-flag warnings. Same spawn view, 0.29 s interval mean |ΔRGB| (>8 share):
   centre-left dark tree zone (incl. conifers) **7.14 / 21.0 % (round 3, PP2 wind on) → 1.56 / 4.1 % (round 4)** ≈ 4.6×
   lower; broadleaf canopy right 16.26 / 38.1 % → 4.19 / 11.3 % (now only our gentle sway; round 3 included hemlock
   twitching in that band); grass foreground 6.64 / 28.5 % → 6.89 / 23.9 % (same order, but slow 0.127 Hz wave +
   0.54 Hz soft flutter on thicker procedural clumps). Round-4 consecutive 0.28–0.41 s intervals: canopy right
   0.82–4.90, canopy centre 0.26–1.39, trees left band 0.51–2.38, grass 2.90–12.50 mean |Δ|. HUD FPS: **77**
   (round-4) vs **65** (round-3) at the same spawn view (not a controlled benchmark; disabling PP2 WPO + Nanite
   vertex-programmable raster helps). Import 22.9 s (0 errors/warnings), verify PASS (`pass=true, fails=0, warns=0`),
   manifest 39 entries / 31 unique meshes (21 Frostscape native Nanite entries + 18 imported: 9 broadleaf trees +
   9 grass). Note: the procedural grass clumps (42–104 cm, 86–173 tris) look sparser than the round-3 Frostscape
   grass carpet over the green turf — recommend a grass density bump (~2–2.5×) from the vegetation generator owner
   rather than changing wind here.
   Update: §12.10 (round 5) re-skins the Frostscape-native conifers/ferns/bushes with our calm-wind materials; §12.11
   adds the cheap static far-LOD grass master `M_ExoGrassFar` (+ 3 MIs) and records the runtime wiring.

### 12.10 Stage 2.5 round 5 — Frostscape conifers / ferns / bushes animate with our calm wind

User feedback after round 4: "the conifers / ferns / bushes are static" — they should get the same animation as the
rest of the vegetation. The pack's native materials are read-only and their Pivot Painter 2.0 wind rotates the whole
hierarchy (unusable), so the Frostscape-native meshes are re-skinned at runtime with our own calm-wind material
instances (`M_ExoTreeBark` / `M_ExoTreeFoliage`, `MPC_ExoWind`, near-only camera fade). The pack wind stays off:
`PushToFrostscapeWindCollection` is unchanged (`MPC_GlobalWind Strength = 0.0`), the native `Snow` slot stays
native/invisible (`MPC_Season.WinterAmount = 0`).

1. **Derived textures** — `Scripts/vegetation/make_frostscape_derived_textures.py` reads raw PNG exports of the
   pack's 4K textures (one-off `unreal.TextureExporterPNG`; raw exports only in the temp folder, not committed) and
   writes 10 2048×2048 PNGs to `SourceArt/Vegetation/FrostscapeDerived/` (39.3 MB; `--raw <dir> --size 2048`).
   `import_vegetation_assets.py` (`FS_DERIVED_TEXTURES`) imports them into `/Game/Textures/Vegetation/Frostscape/`
   (texture count 55 → **65**):

   | Derived | Source | Channels | Import | Mean 0–255 |
   |---|---|---|---|---|
   | `T_FS_HemlockLeaves_D` | `T_HemlockLeaves_Basecolor` + `ORSSA.A` | RGB albedo, A opacity mask | `BC_ALPHA` sRGB, keep alpha | RGB 16.9/20.0/6.9, A 39.8 |
   | `T_FS_HemlockLeaves_N` | `T_HemlockLeaves_Normal` | tangent normal (DX) | `N_DX` linear, no green flip | 126.9/128.7/247.6 |
   | `T_FS_HemlockLeaves_ARM` | `T_HemlockLeaves_ORSSA` | R AO, G roughness, B = 0 | `DATA` linear | 54.9/140.3/0 |
   | `T_FS_HemlockBark_D` | `T_HemlockBark_Basecolor` | RGB albedo | `BC` sRGB | 101.4/83.0/62.9 |
   | `T_FS_HemlockBark_N` | `T_HemlockBark_Normal` | tangent normal | `N_DX` | 183.7/185.2/249.2 |
   | `T_FS_HemlockBark_ARM` | `T_HemlockBark_ORM` | R AO, G roughness, B metal | `DATA` | 243.9/166.9/0 |
   | `T_FS_HemlockBark_H` | `T_HemlockBark_ORM.R` | height proxy (AO) | `DATA` | 243.9 |
   | `T_FS_VegAtlas_D` | `T_VegAtlas_Basecolor` + `ORSSA.A` | RGB albedo, A opacity mask (ferns + bushes) | `BC_ALPHA` | RGB 9.3/10.5/5.6, A 23.3 |
   | `T_FS_VegAtlas_N` | `T_VegAtlas_Normal` | tangent normal | `N_DX` | 141.4/140.3/234.7 |
   | `T_FS_VegAtlas_ARM` | `T_VegAtlas_ORSSA` | R AO, G roughness, B = 0 | `DATA` | 32.9/215.0/0 |

   The pack's `ORSSA` layout is R occlusion mask, G roughness, B detail, A opacity mask; base colour has no usable
   alpha and bark roughness/metal live in `ORM` (already R=AO, G=Roughness, B=Metal), so the leaf base + alpha and
   ARM maps are merged here. Normal maps are already UE/DirectX convention.
2. **UV scale** — `M_ExoTreeFoliage` gained a `UVScale` vector parameter (default `(1,1,1)`, `HLSL_FOLIAGE_UV`:
   `UV0 * UVScale.xy`) on the BaseColor/Normal/ARM samples. Existing foliage/shrub MIs set `(1,1,1)` (no visual /
   sampling change); the pack's meshes use native UV×2 on leaves/ferns/bushes → `MI_Foliage_hemlock/_fern/_bush`
   use `UVScale = (2,2,1)`. Bark uses the existing `M_ExoTreeBark` `BarkTileUV = (5,5,1)` (native U=V=5). Master
   compile stats after the change: `M_ExoTreeBark` 212 V / 285 P / 5 samplers; `M_ExoTreeFoliage` 230 V / 286 P /
   4 samplers (was 230/284); `M_ExoGrass` 246 V / 306 P / 4; `M_ExoGrassFar` 158 V / 210 P / 2 (1 pixel sample).
3. **Five new MIs** (all parented to our masters; 24 → 29 MIs, 32 incl. far grass):

   | MI | Parent | Textures | Key parameters |
   |---|---|---|---|
   | `MI_Bark_hemlock` | `M_ExoTreeBark` | `T_FS_HemlockBark_D/N/ARM/H` | `BarkTileUV (5,5,1)`, tint (1.0,0.98,0.95), Sway 4 cm, Height 2100, BarkRelief 0.45, BarkDetailScale 0.8, Normal 1.15, AOAlbedo 0.45, fade 4000→10000 cm |
   | `MI_Bark_bush` | `M_ExoTreeBark` | `T_FS_HemlockBark_D/N/ARM/H` | `BarkTileUV (5,5,1)`, tint (0.95,0.93,0.88), Sway 1.5 cm, Height 190, BarkRelief 0.35, fade 2500→8500 cm |
   | `MI_Foliage_hemlock` | `M_ExoTreeFoliage` | `T_FS_HemlockLeaves_D/N/ARM` | `UVScale (2,2,1)`, SubsurfaceTint (0.86,1.05,0.55), Sway 15 cm, Height 2100, Flutter 1.8 cm / 2.8, OpacityMaskStrength 1.0 (clip 0.333), Subsurface 0.55, AOAlbedo 0.42, Normal 1.3, InstVar 0.2, TopLight 0.12, fade 4000→10000 cm |
   | `MI_Foliage_fern` | `M_ExoTreeFoliage` | `T_FS_VegAtlas_D/N/ARM` | `UVScale (2,2,1)`, tint (1.0,1.02,0.94), SubsurfaceTint (0.95,1.08,0.45), Sway 8 cm, Height 55, Flutter 1.4 cm / 3.2, OpacityMaskStrength 1.0, Subsurface 0.65, AOAlbedo 0.35, Normal 1.2, fade 2500→8500 cm |
   | `MI_Foliage_bush` | `M_ExoTreeFoliage` | `T_FS_VegAtlas_D/N/ARM` | `UVScale (2,2,1)`, tint (0.90,0.93,0.85), SubsurfaceTint (0.95,1.08,0.45), Sway 10 cm, Height 185, Flutter 1.5 cm / 3.0, OpacityMaskStrength 1.0, Subsurface 0.65, AOAlbedo 0.35, Normal 1.2, fade 2500→8500 cm |

   Sway/flutter rates are the shared foliage wind model (slow 0.09–0.15 Hz sway, flutter ≤ 0.8 Hz, §9.2 of
   WIND_ANIMATION.md); `HeightCm` only normalises the local height weight, manifest scale is applied by the HISM.
4. **Runtime override** (`ExoVegetationRenderLibrary.h/.cpp`: `IsFrostscapeOverrideMesh` +
   `ApplyFrostscapeMaterialOverrides`; called from `AExoVegetationWorldActor::EnsureComponent` and
   `AExoTreeActor::ApplyTreeMeshVisual`):
   * `IsFrostscapeOverrideMesh`: mesh base name starts with `SM_Hemlock`, `SM_Fern` or `SM_Bush`.
   * `ApplyFrostscapeMaterialOverrides(UStaticMeshComponent*)`: matches slots **by name** (order differs per
     mesh): `*snow*` skipped (native snow stays), `*leaf*` → `MI_Foliage_hemlock` / `MI_Foliage_fern` /
     `MI_Foliage_bush`, `*bark*` / `*wood*` / `*stem*` / `*trunk*` → `MI_Bark_hemlock` / `MI_Bark_bush`; MIs are
     loaded quietly (`LOAD_NoWarn | LOAD_Quiet`), returns the overridden slot count (hemlock 2 = Leafs + Bark,
     fern 1 = Leafs, bush 2 = Bark + Leafs; Snow untouched).
   * `EnsureComponent`: for `/Game/Frostscape/` meshes it sets `SetEvaluateWorldPositionOffsetInRayTracing(false)`;
     override meshes then get the materials, `SetEvaluateWorldPositionOffset(true)`, `MarkRenderStateDirty()` and
     one log line per family; any other `/Game/Frostscape/` mesh keeps `SetEvaluateWorldPositionOffset(false)`.
     Log: `Frostscape-native <Hemlock|Fern|Bush> mesh '<path>' re-skinned with our calm-wind materials (N slot(s),
     WPO on); pack Pivot Painter wind stays off.`
   * `AExoTreeActor::ApplyTreeMeshVisual`: after `TreeMesh->EmptyOverrideMaterials()` the same pair is applied, so
     standing / chopped / felled hemlocks keep `MI_Bark_hemlock` / `MI_Foliage_hemlock`; the cut notch keeps
     `MI_CutWood` (separate notch material) and `MPC_GlobalWind` bridging is unchanged (`strength 0.00`).
5. **Verify additions** (`verify_vegetation_assets.py`): `BASE_TEXTURE_COUNT = 65`; `FS_DERIVED_TEX` property
   checks (exist, sRGB/linear, TC_NORMALMAP + `flip_green_channel == False` on `N_DX`, `compression_no_alpha ==
   False` on the RGBA `_D` maps); `UVScale` in `M_ExoTreeFoliage` vectors; `FS_OVERRIDE_MIS` added to the expected
   list (32 MIs); wind-rule checks — `MI_Foliage_hemlock` = `tree_foliage`, `MI_Bark_hemlock` = `tree_bark`,
   `MI_Foliage_fern` + `MI_Foliage_bush` = `shrub_foliage`; `OpacityMaskStrength == 1.0` on the three foliage MIs;
   `.../Textures/Vegetation/Frostscape/` path on BaseColor/Normal/ARM of all five.
6. **Results** (logs `Saved/Logs/stage25_wind_r5_import.log`, `stage25_wind_r5_verify.log`,
   `stage25_wind_r5_game.log`):
   * Import: `Imported 65 vegetation textures`, `Built 32 material instances`, `Imported/finalized 40/40 meshes
     (reused imports: 40)`, `DONE in 39.9s (errors=0)`. (The 14:04 run re-imported Agent I's 9 rev4 grass glTFs,
     `reused imports: 31`; the final idempotent run reuses all 40.)
   * Verify: PASS (`pass=true, fails=0, warns=0`), 4/4 masters, 32/32 MIs, 65 textures, manifest 39 entries /
     31 unique meshes (21 Frostscape native, all Nanite; 18 imported), 40 meshes, 15/15 sounds.
   * Windowed 1280×720, slot `QAFS4`, seed 12346, spawn 40000/19900/1970: log shows the three per-family
     re-skin lines (Fern 1 slot, Bush 2 slots, Hemlock 2 slots, all `WPO on`), `MPC_GlobalWind strength 0.00`,
     no `missing usage flag`, no material/shader warnings. Screenshots `Saved/Logs/stage25_wind_r5_frame0/1.png`
     (`Saved/Screenshots/WindowsEditor/ScreenShot00012/13.png`), plus the clean first-build capture
     `stage25_wind_r5a_frame0/1_clean_scene.png` (`ScreenShot00004/5.png`).
   * Look: `Saved/Logs/stage25_wind_r5_ab_forest_r4_top_r5_bottom.png`,
     `stage25_wind_r5_ab_left_r4_left_r5_right.png` — top/left = round-4 native Frostscape (static), bottom/right
     = round-5 ours: the hemlock crowns are visually equivalent (same needle-frond silhouette, crisp alpha cut-out,
     no black/missing-alpha cards, correct UV tiling, no default material); ours are marginally brighter in the
     highlights (subsurface/top-light).
   * Motion / FPS: `Saved/Logs/stage25_wind_r5_diffmap_r4_top_r5_bottom.png` (F12 pair diff ×6, crop x 240–760,
     y 0–340) — the left dark canopies that were mostly black in round 4 (WPO off) now show thin leaf-edge outlines
     across the crown with the trunk still (gentle sway, no trunk rotation as in round 3 PP2). Same-view 0.3 s
     frame pairs (mean |ΔRGB| / share > 8), clean first round-5 capture (271 chunks, 93 240 grass, HUD FPS 74 vs
     round-4 77): canopy right 5.23 / 14.4 % (r4 3.86 / 11.4 %), canopy centre 1.17 / 3.0 % (1.39 / 3.5 %), trees
     left band 2.14 / 6.1 % (2.38 / 7.1 %), centre-left dark trees 1.70 / 4.5 % (1.98 / 5.5 %), grass 7.38 /
     26.4 % (8.61 / 29.8 %); hemlock-zone boxes (>6): 1.21–2.05 mean / 4.6–7.0 % (r4 1.82–2.49 / 6.1–9.5 %);
     F12 pair: hemlock-zone boxes 2.70–4.50 / 11.2–13.8 %, broadleaf 12.45 / 33.8 %; full metrics also in
     `Saved/Logs/stage25_wind_r5_metrics.txt`. Final capture on the latest shared build (193 chunks, 347 trees,
     56 885 grass; other agents were changing world/quality settings and running 2–3 UE processes): hemlock-zone
     F12 diffs 0.98–1.44 mean / 2.6–4.8 % (>6), centre-left dark trees 0.84 / 1.5 % (0.3 s) and 1.28 / 2.8 %
     (F12 pair) — still gentle nonzero motion; FPS 45–56 in that loaded capture (not comparable).
   * Caveats: derived textures are 2048² (from 4K pack); bark height (`_H`) is an AO proxy; Snow slot stays
     native (no wind, `WinterAmount = 0`); the dark near-grass blades in the latest captures belong to the near
     detailed grass `M_ExoGrass` after the concurrent quality changes (a red-tint test on the far-grass MIs changed
     zero visible pixels in that view), not to this work.

### 12.11 Stage 3.1 — cheap far-LOD grass material `M_ExoGrassFar` (+ 3 `_far` MIs)

For the 1080p FPS work (performance pass, Agent M/P1) a minimal far-LOD grass master was added to
`import_vegetation_assets.py` (`build_grass_far_master`), built before the MIs and verified:

* **`M_ExoGrassFar`** (`/Game/Materials/Vegetation/M_ExoGrassFar`): Masked, TwoSided, **Default Lit** (not
  Two-Sided Foliage, no subsurface), **one** `BaseColorTex` sample shared with the matching near grass MI, constant
  Metallic 0 / Roughness 0.86, base colour = `Texture RGB × BaseColorTint × lerp(1, VC.b, AOAlbedoStrength)`
  (`HLSL_LITE_TINT`), opacity = `lerp(1, A, OpacityMaskStrength)` (`HLSL_OPACITY`; MIs set 0.0 = opaque, same as the
  near MIs), **no Normal/ARM textures, no WPO input, no `MPC_ExoWind` parameters, no PerInstanceRandom**;
  `always_evaluate_world_position_offset = False`, `used_with_nanite = False`, `used_with_static_mesh = True`,
  `used_with_instanced_static_meshes = True`. Compile stats: **158 V / 210 P instructions, 2 samplers (base texture
  + shared engine sampler), 1 pixel sample** vs near `M_ExoGrass` 246 V / 306 P, 4 samplers, 3 samples + WPO.
  Parameters: `BaseColorTex`, `BaseColorTint` (vector), `OpacityMaskStrength`, `Desaturation`, `AOAlbedoStrength`.
* **3 instances** (`/Game/Materials/Vegetation/`): `MI_Grass_meadow_far` ← `T_grass_bermuda_01_D`, tint
  (0.68, 1.15, 0.78); `MI_Grass_tall_far` ← `T_grass_medium_02_D`, tint (0.52, 0.82, 0.46); `MI_Grass_dry_far` ←
  `T_grass_medium_02_dry_D`, tint (0.95, 1.05, 0.68) — texture, tint and `OpacityMaskStrength` (0.0) copied from
  `MI_Grass_grass_{meadow,tall,dry}` so far grass matches the near grass colour. Naming convention for the runtime:
  `/Game/Materials/Vegetation/MI_Grass_<meadow|tall|dry>_far` (21 → 32 MIs with the five Frostscape MIs, textures
  stay 65).
* **Verify additions** (`verify_vegetation_assets.py`): `M_ExoGrassFar` in `MASTER_PARAMS` (compiles, no WPO input,
  no MPC parameters, `used_with_nanite=False`, `used_with_static_mesh=True`, `max_samplers=2` incl. the shared
  sampler, `max_pixel_samples=1`); `FAR_GRASS_MIS` expected in the MI list with parent `M_ExoGrassFar`; each far MI
  must share `BaseColorTex`, `BaseColorTint` and `OpacityMaskStrength` with its near twin and expose no wind
  parameters (`SwayAmplitudeCm`, `BendAmplitudeCm`, `FlutterAmplitudeCm`, `WindFadeStartCm`, `WindFadeEndCm`);
  required-asset gate includes `M_ExoGrassFar` and the 3 far MIs.
* **Runtime wiring (performance pass, `AExoVegetationWorldActor::EnsureComponent`)**: low-LOD grass components
  (`bGrass && bLow`) get `MI_Grass_<key>_far` via `SetMaterial(0, FarMI)`,
  `SetEvaluateWorldPositionOffset(false)` / `...InRayTracing(false)`, log `far grass component 'grass_<key>' uses
  /Game/Materials/Vegetation/MI_Grass_<key>_far...`; silently falls back to the imported material if absent. Seen
  working in `Saved/Logs/stage25_wind_r5_game.log` for `grass_meadow`, `grass_tall`, `grass_dry`. The near
  (detailed) grass components keep `M_ExoGrass` + wind.
* **Result**: import `65 textures / 32 MIs / 4 masters`, 0 errors/warnings; verify PASS 4/4 masters, 32/32 MIs,
  65 textures. The far MIs were not visible in the spawn-view tests (all visible grass was within the detailed LOD
  ring — a temporary red tint on the far MIs changed no visible pixel), so on-screen A/B of far vs near grass is
  still to be checked when the runtime LOD distances / quality preset put the low ring in view.

