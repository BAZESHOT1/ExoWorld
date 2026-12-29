# -*- coding: utf-8 -*-
"""Stage 5.6 LIGHTING measurement: per-screenshot luma / RGB / tint / contrast + night-vs-noon ratio.

Usage: python Scripts/sky/measure_sky_qa.py [dir=Saved/QA/stage55_sky] [prefix=stage56_light]
Prints a markdown table and returns exit code 0 always (report-only)."""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]


def stats(path: Path):
    a = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)
    h = a.shape[0]
    luma = 0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2]
    top = a[: int(h * 0.42)]
    tl = 0.2126 * top[..., 0] + 0.7152 * top[..., 1] + 0.0722 * top[..., 2]
    sky = top[tl > 12] if (tl > 12).sum() > 500 else top  # exclude pure-black pixels from sky colour stats
    red = ((sky[..., 0] > sky[..., 2] + 20) & (sky[..., 0] > sky[..., 1] + 10)).mean() * 100.0 if sky.size else 0.0
    p5, p50, p95 = np.percentile(luma, [5, 50, 95])
    return {
        "rgb": tuple(float(a[..., i].mean()) for i in range(3)),
        "luma": float(luma.mean()),
        "p5": float(p5), "p50": float(p50), "p95": float(p95),
        "contrast_5_95": float(p5 / max(p95, 1e-3)),
        "top_rgb": tuple(float(top[..., i].mean()) for i in range(3)),
        "top_luma": float(tl.mean()),
        "top_red_pct": float(red),
        "nonblack_pct": float((luma > 8).mean() * 100.0),
        "max": float(luma.max()),
    }


def main():
    qa_dir = ROOT / (sys.argv[1] if len(sys.argv) > 1 else "Saved/QA/stage55_sky")
    prefix = sys.argv[2] if len(sys.argv) > 2 else "stage56_light"
    files = sorted(qa_dir.glob(prefix + "*.png"))
    if not files:
        print("no files matching", prefix, "in", qa_dir)
        return
    res = {f.stem: stats(f) for f in files}
    print("| Screenshot | Mean RGB | Mean luma | p5 / p50 / p95 luma | p5/p95 | Top-band RGB | Top luma | Reddish top % | non-black % |")
    print("|---|---|---:|---|---:|---|---:|---:|---:|")
    for k, s in res.items():
        print(f"| {k} | ({s['rgb'][0]:.1f}, {s['rgb'][1]:.1f}, {s['rgb'][2]:.1f}) | **{s['luma']:.1f}** | {s['p5']:.0f} / {s['p50']:.0f} / {s['p95']:.0f} | {s['contrast_5_95']:.2f} | ({s['top_rgb'][0]:.1f}, {s['top_rgb'][1]:.1f}, {s['top_rgb'][2]:.1f}) | {s['top_luma']:.1f} | {s['top_red_pct']:.2f} | {s['nonblack_pct']:.1f} |")
    noon = next((res[k]["luma"] for k in res if "noon_sunlit" in k or k.endswith("_noon")), None)
    if noon:
        print("\nNight / noon mean-luma ratios (noon = %.1f):" % noon)
        for k, s in res.items():
            if "night" in k:
                print(f"  {k}: {s['luma']:.1f} = **{100.0 * s['luma'] / noon:.1f} %** of noon")


if __name__ == "__main__":
    main()
