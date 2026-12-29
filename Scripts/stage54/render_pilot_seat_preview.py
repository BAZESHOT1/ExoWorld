#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.4 (Agent ASSETS) - offline QA contact sheet for SM_Con_pilot_seat.

Reuses the Stage 5.2 software rasterizer (Scripts/stage52/render_stage52_preview.py) on the generated glTF
(no UE needed): four orthographic views (front-right, front-left, rear 3/4, side/top) with preview material
colours (emissive LED_Cyan / LED_Orange / LED_Green slots glow).

Writes SourceArt/Stage54/qa_pilot_seat_contact_sheet.png
Usage: python Scripts/stage54/render_pilot_seat_preview.py
"""
from __future__ import annotations

import sys
from pathlib import Path

from PIL import Image, ImageDraw

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
for p in (SCRIPT_DIR, ROOT / "Scripts" / "stage52"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))
import render_stage52_preview as R  # noqa: E402

SRC = ROOT / "SourceArt" / "Stage54"
GLTF = SRC / "SM_Con_pilot_seat.gltf"
OUT = SRC / "qa_pilot_seat_contact_sheet.png"

VIEWS = [
    ("front-right 3/4 (az -32, el 22)", -32.0, 22.0),
    ("front-left 3/4 (az 36, el 20)", 36.0, 20.0),
    ("rear 3/4 (az 148, el 24)", 148.0, 24.0),
    ("side / top (az -78, el 18)", -78.0, 18.0),
]


def main():
    cw, ch = 620, 560
    pad, top = 10, 26
    cols, rows = 2, 2
    W = cols * (cw + pad) + pad
    H = rows * (ch + top + pad) + pad
    sheet = Image.new("RGB", (W, H), (22, 25, 30))
    draw = ImageDraw.Draw(sheet)
    for k, (label, az, el) in enumerate(VIEWS):
        im = R.render_mesh(GLTF, W=cw, H=ch, az=az, el=el, zoom=0.9)
        cx = pad + (k % cols) * (cw + pad)
        cy = pad + (k // cols) * (ch + top + pad)
        sheet.paste(im, (cx, cy + top))
        draw.rectangle([cx, cy + top, cx + cw - 1, cy + top + ch - 1], outline=(58, 66, 78))
        draw.text((cx + 6, cy + 6), f"SM_Con_pilot_seat - {label}", fill=(242, 170, 70))
    sheet.save(OUT)
    print(f"[preview] {OUT} ({sheet.size[0]}x{sheet.size[1]})")


if __name__ == "__main__":
    main()
