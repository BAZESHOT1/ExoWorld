#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.6 (Agent VEH-ASSETS) - vehicle block mesh generator (glTF 2.0, CC0, deterministic).

Builds the 16 Stage 5.6 vehicle meshes (wheels with suspension, caterpillar tracks and their dynamic parts)
with the same authoring conventions as the Stage 5 / 5.2 / 5.4 construction pipeline:
    centimetres, +X forward (rolling direction), +Y right, +Z up.
    * SM_Con_wheel_{1,3,5}      DYNAMIC wheel, origin at wheel centre, axle along Y, diameter 100/300/500 cm,
                                width 0.55*D, tread lugs centred on the origin (spins around Y in place).
    * SM_Con_wheelsusp_{1,3,5}  STATIC suspension in cell space (pivot = cell min corner, geometry inside 0..D cm),
                                coil-over + A-arms + knuckle + CV axle at the outer (-Y) side so the dynamic wheel
                                (tire occupies |y - D/2| <= 0.275*D) never intersects it.
    * SM_Con_track_{1x5,2x9,3x16}       FULL preview assembly in cell space (L x W x 100 cm, pivot min corner).
    * SM_Con_trackframe_{1x5,2x9,3x16}  STATIC housing only (deck + end hulls); belt loop silhouette stays free.
    * SM_Con_trackpad       belt link centred at origin: X = 24 (pitch), Y = 100, Z = 8 (+Z outer grouser, -Z horn).
    * SM_Con_trackroller    road wheel radius 24 cm, axis Y, width 100 centred origin (grooved for the guide horn).
    * SM_Con_tracksprocket  drive sprocket radius 34 cm, axis Y, width 100, 12 teeth x 2 rows.
    * SM_Con_trackidler     idler wheel radius 28 cm, axis Y, width 100.

Material slots are the existing construction slot names (MetalPanel, MetalDark, MetalLight, MetalOrange,
DeviceMetal, Rubber, Copper, LED_*) -> imported 1:1 onto the existing /Game/Construction/Materials/MI_Con_* instances.

Usage: python Scripts/vehicles/gen_vehicle_assets.py [--out DIR]
Writes SourceArt/Vehicles/SM_Con_*.gltf + manifest_vehicles.json
"""
from __future__ import annotations

import argparse
import json
import math
import sys
import time
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
for _p in (SCRIPT_DIR, ROOT / "Scripts" / "stage52"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))
import s52_common as S  # noqa: E402
from s52_common import (  # noqa: E402
    Builder, V, abox, obox, beam, cyl, tube, sphere, torus, sweep_tube, prism_xz, bolt_in,
    bounds, digest_slots, build_gltf, validate_gltf,
)

DEFAULT_OUT = ROOT / "SourceArt" / "Vehicles"

METAL, MDARK, MLIGHT, MORANGE = "MetalPanel", "MetalDark", "MetalLight", "MetalOrange"
DEVICE, RUBBER, COPPER = "DeviceMetal", "Rubber", "Copper"
LED_G, LED_O, LED_C, LED_R = "LED_Green", "LED_Orange", "LED_Cyan", "LED_Red"
PALETTE = [METAL, MDARK, MLIGHT, MORANGE, DEVICE, RUBBER, COPPER, LED_G, LED_O, LED_C, LED_R]

Y3 = V(0.0, 1.0, 0.0)
Z3 = V(0.0, 0.0, 1.0)
E3 = np.eye(3)


# =============================================================================================
# generic helpers
# =============================================================================================

def rad_frame(theta: float) -> np.ndarray:
    """Right-handed basis [radial, +Y, tangential] for angle theta in the XZ plane around the Y axis."""
    c, s = math.cos(theta), math.sin(theta)
    return np.stack([V(c, 0.0, s), Y3, V(-s, 0.0, c)], axis=1)


def radial_box(B, slot, cx, cz, y, theta, r0, r1, y_len, tang_w, bevel=0.5):
    c, s = math.cos(theta), math.sin(theta)
    rc = 0.5 * (r0 + r1)
    obox(B, slot, V(cx + rc * c, y, cz + rc * s), (r1 - r0, y_len, tang_w), rad_frame(theta), bevel)


def scale_builder(B, sx, sy, sz):
    s = np.array([sx, sy, sz], float)
    inv = 1.0 / s
    for d in B.data.values():
        if not d["P"]:
            continue
        d["P"] = [p * s for p in d["P"]]
        Ns = []
        for n in d["N"]:
            nn = n * inv
            nn = nn / np.maximum(np.linalg.norm(nn, axis=1, keepdims=True), 1e-12)
            Ns.append(nn)
        d["N"] = Ns


def translate_builder(B, t):
    t = np.asarray(t, float)
    for d in B.data.values():
        d["P"] = [p + t for p in d["P"]]


def place(dst, src, R=None, t=(0.0, 0.0, 0.0), scale=(1.0, 1.0, 1.0)):
    """Copies geometry of `src` into `dst`: p' = R @ (scale * p) + t, normals re-normalised."""
    Rm = E3 if R is None else np.asarray(R, float)
    tv = np.asarray(t, float)
    sc = np.asarray(scale, float)
    inv = 1.0 / sc
    for slot, P, N, UV, T in src.arrays():
        P2 = (P * sc) @ Rm.T + tv
        N2 = N * inv
        N2 = N2 / np.maximum(np.linalg.norm(N2, axis=1, keepdims=True), 1e-12)
        N2 = N2 @ Rm.T
        dst.add(slot, P2, N2, UV, T)


def all_points(B) -> np.ndarray:
    Ps = [np.concatenate(d["P"]) for d in B.data.values() if d["P"]]
    return np.concatenate(Ps)


def centroid_points(B) -> np.ndarray:
    out = []
    for slot, P, N, UV, T in B.arrays():
        out.append(P[T.reshape(-1)].reshape(-1, 3, 3).mean(axis=1))
    return np.concatenate(out)


def helix(B, slot, p0, p1, R_s, r_tube, coils, pts_per_coil, sides=8, caps=(True, True)):
    p0 = np.asarray(p0, float)
    p1 = np.asarray(p1, float)
    a = p1 - p0
    Lh = float(np.linalg.norm(a))
    a = a / Lh
    ref = Z3 if abs(a[2]) < 0.9 else V(1.0, 0.0, 0.0)
    u = np.cross(a, ref)
    u /= np.linalg.norm(u)
    v = np.cross(a, u)
    nseg = coils * pts_per_coil
    pts = []
    for i in range(nseg + 1):
        s = i / nseg
        ph = 2.0 * math.pi * coils * s + 0.5 * math.pi
        pts.append(p0 + a * (Lh * s) + R_s * (math.cos(ph) * u + math.sin(ph) * v))
    sweep_tube(B, slot, pts, r_tube, sides=sides, caps=caps, uv_scale=2.0)


# =============================================================================================
# 1. wheels (dynamic, origin at wheel centre, axle Y, diameter D, width 0.55*D)
# =============================================================================================

WHEEL_SIZES = (1, 3, 5)
WHEEL_CFG = {
    1: dict(lugs=12, sides=28, ring_major=20, lip_major=24, lip_minor=5, sh_minor=6, spokes=6, nuts=5, lug_h=0.090, rim_sides=24, disc_sides=24),
    3: dict(lugs=20, sides=36, ring_major=24, lip_major=28, lip_minor=4, sh_minor=5, spokes=8, nuts=6, lug_h=0.085, rim_sides=32, disc_sides=28),
    5: dict(lugs=24, sides=36, ring_major=20, lip_major=24, lip_minor=4, sh_minor=5, spokes=8, nuts=6, lug_h=0.082, rim_sides=28, disc_sides=28),
}


def build_wheel(D: float, cfg: dict) -> Builder:
    R = 0.5 * D
    W = 0.55 * D
    n = cfg["lugs"]
    sides = cfg["sides"]
    rim_r = 0.565 * R
    carc_r = 0.925 * R
    yt = 0.505 * R
    B = Builder("wheel")
    # --- tire carcass (tube) + rounded shoulders + orange sidewall accent rings
    tube(B, RUBBER, V(0, -yt, 0), V(0, yt, 0), carc_r, rim_r, sides=sides)
    for sy in (-1, 1):
        torus(B, RUBBER, V(0, sy * 0.49 * R, 0), Y3, 0.862 * R, 0.060 * R, seg_major=sides, seg_minor=cfg["sh_minor"])
        torus(B, MORANGE, V(0, sy * 0.503 * R, 0), Y3, 0.735 * R, 0.020 * R, seg_major=cfg["ring_major"], seg_minor=5)
    # --- chunky off-road tread lugs: two staggered rows hitting 0/90/180/270 deg (row A phase 0)
    r0 = carc_r - 0.015 * R
    r1 = 1.004 * R
    tw = 0.56 * (2.0 * math.pi * 0.945 * R / n)
    for sy, ph in ((-1, 0.0), (1, math.pi / n)):
        for k in range(n):
            th = ph + k * 2.0 * math.pi / n
            radial_box(B, RUBBER, 0.0, 0.0, sy * 0.25 * R, th, r0, r1, 0.42 * R, tw, bevel=0.040 * R)
    # --- rim barrel (recessed faces) + orange rim lip rings
    yr = 0.33 * R
    tube(B, METAL, V(0, -yr, 0), V(0, yr, 0), rim_r, 0.50 * R, sides=cfg["rim_sides"])
    for sy in (-1, 1):
        torus(B, MORANGE, V(0, sy * (yr + 0.002 * R), 0), Y3, 0.532 * R, 0.024 * R, seg_major=cfg["lip_major"], seg_minor=cfg["lip_minor"])
    # --- brake disc + hat behind the spokes
    cyl(B, DEVICE, V(0, -0.055 * R, 0), V(0, 0.055 * R, 0), 0.475 * R, sides=cfg["disc_sides"])
    cyl(B, MDARK, V(0, -0.12 * R, 0), V(0, 0.12 * R, 0), 0.20 * R, sides=16)
    # --- spokes (recessed at y = +-0.235R), one orange pair as the steel/orange rim accent
    ysp = 0.235 * R
    nsp = cfg["spokes"]
    for sy in (-1, 1):
        for k in range(nsp):
            th = k * 2.0 * math.pi / nsp
            slot = MORANGE if k == 0 else METAL
            radial_box(B, slot, 0.0, 0.0, sy * ysp, th, 0.16 * R, 0.515 * R, 0.095 * R, 0.115 * R, bevel=0.02 * R)
    # --- hub, flange, orange centre caps, lug nuts
    cyl(B, MLIGHT, V(0, -0.315 * R, 0), V(0, 0.315 * R, 0), 0.195 * R, sides=18)
    for sy in (-1, 1):
        cyl(B, DEVICE, V(0, sy * 0.30 * R, 0), V(0, sy * 0.335 * R, 0), 0.165 * R, sides=16)
        cyl(B, MORANGE, V(0, sy * 0.33 * R, 0), V(0, sy * 0.375 * R, 0), 0.075 * R, sides=12)
        for j in range(cfg["nuts"]):
            a = j * 2.0 * math.pi / cfg["nuts"] + 0.3
            px, pz = 0.118 * R * math.cos(a), 0.118 * R * math.sin(a)
            cyl(B, MLIGHT, V(px, sy * 0.33 * R, pz), V(px, sy * 0.365 * R, pz), 0.034 * R, sides=6)
    # --- normalise: exact outer radius R in X and Z, exact half-width W/2 in Y, centred on the origin
    mn, mx = bounds(B)
    rmax = max(abs(mn[0]), abs(mx[0]), abs(mn[2]), abs(mx[2]))
    ymax = max(abs(mn[1]), abs(mx[1]))
    scale_builder(B, R / rmax, (0.5 * W) / ymax, R / rmax)
    mn, mx = bounds(B)
    translate_builder(B, -0.5 * (mn + mx))
    return B


# =============================================================================================
# 2. wheel suspension (static, cell space 0..D, wheel centre = (D/2, D/2, D/2))
# =============================================================================================

SUSP_CFG = {
    1: dict(coils=9, cpts=8, csides=6),
    3: dict(coils=10, cpts=8, csides=8),
    5: dict(coils=11, cpts=10, csides=8),
}


def build_wheelsusp(D: float, cfg: dict) -> Builder:
    C = 0.5 * D
    t = 8.0 + 0.02 * D          # ceiling mounting plate thickness (10 / 14 / 18 cm)
    zt = D - t
    B = Builder("wheelsusp")
    br = max(0.9, 0.0042 * D)
    bh = max(1.0, 0.005 * D)

    # ---- 1) ceiling subframe: two side rails (outside the tire width) + two end cross beams (clear above the tire)
    rail_hw = 0.075 * D
    for yc in (0.115 * D, 0.885 * D):
        abox(B, METAL, 0.05 * D, 0.95 * D, yc - rail_hw, yc + rail_hw, zt, D, bevel=1.2)
    for xc in (0.075 * D, 0.925 * D):
        abox(B, MDARK, xc - 0.032 * D, xc + 0.032 * D, 0.045 * D, 0.955 * D, zt, D, bevel=1.0)
    for yc, sgn in ((0.115 * D, -1.0), (0.885 * D, 1.0)):
        y0 = yc + sgn * (rail_hw + 0.002 * D)
        abox(B, MORANGE, 0.18 * D, 0.82 * D, y0 - 0.008 * D, y0 + 0.008 * D, zt + 0.25 * t, D - 0.25 * t, bevel=0.3)
    for yc in (0.115 * D, 0.885 * D):
        for fx in (0.11, 0.32, 0.68, 0.89):
            bolt_in(B, V(fx * D, yc, D), Z3, r=br, h=bh, slot=MLIGHT)
    for xc in (0.075 * D, 0.925 * D):
        for fy in (0.115, 0.885):
            bolt_in(B, V(xc, fy * D, D), Z3, r=br, h=bh, slot=MLIGHT)

    # ---- 2) rear drop strut (tower) on the outer side, ceiling -> lower arm pivot
    sx0, sx1 = C - 0.37 * D, C - 0.29 * D
    sy0, sy1 = 0.072 * D, 0.152 * D
    sz0 = C - 0.34 * D
    abox(B, MDARK, sx0, sx1, sy0, sy1, sz0, zt, bevel=1.0)
    abox(B, DEVICE, sx0 - 0.012 * D, sx1 + 0.012 * D, sy0 - 0.012 * D, sy1 + 0.012 * D, sz0, sz0 + 0.055 * D, bevel=0.8)
    abox(B, MORANGE, sx0 - 0.006 * D, sx1 + 0.006 * D, sy0 - 0.006 * D, sy1 + 0.006 * D, sz0 + 0.10 * D, sz0 + 0.145 * D, bevel=0.5)

    # ---- 3) steering knuckle / hub carrier beside the wheel centre + hub, flange, CV axle stub
    kx0, kx1 = C - 0.062 * D, C + 0.082 * D
    ky0, ky1 = 0.152 * D, 0.203 * D
    kz0, kz1 = C - 0.335 * D, C + 0.335 * D
    abox(B, DEVICE, kx0, kx1, ky0, ky1, kz0, kz1, bevel=1.2)
    abox(B, MDARK, kx0 - 0.05 * D, kx0 + 0.015 * D, 0.158 * D, 0.196 * D, C - 0.085 * D, C + 0.085 * D, bevel=0.8)  # steering arm stub
    cyl(B, DEVICE, V(C, 0.150 * D, C), V(C, 0.205 * D, C), 0.125 * D, 0.125 * D, sides=18)
    cyl(B, MLIGHT, V(C, 0.200 * D, C), V(C, 0.216 * D, C), 0.088 * D, 0.088 * D, sides=16)
    cyl(B, MLIGHT, V(C, 0.214 * D, C), V(C, 0.300 * D, C), 0.045 * D, 0.045 * D, sides=12)
    cyl(B, MDARK, V(C, 0.288 * D, C), V(C, 0.300 * D, C), 0.060 * D, 0.060 * D, sides=12)

    # ---- 4) CV axle: inner joint at the cell centre + rubber boot + shaft
    sphere(B, DEVICE, V(C, 0.070 * D, C), 0.065 * D, seg=12, rings=6)
    cyl(B, MDARK, V(C, 0.085 * D, C), V(C, 0.100 * D, C), 0.058 * D, 0.058 * D, sides=12)
    cyl(B, RUBBER, V(C, 0.100 * D, C), V(C, 0.185 * D, C), 0.075 * D, 0.036 * D, sides=14, caps=(True, False))
    cyl(B, MLIGHT, V(C, 0.180 * D, C), V(C, 0.216 * D, C), 0.034 * D, 0.034 * D, sides=10)

    # ---- 5) upper wishbone (A-arm): two inner pivots on rail brackets -> upper ball joint
    U = V(C + 0.05 * D, 0.176 * D, C + 0.305 * D)
    P1 = V(C + 0.25 * D, 0.130 * D, zt - 0.028 * D)
    P2 = V(C - 0.235 * D, 0.130 * D, zt - 0.028 * D)
    for P in (P1, P2):
        abox(B, MDARK, P[0] - 0.042 * D, P[0] + 0.042 * D, 0.072 * D, 0.188 * D, zt - 0.058 * D, zt, bevel=0.9)
        cyl(B, MLIGHT, V(P[0] - 0.052 * D, P[1], P[2]), V(P[0] + 0.052 * D, P[1], P[2]), 0.024 * D, 0.024 * D, sides=10)
        beam(B, MDARK, P, U, w=0.050 * D, h=0.042 * D, bevel=1.0, up=(0.0, 0.0, 1.0))
    sphere(B, MLIGHT, U, 0.040 * D, seg=12, rings=6)

    # ---- 6) lower trailing wishbone: pivot on the strut foot -> lower ball joint (two legs + brace + ball joint)
    LB = V(C - 0.330 * D, 0.112 * D, C - 0.310 * D)
    L = V(C + 0.015 * D, 0.176 * D, C - 0.305 * D)
    beam(B, MDARK, LB, L, w=0.062 * D, h=0.050 * D, bevel=1.2, up=(0.0, 0.0, 1.0))
    LB2 = V(C - 0.330 * D, 0.132 * D, C - 0.290 * D)
    L2 = V(C + 0.015 * D, 0.188 * D, C - 0.295 * D)
    beam(B, MDARK, LB2, L2, w=0.040 * D, h=0.034 * D, bevel=0.8, up=(0.0, 0.0, 1.0))
    cyl(B, MLIGHT, V(LB[0] - 0.030 * D, LB[1], LB[2]), V(LB[0] + 0.030 * D, LB[1], LB[2]), 0.036 * D, 0.036 * D, sides=10)
    sphere(B, MLIGHT, L, 0.042 * D, seg=12, rings=6)

    # ---- 7) coil-over: top eye under the rail -> bottom clevis on the lower arm
    T = V(C, 0.150 * D, zt - 0.020 * D)
    Bm = V(C + 0.070 * D, 0.150 * D, C - 0.285 * D)
    a = T - Bm
    Ls = float(np.linalg.norm(a))
    a = a / Ls
    abox(B, MDARK, T[0] - 0.075 * D, T[0] + 0.075 * D, 0.078 * D, 0.192 * D, zt - 0.045 * D, zt, bevel=1.0)   # top mount bracket
    cyl(B, MLIGHT, T + V(-0.058 * D, 0.0, 0.0), T + V(0.058 * D, 0.0, 0.0), 0.036 * D, 0.036 * D, sides=12)     # top eye
    obox(B, MDARK, Bm, (0.11 * D, 0.085 * D, 0.085 * D), E3, bevel=1.0)                                          # bottom clevis
    cyl(B, MDARK, Bm, Bm + a * (Ls * 0.50), 0.033 * D, 0.033 * D, sides=14)                                      # damper body
    cyl(B, MDARK, Bm + a * (Ls * 0.48), Bm + a * (Ls * 0.53), 0.037 * D, 0.037 * D, sides=14)                    # damper seal
    cyl(B, MORANGE, Bm + a * (Ls * 0.03), Bm + a * (Ls * 0.10), 0.044 * D, 0.044 * D, sides=14)                  # orange collar
    cyl(B, MLIGHT, Bm + a * (Ls * 0.50), T, 0.020 * D, 0.020 * D, sides=10)                                      # piston rod
    for sq in (0.135, 0.855):
        c = Bm + a * (Ls * sq)
        cyl(B, DEVICE, c - a * (Ls * 0.020), c + a * (Ls * 0.020), 0.066 * D, 0.066 * D, sides=18)              # spring seats
    helix(B, MORANGE, Bm + a * (Ls * 0.165), Bm + a * (Ls * 0.825), 0.047 * D, 0.011 * D, cfg["coils"], cfg["cpts"], sides=cfg["csides"])
    return B


# =============================================================================================
# 3. track dynamic parts (centred at origin, axle Y, width 100 cm)
# =============================================================================================

def build_trackpad() -> Builder:
    """Belt link centred at origin: X = 24 (pitch), Y = 100, Z = 8; +Z outer ground face (grouser), -Z inner face (horn)."""
    B = Builder("trackpad")
    abox(B, RUBBER, -12.0, 12.0, -50.0, 50.0, -1.6, 2.2, bevel=0.8)       # pad body
    abox(B, MDARK, -2.8, 2.8, -49.4, 49.4, 2.2, 4.0, bevel=0.35)          # grouser bar (+Z, outer face)
    abox(B, MDARK, -3.4, 3.4, -3.2, 3.2, -4.0, -1.6, bevel=0.6)          # guide horn (-Z, inner face)
    return B


def build_trackroller() -> Builder:
    """Road wheel radius 24 cm, axis Y, width 100 centred origin; two tire halves with a centre groove for the guide horn."""
    B = Builder("trackroller")
    for sy in (-1, 1):
        tube(B, RUBBER, V(0, sy * 5.0, 0), V(0, sy * 50.0, 0), 24.0, 15.0, sides=20)
        cyl(B, DEVICE, V(0, sy * 6.0, 0), V(0, sy * 46.0, 0), 14.5, sides=14)
        cyl(B, MLIGHT, V(0, sy * 44.0, 0), V(0, sy * 49.0, 0), 7.5, sides=12)
    cyl(B, MORANGE, V(0, -10.0, 0), V(0, 10.0, 0), 9.0, sides=12)
    return B


def build_tracksprocket() -> Builder:
    """Drive sprocket radius 34 cm, axis Y, width 100 centred origin, 12 teeth x 2 rows."""
    B = Builder("tracksprocket")
    cyl(B, DEVICE, V(0, -46.0, 0), V(0, 46.0, 0), 20.0, sides=20)             # central drum
    for sy in (-1, 1):
        cyl(B, METAL, V(0, sy * 16.0, 0), V(0, sy * 47.0, 0), 26.0, sides=20)  # tooth root ring
        for k in range(12):
            th = k * math.pi / 6.0
            radial_box(B, MDARK, 0.0, 0.0, sy * 31.5, th, 26.5, 34.0, 24.0, 7.6, bevel=0.0)
        cyl(B, MORANGE, V(0, sy * 48.8, 0), V(0, sy * 50.0, 0), 5.5, sides=12)  # orange hub caps (reach +-50)
    cyl(B, MLIGHT, V(0, -48.8, 0), V(0, 48.8, 0), 8.0, sides=12)              # hub
    mn, mx = bounds(B)
    rmax = max(abs(mn[0]), abs(mx[0]), abs(mn[2]), abs(mx[2]))
    s = 34.0 / rmax
    scale_builder(B, s, 1.0, s)
    mn, mx = bounds(B)
    translate_builder(B, -0.5 * (mn + mx))
    return B


def build_trackidler() -> Builder:
    """Idler wheel radius 28 cm, axis Y, width 100 centred origin."""
    B = Builder("trackidler")
    for sy in (-1, 1):
        cyl(B, MDARK, V(0, sy * 15.0, 0), V(0, sy * 46.0, 0), 28.0, sides=24)
        cyl(B, MLIGHT, V(0, sy * 38.0, 0), V(0, sy * 48.0, 0), 10.5, sides=16)
        cyl(B, MORANGE, V(0, sy * 48.0, 0), V(0, sy * 50.0, 0), 6.5, sides=12)
    cyl(B, DEVICE, V(0, -40.0, 0), V(0, 40.0, 0), 17.0, sides=16)
    return B


# =============================================================================================
# 4. tracks: static frame (housing only) + full preview assembly (cell space, L x W x 100 cm)
# =============================================================================================

TRACK_CFG = {
    "1x5": dict(L=500.0, W=100.0, rollers=3, ribs=2),
    "2x9": dict(L=900.0, W=200.0, rollers=5, ribs=3),
    "3x16": dict(L=1600.0, W=300.0, rollers=8, ribs=6),
}
HULL_LEN = 34.0            # end hulls occupy x in [0, 34] and [L-34, L]
SPROCKET_X, SPROCKET_Z = 80.0, 42.0
IDLER_DX, IDLER_Z = 74.0, 36.0
ROLLER_Z = 32.0
PAD_PITCH = 24.0
PAD_R = 4.0                # pad half thickness (Z = 8)
SPROCKET_PAD_R = 34.0 + PAD_R   # 38: belt centreline radius around the sprocket (pad inner face on tooth tips)
IDLER_PAD_R = 28.0 + PAD_R      # 32


def track_pivots(L: float):
    return (SPROCKET_X, SPROCKET_Z), (L - IDLER_DX, IDLER_Z)


def build_track_frame_into(B: Builder, L: float, W: float, cfg: dict):
    # ---- top deck slab (z 91.5..97), full footprint L x W
    abox(B, METAL, 0.0, L, 0.0, W, 91.5, 97.0, bevel=2.2)
    # orange edge trims along both deck sides
    ew = max(4.0, 0.045 * W)
    for y0, y1 in ((0.6, 0.6 + ew), (W - 0.6 - ew, W - 0.6)):
        abox(B, MORANGE, 0.035 * L, 0.965 * L, y0, y1, 97.0, 98.2, bevel=0.4)
    # mounting plates (z 97..100) near both ends + flush bolts at z = 100
    pw = 0.04 * L
    for xc in (0.10 * L, 0.90 * L):
        abox(B, MLIGHT, xc - pw, xc + pw, 0.10 * W, 0.90 * W, 97.0, 100.0, bevel=1.0)
        for fy in (0.26, 0.74):
            for fx in (-0.48, 0.48):
                bolt_in(B, V(xc + fx * pw, fy * W, 100.0), Z3, r=max(1.5, 0.014 * W), h=2.6, slot=MDARK)
    # transverse cross members between the plates (z 97..100) with orange top markers
    nrib = cfg["ribs"]
    x_lo, x_hi = 0.16 * L, 0.84 * L
    for i in range(nrib):
        xc = x_lo + (x_hi - x_lo) * (i / max(1, nrib - 1)) if nrib > 1 else 0.5 * L
        abox(B, DEVICE, xc - 7.0, xc + 7.0, 1.4, W - 1.4, 97.0, 100.0, bevel=1.0)
        abox(B, MORANGE, xc - 2.5, xc + 2.5, 0.5 * W - 12.0, 0.5 * W + 12.0, 99.3, 100.0, bevel=0.2)
    # ---- end hulls (x in [1.5, 34] and [L-34, L-1.5]), solid prismatic housings
    yo0, yo1 = 1.6, W - 1.6
    rear = [(1.5, 24.0), (10.5, 10.0), (26.0, 8.0), (HULL_LEN, 16.0), (HULL_LEN, 91.5), (1.5, 91.5)]
    front = [(L - x, z) for x, z in rear][::-1]
    prism_xz(B, MDARK, rear, yo0, yo1, uv_scale=1.0)
    prism_xz(B, MDARK, front, yo0, yo1, uv_scale=1.0)
    # orange hazard end plates + dark service hatch + bolts on both ends (reach x = 0 / x = L)
    for sgn in (1.0, -1.0):
        x0, x1 = (0.0, 2.4) if sgn > 0 else (L - 2.4, L)
        abox(B, MORANGE, x0, x1, 0.14 * W, 0.86 * W, 46.0, 68.0, bevel=0.8)
        abox(B, DEVICE, x0, x1, 0.20 * W, 0.80 * W, 28.0, 42.0, bevel=0.6)
        xb = 0.0 if sgn > 0 else L - 2.6
        for fy in (0.20, 0.80):
            for fz in (32.0, 62.0):
                cyl(B, MLIGHT, V(xb, fy * W, fz), V(xb + 2.6, fy * W, fz), max(1.4, 0.012 * W), sides=6)
    # diagonal orange hazard stripes on the hull side faces (both sides, both ends)
    for sgn_x, xc, ang in ((1.0, 17.75, 32.0), (-1.0, L - 17.75, -32.0)):
        Rr = S.rot_y(ang)
        for zc in (38.0, 53.0, 68.0):
            for yc in (1.15, W - 1.15):
                obox(B, MORANGE, V(xc, yc, zc), (26.0, 1.5, 5.5), Rr, bevel=0.35)


def build_track_frame(L: float, W: float, cfg: dict) -> Builder:
    B = Builder("trackframe")
    build_track_frame_into(B, L, W, cfg)
    return B


def loop_geometry(L: float, lift: float = 0.0):
    """Belt centreline loop: bottom run (pad centre z = 4 + lift) -> idler arc -> top tangent -> sprocket arc.
    Returns (total length, pose(s) -> (xz position, unit tangent)). Outward normal = (t.z, -t.x)."""
    (sx, sz0), (ix, iz0) = track_pivots(L)
    sz, iz = sz0 + lift, iz0 + lift
    rs, ri = SPROCKET_PAD_R, IDLER_PAD_R
    dx = ix - sx
    a = 12.0 * dx / (36.0 + dx * dx)            # upper external tangent normal (solves u.(ci-cs) = rs-ri = 6)
    b = (dx * dx - 36.0) / (dx * dx + 36.0)
    u = V(a, b)
    ps = V(sx, sz) + rs * u
    pi = V(ix, iz) + ri * u
    phi = math.atan2(b, a)
    lb = ix - sx
    li = ri * (phi + 0.5 * math.pi)
    lt = float(np.linalg.norm(ps - pi))
    ls = rs * (1.5 * math.pi - phi)
    total = lb + li + lt + ls

    def pose(s):
        s = s % total
        if s < lb:
            return V(sx + s, 4.0 + lift), V(1.0, 0.0)
        s -= lb
        if s < li:
            ang = -0.5 * math.pi + s / ri
            return V(ix + ri * math.cos(ang), iz + ri * math.sin(ang)), V(-math.sin(ang), math.cos(ang))
        s -= li
        if s < lt:
            t = (ps - pi) / lt
            return pi + t * s, t
        s -= lt
        ang = phi + s / rs
        return V(sx + rs * math.cos(ang), sz + rs * math.sin(ang)), V(-math.sin(ang), math.cos(ang))

    return total, pose


# pad outline sample points (local X, Z) used to compute the lowest belt point before placing the loop
PAD_PROBE_XZ = [(-12.0, -1.6), (12.0, -1.6), (-12.0, 2.2), (12.0, 2.2), (-2.8, 4.0), (2.8, 4.0), (-3.4, -4.0), (3.4, -4.0)]


def pad_layout(L: float, W: float, lift: float = 0.0):
    """Returns (n_pads, pitch, [ (R, t) ... ]) for every belt pad of the preview assembly."""
    total, pose = loop_geometry(L, lift)
    n_pads = int(round(total / PAD_PITCH))
    pitch = total / n_pads
    out = []
    for k in range(n_pads):
        p, t = pose((k + 0.5) * pitch)
        X = V(t[0], 0.0, t[1])
        Z = V(t[1], 0.0, -t[0])           # outward normal
        Y = np.cross(Z, X)
        R = np.stack([X, Y, Z], axis=1)
        out.append((R, V(p[0], W * 0.5, p[1])))
    return n_pads, pitch, out


def build_track_preview(L: float, W: float, cfg: dict, padB: Builder, rollerB: Builder, sprocketB: Builder, idlerB: Builder) -> Builder:
    B = Builder("track")
    build_track_frame_into(B, L, W, cfg)
    n_pads, pitch, pads0 = pad_layout(L, W, 0.0)
    # lowest belt corner on the arcs can dip a fraction of a cm below the tangent line (polygon effect):
    # lift the whole loop (pads, sprocket, idler, rollers) so the lowest point sits exactly on z = 0
    zmin = 0.0
    for R, t in pads0:
        for lx, lz in PAD_PROBE_XZ:
            z = t[2] + R[2, 0] * lx + R[2, 2] * lz
            zmin = min(zmin, z)
    lift = max(0.0, -zmin)
    _, _, pads = pad_layout(L, W, lift)
    yscale = W / 100.0
    for R, t in pads:
        place(B, padB, R, t, scale=(1.0, yscale, 1.0))
    n_w = int(round(W / 100.0))
    ys = [W * 0.5 + (k - 0.5 * (n_w - 1)) * 100.0 for k in range(n_w)]
    (sx, sz), (ix, iz) = track_pivots(L)
    for y in ys:
        place(B, sprocketB, None, V(sx, y, sz + lift))
        place(B, idlerB, None, V(ix, y, iz + lift))
    x0, x1 = sx + 66.0, ix - 60.0
    nr = cfg["rollers"]
    for i in range(nr):
        x = x0 + (x1 - x0) * (i / (nr - 1)) if nr > 1 else 0.5 * (x0 + x1)
        for y in ys:
            place(B, rollerB, None, V(x, y, ROLLER_Z + lift))
    B.pad_meta = dict(lift=lift, n_pads=n_pads, pads=pads)
    return B


# =============================================================================================
# validation
# =============================================================================================

def check_palette(B, problems):
    for slot, *_ in B.arrays():
        if slot not in PALETTE:
            problems.append(f"slot {slot} is not an existing MI_Con_* palette name")


def validate_wheel(B, D, problems):
    R = 0.5 * D
    W = 0.55 * D
    mn, mx = bounds(B)
    tol = 0.06
    if abs(mn[0] + R) > tol or abs(mx[0] - R) > tol or abs(mn[2] + R) > tol or abs(mx[2] - R) > tol:
        problems.append(f"wheel {D}: diameter bounds X/Z {mn[0]:.2f}..{mx[0]:.2f} / {mn[2]:.2f}..{mx[2]:.2f} != +-{R}")
    if abs(mn[1] + 0.5 * W) > tol or abs(mx[1] - 0.5 * W) > tol:
        problems.append(f"wheel {D}: width bounds Y {mn[1]:.2f}..{mx[1]:.2f} != +-{0.5 * W}")
    tris = B.tri_count()
    if not (2000 <= tris <= 6000):
        problems.append(f"wheel {D}: tris {tris} outside 2000..6000")


def validate_wheelsusp(B, D, problems):
    C = 0.5 * D
    mn, mx = bounds(B)
    if min(mn) < -0.05 or max(mx) > D + 0.05:
        problems.append(f"wheelsusp {D}: bounds outside 0..{D} cell: {mn} .. {mx}")
    if abs(mx[2] - D) > 0.05:
        problems.append(f"wheelsusp {D}: top mounting face does not reach z = D ({mx[2]:.2f})")
    # clearance for the dynamic wheel: tire volume = |y - D/2| <= 0.275D and radius <= 0.5D around (D/2, D/2) in XZ
    pts = np.concatenate([all_points(B), centroid_points(B)])
    m = 0.25
    # (the concentric axle stub / hub flange inside the wheel hub bore, r < 0.11*D, is allowed: it sits in the hollow hub)
    in_band = np.abs(pts[:, 1] - C) < (0.275 * D - m)
    r_xz = np.hypot(pts[:, 0] - C, pts[:, 2] - C)
    bad = in_band & (r_xz < (0.5 * D - m)) & (r_xz > 0.11 * D)
    if int(bad.sum()) > 0:
        q = pts[bad][0]
        problems.append(f"wheelsusp {D}: {int(bad.sum())} points intrude into the tire volume, e.g. ({q[0]:.2f}, {q[1]:.2f}, {q[2]:.2f})")
    tris = B.tri_count()
    if not (2500 <= tris <= 6000):
        problems.append(f"wheelsusp {D}: tris {tris} outside 2500..6000")


def validate_track_frame(B, L, W, problems):
    mn, mx = bounds(B)
    if mn[0] < -0.05 or mn[1] < -0.05 or mn[2] < -0.05 or mx[0] > L + 0.05 or mx[1] > W + 0.05 or mx[2] > 100.05:
        problems.append(f"trackframe {L}x{W}: bounds outside cell: {mn} .. {mx}")
    if abs(mx[2] - 100.0) > 0.05 or abs(mx[0] - L) > 0.05 or abs(mx[1] - W) > 0.05:
        problems.append(f"trackframe {L}x{W}: bounds do not reach the cell top/size: {mx}")
    pts = np.concatenate([all_points(B), centroid_points(B)])
    # belt loop silhouette: x in [35, L-35], z in [0, 90] must stay free
    inside = (pts[:, 0] > HULL_LEN + 0.3) & (pts[:, 0] < L - HULL_LEN - 0.3) & (pts[:, 2] < 90.5)
    if int(inside.sum()) > 0:
        q = pts[inside][0]
        problems.append(f"trackframe {L}x{W}: {int(inside.sum())} housing points inside the belt loop silhouette, e.g. ({q[0]:.2f}, {q[1]:.2f}, {q[2]:.2f})")


def validate_track_preview(B, L, W, problems):
    mn, mx = bounds(B)
    # belt lowest point sits on z = 0..0.2 (loop lifted by the polygon effect of arc pads), hull/deck reach x = 0..L, y = 0..W, z = 100
    if abs(mn[0]) > 0.06 or abs(mn[1]) > 0.06 or mn[2] < -0.06 or mn[2] > 0.30 or abs(mx[0] - L) > 0.06 or abs(mx[1] - W) > 0.06 or abs(mx[2] - 100.0) > 0.06:
        problems.append(f"track_preview: bounds {mn.round(2).tolist()}..{mx.round(2).tolist()} != [0,0..0.3]..[{L},{W},100]")
    if B.tri_count() > 45000:
        problems.append(f"track_preview: tris {B.tri_count()} > 45000")
    # belt pads must keep clear of the static hulls (x <= 34 / x >= L-34) and the deck (z >= 91.5)
    meta = getattr(B, "pad_meta", None)
    if meta:
        lo_x, hi_x, hi_z, bad = 1e9, -1e9, -1e9, 0
        for R, t in meta["pads"]:
            for lx, lz in PAD_PROBE_XZ:
                for ly in (-50.0, 50.0):
                    p = R @ V(lx, ly * W / 100.0, lz) + t
                    lo_x = min(lo_x, p[0]); hi_x = max(hi_x, p[0]); hi_z = max(hi_z, p[2])
                    if p[0] < HULL_LEN + 0.5 or p[0] > L - HULL_LEN - 0.5 or p[2] > 90.5:
                        bad += 1
        B.pad_meta["bounds_x"] = [round(lo_x, 2), round(hi_x, 2)]
        B.pad_meta["max_z"] = round(hi_z, 2)
        if bad:
            problems.append(f"track_preview: {bad} belt pad points hit the hull/deck (belt x {lo_x:.1f}..{hi_x:.1f}, z max {hi_z:.1f})")


def validate_box_centred(B, R, W, zmin, zmax, lo, hi, label, problems):
    mn, mx = bounds(B)
    tol = 0.06
    exp_mn = [-R, -0.5 * W, zmin]
    exp_mx = [R, 0.5 * W, zmax]
    for i in range(3):
        if abs(mn[i] - exp_mn[i]) > tol or abs(mx[i] - exp_mx[i]) > tol:
            problems.append(f"{label}: bounds {mn.round(2).tolist()}..{mx.round(2).tolist()} != {exp_mn}..{exp_mx}")
            break
    tris = B.tri_count()
    if not (lo <= tris <= hi):
        problems.append(f"{label}: tris {tris} outside {lo}..{hi}")


# =============================================================================================
# build all
# =============================================================================================

def build_all():
    """Returns list of (spec, Builder)."""
    out = []
    padB = build_trackpad()
    rollerB = build_trackroller()
    sprocketB = build_tracksprocket()
    idlerB = build_trackidler()

    for n in WHEEL_SIZES:
        D = 100.0 * n
        cfg = WHEEL_CFG[n]
        B = build_wheel(D, cfg)
        out.append((dict(
            asset=f"SM_Con_wheel_{n}", family="wheel", kind="wheel_dynamic",
            desc=(f"Dynamic wheel {n}x{n} (diameter {D:.0f} cm, width {0.55 * D:.0f} cm): rubber tire with {cfg['lugs'] * 2} chunky tread lugs "
                  f"in two staggered rows, rounded shoulders, orange sidewall rings, recessed steel rim with {cfg['spokes']} spokes, hub, "
                  f"lug nuts, brake disc. Origin at wheel centre, axle along Y, spins around Y."),
            cell_cm=None, collision="box", nanite_requested=False,
            checks=dict(kind="wheel_dynamic", diameter_cm=D, radius_cm=0.5 * D, width_cm=0.55 * D, origin="wheel_centre", axis="Y"),
        ), B))

    for n in WHEEL_SIZES:
        D = 100.0 * n
        B = build_wheelsusp(D, SUSP_CFG[n])
        out.append((dict(
            asset=f"SM_Con_wheelsusp_{n}", family="wheel_suspension", kind="wheel_suspension",
            desc=(f"Static wheel suspension mount {n}x{n} in cell space (0..{D:.0f} cm): ceiling subframe with two side rails and two end cross "
                  f"beams, rear drop strut, upper A-arm + lower trailing wishbone, steering knuckle/hub carrier at the cell centre (beside the "
                  f"tire), hub flange + CV axle with rubber boot and inner joint, orange coil-over spring ({SUSP_CFG[n]['coils']} coils) with "
                  f"dark damper and piston rod. Clear of the dynamic wheel volume."),
            cell_cm=[D, D, D], collision="box", nanite_requested=False,
            checks=dict(kind="wheel_suspension", cell_cm=D, wheel_centre_cm=[0.5 * D, 0.5 * D, 0.5 * D], origin="cell_min_corner"),
        ), B))

    for tag, cfg in TRACK_CFG.items():
        L, W = cfg["L"], cfg["W"]
        B = build_track_preview(L, W, cfg, padB, rollerB, sprocketB, idlerB)
        out.append((dict(
            asset=f"SM_Con_track_{tag}", family="track_preview", kind="track_preview",
            desc=(f"Full caterpillar track preview assembly {tag} ({L:.0f}x{W:.0f}x100 cm) in cell space: housing frame (deck + end hulls), "
                  f"closed rubber belt with steel grousers and guide horns, {cfg['rollers']} road wheels, drive sprocket (r=34), idler (r=28). "
                  f"Preview / icon mesh only (the structure actor uses SM_Con_trackframe_{tag} + dynamic parts)."),
            cell_cm=[L, W, 100.0], collision="box", nanite_requested=True,
            checks=dict(kind="track_preview", L_cm=L, W_cm=W, H_cm=100.0, origin="cell_min_corner"),
        ), B))

    for tag, cfg in TRACK_CFG.items():
        L, W = cfg["L"], cfg["W"]
        B = build_track_frame(L, W, cfg)
        out.append((dict(
            asset=f"SM_Con_trackframe_{tag}", family="track_frame", kind="track_frame",
            desc=(f"Static caterpillar housing {tag} ({L:.0f}x{W:.0f}x100 cm) in cell space: top deck (z 91.5..100) with mounting plates, "
                  f"flush bolts and transverse cross members, end hulls with orange hazard plates and stripes. Belt loop silhouette "
                  f"(x {HULL_LEN + 1:.0f}..{L - HULL_LEN - 1:.0f}, z 0..90) left free for the dynamic belt/rollers/sprocket/idler."),
            cell_cm=[L, W, 100.0], collision="box", nanite_requested=False,
            checks=dict(kind="track_frame", L_cm=L, W_cm=W, H_cm=100.0, origin="cell_min_corner", belt_free_x=[HULL_LEN + 1.0, L - HULL_LEN - 1.0], belt_free_z=[0.0, 90.0]),
        ), B))

    out.append((dict(
        asset="SM_Con_trackpad", family="track_pad", kind="track_pad",
        desc="Belt link centred at origin: 24 cm pitch (X) x 100 cm (Y, scaled by the actor to the track width) x 8 cm (Z); rubber pad body, steel grouser bar on +Z (outer ground face), guide horn on -Z (inner face).",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_pad", size_cm=[24.0, 100.0, 8.0], origin="centre", outer_face="+Z"),
    ), padB))

    out.append((dict(
        asset="SM_Con_trackroller", family="track_roller", kind="track_roller",
        desc="Road wheel radius 24 cm, axis Y, width 100 cm centred origin: two rubber tire halves with a centre groove for the belt guide horn, steel webs, hub caps and orange centre drum.",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_roller", radius_cm=24.0, width_cm=100.0, origin="centre", axis="Y"),
    ), rollerB))

    out.append((dict(
        asset="SM_Con_tracksprocket", family="track_sprocket", kind="track_sprocket",
        desc="Drive sprocket radius 34 cm, axis Y, width 100 cm centred origin: steel drum, two toothed rings with 12 teeth each, hub with orange caps.",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_sprocket", radius_cm=34.0, width_cm=100.0, teeth=12, origin="centre", axis="Y"),
    ), sprocketB))

    out.append((dict(
        asset="SM_Con_trackidler", family="track_idler", kind="track_idler",
        desc="Idler wheel radius 28 cm, axis Y, width 100 cm centred origin: twin steel discs, central drum, hub bosses with orange caps.",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_idler", radius_cm=28.0, width_cm=100.0, origin="centre", axis="Y"),
    ), idlerB))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="", help="comma separated asset names (debug)")
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    only = [s.strip() for s in args.only.split(",") if s.strip()]
    t0 = time.time()
    specs_out = []
    all_problems = []
    for spec, B in build_all():
        name = spec["asset"]
        if only and name not in only:
            continue
        problems = []
        check_palette(B, problems)
        mn, mx = bounds(B)
        size = mx - mn
        tris = B.tri_count()
        stats = digest_slots(B)
        slots = [s for s, *_ in B.arrays()]
        kind = spec["checks"]["kind"]
        if kind == "wheel_dynamic":
            validate_wheel(B, spec["checks"]["diameter_cm"], problems)
        elif kind == "wheel_suspension":
            validate_wheelsusp(B, spec["checks"]["cell_cm"], problems)
        elif kind == "track_frame":
            validate_track_frame(B, spec["checks"]["L_cm"], spec["checks"]["W_cm"], problems)
        elif kind == "track_preview":
            validate_track_preview(B, spec["checks"]["L_cm"], spec["checks"]["W_cm"], problems)
            meta = getattr(B, "pad_meta", None)
            if meta:
                spec["checks"]["pads"] = meta["n_pads"]
                spec["checks"]["loop_lift_cm"] = round(meta["lift"], 3)
                spec["checks"]["belt_bounds_x_cm"] = meta.get("bounds_x")
                spec["checks"]["belt_max_z_cm"] = meta.get("max_z")
        elif kind == "track_pad":
            validate_box_centred(B, 12.0, 100.0, -4.0, 4.0, 80, 200, "track_pad", problems)
        elif kind == "track_roller":
            validate_box_centred(B, 24.0, 100.0, -24.0, 24.0, 400, 900, "track_roller", problems)
        elif kind == "track_sprocket":
            validate_box_centred(B, 34.0, 100.0, -34.0, 34.0, 300, 700, "track_sprocket", problems)
        elif kind == "track_idler":
            validate_box_centred(B, 28.0, 100.0, -28.0, 28.0, 250, 600, "track_idler", problems)

        arrs = B.arrays()
        doc, gstats = build_gltf(name, arrs, extras={"family": spec["family"], "kind": kind, "stage": "5.6", "desc": spec["desc"]},
                                 previews=S.GLTF_PREVIEW, emissives={})
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = validate_gltf(path)
        if chk["errors"] or chk["tris"] != tris:
            problems.append(f"gltf validation: {chk['errors']} tris {chk['tris']} vs {tris}")
        spec_out = {
            "asset": name, "file": f"{name}.gltf", "family": spec["family"], "kind": kind, "desc": spec["desc"],
            "cell_cm": spec["cell_cm"], "collision": spec["collision"], "nanite_requested": bool(spec["nanite_requested"] and tris > 2000),
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(v), 2) for v in size],
                          "centre": [round(float(v), 2) for v in 0.5 * (mn + mx)]},
            "checks": spec["checks"],
            "gltf_bytes": path.stat().st_size,
        }
        specs_out.append(spec_out)
        print(f"[veh] {name:24s} tris {tris:6d}  bounds ({mn[0]:7.2f},{mn[1]:7.2f},{mn[2]:7.2f})..({mx[0]:7.2f},{mx[1]:7.2f},{mx[2]:7.2f})  "
              f"slots {len(slots)}  nanite={spec_out['nanite_requested']}")
        print(f"[veh]   tris by slot: {stats}")
        if problems:
            print(f"[veh]   PROBLEMS {name}:")
            for p in problems:
                print("     -", p)
            all_problems.extend([f"{name}: {p}" for p in problems])

    manifest_path = out_dir / "manifest_vehicles.json"
    if not only:
        manifest = {
            "generator": "gen_vehicle_assets.py",
            "stage": "5.6",
            "units": "glTF metres, +Y up (authoring cm: +X forward / rolling direction, +Y right, +Z up); wheel/track dynamic parts centred at origin with axle along Y, cell meshes pivot at cell min corner",
            "meshes": specs_out,
        }
        manifest_path.write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[veh] {len(specs_out)} meshes -> {out_dir} in {time.time() - t0:.2f}s")
    if all_problems:
        print("[veh] VALIDATION PROBLEMS:")
        for p in all_problems:
            print("   -", p)
        raise SystemExit(1)
    print("[veh] validation OK")


if __name__ == "__main__":
    main()
