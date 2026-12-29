#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.4 (Agent ASSETS) - Pilot Seat block mesh generator (glTF 2.0, CC0, deterministic).

Builds SM_Con_pilot_seat: a pilot / control chair for mobile bases (rovers, tracked / walker / spider-leg
vehicles), authored in the same 1 m construction cell as SM_Con_base_panel / SM_Con_assembler_advanced:
    centimetres, +X forward (the pilot faces +X), +Y right, +Z up, pivot (0,0,0) = cell min corner.
    All geometry stays inside the 0..100 cm cell and stands on z = 0.

Design (industrial ExoWorld "minimal dark glass / orange" look):
  * heavy dark steel base plate 80x80x6 with 4 anchor bolts, deck plate, copper conduit + junction box
  * swivel pedestal: bolted flange, ribbed rubber boot, orange accent ring, telescoping column, tilt housing,
    side pivot plates and a recline lever with orange knob
  * padded bucket seat: charcoal rubber/leather cushions (centre pad, side bolsters, front roll, orange piping),
    reclined backrest (-12 deg) with bolsters, headrest on posts with orange stripe, hard back shell with
    diagonal orange caution stripes and upper/lower ribs, steel mounting brackets
  * 4-point harness: shoulder straps over the backrest, lap straps, light metal buckle with orange release
  * armrests on steel brackets (both sides): rubber pads with orange piping, a tilted joystick with ribbed
    gaiter + buttons on each armrest, a button cluster on the left armrest, and an angled emissive display
    (cyan screen + orange graph bars) on the right armrest
  * sloped keypad console on the front of the seat base (2x4 keys, orange LED bar, status strip)
  * floor-mounted footrest in front (two legs, steel plate, rubber pad with ribs, orange lip)

Material slots are the Stage 5 construction slot names and map 1:1 to existing /Game/Construction/Materials/MI_Con_*
(MetalDark, MetalLight, MetalOrange, DeviceMetal, Rubber, LED_Cyan, LED_Orange, LED_Green, Copper) -> no new material.

Usage: python Scripts/stage54/gen_pilot_seat.py [--out DIR]
Writes SourceArt/Stage54/SM_Con_pilot_seat.gltf + manifest_pilot_seat.json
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
for p in (SCRIPT_DIR, ROOT / "Scripts" / "stage52"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))
from s52_common import *  # noqa: F401,F403,E402
import s52_common as S  # noqa: E402

DEFAULT_OUT = ROOT / "SourceArt" / "Stage54"
ASSET = "SM_Con_pilot_seat"

# existing construction material slots (glTF material name -> MI_Con_* via SLOT_TO_MI below)
METAL, MDARK, MLIGHT, MORANGE = "MetalPanel", "MetalDark", "MetalLight", "MetalOrange"
DEVICE, RUBBER, COPPER = "DeviceMetal", "Rubber", "Copper"
LED_G, LED_O, LED_C = "LED_Green", "LED_Orange", "LED_Cyan"

Z3 = V(0.0, 0.0, 1.0)
E3 = np.eye(3)

# backrest local frame: pivot (40, y, 34.5), reclined -12 deg about Y (top tilts toward -X)
BACK_PIVOT_X, BACK_PIVOT_Z, BACK_RECLINE = 40.0, 34.5, -12.0
R_BACK = S.rot_y(BACK_RECLINE)


def bp(xl: float, y: float, zl: float) -> np.ndarray:
    """Backrest-local (xl, absolute y, zl) -> world cm."""
    w = R_BACK @ V(xl, 0.0, zl)
    return V(BACK_PIVOT_X + w[0], y, BACK_PIVOT_Z + w[2])


def bx(B, slot, x0, x1, y0, y1, z0, z1, bevel=0.8, us=1.0):
    abox(B, slot, x0, x1, y0, y1, z0, z1, bevel, uv_scale=us)


def ob(B, slot, center, size, R=None, bevel=0.8, us=1.0):
    obox(B, slot, np.asarray(center, float), np.asarray(size, float), E3 if R is None else R, bevel, uv_scale=us)


def cy(B, slot, p0, p1, r0, r1=None, sides=14, caps=(True, True), phase=0.0):
    cyl(B, slot, np.asarray(p0, float), np.asarray(p1, float), r0, r1, sides=sides, caps=caps, phase=phase, uv_scale=1.0)


def tor(B, slot, center, axis, R, r, M=16, N=7, caps=False):
    torus(B, slot, center, axis, R, r, seg_major=M, seg_minor=N, uv_scale=1.0, end_caps=caps)


def sph(B, slot, center, r, seg=10, rings=6):
    sphere(B, slot, center, r, seg=seg, rings=rings, axis=(0.0, 0.0, 1.0), uv_scale=1.0)


def bolted(B, pos, axis, r=0.95, h=0.85, slot=MDARK, washer=True):
    bolt(B, np.asarray(pos, float), axis, r=r, h=h, slot=slot, washer=washer)


# =============================================================================================
# 1. base plate + deck + anchor bolts + copper conduit
# =============================================================================================

def build_base(B):
    # heavy dark steel base plate 80 x 80 x 6, flush with the floor (z = 0)
    bx(B, MDARK, 10.0, 90.0, 10.0, 90.0, 0.0, 6.0, 1.2)
    # raised deck plate under the pedestal (orange edge trim strip on the front)
    bx(B, DEVICE, 18.0, 69.0, 20.0, 80.0, 6.0, 7.5, 0.55)
    bx(B, MORANGE, 68.6, 69.8, 21.0, 79.0, 6.25, 7.35, 0.0)
    # 4 heavy anchor bolts in the base plate corners
    for sx in (15.0, 85.0):
        for sy in (15.0, 85.0):
            bolted(B, V(sx, sy, 6.0), Z3, r=1.55, h=1.45, slot=MLIGHT)
    # copper conduit from the pedestal flange to a small junction box at the rear (-X)
    sweep_tube(B, COPPER, [V(33.0, 43.0, 9.0), V(27.5, 43.0, 9.0), V(24.0, 43.0, 10.4), V(24.0, 43.0, 12.2)], 0.95,
               sides=8, caps=(False, True), uv_scale=1.0)
    bx(B, DEVICE, 19.5, 25.5, 39.5, 47.0, 6.0, 13.0, 0.6)
    bx(B, MDARK, 19.9, 20.6, 40.4, 46.1, 7.2, 11.8, 0.25)
    cy(B, LED_G, V(19.85, 43.25, 10.6), V(20.1, 43.25, 10.6), 1.0, 1.0, sides=8, caps=(False, True))


# =============================================================================================
# 2. swivel pedestal
# =============================================================================================

def build_pedestal(B):
    cx, cyy = 50.0, 50.0
    # bolted base flange
    cy(B, MDARK, (cx, cyy, 7.3), (cx, cyy, 9.8), 17.6, 15.8, sides=24)
    for k in range(6):
        a = (k + 0.5) * math.pi / 3.0
        bolted(B, V(cx + 13.6 * math.cos(a), cyy + 13.6 * math.sin(a), 9.8), Z3, r=0.95, h=0.85, slot=MLIGHT, washer=False)
    # ribbed rubber boot (core + 3 rings)
    cy(B, RUBBER, (cx, cyy, 9.6), (cx, cyy, 17.4), 8.8, 8.4, sides=18, caps=(False, False))
    for zc, rr in ((11.4, 10.3), (13.7, 10.0), (16.0, 9.7)):
        tor(B, RUBBER, (cx, cyy, zc), Z3, rr, 1.45, M=16, N=7)
    # orange accent ring
    tube(B, MORANGE, V(cx, cyy, 17.6), V(cx, cyy, 20.3), 10.9, 8.2, sides=16, uv_scale=1.0)
    # telescoping column: gunmetal outer tube + light inner piston + dark collar
    cy(B, DEVICE, (cx, cyy, 15.8), (cx, cyy, 25.2), 7.8, 7.8, sides=16, caps=(False, False))
    tube(B, MDARK, V(cx, cyy, 22.6), V(cx, cyy, 25.3), 9.3, 7.8, sides=16, uv_scale=1.0)
    cy(B, MLIGHT, (cx, cyy, 25.0), (cx, cyy, 29.2), 5.6, 5.6, sides=14, caps=(False, False))
    # tilt / swivel housing under the seat pan
    ob(B, MDARK, (52.0, 50.0, 27.4), (22.0, 20.0, 4.4), bevel=1.2)
    ob(B, DEVICE, (48.0, 38.6, 29.8), (12.0, 2.8, 6.0), bevel=0.7)
    ob(B, DEVICE, (48.0, 61.4, 29.8), (12.0, 2.8, 6.0), bevel=0.7)
    # recline lever on +Y with orange knob
    cy(B, MLIGHT, (50.0, 58.5, 27.6), (50.0, 68.4, 28.6), 0.95, 0.95, sides=10)
    sph(B, MORANGE, (50.0, 69.2, 28.75), 2.0, seg=10, rings=6)
    # seat pan frame
    ob(B, MDARK, (56.0, 50.0, 30.4), (35.0, 29.0, 2.6), bevel=0.8)


# =============================================================================================
# 3. bucket seat cushions + piping
# =============================================================================================

def build_seat(B):
    # centre pad, side bolsters, rounded front roll
    ob(B, RUBBER, (56.0, 50.0, 34.6), (32.0, 22.0, 6.4), bevel=2.2)
    ob(B, RUBBER, (55.2, 40.2, 36.2), (30.5, 7.6, 9.8), bevel=2.0)
    ob(B, RUBBER, (55.2, 59.8, 36.2), (30.5, 7.6, 9.8), bevel=2.0)
    cy(B, RUBBER, (71.2, 42.6, 35.0), (71.2, 57.4, 35.0), 3.0, 3.0, sides=12)
    # subtle orange piping: centre seam + inner bolster edges
    ob(B, MORANGE, (56.0, 50.0, 37.9), (26.0, 1.1, 0.45), bevel=0.0)
    ob(B, MORANGE, (55.0, 44.3, 41.05), (27.0, 0.8, 0.45), bevel=0.0)
    ob(B, MORANGE, (55.0, 55.7, 41.05), (27.0, 0.8, 0.45), bevel=0.0)


# =============================================================================================
# 4. backrest (reclined -12 deg), headrest, rear shell with caution stripes
# =============================================================================================

def build_backrest(B):
    R = R_BACK
    # hard back shell 48 wide, 52 tall (local z 2..54)
    ob(B, MDARK, bp(-2.4, 50.0, 28.0), (4.8, 48.0, 52.0), R, bevel=1.6)
    # cushions
    ob(B, RUBBER, bp(1.6, 50.0, 29.0), (4.8, 36.0, 42.0), R, bevel=2.2)
    ob(B, RUBBER, bp(3.0, 32.5, 28.5), (6.4, 8.6, 41.0), R, bevel=2.2)
    ob(B, RUBBER, bp(3.0, 67.5, 28.5), (6.4, 8.6, 41.0), R, bevel=2.2)
    # orange piping on the back cushion (inner bolster edges + top edge)
    ob(B, MORANGE, bp(6.05, 37.1, 28.5), (0.5, 0.9, 36.0), R, bevel=0.0)
    ob(B, MORANGE, bp(6.05, 62.9, 28.5), (0.5, 0.9, 36.0), R, bevel=0.0)
    ob(B, MORANGE, bp(4.05, 50.0, 49.4), (0.45, 25.0, 0.8), R, bevel=0.0)
    # headrest on two steel posts + orange stripe
    for y in (42.0, 58.0):
        cy(B, MLIGHT, bp(0.2, y, 51.0), bp(0.2, y, 56.0), 0.95, 0.95, sides=10, caps=(False, True))
    ob(B, RUBBER, bp(1.4, 50.0, 59.6), (5.6, 25.0, 10.6), R, bevel=1.9)
    ob(B, MORANGE, bp(4.25, 50.0, 60.4), (0.5, 15.0, 2.4), R, bevel=0.0)
    # hard shell rear details: upper / lower reinforcement ribs
    ob(B, DEVICE, bp(-5.15, 50.0, 49.2), (1.0, 42.0, 3.0), R, bevel=0.45)
    ob(B, DEVICE, bp(-5.15, 50.0, 7.6), (1.0, 42.0, 3.0), R, bevel=0.45)
    for y in (31.0, 69.0):
        bolted(B, bp(-5.65, y, 49.2), R @ V(-1, 0, 0), r=0.8, h=0.65, slot=MLIGHT, washer=False)
        bolted(B, bp(-5.65, y, 7.6), R @ V(-1, 0, 0), r=0.8, h=0.65, slot=MLIGHT, washer=False)
    # diagonal orange caution stripes on the rear shell
    R_stripe = R @ S.rot_x(38.0)
    for yk in (32.5, 41.25, 50.0, 58.75, 67.5):
        ob(B, MORANGE, bp(-4.95, yk, 29.0), (0.72, 3.6, 33.0), R_stripe, bevel=0.0)
    # steel mounting brackets from the seat pan into the back shell + cross tube
    for y in (40.5, 59.5):
        ob(B, DEVICE, bp(5.6, y, 5.2), (11.5, 6.2, 9.4), R, bevel=0.9)
        bolted(B, bp(11.35, y, 5.2), R @ V(1, 0, 0), r=0.85, h=0.7, slot=MLIGHT)
    cy(B, MLIGHT, bp(3.6, 42.0, 2.2), bp(3.6, 58.0, 2.2), 1.5, 1.5, sides=10)


# =============================================================================================
# 5. 4-point harness
# =============================================================================================

def build_harness(B):
    R = R_BACK
    for y in (44.5, 55.5):
        # front strap down the back cushion (local z 21.5..46.5)
        ob(B, RUBBER, bp(4.4, y, 34.0), (0.9, 4.8, 25.0), R, bevel=0.25)
        # over the shell top + down the rear shell (visible from behind)
        ob(B, RUBBER, bp(-4.1, y, 54.45), (3.6, 4.8, 1.0), R, bevel=0.25)
        ob(B, RUBBER, bp(-5.74, y, 47.0), (0.92, 4.8, 14.6), R, bevel=0.25)
        # latch plate joining front strap to the cushion top strap
        ob(B, MLIGHT, bp(4.55, y, 22.0), (0.9, 5.4, 2.8), R, bevel=0.3)
        # lap strap on the seat cushion
        ob(B, RUBBER, (53.4, y, 38.0), (11.4, 4.8, 0.9), bevel=0.25)
        # diagonal piece into the centre buckle
        beam(B, RUBBER, V(58.4, y, 38.35), V(61.4, 50.0, 39.35), 4.8, 0.9, 0.25, up=(0, 0, 1))
        # side latch tongue
        ob(B, MLIGHT, (60.0, y, 38.85), (3.4, 3.6, 0.8), bevel=0.25)
    # centre buckle + orange release button
    ob(B, MLIGHT, (61.9, 50.0, 39.75), (5.8, 7.8, 1.5), bevel=0.45)
    ob(B, MORANGE, (61.9, 50.0, 40.72), (2.6, 3.4, 0.75), bevel=0.18)
    ob(B, MDARK, (61.9, 50.0, 39.0), (4.4, 6.0, 1.0), bevel=0.3)


# =============================================================================================
# 6. armrests, joysticks, button cluster, angled display
# =============================================================================================

def build_armrest(B, sgn: int):
    """sgn = +1 -> pilot's right armrest (+Y, y 68..82); -1 -> left armrest (-Y, y 18..32)."""
    yc = 50.0 + sgn * 25.0
    # rubber pad + orange outer piping
    ob(B, RUBBER, (53.0, yc, 59.4), (30.0, 14.0, 4.2), bevel=1.9)
    ob(B, MORANGE, (53.0, yc + sgn * 6.2, 61.65), (27.0, 1.0, 0.45), bevel=0.0)
    # steel cradle plate + upright bracket + orange marker on the upright
    ob(B, DEVICE, (53.0, yc - sgn * 2.0, 56.2), (26.0, 12.0, 2.4), bevel=0.8)
    ob(B, DEVICE, (49.5, yc - sgn * 8.4, 42.6), (8.0, 4.2, 25.2), bevel=0.9)
    ob(B, MORANGE, (49.5, yc - sgn * 8.4, 31.2), (8.4, 4.5, 1.6), bevel=0.25)   # orange collar where the bracket meets the seat pan
    bolted(B, V(49.5, yc - sgn * 2.0, 57.4), Z3, r=0.7, h=0.55, slot=MLIGHT)


def joystick(B, base, R, length=9.0, s=1.0, top_slot=LED_O, btn_slot=MORANGE):
    base = np.asarray(base, float)
    d = R @ Z3
    # ribbed rubber gaiter (2 rings)
    tor(B, RUBBER, base + Z3 * 0.75, Z3, 2.75 * s, 0.62 * s, M=12, N=6)
    tor(B, RUBBER, base + Z3 * 1.75, Z3, 2.15 * s, 0.58 * s, M=12, N=6)
    # shaft
    cy(B, MLIGHT, base + d * 1.4, base + d * (length + 0.5), 0.95 * s, 0.95 * s, sides=10, caps=(False, False))
    # grip + top cap + top button + front trigger
    ob(B, RUBBER, base + d * (length + 3.0 * s), (3.2 * s, 3.4 * s, 6.8 * s), R, bevel=1.15)
    ob(B, MDARK, base + d * (length + 6.55 * s), (2.6 * s, 2.8 * s, 0.9 * s), R, bevel=0.3)
    ob(B, top_slot, base + d * (length + 7.15 * s), (1.3 * s, 1.4 * s, 0.45 * s), R, bevel=0.1)
    ob(B, btn_slot, base + d * (length + 3.2 * s) + R @ V(1.72 * s, 0.0, 0.5 * s), (0.7 * s, 1.8 * s, 2.6 * s), R, bevel=0.2)


def build_display(B):
    """Angled small display on the right armrest, facing the pilot (-X) and up."""
    yc = 77.5
    # housing on the pad + neck
    ob(B, MDARK, (56.5, yc, 63.4), (11.0, 11.0, 3.2), bevel=0.9)
    ob(B, DEVICE, (56.5, yc, 66.7), (4.2, 5.2, 4.4), bevel=0.5)
    # screen frame: normal n = (-0.8, 0, 0.6) (toward pilot & up), up-slope e_s = (0.6, 0, 0.8)
    e_s = V(0.6, 0.0, 0.8)
    nrm = V(-0.8, 0.0, 0.6)
    R_SCR = S.axes(e_s, V(0.0, 1.0, 0.0), nrm)
    C = V(55.6, yc, 70.2)
    ob(B, MDARK, C + nrm * 0.2, (12.6, 11.8, 1.5), R_SCR, bevel=0.45)
    # cyan screen (emissive) recessed slightly inside the bezel
    ob(B, LED_C, C + nrm * 0.75, (10.2, 9.4, 0.45), R_SCR, bevel=0.1)
    # orange graph bars + header + green status line on the screen (thin emissive inlays)
    for k, (y_off, h_) in enumerate(((-2.6, 5.6), (0.0, 3.4), (2.6, 4.6))):
        ob(B, LED_O, C + e_s * (-4.1 + h_ * 0.5) + V(0, y_off, 0) + nrm * 0.99, (h_, 1.8, 0.2), R_SCR, bevel=0.0)
    ob(B, LED_O, C + e_s * 4.2 + nrm * 0.99, (0.7, 8.2, 0.2), R_SCR, bevel=0.0)
    ob(B, LED_G, C + e_s * (-4.55) + V(0, 0.0, 0) + nrm * 0.99, (0.45, 8.2, 0.2), R_SCR, bevel=0.0)


def build_controls(B):
    # armrests
    build_armrest(B, +1)
    build_armrest(B, -1)
    # right (+Y) joystick: tilted forward and slightly inward
    R_right = S.rot_y(20.0) @ S.rot_x(6.0)
    joystick(B, V(43.5, 75.5, 61.5), R_right, length=9.0, s=1.0, top_slot=LED_O, btn_slot=MORANGE)
    # left (-Y) joystick (throttle): tilted forward and inward, slightly longer
    R_left = S.rot_y(24.0) @ S.rot_x(-10.0)
    joystick(B, V(43.5, 24.5, 61.5), R_left, length=9.6, s=0.95, top_slot=LED_C, btn_slot=MORANGE)
    # left armrest button / switch cluster
    ob(B, DEVICE, (57.0, 25.0, 61.75), (11.0, 9.0, 0.6), bevel=0.25)
    for k, (slot, xc) in enumerate(((LED_G, 53.6), (LED_O, 57.0), (MLIGHT, 60.4))):
        cy(B, slot, (xc, 25.0, 62.0), (xc, 25.0, 62.9), 1.25, 1.15, sides=8, caps=(False, True))
    ob(B, MORANGE, (57.0, 28.0, 62.2), (9.0, 0.8, 0.35), bevel=0.0)
    # right armrest angled display
    build_display(B)


# =============================================================================================
# 7. keypad console on the front of the seat base
# =============================================================================================

def build_console(B):
    # wedge body sitting on the base plate (prism in XZ, y 38..62)
    prism_xz(B, MDARK, [(68.0, 6.0), (86.0, 6.0), (86.0, 13.0), (76.0, 20.5), (68.0, 20.5)], 38.0, 62.0, uv_scale=1.0)
    # slanted face frame: e_s (up-slope) = (-0.8, 0, 0.6), normal n_c = (0.6, 0, 0.8)
    e_s = V(-0.8, 0.0, 0.6)
    n_c = V(0.6, 0.0, 0.8)
    R_c = S.axes(e_s, V(0.0, -1.0, 0.0), n_c)
    M = V(81.0, 50.0, 16.75)
    # bezel
    ob(B, DEVICE, M + n_c * 0.35, (11.4, 20.6, 0.7), R_c, bevel=0.35)
    # 2 x 4 keypad
    for r_i, es_off in enumerate((-3.05, 0.0)):
        for c_i, y in enumerate((43.3, 47.2, 51.1, 55.0)):
            if r_i == 0 and c_i == 3:
                slot = MORANGE
            elif r_i == 1 and c_i == 0:
                slot = LED_G
            else:
                slot = MLIGHT
            ob(B, slot, M + e_s * es_off + V(0.0, 50.0 - y, 0.0) + n_c * 0.92, (2.45, 3.0, 0.6), R_c, bevel=0.18)
    # orange LED status bar along the upper edge of the keypad
    ob(B, LED_O, M + e_s * 4.55 + n_c * 0.85, (0.75, 17.0, 0.4), R_c, bevel=0.0)
    # front face plate of the wedge: orange plate + status strip + 2 bolts
    ob(B, MORANGE, (86.35, 50.0, 9.5), (0.7, 16.5, 4.2), bevel=0.25)
    ob(B, LED_G, (86.74, 50.0, 10.3), (0.25, 6.5, 0.9), bevel=0.0)
    for y in (43.2, 56.8):
        bolted(B, V(86.7, y, 9.5), V(1, 0, 0), r=0.7, h=0.55, slot=MLIGHT)
    # side hinge blocks


# =============================================================================================
# 8. floor-mounted footrest
# =============================================================================================

def build_footrest(B):
    # two legs standing on the floor (z = 0)
    for y in (37.5, 62.5):
        ob(B, MDARK, (86.6, y, 3.1), (4.6, 5.2, 6.2), bevel=0.6)
    # plate, rubber pad, traction ribs, orange front lip
    ob(B, MDARK, (91.0, 50.0, 8.4), (12.4, 32.0, 2.2), bevel=0.7)
    ob(B, RUBBER, (91.0, 50.0, 9.9), (10.8, 28.6, 1.2), bevel=0.4)
    for xc in (87.2, 89.1, 91.0, 92.9, 94.8):
        ob(B, MLIGHT, (xc, 50.0, 10.78), (0.9, 26.0, 0.55), bevel=0.0)
    ob(B, MORANGE, (96.9, 50.0, 8.9), (0.7, 31.0, 1.9), bevel=0.25)
    for y in (36.5, 63.5):
        bolted(B, V(86.2, y, 9.5), Z3, r=0.7, h=0.5, slot=MLIGHT, washer=False)
    # small heel kick plate between the legs at the back
    ob(B, DEVICE, (84.9, 50.0, 6.6), (0.9, 20.0, 1.4), bevel=0.25)


# =============================================================================================

def build():
    B = Builder(ASSET)
    build_base(B)
    build_pedestal(B)
    build_seat(B)
    build_backrest(B)
    build_harness(B)
    build_controls(B)
    build_console(B)
    build_footrest(B)
    return B


PALETTE = [MDARK, MLIGHT, MORANGE, DEVICE, RUBBER, LED_C, LED_O, LED_G, COPPER]


def validate(B, problems):
    mn, mx = bounds(B)
    tris = B.tri_count()
    if mn[0] < -0.02 or mn[1] < -0.02 or mn[2] < -0.02:
        problems.append(f"geometry below cell min: {mn}")
    if mx[0] > 100.02 or mx[1] > 100.02 or mx[2] > 100.02:
        problems.append(f"geometry exceeds 100 cm cell: {mx}")
    if mn[2] > 0.1:
        problems.append(f"seat does not stand on z=0 (min z {mn[2]:.2f})")
    if not (3000 <= tris <= 6500):
        problems.append(f"tris {tris} outside 3000..6500")
    slots = [s for s, *_ in B.arrays()]
    for s in slots:
        if s not in PALETTE:
            problems.append(f"slot {s} not in existing MI_Con_* palette")
    for s in PALETTE:
        if s not in slots:
            problems.append(f"palette slot {s} unused")
    # footprint / orientation checks: base plate 80x80 on the floor, front footrest near +X, backrest toward -X
    P = np.concatenate([np.concatenate(d["P"]) for d in B.data.values() if d["P"]])
    checks = {
        "front_plus_x": True,
        "base_plate_cm": {"x": [10.0, 90.0], "y": [10.0, 90.0], "z": [0.0, 6.0]},
        "z_max_cm": round(float(mx[2]), 2),
        "height_cm": round(float(mx[2] - mn[2]), 2),
        "footprint_cm": [round(float(mx[0] - mn[0]), 2), round(float(mx[1] - mn[1]), 2)],
    }
    if mx[2] < 92.0 or mx[2] > 100.0:
        problems.append(f"total height {mx[2]:.2f} outside 92..100 cm")
    if mx[0] < 95.0:
        problems.append(f"footrest does not reach the front of the cell (max x {mx[0]:.2f})")
    if mx[1] - mn[1] < 78.0:
        problems.append(f"footprint too narrow: y span {mx[1] - mn[1]:.2f}")
    return checks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    B = build()
    arrs = B.arrays()
    tris = B.tri_count()
    mn, mx = bounds(B)
    size = mx - mn
    slots = [s for s, *_ in arrs]
    stats = S.digest_slots(B)
    problems = []
    checks = validate(B, problems)
    want_nanite = bool(tris > 2000)
    desc = ("Pilot seat 1x1x1 m console chair facing +X: bolted dark steel base plate 80x80x6 with 4 anchor bolts, "
            "swivel pedestal (flange, ribbed rubber boot, orange ring, telescoping column, recline lever), padded bucket seat "
            "with orange piping, reclined backrest + headrest with orange stripe, hard rear shell with diagonal caution stripes, "
            "4-point harness with buckle, armrests with joysticks, right-armrest angled cyan/orange display, left button cluster, "
            "sloped keypad console on the front of the base, floor-mounted ribbed footrest")
    doc, gstats = S.build_gltf(ASSET, arrs, extras={"family": "pilot_seat", "cell_cm": [100, 100, 100], "desc": desc},
                               previews=S.GLTF_PREVIEW, emissives={})
    path = out_dir / f"{ASSET}.gltf"
    path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
    chk = S.validate_gltf(path)
    if chk["errors"] or chk["tris"] != tris:
        problems.append(f"gltf validation: {chk['errors']} tris {chk['tris']} vs {tris}")
    manifest = {
        "generator": "gen_pilot_seat.py",
        "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up); pivot (0,0,0) = cell min corner",
        "meshes": [{
            "asset": ASSET, "file": f"{ASSET}.gltf", "family": "pilot_seat", "desc": desc,
            "cell_cm": [100, 100, 100], "collision": "box", "nanite_requested": want_nanite,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(v), 2) for v in size]},
            "checks": checks,
        }],
    }
    (out_dir / "manifest_pilot_seat.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[seat] {ASSET}: tris {tris}  slots {len(slots)}  bounds ({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f})  "
          f"size {size[0]:.1f}x{size[1]:.1f}x{size[2]:.1f}  nanite={want_nanite}")
    print(f"[seat] tris by slot: {stats}")
    print(f"[seat] gltf: {path} ({path.stat().st_size} bytes)  in {time.time() - t0:.2f}s")
    if problems:
        print("[seat] PROBLEMS:")
        for p in problems:
            print("   -", p)
        raise SystemExit(1)
    print("[seat] validation OK")


if __name__ == "__main__":
    main()
