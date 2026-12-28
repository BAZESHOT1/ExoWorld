#!/usr/bin/env python3
"""Download the CC0 PBR source maps used by the ExoWorld asset pipeline.

Source: ambientCG (https://ambientcg.com), all assets are CC0 1.0 Universal.
The 2K-JPG archives are downloaded to the system temp directory, only the
needed maps are extracted to SourceArt/Textures/<material>/, and the archives
are deleted afterwards (the repository never stores the large zips).

Run with the legacy Python 3.12 interpreter:
    C:\\Users\\vital\\AppData\\Local\\Programs\\Python\\Python312\\python.exe Scripts/fetch_sourceart.py
"""
from __future__ import annotations

import concurrent.futures
import json
import os
import shutil
import struct
import sys
import tempfile
import time
import urllib.request
import zipfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEST_ROOT = ROOT / "SourceArt" / "Textures"
USER_AGENT = "ExoWorldAssetPipeline/1.0 (CC0 texture fetcher; contact: local project)"

# material key -> ambientCG asset id. Keep in sync with Scripts/import_assets.py.
ASSETS = {
    "soil": "Ground103",       # brown dirt / earth / soil
    "sand": "Ground080",       # bright yellow/tan dune sand
    "stone": "Rock030",        # grey cliff / granite-like rock
    "iron": "Metal055A",       # metallic iron
    "copper": "Metal047B",     # aged warm copper
    "gold": "Metal048C",       # impure rough gold
    "silver": "Metal049A",     # clean silver metal
    "uranium": "Lava001",      # dark basalt with glowing fracture network (recolored to toxic green/yellow)
    "cobalt": "Metal061B",     # cobalt metal
    "philonite": "Onyx006",    # banded crystal/onyx (recolored to exotic purple-magenta)
    "turf": "Grass001",        # dense green lawn/turf (Stage 2.5 green ground layer in M_ExoMaster)
}

# Only these maps are extracted from each zip (originals keep their ambientCG names).
KEEP_TOKENS = (
    "_Color.jpg",
    "_NormalDX.jpg",
    "_Roughness.jpg",
    "_AmbientOcclusion.jpg",
    "_Metalness.jpg",
    "_Displacement.jpg",
)


def http_get(url: str, timeout: int = 120) -> bytes:
    last_err: Exception | None = None
    for attempt in range(4):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return resp.read()
        except Exception as exc:  # noqa: BLE001 - retry any network failure
            last_err = exc
            time.sleep(2.0 * (attempt + 1))
    raise RuntimeError(f"GET failed: {url}: {last_err}")


def fetch_one(material: str, asset_id: str, tmp_dir: Path) -> dict:
    meta_url = f"https://ambientcg.com/api/v2/full_json?id={asset_id}&include=downloadData"
    meta = json.loads(http_get(meta_url, timeout=60).decode("utf-8"))
    entries = meta.get("foundAssets") or []
    if not entries:
        raise RuntimeError(f"ambientCG API returned no asset for {asset_id}")
    info = entries[0]

    download_url = f"https://ambientcg.com/get?file={asset_id}_2K-JPG.zip"
    # Prefer the API-provided download link when present, fall back to the canonical URL.
    try:
        downloads = info["downloadFolders"]["default"]["downloadFiletypeCategories"]["zip"]["downloads"]
        for d in downloads:
            if d.get("attribute") == "2K-JPG":
                download_url = d.get("downloadLink") or download_url
                break
    except Exception:  # noqa: BLE001
        pass

    zip_path = tmp_dir / f"{asset_id}_2K-JPG.zip"
    dest = DEST_ROOT / material
    dest.mkdir(parents=True, exist_ok=True)

    data = http_get(download_url, timeout=300)
    zip_path.write_bytes(data)

    extracted: list[str] = []
    with zipfile.ZipFile(zip_path) as zf:
        for zi in zf.infolist():
            name = os.path.basename(zi.filename)
            if not name.lower().endswith(".jpg"):
                continue
            if not any(name.endswith(tok) for tok in KEEP_TOKENS):
                continue
            target = dest / name
            # Skip identical re-download.
            if not (target.exists() and target.stat().st_size == zi.file_size):
                with zf.open(zi) as src, open(target, "wb") as dst:
                    shutil.copyfileobj(src, dst)
            extracted.append(name)

    zip_path.unlink(missing_ok=True)

    return {
        "material": material,
        "asset_id": asset_id,
        "display_name": info.get("displayName") or asset_id,
        "short_link": info.get("shortLink") or f"https://ambientcg.com/a/{asset_id}",
        "download_url": download_url,
        "tags": info.get("tags", []),
        "maps": sorted(extracted),
    }


def write_white_png(path: Path, size: int = 32) -> None:
    """Create the neutral linear-white texture used for missing AO/Metal maps."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + b"\xff" * (size * 3) for _ in range(size))
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def main() -> int:
    # Optional positional arguments select individual material keys, e.g.:
    #   python Scripts/fetch_sourceart.py turf      (downloads only SourceArt/Textures/turf/)
    # With no arguments every set in ASSETS is (re)fetched. The manifest always keeps all entries.
    requested = [arg for arg in sys.argv[1:] if not arg.startswith("-")]
    unknown = [mat for mat in requested if mat not in ASSETS]
    if unknown:
        print(f"[FAIL] unknown material key(s): {', '.join(unknown)} (known: {', '.join(ASSETS)})", file=sys.stderr)
        return 2
    selected = {mat: ASSETS[mat] for mat in (requested or list(ASSETS))}

    DEST_ROOT.mkdir(parents=True, exist_ok=True)
    tmp_dir = Path(tempfile.mkdtemp(prefix="exo_srcart_"))
    results: list[dict] = []
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=min(4, len(selected))) as pool:
            futs = {pool.submit(fetch_one, mat, aid, tmp_dir): mat for mat, aid in selected.items()}
            for fut in concurrent.futures.as_completed(futs):
                mat = futs[fut]
                try:
                    res = fut.result()
                    results.append(res)
                    print(f"[ok] {mat:<10} {res['asset_id']:<10} maps={len(res['maps'])}: {', '.join(res['maps'])}")
                except Exception as exc:  # noqa: BLE001
                    print(f"[FAIL] {mat}: {exc}", file=sys.stderr)
                    return 1
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)

    # Generated neutral linear-white map (not downloaded): used as Metallic/AO input for
    # materials whose ambientCG set does not ship a Metalness or AmbientOcclusion map.
    write_white_png(DEST_ROOT / "common" / "T_ExoWhite.png")
    print("[ok] common     T_ExoWhite (generated 32x32 linear white)")

    manifest_path = DEST_ROOT / "source_manifest.json"
    existing: dict[str, dict] = {}
    if manifest_path.is_file():
        try:
            old = json.loads(manifest_path.read_text(encoding="utf-8"))
            existing = {entry["material"]: entry for entry in old.get("assets", []) if "material" in entry}
        except Exception as exc:  # noqa: BLE001
            print(f"[warn] could not read existing manifest ({exc}); rebuilding partial manifest", file=sys.stderr)
    for res in results:
        existing[res["material"]] = res

    report = {
        "source": "ambientCG (CC0 1.0 Universal, https://ambientcg.com/license)",
        "assets": sorted(existing.values(), key=lambda r: r["material"]),
        "generated": [{"file": "common/T_ExoWhite.png", "purpose": "linear white default for missing AO/Metalness maps"}],
    }
    manifest_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Wrote {manifest_path} ({len(report['assets'])} assets)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
