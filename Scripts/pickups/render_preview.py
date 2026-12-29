#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent PICKUPS) - offline contact-sheet preview of the pickup chunk glTFs (numpy + PIL).

Usage: python Scripts/pickups/render_preview.py [--out SourceArt/Pickups/preview_chunks.png]
"""
from __future__ import annotations

import argparse
import base64
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
GEN = ROOT / "SourceArt" / "Pickups" / "Generated"

TILE = 300
COLS = 5


def load_gltf(path: Path):
    doc = json.loads(path.read_text(encoding="utf-8"))
    raw = base64.b64decode(doc["buffers"][0]["uri"].split(",", 1)[1])

    def acc(idx):
        a = doc["accessors"][idx]
        bv = doc["bufferViews"][a["bufferView"]]
        off = bv["byteOffset"] + a.get("byteOffset", 0)
        ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[a["type"]]
        dt = {5126: "<f4", 5123: "<u2"}[a["componentType"]]
        arr = np.frombuffer(raw, dtype=dt, count=a["count"] * ncomp, offset=off)
        return arr.reshape(a["count"], ncomp) if ncomp > 1 else arr

    prims = []
    for p in doc["meshes"][0]["primitives"]:
        pos = acc(p["attributes"]["POSITION"]).astype(float)
        # glTF (x, y_up, z) -> authoring (x, -z, y): +X right, +Y forward, +Z up
        P = np.stack([pos[:, 0], -pos[:, 2], pos[:, 1]], axis=1) * 100.0
        idx = acc(p["indices"]).astype(int).reshape(-1, 3)
        col = doc["materials"][p["material"]]["pbrMetallicRoughness"]["baseColorFactor"][:3]
        prims.append((P, idx, np.array(col)))
    return prims


def render(prims, size=TILE):
    allp = np.concatenate([P for P, _, _ in prims], axis=0)
    ctr = (allp.min(axis=0) + allp.max(axis=0)) * 0.5
    ext = float((allp.max(axis=0) - allp.min(axis=0)).max()) * 1.28
    # camera
    yaw, pitch = math.radians(-35.0), math.radians(24.0)
    dirv = np.array([math.cos(pitch) * math.cos(yaw), math.cos(pitch) * math.sin(yaw), -math.sin(pitch)])
    right = np.cross(np.array([0.0, 0.0, 1.0]), -dirv)
    right /= np.linalg.norm(right)
    up = np.cross(-dirv, right)
    light = np.array([0.45, -0.35, 0.82])
    light /= np.linalg.norm(light)

    img = np.zeros((size, size, 3), float) + np.array([0.10, 0.11, 0.13])
    zbuf = np.full((size, size), 1e9, float)
    yy, xx = np.mgrid[0:size, 0:size]
    for P, idx, col in prims:
        rel = P - ctr
        u = rel @ right
        v = rel @ up
        depth = rel @ dirv  # larger = farther from camera (camera looks along +dirv)
        sx = (u / ext + 0.5) * size
        sy = (0.5 - v / ext) * size
        for a, b, c in idx:
            x0, y0, x1, y1, x2, y2 = sx[a], sy[a], sx[b], sy[b], sx[c], sy[c]
            minx, maxx = int(max(0, math.floor(min(x0, x1, x2)))), int(min(size - 1, math.ceil(max(x0, x1, x2))))
            miny, maxy = int(max(0, math.floor(min(y0, y1, y2)))), int(min(size - 1, math.ceil(max(y0, y1, y2))))
            if maxx < minx or maxy < miny:
                continue
            den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
            if abs(den) < 1e-9:
                continue
            px = xx[miny:maxy + 1, minx:maxx + 1] + 0.0
            py = yy[miny:maxy + 1, minx:maxx + 1] + 0.0
            w0 = ((y1 - y2) * (px - x2) + (x2 - x1) * (py - y2)) / den
            w1 = ((y2 - y0) * (px - x2) + (x0 - x2) * (py - y2)) / den
            w2 = 1.0 - w0 - w1
            inside = (w0 >= -1e-4) & (w1 >= -1e-4) & (w2 >= -1e-4)
            if not inside.any():
                continue
            z = w0 * depth[a] + w1 * depth[b] + w2 * depth[c]
            sub_z = zbuf[miny:maxy + 1, minx:maxx + 1]
            mask = inside & (z < sub_z)
            if not mask.any():
                continue
            n = np.cross(P[b] - P[a], P[c] - P[a])
            ln = np.linalg.norm(n)
            if ln < 1e-9:
                continue
            n /= ln
            if np.dot(n, dirv) > 0:
                n = -n
            shade = 0.34 + 0.76 * max(0.0, float(np.dot(n, light)))
            rgb = np.clip(col * shade, 0.0, 1.0)
            sub_z[mask] = z[mask]
            img[miny:maxy + 1, minx:maxx + 1][mask] = rgb
    return (np.clip(img, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(ROOT / "SourceArt" / "Pickups" / "preview_chunks.png"))
    args = ap.parse_args()
    manifest = json.loads((GEN / "manifest_chunks.json").read_text(encoding="utf-8"))
    meshes = manifest["meshes"]
    rows = (len(meshes) + COLS - 1) // COLS
    sheet = Image.new("RGB", (COLS * TILE, rows * TILE), (20, 22, 26))
    draw = ImageDraw.Draw(sheet)
    for i, m in enumerate(meshes):
        tile = render(load_gltf(GEN / m["file"]))
        x, y = (i % COLS) * TILE, (i // COLS) * TILE
        sheet.paste(Image.fromarray(tile), (x, y))
        draw.text((x + 8, y + 6), f"{m['asset']}  {m['triangles']} tris", fill=(240, 240, 240))
        draw.text((x + 8, y + 20), " ".join(m["slots"]), fill=(255, 160, 80))
    out = Path(args.out)
    sheet.save(out)
    print(f"[preview] {len(meshes)} chunks -> {out}")


if __name__ == "__main__":
    main()
