# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.4 (Agent ASSETS) - import of SM_Con_pilot_seat into /Game/Construction/Meshes (UE 5.9).

Run through Scripts/stage54/run_import.ps1 (wraps Scripts/vegetation/run_ue_python.ps1 with lock retry):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\stage54\\run_import.ps1

What it does (idempotent, safe to re-run):
  * verifies the existing /Game/Construction/Materials/MI_Con_* material instances used by the pilot seat
    (no new master material, no new MI, no textures: MetalDark, MetalLight, MetalOrange, DeviceMetal, Rubber,
    Copper, LED_Cyan, LED_Orange, LED_Green -> all reused 1:1; LED_Cyan/LED_Orange are the same emissive HDR MIs
    that SM_Con_base_panel / SM_Con_assembler_advanced use for their screens / glow strips)
  * imports SourceArt/Stage54/SM_Con_pilot_seat.gltf -> /Game/Construction/Meshes/SM_Con_pilot_seat
    (staging folder + rename, like the Stage 5 / 5.2 pipeline), assigns the MIs per material slot, enables Nanite
    (> 2000 tris), writes one simple box collision element = mesh bounds, saves
  * reloads the saved package and runs a verification pass (bounds vs manifest, triangle count, Nanite data,
    slot -> MI mapping, collision box, 0..100 cm cell) -> Scripts/stage54/import_report.json

Prerequisite: python Scripts/stage54/gen_pilot_seat.py
"""
from __future__ import annotations

import hashlib
import json
import time
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()

CON_DIR = "/Game/Construction"
CON_MAT = f"{CON_DIR}/Materials"
CON_MESH = f"{CON_DIR}/Meshes"

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "stage54" / "import_stage54_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_DIR = ROOT / "SourceArt" / "Stage54"
MANIFEST_PATH = SRC_DIR / "manifest_pilot_seat.json"
REPORT_PATH = SCRIPT_PATH.parent / "import_report.json"

# glTF material slot -> existing material instance (1:1, nothing new is created for materials)
SLOT_TO_MI = {
    "MetalPanel": "MI_Con_MetalPanel", "MetalOrange": "MI_Con_MetalOrange", "MetalDark": "MI_Con_MetalDark",
    "MetalLight": "MI_Con_MetalLight", "Copper": "MI_Con_Copper", "DeviceMetal": "MI_Con_DeviceMetal",
    "Rubber": "MI_Con_Rubber", "Concrete": "MI_Con_Concrete", "SolarCells": "MI_Con_SolarCells",
    "LED_Green": "MI_Con_LED_Green", "LED_Orange": "MI_Con_LED_Orange", "LED_Cyan": "MI_Con_LED_Cyan",
    "LED_Red": "MI_Con_LED_Red",
}

ERRORS: list = []
REPORT = {"assets": {}, "materials": {}, "mesh": {}, "verification": {}, "warnings": [], "errors": []}


def log(msg: str) -> None:
    unreal.log(f"[Exo54] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[Exo54] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[Exo54] {msg}")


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
# 1. existing materials (read-only check)
# ===========================================================================

def check_materials(slots: list) -> None:
    for slot in slots:
        mi_name = SLOT_TO_MI.get(slot)
        if not mi_name:
            error(f"slot '{slot}' has no existing MI_Con_* mapping")
            continue
        path = f"{CON_MAT}/{mi_name}"
        mi = load_optional(path)
        if mi is None or not isinstance(mi, unreal.MaterialInstanceConstant):
            error(f"required existing material instance missing or wrong type: {path}")
            continue
        parent = mi.get_editor_property("parent")
        REPORT["materials"][path] = {
            "exists": True, "slot": slot, "type": "MaterialInstanceConstant",
            "parent": parent.get_name() if parent else None,
            "emissive": [round(float(v), 3) for v in (
                (lambda c: (c.r, c.g, c.b))(unreal.MaterialEditingLibrary.get_material_instance_vector_parameter_value(mi, "EmissiveColor"))
                if parent and parent.get_name() != "M_Con_Stone" else (0.0, 0.0, 0.0))],
            "reused_existing": True,
        }
        log(f"material {path} <- parent {REPORT['materials'][path]['parent']} (existing, reused)")


# ===========================================================================
# 2. static mesh import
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


def slot_to_mi_path(slot_name: str, spec_slots: list, index: int):
    n = (slot_name or "").strip()
    for cand in (n, n.split(":")[0], n.split(".")[0]):
        if cand in SLOT_TO_MI:
            return f"{CON_MAT}/{SLOT_TO_MI[cand]}"
        for pref in ("MI_Con_", "MI_"):
            if cand.startswith(pref) and ("MI_Con_" + cand[len(pref):]) in SLOT_TO_MI.values():
                return f"{CON_MAT}/MI_Con_{cand[len(pref):]}"
    if index < len(spec_slots) and spec_slots[index] in SLOT_TO_MI:
        warn(f"slot '{slot_name}' matched by order -> {spec_slots[index]}")
        return f"{CON_MAT}/{SLOT_TO_MI[spec_slots[index]]}"
    return None


def finalize_mesh(spec: dict, mesh) -> dict:
    name = spec["asset"]
    slots_out = []
    mats = list(mesh.static_materials or [])
    expected_slots = spec.get("slots") or []
    if len(mats) != len(expected_slots):
        warn(f"{name}: mesh has {len(mats)} material slots, manifest expects {len(expected_slots)}")
    for i, sm in enumerate(mats):
        slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or "")
        mi_path = slot_to_mi_path(slot_name, expected_slots, i)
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
    col.update(read_collision_info(mesh))
    bb = mesh.get_bounding_box()
    info = {
        "asset": name, "path": f"{CON_MESH}/{name}.{name}", "family": spec.get("family"), "desc": spec.get("desc"),
        "cell_cm": spec.get("cell_cm"), "source_tris": spec.get("triangles"), "tris_by_slot": spec.get("triangles_by_slot"),
        "bounds_cm": {
            "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
            "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
            "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
        },
        "manifest_bounds_cm": spec.get("bounds_cm"), "checks": spec.get("checks"),
        "slots": slots_out, "slot_count": len(mats),
        "nanite_requested": want_nanite, "nanite_was_enabled": nan["before"], "nanite_mode": nan["mode"],
        "collision": col, "source_sha1": spec.get("_sha1"),
    }
    try:
        info["lods"] = int(mesh.get_num_lods())
        info["sections"] = int(mesh.get_num_sections(0))
        info["nanite_enabled"] = bool(mesh.get_editor_property("nanite_settings").enabled)
    except Exception:
        pass
    return info


def reload_package_of(asset_path: str) -> bool:
    """Reload the saved package from disk so verification reads the persisted asset (freshly imported
    non-Nanite meshes can report pre-build triangle counts before reload)."""
    try:
        asset = EAL.load_asset(asset_path)
        if asset is None:
            return False
        pkg = asset.get_outermost()
        return bool(unreal.EditorLoadingAndSavingUtils.reload_packages([pkg], unreal.ReloadPackagesInteractionMode.ASSUME_POSITIVE))
    except Exception as exc:  # noqa: BLE001
        warn(f"reload_packages failed for {asset_path}: {exc}")
        return False


def verify_mesh(spec: dict) -> dict:
    name = spec["asset"]
    path = f"{CON_MESH}/{name}"
    ver = {"exists": False, "problems": [], "cell_cm": spec.get("cell_cm")}
    if not asset_exists(path):
        ver["problems"].append("asset missing")
        return ver
    ver["reloaded"] = reload_package_of(path)
    mesh = load_asset(path, unreal.StaticMesh)
    ver["exists"] = True
    bb = mesh.get_bounding_box()
    mn = [float(bb.min.x), float(bb.min.y), float(bb.min.z)]
    mx = [float(bb.max.x), float(bb.max.y), float(bb.max.z)]
    sz = [mx[i] - mn[i] for i in range(3)]
    ver["bounds_min_cm"] = [round(v, 2) for v in mn]
    ver["bounds_max_cm"] = [round(v, 2) for v in mx]
    ver["size_cm"] = [round(v, 2) for v in sz]
    cell = spec.get("cell_cm") or [100, 100, 100]
    tol = 0.35
    if min(mn) < -tol or mx[0] > cell[0] + tol or mx[1] > cell[1] + tol or mx[2] > cell[2] + tol:
        ver["problems"].append(f"bounds outside cell 0..{cell}: {ver['bounds_min_cm']}..{ver['bounds_max_cm']}")
    if abs(mn[2]) > 0.1:
        ver["problems"].append(f"mesh does not stand on z=0 (min z {mn[2]:.2f})")
    # manifest comparison
    exp = spec["bounds_cm"]
    dev = max(max(abs(mn[i] - exp["min"][i]), abs(mx[i] - exp["max"][i])) for i in range(3))
    ver["bounds_dev_cm"] = round(dev, 3)
    if dev > 0.35:
        ver["problems"].append(f"bounds deviation {dev:.2f} cm vs manifest")
    # triangles / nanite
    ns = mesh.get_editor_property("nanite_settings")
    ver["nanite_enabled"] = bool(ns.enabled)
    ver["tris_fallback"] = int(mesh.get_num_triangles(0))
    if ver["nanite_enabled"]:
        ver["nanite_tris"] = int(mesh.get_num_nanite_triangles())
        ver["nanite_valid_data"] = bool(mesh.has_valid_nanite_data())
    eff = ver.get("nanite_tris", ver["tris_fallback"])
    ver["tris"] = eff
    ver["source_tris"] = int(spec["triangles"])
    if eff != ver["source_tris"]:
        ver["problems"].append(f"triangle count {eff} != source {ver['source_tris']}")
    if ver["nanite_enabled"] != bool(spec["nanite_requested"]):
        ver["problems"].append(f"nanite {ver['nanite_enabled']} != requested {spec['nanite_requested']}")
    if ver["nanite_enabled"] and not ver.get("nanite_valid_data"):
        ver["problems"].append("nanite data invalid")
    # material slots -> existing MI_Con_*
    n_slots = len(list(mesh.static_materials or []))
    mats = []
    slot_names = []
    for i in range(n_slots):
        mo = mesh.get_material(i)
        mats.append(mo.get_path_name().split(".")[0] if mo else None)
        sm = list(mesh.static_materials)[i]
        slot_names.append(str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", "") or ""))
    ver["materials"] = mats
    ver["slot_names"] = slot_names
    exp_slots = spec.get("slots") or []
    if n_slots != len(exp_slots):
        ver["problems"].append(f"slot count {n_slots} != manifest {len(exp_slots)}")
    for i, m in enumerate(mats):
        if not m:
            ver["problems"].append(f"slot {i} has no material")
            continue
        if not m.startswith(f"{CON_MAT}/MI_Con_"):
            ver["problems"].append(f"slot {i} material {m} is not an existing MI_Con_*")
        if not asset_exists(m):
            ver["problems"].append(f"slot {i} material asset missing: {m}")
        if i < len(exp_slots):
            want = f"{CON_MAT}/{SLOT_TO_MI.get(exp_slots[i], '???')}"
            if m != want:
                ver["problems"].append(f"slot {i} material {m} != expected {want}")
    # collision
    bs = mesh.get_editor_property("body_setup")
    agg = bs.get_editor_property("agg_geom")
    boxes = list(agg.get_editor_property("box_elems") or [])
    ver["collision_boxes"] = len(boxes)
    ver["collision_convex"] = len(list(agg.get_editor_property("convex_elems") or []))
    ver["collision_flag"] = str(bs.get_editor_property("collision_trace_flag"))
    if spec.get("collision") == "box":
        if len(boxes) != 1 or ver["collision_convex"] != 0:
            ver["problems"].append(f"expected 1 box collision element and 0 convex, got boxes={len(boxes)} convex={ver['collision_convex']}")
        else:
            b = boxes[0]
            bsz = [float(b.get_editor_property("x")), float(b.get_editor_property("y")), float(b.get_editor_property("z"))]
            ver["collision_box_cm"] = [round(v, 2) for v in bsz]
            if max(abs(bsz[k] - sz[k]) for k in range(3)) > 0.5:
                ver["problems"].append(f"collision box {ver['collision_box_cm']} != bounds {ver['size_cm']}")
    ver["ok"] = ver["exists"] and not ver["problems"]
    return ver


def main():
    t0 = time.time()
    log("=== Stage 5.4 pilot seat import start ===")
    prev = load_prev_report()
    prev_mesh = (prev.get("mesh") or {}) if isinstance(prev, dict) else {}
    try:
        EAL.make_directory(CON_MESH)
        manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
        spec = manifest["meshes"][0]
        src = SRC_DIR / spec["file"]
        sha = sha1_file(src)
        spec["_sha1"] = sha
        check_materials(spec["slots"])
        final_path = f"{CON_MESH}/{spec['asset']}"
        t1 = time.time()
        if prev_mesh.get("source_sha1") == sha and asset_exists(final_path):
            mesh = load_asset(final_path, unreal.StaticMesh)
            info = finalize_mesh(spec, mesh)
            info["reused_import"] = True
        else:
            mesh = import_static_mesh(spec["asset"], src, CON_MESH)
            info = finalize_mesh(spec, mesh)
            info["reused_import"] = False
        try:
            if EAL.does_directory_exist(f"{CON_MESH}/_staging"):
                EAL.delete_directory(f"{CON_MESH}/_staging")
        except Exception:
            pass
        REPORT["mesh"] = info
        log(f"mesh {spec['asset']} {'(reused) ' if info['reused_import'] else '(imported) '}src_tris {info['source_tris']} "
            f"nanite {info['nanite_requested']} nanite_mode {info['nanite_mode']} col {info['collision'].get('mode')} "
            f"slots {len(info['slots'])} {[s['slot'] for s in info['slots']]} in {time.time() - t1:.1f}s")
        # verification pass on the persisted package
        ver = verify_mesh(spec)
        ver["reloaded"] = ver.get("reloaded", False)
        # second read-back after reload for the report fields
        if ver["exists"]:
            mesh2 = load_asset(final_path, unreal.StaticMesh)
            info["nanite_enabled"] = bool(mesh2.get_editor_property("nanite_settings").enabled)
            if info["nanite_enabled"]:
                info["nanite_valid_data"] = bool(mesh2.has_valid_nanite_data())
                info["nanite_triangles"] = int(mesh2.get_num_nanite_triangles())
            info["triangles_ue_fallback"] = int(mesh2.get_num_triangles(0))
            info["triangles_ue_effective"] = info.get("nanite_triangles", info["triangles_ue_fallback"])
            info["collision"].update(read_collision_info(mesh2))
            bb = mesh2.get_bounding_box()
            info["bounds_cm"] = {
                "min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
                "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
                "size": [round(float(bb.max.x - bb.min.x), 2), round(float(bb.max.y - bb.min.y), 2), round(float(bb.max.z - bb.min.z), 2)],
            }
        REPORT["verification"] = ver
        log(f"verification {spec['asset']}: exists={ver.get('exists')} reloaded={ver.get('reloaded')} tris={ver.get('tris')} "
            f"bounds_min={ver.get('bounds_min_cm')} size={ver.get('size_cm')} nanite={ver.get('nanite_enabled')} "
            f"slots={len(ver.get('materials', []))} mats={[m.split('/')[-1] if m else None for m in ver.get('materials', [])]} "
            f"collision_boxes={ver.get('collision_boxes')} box_cm={ver.get('collision_box_cm')} result={'OK' if ver.get('ok') else 'FAIL ' + str(ver.get('problems'))}")
        for p in ver["problems"]:
            error(f"verification {spec['asset']}: {p}")
    except Exception as exc:  # noqa: BLE001
        error(f"import failed: {exc}\n{traceback.format_exc()}")

    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    REPORT["summary"] = {
        "meshes_imported_or_reused": 1 if REPORT.get("mesh") else 0,
        "mesh_reused_import": bool((REPORT.get("mesh") or {}).get("reused_import")),
        "new_assets_created": [REPORT["mesh"]["path"]] if REPORT.get("mesh") and not REPORT["mesh"].get("reused_import") else [],
        "material_instances_reused": sum(1 for v in REPORT["materials"].values() if v.get("reused_existing")),
        "new_materials_created": 0,
        "nanite_on": bool((REPORT.get("mesh") or {}).get("nanite_enabled")),
        "source_tris": (REPORT.get("mesh") or {}).get("source_tris"),
        "verified_ok": bool((REPORT.get("verification") or {}).get("ok")),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        unreal.log_warning(f"[Exo54] could not write report: {exc}")
    log(f"=== Stage 5.4 pilot seat import done: {REPORT['summary']} in {REPORT['seconds']}s ===")
    if ERRORS:
        unreal.log_error(f"[Exo54] FINISHED WITH {len(ERRORS)} ERRORS")


if __name__ == "__main__":
    main()
