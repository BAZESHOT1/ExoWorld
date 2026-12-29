#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent AUDIO) - shared numpy DSP helpers for the audio synthesis scripts.

Pure numpy, no third-party audio/sample dependencies. All generated material is original procedural
synthesis owned by ExoWorld and released as CC0 1.0.
Output convention: 44.1 kHz, 16-bit signed PCM, mono WAV.
"""
from __future__ import annotations

import wave
from pathlib import Path

import numpy as np

SR = 44100


# ---------------------------------------------------------------------------
# Basic building blocks
# ---------------------------------------------------------------------------

def n_samples(dur: float) -> int:
    return int(round(dur * SR))


def t_axis(dur: float) -> np.ndarray:
    return np.arange(n_samples(dur), dtype=np.float64) / SR


def white(n: int, rng: np.random.Generator) -> np.ndarray:
    return rng.standard_normal(n)


def fft_filter(x: np.ndarray, lo: float | None = None, hi: float | None = None, order: float = 2.0,
               tilt_db_oct: float = 0.0) -> np.ndarray:
    """Zero-phase Butterworth-like magnitude filter in the frequency domain (circular -> loops stay periodic)."""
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
    """Unit-RMS (or `rms`) band-limited noise."""
    y = fft_filter(white(n, rng), lo=lo, hi=hi, order=order, tilt_db_oct=tilt_db_oct)
    return norm_rms(y) * rms


def norm_rms(x: np.ndarray) -> np.ndarray:
    s = float(np.std(x))
    return x / (s if s > 1e-12 else 1.0)


def soft_attack(t: np.ndarray, attack: float) -> np.ndarray:
    """Raised-cosine attack 0 -> 1 (no slope discontinuity, soft onset without a click)."""
    a = np.clip(t / max(attack, 1e-6), 0.0, 1.0)
    return 0.5 - 0.5 * np.cos(np.pi * a)


def env_exp(t: np.ndarray, tau: float, attack: float = 0.001) -> np.ndarray:
    return np.exp(-t / max(tau, 1e-5)) * np.clip(t / max(attack, 1e-6), 0.0, 1.0)


def env_soft(t: np.ndarray, tau: float, attack: float = 0.002) -> np.ndarray:
    """Exponential decay with a smooth raised-cosine attack (gentler than env_exp's linear ramp)."""
    return np.exp(-t / max(tau, 1e-5)) * soft_attack(t, attack)


def env_swell(t: np.ndarray, peak: float, rise: float, fall: float) -> np.ndarray:
    """Asymmetric smooth swell: 0 -> 1 at t=peak -> 0 at end (sin^2 / cos^2)."""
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
    if a > 1:
        y[:a] *= np.linspace(0.0, 1.0, a) ** 2
    if b > 1:
        y[-b:] *= np.linspace(1.0, 0.0, b) ** 2
    return y


def add_at(dst: np.ndarray, src: np.ndarray, start_s: float, gain: float = 1.0) -> None:
    i = int(round(start_s * SR))
    if i >= len(dst) or i < 0:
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


def sine_mode(t: np.ndarray, f0: float, decay: float, phase: float = 0.0, glide: float = 0.0) -> np.ndarray:
    """Damped sine 'mode' with optional fractional pitch glide (glide is relative change per second)."""
    f = f0 * (1.0 + glide * t)
    ph = 2.0 * np.pi * np.cumsum(f) / SR + phase
    return np.sin(ph) * np.exp(-t / max(decay, 1e-5))


def finalize(x: np.ndarray, target_rms_db: float, peak_ceiling_db: float) -> np.ndarray:
    """Scale to a target RMS, but never above the peak ceiling (lowers RMS if the crest factor is high)."""
    rms = float(np.sqrt(np.mean(x ** 2)))
    peak = float(np.max(np.abs(x)))
    if rms < 1e-12 or peak < 1e-12:
        return x
    g_rms = (10.0 ** (target_rms_db / 20.0)) / rms
    g_peak = (10.0 ** (peak_ceiling_db / 20.0)) / peak
    return x * min(g_rms, g_peak)


def crackle(dur: float, rng: np.random.Generator, count: int, t0: float, t1: float, lo: float, hi: float,
            tau: tuple[float, float], gain: tuple[float, float], decay_with_t: bool = True) -> np.ndarray:
    """Sparse bank of short band-limited micro-pops (splinters, debris crumble, stress ticks)."""
    buf = np.zeros(n_samples(dur))
    span = max(t1 - t0, 1e-3)
    for _ in range(int(count)):
        u = float(rng.random())
        st = t0 + span * (u ** 1.25)
        tt = t_axis(0.06)
        f_lo = float(rng.uniform(lo, max(lo + 1.0, hi * 0.6)))
        f_hi = float(min(hi, f_lo * rng.uniform(1.6, 2.6)))
        pop = fft_filter(white(len(tt), rng), lo=f_lo, hi=f_hi, order=2.0, tilt_db_oct=-3.5)
        pop *= env_exp(tt, float(rng.uniform(*tau)), 0.0006)
        g = float(rng.uniform(*gain))
        if decay_with_t:
            g *= max(0.15, 1.0 - 0.8 * (st - t0) / span)
        add_at(buf, norm_rms(pop), st, gain=g)
    return buf


# ---------------------------------------------------------------------------
# Diagnostics / output
# ---------------------------------------------------------------------------

def loop_health(x: np.ndarray) -> dict:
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


def spectrum_summary(x: np.ndarray, bands: list[tuple[float, float]] | None = None) -> dict:
    """Band-energy summary (fraction of total power) for manifests / QA reports."""
    n = len(x)
    X = np.abs(np.fft.rfft(x)) ** 2
    f = np.fft.rfftfreq(n, 1.0 / SR)
    tot = float(np.sum(X)) + 1e-12
    if bands is None:
        bands = [(20, 120), (120, 400), (400, 1500), (1500, 4000), (4000, 9000), (9000, 20000)]
    out = {}
    for lo, hi in bands:
        m = (f >= lo) & (f < hi)
        out[f"{lo}-{hi}Hz"] = round(float(np.sum(X[m]) / tot), 3)
    # spectral centroid + roll-off (95% energy) as simple "brightness" metrics
    mag = np.abs(np.fft.rfft(x)) ** 2
    centroid = float(np.sum(f * mag) / (np.sum(mag) + 1e-12))
    cum = np.cumsum(mag) / (np.sum(mag) + 1e-12)
    rolloff = float(f[int(np.searchsorted(cum, 0.95))]) if len(f) else 0.0
    out["centroid_hz"] = round(centroid, 1)
    out["rolloff95_hz"] = round(rolloff, 1)
    return out


def measure(x: np.ndarray) -> dict:
    peak = float(np.max(np.abs(x))) if len(x) else 0.0
    rms = float(np.sqrt(np.mean(x ** 2))) if len(x) else 0.0
    return {
        "peak_dbfs": round(20.0 * float(np.log10(max(peak, 1e-9))), 2),
        "rms_dbfs": round(20.0 * float(np.log10(max(rms, 1e-9))), 2),
    }


def write_wav(path: Path, x: np.ndarray, dither_seed: int = 4321) -> None:
    x = np.clip(x, -1.0, 1.0)
    rng = np.random.default_rng(dither_seed)
    dither = (rng.random(len(x)) - rng.random(len(x))) / 32768.0
    pcm = np.clip(np.round((x + dither) * 32767.0), -32768, 32767).astype(np.int16)
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())
