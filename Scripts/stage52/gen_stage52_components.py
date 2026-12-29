#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - 16 procedural component models (glTF 2.0, CC0, deterministic).

Writes SM_Comp_<id>.gltf + manifest_components.json to SourceArt/Stage52/Generated/Components.
Every mesh: centimetres, centred at the origin (bbox centre = 0,0,0), +Z up, 10-25 cm, 300-3500 tris,
material slots = "Comp_*" -> MI_Comp_* under /Game/Components/Materials (master M_Comp_PBR).

Usage: python Scripts/stage52/gen_stage52_components.py [--out DIR] [--only ID]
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
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
from s52_common import *  # noqa: F401,F403,E402
import s52_common as S  # noqa: E402

DEFAULT_OUT = S.ROOT / "SourceArt" / "Stage52" / "Generated" / "Components"

US, UC = 0.04, 4.0           # box UV: 1 tile / 25 cm; curved primitives: 4 tiles / m
STEEL, SLIGHT, DSTEEL, IRON = "Comp_Steel", "Comp_SteelLight", "Comp_DarkSteel", "Comp_Iron"
COPPER, BRASS, GOLD, COBALT = "Comp_Copper", "Comp_Brass", "Comp_Gold", "Comp_Cobalt"
PLAS, PLASO, PLASW, PCB, CARBON = "Comp_Plastic", "Comp_PlasticOrange", "Comp_PlasticWhite", "Comp_PCB", "Comp_Carbon"
CRYS, GCYAN, GORANGE, GURAN, GBLUE = "Comp_CrystalViolet", "Comp_GlowCyan", "Comp_GlowOrange", "Comp_GlowUranium", "Comp_GlowBlue"
RUB = "Comp_Rubber"


def bx(B, slot, x0, x1, y0, y1, z0, z1, bevel=0.45, top_uv=None):
    abox(B, slot, x0, x1, y0, y1, z0, z1, bevel, top_uv=top_uv, uv_scale=US)


def bxr(B, slot, center, size, R=None, bevel=0.3, top_uv=None):
    obox(B, slot, center, size, E if R is None else R, bevel, top_uv=top_uv, uv_scale=US)


def cy(B, slot, p0, p1, r0, r1=None, sides=14, caps=(True, True), phase=0.0, cap_slot=None):
    cyl(B, slot, p0, p1, r0, r1, sides=sides, caps=caps, phase=phase, uv_scale=UC, cap_slot=cap_slot)


def tor(B, slot, center, axis, R, r, M=18, N=8, arc=None, caps=False):
    torus(B, slot, center, axis, R, r, seg_major=M, seg_minor=N, arc=arc, uv_scale=UC, end_caps=caps)


def sph(B, slot, center, r, seg=12, rings=8, axis=(0, 0, 1)):
    sphere(B, slot, center, r, seg=seg, rings=rings, axis=axis, uv_scale=UC)


def bbolt(B, pos, axis, r=0.7, h=0.6, slot=DSTEEL, washer=True):
    bolt(B, pos, axis, r=r, h=h, slot=slot, washer=washer)


def sweep(B, slot, pts, r, sides=8, caps=(True, True), radii=None):
    sweep_tube(B, slot, pts, r, sides=sides, caps=caps, uv_scale=UC, radii=radii)


# =============================================================================================
# 1. steel_plate
# =============================================================================================

def mesh_steel_plate(B):
    # bottom sub-plate (dark steel) + 2 stacked brushed steel plates slightly rotated
    bx(B, DSTEEL, -11.0, 11.0, -8.0, 8.0, -2.1, -0.9, 0.55)
    bxr(B, STEEL, (0.4, -0.3, -0.30), (21.0, 15.6, 1.15), rot_z(4.0), 0.45)
    bxr(B, SLIGHT, (-0.2, 0.2, 0.60), (19.0, 14.2, 1.15), rot_z(-2.0), 0.45)
    # stamped reinforcement rib + 2 edge clamp bars
    bx(B, STEEL, -5.6, 5.6, -1.3, 1.3, 1.15, 1.50, 0.18)
    bx(B, DSTEEL, -9.4, -7.4, -7.3, 7.3, 0.9, 1.45, 0.2)
    bx(B, DSTEEL, 7.4, 9.4, -7.3, 7.3, 0.9, 1.45, 0.2)
    # rivets on top plate + sub-plate corners
    for sx in (-1, 1):
        for sy in (-1, 1):
            bbolt(B, V(5.6 * sx, 4.6 * sy, 1.17), V(0, 0, 1), r=0.72, h=0.55, slot=DSTEEL)
    for sx in (-1, 1):
        for sy in (-1, 1):
            bbolt(B, V(10.2 * sx, 7.3 * sy, 0.65), V(0, 0.0, 1), r=0.42, h=0.32, slot=STEEL, washer=False)


# =============================================================================================
# 2. gear
# =============================================================================================

def mesh_gear(B):
    t = 2.8
    gear(B, STEEL, (0, 0, 0), (0, 0, 1), 6.9, 10.4, t, teeth=14, tooth_frac=0.50, tooth_slot=STEEL,
         core_sides=28, uv_scale=UC, bevel=0.28, phase=math.pi / 14)
    # hubs + raised bore collars (both faces)
    for sgn in (1, -1):
        cy(B, SLIGHT, (0, 0, sgn * 1.4), (0, 0, sgn * 2.5), 3.7, 3.3, sides=18, caps=(False, True))
        cy(B, DSTEEL, (0, 0, sgn * 2.5), (0, 0, sgn * 2.75), 1.55, 1.55, sides=14, caps=(False, True))
        cy(B, PLAS, (0, 0, sgn * 2.3), (0, 0, sgn * 2.48), 1.55, 1.55, sides=14, caps=(False, True))
        # 5 lightening holes (dark recessed discs)
        for k in range(5):
            ang = math.radians(18.0 + k * 72.0)
            hx, hy = 4.85 * math.cos(ang), 4.85 * math.sin(ang)
            cy(B, PLAS, (hx, hy, sgn * 1.33), (hx, hy, sgn * 1.52), 1.02, sides=12, caps=(False, True))
    # small engraved timing mark on top face
    bx(B, SLIGHT, 5.6, 6.7, -0.22, 0.22, 1.38, 1.56, 0.08)


# =============================================================================================
# 3. wire
# =============================================================================================

def mesh_wire(B):
    # flanges
    cy(B, PLASO, (0, 0, -5.6), (0, 0, -4.4), 6.0, 5.6, sides=24)
    cy(B, PLASO, (0, 0, 4.4), (0, 0, 5.6), 5.6, 6.0, sides=24)
    cy(B, PLAS, (0, 0, -4.4), (0, 0, 4.4), 3.0, sides=16, caps=(False, False))
    # copper windings: 5 turns (torus rings) with alternating radius
    zs = [-3.3, -1.65, 0.0, 1.65, 3.3]
    rs = [3.95, 4.15, 4.05, 4.15, 3.95]
    for zc, rr in zip(zs, rs):
        tor(B, COPPER, (0, 0, zc), (0, 0, 1), rr, 0.92, M=18, N=8)
    # loose wire ends (top out to the side, bottom short tail)
    sweep(B, COPPER, [V(4.3, 0.2, 4.9), V(5.9, 0.6, 6.4), V(7.4, 1.6, 6.7), V(8.3, 2.6, 5.9)], 0.42, sides=8)
    sweep(B, COPPER, [V(-4.0, -0.4, -4.9), V(-5.8, -0.9, -6.2), V(-7.6, -1.9, -6.0)], 0.42, sides=8)
    # axle hub caps
    cy(B, DSTEEL, (0, 0, 5.55), (0, 0, 5.95), 1.65, 1.45, sides=14, caps=(False, True))
    cy(B, DSTEEL, (0, 0, -5.95), (0, 0, -5.55), 1.45, 1.65, sides=14, caps=(True, False))
    # wire clamp / label on the top flange
    bxr(B, SLIGHT, (0, -4.4, 5.78), (3.2, 1.8, 0.22), rot_z(20.0), 0.1)
    bxr(B, DSTEEL, (2.0, 3.2, 5.72), (1.2, 1.2, 0.5), None, 0.15)
    bbolt(B, V(2.0, 3.2, 5.95), V(0, 0, 1), r=0.42, h=0.3, slot=STEEL, washer=False)


# =============================================================================================
# 4. circuit
# =============================================================================================

def mesh_circuit(B):
    # PCB substrate 20 x 13 x 0.8; top face UV 0..1 -> full PCB texture
    bx(B, PCB, -10.0, 10.0, -6.5, 6.5, -0.5, 0.3, 0.22, top_uv=(0.0, 0.0, 1.0, 1.0))
    # mounting holes (gold ring + dark drill) - 4 corners
    for sx in (-1, 1):
        for sy in (-1, 1):
            cy(B, GOLD, (8.8 * sx, 5.3 * sy, 0.30), (8.8 * sx, 5.3 * sy, 0.44), 0.95, sides=12, caps=(False, True))
            cy(B, PLAS, (8.8 * sx, 5.3 * sy, 0.44), (8.8 * sx, 5.3 * sy, 0.50), 0.50, sides=10, caps=(False, True))
    # main QFP microcontroller (44 pins)
    cx, cyy = -3.2, 0.9
    bx(B, PLAS, cx - 2.3, cx + 2.3, cyy - 2.3, cyy + 2.3, 0.30, 1.20, 0.25)
    for k in range(7):
        off = -1.8 + k * 0.6
        bx(B, SLIGHT, cx + off - 0.14, cx + off + 0.14, cyy - 2.95, cyy - 2.2, 0.30, 0.62, 0.0)
        bx(B, SLIGHT, cx + off - 0.14, cx + off + 0.14, cyy + 2.2, cyy + 2.95, 0.30, 0.62, 0.0)
        bx(B, SLIGHT, cx - 2.95, cx - 2.2, cyy + off - 0.14, cyy + off + 0.14, 0.30, 0.62, 0.0)
        bx(B, SLIGHT, cx + 2.2, cx + 2.95, cyy + off - 0.14, cyy + off + 0.14, 0.30, 0.62, 0.0)
    bx(B, SLIGHT, cx - 1.1, cx + 1.1, cyy - 0.2, cyy + 0.2, 1.18, 1.26, 0.0)
    # secondary SOIC chip
    sx2, sy2 = 5.0, -2.1
    bx(B, PLAS, sx2 - 1.6, sx2 + 1.6, sy2 - 1.25, sy2 + 1.25, 0.30, 1.00, 0.2)
    for k in range(4):
        off = -1.05 + k * 0.7
        bx(B, SLIGHT, sx2 - 1.85, sx2 - 1.55, sy2 + off - 0.14, sy2 + off + 0.14, 0.30, 0.56, 0.0)
        bx(B, SLIGHT, sx2 + 1.55, sx2 + 1.85, sy2 + off - 0.14, sy2 + off + 0.14, 0.30, 0.56, 0.0)
    # crystal oscillator
    cy(B, SLIGHT, (3.6, 3.7, 0.30), (3.6, 3.7, 1.25), 0.75, 0.62, sides=12, caps=(False, True))
    # electrolytic capacitors
    for (px, py) in ((-7.4, -4.4), (-7.4, -1.9)):
        cy(B, SLIGHT, (px, py, 0.30), (px, py, 1.55), 0.85, 0.85, sides=12, caps=(False, False))
        cy(B, DSTEEL, (px, py, 1.55), (px, py, 1.72), 0.86, 0.80, sides=12, caps=(False, True))
    # edge connector gold fingers along -Y edge (10)
    for k in range(10):
        x0 = -8.4 + k * 1.72
        bx(B, GOLD, x0, x0 + 1.0, -6.55, -5.05, 0.28, 0.44, 0.0)
    # pin header (1x4) with gold pins
    bx(B, PLAS, 5.8, 8.4, 3.5, 4.9, 0.30, 1.45, 0.2)
    for k in range(4):
        px = 6.3 + k * 0.55
        cy(B, GOLD, (px, 4.2, 1.45), (px, 4.2, 2.75), 0.17, 0.17, sides=6, caps=(False, True))
    # voltage regulator (SOT-223 like) + resistor bank
    bx(B, PLAS, 0.3, 2.5, 3.3, 4.9, 0.30, 0.95, 0.15)
    bx(B, SLIGHT, 0.6, 2.2, 4.9, 5.25, 0.30, 0.55, 0.0)
    for k in range(3):
        bx(B, SLIGHT, 0.6 + k * 0.6, 1.0 + k * 0.6, 2.95, 3.3, 0.30, 0.55, 0.0)
    for k in range(5):
        bx(B, PLAS, -1.2 + k * 1.15, -0.45 + k * 1.15, 4.3, 5.3, 0.30, 0.58, 0.0)


# =============================================================================================
# 5. motor
# =============================================================================================

def mesh_motor(B):
    AX = V(1, 0, 0)
    # body + cooling fins
    cy(B, DSTEEL, (-7.6, 0, 0), (3.5, 0, 0), 5.35, 5.35, sides=24)
    for k in range(6):
        x0 = -6.4 + k * 1.72
        cy(B, STEEL, (x0, 0, 0), (x0 + 0.66, 0, 0), 6.4, 6.4, sides=24)
    # front end bell + bearing boss + shaft with key
    cy(B, PLASO, (3.5, 0, 0), (5.0, 0, 0), 5.75, 5.05, sides=24, caps=(False, True))
    cy(B, STEEL, (5.0, 0, 0), (6.6, 0, 0), 2.65, 2.05, sides=16, caps=(False, True))
    cy(B, SLIGHT, (6.4, 0, 0), (12.2, 0, 0), 1.25, 1.12, sides=14, caps=(False, True))
    bx(B, DSTEEL, 9.4, 11.5, -0.36, 0.36, 0.95, 1.55, 0.12)
    cy(B, SLIGHT, (11.8, 0, 0), (12.45, 0, 0), 1.12, 0.88, sides=14, caps=(False, True))
    # rear cap + terminal box + terminals + label
    cy(B, DSTEEL, (-9.4, 0, 0), (-7.6, 0, 0), 5.0, 5.45, sides=24, caps=(True, False))
    cy(B, PLAS, (-9.75, 0, 0), (-9.4, 0, 0), 3.0, 3.6, sides=16, caps=(True, False))
    bx(B, PLAS, -5.9, -0.9, -2.3, 2.3, 5.0, 7.0, 0.35)
    for xc in (-4.4, -2.4):
        cy(B, PLAS, (xc, 0, 7.0), (xc, 0, 7.25), 0.85, 0.85, sides=10, caps=(False, True))
        cy(B, COPPER, (xc, 0, 7.25), (xc, 0, 8.25), 0.52, 0.52, sides=10, caps=(False, True))
    bx(B, PLASO, -1.4, 0.2, -1.3, 1.3, 6.98, 7.10, 0.03)
    # mounting foot: base plate + 2 pedestal legs + 4 bolts
    bx(B, STEEL, -6.2, 1.6, -4.6, 4.6, -8.5, -7.1, 0.3)
    bx(B, DSTEEL, -5.5, -1.2, -4.2, -3.0, -7.1, -5.2, 0.2)
    bx(B, DSTEEL, -5.5, -1.2, 3.0, 4.2, -7.1, -5.2, 0.2)
    for bx_ in (-5.3, 0.7):
        for by_ in (-3.8, 3.8):
            bbolt(B, V(bx_, by_, -8.5), V(0, 0, -1), r=0.58, h=0.42, slot=DSTEEL)


# =============================================================================================
# 6. metal_pipe
# =============================================================================================

def mesh_metal_pipe(B):
    # hollow tube along X, 24 cm long
    tube(B, STEEL, V(-9.2, 0, 0), V(9.2, 0, 0), 5.5, 4.35, sides=24, uv_scale=UC)
    # orange flanges
    tube(B, PLASO, V(-12.0, 0, 0), V(-9.4, 0, 0), 7.6, 4.35, sides=24, uv_scale=UC)
    tube(B, PLASO, V(9.4, 0, 0), V(12.0, 0, 0), 7.6, 4.35, sides=24, uv_scale=UC)
    # flange bolt rings (6 each)
    for (xb, ax) in ((-9.4, V(1, 0, 0)), (9.4, V(-1, 0, 0))):
        for k in range(6):
            ang = (k + 0.5) * math.pi / 3.0
            bbolt(B, V(xb, 6.35 * math.cos(ang), 6.35 * math.sin(ang)), ax, r=0.60, h=0.55, slot=DSTEEL)
    # centre reinforcing collar
    tube(B, DSTEEL, V(-1.5, 0, 0), V(1.5, 0, 0), 6.25, 5.5, sides=24, uv_scale=UC)
    # dark inner plugs seen through the open ends
    cy(B, PLAS, (-11.3, 0, 0), (-11.0, 0, 0), 4.35, sides=24, caps=(True, False))
    cy(B, PLAS, (11.0, 0, 0), (11.3, 0, 0), 4.35, sides=24, caps=(False, True))


# =============================================================================================
# 7. metal_grid
# =============================================================================================

def mesh_metal_grid(B):
    # outer frame 22 x 22 x 2.4 (4 bars)
    bx(B, DSTEEL, -11.0, 11.0, -11.0, -9.5, -1.2, 1.2, 0.3)
    bx(B, DSTEEL, -11.0, 11.0, 9.5, 11.0, -1.2, 1.2, 0.3)
    bx(B, DSTEEL, -11.0, -9.5, -9.5, 9.5, -1.2, 1.2, 0.3)
    bx(B, DSTEEL, 9.5, 11.0, -9.5, 9.5, -1.2, 1.2, 0.3)
    # inner lattice: 7 load bars along Y (top) + 7 cross bars along X (slightly lower), pitch 2.4 cm
    for k in range(7):
        c = -7.2 + k * 2.4
        bx(B, STEEL, c - 0.36, c + 0.36, -9.6, 9.6, -1.35, 1.35, 0.12)
        bx(B, SLIGHT, -9.6, 9.6, c - 0.34, c + 0.34, -1.05, 1.05, 0.12)
    # corner + mid-edge fasteners on the frame
    for sx in (-1, 1):
        for sy in (-1, 1):
            cy(B, SLIGHT, (10.25 * sx, 10.25 * sy, 1.2), (10.25 * sx, 10.25 * sy, 1.58), 0.62, 0.5, sides=8, caps=(False, True))
    for c in (-5.0, 0.0, 5.0):
        cy(B, SLIGHT, (10.25, c, 1.2), (10.25, c, 1.52), 0.48, 0.4, sides=8, caps=(False, True))
        cy(B, SLIGHT, (-10.25, c, 1.2), (-10.25, c, 1.52), 0.48, 0.4, sides=8, caps=(False, True))
    # small lift handles on +-Y frame edges
    for sy in (-1, 1):
        bx(B, PLASO, -2.2, 2.2, sy * 11.0 - 0.7, sy * 11.0 + 0.7, 0.2, 1.35, 0.25)


# =============================================================================================
# 8. copper_coil
# =============================================================================================

def mesh_copper_coil(B):
    # bobbin cheeks + ferrite core
    cy(B, PLASO, (0, 0, -6.1), (0, 0, -5.0), 6.1, 5.7, sides=20)
    cy(B, PLASO, (0, 0, 5.0), (0, 0, 6.1), 5.7, 6.1, sides=20)
    cy(B, DSTEEL, (0, 0, -6.95), (0, 0, 6.95), 2.05, sides=16)
    # wound copper: 7 turns
    for k in range(7):
        zc = -3.6 + k * 1.2
        rr = 3.18 + (0.07 if k % 2 else -0.03)
        tor(B, COPPER, (0, 0, zc), (0, 0, 1), rr, 0.86, M=18, N=7)
    # lead wires + solder ends
    sweep(B, COPPER, [V(3.6, 0.2, 4.2), V(5.0, 0.8, 5.95), V(6.4, 1.6, 6.25), V(7.4, 2.5, 5.55)], 0.34, sides=8)
    sweep(B, COPPER, [V(-3.6, 0.2, 4.2), V(-5.0, 0.8, 6.05), V(-6.4, 1.7, 6.35)], 0.34, sides=8)
    sph(B, GORANGE, (7.5, 2.6, 5.45), 0.44, seg=8, rings=6)
    sph(B, GORANGE, (-6.5, 1.75, 6.38), 0.44, seg=8, rings=6)
    # rating label on top cheek + 2 terminal lugs
    bx(B, SLIGHT, -2.6, 2.6, -0.9, 0.9, 6.08, 6.24, 0.05)
    bx(B, DSTEEL, 2.6, 4.0, -0.6, 0.6, 6.1, 6.8, 0.2)
    bbolt(B, V(3.3, 0, 6.8), V(0, 0, 1), r=0.42, h=0.32, slot=STEEL, washer=False)


# =============================================================================================
# 9. bearing
# =============================================================================================

def mesh_bearing(B):
    Z_ = V(0, 0, 1)
    # races (hollow)
    tube(B, SLIGHT, V(0, 0, -1.45), V(0, 0, 1.45), 8.0, 6.4, sides=28, uv_scale=UC)
    tube(B, STEEL, V(0, 0, -1.25), V(0, 0, 1.25), 5.25, 3.85, sides=24, uv_scale=UC)
    # chamfer lips
    tor(B, SLIGHT, (0, 0, 1.36), Z_, 7.2, 0.36, M=28, N=6)
    tor(B, SLIGHT, (0, 0, -1.36), Z_, 7.2, 0.36, M=28, N=6)
    # 10 balls
    for k in range(10):
        ang = math.radians(18.0 + k * 36.0)
        sph(B, SLIGHT, (5.85 * math.cos(ang), 5.85 * math.sin(ang), 0.0), 1.13, seg=10, rings=6)
    # brass cage ring weaving between balls (slightly smaller than ball centre line)
    tor(B, BRASS, (0, 0, 0), Z_, 5.85, 0.30, M=24, N=6)


# =============================================================================================
# 10. fasteners
# =============================================================================================

def mesh_fasteners(B):
    # tray 20 x 13, top at z = 0
    bx(B, DSTEEL, -10.0, 10.0, -6.5, 6.5, -0.8, 0.0, 0.3)
    bx(B, RUB, -9.3, 9.3, -5.8, 5.8, -0.02, 0.10, 0.05)

    def hex_bolt(x, y, s=1.0, z0=0.1):
        z = z0
        cy(B, STEEL, (x, y, z), (x, y, z + 0.32 * s), 2.65 * s, 2.65 * s, sides=12)          # washer
        cy(B, STEEL, (x, y, z + 0.32 * s), (x, y, z + 1.85 * s), 2.05 * s, 2.05 * s, sides=6)  # hex head
        cy(B, SLIGHT, (x, y, z + 1.85 * s), (x, y, z + 6.3 * s), 1.02 * s, 1.02 * s, sides=10, caps=(True, False))
        # thread crests
        for k in range(5):
            zt = z + (3.55 + k * 0.55) * s
            cy(B, STEEL, (x, y, zt), (x, y, zt + 0.3 * s), 1.26 * s, 1.26 * s, sides=10)
        cy(B, SLIGHT, (x, y, z + 6.3 * s), (x, y, z + 6.8 * s), 1.02 * s, 0.62 * s, sides=10, caps=(False, True))

    hex_bolt(-6.0, 3.0, 1.0)
    hex_bolt(-1.6, 3.5, 0.82)

    # two machine screws lying along X
    def screw(x0, y, z_c, length=8.0):
        cy(B, SLIGHT, (x0, y, z_c), (x0 + 0.95, y, z_c), 1.45, 1.45, sides=12)          # pan head
        bx(B, PLAS, x0 - 0.06, x0 + 0.2, y - 0.35, y + 0.35, z_c - 1.25, z_c + 1.25, 0.02)  # slot
        cy(B, SLIGHT, (x0 + 0.95, y, z_c), (x0 + length, y, z_c), 0.62, 0.62, sides=10, caps=(False, True))
        for k in range(5):
            xt = x0 + 2.0 + k * 1.05
            cy(B, STEEL, (xt, y, z_c), (xt + 0.36, y, z_c), 0.86, 0.86, sides=10)
        cy(B, SLIGHT, (x0 + length, y, z_c), (x0 + length + 0.55, y, z_c), 0.62, 0.34, sides=10, caps=(False, True))

    screw(-8.4, -2.6, 1.55, 8.0)
    screw(-8.4, -4.6, 1.55, 6.8)

    # two hex nuts with washers
    for (nx, ny) in ((5.6, 3.0), (5.6, -2.8)):
        cy(B, STEEL, (nx, ny, 0.1), (nx, ny, 0.42), 2.95, 2.95, sides=14)
        cy(B, BRASS, (nx, ny, 0.42), (nx, ny, 1.85), 2.35, 2.35, sides=6)
        cy(B, PLAS, (nx, ny, 1.85), (nx, ny, 1.90), 1.32, 1.32, sides=12, caps=(False, True))
        cy(B, PLAS, (nx, ny, 0.40), (nx, ny, 0.44), 1.32, 1.32, sides=12, caps=(True, False))

    # two flat washers
    for (wx, wy) in ((-1.2, -2.6), (0.9, -4.6)):
        tube(B, SLIGHT, V(wx, wy, 0.1), V(wx, wy, 0.48), 2.2, 1.25, sides=16, uv_scale=UC)
    # small wing nut / cap nut on the right rear
    cy(B, COPPER, (1.4, 3.6, 0.1), (1.4, 3.6, 1.9), 1.1, 1.1, sides=8)
    cy(B, COPPER, (1.4, 3.6, 1.9), (1.4, 3.6, 2.5), 1.5, 0.9, sides=8)


# =============================================================================================
# 11. servo_drive
# =============================================================================================

def mesh_servo_drive(B):
    # motor section (along -X)
    cy(B, DSTEEL, (-10.4, 0, 0), (-1.9, 0, 0), 4.0, 4.0, sides=20)
    for k in range(4):
        x0 = -9.5 + k * 1.15
        cy(B, STEEL, (x0, 0, 0), (x0 + 0.55, 0, 0), 4.6, 4.6, sides=20)
    cy(B, PLASO, (-11.8, 0, 0), (-10.4, 0, 0), 3.55, 4.0, sides=20, caps=(True, False))
    # rear connector + 3 gold pins
    bx(B, PLAS, -12.7, -11.8, -1.5, 1.5, -1.1, 1.1, 0.22)
    for yy in (-0.85, 0.0, 0.85):
        cy(B, GOLD, (-13.35, yy, 0.0), (-12.7, yy, 0.0), 0.2, 0.2, sides=6, caps=(False, True))
    # gearbox housing + face plate
    bxr(B, DSTEEL, (2.6, 0, 0), (9.0, 9.2, 9.2), None, 1.1)
    bxr(B, STEEL, (7.35, 0, 0), (0.75, 8.3, 8.3), None, 0.3)
    for sy in (-1, 1):
        for sz in (-1, 1):
            cy(B, DSTEEL, (7.7, 3.35 * sy, 3.35 * sz), (8.15, 3.35 * sy, 3.35 * sz), 0.6, 0.5, sides=6, caps=(False, True))
    # ribs on gearbox sides
    bx(B, STEEL, 0.2, 5.6, -4.72, -4.5, -1.6, 1.6, 0.08)
    bx(B, STEEL, 0.2, 5.6, 4.5, 4.72, -1.6, 1.6, 0.08)
    # output shaft, servo horn (cross) + hub screw
    cy(B, SLIGHT, (7.7, 0, 0), (9.25, 0, 0), 2.25, 1.8, sides=16, caps=(False, True))
    bxr(B, PLASO, (9.4, 0, 0), (0.32, 7.8, 1.85), None, 0.12)
    bxr(B, PLASO, (9.4, 0, 0), (0.32, 1.85, 7.8), None, 0.12)
    for (hy, hz) in ((3.5, 0), (-3.5, 0), (0, 3.5), (0, -3.5)):
        cy(B, DSTEEL, (9.2, hy, hz), (9.8, hy, hz), 0.55, 0.55, sides=8, caps=(False, True))
    cy(B, SLIGHT, (9.25, 0, 0), (9.72, 0, 0), 1.35, 1.2, sides=12, caps=(False, True))
    bbolt(B, V(9.72, 0, 0), V(1, 0, 0), r=0.42, h=0.35, slot=DSTEEL)
    # mounting flanges + 4 bolts
    for sy in (-1, 1):
        bx(B, STEEL, -1.4, 5.8, sy * 4.6 if sy > 0 else -5.6, 5.6 if sy > 0 else -4.6, -0.8, 0.8, 0.25)
        for xc in (0.0, 4.4):
            bbolt(B, V(xc, sy * 5.1, 0.8), V(0, 0, 1), r=0.48, h=0.38, slot=DSTEEL)
    # top connector block + 3 pins + status LED strip
    bx(B, PLAS, 0.6, 4.4, -1.6, 1.6, 4.55, 6.25, 0.3)
    for xx in (1.4, 2.5, 3.6):
        cy(B, GOLD, (xx, 0, 6.25), (xx, 0, 7.25), 0.25, 0.22, sides=6, caps=(False, True))
    bx(B, DSTEEL, 4.9, 6.4, -0.7, 0.7, 4.55, 4.85, 0.08)
    bx(B, GORANGE, 5.05, 6.25, -0.48, 0.48, 4.8, 4.94, 0.0)


# =============================================================================================
# 12. energy_cell
# =============================================================================================

def mesh_energy_cell(B):
    Z_ = V(0, 0, 1)
    # steel end caps
    cy(B, STEEL, (0, 0, -9.5), (0, 0, -7.4), 5.15, 5.35, sides=24)
    cy(B, STEEL, (0, 0, 7.4), (0, 0, 9.5), 5.35, 5.15, sides=24)
    # glowing uranium core (visible through 4 windows)
    cy(B, GURAN, (0, 0, -7.4), (0, 0, 7.4), 4.2, sides=24, caps=(False, False))
    # dark bands top/bottom of the window section
    tube(B, DSTEEL, V(0, 0, 5.0), V(0, 0, 6.1), 4.78, 4.15, sides=24, uv_scale=UC)
    tube(B, DSTEEL, V(0, 0, -6.1), V(0, 0, -5.0), 4.78, 4.15, sides=24, uv_scale=UC)
    # 4 vertical cage ribs
    for k in range(4):
        ang = math.radians(45.0 + k * 90.0)
        rad = V(math.cos(ang), math.sin(ang), 0.0)
        tang = V(-math.sin(ang), math.cos(ang), 0.0)
        R = axes(rad, tang, Z_)
        obox(B, DSTEEL, rad * 4.62, (1.45, 1.3, 15.3), R, 0.3, uv_scale=US)
    # top: 2 copper terminals with insulators + indicator
    for sy in (-1, 1):
        cy(B, PLAS, (0, sy * 2.55, 9.3), (0, sy * 2.55, 9.8), 1.55, 1.45, sides=12, caps=(False, True))
        cy(B, COPPER, (0, sy * 2.55, 9.5), (0, sy * 2.55, 10.55), 1.05, 0.8, sides=12, caps=(False, True))
    cy(B, DSTEEL, (0, 0, 9.5), (0, 0, 9.95), 2.1, 2.0, sides=16, caps=(False, True))
    cy(B, GCYAN, (0, 0, 9.95), (0, 0, 10.12), 1.25, 1.1, sides=12, caps=(False, True))
    # bottom: 6 bolts on the rim + cooling plug
    for k in range(6):
        ang = (k + 0.5) * math.pi / 3.0
        bbolt(B, V(4.15 * math.cos(ang), 4.15 * math.sin(ang), -9.5), V(0, 0, -1), r=0.34, h=0.28, slot=DSTEEL, washer=False)
    cy(B, DSTEEL, (0, 0, -10.1), (0, 0, -9.5), 2.6, 3.0, sides=16, caps=(True, False))
    # hazard label strip on the core top band (+X side)
    bx(B, PLASO, 4.55, 4.95, -1.5, 1.5, 5.25, 5.85, 0.1)


# =============================================================================================
# 13. composite_plate
# =============================================================================================

def mesh_composite_plate(B):
    Z_ = V(0, 0, 1)
    # woven carbon body 24 x 16 x 1.4
    bx(B, CARBON, -12.0, 12.0, -8.0, 8.0, -0.7, 0.7, 0.35)
    # cobalt metallic edge frame (4 strips, slightly proud)
    bx(B, COBALT, -12.25, 12.25, -8.3, -7.35, -0.86, 0.86, 0.28)
    bx(B, COBALT, -12.25, 12.25, 7.35, 8.3, -0.86, 0.86, 0.28)
    bx(B, COBALT, -12.25, -11.3, -7.35, 7.35, -0.86, 0.86, 0.28)
    bx(B, COBALT, 11.3, 12.25, -7.35, 7.35, -0.86, 0.86, 0.28)
    # carbon reinforcement ribs + diagonal cobalt inlay
    for sy in (-1, 1):
        bxr(B, CARBON, (0.0, sy * 3.3, 0.86), (16.0, 0.95, 0.42), None, 0.14)
    bxr(B, COBALT, (0.0, 0.0, 0.74), (17.5, 0.72, 0.16), rot_z(31.0), 0.06)
    # centre composite pad + bolt + corner fasteners
    bxr(B, DSTEEL, (0.0, 0.0, 0.98), (5.2, 3.4, 0.52), None, 0.45)
    bbolt(B, V(0.0, 0.0, 1.24), Z_, r=0.85, h=0.68, slot=SLIGHT)
    for sx in (-1, 1):
        for sy in (-1, 1):
            bbolt(B, V(9.9 * sx, 5.9 * sy, 0.70), Z_, r=0.42, h=0.32, slot=SLIGHT, washer=False)
    # underside: cobalt centre oval + 4 rubber feet
    cy(B, COBALT, (0, 0, -1.12), (0, 0, -0.7), 3.2, 3.2, sides=18, caps=(True, False))
    for sx in (-1, 1):
        for sy in (-1, 1):
            cy(B, RUB, (9.6 * sx, 5.8 * sy, -1.1), (9.6 * sx, 5.8 * sy, -0.68), 0.95, 0.95, sides=10, caps=(True, False))


# =============================================================================================
# 14. philonite_core
# =============================================================================================

def mesh_philonite_core(B):
    Z_ = V(0, 0, 1)
    # central violet crystal: twisted hexagonal bipyramid (loft)
    stations = [(-7.4, 0.35, 0.0), (-5.2, 2.9, 8.0), (0.0, 3.55, 16.0), (5.2, 2.9, 24.0), (7.4, 0.35, 32.0)]
    rings = []
    for (zc, rr, ph) in stations:
        ang = np.radians(ph) + np.arange(6) * (2.0 * math.pi / 6.0)
        rings.append(np.stack([rr * np.cos(ang), rr * np.sin(ang), np.full(6, zc)], axis=1))
    loft(B, CRYS, rings, closed=True, caps=(True, True), uv_scale=UC)
    # 2 small satellite crystals inside the cage (off-axis)
    for (ax_, ay_, tilt, s) in ((3.1, 1.2, 18.0, 0.42), (-2.4, -2.2, -22.0, 0.36)):
        r2 = []
        for (zc, rr) in ((-4.8, 0.25), (-2.8, 1.35), (2.8, 1.35), (4.8, 0.25)):
            ang = np.arange(5) * (2.0 * math.pi / 5.0)
            pts = np.stack([rr * s * np.cos(ang) + ax_, rr * s * np.sin(ang) + ay_, np.full(5, zc * 1.0)], axis=1)
            Rm = rot_z(31.0 * s * 4) @ rot_y(tilt)
            r2.append(pts @ Rm.T)
        loft(B, GBLUE, r2, closed=True, caps=(True, True), uv_scale=UC)
    # top / bottom steel caps
    cy(B, DSTEEL, (0, 0, -9.3), (0, 0, -7.7), 5.0, 4.3, sides=16)
    cy(B, DSTEEL, (0, 0, 7.7), (0, 0, 9.3), 4.3, 5.0, sides=16)
    # brass trim rings
    tor(B, BRASS, (0, 0, 9.55), Z_, 3.65, 0.55, M=16, N=8)
    tor(B, BRASS, (0, 0, -9.55), Z_, 3.65, 0.55, M=16, N=8)
    # 4 kinked cage bars (2 straight segments each) at 45 deg + 135 deg...
    for k in range(4):
        ang = math.radians(45.0 + k * 90.0)
        rad = V(math.cos(ang), math.sin(ang), 0.0)
        tang = V(-math.sin(ang), math.cos(ang), 0.0)
        R = axes(rad, tang, Z_)
        p_bot = rad * 4.25 + V(0, 0, -8.4)
        p_mid = rad * 5.05 + V(0, 0, 0.0)
        p_top = rad * 4.25 + V(0, 0, 8.4)
        d1 = p_mid - p_bot
        L1 = float(np.linalg.norm(d1))
        R1 = np.stack([d1 / L1, tang, np.cross(d1 / L1, tang)], axis=1)
        bxr(B, DSTEEL, (p_bot + p_mid) * 0.5, (L1 + 0.6, 0.95, 0.95), R1, 0.22)
        d2 = p_top - p_mid
        L2 = float(np.linalg.norm(d2))
        R2 = np.stack([d2 / L2, tang, np.cross(d2 / L2, tang)], axis=1)
        bxr(B, DSTEEL, (p_mid + p_top) * 0.5, (L2 + 0.6, 0.95, 0.95), R2, 0.22)
        # gold rings clamp the cage at the kink (horizontal torus rings at z = +-3.1)
    tor(B, BRASS, (0, 0, 3.1), Z_, 4.86, 0.32, M=18, N=6)
    tor(B, BRASS, (0, 0, -3.1), Z_, 4.86, 0.32, M=18, N=6)
    # top finial + bottom rim bolts
    cy(B, BRASS, (0, 0, 9.3), (0, 0, 10.15), 1.25, 0.75, sides=12, caps=(False, True))
    sph(B, GCYAN, (0, 0, 10.35), 0.55, seg=8, rings=6)
    for k in range(4):
        ang = math.radians(45.0 + k * 90.0)
        bbolt(B, V(2.6 * math.cos(ang), 2.6 * math.sin(ang), -9.3), V(0, 0, -1), r=0.34, h=0.28, slot=STEEL, washer=False)


# =============================================================================================
# 15. gyro_stabilizer
# =============================================================================================

def mesh_gyro_stabilizer(B):
    Z_ = V(0, 0, 1)
    G = V(0.0, 0.0, 12.0)
    # base plate + feet + corner bolts
    bx(B, DSTEEL, -10.8, 10.8, -8.8, 8.8, 0.55, 3.25, 0.8)
    for sx in (-1, 1):
        for sy in (-1, 1):
            cy(B, PLAS, (7.6 * sx, 5.9 * sy, 0.0), (7.6 * sx, 5.9 * sy, 0.6), 1.45, 1.45, sides=12, caps=(False, True))
            bbolt(B, V(9.2 * sx, 5.9 * sy, 3.25), Z_, r=0.55, h=0.42, slot=STEEL)
    bx(B, SLIGHT, -5.0, 5.0, -2.6, 2.6, 3.2, 3.55, 0.12)
    bx(B, PLASO, 6.0, 8.6, -1.6, 1.6, 3.2, 3.75, 0.18)
    bx(B, GORANGE, 6.35, 8.25, -1.2, 1.2, 3.7, 3.86, 0.0)
    # support posts + pivot axles along X
    for sx in (-1, 1):
        cy(B, DSTEEL, (9.8 * sx, 0, 3.2), (9.8 * sx, 0, 11.2), 1.15, 0.95, sides=12, caps=(False, True))
        bx(B, DSTEEL, 8.9 * sx if sx > 0 else -10.7, 10.7 if sx > 0 else -8.9, -1.5, 1.5, 11.0, 12.9, 0.35)
        cy(B, SLIGHT, (10.5 * sx, 0, 12.0), (7.6 * sx, 0, 12.0), 0.72, 0.72, sides=10)
    # outer gimbal ring (tilted 18 deg about X), R=8.6
    a_out = rot_x(18.0) @ Z_
    tor(B, STEEL, G, a_out, 8.6, 0.85, M=28, N=8)
    # middle ring in XZ plane (axis Y), R=6.8 + pivot pins along X
    tor(B, COPPER, G, V(0, 1, 0), 6.8, 0.75, M=24, N=8)
    for sx in (-1, 1):
        cy(B, SLIGHT, (8.55 * sx, 0, 12.0), (6.55 * sx, 0, 12.0), 0.55, 0.55, sides=10)
    # inner ring in YZ plane (axis X), R=5.0 + pivot pins along Z
    tor(B, BRASS, G, V(1, 0, 0), 5.0, 0.66, M=22, N=8)
    for sz in (-1, 1):
        cy(B, SLIGHT, (0, 0, 12.0 + 6.72 * sz), (0, 0, 12.0 + 4.75 * sz), 0.48, 0.48, sides=10)
    # core sphere with glowing equatorial band + X axle
    sph(B, DSTEEL, tuple(G), 2.45, seg=14, rings=10)
    tor(B, GORANGE, G, Z_, 2.55, 0.40, M=18, N=6)
    cy(B, BRASS, (-5.1, 0, 12.0), (5.1, 0, 12.0), 0.36, 0.36, sides=8)
    for sx in (-1, 1):
        cy(B, DSTEEL, (5.3 * sx, 0, 12.0), (4.5 * sx, 0, 12.0), 0.75, 0.75, sides=10)


# =============================================================================================
# 16. ion_thruster
# =============================================================================================

def mesh_ion_thruster(B):
    X_ = V(1, 0, 0)
    # rear reactor housing + rear glow port + copper induction coils
    cy(B, DSTEEL, (-11.5, 0, 0), (-5.9, 0, 0), 4.95, 5.15, sides=20)
    cy(B, PLASO, (-12.4, 0, 0), (-11.5, 0, 0), 3.5, 4.95, sides=20, caps=(True, True))
    cy(B, GBLUE, (-12.62, 0, 0), (-12.4, 0, 0), 2.35, 2.35, sides=16, caps=(True, False))
    for xc in (-10.2, -8.4, -6.6):
        tor(B, COPPER, (xc, 0, 0), X_, 5.35, 0.74, M=18, N=7)
    # throat section + dark collar
    cy(B, STEEL, (-5.9, 0, 0), (-2.0, 0, 0), 4.45, 4.25, sides=20, caps=(False, False))
    tube(B, DSTEEL, V(-5.5, 0, 0), V(-4.1, 0, 0), 5.45, 4.2, sides=20, uv_scale=UC)
    # inner glow disc at the throat + glowing violet ring around the nozzle root
    cy(B, GBLUE, (-2.7, 0, 0), (-2.35, 0, 0), 2.6, 3.95, sides=16, caps=(False, True))
    tor(B, CRYS, (-0.7, 0, 0), X_, 5.45, 0.62, M=20, N=8)
    # nozzle bell: hollow outer (steel) + inner (dark) loft + exit rim
    ns = 20
    stations = []
    for k in range(6):
        t = k / 5.0
        x = -2.0 + 13.4 * t
        r_out = 4.25 + (8.6 - 4.25) * (t ** 0.82)
        stations.append((x, r_out))
    ang = np.arange(ns) * (2.0 * math.pi / ns)
    def ring_at(x, rd, sgn=1.0):
        return np.stack([np.full(ns, x), sgn * rd * np.cos(ang), rd * np.sin(ang)], axis=1)
    rings_out = [ring_at(x, rd + 0.0) for (x, rd) in stations]
    rings_in = [ring_at(x, max(rd - (0.52 + 0.18 * (k / 5.0)), 0.5)) for k, (x, rd) in enumerate(stations)]
    loft(B, SLIGHT, rings_out, closed=True, caps=(False, False), uv_scale=UC)
    loft(B, DSTEEL, rings_in, closed=True, caps=(False, False), flip=True, uv_scale=UC)
    # exit rim annulus (two rings) at x = 11.4
    xe = stations[-1][0]
    annulus(B, SLIGHT, (xe, 0, 0), X_, stations[-1][1] + 0.02, max(stations[-1][1] - 0.7, 0.5), sides=ns, uv_scale=UC)
    annulus(B, DSTEEL, (xe, 0, 0), -X_, stations[-1][1] + 0.02, max(stations[-1][1] - 0.7, 0.5), sides=ns, uv_scale=UC)
    # outer stiffening rib on the bell
    tor(B, DSTEEL, (3.4, 0, 0), X_, 5.95, 0.42, M=20, N=6)
    # mounting saddle under the reactor/throat + bolts
    bx(B, DSTEEL, -10.2, -3.2, -2.2, 2.2, -6.9, -4.2, 0.45)
    bx(B, STEEL, -10.6, -2.8, -2.8, 2.8, -7.8, -6.8, 0.3)
    for xx in (-9.6, -3.8):
        for yy in (-2.1, 2.1):
            bbolt(B, V(xx, yy, -4.2), V(0, 0, -1), r=0.42, h=0.34, slot=DSTEEL)
    # propellant feed pipes on top + manifold
    for sy in (-1, 1):
        sweep(B, COPPER, [V(-10.6, sy * 1.7, 4.4), V(-10.6, sy * 1.7, 6.25), V(-6.2, sy * 1.7, 6.25),
                          V(-4.4, sy * 1.4, 5.3), V(-4.1, sy * 1.2, 4.35)], 0.55, sides=8)
    bx(B, PLAS, -7.6, -5.8, -2.2, 2.2, 5.75, 7.0, 0.3)
    bx(B, GORANGE, -7.0, -6.4, -0.5, 0.5, 6.98, 7.1, 0.0)
    # nozzle bolts ring near exit flange (4 small)
    for k in range(4):
        a = (k + 0.5) * math.pi / 2.0
        bbolt(B, V(10.2, 7.45 * math.cos(a), 7.45 * math.sin(a)), V(1, 0, 0), r=0.42, h=0.36, slot=DSTEEL, washer=False)


# =============================================================================================

COMPONENTS = [
    ("steel_plate", mesh_steel_plate, "Stacked brushed steel plates with rivets, ribs and dark sub-plate"),
    ("gear", mesh_gear, "14-tooth steel spur gear with hub, bore and 5 lightening holes"),
    ("wire", mesh_wire, "Copper wire coiled on an orange plastic spool (5 turns + loose ends)"),
    ("circuit", mesh_circuit, "Green PCB with QFP MCU, SOIC, crystal, capacitors, gold fingers and pin header"),
    ("motor", mesh_motor, "Electric motor: finned cylinder, orange end bell, keyed shaft, terminal box, mounting foot"),
    ("metal_pipe", mesh_metal_pipe, "Hollow steel pipe section 24 cm with orange bolted flanges and centre collar"),
    ("metal_grid", mesh_metal_grid, "Square steel grating: dark frame, 14 lattice bars, fasteners, orange lift handles"),
    ("copper_coil", mesh_copper_coil, "7-turn copper winding on orange bobbin with ferrite core, leads and label"),
    ("bearing", mesh_bearing, "Ball bearing: outer/inner races, 10 chrome balls, brass cage"),
    ("fasteners", mesh_fasteners, "Fastener assortment on dark tray: 2 hex bolts, 2 screws, 2 nuts, washers, cap nut"),
    ("servo_drive", mesh_servo_drive, "Servo drive: finned motor, dark gearbox, orange cross servo horn, connectors, mounting flanges"),
    ("energy_cell", mesh_energy_cell, "Uranium energy cell: glowing cyan-green core in a ribbed steel cage with copper terminals"),
    ("composite_plate", mesh_composite_plate, "Woven carbon composite plate with cobalt frame, diagonal inlay and centre pad"),
    ("philonite_core", mesh_philonite_core, "Violet glowing crystal core in a kinked-bar cage with brass rings and steel caps"),
    ("gyro_stabilizer", mesh_gyro_stabilizer, "Three nested gimbal rings (steel/copper/brass) on posts over a dark base with glowing core"),
    ("ion_thruster", mesh_ion_thruster, "Ion thruster: copper-coiled reactor, glowing violet ring, flared hollow nozzle, feed pipes"),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {"generator": "gen_stage52_components.py", "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up); centred at origin, +Z up",
                "pivot": "bbox centre at (0,0,0)", "meshes": []}
    problems = []
    for cid, fn, desc in COMPONENTS:
        name = f"SM_Comp_{cid}"
        if args.only and args.only.lower() not in cid.lower():
            continue
        B = Builder(name)
        fn(B)
        off = center_builder(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = bounds(B)
        size = mx - mn
        slots = [s for s, *_ in arrs]
        if tris < 300 or tris > 3500:
            problems.append(f"{name}: tris {tris} outside 300..3500")
        if float(size.max()) > 25.05 or float(size.max()) < 10.0:
            problems.append(f"{name}: max dimension {size.max():.2f} outside 10..25 cm")
        if abs(float(mn[0] + mx[0])) > 0.02 or abs(float(mn[1] + mx[1])) > 0.02 or abs(float(mn[2] + mx[2])) > 0.02:
            problems.append(f"{name}: not centred at origin (min {mn} max {mx})")
        doc, stats = build_gltf(name, arrs, extras={"component_id": cid, "desc": desc, "pivot": "centred", "up_axis": "+Z"},
                                previews=S.GLTF_PREVIEW)
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = validate_gltf(path)
        if chk["errors"] or chk["tris"] != tris:
            problems.append(f"{name}: validate {chk['errors']} tris {chk['tris']} vs {tris}")
        manifest["meshes"].append({
            "asset": name, "file": f"{name}.gltf", "component_id": cid, "desc": desc,
            "family": "component", "collision": "none", "nanite_requested": bool(tris > 2000),
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(v), 2) for v in size]},
            "center_offset_before": [round(float(v), 2) for v in off],
        })
        print(f"[comp] {name:<24} tris {tris:>5}  slots {len(slots):>2}  size {size[0]:5.1f}x{size[1]:5.1f}x{size[2]:5.1f}  "
              f"min ({mn[0]:6.2f},{mn[1]:6.2f},{mn[2]:6.2f})  {slots}")
    (out_dir / "manifest_components.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[comp] {len(manifest['meshes'])} components in {time.time() - t0:.1f}s -> {out_dir}")
    if problems:
        print("[comp] PROBLEMS:")
        for p in problems:
            print("   -", p)
        raise SystemExit(1)
    print("[comp] all component checks OK")


if __name__ == "__main__":
    main()
