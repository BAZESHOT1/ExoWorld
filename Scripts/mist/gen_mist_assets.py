# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent FOG) - procedural mist source assets (CC0, deterministic).

Writes:
  SourceArt/Mist/T_MistNoise.png      512x512 linear RGBA tiling cloud noise
                                        R = low-frequency cloud, G = mid detail, B = vertical wisps, A = broad mask
  SourceArt/Mist/SM_MistPuff.gltf     smooth unit puff ellipsoid, authoring radius 50 cm (1 m diameter), origin centred
  SourceArt/Mist/gen_report.json      statistics (tile continuity, vertex/triangle counts)

Pure Python + numpy + Pillow; no external assets. Run:
    python Scripts/mist/gen_mist_assets.py
"""
from __future__ import annotations

import base64
import json
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "SourceArt" / "Mist"

# ---------------------------------------------------------------------------
# 1. Tiling noise texture
# ---------------------------------------------------------------------------
SIZE = 512


def spectral_noise(rng, n, f_lo, f_hi, beta, aniso=(1.0, 1.0), seed_phase=True):
    """Periodic band-limited noise in [0,1] via FFT (tiles exactly by construction)."""
    fy = np.fft.fftfreq(n, d=1.0 / n)  # cycles per tile, -n/2..n/2
    fx = np.fft.rfftfreq(n, d=1.0 / n)  # 0..n/2
    FX, FY = np.meshgrid(fx * aniso[0], fy * aniso[1])
    F = np.sqrt(FX * FX + FY * FY)
    amp = np.zeros_like(F)
    band = (F >= f_lo) & (F <= f_hi)
    amp[band] = np.power(np.maximum(F[band], 1e-6), -beta) * np.exp(-np.square((F[band] - f_lo) / max(f_hi - f_lo, 1e-6) * 1.6))
    # soft band edges (cosine roll-off) to avoid ringing
    amp *= np.clip((F - f_lo * 0.55) / max(f_lo * 0.45, 1e-6), 0.0, 1.0)
    amp *= np.clip((f_hi * 1.25 - F) / max(f_hi * 0.25, 1e-6), 0.0, 1.0)
    phase = rng.uniform(0.0, 2.0 * np.pi, size=(n, len(fx)))
    spec = amp * (np.cos(phase) + 1j * np.sin(phase))
    spec[0, 0] = 0.0
    field = np.fft.irfft2(spec, s=(n, n))
    field -= field.mean()
    field /= max(field.std(), 1e-9)
    # logistic remap -> smooth 0..1 with soft tails
    return (1.0 / (1.0 + np.exp(-1.35 * field))).astype(np.float32)


def build_noise():
    rng = np.random.default_rng(20261229)
    r = spectral_noise(rng, SIZE, 1.5, 9.0, 1.35, aniso=(1.0, 1.0))
    g = spectral_noise(rng, SIZE, 5.0, 28.0, 1.15, aniso=(1.0, 1.0))
    b = spectral_noise(rng, SIZE, 3.0, 18.0, 1.25, aniso=(2.6, 0.55))  # stretched along Y (vertical wisps)
    a = spectral_noise(rng, SIZE, 1.0, 4.0, 1.5, aniso=(1.0, 1.0))
    # normalise each channel to full 0..1 range robustly (percentiles)
    def norm(ch):
        lo, hi = np.percentile(ch, [1.5, 98.5])
        return np.clip((ch - lo) / max(hi - lo, 1e-6), 0.0, 1.0)
    rgba = np.stack([norm(r), norm(g), norm(b), norm(a)], axis=-1)
    img = Image.fromarray((rgba * 255.0 + 0.5).astype(np.uint8), mode="RGBA")
    out = OUT / "T_MistNoise.png"
    img.save(out)

    # tile continuity: wrap-edge difference vs interior neighbour difference (ratio ~1 = seamless)
    def ratio(ch):
        dx_edge = np.abs(ch[:, 0] - ch[:, -1]).mean()
        dx_int = np.abs(ch[:, 1:] - ch[:, :-1]).mean()
        dy_edge = np.abs(ch[0, :] - ch[-1, :]).mean()
        dy_int = np.abs(ch[1:, :] - ch[:-1, :]).mean()
        return float((dx_edge + dy_edge) / max(dx_int + dy_int, 1e-9))
    stats = {name: {"mean": float(rgba[..., i].mean()), "std": float(rgba[..., i].std()), "tile_ratio": ratio(rgba[..., i])}
             for i, name in enumerate(("R", "G", "B", "A"))}
    return stats


# ---------------------------------------------------------------------------
# 2. glTF exporter (same conventions as Scripts/rocks & Scripts/construction)
# ---------------------------------------------------------------------------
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

    # authoring cm (x, y, z) -> glTF m (x, z, y)
    Pg = np.stack([P[:, 0] * 0.01, P[:, 2] * 0.01, P[:, 1] * 0.01], axis=1).astype("<f4")
    Ng = np.stack([N[:, 0], N[:, 2], N[:, 1]], axis=1).astype("<f4")
    UVg = UV.astype("<f4")
    Tw = T[:, [0, 2, 1]]  # swap winding for the mirrored axis mapping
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
        "asset": {"version": "2.0", "generator": "ExoWorld Scripts/mist/gen_mist_assets.py"},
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


def build_puff(radius_cm=50.0, segs=24, rings=14):
    """Smooth UV ellipsoid (sphere radius radius_cm) with outward normals; seam duplicated for clean UVs."""
    P, N, UV = [], [], []
    for i in range(rings + 1):
        v = i / rings
        theta = np.pi * v  # 0 at +Z pole, pi at -Z pole
        st, ct = np.sin(theta), np.cos(theta)
        for j in range(segs + 1):
            u = j / segs
            phi = 2.0 * np.pi * u
            x = st * np.cos(phi)
            y = st * np.sin(phi)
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
            # theta grows from +Z to -Z, phi CCW seen from +Z: outward CCW in authoring (left-handed UE) -> (a, c, b), (b, c, d)
            T.append([a, c, b])
            T.append([b, c, d])
    P = np.array(P, float)
    N = np.array(N, float)
    UV = np.array(UV, float)
    T = np.array(T, int)
    # verify outward orientation: triangle normal dot centroid > 0
    v0, v1, v2 = P[T[:, 0]], P[T[:, 1]], P[T[:, 2]]
    n = np.cross(v1 - v0, v2 - v0)
    cen = (v0 + v1 + v2) / 3.0
    if np.mean(np.sum(n * cen, axis=1)) < 0:
        T = T[:, [0, 2, 1]]
    return P, N, UV, T


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    noise_stats = build_noise()
    P, N, UV, T = build_puff()
    doc, stats = build_gltf("SM_MistPuff", P, N, UV, T, "M_MistSoft", (0.62, 0.74, 0.86))
    path = OUT / "SM_MistPuff.gltf"
    path.write_text(json.dumps(doc), encoding="utf-8")
    # self-check: reload
    raw = base64.b64decode(json.loads(path.read_text(encoding="utf-8"))["buffers"][0]["uri"].split(",", 1)[1])
    report = {
        "generator": "Scripts/mist/gen_mist_assets.py",
        "texture": {"file": "T_MistNoise.png", "size": SIZE, "desk": "R low cloud, G mid detail, B vertical wisps, A broad mask", "channels": noise_stats},
        "mesh": {"file": "SM_MistPuff.gltf", "radius_cm": 50.0, "bounds_cm": [-50, -50, -50, 50, 50, 50],
                 "verts": stats["verts"], "tris": stats["tris"], "material_slot": "M_MistSoft", "buffer_bytes": len(raw)},
    }
    (OUT / "gen_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("MIST_GEN_OK", json.dumps(report["mesh"]), "tile_ratios", {k: round(v["tile_ratio"], 3) for k, v in noise_stats.items()})


if __name__ == "__main__":
    main()
