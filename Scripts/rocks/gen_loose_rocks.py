#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent ROCKS) - procedural loose rock meshes (glTF 2.0).

Pure Python + numpy, deterministic. Writes self-contained glTF 2.0 files (embedded base64 buffer) to
SourceArt/Rocks/Generated/ plus manifest_rocks.json.

Each rock is a twice-subdivided icosahedron (320 triangles, 162 welded vertices) displaced by 3 octaves of
3D value noise into an irregular rounded stone, squashed (flattened ~65-70%), given a small flat base,
and normalized to a physical size (12.4 .. 27.5 cm wide, 8.8 .. 18 cm tall). Some variants carry a moss
cap (top faces) and/or a soil base (bottom faces) as extra glTF primitives / material slots.

Authoring space (cm): +X right, +Y forward, +Z up; pivot = bottom centre of the rock (z = 0 at the base,
rock centred on X/Y). glTF export maps authoring cm (x, y, z) -> glTF m (x, z, y) / 100 and swaps triangle
winding so triangles stay CCW-outward in glTF space (same convention as the construction/vegetation importers).
UV0: cylindrical mapping around the rock (u = angle / 2pi + 0.5, v = z / height), seam handled per face.

Meshes (5):
  SM_LooseRock_1  ~15.5 x ~12 x 10.0 cm  StoneA                        (plain field stone)
  SM_LooseRock_2  ~13.5 x ~14 x  9.4 cm  StoneB + Soil base            (stone with soil base)
  SM_LooseRock_3  ~20 x 24 x 15.5 cm     StoneC + Moss cap             (big mossy boulder)
  SM_LooseRock_4  ~14 x 17.5 x 11.5 cm   StoneD + Soil base            (pale sandstone with soil base)
  SM_LooseRock_5  ~22 x 27.5 x 18.0 cm   StoneE + Moss cap + Soil base (largest mossy stone)

Usage: python Scripts/rocks/gen_loose_rocks.py [--out DIR]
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
DEFAULT_OUT = ROOT / "SourceArt" / "Rocks" / "Generated"

# Material slot names (== glTF material names == MI suffix mapping in Scripts/rocks/import_rocks.py)
SLOT_PREVIEW = {
    "StoneA": ((0.42, 0.42, 0.44), 0.0, 0.86),
    "StoneB": ((0.47, 0.42, 0.36), 0.0, 0.88),
    "StoneC": ((0.27, 0.28, 0.31), 0.0, 0.80),
    "StoneD": ((0.54, 0.50, 0.42), 0.0, 0.90),
    "StoneE": ((0.36, 0.39, 0.34), 0.0, 0.86),
    "Moss": ((0.16, 0.27, 0.08), 0.0, 0.95),
    "Soil": ((0.24, 0.17, 0.11), 0.0, 0.96),
}

# Variant specs. moss = fraction of height above which steep-up faces become Moss (0 = none);
# soil = fraction of height below which faces become Soil (0 = none).
VARIANTS = [
    dict(n=1, seed=1101, width=15.5, height=10.0, slot="StoneA", elongate=0.10, flatten_bias=0.10, moss=0.0,  soil=0.0,  desc="Field stone (plain grey)"),
    dict(n=2, seed=2202, width=14.4, height=9.4,  slot="StoneB", elongate=0.06, flatten_bias=0.06, moss=0.0,  soil=0.17, desc="Small brown-grey stone with soil base"),
    dict(n=3, seed=3303, width=24.0, height=15.5, slot="StoneC", elongate=0.12, flatten_bias=0.08, moss=0.52, soil=0.0,  desc="Large dark boulder with moss cap"),
    dict(n=4, seed=4404, width=17.5, height=11.5, slot="StoneD", elongate=0.14, flatten_bias=0.12, moss=0.0,  soil=0.15, desc="Pale sandstone with soil base"),
    dict(n=5, seed=5505, width=27.5, height=18.0, slot="StoneE", elongate=0.12, flatten_bias=0.05, moss=0.50, soil=0.13, desc="Largest mossy stone with soil base"),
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
    """Smooth 3D value noise in [0, 1]; p is (N, 3) in lattice units."""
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
    """Fractal value noise in [-1, 1]."""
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
    # make every base triangle CCW when seen from outside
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


# =============================================================================================
# Rock builder
# =============================================================================================

def build_rock(spec):
    rng = np.random.default_rng(spec["seed"])
    v, f = icosahedron()
    v, f = subdivide(v, f)
    v, f = subdivide(v, f)  # 162 verts, 320 faces

    seed = spec["seed"]
    d = v.copy()
    # 3 octaves of displacement around the unit sphere -> lumpy rounded stone
    n1 = fbm3(d * 1.25 + 11.0, seed, octaves=3)
    n2 = fbm3(d * 2.9 + 37.0, seed + 5, octaves=2)
    r = 1.0 + 0.30 * n1 + 0.11 * n2
    p = d * r[:, None]

    # Elongated / asymmetric shape: squash + stretch along a random horizontal axis.
    ang = rng.uniform(0.0, math.pi)
    ca, sa = math.cos(ang), math.sin(ang)
    elong = spec["elongate"]
    x = p[:, 0] * ca + p[:, 1] * sa
    y = -p[:, 0] * sa + p[:, 1] * ca
    x *= 1.0 + elong
    y *= 1.0 - elong * 0.75
    # Slight skew so rocks do not look symmetric.
    skew_x = rng.uniform(-0.10, 0.10)
    skew_y = rng.uniform(-0.10, 0.10)
    y += skew_x * x
    x += skew_y * y
    p = np.stack([x * ca - y * sa, x * sa + y * ca, p[:, 2]], axis=1)

    # Normalize XY to the target width, Z to the target height.
    mn, mx = p.min(axis=0), p.max(axis=0)
    ext_xy = max(mx[0] - mn[0], mx[1] - mn[1])
    p[:, 0] = (p[:, 0] - 0.5 * (mn[0] + mx[0])) * (spec["width"] / ext_xy)
    p[:, 1] = (p[:, 1] - 0.5 * (mn[1] + mx[1])) * (spec["width"] / ext_xy)
    p[:, 2] = (p[:, 2] - mn[2]) * (spec["height"] / (mx[2] - mn[2]))

    # Flat-ish base: the bottom 6% of the height is crushed onto z = 0 so the rock sits on the ground.
    H = spec["height"]
    base_band = 0.06 * H
    p[:, 2] = np.maximum(p[:, 2], base_band)
    p[:, 2] -= base_band
    # final vertical scale back to the full target height (top untouched relative to the base shift)
    top = p[:, 2].max()
    if top > 1e-6:
        p[:, 2] *= (H - 0.0) / top

    # ---- smooth vertex normals (area weighted) on the welded mesh
    tris = p[f]
    face_n = np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0])
    vn = np.zeros_like(p)
    for k in range(3):
        np.add.at(vn, f[:, k], face_n)
    ln = np.linalg.norm(vn, axis=1, keepdims=True)
    vn = vn / np.maximum(ln, 1e-9)

    # ---- classify faces -> material slots
    cen = tris.mean(axis=1)
    fn_unit = face_n / np.maximum(np.linalg.norm(face_n, axis=1, keepdims=True), 1e-9)
    hz = cen[:, 2] / H
    slots = np.full(len(f), spec["slot"], dtype=object)
    if spec["moss"] > 0.0:
        # moss on the top part + faces that can hold soil (up-facing, not too steep)
        moss_mask = (hz > spec["moss"]) & (fn_unit[:, 2] > 0.08)
        # a few mossy patches slightly lower on the side
        moss_mask |= (hz > spec["moss"] - 0.10) & (fn_unit[:, 2] > 0.45) & (hash3(f[:, 0], f[:, 1], f[:, 2], seed + 77) > 0.45)
        slots[moss_mask] = "Moss"
    if spec["soil"] > 0.0:
        soil_mask = (hz < spec["soil"]) & (slots == spec["slot"])
        slots[soil_mask] = "Soil"

    # ---- emit per-corner vertex arrays with cylindrical UVs and seam handling
    prims = {}
    order = [spec["slot"]] + [s for s in ("Moss", "Soil") if s in slots]
    for s in order:
        if not np.any(slots == s):
            continue
        P, N, UV, T = [], [], [], []
        for fi in range(len(f)):
            if slots[fi] != s:
                continue
            idx = f[fi]
            pc = p[idx]
            nc = vn[idx]
            # cylindrical UVs from the XY angle and height; unwrap the seam per face
            ang_c = np.arctan2(pc[:, 1], pc[:, 0]) / (2.0 * math.pi) + 0.5
            if ang_c.max() - ang_c.min() > 0.5:
                ang_c = np.where(ang_c < 0.5, ang_c + 1.0, ang_c)
            uv_c = np.stack([ang_c * 1.0, pc[:, 2] / H], axis=1)
            base = len(P)
            for k in range(3):
                P.append(pc[k])
                N.append(nc[k])
                UV.append(uv_c[k])
            T.append([base, base + 1, base + 2])
        prims[s] = (np.array(P, float), np.array(N, float), np.array(UV, float), np.array(T, int))
    return prims, H


# =============================================================================================
# glTF 2.0 export (same conventions as Scripts/construction/gen_construction_assets.py)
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
        "asset": {"version": "2.0", "generator": "ExoWorld Scripts/rocks/gen_loose_rocks.py"},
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

    manifest = {"generator": "Scripts/rocks/gen_loose_rocks.py", "units": "glTF metres, +Y up; authoring cm (x right, y fwd, z up); pivot bottom centre",
                "meshes": []}
    problems = []
    for spec in VARIANTS:
        name = f"SM_LooseRock_{spec['n']}"
        prims, H = build_rock(spec)
        tris = int(sum(len(p[3]) for p in prims.values()))
        all_p = np.concatenate([p[0] for p in prims.values()], axis=0)
        mn, mx = all_p.min(axis=0), all_p.max(axis=0)
        size = mx - mn
        # sanity: 12..28 cm wide, 150..500 tris, flattened (height < max footprint dimension), sits on z=0, centred on XY
        if not (12.0 <= size[0] <= 28.0 and 12.0 <= size[1] <= 28.0):
            problems.append(f"{name}: footprint {size[0]:.1f} x {size[1]:.1f} outside 12..28 cm")
        if not (0.50 * max(size[0], size[1]) <= size[2] <= 0.80 * max(size[0], size[1])):
            problems.append(f"{name}: height {size[2]:.1f} not flattened relative to footprint")
        if not (150 <= tris <= 500):
            problems.append(f"{name}: {tris} tris outside 150..500")
        if abs(mn[2]) > 0.02 or abs(mn[0] + mx[0]) > 0.6 or abs(mn[1] + mx[1]) > 0.6:
            problems.append(f"{name}: pivot off: min {mn} max {mx}")
        doc, stats = build_gltf(name, prims, extras={"height_cm": round(float(mx[2]), 2), "width_cm": round(float(max(size[0], size[1])), 2)})
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        if chk["tris"] != tris:
            problems.append(f"{name}: tri mismatch {chk['tris']} != {tris}")
        entry = {
            "asset": name, "file": f"{name}.gltf", "family": "loose_rock", "desc": spec["desc"],
            "triangles": tris, "triangles_by_slot": stats,
            "slots": list(prims.keys()),
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(v), 2) for v in size]},
            "height_cm": round(float(mx[2]), 2),
            "width_cm": round(float(max(size[0], size[1])), 2),
        }
        manifest["meshes"].append(entry)
        print(f"[rock] {name:<16} tris {tris:>4}  size {size[0]:5.1f} x {size[1]:5.1f} x {size[2]:5.1f} cm  slots {list(prims.keys())}")
    (out_dir / "manifest_rocks.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[rock] {len(manifest['meshes'])} meshes in {time.time() - t0:.2f}s -> {out_dir}")
    if problems:
        print("[rock] PROBLEMS:")
        for p in problems:
            print("   -", p)
        raise SystemExit(1)
    print("[rock] bounds/pivot/tri checks OK")


if __name__ == "__main__":
    main()
