#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent ASSETS) - new construction block meshes (glTF 2.0, CC0, deterministic).

Writes 10 meshes + manifest_blocks.json to SourceArt/Stage52/Generated/Blocks:
    SM_Con_iron_sheathing       1x1x1 m cell, min corner at origin (cell family, scaled by CellCm/100)
    SM_Con_iron_frame           1x1x1 m cell, 12 I-beams + corner castings + gussets (walk-through)
    SM_Con_pipe_corner          +X <-> +Y elbow (cell coords, pivot = cell min corner (0,0,0))
    SM_Con_pipe_t               -X, +X, +Y tee
    SM_Con_pipe_x               +-X, +-Y cross
    SM_Con_pipe_corner_t        +X, +Y, +Z 3-way corner with spherical junction
    SM_Con_wind_turbine         1x1x2 m, min corner at origin, hub mount at exactly (85,50,185) facing +X
    SM_Con_wind_turbine_rotor   pivot = hub centre (0,0,0), 3 blades radius 46 cm in YZ plane, axis +X
    SM_Con_assembler_advanced   2x1x1 m, min corner at origin, ports -X input / +X output
    SM_Con_base_panel           1x1x1 m console, slanted +X screen, keyboard, antenna

Material slots are the Stage 5 construction slot names (MetalPanel, MetalOrange, MetalDark, MetalLight,
Copper, DeviceMetal, Rubber, LED_*) -> existing /Game/Construction/Materials/MI_Con_*, plus the new
"Concrete" slot -> MI_Con_Concrete (new asset).

Usage: python Scripts/stage52/gen_stage52_blocks.py [--out DIR] [--only NAME]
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
import gen_construction_assets as gca  # noqa: E402

DEFAULT_OUT = S.ROOT / "SourceArt" / "Stage52" / "Generated" / "Blocks"

METAL, MORANGE, MDARK, MLIGHT = "MetalPanel", "MetalOrange", "MetalDark", "MetalLight"
COPPER, DEVICE, RUBBER = "Copper", "DeviceMetal", "Rubber"
LED_G, LED_O, LED_C, LED_R = "LED_Green", "LED_Orange", "LED_Cyan", "LED_Red"
CONC = "Concrete"
Z_ = V(0.0, 0.0, 1.0)


# =============================================================================================
# shared block helpers
# =============================================================================================

def joint(B, center, r, half_w, sides=16, slot=MDARK, cap_slot=MLIGHT):
    """Hinge-like cylinder joint along Y with light end caps (same style as SM_Con_assembler)."""
    cx, cy, cz = center
    cyl(B, slot, V(cx, cy - half_w, cz), V(cx, cy + half_w, cz), r, r, sides=sides, caps=(True, True))
    cyl(B, cap_slot, V(cx, cy - half_w - 1.0, cz), V(cx, cy - half_w, cz), r * 0.55, r * 0.55, sides=10, caps=(False, True))
    cyl(B, cap_slot, V(cx, cy + half_w, cz), V(cx, cy + half_w + 1.0, cz), r * 0.55, r * 0.55, sides=10, caps=(False, True))


def bolt_ring_x(B, x_plane, cy_, cz_, radius, n, axis, r=1.1, h=1.25, slot=MDARK, phase=0.5):
    ax = np.asarray(axis, float)
    ax = ax / np.linalg.norm(ax)
    ref = Z_ if abs(ax[2]) < 0.9 else V(1, 0, 0)
    u = np.cross(ax, ref)
    u /= np.linalg.norm(u)
    v = np.cross(ax, u)
    for k in range(n):
        ang = (k + phase) * math.pi / (n / 2.0)
        pos = V(x_plane, cy_, cz_) + radius * (math.cos(ang) * u + math.sin(ang) * v)
        bolt(B, pos, ax, r=r, h=h, slot=slot)


# =============================================================================================
# 1. SM_Con_iron_sheathing
# =============================================================================================

def _face_d(axis, sign, uv, B, slot, u0, u1, v0, v1, d0, d1, bevel):
    """Box on a cube face given in face-local (u, v) and inward depth (0 = cell boundary)."""
    def C(d):
        return 100.0 - d if sign > 0 else d
    w0, w1 = sorted((C(d0), C(d1)))
    lo = [0.0, 0.0, 0.0]
    hi = [0.0, 0.0, 0.0]
    ua, va = uv
    lo[axis], hi[axis] = w0, w1
    lo[ua], hi[ua] = sorted((u0, u1))
    lo[va], hi[va] = sorted((v0, v1))
    abox(B, slot, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], bevel)


def _face_pt(axis, sign, uv, uc, vc, depth):
    p = np.zeros(3)
    p[axis] = (100.0 - depth) if sign > 0 else depth
    p[uv[0]] = uc
    p[uv[1]] = vc
    return p


def mesh_iron_sheathing(B):
    # dark inner core (seen through seams between plates)
    abox(B, MDARK, 2.0, 98.0, 2.0, 98.0, 2.0, 98.0, 0.0)
    # 12 iron edge straps (6.8 cm square section, flush with the cell boundary)
    e = 6.8
    for (a, b) in ((0.0, 0.0), (100.0 - e, 0.0), (0.0, 100.0 - e), (100.0 - e, 100.0 - e)):
        abox(B, MDARK, 0.0, 100.0, a, a + e, b, b + e, 1.0)   # along X
        abox(B, MDARK, a, a + e, 0.0, 100.0, b, b + e, 1.0)   # along Y
        abox(B, MDARK, a, a + e, b, b + e, 0.0, 100.0, 1.0)   # along Z
    # faces: 2x2 recessed riveted steel plates + proud cross straps + rivets
    for axis in range(3):
        uv = ((axis + 1) % 3, (axis + 2) % 3)
        for sign in (1, -1):
            nrm = np.zeros(3)
            nrm[axis] = float(sign)
            # plates (recessed 1.1 cm, 2.0 cm thick, 0.8 cm seams)
            for (u0, u1) in ((7.8, 47.6), (52.4, 92.2)):
                for (v0, v1) in ((7.8, 47.6), (52.4, 92.2)):
                    _face_d(axis, sign, uv, B, METAL, u0, u1, v0, v1, 1.1, 3.1, 0.75)
                    # 4 rivets per plate
                    for (uc, vc) in ((u0 + 3.3, v0 + 3.3), (u1 - 3.3, v0 + 3.3), (u0 + 3.3, v1 - 3.3), (u1 - 3.3, v1 - 3.3)):
                        p = _face_pt(axis, sign, uv, uc, vc, 1.1)
                        cyl(B, MDARK, p, p + nrm * 0.50, 0.64, 0.42, sides=6, caps=(False, True), phase=0.25)
            # proud cross straps (4 cm wide, outer face 0.5 cm below cell boundary)
            _face_d(axis, sign, uv, B, MDARK, 48.0, 52.0, 6.8, 93.2, 0.5, 1.95, 0.55)
            _face_d(axis, sign, uv, B, MDARK, 6.8, 93.2, 48.0, 52.0, 0.5, 1.95, 0.55)
            # strap end bolts
            for (uc, vc) in ((50.0, 9.6), (50.0, 90.4), (9.6, 50.0), (90.4, 50.0)):
                p = _face_pt(axis, sign, uv, uc, vc, 0.5)
                cyl(B, MLIGHT, p, p + nrm * 0.42, 0.85, 0.62, sides=6, caps=(False, True), phase=0.25)


# =============================================================================================
# 2. SM_Con_iron_frame
# =============================================================================================

def _ibeam_x(B, slot, x0, x1, yc, zc, d=9.0, w=9.0, tf=1.7, tw=1.8):
    abox(B, slot, x0, x1, yc - w / 2, yc + w / 2, zc + d / 2 - tf, zc + d / 2, 0.5)
    abox(B, slot, x0, x1, yc - w / 2, yc + w / 2, zc - d / 2, zc - d / 2 + tf, 0.5)
    abox(B, slot, x0, x1, yc - tw / 2, yc + tw / 2, zc - d / 2 + tf - 0.2, zc + d / 2 - tf + 0.2, 0.35)


def _ibeam_y(B, slot, y0, y1, xc, zc, d=9.0, w=9.0, tf=1.7, tw=1.8):
    abox(B, slot, xc - w / 2, xc + w / 2, y0, y1, zc + d / 2 - tf, zc + d / 2, 0.5)
    abox(B, slot, xc - w / 2, xc + w / 2, y0, y1, zc - d / 2, zc - d / 2 + tf, 0.5)
    abox(B, slot, xc - tw / 2, xc + tw / 2, y0, y1, zc - d / 2 + tf - 0.2, zc + d / 2 - tf + 0.2, 0.35)


def _ibeam_z(B, slot, z0, z1, xc, yc, d=9.0, w=9.0, tf=1.7, tw=1.8):
    abox(B, slot, xc + d / 2 - tf, xc + d / 2, yc - w / 2, yc + w / 2, z0, z1, 0.5)
    abox(B, slot, xc - d / 2, xc - d / 2 + tf, yc - w / 2, yc + w / 2, z0, z1, 0.5)
    abox(B, slot, xc - d / 2 + tf - 0.2, xc + d / 2 - tf + 0.2, yc - tw / 2, yc + tw / 2, z0, z1, 0.35)


def _rg(c, s, a, b):
    p0, p1 = c + s * a, c + s * b
    return (min(p0, p1), max(p0, p1))


def mesh_iron_frame(B):
    c_lo, c_hi = 4.5, 95.5
    # 12 I-beams (9 cm deep, 9 cm flanges, 1.7 cm flange thickness) between corner castings (0..12 & 88..100)
    for (a, b) in ((c_lo, c_lo), (c_hi, c_lo), (c_lo, c_hi), (c_hi, c_hi)):
        _ibeam_x(B, METAL, 10.5, 89.5, a, b)
        _ibeam_y(B, METAL, 10.5, 89.5, a, b)
        _ibeam_z(B, METAL, 10.5, 89.5, a, b)
    # 8 dark corner castings 12^3
    for cx in (0.0, 100.0):
        for cy in (0.0, 100.0):
            for cz in (0.0, 100.0):
                sx = 1.0 if cx == 0.0 else -1.0
                sy = 1.0 if cy == 0.0 else -1.0
                sz = 1.0 if cz == 0.0 else -1.0
                x0, x1 = sorted((cx, cx + sx * 12.0))
                y0, y1 = sorted((cy, cy + sy * 12.0))
                z0, z1 = sorted((cz, cz + sz * 12.0))
                abox(B, MDARK, x0, x1, y0, y1, z0, z1, 1.3)
                # 3 gusset plates per corner (one per beam plane), 1.2 cm thick
                # XY-plane gusset (sits on the flanges of the X/Y beams)
                A, Bz = _rg(cx, sx, 9.0, 22.0)
                C, D = _rg(cy, sy, 9.0, 22.0)
                E, F = _rg(cz, sz, 8.8, 10.0)
                abox(B, MLIGHT, A, Bz, C, D, E, F, 0.35)
                p = V(cx + sx * 18.0, cy + sy * 18.0, cz + sz * 10.0)
                bolt(B, p, V(0, 0, sz), r=1.0, h=0.85)
                # XZ-plane gusset
                A, Bz = _rg(cx, sx, 9.0, 22.0)
                C, D = _rg(cz, sz, 9.0, 22.0)
                E, F = _rg(cy, sy, 8.8, 10.0)
                abox(B, MLIGHT, A, Bz, E, F, C, D, 0.35)
                p = V(cx + sx * 18.0, cy + sy * 10.0, cz + sz * 18.0)
                bolt(B, p, V(0, sy, 0), r=1.0, h=0.85)
                # YZ-plane gusset
                A, Bz = _rg(cy, sy, 9.0, 22.0)
                C, D = _rg(cz, sz, 9.0, 22.0)
                E, F = _rg(cx, sx, 8.8, 10.0)
                abox(B, MLIGHT, E, F, A, Bz, C, D, 0.35)
                p = V(cx + sx * 10.0, cy + sy * 18.0, cz + sz * 18.0)
                bolt(B, p, V(sx, 0, 0), r=1.0, h=0.85)
                # 3 casting bolts on the inward faces
                bolt(B, V(cx + sx * 12.0, cy + sy * 6.0, cz + sz * 6.0), V(sx, 0, 0), r=0.9, h=0.8)
                bolt(B, V(cx + sx * 6.0, cy + sy * 12.0, cz + sz * 6.0), V(0, sy, 0), r=0.9, h=0.8)
                bolt(B, V(cx + sx * 6.0, cy + sy * 6.0, cz + sz * 12.0), V(0, 0, sz), r=0.9, h=0.8)


# =============================================================================================
# 3. pipe fittings
# =============================================================================================

def pipe_flange(B, face, dir_in, r_out=17.0, r_in=9.2, length=5.0, n_bolts=8, phase=0.5):
    f = np.asarray(face, float)
    d = np.asarray(dir_in, float)
    d = d / np.linalg.norm(d)
    p1 = f + d * length
    tube(B, MORANGE, f, p1, r_out, r_in, sides=24, uv_scale=1.0)
    ref = Z_ if abs(d[2]) < 0.9 else V(1, 0, 0)
    u = np.cross(d, ref)
    u /= np.linalg.norm(u)
    v = np.cross(d, u)
    for k in range(n_bolts):
        ang = (k + phase) * math.pi / (n_bolts / 2.0)
        pos = p1 + 13.6 * (math.cos(ang) * u + math.sin(ang) * v)
        bolt(B, pos, d, r=1.1, h=1.25)


def straight_collar(B, face, dir_in, depth0, depth1, r_out=13.6, r_in=11.0):
    """Dark reinforcing collar on a straight arm measured inward from the face plane."""
    f = np.asarray(face, float)
    d = np.asarray(dir_in, float)
    d = d / np.linalg.norm(d)
    tube(B, MDARK, f + d * depth0, f + d * depth1, r_out, r_in, sides=24, uv_scale=1.0)


def bent_segment(B, cx, cy, R, z, th_a, th_b, r_out, r_in, segs=12, sides=24, slot_out=METAL, slot_in=None,
                 annular_ends=False, cap_slot=MDARK):
    slot_in = slot_in or slot_out
    ang = np.arange(sides) * (2.0 * math.pi / sides)

    def make_rings(rad):
        rings = []
        for i in range(segs + 1):
            th = th_a + (th_b - th_a) * i / segs
            c = np.array([cx + R * math.cos(th), cy + R * math.sin(th), z])
            radial = np.array([math.cos(th), math.sin(th), 0.0])
            rings.append(c[None, :] + rad * (np.cos(ang)[:, None] * radial[None, :] + np.sin(ang)[:, None] * Z_[None, :]))
        return rings

    loft(B, slot_out, make_rings(r_out), closed=True, caps=(False, False), uv_scale=1.0)
    loft(B, slot_in, make_rings(r_in), closed=True, caps=(False, False), flip=True, uv_scale=1.0)
    if annular_ends:
        for th, sgn in ((th_a, -1.0), (th_b, 1.0)):
            c = V(cx + R * math.cos(th), cy + R * math.sin(th), z)
            annulus(B, cap_slot, c, V(-math.sin(th), math.cos(th), 0.0), r_out, r_in, sides=sides, uv_scale=1.0, two_sided=True)


def mesh_pipe_corner(B):
    # quarter arc R=50 around (100,100,50) from +X face centre (100,50,50) to +Y face centre (50,100,50)
    th0, th1 = 1.5 * math.pi, math.pi
    bent_segment(B, 100.0, 100.0, 50.0, 50.0, th0, th1, 11.0, 9.2, segs=12, sides=24)
    pipe_flange(B, (100.0, 50.0, 50.0), (-1, 0, 0))
    pipe_flange(B, (50.0, 100.0, 50.0), (0, -1, 0))
    # collars (follow the arc so they stay concentric)
    bent_segment(B, 100.0, 100.0, 50.0, 50.0, th0 - 2.4 / 50.0, th0 - 7.4 / 50.0, 13.6, 11.0, segs=2, sides=24,
                 slot_out=MDARK, annular_ends=True)
    bent_segment(B, 100.0, 100.0, 50.0, 50.0, th1 + 2.4 / 50.0, th1 + 7.4 / 50.0, 13.6, 11.0, segs=2, sides=24,
                 slot_out=MDARK, annular_ends=True)


def mesh_pipe_t(B):
    C = V(50.0, 50.0, 50.0)
    tube(B, METAL, V(0, 50, 50), V(100, 50, 50), 11.0, 9.2, sides=24, uv_scale=1.0)
    tube(B, METAL, C, V(50, 100, 50), 11.0, 9.2, sides=24, uv_scale=1.0)
    S.sphere(B, MDARK, (50, 50, 50), 13.4, seg=20, rings=12, axis=(0, 0, 1), uv_scale=1.0)
    straight_collar(B, (0, 50, 50), (1, 0, 0), 9.0, 12.5)
    straight_collar(B, (100, 50, 50), (-1, 0, 0), 9.0, 12.5)
    straight_collar(B, (50, 100, 50), (0, -1, 0), 38.4, 41.9)
    pipe_flange(B, (0.0, 50.0, 50.0), (1, 0, 0))
    pipe_flange(B, (100.0, 50.0, 50.0), (-1, 0, 0))
    pipe_flange(B, (50.0, 100.0, 50.0), (0, -1, 0))


def mesh_pipe_x(B):
    C = V(50.0, 50.0, 50.0)
    tube(B, METAL, V(0, 50, 50), V(100, 50, 50), 11.0, 9.2, sides=24, uv_scale=1.0)
    tube(B, METAL, V(50, 0, 50), V(50, 100, 50), 11.0, 9.2, sides=24, uv_scale=1.0)
    S.sphere(B, MDARK, (50, 50, 50), 13.6, seg=20, rings=12, axis=(0, 0, 1), uv_scale=1.0)
    for face, d in (((0, 50, 50), (1, 0, 0)), ((100, 50, 50), (-1, 0, 0)), ((50, 0, 50), (0, 1, 0)), ((50, 100, 50), (0, -1, 0))):
        straight_collar(B, face, d, 16.5, 20.0)
        pipe_flange(B, face, d)


def mesh_pipe_corner_t(B):
    C = V(50.0, 50.0, 50.0)
    tube(B, METAL, C, V(100, 50, 50), 11.0, 9.2, sides=24, uv_scale=1.0)
    tube(B, METAL, C, V(50, 100, 50), 11.0, 9.2, sides=24, uv_scale=1.0)
    tube(B, METAL, C, V(50, 50, 100), 11.0, 9.2, sides=24, uv_scale=1.0)
    S.sphere(B, MDARK, (50, 50, 50), 13.6, seg=20, rings=12, axis=(0, 0, 1), uv_scale=1.0)
    # cast ribs between adjacent arms (short dark webs on the diagonals)
    for (dir_a, dir_b) in (((1, 0, 0), (0, 1, 0)), ((1, 0, 0), (0, 0, 1)), ((0, 1, 0), (0, 0, 1))):
        da = np.asarray(dir_a, float)
        db = np.asarray(dir_b, float)
        mid = C + 12.5 * (da + db)
        e1 = (da + db) / math.sqrt(2.0)
        e2 = (da - db) / math.sqrt(2.0)
        R = np.stack([e1, e2, np.cross(e1, e2)], axis=1)
        obox(B, MDARK, mid, (7.5, 1.8, 9.0), R, 0.5)
    for face, d in (((100, 50, 50), (-1, 0, 0)), ((50, 100, 50), (0, -1, 0)), ((50, 50, 100), (0, 0, -1))):
        straight_collar(B, face, d, 34.0, 37.5)
        pipe_flange(B, face, d)


# =============================================================================================
# 4. SM_Con_wind_turbine + rotor
# =============================================================================================

HUB = V(85.0, 50.0, 185.0)
ROTOR_BACK_X = -2.3
TURBINE_STATIC_FRONT_X = 81.4


def mesh_wind_turbine(B):
    # concrete base slab 62 x 62 x 8 on z = 0 (new MI_Con_Concrete)
    abox(B, CONC, 19.0, 81.0, 19.0, 81.0, 0.0, 8.0, 1.0, uv_scale=0.045)
    # steel foundation flange + light trim ring + 6 anchor bolts
    cyl(B, MDARK, (50, 50, 8.0), (50, 50, 10.6), 17.5, 16.2, sides=24, caps=(True, True))
    tube(B, MLIGHT, V(50, 50, 10.0), V(50, 50, 10.95), 18.2, 16.0, sides=24, uv_scale=1.0)
    for k in range(6):
        ang = (k + 0.5) * math.pi / 3.0
        bolt(B, V(50 + 14.3 * math.cos(ang), 50 + 14.3 * math.sin(ang), 10.95), Z_, r=0.95, h=0.9)

    # tapered tubular tower (18 sides)
    z_bot, z_top = 10.9, 184.8
    r_bot, r_top = 11.6, 4.9
    cyl(B, METAL, (50, 50, z_bot), (50, 50, z_top), r_bot, r_top, sides=18, caps=(False, False))

    def tower_r(z):
        return r_bot + (r_top - r_bot) * (z - z_bot) / (z_top - z_bot)

    # orange accent bands + dark collars following the taper
    for (z0, z1) in ((34.0, 37.0), (128.0, 130.8)):
        tube(B, MORANGE, V(50, 50, z0), V(50, 50, z1), tower_r(z0) + 0.55, tower_r(z0) - 0.35, sides=18, uv_scale=1.0)
    tube(B, MDARK, V(50, 50, 60.5), V(50, 50, 63.0), tower_r(60.5) + 0.45, tower_r(60.5) - 0.35, sides=18, uv_scale=1.0)
    tube(B, MDARK, V(50, 50, 177.5), V(50, 50, 184.8), 6.9, tower_r(184.8) - 0.2, sides=18, uv_scale=1.0)
    # cable conduit on -X side of tower
    cyl(B, RUBBER, V(38.0, 50.0, 8.4), V(38.6, 50.0, 40.0), 1.1, 1.1, sides=8, caps=(True, True))
    for zc in (16.0, 28.0):
        abox(B, MDARK, 38.0, 41.5, 48.8, 51.2, zc - 1.3, zc + 1.3, 0.4)
    # service door on the -Y side of the tower base (orange frame + dark door + light handle)
    abox(B, MORANGE, 45.4, 54.6, 37.7, 39.3, 12.8, 29.0, 0.5)
    abox(B, MDARK, 46.5, 53.5, 37.25, 38.9, 13.8, 28.0, 0.6)
    abox(B, MLIGHT, 51.2, 52.6, 36.85, 37.3, 19.8, 21.4, 0.15)
    for zc in (15.6, 26.2):
        abox(B, MDARK, 46.0, 47.4, 37.0, 37.5, zc - 1.0, zc + 1.0, 0.25)
    # electrical junction box on the slab (+X side of the tower)
    abox(B, MDARK, 21.0, 31.0, 42.0, 58.0, 8.0, 21.0, 0.8)
    abox(B, MORANGE, 31.0, 32.2, 44.5, 55.5, 10.5, 18.5, 0.6)
    abox(B, LED_G, 32.1, 32.55, 45.0, 55.0, 19.2, 20.2, 0.0)
    for (yc, zc) in ((43.2, 20.0), (56.8, 20.0), (43.2, 9.6), (56.8, 9.6)):
        bolt(B, V(31.0, yc, zc), V(1, 0, 0), r=0.6, h=0.5)

    # nacelle: dark mechanical yaw bed + metal housing + light top cover + accent stripes + vents
    abox(B, MDARK, 36.0, 78.0, 44.0, 56.0, 180.8, 184.2, 1.0)
    abox(B, METAL, 38.0, 79.5, 40.0, 60.0, 183.4, 195.4, 1.8)
    abox(B, MLIGHT, 42.0, 74.0, 42.5, 57.5, 195.0, 196.2, 0.6)
    for x0 in (42.0, 73.5):
        abox(B, MORANGE, x0, x0 + 6.0, 39.25, 40.3, 187.0, 192.2, 0.45)
        abox(B, MORANGE, x0, x0 + 6.0, 59.7, 60.75, 187.0, 192.2, 0.45)
    # vent grille on +Y side
    abox(B, RUBBER, 51.0, 72.0, 59.8, 60.6, 185.2, 192.4, 0.0)
    for k in range(5):
        zc = 186.3 + k * 1.25
        abox(B, MDARK, 51.0, 72.0, 60.3, 61.4, zc - 0.45, zc + 0.45, 0.3)
    # access panel on -Y side
    abox(B, MDARK, 52.0, 70.0, 39.3, 40.2, 185.8, 192.8, 0.55)
    for (xc, zc) in ((54.0, 187.8), (68.0, 187.8), (54.0, 190.8), (68.0, 190.8)):
        bolt(B, V(xc, 39.3, zc), V(0, -1, 0), r=0.55, h=0.45)
    # top cover bolts
    for xc in (44.0, 52.0, 60.0, 68.0, 73.0):
        for yc in (43.6, 56.4):
            bolt(B, V(xc, yc, 196.2), Z_, r=0.5, h=0.42)
    # rotor hub mount (exactly on the hub axis Z=185, Y=50; tip at x = 81.4)
    cyl(B, MDARK, (79.5, 50.0, 185.0), (80.7, 50.0, 185.0), 3.4, 2.8, sides=16, caps=(False, True))
    cyl(B, MLIGHT, (80.5, 50.0, 185.0), (81.4, 50.0, 185.0), 4.1, 3.4, sides=16, caps=(False, True))
    # aviation beacon on the nacelle top
    cyl(B, MDARK, (45.0, 50.0, 196.2), (45.0, 50.0, 197.0), 1.9, 1.6, sides=10, caps=(False, True))
    cyl(B, LED_R, (45.0, 50.0, 197.0), (45.0, 50.0, 198.3), 1.25, 1.0, sides=10, caps=(False, True))


def _blade_profile(c, th, twist_deg):
    """10-point blade section in (tangential, x-thickness) offsets, twisted about the radial axis."""
    prof = [(0.50, 0.0), (0.34, 0.42), (0.10, 0.50), (-0.16, 0.42), (-0.42, 0.14),
            (-0.50, 0.0), (-0.42, -0.14), (-0.16, -0.42), (0.10, -0.50), (0.34, -0.42)]
    b = math.radians(twist_deg)
    cb, sb = math.cos(b), math.sin(b)
    out = []
    for (s, q) in prof:
        tt = s * c
        xx = q * th
        out.append((tt * cb - xx * sb, tt * sb + xx * cb))
    return out


def mesh_wind_turbine_rotor(B):
    # hub: lofted rounded cap along +X (white) + orange spinner nose; hub centre = origin
    n = 14
    ang = np.arange(n) * (2.0 * math.pi / n)

    def ring_x(x, r):
        return np.stack([np.full(n, x), r * np.cos(ang), r * np.sin(ang)], axis=1)

    hub_rings = [ring_x(-2.0, 6.3), ring_x(-1.6, 7.0), ring_x(1.0, 7.0), ring_x(3.0, 6.2)]
    loft(B, MLIGHT, hub_rings, closed=True, caps=(True, False), uv_scale=1.0)
    nose_rings = [ring_x(3.0, 6.2), ring_x(4.8, 4.7), ring_x(6.0, 2.7), ring_x(6.75, 1.0)]
    loft(B, MORANGE, nose_rings, closed=True, caps=(False, True), uv_scale=1.0)
    # dark back plate (lowest x = -2.3 -> rotor back plane)
    cyl(B, MDARK, (ROTOR_BACK_X, 0.0, 0.0), (-2.0, 0.0, 0.0), 4.3, 4.3, sides=14, caps=(True, False))
    cyl(B, MDARK, (-1.6, 0.0, 0.0), (-1.45, 0.0, 0.0), 2.2, 2.0, sides=12, caps=(True, False))
    # 3 blades (up, 210 deg, 330 deg), radius 46 cm, in the YZ plane
    stations = [
        (4.4, 5.6, 2.4, 24.0), (7.0, 6.2, 2.4, 22.0), (11.0, 7.0, 2.2, 19.0), (16.0, 7.2, 2.0, 16.0),
        (22.0, 6.8, 1.8, 13.0), (29.0, 6.0, 1.6, 10.0), (35.0, 5.2, 1.4, 8.0), (40.0, 4.2, 1.2, 7.0),
        (44.0, 3.0, 0.95, 6.0), (46.0, 1.6, 0.7, 5.0),
    ]
    for a_deg in (90.0, 210.0, 330.0):
        a = math.radians(a_deg)
        e_r = V(0.0, math.cos(a), math.sin(a))
        e_t = V(0.0, -math.sin(a), math.cos(a))
        e_x = V(1.0, 0.0, 0.0)

        def ring(r, c, th, tw):
            pts = _blade_profile(c, th, tw)
            return np.array([r * e_r + tt * e_t + xx * e_x for (tt, xx) in pts])

        white = [ring(r, c, th, tw) for (r, c, th, tw) in stations[:8]]
        orange = [ring(r, c, th, tw) for (r, c, th, tw) in stations[7:]]
        loft(B, MLIGHT, white, closed=True, caps=(True, False), uv_scale=1.0)
        loft(B, MORANGE, orange, closed=True, caps=(False, True), uv_scale=1.0)
        # orange root collar so the blade root reads as a mechanical clamp on the hub (thin ring)
        # (kept as part of the blade root; no extra geometry needed)


# =============================================================================================
# 5. SM_Con_assembler_advanced (200 x 100 x 100)
# =============================================================================================

def mesh_assembler_advanced(B):
    # base skid (dark) + cross members
    for y0 in (6.0, 82.0):
        abox(B, MDARK, 0.0, 200.0, y0, y0 + 12.0, 0.0, 8.0, 0.9)
    for xc in (18.0, 75.0, 132.0, 182.0):
        abox(B, MDARK, xc - 5.0, xc + 5.0, 18.0, 82.0, 1.0, 6.4, 0.6)
    # main body (dark armour) + rear cabinet
    abox(B, MDARK, 4.0, 158.0, 4.0, 96.0, 8.0, 84.0, 1.8)
    abox(B, MDARK, 158.0, 196.0, 8.0, 92.0, 8.0, 84.0, 1.5)
    # layered dark armour panels on +Y (3 panels) and -Y (2 panels behind the console)
    for x0, w in ((12.0, 44.0), (62.0, 44.0), (112.0, 42.0)):
        abox(B, DEVICE, x0, x0 + w, 96.2, 98.4, 21.0, 71.0, 0.95)
        for (dx, dz) in ((4.0, 5.0), (w - 4.0, 5.0), (4.0, 45.0), (w - 4.0, 45.0)):
            bolt(B, V(x0 + dx, 98.4, 21.0 + dz), V(0, 1, 0), r=0.8, h=0.7)
    for x0, w in ((60.0, 48.0), (113.0, 42.0)):
        abox(B, DEVICE, x0, x0 + w, 1.6, 3.8, 21.0, 71.0, 0.95)
    # vertical trim ribs between panels
    for xc in (8.8, 59.0, 109.5):
        abox(B, MDARK, xc - 1.5, xc + 1.5, 96.4, 99.0, 16.0, 80.0, 0.5)
    # twin glow strips on +Y: orange (top) and cyan (bottom) with dark bezels
    abox(B, MDARK, 11.0, 155.0, 96.6, 98.8, 74.8, 80.2, 0.6)
    abox(B, LED_O, 14.0, 152.0, 98.3, 99.5, 76.3, 78.7, 0.0)
    abox(B, MDARK, 11.0, 155.0, 96.6, 98.8, 11.6, 17.0, 0.6)
    abox(B, LED_C, 14.0, 152.0, 98.3, 99.5, 13.1, 15.5, 0.0)

    # hazard chevrons on the +Y armour skirt (x 11..155, z 14..20) and rear -Y skirt
    for k in range(9):
        xc = 16.0 + k * 16.0
        obox(B, MORANGE, V(xc, 97.7, 17.6), (3.6, 0.9, 9.0), rot_y(35.0), 0.18)
    for k in range(4):
        xc = 124.0 + k * 8.0
        obox(B, MORANGE, V(xc, 2.3, 17.6), (3.2, 0.9, 9.0), rot_y(35.0), 0.18)

    # --- overhead gantry rail (side rails along X) + bridge along Y + Z actuator + gripper
    for y0 in (10.0, 85.0):
        abox(B, MDARK, 36.0, 154.0, y0, y0 + 5.0, 95.2, 99.5, 0.8)
    for xs in (40.0, 146.0):
        for y0 in (10.0, 85.0):
            abox(B, MDARK, xs, xs + 8.0, y0, y0 + 5.0, 83.6, 96.2, 0.6)
            bolt(B, V(xs + 4.0, y0 + 5.0, 87.5), V(0, 1, 0), r=0.7, h=0.6)
    abox(B, MLIGHT, 36.0, 154.0, 15.0, 16.0, 96.4, 98.4, 0.3)
    abox(B, MLIGHT, 36.0, 154.0, 84.0, 85.0, 96.4, 98.4, 0.3)
    # bridge beam along Y at x = 112..122, carriages, carriage body
    abox(B, MORANGE, 112.0, 122.0, 10.0, 90.0, 95.8, 99.6, 0.9)
    for y0 in (8.0, 82.0):
        abox(B, MDARK, 110.0, 124.0, y0, y0 + 10.0, 94.4, 100.0, 0.8)
    abox(B, MDARK, 106.0, 128.0, 42.0, 58.0, 93.2, 99.9, 0.8)
    bolt(B, V(106.0, 45.0, 96.6), V(-1, 0, 0), r=0.8, h=0.7)
    bolt(B, V(106.0, 55.0, 96.6), V(-1, 0, 0), r=0.8, h=0.7)
    # Z actuator + tool head + gripper fingers + cyan emitter
    cyl(B, MLIGHT, V(117.0, 50.0, 84.0), V(117.0, 50.0, 93.6), 3.2, 2.8, sides=14, caps=(True, False))
    obox(B, MDARK, V(117.0, 50.0, 82.3), (7.2, 8.2, 4.4), E, 0.8)
    abox(B, MLIGHT, 113.4, 115.0, 47.0, 53.0, 77.4, 80.6, 0.4)
    abox(B, MLIGHT, 119.0, 120.6, 47.0, 53.0, 77.4, 80.6, 0.4)
    abox(B, LED_C, 116.1, 117.9, 48.0, 52.0, 79.2, 80.5, 0.0)

    # --- robotic arm on top at x ~ 64 (orange/dark, folded, stays under z = 100)
    AX, AY = 64.0, 50.0
    cyl(B, MDARK, V(AX, AY, 82.5), V(AX, AY, 88.4), 15.0, 14.2, sides=20, caps=(False, True))
    tube(B, MLIGHT, V(AX, AY, 83.0), V(AX, AY, 85.8), 17.6, 14.6, sides=20, uv_scale=1.0)
    obox(B, MORANGE, V(AX, AY, 90.8), V(22.0, 20.0, 7.4), E, 1.2)
    S2 = V(69.0, 50.0, 92.4)
    E2 = V(100.0, 50.0, 94.0)
    W2 = V(126.0, 50.0, 92.4)
    joint(B, S2, 4.8, 10.8, 16, MDARK, MLIGHT)
    beam(B, MORANGE, S2, E2, 8.6, 6.6, 0.9, up=(0, 1, 0))
    joint(B, E2, 4.4, 9.4, 16, MDARK, MLIGHT)
    beam(B, MDARK, E2, W2, 7.0, 5.8, 0.8, up=(0, 1, 0))
    joint(B, W2, 3.7, 7.0, 14, MDARK, MLIGHT)
    obox(B, MDARK, V(128.6, 50.0, 90.8), V(9.6, 10.0, 6.6), E, 0.9)
    obox(B, MLIGHT, V(130.4, 50.0, 86.4), V(9.0, 15.0, 3.6), E, 0.8)
    for yc in (44.0, 56.0):
        abox(B, MLIGHT, 126.8, 134.0, yc - 1.3, yc + 1.3, 84.0, 86.4, 0.5)
    abox(B, LED_O, 92.0, 102.0, 53.4, 54.4, 92.6, 94.2, 0.0)
    # hydraulic pistons + cables
    for (p0, p1) in ((V(76.0, 37.0, 87.6), V(98.0, 37.0, 92.2)), (V(110.0, 37.0, 92.4), V(124.0, 37.0, 90.6))):
        mid = p0 + (p1 - p0) * 0.52
        cyl(B, MLIGHT, p0, mid, 2.1, 2.1, sides=10, caps=(True, False))
        cyl(B, MDARK, mid, p1, 1.35, 1.35, sides=8, caps=(False, True))
    cyl(B, RUBBER, V(72.0, 60.0, 94.8), V(98.0, 60.0, 96.2), 1.3, sides=8, caps=(True, True))
    cyl(B, RUBBER, V(102.0, 60.0, 95.8), V(124.0, 57.0, 92.6), 1.3, sides=8, caps=(True, True))

    # --- control console on -Y (x 14..54) with small cyan screen + orange graph + buttons
    abox(B, MDARK, 14.0, 54.0, 1.0, 5.0, 28.0, 74.0, 1.0)
    abox(B, DEVICE, 16.0, 43.0, 0.0, 1.15, 43.0, 46.2, 0.45)   # bottom bezel
    abox(B, DEVICE, 16.0, 43.0, 0.0, 1.15, 69.0, 72.2, 0.45)   # top bezel
    abox(B, DEVICE, 16.0, 19.2, 0.0, 1.15, 46.2, 69.0, 0.45)   # left bezel
    abox(B, DEVICE, 39.8, 43.0, 0.0, 1.15, 46.2, 69.0, 0.45)   # right bezel
    abox(B, LED_C, 19.2, 39.8, 0.25, 0.95, 46.2, 69.0, 0.0)    # screen
    for k, (x0, h) in enumerate(((21.0, 8.0), (24.6, 15.0), (28.2, 11.0), (31.8, 18.0), (35.4, 6.0))):
        abox(B, LED_O, x0, x0 + 2.2, 0.14, 0.30, 49.0, 49.0 + h, 0.0)
    for k, s in enumerate((LED_G, LED_O, LED_C, LED_R, LED_G)):
        abox(B, s, 20.0 + k * 5.0, 23.2 + k * 5.0, 0.78, 1.12, 34.0, 38.6, 0.0)
    for (xc, zc) in ((19.0, 31.0), (40.0, 31.0)):
        bolt(B, V(xc, 1.0, 31.0), V(0, -1, 0), r=0.8, h=0.7)

    # --- rear cabinet details: output hatch, vertical twin glow strips, vents both sides, sensor mast
    abox(B, MORANGE, 196.0, 200.0, 30.0, 70.0, 28.0, 68.0, 1.0)
    for y0 in (34.0, 60.0):
        abox(B, MDARK, 196.0, 197.5, y0, y0 + 6.0, 31.5, 64.5, 0.5)
    for (y0, slot) in ((13.0, LED_C), (80.5, LED_O)):
        abox(B, MDARK, 195.4, 197.5, y0 - 1.6, y0 + 7.1, 25.0, 79.0, 0.5)
        abox(B, slot, 197.3, 198.3, y0, y0 + 5.5, 28.0, 76.0, 0.0)
    # +Y vent grille on rear cabinet
    abox(B, RUBBER, 168.0, 190.0, 91.0, 92.6, 54.0, 78.0, 0.0)
    for k in range(5):
        zc = 56.5 + k * 4.8
        abox(B, MDARK, 168.0, 190.0, 92.0, 93.4, zc - 1.1, zc + 1.1, 0.4)
    # -Y vent grille on rear cabinet
    abox(B, RUBBER, 163.0, 187.0, 6.0, 7.9, 42.0, 68.0, 0.0)
    for k in range(5):
        zc = 44.5 + k * 5.0
        abox(B, MDARK, 163.0, 187.0, 6.6, 8.0, zc - 1.1, zc + 1.1, 0.4)
    for (xc, zc) in ((169.0, 72.5), (189.0, 72.5), (169.0, 58.0), (189.0, 58.0)):
        bolt(B, V(xc, 92.0, zc), V(0, 1, 0), r=0.8, h=0.7)
    # sensor mast on rear top (x 172, y 22) with orange beacon
    abox(B, MDARK, 166.0, 178.0, 16.0, 28.0, 84.0, 87.6, 0.7)
    cyl(B, MLIGHT, V(172.0, 22.0, 87.4), V(172.0, 22.0, 96.4), 1.0, 0.8, sides=10, caps=(False, True))
    cyl(B, MDARK, V(172.0, 22.0, 95.6), V(172.0, 22.0, 97.4), 1.9, 1.7, sides=12, caps=(True, True))
    S.sphere(B, LED_O, (172.0, 22.0, 98.2), 1.6, seg=12, rings=8, axis=(0, 0, 1), uv_scale=1.0)
    abox(B, MLIGHT, 169.0, 175.0, 21.6, 22.4, 92.4, 93.0, 0.2)

    # --- ports: input frame on -X, output hatch handled above; status LED on +X cabinet
    gca._port_frame_x(B, 0.0, 8.0, 50.0, 50.0, 15.0)
    abox(B, MDARK, 166.0, 192.0, 86.0, 91.0, 74.0, 78.2, 0.5)
    abox(B, LED_G, 168.0, 190.0, 89.6, 91.3, 75.2, 77.0, 0.0)
    # copper conduits from rear cabinet into main body on -Y top
    for yc in (30.0, 70.0):
        cyl(B, COPPER, V(150.0, yc, 84.0), V(166.0, yc, 84.0), 1.7, 1.7, sides=10, caps=(True, True))
        for xc in (153.0, 163.0):
            abox(B, MDARK, xc - 1.6, xc + 1.6, yc - 2.6, yc + 2.6, 84.0, 86.6, 0.35)
    # bolts on skid and corners
    for xc in (24.0, 176.0):
        bolt(B, V(xc, 12.0, 4.5), V(0, 1, 0), r=0.85, h=0.75)
        bolt(B, V(xc, 88.0, 4.5), V(0, -1, 0), r=0.85, h=0.75)
    for (yc, zc) in ((24.0, 16.0), (76.0, 16.0), (24.0, 54.0), (76.0, 54.0)):
        bolt(B, V(4.0, yc, zc), V(-1, 0, 0), r=0.85, h=0.75)


# =============================================================================================
# 6. SM_Con_base_panel (100 x 100 x 100)
# =============================================================================================

def mesh_base_panel(B):
    # plinth + orange kick strip + pedestal cabinet
    abox(B, MDARK, 22.0, 82.0, 22.0, 78.0, 0.0, 8.0, 0.9)
    abox(B, MORANGE, 82.0, 82.9, 26.0, 74.0, 2.0, 6.0, 0.3)
    abox(B, MDARK, 28.0, 80.0, 26.0, 74.0, 8.0, 46.0, 1.2)
    # side vent grilles on pedestal (+-Y): rubber backing + 5 dark slats each side
    for sy in (1.0, -1.0):
        if sy > 0:
            yb0, yb1 = 74.0, 74.7
            ys0, ys1 = 74.3, 75.4
        else:
            yb0, yb1 = 25.3, 26.0
            ys0, ys1 = 24.6, 25.7
        abox(B, RUBBER, 34.0, 74.0, yb0, yb1, 14.0, 40.0, 0.0)
        for k in range(5):
            zc = 16.4 + k * 5.3
            abox(B, MDARK, 34.6, 73.4, ys0, ys1, zc - 1.0, zc + 1.0, 0.35)
    # service door on the pedestal front (+X): orange door + dark inset + hinges
    abox(B, MORANGE, 80.0, 81.3, 36.0, 64.0, 13.0, 40.0, 0.8)
    abox(B, DEVICE, 81.2, 81.8, 40.0, 60.0, 24.0, 36.0, 0.45)
    for zc in (15.5, 37.5):
        abox(B, MDARK, 81.0, 82.0, 34.8, 36.3, zc - 1.6, zc + 1.6, 0.3)
    bolt(B, V(81.3, 38.2, 29.0), V(1, 0, 0), r=0.7, h=0.6)
    bolt(B, V(81.3, 61.8, 29.0), V(1, 0, 0), r=0.7, h=0.6)

    # desk slab with orange front trim
    abox(B, MDARK, 22.0, 96.2, 14.0, 86.0, 46.0, 52.0, 1.2)
    abox(B, MORANGE, 96.2, 97.8, 14.6, 85.4, 46.4, 51.8, 0.5)
    # support brackets under the desk on +-Y
    for sy in (1.0, -1.0):
        y0, y1 = (84.0, 86.0) if sy > 0 else (14.0, 16.0)
        abox(B, MDARK, 44.0, 82.0, y0, y1, 42.0, 46.4, 0.5)

    # keyboard: 3 rows x 6 keys on the desk top (z = 52..53.3)
    for r_i, xc in enumerate((74.5, 80.0, 85.5)):
        for c_i in range(6):
            yc = 28.0 + c_i * 8.8
            if r_i == 1 and c_i == 5:
                slot, ztop = MORANGE, 53.6
            elif r_i == 2 and c_i == 5:
                slot, ztop = LED_C, 53.6
            else:
                slot, ztop = MLIGHT, 53.3
            abox(B, slot, xc - 2.1, xc + 2.1, yc - 2.0, yc + 2.0, 52.0, ztop, 0.3)
    # small trackball + orange button between keyboard and screen base
    S.sphere(B, MORANGE, (70.0, 50.0, 53.0), 2.1, seg=12, rings=8, axis=(0, 0, 1), uv_scale=1.0)
    cyl(B, MDARK, V(70.0, 50.0, 52.0), V(70.0, 50.0, 52.6), 2.8, 2.6, sides=14, caps=(False, True))

    # slanted monitor head (prism in XZ, extruded Y 20..80) and screen assembly on the slanted face
    gca.prism_xz(B, DEVICE, [(20.0, 52.0), (84.0, 52.0), (84.0, 62.0), (66.0, 92.0), (20.0, 92.0)], 18.0, 82.0)
    # slant face runs from (84, z=62) to (66, z=92)
    m = V(75.0, 50.0, 77.0)
    e_s = V((66.0 - 84.0), 0.0, (92.0 - 62.0)); e_s /= np.linalg.norm(e_s)
    nrm = V(e_s[2], 0.0, -e_s[0])       # (+, 0, +) -> up and forward
    R = axes(e_s, V(0, 1, 0), nrm)
    # bezel frame (4 strips, 1.8 cm proud along the face normal)
    obox(B, MDARK, m + e_s * 16.0 + nrm * 0.9, (4.2, 50.0, 1.8), R, 0.6)
    obox(B, MDARK, m - e_s * 16.0 + nrm * 0.9, (4.2, 50.0, 1.8), R, 0.6)
    obox(B, MDARK, m + V(0, 23.0, 0) + nrm * 0.9, (34.0, 4.0, 1.8), R, 0.6)
    obox(B, MDARK, m - V(0, 23.0, 0) + nrm * 0.9, (34.0, 4.0, 1.8), R, 0.6)
    # emissive screen (cyan) recessed 1 cm behind the bezel front
    obox(B, LED_C, m + nrm * 0.35, (31.0, 41.0, 0.9), R, 0.15)
    # orange graph bars + status dots on the screen
    for k, (s_off, h_) in enumerate(((-10.5, 8.0), (-6.0, 15.0), (-1.5, 11.0), (3.0, 19.0), (7.5, 13.0))):
        obox(B, LED_O, m + e_s * s_off - V(0, 5.0, 0) + nrm * 0.92 + e_s * 0.0, (2.8, h_, 0.22), R, 0.0)
    obox(B, LED_O, m + e_s * (-11.0) + V(0, 9.0, 0) + nrm * 0.92, (1.2, 14.0, 0.22), R, 0.0)
    for k in range(3):
        obox(B, LED_G if k != 1 else LED_R, m + e_s * (11.5) + V(0, -12.0 + k * 4.5, 0) + nrm * 0.92, (1.4, 2.6, 0.22), R, 0.0)

    # orange shoulder panels on the head sides (+-Y) + top status LED strip with bezel
    for (yb0, yb1) in ((82.0, 83.3), (16.7, 18.0)):
        abox(B, MORANGE, 30.0, 58.0, yb0, yb1, 58.0, 86.0, 0.8)
    abox(B, MDARK, 23.0, 49.0, 71.5, 79.0, 92.0, 95.4, 0.6)
    abox(B, LED_O, 25.0, 47.0, 73.4, 77.1, 95.2, 96.1, 0.0)
    abox(B, LED_G, 50.5, 54.0, 73.0, 77.5, 92.0, 94.4, 0.3)

    # antenna on the head top: base, mast, orange beacon sphere, 2 dipoles
    cyl(B, MDARK, V(30.0, 30.0, 92.0), V(30.0, 30.0, 95.0), 2.5, 1.9, sides=12, caps=(False, True))
    cyl(B, MLIGHT, V(30.0, 30.0, 95.0), V(30.0, 30.0, 99.4), 0.8, 0.6, sides=10, caps=(False, True))
    S.sphere(B, LED_O, (30.0, 30.0, 97.5), 1.7, seg=12, rings=8, axis=(0, 0, 1), uv_scale=1.0)
    abox(B, MLIGHT, 26.5, 33.5, 29.6, 30.4, 98.4, 99.0, 0.2)
    abox(B, MLIGHT, 29.6, 30.4, 26.5, 33.5, 98.4, 99.0, 0.2)

    # rear cable conduit + connector plate on the back of the head (x = 20 side is the rear)
    abox(B, MDARK, 17.6, 20.2, 42.0, 58.0, 60.0, 80.0, 0.5)
    for yc in (45.0, 55.0):
        cyl(B, COPPER, V(17.7, yc, 64.0), V(17.7, yc, 76.0), 1.4, 1.4, sides=10, caps=(True, True))
    # bolts on pedestal corners
    for yc in (31.0, 69.0):
        for zc in (12.0, 42.0):
            bolt(B, V(28.0, yc, zc), V(-1, 0, 0), r=0.75, h=0.65)


# =============================================================================================

BLOCKS = [
    # name, fn, cell_cm, kind, collision, family, desc, extra-validator key
    ("SM_Con_iron_sheathing", mesh_iron_sheathing, (100, 100, 100), "fill", "box", "iron_sheathing",
     "Iron sheathing 1 m cube: 12 dark edge straps, 24 recessed riveted steel plates, proud cross straps, 96 rivets"),
    ("SM_Con_iron_frame", mesh_iron_frame, (100, 100, 100), "fill", "box", "iron_frame",
     "Iron frame 1 m cube: 12 steel I-beams (9 cm), 8 dark corner castings, 24 light gusset plates, 48 bolts"),
    ("SM_Con_pipe_corner", mesh_pipe_corner, (100, 100, 100), "pipes", "box", "pipe_corner",
     "Corner pipe: hollow steel elbow R=50 from +X face (100,50,50) to +Y face (50,100,50), orange bolted flanges, dark collars",
     [((100.0, 50.0, 50.0), (1.0, 0.0, 0.0)), ((50.0, 100.0, 50.0), (0.0, 1.0, 0.0))]),
    ("SM_Con_pipe_t", mesh_pipe_t, (100, 100, 100), "pipes", "box", "pipe_t",
     "T-pipe: hollow steel tube along X (-X/+X faces) + branch to +Y face, dark spherical junction, 3 orange bolted flanges",
     [((0.0, 50.0, 50.0), (-1.0, 0.0, 0.0)), ((100.0, 50.0, 50.0), (1.0, 0.0, 0.0)), ((50.0, 100.0, 50.0), (0.0, 1.0, 0.0))]),
    ("SM_Con_pipe_x", mesh_pipe_x, (100, 100, 100), "pipes", "box", "pipe_x",
     "Cross pipe: hollow steel tubes along X and Y, dark spherical junction, 4 collars, 4 orange bolted flanges",
     [((0.0, 50.0, 50.0), (-1.0, 0.0, 0.0)), ((100.0, 50.0, 50.0), (1.0, 0.0, 0.0)),
      ((50.0, 0.0, 50.0), (0.0, -1.0, 0.0)), ((50.0, 100.0, 50.0), (0.0, 1.0, 0.0))]),
    ("SM_Con_pipe_corner_t", mesh_pipe_corner_t, (100, 100, 100), "pipes", "box", "pipe_corner_t",
     "Corner T-pipe: dark spherical junction at cube centre + 3 arms to +X, +Y, +Z faces with collars, webs, orange flanges",
     [((100.0, 50.0, 50.0), (1.0, 0.0, 0.0)), ((50.0, 100.0, 50.0), (0.0, 1.0, 0.0)), ((50.0, 50.0, 100.0), (0.0, 0.0, 1.0))]),
    ("SM_Con_wind_turbine", mesh_wind_turbine, (100, 100, 200), "turbine", "box", "wind_turbine",
     "Wind turbine 1x1x2 m: concrete base slab, steel foundation flange, tapered tower, orange bands, service door, junction box, nacelle with vents, hub mount at exactly (85,50,185) facing +X"),
    ("SM_Con_wind_turbine_rotor", mesh_wind_turbine_rotor, (93, 93, 93), "rotor", "none", "wind_turbine_rotor",
     "Wind turbine rotor: pivot at hub centre (0,0,0), 3 twisted blades radius 46 cm in the YZ plane, axis +X, white blades with orange tips, orange spinner nose"),
    ("SM_Con_assembler_advanced", mesh_assembler_advanced, (200, 100, 100), "freestanding", "box", "assembler_advanced",
     "Advanced assembler 2x1x1 m: dark armour panels, twin cyan/orange glow strips, hazard chevrons, overhead gantry rail with Z actuator + gripper, robotic arm, console with cyan screen, vent grilles, sensor mast, ports -X/+X"),
    ("SM_Con_base_panel", mesh_base_panel, (100, 100, 100), "freestanding", "box", "base_panel",
     "Base control panel 1x1x1 m: pedestal with vents and orange door, desk with 18 keys, slanted cyan screen with orange graph, orange shoulder panels, LED strip, antenna with beacon"),
]


def validate_block(B, name, cell, kind, extra=None, problems=None):
    mn, mx = bounds(B)
    tol = 0.08
    if kind in ("fill", "freestanding", "turbine"):
        if mn[2] < -tol or mn[0] < -tol or mn[1] < -tol:
            problems.append(f"{name}: geometry below cell min: {mn}")
        if mx[0] > cell[0] + tol or mx[1] > cell[1] + tol or mx[2] > cell[2] + tol:
            problems.append(f"{name}: geometry exceeds cell {cell}: {mx}")
        if kind == "fill":
            for ax in range(3):
                if mn[ax] > 0.06 or mx[ax] < cell[ax] - 0.06:
                    problems.append(f"{name}: fill mesh does not span cell along axis {ax}: [{mn[ax]:.2f},{mx[ax]:.2f}]")
        if kind == "freestanding":
            # stands on z=0 inside the cell, spans most of the footprint, never leaves the cell
            if mn[2] > 0.06:
                problems.append(f"{name}: freestanding mesh does not stand on z=0 (min z {mn[2]:.2f})")
            for ax in (0, 1):
                if (mx[ax] - mn[ax]) < 0.70 * cell[ax] or mx[ax] < 0.80 * cell[ax]:
                    problems.append(f"{name}: freestanding mesh too small along axis {ax}: [{mn[ax]:.2f},{mx[ax]:.2f}]")
            if (mx[2] - mn[2]) < 0.80 * cell[2]:
                problems.append(f"{name}: freestanding mesh too low: [{mn[2]:.2f},{mx[2]:.2f}]")
    if kind == "turbine":
        P = np.concatenate([np.concatenate(d["P"]) for d in B.data.values() if d["P"]])
        yz = np.sqrt((P[:, 1] - 50.0) ** 2 + (P[:, 2] - 185.0) ** 2)
        in_disc = yz < 47.0
        front_x = float(P[in_disc, 0].max())
        rotor_back_world = HUB[0] + ROTOR_BACK_X
        gap = rotor_back_world - front_x
        extra = dict(extra or {})
        extra.update({"hub_cm": [float(v) for v in HUB], "rotor_back_x_world_cm": round(rotor_back_world, 3),
                      "static_front_x_near_hub_cm": round(front_x, 3), "gap_cm": round(gap, 3),
                      "yz_radius_checked_cm": 47.0})
        if gap < 0.8:
            problems.append(f"{name}: rotor clearance gap too small: {gap:.3f} cm (front x {front_x:.2f})")
        # minimum z of the base / slab must touch z=0
        if mn[2] > 0.06:
            problems.append(f"{name}: turbine does not touch z=0 (min z {mn[2]:.2f})")
        # hub mount must sit on the hub axis at z=185, y=50 and reach x >= 81.0 (front stub)
        near_axis = (np.abs(P[:, 1] - 50.0) < 6.0) & (np.abs(P[:, 2] - 185.0) < 6.0)
        if not near_axis.any() or P[near_axis, 0].max() < 81.0:
            problems.append(f"{name}: hub mount missing near (85,50,185)")
    elif kind == "rotor":
        P = np.concatenate([np.concatenate(d["P"]) for d in B.data.values() if d["P"]])
        rad = np.sqrt(P[:, 1] ** 2 + P[:, 2] ** 2)
        rmax = float(rad.max())
        extra = dict(extra or {})
        extra.update({"pivot": "hub centre (0,0,0)", "axis": "+X", "plane": "YZ", "blade_radius_cm": round(rmax, 3),
                      "x_range_cm": [round(float(P[:, 0].min()), 3), round(float(P[:, 0].max()), 3)]})
        if abs(rmax - 46.0) > 0.08:
            problems.append(f"{name}: blade radius {rmax:.3f} != 46.0 cm")
        if P[:, 2].max() < 45.8:
            problems.append(f"{name}: no blade pointing +Z (up)")
        if abs(float(P[:, 0].min()) - ROTOR_BACK_X) > 0.02:
            problems.append(f"{name}: rotor back plane {P[:, 0].min():.3f} != {ROTOR_BACK_X}")
    elif kind == "pipes":
        P = np.concatenate([np.concatenate(d["P"]) for d in B.data.values() if d["P"]])
        if mn[0] < -tol or mn[1] < -tol or mn[2] < -tol or mx[0] > 100 + tol or mx[1] > 100 + tol or mx[2] > 100 + tol:
            problems.append(f"{name}: pipe exceeds the 1 m cell: {mn}..{mx}")
        ports = []
        for (face, d_out) in (extra or []):
            f = np.asarray(face, float)
            ax = int(np.argmax(np.abs(np.asarray(d_out, float))))
            sgn = float(np.asarray(d_out, float)[ax])
            on_plane = np.abs(P[:, ax] - f[ax]) < 0.02
            others = [k for k in range(3) if k != ax]
            rr = np.sqrt((P[:, others[0]] - f[others[0]]) ** 2 + (P[:, others[1]] - f[others[1]]) ** 2)
            ok_in = bool((on_plane & (rr < 9.25) & (rr > 9.15)).any())
            ok_out = bool((on_plane & (rr > 16.95) & (rr < 17.05)).any())
            ports.append({"face_cm": [float(v) for v in face], "dir": [float(v) for v in d_out],
                          "inner_ring_on_face": ok_in, "outer_ring_on_face": ok_out})
            if not (ok_in and ok_out):
                problems.append(f"{name}: port {face} does not reach the face plane with flange rings (in={ok_in}, out={ok_out})")
        extra = dict(extra or {})
        extra = {"ports": ports}
    return extra or {}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {"generator": "gen_stage52_blocks.py",
                "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up); pivot (0,0,0) = block cell min corner (rotor: hub centre)",
                "meshes": []}
    problems = []
    for row in BLOCKS:
        name, fn, cell, kind, collision, family, desc = row[:7]
        extra_in = row[7] if len(row) > 7 else None
        if args.only and args.only.lower() not in name.lower():
            continue
        B = Builder(name)
        fn(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = bounds(B)
        size = mx - mn
        slots = [s for s, *_ in arrs]
        extra = validate_block(B, name, cell, kind, extra_in, problems)
        want_nanite = bool(tris > 2000)
        doc, stats = build_gltf(name, arrs, extras={"family": family, "cell_cm": list(cell), "desc": desc},
                                previews=S.GLTF_PREVIEW, emissives={})
        path = out_dir / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = validate_gltf(path)
        if chk["errors"] or chk["tris"] != tris:
            problems.append(f"{name}: validate {chk['errors']} tris {chk['tris']} vs {tris}")
        entry = {
            "asset": name, "file": f"{name}.gltf", "family": family, "desc": desc, "kind": kind,
            "cell_cm": list(cell), "collision": collision, "nanite_requested": want_nanite,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 2) for v in mn], "max": [round(float(v), 2) for v in mx],
                          "size": [round(float(v), 2) for v in size]},
            "checks": extra,
        }
        manifest["meshes"].append(entry)
        print(f"[block] {name:<28} tris {tris:>5}  slots {len(slots):>2}  bounds ({mn[0]:6.1f},{mn[1]:6.1f},{mn[2]:6.1f})..({mx[0]:6.1f},{mx[1]:6.1f},{mx[2]:6.1f})  nanite={want_nanite}")
    (out_dir / "manifest_blocks.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[block] {len(manifest['meshes'])} blocks in {time.time() - t0:.1f}s -> {out_dir}")
    if problems:
        print("[block] PROBLEMS:")
        for p in problems:
            print("   -", p)
        raise SystemExit(1)
    print("[block] all block validations OK")


if __name__ == "__main__":
    main()
