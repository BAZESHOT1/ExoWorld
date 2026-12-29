#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent CHAR) - procedural held-item & drill viewmodel meshes (glTF 2.0).

Pure Python + numpy (reuses the mesh primitives of Scripts/construction/gen_construction_assets.py).
Writes self-contained glTF 2.0 files to SourceArt/Characters/Generated/ plus manifest_generated.json.

Authoring space (cm): +X forward, +Y right, +Z up.
  * Drills (SM_Tool_Drill_1..4): pivot at grip base (0,0,0), barrel/bit pointing +Z (same convention as
    SM_Tool_Mallet / SM_Tool_Pickaxe so the first-person rest pose just pitches the tool forward).
  * Small items (SM_Item_*): pivot at the item centre, real-world hand-held proportions (6..24 cm).
  * SM_Item_Hand: bare first-person fist/forearm, wrist at z=0, fist at +Z.

Slots: the existing construction material slots (MetalPanel, MetalOrange, MetalDark, MetalLight, Copper,
DeviceMetal, SolarCells, Rubber, LED_*, WoodPlanks, WoodFrame, StoneBrick) + character slots (CharRed,
CharCream, CharBrown, CharSkin, CharBark, CharLeaf, CharViolet, CharLeather, CharGreen, CharTintable)
mapped to /Game/Characters/Materials/MI_Char_* by import_character_assets.py.

Usage: python Scripts/character/gen_character_assets.py [--out DIR] [--only SUBSTR]
"""
from __future__ import annotations

import argparse
import json
import math
import sys
import time
from pathlib import Path

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
DEFAULT_OUT = ROOT / "SourceArt" / "Characters" / "Generated"
sys.path.insert(0, str(ROOT / "Scripts" / "construction"))

import gen_construction_assets as G  # noqa: E402  (shared mesh primitives + glTF writer)

V = G.V
WOOD, WFRAME, STONE = G.WOOD, G.WFRAME, G.STONE
METAL, MORANGE, MDARK, MLIGHT = G.METAL, G.MORANGE, G.MDARK, G.MLIGHT
COPPER, DEVICE, SOLAR, RUBBER = G.COPPER, G.DEVICE, G.SOLAR, G.RUBBER
LED_G, LED_O, LED_C, LED_R = G.LED_G, G.LED_O, G.LED_C, G.LED_R

# character-only material slots (-> MI_Char_*)
CRED, CCREAM, CBROWN, CSKIN, CBARK, CLEAF, CVIOLET, CLEATHER, CGREEN, CTINT = (
    "CharRed", "CharCream", "CharBrown", "CharSkin", "CharBark", "CharLeaf", "CharViolet", "CharLeather",
    "CharGreen", "CharTintable")

G.SLOT_PREVIEW.update({
    CRED: ((0.78, 0.07, 0.13), 0.0, 0.25), CCREAM: ((0.86, 0.80, 0.66), 0.0, 0.72),
    CBROWN: ((0.42, 0.25, 0.13), 0.0, 0.70), CSKIN: ((0.72, 0.50, 0.38), 0.0, 0.62),
    CBARK: ((0.26, 0.17, 0.10), 0.0, 0.90), CLEAF: ((0.20, 0.42, 0.13), 0.0, 0.62),
    CVIOLET: ((0.46, 0.25, 0.82), 0.2, 0.42), CLEATHER: ((0.30, 0.19, 0.10), 0.0, 0.66),
    CGREEN: ((0.08, 0.36, 0.18), 0.0, 0.55), CTINT: ((0.72, 0.74, 0.78), 0.75, 0.38),
})


# =============================================================================================
# extra primitives (ellipsoid, rod with random-free deterministic jitter)
# =============================================================================================

def ellipsoid(B, slot, center, radii, stacks=7, slices=12, R=None, keep=None):
    """UV ellipsoid. keep(center_local) -> False to drop a quad (e.g. to make a cap/dome)."""
    c = np.asarray(center, float)
    rx, ry, rz = [float(r) for r in radii]
    R = np.eye(3) if R is None else np.asarray(R, float)

    def pt(i, j):
        phi = math.pi * i / stacks - math.pi / 2.0
        th = 2.0 * math.pi * j / slices
        return np.array([math.cos(phi) * math.cos(th), math.cos(phi) * math.sin(th), math.sin(phi)])

    def nrm(p):
        n = np.array([p[0] / max(rx, 1e-6), p[1] / max(ry, 1e-6), p[2] / max(rz, 1e-6)])
        n /= max(np.linalg.norm(n), 1e-9)
        return n @ R.T

    for i in range(stacks):
        for j in range(slices):
            u = [pt(i, j), pt(i, j + 1), pt(i + 1, j + 1), pt(i + 1, j)]
            p = [x * np.array([rx, ry, rz]) for x in u]
            n = [nrm(x) for x in u]
            if keep is not None and not keep(np.mean(p, axis=0)):
                continue
            P = np.array([x @ R.T + c for x in p])
            N = np.array(n)
            UV = np.array([[j / slices, i / stacks], [(j + 1) / slices, i / stacks],
                           [(j + 1) / slices, (i + 1) / stacks], [j / slices, (i + 1) / stacks]])
            hint = np.mean(N, axis=0)
            if i == 0:
                G.emit_tri(B, slot, P[[0, 1, 2]], N[[0, 1, 2]], UV[[0, 1, 2]], hint)
            elif i == stacks - 1:
                G.emit_tri(B, slot, P[[0, 2, 3]], N[[0, 2, 3]], UV[[0, 2, 3]], hint)
            else:
                G.emit_quad(B, slot, P, N, UV, hint)


def rock_lump(B, slot, center, radii, seed=1, bumps=5, stacks=6, slices=10):
    """Irregular faceted rock/ore lump: ellipsoid with bumpy radial displacement (deterministic)."""
    rng = np.random.RandomState(seed)
    dirs = rng.normal(size=(bumps, 3))
    dirs /= np.linalg.norm(dirs, axis=1, keepdims=True)
    amps = rng.uniform(0.12, 0.26, size=bumps)
    c = np.asarray(center, float)
    rx, ry, rz = [float(r) for r in radii]

    def rad(p):
        s = 1.0
        for d, a in zip(dirs, amps):
            s += a * max(0.0, float(np.dot(p, d))) ** 2
        return s

    # use ellipsoid() with keep=None then displace: simpler to emit directly
    def pt(i, j):
        phi = math.pi * i / stacks - math.pi / 2.0
        th = 2.0 * math.pi * j / slices + (0.25 if i % 2 else 0.0)
        p = np.array([math.cos(phi) * math.cos(th), math.cos(phi) * math.sin(th), math.sin(phi)])
        s = rad(p)
        return np.array([p[0] * rx * s, p[1] * ry * s, p[2] * rz * s])

    for i in range(stacks):
        for j in range(slices):
            u = [pt(i, j % slices), pt(i, (j + 1) % slices), pt(i + 1, (j + 1) % slices), pt(i + 1, j % slices)]
            P = np.array([x + c for x in u])
            fn = np.cross(P[1] - P[0], P[2] - P[0]) + np.cross(P[2] - P[0], P[3] - P[0])
            cen = np.mean(P, axis=0) - c
            hint = fn if np.dot(fn, cen) >= 0 else -fn
            n = fn / max(np.linalg.norm(fn), 1e-9)
            N = np.repeat(n[None, :], 4, axis=0)
            UV = np.array([[j / slices, i / stacks], [(j + 1) / slices, i / stacks],
                           [(j + 1) / slices, (i + 1) / stacks], [j / slices, (i + 1) / stacks]])
            if i == 0:
                G.emit_tri(B, slot, P[[0, 1, 2]], N[[0, 1, 2]], UV[[0, 1, 2]], hint)
            elif i == stacks - 1:
                G.emit_tri(B, slot, P[[0, 2, 3]], N[[0, 2, 3]], UV[[0, 2, 3]], hint)
            else:
                G.emit_quad(B, slot, P, N, UV, hint)


def helix_bit(B, slot, x, y, z0, z1, r_base, r_tip, turns=2.5, core_slot=None, core_scale=0.55):
    """Cone core + helical flute ribs from z0 to z1 around the (x, y) axis."""
    core_slot = core_slot or slot
    G.cyl(B, core_slot, V(x, y, z0), V(x, y, z1), r_base * core_scale, max(r_tip * core_scale, 0.08), sides=10, caps=(False, True))
    steps = int(max(8, turns * 8))
    for k in range(steps):
        a0 = 2.0 * math.pi * turns * k / steps
        a1 = 2.0 * math.pi * turns * (k + 1) / steps
        t0, t1 = k / steps, (k + 1) / steps
        r0 = (r_base * (1 - t0) + r_tip * t0)
        r1 = (r_base * (1 - t1) + r_tip * t1)
        zA = z0 + (z1 - z0) * t0
        zB = z0 + (z1 - z0) * t1
        p0 = V(x + math.cos(a0) * r0 * 0.86, y + math.sin(a0) * r0 * 0.86, zA)
        p1 = V(x + math.cos(a1) * r1 * 0.86, y + math.sin(a1) * r1 * 0.86, zB)
        G.beam(B, slot, p0, p1, max(r0 * 0.42, 0.14), max(r0 * 0.34, 0.12), bevel=0.0, up=(math.cos(a0 + 1.57), math.sin(a0 + 1.57), 0.0))


# =============================================================================================
# DRILLS  (pivot at grip base, barrel along +Z)
# =============================================================================================

def _drill_grip(B, body_slot=MDARK, x0=-3.2, x1=3.4, h=13.0, r=0.0):
    """Pistol grip, rubber wraps, base plate, trigger."""
    G.abox(B, RUBBER, x0, x1, -2.1, 2.1, 0.0, h, bevel=1.6)
    G.abox(B, body_slot, x0 + 0.5, x1 - 0.5, -1.7, 1.7, -0.9, 1.6, bevel=0.7)
    for zc in (3.2, 7.0, 10.4):
        G.abox(B, DEVICE, x0 - 0.25, x1 + 0.25, -2.35, 2.35, zc, zc + 1.5, bevel=0.5)
    # trigger guard + trigger
    G.beam(B, body_slot, V(3.4, 0, h - 1.2), V(6.4, 0, h - 4.4), 1.0, 1.6, bevel=0.2)
    G.beam(B, body_slot, V(6.4, 0, h - 4.4), V(6.2, 0, h + 0.6), 1.0, 1.6, bevel=0.2)
    G.abox(B, MLIGHT, 4.1, 5.2, -0.5, 0.5, h - 4.2, h - 0.2, bevel=0.3)


def mesh_tool_drill_1(B):
    """Pulse Borer (tier 1, cyan): compact emitter with a glowing pulse ring and short auger bit (~58 cm)."""
    _drill_grip(B, MDARK, -3.2, 3.4, 13.0)
    # motor housing
    G.abox(B, DEVICE, -4.2, 6.4, -4.0, 4.0, 11.6, 22.0, bevel=1.4)
    G.abox(B, METAL, -2.6, 5.6, -4.5, 4.5, 15.0, 20.4, bevel=1.0)
    # top energy cell + cyan strip
    G.cyl(B, MLIGHT, V(-1.2, -2.4, 22.0), V(-1.2, -2.4, 27.6), 1.9, 1.7, sides=12, caps=(True, True))
    G.cyl(B, LED_C, V(-1.2, 2.2, 22.0), V(-1.2, 2.2, 26.8), 1.25, 1.15, sides=10, caps=(True, True), cap_slot=LED_C)
    # pulse ring emitter
    G.cyl(B, MDARK, V(1.0, 0, 22.0), V(1.0, 0, 29.0), 4.6, 4.9, sides=16, caps=(True, False))
    G.tube(B, LED_C, V(1.0, 0, 27.4), V(1.0, 0, 30.2), 5.4, 4.2, sides=20)
    G.tube(B, MLIGHT, V(1.0, 0, 29.6), V(1.0, 0, 31.4), 5.0, 4.0, sides=20)
    # barrel + bit
    G.cyl(B, METAL, V(1.0, 0, 30.4), V(1.0, 0, 38.0), 2.6, 2.3, sides=12, caps=(False, False))
    for zc in (33.0, 35.6):
        G.tube(B, MORANGE, V(1.0, 0, zc), V(1.0, 0, zc + 1.3), 3.0, 2.2, sides=12)
    helix_bit(B, MLIGHT, 1.0, 0.0, 38.0, 57.0, 2.9, 0.25, turns=3.0)
    for sx in (-1.0, 1.0):
        G.bolt(B, V(-2.4, 3.9 * sx, 17.6), V(0, sx, 0), r=0.85, h=0.7, slot=MDARK)


def mesh_tool_drill_2(B):
    """Wide Bore (tier 2, orange): fat bell-mouth emitter with a wide crown bit (~60 cm)."""
    _drill_grip(B, MDARK, -3.8, 4.0, 12.4)
    # fat housing
    G.abox(B, MDARK, -5.4, 7.0, -5.6, 5.6, 10.6, 20.0, bevel=1.8)
    G.abox(B, MORANGE, -4.4, 6.6, -6.1, 6.1, 13.0, 19.0, bevel=1.2)
    G.abox(B, MLIGHT, 6.8, 8.4, -3.4, 3.4, 12.2, 18.2, bevel=0.9)
    # side pressure tanks
    for sy in (-1.0, 1.0):
        G.cyl(B, MLIGHT, V(0.6, 6.0 * sy, 12.4), V(0.6, 6.0 * sy, 22.6), 2.1, 2.1, sides=12, caps=(True, True))
        G.tube(B, MDARK, V(0.6, 6.0 * sy, 16.4), V(0.6, 6.0 * sy, 17.6), 2.35, 1.9, sides=12)
    # bell mouth
    G.cyl(B, MORANGE, V(0.8, 0, 20.0), V(0.8, 0, 27.0), 6.2, 7.9, sides=24, caps=(True, False))
    G.tube(B, LED_O, V(0.8, 0, 26.4), V(0.8, 0, 29.2), 8.5, 6.9, sides=24)
    G.tube(B, MDARK, V(0.8, 0, 28.8), V(0.8, 0, 31.2), 8.0, 6.3, sides=24)
    # wide crown bit: 4 chunky flutes
    G.cyl(B, MLIGHT, V(0.8, 0, 30.6), V(0.8, 0, 40.0), 5.2, 4.0, sides=14, caps=(False, True))
    for k in range(4):
        a = k * math.pi * 0.5 + 0.5
        G.beam(B, MLIGHT, V(0.8 + math.cos(a) * 4.4, math.sin(a) * 4.4, 31.0),
               V(0.8 + math.cos(a + 0.9) * 2.6, math.sin(a + 0.9) * 2.6, 43.0), 1.7, 1.25, bevel=0.35,
               up=(math.cos(a + 1.57), math.sin(a + 1.57), 0.0))
    helix_bit(B, MLIGHT, 0.8, 0.0, 43.0, 59.5, 2.7, 0.22, turns=2.6)
    for k in range(6):
        a = k * math.pi / 3.0
        G.bolt(B, V(0.8 + math.cos(a) * 6.5, math.sin(a) * 6.5, 20.1), V(0, 0, -1), r=0.9, h=0.8, slot=MDARK)


def mesh_tool_drill_3(B):
    """Tunnel Cutter (tier 3, violet): long inline motor + triple-blade auger head (~76 cm)."""
    _drill_grip(B, MDARK, -3.0, 3.2, 14.0)
    # rear motor pod
    G.cyl(B, MDARK, V(0.6, 0, 4.0), V(0.6, 0, 21.0), 5.6, 6.0, sides=18, caps=(True, True))
    G.cyl(B, CVIOLET, V(0.6, 0, 8.0), V(0.6, 0, 15.5), 6.25, 6.25, sides=18, caps=(True, True))
    for zc in (16.6, 17.8, 19.0):
        G.tube(B, MLIGHT, V(0.6, 0, zc), V(0.6, 0, zc + 0.8), 6.5, 5.2, sides=18)
    # mid chassis
    G.abox(B, DEVICE, -3.6, 5.4, -4.2, 4.2, 19.0, 36.0, bevel=1.6)
    G.abox(B, MORANGE, -2.6, 4.6, -4.7, 4.7, 22.0, 32.5, bevel=1.1)
    G.cyl(B, LED_C, V(0.8, 3.4, 24.0), V(0.8, 3.4, 31.0), 0.9, 0.9, sides=8, caps=(True, True), cap_slot=LED_C)
    G.cyl(B, CVIOLET, V(0.8, -3.6, 24.0), V(0.8, -3.6, 31.0), 1.15, 1.15, sides=8, caps=(True, True))
    # long barrel with cooling fins
    G.cyl(B, MLIGHT, V(0.8, 0, 35.0), V(0.8, 0, 52.0), 4.6, 4.2, sides=18, caps=(False, False))
    for zc in (38.0, 42.0, 46.0, 50.0):
        G.tube(B, MDARK, V(0.8, 0, zc), V(0.8, 0, zc + 1.7), 5.4, 4.1, sides=18)
    G.tube(B, CVIOLET, V(0.8, 0, 51.0), V(0.8, 0, 54.6), 5.9, 3.9, sides=22)
    # triple-blade cutter head
    for k in range(3):
        a = k * 2.0 * math.pi / 3.0
        pts = [V(0.8 + math.cos(a) * 4.6, math.sin(a) * 4.6, 54.0),
               V(0.8 + math.cos(a + 0.5) * 5.8, math.sin(a + 0.5) * 5.8, 60.0),
               V(0.8 + math.cos(a + 1.0) * 4.4, math.sin(a + 1.0) * 4.4, 67.0),
               V(0.8 + math.cos(a + 1.4) * 2.0, math.sin(a + 1.4) * 2.0, 73.0)]
        rad = [1.9, 1.55, 1.05, 0.35]
        for i in range(len(pts) - 1):
            G.cyl(B, MLIGHT, pts[i], pts[i + 1], rad[i], rad[i + 1], sides=8, caps=(True, True))
    G.cyl(B, MDARK, V(0.8, 0, 53.5), V(0.8, 0, 68.0), 2.4, 0.9, sides=12, caps=(False, True))
    G.cyl(B, MLIGHT, V(0.8, 0, 68.0), V(0.8, 0, 75.5), 1.25, 0.12, sides=10, caps=(False, True))
    # rear carry handle
    G.beam(B, RUBBER, V(0.6, 0, 21.6), V(0.6, 0, 27.0), 2.2, 2.2, bevel=0.6, up=(0, 1, 0))


def mesh_tool_drill_4(B):
    """Directional Drill (tier 4, red): long precision rail gun with scope and needle bit (~78 cm, authored along +X
    then rotated so the barrel points +Z like the other drills)."""
    T = G.Builder(B.name)
    _drill4_body(T)
    # authoring (x along barrel, z up) -> (x' = -z, y' = y, z' = x)
    Rm = np.array([[0, 0, -1], [0, 1, 0], [1, 0, 0]], float)
    for slot, P, N, UV, Tt in T.arrays():
        B.add(slot, P @ Rm.T, N @ Rm.T, UV, Tt[:, [0, 2, 1]])


def _drill4_body(B):
    _drill_grip(B, MDARK, -3.0, 3.2, 14.0)
    # shoulder stock brace
    G.beam(B, DEVICE, V(-2.6, 0, 19.0), V(-15.5, 0, 22.5), 3.2, 4.6, bevel=0.9, up=(0, 1, 0))
    G.abox(B, RUBBER, -18.6, -14.2, -2.6, 2.6, 19.4, 27.4, bevel=1.4)
    # receiver
    G.abox(B, DEVICE, -8.6, 14.0, -2.9, 2.9, 17.4, 25.4, bevel=1.1)
    G.abox(B, CRED, -4.0, 11.5, -3.3, 3.3, 19.4, 23.6, bevel=0.7)
    G.abox(B, MLIGHT, 11.0, 15.0, -2.5, 2.5, 16.6, 25.8, bevel=0.8)
    # twin side rails
    for sy in (-1.0, 1.0):
        G.cyl(B, MLIGHT, V(8.0, 4.2 * sy, 22.6), V(43.0, 4.2 * sy, 22.6), 1.15, 1.15, sides=10, caps=(True, True))
        G.tube(B, MDARK, V(14.0, 4.2 * sy, 22.6), V(16.0, 4.2 * sy, 22.6), 1.6, 1.0, sides=10)
        G.tube(B, MDARK, V(38.0, 4.2 * sy, 22.6), V(40.0, 4.2 * sy, 22.6), 1.6, 1.0, sides=10)
    # scope: tube, red lens, top rail
    G.cyl(B, MDARK, V(-5.0, 0, 30.2), V(11.0, 0, 30.2), 2.5, 2.5, sides=14, caps=(True, True))
    G.cyl(B, CRED, V(11.0, 0, 30.2), V(12.6, 0, 30.2), 3.0, 2.9, sides=14, caps=(True, True))
    G.cyl(B, LED_R, V(12.6, 0, 30.2), V(13.0, 0, 30.2), 2.2, 2.1, sides=14, caps=(True, True), cap_slot=LED_R)
    for xc in (-2.5, 7.5):
        G.abox(B, MLIGHT, xc - 1.3, xc + 1.3, -1.6, 1.6, 25.0, 28.2, bevel=0.4)
    G.cyl(B, MLIGHT, V(-2.6, 0, 30.4), V(-4.4, 0, 30.4), 2.9, 3.1, sides=14, caps=(True, True))
    # barrel + accelerator coils
    G.cyl(B, MLIGHT, V(15.0, 0, 22.6), V(46.0, 0, 22.6), 2.7, 2.15, sides=14, caps=(False, False))
    for xc in (20.0, 26.0, 32.0, 38.0, 43.0):
        G.tube(B, CRED, V(xc, 0, 22.6), V(xc + 2.2, 0, 22.6), 3.5, 2.2, sides=16)
    G.cyl(B, MDARK, V(45.0, 0, 22.6), V(50.0, 0, 22.6), 3.2, 2.2, sides=14, caps=(True, True))
    # long needle bit with a stabilizing cone
    G.cyl(B, MLIGHT, V(50.0, 0, 22.6), V(57.0, 0, 22.6), 1.5, 1.1, sides=10, caps=(False, False))
    G.cyl(B, MLIGHT, V(57.0, 0, 22.6), V(77.0, 0, 22.6), 1.1, 0.08, sides=10, caps=(False, True))
    # muzzle brake fins on the needle base
    for k in range(3):
        xc = 52.0 + k * 3.0
        G.tube(B, MDARK, V(xc, 0, 22.6), V(xc + 1.1, 0, 22.6), 2.3 - k * 0.35, 1.2, sides=12)


# =============================================================================================
# SMALL ITEMS (pivot at item centre, cm)
# =============================================================================================

def mesh_item_berries(B):
    """Cluster of 7 glossy red berries with two green leaves (~7 cm)."""
    rng = np.random.RandomState(7)
    centers = [(0.0, 0.0, 0.0), (2.2, 0.6, 0.8), (-2.0, 0.9, 0.9), (0.6, 2.3, -0.4), (-0.9, -2.1, 0.3),
               (1.5, -1.0, 1.7), (-0.6, 0.4, 2.2)]
    for i, c in enumerate(centers):
        r = 1.65 + (0.2 if i == 0 else rng.uniform(-0.12, 0.18))
        ellipsoid(B, CRED, V(c[0], c[1], c[2] - 0.8), (r, r, r * 0.96), stacks=6, slices=10)
        # tiny calyx dimple at the top
        G.cyl(B, CBROWN, V(c[0], c[1], c[2] - 0.8 + r * 0.86), V(c[0], c[1], c[2] - 0.8 + r * 1.04), 0.32, 0.14, sides=6, caps=(True, True))
    # stem + leaves on top
    G.cyl(B, CLEAF, V(0, 0, 2.2), V(0.3, 0.1, 5.4), 0.28, 0.2, sides=6, caps=(True, True))
    for ang in (0.35, 2.7):
        R = G.frame_from_axis(V(math.cos(ang), math.sin(ang), 0.55).reshape(3, 1) if False else V(math.cos(ang), math.sin(ang), 0.55), up=(0, 0, 1))
        ellipsoid(B, CLEAF, V(1.9 * math.cos(ang), 1.9 * math.sin(ang), 4.4), (2.1, 1.15, 0.22), stacks=4, slices=8, R=R)


def mesh_item_mushroom(B):
    """Two mushrooms: cream stems, brown caps with gills (~8 cm)."""
    specs = [(0.0, 0.0, 0.0, 1.0), (2.6, -1.2, -0.9, 0.62)]
    for (x, y, z, s) in specs:
        h_stem = 4.6 * s
        G.cyl(B, CCREAM, V(x, y, z - 4.0 * s), V(x, y, z - 4.0 * s + h_stem), 1.15 * s, 0.85 * s, sides=12, caps=(True, False))
        zcap = z - 4.0 * s + h_stem
        # gills underside (flat disc) + cap dome
        G.cyl(B, CCREAM, V(x, y, zcap - 0.15 * s), V(x, y, zcap + 0.25 * s), 3.7 * s, 4.1 * s, sides=16, caps=(True, False))
        ellipsoid(B, CBROWN, V(x, y, zcap + 0.2 * s), (4.25 * s, 4.25 * s, 2.6 * s), stacks=6, slices=16,
                  keep=lambda p: p[2] >= -0.05)
        # light spots on the cap
        for k in range(5):
            a = k * 1.256 + 0.4
            rr = 2.3 * s if k % 2 else 1.25 * s
            ellipsoid(B, CCREAM, V(x + math.cos(a) * rr, y + math.sin(a) * rr, zcap + 0.2 * s + 2.05 * s * (1 - (rr / 5.2 / s) ** 2)),
                      (0.55 * s, 0.55 * s, 0.22 * s), stacks=3, slices=8)


def mesh_item_wood_log(B):
    """Short log ~19 cm, lying along X, bark outside + cut end grain."""
    G.cyl(B, CBARK, V(-9.5, 0, 0), V(9.5, 0, 0), 4.1, 4.0, sides=16, caps=(False, False))
    G.cyl(B, WOOD, V(-9.9, 0, 0), V(-9.5, 0, 0), 3.85, 3.85, sides=16, caps=(True, True), cap_slot=WOOD)
    G.cyl(B, WOOD, V(9.5, 0, 0), V(9.9, 0, 0), 3.75, 3.75, sides=16, caps=(True, True), cap_slot=WOOD)
    # growth ring hint (darker inner disc on each end)
    for sx in (-1.0, 1.0):
        G.cyl(B, WFRAME, V(9.93 * sx, 0, 0), V(9.98 * sx, 0, 0), 2.0, 1.95, sides=14, caps=(True, True))
        G.cyl(B, WOOD, V(9.99 * sx, 0, 0), V(10.0 * sx, 0, 0), 1.1, 1.05, sides=12, caps=(True, True))
    # branch stub
    G.cyl(B, CBARK, V(2.0, 2.6, 2.2), V(3.4, 5.6, 4.6), 1.25, 1.0, sides=10, caps=(False, True), cap_slot=WOOD)
    # a couple of bark ribs
    for ang in (0.6, 2.2, 3.9, 5.3):
        G.beam(B, CBARK, V(-8.2, math.cos(ang) * 3.9, math.sin(ang) * 3.9), V(8.2, math.cos(ang + 0.12) * 3.85, math.sin(ang + 0.12) * 3.85),
               0.9, 0.55, bevel=0.15, up=(0, math.cos(ang), math.sin(ang)))


def mesh_item_plank(B):
    """Two stacked sawn planks ~22 cm with grain grooves and nails."""
    for i, (y, z) in enumerate(((0.0, -0.75), (0.35, 0.95))):
        G.abox(B, WOOD, -11.0 + i * 0.8, 11.0 - i * 0.5, y - 3.4, y + 3.4, z - 0.55, z + 0.55, bevel=0.28)
        for k in range(3):
            yy = y - 2.1 + k * 2.1
            G.abox(B, WFRAME, -10.3 + i * 0.8, 10.3 - i * 0.5, yy - 0.16, yy + 0.16, z + 0.5, z + 0.62, bevel=0.04)
    for sx in (-8.6, 8.6):
        G.cyl(B, MDARK, V(sx, -0.9, 1.5), V(sx, -0.9, 1.9), 0.42, 0.36, sides=6, caps=(True, True))
        G.cyl(B, MDARK, V(sx, 2.0, 1.5), V(sx, 2.0, 1.9), 0.42, 0.36, sides=6, caps=(True, True))


def mesh_item_stick(B):
    """Slightly bent wooden stick ~24 cm."""
    p0, p1, p2 = V(-12, 0.4, -1.2), V(-1.5, -0.3, 0.3), V(12, 0.3, 1.8)
    G.cyl(B, WFRAME, p0, p1, 1.05, 0.92, sides=9, caps=(True, False))
    G.cyl(B, WFRAME, p1, p2, 0.92, 0.72, sides=9, caps=(False, True))
    G.cyl(B, CBARK, V(3.5, 0.1, 0.9), V(6.2, 2.6, 2.6), 0.62, 0.45, sides=8, caps=(False, True))
    for xc in (-8.0, -4.5, 7.5):
        G.tube(B, CBARK, V(xc, 0.1, 0.2 + xc * 0.09), V(xc + 1.2, 0.05, 0.3 + xc * 0.09), 1.05, 0.8, sides=9)


def mesh_item_frame(B):
    """Small structural frame cube ~15 cm: 12 wooden beams + corner castings."""
    h = 7.2
    w = 1.35
    s = h - w * 0.5
    # 4 vertical posts
    for sx in (-1, 1):
        for sy in (-1, 1):
            G.beam(B, WFRAME, V(sx * s, sy * s, -s), V(sx * s, sy * s, s), w, w, bevel=0.25)
    # 8 horizontal rails
    for sz in (-1, 1):
        for sy in (-1, 1):
            G.beam(B, WOOD, V(-s, sy * s, sz * s), V(s, sy * s, sz * s), w * 0.92, w * 0.92, bevel=0.25, up=(0, 0, 1))
        for sx in (-1, 1):
            G.beam(B, WOOD, V(sx * s, -s, sz * s), V(sx * s, s, sz * s), w * 0.92, w * 0.92, bevel=0.25, up=(0, 0, 1))
    # corner castings
    for sx in (-1, 1):
        for sy in (-1, 1):
            for sz in (-1, 1):
                G.obox(B, MDARK, V(sx * s, sy * s, sz * s), V(2.5, 2.5, 2.5), bevel=0.4)
    # diagonal brace on the back face
    G.beam(B, WFRAME, V(-s, -s * 0.85, -s + 1.2), V(s, -s * 0.85, s - 1.2), 0.9, 0.55, bevel=0.2, up=(0, 1, 0))


def mesh_item_stone(B):
    """Hand-sized grey rock ~9 cm."""
    rock_lump(B, STONE, V(0, 0, 0), (4.6, 3.7, 3.1), seed=11, bumps=6, stacks=6, slices=10)
    rock_lump(B, STONE, V(2.7, 1.8, 1.2), (2.3, 2.0, 1.7), seed=23, bumps=4, stacks=4, slices=8)


def mesh_item_pile(B):
    """Small lumpy pile of soil / sand ~9 cm (tinted at runtime: CharTintable)."""
    rock_lump(B, CTINT, V(0, 0, -0.6), (4.6, 4.3, 2.5), seed=41, bumps=6, stacks=6, slices=12)
    rock_lump(B, CTINT, V(2.0, -1.2, -1.1), (2.7, 2.5, 1.6), seed=43, bumps=4, stacks=4, slices=8)
    rock_lump(B, CTINT, V(-2.3, 1.4, -1.2), (2.4, 2.2, 1.4), seed=47, bumps=4, stacks=4, slices=8)


def mesh_item_ore(B):
    """Ore chunk ~8.5 cm: rocky matrix (CharTintable) with 3 protruding crystal facets (CharTintable too)."""
    rock_lump(B, CTINT, V(0, 0, 0), (4.1, 3.6, 3.2), seed=5, bumps=6, stacks=6, slices=10)
    for (c, r, rz) in (((1.9, 1.2, 2.2), 1.35, 2.4), ((-2.1, 0.6, 1.8), 1.15, 2.0), ((0.2, -2.0, 2.1), 1.0, 1.8)):
        R = G.frame_from_axis(V(c[0] * 0.35, c[1] * 0.35, 1.0), up=(0, 1, 0))
        # hexagonal crystal: two stacked frusta
        cx, cy, cz = c
        rr = float(r)
        G.cyl(B, CTINT, V(cx, cy, cz - 1.2), V(cx + rr * 0.35, cy + rr * 0.35, cz + rz * 0.35), rr, rr * 0.9, sides=6, caps=(True, False), phase=0.3)
        G.cyl(B, CTINT, V(cx + rr * 0.35, cy + rr * 0.35, cz + rz * 0.35),
              V(cx + rr * 0.75, cy + rr * 0.75, cz + rz), rr * 0.9, 0.12, sides=6, caps=(False, True), phase=0.3)


def mesh_item_ingot(B):
    """Trapezoid metal ingot ~11 cm (CharTintable: tinted per metal at runtime)."""
    # lower body + tapered top
    G.abox(B, CTINT, -5.6, 5.6, -2.35, 2.35, -1.5, 0.35, bevel=0.28)
    # tapered upper trapezoid via frustum-like prism: build with quads
    z0, z1 = 0.3, 1.55
    a0, b0 = 5.3, 2.05
    a1, b1 = 4.3, 1.35
    corners0 = [(-a0, -b0, z0), (a0, -b0, z0), (a0, b0, z0), (-a0, b0, z0)]
    corners1 = [(-a1, -b1, z1), (a1, -b1, z1), (a1, b1, z1), (-a1, b1, z1)]
    for k in range(4):
        p0, p1, p2, p3 = corners0[k], corners0[(k + 1) % 4], corners1[(k + 1) % 4], corners1[k]
        P = np.array([p0, p1, p2, p3])
        c = P.mean(axis=0)
        hint = np.array([c[0], c[1], 0.25])
        n = hint / np.linalg.norm(hint)
        G.emit_quad(B, CTINT, P, np.repeat(n[None, :], 4, axis=0), np.array([[0, 0], [1, 0], [1, 1], [0, 1]], float), hint)
    G.emit_quad(B, CTINT, np.array(corners1), np.repeat(np.array([[0, 0, 1.0]]), 4, axis=0), np.array([[0, 0], [1, 0], [1, 1], [0, 1]], float), V(0, 0, 1))
    # stamp line
    G.abox(B, CTINT, -2.4, 2.4, -0.3, 0.3, 1.5, 1.68, bevel=0.05)


def mesh_item_plate(B):
    """Rolled steel plate ~14x9 cm with chamfer, corner holes and rivets."""
    G.abox(B, METAL, -7.0, 7.0, -4.5, 4.5, -0.45, 0.45, bevel=0.32)
    for sx in (-5.6, 5.6):
        for sy in (-3.2, 3.2):
            G.tube(B, MDARK, V(sx, sy, 0.36), V(sx, sy, 0.48), 0.85, 0.45, sides=12)
    for k in range(4):
        G.abox(B, MLIGHT, -5.0 + k * 3.2, -4.2 + k * 3.2, -3.2, 3.2, 0.43, 0.52, bevel=0.06)


def mesh_item_gear(B):
    """Machined gear ~9.5 cm: toothed rim, hub, 5 spokes, center bore."""
    R = 4.1
    G.cyl(B, MLIGHT, V(0, 0, -0.55), V(0, 0, 0.55), R * 0.82, R * 0.82, sides=24, caps=(True, True))
    G.tube(B, MLIGHT, V(0, 0, -0.6), V(0, 0, 0.6), R, R * 0.80, sides=24)
    for k in range(10):
        a = k * math.pi / 5.0
        Rb = G.frame_from_axis(V(math.cos(a), math.sin(a), 0), up=(0, 0, 1))
        G.obox(B, MLIGHT, V(math.cos(a) * (R + 0.35), math.sin(a) * (R + 0.35), 0), V(1.25, 1.65, 1.1), Rb, bevel=0.22)
    G.tube(B, MDARK, V(0, 0, -0.75), V(0, 0, 0.75), 1.75, 0.95, sides=16)
    for k in range(5):
        a = k * 2.0 * math.pi / 5.0
        G.beam(B, MLIGHT, V(math.cos(a) * 1.6, math.sin(a) * 1.6, 0), V(math.cos(a) * 3.3, math.sin(a) * 3.3, 0), 1.0, 0.8, bevel=0.2, up=(0, 0, 1))


def mesh_item_wire(B):
    """Coil of copper wire ~9 cm with two stripped lead ends."""
    R, r = 3.2, 0.55
    n = 18
    for k in range(n):
        a0 = 2 * math.pi * k / n
        a1 = 2 * math.pi * (k + 1) / n
        p0 = V(math.cos(a0) * R, math.sin(a0) * R, -1.2)
        p1 = V(math.cos(a1) * R, math.sin(a1) * R, -1.2)
        G.cyl(B, COPPER, p0, p1, r, r, sides=8, caps=(False, False))
    for layer, zz in enumerate((-1.2, -0.15, 0.9)):
        for k in range(n):
            a0 = 2 * math.pi * k / n
            a1 = 2 * math.pi * (k + 1) / n
            G.cyl(B, COPPER, V(math.cos(a0) * R, math.sin(a0) * R, zz), V(math.cos(a1) * R, math.sin(a1) * R, zz), r, r, sides=8, caps=(False, False))
    # tie wrap
    for ang in (0.6, 3.5):
        G.obox(B, RUBBER, V(math.cos(ang) * R, math.sin(ang) * R, -0.15), V(0.9, 1.6, 3.4),
               G.frame_from_axis(V(-math.sin(ang), math.cos(ang), 0), up=(0, 0, 1)), 0.2)
    # leads
    G.cyl(B, RUBBER, V(R, 0.4, 0.9), V(R + 3.0, 1.6, 0.2), r * 0.9, r * 0.9, sides=8, caps=(False, False))
    G.cyl(B, COPPER, V(R + 3.0, 1.6, 0.2), V(R + 4.4, 2.2, -0.1), r * 0.62, r * 0.55, sides=8, caps=(True, True))
    G.cyl(B, RUBBER, V(R, -0.5, 0.9), V(R + 2.8, -1.9, -0.6), r * 0.9, r * 0.9, sides=8, caps=(False, False))
    G.cyl(B, COPPER, V(R + 2.8, -1.9, -0.6), V(R + 4.1, -2.5, -1.0), r * 0.62, r * 0.55, sides=8, caps=(True, True))


def mesh_item_circuit(B):
    """Green circuit board ~9x6.5 cm with chips, copper traces, gold pins and a capacitor."""
    G.abox(B, CGREEN, -4.6, 4.6, -3.3, 3.3, -0.25, 0.25, bevel=0.12)
    G.abox(B, MDARK, -2.6, 1.2, -1.2, 1.2, 0.25, 0.85, bevel=0.14)
    for k in range(6):
        xx = -2.3 + k * 0.62
        G.abox(B, MLIGHT, xx, xx + 0.28, -1.75, -1.2, 0.25, 0.55, bevel=0.04)
        G.abox(B, MLIGHT, xx, xx + 0.28, 1.2, 1.75, 0.25, 0.55, bevel=0.04)
    G.abox(B, MDARK, 2.0, 3.6, -2.3, -0.5, 0.25, 0.72, bevel=0.1)
    G.cyl(B, COPPER, V(2.4, 1.6, 0.25), V(2.4, 1.6, 1.55), 0.62, 0.62, sides=12, caps=(True, True))
    G.cyl(B, COPPER, V(3.3, 2.2, 0.25), V(3.3, 2.2, 1.05), 0.42, 0.42, sides=10, caps=(True, True))
    # gold edge connector
    for k in range(5):
        yy = -2.6 + k * 1.15
        G.abox(B, CRED if False else MLIGHT, -4.75, -4.2, yy, yy + 0.7, -0.18, 0.32, bevel=0.04)
    # traces
    for (x0, y0, x1, y1) in ((-4.2, 2.4, -2.8, 2.4), (-2.8, 2.4, -2.8, 1.3), (1.4, 0.0, 2.4, 0.0), (3.6, -0.5, 3.6, -2.2), (-4.0, -2.3, -3.0, -1.4)):
        G.beam(B, COPPER, V(x0, y0, 0.27), V(x1, y1, 0.27), 0.22, 0.08, bevel=0.02, up=(0, 0, 1))
    for (xx, yy) in ((-4.2, 2.4), (3.6, -2.2), (-3.0, -1.4)):
        G.cyl(B, COPPER, V(xx, yy, 0.25), V(xx, yy, 0.36), 0.34, 0.34, sides=10, caps=(True, True))


def mesh_item_motor(B):
    """Small electric motor ~11 cm: ribbed steel can, copper end windings, shaft, cable."""
    G.cyl(B, METAL, V(-4.6, 0, 0), V(4.2, 0, 0), 3.3, 3.3, sides=18, caps=(True, True))
    for xc in (-3.2, -1.6, 0.0, 1.6, 3.2):
        G.tube(B, MDARK, V(xc - 0.3, 0, 0), V(xc + 0.3, 0, 0), 3.65, 3.25, sides=18)
    G.cyl(B, MDARK, V(4.2, 0, 0), V(5.6, 0, 0), 2.9, 2.5, sides=16, caps=(True, True))
    G.cyl(B, MLIGHT, V(5.6, 0, 0), V(8.6, 0, 0), 1.05, 1.0, sides=12, caps=(True, True))
    G.abox(B, MLIGHT, 6.8, 8.4, -0.35, 0.35, 0.85, 1.35, bevel=0.1)
    G.cyl(B, COPPER, V(-5.4, 0, 0), V(-4.6, 0, 0), 2.3, 2.6, sides=16, caps=(True, True))
    G.tube(B, MORANGE, V(0.4, 3.1, 2.2), V(2.2, 3.1, 2.2), 0.7, 0.35, sides=10)
    # mounting feet
    for xc in (-2.6, 1.8):
        G.abox(B, MDARK, xc - 1.1, xc + 1.1, -4.3, 4.3, -3.9, -2.9, bevel=0.3)
    # cable
    G.cyl(B, RUBBER, V(-4.0, -2.0, 1.8), V(-6.6, -3.2, 0.3), 0.5, 0.5, sides=8, caps=(False, True))
    G.cyl(B, CRED if False else MLIGHT, V(-6.6, -3.2, 0.3), V(-7.4, -3.6, -0.2), 0.32, 0.3, sides=8, caps=(True, True))


def mesh_item_nail(B):
    """Three iron nails ~6 cm."""
    for (x, y, ang) in ((0, 0, 0.1), (1.4, 1.0, -0.25), (-1.2, -1.0, 0.38)):
        R = G.frame_from_axis(V(math.cos(ang), math.sin(ang), 0.06 * math.sin(ang * 7)), up=(0, 0, 1))
        base = V(x - math.cos(ang) * 2.8, y - math.sin(ang) * 2.8, 0)
        G.cyl(B, METAL, base, base + R[:, 0] * 5.4, 0.24, 0.04, sides=8, caps=(False, True))
        G.cyl(B, MLIGHT, base - R[:, 0] * 0.12, base + R[:, 0] * 0.1, 0.52, 0.5, sides=12, caps=(True, True))


def mesh_item_fiber(B):
    """Bundle of plant fibers ~12 cm, tied in the middle with a leaf wrap."""
    for k, (dx, dy, bend) in enumerate(((0.0, 0.0, 0.7), (0.9, 0.3, -0.5), (-0.8, 0.6, 0.4), (0.3, -0.9, -0.7), (-0.5, -0.7, 0.3))):
        p0 = V(-6.4 + k * 0.5, -0.6 + dy, -0.3 + dx)
        p1 = V(-0.2, dy * 0.4, 0.2 + dx * 0.5)
        p2 = V(6.6 - k * 0.4, 0.8 + dy, 0.3 + dx + bend)
        G.cyl(B, CLEAF if k % 2 == 0 else CBARK, p0, p1, 0.42, 0.5, sides=7, caps=(True, False))
        G.cyl(B, CLEAF if k % 2 == 0 else CBARK, p1, p2, 0.5, 0.32, sides=7, caps=(False, True))
    G.tube(B, CBROWN, V(-0.4, 0, 0.15), V(0.7, 0, 0.15), 1.75, 1.15, sides=12)


def mesh_item_waterskin(B):
    """Leather waterskin ~15 cm: flattened pouch, neck, stopper, strap."""
    ellipsoid(B, CLEATHER, V(0.0, 0, -1.0), (5.2, 3.0, 6.2), stacks=8, slices=16)
    G.cyl(B, CLEATHER, V(0, 0, 4.6), V(0, 0, 7.6), 2.0, 1.45, sides=14, caps=(False, False))
    G.tube(B, CBROWN, V(0, 0, 7.2), V(0, 0, 8.1), 1.85, 1.15, sides=14)
    G.cyl(B, CBROWN, V(0, 0, 7.8), V(0, 0, 9.5), 1.3, 1.15, sides=12, caps=(True, True))
    # seam + strap
    for sy in (-1.0, 1.0):
        G.beam(B, CLEATHER, V(-6.0, 2.2 * sy, 5.6), V(0.0, 3.05 * sy, 6.6), 1.1, 0.5, bevel=0.15)
        G.beam(B, CLEATHER, V(0.0, 3.05 * sy, 6.6), V(6.0, 2.2 * sy, 5.6), 1.1, 0.5, bevel=0.15)
        G.cyl(B, CBROWN, V(0, 0, 0.8), V(0, 0, 1.4), 1.15, 1.05, sides=12, caps=(True, True)) if False else None
    G.tube(B, CLEATHER, V(0, 0, 1.4), V(0, 0, 1.7), 5.35, 4.95, sides=16)
    G.tube(B, CLEATHER, V(0, 0, -4.6), V(0, 0, -4.3), 5.2, 4.8, sides=16)


def mesh_item_hand(B):
    """Bare first-person hand/fist + forearm (skin). Wrist/forearm near z=0, fist toward +Z (~19 cm)."""
    # forearm (tapers toward the wrist)
    G.cyl(B, CSKIN, V(0, 0, 0.0), V(0, 0, 9.5), 3.7, 3.15, sides=16, caps=(True, False))
    # sleeve cuff rolled up at the bottom
    G.tube(B, MORANGE, V(0, 0, 0.6), V(0, 0, 4.0), 4.0, 3.45, sides=16)
    # palm/fist block
    G.abox(B, CSKIN, -2.9, 2.9, -3.6, 3.6, 9.2, 15.8, bevel=1.5)
    # fingers curled (4 knuckle cylinders across the front)
    for k in range(4):
        yy = -2.7 + k * 1.8
        G.cyl(B, CSKIN, V(1.6, yy, 15.2), V(3.9, yy, 14.2), 0.92, 0.86, sides=8, caps=(True, True))
        G.cyl(B, CSKIN, V(3.9, yy, 14.2), V(4.2, yy, 11.9), 0.84, 0.8, sides=8, caps=(False, True))
    # thumb across the front
    G.cyl(B, CSKIN, V(1.8, -3.3, 10.6), V(3.2, -4.3, 12.8), 1.1, 1.0, sides=10, caps=(True, False))
    G.cyl(B, CSKIN, V(3.2, -4.3, 12.8), V(3.4, -3.8, 14.9), 1.0, 0.9, sides=10, caps=(False, True))
    # wrist crease
    G.tube(B, CSKIN, V(0, 0, 8.8), V(0, 0, 9.6), 3.35, 2.9, sides=16)


# =============================================================================================
# registry
# =============================================================================================

MESHES = [
    # name, fn, family, desc, slots-order hint
    ("SM_Tool_Drill_1", mesh_tool_drill_1, "drill", "Pulse Borer (tier 1): compact cyan pulse emitter, auger bit ~58 cm"),
    ("SM_Tool_Drill_2", mesh_tool_drill_2, "drill", "Wide Bore (tier 2): fat orange bell-mouth wide-bore emitter, crown bit ~60 cm"),
    ("SM_Tool_Drill_3", mesh_tool_drill_3, "drill", "Tunnel Cutter (tier 3): long violet inline motor + triple-blade cutter head ~76 cm"),
    ("SM_Tool_Drill_4", mesh_tool_drill_4, "drill", "Directional Drill (tier 4): red rail-gun precision drill with scope + needle bit ~78 cm"),
    ("SM_Item_Berries", mesh_item_berries, "item", "Cluster of 7 glossy red berries with leaves"),
    ("SM_Item_Mushroom", mesh_item_mushroom, "item", "Two forest mushrooms: cream stems, brown spotted caps"),
    ("SM_Item_WoodLog", mesh_item_wood_log, "item", "Short wood log ~19 cm: bark, growth-ring ends, branch stub"),
    ("SM_Item_Plank", mesh_item_plank, "item", "Two stacked sawn planks ~22 cm"),
    ("SM_Item_Stick", mesh_item_stick, "item", "Bent wooden stick ~24 cm"),
    ("SM_Item_Frame", mesh_item_frame, "item", "Small structural frame cube ~15 cm"),
    ("SM_Item_Stone", mesh_item_stone, "item", "Hand-sized grey rock ~9 cm"),
    ("SM_Item_Pile", mesh_item_pile, "item", "Lumpy pile of soil/sand ~9 cm (tinted)"),
    ("SM_Item_Ore", mesh_item_ore, "item", "Ore chunk with crystal facets ~9 cm (tinted)"),
    ("SM_Item_Ingot", mesh_item_ingot, "item", "Trapezoid metal ingot ~11 cm (tinted)"),
    ("SM_Item_Plate", mesh_item_plate, "item", "Rolled steel plate ~14 cm with rivets"),
    ("SM_Item_Gear", mesh_item_gear, "item", "Machined gear ~9.5 cm"),
    ("SM_Item_Wire", mesh_item_wire, "item", "Copper wire coil ~9 cm with lead ends"),
    ("SM_Item_Circuit", mesh_item_circuit, "item", "Green circuit board ~9 cm"),
    ("SM_Item_Motor", mesh_item_motor, "item", "Small electric motor ~11 cm"),
    ("SM_Item_Nail", mesh_item_nail, "item", "Three iron nails ~6 cm"),
    ("SM_Item_Fiber", mesh_item_fiber, "item", "Bundle of plant fibers ~13 cm"),
    ("SM_Item_WaterSkin", mesh_item_waterskin, "item", "Leather waterskin ~15 cm"),
    ("SM_Item_Hand", mesh_item_hand, "hand", "Bare first-person fist/forearm ~18 cm"),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {"generator": "gen_character_assets.py", "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up)", "meshes": []}
    problems = []
    for name, fn, family, desc in MESHES:
        if args.only and args.only.lower() not in name.lower():
            continue
        B = G.Builder(name)
        fn(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = B.bounds()
        if not np.all(np.isfinite(mn)) or not np.all(np.isfinite(mx)):
            problems.append(f"{name}: non-finite bounds")
        if family == "drill" and not (-21.0 <= mn[2] <= 0.0 and 40.0 <= mx[2] <= 100.0):
            problems.append(f"{name}: drill tool axis z range [{mn[2]:.2f},{mx[2]:.2f}] unexpected")
        for slot, P, N, UV, T in arrs:
            ln = np.linalg.norm(N, axis=1)
            if ln.min() < 0.5:
                problems.append(f"{name}/{slot}: degenerate normals (min {ln.min():.2f})")
                break
        want_nanite = bool(tris > 2000)
        slots = [s for s, *_ in arrs]
        doc, stats = G.build_gltf(name, arrs, extras={"family": family, "desc": desc})
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = G.validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        entry = {
            "asset": name, "file": f"{name}.gltf", "family": family, "desc": desc,
            "collision": "none", "nanite_requested": want_nanite, "triangles": tris,
            "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(mx[i] - mn[i]), 2) for i in range(3)]},
        }
        manifest["meshes"].append(entry)
        print(f"[char-mesh] {name:<20} tris {tris:>5}  slots {len(slots):>2}  size ({mx[0]-mn[0]:5.1f},{mx[1]-mn[1]:5.1f},{mx[2]-mn[2]:5.1f}) cm  z[{mn[2]:6.1f},{mx[2]:6.1f}]")
    (out_dir / "manifest_generated.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[char-mesh] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s -> {out_dir}")
    if problems:
        print("[char-mesh] PROBLEMS:")
        for p in problems:
            print("   -", p)
        sys.exit(1)
    print("[char-mesh] checks OK")


if __name__ == "__main__":
    main()
