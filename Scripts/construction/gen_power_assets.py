#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 (Agent POWER-GEN) - procedural hydro generator meshes (glTF 2.0).

Reuses the Stage 5 construction primitives (gen_construction_assets.py):
    authoring cm, +X forward / +Y right / +Z up.
Writes into SourceArt/Construction/Generated/:
    SM_Con_hydro_generator.gltf       500 x 300 x 300 cm big-grid-only water turbine housing, pivot = min corner of the
                                      5x3x3 m cell box. Flow axis = local +X (intake at X = 0, outlet at X = 500):
                                      open throat tube through the casing, steel ribs, intake trash rack, outlet screen,
                                      generator house on the roof, hazard stripes and an orange status strip.
    SM_Con_hydro_generator_rotor.gltf runner (hub + 4 blades + shroud ring), pivot at the hub centre, axis +X
                                      (placed at RotorOffsetCm (160,150,140) inside the throat, spins around +X).
    manifest_power.json               import manifest read by Scripts/construction/import_power_assets.py
The shared manifests (generated / glass / light) are NOT touched.

Usage: python Scripts/construction/gen_power_assets.py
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

# authoring sizes (cm)
LEN_X, WID_Y, HGT_Z = 500.0, 300.0, 300.0
DUCT_CY, DUCT_CZ = 150.0, 140.0  # centre of the flow throat (= RotorOffsetCm 160/150/140 has Y/Z 150/140)
THROAT_R = 82.0                  # inner radius of the throat tube
THROAT_OUT_R = 100.0             # outer radius of the throat tube
FLANGE_R = 118.0                 # intake / outlet flange outer radius
ROOF_Z = 242.0                   # top of the main casing (the generator house sits at ROOF_Z..300)


def mesh_hydro_generator(B):
    """5 x 3 x 3 m hydro turbine housing: skid, side walls, roof, throat tube, flanges, rack, house, ribs."""
    # ---- skid base (full footprint, 24 cm high) + lifting lugs
    G.abox(B, G.MDARK, 0.0, LEN_X, 0.0, WID_Y, 0.0, 24.0, bevel=3.5)
    for sx in (40.0, 460.0):
        for sy in (34.0, 266.0):
            G.abox(B, G.METAL, sx - 16.0, sx + 16.0, sy - 12.0, sy + 12.0, 24.0, 36.0, bevel=2.0)
    # anchor bolts along the skid
    for sx in (30.0, 130.0, 250.0, 370.0, 470.0):
        for sy in (16.0, 284.0):
            G.cyl(B, G.MLIGHT, (sx, sy, 24.0), (sx, sy, 29.0), 4.2, sides=10)

    # ---- outer side walls (leave the central cavity open around the throat tube)
    wall_y = 56.0
    for ys in (0.0, WID_Y - wall_y):
        G.abox(B, G.METAL, 0.0, LEN_X, ys, ys + wall_y, 24.0, ROOF_Z, bevel=4.0)
        # dark recessed panels on the outer face + orange hazard strip at the intake end
        y_out = ys if ys < 10.0 else ys + wall_y
        face_sign = -1.0 if ys < 10.0 else 1.0
        for px in (70.0, 190.0, 310.0, 430.0):
            G.abox(B, G.DEVICE, px - 46.0, px + 46.0, min(y_out, y_out - face_sign * 4.0), max(y_out, y_out - face_sign * 4.0), 70.0, 210.0, bevel=2.2)
        for i in range(4):
            hx0 = 14.0 + i * 22.0
            hy_a, hy_b = (y_out + 0.6, y_out + 10.6) if face_sign < 0 else (y_out - 10.6, y_out - 0.6)
            G.abox(B, G.MORANGE, hx0, hx0 + 11.0, hy_a, hy_b, 32.0, 56.0, bevel=0.8)
        # bolts on the dark panels (bases sit 1.8 cm inside the outer face so heads stay within the 300 cm width)
        for px in (70.0, 190.0, 310.0, 430.0):
            for pz in (84.0, 196.0):
                G.bolt(B, G.V(px, y_out - face_sign * 1.8, pz), G.V(0, face_sign, 0), r=2.2, h=1.6, slot=G.MLIGHT)

    # ---- bottom shell (under the throat) and roof slab
    G.abox(B, G.METAL, 0.0, LEN_X, wall_y, WID_Y - wall_y, 24.0, 52.0, bevel=3.0)
    G.abox(B, G.METAL, 0.0, LEN_X, wall_y, WID_Y - wall_y, 228.0, ROOF_Z, bevel=3.5)
    # roof ribs across the flow axis
    for rx in (60.0, 130.0, 370.0, 440.0):
        G.abox(B, G.MDARK, rx - 9.0, rx + 9.0, wall_y, WID_Y - wall_y, ROOF_Z - 2.0, ROOF_Z + 5.0, bevel=1.5)

    # ---- flow throat: dark tunnel tube with open ends + intake / outlet flanges
    G.tube(B, G.MDARK, G.V(36.0, DUCT_CY, DUCT_CZ), G.V(LEN_X - 36.0, DUCT_CY, DUCT_CZ), THROAT_OUT_R, THROAT_R, sides=28)
    # inner wear ring (lighter steel) just inside the flanges
    G.tube(B, G.MLIGHT, G.V(4.0, DUCT_CY, DUCT_CZ), G.V(36.0, DUCT_CY, DUCT_CZ), FLANGE_R, THROAT_R, sides=28)
    G.tube(B, G.MLIGHT, G.V(LEN_X - 36.0, DUCT_CY, DUCT_CZ), G.V(LEN_X - 4.0, DUCT_CY, DUCT_CZ), FLANGE_R, THROAT_R, sides=28)
    # flange bolt circles (intake & outlet faces)
    for fx, sgn in ((2.0, 1.0), (LEN_X - 2.0, -1.0)):
        for k in range(12):
            ang = 2.0 * math.pi * k / 12.0
            by = DUCT_CY + (THROAT_R + FLANGE_R) * 0.5 * math.cos(ang)
            bz = DUCT_CZ + (THROAT_R + FLANGE_R) * 0.5 * math.sin(ang)
            G.cyl(B, G.MDARK, (fx, by, bz), (fx + sgn * 5.0, by, bz), 4.0, sides=10)

    # ---- intake trash rack at the -X mouth (vertical bars across the opening, chord lengths clipped to the throat)
    for i in range(-3, 4):
        bx_y = DUCT_CY + i * 22.0
        half_chord = math.sqrt(max(0.0, (THROAT_R - 4.0) ** 2 - (i * 22.0) ** 2))
        if half_chord < 8.0:
            continue
        G.abox(B, G.MLIGHT, 5.0, 13.0, bx_y - 3.0, bx_y + 3.0, DUCT_CZ - half_chord, DUCT_CZ + half_chord, bevel=1.2)
    G.abox(B, G.MDARK, 4.0, 14.0, DUCT_CY - THROAT_R, DUCT_CY + THROAT_R, DUCT_CZ - 5.0, DUCT_CZ + 5.0, bevel=1.2)
    # outlet guide vanes at the +X mouth (4 horizontal slats)
    for k in (-2, -1, 1, 2):
        vz = DUCT_CZ + k * 24.0
        half_w = math.sqrt(max(0.0, (THROAT_R - 4.0) ** 2 - (k * 24.0) ** 2))
        G.abox(B, G.METAL, LEN_X - 14.0, LEN_X - 6.0, DUCT_CY - half_w, DUCT_CY + half_w, vz - 3.5, vz + 3.5, bevel=1.2)

    # ---- vertical stiffener ribs on the casing (front/back of the cavity, around the tube)
    for rx in (110.0, 250.0, 390.0):
        G.abox(B, G.MDARK, rx - 8.0, rx + 8.0, wall_y - 6.0, wall_y, 52.0, 228.0, bevel=1.5)
        G.abox(B, G.MDARK, rx - 8.0, rx + 8.0, WID_Y - wall_y, WID_Y - wall_y + 6.0, 52.0, 228.0, bevel=1.5)
        # curved clamp around the throat (upper and lower blocks)
        G.abox(B, G.MDARK, rx - 8.0, rx + 8.0, DUCT_CY - 60.0, DUCT_CY + 60.0, 52.0, 56.0, bevel=1.2)
        G.abox(B, G.MDARK, rx - 8.0, rx + 8.0, DUCT_CY - 44.0, DUCT_CY + 44.0, 224.0, 228.0, bevel=1.2)

    # ---- generator house on the roof (DEVICE cabinet + cooling fins + orange status strip + conduit)
    hx0, hx1, hy0, hy1 = 185.0, 315.0, 92.0, 208.0
    G.abox(B, G.DEVICE, hx0, hx1, hy0, hy1, ROOF_Z + 4.0, HGT_Z, bevel=3.0)
    G.abox(B, G.METAL, hx0 - 6.0, hx1 + 6.0, hy0 - 6.0, hy1 + 6.0, HGT_Z - 6.0, HGT_Z, bevel=2.0)
    for k in range(4):
        fx = hx0 + 20.0 + k * 28.0
        G.abox(B, G.MDARK, fx, fx + 12.0, hy0 - 2.5, hy0 + 2.0, ROOF_Z + 18.0, HGT_Z - 12.0, bevel=1.0)
    G.abox(B, G.MORANGE, hx1 - 30.0, hx1 - 4.0, hy1 - 3.0, hy1 + 1.0, ROOF_Z + 22.0, HGT_Z - 18.0, bevel=1.0)
    G.cyl(B, G.RUBBER, (hx0 + 12.0, hy0 + 24.0, ROOF_Z + 6.0), (hx0 - 44.0, hy0 + 24.0, ROOF_Z + 6.0), 5.0, sides=10)
    G.cyl(B, G.RUBBER, (hx0 - 44.0, hy0 + 24.0, ROOF_Z + 6.0), (hx0 - 44.0, hy0 + 24.0, 150.0), 5.0, sides=10)

    # ---- small junction box with orange stripe on the outlet-side roof + cable tray
    G.abox(B, G.DEVICE, 395.0, 445.0, 118.0, 182.0, ROOF_Z + 2.0, ROOF_Z + 34.0, bevel=2.2)
    G.abox(B, G.MORANGE, 415.0, 425.0, 116.0, 120.0, ROOF_Z + 10.0, ROOF_Z + 28.0, bevel=0.8)
    G.abox(B, G.MDARK, 60.0, 400.0, 144.0, 156.0, ROOF_Z, ROOF_Z + 9.0, bevel=1.2)


def mesh_hydro_generator_rotor(B):
    """Runner: hub barrel + 4 twisted blades + shroud ring, pivot at the hub centre, spin axis +X."""
    # hub barrel (axis +X)
    G.cyl(B, G.MLIGHT, (-26.0, 0.0, 0.0), (26.0, 0.0, 0.0), 24.0, sides=18)
    G.cyl(B, G.MDARK, (-30.0, 0.0, 0.0), (-24.0, 0.0, 0.0), 15.0, sides=14)
    G.cyl(B, G.MDARK, (24.0, 0.0, 0.0), (30.0, 0.0, 0.0), 15.0, sides=14)
    # blades: radial tapered beams + outer shroud segments
    for k in range(4):
        ang = 0.5 * math.pi * k
        cy, cz = math.cos(ang), math.sin(ang)
        # blade root -> tip (tapered cylinder reads as a twisted blade)
        G.cyl(B, G.METAL, (0.0, cy * 20.0, cz * 20.0), (0.0, cy * 66.0, cz * 66.0), 14.0, 10.0, sides=10)
        # edge reinforcement
        G.beam(B, G.MDARK, G.V(-9.0, cy * 24.0, cz * 24.0), G.V(-9.0, cy * 64.0, cz * 64.0), 7.0, 6.0, bevel=0.8)
        G.beam(B, G.MDARK, G.V(9.0, cy * 24.0, cz * 24.0), G.V(9.0, cy * 64.0, cz * 64.0), 7.0, 6.0, bevel=0.8)
    # shroud ring around the blade tips (open ends, axis +X)
    G.tube(B, G.MORANGE, G.V(-10.0, 0.0, 0.0), G.V(10.0, 0.0, 0.0), 74.0, 64.0, sides=24)
    G.tube(B, G.MDARK, G.V(-14.0, 0.0, 0.0), G.V(-10.0, 0.0, 0.0), 76.0, 64.0, sides=24)
    G.tube(B, G.MDARK, G.V(10.0, 0.0, 0.0), G.V(14.0, 0.0, 0.0), 76.0, 64.0, sides=24)


POWER_MESHES = [
    # name, builder, expected bounds box (x0, x1, y0, y1, z0, z1), family, scale mode, collision, desc
    ("SM_Con_hydro_generator", mesh_hydro_generator, (0.0, 500.0, 0.0, 300.0, 0.0, 300.0), "hydro", "physical", "box",
     "5x3x3 m hydro generator housing: skid, steel casing with open flow throat along +X, intake trash rack (-X), outlet guide vanes (+X), roof generator house, ribs, hazard stripes"),
    ("SM_Con_hydro_generator_rotor", mesh_hydro_generator_rotor, (-78.0, 78.0, -78.0, 78.0, -78.0, 78.0), "hydro_rotor", "physical", "none",
     "hydro runner: hub barrel + 4 blades + orange shroud ring, pivot at hub centre, spin axis +X (placed at RotorOffsetCm 160/150/140)"),
]


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {
        "generator": "gen_power_assets.py",
        "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up); block meshes pivot at cell min corner, rotor pivot at hub centre",
        "meshes": [],
    }
    problems = []
    for name, fn, box, family, scale_mode, collision, desc in POWER_MESHES:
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
            "scale_mode": scale_mode, "collision": collision, "nanite_requested": False,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 3) for v in mn], "max": [round(float(v), 3) for v in mx]},
        })
        print(f"[power] {name:<32} tris {tris:>5} slots {slots} bounds ({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f})")
    (OUT_DIR / "manifest_power.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[power] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s -> {OUT_DIR}")
    if problems:
        print("[power] WARNINGS:")
        for p in problems:
            print("   -", p)
        sys.exit(2)
    print("[power] bounds checks OK")


if __name__ == "__main__":
    main()
