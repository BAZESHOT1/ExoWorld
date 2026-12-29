# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent PICKUPS) - rock-chunk pickup asset import (Unreal Engine 5.9 editor Python).

Run headless (retries on project lock):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\pickups\\run_import.ps1

What it builds (all idempotent, safe to re-run):
  /Game/Pickups/Materials/MI_Pickups_Sand, MI_Ore_{Iron,CopperGreen,CopperOrange,Gold,Silver,Uranium,Cobalt,Philonite}
        material instances parented to /Game/Rocks/Materials/M_Rock_PBR (existing rock PBR master), using the
        existing /Game/Rocks/Textures/T_RockStone_{D,N,ORM} texture set + per-ore Tint / RoughnessScale / EmissiveColor
        (uranium = green glow, philonite = violet glow).
  /Game/Pickups/Meshes/SM_Chunk_<id>  10 static meshes imported from SourceArt/Pickups/Generated/*.gltf
        (Interchange; 320-430 tris, no Nanite, no collision, 1 LOD; material slots mapped per SLOT_TO_MI).
  Scripts/pickups/import_report.json    full report (instances, meshes, read-back, errors)
  Scripts/pickups/verify_report.json    read-back verification vs SourceArt/Pickups/Generated/manifest_chunks.json

Prerequisites: python Scripts/pickups/gen_chunks.py
"""
from __future__ import annotations

import json
import time
import traceback
from pathlib import Path

import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()

PICKUPS_DIR = "/Game/Pickups"
MAT_DIR = f"{PICKUPS_DIR}/Materials"
MESH_DIR = f"{PICKUPS_DIR}/Meshes"
ROCK_MAT_DIR = "/Game/Rocks/Materials"
ROCK_TEX_DIR = "/Game/Rocks/Textures"
PBR_MASTER = f"{ROCK_MAT_DIR}/M_Rock_PBR"

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "pickups" / "import_pickups.py"
SCRIPTS_DIR = SCRIPT_PATH.parent
SRC_ROOT = SCRIPTS_DIR.parent.parent / "SourceArt" / "Pickups"
SRC_GEN = SRC_ROOT / "Generated"
REPORT_PATH = SCRIPTS_DIR / "import_report.json"
VERIFY_PATH = SCRIPTS_DIR / "verify_report.json"

ERRORS: list[str] = []
REPORT: dict = {"instances": {}, "meshes": {}, "warnings": [], "errors": []}

# glTF material slot name -> material asset path
SLOT_TO_MI = {
    "StoneA": f"{ROCK_MAT_DIR}/MI_Rock_StoneA",
    "StoneB": f"{ROCK_MAT_DIR}/MI_Rock_StoneB",
    "StoneC": f"{ROCK_MAT_DIR}/MI_Rock_StoneC",
    "StoneD": f"{ROCK_MAT_DIR}/MI_Rock_StoneD",
    "StoneE": f"{ROCK_MAT_DIR}/MI_Rock_StoneE",
    "Moss": f"{ROCK_MAT_DIR}/MI_Rock_Moss",
    "Soil": f"{ROCK_MAT_DIR}/MI_Rock_Soil",
    "Sand": f"{MAT_DIR}/MI_Pickups_Sand",
    "Ore_Iron": f"{MAT_DIR}/MI_Ore_Iron",
    "Ore_CopperGreen": f"{MAT_DIR}/MI_Ore_CopperGreen",
    "Ore_CopperOrange": f"{MAT_DIR}/MI_Ore_CopperOrange",
    "Ore_Gold": f"{MAT_DIR}/MI_Ore_Gold",
    "Ore_Silver": f"{MAT_DIR}/MI_Ore_Silver",
    "Ore_Uranium": f"{MAT_DIR}/MI_Ore_Uranium",
    "Ore_Cobalt": f"{MAT_DIR}/MI_Ore_Cobalt",
    "Ore_Philonite": f"{MAT_DIR}/MI_Ore_Philonite",
}

# new MI name -> (texture set, Tint multiplier, RoughnessScale, EmissiveColor)
MI_SPECS = {
    "MI_Pickups_Sand": ("RockStone", (1.30, 1.10, 0.72), 1.04, (0.0, 0.0, 0.0)),
    "MI_Ore_Iron": ("RockStone", (1.20, 0.60, 0.36), 0.80, (0.03, 0.010, 0.0)),
    "MI_Ore_CopperGreen": ("RockStone", (0.30, 1.10, 0.80), 0.72, (0.0, 0.025, 0.018)),
    "MI_Ore_CopperOrange": ("RockStone", (1.35, 0.66, 0.24), 0.68, (0.035, 0.014, 0.0)),
    "MI_Ore_Gold": ("RockStone", (1.55, 1.18, 0.28), 0.46, (0.07, 0.045, 0.0)),
    "MI_Ore_Silver": ("RockStone", (0.90, 0.95, 1.06), 0.46, (0.025, 0.027, 0.035)),
    "MI_Ore_Uranium": ("RockStone", (0.40, 1.10, 0.28), 0.62, (0.10, 0.95, 0.18)),
    "MI_Ore_Cobalt": ("RockStone", (0.18, 0.42, 1.00), 0.56, (0.02, 0.06, 0.24)),
    "MI_Ore_Philonite": ("RockStone", (0.80, 0.30, 1.00), 0.50, (0.55, 0.14, 1.05)),
}

EXPECTED_ITEM_IDS = ["soil", "sand", "stone", "iron_ore", "copper_ore", "gold_ore", "silver_ore", "uranium_ore", "cobalt_ore", "philonite_ore"]


def log(msg: str) -> None:
    unreal.log(f"[ExoPickups] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoPickups] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoPickups] {msg}")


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


# ===========================================================================
# 1. Material instances (parent = /Game/Rocks/Materials/M_Rock_PBR)
# ===========================================================================

def build_instances():
    master = load_asset(PBR_MASTER, unreal.Material)
    tex = {k: load_asset(f"{ROCK_TEX_DIR}/T_RockStone_{k}", unreal.Texture2D) for k in ("D", "N", "ORM")}
    for name, (tex_set, tint, rough, emissive) in MI_SPECS.items():
        path = f"{MAT_DIR}/{name}"
        mi = EAL.load_asset(path) if asset_exists(path) else None
        if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
            raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
        if mi is None:
            mi = ASSET_TOOLS.create_asset(name, MAT_DIR, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
            if mi is None:
                raise RuntimeError(f"Could not create {path}")
        else:
            MEL.clear_all_material_instance_parameters(mi)
        MEL.set_material_instance_parent(mi, master)
        MEL.set_material_instance_texture_parameter_value(mi, "BaseColorTex", tex["D"])
        MEL.set_material_instance_texture_parameter_value(mi, "NormalTex", tex["N"])
        MEL.set_material_instance_texture_parameter_value(mi, "ORMTex", tex["ORM"])
        MEL.set_material_instance_vector_parameter_value(mi, "Tint", unreal.LinearColor(float(tint[0]), float(tint[1]), float(tint[2]), 1.0))
        MEL.set_material_instance_scalar_parameter_value(mi, "RoughnessScale", float(rough))
        MEL.set_material_instance_vector_parameter_value(mi, "EmissiveColor", unreal.LinearColor(float(emissive[0]), float(emissive[1]), float(emissive[2]), 1.0))
        MEL.update_material_instance(mi)
        if not EAL.save_loaded_asset(mi, False):
            raise RuntimeError(f"Failed to save {path}")
        REPORT["instances"][path] = {"parent": PBR_MASTER, "tex_set": tex_set, "tint": list(tint), "roughness_scale": rough, "emissive": list(emissive)}
        log(f"MI {name}: parent={master.get_name()} tint={tint} rough={rough} emissive={emissive}")
    log(f"instances: {len(REPORT['instances'])} built under {MAT_DIR}")


# ===========================================================================
# 2. Static meshes
# ===========================================================================

def import_static_mesh(name: str, src: Path):
    staging = f"{MESH_DIR}/_staging"
    if not src.is_file():
        raise RuntimeError(f"source mesh missing: {src}")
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
    for c in list(candidates):
        if c.startswith("MI_"):
            candidates.append(c[3:])
    for base in candidates:
        if base in SLOT_TO_MI:
            return SLOT_TO_MI[base]
    return None


def clear_collision(mesh, name: str) -> None:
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
        "asset": name, "path": f"{MESH_DIR}/{name}.{name}", "item_id": spec.get("item_id"), "desc": spec.get("desc"),
        "source_tris": spec.get("triangles"), "tris_by_slot": spec.get("triangles_by_slot"),
        "bounds_cm": {
            "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
            "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
            "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
        },
        "slots": slots_out,
    }
    try:
        info["triangles_ue"] = int(mesh.get_num_triangles(0))
        info["vertices_ue"] = int(mesh.get_num_vertices(0))
        info["lods"] = int(mesh.get_num_lods())
        info["sections"] = int(mesh.get_num_sections(0))
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: readback: {exc}")
    return info


def import_all_meshes():
    manifest = json.loads((SRC_GEN / "manifest_chunks.json").read_text(encoding="utf-8"))
    for spec in manifest["meshes"]:
        name = spec["asset"]
        src = SRC_GEN / spec["file"]
        try:
            mesh = import_static_mesh(name, src)
            info = finalize_mesh(spec, mesh)
            REPORT["meshes"][name] = info
            sz = info["bounds_cm"]["size"]
            log(f"mesh {name:<22} tris_ue {info.get('triangles_ue')} (src {info.get('source_tris')}) "
                f"size {sz[0]:.1f}x{sz[1]:.1f}x{sz[2]:.1f} min_z {info['bounds_cm']['min'][2]:.2f} "
                f"slots {[s['slot'] for s in info['slots']]}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")
    try:
        if EAL.does_directory_exist(f"{MESH_DIR}/_staging"):
            EAL.delete_directory(f"{MESH_DIR}/_staging")
    except Exception:
        pass
    missing = [i for i in EXPECTED_ITEM_IDS if f"SM_Chunk_{i}" not in REPORT["meshes"]]
    if missing:
        error(f"missing expected chunk meshes: {missing}")


# ===========================================================================
# 3. Read-back verification (bounds / tris / slots vs manifest)
# ===========================================================================

def verify_assets():
    manifest = json.loads((SRC_GEN / "manifest_chunks.json").read_text(encoding="utf-8"))
    vr = {"checked": 0, "ok": 0, "failures": [], "meshes": {}, "instances": {}, "errors": []}
    for spec in manifest["meshes"]:
        name = spec["asset"]
        path = f"{MESH_DIR}/{name}"
        entry = {"asset": name}
        try:
            mesh = load_asset(path, unreal.StaticMesh)
            bb = mesh.get_bounding_box()
            size = [float(bb.max.x - bb.min.x), float(bb.max.y - bb.min.y), float(bb.max.z - bb.min.z)]
            tris = int(mesh.get_num_triangles(0))
            mats = []
            for i, sm in enumerate(list(mesh.static_materials or [])):
                mats.append({
                    "slot": str(getattr(sm, "material_slot_name", "")),
                    "material": sm.material_interface.get_path_name() if sm.material_interface else None,
                })
            exp = spec["bounds_cm"]["size"]
            entry.update({"triangles_ue": tris, "triangles_source": spec["triangles"], "size_cm": [round(v, 2) for v in size],
                          "size_source_cm": exp, "min_z": round(float(bb.min.z), 2), "slots": mats})
            fail = []
            # UE trims degenerate / duplicate triangles at build time (same as SM_LooseRock_1: 312 of 320), so the
            # engine count is expected to be <= the source count and close to it.
            if not (0.85 * spec["triangles"] <= tris <= spec["triangles"]):
                fail.append(f"tris {tris} outside 85%..100% of source {spec['triangles']}")
            for ax in range(3):
                if abs(size[ax] - exp[ax]) > 0.75:
                    fail.append(f"size[{ax}] {size[ax]:.2f} != {exp[ax]:.2f}")
            if abs(float(bb.min.z)) > 0.25:
                fail.append(f"min_z {bb.min.z:.2f} != 0 (pivot not at bottom)")
            names = sorted(s["slot"] for s in mats)
            if names != sorted(spec["slots"]):
                fail.append(f"slots {names} != {sorted(spec['slots'])}")
            for m in mats:
                if not m["material"]:
                    fail.append(f"slot {m['slot']} has no material")
            entry["failures"] = fail
            if fail:
                vr["failures"].append(f"{name}: " + "; ".join(fail))
            else:
                vr["ok"] += 1
        except Exception as exc:  # noqa: BLE001
            entry["failures"] = [str(exc)]
            vr["failures"].append(f"{name}: {exc}")
        vr["checked"] += 1
        vr["meshes"][name] = entry
    for name in MI_SPECS:
        path = f"{MAT_DIR}/{name}"
        try:
            mi = load_asset(path, unreal.MaterialInstanceConstant)
            parent = mi.get_editor_property("parent")
            entry = {"parent": parent.get_path_name() if parent else None}
            tex = MEL.get_material_instance_texture_parameter_value(mi, "BaseColorTex")
            entry["base_color_tex"] = tex.get_path_name() if tex else None
            if parent is None or not str(parent.get_path_name()).startswith(PBR_MASTER):
                vr["failures"].append(f"{name}: wrong parent {entry['parent']}")
            if tex is None:
                vr["failures"].append(f"{name}: BaseColorTex missing")
            vr["instances"][name] = entry
        except Exception as exc:  # noqa: BLE001
            vr["failures"].append(f"{name}: {exc}")
    vr["ok_all"] = len(vr["failures"]) == 0
    vr["errors"] = vr["failures"]
    return vr


# ===========================================================================
# main
# ===========================================================================

def main():
    t0 = time.time()
    log("=== pickup chunk asset import start ===")
    for d in (PICKUPS_DIR, MAT_DIR, MESH_DIR):
        try:
            EAL.make_directory(d)
        except Exception as exc:  # noqa: BLE001
            warn(f"make_directory({d}): {exc}")
    for step, fn in (("instances", build_instances), ("meshes", import_all_meshes)):
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            error(f"step '{step}' failed: {exc}\n{traceback.format_exc()}")
    verify = {}
    try:
        verify = verify_assets()
        for f in verify.get("failures", []):
            error(f"verify: {f}")
    except Exception as exc:  # noqa: BLE001
        error(f"verify step failed: {exc}\n{traceback.format_exc()}")
    REPORT["verify"] = {"ok": verify.get("ok"), "checked": verify.get("checked"), "failures": verify.get("failures", [])}
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    REPORT["summary"] = {
        "instances": len(REPORT["instances"]),
        "meshes": len(REPORT["meshes"]),
        "verify_ok": verify.get("ok"),
        "verify_checked": verify.get("checked"),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
        VERIFY_PATH.write_text(json.dumps(verify, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        unreal.log_warning(f"[ExoPickups] could not write report: {exc}")
    log(f"=== pickup chunk asset import done: {REPORT['summary']} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
