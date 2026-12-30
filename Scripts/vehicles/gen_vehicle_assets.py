#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.9 (Agent VEH-MODELS) - detailed vehicle block mesh generator (glTF 2.0, CC0, deterministic).

Rebuilds the 16 Stage 5.6 vehicle meshes (wheels with suspension, caterpillar tracks and their dynamic parts) with
much richer hard-surface geometry while keeping the Stage 5.6 geometry contract EXACTLY (see Docs/STAGE_5_6_VEHICLE_ASSETS.md
and Docs/STAGE_5_9_VEHICLE_MODELS.md):
    centimetres, +X forward (rolling direction), +Y right, +Z up.
    * SM_Con_wheel_{1,3,5}      DYNAMIC wheel, origin at wheel centre, axle along Y, diameter 100/300/500 cm,
                                width 0.55*D, bounds (-D/2,-0.275D,-D/2)..(D/2,0.275D,D/2) exact.
    * SM_Con_wheelsusp_{1,3,5}  STATIC suspension in cell space (pivot = cell min corner, inside 0..D, top face z=D),
                                zero geometry inside the tire cylinder except the concentric axle stub/hub flange
                                (r <= 0.088*D, y up to 0.30*D).
    * SM_Con_track_{1x5,2x9,3x16}       FULL preview assembly in cell space (L x W x 100 cm, pivot min corner).
    * SM_Con_trackframe_{1x5,2x9,3x16}  STATIC housing only (deck + end hulls in x [0,34] / [L-34,L]); belt loop
                                        silhouette x [35, L-35], z [0,90] stays completely free.
    * SM_Con_trackpad       belt link centred at origin: X = 24 (pitch), Y = 100, Z = 8 (+Z outer grouser, -Z horn).
    * SM_Con_trackroller    road wheel radius 24 cm, axis Y, width 100 centred origin (centre groove for guide horn).
    * SM_Con_tracksprocket  drive sprocket radius 34 cm, axis Y, width 100, 12 teeth x 2 rows.
    * SM_Con_trackidler     idler wheel radius 28 cm, axis Y, width 100 (centre groove, rubber rim, dished discs).

Material slots are the existing construction slot names (MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal,
Rubber, Copper, LED_*) -> imported 1:1 onto the existing /Game/Construction/Materials/MI_Con_* instances.

Usage: python Scripts/vehicles/gen_vehicle_assets.py [--out DIR] [--only NAME[,NAME...]]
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
    Builder, V, abox, obox, beam, cyl, tube, sphere, torus, sweep_tube, prism_xz, bolt_in, annulus,
    bounds, digest_slots, build_gltf, validate_gltf, emit_quad, emit_tri, planar_uv,
)

DEFAULT_OUT = ROOT / "SourceArt" / "Vehicles"

METAL, MDARK, MLIGHT, MORANGE = "MetalPanel", "MetalDark", "MetalLight", "MetalOrange"
DEVICE, RUBBER, COPPER = "DeviceMetal", "Rubber", "Copper"
LED_G, LED_O, LED_C, LED_R = "LED_Green", "LED_Orange", "LED_Cyan", "LED_Red"
PALETTE = [METAL, MDARK, MLIGHT, MORANGE, DEVICE, RUBBER, COPPER, LED_G, LED_O, LED_C, LED_R]

Y3 = V(0.0, 1.0, 0.0)
Z3 = V(0.0, 0.0, 1.0)
E3 = np.eye(3)
STAGE = "5.9"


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


def radial_box_tilt(B, slot, theta, r0, r1, y, y_len, tang_w, tilt_deg, bevel=0.5, cx=0.0, cz=0.0):
    """Radial box whose Y/tangential axes are rotated by tilt_deg around the radial axis (chevron lugs)."""
    c, s = math.cos(theta), math.sin(theta)
    radial = V(c, 0.0, s)
    tang = V(-s, 0.0, c)
    ph = math.radians(tilt_deg)
    yv = math.cos(ph) * Y3 + math.sin(ph) * tang
    tv = -math.sin(ph) * Y3 + math.cos(ph) * tang
    Rm = np.stack([radial, yv, tv], axis=1)
    rc = 0.5 * (r0 + r1)
    obox(B, slot, V(cx + rc * c, y, cz + rc * s), (r1 - r0, y_len, tang_w), Rm, bevel)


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


def revolve(B, slot, profile, seg, origin=(0.0, 0.0, 0.0), axis=(0.0, 1.0, 0.0), closed=False, phase=0.0, uv_scale=4.0):
    """Surface of revolution (smooth normals). profile = [(radius, height_along_axis), ...].
    Traverse the profile counter-clockwise in the (radius, height) plane for outward normals
    (e.g. outer surface bottom -> top, i.e. +height on the outside). r == 0 points become poles.
    tris = bands * seg * 2 (bands = len(profile) if closed else len(profile) - 1)."""
    o = np.asarray(origin, float)
    a, u, v = S._basis(np.asarray(axis, float))
    prof = np.asarray(profile, float)
    m = len(prof)
    nrm = np.zeros((m, 2))
    for i in range(m):
        if closed:
            t = prof[(i + 1) % m] - prof[(i - 1) % m]
        else:
            t = prof[min(i + 1, m - 1)] - prof[max(i - 1, 0)]
        ln = float(np.linalg.norm(t))
        if ln < 1e-12:
            t = np.array([0.0, 1.0])
            ln = 1.0
        nrm[i] = (t[1] / ln, -t[0] / ln)
    ang = phase + np.arange(seg + 1) * (2.0 * math.pi / seg)
    dirs = np.cos(ang)[:, None] * u[None, :] + np.sin(ang)[:, None] * v[None, :]
    sc = uv_scale / 100.0
    bands = m if closed else m - 1
    cum = np.zeros(m + 1)
    clen = np.zeros(m)
    for i in range(m):
        j = (i + 1) % m if closed else min(i + 1, m - 1)
        clen[i] = float(np.linalg.norm(prof[j] - prof[i]))
        if i + 1 < m:
            cum[i + 1] = cum[i] + clen[i]
    rmean = max(float(np.mean(prof[:, 0])), 1e-6)
    U = 2.0 * math.pi * rmean * sc
    for i in range(bands):
        i2 = (i + 1) % m
        r0, h0 = float(prof[i][0]), float(prof[i][1])
        r1, h1 = float(prof[i2][0]), float(prof[i2][1])
        nr0, nh0 = float(nrm[i][0]), float(nrm[i][1])
        nr1, nh1 = float(nrm[i2][0]), float(nrm[i2][1])
        v0 = cum[i] * sc
        v1 = v0 + clen[i] * sc
        base0 = o + a * h0
        base1 = o + a * h1
        for j in range(seg):
            j2 = j + 1
            u0 = U * j / seg
            u1 = U * (j + 1) / seg
            p00 = base0 + dirs[j] * r0
            p01 = base0 + dirs[j2] * r0
            p10 = base1 + dirs[j] * r1
            p11 = base1 + dirs[j2] * r1
            n00 = dirs[j] * nr0 + a * nh0
            n01 = dirs[j2] * nr0 + a * nh0
            n10 = dirs[j] * nr1 + a * nh1
            n11 = dirs[j2] * nr1 + a * nh1
            if r0 < 1e-7 and r1 < 1e-7:
                continue
            if r0 < 1e-7:
                P = np.array([p00, p11, p10])
                N = np.array([n00, n11, n10])
                UV = np.array([[0.5 * (u0 + u1), v0], [u1, v1], [u0, v1]])
                emit_tri(B, slot, P, N, UV, N[0] + N[1] + N[2])
            elif r1 < 1e-7:
                P = np.array([p00, p01, p10])
                N = np.array([n00, n01, n10])
                UV = np.array([[u0, v0], [u1, v0], [0.5 * (u0 + u1), v1]])
                emit_tri(B, slot, P, N, UV, N[0] + N[1] + N[2])
            else:
                P = np.array([p00, p01, p11, p10])
                N = np.array([n00, n01, n11, n10])
                UV = np.array([[u0, v0], [u1, v0], [u1, v1], [u0, v1]])
                emit_quad(B, slot, P, N, UV, N[0] + N[1] + N[2] + N[3])


def extrude_y(B, slot, poly_xz, y0, y1, uv_scale=1.0):
    """Flat-shaded extrusion of a star-shaped polygon (list of (x, z)) along Y from y0 to y1."""
    poly = np.asarray(poly_xz, float)
    n = len(poly)
    area = 0.5 * sum(poly[i][0] * poly[(i + 1) % n][1] - poly[(i + 1) % n][0] * poly[i][1] for i in range(n))
    if area < 0:
        poly = poly[::-1]
    c = poly.mean(axis=0)
    sc = uv_scale / 100.0
    for i in range(n):
        x0, z0 = poly[i]
        x1, z1 = poly[(i + 1) % n]
        ex, ez = x1 - x0, z1 - z0
        ln = math.hypot(ex, ez)
        if ln < 1e-9:
            continue
        nrm = np.array([ez / ln, 0.0, -ex / ln])
        P = np.array([[x0, y0, z0], [x1, y0, z1], [x1, y1, z1], [x0, y1, z0]])
        N = np.repeat(nrm[None, :], 4, axis=0)
        UV = planar_uv(P, nrm, sc)
        emit_quad(B, slot, P, N, UV, nrm)
    for yy, sy in ((y0, -1.0), (y1, 1.0)):
        nrm = np.array([0.0, sy, 0.0])
        ctr = np.array([c[0], yy, c[1]])
        for i in range(n):
            x0, z0 = poly[i]
            x1, z1 = poly[(i + 1) % n]
            P = np.array([ctr, [x0, yy, z0], [x1, yy, z1]])
            N = np.repeat(nrm[None, :], 3, axis=0)
            UV = planar_uv(P, nrm, sc)
            emit_tri(B, slot, P, N, UV, nrm)


def arc_plate_y(B, slot, y0, y1, r0, r1, a0, a1, steps=10, cx=0.0, cz=0.0, uv_scale=4.0):
    """Curved rectangular-section plate around the Y axis at (cx, cz): angle a0..a1 (from +X toward +Z), radius r0..r1,
    width y0..y1. Smooth radial normals on the curved faces, crisp side/end faces. tris = steps*8 + 4."""
    sc = uv_scale / 100.0
    angs = np.linspace(a0, a1, steps + 1)

    def pt(a, r, y):
        return np.array([cx + r * math.cos(a), y, cz + r * math.sin(a)])

    def rad(a):
        return np.array([math.cos(a), 0.0, math.sin(a)])

    def tang(a):
        return np.array([-math.sin(a), 0.0, math.cos(a)])

    for k in range(steps):
        a, b = float(angs[k]), float(angs[k + 1])
        ra, rb = rad(a), rad(b)
        # outer face
        P = np.array([pt(a, r1, y0), pt(b, r1, y0), pt(b, r1, y1), pt(a, r1, y1)])
        N = np.array([ra, rb, rb, ra])
        UV = np.stack([P[:, 0], P[:, 2]], axis=1) * sc
        emit_quad(B, slot, P, N, UV, ra + rb)
        # inner face
        P = np.array([pt(a, r0, y0), pt(b, r0, y0), pt(b, r0, y1), pt(a, r0, y1)])
        N = np.array([-ra, -rb, -rb, -ra])
        UV = np.stack([P[:, 0], P[:, 2]], axis=1) * sc
        emit_quad(B, slot, P, N, UV, -(ra + rb))
        # y0 / y1 side faces
        for yy, sy in ((y0, -1.0), (y1, 1.0)):
            P = np.array([pt(a, r0, yy), pt(b, r0, yy), pt(b, r1, yy), pt(a, r1, yy)])
            nrm = V(0.0, sy, 0.0)
            N = np.repeat(nrm[None, :], 4, axis=0)
            UV = np.array([[r0 * sc, 0.0], [r0 * sc, 1.0], [r1 * sc, 1.0], [r1 * sc, 0.0]])
            emit_quad(B, slot, P, N, UV, nrm)
    for a, sgn in ((a0, -1.0), (a1, 1.0)):
        nrm = tang(a) * sgn
        P = np.array([pt(a, r0, y0), pt(a, r1, y0), pt(a, r1, y1), pt(a, r0, y1)])
        N = np.repeat(nrm[None, :], 4, axis=0)
        UV = np.array([[r0 * sc, y0 * sc], [r1 * sc, y0 * sc], [r1 * sc, y1 * sc], [r0 * sc, y1 * sc]])
        emit_quad(B, slot, P, N, UV, nrm)


def hex_bolt(B, slot, base, axis, r, h, sides=6, sink=0.25, taper=0.85, phase=0.3):
    """Cheap hex bolt head: open base, capped tip. tris = sides*2 + sides (18 for a hex)."""
    a = np.asarray(axis, float)
    a = a / np.linalg.norm(a)
    b = np.asarray(base, float)
    cyl(B, slot, b - a * (h * sink), b + a * h, r, r * taper, sides=sides, caps=(False, True), phase=phase)


def bolt_circle(B, slot, center, axis, radius, n, r, h, phase=0.0, sides=6, sink=0.25, taper=0.85):
    """Circle of hex bolt heads on a plane perpendicular to `axis`; `center` = point on the surface, bolts stick out +axis."""
    a = np.asarray(axis, float)
    a = a / np.linalg.norm(a)
    _, u, v = S._basis(a)
    c = np.asarray(center, float)
    for k in range(n):
        th = phase + k * 2.0 * math.pi / n
        p = c + radius * (math.cos(th) * u + math.sin(th) * v)
        hex_bolt(B, slot, p, a, r, h, sides=sides, sink=sink, taper=taper)


def normalize_centred(B, rx, ry, rz=None):
    """Scale/translate a builder so its bounds become exactly (-rx..rx, -ry..ry, -rz..rz) and centre at the origin."""
    if rz is None:
        rz = rx
    mn, mx = bounds(B)
    translate_builder(B, -0.5 * (mn + mx))
    mn, mx = bounds(B)
    ex = 0.5 * (mx[0] - mn[0])
    ey = 0.5 * (mx[1] - mn[1])
    ez = 0.5 * (mx[2] - mn[2])
    scale_builder(B, rx / ex, ry / ey, rz / ez)


# =============================================================================================
# 1. wheels (dynamic, origin at wheel centre, axle Y, diameter D, width 0.55*D)
# =============================================================================================

WHEEL_SIZES = (1, 3, 5)
WHEEL_CFG = {
    1: dict(seg=40, rim_seg=32, lugs=12, spokes=8, nuts=6, ring_major=32, lock_bolts=12),
    3: dict(seg=52, rim_seg=40, lugs=16, spokes=10, nuts=8, ring_major=40, lock_bolts=14),
    5: dict(seg=60, rim_seg=44, lugs=20, spokes=10, nuts=8, ring_major=44, lock_bolts=16),
}


def build_wheel(D: float, cfg: dict) -> Builder:
    """Space-Engineers-style heavy off-road wheel, more detailed: chunky chevron tread (two rows + shoulder lugs),
    ribbed sidewall with orange accent ring, deep-dish rim with beadlock ring + bolt circle, 8/10 spokes,
    ventilated brake rotor, hub with lug nuts, centre cap and valve stems."""
    R = 0.5 * D
    B = Builder("wheel")
    seg = cfg["seg"]

    # --- 1) tire carcass: closed revolve around Y (smooth), ribbed sidewalls + rounded shoulders, carcass radius 0.974R
    half = [(0.575, -0.400), (0.640, -0.462), (0.700, -0.508), (0.735, -0.522), (0.762, -0.496),
            (0.792, -0.520), (0.836, -0.534), (0.880, -0.548), (0.922, -0.543), (0.950, -0.508),
            (0.966, -0.448), (0.972, -0.300), (0.974, 0.0)]
    tire = [(r * R, h * R) for r, h in half] + [(r * R, -h * R) for r, h in half[-2::-1]]
    revolve(B, RUBBER, tire, seg, closed=True)

    # --- 2) orange sidewall accent rings sitting in the sidewall groove
    for sy in (-1, 1):
        torus(B, MORANGE, V(0, sy * 0.514 * R, 0), Y3, 0.750 * R, 0.021 * R, seg_major=cfg["ring_major"], seg_minor=5)

    # --- 3) chunky chevron tread: two staggered rows of bevelled lugs + crisp shoulder lugs
    n = cfg["lugs"]
    tw = 0.58 * (2.0 * math.pi * 0.97 * R / n)
    for sy, ph, tilt in ((-1, 0.0, -13.0), (1, math.pi / n, 13.0)):
        for k in range(n):
            th = ph + k * 2.0 * math.pi / n
            radial_box_tilt(B, RUBBER, th, 0.944 * R, 1.000 * R, sy * 0.222 * R, 0.315 * R, tw, tilt, bevel=0.030 * R)
    tws = 0.52 * (2.0 * math.pi * 0.945 * R / n)
    for sy, ph, tilt in ((-1, math.pi / n, -13.0), (1, 0.0, 13.0)):
        for k in range(n):
            th = ph + k * 2.0 * math.pi / n
            radial_box_tilt(B, RUBBER, th, 0.900 * R, 0.980 * R, sy * 0.478 * R, 0.100 * R, tws, tilt, bevel=0.0)

    # --- 4) deep-dish steel rim barrel (closed revolve): outer flange lip r=0.592R at |y|=0.42..0.478R -> dish -> barrel r=0.505R
    rim = [(0.500, -0.420), (0.592, -0.420), (0.592, -0.478), (0.552, -0.490), (0.522, -0.462),
           (0.505, -0.300), (0.505, 0.300), (0.522, 0.462), (0.552, 0.490), (0.592, 0.478),
           (0.592, 0.420), (0.500, 0.420)]
    revolve(B, METAL, [(r * R, h * R) for r, h in rim], cfg["rim_seg"], closed=True)

    # --- 5) beadlock rings (orange) + beadlock bolt circle (both sides)
    for sy in (-1, 1):
        torus(B, MORANGE, V(0, sy * 0.494 * R, 0), Y3, 0.560 * R, 0.030 * R, seg_major=cfg["ring_major"], seg_minor=5)
        bolt_circle(B, MLIGHT, V(0, sy * 0.508 * R, 0), (0.0, sy, 0.0), 0.560 * R, cfg["lock_bolts"],
                    0.024 * R, 0.034 * R, phase=0.2, sides=6, sink=0.0)

    # --- 6) ventilated brake rotor + dark vent ring + hat behind the spokes
    revolve(B, DEVICE, [(0.400 * R, -0.050 * R), (0.497 * R, -0.050 * R), (0.497 * R, 0.050 * R), (0.400 * R, 0.050 * R)],
            cfg["rim_seg"], closed=True)
    revolve(B, MDARK, [(0.445 * R, -0.062 * R), (0.462 * R, -0.062 * R), (0.462 * R, 0.062 * R), (0.445 * R, 0.062 * R)],
            cfg["rim_seg"], closed=True)
    cyl(B, MDARK, V(0, -0.125 * R, 0), V(0, 0.125 * R, 0), 0.210 * R, sides=16)

    # --- 7) heavy multi-spoke rim (recessed at |y| = 0.215R, deep dish), two opposite spokes in orange
    nsp = cfg["spokes"]
    for sy in (-1, 1):
        for k in range(nsp):
            th = k * 2.0 * math.pi / nsp + (0.5 * math.pi / nsp if sy > 0 else 0.0)
            slot = MORANGE if k in (0, nsp // 2) else METAL
            radial_box(B, slot, 0.0, 0.0, sy * 0.215 * R, th, 0.165 * R, 0.542 * R, 0.105 * R, 0.135 * R, bevel=0.026 * R)

    # --- 8) hub, flange, orange hub ring, centre cap, lug nuts
    cyl(B, MLIGHT, V(0, -0.240 * R, 0), V(0, 0.240 * R, 0), 0.190 * R, sides=20)
    for sy in (-1, 1):
        cyl(B, DEVICE, V(0, sy * 0.220 * R, 0), V(0, sy * 0.262 * R, 0), 0.186 * R, sides=18)
        torus(B, MORANGE, V(0, sy * 0.266 * R, 0), Y3, 0.118 * R, 0.014 * R, seg_major=20, seg_minor=5)
        hex_bolt(B, DEVICE, V(0, sy * 0.260 * R, 0), (0.0, sy, 0.0), 0.092 * R, 0.046 * R, sides=12, sink=0.0, taper=0.88)
        hex_bolt(B, MORANGE, V(0, sy * 0.304 * R, 0), (0.0, sy, 0.0), 0.048 * R, 0.028 * R, sides=8, sink=0.0, taper=0.85)
        for j in range(cfg["nuts"]):
            a = j * 2.0 * math.pi / cfg["nuts"] + 0.3
            px, pz = 0.150 * R * math.cos(a), 0.150 * R * math.sin(a)
            hex_bolt(B, MLIGHT, V(px, sy * 0.258 * R, pz), (0.0, sy, 0.0), 0.030 * R, 0.044 * R, sides=6, sink=0.0)

    # --- 9) valve stems on the rim dish (visible between spokes)
    for sy in (-1, 1):
        a = math.radians(52.0)
        vx, vz = 0.548 * R * math.cos(a), 0.548 * R * math.sin(a)
        cyl(B, MDARK, V(vx, sy * 0.39 * R, vz), V(vx, sy * 0.472 * R, vz), 0.018 * R, sides=6)
        cyl(B, RUBBER, V(vx, sy * 0.472 * R, vz), V(vx, sy * 0.512 * R, vz), 0.026 * R, 0.022 * R, sides=6)

    # --- normalise: exact outer radius R in X and Z, exact half-width 0.275*D in Y, centred on the origin
    normalize_centred(B, R, 0.275 * D, R)
    return B


# =============================================================================================
# 2. wheel suspension (static, cell space 0..D, wheel centre = (D/2, D/2, D/2))
# =============================================================================================

SUSP_CFG = {
    1: dict(coils=10, cpts=8, csides=6),
    3: dict(coils=11, cpts=8, csides=6),
    5: dict(coils=12, cpts=8, csides=6),
}


def build_wheelsusp(D: float, cfg: dict) -> Builder:
    """Space-Engineers-style suspension tower, heavily detailed: bolted ceiling subframe with rails / cross beams /
    gussets and mounting plates, ribbed drop tower with vents and hazard band, twin A-arms with bushings and
    ball joints, steering knuckle / hub carrier with studded hub flange, ribbed CV boot + inner joint,
    coil-over with helix spring + piggyback reservoir, braided brake hose with clips, sensor block with cable,
    rear splash guard arc. Nothing enters the rotating tire cylinder except the concentric hub/axle stub."""
    C = 0.5 * D
    t = 8.0 + 0.02 * D          # ceiling mounting plate thickness (10 / 14 / 18 cm)
    zt = D - t
    B = Builder("wheelsusp")
    bv = max(0.45, 0.0050 * D)          # generic bevel
    br = max(0.55, 0.0048 * D)          # bolt radius
    bh = max(0.55, 0.0052 * D)          # bolt height

    def Q(x, y, z):
        return V(x * D, y * D, z * D)

    # ---- 1) ceiling subframe: two side rails (outside the tire width) + two end cross beams + gussets
    rail_hw = 0.072
    rail_yc = (0.115, 0.885)
    for yc in rail_yc:
        abox(B, METAL, 0.030 * D, 0.970 * D, (yc - rail_hw) * D, (yc + rail_hw) * D, zt, D, bevel=1.0 * bv + 0.3)
        # raised mounting plate on top (flush bolts at z = D)
        abox(B, MLIGHT, 0.150 * D, 0.850 * D, (yc - 0.044) * D, (yc + 0.044) * D, D - 0.022 * D, D, bevel=0.35 * bv + 0.1)
        for fx in (0.175, 0.31, 0.45, 0.55, 0.69, 0.825):
            bolt_in(B, V(fx * D, yc * D, D), Z3, r=br, h=bh, slot=MDARK)
        # orange trim strip along the inner face of the rail (towards the tire)
        sgn = 1.0 if yc < 0.5 else -1.0
        y0 = yc + sgn * (rail_hw + 0.002)
        abox(B, MORANGE, 0.11 * D, 0.89 * D, (y0 - 0.008) * D, (y0 + 0.008) * D, zt + 0.22 * t, D - 0.22 * t, bevel=0.3)
        # rivet row on the outer vertical face of the rail
        yo = yc - sgn * (rail_hw + 0.0)
        for fx in (0.08, 0.20, 0.32, 0.44, 0.56, 0.68, 0.80, 0.92):
            hex_bolt(B, MDARK, V(fx * D, yo * D, zt + 0.42 * t), (0.0, -sgn, 0.0), br * 0.85, bh * 0.8, sides=6)
    for xc in (0.075, 0.925):
        abox(B, MDARK, (xc - 0.032) * D, (xc + 0.032) * D, 0.045 * D, 0.955 * D, zt, D, bevel=0.8 * bv + 0.2)
        # light top clamp strip + bolts on the cross beams
        abox(B, MLIGHT, (xc - 0.018) * D, (xc + 0.018) * D, 0.10 * D, 0.90 * D, D - 0.016 * D, D, bevel=0.25)
        for fy in (0.12, 0.30, 0.70, 0.88):
            bolt_in(B, V(xc * D, fy * D, D), Z3, r=br, h=bh, slot=MDARK)
    # corner gussets between rails and cross beams (upper side, under the ceiling)
    for sx in (-1.0, 1.0):
        for sy in (-1.0, 1.0):
            xc = 0.075 * D + sx * 0.052 * D
            yc = (0.115 if sy < 0 else 0.885) * D + sy * 0.040 * D
            beam(B, MDARK, V(xc, yc, zt - 0.004 * D), V(0.5 * D + sx * 0.31 * D, (0.115 if sy < 0 else 0.885) * D, zt - 0.050 * D),
                 w=0.030 * D, h=0.026 * D, bevel=0.6 * bv + 0.2, up=(0.0, 0.0, 1.0))

    # ---- 2) drop tower (outer side, rear of the wheel): ribbed shell + recessed dark panel + vents + hazard band
    tx0, tx1 = C - 0.385 * D, C - 0.275 * D
    ty_shell0, ty_shell1 = 0.070 * D, 0.152 * D
    tz0, tz1 = C - 0.350 * D, zt
    abox(B, METAL, tx0, tx1, ty_shell0, ty_shell1, tz0, tz1, bevel=1.0 * bv + 0.3)
    # central sloping web rib on the outer (-Y) face
    abox(B, MDARK, tx0 + 0.022 * D, tx1 - 0.022 * D, ty_shell0 - 0.012 * D, ty_shell0 + 0.004 * D, C - 0.300 * D, C + 0.235 * D, bevel=0.5 * bv + 0.1)
    # vent slats (light bars over the dark panel)
    for k in range(4):
        z0 = C + 0.045 * D + k * 0.042 * D
        abox(B, MLIGHT, tx0 + 0.036 * D, tx1 - 0.036 * D, ty_shell0 - 0.026 * D, ty_shell0 - 0.010 * D, z0, z0 + 0.019 * D, bevel=0.25)
    # orange hazard band on the tower outer face
    abox(B, MORANGE, tx0 + 0.030 * D, tx1 - 0.030 * D, ty_shell0 - 0.022 * D, ty_shell0 - 0.006 * D, tz0 + 0.050 * D, tz0 + 0.105 * D, bevel=0.3)
    # tower bolts (corners on outer face)
    for bx in (tx0 + 0.016 * D, tx1 - 0.016 * D):
        for bz in (tz0 + 0.030 * D, tz0 + 0.16 * D, zt - 0.05 * D):
            hex_bolt(B, MDARK, V(bx, ty_shell0, bz), (0.0, -1.0, 0.0), br, bh, sides=6)
    # foot clevis block at the bottom of the tower (lower arm pivot)
    abox(B, DEVICE, C - 0.402 * D, C - 0.258 * D, 0.060 * D, 0.162 * D, C - 0.362 * D, C - 0.298 * D, bevel=0.9 * bv + 0.2)
    # diagonal braces from the rail down to the tower (in the Y = 0.115D plane, outside the tire band)
    for sx in (-1.0, 1.0):
        beam(B, MDARK, V(C + sx * 0.31 * D, 0.112 * D, zt - 0.030 * D), V(C + sx * 0.115 * D, 0.112 * D, zt - 0.006 * D),
             w=0.034 * D, h=0.030 * D, bevel=0.5 * bv + 0.1, up=(0.0, 0.0, 1.0))

    # ---- 3) steering knuckle / hub carrier beside the wheel centre + bearing hub, flange with studs, CV axle stub
    kx0, kx1 = C - 0.062 * D, C + 0.082 * D
    ky0, ky1 = 0.150 * D, 0.205 * D
    kz0, kz1 = C - 0.335 * D, C + 0.335 * D
    abox(B, DEVICE, kx0, kx1, ky0, ky1, kz0, kz1, bevel=1.1 * bv + 0.2)
    # ball-joint ears (top & bottom) with clamp bolts
    for sz in (-1.0, 1.0):
        abox(B, MDARK, C + 0.010 * D, C + 0.095 * D, 0.152 * D, 0.202 * D, C + sz * 0.335 * D - 0.022 * D, C + sz * 0.335 * D + 0.022 * D, bevel=0.6 * bv + 0.15)
        hex_bolt(B, MLIGHT, V(C + 0.052 * D, 0.150 * D, C + sz * 0.336 * D), (0.0, -1.0, 0.0), br, bh, sides=6)
    # steering arm (towards the rear) with track-rod end
    beam(B, MDARK, V(C - 0.050 * D, 0.176 * D, C - 0.055 * D), V(C - 0.205 * D, 0.168 * D, C - 0.100 * D),
         w=0.036 * D, h=0.032 * D, bevel=0.6 * bv + 0.15, up=(0.0, 0.0, 1.0))
    sphere(B, MLIGHT, V(C - 0.212 * D, 0.168 * D, C - 0.104 * D), 0.034 * D, seg=10, rings=6)
    cyl(B, RUBBER, V(C - 0.205 * D, 0.168 * D, C - 0.100 * D), V(C - 0.176 * D, 0.172 * D, C - 0.086 * D), 0.030 * D, 0.020 * D, sides=10, caps=(False, False))
    # bearing hub + flange + studs + axle stub reaching into the wheel hub (all r <= 0.088*D, concentric)
    cyl(B, DEVICE, V(C, 0.150 * D, C), V(C, 0.202 * D, C), 0.128 * D, 0.128 * D, sides=20)
    cyl(B, MLIGHT, V(C, 0.198 * D, C), V(C, 0.216 * D, C), 0.088 * D, 0.088 * D, sides=18)
    bolt_circle(B, MLIGHT, V(C, 0.216 * D, C), (0.0, 1.0, 0.0), 0.068 * D, 6, br * 1.1, bh * 1.3, phase=0.3, sides=6, sink=0.0)
    cyl(B, MLIGHT, V(C, 0.214 * D, C), V(C, 0.300 * D, C), 0.045 * D, 0.045 * D, sides=14)
    cyl(B, MDARK, V(C, 0.284 * D, C), V(C, 0.300 * D, C), 0.062 * D, 0.062 * D, sides=14)
    # knuckle face bolts (on the -Y outer face of the carrier, beside the hub)
    for bz in (-0.29, -0.21, 0.21, 0.29):
        hex_bolt(B, MLIGHT, V(C + 0.010 * D, ky0, C + bz * D), (0.0, -1.0, 0.0), br, bh, sides=6)

    # ---- 4) CV axle: inner joint + ribbed rubber boot (revolved bellows) + clamps + shaft
    sphere(B, DEVICE, V(C, 0.070 * D, C), 0.065 * D, seg=12, rings=6)
    cyl(B, MDARK, V(C, 0.078 * D, C), V(C, 0.100 * D, C), 0.058 * D, 0.058 * D, sides=12)
    boot = [(0.074, 0.0965), (0.050, 0.109), (0.066, 0.117), (0.052, 0.125), (0.068, 0.133),
            (0.053, 0.141), (0.067, 0.149), (0.050, 0.157), (0.060, 0.165), (0.044, 0.173), (0.046, 0.186),
            (0.030, 0.191), (0.022, 0.190)]
    revolve(B, RUBBER, [(r * D, h * D) for r, h in boot], 16, origin=(C, 0.0, C), closed=False)
    annulus(B, RUBBER, V(C, 0.0958 * D, C), (0.0, -1.0, 0.0), 0.074 * D, 0.022 * D, sides=16)
    for hc, rc in ((0.097, 0.072), (0.191, 0.049)):
        cyl(B, MDARK, V(C, (hc - 0.006) * D, C), V(C, (hc + 0.006) * D, C), rc * D, rc * D, sides=16)
    cyl(B, MLIGHT, V(C, 0.155 * D, C), V(C, 0.216 * D, C), 0.030 * D, 0.030 * D, sides=12)

    # ---- 5) upper A-arm: two rail pivot brackets + beams + ball joint with boot
    U = V(C + 0.052 * D, 0.176 * D, C + 0.305 * D)
    P1 = V(C + 0.245 * D, 0.128 * D, zt - 0.036 * D)
    P2 = V(C - 0.230 * D, 0.128 * D, zt - 0.036 * D)
    for P_ in (P1, P2):
        abox(B, MDARK, P_[0] - 0.045 * D, P_[0] + 0.045 * D, 0.070 * D, 0.188 * D, zt - 0.072 * D, zt, bevel=0.8 * bv + 0.2)
        abox(B, DEVICE, P_[0] - 0.022 * D, P_[0] + 0.022 * D, 0.058 * D, 0.074 * D, zt - 0.085 * D, zt - 0.040 * D, bevel=0.4 * bv + 0.1)
        cyl(B, MLIGHT, V(P_[0] - 0.058 * D, P_[1], P_[2]), V(P_[0] + 0.058 * D, P_[1], P_[2]), 0.022 * D, 0.022 * D, sides=10)
        hex_bolt(B, MDARK, V(P_[0] - 0.058 * D, P_[1], P_[2]), (-1.0, 0.0, 0.0), 0.028 * D, 0.016 * D, sides=6)
        hex_bolt(B, MDARK, V(P_[0] + 0.058 * D, P_[1], P_[2]), (1.0, 0.0, 0.0), 0.028 * D, 0.016 * D, sides=6)
        beam(B, MDARK, P_, U, w=0.044 * D, h=0.038 * D, bevel=0.8 * bv + 0.2, up=(0.0, 0.0, 1.0))
    sphere(B, MLIGHT, U, 0.038 * D, seg=12, rings=6)
    cyl(B, RUBBER, U + V(0.0, 0.0, 0.022 * D), U + V(0.0, 0.0, 0.060 * D), 0.030 * D, 0.022 * D, sides=10, caps=(False, False))
    torus(B, MORANGE, U + V(0.0, 0.0, 0.026 * D), Z3, 0.030 * D, 0.008 * D, seg_major=12, seg_minor=4)
    # small web plate tying the two upper beams together
    beam(B, METAL, P1 + (U - P1) * 0.42, P2 + (U - P2) * 0.42, w=0.050 * D, h=0.020 * D, bevel=0.4 * bv + 0.1, up=(0.0, 1.0, 0.0))

    # ---- 6) lower trailing wishbone (two legs in a V from the tower foot clevis -> lower ball joint)
    L = V(C + 0.022 * D, 0.170 * D, C - 0.305 * D)
    LB1 = V(C - 0.332 * D, 0.092 * D, C - 0.326 * D)
    LB2 = V(C - 0.332 * D, 0.140 * D, C - 0.326 * D)
    beam(B, MDARK, LB1, L + V(0.0, -0.016 * D, 0.006 * D), w=0.036 * D, h=0.038 * D, bevel=0.8 * bv + 0.2, up=(0.0, 0.0, 1.0))
    beam(B, MDARK, LB2, L + V(0.0, 0.016 * D, 0.006 * D), w=0.036 * D, h=0.034 * D, bevel=0.8 * bv + 0.2, up=(0.0, 0.0, 1.0))
    # pivot bushings (axis X) on the clevis with orange end caps
    for LB in (LB1, LB2):
        cyl(B, MLIGHT, LB + V(-0.036 * D, 0.0, 0.0), LB + V(0.036 * D, 0.0, 0.0), 0.026 * D, 0.026 * D, sides=12)
        for sx in (-1.0, 1.0):
            cyl(B, MORANGE, LB + V(sx * 0.036 * D, 0.0, 0.0), LB + V(sx * 0.046 * D, 0.0, 0.0), 0.020 * D, 0.016 * D, sides=10)
    # web brace between the two legs + lightening pocket plate
    m1 = LB1 + (L - LB1) * 0.52
    m2 = LB2 + (L - LB2) * 0.52
    beam(B, METAL, m1, m2, w=0.030 * D, h=0.022 * D, bevel=0.4 * bv + 0.1, up=(0.0, 0.0, 1.0))
    # lower ball joint + rubber boot + orange clamp
    sphere(B, MLIGHT, L, 0.040 * D, seg=12, rings=6)
    cyl(B, RUBBER, L + V(0.0, 0.0, -0.036 * D), L + V(0.0, 0.0, -0.006 * D), 0.032 * D, 0.040 * D, sides=10, caps=(False, False))
    torus(B, MORANGE, L + V(0.0, 0.0, -0.038 * D), Z3, 0.030 * D, 0.008 * D, seg_major=12, seg_minor=4)

    # ---- 7) coil-over: top eye under the rail -> bottom clevis on the lower arm, helix spring, piggyback reservoir
    T = V(C, 0.150 * D, zt - 0.024 * D)
    Bm = V(C + 0.068 * D, 0.150 * D, C - 0.292 * D)
    a = T - Bm
    Ls = float(np.linalg.norm(a))
    a = a / Ls
    side = V(-a[2], 0.0, a[0])            # perpendicular to the coil-over axis, inside the XZ plane (towards -X)
    side = side / max(float(np.linalg.norm(side)), 1e-9)
    # top mount bracket with two ears + pivot bolt
    abox(B, MDARK, T[0] - 0.078 * D, T[0] + 0.078 * D, 0.074 * D, 0.194 * D, zt - 0.052 * D, zt, bevel=0.8 * bv + 0.2)
    for sx in (-1.0, 1.0):
        abox(B, DEVICE, T[0] + sx * 0.056 * D - 0.012 * D, T[0] + sx * 0.056 * D + 0.012 * D, 0.080 * D, 0.188 * D, zt - 0.090 * D, zt - 0.044 * D, bevel=0.4 * bv + 0.1)
    cyl(B, MLIGHT, T + V(-0.070 * D, 0.0, 0.0), T + V(0.070 * D, 0.0, 0.0), 0.034 * D, 0.034 * D, sides=14)
    hex_bolt(B, MDARK, T + V(0.070 * D, 0.0, 0.0), (1.0, 0.0, 0.0), 0.040 * D, 0.020 * D, sides=6)
    hex_bolt(B, MDARK, T + V(-0.070 * D, 0.0, 0.0), (-1.0, 0.0, 0.0), 0.040 * D, 0.020 * D, sides=6)
    # bottom clevis + eye
    obox(B, MDARK, Bm, (0.105 * D, 0.080 * D, 0.080 * D), E3, bevel=0.8 * bv + 0.2)
    cyl(B, DEVICE, Bm + V(-0.056 * D, 0.0, 0.0), Bm + V(0.056 * D, 0.0, 0.0), 0.030 * D, 0.030 * D, sides=12)
    # damper body, seal head, orange collar, preload ring, piston rod
    cyl(B, MDARK, Bm, Bm + a * (Ls * 0.50), 0.036 * D, 0.036 * D, sides=16)
    cyl(B, DEVICE, Bm + a * (Ls * 0.475), Bm + a * (Ls * 0.525), 0.041 * D, 0.041 * D, sides=16)
    cyl(B, MORANGE, Bm + a * (Ls * 0.030), Bm + a * (Ls * 0.100), 0.045 * D, 0.045 * D, sides=16)
    cyl(B, DEVICE, Bm + a * (Ls * 0.102), Bm + a * (Ls * 0.132), 0.049 * D, 0.049 * D, sides=16)
    cyl(B, MLIGHT, Bm + a * (Ls * 0.50), T, 0.020 * D, 0.020 * D, sides=12)
    # spring seats
    for sq in (0.140, 0.855):
        c = Bm + a * (Ls * sq)
        cyl(B, DEVICE, c - a * (Ls * 0.022), c + a * (Ls * 0.022), 0.068 * D, 0.068 * D, sides=20)
        cyl(B, MDARK, c - a * (Ls * 0.008), c + a * (Ls * 0.008), 0.074 * D, 0.074 * D, sides=20)
    # bump stop (rubber) on the shaft under the top seat
    cyl(B, RUBBER, Bm + a * (Ls * 0.60), Bm + a * (Ls * 0.70), 0.024 * D, 0.019 * D, sides=10)
    # main helix spring
    helix(B, MORANGE, Bm + a * (Ls * 0.165), Bm + a * (Ls * 0.828), 0.048 * D, 0.0115 * D, cfg["coils"], cfg["cpts"], sides=cfg["csides"])
    # piggyback reservoir (offset towards -au from the damper body) with clamps and orange band
    off = side * 0.060 * D
    r0, r1 = 0.085, 0.395
    cyl(B, MLIGHT, Bm + a * (Ls * r0) + off, Bm + a * (Ls * r1) + off, 0.022 * D, 0.022 * D, sides=12)
    cyl(B, DEVICE, Bm + a * (Ls * (r0 - 0.012)) + off, Bm + a * (Ls * (r0 + 0.012)) + off, 0.026 * D, 0.026 * D, sides=12)
    cyl(B, DEVICE, Bm + a * (Ls * (r1 - 0.012)) + off, Bm + a * (Ls * (r1 + 0.012)) + off, 0.026 * D, 0.026 * D, sides=12)
    cyl(B, MORANGE, Bm + a * (Ls * 0.30) + off, Bm + a * (Ls * 0.345) + off, 0.025 * D, 0.025 * D, sides=12)
    for sq in (0.12, 0.372):
        beam(B, MDARK, Bm + a * (Ls * sq), Bm + a * (Ls * sq) + off, w=0.022 * D, h=0.018 * D, bevel=0.3, up=(0.0, 1.0, 0.0))

    # ---- 8) braided brake hose (tower -> lower arm -> knuckle) with clips + sensor block + cable
    hr = max(0.34, 0.0075 * D)
    hose_pts = [V(C - 0.325 * D, 0.090 * D, C - 0.200 * D), V(C - 0.290 * D, 0.074 * D, C - 0.250 * D),
                V(C - 0.230 * D, 0.072 * D, C - 0.305 * D), V(C - 0.120 * D, 0.105 * D, C - 0.335 * D),
                V(C - 0.020 * D, 0.140 * D, C - 0.270 * D), V(C + 0.010 * D, 0.150 * D, C - 0.170 * D),
                V(C + 0.040 * D, 0.160 * D, C - 0.085 * D)]
    sweep_tube(B, RUBBER, hose_pts, hr, sides=5, caps=(True, True))
    for hp in (hose_pts[1], hose_pts[3], hose_pts[5]):
        obox(B, MLIGHT, hp, (0.022 * D, 0.016 * D, 0.022 * D), E3, bevel=0.2)
    # sensor block on the upper front corner of the knuckle + cable up to the rail
    abox(B, MLIGHT, C + 0.070 * D, C + 0.108 * D, 0.156 * D, 0.196 * D, C + 0.130 * D, C + 0.185 * D, bevel=0.5 * bv + 0.1)
    cyl(B, MORANGE, V(C + 0.089 * D, 0.156 * D, C + 0.158 * D), V(C + 0.089 * D, 0.150 * D, C + 0.158 * D), 0.018 * D, 0.018 * D, sides=8)
    cab = [V(C + 0.089 * D, 0.165 * D, C + 0.185 * D), V(C + 0.105 * D, 0.160 * D, C + 0.300 * D),
           V(C + 0.070 * D, 0.150 * D, C + 0.380 * D), V(C + 0.060 * D, 0.140 * D, zt - 0.020 * D),
           V(C + 0.060 * D, 0.128 * D, zt + 0.010 * D)]
    sweep_tube(B, MDARK, cab, hr * 0.85, sides=5, caps=(True, False))

    # ---- 9) rear splash guard (inner fender arc) outside the tire sidewall (y 0.190..0.210 D), within the cell
    arc_plate_y(B, MDARK, 0.190 * D, 0.210 * D, 0.512 * D, 0.540 * D, math.radians(118.0), math.radians(155.0), steps=10, cx=C, cz=C)
    arc_plate_y(B, MORANGE, 0.188 * D, 0.212 * D, 0.510 * D, 0.545 * D, math.radians(150.0), math.radians(155.0), steps=2, cx=C, cz=C)
    # splash guard strut up to the ceiling rail
    c118, s118 = math.cos(math.radians(120.0)), math.sin(math.radians(120.0))
    beam(B, MDARK, V(C + 0.532 * D * c118, 0.152 * D, C + 0.532 * D * s118), V(C + 0.532 * D * c118, 0.152 * D, zt - 0.004 * D),
         w=0.024 * D, h=0.024 * D, bevel=0.4 * bv + 0.1, up=(0.0, 1.0, 0.0))
    # small step / rung on the tower outer face near the bottom
    abox(B, MDARK, C - 0.300 * D, C - 0.150 * D, 0.050 * D, 0.074 * D, C - 0.372 * D, C - 0.346 * D, bevel=0.4 * bv + 0.1)
    return B


# =============================================================================================
# 3. track dynamic parts (centred at origin, axle Y, width 100 cm)
# =============================================================================================

def build_trackpad() -> Builder:
    """Belt link centred at origin: X = 24 (pitch), Y = 100, Z = 8; +Z outer ground face, -Z inner face.
    Steel shoe plate, raised centre grouser bar (Z = +4), two rubber contact pads reaching Y +-50, raised steel end
    connector plates, stepped guide horn on -Z, hinge pin knuckles at both X ends (x = +-12).
    Tall geometry stays inside |x| <= 8.4 so the 24 cm rigid link wraps the r = 32 / 38 cm belt arcs with < 0.25 cm
    corner dip. tris = 144."""
    B = Builder("trackpad")
    # steel shoe plate
    abox(B, MDARK, -11.4, 11.4, -49.4, 49.4, -1.8, 1.8, bevel=0.0)
    # rubber contact pads (left / right of the centre grouser), reaching Y = +-50 and rising 1.5 cm above the plate
    for sx in (-1.0, 1.0):
        abox(B, RUBBER, sx * 5.7 - 2.3, sx * 5.7 + 2.3, -50.0, 50.0, 1.8, 3.3, bevel=0.0)
    # steel centre grouser bar rising to the outer face Z = +4
    abox(B, MDARK, -2.6, 2.6, -49.0, 49.0, 1.8, 4.0, bevel=0.0)
    # raised steel end-connector plates near both X ends (low: Z to 2.3, clear of the arc dip)
    for sx in (-1.0, 1.0):
        abox(B, MDARK, sx * 9.8 - 1.4, sx * 9.8 + 1.4, -49.7, 49.7, 1.8, 2.3, bevel=0.0)
    # stepped guide horn on the inner (-Z) face (tip at Z = -4)
    abox(B, MDARK, -5.2, 5.2, -4.2, 4.2, -2.6, -1.8, bevel=0.0)
    abox(B, MDARK, -3.4, 3.4, -2.8, 2.8, -4.0, -2.6, bevel=0.0)
    # hinge pin knuckles at both X ends (cylinders along Y at x = +-10.8, r = 1.2 -> X bounds +-12)
    for sx in (-1.0, 1.0):
        cyl(B, DEVICE, V(sx * 10.8, -48.6, 0.4), V(sx * 10.8, 48.6, 0.4), 1.2, sides=6, caps=(True, True))
    return B


def build_trackroller() -> Builder:
    """Road wheel radius 24 cm, axis Y, width 100, centre groove for the guide horn: rubber tire band (smooth revolve)
    with centre groove and rounded shoulders, dished steel side discs, hub boss with orange cap."""
    B = Builder("trackroller")
    # rubber tire: closed revolve profile (r, h); groove at |h| < 6.5 -> r = 18.5
    tire = [(13.0, -50.0), (21.0, -50.0), (23.6, -48.0), (24.0, -45.0), (24.0, -14.0), (22.8, -11.6), (20.0, -9.4),
            (18.5, -6.8), (18.5, 6.8), (20.0, 9.4), (22.8, 11.6), (24.0, 14.0), (24.0, 45.0), (23.6, 48.0),
            (21.0, 50.0), (13.0, 50.0)]
    revolve(B, RUBBER, tire, 14, closed=True)
    # steel side discs + dark hub collar + orange hub boss protruding slightly beyond the rubber sidewall
    for sy in (-1.0, 1.0):
        cyl(B, DEVICE, V(0, sy * 48.6, 0), V(0, sy * 50.3, 0), 13.2, sides=12)
        cyl(B, MDARK, V(0, sy * 50.0, 0), V(0, sy * 50.9, 0), 8.2, sides=10)
        cyl(B, MORANGE, V(0, sy * 50.5, 0), V(0, sy * 51.6, 0), 4.8, 4.2, sides=10)
    # centre drum between the two halves
    cyl(B, MDARK, V(0, -48.6, 0), V(0, 48.6, 0), 12.6, sides=10)
    normalize_centred(B, 24.0, 50.0, 24.0)
    return B


def sprocket_poly(r_tip: float, r_root: float, teeth: int):
    """Toothed ring outline in XZ: per tooth 5 points (valley, root, tip, tip, root), tooth 0 centred at angle 0."""
    pts = []
    pitch = 2.0 * math.pi / teeth
    for k in range(teeth):
        th = k * pitch
        for da, r in ((-15.0, r_root), (-6.5, r_tip), (6.5, r_tip), (11.0, r_root)):
            a = th + math.radians(da)
            pts.append((r * math.cos(a), r * math.sin(a)))
    return pts


def build_tracksprocket() -> Builder:
    """Drive sprocket radius 34 cm, axis Y, width 100, 12 teeth x 2 rows: two extruded 12-tooth rings with
    trapezoid teeth + root valleys, backing webs, central drum, hubs, bolt circles and orange hub caps."""
    B = Builder("tracksprocket")
    poly = sprocket_poly(34.0, 26.2, 12)
    for sy in (-1.0, 1.0):
        extrude_y(B, METAL, poly, sy * 22.0, sy * 44.0)                               # toothed ring row (22 thick)
        # backing web disc (revolve closed profile, r 6..27 overlaps the root ring) behind / inside the ring
        web = [(6.0, 42.4), (26.8, 42.4), (26.8, 44.6), (6.0, 44.6)]
        if sy < 0:
            web = [(r, -h) for r, h in web][::-1]
        revolve(B, DEVICE, web, 12, closed=True)
        # bolt circle on the web face + hub + orange centre cap
        bolt_circle(B, MLIGHT, V(0, sy * 44.6, 0), (0.0, sy, 0.0), 15.0, 6, 1.15, 1.6, phase=0.2 + (0.5 if sy < 0 else 0.0), sides=6, sink=0.0)
        cyl(B, MLIGHT, V(0, sy * 44.0, 0), V(0, sy * 48.2, 0), 8.6, sides=10)
        cyl(B, MORANGE, V(0, sy * 47.8, 0), V(0, sy * 50.0, 0), 5.4, 4.8, sides=10)
    # central drum (revolve with chamfered ends, poles at r=0)
    drum = [(0.001, -42.4), (16.0, -42.4), (20.6, -38.0), (20.6, 38.0), (16.0, 42.4), (0.001, 42.4)]
    revolve(B, MDARK, drum, 14)
    # orange centre band on the drum (visible between the sprocket rows through the open sides)
    revolve(B, MORANGE, [(20.6, -7.0), (21.8, -6.0), (21.8, 6.0), (20.6, 7.0)], 14)
    normalize_centred(B, 34.0, 50.0, 34.0)
    return B


def build_trackidler() -> Builder:
    """Idler wheel radius 28 cm, axis Y, width 100: rubber rim with centre groove, twin dished steel discs,
    hub drum, bolt circles, orange hub caps."""
    B = Builder("trackidler")
    # rubber rim: closed revolve with centre groove (|h| < 7.2 -> r = 22.6) for the guide horn
    rim = [(21.4, -50.0), (26.4, -50.0), (27.9, -47.8), (28.0, -13.0), (26.2, -8.8), (23.2, -7.2),
           (23.2, 7.2), (26.2, 8.8), (28.0, 13.0), (27.9, 47.8), (26.4, 50.0), (21.4, 50.0)]
    revolve(B, RUBBER, rim, 12, closed=True)
    # dished steel discs (open revolve profile per side: rim lip -> flat face -> dish -> hub boss) + bolt circle + orange cap
    for sy in (-1.0, 1.0):
        prof = [(21.5, 47.6), (21.5, 50.2), (13.5, 50.2), (8.2, 48.8)]
        if sy < 0:
            prof = [(r, -h) for r, h in prof][::-1]
        revolve(B, MDARK, prof, 12, closed=False)
        bolt_circle(B, MLIGHT, V(0, sy * 50.2, 0), (0.0, sy, 0.0), 17.2, 5, 1.0, 1.5, phase=0.3, sides=5, sink=0.0)
        cyl(B, MORANGE, V(0, sy * 48.2, 0), V(0, sy * 50.0, 0), 5.8, 5.0, sides=10)
    # central hub drum
    revolve(B, MDARK, [(0.001, -47.6), (9.0, -47.6), (11.5, -44.0), (11.5, 44.0), (9.0, 47.6), (0.001, 47.6)], 10)
    normalize_centred(B, 28.0, 50.0, 28.0)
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
    """Detailed tank side-frame: bolted top deck with hatches/ribs/conduits, two end hulls (x 0..34 and L-34..L) with
    bolted armour panels, hazard stripes, end plates (access panel, orange hazard plate, service hatch, skid plate),
    tensioner adjuster caps, tow shackle rings, gussets, I-beam ribs and return-roller brackets.
    Nothing between x = 34 and L-34 below z = 91.5."""
    yr0, yr1 = 1.2, W - 1.2

    # ================= top deck (z 91.5..100) =================
    abox(B, METAL, 0.0, L, 0.0, W, 91.5, 97.0, bevel=2.0)
    ew = max(4.0, 0.045 * W)
    for y0, y1 in ((0.5, 0.5 + ew), (W - 0.5 - ew, W - 0.5)):
        abox(B, MORANGE, 0.015 * L, 0.985 * L, y0, y1, 97.0, 98.2, bevel=0.35)
    # dark deck skin between the orange trims (z 97.0..97.3) with flush rivet rows
    abox(B, MDARK, 0.03 * L, 0.97 * L, 0.5 + ew + 1.2, W - 0.5 - ew - 1.2, 96.9, 97.3, bevel=0.2)
    # mounting plates near both ends (z 97..100) with 8 flush bolts each
    pw = 0.042 * L
    boltr = 1.1 + 0.004 * W
    bolth = max(1.5, 0.012 * W)
    for xc in (0.10 * L, 0.90 * L):
        abox(B, MLIGHT, xc - pw, xc + pw, 0.085 * W, 0.915 * W, 97.0, 100.0, bevel=1.0)
        abox(B, MDARK, xc - 0.30 * pw, xc + 0.30 * pw, 0.30 * W, 0.70 * W, 99.95, 100.0, bevel=0.0)  # flush hatch plate top
        for fy in (0.17, 0.36, 0.64, 0.83):
            for fx in (-0.52, 0.52):
                bolt_in(B, V(xc + fx * pw, fy * W, 100.0), Z3, r=boltr, h=bolth, slot=MDARK)
        # orange lifting eyes near the plate corners
        for fy in (0.12, 0.88):
            for fx in (-0.78, 0.78):
                bolt_in(B, V(xc + fx * pw, fy * W, 100.0), Z3, r=boltr * 0.8, h=bolth * 0.7, slot=MORANGE)
    # flush rivet rows along the deck centre strip
    for fy in (0.5 - 0.035, 0.5 + 0.035):
        for k in range(8):
            xr = 0.15 * L + (0.70 * L) * k / 7.0
            bolt_in(B, V(xr, fy * W, 97.3), Z3, r=boltr * 0.8, h=bolth * 0.9, slot=MLIGHT)
    # transverse cross members (z 97..100) with orange top markers + clamp blocks for the conduits
    nrib = cfg["ribs"]
    x_lo, x_hi = 0.17 * L, 0.83 * L
    rib_x = [x_lo + (x_hi - x_lo) * (i / max(1, nrib - 1)) if nrib > 1 else 0.5 * L for i in range(nrib)]
    for xc in rib_x:
        abox(B, DEVICE, xc - 6.0, xc + 6.0, yr0, yr1, 97.0, 99.6, bevel=0.9)
        abox(B, MORANGE, xc - 2.4, xc + 2.4, 0.5 * W - 11.0, 0.5 * W + 11.0, 99.3, 100.0, bevel=0.2)
        for fy in (0.22, 0.78):
            bolt_in(B, V(xc, fy * W, 99.6), Z3, r=boltr, h=bolth, slot=MLIGHT)
    # two cable conduits lying on the deck (z 98.65, r 1.25 -> top 99.9) with clamps at every rib and at the ends
    for fy in (0.31, 0.69):
        yc = fy * W
        cyl(B, MDARK, V(0.145 * L, yc, 98.65), V(0.855 * L, yc, 98.65), 1.25, sides=8)
        for xc in (0.17 * L, 0.83 * L):
            abox(B, MLIGHT, xc - 1.7, xc + 1.7, yc - 2.4, yc + 2.4, 97.3, 100.0, bevel=0.0)
    # deck panel hatches between ribs (raised dark plates with orange handles) - stay below z = 100
    for k in range(len(rib_x) - 1):
        if k != 0:
            continue
        xm = 0.5 * (rib_x[k] + rib_x[k + 1])
        abox(B, MDARK, xm - 0.020 * L, xm + 0.020 * L, 0.5 * W - 0.11 * W, 0.5 * W + 0.11 * W, 97.2, 97.9, bevel=0.3)
        abox(B, MORANGE, xm - 0.004 * L, xm + 0.004 * L, 0.5 * W - 0.05 * W, 0.5 * W + 0.05 * W, 97.8, 98.5, bevel=0.2)

    # ================= end hulls (u = distance from the end, 0..34) =================
    for sgn in (1.0, -1.0):
        def X(u0, u1, sgn=sgn):
            return (u0, u1) if sgn > 0 else (L - u1, L - u0)

        def Xc(u, sgn=sgn):
            return u if sgn > 0 else L - u

        # outward normal at the cell end plane (x = 0 for the rear end sgn > 0, x = L for the front end sgn < 0)
        out_ax = (-1.0, 0.0, 0.0) if sgn > 0 else (1.0, 0.0, 0.0)

        # main hull body prism (MDARK), inside u 1.8..33.0, z 8..91.5, y 2.0..W-2.0
        prof = [(1.8, 20.0), (5.0, 11.0), (12.0, 8.0), (33.0, 8.0), (33.0, 91.5), (1.8, 91.5)]
        poly = prof if sgn > 0 else [(L - u, z) for u, z in prof][::-1]
        prism_xz(B, MDARK, poly, 2.0, W - 2.0, uv_scale=1.0)
        # longitudinal stiffener band along the hull top shoulders (under the deck)
        for ya, yb in ((2.0, 3.4), (W - 3.4, W - 2.0)):
            x0, x1 = X(4.0, 32.0)
            abox(B, METAL, x0, x1, ya, yb, 84.0, 91.5, bevel=0.5)

        # side armour: 3 panels per side with 1.3 cm gaps, y outboard 0.75..2.35, flush hex bolts on the outer face
        panels = [(3.2, 12.0, 22.0, 88.0), (13.3, 21.6, 26.0, 82.0), (22.9, 31.8, 22.0, 88.0)]
        for (u0, u1, z0, z1) in panels:
            x0, x1 = X(u0, u1)
            for side in (0, 1):
                ya, yb = (0.75, 2.35) if side == 0 else (W - 2.35, W - 0.75)
                abox(B, METAL, x0, x1, ya, yb, z0, z1, bevel=0.9)
                ytip = ya if side == 0 else yb
                ax = (0.0, -1.0, 0.0) if side == 0 else (0.0, 1.0, 0.0)
                for (bu, bz) in ((u0 + 1.6, z0 + 2.2), (u1 - 1.6, z0 + 2.2), (u0 + 1.6, z1 - 2.2), (u1 - 1.6, z1 - 2.2)):
                    hex_bolt(B, MLIGHT, V(Xc(bu), ytip, bz), ax, boltr, 0.75, sides=6)
        # diagonal orange hazard stripes on the middle armour panel, both sides
        Rr = S.rot_y(30.0 * sgn)
        for zc in (38.0, 52.0, 66.0):
            for yc in (0.58, W - 0.58):
                obox(B, MORANGE, V(Xc(17.45), yc, zc), (6.4, 0.42, 4.4), Rr, bevel=0.25)
        # vertical I-beam ribs at the panel joints (dark, protruding 0.25 cm beyond the armour face)
        for uj in (12.65, 22.25):
            x0, x1 = X(uj - 0.65, uj + 0.65)
            for ya, yb in ((0.48, 1.0), (W - 1.0, W - 0.48)):
                abox(B, MDARK, x0, x1, ya, yb, 21.0, 89.0, bevel=0.3)
                ytip = ya if ya < 1.0 else yb
                ax = (0.0, -1.0, 0.0) if ya < 1.0 else (0.0, 1.0, 0.0)
                hex_bolt(B, MLIGHT, V(Xc(uj), ytip, 55.0), ax, boltr * 0.9, 0.42, sides=6)
        # diagonal gusset braces from the deck underside to the armour top corners (both sides)
        for yc in (1.55, W - 1.55):
            for (ua, za, ub, zb) in ((4.2, 90.6, 13.5, 78.5), (31.8, 90.6, 22.5, 78.5)):
                beam(B, MDARK, V(Xc(ua), yc, za), V(Xc(ub), yc, zb), w=2.6, h=1.4, bevel=0.4, up=(0.0, 1.0, 0.0))

        # ---- end face plates (x = 0..2.2 / L-2.2..L)
        x0, x1 = X(0.0, 2.2)
        abox(B, MLIGHT, x0, x1, 0.15 * W, 0.85 * W, 70.0, 88.5, bevel=0.8)                 # upper access panel
        abox(B, MORANGE, x0, x1, 0.11 * W, 0.89 * W, 46.0, 68.0, bevel=0.8)                # hazard plate
        abox(B, DEVICE, x0, x1, 0.17 * W, 0.83 * W, 28.0, 42.0, bevel=0.6)                 # service hatch
        abox(B, METAL, x0, x1, 0.09 * W, 0.91 * W, 10.5, 25.0, bevel=0.6)                  # lower tensioner/skid cover
        # dark inset panels + bolts on the end plates (flush hex bolts ending at the cell boundary)
        x_tip = 0.0 if sgn > 0 else L
        for fy in (0.22, 0.78):
            bolt_in(B, V(x_tip, fy * W, 84.0), out_ax, r=boltr, h=max(1.4, bolth), slot=MDARK)
            bolt_in(B, V(x_tip, fy * W, 32.5), out_ax, r=boltr, h=max(1.4, bolth), slot=MLIGHT)
            bolt_in(B, V(x_tip, fy * W, 64.0), out_ax, r=boltr * 0.9, h=max(1.2, bolth * 0.8), slot=MDARK)
        # hazard chevron strip on the orange plate (dark bars over the orange, protruding 0.5, inside u 0..0.9)
        for k in range(2):
            yc = (0.30 + 0.26 * k) * W
            obox(B, MDARK, V(Xc(0.45), yc, 57.0), (0.9, 0.045 * W, 15.0), S.rot_y(0.0), bevel=0.15)
        # small identification plate on the upper access panel
        abox(B, MDARK, X(0.0, 0.42)[0], X(0.0, 0.42)[1], 0.30 * W, 0.70 * W, 76.5, 82.5, bevel=0.2)
        # tensioner / final-drive adjuster caps on the lower cover (orange tip reaches exactly x = 0 / x = L)
        for yc in (0.30, 0.70):
            c0, c1 = X(0.45, 2.3)
            cyl(B, MDARK, V(c0 if sgn > 0 else c1, yc * W, 17.6), V(c1 if sgn > 0 else c0, yc * W, 17.6), 4.0, sides=12)
            c0, c1 = X(0.0, 0.9)
            cyl(B, MORANGE, V(c0 if sgn > 0 else c1, yc * W, 17.6), V(c1 if sgn > 0 else c0, yc * W, 17.6), 1.9, sides=10)
            # cover bolts around the cap
            for a_deg in (45.0, 225.0):
                a_ = math.radians(a_deg)
                bolt_in(B, V(x_tip, yc * W + 6.2 * math.cos(a_), 17.6 + 6.2 * math.sin(a_)), out_ax, r=boltr * 0.75, h=max(1.0, bolth * 0.7), slot=MLIGHT)
        # tow shackle rings on the service hatch (in the XZ plane, axis Y), 2 per end, staying inside u 0.2..9.2
        for yc in (0.27, 0.73):
            torus(B, MDARK, V(Xc(4.7), yc * W, 35.2), Y3, 3.4, 0.95, seg_major=8, seg_minor=4)
            xb0, xb1 = X(2.2, 5.4)
            abox(B, MLIGHT, xb0, xb1, yc * W - 1.5, yc * W + 1.5, 38.4, 41.6, bevel=0.35)
            hex_bolt(B, MDARK, V(Xc(3.8), yc * W - 1.5, 40.0), (0.0, -1.0, 0.0), boltr, 0.6, sides=6)
        # return-roller brackets at the bottom hull edge next to the free zone (stay within u <= 34.0)
        for yb in (2.2, W - 4.6):
            xb0, xb1 = X(30.6, 34.0)
            abox(B, MDARK, xb0, xb1, yb, yb + 2.4, 9.0, 21.0, bevel=0.4)
            hex_bolt(B, MLIGHT, V(Xc(31.7), yb, 15.0), (0.0, -1.0, 0.0), 1.3, 0.9, sides=6)
            abox(B, DEVICE, X(31.6, 33.0)[0], X(31.6, 33.0)[1], yb + 0.4, yb + 2.0, 13.0, 17.0, bevel=0.0)
        # vent grille on the upper hull shoulder, outboard face (dark slats, crisp boxes)
        for k in range(2):
            xs0, xs1 = X(15.2 + k * 4.4, 18.4 + k * 4.4)
            for ya, yb in ((2.35, 4.3), (W - 4.3, W - 2.35)):
                abox(B, MDARK, xs0, xs1, ya, yb, 82.5, 87.0, bevel=0.0)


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


def pad_probe_xz(padB: Builder):
    """All distinct (x, z) extreme points of the real pad geometry (exact lowest-point probe for the belt loop)."""
    P = all_points(padB)
    pts = sorted({(round(float(p[0]), 4), round(float(p[2]), 4)) for p in P})
    # keep the convex-extreme candidates cheap: only points on the outer hull of the (x, z) set
    hull = []
    for q in pts:
        if all(not (abs(o[0] - q[0]) < 1e-6 and abs(o[1] - q[1]) < 1e-6) for o in hull):
            hull.append(q)
    return hull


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


def build_track_preview(L: float, W: float, cfg: dict, padB: Builder, rollerB: Builder, sprocketB: Builder, idlerB: Builder,
                        probe_xz=None) -> Builder:
    B = Builder("track")
    build_track_frame_into(B, L, W, cfg)
    probe = probe_xz if probe_xz else [(-12.0, 0.4), (12.0, 0.4), (0.0, 4.0), (0.0, -4.0)]
    n_pads, pitch, pads0 = pad_layout(L, W, 0.0)
    # lowest belt point on the arcs can dip a fraction of a cm below the tangent line (polygon effect):
    # lift the whole loop (pads, sprocket, idler, rollers) so the lowest point sits on z = 0
    zmin = 0.0
    for R, t in pads0:
        for lx, lz in probe:
            z = t[2] + R[2, 0] * lx + R[2, 2] * lz
            zmin = min(zmin, z)
    lift = max(0.0, -zmin) + 0.01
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


def geometry_quality(B, problems, name=None):
    """Degenerate triangles, non-unit normals, flipped faces (normal vs winding) - recorded in the manifest checks."""
    deg = 0
    bad_n = 0
    flipped = 0
    for slot, P, N, UV, T in B.arrays():
        if len(T) == 0:
            continue
        a, b, c = P[T[:, 0]], P[T[:, 1]], P[T[:, 2]]
        fn = np.cross(b - a, c - a)
        area = 0.5 * np.linalg.norm(fn, axis=1)
        deg += int((area < 1e-7).sum())
        ln = np.linalg.norm(N, axis=1)
        bad_n += int(((ln < 0.98) | (ln > 1.02) | ~np.isfinite(ln)).sum())
        ns = N[T[:, 0]] + N[T[:, 1]] + N[T[:, 2]]
        flipped += int(((fn * ns).sum(axis=1) <= 0.0).sum())
    if deg:
        problems.append(f"{name}: {deg} degenerate triangles")
    if bad_n:
        problems.append(f"{name}: {bad_n} non-unit / invalid normals")
    if flipped:
        problems.append(f"{name}: {flipped} flipped triangles (winding vs normal)")
    return dict(degenerate_tris=deg, bad_normals=bad_n, flipped_tris=flipped)


def validate_wheel(B, D, problems, budget=(7000, 18000)):
    R = 0.5 * D
    W = 0.55 * D
    mn, mx = bounds(B)
    tol = 0.06
    if abs(mn[0] + R) > tol or abs(mx[0] - R) > tol or abs(mn[2] + R) > tol or abs(mx[2] - R) > tol:
        problems.append(f"wheel {D}: diameter bounds X/Z {mn[0]:.2f}..{mx[0]:.2f} / {mn[2]:.2f}..{mx[2]:.2f} != +-{R}")
    if abs(mn[1] + 0.5 * W) > tol or abs(mx[1] - 0.5 * W) > tol:
        problems.append(f"wheel {D}: width bounds Y {mn[1]:.2f}..{mx[1]:.2f} != +-{0.5 * W}")
    # tire lugs must reach the outer radius; the carcass stays slightly below (body < lugs)
    tris = B.tri_count()
    if not (budget[0] <= tris <= budget[1]):
        problems.append(f"wheel {D}: tris {tris} outside {budget[0]}..{budget[1]}")


def validate_wheelsusp(B, D, problems, budget=(7000, 18000)):
    C = 0.5 * D
    mn, mx = bounds(B)
    if min(mn) < -0.05 or max(mx) > D + 0.05:
        problems.append(f"wheelsusp {D}: bounds outside 0..{D} cell: {mn} .. {mx}")
    if abs(mx[2] - D) > 0.05:
        problems.append(f"wheelsusp {D}: top mounting face does not reach z = D ({mx[2]:.2f})")
    # clearance for the dynamic wheel: tire volume = |y - D/2| <= 0.275D and radius <= 0.5D around (D/2, D/2) in XZ
    pts = np.concatenate([all_points(B), centroid_points(B)])
    m = 0.25
    # (the concentric axle stub / hub flange inside the wheel hub bore, r <= 0.088*D, is allowed: it sits in the hub)
    in_band = np.abs(pts[:, 1] - C) < (0.275 * D - m)
    r_xz = np.hypot(pts[:, 0] - C, pts[:, 2] - C)
    bad = in_band & (r_xz < (0.5 * D - m)) & (r_xz > 0.088 * D + 0.2)
    if int(bad.sum()) > 0:
        q = pts[bad][0]
        problems.append(f"wheelsusp {D}: {int(bad.sum())} points intrude into the tire volume, e.g. ({q[0]:.2f}, {q[1]:.2f}, {q[2]:.2f})")
    tris = B.tri_count()
    if not (budget[0] <= tris <= budget[1]):
        problems.append(f"wheelsusp {D}: tris {tris} outside {budget[0]}..{budget[1]}")
    return int(bad.sum())


def validate_track_frame(B, L, W, problems, budget=(3500, 9000)):
    mn, mx = bounds(B)
    if mn[0] < -0.05 or mn[1] < -0.05 or mn[2] < -0.05 or mx[0] > L + 0.05 or mx[1] > W + 0.05 or mx[2] > 100.05:
        problems.append(f"trackframe {L}x{W}: bounds outside cell: {mn} .. {mx}")
    if abs(mx[2] - 100.0) > 0.05 or abs(mx[0] - L) > 0.05 or abs(mx[1] - W) > 0.05:
        problems.append(f"trackframe {L}x{W}: bounds do not reach the cell top/size: {mx}")
    if mn[2] < 7.95:
        problems.append(f"trackframe {L}x{W}: housing dips below z = 8 ({mn[2]:.2f})")
    pts = np.concatenate([all_points(B), centroid_points(B)])
    # belt loop silhouette: x in [35, L-35], z in [0, 90] must stay free
    inside = (pts[:, 0] > HULL_LEN + 0.3) & (pts[:, 0] < L - HULL_LEN - 0.3) & (pts[:, 2] < 90.5)
    n_inside = int(inside.sum())
    if n_inside > 0:
        q = pts[inside][0]
        problems.append(f"trackframe {L}x{W}: {n_inside} housing points inside the belt loop silhouette, e.g. ({q[0]:.2f}, {q[1]:.2f}, {q[2]:.2f})")
    tris = B.tri_count()
    if not (budget[0] <= tris <= budget[1]):
        problems.append(f"trackframe {L}x{W}: tris {tris} outside {budget[0]}..{budget[1]}")
    return n_inside


def validate_track_preview(B, L, W, problems, budget=(15000, 80000)):
    mn, mx = bounds(B)
    # belt lowest point sits on z = 0..0.3 (loop lifted by the polygon effect of arc pads), hull/deck reach x = 0..L, y = 0..W, z = 100
    if abs(mn[0]) > 0.06 or abs(mn[1]) > 0.06 or mn[2] < -0.06 or mn[2] > 0.30 or abs(mx[0] - L) > 0.06 or abs(mx[1] - W) > 0.06 or abs(mx[2] - 100.0) > 0.06:
        problems.append(f"track_preview: bounds {mn.round(2).tolist()}..{mx.round(2).tolist()} != [0,0..0.3]..[{L},{W},100]")
    if B.tri_count() > budget[1] or B.tri_count() < budget[0]:
        problems.append(f"track_preview: tris {B.tri_count()} outside {budget[0]}..{budget[1]}")
    # belt pads must keep clear of the static hulls (x <= 34 / x >= L-34) and the deck (z >= 91.5)
    meta = getattr(B, "pad_meta", None)
    bad = 0
    if meta:
        lo_x, hi_x, hi_z = 1e9, -1e9, -1e9
        for R, t in meta["pads"]:
            for lx, lz in PAD_PROBE_XZ:
                for ly in (-50.0, 50.0):
                    p = R @ V(lx, ly * W / 100.0, lz) + t
                    lo_x = min(lo_x, p[0])
                    hi_x = max(hi_x, p[0])
                    hi_z = max(hi_z, p[2])
                    if p[0] < HULL_LEN + 0.5 or p[0] > L - HULL_LEN - 0.5 or p[2] > 90.5:
                        bad += 1
        B.pad_meta["bounds_x"] = [round(lo_x, 2), round(hi_x, 2)]
        B.pad_meta["max_z"] = round(hi_z, 2)
        if bad:
            problems.append(f"track_preview: {bad} belt pad points hit the hull/deck (belt x {lo_x:.1f}..{hi_x:.1f}, z max {hi_z:.1f})")
    return bad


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


# real pad probe for the preview belt loop (filled in build_all from the actual pad mesh)
PAD_PROBE_XZ = [(-12.0, 0.4), (12.0, 0.4), (0.0, 4.0), (0.0, -4.0)]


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
    probe = pad_probe_xz(padB)
    PAD_PROBE_XZ[:] = probe

    for n in WHEEL_SIZES:
        D = 100.0 * n
        cfg = WHEEL_CFG[n]
        B = build_wheel(D, cfg)
        out.append((dict(
            asset=f"SM_Con_wheel_{n}", family="wheel", kind="wheel_dynamic",
            desc=(f"Dynamic off-road wheel {n}x{n} (diameter {D:.0f} cm, width {0.55 * D:.0f} cm): ribbed rubber tire with "
                  f"{cfg['lugs'] * 2} bevelled chevron tread lugs in two staggered rows + {cfg['lugs'] * 2} shoulder lugs, orange sidewall "
                  f"rings, deep-dish steel rim with orange beadlock rings and {cfg['lock_bolts']} beadlock bolts per side, {cfg['spokes']} heavy "
                  f"spokes (one orange pair), ventilated brake rotor, hub with {cfg['nuts']} lug nuts, centre cap and valve stems. "
                  f"Origin at wheel centre, axle along Y, spins around Y."),
            cell_cm=None, collision="box", nanite_requested=False,
            checks=dict(kind="wheel_dynamic", diameter_cm=D, radius_cm=0.5 * D, width_cm=0.55 * D, origin="wheel_centre", axis="Y"),
        ), B))

    for n in WHEEL_SIZES:
        D = 100.0 * n
        B = build_wheelsusp(D, SUSP_CFG[n])
        out.append((dict(
            asset=f"SM_Con_wheelsusp_{n}", family="wheel_suspension", kind="wheel_suspension",
            desc=(f"Static suspension tower {n}x{n} in cell space (0..{D:.0f} cm): bolted ceiling subframe (side rails, cross beams, "
                  f"gussets, mounting plates), ribbed drop tower with vents and orange hazard band, upper A-arm + lower trailing "
                  f"wishbone with bushings and ball joints, steering knuckle/hub carrier with studded hub flange, CV axle with ribbed "
                  f"rubber boot, coil-over with {SUSP_CFG[n]['coils']}-coil helix spring, piggyback reservoir, brake hose, sensor "
                  f"block/cable and rear splash guard. Clear of the dynamic wheel volume (only the concentric axle stub enters the hub)."),
            cell_cm=[D, D, D], collision="box", nanite_requested=False,
            checks=dict(kind="wheel_suspension", cell_cm=D, wheel_centre_cm=[0.5 * D, 0.5 * D, 0.5 * D], origin="cell_min_corner"),
        ), B))

    for tag, cfg in TRACK_CFG.items():
        L, W = cfg["L"], cfg["W"]
        B = build_track_preview(L, W, cfg, padB, rollerB, sprocketB, idlerB, probe)
        out.append((dict(
            asset=f"SM_Con_track_{tag}", family="track_preview", kind="track_preview",
            desc=(f"Full caterpillar track preview assembly {tag} ({L:.0f}x{W:.0f}x100 cm) in cell space: detailed housing frame "
                  f"(deck + end hulls), closed belt of detailed steel/rubber links with grousers, guide horns and hinge pins, "
                  f"{cfg['rollers']} road wheels per 100 cm width, toothed drive sprocket (r=34) and idler (r=28). Preview / icon "
                  f"mesh only (Nanite on)."),
            cell_cm=[L, W, 100.0], collision="box", nanite_requested=True,
            checks=dict(kind="track_preview", L_cm=L, W_cm=W, H_cm=100.0, origin="cell_min_corner"),
        ), B))

    for tag, cfg in TRACK_CFG.items():
        L, W = cfg["L"], cfg["W"]
        B = build_track_frame(L, W, cfg)
        out.append((dict(
            asset=f"SM_Con_trackframe_{tag}", family="track_frame", kind="track_frame",
            desc=(f"Static caterpillar housing {tag} ({L:.0f}x{W:.0f}x100 cm) in cell space: detailed top deck (z 91.5..100) with "
                  f"mounting plates, flush bolts, cross members, hatches and cable conduits; two end hulls (x 0..34, L-34..L) with "
                  f"bolted side armour panels, hazard stripes, gussets, I-beam ribs, end plates (access panel, orange hazard plate, "
                  f"service hatch, skid cover), tensioner adjuster caps, tow shackle rings and return-roller brackets. Belt loop "
                  f"silhouette (x 35..{L - 35:.0f}, z 0..90) left free for the dynamic belt/rollers/sprocket/idler."),
            cell_cm=[L, W, 100.0], collision="box", nanite_requested=False,
            checks=dict(kind="track_frame", L_cm=L, W_cm=W, H_cm=100.0, origin="cell_min_corner", belt_free_x=[HULL_LEN + 1.0, L - HULL_LEN - 1.0], belt_free_z=[0.0, 90.0]),
        ), B))

    out.append((dict(
        asset="SM_Con_trackpad", family="track_pad", kind="track_pad",
        desc="Detailed belt link centred at origin: 24 cm pitch (X) x 100 cm (Y, scaled by the actor to the track width) x 8 cm (Z); steel shoe plate, centre grouser bar reaching +4, two rubber contact pads, raised steel end-connector plates on +Z (outer ground face), stepped guide horn on -Z, hinge-pin knuckles at both X ends.",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_pad", size_cm=[24.0, 100.0, 8.0], origin="centre", outer_face="+Z"),
    ), padB))

    out.append((dict(
        asset="SM_Con_trackroller", family="track_roller", kind="track_roller",
        desc="Detailed road wheel radius 24 cm, axis Y, width 100 cm centred origin: rubber tire band with centre groove for the belt guide horn and rounded shoulders, dished steel side discs, dark hub collar and orange hub caps.",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_roller", radius_cm=24.0, width_cm=100.0, origin="centre", axis="Y"),
    ), rollerB))

    out.append((dict(
        asset="SM_Con_tracksprocket", family="track_sprocket", kind="track_sprocket",
        desc="Detailed drive sprocket radius 34 cm, axis Y, width 100 cm centred origin: two 12-tooth rings (trapezoid teeth, root valleys, 22 cm wide rows), backing web discs with bolt circles, central drum with orange band, hubs with orange caps.",
        cell_cm=None, collision="box", nanite_requested=False,
        checks=dict(kind="track_sprocket", radius_cm=34.0, width_cm=100.0, teeth=12, origin="centre", axis="Y"),
    ), sprocketB))

    out.append((dict(
        asset="SM_Con_trackidler", family="track_idler", kind="track_idler",
        desc="Detailed idler wheel radius 28 cm, axis Y, width 100 cm centred origin: rubber rim with centre groove, twin dished steel discs with bolt circles and orange accent rings, central hub drum, orange hub caps.",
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
        qual = geometry_quality(B, problems, name)
        mn, mx = bounds(B)
        size = mx - mn
        tris = B.tri_count()
        stats = digest_slots(B)
        slots = [s for s, *_ in B.arrays()]
        kind = spec["checks"]["kind"]
        extra = {}
        if kind == "wheel_dynamic":
            validate_wheel(B, spec["checks"]["diameter_cm"], problems)
        elif kind == "wheel_suspension":
            extra["tire_intrusion_points"] = validate_wheelsusp(B, spec["checks"]["cell_cm"], problems)
        elif kind == "track_frame":
            extra["belt_loop_points_inside"] = validate_track_frame(B, spec["checks"]["L_cm"], spec["checks"]["W_cm"], problems)
        elif kind == "track_preview":
            validate_track_preview(B, spec["checks"]["L_cm"], spec["checks"]["W_cm"], problems)
            meta = getattr(B, "pad_meta", None)
            if meta:
                spec["checks"]["pads"] = meta["n_pads"]
                spec["checks"]["loop_lift_cm"] = round(meta["lift"], 3)
                spec["checks"]["belt_bounds_x_cm"] = meta.get("bounds_x")
                spec["checks"]["belt_max_z_cm"] = meta.get("max_z")
        elif kind == "track_pad":
            validate_box_centred(B, 12.0, 100.0, -4.0, 4.0, 100, 220, "track_pad", problems)
        elif kind == "track_roller":
            validate_box_centred(B, 24.0, 100.0, -24.0, 24.0, 450, 760, "track_roller", problems)
        elif kind == "track_sprocket":
            validate_box_centred(B, 34.0, 100.0, -34.0, 34.0, 800, 1350, "track_sprocket", problems)
        elif kind == "track_idler":
            validate_box_centred(B, 28.0, 100.0, -28.0, 28.0, 400, 820, "track_idler", problems)

        spec["checks"].update(qual)
        spec["checks"].update(extra)

        arrs = B.arrays()
        doc, gstats = build_gltf(name, arrs, extras={"family": spec["family"], "kind": kind, "stage": STAGE, "desc": spec["desc"]},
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
            "stage": STAGE,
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
