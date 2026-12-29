#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent AUDIO) - numeric QA of the audio changes (no listening required).

Prints / saves (Saved/AudioStage55/analysis.txt):
  * water loops: Stage 3 manifest vs Stage 5.5 manifest (RMS, peak, spectrum bands, centroid, loop seam health)
  * tree / shrub: Stage 2 vegetation manifest vs Stage 5.5 (Trees + refreshed Vegetation)
  * construction: Stage 5.5 manifest summary (per material/stage/variant peak, RMS, centroid)
  * runtime gain math mirrors: smootherstep distance gain curves, exponential gain envelope ramp tables,
    distance low-pass cutoffs, and construction NaturalSound attenuation estimates.
Usage: python Scripts/audio/analyze_stage55_audio.py
"""
from __future__ import annotations

import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "Saved" / "AudioStage55"
LINES: list[str] = []


def say(s: str = "") -> None:
    LINES.append(s)
    print(s, flush=True)


def load(path: Path) -> dict | None:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception:  # noqa: BLE001
        return None


def smoothstep_gain(dist: float, full: float, zero: float) -> float:
    t = min(max((dist - full) / max(zero - full, 1.0), 0.0), 1.0)
    s = 1.0 - t
    return s * s * s * (s * (s * 6.0 - 15.0) + 10.0)


def step_env(cur: float, tgt: float, dt: float, tau_a: float, tau_r: float) -> float:
    tau = max(tau_a if tgt > cur else tau_r, 0.001)
    alpha = 1.0 - math.exp(-dt / tau)
    return cur + (tgt - cur) * alpha


def dist_lpf(closeness: float, near: float = 20000.0, far: float = 3000.0) -> float:
    return far * (near / far) ** min(max(closeness, 0.0), 1.0)


def db(x: float) -> float:
    return 20.0 * math.log10(max(x, 1e-9))


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)

    # ------------------------------------------------------------------ water before/after
    old_w = load(ROOT / "Saved" / "water_audio_manifest_stage3.json")
    new_w = load(ROOT / "SourceArt" / "Water" / "Audio" / "audio_manifest.json")
    say("=== WATER LOOPS: Stage 3 -> Stage 5.5 (WAV level) ===")
    if old_w and new_w:
        old_by = {e["name"]: e for e in old_w["sounds"]}
        say(f"{'sound':<26} {'peak3':>7} {'peak55':>7} {'rms3':>7} {'rms55':>7} {'dRMS':>6}  {'top>1.5k 3':>10} {'top>1.5k 55':>11} {'centroid55':>10}  seam55")
        for e in new_w["sounds"]:
            o = old_by.get(e["name"])
            if not o:
                continue
            sp3 = o.get("spectrum", {})
            sp5 = e.get("spectrum", {})
            hi3 = sp3.get("1500-4000Hz", 0) + sp3.get("4000-9000Hz", 0) + sp3.get("9000-20000Hz", 0)
            hi5 = sp5.get("1500-4000Hz", 0) + sp5.get("4000-9000Hz", 0) + sp5.get("9000-20000Hz", 0)
            seam = o.get("loop_health", {})
            seam5 = e.get("loop_health", {})
            seam_txt = f"ok={seam5.get('seam_ok')} step={seam5.get('seam_step')}" if seam5 else "-"
            say(f"{e['name']:<26} {o.get('peak_dbfs', 0):>7.1f} {e.get('peak_dbfs', 0):>7.1f} {o.get('rms_dbfs', 0):>7.1f} {e.get('rms_dbfs', 0):>7.1f} "
                f"{e.get('rms_dbfs', 0) - o.get('rms_dbfs', 0):>+6.1f}  {hi3:>10.3f} {hi5:>11.3f} {e.get('spectrum', {}).get('centroid_hz', 0):>10.0f}  {seam_txt}")
    say()

    # ------------------------------------------------------------------ veg/tree before/after
    old_v = load(ROOT / "Saved" / "veg_audio_manifest_stage2.json")
    new_v = load(ROOT / "SourceArt" / "Vegetation" / "Audio" / "audio_manifest.json")
    new_t = load(ROOT / "SourceArt" / "Trees" / "Audio" / "audio_manifest.json")
    say("=== LEGACY VEGETATION NAMES: Stage 2 -> Stage 5.5 refresh (WAV level) ===")
    if old_v and new_v:
        old_by = {e["name"]: e for e in old_v["sounds"]}
        say(f"{'sound':<20} {'peakLin2':>8} {'peakDb2':>8} {'peakDb55':>8} {'rms2':>7} {'rms55':>7} {'dRMS':>6} {'centroid55':>10}")
        for e in new_v["sounds"]:
            o = old_by.get(e["name"])
            if not o:
                continue
            p2 = o.get("peak", 0.0)
            r2 = o.get("rms_db", o.get("rms_dbfs", 0.0))
            say(f"{e['name']:<20} {p2:>8.2f} {db(p2):>8.1f} {e.get('peak_dbfs', 0):>8.1f} {r2:>7.1f} {e.get('rms_dbfs', 0):>7.1f} "
                f"{e.get('rms_dbfs', 0) - r2:>+6.1f} {e.get('spectrum', {}).get('centroid_hz', 0):>10.0f}")
    say()
    say("=== NEW TREE SET /Game/Audio/Trees (Stage 5.5) ===")
    if new_t:
        say(f"{'sound':<20} {'dur':>5} {'peak':>7} {'rms':>7} {'centroid':>9} {'rolloff95':>9}")
        for e in new_t["sounds"]:
            sp = e.get("spectrum", {})
            say(f"{e['name']:<20} {e['duration_s']:>5.2f} {e.get('peak_dbfs', 0):>7.1f} {e.get('rms_dbfs', 0):>7.1f} "
                f"{sp.get('centroid_hz', 0):>9.0f} {sp.get('rolloff95_hz', 0):>9.0f}")
    say()

    # ------------------------------------------------------------------ construction
    new_c = load(ROOT / "SourceArt" / "Construction" / "Audio" / "audio_manifest.json")
    say("=== CONSTRUCTION SET /Game/Audio/Construction (Stage 5.5) ===")
    if new_c:
        groups: dict[str, list[dict]] = {}
        for e in new_c["sounds"]:
            key = e["name"].rsplit("_", 1)[0]
            groups.setdefault(key, []).append(e)
        say(f"{'group':<30} {'n':>2} {'dur':>9} {'peak dBFS':>12} {'rms dBFS':>12} {'centroid Hz':>12}")
        for key, es in groups.items():
            durs = [e["duration_s"] for e in es]
            peaks = [e["peak_dbfs"] for e in es]
            rmss = [e["rms_dbfs"] for e in es]
            cents = [e["spectrum"]["centroid_hz"] for e in es]
            say(f"{key:<30} {len(es):>2} {min(durs):>4.2f}-{max(durs):<4.2f} {min(peaks):>5.1f}..{max(peaks):<5.1f} {min(rmss):>5.1f}..{max(rmss):<5.1f} {min(cents):>5.0f}..{max(cents):<5.0f}")
        say(f"total: {len(new_c['sounds'])} sounds, {new_c['total_bytes'] / 1024:.0f} KB, {new_c['total_seconds']:.1f} s")
    say()

    # ------------------------------------------------------------------ runtime envelopes / curves
    say("=== WATER AMBIENT RUNTIME: distance gain (smootherstep), base volumes, attenuation design ===")
    vols = [("stream", 0.55, 0.34, 150.0, 1500.0), ("lake", 0.42, 0.25, 200.0, 2000.0), ("waterfall", 0.85, 0.46, 450.0, 4600.0)]
    for name, v3, v55, full, zero in vols:
        say(f"{name:<10} base volume {v3:.2f} -> {v55:.2f} ({db(v55) - db(v3):+.1f} dB), full<={full:.0f} cm, zero at {zero:.0f} cm")
        dists = [0, full, full + 0.25 * (zero - full), full + 0.5 * (zero - full), full + 0.75 * (zero - full), zero]
        row_g = "  gain   : " + "  ".join(f"{int(d):>5}cm={smoothstep_gain(d, full, zero):.3f}" for d in dists)
        row_v = "  vol(t) : " + "  ".join(f"{int(d):>5}cm={v55 * smoothstep_gain(d, full, zero):.3f}" for d in dists)
        row_lin = "  (old lin gain for comparison: " + "  ".join(f"{int(d):>5}cm={max(0.0, min(1.0, 1.0 - (d - (150.0 if name == 'stream' else 200.0)) / (1300.0 if name == 'stream' else (1700.0 if name == 'lake' else 4200.0)))):.3f}" for d in dists) + ")"
        say(row_g)
        say(row_v)
        say(row_lin)
    say("2D layers: underwater base 0.58 -> 0.34 (-4.6 dB), ear-pressure base 0.65 -> 0.40 (-4.2 dB), dive splash 0.85 -> 0.60 (-3.0 dB), frogs 0.25 -> 0.16 (-3.9 dB; range 0.12-0.30 -> 0.08-0.19)")
    say()

    say("=== EXPONENTIAL GAIN ENVELOPE (dt = 1/60 s): attack tau 0.45 s, release tau 0.60 s (2D: 0.22 / 0.32 s) ===")
    for label, tau_a, tau_r in (("ambient loop", 0.45, 0.60), ("2D underwater/ear", 0.22, 0.32)):
        g = 0.0
        up = {}
        for f in range(1, 301):
            g = step_env(g, 1.0, 1.0 / 60.0, tau_a, tau_r)
            for mark in (0.25, 0.5, 1.0, 1.35, 1.8):
                if abs(f / 60.0 - mark) < 0.0085 and mark not in up:
                    up[mark] = g
        g = 1.0
        dn = {}
        for f in range(1, 301):
            g = step_env(g, 0.0, 1.0 / 60.0, tau_a, tau_r)
            for mark in (0.5, 1.0, 1.384, 1.8, 2.0, 2.5):
                if abs(f / 60.0 - mark) < 0.0085 and mark not in dn:
                    dn[mark] = g
        say(f"{label:<20} attack 0->1: " + ", ".join(f"t={t:.2f}s:{v:.3f}" for t, v in sorted(up.items())))
        say(f"{label:<20} release 1->0: " + ", ".join(f"t={t:.2f}s:{v:.3f}" for t, v in sorted(dn.items())))
    say()

    say("=== DISTANCE LOW-PASS (ambient loops; octave-linear 20 kHz near -> 3 kHz at audible radius) ===")
    for c in (1.0, 0.9, 0.75, 0.6, 0.45, 0.3, 0.15, 0.0):
        say(f"  closeness {c:.2f} -> LPF {dist_lpf(c):7.0f} Hz")
    say()

    say("=== CONSTRUCTION / TREE VOICE ATTENUATION (UExoGameAudioSubsystem, NaturalSound) ===")
    say("  action voices (construction): inner 180 cm, falloff 3800 cm, dB at max -50, distance LPF 20 kHz -> 2.6 kHz (LPF radius 900..3800 cm)")
    say("  world voices  (trees)       : inner 400 cm, falloff 5500 cm, dB at max -50, distance LPF 20 kHz -> 2.0 kHz (LPF radius 1200..5500 cm)")
    say("  (previous ExoVegAudio helper: inner 600 cm, falloff 6500 cm, no distance LPF; volume 0.8-1.0 and pitch jitter 6%)")

    (OUT / "analysis.txt").write_text("\n".join(LINES) + "\n", encoding="utf-8")
    print(f"\n[saved] {OUT / 'analysis.txt'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
