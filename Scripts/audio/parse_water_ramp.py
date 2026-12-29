#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Stage 5.5 QA helper: parse ExoWaterAudioStatus console lines from a QA log into a compact gain-ramp timeline.

Usage: python Scripts/audio/parse_water_ramp.py [Saved/Logs/qa55_audio_water.log]
Writes Saved/AudioStage55/water_ramp_timeline.txt (and prints it).
"""
from __future__ import annotations

import io
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
log_path = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "Saved" / "Logs" / "qa55_audio_water.log"
out_dir = ROOT / "Saved" / "AudioStage55"
out_dir.mkdir(parents=True, exist_ok=True)

VOICE_RE = r"{}\[(on|off) vol ([0-9.]+)/([0-9.]+) gain ([0-9.]+)->([0-9.]+) pitch ([0-9.]+)(?: lpf (\d+)Hz)?\]"

rows = []
for ln in io.open(log_path, encoding="utf-8", errors="ignore"):
    if "[console] pool=" not in ln or "stream[" not in ln:
        continue
    t = ln[1:24]  # 2026.12.29-14.xx.xx:xxx

    def grab(voice: str):
        return re.search(VOICE_RE.format(voice), ln)

    lk, wf, st, uw = grab("lake"), grab("waterfall"), grab("stream"), grab("underwater")
    dm = re.search(r"lake dist=(-?\d+)cm", ln)
    wm = re.search(r"waterfall dist=(-?\d+)cm", ln)
    sm = re.search(r"stream dist=(-?\d+)cm", ln)
    um = re.search(r"underwater=(\d) submersion=(\d+)cm", ln)
    sc = re.search(r"surfaceScale=([0-9.]+)", ln)
    rows.append({
        "time": t,
        "lake_dist": int(dm.group(1)) if dm else None,
        "lake": lk.groups() if lk else None,
        "lake_lpf": (lk.group(7) if lk and lk.group(7) else "-"),
        "waterfall_dist": int(wm.group(1)) if wm else None,
        "waterfall": wf.groups() if wf else None,
        "stream_dist": int(sm.group(1)) if sm else None,
        "stream": st.groups() if st else None,
        "underwater": uw.groups() if uw else None,
        "under": um.group(1) if um else "0",
        "submersion_cm": int(um.group(2)) if um else 0,
        "surface_scale": sc.group(1) if sc else "-",
    })

(out_dir / "water_ramp_rows.json").write_text(json.dumps(rows, indent=1), encoding="utf-8")

lines = ["idx time(UTC)       lakeDist  lakeVol cur/tgt  lakeGain cur->tgt  lpfHz  under sub surf | waterfallDist wfGain cur->tgt wfVol cur/tgt"]
for i, r in enumerate(rows):
    lk, wf = r["lake"], r["waterfall"]
    ls = f"{r['lake_dist']:>7}  {lk[1]}/{lk[2]}  {lk[3]}->{lk[4]}  {r['lake_lpf']:>6}" if lk else "   -"
    ws = f"{r['waterfall_dist'] if r['waterfall_dist'] is not None else -1:>7}  {wf[3]}->{wf[4]}  {wf[1]}/{wf[2]}" if wf else "   -"
    lines.append(f"{i:>3} {r['time'][11:23]}  {ls}    {r['under']} {r['submersion_cm']:>3} {r['surface_scale']:>4} | {ws}")
text = "\n".join(lines)
(out_dir / "water_ramp_timeline.txt").write_text(text + "\n", encoding="utf-8")
print(text)
print(f"\n[{len(rows)} status lines] -> {out_dir / 'water_ramp_timeline.txt'}")
