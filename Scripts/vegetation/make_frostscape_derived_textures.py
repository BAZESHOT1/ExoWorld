#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 2.5 - derived Frostscape vegetation textures for our calm-wind materials.

The user-owned Frostscape pack (Content/Frostscape, read-only) stores its foliage PBR sets as:
  T_<set>_Basecolor (RGB, sRGB, no usable alpha)  +  T_<set>_ORSSA (R = occlusion mask, G = roughness,
  B = thin detail mask, A = opacity mask)  +  T_<set>_Normal  and for bark T_HemlockBark_ORM (R=AO, G=Rough, B=Metal).
Our M_ExoTreeFoliage master expects ONE RGBA base-colour texture (RGB albedo + A opacity mask), a normal map and an
ARM texture (R=AO, G=Roughness, B=Metal=0); M_ExoTreeBark expects D / N / ARM / H.

This script converts the read-only pack textures (exported to PNG first, see below) into derived textures stored
under SourceArt/Vegetation/FrostscapeDerived/ (imported by import_vegetation_assets.py to
/Game/Textures/Vegetation/Frostscape/):
  T_FS_HemlockLeaves_D.png  (RGBA: RGB = T_HemlockLeaves_Basecolor, A = T_HemlockLeaves_ORSSA.A)
  T_FS_HemlockLeaves_N.png  (= T_HemlockLeaves_Normal, 2048)
  T_FS_HemlockLeaves_ARM.png (R = ORSSA.R AO, G = ORSSA.G roughness, B = 0)
  T_FS_HemlockBark_D.png    (= T_HemlockBark_Basecolor RGB)
  T_FS_HemlockBark_N.png    (= T_HemlockBark_Normal)
  T_FS_HemlockBark_ARM.png  (= T_HemlockBark_ORM: R=AO, G=Roughness, B=Metal)
  T_FS_HemlockBark_H.png    (height proxy = ORM.R occlusion, crevices lower -> cavity relief in M_ExoTreeBark)
  T_FS_VegAtlas_D.png       (RGBA: RGB = T_VegAtlas_Basecolor, A = T_VegAtlas_ORSSA.A)  [ferns + bushes leaves]
  T_FS_VegAtlas_N.png       (= T_VegAtlas_Normal)
  T_FS_VegAtlas_ARM.png     (R = ORSSA.R, G = ORSSA.G, B = 0)

How the raw PNG exports are produced (one-off, read-only, Unreal Editor Python):
    tex = unreal.EditorAssetLibrary.load_asset("/Game/Frostscape/Textures/<name>")
    task = unreal.AssetExportTask(); task.set_editor_property("object", tex)
    task.set_editor_property("filename", r"<raw_dir>/<name>.png"); task.set_editor_property("automated", True)
    task.set_editor_property("exporter", unreal.TextureExporterPNG())
    unreal.Exporter.run_asset_export_task(task)
Raw files needed in --raw: T_HemlockLeaves_{Basecolor,Normal,ORSSA}.png, T_HemlockBark_{Basecolor,Normal,ORM}.png,
T_VegAtlas_{Basecolor,Normal,ORSSA}.png.

Usage:
    python Scripts/vegetation/make_frostscape_derived_textures.py --raw <dir with raw PNGs> [--size 2048]
"""
from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent.parent
DEFAULT_OUT = ROOT / "SourceArt" / "Vegetation" / "FrostscapeDerived"
DEFAULT_RAW = DEFAULT_OUT / "Raw"

Image.MAX_IMAGE_PIXELS = None


def load_rgb(raw: Path, name: str) -> Image.Image:
    p = raw / f"{name}.png"
    if not p.is_file():
        raise FileNotFoundError(f"raw Frostscape texture export missing: {p}")
    return Image.open(p).convert("RGB")


def load_rgba(raw: Path, name: str) -> Image.Image:
    p = raw / f"{name}.png"
    if not p.is_file():
        raise FileNotFoundError(f"raw Frostscape texture export missing: {p}")
    return Image.open(p).convert("RGBA")


def save_resized(img: Image.Image, out: Path, name: str, size: int) -> None:
    if img.size != (size, size):
        img = img.resize((size, size), Image.LANCZOS)
    path = out / f"{name}.png"
    img.save(path, optimize=True)
    a = np.asarray(img)
    if a.ndim == 3:
        print(f"{name}.png: {img.size} mode={img.mode} mean={a.reshape(-1, a.shape[2]).mean(axis=0).round(3)} bytes={path.stat().st_size}")
    else:
        print(f"{name}.png: {img.size} mode={img.mode} mean={a.mean().round(3)} bytes={path.stat().st_size}")


def split_rgb_a(rgba: Image.Image):
    return rgba.convert("RGB"), rgba.split()[3]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--raw", default=str(DEFAULT_RAW), help="directory with the raw PNG exports of the Frostscape textures")
    ap.add_argument("--out", default=str(DEFAULT_OUT), help="output directory for the derived textures")
    ap.add_argument("--size", type=int, default=2048, help="output square size (default 2048)")
    args = ap.parse_args()
    raw = Path(args.raw)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    size = int(args.size)

    # ---- Hemlock leaves
    hl_base = load_rgb(raw, "T_HemlockLeaves_Basecolor")
    hl_orssa = load_rgba(raw, "T_HemlockLeaves_ORSSA")
    hl_rgb, hl_a = split_rgb_a(hl_orssa)
    d = Image.merge("RGBA", (*hl_base.split(), hl_a))
    save_resized(d, out, "T_FS_HemlockLeaves_D", size)
    save_resized(load_rgb(raw, "T_HemlockLeaves_Normal"), out, "T_FS_HemlockLeaves_N", size)
    r, g, _b = hl_rgb.split()
    arm = Image.merge("RGB", (r, g, Image.new("L", r.size, 0)))
    save_resized(arm, out, "T_FS_HemlockLeaves_ARM", size)

    # ---- Hemlock bark
    save_resized(load_rgb(raw, "T_HemlockBark_Basecolor"), out, "T_FS_HemlockBark_D", size)
    save_resized(load_rgb(raw, "T_HemlockBark_Normal"), out, "T_FS_HemlockBark_N", size)
    orm = load_rgba(raw, "T_HemlockBark_ORM")
    save_resized(orm.convert("RGB"), out, "T_FS_HemlockBark_ARM", size)
    save_resized(orm.split()[0].convert("L"), out, "T_FS_HemlockBark_H", size)

    # ---- Vegetation atlas (ferns + bushes leaves)
    va_base = load_rgb(raw, "T_VegAtlas_Basecolor")
    va_orssa = load_rgba(raw, "T_VegAtlas_ORSSA")
    va_rgb, va_a = split_rgb_a(va_orssa)
    d = Image.merge("RGBA", (*va_base.split(), va_a))
    save_resized(d, out, "T_FS_VegAtlas_D", size)
    save_resized(load_rgb(raw, "T_VegAtlas_Normal"), out, "T_FS_VegAtlas_N", size)
    r, g, _b = va_rgb.split()
    arm = Image.merge("RGB", (r, g, Image.new("L", r.size, 0)))
    save_resized(arm, out, "T_FS_VegAtlas_ARM", size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
