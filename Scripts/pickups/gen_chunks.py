#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent PICKUPS) - procedural rock-chunk pickup meshes (glTF 2.0).

Pure Python + numpy, deterministic. Writes self-contained glTF 2.0 files (embedded base64 buffer) to
SourceArt/Pickups/Generated/ plus manifest_chunks.json.

Meshes (10), all ~14-26 cm wide, pivot at bottom-centre (z = 0 at the base, centred on X/Y), 250-900 tris:
  SM_Chunk_soil          dark soil clod with grass tufts (Soil + Moss)
  SM_Chunk_sand          soft sand mound with a few pebbles (Sand + StoneB)
  SM_Chunk_stone         grey rock chunk (StoneA + StoneC)
  SM_Chunk_iron_ore      dark rock with rusty iron veins + nuggets (StoneC + Ore_Iron)
  SM_Chunk_copper_ore    rock with green/orange copper veins + nuggets (StoneB + Ore_CopperGreen + Ore_CopperOrange)
  SM_Chunk_gold_ore      pale rock with gold veins + nuggets (StoneA + Ore_Gold)
  SM_Chunk_silver_ore    dark rock with silvery veins + nuggets (StoneC + Ore_Silver)
  SM_Chunk_uranium_ore   dark rock with glowing green uranium crystals (StoneC + Ore_Uranium)
  SM_Chunk_cobalt_ore    dark rock with blue cobalt crystals (StoneC + Ore_Cobalt)
  SM_Chunk_philonite_ore dark rock with violet philonite crystals (StoneC + Ore_Philonite)

Authoring space (cm): +X right, +Y forward, +Z up; glTF export maps authoring cm (x, y, z) -> glTF m (x, z, y) / 100
and swaps triangle winding (same convention as Scripts/rocks/gen_loose_rocks.py).

Usage: python Scripts/pickups/gen_chunks.py [--out DIR]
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
DEFAULT_OUT = ROOT / "SourceArt" / "Pickups" / "Generated"

# Material slot names (== glTF material names == MI mapping in Scripts/pickups/import_pickups.py)
SLOT_PREVIEW = {
    "StoneA": ((0.42, 0.42, 0.44), 0.0, 0.86),
    "StoneB": ((0.47, 0.42, 0.36), 0.0, 0.88),
    "StoneC": ((0.27, 0.28, 0.31), 0.0, 0.80),
    "Moss": ((0.16, 0.27, 0.08), 0.0, 0.95),
    "Soil": ((0.24, 0.17, 0.11), 0.0, 0.96),
    "Sand": ((0.72, 0.62, 0.42), 0.0, 0.95),
    "Ore_Iron": ((0.72, 0.33, 0.18), 0.0, 0.70),
    "Ore_CopperGreen": ((0.18, 0.62, 0.48), 0.0, 0.62),
    "Ore_CopperOrange": ((0.80, 0.42, 0.16), 0.0, 0.60),
    "Ore_Gold": ((0.95, 0.72, 0.18), 0.0, 0.40),
    "Ore_Silver": ((0.80, 0.84, 0.90), 0.0, 0.42),
    "Ore_Uranium": ((0.30, 0.95, 0.22), 0.0, 0.55),
    "Ore_Cobalt": ((0.16, 0.36, 0.92), 0.0, 0.50),
    "Ore_Philonite": ((0.68, 0.28, 0.95), 0.0, 0.48),
}

# Chunk specs.
# kind: rock | clod | mound
# ore: list of (slot, patch_fraction, nugget_count, shape) with shape in {"nugget", "crystal", "none"}.
VARIANTS = [
    dict(id="soil", seed=70101, kind="clod", width=17.5, height=12.0, host="Soil", second=None, second_from=0.0,
         moss=0.30, tufts=5, pebbles=0, ore=[], desc="Dark soil clod with grass tufts"),
    dict(id="sand", seed=70202, kind="mound", width=20.0, height=10.5, host="Sand", second=None, second_from=0.0,
         moss=0.0, tufts=0, pebbles=3, ore=[], desc="Soft sand mound with a few pebbles"),
    dict(id="stone", seed=70303, kind="rock", width=18.5, height=13.0, host="StoneA", second="StoneC", second_from=0.0,
         moss=0.0, tufts=0, pebbles=0, ore=[], desc="Grey rock chunk"),
    dict(id="iron_ore", seed=70404, kind="rock", width=19.5, height=13.5, host="StoneC", second=None, second_from=0.0,
         ore=[("Ore_Iron", 0.27, 3, "nugget")], desc="Dark rock with rusty iron veins and nuggets"),
    dict(id="copper_ore", seed=70505, kind="rock", width=18.5, height=14.0, host="StoneB", second=None, second_from=0.0,
         ore=[("Ore_CopperGreen", 0.17, 2, "nugget"), ("Ore_CopperOrange", 0.11, 2, "nugget")],
         desc="Rock with green and orange copper veins"),
    dict(id="gold_ore", seed=70606, kind="rock", width=17.0, height=12.5, host="StoneA", second=None, second_from=0.0,
         ore=[("Ore_Gold", 0.15, 4, "nugget")], desc="Pale rock with gold veins and nuggets"),
    dict(id="silver_ore", seed=70707, kind="rock", width=18.0, height=13.0, host="StoneC", second=None, second_from=0.0,
         ore=[("Ore_Silver", 0.23, 2, "nugget")], desc="Dark rock with silvery veins and nuggets"),
    dict(id="uranium_ore", seed=70808, kind="rock", width=19.0, height=14.5, host="StoneC", second=None, second_from=0.0,
         ore=[("Ore_Uranium", 0.20, 5, "crystal")], desc="Dark rock with glowing green uranium crystals"),
    dict(id="cobalt_ore", seed=70909, kind="rock", width=18.5, height=13.5, host="StoneC", second=None, second_from=0.0,
         ore=[("Ore_Cobalt", 0.19, 6, "crystal")], desc="Dark rock with blue cobalt crystals"),
    dict(id="philonite_ore", seed=71010, kind="rock", width=18.0, height=15.0, host="StoneC", second=None, second_from=0.0,
         ore=[("Ore_Philonite", 0.18, 5, "crystal")], desc="Dark rock with violet philonite crystals"),
]


# =============================================================================================
# Deterministic noise
# =============================================================================================

def hash_u32(a):
    a = a.astype(np.int64) & 0xFFFFFFFF
    a = (a ^ (a >> 16)) * 0x45D9F3B & 0xFFFFFFFF
    a = (a ^ (a >> 16)) * 0x45D9F3B & 0xFFFFFFFF
    a = a ^ (a >> 16)
    return a & 0xFFFFFFFF


def hash3(ix, iy, iz, seed):
    n = (ix.astype(np.int64) * 374761393 + iy.astype(np.int64) * 668265263 + iz.astype(np.int64) * 1274126177 + int(seed) * 144665) & 0xFFFFFFFF
    return (hash_u32(n) & 0xFFFFFF) / float(0xFFFFFF)


def value_noise3(p, seed=0):
    p = np.asarray(p, float)
    i = np.floor(p).astype(np.int64)
    f = p - i
    u = f * f * (3.0 - 2.0 * f)
    res = np.zeros(len(p), float)
    for dx in (0, 1):
        wx = u[:, 0] if dx else 1.0 - u[:, 0]
        for dy in (0, 1):
            wy = u[:, 1] if dy else 1.0 - u[:, 1]
            for dz in (0, 1):
                wz = u[:, 2] if dz else 1.0 - u[:, 2]
                res += wx * wy * wz * hash3(i[:, 0] + dx, i[:, 1] + dy, i[:, 2] + dz, seed)
    return res


def fbm3(p, seed, octaves=3):
    p = np.asarray(p, float)
    out = np.zeros(len(p), float)
    amp = 1.0
    total = 0.0
    freq = 1.0
    for o in range(octaves):
        out += amp * (value_noise3(p * freq + 17.3 * o, seed + 31 * o) * 2.0 - 1.0)
        total += amp
        amp *= 0.5
        freq *= 2.07
    return out / total


# =============================================================================================
# Icosphere
# =============================================================================================

def icosahedron():
    t = (1.0 + math.sqrt(5.0)) / 2.0
    v = np.array([
        [-1, t, 0], [1, t, 0], [-1, -t, 0], [1, -t, 0],
        [0, -1, t], [0, 1, t], [0, -1, -t], [0, 1, -t],
        [t, 0, -1], [t, 0, 1], [-t, 0, -1], [-t, 0, 1],
    ], float)
    f = np.array([
        [0, 11, 5], [0, 5, 1], [0, 1, 7], [0, 7, 10], [0, 10, 11],
        [1, 5, 9], [5, 11, 4], [11, 10, 2], [10, 7, 6], [7, 1, 8],
        [3, 9, 4], [3, 4, 2], [3, 2, 6], [3, 6, 8], [3, 8, 9],
        [4, 9, 5], [2, 4, 11], [6, 2, 10], [8, 6, 7], [9, 8, 1],
    ], int)
    v /= np.linalg.norm(v, axis=1, keepdims=True)
    for i in range(len(f)):
        a, b, c = f[i]
        if np.dot(np.cross(v[b] - v[a], v[c] - v[a]), v[a] + v[b] + v[c]) < 0:
            f[i] = [a, c, b]
    return v, f


def subdivide(v, f):
    verts = [tuple(p) for p in v]
    cache = {}
    new_faces = []

    def mid(a, b):
        key = (a, b) if a < b else (b, a)
        if key not in cache:
            m = np.array(verts[a]) + np.array(verts[b])
            m /= np.linalg.norm(m)
            cache[key] = len(verts)
            verts.append(tuple(m))
        return cache[key]

    for a, b, c in f:
        ab, bc, ca = mid(a, b), mid(b, c), mid(c, a)
        new_faces += [[a, ab, ca], [b, bc, ab], [c, ca, bc], [ab, bc, ca]]
    return np.array(verts, float), np.array(new_faces, int)


def basis_from_axis(axis):
    a = np.asarray(axis, float)
    a = a / max(np.linalg.norm(a), 1e-9)
    ref = np.array([0.0, 0.0, 1.0]) if abs(a[2]) < 0.9 else np.array([1.0, 0.0, 0.0])
    u = np.cross(a, ref)
    u /= max(np.linalg.norm(u), 1e-9)
    v = np.cross(a, u)
    return u, v, a


def tri_entry(slot, a, b, c, centre):
    """One flat-shaded triangle oriented CCW seen from outside (away from `centre`)."""
    a, b, c = np.asarray(a, float), np.asarray(b, float), np.asarray(c, float)
    n = np.cross(b - a, c - a)
    ln = np.linalg.norm(n)
    if ln < 1e-9:
        return None
    n = n / ln
    cen = (a + b + c) / 3.0
    if np.dot(n, cen - np.asarray(centre, float)) < 0.0:
        b, c = c, b
        n = -n
    P = np.stack([a, b, c])
    N = np.stack([n, n, n])
    UV = np.array([[0.0, 0.0], [1.0, 0.0], [0.5, 1.0]], float)
    return (slot, P, N, UV)


# =============================================================================================
# Chunk builder
# =============================================================================================

def build_chunk(spec):
    rng = np.random.default_rng(spec["seed"])
    seed = spec["seed"]
    v0, f = icosahedron()
    v0, f = subdivide(v0, f)
    v0, f = subdivide(v0, f)  # 162 verts, 320 faces

    kind = spec["kind"]
    amp1, amp2 = {"rock": (0.27, 0.11), "clod": (0.36, 0.16), "mound": (0.17, 0.06)}[kind]
    d = v0.copy()
    n1 = fbm3(d * 1.25 + 11.0, seed, octaves=3)
    n2 = fbm3(d * 2.9 + 37.0, seed + 5, octaves=2)
    r = 1.0 + amp1 * n1 + amp2 * n2
    p = d * r[:, None]

    # Elongated / asymmetric shape: squash + stretch along a random horizontal axis.
    ang = rng.uniform(0.0, math.pi)
    ca, sa = math.cos(ang), math.sin(ang)
    elong = 0.10 if kind != "mound" else 0.16
    x = p[:, 0] * ca + p[:, 1] * sa
    y = -p[:, 0] * sa + p[:, 1] * ca
    x *= 1.0 + elong
    y *= 1.0 - elong * 0.75
    y += rng.uniform(-0.10, 0.10) * x
    x += rng.uniform(-0.10, 0.10) * y
    p = np.stack([x * ca - y * sa, x * sa + y * ca, p[:, 2]], axis=1)

    W, H = spec["width"], spec["height"]
    mn, mx = p.min(axis=0), p.max(axis=0)
    ext_xy = max(mx[0] - mn[0], mx[1] - mn[1])
    p[:, 0] = (p[:, 0] - 0.5 * (mn[0] + mx[0])) * (W / ext_xy)
    p[:, 1] = (p[:, 1] - 0.5 * (mn[1] + mx[1])) * (W / ext_xy)
    p[:, 2] = (p[:, 2] - mn[2]) * (H / (mx[2] - mn[2]))

    if kind == "mound":
        # Soft dome: keep the top, push the lower half outward and flatten it.
        zc = H * 0.42
        low = p[:, 2] < zc
        p[low, 2] = zc - (zc - p[low, 2]) * 0.55
        spread = 1.0 + 0.14 * np.clip(1.0 - p[:, 2] / max(zc, 1e-3), 0.0, 1.0)
        p[:, 0] *= spread
        p[:, 1] *= spread

    # Flat-ish base: the bottom band is crushed onto z = 0 so the chunk sits on the ground.
    band = (0.11 if kind == "mound" else 0.07) * H
    p[:, 2] = np.maximum(p[:, 2], band)
    p[:, 2] -= band
    top = p[:, 2].max()
    if top > 1e-6:
        p[:, 2] *= H / top
    centre = np.array([0.0, 0.0, H * 0.42])

    # ---- smooth vertex normals (area weighted) on the welded mesh
    tris = p[f]
    face_n = np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0])
    vn = np.zeros_like(p)
    for k in range(3):
        np.add.at(vn, f[:, k], face_n)
    vn = vn / np.maximum(np.linalg.norm(vn, axis=1, keepdims=True), 1e-9)

    # ---- classify base faces -> material slots
    fdir = v0[f].mean(axis=1)
    fdir = fdir / np.maximum(np.linalg.norm(fdir, axis=1, keepdims=True), 1e-9)
    cen = tris.mean(axis=1)
    fn_unit = face_n / np.maximum(np.linalg.norm(face_n, axis=1, keepdims=True), 1e-9)
    hz = cen[:, 2] / H
    nf = len(f)
    slots = np.full(nf, spec["host"], dtype=object)

    if spec.get("second"):
        # Lower band uses the secondary rock variant (darker base / soil-tinted underside).
        sec_mask = hz < spec["second_from"] + 0.38 + 0.10 * (hash3(f[:, 0], f[:, 1], f[:, 2], seed + 41) - 0.5)
        slots[sec_mask] = spec["second"]

    if spec.get("moss", 0.0) > 0.0:
        key = hz + 0.25 * fn_unit[:, 2] + 0.18 * (hash3(f[:, 0], f[:, 1], f[:, 2], seed + 77) - 0.5)
        thr = np.quantile(key, 1.0 - spec["moss"])
        slots[key >= thr] = "Moss"

    # ---- collect triangles
    out = []  # list of (slot, P, N, UV)
    for fi in range(nf):
        idx = f[fi]
        pc, nc = p[idx], vn[idx]
        # cylindrical UVs from the XY angle and height; unwrap the seam per face
        ang_c = np.arctan2(pc[:, 1], pc[:, 0]) / (2.0 * math.pi) + 0.5
        if ang_c.max() - ang_c.min() > 0.5:
            ang_c = np.where(ang_c < 0.5, ang_c + 1.0, ang_c)
        uv_c = np.stack([ang_c, np.clip(pc[:, 2] / H, 0.0, 1.0)], axis=1)
        out.append((str(slots[fi]), pc, nc, uv_c))
    base_tris = len(out)

    # ---- ore veins / mineral patch masks (exact face fractions)
    ore_masks = []
    used = np.zeros(nf, dtype=bool)
    if spec.get("ore"):
        noise = fbm3(fdir * 2.4 + 5.0, seed * 3 + 11, octaves=2) + 0.22 * (hash3(f[:, 0], f[:, 1], f[:, 2], seed + 13) - 0.5)
        order = np.argsort(-noise)  # highest noise first
        cursor = 0
        for (oslot, frac, n_extras, shape) in spec["ore"]:
            want = max(1, int(round(frac * nf)))
            picked = []
            while len(picked) < want and cursor < nf:
                fi = int(order[cursor])
                cursor += 1
                # do not paint over the flat bottom band or the moss cap
                if hz[fi] < 0.14:
                    continue
                picked.append(fi)
            for fi in picked:
                out[fi] = (oslot, out[fi][1], out[fi][2], out[fi][3])
                used[fi] = True
            ore_masks.append((oslot, picked, n_extras, shape))

    # ---- extra geometry
    def add_extra(entry):
        if entry is not None:
            out.append(entry)

    # moss / grass tufts on the top faces (soil clod)
    if spec.get("tufts", 0) > 0:
        top_faces = [fi for fi in np.argsort(-cen[:, 2]) if fn_unit[fi, 2] > 0.45][:max(12, spec["tufts"] * 4)]
        chosen = []
        for fi in top_faces:
            if len(chosen) >= spec["tufts"]:
                break
            c = cen[fi]
            if all(np.linalg.norm(c - cen[o]) > 3.2 for o in chosen):
                chosen.append(int(fi))
        for k, fi in enumerate(chosen):
            c = cen[fi]
            n = fn_unit[fi]
            u, w, _ = basis_from_axis(n)
            twist = rng.uniform(0.0, 2.0 * math.pi)
            L = rng.uniform(1.9, 3.4)
            br = rng.uniform(0.45, 0.70)
            tilt = (u * math.cos(twist) + w * math.sin(twist)) * rng.uniform(0.25, 0.75)
            apex = c + n * (L * 0.75) + tilt * L * 0.55 + np.array([0.0, 0.0, 0.35])
            bpts = [c - n * 0.35 + (u * math.cos(twist + a * 2.0944) + w * math.sin(twist + a * 2.0944)) * br for a in range(3)]
            tc = (apex + bpts[0] + bpts[1] + bpts[2]) / 4.0
            for a in range(3):
                add_extra(tri_entry("Moss", bpts[a], bpts[(a + 1) % 3], apex, tc))

    # pebbles (sand mound): tiny low-poly stones sitting on the lower-mid sides
    if spec.get("pebbles", 0) > 0:
        iv, ifc = icosahedron()
        cands = [fi for fi in range(nf) if 0.12 < hz[fi] < 0.62 and not used[fi]]
        rng.shuffle(cands)
        placed = []
        for fi in cands:
            if len(placed) >= spec["pebbles"]:
                break
            c = cen[fi]
            if any(np.linalg.norm(c - q) < 4.5 for q in placed):
                continue
            placed.append(c)
            pr = rng.uniform(1.1, 1.75)
            squash = np.array([rng.uniform(0.9, 1.2), rng.uniform(0.8, 1.1), rng.uniform(0.62, 0.82)])
            pc = c + fn_unit[fi] * pr * 0.22 + np.array([0.0, 0.0, -0.2])
            pts = iv * pr * squash + pc
            for tri in ifc:
                add_extra(tri_entry("StoneB", pts[tri[0]], pts[tri[1]], pts[tri[2]], pc))

    # ore nuggets / crystals protruding from the ore-patch faces
    for (oslot, picked, n_extras, shape) in ore_masks:
        if n_extras <= 0 or not picked or shape == "none":
            continue
        # greedily choose well-spread anchor faces among the ore patch
        anchors = []
        pool = list(picked)
        rng.shuffle(pool)
        for fi in pool:
            if len(anchors) >= n_extras:
                break
            c = cen[fi]
            if all(np.linalg.norm(c - cen[a]) > 3.4 for a in anchors) and fn_unit[fi, 2] > -0.45:
                anchors.append(fi)
        # relax spacing if the patch was too small
        for fi in pool:
            if len(anchors) >= n_extras:
                break
            if fi not in anchors:
                anchors.append(fi)
        for fi in anchors:
            c = cen[fi]
            n = fn_unit[fi]
            jitter = rng.uniform(-0.38, 0.38, 3)
            axis = n + jitter * 0.55 + np.array([0.0, 0.0, 0.18])
            axis = axis / max(np.linalg.norm(axis), 1e-9)
            u, w, axis = basis_from_axis(axis)
            if shape == "nugget":
                rx = rng.uniform(1.05, 1.65)
                ry = rng.uniform(0.85, 1.35)
                rz = rng.uniform(0.85, 1.45)
                gc = c - axis * (rz * 0.28) + np.array([0.0, 0.0, 0.25])
                local = np.array([
                    [rx, 0, 0], [-rx, 0, 0], [0, ry, 0], [0, -ry, 0], [0, 0, rz], [0, 0, -rz],
                ], float)
                local += rng.uniform(-0.22, 0.22, local.shape) * np.array([rx, ry, rz])
                pts = np.stack([u * q[0] + w * q[1] + axis * q[2] for q in local]) + gc
                faces = [(0, 2, 4), (2, 1, 4), (1, 3, 4), (3, 0, 4), (2, 0, 5), (1, 2, 5), (3, 1, 5), (0, 3, 5)]
                for tri in faces:
                    add_extra(tri_entry(oslot, pts[tri[0]], pts[tri[1]], pts[tri[2]], gc))
            else:
                # hexagonal crystal: prism + pointed tip, embedded into the host rock
                sides = 6
                if spec["id"] == "philonite_ore":
                    r0 = rng.uniform(0.72, 1.05)
                    L = rng.uniform(3.1, 4.6)
                elif spec["id"] == "uranium_ore":
                    r0 = rng.uniform(0.58, 0.86)
                    L = rng.uniform(2.4, 3.6)
                else:
                    r0 = rng.uniform(0.62, 0.92)
                    L = rng.uniform(2.6, 3.9)
                r1 = r0 * rng.uniform(0.58, 0.78)
                tw = rng.uniform(0.0, math.pi / 3.0)
                base_c = c - axis * (r0 * 0.55)
                ring0, ring1 = [], []
                for s in range(sides):
                    a = tw + s * (2.0 * math.pi / sides)
                    dirv = u * math.cos(a) + w * math.sin(a)
                    ring0.append(base_c + dirv * r0)
                    ring1.append(base_c + axis * L + dirv * r1)
                apex = base_c + axis * (L + r1 * rng.uniform(1.35, 1.85))
                gc = base_c + axis * (L * 0.55)
                for s in range(sides):
                    s2 = (s + 1) % sides
                    add_extra(tri_entry(oslot, ring0[s], ring0[s2], ring1[s2], gc))
                    add_extra(tri_entry(oslot, ring0[s], ring1[s2], ring1[s], gc))
                    add_extra(tri_entry(oslot, ring1[s], ring1[s2], apex, gc))

    # ---- normalise: bottom-centre pivot, xy centred, min z = 0
    allp = np.concatenate([t[1] for t in out], axis=0)
    mn_all, mx_all = allp.min(axis=0), allp.max(axis=0)
    shift = np.array([-0.5 * (mn_all[0] + mx_all[0]), -0.5 * (mn_all[1] + mx_all[1]), -mn_all[2]])
    fixed = []
    for (slot, P, N, UV) in out:
        fixed.append((slot, P + shift, N, UV))

    # ---- group per slot (host slot first, in declaration order)
    order = [spec["host"]]
    for s in (spec.get("second"), "Moss", "StoneB", "Sand", "Soil"):
        if s and s not in order and any(t[0] == s for t in fixed):
            order.append(s)
    for (oslot, _, _, _) in spec.get("ore", []):
        if oslot not in order and any(t[0] == oslot for t in fixed):
            order.append(oslot)
    prims = {}
    for s in order:
        P, N, UV, T = [], [], [], []
        for (slot, Pt, Nt, UVt) in fixed:
            if slot != s:
                continue
            b = len(P)
            P.extend(Pt)
            N.extend(Nt)
            UV.extend(UVt)
            T.append([b, b + 1, b + 2])
        if T:
            prims[s] = (np.array(P, float), np.array(N, float), np.array(UV, float), np.array(T, int))
    return prims, shift, base_tris


# =============================================================================================
# glTF 2.0 export (same conventions as Scripts/rocks/gen_loose_rocks.py)
# =============================================================================================

COMP_FLOAT, COMP_USHORT = 5126, 5123
TARGET_ARRAY, TARGET_ELEMENT = 34962, 34963


def build_gltf(asset_name, prims, extras=None):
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
    for slot, (P, N, UV, T) in prims.items():
        if slot not in mat_index:
            mat_index[slot] = len(materials)
            col, met, rough = SLOT_PREVIEW.get(slot, ((0.45, 0.42, 0.38), 0.0, 0.88))
            materials.append({"name": slot, "doubleSided": False,
                              "pbrMetallicRoughness": {"baseColorFactor": [col[0], col[1], col[2], 1.0],
                                                       "metallicFactor": met, "roughnessFactor": rough}})
        # authoring cm (x, y, z) -> glTF m (x, z, y)
        Pg = np.stack([P[:, 0] * 0.01, P[:, 2] * 0.01, P[:, 1] * 0.01], axis=1).astype("<f4")
        Ng = np.stack([N[:, 0], N[:, 2], N[:, 1]], axis=1).astype(np.float64)
        ln = np.linalg.norm(Ng, axis=1, keepdims=True)
        Ng = (Ng / np.maximum(ln, 1e-12)).astype("<f4")
        UVg = UV.astype("<f4")
        Tw = T[:, [0, 2, 1]]  # swap winding for the mirrored axis mapping
        idx = Tw.reshape(-1).astype("<u2")
        attrs = {
            "POSITION": add_acc(Pg, COMP_FLOAT, "VEC3", TARGET_ARRAY, minmax=True),
            "NORMAL": add_acc(Ng, COMP_FLOAT, "VEC3", TARGET_ARRAY),
            "TEXCOORD_0": add_acc(UVg, COMP_FLOAT, "VEC2", TARGET_ARRAY),
        }
        ia = add_acc(idx.reshape(-1, 1), COMP_USHORT, "SCALAR", TARGET_ELEMENT)
        gprims.append({"attributes": attrs, "indices": ia, "material": mat_index[slot], "mode": 4, "extras": {"name": slot}})
        stats[slot] = int(len(Tw))
    while len(buf) % 4:
        buf.append(0)
    uri = "data:application/octet-stream;base64," + base64.b64encode(bytes(buf)).decode("ascii")
    doc = {
        "asset": {"version": "2.0", "generator": "ExoWorld Scripts/pickups/gen_chunks.py"},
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
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    t0 = time.time()

    manifest = {"generator": "Scripts/pickups/gen_chunks.py", "units": "glTF metres, +Y up; authoring cm (x right, y fwd, z up); pivot bottom centre",
                "meshes": []}
    problems = []
    for spec in VARIANTS:
        name = f"SM_Chunk_{spec['id']}"
        prims, shift, base_tris = build_chunk(spec)
        tris = int(sum(len(p[3]) for p in prims.values()))
        all_p = np.concatenate([p[0] for p in prims.values()], axis=0)
        mn, mx = all_p.min(axis=0), all_p.max(axis=0)
        size = mx - mn
        # sanity: 14..27 cm wide, 250..900 tris, sits on z=0, centred on XY
        if not (14.0 <= max(size[0], size[1]) <= 27.5):
            problems.append(f"{name}: footprint {size[0]:.1f} x {size[1]:.1f} outside 14..27.5 cm")
        if not (0.40 * max(size[0], size[1]) <= size[2] <= 0.95 * max(size[0], size[1])):
            problems.append(f"{name}: height {size[2]:.1f} not in 0.40..0.95 of footprint")
        if not (250 <= tris <= 900):
            problems.append(f"{name}: {tris} tris outside 250..900")
        if abs(mn[2]) > 0.02 or abs(mn[0] + mx[0]) > 0.05 or abs(mn[1] + mx[1]) > 0.05:
            problems.append(f"{name}: pivot off: min {mn} max {mx}")
        if len(prims) > 3:
            problems.append(f"{name}: {len(prims)} material slots (> 3)")
        doc, stats = build_gltf(name, prims, extras={"item_id": spec["id"], "height_cm": round(float(mx[2]), 2),
                                                     "width_cm": round(float(max(size[0], size[1])), 2)})
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        if chk["tris"] != tris:
            problems.append(f"{name}: tri mismatch {chk['tris']} != {tris}")
        entry = {
            "asset": name, "item_id": spec["id"], "file": f"{name}.gltf", "family": "pickup_chunk", "desc": spec["desc"],
            "triangles": tris, "triangles_by_slot": stats, "slots": list(prims.keys()),
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(v), 2) for v in size]},
            "height_cm": round(float(mx[2]), 2),
            "width_cm": round(float(max(size[0], size[1])), 2),
        }
        manifest["meshes"].append(entry)
        print(f"[chunk] {name:<22} tris {tris:>4}  size {size[0]:5.1f} x {size[1]:5.1f} x {size[2]:5.1f} cm  slots {list(prims.keys())}")
    (out_dir / "manifest_chunks.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[chunk] {len(manifest['meshes'])} meshes in {time.time() - t0:.2f}s -> {out_dir}")
    if problems:
        print("[chunk] PROBLEMS:")
        for p in problems:
            print("   -", p)
        raise SystemExit(1)
    print("[chunk] bounds/pivot/tri checks OK")


if __name__ == "__main__":
    main()
