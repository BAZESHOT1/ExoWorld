# -*- coding: utf-8 -*-
"""ExoWorld Stage 5 (Agent BLOCKS) - construction & industrial asset import (Unreal Engine 5.9 editor Python).

Run headless (no other UnrealEditor instance running):
    .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\construction\\import_construction_assets.py -LogName con_import

What it builds (all idempotent, safe to re-run):
  /Game/Construction/Textures/T_<Set>_{D,N,ORM}         7 tiling PBR texture sets (from SourceArt/Construction/Textures)
  /Game/Construction/Materials/M_Con_{Wood,Stone,Metal,Solar,Device,Rubber}   opaque PBR masters
      (BaseColorTex * Tint -> BaseColor; NormalTex -> Normal; ORMTex R -> AO, G * RoughnessScale -> Roughness, B -> Metallic;
       EmissiveColor param -> Emissive; flags: StaticMesh + InstancedStaticMeshes + Nanite)
  /Game/Construction/Materials/M_Con_GreyClay            partial-build grey master (0.36 grey, rough 0.85, metal 0)
  /Game/Construction/Materials/M_Con_FrameGhost          frame ghost master (translucent, two-sided, orange (1.0,0.43,0.06), opacity 0.38)
  /Game/Construction/Materials/MI_Con_<Slot>             15 material instances (slot name == glTF material name)
  /Game/Construction/Meshes/SM_Con_* / SM_Tool_*         25 static meshes imported from SourceArt/Construction/Generated/*.gltf
      (Interchange): slots -> MI_Con_*, Nanite ON for meshes > 2000 tris, simple box collision from the mesh bounds
      (walls/floors/ceilings/corners/pipe/functional = own footprint box), stairs & slopes = complex-as-simple,
      tools = no collision. 1 LOD.
  SourceArt/Construction/import_report.json              full report (textures, materials, instances, meshes, errors)

Prerequisites: python Scripts/construction/gen_construction_textures.py && python Scripts/construction/gen_construction_assets.py
"""
from __future__ import annotations

import hashlib
import json
import time
import traceback
from pathlib import Path

import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()
ESL = unreal.EditorStaticMeshLibrary
MP = unreal.MaterialProperty
BM = unreal.BlendMode
ST = unreal.MaterialSamplerType

CON_DIR = "/Game/Construction"
TEX_DIR = f"{CON_DIR}/Textures"
MAT_DIR = f"{CON_DIR}/Materials"
MESH_DIR = f"{CON_DIR}/Meshes"

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "construction" / "import_construction_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_ROOT = ROOT / "SourceArt" / "Construction"
SRC_TEX = SRC_ROOT / "Textures"
SRC_GEN = SRC_ROOT / "Generated"
REPORT_PATH = SRC_ROOT / "import_report.json"

ERRORS: list[str] = []
REPORT: dict = {"textures": [], "materials": {}, "instances": {}, "meshes": {}, "warnings": [], "errors": []}

TEX_SETS = ["WoodPlanks", "WoodFrame", "StoneBrick", "MetalPanel", "DeviceMetal", "SolarCells", "Rubber"]

# slot name (glTF material) -> MI_Con_* name
SLOT_TO_MI = {
    "WoodPlanks": "MI_Con_WoodPlanks", "WoodFrame": "MI_Con_WoodFrame", "StoneBrick": "MI_Con_StoneBrick",
    "MetalPanel": "MI_Con_MetalPanel", "MetalOrange": "MI_Con_MetalOrange", "MetalDark": "MI_Con_MetalDark",
    "MetalLight": "MI_Con_MetalLight", "Copper": "MI_Con_Copper", "DeviceMetal": "MI_Con_DeviceMetal",
    "SolarCells": "MI_Con_SolarCells", "Rubber": "MI_Con_Rubber",
    "LED_Green": "MI_Con_LED_Green", "LED_Orange": "MI_Con_LED_Orange", "LED_Cyan": "MI_Con_LED_Cyan", "LED_Red": "MI_Con_LED_Red",
}

# MI_Con_* -> (parent master, texture set, Tint, RoughnessScale, EmissiveColor (linear, may be HDR))
MI_SPECS = {
    "MI_Con_WoodPlanks": ("M_Con_Wood", "WoodPlanks", (1.00, 0.955, 0.885), 1.00, (0.0, 0.0, 0.0)),
    "MI_Con_WoodFrame": ("M_Con_Wood", "WoodFrame", (1.00, 0.93, 0.84), 1.00, (0.0, 0.0, 0.0)),
    "MI_Con_StoneBrick": ("M_Con_Stone", "StoneBrick", (1.00, 1.00, 1.00), 1.00, (0.0, 0.0, 0.0)),
    "MI_Con_DeviceMetal": ("M_Con_Device", "DeviceMetal", (1.00, 1.00, 1.00), 1.00, (0.0, 0.0, 0.0)),
    "MI_Con_SolarCells": ("M_Con_Solar", "SolarCells", (1.00, 1.00, 1.00), 1.00, (0.0, 0.0, 0.0)),
    "MI_Con_Rubber": ("M_Con_Rubber", "Rubber", (1.00, 1.00, 1.00), 1.00, (0.0, 0.0, 0.0)),
    # painted steel family: same neutral MetalPanel texture set, tinted per use
    "MI_Con_MetalPanel": ("M_Con_Metal", "MetalPanel", (0.70, 0.77, 0.86), 1.00, (0.0, 0.0, 0.0)),
    "MI_Con_MetalOrange": ("M_Con_Metal", "MetalPanel", (1.00, 0.40, 0.075), 0.95, (0.0, 0.0, 0.0)),
    "MI_Con_MetalDark": ("M_Con_Metal", "MetalPanel", (0.165, 0.185, 0.215), 0.90, (0.0, 0.0, 0.0)),
    "MI_Con_MetalLight": ("M_Con_Metal", "MetalPanel", (0.86, 0.88, 0.92), 0.72, (0.0, 0.0, 0.0)),
    "MI_Con_Copper": ("M_Con_Metal", "MetalPanel", (0.93, 0.46, 0.21), 0.68, (0.0, 0.0, 0.0)),
    # emissive status LEDs (DeviceMetal base with HDR emissive colour)
    "MI_Con_LED_Green": ("M_Con_Device", "DeviceMetal", (0.04, 0.20, 0.09), 0.9, (0.30, 7.0, 1.3)),
    "MI_Con_LED_Orange": ("M_Con_Device", "DeviceMetal", (0.22, 0.08, 0.015), 0.9, (7.0, 2.5, 0.30)),
    "MI_Con_LED_Cyan": ("M_Con_Device", "DeviceMetal", (0.03, 0.14, 0.22), 0.9, (0.35, 3.6, 7.0)),
    "MI_Con_LED_Red": ("M_Con_Device", "DeviceMetal", (0.22, 0.03, 0.02), 0.9, (7.0, 0.45, 0.25)),
}

PBR_MASTERS = [
    ("M_Con_Wood", "WoodPlanks"), ("M_Con_Stone", "StoneBrick"), ("M_Con_Metal", "MetalPanel"),
    ("M_Con_Solar", "SolarCells"), ("M_Con_Device", "DeviceMetal"), ("M_Con_Rubber", "Rubber"),
]


def log(msg: str) -> None:
    unreal.log(f"[ExoCon] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoCon] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoCon] {msg}")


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


def sha1_file(path: Path) -> str:
    h = hashlib.sha1()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_prev_report():
    try:
        if REPORT_PATH.is_file():
            return json.loads(REPORT_PATH.read_text(encoding="utf-8"))
    except Exception:
        pass
    return {}


# ===========================================================================
# 1. Textures
# ===========================================================================

def configure_texture(tex, kind: str) -> None:
    if kind == "D":
        tex.set_editor_property("srgb", True)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)
    elif kind == "N":
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_NORMALMAP)
        tex.set_editor_property("flip_green_channel", False)  # authored DirectX (green-down) already
        tex.set_editor_property("compression_no_alpha", True)
    else:
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)


def import_texture(src: Path, dest_name: str, kind: str, prev_tex: dict):
    if not src.is_file():
        raise RuntimeError(f"Source texture missing: {src}")
    EAL.make_directory(TEX_DIR)
    asset_path = f"{TEX_DIR}/{dest_name}"
    sha = sha1_file(src)
    prev = prev_tex.get(asset_path)
    if prev and prev.get("sha1") == sha and asset_exists(asset_path):
        tex = load_asset(asset_path, unreal.Texture2D)
        REPORT["textures"].append({"path": asset_path, "source": str(src), "kind": kind, "sha1": sha, "reused": True})
        return tex
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", TEX_DIR)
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
    tex = load_asset(asset_path, unreal.Texture2D)
    configure_texture(tex, kind)
    if not EAL.save_loaded_asset(tex, False):
        raise RuntimeError(f"Failed to save texture {asset_path}")
    REPORT["textures"].append({"path": asset_path, "source": str(src), "kind": kind, "sha1": sha, "reused": False})
    return tex


def import_all_textures(prev_report: dict):
    prev_tex = {t.get("path"): t for t in (prev_report.get("textures") or []) if isinstance(t, dict)}
    for name in TEX_SETS:
        for suffix, kind in (("D", "D"), ("N", "N"), ("ORM", "ORM")):
            import_texture(SRC_TEX / f"T_{name}_{suffix}.png", f"T_{name}_{suffix}", kind, prev_tex)
    log(f"textures: {len(REPORT['textures'])} processed ({sum(1 for t in REPORT['textures'] if t.get('reused'))} reused)")


def tex_asset(set_name: str, suffix: str):
    return load_asset(f"{TEX_DIR}/T_{set_name}_{suffix}", unreal.Texture2D)


# ===========================================================================
# 2. Materials
# ===========================================================================

class Graph:
    def __init__(self, material):
        self.material = material

    def expr(self, suffix: str, x: int, y: int, **props):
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

    def link(self, src, outputs, dst, input_name: str) -> str:
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_expressions(src, o, dst, input_name):
                    return o
            except Exception:
                continue
        raise RuntimeError(f"connect_material_expressions failed: {src.get_name()} {outs} -> {dst.get_name()}[{input_name!r}]")

    def out(self, src, outputs, prop) -> str:
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_property(src, o, prop):
                    return o
            except Exception:
                continue
        raise RuntimeError(f"connect_material_property failed: {src.get_name()} {outs} -> {prop}")


def ensure_material(name: str):
    EAL.make_directory(MAT_DIR)
    path = f"{MAT_DIR}/{name}"
    mat = load_optional(path)
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{path} exists but is not a Material")
    created = False
    if mat is None:
        mat = ASSET_TOOLS.create_asset(name, MAT_DIR, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {path}")
        created = True
    return mat, created


def prep_master(mat, two_sided: bool, blend_mode, used_with_nanite: bool = True) -> None:
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", blend_mode)
    mat.set_editor_property("two_sided", two_sided)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", True)
    try:
        mat.set_editor_property("used_with_nanite", used_with_nanite)
    except Exception as exc:
        warn(f"{mat.get_name()}: could not set used_with_nanite ({exc})")


def compile_check(mat, path: str) -> None:
    info = REPORT["materials"].setdefault(path, {})
    try:
        MEL.recompile_material(mat)
        raw_errs = MEL.get_material_error_expressions(mat) or []
        errs = [str(e) for e in raw_errs]
        info["compile_errors"] = errs
        if errs:
            error(f"{path} compile errors: {errs}")
            return
        info["compiled"] = True
        try:
            st = MEL.get_statistics(mat)
            info["stats"] = {
                "vertex_instructions": int(getattr(st, "num_vertex_shader_instructions", -1)),
                "pixel_instructions": int(getattr(st, "num_pixel_shader_instructions", -1)),
                "samplers": int(getattr(st, "num_samplers", -1)),
            }
        except Exception:
            pass
        log(f"[compile] {path}: OK stats={info.get('stats')}")
    except Exception as exc:  # noqa: BLE001
        errs = [str(exc)]
        info["compile_errors"] = errs
        error(f"{path} compile check failed: {exc}")


def build_pbr_master(name: str, default_set: str):
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "pbr_master", "default_set": default_set, "blend": "OPAQUE", "two_sided": False,
                                 "used_with_nanite": True, "used_with_instanced_static_meshes": True}
    prep_master(mat, False, BM.BLEND_OPAQUE, True)
    g = Graph(mat)
    d_tex, n_tex, orm_tex = tex_asset(default_set, "D"), tex_asset(default_set, "N"), tex_asset(default_set, "ORM")

    ts_d = g.expr("TextureSampleParameter2D", -900, -400, parameter_name="BaseColorTex", texture=d_tex, sampler_type=ST.SAMPLERTYPE_COLOR)
    ts_n = g.expr("TextureSampleParameter2D", -900, -100, parameter_name="NormalTex", texture=n_tex, sampler_type=ST.SAMPLERTYPE_NORMAL)
    ts_orm = g.expr("TextureSampleParameter2D", -900, 200, parameter_name="ORMTex", texture=orm_tex, sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    tint = g.expr("VectorParameter", -900, -650, parameter_name="Tint", default_value=unreal.LinearColor(1.0, 1.0, 1.0, 1.0))
    # BaseColor = BaseColorTex.RGB * Tint
    mul_bc = g.expr("Multiply", -450, -500)
    g.link(ts_d, ["RGB"], mul_bc, "A")
    g.link(tint, ["RGB", "RGBA", ""], mul_bc, "B")
    g.out(mul_bc, "", MP.MP_BASE_COLOR)
    # Normal
    g.out(ts_n, ["RGB"], MP.MP_NORMAL)
    # AO = ORM.R
    g.out(ts_orm, ["R"], MP.MP_AMBIENT_OCCLUSION)
    # Roughness = ORM.G * RoughnessScale
    r_scale = g.expr("ScalarParameter", -900, 520, parameter_name="RoughnessScale", default_value=1.0)
    mul_r = g.expr("Multiply", -450, 420)
    g.link(ts_orm, ["G"], mul_r, "A")
    g.link(r_scale, "", mul_r, "B")
    g.out(mul_r, "", MP.MP_ROUGHNESS)
    # Metallic = ORM.B
    g.out(ts_orm, ["B"], MP.MP_METALLIC)
    # Emissive = EmissiveColor (black by default; HDR colour on LED instances)
    emis = g.expr("VectorParameter", -900, 760, parameter_name="EmissiveColor",
                  default_value=unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    g.out(emis, ["RGB", "RGBA"], MP.MP_EMISSIVE_COLOR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_grey_clay():
    name = "M_Con_GreyClay"
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "grey_clay", "blend": "OPAQUE", "two_sided": False, "base": [0.36, 0.37, 0.38],
                                 "roughness": 0.85, "metallic": 0.0, "used_with_nanite": True, "used_with_instanced_static_meshes": True}
    prep_master(mat, False, BM.BLEND_OPAQUE, True)
    g = Graph(mat)
    bc = g.expr("Constant3Vector", -420, -200, constant=unreal.LinearColor(0.36, 0.37, 0.38, 1.0))
    g.out(bc, "", MP.MP_BASE_COLOR)
    r = g.expr("Constant", -420, 40, r=0.85)
    g.out(r, "", MP.MP_ROUGHNESS)
    m = g.expr("Constant", -420, 140, r=0.0)
    g.out(m, "", MP.MP_METALLIC)
    s = g.expr("Constant", -420, 240, r=0.35)
    g.out(s, "", MP.MP_SPECULAR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_frame_ghost():
    name = "M_Con_FrameGhost"
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "frame_ghost", "blend": "TRANSLUCENT", "two_sided": True, "base": [1.0, 0.43, 0.06],
                                 "opacity": 0.38, "emissive": 0.0, "used_with_nanite": True, "used_with_instanced_static_meshes": True}
    prep_master(mat, True, BM.BLEND_TRANSLUCENT, True)
    g = Graph(mat)
    bc = g.expr("Constant3Vector", -420, -200, constant=unreal.LinearColor(1.0, 0.43, 0.06, 1.0))
    g.out(bc, "", MP.MP_BASE_COLOR)
    op = g.expr("Constant", -420, 0, r=0.38)
    g.out(op, "", MP.MP_OPACITY)
    r = g.expr("Constant", -420, 100, r=0.55)
    g.out(r, "", MP.MP_ROUGHNESS)
    m = g.expr("Constant", -420, 200, r=0.0)
    g.out(m, "", MP.MP_METALLIC)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_mi(name: str, master, tex_set: str, tint, rough_scale: float, emissive):
    path = f"{MAT_DIR}/{name}"
    mi = load_optional(path)
    if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
        raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
    if mi is None:
        mi = ASSET_TOOLS.create_asset(name, MAT_DIR, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
        if mi is None:
            raise RuntimeError(f"Could not create {path}")
    else:
        MEL.clear_all_material_instance_parameters(mi)
    MEL.set_material_instance_parent(mi, master)
    tex = {"BaseColorTex": tex_asset(tex_set, "D"), "NormalTex": tex_asset(tex_set, "N"), "ORMTex": tex_asset(tex_set, "ORM")}
    for k, v in tex.items():
        MEL.set_material_instance_texture_parameter_value(mi, k, v)
    MEL.set_material_instance_vector_parameter_value(mi, "Tint", unreal.LinearColor(float(tint[0]), float(tint[1]), float(tint[2]), 1.0))
    MEL.set_material_instance_scalar_parameter_value(mi, "RoughnessScale", float(rough_scale))
    MEL.set_material_instance_vector_parameter_value(mi, "EmissiveColor",
                                                     unreal.LinearColor(float(emissive[0]), float(emissive[1]), float(emissive[2]), 1.0))
    MEL.update_material_instance(mi)
    if not EAL.save_loaded_asset(mi, False):
        error(f"Failed to save {path}")
    REPORT["instances"][path] = {"parent": master.get_name(), "tex_set": tex_set, "tint": list(tint),
                                 "roughness_scale": float(rough_scale), "emissive": list(emissive)}
    return mi


def build_all_materials():
    masters = {}
    for name, default_set in PBR_MASTERS:
        masters[name] = build_pbr_master(name, default_set)
    masters["M_Con_GreyClay"] = build_grey_clay()
    masters["M_Con_FrameGhost"] = build_frame_ghost()
    for mi_name, (parent, tex_set, tint, rough_scale, emissive) in MI_SPECS.items():
        try:
            build_mi(mi_name, masters[parent], tex_set, tint, rough_scale, emissive)
        except Exception as exc:  # noqa: BLE001
            error(f"Building {mi_name} failed: {exc}\n{traceback.format_exc()}")
    log(f"materials: {len(masters)} masters, {len(REPORT['instances'])} instances")


# ===========================================================================
# 3. Static meshes
# ===========================================================================

def import_static_mesh(name: str, src: Path) -> "unreal.StaticMesh":
    staging = f"{MESH_DIR}/_staging"
    if not src.is_file():
        raise RuntimeError(f"source mesh missing: {src}")
    EAL.make_directory(MESH_DIR)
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
    final_path = f"{MESH_DIR}/{name}"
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


def apply_nanite(mesh, name: str, want: bool) -> dict:
    res = {"before": None, "mode": None}
    try:
        ns = mesh.get_editor_property("nanite_settings")
        was = bool(ns.enabled)
        res["before"] = was
        data_ok = True
        if want:
            try:
                data_ok = bool(mesh.has_valid_nanite_data())
            except Exception:
                data_ok = True
        if was != want or (want and not data_ok):
            ns.enabled = want
            applied = False
            try:
                import warnings as _warnings
                sub = None
                with _warnings.catch_warnings():
                    _warnings.simplefilter("ignore")
                    sub = unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)
                if sub is not None:
                    sub.set_nanite_settings(mesh, ns, True)
                    applied = True
                    res["mode"] = "StaticMeshEditorSubsystem.set_nanite_settings(apply=True)"
            except Exception as exc:  # noqa: BLE001
                warn(f"{name}: set_nanite_settings failed ({exc}); property fallback")
            if not applied:
                mesh.set_editor_property("nanite_settings", ns)
                try:
                    mesh.modify()
                    mesh.post_edit_change()
                except Exception:
                    pass
                res["mode"] = "set_editor_property(nanite_settings)"
        else:
            res["mode"] = "unchanged"
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: nanite update failed: {exc}")
    return res


def _agg_counts(agg) -> dict:
    out = {}
    for k in ("box_elems", "convex_elems", "sphere_elems", "sphyl_elems"):
        try:
            out[k.replace("_elems", "")] = len(list(agg.get_editor_property(k) or []))
        except Exception:
            out[k.replace("_elems", "")] = -1
    return out


def set_collision(mesh, name: str, mode: str) -> dict:
    """Configures simple/complex collision directly on the mesh BodySetup.

    The headless editor commandlet has no StaticMeshEditorSubsystem, so EditorStaticMeshLibrary.add_simple_collisions /
    set_collision_complexity are unavailable; BodySetup.agg_geom + collision_trace_flag are exposed to Python and persist.
    Also clears the convex hull that Interchange auto-generates on glTF import.
    """
    info = {"mode": mode}
    CTF = unreal.CollisionTraceFlag
    try:
        bs = mesh.get_editor_property("body_setup")
        if bs is None:
            error(f"{name}: no body_setup on mesh")
            return info
        agg = bs.get_editor_property("agg_geom")
        for k in ("box_elems", "convex_elems", "sphere_elems", "sphyl_elems"):
            try:
                agg.set_editor_property(k, [])
            except Exception as exc:  # noqa: BLE001
                warn(f"{name}: clear {k}: {exc}")
        flag = CTF.CTF_USE_DEFAULT
        label = "CTF_UseDefault"
        if mode == "box":
            bb = mesh.get_bounding_box()
            sx, sy, sz = float(bb.max.x - bb.min.x), float(bb.max.y - bb.min.y), float(bb.max.z - bb.min.z)
            cx, cy, cz = float(bb.min.x + bb.max.x) * 0.5, float(bb.min.y + bb.max.y) * 0.5, float(bb.min.z + bb.max.z) * 0.5
            box = unreal.KBoxElem()
            box.set_editor_property("x", sx)
            box.set_editor_property("y", sy)
            box.set_editor_property("z", sz)
            box.set_editor_property("center", unreal.Vector(cx, cy, cz))
            box.set_editor_property("rotation", unreal.Rotator(0.0, 0.0, 0.0))
            agg.set_editor_property("box_elems", [box])
            info["box_cm"] = [round(sx, 2), round(sy, 2), round(sz, 2)]
            info["box_center_cm"] = [round(cx, 2), round(cy, 2), round(cz, 2)]
        elif mode == "complex":
            # stairs & slopes: walkable triangle-mesh collision, no simple hull
            flag = CTF.CTF_USE_COMPLEX_AS_SIMPLE
            label = "CTF_UseComplexAsSimple"
        elif mode == "none":
            # tools (view model only): no simple collision shapes
            flag = CTF.CTF_USE_DEFAULT
            label = "CTF_UseDefault"
        else:
            error(f"{name}: unknown collision mode {mode}")
        bs.set_editor_property("agg_geom", agg)
        bs.set_editor_property("collision_trace_flag", flag)
        bs.modify()
        mesh.modify()
        info["complexity"] = label
    except Exception as exc:  # noqa: BLE001
        error(f"{name}: set_collision({mode}) failed: {exc}\n{traceback.format_exc()}")
    return info


def read_collision_info(mesh, name: str) -> dict:
    out = {}
    try:
        bs = mesh.get_editor_property("body_setup")
        out["complexity_readback"] = str(bs.get_editor_property("collision_trace_flag"))
        out.update(_agg_counts(bs.get_editor_property("agg_geom")))
    except Exception as exc:  # noqa: BLE001
        out["collision_readback_error"] = str(exc)
    return out


def slot_to_mi_path(slot_name: str, spec_slots: list, index: int, slot_count: int):
    n = (slot_name or "").strip()
    candidates = [n]
    for pref in ("MI_Con_", "MI_"):
        if n.startswith(pref):
            candidates.append(n[len(pref):])
    if ":" in n:
        candidates.append(n.split(":")[0])
    if "." in n:
        candidates.append(n.split(".")[0])
    for base in list(candidates):
        if base in SLOT_TO_MI:
            return f"{MAT_DIR}/{SLOT_TO_MI[base]}"
    # fallback: manifest slot order
    if index < len(spec_slots) and spec_slots[index] in SLOT_TO_MI:
        warn(f"slot '{slot_name}' matched by order -> {spec_slots[index]}")
        return f"{MAT_DIR}/{SLOT_TO_MI[spec_slots[index]]}"
    return None


def finalize_mesh(spec: dict, mesh) -> dict:
    name = spec["asset"]
    slots_out = []
    mats = list(mesh.static_materials or [])
    for i, sm in enumerate(mats):
        slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or "")
        mi_path = slot_to_mi_path(slot_name, spec.get("slots") or [], i, len(mats))
        if not mi_path:
            error(f"{name}: no MI mapping for slot {i} '{slot_name}'")
            slots_out.append({"slot": slot_name, "mi": None})
            continue
        mi = load_asset(mi_path, unreal.MaterialInstanceConstant)
        mesh.set_material(i, mi)
        slots_out.append({"slot": slot_name, "mi": mi_path})

    want_nanite = bool(spec.get("nanite_requested", False))
    nan = apply_nanite(mesh, name, want_nanite)
    col = set_collision(mesh, name, str(spec.get("collision", "box")))

    if not EAL.save_loaded_asset(mesh, False):
        raise RuntimeError(f"failed to save {name}")
    try:
        col.update(read_collision_info(mesh, name))
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: collision readback: {exc}")
    bb = mesh.get_bounding_box()
    info = {
        "asset": name, "path": f"{MESH_DIR}/{name}.{name}", "family": spec.get("family"), "desc": spec.get("desc"),
        "scale_mode": spec.get("scale_mode"), "size_cm": spec.get("size_cm"),
        "source_tris": spec.get("triangles"), "tris_by_slot": spec.get("triangles_by_slot"),
        "bounds_cm": {
            "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
            "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
            "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
        },
        "slots": slots_out, "slot_count": len(mats),
        "nanite_requested": want_nanite, "nanite_was_enabled": nan["before"], "nanite_mode": nan["mode"],
        "collision": col,
        "source_sha1": spec.get("_sha1"),
    }
    try:
        info["lods"] = int(mesh.get_num_lods())
    except Exception:
        pass
    try:
        info["sections"] = int(mesh.get_num_sections(0))
    except Exception:
        pass
    try:
        # NOTE: for Nanite-enabled meshes get_num_triangles(0) reports the simplified Nanite fallback mesh;
        # the real LOD0 triangle count is nanite_triangles (+ source_tris from the generator manifest).
        info["triangles_ue"] = int(mesh.get_num_triangles(0))
        info["vertices_ue"] = int(mesh.get_num_vertices(0))
    except Exception:
        pass
    try:
        info["nanite_enabled"] = bool(mesh.get_editor_property("nanite_settings").enabled)
    except Exception:
        info["nanite_enabled"] = None
    if info.get("nanite_enabled"):
        try:
            info["nanite_valid_data"] = bool(mesh.has_valid_nanite_data())
            info["nanite_triangles"] = int(mesh.get_num_nanite_triangles())
        except Exception:
            pass
    if info.get("nanite_enabled") != want_nanite or (want_nanite and info.get("nanite_valid_data") is False):
        warn(f"{name}: Nanite state mismatch (enabled={info.get('nanite_enabled')}, valid={info.get('nanite_valid_data')}, want={want_nanite})")
    return info


def import_all_meshes(prev_report: dict):
    manifest = json.loads((SRC_GEN / "manifest_generated.json").read_text(encoding="utf-8"))
    prev_meshes = prev_report.get("meshes") or {}
    t0 = time.time()
    reused = 0
    for spec in manifest["meshes"]:
        name = spec["asset"]
        src = SRC_GEN / spec["file"]
        try:
            sha = sha1_file(src)
            spec["_sha1"] = sha
            prev = prev_meshes.get(name)
            final_path = f"{MESH_DIR}/{name}"
            if prev and prev.get("source_sha1") == sha and asset_exists(final_path):
                mesh = load_asset(final_path, unreal.StaticMesh)
                info = finalize_mesh(spec, mesh)
                info["reused_import"] = True
                reused += 1
            else:
                mesh = import_static_mesh(name, src)
                info = finalize_mesh(spec, mesh)
                info["reused_import"] = False
            REPORT["meshes"][name] = info
            sz = info["bounds_cm"]["size"]
            mn = info["bounds_cm"]["min"]
            log(f"mesh {name:<22} {'(reused) ' if info['reused_import'] else ''}src_tris {str(info.get('source_tris')):>5} "
                f"nanite_tris {str(info.get('nanite_triangles', '-')):>5} "
                f"size {sz[0]:>6.1f}x{sz[1]:>6.1f}x{sz[2]:>6.1f} min ({mn[0]:.1f},{mn[1]:.1f},{mn[2]:.1f}) "
                f"nanite {info.get('nanite_enabled')} col {info['collision'].get('complexity')} "
                f"readback {info['collision'].get('complexity_readback')} box={info['collision'].get('box', 0)} conv={info['collision'].get('convex', 0)} "
                f"slots {len(info['slots'])} {[s['slot'] for s in info['slots']]}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")
    try:
        if EAL.does_directory_exist(f"{MESH_DIR}/_staging"):
            EAL.delete_directory(f"{MESH_DIR}/_staging")
    except Exception:
        pass
    log(f"meshes: {len(REPORT['meshes'])}/{len(manifest['meshes'])} imported/finalized in {time.time() - t0:.1f}s (reused {reused})")


# ===========================================================================
# main
# ===========================================================================

def main():
    t0 = time.time()
    log("=== construction asset import start ===")
    prev = load_prev_report()
    try:
        EAL.make_directory(TEX_DIR)
        EAL.make_directory(MAT_DIR)
        EAL.make_directory(MESH_DIR)
    except Exception as exc:  # noqa: BLE001
        warn(f"make_directory: {exc}")
    for step, fn in (("textures", lambda: import_all_textures(prev)),
                     ("materials", build_all_materials),
                     ("meshes", lambda: import_all_meshes(prev))):
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            error(f"step '{step}' failed: {exc}\n{traceback.format_exc()}")
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    REPORT["summary"] = {
        "textures": len(REPORT["textures"]),
        "masters": sum(1 for v in REPORT["materials"].values() if str(v.get("kind", "")).endswith("master") or v.get("kind") in ("grey_clay", "frame_ghost")),
        "instances": len(REPORT["instances"]),
        "meshes": len(REPORT["meshes"]),
        "nanite_on": sum(1 for m in REPORT["meshes"].values() if m.get("nanite_enabled")),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        unreal.log_warning(f"[ExoCon] could not write report: {exc}")
    log(f"=== construction asset import done: {REPORT['summary']} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
