# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.9 (Agent VEH-MODELS) - independent verification of the 16 imported vehicle meshes (UE 5.9).

Run in a fresh headless editor commandlet (reads the persisted .uasset packages from disk):
    powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\vehicles\\verify_vehicle_assets.py -LogName stage59_vehicles_verify

Checks every mesh listed in SourceArt/Vehicles/manifest_vehicles.json against the generator manifest:
  * manifest geometry guarantees recorded by the generator (checked on the source triangles BEFORE import):
    0 degenerate triangles, 0 flipped faces (winding vs normal), 0 non-unit normals, 0 suspension points inside
    the rotating tire cylinder (except the concentric axle stub), 0 frame points inside the belt loop silhouette
  * asset exists at /Game/Construction/Meshes/<name>, is a StaticMesh, triangle count == source (fallback or Nanite),
    Nanite flag == requested, bounds == manifest bounds within 0.35 cm
  * every material slot maps to an existing /Game/Construction/Materials/MI_Con_* instance (exact expected MI per slot)
  * one box collision element matching the bounds, 0 convex elements
  * pivot / placement contract: wheel origin at wheel centre (axle Y, diameter D, width 0.55*D), track parts centred with
    axle Y (pad 24x100x8, roller r24, sprocket r34, idler r28, all width 100), wheelsusp inside 0..D with top face at z=D,
    trackframe / track preview spanning 0..L x 0..W x 100 with pivot at the cell min corner
Writes Scripts/vehicles/verify_report.json (ok, per-mesh results, problems, summary) and logs "[Exo56V] FINISHED WITH n ERRORS".
"""
from __future__ import annotations

import json
import time
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
CON_MAT = "/Game/Construction/Materials"
CON_MESH = "/Game/Construction/Meshes"
TOL = 0.35

try:
    SCRIPT_PATH = Path(__file__).resolve()
except Exception:
    SCRIPT_PATH = Path(unreal.Paths.project_dir()) / "Scripts" / "vehicles" / "verify_vehicle_assets.py"
ROOT = SCRIPT_PATH.parent.parent.parent
SRC_DIR = ROOT / "SourceArt" / "Vehicles"
MANIFEST_PATH = SRC_DIR / "manifest_vehicles.json"
REPORT_PATH = SCRIPT_PATH.parent / "verify_report.json"

SLOT_TO_MI = {
    "MetalPanel": "MI_Con_MetalPanel", "MetalOrange": "MI_Con_MetalOrange", "MetalDark": "MI_Con_MetalDark",
    "MetalLight": "MI_Con_MetalLight", "Copper": "MI_Con_Copper", "DeviceMetal": "MI_Con_DeviceMetal",
    "Rubber": "MI_Con_Rubber", "Concrete": "MI_Con_Concrete", "SolarCells": "MI_Con_SolarCells",
    "LED_Green": "MI_Con_LED_Green", "LED_Orange": "MI_Con_LED_Orange", "LED_Cyan": "MI_Con_LED_Cyan",
    "LED_Red": "MI_Con_LED_Red",
}


def log(msg: str) -> None:
    unreal.log(f"[Exo56V] {msg}")


def check_mesh(spec: dict) -> dict:
    name = spec["asset"]
    path = f"{CON_MESH}/{name}"
    out = {"asset": name, "kind": spec.get("kind"), "path": f"{path}.{name}", "problems": []}
    probs = out["problems"]
    if not EAL.does_asset_exist(path):
        probs.append("asset missing")
        out["ok"] = False
        return out
    mesh = EAL.load_asset(path)
    if not isinstance(mesh, unreal.StaticMesh):
        probs.append(f"not a StaticMesh ({type(mesh).__name__})")
        out["ok"] = False
        return out
    bb = mesh.get_bounding_box()
    mn = [float(bb.min.x), float(bb.min.y), float(bb.min.z)]
    mx = [float(bb.max.x), float(bb.max.y), float(bb.max.z)]
    sz = [mx[i] - mn[i] for i in range(3)]
    ctr = [0.5 * (mn[i] + mx[i]) for i in range(3)]
    out["bounds_min_cm"] = [round(v, 2) for v in mn]
    out["bounds_max_cm"] = [round(v, 2) for v in mx]
    out["size_cm"] = [round(v, 2) for v in sz]
    out["centre_cm"] = [round(v, 2) for v in ctr]
    exp = spec["bounds_cm"]
    dev = max(max(abs(mn[i] - exp["min"][i]), abs(mx[i] - exp["max"][i])) for i in range(3))
    out["bounds_dev_cm"] = round(dev, 3)
    if dev > TOL:
        probs.append(f"bounds deviation {dev:.2f} cm vs manifest")
    # triangles / nanite
    ns = mesh.get_editor_property("nanite_settings")
    out["nanite_enabled"] = bool(ns.enabled)
    out["tris_fallback"] = int(mesh.get_num_triangles(0))
    if out["nanite_enabled"]:
        out["nanite_tris"] = int(mesh.get_num_nanite_triangles())
        out["nanite_valid_data"] = bool(mesh.has_valid_nanite_data())
    out["tris"] = out.get("nanite_tris", out["tris_fallback"])
    out["source_tris"] = int(spec["triangles"])
    if out["tris"] != out["source_tris"]:
        probs.append(f"triangle count {out['tris']} != source {out['source_tris']}")
    if out["nanite_enabled"] != bool(spec["nanite_requested"]):
        probs.append(f"nanite {out['nanite_enabled']} != requested {spec['nanite_requested']}")
    if out["nanite_enabled"] and not out.get("nanite_valid_data"):
        probs.append("nanite data invalid")
    # material slots -> existing MI_Con_*
    smats = list(mesh.static_materials or [])
    exp_slots = spec.get("slots") or []
    mats = []
    for i, sm in enumerate(smats):
        mo = mesh.get_material(i)
        mp = mo.get_path_name().split(".")[0] if mo else None
        mats.append(mp)
        if not mp:
            probs.append(f"slot {i} has no material")
            continue
        if not mp.startswith(f"{CON_MAT}/MI_Con_"):
            probs.append(f"slot {i} material {mp} is not an existing MI_Con_*")
        elif not EAL.does_asset_exist(mp):
            probs.append(f"slot {i} material asset missing: {mp}")
        if i < len(exp_slots):
            want = f"{CON_MAT}/{SLOT_TO_MI.get(exp_slots[i], '???')}"
            if mp != want:
                probs.append(f"slot {i} material {mp} != expected {want}")
    out["materials"] = mats
    out["slot_names"] = [str(getattr(sm, "material_slot_name", "") or "") for sm in smats]
    if len(smats) != len(exp_slots):
        probs.append(f"slot count {len(smats)} != manifest {len(exp_slots)}")
    # collision
    bs = mesh.get_editor_property("body_setup")
    agg = bs.get_editor_property("agg_geom")
    boxes = list(agg.get_editor_property("box_elems") or [])
    convex = list(agg.get_editor_property("convex_elems") or [])
    out["collision_boxes"] = len(boxes)
    out["collision_convex"] = len(convex)
    if spec.get("collision") == "box":
        if len(boxes) != 1 or len(convex) != 0:
            probs.append(f"expected 1 box collision element and 0 convex, got boxes={len(boxes)} convex={len(convex)}")
        else:
            b = boxes[0]
            bsz = [float(b.get_editor_property("x")), float(b.get_editor_property("y")), float(b.get_editor_property("z"))]
            out["collision_box_cm"] = [round(v, 2) for v in bsz]
            if max(abs(bsz[k] - sz[k]) for k in range(3)) > 0.5:
                probs.append(f"collision box {out['collision_box_cm']} != bounds {out['size_cm']}")
    # pivot / placement contract
    chk = spec.get("checks") or {}
    kind = chk.get("kind")
    if kind in ("wheel_dynamic", "track_pad", "track_roller", "track_sprocket", "track_idler"):
        out["pivot"] = "origin at mesh centre, axle Y"
        if max(abs(c) for c in ctr) > 0.12:
            probs.append(f"pivot: not centred on the origin (centre {[round(c, 2) for c in ctr]})")
        if kind == "wheel_dynamic":
            dia, wid = float(chk["diameter_cm"]), float(chk["width_cm"])
            if abs(sz[0] - dia) > TOL or abs(sz[2] - dia) > TOL:
                probs.append(f"wheel diameter {sz[0]:.2f}/{sz[2]:.2f} != {dia}")
            if abs(sz[1] - wid) > TOL:
                probs.append(f"wheel width {sz[1]:.2f} != {wid} (0.55*D)")
            out["diameter_cm"] = [round(sz[0], 2), round(sz[2], 2)]
            out["width_cm"] = round(sz[1], 2)
        elif kind == "track_pad":
            e = chk.get("size_cm", [24.0, 100.0, 8.0])
            if max(abs(sz[i] - e[i]) for i in range(3)) > TOL:
                probs.append(f"trackpad size {out['size_cm']} != {e}")
        else:
            r, w = float(chk["radius_cm"]), float(chk["width_cm"])
            if abs(sz[0] - 2 * r) > TOL or abs(sz[2] - 2 * r) > TOL:
                probs.append(f"{kind} diameter {sz[0]:.2f}/{sz[2]:.2f} != {2 * r}")
            if abs(sz[1] - w) > TOL:
                probs.append(f"{kind} width {sz[1]:.2f} != {w}")
            out["radius_cm"] = round(0.5 * (sz[0] + sz[2]) * 0.5, 2)
    elif kind == "wheel_suspension":
        D = float(chk.get("cell_cm", 100.0))
        out["pivot"] = "cell min corner (0,0,0), geometry 0..D cm"
        if min(mn) < -TOL or max(mx) > D + TOL:
            probs.append(f"suspension bounds {[round(v, 2) for v in mn]}..{[round(v, 2) for v in mx]} outside 0..{D}")
        if abs(mx[2] - D) > TOL:
            probs.append(f"suspension top mounting face z {mx[2]:.2f} != {D}")
        if mn[2] < 0.0:
            probs.append(f"suspension min z {mn[2]:.2f} below the cell floor")
    elif kind in ("track_preview", "track_frame"):
        L, W, H = float(chk["L_cm"]), float(chk["W_cm"]), float(chk["H_cm"])
        out["pivot"] = "cell min corner (0,0,0), geometry L x W x 100 cm"
        if abs(mn[0]) > TOL or abs(mn[1]) > TOL or mn[2] < -TOL or mx[0] > L + TOL or mx[1] > W + TOL or mx[2] > H + TOL:
            probs.append(f"track bounds {[round(v, 2) for v in mn]}..{[round(v, 2) for v in mx]} outside 0..{L}/{W}/{H}")
        if abs(mx[0] - L) > TOL or abs(mx[1] - W) > TOL or abs(mx[2] - H) > TOL:
            probs.append(f"track bounds do not span the full cell: max {[round(v, 2) for v in mx]} vs {[L, W, H]}")
        if kind == "track_preview" and (abs(mn[0]) > TOL or abs(mn[1]) > TOL or mn[2] < -TOL or mn[2] > 0.30):
            probs.append(f"track preview min corner {[round(v, 2) for v in mn]} != (0,0,~0)")
    else:
        probs.append(f"unknown mesh kind in manifest: {kind}")
    # ---- manifest geometry guarantees (validated on the source triangles by gen_vehicle_assets.py)
    for key in ("degenerate_tris", "flipped_tris", "bad_normals"):
        if key not in chk:
            probs.append(f"manifest checks missing '{key}'")
        elif int(chk[key]) != 0:
            probs.append(f"source geometry: {key}={chk[key]} (must be 0)")
    if kind == "wheel_suspension" and int(chk.get("tire_intrusion_points", -1)) != 0:
        probs.append(f"source geometry: tire_intrusion_points={chk.get('tire_intrusion_points')} (must be 0)")
    if kind == "track_frame" and int(chk.get("belt_loop_points_inside", -1)) != 0:
        probs.append(f"source geometry: belt_loop_points_inside={chk.get('belt_loop_points_inside')} (must be 0)")
    out["geometry_guarantees"] = {
        "degenerate_tris": chk.get("degenerate_tris"), "flipped_tris": chk.get("flipped_tris"),
        "bad_normals": chk.get("bad_normals"), "tire_intrusion_points": chk.get("tire_intrusion_points"),
        "belt_loop_points_inside": chk.get("belt_loop_points_inside"),
    }
    out["ok"] = not probs
    return out


def main():
    t0 = time.time()
    report = {"stage": "5.9", "meshes": {}, "problems": [], "errors": []}
    try:
        manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
        specs = manifest["meshes"]
        log(f"verifying {len(specs)} vehicle meshes against {MANIFEST_PATH.name}")
        for spec in specs:
            name = spec["asset"]
            try:
                res = check_mesh(spec)
            except Exception as exc:  # noqa: BLE001
                res = {"asset": name, "ok": False, "problems": [f"exception: {exc}\n{traceback.format_exc()}"]}
            report["meshes"][name] = res
            log(f"{name}: ok={res.get('ok')} tris={res.get('tris')} bounds {res.get('bounds_min_cm')}..{res.get('bounds_max_cm')} "
                f"nanite={res.get('nanite_enabled')} mats={[m.split('/')[-1] if m else None for m in res.get('materials', [])]} "
                f"boxes={res.get('collision_boxes')} problems={res.get('problems')}")
            for p in res.get("problems", []):
                report["problems"].append(f"{name}: {p}")
                report["errors"].append(f"{name}: {p}")
    except Exception as exc:  # noqa: BLE001
        report["errors"].append(f"verify failed: {exc}\n{traceback.format_exc()}")
    meshes = report["meshes"]
    report["ok"] = len(report["errors"]) == 0 and len(meshes) > 0 and all(v.get("ok") for v in meshes.values())
    report["seconds"] = round(time.time() - t0, 1)
    report["summary"] = {
        "meshes_checked": len(meshes),
        "meshes_ok": sum(1 for v in meshes.values() if v.get("ok")),
        "meshes_failed": sorted(k for k, v in meshes.items() if not v.get("ok")),
        "tris_total": sum(int(v.get("tris") or 0) for v in meshes.values()),
        "nanite_meshes": sorted(k for k, v in meshes.items() if v.get("nanite_enabled")),
        "errors": len(report["errors"]),
    }
    REPORT_PATH.write_text(json.dumps(report, indent=1), encoding="utf-8")
    log(f"summary: {report['summary']} in {report['seconds']}s -> {REPORT_PATH}")
    if report["errors"]:
        unreal.log_error(f"[Exo56V] FINISHED WITH {len(report['errors'])} ERRORS")
    else:
        log("[Exo56V] ALL VEHICLE MESHES VERIFIED OK")


if __name__ == "__main__":
    main()
