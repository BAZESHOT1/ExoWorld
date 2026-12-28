# ExoWorld Asset Sources

All third-party visual assets used by the ExoWorld graphics pipeline are **CC0 1.0 Universal (public-domain dedication)** PBR texture sets from **ambientCG**. No attribution is legally required; the credits below are provided as good practice and for provenance.

- **Downloaded / verified:** 2026-12-27
- **Source site:** [ambientCG](https://ambientcg.com) ([license](https://ambientcg.com/license))
- **Author / publisher:** ambientCG (Lennart Demes and ambientCG contributors)
- **Archive format used:** 2K-JPG (`<Asset>_2K-JPG.zip`, 2048 x 2048 JPG maps)
- **Kept in repository:** only the extracted maps needed by the pipeline under `SourceArt/Textures/<material>/`; the large downloaded zip archives are deleted after extraction by `Scripts/fetch_sourceart.py`.
- **Fetcher:** `Scripts/fetch_sourceart.py` (stdlib only; talks to the ambientCG API for metadata/download links)
- **Source manifest:** `SourceArt/Textures/source_manifest.json`

## License terms (accurate summary)

### ambientCG — CC0 1.0 Universal

ambientCG states on its [license page](https://ambientcg.com/license) that **all ambientCG assets are provided under the Creative Commons CC0 1.0 Universal License**, covering both the downloadable asset files and the preview renders.

- You can copy, modify, distribute and perform the assets, even for commercial purposes, all without asking permission.
- You can include the raw files in your project, for example a video game.
- Credit is **not required**, but ambientCG suggests the optional credit line:
  `Created using <asset name> from ambientCG.com, licensed under the Creative Commons CC0 1.0 Universal License.`
- Full license text: <https://creativecommons.org/publicdomain/zero/1.0/>

### Poly Haven — CC0 1.0 Universal (not bundled in this drop)

Poly Haven states on its [license page](https://polyhaven.com/license) that **all HDRIs, textures and 3D models on the site are licensed under CC0 1.0**, effectively public domain:

- You can use the assets for any purpose, including commercial work.
- You do not need to give credit or attribution (although it is appreciated).
- You can redistribute them, share them, or include them in products you sell.

**No Poly Haven files are required by or bundled in the current ExoWorld graphics drop.** The runtime world is lit by `SkyAtmosphere` + `SkyLight` (see `Docs/GRAPHICS.md`), so no HDRI was needed. If an HDRI is desired later, any Poly Haven HDRI (for example [`kloofendal_48d_partly_cloudy_puresky`](https://polyhaven.com/a/kloofendal_48d_partly_cloudy_puresky), CC0) can be added without attribution. Poly Haven was also evaluated for soil/sand/rock; ambientCG was selected so every material shares one consistent 2K-JPG layout including DirectX normals, AO and Metalness where available.

## Third-party texture sets (ambientCG, CC0 1.0)

| Material | ambientCG asset | Author | License | Direct archive URL | Asset page | Extracted source maps (`SourceArt/Textures/<mat>/`) |
|---|---|---|---|---|---|---|
| `soil` | **Ground103** (brown dirt / earth / soil) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Ground103_2K-JPG.zip> | <https://ambientcg.com/a/Ground103> | `Ground103_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_AmbientOcclusion.jpg`, `_Displacement.jpg` |
| `sand` | **Ground080** (bright yellow/tan dune sand) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Ground080_2K-JPG.zip> | <https://ambientcg.com/a/Ground080> | `Ground080_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_AmbientOcclusion.jpg`, `_Displacement.jpg` |
| `stone` | **Rock030** (grey cliff / granite-like rock) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Rock030_2K-JPG.zip> | <https://ambientcg.com/a/Rock030> | `Rock030_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_AmbientOcclusion.jpg`, `_Displacement.jpg` |
| `iron` | **Metal055A** (iron metal) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Metal055A_2K-JPG.zip> | <https://ambientcg.com/a/Metal055A> | `Metal055A_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Metalness.jpg`, `_Displacement.jpg` |
| `copper` | **Metal047B** (aged/dirty copper metal) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Metal047B_2K-JPG.zip> | <https://ambientcg.com/a/Metal047B> | `Metal047B_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Metalness.jpg`, `_Displacement.jpg` |
| `gold` | **Metal048C** (impure, rough gold metal) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Metal048C_2K-JPG.zip> | <https://ambientcg.com/a/Metal048C> | `Metal048C_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Metalness.jpg`, `_Displacement.jpg` |
| `silver` | **Metal049A** (clean silver metal) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Metal049A_2K-JPG.zip> | <https://ambientcg.com/a/Metal049A> | `Metal049A_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Metalness.jpg`, `_Displacement.jpg` |
| `uranium` | **Lava001** (dark basalt with a glowing fracture network) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Lava001_2K-JPG.zip> | <https://ambientcg.com/a/Lava001> | `Lava001_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Displacement.jpg` |
| `cobalt` | **Metal061B** (cobalt metal) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Metal061B_2K-JPG.zip> | <https://ambientcg.com/a/Metal061B> | `Metal061B_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Metalness.jpg`, `_Displacement.jpg` |
| `philonite` | **Onyx006** (banded crystal/onyx with swirls) | ambientCG (Lennart Demes) | CC0 1.0 | <https://ambientcg.com/get?file=Onyx006_2K-JPG.zip> | <https://ambientcg.com/a/Onyx006> | `Onyx006_2K-JPG_Color.jpg`, `_NormalDX.jpg`, `_Roughness.jpg`, `_Displacement.jpg` |

### What each set is used for

| Material | Why this set was chosen | How the imported maps are used |
|---|---|---|
| **soil** | Ground103 is tagged `soil`, `dirt`, `earth`, `brown`, `rough`, `uneven`; reads immediately as natural topsoil. | Base colour, world-aligned normal, roughness, AO map; no metallic map (white fallback). Tile 300 uu. Warm soil tint + slight gain. |
| **sand** | Ground080 is tagged `sand`, `beach`, `yellow`; bright, clean dune sand clearly distinct from soil. | Base colour, normal, roughness, AO; no metallic map (white fallback). Tile 320 uu. Slight warm tint + gain. |
| **stone** | Rock030 is tagged `cliff`, `grey`, `rock`, `stone`, `wall`; large weathered fractures suit exposed voxel cliff faces and granite-like subsurface. | Base colour, normal, roughness, AO; no metallic map (white fallback). Tile 360 uu. Cool steel-grey tint + 1.55 gain. |
| **iron** | Metal055A is explicitly tagged `iron`, `metal`. | Base colour, normal, roughness, Metalness map; AO falls back to linear white. Tile 256 uu. Desaturated/neutralised to warm steel grey, roughness lifted to a raw metallic sheen. |
| **copper** | Metal047B is tagged `copper`, `dirty`, `metal`; aged copper has more mineral character than a mirror-clean copper. | Base colour, normal, roughness, Metalness map; AO white. Tile 256 uu. Warm copper tint + gain 1.65, roughness trimmed. |
| **gold** | Metal048C is tagged `gold`, `impure`, `rough`, `metal`; impure rough gold reads as a natural ore/metal rather than a polished mirror. | Base colour, normal, roughness, Metalness map; AO white. Tile 256 uu. Rich yellow-gold tint, desaturated 0.35, gain 1.05. |
| **silver** | Metal049A is tagged `silver`, `clean`, `metal`, `smooth`; clean silver stays distinct from grey stone and iron. | Base colour, normal, roughness, Metalness map; AO white. Tile 256 uu. Cool tint, roughness raised to ~0.19 so it does not mirror Lumen. |
| **uranium** | Lava001 provides a dark basalt host criss-crossed by bright fractures; its luminance is a natural emissive-vein mask once recoloured. | Base colour, normal, roughness; AO/metal fall back to linear white (plus `MetallicBias = 0.08`). Desaturated 1.0, recoloured toxic yellow-green (`0.70, 1.00, 0.10`), gain 2.0; emissive tint `0.95, 1.00, 0.10`, strength 1.5. |
| **cobalt** | Metal061B is explicitly tagged `cobalt`, `metal`; gives genuine cobalt metal response. | Base colour, normal, roughness, Metalness map; AO white. Desaturated 0.65 and tinted deep cobalt blue (`0.14, 0.34, 1.00`), gain 1.05. |
| **philonite** | Onyx006 is tagged `crystal`, `jewelery`, `magic`, `marble`, `onyx`; its flowing bands look like an alien crystal when stripped to luminance and recoloured. | Base colour, normal, roughness; AO/metal fall back to linear white (plus `MetallicBias = 0.15`). Desaturated 1.0, tinted purple-magenta (`0.72, 0.20, 1.00`), gain 2.10; emissive tint `1.00, 0.28, 0.92`, strength 1.80. |

All colour transformation is performed non-destructively in the UE material instances (`BaseColorTint`, `EmissiveTint`, `Desaturation`, `BaseColorGain`), not baked into the source JPGs. The original ambientCG maps are kept unmodified in `SourceArt/Textures/`.

## Missing maps and fallbacks

ambientCG metal sets do not ship an `AmbientOcclusion` map, and Lava001 / Onyx006 ship neither `AmbientOcclusion` nor `Metalness`. These are **not** missing downloads — they do not exist in the source archives. The pipeline therefore:

- imports only the maps that exist for each material (48 material textures total), and
- assigns `/Game/Textures/common/T_ExoWhite` (a generated 32 x 32 linear-white PNG) to the `AOTex` and/or `MetallicTex` parameters in those material instances.
- For `uranium` and `philonite`, metallic response is added through the `MetallicBias` scalar (0.08 and 0.15 respectively) while `MetallicScale` stays 0.

## Generated / project-authored assets

| Asset | Author | License | Purpose |
|---|---|---|---|
| `SourceArt/Textures/common/T_ExoWhite.png` | ExoWorld project (generated by `Scripts/fetch_sourceart.py`) | Project-owned; no third-party restrictions | 32 x 32 sRGB-off white default for absent AO/Metalness maps. Not a downloaded texture. |
| `/Game/Textures/common/T_ExoWhite` | ExoWorld pipeline (`Scripts/import_assets.py`) | Project-owned | Imported UE Texture2D version of the above. |
| `/Game/Textures/<mat>/T_<Mat>_{BC,N,R,AO,M,D}` | Derived from the ambientCG sets above | CC0 1.0 (inherits source) | Imported UE Texture2D maps (2048 x 2048; 48 material maps + 1 white). |
| `/Game/Materials/M_ExoMaster` | ExoWorld project (`Scripts/import_assets.py`) | Project-owned | World-aligned triplanar master material that consumes the textures and parameters. |
| `/Game/Materials/MI_soil`, `MI_sand`, `MI_stone`, `MI_iron`, `MI_copper`, `MI_gold`, `MI_silver`, `MI_uranium`, `MI_cobalt`, `MI_philonite` | ExoWorld project | Project-owned | Material instances loaded by `UExoChunkSubsystem::LoadRenderMaterials()` via `/Game/Materials/MI_<key>.MI_<key>`. |
| `/Game/Maps/ExoWorld` | ExoWorld project | Project-owned | Minimal startup map (empty level + `PlayerStart`) referenced by `Config/DefaultEngine.ini`. |

## Imported UE texture assets by material

All under `/Game/Textures/<material>/`:

| Material | Imported textures |
|---|---|
| `soil` | `T_Soil_BC`, `T_Soil_N`, `T_Soil_R`, `T_Soil_AO`, `T_Soil_D` |
| `sand` | `T_Sand_BC`, `T_Sand_N`, `T_Sand_R`, `T_Sand_AO`, `T_Sand_D` |
| `stone` | `T_Stone_BC`, `T_Stone_N`, `T_Stone_R`, `T_Stone_AO`, `T_Stone_D` |
| `iron` | `T_Iron_BC`, `T_Iron_N`, `T_Iron_R`, `T_Iron_M`, `T_Iron_D` (+ white AO fallback) |
| `copper` | `T_Copper_BC`, `T_Copper_N`, `T_Copper_R`, `T_Copper_M`, `T_Copper_D` (+ white AO fallback) |
| `gold` | `T_Gold_BC`, `T_Gold_N`, `T_Gold_R`, `T_Gold_M`, `T_Gold_D` (+ white AO fallback) |
| `silver` | `T_Silver_BC`, `T_Silver_N`, `T_Silver_R`, `T_Silver_M`, `T_Silver_D` (+ white AO fallback) |
| `uranium` | `T_Uranium_BC`, `T_Uranium_N`, `T_Uranium_R`, `T_Uranium_D` (AO + Metal white fallback, `MetallicBias = 0.08`) |
| `cobalt` | `T_Cobalt_BC`, `T_Cobalt_N`, `T_Cobalt_R`, `T_Cobalt_M`, `T_Cobalt_D` (+ white AO fallback) |
| `philonite` | `T_Philonite_BC`, `T_Philonite_N`, `T_Philonite_R`, `T_Philonite_D` (AO + Metal white fallback, `MetallicBias = 0.15`) |

See `Docs/GRAPHICS.md` for the material graph, parameter table, import instructions and lighting recommendations.

## Adding new assets / attribution policy

1. Add the asset id and material key to `ASSETS` in `Scripts/fetch_sourceart.py` and to `MATERIALS` in `Scripts/import_assets.py`.
2. Prefer CC0 sources (ambientCG, Poly Haven) and record source, author, license, direct URL and usage in this file.
3. Do not commit zip archives; keep only the extracted maps needed by the pipeline.
4. No attribution screen is required by the CC0 license; if the project later adds a credits screen, the optional credit line above may be used.
