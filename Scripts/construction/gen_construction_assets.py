#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5 (Agent BLOCKS) - procedural high-poly construction & industrial meshes (glTF 2.0).

Pure Python + numpy, deterministic. Writes self-contained glTF 2.0 files (embedded base64 buffer) to
SourceArt/Construction/Generated/ plus manifest_generated.json.

Authoring space (all numeric values in CM):
    +X forward, +Y right, +Z up. Pivot (0,0,0) = min corner of the block's physical cell box.
    glTF export maps authoring (x, y, z) cm -> glTF (x, z, y) / 100 m (Interchange imports glTF
    (gx, gy, gz) as UE (gx, gz, gy) * 100 cm, verified against the vegetation import report) and
    swaps triangle winding so triangles stay CCW-outward in glTF (right-handed) space.
UV0: per-part planar box mapping scaled in METRES (1 UV = 1 m), except solar cell tops (one cell = 0..1).

Meshes (25):
  construction (1 m cell, renderer scales by grid cell):
    SM_Con_{wood,stone}_{block,wall,floor,ceiling,corner,stairs,slope,frame}, SM_Con_pipe
  functional (real physical size, renderer scale 1.0):
    SM_Con_container (100x100x100), SM_Con_battery_large (100x100x100), SM_Con_battery_small (25x25x50),
    SM_Con_solar_panel (200x100x25), SM_Con_refiner (200x100x100), SM_Con_assembler (200x100x100)
  tools:
    SM_Tool_Mallet (~45 cm), SM_Tool_Pickaxe (~70 cm)

Usage: python Scripts/construction/gen_construction_assets.py [--out DIR] [--only SUBSTR]
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import time
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
DEFAULT_OUT = ROOT / "SourceArt" / "Construction" / "Generated"

# texture slots (glTF material / primitive names)
WOOD, WFRAME, STONE = "WoodPlanks", "WoodFrame", "StoneBrick"
METAL, MORANGE, MDARK, MLIGHT = "MetalPanel", "MetalOrange", "MetalDark", "MetalLight"
COPPER, DEVICE, SOLAR, RUBBER = "Copper", "DeviceMetal", "SolarCells", "Rubber"
LED_G, LED_O, LED_C, LED_R = "LED_Green", "LED_Orange", "LED_Cyan", "LED_Red"

SLOT_PREVIEW = {
    WOOD: ((0.60, 0.44, 0.27), 0.0, 0.80), WFRAME: ((0.38, 0.27, 0.17), 0.0, 0.82),
    STONE: ((0.50, 0.50, 0.50), 0.0, 0.88), METAL: ((0.62, 0.66, 0.72), 0.5, 0.42),
    MORANGE: ((1.0, 0.42, 0.10), 0.4, 0.42), MDARK: ((0.16, 0.18, 0.21), 0.7, 0.45),
    MLIGHT: ((0.80, 0.82, 0.85), 0.8, 0.35), COPPER: ((0.85, 0.46, 0.22), 0.9, 0.35),
    DEVICE: ((0.20, 0.22, 0.25), 0.9, 0.45), SOLAR: ((0.09, 0.20, 0.46), 0.3, 0.10),
    RUBBER: ((0.08, 0.085, 0.09), 0.0, 0.88), LED_G: ((0.1, 0.9, 0.3), 0.0, 0.3),
    LED_O: ((1.0, 0.42, 0.06), 0.0, 0.3), LED_C: ((0.1, 0.75, 1.0), 0.0, 0.3),
    LED_R: ((1.0, 0.1, 0.06), 0.0, 0.3),
}

E = np.eye(3)
Z3 = np.zeros(3)


def V(*a):
    return np.array(a, dtype=np.float64)


# =============================================================================================
# Builder
# =============================================================================================

class Builder:
    def __init__(self, name):
        self.name = name
        self.order = []
        self.data = {}

    def _d(self, slot):
        if slot not in self.data:
            self.data[slot] = {"P": [], "N": [], "UV": [], "T": [], "nv": 0}
            self.order.append(slot)
        return self.data[slot]

    def add(self, slot, P, N, UV, T):
        d = self._d(slot)
        P = np.asarray(P, dtype=np.float64).reshape(-1, 3)
        N = np.asarray(N, dtype=np.float64).reshape(-1, 3)
        UV = np.asarray(UV, dtype=np.float64).reshape(-1, 2)
        T = np.asarray(T, dtype=np.int64).reshape(-1, 3) + d["nv"]
        d["P"].append(P)
        d["N"].append(N)
        d["UV"].append(UV)
        d["T"].append(T)
        d["nv"] += len(P)

    def arrays(self):
        out = []
        for slot in self.order:
            d = self.data[slot]
            if not d["P"]:
                continue
            out.append((slot, np.concatenate(d["P"]), np.concatenate(d["N"]), np.concatenate(d["UV"]), np.concatenate(d["T"])))
        return out

    def tri_count(self):
        return int(sum(int(t.size) for d in self.data.values() for t in d["T"]) // 3)

    def bounds(self):
        Ps = [np.concatenate(d["P"]) for d in self.data.values() if d["P"]]
        P = np.concatenate(Ps)
        return P.min(axis=0), P.max(axis=0)

    def transformed(self, flip_z, cz):
        """Returns a new Builder with z -> cz - z (normals z flipped, winding reversed)."""
        nb = Builder(self.name)
        for slot, P, N, UV, T in self.arrays():
            P2 = P.copy()
            P2[:, 2] = cz - P2[:, 2]
            N2 = N.copy()
            N2[:, 2] = -N2[:, 2]
            T2 = T[:, [0, 2, 1]]
            # keep vertex order (only triangles re-wound) - UVs stay valid
            nb.add(slot, P2, N2, UV, T2)
        return nb


# =============================================================================================
# Emission primitives (winding auto-fixed toward an outward hint in authoring space)
# =============================================================================================

def emit_tri(B, slot, P, N, UV, hint):
    P = np.asarray(P, float)
    N = np.asarray(N, float)
    UV = np.asarray(UV, float)
    c = np.cross(P[1] - P[0], P[2] - P[0])
    if np.dot(c, hint) < 0:
        P = P[[0, 2, 1]]
        N = N[[0, 2, 1]]
        UV = UV[[0, 2, 1]]
    B.add(slot, P, N, UV, [(0, 1, 2)])


def emit_quad(B, slot, P, N, UV, hint):
    P = np.asarray(P, float)
    N = np.asarray(N, float)
    UV = np.asarray(UV, float)
    c = np.cross(P[1] - P[0], P[2] - P[0]) + np.cross(P[2] - P[0], P[3] - P[0])
    if np.dot(c, hint) < 0:
        P = P[[0, 3, 2, 1]]
        N = N[[0, 3, 2, 1]]
        UV = UV[[0, 3, 2, 1]]
    B.add(slot, P, N, UV, [(0, 1, 2), (0, 2, 3)])


def planar_uv(P, n, s=1.0 / 100.0, off=(0.0, 0.0)):
    a = np.abs(n)
    if a[0] >= a[1] and a[0] >= a[2]:
        uv = np.stack([P[:, 1], P[:, 2]], axis=-1)
    elif a[1] >= a[2]:
        uv = np.stack([P[:, 0], P[:, 2]], axis=-1)
    else:
        uv = np.stack([P[:, 0], P[:, 1]], axis=-1)
    return uv * s + np.array(off)[None, :]


# =============================================================================================
# Chamfered boxes
# =============================================================================================

def _box_core(B, slot, lo, hi, bevel, R, center, uv_scale=1.0, uv_off=(0.0, 0.0), top_uv=None):
    lo = np.asarray(lo, float)
    hi = np.asarray(hi, float)
    R = np.asarray(R, float)
    center = np.asarray(center, float)

    def xf(P):
        return P @ R.T + center

    def xfn(N):
        return N @ R.T

    def face_uv(P, n, axis=None, sign=None):
        if top_uv is not None and axis == 2 and sign > 0:
            lo_t = lo[:2] + b
            hi_t = hi[:2] - b
            u = (P[:, 0] - lo_t[0]) / max(hi_t[0] - lo_t[0], 1e-6)
            v = (P[:, 1] - lo_t[1]) / max(hi_t[1] - lo_t[1], 1e-6)
            u0, v0, u1, v1 = top_uv
            return np.stack([u0 + u * (u1 - u0), v0 + v * (v1 - v0)], axis=-1)
        return planar_uv(P, n, uv_scale, uv_off)

    size = hi - lo
    b = max(0.0, min(bevel, 0.45 * float(size.min())))

    def emit_face(axis, sign, n_local):
        u, v = (axis + 1) % 3, (axis + 2) % 3
        pts = []
        for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            s = [0, 0, 0]
            s[axis] = sign
            s[u] = su
            s[v] = sv
            p = np.zeros(3)
            for k in range(3):
                base = hi[k] if s[k] > 0 else lo[k]
                p[k] = base if k == axis else base - s[k] * b
            pts.append(p)
        Pl = np.array(pts)
        Pg = xf(Pl)
        ng = xfn(n_local)
        N = np.repeat(ng[None, :], 4, axis=0)
        UV = face_uv(Pl, ng, axis, sign)
        emit_quad(B, slot, Pg, N, UV, ng)

    # faces
    for axis in range(3):
        for sign in (-1, 1):
            n_local = np.zeros(3)
            n_local[axis] = sign
            emit_face(axis, sign, n_local)
    if b <= 1e-5:
        return

    # vertex on a face: (axis, signs[3]) with signs[axis] = face side
    def fvert(axis, sx, sy, sz):
        s = (sx, sy, sz)
        p = np.zeros(3)
        for k in range(3):
            base = hi[k] if s[k] > 0 else lo[k]
            p[k] = base if k == axis else base - s[k] * b
        return p

    # edges
    for a in range(3):
        for c in range(a + 1, 3):
            r = 3 - a - c
            for sa in (-1, 1):
                for sc in (-1, 1):
                    def mk(sr):
                        s = [0, 0, 0]
                        s[a] = sa
                        s[r] = sr
                        s[c] = sc
                        return s
                    s0, s1 = mk(-1), mk(1)
                    # on face a with r = s0 / s1
                    va0 = fvert(a, *s0)
                    va1 = fvert(a, *s1)
                    vc1 = fvert(c, *s1)
                    vc0 = fvert(c, *s0)
                    Pl = np.array([va0, va1, vc1, vc0])
                    nl = np.zeros(3)
                    nl[a] = sa
                    nl[c] = sc
                    nl /= np.linalg.norm(nl)
                    Pg = xf(Pl)
                    ng = xfn(nl)
                    N = np.repeat(ng[None, :], 4, axis=0)
                    UV = planar_uv(Pl, ng, uv_scale, uv_off)
                    emit_quad(B, slot, Pg, N, UV, ng)

    # corners
    for sx in (-1, 1):
        for sy in (-1, 1):
            for sz in (-1, 1):
                Pl = np.array([fvert(0, sx, sy, sz), fvert(1, sx, sy, sz), fvert(2, sx, sy, sz)])
                nl = np.array([sx, sy, sz], float)
                nl /= np.linalg.norm(nl)
                Pg = xf(Pl)
                ng = xfn(nl)
                N = np.repeat(ng[None, :], 3, axis=0)
                UV = planar_uv(Pl, ng, uv_scale, uv_off)
                emit_tri(B, slot, Pg, N, UV, ng)


def abox(B, slot, x0, x1, y0, y1, z0, z1, bevel=0.8, top_uv=None, uv_scale=1.0, uv_off=(0.0, 0.0)):
    if x1 < x0: x0, x1 = x1, x0
    if y1 < y0: y0, y1 = y1, y0
    if z1 < z0: z0, z1 = z1, z0
    _box_core(B, slot, V(x0, y0, z0), V(x1, y1, z1), bevel, E, Z3, uv_scale, uv_off, top_uv)


def obox(B, slot, center, size, R=None, bevel=0.8, top_uv=None, uv_scale=1.0, uv_off=(0.0, 0.0)):
    if R is None:
        R = E
    size = np.asarray(size, float)
    _box_core(B, slot, -size * 0.5, size * 0.5, bevel, np.asarray(R, float), np.asarray(center, float), uv_scale, uv_off, top_uv)


def frame_from_axis(ex, up=(0.0, 1.0, 0.0)):
    ex = np.asarray(ex, float)
    ex = ex / np.linalg.norm(ex)
    up = np.asarray(up, float)
    if abs(float(np.dot(ex, up))) > 0.98:
        up = V(1.0, 0.0, 0.0)
    ez = np.cross(ex, up)
    ez /= np.linalg.norm(ez)
    ey = np.cross(ez, ex)
    return np.stack([ex, ey, ez], axis=1)


def beam(B, slot, p0, p1, w, h, bevel=0.8, up=(0.0, 1.0, 0.0)):
    p0 = np.asarray(p0, float)
    p1 = np.asarray(p1, float)
    d = p1 - p0
    L = float(np.linalg.norm(d))
    R = frame_from_axis(d, up)
    obox(B, slot, (p0 + p1) * 0.5, (L, w, h), R, bevel)


# =============================================================================================
# Cylinders / tubes / bolts / prisms / frustum
# =============================================================================================

def _basis(axis):
    a = np.asarray(axis, float)
    a = a / np.linalg.norm(a)
    ref = V(0.0, 0.0, 1.0) if abs(a[2]) < 0.9 else V(1.0, 0.0, 0.0)
    u = np.cross(a, ref)
    u /= np.linalg.norm(u)
    v = np.cross(a, u)
    return a, u, v


def cyl(B, slot, p0, p1, r0, r1=None, sides=12, caps=(True, True), phase=0.0, uv_scale=1.0, cap_slot=None):
    if r1 is None:
        r1 = r0
    p0 = np.asarray(p0, float)
    p1 = np.asarray(p1, float)
    L = float(np.linalg.norm(p1 - p0))
    a, u, v = _basis(p1 - p0)
    ang = phase + np.arange(sides + 1) * (2 * math.pi / sides)
    rad = np.cos(ang)[:, None] * u[None, :] + np.sin(ang)[:, None] * v[None, :]
    b0 = p0[None, :] + rad * r0
    b1 = p1[None, :] + rad * r1
    rmean = 0.5 * (r0 + r1)
    circ = 2 * math.pi * rmean / 100.0 * uv_scale
    slope_n = a * ((r0 - r1) / max(L, 1e-6))
    cap_slot = cap_slot or slot
    for k in range(sides):
        k2 = k + 1
        P = np.array([b0[k], b0[k2], b1[k2], b1[k]])
        n0 = rad[k] - slope_n
        n0 /= np.linalg.norm(n0)
        n1 = rad[k2] - slope_n
        n1 /= np.linalg.norm(n1)
        N = np.array([n0, n1, n1, n0])
        u0 = circ * k / sides
        u1 = circ * (k + 1) / sides
        UV = np.array([[u0, 0.0], [u1, 0.0], [u1, L / 100.0 * uv_scale], [u0, L / 100.0 * uv_scale]])
        emit_quad(B, slot, P, N, UV, rad[k] + rad[k2])
    # caps (triangle fan from centre)
    if caps[0] and r0 > 1e-6:
        n = -a
        UV = planar_uv(b0, n, uv_scale / 100.0)
        for k in range(sides):
            P = np.array([p0, b0[k], b0[k + 1]])
            N = np.repeat(n[None, :], 3, axis=0)
            uvc = np.array([0.5 * (UV[k] + UV[k + 1]), UV[k], UV[k + 1]])
            emit_tri(B, cap_slot, P, N, uvc, n)
    if caps[1] and r1 > 1e-6:
        n = a
        UV = planar_uv(b1, n, uv_scale / 100.0)
        for k in range(sides):
            P = np.array([p1, b1[k], b1[k + 1]])
            N = np.repeat(n[None, :], 3, axis=0)
            uvc = np.array([0.5 * (UV[k] + UV[k + 1]), UV[k], UV[k + 1]])
            emit_tri(B, cap_slot, P, N, uvc, n)


def tube(B, slot, p0, p1, r_out, r_in, sides=20, phase=0.0, uv_scale=1.0, annular=True):
    p0 = np.asarray(p0, float)
    p1 = np.asarray(p1, float)
    L = float(np.linalg.norm(p1 - p0))
    a, u, v = _basis(p1 - p0)
    ang = phase + np.arange(sides + 1) * (2 * math.pi / sides)
    rad = np.cos(ang)[:, None] * u[None, :] + np.sin(ang)[:, None] * v[None, :]
    o0 = p0[None, :] + rad * r_out
    o1 = p1[None, :] + rad * r_out
    i0 = p0[None, :] + rad * r_in
    i1 = p1[None, :] + rad * r_in
    co = 2 * math.pi * r_out / 100.0 * uv_scale
    ci = 2 * math.pi * r_in / 100.0 * uv_scale
    for k in range(sides):
        k2 = k + 1
        # outer
        P = np.array([o0[k], o0[k2], o1[k2], o1[k]])
        N = np.array([rad[k], rad[k2], rad[k2], rad[k]])
        UV = np.array([[co * k / sides, 0], [co * (k + 1) / sides, 0], [co * (k + 1) / sides, L / 100], [co * k / sides, L / 100]])
        emit_quad(B, slot, P, N, UV, rad[k] + rad[k2])
        # inner (facing inward)
        P = np.array([i0[k], i0[k2], i1[k2], i1[k]])
        N = np.array([-rad[k], -rad[k2], -rad[k2], -rad[k]])
        UV = np.array([[ci * k / sides, 0], [ci * (k + 1) / sides, 0], [ci * (k + 1) / sides, L / 100], [ci * k / sides, L / 100]])
        emit_quad(B, slot, P, N, UV, -(rad[k] + rad[k2]))
        if annular:
            # end annulus at p0 (normal -a)
            P = np.array([o0[k], o0[k2], i0[k2], i0[k]])
            N = np.repeat((-a)[None, :], 4, axis=0)
            UV = planar_uv(P, -a, uv_scale / 100.0)
            emit_quad(B, slot, P, N, UV, -a)
            # end annulus at p1 (normal +a)
            P = np.array([o1[k], o1[k2], i1[k2], i1[k]])
            N = np.repeat(a[None, :], 4, axis=0)
            UV = planar_uv(P, a, uv_scale / 100.0)
            emit_quad(B, slot, P, N, UV, a)


def bolt(B, pos, axis, r=1.1, h=0.95, slot=MDARK, washer=True):
    pos = np.asarray(pos, float)
    a = np.asarray(axis, float)
    a = a / np.linalg.norm(a)
    hw = 0.0
    if washer:
        hw = h * 0.26
        cyl(B, slot, pos, pos + a * hw, r * 1.78, sides=8, caps=(False, True), phase=math.pi / 8)
    cyl(B, slot, pos + a * (hw * 0.6), pos + a * h, r, r * 0.80, sides=6, caps=(False, True), phase=0.25)


def bolt_in(B, tip, axis_out, r=1.1, h=1.0, slot=MDARK):
    """Flush hex bolt cap that ends exactly at `tip` (on the outer cell boundary) and extends inward."""
    a = np.asarray(axis_out, float)
    a = a / np.linalg.norm(a)
    tip = np.asarray(tip, float)
    base = tip - a * h
    cyl(B, slot, base, tip - a * 0.28 * h, r, r * 0.96, sides=6, caps=(False, False), phase=0.25)
    cyl(B, slot, tip - a * 0.28 * h, tip, r * 0.96, r * 0.78, sides=6, caps=(False, True), phase=0.25)


def prism_xz(B, slot, poly, y0, y1, uv_scale=1.0):
    """Extruded convex polygon in the XZ plane (list of (x, z)), spanning y0..y1."""
    poly = [(float(x), float(z)) for x, z in poly]
    c = np.array([sum(p[0] for p in poly) / len(poly), sum(p[1] for p in poly) / len(poly)])
    n = len(poly)
    # side walls
    for i in range(n):
        x0, z0 = poly[i]
        x1, z1 = poly[(i + 1) % n]
        ex = np.array([x1 - x0, 0.0, z1 - z0])
        nrm = np.array([ex[2], 0.0, -ex[0]])
        mid = np.array([(x0 + x1) * 0.5, 0.0, (z0 + z1) * 0.5])
        cmid = np.array([c[0], 0.0, c[1]])
        if np.dot(nrm, mid - cmid) < 0:
            nrm = -nrm
        nrm /= (np.linalg.norm(nrm) + 1e-12)
        P = np.array([[x0, y0, z0], [x1, y0, z1], [x1, y1, z1], [x0, y1, z0]])
        N = np.repeat(nrm[None, :], 4, axis=0)
        UV = planar_uv(P, nrm, uv_scale)
        emit_quad(B, slot, P, N, UV, nrm)
    # caps (fan around centroid)
    for yy, sgn in ((y0, -1.0), (y1, 1.0)):
        nrm = V(0.0, sgn, 0.0)
        ctr = V(c[0], yy, c[1])
        for i in range(n):
            x0, z0 = poly[i]
            x1, z1 = poly[(i + 1) % n]
            P = np.array([ctr, V(x0, yy, z0), V(x1, yy, z1)])
            N = np.repeat(nrm[None, :], 3, axis=0)
            UV = planar_uv(P, nrm, uv_scale)
            emit_tri(B, slot, P, N, UV, nrm)


def frustum_rect(B, slot, r0, z0, r1, z1, inward=False, uv_scale=1.0):
    """Rectangular frustum walls without top/bottom caps. r = (x0, y0, x1, y1) at z0 / z1."""
    def corners(r, z):
        return [V(r[0], r[1], z), V(r[2], r[1], z), V(r[2], r[3], z), V(r[0], r[3], z)]
    b = corners(r0, z0)
    t = corners(r1, z1)
    sgn = -1.0 if inward else 1.0
    ctr = np.array([(r0[0] + r0[2] + r1[0] + r1[2]) * 0.25, (r0[1] + r0[3] + r1[1] + r1[3]) * 0.25, 0.5 * (z0 + z1)])
    for i in range(4):
        j = (i + 1) % 4
        P = np.array([b[i], b[j], t[j], t[i]])
        mid = P.mean(axis=0)
        nrm = np.cross(P[1] - P[0], P[3] - P[0])
        if np.dot(nrm, mid - ctr) < 0:
            nrm = -nrm
        nrm = nrm / (np.linalg.norm(nrm) + 1e-12) * sgn
        N = np.repeat(nrm[None, :], 4, axis=0)
        UV = planar_uv(P, nrm, uv_scale)
        emit_quad(B, slot, P, N, UV, nrm)


# =============================================================================================
# WOOD family
# =============================================================================================

def mesh_wood_block(B):
    # 5 horizontal plank layers, each split into 2 boards along X (plank panel 2.0..98.0, z 0.8..98.8)
    for i in range(5):
        z0 = 0.8 + i * 19.68
        z1 = z0 + 18.68
        abox(B, WOOD, 2.0, 49.7, 2.0, 98.0, z0, z1, 0.9)
        abox(B, WOOD, 50.3, 98.0, 2.0, 98.0, z0, z1, 0.9)
    # corner posts (1.2 cm inset from the X/Y cell bounds so outer bolt heads stay inside the cell)
    for cx in (1.2, 88.8):
        for cy in (1.2, 88.8):
            abox(B, WFRAME, cx, cx + 10.0, cy, cy + 10.0, 0.0, 100.0, 1.1)
    # top cross beams
    for cx in (28.0, 65.0):
        abox(B, WFRAME, cx, cx + 7.0, 11.2, 88.8, 96.6, 100.0, 0.8)
    # side rails on +-Y and +-X faces (proud of the plank panel, between the corner posts)
    for yy in ((96.9, 98.9), (1.1, 3.1)):
        abox(B, WFRAME, 11.2, 88.8, yy[0], yy[1], 45.0, 55.0, 0.7)
    for xx in ((96.9, 98.9), (1.1, 3.1)):
        abox(B, WFRAME, xx[0], xx[1], 11.2, 88.8, 45.0, 55.0, 0.7)
    # iron corner straps along the faces (bottom & top)
    for zz in ((13.0, 22.0), (78.0, 87.0)):
        for (ya, yb) in ((11.2, 25.0), (75.0, 88.8)):
            abox(B, MDARK, 98.0, 98.9, ya, yb, zz[0], zz[1], 0.0)
            abox(B, MDARK, 1.1, 2.0, ya, yb, zz[0], zz[1], 0.0)
        for (xa, xb) in ((11.2, 25.0), (75.0, 88.8)):
            abox(B, MDARK, xa, xb, 98.0, 98.9, zz[0], zz[1], 0.0)
            abox(B, MDARK, xa, xb, 1.1, 2.0, zz[0], zz[1], 0.0)
    # bolts: corner posts, straps, rails
    for cx in (1.2, 88.8):
        for cy in (1.2, 88.8):
            xo = 98.8 if cx > 50 else 1.2
            yo = 98.8 if cy > 50 else 1.2
            ax = V(1, 0, 0) if cx > 50 else V(-1, 0, 0)
            ay = V(0, 1, 0) if cy > 50 else V(0, -1, 0)
            for zz in (28.0, 72.0):
                bolt(B, V(xo, cy + 5.0, zz), ax)
                bolt(B, V(cx + 5.0, yo, zz), ay)
    for (xo, ax) in ((98.9, V(1, 0, 0)), (1.1, V(-1, 0, 0))):
        for yc in (15.0, 85.0):
            for zc in (17.5, 82.5):
                bolt(B, V(xo, yc, zc), ax, r=0.95, h=0.8)
    for (yo, ay) in ((98.9, V(0, 1, 0)), (1.1, V(0, -1, 0))):
        for xc in (15.0, 85.0):
            for zc in (17.5, 82.5):
                bolt(B, V(xc, yo, zc), ay, r=0.95, h=0.8)
    for (yo, ay) in ((98.9, V(0, 1, 0)), (1.1, V(0, -1, 0))):
        for xc in (22.0, 78.0):
            bolt(B, V(xc, yo, 50.0), ay)
    for (xo, ax) in ((98.9, V(1, 0, 0)), (1.1, V(-1, 0, 0))):
        for yc in (22.0, 78.0):
            bolt(B, V(xo, yc, 50.0), ax)


def _stone_shell(B, faces, bevel=1.5):
    """Generic irregular masonry shell on selected faces of a [0,100]^3 cell.
    faces: iterable of '+x','-x','+y','-y','+z','-z'."""
    gap = 1.0
    depth = 6.0
    base = 1.0
    outer = base + depth
    # 5 courses along Z for side faces
    courses = [(0.5 + k * 19.9, 0.5 + k * 19.9 + 18.9) for k in range(5)]

    def splits(total, n, seed):
        rng = np.random.default_rng(seed)
        if n == 1:
            return [(0.0, total)]
        w = np.array([1.0 + rng.uniform(-0.10, 0.10) for _ in range(n)])
        w = w / w.sum() * (total - gap * (n - 1))
        out = []
        pos = 0.0
        for wi in w:
            out.append((pos, pos + wi))
            pos += wi + gap
        return out

    for face in faces:
        if face in ("+x", "-x"):
            x0 = 93.0 if face == "+x" else base
            for ci, (z0, z1) in enumerate(courses):
                n = 3 if ci % 2 == 0 else 4
                for (a, b) in splits(98.4, n, 100 + ci * 7 + (0 if face == "+x" else 50)):
                    abox(B, STONE, x0, x0 + depth, 0.8 + a, 0.8 + b, z0, z1, bevel)
        elif face in ("+y", "-y"):
            y0 = 93.0 if face == "+y" else base
            for ci, (z0, z1) in enumerate(courses):
                n = 3 if ci % 2 == 0 else 2
                for (a, b) in splits(85.2, n, 200 + ci * 11 + (0 if face == "+y" else 70)):
                    abox(B, STONE, 7.4 + a, 7.4 + b, y0, y0 + depth, z0, z1, bevel)
        elif face in ("+z", "-z"):
            z0 = 93.0 if face == "+z" else base
            for ix in range(2):
                for iy in range(2):
                    if face == "+z":
                        x0, x1 = (7.4, 49.6) if ix == 0 else (50.4, 92.6)
                    else:
                        x0, x1 = (1.0, 49.4) if ix == 0 else (50.6, 99.0)
                    y0, y1 = (7.4, 49.6) if iy == 0 else (50.4, 92.6)
                    abox(B, STONE, x0, x1, y0, y1, z0, z0 + depth, bevel + 0.1)


def mesh_stone_block(B):
    abox(B, STONE, 2.4, 97.6, 2.4, 97.6, 2.4, 97.6, 0.0)
    _stone_shell(B, ("+x", "-x", "+y", "-y", "+z", "-z"), bevel=1.5)
    # iron tie plates + flush bolts on all four side faces (plates sit on the brick shell within the cell)
    for zc in (30.0, 70.0):
        for (yc, yoff) in ((14.0, 0), (86.0, 1)):
            # +-X faces
            abox(B, MDARK, 98.8, 100.0, yc - 8.0, yc + 8.0, zc - 2.6, zc + 2.6, 0.0)
            abox(B, MDARK, 0.0, 1.2, yc - 8.0, yc + 8.0, zc - 2.6, zc + 2.6, 0.0)
            bolt_in(B, V(100.0, yc, zc), V(1, 0, 0), r=1.0, h=1.0)
            bolt_in(B, V(0.0, yc, zc), V(-1, 0, 0), r=1.0, h=1.0)
            # +-Y faces
            abox(B, MDARK, yc - 8.0, yc + 8.0, 98.8, 100.0, zc - 2.6, zc + 2.6, 0.0)
            abox(B, MDARK, yc - 8.0, yc + 8.0, 0.0, 1.2, zc - 2.6, zc + 2.6, 0.0)
            bolt_in(B, V(yc, 100.0, zc), V(0, 1, 0), r=1.0, h=1.0)
            bolt_in(B, V(yc, 0.0, zc), V(0, -1, 0), r=1.0, h=1.0)
            # inner bolt heads on the plates
            if yoff == 0:
                bolt(B, V(98.8, yc, zc), V(-1, 0, 0), r=0.85, h=0.8)
                bolt(B, V(1.2, yc, zc), V(1, 0, 0), r=0.85, h=0.8)
                bolt(B, V(yc, 98.8, zc), V(0, -1, 0), r=0.85, h=0.8)
                bolt(B, V(yc, 1.2, zc), V(0, 1, 0), r=0.85, h=0.8)


def mesh_wood_wall(B):
    # posts & rails (WoodFrame) occupy the wall slab Y in [41,59]; all geometry stays inside the cell
    for x0 in (0.0, 92.0):
        abox(B, WFRAME, x0, x0 + 8.0, 41.0, 59.0, 0.0, 100.0, 0.9)
    for z0 in (0.0, 92.0):
        abox(B, WFRAME, 8.0, 92.0, 41.0, 59.0, z0, z0 + 8.0, 0.9)
    # 7 vertical planks
    lane = (83.6 - 6 * 0.7) / 7.0
    for i in range(7):
        x0 = 8.2 + i * (lane + 0.7)
        abox(B, WOOD, x0, x0 + lane, 42.2, 57.8, 8.2, 91.8, 0.7)
    # mid rails both faces (proud of the planks)
    for yy in ((41.2, 43.0), (57.0, 58.8)):
        abox(B, WFRAME, 8.2, 91.8, yy[0], yy[1], 45.5, 54.5, 0.5)
    # diagonal braces on both faces (proud of the planks, inside the 41..59 slab)
    beam(B, WFRAME, V(12.0, 41.8, 11.0), V(88.0, 41.8, 89.0), 1.6, 8.0, 0.5, up=(0, 1, 0))
    beam(B, WFRAME, V(12.0, 58.2, 89.0), V(88.0, 58.2, 11.0), 1.6, 8.0, 0.5, up=(0, 1, 0))
    # iron joint plates at the four corners on both faces (flush with the wall slab faces)
    for (xc, zc, xa, xb) in ((5.4, 5.6, 0.0, 10.8), (5.4, 94.4, 0.0, 10.8), (94.6, 5.6, 89.2, 100.0), (94.6, 94.4, 89.2, 100.0)):
        for (ya, yb, ax) in ((41.0, 41.9, V(0, -1, 0)), (58.1, 59.0, V(0, 1, 0))):
            abox(B, MDARK, xa, xb, ya, yb, zc - 4.6, zc + 4.6, 0.35)
            for dz in (-2.4, 2.4):
                bolt_in(B, V(xc, 41.0 if ax[1] < 0 else 59.0, zc + dz), ax, r=0.9, h=0.9)
    # bolts through mid rails (flush from both wall faces) and brace ends
    for xx in (20.0, 36.0, 64.0, 80.0):
        bolt_in(B, V(xx, 41.0, 50.0), V(0, -1, 0), r=0.9, h=0.95)
        bolt_in(B, V(xx, 59.0, 50.0), V(0, 1, 0), r=0.9, h=0.95)
    for (xb, zb) in ((15.0, 16.5), (85.0, 83.5)):
        bolt_in(B, V(xb, 41.0, zb), V(0, -1, 0), r=0.95, h=1.0)
    for (xb, zb) in ((15.0, 83.5), (85.0, 16.5)):
        bolt_in(B, V(xb, 59.0, zb), V(0, 1, 0), r=0.95, h=1.0)


def mesh_stone_wall(B):
    abox(B, STONE, 0.4, 99.6, 45.0, 55.0, 0.4, 99.6, 0.0)
    courses = [(0.5 + k * 19.9, 0.5 + k * 19.9 + 18.9) for k in range(5)]

    def splits(total, n, seed):
        rng = np.random.default_rng(seed)
        if n == 1:
            return [(-total * 0.5, total * 0.5 + 0.0)]
        w = np.array([1.0 + rng.uniform(-0.10, 0.10) for _ in range(n)])
        w = w / w.sum() * (total - 1.0 * (n - 1))
        out = []
        pos = 0.0
        for wi in w:
            out.append((pos, pos + wi))
            pos += wi + 1.0
        return out

    # +-Y face bricks (two skins)
    for side, (ya, yb, seed0) in enumerate(((41.0, 46.6, 300), (53.4, 59.0, 400))):
        for ci, (z0, z1) in enumerate(courses):
            n = 3 if ci % 2 == 0 else 4
            for (a, b) in splits(98.0, n, seed0 + ci * 13):
                abox(B, STONE, 1.0 + a, 1.0 + b, ya, yb, z0, z1, 1.4)
    # +-X end bricks (single column per course)
    for xa, xb, seed0 in ((0.6, 6.2, 500), (93.8, 99.4, 600)):
        for ci, (z0, z1) in enumerate(courses):
            abox(B, STONE, xa, xb, 46.2, 53.8, z0, z1 + (0.0), 1.3)
    # cap stones (top & bottom) split in two
    for z0, z1 in ((93.6, 99.4), (0.6, 6.4)):
        for x0, x1 in ((0.6, 49.6), (50.4, 99.4)):
            abox(B, STONE, x0, x1, 41.4, 58.6, z0, z1, 1.3)
    # iron clamps + bolts on both faces
    for yy, ax in ((41.0, V(0, -1, 0)), (59.0, V(0, 1, 0))):
        yo = yy - 0.9 if yy < 50 else yy
        for xc in (26.0, 74.0):
            yy0, yy1 = (41.0, 41.9) if yy < 50 else (58.1, 59.0)
            abox(B, MDARK, xc - 9.0, xc + 9.0, yy0, yy1, 47.0, 53.0, 0.35)
            tip_y = 41.0 if yy < 50 else 59.0
            bolt_in(B, V(xc - 5.0, tip_y, 50.0), ax, r=0.95, h=1.0)
            bolt_in(B, V(xc + 5.0, tip_y, 50.0), ax, r=0.95, h=1.0)


def mesh_wood_floor(B):
    # rim frame (WoodFrame)
    for yy in ((0.0, 7.0), (93.0, 100.0)):
        abox(B, WFRAME, 0.0, 100.0, yy[0], yy[1], 0.0, 16.0, 0.9)
    for xx in ((0.0, 7.0), (93.0, 100.0)):
        abox(B, WFRAME, xx[0], xx[1], 7.0, 93.0, 0.0, 16.0, 0.9)
    # 6 plank lanes split in X
    lane = (86.0 - 5 * 0.8) / 6.0
    for i in range(6):
        y0 = 7.0 + i * (lane + 0.8)
        for x0, x1 in ((7.4, 49.7), (50.3, 92.6)):
            abox(B, WOOD, x0, x1, y0, y0 + lane, 4.2, 15.3, 0.65)
    # joists underneath
    for cx in (22.0, 47.0, 72.0):
        abox(B, WFRAME, cx, cx + 6.0, 7.0, 93.0, 0.4, 4.6, 0.5)
    # metal corner straps on rim outer faces (flush bolts end exactly on the cell boundary)
    for xx, ax in ((100.0, V(1, 0, 0)), (0.0, V(-1, 0, 0))):
        for yc in (24.0, 76.0):
            abox(B, MDARK, 99.2 if xx > 50 else 0.0, 100.0 if xx > 50 else 0.8, yc - 10.0, yc + 10.0, 3.5, 12.5, 0.0)
            bolt_in(B, V(xx, yc, 8.0), ax, r=0.95, h=0.95)
    for yy, ax in ((100.0, V(0, 1, 0)), (0.0, V(0, -1, 0))):
        for xc in (24.0, 76.0):
            abox(B, MDARK, xc - 10.0, xc + 10.0, 99.2 if yy > 50 else 0.0, 100.0 if yy > 50 else 0.8, 3.5, 12.5, 0.0)
            bolt_in(B, V(xc, yy, 8.0), ax, r=0.95, h=0.95)
    # recessed cap nuts on top of the rim (stay below z=16)
    for (bx, by) in ((16.0, 3.5), (84.0, 3.5), (16.0, 96.5), (84.0, 96.5), (3.5, 28.0), (3.5, 72.0), (96.5, 28.0), (96.5, 72.0),
                     (50.0, 3.5), (50.0, 96.5), (3.5, 50.0), (96.5, 50.0), (34.0, 3.5), (66.0, 96.5), (3.5, 12.0), (96.5, 88.0),
                     (8.0, 3.5), (92.0, 3.5), (8.0, 96.5), (92.0, 96.5)):
        cyl(B, MDARK, V(bx, by, 14.6), V(bx, by, 16.0), 1.7, 1.3, sides=6, caps=(False, True), phase=0.3)


def mesh_stone_floor(B):
    abox(B, STONE, 1.2, 98.8, 1.2, 98.8, 0.5, 8.6, 0.0)
    # curbs
    for yy in ((0.0, 7.0), (93.0, 100.0)):
        abox(B, STONE, 0.0, 100.0, yy[0], yy[1], 0.0, 16.0, 1.2)
    for xx in ((0.0, 7.0), (93.0, 100.0)):
        abox(B, STONE, xx[0], xx[1], 7.0, 93.0, 0.0, 16.0, 1.2)
    # 4x4 paving stones
    lane = (86.0 - 3 * 0.8) / 4.0
    for i in range(4):
        for j in range(4):
            x0 = 7.0 + i * (lane + 0.8)
            y0 = 7.0 + j * (lane + 0.8)
            abox(B, STONE, x0, x0 + lane, y0, y0 + lane, 7.4, 15.2, 1.35)
    # metal clamps + flush bolts
    for xx, ax in ((100.0, V(1, 0, 0)), (0.0, V(-1, 0, 0))):
        for yc in (24.0, 76.0):
            abox(B, MDARK, 99.2 if xx > 50 else 0.0, 100.0 if xx > 50 else 0.8, yc - 10.0, yc + 10.0, 3.5, 12.5, 0.0)
            bolt_in(B, V(xx, yc, 8.0), ax, r=0.95, h=0.95)
    for yy, ax in ((100.0, V(0, 1, 0)), (0.0, V(0, -1, 0))):
        for xc in (24.0, 76.0):
            abox(B, MDARK, xc - 10.0, xc + 10.0, 99.2 if yy > 50 else 0.0, 100.0 if yy > 50 else 0.8, 3.5, 12.5, 0.0)
            bolt_in(B, V(xc, yy, 8.0), ax, r=0.95, h=0.95)
    for (bx, by) in ((16.0, 3.5), (84.0, 3.5), (16.0, 96.5), (84.0, 96.5), (3.5, 28.0), (3.5, 72.0), (96.5, 28.0), (96.5, 72.0),
                     (50.0, 3.5), (50.0, 96.5), (3.5, 50.0), (96.5, 50.0), (34.0, 3.5), (66.0, 96.5), (3.5, 12.0), (96.5, 88.0)):
        cyl(B, MDARK, V(bx, by, 14.6), V(bx, by, 16.0), 1.7, 1.3, sides=6, caps=(False, True), phase=0.3)


def mesh_wood_corner(B):
    abox(B, WFRAME, 2.0, 23.0, 2.0, 23.0, 0.0, 100.0, 1.6)
    for (x0, x1, y0, y1) in ((0.0, 3.4, 0.0, 3.4), (21.6, 25.0, 0.0, 3.4), (0.0, 3.4, 21.6, 25.0), (21.6, 25.0, 21.6, 25.0)):
        abox(B, WFRAME, x0, x1, y0, y1, 0.0, 100.0, 0.8)
    abox(B, MDARK, 0.0, 25.0, 0.0, 25.0, 0.0, 2.8, 0.6)
    abox(B, MDARK, 0.0, 25.0, 0.0, 25.0, 96.8, 100.0, 0.8)
    bands = (14.0, 45.0, 76.0)
    for zb in bands:
        for (x0, x1, y0, y1) in ((23.2, 25.0, 0.0, 25.0), (0.0, 1.8, 0.0, 25.0), (1.8, 23.2, 23.2, 25.0), (1.8, 23.2, 0.0, 1.8)):
            abox(B, MDARK, x0, x1, y0, y1, zb, zb + 5.0, 0.45)
        zc = zb + 2.5
        # recessed hex caps on the band outer faces (ends exactly on the 0 / 25 cm cell bounds)
        for yy in (7.0, 18.0):
            cyl(B, MDARK, V(23.9, yy, zc), V(25.0, yy, zc), 1.2, 1.0, sides=6, caps=(False, True), phase=0.3)
            cyl(B, MDARK, V(1.1, yy, zc), V(0.0, yy, zc), 1.2, 1.0, sides=6, caps=(False, True), phase=0.3)
        for xx in (7.0, 18.0):
            cyl(B, MDARK, V(xx, 23.9, zc), V(xx, 25.0, zc), 1.2, 1.0, sides=6, caps=(False, True), phase=0.3)
            cyl(B, MDARK, V(xx, 1.1, zc), V(xx, 0.0, zc), 1.2, 1.0, sides=6, caps=(False, True), phase=0.3)
    # base / top cap bolts
    for (bx, by) in ((6.0, 6.0), (19.0, 6.0), (6.0, 19.0), (19.0, 19.0), (12.5, 6.0), (12.5, 19.0), (6.0, 12.5), (19.0, 12.5)):
        cyl(B, MDARK, V(bx, by, 2.0), V(bx, by, 3.4), 1.5, 1.2, sides=6, caps=(False, True), phase=0.3)
        cyl(B, MDARK, V(bx, by, 98.2), V(bx, by, 96.8), 1.5, 1.2, sides=6, caps=(False, True), phase=0.3)


def mesh_stone_corner(B):
    abox(B, STONE, 0.0, 25.0, 0.0, 25.0, 0.0, 10.0, 1.6)
    abox(B, STONE, 0.0, 25.0, 0.0, 25.0, 90.0, 100.0, 1.8)
    for k in range(4):
        z0 = 10.5 + k * 19.75
        abox(B, STONE, 2.2, 22.8, 2.2, 22.8, z0, z0 + 19.1, 1.8)
    for zb in (15.0, 45.0, 74.0):
        for (x0, x1, y0, y1) in ((22.6, 23.8, 1.6, 23.4), (1.2, 2.4, 1.6, 23.4), (2.4, 22.6, 22.6, 23.8), (2.4, 22.6, 1.2, 2.4)):
            abox(B, MDARK, x0, x1, y0, y1, zb, zb + 4.6, 0.4)
        zc = zb + 2.3
        for yy in (6.5, 18.5):
            cyl(B, MDARK, V(22.7, yy, zc), V(23.9, yy, zc), 1.1, 0.9, sides=6, caps=(False, True), phase=0.3)
            cyl(B, MDARK, V(2.3, yy, zc), V(1.1, yy, zc), 1.1, 0.9, sides=6, caps=(False, True), phase=0.3)
        for xx in (6.5, 18.5):
            cyl(B, MDARK, V(xx, 22.7, zc), V(xx, 23.9, zc), 1.1, 0.9, sides=6, caps=(False, True), phase=0.3)
            cyl(B, MDARK, V(xx, 2.3, zc), V(xx, 1.1, zc), 1.1, 0.9, sides=6, caps=(False, True), phase=0.3)
    for (bx, by) in ((6.0, 6.0), (19.0, 6.0), (6.0, 19.0), (19.0, 19.0), (12.5, 6.0), (12.5, 19.0), (6.0, 12.5), (19.0, 12.5)):
        cyl(B, MDARK, V(bx, by, 9.2), V(bx, by, 10.6), 1.4, 1.1, sides=6, caps=(False, True), phase=0.3)
        cyl(B, MDARK, V(bx, by, 90.8), V(bx, by, 89.4), 1.4, 1.1, sides=6, caps=(False, True), phase=0.3)


def mesh_wood_stairs(B):
    for k in range(4):
        xk = 25.0 * k
        zt = 25.0 * (k + 1.0)
        # core body
        abox(B, WFRAME, xk + 2.6, 99.4, 5.4, 94.6, 0.3, zt - 4.4, 0.7)
        # riser board
        abox(B, WOOD, xk + 0.35, xk + 2.7, 5.7, 94.3, 25.0 * k + 0.35, zt - 4.6, 0.5)
        # two tread planks
        abox(B, WOOD, xk + 0.4, 99.5, 5.7, 49.6, zt - 4.4, zt - 0.2, 0.65)
        abox(B, WOOD, xk + 0.4, 99.5, 50.4, 94.3, zt - 4.4, zt - 0.2, 0.65)
        # side stringer step blocks
        for (y0, y1) in ((0.5, 5.0), (95.0, 99.5)):
            abox(B, WFRAME, xk + 0.3, 99.6, y0, y1, 0.4, zt - 0.35, 0.8)
        # anti-slip strip on tread nose
        abox(B, MDARK, xk + 2.0, xk + 5.2, 10.0, 90.0, zt - 0.75, zt - 0.1, 0.0)
    # side bolts: flush hexagonal caps on stringer outer faces (kept inside the cell)
    for k in range(4):
        zt = 25.0 * (k + 1.0)
        for yy, d in ((0.5, -1.0), (99.5, 1.0)):
            cyl(B, MDARK, V(25.0 * k + 12.0, yy - d * 1.2, zt - 7.5), V(25.0 * k + 12.0, yy, zt - 7.5), 1.35, 1.1, sides=6, caps=(False, True), phase=0.3)
    # back bolts (x = 100 face)
    for k in range(4):
        zc = 25.0 * k + 13.0
        bolt(B, V(99.4, 25.0, zc), V(1, 0, 0), r=1.0, h=0.6)
        bolt(B, V(99.4, 75.0, zc), V(1, 0, 0), r=1.0, h=0.6)


def mesh_stone_stairs(B):
    lane = (88.0 - 2 * 0.9) / 3.0
    for k in range(4):
        xk = 25.0 * k
        zt = 25.0 * (k + 1.0)
        # stone core body
        abox(B, STONE, xk + 2.6, 99.4, 5.4, 94.6, 0.3, zt - 5.2, 0.9)
        # riser stone
        abox(B, STONE, xk + 0.35, xk + 2.8, 5.7, 94.3, 25.0 * k + 0.35, zt - 5.4, 0.8)
        # 3 tread slabs across Y
        for j in range(3):
            y0 = 5.8 + j * (lane + 0.9)
            abox(B, STONE, xk + 0.4, 99.5, y0, y0 + lane, zt - 5.2, zt - 0.2, 1.3)
        # stepped side blocks
        for (y0, y1) in ((0.5, 5.0), (95.0, 99.5)):
            abox(B, STONE, xk + 0.3, 99.6, y0, y1, 0.4, zt - 0.35, 1.0)
        # iron anti-slip strip at the tread nose
        abox(B, MDARK, xk + 1.8, xk + 5.0, 10.0, 90.0, zt - 0.8, zt - 0.1, 0.0)
    # flush hex caps on the stepped side blocks
    for k in range(4):
        zt = 25.0 * (k + 1.0)
        for yy, d in ((0.5, -1.0), (99.5, 1.0)):
            cyl(B, MDARK, V(25.0 * k + 12.0, yy - d * 1.2, zt - 8.5), V(25.0 * k + 12.0, yy, zt - 8.5), 1.35, 1.1, sides=6, caps=(False, True), phase=0.3)
    # back bolts (x = 100 face)
    for k in range(4):
        zc = 25.0 * k + 14.0
        bolt(B, V(99.4, 25.0, zc), V(1, 0, 0), r=1.0, h=0.6)
        bolt(B, V(99.4, 75.0, zc), V(1, 0, 0), r=1.0, h=0.6)


def _slope_core(B, stone: bool):
    L = math.hypot(100.0, 96.0)
    ca, sa = 100.0 / L, 96.0 / L
    ex = V(ca, 0.0, sa)
    ez = V(-sa, 0.0, ca)
    ey = V(0.0, 1.0, 0.0)
    R = np.stack([ex, ey, ez], axis=1)

    def top(t):
        return V(100.0 * t, 0.0, 2.0 + 96.0 * t)

    # deck
    t_end = 0.94 if stone else 0.95
    if stone:
        lane = (96.0 - 3 * 1.0) / 4.0
        thick = 7.5
        for seg in range(2):
            t0, t1 = (0.035, 0.50) if seg == 0 else (0.505, t_end)
            for j in range(4):
                yc = 2.0 + j * (lane + 1.0) + lane * 0.5
                tm = 0.5 * (t0 + t1)
                c = top(tm) + V(0, yc, 0) - ez * (thick * 0.5)
                obox(B, STONE, c, ((t1 - t0) * L, lane, thick), R, 1.4)
    else:
        lane = (97.2 - 4 * 0.8) / 5.0
        thick = 5.0
        for seg in range(2):
            t0, t1 = (0.035, 0.50) if seg == 0 else (0.505, t_end)
            for j in range(5):
                yc = 1.4 + j * (lane + 0.8) + lane * 0.5
                tm = 0.5 * (t0 + t1)
                c = top(tm) + V(0, yc, 0) - ez * (thick * 0.5)
                obox(B, WOOD, c, ((t1 - t0) * L, lane, thick), R, 0.8)

    # side skirts (prisms) - touch y = 0 and y = 100
    poly = [(0.0, 0.0), (100.0, 0.0), (100.0, 92.4), (3.2, 1.4)]
    sk_slot = STONE if stone else WFRAME
    prism_xz(B, sk_slot, poly, 0.0, 4.6)
    prism_xz(B, sk_slot, poly, 95.4, 100.0)
    # side curbs along the deck edges
    curb_slot = MDARK if stone else WFRAME
    for yc in (3.2, 96.8):
        for seg in range(2):
            t0, t1 = (0.03, 0.495) if seg == 0 else (0.505, t_end - 0.012)
            tm = 0.5 * (t0 + t1)
            c = top(tm) + V(0, yc, 0) + ez * 0.9
            obox(B, curb_slot, c, ((t1 - t0) * L, 4.6, 2.6), R, 0.6)
    # bottom nosing + top nosing (fill the front/back kick plates)
    abox(B, sk_slot, 0.0, 4.8, 0.0, 100.0, 0.0, 4.4, 0.9)
    abox(B, sk_slot, 95.0, 100.0, 0.0, 100.0, 89.6, 97.4, 0.9)
    # cleats / support batten underneath
    for t in (0.22, 0.40, 0.58, 0.76):
        c = top(t) - ez * ((7.5 if stone else 5.0) + 1.2) + V(0, 0, 0)
        obox(B, WFRAME if not stone else STONE, c + V(0, 50.0, 0), (4.2, 86.0, 2.6), R, 0.5)
    # anti-slip cleats on top
    cleat_slot = MDARK if stone else WFRAME
    for t in (0.16, 0.32, 0.48, 0.64, 0.80):
        c = top(t) + ez * (0.75 if not stone else 0.6)
        obox(B, cleat_slot, c + V(0, 50.0, 0), (3.4, 86.0, 1.5 if not stone else 1.2), R, 0.45)
    # metal clamps + bolts on the side skirt faces (y = 4.6 / 95.4, bolt heads inside 0..100)
    for (yface, ax, ya, yb) in ((4.6, V(0, -1, 0), 3.2, 4.6), (95.4, V(0, 1, 0), 95.4, 96.8)):
        for xc in (28.0, 44.0, 60.0, 76.0, 92.0):
            zc = max(2.0 + 0.96 * xc - 13.0, 5.0)
            abox(B, MDARK, xc - 6.5, xc + 6.5, ya, yb, zc - 3.2, zc + 3.2, 0.4)
            bolt(B, V(xc - 3.2, yface, zc), ax, r=0.9, h=0.85)
            bolt(B, V(xc + 3.2, yface, zc), ax, r=0.9, h=0.85)


def mesh_wood_slope(B):
    _slope_core(B, stone=False)


def mesh_stone_slope(B):
    _slope_core(B, stone=True)


def _frame_core(B, stone: bool):
    beam_slot = STONE if stone else WFRAME
    # 4 beams along X (y,z in corners 1..99, thickness 8.4)
    corners = ((1.2, 1.2), (90.4, 1.2), (1.2, 90.4), (90.4, 90.4))
    for (y0, z0) in corners:
        if stone:
            abox(B, beam_slot, 10.8, 49.6, y0, y0 + 8.4, z0, z0 + 8.4, 1.0)
            abox(B, beam_slot, 50.4, 89.2, y0, y0 + 8.4, z0, z0 + 8.4, 1.0)
        else:
            abox(B, beam_slot, 10.8, 89.2, y0, y0 + 8.4, z0, z0 + 8.4, 1.0)
    # 4 beams along Y
    for (x0, z0) in corners:
        abox(B, beam_slot, x0, x0 + 8.4, 1.2, 98.8, z0, z0 + 8.4, 1.0)
    # 4 vertical posts
    for (x0, y0) in corners:
        abox(B, beam_slot, x0, x0 + 8.4, y0, y0 + 8.4, 9.6, 90.4, 1.0)
    # corner castings (MetalDark) at all 8 corners
    for x0 in (0.0, 88.0):
        for y0 in (0.0, 88.0):
            for z0 in (0.0, 88.0):
                abox(B, MDARK, x0, x0 + 12.0, y0, y0 + 12.0, z0, z0 + 12.0, 1.3)
                # 3 bolts on the inward-facing faces of every casting
                ix = x0 + 12.0 if x0 == 0 else x0
                ax = V(1, 0, 0) if x0 == 0 else V(-1, 0, 0)
                iy = y0 + 12.0 if y0 == 0 else y0
                ay = V(0, 1, 0) if y0 == 0 else V(0, -1, 0)
                iz = z0 + 12.0 if z0 == 0 else z0
                az = V(0, 0, 1) if z0 == 0 else V(0, 0, -1)
                c = 6.0
                cx = x0 + c
                cy = y0 + c
                cz = z0 + c
                bolt(B, V(ix, cy, cz), ax, r=0.95, h=0.85)
                bolt(B, V(cx, iy, cz), ay, r=0.95, h=0.85)
                bolt(B, V(cx, cy, iz), az, r=0.95, h=0.85)


def mesh_wood_frame(B):
    _frame_core(B, stone=False)


def mesh_stone_frame(B):
    _frame_core(B, stone=True)


# =============================================================================================
# PIPE / CONVEYOR
# =============================================================================================

def mesh_pipe(B):
    C = V(0.0, 50.0, 50.0)
    cy = 50.0
    # tube (hollow, open ends hidden by flanges)
    tube(B, METAL, V(0, 50, 50), V(100, 50, 50), 11.0, 9.2, sides=24)
    # end flanges (orange, hollow)
    tube(B, MORANGE, V(0, 50, 50), V(5.0, 50, 50), 17.0, 9.2, sides=24)
    tube(B, MORANGE, V(95.0, 50, 50), V(100, 50, 50), 17.0, 9.2, sides=24)
    # flange bolt rings (8 per flange on the outer annulus faces)
    for xb, ax in ((5.0, V(1, 0, 0)), (95.0, V(-1, 0, 0))):
        for k in range(8):
            ang = (k + 0.5) * math.pi / 4.0
            bolt(B, V(xb, 50.0 + 13.6 * math.cos(ang), 50.0 + 13.6 * math.sin(ang)), ax, r=1.1, h=1.25)
    # reinforcing collars
    for x0 in (29.0, 67.5):
        tube(B, MDARK, V(x0, 50, 50), V(x0 + 3.5, 50, 50), 13.6, 11.0, sides=24)
    # saddle mount under the tube
    abox(B, MDARK, 34.0, 66.0, 32.0, 68.0, 0.0, 5.0, 0.8)
    for y0 in (34.0, 60.0):
        abox(B, MDARK, 39.0, 61.0, y0, y0 + 6.0, 4.4, 44.0, 0.7)
    for (bx, by) in ((38.0, 36.0), (62.0, 36.0), (38.0, 64.0), (62.0, 64.0)):
        bolt(B, V(bx, by, 5.0), V(0, 0, 1), r=1.0, h=0.9)
    for xb in (44.0, 56.0):
        bolt(B, V(xb, 34.0, 34.0), V(0, -1, 0), r=0.95, h=0.85)
        bolt(B, V(xb, 66.0, 34.0), V(0, 1, 0), r=0.95, h=0.85)
    # LED status strip + bezel on top
    abox(B, MDARK, 18.0, 82.0, 46.4, 53.6, 59.2, 61.8, 0.7)
    abox(B, LED_G, 21.0, 79.0, 48.4, 51.6, 61.0, 62.3, 0.0)
    # cable conduit + clamps along the bottom
    cyl(B, RUBBER, V(6.0, 50.0, 35.2), V(94.0, 50.0, 35.2), 1.7, sides=10, caps=(True, True))
    for xc in (18.0, 50.0, 82.0):
        abox(B, MDARK, xc - 1.8, xc + 1.8, 46.6, 53.4, 32.8, 37.8, 0.45)


# =============================================================================================
# CONTAINER
# =============================================================================================

def mesh_container(B):
    # body
    abox(B, METAL, 3.0, 97.0, 3.0, 97.0, 7.0, 93.5, 1.0)
    # frame rails (12 edges, MetalDark, 6x6)
    for z0 in (0.0, 94.0):
        for y0 in (0.0, 94.0):
            abox(B, MDARK, 0.0, 100.0, y0, y0 + 6.0, z0, z0 + 6.0, 0.7)
        for x0 in (0.0, 94.0):
            abox(B, MDARK, x0, x0 + 6.0, 6.0, 94.0, z0, z0 + 6.0, 0.7)
    for x0 in (0.0, 94.0):
        for y0 in (0.0, 94.0):
            abox(B, MDARK, x0, x0 + 6.0, y0, y0 + 6.0, 6.0, 94.0, 0.7)
    # corner castings (orange, 12.5^3) + bolts on inward faces
    for x0 in (0.0, 87.5):
        for y0 in (0.0, 87.5):
            for z0 in (0.0, 87.5):
                abox(B, MORANGE, x0, x0 + 12.5, y0, y0 + 12.5, z0, z0 + 12.5, 1.4)
                yb = y0 + 12.5 if y0 == 0 else y0
                ay = V(0, 1, 0) if y0 == 0 else V(0, -1, 0)
                xc = x0 + 6.25
                for dz in (-3.0, 3.0):
                    bolt(B, V(xc, yb, z0 + 6.25 + dz), ay, r=0.95, h=0.85)
    # corrugation ribs on +-Y sides
    for y0, y1 in ((97.0, 99.2), (0.8, 3.0)):
        for xc in (18.0, 34.0, 50.0, 66.0, 82.0):
            abox(B, METAL, xc - 3.5, xc + 3.5, y0, y1, 11.0, 89.0, 0.55)
    # top ribs
    for xc in (20.0, 40.0, 60.0, 80.0):
        abox(B, METAL, xc - 3.0, xc + 3.0, 12.0, 88.0, 93.5, 96.0, 0.5)
    # back ribs (-X)
    for yc in (20.0, 40.0, 60.0, 80.0):
        abox(B, METAL, 0.8, 3.0, yc - 3.5, yc + 3.5, 11.0, 89.0, 0.55)
    # doors on +X (two leaves + recessed panels)
    for (ya, yb) in ((9.5, 49.3), (50.7, 90.5)):
        abox(B, METAL, 96.2, 98.3, ya, yb, 10.0, 90.0, 0.8)
    for yc in (29.4, 70.0):
        for z0, z1 in ((18.0, 40.0), (58.0, 82.0)):
            abox(B, METAL, 98.1, 99.15, yc - 14.0, yc + 14.0, z0, z1, 0.6)
    # locking bars + keepers + handles
    for yc in (36.5, 63.5):
        cyl(B, MDARK, V(98.35, yc, 7.0), V(98.35, yc, 93.0), 1.4, sides=10, caps=(True, True))
        for z0 in (7.5, 86.5):
            abox(B, MDARK, 98.2, 99.9, yc - 3.2, yc + 3.2, z0, z0 + 5.0, 0.5)
        abox(B, MDARK, 98.9, 100.0, yc - 8.0, yc + 8.0, 46.6, 49.8, 0.5)
    # hinges (4 per leaf)
    for yh in (11.3, 88.6):
        for zc in (20.0, 40.0, 60.0, 80.0):
            abox(B, MDARK, 99.2, 100.0, yh - 2.0, yh + 2.0, zc - 3.2, zc + 3.2, 0.45)
    # LED status strip on the +X top rail face
    abox(B, LED_G, 99.1, 100.0, 30.0, 70.0, 95.4, 97.6, 0.0)
    # door bolts
    for yc in (29.4, 70.0):
        for zc in (58.5, 81.5):
            bolt(B, V(99.2, yc, zc), V(1, 0, 0), r=0.85, h=0.75)


# =============================================================================================
# BATTERY LARGE
# =============================================================================================

def _terminal(B, x, y, z_base, post_top, nut=True):
    # insulator + copper post (+ hex nut) on the top lid
    cyl(B, RUBBER, V(x, y, z_base - 1.0), V(x, y, z_base + 3.4), 7.4, 6.8, sides=16, caps=(False, True))
    cyl(B, COPPER, V(x, y, z_base + 2.6), V(x, y, z_base + 5.2), 5.0, 4.6, sides=12, caps=(False, True))
    cyl(B, COPPER, V(x, y, z_base + 4.6), V(x, y, post_top), 3.1, 2.9, sides=12, caps=(False, True))
    if nut:
        cyl(B, COPPER, V(x, y, post_top - 2.4), V(x, y, post_top - 0.8), 4.6, 4.4, sides=6, caps=(False, True), phase=0.3)


def mesh_battery_large(B):
    # base plinth
    abox(B, MDARK, 0.0, 100.0, 0.0, 100.0, 0.0, 9.0, 1.2)
    # main body
    abox(B, MDARK, 3.0, 97.0, 3.0, 97.0, 8.0, 86.0, 1.6)
    # orange armor panels on +-Y and -X, ribbed
    for y0, y1 in ((96.4, 98.6), (1.4, 3.6)):
        abox(B, MORANGE, 8.0, 92.0, y0, y1, 14.0, 80.0, 1.0)
    abox(B, MORANGE, 1.4, 3.6, 8.0, 92.0, 14.0, 80.0, 1.0)
    # vertical ribs on +-Y panels
    for y0, y1 in ((98.4, 100.0), (0.0, 1.6)):
        for xc in (18.0, 34.0, 50.0, 66.0, 82.0):
            abox(B, MDARK, xc - 2.6, xc + 2.6, y0, y1, 16.0, 78.0, 0.5)
    # ribs on -X panel
    for yc in (20.0, 38.0, 56.0, 74.0, 86.0):
        abox(B, MDARK, 0.0, 1.6, yc - 2.4, yc + 2.4, 16.0, 78.0, 0.5)
    # vent bezel + dark backing + slats on -X
    abox(B, MDARK, 1.2, 3.6, 22.0, 78.0, 22.0, 72.0, 0.8)
    abox(B, RUBBER, 0.9, 2.0, 25.5, 74.5, 25.5, 68.5, 0.0)
    for k in range(7):
        zc = 27.6 + k * 6.2
        abox(B, MDARK, 0.4, 2.2, 25.0, 75.0, zc - 1.2, zc + 1.2, 0.4)
    # top lid (orange) + lid ribs
    abox(B, MORANGE, 0.4, 99.6, 0.4, 99.6, 84.6, 93.4, 1.6)
    for xc in (18.0, 69.0):
        abox(B, MDARK, xc - 3.0, xc + 3.0, 8.0, 92.0, 92.8, 95.0, 0.6)
    # lifting lugs at the lid corners
    for (x0, y0) in ((4.0, 4.0), (87.0, 4.0), (4.0, 87.0), (87.0, 87.0)):
        abox(B, MDARK, x0, x0 + 9.0, y0, y0 + 9.0, 93.0, 97.6, 0.8)
        cyl(B, RUBBER, V(x0 + 4.5, y0 + 9.0, 95.4), V(x0 + 4.5, y0 + 10.6, 95.4), 2.0, 2.0, sides=8, caps=(False, True)) if y0 < 50 else None
    # terminals on top (+Z)
    _terminal(B, 28.0, 27.0, 93.4, 99.6, nut=True)
    _terminal(B, 28.0, 73.0, 93.4, 99.6, nut=True)
    # copper bus link between terminals
    abox(B, MDARK, 25.6, 30.4, 36.0, 64.0, 93.0, 95.2, 0.6)
    bolt(B, V(28.0, 42.0, 95.2), V(0, 0, 1), r=1.0, h=0.9)
    bolt(B, V(28.0, 58.0, 95.2), V(0, 0, 1), r=1.0, h=0.9)
    # LED strip bezel + 4 charge-level bars on +X face
    abox(B, MDARK, 96.4, 99.2, 12.0, 88.0, 62.0, 76.0, 0.8)
    for k in range(4):
        ya = 16.5 + k * 17.5
        abox(B, LED_G, 99.0, 99.9, ya, ya + 13.5, 66.2, 71.8, 0.0)
    # bolts
    for xc in (12.0, 36.0, 64.0, 88.0):
        bolt(B, V(xc, 5.0, 93.4), V(0, 0, 1), r=1.0, h=0.9)
        bolt(B, V(xc, 95.0, 93.4), V(0, 0, 1), r=1.0, h=0.9)
    for yc in (18.0, 50.0, 82.0):
        bolt(B, V(5.0, yc, 93.4), V(0, 0, 1), r=1.0, h=0.9)
        bolt(B, V(95.0, yc, 93.4), V(0, 0, 1), r=1.0, h=0.9)
    for yc in (22.0, 78.0):
        bolt(B, V(3.6, yc, 45.0), V(-1, 0, 0), r=0.9, h=0.8)
    for yc in (18.0, 82.0):
        bolt(B, V(99.2, yc, 69.0), V(1, 0, 0), r=0.9, h=0.8)
    # top body bolts on +X top surface near lid
    for yc in (14.0, 86.0):
        bolt(B, V(90.0, yc, 93.4), V(0, 0, 1), r=0.95, h=0.85)


# =============================================================================================
# BATTERY SMALL (25 x 25 x 50)
# =============================================================================================

def mesh_battery_small(B):
    # rubber feet + base
    for x0 in (0.4, 18.6):
        for y0 in (0.4, 18.6):
            abox(B, RUBBER, x0, x0 + 6.0, y0, y0 + 6.0, 0.0, 2.0, 0.4)
    abox(B, MDARK, 0.0, 25.0, 0.0, 25.0, 1.6, 5.2, 0.7)
    # body (orange)
    abox(B, MORANGE, 1.5, 23.5, 1.5, 23.5, 4.6, 45.0, 1.0)
    # vertical ribs on all four sides
    for y0, y1 in ((23.4, 24.9), (0.1, 1.6)):
        for xc in (5.2, 10.0, 12.5, 15.0, 19.8):
            abox(B, MDARK, xc - 0.95, xc + 0.95, y0, y1, 8.0, 41.0, 0.3)
    for x0, x1 in ((23.4, 24.9), (0.1, 1.6)):
        for yc in (5.2, 10.0, 15.0, 19.8):
            abox(B, MDARK, x0, x1, yc - 0.95, yc + 0.95, 8.0, 41.0, 0.3)
    # horizontal steel bands
    for zb in (13.0, 34.0):
        for (x0, x1, y0, y1) in ((23.2, 25.0, 0.0, 25.0), (0.0, 1.8, 0.0, 25.0), (1.8, 23.2, 23.2, 25.0), (1.8, 23.2, 0.0, 1.8)):
            abox(B, MDARK, x0, x1, y0, y1, zb, zb + 3.2, 0.35)
    # top cap
    abox(B, MDARK, 0.6, 24.4, 0.6, 24.4, 44.2, 47.6, 0.8)
    # terminals (scaled for the 25 x 25 x 50 cm pack, top at z = 50)
    for (tx, ty, nut) in ((7.5, 12.5, True), (17.5, 12.5, False)):
        cyl(B, RUBBER, V(tx, ty, 46.8), V(tx, ty, 48.2), 2.9, 2.7, sides=14, caps=(False, True))
        cyl(B, COPPER, V(tx, ty, 47.9), V(tx, ty, 48.9), 2.0, 1.9, sides=12, caps=(False, True))
        cyl(B, COPPER, V(tx, ty, 48.5), V(tx, ty, 49.9), 1.25, 1.15, sides=12, caps=(False, True))
        if nut:
            cyl(B, COPPER, V(tx, ty, 49.0), V(tx, ty, 49.6), 1.85, 1.75, sides=6, caps=(False, True), phase=0.3)
    abox(B, MDARK, 6.4, 18.6, 11.7, 13.3, 46.9, 47.9, 0.3)
    # LED strip + bezel on +X face
    abox(B, MDARK, 23.4, 24.8, 4.5, 20.5, 24.0, 31.0, 0.35)
    abox(B, LED_G, 24.6, 25.0, 6.0, 19.0, 26.2, 28.8, 0.0)
    # rating plate on -Y face + 2 screws
    abox(B, DEVICE, 5.0, 20.0, 0.5, 1.6, 18.0, 36.0, 0.4)
    for xc in (6.4, 18.6):
        cyl(B, COPPER, V(xc, 0.5, 19.4), V(xc, 0.05, 19.4), 0.75, 0.65, sides=6, caps=(False, True), phase=0.3)
        cyl(B, COPPER, V(xc, 0.5, 34.6), V(xc, 0.05, 34.6), 0.75, 0.65, sides=6, caps=(False, True), phase=0.3)
    # bolts on cap & band faces
    for (bx, by) in ((3.6, 3.6), (21.4, 3.6), (3.6, 21.4), (21.4, 21.4), (3.6, 9.4), (21.4, 9.4), (3.6, 15.6), (21.4, 15.6)):
        cyl(B, MDARK, V(bx, by, 46.8), V(bx, by, 48.3), 1.15, 0.95, sides=6, caps=(False, True), phase=0.3)
    for zb in (14.6, 35.6):
        for yc in (7.5, 17.5):
            cyl(B, MDARK, V(24.0, yc, zb), V(25.0, yc, zb), 1.0, 0.85, sides=6, caps=(False, True), phase=0.3)
            cyl(B, MDARK, V(1.0, yc, zb), V(0.0, yc, zb), 1.0, 0.85, sides=6, caps=(False, True), phase=0.3)
        for xc in (7.5, 17.5):
            cyl(B, MDARK, V(xc, 24.0, zb), V(xc, 25.0, zb), 1.0, 0.85, sides=6, caps=(False, True), phase=0.3)
            cyl(B, MDARK, V(xc, 1.0, zb), V(xc, 0.0, zb), 1.0, 0.85, sides=6, caps=(False, True), phase=0.3)


# =============================================================================================
# SOLAR PANEL (200 x 100 x 25)
# =============================================================================================

def mesh_solar_panel(B):
    # backing plate
    abox(B, DEVICE, 6.0, 194.0, 6.0, 94.0, 19.6, 22.4, 0.5)
    # 8 x 4 photovoltaic cells (top UV = whole cell texture 0..1)
    for i in range(8):
        for j in range(4):
            x0 = 8.0 + i * 23.0
            y0 = 8.0 + j * 21.0
            abox(B, SOLAR, x0, x0 + 22.0, y0, y0 + 20.0, 22.3, 24.4, 0.35, top_uv=(0.0, 0.0, 1.0, 1.0))
    # aluminum frame rails (top at z = 25)
    for y0 in (0.0, 94.0):
        abox(B, MLIGHT, 0.0, 200.0, y0, y0 + 6.0, 16.0, 25.0, 0.9)
    for x0 in (0.0, 194.0):
        abox(B, MLIGHT, x0, x0 + 6.0, 6.0, 94.0, 16.0, 25.0, 0.9)
    # corner caps
    for x0 in (0.0, 190.0):
        for y0 in (0.0, 90.0):
            abox(B, MDARK, x0, x0 + 10.0, y0, y0 + 10.0, 15.0, 25.0, 0.9)
    # cross rails + stringers under the panel
    for xc in (40.0, 100.0, 160.0):
        abox(B, MDARK, xc - 3.0, xc + 3.0, 6.0, 94.0, 15.6, 19.9, 0.6)
    for y0 in (22.0, 72.0):
        abox(B, MDARK, 10.0, 190.0, y0, y0 + 6.0, 14.4, 19.4, 0.5)
    # mounting feet (4 posts to z = 0)
    for x0 in (18.0, 162.0):
        for y0 in (10.0, 70.0):
            abox(B, MDARK, x0, x0 + 20.0, y0, y0 + 20.0, 0.0, 15.8, 0.9)
    # junction box + conduit + connectors
    abox(B, DEVICE, 85.0, 115.0, 36.0, 64.0, 10.5, 19.8, 0.8)
    cyl(B, RUBBER, V(115.0, 50.0, 15.0), V(176.0, 50.0, 15.0), 1.5, sides=8, caps=(False, False))
    cyl(B, RUBBER, V(176.0, 50.0, 15.0), V(188.0, 70.0, 15.0), 1.5, sides=8, caps=(False, True))
    for xc in (126.0, 152.0):
        abox(B, MDARK, xc - 2.0, xc + 2.0, 46.0, 54.0, 12.4, 17.6, 0.4)
    # bolts
    for (bx, by, ax) in ((18.0, 30.0, V(0, 1, 0)), (18.0, 10.0, V(0, -1, 0)), (162.0, 30.0, V(0, 1, 0)), (162.0, 10.0, V(0, -1, 0)),
                          (38.0, 30.0, V(0, 1, 0)), (38.0, 70.0, V(0, -1, 0)), (182.0, 30.0, V(0, 1, 0)), (182.0, 70.0, V(0, -1, 0))):
        # note: feet y range is [y0, y0+20] -> faces at y0 and y0+20
        pass
    for x0 in (18.0, 162.0):
        for y0 in (10.0, 70.0):
            yc = y0 + 10.0
            ay, yb = (V(0, 1, 0), y0 + 20.0) if y0 < 50 else (V(0, -1, 0), y0)
            for dx in (-6.0, 6.0):
                bolt(B, V(x0 + 10.0 + dx, yb, 8.0), ay, r=0.95, h=0.85)
    for xc in (40.0, 100.0, 160.0):
        ax, xb = (V(1, 0, 0), xc + 3.0) if xc < 100 else (V(-1, 0, 0), xc - 3.0)
        for yc in (22.0, 78.0):
            bolt(B, V(xb, yc, 17.8), ax, r=0.9, h=0.8)
    bolt(B, V(85.0, 42.0, 15.0), V(-1, 0, 0), r=0.85, h=0.75)
    bolt(B, V(85.0, 58.0, 15.0), V(-1, 0, 0), r=0.85, h=0.75)
    for xc in (126.0, 152.0):
        bolt(B, V(xc, 54.0, 15.0), V(0, 1, 0), r=0.8, h=0.7)


# =============================================================================================
# REFINER (200 x 100 x 100)
# =============================================================================================

def _vent_slats(B, x0, x1, y_front, z0, n, pitch, ya, yb, depth=1.6, sign=1.0, slot=MDARK):
    for k in range(n):
        zc = z0 + k * pitch
        yf0 = y_front - (depth if sign < 0 else 0.0)
        abox(B, slot, x0, x1, yf0, yf0 + depth, zc - 1.2, zc + 1.2, 0.4)


def _port_frame_x(B, x0, x1, yc, zc, half, slot=MDARK, back_slot=RUBBER, inset=2.4):
    """Square port frame at the X end of a machine (x0..x1 along X), half = half outer size."""
    t = 8.0
    abox(B, slot, x0, x1, yc - half, yc + half, zc + half - t, zc + half, 0.8)
    abox(B, slot, x0, x1, yc - half, yc + half, zc - half, zc - half + t, 0.8)
    abox(B, slot, x0, x1, yc - half, yc - half + t, zc - half + t, zc + half - t, 0.8)
    abox(B, slot, x0, x1, yc + half - t, yc + half, zc - half + t, zc + half - t, 0.8)
    xb0 = x0 + (x1 - x0 - inset) * 0.5
    abox(B, back_slot, xb0, xb0 + inset, yc - half + t, yc + half - t, zc - half + t, zc + half - t, 0.0)


def mesh_refiner(B):
    # base skid
    for y0 in (6.0, 82.0):
        abox(B, MDARK, 0.0, 200.0, y0, y0 + 12.0, 0.0, 8.0, 0.9)
    for xc in (18.0, 75.0, 130.0, 182.0):
        abox(B, MDARK, xc - 5.0, xc + 5.0, 18.0, 82.0, 1.0, 6.4, 0.6)
    # main body
    abox(B, METAL, 4.0, 150.0, 4.0, 96.0, 8.0, 84.0, 1.8)

    # --- +Y side (y = 96): ribs, orange panels, copper pipe, status strip
    for xc in (12.0, 66.0, 118.0, 145.0):
        abox(B, MDARK, xc - 2.5, xc + 2.5, 96.0, 98.4, 12.0, 64.0, 0.5)
    for x0 in (18.0, 74.0):
        abox(B, MORANGE, x0, x0 + 42.0, 96.4, 98.6, 26.0, 56.0, 0.9)
    cyl(B, COPPER, V(10.0, 95.0, 71.0), V(148.0, 95.0, 71.0), 2.8, sides=12, caps=(True, True))
    for xc in (22.0, 78.0, 134.0):
        abox(B, MDARK, xc - 2.8, xc + 2.8, 93.0, 97.0, 67.0, 75.0, 0.5)
    for xc in (50.0, 106.0):
        tube(B, COPPER, V(xc, 95.0, 71.0), V(xc + 2.2, 95.0, 71.0), 4.1, 2.8, sides=12)
    # status strip (LED green) + bezel
    abox(B, MDARK, 10.0, 146.0, 96.0, 98.8, 78.6, 83.2, 0.5)
    abox(B, LED_G, 14.0, 142.0, 98.4, 99.6, 80.0, 82.0, 0.0)
    # glow slit (LED orange) above orange panels
    abox(B, MDARK, 20.0, 114.0, 96.0, 98.2, 59.0, 64.0, 0.5)
    abox(B, LED_O, 23.0, 111.0, 98.0, 98.9, 60.6, 62.6, 0.0)

    # --- -Y side (y = 4): ribs, control panel, pipe
    for xc in (12.0, 62.0, 146.0):
        abox(B, MDARK, xc - 2.5, xc + 2.5, 1.6, 4.0, 12.0, 64.0, 0.5)
    # control panel bezel + screen + buttons + gauges
    abox(B, MDARK, 88.0, 136.0, 0.6, 4.8, 36.0, 64.0, 1.0)
    abox(B, LED_C, 93.0, 116.0, 0.3, 0.9, 46.0, 59.0, 0.0)
    for (bx, bz, s) in ((120.0, 54.0, LED_G), (127.5, 54.0, LED_O), (120.0, 46.0, LED_C), (127.5, 46.0, LED_R)):
        abox(B, s, bx, bx + 5.0, 0.3, 0.9, bz, bz + 5.0, 0.0)
    for gx in (100.0, 110.0):
        cyl(B, COPPER, V(gx, 4.2, 40.5), V(gx, 0.2, 40.5), 3.6, 3.4, sides=12, caps=(False, True))
        cyl(B, DEVICE, V(gx, 0.4, 40.5), V(gx, 0.0, 40.5), 2.6, 2.6, sides=12, caps=(False, True))
    cyl(B, COPPER, V(10.0, 5.0, 72.0), V(148.0, 5.0, 72.0), 2.8, sides=12, caps=(True, True))
    for xc in (24.0, 74.0, 128.0):
        abox(B, MDARK, xc - 2.8, xc + 2.8, 3.0, 7.0, 68.0, 76.0, 0.5)
    for xc in (48.0, 104.0):
        tube(B, COPPER, V(xc, 5.0, 72.0), V(xc + 2.2, 5.0, 72.0), 4.1, 2.8, sides=12)

    # --- hopper on top (frustum + rim + inner walls)
    frustum_rect(B, MORANGE, (24.0, 20.0, 92.0, 80.0), 83.2, (12.0, 8.0, 104.0, 92.0), 96.6)
    frustum_rect(B, RUBBER, (25.2, 21.2, 90.8, 78.8), 84.4, (13.4, 9.4, 102.6, 90.6), 96.4, inward=True)
    abox(B, RUBBER, 25.2, 90.8, 21.2, 78.8, 83.8, 84.6, 0.0)
    # lip rim
    for y0, y1 in ((4.0, 10.0), (90.0, 96.0)):
        abox(B, MORANGE, 8.0, 108.0, y0, y1, 96.4, 100.0, 0.7)
    for x0, x1 in ((8.0, 14.0), (102.0, 108.0)):
        abox(B, MORANGE, x0, x1, 10.0, 90.0, 96.4, 100.0, 0.7)

    # --- secondary tank + exhaust stack (right section x 150..200)
    abox(B, MDARK, 154.0, 190.0, 30.0, 70.0, 0.0, 10.5, 1.0)
    TX, TY = 172.0, 50.0
    cyl(B, MDARK, V(TX, TY, 8.0), V(TX, TY, 74.0), 20.0, 20.0, sides=24, caps=(False, True))
    for zb in (18.0, 40.0, 62.0):
        tube(B, MLIGHT, V(TX, TY, zb), V(TX, TY, zb + 3.2), 21.6, 20.0, sides=24)
    cyl(B, MDARK, V(TX, TY, 73.0), V(TX, TY, 80.0), 20.0, 12.0, sides=24, caps=(False, True))
    cyl(B, DEVICE, V(TX, TY, 79.0), V(TX, TY, 97.0), 6.8, 6.2, sides=16, caps=(False, False))
    cyl(B, MDARK, V(TX, TY, 96.4), V(TX, TY, 99.2), 10.0, 2.4, sides=16, caps=(True, True))
    # tank sight glass (LED cyan strip on +Y of tank)
    abox(B, MDARK, 169.0, 175.0, 69.0, 71.4, 24.0, 56.0, 0.4)
    abox(B, LED_C, 170.2, 173.8, 71.0, 71.9, 26.0, 54.0, 0.0)
    # pipe from hopper right side to the tank (2 segments + flanges)
    cyl(B, COPPER, V(104.0, 50.0, 91.6), V(158.0, 50.0, 91.6), 4.0, sides=14, caps=(True, True))
    cyl(B, COPPER, V(158.0, 50.0, 66.0), V(158.0, 50.0, 91.6), 4.0, sides=14, caps=(True, False))
    for xc in (118.0, 144.0):
        tube(B, COPPER, V(xc, 50.0, 91.6), V(xc + 2.2, 50.0, 91.6), 6.0, 4.0, sides=14)
    tube(B, COPPER, V(158.0, 50.0, 78.0), V(158.0, 50.0, 80.2), 6.0, 4.0, sides=14)
    abox(B, MDARK, 153.4, 162.6, 45.4, 54.6, 88.6, 94.6, 0.6)  # elbow clamp block

    # --- ports: input on -X, output on +X of the tank section
    _port_frame_x(B, 0.0, 8.0, 50.0, 50.0, 16.0)
    _port_frame_x(B, 190.0, 200.0, 50.0, 38.0, 12.0, inset=2.2)

    # --- bolts
    for xc in (12.0, 66.0, 118.0, 145.0):
        for zc in (16.0, 60.0):
            bolt(B, V(xc, 98.4, zc), V(0, 1, 0), r=0.9, h=0.85)
        for zc in (16.0, 60.0):
            bolt(B, V(xc, 1.6, zc), V(0, -1, 0), r=0.9, h=0.85)
    for x0 in (18.0, 74.0):
        for xc in (x0 + 5.0, x0 + 37.0):
            for zc in (30.0, 52.0):
                bolt(B, V(xc, 98.6, zc), V(0, 1, 0), r=0.9, h=0.85)
    for (xc, zc) in ((91.0, 61.0), (133.0, 61.0), (91.0, 39.0), (133.0, 39.0)):
        bolt(B, V(xc, 0.6, zc), V(0, -1, 0), r=0.9, h=0.55)
    for zc in (44.0, 56.0):
        cyl(B, MDARK, V(8.0, 64.0, zc), V(9.0, 64.0, zc), 1.3, 1.1, sides=6, caps=(False, True), phase=0.3)
        cyl(B, MDARK, V(8.0, 36.0, zc), V(9.0, 36.0, zc), 1.3, 1.1, sides=6, caps=(False, True), phase=0.3)
        cyl(B, MDARK, V(190.0, 60.0, zc), V(189.0, 60.0, zc), 1.3, 1.1, sides=6, caps=(False, True), phase=0.3)
        cyl(B, MDARK, V(190.0, 40.0, zc), V(189.0, 40.0, zc), 1.3, 1.1, sides=6, caps=(False, True), phase=0.3)
    for (bx, by, ax, xb) in ((182.0, 30.0, V(0, 1, 0), 30.0), (162.0, 30.0, V(0, 1, 0), 30.0)):
        bolt(B, V(24.0, 18.0, 4.5), V(0, 1, 0), r=0.9, h=0.8)
        bolt(B, V(176.0, 18.0, 4.5), V(0, 1, 0), r=0.9, h=0.8)
        bolt(B, V(24.0, 82.0, 4.5), V(0, -1, 0), r=0.9, h=0.8)
        bolt(B, V(176.0, 82.0, 4.5), V(0, -1, 0), r=0.9, h=0.8)


# =============================================================================================
# ASSEMBLER (200 x 100 x 100)
# =============================================================================================

def _joint(B, center, r, half_w, sides=16, slot=MDARK, cap_slot=MLIGHT):
    cx, cy, cz = center
    cyl(B, slot, V(cx, cy - half_w, cz), V(cx, cy + half_w, cz), r, r, sides=sides, caps=(True, True))
    cyl(B, cap_slot, V(cx, cy - half_w - 1.0, cz), V(cx, cy - half_w, cz), r * 0.55, r * 0.55, sides=10, caps=(False, True))
    cyl(B, cap_slot, V(cx, cy + half_w, cz), V(cx, cy + half_w + 1.0, cz), r * 0.55, r * 0.55, sides=10, caps=(False, True))


def mesh_assembler(B):
    # base skid
    for y0 in (6.0, 82.0):
        abox(B, MDARK, 0.0, 200.0, y0, y0 + 12.0, 0.0, 8.0, 0.9)
    for xc in (18.0, 75.0, 130.0, 182.0):
        abox(B, MDARK, xc - 5.0, xc + 5.0, 18.0, 82.0, 1.0, 6.4, 0.6)
    # main body + rear cabinet
    abox(B, METAL, 4.0, 166.0, 4.0, 96.0, 8.0, 84.0, 1.8)
    abox(B, MDARK, 166.0, 196.0, 8.0, 92.0, 8.0, 84.0, 1.5)

    # --- +Y side
    for xc in (12.0, 62.0, 114.0, 158.0):
        abox(B, MDARK, xc - 2.5, xc + 2.5, 96.0, 98.4, 12.0, 80.0, 0.5)
    for x0 in (18.0, 68.0, 122.0):
        abox(B, MORANGE, x0, x0 + 40.0, 96.4, 98.6, 22.0, 56.0, 0.9)
    abox(B, MDARK, 10.0, 160.0, 96.0, 98.8, 78.4, 83.2, 0.5)
    abox(B, LED_G, 14.0, 156.0, 98.4, 99.6, 80.0, 82.0, 0.0)
    # --- -Y side
    for xc in (12.0, 62.0, 114.0, 158.0):
        abox(B, MDARK, xc - 2.5, xc + 2.5, 1.6, 4.0, 12.0, 80.0, 0.5)
    for x0 in (68.0, 122.0):
        abox(B, MORANGE, x0, x0 + 34.0, 1.4, 3.6, 22.0, 56.0, 0.9)
    # operator console on -Y (x 16..58, z 30..72)
    abox(B, MDARK, 16.0, 58.0, 0.4, 4.6, 30.0, 72.0, 1.0)
    abox(B, LED_C, 21.0, 44.0, 0.1, 0.7, 46.0, 66.0, 0.0)
    for (bx, bz, s) in ((48.0, 60.0, LED_G), (52.5, 60.0, LED_O), (48.0, 54.0, LED_C), (52.5, 54.0, LED_R), (48.0, 48.0, LED_G), (52.5, 48.0, LED_O)):
        abox(B, s, bx, bx + 3.6, 0.1, 0.7, bz, bz + 4.0, 0.0)
    for gx in (24.0, 33.0, 42.0):
        cyl(B, COPPER, V(gx, 4.2, 38.0), V(gx, 0.2, 38.0), 3.4, 3.2, sides=12, caps=(False, True))
        cyl(B, DEVICE, V(gx, 0.4, 38.0), V(gx, 0.0, 38.0), 2.5, 2.5, sides=12, caps=(False, True))

    # --- rear cabinet details: orange door panels on -Y, vent on +Y, top slats
    for z0 in (16.0, 52.0):
        abox(B, MORANGE, 172.0, 191.0, 6.4, 8.4, z0, z0 + 28.0, 0.8)
    abox(B, MDARK, 186.0, 189.4, 5.0, 6.6, 58.0, 72.0, 0.5)
    abox(B, RUBBER, 172.0, 190.0, 91.0, 92.6, 58.0, 78.0, 0.0)
    for k in range(5):
        zc = 60.2 + k * 3.9
        abox(B, MDARK, 172.0, 190.0, 92.0, 93.6, zc - 1.0, zc + 1.0, 0.4)
    for xc in (174.0, 180.0, 186.0, 192.0):
        abox(B, MDARK, xc - 1.8, xc + 1.8, 12.0, 46.0, 84.0, 86.4, 0.45)

    # --- port frames: input (-X) and output hatch on the cabinet (+X)
    _port_frame_x(B, 0.0, 8.0, 50.0, 50.0, 15.0)
    abox(B, MORANGE, 196.0, 200.0, 30.0, 70.0, 28.0, 68.0, 1.0)
    abox(B, MDARK, 197.6, 199.4, 44.0, 56.0, 62.0, 68.0, 0.5)
    abox(B, MDARK, 196.0, 197.4, 34.0, 40.0, 32.0, 64.0, 0.5)
    abox(B, MDARK, 196.0, 197.4, 60.0, 66.0, 32.0, 64.0, 0.5)

    # --- robotic arm on top, folded low so the whole machine fits the 100 cm cell height
    AX, AY = 66.0, 50.0
    cyl(B, MDARK, V(AX, AY, 82.5), V(AX, AY, 89.6), 16.0, 15.2, sides=20, caps=(False, True))
    tube(B, MLIGHT, V(AX, AY, 83.0), V(AX, AY, 86.0), 19.4, 15.6, sides=20)
    obox(B, MORANGE, V(AX, AY, 93.2), V(26.0, 21.0, 9.4), E, 1.3)
    S = V(72.0, 50.0, 93.4)
    Ee = V(110.0, 50.0, 94.0)
    W = V(140.0, 50.0, 92.2)
    _joint(B, S, 5.0, 10.6, 16, MDARK, MLIGHT)
    beam(B, MORANGE, S, Ee, 9.0, 7.4, 0.9, up=(0, 1, 0))
    _joint(B, Ee, 5.0, 9.2, 16, MDARK, MLIGHT)
    beam(B, MORANGE, Ee, W, 7.2, 6.2, 0.8, up=(0, 1, 0))
    _joint(B, W, 3.9, 7.0, 14, MDARK, MLIGHT)
    obox(B, MDARK, V(142.0, 50.0, 90.8), V(10.5, 10.0, 7.0), E, 0.9)
    obox(B, MDARK, V(142.0, 50.0, 86.6), V(9.0, 15.0, 3.8), E, 0.8)
    for yc in (44.0, 56.0):
        abox(B, MDARK, 138.6, 145.4, yc - 1.4, yc + 1.4, 84.3, 86.4, 0.5)
    # hydraulic pistons (sleeve + rod) alongside the upper arm
    for (p0, p1) in ((V(76.0, 38.0, 88.6), V(100.0, 38.0, 92.8)), (V(116.0, 38.0, 92.6), V(134.0, 38.0, 90.2))):
        mid = p0 + (p1 - p0) * 0.52
        cyl(B, MLIGHT, p0, mid, 2.2, 2.2, sides=10, caps=(True, False))
        cyl(B, MDARK, mid, p1, 1.4, 1.4, sides=8, caps=(False, True))
    # cables along the arm (rubber) + clips
    cyl(B, RUBBER, V(74.0, 59.0, 95.6), V(109.0, 59.0, 96.4), 1.4, sides=8, caps=(True, True))
    cyl(B, RUBBER, V(112.0, 59.0, 95.6), V(138.0, 57.0, 92.8), 1.4, sides=8, caps=(True, True))
    for c in (V(88.0, 57.6, 96.0), V(124.0, 57.6, 94.6)):
        bolt(B, c, V(0, 1, 0), r=0.75, h=0.6)

    # --- gantry portal on top (x ~ 150) with carriage + hoist (top flush at z = 100)
    for y0 in (6.0, 84.0):
        abox(B, MDARK, 146.0, 154.0, y0, y0 + 10.0, 84.0, 99.4, 1.0)
    abox(B, MORANGE, 144.0, 156.0, 6.0, 94.0, 93.0, 99.6, 1.2)
    abox(B, MLIGHT, 141.0, 159.0, 24.0, 40.0, 92.0, 100.0, 0.9)
    abox(B, MDARK, 144.0, 156.0, 28.0, 36.0, 88.6, 92.4, 0.7)
    cyl(B, MLIGHT, V(150.0, 32.0, 88.6), V(150.0, 32.0, 86.4), 2.6, 2.6, sides=10, caps=(True, True))
    bolt(B, V(141.0, 32.0, 96.0), V(-1, 0, 0), r=0.9, h=0.8)

    # --- bolts
    for xc in (12.0, 62.0, 114.0, 158.0):
        for zc in (17.0, 76.0):
            bolt(B, V(xc, 98.4, zc), V(0, 1, 0), r=0.9, h=0.85)
            bolt(B, V(xc, 1.6, zc), V(0, -1, 0), r=0.9, h=0.85)
    for x0 in (18.0, 68.0, 122.0):
        for xc in (x0 + 4.5, x0 + 35.5):
            for zc in (26.0, 52.0):
                bolt(B, V(xc, 98.6, zc), V(0, 1, 0), r=0.9, h=0.85)
    for x0 in (68.0, 122.0):
        for xc in (x0 + 4.5, x0 + 29.5):
            for zc in (26.0, 52.0):
                bolt(B, V(xc, 1.4, zc), V(0, -1, 0), r=0.9, h=0.85)
    for (xc, zc) in ((19.5, 68.5), (54.5, 68.5), (19.5, 33.5), (54.5, 33.5)):
        bolt_in(B, V(xc, 0.0, zc), V(0, -1, 0), r=0.9, h=0.95)
    for (xc, zc) in ((174.0, 20.0), (189.0, 20.0), (174.0, 76.0), (189.0, 76.0)):
        bolt(B, V(xc, 6.4, zc), V(0, -1, 0), r=0.9, h=0.85)
    for (yc, zc) in ((62.0, 44.0), (62.0, 56.0)):
        cyl(B, MDARK, V(8.0, yc, zc), V(9.0, yc, zc), 1.3, 1.1, sides=6, caps=(False, True), phase=0.3)
    for (yc, zc) in ((38.0, 44.0), (38.0, 56.0)):
        cyl(B, MDARK, V(8.0, yc, zc), V(9.0, yc, zc), 1.3, 1.1, sides=6, caps=(False, True), phase=0.3)
    for (bx, by, ax) in ((24.0, 18.0, V(0, 1, 0)), (176.0, 18.0, V(0, 1, 0))):
        bolt(B, V(bx, by, 4.5), ax, r=0.9, h=0.8)
    for (bx, by, ax) in ((24.0, 82.0, V(0, -1, 0)), (176.0, 82.0, V(0, -1, 0))):
        bolt(B, V(bx, by, 4.5), ax, r=0.9, h=0.8)
    # grille corner bolts on cabinet +Y
    for (xc, zc) in ((170.0, 68.0), (192.0, 68.0)):
        bolt(B, V(xc, 92.0, zc), V(0, 1, 0), r=0.9, h=0.85)


# =============================================================================================
# TOOLS
# =============================================================================================

def mesh_tool_mallet(B):
    # handle (octagonal), pivot at grip base (0,0,0)
    cyl(B, WFRAME, V(0, 0, 0.6), V(0, 0, 37.0), 1.75, 2.05, sides=8, caps=(True, False), phase=math.pi / 8)
    cyl(B, MDARK, V(0, 0, 0.0), V(0, 0, 1.6), 2.45, 2.35, sides=12, caps=(True, True))
    tube(B, RUBBER, V(0, 0, 3.0), V(0, 0, 6.2), 2.35, 1.78, sides=12)
    tube(B, RUBBER, V(0, 0, 8.0), V(0, 0, 11.2), 2.3, 1.80, sides=12)
    # head (wooden block with chamfer) centered z=40.5 -> top ~46.3
    abox(B, WFRAME, -5.4, 5.4, -8.6, 8.6, 34.7, 46.3, 1.8)
    # steel bands around the head
    for (ya, yb) in ((-6.8, -5.0), (5.0, 6.8)):
        abox(B, MDARK, -5.7, 5.7, ya, yb, 34.4, 46.6, 0.6)
    # striking faces (steel caps)
    for yy, s in ((-9.0, -1.0), (8.6, 1.0)):
        ya, yb = (yy, yy + 0.9) if s > 0 else (yy, yy + 0.9)
        cyl(B, MLIGHT, V(0, yy, 40.5), V(0, yy + 0.9, 40.5), 4.1, 3.8, sides=16, caps=(True, True))
    # small bolts on the bands
    for yc in (-5.9, 5.9):
        cyl(B, MDARK, V(-3.2, yc, 46.5), V(-3.2, yc, 47.2), 0.85, 0.7, sides=6, caps=(False, True), phase=0.3)
        cyl(B, MDARK, V(3.2, yc, 46.5), V(3.2, yc, 47.2), 0.85, 0.7, sides=6, caps=(False, True), phase=0.3)


def mesh_tool_pickaxe(B):
    # handle
    cyl(B, WFRAME, V(0, 0, 0.6), V(0, 0, 68.0), 1.6, 1.45, sides=8, caps=(True, False), phase=math.pi / 8)
    cyl(B, MDARK, V(0, 0, 0.0), V(0, 0, 1.6), 2.2, 2.1, sides=12, caps=(True, True))
    tube(B, RUBBER, V(0, 0, 3.0), V(0, 0, 11.5), 2.05, 1.62, sides=12)
    for zc in (13.0, 58.0, 61.0):
        tube(B, RUBBER, V(0, 0, zc), V(0, 0, zc + 1.8), 1.85, 1.5, sides=10)
    # head collar
    abox(B, MDARK, -2.9, 2.9, -4.2, 4.2, 60.4, 68.4, 0.9)
    for sx in (-1.0, 1.0):
        bolt(B, V(2.6 * sx, 0.0, 64.4), V(sx, 0, 0), r=0.75, h=0.6)
    # curved pick arms (+Y and -Y)
    for sy in (-1.0, 1.0):
        pts = [V(0, 3.4 * sy, 65.0), V(0, 11.5 * sy, 66.2), V(0, 20.0 * sy, 64.6), V(0, 27.5 * sy, 60.2), V(0, 33.0 * sy, 53.8)]
        rad = [2.45, 2.15, 1.65, 1.05, 0.35]
        for k in range(len(pts) - 1):
            cyl(B, MLIGHT, pts[k], pts[k + 1], rad[k], rad[k + 1], sides=8, caps=(True, True))
        # collar band on the arm
        obox(B, MDARK, (pts[0] + pts[1]) * 0.5 + V(0, 0.6 * sy, 0), V(4.2, 3.4, 4.6), frame_from_axis(pts[1] - pts[0], up=(0, 0, 1)), 0.6)


# =============================================================================================
# registry
# =============================================================================================

def _wrapped_ceiling_wood(B):
    tmp = Builder(B.name)
    mesh_wood_floor(tmp)
    m = tmp.transformed(True, 100.0)
    for slot, P, N, UV, T in m.arrays():
        B.add(slot, P, N, UV, T)


def _wrapped_ceiling_stone(B):
    tmp = Builder(B.name)
    mesh_stone_floor(tmp)
    m = tmp.transformed(True, 100.0)
    for slot, P, N, UV, T in m.arrays():
        B.add(slot, P, N, UV, T)


MESHES = [
    # name, fn, size_cm (physical footprint W,D,H), scale mode, collision, family, desc
    ("SM_Con_wood_block", mesh_wood_block, (100, 100, 100), "cell", "box", "wood_block", "Plank cube: 5 horizontal board layers, corner posts, rails, cross beams, iron straps, bolts"),
    ("SM_Con_stone_block", mesh_stone_block, (100, 100, 100), "cell", "box", "stone_block", "Masonry cube: irregular brick shell on all 6 faces, recessed mortar, iron tie plates, bolts"),
    ("SM_Con_wood_wall", mesh_wood_wall, (100, 100, 100), "cell", "box", "wood_wall", "Timber wall 18 cm thick (Y 41..59): 7 vertical planks, posts, rails, diagonal braces, iron corner plates, bolts", (0, 100, 41, 59, 0, 100)),
    ("SM_Con_stone_wall", mesh_stone_wall, (100, 100, 100), "cell", "box", "stone_wall", "Masonry wall 18 cm thick (Y 41..59): brick skins on both faces, end bricks, cap stones, iron clamps, bolts", (0, 100, 41, 59, 0, 100)),
    ("SM_Con_wood_floor", mesh_wood_floor, (100, 100, 100), "cell", "box", "wood_floor", "Timber floor slab (Z 0..16): rim joists, 6 split plank lanes, 3 joists, iron straps, bolts", (0, 100, 0, 100, 0, 16)),
    ("SM_Con_stone_floor", mesh_stone_floor, (100, 100, 100), "cell", "box", "stone_floor", "Stone floor slab (Z 0..16): base, 4x4 paving stones, curb stones, iron straps, bolts", (0, 100, 0, 100, 0, 16)),
    ("SM_Con_wood_ceiling", _wrapped_ceiling_wood, (100, 100, 100), "cell", "box", "wood_ceiling", "Timber ceiling slab (Z 84..100): mirrored floor with hanging joists", (0, 100, 0, 100, 84, 100)),
    ("SM_Con_stone_ceiling", _wrapped_ceiling_stone, (100, 100, 100), "cell", "box", "stone_ceiling", "Stone ceiling slab (Z 84..100): mirrored floor with hanging paving stones", (0, 100, 0, 100, 84, 100)),
    ("SM_Con_wood_corner", mesh_wood_corner, (100, 100, 100), "cell", "box", "wood_corner", "Corner post 25x25x100: chamfered timber post, 4 corner battens, base/top caps, 3 iron bands, bolts", (0, 25, 0, 25, 0, 100)),
    ("SM_Con_stone_corner", mesh_stone_corner, (100, 100, 100), "cell", "box", "stone_corner", "Stone corner pillar 25x25x100: plinth, 4 stacked drums, capital, 3 iron bands, bolts", (0, 25, 0, 25, 0, 100)),
    ("SM_Con_wood_stairs", mesh_wood_stairs, (100, 100, 100), "cell", "complex", "wood_stairs", "Timber stairs: 4 steps (25 cm rise/run along +X), plank treads, risers, stepped stringers, anti-slip strips"),
    ("SM_Con_stone_stairs", mesh_stone_stairs, (100, 100, 100), "cell", "complex", "stone_stairs", "Stone stairs: 4 steps (25 cm rise/run along +X), stone slabs, risers, stepped stone stringers"),
    ("SM_Con_wood_slope", mesh_wood_slope, (100, 100, 100), "cell", "complex", "wood_slope", "Timber ramp wedge rising +X (z 2 -> 98): plank deck, triangular skirts, side curbs, anti-slip cleats, clamps, bolts", (0, 100, 0, 100, 0, 97.6)),
    ("SM_Con_stone_slope", mesh_stone_slope, (100, 100, 100), "cell", "complex", "stone_slope", "Stone ramp wedge rising +X (z 2 -> 98): stone slab deck, skirts, cast curbs, cleats, clamps, bolts", (0, 100, 0, 100, 0, 97.6)),
    ("SM_Con_wood_frame", mesh_wood_frame, (100, 100, 100), "cell", "box", "wood_frame", "Timber scaffold frame: 12 beams 8.4 cm, 8 iron corner castings, 24 bolts"),
    ("SM_Con_stone_frame", mesh_stone_frame, (100, 100, 100), "cell", "box", "stone_frame", "Stone-iron scaffold frame: 12 split stone beams, 8 iron corner castings, 24 bolts"),
    ("SM_Con_pipe", mesh_pipe, (100, 100, 100), "cell", "box", "pipe", "Conveyor tube: hollow 22 cm tube, orange end flanges with bolt rings, collars, saddle mount, LED strip, conduit", (0, 100, 31, 69, 0, 68)),
    ("SM_Con_container", mesh_container, (100, 100, 100), "physical", "box", "container", "Ribbed metal cargo crate: frame rails, orange corner castings, corrugated ribs, double doors with lock bars/hinges, LED"),
    ("SM_Con_battery_large", mesh_battery_large, (100, 100, 100), "physical", "box", "battery_large", "Industrial battery: plinth, ribbed dark casing, orange armor panels, vent grille, top lid, 2 terminals + copper bus, LED charge bars"),
    ("SM_Con_battery_small", mesh_battery_small, (25, 25, 50), "physical", "box", "battery_small", "Small battery pack 25x25x50: rubber feet, orange casing with ribs, steel bands, top cap, 2 terminals, LED strip, rating plate"),
    ("SM_Con_solar_panel", mesh_solar_panel, (200, 100, 25), "physical", "box", "solar_panel", "Solar panel 200x100x25: aluminum frame, 8x4 polycrystalline cell grid, cross rails, 4 feet, junction box, conduit, corner caps"),
    ("SM_Con_refiner", mesh_refiner, (200, 100, 100), "physical", "box", "refiner", "Refiner 200x100x100: skid body, ribbed sides, orange panels, top hopper, tank + exhaust stack, copper pipes, control panel, ports +-X, LED strips"),
    ("SM_Con_assembler", mesh_assembler, (200, 100, 100), "physical", "box", "assembler", "Assembler 200x100x100: body, rear cabinet with vents, robotic arm (pedestal, joints, gripper, pistons, cables), gantry portal, console, ports +-X"),
    ("SM_Tool_Mallet", mesh_tool_mallet, (16, 24, 47), "tool", "none", "tool_mallet", "Wooden mallet ~45 cm: octagonal handle, rubber grip wraps, chamfered head, steel bands + striking caps (pivot at grip base)", (-6, 6, -10, 10, 0, 47.4)),
    ("SM_Tool_Pickaxe", mesh_tool_pickaxe, (6, 66, 68), "tool", "none", "tool_pickaxe", "Steel pickaxe ~70 cm: octagonal handle, grip wrap, iron collar, curved twin pick arms (pivot at grip base)", (-4, 4, -34, 34, 0, 69.5)),
]


# =============================================================================================
# glTF 2.0 export
# =============================================================================================

COMP_FLOAT, COMP_USHORT, COMP_UINT = 5126, 5123, 5125
TARGET_ARRAY, TARGET_ELEMENT = 34962, 34963


def build_gltf(asset_name, slots_arrays, extras=None):
    buf = bytearray()
    views = []
    accessors = []

    def add_view(data, target):
        while len(buf) % 4:
            buf.append(0)
        off = len(buf)
        buf.extend(data)
        views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data), "target": target})
        return len(views) - 1

    def add_acc(arr, comp, typ, target, minmax=False):
        arr = np.ascontiguousarray(arr)
        v = add_view(arr.tobytes(), target)
        a = {"bufferView": v, "componentType": comp, "count": int(arr.shape[0]), "type": typ}
        if minmax:
            a["min"] = [float(x) for x in arr.min(axis=0)]
            a["max"] = [float(x) for x in arr.max(axis=0)]
        accessors.append(a)
        return len(accessors) - 1

    materials = []
    mat_index = {}
    gprims = []
    stats = {}
    for slot, P, N, UV, T in slots_arrays:
        if slot not in mat_index:
            mat_index[slot] = len(materials)
            col, met, rough = SLOT_PREVIEW.get(slot, ((0.6, 0.6, 0.6), 0.0, 0.6))
            materials.append({"name": slot, "doubleSided": False,
                              "pbrMetallicRoughness": {"baseColorFactor": [col[0], col[1], col[2], 1.0],
                                                       "metallicFactor": met, "roughnessFactor": rough}})
        # authoring cm (x,y,z) -> glTF m (x, z, y)
        Pg = np.stack([P[:, 0] * 0.01, P[:, 2] * 0.01, P[:, 1] * 0.01], axis=1).astype("<f4")
        Ng = np.stack([N[:, 0], N[:, 2], N[:, 1]], axis=1).astype(np.float64)
        ln = np.linalg.norm(Ng, axis=1, keepdims=True)
        Ng = (Ng / np.maximum(ln, 1e-12)).astype("<f4")
        UVg = UV.astype("<f4")
        # swap winding: mirrored y/z mapping keeps outward triangles CCW in glTF (right-handed) space
        Tw = T[:, [0, 2, 1]]
        if len(Pg) <= 65535:
            idx = Tw.reshape(-1).astype("<u2")
            icomp = COMP_USHORT
        else:
            idx = Tw.reshape(-1).astype("<u4")
            icomp = COMP_UINT
        attrs = {
            "POSITION": add_acc(Pg, COMP_FLOAT, "VEC3", TARGET_ARRAY, minmax=True),
            "NORMAL": add_acc(Ng, COMP_FLOAT, "VEC3", TARGET_ARRAY),
            "TEXCOORD_0": add_acc(UVg, COMP_FLOAT, "VEC2", TARGET_ARRAY),
        }
        ia = add_acc(idx.reshape(-1, 1), icomp, "SCALAR", TARGET_ELEMENT)
        gprims.append({"attributes": attrs, "indices": ia, "material": mat_index[slot], "mode": 4,
                       "extras": {"name": slot}})
        stats[slot] = int(len(Tw))
    while len(buf) % 4:
        buf.append(0)
    uri = "data:application/octet-stream;base64," + base64.b64encode(bytes(buf)).decode("ascii")
    doc = {
        "asset": {"version": "2.0", "generator": "ExoWorld gen_construction_assets.py"},
        "scene": 0,
        "scenes": [{"name": asset_name, "nodes": [0]}],
        "nodes": [{"name": asset_name, "mesh": 0}],
        "meshes": [{"name": asset_name, "primitives": gprims}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(buf), "uri": uri}],
    }
    if extras:
        doc["extras"] = extras
    return doc, stats


def validate_gltf(path):
    doc = json.loads(path.read_text(encoding="utf-8"))
    errs = []
    raw = base64.b64decode(doc["buffers"][0]["uri"].split(",", 1)[1])
    if len(raw) != doc["buffers"][0]["byteLength"]:
        errs.append("buffer length mismatch")
    mn = np.array([1e9, 1e9, 1e9])
    mx = -mn
    tris = 0
    for a in doc["accessors"]:
        bv = doc["bufferViews"][a["bufferView"]]
        if bv["byteOffset"] + bv["byteLength"] > len(raw):
            errs.append("accessor overrun")
    for p in doc["meshes"][0]["primitives"]:
        pa = doc["accessors"][p["attributes"]["POSITION"]]
        mn = np.minimum(mn, pa["min"])
        mx = np.maximum(mx, pa["max"])
        tris += doc["accessors"][p["indices"]]["count"] // 3
    return {"tris": tris, "min_m": mn, "max_m": mx, "errors": errs}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {"generator": "gen_construction_assets.py", "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up)",
                "meshes": []}
    problems = []
    for row in MESHES:
        name, fn, size, scale_mode, collision, family, desc = row[:7]
        fp = row[7] if len(row) > 7 else (0.0, float(size[0]), 0.0, float(size[1]), 0.0, float(size[2]))
        if args.only and args.only.lower() not in name.lower():
            continue
        B = Builder(name)
        fn(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = B.bounds()
        tol = 0.06
        if scale_mode == "tool":
            if abs(mn[2]) > 0.2 or abs(mx[2] - fp[5]) > 1.5:
                problems.append(f"{name}: tool z bounds [{mn[2]:.2f},{mx[2]:.2f}] vs expected {fp[5]}")
            if abs(mn[0] + mx[0]) > 1.5 or abs(mn[1] + mx[1]) > 1.5:
                problems.append(f"{name}: tool xy not centred: x[{mn[0]:.2f},{mx[0]:.2f}] y[{mn[1]:.2f},{mx[1]:.2f}]")
        else:
            # expected physical box (footprint) in cm, pivot at its min corner
            for ax, axn in ((0, "x"), (1, "y"), (2, "z")):
                lo_e, hi_e = fp[ax * 2], fp[ax * 2 + 1]
                if mn[ax] < lo_e - tol or mx[ax] > hi_e + tol:
                    problems.append(f"{name}: {axn} exceeds box: [{mn[ax]:.2f},{mx[ax]:.2f}] vs [{lo_e},{hi_e}]")
                if mn[ax] > lo_e + 1.3:
                    problems.append(f"{name}: min {axn} not at pivot: {mn[ax]:.2f} vs {lo_e}")
                if mx[ax] < hi_e - 1.3:
                    problems.append(f"{name}: max {axn} short of box: {mx[ax]:.2f} vs {hi_e}")
        want_nanite = bool(tris > 2000)
        slots = [s for s, *_ in arrs]
        doc, stats = build_gltf(name, arrs, extras={"family": family, "size_cm": list(size), "scale_mode": scale_mode})
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        if chk["tris"] != tris:
            problems.append(f"{name}: tri mismatch {chk['tris']} != {tris}")
        entry = {
            "asset": name, "file": f"{name}.gltf", "family": family, "desc": desc,
            "size_cm": list(size), "scale_mode": scale_mode, "collision": collision,
            "nanite_requested": want_nanite,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx]},
            "has_led": any(s.startswith("LED") for s in slots),
        }
        manifest["meshes"].append(entry)
        print(f"[mesh] {name:<24} tris {tris:>5}  slots {len(slots):>2}  bounds ({mn[0]:6.1f},{mn[1]:6.1f},{mn[2]:6.1f})..({mx[0]:6.1f},{mx[1]:6.1f},{mx[2]:6.1f})  nanite={want_nanite}")
    (out_dir / "manifest_generated.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[mesh] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s -> {out_dir}")
    if problems:
        print("[mesh] BOUNDS/PIVOT WARNINGS:")
        for p in problems:
            print("   -", p)
    else:
        print("[mesh] bounds/pivot checks OK")


if __name__ == "__main__":
    main()
