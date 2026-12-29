# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.4 (Agent ASSETS) - independent verification of the pilot seat asset.

Run in a FRESH editor commandlet (reads everything back from disk, imports nothing):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 `
        -Script Scripts\\stage54\\verify_stage54_assets.py -LogName stage54_verify

Checks:
  * /Game/Construction/Meshes/SM_Con_pilot_seat exists and loads as StaticMesh
  * bounds inside the 0..100 cm cell, stands on z = 0, match SourceArt/Stage54/manifest_pilot_seat.json (<= 0.35 cm)
  * triangle count equals the generator source (Nanite triangle count when Nanite is enabled), Nanite enabled + valid
  * every material slot is assigned to the expected EXISTING /Game/Construction/Materials/MI_Con_* instance
    (MI exists, has a parent master, emissive slots LED_Cyan / LED_Orange / LED_Green have non-zero HDR emissive)
  * simple box collision = 1 element matching mesh bounds, no convex hull
  * records the /Game/Construction/Materials MI inventory (confirms no new material / master / texture was required)
Writes Scripts/stage54/verify_report.json.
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
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "stage54" / "verify_stage54_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_DIR = ROOT / "SourceArt" / "Stage54"
MANIFEST_PATH = SRC_DIR / "manifest_pilot_seat.json"
GLTF_PATH = SRC_DIR / "SM_Con_pilot_seat.gltf"
OUT = SCRIPT_PATH.parent / "verify_report.json"

CON_MAT = "/Game/Construction/Materials"
CON_MESH = "/Game/Construction/Meshes"
SLOT_TO_MI = {
    "MetalPanel": "MI_Con_MetalPanel", "MetalOrange": "MI_Con_MetalOrange", "MetalDark": "MI_Con_MetalDark",
    "MetalLight": "MI_Con_MetalLight", "Copper": "MI_Con_Copper", "DeviceMetal": "MI_Con_DeviceMetal",
    "Rubber": "MI_Con_Rubber", "Concrete": "MI_Con_Concrete", "SolarCells": "MI_Con_SolarCells",
    "LED_Green": "MI_Con_LED_Green", "LED_Orange": "MI_Con_LED_Orange", "LED_Cyan": "MI_Con_LED_Cyan",
    "LED_Red": "MI_Con_LED_Red",
}
EMISSIVE_SLOTS = ("LED_Cyan", "LED_Orange", "LED_Green")

PROBLEMS: list = []
REPORT = {"ok": False, "mesh": {}, "materials": {}, "inventory": {}, "checks": {}, "problems": PROBLEMS}


def log(msg):
    unreal.log(f"[Exo54V] {msg}")


def problem(msg):
    PROBLEMS.append(msg)
    unreal.log_error(f"[Exo54V] {msg}")


def check_mi(slot: str, mi_name: str, expect_parent: bool = True) -> dict:
    path = f"{CON_MAT}/{mi_name}"
    out = {"slot": slot, "path": path, "exists": False}
    if not EAL.does_asset_exist(path):
        problem(f"material instance missing: {path}")
        return out
    mi = EAL.load_asset(path)
    if not isinstance(mi, unreal.MaterialInstanceConstant):
        problem(f"{path} is not a MaterialInstanceConstant")
        return out
    parent = mi.get_editor_property("parent")
    out["exists"] = True
    out["parent"] = parent.get_name() if parent else None
    out["parent_valid"] = bool(parent is not None and (parent.get_name().startswith("M_Con_")))
    if expect_parent and not out["parent_valid"]:
        problem(f"{path}: parent {out['parent']} is not an existing M_Con_* master")
    try:
        if slot in EMISSIVE_SLOTS:
            c = MEL.get_material_instance_vector_parameter_value(mi, "EmissiveColor")
            em = [round(float(c.r), 3), round(float(c.g), 3), round(float(c.b), 3)]
            out["emissive_hdr"] = em
            out["emissive_ok"] = max(em) >= 1.0
            if not out["emissive_ok"]:
                problem(f"{path}: emissive slot has non-HDR EmissiveColor {em}")
        else:
            c = MEL.get_material_instance_vector_parameter_value(mi, "EmissiveColor")
            out["emissive_hdr"] = [round(float(c.r), 3), round(float(c.g), 3), round(float(c.b), 3)]
    except Exception as exc:  # noqa: BLE001
        out["emissive_read_error"] = str(exc)
    return out


def main():
    log("=== Stage 5.4 pilot seat verification start (fresh process, reading from disk) ===")
    manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    spec = manifest["meshes"][0]
    name = spec["asset"]
    path = f"{CON_MESH}/{name}"
    checks = REPORT["checks"]
    REPORT["source"] = {
        "gltf": str(GLTF_PATH.relative_to(ROOT)).replace("\\", "/"),
        "gltf_bytes": GLTF_PATH.stat().st_size if GLTF_PATH.is_file() else None,
        "manifest": str(MANIFEST_PATH.relative_to(ROOT)).replace("\\", "/"),
        "manifest_bounds_cm": spec["bounds_cm"], "source_tris": spec["triangles"],
        "nanite_requested": spec["nanite_requested"], "slots": spec["slots"], "triangles_by_slot": spec["triangles_by_slot"],
    }
    for sub in (CON_MESH, CON_MAT):
        try:
            REPORT["inventory"][sub] = sorted(a.split("/")[-1].split(".")[0] for a in EAL.list_assets(sub, recursive=False, include_folder=False))
        except Exception as exc:  # noqa: BLE001
            problem(f"list_assets {sub}: {exc}")

    # ---- material instances (existing, read-only) ----
    for slot in spec["slots"]:
        mi_name = SLOT_TO_MI.get(slot)
        if not mi_name:
            problem(f"slot '{slot}' has no existing MI mapping")
            continue
        REPORT["materials"][slot] = check_mi(slot, mi_name)

    # ---- mesh ----
    mesh_info = {"asset": name, "path": f"{path}.{name}", "exists": False}
    REPORT["mesh"] = mesh_info
    if not EAL.does_asset_exist(path):
        problem(f"mesh asset missing: {path}")
    else:
        try:
            mesh = EAL.load_asset(path)
            if not isinstance(mesh, unreal.StaticMesh):
                problem(f"{path} is not a StaticMesh")
                raise RuntimeError("not a StaticMesh")
            mesh_info["exists"] = True
            bb = mesh.get_bounding_box()
            mn = [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)]
            mx = [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)]
            sz = [round(mx[i] - mn[i], 2) for i in range(3)]
            mesh_info.update({"bounds_min_cm": mn, "bounds_max_cm": mx, "size_cm": sz})

            # cell / floor / manifest bounds
            cell = spec.get("cell_cm") or [100, 100, 100]
            tol = 0.35
            checks["inside_cell_0_100"] = bool(min(mn) >= -tol and mx[0] <= cell[0] + tol and mx[1] <= cell[1] + tol and mx[2] <= cell[2] + tol)
            checks["stands_on_floor_z0"] = bool(abs(mn[2]) <= 0.1)
            exp = spec["bounds_cm"]
            dev = max(max(abs(mn[i] - exp["min"][i]), abs(mx[i] - exp["max"][i])) for i in range(3))
            mesh_info["bounds_dev_cm"] = round(dev, 3)
            checks["bounds_match_manifest"] = bool(dev <= 0.35)
            checks["height_cm"] = sz[2]
            checks["height_92_100"] = bool(92.0 <= sz[2] <= 100.0)
            checks["pivot_min_corner_at_cell_origin"] = bool(abs(mn[0] - exp["min"][0]) <= 0.35 and abs(mn[1] - exp["min"][1]) <= 0.35 and abs(mn[2]) <= 0.1)
            for c in ("inside_cell_0_100", "stands_on_floor_z0", "bounds_match_manifest", "height_92_100", "pivot_min_corner_at_cell_origin"):
                if not checks[c]:
                    problem(f"bounds check failed: {c} (min {mn}, max {mx}, manifest {exp})")

            # triangles / Nanite
            ns = mesh.get_editor_property("nanite_settings")
            nan = bool(ns.enabled)
            tris_fb = int(mesh.get_num_triangles(0))
            info_t = {"nanite_enabled": nan, "tris_fallback": tris_fb, "source_tris": int(spec["triangles"]), "nanite_requested": bool(spec["nanite_requested"])}
            if nan:
                info_t["nanite_tris"] = int(mesh.get_num_nanite_triangles())
                info_t["nanite_valid_data"] = bool(mesh.has_valid_nanite_data())
            eff = info_t.get("nanite_tris", tris_fb)
            info_t["tris_effective"] = eff
            mesh_info["triangles"] = info_t
            checks["nanite_matches_request"] = bool(nan == bool(spec["nanite_requested"]))
            checks["nanite_valid"] = bool((not nan) or info_t.get("nanite_valid_data"))
            checks["tris_match_source"] = bool(eff == int(spec["triangles"]))
            checks["tris_in_3000_6500"] = bool(3000 <= eff <= 6500)
            for c in ("nanite_matches_request", "nanite_valid", "tris_match_source", "tris_in_3000_6500"):
                if not checks[c]:
                    problem(f"triangle/nanite check failed: {c} ({info_t})")
            try:
                mesh_info["lods"] = int(mesh.get_num_lods())
                mesh_info["sections"] = int(mesh.get_num_sections(0))
            except Exception as exc:  # noqa: BLE001
                mesh_info["lod_section_read_error"] = str(exc)

            # material slots -> expected existing MI_Con_*
            sm_list = list(mesh.static_materials or [])
            n_slots = len(sm_list)
            assigned = []
            slot_names = []
            mats_ok = n_slots == len(spec["slots"])
            for i in range(n_slots):
                mo = mesh.get_material(i)
                mp = mo.get_path_name().split(".")[0] if mo else None
                assigned.append(mp)
                slot_names.append(str(getattr(sm_list[i], "material_slot_name", "") or getattr(sm_list[i], "imported_material_slot_name", "") or ""))
                want = f"{CON_MAT}/{SLOT_TO_MI.get(spec['slots'][i], '???')}" if i < len(spec["slots"]) else None
                if mp is None or mp != want or not mp.startswith(f"{CON_MAT}/MI_Con_") or not EAL.does_asset_exist(mp):
                    mats_ok = False
                    problem(f"slot {i}: material {mp} != expected existing {want}")
            mesh_info["materials"] = assigned
            mesh_info["slot_names"] = slot_names
            mesh_info["slot_count"] = n_slots
            checks["material_slots_ok"] = bool(mats_ok)
            if n_slots != len(spec["slots"]):
                problem(f"slot count {n_slots} != manifest {len(spec['slots'])}")

            # collision
            bs = mesh.get_editor_property("body_setup")
            agg = bs.get_editor_property("agg_geom")
            boxes = list(agg.get_editor_property("box_elems") or [])
            convex = list(agg.get_editor_property("convex_elems") or [])
            col = {"boxes": len(boxes), "convex": len(convex), "flag": str(bs.get_editor_property("collision_trace_flag"))}
            if len(boxes) == 1:
                b = boxes[0]
                col["box_cm"] = [round(float(b.get_editor_property(k)), 2) for k in ("x", "y", "z")]
                ctr = b.get_editor_property("center")
                col["center_cm"] = [round(float(ctr.x), 2), round(float(ctr.y), 2), round(float(ctr.z), 2)]
                checks["collision_box_matches_bounds"] = bool(max(abs(col["box_cm"][k] - sz[k]) for k in range(3)) <= 0.5)
            else:
                checks["collision_box_matches_bounds"] = False
            checks["collision_ok"] = bool(len(boxes) == 1 and len(convex) == 0 and checks.get("collision_box_matches_bounds"))
            mesh_info["collision"] = col
            if not checks["collision_ok"]:
                problem(f"collision check failed: {col}")
            log(f"mesh {name}: reloaded-from-disk bounds min {mn} max {mx} size {sz} | tris {eff} (fallback {tris_fb}, nanite {nan}) | "
                f"slots {n_slots} -> {[m.split('/')[-1] if m else None for m in assigned]} | collision {col}")
        except Exception as exc:  # noqa: BLE001
            problem(f"mesh verification exception: {exc}\n{traceback.format_exc()}")

    REPORT["ok"] = len(PROBLEMS) == 0
    REPORT["summary"] = {
        "mesh_ok": bool(REPORT["mesh"].get("exists")) and all(v for k, v in checks.items() if isinstance(v, bool)),
        "tris": (REPORT["mesh"].get("triangles") or {}).get("tris_effective"),
        "size_cm": REPORT["mesh"].get("size_cm"),
        "bounds_min_cm": REPORT["mesh"].get("bounds_min_cm"),
        "bounds_max_cm": REPORT["mesh"].get("bounds_max_cm"),
        "nanite": (REPORT["mesh"].get("triangles") or {}).get("nanite_enabled"),
        "slots": REPORT["mesh"].get("slot_count"),
        "materials_reused": sum(1 for v in REPORT["materials"].values() if v.get("exists")),
        "failed_checks": [k for k, v in checks.items() if isinstance(v, bool) and not v],
        "problems": len(PROBLEMS),
    }
    OUT.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    log(f"checks: {json.dumps({k: v for k, v in checks.items()})}")
    log(f"=== Stage 5.4 pilot seat verification done: ok={REPORT['ok']} summary={REPORT['summary']} ===")


if __name__ == "__main__":
    main()
