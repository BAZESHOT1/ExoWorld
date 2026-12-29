# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 (Agent GLASS-SILICON) - glass material + glass block/wall mesh import (UE 5.9 editor Python).

Run headless (from the project root, no other UnrealEditor instance running):
    .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\construction\\import_glass_assets.py -LogName glass_import

What it builds (idempotent):
  /Game/Construction/Materials/M_Con_Glass        translucent glass master: two-sided, surface forward shading,
                                                  Tint (light cyan) + Fresnel-driven opacity (clear centre 0.24, bright
                                                  rim 0.72), roughness 0.06, metallic 0, specular 0.85; no Nanite.
  /Game/Construction/Meshes/SM_Con_glass_block    1x1x1 m glass cube: slot "Glass" -> M_Con_Glass, "MetalDark" -> MI_Con_MetalDark
  /Game/Construction/Meshes/SM_Con_glass_wall     18 cm glass wall (Y 41..59): same slot mapping
      -> simple box collision from the mesh bounds (block 100^3, wall 100x18x100), Nanite OFF (translucent material).
  SourceArt/Construction/glass_import_report.json  summary (material compile stats, mesh slots/bounds/collision)

Prerequisite: python Scripts/construction/gen_glass_assets.py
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
import import_construction_assets as C  # noqa: E402  (reuses ensure_material/Graph/import_static_mesh/set_collision helpers)

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
BM = unreal.BlendMode
MP = unreal.MaterialProperty

MAT_DIR = "/Game/Construction/Materials"
GLASS_MASTER = "M_Con_Glass"
GLASS_MAT_PATH = f"{MAT_DIR}/{GLASS_MASTER}"
SLOT_MAT = {
    "Glass": GLASS_MAT_PATH,
    "MetalDark": f"{MAT_DIR}/MI_Con_MetalDark",
}
SRC_GEN = C.SRC_GEN
REPORT_PATH = C.SRC_ROOT / "glass_import_report.json"
REPORT = {"material": {}, "meshes": {}, "warnings": [], "errors": []}
ERRORS = []


def log(msg):
    unreal.log(f"[ExoGlass] {msg}")


def error(msg):
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoGlass] {msg}")


def build_glass_material():
    mat, _ = C.ensure_material(GLASS_MASTER)
    C.prep_master(mat, True, BM.BLEND_TRANSLUCENT, False)
    # Surface forward shading keeps specular highlights + reflections on the translucent surface (Lumen/SSR friendly).
    for prop, value in (
        ("translucency_lighting_mode", unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING),
        ("shading_model", unreal.MaterialShadingModel.MSM_DEFAULT_LIT),
    ):
        try:
            mat.set_editor_property(prop, value)
        except Exception as exc:  # noqa: BLE001
            REPORT["warnings"].append(f"{prop}: {exc}")
    g = C.Graph(mat)
    tint = g.expr("VectorParameter", -900, -300, parameter_name="Tint",
                  default_value=unreal.LinearColor(0.55, 0.82, 0.84, 1.0))
    g.out(tint, ["RGB", "RGBA", ""], MP.MP_BASE_COLOR)
    # Fresnel rim -> lerp(OpacityCore, OpacityEdge, fresnel) -> Opacity
    fres = g.expr("Fresnel", -900, 60)
    core = g.expr("ScalarParameter", -900, 260, parameter_name="OpacityCore", default_value=0.24)
    edge = g.expr("ScalarParameter", -900, 380, parameter_name="OpacityEdge", default_value=0.72)
    lerp = g.expr("LinearInterpolate", -420, 200)
    g.link(core, "", lerp, "A")
    g.link(edge, "", lerp, "B")
    g.link(fres, ["", "Result"], lerp, "Alpha")
    g.out(lerp, "", MP.MP_OPACITY)
    rough = g.expr("Constant", -420, 520, r=0.06)
    g.out(rough, "", MP.MP_ROUGHNESS)
    metal = g.expr("Constant", -420, 620, r=0.0)
    g.out(metal, "", MP.MP_METALLIC)
    spec = g.expr("Constant", -420, 720, r=0.85)
    g.out(spec, "", MP.MP_SPECULAR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    C.compile_check(mat, GLASS_MAT_PATH)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {GLASS_MAT_PATH}")
    info = {
        "path": GLASS_MAT_PATH, "blend": "TRANSLUCENT", "two_sided": True,
        "shading": "MSM_DEFAULT_LIT / TLM_SURFACE_FORWARD_SHADING",
        "tint": [0.55, 0.82, 0.84], "opacity_core": 0.24, "opacity_edge": 0.72,
        "roughness": 0.06, "metallic": 0.0, "specular": 0.85, "nanite": False,
        "compile": C.REPORT["materials"].get(GLASS_MAT_PATH, {}),
    }
    REPORT["material"] = info
    log(f"material {GLASS_MAT_PATH}: compile={info['compile'].get('compiled')} errors={info['compile'].get('compile_errors')}")
    return mat


def import_glass_meshes():
    manifest = json.loads((SRC_GEN / "manifest_glass.json").read_text(encoding="utf-8"))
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
            col = C.set_collision(mesh, name, "box")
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
                "nanite_was_enabled": nan.get("before"), "collision": col, "source_tris": spec.get("triangles"),
            }
            try:
                info["collision"].update(C.read_collision_info(mesh, name))
                info["nanite_enabled"] = bool(mesh.get_editor_property("nanite_settings").enabled)
            except Exception as exc:  # noqa: BLE001
                REPORT["warnings"].append(f"{name}: readback: {exc}")
            REPORT["meshes"][name] = info
            log(f"mesh {name}: slots {[s['slot'] for s in slots_out]} size {info['bounds_cm']['size']} col {col.get('complexity')} nanite {info.get('nanite_enabled')}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")


def main():
    t0 = time.time()
    log("=== glass asset import start ===")
    C.EAL.make_directory(MAT_DIR)
    C.EAL.make_directory(C.MESH_DIR)
    for step, fn in (("material", build_glass_material), ("meshes", import_glass_meshes)):
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            error(f"step '{step}' failed: {exc}\n{traceback.format_exc()}")
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        log(f"could not write report: {exc}")
    log(f"=== glass asset import done: ok={REPORT['ok']} meshes={len(REPORT['meshes'])} errors={len(ERRORS)} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
