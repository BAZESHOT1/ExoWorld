#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 (Agent LIGHTS) - procedural light block / glow / flashlight meshes (glTF 2.0).

Reuses the Stage 5 construction primitives (gen_construction_assets.py) so authoring space, pivots, UVs and the
glTF export convention stay identical:
    authoring cm, +X forward / +Y right / +Z up, block meshes pivot (0,0,0) = min corner of the 1 m cell box.
Writes into SourceArt/Construction/Generated/:
    SM_Con_lamp.gltf       1 m ceiling luminaire (top tray + trim frame + caged warm diffuser slot "LampGlow")
    SM_Con_spotlight.gltf  1 m floodlight on a yoke bracket, lens slot "SpotGlow" facing +X
    SM_Con_light_glow.gltf unit glow sphere (r = 50 cm, pivot at centre, slot "LampGlow") used by the light pool overlay
    SM_Con_flashlight.gltf handheld flashlight viewmodel (~24 cm along +X, centred at the origin, lens slot "LampGlow")
    manifest_light.json    import manifest read by Scripts/construction/import_light_assets.py
The shared manifest_generated.json / manifest_glass.json are NOT touched.

Usage: python Scripts/construction/gen_light_assets.py
"""
from __future__ import annotations

import json
import math
import sys
import time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import gen_construction_assets as G  # noqa: E402

ROOT = SCRIPT_DIR.parent.parent
OUT_DIR = ROOT / "SourceArt" / "Construction" / "Generated"

LAMPGLOW = "LampGlow"
SPOTGLOW = "SpotGlow"

# preview colours for the glTF materials (the real look comes from MI_Con_LampGlow / MI_Con_SpotGlow -> M_Con_LightEmissive)
G.SLOT_PREVIEW[LAMPGLOW] = ((1.0, 0.80, 0.52), 0.0, 0.30)
G.SLOT_PREVIEW[SPOTGLOW] = ((1.0, 0.96, 0.88), 0.0, 0.30)


def mesh_lamp(B):
    """1 m ceiling luminaire in the top of its cell: backplate, steel tray, trim frame, warm diffuser and cage ribs."""
    # ceiling backplate (bolted to the ceiling slab of the cell top)
    G.abox(B, G.MDARK, 6.0, 94.0, 6.0, 94.0, 92.0, 97.0, bevel=1.2)
    # main housing tray
    G.abox(B, G.METAL, 10.0, 90.0, 10.0, 90.0, 80.0, 93.0, bevel=2.2)
    # dark trim frame around the diffuser
    for (x0, x1, y0, y1) in ((8.0, 92.0, 8.0, 14.0), (8.0, 92.0, 86.0, 92.0), (8.0, 14.0, 14.0, 86.0), (86.0, 92.0, 14.0, 86.0)):
        G.abox(B, G.MDARK, x0, x1, y0, y1, 71.0, 81.0, bevel=1.0)
    # warm LED diffuser panel (slot LampGlow -> MI_Con_LampGlow, dim unpowered lens)
    G.abox(B, LAMPGLOW, 14.0, 86.0, 14.0, 86.0, 71.0, 75.0, bevel=0.8)
    # protective cage ribs below the diffuser (2 along X, 2 along Y)
    for yc in (36.0, 64.0):
        G.abox(B, G.MDARK, 8.0, 92.0, yc - 1.6, yc + 1.6, 67.6, 72.5, bevel=0.6)
    for xc in (36.0, 64.0):
        G.abox(B, G.MDARK, xc - 1.6, xc + 1.6, 8.0, 92.0, 67.2, 72.0, bevel=0.6)
    # backplate screws
    for (sx, sy) in ((11.5, 11.5), (88.5, 11.5), (11.5, 88.5), (88.5, 88.5)):
        G.cyl(B, G.MLIGHT, (sx, sy, 96.0), (sx, sy, 98.4), 1.8, sides=10)
    # driver box on the tray side (visible from the side)
    G.abox(B, G.DEVICE, 40.0, 60.0, 7.0, 10.5, 84.0, 93.0, bevel=0.8)


def mesh_spotlight(B):
    """1 m floodlight on a yoke bracket; lens faces +X (beam axis = block-local +X)."""
    # mount base plate at the cell floor + anchor bolts
    G.abox(B, G.MDARK, 20.0, 80.0, 26.0, 74.0, 0.0, 6.0, bevel=1.2)
    for (bx, by) in ((26.0, 32.0), (26.0, 68.0), (74.0, 32.0), (74.0, 68.0)):
        G.cyl(B, G.MLIGHT, (bx, by, 6.0), (bx, by, 8.4), 2.0, sides=10)
    # yoke arms (left / right of the head) + bottom cross brace
    G.abox(B, G.MDARK, 32.0, 60.0, 22.0, 30.0, 6.0, 60.0, bevel=1.4)
    G.abox(B, G.MDARK, 32.0, 60.0, 70.0, 78.0, 6.0, 60.0, bevel=1.4)
    G.abox(B, G.MDARK, 40.0, 52.0, 30.0, 70.0, 6.0, 13.0, bevel=1.0)
    # pivot bolts through the arms into the head
    G.cyl(B, G.MLIGHT, (46.0, 20.0, 52.0), (46.0, 34.0, 52.0), 4.2, sides=14)
    G.cyl(B, G.MLIGHT, (46.0, 66.0, 52.0), (46.0, 80.0, 52.0), 4.2, sides=14)
    # lamp head housing
    G.abox(B, G.DEVICE, 14.0, 80.0, 32.0, 68.0, 34.0, 72.0, bevel=2.6)
    # cooling fins on top of the head
    for k in range(5):
        fx = 22.0 + 11.5 * k
        G.abox(B, G.MDARK, fx, fx + 4.4, 34.0, 66.0, 71.0, 78.0, bevel=0.8)
    # rear driver box + cable gland
    G.abox(B, G.MLIGHT, 8.0, 16.0, 40.0, 60.0, 46.0, 60.0, bevel=1.4)
    G.cyl(B, G.MDARK, (8.0, 50.0, 53.0), (3.0, 50.0, 53.0), 3.2, sides=12)
    # front bezel around the lens (opening Y 32..68, Z 36..70)
    G.abox(B, G.MDARK, 78.0, 88.0, 28.0, 72.0, 70.0, 74.0, bevel=1.0)
    G.abox(B, G.MDARK, 78.0, 88.0, 28.0, 72.0, 32.0, 36.0, bevel=1.0)
    G.abox(B, G.MDARK, 78.0, 88.0, 28.0, 32.0, 36.0, 70.0, bevel=1.0)
    G.abox(B, G.MDARK, 78.0, 88.0, 68.0, 72.0, 36.0, 70.0, bevel=1.0)
    # glowing lens (slot SpotGlow -> MI_Con_SpotGlow), recessed 3 cm behind the bezel front
    G.abox(B, SPOTGLOW, 74.0, 85.0, 33.0, 67.0, 37.0, 69.0, bevel=1.2)


def mesh_light_glow(B):
    """Unit glow ellipsoid: UV sphere r = 50 cm centred at the origin (the light pool scales it per fixture)."""
    radius = 50.0
    rings, segs = 8, 12

    def point(i, j):
        th = math.pi * i / rings
        ph = 2.0 * math.pi * j / segs
        return G.V(radius * math.sin(th) * math.cos(ph), radius * math.sin(th) * math.sin(ph), radius * math.cos(th))

    def normal(p):
        n = p / max(float((p ** 2).sum()) ** 0.5, 1e-9)
        return n

    def uv(p):
        return (0.5 + p[0] / (2.0 * radius), 0.5 + p[1] / (2.0 * radius))

    for i in range(rings):
        for j in range(segs):
            p00, p01, p10, p11 = point(i, j), point(i, j + 1), point(i + 1, j), point(i + 1, j + 1)
            if i == 0:
                tris = [(p00, p11, p10)]
            elif i == rings - 1:
                tris = [(p00, p01, p10)]
            else:
                tris = [(p00, p01, p11), (p00, p11, p10)]
            for (a, b, c) in tris:
                P = [a, b, c]
                N = [normal(a), normal(b), normal(c)]
                UV = [uv(a), uv(b), uv(c)]
                hint = a + b + c  # outward from the origin
                G.emit_tri(B, LAMPGLOW, P, N, UV, hint)


def mesh_flashlight(B):
    """Handheld flashlight (~24 cm along +X, centred near the origin): rubber grip, barrel, flared head, glowing lens."""
    # tail cap
    G.cyl(B, G.MLIGHT, (-11.5, 0.0, 0.0), (-9.0, 0.0, 0.0), 2.7, sides=14)
    # rubber grip body
    G.cyl(B, G.RUBBER, (-9.0, 0.0, 0.0), (-1.0, 0.0, 0.0), 2.5, sides=14)
    # grip rings
    for gx in (-8.1, -6.3, -4.5, -2.7):
        G.cyl(B, G.MDARK, (gx - 0.45, 0.0, 0.0), (gx + 0.45, 0.0, 0.0), 2.85, sides=14)
    # aluminium barrel
    G.cyl(B, G.MDARK, (-1.0, 0.0, 0.0), (7.0, 0.0, 0.0), 2.7, sides=14)
    # flared head
    G.cyl(B, G.METAL, (7.0, 0.0, 0.0), (12.5, 0.0, 0.0), 2.9, 4.3, sides=16)
    # bezel ring
    G.cyl(B, G.MDARK, (12.5, 0.0, 0.0), (13.6, 0.0, 0.0), 4.4, sides=16)
    # lens (slot LampGlow)
    G.cyl(B, LAMPGLOW, (13.2, 0.0, 0.0), (13.9, 0.0, 0.0), 3.6, sides=16)
    # switch button on top (+Z)
    G.abox(B, G.MORANGE, -3.4, -0.6, -1.0, 1.0, 2.3, 3.4, bevel=0.4)
    # pocket clip
    G.abox(B, G.MLIGHT, -7.5, 1.0, 2.5, 2.9, -0.9, 0.9, bevel=0.25)


LIGHT_MESHES = [
    # name, builder, expected bounds box (x0, x1, y0, y1, z0, z1), family, scale mode, desc
    ("SM_Con_lamp", mesh_lamp, (0.0, 100.0, 0.0, 100.0, 0.0, 100.0), "light", "physical",
     "1 m ceiling luminaire: steel tray, trim frame, caged warm LED diffuser (LampGlow), driver box"),
    ("SM_Con_spotlight", mesh_spotlight, (0.0, 100.0, 0.0, 100.0, 0.0, 100.0), "light", "physical",
     "1 m floodlight on a yoke bracket, lens (SpotGlow) facing +X (beam along block-local +X)"),
    ("SM_Con_light_glow", mesh_light_glow, (-50.2, 50.2, -50.2, 50.2, -50.2, 50.2), "light", "physical",
     "unit glow ellipsoid r = 50 cm centred at the origin (pooled emissive overlay, scaled per fixture)"),
    ("SM_Con_flashlight", mesh_flashlight, (-12.2, 14.4, -4.8, 4.8, -4.8, 4.8), "tool", "physical",
     "handheld flashlight viewmodel ~24 cm along +X, lens at +X (LampGlow)"),
]


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {
        "generator": "gen_light_assets.py",
        "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up); block meshes pivot at cell min corner",
        "meshes": [],
    }
    problems = []
    for name, fn, box, family, scale_mode, desc in LIGHT_MESHES:
        B = G.Builder(name)
        fn(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = B.bounds()
        tol = 0.08
        for ax, axn in enumerate("xyz"):
            lo, hi = box[ax * 2], box[ax * 2 + 1]
            if mn[ax] < lo - tol or mx[ax] > hi + tol:
                problems.append(f"{name}: {axn} exceeds box [{mn[ax]:.2f},{mx[ax]:.2f}] vs [{lo},{hi}]")
        slots = [s for s, *_ in arrs]
        doc, stats = G.build_gltf(name, arrs, extras={"family": family, "scale_mode": scale_mode, "size_cm": [round(float(mx[i] - mn[i]), 2) for i in range(3)]})
        path = OUT_DIR / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = G.validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        if chk["tris"] != tris:
            problems.append(f"{name}: tri mismatch {chk['tris']} != {tris}")
        manifest["meshes"].append({
            "asset": name, "file": f"{name}.gltf", "family": family, "desc": desc,
            "scale_mode": scale_mode, "collision": "box", "nanite_requested": False,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 3) for v in mn], "max": [round(float(v), 3) for v in mx]},
        })
        print(f"[light] {name:<20} tris {tris:>5} slots {slots} bounds ({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f})")
    (OUT_DIR / "manifest_light.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[light] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s -> {OUT_DIR}")
    if problems:
        print("[light] WARNINGS:")
        for p in problems:
            print("   -", p)
        sys.exit(2)
    print("[light] bounds checks OK")


if __name__ == "__main__":
    main()
