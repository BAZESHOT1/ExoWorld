#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - offline software rasterizer for QA contact sheets.

Reads the generated glTF 2.0 files (no UE needed) and renders orthographic 3/4 views with a z-buffer,
Lambert + specular shading and preview material colours (emissive slots glow). Output PNGs:
    SourceArt/Stage52/qa_components_contact_sheet.png  (16 components, 4x4)
    SourceArt/Stage52/qa_blocks_contact_sheet.png      (10 blocks, 5x2)

Usage: python Scripts/stage52/render_stage52_preview.py [--only comp|blocks]
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
import s52_common as S  # noqa: E402

SRC = S.ROOT / "SourceArt" / "Stage52"
GEN = SRC / "Generated"

# bright preview colours for emissive slots (used by the offline renderer only)
EMISSIVE_PREVIEW = {
    "Comp_CrystalViolet": ((0.72, 0.42, 1.0), 3.0),
    "Comp_GlowCyan": ((0.25, 0.88, 1.0), 3.0),
    "Comp_GlowOrange": ((1.0, 0.55, 0.12), 3.0),
    "Comp_GlowUranium": ((0.30, 1.0, 0.72), 3.0),
    "Comp_GlowBlue": ((0.35, 0.55, 1.0), 3.0),
    "LED_Green": ((0.25, 1.0, 0.45), 3.0),
    "LED_Orange": ((1.0, 0.50, 0.10), 3.0),
    "LED_Cyan": ((0.22, 0.82, 1.0), 3.0),
    "LED_Red": ((1.0, 0.22, 0.16), 3.0),
    "SolarCells": ((0.07, 0.16, 0.42), 1.0),
    "WoodPlanks": ((0.56, 0.40, 0.24), 1.0),
    "WoodFrame": ((0.36, 0.25, 0.155), 1.0),
    "StoneBrick": ((0.48, 0.48, 0.47), 1.0),
    "MetalPanel": ((0.55, 0.60, 0.68), 1.0),
    "MetalOrange": ((0.95, 0.40, 0.085), 1.0),
    "MetalDark": ((0.16, 0.18, 0.21), 1.0),
    "MetalLight": ((0.80, 0.83, 0.87), 1.0),
    "Copper": ((0.86, 0.44, 0.20), 1.0),
    "DeviceMetal": ((0.19, 0.21, 0.24), 1.0),
    "Rubber": ((0.075, 0.08, 0.085), 1.0),
    "Concrete": ((0.56, 0.56, 0.55), 1.0),
}


def load_gltf_mesh(path: Path):
    doc = json.loads(path.read_text(encoding="utf-8"))
    raw = base64.b64decode(doc["buffers"][0]["uri"].split(",", 1)[1])
    mats = []
    for m in doc["materials"]:
        name = m.get("name", "")
        if name in EMISSIVE_PREVIEW:
            col, em = EMISSIVE_PREVIEW[name]
            col = np.array(col, float)
            spec = 0.9 if name in ("MetalPanel", "MetalLight", "Copper", "MetalOrange", "MetalDark", "DeviceMetal", "Concrete") else 0.3
        else:
            pbr = m["pbrMetallicRoughness"]
            col = np.array(pbr.get("baseColorFactor", [0.6, 0.6, 0.6])[:3], float)
            if name == "CompCarbon":
                col = col * 0.75
            met = float(pbr.get("metallicFactor", 0.0))
            rough = float(pbr.get("roughnessFactor", 0.6))
            em = 0.0
            spec = 0.95 * met + 0.18 * (1.0 - rough)
        mats.append((name, col, spec, em))

    def read_acc(idx):
        acc = doc["accessors"][idx]
        bv = doc["bufferViews"][acc["bufferView"]]
        off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
        ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[acc["type"]]
        dt = {5126: "<f4", 5123: "<u2", 5125: "<u4"}[acc["componentType"]]
        arr = np.frombuffer(raw, dtype=dt, count=acc["count"] * ncomp, offset=off)
        return arr.reshape(acc["count"], ncomp) if ncomp > 1 else arr

    tris = []
    for prim in doc["meshes"][0]["primitives"]:
        P = read_acc(prim["attributes"]["POSITION"]).astype(np.float64)
        # glTF (x, y_up, z) metres -> authoring (x, y, z_up) cm
        P = np.stack([P[:, 0], P[:, 2], P[:, 1]], axis=1) * 100.0
        # glTF is CCW in glTF space; the (x, y, z_up) <- (x, y_up=z, z=y) remap mirrors positions, so
        # front faces are CW (positive 2D cross with our y-down screen) in the authoring frame.
        idx = read_acc(prim["indices"]).astype(np.int64).reshape(-1, 3)
        mi = prim.get("material", 0)
        tris.append((P, idx, mi))
    return doc, mats, tris


def render_mesh(path: Path, W=380, H=300, az=56.0, el=26.0, ss=2, zoom=0.86):
    doc, mats, parts = load_gltf_mesh(path)
    allP = np.concatenate([P for P, _, _ in parts])
    ctr = 0.5 * (allP.min(axis=0) + allP.max(axis=0))
    a, e = math.radians(az), math.radians(el)
    # camera looks along -dir; dir points from scene toward camera
    d = np.array([math.cos(e) * math.cos(a), math.cos(e) * math.sin(a), math.sin(e)])
    f = -d
    upw = np.array([0.0, 0.0, 1.0])
    r = np.cross(f, upw)
    r /= np.linalg.norm(r)
    u = np.cross(r, f)
    # lights fixed in camera-ish space
    L1 = np.array([0.45, 0.35, 0.82]); L1 /= np.linalg.norm(L1)
    L1 = L1[0] * r + L1[1] * u + L1[2] * (-f)
    L2 = -0.6 * r + 0.5 * f + 0.4 * upw
    L2 /= np.linalg.norm(L2)
    Ws, Hs = W * ss, H * ss
    # fit
    rel = allP - ctr
    xs = rel @ r
    ys = rel @ u
    span = max(xs.max() - xs.min(), ys.max() - ys.min(), 1e-6)
    scale = zoom * min(Ws, Hs) / span
    cx, cy = (xs.max() + xs.min()) * 0.5, (ys.max() + ys.min()) * 0.5
    img = np.zeros((Hs, Ws, 3), dtype=np.float32)
    # subtle background gradient
    yy = np.linspace(0, 1, Hs)[:, None, None]
    img += (0.13 - 0.07 * yy) * np.array([0.85, 0.95, 1.15])
    zbuf = np.full((Hs, Ws), 1e18, dtype=np.float32)
    for P, idx, mi in parts:
        name, col, spec, em = mats[mi]
        relP = P - ctr
        X = (relP @ r - cx) * scale + Ws * 0.5
        Y = Hs * 0.5 - (relP @ u - cy) * scale
        Z = relP @ f  # larger = closer to camera
        Pc = np.stack([X, Y, Z], axis=1)
        T = Pc[idx]  # (n,3,3)
        e1 = T[:, 1] - T[:, 0]
        e2 = T[:, 2] - T[:, 0]
        fn = np.cross(e1, e2)  # screen-space normal; z>0 front (y flipped -> check sign)
        # glTF->authoring remap mirrors positions while indices stay in glTF order, so outward faces
        # project with a positive 2D cross product on our y-down screen.
        front = (fn[:, 2] > 1e-9) | (em > 0)
        # world normals for shading
        wn = np.cross(P[idx[:, 1]] - P[idx[:, 0]], P[idx[:, 2]] - P[idx[:, 0]])
        ln = np.linalg.norm(wn, axis=1, keepdims=True)
        wn = wn / np.maximum(ln, 1e-12)
        toward_cam = (wn @ d) < 0
        wn = np.where(toward_cam[:, None], -wn, wn)
        lam1 = np.clip(wn @ L1, 0, 1)
        lam2 = np.clip(wn @ L2, 0, 1)
        shade = 0.30 + 0.72 * lam1 + 0.26 * lam2
        specv = np.where(lam1 > 0.55, (lam1 - 0.55) ** 2 * 1.5 * spec, 0.0)
        for t_i in np.nonzero(front)[0]:
            x0, y0 = T[t_i, 0, 0], T[t_i, 0, 1]
            x1, y1 = T[t_i, 1, 0], T[t_i, 1, 1]
            x2, y2 = T[t_i, 2, 0], T[t_i, 2, 1]
            minx = max(int(math.floor(min(x0, x1, x2))), 0)
            maxx = min(int(math.ceil(max(x0, x1, x2))), Ws - 1)
            miny = max(int(math.floor(min(y0, y1, y2))), 0)
            maxy = min(int(math.ceil(max(y0, y1, y2))), Hs - 1)
            if minx > maxx or miny > maxy:
                continue
            area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
            if abs(area) < 1e-9:
                continue
            px = np.arange(minx, maxx + 1) + 0.5
            py = np.arange(miny, maxy + 1) + 0.5
            gx, gy = np.meshgrid(px, py)
            w0 = ((x1 - gx) * (y2 - gy) - (x2 - gx) * (y1 - gy)) / area
            w1 = ((x2 - gx) * (y0 - gy) - (x0 - gx) * (y2 - gy)) / area
            w2 = 1.0 - w0 - w1
            mask = (w0 >= -1e-4) & (w1 >= -1e-4) & (w2 >= -1e-4)
            if not mask.any():
                continue
            z = w0 * T[t_i, 0, 2] + w1 * T[t_i, 1, 2] + w2 * T[t_i, 2, 2]
            sub_z = zbuf[miny:maxy + 1, minx:maxx + 1]
            upd = mask & (z < sub_z)
            if not upd.any():
                continue
            sub_z[upd] = z[upd]
            col_pix = np.empty(upd.shape + (3,), dtype=np.float32)
            if em > 0:
                col_pix[:] = np.clip(col * 0.85 + 0.25 + 0.12 * lam1[t_i], 0, 1.2)
            else:
                col_pix[:] = np.clip(col * shade[t_i] + specv[t_i] * np.array([0.95, 0.97, 1.0]), 0, 1)
            sub_img = img[miny:maxy + 1, minx:maxx + 1]
            sub_img[upd] = col_pix[upd]
    out = Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8), "RGB")
    if ss > 1:
        out = out.resize((W, H), Image.LANCZOS)
    return out


def make_sheet(dest: Path, items, cols, cell_w, cell_h, az=56.0, el=26.0):
    rows = int(math.ceil(len(items) / cols))
    pad, top = 8, 26
    W = cols * (cell_w + pad) + pad
    H = rows * (cell_h + top + pad) + pad
    sheet = Image.new("RGB", (W, H), (22, 25, 30))
    draw = ImageDraw.Draw(sheet)
    for k, (label, path, tri_note) in enumerate(items):
        cx = pad + (k % cols) * (cell_w + pad)
        cy = pad + (k // cols) * (cell_h + top + pad)
        im = render_mesh(path, W=cell_w, H=cell_h, az=az, el=el)
        sheet.paste(im, (cx, cy + top))
        draw.rectangle([cx, cy + top, cx + cell_w - 1, cy + top + cell_h - 1], outline=(55, 62, 72))
        draw.text((cx + 4, cy + 5), label, fill=(240, 200, 140))
        draw.text((cx + 4, cy + 15 - 2), tri_note, fill=(150, 160, 175))
    dest.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(dest)
    print(f"[preview] {dest} ({sheet.size[0]}x{sheet.size[1]})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    if args.only in ("", "comp"):
        man = json.loads((GEN / "Components" / "manifest_components.json").read_text(encoding="utf-8"))
        items = [(m["asset"].replace("SM_Comp_", ""), GEN / "Components" / m["file"], f"{m['triangles']} tris") for m in man["meshes"]]
        make_sheet(SRC / "qa_components_contact_sheet.png", items, 4, 360, 270)
    if args.only in ("", "blocks"):
        man = json.loads((GEN / "Blocks" / "manifest_blocks.json").read_text(encoding="utf-8"))
        items = [(m["asset"].replace("SM_Con_", ""), GEN / "Blocks" / m["file"], f"{m['triangles']} tris") for m in man["meshes"]]
        make_sheet(SRC / "qa_blocks_contact_sheet.png", items, 4, 420, 330, az=40.0, el=24.0)


if __name__ == "__main__":
    main()
