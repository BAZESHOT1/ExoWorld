# -*- coding: utf-8 -*-
"""ExoWorld PBR asset pipeline (idempotent, Unreal Engine 5.9 editor Python).

What this script does
---------------------
1. Imports the CC0 ambientCG source maps from SourceArt/Textures/<mat>/ into
   /Game/Textures/<mat>/ as Texture2D assets (BC, N, R, AO, M, D).
   - BC is sRGB, Normal is TC_NORMALMAP (DirectX / green-down, no flip),
     R / AO / M / D are linear data maps.
   - Green turf layer textures: primary source is the user-owned PebblesStonePack
     (/Game/PebblesStonePack/Textures/T_Grass_4K_{Albedo,Normal,Roughness,AO}),
     then Fallback 1 Frostscape T_GroundGrass_{Basecolor,Normal,ORM}, then the CC0
     ambientCG Grass001 maps imported to /Game/Textures/turf/T_Turf_*.
   - UV2 = (Wetness, Submersion) drives wet darkening + roughness reduction on all MIs.
   - Missing AO/Metalness maps (several ambientCG metal sets have no AO, the
     lava/onyx sets have no AO and no Metalness) fall back to the generated
     linear-white asset /Game/Textures/common/T_ExoWhite.
2. Builds the world-aligned triplanar master material
   /Game/Materials/M_ExoMaster using the engine WorldAlignedTexture and
   WorldAlignedNormal material functions.
3. Builds one MaterialInstanceConstant per material:
   /Game/Materials/MI_soil, MI_sand, MI_stone, MI_iron, MI_copper, MI_gold,
   MI_silver, MI_uranium, MI_cobalt, MI_philonite.
4. Creates the minimal startup map /Game/Maps/ExoWorld with a PlayerStart.
5. Saves everything and verifies that every expected asset exists.

Run headless (from the project root / any directory):
  & 'D:\\Epic Games\\UE_5.9\\Engine\\Binaries\\Win64\\UnrealEditor-Cmd.exe' `
      'C:\\Users\\vital\\OneDrive\\Desktop\\ExoWorld\\ExoWorld.uproject' `
      -run=pythonscript -script='C:\\Users\\vital\\OneDrive\\Desktop\\ExoWorld\\Scripts\\import_assets.py' `
      -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput

Optional: append -AllowCommandletRendering to make UnrealEditor-Cmd create a
renderer so this script can compile-check M_ExoMaster through
MaterialEditingLibrary (slow first run because engine shaders are warmed).

Environment overrides (used when testing the script in a blank project):
  EXOWORLD_SOURCE_ART : absolute path to the SourceArt directory.
"""
from __future__ import annotations

import os
import time
import traceback
from pathlib import Path

import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()

TEX_ROOT = "/Game/Textures"
MAT_ROOT = "/Game/Materials"
MAP_PATH = "/Game/Maps/ExoWorld"
MAP_DIR = "/Game/Maps"
MAP_NAME = "ExoWorld"
WHITE_TEX_DIR = "/Game/Textures/common"
WHITE_TEX_NAME = "T_ExoWhite"
WHITE_TEX_PATH = f"{WHITE_TEX_DIR}/{WHITE_TEX_NAME}"

MASTER_NAME = "M_ExoMaster"
MASTER_PATH = f"{MAT_ROOT}/{MASTER_NAME}"

# Order is also the reporting order.
MATERIAL_ORDER = [
    "soil", "sand", "stone",
    "iron", "copper", "gold", "silver", "uranium", "cobalt", "philonite",
]

# Source file suffix inside SourceArt/Textures/<mat>/ -> UE asset suffix.
MAP_TOKENS = {
    "BC": "_Color.jpg",
    "N": "_NormalDX.jpg",
    "R": "_Roughness.jpg",
    "AO": "_AmbientOcclusion.jpg",
    "M": "_Metalness.jpg",
    "D": "_Displacement.jpg",
}

# Which maps are required for each material.
REQUIRED_MAPS = ("BC", "N", "R")

# Defaults for the Stage 2.6 turf blend + height/parallax "volume" + macro variation parameters.
# Every material entry in MATERIALS overrides the keys it needs (merged below).
MATERIAL_DEFAULTS = {
    # --- Static switches (derived in ensure_material_instance) ----------------
    "triplanar_base": True,            # UseTriplanarBase: soil/sand override False (planar top projection)
    "use_base_ao": False,              # UseBaseAO: sample AO map (default off: VC AO + cavity + turf AO)
    "use_height": True,                # UseHeight: height/parallax/cavity sampling (off on metals/ores)
    # --- Green turf layer (driven by UV1 = (Green, Dry) from ExoTurf) --------
    "turf_blend": 0.0,                 # TurfBlendStrength -> UseTurf = turf_blend > 0
    "turf_tile": 220.0,                # TurfTileSize (cm) for the planar turf layer (dense wet grassland)
    "turf_tint": (0.72, 1.02, 0.55),   # TurfTint: lush-green multiplier on turf base colour
    "turf_dry": (0.40, 0.31, 0.15),    # TurfDryColor: straw/dry tint pulled in by UV1.y
    "dry_tint": 0.45,                  # DryTintStrength: UV1.y * this -> dry blend amount (lower = greener)
    "turf_sat": 1.20,                  # TurfSaturation: saturation multiplier around luma (1 = neutral)
    "turf_rough_scale": 0.95,          # TurfRoughnessScale: multiplies turf roughness map
    # --- Wetness from UV2 = (Wetness, Submersion), Stage 3 hydrology -----------
    "wet_darkening": 0.62,             # WetDarkening: BaseColor multiplier at wetness = 1
    "wet_rough_scale": 0.85,           # WetRoughnessScale: Roughness multiplier at wetness = 1 (modest)
    "wet_min_roughness": 0.45,         # WetMinRoughness: hard roughness floor after wetness (anti-glare)
    "wet_desat": 0.12,                 # WetDesaturation: slight saturation loss on wet albedo
    "wet_strength": 1.0,               # WetnessStrength: scales UV2.x (0 = ignore wetness)
    # --- Height-map volume (Cavity + roughness relief + parallax) -----------
    "parallax": 4.0,                   # ParallaxDepthCm (cm), 0 disables the offset
    "height_relief": 1.0,              # HeightRelief: scales cavity/AO/roughness relief
    "cavity_strength": 0.35,           # CavityStrength: blend amount of the height cavity map
    "cavity_dark": 0.60,               # CavityDark: albedo multiplier at height 0 (recess)
    "cavity_bright": 1.08,             # CavityBright: albedo multiplier at height 1 (crest)
    "height_rough_var": 0.10,          # HeightRoughnessVariation: +/- roughness swing over height
    # --- Global enrich / anti-pale / anti-flat --------------------------------
    "normal_strength": 1.18,           # NormalStrength: normal contrast around (0,0,1) before normalize
    "macro_var": 0.16,                 # MacroVariation: +/- albedo multiplier from 2-sine world pattern
    "macro_rough": 0.10,               # MacroRoughnessVariation: +/- roughness swing of the macro pattern
}

# Turf layer sources (Stage 3).
# Primary: PebblesStonePack "PBR Wet Stony Grassland Material Pack" (user-owned, read-only,
# Content/PebblesStonePack/Textures, referenced in place - never re-imported):
#   T_Grass_4K_Albedo (sRGB), T_Grass_4K_Normal (normal map),
#   T_Grass_4K_Roughness (linear), T_Grass_4K_AO (linear); T_Grass_4K_Displacement exists but is
#   not sampled (sample budget). If a pack texture has wrong sRGB/compression settings a fixed
#   derived copy /Game/Textures/turf/T_Grass_4K_<key> is created instead.
# Fallback 1: Frostscape T_GroundGrass_{Basecolor,Normal,ORM} (packed ORM: R=AO, G=Roughness).
# Fallback 2: ambientCG Grass001 maps imported to /Game/Textures/turf/T_Turf_<suffix> (CC0).
PEBBLES_TURF_DIR = "/Game/PebblesStonePack/Textures"
PEBBLES_TURF_ASSETS = {
    "BC": f"{PEBBLES_TURF_DIR}/T_Grass_4K_Albedo",
    "N": f"{PEBBLES_TURF_DIR}/T_Grass_4K_Normal",
    "R": f"{PEBBLES_TURF_DIR}/T_Grass_4K_Roughness",
    "AO": f"{PEBBLES_TURF_DIR}/T_Grass_4K_AO",
}
PEBBLES_TURF_DISPLACEMENT = f"{PEBBLES_TURF_DIR}/T_Grass_4K_Displacement"
TURF_DERIVED_PREFIX = "T_Grass_4K_"
FROSTSCAPE_TURF_DIR = "/Game/Frostscape/Textures"
FROSTSCAPE_TURF_ASSETS = {
    "BC": f"{FROSTSCAPE_TURF_DIR}/T_GroundGrass_Basecolor",
    "N": f"{FROSTSCAPE_TURF_DIR}/T_GroundGrass_Normal",
    "ORM": f"{FROSTSCAPE_TURF_DIR}/T_GroundGrass_ORM",
}
TURF_SOURCE_DIR = "turf"
TURF_ASSET_ID = "Grass001"
TURF_ASSET_PREFIX = "T_Turf_"
TURF_DIR = f"{TEX_ROOT}/turf"
TURF_MAPS = ("BC", "N", "R", "AO", "D")
# Filled by resolve_turf_textures(): human-readable label of the turf source actually used.
TURF_ACTIVE_SOURCE = "unresolved"

# Per-material look development. All keys map directly to parameters on
# M_ExoMaster, see GROUND_AND_VOLUME.md for the rationale behind each value.
MATERIALS = {
    "soil": {
        "asset_id": "Ground103",
        # Static switches: UseTurf on (turf_blend > 0), UseTriplanarBase off (planar ground).
        "triplanar_base": False,
        "turf_blend": 1.00,
        "turf_tile": 220.0,
        "turf_tint": (0.70, 1.04, 0.52),
        "turf_dry": (0.40, 0.31, 0.15),
        "dry_tint": 0.42,
        "turf_sat": 1.22,
        "turf_rough_scale": 0.94,
        "parallax": 7.0,
        "height_relief": 1.05,
        "cavity_strength": 0.42,
        "cavity_dark": 0.56,
        "cavity_bright": 1.08,
        "height_rough_var": 0.14,
        "normal_strength": 1.28,
        "macro_var": 0.18,
        "macro_rough": 0.10,
        "tile": 300.0,
        "tint": (0.52, 0.44, 0.34),
        "desaturation": 0.10,
        "gain": 0.88,
        "rough_scale": 1.00,
        "rough_bias": 0.00,
        "rough_var": 0.10,
        "metal_scale": 0.00,
        "metal_bias": 0.00,
        "var_strength": 0.22,
        "bc_ao": 0.40,
        "vc_ao": 0.90,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "sand": {
        "asset_id": "Ground080",
        "triplanar_base": False,
        "turf_blend": 1.00,
        "turf_tile": 240.0,
        "turf_tint": (0.76, 1.00, 0.58),
        "turf_dry": (0.48, 0.38, 0.19),
        "dry_tint": 0.58,
        "turf_sat": 1.14,
        "turf_rough_scale": 0.94,
        "parallax": 4.0,
        "height_relief": 0.90,
        "cavity_strength": 0.32,
        "cavity_dark": 0.64,
        "cavity_bright": 1.05,
        "height_rough_var": 0.08,
        "normal_strength": 1.15,
        "macro_var": 0.14,
        "macro_rough": 0.08,
        "tile": 320.0,
        "tint": (0.90, 0.84, 0.70),
        "desaturation": 0.05,
        "gain": 0.94,
        "rough_scale": 0.95,
        "rough_bias": 0.00,
        "rough_var": 0.08,
        "metal_scale": 0.00,
        "metal_bias": 0.00,
        "var_strength": 0.14,
        "bc_ao": 0.30,
        "vc_ao": 0.85,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "stone": {
        "asset_id": "Rock030",
        # UseTriplanarBase on (cliffs), no turf, height triplanar; AO map off (vertex AO + cavity).
        "parallax": 9.0,
        "height_relief": 1.30,
        "cavity_strength": 0.62,
        "cavity_dark": 0.50,
        "cavity_bright": 1.16,
        "height_rough_var": 0.18,
        "normal_strength": 1.38,
        "macro_var": 0.20,
        "macro_rough": 0.12,
        "tile": 360.0,
        "tint": (0.84, 0.90, 1.00),
        "desaturation": 0.20,
        "gain": 1.32,
        "rough_scale": 1.05,
        "rough_bias": 0.02,
        "rough_var": 0.10,
        "metal_scale": 0.00,
        "metal_bias": 0.00,
        "var_strength": 0.22,
        "bc_ao": 0.45,
        "vc_ao": 0.95,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "iron": {
        "asset_id": "Metal055A",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 2.5,
        "height_relief": 0.75,
        "cavity_strength": 0.24,
        "cavity_dark": 0.66,
        "cavity_bright": 1.06,
        "height_rough_var": 0.08,
        "normal_strength": 1.15,
        "macro_var": 0.10,
        "macro_rough": 0.06,
        "tile": 256.0,
        "tint": (0.72, 0.74, 0.78),
        "desaturation": 0.35,
        "gain": 1.25,
        "rough_scale": 1.55,
        "rough_bias": 0.08,
        "rough_var": 0.10,
        "metal_scale": 1.00,
        "metal_bias": 0.00,
        "var_strength": 0.12,
        "bc_ao": 0.30,
        "vc_ao": 0.85,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "copper": {
        "asset_id": "Metal047B",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 3.0,
        "height_relief": 0.85,
        "cavity_strength": 0.28,
        "cavity_dark": 0.62,
        "cavity_bright": 1.10,
        "height_rough_var": 0.10,
        "normal_strength": 1.15,
        "macro_var": 0.10,
        "macro_rough": 0.06,
        "tile": 256.0,
        "tint": (1.00, 0.60, 0.38),
        "desaturation": 0.30,
        "gain": 1.65,
        "rough_scale": 0.85,
        "rough_bias": 0.00,
        "rough_var": 0.10,
        "metal_scale": 1.00,
        "metal_bias": 0.00,
        "var_strength": 0.10,
        "bc_ao": 0.25,
        "vc_ao": 0.85,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "gold": {
        "asset_id": "Metal048C",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 2.0,
        "height_relief": 0.65,
        "cavity_strength": 0.20,
        "cavity_dark": 0.72,
        "cavity_bright": 1.06,
        "height_rough_var": 0.06,
        "normal_strength": 1.05,
        "macro_var": 0.08,
        "macro_rough": 0.05,
        "tile": 256.0,
        "tint": (1.00, 0.78, 0.40),
        "desaturation": 0.35,
        "gain": 1.05,
        "rough_scale": 1.15,
        "rough_bias": 0.02,
        "rough_var": 0.08,
        "metal_scale": 1.00,
        "metal_bias": 0.00,
        "var_strength": 0.08,
        "bc_ao": 0.20,
        "vc_ao": 0.80,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "silver": {
        "asset_id": "Metal049A",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 2.0,
        "height_relief": 0.60,
        "cavity_strength": 0.18,
        "cavity_dark": 0.74,
        "cavity_bright": 1.05,
        "height_rough_var": 0.06,
        "normal_strength": 1.05,
        "macro_var": 0.08,
        "macro_rough": 0.05,
        "tile": 256.0,
        "tint": (0.82, 0.86, 0.93),
        "desaturation": 0.00,
        "gain": 0.92,
        "rough_scale": 2.40,
        "rough_bias": 0.12,
        "rough_var": 0.06,
        "metal_scale": 1.00,
        "metal_bias": 0.00,
        "var_strength": 0.06,
        "bc_ao": 0.20,
        "vc_ao": 0.80,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "uranium": {
        "asset_id": "Lava001",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 5.0,
        "height_relief": 1.05,
        "cavity_strength": 0.46,
        "cavity_dark": 0.58,
        "cavity_bright": 1.12,
        "height_rough_var": 0.12,
        "normal_strength": 1.20,
        "macro_var": 0.12,
        "macro_rough": 0.08,
        "tile": 280.0,
        "tint": (0.70, 1.00, 0.10),
        "desaturation": 1.00,
        "gain": 2.00,
        "rough_scale": 1.20,
        "rough_bias": 0.05,
        "rough_var": 0.10,
        "metal_scale": 0.00,
        "metal_bias": 0.08,
        "var_strength": 0.14,
        "bc_ao": 0.30,
        "vc_ao": 0.90,
        "emissive": 1.50,
        "emissive_tint": (0.95, 1.00, 0.10),
    },
    "cobalt": {
        "asset_id": "Metal061B",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 2.5,
        "height_relief": 0.75,
        "cavity_strength": 0.24,
        "cavity_dark": 0.66,
        "cavity_bright": 1.08,
        "height_rough_var": 0.08,
        "normal_strength": 1.10,
        "macro_var": 0.10,
        "macro_rough": 0.06,
        "tile": 256.0,
        "tint": (0.14, 0.34, 1.00),
        "desaturation": 0.65,
        "gain": 1.05,
        "rough_scale": 1.25,
        "rough_bias": 0.06,
        "rough_var": 0.10,
        "metal_scale": 1.00,
        "metal_bias": 0.00,
        "var_strength": 0.10,
        "bc_ao": 0.25,
        "vc_ao": 0.85,
        "emissive": 0.00,
        "emissive_tint": (1.00, 1.00, 1.00),
    },
    "philonite": {
        "asset_id": "Onyx006",
        "use_height": False,
        "wet_strength": 0.70,
        "wet_min_roughness": 0.35,
        "parallax": 4.0,
        "height_relief": 0.95,
        "cavity_strength": 0.40,
        "cavity_dark": 0.58,
        "cavity_bright": 1.14,
        "height_rough_var": 0.10,
        "normal_strength": 1.20,
        "macro_var": 0.12,
        "macro_rough": 0.08,
        "tile": 280.0,
        "tint": (0.72, 0.20, 1.00),
        "desaturation": 1.00,
        "gain": 2.10,
        "rough_scale": 2.20,
        "rough_bias": 0.03,
        "rough_var": 0.08,
        "metal_scale": 0.00,
        "metal_bias": 0.15,
        "var_strength": 0.16,
        "bc_ao": 0.30,
        "vc_ao": 0.90,
        "emissive": 1.80,
        "emissive_tint": (1.00, 0.28, 0.92),
    },
}

# Engine material functions used by M_ExoMaster.
WORLD_ALIGNED_TEX_PATH = "/Engine/Functions/Engine_MaterialFunctions01/Texturing/WorldAlignedTexture"
WORLD_ALIGNED_NORMAL_PATH = "/Engine/Functions/Engine_MaterialFunctions01/Texturing/WorldAlignedNormal"

_ERRORS: list[str] = []


def log(message: str) -> None:
    unreal.log(f"[ExoWorld] {message}")


def error(message: str) -> None:
    _ERRORS.append(message)
    unreal.log_error(f"[ExoWorld] {message}")


def asset_exists(path: str) -> bool:
    try:
        return bool(EAL.does_asset_exist(path))
    except Exception:
        return False


def load_asset_checked(path: str, expected_class=None):
    obj = EAL.load_asset(path)
    if obj is None:
        raise RuntimeError(f"Asset not found: {path}")
    if expected_class is not None and not isinstance(obj, expected_class):
        raise RuntimeError(f"Asset {path} is {type(obj).__name__}, expected {expected_class.__name__}")
    return obj


# ---------------------------------------------------------------------------
# 1. Textures
# ---------------------------------------------------------------------------

def configure_texture(tex: "unreal.Texture2D", kind: str) -> None:
    """Apply compression / color-space settings for a map kind.

    kind: BC (base color), N (tangent-space normal, DirectX convention),
          DATA (roughness / AO / metalness / displacement / utility white).
    """
    if kind == "BC":
        tex.set_editor_property("srgb", True)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("lod_group", unreal.TextureGroup.TEXTUREGROUP_WORLD)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)
    elif kind == "N":
        # ambientCG NormalDX maps are DirectX style (green down), which is
        # exactly what Unreal expects: no green-channel flip.
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_NORMALMAP)
        tex.set_editor_property("lod_group", unreal.TextureGroup.TEXTUREGROUP_WORLD_NORMAL_MAP)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)
    else:
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("lod_group", unreal.TextureGroup.TEXTUREGROUP_WORLD)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)


def import_texture(source_file: Path, dest_dir: str, dest_name: str, kind: str) -> "unreal.Texture2D":
    if not source_file.is_file():
        raise RuntimeError(f"Source texture missing: {source_file}")
    asset_path = f"{dest_dir}/{dest_name}"

    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(source_file))
    task.set_editor_property("destination_path", dest_dir)
    task.set_editor_property("destination_name", dest_name)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    try:
        task.set_editor_property("async_", False)
    except Exception:
        pass

    ASSET_TOOLS.import_asset_tasks([task])

    tex = None
    try:
        tex = EAL.load_asset(asset_path)
    except Exception:
        tex = None
    if tex is None:
        try:
            objs = task.get_objects() or []
            for obj in objs:
                if isinstance(obj, unreal.Texture2D):
                    tex = obj
                    break
        except Exception:
            tex = None
    if tex is None or not isinstance(tex, unreal.Texture2D):
        raise RuntimeError(f"Texture import failed: {source_file} -> {asset_path} (imported={tex!r})")

    configure_texture(tex, kind)
    if not EAL.save_loaded_asset(tex, False):
        raise RuntimeError(f"Failed to save texture: {asset_path}")
    return tex


def find_source_map(folder: Path, suffix: str) -> Path | None:
    token = MAP_TOKENS[suffix]
    candidates = sorted(p for p in folder.glob(f"*{token}") if p.is_file())
    return candidates[0] if candidates else None


def import_all_textures(source_root: Path) -> dict[str, dict[str, "unreal.Texture2D"]]:
    textures_root = source_root / "Textures"
    if not textures_root.is_dir():
        raise RuntimeError(f"SourceArt textures directory not found: {textures_root}")

    EAL.make_directory(TEX_ROOT)
    EAL.make_directory(WHITE_TEX_DIR)

    white_src = textures_root / "common" / "T_ExoWhite.png"
    white = import_texture(white_src, WHITE_TEX_DIR, WHITE_TEX_NAME, "DATA")
    log(f"Imported utility texture {WHITE_TEX_PATH}")

    result: dict[str, dict[str, unreal.Texture2D]] = {}
    total = 0
    for mat in MATERIAL_ORDER:
        src_dir = textures_root / mat
        dest_dir = f"{TEX_ROOT}/{mat}"
        EAL.make_directory(dest_dir)
        cap = mat.capitalize()
        asset_prefix = f"T_{cap}_"
        maps: dict[str, unreal.Texture2D] = {}

        for suffix in ("BC", "N", "R", "AO", "M", "D"):
            src = find_source_map(src_dir, suffix)
            if src is None:
                if suffix in REQUIRED_MAPS:
                    raise RuntimeError(f"Required source map '{suffix}' ({MAP_TOKENS[suffix]}) missing in {src_dir}")
                continue
            kind = "BC" if suffix == "BC" else ("N" if suffix == "N" else "DATA")
            dest_name = f"{asset_prefix}{suffix}"
            tex = import_texture(src, dest_dir, dest_name, kind)
            maps[suffix] = tex
            total += 1
            log(f"  [{mat}] imported {dest_dir}/{dest_name} <- {src.name} ({kind})")

        # Validate source resolution.
        for suffix, tex in maps.items():
            try:
                sx, sy = tex.blueprint_get_size_x(), tex.blueprint_get_size_y()
                if sx != 2048 or sy != 2048:
                    log(f"WARNING: {mat}/{suffix} is {sx}x{sy}, expected 2048x2048")
            except Exception:
                pass
        result[mat] = maps

    # Fallback green-turf layer (ambientCG Grass001, CC0): SourceArt/Textures/turf ->
    # /Game/Textures/turf/T_Turf_*. Best-effort: missing source maps are logged and skipped
    # (the primary Frostscape T_GroundGrass assets are resolved separately in resolve_turf_textures()).
    turf_src = textures_root / TURF_SOURCE_DIR
    turf_maps: dict[str, unreal.Texture2D] = {}
    if not turf_src.is_dir():
        log(f"WARNING: fallback turf source directory not found: {turf_src} (Frostscape turf may still be used)")
    else:
        EAL.make_directory(TURF_DIR)
        for suffix in TURF_MAPS:
            src = find_source_map(turf_src, suffix)
            if src is None:
                log(f"WARNING: fallback turf source map '{suffix}' ({MAP_TOKENS[suffix]}) missing in {turf_src}")
                continue
            kind = "BC" if suffix == "BC" else ("N" if suffix == "N" else "DATA")
            dest_name = f"{TURF_ASSET_PREFIX}{suffix}"
            tex = import_texture(src, TURF_DIR, dest_name, kind)
            turf_maps[suffix] = tex
            total += 1
            log(f"  [turf] imported {TURF_DIR}/{dest_name} <- {src.name} ({kind})")
        for suffix, tex in turf_maps.items():
            try:
                sx, sy = tex.blueprint_get_size_x(), tex.blueprint_get_size_y()
                if sx != 2048 or sy != 2048:
                    log(f"WARNING: turf/{suffix} is {sx}x{sy}, expected 2048x2048")
            except Exception:
                pass
    result[TURF_SOURCE_DIR] = turf_maps

    log(f"Imported {total} material + fallback turf textures and 1 utility white texture.")
    return result


def _tex_props_summary(tex) -> str:
    try:
        srgb = bool(tex.get_editor_property("srgb"))
    except Exception:
        srgb = None
    try:
        comp = tex.get_editor_property("compression_settings")
        comp = str(comp).split(".")[-1] if comp is not None else "?"
    except Exception:
        comp = "?"
    try:
        sx, sy = tex.blueprint_get_size_x(), tex.blueprint_get_size_y()
    except Exception:
        sx = sy = 0
    return f"srgb={srgb}, compression={comp}, size={sx}x{sy}"


def _tex_settings_ok(tex, kind: str) -> bool:
    """True when sRGB/compression settings match the map kind (BC / N / DATA)."""
    try:
        srgb = bool(tex.get_editor_property("srgb"))
        comp = tex.get_editor_property("compression_settings")
    except Exception:
        return True
    if kind == "BC":
        return srgb and comp == unreal.TextureCompressionSettings.TC_DEFAULT
    if kind == "N":
        return (not srgb) and comp == unreal.TextureCompressionSettings.TC_NORMALMAP
    return (not srgb) and comp != unreal.TextureCompressionSettings.TC_NORMALMAP


def _derive_fixed_turf_texture(src_path: str, suffix: str, kind: str):
    """Duplicate a misconfigured pack texture into /Game/Textures/turf and apply the right settings."""
    dest_path = f"{TURF_DIR}/{TURF_DERIVED_PREFIX}{suffix}"
    try:
        EAL.make_directory(TURF_DIR)
        if asset_exists(dest_path):
            EAL.delete_asset(dest_path)
        dup = None
        try:
            dup = EAL.duplicate_asset(src_path, dest_path)
        except Exception:
            dup = None
        tex = dup if isinstance(dup, unreal.Texture2D) else None
        if tex is None and asset_exists(dest_path):
            tex = EAL.load_asset(dest_path)
        if not isinstance(tex, unreal.Texture2D):
            log(f"WARNING: could not duplicate misconfigured turf texture {src_path} -> {dest_path}; using pack asset as-is")
            return EAL.load_asset(src_path)
        configure_texture(tex, kind)
        if not EAL.save_loaded_asset(tex, False):
            log(f"WARNING: failed to save derived turf texture {dest_path}")
        log(f"Turf texture settings fixed via derived copy: {dest_path} ({kind}) [{_tex_props_summary(tex)}]")
        return tex
    except Exception as exc:  # noqa: BLE001
        log(f"WARNING: derive turf texture failed for {src_path}: {exc}; using pack asset as-is")
        return EAL.load_asset(src_path)


def resolve_turf_textures(imported_turf: dict[str, "unreal.Texture2D"]) -> dict[str, "unreal.Texture2D"]:
    """Pick the turf layer textures.

    Priority: PebblesStonePack T_Grass_4K (Albedo/Normal/Roughness/AO) -> Frostscape T_GroundGrass
    (Basecolor/Normal/ORM) -> ambientCG Grass001 fallback (T_Turf_*).
    Returns {"BC","N","R","AO"} for Pebbles/ambientCG, or {"BC","N","ORM"} for Frostscape.
    """
    global TURF_ACTIVE_SOURCE

    # 1) Primary: PebblesStonePack T_Grass_4K (referenced in place, never re-imported).
    found_p = {key: asset_exists(path) for key, path in PEBBLES_TURF_ASSETS.items()}
    if all(found_p.values()):
        kinds = {"BC": "BC", "N": "N", "R": "DATA", "AO": "DATA"}
        turf = {}
        log("Turf source: PebblesStonePack T_Grass_4K (Albedo/Normal/Roughness/AO), user-owned pack")
        for key, path in PEBBLES_TURF_ASSETS.items():
            tex = load_asset_checked(path, unreal.Texture2D)
            log(f"  turf[{key}] {path}: {_tex_props_summary(tex)}")
            if not _tex_settings_ok(tex, kinds[key]):
                log(f"WARNING: {path} settings are not ideal for {key} ({_tex_props_summary(tex)}); deriving fixed copy")
                tex = _derive_fixed_turf_texture(path, key, kinds[key])
            turf[key] = tex
        if asset_exists(PEBBLES_TURF_DISPLACEMENT):
            log(f"  turf[Displacement] {PEBBLES_TURF_DISPLACEMENT} available (not sampled: sample budget)")
        TURF_ACTIVE_SOURCE = "PebblesStonePack T_Grass_4K (Albedo/Normal/Roughness/AO), user-owned pack"
        return turf
    missing_p = [PEBBLES_TURF_ASSETS[k] for k in PEBBLES_TURF_ASSETS if not found_p[k]]
    log(f"WARNING: PebblesStonePack turf assets missing ({missing_p}); trying Frostscape T_GroundGrass")

    # 2) Fallback: Frostscape T_GroundGrass (packed ORM).
    found = {key: asset_exists(path) for key, path in FROSTSCAPE_TURF_ASSETS.items()}
    if all(found.values()):
        turf = {
            "BC": load_asset_checked(FROSTSCAPE_TURF_ASSETS["BC"], unreal.Texture2D),
            "N": load_asset_checked(FROSTSCAPE_TURF_ASSETS["N"], unreal.Texture2D),
            "ORM": load_asset_checked(FROSTSCAPE_TURF_ASSETS["ORM"], unreal.Texture2D),
        }
        TURF_ACTIVE_SOURCE = "Frostscape T_GroundGrass (Basecolor/Normal/ORM), user-owned pack"
        log(
            f"Turf source: {TURF_ACTIVE_SOURCE} -> "
            f"{FROSTSCAPE_TURF_ASSETS['BC']}, {FROSTSCAPE_TURF_ASSETS['N']}, {FROSTSCAPE_TURF_ASSETS['ORM']}"
        )
        return turf

    missing_fs = [path for key, path in FROSTSCAPE_TURF_ASSETS.items() if not found[key]]
    log(f"WARNING: Frostscape turf assets missing ({missing_fs}); falling back to ambientCG {TURF_ASSET_ID}")
    need = ("BC", "N", "R", "AO")
    missing_fb = [suffix for suffix in need if suffix not in imported_turf]
    if missing_fb:
        raise RuntimeError(
            f"No usable turf textures: Frostscape missing {missing_fs} and ambientCG fallback missing "
            f"{[MAP_TOKENS[s] for s in missing_fb]} in SourceArt/Textures/{TURF_SOURCE_DIR}. "
            "Run Scripts/fetch_sourceart.py turf."
        )
    TURF_ACTIVE_SOURCE = f"ambientCG {TURF_ASSET_ID} fallback (/Game/Textures/turf/T_Turf_*, CC0)"
    log(f"Turf source: {TURF_ACTIVE_SOURCE}")
    return {
        "BC": imported_turf["BC"],
        "N": imported_turf["N"],
        "R": imported_turf["R"],
        "AO": imported_turf["AO"],
    }


# ---------------------------------------------------------------------------
# 2. Master material
# ---------------------------------------------------------------------------

class MaterialGraph:
    """Small helper around MaterialEditingLibrary with strict error checks."""

    def __init__(self, material: "unreal.Material"):
        self.material = material

    def expr(self, class_suffix: str, x: int, y: int, **properties):
        cls = getattr(unreal, f"MaterialExpression{class_suffix}")
        node = MEL.create_material_expression(self.material, cls, x, y)
        if node is None:
            raise RuntimeError(f"create_material_expression failed for MaterialExpression{class_suffix}")
        for key, value in properties.items():
            try:
                node.set_editor_property(key, value)
            except Exception as exc:
                raise RuntimeError(f"Failed to set MaterialExpression{class_suffix}.{key}: {exc}") from exc
        return node

    def connect(self, from_node, from_output: str, to_node, to_input: str) -> None:
        ok = MEL.connect_material_expressions(from_node, from_output, to_node, to_input)
        if not ok:
            raise RuntimeError(
                f"connect_material_expressions failed: "
                f"{from_node.get_name()}[{from_output!r}] -> {to_node.get_name()}[{to_input!r}]"
            )

    def to_property(self, from_node, from_output: str, material_property) -> None:
        ok = MEL.connect_material_property(from_node, from_output, material_property)
        if not ok:
            raise RuntimeError(
                f"connect_material_property failed: {from_node.get_name()}[{from_output!r}] -> {material_property}"
            )


def _sample_color():
    return unreal.MaterialSamplerType.SAMPLERTYPE_COLOR


def _sample_linear():
    return unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR


def _sample_normal():
    return unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL


def renderer_available() -> bool:
    """Best-effort check for an editor renderer before touching compile APIs.

    MaterialEditingLibrary.recompile_material / get_material_error_expressions
    log an engine warning and raise when a commandlet has no renderer. Checking
    the command line first keeps no-renderer logs clean.
    """
    try:
        cmd = unreal.SystemLibrary.get_command_line()
    except Exception:
        return True  # unknown -> let the compile call try/catch decide
    if "-AllowCommandletRendering" in cmd:
        return True
    if "-run=" in cmd or "-nullrhi" in cmd:
        return False
    return True  # interactive editor / GUI Python has a renderer


def build_master_material(material: "unreal.Material", default_tex: dict[str, "unreal.Texture2D"],
                          default_white: "unreal.Texture2D",
                          turf: dict[str, "unreal.Texture2D"]) -> list[str]:
    """(Re)build the whole M_ExoMaster graph. Returns compile-check error strings.

    Stage 2.6 optimised + richer world material. Five static switches (StaticBoolParameter driving
    plain StaticSwitch nodes; set per MI with set_material_instance_static_switch_value):
      UseTurf           - soil/sand only: planar turf BC/N/(R+AO|ORM) layers, 0 otherwise
      UseBaseAO         - sample the material AO map (soil/sand/stone); off = 1 (vertex AO + cavity)
      UseMetalTex       - sample the material metalness map (metal MIs); off = 1 * scale + bias
      UseTriplanarBase  - triplanar base+height sampling (stone/ores/metals) vs single-sample
                          top-projected planar sampling (soil/sand, mostly horizontal ground)
      UseHeight         - sample HeightTex for parallax + cavity/AO/roughness relief; off = flat
    Master defaults mirror the soil profile (turf on, planar base, AO on, metal off, height on).
    """
    # Start from a clean graph so re-running the script is idempotent and
    # existing MIs keep a valid parent pointer to the same asset.
    MEL.delete_all_material_expressions(material)

    material.set_editor_property("blend_mode", unreal.BlendMode.BLEND_OPAQUE)
    material.set_editor_property("two_sided", False)
    material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_DEFAULT_LIT)
    material.set_editor_property("used_with_static_mesh", True)
    material.set_editor_property("used_with_instanced_static_meshes", True)

    g = MaterialGraph(material)

    # Engine material functions.
    fn_world_tex = unreal.load_asset(WORLD_ALIGNED_TEX_PATH)
    if not isinstance(fn_world_tex, unreal.MaterialFunction):
        raise RuntimeError(f"Engine material function missing: {WORLD_ALIGNED_TEX_PATH} (got {fn_world_tex!r})")

    # Shared inputs.
    wp = g.expr("WorldPosition", -4600, -2500)
    vn = g.expr("VertexNormalWS", -4600, -2300)
    vc = g.expr("VertexColor", -4600, 850)
    # UV1 = (Green, Dry) written by the mesher from ExoTurf::SampleFromNormal.
    tc1 = g.expr("TextureCoordinate", -4600, 2500, coordinate_index=1)

    soil_def = MATERIALS["soil"]
    tile_param = g.expr(
        "VectorParameter", -4600, -2200,
        parameter_name="TileSize",
        default_value=unreal.LinearColor(soil_def["tile"], soil_def["tile"], soil_def["tile"], 1.0),
    )
    turf_tile_param = g.expr(
        "VectorParameter", -4600, 2300,
        parameter_name="TurfTileSize",
        default_value=unreal.LinearColor(220.0, 220.0, 220.0, 1.0),
    )

    # Constants.
    c_zero = g.expr("Constant", -4500, -2100, r=0.0)
    c_one = g.expr("Constant", -4500, 1650, r=1.0)
    c_half = g.expr("Constant", -4500, 1800, r=0.5)
    c_one3 = g.expr("Constant3Vector", -4500, 1900, constant=unreal.LinearColor(1.0, 1.0, 1.0, 1.0))
    c_zero3 = g.expr("Constant3Vector", -4500, 2000, constant=unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    c_neutral_n3 = g.expr("Constant3Vector", -4500, 2100, constant=unreal.LinearColor(0.0, 0.0, 1.0, 1.0))

    # Static switches (bool parameters; master defaults = soil profile).
    sw_turf = g.expr("StaticBoolParameter", -4600, 2750, parameter_name="UseTurf", default_value=True)
    sw_ao = g.expr("StaticBoolParameter", -4600, 2860, parameter_name="UseBaseAO", default_value=False)
    sw_metal = g.expr("StaticBoolParameter", -4600, 2970, parameter_name="UseMetalTex", default_value=False)
    sw_tri = g.expr("StaticBoolParameter", -4600, 3080, parameter_name="UseTriplanarBase", default_value=False)
    sw_height = g.expr("StaticBoolParameter", -4600, 3190, parameter_name="UseHeight", default_value=True)

    def pick(sw_node, true_node, true_out: str, false_node, false_out: str, x: int, y: int):
        node = g.expr("StaticSwitch", x, y)
        g.connect(true_node, true_out, node, "True")
        g.connect(false_node, false_out, node, "False")
        g.connect(sw_node, "", node, "Value")
        return node

    def mask_channel(src_node, src_output: str, channel: str, x: int, y: int):
        mask = g.expr(
            "ComponentMask", x, y,
            r=(channel == "R"), g=(channel == "G"), b=(channel == "B"), a=(channel == "A"),
        )
        g.connect(src_node, src_output, mask, "")
        return mask

    def uv_planar(pos_node, tile_vec_node, x: int, y: int):
        # Top-projected world UV: (P.x, P.y) / TileSize  -> 1 texture sample instead of 3.
        xy = g.expr("ComponentMask", x, y, r=True, g=True, b=False, a=False)
        g.connect(pos_node, "", xy, "")
        tile_r = mask_channel(tile_vec_node, "RGB", "R", x, y + 80)
        div = g.expr("Divide", x + 170, y)
        g.connect(xy, "", div, "A")
        g.connect(tile_r, "", div, "B")
        return div

    def tex_param(name: str, tex, sampler, x: int, y: int):
        return g.expr("TextureObjectParameter", x, y, parameter_name=name, texture=tex, sampler_type=sampler)

    def planar_sample(tex_node, uv_node, x: int, y: int):
        sample = g.expr("TextureSample", x, y)
        g.connect(tex_node, "", sample, "TextureObject")
        g.connect(uv_node, "", sample, "Coordinates")
        return sample

    def wa_tex_call(tex_node, size_node, pos_node, x: int, y: int):
        call = g.expr("MaterialFunctionCall", x, y)
        call.set_material_function(fn_world_tex)
        g.connect(tex_node, "", call, "TextureObject")
        g.connect(size_node, "RGB", call, "TextureSize")
        g.connect(pos_node, "", call, "WorldPosition")
        g.connect(vn, "", call, "World Space Normal")
        return call

    # ---- Height / single-step parallax (gated by UseHeight) -----------------
    p_parallax = g.expr("ScalarParameter", -4550, -2700, parameter_name="ParallaxDepthCm", default_value=6.0)
    c_max_parallax = g.expr("Constant", -4100, -2280, r=16.0)
    height_tp = tex_param("HeightTex", default_tex.get("D") or default_white, _sample_linear(), -4500, -2380)
    uv_base_wp = uv_planar(wp, tile_param, -4350, -2280)
    height_tri = wa_tex_call(height_tp, tile_param, wp, -3600, -2450)
    height_planar = planar_sample(height_tp, uv_base_wp, -3600, -2280)
    height_pos_sel = pick(sw_tri, height_tri, "XYZ Texture", height_planar, "RGB", -3050, -2380)
    h_true = mask_channel(height_pos_sel, "", "R", -2850, -2380)
    h0 = pick(sw_height, h_true, "", c_half, "", -2700, -2380)

    cam_vec = g.expr("CameraVectorWS", -4500, -2840)
    # TangentView = normalize(CameraVector - N * dot(CameraVector, N))
    ndotv = g.expr("DotProduct", -4200, -2840)
    g.connect(cam_vec, "", ndotv, "A")
    g.connect(vn, "", ndotv, "B")
    n_proj = g.expr("Multiply", -3950, -2720)
    g.connect(vn, "", n_proj, "A")
    g.connect(ndotv, "", n_proj, "B")
    tv_raw = g.expr("Subtract", -3750, -2800)
    g.connect(cam_vec, "", tv_raw, "A")
    g.connect(n_proj, "", tv_raw, "B")
    tv_norm = g.expr("Normalize", -3550, -2800)
    g.connect(tv_raw, "", tv_norm, "")

    # OffsetCm = clamp(H * ParallaxDepthCm, 0, 16); P = WP - TangentView * OffsetCm.
    par_mul = g.expr("Multiply", -4000, -2500)
    g.connect(h0, "", par_mul, "A")
    g.connect(p_parallax, "", par_mul, "B")
    par_clamp = g.expr("Clamp", -3800, -2450)
    g.connect(par_mul, "", par_clamp, "Input")
    g.connect(c_zero, "", par_clamp, "Min")
    g.connect(c_max_parallax, "", par_clamp, "Max")
    par_offset = g.expr("Multiply", -3600, -2620)
    g.connect(tv_norm, "", par_offset, "A")
    g.connect(par_clamp, "", par_offset, "B")
    pos_shifted = g.expr("Subtract", -3350, -2300)
    g.connect(wp, "", pos_shifted, "A")
    g.connect(par_offset, "", pos_shifted, "B")
    parallax_pos = pick(sw_height, pos_shifted, "", wp, "", -3150, -2150)

    # Planar top-projected UVs at the parallax-offset position.
    uv_base_p = uv_planar(parallax_pos, tile_param, -3250, -1700)
    uv_turf_p = uv_planar(parallax_pos, turf_tile_param, -3250, 1700)

    # ---- Base PBR samplers (planar vs triplanar via UseTriplanarBase) --------
    def base_tex(name: str, tex, sampler, x: int, y: int):
        tp = tex_param(name, tex, sampler, x, y)
        pl = planar_sample(tp, uv_base_p, x + 530, y + 120)
        tri = wa_tex_call(tp, tile_param, parallax_pos, x + 530, y - 90)
        return pick(sw_tri, tri, "XYZ Texture", pl, "RGB", x + 900, y)

    def base_normal(name: str, tex, x: int, y: int):
        # Cheaper than WorldAlignedNormal (which costs ~6 samples triplanar): sample the normal map
        # through WorldAlignedTexture (3 samples) / planar (1 sample). The blended RGB tangent-space
        # normal is normalised later together with the contrast boost.
        tp = tex_param(name, tex, _sample_normal(), x, y)
        pl = planar_sample(tp, uv_base_p, x + 530, y + 120)
        tri = wa_tex_call(tp, tile_param, parallax_pos, x + 530, y - 90)
        return pick(sw_tri, tri, "XYZ Texture", pl, "RGB", x + 900, y)

    base_color_fn = base_tex("BaseColorTex", default_tex["BC"], _sample_color(), -4200, -1400)
    base_rough_fn = base_tex("RoughnessTex", default_tex["R"], _sample_linear(), -4200, -1050)
    base_normal_fn = base_normal("NormalTex", default_tex["N"], -4200, -700)
    base_ao_fn = base_tex("AOTex", default_tex.get("AO") or default_white, _sample_linear(), -4200, -350)
    base_metal_fn = base_tex("MetallicTex", default_tex.get("M") or default_white, _sample_linear(), -4200, 0)

    # AO texture value (R), gated by UseBaseAO (off -> 1.0 for AO-less metal/ore MIs).
    ao_tex_val = mask_channel(base_ao_fn, "", "R", -3200, -350)
    ao_val = pick(sw_ao, ao_tex_val, "", c_one, "", -3000, -350)

    # Metallic texture value (R), gated by UseMetalTex (off -> 1.0, so metallic = bias when scale 0).
    metal_tex_val = mask_channel(base_metal_fn, "", "R", -3200, 0)
    metal_val = pick(sw_metal, metal_tex_val, "", c_one, "", -3000, 0)

    # ---- Turf samplers (planar only, gated by UseTurf -> 0 samples when off) --
    turf_bc_tp = tex_param("TurfBaseColorTex", turf["BC"], _sample_color(), -4300, 1350)
    turf_bc_raw = planar_sample(turf_bc_tp, uv_turf_p, -3750, 1350)
    turf_bc_val = pick(sw_turf, turf_bc_raw, "RGB", c_zero3, "", -3200, 1350)

    turf_n_tp = tex_param("TurfNormalTex", turf["N"], _sample_normal(), -4300, 1550)
    turf_n_raw = planar_sample(turf_n_tp, uv_turf_p, -3750, 1550)
    turf_n_val = pick(sw_turf, turf_n_raw, "RGB", c_neutral_n3, "", -3200, 1550)

    if "ORM" in turf:
        turf_orm_tp = tex_param("TurfORMTex", turf["ORM"], _sample_linear(), -4300, 1750)
        turf_orm_raw = planar_sample(turf_orm_tp, uv_turf_p, -3750, 1750)
        turf_orm_val = pick(sw_turf, turf_orm_raw, "RGB", c_one3, "", -3200, 1750)
        turf_r_g = mask_channel(turf_orm_val, "", "G", -2950, 1720)   # roughness = G
        turf_ao_g = mask_channel(turf_orm_val, "", "R", -2950, 1800)  # AO = R
    else:
        # ambientCG fallback: separate grayscale roughness + AO maps.
        turf_r_tp = tex_param("TurfRoughnessTex", turf["R"], _sample_linear(), -4300, 1750)
        turf_r_raw = planar_sample(turf_r_tp, uv_turf_p, -3750, 1750)
        turf_r_val = pick(sw_turf, turf_r_raw, "RGB", c_one3, "", -3200, 1750)
        turf_r_g = mask_channel(turf_r_val, "", "R", -2950, 1720)
        turf_ao_tp = tex_param("TurfAOTex", turf["AO"], _sample_linear(), -4300, 1920)
        turf_ao_raw = planar_sample(turf_ao_tp, uv_turf_p, -3750, 1920)
        turf_ao_val = pick(sw_turf, turf_ao_raw, "RGB", c_one3, "", -3200, 1920)
        turf_ao_g = mask_channel(turf_ao_val, "", "R", -2950, 1800)

    # ---- Wetness from UV2 = (Wetness, Submersion) - applies to ALL materials --
    # UV2 is written by the mesher (Stage 3 hydrology): R = surface wetness 0..1, G = submersion 0..1.
    # Soft smoothstep(WetMask*WetnessStrength; 0.15..0.85) keeps half-wet capillary fringes subtle;
    # roughness only drops modestly and never goes below WetMinRoughness (anti-glare: no white-hot
    # sun specular on wet banks; darkening + slight desaturation remain the main wet cue).
    tc2 = g.expr("TextureCoordinate", -4600, 3350, coordinate_index=2)
    wet_mask = mask_channel(tc2, "", "R", -4300, 3320)
    sub_mask = mask_channel(tc2, "", "G", -4300, 3400)
    p_wet_strength = g.expr("ScalarParameter", -4050, 3250, parameter_name="WetnessStrength", default_value=1.0)
    p_wet_dark = g.expr("ScalarParameter", -4050, 3330, parameter_name="WetDarkening", default_value=0.62)
    p_wet_rough = g.expr("ScalarParameter", -4050, 3410, parameter_name="WetRoughnessScale", default_value=0.85)
    p_wet_min = g.expr("ScalarParameter", -4050, 3490, parameter_name="WetMinRoughness", default_value=0.45)
    p_wet_desat = g.expr("ScalarParameter", -4050, 3570, parameter_name="WetDesaturation", default_value=0.12)
    wet_scaled = g.expr("Multiply", -3850, 3320)
    g.connect(wet_mask, "", wet_scaled, "A")
    g.connect(p_wet_strength, "", wet_scaled, "B")
    # wet = smoothstep(0.15, 0.85, saturate(wet_scaled))
    c_wet_lo = g.expr("Constant", -4300, 3460, r=0.15)
    c_wet_inv = g.expr("Constant", -4300, 3530, r=1.428571)
    c_two = g.expr("Constant", -4300, 3600, r=2.0)
    c_three = g.expr("Constant", -4300, 3670, r=3.0)
    wet_shift = g.expr("Subtract", -3850, 3460)
    g.connect(wet_scaled, "", wet_shift, "A")
    g.connect(c_wet_lo, "", wet_shift, "B")
    wet_norm = g.expr("Multiply", -3680, 3460)
    g.connect(wet_shift, "", wet_norm, "A")
    g.connect(c_wet_inv, "", wet_norm, "B")
    wet_t = g.expr("Saturate", -3500, 3460)
    g.connect(wet_norm, "", wet_t, "Input")
    wet_t2 = g.expr("Multiply", -3320, 3460)
    g.connect(wet_t, "", wet_t2, "A")
    g.connect(wet_t, "", wet_t2, "B")
    wet_2t = g.expr("Multiply", -3320, 3550)
    g.connect(wet_t, "", wet_2t, "A")
    g.connect(c_two, "", wet_2t, "B")
    wet_3m2t = g.expr("Subtract", -3140, 3550)
    g.connect(c_three, "", wet_3m2t, "A")
    g.connect(wet_2t, "", wet_3m2t, "B")
    wet = g.expr("Multiply", -2960, 3480)
    g.connect(wet_t2, "", wet, "A")
    g.connect(wet_3m2t, "", wet, "B")
    sub = g.expr("Saturate", -3680, 3400)
    g.connect(sub_mask, "", sub, "Input")
    # BaseColor wet factor = lerp(1, WetDarkening, wet) * lerp(1, 0.80, submerged)
    wet_dark_factor = g.expr("LinearInterpolate", -3480, 3300)
    g.connect(c_one, "", wet_dark_factor, "A")
    g.connect(p_wet_dark, "", wet_dark_factor, "B")
    g.connect(wet, "", wet_dark_factor, "Alpha")
    c_sub_dark = g.expr("Constant", -3680, 3480, r=0.80)
    sub_dark_factor = g.expr("LinearInterpolate", -3480, 3420)
    g.connect(c_one, "", sub_dark_factor, "A")
    g.connect(c_sub_dark, "", sub_dark_factor, "B")
    g.connect(sub, "", sub_dark_factor, "Alpha")
    wet_color_factor = g.expr("Multiply", -3280, 3350)
    g.connect(wet_dark_factor, "", wet_color_factor, "A")
    g.connect(sub_dark_factor, "", wet_color_factor, "B")
    # Roughness wet factor = lerp(1, WetRoughnessScale, wet)
    wet_rough_factor = g.expr("LinearInterpolate", -3480, 3540)
    g.connect(c_one, "", wet_rough_factor, "A")
    g.connect(p_wet_rough, "", wet_rough_factor, "B")
    g.connect(wet, "", wet_rough_factor, "Alpha")

    # ---- Base colour chain ---------------------------------------------------
    p_desat = g.expr("ScalarParameter", -3200, -1250, parameter_name="Desaturation", default_value=0.0)
    p_tint = g.expr(
        "VectorParameter", -3200, -1100,
        parameter_name="BaseColorTint", default_value=unreal.LinearColor(1.0, 1.0, 1.0, 1.0),
    )
    p_gain = g.expr("ScalarParameter", -3200, -930, parameter_name="BaseColorGain", default_value=1.0)

    desat = g.expr("Desaturation", -2800, -1400)
    g.connect(base_color_fn, "", desat, "Input")
    g.connect(p_desat, "", desat, "Fraction")

    mul_tint = g.expr("Multiply", -2620, -1400)
    g.connect(desat, "", mul_tint, "A")
    g.connect(p_tint, "RGB", mul_tint, "B")

    mul_gain = g.expr("Multiply", -2440, -1400)
    g.connect(mul_tint, "", mul_gain, "A")
    g.connect(p_gain, "", mul_gain, "B")

    # ---- Emissive chain (processed base colour * EmissiveTint * strength) -----
    p_em_tint = g.expr(
        "VectorParameter", -2800, -1700,
        parameter_name="EmissiveTint", default_value=unreal.LinearColor(1.0, 1.0, 1.0, 1.0),
    )
    p_em_strength = g.expr("ScalarParameter", -2800, -1550, parameter_name="EmissiveStrength", default_value=0.0)
    em_tint = g.expr("Multiply", -2440, -1650)
    g.connect(mul_gain, "", em_tint, "A")
    g.connect(p_em_tint, "RGB", em_tint, "B")
    em_final = g.expr("Multiply", -2260, -1650)
    g.connect(em_tint, "", em_final, "A")
    g.connect(p_em_strength, "", em_final, "B")
    g.to_property(em_final, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    # ---- Vertex colour variation / macro variation / AO factors --------------
    p_var = g.expr("ScalarParameter", -3200, 1280, parameter_name="VariationStrength", default_value=0.18)
    p_bc_ao = g.expr("ScalarParameter", -3200, 1430, parameter_name="BaseColorAOStrength", default_value=0.35)
    one_minus_var = g.expr("OneMinus", -2800, 1280)
    g.connect(p_var, "", one_minus_var, "Input")
    one_plus_var = g.expr("Add", -2800, 1360)
    g.connect(p_var, "", one_plus_var, "A")
    g.connect(c_one, "", one_plus_var, "B")
    lerp_var = g.expr("LinearInterpolate", -2600, 1320)
    g.connect(one_minus_var, "", lerp_var, "A")
    g.connect(one_plus_var, "", lerp_var, "B")
    g.connect(vc, "G", lerp_var, "Alpha")

    # albedo AO factor = lerp(1, VC.R, BaseColorAOStrength)
    lerp_bc_ao = g.expr("LinearInterpolate", -2600, 1480)
    g.connect(c_one, "", lerp_bc_ao, "A")
    g.connect(vc, "R", lerp_bc_ao, "B")
    g.connect(p_bc_ao, "", lerp_bc_ao, "Alpha")

    # Macro variation: cheap procedural 2-sine pattern from world XY (~8-9 m), no samples.
    p_macro_var = g.expr("ScalarParameter", -3200, 3350, parameter_name="MacroVariation", default_value=0.16)
    p_macro_rough = g.expr("ScalarParameter", -3200, 3500, parameter_name="MacroRoughnessVariation", default_value=0.10)
    wp_x = mask_channel(wp, "", "R", -4400, 3350)
    wp_y = mask_channel(wp, "", "G", -4400, 3430)
    c_mac_fx = g.expr("Constant", -4300, 3510, r=0.0011)
    c_mac_fy = g.expr("Constant", -4300, 3570, r=0.0013)
    c_mac_phase = g.expr("Constant", -4300, 3630, r=0.7)
    mac_in_x = g.expr("Multiply", -4100, 3350)
    g.connect(wp_x, "", mac_in_x, "A")
    g.connect(c_mac_fx, "", mac_in_x, "B")
    mac_y_mul = g.expr("Multiply", -4100, 3430)
    g.connect(wp_y, "", mac_y_mul, "A")
    g.connect(c_mac_fy, "", mac_y_mul, "B")
    mac_in_y = g.expr("Add", -3900, 3430)
    g.connect(mac_y_mul, "", mac_in_y, "A")
    g.connect(c_mac_phase, "", mac_in_y, "B")
    mac_sin_a = g.expr("Sine", -3700, 3350)
    g.connect(mac_in_x, "", mac_sin_a, "Input")
    mac_sin_b = g.expr("Sine", -3700, 3430)
    g.connect(mac_in_y, "", mac_sin_b, "Input")
    mac_prod = g.expr("Multiply", -3500, 3380)
    g.connect(mac_sin_a, "", mac_prod, "A")
    g.connect(mac_sin_b, "", mac_prod, "B")
    mac_scaled = g.expr("Multiply", -3320, 3380)
    g.connect(mac_prod, "", mac_scaled, "A")
    g.connect(c_half, "", mac_scaled, "B")
    mac01 = g.expr("Add", -3140, 3380)
    g.connect(c_half, "", mac01, "A")
    g.connect(mac_scaled, "", mac01, "B")
    # MacroTint = lerp(1 - MacroVariation, 1 + MacroVariation, mac01)
    mac_lo = g.expr("OneMinus", -2940, 3330)
    g.connect(p_macro_var, "", mac_lo, "Input")
    mac_hi = g.expr("Add", -2940, 3410)
    g.connect(p_macro_var, "", mac_hi, "A")
    g.connect(c_one, "", mac_hi, "B")
    macro_tint = g.expr("LinearInterpolate", -2740, 3370)
    g.connect(mac_lo, "", macro_tint, "A")
    g.connect(mac_hi, "", macro_tint, "B")
    g.connect(mac01, "", macro_tint, "Alpha")

    # ---- Height cavity / relief params ---------------------------------------
    p_height_relief = g.expr("ScalarParameter", -3200, 1800, parameter_name="HeightRelief", default_value=1.0)
    p_cavity_strength = g.expr("ScalarParameter", -3200, 1920, parameter_name="CavityStrength", default_value=0.38)
    p_cavity_dark = g.expr("ScalarParameter", -3200, 2040, parameter_name="CavityDark", default_value=0.60)
    p_cavity_bright = g.expr("ScalarParameter", -3200, 2160, parameter_name="CavityBright", default_value=1.08)
    p_height_rough = g.expr("ScalarParameter", -3200, 2280, parameter_name="HeightRoughnessVariation", default_value=0.10)

    cav_raw = g.expr("LinearInterpolate", -2750, 2080)
    g.connect(p_cavity_dark, "", cav_raw, "A")
    g.connect(p_cavity_bright, "", cav_raw, "B")
    g.connect(h0, "", cav_raw, "Alpha")

    cav_blend_mul = g.expr("Multiply", -2950, 1920)
    g.connect(p_cavity_strength, "", cav_blend_mul, "A")
    g.connect(p_height_relief, "", cav_blend_mul, "B")
    cav_blend = g.expr("Saturate", -2750, 1920)
    g.connect(cav_blend_mul, "", cav_blend, "Input")
    # Off when UseHeight is off (no height sample -> no cavity/relief).
    cav_blend_eff = pick(sw_height, cav_blend, "", c_zero, "", -2550, 1920)

    cav_factor = g.expr("LinearInterpolate", -2350, 2040)
    g.connect(c_one, "", cav_factor, "A")
    g.connect(cav_raw, "", cav_factor, "B")
    g.connect(cav_blend_eff, "", cav_factor, "Alpha")

    # ---- Turf masks (UV1) -----------------------------------------------------
    green_mask = mask_channel(tc1, "", "R", -4300, 2500)
    dry_mask = mask_channel(tc1, "", "G", -4300, 2580)
    p_turf_blend = g.expr("ScalarParameter", -4000, 2450, parameter_name="TurfBlendStrength", default_value=1.0)
    p_dry_tint = g.expr("ScalarParameter", -4000, 2530, parameter_name="DryTintStrength", default_value=0.45)
    p_turf_tint = g.expr(
        "VectorParameter", -4000, 2630,
        parameter_name="TurfTint", default_value=unreal.LinearColor(0.72, 1.02, 0.55, 1.0),
    )
    p_turf_dry = g.expr(
        "VectorParameter", -4000, 2770,
        parameter_name="TurfDryColor", default_value=unreal.LinearColor(0.40, 0.31, 0.15, 1.0),
    )
    p_turf_sat = g.expr("ScalarParameter", -4000, 2930, parameter_name="TurfSaturation", default_value=1.20)
    p_turf_rough_scale = g.expr("ScalarParameter", -4000, 3010, parameter_name="TurfRoughnessScale", default_value=0.95)

    green_scaled = g.expr("Multiply", -3700, 2450)
    g.connect(green_mask, "", green_scaled, "A")
    g.connect(p_turf_blend, "", green_scaled, "B")
    green_blend_calc = g.expr("Saturate", -3520, 2450)
    g.connect(green_scaled, "", green_blend_calc, "Input")
    green_blend = pick(sw_turf, green_blend_calc, "", c_zero, "", -3340, 2450)

    dry_scaled = g.expr("Multiply", -3700, 2530)
    g.connect(dry_mask, "", dry_scaled, "A")
    g.connect(p_dry_tint, "", dry_scaled, "B")
    dry_blend = g.expr("Saturate", -3520, 2530)
    g.connect(dry_scaled, "", dry_blend, "Input")

    # Turf albedo: saturation boost -> TurfTint -> dry lerp to TurfDryColor -> shade.
    p_desat_full = g.expr("Constant", -3700, 2830, r=1.0)
    turf_gray = g.expr("Desaturation", -3150, 2700)
    g.connect(turf_bc_val, "", turf_gray, "Input")
    g.connect(p_desat_full, "", turf_gray, "Fraction")
    turf_diff = g.expr("Subtract", -2970, 2700)
    g.connect(turf_bc_val, "", turf_diff, "A")
    g.connect(turf_gray, "", turf_diff, "B")
    turf_diff_sat = g.expr("Multiply", -2790, 2700)
    g.connect(turf_diff, "", turf_diff_sat, "A")
    g.connect(p_turf_sat, "", turf_diff_sat, "B")
    turf_sat = g.expr("Add", -2610, 2700)
    g.connect(turf_gray, "", turf_sat, "A")
    g.connect(turf_diff_sat, "", turf_sat, "B")

    turf_tinted = g.expr("Multiply", -2430, 2700)
    g.connect(turf_sat, "", turf_tinted, "A")
    g.connect(p_turf_tint, "RGB", turf_tinted, "B")

    turf_col_dry = g.expr("LinearInterpolate", -2250, 2740)
    g.connect(turf_tinted, "", turf_col_dry, "A")
    g.connect(p_turf_dry, "RGB", turf_col_dry, "B")
    g.connect(dry_blend, "", turf_col_dry, "Alpha")

    turf_mul_cav = g.expr("Multiply", -2070, 2740)
    g.connect(turf_col_dry, "", turf_mul_cav, "A")
    g.connect(cav_factor, "", turf_mul_cav, "B")
    turf_mul_macro = g.expr("Multiply", -1890, 2740)
    g.connect(turf_mul_cav, "", turf_mul_macro, "A")
    g.connect(macro_tint, "", turf_mul_macro, "B")
    turf_mul_var = g.expr("Multiply", -1710, 2740)
    g.connect(turf_mul_macro, "", turf_mul_var, "A")
    g.connect(lerp_var, "", turf_mul_var, "B")
    turf_shaded = g.expr("Multiply", -1530, 2740)
    g.connect(turf_mul_var, "", turf_shaded, "A")
    g.connect(lerp_bc_ao, "", turf_shaded, "B")

    # Base albedo: gain * variation * macro * vertexAO * cavity.
    bc_var = g.expr("Multiply", -2260, -1380)
    g.connect(mul_gain, "", bc_var, "A")
    g.connect(lerp_var, "", bc_var, "B")
    bc_var_macro = g.expr("Multiply", -2080, -1380)
    g.connect(bc_var, "", bc_var_macro, "A")
    g.connect(macro_tint, "", bc_var_macro, "B")
    bc_ao_factor = g.expr("Multiply", -1900, -1380)
    g.connect(lerp_bc_ao, "", bc_ao_factor, "A")
    g.connect(cav_factor, "", bc_ao_factor, "B")
    base_shaded = g.expr("Multiply", -1720, -1380)
    g.connect(bc_var_macro, "", base_shaded, "A")
    g.connect(bc_ao_factor, "", base_shaded, "B")

    bc_mixed = g.expr("LinearInterpolate", -1350, 1600)
    g.connect(base_shaded, "", bc_mixed, "A")
    g.connect(turf_shaded, "", bc_mixed, "B")
    g.connect(green_blend, "", bc_mixed, "Alpha")
    bc_final = pick(sw_turf, bc_mixed, "", base_shaded, "", -1170, 1600)
    # Stage 3 wetness: darken albedo where wet / submerged (all materials, after turf blend) and
    # desaturate slightly (wet soil/stone looks darker and a bit greyer, no bright specular boost here).
    bc_wet = g.expr("Multiply", -990, 1600)
    g.connect(bc_final, "", bc_wet, "A")
    g.connect(wet_color_factor, "", bc_wet, "B")
    wet_desat_amt = g.expr("Multiply", -900, 1700)
    g.connect(wet, "", wet_desat_amt, "A")
    g.connect(p_wet_desat, "", wet_desat_amt, "B")
    bc_wet_desat = g.expr("Desaturation", -810, 1600)
    g.connect(bc_wet, "", bc_wet_desat, "Input")
    g.connect(wet_desat_amt, "", bc_wet_desat, "Fraction")
    g.to_property(bc_wet_desat, "", unreal.MaterialProperty.MP_BASE_COLOR)

    # ---- Normal chain: tangent-space blend, contrast boost, normalize ---------
    p_normal_strength = g.expr("ScalarParameter", -3200, -560, parameter_name="NormalStrength", default_value=1.18)
    normal_mix_raw = g.expr("LinearInterpolate", -2000, -700)
    g.connect(base_normal_fn, "", normal_mix_raw, "A")
    g.connect(turf_n_val, "", normal_mix_raw, "B")
    g.connect(green_blend, "", normal_mix_raw, "Alpha")
    normal_mix = pick(sw_turf, normal_mix_raw, "", base_normal_fn, "", -1800, -700)
    normal_boost = g.expr("LinearInterpolate", -1600, -700)
    g.connect(c_neutral_n3, "", normal_boost, "A")
    g.connect(normal_mix, "", normal_boost, "B")
    g.connect(p_normal_strength, "", normal_boost, "Alpha")
    normal_norm = g.expr("Normalize", -1420, -700)
    g.connect(normal_boost, "", normal_norm, "")
    g.to_property(normal_norm, "", unreal.MaterialProperty.MP_NORMAL)

    # ---- Roughness chain -------------------------------------------------------
    p_rough_scale = g.expr("ScalarParameter", -3200, 120, parameter_name="RoughnessScale", default_value=1.0)
    p_rough_bias = g.expr("ScalarParameter", -3200, 250, parameter_name="RoughnessBias", default_value=0.0)
    p_rough_var = g.expr("ScalarParameter", -3200, 380, parameter_name="RoughnessVariation", default_value=0.06)

    base_rough_val = mask_channel(base_rough_fn, "", "R", -3200, 0)
    rough_mul = g.expr("Multiply", -2800, 120)
    g.connect(base_rough_val, "", rough_mul, "A")
    g.connect(p_rough_scale, "", rough_mul, "B")
    rough_add = g.expr("Add", -2620, 120)
    g.connect(rough_mul, "", rough_add, "A")
    g.connect(p_rough_bias, "", rough_add, "B")

    var_centered = g.expr("Subtract", -2800, 330)
    g.connect(vc, "G", var_centered, "A")
    g.connect(c_half, "", var_centered, "B")
    var_rough_mul = g.expr("Multiply", -2620, 330)
    g.connect(var_centered, "", var_rough_mul, "A")
    g.connect(p_rough_var, "", var_rough_mul, "B")
    rough_var_add = g.expr("Add", -2440, 260)
    g.connect(rough_add, "", rough_var_add, "A")
    g.connect(var_rough_mul, "", rough_var_add, "B")

    # macro roughness: (mac01 - 0.5) * MacroRoughnessVariation
    mac_centered = g.expr("Subtract", -2800, 520)
    g.connect(mac01, "", mac_centered, "A")
    g.connect(c_half, "", mac_centered, "B")
    mac_rough = g.expr("Multiply", -2620, 520)
    g.connect(mac_centered, "", mac_rough, "A")
    g.connect(p_macro_rough, "", mac_rough, "B")
    rough_macro_add = g.expr("Add", -2260, 380)
    g.connect(rough_var_add, "", rough_macro_add, "A")
    g.connect(mac_rough, "", rough_macro_add, "B")

    # height roughness relief = (0.5 - H0) * HeightRoughnessVariation * HeightRelief (0 when H0=0.5)
    rough_height_scale = g.expr("Multiply", -2800, 640)
    g.connect(p_height_rough, "", rough_height_scale, "A")
    g.connect(p_height_relief, "", rough_height_scale, "B")
    half_minus_h = g.expr("Subtract", -2800, 730)
    g.connect(c_half, "", half_minus_h, "A")
    g.connect(h0, "", half_minus_h, "B")
    rough_height_delta = g.expr("Multiply", -2620, 680)
    g.connect(half_minus_h, "", rough_height_delta, "A")
    g.connect(rough_height_scale, "", rough_height_delta, "B")
    rough_base = g.expr("Add", -2080, 440)
    g.connect(rough_macro_add, "", rough_base, "A")
    g.connect(rough_height_delta, "", rough_base, "B")

    # Turf roughness: ORM G * TurfRoughnessScale + 0.10 * DryBlend.
    turf_r_scaled = g.expr("Multiply", -2400, 1650)
    g.connect(turf_r_g, "", turf_r_scaled, "A")
    g.connect(p_turf_rough_scale, "", turf_r_scaled, "B")
    c_dry_rough = g.expr("Constant", -2600, 1850, r=0.10)
    dry_rough = g.expr("Multiply", -2380, 1800)
    g.connect(dry_blend, "", dry_rough, "A")
    g.connect(c_dry_rough, "", dry_rough, "B")
    turf_rough = g.expr("Add", -2200, 1700)
    g.connect(turf_r_scaled, "", turf_rough, "A")
    g.connect(dry_rough, "", turf_rough, "B")

    rough_mix_raw = g.expr("LinearInterpolate", -1900, 1200)
    g.connect(rough_base, "", rough_mix_raw, "A")
    g.connect(turf_rough, "", rough_mix_raw, "B")
    g.connect(green_blend, "", rough_mix_raw, "Alpha")
    rough_sel = pick(sw_turf, rough_mix_raw, "", rough_base, "", -1720, 1200)
    rough_sat = g.expr("Saturate", -1540, 1200)
    g.connect(rough_sel, "", rough_sat, "Input")
    # Stage 3 wetness: modest roughness reduction, then a hard floor (WetMinRoughness, >= 0.04)
    # so wet banks get a soft sheen instead of a mirror-like sun blowout.
    rough_wet = g.expr("Multiply", -1360, 1250)
    g.connect(rough_sat, "", rough_wet, "A")
    g.connect(wet_rough_factor, "", rough_wet, "B")
    c_rough_min = g.expr("Constant", -1360, 1340, r=0.04)
    rough_floor = g.expr("Max", -1270, 1400)
    g.connect(p_wet_min, "", rough_floor, "A")
    g.connect(c_rough_min, "", rough_floor, "B")
    rough_floored = g.expr("Max", -1180, 1280)
    g.connect(rough_wet, "", rough_floored, "A")
    g.connect(rough_floor, "", rough_floored, "B")
    rough_final = g.expr("Saturate", -1000, 1280)
    g.connect(rough_floored, "", rough_final, "Input")
    g.to_property(rough_final, "", unreal.MaterialProperty.MP_ROUGHNESS)

    # ---- Metallic chain --------------------------------------------------------
    p_metal_scale = g.expr("ScalarParameter", -3200, 700, parameter_name="MetallicScale", default_value=0.0)
    p_metal_bias = g.expr("ScalarParameter", -3200, 840, parameter_name="MetallicBias", default_value=0.0)
    metal_mul = g.expr("Multiply", -2700, 700)
    g.connect(metal_val, "", metal_mul, "A")
    g.connect(p_metal_scale, "", metal_mul, "B")
    metal_add = g.expr("Add", -2520, 700)
    g.connect(metal_mul, "", metal_add, "A")
    g.connect(p_metal_bias, "", metal_add, "B")
    metal_sat = g.expr("Saturate", -2340, 700)
    g.connect(metal_add, "", metal_sat, "Input")
    g.to_property(metal_sat, "", unreal.MaterialProperty.MP_METALLIC)

    # ---- Ambient occlusion chain ----------------------------------------------
    p_vc_ao = g.expr("ScalarParameter", -3200, 1080, parameter_name="VertexAOStrength", default_value=0.85)
    lerp_vc_ao = g.expr("LinearInterpolate", -2700, 1020)
    g.connect(c_one, "", lerp_vc_ao, "A")
    g.connect(vc, "R", lerp_vc_ao, "B")
    g.connect(p_vc_ao, "", lerp_vc_ao, "Alpha")

    ao_mul = g.expr("Multiply", -2440, 1000)
    g.connect(ao_val, "", ao_mul, "A")
    g.connect(lerp_vc_ao, "", ao_mul, "B")

    c_ao_min = g.expr("Constant", -3200, 1120, r=0.6)
    ao_height_raw = g.expr("LinearInterpolate", -2900, 1120)
    g.connect(c_ao_min, "", ao_height_raw, "A")
    g.connect(c_one, "", ao_height_raw, "B")
    g.connect(h0, "", ao_height_raw, "Alpha")
    ao_height = g.expr("LinearInterpolate", -2720, 1120)
    g.connect(c_one, "", ao_height, "A")
    g.connect(ao_height_raw, "", ao_height, "B")
    g.connect(cav_blend_eff, "", ao_height, "Alpha")
    ao_relief = g.expr("Multiply", -2260, 1000)
    g.connect(ao_mul, "", ao_relief, "A")
    g.connect(ao_height, "", ao_relief, "B")

    turf_ao_factor = g.expr("LinearInterpolate", -1900, 1450)
    g.connect(c_one, "", turf_ao_factor, "A")
    g.connect(turf_ao_g, "", turf_ao_factor, "B")
    g.connect(green_blend, "", turf_ao_factor, "Alpha")
    ao_mixed = g.expr("Multiply", -1720, 1100)
    g.connect(ao_relief, "", ao_mixed, "A")
    g.connect(turf_ao_factor, "", ao_mixed, "B")
    ao_sel = pick(sw_turf, ao_mixed, "", ao_relief, "", -1540, 1100)
    ao_sat = g.expr("Saturate", -1360, 1100)
    g.connect(ao_sel, "", ao_sat, "Input")
    g.to_property(ao_sat, "", unreal.MaterialProperty.MP_AMBIENT_OCCLUSION)

    # Cosmetic graph layout (editable in the Material Editor).
    try:
        MEL.layout_material_expressions(material)
        MEL.set_material_root_node_position(material, -200, 0)
    except Exception as exc:
        log(f"Graph layout skipped: {exc}")

    # Compile check. This requires a renderer (-AllowCommandletRendering);
    # without one UnrealEditor-Cmd raises a RuntimeError mentioning 'no renderer'.
    compile_errors: list[str] = []
    if not renderer_available():
        log(f"[compile] {MASTER_PATH}: deferred (commandlet has no renderer; add -AllowCommandletRendering to compile-check)")
        return compile_errors
    try:
        MEL.recompile_material(material)
        errs = MEL.get_material_error_expressions(material) or []
        if errs:
            compile_errors = [str(e) for e in errs]
            error(f"{MASTER_PATH} compile errors: {compile_errors}")
        else:
            log(f"[compile] {MASTER_PATH}: OK (no error expressions)")
            try:
                stats = MEL.get_statistics(material)
                log(f"[compile] {MASTER_PATH} stats: {stats}")
            except Exception as stats_exc:
                log(f"[compile] stats unavailable: {stats_exc}")
    except RuntimeError as exc:
        if "no renderer" in str(exc).lower():
            log(f"[compile] {MASTER_PATH}: deferred (commandlet has no renderer; add -AllowCommandletRendering to compile-check)")
        else:
            compile_errors = [str(exc)]
            error(f"{MASTER_PATH} compile check failed: {exc}")
    except Exception as exc:  # noqa: BLE001
        compile_errors = [str(exc)]
        error(f"{MASTER_PATH} compile check failed: {exc}")

    # Per-profile synchronous shader stats (master is recompiled synchronously, unlike MI previews).
    # Restores the master's default switch profile (soil) before returning.
    if not compile_errors and renderer_available():
        try:
            sw_nodes = {
                "UseTurf": sw_turf, "UseBaseAO": sw_ao, "UseMetalTex": sw_metal,
                "UseTriplanarBase": sw_tri, "UseHeight": sw_height,
            }
            defaults = {name: bool(node.get_editor_property("default_value")) for name, node in sw_nodes.items()}
            profiles = {
                "turf_soil": {"UseTurf": True, "UseBaseAO": False, "UseMetalTex": False, "UseTriplanarBase": False, "UseHeight": True},
                "stone": {"UseTurf": False, "UseBaseAO": False, "UseMetalTex": False, "UseTriplanarBase": True, "UseHeight": True},
                "metal": {"UseTurf": False, "UseBaseAO": False, "UseMetalTex": True, "UseTriplanarBase": True, "UseHeight": False},
                "ore": {"UseTurf": False, "UseBaseAO": False, "UseMetalTex": False, "UseTriplanarBase": True, "UseHeight": False},
            }
            for pname, vals in profiles.items():
                for name, node in sw_nodes.items():
                    node.set_editor_property("default_value", bool(vals[name]))
                MEL.recompile_material(material)
                perrs = MEL.get_material_error_expressions(material) or []
                if perrs:
                    log(f"[compile] profile {pname}: ERRORS {[str(e) for e in perrs]}")
                    continue
                pst = MEL.get_statistics(material)
                log(
                    f"[compile] profile {pname}: ps={pst.get_editor_property('num_pixel_shader_instructions')}, "
                    f"vs={pst.get_editor_property('num_vertex_shader_instructions')}, "
                    f"pixel_samples={pst.get_editor_property('num_pixel_texture_samples')}, "
                    f"vertex_samples={pst.get_editor_property('num_vertex_texture_samples')}"
                )
            for name, node in sw_nodes.items():
                node.set_editor_property("default_value", bool(defaults[name]))
            MEL.recompile_material(material)
        except Exception as exc:  # noqa: BLE001
            log(f"[compile] profile stats skipped: {exc}")

    return compile_errors


def ensure_master_material(textures: dict[str, dict[str, "unreal.Texture2D"]],
                           white: "unreal.Texture2D",
                           turf: dict[str, "unreal.Texture2D"]) -> tuple["unreal.Material", list[str]]:
    EAL.make_directory(MAT_ROOT)
    material = None
    if asset_exists(MASTER_PATH):
        existing = EAL.load_asset(MASTER_PATH)
        if isinstance(existing, unreal.Material):
            material = existing
        else:
            log(f"Existing {MASTER_PATH} is not a Material, recreating it.")
            EAL.delete_asset(MASTER_PATH)
    if material is None:
        material = ASSET_TOOLS.create_asset(MASTER_NAME, MAT_ROOT, unreal.Material, unreal.MaterialFactoryNew())
        if material is None:
            raise RuntimeError(f"Could not create {MASTER_PATH}")

    errors = build_master_material(material, textures["soil"], white, turf)
    if not EAL.save_loaded_asset(material, False):
        error(f"Failed to save {MASTER_PATH}")
    return material, errors


# ---------------------------------------------------------------------------
# 3. Material instances
# ---------------------------------------------------------------------------

def material_instance_paths(mat: str) -> str:
    return f"{MAT_ROOT}/MI_{mat}"


def ensure_material_instance(mat: str, master: "unreal.Material",
                             maps: dict[str, "unreal.Texture2D"],
                             white: "unreal.Texture2D") -> "unreal.MaterialInstanceConstant":
    d = dict(MATERIAL_DEFAULTS)
    d.update(MATERIALS[mat])
    mi_name = f"MI_{mat}"
    mi_path = material_instance_paths(mat)

    mi = None
    if asset_exists(mi_path):
        existing = EAL.load_asset(mi_path)
        if isinstance(existing, unreal.MaterialInstanceConstant):
            mi = existing
            MEL.clear_all_material_instance_parameters(mi)
        else:
            EAL.delete_asset(mi_path)
    if mi is None:
        mi = ASSET_TOOLS.create_asset(
            mi_name, MAT_ROOT, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew()
        )
        if mi is None:
            raise RuntimeError(f"Could not create {mi_path}")

    MEL.set_material_instance_parent(mi, master)

    has_height = "D" in maps
    use_height = has_height and bool(d.get("use_height", True))
    use_base_ao = bool(d.get("use_base_ao", False)) and ("AO" in maps)
    parallax = float(d["parallax"]) if use_height else 0.0

    # ---- Static switches (shape the compiled shader per material) -----------
    # UseTurf: planar turf BC/N/ORM (+3 samples) only on soil/sand.
    # UseBaseAO: material AO map only where one exists (soil/sand/stone; metals use white/AO=1).
    # UseMetalTex: metalness map only where MetallicScale > 0 (uranium/philonite use bias only).
    # UseTriplanarBase: 3-tap world-aligned base+height on cliffs/ores/metals; planar 1-tap on soil/sand.
    # UseHeight: parallel height sample for parallax + cavity/relief only when a D map exists.
    static_switches = {
        "UseTurf": float(d["turf_blend"]) > 0.0,
        "UseBaseAO": use_base_ao,
        "UseMetalTex": float(d["metal_scale"]) > 0.0,
        "UseTriplanarBase": bool(d["triplanar_base"]),
        "UseHeight": use_height,
    }
    for sw_name, sw_value in static_switches.items():
        try:
            ret = MEL.set_material_instance_static_switch_parameter_value(mi, sw_name, bool(sw_value))
            if ret is False:
                log(f"WARNING: static switch '{sw_name}' was not accepted on {mi_path}")
        except Exception as exc:  # noqa: BLE001
            error(f"Failed to set static switch '{sw_name}' on {mi_path}: {exc}")
    # ---- Texture parameters -------------------------------------------------
    texture_overrides = {
        "BaseColorTex": maps["BC"],
        "NormalTex": maps["N"],
        "RoughnessTex": maps["R"],
        "AOTex": maps.get("AO") or white,
        "MetallicTex": maps.get("M") or white,
        "HeightTex": maps.get("D") or white,
    }
    for param_name, tex in texture_overrides.items():
        MEL.set_material_instance_texture_parameter_value(mi, param_name, tex)

    # ---- Vector parameters --------------------------------------------------
    vector_overrides = {
        "TileSize": unreal.LinearColor(d["tile"], d["tile"], d["tile"], 1.0),
        "BaseColorTint": unreal.LinearColor(d["tint"][0], d["tint"][1], d["tint"][2], 1.0),
        "EmissiveTint": unreal.LinearColor(
            d["emissive_tint"][0], d["emissive_tint"][1], d["emissive_tint"][2], 1.0
        ),
        "TurfTileSize": unreal.LinearColor(d["turf_tile"], d["turf_tile"], d["turf_tile"], 1.0),
        "TurfTint": unreal.LinearColor(d["turf_tint"][0], d["turf_tint"][1], d["turf_tint"][2], 1.0),
        "TurfDryColor": unreal.LinearColor(d["turf_dry"][0], d["turf_dry"][1], d["turf_dry"][2], 1.0),
    }
    for param_name, value in vector_overrides.items():
        MEL.set_material_instance_vector_parameter_value(mi, param_name, value)

    # ---- Scalar parameters --------------------------------------------------
    scalar_overrides = {
        "Desaturation": d["desaturation"],
        "BaseColorGain": d["gain"],
        "RoughnessScale": d["rough_scale"],
        "RoughnessBias": d["rough_bias"],
        "RoughnessVariation": d["rough_var"],
        "MetallicScale": d["metal_scale"],
        "MetallicBias": d["metal_bias"],
        "VariationStrength": d["var_strength"],
        "BaseColorAOStrength": d["bc_ao"],
        "VertexAOStrength": d["vc_ao"],
        "EmissiveStrength": d["emissive"],
        "TurfBlendStrength": d["turf_blend"],
        "DryTintStrength": d["dry_tint"],
        "TurfSaturation": d["turf_sat"],
        "TurfRoughnessScale": d["turf_rough_scale"],
        "ParallaxDepthCm": parallax,
        "HeightRelief": d["height_relief"],
        "CavityStrength": d["cavity_strength"],
        "CavityDark": d["cavity_dark"],
        "CavityBright": d["cavity_bright"],
        "HeightRoughnessVariation": d["height_rough_var"],
        "NormalStrength": d["normal_strength"],
        "MacroVariation": d["macro_var"],
        "MacroRoughnessVariation": d["macro_rough"],
        "WetDarkening": d["wet_darkening"],
        "WetRoughnessScale": d["wet_rough_scale"],
        "WetMinRoughness": d["wet_min_roughness"],
        "WetDesaturation": d["wet_desat"],
        "WetnessStrength": d["wet_strength"],
    }
    for param_name, value in scalar_overrides.items():
        MEL.set_material_instance_scalar_parameter_value(mi, param_name, float(value))

    MEL.update_material_instance(mi)
    if not EAL.save_loaded_asset(mi, False):
        raise RuntimeError(f"Failed to save {mi_path}")
    sw_txt = " ".join(f"{k}={int(v)}" for k, v in static_switches.items())
    stats_txt = ""
    try:
        stats = MEL.get_statistics(mi)
        stats_txt = (
            f", shader(vs={stats.get_editor_property('num_vertex_shader_instructions')},"
            f"ps={stats.get_editor_property('num_pixel_shader_instructions')},"
            f"samples={stats.get_editor_property('num_pixel_texture_samples')},"
            f"vsamples={stats.get_editor_property('num_vertex_texture_samples')})"
        )
    except Exception:
        stats_txt = ""
    log(
        f"Built {mi_path}: tile={d['tile']}u, gain={d['gain']}, rough={d['rough_scale']}x+{d['rough_bias']}, "
        f"metal={d['metal_scale']}x+{d['metal_bias']}, emissive={d['emissive']}, "
        f"turf={d['turf_blend']:.2f}@{d['turf_tile']:.0f}cm, parallax={parallax:.1f}cm, "
        f"cavity={d['cavity_strength']:.2f}, normal={d['normal_strength']:.2f}, "
        f"switches[{sw_txt}]{stats_txt}"
    )
    return mi


# ---------------------------------------------------------------------------
# 4. Startup map
# ---------------------------------------------------------------------------

def _get_all_level_actors():
    try:
        actors_sub = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
        if actors_sub is not None:
            return actors_sub, actors_sub.get_all_level_actors()
    except Exception as exc:
        log(f"EditorActorSubsystem unavailable ({exc}); falling back to EditorLevelLibrary")
    return None, list(unreal.EditorLevelLibrary.get_all_level_actors())


def _spawn_actor(actors_sub, actor_class, location, rotation):
    if actors_sub is not None:
        return actors_sub.spawn_actor_from_class(actor_class, location, rotation)
    return unreal.EditorLevelLibrary.spawn_actor_from_class(actor_class, location, rotation)


def ensure_startup_map() -> None:
    les = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if les is None:
        raise RuntimeError("LevelEditorSubsystem is not available; cannot create startup map.")

    created = False
    if asset_exists(MAP_PATH):
        try:
            ok = bool(les.load_level(MAP_PATH))
        except Exception as exc:
            log(f"load_level({MAP_PATH}) raised: {exc}")
            ok = False
        if not ok:
            log(f"Could not load existing map {MAP_PATH}; recreating it.")
            EAL.delete_asset(MAP_PATH)
            ok = bool(les.new_level(MAP_PATH))
            created = True
            if not ok:
                raise RuntimeError(f"new_level({MAP_PATH}) failed.")
    else:
        EAL.make_directory(MAP_DIR)
        ok = bool(les.new_level(MAP_PATH))
        created = True
        if not ok:
            raise RuntimeError(f"new_level({MAP_PATH}) failed.")

    actors_sub, actors = _get_all_level_actors()
    player_starts = [a for a in actors if isinstance(a, unreal.PlayerStart)]
    actors_count = len(actors)
    if not player_starts:
        ps = _spawn_actor(
            actors_sub,
            unreal.PlayerStart,
            unreal.Vector(0.0, 0.0, 200.0),
            unreal.Rotator(0.0, 0.0, 0.0),
        )
        if ps is None:
            raise RuntimeError("Failed to spawn PlayerStart in /Game/Maps/ExoWorld")
        actors_count += 1
        created = True  # new level or newly added actor -> save below
        log(f"Spawned PlayerStart in {MAP_PATH} at (0, 0, 200).")
    else:
        log(f"PlayerStart already present in {MAP_PATH} ({len(player_starts)} found).")

    if created:
        if not bool(les.save_current_level()):
            raise RuntimeError(f"Failed to save map {MAP_PATH}")
        log(f"Saved startup map {MAP_PATH} (actors={actors_count}).")
    else:
        # Calling SaveCurrentLevel on an unchanged, already-saved map triggers
        # Unreal's interactive 'check out from source control' prompt even when
        # source control is disabled, which makes unattended commandlets exit 1.
        # Nothing changed, so skip the save entirely to stay idempotent.
        log(f"Startup map {MAP_PATH} already saved with PlayerStart; no changes (actors={actors_count}).")


# ---------------------------------------------------------------------------
# 5. Verification + main
# ---------------------------------------------------------------------------

def verify_outputs() -> list[str]:
    missing: list[str] = []
    expected: list[str] = [MASTER_PATH, WHITE_TEX_PATH]
    for mat in MATERIAL_ORDER:
        expected.append(material_instance_paths(mat))
        cap = mat.capitalize()
        for suffix in ("BC", "N", "R"):
            expected.append(f"{TEX_ROOT}/{mat}/T_{cap}_{suffix}")
    if TURF_ACTIVE_SOURCE.startswith("ambientCG"):
        # Fallback in use: the separate dark/rough/AO fallback assets must exist.
        for suffix in ("BC", "N", "R", "AO"):
            expected.append(f"{TURF_DIR}/{TURF_ASSET_PREFIX}{suffix}")
    # Primary Frostscape turf assets were already validated by resolve_turf_textures().
    for path in expected:
        if not asset_exists(path):
            missing.append(path)
    return missing


def log_summary() -> None:
    log("---------- ExoWorld graphics asset summary ----------")
    log(f"Master material : {MASTER_PATH}")
    log(f"Utility texture : {WHITE_TEX_PATH}")
    turf_present = [s for s in TURF_MAPS if asset_exists(f"{TURF_DIR}/{TURF_ASSET_PREFIX}{s}")]
    log(f"Turf source     : {TURF_ACTIVE_SOURCE}")
    log(f"Turf fallback   : {TURF_DIR}/T_Turf_[{','.join(turf_present)}] ambientCG {TURF_ASSET_ID} (CC0, only used if PebblesStonePack/Frostscape missing)")
    for mat in MATERIAL_ORDER:
        d = MATERIALS[mat]
        cap = mat.capitalize()
        tex_present = [s for s in ("BC", "N", "R", "AO", "M", "D")
                       if asset_exists(f"{TEX_ROOT}/{mat}/T_{cap}_{s}")]
        log(
            f"{mat:<10} MI={material_instance_paths(mat)} | "
            f"textures={','.join(tex_present)} | source={d['asset_id']} (CC0)"
        )
    log(f"Startup map     : {MAP_PATH}")
    log("------------------------------------------------------")


def run() -> None:
    t0 = time.time()
    log("=== ExoWorld PBR asset pipeline: START ===")

    project_dir = Path(unreal.Paths.project_dir()).resolve()
    env_root = os.environ.get("EXOWORLD_SOURCE_ART")
    source_root = Path(env_root).resolve() if env_root else (project_dir / "SourceArt")
    log(f"Project dir: {project_dir}")
    log(f"SourceArt  : {source_root}")
    log(f"Engine     : {unreal.SystemLibrary.get_engine_version()}")

    if not source_root.is_dir():
        raise RuntimeError(
            f"SourceArt directory not found: {source_root}. Run Scripts/fetch_sourceart.py first "
            "or set EXOWORLD_SOURCE_ART."
        )

    # 1) Textures
    textures = import_all_textures(source_root)
    white = load_asset_checked(WHITE_TEX_PATH, unreal.Texture2D)
    # Primary turf source: Frostscape T_GroundGrass (Basecolor/Normal/ORM); ambientCG fallback otherwise.
    turf_textures = resolve_turf_textures(textures[TURF_SOURCE_DIR])

    # 2) Master material
    master, master_errors = ensure_master_material(textures, white, turf_textures)
    if master_errors:
        error(f"M_ExoMaster compile errors: {master_errors}")

    # 3) Instances
    for mat in MATERIAL_ORDER:
        ensure_material_instance(mat, master, textures[mat], white)

    # 4) Startup map
    ensure_startup_map()

    # 5) Verification
    missing = verify_outputs()
    if missing:
        error(f"Missing expected assets after pipeline run: {missing}")

    log_summary()
    log(f"=== ExoWorld PBR asset pipeline: DONE in {time.time() - t0:.1f}s (errors={len(_ERRORS)}) ===")

    if _ERRORS:
        raise RuntimeError("ExoWorld asset pipeline finished with errors:\n" + "\n".join(_ERRORS))


if __name__ == "__main__":
    try:
        run()
    except Exception:
        tb = traceback.format_exc()
        unreal.log_error(f"[ExoWorld] Pipeline failed:\n{tb}")
        raise
