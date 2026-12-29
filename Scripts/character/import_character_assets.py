# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent CHAR) - character, held-item and drill asset import (UE 5.9 editor Python).

Run headless (no other UnrealEditor instance running):
    .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\character\\import_character_assets.py -LogName char_import

What it builds (idempotent):
  /Game/Characters/KinemIQ/SK_KinemIQ_Mannequin            skeletal mesh (Quaternius/KinemIQ CC0 mannequin, 66 bones)
  /Game/Characters/KinemIQ/SK_KinemIQ_Mannequin_Skeleton   skeleton
  /Game/Characters/KinemIQ/Anim_{Idle,CrouchIdle,Walk,Run,Sprint,CrouchWalk,JumpTakeOff,JumpAir,JumpLanding}
                                                           AnimSequences (legacy FBX importer bound to the same skeleton)
  /Game/Characters/Materials/M_Char_Clothed                region-coloured outfit master (pre-skinned local position):
                                                           skin / jacket / hi-vis stripe / trousers / belt / boots / hair
  /Game/Characters/Materials/M_Char_Simple                 flat PBR colour master (Tint / Roughness / Metallic / Emissive)
  /Game/Characters/Materials/MI_Char_*                     material instances (body, hair, eyes, skin, red, cream, ...)
  /Game/Characters/Items/SM_Item_*                         19 held item meshes (from SourceArt/Characters/Generated)
  /Game/Construction/Meshes/SM_Tool_Drill_1..4            4 first-person drill viewmodel meshes
  SourceArt/Characters/import_report.json                  report

Notes:
  * The KinemIQ FBX files are authored in metres (1.81 units tall). They are imported 1:1 and the C++ component
    scales the skeletal mesh by 100 (cm) - keeps mesh, skeleton and animation translation tracks in one unit space.
  * Legacy FBX import (Interchange.FeatureFlags.Import.FBX 0 for this commandlet run) is used because it can bind
    animation clips to an existing Skeleton; Interchange 5.9 creates a new Skeleton per file and silently drops
    animation-only glTF/FBX files.
  * Prerequisites: python Scripts/character/gen_character_assets.py
"""
from __future__ import annotations

import json
import time
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()

CHAR_DIR = "/Game/Characters"
KIN_DIR = f"{CHAR_DIR}/KinemIQ"
MAT_DIR = f"{CHAR_DIR}/Materials"
ITEM_DIR = f"{CHAR_DIR}/Items"
CON_MESH_DIR = "/Game/Construction/Meshes"
CON_MAT_DIR = "/Game/Construction/Materials"
CON_TEX_DIR = "/Game/Construction/Textures"

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "character" / "import_character_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_KIN = ROOT / "SourceArt" / "Characters" / "KinemIQ"
SRC_GEN = ROOT / "SourceArt" / "Characters" / "Generated"
REPORT_PATH = ROOT / "SourceArt" / "Characters" / "import_report.json"

MP = unreal.MaterialProperty
BM = unreal.BlendMode
ST = unreal.MaterialSamplerType

ERRORS: list[str] = []
REPORT: dict = {"skeletal": {}, "materials": {}, "instances": {}, "items": {}, "drills": {}, "warnings": [], "errors": []}

# legacy FBX clip -> destination AnimSequence asset name
ANIM_CLIPS = [
    ("Idle_relaxed", "Anim_Idle"),
    ("Idle_crouching", "Anim_CrouchIdle"),
    ("Walk_forwards", "Anim_Walk"),
    ("Run_jog_forwards", "Anim_Run"),
    ("Run_sprint", "Anim_Sprint"),
    ("Walk_crouched_forwards", "Anim_CrouchWalk"),
    ("Jump_take_off", "Anim_JumpTakeOff"),
    ("Jump_in_the_air", "Anim_JumpAir"),
    ("Jump_landing", "Anim_JumpLanding"),
]

# construction slot name -> MI under /Game/Construction/Materials
CON_SLOT_TO_MI = {
    "WoodPlanks": "MI_Con_WoodPlanks", "WoodFrame": "MI_Con_WoodFrame", "StoneBrick": "MI_Con_StoneBrick",
    "MetalPanel": "MI_Con_MetalPanel", "MetalOrange": "MI_Con_MetalOrange", "MetalDark": "MI_Con_MetalDark",
    "MetalLight": "MI_Con_MetalLight", "Copper": "MI_Con_Copper", "DeviceMetal": "MI_Con_DeviceMetal",
    "SolarCells": "MI_Con_SolarCells", "Rubber": "MI_Con_Rubber",
    "LED_Green": "MI_Con_LED_Green", "LED_Orange": "MI_Con_LED_Orange", "LED_Cyan": "MI_Con_LED_Cyan", "LED_Red": "MI_Con_LED_Red",
}
# character slot name -> MI under /Game/Characters/Materials
CHAR_SLOT_TO_MI = {
    "CharRed": "MI_Char_Red", "CharCream": "MI_Char_Cream", "CharBrown": "MI_Char_Brown", "CharSkin": "MI_Char_Skin",
    "CharBark": "MI_Char_Bark", "CharLeaf": "MI_Char_Leaf", "CharViolet": "MI_Char_Violet", "CharLeather": "MI_Char_Leather",
    "CharGreen": "MI_Char_Green", "CharTintable": "MI_Char_Tintable",
}
# MI_Char_<Name> -> (Tint, Roughness, Metallic) on M_Char_Simple
SIMPLE_MIS = {
    "MI_Char_Red": ((0.62, 0.035, 0.07), 0.22, 0.0),
    "MI_Char_Cream": ((0.82, 0.74, 0.58), 0.68, 0.0),
    "MI_Char_Brown": ((0.36, 0.20, 0.09), 0.62, 0.0),
    "MI_Char_Skin": ((0.60, 0.37, 0.26), 0.60, 0.0),
    "MI_Char_Bark": ((0.20, 0.125, 0.07), 0.90, 0.0),
    "MI_Char_Leaf": ((0.12, 0.34, 0.07), 0.60, 0.0),
    "MI_Char_Violet": ((0.36, 0.16, 0.72), 0.38, 0.25),
    "MI_Char_Leather": ((0.24, 0.14, 0.07), 0.62, 0.0),
    "MI_Char_Green": ((0.035, 0.28, 0.13), 0.50, 0.0),
    "MI_Char_Tintable": ((0.72, 0.74, 0.78), 0.36, 0.75),
    "MI_Char_Hair": ((0.035, 0.022, 0.013), 0.75, 0.0),
    "MI_Char_Eyes": ((0.78, 0.76, 0.72), 0.25, 0.0),
}


def log(msg: str) -> None:
    unreal.log(f"[ExoChar] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoChar] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoChar] {msg}")


def asset_exists(path: str) -> bool:
    try:
        return bool(EAL.does_asset_exist(path))
    except Exception:
        return False


def load_asset(path: str, cls=None):
    obj = EAL.load_asset(path)
    if obj is None:
        raise RuntimeError(f"Asset not found: {path}")
    if cls is not None and not isinstance(obj, cls):
        raise RuntimeError(f"Asset {path} is {type(obj).__name__}, expected {cls.__name__}")
    return obj


def load_optional(path: str):
    try:
        return EAL.load_asset(path) if asset_exists(path) else None
    except Exception:
        return None


# ===========================================================================
# Material graph helper
# ===========================================================================

class Graph:
    def __init__(self, material):
        self.material = material
        self.y = 0

    def expr(self, suffix: str, x: int = -800, y: int | None = None, **props):
        if y is None:
            y = self.y
            self.y += 90
        cls = getattr(unreal, f"MaterialExpression{suffix}")
        node = MEL.create_material_expression(self.material, cls, x, y)
        if node is None:
            raise RuntimeError(f"create_material_expression failed for MaterialExpression{suffix}")
        for key, value in props.items():
            try:
                node.set_editor_property(key, value)
            except Exception as exc:
                raise RuntimeError(f"Failed to set MaterialExpression{suffix}.{key}: {exc}") from exc
        return node

    def link(self, src, outs, dst, input_name: str) -> bool:
        outs = [outs] if isinstance(outs, str) else list(outs)
        for o in outs:
            try:
                if MEL.connect_material_expressions(src, o, dst, input_name):
                    return True
            except Exception:
                continue
        return False

    def must_link(self, src, outs, dst, input_name: str) -> None:
        if not self.link(src, outs, dst, input_name):
            raise RuntimeError(f"connect_material_expressions failed: {src.get_name()} {outs} -> {dst.get_name()}[{input_name!r}]")

    def out(self, src, outs, prop) -> None:
        outs = [outs] if isinstance(outs, str) else list(outs)
        for o in outs:
            try:
                if MEL.connect_material_property(src, o, prop):
                    return
            except Exception:
                continue
        raise RuntimeError(f"connect_material_property failed: {src.get_name()} {outs} -> {prop}")


def prep_master(mat, two_sided: bool, skeletal: bool, static: bool = True) -> None:
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", BM.BLEND_OPAQUE)
    mat.set_editor_property("two_sided", two_sided)
    mat.set_editor_property("used_with_static_mesh", static)
    mat.set_editor_property("used_with_instanced_static_meshes", static)
    try:
        mat.set_editor_property("used_with_skeletal_mesh", skeletal)
    except Exception as exc:
        warn(f"{mat.get_name()}: could not set used_with_skeletal_mesh ({exc})")
    try:
        mat.set_editor_property("used_with_nanite", False)
    except Exception:
        pass


def compile_check(mat, path: str) -> None:
    info = REPORT["materials"].setdefault(path, {})
    try:
        MEL.recompile_material(mat)
        raw_errs = MEL.get_material_error_expressions(mat) or []
        errs = [str(e) for e in raw_errs]
        info["compile_errors"] = errs
        if errs:
            error(f"{path} compile errors: {errs}")
        else:
            info["compiled"] = True
            log(f"[compile] {path}: OK")
    except Exception as exc:  # noqa: BLE001
        error(f"{path} compile check failed: {exc}")


def ensure_material(name: str, folder: str):
    EAL.make_directory(folder)
    path = f"{folder}/{name}"
    mat = load_optional(path)
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{path} exists but is not a Material")
    if mat is None:
        mat = ASSET_TOOLS.create_asset(name, folder, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {path}")
    return mat, path


def build_simple_master():
    """M_Char_Simple: flat PBR colour (Tint / Roughness / Metallic / Emissive)."""
    mat, path = ensure_material("M_Char_Simple", MAT_DIR)
    REPORT["materials"][path] = {"kind": "simple_pbr"}
    prep_master(mat, False, skeletal=True, static=True)
    g = Graph(mat)
    tint = g.expr("VectorParameter", -700, -200, parameter_name="Tint", default_value=unreal.LinearColor(1.0, 1.0, 1.0, 1.0))
    rough = g.expr("ScalarParameter", -700, -20, parameter_name="Roughness", default_value=0.6)
    metal = g.expr("ScalarParameter", -700, 60, parameter_name="Metallic", default_value=0.0)
    spec = g.expr("Constant", -700, 140, r=0.45)
    emis = g.expr("VectorParameter", -700, 220, parameter_name="Emissive", default_value=unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    g.out(tint, ["RGB", "RGBA", ""], MP.MP_BASE_COLOR)
    g.out(rough, [""], MP.MP_ROUGHNESS)
    g.out(metal, [""], MP.MP_METALLIC)
    g.out(spec, [""], MP.MP_SPECULAR)
    g.out(emis, ["RGB", "RGBA", ""], MP.MP_EMISSIVE_COLOR)
    compile_check(mat, path)
    EAL.save_loaded_asset(mat, False)
    return mat


def build_clothed_master():
    """M_Char_Clothed: region colouring from the pre-skinned reference-pose local position (UE cm).

    Reference pose: Z = height 0..181 cm, X = left(-)/right(+) T-pose arm span +-93 cm, Y = front(+) / back(-) depth.
    Region chain (each overrides the previous): skin -> trousers -> boots -> belt -> jacket torso -> hi-vis stripe
    -> sleeves -> cuffs -> collar -> hair.
    """
    mat, path = ensure_material("M_Char_Clothed", MAT_DIR)
    REPORT["materials"][path] = {"kind": "clothed_regions"}
    prep_master(mat, False, skeletal=True, static=False)
    g = Graph(mat)
    pos = g.expr("PreSkinnedPosition", -2600, -200)
    # PreSkinnedPosition is vertex-shader only: carry it to the pixel shader through one VertexInterpolator
    # (input pin is "VS"), then do all region comparisons in the pixel shader.
    vi = g.expr("VertexInterpolator", -2480, -200)
    if not (g.link(pos, [""], vi, "VS") or g.link(pos, [""], vi, "Input") or g.link(pos, [""], vi, "")):
        raise RuntimeError("could not connect PreSkinnedPosition -> VertexInterpolator")

    def mask(src, ch: str):
        m = g.expr("ComponentMask", -2350, 0, r=(ch == "R"), g=(ch == "G"), b=(ch == "B"), a=False)
        g.must_link(src, [""], m, "")
        return m

    px, py, pz = mask(vi, "R"), mask(vi, "G"), mask(vi, "B")

    const_cache = {}

    def K(v: float):
        key = round(float(v), 4)
        if key not in const_cache:
            const_cache[key] = g.expr("Constant", -2150, None, r=float(v))
        return const_cache[key]

    def C3(rgb):
        return g.expr("Constant3Vector", -2100, None, constant=unreal.LinearColor(rgb[0], rgb[1], rgb[2], 1.0))

    def cmp(src, value, mode: str):
        """If node returning 1.0 when (src <mode> value), else 0.0. mode in '<', '<=', '>', '>='."""
        n = g.expr("If", -1900, None)
        g.must_link(src, [""], n, "A")
        g.must_link(K(value), [""], n, "B")
        g.must_link(K(1.0 if mode in (">", ">=") else 0.0), [""], n, "AGreaterThanB")
        g.must_link(K(1.0 if mode in (">=", "<=") else 0.0), [""], n, "AEqualsB")
        g.must_link(K(1.0 if mode in ("<", "<=") else 0.0), [""], n, "ALessThanB")
        return n

    def mul(a, b):
        n = g.expr("Multiply", -1600, None)
        g.must_link(a, [""], n, "A")
        g.must_link(b, [""], n, "B")
        return n

    def add(a, b):
        n = g.expr("Add", -1500, None)
        g.must_link(a, [""], n, "A")
        g.must_link(b, [""], n, "B")
        return n

    def sat(a):
        n = g.expr("Saturate", -1400, None)
        g.must_link(a, [""], n, "")
        return n

    def in_range(src, lo, hi):
        return mul(cmp(src, lo, ">="), cmp(src, hi, "<="))

    def lerp(col, rgb, alpha_node):
        n = g.expr("LinearInterpolate", -1100, None)
        g.must_link(col, ["", "RGB"], n, "A")
        g.must_link(C3(rgb), ["", "RGB"], n, "B")
        g.must_link(alpha_node, [""], n, "Alpha")
        return n

    SKIN = (0.60, 0.37, 0.26)
    TROUSERS = (0.060, 0.078, 0.115)
    BOOTS = (0.030, 0.024, 0.019)
    BELT = (0.040, 0.027, 0.018)
    JACKET = (0.50, 0.155, 0.032)
    STRIPE = (0.58, 0.58, 0.53)
    COLLAR = (0.032, 0.037, 0.047)
    HAIR = (0.035, 0.022, 0.013)

    col = C3(SKIN)
    # 1) trousers (whole body below the belt)
    col = lerp(col, TROUSERS, cmp(pz, 97.5, "<"))
    # 2) boots
    col = lerp(col, BOOTS, cmp(pz, 14.5, "<"))
    # 3) belt
    col = lerp(col, BELT, mul(in_range(pz, 92.5, 99.5), in_range(px, -24.5, 24.5)))
    # 4) jacket torso
    col = lerp(col, JACKET, mul(in_range(pz, 99.0, 152.5), in_range(px, -23.5, 23.5)))
    # 5) hi-vis chest stripe
    col = lerp(col, STRIPE, mul(in_range(pz, 119.5, 124.5), in_range(px, -24.0, 24.0)))
    # 6) sleeves (T-pose arms along +-X; wrist at |X| ~ 73)
    sleeve_r = mul(in_range(pz, 99.0, 168.0), in_range(px, 21.5, 71.5))
    sleeve_l = mul(in_range(pz, 99.0, 168.0), in_range(px, -71.5, -21.5))
    col = lerp(col, JACKET, sat(add(sleeve_r, sleeve_l)))
    # 7) hi-vis sleeve cuffs
    cuff_r = mul(cmp(pz, 125.0, ">"), in_range(px, 68.5, 72.0))
    cuff_l = mul(cmp(pz, 125.0, ">"), in_range(px, -72.0, -68.5))
    col = lerp(col, STRIPE, sat(add(cuff_r, cuff_l)))
    # 8) collar / neck gaiter
    col = lerp(col, COLLAR, mul(in_range(pz, 149.5, 157.5), in_range(px, -16.5, 16.5)))
    # 9) hair: top of the skull or back of the head (front = +Y)
    hair_top = cmp(pz, 176.5, ">")
    hair_back = mul(in_range(pz, 160.0, 181.0), mul(cmp(py, -1.0, "<="), in_range(px, -13.0, 13.0)))
    col = lerp(col, HAIR, sat(add(hair_top, hair_back)))

    g.out(col, ["", "RGB"], MP.MP_BASE_COLOR)
    rough = g.expr("Constant", -700, 400, r=0.62)
    metal = g.expr("Constant", -700, 480, r=0.0)
    spec = g.expr("Constant", -700, 560, r=0.36)
    g.out(rough, [""], MP.MP_ROUGHNESS)
    g.out(metal, [""], MP.MP_METALLIC)
    g.out(spec, [""], MP.MP_SPECULAR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    EAL.save_loaded_asset(mat, False)
    return mat


def build_mi(name: str, parent, vectors: dict, scalars: dict):
    path = f"{MAT_DIR}/{name}"
    mi = load_optional(path)
    if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
        raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
    if mi is None:
        mi = ASSET_TOOLS.create_asset(name, MAT_DIR, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
    if mi is None:
        raise RuntimeError(f"Could not create {path}")
    MEL.clear_all_material_instance_parameters(mi)
    MEL.set_material_instance_parent(mi, parent)
    for k, v in vectors.items():
        MEL.set_material_instance_vector_parameter_value(mi, k, unreal.LinearColor(float(v[0]), float(v[1]), float(v[2]), 1.0))
    for k, v in scalars.items():
        MEL.set_material_instance_scalar_parameter_value(mi, k, float(v))
    MEL.update_material_instance(mi)
    EAL.save_loaded_asset(mi, False)
    REPORT["instances"][path] = {"parent": parent.get_name(), "vectors": vectors, "scalars": scalars}
    return mi


def build_all_materials():
    EAL.make_directory(MAT_DIR)
    simple = build_simple_master()
    clothed = build_clothed_master()
    build_mi("MI_Char_Body", clothed, {}, {})
    for name, (tint, rough, metal) in SIMPLE_MIS.items():
        build_mi(name, simple, {"Tint": tint, "Emissive": (0.0, 0.0, 0.0)}, {"Roughness": rough, "Metallic": metal})
    log(f"materials: 2 masters, {len(REPORT['instances'])} instances")


# ===========================================================================
# Skeletal mesh + animations (legacy FBX importer, bound to one Skeleton)
# ===========================================================================

def run_import_task(src: Path, dest: str, options=None, name: str | None = None):
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", dest)
    if name:
        task.set_editor_property("destination_name", name)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    if options is not None:
        task.set_editor_property("options", options)
    try:
        task.set_editor_property("async_", False)
    except Exception:
        pass
    ASSET_TOOLS.import_asset_tasks([task])
    return list(task.get_objects() or [])


def import_skeletal():
    src_mesh = SRC_KIN / "KinemIQ_Mannequin.fbx"
    if not src_mesh.is_file():
        raise RuntimeError(f"missing source FBX: {src_mesh}")
    # Legacy FBX factory: can bind animation clips to an existing Skeleton (Interchange cannot in 5.9).
    unreal.SystemLibrary.execute_console_command(None, "Interchange.FeatureFlags.Import.FBX 0")
    EAL.make_directory(KIN_DIR)
    # clean previous outputs in this folder
    for p in list(EAL.list_assets(KIN_DIR, recursive=False)):
        try:
            EAL.delete_asset(p)
        except Exception as exc:  # noqa: BLE001
            warn(f"delete {p}: {exc}")

    ui = unreal.FbxImportUI()
    ui.set_editor_property("import_mesh", True)
    ui.set_editor_property("import_as_skeletal", True)
    ui.set_editor_property("import_animations", False)
    ui.set_editor_property("import_materials", False)
    ui.set_editor_property("import_textures", False)
    ui.set_editor_property("create_physics_asset", False)
    ui.set_editor_property("automated_import_should_detect_type", False)
    ui.set_editor_property("mesh_type_to_import", unreal.FBXImportType.FBXIT_SKELETAL_MESH)
    sk_data = ui.get_editor_property("skeletal_mesh_import_data")
    for prop, val in (("import_morph_targets", False), ("import_mesh_lo_ds", False), ("normal_import_method", unreal.FBXNormalImportMethod.FBXNIM_IMPORT_NORMALS),
                      ("compute_weighted_normals", False), ("import_uniform_scale", 1.0), ("convert_scene", True), ("convert_scene_unit", False)):
        try:
            sk_data.set_editor_property(prop, val)
        except Exception as exc:  # noqa: BLE001
            warn(f"skeletal import data {prop}: {exc}")
    objs = run_import_task(src_mesh, KIN_DIR, ui, "SK_KinemIQ_Mannequin")
    skm = next((o for o in objs if isinstance(o, unreal.SkeletalMesh)), None)
    if skm is None:
        raise RuntimeError(f"legacy FBX import produced no SkeletalMesh (objects: {[o.get_path_name() for o in objs]})")
    skel = next((o for o in objs if isinstance(o, unreal.Skeleton)), None)
    if skel is None:
        skel = load_optional(f"{KIN_DIR}/SK_KinemIQ_Mannequin_Skeleton")
    if skel is None:
        raise RuntimeError("legacy FBX import produced no Skeleton")
    # Persist the created skeleton/mesh explicitly (AssetImportTask.save does not save the separate Skeleton asset).
    for a in (skel, skm):
        try:
            a.modify()
            EAL.save_loaded_asset(a, False)
        except Exception as exc:  # noqa: BLE001
            warn(f"save {a.get_name()}: {exc}")
    bb = skm.get_bounds()
    log(f"skeletal mesh imported: {skm.get_path_name()} skeleton={skel.get_path_name()} "
        f"bounds origin=({bb.origin.x:.3f},{bb.origin.y:.3f},{bb.origin.z:.3f}) ext=({bb.box_extent.x:.3f},{bb.box_extent.y:.3f},{bb.box_extent.z:.3f})")
    REPORT["skeletal"] = {
        "mesh": skm.get_path_name(), "skeleton": skel.get_path_name(),
        "bounds_origin": [round(bb.origin.x, 4), round(bb.origin.y, 4), round(bb.origin.z, 4)],
        "bounds_extent": [round(bb.box_extent.x, 4), round(bb.box_extent.y, 4), round(bb.box_extent.z, 4)],
        "slots": [str(m.material_slot_name) for m in skm.materials],
        "anims": {},
    }
    # assign our materials to the 3 slots (also re-applied at runtime in C++)
    try:
        slot_map = {"MI_Hair_1": "MI_Char_Hair", "MI_Eyes": "MI_Char_Eyes", "MI_Superhero_Male": "MI_Char_Body"}
        mats = list(skm.materials)
        changed = False
        for i, m in enumerate(mats):
            slot_name = str(m.material_slot_name)
            mi_name = slot_map.get(slot_name)
            mi = load_optional(f"{MAT_DIR}/{mi_name}") if mi_name else None
            if mi is not None:
                m.set_editor_property("material_interface", mi)
                changed = True
        if changed:
            skm.set_editor_property("materials", mats)
            EAL.save_loaded_asset(skm, False)
            log("skeletal mesh materials assigned: " + str([str(m.material_interface.get_name()) if m.material_interface else None for m in skm.materials]))
    except Exception as exc:  # noqa: BLE001
        warn(f"material slot assignment failed (runtime override still applies): {exc}")

    # animation clips bound to the skeleton
    ui2 = unreal.FbxImportUI()
    ui2.set_editor_property("import_mesh", False)
    ui2.set_editor_property("import_as_skeletal", False)
    ui2.set_editor_property("import_animations", True)
    ui2.set_editor_property("import_materials", False)
    ui2.set_editor_property("import_textures", False)
    ui2.set_editor_property("create_physics_asset", False)
    ui2.set_editor_property("automated_import_should_detect_type", False)
    ui2.set_editor_property("mesh_type_to_import", unreal.FBXImportType.FBXIT_ANIMATION)
    ui2.set_editor_property("skeleton", skel)
    for clip, asset_name in ANIM_CLIPS:
        src = SRC_KIN / f"{clip}.fbx"
        if not src.is_file():
            error(f"missing animation FBX: {src}")
            continue
        try:
            ui2.set_editor_property("override_animation_name", asset_name)
            o2 = run_import_task(src, KIN_DIR, ui2, asset_name)
            anim = next((o for o in o2 if isinstance(o, unreal.AnimSequence)), None)
            if anim is None:
                error(f"animation {clip} produced no AnimSequence")
                continue
            EAL.save_loaded_asset(anim, False)
            sk = anim.get_skeleton()
            REPORT["skeletal"]["anims"][asset_name] = {
                "asset": anim.get_path_name(), "length": round(float(anim.get_play_length()), 4),
                "skeleton": sk.get_path_name() if sk else None, "source": src.name, "frames": None,
            }
            try:
                REPORT["skeletal"]["anims"][asset_name]["frames"] = int(unreal.AnimationLibrary.get_num_frames(anim))
            except Exception:
                pass
            log(f"anim {asset_name}: len={anim.get_play_length():.3f}s skel={sk.get_path_name() if sk else None} src={clip}")
        except Exception as exc:  # noqa: BLE001
            error(f"animation {clip} import failed: {exc}\n{traceback.format_exc()}")
    try:
        EAL.save_directory(KIN_DIR, False, True)
    except Exception as exc:  # noqa: BLE001
        warn(f"save_directory {KIN_DIR}: {exc}")
    on_disk = list(EAL.list_assets(KIN_DIR, recursive=True))
    log("KinemIQ assets: " + str(len(on_disk)))
    for p in on_disk:
        log("   " + p)


# ===========================================================================
# Static meshes: held items + drills (Interchange glTF, staged + renamed)
# ===========================================================================

def import_static_mesh(name: str, src: Path, dest_dir: str) -> "unreal.StaticMesh":
    staging = f"{dest_dir}/_staging"
    if not src.is_file():
        raise RuntimeError(f"source mesh missing: {src}")
    EAL.make_directory(dest_dir)
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", staging)
    task.set_editor_property("destination_name", name)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    try:
        task.set_editor_property("async_", False)
    except Exception:
        pass
    ASSET_TOOLS.import_asset_tasks([task])
    objs = list(task.get_objects() or [])
    mesh = next((o for o in objs if isinstance(o, unreal.StaticMesh)), None)
    if mesh is None:
        raise RuntimeError(f"Interchange produced no StaticMesh for {src}")
    old_path = mesh.get_path_name().split(".")[0]
    final_path = f"{dest_dir}/{name}"
    if asset_exists(final_path):
        if not EAL.delete_asset(final_path):
            raise RuntimeError(f"Could not delete existing {final_path} before re-import")
    if not EAL.rename_asset(old_path, final_path):
        raise RuntimeError(f"rename_asset failed: {old_path} -> {final_path}")
    try:
        if EAL.does_directory_exist(f"{staging}/{name}"):
            EAL.delete_directory(f"{staging}/{name}")
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: staging cleanup: {exc}")
    return load_asset(final_path, unreal.StaticMesh)


def slot_to_mi(slot_name: str) -> "str | None":
    n = (slot_name or "").strip()
    for pref in ("MI_Char_", "MI_Con_", "MI_"):
        if n.startswith(pref):
            n = n[len(pref):]
    if n in CHAR_SLOT_TO_MI:
        return f"{MAT_DIR}/{CHAR_SLOT_TO_MI[n]}"
    if n in CON_SLOT_TO_MI:
        return f"{CON_MAT_DIR}/{CON_SLOT_TO_MI[n]}"
    if slot_name in CHAR_SLOT_TO_MI:
        return f"{MAT_DIR}/{CHAR_SLOT_TO_MI[slot_name]}"
    if slot_name in CON_SLOT_TO_MI:
        return f"{CON_MAT_DIR}/{CON_SLOT_TO_MI[slot_name]}"
    return None


def drop_collision(mesh) -> None:
    """Viewmodel-only mesh: remove every simple collision primitive (BodySetup.agg_geom)."""
    try:
        bs = mesh.get_editor_property("body_setup")
        if bs is None:
            return
        agg = bs.get_editor_property("agg_geom")
        for k in ("box_elems", "convex_elems", "sphere_elems", "sphyl_elems"):
            try:
                agg.set_editor_property(k, [])
            except Exception:
                pass
        bs.set_editor_property("agg_geom", agg)
        bs.set_editor_property("collision_trace_flag", unreal.CollisionTraceFlag.CTF_USE_DEFAULT)
        bs.modify()
        mesh.modify()
    except Exception as exc:  # noqa: BLE001
        warn(f"{mesh.get_name()}: drop_collision: {exc}")


def finalize_item(spec: dict, mesh, dest_dir: str) -> dict:
    name = spec["asset"]
    slots_out = []
    mats = list(mesh.static_materials or [])
    for i, sm in enumerate(mats):
        slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or "")
        mi_path = slot_to_mi(slot_name)
        if not mi_path or not asset_exists(mi_path):
            error(f"{name}: no MI mapping for slot {i} '{slot_name}'")
            slots_out.append({"slot": slot_name, "mi": None})
            continue
        mesh.set_material(i, load_asset(mi_path, unreal.MaterialInstanceConstant))
        slots_out.append({"slot": slot_name, "mi": mi_path})
    drop_collision(mesh)
    try:
        ns = mesh.get_editor_property("nanite_settings")
        if bool(ns.enabled):
            ns.enabled = False
            mesh.set_editor_property("nanite_settings", ns)
    except Exception:
        pass
    if not EAL.save_loaded_asset(mesh, False):
        raise RuntimeError(f"failed to save {name}")
    bb = mesh.get_bounding_box()
    info = {
        "asset": name, "path": f"{dest_dir}/{name}.{name}", "family": spec.get("family"), "desc": spec.get("desc"),
        "tris": spec.get("triangles"), "slots": slots_out, "slot_count": len(mats),
        "bounds_cm": {"min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
                      "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)]},
    }
    return info


def import_generated_meshes():
    manifest_path = SRC_GEN / "manifest_generated.json"
    if not manifest_path.is_file():
        raise RuntimeError(f"missing {manifest_path}; run Scripts/character/gen_character_assets.py first")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    EAL.make_directory(ITEM_DIR)
    for spec in manifest["meshes"]:
        name = spec["asset"]
        src = SRC_GEN / spec["file"]
        is_drill = spec.get("family") == "drill"
        dest_dir = CON_MESH_DIR if is_drill else ITEM_DIR
        try:
            mesh = import_static_mesh(name, src, dest_dir)
            info = finalize_item(spec, mesh, dest_dir)
            (REPORT["drills"] if is_drill else REPORT["items"])[name] = info
            sz = info["bounds_cm"]
            log(f"mesh {name:<20} -> {dest_dir} tris={info['tris']} slots={[s['slot'] + '->' + str((s['mi'] or '').split('/')[-1]) for s in info['slots']]} "
                f"size=({sz['max'][0] - sz['min'][0]:.1f},{sz['max'][1] - sz['min'][1]:.1f},{sz['max'][2] - sz['min'][2]:.1f})")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")
    for staging in (f"{ITEM_DIR}/_staging", f"{CON_MESH_DIR}/_staging"):
        try:
            if EAL.does_directory_exist(staging):
                EAL.delete_directory(staging)
        except Exception:
            pass


# ===========================================================================
# cleanup + main
# ===========================================================================

def cleanup_probes():
    for d in ("/Game/Characters/KinemIQ_Probe", "/Game/Characters/KinemIQ_Probe2", "/Game/Characters/KinemIQ_ProbeA", "/Game/Characters/KinemIQ_ProbeB"):
        try:
            if EAL.does_directory_exist(d):
                EAL.delete_directory(d)
                log(f"removed probe folder {d}")
        except Exception as exc:  # noqa: BLE001
            warn(f"cleanup {d}: {exc}")


def main():
    t0 = time.time()
    log("=== character asset import start ===")
    cleanup_probes()
    for step, fn in (("materials", build_all_materials), ("skeletal", import_skeletal), ("meshes", import_generated_meshes)):
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            error(f"step '{step}' failed: {exc}\n{traceback.format_exc()}")
    cleanup_probes()
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    REPORT["summary"] = {
        "instances": len(REPORT["instances"]),
        "anims": len(REPORT["skeletal"].get("anims", {})),
        "items": len(REPORT["items"]),
        "drills": len(REPORT["drills"]),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        warn(f"could not write report: {exc}")
    log(f"=== character asset import done: {REPORT['summary']} in {REPORT['seconds']}s ===")
    if ERRORS:
        log("ERRORS: " + " | ".join(ERRORS[:8]))


if __name__ == "__main__":
    main()
