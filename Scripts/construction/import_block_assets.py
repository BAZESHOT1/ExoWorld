# -*- coding: utf-8 -*-
"""ExoWorld Stage 6.0 (Agent BLOCK-GEN) - seamless triplanar merge material + new block / door / mech mesh import.

Run headless (project root, no other UnrealEditor instance running):
    .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\construction\\import_block_assets.py -LogName block_import

Builds (idempotent):
  /Game/Construction/Materials/M_Con_Merge            triplanar PBR master: actor-local (WorldPosition - ObjectPositionWS)
                                                       box projection tiled at 1 m; seamless across merged runs of any scale.
  /Game/Construction/Materials/MI_Con_Merge_*          WoodPlanks / StoneBrick / MetalPanel / MetalDark instances.
  /Game/Construction/Meshes/SM_Con_merge_*             flush merge tiles (cube/wall/plate/floor/ceiling, 12 tris each).
  /Game/Construction/Meshes/SM_Con_plate_*             plate preview meshes.
  /Game/Construction/Meshes/SM_Con_door_* (+_leaf)     door frames (no collision) + hinged leaves (box collision).
  /Game/Construction/Meshes/SM_Con_garage_door(+_leaf) garage frame (no collision) + sectional leaf (box collision).
  /Game/Construction/Meshes/SM_Con_glass_window        framed window (Glass -> M_Con_Glass, MetalDark -> MI_Con_MetalDark).
  /Game/Construction/Meshes/SM_Con_mech_*              rotor/piston/hinge bases + heads/rod (box collision, placements owned by MECH-JOINTS).
  SourceArt/Construction/block_import_report.json      summary.

Prerequisite: python Scripts/construction/gen_block_assets.py
"""
from __future__ import annotations

import json
import sys
import time
import traceback
from pathlib import Path

import unreal

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
import import_construction_assets as C  # noqa: E402

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
BM = unreal.BlendMode
MP = unreal.MaterialProperty
ST = unreal.MaterialSamplerType

MAT_DIR = C.MAT_DIR
SRC_GEN = C.SRC_GEN
REPORT_PATH = C.SRC_ROOT / "block_import_report.json"
REPORT = {"material": {}, "instances": {}, "meshes": {}, "warnings": [], "errors": []}
ERRORS = []

SLOT_MAT = {
    "Merge": f"{MAT_DIR}/MI_Con_Merge_WoodPlanks",
    "WoodPlanks": f"{MAT_DIR}/MI_Con_WoodPlanks",
    "WoodFrame": f"{MAT_DIR}/MI_Con_WoodFrame",
    "StoneBrick": f"{MAT_DIR}/MI_Con_StoneBrick",
    "MetalPanel": f"{MAT_DIR}/MI_Con_MetalPanel",
    "MetalOrange": f"{MAT_DIR}/MI_Con_MetalOrange",
    "MetalDark": f"{MAT_DIR}/MI_Con_MetalDark",
    "MetalLight": f"{MAT_DIR}/MI_Con_MetalLight",
    "DeviceMetal": f"{MAT_DIR}/MI_Con_DeviceMetal",
    "Rubber": f"{MAT_DIR}/MI_Con_Rubber",
    "Glass": f"{MAT_DIR}/M_Con_Glass",
}

MERGE_MASTER = "M_Con_Merge"
MERGE_BI = {
    "MI_Con_Merge_WoodPlanks": ("WoodPlanks", (1.0, 1.0, 1.0), 1.0),
    "MI_Con_Merge_StoneBrick": ("StoneBrick", (1.0, 1.0, 1.0), 1.0),
    "MI_Con_Merge_MetalPanel": ("MetalPanel", (0.86, 0.89, 0.94), 1.0),
    "MI_Con_Merge_MetalDark": ("MetalPanel", (0.34, 0.37, 0.42), 1.0),
}


def log(msg):
    unreal.log(f"[ExoBlock] {msg}")


def warn(msg):
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoBlock] {msg}")


def error(msg):
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoBlock] {msg}")


def link_any(g, src, dst, input_names, outputs=("", "RGB", "RGBA", "XYZ")):
    last = None
    for o in outputs:
        for n in input_names:
            try:
                if MEL.connect_material_expressions(src, o, dst, n):
                    return (o, n)
            except Exception as exc:  # noqa: BLE001
                last = exc
    raise RuntimeError(f"link failed {src.get_name()} -> {dst.get_name()} inputs {input_names}: {last}")


def out_any(src, prop, outputs=("", "R", "G", "B", "A", "RGBA", "RGB", "XYZ")):
    for o in outputs:
        try:
            if MEL.connect_material_property(src, o, prop):
                return o
        except Exception:  # noqa: BLE001
            continue
    raise RuntimeError(f"connect_material_property failed for {src.get_name()} -> {prop}")


def tex2d(name):
    t = C.load_asset(f"{C.TEX_DIR}/{name}", unreal.Texture2D)
    if t is None:
        raise RuntimeError(f"texture missing {name}")
    return t


def build_merge_material():
    mat, _ = C.ensure_material(MERGE_MASTER)
    C.prep_master(mat, False, BM.BLEND_OPAQUE, False)
    g = C.Graph(mat)

    # ---- P = (WorldPosition - ObjectPositionWS) * 0.01  -> structure-origin-relative metres (no swimming, seamless).
    wp = g.expr("WorldPosition", -2600, -500)
    op = g.expr("ObjectPositionWS", -2600, -320)
    rel = g.expr("Subtract", -2350, -420)
    link_any(g, wp, rel, ("A",))
    link_any(g, op, rel, ("B",))
    inv = g.expr("Constant", -2350, -200, r=0.01)
    scaled = g.expr("Multiply", -2150, -420)
    link_any(g, rel, scaled, ("A",))
    link_any(g, inv, scaled, ("B",))
    uv_xy = g.expr("ComponentMask", -1930, -560, r=True, g=True, b=False, a=False)
    uv_xz = g.expr("ComponentMask", -1930, -450, r=True, g=False, b=True, a=False)
    uv_yz = g.expr("ComponentMask", -1930, -340, r=False, g=True, b=True, a=False)
    for uv in (uv_xy, uv_xz, uv_yz):
        link_any(g, scaled, uv, ("", "Input"))

    # ---- world-axis triplanar weights: w = |N|^4 normalised
    vn = g.expr("VertexNormalWS", -2600, 200)
    absn = g.expr("Abs", -2350, 200)
    link_any(g, vn, absn, ("", "Input"))
    n2 = g.expr("Multiply", -2150, 200)
    link_any(g, absn, n2, ("A",))
    link_any(g, absn, n2, ("B",))
    n4 = g.expr("Multiply", -1950, 200)
    link_any(g, n2, n4, ("A",))
    link_any(g, n2, n4, ("B",))
    wx = g.expr("ComponentMask", -1750, 90, r=True, g=False, b=False, a=False)
    wy = g.expr("ComponentMask", -1750, 200, r=False, g=True, b=False, a=False)
    wz = g.expr("ComponentMask", -1750, 310, r=False, g=False, b=True, a=False)
    for w, n in ((wx, n4), (wy, n4), (wz, n4)):
        link_any(g, n, w, ("", "Input"))
    sxy = g.expr("Add", -1550, 90)
    link_any(g, wx, sxy, ("A",))
    link_any(g, wy, sxy, ("B",))
    wsum = g.expr("Add", -1400, 90)
    link_any(g, sxy, wsum, ("A",))
    link_any(g, wz, wsum, ("B",))
    wnx = g.expr("Divide", -1250, 0)
    wny = g.expr("Divide", -1250, 100)
    wnz = g.expr("Divide", -1250, 200)
    for w, q in ((wx, wnx), (wy, wny), (wz, wnz)):
        link_any(g, w, q, ("A",))
        link_any(g, wsum, q, ("B",))

    # ---- texture object parameters (shared by the 3 projections)
    def tex_param(param_name, default_tex, x, y):
        try:
            return g.expr("TextureObjectParameter", x, y, parameter_name=param_name, texture=default_tex)
        except Exception as exc:  # noqa: BLE001
            warn(f"{param_name}: texture property fallback ({exc})")
            return g.expr("TextureObjectParameter", x, y, parameter_name=param_name)

    tbase = tex_param("BaseColorTex", tex2d("T_WoodPlanks_D"), -2350, 520)
    torm = tex_param("ORMTex", tex2d("T_WoodPlanks_ORM"), -2350, 680)

    def sample(tex_node, uv_node, x, y, stype):
        ts = g.expr("TextureSample", x, y, sampler_type=stype)
        link_any(g, tex_node, ts, ("Tex", "Texture"), outputs=("", "RGB", "RGBA"))
        link_any(g, uv_node, ts, ("UVs", "UV", "Coordinates"), outputs=("", "RGBA", "RGB"))
        return ts

    def blend(s_xy, s_xz, s_yz, base_x, y0):
        m1 = g.expr("Multiply", base_x, y0)
        link_any(g, s_xy, m1, ("A",), outputs=("RGB", "RGBA", ""))
        link_any(g, wnz, m1, ("B",))
        m2 = g.expr("Multiply", base_x, y0 + 90)
        link_any(g, s_xz, m2, ("A",), outputs=("RGB", "RGBA", ""))
        link_any(g, wny, m2, ("B",))
        m3 = g.expr("Multiply", base_x, y0 + 180)
        link_any(g, s_yz, m3, ("A",), outputs=("RGB", "RGBA", ""))
        link_any(g, wnx, m3, ("B",))
        a1 = g.expr("Add", base_x + 220, y0 + 45)
        link_any(g, m1, a1, ("A",))
        link_any(g, m2, a1, ("B",))
        a2 = g.expr("Add", base_x + 390, y0 + 45)
        link_any(g, a1, a2, ("A",))
        link_any(g, m3, a2, ("B",))
        return a2

    b_xy = sample(tbase, uv_xy, -1450, 480, ST.SAMPLERTYPE_COLOR)
    b_xz = sample(tbase, uv_xz, -1450, 640, ST.SAMPLERTYPE_COLOR)
    b_yz = sample(tbase, uv_yz, -1450, 800, ST.SAMPLERTYPE_COLOR)
    base_sum = blend(b_xy, b_xz, b_yz, -950, 480)
    tint = g.expr("VectorParameter", -950, 240, parameter_name="Tint", default_value=unreal.LinearColor(1.0, 1.0, 1.0, 1.0))
    base_out = g.expr("Multiply", -300, 360)
    link_any(g, base_sum, base_out, ("A",), outputs=("", "RGB", "RGBA"))
    link_any(g, tint, base_out, ("B",), outputs=("RGB", "RGBA", ""))
    out_any(base_out, MP.MP_BASE_COLOR, outputs=("", "RGB", "RGBA"))

    o_xy = sample(torm, uv_xy, -1450, 980, ST.SAMPLERTYPE_LINEAR_COLOR)
    o_xz = sample(torm, uv_xz, -1450, 1140, ST.SAMPLERTYPE_LINEAR_COLOR)
    o_yz = sample(torm, uv_yz, -1450, 1300, ST.SAMPLERTYPE_LINEAR_COLOR)
    orm_sum = blend(o_xy, o_xz, o_yz, -950, 980)
    m_r = g.expr("ComponentMask", -520, 900, r=True, g=False, b=False, a=False)
    m_g = g.expr("ComponentMask", -520, 1000, r=False, g=True, b=False, a=False)
    m_b = g.expr("ComponentMask", -520, 1100, r=False, g=False, b=True, a=False)
    for m in (m_r, m_g, m_b):
        link_any(g, orm_sum, m, ("", "Input"), outputs=("", "RGB", "RGBA"))
    out_any(m_r, MP.MP_AMBIENT_OCCLUSION, outputs=("", "R", "RGBA"))
    r_scale = g.expr("ScalarParameter", -520, 1220, parameter_name="RoughnessScale", default_value=1.0)
    mul_r = g.expr("Multiply", -300, 1020)
    link_any(g, m_g, mul_r, ("A",), outputs=("", "R", "RGBA"))
    link_any(g, r_scale, mul_r, ("B",))
    out_any(mul_r, MP.MP_ROUGHNESS)
    out_any(m_b, MP.MP_METALLIC, outputs=("", "R", "RGBA"))
    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    C.compile_check(mat, f"{MAT_DIR}/{MERGE_MASTER}")
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {MAT_DIR}/{MERGE_MASTER}")
    REPORT["material"] = {"path": f"{MAT_DIR}/{MERGE_MASTER}", "kind": "triplanar_merge", "tile_m": 1.0,
                          "compile": C.REPORT["materials"].get(f"{MAT_DIR}/{MERGE_MASTER}", {})}
    log(f"material {MERGE_MASTER} compile={REPORT['material']['compile']}")
    return mat


def build_merge_instances(parent):
    for name, (tex_set, tint, rough) in MERGE_BI.items():
        path = f"{MAT_DIR}/{name}"
        mi = C.load_optional(path)
        if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
            error(f"{path} exists but is not a MaterialInstanceConstant")
            continue
        if mi is None:
            mi = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, MAT_DIR, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
        MEL.clear_all_material_instance_parameters(mi)
        MEL.set_material_instance_parent(mi, parent)
        MEL.set_material_instance_texture_parameter_value(mi, "BaseColorTex", tex2d(f"T_{tex_set}_D"))
        MEL.set_material_instance_texture_parameter_value(mi, "ORMTex", tex2d(f"T_{tex_set}_ORM"))
        MEL.set_material_instance_vector_parameter_value(mi, "Tint", unreal.LinearColor(tint[0], tint[1], tint[2], 1.0))
        MEL.set_material_instance_scalar_parameter_value(mi, "RoughnessScale", float(rough))
        MEL.update_material_instance(mi)
        if not EAL.save_loaded_asset(mi, False):
            error(f"Failed to save {path}")
        REPORT["instances"][path] = {"parent": MERGE_MASTER, "tex_set": tex_set, "tint": list(tint)}
        log(f"mi {name}: {tex_set} tint {tint}")


def import_meshes():
    manifest = json.loads((SRC_GEN / "manifest_blocks.json").read_text(encoding="utf-8"))
    for spec in manifest["meshes"]:
        name = spec["asset"]
        src = SRC_GEN / spec["file"]
        try:
            mesh = C.import_static_mesh(name, src)
            slots_out = []
            mats = list(mesh.static_materials or [])
            for i, sm in enumerate(mats):
                slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or "")
                key = slot_name.strip()
                mat_path = SLOT_MAT.get(key)
                if mat_path is None:
                    for k in SLOT_MAT:
                        if k.lower() in key.lower():
                            mat_path = SLOT_MAT[k]
                            break
                if mat_path is None:
                    error(f"{name}: no material mapping for slot {i} '{slot_name}'")
                    continue
                mat = EAL.load_asset(mat_path)
                if mat is None:
                    error(f"{name}: material missing {mat_path}")
                    continue
                mesh.set_material(i, mat)
                slots_out.append({"slot": slot_name, "material": mat_path})
            nan = C.apply_nanite(mesh, name, False)
            col = C.set_collision(mesh, name, spec.get("collision", "box"))
            if not EAL.save_loaded_asset(mesh, False):
                error(f"failed to save {name}")
            bb = mesh.get_bounding_box()
            info = {
                "asset": name, "path": f"{C.MESH_DIR}/{name}.{name}",
                "bounds_cm": {
                    "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
                    "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
                    "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
                },
                "slots": slots_out, "slot_count": len(mats), "nanite_mode": nan.get("mode"),
                "collision": col, "source_tris": spec.get("triangles"),
            }
            try:
                info["collision"].update(C.read_collision_info(mesh, name))
            except Exception as exc:  # noqa: BLE001
                REPORT["warnings"].append(f"{name}: readback: {exc}")
            REPORT["meshes"][name] = info
            log(f"mesh {name}: slots {[s['slot'] for s in slots_out]} size {info['bounds_cm']['size']} col {col.get('complexity', col.get('mode'))}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")


def main():
    t0 = time.time()
    log("=== block asset import start ===")
    C.EAL.make_directory(MAT_DIR)
    C.EAL.make_directory(C.MESH_DIR)
    C.REPORT.setdefault("materials", {})
    try:
        mat = build_merge_material()
        build_merge_instances(mat)
    except Exception as exc:  # noqa: BLE001
        error(f"merge material step failed: {exc}\n{traceback.format_exc()}")
    try:
        import_meshes()
    except Exception as exc:  # noqa: BLE001
        error(f"mesh step failed: {exc}\n{traceback.format_exc()}")
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        log(f"could not write report: {exc}")
    log(f"=== block asset import done: ok={REPORT['ok']} meshes={len(REPORT['meshes'])} errors={len(ERRORS)} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
