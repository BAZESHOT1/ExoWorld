# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.9 (Agent VEH-MODELS) - import of the 16 detailed vehicle block meshes into /Game/Construction/Meshes (UE 5.9).

Run through Scripts/vehicles/run_import.ps1 (wraps Scripts/vegetation/run_ue_python.ps1 with lock retry):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\vehicles\\run_import.ps1

What it does (idempotent, safe to re-run, skips meshes whose source glTF sha1 did not change):
  * verifies the existing /Game/Construction/Materials/MI_Con_* instances used by the vehicle meshes (no new master
    material, no new MI, no textures: MetalPanel, MetalDark, MetalLight, MetalOrange, DeviceMetal, Rubber)
  * imports SourceArt/Vehicles/SM_Con_*.gltf -> /Game/Construction/Meshes/SM_Con_* (staging folder + rename, like the
    Stage 5 / 5.4 pipeline), assigns the MIs per material slot, enables Nanite only for the requested meshes (> 2000
    tris previews), writes one simple box collision element = mesh bounds, saves
  * reloads every saved package and runs a verification pass (bounds vs manifest, triangle count, Nanite data,
    slot -> MI mapping, collision box, pivot conventions: wheel/track parts centred with axle Y, cell meshes inside
    0..D / L x W x 100 cm with pivot at the cell min corner) -> Scripts/vehicles/import_report.json

Prerequisite: python Scripts/vehicles/gen_vehicle_assets.py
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
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "vehicles" / "import_vehicle_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_DIR = ROOT / "SourceArt" / "Vehicles"
MANIFEST_PATH = SRC_DIR / "manifest_vehicles.json"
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
REPORT = {"stage": "5.9", "assets": {}, "materials": {}, "verification": {}, "warnings": [], "errors": []}
VERIFY_TOL = 0.35


def log(msg: str) -> None:
    unreal.log(f"[Exo56] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[Exo56] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    REPORT["errors"].append(msg)
    unreal.log_error(f"[Exo56] {msg}")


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


def placeholders_ok(ar) -> bool:
    return True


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
        if path in REPORT["materials"]:
            continue
        mi = load_optional(path)
        if mi is None or not isinstance(mi, unreal.MaterialInstanceConstant):
            error(f"required existing material instance missing or wrong type: {path}")
            continue
        parent = mi.get_editor_property("parent")
        REPORT["materials"][path] = {
            "exists": True, "slot": slot, "type": "MaterialInstanceConstant",
            "parent": parent.get_name() if parent else None, "reused_existing": True,
        }
        log(f"material {path} <- parent {parent.get_name() if parent else None} (existing, reused)")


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
            pass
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
    staging = f"{dest_dir}/_staging_veh"
    if not src.is_file():
        raise RuntimeError(f"source mesh missing: {src}")
    EAL.make_directory(staging)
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
        "asset": name, "path": f"{CON_MESH}/{name}.{name}", "family": spec.get("family"), "kind": spec.get("kind"), "desc": spec.get("desc"),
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
    try:
        asset = EAL.load_asset(asset_path)
        if asset is None:
            return False
        pkg = asset.get_outermost()
        return bool(unreal.EditorLoadingAndSavingUtils.reload_packages([pkg], unreal.ReloadPackagesInteractionMode.ASSUME_POSITIVE))
    except Exception as exc:  # noqa: BLE001
        warn(f"reload_packages failed for {asset_path}: {exc}")
        return False


def kind_checks(ver: dict, spec: dict) -> None:
    """Pivot / placement convention checks derived from the Stage 5.6 vehicle contract."""
    chk = spec.get("checks") or {}
    kind = chk.get("kind")
    mn, mx, sz = ver["bounds_min_cm"], ver["bounds_max_cm"], ver["size_cm"]
    ctr = [(mn[i] + mx[i]) * 0.5 for i in range(3)]
    probs = ver["problems"]
    tol = VERIFY_TOL
    if kind in ("wheel_dynamic", "track_pad", "track_roller", "track_sprocket", "track_idler"):
        if max(abs(c) for c in ctr) > 0.12:
            probs.append(f"pivot: {kind} is not centred on the origin (centre {ctr})")
        if kind == "wheel_dynamic":
            dia = float(chk["diameter_cm"])
            wid = float(chk["width_cm"])
            if abs(sz[0] - dia) > tol or abs(sz[2] - dia) > tol:
                probs.append(f"wheel: size X/Z {sz[0]}/{sz[2]} != diameter {dia}")
            if abs(sz[1] - wid) > tol:
                probs.append(f"wheel: width {sz[1]} != {wid} (0.55*D)")
            if abs(sz[0] - sz[2]) > 0.12:
                probs.append(f"wheel: X/Z diameters differ ({sz[0]} vs {sz[2]})")
        elif kind == "track_pad":
            exp = chk.get("size_cm", [24.0, 100.0, 8.0])
            for i in range(3):
                if abs(sz[i] - exp[i]) > tol:
                    probs.append(f"trackpad: size {sz} != {exp}")
        else:
            r = float(chk["radius_cm"])
            w = float(chk["width_cm"])
            if abs(sz[0] - 2 * r) > tol or abs(sz[2] - 2 * r) > tol:
                probs.append(f"{kind}: size X/Z {sz[0]}/{sz[2]} != diameter {2 * r}")
            if abs(sz[1] - w) > tol:
                probs.append(f"{kind}: width {sz[1]} != {w}")
    elif kind == "wheel_suspension":
        D = float(chk.get("cell_cm", 100.0))
        if min(mn) < -tol or max(mx) > D + tol:
            probs.append(f"pivot/cell: suspension bounds {mn}..{mx} outside 0..{D} cell")
        if abs(mx[2] - D) > tol:
            probs.append(f"pivot/cell: suspension top face z {mx[2]} != {D}")
        if mn[2] < 0.0:
            probs.append(f"pivot/cell: suspension dips below the cell floor (min z {mn[2]})")
    elif kind in ("track_preview", "track_frame"):
        L, W, H = float(chk["L_cm"]), float(chk["W_cm"]), float(chk["H_cm"])
        if abs(mn[0]) > tol or abs(mn[1]) > tol or mn[2] < -tol or mx[0] > L + tol or mx[1] > W + tol or mx[2] > H + tol:
            probs.append(f"pivot/cell: track bounds {mn}..{mx} outside 0..{L}/{W}/{H} cell")
        if abs(mx[0] - L) > tol or abs(mx[1] - W) > tol or abs(mx[2] - H) > tol:
            probs.append(f"pivot/cell: track bounds do not span the full cell (max {mx} vs {[L, W, H]})")
        if kind == "track_preview" and (abs(mn[0]) > tol or abs(mn[1]) > tol or mn[2] > 0.30):
            probs.append(f"pivot/cell: track preview min corner {mn} != (0,0,~0)")
        if kind == "track_frame" and mn[2] < -0.05:
            probs.append(f"pivot/cell: track frame min z {mn[2]} below the cell")
    else:
        probs.append(f"unknown mesh kind in manifest: {kind}")


def verify_mesh(spec: dict) -> dict:
    name = spec["asset"]
    path = f"{CON_MESH}/{name}"
    ver = {"exists": False, "problems": [], "kind": spec.get("kind"), "cell_cm": spec.get("cell_cm")}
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
    ver["centre_cm"] = [round(0.5 * (mn[i] + mx[i]), 2) for i in range(3)]
    # manifest bounds comparison (source of truth = generator)
    exp = spec["bounds_cm"]
    dev = max(max(abs(mn[i] - exp["min"][i]), abs(mx[i] - exp["max"][i])) for i in range(3))
    ver["bounds_dev_cm"] = round(dev, 3)
    if dev > VERIFY_TOL:
        ver["problems"].append(f"bounds deviation {dev:.2f} cm vs manifest ({mn}..{mx} vs {exp['min']}..{exp['max']})")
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
        elif not asset_exists(m):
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
    # pivot / placement conventions
    kind_checks(ver, spec)
    # source-geometry guarantees recorded by the generator (degenerate / flipped tris, normals, clearances)
    chk = spec.get("checks") or {}
    for key in ("degenerate_tris", "flipped_tris", "bad_normals"):
        if int(chk.get(key, -1)) != 0:
            ver["problems"].append(f"source geometry: {key}={chk.get(key)} (must be 0)")
    if spec.get("kind") == "wheel_suspension" and int(chk.get("tire_intrusion_points", -1)) != 0:
        ver["problems"].append(f"source geometry: tire_intrusion_points={chk.get('tire_intrusion_points')} (must be 0)")
    if spec.get("kind") == "track_frame" and int(chk.get("belt_loop_points_inside", -1)) != 0:
        ver["problems"].append(f"source geometry: belt_loop_points_inside={chk.get('belt_loop_points_inside')} (must be 0)")
    ver["ok"] = ver["exists"] and not ver["problems"]
    return ver


def main():
    t0 = time.time()
    log("=== Stage 5.6 vehicle assets import start ===")
    prev = load_prev_report()
    prev_assets = (prev.get("assets") or {}) if isinstance(prev, dict) else {}
    specs = []
    try:
        EAL.make_directory(CON_MESH)
        manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
        specs = manifest["meshes"]
        all_slots = sorted({s for sp in specs for s in (sp.get("slots") or [])})
        check_materials(all_slots)
        for spec in specs:
            name = spec["asset"]
            src = SRC_DIR / spec["file"]
            sha = sha1_file(src)
            spec["_sha1"] = sha
            final_path = f"{CON_MESH}/{name}"
            t1 = time.time()
            try:
                if prev_assets.get(name, {}).get("source_sha1") == sha and asset_exists(final_path):
                    mesh = load_asset(final_path, unreal.StaticMesh)
                    info = finalize_mesh(spec, mesh)
                    info["reused_import"] = True
                else:
                    mesh = import_static_mesh(name, src, CON_MESH)
                    info = finalize_mesh(spec, mesh)
                    info["reused_import"] = False
                REPORT["assets"][name] = info
                log(f"mesh {name} {'(reused) ' if info['reused_import'] else '(imported) '}src_tris {info['source_tris']} "
                    f"nanite {info['nanite_requested']} nanite_mode {info['nanite_mode']} col {info['collision'].get('mode')} "
                    f"slots {len(info['slots'])} {[s['slot'] for s in info['slots']]} in {time.time() - t1:.1f}s")
            except Exception as exc:  # noqa: BLE001
                error(f"import {name} failed: {exc}\n{traceback.format_exc()}")
        try:
            if EAL.does_directory_exist(f"{CON_MESH}/_staging_veh"):
                EAL.delete_directory(f"{CON_MESH}/_staging_veh")
        except Exception:
            pass
        # verification pass on the persisted packages
        for spec in specs:
            name = spec["asset"]
            try:
                ver = verify_mesh(spec)
            except Exception as exc:  # noqa: BLE001
                ver = {"exists": False, "problems": [f"verification exception: {exc}"], "kind": spec.get("kind")}
            REPORT["verification"][name] = ver
            log(f"verification {name}: exists={ver.get('exists')} reloaded={ver.get('reloaded')} kind={ver.get('kind')} tris={ver.get('tris')} "
                f"bounds_min={ver.get('bounds_min_cm')} bounds_max={ver.get('bounds_max_cm')} nanite={ver.get('nanite_enabled')} "
                f"slots={len(ver.get('materials', []))} mats={[m.split('/')[-1] if m else None for m in ver.get('materials', [])]} "
                f"collision_boxes={ver.get('collision_boxes')} result={'OK' if ver.get('ok') else 'FAIL ' + str(ver.get('problems'))}")
            for p in ver["problems"]:
                error(f"verification {name}: {p}")
            if ver.get("exists") and name in REPORT["assets"]:
                info = REPORT["assets"][name]
                info["nanite_enabled"] = ver.get("nanite_enabled")
                info["nanite_valid_data"] = ver.get("nanite_valid_data")
                info["nanite_triangles"] = ver.get("nanite_tris")
                info["triangles_ue_fallback"] = ver.get("tris_fallback")
                info["triangles_ue_effective"] = ver.get("tris")
                info["verified_ok"] = ver.get("ok")
    except Exception as exc:  # noqa: BLE001
        error(f"import failed: {exc}\n{traceback.format_exc()}")

    REPORT["ok"] = len(ERRORS) == 0
    REPORT["seconds"] = round(time.time() - t0, 1)
    vers = REPORT["verification"]
    REPORT["summary"] = {
        "meshes_in_manifest": len(specs),
        "meshes_imported_or_reused": len(REPORT["assets"]),
        "meshes_imported_fresh": sum(1 for v in REPORT["assets"].values() if not v.get("reused_import")),
        "meshes_reused": sum(1 for v in REPORT["assets"].values() if v.get("reused_import")),
        "new_assets_created": [v["path"] for v in REPORT["assets"].values() if not v.get("reused_import")],
        "material_instances_reused": sum(1 for v in REPORT["materials"].values() if v.get("reused_existing")),
        "new_materials_created": 0,
        "nanite_on": sorted(k for k, v in REPORT["assets"].items() if v.get("nanite_enabled")),
        "source_tris_total": sum(int(v.get("source_tris") or 0) for v in REPORT["assets"].values()),
        "verified_ok": sum(1 for v in vers.values() if v.get("ok")),
        "verified_failed": sorted(k for k, v in vers.items() if not v.get("ok")),
        "errors": len(ERRORS),
        "warnings": len(REPORT["warnings"]),
    }
    try:
        REPORT_PATH.write_text(json.dumps(REPORT, indent=1), encoding="utf-8")
    except Exception as exc:  # noqa: BLE001
        unreal.log_warning(f"[Exo56] could not write report: {exc}")
    log(f"=== Stage 5.6 vehicle assets import done: {REPORT['summary']} in {REPORT['seconds']}s ===")
    if ERRORS:
        unreal.log_error(f"[Exo56] FINISHED WITH {len(ERRORS)} ERRORS")


if __name__ == "__main__":
    main()
