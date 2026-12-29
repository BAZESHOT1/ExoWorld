#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - procedural tiling PBR textures (numpy + PIL, deterministic, CC0).

Writes 512^2 component texture sets and one 1024^2 concrete set to SourceArt/Stage52/Textures:
    T_CompMetal_{D,N,ORM}.png    neutral brushed metal (tinted per MI_Comp_* by Tint)
    T_CompDark_{D,N,ORM}.png     neutral coated/cast surface (tinted per MI_Comp_* by Tint)
    T_CompCarbon_{D,N,ORM}.png   2x2 twill carbon weave
    T_CompPCB_{D,N,ORM}.png      green solder-mask PCB with traces, gold pads, vias, silkscreen
    T_Con_Concrete_{D,N,ORM}.png tiling concrete for the wind turbine base (MI_Con_Concrete)

ORM = occlusion (R) / roughness (G) / metallic (B), linear. Normal maps are DirectX (green-down).

Usage: python Scripts/stage52/gen_stage52_textures.py [--out DIR] [--only NAME]
"""
from __future__ import annotations

import argparse
import math
import sys
import time
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
if str(ROOT / "Scripts" / "construction") not in sys.path:
    sys.path.insert(0, str(ROOT / "Scripts" / "construction"))
import gen_construction_textures as gct  # noqa: E402

DEFAULT_OUT = ROOT / "SourceArt" / "Stage52" / "Textures"
smoothstep, lerp, mix_rgb, mix1, grid, tile_noise, circ_dist, stamp_dots = (
    gct.smoothstep, gct.lerp, gct.mix_rgb, gct.mix1, gct.grid, gct.tile_noise, gct.circ_dist, gct.stamp_dots)


def make_comp_metal(out_dir: Path, seed: int = 5201):
    s = 512
    rng = np.random.default_rng(seed)
    # brushed streaks along X (rows = Y): long along X, fine across Y
    br1 = tile_noise(s, s, rng, 1.1, 70, octaves=3, gain=0.62)
    br2 = tile_noise(s, s, rng, 2.4, 180, octaves=2, gain=0.55)
    streak = 0.68 * br1 + 0.32 * br2
    n_lo = tile_noise(s, s, rng, 3, 3, octaves=2, gain=0.5)
    n_fine = tile_noise(s, s, rng, 160, 160, octaves=2, gain=0.5)
    sc = np.zeros((s, s))
    gct.stamp_segments(sc, s, rng, 12, (40, 170), 1.1, angle_deg=8.0, spread=16.0, wrap=True)

    base = 0.85
    col = np.full((s, s, 3), base) * (1.0 + 0.065 * streak[..., None] + 0.035 * n_lo[..., None] + 0.02 * n_fine[..., None])
    col = mix_rgb(col, np.array([0.96, 0.96, 0.97]), np.clip(sc, 0, 1) * 0.55)
    col = np.clip(col, 0, 1)

    H = 0.5 + 0.10 * streak + 0.025 * n_fine - 0.05 * sc
    H = np.clip(H, 0, 1)
    ao = np.clip(0.93 + 0.07 * (0.5 + 0.3 * streak), 0, 1)
    rough = np.clip(0.34 + 0.085 * streak + 0.04 * n_lo - 0.05 * sc, 0.16, 0.62)
    metal = np.ones((s, s))
    info = gct.save_set(out_dir, "CompMetal", col, H, 3.0, ao, rough, metal)
    info["desc"] = "neutral brushed metal, fine streaks along X, sparse scratches (tinted per MI)"
    return info


def make_comp_dark(out_dir: Path, seed: int = 5202):
    s = 512
    rng = np.random.default_rng(seed)
    n_lo = tile_noise(s, s, rng, 4, 4, octaves=3, gain=0.55)
    n_mid = tile_noise(s, s, rng, 26, 26, octaves=3, gain=0.55)
    n_fine = tile_noise(s, s, rng, 150, 150, octaves=2, gain=0.5)
    pit = smoothstep(1.15, 1.85, n_fine + 0.35 * n_mid)  # sparse cast pits / orange-peel
    sc = np.zeros((s, s))
    gct.stamp_segments(sc, s, rng, 7, (30, 110), 1.0, angle_deg=None, wrap=True)

    base = 0.80
    col = np.full((s, s, 3), base) * (1.0 + 0.045 * n_mid[..., None] + 0.035 * n_lo[..., None] + 0.02 * n_fine[..., None])
    col = mix_rgb(col, np.array([0.52, 0.52, 0.53]), pit * 0.55)
    col = mix_rgb(col, np.array([0.92, 0.92, 0.93]), np.clip(sc, 0, 1) * 0.35)
    col = np.clip(col, 0, 1)

    H = 0.52 + 0.05 * n_mid + 0.03 * n_fine - 0.16 * pit - 0.04 * sc
    H = np.clip(H, 0, 1)
    ao = np.clip(0.94 - 0.25 * pit + 0.03 * n_mid, 0, 1)
    rough = np.clip(0.52 + 0.075 * n_mid + 0.035 * n_fine + 0.18 * pit - 0.06 * sc, 0.3, 0.9)
    metal = np.clip(0.86 - 0.25 * pit, 0, 1)
    info = gct.save_set(out_dir, "CompDark", col, H, 3.6, ao, rough, metal)
    info["desc"] = "neutral coated/cast surface with fine pitting (tinted per MI; plastic MIs drop metallic)"
    return info


def make_comp_carbon(out_dir: Path, seed: int = 5203):
    s = 512
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    tows = 8
    cell = s / tows
    ti = xx / cell
    tj = yy / cell
    i = np.floor(ti).astype(int)
    j = np.floor(tj).astype(int)
    fx = ti - np.floor(ti)
    fy = tj - np.floor(tj)
    # 2x2 twill: warp (X tows) on top when ((i - j) mod 4) in {0, 1}; tiles with 8 tows
    phase = ((i - j) % 4 + 4) % 4
    warp_top = phase < 2
    # tow rounding across its width + fibre streaks along tow direction
    bulge_warp = np.sin(np.pi * fy) ** 0.55
    bulge_weft = np.sin(np.pi * fx) ** 0.55
    fib_x = tile_noise(s, s, rng, 6, 190, octaves=2, gain=0.55)   # fibres running along X
    fib_y = tile_noise(s, s, rng, 190, 6, octaves=2, gain=0.55)   # fibres running along Y
    gap = np.where(warp_top, 1.0 - smoothstep(0.0, 0.09, np.minimum(fy, 1.0 - fy)),
                   1.0 - smoothstep(0.0, 0.09, np.minimum(fx, 1.0 - fx)))
    bulge = np.where(warp_top, bulge_warp, bulge_weft)
    fibre = np.where(warp_top, fib_x, fib_y)
    n_lo = tile_noise(s, s, rng, 3, 3, octaves=2, gain=0.5)

    top_c = np.array([0.66, 0.67, 0.69])
    under_c = np.array([0.44, 0.45, 0.47])
    gap_c = np.array([0.16, 0.17, 0.18])
    col = np.where(warp_top[..., None], top_c, under_c) * (1.0 + 0.12 * fibre[..., None] + 0.04 * n_lo[..., None])
    col = col * (0.72 + 0.28 * bulge[..., None])
    col = mix_rgb(col, gap_c, np.clip(gap, 0, 1) * 0.85)
    col = np.clip(col, 0, 1)

    H = 0.18 + 0.74 * bulge * np.where(warp_top, 1.0, 0.86) - 0.16 * gap + 0.04 * fibre
    H = np.clip(H, 0, 1)
    ao = np.clip(0.42 + 0.58 * bulge - 0.25 * gap, 0, 1)
    rough = np.clip(0.34 + 0.10 * (1.0 - bulge) + 0.05 * fibre + 0.20 * gap + 0.03 * np.where(warp_top, 0.0, 1.0), 0.2, 0.8)
    metal = np.clip(0.20 * bulge * (1.0 - gap), 0, 1)
    info = gct.save_set(out_dir, "CompCarbon", col, H, 7.0, ao, rough, metal)
    info["desc"] = "2x2 twill carbon weave, 8 tows per tile, fibre streaks, tinted grey by MI"
    return info


def make_comp_pcb(out_dir: Path, seed: int = 5204):
    s = 512
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    n_lo = tile_noise(s, s, rng, 4, 4, octaves=2, gain=0.5)
    n_fine = tile_noise(s, s, rng, 150, 150, octaves=2, gain=0.5)

    # --- routed copper traces (under solder mask): axis-aligned + 45 deg segments
    tr = np.zeros((s, s))
    segs = []
    for _ in range(34):
        x0, y0 = rng.uniform(0, s), rng.uniform(0, s)
        ang = rng.choice([0.0, 45.0, 90.0, 135.0])
        ln = rng.uniform(60, 190)
        segs.append((x0, y0, ang, ln, rng.uniform(2.0, 3.4)))
    for (x0, y0, ang, ln, w) in segs:
        a = math.radians(ang)
        dx, dy = math.cos(a), math.sin(a)
        # circular wrap: consider 9 shifted copies
        for ox in (-s, 0, s):
            for oy in (-s, 0, s):
                px = xx - (x0 + ox)
                py = yy - (y0 + oy)
                t = np.clip(px * dx + py * dy, 0.0, ln)
                d = np.sqrt((px - t * dx) ** 2 + (py - t * dy) ** 2)
                tr = np.maximum(tr, 1.0 - smoothstep(w - 0.8, w + 0.8, d))

    # --- vias and pads (gold)
    gold = np.zeros((s, s))
    hole = np.zeros((s, s))
    via_pts = [(rng.uniform(0, s), rng.uniform(0, s)) for _ in range(22)]
    for (cx, cy) in via_pts:
        dx = circ_dist(xx - cx, s)
        dy = circ_dist(yy - cy, s)
        d = np.sqrt(dx * dx + dy * dy)
        gold = np.maximum(gold, 1.0 - smoothstep(8.5, 9.6, d))
        hole = np.maximum(hole, 1.0 - smoothstep(3.4, 4.4, d))
    # rectangular gold pads (edge fingers + test pads)
    pads = []
    for k in range(6):
        pads.append((40 + k * 76, 18, 22, 44))    # along bottom edge
        pads.append((52 + k * 76, 450, 16, 28))   # top row
    for (px, py, pw, ph) in pads:
        dx = np.abs(circ_dist(xx - (px + pw * 0.5), s))
        dy = np.abs(circ_dist(yy - (py + ph * 0.5), s))
        m = (1.0 - smoothstep(pw * 0.5 - 1.2, pw * 0.5 + 0.6, dx)) * (1.0 - smoothstep(ph * 0.5 - 1.2, ph * 0.5 + 0.6, dy))
        gold = np.maximum(gold, m)
    # silkscreen: small component outlines / dots
    silk = np.zeros((s, s))
    for _ in range(16):
        cx, cy = rng.uniform(0, s), rng.uniform(0, s)
        rx, ry = rng.uniform(10, 26), rng.uniform(8, 18)
        dx = np.abs(circ_dist(xx - cx, s))
        dy = np.abs(circ_dist(yy - cy, s))
        edge = np.maximum((1.0 - smoothstep(1.0, 2.2, np.abs(dx - rx))) * (dy < ry + 1.5),
                          (1.0 - smoothstep(1.0, 2.2, np.abs(dy - ry))) * (dx < rx + 1.5))
        silk = np.maximum(silk, edge)

    mask_c = np.array([0.035, 0.255, 0.105])
    trace_c = np.array([0.085, 0.40, 0.165])
    gold_c = np.array([0.88, 0.68, 0.26])
    # soft shadow/rim around traces
    col = np.full((s, s, 3), 1.0) * mask_c[None, None, :] * (1.0 + 0.10 * n_lo[..., None] + 0.04 * n_fine[..., None])
    col = mix_rgb(col, trace_c, np.clip(tr, 0, 1) * 0.85)
    col = mix_rgb(col, np.array([0.90, 0.92, 0.88]), silk * 0.85 * (1.0 - np.clip(tr, 0, 1)))
    col = mix_rgb(col, gold_c * (1.0 + 0.05 * n_fine[..., None]), np.clip(gold, 0, 1))
    col = mix_rgb(col, np.array([0.02, 0.02, 0.02]), np.clip(hole, 0, 1))
    col = np.clip(col, 0, 1)

    H = 0.5 + 0.045 * np.clip(tr * (1.0 - gold), 0, 1) + 0.07 * np.clip(gold, 0, 1) * (1.0 - hole) + 0.03 * silk * (1.0 - gold) - 0.45 * hole
    H = np.clip(H, 0, 1)
    ao = np.clip(0.96 - 0.55 * hole + 0.03 * tr, 0, 1)
    rough = np.clip(0.36 + 0.05 * n_fine + 0.03 * n_lo - 0.06 * np.clip(tr, 0, 1) * (1.0 - gold) - 0.10 * np.clip(gold, 0, 1) + 0.2 * silk * (1.0 - gold), 0.16, 0.7)
    metal = np.clip(0.05 + 0.92 * np.clip(gold, 0, 1) * (1.0 - hole), 0, 1)
    info = gct.save_set(out_dir, "CompPCB", col, H, 4.5, ao, rough, metal)
    info["desc"] = "green solder-mask PCB: 34 routed traces, gold pads/vias, dark drills, silkscreen outlines"
    return info


def make_con_concrete(out_dir: Path, seed: int = 5210):
    s = 1024
    rng = np.random.default_rng(seed)
    xx, yy = grid(s, s)
    n_lo = tile_noise(s, s, rng, 3, 3, octaves=3, gain=0.55)
    n_mid = tile_noise(s, s, rng, 14, 14, octaves=3, gain=0.58)
    n_fine = tile_noise(s, s, rng, 110, 110, octaves=2, gain=0.5)
    # aggregate speckles: bright quartz grains and dark stones
    agg_hi = smoothstep(1.35, 2.05, tile_noise(s, s, rng, 80, 80, octaves=2, gain=0.5))
    agg_lo = smoothstep(1.30, 2.00, tile_noise(s, s, rng, 90, 90, octaves=2, gain=0.5))
    # formwork pores (air bubbles)
    pores = smoothstep(1.5, 2.1, tile_noise(s, s, rng, 42, 42, octaves=2, gain=0.5))
    # hairline cracks: a few random-walk polylines stamped by distance
    crack = np.zeros((s, s))
    for _ in range(3):
        x, y = rng.uniform(0, s), rng.uniform(0, s)
        ang = rng.uniform(0, 2 * math.pi)
        for _step in range(26):
            ang += rng.uniform(-0.35, 0.35)
            nx, ny = x + math.cos(ang) * 14.0, y + math.sin(ang) * 14.0
            ax, ay = x % s, y % s
            dx = circ_dist(xx - ax, s)
            dy = circ_dist(yy - ay, s)
            # soft round dot stamped along the walk with varying width
            w = 1.2 + 0.8 * math.sin(_step * 0.7)
            crack = np.maximum(crack, 1.0 - smoothstep(w * 0.4, w * 1.6, np.sqrt(dx * dx + dy * dy)) * 0.9)
            x, y = nx, ny

    base = np.array([0.565, 0.565, 0.555])
    col = base[None, None, :] * (1.0 + 0.075 * n_lo[..., None] + 0.05 * n_mid[..., None] + 0.03 * n_fine[..., None])
    col = mix_rgb(col, np.array([0.36, 0.36, 0.355]), np.clip(agg_lo * 0.6 + pores * 0.8, 0, 1))
    col = mix_rgb(col, np.array([0.72, 0.71, 0.69]), agg_hi * 0.45)
    # faint warm/cool staining
    stain = smoothstep(0.4, 1.6, tile_noise(s, s, rng, 2.2, 2.2, octaves=2, gain=0.5))
    col = mix_rgb(col, np.array([0.50, 0.49, 0.455]), stain * 0.35)
    col = mix_rgb(col, np.array([0.24, 0.24, 0.235]), np.clip(crack * 0.75, 0, 1))

    H = 0.56 + 0.07 * n_lo + 0.06 * n_mid + 0.035 * n_fine + 0.05 * agg_hi - 0.22 * pores - 0.20 * crack
    H = np.clip(H, 0, 1)
    ao = np.clip(0.92 - 0.35 * pores - 0.4 * crack + 0.04 * n_mid, 0, 1)
    rough = np.clip(0.86 + 0.05 * n_fine + 0.04 * n_mid - 0.05 * agg_hi + 0.06 * pores, 0.65, 1.0)
    metal = np.zeros((s, s))
    info = gct.save_set(out_dir, "Con_Concrete", col, H, 5.5, ao, rough, metal)
    info["desc"] = "tiling cast concrete: blotches, aggregate speckles, formwork pores, hairline cracks"
    return info


SETS = [
    ("CompMetal", make_comp_metal),
    ("CompDark", make_comp_dark),
    ("CompCarbon", make_comp_carbon),
    ("CompPCB", make_comp_pcb),
    ("Con_Concrete", make_con_concrete),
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
        print(f"[tex] {name:<13} {info['size']}x{info['size']}  {info['seconds']}s  ({info['desc']})")
    print(f"[tex] done: {len(results)} sets in {time.time() - t0:.1f}s -> {out_dir}")


if __name__ == "__main__":
    main()
