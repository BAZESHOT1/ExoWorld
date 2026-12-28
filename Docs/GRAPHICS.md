# ExoWorld Graphics & PBR Asset Pipeline

Stage 1 voxel-world materials for Unreal Engine 5.9 (DX12 / SM6 / Lumen / Virtual Shadow Maps).

This document covers:

- the 10 materials and their source textures,
- the world-aligned triplanar master material and its parameters,
- texture import settings and naming,
- how to re-run the pipeline and verify it,
- how the assets plug into the C++ voxel mesher, and
- Lumen / lighting / exposure recommendations for the integrator.

For source URLs, authors and license terms see [`ASSET_SOURCES.md`](../ASSET_SOURCES.md).

---

## 1. Deliverables at a glance

| Item | Path | Notes |
|---|---|---|
| Master material | `/Game/Materials/M_ExoMaster` | Opaque, Default Lit, two-sided off, world-aligned triplanar, 52 expressions, 19 parameters |
| Material instances | `/Game/Materials/MI_soil`, `MI_sand`, `MI_stone`, `MI_iron`, `MI_copper`, `MI_gold`, `MI_silver`, `MI_uranium`, `MI_cobalt`, `MI_philonite` | One per `EExoMaterial` key (lowercase) |
| Material textures | `/Game/Textures/<material>/T_<Mat>_{BC,N,R,AO,M,D}` | 48 x 2K Texture2D assets (all required maps + optional M / AO / D when present) |
| Utility texture | `/Game/Textures/common/T_ExoWhite` | Generated 32 x 32 linear-white map for missing AO / Metalness inputs |
| Startup map | `/Game/Maps/ExoWorld` | Empty map with one `PlayerStart` at `(0, 0, 200)`; `Config/DefaultEngine.ini` already points `EditorStartupMap` / `GameDefaultMap` / `ServerDefaultMap` here |
| Downloaded source maps | `SourceArt/Textures/<material>/` | Original ambientCG JPGs (2048 x 2048) + `common/T_ExoWhite.png` + `source_manifest.json` |
| Pipeline scripts | `Scripts/fetch_sourceart.py`, `Scripts/import_assets.py`, `Scripts/verify_assets.py` | Fetch / build / read-only verification |
| Source & license record | `ASSET_SOURCES.md` | CC0 1.0 ambientCG provenance |

Total generated content: **61 `.uasset` / `.umap` files, ~132 MB** (49 textures, 11 materials, 1 map).

---

## 2. Material mapping

C++ loads the instances in `UExoChunkSubsystem::LoadRenderMaterials()` as:

```cpp
FString::Printf(TEXT("/Game/Materials/MI_%s.MI_%s"), *Key, *Key);
```

with the canonical keys from `FExoMaterialRegistry`: `soil`, `sand`, `stone`, `iron`, `copper`, `gold`, `silver`, `uranium`, `cobalt`, `philonite`. All ten assets exist at exactly those paths. No `MI_air` exists (`Air` is never rendered).

### 2.1 Material instances and texture assignments

| Material | Material Instance | BaseColorTex | NormalTex | RoughnessTex | AOTex | MetallicTex | Other imported maps |
|---|---|---|---|---|---|---|---|
| Soil | `/Game/Materials/MI_soil` | `/Game/Textures/soil/T_Soil_BC` | `/Game/Textures/soil/T_Soil_N` | `/Game/Textures/soil/T_Soil_R` | `/Game/Textures/soil/T_Soil_AO` | `T_ExoWhite` | `T_Soil_D` |
| Sand | `/Game/Materials/MI_sand` | `/Game/Textures/sand/T_Sand_BC` | `/Game/Textures/sand/T_Sand_N` | `/Game/Textures/sand/T_Sand_R` | `/Game/Textures/sand/T_Sand_AO` | `T_ExoWhite` | `T_Sand_D` |
| Stone | `/Game/Materials/MI_stone` | `/Game/Textures/stone/T_Stone_BC` | `/Game/Textures/stone/T_Stone_N` | `/Game/Textures/stone/T_Stone_R` | `/Game/Textures/stone/T_Stone_AO` | `T_ExoWhite` | `T_Stone_D` |
| Iron | `/Game/Materials/MI_iron` | `/Game/Textures/iron/T_Iron_BC` | `/Game/Textures/iron/T_Iron_N` | `/Game/Textures/iron/T_Iron_R` | `T_ExoWhite` | `/Game/Textures/iron/T_Iron_M` | `T_Iron_D` |
| Copper | `/Game/Materials/MI_copper` | `/Game/Textures/copper/T_Copper_BC` | `/Game/Textures/copper/T_Copper_N` | `/Game/Textures/copper/T_Copper_R` | `T_ExoWhite` | `/Game/Textures/copper/T_Copper_M` | `T_Copper_D` |
| Gold | `/Game/Materials/MI_gold` | `/Game/Textures/gold/T_Gold_BC` | `/Game/Textures/gold/T_Gold_N` | `/Game/Textures/gold/T_Gold_R` | `T_ExoWhite` | `/Game/Textures/gold/T_Gold_M` | `T_Gold_D` |
| Silver | `/Game/Materials/MI_silver` | `/Game/Textures/silver/T_Silver_BC` | `/Game/Textures/silver/T_Silver_N` | `/Game/Textures/silver/T_Silver_R` | `T_ExoWhite` | `/Game/Textures/silver/T_Silver_M` | `T_Silver_D` |
| Uranium | `/Game/Materials/MI_uranium` | `/Game/Textures/uranium/T_Uranium_BC` | `/Game/Textures/uranium/T_Uranium_N` | `/Game/Textures/uranium/T_Uranium_R` | `T_ExoWhite` | `T_ExoWhite` | `T_Uranium_D` |
| Cobalt | `/Game/Materials/MI_cobalt` | `/Game/Textures/cobalt/T_Cobalt_BC` | `/Game/Textures/cobalt/T_Cobalt_N` | `/Game/Textures/cobalt/T_Cobalt_R` | `T_ExoWhite` | `/Game/Textures/cobalt/T_Cobalt_M` | `T_Cobalt_D` |
| Philonite | `/Game/Materials/MI_philonite` | `/Game/Textures/philonite/T_Philonite_BC` | `/Game/Textures/philonite/T_Philonite_N` | `/Game/Textures/philonite/T_Philonite_R` | `T_ExoWhite` | `T_ExoWhite` | `T_Philonite_D` |

`T_ExoWhite` means `/Game/Textures/common/T_ExoWhite`.

Why white fallbacks: ambientCG metal zip archives contain no `AmbientOcclusion` map, and `Lava001` / `Onyx006` contain neither AO nor Metalness. The white texture is imported with sRGB **off** and `TC_DEFAULT`, so it matches the linear sampler type of the `AOTex` / `MetallicTex` parameters. It is not a download; it is generated by `Scripts/fetch_sourceart.py`.

`_D` displacement maps are imported for completeness / future parallax or vertex displacement, but are **not sampled** by `M_ExoMaster` (saves 3 texture samples per pixel). They add no cost to the current shader.

### 2.2 Texture names (source -> imported)

| Source suffix (`SourceArt/Textures/<mat>/<Asset>_2K-JPG_*.jpg`) | Imported asset suffix | Sampler / color space | Used by master |
|---|---|---|---|
| `_Color.jpg` | `_BC` | sRGB on, `TC_DEFAULT`, `SAMPLERTYPE_COLOR` | BaseColorTex |
| `_NormalDX.jpg` | `_N` | sRGB off, `TC_NORMALMAP`, green-down (DirectX, no flip), `SAMPLERTYPE_NORMAL` | NormalTex |
| `_Roughness.jpg` | `_R` | sRGB off, `TC_DEFAULT`, `SAMPLERTYPE_LINEAR_COLOR` | RoughnessTex |
| `_AmbientOcclusion.jpg` | `_AO` | sRGB off, `TC_DEFAULT`, `SAMPLERTYPE_LINEAR_COLOR` | AOTex (else white) |
| `_Metalness.jpg` | `_M` | sRGB off, `TC_DEFAULT`, `SAMPLERTYPE_LINEAR_COLOR` | MetallicTex (else white) |
| `_Displacement.jpg` | `_D` | sRGB off, `TC_DEFAULT`, `SAMPLERTYPE_LINEAR_COLOR` | Imported, not sampled yet |

Example: `SourceArt/Textures/soil/Ground103_2K-JPG_Color.jpg` -> `/Game/Textures/soil/T_Soil_BC`.
All material maps are 2048 x 2048 JPEGs from the 2K-JPG archives. NormalDX is used directly because Unreal expects DirectX-style tangent-space normals (green down); no channel conversion is required.

---

## 3. Look development — per-material instance parameters

Every instance overrides all 19 master parameters (no stale overrides; the script clears and re-applies them on each run).

| Material | Source set | TileSize (uu) | BaseColorTint (linear RGB) | Desat. | Gain | Rough. scale / bias / var. | Metal scale / bias | Variation | BC AO | VC AO | Emissive strength / tint | Look summary |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| **soil** | Ground103 | 300 | 1.00, 0.95, 0.88 | 0.00 | 1.18 | 1.00 / 0.00 / 0.10 | 0.00 / 0.00 | 0.16 | 0.40 | 0.90 | 0 / – | Warm natural topsoil, rough (`~0.65`), strong crevice AO |
| **sand** | Ground080 | 320 | 1.00, 0.97, 0.90 | 0.00 | 1.12 | 0.95 / 0.00 / 0.08 | 0.00 / 0.00 | 0.14 | 0.30 | 0.85 | 0 / – | Bright golden dune sand, rough (`~0.63`), soft AO |
| **stone** | Rock030 | 360 | 0.93, 0.96, 1.00 | 0.10 | 1.55 | 1.05 / 0.02 / 0.10 | 0.00 / 0.00 | 0.18 | 0.45 | 0.95 | 0 / – | Cool grey fractured cliff rock (`~0.74` rough), lifted gain to avoid dark albedo |
| **iron** | Metal055A | 256 | 0.72, 0.74, 0.78 | 0.35 | 1.25 | 1.55 / 0.08 / 0.10 | 1.00 / 0.00 | 0.12 | 0.30 | 0.85 | 0 / – | Neutral steel/iron metal, `~0.52` rough, metallic ~1.0 |
| **copper** | Metal047B | 256 | 1.00, 0.60, 0.38 | 0.30 | 1.65 | 0.85 / 0.00 / 0.10 | 1.00 / 0.00 | 0.10 | 0.25 | 0.85 | 0 / – | Warm aged copper, `~0.38` rough, metallic map keeps oxide spots non-metal (~0.87 avg) |
| **gold** | Metal048C | 256 | 1.00, 0.78, 0.40 | 0.35 | 1.05 | 1.15 / 0.02 / 0.08 | 1.00 / 0.00 | 0.08 | 0.20 | 0.80 | 0 / – | Rich impure gold, `~0.33` rough, metallic ~1.0 |
| **silver** | Metal049A | 256 | 0.82, 0.86, 0.93 | 0.00 | 0.92 | 2.40 / 0.12 / 0.06 | 1.00 / 0.00 | 0.06 | 0.20 | 0.80 | 0 / – | Cool bright silver, `~0.19` rough (kept from mirror roughness), metallic ~1.0 |
| **uranium** | Lava001 | 280 | 0.70, 1.00, 0.10 | 1.00 | 2.00 | 1.20 / 0.05 / 0.10 | 0.00 / 0.08 | 0.14 | 0.30 | 0.90 | 1.50 / (0.95, 1.00, 0.10) | Dark basalt with toxic yellow-green glowing fracture veins, `~0.55` rough, slight metallic sheen |
| **cobalt** | Metal061B | 256 | 0.14, 0.34, 1.00 | 0.65 | 1.05 | 1.25 / 0.06 / 0.10 | 1.00 / 0.00 | 0.10 | 0.25 | 0.85 | 0 / – | Deep cobalt-blue metal, `~0.38` rough, metallic ~1.0 |
| **philonite** | Onyx006 | 280 | 0.72, 0.20, 1.00 | 1.00 | 2.10 | 2.20 / 0.03 / 0.08 | 0.00 / 0.15 | 0.16 | 0.30 | 0.90 | 1.80 / (1.00, 0.28, 0.92) | Exotic purple-magenta banded crystal with strong internal magenta glow, `~0.25` rough, slight metallic sheen |

Notes:

- All values are set on the **material instance**; the master material itself carries generic defaults (soil textures at `TileSize = 300`).
- `TileSize` is in Unreal world units (cm); with one voxel = 100 cm, textures tile every 2.56–3.6 voxels.
- Roughness values quoted are approximate averages from the source maps after scale/bias (before vertex-color variation).
- Emissive is derived from the processed base colour (see formula below), so only the bright fracture veins of Lava001 and the bright crystal bands of Onyx006 glow, with the rest staying dark. This makes uranium and philonite look distinct from the plain metals even under flat lighting.
- Gold/silver/copper keep a metallic base (`MetalScale = 1.0` on their real Metalness maps) so they require reflections to read properly; Lumen reflections + SkyAtmosphere/SkyLight provide that. In fallback/non-Lumen rendering they still read as tinted metals via specular highlights.

---

## 4. Master material design (`M_ExoMaster`)

### 4.1 Material settings

| Property | Value |
|---|---|
| Asset | `/Game/Materials/M_ExoMaster` |
| Material Domain | Surface |
| Blend Mode | `BLEND_OPAQUE` |
| Shading Model | `MSM_DEFAULT_LIT` |
| Two Sided | `False` |
| Opacity / Mask | not connected (fully opaque) |
| Usage flags | `UsedWithStaticMesh`, `UsedWithInstancedStaticMeshes` |
| Parameters | 5 TextureObject, 3 Vector, 11 Scalar |
| Expressions | 52 |
| Compiled stats (ExoWorld DX12/SM6, UE 5.9) | 152 vertex instructions, 332 pixel instructions, 2 samplers, 18 pixel texture samples, 0 UV scalars (a blank SM5 test commandlet reported 139 vertex / 417 pixel / 4 samplers / 18 samples) |

No UVs are used. World-space absolute position and vertex normal drive all texture projections, so chunks can be rebuilt or moved without UV seams and neighboring chunks tile seamlessly.

### 4.2 Engine material functions

The graph calls two stock engine material functions via `MaterialExpressionMaterialFunctionCall`:

| Function | Path | Inputs connected | Output used |
|---|---|---|---|
| `WorldAlignedTexture` | `/Engine/Functions/Engine_MaterialFunctions01/Texturing/WorldAlignedTexture` | `TextureObject` <- texture parameter; `TextureSize` <- `TileSize`; `WorldPosition` <- `WorldPosition.XYZ`; `World Space Normal` <- `VertexNormalWS` | `XYZ Texture` |
| `WorldAlignedNormal` | `/Engine/Functions/Engine_MaterialFunctions01/Texturing/WorldAlignedNormal` | `TextureObject` <- `NormalTex`; `TextureSize` <- `TileSize`; `WorldPosition` <- `WorldPosition.XYZ`; `Normal` <- `VertexNormalWS` | `XYZ Texture` (tangent-space, connected to `MP_NORMAL`) |

`WorldAlignedTexture` is instantiated four times (BaseColor, Roughness, AO, Metallic). `WorldAlignedNormal` is instantiated once with its `WorldSpace`, `ProjectionTransitionContrast` and `Use High Quality Normals` pins left at their function defaults; the engine selects its high-quality path automatically. `WorldPosition` is wired explicitly because the function input defaults to `(0,0,0)` when created from Python. `Export Float 4` on `WorldAlignedTexture` stays at its default (False).

### 4.3 Parameter reference

Texture parameters:

| Parameter | Type / sampler | Master default | Meaning |
|---|---|---|---|
| `BaseColorTex` | TextureObject, Color | `T_Soil_BC` | World-aligned sRGB albedo |
| `NormalTex` | TextureObject, Normal | `T_Soil_N` | World-aligned tangent-space normal (DirectX) |
| `RoughnessTex` | TextureObject, Linear Color | `T_Soil_R` | World-aligned roughness (R channel) |
| `AOTex` | TextureObject, Linear Color | `T_Soil_AO` | World-aligned AO map (R channel); white if none |
| `MetallicTex` | TextureObject, Linear Color | `T_ExoWhite` | World-aligned metalness (R channel); white if using scalar metallic, with `MetallicScale = 0` for non-metals |

Vector parameters (RGB, alpha unused):

| Parameter | Master default | Meaning |
|---|---|---|
| `TileSize` | (300, 300, 300) | World-space size in uu of one texture tile per axis |
| `BaseColorTint` | (1, 1, 1) | Linear colour multiplier applied after optional desaturation |
| `EmissiveTint` | (1, 1, 1) | Linear colour multiplier for the emissive output |

Scalar parameters:

| Parameter | Master default | Range (practical) | Meaning |
|---|---|---|---|
| `Desaturation` | 0.0 | 0..1 | 0 = keep source colour; 1 = pure luminance (used to recolour Lava001 / Onyx006) |
| `BaseColorGain` | 1.0 | 0..4+ | Linear brightness multiplier applied to processed albedo and emissive source |
| `VariationStrength` | 0.18 | 0..0.5 | Amplitude of per-vertex albedo variation driven by `VertexColor.G` |
| `BaseColorAOStrength` | 0.35 | 0..1 | How strongly `VertexColor.R` darkens albedo in crevices |
| `RoughnessScale` | 1.0 | 0..4 | Multiplier on roughness map |
| `RoughnessBias` | 0.0 | -0.5..1 | Additive roughness offset |
| `RoughnessVariation` | 0.06 | 0..0.5 | Additional roughness variation driven by `VertexColor.G` |
| `MetallicScale` | 0.0 | 0..1 | Multiplier on MetallicTex (1.0 for real metal maps) |
| `MetallicBias` | 0.0 | 0..1 | Additive metallic (e.g. 0.08 uranium, 0.15 philonite) |
| `VertexAOStrength` | 0.85 | 0..1 | How strongly `VertexColor.R` feeds the material AO output |
| `EmissiveStrength` | 0.0 | 0..20+ | Emissive multiplier (1.5 uranium, 1.8 philonite, 0 elsewhere) |

### 4.4 Graph equations

Let `T_*` be the world-aligned triplanar samples, `VC` the vertex colour, and `lum(x) = dot(x, (0.2126, 0.7152, 0.0722))`.

```text
baseSat        = lerp(T_Base.rgb, lum(T_Base.rgb), Desaturation)
processedColor = baseSat * BaseColorTint.rgb * BaseColorGain
variation      = lerp(1 - VariationStrength, 1 + VariationStrength, VC.G)
                 = 1 + (2*VC.G - 1) * VariationStrength
aoAlbedo       = lerp(1, VC.R, BaseColorAOStrength)

BaseColor      = processedColor * variation * aoAlbedo
Emissive       = processedColor * EmissiveTint.rgb * EmissiveStrength

Normal         = WorldAlignedNormal(NormalTex, TileSize, WorldPosition, VertexNormalWS).XYZ

Roughness      = saturate(T_R.r * RoughnessScale + RoughnessBias + (VC.G - 0.5) * RoughnessVariation)
Metallic       = saturate(T_M.r * MetallicScale + MetallicBias)
AO             = saturate(T_AO.r * lerp(1, VC.R, VertexAOStrength))
```

Interpretation:

- **Albedo**: triplanar base colour first optionally desaturated, then tinted/gained, then modulated by vertex variation and crevice AO. AO map is **not** multiplied into albedo (only the material AO pin), avoiding double-darkening; vertex AO does both a gentle albedo darkening and the AO output.
- **Roughness**: scale/bias then perturbed by vertex variation. With `RoughnessVariation = 0.10`, `VC.G` in `[0,1]` shifts roughness by ±0.05 around the base. This breaks up uniform reflections on metals and adds micro-contrast on rock/soil.
- **Metallic**: map × scale + bias, saturated. Non-metals have `MetallicTex = T_ExoWhite` and `MetallicScale = 0.0`, giving exactly 0 metallic.
- **Emissive**: only the processed, unoccluded base colour glows (before vertex variation/AO), so dark fissures stay dark and bright veins/bands glow. The processed colour already includes `Desaturation`, `BaseColorTint` and `BaseColorGain`, so the glow colour follows the material's recolouring. The emissive is **not** masked again by `AOTex`, so metal-fracture glow cannot be accidentally extinguished by missing metal AO.
- **Normal**: world-aligned triplanar tangent-space normal directly into `MP_NORMAL`. No vertex normal modification; SDF mesher normals remain the geometric base.

### 4.5 Vertex colour contract

| Channel | Meaning | Convention | Effect in `M_ExoMaster` |
|---|---|---|---|
| **R** | Ambient occlusion | `1.0` = fully open, `0.0` = fully occluded | Material AO via `lerp(1, R, VertexAOStrength)`; albedo darkening via `lerp(1, R, BaseColorAOStrength)` |
| **G** | Variation | `0.5` = neutral, range `[0,1]` | Albedo factor `1 + (2G - 1) * VariationStrength`; roughness offset `(G - 0.5) * RoughnessVariation` |
| **B** | Unused by the material | ignored | Reserved. (The current `ExoChunkMesher` writes an ore flag here; it has no visual effect on these materials.) |
| **A** | Unused | ignored | – |

The existing `ExoChunkMesher` already matches this contract: it writes `(Vtx.AO, MicroVariation(Vtx.Pos), IsOreMaterial ? 1 : 0, 1)`, with `Vtx.AO` clamped in `[AoTargetMin, 1]` and `MicroVariation` uniform in `[0,1]`.

If a ProceduralMesh section is built **without** vertex colours, Unreal supplies white `(1,1,1,1)`: AO becomes fully open and variation becomes `+VariationStrength` (about +16% albedo on soil). Always supply vertex colours for intended AO/variation. If you need to disable vertex AO for a special case, override `BaseColorAOStrength = 0` and `VertexAOStrength = 0` on a derived instance.

### 4.6 Editing / tuning in the editor

Open `/Game/Materials/M_ExoMaster`; the graph is laid out left-to-right by `MaterialEditingLibrary.layout_material_expressions` with comments-less standard nodes (no custom HLSL), so it remains editable. Parameter groups are not assigned; search by parameter name. All per-material tuning can be done by opening the `MI_*` asset and editing the 19 overrides without touching the master.

Common quick tweaks:

- **Bigger/smaller world tiles**: change `TileSize` on the instance (e.g. 400 for stone, 256 for ores).
- **More/less glow**: change `EmissiveStrength` on `MI_uranium` (1.5) / `MI_philonite` (1.8).
- **Wet / glossy look**: lower `RoughnessBias` by 0.1–0.2 and/or `RoughnessScale` by 0.15.
- **Less noisy variation**: lower `VariationStrength` and `RoughnessVariation`.

---

## 5. Import pipeline

### 5.1 Files and responsibilities

| Script | Runs with | Purpose |
|---|---|---|
| `Scripts/fetch_sourceart.py` | Legacy Python 3.12 (stdlib only) | Queries ambientCG API, downloads 10 x 2K-JPG zips into temp, extracts only needed maps into `SourceArt/Textures/<mat>/`, deletes zips, generates `common/T_ExoWhite.png` and `source_manifest.json` |
| `Scripts/import_assets.py` | Unreal Editor Python (`UnrealEditor-Cmd -run=pythonscript`) | Imports textures, builds `M_ExoMaster`, builds 10 MIs, creates startup map, saves, verifies existence |
| `Scripts/verify_assets.py` | Unreal Editor Python (read-only) | Checks asset existence, texture sizes/settings, master settings/params, MI parent and all 19 overrides per MI, map contents, and (with `-AllowCommandletRendering`) compiles the master |

### 5.2 Re-running from scratch

```powershell
# 1. (Optional) re-download / refresh CC0 source maps (only if SourceArt is missing or stale)
& 'C:\Users\vital\AppData\Local\Programs\Python\Python312\python.exe' `
    'C:\Users\vital\OneDrive\Desktop\ExoWorld\Scripts\fetch_sourceart.py'

# 2. Import / rebuild all textures, materials and the startup map (idempotent)
& 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' `
    'C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject' `
    -run=pythonscript `
    -script='C:\Users\vital\OneDrive\Desktop\ExoWorld\Scripts\import_assets.py' `
    -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput

# 3. Read-only verification
& 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' `
    'C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject' `
    -run=pythonscript `
    -script='C:\Users\vital\OneDrive\Desktop\ExoWorld\Scripts\verify_assets.py' `
    -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput
```

Add `-AllowCommandletRendering` to step 2 or 3 to get a renderer in the commandlet. This makes `MaterialEditingLibrary` actually compile `M_ExoMaster` and report error expressions and shader instruction stats. It is slower (engine shader warm-up, roughly 40–60 s first time) and produces a lot of engine `LogMaterial` compile output. Since the ExoWorld project uses DX12/SM6, the commandlet compiles both SM5/SM6 permutations; the master compiles clean.

### 5.3 Idempotency

`import_assets.py` is safe to re-run at any time:

- Textures are re-imported with `replace_existing=True`, `replace_existing_settings=True`, then re-configured and saved (no duplicate/assets with suffixes).
- `M_ExoMaster` is reused if it exists; `delete_all_material_expressions` clears the graph **on the same asset** so existing MI parent links stay valid, then the graph is rebuilt.
- Existing `MI_*` assets are reused, their parameter overrides cleared with `clear_all_material_instance_parameters`, parent reset, and all overrides re-applied before saving.
- `/Game/Maps/ExoWorld` is loaded if it exists; the script only spawns a `PlayerStart` when none is present, then saves.
- Expected assets are checked at the end; missing assets or compile errors cause a non-zero Python exception (commandlet exit code non-zero, with `[ExoWorld] Pipeline failed` in the log).

### 5.4 Running in a blank test project

If the ExoWorld game module has not been compiled yet, `UnrealEditor-Cmd` refuses to load the project with *"Could not find game module 'ExoWorld'"*. The same script can be validated in a blank UE 5.9 project (with `PythonScriptPlugin` and `EditorScriptingUtilities` enabled), pointing at the ExoWorld source art via an environment variable:

```powershell
$env:EXOWORLD_SOURCE_ART = 'C:\Users\vital\OneDrive\Desktop\ExoWorld\SourceArt'
& 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' `
    '<BlankProject>\BlankProject.uproject' -run=pythonscript `
    -script='C:\Users\vital\OneDrive\Desktop\ExoWorld\Scripts\import_assets.py' `
    -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput
```

Then copy the generated `<BlankProject>\Content\*` into `ExoWorld\Content\` (Maps, Materials, Textures). Asset paths are project-relative (`/Game/...`) and identical, so the copied assets work unchanged. This fallback was used for the initial generation while the C++ module was still being written; see section 9 for the verification results and any remaining project-level commandlet caveat.

### 5.5 Renderer / compile-check notes

- Without `-AllowCommandletRendering`, `MEL.get_material_error_expressions` / `get_statistics` raise `MaterialEditingLibrary: ... this editor has no renderer`. The pipeline catches that message and logs `[compile] /Game/Materials/M_ExoMaster: deferred ...`; all asset creation/saving still works.
- With `-AllowCommandletRendering`, textures may report a 32x32 async placeholder size when loaded in the same commandlet run. That is an Unreal texture-streaming placeholder, not the stored size; run `verify_assets.py` **without** that flag to confirm the stored `2048 x 2048` sizes. `verify_assets.py` tolerates the 32x32 placeholder only in renderer mode and says so in its output.

---

## 6. Startup map

`/Game/Maps/ExoWorld` is an otherwise empty level containing one `PlayerStart` at `(0, 0, 200)` with zero rotation. It is created by `LevelEditorSubsystem.new_level('/Game/Maps/ExoWorld')` and saved with `save_current_level()`.

- The world, lighting, sky, fog, and chunk actors are spawned at runtime by C++ (`AExoWorldEnvironment`, `AExoGameMode`, `UExoChunkSubsystem`), so no baked/static actors are required.
- `Config/DefaultEngine.ini` references `/Game/Maps/ExoWorld.ExoWorld` as editor/game/server default map.
- `PlayerStart` is only relevant if the game mode's default pawn spawning fallback is used; the location `(0, 0, 200)` is 200 uu above origin, above the generated terrain surface at spawn.

---

## 7. Integrator notes (C++ side)

1. **Material lookup** — already implemented in `ExoChunkSubsystem.cpp`: `/Game/Materials/MI_<key>.MI_<key>` for each canonical key. All 10 files are present, so the "Material instance ... not found; using engine fallback" warning should not occur.
2. **Vertex colours** — keep `ExoChunkMesher`'s current convention `(AO, variation, oreFlag, 1)`. R and G drive AO/variation; B is ignored by the current master (available if future materials need it).
3. **No UV dependency** — materials use world position, so mesh UV0 is irrelevant to rendering (the mesher can keep writing normalized UV0 for debug/other uses without effect). World-space triplanar produces continuous patterns across chunk boundaries and after chunk rebuilds.
4. **Dynamic overrides** — if the game wants runtime per-material tinting/emissive boosts, call `CreateDynamicMaterialInstance` on the chunk component or use `UMaterialInstanceDynamic::SetVectorParameterValue("BaseColorTint", ...)`, `SetScalarParameterValue("EmissiveStrength", ...)`, `SetScalarParameterValue("TileSize", ...)` etc. Parameter names are listed in section 4.3. Static MI overrides are preferred for performance.
5. **Debris meshes** — `ExoDebrisField.cpp` references `/Game/Meshes/SM_RockChunk_0..2` plus material slots. Those static meshes are **outside this graphics pipeline's deliverable** (this pipeline covers textures, materials and the map only). If no other agent supplies them, the debris field falls back to engine shapes per its own code; the material slots can use the same `MI_*` assets.
6. **Material Data Assets** — `/Game/Data/Materials/DA_*` overrides are Agent 3's registry task and are not created here. Their `Render.*` fields are gameplay/registry metadata; the visual material instances remain the `MI_*` assets above.

---

## 8. Lumen, lighting and exposure recommendations

### 8.1 Current project renderer settings (for reference)

From `Config/DefaultEngine.ini` (owned by the integrator/other agents; do not edit from graphics scripts):

- `r.DynamicGlobalIlluminationMethod = 1` (Lumen GI), `r.ReflectionMethod = 1` (Lumen reflections)
- `r.Shadow.Virtual.Enable = 1` (Virtual Shadow Maps)
- `r.AllowStaticLighting = False` → all lighting must be dynamic; do not bake lightmaps
- `r.Lumen.TraceMeshSDFs = 1`, `r.Lumen.HardwareRayTracing = False`, `r.RayTracing = False` → **software Lumen**
- `r.GenerateMeshDistanceFields = True`, `r.Nanite.ProjectEnabled = True`
- `r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange = True`, `r.DefaultFeature.AutoExposure = True`, Bloom on, Motion Blur off, Lens Flare off
- `r.AntiAliasingMethod = 4` (TSR), `r.VirtualTextures = True`, `r.Streaming.PoolSize = 3000`
- DX12, SM6 target (`PCD3D_SM6`), SM5 fallback compiled
- `r.VolumetricFog = 1`, SkyAtmosphere affects height fog

`AExoWorldEnvironment` already spawns `DirectionalLight` (movable, `10 lux`, warm `(1.0, 0.94, 0.84)`, `AtmosphereSunLight`, 4 cascades, 30,000 uu movable shadow distance, `CastVolumetricShadow`), `SkyAtmosphere`, `SkyLight` (movable, real-time capture, intensity `1.15`, cool dark lower hemisphere `(0.018, 0.024, 0.04)`), `ExponentialHeightFog` with volumetric fog, and an unbound `PostProcessVolume` (histogram auto exposure EV100 `-2..6`, bias 0, Bloom `0.35`, AO `0.6`, Vignette `0.3`, grain `0.15`, saturation/contrast `1.03`). The material values above were chosen to sit well under that preset; no extra lighting actors are required.

### 8.2 Lumen caveats for procedural voxel chunks

`UExoChunkMeshComponent` derives from `UProceduralMeshComponent` and chunk meshes are created/rebuilt dynamically at runtime. In Lumen's **software** tracing path (the current config):

- Lumen relies on **screen traces + Mesh Distance Fields / Surface Cache** for indirect diffuse and reflections. Runtime ProceduralMesh sections do **not** get per-mesh distance fields or Lumen cards, so off-screen GI/reflections from chunks are only approximated by the Global Distance Field (which also lacks those chunks unless they write into it) and by the skylight/fog ambience.
- Screen-space traces still give good short-range bounce/reflection on chunks that are on screen. The materials are authored to look complete even when off-screen bounce is limited: vertex AO + AO maps carry crevice darkening, roughness is fairly high on soil/sand/stone, and metals pick up `SkyAtmosphere` + sky light reflections.
- **If visual quality of off-screen GI/reflections on chunks matters and the target GPU supports hardware ray tracing:** enabling `r.Lumen.HardwareRayTracing=True` (and `r.RayTracing=True`) would let Lumen trace actual chunk triangles, since procedural mesh geometry can be traced by hardware RT. That is a Config-level decision outside this script's scope.
- **If staying on software Lumen:** avoid expecting coloured emissive bounce from philonite/uranium veins in dark caves (no Lumen surface cache for PMC). Add a small local point light per visible philonite/uranium cluster if the glow should illuminate surroundings; emissive + bloom still makes the material itself self-lit.
- **Alternative for maximum Lumen quality:** if chunks are converted to StaticMesh/Nanite or populated into an ISM/instanced static mesh at runtime, set `r.GenerateMeshDistanceFields=True` and mark meshes "Generate Mesh Distance Field"; Lumen software tracing then receives proper cards/SDF. This is an architectural change for the C++ side, not needed for Stage 1 visuals.

### 8.3 Exposure, bloom and emissive

- With daylight sun at `10 lux`, sky light `1.15`, and auto exposure EV100 `-2..6`, uranium (`EmissiveStrength = 1.5`) and philonite (`1.8`) will read as self-lit in shadow/caves and stay controlled in direct sun. If more obvious glow/bloom is desired:
  - raise `BloomIntensity` on the post process from `0.35` toward `0.6–0.8`, and/or
  - override `EmissiveStrength` on `MI_uranium` / `MI_philonite` to `3–6`.
  - Avoid pushing `EmissiveStrength` much above ~8 without checking auto-exposure; the emissive feeds Lumen/TSR and can wash out the nearby surface.
- The `EmissiveTint` was chosen so base albedo stays readable when bloom is on: uranium emits yellow-green `(0.95, 1.0, 0.10)`, philonite emits magenta-pink `(1.0, 0.28, 0.92)` over a purple base.
- For a darker alien mood, lower `SkyLightIntensity` (e.g. `0.6–0.9`) and/or exposure bias (`-0.3` to `-0.7`); bloom/emissive materials will naturally pop more. Do not reduce sun below ~5 lux if keeping `AutoExposureMaxEV100 = 6`, or daylight scenes may sit at the exposure floor.

### 8.4 Skylight / atmosphere

- Keep `SkyLight` on **Real Time Capture** with `SkyAtmosphere` (already set in `AExoWorldEnvironment`). A baked/captured cubemap would miss time-of-day changes and the alien sky. No Poly Haven HDRI is needed; if an HDRI is added for a custom skybox, use a CC0 Poly Haven HDRI and set it as the SkyLight's source with real-time capture off or as a sky sphere.
- Metallic materials (iron, copper, gold, silver, cobalt) reflect the sky strongly. A too-dark lower hemisphere will make metals read black from below; the current lower hemisphere tint `(0.018, 0.024, 0.04)` is a reasonable cool bounce. If metals look too dark in shadow, raise the lower hemisphere toward `(0.04, 0.045, 0.06)` or increase sky light intensity slightly before editing the metals.
- For sunset/night, tint the sun color and let `SkyAtmosphere` drive sky color; the tinted metals and emissive ores will remain distinguishable because their colours are baked into MI parameters, not just env reflections.

### 8.5 Fog, AO and anti-aliasing

- Volumetric fog at `FogDensity = 0.012`, `FogHeightFalloff = 0.2`, `CutoffDistance = 8000 uu` is compatible with the material setup; it attenuates distant triplanar detail gracefully. No material changes needed. If chunks show fog banding, reduce volumetric extinction scale rather than changing materials.
- Material AO pin (scene AO + vertex AO + AO map) is separate from post-process `AmbientOcclusionIntensity = 0.6` (screen-space AO). If crevices look too dark, lower the per-material `BaseColorAOStrength` (albedo darkening) first; `VertexAOStrength` affects only the indirect/AO pin.
- TSR (`AntiAliasingMethod = 4`) works well with triplanar textures because patterns are stable in world space (no UV swim). If distant sand shows shimmer, lower `TileSize` slightly or enable texture LOD bias? Not needed at 2K; the 2K source already provides 1024/512/256 mips.

### 8.6 Performance / quality tiers

- The master material is moderately heavy but reasonable for hero world chunks: **332 pixel instructions, 2 samplers, 18 pixel texture samples** in the ExoWorld DX12/SM6 compile (a blank SM5 commandlet test reported 417 pixel / 4 samplers / 18 samples). The 18 samples come from five triplanar lookups (4 x `WorldAlignedTexture` + 1 x `WorldAlignedNormal`). Because chunks use one section per material and only non-empty sections draw, typical chunks evaluate only a few materials.
- For low-end targets, create a cheaper child master that drops the Metallic and AO triplanar samples (scalar metallic, AO from vertex colour only), or derive `MI_*_Lite` instances with white AOTex/MetallicTex and rewire. This cuts pixel samples from 18 to ~12 and removes two triplanar projections. Do not change the existing `MI_*` assets unless the whole project can afford it.
- Texture pool `r.Streaming.PoolSize = 3000` fits all 49 textures easily; all 2K maps stream with mips. No virtual textures are required.

---

## 9. Verification results and known limitations

### 9.1 Verified pipeline runs

The pipeline was first validated end-to-end in a clean blank UE 5.9 project (`GraphTest`) using `EXOWORLD_SOURCE_ART` pointing at `ExoWorld/SourceArt`; the generated `Content` was copied into `ExoWorld/Content`. After the ExoWorld C++ module compiled, the same scripts were run directly against `ExoWorld.uproject`.

**Blank-project verification (no project module required):**

- Texture import: **48 material maps + 1 utility texture** imported, configured and saved; no failures. All material maps verified as stored `2048 x 2048`; BC sRGB true `TC_DEFAULT`, normals sRGB off `TC_NORMALMAP` with green flip off, data maps sRGB off `TC_DEFAULT`.
- Master material: `/Game/Materials/M_ExoMaster` created with 52 expressions and 19 parameters; compile with `-AllowCommandletRendering` returned **no error expressions** and stats `{num_vertex_shader_instructions: 139, num_pixel_shader_instructions: 417, num_samplers: 4, num_pixel_texture_samples: 18, num_uv_scalars: 0}` (blank project uses the SM5 editor shader platform).
- Material instances: 10/10 present, parent = `M_ExoMaster`, all texture/vector/scalar overrides match section 3.
- Map: `/Game/Maps/ExoWorld` exists with 1 actor, a `PlayerStart` at `(0, 0, 200)`.
- Unattended commandlet exit code: **0** in the blank project.

**ExoWorld project verification (after C++ module build):**

- `Scripts/import_assets.py` against `ExoWorld.uproject` (no renderer): log `Saved/Logs/ExoWorld_import_assets.log` shows all 48 material maps + `T_ExoWhite` refreshed, all 10 MIs rebuilt, map loaded with `PlayerStart` already present, `=== ExoWorld PBR asset pipeline: DONE in 2.7s (errors=0) ===`, and `LogPythonScriptCommandlet: Python script executed successfully`.
- `Scripts/verify_assets.py` without renderer (`Saved/Logs/ExoWorld_verify_assets_norender.log`): `RESULT: PASS - all expected assets, settings, parameters and map verified.` Stored texture sizes are `2048 x 2048` for all 48 material maps.
- `Scripts/verify_assets.py` with `-AllowCommandletRendering` (`Saved/Logs/ExoWorld_verify_assets.log`): `M_ExoMaster: OK, no error expressions`; stats `{num_vertex_shader_instructions: 152, num_pixel_shader_instructions: 332, num_samplers: 2, num_pixel_texture_samples: 18, num_uv_scalars: 0}` (DX12/SM6 editor shader platform); all 10 MIs verified; map verified; `RESULT: PASS`.
- **Process exit code caveat:** `UnrealEditor-Cmd` returns exit code **1** for these ExoWorld commandlet runs even though the Python commandlet reports `result 0` / "executed successfully" and verification passes. The only `Error:` entries in the engine's Warning/Error Summary are pre-existing config import errors owned by `Config/DefaultEngine.ini` (see 9.2). The blank project, with valid physics config, returns exit code 0 for the same scripts.

### 9.2 Project-level commandlet status and config caveat

- **Before the C++ module compiled:** the first project commandlet attempt exited with code 1 and logged *"Could not find game module 'ExoWorld'"* / `Не удалось найти игровой модуль 'ExoWorld'`. The blank-project route was used to generate content while the module was in progress.
- **After the module compiled:** the editor successfully loads `ExoWorld.uproject`, and both `import_assets.py` and `verify_assets.py` pass as described in 9.1.
- **Remaining non-graphics issue (Config-owned, not modified by this pipeline):** the engine log contains these two errors on every ExoWorld commandlet run:

  ```text
  LogObj: Error: LoadConfig (/Script/Engine.Default__PhysicsSettings): import failed for PhysicsPrediction in: False
  LogObj: Error: LoadConfig (/Script/Engine.Default__PhysicsSettings): import failed for DefaultDegreesOfFreedom in: Full
  ```

  They come from `[/Script/Engine.PhysicsSettings]` in `Config/DefaultEngine.ini`:
  `PhysicsPrediction=False` (UE 5.9 `FPhysicsSettings::PhysicsPrediction` is a struct `FPhysicsPredictionSettings`, so it expects `PhysicsPrediction=(bEnablePhysicsPrediction=False)` or omission) and `DefaultDegreesOfFreedom=Full` (the `ESettingsDOF::Type` enum value in UE 5.9 is `Full3D`, not `Full`). These errors are the only `Error:` entries in the Warning/Error Summary and make the process exit code 1 even though the Python commandlet result is 0 and all assets verify. Fixing or removing those two lines in `Config/DefaultEngine.ini` (by the config owner) should restore exit code 0; the graphics scripts do not need any change.

### 9.3 Known limitations / caveats

1. **No dedicated AO maps** exist in ambientCG metal sets, and none in Lava001/Onyx006; `T_ExoWhite` is used. Vertex AO (from `ExoChunkMesher`) still supplies crevice AO for those materials.
2. **Displacement maps** are imported as `_D` but unused by the shader; they are kept for future POM/tessellation or other pipelines.
3. **No rendered in-engine screenshot** was captured by this headless pipeline; look-dev tuning was based on the source maps, an offline linear-color preview, and shader compile verification. Open `/Game/Materials/MI_*` or run the game to review in-editor; all parameters are exposed for fast iteration.
4. **Procedural mesh / Lumen software tracing** caveat is described in section 8.2. This is an engine limitation, not a material error; screen traces and skylight keep the look coherent, and hardware RT or static-mesh conversion unlocks full Lumen GI/reflections.
5. **`SM_RockChunk_0..2`** debris meshes referenced by `ExoDebrisField.cpp` are outside this pipeline's scope and are not generated by `import_assets.py`.
6. **B channel**: `ExoChunkMesher` currently writes an ore flag in vertex-colour B while `M_ExoMaster` treats B as reserved/unused (per the graphics contract). This is harmless; if desired later, B can drive an ore-specific highlight by adding a B term to the master without changing the mesher.

---

## 10. Quick file reference

```text
ExoWorld/
  ASSET_SOURCES.md
  Docs/GRAPHICS.md
  Scripts/
    fetch_sourceart.py      # legacy Python 3.12: download CC0 ambientCG maps -> SourceArt/Textures
    import_assets.py        # UE 5.9 Python: textures + M_ExoMaster + MI_* + /Game/Maps/ExoWorld
    verify_assets.py        # UE 5.9 Python: read-only validation + optional compile check
  SourceArt/Textures/
    source_manifest.json
    common/T_ExoWhite.png
    soil/     Ground103_2K-JPG_{Color,NormalDX,Roughness,AmbientOcclusion,Displacement}.jpg
    sand/     Ground080_2K-JPG_{...}.jpg
    stone/    Rock030_2K-JPG_{...}.jpg
    iron/     Metal055A_2K-JPG_{Color,NormalDX,Roughness,Metalness,Displacement}.jpg
    copper/   Metal047B_2K-JPG_{...}.jpg
    gold/     Metal048C_2K-JPG_{...}.jpg
    silver/   Metal049A_2K-JPG_{...}.jpg
    uranium/  Lava001_2K-JPG_{Color,NormalDX,Roughness,Displacement}.jpg
    cobalt/   Metal061B_2K-JPG_{...}.jpg
    philonite/ Onyx006_2K-JPG_{Color,NormalDX,Roughness,Displacement}.jpg
  Content/
    Maps/ExoWorld.umap
    Materials/M_ExoMaster.uasset
    Materials/MI_{soil,sand,stone,iron,copper,gold,silver,uranium,cobalt,philonite}.uasset
    Textures/common/T_ExoWhite.uasset
    Textures/<material>/T_<Mat>_{BC,N,R,AO,M,D}.uasset
```

---

## Integrator note (final Stage 1 look-dev changes)

After the asset agent's verification, the integrator retuned three soft-rock materials and the lighting rig based on in-game screenshots:

* `MI_soil`: tint `(0.64, 0.68, 0.60)`, desaturation `0.15`, gain `0.92`, variation strength `0.22`.
* `MI_sand`: tint `(0.92, 0.88, 0.78)`, desaturation `0.05`, gain `1.0`.
* `MI_stone`: tint `(0.86, 0.92, 1.0)`, desaturation `0.20`, gain `1.35`, variation strength `0.22`.
* Re-run `Scripts/import_assets.py` after editing these values (the script is idempotent; 6–7 s with `-AllowCommandletRendering`, 0 errors).
* `AExoWorldEnvironment` now uses physical daylight: Directional Light `60000 lux`, auto exposure EV100 `8.5..15.5`, exposure compensation `-0.4`, fog density `0.0045`, sky light `1.0`. `r.EyeAdaptation.CachedLightingPreExposure=14.0` is set in `DefaultEngine.ini` to match Lumen's cached lighting range. Headlamp: 18000 cd, outer cone 46°, volumetric scattering 0.12. Foliage/clouds/HDRI are intentionally out of scope for Stage 1.
