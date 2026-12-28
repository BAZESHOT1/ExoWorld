# -*- coding: utf-8 -*-
"""ExoWorld Stage 4 - Light Foliage derived material instances (Agent LF).

Reads the user-provided Light Foliage pack (`/Game/Light_Foliage`, read-only) and creates derived
MaterialInstanceConstant assets under `/Game/Vegetation/LF/` that are parented to the pack's
`M_Master_Foliage` (so all pack textures, tints, masks, shading and SpeedTree/SimpleGrassWind graphs
are used unchanged) with only these overrides:

  * Wind switches: `Grass=True`, `FacingLeaf=False`, `Billboard=False` for every near foliage MI so
    the World Position Offset comes from the pack's SimpleGrassWind branch (driven by the pack's
    `WindPower` / `WindSpeed` material parameters, which UExoWindSubsystem animates through a small
    set of MIDs). The pack's SpeedTree node path only animates when the static mesh carries
    SpeedTree wind data, which these pack meshes do not have.
  * Calm wind defaults: WindPower 0.08..0.16 (pack defaults 0.10..0.50), WindSpeed 0.32..0.40.
  * Dry grass palette: `MI_LF_Dry_Grass_XX` copies `MI_Grass_XX` with straw Tint_1/2/3.
  * `_Far` variants: same textures/opacity, SSS off (`SSS_Amount=0`, `SSS_BaseColor_Amount=0`),
    Specular 0, Roughnes 1, and static WPO (Grass=False/FacingLeaf=False -> SpeedTree node without
    wind data = zero offset) for the cheap far ring.

Run headless (idempotent):
  UnrealEditor-Cmd.exe ExoWorld.uproject -run=pythonscript
      -script=Scripts/vegetation/build_light_foliage_assets.py -unattended -nop4 -nosplash -stdout
Report: SourceArt/LightFoliage/light_foliage_build_report.json
"""
from __future__ import annotations

import json
import os
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()

PACK_MAT_DIR = "/Game/Light_Foliage/Materials"
MASTER_PATH = f"{PACK_MAT_DIR}/Master_Materials/M_Master_Foliage"
DERIVED_DIR = "/Game/Vegetation/LF"

SCALAR_PARAMS = ["Specular", "Roughnes", "SSS_BaseColor_Amount", "SSS_Amount", "Opacity_Amount",
                 "WindPower", "WindSpeed", "FakeShadowDistance", "NNN"]
VECTOR_PARAMS = ["Tint_2", "Tint_3", "Tint_1", "SSS_Color"]
TEXTURE_PARAMS = ["Normal", "Mask"]
SWITCH_PARAMS = ["is Shrub", "Billboard", "Grass", "FacingLeaf"]

# Derived MI name -> (source pack MI, group, wind_power, wind_speed)
NEAR_NAMES = []
for i in range(1, 9):
    NEAR_NAMES.append((f"MI_LF_Grass_{i:02d}", f"MI_Grass_{i:02d}", "grass", 0.09, 0.36))
for i in range(1, 9):
    NEAR_NAMES.append((f"MI_LF_Dry_Grass_{i:02d}", f"MI_Grass_{i:02d}", "dry", 0.07, 0.32))
for i in range(1, 6):
    NEAR_NAMES.append((f"MI_LF_Bush_{i:02d}", f"MI_Bush_{i:02d}", "bush", 0.16, 0.34))
NEAR_NAMES += [
    ("MI_LF_Shrub", "MI_Shrub", "shrub", 0.11, 0.32),
    ("MI_LF_Branch", "MI_Branch", "branch", 0.10, 0.32),
    ("MI_LF_Flower_01", "MI_Flower_01", "flower", 0.07, 0.34),
    ("MI_LF_Flower_02", "MI_Flower_02", "flower", 0.07, 0.34),
]

DRY_TINTS = {
    "Tint_1": (0.34, 0.29, 0.115),
    "Tint_2": (0.215, 0.175, 0.060),
    "Tint_3": (0.125, 0.100, 0.036),
    "SSS_Color": (0.046, 0.038, 0.018),
}

REPORT = {"master": MASTER_PATH, "derived_dir": DERIVED_DIR, "instances": {}, "errors": []}
ERRORS = REPORT["errors"]


def log(msg: str) -> None:
    unreal.log(f"[ExoLF] {msg}")


def warn(msg: str) -> None:
    unreal.log_warning(f"[ExoLF] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoLF] {msg}")


def load_asset(path: str):
    return EAL.load_asset(path)


def read_source_params(src) -> dict:
    """Reads the effective parameter values of a pack MI (read-only)."""
    d = {"scalars": {}, "vectors": {}, "textures": {}, "switches": {}}
    for k in SCALAR_PARAMS:
        try:
            d["scalars"][k] = float(MEL.get_material_instance_scalar_parameter_value(src, k))
        except Exception as exc:  # noqa: BLE001
            warn(f"{src.get_name()} scalar {k}: {exc}")
    for k in VECTOR_PARAMS:
        try:
            c = MEL.get_material_instance_vector_parameter_value(src, k)
            d["vectors"][k] = (float(c.r), float(c.g), float(c.b))
        except Exception as exc:  # noqa: BLE001
            warn(f"{src.get_name()} vector {k}: {exc}")
    for k in TEXTURE_PARAMS:
        try:
            t = MEL.get_material_instance_texture_parameter_value(src, k)
            d["textures"][k] = t
        except Exception as exc:  # noqa: BLE001
            warn(f"{src.get_name()} texture {k}: {exc}")
    for k in SWITCH_PARAMS:
        try:
            d["switches"][k] = bool(MEL.get_material_instance_static_switch_parameter_value(src, k))
        except Exception:  # noqa: BLE001
            d["switches"][k] = False
    return d


def ensure_mi(name: str, parent):
    EAL.make_directory(DERIVED_DIR)
    path = f"{DERIVED_DIR}/{name}"
    mi = load_asset(path) if EAL.does_asset_exist(path) else None
    if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
        raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
    if mi is None:
        mi = ASSET_TOOLS.create_asset(name, DERIVED_DIR, unreal.MaterialInstanceConstant,
                                      unreal.MaterialInstanceConstantFactoryNew())
        if mi is None:
            raise RuntimeError(f"Could not create {path}")
    else:
        MEL.clear_all_material_instance_parameters(mi)
    MEL.set_material_instance_parent(mi, parent)
    return mi, path


def write_mi(name: str, parent, data: dict) -> bool:
    try:
        mi, path = ensure_mi(name, parent)
        for k, t in data["textures"].items():
            if t is None:
                raise RuntimeError(f"{name}: texture param {k} is None")
            MEL.set_material_instance_texture_parameter_value(mi, k, t)
        for k, v in data["scalars"].items():
            MEL.set_material_instance_scalar_parameter_value(mi, k, float(v))
        for k, v in data["vectors"].items():
            MEL.set_material_instance_vector_parameter_value(
                mi, k, unreal.LinearColor(float(v[0]), float(v[1]), float(v[2]), 1.0))
        for k, v in data["switches"].items():
            try:
                MEL.set_material_instance_static_switch_parameter_value(mi, k, bool(v))
            except Exception as exc:  # noqa: BLE001
                warn(f"{name}: static switch {k} could not be set: {exc}")
        MEL.update_material_instance(mi)
        if not EAL.save_loaded_asset(mi, False):
            raise RuntimeError(f"Failed to save {path}")
        REPORT["instances"][path] = {
            "source": data.get("source"),
            "parent": MASTER_PATH,
            "scalars": {k: round(float(v), 4) for k, v in data["scalars"].items()},
            "vectors": {k: [round(float(x), 4) for x in v] for k, v in data["vectors"].items()},
            "textures": {k: (t.get_path_name().split(".")[0] if t is not None else None) for k, t in data["textures"].items()},
            "switches": {k: bool(v) for k, v in data["switches"].items()},
        }
        return True
    except Exception as exc:  # noqa: BLE001
        error(f"Building {name} failed: {exc}\n{traceback.format_exc()}")
        return False


def main() -> None:
    master = load_asset(MASTER_PATH)
    if master is None or not isinstance(master, unreal.Material):
        error(f"Light Foliage master not found: {MASTER_PATH}")
        return
    log(f"master ok: {MASTER_PATH}")

    built_near = 0
    built_far = 0
    for name, src_name, group, wind_power, wind_speed in NEAR_NAMES:
        src_path = f"{PACK_MAT_DIR}/{src_name}"
        src = load_asset(src_path)
        if src is None:
            error(f"pack material missing: {src_path}")
            continue
        params = read_source_params(src)
        # Wind path: always the pack's SimpleGrassWind branch (Grass=True, FacingLeaf=False).
        params["switches"]["Grass"] = True
        params["switches"]["FacingLeaf"] = False
        params["switches"]["Billboard"] = False
        params["scalars"]["WindPower"] = float(wind_power)
        params["scalars"]["WindSpeed"] = float(wind_speed)
        params["source"] = src_path
        if group == "dry":
            for k, v in DRY_TINTS.items():
                params["vectors"][k] = v
            params["scalars"]["SSS_Amount"] = 1.4
        if write_mi(name, master, params):
            built_near += 1
            log(f"near {name} <- {src_name} ({group}, WindPower {wind_power}, WindSpeed {wind_speed})")
        # Far variant: no SSS, no specular, rough, WPO static (SpeedTree node with no wind data).
        if group != "dry":
            far = {
                "scalars": dict(params["scalars"]),
                "vectors": dict(params["vectors"]),
                "textures": dict(params["textures"]),
                "switches": dict(params["switches"]),
                "source": src_path,
            }
            far["scalars"]["SSS_Amount"] = 0.0
            far["scalars"]["SSS_BaseColor_Amount"] = 0.0
            far["scalars"]["Specular"] = 0.0
            far["scalars"]["Roughnes"] = 1.0
            far["switches"]["Grass"] = False
            far["switches"]["FacingLeaf"] = False
            far["switches"]["Billboard"] = False
            far_name = f"{name}_Far"
            if write_mi(far_name, master, far):
                built_far += 1
    # Dry grass far variants reuse the dry palette.
    for name, src_name, group, wind_power, wind_speed in NEAR_NAMES:
        if group != "dry":
            continue
        src = load_asset(f"{PACK_MAT_DIR}/{src_name}")
        params = read_source_params(src)
        params["switches"].update({"Grass": False, "FacingLeaf": False, "Billboard": False})
        params["scalars"].update({"SSS_Amount": 0.0, "SSS_BaseColor_Amount": 0.0, "Specular": 0.0, "Roughnes": 1.0,
                                  "WindPower": 0.0, "WindSpeed": 0.32})
        for k, v in DRY_TINTS.items():
            params["vectors"][k] = v
        params["source"] = f"{PACK_MAT_DIR}/{src_name}"
        if write_mi(f"{name}_Far", master, params):
            built_far += 1

    log(f"built near={built_near} far={built_far} errors={len(ERRORS)}")
    try:
        out = Path(__file__).resolve().parents[2] / "SourceArt" / "LightFoliage" / "light_foliage_build_report.json"
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
        log(f"report written: {out}")
    except Exception as exc:  # noqa: BLE001
        warn(f"report write failed: {exc}")


if __name__ == "__main__":
    main()
