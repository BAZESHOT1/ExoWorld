#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 2 - vegetation CC0 source asset fetcher (plain Python 3.12 + requests).

Downloads a curated, size-bounded set of CC0 assets into SourceArt/Vegetation/Raw/:

  Poly Haven (CC0, https://polyhaven.com/license) - 1k glTF packages + 1k JPG texture sets / maps
    - shrub_01..04, shrub_sorrel_01, fern_02, nettle_plant -> shrubs / undergrowth (real scanned geometry)
    - grass_medium_02, grass_bermuda_01                    -> grass clumps (real scanned geometry)
    - texture sets: bark_brown_02, pine_bark, bark_willow_02 (bark PBR)
    - maps-only sets (no mesh): fir_tree_01, pine_tree_01, tree_small_02, island_tree_02,
      jacaranda_tree twig/leaf diff+alpha atlases (composed into leaf-card tiles for the procedural
      trees), grass_medium_02 dry_diff
  ambientCG (CC0, https://ambientcg.com/license) - 1K-JPG material zips
    - Bark012 (oak bark), Bark014 (fir bark), Wood095 (light wood for cut notch / chips)

The huge Poly Haven TREE packages (fir_tree_01 ~490 MB, pine_tree_01 ~960 MB glTF, 8-17M tris;
tree_small_02 ~100 MB, jacaranda_tree ~215 MB, island_tree_01/03 66-85 MB) and grass_medium_01
(1.6M tris) are intentionally NOT downloaded as meshes (documented in STAGE_2_ASSET_SOURCES.md);
only their small texture maps are fetched, and Agent 2's procedural glTFs
(Scripts/vegetation/gen_vegetation_meshes.py) provide the tree geometry.

Usage (from anywhere):
  python Scripts/vegetation/fetch_vegetation_assets.py [--force] [--only <asset>] [--dry-run]

Writes SourceArt/Vegetation/Raw/... and SourceArt/Vegetation/source_manifest.json.
Idempotent: files whose md5 matches the API record are skipped.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import sys
import time
import zipfile
from pathlib import Path

import requests

ROOT = Path(__file__).resolve().parents[2]
SOURCE_ROOT = ROOT / "SourceArt" / "Vegetation"
RAW_ROOT = SOURCE_ROOT / "Raw"

PH_API = "https://api.polyhaven.com"
PH_LICENSE_URL = "https://polyhaven.com/license"
ACG_LICENSE_URL = "https://ambientcg.com/license"
ACG_API = "https://ambientcg.com/api/v2/full_json"
ACG_DL = "https://ambientcg.com/get?file={file}"

HEADERS = {"User-Agent": "ExoWorldAssetFetcher/1.0 (Stage 2 vegetation pipeline; CC0 assets)"}

# Poly Haven models: asset id -> resolution (all 1k to keep downloads small and textures game-ready).
# NOTE: no Poly Haven tree *mesh* is downloaded: the real tree glTF packages are 1-17M triangles and
# 46-960 MB each (see STAGE_2_ASSET_SOURCES.md); trees use Agent 2 procedural glTFs textured with Poly
# Haven leaf/twig/bark maps (PH_MAP_SETS below). Shrubs and grass are real Poly Haven scanned meshes.
PH_MODELS = {
    "shrub_01": "1k",
    "shrub_02": "1k",
    "shrub_03": "1k",
    "shrub_04": "1k",
    "shrub_sorrel_01": "1k",
    "fern_02": "1k",
    "nettle_plant": "1k",
    "grass_medium_02": "1k",
    "grass_bermuda_01": "1k",
}

# Individual Poly Haven texture maps (1k jpg) used for foliage cards / bark on procedural trees.
# The huge source models (fir_tree_01 ~490 MB, pine_tree_01 ~960 MB, tree_small_02 ~100 MB,
# jacaranda_tree ~215 MB) are not downloaded; only their small twig/leaf/bark texture maps are.
PH_MAP_SETS = {
    "fir_tree_01": ["twig_diff", "twig_alpha", "twig_nor_gl", "twig_arm", "bark_diff", "bark_nor_gl", "bark_arm"],
    "pine_tree_01": ["twig_diff", "twig_alpha", "twig_nor_gl", "twig_arm", "bark_diff", "bark_nor_gl", "bark_arm"],
    "tree_small_02": ["leaves_diff", "leaves_alpha", "leaves_nor_gl", "leaves_arm"],
    "island_tree_02": ["leaves_diff", "leaves_alpha", "leaves_nor_gl", "leaves_arm"],
    "jacaranda_tree": ["leaves_diff", "leaves_alpha", "leaves_nor_gl", "leaves_arm"],
    "grass_medium_02": ["dry_diff"],
}
PH_MAP_SET_USE = {
    "fir_tree_01": "Needle twig cards + bark (fir, spruce) for procedural conifer meshes.",
    "pine_tree_01": "Pine needle twig cards + bark (pine) for procedural pine meshes.",
    "tree_small_02": "Birch leaf cards (birch) for procedural birch meshes.",
    "island_tree_02": "Broadleaf leaf cards (oak, beech) for procedural broadleaf meshes.",
    "jacaranda_tree": "Alternate broadleaf leaf cards (beech tint variant).",
    "grass_medium_02": "Dry straw diffuse for MI_Grass_grass_dry.",
}

# Poly Haven texture sets (1k jpg): Diffuse, nor_dx, arm, Displacement, Rough, AO.
PH_TEXTURES = {
    "bark_brown_02": ["Diffuse", "nor_dx", "arm", "Displacement"],
    "pine_bark": ["Diffuse", "nor_dx", "arm", "Displacement"],
    "bark_willow_02": ["Diffuse", "nor_dx", "arm", "Displacement"],
}

# ambientCG 1K-JPG zips. Keep only the maps we use.
ACG_MATERIALS = {
    "Bark012": ["Color", "NormalDX", "Roughness", "AmbientOcclusion", "Displacement"],
    "Bark014": ["Color", "NormalDX", "Roughness", "AmbientOcclusion", "Displacement"],
    "Wood095": ["Color", "NormalDX", "Roughness", "AmbientOcclusion", "Displacement"],
}

PH_MODEL_USE = {
    "shrub_01": "Shrub source -> SM_Shrub_shrub_broad_0 (two crossed decimated strips; MI_Foliage_shrub_broad).",
    "shrub_02": "Shrub source -> SM_Shrub_shrub_thicket_0/1 and SM_Shrub_shrub_tall_0/1 (MI_Foliage_shrub_thicket / _tall).",
    "shrub_03": "Shrub source -> SM_Shrub_shrub_low_0 patch and _lod (MI_Foliage_shrub_low).",
    "shrub_04": "Downloaded shrub source (kept as spare; not used by the final 13-species manifest).",
    "shrub_sorrel_01": "Downloaded low flowering undergrowth source (spare; not used by the final manifest).",
    "fern_02": "Fern undergrowth -> SM_Shrub_shrub_low_1 (MI_Foliage_shrub_low_1).",
    "nettle_plant": "Leafy undergrowth clump -> SM_Shrub_shrub_broad_1 (MI_Foliage_shrub_broad_1).",
    "grass_medium_02": "Tall grass clump -> SM_Grass_grass_tall_0/1 and SM_Grass_grass_dry_0/1 (dry_diff texture) + LODs.",
    "grass_bermuda_01": "Meadow grass tufts -> SM_Grass_grass_meadow_0/1 (merged clumps) + _lod.",
}
PH_TEX_USE = {
    "bark_brown_02": "Default / deciduous bark PBR set for M_ExoTreeBark and MI_Bark_* instances.",
    "pine_bark": "Conifer bark PBR set (spruce/fir/pine).",
    "bark_willow_02": "Birch / light-barked species PBR set.",
}
ACG_USE = {
    "Bark012": "Oak/broadleaf bark PBR set (ambientCG) for MI_Bark_oak / MI_Bark_beech.",
    "Bark014": "Fir/conifer bark PBR set (ambientCG) for MI_Bark_fir / MI_Bark_spruce.",
    "Wood095": "Light fresh wood for MI_CutWood (chop notch) and MI_VegetationDebris (wood chips).",
}


def log(msg: str) -> None:
    print(f"[fetch-veg] {msg}", flush=True)


def md5_bytes(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()


def md5_file(path: Path) -> str:
    h = hashlib.md5()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def http_get(url: str, timeout: int = 120, retries: int = 3) -> requests.Response:
    last = None
    for attempt in range(retries):
        try:
            r = requests.get(url, headers=HEADERS, timeout=timeout)
            if r.status_code == 200:
                return r
            last = f"HTTP {r.status_code}"
        except Exception as exc:  # noqa: BLE001
            last = str(exc)
        time.sleep(1.5 * (attempt + 1))
    raise RuntimeError(f"GET {url} failed: {last}")


def download_to(url: str, dest: Path, expected_md5: str | None = None, force: bool = False,
                dry_run: bool = False) -> tuple[int, str]:
    """Download url -> dest. Returns (bytes_written, status). status in {cached, downloaded, dry}."""
    if dest.is_file() and not force:
        if expected_md5 is None or md5_file(dest) == expected_md5:
            return dest.stat().st_size, "cached"
    if dry_run:
        return 0, "dry"
    dest.parent.mkdir(parents=True, exist_ok=True)
    r = http_get(url)
    data = r.content
    if expected_md5 is not None and md5_bytes(data) != expected_md5:
        raise RuntimeError(f"md5 mismatch for {url}: got {md5_bytes(data)} expected {expected_md5}")
    tmp = dest.with_suffix(dest.suffix + ".part")
    tmp.write_bytes(data)
    tmp.replace(dest)
    return len(data), "downloaded"


def test_url(url: str) -> dict:
    try:
        r = requests.get(url, headers=HEADERS, timeout=30, stream=True)
        ok = r.status_code == 200
        snippet = ""
        if ok:
            text = r.raw.read(200000, decode_content=True).decode("utf-8", errors="ignore").lower()
            if "cc0" in text or "creative commons zero" in text or "public domain" in text:
                snippet = "CC0"
        r.close()
        return {"url": url, "http_status": r.status_code, "ok": ok, "mentions": snippet}
    except Exception as exc:  # noqa: BLE001
        return {"url": url, "http_status": None, "ok": False, "error": str(exc)}


# ---------------------------------------------------------------------------
# Poly Haven
# ---------------------------------------------------------------------------

def fetch_polyhaven_model(asset_id: str, res: str, force: bool, dry_run: bool) -> dict:
    info = http_get(f"{PH_API}/info/{asset_id}").json()
    files = http_get(f"{PH_API}/files/{asset_id}").json()
    node = files.get("gltf", {}).get(res, {}).get("gltf")
    if not node:
        raise RuntimeError(f"Poly Haven {asset_id}: no gltf package for {res}")
    asset_dir = RAW_ROOT / asset_id
    entry = {
        "id": asset_id,
        "source": "Poly Haven",
        "type": "model",
        "resolution": res,
        "name": info.get("name", asset_id),
        "authors": info.get("authors", {}),
        "polycount": info.get("polycount"),
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "license_url": PH_LICENSE_URL,
        "asset_url": f"https://polyhaven.com/a/{asset_id}",
        "use": PH_MODEL_USE.get(asset_id, ""),
        "files": [],
        "bytes": 0,
    }
    # Main gltf + included bin/blobs/textures.
    items = [node] + list(node.get("include", {}).values())
    for item in items:
        url = item["url"]
        # Recreate the layout the .gltf expects: <asset>.gltf + <asset>.bin at the asset root and
        # textures/<filename>.jpg next to it (glTF image URIs are "textures/xxx.jpg").
        if "/textures/" in url:
            rel = "textures/" + Path(url).name
        else:
            rel = Path(url).name
        dest = asset_dir / rel
        size, status = download_to(url, dest, item.get("md5"), force, dry_run)
        entry["files"].append({"path": str(dest.relative_to(SOURCE_ROOT)).replace("\\", "/"),
                               "url": url, "md5": item.get("md5"), "bytes_expected": item.get("size"),
                               "status": status})
        entry["bytes"] += size
    # gltf path: the main file is named <id>_<res>.gltf at asset root.
    entry["gltf"] = f"Raw/{asset_id}/{asset_id}_{res}.gltf"
    log(f"Poly Haven model {asset_id} ({res}): {len(entry['files'])} files, {entry['bytes']/1e6:.1f} MB")
    return entry


def dest_name_from_url(url: str) -> str:
    return url.rsplit("/", 1)[-1]


def fetch_polyhaven_texture(asset_id: str, maps: list[str], res: str, force: bool, dry_run: bool) -> dict:
    info = http_get(f"{PH_API}/info/{asset_id}").json()
    files = http_get(f"{PH_API}/files/{asset_id}").json()
    tex_dir = RAW_ROOT / "Textures" / asset_id
    entry = {
        "id": asset_id,
        "source": "Poly Haven",
        "type": "texture",
        "resolution": res,
        "name": info.get("name", asset_id),
        "authors": info.get("authors", {}),
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "license_url": PH_LICENSE_URL,
        "asset_url": f"https://polyhaven.com/a/{asset_id}",
        "use": PH_TEX_USE.get(asset_id, ""),
        "files": [],
        "bytes": 0,
    }
    for map_name in maps:
        node = files.get(map_name, {}).get(res, {}).get("jpg")
        if not node:
            log(f"  WARN: {asset_id} has no {map_name} jpg @ {res}; skipping")
            continue
        dest = tex_dir / f"{asset_id}_{map_name}_{res}.jpg"
        size, status = download_to(node["url"], dest, node.get("md5"), force, dry_run)
        entry["files"].append({"path": str(dest.relative_to(SOURCE_ROOT)).replace("\\", "/"),
                               "url": node["url"], "md5": node.get("md5"), "status": status})
        entry["bytes"] += size
    log(f"Poly Haven texture {asset_id} ({res}): {len(entry['files'])} maps, {entry['bytes']/1e6:.1f} MB")
    return entry


def fetch_polyhaven_maps(asset_id: str, maps: list[str], res: str, force: bool, dry_run: bool) -> dict:
    """Downloads individual 1k JPG maps of a Poly Haven asset (texture maps without the mesh)."""
    info = http_get(f"{PH_API}/info/{asset_id}").json()
    files = http_get(f"{PH_API}/files/{asset_id}").json()
    out_dir = RAW_ROOT / asset_id / "maps"
    entry = {
        "id": f"{asset_id}__maps",
        "source": "Poly Haven",
        "type": "texture_maps",
        "resolution": res,
        "name": f"{info.get('name', asset_id)} (maps only)",
        "authors": info.get("authors", {}),
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "license_url": PH_LICENSE_URL,
        "asset_url": f"https://polyhaven.com/a/{asset_id}",
        "use": PH_MAP_SET_USE.get(asset_id, ""),
        "files": [],
        "bytes": 0,
    }
    for map_name in maps:
        node = files.get(map_name, {}).get(res, {}).get("jpg")
        if not node:
            log(f"  WARN: {asset_id} has no map {map_name} jpg @ {res}; skipping")
            continue
        dest = out_dir / f"{asset_id}_{map_name}_{res}.jpg"
        size, status = download_to(node["url"], dest, node.get("md5"), force, dry_run)
        entry["files"].append({"path": str(dest.relative_to(SOURCE_ROOT)).replace("\\", "/"),
                               "url": node["url"], "md5": node.get("md5"), "status": status})
        entry["bytes"] += size
    log(f"Poly Haven maps {asset_id} ({res}): {len(entry['files'])} maps, {entry['bytes']/1e6:.2f} MB")
    return entry


# ---------------------------------------------------------------------------
# ambientCG
# ---------------------------------------------------------------------------

def fetch_ambientcg_material(asset_id: str, res: str, keep_maps: list[str], force: bool, dry_run: bool) -> dict:
    asset_info = {}
    try:
        r = http_get(f"{ACG_API}?type=Material&id={asset_id}&include=downloadData")
        found = r.json().get("foundAssets", [])
        if found:
            asset_info = found[0]
    except Exception as exc:  # noqa: BLE001
        log(f"  ambientCG info lookup failed for {asset_id}: {exc}")

    zip_name = f"{asset_id}_{res}-JPG.zip"
    zip_url = ACG_DL.format(file=zip_name)
    zip_path = RAW_ROOT / "Textures" / "_zips" / zip_name
    tex_dir = RAW_ROOT / "Textures" / asset_id
    entry = {
        "id": asset_id,
        "source": "ambientCG",
        "type": "texture",
        "resolution": res,
        "name": asset_info.get("displayName", asset_id),
        "authors": {"ambientCG": "ambientCG.com"},
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "license_url": ACG_LICENSE_URL,
        "asset_url": f"https://ambientcg.com/view?id={asset_id}",
        "use": ACG_USE.get(asset_id, ""),
        "files": [],
        "bytes": 0,
    }
    _, status = download_to(zip_url, zip_path, None, force, dry_run)
    if dry_run:
        log(f"ambientCG {asset_id}: would download {zip_url}")
        return entry
    with zipfile.ZipFile(zip_path) as zf:
        names = zf.namelist()
        for map_name in keep_maps:
            tok = f"_{map_name}.jpg"
            matches = [n for n in names if n.endswith(tok)]
            if not matches:
                log(f"  WARN: {asset_id}: map {map_name} not in zip")
                continue
            data = zf.read(matches[0])
            dest = tex_dir / f"{asset_id}_{map_name}.jpg"
            if not dest.is_file() or force or dest.stat().st_size != len(data):
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
            entry["files"].append({"path": str(dest.relative_to(SOURCE_ROOT)).replace("\\", "/"),
                                   "url": zip_url, "zip_entry": matches[0], "status": status})
            entry["bytes"] += len(data)
    # The zip is only an intermediate container; drop it so Raw/ stays small.
    try:
        zip_path.unlink()
        if zip_path.parent.is_dir() and not any(zip_path.parent.iterdir()):
            zip_path.parent.rmdir()
    except OSError:
        pass
    log(f"ambientCG {asset_id} ({res}): {len(entry['files'])} maps, {entry['bytes']/1e6:.1f} MB")
    return entry


def zip_status(p: Path) -> str:
    return f"{p.stat().st_size/1e6:.1f} MB" if p.is_file() else "missing"


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true", help="re-download even if md5 matches")
    ap.add_argument("--only", default="", help="comma separated asset ids")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--skip-models", action="store_true")
    args = ap.parse_args()
    only = {s.strip() for s in args.only.split(",") if s.strip()}

    t0 = time.time()
    RAW_ROOT.mkdir(parents=True, exist_ok=True)
    SOURCE_ROOT.mkdir(parents=True, exist_ok=True)

    manifest_path = SOURCE_ROOT / "source_manifest.json"
    manifest = {"schema": 1, "generated_by": "Scripts/vegetation/fetch_vegetation_assets.py",
                "license_test": {}, "assets": []}
    if manifest_path.is_file() and not args.force:
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception:  # noqa: BLE001
            pass

    log("Testing license URLs ...")
    lic = {u: test_url(u) for u in (PH_LICENSE_URL, ACG_LICENSE_URL)}
    manifest["license_test"] = lic
    for u, r in lic.items():
        log(f"  {u}: HTTP {r.get('http_status')} ok={r.get('ok')} mentions={r.get('mentions')!r}")

    entries: list[dict] = []
    if not args.skip_models:
        for aid, res in PH_MODELS.items():
            if only and aid not in only:
                continue
            try:
                entries.append(fetch_polyhaven_model(aid, res, args.force, args.dry_run))
            except Exception as exc:  # noqa: BLE001
                log(f"ERROR: model {aid} failed: {exc}")

    for aid, maps in PH_TEXTURES.items():
        if only and aid not in only:
            continue
        try:
            entries.append(fetch_polyhaven_texture(aid, maps, "1k", args.force, args.dry_run))
        except Exception as exc:  # noqa: BLE001
            log(f"ERROR: texture {aid} failed: {exc}")

    for aid, maps in PH_MAP_SETS.items():
        if only and aid not in only and f"{aid}__maps" not in only:
            continue
        try:
            entries.append(fetch_polyhaven_maps(aid, maps, "1k", args.force, args.dry_run))
        except Exception as exc:  # noqa: BLE001
            log(f"ERROR: maps {aid} failed: {exc}")

    for aid, keep in ACG_MATERIALS.items():
        if only and aid not in only:
            continue
        try:
            entries.append(fetch_ambientcg_material(aid, "1K", keep, args.force, args.dry_run))
        except Exception as exc:  # noqa: BLE001
            log(f"ERROR: ambientCG {aid} failed: {exc}")

    # Merge with previous manifest entries (so --only runs keep the rest).
    old = {a["id"]: a for a in manifest.get("assets", [])}
    for e in entries:
        old[e["id"]] = e
    manifest["assets"] = [old[k] for k in sorted(old.keys())]
    manifest["total_bytes"] = sum(a.get("bytes", 0) for a in manifest["assets"])

    if not args.dry_run:
        manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")

    total_raw = sum(p.stat().st_size for p in RAW_ROOT.rglob("*") if p.is_file())
    log(f"Done in {time.time()-t0:.1f}s. Raw dir total on disk: {total_raw/1e6:.1f} MB "
        f"({len(list(RAW_ROOT.rglob('*')))} entries). Manifest: {manifest_path}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        sys.exit(1)
