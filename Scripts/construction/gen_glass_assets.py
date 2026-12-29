#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 (Agent GLASS-SILICON) - procedural glass block + glass wall meshes (glTF 2.0).

Reuses the Stage 5 construction primitives (gen_construction_assets.py) so authoring space, pivots, UVs and the
glTF export convention stay identical:
    authoring cm, +X forward / +Y right / +Z up, pivot (0,0,0) = min corner of the 1 m cell box.
Writes into SourceArt/Construction/Generated/:
    SM_Con_glass_block.gltf   1x1x1 m glass cube (slot "Glass") with a slim 12-beam steel frame (slot "MetalDark")
    SM_Con_glass_wall.gltf    18 cm glass wall slab Y 41..59 (slot "Glass") + perimeter steel frame + mullion (slot "MetalDark")
    manifest_glass.json       import manifest read by Scripts/construction/import_glass_assets.py
The shared manifest_generated.json of gen_construction_assets.py is NOT touched.

Usage: python Scripts/construction/gen_glass_assets.py
"""
from __future__ import annotations

import json
import sys
import time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import gen_construction_assets as G  # noqa: E402

ROOT = SCRIPT_DIR.parent.parent
OUT_DIR = ROOT / "SourceArt" / "Construction" / "Generated"

GLASS = "Glass"
MDARK = G.MDARK

# preview colours for the glTF materials (the real look comes from M_Con_Glass / MI_Con_MetalDark in UE)
G.SLOT_PREVIEW[GLASS] = ((0.45, 0.78, 0.80), 0.0, 0.06)


def mesh_glass_block(B):
    """1x1x1 m glass cube: bevelled translucent pane inside a slim 4.8 cm steel edge frame."""
    G.abox(B, GLASS, 1.2, 98.8, 1.2, 98.8, 1.2, 98.8, bevel=1.0)
    f = 4.8
    # 4 beams along X
    for y0, y1 in ((0.0, f), (100.0 - f, 100.0)):
        for z0, z1 in ((0.0, f), (100.0 - f, 100.0)):
            G.abox(B, MDARK, 0.0, 100.0, y0, y1, z0, z1, bevel=0.6)
    # 4 beams along Y
    for x0, x1 in ((0.0, f), (100.0 - f, 100.0)):
        for z0, z1 in ((0.0, f), (100.0 - f, 100.0)):
            G.abox(B, MDARK, x0, x1, 0.0, 100.0, z0, z1, bevel=0.6)
    # 4 beams along Z
    for x0, x1 in ((0.0, f), (100.0 - f, 100.0)):
        for y0, y1 in ((0.0, f), (100.0 - f, 100.0)):
            G.abox(B, MDARK, x0, x1, y0, y1, 0.0, 100.0, bevel=0.6)


def mesh_glass_wall(B):
    """18 cm glass wall slab (Y 41..59) in a steel perimeter frame with a central mullion."""
    G.abox(B, GLASS, 1.2, 98.8, 41.6, 58.4, 1.2, 98.8, bevel=0.8)
    f = 4.8
    G.abox(B, MDARK, 0.0, 100.0, 41.0, 59.0, 0.0, f, bevel=0.6)            # bottom rail
    G.abox(B, MDARK, 0.0, 100.0, 41.0, 59.0, 100.0 - f, 100.0, bevel=0.6)  # top rail
    G.abox(B, MDARK, 0.0, f, 41.0, 59.0, 0.0, 100.0, bevel=0.6)            # left post
    G.abox(B, MDARK, 100.0 - f, 100.0, 41.0, 59.0, 0.0, 100.0, bevel=0.6)  # right post
    G.abox(B, MDARK, 48.0, 52.0, 42.0, 58.0, f, 100.0 - f, bevel=0.5)      # central mullion


GLASS_MESHES = [
    ("SM_Con_glass_block", mesh_glass_block, (100.0, 100.0, 100.0), "construction",
     [0.0, 100.0, 0.0, 100.0, 0.0, 100.0], "translucent glass cube with slim steel frame"),
    ("SM_Con_glass_wall", mesh_glass_wall, (100.0, 18.0, 100.0), "construction",
     [0.0, 100.0, 41.0, 59.0, 0.0, 100.0], "18 cm glass wall slab with steel frame and mullion"),
]


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {
        "generator": "gen_glass_assets.py",
        "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up); pivot at cell min corner",
        "meshes": [],
    }
    problems = []
    for name, fn, size, scale_mode, fp, desc in GLASS_MESHES:
        B = G.Builder(name)
        fn(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = B.bounds()
        tol = 0.06
        for ax, axn in ((0, "x"), (1, "y"), (2, "z")):
            lo_e, hi_e = fp[ax * 2], fp[ax * 2 + 1]
            if mn[ax] < lo_e - tol or mx[ax] > hi_e + tol:
                problems.append(f"{name}: {axn} exceeds box [{mn[ax]:.2f},{mx[ax]:.2f}] vs [{lo_e},{hi_e}]")
            if mn[ax] > lo_e + 0.05:
                problems.append(f"{name}: min {axn} not at pivot {mn[ax]:.3f} vs {lo_e}")
            if abs(mx[ax] - hi_e) > 0.05:
                problems.append(f"{name}: max {axn} {mx[ax]:.3f} != {hi_e}")
        slots = [s for s, *_ in arrs]
        doc, stats = G.build_gltf(name, arrs, extras={"family": "glass", "size_cm": list(size), "scale_mode": scale_mode})
        path = OUT_DIR / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = G.validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        if chk["tris"] != tris:
            problems.append(f"{name}: tri mismatch {chk['tris']} != {tris}")
        manifest["meshes"].append({
            "asset": name, "file": f"{name}.gltf", "family": "glass", "desc": desc,
            "size_cm": list(size), "scale_mode": scale_mode, "collision": "box",
            "nanite_requested": False,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 3) for v in mn], "max": [round(float(v), 3) for v in mx]},
        })
        print(f"[glass] {name:<20} tris {tris:>5} slots {slots} bounds ({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f})")
    (OUT_DIR / "manifest_glass.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[glass] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s -> {OUT_DIR}")
    if problems:
        print("[glass] WARNINGS:")
        for p in problems:
            print("   -", p)
        sys.exit(2)
    print("[glass] bounds/pivot checks OK")


if __name__ == "__main__":
    main()
