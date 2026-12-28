#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 2 - synthesize original CC0 vegetation sound placeholders.

All sounds are procedurally generated with numpy (no samples, no third-party audio), so ExoWorld
owns them and releases them as CC0. Output: 44.1 kHz, 16-bit signed PCM, mono WAV files in
SourceArt/Vegetation/Audio/ plus audio_manifest.json.

Naming contract (imported as /Game/Audio/Vegetation/<name>):
  S_Chop_Wood_1..3   axe bite into wood ("thock": click + damped wooden modes + short noise burst)
  S_Chop_Break_1..2  wood fibres cracking / chunk splitting off (multi-pop crackle)
  S_TreeCreak_1..2   trunk/branch creak while bending (stick-slip modulated low tone + noise)
  S_TreeFall_1..2    falling tree whoosh (swept band-passed noise crescendo + leaf rattle)
  S_TreeImpact_1..2  heavy trunk hitting ground (pitch-dropping sub thump + thud + debris tail)
  S_LeavesRustle_1..2 leaf canopy rustle (band-passed noise, slow AM)
  S_ShrubBreak_1..2  shrub / twig snap (dry high snaps + tearing noise)

Usage:  python Scripts/vegetation/synthesize_vegetation_audio.py [--force]
"""
from __future__ import annotations

import argparse
import json
import sys
import time
import wave
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "SourceArt" / "Vegetation" / "Audio"
SR = 44100


# ---------------------------------------------------------------------------
# DSP helpers
# ---------------------------------------------------------------------------

def t_axis(dur: float) -> np.ndarray:
    return np.arange(int(round(dur * SR)), dtype=np.float64) / SR


def white(n: int, rng: np.random.Generator) -> np.ndarray:
    return rng.standard_normal(n)


def fft_filter(x: np.ndarray, lo: float | None = None, hi: float | None = None, order: float = 2.0,
               tilt_db_oct: float = 0.0) -> np.ndarray:
    """Zero-phase Butterworth-like magnitude filter applied in the frequency domain (band-pass)."""
    n = len(x)
    X = np.fft.rfft(x)
    f = np.fft.rfftfreq(n, 1.0 / SR)
    H = np.ones_like(f)
    if lo is not None and lo > 0:
        H *= 1.0 / np.sqrt(1.0 + (lo / np.maximum(f, 1e-3)) ** (2.0 * order))
    if hi is not None:
        H *= 1.0 / np.sqrt(1.0 + (f / hi) ** (2.0 * order))
    if tilt_db_oct != 0.0:
        H *= np.power(np.maximum(f, 20.0) / 1000.0, tilt_db_oct / 6.02)
    return np.fft.irfft(X * H, n)


def env_exp(t: np.ndarray, tau: float, attack: float = 0.001) -> np.ndarray:
    e = np.exp(-t / max(tau, 1e-5))
    a = np.clip(t / max(attack, 1e-6), 0.0, 1.0)
    return e * a


def env_swell(t: np.ndarray, peak: float, rise: float, fall: float) -> np.ndarray:
    """Asymmetric smooth swell: 0 -> 1 at t=peak -> 0 at end."""
    x = np.zeros_like(t)
    up = t <= peak
    x[up] = np.sin(0.5 * np.pi * np.clip(t[up] / max(peak, 1e-5), 0, 1)) ** 2
    dn = ~up
    x[dn] = np.cos(0.5 * np.pi * np.clip((t[dn] - peak) / max(fall, 1e-5), 0, 1)) ** 2
    return x


def fade(x: np.ndarray, fin: float = 0.004, fout: float = 0.02) -> np.ndarray:
    n = len(x)
    a = int(fin * SR); b = int(fout * SR)
    y = x.copy()
    if a > 0:
        y[:a] *= np.linspace(0.0, 1.0, a) ** 2
    if b > 0:
        y[-b:] *= np.linspace(1.0, 0.0, b) ** 2
    return y


def normalize(x: np.ndarray, peak_db: float = -1.0) -> np.ndarray:
    p = float(np.max(np.abs(x))) if len(x) else 0.0
    if p < 1e-9:
        return x
    g = (10.0 ** (peak_db / 20.0)) / p
    return np.tanh(x * g * 1.05) * 0.95 / max(1e-6, np.max(np.abs(np.tanh(x * g * 1.05)))) if False else x * g


def resonant(x: np.ndarray, freqs: list[float], q: float, rng: np.random.Generator, amps: list[float] | None = None) -> np.ndarray:
    """Bank of narrow band-pass filtered noise resonators (ringing modes)."""
    out = np.zeros(len(x))
    for i, f in enumerate(freqs):
        a = 1.0 if amps is None else amps[i]
        k = 0.5 / q
        noise = white(len(x), rng)
        y = fft_filter(noise, lo=f * (1 - k), hi=f * (1 + k), order=2.0)
        out += a * y / (np.std(y) + 1e-9)
    return out


def sine_mode(t: np.ndarray, f0: float, decay: float, phase: float = 0.0, glide: float = 0.0) -> np.ndarray:
    f = f0 * (1.0 + glide * t)
    ph = 2 * np.pi * np.cumsum(f) / SR + phase
    return np.sin(ph) * np.exp(-t / decay)


def add_at(dst: np.ndarray, src: np.ndarray, start_s: float, gain: float = 1.0) -> None:
    i = int(start_s * SR)
    if i >= len(dst):
        return
    n = min(len(src), len(dst) - i)
    dst[i:i + n] += gain * src[:n]


# ---------------------------------------------------------------------------
# Sound generators
# ---------------------------------------------------------------------------

def gen_chop_wood(seed: int, variant: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 0.55 + 0.12 * rng.random()
    t = t_axis(dur)
    out = np.zeros_like(t)
    # 1) sharp axe-edge transient (very short broadband click)
    click = fft_filter(white(len(t), rng), lo=1800, hi=6500) * env_exp(t, 0.004, 0.0002)
    out += 0.55 * click / (np.std(click) + 1e-9)
    # 2) wooden "thock" body modes (damped sines with slight pitch variation per hit)
    base = 150.0 + 22.0 * variant + 8.0 * rng.random()
    for k, (mult, dec, amp) in enumerate(((1.0, 0.075, 1.0), (1.58, 0.055, 0.7), (2.27, 0.035, 0.45), (3.42, 0.022, 0.28))):
        out += amp * sine_mode(t, base * mult * (1 + 0.02 * rng.standard_normal()), dec, rng.random() * 6.28, glide=0.04)
    # 3) mid noise burst (axe biting into fibres)
    burst = fft_filter(white(len(t), rng), lo=350 + 60 * variant, hi=1700 + 150 * variant) * env_exp(t, 0.034, 0.0008)
    out += 0.9 * burst / (np.std(burst) + 1e-9) * 0.62
    # 4) low thud body
    thud = sine_mode(t, 82 + 6 * variant, 0.065, 0.0, glide=-0.35)
    out += 0.8 * thud
    # 5) tiny wood "ring" tail (hollow trunk resonance)
    tail = resonant(t, [310 + 25 * variant, 520], 14.0, rng) * env_exp(t, 0.09, 0.002)
    out += 0.16 * tail
    return normalize(fade(out, 0.0005, 0.04))


def gen_chop_break(seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 0.62
    t = t_axis(dur)
    out = np.zeros_like(t)
    # Primary snapping crack
    crack = fft_filter(white(len(t), rng), lo=700, hi=5200, tilt_db_oct=-2.0) * env_exp(t, 0.018, 0.0003)
    out += 1.0 * crack / (np.std(crack) + 1e-9)
    # Secondary splinter pops (several delayed, slightly different bands)
    for start, lo, hi, dec, gain in ((0.045, 900, 3800, 0.012, 0.65), (0.10, 1400, 6000, 0.009, 0.5),
                                     (0.165, 600, 3000, 0.016, 0.4), (0.23, 1100, 5000, 0.008, 0.3),
                                     (0.29, 800, 2600, 0.02, 0.2)):
        tt = t_axis(dur - start)
        pop = fft_filter(white(len(tt), rng), lo=lo * (1 + 0.1 * rng.standard_normal()), hi=hi) * env_exp(tt, dec, 0.0002)
        add_at(out, gain * pop / (np.std(pop) + 1e-9), start)
    # Tearing fibre noise underneath
    tear = fft_filter(white(len(t), rng), lo=250, hi=1200) * env_exp(t, 0.09, 0.004) * (0.6 + 0.4 * np.sin(2 * np.pi * 55 * t) ** 2)
    out += 0.35 * tear / (np.std(tear) + 1e-9)
    # Low body
    out += 0.4 * sine_mode(t, 120 + 10 * rng.random(), 0.05, glide=-0.2)
    return normalize(fade(out, 0.0004, 0.06))


def gen_tree_creak(seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 1.5 + 0.35 * rng.random()
    t = t_axis(dur)
    out = np.zeros_like(t)
    # Stick-slip pulse train: slow wobbling rate 18-45 Hz -> low sawtooth-like creak
    rate = 22.0 + 14.0 * np.abs(np.sin(2 * np.pi * (0.35 + 0.15 * rng.random()) * t + rng.random() * 6.28))
    rate += 5.0 * np.sin(2 * np.pi * 1.7 * t)
    phase = np.cumsum(rate) / SR
    pulses = np.exp(-6.0 * (phase - np.floor(phase)))  # decaying pulse each cycle
    pulse_train = pulses - np.mean(pulses)
    # Resonate pulse train through wood body formants (band-passed)
    body = np.zeros_like(t)
    f0 = 150.0 + 30.0 * rng.random()
    for mult, q, amp in ((1.0, 7.0, 1.0), (2.05, 9.0, 0.55), (3.4, 11.0, 0.32), (5.1, 12.0, 0.18)):
        f = f0 * mult
        k = 0.5 / q
        y = fft_filter(pulse_train, lo=f * (1 - k), hi=f * (1 + k), order=2.0)
        body += amp * y / (np.std(y) + 1e-9)
    # Envelope: two or three creak swells
    env = 0.35 * env_swell(t, dur * 0.35, dur * 0.3, dur * 0.35)
    env += 0.65 * env_swell(t, dur * 0.68, dur * 0.25, dur * 0.3)
    env *= 0.75 + 0.25 * np.sin(2 * np.pi * 2.3 * t + rng.random() * 6.28)
    out += 0.8 * body * np.clip(env, 0, 1)
    # Fibre groan noise
    grain = fft_filter(white(len(t), rng), lo=280, hi=1900, tilt_db_oct=-3.0) * np.clip(env, 0, 1) ** 1.5
    out += 0.22 * grain / (np.std(grain) + 1e-9)
    # High creak harmonics (thin stressed wood squeak)
    sq = np.sin(2 * np.pi * (f0 * 6.1 * t + 8.0 * np.cumsum(np.sin(2 * np.pi * 0.9 * t)) / SR)) * np.clip(env, 0, 1) ** 2
    out += 0.06 * sq
    return normalize(fade(out, 0.03, 0.08), -3.0)


def gen_tree_fall(seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 1.7 + 0.3 * rng.random()
    t = t_axis(dur)
    n = len(t)
    # Whoosh: band-pass noise whose centre frequency rises then falls; build with 3 overlapping bands.
    out = np.zeros(n)
    for lo, hi, pk, rise, fall, gain in ((140, 520, 0.62 * dur, 0.55 * dur, 0.42 * dur, 1.0),
                                         (320, 1300, 0.66 * dur, 0.58 * dur, 0.36 * dur, 0.85),
                                         (900, 3200, 0.70 * dur, 0.6 * dur, 0.32 * dur, 0.55)):
        band = fft_filter(white(n, rng), lo=lo, hi=hi, tilt_db_oct=-1.5)
        out += gain * band / (np.std(band) + 1e-9) * env_swell(t, pk, rise, fall)
    # Flutter: rotating/bending trunk modulates air noise (8-14 Hz)
    fl = 0.82 + 0.18 * np.sin(2 * np.pi * (9.0 + 2.0 * rng.random()) * t + rng.random() * 6.28)
    out *= fl
    # Branch/leaf rattle: fast decaying high-band crackles clustered around the peak
    rattle_env = env_swell(t, 0.68 * dur, 0.4 * dur, 0.38 * dur)
    rattle_lo = fft_filter(white(n, rng), lo=1800, hi=5200) * rattle_env
    am = 0.5 + 0.5 * np.abs(fft_filter(white(n, rng), lo=12, hi=45, order=1.0))
    am = am / (np.max(am) + 1e-9)
    out += 0.5 * rattle_lo / (np.std(rattle_lo) + 1e-9) * am * rattle_env
    # Low air rumble
    rumble = fft_filter(white(n, rng), lo=35, hi=110, order=2.0) * env_swell(t, 0.64 * dur, 0.5 * dur, 0.4 * dur)
    out += 0.55 * rumble / (np.std(rumble) + 1e-9)
    return normalize(fade(out, 0.06, 0.12), -2.0)


def gen_tree_impact(seed: int, variant: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 1.0 + 0.25 * rng.random()
    t = t_axis(dur)
    out = np.zeros_like(t)
    # Sub thump with downward pitch drop
    f_start = 96.0 + 12.0 * variant
    f = f_start * np.exp(-t * 4.2) + 34.0
    ph = 2 * np.pi * np.cumsum(f) / SR
    sub = np.sin(ph) * np.exp(-t / 0.16) * np.clip(t / 0.004, 0, 1)
    out += 1.0 * sub
    # Second harmonic knock
    out += 0.45 * sine_mode(t, 150 + 20 * variant, 0.055, 0.0, glide=-0.25)
    # Thud noise
    thud = fft_filter(white(len(t), rng), lo=60, hi=520, tilt_db_oct=-2.0) * env_exp(t, 0.055, 0.002)
    out += 0.8 * thud / (np.std(thud) + 1e-9)
    # Ground/crack noise burst
    crunch = fft_filter(white(len(t), rng), lo=500, hi=2600) * env_exp(t, 0.035, 0.001)
    out += 0.4 * crunch / (np.std(crunch) + 1e-9)
    # Debris/crackle tail: sparse decaying pops over 0.7 s
    tail = np.zeros_like(t)
    for _ in range(14):
        st = 0.06 + rng.random() * 0.6
        tt = t_axis(0.12)
        pop = fft_filter(white(len(tt), rng), lo=700 + 900 * rng.random(), hi=3200 + 1500 * rng.random()) * env_exp(tt, 0.006 + 0.008 * rng.random(), 0.0005)
        add_at(tail, pop / (np.std(pop) + 1e-9), st, gain=0.5 * (1.0 - st / 0.7))
    out += 0.28 * tail
    # Leaf shimmer
    leaf = fft_filter(white(len(t), rng), lo=2200, hi=6500) * env_exp(t, 0.28, 0.02)
    out += 0.12 * leaf / (np.std(leaf) + 1e-9)
    return normalize(fade(out, 0.001, 0.15))


def gen_leaves_rustle(seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 1.35 + 0.3 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    for lo, hi, gain in ((1700, 3800, 1.0), (3000, 6200, 0.8), (950, 2200, 0.5)):
        band = fft_filter(white(n, rng), lo=lo, hi=hi, tilt_db_oct=-1.0)
        # grain amplitude modulation (leaf flutter, 15-40 Hz)
        grain = fft_filter(white(n, rng), lo=14 + 6 * rng.random(), hi=42, order=1.0)
        grain = np.abs(grain) / (np.std(grain) + 1e-9)
        grain = 0.35 + 0.65 * np.clip(grain, 0, 2.5) / 2.5
        out += gain * band / (np.std(band) + 1e-9) * grain
    swell = env_swell(t, dur * (0.35 + 0.2 * rng.random()), dur * 0.35, dur * 0.6)
    out *= swell * (0.8 + 0.2 * np.sin(2 * np.pi * 1.3 * t + rng.random() * 6.28))
    return normalize(fade(out, 0.05, 0.12), -4.0)


def gen_shrub_break(seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 0.46
    t = t_axis(dur)
    out = np.zeros_like(t)
    # Dry snap(s): 2 or 3 high-band clicks
    for start, gain, lo, dec in ((0.0, 1.0, 1500, 0.007), (0.028 + 0.01 * rng.random(), 0.7, 2200, 0.005),
                                 (0.075 + 0.02 * rng.random(), 0.45, 1900, 0.009)):
        tt = t_axis(dur - start)
        snap = fft_filter(white(len(tt), rng), lo=lo, hi=6500, tilt_db_oct=-1.0) * env_exp(tt, dec, 0.00015)
        add_at(out, gain * snap / (np.std(snap) + 1e-9) * 0.9, start)
    # Short woody knock under the snap
    out += 0.5 * sine_mode(t, 420 + 60 * rng.random(), 0.02, 0.0, glide=-0.15)
    out += 0.35 * sine_mode(t, 190 + 25 * rng.random(), 0.035, 0.0, glide=-0.2)
    # Fibre tearing noise tail
    tear = fft_filter(white(len(t), rng), lo=900, hi=3800, tilt_db_oct=-2.0) * env_exp(t, 0.045, 0.002)
    out += 0.4 * tear / (np.std(tear) + 1e-9)
    # Leaf shake
    leaf = fft_filter(white(len(t), rng), lo=2500, hi=6800) * env_exp(t, 0.09, 0.015)
    out += 0.12 * leaf / (np.std(leaf) + 1e-9)
    return normalize(fade(out, 0.0003, 0.05))


SOUNDS = [
    ("S_Chop_Wood_1", lambda: gen_chop_wood(101, 0), "Axe bite 1: woody thock"),
    ("S_Chop_Wood_2", lambda: gen_chop_wood(202, 1), "Axe bite 2: woody thock, slightly higher"),
    ("S_Chop_Wood_3", lambda: gen_chop_wood(303, 2), "Axe bite 3: woody thock, harder"),
    ("S_Chop_Break_1", lambda: gen_chop_break(404), "Wood cracking / chunk splitting 1"),
    ("S_Chop_Break_2", lambda: gen_chop_break(505), "Wood cracking / chunk splitting 2"),
    ("S_TreeCreak_1", lambda: gen_tree_creak(606), "Trunk creak 1 (stick-slip groan)"),
    ("S_TreeCreak_2", lambda: gen_tree_creak(707), "Trunk creak 2 (higher stress groan)"),
    ("S_TreeFall_1", lambda: gen_tree_fall(808), "Tree falling whoosh 1"),
    ("S_TreeFall_2", lambda: gen_tree_fall(909), "Tree falling whoosh 2"),
    ("S_TreeImpact_1", lambda: gen_tree_impact(111, 0), "Heavy trunk ground impact 1"),
    ("S_TreeImpact_2", lambda: gen_tree_impact(222, 1), "Heavy trunk ground impact 2"),
    ("S_LeavesRustle_1", lambda: gen_leaves_rustle(333), "Leaf canopy rustle 1"),
    ("S_LeavesRustle_2", lambda: gen_leaves_rustle(444), "Leaf canopy rustle 2"),
    ("S_ShrubBreak_1", lambda: gen_shrub_break(555), "Shrub / twig snap 1"),
    ("S_ShrubBreak_2", lambda: gen_shrub_break(666), "Shrub / twig snap 2"),
]


def write_wav(path: Path, x: np.ndarray) -> None:
    x = np.clip(x, -1.0, 1.0)
    pcm = (x * 32767.0 + np.round(np.random.default_rng(0).uniform(-0.0, 0.0, size=len(x)))).astype(np.int16)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()
    t0 = time.time()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    entries = []
    for name, fn, desc in SOUNDS:
        path = OUT_DIR / f"{name}.wav"
        if path.is_file() and not args.force:
            with wave.open(str(path), "rb") as w:
                dur = w.getnframes() / float(w.getframerate())
            entries.append({"name": name, "wav": f"Audio/{name}.wav", "sound_wave": f"/Game/Audio/Vegetation/{name}.{name}",
                            "duration_s": round(dur, 3), "channels": 1, "sample_rate": SR, "bit_depth": 16, "description": desc,
                            "bytes": path.stat().st_size})
            continue
        x = fn()
        write_wav(path, x)
        rms = float(np.sqrt(np.mean(x ** 2)))
        peak = float(np.max(np.abs(x)))
        dur = len(x) / SR
        entries.append({"name": name, "wav": f"Audio/{name}.wav", "sound_wave": f"/Game/Audio/Vegetation/{name}.{name}",
                        "duration_s": round(dur, 3), "channels": 1, "sample_rate": SR, "bit_depth": 16, "description": desc,
                        "peak": round(peak, 3), "rms_db": round(20 * np.log10(max(rms, 1e-9)), 1), "bytes": path.stat().st_size})
        print(f"[audio] {name:<18} {dur:.2f}s  peak {peak:.2f}  rms {20*np.log10(max(rms,1e-9)):.1f} dBFS  {path.stat().st_size/1024:.0f} KB", flush=True)
    manifest = {
        "schema": 1, "generated_by": "Scripts/vegetation/synthesize_vegetation_audio.py",
        "origin": "Original procedural synthesis with numpy (no third-party samples, noise/bursts/sines). Owned by ExoWorld, released CC0 1.0.",
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "format": {"sample_rate": SR, "bit_depth": 16, "channels": 1, "container": "WAV (PCM)"},
        "import_path": "/Game/Audio/Vegetation", "sounds": entries,
        "total_bytes": sum(e["bytes"] for e in entries),
    }
    (OUT_DIR / "audio_manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"[audio] Done in {time.time()-t0:.1f}s: {len(entries)} sounds, {manifest['total_bytes']/1024:.0f} KB total")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        sys.exit(1)
