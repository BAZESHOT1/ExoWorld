#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 2 - prepare Poly Haven CC0 source models for Unreal import.

Plain Python 3.12 + numpy + Pillow (no UE required). Reads the raw 1k Poly Haven glTF packages
downloaded by fetch_vegetation_assets.py from SourceArt/Vegetation/Raw/ and writes:

1. SourceArt/Vegetation/Prepared/<AssetName>.glb  - one self-contained binary glTF per runtime mesh:
     * single node / single mesh, 1 or 2 primitives named by material "Foliage" (and "Bark"),
     * glTF standard +Y up, METRES, plant base at the origin, ground at y = 0,
     * attributes POSITION / NORMAL / TEXCOORD_0 / COLOR_0 (float RGBA):
         shrubs: R = sway/height weight (0 base -> 1 top), G = per-blade/vertex variation, B = AO, A = 1
         grass : R = blade height weight (0 root -> 1 tip), G = per-blade random, B = AO/dryness, A = 1
     * no embedded textures: the Unreal importer assigns M_ExoGrass / M_ExoTreeFoliage instances
       (MI_Grass_<key>, MI_Foliage_<shrub key>) which carry the Poly Haven textures imported separately.
   Several Poly Haven nodes (clumps laid out in a row in the source file) are merged/arranged into a
   single plant clump. Very dense scans are reduced with vertex-clustering decimation.

2. SourceArt/Vegetation/Prepared/Textures/T_Leaf_<Name>_D.png - 1024x1024 RGBA full-tile leaf/needle
   cluster cards composed from Poly Haven leaf/twig atlases (diff + alpha masks). They texture the
   procedural fallback tree cards (Agent 2 glTFs use UV 0..1 across each card).

3. SourceArt/Vegetation/Prepared/prepared_manifest.json - what was produced, source asset, stats,
   vertex-colour stats, decimation info.

Usage:  python Scripts/vegetation/prepare_polyhaven_models.py [--only <AssetName>]
"""
from __future__ import annotations

import argparse
import io
import json
import math
import struct
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
VEG = ROOT / "SourceArt" / "Vegetation"
RAW = VEG / "Raw"
OUT = VEG / "Prepared"
OUT_TEX = OUT / "Textures"

COMP = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def log(msg: str) -> None:
    print(f"[prepare] {msg}", flush=True)


# ---------------------------------------------------------------------------
# Raw glTF reading
# ---------------------------------------------------------------------------

class RawGltf:
    def __init__(self, asset: str):
        self.asset = asset
        path = RAW / asset / f"{asset}_1k.gltf"
        self.json = json.loads(path.read_text(encoding="utf-8"))
        uri = self.json["buffers"][0]["uri"]
        self.buf = (path.parent / uri).read_bytes()

    def accessor(self, idx: int) -> np.ndarray:
        a = self.json["accessors"][idx]
        bv = self.json["bufferViews"][a["bufferView"]]
        fmt, sz = COMP[a["componentType"]]
        n = NCOMP[a["type"]]
        off = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
        count = a["count"]
        stride = bv.get("byteStride", sz * n)
        if stride == sz * n:
            arr = np.frombuffer(self.buf, dtype=np.dtype("<" + fmt), count=count * n, offset=off).reshape(count, n)
        else:
            arr = np.zeros((count, n), dtype=np.dtype("<" + fmt))
            for i in range(count):
                arr[i] = np.frombuffer(self.buf, dtype=np.dtype("<" + fmt), count=n, offset=off + i * stride)
        arr = arr.astype(np.float64)
        if a.get("normalized"):
            arr = arr / float(np.iinfo(np.dtype(fmt)).max)
        return arr

    def node_part(self, node_name: str):
        """Returns (pos_gltf_m, normal, uv, tris) of one node, re-based so that its own plant base
        sits at the origin (bbox XZ center at 0, lowest point at y = 0), glTF +Y up."""
        node = next(n for n in self.json["nodes"] if n.get("name") == node_name)
        mesh = self.json["meshes"][node["mesh"]]
        P, N, UV, T = [], [], [], []
        base = 0
        for prim in mesh["primitives"]:
            pos = self.accessor(prim["attributes"]["POSITION"])
            nor = self.accessor(prim["attributes"]["NORMAL"])
            uv = self.accessor(prim["attributes"]["TEXCOORD_0"])
            idx = self.accessor(prim["indices"]).astype(np.int64).reshape(-1, 3) if "indices" in prim else np.arange(len(pos)).reshape(-1, 3)
            P.append(pos); N.append(nor); UV.append(uv); T.append(idx + base)
            base += len(pos)
        tr = np.array(node.get("translation", [0, 0, 0]), dtype=np.float64)
        P = np.concatenate(P) + tr  # source layout position (polyhaven lays variants out in a row)
        N = np.concatenate(N)
        UV = np.concatenate(UV)
        T = np.concatenate(T)
        # Re-base this node onto its own origin.
        P[:, 0] -= 0.5 * (P[:, 0].min() + P[:, 0].max())
        P[:, 2] -= 0.5 * (P[:, 2].min() + P[:, 2].max())
        P[:, 1] -= P[:, 1].min()
        return P, N, UV, T

    def node_names(self):
        return [n.get("name") for n in self.json["nodes"] if "mesh" in n]


def rotate_y(pts: np.ndarray, yaw_deg: float) -> np.ndarray:
    a = math.radians(yaw_deg)
    c, s = math.cos(a), math.sin(a)
    out = pts.copy()
    out[:, 0] = pts[:, 0] * c + pts[:, 2] * s
    out[:, 2] = -pts[:, 0] * s + pts[:, 2] * c
    return out


def rot_normal_y(nrm: np.ndarray, yaw_deg: float) -> np.ndarray:
    return rotate_y(nrm, yaw_deg)


def instance_node(raw: RawGltf, node_name: str, offset_xz=(0.0, 0.0), yaw_deg=0.0, scale=1.0):
    """Returns a transformed primitive (glTF Y-up): rotate around Y, scale, translate in XZ."""
    P, N, UV, T = raw.node_part(node_name)
    P = rotate_y(P * scale, yaw_deg)
    N = rot_normal_y(N, yaw_deg)
    P[:, 0] += offset_xz[0]
    P[:, 2] += offset_xz[1]
    return P, N, UV, T


def merge_parts(parts):
    P, N, UV, T = [], [], [], []
    base = 0
    for p, n, uv, t in parts:
        P.append(p); N.append(n); UV.append(uv); T.append(t + base)
        base += len(p)
    return np.concatenate(P), np.concatenate(N), np.concatenate(UV), np.concatenate(T)


# ---------------------------------------------------------------------------
# Geometry ops (glTF Y-up, metres)
# ---------------------------------------------------------------------------

def ground_and_center(P: np.ndarray, ground_y: float | None = None, center_xy: bool = True) -> np.ndarray:
    """Moves the base to the origin: XZ centered on the bounding box (or footprint), ground to y=0."""
    out = P.copy()
    if center_xy:
        cx = 0.5 * (out[:, 0].min() + out[:, 0].max())
        cz = 0.5 * (out[:, 2].min() + out[:, 2].max())
        out[:, 0] -= cx
        out[:, 2] -= cz
    gy = float(out[:, 1].min()) if ground_y is None else ground_y
    out[:, 1] -= gy
    return out


def vertex_normals(P: np.ndarray, T: np.ndarray) -> np.ndarray:
    N = np.zeros_like(P)
    v0, v1, v2 = P[T[:, 0]], P[T[:, 1]], P[T[:, 2]]
    fn = np.cross(v1 - v0, v2 - v0)
    for k in range(3):
        np.add.at(N, T[:, k], fn)
    ln = np.linalg.norm(N, axis=1, keepdims=True)
    return N / np.maximum(ln, 1e-12)


def cluster_decimate(P, N, UV, T, cell: float, seed: int = 1):
    """Vertex-clustering decimation. Returns (P2, N2, UV2, T2)."""
    mn = P.min(axis=0)
    key = np.floor((P - mn) / cell).astype(np.int64)
    _, inv = np.unique(key, axis=0, return_inverse=True)
    inv = inv.reshape(-1)
    nc = int(inv.max()) + 1
    cnt = np.bincount(inv, minlength=nc).astype(np.float64)
    P2 = np.stack([np.bincount(inv, weights=P[:, k], minlength=nc) / cnt for k in range(3)], axis=1)
    N2 = np.stack([np.bincount(inv, weights=N[:, k], minlength=nc) for k in range(3)], axis=1)
    ln = np.linalg.norm(N2, axis=1, keepdims=True)
    N2 = N2 / np.maximum(ln, 1e-9)
    N2[ln[:, 0] < 1e-9] = (0.0, 1.0, 0.0)
    UV2 = np.stack([np.bincount(inv, weights=UV[:, k], minlength=nc) / cnt for k in range(2)], axis=1)
    T2 = inv[T]
    ok = (T2[:, 0] != T2[:, 1]) & (T2[:, 1] != T2[:, 2]) & (T2[:, 0] != T2[:, 2])
    T2 = T2[ok]
    if len(T2) == 0:
        return P2[:0], N2[:0], UV2[:0], T2.reshape(0, 3)
    # Drop duplicate faces (any orientation) created by the clustering.
    srt = np.sort(T2, axis=1)
    _, uidx = np.unique(srt, axis=0, return_index=True)
    T2 = T2[np.sort(uidx)]
    # Randomly flip nothing; keep winding so two-sided materials look fine either way.
    return P2, N2, UV2, T2


def decimate_to_target(P, N, UV, T, target_tris: int, lo=0.005, hi=0.5):
    """Finds a clustering cell size giving about target_tris (largest cell that still has >= 1 tri
    and no more than target_tris; falls back to the closest result above target)."""
    diag = float(np.linalg.norm(P.max(axis=0) - P.min(axis=0)))
    if len(T) <= target_tris:
        return P, N, UV, T, 0.0
    best_valid = None      # (tris, cell, data) with 1 <= tris <= target
    best_over = None       # closest above target
    for _ in range(16):
        mid = 0.5 * (lo + hi)
        cell = diag * mid
        P2, N2, UV2, T2 = cluster_decimate(P, N, UV, T, cell)
        n = len(T2)
        if n == 0:
            hi = mid  # cell too large (collapsed) -> shrink
            continue
        if n > target_tris:
            if best_over is None or n < best_over[0]:
                best_over = (n, cell, (P2, N2, UV2, T2))
            lo = mid
        else:
            if best_valid is None or n > best_valid[0]:
                best_valid = (n, cell, (P2, N2, UV2, T2))
            hi = mid
    if best_valid is not None:
        return best_valid[2][0], best_valid[2][1], best_valid[2][2], best_valid[2][3], best_valid[1]
    if best_over is not None:
        return best_over[2][0], best_over[2][1], best_over[2][2], best_over[2][3], best_over[1]
    return P, N, UV, T, 0.0


def make_vertex_colors_shrub(P: np.ndarray, per_vertex_rand: np.ndarray, height: float, ao_low=0.55) -> np.ndarray:
    """Vertex colour contract shared with Agent 2's procedural glTFs:
       R = sway weight (0 base -> 1 top), G = flutter weight (smooth, 0 inner/lower -> 1 outer/top),
       B = ambient occlusion, A = 1.  G must be smooth per connected surface (never per-vertex
       random) because the foliage material displaces by VC.g * flutter."""
    h = np.clip(P[:, 1] / max(height, 1e-4), 0.0, 1.0)
    sway = h
    # Smooth flutter weight: grows with height, modulated slightly by radial distance from the axis.
    cx, cz = P[:, 0].mean(), P[:, 2].mean()
    rad = np.sqrt((P[:, 0] - cx) ** 2 + (P[:, 2] - cz) ** 2)
    rad = rad / max(rad.max(), 1e-4)
    flutter = np.clip(0.15 + 0.60 * h + 0.25 * rad, 0.0, 1.0)
    ao = ao_low + (1.0 - ao_low) * (0.45 * h + 0.55 * (0.55 + 0.45 * per_vertex_rand))
    ao = np.clip(ao, ao_low, 1.0)
    col = np.stack([sway, flutter, ao, np.ones(len(P))], axis=1)
    return col


def make_vertex_colors_grass(P: np.ndarray, blade_rand: np.ndarray, height: float) -> np.ndarray:
    h = np.clip(P[:, 1] / max(height, 1e-4), 0.0, 1.0)
    ao = 0.50 + 0.50 * np.power(h, 0.8)
    col = np.stack([h, blade_rand, np.clip(ao, 0.0, 1.0), np.ones(len(P))], axis=1)
    return col


def per_blade_random(P: np.ndarray, T: np.ndarray, seed: int) -> np.ndarray:
    """Random value in [0,1] per connected-ish 'blade': hash of the vertex position, so it survives
    decimation if computed before. For quads/triangles belonging to one blade the vertices share
    proximity; we hash the root (lowest Y) of each triangle to make it coherent per card/blade."""
    rng_hash = np.sin((P[:, 0] * 12.9898 + P[:, 2] * 78.233 + P[:, 1] * 37.719) * 43758.5453 + seed)
    return (rng_hash - np.floor(rng_hash))


# ---------------------------------------------------------------------------
# GLB writer (single file, embedded BIN buffer, no textures)
# ---------------------------------------------------------------------------

def write_glb(path: Path, node_name: str, primitives: list[dict], materials: list[dict]) -> None:
    """primitives: list of {'material': idx, 'pos': (N,3) float32, 'nrm', 'uv' (N,2) float32,
    'col': (N,4) float32, 'tris': (M,3) uint32}."""
    chunks = []
    views = []
    accessors = []
    offset = 0

    def add_view(data: bytes, target: int | None = None):
        nonlocal offset
        pad = (-len(data)) % 4
        blob = data + b"\x00" * pad
        v = {"buffer": 0, "byteOffset": offset, "byteLength": len(data)}
        if target:
            v["target"] = target
        views.append(v)
        chunks.append(blob)
        offset += len(blob)
        return len(views) - 1

    gltf_prims = []
    for prim in primitives:
        pos = np.asarray(prim["pos"], dtype=np.float32)
        nrm = np.asarray(prim["nrm"], dtype=np.float32)
        uv = np.asarray(prim["uv"], dtype=np.float32)
        col = np.asarray(prim["col"], dtype=np.float32)
        tris = np.asarray(prim["tris"], dtype=np.uint32).reshape(-1, 3)
        attrs = {}
        for name, arr, typ, ac_type, target in (
            ("POSITION", pos, "VEC3", 5126, 34962),
            ("NORMAL", nrm, "VEC3", 5126, 34962),
            ("TEXCOORD_0", uv, "VEC2", 5126, 34962),
            ("COLOR_0", col, "VEC4", 5126, 34962),
        ):
            vi = add_view(arr.tobytes(), target)
            acc = {"bufferView": vi, "componentType": ac_type, "count": int(len(arr)), "type": typ}
            if name == "POSITION":
                acc["min"] = [float(x) for x in pos.min(axis=0)]
                acc["max"] = [float(x) for x in pos.max(axis=0)]
            accessors.append(acc)
            attrs[name] = len(accessors) - 1
        vi = add_view(tris.astype(np.uint32).tobytes(), 34963)
        accessors.append({"bufferView": vi, "componentType": 5125, "count": int(tris.size), "type": "SCALAR"})
        gltf_prims.append({"attributes": attrs, "indices": len(accessors) - 1, "material": prim["material"], "mode": 4})

    bin_blob = b"".join(chunks)
    gltf = {
        "asset": {"version": "2.0", "generator": "ExoWorld Stage 2 prepare_polyhaven_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": node_name, "mesh": 0}],
        "meshes": [{"name": node_name, "primitives": gltf_prims}],
        "materials": materials,
        "buffers": [{"byteLength": len(bin_blob)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    js = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    js += b" " * ((-len(js)) % 4)
    total = 12 + 8 + len(js) + 8 + len(bin_blob)
    with path.open("wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(js), 0x4E4F534A))
        f.write(js)
        f.write(struct.pack("<II", len(bin_blob), 0x004E4942))
        f.write(bin_blob)


MATERIALS = {
    "Foliage": {"name": "Foliage", "doubleSided": True, "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1], "metallicFactor": 0.0, "roughnessFactor": 0.85}},
    "Bark": {"name": "Bark", "doubleSided": False, "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1], "metallicFactor": 0.0, "roughnessFactor": 0.9}},
}


# ---------------------------------------------------------------------------
# Asset build specs
# ---------------------------------------------------------------------------

class Builder:
    def __init__(self, out_name: str, source: str, kind: str, species: str, tex_source: str | None = None,
                 tex_diff: str | None = None, description: str = ""):
        self.out_name = out_name
        self.source = source          # Poly Haven asset id
        self.kind = kind              # shrub | grass
        self.species = species        # manifest species key
        self.tex_source = tex_source or source
        self.tex_diff = tex_diff
        self.description = description
        self.raw = RawGltf(source)

    def build(self, node_instances: list[tuple], target_tris: int | None, seed: int, mix: str = "default",
              ao_low: float = 0.55) -> dict:
        parts = [instance_node(self.raw, *inst) for inst in node_instances]
        P, N, UV, T = merge_parts(parts)
        # Ground and center after merging.
        ground = float(min(p[0][:, 1].min() for p in parts))
        P = ground_and_center(P, ground, center_xy=True)
        height = float(P[:, 1].max())
        # Per-blade / per-vertex random is computed before decimation so clusters inherit it.
        if self.kind == "grass":
            rnd = per_blade_random(P, T, seed)
        else:
            rnd = per_blade_random(P, T, seed)
        tris_before = len(T)
        dec_cell = 0.0
        if target_tris is not None and tris_before > target_tris:
            # Decimate positions first, then recompute normals from merged geometry; random is
            # extended with nearest-cluster averaging by running the same clustering on rnd.
            P, N, UV, T, dec_cell = decimate_to_target(P, N, UV, T, target_tris)
            # Re-derive random after decimation from the same hash formula (coherent enough).
            rnd = per_blade_random(P, T, seed)
            N = vertex_normals(P, T)
        height = float(P[:, 1].max())
        if self.kind == "grass":
            col = make_vertex_colors_grass(P, rnd, height)
        else:
            col = make_vertex_colors_shrub(P, rnd, height, ao_low=ao_low)
        # Ground exactly at y=0 (remove residual float error).
        P[:, 1] -= float(P[:, 1].min())
        prim = {"material": 0, "pos": P.astype(np.float32), "nrm": N.astype(np.float32),
                "uv": UV.astype(np.float32), "col": col.astype(np.float32), "tris": T.astype(np.uint32)}
        out_path = OUT / f"{self.out_name}.glb"
        write_glb(out_path, self.out_name, [prim], [MATERIALS["Foliage"]])
        bmin, bmax = P.min(axis=0), P.max(axis=0)
        meta = {
            "asset": self.out_name, "glb": f"Prepared/{self.out_name}.glb", "kind": self.kind, "species": self.species,
            "source": f"Poly Haven {self.source} (CC0)", "source_asset_url": f"https://polyhaven.com/a/{self.source}",
            "texture_source_asset": self.tex_source, "texture_diff_override": self.tex_diff,
            "description": self.description,
            "nodes_used": [ni[0] for ni in node_instances], "instances": [{"node": ni[0], "offset_xz_m": list(ni[1]), "yaw_deg": ni[2], "scale": ni[3]} for ni in node_instances],
            "tris_before": tris_before, "tris": int(len(T)), "verts": int(len(P)),
            "decimation_cell_m": round(dec_cell, 4),
            "size_m": {"x": round(float(bmax[0] - bmin[0]), 3), "y_height": round(float(bmax[1] - bmin[1]), 3), "z": round(float(bmax[2] - bmin[2]), 3)},
            "height_m": round(float(bmax[1] - bmin[1]), 3), "base_y_m": round(float(bmin[1]), 4),
            "vc_range": {"R": [round(float(col[:, 0].min()), 3), round(float(col[:, 0].max()), 3)],
                         "G": [round(float(col[:, 1].min()), 3), round(float(col[:, 1].max()), 3)],
                         "B": [round(float(col[:, 2].min()), 3), round(float(col[:, 2].max()), 3)]},
            "bytes": out_path.stat().st_size,
        }
        log(f"{self.out_name:<28} <- {self.source:<18} tris {meta['tris_before']:>6} -> {meta['tris']:>5}  verts {meta['verts']:>5}  "
            f"size {meta['size_m']['x']:.2f} x {meta['size_m']['z']:.2f} x {meta['size_m']['y_height']:.2f} m  cell {dec_cell:.3f}")
        return meta


def build_all(only: set[str]) -> list[dict]:
    results: list[dict] = []

    def run(b: Builder, *args, **kw):
        if only and b.out_name not in only:
            return
        results.append(b.build(*args, **kw))

    # ------------------------------------------------------------------ shrubs
    # shrub_low_0: 4 small saplings of shrub_03 arranged into a low patch (source heights 0.26-0.40 m).
    run(Builder("SM_Shrub_shrub_low_0", "shrub_03", "shrub", "shrub_low", description="Low sapling patch merged from 4 shrub_03 variants."),
        [("shrub_03_a", (0.0, 0.0), 0, 1.25), ("shrub_03_b", (-0.30, 0.14), 35, 1.25),
         ("shrub_03_c", (0.10, -0.30), 110, 1.25), ("shrub_03_d", (0.32, 0.16), 200, 1.25)],
        target_tris=None, seed=11)
    # shrub_low_1: fern clump (3 ferns of fern_02).
    run(Builder("SM_Shrub_shrub_low_1", "fern_02", "shrub", "shrub_low", description="Fern clump merged from 3 fern_02 variants."),
        [("fern_02_b", (0.0, 0.0), 0, 0.95), ("fern_02_c", (-0.20, 0.30), 60, 0.90), ("fern_02_a", (0.35, 0.20), 150, 0.95)],
        target_tris=None, seed=12)
    # shrub_thicket: shrub_02 variants b (1.19 m) and c (wide 2.18 m).
    run(Builder("SM_Shrub_shrub_thicket_0", "shrub_02", "shrub", "shrub_thicket", description="Dense shrub_02 variant b."),
        [("shrub_02_b", (0.0, 0.0), 0, 1.0)], target_tris=3000, seed=13)
    run(Builder("SM_Shrub_shrub_thicket_1", "shrub_02", "shrub", "shrub_thicket", description="Wide dense shrub_02 variant c."),
        [("shrub_02_c", (0.0, 0.0), 0, 1.0)], target_tris=3500, seed=14)
    # shrub_tall: shrub_02 variants a (1.71 m) and d (scaled 1.35 -> ~1.67 m).
    run(Builder("SM_Shrub_shrub_tall_0", "shrub_02", "shrub", "shrub_tall", description="Tall shrub_02 variant a."),
        [("shrub_02_a", (0.0, 0.0), 0, 1.05)], target_tris=3000, seed=15)
    run(Builder("SM_Shrub_shrub_tall_1", "shrub_02", "shrub", "shrub_tall", description="Tall shrub_02 variant d scaled to 1.35x."),
        [("shrub_02_d", (0.0, 0.0), 0, 1.35)], target_tris=3000, seed=16)
    # shrub_broad_0: shrub_01 (2.6 m long low flowering hedge strip, 156k tris) - two crossed copies + decimation.
    run(Builder("SM_Shrub_shrub_broad_0", "shrub_01", "shrub", "shrub_broad", description="Broad low shrub: two crossed, decimated shrub_01 strips."),
        [("shrub_01_a", (0.0, 0.0), 0, 0.72), ("shrub_01_a", (0.0, 0.0), 90, 0.72)], target_tris=9000, seed=17)
    # shrub_broad_1: nettle_plant clump (6 plants, scaled 2.6x).
    run(Builder("SM_Shrub_shrub_broad_1", "nettle_plant", "shrub", "shrub_broad", description="Leafy broad clump merged from 6 nettle_plant variants, scaled 2.6x."),
        [("nettle_plant_tall_a_LOD0", (0.0, 0.0), 0, 2.6), ("nettle_plant_tall_b_LOD0", (0.18, 0.10), 70, 2.6),
         ("nettle_plant_medium_a_LOD0", (-0.18, 0.12), 140, 2.6), ("nettle_plant_medium_b_LOD0", (0.05, -0.20), 210, 2.6),
         ("nettle_plant_small_a_LOD0", (-0.14, -0.14), 300, 2.8), ("nettle_plant_small_b_LOD0", (0.24, -0.06), 30, 2.8)],
        target_tris=6500, seed=18)
    # shrub low LODs
    run(Builder("SM_Shrub_shrub_low_lod", "shrub_03", "shrub", "shrub_low", description="Low LOD of shrub_low patch (decimated)."),
        [("shrub_03_a", (0.0, 0.0), 0, 1.25), ("shrub_03_b", (-0.30, 0.14), 35, 1.25),
         ("shrub_03_c", (0.10, -0.30), 110, 1.25), ("shrub_03_d", (0.32, 0.16), 200, 1.25)],
        target_tris=650, seed=11)
    run(Builder("SM_Shrub_shrub_thicket_lod", "shrub_02", "shrub", "shrub_thicket", description="Low LOD: decimated shrub_02 variant b."),
        [("shrub_02_b", (0.0, 0.0), 0, 1.0)], target_tris=700, seed=13)
    run(Builder("SM_Shrub_shrub_tall_lod", "shrub_02", "shrub", "shrub_tall", description="Low LOD: decimated shrub_02 variant a."),
        [("shrub_02_a", (0.0, 0.0), 0, 1.05)], target_tris=700, seed=15)
    run(Builder("SM_Shrub_shrub_broad_lod", "shrub_01", "shrub", "shrub_broad", description="Low LOD: one decimated shrub_01 strip."),
        [("shrub_01_a", (0.0, 0.0), 0, 0.72)], target_tris=800, seed=17)

    # ------------------------------------------------------------------ grass
    # Meadow: grass_bermuda_01 tufts arranged into denser clumps (source tufts are 0.07-0.15 m tall, 1k atlas).
    bermuda_mix0 = [
        ("grass_bermuda_01_seedling_a", (0.00, 0.00), 0, 2.3), ("grass_bermuda_01_seedling_b", (0.10, 0.06), 50, 2.3),
        ("grass_bermuda_01_seedling_c", (-0.10, 0.08), 120, 2.2), ("grass_bermuda_01_seedling_d", (0.04, -0.11), 20, 2.3),
        ("grass_bermuda_01_medium_a", (-0.06, -0.08), 160, 2.3), ("grass_bermuda_01_medium_c", (0.13, -0.04), 75, 2.2),
        ("grass_bermuda_01_medium_e", (-0.15, -0.01), 240, 2.2), ("grass_bermuda_01_single_a", (0.17, 0.10), 100, 2.2),
        ("grass_bermuda_01_single_b", (-0.02, 0.15), 190, 2.1),
    ]
    bermuda_mix1 = [
        ("grass_bermuda_01_seedling_a", (0.02, 0.01), 30, 2.0), ("grass_bermuda_01_seedling_c", (0.09, -0.09), 110, 2.0),
        ("grass_bermuda_01_seedling_d", (-0.09, -0.06), 200, 2.1), ("grass_bermuda_01_small_a", (-0.13, 0.09), 40, 2.1),
        ("grass_bermuda_01_small_b", (0.13, 0.11), 150, 2.0), ("grass_bermuda_01_small_c", (0.00, 0.14), 80, 2.0),
        ("grass_bermuda_01_medium_b", (0.15, 0.02), 10, 2.0), ("grass_bermuda_01_medium_d", (-0.15, 0.00), 250, 2.0),
        ("grass_bermuda_01_medium_f", (0.00, -0.14), 170, 2.0),
    ]
    run(Builder("SM_Grass_grass_meadow_0", "grass_bermuda_01", "grass", "grass_meadow", description="Meadow grass clump from 9 merged grass_bermuda_01 tufts."),
        bermuda_mix0, target_tris=None, seed=21)
    run(Builder("SM_Grass_grass_meadow_1", "grass_bermuda_01", "grass", "grass_meadow", description="Meadow grass clump (second mix) from 9 merged grass_bermuda_01 tufts."),
        bermuda_mix1, target_tris=None, seed=22)
    run(Builder("SM_Grass_grass_tall_0", "grass_medium_02", "grass", "grass_tall", description="grass_medium_02 variant e, scaled 1.25x."),
        [("grass_medium_02_e", (0.0, 0.0), 0, 1.25)], target_tris=None, seed=23)
    run(Builder("SM_Grass_grass_tall_1", "grass_medium_02", "grass", "grass_tall", description="grass_medium_02 variant d, scaled 1.8x."),
        [("grass_medium_02_d", (0.0, 0.0), 0, 1.8)], target_tris=None, seed=24)
    run(Builder("SM_Grass_grass_dry_0", "grass_medium_02", "grass", "grass_dry", tex_diff="grass_medium_02_dry_diff_1k.jpg",
                description="grass_medium_02 variant e with the dry_diff straw texture, scaled 1.2x."),
        [("grass_medium_02_e", (0.0, 0.0), 0, 1.2)], target_tris=None, seed=25)
    run(Builder("SM_Grass_grass_dry_1", "grass_medium_02", "grass", "grass_dry", tex_diff="grass_medium_02_dry_diff_1k.jpg",
                description="grass_medium_02 variant d with the dry_diff straw texture, scaled 1.6x."),
        [("grass_medium_02_d", (0.0, 0.0), 0, 1.6)], target_tris=None, seed=26)
    # grass LODs: decimated (cheap enough anyway, but distinct _lod assets as required).
    run(Builder("SM_Grass_grass_meadow_lod", "grass_bermuda_01", "grass", "grass_meadow", description="Low LOD of grass_meadow (decimated clump)."),
        bermuda_mix0, target_tris=260, seed=21)
    run(Builder("SM_Grass_grass_tall_lod", "grass_medium_02", "grass", "grass_tall", description="Low LOD of grass_tall: decimated grass_medium_02 e."),
        [("grass_medium_02_e", (0.0, 0.0), 0, 1.25)], target_tris=380, seed=23)
    run(Builder("SM_Grass_grass_dry_lod", "grass_medium_02", "grass", "grass_dry", tex_diff="grass_medium_02_dry_diff_1k.jpg",
                description="Low LOD of grass_dry: decimated grass_medium_02 e (dry texture)."),
        [("grass_medium_02_e", (0.0, 0.0), 0, 1.2)], target_tris=380, seed=25)

    return results


# ---------------------------------------------------------------------------
# Leaf card cluster textures (full-tile RGBA) from Poly Haven twig/leaf atlases
# ---------------------------------------------------------------------------

LEAF_TILES = [
    # (output name, source asset, diff map, alpha map, tint RGB, sprite count, sprite scale range, seed, description)
    ("T_Leaf_Fir_D", "fir_tree_01", "twig_diff", "twig_alpha", (0.86, 0.98, 0.80), 16, (0.34, 0.58), 101,
     "Fir needle-twig cards composed from fir_tree_01 twig atlas sprites."),
    ("T_Leaf_Spruce_D", "fir_tree_01", "twig_diff", "twig_alpha", (0.56, 0.74, 0.78), 19, (0.32, 0.52), 102,
     "Spruce needle-twig cards: fir_tree_01 twig atlas tinted cool blue-green."),
    ("T_Leaf_Pine_D", "pine_tree_01", "twig_diff", "twig_alpha", (0.92, 0.98, 0.78), 18, (0.34, 0.56), 103,
     "Pine needle-branch cards composed from pine_tree_01 twig atlas sprites."),
    ("T_Leaf_Birch_D", "tree_small_02", "leaves_diff", "leaves_alpha", (0.98, 1.06, 0.78), 26, (0.18, 0.30), 104,
     "Birch leaf cards composed from tree_small_02 leaf atlas sprites."),
    ("T_Leaf_Oak_D", "island_tree_02", "leaves_diff", "leaves_alpha", (0.66, 0.84, 0.56), 34, (0.24, 0.40), 105,
     "Oak leaf cards composed from island_tree_02 leaf atlas sprites, deep green tint."),
    ("T_Leaf_Beech_D", "jacaranda_tree", "leaves_diff", "leaves_alpha", (0.84, 0.96, 0.60), 16, (0.40, 0.66), 106,
     "Beech-style pinnate leaf cards composed from jacaranda_tree leaf atlas sprites, warm green tint."),
]


def find_map(asset: str, map_name: str) -> Path | None:
    for cand in (RAW / asset / "maps" / f"{asset}_{map_name}_1k.jpg", RAW / asset / "textures" / f"{asset}_{map_name}_1k.jpg"):
        if cand.is_file():
            return cand
    return None


def connected_components(mask: np.ndarray):
    """4-connected component labelling of a boolean 2D mask using row runs + union-find.
    Returns list of (area, x0, y0, x1, y1) bounding boxes (pixel coords, y down)."""
    H, W = mask.shape
    parent = []
    rank = []

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    def union(a, b):
        ra, rb = find(a), find(b)
        if ra == rb:
            return
        if rank[ra] < rank[rb]:
            ra, rb = rb, ra
        parent[rb] = ra
        if rank[ra] == rank[rb]:
            rank[ra] += 1

    all_runs = []          # (y, x0, x1, label)
    runs_prev = []         # (x0, x1, label)
    for y in range(H):
        row = mask[y]
        if not row.any():
            runs_prev = []
            continue
        d = np.diff(np.concatenate(([0], row.view(np.int8), [0])))
        starts = np.flatnonzero(d == 1).tolist()
        ends = np.flatnonzero(d == -1).tolist()
        runs_cur = []
        for x0, x1 in zip(starts, ends):
            lbl = -1
            for (px0, px1, plbl) in runs_prev:
                if px0 < x1 and x0 < px1:
                    if lbl < 0:
                        lbl = find(plbl)
                    else:
                        union(lbl, plbl)
                        lbl = find(lbl)
            if lbl < 0:
                lbl = len(parent)
                parent.append(lbl)
                rank.append(0)
            runs_cur.append((x0, x1, lbl))
            all_runs.append((y, x0, x1, lbl))
        runs_prev = runs_cur
    boxes = {}
    for (y, x0, x1, lbl) in all_runs:
        r = find(lbl)
        if r not in boxes:
            boxes[r] = [x1 - x0, x0, y, x1, y + 1]
        else:
            b = boxes[r]
            b[0] += x1 - x0
            if x0 < b[1]: b[1] = x0
            if y < b[2]: b[2] = y
            if x1 > b[3]: b[3] = x1
            if y + 1 > b[4]: b[4] = y + 1
    return [tuple(b) for b in boxes.values()]


def extract_sprites(diff: Image.Image, alpha: Image.Image, tint, min_area=180):
    """Extracts leaf/twig sprites (RGB + alpha PIL images) via connected components of the alpha mask."""
    H, W = alpha.size[1], alpha.size[0]
    a = np.asarray(alpha, dtype=np.float32) / 255.0
    mask = a > 0.45
    comps = connected_components(mask)
    # Drop tiny specks and giant blobs (e.g. solid white background regions in some atlases).
    comps = [c for c in comps if c[0] >= min_area and (c[3] - c[1]) >= 6 and (c[4] - c[2]) >= 6
             and c[0] < 0.16 * W * H]
    diff_np = np.asarray(diff, dtype=np.float32) / 255.0
    sprites = []
    for area, x0, y0, x1, y1 in sorted(comps, key=lambda c: -c[0])[:24]:
        pad = 4
        x0, y0 = max(0, x0 - pad), max(0, y0 - pad)
        x1, y1 = min(W, x1 + pad), min(H, y1 + pad)
        sub_a = a[y0:y1, x0:x1].copy()
        sub_rgb = diff_np[y0:y1, x0:x1].copy()
        # Keep only pixels belonging to the component region (4-neighbourhood dilation not needed):
        # fill transparent pixels with mean leaf colour so rotation bilinear sampling does not bleed.
        solid = sub_a > 0.45
        if not solid.any():
            continue
        mean_col = np.clip(sub_rgb[solid].mean(axis=0) * np.array(tint, dtype=np.float32), 0, 1)
        sub_rgb = np.where(solid[..., None], np.clip(sub_rgb * np.array(tint, dtype=np.float32), 0, 1), mean_col[None, None, :])
        # Feather alpha by the raw alpha values inside the bbox, zero outside the solid region.
        sub_a = np.where(solid, np.maximum(sub_a, 0.25), 0.0)
        rgba = np.dstack([sub_rgb, sub_a])
        sprites.append((Image.fromarray((rgba * 255.0 + 0.5).astype(np.uint8), "RGBA"), area))
    return sprites


def make_leaf_tile(out_name, asset, diff_map, alpha_map, tint, count, scale_range, seed, description, size=1024):
    rng = np.random.default_rng(seed)
    diff_p = find_map(asset, diff_map)
    alpha_p = find_map(asset, alpha_map)
    if diff_p is None or alpha_p is None:
        log(f"WARN: leaf tile {out_name}: missing maps {diff_p} / {alpha_p}")
        return None
    diff = Image.open(diff_p).convert("RGB")
    alpha = Image.open(alpha_p).convert("L")
    sprites = extract_sprites(diff, alpha, tint)
    if not sprites:
        log(f"WARN: leaf tile {out_name}: no sprites extracted")
        return None
    areas = np.array([a for _, a in sprites], dtype=np.float64)
    probs = areas / areas.sum()

    canvas = Image.new("RGBA", (size, size), (60, 80, 40, 0))
    placements = []
    for i in range(count):
        spr = sprites[int(rng.choice(len(sprites), p=probs))][0]
        target = int(rng.uniform(*scale_range) * size)
        sc = target / max(spr.size)
        nw, nh = max(4, int(spr.size[0] * sc)), max(4, int(spr.size[1] * sc))
        s2 = spr.resize((nw, nh), Image.LANCZOS)
        ang = float(rng.uniform(0, 360))
        s2 = s2.rotate(ang, expand=True, resample=Image.BICUBIC)
        pw, ph = s2.size
        # place mostly inside the tile, allowing a little overflow but keeping silhouettes ragged
        px = int(rng.integers(-pw // 5, max(1, size - pw + pw // 5)))
        py = int(rng.integers(-ph // 5, max(1, size - ph + ph // 5)))
        placements.append((s2, px, py))
    # Sort so the larger sprites are pasted first, small filler on top.
    placements.sort(key=lambda t: -t[0].size[0] * t[0].size[1])
    layer = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    for s2, px, py in placements:
        tmp = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        tmp.paste(s2, (px, py))
        layer = Image.alpha_composite(layer, tmp)
    arr = np.asarray(layer, dtype=np.float32) / 255.0
    rgb, a = arr[..., :3], arr[..., 3]
    solid = a > 0.04
    if solid.any():
        mean_col = rgb[solid].mean(axis=0)
    else:
        mean_col = np.array(tint, dtype=np.float32) * 0.5
    rgb = np.where(solid[..., None], rgb, mean_col[None, None, :])
    rgba = np.dstack([np.clip(rgb, 0, 1), np.clip(a, 0, 1)])
    out_path = OUT_TEX / f"{out_name}.png"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray((rgba * 255.0 + 0.5).astype(np.uint8), "RGBA").save(out_path, optimize=True)
    coverage = float((a > 0.4).mean())
    log(f"{out_name:<18} <- {asset} {diff_map}+{alpha_map}: {len(sprites)} sprites, {count} pasted, coverage {coverage:.2f}, {out_path.stat().st_size/1024:.0f} KB")
    return {
        "asset": out_name, "png": f"Prepared/Textures/{out_name}.png", "source": f"Poly Haven {asset} (CC0)",
        "source_asset_url": f"https://polyhaven.com/a/{asset}", "diff_map": diff_map, "alpha_map": alpha_map,
        "tint": list(tint), "sprite_count": count, "sprites_extracted": len(sprites), "coverage": round(coverage, 3),
        "description": description, "bytes": out_path.stat().st_size,
    }


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="comma separated output asset names (models and/or leaf tiles)")
    args = ap.parse_args()
    only = {s.strip() for s in args.only.split(",") if s.strip()}
    t0 = time.time()
    OUT.mkdir(parents=True, exist_ok=True)
    OUT_TEX.mkdir(parents=True, exist_ok=True)

    man_path = OUT / "prepared_manifest.json"
    manifest = {"schema": 1, "generated_by": "Scripts/vegetation/prepare_polyhaven_models.py", "models": [], "leaf_textures": []}
    if man_path.is_file():
        try:
            manifest = json.loads(man_path.read_text(encoding="utf-8"))
        except Exception:  # noqa: BLE001
            pass

    models = build_all(only)
    tiles = []
    for spec in LEAF_TILES:
        if only and spec[0] not in only:
            continue
        t = make_leaf_tile(*spec)
        if t:
            tiles.append(t)

    # Utility textures for the vegetation materials (generated, not downloaded).
    if not only or "T_VegFlatNormal" in only:
        fn = OUT_TEX / "T_VegFlatNormal.png"
        Image.new("RGB", (16, 16), (128, 128, 255)).save(fn)
    if not only or "T_VegWhite" in only:
        fn = OUT_TEX / "T_VegWhite.png"
        Image.new("RGBA", (16, 16), (255, 255, 255, 255)).save(fn)
    if not only or "T_VegArmDefault" in only:
        # ARM = AO 1.0, Roughness 0.78, Metallic 0.0 (used by foliage card MIs)
        fn = OUT_TEX / "T_VegArmDefault.png"
        Image.new("RGB", (16, 16), (255, 199, 0)).save(fn)

    # Pack ambientCG AO + Roughness into one ARM texture (R=AO, G=Roughness, B=Metallic=0).
    packed = []
    for acg in ("Bark012", "Bark014", "Wood095"):
        if only and f"T_{acg}_ARM" not in only:
            continue
        d = RAW / "Textures" / acg
        rough_p = d / f"{acg}_Roughness.jpg"
        ao_p = d / f"{acg}_AmbientOcclusion.jpg"
        if not rough_p.is_file():
            log(f"WARN: cannot pack ARM for {acg}: {rough_p} missing")
            continue
        r = np.asarray(Image.open(rough_p).convert("L").resize((1024, 1024)), dtype=np.uint8)
        if ao_p.is_file():
            a = np.asarray(Image.open(ao_p).convert("L").resize((1024, 1024)), dtype=np.uint8)
        else:
            a = np.full_like(r, 255)
        arm = np.dstack([a, r, np.zeros_like(r)])
        out_p = OUT_TEX / f"T_{acg}_ARM.png"
        Image.fromarray(arm, "RGB").save(out_p, optimize=True)
        packed.append({"asset": f"T_{acg}_ARM", "png": f"Prepared/Textures/T_{acg}_ARM.png", "packing": "R=ambientCG AmbientOcclusion, G=ambientCG Roughness, B=0 (non-metal)",
                       "bytes": out_p.stat().st_size})
        log(f"T_{acg}_ARM.png packed from {acg} AO+Roughness ({out_p.stat().st_size/1024:.0f} KB)")
    manifest["packed_arm_textures"] = packed

    old_m = {m["asset"]: m for m in manifest.get("models", [])}
    for m in models:
        old_m[m["asset"]] = m
    manifest["models"] = [old_m[k] for k in sorted(old_m.keys())]
    old_t = {m["asset"]: m for m in manifest.get("leaf_textures", [])}
    for t in tiles:
        old_t[t["asset"]] = t
    manifest["leaf_textures"] = [old_t[k] for k in sorted(old_t.keys())]
    manifest["total_bytes"] = sum(p.stat().st_size for p in OUT.rglob("*") if p.is_file() and p.name != "prepared_manifest.json")
    man_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    log(f"Done in {time.time()-t0:.1f}s: {len(manifest['models'])} models, {len(manifest['leaf_textures'])} leaf tiles, "
        f"{manifest['total_bytes']/1e6:.1f} MB in Prepared/")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        sys.exit(1)
