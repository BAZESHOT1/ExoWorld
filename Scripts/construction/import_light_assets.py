# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 (Agent LIGHTS) - emissive light material + lamp / spotlight / glow / flashlight mesh import.

Run headless (from the project root, no other UnrealEditor instance running):
    UnrealEditor-Cmd.exe <ExoWorld.uproject> -run=pythonscript -script=Scripts/construction/import_light_assets.py -unattended -nop4 -nosplash

What it builds (idempotent):
  /Game/Construction/Materials/M_Con_LightEmissive   opaque emissive master: BaseColor / Roughness scalars,
                                                     EmissiveColor * EmissiveStrength (scalar, HDR) -> Emissive.
                                                     EmissiveStrength is driven per light by the glow-overlay MID
                                                     (UMaterialInstanceDynamic, ExoStructureLights) and defaults to
                                                     a dim "unpowered lens" value on the static MIs below.
  /Game/Construction/Materials/MI_Con_LampGlow       warm lens (EmissiveColor 1.0/0.72/0.42, strength 0.8, dim)
  /Game/Construction/Materials/MI_Con_SpotGlow       cool lens (EmissiveColor 1.0/0.94/0.84, strength 0.8, dim)
  /Game/Construction/Meshes/SM_Con_lamp              slots: MetalDark/MetalPanel/MetalLight/DeviceMetal -> MI_Con_*,
                                                     LampGlow -> MI_Con_LampGlow; box collision; Nanite off
  /Game/Construction/Meshes/SM_Con_spotlight         + SpotGlow -> MI_Con_SpotGlow; box collision; Nanite off
  /Game/Construction/Meshes/SM_Con_light_glow        glow ellipsoid (LampGlow), box collision; Nanite off
  /Game/Construction/Meshes/SM_Con_flashlight        held flashlight viewmodel (LampGlow lens + metal/rubber slots)
  SourceArt/Construction/light_import_report.json    summary (material compile stats, mesh slots/bounds/collision)

Prerequisite: python Scripts/construction/gen_light_assets.py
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
import import_construction_assets as C  # noqa: E402  (ensure_material / Graph / import_static_mesh / set_collision helpers)

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
BM = unreal.BlendMode
MP = unreal.MaterialProperty

MAT_DIR = "/Game/Construction/Materials"
LIGHT_MASTER = "M_Con_LightEmissive"
LIGHT_MAT_PATH = f"{MAT_DIR}/{LIGHT_MASTER}"
SLOT_MAT = {
    "MetalDark": f"{MAT_DIR}/MI_Con_MetalDark",
    "MetalPanel": f"{MAT_DIR}/MI_Con_MetalPanel",
    "MetalLight": f"{MAT_DIR}/MI_Con_MetalLight",
    "MetalOrange": f"{MAT_DIR}/MI_Con_MetalOrange",
    "DeviceMetal": f"{MAT_DIR}/MI_Con_DeviceMetal",
    "Rubber": f"{MAT_DIR}/MI_Con_Rubber",
    "LampGlow": f"{MAT_DIR}/MI_Con_LampGlow",
    "SpotGlow": f"{MAT_DIR}/MI_Con_SpotGlow",
}
SRC_GEN = C.SRC_GEN
REPORT_PATH = C.SRC_ROOT / "light_import_report.json"
REPORT = {"material": {}, "instances": {}, "meshes": {}, "warnings": [], "errors": []}
ERRORS = []


def log(msg):
    unreal.log(f"[ExoLight] {msg}")


def error(msg):
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[ExoLight] {msg}")


def build_light_material():
    mat, _ = C.ensure_material(LIGHT_MASTER)
    C.prep_master(mat, False, BM.BLEND_OPAQUE, False)
    g = C.Graph(mat)
    base = g.expr("VectorParameter", -900, -320, parameter_name="BaseColor",
                  default_value=unreal.LinearColor(0.72, 0.68, 0.60, 1.0))
    g.out(base, ["RGB", "RGBA", ""], MP.MP_BASE_COLOR)
    rough = g.expr("ScalarParameter", -900, -80, parameter_name="Roughness", default_value=0.28)
    g.out(rough, "", MP.MP_ROUGHNESS)
    metal = g.expr("Constant", -420, 40, r=0.0)
    g.out(metal, "", MP.MP_METALLIC)
    spec = g.expr("Constant", -420, 140, r=0.6)
    g.out(spec, "", MP.MP_SPECULAR)
    # Emissive = EmissiveColor * EmissiveStrength (HDR; driven per light by the glow MID).
    ecol = g.expr("VectorParameter", -900, 260, parameter_name="EmissiveColor",
                  default_value=unreal.LinearColor(1.0, 0.74, 0.46, 1.0))
    estr = g.expr("ScalarParameter", -900, 480, parameter_name="EmissiveStrength", default_value=1.0)
    mul = g.expr("Multiply", -420, 340)
    g.link(ecol, ["RGB", "RGBA", ""], mul, "A")
    g.link(estr, "", mul, "B")
    g.out(mul, "", MP.MP_EMISSIVE_COLOR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    C.compile_check(mat, LIGHT_MAT_PATH)
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {LIGHT_MAT_PATH}")
    info = {
        "path": LIGHT_MAT_PATH, "blend": "OPAQUE", "two_sided": False,
        "params": {"BaseColor": [0.72, 0.68, 0.60], "Roughness": 0.28, "EmissiveColor": [1.0, 0.74, 0.46], "EmissiveStrength": 1.0},
        "emissive": "EmissiveColor * EmissiveStrength", "nanite": False,
        "compile": C.REPORT["materials"].get(LIGHT_MAT_PATH, {}),
    }
    REPORT["material"] = info
    log(f"material {LIGHT_MAT_PATH}: compile={info['compile'].get('compiled')} errors={info['compile'].get('compile_errors')}")
    return mat


def build_glow_mi(name, parent, base, emissive, strength, rough):
    path = f"{MAT_DIR}/{name}"
    mi = EAL.load_asset(path)
    if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
        raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
    if mi is None:
        mi = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, MAT_DIR, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
    if mi is None:
        raise RuntimeError(f"Could not create {path}")
    MEL.clear_all_material_instance_parameters(mi)
    MEL.set_material_instance_parent(mi, parent)
    MEL.set_material_instance_vector_parameter_value(mi, "BaseColor", unreal.LinearColor(base[0], base[1], base[2], 1.0))
    MEL.set_material_instance_scalar_parameter_value(mi, "Roughness", float(rough))
    MEL.set_material_instance_vector_parameter_value(mi, "EmissiveColor", unreal.LinearColor(emissive[0], emissive[1], emissive[2], 1.0))
    MEL.set_material_instance_scalar_parameter_value(mi, "EmissiveStrength", float(strength))
    MEL.update_material_instance(mi)
    if not EAL.save_loaded_asset(mi, False):
        error(f"Failed to save {path}")
    REPORT["instances"][path] = {"parent": parent.get_name(), "base": list(base), "emissive": list(emissive), "emissive_strength": float(strength), "roughness": float(rough)}
    log(f"mi {name}: emissive {list(emissive)} x {strength}")


def import_light_meshes():
    manifest = json.loads((SRC_GEN / "manifest_light.json").read_text(encoding="utf-8"))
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
    log("=== light asset import start ===")
    C.EAL.make_directory(MAT_DIR)
    C.EAL.make_directory(C.MESH_DIR)
    for step, fn in (("material", build_light_material), ("instances", None), ("meshes", import_light_meshes)):
        try:
            if step == "material":
                mat = fn()
                build_glow_mi("MI_Con_LampGlow", mat, (0.85, 0.80, 0.70), (1.0, 0.72, 0.42), 0.8, 0.25)
                build_glow_mi("MI_Con_SpotGlow", mat, (0.86, 0.86, 0.84), (1.0, 0.94, 0.84), 0.8, 0.25)
            elif fn is not None:
                fn()
        except Exception as exc:  # noqa: BLE001
            error(f"step '{step}' failed: {exc}\n{traceback.format_exc()}")
    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        log(f"could not write report: {exc}")
    log(f"=== light asset import done: ok={REPORT['ok']} meshes={len(REPORT['meshes'])} errors={len(ERRORS)} in {REPORT['seconds']}s ===")


if __name__ == "__main__":
    main()
