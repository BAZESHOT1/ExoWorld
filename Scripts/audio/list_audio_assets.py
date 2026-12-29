#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent AUDIO) - UE Python asset listing / verification for /Game/Audio.

Run: .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\audio\\list_audio_assets.py -LogName audio_stage55_list
Writes Saved/AudioStage55/asset_listing.txt (per-folder asset names + counts, SoundWave class + looping flags via load).
"""
from __future__ import annotations

import json
import time
import traceback
from pathlib import Path

import unreal

EAL = unreal.EditorAssetLibrary
FOLDERS = ["/Game/Audio/Water", "/Game/Audio/Trees", "/Game/Audio/Construction", "/Game/Audio/Vegetation"]
LOOP_NAMES = {"S_Water_Frogs"}


def log(msg: str) -> None:
    unreal.log(f"[ExoAudioList] {msg}")
    print(f"[ExoAudioList] {msg}", flush=True)


def run() -> None:
    project_dir = Path(unreal.Paths.project_dir()).resolve()
    out_dir = project_dir / "Saved" / "AudioStage55"
    out_dir.mkdir(parents=True, exist_ok=True)
    lines = []
    summary = {}
    errors = []
    for folder in FOLDERS:
        assets = sorted(EAL.list_assets(folder, recursive=True, include_folder=False))
        names = []
        loops = 0
        non_wave = 0
        for path in assets:
            pkg = path.split(".")[0]
            name = pkg.rsplit("/", 1)[-1]
            obj = EAL.load_asset(pkg)
            if not isinstance(obj, unreal.SoundWave):
                non_wave += 1
                continue
            is_loop = bool(obj.get_editor_property("looping"))
            if is_loop:
                loops += 1
            names.append(name)
            expected_loop = folder == "/Game/Audio/Water" and (name.endswith("_Loop") or name in LOOP_NAMES)
            if is_loop != expected_loop:
                errors.append(f"{pkg}: looping={is_loop} expected {expected_loop}")
        summary[folder] = {"count": len(names), "loops": loops, "non_wave": non_wave, "assets": names}
        lines.append(f"{folder}: {len(names)} SoundWaves (loops={loops}, non-SoundWave={non_wave})")
        for n in names:
            lines.append(f"  {n}")
        log(f"{folder}: {len(names)} SoundWaves (loops={loops})")
    total = sum(v["count"] for v in summary.values())
    lines.append(f"TOTAL: {total} SoundWaves; errors={len(errors)}")
    for e in errors:
        lines.append(f"ERROR: {e}")
    (out_dir / "asset_listing.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    (out_dir / "asset_listing.json").write_text(json.dumps({"summary": summary, "errors": errors, "time": time.strftime("%Y-%m-%d %H:%M:%S")}, indent=1), encoding="utf-8")
    log(f"TOTAL: {total} SoundWaves, errors={len(errors)} -> {out_dir / 'asset_listing.txt'}")
    if errors:
        raise RuntimeError("audio asset listing errors:\n" + "\n".join(errors))


if __name__ == "__main__":
    try:
        run()
    except Exception:  # noqa: BLE001
        unreal.log_error(f"[ExoAudioList] failed:\n{traceback.format_exc()}")
        raise
