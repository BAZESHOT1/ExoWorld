#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 2 - procedural fallback vegetation meshes (glTF 2.0).

Generates real-geometry fallback meshes for every vegetation species (6 trees x 3 variants + low
LOD, 4 shrubs x 2 variants + low LOD, 3 grasses x 2 variants + low LOD) and the axe, writes them as
self-contained glTF 2.0 files (embedded base64 buffer) to SourceArt/Vegetation/Generated/ together
with manifest_generated.json, then validates every output file.

Usage (from anywhere):
    python Scripts/vegetation/gen_vegetation_meshes.py
    python Scripts/vegetation/gen_vegetation_meshes.py --out <dir> [--only tree|shrub|grass|axe|all]
    python Scripts/vegetation/gen_vegetation_meshes.py --validate-only

Conventions (see TREES.md for the full contract):
  * glTF coordinates: +Y up, units are METRES (Unreal Interchange imports 1 unit = 100 cm).
    Tree/shrub base at the origin (0, 0, 0), height along +Y.
  * One node, one mesh, 1..2 primitives. Materials: "Bark" + "Foliage" (trees/shrubs),
    "Foliage" (grass), "Handle" + "AxeHead" (axe). Material index == primitive index.
  * Attributes: POSITION, NORMAL, COLOR_0 (RGBA unsigned-short normalized), TEXCOORD_0.
  * Vertex colours (linear RGBA):
      trees/shrubs: R = sway weight (0 at base -> 1 at top / branch tips),
                    G = flutter weight (0 trunk -> ~1 leaves/needles),
                    B = ambient occlusion (0.55..1.0), A = 1.
      grass:        R = height/bend weight (0 root -> 1 tip, drives WPO bend),
                    G = per-blade variation/phase 0.06..0.94 (stratified across blades),
                    B = blade shade/AO + colour variation: darker at root (0.64..0.90) ->
                        brighter at tip (0.86..1.0), A = 1.
      axe:          R = 0, G = 0, B = shading/AO factor (~0.72..1.0), A = 1.
  * UV0: bark = cylindrical (u around, v along); leaves/needles = 0..1 across the card
    (the foliage material samples a full-tile leaf/twig atlas once per polygon); cards = 0..1;
    grass = u across the blade width, v from root (0) to tip (1), remapped into a small opaque,
    grass-coloured patch of the species diffuse texture (GRASS_UV_REGIONS; see manifest).
  * Stage 2.5 revision 3: dense broadleaf crowns with 3D rosette leaf clusters (crossed pairs) and
    outward-blended vertex normals; conifer whorls with paired needle sprays; low-LOD tree crowns
    rebuilt from 3D volumetric foliage puffs (random SO(3) rotation, 6 cards = 12 tris per puff,
    outer-shell bright + interior dark puffs, 1.8-3.4k tris); natural root flare (roots hug the
    ground, <= 0.9 m long, 4-5 per tree); light procedural grass clumps (rev 4 / Stage 3.1 perf:
    40-69 tris + 44-75 verts detailed, 9-11 tris + 15-17 verts low LOD; wider card-like blades).
  * Materials per primitive: trees/shrubs "Bark" + "Foliage"; grass "Foliage";
    axe "Handle" + "AxeHead". Material index == primitive index.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import math
import random
import sys
import time
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_OUT = SCRIPT_DIR.parent.parent / "SourceArt" / "Vegetation" / "Generated"

PI = math.pi
TAU = 2.0 * math.pi
UP = np.array([0.0, 1.0, 0.0])
DOWN = np.array([0.0, -1.0, 0.0])
XAXIS = np.array([1.0, 0.0, 0.0])
ZAXIS = np.array([0.0, 0.0, 1.0])

# glTF component types / targets
COMP_FLOAT = 5126
COMP_USHORT = 5123
COMP_UINT = 5125
TARGET_ARRAY = 34962
TARGET_ELEMENT = 34963


# =============================================================================================
# Math helpers
# =============================================================================================

def clamp(x, lo=0.0, hi=1.0):
    return lo if x < lo else hi if x > hi else x


def lerp(a, b, t):
    return a + (b - a) * t


def vnorm(v):
    v = np.asarray(v, dtype=np.float64)
    n = float(np.linalg.norm(v))
    if n < 1e-12:
        return UP.copy()
    return v / n


def hdir(az):
    return np.array([math.cos(az), 0.0, math.sin(az)])


def rand_unit(rng):
    z = rng.uniform(-1.0, 1.0)
    a = rng.uniform(0.0, TAU)
    r = math.sqrt(max(0.0, 1.0 - z * z))
    return np.array([r * math.cos(a), z, r * math.sin(a)])


def azimuth_of(v):
    return math.atan2(v[2], v[0])


def elevation_of(v):
    return math.asin(clamp(v[1], -1.0, 1.0))


def seed_for(name):
    return int.from_bytes(hashlib.sha256(("ExoWorld.Veg:" + name).encode("ascii")).digest()[:8], "big")


def smooth_normals(P, tris):
    """Area-weighted smooth vertex normals for a triangle soup."""
    P = np.asarray(P, dtype=np.float64)
    tris = np.asarray(tris, dtype=np.int64).reshape(-1, 3)
    N = np.zeros_like(P)
    v0 = P[tris[:, 0]]
    v1 = P[tris[:, 1]]
    v2 = P[tris[:, 2]]
    fn = np.cross(v1 - v0, v2 - v0)
    for k in range(3):
        np.add.at(N, tris[:, k], fn)
    ln = np.linalg.norm(N, axis=1, keepdims=True)
    bad = ln[:, 0] < 1e-14
    N = N / np.maximum(ln, 1e-14)
    if bad.any():
        N[bad] = UP
    return N


# =============================================================================================
# Geometry containers
# =============================================================================================

class Prim:
    """One glTF primitive (one material): accumulates vertex blocks and triangle indices."""

    def __init__(self, name, material=None):
        self.name = name
        self.material = material or name
        self._p = []
        self._n = []
        self._c = []
        self._uv = []
        self._i = []
        self.nv = 0
        self.nt = 0

    def add(self, P, N, C, UV, tris):
        P = np.asarray(P, dtype=np.float64).reshape(-1, 3)
        n = len(P)
        if n == 0:
            return
        N = np.asarray(N, dtype=np.float64).reshape(-1, 3)
        if len(N) == 1 and n != 1:
            N = np.repeat(N, n, axis=0)
        C = np.asarray(C, dtype=np.float64).reshape(-1, 4)
        if len(C) == 1 and n != 1:
            C = np.repeat(C, n, axis=0)
        UV = np.asarray(UV, dtype=np.float64).reshape(-1, 2)
        if len(UV) == 1 and n != 1:
            UV = np.repeat(UV, n, axis=0)
        assert len(N) == n and len(C) == n and len(UV) == n, f"{self.name}: attribute count mismatch"
        T = np.asarray(tris, dtype=np.int64).reshape(-1, 3)
        self._p.append(P.astype(np.float32))
        self._n.append(N.astype(np.float32))
        self._c.append(np.clip(C, 0.0, 1.0).astype(np.float32))
        self._uv.append(UV.astype(np.float32))
        self._i.append((T + self.nv).reshape(-1))
        self.nv += n
        self.nt += len(T)

    def arrays(self):
        if not self._p:
            z = np.zeros((0, 3), dtype=np.float32)
            return z, z, np.zeros((0, 4), dtype=np.float32), np.zeros((0, 2), dtype=np.float32), np.zeros((0,), dtype=np.int64)
        return (
            np.concatenate(self._p).astype(np.float64),
            np.concatenate(self._n).astype(np.float64),
            np.concatenate(self._c).astype(np.float64),
            np.concatenate(self._uv).astype(np.float64),
            np.concatenate(self._i).astype(np.int64),
        )

    def scale(self, s):
        self._p = [p * np.float32(s) for p in self._p]


class Batch:
    """Batches many tiny pieces (leaves, needles, cards) into one Prim.add call."""

    def __init__(self, prim):
        self.prim = prim
        self.reset()

    def reset(self):
        self.P = []
        self.N = []
        self.C = []
        self.UV = []
        self.T = []
        self.n = 0

    def add(self, P, N, C, UV, tris):
        P = np.asarray(P, dtype=np.float64).reshape(-1, 3)
        n = len(P)
        N = np.asarray(N, dtype=np.float64).reshape(-1, 3)
        if len(N) == 1 and n != 1:
            N = np.repeat(N, n, axis=0)
        C = np.asarray(C, dtype=np.float64).reshape(-1, 4)
        if len(C) == 1 and n != 1:
            C = np.repeat(C, n, axis=0)
        UV = np.asarray(UV, dtype=np.float64).reshape(-1, 2)
        if len(UV) == 1 and n != 1:
            UV = np.repeat(UV, n, axis=0)
        self.P.append(P)
        self.N.append(N)
        self.C.append(C)
        self.UV.append(UV)
        self.T.append(np.asarray(tris, dtype=np.int64).reshape(-1, 3) + self.n)
        self.n += n

    def flush(self):
        if self.n == 0:
            return
        self.prim.add(
            np.concatenate(self.P),
            np.concatenate(self.N),
            np.concatenate(self.C),
            np.concatenate(self.UV),
            np.concatenate(self.T),
        )
        self.reset()


def asset_height(prims):
    ys = []
    for pr in prims:
        P = pr.arrays()[0]
        if len(P):
            ys.append((float(P[:, 1].min()), float(P[:, 1].max())))
    return min(a for a, _ in ys), max(b for _, b in ys)


def scale_asset_to_height(prims, target_h):
    """Uniformly scales all primitives so the highest vertex sits at target_h (base stays at y=0)."""
    _, ymax = asset_height(prims)
    if ymax <= 1e-9:
        return 1.0
    s = target_h / ymax
    for pr in prims:
        pr.scale(s)
    return s


# =============================================================================================
# Tubes (trunks, branches, stems)
# =============================================================================================

def transport_frames(pts):
    """Parallel-transport frames along a polyline: returns tangents, n1, n2 (right-handed n1 x n2 = t)."""
    pts = np.asarray(pts, dtype=np.float64)
    n = len(pts)
    tang = np.empty_like(pts)
    tang[1:-1] = pts[2:] - pts[:-2]
    tang[0] = pts[1] - pts[0]
    tang[-1] = pts[-1] - pts[-2]
    for i in range(n):
        tang[i] = vnorm(tang[i])
    n1 = np.empty_like(pts)
    n2 = np.empty_like(pts)
    t0 = tang[0]
    ref = XAXIS if abs(t0[0]) < 0.8 else ZAXIS
    a = vnorm(np.cross(t0, ref))
    n1[0] = a
    n2[0] = np.cross(t0, a)
    for i in range(1, n):
        t = tang[i]
        a = n1[i - 1] - t * float(np.dot(n1[i - 1], t))
        ln = float(np.linalg.norm(a))
        if ln < 1e-6:
            ref = XAXIS if abs(t[0]) < 0.8 else ZAXIS
            a = np.cross(t, ref)
        a = vnorm(a)
        n1[i] = a
        n2[i] = np.cross(t, a)
    return tang, n1, n2


def add_tube(prim, pts, radii, sides, col_fn, radial_fn=None, noise=0.0, noise_seed=0.0, phase=0.0,
             cap_end=False, cap_start=False, aspect=1.0, aspect_n1=1.0):
    """Adds a generalized cylinder along the polyline pts with per-ring radii.

    col_fn(s) -> (r, g, b) or (r, g, b, a), s = ring fraction 0..1 along the tube.
    radial_fn(s, theta) -> radius multiplier (root flare, lobes).
    """
    pts = np.asarray(pts, dtype=np.float64)
    radii = np.asarray(radii, dtype=np.float64)
    n = len(pts)
    assert len(radii) == n and n >= 2
    tang, n1, n2 = transport_frames(pts)
    seg = np.linalg.norm(np.diff(pts, axis=0), axis=1)
    cum = np.concatenate(([0.0], np.cumsum(seg)))
    tot = max(float(cum[-1]), 1e-9)
    ang = np.arange(sides) * (TAU / sides) + phase
    extra = (1 if cap_end else 0) + (1 if cap_start else 0)
    nv = n * sides + extra
    P = np.empty((nv, 3))
    N = np.empty((nv, 3))
    C = np.empty((nv, 4))
    UV = np.empty((nv, 2))

    def eval_col(s):
        c = col_fn(s) if callable(col_fn) else col_fn
        return (clamp(c[0]), clamp(c[1]), clamp(c[2]), 1.0)

    for i in range(n):
        s = i / (n - 1)
        col = eval_col(s)
        r = float(radii[i])
        for j in range(sides):
            th = float(ang[j])
            rr = r
            if radial_fn is not None:
                rr *= radial_fn(s, th)
            if noise:
                rr *= 1.0 + noise * (0.6 * math.sin(3.0 * th + 1.7 * noise_seed + 9.0 * s)
                                     + 0.4 * math.sin(5.0 * th - 2.3 * noise_seed + 15.0 * s))
            k = i * sides + j
            cx, sx = math.cos(th), math.sin(th)
            P[k] = pts[i] + n1[i] * (cx * aspect_n1 * rr) + n2[i] * (sx * aspect * rr)
            if aspect_n1 == 1.0 and aspect == 1.0:
                N[k] = vnorm(n1[i] * cx + n2[i] * sx + tang[i] * (-0.05))
            else:
                N[k] = vnorm(n1[i] * (cx / aspect_n1) + n2[i] * (sx / aspect))
            C[k] = col
            UV[k] = (j / sides, float(cum[i] / tot))

    tris = []
    for i in range(n - 1):
        for j in range(sides):
            a = i * sides + j
            b = i * sides + (j + 1) % sides
            c = a + sides
            d = b + sides
            # outward CCW winding (ring runs CCW around +tangent)
            tris.append((a, b, c))
            tris.append((b, d, c))
    nxt = n * sides
    if cap_end:
        col = eval_col(1.0)
        P[nxt] = pts[-1]
        N[nxt] = tang[-1]
        C[nxt] = col
        UV[nxt] = (0.5, 1.0)
        base = (n - 1) * sides
        for j in range(sides):
            tris.append((base + j, base + (j + 1) % sides, nxt))
        nxt += 1
    if cap_start:
        col = eval_col(0.0)
        P[nxt] = pts[0]
        N[nxt] = -tang[0]
        C[nxt] = col
        UV[nxt] = (0.5, 0.0)
        for j in range(sides):
            tris.append(((j + 1) % sides, j, nxt))
        nxt += 1
    prim.add(P, N, C, UV, tris)


def walk_branch(p0, az, elev0_deg, elev1_deg, length, nseg, az_curve_deg=0.0, wobble=0.0, rng=None):
    """Integrates a branch polyline: azimuth may curve, elevation eases from elev0 to elev1."""
    pts = np.empty((nseg + 1, 3))
    pts[0] = p0
    e0 = math.radians(elev0_deg)
    e1 = math.radians(elev1_deg)
    ac = math.radians(az_curve_deg)
    for i in range(nseg):
        s = (i + 0.5) / nseg
        e = e0 + (e1 - e0) * s
        a = az + ac * s + (rng.uniform(-wobble, wobble) if (rng is not None and wobble) else 0.0)
        ce = math.cos(e)
        d = np.array([ce * math.cos(a), math.sin(e), ce * math.sin(a)])
        pts[i + 1] = pts[i] + d * (length / nseg)
    return pts


def polyline_point(pts, t):
    """Arc-length parameterized point + unit tangent at fraction t in [0, 1]."""
    pts = np.asarray(pts, dtype=np.float64)
    seg = np.linalg.norm(np.diff(pts, axis=0), axis=1)
    cum = np.concatenate(([0.0], np.cumsum(seg)))
    tot = max(float(cum[-1]), 1e-9)
    target = clamp(t) * tot
    idx = int(np.searchsorted(cum, target, side="right") - 1)
    idx = max(0, min(idx, len(pts) - 2))
    sl = max(float(seg[idx]), 1e-9)
    f = clamp((target - cum[idx]) / sl)
    p = pts[idx] + (pts[idx + 1] - pts[idx]) * f
    return p, vnorm(pts[idx + 1] - pts[idx])


def taper_radii(r0, r1, nseg, power=0.85, extra_last=0.0):
    out = []
    for k in range(nseg + 1):
        s = k / nseg
        r = r1 + (r0 - r1) * ((1.0 - s) ** power)
        if k == nseg:
            r = max(r, extra_last)
        out.append(r)
    return np.array(out)


# =============================================================================================
# Trunk + roots
# =============================================================================================

class Trunk:
    """Curved, tapered, buttressed trunk. t is the height fraction y/H (0 at ground, 1 at H)."""

    def __init__(self, H, r0, top_r, taper_exp, leader_t, rng, lean=0.02, bend=0.012, flare=0.20,
                 lobes=6, root_h=1.0, lobe_amp=0.35):
        self.H = H
        self.r0 = r0
        self.top_r = top_r
        self.taper_exp = taper_exp
        self.leader_t = leader_t
        self.flare = flare
        self.lobes = int(lobes)
        self.root_h = root_h
        self.lobe_amp = lobe_amp
        self.lean_x = rng.uniform(-lean, lean)
        self.lean_z = rng.uniform(-lean, lean)
        self.bend1 = rng.uniform(0.5, 1.0) * bend * rng.choice((-1.0, 1.0))
        self.bend2 = rng.uniform(0.5, 1.0) * bend * rng.choice((-1.0, 1.0))
        self.freq1 = rng.uniform(0.75, 1.5)
        self.freq2 = rng.uniform(0.75, 1.5)
        self.ph1 = rng.uniform(0.0, TAU)
        self.ph2 = rng.uniform(0.0, TAU)
        self.lobe_phase = rng.uniform(0.0, TAU)
        self.bulge_ph = rng.uniform(0.0, TAU)
        self.noise_seed = rng.uniform(0.0, 100.0)

    def center(self, t):
        t = max(0.0, min(1.0, t))
        H = self.H
        x = H * (self.lean_x * t + self.bend1 * (t ** 1.7) * math.sin(TAU * self.freq1 * t + self.ph1))
        z = H * (self.lean_z * t + self.bend2 * (t ** 1.7) * math.sin(TAU * self.freq2 * t + self.ph2))
        return np.array([x, H * t, z])

    def radius(self, t):
        u = max(0.0, min(1.0, t / self.leader_t))
        r = self.top_r + (self.r0 - self.top_r) * ((1.0 - u) ** self.taper_exp)
        r *= 1.0 + 0.035 * math.sin(6.0 * t + self.bulge_ph) + 0.02 * math.sin(13.0 * t + 2.0 * self.bulge_ph)
        return r

    def sway(self, t):
        return clamp(t / self.leader_t) ** 1.15

    def ao(self, t):
        return min(1.0, 0.62 + 0.28 * clamp(t / 0.28))

    def radial_fn(self, t, th):
        # Gentle buttress flare confined to the lowest ~root_h metres of the trunk (u^2 profile) plus
        # shallow root flutes (lobe_amp * flare). Above root_h the trunk is a clean, smooth tube.
        y = t * self.H
        u = max(0.0, 1.0 - y / self.root_h)
        if u <= 0.0:
            return 1.0
        base = 1.0 + self.flare * (u ** 2.0)
        lobe = (self.flare * self.lobe_amp * (u ** 1.5)
                * (max(0.0, math.cos(self.lobes * th + self.lobe_phase)) ** 1.5))
        return base + lobe

    def emit(self, prim, sides, nseg, cap_end=False, noise=0.035):
        ts = [((i / nseg) ** 1.35) * self.leader_t for i in range(nseg + 1)]
        pts = np.array([self.center(t) for t in ts])
        radii = np.array([self.radius(t) for t in ts])

        def col_fn(s):
            t = (max(0.0, s) ** 1.35) * self.leader_t
            return (self.sway(t), 0.0, self.ao(t), 1.0)

        def rf(s, th):
            return self.radial_fn(s * self.leader_t, th)

        add_tube(prim, pts, radii, sides, col_fn, radial_fn=rf, noise=noise, noise_seed=self.noise_seed,
                 phase=self.lobe_phase * 0.37, cap_end=cap_end)


def add_roots(bark, trunk, rng, n_roots, length, sides=5, nseg=4, r_scale=0.42):
    """Low, ground-hugging surface roots that grow out of the trunk flare (Stage 2.5).

    * 4-5 shorter roots (length ~0.45-0.85 m), root tube start radius <= 0.42 * trunk.r0 (capped at
      0.16 m), tapering quickly to a buried tip - no more thick tentacles.
    * Each root starts embedded in the flare, arcs down to ground level and runs along the ground.
    * The tube centre always stays above its own radius (y >= r + 0.011) so the root never dips more
      than a few mm below Y=0 and the base stays clean for chop / fall gameplay (the validator's
      sway-at-base mask also stays 0 only at the trunk ring / root start).
    """
    H = trunk.H
    root_phase = rng.uniform(0.0, TAU)
    for k in range(n_roots):
        az = root_phase + k * (TAU / n_roots) + rng.uniform(-0.26, 0.26) * (TAU / n_roots)
        L = length * rng.uniform(0.84, 1.16)
        r_root = min(0.16, trunk.r0 * r_scale) * rng.uniform(0.86, 1.10)
        radii = np.array([r_root * ((1.0 - i / nseg) ** 1.45) + 0.013 for i in range(nseg + 1)])
        y0 = radii[0] * 1.04 + rng.uniform(0.03, 0.07)
        t0 = y0 / H
        c0 = trunk.center(t0)
        r_flare = trunk.radius(t0) * (1.0 + trunk.flare * (max(0.0, 1.0 - y0 / trunk.root_h) ** 2.0))
        rad0 = max(0.035, r_flare * 0.60)  # start inside the flare so the root grows out of the buttress
        drift = rng.uniform(-0.30, 0.30)
        pts = np.empty((nseg + 1, 3))
        pts[0] = np.array([c0[0] + math.cos(az) * rad0, y0, c0[2] + math.sin(az) * rad0])
        for i in range(1, nseg + 1):
            s = i / nseg
            rad = rad0 + L * (s ** 0.90)
            a = az + drift * s * s
            # ride just above the ground: clearance shrinks toward a slightly buried tip
            y = radii[i] + 0.011 + 0.024 * (1.0 - s)
            pts[i] = np.array([c0[0] + math.cos(a) * rad, y, c0[2] + math.sin(a) * rad])
        sw0 = trunk.sway(t0)

        def col_fn(s, sw=sw0):
            return (sw * 0.55 * s, 0.0, clamp(0.60 + 0.05 * s, 0.55, 1.0), 1.0)

        add_tube(bark, pts, radii, sides, col_fn, noise=0.07, noise_seed=rng.uniform(0, 40), cap_end=True)


def trunk_radius_metrics(trunk, scale, heights_m=(1.0, 1.2, 1.4, 1.6, 1.7)):
    """Visual trunk radius (cm) at chop heights (100..170 cm above ground) after asset scaling.

    Note: the Bark mesh trunk above the low root flare (root_h = 0.70..1.00 m) is a clean tapered
    tube, so a notch cut at these heights sits on a smooth, closed surface.
    """
    out = {}
    for y in heights_m:
        t = min(trunk.leader_t, (y / max(scale, 1e-6)) / trunk.H)
        r = scale * trunk.radius(t)
        out[f"trunk_r_cm_{int(round(y * 100))}"] = round(100.0 * r, 1)
    return out


def branch_col_fn(sway0, ao0, flutter0=0.02, flutter1=0.36, sway1=1.0, ao1=0.95, power=0.85):
    def fn(s):
        s = clamp(s)
        sw = clamp(sway0 + (sway1 - sway0) * (s ** power))
        fl = flutter0 + (flutter1 - flutter0) * s
        ao = clamp(ao0 + (ao1 - ao0) * (s ** 0.8), 0.55, 1.0)
        return (sw, fl, ao, 1.0)
    return fn


# =============================================================================================
# Foliage pieces: leaves, needles, cards
# =============================================================================================

_LEAF_UV = np.array([(0.5, 0.0), (0.0, 0.42), (0.5, 1.0), (1.0, 0.42)])
_LEAF_TRIS = np.array([(0, 1, 2), (0, 2, 3)])
_CARD_UV = np.array([(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)])
_CARD_TRIS = np.array([(0, 1, 2), (0, 2, 3)])


def rotate_about_axis(v, axis, ang):
    """Rodrigues rotation of vector v around `axis` by `ang` radians."""
    k = vnorm(axis)
    c, s = math.cos(ang), math.sin(ang)
    return v * c + np.cross(k, v) * s + k * float(np.dot(k, v)) * (1.0 - c)


def scatter_leaves(prim, anchors, target, leaf_len, leaf_w, rng, cluster_r=0.07, curl=0.10, min_y=None,
                   out_bias=0.42, rand_bias=1.0, rosette_frac=0.0, crown_center=None, normal_out=0.0):
    """Adds `target` diamond leaf quads (4 verts, 2 tris each) clustered around anchors.

    anchor = (pos, axis_dir, sway, ao, outward, flutter). min_y keeps leaves from dipping underground.
    out_bias / rand_bias steer how strongly leaves point outward / randomly.
    rosette_frac (rev 3): fraction of the leaf quads that are emitted as 3D rosettes: two quads
      sharing a rosette site, the second rolled 55-95 deg around the leaf axis (crossed pair) and
      tilted outward, so adjacent cards are never coplanar. Same quad count -> same triangle budget.
    normal_out (rev 3): 0 keeps flat card normals (shrubs); >0 blends each vertex normal toward the
      crown-outward direction (from crown_center, or the anchor's outward vector) for volumetric
      sunlight response and softer shading.
    Returns (quads_made, rosettes_made).
    """
    if target <= 0 or not anchors:
        return 0, 0
    n = len(anchors)
    base = target // n
    rem = target - base * n
    counts = [base] * n
    for idx in rng.sample(range(n), rem):
        counts[idx] += 1
    b = Batch(prim)
    made = 0
    rosettes = 0
    cc = None if crown_center is None else np.asarray(crown_center, dtype=np.float64)

    def emit_quad(basep, d, nrm, L, W, sway, flut, ao, out):
        side = np.cross(nrm, d)
        P = np.array([
            basep,
            basep + d * (0.42 * L) - side * (0.5 * W),
            basep + d * L + nrm * (curl * L),
            basep + d * (0.42 * L) + side * (0.5 * W),
        ])
        if min_y is not None:
            P[:, 1] = np.maximum(P[:, 1], min_y)
        c0 = (clamp(sway + 0.05), clamp(flut + rng.uniform(-0.08, 0.03)),
              clamp(ao + rng.uniform(-0.04, 0.04), 0.55, 1.0), 1.0)
        c1 = (clamp(c0[0] + 0.04), c0[1], c0[2], 1.0)
        if normal_out > 0.0:
            if cc is not None:
                ov = basep - cc
                ov = np.array([ov[0], ov[1] * 0.88, ov[2]])
                ov = vnorm(ov + UP * 0.04 * float(np.linalg.norm(ov) + 1e-6))
            else:
                ov = vnorm(out)
            w = normal_out
            n_mid = vnorm(nrm * (1.0 - w) + ov * w + UP * 0.10)
            n_tip = vnorm(nrm * (1.0 - w) + ov * w + UP * 0.16 + d * 0.10)
            Nn = np.array([n_mid, n_mid, n_tip, n_mid])
        else:
            Nn = np.array([nrm, nrm, vnorm(nrm + d * 0.12), nrm])
        Cc = np.array([c0, c0, c1, c0])
        b.add(P, Nn, Cc, _LEAF_UV, _LEAF_TRIS)

    for (p, axis, sway, ao, out, flut), cnt in zip(anchors, counts):
        left = cnt
        while left > 0 and made < target:
            pair = (left >= 2 and rosette_frac > 0.0 and (made + 2 <= target)
                    and rng.random() < rosette_frac)
            off = rand_unit(rng) * (cluster_r * (rng.random() ** 0.6) * 0.9)
            off[1] *= 0.85
            basep = p + off + out * (cluster_r * 0.22 * rng.random())
            d = vnorm(axis * 0.32 + out * out_bias + rand_unit(rng) * rand_bias + UP * 0.42)
            nrm = np.cross(d, rand_unit(rng))
            if np.linalg.norm(nrm) < 1e-3:
                nrm = np.cross(d, UP)
                if np.linalg.norm(nrm) < 1e-3:
                    nrm = np.cross(d, XAXIS)
            nrm = vnorm(nrm)
            if nrm[1] < 0.0:
                nrm = -nrm
            nrm = vnorm(nrm + UP * 0.45 + out * 0.15)
            nrm = vnorm(nrm - d * float(np.dot(nrm, d)))
            if float(np.linalg.norm(nrm)) < 0.5:
                nrm = vnorm(np.cross(d, XAXIS))
            L = leaf_len * rng.uniform(0.78, 1.18)
            W = leaf_w * rng.uniform(0.78, 1.15)
            emit_quad(basep, d, nrm, L, W, sway, flut, ao, out)
            if pair:
                # second quad of the rosette: rolled 55-95 deg around the leaf axis (crossed pair),
                # re-aimed slightly outward/up so no two adjacent cards are coplanar
                roll = rng.choice((-1.0, 1.0)) * rng.uniform(0.95, 1.68)
                side1 = np.cross(nrm, d)
                side2 = side1 * math.cos(roll) + nrm * math.sin(roll)
                d2 = vnorm(d + out * rng.uniform(0.10, 0.30) + UP * rng.uniform(0.05, 0.22)
                           + rand_unit(rng) * 0.18)
                side2 = vnorm(side2 - d2 * float(np.dot(side2, d2)))
                nrm2 = vnorm(np.cross(d2, side2))
                if float(np.dot(nrm2, nrm)) < 0.0:
                    nrm2 = -nrm2
                L2 = L * rng.uniform(0.82, 0.98)
                W2 = W * rng.uniform(0.80, 0.96)
                emit_quad(basep + out * (0.05 * L), d2, nrm2, L2, W2, sway, flut, ao, out)
                made += 2
                left -= 2
                rosettes += 1
            else:
                made += 1
                left -= 1
    b.flush()
    return made, rosettes


def add_card_quad(batch, c, u, v, sway_lo, sway_hi, ao_lo, ao_hi, flutter=1.0, normal_hint=None):
    """One foliage card quad centred at c with half-extent vectors u (width) and v (up)."""
    P = np.array([c - u - v, c + u - v, c + u + v, c - u + v])
    fn = vnorm(np.cross(u, v))
    if normal_hint is not None:
        nh = vnorm(normal_hint)
        if float(np.dot(fn, nh)) < 0.0:
            fn = -fn
        nrm = vnorm(fn * 0.55 + nh * 0.45)
    else:
        if fn[1] < 0.0:
            fn = -fn
        nrm = vnorm(fn + UP * 0.25)
    C = np.array([
        (sway_lo, flutter, ao_lo, 1.0),
        (sway_lo, flutter, ao_lo, 1.0),
        (sway_hi, flutter, ao_hi, 1.0),
        (sway_hi, flutter, ao_hi, 1.0),
    ])
    batch.add(P, nrm, C, _CARD_UV, _CARD_TRIS)


def add_card_cluster(fol, center, size, rng, sway, ao_base, flutter=1.0, upright=1.0, tilt=0.22, cards=3):
    """Low-LOD foliage cluster: crossed coarse quads (2 vertical-ish + 1 horizontal-ish, plus optional
    extra tilted/horizontal cards when cards > 3 for tree low LOD)."""
    b = Batch(fol)
    yaw = rng.uniform(0.0, TAU)
    sway_lo = clamp(sway * 0.84)
    sway_hi = clamp(sway)
    ao_lo = clamp(ao_base * 0.86, 0.55, 1.0)
    ao_hi = clamp(ao_base + 0.12, 0.55, 1.0)
    c = np.asarray(center, dtype=np.float64)
    # two crossed vertical cards (tilted outward/up randomly)
    for k in range(2):
        a = yaw + k * (PI / 2.0) + rng.uniform(-0.18, 0.18)
        width_dir = np.array([math.cos(a), 0.0, math.sin(a)])
        t2 = rng.uniform(-tilt, tilt)
        up_dir = vnorm(UP + width_dir * t2)
        u = width_dir * (size * 0.42)
        v = up_dir * (size * 0.60 * upright)
        add_card_quad(b, c + up_dir * (size * 0.04), u, v, sway_lo, sway_hi, ao_lo, ao_hi, flutter,
                      normal_hint=width_dir)
    # one roughly horizontal card
    a = yaw + rng.uniform(0.4, 1.1)
    width_dir = np.array([math.cos(a), 0.0, math.sin(a)])
    depth_dir = np.array([-math.sin(a), 0.0, math.cos(a)])
    depth_dir = vnorm(depth_dir + UP * rng.uniform(-0.18, 0.18))
    u = width_dir * (size * 0.44)
    v = depth_dir * (size * 0.46)
    add_card_quad(b, c + UP * (size * rng.uniform(-0.08, 0.10)), u, v, sway_lo, sway_hi, ao_lo, ao_hi, flutter,
                  normal_hint=UP)
    # extra cards (4th: opposite-tilt horizontal, 5th: steep diagonal, 6th: second steep diagonal)
    for extra in range(max(0, cards - 3)):
        a = yaw + 0.85 + extra * 1.07 + rng.uniform(-0.22, 0.22)
        wdir = np.array([math.cos(a), 0.0, math.sin(a)])
        if extra % 2 == 0:
            ddir = np.array([-math.sin(a), 0.0, math.cos(a)])
            ddir = vnorm(ddir + UP * rng.uniform(-0.46, 0.46))
            u = wdir * (size * 0.44)
            v = ddir * (size * 0.46)
            add_card_quad(b, c + UP * (size * rng.uniform(-0.10, 0.12)), u, v, sway_lo, sway_hi, ao_lo, ao_hi,
                          flutter, normal_hint=UP)
        else:
            sgn = 1.0 if (extra // 2) % 2 == 0 else -1.0
            up_dir = vnorm(UP + wdir * (sgn * rng.uniform(0.42, 0.78)))
            u = wdir * (size * 0.40)
            v = up_dir * (size * 0.56 * upright)
            add_card_quad(b, c + up_dir * (size * 0.03), u, v, sway_lo, sway_hi, ao_lo, ao_hi, flutter,
                          normal_hint=wdir)
    b.flush()


def _random_rotation(rng):
    """Uniform random 3D rotation matrix (yaw, pitch, roll - Haar measure) so volumetric puffs have
    no upright/vertical bias: every puff is a randomly oriented 3D star of cards."""
    yaw = rng.uniform(0.0, TAU)
    z = rng.uniform(-1.0, 1.0)
    pitch = math.asin(clamp(z, -1.0, 1.0))
    roll = rng.uniform(0.0, TAU)
    cy, sy = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    cr, sr = math.cos(roll), math.sin(roll)
    Ry = np.array([[cy, 0.0, sy], [0.0, 1.0, 0.0], [-sy, 0.0, cy]])
    Rx = np.array([[1.0, 0.0, 0.0], [0.0, cp, -sp], [0.0, sp, cp]])
    Rz = np.array([[cr, -sr, 0.0], [sr, cr, 0.0], [0.0, 0.0, 1.0]])
    return Rz @ Rx @ Ry


def add_volume_puff(fol, center, size, rng, sway, ao_base, crown_center, flutter=1.0, cards=6,
                    normal_out=0.68, normal_crown=0.32):
    """Low-LOD volumetric foliage puff (rev 3): a randomly rotated 3D 'star' of cards on 3 orthogonal
    planes (XY, YZ, XZ of the rotated frame) plus 3 diagonal planes (cube body diagonals) = 6 cards
    = 12 tris. Plane normals are spread isotropically, so from ANY view direction several
    non-coplanar cards are visible - the puff reads as a rounded foliage volume, never a flat sheet.

    Vertex normals = 68% puff-outward + 32% crown-outward (+ small up bias): soft volumetric
    lighting (each puff shades like a foliage sphere). Vertex colours: R sway grows toward the top
    of the puff, G flutter (~1), B AO (per-puff ao_base, darker puffs inside/lower), A = 1.
    """
    R = _random_rotation(rng)
    ex, ey, ez = R[:, 0], R[:, 1], R[:, 2]
    planes = [(ex, ey), (ey, ez), (ex, ez)]
    if cards > 3:
        diag = [vnorm(ex + ey + ez), vnorm(-ex + ey + ez), vnorm(ex - ey + ez), vnorm(-ex - ey + ez)]
        for nrm_d in diag[:max(0, cards - 3)]:
            ref = ex if abs(float(np.dot(nrm_d, ex))) < 0.8 else ey
            a = vnorm(np.cross(nrm_d, ref))
            ad = vnorm(np.cross(nrm_d, a))
            planes.append((a, ad))
    c = np.asarray(center, dtype=np.float64)
    cc = np.asarray(crown_center, dtype=np.float64)
    b = Batch(fol)
    for (a_dir, b_dir) in planes:
        u = a_dir * (size * 0.5 * rng.uniform(0.94, 1.06))
        v = b_dir * (size * 0.5 * rng.uniform(0.94, 1.06))
        P = np.array([c - u - v, c + u - v, c + u + v, c - u + v])
        N = np.empty((4, 3))
        C = np.empty((4, 4))
        for k in range(4):
            dp = P[k] - c
            dn = float(np.linalg.norm(dp))
            n_puff = dp / dn if dn > 1e-9 else UP
            nc = P[k] - cc
            nc[1] *= 0.85
            n_crown = vnorm(nc) if float(np.linalg.norm(nc)) > 1e-6 else UP
            N[k] = vnorm(n_puff * normal_out + n_crown * normal_crown + UP * 0.08)
            t_up = clamp(0.5 + 0.5 * float(np.dot(dp, UP)) / max(0.42 * size, 1e-6))
            sw = clamp(sway * (0.84 + 0.16 * t_up) + 0.035 * t_up)
            ao_v = clamp(ao_base * (0.90 + 0.13 * t_up) + rng.uniform(-0.015, 0.015), 0.55, 0.99)
            C[k] = (sw, clamp(flutter + rng.uniform(-0.03, 0.03)), ao_v, 1.0)
        b.add(P, N, C, _CARD_UV, _CARD_TRIS)
    b.flush()


# =============================================================================================
# Tree specifications
# =============================================================================================

TREE_SPECIES = {
    "spruce": {"kind": "tree", "height_cm": (1700, 3200), "radius_cm": (30, 55), "variants": 3},
    "fir": {"kind": "tree", "height_cm": (1200, 2300), "radius_cm": (26, 46), "variants": 3},
    "pine": {"kind": "tree", "height_cm": (1300, 2600), "radius_cm": (28, 50), "variants": 3},
    "birch": {"kind": "tree", "height_cm": (900, 1600), "radius_cm": (16, 28), "variants": 3},
    "oak": {"kind": "tree", "height_cm": (1100, 1900), "radius_cm": (40, 75), "variants": 3},
    "beech": {"kind": "tree", "height_cm": (1200, 2100), "radius_cm": (30, 55), "variants": 3},
    "shrub_low": {"kind": "shrub", "height_cm": (45, 90), "radius_cm": (45, 75), "variants": 2},
    "shrub_thicket": {"kind": "shrub", "height_cm": (80, 140), "radius_cm": (70, 110), "variants": 2},
    "shrub_tall": {"kind": "shrub", "height_cm": (140, 220), "radius_cm": (55, 90), "variants": 2},
    "shrub_broad": {"kind": "shrub", "height_cm": (90, 160), "radius_cm": (90, 130), "variants": 2},
    "grass_meadow": {"kind": "grass", "height_cm": (25, 55), "radius_cm": (20, 35), "variants": 2},
    "grass_tall": {"kind": "grass", "height_cm": (60, 120), "radius_cm": (22, 35), "variants": 2},
    "grass_dry": {"kind": "grass", "height_cm": (30, 70), "radius_cm": (20, 35), "variants": 2},
}

# Asset triangle budgets (triangles, all primitives). Rev 3 trees: lush detailed crowns up to ~26k tris
# (3D rosette leaf clusters + outward-blended normals), low-LOD crowns built from 3D volumetric
# foliage puffs (1.8-3.4k tris). Rev 4 grass: much lighter vertex-shader load (detailed 25-90 tris
# / <= 80 verts, low LOD 6-20 tris / <= 18 verts).
BUDGETS = {
    "tree_detailed": (8000, 26500),
    "tree_lod": (1800, 3400),
    "shrub_detailed": (900, 6500),
    "shrub_lod": (80, 360),
    "grass_detailed": (25, 90),
    "grass_lod": (6, 20),
    "axe": (200, 600),
}
# Maximum total vertex count per grass asset (vertex-shader load): detailed <= 80, low LOD <= 18.
VERT_BUDGETS = {
    "grass_detailed": 80,
    "grass_lod": 18,
}

# Broadleaf crowns: primaries attach between crown_base and leader_t; env() gives the crown outline.
BROADLEAF = {
    "oak": dict(
        heights=(14.6, 16.2, 13.2), r0=0.48, top_r=0.030, taper=1.05, leader_t=0.72, trunk_sides=10,
        trunk_segs=16, flare=0.20, lobes=7, root_h=1.0, root_len=0.82, n_roots=5, root_sides=5, root_segs=4,
        lean=0.025, bend=0.015,
        crown_base=0.30, rc=0.44, env_center=0.55, env_half=0.41, n_prim=8, prim_sides=7, prim_segs=8,
        prim_r=(0.40, 0.54), elev0=(6.0, 34.0), elev_up=(20.0, 32.0), sec_per=5, sec_sides=5, sec_segs=5,
        sec_len=(0.36, 0.56), twigs_per=4, twig_sides=3, twig_segs=2, twig_len=(0.50, 0.85),
        twiglets=(2, 2), twiglet_len=(0.45, 0.72),
        # leaf cards: each diamond samples the full T_Leaf_Oak atlas once (~45% opaque leaf pixels);
        # 40% of the leaf quads are paired into crossed 3D rosettes (2 quads on different planes),
        # cards slightly smaller than rev 2 (0.82 m) with outward-blended normals -> volumetric crown
        leaves=(5200, 6500, 4400), leaf_len=0.820, leaf_w=0.540, cluster_r=0.340, env_anchors=(440, 540, 380),
        rosette=0.40,
    ),
    "beech": dict(
        heights=(16.4, 18.2, 14.8), r0=0.38, top_r=0.025, taper=1.05, leader_t=0.88, trunk_sides=9,
        trunk_segs=16, flare=0.18, lobes=6, root_h=0.95, root_len=0.72, n_roots=5, root_sides=5, root_segs=4,
        lean=0.015, bend=0.010,
        crown_base=0.35, rc=0.275, env_center=0.60, env_half=0.42, n_prim=9, prim_sides=7, prim_segs=8,
        prim_r=(0.34, 0.46), elev0=(32.0, 50.0), elev_up=(16.0, 26.0), sec_per=5, sec_sides=5, sec_segs=5,
        sec_len=(0.32, 0.52), twigs_per=4, twig_sides=3, twig_segs=2, twig_len=(0.52, 0.88),
        twiglets=(2, 2), twiglet_len=(0.45, 0.72),
        leaves=(5000, 6200, 4300), leaf_len=0.710, leaf_w=0.450, cluster_r=0.300, env_anchors=(440, 540, 380),
        rosette=0.40,
    ),
    "birch": dict(
        heights=(12.2, 13.6, 11.0), r0=0.165, top_r=0.015, taper=1.05, leader_t=0.93, trunk_sides=8,
        trunk_segs=15, flare=0.14, lobes=5, root_h=0.70, root_len=0.50, n_roots=4, root_sides=5, root_segs=3,
        lean=0.050, bend=0.022,
        crown_base=0.46, rc=0.21, env_center=0.67, env_half=0.38, n_prim=8, prim_sides=5, prim_segs=7,
        prim_r=(0.30, 0.42), elev0=(36.0, 56.0), elev_up=(16.0, 26.0), sec_per=5, sec_sides=5, sec_segs=4,
        sec_len=(0.32, 0.52), twigs_per=4, twig_sides=3, twig_segs=2, twig_len=(0.55, 0.90),
        twiglets=(2, 2), twiglet_len=(0.50, 0.78),
        leaves=(4000, 4800, 3500), leaf_len=0.460, leaf_w=0.300, cluster_r=0.210, env_anchors=(340, 440, 300),
        rosette=0.40,
    ),
}

# Conifers: "cone" = spruce/fir layered whorls; "pine" = bare trunk + irregular top crown.
CONIFERS = {
    "spruce": dict(
        mode="cone", heights=(25.5, 27.5, 24.5), r0=0.40, top_r=0.022, taper=0.86, leader_t=0.985,
        trunk_sides=10, trunk_segs=17, flare=0.15, lobes=6, root_h=0.90, root_len=0.60, n_roots=5,
        lean=0.012, bend=0.007, crown_base=0.115, lmax=0.172, len_pow=0.95, layers=36, per_layer=(2, 3),
        prim_sides=5, prim_segs=5, elev0=(-13.0, 4.0), elev1=(6.0, 16.0), twigs_per=5, twig_a=0.30,
        twig_b=0.065, twig_sides=3, twig_segs=1, needles_per_spray=5, needle_tris=(11800, 12800, 11000),
        # each needle triangle samples the whole T_Leaf_Spruce bough atlas (~34% opaque) like a twig
        # spray card; 30% get a second triangle rolled 40-75 deg around the twig (3D crossed spray),
        # with normals blended toward the crown-outward direction for volumetric shading
        needle_len=0.680, needle_w=0.200, needle_tilt=(40.0, 82.0), needle_droop=0.16,
        needle_pair=0.30, inner_fill=3,
    ),
    "fir": dict(
        mode="cone", heights=(17.5, 19.0, 16.2), r0=0.33, top_r=0.022, taper=0.86, leader_t=0.985,
        trunk_sides=9, trunk_segs=16, flare=0.14, lobes=6, root_h=0.85, root_len=0.55, n_roots=5,
        lean=0.010, bend=0.006, crown_base=0.075, lmax=0.225, len_pow=1.02, layers=34, per_layer=(2, 3),
        prim_sides=5, prim_segs=5, elev0=(-8.0, 6.0), elev1=(10.0, 22.0), twigs_per=6, twig_a=0.30,
        twig_b=0.065, twig_sides=3, twig_segs=1, needles_per_spray=5, needle_tris=(11500, 12500, 10800),
        needle_len=0.630, needle_w=0.185, needle_tilt=(38.0, 80.0), needle_droop=0.14,
        needle_pair=0.30, inner_fill=3,
    ),
    "pine": dict(
        mode="pine", heights=(20.0, 22.0, 18.0), r0=0.36, top_r=0.040, taper=0.90, leader_t=0.955,
        trunk_sides=10, trunk_segs=16, flare=0.17, lobes=6, root_h=0.95, root_len=0.70, n_roots=5,
        lean=0.035, bend=0.018, crown_base=0.56, lmax=0.30, n_limbs=10, limb_sides=6, limb_segs=7,
        limb_r=(0.42, 0.55), sec_per=6, sec_sides=5, sec_segs=5, sec_len=(0.36, 0.54), twigs_per=5,
        twig_sides=3, twig_segs=2, twig_len=(0.74, 1.12), needles_per_spray=7,
        needle_tris=(11400, 12300, 10600), needle_len=0.620, needle_w=0.165, needle_tilt=(12.0, 56.0),
        needle_droop=0.30, needle_pair=0.30,
    ),
}


# =============================================================================================
# Broadleaf trees (oak, beech, birch)
# =============================================================================================

def broadleaf_ao(p, H, crown_base_t, rc):
    r_h = math.hypot(p[0], p[2]) / max(0.1, rc * H)
    hrel = clamp((p[1] / H - crown_base_t) / max(0.05, 1.0 - crown_base_t))
    return clamp(0.56 + 0.40 * (0.55 * clamp(r_h) + 0.45 * hrel), 0.55, 0.98)


def gen_broadleaf(key, variant, rng):
    cfg = BROADLEAF[key]
    H = cfg["heights"][variant] * rng.uniform(0.985, 1.015)
    r0 = cfg["r0"] * rng.uniform(0.94, 1.06)
    trunk = Trunk(H=H, r0=r0, top_r=cfg["top_r"], taper_exp=cfg["taper"], leader_t=cfg["leader_t"], rng=rng,
                  lean=cfg["lean"], bend=cfg["bend"], flare=cfg["flare"], lobes=cfg["lobes"],
                  root_h=cfg["root_h"])
    bark = Prim("Bark")
    fol = Prim("Foliage")
    trunk.emit(bark, cfg["trunk_sides"], cfg["trunk_segs"])
    add_roots(bark, trunk, rng, cfg["n_roots"], cfg["root_len"], sides=cfg["root_sides"], nseg=cfg["root_segs"])

    t_lo = cfg["crown_base"] + 0.005
    t_hi = cfg["leader_t"] - 0.035
    n_prim = cfg["n_prim"] + (1 if (variant == 1 and rng.random() < 0.6) else 0)
    ts = []
    for i in range(n_prim):
        f = (i + 0.5) / n_prim
        ts.append(clamp(lerp(t_lo, t_hi, f) + rng.uniform(-0.02, 0.02), t_lo - 0.02, t_hi + 0.02))
    ts.sort()
    az_start = rng.uniform(0.0, TAU) + variant * 0.9

    primaries = []
    for i, ty in enumerate(ts):
        az = az_start + i * 2.39996 + rng.uniform(-0.28, 0.28)
        env = math.sqrt(max(0.06, 1.0 - ((ty - cfg["env_center"]) / cfg["env_half"]) ** 2))
        reach = cfg["rc"] * H * env * rng.uniform(0.88, 1.06)
        f = clamp((ty - t_lo) / max(1e-6, t_hi - t_lo))
        elev0 = lerp(cfg["elev0"][0], cfg["elev0"][1], f) + rng.uniform(-6.0, 6.0)
        elev1 = elev0 + rng.uniform(*cfg["elev_up"]) + (5.0 if f < 0.4 else 0.0)
        elev1 = min(elev1, 76.0)
        em = math.radians(0.5 * (elev0 + elev1))
        L = reach / max(0.55, math.cos(em))
        # keep the branch tip inside the tree's height envelope
        tip_cap = H * rng.uniform(0.95, 1.0)
        rise_allow = tip_cap - ty * H
        if rise_allow > 0.3 and L * math.sin(em) > rise_allow:
            L = max(0.8, rise_allow / max(0.22, math.sin(em)))
        p0 = trunk.center(ty)
        pts = walk_branch(p0, az, elev0, elev1, L, cfg["prim_segs"], az_curve_deg=rng.uniform(-18, 18),
                          wobble=0.05, rng=rng)
        r_at = trunk.radius(min(ty, cfg["leader_t"]))
        rb0 = r_at * rng.uniform(*cfg["prim_r"])
        rb1 = max(0.016, rb0 * 0.12)
        radii = taper_radii(rb0, rb1, cfg["prim_segs"], 0.85)
        sway0 = trunk.sway(ty)
        ao0 = clamp(0.66 + 0.14 * min(ty, 0.7), 0.6, 0.8)
        add_tube(bark, pts, radii, cfg["prim_sides"],
                 branch_col_fn(sway0, ao0, 0.02, 0.34, ao1=0.94), noise=0.05,
                 noise_seed=rng.uniform(0, 40), cap_end=True)
        primaries.append(dict(pts=pts, L=L, radii=radii, sway0=sway0, ao0=ao0, ty=ty))

    # ---- secondary branches
    sec_infos = []
    for pr in primaries:
        # AO along the primary
        def ao_prim(t, ao0=pr["ao0"]):
            return clamp(ao0 + (0.94 - ao0) * (t ** 0.8), 0.55, 1.0)

        n_sec = cfg["sec_per"] + (1 if rng.random() < 0.35 else 0)
        for j in range(n_sec):
            tsx = lerp(0.24, 0.93, (j + rng.uniform(0.15, 0.85)) / n_sec)
            p_s, tan_s = polyline_point(pr["pts"], tsx)
            az_s = azimuth_of(tan_s)
            elev_s = math.degrees(elevation_of(tan_s))
            side = 1.0 if rng.random() < 0.5 else -1.0
            az2 = az_s + side * math.radians(rng.uniform(38.0, 82.0)) + rng.uniform(-0.25, 0.25)
            e0 = clamp(elev_s + rng.uniform(-8.0, 14.0), 5.0, 72.0)
            e1 = clamp(e0 + rng.uniform(8.0, 24.0), 10.0, 80.0)
            r_loc = float(np.interp(tsx, np.linspace(0.0, 1.0, len(pr["radii"])), pr["radii"]))
            ls = clamp(pr["L"] * (1.0 - tsx) * rng.uniform(*cfg["sec_len"]), 0.5, 6.0)
            pts = walk_branch(p_s, az2, e0, e1, ls, cfg["sec_segs"], az_curve_deg=rng.uniform(-22, 22),
                              wobble=0.06, rng=rng)
            rs0 = max(0.014, r_loc * rng.uniform(0.48, 0.62))
            rs1 = 0.010
            radii = taper_radii(rs0, rs1, cfg["sec_segs"], 0.9)
            sw_s = clamp(pr["sway0"] + (1.0 - pr["sway0"]) * (tsx ** 0.85))
            ao_s = ao_prim(tsx) * 0.95
            add_tube(bark, pts, radii, cfg["sec_sides"], branch_col_fn(sw_s, ao_s, 0.05, 0.42, ao1=0.97),
                     noise=0.05, noise_seed=rng.uniform(0, 40), cap_end=True)
            sec_infos.append(dict(pts=pts, L=ls, radii=radii, sway0=sw_s, ao0=ao_s, ao_fn=ao_prim, ts=tsx))

    # ---- twigs (2-segment tubes) with 1-2 short twiglets each: these carry the leaf clusters
    twig_infos = []
    for sec in sec_infos:
        ao_fn = sec["ao_fn"]
        n_tw = cfg["twigs_per"] + (1 if rng.random() < 0.35 else 0)
        for j in range(n_tw):
            tt = lerp(0.24, 0.97, (j + rng.uniform(0.2, 0.8)) / n_tw)
            p_t, tan_t = polyline_point(sec["pts"], tt)
            az_t = azimuth_of(tan_t)
            elev_t = math.degrees(elevation_of(tan_t))
            side = 1.0 if rng.random() < 0.5 else -1.0
            az2 = az_t + side * rng.uniform(0.55, 1.25)
            e0 = clamp(elev_t + rng.uniform(-12.0, 16.0), -5.0, 78.0)
            e1 = clamp(e0 + rng.uniform(2.0, 20.0), 0.0, 82.0)
            lt = clamp(sec["L"] * (1.0 - tt) * rng.uniform(*cfg["twig_len"]), 0.32, 1.9)
            pts = walk_branch(p_t, az2, e0, e1, lt, cfg["twig_segs"], az_curve_deg=rng.uniform(-28, 28),
                              wobble=0.09, rng=rng)
            r_loc = float(np.interp(tt, np.linspace(0.0, 1.0, len(sec["radii"])), sec["radii"]))
            rt0 = max(0.010, r_loc * rng.uniform(0.50, 0.66))
            radii = taper_radii(rt0, 0.005, cfg["twig_segs"], 0.9)
            sw_t = clamp(sec["sway0"] + (1.0 - sec["sway0"]) * (tt ** 0.85))
            ao_t = clamp(ao_fn(sec["ts"]) * (0.94 + 0.06 * tt), 0.60, 0.94)
            add_tube(bark, pts, radii, cfg["twig_sides"], branch_col_fn(sw_t, ao_t, 0.10, 0.48, ao1=0.99),
                     noise=0.03, noise_seed=rng.uniform(0, 40), cap_end=False)
            twig_infos.append(dict(pts=pts, L=lt, sway0=sw_t, ao0=ao_t))
            n_tl = rng.randint(*cfg["twiglets"])
            for k in range(n_tl):
                t2 = lerp(0.30, 0.80, (k + rng.uniform(0.2, 0.8)) / max(1, n_tl))
                p2, tan2 = polyline_point(pts, t2)
                az3 = azimuth_of(tan2) + (1.0 if rng.random() < 0.5 else -1.0) * rng.uniform(0.55, 1.25)
                e2 = clamp(math.degrees(elevation_of(tan2)) + rng.uniform(-10.0, 18.0), 0.0, 80.0)
                e3 = clamp(e2 + rng.uniform(2.0, 18.0), 4.0, 82.0)
                lt2 = clamp(lt * (1.0 - t2) * rng.uniform(*cfg["twiglet_len"]), 0.25, 1.0)
                tpts = walk_branch(p2, az3, e2, e3, lt2, 2, az_curve_deg=rng.uniform(-28, 28), wobble=0.10, rng=rng)
                sw2 = clamp(sw_t + (1.0 - sw_t) * (t2 ** 0.85))
                ao2 = clamp(ao_t + (0.97 - ao_t) * (t2 ** 0.8), 0.60, 0.97)
                add_tube(bark, tpts, taper_radii(0.008, 0.004, 2, 0.9), 3,
                         branch_col_fn(sw2, ao2, 0.12, 0.50, ao1=0.99), noise=0.03, noise_seed=rng.uniform(0, 40),
                         cap_end=False)
                twig_infos.append(dict(pts=tpts, L=lt2, sway0=sw2, ao0=ao2))

    # ---- leaf anchors along the twigs, then scatter leaves
    target = cfg["leaves"][variant]
    total_eff = sum(tw["L"] * 0.86 for tw in twig_infos)
    density = target / (3.0 * max(total_eff, 1e-6))
    cc = trunk.center(0.62 * H)
    crown_center = np.array([cc[0], 0.62 * H, cc[2]])
    anchors = []

    def add_anchor(p, tan, sway, flut_lo=0.88):
        ao = broadleaf_ao(p, H, cfg["crown_base"], cfg["rc"])
        out = vnorm(np.array([p[0] - crown_center[0], (p[1] - crown_center[1]) * 0.55, p[2] - crown_center[2]]))
        anchors.append((p, tan, sway, ao, out, rng.uniform(flut_lo, 1.0)))

    for tw in twig_infos:
        k = max(2, int(round(tw["L"] * 0.86 * density)))
        for j in range(k):
            t = lerp(0.10, 1.0, (j + rng.uniform(0.25, 0.75)) / k)
            p, tan = polyline_point(tw["pts"], t)
            sway = clamp(tw["sway0"] + (1.0 - tw["sway0"]) * (t ** 0.82))
            add_anchor(p, tan, sway)
    # leafy spurs along the outer half of the primaries (hides bare limb axes inside the crown)
    for pr in primaries:
        k = max(4, int(round(pr["L"] * 0.5 / 0.20)))
        for j in range(k):
            t = lerp(0.42, 0.99, (j + rng.uniform(0.2, 0.8)) / k)
            p, tan = polyline_point(pr["pts"], t)
            sway = clamp(pr["sway0"] + (1.0 - pr["sway0"]) * (t ** 0.85))
            add_anchor(p, tan, sway, 0.86)
    # leafy spurs along the middle of the secondaries too (fills the crown interior)
    for sec in sec_infos:
        k = max(2, int(round(sec["L"] / 0.70)))
        for j in range(k):
            t = lerp(0.30, 0.98, (j + rng.uniform(0.2, 0.8)) / k)
            p, tan = polyline_point(sec["pts"], t)
            sway_t = clamp(sec["sway0"] + (1.0 - sec["sway0"]) * (t ** 0.85))
            add_anchor(p, tan, sway_t, 0.86)

    # ---- crown envelope anchors: points on / just inside the outer crown shell so the silhouette is
    # full and there are no big holes between branch tips (trees read as one leafy crown from afar)
    n_env = cfg["env_anchors"][variant % len(cfg["env_anchors"])]
    for _ in range(n_env):
        t = rng.uniform(cfg["crown_base"] + 0.035, min(cfg["leader_t"] + 0.02,
                                                        cfg["env_center"] + cfg["env_half"] * 0.95))
        env = math.sqrt(max(0.045, 1.0 - ((t - cfg["env_center"]) / cfg["env_half"]) ** 2))
        rmax = cfg["rc"] * H * env
        az = rng.uniform(0.0, TAU)
        rad = rmax * rng.uniform(0.78, 1.02)
        ct = trunk.center(t)
        p = np.array([ct[0] + math.cos(az) * rad, t * H + rng.uniform(-0.18, 0.18) * max(0.4, rmax * 0.07),
                      ct[2] + math.sin(az) * rad])
        out = vnorm(np.array([math.cos(az), rng.uniform(-0.22, 0.30), math.sin(az)]))
        tan = vnorm(np.cross(out, UP) * rng.uniform(-0.40, 0.40) + UP * 0.50 + out * 0.60)
        hrel = clamp((t - cfg["crown_base"]) / max(0.05, cfg["env_center"] + cfg["env_half"] - cfg["crown_base"]))
        sway = clamp(0.70 + 0.30 * hrel + rng.uniform(-0.05, 0.05), 0.50, 1.0)
        anchors.append((p, tan, sway, broadleaf_ao(p, H, cfg["crown_base"], cfg["rc"]), out,
                        rng.uniform(0.88, 1.0)))

    n_leaves, n_rosettes = scatter_leaves(
        fol, anchors, target, cfg["leaf_len"], cfg["leaf_w"], rng,
        cluster_r=cfg["cluster_r"], curl=0.10, min_y=0.05,
        out_bias=0.55, rand_bias=0.85, rosette_frac=cfg.get("rosette", 0.0),
        crown_center=crown_center, normal_out=0.58)

    s_final = scale_asset_to_height([bark, fol], H)
    metrics = {
        "leaves": n_leaves, "rosettes": n_rosettes, "primaries": len(primaries), "secondaries": len(sec_infos),
        "twigs": len(twig_infos), "anchors": len(anchors), "env_anchors": n_env, "height_m": H,
    }
    metrics.update(trunk_radius_metrics(trunk, s_final))
    return [bark, fol], metrics


# =============================================================================================
# Conifers: cone conifers (spruce, fir)
# =============================================================================================

def _twig_ao(height_frac, crown_base_t, radial, rng):
    u = clamp((height_frac - crown_base_t) / max(0.05, 0.96 - crown_base_t))
    return clamp(0.58 + 0.40 * (0.50 * clamp(radial) + 0.50 * u) + rng.uniform(-0.03, 0.03), 0.55, 1.0)


def scatter_needles(fol, twigs, target_tris, nspray, needle_len, needle_w, rng, tilt_range, droop,
                    style, H, crown_base_t, length_scale, tuft=False, pair_frac=0.0, crown_center=None,
                    out_blend=0.50):
    """Needle triangles along twigs (style="spray": bottlebrush fans; style="tuft": forward pine tufts).

    twigs: list of dict(pts, L, sway0, ...). Each carries an ao factory via keys height_frac/radial at
    sample time computed from the sample position relative to the trunk axis.
    Rev 3: vertex normals are blended with the crown-outward direction (out_blend) for soft
    volumetric lighting, and a fraction `pair_frac` of needles gets a companion triangle rolled
    40-75 deg around the twig (crossed 3D spray) so conifer needles never read as single flat fins.
    target_tris is the base needle count; actual triangles = base + companions.
    """
    if not twigs:
        return 0
    total_eff = sum(tw["L"] * 0.82 for tw in twigs)
    n_sprays_target = max(len(twigs), int(round(target_tris / nspray)))
    k_extra = max(0, n_sprays_target - len(twigs))  # one terminal spray per twig on top
    raw = [tw["L"] * 0.82 / total_eff * k_extra for tw in twigs]
    base_k = [int(math.floor(x)) for x in raw]
    rem = k_extra - sum(base_k)
    order = sorted(range(len(twigs)), key=lambda i: raw[i] - base_k[i], reverse=True)
    for i in order[:max(0, rem)]:
        base_k[i] += 1
    cc = None if crown_center is None else np.asarray(crown_center, dtype=np.float64)
    UV_NEEDLE = np.array([(0.0, 0.0), (1.0, 0.0), (0.5, 1.0)])
    TRI_NEEDLE = np.array([(0, 1, 2)])

    b = Batch(fol)
    made = 0

    def emit(base_p, dirn, tan, ln, hw, sway, out, ao):
        nonlocal made
        side = np.cross(dirn, tan)
        if np.linalg.norm(side) < 1e-3:
            side = np.cross(dirn, UP)
            if np.linalg.norm(side) < 1e-3:
                side = XAXIS.copy()
        side = vnorm(side)
        v0 = base_p - side * hw
        v1 = base_p + side * hw
        v2 = base_p + dirn * ln + DOWN * (droop * ln * rng.uniform(0.6, 1.25))
        P = np.array([v0, v1, v2])
        fn = np.cross(v1 - v0, v2 - v0)
        if np.linalg.norm(fn) < 1e-10:
            return
        fn = vnorm(fn)
        if float(np.dot(fn, UP)) < 0.0:
            fn = -fn
        if cc is not None:
            oc = base_p - cc
            oc = vnorm(np.array([oc[0], oc[1] * 0.85, oc[2]]) + UP * 0.05 * H)
            nrm = vnorm(fn * (1.0 - out_blend) + oc * out_blend + UP * 0.10)
        else:
            nrm = vnorm(fn * 0.72 + UP * 0.18 + out * 0.10)
        c0 = (sway, clamp(rng.uniform(0.88, 1.0)), clamp(ao + rng.uniform(-0.03, 0.03), 0.55, 1.0), 1.0)
        b.add(P, nrm, np.array([c0, c0, c0]), UV_NEEDLE, TRI_NEEDLE)
        made += 1

    for tw, k in zip(twigs, base_k):
        params = [lerp(0.08, 0.96, (j + 0.5) / k) for j in range(k)] if k > 0 else []
        params.append(1.0)
        for t in params:
            p, tan = polyline_point(tw["pts"], t)
            sway = clamp(tw["sway0"] + (1.0 - tw["sway0"]) * (t ** 0.8) + 0.04)
            radial = math.hypot(p[0] - tw["cx"], p[2] - tw["cz"]) / max(0.2, length_scale)
            ao = _twig_ao(p[1] / H, crown_base_t, radial, rng)
            out = vnorm(np.array([p[0] - tw["cx"], (p[1] - 0.60 * H) * 0.4 + 0.15, p[2] - tw["cz"]]))
            ref_s = np.cross(tan, UP)
            if np.linalg.norm(ref_s) < 1e-4:
                ref_s = XAXIS.copy()
            ref_s = vnorm(ref_s)
            ref_u = vnorm(np.cross(ref_s, tan))
            a0 = rng.uniform(0.0, TAU)
            term = (t >= 0.999)
            for kk in range(nspray):
                ang = a0 + kk * 2.39996 + rng.uniform(-0.25, 0.25)
                if term:
                    tilt = math.radians(rng.uniform(4.0, tilt_range[1] * 0.55))
                    ln = needle_len * rng.uniform(0.85, 1.12)
                else:
                    tilt = math.radians(rng.uniform(tilt_range[0], tilt_range[1]))
                    ln = needle_len * rng.uniform(0.78, 1.15)
                radial_dir = math.cos(ang) * ref_s + math.sin(ang) * ref_u
                dirn = vnorm(tan * math.cos(tilt) + radial_dir * math.sin(tilt) + DOWN * 0.06)
                hw = needle_w * 0.5 * rng.uniform(0.8, 1.2)
                base_p = p + rand_unit(rng) * (0.012 if not tuft else 0.018)
                emit(base_p, dirn, tan, ln, hw, sway, out, ao)
                if pair_frac > 0.0 and rng.random() < pair_frac:
                    # companion needle rolled 40-75 deg around the twig -> crossed 3D spray at the base
                    roll = rng.choice((-1.0, 1.0)) * rng.uniform(0.70, 1.30)
                    dirn2 = vnorm(rotate_about_axis(dirn, tan, roll) + DOWN * 0.03)
                    ln2 = ln * rng.uniform(0.72, 0.92)
                    hw2 = hw * rng.uniform(0.85, 1.05)
                    emit(base_p + rand_unit(rng) * 0.02, dirn2, tan, ln2, hw2, sway, out, ao)
    b.flush()
    return made


def gen_cone_conifer(key, variant, rng):
    cfg = CONIFERS[key]
    H = cfg["heights"][variant] * rng.uniform(0.985, 1.015)
    r0 = cfg["r0"] * rng.uniform(0.94, 1.06)
    trunk = Trunk(H=H, r0=r0, top_r=cfg["top_r"], taper_exp=cfg["taper"], leader_t=cfg["leader_t"], rng=rng,
                  lean=cfg["lean"], bend=cfg["bend"], flare=cfg["flare"], lobes=cfg["lobes"],
                  root_h=cfg["root_h"])
    bark = Prim("Bark")
    fol = Prim("Foliage")
    trunk.emit(bark, cfg["trunk_sides"], cfg["trunk_segs"], cap_end=True)
    add_roots(bark, trunk, rng, cfg["n_roots"], cfg["root_len"], sides=5, nseg=4)

    crown_base = cfg["crown_base"] + rng.uniform(-0.010, 0.010)
    top_t = cfg["leader_t"] - 0.045
    n_layers = cfg["layers"] + (1 if variant == 1 else 0) - (1 if variant == 2 else 0)
    Lmax = cfg["lmax"] * H * rng.uniform(0.95, 1.05)
    branch_az0 = rng.uniform(0.0, TAU) + variant * 0.6

    twig_infos = []
    n_prim = 0
    layer_len = []  # local crown radius scale per layer for AO
    for li in range(n_layers):
        u = li / (n_layers - 1)
        ty = clamp(crown_base + u * (top_t - crown_base) + rng.uniform(-0.005, 0.005), crown_base - 0.01, top_t + 0.01)
        Lf = max(0.32, Lmax * ((1.0 - u) ** cfg["len_pow"]) + 0.28)
        nb = rng.randint(cfg["per_layer"][0], cfg["per_layer"][1])
        if li == 0:
            nb = min(nb + 1, 4)
        az_layer = branch_az0 + li * 2.39996
        for k in range(nb):
            az = az_layer + k * (TAU / nb) + rng.uniform(-0.22, 0.22)
            L = Lf * rng.uniform(0.84, 1.10)
            elev0 = lerp(cfg["elev0"][0], cfg["elev0"][1], u) + rng.uniform(-4.0, 4.0)
            elev1 = lerp(cfg["elev1"][0], cfg["elev1"][1], u) + rng.uniform(-4.0, 4.0)
            pts = walk_branch(trunk.center(ty), az, elev0, elev1, L, cfg["prim_segs"],
                              az_curve_deg=rng.uniform(-9, 9), wobble=0.03, rng=rng)
            rb0 = clamp(0.010 + 0.0125 * L, 0.018, 0.075) * rng.uniform(0.9, 1.08)
            rb1 = 0.007
            radii = taper_radii(rb0, rb1, cfg["prim_segs"], 0.8)
            sway0 = trunk.sway(ty)
            ao0 = clamp(0.66 + 0.14 * u, 0.60, 0.82)
            add_tube(bark, pts, radii, cfg["prim_sides"], branch_col_fn(sway0, ao0, 0.02, 0.30 + 0.08 * u, ao1=0.93),
                     noise=0.05, noise_seed=rng.uniform(0, 40), cap_end=True)
            n_prim += 1
            layer_len.append((L, ty))

            def ao_prim(t, ao0=ao0, u=u):
                return clamp(ao0 + (0.93 - ao0) * (t ** 0.8), 0.55, 1.0)

            n_tw = cfg["twigs_per"] + (1 if rng.random() < 0.30 else 0)
            for j in range(n_tw):
                tt = lerp(0.18, 0.95, (j + rng.uniform(0.2, 0.8)) / n_tw)
                p_t, tan_t = polyline_point(pts, tt)
                az_t = azimuth_of(tan_t)
                elev_t = math.degrees(elevation_of(tan_t))
                side = 1.0 if (j % 2 == 0) else -1.0
                az2 = az_t + side * math.radians(rng.uniform(48.0, 100.0)) + rng.uniform(-0.15, 0.15)
                e0 = clamp(elev_t + rng.uniform(-8.0, 14.0), -25.0, 45.0)
                e1 = clamp(e0 + rng.uniform(-9.0, 9.0), -28.0, 50.0)
                lt = clamp(L * (cfg["twig_a"] * (1.0 - tt) + cfg["twig_b"]) * rng.uniform(0.8, 1.2), 0.28, 1.7)
                tpts = walk_branch(p_t, az2, e0, e1, lt, cfg["twig_segs"], az_curve_deg=rng.uniform(-14, 14),
                                   wobble=0.06, rng=rng)
                rt0 = clamp(0.0045 + 0.0065 * lt, 0.0075, 0.015) * rng.uniform(0.9, 1.1)
                radii = taper_radii(rt0, 0.0045, cfg["twig_segs"], 0.85)
                sw_t = clamp(sway0 + (1.0 - sway0) * (tt ** 0.85))
                ao_t = ao_prim(tt) * 0.95
                add_tube(bark, tpts, radii, cfg["twig_sides"], branch_col_fn(sw_t, ao_t, 0.16, 0.46, ao1=0.99),
                         noise=0.0, cap_end=False)
                twig_infos.append(dict(pts=tpts, L=lt, sway0=sw_t, height_frac=ty, radial_scale=L, cx=0.0, cz=0.0))

        # inner fill twiglets attached straight to the trunk between the whorl branches: close the
        # gaps around the trunk / inside the cone so no bald patch shows through the crown
        n_fill = cfg.get("inner_fill", 0)
        if n_fill > 0 and 0.0 <= li < n_layers - 2:
            for k in range(n_fill):
                az_f = az_layer + (k + 0.5) * (TAU / n_fill) + rng.uniform(-0.35, 0.35)
                lf = clamp(Lf * rng.uniform(0.42, 0.62), 0.38, 1.05)
                e0f = lerp(cfg["elev0"][0], cfg["elev0"][1], u) * 0.5 + rng.uniform(-4.0, 4.0)
                e1f = clamp(e0f - rng.uniform(4.0, 16.0), -22.0, 18.0)  # drooping skirt around the trunk
                fpts = walk_branch(trunk.center(ty + 0.004), az_f, e0f, e1f, lf, cfg["twig_segs"],
                                   az_curve_deg=rng.uniform(-12, 12), wobble=0.05, rng=rng)
                rf0 = clamp(0.007 + 0.006 * lf, 0.009, 0.016)
                fr = taper_radii(rf0, 0.0045, cfg["twig_segs"], 0.85)
                sw_f = clamp(trunk.sway(ty) + 0.10 + 0.10 * u, 0.3, 1.0)
                ao_f = clamp(0.64 + 0.16 * u, 0.58, 0.86)
                add_tube(bark, fpts, fr, cfg["twig_sides"], branch_col_fn(sw_f, ao_f, 0.16, 0.46, ao1=0.99),
                         noise=0.0, cap_end=False)
                twig_infos.append(dict(pts=fpts, L=lf, sway0=sw_f, height_frac=ty, radial_scale=lf, cx=0.0, cz=0.0))

    # centre the AO radial estimate on the trunk axis (trunk leans only slightly; use local x/z)
    for tw in twig_infos:
        tw["length_scale"] = 0.72 * max(Lmax, 0.5)

    target_needles = cfg["needle_tris"][variant]
    cc_cone = trunk.center(0.56)
    n_needles = scatter_needles(
        fol, twig_infos, target_needles, cfg["needles_per_spray"], cfg["needle_len"], cfg["needle_w"], rng,
        cfg["needle_tilt"], cfg["needle_droop"], "spray", H, crown_base, Lmax * 0.80, tuft=False,
        pair_frac=cfg.get("needle_pair", 0.0), crown_center=np.array([cc_cone[0], 0.56 * H, cc_cone[2]]),
        out_blend=0.50)

    s_final = scale_asset_to_height([bark, fol], H)
    metrics = {
        "primaries": n_prim, "twigs": len(twig_infos), "needles": n_needles, "needle_base": target_needles,
        "layers": n_layers, "height_m": H,
    }
    metrics.update(trunk_radius_metrics(trunk, s_final))
    return [bark, fol], metrics


# =============================================================================================
# Pine: bare lower trunk, irregular crown of ascending limbs, long needle tufts
# =============================================================================================

def gen_pine(variant, rng):
    cfg = CONIFERS["pine"]
    H = cfg["heights"][variant] * rng.uniform(0.985, 1.015)
    r0 = cfg["r0"] * rng.uniform(0.93, 1.07)
    trunk = Trunk(H=H, r0=r0, top_r=cfg["top_r"], taper_exp=cfg["taper"], leader_t=cfg["leader_t"], rng=rng,
                  lean=cfg["lean"], bend=cfg["bend"], flare=cfg["flare"], lobes=cfg["lobes"],
                  root_h=cfg["root_h"])
    bark = Prim("Bark")
    fol = Prim("Foliage")
    trunk.emit(bark, cfg["trunk_sides"], cfg["trunk_segs"], cap_end=True)
    add_roots(bark, trunk, rng, cfg["n_roots"], cfg["root_len"], sides=5, nseg=4)

    crown_base = cfg["crown_base"] + rng.uniform(-0.02, 0.02)

    # dead stubs on the bare lower trunk
    for _ in range(rng.randint(2, 4)):
        ty = rng.uniform(0.20, crown_base - 0.08)
        az = rng.uniform(0.0, TAU)
        L = rng.uniform(0.35, 1.1)
        pts = walk_branch(trunk.center(ty), az, rng.uniform(-18.0, 4.0), rng.uniform(-32.0, -8.0), L, 3,
                          wobble=0.10, rng=rng)
        radii = np.array([0.030, 0.024, 0.018, 0.011])
        sw = trunk.sway(ty)
        ao = trunk.ao(ty) * 0.9
        add_tube(bark, pts, radii, 5, lambda s, sw=sw, ao=ao: (sw * (0.85 + 0.1 * s), 0.0, clamp(ao * (0.9 + 0.1 * s)), 1.0),
                 noise=0.06, noise_seed=rng.uniform(0, 40), cap_end=True)

    t_lo = crown_base
    t_hi = 0.885
    n_limbs = cfg["n_limbs"] + (1 if variant == 1 else 0) - (1 if variant == 2 else 0)
    ts = []
    for i in range(n_limbs):
        f = (i + 0.5) / n_limbs
        ts.append(clamp(lerp(t_lo, t_hi, f) + rng.uniform(-0.025, 0.025), t_lo - 0.02, t_hi + 0.02))
    ts.sort()
    az_start = rng.uniform(0.0, TAU) + variant * 0.8

    primaries = []
    for i, ty in enumerate(ts):
        f = clamp((ty - t_lo) / max(1e-6, t_hi - t_lo))
        az = az_start + i * 2.39996 + rng.uniform(-0.35, 0.35)
        env = (math.sin(PI * clamp(0.12 + 0.80 * f)) ** 0.7) * (1.0 - 0.22 * f) + 0.16
        reach = cfg["lmax"] * H * env * rng.uniform(0.80, 1.14)
        elev0 = lerp(20.0, 46.0, f) + rng.uniform(-9.0, 9.0)
        elev1 = elev0 + rng.uniform(8.0, 24.0)
        elev1 = min(elev1, 72.0)
        em = math.radians(0.5 * (elev0 + elev1))
        L = reach / max(0.6, math.cos(em))
        tip_cap = H * rng.uniform(0.965, 0.995)
        rise_allow = tip_cap - ty * H
        if L * math.sin(em) > rise_allow:
            L = max(1.0, rise_allow / max(0.25, math.sin(em)))
        pts = walk_branch(trunk.center(ty), az, elev0, elev1, L, cfg["limb_segs"],
                          az_curve_deg=rng.uniform(-26, 26), wobble=0.07, rng=rng)
        rb0 = trunk.radius(ty) * rng.uniform(*cfg["limb_r"])
        rb1 = max(0.014, rb0 * 0.12)
        radii = taper_radii(rb0, rb1, cfg["limb_segs"], 0.85)
        sway0 = trunk.sway(ty)
        ao0 = clamp(0.66 + 0.10 * f, 0.62, 0.78)
        add_tube(bark, pts, radii, cfg["limb_sides"], branch_col_fn(sway0, ao0, 0.02, 0.32, ao1=0.93),
                 noise=0.05, noise_seed=rng.uniform(0, 40), cap_end=True)
        primaries.append(dict(pts=pts, L=L, radii=radii, sway0=sway0, ao0=ao0, ty=ty))

    sec_infos = []
    for pr in primaries:
        def ao_limb(t, ao0=pr["ao0"]):
            return clamp(ao0 + (0.93 - ao0) * (t ** 0.8), 0.55, 1.0)

        n_sec = cfg["sec_per"] + (1 if rng.random() < 0.30 else 0)
        for j in range(n_sec):
            tsx = lerp(0.25, 0.92, (j + rng.uniform(0.15, 0.85)) / n_sec)
            p_s, tan_s = polyline_point(pr["pts"], tsx)
            az_s = azimuth_of(tan_s)
            elev_s = math.degrees(elevation_of(tan_s))
            side = 1.0 if rng.random() < 0.5 else -1.0
            az2 = az_s + side * math.radians(rng.uniform(38.0, 85.0)) + rng.uniform(-0.25, 0.25)
            e0 = clamp(elev_s + rng.uniform(-6.0, 16.0), 8.0, 68.0)
            e1 = clamp(e0 + rng.uniform(6.0, 22.0), 12.0, 76.0)
            r_loc = float(np.interp(tsx, np.linspace(0.0, 1.0, len(pr["radii"])), pr["radii"]))
            ls = clamp(pr["L"] * (1.0 - tsx) * rng.uniform(*cfg["sec_len"]), 0.5, 5.5)
            pts = walk_branch(p_s, az2, e0, e1, ls, cfg["sec_segs"], az_curve_deg=rng.uniform(-24, 24),
                              wobble=0.07, rng=rng)
            rs0 = max(0.014, r_loc * rng.uniform(0.48, 0.62))
            radii = taper_radii(rs0, 0.010, cfg["sec_segs"], 0.9)
            sw_s = clamp(pr["sway0"] + (1.0 - pr["sway0"]) * (tsx ** 0.85))
            ao_s = ao_limb(tsx) * 0.95
            add_tube(bark, pts, radii, cfg["sec_sides"], branch_col_fn(sw_s, ao_s, 0.06, 0.42, ao1=0.97),
                     noise=0.05, noise_seed=rng.uniform(0, 40), cap_end=True)
            sec_infos.append(dict(pts=pts, L=ls, radii=radii, sway0=sw_s, ao0=ao_s, ao_fn=ao_limb, ts=tsx))

    twig_infos = []
    for sec in sec_infos:
        n_tw = cfg["twigs_per"] + (1 if rng.random() < 0.35 else 0)
        for j in range(n_tw):
            tt = lerp(0.22, 0.96, (j + rng.uniform(0.2, 0.8)) / n_tw)
            p_t, tan_t = polyline_point(sec["pts"], tt)
            az_t = azimuth_of(tan_t)
            elev_t = math.degrees(elevation_of(tan_t))
            side = 1.0 if rng.random() < 0.5 else -1.0
            az2 = az_t + side * rng.uniform(0.55, 1.25)
            e0 = clamp(elev_t + rng.uniform(-10.0, 18.0), -2.0, 74.0)
            e1 = clamp(e0 + rng.uniform(4.0, 20.0), 4.0, 78.0)
            lt = clamp(sec["L"] * (1.0 - tt) * rng.uniform(*cfg["twig_len"]), 0.35, 1.9)
            pts = walk_branch(p_t, az2, e0, e1, lt, cfg["twig_segs"], az_curve_deg=rng.uniform(-25, 25),
                              wobble=0.10, rng=rng)
            r_loc = float(np.interp(tt, np.linspace(0.0, 1.0, len(sec["radii"])), sec["radii"]))
            rt0 = max(0.010, r_loc * rng.uniform(0.52, 0.68))
            radii = taper_radii(rt0, 0.0045, cfg["twig_segs"], 0.9)
            sw_t = clamp(sec["sway0"] + (1.0 - sec["sway0"]) * (tt ** 0.85))
            ao_fn = sec["ao_fn"]
            ao_t = clamp(ao_fn(sec["ts"]) * (0.94 + 0.06 * tt), 0.60, 0.95)
            add_tube(bark, pts, radii, cfg["twig_sides"], branch_col_fn(sw_t, ao_t, 0.12, 0.48, ao1=0.99),
                     noise=0.04, noise_seed=rng.uniform(0, 40), cap_end=False)
            twig_infos.append(dict(pts=pts, L=lt, sway0=sw_t, height_frac=0.75, radial_scale=cfg["lmax"] * H * 0.85,
                                   cx=0.0, cz=0.0, length_scale=cfg["lmax"] * H * 0.85))

    # crown filler sprays attached to the upper trunk between limbs (closes gaps inside the crown)
    n_fill = 10
    for k in range(n_fill):
        f = (k + rng.uniform(0.15, 0.85)) / n_fill
        ty = lerp(crown_base + 0.08, 0.89, f)
        az = rng.uniform(0.0, TAU)
        lf = rng.uniform(1.1, 2.2) * (1.0 - 0.35 * f)
        e0 = lerp(28.0, 52.0, f) + rng.uniform(-8.0, 8.0)
        e1 = min(70.0, e0 + rng.uniform(8.0, 20.0))
        fpts = walk_branch(trunk.center(ty), az, e0, e1, lf, 2, az_curve_deg=rng.uniform(-22, 22), wobble=0.08, rng=rng)
        fr = taper_radii(0.018, 0.008, 2, 0.85)
        sw_f = trunk.sway(ty)
        ao_f = clamp(0.64 + 0.10 * f, 0.60, 0.80)
        add_tube(bark, fpts, fr, 4, branch_col_fn(sw_f, ao_f, 0.06, 0.40, ao1=0.95), noise=0.04,
                 noise_seed=rng.uniform(0, 40), cap_end=True)
        twig_infos.append(dict(pts=fpts, L=lf, sway0=sw_f, height_frac=ty, radial_scale=cfg["lmax"] * H * 0.85,
                               cx=0.0, cz=0.0, length_scale=cfg["lmax"] * H * 0.85))

    cc_pine = trunk.center(0.78)
    n_needles = scatter_needles(
        fol, twig_infos, cfg["needle_tris"][variant], cfg["needles_per_spray"], cfg["needle_len"], cfg["needle_w"],
        rng, cfg["needle_tilt"], cfg["needle_droop"], "tuft", H, crown_base, cfg["lmax"] * H * 0.85, tuft=True,
        pair_frac=cfg.get("needle_pair", 0.0), crown_center=np.array([cc_pine[0], 0.78 * H, cc_pine[2]]),
        out_blend=0.50)

    s_final = scale_asset_to_height([bark, fol], H)
    metrics = {
        "limbs": len(primaries), "secondaries": len(sec_infos), "twigs": len(twig_infos), "needles": n_needles,
        "needle_base": cfg["needle_tris"][variant], "height_m": H,
    }
    metrics.update(trunk_radius_metrics(trunk, s_final))
    return [bark, fol], metrics


def gen_tree(key, variant, rng):
    if key in BROADLEAF:
        return gen_broadleaf(key, variant, rng)
    if key in ("spruce", "fir"):
        return gen_cone_conifer(key, variant, rng)
    if key == "pine":
        return gen_pine(variant, rng)
    raise KeyError(key)


# =============================================================================================
# Low LOD trees (shown at ~80-220 m), rev 3: cheap 6-sided trunk + 4-sided main limbs + minimal roots,
# crowned by 3D VOLUMETRIC foliage puffs (add_volume_puff: 6 cards on 6 differently oriented planes
# = 12 tris per puff, random 3D rotation per puff, outward-blended normals so each puff shades like
# a soft foliage sphere). Puffs are distributed through the 3D crown volume:
#   * broadleaf / pine: outer shell puffs following the ellipsoid/crown envelope (bumpy round
#     silhouette from every direction) + darker interior filler puffs + branch-following puffs +
#     apex puffs.
#   * spruce / fir: layered drooping cone tiers (outer skirt ring + inner core ring per tier, 360 deg)
#     + overlapping spire puffs at the tip.
# No dominant plane exists: every puff is rotated by a uniform random SO(3) rotation, so a tree reads
# as a full 3D crown of foliage volumes from any viewing direction.
# =============================================================================================

LOW_TREES = {
    "spruce": dict(mode="cone", H=25.5, r0=0.40, top_r=0.022, taper=0.86, leader_t=0.985, flare=0.15, root_h=0.90,
                   crown_base=0.115, lmax=0.172, len_pow=0.95, n_branch=16, elev0=(-12.0, 2.0), elev1=(8.0, 16.0),
                   tiers=23, tier_outer=5, tier_inner=3, top_card=1.35, top_n=6,
                   puff_k=0.60, puff_add=0.34, puff_min=0.82, puff_max=3.30, cards=6, branch_segs=2),
    "fir": dict(mode="cone", H=17.5, r0=0.33, top_r=0.022, taper=0.86, leader_t=0.985, flare=0.14, root_h=0.85,
                crown_base=0.085, lmax=0.225, len_pow=1.02, n_branch=16, elev0=(-8.0, 4.0), elev1=(10.0, 20.0),
                tiers=23, tier_outer=5, tier_inner=3, top_card=1.30, top_n=6,
                puff_k=0.60, puff_add=0.34, puff_min=0.82, puff_max=3.00, cards=6, branch_segs=2),
    "pine": dict(mode="pine", H=20.0, r0=0.36, top_r=0.040, taper=0.90, leader_t=0.955, flare=0.17, root_h=0.95,
                 crown_base=0.57, lmax=0.30, n_branch=15, branch_puffs=3, shell_puffs=64, inner_puffs=56,
                 puff_k=0.42, puff_add=0.50, puff_min=1.10, puff_max=3.00, top_card=1.40, cards=6, branch_segs=2),
    "birch": dict(mode="broad", H=12.2, r0=0.165, top_r=0.015, taper=1.05, leader_t=0.93, flare=0.14, root_h=0.70,
                  crown_base=0.46, rc=0.21, env_center=0.67, env_half=0.38, n_branch=12, elev0=(38.0, 56.0),
                  elev_up=(16.0, 26.0), branch_puffs=3, shell_puffs=82, inner_puffs=60,
                  puff_k=0.42, puff_add=0.50, puff_min=1.15, puff_max=2.20, top_card=1.10, cards=6, branch_segs=2),
    "oak": dict(mode="broad", H=14.6, r0=0.48, top_r=0.030, taper=1.05, leader_t=0.72, flare=0.20, root_h=1.00,
                crown_base=0.30, rc=0.44, env_center=0.55, env_half=0.41, n_branch=13, elev0=(8.0, 34.0),
                elev_up=(20.0, 30.0), branch_puffs=3, shell_puffs=92, inner_puffs=64,
                puff_k=0.40, puff_add=0.55, puff_min=1.50, puff_max=3.10, top_card=1.60, cards=6, branch_segs=2),
    "beech": dict(mode="broad", H=16.4, r0=0.38, top_r=0.025, taper=1.05, leader_t=0.88, flare=0.18, root_h=0.95,
                  crown_base=0.35, rc=0.275, env_center=0.60, env_half=0.42, n_branch=13, elev0=(32.0, 50.0),
                  elev_up=(16.0, 26.0), branch_puffs=3, shell_puffs=92, inner_puffs=64,
                  puff_k=0.40, puff_add=0.55, puff_min=1.50, puff_max=2.60, top_card=1.50, cards=6, branch_segs=2),
}


def _puff_size(cfg, r_env):
    return clamp(cfg["puff_k"] * r_env + cfg["puff_add"], cfg["puff_min"], cfg["puff_max"])


def gen_tree_lod(key, rng):
    cfg = LOW_TREES[key]
    mode = cfg["mode"]
    H = cfg["H"]
    r0 = cfg["r0"] * rng.uniform(0.96, 1.04)
    trunk = Trunk(H=H, r0=r0, top_r=cfg["top_r"], taper_exp=cfg["taper"], leader_t=cfg["leader_t"], rng=rng,
                  lean=0.02, bend=0.012, flare=cfg["flare"], lobes=6, root_h=cfg["root_h"])
    bark = Prim("Bark")
    fol = Prim("Foliage")
    trunk.emit(bark, 6, 5, cap_end=True, noise=0.03)
    add_roots(bark, trunk, rng, 4, 0.45 if key == "birch" else 0.56, sides=3, nseg=2, r_scale=0.36)

    cards = cfg["cards"]
    az0 = rng.uniform(0.0, TAU)
    n = cfg["n_branch"]
    n_puffs = 0
    top_t = cfg["leader_t"]
    _cc = trunk.center(0.60)
    crown_center = np.array([_cc[0], (0.58 if mode == "cone" else 0.78 if mode == "pine" else 0.62) * H, _cc[2]])

    def puff(c, size, sway, ao, flutter=1.0):
        nonlocal n_puffs
        add_volume_puff(fol, c, size, rng, sway, ao, crown_center, flutter=flutter, cards=cards)
        n_puffs += 1

    # ---- cheap trunk + main limbs (4-sided, 2 segments) + branch-following puffs (broadleaf / pine)
    for i in range(n):
        f = (i + 0.5) / n
        if mode == "cone":
            ty = clamp(cfg["crown_base"] + f * (cfg["leader_t"] - 0.07 - cfg["crown_base"]) + rng.uniform(-0.008, 0.008), 0.05, 0.93)
            L = max(0.7, cfg["lmax"] * H * ((1.0 - f) ** cfg["len_pow"]) + 0.45)
            # balanced boughs: opposite azimuth pairs rotating tier by tier -> even cone from every side
            az = az0 + i * PI + (i // 2) * 0.95 + rng.uniform(-0.18, 0.18)
            elev0 = lerp(cfg["elev0"][0], cfg["elev0"][1], f) + rng.uniform(-4.0, 4.0)
            elev1 = lerp(cfg["elev1"][0], cfg["elev1"][1], f) + rng.uniform(-4.0, 4.0)
        elif mode == "pine":
            ty = clamp(lerp(cfg["crown_base"], 0.895, f) + rng.uniform(-0.02, 0.02), 0.05, 0.93)
            env = (math.sin(PI * clamp(0.12 + 0.80 * f)) ** 0.7) * (1.0 - 0.22 * f) + 0.18
            reach = cfg["lmax"] * H * env * rng.uniform(0.9, 1.08)
            elev0 = lerp(22.0, 46.0, f) + rng.uniform(-6.0, 6.0)
            elev1 = min(70.0, elev0 + rng.uniform(10.0, 22.0))
            em = math.radians(0.5 * (elev0 + elev1))
            L = reach / max(0.6, math.cos(em))
            tip_cap = H * 0.985
            if ty * H + L * math.sin(em) > tip_cap:
                L = max(1.0, (tip_cap - ty * H) / max(0.25, math.sin(em)))
            az = az0 + i * 2.39996 + rng.uniform(-0.3, 0.3)
        else:
            t_lo = cfg["crown_base"] + 0.02
            t_hi = cfg["leader_t"] - 0.04
            ty = clamp(lerp(t_lo, t_hi, f) + rng.uniform(-0.015, 0.015), 0.05, 0.93)
            env = math.sqrt(max(0.08, 1.0 - ((ty - cfg["env_center"]) / cfg["env_half"]) ** 2))
            reach = cfg["rc"] * H * env * rng.uniform(0.92, 1.06)
            elev0 = lerp(cfg["elev0"][0], cfg["elev0"][1], f) + rng.uniform(-5.0, 5.0)
            elev1 = min(74.0, elev0 + rng.uniform(*cfg["elev_up"]))
            em = math.radians(0.5 * (elev0 + elev1))
            L = reach / max(0.58, math.cos(em))
            tip_cap = H * 0.97
            if ty * H + L * math.sin(em) > tip_cap:
                L = max(0.8, (tip_cap - ty * H) / max(0.24, math.sin(em)))
            az = az0 + i * 2.39996 + rng.uniform(-0.25, 0.25)

        pts = walk_branch(trunk.center(ty), az, elev0, elev1, L, cfg["branch_segs"], az_curve_deg=rng.uniform(-14.0, 14.0),
                          wobble=0.04, rng=rng)
        if mode == "cone":
            rb0 = clamp(0.012 + 0.014 * L, 0.035, 0.085)
        else:
            rb0 = max(0.035, trunk.radius(min(ty, cfg["leader_t"])) * rng.uniform(0.45, 0.56))
        radii = taper_radii(rb0, max(0.012, rb0 * 0.16), cfg["branch_segs"], 0.85)
        sway0 = trunk.sway(ty)
        add_tube(bark, pts, radii, 4, branch_col_fn(sway0, 0.68, 0.03, 0.38, ao1=0.92), noise=0.04,
                 noise_seed=rng.uniform(0, 30), cap_end=True)

        # broadleaf / pine: a few overlapping puffs along each bough -> lumpy, branch-driven lobes
        if mode != "cone":
            nb_c = cfg["branch_puffs"]
            for ci in range(nb_c):
                t_c = clamp(lerp(0.48, 0.99, ci / max(1, nb_c - 1)) + rng.uniform(-0.04, 0.04), 0.05, 1.0)
                p, _tan = polyline_point(pts, t_c)
                size = _puff_size(cfg, L * (1.0 - 0.30 * t_c)) * rng.uniform(0.90, 1.06)
                sw = clamp(sway0 + (1.0 - sway0) * (t_c ** 0.8) + 0.05, 0.40, 1.0)
                ao = clamp(0.66 + 0.20 * t_c + 0.10 * clamp(ty / cfg["leader_t"]), 0.60, 0.93)
                c = p + UP * (0.10 * size)
                c[1] = max(c[1], 0.72 * size + 0.10)
                puff(c, size, sw, ao)

    if mode == "cone":
        # conifers: layered drooping cone tiers (outer skirt ring + inner core ring, 360 deg)
        n_tiers = cfg["tiers"]
        k_span = cfg["leader_t"] - 0.045 - cfg["crown_base"]
        for ti in range(n_tiers):
            # exponent < 1 packs the tiers closer toward the narrow tip (smaller puffs there) so the
            # cone stays a continuous drooping surface instead of beads on a stick
            u = (ti / (n_tiers - 1)) ** 0.72
            ty = clamp(cfg["crown_base"] + u * k_span, 0.05, 0.965)
            R = max(0.42, cfg["lmax"] * H * ((1.0 - u) ** cfg["len_pow"]) + 0.40)
            cc = trunk.center(ty)
            sway_t = clamp(trunk.sway(ty) + 0.10 + 0.10 * u, 0.35, 1.0)
            az_t = az0 + ti * 0.61
            n_out = cfg["tier_outer"]
            for k in range(n_out):
                az = az_t + k * (TAU / n_out) + rng.uniform(-0.14, 0.14)
                sz = _puff_size(cfg, R) * rng.uniform(0.90, 1.08)
                rad = max(0.0, R - 0.50 * sz) * rng.uniform(0.86, 1.06)
                c = cc + hdir(az) * rad - UP * (0.12 * sz)
                c[1] = max(c[1], 0.72 * sz + 0.10)
                ao = clamp(0.68 + 0.24 * u + rng.uniform(-0.04, 0.05), 0.58, 0.95)
                puff(c, sz, sway_t, ao)
            n_in = cfg["tier_inner"]
            for k in range(n_in):
                az = az_t + (k + 0.5) * (TAU / n_in) + rng.uniform(-0.3, 0.3)
                sz = _puff_size(cfg, R) * 0.78 * rng.uniform(0.88, 1.06)
                rad = 0.32 * R * rng.uniform(0.45, 0.95)
                c = cc + hdir(az) * rad + UP * (0.04 * sz)
                c[1] = max(c[1], 0.72 * sz + 0.10)
                ao = clamp(0.58 + 0.20 * u + rng.uniform(-0.03, 0.03), 0.55, 0.84)
                puff(c, sz, sway_t, ao)
        # spire: overlapping puffs along the top so the leader tip reads as a dense narrow cone
        n_top = cfg["top_n"]
        for k in range(n_top):
            f = k / max(1, n_top - 1)
            tt = lerp(top_t - 0.062, top_t - 0.004, f)
            sz = cfg["top_card"] * (1.0 - 0.38 * f)
            az = az0 + k * 2.39996
            c = trunk.center(tt) - UP * (0.18 * sz) + hdir(az) * (0.10 * sz * (1.0 - f))
            c[1] = max(c[1], 0.72 * sz + 0.10)
            puff(c, sz, clamp(0.90 + 0.10 * f, 0.8, 1.0), clamp(0.84 + 0.08 * f, 0.60, 0.95))
    else:
        # ---- broadleaf + pine: outer shell + interior filler + apex puffs over the 3D crown envelope
        if mode == "broad":
            t_lo = cfg["crown_base"] + 0.025
            t_hi = min(0.955, cfg["env_center"] + cfg["env_half"] * 0.95)

            def env_radius(t):
                env = math.sqrt(max(0.025, 1.0 - ((t - cfg["env_center"]) / cfg["env_half"]) ** 2))
                return cfg["rc"] * H * env, env
        else:
            t_lo = cfg["crown_base"] + 0.03
            t_hi = 0.955

            def env_radius(t):
                fc = clamp((t - cfg["crown_base"]) / max(1e-6, 0.90 - cfg["crown_base"]))
                env = (math.sin(PI * clamp(0.08 + 0.86 * fc)) ** 0.85) * (1.0 - 0.26 * fc) + 0.07
                return cfg["lmax"] * H * env, env

        hmax = 0.97 - cfg["crown_base"]
        n_shell = cfg["shell_puffs"]
        for k in range(n_shell):
            f = (k + rng.uniform(0.15, 0.85)) / n_shell
            t = lerp(t_lo, t_hi, f)
            Rmax, _env = env_radius(t)
            sz = _puff_size(cfg, Rmax) * rng.uniform(0.88, 1.08)
            rad = max(0.0, Rmax - 0.56 * sz) * rng.uniform(0.78, 1.04)
            az = k * 2.39996 + az0 + rng.uniform(-0.30, 0.30)
            ct = trunk.center(t)
            c = np.array([ct[0] + math.cos(az) * rad, t * H + rng.uniform(-0.16, 0.16) * sz,
                          ct[2] + math.sin(az) * rad])
            c[1] = max(c[1], 0.72 * sz + 0.10)
            hrel = clamp((t - cfg["crown_base"]) / max(0.05, hmax))
            radf = clamp(rad / max(Rmax, 0.1))
            sw = clamp(0.66 + 0.34 * hrel + rng.uniform(-0.04, 0.04), 0.50, 1.0)
            ao = clamp(0.72 + 0.20 * (0.5 * radf + 0.5 * hrel) + rng.uniform(-0.03, 0.03), 0.60, 0.95)
            puff(c, sz, sw, ao)
        n_inner = cfg["inner_puffs"]
        for k in range(n_inner):
            f = (k + rng.uniform(0.15, 0.85)) / n_inner
            t = lerp(t_lo + 0.01, t_hi - 0.02, f)
            Rmax, _env = env_radius(t)
            sz = _puff_size(cfg, Rmax) * 0.78 * rng.uniform(0.86, 1.04)
            rad = Rmax * rng.uniform(0.06, 0.60)
            az = k * 2.39996 + az0 + 1.7 + rng.uniform(-0.35, 0.35)
            ct = trunk.center(t)
            c = np.array([ct[0] + math.cos(az) * rad, t * H + rng.uniform(-0.14, 0.14) * sz,
                          ct[2] + math.sin(az) * rad])
            c[1] = max(c[1], 0.72 * sz + 0.10)
            hrel = clamp((t - cfg["crown_base"]) / max(0.05, hmax))
            radf = clamp(rad / max(Rmax, 0.1))
            sw = clamp(0.52 + 0.36 * hrel + rng.uniform(-0.04, 0.04), 0.40, 0.95)
            ao = clamp(0.56 + 0.20 * (0.5 * radf + 0.5 * hrel) + rng.uniform(-0.02, 0.02), 0.55, 0.80)
            puff(c, sz, sw, ao)
        # apex puffs close the crown top into a rounded dome (no flat top, no saddle)
        if mode == "broad":
            apex_t = min(0.975, t_hi + 0.012)
            for k, dz in enumerate((0.0, -0.026, 0.012)):
                tt = clamp(apex_t + dz, 0.85, 0.985)
                sz = _puff_size(cfg, 1.2) * (1.0 - 0.16 * k)
                c = trunk.center(tt)
                c[1] = min(c[1], H - 0.70 * sz)
                c[1] = max(c[1], 0.72 * sz + 0.10)
                puff(c, sz, 1.0, 0.88)
        else:
            for k, (tt, sc) in enumerate(((0.925, 1.05), (0.952, 0.86), (0.972, 0.62))):
                sz = cfg["top_card"] * sc
                c = trunk.center(tt)
                c[1] = min(c[1], H - 0.70 * sz)
                c[1] = max(c[1], 0.72 * sz + 0.10)
                puff(c, sz, 1.0, 0.90)

    s_final = scale_asset_to_height([bark, fol], H)
    metrics = {"branches": n, "puffs": n_puffs, "cards_per_puff": cards, "tris_per_puff": cards * 2,
               "height_m": H}
    metrics.update(trunk_radius_metrics(trunk, s_final))
    return [bark, fol], metrics


# =============================================================================================
# Shrubs (multi-stem clusters, individual leaf polygons; low LOD = few stems + card clumps)
# =============================================================================================

SHRUBS = {
    "shrub_low": dict(
        heights=(0.62, 0.70), spread=0.82, root_spread=0.22, stems=(7, 9), elev=(16.0, 38.0), upturn=(18.0, 34.0),
        stem_len_cap=1.35, stem_r=(0.015, 0.021), stem_sides=5, stem_segs=6,
        twigs=(4, 5), twig_len=(0.55, 0.85), twig_sides=3, twig_segs=3,
        twiglets=(1, 2), twiglet_len=(0.45, 0.72), twiglet_segs=2,
        leaves=(980, 1250), leaf_len=0.070, leaf_w=0.047, cluster_r=0.060,
        low_stems=4, low_twigs=(1, 1), low_clusters=8, card_size=0.36,
    ),
    "shrub_thicket": dict(
        heights=(1.10, 1.24), spread=0.72, root_spread=0.30, stems=(13, 17), elev=(52.0, 78.0), upturn=(6.0, 18.0),
        stem_len_cap=1.5, stem_r=(0.012, 0.018), stem_sides=4, stem_segs=5,
        twigs=(4, 5), twig_len=(0.45, 0.75), twig_sides=3, twig_segs=3,
        twiglets=(0, 1), twiglet_len=(0.40, 0.65), twiglet_segs=2,
        leaves=(1080, 1280), leaf_len=0.068, leaf_w=0.044, cluster_r=0.055,
        low_stems=6, low_twigs=(1, 2), low_clusters=10, card_size=0.40,
    ),
    "shrub_tall": dict(
        heights=(1.80, 1.98), spread=0.48, root_spread=0.14, stems=(4, 5), elev=(68.0, 82.0), upturn=(2.0, 10.0),
        stem_len_cap=2.1, stem_r=(0.020, 0.028), stem_sides=5, stem_segs=7,
        twigs=(6, 8), twig_len=(0.45, 0.75), twig_sides=3, twig_segs=3,
        twiglets=(1, 1), twiglet_len=(0.40, 0.62), twiglet_segs=2,
        leaves=(880, 1080), leaf_len=0.084, leaf_w=0.056, cluster_r=0.062,
        low_stems=4, low_twigs=(2, 2), low_clusters=9, card_size=0.50,
    ),
    "shrub_broad": dict(
        heights=(1.22, 1.36), spread=1.05, root_spread=0.18, stems=(5, 6), elev=(34.0, 56.0), upturn=(16.0, 28.0),
        stem_len_cap=1.9, stem_r=(0.024, 0.033), stem_sides=5, stem_segs=6,
        twigs=(3, 4), twig_len=(0.50, 0.80), twig_sides=3, twig_segs=3,
        twiglets=(1, 2), twiglet_len=(0.42, 0.66), twiglet_segs=2,
        leaves=(600, 780), leaf_len=0.165, leaf_w=0.120, cluster_r=0.085,
        low_stems=4, low_twigs=(1, 2), low_clusters=9, card_size=0.52,
    ),
}


def _shrub_stem_col(s):
    s = clamp(s)
    return (0.92 * (s ** 1.1), 0.04 + 0.12 * s, 0.60 + 0.26 * (s ** 0.8), 1.0)


def gen_shrub(key, variant, rng):
    cfg = SHRUBS[key]
    H = cfg["heights"][variant % len(cfg["heights"])]
    bark = Prim("Bark")
    fol = Prim("Foliage")
    n_stems = rng.randint(*cfg["stems"]) + (1 if (variant == 1 and rng.random() < 0.5) else 0)
    az_layer = rng.uniform(0.0, TAU) + variant * 0.7

    stems = []
    for i in range(n_stems):
        az0 = az_layer + i * 2.39996 + rng.uniform(-0.30, 0.30)
        start_r = rng.uniform(0.02, cfg["root_spread"]) * (0.6 + 0.4 * rng.random())
        start = hdir(az0) * start_r
        start[1] = -0.015
        h_target = H * rng.uniform(0.62, 0.99)
        e0 = lerp(cfg["elev"][0], cfg["elev"][1], rng.random())
        e0 = clamp(e0 - 10.0 * (start_r / max(cfg["root_spread"], 1e-6)) * rng.uniform(0.2, 1.0), 10.0, 86.0)
        e1 = clamp(e0 + rng.uniform(*cfg["upturn"]), 12.0, 88.0)
        em = math.radians(0.5 * (e0 + e1))
        L = (h_target - start[1]) / max(0.30, math.sin(em))
        L = clamp(L, 0.25, cfg["stem_len_cap"])
        pts = walk_branch(start, az0, e0, e1, L, cfg["stem_segs"], az_curve_deg=rng.uniform(-24.0, 24.0),
                          wobble=0.09, rng=rng)
        rs = rng.uniform(*cfg["stem_r"]) * (1.0 - 0.25 * (i / max(1, n_stems))) * (1.0 if rng.random() < 0.8 else 0.85)
        radii = taper_radii(rs, 0.005, cfg["stem_segs"], 0.85)
        add_tube(bark, pts, radii, cfg["stem_sides"], _shrub_stem_col, noise=0.05, noise_seed=rng.uniform(0, 40),
                 cap_end=True)
        stems.append(dict(pts=pts, L=L, radii=radii))

    supports = []

    def add_leafy_twig(p0, e0, e1, az2, lt, rt0, nseg, sway_base):
        pts = walk_branch(p0, az2, e0, e1, lt, nseg, az_curve_deg=rng.uniform(-28.0, 28.0), wobble=0.11, rng=rng)
        radii = taper_radii(rt0, 0.003, nseg, 0.9)
        add_tube(bark, pts, radii, 3, branch_col_fn(sway_base, 0.64, 0.14, 0.46, ao1=0.98), noise=0.03,
                 noise_seed=rng.uniform(0, 40), cap_end=False)
        supports.append(dict(pts=pts, L=lt, sway0=sway_base))

    for st in stems:
        n_tw = rng.randint(*cfg["twigs"])
        for j in range(n_tw):
            tt = lerp(0.24, 0.95, (j + rng.uniform(0.15, 0.85)) / n_tw)
            p, tan = polyline_point(st["pts"], tt)
            az_t = azimuth_of(tan)
            elev_t = math.degrees(elevation_of(tan))
            side = 1.0 if rng.random() < 0.5 else -1.0
            az2 = az_t + side * rng.uniform(0.50, 1.35)
            e0 = clamp(elev_t + rng.uniform(-12.0, 18.0), 4.0, 82.0)
            e1 = clamp(e0 + rng.uniform(-10.0, 14.0), 4.0, 86.0)
            lt = clamp(st["L"] * (1.0 - tt) * rng.uniform(*cfg["twig_len"]), 0.16, 0.95)
            r_loc = float(np.interp(tt, np.linspace(0.0, 1.0, len(st["radii"])), st["radii"]))
            rt0 = max(0.006, r_loc * rng.uniform(0.50, 0.66))
            sw0 = clamp(0.92 * (tt ** 1.1) + 0.02)
            add_leafy_twig(p, e0, e1, az2, lt, rt0, cfg["twig_segs"], sw0)
            twig = supports[-1]
            n_tl = rng.randint(*cfg["twiglets"])
            for k in range(n_tl):
                t2 = lerp(0.30, 0.85, (k + rng.uniform(0.2, 0.8)) / max(1, n_tl))
                p2, tan2 = polyline_point(twig["pts"], t2)
                az3 = azimuth_of(tan2) + (1.0 if rng.random() < 0.5 else -1.0) * rng.uniform(0.60, 1.30)
                e2 = clamp(math.degrees(elevation_of(tan2)) + rng.uniform(-12.0, 20.0), 4.0, 85.0)
                e3 = clamp(e2 + rng.uniform(-8.0, 12.0), 4.0, 86.0)
                lt2 = clamp(lt * (1.0 - t2) * rng.uniform(*cfg["twiglet_len"]), 0.10, 0.55)
                sw2 = clamp(twig["sway0"] + (1.0 - twig["sway0"]) * (t2 ** 0.85))
                add_leafy_twig(p2, e2, e3, az3, lt2, 0.007, cfg["twiglet_segs"], sw2)

    target = cfg["leaves"][variant]
    total_eff = sum(sp["L"] * 0.84 for sp in supports)
    density = target / (2.7 * max(total_eff, 1e-6))
    anchors = []
    for sp in supports:
        k = max(2, int(round(sp["L"] * 0.84 * density)))
        for j in range(k):
            t = lerp(0.10, 1.0, (j + rng.uniform(0.25, 0.75)) / k)
            p, tan = polyline_point(sp["pts"], t)
            sway = clamp(sp["sway0"] + (1.0 - sp["sway0"]) * (t ** 0.82))
            rad_n = clamp(math.hypot(p[0], p[2]) / (cfg["spread"] * 1.05))
            h_rel = clamp(p[1] / H)
            ao = clamp(0.57 + 0.40 * (0.5 * rad_n + 0.5 * h_rel), 0.55, 0.98)
            out = vnorm(np.array([p[0], 0.25 * p[1] + 0.10, p[2]]))
            anchors.append((p, tan, sway, ao, out, rng.uniform(0.88, 1.0)))
    # leafy tips on every stem so the main shoots never end in a bare stick
    for st in stems:
        for t_tip in (0.90, 1.0):
            p, tan = polyline_point(st["pts"], t_tip)
            sway = clamp(0.92 * (t_tip ** 1.1) + 0.05)
            rad_n = clamp(math.hypot(p[0], p[2]) / (cfg["spread"] * 1.05))
            h_rel = clamp(p[1] / H)
            ao = clamp(0.57 + 0.40 * (0.5 * rad_n + 0.5 * h_rel), 0.55, 0.98)
            out = vnorm(np.array([p[0], 0.25 * p[1] + 0.10, p[2]]))
            anchors.append((p, tan, sway, ao, out, rng.uniform(0.88, 1.0)))

    n_leaves, _n_ros = scatter_leaves(fol, anchors, target, cfg["leaf_len"], cfg["leaf_w"], rng,
                                      cluster_r=cfg["cluster_r"], curl=0.09, min_y=0.075)
    scale_asset_to_height([bark, fol], H)
    metrics = {
        "stems": len(stems), "twigs": len(supports), "leaves": n_leaves, "anchors": len(anchors), "height_m": H,
    }
    return [bark, fol], metrics


def gen_shrub_lod(key, rng):
    cfg = SHRUBS[key]
    H = cfg["heights"][0]
    bark = Prim("Bark")
    fol = Prim("Foliage")
    n_stems = cfg["low_stems"]
    az_layer = rng.uniform(0.0, TAU)
    tips = []
    for i in range(n_stems):
        az0 = az_layer + i * 2.39996 + rng.uniform(-0.30, 0.30)
        start = hdir(az0) * rng.uniform(0.03, cfg["root_spread"] * 0.8)
        start[1] = -0.015
        h_target = H * rng.uniform(0.68, 1.0)
        e0 = clamp(lerp(cfg["elev"][0], cfg["elev"][1], rng.random()) - 8.0 * rng.random(), 12.0, 86.0)
        e1 = clamp(e0 + rng.uniform(*cfg["upturn"]), 14.0, 88.0)
        em = math.radians(0.5 * (e0 + e1))
        L = clamp((h_target - start[1]) / max(0.32, math.sin(em)), 0.25, cfg["stem_len_cap"] * 0.92)
        pts = walk_branch(start, az0, e0, e1, L, 2, az_curve_deg=rng.uniform(-22.0, 22.0), wobble=0.06, rng=rng)
        rs = rng.uniform(*cfg["stem_r"]) * 1.15
        radii = taper_radii(rs, 0.006, 2, 0.85)
        add_tube(bark, pts, radii, 4, _shrub_stem_col, noise=0.04, noise_seed=rng.uniform(0, 20), cap_end=True)
        tips.append((pts[-1].copy(), 1.0, 0.80 + 0.20 * (h_target / H)))
        n_tw = rng.randint(*cfg["low_twigs"])
        for j in range(n_tw):
            tt = rng.uniform(0.50, 0.86)
            p, tan = polyline_point(pts, tt)
            az2 = azimuth_of(tan) + (1.0 if rng.random() < 0.5 else -1.0) * rng.uniform(0.60, 1.30)
            e0t = clamp(math.degrees(elevation_of(tan)) + rng.uniform(-10.0, 16.0), 8.0, 82.0)
            lt = clamp(L * (1.0 - tt) * rng.uniform(0.50, 0.80), 0.14, 0.5)
            tpts = walk_branch(p, az2, e0t, e0t + rng.uniform(-8.0, 10.0), lt, 2, wobble=0.10, rng=rng)
            rl = float(np.interp(tt, np.linspace(0.0, 1.0, len(radii)), radii))
            add_tube(bark, tpts, taper_radii(max(0.006, rl * 0.55), 0.004, 2, 0.9), 3,
                     branch_col_fn(0.92 * (tt ** 1.1), 0.68, 0.15, 0.42, ao1=0.95), cap_end=False)
            tips.append((tpts[-1].copy(), clamp(0.92 * (tt ** 1.1) + 0.08), 0.80 + 0.20 * (h_target / H) * tt))

    # choose cluster centres: the two highest tips + random others
    tips.sort(key=lambda t: float(t[0][1]), reverse=True)
    n_clusters = min(cfg["low_clusters"], len(tips))
    chosen = tips[:2] + rng.sample(tips[2:], max(0, n_clusters - 2))
    for c, sw, aof in chosen:
        size = cfg["card_size"] * rng.uniform(0.85, 1.12)
        center = c + np.array([rng.uniform(-0.05, 0.05), 0.06 * size, rng.uniform(-0.05, 0.05)])
        add_card_cluster(fol, center, size, rng, sway=clamp(sw, 0.55, 1.0),
                         ao_base=clamp(0.60 + 0.24 * aof, 0.58, 0.9), flutter=1.0, upright=1.0, tilt=0.25)

    scale_asset_to_height([bark, fol], H)
    metrics = {"stems": n_stems, "card_clusters": len(chosen), "cards": len(chosen) * 3, "height_m": H}
    return [bark, fol], metrics


# =============================================================================================
# Grass clumps (Stage 2.5 rev 4, Stage 3.1 perf): light, lush procedural tufts.
#   * curved tapered strip / V-folded keel blades with smooth upward normals (single-sided tris,
#     M_ExoGrass is two-sided), optional seed stalks with spikelets. Fewer but wider card-like blades.
#   * Detailed 40-60 tris / 44-64 verts (tall_1 + dry_1 with 1 seed stalk: 69 / 59 tris, 75 / 65
#     verts); low LOD 9-11 tris / 15-17 verts; origin at ground, clump footprint ~40-60 cm wide.
#
# Vertex colour contract (grass) - matches M_ExoGrass + HLSL_GRASS_WPO in
# Scripts/vegetation/import_vegetation_assets.py:
#   R = height / bend weight: 0 at the root, k/n_seg on the blade rows, 1.0 at the tip  (WPO sway/bend)
#   G = per-blade variation / flutter phase in 0.06..0.94, stratified across blades (phase jitter;
#       M_ExoGrass multiplies base colour by lerp(1, 0.80 + 0.40*G, VariationStrength))
#   B = blade shade / AO + colour variation: darker at the root (0.64..0.90), brighter at the tip
#       (0.86..1.0) (M_ExoGrass AO + AO-albedo; dry/straw tint comes from the MI diffuse + tint)
#   A = 1.0 (unused; material opacity mask strength is 0 -> opaque)
# UV0: u across the blade width (0..1), v from root (0) to tip (1), remapped into a small opaque,
#      grass-coloured patch of the species diffuse texture (GRASS_UV_REGIONS) - see the manifest and
#      the report for the verified patch rectangles.
# =============================================================================================

GRASS_UV_REGIONS = {
    # px patch = (x, y, size) in the 1024x1024 source diffuse (row 0 = top); 16x16 / 32x32 opaque grass patch
    "grass_meadow": dict(texture="T_grass_bermuda_01_D", source="Raw/grass_bermuda_01/grass_bermuda_01_diff_1k.jpg",
                         u0=0.1055, v0=0.5225, u1=0.1211, v1=0.5381, patch_px=(108, 535, 16),
                         mean_srgb=(0.486, 0.509, 0.293), min_luminance=0.10, opaque=True),
    "grass_tall": dict(texture="T_grass_medium_02_D", source="Raw/grass_medium_02/grass_medium_02_diff_1k.jpg",
                       u0=0.9131, v0=0.5547, u1=0.9443, v1=0.5859, patch_px=(935, 568, 32),
                       mean_srgb=(0.556, 0.610, 0.387), min_luminance=0.38, opaque=True),
    "grass_dry": dict(texture="T_grass_medium_02_dry_D", source="Raw/grass_medium_02/maps/grass_medium_02_dry_diff_1k.jpg",
                      u0=0.9131, v0=0.5527, u1=0.9443, v1=0.5840, patch_px=(935, 566, 32),
                      mean_srgb=(0.707, 0.593, 0.474), min_luminance=0.42, opaque=True),
}

# Rev 4 (Stage 3.1 performance): light grass clumps. Per-blade cost:
#   V-folded 3-segment keel blade = 10 tris / 10 verts; flat 3-segment ribbon = 5 tris / 7 verts;
#   flat 2-segment ribbon (LOD) = 3 tris / 5 verts; 3-seg seed stalk = 5 tris / 7 verts + 2 spikelets
#   (2 tris / 4 verts each). Blades are ~1.7-2.2x wider than rev 3 (card-like silhouettes) so fewer
#   triangles still give a full tuft; the dense ground turf carries the lushness.
#   folded = (variant0, variant1) V-folded 3-seg blades; flat = flat 3-seg ribbon blades;
#   stalks = seed stalks (max 1, tall/dry variant 1 only); low_counts = segment count per LOD blade
#   (each LOD blade is a flat strip: 2-seg = 3 tris/5 verts, 3-seg = 5 tris/7 verts).
GRASS = {
    "grass_meadow": dict(
        heights=(0.42, 0.48), folded=(4, 5), flat=(1, 2), stalks=(0, 0),
        h_frac=(0.55, 1.0), w_base=(0.022, 0.034),
        bend=(16.0, 48.0), spread=0.112, fold=0.44,
        b_range=(0.66, 0.88), b_tip=(0.88, 1.0),
        low_counts=(2, 2, 2), low_h_frac=(0.62, 1.0), low_bend=(18.0, 46.0), low_w_scale=1.30,
    ),
    "grass_tall": dict(
        heights=(0.95, 0.99), folded=(4, 6), flat=(1, 0), stalks=(0, 1),
        h_frac=(0.58, 1.0), w_base=(0.026, 0.040),
        bend=(8.0, 23.0), spread=0.095, fold=0.42,
        b_range=(0.64, 0.86), b_tip=(0.86, 1.0),
        low_counts=(2, 2, 3), low_h_frac=(0.64, 1.0), low_bend=(8.0, 23.0), low_w_scale=1.20,
    ),
    "grass_dry": dict(
        heights=(0.52, 0.64), folded=(3, 5), flat=(2, 0), stalks=(0, 1),
        h_frac=(0.55, 1.0), w_base=(0.016, 0.024),
        bend=(12.0, 38.0), spread=0.100, fold=0.42,
        b_range=(0.66, 0.88), b_tip=(0.88, 1.0),
        low_counts=(2, 2, 3), low_h_frac=(0.62, 1.0), low_bend=(14.0, 38.0), low_w_scale=1.30,
    ),
}


def _stratified_phases(n, rng, lo=0.04, hi=0.96):
    """n values spread across [lo, hi] (then shuffled) -> guaranteed per-blade phase variation,
    even for the 3-blade low-LOD clumps (span >= ~0.7)."""
    if n <= 1:
        return [0.5] * n
    step = (hi - lo) / (n - 1)
    vals = [clamp(lo + i * step + rng.uniform(-0.22, 0.22) * step, 0.0, 1.0) for i in range(n)]
    rng.shuffle(vals)
    return vals


def _grass_blade_pts(rng, root, az, height, bend_deg, n_seg):
    """Curved blade centreline from root to tip; tip y == root.y + height. Rises near-vertical at the
    root and arches outward along az by bend_deg toward the tip."""
    e0 = math.radians(rng.uniform(78.0, 87.0))
    e1 = max(math.radians(16.0), e0 - math.radians(bend_deg))
    az_drift = rng.uniform(-0.35, 0.35)
    pts = np.empty((n_seg + 1, 3))
    pts[0] = root
    for i in range(n_seg):
        s = (i + 0.5) / n_seg
        e = e0 + (e1 - e0) * (s ** 1.25)
        a = az + az_drift * s
        ce = math.cos(e)
        pts[i + 1] = pts[i] + np.array([ce * math.cos(a), math.sin(e), ce * math.sin(a)])
    dy = pts[-1][1] - root[1]
    if dy > 1e-6:
        pts = root + (pts - root) * ((height - root[1]) / dy)
    return pts


def _blade_frame(pts, k, base_side, twist_total, s, center_xz):
    """Tangent, twisted side vector, upper face normal and soft vertex normal at row k."""
    tan = pts[min(k + 1, len(pts) - 1)] - pts[max(k - 1, 0)]
    tan = vnorm(tan)
    tw = twist_total * s
    side = base_side * math.cos(tw) + np.cross(tan, base_side) * math.sin(tw)
    side = vnorm(side - tan * float(np.dot(side, tan)))
    nb = np.cross(side, tan)
    if nb[1] < 0.0:
        nb = -nb
    nb = vnorm(nb)
    out_v = np.array([pts[k][0] - center_xz[0], 0.0, pts[k][2] - center_xz[1]])
    on = float(np.linalg.norm(out_v))
    out_h = out_v / on if on > 1e-5 else np.array([math.cos(0.0), 0.0, math.sin(0.0)])
    nrm = vnorm(UP * 0.82 + nb * 0.42 + out_h * 0.16)
    return tan, side, nb, nrm


def add_grass_blade(prim, rng, root, az, height, bend_deg, width, g_val, b_root, b_tip, uv_rect,
                    fold=0.40, n_seg=4):
    """Curved tapered grass blade. fold > 0: V-folded keel blade (3 verts/row, 4*n_seg-2 tris);
    fold == 0: flat ribbon (2 verts/row + shared tip, 2*n_seg-1 tris)."""
    pts = _grass_blade_pts(rng, root, az, height, bend_deg, n_seg)
    u0, v0, u1, v1 = uv_rect
    base_side = np.array([-math.sin(az), 0.0, math.cos(az)])
    twist_total = rng.uniform(-0.70, 0.70)
    center_xz = (root[0], root[2])
    folded = fold > 1e-4
    P, N, C, UV = [], [], [], []
    for k in range(n_seg):
        s = k / n_seg
        p = pts[k]
        tan, side, nb, nrm = _blade_frame(pts, k, base_side, twist_total, s, center_xz)
        w = width * (1.0 - 0.80 * s)
        bval = clamp(lerp(b_root, b_tip, s ** 0.75))
        col = (clamp(s), g_val, bval, 1.0)
        v = lerp(v0, v1, s)
        if folded:
            keel = p + nb * (fold * w * 0.5)
            P.extend([p - side * (0.5 * w), keel, p + side * (0.5 * w)])
            N.extend([vnorm(nrm - side * 0.32), nrm, vnorm(nrm + side * 0.32)])
            C.extend([col, col, col])
            UV.extend([(u0, v), (0.5 * (u0 + u1), v), (u1, v)])
        else:
            P.extend([p - side * (0.5 * w), p + side * (0.5 * w)])
            N.extend([nrm, nrm])
            C.extend([col, col])
            UV.extend([(u0, v), (u1, v)])
    # shared tip vertex at s = 1
    tip = pts[-1].copy()
    tan, side, nb, nrm = _blade_frame(pts, n_seg, base_side, twist_total, 1.0, center_xz)
    tip_col = (1.0, g_val, clamp(b_tip), 1.0)
    tip_i = len(P)
    P.append(tip)
    N.append(nrm)
    C.append(tip_col)
    UV.append((0.5 * (u0 + u1), v1))
    tris = []
    for k in range(n_seg - 1):
        if folded:
            a = k * 3
            b = a + 3
            tris.append((a + 0, b + 0, a + 1))
            tris.append((a + 1, b + 0, b + 1))
            tris.append((a + 1, b + 1, a + 2))
            tris.append((a + 2, b + 1, b + 2))
        else:
            a = k * 2
            b = a + 2
            tris.append((a + 0, b + 0, a + 1))
            tris.append((a + 1, b + 0, b + 1))
    a = (n_seg - 1) * (3 if folded else 2)
    if folded:
        tris.append((a + 0, tip_i, a + 1))
        tris.append((a + 1, tip_i, a + 2))
    else:
        tris.append((a + 0, tip_i, a + 1))
    P = np.array(P)
    tris = np.array(tris, dtype=np.int64)
    N = np.array(N)
    N = N / np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-12)
    prim.add(P, N, np.array(C), np.array(UV), tris)


def add_grass_stalk(prim, rng, root, az, height, width, g_val, b_root, b_tip, uv_rect,
                    n_spikelets=5, n_seg=4, spike_len=0.075, low=False):
    """Thin seed stalk (flat strip) with small diamond spikelets alternating along the upper part."""
    pts = _grass_blade_pts(rng, root, az, height, rng.uniform(4.0, 16.0), n_seg)
    u0, v0, u1, v1 = uv_rect
    base_side = np.array([-math.sin(az), 0.0, math.cos(az)])
    center_xz = (root[0], root[2])
    P, N, C, UV = [], [], [], []
    for k in range(n_seg):
        s = k / n_seg
        p = pts[k]
        tan, side, nb, nrm = _blade_frame(pts, k, base_side, 0.0, s, center_xz)
        w = width * (1.0 - 0.35 * s)
        bval = clamp(lerp(b_root, b_tip, s))
        col = (clamp(s), g_val, bval, 1.0)
        v = lerp(v0, v1, s)
        P.extend([p - side * (0.5 * w), p + side * (0.5 * w)])
        N.extend([nrm, nrm])
        C.extend([col, col])
        UV.extend([(u0, v), (u1, v)])
    tan, side, nb, nrm = _blade_frame(pts, n_seg, base_side, 0.0, 1.0, center_xz)
    tip_i = len(P)
    P.append(pts[-1].copy())
    N.append(nrm)
    C.append((1.0, g_val, clamp(b_tip), 1.0))
    UV.append((0.5 * (u0 + u1), v1))
    tris = []
    for k in range(n_seg - 1):
        a = k * 2
        b = a + 2
        tris.append((a + 0, b + 0, a + 1))
        tris.append((a + 1, b + 0, b + 1))
    a = (n_seg - 1) * 2
    tris.append((a + 0, tip_i, a + 1))
    P = np.array(P)
    N = np.array(N)
    N = N / np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-12)
    prim.add(P, N, np.array(C), np.array(UV), np.array(tris, dtype=np.int64))

    # ---- spikelets / seed head: small diamond quads on alternating sides of the top of the stalk
    b = Batch(prim)
    for k in range(n_spikelets):
        s = lerp(0.52, 0.985, (k + 0.4) / max(1, n_spikelets))
        f = s * n_seg
        i0 = min(int(f), n_seg - 1)
        fr = f - i0
        p = pts[i0] * (1.0 - fr) + pts[i0 + 1] * fr
        sd = 1.0 if (k % 2 == 0) else -1.0
        d = vnorm(side * (sd * rng.uniform(0.55, 0.95)) + UP * rng.uniform(0.35, 0.80)
                  + np.array([math.cos(az), 0.0, math.sin(az)]) * rng.uniform(-0.25, 0.35))
        nrm = np.cross(d, side)
        if np.linalg.norm(nrm) < 1e-3:
            nrm = np.array([math.cos(az), 0.0, math.sin(az)])
        nrm = vnorm(nrm)
        if nrm[1] < 0.0:
            nrm = -nrm
        nrm = vnorm(nrm + UP * 0.5)
        Ls = spike_len * rng.uniform(0.80, 1.20) * (1.25 if low else 1.0)
        Ws = Ls * rng.uniform(0.36, 0.48)
        d2 = vnorm(d - nrm * float(np.dot(d, nrm)))
        sdv = np.cross(nrm, d2)
        Pp = np.array([p, p + d2 * (0.42 * Ls) - sdv * (0.5 * Ws), p + d2 * Ls,
                       p + d2 * (0.42 * Ls) + sdv * (0.5 * Ws)])
        uvq = np.empty((4, 2))
        uvq[:, 0] = u0 + _LEAF_UV[:, 0] * (u1 - u0)
        uvq[:, 1] = v0 + _LEAF_UV[:, 1] * (v1 - v0)
        cc = (clamp(s), g_val, clamp(lerp(b_root, b_tip, s)), 1.0)
        b.add(Pp, nrm, np.array([cc, cc, cc, cc]), uvq, _LEAF_TRIS)
    b.flush()


def gen_grass(key, variant, rng, low=False):
    """Rev 4 light grass clumps (same UV patches / vertex colour contract / heights as rev 3).

    detailed _0: 4-5 blades = 40-45 tris, 44-47 verts (folded keel blades + flat ribbons, 3 segs)
    detailed _1: 5-8 blades = 57-69 tris, 61-75 verts (tall/dry add 1 seed stalk with 2 spikelets)
    _lod: 3 flat ribbons (2-3 segs) = 9-11 tris, 15-17 verts, no curvature segments beyond one bend row.
    """
    cfg = GRASS[key]
    H = cfg["heights"][variant % len(cfg["heights"])]
    prim = Prim("Foliage")
    reg = GRASS_UV_REGIONS[key]
    uv_rect = (reg["u0"], reg["v0"], reg["u1"], reg["v1"])
    if low:
        counts = cfg["low_counts"]
        n_blades = len(counts)
        phases = _stratified_phases(n_blades, rng)
        az0 = rng.uniform(0.0, TAU)
        for i, n_seg in enumerate(counts):
            az = az0 + (i / n_blades) * TAU + rng.uniform(-0.35, 0.35)
            r = cfg["spread"] * 0.90 * (rng.uniform(0.25, 1.0) ** 0.90)
            root = np.array([math.cos(az) * r, 0.0, math.sin(az) * r])
            h = H * (1.0 if i == 0 else rng.uniform(*cfg["low_h_frac"]))
            w = rng.uniform(*cfg["w_base"]) * cfg["low_w_scale"]
            bend = rng.uniform(*cfg["low_bend"]) * (0.72 + 0.50 * (r / max(cfg["spread"], 1e-6)))
            add_grass_blade(prim, rng, root, az, h, bend, w, phases[i], rng.uniform(*cfg["b_range"]),
                            rng.uniform(*cfg["b_tip"]), uv_rect, fold=0.0, n_seg=n_seg)
        metrics = {"blades": n_blades, "blade_segments": list(counts), "seed_stalks": 0, "lod": "low"}
    else:
        n_fold = cfg["folded"][min(variant, len(cfg["folded"]) - 1)]
        n_flat = cfg["flat"][min(variant, len(cfg["flat"]) - 1)]
        n_st = cfg["stalks"][min(variant, len(cfg["stalks"]) - 1)]
        n_blades = n_fold + n_flat
        phases = _stratified_phases(n_blades + n_st, rng)
        az0 = rng.uniform(0.0, TAU)
        for i in range(n_blades):
            az = az0 + (i / n_blades) * TAU + rng.uniform(-0.32, 0.32)
            r = cfg["spread"] * (rng.uniform(0.18, 1.0) ** 0.88)
            root = np.array([math.cos(az) * r, 0.0, math.sin(az) * r])
            h = H if i == 0 else H * rng.uniform(*cfg["h_frac"])
            # first two blades are broader flag blades -> wide card-like silhouette from any view
            w = rng.uniform(*cfg["w_base"]) * (1.18 if i < 2 else 0.95)
            bend = rng.uniform(*cfg["bend"]) * (0.72 + 0.50 * (r / max(cfg["spread"], 1e-6)))
            fold = cfg["fold"] if i < n_fold else 0.0
            add_grass_blade(prim, rng, root, az, h, bend, w, phases[i], rng.uniform(*cfg["b_range"]),
                            rng.uniform(*cfg["b_tip"]), uv_rect, fold=fold, n_seg=3)
        for k in range(n_st):
            # single light seed stalk (tall_1 / dry_1): 3-seg thin strip + 2 diamond spikelets = 9 tris
            az = rng.uniform(0.0, TAU)
            r = rng.uniform(0.0, cfg["spread"] * 0.35)
            root = np.array([math.cos(az) * r, 0.0, math.sin(az) * r])
            add_grass_stalk(prim, rng, root, az, H * rng.uniform(1.02, 1.06), 0.010,
                            phases[n_blades + k], rng.uniform(*cfg["b_range"]),
                            rng.uniform(*cfg["b_tip"]), uv_rect,
                            n_spikelets=2, n_seg=3,
                            spike_len=0.085 if key == "grass_tall" else 0.068, low=False)
        metrics = {"blades": n_blades, "folded": n_fold, "flat": n_flat, "seed_stalks": n_st, "lod": "high"}
    return [prim], metrics


# =============================================================================================
# Axe: oval curved handle along +Y (origin mid-handle), wedge head at +Y with edge toward +Z
# =============================================================================================

AXE_HEAD_Y = 0.332


def gen_axe(rng):
    handle = Prim("Handle")
    head = Prim("AxeHead")

    # ---- handle (Handle material): length 0.753 m from y=-0.375 to y=+0.378, gentle S-curve in Z
    ys = np.array([-0.375, -0.364, -0.330, -0.260, -0.170, -0.060, 0.050, 0.150, 0.240, 0.310, 0.352, 0.378])
    rs = np.array([0.0240, 0.0275, 0.0215, 0.0185, 0.0170, 0.0170, 0.0180, 0.0190, 0.0200, 0.0205, 0.0195, 0.0175])
    zoff = -0.022 * np.sin(PI * (ys + 0.375) / 0.753) + 0.010 * np.sin(TAU * (ys + 0.375) / 0.753)
    pts = np.stack([np.zeros_like(ys), ys, zoff], axis=1)

    def hcol(s):
        return (0.0, 0.0, clamp(0.76 + 0.24 * math.sin(PI * clamp(s))), 1.0)

    add_tube(handle, pts, rs, 9, hcol, phase=0.2, cap_start=True, cap_end=True, aspect_n1=1.40, aspect=1.0)

    # ---- head (AxeHead material): lofted octagonal wedge along +Z, blade plane YZ, cutting edge at +Z
    sections = [
        (-0.052, 0.030, 0.0150),
        (-0.040, 0.033, 0.0180),
        (-0.020, 0.036, 0.0195),
        (0.004, 0.037, 0.0202),
        (0.030, 0.039, 0.0185),
        (0.060, 0.043, 0.0150),
        (0.092, 0.050, 0.0105),
        (0.124, 0.058, 0.0058),
        (0.150, 0.066, 0.0024),
        (0.162, 0.070, 0.0008),
    ]
    P = []
    C = []
    UV = []
    z_min = sections[0][0]
    z_span = sections[-1][0] - z_min
    for (z, hh, ht) in sections:
        ring = [(ht, 0.55 * hh), (0.55 * ht, hh), (-0.55 * ht, hh), (-ht, 0.55 * hh),
                (-ht, -0.55 * hh), (-0.55 * ht, -hh), (0.55 * ht, -hh), (ht, -0.55 * hh)]
        u = (z - z_min) / z_span
        for (x, yr) in ring:
            P.append((x, AXE_HEAD_Y + yr, z))
            C.append((0.0, 0.0, clamp(0.80 + 0.20 * u), 1.0))
            UV.append((u, 0.5 + 0.5 * (yr / hh)))
    ns = len(sections)
    sides = 8
    tris = []
    for k in range(ns - 1):
        for j in range(sides):
            a = k * sides + j
            b = k * sides + (j + 1) % sides
            c = a + sides
            d = b + sides
            tris.append((a, b, c))
            tris.append((b, d, c))
    # poll cap (facing -Z) and edge cap (facing +Z)
    cidx = len(P)
    P.append((0.0, AXE_HEAD_Y, sections[0][0]))
    C.append((0.0, 0.0, 0.80, 1.0))
    UV.append((0.0, 0.5))
    for j in range(sides):
        tris.append((cidx, (j + 1) % sides, j))
    cidx = len(P)
    P.append((0.0, AXE_HEAD_Y, sections[-1][0]))
    C.append((0.0, 0.0, 1.0, 1.0))
    UV.append((1.0, 0.5))
    base = (ns - 1) * sides
    for j in range(sides):
        tris.append((cidx, base + j, base + (j + 1) % sides))
    P = np.array(P, dtype=np.float64)
    tris = np.array(tris)
    N = smooth_normals(P, tris)
    # keep the cutting edge crisp: blend nothing, area-weighted normals are fine on the thin edge
    head.add(P, N, np.array(C), np.array(UV), tris)

    # ---- steel wedge driven into the handle end (part of AxeHead)
    y0, y1 = 0.366, 0.386
    ring = [(math.cos(a) * 0.0058, math.sin(a) * 0.0120) for a in np.arange(8) * (TAU / 8.0)]
    ztop = float(zoff[-1])
    Pw = []
    Cw = []
    UVw = []
    for yy in (y0, y1):
        for (rx, rz) in ring:
            Pw.append((rx, yy, ztop + rz))
            Cw.append((0.0, 0.0, 0.72, 1.0))
            UVw.append((0.03, 0.5))
    tw = []
    for j in range(8):
        a = j
        b = (j + 1) % 8
        c = a + 8
        d = b + 8
        tw.append((a, c, b))
        tw.append((b, c, d))
    ctop = len(Pw)
    Pw.append((0.0, y1, ztop))
    Cw.append((0.0, 0.0, 0.72, 1.0))
    UVw.append((0.03, 0.55))
    cbot = len(Pw)
    Pw.append((0.0, y0, ztop))
    Cw.append((0.0, 0.0, 0.72, 1.0))
    UVw.append((0.03, 0.45))
    for j in range(8):
        tw.append((ctop, 8 + j, 8 + (j + 1) % 8))
        tw.append((cbot, (j + 1) % 8, j))
    Pw = np.array(Pw)
    tw = np.array(tw)
    Nw = smooth_normals(Pw, tw)
    head.add(Pw, Nw, np.array(Cw), np.array(UVw), tw)

    all_prims = [handle, head]
    ymin, ymax = asset_height(all_prims)
    metrics = {"handle_length_m": round(float(ys[-1] - ys[0]), 3), "total_length_m": round(ymax - ymin, 3),
               "blade_edge_m": round(sections[-1][0] - sections[0][0], 3)}
    return all_prims, metrics


# =============================================================================================
# glTF 2.0 export (single node, single mesh, multi-primitive, embedded base64 buffer)
# =============================================================================================

def build_gltf(asset_name, prims, materials, extras=None):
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

    def add_acc(arr, comp, typ, target, normalized=False, minmax=False):
        arr = np.ascontiguousarray(arr)
        v = add_view(arr.tobytes(), target)
        a = {"bufferView": v, "componentType": comp, "count": int(arr.shape[0]), "type": typ}
        if normalized:
            a["normalized"] = True
        if minmax:
            a["min"] = [float(x) for x in arr.min(axis=0)]
            a["max"] = [float(x) for x in arr.max(axis=0)]
        accessors.append(a)
        return len(accessors) - 1

    mat_index = {}
    mats_out = []
    for m in materials:
        mat_index[m["name"]] = len(mats_out)
        mats_out.append(m)

    gprims = []
    tri_stats = {}
    vert_stats = {}
    for prim in prims:
        P, N, C, UV, I = prim.arrays()
        if len(P) == 0:
            raise ValueError(f"{asset_name}: primitive {prim.name} is empty")
        if not (np.isfinite(P).all() and np.isfinite(N).all() and np.isfinite(C).all() and np.isfinite(UV).all()):
            raise ValueError(f"{asset_name}: non-finite vertex data in {prim.name}")
        ln = np.linalg.norm(N, axis=1, keepdims=True)
        N = N / np.maximum(ln, 1e-12)
        C16 = np.round(np.clip(C, 0.0, 1.0) * 65535.0).astype("<u2")
        if len(P) <= 65535:
            idx = I.astype("<u2")
            icomp = COMP_USHORT
        else:
            idx = I.astype("<u4")
            icomp = COMP_UINT
        attrs = {
            "POSITION": add_acc(P.astype("<f4"), COMP_FLOAT, "VEC3", TARGET_ARRAY, minmax=True),
            "NORMAL": add_acc(N.astype("<f4"), COMP_FLOAT, "VEC3", TARGET_ARRAY),
            "COLOR_0": add_acc(C16, COMP_USHORT, "VEC4", TARGET_ARRAY, normalized=True),
            "TEXCOORD_0": add_acc(UV.astype("<f4"), COMP_FLOAT, "VEC2", TARGET_ARRAY),
        }
        ia = add_acc(idx.reshape(-1, 1), icomp, "SCALAR", TARGET_ELEMENT)
        gprims.append({
            "attributes": attrs,
            "indices": ia,
            "material": mat_index[prim.material],
            "mode": 4,
            "extras": {"name": prim.name},
        })
        tri_stats[prim.material] = int(len(I) // 3)
        vert_stats[prim.material] = int(len(P))
    tri_stats["total"] = int(sum(v for k, v in tri_stats.items() if k != "total"))
    vert_stats["total"] = int(sum(v for k, v in vert_stats.items() if k != "total"))
    while len(buf) % 4:
        buf.append(0)
    uri = "data:application/octet-stream;base64," + base64.b64encode(bytes(buf)).decode("ascii")
    doc = {
        "asset": {"version": "2.0", "generator": "ExoWorld gen_vegetation_meshes.py"},
        "scene": 0,
        "scenes": [{"name": asset_name, "nodes": [0]}],
        "nodes": [{"name": asset_name, "mesh": 0}],
        "meshes": [{
            "name": asset_name,
            "primitives": gprims,
            "extras": {"primitive_order": [p.material for p in prims]},
        }],
        "materials": mats_out,
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(buf), "uri": uri}],
    }
    if extras:
        doc["extras"] = extras
    return doc, tri_stats, vert_stats


# =============================================================================================
# Validation (parses the written JSON, decodes buffers, checks accessors, triangles, colours)
# =============================================================================================

def validate_gltf_file(path, category, expect_materials):
    path = Path(path)
    errors = []
    try:
        doc = json.loads(path.read_text(encoding="utf-8"))
    except Exception as ex:  # noqa: BLE001
        return {"ok": False, "errors": [f"invalid JSON: {ex}"]}
    if doc.get("asset", {}).get("version") != "2.0":
        errors.append("asset.version != 2.0")
    bufs = []
    for b in doc.get("buffers", []):
        uri = b.get("uri", "")
        if not uri.startswith("data:"):
            errors.append("buffer is not embedded")
            bufs.append(b"")
            continue
        raw = base64.b64decode(uri.split(",", 1)[1])
        if len(raw) != b.get("byteLength"):
            errors.append(f"buffer byteLength {b.get('byteLength')} != decoded {len(raw)}")
        bufs.append(raw)
    views = doc.get("bufferViews", [])
    accessors = doc.get("accessors", [])
    mats = [m.get("name") for m in doc.get("materials", [])]
    arrays = []
    for ai, a in enumerate(accessors):
        try:
            bv = views[a["bufferView"]]
            ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
            dt = {COMP_FLOAT: "<f4", COMP_USHORT: "<u2", COMP_UINT: "<u4"}[a["componentType"]]
            itemsize = np.dtype(dt).itemsize * ncomp
            start = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
            if start + a["count"] * itemsize > bv.get("byteOffset", 0) + bv["byteLength"]:
                errors.append(f"accessor {ai} overruns bufferView")
            if start + a["count"] * itemsize > len(bufs[bv["buffer"]]):
                errors.append(f"accessor {ai} overruns buffer")
                arrays.append(None)
                continue
            arr = np.frombuffer(bufs[bv["buffer"]], dtype=dt, count=a["count"] * ncomp, offset=start).reshape(a["count"], ncomp)
            if a["componentType"] == COMP_FLOAT and len(arr) and not np.isfinite(arr).all():
                errors.append(f"accessor {ai} contains NaN/Inf")
            arrays.append(arr)
        except Exception as ex:  # noqa: BLE001
            errors.append(f"accessor {ai}: {ex}")
            arrays.append(None)

    tris_total = 0
    mats_info = {}
    mat_names = []
    P_all = []
    C_all = []
    bmin = np.array([1e9, 1e9, 1e9])
    bmax = np.array([-1e9, -1e9, -1e9])
    for mesh in doc.get("meshes", []):
        for p in mesh.get("primitives", []):
            at = p.get("attributes", {})
            for req in ("POSITION", "NORMAL", "COLOR_0", "TEXCOORD_0"):
                if req not in at:
                    errors.append(f"missing attribute {req}")
            mi = p.get("material", -1)
            mname = mats[mi] if 0 <= mi < len(mats) else f"?{mi}"
            mat_names.append(mname)
            if any(x is None for x in (arrays[at["POSITION"]], arrays[at["NORMAL"]], arrays[at["COLOR_0"]],
                                       arrays[at["TEXCOORD_0"]], arrays[p["indices"]])):
                errors.append(f"{mname}: unreadable accessor")
                continue
            P = arrays[at["POSITION"]].astype(np.float64)
            Nn = arrays[at["NORMAL"]].astype(np.float64)
            Cc = arrays[at["COLOR_0"]].astype(np.float64) / 65535.0
            UV = arrays[at["TEXCOORD_0"]].astype(np.float64)
            I = arrays[p["indices"]].reshape(-1).astype(np.int64)
            nv = len(P)
            for k in at:
                if arrays[at[k]] is None or len(arrays[at[k]]) != nv:
                    errors.append(f"{mname}: attribute {k} count mismatch")
            if len(I) % 3 != 0:
                errors.append(f"{mname}: index count {len(I)} not a multiple of 3")
            if len(I) and (int(I.min()) < 0 or int(I.max()) >= nv):
                errors.append(f"{mname}: index out of range")
            nl = np.linalg.norm(Nn, axis=1)
            if len(Nn) and float(np.abs(nl - 1.0).max()) > 0.02:
                errors.append(f"{mname}: non-unit normals (max dev {float(np.abs(nl - 1.0).max()):.4f})")
            if len(UV) and (float(UV.min()) < -1e-4 or float(UV.max()) > 1.0001):
                errors.append(f"{mname}: UV outside 0..1")
            if len(Cc) and (float(Cc.min()) < -1e-4 or float(Cc.max()) > 1.0001):
                errors.append(f"{mname}: colour outside 0..1")
            tri = I.reshape(-1, 3)
            v0, v1, v2 = P[tri[:, 0]], P[tri[:, 1]], P[tri[:, 2]]
            cr = np.cross(v1 - v0, v2 - v0)
            ar = np.linalg.norm(cr, axis=1)
            degen = int((ar < 1e-11).sum())
            if degen:
                errors.append(f"{mname}: {degen} degenerate triangles")
            vn = Nn[tri[:, 0]] + Nn[tri[:, 1]] + Nn[tri[:, 2]]
            agree = float((np.einsum("ij,ij->i", cr, vn) > 0).mean()) if len(tri) else 0.0
            mats_info[mname] = {
                "triangles": int(len(tri)),
                "vertices": int(nv),
                "degenerate_triangles": degen,
                "winding_agreement": round(agree, 4),
                "primitives": 1,
            }
            tris_total += len(tri)
            P_all.append(P)
            C_all.append(Cc)
            bmin = np.minimum(bmin, P.min(axis=0))
            bmax = np.maximum(bmax, P.max(axis=0))

    if mat_names != list(expect_materials):
        errors.append(f"materials {mat_names} != expected {list(expect_materials)}")
    lo, hi = BUDGETS[category]
    if not (lo <= tris_total <= hi):
        errors.append(f"triangles {tris_total} outside budget [{lo}, {hi}]")
    verts_total = int(sum(m["vertices"] for m in mats_info.values()))
    vmax = VERT_BUDGETS.get(category)
    if vmax is not None and verts_total > vmax:
        errors.append(f"vertices {verts_total} exceed budget <= {vmax}")
    if not P_all:
        errors.append("no geometry")
        return {"ok": False, "errors": errors}
    P_all = np.concatenate(P_all)
    C_all = np.concatenate(C_all)
    ymax = float(P_all[:, 1].max())
    if category != "axe":
        if float(P_all[:, 1].min()) < -0.09:
            errors.append(f"geometry extends too far below ground (min y {float(P_all[:, 1].min()):.3f})")
        if ymax <= 0.05:
            errors.append("degenerate height")
    else:
        # axe: origin must sit near mid-handle and the cutting edge must point toward +Z
        ymin = float(P_all[:, 1].min())
        if abs(ymin + ymax) > 0.06:
            errors.append(f"axe origin not at mid-handle (y range {ymin:.3f}..{ymax:.3f})")
        if float(P_all[:, 2].max()) < 0.12 or float(P_all[:, 2].min()) > -0.03:
            errors.append("axe head is not pointing toward +Z")
    # ground-contact slice (within 8 mm of y=0): trunk/stem base rings and root tips only
    base_mask = P_all[:, 1] < 0.008

    if category.startswith("tree") or category.startswith("shrub"):
        if float(P_all[:, 1].min()) > 0.02:
            errors.append(f"base not at y=0 (min y {float(P_all[:, 1].min()):.3f})")
        if base_mask.any() and float(C_all[base_mask, 0].max()) > 0.06:
            errors.append(f"sway mask R at base is {float(C_all[base_mask, 0].max()):.3f} (expected ~0)")
        if float(C_all[:, 0].max()) < 0.95:
            errors.append("sway mask R never reaches 1")
        if float(C_all[:, 1].min()) > 0.10 or float(C_all[:, 1].max()) < 0.80:
            errors.append("flutter mask G does not span trunk (0) to foliage (~1)")
        if float(C_all[:, 2].min()) < 0.54 or float(C_all[:, 2].max()) > 1.0001:
            errors.append(f"AO mask B outside 0.55..1.0 ({float(C_all[:, 2].min()):.3f}..{float(C_all[:, 2].max()):.3f})")
    elif category.startswith("grass"):
        if float(C_all[:, 0].min()) > 0.02 or float(C_all[:, 0].max()) < 0.98:
            errors.append("grass height mask R does not span 0..1")
        if float(C_all[:, 1].max() - C_all[:, 1].min()) < 0.6:
            errors.append("grass phase mask G has too little variation")
        if float(C_all[:, 2].max() - C_all[:, 2].min()) < 0.10:
            errors.append("grass colour variation mask B has too little variation")

    footprint = float(np.max(np.hypot(P_all[:, 0], P_all[:, 2])))
    return {
        "ok": len(errors) == 0,
        "errors": errors,
        "triangles_total": int(tris_total),
        "vertices_total": verts_total,
        "triangles": mats_info,
        "min_m": [round(float(x), 4) for x in bmin],
        "max_m": [round(float(x), 4) for x in bmax],
        "height_m": round(float(bmax[1] - min(0.0, float(bmin[1]))), 4),
        "max_y_m": round(ymax, 4),
        "footprint_radius_m": round(footprint, 4),
        "size_bytes": int(path.stat().st_size),
    }


# =============================================================================================
# Materials, job table, manifest, main
# =============================================================================================

BARK_COLORS = {
    "spruce": (0.29, 0.21, 0.15), "fir": (0.27, 0.20, 0.15), "pine": (0.42, 0.26, 0.16),
    "birch": (0.78, 0.76, 0.70), "oak": (0.31, 0.24, 0.18), "beech": (0.42, 0.40, 0.36),
    "shrub_low": (0.33, 0.25, 0.18), "shrub_thicket": (0.30, 0.23, 0.17), "shrub_tall": (0.34, 0.26, 0.19),
    "shrub_broad": (0.31, 0.24, 0.17),
}
FOL_COLORS = {
    "spruce": (0.13, 0.25, 0.15), "fir": (0.11, 0.24, 0.13), "pine": (0.16, 0.28, 0.14),
    "birch": (0.34, 0.46, 0.16), "oak": (0.20, 0.34, 0.13), "beech": (0.22, 0.38, 0.14),
    "shrub_low": (0.24, 0.38, 0.15), "shrub_thicket": (0.20, 0.36, 0.14), "shrub_tall": (0.22, 0.36, 0.15),
    "shrub_broad": (0.23, 0.40, 0.15), "grass_meadow": (0.30, 0.46, 0.16), "grass_tall": (0.28, 0.44, 0.15),
    "grass_dry": (0.62, 0.56, 0.30),
}


def _mat(name, color, rough, metal, double):
    return {
        "name": name,
        "pbrMetallicRoughness": {
            "baseColorFactor": [round(float(c), 4) for c in color] + [1.0],
            "metallicFactor": float(metal),
            "roughnessFactor": float(rough),
        },
        "doubleSided": bool(double),
    }


def make_materials(kind, key):
    if kind == "axe":
        return [
            _mat("Handle", (0.42, 0.28, 0.16), 0.72, 0.0, False),
            _mat("AxeHead", (0.52, 0.53, 0.56), 0.38, 0.9, False),
        ]
    fol = FOL_COLORS[key]
    if kind == "grass":
        return [_mat("Foliage", fol, 0.80, 0.0, True)]
    bark = BARK_COLORS.get(key, BARK_COLORS["shrub_low"])
    return [_mat("Bark", bark, 0.92, 0.0, False), _mat("Foliage", fol, 0.78, 0.0, True)]


def build_jobs():
    jobs = []
    prefixes = {"tree": "Tree", "shrub": "Shrub", "grass": "Grass"}
    for key, sp in TREE_SPECIES.items():
        kind = sp["kind"]
        prefix = prefixes[kind]
        mats = ["Bark", "Foliage"] if kind != "grass" else ["Foliage"]
        for v in range(sp["variants"]):
            asset = f"SM_{prefix}_{key}_{v}"
            jobs.append({"file": asset + ".gltf", "asset": asset, "kind": kind, "key": key, "species": key,
                         "variant": v, "lod": "detailed", "category": f"{kind}_detailed", "materials": mats})
        asset = f"SM_{prefix}_{key}_lod"
        jobs.append({"file": asset + ".gltf", "asset": asset, "kind": kind, "key": key, "species": key,
                     "variant": None, "lod": "lod", "category": f"{kind}_lod", "materials": mats})
    jobs.append({"file": "SM_Axe.gltf", "asset": "SM_Axe", "kind": "axe", "key": None, "species": None,
                 "variant": None, "lod": None, "category": "axe", "materials": ["Handle", "AxeHead"]})
    return jobs


def generate_job(job):
    rng = random.Random(seed_for(job["asset"]))
    kind = job["kind"]
    key = job["key"]
    if kind == "axe":
        return gen_axe(rng)
    if job["lod"] == "lod":
        if kind == "tree":
            return gen_tree_lod(key, rng)
        if kind == "shrub":
            return gen_shrub_lod(key, rng)
        return gen_grass(key, 0, rng, low=True)
    if kind == "tree":
        return gen_tree(key, job["variant"], rng)
    if kind == "shrub":
        return gen_shrub(key, job["variant"], rng)
    return gen_grass(key, job["variant"], rng, low=False)


def _scale_range(key, height_cm):
    hmin, hmax = TREE_SPECIES[key]["height_cm"]
    if height_cm <= 1e-6:
        return [1.0, 1.0]
    return [round(hmin / height_cm, 3), round(hmax / height_cm, 3)]


def build_manifest(jobs, validations, out_dir, gen_metrics=None):
    gen_metrics = gen_metrics or {}
    assets = []
    for job in jobs:
        v = validations.get(job["file"])
        if not v or not v.get("ok"):
            continue
        key = job["species"]
        # vegetation grows from y=0 (height = highest vertex); the axe is centred on its grip
        h_m = (v["max_m"][1] - v["min_m"][1]) if job["kind"] == "axe" else v["max_y_m"]
        h_cm = round(h_m * 100.0, 1)
        entry = {
            "file": job["file"],
            "asset": job["asset"],
            "kind": job["kind"],
            "species": key,
            "variant": job["variant"],
            "lod": job["lod"],
            "category": job["category"],
            "materials": list(job["materials"]),
            "triangles": {m: v["triangles"][m]["triangles"] for m in job["materials"]},
            "triangles_total": v["triangles_total"],
            "vertices": {m: v["triangles"][m]["vertices"] for m in job["materials"]},
            "vertices_total": v.get("vertices_total", sum(v["triangles"][m]["vertices"] for m in job["materials"])),
            "height_m": round(h_m, 3),
            "height_cm_ue": h_cm,
            "footprint_radius_m": round(v["footprint_radius_m"], 3),
            "bounds_min_m": v["min_m"],
            "bounds_max_m": v["max_m"],
            "seed": seed_for(job["asset"]),
            "size_bytes": v["size_bytes"],
            "winding_agreement": {m: v["triangles"][m]["winding_agreement"] for m in job["materials"]},
        }
        if job["file"] in gen_metrics:
            entry["generation"] = gen_metrics[job["file"]]
        if key is not None:
            entry["suggested_scale_range"] = _scale_range(key, v["max_y_m"] * 100.0)
        assets.append(entry)

    species_out = {}
    for key, sp in TREE_SPECIES.items():
        det = sorted([a for a in assets if a["species"] == key and a["lod"] == "detailed"], key=lambda a: a["variant"])
        low = [a for a in assets if a["species"] == key and a["lod"] == "lod"]
        if not det:
            continue
        nominal_cm = det[0]["height_cm_ue"] if sp["kind"] != "grass" else max(a["height_cm_ue"] for a in det)
        hmin, hmax = sp["height_cm"]
        species_out[key] = {
            "kind": sp["kind"],
            "world_height_cm": [hmin, hmax],
            "world_radius_cm": list(sp["radius_cm"]),
            "nominal_height_m": round(nominal_cm / 100.0, 3),
            "nominal_height_cm_ue": nominal_cm,
            "suggested_scale_range": [round(hmin / nominal_cm, 3), round(hmax / nominal_cm, 3)],
            "detailed": [{
                "variant": a["variant"], "file": a["file"], "asset": a["asset"],
                "triangles": a["triangles_total"], "height_cm_ue": a["height_cm_ue"],
                "scale_range": a["suggested_scale_range"],
            } for a in det],
            "low": [{
                "file": a["file"], "asset": a["asset"], "triangles": a["triangles_total"],
                "height_cm_ue": a["height_cm_ue"],
            } for a in low],
        }

    prefix = "/Game/Meshes/Vegetation/"
    rms = {"version": 1, "trees": {}, "shrubs": {}, "grass": {}}
    bucket_names = {"tree": "trees", "shrub": "shrubs", "grass": "grass"}
    for key, sp in TREE_SPECIES.items():
        det = sorted([a for a in assets if a["species"] == key and a["lod"] == "detailed"], key=lambda a: a["variant"])
        low = [a for a in assets if a["species"] == key and a["lod"] == "lod"]
        if not det:
            continue
        rms[bucket_names[sp["kind"]]][key] = {
            "detailed": [{"mesh": prefix + a["asset"], "ground_offset_cm": 0.0} for a in det],
            "low": [{"mesh": prefix + a["asset"], "ground_offset_cm": 0.0} for a in low],
        }

    axe = next((a for a in assets if a["kind"] == "axe"), None)
    manifest = {
        "version": 1,
        "revision": 4,
        "generator": "Scripts/vegetation/gen_vegetation_meshes.py",
        "description": "Procedural vegetation + axe meshes (glTF 2.0, embedded buffers). Rev 3 trees (detailed crowns with 3D rosette leaf clusters + outward-blended normals, low-LOD 3D volumetric foliage puffs) unchanged; Stage 3.1 rev 4: grass clumps rebuilt much lighter (detailed 40-69 tris / 44-75 verts, low LOD 9-11 tris / 15-17 verts, wider card-like blades, same UV patches + vertex colour contract + heights) (trees: variants 0,1,2 + lod; import uses 0,1 + lod).",
        "units": "glTF metres, +Y up. Unreal Interchange glTF import converts 1 unit -> 100 cm and Y-up -> Z-up.",
        "mesh_path_prefix": prefix,
        "mesh_layout": {
            "nodes": 1,
            "meshes": 1,
            "primitives": "one primitive per material, in material order: Bark(0), Foliage(1); Handle(0), AxeHead(1); Foliage(0)",
            "attributes": ["POSITION", "NORMAL", "COLOR_0 (RGBA u16 normalized)", "TEXCOORD_0"],
            "ground_offset_cm": 0.0,
        },
        "vertex_color_contract": {
            "tree_shrub": {"R": "sway weight 0 at base -> 1 at top / branch tips", "G": "flutter weight 0 on trunk -> ~1 on leaves/needles/cards",
                           "B": "ambient occlusion 0.55..1.0", "A": "1"},
            "grass": {"R": "height / bend weight 0 at root -> 1 at tip (HLSL_GRASS_WPO tip weight)",
                      "G": "per-blade variation / flutter phase ~0.04..0.96, stratified across blades (M_ExoGrass colour variation)",
                      "B": "blade shade / AO + colour variation: darker at root (0.64..0.90) -> brighter at tip (0.86..1.0) (M_ExoGrass AO / AO-albedo)",
                      "A": "1"},
            "axe": {"R": "0", "G": "0", "B": "shading/AO factor 0.72..1.0", "A": "1"},
        },
        "grass_uv_regions": GRASS_UV_REGIONS,
        "axe": {
            "file": "SM_Axe.gltf", "asset": "SM_Axe",
            "orientation": "handle along +Y (head at +Y end), cutting edge faces +Z, blade plane = YZ, origin at mid-handle (grip)",
            "length_m": (round(axe["bounds_max_m"][1] - axe["bounds_min_m"][1], 3) if axe else None),
            "triangles": (axe["triangles_total"] if axe else None),
        },
        "assets": assets,
        "species": species_out,
        "render_manifest_snippet": rms,
        "notes": [
            "Agent 6 imports each .gltf into /Game/Meshes/Vegetation/<asset> and builds materials from the vertex colour masks.",
            "render_manifest_snippet can be merged/written to Content/Vegetation/render_manifest.json if the CC0 assets are not used for a species.",
            "Low LOD foliage (rev 3) uses 3D volumetric puffs: 6 cards on 6 differently oriented planes (3 orthogonal + 3 diagonal of a uniform random SO(3) rotation) = 12 tris per puff, UV 0..1 full tile, vertex normals = 68% puff-outward + 32% crown-outward; outer-shell puffs are brighter, interior filler puffs darker (AO in vertex colour B).",
            "Detailed foliage (rev 3): broadleaf leaf quads are 40-42% paired into crossed 3D rosettes (second quad rolled 55-95 deg around the leaf axis), vertex normals blended 58% crown-outward; conifer needles are 0.50 outward-normal blended with 30% rolled companion needles.",
            "Grass clumps are procedural (Stage 3.1 rev 4, light): UV0 maps every blade/quad into the opaque grass patch listed in grass_uv_regions for the species MI diffuse texture; M_ExoGrass reads VC.G as variation, VC.B as shade/AO, VC.R as bend weight. Detailed: 40-69 tris / 44-75 verts; low LOD: 9-11 tris / 15-17 verts; wider card-like blades keep the tuft silhouette. Vertex counts are in vertices_total per asset.",
            "Tree gameplay/chop note: visual trunk radius at 120/140/160 cm is recorded per tree asset in generation.trunk_r_cm_120/140/160 (Bark mesh is a clean closed tube above the low root flare).",
        ],
    }
    (out_dir / "manifest_generated.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return manifest


def print_summary(jobs, validations):
    print("")
    hdr = f"{'asset':<26} {'category':<15} {'tris':>6} {'tris(B/F)':>13} {'height_cm':>9} {'size_kB':>8}  status"
    print(hdr)
    print("-" * len(hdr))
    tot_tris = 0
    tot_bytes = 0
    n_ok = 0
    for job in jobs:
        v = validations.get(job["file"])
        if not v:
            print(f"{job['asset']:<26} {job['category']:<15} {'-':>6} {'-':>13} {'-':>9} {'-':>8}  MISSING")
            continue
        if job["category"] == "axe":
            bf = str(v["triangles_total"])
        elif len(job["materials"]) == 2:
            bf = f"{v['triangles'][job['materials'][0]]['triangles']}/{v['triangles'][job['materials'][1]]['triangles']}"
        else:
            bf = str(v["triangles_total"])
        status = "OK" if v["ok"] else "FAIL: " + "; ".join(v["errors"][:2])
        h_cm = (v["max_m"][1] - v["min_m"][1]) * 100.0 if job["category"] == "axe" else v["max_y_m"] * 100.0
        print(f"{job['asset']:<26} {job['category']:<15} {v['triangles_total']:>6} {bf:>13} {h_cm:>9.1f} {v['size_bytes'] / 1024.0:>8.1f}  {status}")
        tot_tris += v["triangles_total"]
        tot_bytes += v["size_bytes"]
        n_ok += 1 if v["ok"] else 0
    print("-" * len(hdr))
    print(f"{'TOTAL':<26} {len(jobs)} jobs        {tot_tris:>6} {'':>13} {'':>9} {tot_bytes / (1024.0 * 1024.0):>7.2f}M  {n_ok}/{len(jobs)} valid")
    return n_ok == len(jobs)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Generate ExoWorld procedural fallback vegetation glTF meshes.")
    ap.add_argument("--out", default=str(DEFAULT_OUT), help="output directory (default: SourceArt/Vegetation/Generated)")
    ap.add_argument("--only", default="all", choices=["all", "tree", "shrub", "grass", "axe"], help="regenerate only one asset group")
    ap.add_argument("--validate-only", action="store_true", help="do not regenerate; only validate existing files + rebuild manifest")
    args = ap.parse_args(argv)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    jobs = build_jobs()
    t0 = time.time()
    made = 0
    gen_metrics = {}
    if not args.validate_only:
        for job in jobs:
            if args.only != "all" and job["kind"] != args.only:
                continue
            t_job = time.time()
            prims, metrics = generate_job(job)
            # keep manifest generation metrics JSON-clean (rounded floats)
            metrics = {k: (round(v, 4) if isinstance(v, float) else v) for k, v in metrics.items()}
            gen_metrics[job["file"]] = metrics
            mats = make_materials(job["kind"], job["key"])
            extras = {
                "species": job["species"], "variant": job["variant"], "lod": job["lod"], "kind": job["kind"],
                "generator": "ExoWorld gen_vegetation_meshes.py", "seed": seed_for(job["asset"]),
                "metrics": metrics,
            }
            doc, tri_stats, vert_stats = build_gltf(job["asset"], prims, mats, extras=extras)
            (out_dir / job["file"]).write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
            made += 1
            print(f"[gen] {job['asset']:<26} {tri_stats['total']:>6} tris  {time.time() - t_job:5.2f}s  {json.dumps(metrics)}")

    validations = {}
    for job in jobs:
        path = out_dir / job["file"]
        if path.exists():
            validations[job["file"]] = validate_gltf_file(path, job["category"], job["materials"])
        else:
            validations[job["file"]] = None
    all_ok = print_summary(jobs, validations)
    # keep generation metrics from a previous manifest for assets that were not regenerated now
    merged_metrics = {}
    prev_path = out_dir / "manifest_generated.json"
    if prev_path.exists():
        try:
            for a in json.loads(prev_path.read_text(encoding="utf-8")).get("assets", []):
                if isinstance(a, dict) and "generation" in a and "file" in a:
                    merged_metrics[a["file"]] = a["generation"]
        except Exception:  # noqa: BLE001
            pass
    merged_metrics.update(gen_metrics)
    manifest = build_manifest(jobs, validations, out_dir, merged_metrics)
    n_assets = len(manifest["assets"])
    total_mb = sum(a["size_bytes"] for a in manifest["assets"]) / (1024.0 * 1024.0)
    print(f"[manifest] {out_dir / 'manifest_generated.json'}  assets={n_assets}  total={total_mb:.2f} MB")
    for job in jobs:
        v = validations.get(job["file"])
        if v and not v["ok"]:
            print(f"[INVALID] {job['file']}: " + " | ".join(v["errors"]))
    ok = bool(all_ok and n_assets == len(jobs))
    marker_path = out_dir / ".gen_v4_ready"
    if ok and not args.validate_only and args.only == "all":
        marker = {
            "ready": True,
            "stage": "3.1",
            "revision": 4,
            "assets": n_assets,
            "files": len(jobs),
            "total_triangles": int(sum(v["triangles_total"] for v in validations.values() if v)),
            "total_mb": round(total_mb, 2),
            "changes": "rev4 (Stage 3.1 perf): grass clumps rebuilt light - detailed 40-69 tris / 44-75 verts, low LOD 9-11 tris / 15-17 verts, wider card-like blades, same UV patches/vertex colours/heights; trees/shrubs/axe unchanged from rev3",
            "generator": "Scripts/vegetation/gen_vegetation_meshes.py",
            "generated_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        }
        marker_path.write_text(json.dumps(marker, indent=2), encoding="utf-8")
        print(f"[marker] {marker_path} written ({n_assets} assets valid)")
    print(f"[done] generated={made} validated={n_assets}/{len(jobs)} elapsed={time.time() - t0:.1f}s ok={ok}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
