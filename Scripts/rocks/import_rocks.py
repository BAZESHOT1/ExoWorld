# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent ROCKS) - loose rock asset import (Unreal Engine 5.9 editor Python).

Run headless:
    .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\rocks\\import_rocks.py -LogName rocks_import

What it builds (all idempotent, safe to re-run):
  /Game/Rocks/Textures/T_Rock{Stone,Moss,Soil}_{D,N,ORM}     9 procedural tiling PBR textures (512x512)
  /Game/Rocks/Materials/M_Rock_PBR                           opaque PBR master (BaseColorTex*Tint, NormalTex, ORM, EmissiveColor)
  /Game/Rocks/Materials/MI_Rock_{StoneA..E,Moss,Soil}        7 material instances (glTF slot name == MI suffix)
  /Game/Rocks/Materials/M_RockHighlight                      hover shell material: translucent, two-sided orange (base 1.0, 0.45, 0.07 + emissive glow, opacity 0.50)
  /Game/Rocks/Meshes/SM_LooseRock_1..5                       static meshes imported from SourceArt/Rocks/Generated/*.gltf
                                                             (Interchange; 320 tris, no Nanite, no collision, 1 LOD; slots -> MI_Rock_*)
  SourceArt/Rocks/import_report.json                         full report (textures, materials, instances, meshes, errors)

Prerequisites: python Scripts/rocks/gen_loose_rocks.py && python Scripts/rocks/gen_rock_textures.py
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
SM = unreal.MaterialShadingModel
ST = unreal.MaterialSamplerType

ROCKS_DIR = "/Game/Rocks"
TEX_DIR = f"{ROCKS_DIR}/Textures"
MAT_DIR = f"{ROCKS_DIR}/Materials"
MESH_DIR = f"{ROCKS_DIR}/Meshes"

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "rocks" / "import_rocks.py"
SRC_ROOT = SCRIPT_PATH.parent.parent.parent / "SourceArt" / "Rocks"
SRC_TEX = SRC_ROOT / "Textures"
SRC_GEN = SRC_ROOT / "Generated"
REPORT_PATH = SRC_ROOT / "import_report.json"

ERRORS: list[str] = []
REPORT: dict = {"textures": [], "materials": {}, "instances": {}, "meshes": {}, "warnings": [], "errors": []}

TEX_SETS = ["RockStone", "RockMoss", "RockSoil"]

# glTF material slot name -> MI name
SLOT_TO_MI = {
    "StoneA": "MI_Rock_StoneA", "StoneB": "MI_Rock_StoneB", "StoneC": "MI_Rock_StoneC",
    "StoneD": "MI_Rock_StoneD", "StoneE": "MI_Rock_StoneE", "Moss": "MI_Rock_Moss", "Soil": "MI_Rock_Soil",
}

# MI name -> (texture set, Tint (linear RGB multiplier), RoughnessScale)
MI_SPECS = {
    "MI_Rock_StoneA": ("RockStone", (0.95, 0.95, 0.97), 0.98),   # neutral grey field stone
    "MI_Rock_StoneB": ("RockStone", (1.10, 0.96, 0.82), 1.02),   # warm brown-grey
    "MI_Rock_StoneC": ("RockStone", (0.60, 0.63, 0.70), 0.92),   # dark basalt / slate
    "MI_Rock_StoneD": ("RockStone", (1.18, 1.08, 0.90), 1.05),   # pale sandstone
    "MI_Rock_StoneE": ("RockStone", (0.84, 0.94, 0.80), 0.98),   # grey-green mossy stone
    "MI_Rock_Moss": ("RockMoss", (1.55, 1.65, 1.25), 1.0),       # moss / lichen cap
    "MI_Rock_Soil": ("RockSoil", (1.35, 1.12, 0.92), 1.0),       # soil base
}

HIGHLIGHT_NAME = "M_RockHighlight"
HIGHLIGHT_RGB = (1.0, 0.45, 0.07)
# Lit translucent (same recipe as the proven /Game/Construction/Materials/M_Con_FrameGhost: orange base colour +
# opacity + roughness, two-sided) plus a strong orange emissive so the shell still glows orange in shadow.
# (An earlier "Unlit" variant rendered as a dark translucent layer in game - the lit + emissive recipe is reliable.)
HIGHLIGHT_EMISSIVE = (1.25, 0.42, 0.04)
HIGHLIGHT_OPACITY = 0.50


def log(msg: str) -> None:
    unreal.log(f"[ExoRocks] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoRocks] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoRocks] {msg}")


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
        for suffix in ("D", "N", "ORM"):
            import_texture(SRC_TEX / f"T_{name}_{suffix}.png", f"T_{name}_{suffix}", suffix, prev_tex)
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
        log(f"[compile] {path}: OK")
    except Exception as exc:  # noqa: BLE001
        info["compile_errors"] = [str(exc)]
        error(f"{path} compile check failed: {exc}")


def build_pbr_master(name: str = "M_Rock_PBR"):
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "pbr_master", "blend": "OPAQUE", "two_sided": False,
                                 "used_with_instanced_static_meshes": True}
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", BM.BLEND_OPAQUE)
    mat.set_editor_property("two_sided", False)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", True)
    try:
        mat.set_editor_property("used_with_nanite", False)
    except Exception:
        pass
    g = Graph(mat)
    d_tex, n_tex, orm_tex = tex_asset("RockStone", "D"), tex_asset("RockStone", "N"), tex_asset("RockStone", "ORM")

    ts_d = g.expr("TextureSampleParameter2D", -900, -400, parameter_name="BaseColorTex", texture=d_tex, sampler_type=ST.SAMPLERTYPE_COLOR)
    ts_n = g.expr("TextureSampleParameter2D", -900, -100, parameter_name="NormalTex", texture=n_tex, sampler_type=ST.SAMPLERTYPE_NORMAL)
    ts_orm = g.expr("TextureSampleParameter2D", -900, 200, parameter_name="ORMTex", texture=orm_tex, sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    tint = g.expr("VectorParameter", -900, -650, parameter_name="Tint", default_value=unreal.LinearColor(1.0, 1.0, 1.0, 1.0))
    mul_bc = g.expr("Multiply", -450, -500)
    g.link(ts_d, ["RGB"], mul_bc, "A")
    g.link(tint, ["RGB", "RGBA", ""], mul_bc, "B")
    g.out(mul_bc, "", MP.MP_BASE_COLOR)
    g.out(ts_n, ["RGB"], MP.MP_NORMAL)
    g.out(ts_orm, ["R"], MP.MP_AMBIENT_OCCLUSION)
    r_scale = g.expr("ScalarParameter", -900, 520, parameter_name="RoughnessScale", default_value=1.0)
    mul_r = g.expr("Multiply", -450, 420)
    g.link(ts_orm, ["G"], mul_r, "A")
    g.link(r_scale, "", mul_r, "B")
    g.out(mul_r, "", MP.MP_ROUGHNESS)
    g.out(ts_orm, ["B"], MP.MP_METALLIC)
    emis = g.expr("VectorParameter", -900, 760, parameter_name="EmissiveColor", default_value=unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    g.out(emis, ["RGB", "RGBA"], MP.MP_EMISSIVE_COLOR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_mi(name: str, master, tex_set: str, tint, rough_scale: float):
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
    MEL.set_material_instance_vector_parameter_value(mi, "EmissiveColor", unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    MEL.update_material_instance(mi)
    if not EAL.save_loaded_asset(mi, False):
        error(f"Failed to save {path}")
    REPORT["instances"][path] = {"parent": master.get_name(), "tex_set": tex_set, "tint": list(tint), "roughness_scale": float(rough_scale)}
    return mi


def build_highlight_material():
    """Hover shell material: translucent + two-sided orange (base 1.0, 0.45, 0.07; emissive glow; opacity 0.50)."""
    name = HIGHLIGHT_NAME
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "rock_highlight", "blend": "TRANSLUCENT", "shading_model": "DEFAULT_LIT", "two_sided": True,
                                 "base": list(HIGHLIGHT_RGB), "emissive": list(HIGHLIGHT_EMISSIVE), "opacity": HIGHLIGHT_OPACITY}
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", BM.BLEND_TRANSLUCENT)
    mat.set_editor_property("two_sided", True)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", True)
    try:
        mat.set_editor_property("used_with_nanite", False)
    except Exception:
        pass
    try:
        mat.set_editor_property("shading_model", SM.MSM_DEFAULT_LIT)
    except Exception as exc:
        warn(f"{name}: could not reset MSM_DEFAULT_LIT ({exc})")
    g = Graph(mat)
    bc = g.expr("Constant3Vector", -420, -300, constant=unreal.LinearColor(HIGHLIGHT_RGB[0], HIGHLIGHT_RGB[1], HIGHLIGHT_RGB[2], 1.0))
    g.out(bc, "", MP.MP_BASE_COLOR)
    em = g.expr("Constant3Vector", -420, -120, constant=unreal.LinearColor(HIGHLIGHT_EMISSIVE[0], HIGHLIGHT_EMISSIVE[1], HIGHLIGHT_EMISSIVE[2], 1.0))
    g.out(em, "", MP.MP_EMISSIVE_COLOR)
    op = g.expr("Constant", -420, 80, r=HIGHLIGHT_OPACITY)
    g.out(op, "", MP.MP_OPACITY)
    rough = g.expr("Constant", -420, 180, r=0.60)
    g.out(rough, "", MP.MP_ROUGHNESS)
    metal = g.expr("Constant", -420, 280, r=0.0)
    g.out(metal, "", MP.MP_METALLIC)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:
        pass
    compile_check(mat, path)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_all_materials():
    master = build_pbr_master("M_Rock_PBR")
    for mi_name, (tex_set, tint, rough_scale) in MI_SPECS.items():
        try:
            build_mi(mi_name, master, tex_set, tint, rough_scale)
        except Exception as exc:  # noqa: BLE001
            error(f"Building {mi_name} failed: {exc}\n{traceback.format_exc()}")
    try:
        build_highlight_material()
    except Exception as exc:  # noqa: BLE001
        error(f"Building {HIGHLIGHT_NAME} failed: {exc}\n{traceback.format_exc()}")
    log(f"materials: 1 PBR master, {len(REPORT['instances'])} instances, highlight={HIGHLIGHT_NAME}")


# ===========================================================================
# 3. Static meshes
# ===========================================================================

def import_static_mesh(name: str, src: Path):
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


def slot_to_mi_path(slot_name: str):
    n = (slot_name or "").strip()
    candidates = [n]
    if "." in n:
        candidates.append(n.split(".")[0])
    if ":" in n:
        candidates.append(n.split(":")[0])
    for pref in ("MI_Rock_", "MI_"):
        if n.startswith(pref):
            candidates.append(n[len(pref):])
    for base in list(candidates):
        if base in SLOT_TO_MI:
            return f"{MAT_DIR}/{SLOT_TO_MI[base]}"
    return None


def clear_collision(mesh, name: str) -> None:
    """Loose rocks are purely visual (ISM collision is off): clear the convex hull Interchange auto-generates."""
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
        bs.modify()
        mesh.modify()
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: clear collision: {exc}")


def finalize_mesh(spec: dict, mesh) -> dict:
    name = spec["asset"]
    slots_out = []
    mats = list(mesh.static_materials or [])
    for i, sm in enumerate(mats):
        slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or "")
        mi_path = slot_to_mi_path(slot_name)
        if not mi_path:
            error(f"{name}: no MI mapping for slot {i} '{slot_name}'")
            slots_out.append({"slot": slot_name, "mi": None})
            continue
        mi = load_asset(mi_path, unreal.MaterialInstanceConstant)
        mesh.set_material(i, mi)
        slots_out.append({"slot": slot_name, "mi": mi_path})
    clear_collision(mesh, name)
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
        "asset": name, "path": f"{MESH_DIR}/{name}.{name}", "desc": spec.get("desc"),
        "source_tris": spec.get("triangles"), "tris_by_slot": spec.get("triangles_by_slot"),
        "bounds_cm": {
            "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
            "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
            "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
        },
        "slots": slots_out,
        "source_sha1": spec.get("_sha1"),
    }
    try:
        info["triangles_ue"] = int(mesh.get_num_triangles(0))
        info["vertices_ue"] = int(mesh.get_num_vertices(0))
        info["lods"] = int(mesh.get_num_lods())
        info["sections"] = int(mesh.get_num_sections(0))
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: readback: {exc}")
    return info


def import_all_meshes(prev_report: dict):
    manifest = json.loads((SRC_GEN / "manifest_rocks.json").read_text(encoding="utf-8"))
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
            log(f"mesh {name:<16} {'(reused) ' if info['reused_import'] else ''}src_tris {info.get('source_tris')} tris_ue {info.get('triangles_ue')} "
                f"size {sz[0]:.1f}x{sz[1]:.1f}x{sz[2]:.1f} min_z {info['bounds_cm']['min'][2]:.2f} slots {[s['slot'] for s in info['slots']]}")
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
    log("=== loose rocks asset import start ===")
    prev = load_prev_report()
    for d in (TEX_DIR, MAT_DIR, MESH_DIR):
        try:
            EAL.make_directory(d)
        except Exception as exc:  # noqa: BLE001
            warn(f"make_directory({d}): {exc}")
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
        "instances": len(REPORT["instances"]),
        "materials": len(REPORT["materials"]),
        "meshes": len(REPORT["meshes"]),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        unreal.log_warning(f"[ExoRocks] could not write report: {exc}")
    log(f"=== loose rocks asset import done: {REPORT['summary']} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
