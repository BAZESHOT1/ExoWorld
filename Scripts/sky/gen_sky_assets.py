# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent SKY) - procedural sky source assets (CC0, deterministic).

Writes:
  SourceArt/Sky/T_SkyStars.png     4096x2048 equirectangular RGB star field (Milky Way band, star colours, halos)
  SourceArt/Sky/T_CloudNoise.png   512x512 linear RGBA tiling cloud noise (R low cloud, G mid detail, B wisps, A broad)
  SourceArt/Sky/SM_SkyDome.gltf    UV sphere, authoring radius 100 cm (1 m), origin centred, material slot M_SkyStars
  SourceArt/Sky/SM_FogPuff.gltf    UV ellipsoid, authoring radius 50 cm, origin centred, material slot M_MountainFog
  SourceArt/Sky/gen_report.json    statistics

Pure Python + numpy + Pillow; no external assets. Run:
    python Scripts/sky/gen_sky_assets.py
"""
from __future__ import annotations

import base64
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "SourceArt" / "Sky"

# ===========================================================================
# 1. Star field (equirect 4096x2048; u = lon/(2pi)+0.5, v = 0.5 - lat/pi, top = zenith)
# ===========================================================================
STAR_W, STAR_H = 4096, 2048


def _deposit_star(img, x, y, sigma, flux, color, edge_wrap=True):
    """Additive gaussian PSF at pixel (x, y). Equirect x wraps, y clamps. Kernel is stretched in x by the
    equirect longitude compression (sigma_x = sigma / cos(lat)) so stars stay round on the sky."""
    h, w, _ = img.shape
    lat = (0.5 - (y + 0.5) / h) * math.pi
    coslat = max(math.cos(lat), 0.05)
    sx = sigma / coslat
    sy = sigma
    rx = int(min(max(math.ceil(2.8 * sx), 1), 64))
    ry = int(min(max(math.ceil(2.8 * sy), 1), 8))
    cx = int(math.floor(x))
    cy = int(math.floor(y))
    ys = np.arange(cy - ry, cy + ry + 1)
    valid_y = (ys >= 0) & (ys < h)
    ys = ys[valid_y]
    if ys.size == 0:
        return
    # keep energy roughly independent of the equirect stretch
    energy = flux * sigma / max(sx, 1e-3) * (sigma / max(sy, 1e-6))
    fall_x = np.exp(-0.5 * ((np.arange(cx - rx, cx + rx + 1) - x) / sx) ** 2)
    fall_y = np.exp(-0.5 * ((ys - y) / sy) ** 2)
    k = np.outer(fall_y, fall_x) * energy
    xs = np.arange(cx - rx, cx + rx + 1)
    if edge_wrap:
        xs = xs % w
        for ch in range(3):
            np.add.at(img[:, :, ch], (ys[:, None], xs[None, :]), k * color[ch])
    else:
        valid_x = (xs >= 0) & (xs < w)
        xs = xs[valid_x]
        k = k[:, valid_x]
        for ch in range(3):
            np.add.at(img[:, :, ch], (ys[:, None], xs[None, :]), k * color[ch])


def _star_color(rng, n):
    """Rough blackbody-inspired palette: warm orange giants, white, blue-white stars."""
    t = rng.random(n)
    colors = np.empty((n, 3), np.float32)
    # 0..0.18 warm (1.0, 0.72, 0.48), 0.18..0.5 white-ish (1.0, 0.93, 0.84),
    # 0.5..0.82 neutral (1.0, 0.98, 0.96), 0.82..1 blue-white (0.74, 0.84, 1.0)
    for i in range(n):
        r = t[i]
        if r < 0.16:
            colors[i] = (1.00, 0.70 + 0.12 * rng.random(), 0.46 + 0.16 * rng.random())
        elif r < 0.42:
            colors[i] = (1.00, 0.90 + 0.06 * rng.random(), 0.78 + 0.10 * rng.random())
        elif r < 0.78:
            colors[i] = (1.00, 0.97 + 0.03 * rng.random(), 0.93 + 0.06 * rng.random())
        else:
            colors[i] = (0.72 + 0.10 * rng.random(), 0.83 + 0.08 * rng.random(), 1.00)
    return colors


def _random_dirs(rng, n):
    z = rng.uniform(-1.0, 1.0, n)
    phi = rng.uniform(0.0, 2.0 * math.pi, n)
    s = np.sqrt(np.maximum(1.0 - z * z, 0.0))
    return np.stack([s * np.cos(phi), s * np.sin(phi), z], axis=1)


def _dirs_to_px(d):
    lon = np.arctan2(d[:, 1], d[:, 0])
    lat = np.arcsin(np.clip(d[:, 2], -1.0, 1.0))
    u = (lon / (2.0 * math.pi) + 0.5) % 1.0
    v = 0.5 - lat / math.pi
    return u * STAR_W, v * STAR_H, lat


def build_star_texture():
    rng = np.random.default_rng(20261229)
    img = np.zeros((STAR_H, STAR_W, 3), np.float32)

    # --- Milky Way great-circle band (tilted ~58 deg to the celestial equator) ------------------------------------
    tilt = math.radians(58.0)
    roll = math.radians(25.0)
    # band frame: e1 along the band, e2 across inside the band plane, nb plane normal
    e1 = np.array([math.cos(roll), math.sin(roll), 0.0])
    nb0 = np.array([-math.sin(roll), math.cos(roll), 0.0])
    e2 = np.array([0.0, 0.0, 1.0]) * math.cos(tilt) + nb0 * math.sin(tilt)
    nb = np.cross(e1, e2)
    nb /= np.linalg.norm(nb)

    # --- Haze: per-row chunk evaluation to keep memory low ---------------------------------------------------------
    yy = (np.arange(STAR_H, dtype=np.float32) + 0.5) / STAR_H
    lat_pix = (0.5 - yy) * math.pi  # +pi/2 (top) .. -pi/2
    cos_lat = np.cos(lat_pix)
    sin_lat = np.sin(lat_pix)
    xs = (np.arange(STAR_W, dtype=np.float32) + 0.5) / STAR_W
    lon_pix = (xs - 0.5) * 2.0 * math.pi
    haze = np.zeros((STAR_H, STAR_W), np.float32)
    core_tint = np.zeros((STAR_H, STAR_W), np.float32)
    for y0 in range(0, STAR_H, 128):
        y1 = min(y0 + 128, STAR_H)
        cl = cos_lat[y0:y1, None]
        sl = sin_lat[y0:y1, None]
        dx = cl * np.cos(lon_pix)[None, :]
        dy = cl * np.sin(lon_pix)[None, :]
        dz = np.broadcast_to(sl, dx.shape)
        band_lat = dx * nb[0] + dy * nb[1] + dz * nb[2]  # sin(latitude in band frame)
        band_lon = np.arctan2(dx * e2[0] + dy * e2[1] + dz * e2[2], dx * e1[0] + dy * e1[1] + dz * e1[2])
        # profile: broad band + narrower core; patchy along longitude (sum of a few harmonics + pseudo noise)
        profile = np.exp(-0.5 * (band_lat / 0.16) ** 2) * 0.55 + np.exp(-0.5 * (band_lat / 0.065) ** 2) * 0.45
        patch = (0.55
                 + 0.20 * np.sin(band_lon * 3.0 + 0.7)
                 + 0.14 * np.sin(band_lon * 7.0 + 2.1)
                 + 0.10 * np.sin(band_lon * 13.0 + 0.3)
                 + 0.08 * np.sin(band_lon * 23.0 + 4.0))
        patch = np.clip(patch, 0.12, 1.0)
        # dark dust lane slightly off the mid-plane
        lane = np.exp(-0.5 * ((band_lat - 0.018 * np.sin(band_lon * 5.0)) / 0.035) ** 2) * (0.55 + 0.35 * np.sin(band_lon * 4.0 + 1.1))
        lane = np.clip(lane, 0.0, 0.85)
        haze[y0:y1] = profile * patch * (1.0 - 0.72 * lane)
        core_tint[y0:y1] = np.exp(-0.5 * (band_lat / 0.05) ** 2)
    warm = np.array([1.00, 0.90, 0.80], np.float32)
    cool = np.array([0.78, 0.86, 1.00], np.float32)
    haze_gain = 0.085
    img += (haze[..., None] * ((cool * (1.0 - 0.45 * core_tint[..., None]) + warm * (0.45 * core_tint[..., None])) * haze_gain)).astype(np.float32)

    # --- Field stars ------------------------------------------------------------------------------------------------
    # faint background field (uniform on the sphere)
    n_field = 5200
    d = _random_dirs(rng, n_field)
    cols = _star_color(rng, n_field)
    flux = 0.10 + 0.62 * rng.random(n_field) ** 5.0
    sig = 0.50 + 0.20 * rng.random(n_field)
    px, py, _ = _dirs_to_px(d)
    for i in range(n_field):
        _deposit_star(img, float(px[i]), float(py[i]), float(sig[i]), float(flux[i]), cols[i])

    # bright stars with soft halos
    n_bright = 220
    d = _random_dirs(rng, n_bright)
    cols = _star_color(rng, n_bright)
    flux = 0.55 + 0.45 * rng.random(n_bright)
    px, py, _ = _dirs_to_px(d)
    for i in range(n_bright):
        _deposit_star(img, float(px[i]), float(py[i]), 0.95, float(flux[i]), cols[i])
        _deposit_star(img, float(px[i]), float(py[i]), 3.2, float(flux[i]) * 0.075, cols[i])

    # --- Milky Way star clouds: many faint stars concentrated around the band --------------------------------------
    n_mw = 42000
    lon = rng.uniform(0.0, 2.0 * math.pi, n_mw)
    # gaussian latitude around the band, rejection modulated by longitude patchiness so the band has star clouds/gaps
    glat = rng.normal(0.0, 0.13, n_mw)
    patch_val = 0.55 + 0.22 * np.sin(lon * 3.0 + 0.7) + 0.15 * np.sin(lon * 7.0 + 2.1) + 0.10 * np.sin(lon * 13.0 + 0.3)
    keep = rng.random(n_mw) < np.clip(patch_val, 0.15, 1.0)
    lon = lon[keep]
    glat = glat[keep]
    clat = np.cos(glat)
    d = (np.outer(clat, e1) * np.cos(lon)[:, None] + np.outer(clat, e2) * np.sin(lon)[:, None]
         + np.outer(np.sin(glat), nb))
    d /= np.linalg.norm(d, axis=1, keepdims=True)
    m = d.shape[0]
    cols = _star_color(rng, m)
    flux = 0.045 + 0.22 * rng.random(m) ** 3.0
    sig = 0.42 + 0.16 * rng.random(m)
    px, py, _ = _dirs_to_px(d)
    for i in range(m):
        _deposit_star(img, float(px[i]), float(py[i]), float(sig[i]), float(flux[i]), cols[i])

    # --- A few bright "hero" stars with a wider glow -----------------------------------------------------------------
    heroes = [
        (0.35, 0.22, 1.00, (0.82, 0.90, 1.00)),
        (0.68, 0.31, 0.95, (1.00, 0.93, 0.82)),
        (0.14, 0.58, 0.90, (1.00, 0.80, 0.62)),
        (0.83, 0.66, 0.98, (0.86, 0.92, 1.00)),
        (0.52, 0.44, 0.88, (1.00, 0.97, 0.92)),
    ]
    for (u, v, f, c) in heroes:
        _deposit_star(img, u * STAR_W, v * STAR_H, 1.15, f, np.array(c, np.float32))
        _deposit_star(img, u * STAR_W, v * STAR_H, 4.0, f * 0.10, np.array(c, np.float32))
        _deposit_star(img, u * STAR_W, v * STAR_H, 9.0, f * 0.025, np.array(c, np.float32))

    img = np.clip(img, 0.0, 1.0)
    out = (img * 255.0 + 0.5).astype(np.uint8)
    path = OUT / "T_SkyStars.png"
    Image.fromarray(out, mode="RGB").save(path, optimize=False, compress_level=6)
    stats = {
        "size": [STAR_W, STAR_H],
        "mean_rgb": [float(img[..., c].mean()) for c in range(3)],
        "max_rgb": [float(img[..., c].max()) for c in range(3)],
        "bright_pixels_gt_0_5": int((img.max(axis=-1) > 0.5).sum()),
        "bytes": path.stat().st_size,
    }
    return stats


# ===========================================================================
# 2. Tiling cloud noise texture (for M_MountainFog)
# ===========================================================================
NOISE_SIZE = 512


def spectral_noise(rng, n, f_lo, f_hi, beta, aniso=(1.0, 1.0)):
    """Periodic band-limited noise in [0,1] via FFT (tiles exactly by construction)."""
    fy = np.fft.fftfreq(n, d=1.0 / n)
    fx = np.fft.rfftfreq(n, d=1.0 / n)
    FX, FY = np.meshgrid(fx * aniso[0], fy * aniso[1])
    F = np.sqrt(FX * FX + FY * FY)
    amp = np.zeros_like(F)
    band = (F >= f_lo) & (F <= f_hi)
    amp[band] = np.power(np.maximum(F[band], 1e-6), -beta) * np.exp(-np.square((F[band] - f_lo) / max(f_hi - f_lo, 1e-6) * 1.6))
    amp *= np.clip((F - f_lo * 0.55) / max(f_lo * 0.45, 1e-6), 0.0, 1.0)
    amp *= np.clip((f_hi * 1.25 - F) / max(f_hi * 0.25, 1e-6), 0.0, 1.0)
    phase = rng.uniform(0.0, 2.0 * np.pi, size=(n, len(fx)))
    spec = amp * (np.cos(phase) + 1j * np.sin(phase))
    spec[0, 0] = 0.0
    field = np.fft.irfft2(spec, s=(n, n))
    field -= field.mean()
    field /= max(field.std(), 1e-9)
    return (1.0 / (1.0 + np.exp(-1.35 * field))).astype(np.float32)


def build_cloud_noise():
    rng = np.random.default_rng(55501230)
    r = spectral_noise(rng, NOISE_SIZE, 1.5, 9.0, 1.35, aniso=(1.0, 1.0))
    g = spectral_noise(rng, NOISE_SIZE, 5.0, 28.0, 1.15, aniso=(1.0, 1.0))
    b = spectral_noise(rng, NOISE_SIZE, 3.0, 18.0, 1.25, aniso=(2.6, 0.55))
    a = spectral_noise(rng, NOISE_SIZE, 1.0, 4.0, 1.5, aniso=(1.0, 1.0))

    def norm(ch):
        lo, hi = np.percentile(ch, [1.5, 98.5])
        return np.clip((ch - lo) / max(hi - lo, 1e-6), 0.0, 1.0)

    rgba = np.stack([norm(r), norm(g), norm(b), norm(a)], axis=-1)

    def ratio(ch):
        dx_edge = np.abs(ch[:, 0] - ch[:, -1]).mean()
        dx_int = np.abs(ch[:, 1:] - ch[:, :-1]).mean()
        dy_edge = np.abs(ch[0, :] - ch[-1, :]).mean()
        dy_int = np.abs(ch[1:, :] - ch[:-1, :]).mean()
        return float((dx_edge + dy_edge) / max(dx_int + dy_int, 1e-9))

    Image.fromarray((rgba * 255.0 + 0.5).astype(np.uint8), mode="RGBA").save(OUT / "T_CloudNoise.png")
    return {name: {"mean": float(rgba[..., i].mean()), "std": float(rgba[..., i].std()), "tile_ratio": ratio(rgba[..., i])}
            for i, name in enumerate(("R", "G", "B", "A"))}


# ===========================================================================
# 3. glTF sphere exporter (same conventions as Scripts/mist/gen_mist_assets.py)
# ===========================================================================
COMP_FLOAT, COMP_USHORT = 5126, 5123
TARGET_ARRAY, TARGET_ELEMENT = 34962, 34963


def build_gltf(asset_name, P, N, UV, T, material_name, color):
    buf = bytearray()
    views = []
    accessors = []

    def add_view(data, target):
        while len(buf) % 4:
            buf.append(0)
        off = len(buf)
        buf.extend(data)
        views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data), "target": target})
        return len(views) - 1

    def add_acc(arr, comp, typ, target, minmax=False):
        arr = np.ascontiguousarray(arr)
        v = add_view(arr.tobytes(), target)
        a = {"bufferView": v, "componentType": comp, "count": int(arr.shape[0]), "type": typ}
        if minmax:
            a["min"] = [float(x) for x in arr.min(axis=0)]
            a["max"] = [float(x) for x in arr.max(axis=0)]
        accessors.append(a)
        return len(accessors) - 1

    Pg = np.stack([P[:, 0] * 0.01, P[:, 2] * 0.01, P[:, 1] * 0.01], axis=1).astype("<f4")
    Ng = np.stack([N[:, 0], N[:, 2], N[:, 1]], axis=1).astype("<f4")
    UVg = UV.astype("<f4")
    Tw = T[:, [0, 2, 1]]
    idx = Tw.reshape(-1).astype("<u2")
    attrs = {
        "POSITION": add_acc(Pg, COMP_FLOAT, "VEC3", TARGET_ARRAY, minmax=True),
        "NORMAL": add_acc(Ng, COMP_FLOAT, "VEC3", TARGET_ARRAY),
        "TEXCOORD_0": add_acc(UVg, COMP_FLOAT, "VEC2", TARGET_ARRAY),
    }
    ia = add_acc(idx.reshape(-1, 1), COMP_USHORT, "SCALAR", TARGET_ELEMENT)
    while len(buf) % 4:
        buf.append(0)
    uri = "data:application/octet-stream;base64," + base64.b64encode(bytes(buf)).decode("ascii")
    doc = {
        "asset": {"version": "2.0", "generator": "ExoWorld Scripts/sky/gen_sky_assets.py"},
        "scene": 0,
        "scenes": [{"name": asset_name, "nodes": [0]}],
        "nodes": [{"name": asset_name, "mesh": 0}],
        "meshes": [{"name": asset_name, "primitives": [{"attributes": attrs, "indices": ia, "material": 0, "mode": 4}]}],
        "materials": [{"name": material_name, "doubleSided": True,
                       "pbrMetallicRoughness": {"baseColorFactor": [color[0], color[1], color[2], 1.0],
                                                "metallicFactor": 0.0, "roughnessFactor": 1.0}}],
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(buf), "uri": uri}],
    }
    return doc, {"verts": int(P.shape[0]), "tris": int(Tw.shape[0])}


def build_sphere(radius_cm=100.0, segs=40, rings=20):
    """Smooth UV sphere with outward normals; seam duplicated for clean UVs."""
    P, N, UV = [], [], []
    for i in range(rings + 1):
        v = i / rings
        theta = math.pi * v  # 0 at +Z pole, pi at -Z pole
        st, ct = math.sin(theta), math.cos(theta)
        for j in range(segs + 1):
            u = j / segs
            phi = 2.0 * math.pi * u
            x = st * math.cos(phi)
            y = st * math.sin(phi)
            z = ct
            P.append([x * radius_cm, y * radius_cm, z * radius_cm])
            N.append([x, y, z])
            UV.append([u, v])
    T = []
    row = segs + 1
    for i in range(rings):
        for j in range(segs):
            a = i * row + j
            b = a + 1
            c = a + row
            d = c + 1
            T.append([a, c, b])
            T.append([b, c, d])
    P = np.array(P, float)
    N = np.array(N, float)
    UV = np.array(UV, float)
    T = np.array(T, int)
    v0, v1, v2 = P[T[:, 0]], P[T[:, 1]], P[T[:, 2]]
    n = np.cross(v1 - v0, v2 - v0)
    cen = (v0 + v1 + v2) / 3.0
    if np.mean(np.sum(n * cen, axis=1)) < 0:
        T = T[:, [0, 2, 1]]
    return P, N, UV, T


def build_moon_texture():
    """512x256 equirect lunar albedo (near side centred at u = 0.5): light highlands, dark basaltic maria, craters."""
    rng = np.random.default_rng(77701233)
    W, H = 512, 256
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    u = (xx + 0.5) / W
    v = (yy + 0.5) / H
    # base highlands with low-frequency mottling (sum of sines, periodic in u via 2*pi*k*u)
    base = np.full((H, W), 0.80, np.float32)
    for k in range(1, 10):
        a = rng.uniform(0.012, 0.035)
        kx = int(rng.integers(1, 7))
        ky = int(rng.integers(1, 5))
        base += a * np.sin(2 * np.pi * (kx * u + ky * v * 0.5) + rng.uniform(0, 6.283))
        base += a * 0.6 * np.cos(2 * np.pi * (ky * u - kx * v * 0.5) + rng.uniform(0, 6.283))
    # maria: large dark basalt seas on the near side
    maria = [(0.42, 0.34, 0.085, 0.16, 0.36), (0.50, 0.46, 0.070, 0.13, 0.33), (0.35, 0.50, 0.060, 0.11, 0.30),
             (0.58, 0.30, 0.050, 0.10, 0.32), (0.46, 0.62, 0.050, 0.09, 0.26), (0.64, 0.52, 0.040, 0.08, 0.24),
             (0.28, 0.38, 0.035, 0.07, 0.22), (0.70, 0.40, 0.030, 0.06, 0.20)]
    dark = np.zeros((H, W), np.float32)
    for (cu, cv, ru, rv, depth) in maria:
        # longitude compression near poles is irrelevant here (maria are equatorial)
        d = ((u - cu) / ru) ** 2 + ((v - cv) / rv) ** 2
        blob = np.clip(1.0 - d, 0.0, 1.0)
        dark = np.maximum(dark, smoothstep(0.0, 0.45, blob) * depth)
    tex = base * (1.0 - dark)
    # craters: bright rim + slightly darker floor (small gaussians)
    for _ in range(180):
        cx = rng.uniform(0, W)
        cy = rng.uniform(0, H)
        r = float(np.clip(rng.normal(2.2, 1.6), 0.9, 8.0))
        x0 = int(max(0, cx - 3 * r))
        x1 = int(min(W, cx + 3 * r + 1))
        y0 = int(max(0, cy - 3 * r))
        y1 = int(min(H, cy + 3 * r + 1))
        if x1 <= x0 or y1 <= y0:
            continue
        gx = xx[y0:y1, x0:x1]
        gy = yy[y0:y1, x0:x1]
        dist = np.sqrt((gx - cx) ** 2 + (gy - cy) ** 2)
        rim = np.exp(-0.5 * ((dist - r) / (0.35 * r + 0.4)) ** 2)
        floor = np.clip(1.0 - (dist / max(r, 0.5)) ** 2, 0.0, 1.0)
        amp = float(rng.uniform(0.05, 0.14))
        tex[y0:y1, x0:x1] += rim * amp - floor * amp * 0.45
    # a few bright ray craters (Tycho / Copernicus like)
    for (cu, cv, rad, amp) in [(0.47, 0.74, 5.0, 0.22), (0.31, 0.42, 4.0, 0.18), (0.60, 0.60, 3.5, 0.15)]:
        cx, cy = cu * W, cv * H
        dist = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2)
        tex += np.exp(-0.5 * (dist / rad) ** 2) * amp
        ang = np.arctan2(yy - cy, xx - cx)
        rays = np.clip(np.sin(ang * 7.0 + 0.6) * np.sin(ang * 3.0 + 2.0), 0.0, 1.0)
        tex += rays * np.exp(-dist / (rad * 6.0)) * amp * 0.35
    tex = np.clip(tex, 0.16, 1.0)
    # faint cool/warm tint variation (neutral grey-white moon)
    rgb = np.stack([tex * 0.99, tex * 0.985, tex * 0.96], axis=-1)  # slightly warm-white highlands
    rgb = np.clip(rgb, 0.0, 1.0)
    path = OUT / "T_MoonAlbedo.png"
    Image.fromarray((rgb * 255.0 + 0.5).astype(np.uint8), mode="RGB").save(path)
    return {"size": [W, H], "mean": float(rgb.mean()), "min": float(rgb.min()), "max": float(rgb.max()), "bytes": path.stat().st_size}


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / max(e1 - e0, 1e-6), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    stars = build_star_texture()
    noise = build_cloud_noise()
    moon = build_moon_texture()
    report = {"generator": "Scripts/sky/gen_sky_assets.py", "stars": stars, "cloud_noise": noise, "moon": moon, "meshes": {}}
    specs = [
        ("SM_SkyDome", 100.0, 48, 24, "M_SkyStars", (0.02, 0.02, 0.03)),
        ("SM_FogPuff", 50.0, 20, 12, "M_MountainFog", (0.8, 0.82, 0.85)),
    ]
    for (name, radius, segs, rings, mat, color) in specs:
        P, N, UV, T = build_sphere(radius, segs, rings)
        doc, stats = build_gltf(name, P, N, UV, T, mat, color)
        (OUT / f"{name}.gltf").write_text(json.dumps(doc), encoding="utf-8")
        stats.update({"radius_cm": radius, "material_slot": mat})
        report["meshes"][name] = stats
    (OUT / "gen_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("SKY_GEN_OK", json.dumps({"stars": stars, "meshes": report["meshes"]}))


if __name__ == "__main__":
    main()
