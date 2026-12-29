#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent ROCKS) - procedural tileable PBR textures for loose rocks.

Pure Python + numpy (+ Pillow for PNG output), deterministic. Writes 512x512 tiling PNGs to
SourceArt/Rocks/Textures/:
  T_RockStone_{D,N,ORM}.png   neutral grey stone with blotches, fine grain and hairline cracks
  T_RockMoss_{D,N,ORM}.png    moss / lichen clumps (green, soft clumpy normal, very rough)
  T_RockSoil_{D,N,ORM}.png    dark soil with light pebbles (brown, grainy normal, very rough)
D = sRGB base colour, N = tangent-space normal (DirectX / green-down, matching the construction textures),
ORM = R ambient occlusion, G roughness, B metallic (0 for all rock textures).

Usage: python Scripts/rocks/gen_rock_textures.py [--size 512]
"""
from __future__ import annotations

import argparse
import time
from pathlib import Path

import numpy as np
from PIL import Image

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
OUT_DIR = ROOT / "SourceArt" / "Rocks" / "Textures"


def pnoise(size, period, seed, octaves=4, persistence=0.5):
    """Tileable 2D value noise in [0, 1] (periodic lattice of `period` cells, doubled each octave)."""
    total = np.zeros((size, size), np.float64)
    amp, norm, freq = 1.0, 0.0, int(period)
    for o in range(octaves):
        g = np.random.default_rng(seed + o * 101)
        lat = g.random((freq, freq))
        ys = np.arange(size) * (freq / size)
        xs = np.arange(size) * (freq / size)
        y0 = np.floor(ys).astype(int) % freq
        x0 = np.floor(xs).astype(int) % freq
        y1 = (y0 + 1) % freq
        x1 = (x0 + 1) % freq
        fy = (ys - np.floor(ys))[:, None]
        fx = (xs - np.floor(xs))[None, :]
        uy = fy * fy * (3.0 - 2.0 * fy)
        ux = fx * fx * (3.0 - 2.0 * fx)
        a = lat[np.ix_(y0, x0)]
        b = lat[np.ix_(y0, x1)]
        c = lat[np.ix_(y1, x0)]
        d = lat[np.ix_(y1, x1)]
        total += amp * ((a * (1 - ux) + b * ux) * (1 - uy) + (c * (1 - ux) + d * ux) * uy)
        norm += amp
        amp *= persistence
        freq *= 2
    return total / norm


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0 + 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def normal_from_height(h, strength):
    """Tangent-space normal map (DirectX green-down) from a tileable height field (wraps)."""
    dx = (np.roll(h, -1, axis=1) - np.roll(h, 1, axis=1)) * 0.5
    dy = (np.roll(h, -1, axis=0) - np.roll(h, 1, axis=0)) * 0.5
    nx = -dx * strength
    ny = -dy * strength
    nz = np.ones_like(h)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    return np.stack([nx / ln, ny / ln, nz / ln], axis=-1)


def save_png(name, arr, srgb=False):
    """arr: float image (H, W, 3) in 0..1 -> 8-bit PNG."""
    img = np.clip(arr * 255.0 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(img, "RGB").save(OUT_DIR / name, optimize=True)


def save_set(name, albedo, height, normal_strength, ao, roughness, metallic=0.0):
    nrm = normal_from_height(height, normal_strength)
    orm = np.stack([np.clip(ao, 0.0, 1.0), np.clip(roughness, 0.0, 1.0), np.full_like(ao, metallic)], axis=-1)
    save_png(f"T_{name}_D.png", albedo)
    save_png(f"T_{name}_N.png", nrm * 0.5 + 0.5)
    save_png(f"T_{name}_ORM.png", orm)


def make_stone(size):
    seed = 51001
    n_big = pnoise(size, 4, seed, octaves=4, persistence=0.55)          # large blotches / mineral staining
    n_mid = pnoise(size, 12, seed + 500, octaves=4, persistence=0.55)   # medium mottling
    n_fine = pnoise(size, 48, seed + 900, octaves=3, persistence=0.6)   # fine grain
    n_speck = pnoise(size, 128, seed + 1300, octaves=2, persistence=0.5)  # grain speckles

    # Hairline cracks: thin dark lines where a ridged noise field crosses 0.5
    ridge = pnoise(size, 6, seed + 1700, octaves=3, persistence=0.55)
    crack = 1.0 - smoothstep(0.0, 0.011, np.abs(ridge - 0.5))
    ridge2 = pnoise(size, 10, seed + 2100, octaves=2, persistence=0.5)
    crack2 = (1.0 - smoothstep(0.0, 0.009, np.abs(ridge2 - 0.5))) * smoothstep(0.55, 0.75, n_big)
    crack = np.clip(crack + 0.65 * crack2, 0.0, 1.0)

    # Height (for AO + normal)
    height = 0.45 * n_big + 0.35 * n_mid + 0.20 * n_fine - 0.55 * crack
    height = (height - height.min()) / (height.max() - height.min())

    # Albedo: neutral grey with warm brown blotches, darker pores, lighter crystal specks
    base = 0.50 + 0.42 * (n_big - 0.5) + 0.22 * (n_mid - 0.5) + 0.14 * (n_fine - 0.5)
    speck_bright = smoothstep(0.80, 0.95, n_speck)
    speck_dark = smoothstep(0.22, 0.06, n_speck)
    base = base + 0.16 * speck_bright - 0.14 * speck_dark
    base = np.clip(base, 0.16, 0.82)
    warm = 0.5 + 0.5 * (pnoise(size, 3, seed + 2500, octaves=2) - 0.5) * 2.0
    r = base * (0.99 + 0.07 * warm)
    g = base * (0.97 + 0.02 * warm)
    b = base * (0.93 - 0.06 * warm)
    crack_dark = 1.0 - 0.42 * crack
    albedo = np.stack([r, g, b], axis=-1) * crack_dark[..., None]

    ao = np.clip(0.78 + 0.30 * n_mid - 0.35 * crack + 0.10 * (n_fine - 0.5), 0.35, 1.0)
    roughness = np.clip(0.80 + 0.20 * (n_fine - 0.5) + 0.10 * (0.5 - n_mid) + 0.12 * crack + 0.08 * speck_bright, 0.55, 0.98)

    save_set("RockStone", albedo, height, normal_strength=14.0, ao=ao, roughness=roughness)
    print(f"[tex] T_RockStone_D/N/ORM  mean albedo {albedo.mean():.3f}  height [{height.min():.2f},{height.max():.2f}]")


def make_moss(size):
    seed = 61001
    n_big = pnoise(size, 5, seed, octaves=3, persistence=0.55)
    n_clump = pnoise(size, 28, seed + 300, octaves=3, persistence=0.6)   # moss cushions
    n_fine = pnoise(size, 96, seed + 700, octaves=2, persistence=0.6)    # leafy speckle
    cushion = smoothstep(0.35, 0.70, n_clump)
    height = 0.55 * cushion + 0.30 * n_fine + 0.15 * n_big
    height = (height - height.min()) / (height.max() - height.min())

    dark = np.array([0.055, 0.115, 0.035])
    mid = np.array([0.145, 0.255, 0.070])
    light = np.array([0.300, 0.370, 0.115])
    t = np.clip(0.15 + 0.70 * cushion * (0.55 + 0.45 * n_big) + 0.25 * (n_fine - 0.5), 0.0, 1.0)
    albedo = dark[None, None, :] * (1 - t[..., None]) + mid[None, None, :] * t[..., None]
    hi = smoothstep(0.55, 1.0, t)
    albedo = albedo * (1 - 0.55 * hi[..., None]) + light[None, None, :] * (0.55 * hi[..., None])
    speck = smoothstep(0.86, 0.97, pnoise(size, 128, seed + 1100, octaves=2))
    albedo = np.clip(albedo + 0.10 * speck[..., None], 0.0, 1.0)

    ao = np.clip(0.55 + 0.50 * cushion + 0.15 * (n_fine - 0.5), 0.35, 1.0)
    roughness = np.clip(0.90 + 0.09 * (n_fine - 0.5) - 0.05 * cushion, 0.80, 0.99)

    save_set("RockMoss", albedo, height, normal_strength=16.0, ao=ao, roughness=roughness)
    print(f"[tex] T_RockMoss_D/N/ORM   mean albedo {albedo.mean():.3f}")


def make_soil(size):
    seed = 71001
    n_big = pnoise(size, 6, seed, octaves=4, persistence=0.55)
    n_mid = pnoise(size, 24, seed + 300, octaves=3, persistence=0.6)
    n_fine = pnoise(size, 80, seed + 700, octaves=2, persistence=0.6)
    n_peb = pnoise(size, 40, seed + 1100, octaves=2, persistence=0.5)
    pebble = smoothstep(0.80, 0.90, n_peb)
    height = np.clip(0.45 * n_big + 0.30 * n_mid + 0.25 * n_fine + 0.35 * pebble, 0.0, 2.0)
    height = (height - height.min()) / (height.max() - height.min())

    base = 0.20 + 0.22 * (n_big - 0.5) + 0.20 * (n_mid - 0.5) + 0.14 * (n_fine - 0.5)
    r = base * 1.22 + 0.02
    g = base * 0.90
    b = base * 0.62
    albedo = np.stack([r, g, b], axis=-1)
    peb_col = np.array([0.44, 0.40, 0.34])
    albedo = albedo * (1 - 0.8 * pebble[..., None]) + peb_col[None, None, :] * (0.8 * pebble[..., None])
    albedo = np.clip(albedo, 0.03, 0.85)

    ao = np.clip(0.72 + 0.35 * n_mid + 0.10 * (n_fine - 0.5), 0.35, 1.0)
    roughness = np.clip(0.93 + 0.06 * (n_fine - 0.5) - 0.08 * pebble, 0.78, 0.99)

    save_set("RockSoil", albedo, height, normal_strength=13.0, ao=ao, roughness=roughness)
    print(f"[tex] T_RockSoil_D/N/ORM   mean albedo {albedo.mean():.3f}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--size", type=int, default=512)
    args = ap.parse_args()
    t0 = time.time()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    make_stone(args.size)
    make_moss(args.size)
    make_soil(args.size)
    print(f"[tex] 9 textures ({args.size}x{args.size}) in {time.time() - t0:.1f}s -> {OUT_DIR}")


if __name__ == "__main__":
    main()
