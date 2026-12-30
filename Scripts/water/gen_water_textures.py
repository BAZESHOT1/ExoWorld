# -*- coding: utf-8 -*-
"""ExoWorld Stage 3 - procedural CC0 water textures (original work, no external downloads).

Run with the system Python (numpy + Pillow):
    python Scripts/water/gen_water_textures.py

Writes tileable PNGs to SourceArt/Water/:
    T_WaterNormal_A.png  1024x1024 RGB  DirectX-convention normal map, large directional swell/wind waves
    T_WaterNormal_B.png   512x512  RGB  DirectX-convention normal map, finer cross ripples (second layer)
    T_WaterFoam.png      1024x1024 RGBA linear mask pack:
                                       R = cellular foam bubbles (periodic Worley web, 2 scales)
                                       G = flow-aligned foam streaks (anisotropic spectral noise, rank-equalised)
                                       B = soft cloud noise (breakup)
                                       A = caustic-like wisps (thin ridges)
    T_WaterDetail.png     512x512  RGB  linear detail pack: R = low-freq cloud, G = mid-freq noise, B = sparkle

Every map is generated from fixed-seed FFT / sum-of-sines / periodic Worley fields in the frequency domain,
so each tile wraps seamlessly (u, v periodic by construction). These are original procedural textures
released as CC0 (public domain); see SourceArt/Water/README.md.
"""
from __future__ import annotations

import json
import time
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "SourceArt" / "Water"
SEED = 20261228


# ---------------------------------------------------------------------------- helpers
def spectral_noise(n: int, weight_fn, rng, return_grad: bool = False):
    """Periodic Gaussian random field with spectral amplitude weight_fn(KX, KY) (kx, ky in cycles/tile)."""
    k = np.fft.fftfreq(n, d=1.0 / n)
    KX, KY = np.meshgrid(k, k)
    amp = weight_fn(KX, KY).astype(np.float64)
    amp[0, 0] = 0.0
    re = rng.normal(size=(n, n))
    im = rng.normal(size=(n, n))
    spec = (re + 1j * im) * amp
    f = np.fft.ifft2(spec).real
    f = (f - f.mean()) / (f.std() + 1e-12)
    if not return_grad:
        return f
    gx = np.fft.ifft2(1j * 2.0 * np.pi * KX / n * spec).real
    gy = np.fft.ifft2(1j * 2.0 * np.pi * KY / n * spec).real
    # normalise gradients to the std of f
    s = f.std() + 1e-12
    return f, gx / s, gy / s


def rank01(x: np.ndarray) -> np.ndarray:
    """Rank-equalise to a uniform [0, 1] distribution (keeps spatial structure, predictable thresholds)."""
    flat = x.ravel()
    order = np.argsort(flat, kind="stable")
    ranks = np.empty_like(order, dtype=np.float64)
    ranks[order] = np.linspace(0.0, 1.0, flat.size, endpoint=False)
    return ranks.reshape(x.shape)


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def normal_from_grad(gx: np.ndarray, gy: np.ndarray, slope: float, nz: float = 1.0) -> np.ndarray:
    """DirectX-convention tangent-space normal (green down): N = normalize(-dH/du, -dH/dv, nz)."""
    nx = -gx * slope
    ny = -gy * slope
    nzz = np.full_like(nx, nz)
    inv = 1.0 / np.sqrt(nx * nx + ny * ny + nzz * nzz)
    return np.stack([nx * inv, ny * inv, nzz * inv], axis=-1)


def encode_normal(n: np.ndarray) -> np.ndarray:
    return np.clip(n * 0.5 + 0.5, 0.0, 1.0)


def save_png(arr: np.ndarray, path: Path) -> None:
    a = np.clip(arr * 255.0 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(a, mode="RGBA" if a.shape[-1] == 4 else "RGB").save(path, optimize=True)


def periodic_worley(n: int, cells: int, rng) -> tuple[np.ndarray, np.ndarray]:
    """Periodic Worley/cellular noise: returns (F1, F2) in cell units on an n x n grid."""
    jx = rng.uniform(0.12, 0.88, size=(cells, cells))
    jy = rng.uniform(0.12, 0.88, size=(cells, cells))
    u = (np.arange(n) + 0.5) / n * cells
    U, V = np.meshgrid(u, u)
    ci = np.floor(U).astype(np.int32)
    cj = np.floor(V).astype(np.int32)
    f1 = np.full((n, n), 1e9)
    f2 = np.full((n, n), 1e9)
    for dj in (-1, 0, 1):
        for di in (-1, 0, 1):
            ii = ci + di
            jj = cj + dj
            wi = np.mod(ii, cells)
            wj = np.mod(jj, cells)
            px = ii + jx[wj, wi]
            py = jj + jy[wj, wi]
            dx = px - U
            dy = py - V
            d = np.sqrt(dx * dx + dy * dy)
            closer = d < f1
            f2 = np.where(closer, f1, np.minimum(f2, d))
            f1 = np.where(closer, d, f1)
    return f1, f2


# ---------------------------------------------------------------------------- generators
def gen_normal_a(n: int = 1024) -> np.ndarray:
    """Wind sea: sum of integer-wave-vector sines (periodic) with a short-crested spread + smooth spectral chop."""
    rng = np.random.default_rng(SEED + 1)
    h = np.zeros((n, n), dtype=np.float64)
    gx = np.zeros((n, n), dtype=np.float64)
    gy = np.zeros((n, n), dtype=np.float64)
    x = (np.arange(n) + 0.5) / n
    X, Y = np.meshgrid(x, x)
    # 24 swell components, 1..9 cycles/tile: half biased toward the wind axis (+-55 deg), half scattered
    # (short-crested sea) so the tile never reads as a single directional sine pattern.
    comps = []
    for i in range(24):
        if i < 12:
            ang = rng.normal(0.48, 0.85)
        else:
            ang = rng.uniform(0.0, 2.0 * np.pi)
        mag = rng.uniform(1.0, 9.0) if i < 14 else rng.uniform(2.0, 13.0)
        kx = max(1, int(round(abs(np.cos(ang)) * mag)))
        ky = int(round(np.sin(ang) * mag))
        if abs(ky) < 1 and i >= 6:
            ky = 1 if rng.random() > 0.5 else -1
        amp = rng.uniform(0.55, 1.15) / (mag ** 0.80)
        phase = rng.uniform(0.0, 2.0 * np.pi)
        comps.append((kx, ky, amp, phase))
    # de-duplicate wave vectors (sum amplitudes)
    merged: dict[tuple[int, int], list[float]] = {}
    for kx, ky, amp, phase in comps:
        if rng.random() > 0.5:
            ky = -ky if ky != 0 else ky
            phase = -phase + np.pi
        key = (kx, ky)
        if key in merged:
            merged[key][0] += amp
        else:
            merged[key] = [amp, phase]
    for (kx, ky), (amp, phase) in merged.items():
        ph = 2.0 * np.pi * (kx * X + ky * Y) + phase
        h += amp * np.cos(ph)
        s = -amp * 2.0 * np.pi * np.sin(ph)
        gx += s * kx
        gy += s * ky
    # gentle spectral ripple on top (capped high frequency to keep the swell readable)
    rip = spectral_noise(n, lambda KX, KY: np.exp(-((np.sqrt(KX * KX + KY * KY) - 11.0) / 5.0) ** 2), rng, True)
    f, rgx, rgy = rip
    # scale ripple gradient relative to swell slope so ripple adds ~25 % slope noise
    swell_rms = np.sqrt(np.mean(gx * gx + gy * gy)) + 1e-9
    gx += rgx * swell_rms * 0.22
    gy += rgy * swell_rms * 0.22
    # slope: RMS slope ~0.22 (normal tilt ~12.5 deg) -> readable sun glints, still calm for a lake
    target_rms = 0.22
    scaled = np.sqrt(np.mean(gx * gx + gy * gy)) + 1e-9
    s = target_rms / scaled
    normals = normal_from_grad(gx * s, gy * s, 1.0)
    return encode_normal(normals)


def gen_normal_b(n: int = 512) -> np.ndarray:
    """Fine cross ripples / chop: isotropic spectral noise band-limited to ~7..34 cycles/tile."""
    rng = np.random.default_rng(SEED + 2)
    f, gx, gy = spectral_noise(
        n,
        lambda KX, KY: np.exp(-((np.sqrt(KX * KX + KY * KY) - 15.0) / 8.0) ** 2) * (1.0 / (1.0 + (np.sqrt(KX * KX + KY * KY) / 26.0) ** 2)),
        rng,
        True,
    )
    # sharper crests: mild choppiness by warping slope with the height field
    chop = 1.0 + 0.38 * np.clip(f, -1.5, 1.5)
    gx = gx * chop
    gy = gy * chop
    scaled = np.sqrt(np.mean(gx * gx + gy * gy)) + 1e-9
    s = 0.28 / scaled
    normals = normal_from_grad(gx * s, gy * s, 1.0)
    return encode_normal(normals)


def gen_foam(n: int = 1024) -> np.ndarray:
    rng = np.random.default_rng(SEED + 3)
    # R: cellular foam web at three scales (bubbles: bright cell borders) - Stage 5.9 adds a fine scale so
    # whitewater / waterfall foam reads as dense froth instead of large cells.
    f1a, f2a = periodic_worley(n, 11, rng)
    f1b, f2b = periodic_worley(n, 23, rng)
    f1c, f2c = periodic_worley(n, 47, rng)
    web_a = 1.0 - smoothstep(0.0, 0.18, f2a - f1a)
    web_b = 1.0 - smoothstep(0.0, 0.22, f2b - f1b)
    web_c = 1.0 - smoothstep(0.0, 0.26, f2c - f1c)
    # bubble centres: small bright dots inside cells (sparse)
    dot_a = 1.0 - smoothstep(0.08, 0.26, f1a)
    dot_c = 1.0 - smoothstep(0.05, 0.20, f1c)
    # modulate the web by a smooth cloud field so the foam has gaps/clumps
    clump = spectral_noise(n, lambda KX, KY: np.exp(-(np.sqrt(KX * KX + KY * KY) / 5.0) ** 2), rng)
    clump01 = np.clip(0.5 + 0.35 * clump, 0.0, 1.0)
    foam_r = np.clip(web_a * 0.92 + web_b * 0.58 + web_c * 0.34 + dot_a * 0.28 + dot_c * 0.22, 0.0, 1.0)
    foam_r = np.clip((foam_r * (0.42 + 0.80 * clump01) - 0.10) * 1.62, 0.0, 1.0)

    # G: flow streaks - elongated along V (streaky along the flow direction), rank-equalised.
    # Stage 5.9: three streak families (broad, medium, fine) with higher contrast -> crisper whitewater streaks
    # along rapids / chutes and down waterfall faces.
    streaks = spectral_noise(
        n,
        lambda KX, KY: np.exp(-(KY / 1.9) ** 2) * np.exp(-((np.abs(KX) - 16.0) / 9.0) ** 2),
        rng,
    )
    streaks2 = spectral_noise(
        n,
        lambda KX, KY: np.exp(-(KY / 3.4) ** 2) * np.exp(-((np.abs(KX) - 34.0) / 14.0) ** 2),
        rng,
    )
    streaks3 = spectral_noise(
        n,
        lambda KX, KY: np.exp(-(KY / 6.0) ** 2) * np.exp(-((np.abs(KX) - 58.0) / 20.0) ** 2),
        rng,
    )
    streak_mix = rank01(streaks * 0.58 + streaks2 * 0.30 + streaks3 * 0.12)
    foam_g = np.clip(smoothstep(0.36, 0.90, streak_mix) * 0.88 + 0.12 * smoothstep(0.52, 1.0, streak_mix), 0.0, 1.0)

    # B: soft cloud breakup
    cloud = spectral_noise(
        n,
        lambda KX, KY: np.exp(-((np.sqrt(KX * KX + KY * KY) - 4.0) / 5.5) ** 2),
        rng,
    )
    foam_b = rank01(cloud)

    # A: caustic-like wisps (thin bright ridges where a low-freq noise crosses zero, broken by a second field)
    c1 = spectral_noise(n, lambda KX, KY: np.exp(-((np.sqrt(KX * KX + KY * KY) - 6.0) / 4.5) ** 2), rng)
    c2 = spectral_noise(n, lambda KX, KY: np.exp(-((np.sqrt(KX * KX + KY * KY) - 9.0) / 6.0) ** 2), rng)
    ridge = np.clip(1.0 - np.abs(c1) * 2.1, 0.0, 1.0)
    ridge2 = np.clip(1.0 - np.abs(c2) * 2.4, 0.0, 1.0)
    raw_a = (ridge ** 3.0) * 0.9 + (ridge2 ** 3.0) * 0.7
    # smooth percentile stretch (NOT a rank remap: the clipped zeros form a plateau, and argsort tie-breaking
    # by raster order would break vertical wrap periodicity on that plateau).
    lo = float(np.percentile(raw_a, 55.0))
    hi = float(np.percentile(raw_a, 99.7))
    foam_a = np.clip((raw_a - lo) / max(hi - lo, 1e-6), 0.0, 1.0)
    foam_a = smoothstep(0.0, 1.0, foam_a)

    return np.stack([foam_r, foam_g, foam_b, foam_a], axis=-1)


def gen_detail(n: int = 512) -> np.ndarray:
    rng = np.random.default_rng(SEED + 4)
    low = spectral_noise(n, lambda KX, KY: np.exp(-(np.sqrt(KX * KX + KY * KY) / 6.0) ** 2), rng)
    mid = spectral_noise(n, lambda KX, KY: np.exp(-((np.sqrt(KX * KX + KY * KY) - 14.0) / 9.0) ** 2), rng)
    # high-frequency sparkle: nearly white noise, rank-equalised and pushed to sparse peaks
    hi = spectral_noise(n, lambda KX, KY: np.exp(-(np.sqrt(KX * KX + KY * KY) / 40.0) ** 2), rng)
    spark = np.clip((rank01(hi) - 0.72) / 0.28, 0.0, 1.0) ** 2.2
    return np.stack([rank01(low), rank01(mid), spark], axis=-1)


def check_tiling(img: np.ndarray, name: str) -> dict:
    """Edge continuity metric: mean |first - last row/col| vs interior neighbour difference."""
    a = img.astype(np.float64)
    wrap_x = np.mean(np.abs(a[:, 0] - a[:, -1]))
    inner_x = np.mean(np.abs(a[:, 1:] - a[:, :-1]))
    wrap_y = np.mean(np.abs(a[0, :] - a[-1, :]))
    inner_y = np.mean(np.abs(a[1:, :] - a[:-1, :]))
    return {
        "name": name,
        "shape": list(img.shape),
        "seam_vs_inner_x": round(float(wrap_x / (inner_x + 1e-9)), 3),
        "seam_vs_inner_y": round(float(wrap_y / (inner_y + 1e-9)), 3),
        "min": float(img.min()),
        "max": float(img.max()),
        "mean": round(float(img.mean()), 4),
    }


def main() -> None:
    t0 = time.time()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    report = {}

    na = gen_normal_a(1024)
    save_png(na, OUT_DIR / "T_WaterNormal_A.png")
    report["T_WaterNormal_A"] = check_tiling(na, "T_WaterNormal_A")

    nb = gen_normal_b(512)
    save_png(nb, OUT_DIR / "T_WaterNormal_B.png")
    report["T_WaterNormal_B"] = check_tiling(nb, "T_WaterNormal_B")

    foam = gen_foam(1024)
    save_png(foam, OUT_DIR / "T_WaterFoam.png")
    report["T_WaterFoam"] = check_tiling(foam, "T_WaterFoam")

    det = gen_detail(512)
    save_png(det, OUT_DIR / "T_WaterDetail.png")
    report["T_WaterDetail"] = check_tiling(det, "T_WaterDetail")

    report["seconds"] = round(time.time() - t0, 2)
    report["seed"] = SEED
    (OUT_DIR / "gen_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    for k, v in report.items():
        print(k, v)
    print(f"Done in {report['seconds']} s -> {OUT_DIR}")


if __name__ == "__main__":
    main()
