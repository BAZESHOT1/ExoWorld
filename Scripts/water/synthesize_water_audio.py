#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 3 (Agent A9) - synthesize original CC0 water sound assets.

All sounds are procedurally generated with numpy (no samples, no third-party audio), so ExoWorld owns
them and releases them as CC0. Output: 44.1 kHz, 16-bit signed PCM, mono WAV files in
SourceArt/Water/Audio/ plus audio_manifest.json. See WATER_AUDIO.md.

Naming contract (imported as /Game/Audio/Water/<name>):
  S_Water_Stream_Loop       7.0 s seamless loop  - babbling stream / small waves (band noise 250-3500 Hz,
                                                   slow AM + bubbly resonant sine-chirp blips + gentle hiss)
  S_Water_LakeWaves_Loop    8.0 s seamless loop  - soft lapping lake waves (low-passed noise, 0.25/0.375 Hz swell
                                                   envelope + occasional gentle splashes)
  S_Frog_Croak_1..3         0.5-1.2 s one-shots  - quiet frog croaks / ribbits (25-45 Hz pulse train gated onto a
                                                   500-1400 Hz pitched carrier, formant bank, pitch rise/fall)
  S_Water_Frogs            12.0 s seamless loop  - distant ambient frog chorus bed (quiet, optional)
  S_Water_Fall_Loop         6.0 s seamless loop  - waterfall roar (80-5000 Hz broad noise, turbulence modulation)
  S_Water_Underwater_Loop   8.0 s seamless loop  - muffled underwater ambience (40-300 Hz rumble + dull bubbles)
  S_Water_Dive_Splash       1.3 s one-shot       - splash entry (noise burst + bubbly tail + low thump)
  S_Water_EarPressure_Loop  6.0 s seamless loop  - low muffled throb/rumble 35-110 Hz + faint 3.9/4.6 kHz ringing

Seamless-loop method: every loop is synthesised on a circular timeline of exactly N samples. Noise beds are
filtered with an FFT of length N (circular convolution -> the result is periodic by construction), all
modulation oscillators use integer cycle counts over the loop, and discrete events (bubbles, splashes,
croaks) are written with wrap-around addition. No crossfade is needed, so there is no level dip or phasing at
the seam. (A linear crossfade of a non-periodic buffer is the fallback documented in WATER_AUDIO.md.)

Usage:  python Scripts/water/synthesize_water_audio.py [--force]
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
OUT_DIR = ROOT / "SourceArt" / "Water" / "Audio"
SR = 44100


# ---------------------------------------------------------------------------
# DSP helpers
# ---------------------------------------------------------------------------

def n_samples(dur: float) -> int:
    return int(round(dur * SR))


def t_axis(dur: float) -> np.ndarray:
    return np.arange(n_samples(dur), dtype=np.float64) / SR


def white(n: int, rng: np.random.Generator) -> np.ndarray:
    return rng.standard_normal(n)


def fft_filter(x: np.ndarray, lo: float | None = None, hi: float | None = None, order: float = 2.0,
               tilt_db_oct: float = 0.0) -> np.ndarray:
    """Zero-phase Butterworth-like magnitude filter in the frequency domain (band-pass).

    Because the FFT is circular, filtering an N-sample buffer yields an N-periodic signal: ideal for loops.
    """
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


def band_noise(n: int, rng: np.random.Generator, lo: float | None, hi: float | None, order: float = 2.0,
               tilt_db_oct: float = 0.0, rms: float = 1.0) -> np.ndarray:
    """Unit-RMS band-limited noise (circular when the input is a full loop length)."""
    y = fft_filter(white(n, rng), lo=lo, hi=hi, order=order, tilt_db_oct=tilt_db_oct)
    s = float(np.std(y))
    return y * (rms / (s if s > 1e-12 else 1.0))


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
    a = int(fin * SR)
    b = int(fout * SR)
    y = x.copy()
    if a > 0:
        y[:a] *= np.linspace(0.0, 1.0, a) ** 2
    if b > 0:
        y[-b:] *= np.linspace(1.0, 0.0, b) ** 2
    return y


def add_at(dst: np.ndarray, src: np.ndarray, start_s: float, gain: float = 1.0) -> None:
    i = int(round(start_s * SR))
    if i >= len(dst):
        return
    n = min(len(src), len(dst) - i)
    dst[i:i + n] += gain * src[:n]


def add_wrapped(dst: np.ndarray, src: np.ndarray, start_s: float, gain: float = 1.0) -> None:
    """Add src into the circular loop buffer dst starting at start_s (wraps around the end)."""
    n = len(dst)
    i = int(round(start_s * SR)) % n
    m = len(src)
    pos = 0
    while pos < m:
        k = min(m - pos, n - i)
        dst[i:i + k] += gain * src[pos:pos + k]
        pos += k
        i = 0


def periodic_osc(n: int, cycles: int, phase: float = 0.0) -> np.ndarray:
    """sin with an integer number of cycles over the N-sample loop -> exactly periodic."""
    return np.sin(2.0 * np.pi * cycles * np.arange(n, dtype=np.float64) / n + phase)


def periodic_env(n: int, rng: np.random.Generator, lo: float, hi: float, order: float = 1.5,
                 depth: float = 0.35, mean: float = 1.0) -> np.ndarray:
    """Slow positive periodic random modulation around `mean` with relative depth 0..1."""
    y = fft_filter(white(n, rng), lo=lo, hi=hi, order=order)
    s = float(np.std(y))
    if s < 1e-9:
        return np.full(n, mean)
    y = y / s
    # soft-limit the excursions so rare spikes do not dominate
    y = np.tanh(0.8 * y) / 0.8
    return mean + depth * mean * y


def chirp_blip(dur: float, f0: float, f1: float, tau: float, attack: float = 0.0012, harm2: float = 0.12,
               rng: np.random.Generator | None = None, lp: float | None = None) -> np.ndarray:
    """Short decaying sine chirp (f0 -> f1) used for bubbles / droplets."""
    t = t_axis(dur)
    frac = np.clip(t / max(dur, 1e-5), 0.0, 1.0)
    # exponential glide from f0 to f1 (f1 may be above or below f0)
    f = f0 * np.power(max(f1, 1.0) / max(f0, 1.0), frac)
    ph = 2.0 * np.pi * np.cumsum(f) / SR
    e = env_exp(t, tau, attack)
    y = np.sin(ph) * e
    if harm2 > 0.0:
        y += harm2 * np.sin(2.0 * ph + 0.4) * e ** 1.6
    if lp is not None:
        y = fft_filter(y, lo=None, hi=lp, order=2.0)
    # tiny fade-out so the truncated tail never clicks
    return fade(y, 0.0, min(0.004, dur * 0.25))


def finalize(x: np.ndarray, target_rms_db: float, peak_ceiling_db: float) -> np.ndarray:
    """Scale to a target RMS, but never above the peak ceiling (lowers RMS if the crest factor is high)."""
    rms = float(np.sqrt(np.mean(x ** 2)))
    peak = float(np.max(np.abs(x)))
    if rms < 1e-12 or peak < 1e-12:
        return x
    g_rms = (10.0 ** (target_rms_db / 20.0)) / rms
    g_peak = (10.0 ** (peak_ceiling_db / 20.0)) / peak
    g = min(g_rms, g_peak)
    return x * g


def loop_health(x: np.ndarray) -> dict:
    """Diagnostics proving circular continuity: seam step vs. the signal's typical sample-to-sample step and
    the energy of the last 20 ms vs. the first 20 ms."""
    d = np.abs(np.diff(x))
    seam = float(abs(x[0] - x[-1]))
    k = int(0.02 * SR)
    seam_rms = float(abs(np.sqrt(np.mean(x[:k] ** 2)) - np.sqrt(np.mean(x[-k:] ** 2))))
    return {
        "seam_step": round(seam, 6),
        "median_step": round(float(np.median(d)), 6),
        "p99_step": round(float(np.percentile(d, 99)), 6),
        "seam_rms_delta_db": round(20.0 * np.log10(max(np.sqrt(np.mean(x[:k] ** 2)), 1e-9) / max(np.sqrt(np.mean(x[-k:] ** 2)), 1e-9)), 2),
        "seam_ok": bool(seam <= max(6.0 * float(np.percentile(d, 99)), 1e-4)),
    }


def synth_spectrum_summary(x: np.ndarray) -> dict:
    """Cheap band-energy summary for the manifest (no scipy needed)."""
    n = len(x)
    X = np.abs(np.fft.rfft(x)) ** 2
    f = np.fft.rfftfreq(n, 1.0 / SR)
    tot = float(np.sum(X)) + 1e-12
    bands = [(20, 120), (120, 400), (400, 1500), (1500, 4000), (4000, 9000), (9000, 20000)]
    out = {}
    for lo, hi in bands:
        m = (f >= lo) & (f < hi)
        out[f"{lo}-{hi}Hz"] = round(float(np.sum(X[m]) / tot), 3)
    # Stage 5.5: spectral centroid + 95% roll-off ("brightness" metrics for before/after QA).
    centroid = float(np.sum(f * X) / (np.sum(X) + 1e-12))
    cum = np.cumsum(X) / (np.sum(X) + 1e-12)
    out["centroid_hz"] = round(centroid, 1)
    out["rolloff95_hz"] = round(float(f[int(np.searchsorted(cum, 0.95))]) if len(f) else 0.0, 1)
    return out


# ---------------------------------------------------------------------------
# 1) Stream loop (7.0 s)
# ---------------------------------------------------------------------------

def gen_stream_loop(seed: int = 901) -> np.ndarray:
    """Stage 5.5: gentle river / stream - soft filtered pink-ish bed + warm burble, no harsh hiss,
    lower RMS (-23 dBFS vs -20) and a rolled-off top (3.6 kHz vs 6.8 kHz in Stage 3)."""
    rng = np.random.default_rng(seed)
    dur = 7.0
    n = n_samples(dur)
    out = np.zeros(n)

    # --- Soft babbling bed: pink-ish layers, darker tilt and reduced upper-mid energy.
    layers = [
        # lo,   hi,   tilt,  rms,  AM cycles (per 7 s),  AM depth
        (170.0, 620.0, -2.2, 1.00, (3, 5, 8), 0.20),
        (480.0, 1400.0, -3.2, 0.62, (4, 7, 11), 0.24),
        (1100.0, 2500.0, -4.5, 0.20, (6, 10, 15), 0.26),
    ]
    for lo, hi, tilt, rms, cycles, depth in layers:
        band = band_noise(n, rng, lo, hi, order=2.0, tilt_db_oct=tilt, rms=rms)
        am = np.ones(n)
        for c in cycles:
            am *= 1.0 + depth * periodic_osc(n, c, rng.random() * 2.0 * np.pi)
        am *= np.clip(periodic_env(n, rng, 0.25, 1.2, order=1.5, depth=0.16), 0.50, 1.5)
        out += band * am

    # --- Airy shimmer: much quieter and darker than the old 3.2-6.8 kHz hiss.
    hiss = band_noise(n, rng, 2300.0, 4400.0, order=2.0, tilt_db_oct=-6.5, rms=0.03)
    hiss *= 0.75 + 0.25 * periodic_osc(n, 5, rng.random() * 6.28) * periodic_osc(n, 2, rng.random() * 6.28)
    out += hiss

    # --- Low-mid gurgle body (water mass under the babble).
    body = band_noise(n, rng, 95.0, 260.0, order=2.0, tilt_db_oct=-2.0, rms=0.40)
    body *= 0.7 + 0.3 * periodic_osc(n, 2, 0.4) * periodic_osc(n, 3, 1.1)
    out += body

    # --- Bubbly resonant blips: rounder and lower (280-900 Hz), low-passed, fewer + quieter.
    blips = np.zeros(n)
    n_clusters = 22
    for _ in range(n_clusters):
        c_start = rng.random() * dur
        cluster_n = int(rng.integers(2, 5))
        for k in range(cluster_n):
            start = (c_start + 0.032 * k + rng.random() * 0.024) % dur
            f0 = float(rng.uniform(280.0, 900.0))
            up = rng.random() < 0.72
            ratio = float(rng.uniform(1.06, 1.42)) if up else float(rng.uniform(0.76, 0.94))
            bdur = float(rng.uniform(0.045, 0.12))
            tau = float(rng.uniform(0.014, 0.034))
            blip = chirp_blip(bdur, f0, f0 * ratio, tau, attack=float(rng.uniform(0.002, 0.005)),
                              harm2=float(rng.uniform(0.04, 0.14)), lp=2000.0)
            gain = float(rng.uniform(0.20, 0.50)) * (1.0 - 0.12 * k) * (0.65 + 0.35 * (f0 / 900.0))
            add_wrapped(blips, blip, start, gain)
    # A handful of isolated larger "plop" drops (lower, rounder).
    for _ in range(7):
        start = rng.random() * dur
        f0 = float(rng.uniform(260.0, 560.0))
        blip = chirp_blip(float(rng.uniform(0.10, 0.17)), f0, f0 * float(rng.uniform(1.2, 1.55)),
                          float(rng.uniform(0.026, 0.048)), attack=0.004, harm2=0.10, lp=1600.0)
        add_wrapped(blips, blip, start, float(rng.uniform(0.30, 0.55)))
    out += 0.62 * blips

    # Warm band-limit: cut sub rumble and roll off the highs smoothly.
    out = fft_filter(out, lo=70.0, hi=3600.0, order=2.0)
    return finalize(out, target_rms_db=-23.0, peak_ceiling_db=-6.0)


# ---------------------------------------------------------------------------
# 2) Lake waves loop (8.0 s)
# ---------------------------------------------------------------------------

def gen_lake_waves_loop(seed: int = 902) -> np.ndarray:
    """Stage 5.5: very soft lapping lake hush - slower/softer swells, darker water body, quiet
    rounded lapping (no bright fizz), lower RMS (-27.5 dBFS vs -25) and top rolled off at 2.5 kHz."""
    rng = np.random.default_rng(seed)
    dur = 8.0
    n = n_samples(dur)
    out = np.zeros(n)

    # Swell envelope: slow gentle lapping ~0.25 Hz + softer 0.375 Hz + faint ripple; shallower dips (0.22..1.0).
    swell = 0.5 + 0.5 * periodic_osc(n, 2, 0.35)           # 0.25 Hz, 2 big waves per loop
    swell2 = 0.5 + 0.5 * periodic_osc(n, 3, 2.1)           # 0.375 Hz
    swell3 = 0.5 + 0.5 * periodic_osc(n, 5, 4.0)           # 0.625 Hz, small ripple
    env = 0.26 + 0.74 * (0.76 * swell ** 1.8 + 0.24 * swell2 ** 2.2 + 0.06 * swell3 ** 2.0)
    env = env / float(np.max(env))
    env = 0.22 + 0.78 * env

    # Soft low-passed wave body: 55 Hz .. 820 Hz, dark tilt.
    body = band_noise(n, rng, 55.0, 820.0, order=2.0, tilt_db_oct=-3.6, rms=1.0)
    body *= periodic_env(n, rng, 0.15, 0.9, order=1.5, depth=0.14)
    out += body * env

    # Faint wash/ripple on the crest of each swell (water washing over sand) - much darker than Stage 3.
    ripple = band_noise(n, rng, 750.0, 2200.0, order=2.0, tilt_db_oct=-5.5, rms=0.11)
    ripple *= 0.40 * env ** 2.4 * (0.7 + 0.3 * periodic_osc(n, 7, 1.2))
    out += ripple

    # Very low soft "whump" of large slow water movement.
    low = band_noise(n, rng, 30.0, 90.0, order=2.0, rms=0.30)
    out += low * (0.35 + 0.65 * env)

    # Occasional gentle lapping wavelets - 3 per loop, wrapped, soft and low.
    splashes = np.zeros(n)
    for start, gain, peak_at, dur_s in ((1.35, 1.0, 0.18, 0.95), (4.95, 0.9, 0.22, 1.10), (6.75, 0.6, 0.14, 0.70)):
        st = t_axis(dur_s)
        e = env_swell(st, peak_at, peak_at, dur_s - peak_at)
        e2 = env_exp(st, 0.24, 0.03)
        s = band_noise(len(st), rng, 420.0, 2000.0, order=2.0, tilt_db_oct=-4.5, rms=1.0) * (0.60 * e + 0.40 * e2)
        s += 0.55 * band_noise(len(st), rng, 200.0, 700.0, order=2.0, rms=1.0) * e
        s = fade(s, 0.01, 0.14)
        # a few soft bubbles in the lapping tail
        for _ in range(3):
            ts = float(rng.uniform(0.05, dur_s * 0.55))
            f0 = float(rng.uniform(400.0, 900.0))
            b = chirp_blip(float(rng.uniform(0.05, 0.09)), f0, f0 * float(rng.uniform(1.08, 1.35)), 0.018,
                           attack=0.003, lp=2000.0)
            add_at(s, b, ts, 0.22)
        add_wrapped(splashes, s, start - 0.18, 0.22 * gain)
    out += splashes

    out = fft_filter(out, lo=28.0, hi=2500.0, order=2.0)
    return finalize(out, target_rms_db=-27.5, peak_ceiling_db=-8.0)


# ---------------------------------------------------------------------------
# 3) Frogs: three croak one-shots + an ambient chorus loop (12.0 s)
# ---------------------------------------------------------------------------

def formant_bank(x: np.ndarray, formants: list[tuple[float, float, float]], order: float = 2.0) -> np.ndarray:
    """Sum of narrow band-passed copies: (centre Hz, Q, gain)."""
    out = np.zeros(len(x))
    for fc, q, gain in formants:
        bw = fc / max(q, 0.5)
        y = fft_filter(x, lo=max(fc - 0.5 * bw, 20.0), hi=fc + 0.5 * bw, order=order)
        s = float(np.std(y))
        if s > 1e-9:
            out += gain * y / s
    return out


def gen_frog_croak(seed: int, variant: int) -> np.ndarray:
    """Pulsed frog croak: 25-45 Hz pulse train gated onto a pitched, formant-filtered carrier with pitch contour.

    variant 0: single "crooak" (1 syllable, ~0.62 s)
    variant 1: two-syllable "rib-bit" (~0.78 s)
    variant 2: three-note "rib-rib-bit" (~1.02 s), slightly higher and drier
    """
    rng = np.random.default_rng(seed)
    if variant == 0:
        dur, syllables = 0.62, [(0.03, 0.46, 1.0)]
        base_f = 560.0
        contour = 0.16
        formants = [(690.0, 3.2, 1.0), (1240.0, 3.8, 0.62), (2180.0, 4.5, 0.26)]
        rate0 = 33.0
        bw_breath = 0.10
    elif variant == 1:
        dur, syllables = 0.80, [(0.03, 0.24, 1.0), (0.30, 0.46, 1.0)]
        base_f = 760.0
        contour = 0.22
        formants = [(860.0, 3.0, 1.0), (1420.0, 4.0, 0.60), (2450.0, 5.0, 0.28)]
        rate0 = 37.0
        bw_breath = 0.09
    else:
        dur, syllables = 1.04, [(0.03, 0.19, 0.92), (0.26, 0.20, 1.0), (0.52, 0.44, 1.0)]
        base_f = 660.0
        contour = 0.28
        formants = [(760.0, 3.4, 1.0), (1310.0, 4.2, 0.66), (2280.0, 5.0, 0.24)]
        rate0 = 41.0
        bw_breath = 0.08

    t = t_axis(dur)
    n = len(t)
    # Syllable gate (smooth 15 ms edges, a touch of overlap between notes).
    gate = np.zeros(n)
    env_carrier = np.ones(n)
    pitch_mult = np.ones(n)
    for (s0, length, g) in syllables:
        st = np.clip((t - s0) / 0.018, 0.0, 1.0) * np.clip((s0 + length - t) / 0.030, 0.0, 1.0)
        st = st * st * (3.0 - 2.0 * st)
        gate = np.maximum(gate, g * st)
        # per-syllable pitch contour: rises to ~60 % of the syllable then sags (frog-like "rrrib-bit").
        frac = np.clip((t - s0) / max(length, 1e-5), 0.0, 1.0)
        arch = np.sin(np.pi * np.clip(frac, 0, 1)) ** 0.8
        sag = 1.0 - 0.10 * np.clip((frac - 0.55) / 0.45, 0.0, 1.0)
        pm = (1.0 + contour * (arch - 0.35)) * sag
        pitch_mult = np.where((t >= s0) & (t <= s0 + length), pm, pitch_mult)

    # Pulses: rate wobbles slightly within each syllable (pulse rate slows toward the end of a croak).
    rate = rate0 * (1.0 + 0.07 * np.sin(2.0 * np.pi * 1.9 * t + rng.random() * 6.28)
                    - 0.05 * np.clip(t / dur, 0, 1))
    phase_p = np.cumsum(rate) / SR
    frac_p = phase_p - np.floor(phase_p)
    # Percussive pulse shape: fast rise, exponential decay (sounds like the vocal-sac pulse).
    pulse = np.exp(-7.5 * frac_p) * np.clip(frac_p / 0.04, 0.0, 1.0)
    pulse = pulse - float(np.mean(pulse)) * 0.35

    # Carrier: pitched harmonic tone with contour, amplitude-modulated by the pulse train.
    f_inst = base_f * pitch_mult * (1.0 + 0.012 * np.sin(2.0 * np.pi * 6.5 * t + rng.random() * 6.28))
    ph = 2.0 * np.pi * np.cumsum(f_inst) / SR
    carrier = np.sin(ph) + 0.42 * np.sin(2.0 * ph + 0.6) + 0.18 * np.sin(3.0 * ph + 0.2)
    pulsed = carrier * (0.22 + 0.78 * pulse) * gate

    # Formant filtering shapes the throat resonance (two/three strong bands).
    voiced = formant_bank(pulsed, formants, order=2.0)
    # Keep a little of the raw pulsed carrier for body.
    voiced = 0.80 * voiced + 0.20 * pulsed

    # Subtle breath noise under the pulses (not a hiss; low-passed, gated by the same envelope).
    breath = band_noise(n, rng, 380.0, 2600.0, order=2.0, tilt_db_oct=-2.0, rms=1.0)
    breath *= gate * (0.55 + 0.45 * pulse)
    voiced += bw_breath * breath

    # Natural syllable-level amplitude envelope + tiny overall fade.
    voiced *= env_carrier
    voiced = fade(voiced, 0.006, 0.05)
    voiced = fft_filter(voiced, lo=140.0, hi=5200.0, order=2.0)
    return finalize(voiced, target_rms_db=-19.0, peak_ceiling_db=-3.0)


def gen_frogs_loop(seed: int = 903) -> np.ndarray:
    """Quiet 12 s frog chorus bed: several distant croaks (synthesised as pitched pulse trains) over a faint
    water lapping bed. All events wrap around the circular timeline."""
    rng = np.random.default_rng(seed)
    dur = 12.0
    n = n_samples(dur)
    out = np.zeros(n)

    def one_croak(f0: float, rate: float, notes: int, note_dur: float, gap: float, contour: float,
                  seed_local: int) -> np.ndarray:
        r2 = np.random.default_rng(seed_local)
        total = notes * (note_dur + gap) + 0.12
        t = t_axis(total)
        gate = np.zeros(len(t))
        pm = np.ones(len(t))
        for k in range(notes):
            s0 = k * (note_dur + gap)
            st = np.clip((t - s0) / 0.02, 0, 1) * np.clip((s0 + note_dur - t) / 0.035, 0, 1)
            st = st * st * (3 - 2 * st)
            gate = np.maximum(gate, st * (0.85 + 0.15 * (k == notes - 1)))
            frac = np.clip((t - s0) / note_dur, 0, 1)
            pm = np.where((t >= s0) & (t <= s0 + note_dur), 1.0 + contour * (np.sin(np.pi * frac) ** 0.8 - 0.35), pm)
        ph_p = np.cumsum(rate * (1.0 + 0.06 * np.sin(2 * np.pi * 2.1 * t + r2.random() * 6.28))) / SR
        frac_p = ph_p - np.floor(ph_p)
        pulse = np.exp(-7.5 * frac_p) * np.clip(frac_p / 0.04, 0, 1)
        ph = 2 * np.pi * np.cumsum(f0 * pm) / SR
        carrier = np.sin(ph) + 0.4 * np.sin(2 * ph + 0.5) + 0.16 * np.sin(3 * ph + 0.1)
        x = carrier * (0.22 + 0.78 * pulse) * gate
        x = 0.8 * formant_bank(x, [(f0 * 1.22, 3.2, 1.0), (f0 * 1.22 * 1.85, 4.0, 0.6), (f0 * 1.22 * 3.1, 5.0, 0.24)]) + 0.2 * x
        return fade(x, 0.005, 0.04)

    # (start_s, f0, rate, notes, note_dur, gap, contour, gain, seed)
    calls = [
        (0.35, 560.0, 33.0, 1, 0.44, 0.10, 0.16, 0.95, 11),
        (1.75, 720.0, 38.0, 2, 0.22, 0.07, 0.22, 0.72, 12),
        (3.25, 430.0, 27.0, 1, 0.52, 0.10, 0.13, 0.85, 13),
        (4.50, 640.0, 43.0, 3, 0.17, 0.06, 0.24, 0.62, 14),
        (6.05, 820.0, 40.0, 2, 0.20, 0.06, 0.24, 0.50, 15),
        (7.20, 500.0, 30.0, 1, 0.48, 0.10, 0.15, 0.80, 16),
        (8.55, 760.0, 36.0, 2, 0.23, 0.07, 0.22, 0.66, 17),
        (9.85, 470.0, 28.0, 1, 0.50, 0.10, 0.14, 0.72, 18),
        (10.95, 700.0, 42.0, 3, 0.16, 0.06, 0.25, 0.55, 19),
    ]
    frogs = np.zeros(n)
    for (start, f0, rate, notes, note_dur, gap, contour, gain, s) in calls:
        c = one_croak(f0, rate, notes, note_dur, gap, contour, s)
        add_wrapped(frogs, c, start, gain)
    # Slight distance colouring: roll off top end, add a touch of short diffuse echo (wrap-around).
    frogs = fft_filter(frogs, lo=160.0, hi=3600.0, order=2.0)
    echo = np.zeros(n)
    add_wrapped(echo, frogs, 0.19, 0.22)
    add_wrapped(echo, frogs, 0.37, 0.10)
    frogs += fft_filter(echo, lo=180.0, hi=2400.0, order=2.0)
    # Normalise frogs to a consistent unit RMS for mixing, then add a quiet lapping water bed.
    frogs /= max(float(np.std(frogs)), 1e-9)

    bed = band_noise(n, rng, 90.0, 1400.0, order=2.0, tilt_db_oct=-3.0, rms=1.0)
    swell = 0.45 + 0.35 * periodic_osc(n, 4, 0.7) + 0.20 * periodic_osc(n, 7, 2.3)
    bed *= np.clip(swell, 0.08, 1.2)
    bed = fft_filter(bed, lo=40.0, hi=2600.0, order=2.0)
    bed /= max(float(np.std(bed)), 1e-9)

    out = 0.70 * frogs + 0.42 * bed
    return finalize(out, target_rms_db=-25.0, peak_ceiling_db=-6.0)


# ---------------------------------------------------------------------------
# 4) Waterfall roar loop (6.0 s)
# ---------------------------------------------------------------------------

def gen_fall_loop(seed: int = 904) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 6.0
    n = n_samples(dur)
    out = np.zeros(n)

    # Stage 5.5: soft roar built from low-mid bands (70-5200 Hz, pink-ish/dark tilt); the 3-8 kHz spray hiss
    # of Stage 3 is reduced to a whisper and the whole loop is low-passed at 3.8 kHz.
    bands = [
        # lo,     hi,     tilt,  rms,  AM cycle list (per 6 s),       AM depth
        (70.0, 240.0, -1.8, 1.00, (2, 3, 5), 0.24),
        (200.0, 700.0, -2.5, 0.88, (3, 5, 8), 0.22),
        (600.0, 1500.0, -3.6, 0.46, (4, 7, 11, 14), 0.20),
        (1350.0, 3000.0, -5.2, 0.16, (6, 9, 13, 19), 0.22),
        (2800.0, 5200.0, -7.5, 0.035, (8, 15), 0.26),
    ]
    for lo, hi, tilt, rms, cycles, depth in bands:
        band = band_noise(n, rng, lo, hi, order=2.0, tilt_db_oct=tilt, rms=rms)
        am = np.ones(n)
        for c in cycles:
            am *= 1.0 + depth * periodic_osc(n, c, rng.random() * 6.28)
        # slow turbulence: periodic low-passed noise envelope (0.3-3 Hz), mostly > 0.75, occasional surges.
        turb = periodic_env(n, rng, 0.3, 3.2, order=1.5, depth=0.26, mean=1.0)
        turb = np.clip(turb, 0.58, 1.42)
        out += band * am * turb

    # Slow heavy surge in the low rumble (water mass tumbling), 0.33 Hz and 0.5 Hz components.
    surge = 0.72 + 0.20 * periodic_osc(n, 2, 0.9) + 0.12 * periodic_osc(n, 3, 3.3) + 0.06 * periodic_osc(n, 5, 0.2)
    low = band_noise(n, rng, 32.0, 85.0, order=2.0, tilt_db_oct=-1.0, rms=0.60)
    out += low * np.clip(surge, 0.3, 1.3)

    # Low "gulps" / tumbling pockets: soft low bubbles inside the roar (barely distinct, adds life).
    gulps = np.zeros(n)
    for _ in range(16):
        start = rng.random() * dur
        f0 = float(rng.uniform(95.0, 240.0))
        b = chirp_blip(float(rng.uniform(0.07, 0.16)), f0, f0 * float(rng.uniform(1.15, 1.6)),
                       float(rng.uniform(0.03, 0.06)), attack=0.006, harm2=0.2, lp=900.0)
        add_wrapped(gulps, b, start, float(rng.uniform(0.35, 0.8)))
    out += 0.42 * gulps

    # Warm band-limit: no DC/sub rumble leak and a soft top roll-off (3.8 kHz).
    out = fft_filter(out, lo=30.0, hi=3800.0, order=2.0)
    return finalize(out, target_rms_db=-18.0, peak_ceiling_db=-5.0)


# ---------------------------------------------------------------------------
# 5) Underwater ambience loop (8.0 s)
# ---------------------------------------------------------------------------

def gen_underwater_loop(seed: int = 905) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 8.0
    n = n_samples(dur)
    out = np.zeros(n)

    # Pressure rumble: 40-120 Hz heavy + 110-300 Hz rolling motion, slow irregular modulation.
    rumble_a = band_noise(n, rng, 40.0, 115.0, order=2.0, tilt_db_oct=-1.0, rms=1.0)
    rumble_a *= np.clip(periodic_env(n, rng, 0.2, 0.8, order=1.5, depth=0.28, mean=1.0), 0.55, 1.45)
    out += 1.0 * rumble_a

    rumble_b = band_noise(n, rng, 110.0, 300.0, order=2.0, tilt_db_oct=-3.0, rms=0.78)
    am = 1.0 + 0.22 * periodic_osc(n, 2, 0.3) + 0.16 * periodic_osc(n, 3, 1.7) + 0.10 * periodic_osc(n, 5, 4.2)
    out += rumble_b * am

    # Muffled mid "water wall" (300-900 Hz), quite dark: distance / ear-canal low-pass feel.
    mid = band_noise(n, rng, 300.0, 950.0, order=2.0, tilt_db_oct=-5.0, rms=0.34)
    mid *= np.clip(periodic_env(n, rng, 0.25, 1.5, order=1.5, depth=0.30, mean=1.0), 0.4, 1.6)
    out += mid

    # High-ish muffled wash (1-2.2 kHz) at very low level so it does not sound like pure sub-bass.
    wash = band_noise(n, rng, 900.0, 2000.0, order=2.0, tilt_db_oct=-5.5, rms=0.05)
    out += wash * (0.7 + 0.3 * periodic_osc(n, 3, 0.8))

    # Occasional soft bubble blips: low-mid sine chirps, muffled, wrapped around the loop.
    bubbles = np.zeros(n)
    for _ in range(18):
        start = rng.random() * dur
        f0 = float(rng.uniform(380.0, 1050.0))
        b = chirp_blip(float(rng.uniform(0.07, 0.17)), f0, f0 * float(rng.uniform(1.25, 2.0)),
                       float(rng.uniform(0.028, 0.070)), attack=float(rng.uniform(0.003, 0.010)),
                       harm2=0.08, lp=1500.0)
        add_wrapped(bubbles, b, start, float(rng.uniform(0.28, 0.75)))
    # Two clusters of small bubbles (air escaping).
    for c_start in (2.15, 5.80):
        for k in range(5):
            f0 = float(rng.uniform(520.0, 1100.0))
            b = chirp_blip(float(rng.uniform(0.05, 0.10)), f0, f0 * float(rng.uniform(1.3, 1.8)),
                           float(rng.uniform(0.018, 0.04)), attack=0.004, harm2=0.06, lp=1500.0)
            add_wrapped(bubbles, b, (c_start + 0.07 * k + rng.random() * 0.03) % dur, float(rng.uniform(0.30, 0.55)))
    out += 0.68 * bubbles

    # Dark low-pass overall to keep everything "underwater" (Stage 5.5: darker 1.7 kHz top, lower RMS).
    out = fft_filter(out, lo=28.0, hi=1700.0, order=2.0)
    return finalize(out, target_rms_db=-22.0, peak_ceiling_db=-6.0)


# ---------------------------------------------------------------------------
# 6) Dive splash one-shot (1.3 s)
# ---------------------------------------------------------------------------

def gen_dive_splash(seed: int = 906) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 1.32
    n = n_samples(dur)
    t = np.arange(n, dtype=np.float64) / SR
    out = np.zeros(n)

    # 1) Initial impact: low thump (pitch-dropping sub + body) + short low-mid thud noise.
    f = 42.0 + 78.0 * np.exp(-t * 26.0)
    ph = 2.0 * np.pi * np.cumsum(f) / SR
    thump = np.sin(ph) * np.exp(-t / 0.11) * np.clip(t / 0.003, 0.0, 1.0)
    out += 0.62 * thump
    thud = band_noise(n, rng, 55.0, 320.0, order=2.0, tilt_db_oct=-2.0, rms=1.0) * env_exp(t, 0.075, 0.002)
    out += 0.55 * thud

    # 2) Splash burst: soft broadband noise splashing up, fast attack, ~0.25 s decay (Stage 5.5: darker tilt).
    burst = band_noise(n, rng, 260.0, 4800.0, order=2.0, tilt_db_oct=-3.2, rms=1.0)
    e_burst = env_exp(t, 0.16, 0.004) * (0.75 + 0.25 * np.exp(-t / 0.02))
    burst *= e_burst
    # add a short flam: second burst 25 ms later (water sheet collapsing)
    add_at(burst, band_noise(n - int(0.025 * SR), rng, 500.0, 5200.0, order=2.0, tilt_db_oct=-3.0, rms=1.0)
           * env_exp(t[:n - int(0.025 * SR)], 0.12, 0.008), 0.025, 0.7)
    out += 0.95 * burst

    # 3) Spray hiss tail: high band dissolving over ~0.6 s.
    spray = band_noise(n, rng, 2200.0, 5600.0, order=2.0, tilt_db_oct=-4.5, rms=1.0) * env_exp(t, 0.24, 0.03)
    out += 0.14 * spray

    # 4) Bubbly tail: many rising sine chirps over 0.08-1.05 s, density and gain decaying with time.
    bubbles = np.zeros(n)
    for _ in range(34):
        start = float(0.07 + 0.98 * (rng.random() ** 1.25))
        age = start / 1.05
        f0 = float(rng.uniform(320.0, 1500.0))
        b = chirp_blip(float(rng.uniform(0.04, 0.11)), f0, f0 * float(rng.uniform(1.25, 2.1)),
                       float(rng.uniform(0.014, 0.040)), attack=float(rng.uniform(0.0008, 0.003)),
                       harm2=float(rng.uniform(0.05, 0.18)), lp=float(rng.uniform(2200.0, 4800.0)))
        g = float(rng.uniform(0.28, 0.70)) * (1.0 - 0.72 * age)
        add_at(bubbles, b, start, g)
    # small tight bubble cluster right at entry (entrained air)
    for k in range(9):
        start = 0.035 + 0.022 * k + rng.random() * 0.012
        f0 = float(rng.uniform(500.0, 1300.0))
        b = chirp_blip(float(rng.uniform(0.03, 0.07)), f0, f0 * float(rng.uniform(1.2, 1.7)),
                       float(rng.uniform(0.010, 0.026)), attack=0.001, harm2=0.1, lp=4500.0)
        add_at(bubbles, b, start, float(rng.uniform(0.35, 0.65)))
    out += 0.72 * bubbles

    # 5) Low gurgle wash under the bubbles (muffled mid noise decaying).
    gurgle = band_noise(n, rng, 220.0, 1100.0, order=2.0, tilt_db_oct=-3.0, rms=1.0) * env_exp(t, 0.30, 0.03)
    gurgle *= 0.75 + 0.25 * np.sin(2.0 * np.pi * 11.0 * t + 0.5)
    out += 0.26 * gurgle

    out = fft_filter(out, lo=30.0, hi=6500.0, order=2.0)
    out = fade(out, 0.003, 0.20)
    return finalize(out, target_rms_db=-16.5, peak_ceiling_db=-3.0)


# ---------------------------------------------------------------------------
# 7) Ear pressure loop (6.0 s)
# ---------------------------------------------------------------------------

def gen_ear_pressure_loop(seed: int = 907) -> np.ndarray:
    rng = np.random.default_rng(seed)
    dur = 6.0
    n = n_samples(dur)
    out = np.zeros(n)

    # Gentle low throb: 0.5 Hz (3 cycles / loop) + 0.333 Hz (2 cycles) pulse envelope, never fully closing.
    throb = 0.62 + 0.24 * periodic_osc(n, 3, 0.4) + 0.14 * periodic_osc(n, 2, 1.9)
    throb = np.clip(throb, 0.12, 1.25) ** 1.4

    # Low muffled rumble 35-110 Hz (filtered noise) with the throb.
    rumble = band_noise(n, rng, 35.0, 110.0, order=2.0, tilt_db_oct=-1.0, rms=1.0)
    rumble *= 1.0 + 0.20 * periodic_osc(n, 5, 0.9)          # 0.833 Hz small flutter
    out += 0.95 * rumble * throb

    # Heartbeat-like low sine layers: integer cycles over 6 s -> 0.25 Hz apart (48, 60, 84, 96 Hz).
    for freq, amp, cyc, ph0 in ((48.0, 0.34, 3, 0.0), (60.0, 0.22, 3, 1.3), (84.0, 0.16, 2, 2.2), (96.0, 0.10, 5, 0.6)):
        s = np.sin(2.0 * np.pi * freq * np.arange(n) / SR + ph0)
        slow = 0.55 + 0.45 * periodic_osc(n, cyc, ph0 + 0.7)
        out += amp * s * slow

    # Muffled inner-ear body thump (soft 110-220 Hz band, follows the throb).
    body = band_noise(n, rng, 110.0, 230.0, order=2.0, tilt_db_oct=-3.0, rms=0.30)
    out += 0.42 * body * throb

    # Faint high ringing / tinnitus 3-5 kHz, barely audible: two close narrow-band tones with slow beating
    # (frequencies chosen as integer cycles over 6 s: 3900 Hz and 4602 Hz -> 2 Hz beat).
    ring = np.zeros(n)
    for freq, amp in ((3900.0, 1.0), (4602.0, 0.55), (3300.0, 0.25)):
        ring += amp * np.sin(2.0 * np.pi * freq * np.arange(n) / SR + rng.random() * 6.28)
    # add a sliver of narrow-band noise around 4 kHz so it sounds like tinnitus rather than a synth tone
    ring_noise = band_noise(n, rng, 3700.0, 4800.0, order=3.0, rms=1.0)
    ring = 0.62 * (ring / 1.55) + 0.38 * ring_noise
    ring_env = 0.45 + 0.30 * periodic_osc(n, 3, 2.6) + 0.25 * periodic_osc(n, 2, 0.2)
    ring = ring * np.clip(ring_env, 0.05, 1.2)
    out += 0.040 * ring        # ~28 dB below the rumble: present, never piercing (Stage 5.5: softer)

    # Very low airy sub tail (25-40 Hz) for weight, plus slight overall shaping.
    sub = band_noise(n, rng, 24.0, 40.0, order=2.0, rms=0.22)
    out += sub * (0.6 + 0.4 * periodic_osc(n, 3, 1.1))

    out = fft_filter(out, lo=22.0, hi=6500.0, order=2.0)
    return finalize(out, target_rms_db=-22.0, peak_ceiling_db=-6.0)


# ---------------------------------------------------------------------------
# Registry + output
# ---------------------------------------------------------------------------

SOUNDS = [
    # (name, generator, loop, target description)
    ("S_Water_Stream_Loop", lambda: gen_stream_loop(901), True,
     "Stage 5.5 gentle river/stream: soft filtered pink-ish noise bed (170-2500 Hz, dark tilt, top rolled off at 3.6 kHz), low-mid body, round low-passed bubbly chirp blips; no harsh hiss; -23 dBFS RMS; 7 s seamless loop."),
    ("S_Water_LakeWaves_Loop", lambda: gen_lake_waves_loop(902), True,
     "Stage 5.5 soft lapping lake hush: dark 55-820 Hz water body with shallow 0.25/0.375 Hz swell envelope, low whump, faint crest wash and 3 quiet low lapping wavelets; top rolled off at 2.5 kHz; -27.5 dBFS RMS; 8 s seamless loop."),
    ("S_Frog_Croak_1", lambda: gen_frog_croak(911, 0), False,
     "Frog croak 1: single low 'crooak' (33 Hz pulse train gated onto a 560 Hz carrier, formants 690/1240/2180 Hz, rising-falling pitch)."),
    ("S_Frog_Croak_2", lambda: gen_frog_croak(912, 1), False,
     "Frog croak 2: two-syllable 'rib-bit' (37 Hz pulses, 760 Hz carrier, formants 860/1420/2450 Hz)."),
    ("S_Frog_Croak_3", lambda: gen_frog_croak(913, 2), False,
     "Frog croak 3: three-note 'rib-rib-bit' (41 Hz pulses, 660 Hz carrier, formants 760/1310/2280 Hz)."),
    ("S_Water_Frogs", lambda: gen_frogs_loop(903), True,
     "Quiet 12 s ambient frog chorus bed: nine distant pulse-train croaks at 430-820 Hz with short diffuse echo over a faint lapping-water bed; seamless loop."),
    ("S_Water_Fall_Loop", lambda: gen_fall_loop(904), True,
     "Stage 5.5 soft waterfall roar: 70-3000 Hz low-mid bands with dark tilt (high spray reduced to a whisper), slow turbulence modulation, 32-85 Hz surge and soft low gulps; top rolled off at 3.8 kHz; -18 dBFS RMS; 6 s seamless loop."),
    ("S_Water_Underwater_Loop", lambda: gen_underwater_loop(905), True,
     "Stage 5.5 muffled underwater ambience: 40-300 Hz pressure rumble, dark 300-950 Hz body, faint muffled wash, soft low-passed bubble blips; rolled off at 1.7 kHz; -22 dBFS RMS; 8 s seamless loop."),
    ("S_Water_Dive_Splash", lambda: gen_dive_splash(906), False,
     "Stage 5.5 splash entry one-shot (1.32 s): soft 40-120 Hz thump, darker splash burst with flam, quiet spray, rising bubble chirps in a decaying tail; rolled off at 6.5 kHz; -16.5 dBFS RMS."),
    ("S_Water_EarPressure_Loop", lambda: gen_ear_pressure_loop(907), True,
     "Stage 5.5 ear-pressure layer: gentle 0.33/0.5 Hz pulsed 35-110 Hz rumble + 48/60/84/96 Hz sine throb, muffled 110-230 Hz body and barely audible 3.3-4.6 kHz tinnitus ringing (softer); -22 dBFS RMS; 6 s seamless loop."),
]


def write_wav(path: Path, x: np.ndarray) -> None:
    x = np.clip(x, -1.0, 1.0)
    # 2 LSB triangular dither (deterministic) avoids inter-sample quantisation harshness on quiet tails.
    rng = np.random.default_rng(1234)
    dither = (rng.random(len(x)) - rng.random(len(x))) / 32768.0
    pcm = np.clip(np.round((x + dither) * 32767.0), -32768, 32767).astype(np.int16)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true", help="re-synthesise even if the WAV already exists")
    args = ap.parse_args()
    t0 = time.time()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    entries = []
    for name, fn, is_loop, desc in SOUNDS:
        path = OUT_DIR / f"{name}.wav"
        if path.is_file() and not args.force:
            with wave.open(str(path), "rb") as w:
                nfr = w.getnframes()
                dur = nfr / float(w.getframerate())
                raw = np.frombuffer(w.readframes(nfr), dtype=np.int16).astype(np.float64) / 32768.0
            entry = {
                "name": name, "wav": f"Audio/{name}.wav", "sound_wave": f"/Game/Audio/Water/{name}.{name}",
                "loop": is_loop, "duration_s": round(dur, 3), "channels": 1, "sample_rate": SR, "bit_depth": 16,
                "description": desc, "bytes": path.stat().st_size,
                "peak_dbfs": round(20 * float(np.log10(max(float(np.max(np.abs(raw))), 1e-9))), 2),
                "rms_dbfs": round(20 * float(np.log10(max(float(np.sqrt(np.mean(raw ** 2))), 1e-9))), 2),
            }
            entries.append(entry)
            continue

        x = fn()
        # sanity: no NaNs / infs, never clip
        if not np.all(np.isfinite(x)):
            raise RuntimeError(f"{name}: non-finite samples")
        peak = float(np.max(np.abs(x)))
        rms = float(np.sqrt(np.mean(x ** 2)))
        if peak >= 0.999:
            raise RuntimeError(f"{name}: would clip (peak {peak:.4f})")
        write_wav(path, x)
        entry = {
            "name": name, "wav": f"Audio/{name}.wav", "sound_wave": f"/Game/Audio/Water/{name}.{name}",
            "loop": is_loop, "duration_s": round(len(x) / SR, 3), "channels": 1, "sample_rate": SR, "bit_depth": 16,
            "description": desc, "bytes": path.stat().st_size,
            "peak_dbfs": round(20 * float(np.log10(max(peak, 1e-9))), 2),
            "rms_dbfs": round(20 * float(np.log10(max(rms, 1e-9))), 2),
            "spectrum": synth_spectrum_summary(x),
        }
        if is_loop:
            entry["loop_health"] = loop_health(x)
        entries.append(entry)
        lh = entry.get("loop_health")
        extra = f"  seam {lh['seam_step']:.4f} (p99 step {lh['p99_step']:.4f}, ok={lh['seam_ok']})" if lh else ""
        print(f"[water-audio] {name:<24} {entry['duration_s']:.2f}s  peak {entry['peak_dbfs']:.1f} dBFS  rms {entry['rms_dbfs']:.1f} dBFS  {entry['bytes']/1024:.0f} KB{extra}", flush=True)

    manifest = {
        "schema": 1,
        "generated_by": "Scripts/water/synthesize_water_audio.py",
        "stage": "Stage 5.5 (Agent AUDIO): softer/warmer water loops with lower RMS; originally Stage 3 water engine - Agent A9",
        "origin": "Original procedural synthesis with numpy (no third-party samples: only filtered noise, sines and sine chirps). Owned by ExoWorld, released CC0 1.0.",
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "format": {"sample_rate": SR, "bit_depth": 16, "channels": 1, "container": "WAV (PCM)", "dither": "deterministic 1 LSB triangular"},
        "import_path": "/Game/Audio/Water",
        "loop_method": "Circular synthesis on an N-sample timeline: FFT-filtered noise is N-periodic, modulation oscillators use integer cycles per loop, discrete events are added with wrap-around. No crossfade is required; loop_health.seam_step vs. p99_step documents continuity.",
        "sounds": entries,
        "total_bytes": sum(e["bytes"] for e in entries),
        "total_seconds": round(sum(e["duration_s"] for e in entries), 3),
    }
    (OUT_DIR / "audio_manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"[water-audio] Done in {time.time() - t0:.1f}s: {len(entries)} sounds, {manifest['total_bytes'] / 1024:.0f} KB total, {manifest['total_seconds']:.1f} s")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        sys.exit(1)
