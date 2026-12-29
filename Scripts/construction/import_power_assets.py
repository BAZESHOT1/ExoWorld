# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 (Agent POWER-GEN) - hydro generator + runner mesh import.

Run headless (from the project root, no other UnrealEditor instance running):
    UnrealEditor-Cmd.exe <ExoWorld.uproject> -run=pythonscript -script=Scripts/construction/import_power_assets.py -unattended -nop4 -nosplash

What it builds (idempotent):
  /Game/Construction/Meshes/SM_Con_hydro_generator        500x300x300 cm housing, pivot at min corner, flow along +X;
                                                          slots MetalDark/MetalPanel/MetalLight/MetalOrange/DeviceMetal/Rubber
                                                          -> existing MI_Con_* instances; box collision; Nanite off.
  /Game/Construction/Meshes/SM_Con_hydro_generator_rotor   runner (hub + 4 blades + shroud), pivot at hub centre, axis +X;
                                                          no collision; Nanite off.
  SourceArt/Construction/power_import_report.json           summary (mesh slots/bounds/collision)

Prerequisite: python Scripts/construction/gen_power_assets.py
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
import import_construction_assets as C  # noqa: E402  (import_static_mesh / set_collision / apply_nanite helpers)

EAL = unreal.EditorAssetLibrary
MAT_DIR = "/Game/Construction/Materials"
SLOT_MAT = {
    "MetalDark": f"{MAT_DIR}/MI_Con_MetalDark",
    "MetalPanel": f"{MAT_DIR}/MI_Con_MetalPanel",
    "MetalLight": f"{MAT_DIR}/MI_Con_MetalLight",
    "MetalOrange": f"{MAT_DIR}/MI_Con_MetalOrange",
    "DeviceMetal": f"{MAT_DIR}/MI_Con_DeviceMetal",
    "Rubber": f"{MAT_DIR}/MI_Con_Rubber",
}
SRC_GEN = C.SRC_GEN
REPORT_PATH = C.SRC_ROOT / "power_import_report.json"
REPORT = {"meshes": {}, "warnings": [], "errors": []}
ERRORS = []


def log(msg):
    unreal.log(f"[ExoPowerAssets] {msg}")


def error(msg):
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoPowerAssets] {msg}")


def import_power_meshes():
    manifest = json.loads((SRC_GEN / "manifest_power.json").read_text(encoding="utf-8"))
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
            REPORT["meshes"][name] = info
            log(f"mesh {name}: slots {[s['slot'] for s in slots_out]} size {info['bounds_cm']['size']} col {spec.get('collision', 'box')}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")


def main():
    t0 = time.time()
    log("=== power asset import start ===")
    C.EAL.make_directory(MAT_DIR)
    C.EAL.make_directory(C.MESH_DIR)
    try:
        import_power_meshes()
    except Exception as exc:  # noqa: BLE001
        error(f"step 'meshes' failed: {exc}\n{traceback.format_exc()}")
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        log(f"could not write report: {exc}")
    log(f"=== power asset import done: ok={REPORT['ok']} meshes={len(REPORT['meshes'])} errors={len(ERRORS)} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
