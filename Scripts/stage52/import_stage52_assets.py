# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - UE 5.9 import of the components + new construction assets.

Run through Scripts/stage52/run_import.ps1 (wraps Scripts/vegetation/run_ue_python.ps1 with retry):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\stage52\\run_import.ps1

What it builds (idempotent, safe to re-run):
  /Game/Components/Textures/T_Comp{Metal,Dark,Carbon,PCB}_{D,N,ORM}      4 component tiling PBR sets (512^2)
  /Game/Construction/Textures/T_Con_Concrete_{D,N,ORM}                  1 concrete PBR set (1024^2, NEW asset only)
  /Game/Components/Materials/M_Comp_PBR                                  component master material
      BaseColor = BaseColorTex.RGB * Tint; Normal = NormalTex; AO = ORM.R;
      Roughness = ORM.G * RoughnessScale; Metallic = ORM.B * MetallicScale; Emissive = EmissiveColor (HDR)
      usage flags: StaticMesh + InstancedStaticMeshes + Nanite
  /Game/Components/Materials/MI_Comp_*                                   19 instances (slot name Comp_* -> MI_Comp_*)
  /Game/Construction/Materials/MI_Con_Concrete                           NEW instance of the existing M_Con_Stone master
  /Game/Components/Meshes/SM_Comp_<id>                                   16 component meshes (centred, +Z up, no collision)
  /Game/Construction/Meshes/SM_Con_<name>                                10 block meshes (existing MI_Con_* / MI_Con_Concrete,
                                                                         Nanite ON when > 2000 tris, simple box collision)
  Scripts/stage52/import_report.json                                     report + verification table

Existing /Game/Construction assets are never overwritten (only MI_Con_Concrete + T_Con_Concrete_* are new files).

Prerequisites: python Scripts/stage52/gen_stage52_textures.py && python Scripts/stage52/gen_stage52_components.py
               && python Scripts/stage52/gen_stage52_blocks.py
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
MP = unreal.MaterialProperty
BM = unreal.BlendMode
ST = unreal.MaterialSamplerType

COMP_DIR = "/Game/Components"
COMP_TEX = f"{COMP_DIR}/Textures"
COMP_MAT = f"{COMP_DIR}/Materials"
COMP_MESH = f"{COMP_DIR}/Meshes"
CON_DIR = "/Game/Construction"
CON_TEX = f"{CON_DIR}/Textures"
CON_MAT = f"{CON_DIR}/Materials"
CON_MESH = f"{CON_DIR}/Meshes"

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "stage52" / "import_stage52_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_ROOT = ROOT / "SourceArt" / "Stage52"
SRC_TEX = SRC_ROOT / "Textures"
SRC_COMP = SRC_ROOT / "Generated" / "Components"
SRC_BLOCKS = SRC_ROOT / "Generated" / "Blocks"
REPORT_PATH = SCRIPT_PATH.parent / "import_report.json"

ERRORS: list = []
REPORT = {"textures": [], "materials": {}, "instances": {}, "meshes": {}, "verification": {}, "warnings": [], "errors": []}

COMP_TEX_SETS = ["CompMetal", "CompDark", "CompCarbon", "CompPCB"]
CON_TEX_SETS = ["Con_Concrete"]

# MI_Comp_* specs: MI name -> (texture set, Tint, RoughnessScale, MetallicScale, EmissiveColor HDR)
# glTF slot "Comp_Steel" -> MI asset "MI_Comp_Steel" in /Game/Components/Materials.
MI_COMP_SPECS = {
    "MI_Comp_Steel":         ("CompMetal", (0.62, 0.67, 0.74), 1.00, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_SteelLight":    ("CompMetal", (0.86, 0.89, 0.93), 0.72, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_DarkSteel":     ("CompDark",  (0.24, 0.27, 0.32), 0.90, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_Iron":          ("CompDark",  (0.40, 0.36, 0.32), 1.15, 0.90, (0.0, 0.0, 0.0)),
    "MI_Comp_Copper":        ("CompMetal", (0.95, 0.48, 0.22), 1.05, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_Brass":         ("CompMetal", (0.86, 0.66, 0.26), 0.95, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_Gold":          ("CompMetal", (0.95, 0.76, 0.32), 0.75, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_Cobalt":        ("CompMetal", (0.12, 0.30, 0.82), 0.80, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_Plastic":       ("CompDark",  (0.085, 0.09, 0.10), 1.10, 0.00, (0.0, 0.0, 0.0)),
    "MI_Comp_PlasticOrange": ("CompDark",  (0.96, 0.36, 0.06), 1.00, 0.00, (0.0, 0.0, 0.0)),
    "MI_Comp_PlasticWhite":  ("CompDark",  (0.88, 0.89, 0.90), 1.20, 0.00, (0.0, 0.0, 0.0)),
    "MI_Comp_PCB":           ("CompPCB",   (1.00, 1.00, 1.00), 1.00, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_Carbon":        ("CompCarbon", (0.30, 0.32, 0.36), 1.00, 1.00, (0.0, 0.0, 0.0)),
    "MI_Comp_CrystalViolet": ("CompDark",  (0.36, 0.12, 0.72), 0.55, 0.00, (2.4, 0.55, 7.2)),
    "MI_Comp_GlowCyan":      ("CompDark",  (0.04, 0.30, 0.42), 0.70, 0.00, (0.25, 3.6, 7.0)),
    "MI_Comp_GlowOrange":    ("CompDark",  (0.45, 0.15, 0.02), 0.70, 0.00, (8.0, 2.6, 0.25)),
    "MI_Comp_GlowUranium":   ("CompDark",  (0.08, 0.42, 0.30), 0.60, 0.00, (0.35, 6.5, 4.0)),
    "MI_Comp_GlowBlue":      ("CompDark",  (0.06, 0.16, 0.50), 0.60, 0.00, (0.5, 1.8, 8.5)),
    "MI_Comp_Rubber":        ("CompDark",  (0.07, 0.07, 0.075), 1.25, 0.00, (0.0, 0.0, 0.0)),
}

# block glTF slot name -> existing /Game/Construction/Materials MI (+ the new Concrete MI)
BLOCK_SLOT_TO_MI = {
    "MetalPanel": "MI_Con_MetalPanel", "MetalOrange": "MI_Con_MetalOrange", "MetalDark": "MI_Con_MetalDark",
    "MetalLight": "MI_Con_MetalLight", "Copper": "MI_Con_Copper", "DeviceMetal": "MI_Con_DeviceMetal",
    "Rubber": "MI_Con_Rubber", "Concrete": "MI_Con_Concrete",
    "LED_Green": "MI_Con_LED_Green", "LED_Orange": "MI_Con_LED_Orange", "LED_Cyan": "MI_Con_LED_Cyan", "LED_Red": "MI_Con_LED_Red",
}


def log(msg: str) -> None:
    unreal.log(f"[Exo52] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[Exo52] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[Exo52] {msg}")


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


def load_prev_report() -> dict:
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
        tex.set_editor_property("flip_green_channel", False)  # authored DirectX (green-down)
        tex.set_editor_property("compression_no_alpha", True)
    else:
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)


def import_texture(src: Path, dest_dir: str, dest_name: str, kind: str, prev_tex: dict):
    if not src.is_file():
        raise RuntimeError(f"Source texture missing: {src}")
    EAL.make_directory(dest_dir)
    asset_path = f"{dest_dir}/{dest_name}"
    sha = sha1_file(src)
    prev = prev_tex.get(asset_path)
    if prev and prev.get("sha1") == sha and asset_exists(asset_path):
        tex = load_asset(asset_path, unreal.Texture2D)
        REPORT["textures"].append({"path": asset_path, "source": str(src.relative_to(ROOT)), "kind": kind, "sha1": sha, "reused": True})
        return tex
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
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
    tex = load_asset(asset_path, unreal.Texture2D)
    configure_texture(tex, kind)
    if not EAL.save_loaded_asset(tex, False):
        raise RuntimeError(f"Failed to save texture {asset_path}")
    REPORT["textures"].append({"path": asset_path, "source": str(src.relative_to(ROOT)), "kind": kind, "sha1": sha, "reused": False})
    return tex


def import_all_textures(prev_report: dict) -> None:
    prev_tex = {t.get("path"): t for t in (prev_report.get("textures") or []) if isinstance(t, dict)}
    for name in COMP_TEX_SETS:
        for suffix in ("D", "N", "ORM"):
            import_texture(SRC_TEX / f"T_{name}_{suffix}.png", COMP_TEX, f"T_{name}_{suffix}", suffix, prev_tex)
    for name in CON_TEX_SETS:
        for suffix in ("D", "N", "ORM"):
            import_texture(SRC_TEX / f"T_{name}_{suffix}.png", CON_TEX, f"T_{name}_{suffix}", suffix, prev_tex)
    log(f"textures: {len(REPORT['textures'])} processed ({sum(1 for t in REPORT['textures'] if t.get('reused'))} reused, {sum(1 for t in REPORT['textures'] if not t.get('reused'))} imported)")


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


def ensure_material(mat_dir: str, name: str):
    EAL.make_directory(mat_dir)
    path = f"{mat_dir}/{name}"
    mat = load_optional(path)
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{path} exists but is not a Material")
    created = False
    if mat is None:
        mat = ASSET_TOOLS.create_asset(name, mat_dir, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {path}")
        created = True
    return mat, created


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


def build_comp_master():
    name = "M_Comp_PBR"
    path = f"{COMP_MAT}/{name}"
    mat, _ = ensure_material(COMP_MAT, name)
    REPORT["materials"][path] = {"kind": "comp_pbr_master", "blend": "OPAQUE", "two_sided": False,
                                 "used_with_nanite": True, "used_with_instanced_static_meshes": True}
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", BM.BLEND_OPAQUE)
    mat.set_editor_property("two_sided", False)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", True)
    try:
        mat.set_editor_property("used_with_nanite", True)
    except Exception as exc:  # noqa: BLE001
        warn(f"{path}: could not set used_with_nanite ({exc})")
    g = Graph(mat)
    d_tex = load_asset(f"{COMP_TEX}/T_CompMetal_D", unreal.Texture2D)
    n_tex = load_asset(f"{COMP_TEX}/T_CompMetal_N", unreal.Texture2D)
    orm_tex = load_asset(f"{COMP_TEX}/T_CompMetal_ORM", unreal.Texture2D)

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
    # Metallic = ORM.B * MetallicScale (0 -> dielectric plastic/rubber/crystal MIs)
    m_scale = g.expr("ScalarParameter", -900, 700, parameter_name="MetallicScale", default_value=1.0)
    mul_m = g.expr("Multiply", -450, 620)
    g.link(ts_orm, ["B"], mul_m, "A")
    g.link(m_scale, "", mul_m, "B")
    g.out(mul_m, "", MP.MP_METALLIC)
    # Emissive = EmissiveColor (HDR; black by default)
    emis = g.expr("VectorParameter", -900, 900, parameter_name="EmissiveColor", default_value=unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    g.out(emis, ["RGB", "RGBA"], MP.MP_EMISSIVE_COLOR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_mi(mi_dir: str, name: str, master, tex_dir: str, tex_set: str, tint, rough_scale: float,
             metal_scale: float | None, emissive, extra=None) -> None:
    path = f"{mi_dir}/{name}"
    mi = load_optional(path)
    if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
        raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
    if mi is None:
        mi = ASSET_TOOLS.create_asset(name, mi_dir, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
        if mi is None:
            raise RuntimeError(f"Could not create {path}")
    else:
        MEL.clear_all_material_instance_parameters(mi)
    MEL.set_material_instance_parent(mi, master)
    MEL.set_material_instance_texture_parameter_value(mi, "BaseColorTex", load_asset(f"{tex_dir}/T_{tex_set}_D", unreal.Texture2D))
    MEL.set_material_instance_texture_parameter_value(mi, "NormalTex", load_asset(f"{tex_dir}/T_{tex_set}_N", unreal.Texture2D))
    MEL.set_material_instance_texture_parameter_value(mi, "ORMTex", load_asset(f"{tex_dir}/T_{tex_set}_ORM", unreal.Texture2D))
    MEL.set_material_instance_vector_parameter_value(mi, "Tint", unreal.LinearColor(float(tint[0]), float(tint[1]), float(tint[2]), 1.0))
    MEL.set_material_instance_scalar_parameter_value(mi, "RoughnessScale", float(rough_scale))
    if metal_scale is not None:
        MEL.set_material_instance_scalar_parameter_value(mi, "MetallicScale", float(metal_scale))
    MEL.set_material_instance_vector_parameter_value(mi, "EmissiveColor",
                                                     unreal.LinearColor(float(emissive[0]), float(emissive[1]), float(emissive[2]), 1.0))
    MEL.update_material_instance(mi)
    if not EAL.save_loaded_asset(mi, False):
        error(f"Failed to save {path}")
    entry = {"parent": master.get_name(), "tex_set": tex_set, "tint": list(tint), "roughness_scale": float(rough_scale),
             "emissive": list(emissive)}
    if metal_scale is not None:
        entry["metallic_scale"] = float(metal_scale)
    if extra:
        entry.update(extra)
    REPORT["instances"][path] = entry


def build_all_materials() -> None:
    master = build_comp_master()
    for mi_name, (tex_set, tint, rough_scale, metal_scale, emissive) in MI_COMP_SPECS.items():
        try:
            build_mi(COMP_MAT, mi_name, master, COMP_TEX, tex_set, tint, rough_scale, metal_scale, emissive)
        except Exception as exc:  # noqa: BLE001
            error(f"Building {mi_name} failed: {exc}\n{traceback.format_exc()}")
    # new construction instance on the EXISTING M_Con_Stone master (master untouched)
    try:
        stone = load_asset(f"{CON_MAT}/M_Con_Stone", unreal.Material)
        build_mi(CON_MAT, "MI_Con_Concrete", stone, CON_TEX, "Con_Concrete", (1.0, 1.0, 1.0), 1.0, None, (0.0, 0.0, 0.0),
                 extra={"new_construction_asset": True, "note": "child of existing M_Con_Stone; overrides BaseColorTex/NormalTex/ORMTex with T_Con_Concrete_*"})
    except Exception as exc:  # noqa: BLE001
        error(f"Building MI_Con_Concrete failed: {exc}\n{traceback.format_exc()}")
    log(f"materials: 1 component master + {len(MI_COMP_SPECS)} component MIs + 1 new construction MI")


# ===========================================================================
# 3. Static meshes
# ===========================================================================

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
    """Writes BodySetup directly (headless commandlet has no StaticMeshEditorSubsystem)."""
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
            flag = CTF.CTF_USE_COMPLEX_AS_SIMPLE
            label = "CTF_UseComplexAsSimple"
        elif mode == "none":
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


def read_collision_info(mesh) -> dict:
    out = {}
    try:
        bs = mesh.get_editor_property("body_setup")
        out["complexity_readback"] = str(bs.get_editor_property("collision_trace_flag"))
        out.update(_agg_counts(bs.get_editor_property("agg_geom")))
    except Exception as exc:  # noqa: BLE001
        out["collision_readback_error"] = str(exc)
    return out


def import_static_mesh(name: str, src: Path, dest_dir: str):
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


def slot_to_mi_path(kind: str, slot_name: str, spec_slots: list, index: int):
    n = (slot_name or "").strip()
    for cand in (n, n.split(":")[0], n.split(".")[0]):
        if kind == "component":
            name = cand if cand.startswith("MI_") else ("MI_" + cand)
            if name in MI_COMP_SPECS:
                return f"{COMP_MAT}/{name}"
        else:
            if cand in BLOCK_SLOT_TO_MI:
                return f"{CON_MAT}/{BLOCK_SLOT_TO_MI[cand]}"
            for pref in ("MI_Con_", "MI_"):
                if cand.startswith(pref) and ("MI_Con_" + cand[len(pref):]) in BLOCK_SLOT_TO_MI.values():
                    return f"{CON_MAT}/MI_Con_{cand[len(pref):]}"
    if index < len(spec_slots):
        s = spec_slots[index]
        if kind == "component" and s.startswith("Comp_"):
            warn(f"slot '{slot_name}' matched by order -> {s}")
            return f"{COMP_MAT}/MI_Comp_{s[len('Comp_'):]}"
        if kind == "block" and s in BLOCK_SLOT_TO_MI:
            warn(f"slot '{slot_name}' matched by order -> {s}")
            return f"{CON_MAT}/{BLOCK_SLOT_TO_MI[s]}"
    return None


def finalize_mesh(spec: dict, mesh, kind: str, manifest: dict) -> dict:
    name = spec["asset"]
    dest_dir = COMP_MESH if kind == "component" else CON_MESH
    slots_out = []
    mats = list(mesh.static_materials or [])
    expected_slots = spec.get("slots") or []
    if len(mats) != len(expected_slots):
        warn(f"{name}: mesh has {len(mats)} material slots, manifest expects {len(expected_slots)}")
    for i, sm in enumerate(mats):
        slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or "")
        mi_path = slot_to_mi_path(kind, slot_name, expected_slots, i)
        if not mi_path:
            error(f"{name}: no MI mapping for slot {i} '{slot_name}'")
            slots_out.append({"slot": slot_name, "mi": None})
            continue
        mi = load_asset(mi_path, unreal.MaterialInstanceConstant)
        mesh.set_material(i, mi)
        slots_out.append({"slot": slot_name, "mi": mi_path, "mi_name": mi.get_name()})

    want_nanite = bool(spec.get("nanite_requested", False))
    nan = apply_nanite(mesh, name, want_nanite)
    col = set_collision(mesh, name, str(spec.get("collision", "box")))

    if not EAL.save_loaded_asset(mesh, False):
        raise RuntimeError(f"failed to save {name}")
    try:
        col.update(read_collision_info(mesh))
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: collision readback: {exc}")
    bb = mesh.get_bounding_box()
    info = {
        "asset": name, "path": f"{dest_dir}/{name}.{name}", "kind": kind, "family": spec.get("family"),
        "desc": spec.get("desc"), "cell_cm": spec.get("cell_cm"), "size_cm": spec.get("size_cm"),
        "source_tris": spec.get("triangles"), "tris_by_slot": spec.get("triangles_by_slot"),
        "bounds_cm": {
            "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
            "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
            "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
        },
        "slots": slots_out, "slot_count": len(mats),
        "nanite_requested": want_nanite, "nanite_was_enabled": nan["before"], "nanite_mode": nan["mode"],
        "collision": col, "source_sha1": spec.get("_sha1"),
        "manifest_bounds_cm": manifest.get("bounds_cm"),
    }
    for key in ("checks",):
        if key in manifest:
            info[key] = manifest[key]
    try:
        info["lods"] = int(mesh.get_num_lods())
    except Exception:
        pass
    try:
        info["sections"] = int(mesh.get_num_sections(0))
    except Exception:
        pass
    try:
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
        error(f"{name}: Nanite state mismatch (enabled={info.get('nanite_enabled')}, valid={info.get('nanite_valid_data')}, want={want_nanite})")
    return info


def import_manifest_meshes(kind: str, manifest_path: Path, gen_dir: Path, prev_meshes: dict, label: str) -> None:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    dest_dir = COMP_MESH if kind == "component" else CON_MESH
    t0 = time.time()
    reused = 0
    for spec in manifest["meshes"]:
        name = spec["asset"]
        src = gen_dir / spec["file"]
        try:
            sha = sha1_file(src)
            spec["_sha1"] = sha
            prev = prev_meshes.get(name)
            final_path = f"{dest_dir}/{name}"
            if prev and prev.get("source_sha1") == sha and asset_exists(final_path):
                mesh = load_asset(final_path, unreal.StaticMesh)
                info = finalize_mesh(spec, mesh, kind, spec)
                info["reused_import"] = True
                reused += 1
            else:
                mesh = import_static_mesh(name, src, dest_dir)
                info = finalize_mesh(spec, mesh, kind, spec)
                info["reused_import"] = False
            REPORT["meshes"][name] = info
            sz = info["bounds_cm"]["size"]
            mn = info["bounds_cm"]["min"]
            log(f"[{label}] {name:<30} {'(reused) ' if info['reused_import'] else '(import) '}src_tris {str(info.get('source_tris')):>5} "
                f"nanite_tris {str(info.get('nanite_triangles', '-')):>5} size {sz[0]:>6.1f}x{sz[1]:>6.1f}x{sz[2]:>6.1f} "
                f"min ({mn[0]:.1f},{mn[1]:.1f},{mn[2]:.1f}) nanite {info.get('nanite_enabled')} col {info['collision'].get('mode')} "
                f"slots {len(info['slots'])} {[s['slot'] for s in info['slots']]}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")
    try:
        if EAL.does_directory_exist(f"{dest_dir}/_staging"):
            EAL.delete_directory(f"{dest_dir}/_staging")
    except Exception:
        pass
    log(f"[{label}] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s (reused {reused})")


# ===========================================================================
# 4. Verification: reload every expected asset from disk and check bounds/materials/tris
# ===========================================================================

def reload_package_of(asset_path: str) -> bool:
    """Reload the asset package from disk so verification reads the persisted asset.

    Freshly imported static meshes in the importing session can report pre-build (reduced) triangle
    counts until their package is reloaded; the saved .uasset itself already holds the full mesh.
    """
    try:
        asset = EAL.load_asset(asset_path)
        if asset is None:
            return False
        pkg = asset.get_outermost()
        return bool(unreal.EditorLoadingAndSavingUtils.reload_packages([pkg], unreal.ReloadPackagesInteractionMode.ASSUME_POSITIVE))
    except Exception as exc:  # noqa: BLE001
        warn(f"reload_packages failed for {asset_path}: {exc}")
        return False


def verify_all() -> None:
    log("=== verification table (reloaded from asset registry) ===")
    log(f"{'asset':<32} {'exists':<6} {'tris':>6} {'ntris':>6} {'min (x,y,z) cm':<24} {'size (x,y,z) cm':<22} {'nanite':<6} {'slots':<5} {'col':<8} {'result'}")
    for name, info in REPORT["meshes"].items():
        ver = {"exists": False, "problems": []}
        path = info["path"].split(".")[0]
        try:
            if not asset_exists(path):
                ver["problems"].append("asset missing")
            else:
                ver["reloaded"] = reload_package_of(path)
                mesh = load_asset(path, unreal.StaticMesh)
                ver["exists"] = True
                bb = mesh.get_bounding_box()
                mn = [float(bb.min.x), float(bb.min.y), float(bb.min.z)]
                mx = [float(bb.max.x), float(bb.max.y), float(bb.max.z)]
                sz = [mx[i] - mn[i] for i in range(3)]
                ver["bounds_min"] = [round(v, 2) for v in mn]
                ver["bounds_max"] = [round(v, 2) for v in mx]
                ver["size"] = [round(v, 2) for v in sz]
                tris = int(mesh.get_num_triangles(0))
                ntri = int(mesh.get_num_nanite_triangles()) if mesh.get_editor_property("nanite_settings").enabled else None
                ver["tris_ue"] = tris
                ver["nanite_tris"] = ntri
                ver["triangles_ok"] = (ntri if ntri is not None else tris) == int(info["source_tris"])
                if not ver["triangles_ok"]:
                    ver["problems"].append(f"tris {ntri if ntri is not None else tris} != source {info['source_tris']}")
                # bounds vs manifest (tolerance 0.35 cm for float/Interchange rounding)
                exp_min = (info.get("manifest_bounds_cm") or {}).get("min")
                exp_max = (info.get("manifest_bounds_cm") or {}).get("max")
                if exp_min and exp_max:
                    derr = max(max(abs(mn[i] - exp_min[i]), abs(mx[i] - exp_max[i])) for i in range(3))
                    ver["bounds_max_dev_cm"] = round(derr, 3)
                    ver["bounds_ok"] = bool(derr <= 0.35)
                    if derr > 0.35:
                        ver["problems"].append(f"bounds dev {derr:.2f} cm vs manifest {exp_min}..{exp_max}")
                # assigned material instances (override materials on the mesh)
                mats = []
                n_slots = len(list(mesh.static_materials or []))
                for i in range(n_slots):
                    mo = mesh.get_material(i)
                    mats.append(mo.get_name() if mo is not None else None)
                ver["materials"] = mats
                ver["slot_count"] = len(mats)
                ver["slots_ok"] = len(mats) == int(info["slot_count"]) and all(m is not None for m in mats)
                if not ver["slots_ok"]:
                    ver["problems"].append("material slots not fully assigned")
                # nanite
                ns = mesh.get_editor_property("nanite_settings")
                ver["nanite_enabled"] = bool(ns.enabled)
                if ver["nanite_enabled"] != bool(info["nanite_requested"]):
                    ver["problems"].append(f"nanite {ver['nanite_enabled']} != requested {info['nanite_requested']}")
                if ver["nanite_enabled"] and not bool(mesh.has_valid_nanite_data()):
                    ver["problems"].append("nanite data invalid")
                # collision readback
                bs = mesh.get_editor_property("body_setup")
                agg = bs.get_editor_property("agg_geom")
                ver["collision_boxes"] = len(list(agg.get_editor_property("box_elems") or []))
                ver["collision_convex"] = len(list(agg.get_editor_property("convex_elems") or []))
                ver["collision_flag"] = str(bs.get_editor_property("collision_trace_flag"))
                mode = info["collision"].get("mode")
                if mode == "box" and ver["collision_boxes"] != 1:
                    ver["problems"].append(f"expected 1 box collision element, got {ver['collision_boxes']}")
                if mode == "none" and (ver["collision_boxes"] or ver["collision_convex"]):
                    ver["problems"].append("expected no simple collision")
                if mode == "box":
                    # box size must match mesh bounds
                    box = list(agg.get_editor_property("box_elems") or [])[0]
                    bx_ = [float(box.get_editor_property("x")), float(box.get_editor_property("y")), float(box.get_editor_property("z"))]
                    ver["collision_box_cm"] = [round(v, 2) for v in bx_]
                    if max(abs(bx_[i] - sz[i]) for i in range(3)) > 0.5:
                        ver["problems"].append(f"collision box size {bx_} != bounds {sz}")
        except Exception as exc:  # noqa: BLE001
            ver["problems"].append(f"verification exception: {exc}")
        ver["ok"] = ver["exists"] and not ver["problems"]
        if not ver["ok"]:
            error(f"verification {name}: {ver['problems']}")
        REPORT["verification"][name] = ver
        log(f"{name:<32} {str(ver['exists']):<6} {str(ver.get('tris_ue', '-')):>6} {str(ver.get('nanite_tris', '-')):>6} "
            f"{str(ver.get('bounds_min')):<24} {str(ver.get('size')):<22} {str(ver.get('nanite_enabled')):<6} {str(ver.get('slot_count')):<5} "
            f"{str(info['collision'].get('mode')):<8} {'OK' if ver['ok'] else 'FAIL ' + str(ver['problems'])}")
    # asset existence checks for textures / materials / instances
    missing = []
    for t in REPORT["textures"]:
        if not asset_exists(t["path"]):
            missing.append(t["path"])
    for p in REPORT["materials"]:
        if not asset_exists(p):
            missing.append(p)
    for p in REPORT["instances"]:
        if not asset_exists(p):
            missing.append(p)
    REPORT["verification"]["_missing_assets"] = missing
    if missing:
        error(f"missing assets after import: {missing}")


# ===========================================================================
# main
# ===========================================================================

def main():
    t0 = time.time()
    log("=== Stage 5.2 asset import start ===")
    prev = load_prev_report()
    prev_meshes = prev.get("meshes") or {}
    for d in (COMP_TEX, COMP_MAT, COMP_MESH, CON_TEX, CON_MAT, CON_MESH):
        try:
            EAL.make_directory(d)
        except Exception as exc:  # noqa: BLE001
            warn(f"make_directory {d}: {exc}")
    steps = [
        ("textures", lambda: import_all_textures(prev)),
        ("materials", build_all_materials),
        ("component meshes", lambda: import_manifest_meshes("component", SRC_COMP / "manifest_components.json", SRC_COMP, prev_meshes, "comp")),
        ("block meshes", lambda: import_manifest_meshes("block", SRC_BLOCKS / "manifest_blocks.json", SRC_BLOCKS, prev_meshes, "block")),
        ("verification", verify_all),
    ]
    for step, fn in steps:
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            error(f"step '{step}' failed: {exc}\n{traceback.format_exc()}")
    comp_meshes = {k: v for k, v in REPORT["meshes"].items() if v.get("kind") == "component"}
    block_meshes = {k: v for k, v in REPORT["meshes"].items() if v.get("kind") == "block"}
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    REPORT["summary"] = {
        "textures": len(REPORT["textures"]),
        "component_textures": sum(1 for t in REPORT["textures"] if t["path"].startswith(COMP_TEX)),
        "construction_textures_new": sum(1 for t in REPORT["textures"] if t["path"].startswith(CON_TEX)),
        "master_materials": sum(1 for p, v in REPORT["materials"].items() if v.get("kind") == "comp_pbr_master"),
        "master_paths": [p for p, v in REPORT["materials"].items() if v.get("kind") == "comp_pbr_master"],
        "material_instances": len(REPORT["instances"]),
        "component_instances": sum(1 for p in REPORT["instances"] if p.startswith(COMP_MAT)),
        "construction_instances_new": sum(1 for p in REPORT["instances"] if p.startswith(CON_MAT)),
        "meshes": len(REPORT["meshes"]),
        "component_meshes": len(comp_meshes),
        "block_meshes": len(block_meshes),
        "nanite_on": sum(1 for m in REPORT["meshes"].values() if m.get("nanite_enabled")),
        "verified_ok": sum(1 for k, v in REPORT["verification"].items() if isinstance(v, dict) and v.get("ok")),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        unreal.log_warning(f"[Exo52] could not write report: {exc}")
    log(f"=== Stage 5.2 asset import done: {REPORT['summary']} in {REPORT['seconds']}s ===")
    if ERRORS:
        unreal.log_error(f"[Exo52] FINISHED WITH {len(ERRORS)} ERRORS")


if __name__ == "__main__":
    main()
