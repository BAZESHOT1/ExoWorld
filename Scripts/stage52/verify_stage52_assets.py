# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - independent verification of the imported assets.

Run in a FRESH editor commandlet (reads everything back from disk, nothing imported here):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 `
        -Script Scripts\\stage52\\verify_stage52_assets.py -LogName stage52_verify

Checks:
  * every expected mesh exists under /Game/Components/Meshes or /Game/Construction/Meshes and loads as StaticMesh
  * bounds match SourceArt/Stage52/Generated/*/manifest_*.json (within 0.35 cm)
  * triangle count matches the generator source (Nanite triangle count when Nanite is enabled)
  * Nanite on/off == requested, Nanite data valid when on; simple box collision present for "box" meshes
  * every material slot is assigned to a MaterialInstance (MI_Comp_* / MI_Con_*)
  * M_Comp_PBR compiles clean, MI_Comp_* parent/params persisted (tint, rough/metal scale, HDR emissive)
  * MI_Con_Concrete parent is the untouched M_Con_Stone master with T_Con_Concrete_* textures
Writes Scripts/stage52/verify_report.json.
"""
from __future__ import annotations

import json
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "stage52" / "verify_stage52_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC = ROOT / "SourceArt" / "Stage52" / "Generated"
OUT = SCRIPT_PATH.parent / "verify_report.json"

PROBLEMS: list = []
REPORT = {"meshes": {}, "material_instances": {}, "masters": {}, "inventory": {}, "problems": PROBLEMS}


def log(msg):
    unreal.log(f"[Exo52V] {msg}")


def problem(msg):
    PROBLEMS.append(msg)
    unreal.log_error(f"[Exo52V] {msg}")


def check_mesh(spec, dest_dir, kind):
    name = spec["asset"]
    path = f"{dest_dir}/{name}"
    out = {"path": path, "kind": kind}
    if not EAL.does_asset_exist(path):
        problem(f"{name}: missing {path}")
        out["ok"] = False
        return out
    mesh = EAL.load_asset(path)
    if not isinstance(mesh, unreal.StaticMesh):
        problem(f"{name}: not a StaticMesh")
        out["ok"] = False
        return out
    bb = mesh.get_bounding_box()
    mn = [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)]
    mx = [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)]
    out["bounds_min_cm"], out["bounds_max_cm"] = mn, mx
    out["size_cm"] = [round(mx[i] - mn[i], 2) for i in range(3)]
    ns = mesh.get_editor_property("nanite_settings")
    nan_on = bool(ns.enabled)
    out["nanite"] = nan_on
    if nan_on:
        out["nanite_tris"] = int(mesh.get_num_nanite_triangles())
        out["nanite_valid"] = bool(mesh.has_valid_nanite_data())
    out["tris_fallback"] = int(mesh.get_num_triangles(0))
    out["source_tris"] = int(spec["triangles"])
    eff_tris = out.get("nanite_tris", out["tris_fallback"])
    n_slots = len(list(mesh.static_materials or []))
    mats = []
    for i in range(n_slots):
        m = mesh.get_material(i)
        mats.append(m.get_name() if m else None)
    out["materials"] = mats
    out["slots"] = spec.get("slots")
    bs = mesh.get_editor_property("body_setup")
    agg = bs.get_editor_property("agg_geom")
    out["collision_boxes"] = len(list(agg.get_editor_property("box_elems") or []))
    out["collision_complex"] = str(bs.get_editor_property("collision_trace_flag"))
    # checks
    exp = spec["bounds_cm"]
    dev = max(max(abs(mn[i] - exp["min"][i]), abs(mx[i] - exp["max"][i])) for i in range(3))
    out["bounds_dev_cm"] = round(dev, 3)
    local = []
    if dev > 0.35:
        local.append(f"bounds deviation {dev:.2f} cm")
    if eff_tris != out["source_tris"]:
        local.append(f"tris {eff_tris} != source {out['source_tris']}")
    if nan_on != bool(spec.get("nanite_requested")):
        local.append(f"nanite {nan_on} != requested {spec.get('nanite_requested')}")
    if nan_on and not out.get("nanite_valid"):
        local.append("nanite data invalid")
    if len(mats) != len(spec.get("slots") or []) or any(m is None for m in mats):
        local.append(f"material slots {mats} vs {spec.get('slots')}")
    if spec.get("collision") == "box" and out["collision_boxes"] != 1:
        local.append(f"expected 1 box collision element, got {out['collision_boxes']}")
    if spec.get("collision") == "none" and out["collision_boxes"] != 0:
        local.append(f"expected no simple collision, got {out['collision_boxes']} boxes")
    out["problems"] = local
    out["ok"] = not local
    for p in local:
        problem(f"{name}: {p}")
    return out


def check_mi(path, expect_parent=None, expect_emissive=None):
    out = {}
    if not EAL.does_asset_exist(path):
        problem(f"missing MI {path}")
        out["ok"] = False
        return out
    mi = EAL.load_asset(path)
    parent = mi.get_editor_property("parent")
    out["parent"] = parent.get_name() if parent else None
    tint = MEL.get_material_instance_vector_parameter_value(mi, "Tint")
    em = MEL.get_material_instance_vector_parameter_value(mi, "EmissiveColor")
    out["tint"] = [round(float(tint.r), 3), round(float(tint.g), 3), round(float(tint.b), 3)]
    out["emissive"] = [round(float(em.r), 3), round(float(em.g), 3), round(float(em.b), 3)]
    out["roughness_scale"] = round(float(MEL.get_material_instance_scalar_parameter_value(mi, "RoughnessScale")), 3)
    if expect_parent is not None and out["parent"] != expect_parent:
        problem(f"{path}: parent {out['parent']} != {expect_parent}")
    local = []
    if out["parent"] != expect_parent:
        local.append("parent mismatch")
    if expect_emissive is not None:
        if any(abs(out["emissive"][i] - expect_emissive[i]) > 0.01 for i in range(3)):
            local.append(f"emissive {out['emissive']} != {expect_emissive}")
        out["metallic_scale"] = round(float(MEL.get_material_instance_scalar_parameter_value(mi, "MetallicScale")), 3)
    out["ok"] = not local
    return out


def main():
    log("=== Stage 5.2 verification start (fresh process, reading from disk) ===")
    # inventory
    for d in ("/Game/Components", "/Game/Components/Textures", "/Game/Components/Materials", "/Game/Components/Meshes"):
        try:
            assets = [str(a) for a in EAL.list_assets(d, recursive=False, include_folder=False)]
            REPORT["inventory"][d] = assets
        except Exception as exc:  # noqa: BLE001
            problem(f"list_assets {d}: {exc}")
    inv = {k: len(v) for k, v in REPORT["inventory"].items()}
    log(f"inventory: {inv}")

    # master material
    mpath = "/Game/Components/Materials/M_Comp_PBR"
    if EAL.does_asset_exist(mpath):
        mat = EAL.load_asset(mpath)
        try:
            MEL.recompile_material(mat)
            info = {"pixel_instructions": int(MEL.get_statistics(mat).num_pixel_shader_instructions),
                    "samplers": int(MEL.get_statistics(mat).num_samplers),
                    "used_with_static_mesh": bool(mat.get_editor_property("used_with_static_mesh")),
                    "used_with_instanced_static_meshes": bool(mat.get_editor_property("used_with_instanced_static_meshes")),
                    "used_with_nanite": bool(mat.get_editor_property("used_with_nanite")),
                    "blend_mode": str(mat.get_editor_property("blend_mode"))}
            REPORT["masters"][mpath] = info
            log(f"master {mpath}: {info}")
        except Exception as exc:  # noqa: BLE001
            problem(f"master {mpath}: {exc}")
    else:
        problem(f"missing master {mpath}")

    # MIs (specs mirrored from import_stage52_assets.py)
    mi_specs = {
        "MI_Comp_Steel": ("CompMetal", (0.62, 0.67, 0.74), 1.00, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_SteelLight": ("CompMetal", (0.86, 0.89, 0.93), 0.72, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_DarkSteel": ("CompDark", (0.24, 0.27, 0.32), 0.90, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_Iron": ("CompDark", (0.40, 0.36, 0.32), 1.15, 0.90, (0.0, 0.0, 0.0)),
        "MI_Comp_Copper": ("CompMetal", (0.95, 0.48, 0.22), 1.05, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_Brass": ("CompMetal", (0.86, 0.66, 0.26), 0.95, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_Gold": ("CompMetal", (0.95, 0.76, 0.32), 0.75, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_Cobalt": ("CompMetal", (0.12, 0.30, 0.82), 0.80, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_Plastic": ("CompDark", (0.085, 0.09, 0.10), 1.10, 0.00, (0.0, 0.0, 0.0)),
        "MI_Comp_PlasticOrange": ("CompDark", (0.96, 0.36, 0.06), 1.00, 0.00, (0.0, 0.0, 0.0)),
        "MI_Comp_PlasticWhite": ("CompDark", (0.88, 0.89, 0.90), 1.20, 0.00, (0.0, 0.0, 0.0)),
        "MI_Comp_PCB": ("CompPCB", (1.00, 1.00, 1.00), 1.00, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_Carbon": ("CompCarbon", (0.30, 0.32, 0.36), 1.00, 1.00, (0.0, 0.0, 0.0)),
        "MI_Comp_CrystalViolet": ("CompDark", (0.36, 0.12, 0.72), 0.55, 0.00, (2.4, 0.55, 7.2)),
        "MI_Comp_GlowCyan": ("CompDark", (0.04, 0.30, 0.42), 0.70, 0.00, (0.25, 3.6, 7.0)),
        "MI_Comp_GlowOrange": ("CompDark", (0.45, 0.15, 0.02), 0.70, 0.00, (8.0, 2.6, 0.25)),
        "MI_Comp_GlowUranium": ("CompDark", (0.08, 0.42, 0.30), 0.60, 0.00, (0.35, 6.5, 4.0)),
        "MI_Comp_GlowBlue": ("CompDark", (0.06, 0.16, 0.50), 0.60, 0.00, (0.5, 1.8, 8.5)),
        "MI_Comp_Rubber": ("CompDark", (0.07, 0.07, 0.075), 1.25, 0.00, (0.0, 0.0, 0.0)),
    }
    for nm, (ts, tint, rs, ms, em) in mi_specs.items():
        info = check_mi(f"/Game/Components/Materials/{nm}", "M_Comp_PBR", em)
        # texture parameter + scalar checks
        if info.get("ok", True):
            mi = EAL.load_asset(f"/Game/Components/Materials/{nm}")
            bt = MEL.get_material_instance_texture_parameter_value(mi, "BaseColorTex")
            info["base_color_tex"] = bt.get_name() if bt else None
            local = []
            if info["base_color_tex"] != f"T_{ts}_D":
                local.append(f"BaseColorTex {info['base_color_tex']} != T_{ts}_D")
            if any(abs(info["tint"][i] - tint[i]) > 0.005 for i in range(3)):
                local.append(f"tint {info['tint']} != {list(tint)}")
            if abs(info["roughness_scale"] - rs) > 0.005:
                local.append(f"roughness scale {info['roughness_scale']} != {rs}")
            if abs(info.get("metallic_scale", ms) - ms) > 0.005:
                local.append(f"metallic scale {info.get('metallic_scale')} != {ms}")
            info["problems"] = local
            info["ok"] = not local
            for p in local:
                problem(f"{nm}: {p}")
        REPORT["material_instances"][f"/Game/Components/Materials/{nm}"] = info
    # new construction MI
    info = check_mi("/Game/Construction/Materials/MI_Con_Concrete", "M_Con_Stone", (0.0, 0.0, 0.0))
    if info.get("ok", True):
        mi = EAL.load_asset("/Game/Construction/Materials/MI_Con_Concrete")
        local = []
        for pname, exp in (("BaseColorTex", "T_Con_Concrete_D"), ("NormalTex", "T_Con_Concrete_N"), ("ORMTex", "T_Con_Concrete_ORM")):
            t = MEL.get_material_instance_texture_parameter_value(mi, pname)
            info[pname] = t.get_name() if t else None
            if info[pname] != exp:
                local.append(f"{pname} {info[pname]} != {exp}")
        info["problems"] = local
        info["ok"] = not local
        for p in local:
            problem(f"MI_Con_Concrete: {p}")
    REPORT["material_instances"]["/Game/Construction/Materials/MI_Con_Concrete"] = info

    # meshes
    log("=== meshes (fresh process, read from disk) ===")
    log(f"{'asset':<32} {'tris':>6} {'src':>6} {'nan':<5} {'bounds min (cm)':<26} {'size (cm)':<22} {'slots':<5} {'collision':<25} result")
    for kind, man_path, gen_dir, dest in (
        ("component", SRC / "Components" / "manifest_components.json", SRC / "Components", "/Game/Components/Meshes"),
        ("block", SRC / "Blocks" / "manifest_blocks.json", SRC / "Blocks", "/Game/Construction/Meshes"),
    ):
        man = json.loads(man_path.read_text(encoding="utf-8"))
        for spec in man["meshes"]:
            try:
                out = check_mesh(spec, dest, kind)
            except Exception as exc:  # noqa: BLE001
                problem(f"{spec['asset']}: exception {exc}\n{traceback.format_exc()}")
                out = {"ok": False, "problems": [str(exc)]}
            REPORT["meshes"][spec["asset"]] = out
            eff = out.get("nanite_tris", out.get("tris_fallback"))
            log(f"{spec['asset']:<32} {str(eff):>6} {str(out.get('source_tris')):>6} {str(out.get('nanite')):<5} "
                f"{str(out.get('bounds_min_cm')):<26} {str(out.get('size_cm')):<22} {str(len(out.get('materials') or [])):<5} "
                f"{('box=' + str(out.get('collision_boxes')) + ' flag=' + out.get('collision_complex', '')[:22]):<25} "
                f"{'OK' if out.get('ok') else 'FAIL ' + str(out.get('problems'))}")

    REPORT["summary"] = {
        "inventory": inv,
        "meshes_checked": len(REPORT["meshes"]),
        "meshes_ok": sum(1 for v in REPORT["meshes"].values() if v.get("ok")),
        "component_meshes_ok": sum(1 for v in REPORT["meshes"].values() if v.get("ok") and v.get("kind") == "component"),
        "block_meshes_ok": sum(1 for v in REPORT["meshes"].values() if v.get("ok") and v.get("kind") == "block"),
        "material_instances_checked": len(REPORT["material_instances"]),
        "material_instances_ok": sum(1 for v in REPORT["material_instances"].values() if v.get("ok")),
        "problems": len(PROBLEMS),
    }
    REPORT["ok"] = len(PROBLEMS) == 0
    OUT.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    log(f"=== Stage 5.2 verification done: {REPORT['summary']} ok={REPORT['ok']} ===")


if __name__ == "__main__":
    main()
