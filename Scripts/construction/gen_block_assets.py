#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 6.0 (Agent BLOCK-GEN) - procedural meshes for building blocks, plates, doors, garage door,
window, seamless merge tiles and the mechanical device meshes (rotor / piston / hinge).

Reuses the Stage 5 construction primitives (gen_construction_assets.py): authoring cm, +X forward / +Y right / +Z up.
Pivot conventions:
  * cell blocks (merge tiles, plates, frames, window, mech bases): pivot (0,0,0) = min corner of the cell box;
    construction families are authored in 1 m cell units (100 cm per cell; door 1x1x2 = 100x100x200,
    garage 3x1x3 = 300x100x300) and scaled by CellCm/100 in the renderer.
  * door leaves: pivot on the hinge axis at the bottom of the hinge edge (leaf spans +X, Z up).
  * garage leaf: pivot at the block min corner (panel spans X 14..286, Y 42..58, Z 0..282 in block cm).
  * mech heads (rotor head, hinge head): pivot at the joint centre (cell centre 50,50,50 in block space).
  * mech rod: pivot at the rod base (0,0,0), cylinder along +X 0..100 cm.
Writes SourceArt/Construction/Generated/SM_Con_*.gltf + manifest_blocks.json (does not touch other manifests).

Usage: python Scripts/construction/gen_block_assets.py
"""
from __future__ import annotations

import json
import math
import sys
import time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import gen_construction_assets as G  # noqa: E402

ROOT = SCRIPT_DIR.parent.parent
OUT_DIR = ROOT / "SourceArt" / "Construction" / "Generated"

GLASS = "Glass"
MERGE = "Merge"
G.SLOT_PREVIEW.setdefault(GLASS, ((0.45, 0.78, 0.80), 0.0, 0.06))
G.SLOT_PREVIEW[MERGE] = ((0.58, 0.58, 0.58), 0.0, 0.70)

MDARK, MLIGHT, METAL, MORANGE, DEVICE, RUBBER = G.MDARK, G.MLIGHT, G.METAL, G.MORANGE, G.DEVICE, G.RUBBER
WOOD, WFRAME, STONE = G.WOOD, G.WFRAME, G.STONE


def box(B, slot, x0, x1, y0, y1, z0, z1, bevel=0.8):
    G.abox(B, slot, x0, x1, y0, y1, z0, z1, bevel=bevel)


def cy(B, slot, p0, p1, r, sides=16, r1=None):
    G.cyl(B, slot, p0, p1, r, r1, sides=sides)


def ring(B, slot, p0, p1, r_out, r_in, sides=24):
    G.tube(B, slot, p0, p1, r_out, r_in, sides=sides)


def bolt(B, pos, axis, r=2.0, h=1.5, slot=MLIGHT):
    G.bolt(B, pos, axis, r=r, h=h, slot=slot)


# ============================================================================================= merge tiles (FLUSH: bevel 0)
def mesh_merge_cube(B):
    box(B, MERGE, 0, 100, 0, 100, 0, 100, bevel=0.0)


def mesh_merge_wall(B):
    box(B, MERGE, 0, 100, 41, 59, 0, 100, bevel=0.0)


def mesh_merge_plate(B):
    box(B, MERGE, 0, 100, 44, 56, 0, 100, bevel=0.0)


def mesh_merge_floor(B):
    box(B, MERGE, 0, 100, 0, 100, 0, 16, bevel=0.0)


def mesh_merge_ceiling(B):
    box(B, MERGE, 0, 100, 0, 100, 84, 100, bevel=0.0)


# ============================================================================================= plates (preview / frame-stage meshes)
def mesh_plate_wood(B):
    # 12 cm slab (Y 44..56): vertical battens + top/bottom rails + central rail, plank field inset.
    box(B, WFRAME, 0, 6, 44, 56, 0, 100, 0.7)
    box(B, WFRAME, 94, 100, 44, 56, 0, 100, 0.7)
    box(B, WFRAME, 6, 94, 44, 56, 0, 6, 0.7)
    box(B, WFRAME, 6, 94, 44, 56, 94, 100, 0.7)
    box(B, WFRAME, 6, 94, 44, 56, 47, 53, 0.6)
    box(B, WOOD, 6, 94, 45.4, 54.6, 6, 47, 0.6)
    box(B, WOOD, 6, 94, 45.4, 54.6, 53, 94, 0.6)
    for x in (28, 50, 72):
        box(B, MDARK, x - 1.6, x + 1.6, 44.3, 44.9, 48.4, 51.6, 0.4)  # plank bolts on the -Y face


def mesh_plate_stone(B):
    # Dressed masonry slab: 4 protrusion-free STONE border courses (Y 44..56) + recessed field.
    box(B, STONE, 0, 100, 44.6, 55.4, 0, 9, 0.7)
    box(B, STONE, 0, 100, 44.6, 55.4, 91, 100, 0.7)
    box(B, STONE, 0, 9, 44.2, 55.8, 9, 91, 0.7)
    box(B, STONE, 91, 100, 44.2, 55.8, 9, 91, 0.7)
    box(B, STONE, 9, 91, 45.2, 54.8, 9, 91, 0.8)
    # raised centre boss + 4 corner chips for a hand-dressed look
    box(B, STONE, 20, 80, 44.0, 45.4, 20, 80, 0.7)
    box(B, STONE, 20, 80, 54.6, 56.0, 20, 80, 0.7)


def mesh_plate_metal(B):
    # Steel plate: dark frame, metal sheet, two ribs and rivets on both faces.
    box(B, MDARK, 0, 5, 44, 56, 0, 100, 0.6)
    box(B, MDARK, 95, 100, 44, 56, 0, 100, 0.6)
    box(B, MDARK, 5, 95, 44, 56, 0, 5, 0.6)
    box(B, MDARK, 5, 95, 44, 56, 95, 100, 0.6)
    box(B, METAL, 5, 95, 45.8, 54.2, 5, 95, 0.8)
    box(B, METAL, 46, 54, 44.6, 55.4, 5, 95, 0.6)
    for z in (14, 34, 66, 86):
        for y, ax in ((44, (0, -1, 0)), (56, (0, 1, 0))):
            bolt(B, (8, y, z), ax, r=1.5, h=1.0, slot=MDARK)
            bolt(B, (92, y, z), ax, r=1.5, h=1.0, slot=MDARK)


# ============================================================================================= doors
def mesh_door_wood(B):
    # Frame in 100x100x200 cell cm: jambs Y 38..62, header Z 192..200, threshold Z 0..5.
    box(B, WFRAME, 0, 8, 38, 62, 0, 200, 0.9)
    box(B, WFRAME, 92, 100, 38, 62, 0, 200, 0.9)
    box(B, WFRAME, 8, 92, 38, 62, 192, 200, 0.9)
    box(B, WFRAME, 8, 92, 42, 58, 0, 5, 0.6)
    box(B, WOOD, 0, 9, 39.5, 60.5, 20, 68, 0.6)    # jamb shoes (slightly proud of the frame)
    box(B, WOOD, 91, 100, 39.5, 60.5, 20, 68, 0.6)
    box(B, MDARK, 2.5, 6.5, 37.2, 38.2, 140, 150, 0.4)  # hinge straps on the frame face
    box(B, MDARK, 2.5, 6.5, 37.2, 38.2, 40, 50, 0.4)
    box(B, MLIGHT, 8.6, 10.2, 44, 56, 196, 199, 0.4)   # door stop strip under the header


def mesh_door_metal(B):
    box(B, METAL, 0, 8, 38, 62, 0, 200, 1.1)
    box(B, METAL, 92, 100, 38, 62, 0, 200, 1.1)
    box(B, METAL, 8, 92, 38, 62, 192, 200, 1.1)
    box(B, MDARK, 8, 92, 41, 59, 0, 6, 0.7)
    box(B, MORANGE, 8.6, 9.8, 43, 57, 74, 128, 0.5)    # hazard stripes on the inner jamb faces
    box(B, MORANGE, 90.2, 91.4, 43, 57, 74, 128, 0.5)
    box(B, MDARK, 0, 10, 38, 62, 186, 200, 0.8)        # reinforcement corners
    box(B, MDARK, 90, 100, 38, 62, 186, 200, 0.8)
    box(B, MDARK, 0, 10, 38, 62, 0, 14, 0.8)
    box(B, MDARK, 90, 100, 38, 62, 0, 14, 0.8)
    for z in (170, 30):
        bolt(B, (4.5, 36.6, z), (0, -1, 0), r=2.0, h=1.4, slot=MLIGHT)
        bolt(B, (95.5, 36.6, z), (0, -1, 0), r=2.0, h=1.4, slot=MLIGHT)


def _door_handle(B, x, z):
    for y, s in ((3.0, 1.0), (-3.0, -1.0)):
        cy(B, MDARK, (x, y, z), (x, y + 1.6 * s, z), 2.6, sides=14)
        box(B, MLIGHT, x - 11, x + 1.5, min(y + 1.6 * s, y + 3.0 * s), max(y + 1.6 * s, y + 3.0 * s), z - 1.4, z + 1.4, 0.5)


def mesh_door_wood_leaf(B):
    # Pivot at hinge axis bottom; leaf spans X 0..82, Y -3..3, Z 0..186.
    box(B, WOOD, 0, 82, -2.1, 2.1, 0, 186, 0.7)
    box(B, WFRAME, 0, 8, -3, 3, 0, 186, 0.7)
    box(B, WFRAME, 74, 82, -3, 3, 0, 186, 0.7)
    box(B, WFRAME, 8, 74, -3, 3, 0, 9, 0.7)
    box(B, WFRAME, 8, 74, -3, 3, 86, 96, 0.7)
    box(B, WFRAME, 8, 74, -3, 3, 177, 186, 0.7)
    for z in (22.0, 160.0):
        cy(B, MDARK, (1.8, 0, z - 7), (1.8, 0, z + 7), 1.9, sides=12)   # hinge barrels
        box(B, MDARK, 1.0, 9.0, -3.6, -2.9, z - 2.0, z + 2.0, 0.4)      # hinge straps
    _door_handle(B, 66.0, 88.0)


def mesh_door_metal_leaf(B):
    box(B, METAL, 0, 82, -2.4, 2.4, 0, 186, 0.9)
    box(B, MDARK, 0, 5, -3, 3, 0, 186, 0.7)
    box(B, MDARK, 77, 82, -3, 3, 0, 186, 0.7)
    box(B, MDARK, 5, 77, -3, 3, 0, 6, 0.7)
    box(B, MDARK, 5, 77, -3, 3, 180, 186, 0.7)
    box(B, MORANGE, 6, 76, -3, 3, 104, 118, 0.7)       # wrap-around hazard band
    box(B, MDARK, 10, 72, 2.4, 3.0, 14, 98, 0.5)       # pressed panel both faces
    box(B, MDARK, 10, 72, -3.0, -2.4, 14, 98, 0.5)
    for z in (12, 46, 82, 134, 166):
        for y, ax in ((2.4, (0, 1, 0)), (-2.4, (0, -1, 0))):
            bolt(B, (2.5, y, z), ax, r=1.3, h=0.9, slot=MLIGHT)
            bolt(B, (79.5, y, z), ax, r=1.3, h=0.9, slot=MLIGHT)
    for z in (22.0, 160.0):
        cy(B, MDARK, (1.8, 0, z - 7), (1.8, 0, z + 7), 2.1, sides=12)
    _door_handle(B, 66.0, 88.0)


# ============================================================================================= garage door (3x1x3 cells = 300x100x300 cm)
def mesh_garage_door(B):
    # Static frame: side tracks, header box, guide strips, motor + drive shaft, warning stripe.
    box(B, METAL, 0, 14, 38, 62, 0, 282, 1.2)
    box(B, METAL, 286, 300, 38, 62, 0, 282, 1.2)
    box(B, MDARK, 13.2, 15.0, 43, 57, 0, 280, 0.5)     # inner rubber-faced guide strips
    box(B, MDARK, 285.0, 286.8, 43, 57, 0, 280, 0.5)
    box(B, MDARK, 0, 300, 34, 66, 282, 300, 1.6)       # header / drum housing
    box(B, MORANGE, 16, 284, 33.4, 34.4, 287, 295, 0.4)  # orange stripe on the outer header face
    box(B, MORANGE, 16, 284, 65.6, 66.6, 287, 295, 0.4)
    box(B, DEVICE, 256, 284, 38, 62, 262, 282, 1.2)    # drive motor under the header (top right of the opening)
    box(B, MORANGE, 258, 282, 37.2, 38.2, 266, 278, 0.4)
    cy(B, MLIGHT, (20, 50, 272), (256, 50, 272), 3.0, sides=14)   # drive shaft
    for x in (40, 150, 260):
        box(B, MDARK, x - 4, x + 4, 44, 56, 268, 280, 0.5)         # shaft hangers
    for z in (18, 140, 262):
        bolt(B, (7, 36.4, z), (0, -1, 0), r=2.0, h=1.4, slot=MLIGHT)
        bolt(B, (293, 36.4, z), (0, -1, 0), r=2.0, h=1.4, slot=MLIGHT)
    for x in (30, 150, 270):
        bolt(B, (x, 32.8, 291), (0, -1, 0), r=2.4, h=1.6, slot=MLIGHT)


def mesh_garage_door_leaf(B):
    # Pivot at block min corner (0,0,0); 4 sectional panels X 15..285, Y 42.5..57.5, Z 0..280 with ribs, windows, orange band.
    panels = [(0, 68), (71, 137), (140, 206), (209, 280)]
    for z0, z1 in panels:
        box(B, METAL, 15, 285, 42.5, 57.5, z0, z1, 1.2)
        for x in (82, 218):
            box(B, MDARK, x - 2.5, x + 2.5, 42.0, 58.0, z0 + 4, z1 - 4, 0.5)  # vertical stiffeners
    for z0, z1 in ((68, 71), (137, 140), (206, 209)):
        box(B, MDARK, 15, 285, 41.5, 58.5, z0, z1, 0.5)   # hinge seams between sections
    box(B, RUBBER, 15, 285, 42.5, 57.5, 0, 3.5, 0.5)      # bottom seal
    box(B, MORANGE, 15, 285, 41.6, 58.4, 30, 42, 0.6)     # orange hazard band on the bottom section
    # row of 4 glazed portholes in the second section from the top (Z 156..190)
    for x0 in (26, 90, 154, 218):
        for y, ax in ((42.5, (0, -1, 0)), (57.5, (0, 1, 0))):
            box(B, MDARK, x0, x0 + 46, min(y, y - 0.8 * ax[1]), max(y, y - 0.8 * ax[1]), 156, 190, 0.5)
            box(B, GLASS, x0 + 4, x0 + 42, min(y - 0.8 * ax[1], y - 1.5 * ax[1]), max(y - 0.8 * ax[1], y - 1.5 * ax[1]), 160, 186, 0.3)
    box(B, MDARK, 130, 170, 40.2, 42.5, 8, 13, 0.6)       # pull handle on the bottom section
    box(B, MLIGHT, 134, 166, 39.6, 40.4, 9.5, 11.5, 0.4)


# ============================================================================================= window (1x1x1)
def mesh_glass_window(B):
    # Steel frame Y 39..61, glazing Y 46..54, cross mullions, protruding sill Y 36..64.
    box(B, GLASS, 6, 94, 46, 54, 6, 94, 0.8)
    box(B, MDARK, 0, 100, 39, 61, 0, 8, 0.9)
    box(B, MDARK, 0, 100, 39, 61, 92, 100, 0.9)
    box(B, MDARK, 0, 8, 39, 61, 8, 92, 0.9)
    box(B, MDARK, 92, 100, 39, 61, 8, 92, 0.9)
    box(B, MDARK, 46.5, 53.5, 41.5, 58.5, 8, 92, 0.6)     # vertical mullion
    box(B, MDARK, 8, 92, 41.5, 58.5, 46.5, 53.5, 0.6)     # horizontal mullion
    box(B, MLIGHT, 0, 100, 36, 64, 0, 3.6, 0.7)           # sill (proud on both faces)
    box(B, MORANGE, 40, 46, 40.2, 41.8, 47, 53, 0.4)      # latch
    for x in (4, 96):
        bolt(B, (x, 39, 4), (0, -1, 0), r=1.5, h=1.0, slot=MLIGHT)
        bolt(B, (x, 39, 96), (0, -1, 0), r=1.5, h=1.0, slot=MLIGHT)


# ============================================================================================= mech devices (100 cm cell, scale 1)
def mesh_mech_rotor(B):
    # Base housing: back mounting plate + stator drum along +X centred at (x, 50, 50) + fins + cable gland.
    box(B, MDARK, 0, 10, 8, 92, 8, 92, 1.6)
    for y, z in ((16, 16), (84, 16), (16, 84), (84, 84)):
        bolt(B, (10, y, z), (1, 0, 0), r=2.4, h=1.8, slot=MLIGHT)
    cy(B, METAL, (8, 50, 50), (50, 50, 50), 34.0, sides=28)
    ring(B, MDARK, (46, 50, 50), (54, 50, 50), 36.0, 25.0, sides=28)
    ring(B, MORANGE, (22, 50, 50), (30, 50, 50), 35.4, 33.0, sides=28)
    ring(B, MDARK, (12, 50, 50), (18, 50, 50), 36.2, 33.2, sides=28)
    box(B, MDARK, 14, 44, 44, 56, 82, 88, 0.8)     # cooling fins (top/bottom/left/right)
    box(B, MDARK, 14, 44, 44, 56, 12, 18, 0.8)
    box(B, MDARK, 14, 44, 12, 18, 44, 56, 0.8)
    box(B, MDARK, 14, 44, 82, 88, 44, 56, 0.8)
    box(B, DEVICE, 2, 16, 43, 57, 0, 9, 1.0)       # cable gland on the bottom
    cy(B, RUBBER, (9, 50, 2), (9, 50, 8), 3.6, sides=12)
    for i in range(6):                              # stator coil lugs around the back plate
        a = i * math.pi / 3.0 + math.pi / 6.0
        y, z = 50 + 30 * math.cos(a), 50 + 30 * math.sin(a)
        box(B, METAL, 10, 16, y - 4, y + 4, z - 4, z + 4, 0.6)


def mesh_mech_rotor_head(B):
    # Head pivot at the rotor axis centre (0,0,0) = cell centre; spin axis +X.
    cy(B, MDARK, (-14, 0, 0), (0, 0, 0), 20.0, sides=24)
    cy(B, METAL, (0, 0, 0), (14, 0, 0), 27.0, sides=28)
    cy(B, MDARK, (14, 0, 0), (20, 0, 0), 33.0, sides=28)
    cy(B, MLIGHT, (20, 0, 0), (34, 0, 0), 11.0, sides=18, r1=8.0)
    ring(B, MORANGE, (8, 0, 0), (14, 0, 0), 28.6, 26.4, sides=28)
    for i in range(6):
        a = i * math.pi / 3.0
        bolt(B, (20, 25 * math.cos(a), 25 * math.sin(a)), (1, 0, 0), r=2.6, h=2.0, slot=MLIGHT)
    for i in range(3):
        a = i * 2.0 * math.pi / 3.0 + math.pi / 2.0
        cy(B, MLIGHT, (20, 14 * math.cos(a), 14 * math.sin(a)), (27, 14 * math.cos(a), 14 * math.sin(a)), 3.0, sides=12)
    box(B, MDARK, 28, 35, -3, 3, -3, 10, 0.6)      # key on the nose shaft


def mesh_mech_piston(B):
    # Compact actuator housing 0..100; rod port on the +X face centred at (100, 50, 50).
    box(B, METAL, 8, 92, 30, 70, 30, 70, 1.8)
    box(B, MDARK, 0, 10, 24, 76, 24, 76, 1.6)
    box(B, MDARK, 86, 96, 24, 76, 24, 76, 1.6)
    ring(B, MLIGHT, (94, 50, 50), (100, 50, 50), 17.5, 10.5, sides=24)
    cy(B, MDARK, (94.5, 50, 50), (99.5, 50, 50), 10.0, sides=20)
    box(B, MORANGE, 36, 46, 29.2, 70.8, 29.2, 70.8, 0.9)
    for y, z in ((28, 28), (28, 72), (72, 28), (72, 72)):
        cy(B, MLIGHT, (3, y, z), (97, y, z), 2.3, sides=10)  # tie rods
    box(B, MDARK, 0, 8, 12, 24, 40, 60, 1.0)       # rear mounting lugs
    box(B, MDARK, 0, 8, 76, 88, 40, 60, 1.0)
    cy(B, MLIGHT, (4, 10, 50), (4, 24, 50), 2.8, sides=12)
    cy(B, MLIGHT, (4, 76, 50), (4, 90, 50), 2.8, sides=12)
    cy(B, MDARK, (28, 50, 69), (28, 50, 77), 3.6, sides=14)   # hydraulic ports on top
    cy(B, MDARK, (72, 50, 69), (72, 50, 77), 3.6, sides=14)
    cy(B, MORANGE, (28, 50, 76), (28, 50, 79), 4.0, sides=14)
    cy(B, MORANGE, (72, 50, 76), (72, 50, 79), 4.0, sides=14)
    for z in (34, 66):
        bolt(B, (2, 26, z), (1, 0, 0), r=2.0, h=1.4, slot=MLIGHT)
        bolt(B, (2, 74, z), (1, 0, 0), r=2.0, h=1.4, slot=MLIGHT)


def mesh_mech_rod(B):
    # Rod pivot at base (0,0,0); cylinder radius 12 along +X 0..100, Y/Z centred.
    cy(B, MDARK, (0, 0, 0), (15, 0, 0), 17.0, sides=22)
    ring(B, MORANGE, (3, 0, 0), (9, 0, 0), 18.4, 16.6, sides=22)
    cy(B, MLIGHT, (15, 0, 0), (93, 0, 0), 11.0, sides=22)
    ring(B, MDARK, (20, 0, 0), (25, 0, 0), 12.6, 10.8, sides=22)
    box(B, MDARK, 87, 100, -9, 9, -7.5, 7.5, 1.2)
    cy(B, MLIGHT, (94, -10.5, 0), (94, 10.5, 0), 3.4, sides=14)


def mesh_mech_hinge(B):
    # Base: mounting plate (X 0..12) + motor + clevis cheeks with bearing bosses around the pivot (50, y, 50), axis Y.
    box(B, MDARK, 0, 12, 10, 90, 10, 90, 1.6)
    for y, z in ((18, 18), (82, 18), (18, 82), (82, 82)):
        bolt(B, (12, y, z), (1, 0, 0), r=2.4, h=1.8, slot=MLIGHT)
    box(B, METAL, 12, 44, 32, 68, 28, 72, 2.0)
    box(B, MORANGE, 20, 28, 31.2, 68.8, 27.2, 72.8, 0.8)
    box(B, MDARK, 15, 41, 33, 67, 71, 75.5, 0.6)   # cooling fins on the motor top
    box(B, MDARK, 12, 24, 34, 66, 40, 60, 1.0)     # neck brace
    box(B, MDARK, 12, 66, 22, 28, 28, 72, 1.3)     # clevis cheeks
    box(B, MDARK, 12, 66, 72, 78, 28, 72, 1.3)
    cy(B, MLIGHT, (50, 18, 50), (50, 31, 50), 18.5, sides=26)  # bearing bosses on the pivot axis
    cy(B, MLIGHT, (50, 69, 50), (50, 82, 50), 18.5, sides=26)
    cy(B, MDARK, (50, 17.4, 50), (50, 18.6, 50), 8.0, sides=16)
    cy(B, MDARK, (50, 81.4, 50), (50, 82.6, 50), 8.0, sides=16)
    for a in range(4):
        ang = a * math.pi / 2.0 + math.pi / 4.0
        dy, dz = 13.5 * math.cos(ang), 13.5 * math.sin(ang)
        bolt(B, (50 + dz, 18, 50 + dy), (0, -1, 0), r=1.8, h=1.3, slot=MDARK)
        bolt(B, (50 + dz, 82, 50 + dy), (0, 1, 0), r=1.8, h=1.3, slot=MDARK)


def mesh_mech_hinge_head(B):
    # Head pivot at (0,0,0) = cell centre, tilt axis Y, head arm along +X.
    cy(B, METAL, (0, -22, 0), (0, 22, 0), 17.0, sides=26)
    ring(B, MORANGE, (0, -24.5, 0), (0, -21.5, 0), 18.4, 16.4, sides=26)
    ring(B, MORANGE, (0, 21.5, 0), (0, 24.5, 0), 18.4, 16.4, sides=26)
    box(B, METAL, 0, 36, -16, 16, -12, 12, 1.4)
    box(B, MORANGE, 15, 23, -17, 17, -13, 13, 0.7)
    box(B, MDARK, 6, 34, -3, 3, 12, 18, 0.8)       # stiffening ribs
    box(B, MDARK, 6, 34, -3, 3, -18, -12, 0.8)
    box(B, MDARK, 36, 44, -22, 22, -22, 22, 1.3)   # mounting flange
    cy(B, MLIGHT, (44, 0, 0), (52, 0, 0), 7.0, sides=16)
    for sy in (-1, 1):
        for sz in (-1, 1):
            bolt(B, (44, 15 * sy, 15 * sz), (1, 0, 0), r=2.3, h=1.6, slot=MLIGHT)


# (name, fn, size_cm, family, allowed bounds (x0,x1,y0,y1,z0,z1), collision, desc)
MESHES = [
    ("SM_Con_merge_cube", mesh_merge_cube, (100, 100, 100), "merge", (0, 100, 0, 100, 0, 100), "box", "flush 1 m merge cell (cube)"),
    ("SM_Con_merge_wall", mesh_merge_wall, (100, 18, 100), "merge", (0, 100, 41, 59, 0, 100), "box", "flush 18 cm merge wall panel"),
    ("SM_Con_merge_plate", mesh_merge_plate, (100, 12, 100), "merge", (0, 100, 44, 56, 0, 100), "box", "flush 12 cm merge plate panel"),
    ("SM_Con_merge_floor", mesh_merge_floor, (100, 100, 16), "merge", (0, 100, 0, 100, 0, 16), "box", "flush 16 cm merge floor slab"),
    ("SM_Con_merge_ceiling", mesh_merge_ceiling, (100, 100, 16), "merge", (0, 100, 0, 100, 84, 100), "box", "flush 16 cm merge ceiling slab"),
    ("SM_Con_plate_wood", mesh_plate_wood, (100, 12, 100), "block", (0, 100, 44, 56, 0, 100), "box", "wood plate preview (12 cm panel)"),
    ("SM_Con_plate_stone", mesh_plate_stone, (100, 12, 100), "block", (0, 100, 44, 56, 0, 100), "box", "stone plate preview (12 cm panel)"),
    ("SM_Con_plate_metal", mesh_plate_metal, (100, 12, 100), "block", (0, 100, 42.8, 57.2, 0, 100), "box", "metal plate preview (12 cm panel)"),
    ("SM_Con_door_wood", mesh_door_wood, (100, 24, 200), "block", (0, 100, 37, 63, 0, 200), "none", "wood door frame 1x1x2 cells (visual only; leaf carries collision)"),
    ("SM_Con_door_metal", mesh_door_metal, (100, 24, 200), "block", (0, 100, 35.0, 63.0, 0, 200), "none", "metal door frame 1x1x2 cells (visual only; leaf carries collision)"),
    ("SM_Con_door_wood_leaf", mesh_door_wood_leaf, (82, 6, 186), "leaf", (-0.5, 83, -6.2, 6.2, 0, 187), "box", "wood door leaf, pivot at hinge axis bottom (spans +X 0..82, Z 0..186)"),
    ("SM_Con_door_metal_leaf", mesh_door_metal_leaf, (82, 6, 186), "leaf", (-0.5, 83, -6.2, 6.2, 0, 187), "box", "metal door leaf, pivot at hinge axis bottom"),
    ("SM_Con_garage_door", mesh_garage_door, (300, 34, 300), "block", (0, 300, 31.0, 67.0, 0, 300.5), "none", "garage door frame + tracks + drive 3x1x3 cells (visual only)"),
    ("SM_Con_garage_door_leaf", mesh_garage_door_leaf, (272, 18, 282), "leaf", (14, 286, 39.4, 60.6, 0, 282), "box", "garage sectional leaf, pivot at block min corner, spans X 14..286 Z 0..282"),
    ("SM_Con_glass_window", mesh_glass_window, (100, 28, 100), "block", (0, 100, 36, 64, 0, 100), "box", "framed window 1x1x1 (Glass + MetalDark slots)"),
    ("SM_Con_mech_rotor", mesh_mech_rotor, (100, 100, 100), "device", (0, 100, 0, 100, 0, 100), "box", "rotor base housing, cell pivot (0,0,0), head axis +X through (50,50,50)"),
    ("SM_Con_mech_rotor_head", mesh_mech_rotor_head, (50, 70, 70), "device", (-15, 35.5, -34, 34, -34, 34), "box", "rotor head, pivot at (0,0,0) = cell centre, spin axis +X"),
    ("SM_Con_mech_piston", mesh_mech_piston, (100, 100, 100), "device", (0, 100, 0, 100, 0, 100), "box", "piston housing, rod port on +X face at (100,50,50)"),
    ("SM_Con_mech_rod", mesh_mech_rod, (100, 36, 36), "device", (0, 100, -18.5, 18.5, -18.5, 18.5), "box", "piston rod, pivot at base (0,0,0), along +X 0..100 cm, radius 12"),
    ("SM_Con_mech_hinge", mesh_mech_hinge, (100, 100, 100), "device", (0, 100, 9, 91, 9, 91), "box", "hinge base (plate + motor + clevis), pivot at (50,50,50), axis Y"),
    ("SM_Con_mech_hinge_head", mesh_mech_hinge_head, (80, 50, 50), "device", (-18.5, 53, -24.6, 24.6, -24.6, 24.6), "box", "hinge head, pivot at (0,0,0) = cell centre, tilt axis Y, arm +X"),
]


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    manifest = {
        "generator": "gen_block_assets.py",
        "units": "glTF metres, +Y up; authoring cm (x fwd, y right, z up)",
        "meshes": [],
    }
    problems = []
    for name, fn, size, family, fp, collision, desc in MESHES:
        B = G.Builder(name)
        fn(B)
        arrs = B.arrays()
        tris = B.tri_count()
        mn, mx = B.bounds()
        tol = 0.08
        for ax, axn in ((0, "x"), (1, "y"), (2, "z")):
            if mn[ax] < fp[ax * 2] - tol or mx[ax] > fp[ax * 2 + 1] + tol:
                problems.append(f"{name}: {axn} bounds [{mn[ax]:.2f},{mx[ax]:.2f}] outside allowed [{fp[ax * 2]},{fp[ax * 2 + 1]}]")
        slots = [s for s, *_ in arrs]
        doc, stats = G.build_gltf(name, arrs, extras={"family": family, "size_cm": list(size), "scale_mode": "construction" if family in ("block", "merge") else "physical"})
        path = OUT_DIR / f"{name}.gltf"
        path.write_text(json.dumps(doc, separators=(",", ":")), encoding="utf-8")
        chk = G.validate_gltf(path)
        if chk["errors"]:
            problems.append(f"{name}: validate errors {chk['errors']}")
        if chk["tris"] != tris:
            problems.append(f"{name}: tri mismatch {chk['tris']} != {tris}")
        manifest["meshes"].append({
            "asset": name, "file": f"{name}.gltf", "family": family, "desc": desc,
            "size_cm": list(size), "collision": collision, "nanite_requested": False,
            "triangles": tris, "triangles_by_slot": stats, "slots": slots,
            "bounds_cm": {"min": [round(float(v), 3) for v in mn], "max": [round(float(v), 3) for v in mx]},
        })
        print(f"[blocks] {name:<26} tris {tris:>5} slots {slots} bounds ({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f})")
    (OUT_DIR / "manifest_blocks.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    print(f"[blocks] {len(manifest['meshes'])} meshes in {time.time() - t0:.1f}s -> {OUT_DIR}")
    if problems:
        print("[blocks] PROBLEMS:")
        for p in problems:
            print("   -", p)
        sys.exit(2)
    print("[blocks] bounds checks OK")


if __name__ == "__main__":
    main()
