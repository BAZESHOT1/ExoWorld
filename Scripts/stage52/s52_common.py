#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - shared procedural geometry helpers (numpy only, CC0).

Reuses the Builder + base primitives of the Stage 5 construction generator
(Scripts/construction/gen_construction_assets.py: abox/obox/beam/cyl/tube/bolt/prism_xz) and adds
smooth curved primitives needed by the Stage 5.2 components and blocks:
    sphere, torus, sweep_tube, loft, gear, annulus, center_builder, translate

Authoring space is identical to the construction pipeline: centimetres, +X forward, +Y right, +Z up.
glTF export maps (x, y, z) cm -> (x, z, y)/100 m with winding swapped; Interchange imports it back
to UE (x, y, z) cm unchanged (verified by the Stage 5 pipeline).
"""
from __future__ import annotations

import base64
import json
import math
import sys
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
if str(ROOT / "Scripts" / "construction") not in sys.path:
    sys.path.insert(0, str(ROOT / "Scripts" / "construction"))
import gen_construction_assets as gca  # noqa: E402

Builder = gca.Builder
V = gca.V
E = np.eye(3)
Z3 = np.zeros(3)
_basis = gca._basis
abox = gca.abox
obox = gca.obox
beam = gca.beam
cyl = gca.cyl
tube = gca.tube
bolt = gca.bolt
bolt_in = gca.bolt_in
prism_xz = gca.prism_xz
frustum_rect = gca.frustum_rect
emit_quad = gca.emit_quad
emit_tri = gca.emit_tri
planar_uv = gca.planar_uv
frame_from_axis = gca.frame_from_axis


# =============================================================================================
# Stage 5.2 material name -> glTF preview (colour, metallic, roughness) and emissive flag
#   Components: "Comp_*"  -> /Game/Components/Materials/MI_Comp_*  (master M_Comp_PBR)
#   Blocks: legacy Stage 5 slot names ("MetalPanel", ..., "LED_Cyan") -> existing MI_Con_*
#           plus "Concrete" -> new /Game/Construction/Materials/MI_Con_Concrete
# =============================================================================================

COMP_SLOT_PREVIEW = {
    "Comp_Steel":         ((0.62, 0.67, 0.74), 1.0, 0.42),
    "Comp_SteelLight":    ((0.86, 0.89, 0.93), 1.0, 0.30),
    "Comp_DarkSteel":     ((0.22, 0.25, 0.30), 1.0, 0.48),
    "Comp_Iron":          ((0.36, 0.33, 0.30), 0.8, 0.60),
    "Comp_Copper":        ((0.95, 0.48, 0.22), 1.0, 0.36),
    "Comp_Brass":         ((0.86, 0.66, 0.26), 1.0, 0.38),
    "Comp_Gold":          ((0.95, 0.76, 0.32), 1.0, 0.26),
    "Comp_Cobalt":        ((0.12, 0.30, 0.82), 1.0, 0.34),
    "Comp_Plastic":       ((0.075, 0.08, 0.09), 0.0, 0.62),
    "Comp_PlasticOrange": ((0.96, 0.36, 0.06), 0.0, 0.50),
    "Comp_PlasticWhite":  ((0.88, 0.89, 0.90), 0.0, 0.55),
    "Comp_PCB":           ((0.06, 0.34, 0.16), 0.0, 0.40),
    "Comp_Carbon":        ((0.18, 0.19, 0.22), 0.2, 0.38),
    "Comp_CrystalViolet": ((0.42, 0.16, 0.85), 0.0, 0.30),
    "Comp_GlowCyan":      ((0.10, 0.75, 1.00), 0.0, 0.30),
    "Comp_GlowOrange":    ((1.00, 0.42, 0.06), 0.0, 0.30),
    "Comp_GlowUranium":   ((0.20, 0.95, 0.62), 0.0, 0.30),
    "Comp_GlowBlue":      ((0.20, 0.45, 1.00), 0.0, 0.30),
    "Comp_Rubber":        ((0.07, 0.07, 0.075), 0.0, 0.88),
}
# HDR emissive colours written to the glTF preview material only (the real look comes from the MI).
COMP_SLOT_EMISSIVE = {
    "Comp_CrystalViolet": (0.45, 0.10, 1.00),
    "Comp_GlowCyan": (0.05, 0.55, 1.00),
    "Comp_GlowOrange": (1.00, 0.35, 0.03),
    "Comp_GlowUranium": (0.10, 1.00, 0.55),
    "Comp_GlowBlue": (0.08, 0.30, 1.00),
}
CON_SLOT_PREVIEW = dict(gca.SLOT_PREVIEW)
CON_SLOT_PREVIEW["Concrete"] = ((0.56, 0.56, 0.55), 0.0, 0.88)
GLTF_PREVIEW = {}
GLTF_PREVIEW.update(CON_SLOT_PREVIEW)
GLTF_PREVIEW.update(COMP_SLOT_PREVIEW)


# =============================================================================================
# Rotation helpers (3x3 matrices; columns = local axes expressed in authoring space)
# =============================================================================================

def rot_x(deg: float) -> np.ndarray:
    a = math.radians(deg)
    c, s = math.cos(a), math.sin(a)
    return np.array([[1.0, 0.0, 0.0], [0.0, c, -s], [0.0, s, c]])


def rot_y(deg: float) -> np.ndarray:
    a = math.radians(deg)
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, 0.0, s], [0.0, 1.0, 0.0], [-s, 0.0, c]])


def rot_z(deg: float) -> np.ndarray:
    a = math.radians(deg)
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]])


def axes(ex, ey, ez) -> np.ndarray:
    return np.stack([np.asarray(ex, float), np.asarray(ey, float), np.asarray(ez, float)], axis=1)


# =============================================================================================
# Smooth primitives (per-vertex normals; winding fixed by emit_quad/emit_tri hints)
# =============================================================================================

def _ring_pts(center, a, u, v, r, seg, phase=0.0):
    ang = phase + np.arange(seg + 1) * (2.0 * math.pi / seg)
    rad = np.cos(ang)[:, None] * u[None, :] + np.sin(ang)[:, None] * v[None, :]
    return center[None, :] + rad * r, rad


def sphere(B, slot, center, r, seg=12, rings=8, axis=(0.0, 0.0, 1.0), uv_scale=4.0):
    """UV sphere with poles along `axis`; smooth normals. tris = seg * 2 * (rings - 1)."""
    c = np.asarray(center, float)
    a, u, v = _basis(axis)
    a = a / np.linalg.norm(a)
    m = max(2, int(rings))
    n = max(3, int(seg))
    # latitude rings i = 1..m-1
    grid = []
    for i in range(1, m):
        th = math.pi * i / m
        ring = []
        for j in range(n):
            ph = 2.0 * math.pi * j / n
            d = math.sin(th) * (math.cos(ph) * u + math.sin(ph) * v) + math.cos(th) * a
            ring.append((c + r * d, d))
        grid.append(ring)
    su = 2.0 * math.pi * r / 100.0 * uv_scale
    sv = math.pi * r / 100.0 * uv_scale
    top = c + a * r
    bot = c - a * r

    def uv(j, i):
        return np.array([su * j / n, sv * i / m])

    # top cap
    for j in range(n):
        P = np.array([top, grid[0][j][0], grid[0][(j + 1) % n][0]])
        N = np.array([a, grid[0][j][1], grid[0][(j + 1) % n][1]])
        UV = np.array([uv(j + 0.5, 0.0), uv(j, 1.0), uv(j + 1, 1.0)])
        emit_tri(B, slot, P, N, UV, a)
    # body
    for i in range(len(grid) - 1):
        for j in range(n):
            j2 = (j + 1) % n
            P = np.array([grid[i][j][0], grid[i][j2][0], grid[i + 1][j2][0], grid[i + 1][j][0]])
            N = np.array([grid[i][j][1], grid[i][j2][1], grid[i + 1][j2][1], grid[i + 1][j][1]])
            UV = np.array([uv(j, i + 1), uv(j + 1, i + 1), uv(j + 1, i + 2), uv(j, i + 2)])
            hint = N[0] + N[2]
            emit_quad(B, slot, P, N, UV, hint)
    # bottom cap
    last = grid[-1]
    for j in range(n):
        P = np.array([bot, last[(j + 1) % n][0], last[j][0]])
        N = np.array([-a, last[(j + 1) % n][1], last[j][1]])
        UV = np.array([uv(j + 0.5, m), uv(j + 1, m - 1), uv(j, m - 1)])
        emit_tri(B, slot, P, N, UV, -a)


def torus(B, slot, center, axis, R, r, seg_major=20, seg_minor=8, arc=None, uv_scale=4.0, end_caps=False):
    """Torus (or partial arc if arc=(a0, a1) in radians) with smooth normals. Full tris = M*N*2."""
    c = np.asarray(center, float)
    a, u, v = _basis(axis)
    a = a / np.linalg.norm(a)
    full = arc is None
    a0, a1 = (0.0, 2.0 * math.pi) if full else (float(arc[0]), float(arc[1]))
    M = max(3, int(seg_major))
    N = max(3, int(seg_minor))
    n_i = M if full else M + 1
    arc_len = abs(a1 - a0)
    grid = []
    for i in range(n_i + 1 if full else M):
        th = a0 + (a1 - a0) * (i / M)
        e_r = math.cos(th) * u + math.sin(th) * v
        cc = c + R * e_r
        ring = []
        for j in range(N + 1):
            ph = 2.0 * math.pi * j / N
            d = math.cos(ph) * e_r + math.sin(ph) * a
            ring.append((cc + r * d, d))
        grid.append(ring)
    su = arc_len * R / 100.0 * uv_scale
    sv = 2.0 * math.pi * r / 100.0 * uv_scale
    for i in range(M):
        r0 = grid[i]
        r1 = grid[(i + 1) % (M if full else M)]
        for j in range(N):
            P = np.array([r0[j][0], r0[j + 1][0], r1[j + 1][0], r1[j][0]])
            Nn = np.array([r0[j][1], r0[j + 1][1], r1[j + 1][1], r1[j][1]])
            UV = np.array([[su * i / M, sv * j / N], [su * i / M, sv * (j + 1) / N],
                           [su * (i + 1) / M, sv * (j + 1) / N], [su * (i + 1) / M, sv * j / N]])
            emit_quad(B, slot, P, Nn, UV, Nn[0] + Nn[2])
    if (not full) and end_caps:
        for i_end, th, nrm in ((0, a0, -1.0), (M, a1, 1.0)):
            tang = np.cross(a, math.cos(th) * u + math.sin(th) * v) * nrm
            cc = c + R * (math.cos(th) * u + math.sin(th) * v)
            ring = grid[i_end]
            for j in range(N):
                P = np.array([cc, ring[j][0], ring[j + 1][0]])
                Nn = np.repeat(tang[None, :], 3, axis=0)
                UV = planar_uv(P, tang, uv_scale / 100.0)
                emit_tri(B, slot, P, Nn, UV, tang)


def sweep_tube(B, slot, pts, r, sides=10, caps=(True, True), uv_scale=4.0, radii=None, phase=0.0):
    """Swept circular tube along a polyline (parallel-transport frames). tris = (n-1)*sides*2 + caps."""
    P = np.asarray(pts, float)
    n = len(P)
    if radii is None:
        radii = [r] * n
    T = np.zeros_like(P)
    for i in range(n):
        if i == 0:
            T[i] = P[1] - P[0]
        elif i == n - 1:
            T[i] = P[-1] - P[-2]
        else:
            T[i] = P[i + 1] - P[i - 1]
        T[i] /= max(np.linalg.norm(T[i]), 1e-9)
    # initial frame
    ref = V(0.0, 0.0, 1.0) if abs(T[0][2]) < 0.9 else V(1.0, 0.0, 0.0)
    u = np.cross(T[0], ref)
    u /= np.linalg.norm(u)
    rings = []
    norms_f = []
    for i in range(n):
        if i > 0:
            u = u - T[i] * float(np.dot(u, T[i]))
            ln = np.linalg.norm(u)
            if ln < 1e-6:
                ref = V(0.0, 1.0, 0.0) if abs(T[i][1]) < 0.9 else V(1.0, 0.0, 0.0)
                u = np.cross(T[i], ref)
                ln = np.linalg.norm(u)
            u = u / ln
        v = np.cross(T[i], u)
        ang = phase + np.arange(sides) * (2.0 * math.pi / sides)
        rad = np.cos(ang)[:, None] * u[None, :] + np.sin(ang)[:, None] * v[None, :]
        rings.append(P[i][None, :] + rad * radii[i])
        norms_f.append(rad)
    # UV
    seg_len = np.linalg.norm(np.diff(P, axis=0), axis=1)
    cum = np.concatenate([[0.0], np.cumsum(seg_len)]) / 100.0 * uv_scale
    circ = 2.0 * math.pi * float(np.mean(radii)) / 100.0 * uv_scale
    for i in range(n - 1):
        for j in range(sides):
            j2 = (j + 1) % sides
            Pp = np.array([rings[i][j], rings[i][j2], rings[i + 1][j2], rings[i + 1][j]])
            Nn = np.array([norms_f[i][j], norms_f[i][j2], norms_f[i + 1][j2], norms_f[i + 1][j]])
            UV = np.array([[circ * j / sides, cum[i]], [circ * (j + 1) / sides, cum[i]],
                           [circ * (j + 1) / sides, cum[i + 1]], [circ * j / sides, cum[i + 1]]])
            emit_quad(B, slot, Pp, Nn, UV, Nn[0] + Nn[2])
    if caps[0]:
        nrm = -T[0]
        for j in range(sides):
            j2 = (j + 1) % sides
            Pp = np.array([P[0], rings[0][j], rings[0][j2]])
            Nn = np.repeat(nrm[None, :], 3, axis=0)
            UV = planar_uv(Pp, nrm, uv_scale / 100.0)
            emit_tri(B, slot, Pp, Nn, UV, nrm)
    if caps[1]:
        nrm = T[-1]
        for j in range(sides):
            j2 = (j + 1) % sides
            Pp = np.array([P[-1], rings[-1][j2], rings[-1][j]])
            Nn = np.repeat(nrm[None, :], 3, axis=0)
            UV = planar_uv(Pp, nrm, uv_scale / 100.0)
            emit_tri(B, slot, Pp, Nn, UV, nrm)


def loft(B, slot, rings, closed=True, caps=(True, True), flip=False, uv_scale=4.0, cap_slot=None, cap_slots=None):
    """Loft through a sequence of rings (each (n,3), same n). Smooth normals oriented outward from
    the ring centroid (`flip=True` -> inward, for hollow inner walls)."""
    R = [np.asarray(r, float) for r in rings]
    n = len(R[0])
    m = len(R)
    C = np.array([r.mean(axis=0) for r in R])
    Nrm = []
    for i in range(m):
        d = C[min(i + 1, m - 1)] - C[max(i - 1, 0)]
        dl = np.linalg.norm(d)
        d = d / dl if dl > 1e-9 else V(0.0, 0.0, 0.0)
        ring_n = np.zeros((n, 3))
        for j in range(n):
            if closed:
                e = R[i][(j + 1) % n] - R[i][(j - 1) % n]
            else:
                e = R[i][min(j + 1, n - 1)] - R[i][max(j - 1, 0)]
            nn = np.cross(e, d)
            ln = np.linalg.norm(nn)
            if ln < 1e-9:
                nn = R[i][j] - C[i]
                ln = max(np.linalg.norm(nn), 1e-9)
            nn = nn / ln
            out = R[i][j] - C[i]
            if float(np.dot(nn, out)) < 0.0:
                nn = -nn
            if flip:
                nn = -nn
            ring_n[j] = nn
        Nrm.append(ring_n)
    # UV cumulative lengths
    perim = np.zeros((m, n + 1))
    for i in range(m):
        seg = np.linalg.norm(np.roll(R[i], -1, axis=0) - R[i], axis=1) if closed else np.linalg.norm(np.diff(R[i], axis=0), axis=1)
        perim[i, 1:] = np.cumsum(seg)
    path = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(C, axis=0), axis=1))])
    sc = uv_scale / 100.0
    jmax = n if closed else n - 1
    for i in range(m - 1):
        for j in range(jmax):
            j2 = (j + 1) % n
            Pp = np.array([R[i][j], R[i][j2], R[i + 1][j2], R[i + 1][j]])
            Nn = np.array([Nrm[i][j], Nrm[i][j2], Nrm[i + 1][j2], Nrm[i + 1][j]])
            UV = np.array([[perim[i, j] * sc, path[i] * sc], [perim[i, j + 1] * sc, path[i] * sc],
                           [perim[i + 1, j + 1] * sc, path[i + 1] * sc], [perim[i + 1, j] * sc, path[i + 1] * sc]])
            emit_quad(B, slot, Pp, Nn, UV, Nn[0] + Nn[2])
    # caps
    cs = [cap_slot] * 2 if cap_slots is None else list(cap_slots)
    if caps[0]:
        sl = cs[0] or slot
        d = C[1] - C[0]
        nrm = -d / max(np.linalg.norm(d), 1e-9)
        if flip:
            nrm = -nrm
        for j in range(n if closed else n - 1):
            j2 = (j + 1) % n
            Pp = np.array([C[0], R[0][j], R[0][j2]])
            Nn = np.repeat(nrm[None, :], 3, axis=0)
            UV = planar_uv(Pp, nrm, sc)
            emit_tri(B, sl, Pp, Nn, UV, nrm)
    if caps[1]:
        sl = cs[1] or slot
        d = C[-1] - C[-2]
        nrm = d / max(np.linalg.norm(d), 1e-9)
        if flip:
            nrm = -nrm
        for j in range(n if closed else n - 1):
            j2 = (j + 1) % n
            Pp = np.array([C[-1], R[-1][j2], R[-1][j]])
            Nn = np.repeat(nrm[None, :], 3, axis=0)
            UV = planar_uv(Pp, nrm, sc)
            emit_tri(B, sl, Pp, Nn, UV, nrm)


def annulus(B, slot, center, axis, r_out, r_in, sides=20, uv_scale=4.0, two_sided=False):
    """Flat ring (washer face) at `center` facing +axis. tris = sides*2 (x2 if two_sided)."""
    c = np.asarray(center, float)
    a, u, v = _basis(axis)
    a = a / np.linalg.norm(a)
    ang = np.arange(sides + 1) * (2.0 * math.pi / sides)
    dirs = np.cos(ang)[:, None] * u[None, :] + np.sin(ang)[:, None] * v[None, :]
    o = c[None, :] + dirs * r_out
    i = c[None, :] + dirs * r_in
    sc = uv_scale / 100.0
    signs = (1.0, -1.0) if two_sided else (1.0,)
    for sgn in signs:
        nrm = a * sgn
        for k in range(sides):
            k2 = k + 1
            Pp = np.array([o[k], o[k2], i[k2], i[k]])
            Nn = np.repeat(nrm[None, :], 4, axis=0)
            UV = planar_uv(Pp, nrm, sc)
            emit_quad(B, slot, Pp, Nn, UV, nrm)


def gear(B, slot, center, axis, r_root, r_tip, thickness, teeth, tooth_frac=0.50, tooth_slot=None,
         core_sides=28, uv_scale=None, bevel=0.28, phase=0.0):
    """Gear: central disc + `teeth` chamfered tooth blocks. (axis may be rotated)."""
    c = np.asarray(center, float)
    a = np.asarray(axis, float)
    a = a / np.linalg.norm(a)
    # stable perpendicular frame
    ref = V(0.0, 0.0, 1.0) if abs(a[2]) < 0.9 else V(1.0, 0.0, 0.0)
    u = np.cross(a, ref)
    u /= np.linalg.norm(u)
    v = np.cross(a, u)
    ts = tooth_slot or slot
    c0 = c - a * (0.5 * thickness)
    c1 = c + a * (0.5 * thickness)
    kw = dict(sides=core_sides, caps=(True, True), phase=phase)
    if uv_scale is not None:
        kw["uv_scale"] = uv_scale
    cyl(B, slot, c0, c1, r_root + 0.15, r_root + 0.15, **kw)
    pitch = 2.0 * math.pi / teeth
    tooth_w = tooth_frac * pitch * r_root
    for k in range(teeth):
        th = phase + k * pitch
        radial = math.cos(th) * u + math.sin(th) * v
        tang = -math.sin(th) * u + math.cos(th) * v
        r_lo = r_root - 0.35
        r_hi = r_tip
        cc = c + radial * (0.5 * (r_lo + r_hi))
        R = np.stack([radial, tang, a], axis=1)
        obox(B, ts, cc, (r_hi - r_lo, tooth_w, thickness), R, bevel)


# =============================================================================================
# Builder transforms / stats
# =============================================================================================

def bounds(B):
    Ps = [np.concatenate(d["P"]) for d in B.data.values() if d["P"]]
    P = np.concatenate(Ps)
    return P.min(axis=0), P.max(axis=0)


def translate(B, t):
    t = np.asarray(t, float)
    for d in B.data.values():
        d["P"] = [p + t for p in d["P"]]


def center_builder(B):
    """Translate so the bounding-box centre sits at the origin. Returns the applied offset."""
    mn, mx = bounds(B)
    c = 0.5 * (mn + mx)
    translate(B, -c)
    return c


def mirror_x_builder(B):
    nb = Builder(B.name)
    for slot, P, N, UV, T in B.arrays():
        P2 = P.copy()
        P2[:, 0] = -P2[:, 0]
        N2 = N.copy()
        N2[:, 0] = -N2[:, 0]
        T2 = T[:, [0, 2, 1]]
        nb.add(slot, P2, N2, UV, T2)
    return nb


def digest_slots(B):
    return {slot: int(len(np.concatenate(d["T"])) // 3) for slot, d in B.data.items() if d["P"]}


# =============================================================================================
# glTF 2.0 writer (embedded base64 buffer; same space/winding convention as Stage 5)
# =============================================================================================

COMP_FLOAT, COMP_USHORT, COMP_UINT = 5126, 5123, 5125
TARGET_ARRAY, TARGET_ELEMENT = 34962, 34963


def build_gltf(asset_name, slots_arrays, extras=None, previews=None, emissives=None):
    pv = GLTF_PREVIEW if previews is None else previews
    em = COMP_SLOT_EMISSIVE if emissives is None else emissives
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
            col, met, rough = pv.get(slot, ((0.6, 0.6, 0.6), 0.0, 0.6))
            mat = {"name": slot, "doubleSided": False,
                   "pbrMetallicRoughness": {"baseColorFactor": [float(col[0]), float(col[1]), float(col[2]), 1.0],
                                            "metallicFactor": float(met), "roughnessFactor": float(rough)}}
            if slot in em:
                mat["emissiveFactor"] = [float(x) for x in em[slot]]
            materials.append(mat)
        Pg = np.stack([P[:, 0] * 0.01, P[:, 2] * 0.01, P[:, 1] * 0.01], axis=1).astype("<f4")
        Ng = np.stack([N[:, 0], N[:, 2], N[:, 1]], axis=1).astype(np.float64)
        ln = np.linalg.norm(Ng, axis=1, keepdims=True)
        Ng = (Ng / np.maximum(ln, 1e-12)).astype("<f4")
        UVg = UV.astype("<f4")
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
        "asset": {"version": "2.0", "generator": "ExoWorld stage52 gen_stage52_*.py"},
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
    return gca.validate_gltf(Path(path))
