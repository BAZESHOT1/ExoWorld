# -*- coding: utf-8 -*-
"""ExoWorld Stage 2 - read-only verification of the vegetation rendering assets.

Run headless (add -AllowCommandletRendering to compile-check the master materials):
  UnrealEditor-Cmd.exe ExoWorld.uproject -run=pythonscript
      -script=Scripts/vegetation/verify_vegetation_assets.py
      -unattended -nop4 -nosplash -stdout -AllowCommandletRendering

Checks:
  * MPC_ExoWind: exact vector/scalar parameter names and default values (ExoVegetationTypes.h contract);
    WPO wind is checked for near-only camera fade + slow amplitudes (per-MI `WindFadeStartCm`/`WindFadeEndCm`/
    `SwayFrequencyScale`/`SwayAmplitudeCm`/`BendAmplitudeCm`/`FlutterAmplitudeCm` ranges) and `used_with_nanite`
    on bark/foliage masters (required for the Nanite broadleaf trees)
  * Master materials: blend mode / two-sided flags, shading model + Subsurface Color pin (Two-Sided Foliage),
    parameter lists, MPC usage, WPO connected, compile (no error expressions), stats
  * Material instances: parent, key parameter overrides, texture parameter validity (incl. bark HeightTex)
  * Imported meshes in /Game/Meshes/Vegetation: exactly 40 (18 tree + 12 shrub + 9 grass + SM_Axe), material slots
    mapped to wind-enabled MIs (trees: bark + foliage on separate slots), Nanite off, triangle budgets,
    bounds/height sanity, SM_Axe on MI_CutWood + MI_iron
  * render_manifest.json: schema v1, 13 species, every referenced mesh exists (hybrid: Frostscape native meshes
    under /Game/Frostscape/ + imported procedural broadleaf trees), per-entry ground_offset_cm == -bounds.min.z,
    optional "scale" plausible, Frostscape slots use native /Game/Frostscape materials, reported variants
  * Textures: >= 55 under /Game/Textures/Vegetation incl. 6 linear bark/wood height maps (Frostscape 4K textures
    are read-only pack assets and are never copied/imported here)
  * SoundWaves: 15 assets exist with stored duration > 0
Exit: raises (non-zero commandlet result) when any check fails.
"""
from __future__ import annotations

import json
import traceback
from pathlib import Path

import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary

MESH_DIR = "/Game/Meshes/Vegetation"
MAT_DIR = "/Game/Materials/Vegetation"
TEX_DIR = "/Game/Textures/Vegetation"
VEG_DIR = "/Game/Vegetation"
AUDIO_DIR = "/Game/Audio/Vegetation"
MPC_PATH = f"{VEG_DIR}/MPC_ExoWind"

TREE_KEYS = ["spruce", "fir", "pine", "birch", "oak", "beech"]
SHRUB_KEYS = ["shrub_low", "shrub_thicket", "shrub_tall", "shrub_broad"]
GRASS_KEYS = ["grass_meadow", "grass_tall", "grass_dry"]
EXPECTED_MPC_SCALARS = {"WindStrength": 0.35, "Gust": 0.2, "WindTime": 0.0, "PlayerPushRadius": 190.0, "PlayerPushStrength": 0.85}
EXPECTED_MPC_VECTORS = {"WindDir": (1.0, 0.0, 0.0), "PlayerPos": (0.0, 0.0, 0.0)}
MASTER_PARAMS = {
    "M_ExoTreeBark": {
        "scalars": ["BarkTextureScale", "SwayAmplitudeCm", "HeightCm", "Desaturation", "AOAlbedoStrength", "AOStrength",
                    "RoughnessScale", "RoughnessBias", "BarkNormalStrength", "BarkDetailStrength", "BarkDetailScale",
                    "BarkRelief", "BarkInstanceVariation",
                    "WindFadeStartCm", "WindFadeEndCm", "SwayFrequencyScale"],
        "vectors": ["BarkTileUV", "BaseColorTint"],
        "textures": ["BaseColorTex", "NormalTex", "ARMTex", "HeightTex"],
        "two_sided": False, "blend": "BLEND_OPAQUE", "shading": "MSM_DEFAULT_LIT",
        "used_with_nanite": True,   # used on the Nanite broadleaf tree meshes
        "used_with_static_mesh": True, "requires_wpo": True,
    },
    "M_ExoTreeFoliage": {
        "scalars": ["SwayAmplitudeCm", "HeightCm", "FlutterAmplitudeCm", "FlutterFrequency", "OpacityMaskStrength",
                    "Desaturation", "AOAlbedoStrength", "AOStrength", "RoughnessScale", "RoughnessBias",
                    "SubsurfaceStrength", "SubsurfaceAOStrength", "InstanceVariation", "TopLightBoost",
                    "NormalStrength", "WindFadeStartCm", "WindFadeEndCm", "SwayFrequencyScale"],
        "vectors": ["BaseColorTint", "SubsurfaceTint", "UVScale"],
        "textures": ["BaseColorTex", "NormalTex", "ARMTex"],
        "two_sided": True, "blend": "BLEND_MASKED", "shading": "MSM_TWO_SIDED_FOLIAGE",
        "used_with_nanite": True,   # used on the Nanite broadleaf tree meshes (WPO wind must run on Nanite)
        "used_with_static_mesh": True, "requires_wpo": True,
    },
    "M_ExoGrass": {
        "scalars": ["BendAmplitudeCm", "HeightCm", "FlutterAmplitudeCm", "FlutterFrequency", "VariationStrength",
                    "OpacityMaskStrength", "Desaturation", "AOAlbedoStrength", "AOStrength", "RoughnessScale",
                    "RoughnessBias", "SubsurfaceStrength", "InstanceVariation", "RootDarkening", "TipWarmth",
                    "TopLightBoost", "NormalStrength", "WindFadeStartCm", "WindFadeEndCm", "SwayFrequencyScale"],
        "vectors": ["BaseColorTint", "SubsurfaceTint", "GrassUVTiling", "GrassUVOffset"],
        "textures": ["BaseColorTex", "NormalTex", "ARMTex"],
        "two_sided": True, "blend": "BLEND_MASKED", "shading": "MSM_TWO_SIDED_FOLIAGE",
        "used_with_nanite": False,  # imported fallback grass is a non-Nanite mesh (keep shader permutations minimal)
        "used_with_static_mesh": True, "requires_wpo": True,
    },
    # Cheap far-LOD grass master: Masked, TwoSided, Default Lit, ONE base-colour sample, NO WPO, NO subsurface.
    "M_ExoGrassFar": {
        "scalars": ["OpacityMaskStrength", "Desaturation", "AOAlbedoStrength"],
        "vectors": ["BaseColorTint"],
        "textures": ["BaseColorTex"],
        "two_sided": True, "blend": "BLEND_MASKED", "shading": "MSM_DEFAULT_LIT",
        "used_with_nanite": False, "used_with_static_mesh": True, "requires_wpo": False,
        # stats.num_samplers counts the base texture sampler + 1 shared engine sampler (M_ExoGrass: 3 samples -> 4)
        "max_samplers": 2, "max_pixel_samples": 1,
    },
}
# Far-LOD grass instances (parent M_ExoGrassFar) and their near-LOD colour twin (MI_Grass_grass_<key>).
FAR_GRASS_MIS = [("MI_Grass_meadow_far", "MI_Grass_grass_meadow"), ("MI_Grass_tall_far", "MI_Grass_grass_tall"),
                 ("MI_Grass_dry_far", "MI_Grass_grass_dry")]
# Near-only wind animation contract per family (MI scalar overrides, checked in verify_mis).
WIND_MI_RULES = {
    "tree_foliage": {"SwayAmplitudeCm": (10.0, 30.0), "FlutterAmplitudeCm": (0.5, 3.5), "FlutterFrequency": (2.0, 6.5),
                     "WindFadeStartCm": (3000.0, 5000.0), "WindFadeEndCm": (8000.0, 12000.0), "SwayFrequencyScale": (0.5, 2.0)},
    "shrub_foliage": {"SwayAmplitudeCm": (3.0, 16.0), "FlutterAmplitudeCm": (0.5, 3.5), "FlutterFrequency": (2.0, 6.5),
                      "WindFadeStartCm": (1500.0, 4000.0), "WindFadeEndCm": (6000.0, 11000.0)},
    "grass": {"BendAmplitudeCm": (10.0, 35.0), "FlutterAmplitudeCm": (0.5, 3.5), "FlutterFrequency": (2.0, 5.0),
              "WindFadeStartCm": (800.0, 1400.0), "WindFadeEndCm": (2800.0, 3800.0)},
    "tree_bark": {"SwayAmplitudeCm": (1.0, 8.0), "WindFadeStartCm": (3000.0, 5000.0), "WindFadeEndCm": (8000.0, 12000.0)},
}
# Height/displacement maps imported as linear DATA textures for bark cavity/relief shading.
BARK_HEIGHT_TEXTURES = ("PH/pine_bark/T_pine_bark_H", "PH/bark_willow_02/T_bark_willow_02_H",
                        "PH/bark_brown_02/T_bark_brown_02_H", "ACG/Bark012/T_Bark012_H",
                        "ACG/Bark014/T_Bark014_H", "ACG/Wood095/T_Wood095_H")
# Imported procedural meshes that must have Nanite enabled (Agent I broadleaf trees, detailed + lod).
# Everything else under /Game/Meshes/Vegetation (conifer fallbacks, shrubs, grass, axe) must stay Nanite-off
# because it renders through HISM/static-mesh with WPO wind and (for Frostscape species) is never in the manifest.
NANITE_IMPORTED = {f"SM_Tree_{k}_{v}" for k in ("birch", "oak", "beech") for v in ("0", "1", "lod")}
# Derived Frostscape textures (imported from SourceArt/Vegetation/FrostscapeDerived): name -> (kind, keeps alpha)
FS_DERIVED_TEX = {
    "T_FS_HemlockLeaves_D": ("BC_ALPHA", True), "T_FS_HemlockLeaves_N": ("N_DX", False),
    "T_FS_HemlockLeaves_ARM": ("DATA", False),
    "T_FS_HemlockBark_D": ("BC", False), "T_FS_HemlockBark_N": ("N_DX", False),
    "T_FS_HemlockBark_ARM": ("DATA", False), "T_FS_HemlockBark_H": ("DATA", False),
    "T_FS_VegAtlas_D": ("BC_ALPHA", True), "T_FS_VegAtlas_N": ("N_DX", False), "T_FS_VegAtlas_ARM": ("DATA", False),
}
# Material instances that re-skin the Frostscape-native hemlock / fern / bush meshes with our calm-wind masters.
FS_OVERRIDE_MIS = [("MI_Bark_hemlock", "M_ExoTreeBark"), ("MI_Bark_bush", "M_ExoTreeBark"),
                   ("MI_Foliage_hemlock", "M_ExoTreeFoliage"), ("MI_Foliage_fern", "M_ExoTreeFoliage"),
                   ("MI_Foliage_bush", "M_ExoTreeFoliage")]
BASE_TEXTURE_COUNT = 65   # 49 Stage 2 textures + 6 bark/wood height maps + 10 derived Frostscape textures
TRI_BUDGETS = {  # (min, max) triangles, checked against StaticMesh.get_num_triangles(0) when available.
    # Trees / grass: Stage 2.5 budgets enforced by gen_vegetation_meshes.py (BUDGETS); axe: Stage 2 budget.
    # Shrubs: imported fallback meshes are the Prepared Poly Haven scans (2593-8287 tris detailed, 649-798 lod).
    ("tree", False): (8000, 26500), ("tree", True): (1800, 3400),   # rev 3 low LOD = 3D volumetric puffs (2442-2762 tris)
    ("shrub", False): (1500, 12000), ("shrub", True): (300, 2000),
    # rev 4 (Agent I, Stage 3.1 perf): lighter grass clumps: detailed 40-69 tris (budget 25-90), low LOD 9-11 tris (budget 6-20)
    ("grass", False): (25, 90), ("grass", True): (6, 20),
    ("axe", False): (200, 600),
}
EXPECTED_SOUNDS = ["S_Chop_Wood_1", "S_Chop_Wood_2", "S_Chop_Wood_3", "S_Chop_Break_1", "S_Chop_Break_2",
                   "S_TreeCreak_1", "S_TreeCreak_2", "S_TreeFall_1", "S_TreeFall_2", "S_TreeImpact_1", "S_TreeImpact_2",
                   "S_LeavesRustle_1", "S_LeavesRustle_2", "S_ShrubBreak_1", "S_ShrubBreak_2"]

FAILS: list[str] = []
WARNS: list[str] = []
STATS: dict = {}


def log(msg: str) -> None:
    unreal.log(f"[ExoVegVerify] {msg}")


def fail(msg: str) -> None:
    FAILS.append(msg)
    unreal.log_error(f"[ExoVegVerify] FAIL: {msg}")


def warn(msg: str) -> None:
    WARNS.append(msg)
    unreal.log_warning(f"[ExoVegVerify] WARN: {msg}")


def exists(path: str) -> bool:
    try:
        return bool(EAL.does_asset_exist(path))
    except Exception:
        return False


def load(path: str):
    try:
        return EAL.load_asset(path)
    except Exception:
        return None


def renderer_available() -> bool:
    try:
        return "-AllowCommandletRendering" in unreal.SystemLibrary.get_command_line()
    except Exception:
        return True


# ---------------------------------------------------------------------------
def verify_mpc() -> None:
    mpc = load(MPC_PATH)
    if not isinstance(mpc, unreal.MaterialParameterCollection):
        fail(f"{MPC_PATH} missing or wrong class")
        return
    scalars = {str(p.get_editor_property("parameter_name")): float(p.get_editor_property("default_value"))
               for p in (mpc.get_editor_property("scalar_parameters") or [])}
    vectors = {str(p.get_editor_property("parameter_name")): p.get_editor_property("default_value")
               for p in (mpc.get_editor_property("vector_parameters") or [])}
    STATS["mpc"] = {"scalars": scalars, "vectors": {k: [v.r, v.g, v.b, v.a] for k, v in vectors.items()}}
    for name, val in EXPECTED_MPC_SCALARS.items():
        if name not in scalars:
            fail(f"MPC scalar parameter missing: {name}")
        elif abs(scalars[name] - val) > 1e-4:
            fail(f"MPC scalar {name} default {scalars[name]} != {val}")
    for name, val in EXPECTED_MPC_VECTORS.items():
        if name not in vectors:
            fail(f"MPC vector parameter missing: {name}")
        else:
            c = vectors[name]
            if abs(c.r - val[0]) > 1e-4 or abs(c.g - val[1]) > 1e-4 or abs(c.b - val[2]) > 1e-4:
                fail(f"MPC vector {name} default ({c.r},{c.g},{c.b}) != {val}")
    extra_s = sorted(set(scalars) - set(EXPECTED_MPC_SCALARS))
    extra_v = sorted(set(vectors) - set(EXPECTED_MPC_VECTORS))
    if extra_s or extra_v:
        warn(f"MPC has extra parameters: scalars={extra_s} vectors={extra_v}")
    log(f"MPC OK: scalars={scalars} vectors={ {k: (round(v.r, 3), round(v.g, 3), round(v.b, 3)) for k, v in vectors.items()} }")


def verify_masters(do_compile: bool) -> None:
    for name, spec in MASTER_PARAMS.items():
        path = f"{MAT_DIR}/{name}"
        mat = load(path)
        if not isinstance(mat, unreal.Material):
            fail(f"Master material missing: {path}")
            continue
        blend = str(mat.get_editor_property("blend_mode"))
        if spec["blend"] not in blend:
            fail(f"{name}: blend_mode {blend}, expected {spec['blend']}")
        two_sided = bool(mat.get_editor_property("two_sided"))
        if two_sided != spec["two_sided"]:
            fail(f"{name}: two_sided={two_sided}, expected {spec['two_sided']}")
        shading = str(mat.get_editor_property("shading_model"))
        if spec["shading"] not in shading:
            fail(f"{name}: shading_model {shading}, expected {spec['shading']}")
        info = {"expressions": 0, "two_sided": two_sided, "blend": blend, "shading": shading}
        # Nanite usage flag: bark + foliage are used on the imported Nanite broadleaf trees; without this flag the
        # engine logs "missing usage flag Nanite! Default Material will be used in game" and the WPO wind is lost.
        try:
            used_nanite = bool(mat.get_editor_property("used_with_nanite"))
            info["used_with_nanite"] = used_nanite
            if used_nanite != bool(spec.get("used_with_nanite", False)):
                fail(f"{name}: used_with_nanite={used_nanite}, expected {spec.get('used_with_nanite', False)}")
        except Exception as exc:
            fail(f"{name}: could not read used_with_nanite: {exc}")
        try:
            used_sm = bool(mat.get_editor_property("used_with_static_mesh"))
            info["used_with_static_mesh"] = used_sm
            if used_sm != bool(spec.get("used_with_static_mesh", True)):
                fail(f"{name}: used_with_static_mesh={used_sm}, expected {spec.get('used_with_static_mesh', True)}")
        except Exception as exc:
            fail(f"{name}: could not read used_with_static_mesh: {exc}")
        for prop in ("always_evaluate_world_position_offset", "max_world_position_offset_displacement"):
            try:
                info[prop] = mat.get_editor_property(prop)
            except Exception:
                pass
        if spec["shading"] == "MSM_TWO_SIDED_FOLIAGE":
            try:
                sub_node = MEL.get_material_property_input_node(mat, unreal.MaterialProperty.MP_SUBSURFACE_COLOR)
                if sub_node is None:
                    fail(f"{name}: Subsurface Color is not connected (required for Two-Sided Foliage transmission)")
                else:
                    info["subsurface_node"] = f"{type(sub_node).__name__}:{sub_node.get_name()}"
            except Exception as exc:
                fail(f"{name}: could not check Subsurface Color connection: {exc}")
        scalars = set(str(n) for n in MEL.get_scalar_parameter_names(mat))
        vectors = set(str(n) for n in MEL.get_vector_parameter_names(mat))
        textures = set(str(n) for n in MEL.get_texture_parameter_names(mat))
        for p in spec["scalars"]:
            if p not in scalars:
                fail(f"{name}: scalar parameter missing: {p}")
        for p in spec["vectors"]:
            if p not in vectors:
                fail(f"{name}: vector parameter missing: {p}")
        for p in spec["textures"]:
            if p not in textures:
                fail(f"{name}: texture parameter missing: {p}")
        num_expr = len(MEL.get_material_expressions(mat) or [])
        info.update({"expressions": num_expr, "scalars": sorted(scalars), "vectors": sorted(vectors), "textures": sorted(textures)})
        # MPC usage + WPO: animated masters must reference the MPC_ExoWind parameters and connect WPO; a static
        # far-LOD master (M_ExoGrassFar) must NOT reference the wind MPC and must NOT connect World Position Offset.
        requires_wpo = bool(spec.get("requires_wpo", True))
        try:
            exprs = MEL.get_material_expressions(mat) or []
            coll_params = sorted({str(e.get_editor_property("parameter_name")) for e in exprs
                                  if isinstance(e, unreal.MaterialExpressionCollectionParameter)})
            info["mpc_parameters"] = coll_params
            wpo = MEL.get_material_property_input_node(mat, unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET)
            if requires_wpo:
                needed = {"WindDir", "WindStrength", "Gust", "WindTime"}
                if name == "M_ExoGrass":
                    needed |= {"PlayerPos", "PlayerPushRadius", "PlayerPushStrength"}
                missing = sorted(needed - set(coll_params))
                if missing:
                    fail(f"{name}: MPC collection parameters not referenced: {missing}")
                for e in exprs:
                    if isinstance(e, unreal.MaterialExpressionCollectionParameter):
                        col = e.get_editor_property("collection")
                        if col is None or col.get_path_name().split(".")[0] != MPC_PATH:
                            fail(f"{name}: CollectionParameter '{e.get_editor_property('parameter_name')}' references {col} instead of MPC_ExoWind")
                if wpo is None:
                    fail(f"{name}: World Position Offset is not connected")
                else:
                    info["wpo_node"] = f"{type(wpo).__name__}:{wpo.get_name()}"
            else:
                if wpo is not None:
                    fail(f"{name}: must be a cheap far-LOD material without World Position Offset (found {type(wpo).__name__})")
                if coll_params:
                    fail(f"{name}: far-LOD material must not read MPC wind parameters ({coll_params})")
                info["wpo_node"] = None
        except Exception as exc:
            warn(f"{name}: expression inspection issue: {exc}")
        if do_compile:
            try:
                MEL.recompile_material(mat)
                errs = [str(e) for e in (MEL.get_material_error_expressions(mat) or [])]
                info["compile_errors"] = errs
                if errs:
                    fail(f"{name}: compile errors: {errs}")
                else:
                    st = MEL.get_statistics(mat)
                    info["stats"] = {"vertex": int(st.num_vertex_shader_instructions), "pixel": int(st.num_pixel_shader_instructions),
                                     "samplers": int(st.num_samplers), "pixel_samples": int(st.num_pixel_texture_samples),
                                     "vertex_samples": int(st.num_vertex_texture_samples)}
                    log(f"master {name}: OK compile, stats={info['stats']}")
                    if "max_samplers" in spec and info["stats"]["samplers"] > int(spec["max_samplers"]):
                        fail(f"{name}: far-LOD master uses {info['stats']['samplers']} samplers (max {spec['max_samplers']})")
                    if "max_pixel_samples" in spec and info["stats"]["pixel_samples"] > int(spec["max_pixel_samples"]):
                        fail(f"{name}: far-LOD master uses {info['stats']['pixel_samples']} pixel texture samples (max {spec['max_pixel_samples']})")
            except Exception as exc:
                fail(f"{name}: compile check threw: {exc}")
        else:
            log(f"master {name}: loaded (compile check skipped, no renderer)")
        STATS.setdefault("masters", {})[name] = info


def verify_mis() -> None:
    expected = []
    for key in TREE_KEYS:
        expected += [(f"MI_Bark_{key}", "M_ExoTreeBark"), (f"MI_Foliage_{key}", "M_ExoTreeFoliage")]
    expected += [("MI_Bark_shrub", "M_ExoTreeBark"), ("MI_CutWood", "M_ExoTreeBark"), ("MI_VegetationDebris", "M_ExoTreeBark")]
    expected += [("MI_Foliage_shrub_low", "M_ExoTreeFoliage"), ("MI_Foliage_shrub_low_1", "M_ExoTreeFoliage"),
                 ("MI_Foliage_shrub_thicket", "M_ExoTreeFoliage"), ("MI_Foliage_shrub_tall", "M_ExoTreeFoliage"),
                 ("MI_Foliage_shrub_broad", "M_ExoTreeFoliage"), ("MI_Foliage_shrub_broad_1", "M_ExoTreeFoliage")]
    expected += [(f"MI_Grass_{key}", "M_ExoGrass") for key in GRASS_KEYS]
    expected += [(far_name, "M_ExoGrassFar") for far_name, _near_name in FAR_GRASS_MIS]
    expected += FS_OVERRIDE_MIS
    mis = {}
    for mi_name, parent_name in expected:
        path = f"{MAT_DIR}/{mi_name}"
        mi = load(path)
        if not isinstance(mi, unreal.MaterialInstanceConstant):
            fail(f"Material instance missing: {path}")
            continue
        parent = mi.get_editor_property("parent")
        pname = parent.get_name() if parent else None
        if pname != parent_name:
            fail(f"{mi_name}: parent {pname}, expected {parent_name}")
        # texture parameter sanity: every texture override must be a valid Texture2D
        tinfo = {}
        tpars = ["BaseColorTex", "NormalTex", "ARMTex"] + (["HeightTex"] if parent_name == "M_ExoTreeBark" else [])
        if parent_name == "M_ExoGrassFar":
            tpars = ["BaseColorTex"]  # cheap far-LOD master: a single base-colour/opacity texture
        for tpar in tpars:
            try:
                t = MEL.get_material_instance_texture_parameter_value(mi, tpar)
                if t is None:
                    fail(f"{mi_name}: texture param {tpar} is None")
                else:
                    tinfo[tpar] = t.get_path_name().split(".")[0].replace("/Game/Textures/Vegetation/", "")
            except Exception as exc:
                fail(f"{mi_name}: cannot read texture param {tpar}: {exc}")
        sinfo = {}
        override_names = None
        try:
            override_names = set(str(n) for n in MEL.get_scalar_parameter_names(mi))
        except Exception:
            override_names = None
        for spar in ("SwayAmplitudeCm", "BendAmplitudeCm", "HeightCm", "FlutterAmplitudeCm", "FlutterFrequency",
                     "OpacityMaskStrength", "BarkTextureScale", "BarkNormalStrength", "BarkDetailScale", "BarkRelief",
                     "SubsurfaceStrength", "InstanceVariation", "VariationStrength",
                     "WindFadeStartCm", "WindFadeEndCm", "SwayFrequencyScale"):
            try:
                if override_names is not None and spar not in override_names:
                    continue
                sinfo[spar] = round(float(MEL.get_material_instance_scalar_parameter_value(mi, spar)), 3)
            except Exception:
                pass
        mis[mi_name] = {"parent": pname, "textures": tinfo, "scalars": sinfo}
    STATS["instances"] = mis
    log(f"material instances verified: {len(mis)}/{len(expected)}")
    # specific contract checks
    for name in ("MI_CutWood", "MI_VegetationDebris"):
        if name in mis and mis[name]["scalars"].get("SwayAmplitudeCm", 0.0) != 0.0:
            fail(f"{name}: SwayAmplitudeCm must be 0 (static wood/debris)")
    for key in TREE_KEYS:
        n = f"MI_Foliage_{key}"
        if n in mis and mis[n]["scalars"].get("OpacityMaskStrength", 0.0) != 1.0:
            fail(f"{n}: OpacityMaskStrength should be 1.0 for alpha-masked leaf cards")
        b = f"MI_Bark_{key}"
        if b in mis and mis[b]["scalars"].get("SwayAmplitudeCm", 0.0) <= 0.0:
            fail(f"{b}: SwayAmplitudeCm should be > 0")
    for key in ("grass_meadow", "grass_tall", "grass_dry"):
        n = f"MI_Grass_{key}"
        if n in mis and mis[n]["scalars"].get("BendAmplitudeCm", 0.0) <= 0.0:
            fail(f"{n}: BendAmplitudeCm should be > 0")

    # Near-only, slow natural wind contract per MI family (Stage 2.5 wind rework)
    def _check_wind_rules(mi_name: str, rules: dict) -> None:
        sc = mis.get(mi_name, {}).get("scalars", {})
        for pname, (lo, hi) in rules.items():
            val = sc.get(pname)
            if val is None:
                fail(f"{mi_name}: wind parameter {pname} missing from overrides")
            elif not (lo <= val <= hi):
                fail(f"{mi_name}: {pname}={val} outside natural-wind range [{lo}, {hi}]")

    for key in TREE_KEYS:
        _check_wind_rules(f"MI_Foliage_{key}", WIND_MI_RULES["tree_foliage"])
        _check_wind_rules(f"MI_Bark_{key}", WIND_MI_RULES["tree_bark"])
        f = mis.get(f"MI_Foliage_{key}", {}).get("scalars", {})
        b = mis.get(f"MI_Bark_{key}", {}).get("scalars", {})
        if f and b and f.get("HeightCm") != b.get("HeightCm"):
            warn(f"MI_Foliage_{key}/MI_Bark_{key}: HeightCm differs ({f.get('HeightCm')} vs {b.get('HeightCm')})")
    for name in ("MI_Foliage_shrub_low", "MI_Foliage_shrub_low_1", "MI_Foliage_shrub_thicket",
                 "MI_Foliage_shrub_tall", "MI_Foliage_shrub_broad", "MI_Foliage_shrub_broad_1"):
        _check_wind_rules(name, WIND_MI_RULES["shrub_foliage"])
    for key in ("grass_meadow", "grass_tall", "grass_dry"):
        _check_wind_rules(f"MI_Grass_{key}", WIND_MI_RULES["grass"])
    # Far-LOD grass instances (M_ExoGrassFar): must mirror the near grass colour (texture, tint, opacity).
    for far_name, near_name in FAR_GRASS_MIS:
        if far_name not in mis:
            fail(f"far-LOD grass material instance missing: {far_name}")
            continue
        if "M_ExoGrassFar" not in mis[far_name]["parent"]:
            fail(f"{far_name}: parent {mis[far_name]['parent']}, expected M_ExoGrassFar")
        near = mis.get(near_name)
        if near is None:
            continue
        if mis[far_name]["textures"].get("BaseColorTex") != near["textures"].get("BaseColorTex"):
            fail(f"{far_name}: BaseColorTex {mis[far_name]['textures'].get('BaseColorTex')} != near {near_name} ({near['textures'].get('BaseColorTex')})")
        if mis[far_name]["scalars"].get("OpacityMaskStrength") != near["scalars"].get("OpacityMaskStrength"):
            fail(f"{far_name}: OpacityMaskStrength {mis[far_name]['scalars'].get('OpacityMaskStrength')} != near {near_name} ({near['scalars'].get('OpacityMaskStrength')})")
        try:
            fm = load(f"{MAT_DIR}/{far_name}")
            nm = load(f"{MAT_DIR}/{near_name}")
            ft = MEL.get_material_instance_vector_parameter_value(fm, "BaseColorTint")
            nt = MEL.get_material_instance_vector_parameter_value(nm, "BaseColorTint")
            if max(abs(ft.r - nt.r), abs(ft.g - nt.g), abs(ft.b - nt.b)) > 1e-3:
                fail(f"{far_name}: BaseColorTint ({ft.r:.3f},{ft.g:.3f},{ft.b:.3f}) != near {near_name} ({nt.r:.3f},{nt.g:.3f},{nt.b:.3f})")
            for forbidden in ("SwayAmplitudeCm", "BendAmplitudeCm", "FlutterAmplitudeCm", "WindFadeStartCm", "WindFadeEndCm"):
                try:
                    has_p = forbidden in set(str(n) for n in MEL.get_scalar_parameter_names(fm))
                    if has_p:
                        fail(f"{far_name}: far-LOD grass must not expose wind parameter {forbidden}")
                except Exception:
                    pass
        except Exception as exc:
            fail(f"{far_name}: could not compare far/near colour parameters: {exc}")

    # Frostscape-native meshes re-skinned with our calm-wind MIs (hemlock trees, ferns, bushes)
    if "MI_Foliage_hemlock" in mis:
        _check_wind_rules("MI_Foliage_hemlock", WIND_MI_RULES["tree_foliage"])
        _check_wind_rules("MI_Bark_hemlock", WIND_MI_RULES["tree_bark"])
        if mis["MI_Foliage_hemlock"]["scalars"].get("OpacityMaskStrength", 0.0) != 1.0:
            fail("MI_Foliage_hemlock: OpacityMaskStrength should be 1.0 (derived RGBA needle mask)")
    for nm in ("MI_Foliage_fern", "MI_Foliage_bush"):
        if nm in mis:
            _check_wind_rules(nm, WIND_MI_RULES["shrub_foliage"])
            if mis[nm]["scalars"].get("OpacityMaskStrength", 0.0) != 1.0:
                fail(f"{nm}: OpacityMaskStrength should be 1.0 (derived RGBA atlas mask)")
    for nm in ("MI_Foliage_hemlock", "MI_Bark_hemlock", "MI_Foliage_fern", "MI_Foliage_bush", "MI_Bark_bush"):
        if nm in mis:
            t = mis[nm]["textures"]
            if any("Frostscape/" not in t.get(k, "") for k in ("BaseColorTex", "NormalTex", "ARMTex")):
                fail(f"{nm}: expected derived Frostscape textures under /Game/Textures/Vegetation/Frostscape/ ({t})")
    for name in ("MI_CutWood", "MI_VegetationDebris"):
        if name in mis and mis[name]["scalars"].get("SwayAmplitudeCm", 0.0) != 0.0:
            fail(f"{name}: SwayAmplitudeCm must be 0 (static wood/debris)")


def _check_imported_mesh(name: str) -> dict | None:
    """Checks one of our imported meshes under /Game/Meshes/Vegetation (procedural/Prepared fallbacks)."""
    mesh = load(f"{MESH_DIR}/{name}")
    if not isinstance(mesh, unreal.StaticMesh):
        fail(f"imported mesh missing: {MESH_DIR}/{name}")
        return None
    bb = mesh.get_bounding_box()
    computed_offset = 0.0 if abs(float(bb.min.z)) <= 0.05 else round(-float(bb.min.z), 2)
    size = (float(bb.max.x - bb.min.x), float(bb.max.y - bb.min.y), float(bb.max.z - bb.min.z))
    if size[2] <= 0.0:
        fail(f"{name}: degenerate Z size {size}")
    if "_Tree_" in name and size[2] < 800.0:
        fail(f"{name}: tree height {size[2]:.1f} cm is implausibly small (axis conversion problem?)")
    if "_Grass_" in name and not (20.0 <= size[2] <= 130.0):
        fail(f"{name}: grass height {size[2]:.1f} cm outside 20..130 cm")
    tris = None
    try:
        tris = int(mesh.get_num_triangles(0))
    except Exception:
        tris = None
    kind = ("tree" if "_Tree_" in name else "shrub" if "_Shrub_" in name
            else "grass" if "_Grass_" in name else "axe" if name == "SM_Axe" else None)
    if tris is not None and kind is not None and (kind, name.endswith("_lod")) in TRI_BUDGETS:
        lo, hi = TRI_BUDGETS[(kind, name.endswith("_lod"))]
        if not (lo <= tris <= hi):
            fail(f"{name}: {tris} triangles outside budget {lo}..{hi} ({kind}{' lod' if name.endswith('_lod') else ''})")
    slots = []
    for sm in list(mesh.static_materials or []):
        mi = sm.material_interface
        slots.append({"slot": str(sm.material_slot_name), "mi": mi.get_path_name().split(".")[0] if mi else None})
    for s in slots:
        if not s["mi"] or not s["mi"].startswith(MAT_DIR + "/"):
            fail(f"{name}: slot '{s['slot']}' not assigned to a /Game/Materials/Vegetation instance ({s['mi']})")
    if "_Tree_" in name:
        if len(slots) < 2:
            fail(f"{name}: tree mesh has {len(slots)} material slot(s), expected Bark + Foliage")
        else:
            joined = [(s["slot"] or "").lower() + "=" + (s["mi"] or "") for s in slots]
            has_bark = any("MI_Bark_" in (s["mi"] or "") and "bark" in (s["slot"] or "").lower() for s in slots)
            has_fol = any("MI_Foliage_" in (s["mi"] or "") and "foliage" in (s["slot"] or "").lower() for s in slots)
            if not has_bark or not has_fol:
                fail(f"{name}: expected bark slot -> MI_Bark_* and foliage slot -> MI_Foliage_*; got {joined}")
    nanite = None
    try:
        nanite = bool(mesh.get_editor_property("nanite_settings").enabled)
    except Exception:
        pass
    want_nanite = name in NANITE_IMPORTED
    if nanite != want_nanite:
        fail(f"{name}: Nanite enabled={nanite}, expected {want_nanite} "
             f"({'broadleaf procedural tree -> Nanite on' if want_nanite else 'wind-WPO conifer/shrub/grass/axe -> Nanite off'})")
    nanite_info = {}
    if nanite:
        try:
            nanite_info["valid_data"] = bool(mesh.has_valid_nanite_data())
            nanite_info["nanite_triangles"] = int(mesh.get_num_nanite_triangles())
            if not nanite_info["valid_data"]:
                fail(f"{name}: Nanite is enabled but the asset has no valid Nanite data")
        except Exception as exc:  # noqa: BLE001
            nanite_info["probe"] = f"unavailable: {exc}"
    for s in slots:
        if s["mi"] and s["mi"].startswith(MAT_DIR + "/"):
            mi = load(s["mi"])
            par = mi.get_editor_property("parent") if mi else None
            pname = par.get_name() if par else ""
            if pname not in ("M_ExoTreeBark", "M_ExoTreeFoliage", "M_ExoGrass"):
                fail(f"{name}: slot {s['slot']} MI parent {pname} is not a vegetation master")
    return {"slots": slots, "size_cm": [round(x, 1) for x in size], "offset": computed_offset,
            "nanite": nanite, "nanite_info": nanite_info, "triangles": tris}


def verify_manifest_and_meshes() -> None:
    # ---- A. 40 imported meshes under /Game/Meshes/Vegetation (procedural + Prepared fallbacks, our materials)
    expected_imported = ([f"SM_Tree_{k}_{v}" for k in TREE_KEYS for v in ("0", "1", "lod")]
                         + [f"SM_Shrub_{k}_{v}" for k in SHRUB_KEYS for v in ("0", "1", "lod")]
                         + [f"SM_Grass_{k}_{v}" for k in GRASS_KEYS for v in ("0", "1", "lod")])
    imported = {}
    for name in expected_imported:
        info = _check_imported_mesh(name)
        if info:
            imported[name] = info
    assets = [str(a) for a in EAL.list_assets(MESH_DIR, recursive=False, include_folder=False)]
    STATS["mesh_asset_count"] = len(assets)
    if len(assets) != len(expected_imported) + 1:
        fail(f"expected {len(expected_imported) + 1} meshes under {MESH_DIR} (18 tree + 12 shrub + 9 grass + axe), "
             f"found {len(assets)}: {sorted(a.split('.')[0].rsplit('/', 1)[-1] for a in assets)}")
    STATS["imported_meshes"] = imported
    log(f"imported vegetation meshes verified: {len(imported)}/{len(expected_imported)} procedural/Prepared "
        f"(18 tree + 12 shrub + 9 grass) + SM_Axe, {len(assets)} assets under {MESH_DIR}")

    # ---- B. render manifest (hybrid: Frostscape native meshes + Generated procedural broadleaf trees)
    content_dir = Path(unreal.Paths.project_content_dir())
    man_path = content_dir / "Vegetation" / "render_manifest.json"
    if not man_path.is_file():
        fail(f"render_manifest.json missing: {man_path}")
        return
    try:
        man = json.loads(man_path.read_text(encoding="utf-8"))
    except Exception as exc:
        fail(f"render_manifest.json parse error: {exc}")
        return
    if man.get("version") != 1:
        fail(f"manifest version {man.get('version')} != 1")
    for section in ("trees", "shrubs", "grass"):
        if not isinstance(man.get(section), dict):
            fail(f"manifest section missing: {section}")
    expected_keys = {"trees": TREE_KEYS, "shrubs": SHRUB_KEYS, "grass": GRASS_KEYS}
    min_detailed = {"trees": 12, "shrubs": 8, "grass": 6}   # 6x2 tree, 4x2 shrub, 3x2 procedural grass
    min_low = {"trees": 6, "shrubs": 4, "grass": 3}
    manifest_infos = {}
    counts = {}
    unique_meshes = set()
    for section, keys in expected_keys.items():
        sec = man.get(section, {})
        n_det = n_low = 0
        for key in keys:
            blk = sec.get(key)
            if not isinstance(blk, dict):
                fail(f"manifest missing {section}.{key}")
                continue
            det = blk.get("detailed") or []
            low = blk.get("low") or []
            if len(det) < 1:
                fail(f"manifest {section}.{key}: no detailed entries")
            if len(low) < 1:
                fail(f"manifest {section}.{key}: no low entry")
            n_det += len(det)
            n_low += len(low)
            for e in det + low:
                if not isinstance(e, dict) or "mesh" not in e or "ground_offset_cm" not in e:
                    fail(f"manifest {section}.{key}: malformed entry {e}")
                    continue
                mesh_path = str(e["mesh"])
                if "." not in mesh_path:
                    fail(f"manifest {section}.{key}: mesh path without object name: {mesh_path}")
                    continue
                asset_path = mesh_path.split(".")[0]
                name = asset_path.rsplit("/", 1)[-1]
                unique_meshes.add(asset_path)
                mesh = load(asset_path)
                if not isinstance(mesh, unreal.StaticMesh):
                    fail(f"manifest mesh missing in content: {mesh_path}")
                    continue
                bb = mesh.get_bounding_box()
                try:
                    man_offset = float(e["ground_offset_cm"])
                except Exception:
                    fail(f"manifest {section}.{key}: bad ground_offset_cm {e.get('ground_offset_cm')}")
                    continue
                is_frost = asset_path.startswith("/Game/Frostscape/")
                # Imported meshes: ground_offset_cm == -bounds.min.z. Frostscape pack meshes are authored
                # with base at Z=0 -> ground_offset_cm == 0.0 (raw bounds min.z is recorded in stats only).
                computed_offset = 0.0 if abs(float(bb.min.z)) <= 0.05 else round(-float(bb.min.z), 2)
                expected_offset = 0.0 if is_frost else computed_offset
                if abs(man_offset - expected_offset) > 0.011:
                    fail(f"{mesh_path}: manifest ground_offset_cm {man_offset} != expected {expected_offset}"
                         + (" (Frostscape pack base at Z=0)" if is_frost else " (-bounds.min.z)"))
                scale = 1.0
                if "scale" in e:
                    try:
                        scale = float(e["scale"])
                    except Exception:
                        fail(f"manifest {section}.{key}: bad scale {e.get('scale')}")
                        scale = 1.0
                    if not (0.2 <= scale <= 6.0):
                        fail(f"{mesh_path}: manifest scale {scale} outside plausible 0.2..6.0")
                size = [round(float(bb.max.x - bb.min.x), 1), round(float(bb.max.y - bb.min.y), 1), round(float(bb.max.z - bb.min.z), 1)]
                if size[2] <= 0.0:
                    fail(f"{name}: degenerate Z size {size}")
                slots = []
                for sm in list(mesh.static_materials or []):
                    mi = sm.material_interface
                    slots.append({"slot": str(sm.material_slot_name), "mi": mi.get_path_name().split(".")[0] if mi else None})
                nanite = None
                try:
                    nanite = bool(mesh.get_editor_property("nanite_settings").enabled)
                except Exception:
                    pass
                if asset_path.startswith("/Game/Frostscape/"):
                    if section == "grass":
                        fail(f"{mesh_path}: manifest grass must not use Frostscape-native Pivot Painter grass (twitches); use our SM_Grass_grass_* meshes")
                    if not slots:
                        fail(f"{name}: Frostscape mesh has no material slots")
                    for s in slots:
                        if not s["mi"] or not s["mi"].startswith("/Game/Frostscape/"):
                            fail(f"{name}: Frostscape mesh slot '{s['slot']}' should use a native /Game/Frostscape material ({s['mi']})")
                    # Pack contract: Frostscape meshes are authored with their base at Z=0 -> ground_offset_cm 0.0.
                    # (Their raw bounds min.z is recorded below; a few pack meshes carry geometry below the pivot.)
                    if abs(float(bb.min.z)) > 10.0:
                        note = f"{name}: measured bounds min.z={float(bb.min.z):.2f} cm, manifest ground_offset_cm=0.0 (pack contract)"
                        if note not in STATS.setdefault("frostscape_bounds_notes", []):
                            STATS["frostscape_bounds_notes"].append(note)
                    if abs(man_offset) > 0.011:
                        fail(f"{mesh_path}: Frostscape manifest ground_offset_cm {man_offset} must be 0.0 (pack base at Z=0)")
                    src = "frostscape"
                elif asset_path.startswith(MESH_DIR + "/"):
                    if name not in imported:
                        fail(f"{mesh_path}: manifest references an imported mesh that failed validation / does not exist")
                    # Imported procedural entries carry an optional uniform scale (grass clumps are normalised to
                    # the species nominal height); tree/shrub fallback entries stay unscaled.
                    if section == "grass":
                        if not name.startswith("SM_Grass_grass_"):
                            fail(f"{mesh_path}: grass manifest entries must use our imported procedural grass meshes")
                        if not (0.6 <= scale <= 1.6):
                            fail(f"{name}: grass manifest scale {scale} outside expected 0.6..1.6")
                    elif "scale" in e and abs(scale - 1.0) > 1e-4:
                        fail(f"{name}: imported procedural tree/shrub entry should not need a manifest scale (got {scale})")
                    src = "imported"
                else:
                    fail(f"{mesh_path}: unsupported mesh location (expected {MESH_DIR}/ or /Game/Frostscape/)")
                    src = "unknown"
                entry_idx = len(manifest_infos)
                manifest_infos[f"{section}.{key}:{entry_idx:02d}:{mesh_path}"] = {
                    "source": src, "size_cm": size, "scale": scale, "offset": man_offset,
                    "measured_min_z_cm": round(float(bb.min.z), 2),
                    "nanite": nanite, "slots": slots, "section": section, "key": key}
        counts[section] = {"detailed": n_det, "low": n_low}
        if n_det < min_detailed[section]:
            fail(f"manifest {section}: only {n_det} detailed entries (expected >= {min_detailed[section]})")
        if n_low < min_low[section]:
            fail(f"manifest {section}: only {n_low} low entries (expected >= {min_low[section]})")
    STATS["manifest_entries"] = manifest_infos
    STATS["manifest_counts"] = {"sections": counts, "total_entries": len(manifest_infos), "unique_meshes": len(unique_meshes)}
    n_frost = sum(1 for v in manifest_infos.values() if v["source"] == "frostscape")
    n_frost_nanite = sum(1 for v in manifest_infos.values() if v["source"] == "frostscape" and v["nanite"])
    log(f"manifest verified: {len(manifest_infos)} entries / {len(unique_meshes)} unique meshes "
        f"(trees {counts['trees']}, shrubs {counts['shrubs']}, grass {counts['grass']}); "
        f"{n_frost} entries use Frostscape native meshes ({n_frost_nanite} Nanite), "
        f"{len(manifest_infos) - n_frost} use imported procedural meshes; offsets/scales consistent")
    for key, v in manifest_infos.items():
        log(f"  manifest {key}: scale={v['scale']} offset={v['offset']} size={v['size_cm']} nanite={v['nanite']} "
            f"slots={[s['slot'] + '=' + (s['mi'] or '').rsplit('/', 1)[-1] for s in v['slots']]}")

    # Frostscape prerequisites for its native materials (read-only; informational failure would break every Frostscape look)
    for mpc_path in ("/Game/Frostscape/WorldSettings/MPC_GlobalWind", "/Game/Frostscape/WorldSettings/MPC_Season"):
        obj = load(mpc_path)
        if isinstance(obj, unreal.MaterialParameterCollection):
            log(f"Frostscape MPC present: {mpc_path}")
        else:
            warn(f"Frostscape MPC missing: {mpc_path} (native Frostscape materials rely on it at runtime)")

    # ---- C. Axe
    axe = load(f"{MESH_DIR}/SM_Axe")
    if not isinstance(axe, unreal.StaticMesh):
        fail("SM_Axe missing")
    else:
        slots = [{"slot": str(sm.material_slot_name), "mi": sm.material_interface.get_path_name().split(".")[0] if sm.material_interface else None}
                 for sm in list(axe.static_materials or [])]
        for s in slots:
            if not s["mi"]:
                fail(f"SM_Axe slot '{s['slot']}' has no material")
        if not any("MI_CutWood" in (s["mi"] or "") for s in slots):
            fail(f"SM_Axe: no slot uses MI_CutWood ({slots})")
        STATS["axe"] = {"slots": slots}
        log(f"SM_Axe OK: slots={slots}")


def verify_textures() -> None:
    assets = list(EAL.list_assets(TEX_DIR, recursive=True, include_folder=False))
    STATS["texture_asset_count"] = len(assets)
    if len(assets) < BASE_TEXTURE_COUNT:
        fail(f"expected >= {BASE_TEXTURE_COUNT} textures under {TEX_DIR}, found {len(assets)}")
    # bark/wood displacement height maps: linear data, no alpha
    for p in BARK_HEIGHT_TEXTURES:
        t = load(f"{TEX_DIR}/{p}")
        if not isinstance(t, unreal.Texture2D):
            fail(f"bark height texture missing: {p}")
        else:
            if bool(t.get_editor_property("srgb")):
                fail(f"{p}: height map must be linear (srgb=False)")
    # derived Frostscape textures (for our calm-wind hemlock / fern / bush MIs): present, right kind per name
    for name, (kind, keeps_alpha) in FS_DERIVED_TEX.items():
        t = load(f"{TEX_DIR}/Frostscape/{name}")
        if not isinstance(t, unreal.Texture2D):
            fail(f"derived Frostscape texture missing: {TEX_DIR}/Frostscape/{name}")
            continue
        try:
            if kind in ("BC", "BC_ALPHA"):
                if not bool(t.get_editor_property("srgb")):
                    fail(f"{name}: base colour texture should be sRGB")
            elif bool(t.get_editor_property("srgb")):
                fail(f"{name}: {kind} texture must be linear")
            if kind == "N_DX":
                if "NORMALMAP" not in str(t.get_editor_property("compression_settings")):
                    fail(f"{name}: normal map should use TC_NORMALMAP")
                if bool(t.get_editor_property("flip_green_channel")):
                    fail(f"{name}: Frostscape normal maps are DirectX (green down) - flip_green_channel must be False")
            if keeps_alpha and bool(t.get_editor_property("compression_no_alpha")):
                fail(f"{name}: compression_no_alpha must be False to keep the opacity mask")
        except Exception as exc:
            fail(f"{name}: texture property check failed: {exc}")
    # spot check leaf tiles keep alpha and bark normals flip green
    for name in ("T_Leaf_Oak_D", "T_Leaf_Fir_D"):
        t = load(f"{TEX_DIR}/Leaves/{name}")
        if not isinstance(t, unreal.Texture2D):
            fail(f"leaf texture missing: {name}")
        else:
            if bool(t.get_editor_property("compression_no_alpha")):
                fail(f"{name}: compression_no_alpha must be False to keep the opacity mask")
            if not bool(t.get_editor_property("srgb")):
                fail(f"{name}: expected sRGB base colour")
    for p, flip in (("PH/shrub_02/T_shrub_02_N", True), ("ACG/Bark012/T_Bark012_N", False), ("PH/pine_bark/T_pine_bark_N", False)):
        t = load(f"{TEX_DIR}/{p}")
        if not isinstance(t, unreal.Texture2D):
            fail(f"texture missing: {p}")
        else:
            if bool(t.get_editor_property("srgb")):
                fail(f"{p}: normal map must be linear")
            if bool(t.get_editor_property("flip_green_channel")) != flip:
                fail(f"{p}: flip_green_channel={t.get_editor_property('flip_green_channel')} expected {flip}")
    log(f"textures verified: {len(assets)} assets under {TEX_DIR}")


def verify_sounds() -> None:
    ok = 0
    durations = {}
    for name in EXPECTED_SOUNDS:
        sw = load(f"{AUDIO_DIR}/{name}")
        if not isinstance(sw, unreal.SoundWave):
            fail(f"SoundWave missing: {AUDIO_DIR}/{name}")
            continue
        dur = None
        for prop in ("duration", "Duration"):
            try:
                dur = float(sw.get_editor_property(prop))
                break
            except Exception:
                pass
        if dur is None or dur <= 0.05:
            fail(f"SoundWave {name}: invalid duration {dur}")
            continue
        durations[name] = round(dur, 3)
        ok += 1
    STATS["sounds"] = durations
    log(f"SoundWaves verified: {ok}/{len(EXPECTED_SOUNDS)}")


def verify_interchange_defaults() -> None:
    """Informational: confirms the Interchange glTF mesh pipeline imports vertex colors (COLOR_0)
    and does not force Nanite, which the wind materials depend on."""
    try:
        pipe = unreal.InterchangeGenericMeshPipeline()
        for prop in ("build_nanite", "import_collision", "import_vertex_attributes"):
            try:
                STATS.setdefault("interchange_defaults", {})[prop] = str(pipe.get_editor_property(prop)).rstrip(">")[:40]
            except Exception:
                pass
        log(f"Interchange mesh pipeline defaults: {STATS.get('interchange_defaults')} "
            "(COLOR_0 vertex colours are imported by default; verified by import size diff test and required by the WPO masks)")
    except Exception as exc:
        log(f"Interchange pipeline probe skipped: {exc}")


def main() -> None:
    log("=== ExoWorld vegetation asset verification: START ===")
    do_compile = renderer_available()
    log(f"Renderer available: {do_compile}")
    verify_mpc()
    verify_masters(do_compile)
    verify_mis()
    verify_textures()
    verify_manifest_and_meshes()
    verify_sounds()
    verify_interchange_defaults()

    report = {"pass": len(FAILS) == 0, "fails": FAILS, "warns": WARNS, "stats": STATS}
    try:
        out = Path(unreal.Paths.project_dir()) / "SourceArt" / "Vegetation" / "verify_report.json"
        out.write_text(json.dumps(report, indent=2), encoding="utf-8")
    except Exception as exc:
        warn(f"could not write verify_report.json: {exc}")

    log("---------- ExoWorld vegetation verification summary ----------")
    log(f"MPC params: {len(STATS.get('mpc', {}).get('scalars', {}))} scalars + {len(STATS.get('mpc', {}).get('vectors', {}))} vectors")
    mc = STATS.get("manifest_counts", {})
    log(f"Masters: {len(STATS.get('masters', {}))}/{len(MASTER_PARAMS)}   MIs: {len(STATS.get('instances', {}))}/32   "
        f"Manifest entries: {mc.get('total_entries')} ({mc.get('unique_meshes')} unique meshes)   "
        f"Imported meshes: {len(STATS.get('imported_meshes', {}))}+SM_Axe/{STATS.get('mesh_asset_count')}   "
        f"Textures: {STATS.get('texture_asset_count')}   Sounds: {len(STATS.get('sounds', {}))}/15")
    if FAILS:
        log(f"RESULT: FAIL ({len(FAILS)} failures, {len(WARNS)} warnings)")
        raise RuntimeError("Vegetation asset verification failed:\n" + "\n".join(FAILS))
    log(f"RESULT: PASS - all vegetation assets verified ({len(WARNS)} warnings)")
    log("=== ExoWorld vegetation asset verification: DONE ===")


if __name__ == "__main__":
    try:
        main()
    except Exception:
        tb = traceback.format_exc()
        unreal.log_error(f"[ExoVegVerify] Verification aborted:\n{tb}")
        raise
