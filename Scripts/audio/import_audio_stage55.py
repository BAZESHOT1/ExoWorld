#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent AUDIO) - import all Stage 5.5 audio WAVs into UE as SoundWave assets.

Sources (CC0, original numpy synthesis, read from SourceArt):
  SourceArt/Water/Audio/*.wav          -> /Game/Audio/Water/<name>          (10; loops = *_Loop + S_Water_Frogs)
  SourceArt/Trees/Audio/*.wav          -> /Game/Audio/Trees/<name>          (20; one-shots)
  SourceArt/Construction/Audio/*.wav   -> /Game/Audio/Construction/<name>   (47; one-shots)
  SourceArt/Vegetation/Audio/*.wav     -> /Game/Audio/Vegetation/<name>     (15 legacy names refreshed; one-shots)

Every asset is deleted and re-imported (so looping flags are re-applied cleanly), flagged, saved, reloaded
and verified; afterwards the asset registry is queried for every expected package. Writes a JSON report to
Saved/AudioStage55/import_report.json and logs a [ExoAudioImport] summary (errors=0 on success).

Run (headless editor commandlet):
  .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\audio\\import_audio_stage55.py -LogName audio_stage55_import
"""
from __future__ import annotations

import json
import time
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()

ERRORS: list[str] = []
WARNINGS: list[str] = []
REPORT: dict = {"sets": {}, "errors": [], "warnings": []}

SETS = [
    {"key": "Water", "src": ("SourceArt", "Water", "Audio"), "dest": "/Game/Audio/Water", "loop_suffixes": ["_Loop"], "loop_exact": ["S_Water_Frogs"]},
    {"key": "Trees", "src": ("SourceArt", "Trees", "Audio"), "dest": "/Game/Audio/Trees", "loop_suffixes": [], "loop_exact": []},
    {"key": "Construction", "src": ("SourceArt", "Construction", "Audio"), "dest": "/Game/Audio/Construction", "loop_suffixes": [], "loop_exact": []},
    {"key": "Vegetation", "src": ("SourceArt", "Vegetation", "Audio"), "dest": "/Game/Audio/Vegetation", "loop_suffixes": [], "loop_exact": []},
]


def log(msg: str) -> None:
    unreal.log(f"[ExoAudioImport] {msg}")
    print(f"[ExoAudioImport] {msg}", flush=True)


def warn(msg: str) -> None:
    WARNINGS.append(msg)
    unreal.log_warning(f"[ExoAudioImport] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoAudioImport] {msg}")


def get_prop(obj, name: str, default=None):
    try:
        return obj.get_editor_property(name)
    except Exception:  # noqa: BLE001
        return default


def want_loop(name: str, cfg: dict) -> bool:
    return name in cfg["loop_exact"] or any(name.endswith(s) for s in cfg["loop_suffixes"])


def import_one(wav: Path, dest_dir: str, want_loop_flag: bool) -> dict | None:
    name = wav.stem
    asset_path = f"{dest_dir}/{name}"
    try:
        if EAL.does_asset_exist(asset_path):
            try:
                EAL.delete_asset(asset_path)
            except Exception as exc:  # noqa: BLE001
                warn(f"{name}: could not delete old asset before re-import: {exc}")

        task = unreal.AssetImportTask()
        task.set_editor_property("filename", str(wav))
        task.set_editor_property("destination_path", dest_dir)
        task.set_editor_property("destination_name", name)
        task.set_editor_property("automated", True)
        task.set_editor_property("replace_existing", True)
        task.set_editor_property("replace_existing_settings", True)
        task.set_editor_property("save", False)
        try:
            task.set_editor_property("async_", False)
        except Exception:  # noqa: BLE001
            pass
        ASSET_TOOLS.import_asset_tasks([task])

        sw = EAL.load_asset(asset_path)
        if sw is None or not isinstance(sw, unreal.SoundWave):
            raise RuntimeError(f"import did not produce a SoundWave at {asset_path}")
        sw.set_editor_property("looping", bool(want_loop_flag))
        try:
            sw.set_editor_property("sound_group", unreal.SoundGroup.SG_Default)
        except Exception:  # noqa: BLE001
            pass
        if not EAL.save_loaded_asset(sw, only_if_is_dirty=False):
            raise RuntimeError("save_loaded_asset failed")

        sw2 = EAL.load_asset(asset_path)
        if sw2 is None:
            raise RuntimeError("reload after save failed")
        loop_saved = bool(get_prop(sw2, "looping", None))
        dur = get_prop(sw2, "duration", None)
        sr = get_prop(sw2, "sample_rate", None)
        ch = get_prop(sw2, "num_channels", None)
        if loop_saved != want_loop_flag:
            raise RuntimeError(f"looping flag mismatch after save: got {loop_saved}, expected {want_loop_flag}")
        entry = {
            "name": name, "wav": str(wav), "path": f"{asset_path}.{name}", "loop": loop_saved,
            "duration_s": round(float(dur), 3) if dur is not None else None,
            "sample_rate": int(sr) if sr is not None else None,
            "channels": int(ch) if ch is not None else None,
            "wav_bytes": wav.stat().st_size, "registry_count": 0,
        }
        return entry
    except Exception as exc:  # noqa: BLE001
        error(f"sound {name} ({dest_dir}) import failed: {exc}")
        return None


def run() -> None:
    t0 = time.time()
    log("=== ExoWorld Stage 5.5 audio import: START ===")
    project_dir = Path(unreal.Paths.project_dir()).resolve()
    log(f"Project: {project_dir}")
    log(f"Engine : {unreal.SystemLibrary.get_engine_version()}")
    registry = unreal.AssetRegistryHelpers.get_asset_registry()
    total_expected = 0
    total_imported = 0

    for cfg in SETS:
        key = cfg["key"]
        dest = cfg["dest"]
        src_root = project_dir.joinpath(*cfg["src"])
        set_report = {"src": str(src_root), "dest": dest, "sounds": [], "expected": 0, "missing_src": []}
        log(f"--- {key}: {src_root} -> {dest}")
        if not src_root.is_dir():
            error(f"{key}: missing source directory {src_root}")
            REPORT["sets"][key] = set_report
            continue
        manifest_path = src_root / "audio_manifest.json"
        expected: list[str] = []
        if manifest_path.is_file():
            try:
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                expected = [e["name"] for e in manifest.get("sounds", [])]
            except Exception as exc:  # noqa: BLE001
                warn(f"{key}: could not read manifest: {exc}")
        wavs = sorted(src_root.glob("*.wav"))
        if expected:
            wav_names = {w.stem for w in wavs}
            missing = [n for n in expected if n not in wav_names]
            if missing:
                error(f"{key}: manifest lists sounds with no WAV: {missing}")
                set_report["missing_src"] = missing
        if not wavs:
            error(f"{key}: no WAV files in {src_root}")
            REPORT["sets"][key] = set_report
            continue
        set_report["expected"] = len(expected) if expected else len(wavs)
        total_expected += set_report["expected"]

        if not EAL.does_directory_exist(dest):
            try:
                EAL.make_directory(dest)
            except Exception as exc:  # noqa: BLE001
                warn(f"make_directory({dest}) failed (continuing): {exc}")

        for wav in wavs:
            loop_flag = want_loop(wav.stem, cfg)
            entry = import_one(wav, dest, loop_flag)
            if entry is not None:
                pkg = f"{dest}/{entry['name']}"
                assets = registry.get_assets_by_package_name(pkg, include_only_on_disk_assets=False)
                entry["registry_count"] = len(assets)
                if len(assets) < 1:
                    error(f"{pkg} not found in asset registry after import")
                set_report["sounds"].append(entry)
                log(f"sound {entry['name']:<28} loop={str(entry['loop']):<5} dur={entry['duration_s']}s "
                    f"sr={entry['sample_rate']} ch={entry['channels']} -> {entry['path']}")

        # Directory listing via the editor asset library (independent of the manifest).
        try:
            listed = sorted(EAL.list_assets(dest, recursive=False, include_folder=False))
            set_report["listed_in_editor"] = len(listed)
        except Exception as exc:  # noqa: BLE001
            warn(f"{key}: list_assets failed: {exc}")
            set_report["listed_in_editor"] = -1

        total_imported += len(set_report["sounds"])
        if len(set_report["sounds"]) != set_report["expected"]:
            error(f"{key}: expected {set_report['expected']} SoundWaves, imported {len(set_report['sounds'])}")
        log(f"{key}: imported {len(set_report['sounds'])}/{set_report['expected']} (editor list count {set_report.get('listed_in_editor')})")
        REPORT["sets"][key] = set_report

    log("---------- Stage 5.5 audio import summary ----------")
    for key, s in REPORT["sets"].items():
        loops = sum(1 for e in s["sounds"] if e["loop"])
        log(f"  {key:<13} imported {len(s['sounds']):>2}/{s['expected']:<2} loops={loops} listed={s.get('listed_in_editor')} -> {s['dest']}")
    log(f"TOTAL SoundWaves imported: {total_imported}/{total_expected}")

    REPORT["errors"] = list(ERRORS)
    REPORT["warnings"] = list(WARNINGS)
    REPORT["elapsed_s"] = round(time.time() - t0, 1)
    out_dir = project_dir / "Saved" / "AudioStage55"
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "import_report.json").write_text(json.dumps(REPORT, indent=2), encoding="utf-8")
    log(f"=== ExoWorld Stage 5.5 audio import: DONE in {time.time() - t0:.1f}s "
        f"(imported={total_imported}, errors={len(ERRORS)}, warnings={len(WARNINGS)}) ===")
    if ERRORS:
        raise RuntimeError("Stage 5.5 audio import finished with errors:\n" + "\n".join(ERRORS))


if __name__ == "__main__":
    try:
        run()
    except Exception:  # noqa: BLE001
        unreal.log_error(f"[ExoAudioImport] Import failed:\n{traceback.format_exc()}")
        raise
