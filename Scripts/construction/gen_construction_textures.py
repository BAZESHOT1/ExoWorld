#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5 (Agent BLOCKS) - procedural tiling PBR texture sets (numpy + PIL, deterministic).

Writes 1024^2 (2048^2 for wood planks & stone masonry) tiling texture sets to
SourceArt/Construction/Textures/:
    T_<Name>_D.png    albedo (sRGB)
    T_<Name>_N.png    tangent normal map (DirectX / green-down, linear)
    T_<Name>_ORM.png  packed occlusion (R) / roughness (G) / metallic (B), linear

Sets:
    WoodPlanks   horizontal planks, grain streaks, butt joints, nail dots, knots, grooves
    WoodFrame    dark structural timber, strong grain, saw grooves, scratches
    StoneBrick   irregular masonry courses, rounded bricks, inset mortar, per-brick tint, pores
    MetalPanel   painted steel panels, 2x2 seams, rivets, scratches, grime
    DeviceMetal  dark gunmetal, brushed streaks, scratches, fine panel seam
    SolarCells   single polycrystalline blue cell with silver busbars/fingers/border (glassy)
    Rubber       dark rubber with horizontal ribs and pebble grain

Usage:  python Scripts/construction/gen_construction_textures.py [--out DIR] [--only NAME]
"""
from __future__ import annotations

import argparse
import math
import time
from pathlib import Path

import numpy as np
from PIL import Image

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
DEFAULT_OUT = ROOT / "SourceArt" / "Construction" / "Textures"


# =============================================================================================
# helpers
# =============================================================================================

def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0 + 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def tile_noise(h, w, rng, fx, fy, octaves=4, gain=0.55, lac=2.0):
    """Tileable band-limited Gaussian noise (unit std). fx / fy = characteristic cycles per tile along X / Y."""
    fy_freq = np.fft.fftfreq(h)[:, None] * h
    fx_freq = np.fft.fftfreq(w)[None, :] * w
    out = np.zeros((h, w), dtype=np.float64)
    amp = 1.0
    tot = 0.0
    cx, cy = float(fx), float(fy)
    for _ in range(octaves):
        filt = np.exp(-2.0 * ((fx_freq / max(cx, 1e-3)) ** 2 + (fy_freq / max(cy, 1e-3)) ** 2))
        ph = rng.uniform(0.0, 2.0 * np.pi, (h, w))
        n = np.fft.ifft2(filt * np.exp(1j * ph)).real
        sd = float(n.std())
        if sd > 1e-12:
            n /= sd
        out += amp * n
        tot += amp
        amp *= gain
        cx *= lac
        cy *= lac
    return out / max(tot, 1e-9)


def normal_from_height(H, strength):
    """H in [0,1] (rows = image down). DirectX-style tangent normal map encoded 0..1 (G = green down)."""
    dx = (np.roll(H, -1, axis=1) - np.roll(H, 1, axis=1)) * 0.5
    dy = (np.roll(H, -1, axis=0) - np.roll(H, 1, axis=0)) * 0.5
    nx = -dx * strength
    ny = -dy * strength  # DirectX (green down)
    nz = np.ones_like(H)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    n = np.stack([nx / ln, ny / ln, nz / ln], axis=-1)
    return np.clip(n * 0.5 + 0.5, 0.0, 1.0)


def grid(h, w):
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float64)
    return xx, yy


def circ_dist(a, period):
    """Signed circular distance in [-period/2, period/2)."""
    return (a + period * 0.5) % period - period * 0.5


def mix_rgb(a, b, m):
    """a,b: (H,W,3) or rgb tuples; m: (H,W) mask."""
    a = np.asarray(a, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    if a.ndim == 1:
        a = a[None, None, :]
    if b.ndim == 1:
        b = b[None, None, :]
    return a * (1.0 - m[..., None]) + b * m[..., None]


def mix1(a, b, m):
    return a * (1.0 - m) + b * m


def stamp_dots(mask, s, dots, radius, wrap=True, soft=1.5):
    """Adds anti-aliased circular dots (centre, radius) to a 0..1 mask (in place)."""
    r = int(math.ceil(radius + soft))
    for (cx, cy, rr) in dots:
        cx = int(round(cx)) % s
        cy = int(round(cy)) % s
        ys = np.arange(cy - r, cy + r + 1)
        xs = np.arange(cx - r, cx + r + 1)
        if wrap:
            yy = ys % s
            xx = xs % s
        else:
            yy = ys[(ys >= 0) & (ys < s)]
            xx = xs[(xs >= 0) & (xs < s)]
        if len(yy) == 0 or len(xx) == 0:
            continue
        d = np.sqrt((xs[None, :] - cx) ** 2 + (ys[:, None] - cy) ** 2)
        v = 1.0 - smoothstep(rr - soft * 0.5, rr + soft * 0.5, d)
        if wrap:
            sub = mask[np.ix_(yy, xx)]
            mask[np.ix_(yy, xx)] = np.maximum(sub, v)
        else:
            # clip indices for slices
            y0 = max(0, cy - r)
            x0 = max(0, cx - r)
            sub = mask[y0:y0 + len(yy), x0:x0 + len(xx)]
            mask[y0:y0 + len(yy), x0:x0 + len(xx)] = np.maximum(sub, v[:sub.shape[0], :sub.shape[1]])


def stamp_segments(mask, s, rng, count, len_range, width, angle_deg=None, spread=35.0, wrap=True, curve=0.0):
    """Rasterises thin random line segments into a 0..1 mask (in place). Lines wrap around tile edges."""
    for _ in range(count):
        x0 = rng.uniform(0, s)
        y0 = rng.uniform(0, s)
        L = rng.uniform(*len_range)
        if angle_deg is None:
            ang = rng.uniform(0, 2 * math.pi)
        else:
            ang = math.radians(angle_deg + rng.uniform(-spread, spread))
        dx = math.cos(ang)
        dy = math.sin(ang)
        w = width * rng.uniform(0.7, 1.35)
        steps = max(2, int(L / max(w * 0.8, 1.0)))
        ts = np.linspace(0.0, 1.0, steps)
        bend = rng.uniform(-curve, curve)
        for t in ts:
            px = x0 + dx * L * t - dy * L * bend * 4.0 * t * (1.0 - t)
            py = y0 + dy * L * t + dx * L * bend * 4.0 * t * (1.0 - t)
            fade = 1.0 - 0.65 * abs(2.0 * t - 1.0) ** 2
            r = max(0.6, w * 0.5 * fade)
            ix = int(round(px)) % s
            iy = int(round(py)) % s
            rr = int(math.ceil(r + 1.0))
            ys = np.arange(iy - rr, iy + rr + 1)
            xs = np.arange(ix - rr, ix + rr + 1)
            d = np.sqrt((xs[None, :] - px) ** 2 + (ys[:, None] - py) ** 2)
            v = (1.0 - smoothstep(r - 0.6, r + 0.8, d)) * fade
            if wrap:
                np.maximum.at(mask, (ys[:, None] % s, xs[None, :] % s), v)
            else:
                ok_y = (ys >= 0) & (ys < s)
                ok_x = (xs >= 0) & (xs < s)
                if ok_y.any() and ok_x.any():
                    sub = mask[np.ix_(ys[ok_y], xs[ok_x])]
                    mask[np.ix_(ys[ok_y], xs[ok_x])] = np.maximum(sub, v[np.ix_(ok_y, ok_x)])


def save_set(out_dir: Path, name: str, albedo, height, normal_strength, ao, rough, metal):
    out_dir.mkdir(parents=True, exist_ok=True)
    d = np.clip(albedo, 0.0, 1.0)
    n = normal_from_height(height, normal_strength)
    orm = np.stack([np.clip(ao, 0, 1), np.clip(rough, 0, 1), np.clip(metal, 0, 1)], axis=-1)
    for suffix, arr in (("D", d), ("N", n), ("ORM", orm)):
        img = Image.fromarray(np.round(arr * 255.0).astype(np.uint8), "RGB")
        path = out_dir / f"T_{name}_{suffix}.png"
        img.save(path, optimize=False, compress_level=6)
    return {"set": name, "size": int(d.shape[0]), "files": [f"T_{name}_{s}.png" for s in ("D", "N", "ORM")]}


# =============================================================================================
# T_WoodPlanks (2048): 5 horizontal planks per tile, grain along X, butt joints, nails, knots
# =============================================================================================

def make_wood_planks(out_dir: Path, seed: int = 1101):
    s = 2048
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    u = xx / s
    v = yy / s
    planks = 5
    row_h = s / planks
    pv = v * planks
    pi = np.floor(pv).astype(int) % planks
    ly = pv - np.floor(pv)  # 0..1 inside plank
    dy = np.minimum(ly, 1.0 - ly) * row_h  # px distance to plank seam

    # --- grain: long streaks along X, fine tight fibres
    g_lo = tile_noise(s, s, rng, 1.4, 22, octaves=4, gain=0.55)
    g_hi = tile_noise(s, s, rng, 3.0, 120, octaves=2, gain=0.5)
    grain = 0.72 * g_lo + 0.28 * g_hi
    gn = np.clip(0.5 + 0.26 * grain, 0.0, 1.0)

    # --- per-plank palette
    palette = np.array([
        [0.63, 0.46, 0.28], [0.55, 0.39, 0.233], [0.69, 0.52, 0.32],
        [0.51, 0.365, 0.222], [0.60, 0.445, 0.285],
    ])
    pb = palette[rng.permutation(planks)]
    base = pb[pi]

    # --- butt joints + nails + knots per plank
    open_m = np.ones((s, s), dtype=np.float64)
    nail_m = np.zeros((s, s), dtype=np.float64)
    knot_m = np.zeros((s, s), dtype=np.float64)
    joint_xs = [rng.uniform(0.18, 0.82) for _ in range(planks)]
    if True:
        joint_xs[2] = (joint_xs[2] + 0.5) % 1.0
    for r in range(planks):
        yc = (r + 0.5) * row_h
        # joint groove vertical across this plank
        dxj = np.abs(circ_dist(xx - joint_xs[r] * s, s))
        in_row = (pi == r)
        groove_j = 1.0 - (1.0 - smoothstep(1.0, 4.5, dxj)) * 0.92
        open_m = np.where(in_row, open_m * groove_j, open_m)
        # nails either side of the joint
        dots = []
        for sgn in (-1, 1):
            for sy in (-0.26, 0.26):
                dots.append(((joint_xs[r] * s + sgn * 30.0) % s, yc + sy * row_h, 9.5))
        tmp = np.zeros((s, s))
        stamp_dots(tmp, s, dots, 9.5)
        nail_m = np.maximum(nail_m, tmp * in_row)
        # occasional knot
        if rng.random() < 0.75:
            kx = rng.uniform(0.05, 0.95) * s
            ky = yc + rng.uniform(-0.18, 0.18) * row_h
            dkx = circ_dist(xx - kx, s) / 46.0
            dky = (yy - ky) / 17.0
            dk = np.sqrt(dkx * dkx + dky * dky)
            km = (1.0 - smoothstep(0.55, 1.25, dk)) * (0.75 + 0.25 * np.cos(dk * 9.0) ** 2)
            knot_m = np.maximum(knot_m, km * in_row)

    seam = 1.0 - smoothstep(1.2, 6.0, dy)  # 1 in the groove between planks
    open_m = open_m * (1.0 - 0.94 * seam)
    open_c = np.clip(open_m, 0.0, 1.0)

    # --- height
    H = 0.24 + 0.72 * open_c
    H += 0.035 * grain * open_c
    H += 0.025 * np.sin(np.pi * ly) * open_c  # soft cup per plank
    H = lerp(H, 0.42, nail_m * 0.85)
    H = lerp(H, H + 0.05, knot_m)

    # --- albedo
    col = base * (0.84 + 0.26 * gn[..., None])
    # warm highlights on late-wood streaks
    streak = np.clip(0.5 + 0.35 * g_lo, 0, 1)
    col = col * (0.93 + 0.12 * streak[..., None])
    col = mix_rgb(col, np.array([0.30, 0.205, 0.12]), (1.0 - open_c) * 0.80)  # dark grooves
    col = mix_rgb(col, np.array([0.29, 0.19, 0.105]), knot_m * 0.72)
    col = mix_rgb(col, np.array([0.36, 0.37, 0.40]), nail_m * 0.95)
    col = col * (1.0 - 0.10 * (1.0 - np.exp(-dy / 26.0))[..., None])  # dirt near seams

    # --- ORM
    ao = 0.40 + 0.60 * open_c
    ao = lerp(ao, 0.90, nail_m)
    rough = 0.72 + 0.12 * (1.0 - gn) + 0.10 * (1.0 - open_c) - 0.06 * knot_m
    rough = lerp(rough, 0.42, nail_m)
    metal = nail_m * 0.95
    info = save_set(out_dir, "WoodPlanks", col, H, 9.0, ao, rough, metal)
    info["desc"] = "5 horizontal planks, grain streaks, butt joints, nails, knots"
    return info


# =============================================================================================
# T_WoodFrame (1024): dark structural timber, strong grain, saw grooves, scratches
# =============================================================================================

def make_wood_frame(out_dir: Path, seed: int = 1202):
    s = 1024
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    v = yy / s
    g1 = tile_noise(s, s, rng, 1.1, 34, octaves=4, gain=0.57)
    g2 = tile_noise(s, s, rng, 2.4, 150, octaves=2, gain=0.5)
    grain = 0.74 * g1 + 0.26 * g2
    gn = np.clip(0.5 + 0.27 * grain, 0.0, 1.0)
    low = tile_noise(s, s, rng, 2.0, 6.0, octaves=2, gain=0.5)

    # saw cuts: two shallow horizontal grooves per tile + a couple of lengthwise splits
    d1 = np.abs(circ_dist(v - 0.34, 1.0)) * s
    d2 = np.abs(circ_dist(v - 0.71, 1.0)) * s
    cut = np.maximum(1.0 - smoothstep(0.8, 3.2, d1), 1.0 - smoothstep(0.8, 3.2, d2))
    split = np.zeros((s, s))
    stamp_segments(split, s, rng, 5, (180, 520), 2.2, angle_deg=0.0, spread=1.6, wrap=True)

    sc = np.zeros((s, s))
    stamp_segments(sc, s, rng, 26, (50, 190), 1.2, angle_deg=0.0, spread=24.0, wrap=True)

    H = 0.55 + 0.10 * grain - 0.30 * cut * 0.8 - 0.30 * split - 0.12 * sc + 0.04 * low
    H = np.clip(H, 0.0, 1.0)

    base = np.array([0.40, 0.285, 0.175])
    col = base[None, None, :] * (0.80 + 0.30 * gn[..., None]) * (0.94 + 0.10 * low[..., None])
    dark = np.clip(1.0 - smoothstep(-0.2, 0.5, g1), 0, 1) * 0.35
    col = mix_rgb(col, np.array([0.24, 0.16, 0.095]), dark)
    col = mix_rgb(col, np.array([0.20, 0.135, 0.08]), np.clip(cut * 0.8 + split * 0.8, 0, 1))
    col = mix_rgb(col, np.array([0.58, 0.44, 0.29]), sc * 0.45)

    ao = 1.0 - 0.5 * np.clip(cut + split, 0, 1) - 0.12 * sc
    rough = 0.78 + 0.10 * (1.0 - gn) + 0.08 * np.clip(cut + split, 0, 1) - 0.05 * sc
    metal = np.zeros((s, s))
    info = save_set(out_dir, "WoodFrame", col, H, 7.0, ao, rough, metal)
    info["desc"] = "dark structural timber beams, strong grain, saw grooves, scratches"
    return info


# =============================================================================================
# T_StoneBrick (2048): irregular masonry courses with rounded bricks + inset mortar
# =============================================================================================

def make_stone_brick(out_dir: Path, seed: int = 1303):
    s = 2048
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)

    courses = 6
    # course boundaries (px), jittered and wrapped
    hs = np.array([1.0 + rng.uniform(-0.16, 0.16) for _ in range(courses)])
    hs = hs / hs.sum() * s
    yb = np.concatenate([[0.0], np.cumsum(hs)])[:-1] + rng.uniform(0, 40)

    brick_id = -np.ones((s, s), dtype=np.int32)
    edge_d = np.zeros((s, s), dtype=np.float64)  # distance inside brick to nearest brick edge (px)
    bricks = []
    bid = 0
    for c in range(courses):
        n = int(rng.integers(3, 5))  # 3 or 4 bricks per course
        ws = np.array([1.0 + rng.uniform(-0.28, 0.28) for _ in range(n)])
        ws = ws / ws.sum() * s
        xb = np.cumsum(np.concatenate([[0.0], ws]))[:-1] + rng.uniform(0, 200)
        y0 = yb[c] % s
        y1 = y0 + hs[c]
        hh = hs[c] * 0.5
        for j in range(n):
            x0 = xb[j] % s
            ww = ws[j]
            # pixel indices covered by this brick (with wrap)
            ys = np.arange(int(math.floor(y0)), int(math.ceil(y1)))
            xs = np.arange(int(math.floor(x0)), int(math.ceil(x0 + ww)))
            yc = (y0 + y1) * 0.5
            xc = x0 + ww * 0.5
            # rounded-box sdf in local space
            r_corner = min(hh, ww * 0.5) * rng.uniform(0.22, 0.34)
            qx = np.abs(xs[None, :] - xc) - (ww * 0.5 - r_corner)
            qy = np.abs(ys[:, None] - yc) - (hh - r_corner)
            sd = np.sqrt(np.maximum(qx, 0.0) ** 2 + np.maximum(qy, 0.0) ** 2) + np.minimum(np.maximum(qx, qy), 0.0) - r_corner
            # irregular chunk: perturb boundary with smooth noise (per-brick phase)
            ph = rng.uniform(0, 6.28)
            wob = 3.0 * np.sin(xs[None, :] * 0.011 + ph) * np.cos(ys[:, None] * 0.017 + ph * 1.7)
            sd = sd - wob
            # corner chips
            chip = 0.0
            ix = ys[:, None] % s
            iy_idx = xs[None, :] % s
            sub_sd = sd
            cur = brick_id[np.ix_(ix[:, 0], iy_idx[0])]
            take = (sub_sd < 0) & (cur < 0)
            if take.any():
                brick_id[np.ix_(ix[:, 0], iy_idx[0])] = np.where(take, bid, cur)
                sub_ed = -sub_sd
                sub_e = edge_d[np.ix_(ix[:, 0], iy_idx[0])]
                edge_d[np.ix_(ix[:, 0], iy_idx[0])] = np.where(take, sub_ed, sub_e)
            bricks.append((bid, rng.uniform(0, 1), rng.uniform(0, 1)))
            bid += 1

    mortar_gap = 7.5
    bevel = smoothstep(0.0, 13.0, edge_d - mortar_gap * 0.5)  # 0 at mortar seam -> 1 inside brick
    in_br = (brick_id >= 0) & (edge_d > mortar_gap * 0.5)
    fill = np.where(in_br, bevel, 0.0)

    # --- noise
    n_lo = tile_noise(s, s, rng, 9, 9, octaves=3, gain=0.55)
    n_mid = tile_noise(s, s, rng, 34, 34, octaves=3, gain=0.55)
    n_fine = tile_noise(s, s, rng, 150, 150, octaves=2, gain=0.5)
    n_mortar = tile_noise(s, s, rng, 46, 46, octaves=2, gain=0.5)

    # --- per-brick colour
    bp = np.array([
        [0.50, 0.505, 0.515], [0.445, 0.45, 0.47], [0.565, 0.545, 0.505],
        [0.475, 0.49, 0.515], [0.53, 0.50, 0.455], [0.42, 0.43, 0.455],
        [0.54, 0.52, 0.50], [0.46, 0.47, 0.44],
    ])
    order = rng.permutation(len(bp))
    bcol = np.zeros((s, s, 3))
    valid = np.clip(brick_id, 0, None)
    for b in range(bid):
        bcol[brick_id == b] = bp[order[b % len(bp)]] * (1.0 + rng.uniform(-0.06, 0.06))

    # mineral speckles + dark pores + lighter quartz blotches
    col = bcol * (1.0 + 0.075 * n_lo[..., None] + 0.055 * n_mid[..., None] + 0.035 * n_fine[..., None])
    pore = smoothstep(1.05, 1.75, n_fine + 0.35 * n_mid)
    col = mix_rgb(col, np.array([0.23, 0.23, 0.24]), pore * 0.55)
    quartz = smoothstep(1.0, 1.9, n_mid - 0.4 * n_lo)
    col = mix_rgb(col, np.array([0.70, 0.69, 0.66]), quartz * 0.45)

    # mortar
    mcol = np.array([0.575, 0.565, 0.53])[None, None, :] * (1.0 + 0.09 * n_mortar[..., None] + 0.04 * n_fine[..., None])
    # grime halo near mortar on brick edges
    halo = (1.0 - smoothstep(0.0, 0.55, bevel)) * in_br
    col = col * (1.0 - 0.20 * halo[..., None])
    albedo = mcol * (1.0 - fill[..., None]) + col * fill[..., None]

    # --- height: mortar recessed, bricks raised with rounded shoulders + rough face
    H = 0.16 + 0.06 * n_mortar + 0.74 * fill * (0.92 + 0.08 * n_mid) + 0.045 * n_fine * fill + 0.05 * n_lo * fill
    H = np.clip(H, 0.0, 1.0)

    ao = 0.36 + 0.64 * np.clip(fill * 1.05, 0, 1) + 0.06 * np.clip(-n_fine, 0, 1) * fill
    ao = np.clip(ao, 0, 1)
    rough = lerp(0.95, 0.83 + 0.055 * n_mid + 0.03 * n_fine, fill)
    rough = np.clip(rough, 0, 1)
    metal = np.zeros((s, s))
    info = save_set(out_dir, "StoneBrick", albedo, H, 13.0, ao, rough, metal)
    info["desc"] = f"irregular masonry: {courses} courses / {bid} bricks, mortar, pores, per-brick tint"
    return info


# =============================================================================================
# T_MetalPanel (1024): painted steel panels 2x2 per tile, seams, rivets, scratches, grime
# =============================================================================================

def make_metal_panel(out_dir: Path, seed: int = 1404):
    s = 1024
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    u = xx / s
    v = yy / s
    # distance to the 2x2 panel seams (at u,v = 0 and 0.5 multiples of 0.5)
    fx = np.abs(circ_dist(u * 2.0, 1.0)) / 2.0 * s  # px to nearest vertical seam
    fy = np.abs(circ_dist(v * 2.0, 1.0)) / 2.0 * s
    ds = np.minimum(fx, fy)
    seam = 1.0 - smoothstep(1.2, 6.5, ds)
    shoulder = 1.0 - smoothstep(4.0, 16.0, ds)

    # rivets along the seams (spacing 64px, offset 13px from seam, both sides)
    riv = np.zeros((s, s))
    spacing = s / 16.0
    for k in range(16):
        c = (k + 0.5) * spacing
        off = 14.0
        dots = [(c, off, 4.2), (c, s / 2 + off, 4.2), (c, s / 2 - off, 4.2), (c, s - off, 4.2),
                (off, c, 4.2), (s / 2 + off, c, 4.2), (s / 2 - off, c, 4.2), (s - off, c, 4.2)]
        stamp_dots(riv, s, dots, 4.2, soft=1.2)
    riv *= (1.0 - seam) * (1.0 - smoothstep(20.0, 26.0, ds))  # keep clear of the seam centre

    # scratches: random orientation, a few long ones
    sc_a = np.zeros((s, s))
    stamp_segments(sc_a, s, rng, 46, (25, 120), 1.1, angle_deg=None, wrap=True)
    stamp_segments(sc_a, s, rng, 9, (150, 380), 1.5, angle_deg=None, wrap=True)
    sc = np.clip(sc_a, 0, 1) * (1.0 - seam * 0.7)

    n_lo = tile_noise(s, s, rng, 2.2, 2.2, octaves=3, gain=0.5)
    n_mid = tile_noise(s, s, rng, 10, 10, octaves=2, gain=0.5)
    n_fine = tile_noise(s, s, rng, 110, 110, octaves=2, gain=0.5)
    brushed = tile_noise(s, s, rng, 220, 14, octaves=2, gain=0.5)

    # paint: neutral light grey (tinted per material instance)
    paint = np.array([0.80, 0.815, 0.835])
    col = paint[None, None, :] * (0.955 + 0.035 * n_lo[..., None] + 0.022 * n_mid[..., None] + 0.018 * brushed[..., None])
    # grime gathering along seams/shoulders
    col = col * (1.0 - 0.20 * shoulder[..., None] * (0.6 + 0.4 * (n_lo * 0.5 + 0.5))[..., None])
    # chipped paint / exposed metal on scratches
    chip = sc
    col = mix_rgb(col, np.array([0.66, 0.68, 0.72]), chip * 0.85)
    col = mix_rgb(col, np.array([0.62, 0.635, 0.66]), riv * 0.65)
    col = mix_rgb(col, np.array([0.26, 0.27, 0.29]), seam * 0.88)

    H = 0.62 + 0.03 * n_lo + 0.012 * n_fine + 0.015 * brushed
    H = H - 0.56 * seam * (0.9 + 0.1 * n_mid)
    H = H + 0.30 * riv
    H = H - 0.10 * chip
    H = np.clip(H, 0.0, 1.0)

    ao = 0.45 + 0.55 * (1.0 - seam * 0.9) - 0.10 * shoulder * (1.0 - seam)
    ao = np.clip(ao + 0.05 * riv, 0, 1)
    rough = 0.42 + 0.05 * n_mid + 0.03 * n_fine + 0.06 * shoulder - 0.10 * chip + 0.20 * seam - 0.05 * riv
    rough = np.clip(rough, 0.15, 0.95)
    metal = 0.08 + 0.82 * np.clip(chip + 0.55 * riv, 0, 1) + 0.25 * seam
    metal = np.clip(metal, 0, 1)
    info = save_set(out_dir, "MetalPanel", col, H, 7.5, ao, rough, metal)
    info["desc"] = "painted steel panels 2x2 per tile, seams, rivets, scratches, grime (neutral paint, tint in MI)"
    return info


# =============================================================================================
# T_DeviceMetal (1024): dark gunmetal, brushed, scratches, subtle seam
# =============================================================================================

def make_device_metal(out_dir: Path, seed: int = 1505):
    s = 1024
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    v = yy / s
    fx = np.abs(circ_dist(xx / s, 1.0)) * s  # seam at u = 0 (tile border)
    fy = np.abs(circ_dist(v - 0.5, 1.0)) * s * 0.5
    seam = np.maximum(1.0 - smoothstep(0.8, 3.6, fx), 0.7 * (1.0 - smoothstep(0.6, 2.4, fy)))

    brushed = tile_noise(s, s, rng, 190, 16, octaves=2, gain=0.5)
    n_fine = tile_noise(s, s, rng, 140, 140, octaves=2, gain=0.5)
    n_lo = tile_noise(s, s, rng, 2.5, 2.5, octaves=3, gain=0.5)
    sc = np.zeros((s, s))
    stamp_segments(sc, s, rng, 22, (30, 150), 1.1, angle_deg=None, wrap=True)

    base = np.array([0.205, 0.22, 0.245])
    col = base[None, None, :] * (1.0 + 0.11 * brushed[..., None] * 0.45 + 0.06 * n_lo[..., None] + 0.035 * n_fine[..., None])
    col = mix_rgb(col, np.array([0.44, 0.46, 0.50]), sc * 0.55)
    col = mix_rgb(col, np.array([0.10, 0.105, 0.115]), seam * 0.75)

    H = 0.55 + 0.035 * brushed + 0.03 * n_lo + 0.015 * n_fine - 0.10 * sc - 0.35 * seam
    H = np.clip(H, 0.0, 1.0)

    ao = np.clip(0.86 - 0.45 * seam + 0.08 * (n_lo * 0.3 + 0.5), 0, 1)
    rough = np.clip(0.44 + 0.06 * n_lo + 0.04 * n_fine - 0.08 * sc + 0.16 * seam - 0.03 * brushed, 0.2, 0.9)
    metal = np.clip(0.92 - 0.10 * (n_lo * 0.3 + 0.5) - 0.25 * seam, 0, 1)
    info = save_set(out_dir, "DeviceMetal", col, H, 6.0, ao, rough, metal)
    info["desc"] = "dark gunmetal, brushed streaks, scratches, subtle panel seam"
    return info


# =============================================================================================
# T_SolarCells (1024): one polycrystalline blue cell with silver border, busbars, fingers
# =============================================================================================

def make_solar_cells(out_dir: Path, seed: int = 1606):
    s = 1024
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    margin = 16.0
    dxe = np.minimum(xx, s - 1 - xx)
    dye = np.minimum(yy, s - 1 - yy)
    de = np.minimum(dxe, dye) - margin  # <0 border
    border = 1.0 - smoothstep(-1.0, 2.0, de)
    bevel = smoothstep(0.0, 14.0, de)  # 0 at border edge -> 1 inside

    # --- polycrystalline grains (voronoi, nearest site)
    ns = 140
    sx = rng.uniform(0, s, ns)
    sy = rng.uniform(0, s, ns)
    d1 = np.full((s, s), 1e18)
    idx = np.zeros((s, s), dtype=np.int32)
    for k in range(ns):
        dk = (xx - sx[k]) ** 2 + (yy - sy[k]) ** 2
        m = dk < d1
        d1 = np.where(m, dk, d1)
        idx = np.where(m, k, idx)
    grain_tone = np.clip(rng.normal(0.0, 1.0, ns), -1.6, 1.6)
    grain_hue = np.clip(rng.normal(0.0, 1.0, ns), -1.6, 1.6)
    gt = grain_tone[idx]
    gh = grain_hue[idx]
    # neighbour "grain boundary" line (distance to closest other grain)
    gb = np.full((s, s), 1e18)
    for k in range(ns):
        dk = np.sqrt((xx - sx[k]) ** 2 + (yy - sy[k]) ** 2)
        gb = np.minimum(gb, np.where(idx == k, 1e18, dk))
    gd = np.sqrt(d1)
    gedge = 1.0 - smoothstep(0.0, 2.6, gb - gd)

    n_fine = tile_noise(s, s, rng, 150, 150, octaves=2, gain=0.5)
    n_lo = tile_noise(s, s, rng, 5, 5, octaves=2, gain=0.5)

    # cell blue: base + grain tone variation + bright/dark blue hue shift
    blue = np.array([0.085, 0.20, 0.455])
    cell = blue[None, None, :] * (1.0 + 0.15 * gt[..., None] + 0.035 * n_fine[..., None] + 0.05 * n_lo[..., None])
    cell[..., 0] += 0.030 * gh * 0.5
    cell[..., 2] += 0.075 * gh
    cell[..., 1] += 0.022 * gt
    cell = mix_rgb(cell, np.array([0.05, 0.115, 0.27]), gedge * 0.38)

    # fingers (fine horizontal lines) and busbars (3 vertical bars)
    fy = np.abs(circ_dist(yy, 16.0))  # spacing 16 px
    finger = (1.0 - smoothstep(0.4, 1.6, fy)) * (1.0 - border)
    bus = np.zeros((s, s))
    for bx in (0.25, 0.50, 0.75):
        bus = np.maximum(bus, 1.0 - smoothstep(5.0, 7.5, np.abs(xx - bx * s)))
    bus *= (1.0 - border)
    silver = np.array([0.80, 0.82, 0.85])
    col = cell * bevel[..., None] + (1.0 - bevel[..., None]) * 0.0
    col = mix_rgb(col, np.array([0.30, 0.38, 0.56]), (1.0 - bevel) * 0.6)
    col = mix_rgb(col, silver * 0.92, np.clip(finger * 0.50, 0, 1))
    col = mix_rgb(col, silver, bus * 0.95)
    # silver border frame with inner dark gap line
    frame_col = np.array([0.70, 0.72, 0.75])[None, None, :] * (1.0 + 0.05 * n_lo[..., None] + 0.025 * n_fine[..., None])
    col = frame_col * border[..., None] + col * (1.0 - border[..., None])

    # height
    H = 0.42 + 0.015 * n_fine + 0.02 * n_lo + 0.06 * finger + 0.16 * bus
    H = H * bevel ** 0.5
    H = lerp(H * 0.85 + 0.12, 0.88 + 0.02 * n_lo, border)
    H = np.clip(H, 0.0, 1.0)

    ao = np.clip(0.78 + 0.22 * bevel + 0.04 * np.clip(-n_fine, 0, 1), 0, 1)
    ao = lerp(ao, 1.0, border)
    rough = 0.11 + 0.035 * (n_fine * 0.3 + 0.5) + 0.03 * gt * 0.5
    rough = lerp(rough, 0.26, np.clip(finger * 0.5 + bus * 0.9, 0, 1))
    rough = lerp(rough, 0.24, border)
    rough = np.clip(rough, 0.05, 0.6)
    metal = np.clip(0.30 + 0.60 * np.clip(finger * 0.4 + bus + border, 0, 1), 0, 1)
    info = save_set(out_dir, "SolarCells", col, H, 5.0, ao, rough, metal)
    info["desc"] = "single polycrystalline blue cell: voronoi grains, silver busbars/fingers/border, glassy"
    return info


# =============================================================================================
# T_Rubber (1024): dark rubber with horizontal ribs + pebble grain
# =============================================================================================

def make_rubber(out_dir: Path, seed: int = 1707):
    s = 1024
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    v = yy / s
    # 8 horizontal ribs per tile (128 px), raised with soft cosine window
    rib_phase = (v * 8.0) % 1.0
    rib = smoothstep(0.18, 0.36, rib_phase) * (1.0 - smoothstep(0.64, 0.82, rib_phase))
    n_fine = tile_noise(s, s, rng, 130, 130, octaves=2, gain=0.5)
    n_mid = tile_noise(s, s, rng, 34, 34, octaves=2, gain=0.5)
    n_lo = tile_noise(s, s, rng, 4, 4, octaves=2, gain=0.5)
    sc = np.zeros((s, s))
    stamp_segments(sc, s, rng, 14, (25, 90), 1.0, angle_deg=None, wrap=True)

    base = np.array([0.082, 0.085, 0.092])
    col = base[None, None, :] * (1.0 + 0.16 * rib[..., None] + 0.07 * n_fine[..., None] + 0.05 * n_lo[..., None] + 0.05 * n_mid[..., None])
    col = mix_rgb(col, np.array([0.21, 0.215, 0.225]), sc * 0.45)

    H = 0.40 + 0.34 * rib + 0.045 * n_fine + 0.035 * n_mid + 0.03 * n_lo - 0.06 * sc
    H = np.clip(H, 0.0, 1.0)
    ao = np.clip(0.60 + 0.40 * rib + 0.05 * np.clip(n_mid, 0, 1), 0, 1)
    rough = np.clip(0.86 + 0.05 * (n_fine * 0.3 + 0.5) + 0.03 * rib - 0.06 * sc, 0.6, 1.0)
    metal = np.zeros((s, s))
    info = save_set(out_dir, "Rubber", col, H, 7.0, ao, rough, metal)
    info["desc"] = "dark rubber with 8 horizontal ribs per tile + pebble grain"
    return info


SETS = [
    ("WoodPlanks", make_wood_planks),
    ("WoodFrame", make_wood_frame),
    ("StoneBrick", make_stone_brick),
    ("MetalPanel", make_metal_panel),
    ("DeviceMetal", make_device_metal),
    ("SolarCells", make_solar_cells),
    ("Rubber", make_rubber),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    out_dir = Path(args.out)
    t0 = time.time()
    results = []
    for name, fn in SETS:
        if args.only and args.only.lower() != name.lower():
            continue
        t1 = time.time()
        info = fn(out_dir)
        info["seconds"] = round(time.time() - t1, 2)
        results.append(info)
        print(f"[tex] {name:<12} {info['size']}x{info['size']}  {info['seconds']}s  ({info['desc']})")
    print(f"[tex] done: {len(results)} sets in {time.time() - t0:.1f}s -> {out_dir}")


if __name__ == "__main__":
    main()
