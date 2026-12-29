#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent AUDIO) - synthesize softer, richer layered tree / shrub SFX.

Replaces the Stage 2 placeholder vegetation sounds with layered, warmer, lower-RMS pick-and-choose SFX:
  /Game/Audio/Trees (new primary set used by AExoAlderActor via ExoAudio::PlayTreeEvent):
    S_TreeChop_1..5       axe chop: muffled wooden knock/thunk + soft thock body + splinter crackle + debris/leaf rustle
    S_TreeChopBreak_1..3  felling notch: deeper split pops + fibrous tearing + splinter crackle + leaf rustle
    S_TreeCreak_1..3      subtle trunk/branch stress creak + sparse stress crackle
    S_TreeFall_1..3       falling whoosh through branches (slow swell, flutter, accelerating branch crackle, leaf rustle)
    S_TreeImpact_1..3     heavy dull thud (soft-attack sub thump, no harsh clap) + branch snaps + leaf burst + debris crumble
    S_ShrubSnap_1..3      soft twig snap + fibre tear + leaf shake
  /Game/Audio/Vegetation (legacy names kept, regenerated with the same improved algorithms so ExoTreeActor /
    ExoPlayerCharacter shrub breaks / vegetation effects get the softer sounds without code edits):
    S_Chop_Wood_1..3, S_Chop_Break_1..2, S_TreeCreak_1..2, S_TreeFall_1..2, S_TreeImpact_1..2,
    S_LeavesRustle_1..2, S_ShrubBreak_1..2

All sounds are original procedural numpy synthesis (no samples) - CC0 1.0. Output: 44.1 kHz, 16-bit, mono WAV in
SourceArt/Trees/Audio/ and SourceArt/Vegetation/Audio/ plus audio_manifest.json files.

Usage:  python Scripts/audio/synthesize_audio_stage55.py [--force]
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from audio_dsp import (  # noqa: E402
    SR, add_at, band_noise, crackle, env_exp, env_soft, env_swell, fade, fft_filter, finalize, loop_health,
    measure, norm_rms, sine_mode, soft_attack, spectrum_summary, t_axis, white, write_wav,
)

ROOT = Path(__file__).resolve().parents[2]
TREES_DIR = ROOT / "SourceArt" / "Trees" / "Audio"
VEG_DIR = ROOT / "SourceArt" / "Vegetation" / "Audio"


# ---------------------------------------------------------------------------
# Tree / shrub generators (Stage 5.5)
# ---------------------------------------------------------------------------

def gen_tree_chop(seed: int, variant: int) -> np.ndarray:
    """Axe chop: muffled wooden knock/thunk + soft thock body + splinter crackle + small debris/leaf rustle."""
    rng = np.random.default_rng(seed)
    dur = 0.68 + 0.10 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    base = 90.0 + 10.5 * variant + 4.0 * rng.random()          # 90..136 Hz body pitch per variant
    attack = 0.0024 + 0.0012 * rng.random()

    # 1) Muffled wooden knock / thunk: damped modes with small downward glide, raised-cosine onset.
    modes = ((1.0, 0.105, 1.00, -0.10), (1.52, 0.074, 0.62, -0.06), (2.18, 0.050, 0.38, 0.02),
             (3.05, 0.031, 0.20, 0.05), (4.10, 0.019, 0.10, 0.08))
    knock = np.zeros(n)
    for mult, dec, amp, glide in modes:
        f = base * mult * (1.0 + 0.02 * rng.standard_normal())
        knock += amp * sine_mode(t, f, dec * (1.0 + 0.15 * rng.standard_normal()), rng.random() * 6.28, glide=glide)
    out += 0.95 * knock * soft_attack(t, attack)

    # 2) Soft "thock" noise body (low-mid, 30-45 ms) - the axe sinking into wet wood.
    thock = fft_filter(white(n, rng), lo=110, hi=600 + 40 * variant, order=2.0, tilt_db_oct=-2.5)
    thock *= env_soft(t, 0.030 + 0.008 * rng.random(), attack + 0.002)
    out += 0.60 * norm_rms(thock)

    # 3) Axe bite / splinter: mid band, soft onset, no bright broadband crack.
    bite = fft_filter(white(n, rng), lo=420, hi=2000 + 220 * variant, order=2.0, tilt_db_oct=-3.8)
    bite *= env_soft(t, 0.022 + 0.006 * rng.random(), 0.0022 + 0.001 * rng.random())
    out += 0.33 * norm_rms(bite)

    # 4) Splinter crackle micro-pops (3-5, tiny, mid band).
    out += crackle(dur, rng, count=int(rng.integers(3, 6)), t0=0.010, t1=0.085, lo=800, hi=3100,
                   tau=(0.003, 0.008), gain=(0.13, 0.30), decay_with_t=True)

    # 5) Small debris / leaves rustle (soft, fluttering, well below the knock).
    rust = fft_filter(white(n, rng), lo=2100, hi=5400, order=2.0, tilt_db_oct=-5.0)
    rust_env = env_swell(t, 0.060, 0.050, 0.30 + 0.08 * rng.random())
    grain = fft_filter(white(n, rng), lo=16, hi=38, order=1.2)
    grain = 0.45 + 0.55 * np.clip(np.abs(grain) / (np.std(grain) + 1e-9), 0.0, 2.2) / 2.2
    out += (0.080 + 0.03 * rng.random()) * norm_rms(rust * rust_env * grain)

    # 6) Low thud body (soft onset).
    out += 0.42 * sine_mode(t, 62 + 5 * variant, 0.075, 0.0, glide=-0.35) * soft_attack(t, 0.004)

    out = fft_filter(out, lo=48.0, hi=5000.0, order=2.0)
    return finalize(fade(out, 0.002, 0.08), target_rms_db=-19.5 + 0.35 * variant, peak_ceiling_db=-4.0)


def gen_tree_chop_break(seed: int, variant: int) -> np.ndarray:
    """Felling notch: deeper crack / splitting with fibrous tearing, heavy pops, splinter crackle + leaf rustle."""
    rng = np.random.default_rng(seed)
    dur = 0.95 + 0.12 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)

    # 1) Fibrous tearing split: low-mid noise with wobbling stick-slip AM.
    tear = fft_filter(white(n, rng), lo=150, hi=1250 + 140 * variant, order=2.0, tilt_db_oct=-3.2)
    am_rate = 32.0 + 8.0 * variant
    am = 0.38 + 0.62 * (0.5 + 0.5 * np.sin(2 * np.pi * am_rate * t + 2.4 * np.sin(2 * np.pi * 2.1 * t))) ** 1.5
    tear_env = env_soft(t, 0.15, 0.006) * (0.58 + 0.42 * np.exp(-t / 0.045))
    out += 0.70 * norm_rms(tear * am * tear_env)

    # 2) Deep split pops (3-6 staggered, woody low-mid resonances).
    npops = int(rng.integers(3, 6))
    for k in range(npops):
        st = 0.015 + 0.26 * (float(rng.random()) ** 1.4)
        tt = t_axis(min(0.35, dur - st))
        f0 = float(rng.uniform(150.0, 320.0)) * (1.0 - 0.10 * k)
        pop = np.zeros(len(tt))
        for mult, dec, amp in ((1.0, 0.048, 1.0), (1.9, 0.030, 0.55), (2.9, 0.019, 0.28)):
            pop += amp * sine_mode(tt, f0 * mult * (1.0 + 0.03 * rng.standard_normal()),
                                   dec * (0.8 + 0.4 * rng.random()), rng.random() * 6.28, glide=-0.15)
        pop *= soft_attack(tt, 0.002)
        nz = fft_filter(white(len(tt), rng), lo=220, hi=1500, order=2.0, tilt_db_oct=-3.5) * env_exp(tt, 0.020, 0.0015)
        pop += 0.45 * norm_rms(nz)
        add_at(out, pop, st, gain=0.60 * (1.0 - 0.28 * k / max(1, npops - 1)) * rng.uniform(0.8, 1.0))

    # 3) Low body thud.
    out += 0.52 * sine_mode(t, 74 + 6 * variant, 0.115, 0.0, glide=-0.32) * soft_attack(t, 0.005)

    # 4) Splinter crackle tail (decaying density/gain).
    out += 0.85 * crackle(dur, rng, count=int(rng.integers(9, 15)), t0=0.04, t1=0.55, lo=650, hi=2900,
                          tau=(0.003, 0.009), gain=(0.10, 0.28), decay_with_t=True)

    # 5) Faint leaf / debris rustle.
    rust = fft_filter(white(n, rng), lo=2000, hi=5000, order=2.0, tilt_db_oct=-5.2) * env_swell(t, 0.11, 0.10, 0.58)
    out += 0.075 * norm_rms(rust) * (0.6 + 0.4 * np.abs(np.sin(2 * np.pi * 23.0 * t + rng.random() * 6.28)))

    out = fft_filter(out, lo=45.0, hi=4600.0, order=2.0)
    return finalize(fade(out, 0.002, 0.14), target_rms_db=-18.0, peak_ceiling_db=-3.5)


def gen_tree_creak(seed: int, variant: int) -> np.ndarray:
    """Subtle stress creak while the trunk bends + sparse stress ticks (quiet, -25 dBFS)."""
    rng = np.random.default_rng(seed)
    dur = 1.55 + 0.35 * rng.random()
    t = t_axis(dur)
    n = len(t)
    f0 = 92.0 + 17.0 * variant + 9.0 * rng.random()
    rate = (16.0 + 5.5 * variant) + 8.0 * np.abs(np.sin(2 * np.pi * (0.30 + 0.12 * rng.random()) * t + rng.random() * 6.28)) \
        + 3.2 * np.sin(2 * np.pi * 1.3 * t)
    phase = np.cumsum(rate) / SR
    pulses = np.exp(-5.5 * (phase - np.floor(phase))) - 0.18
    body = np.zeros(n)
    for mult, q, amp in ((1.0, 6.0, 1.0), (2.02, 8.0, 0.46), (3.30, 10.0, 0.22), (4.90, 11.0, 0.09)):
        f = f0 * mult
        k = 0.5 / q
        y = fft_filter(pulses, lo=f * (1 - k), hi=f * (1 + k), order=2.0)
        body += amp * norm_rms(y)
    env = 0.30 * env_swell(t, dur * 0.30, dur * 0.28, dur * 0.32) + 0.62 * env_swell(t, dur * 0.66, dur * 0.24, dur * 0.34)
    env *= 0.78 + 0.22 * np.sin(2 * np.pi * 1.9 * t + rng.random() * 6.28)
    env = np.clip(env, 0.0, 1.0)
    out = 0.72 * body * env
    grain = fft_filter(white(n, rng), lo=220, hi=1250, order=2.0, tilt_db_oct=-4.2) * env ** 1.4
    out += 0.16 * norm_rms(grain)

    # Sparse subtle stress ticks (thin stressed fibres giving way) mixed only where the creak swells.
    ticks = crackle(dur, rng, count=int(rng.integers(7, 12)), t0=0.10, t1=dur - 0.25, lo=520, hi=2100,
                    tau=(0.004, 0.010), gain=(0.10, 0.24), decay_with_t=False)
    out += 0.55 * ticks * (0.45 + 0.55 * env)

    out = fft_filter(out, lo=55.0, hi=3200.0, order=2.0)
    return finalize(fade(out, 0.05, 0.14), target_rms_db=-25.0, peak_ceiling_db=-7.0)


def gen_tree_fall(seed: int, variant: int) -> np.ndarray:
    """Falling whoosh through branches: slow airy swell + flutter + accelerating branch crackle + leaf rustle."""
    rng = np.random.default_rng(seed)
    dur = 2.05 + 0.20 * variant + 0.12 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    pk = 0.74 * dur

    # 1) Airy whoosh: low-mid moving air in 3 bands, swelling to pk then falling away (impact adds the thud).
    for lo, hi, tilt, gain, rise_f, fall_f in ((90.0, 420.0, -2.0, 1.00, 0.62, 0.52),
                                               (260.0, 1050.0, -3.0, 0.70, 0.66, 0.46),
                                               (800.0, 2300.0, -4.2, 0.30, 0.70, 0.40)):
        band = band_noise(n, rng, lo, hi, order=2.0, tilt_db_oct=tilt)
        env = env_swell(t, pk * (0.95 + 0.08 * rng.random()), dur * rise_f, dur * fall_f)
        out += gain * band * env

    # 2) Flutter: bending trunk / branches modulating the air noise.
    fl = 0.84 + 0.16 * np.sin(2 * np.pi * (7.0 + 1.5 * variant) * t + rng.random() * 6.28) * (0.6 + 0.4 * np.sin(2 * np.pi * 1.1 * t))
    out *= fl

    # 3) Branch / twig crackle, density and gain increasing toward the end of the fall.
    bcr = np.zeros(n)
    for _ in range(int(rng.integers(14, 20))):
        u = float(rng.random()) ** 0.55
        st = 0.12 * dur + u * (pk - 0.12 * dur)
        tt = t_axis(min(0.16, dur - st))
        pop = fft_filter(white(len(tt), rng), lo=float(rng.uniform(480.0, 1100.0)), hi=float(rng.uniform(1700.0, 3000.0)),
                         order=2.0, tilt_db_oct=-4.2) * env_exp(tt, float(rng.uniform(0.004, 0.012)), 0.0014)
        add_at(bcr, norm_rms(pop), st, gain=(0.10 + 0.22 * u) * rng.uniform(0.7, 1.0))
    out += 0.70 * bcr

    # 4) Leaf rustle swell.
    leaf = fft_filter(white(n, rng), lo=1800, hi=4700, order=2.0, tilt_db_oct=-5.2) * env_swell(t, pk, dur * 0.60, dur * 0.38)
    g = np.abs(fft_filter(white(n, rng), lo=10, hi=34, order=1.0))
    g = 0.40 + 0.60 * np.clip(g / (np.mean(g) + 1e-9), 0.0, 2.4) / 2.4
    out += 0.22 * norm_rms(leaf * g)

    # 5) Low air rumble.
    rum = fft_filter(white(n, rng), lo=32, hi=95, order=2.0) * env_swell(t, 0.68 * dur, dur * 0.55, dur * 0.42)
    out += 0.50 * norm_rms(rum)

    out = fft_filter(out, lo=30.0, hi=4500.0, order=2.0)
    return finalize(fade(out, 0.12, 0.20), target_rms_db=-19.0, peak_ceiling_db=-4.0)


def gen_tree_impact(seed: int, variant: int) -> np.ndarray:
    """Heavy dull thud with soft onset + branch snaps + leaf burst + low-mid debris crumble (no harsh clap)."""
    rng = np.random.default_rng(seed)
    dur = 1.45 + 0.15 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)

    # 1) Heavy dull thud: soft-attack pitch-dropping sub + low body mode + low-passed thud noise.
    f0 = 58.0 + 6.0 * variant
    f = f0 * np.exp(-t * 2.2) + 34.0
    sub = np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t / 0.20) * soft_attack(t, 0.006)
    out += 1.00 * sub
    out += 0.55 * sine_mode(t, 104.0 + 10.0 * variant, 0.085, 0.0, glide=-0.22) * soft_attack(t, 0.004)
    thud = fft_filter(white(n, rng), lo=45, hi=420, order=2.0, tilt_db_oct=-2.5) * env_soft(t, 0.075, 0.006)
    out += 0.85 * norm_rms(thud)

    # 2) Earth / bark crunch (low-mid, granular AM).
    crunch = fft_filter(white(n, rng), lo=180, hi=1100, order=2.0, tilt_db_oct=-3.2) * env_soft(t, 0.055, 0.007)
    crunch *= 0.6 + 0.4 * np.abs(np.sin(2 * np.pi * 38.0 * t + 0.7))
    out += 0.38 * norm_rms(crunch)

    # 3) Branch snaps (2-4) staggered after the thud.
    nsnaps = int(rng.integers(2, 5))
    for k in range(nsnaps):
        st = 0.028 + rng.uniform(0.0, 0.30) * (0.4 + 0.6 * k / max(1, nsnaps - 1))
        tt = t_axis(min(0.32, dur - st))
        fb = float(rng.uniform(190.0, 350.0))
        snap = 0.80 * sine_mode(tt, fb, 0.030, rng.random() * 6.28, glide=-0.12) \
            + 0.34 * sine_mode(tt, fb * 2.1, 0.020, rng.random() * 6.28)
        snap *= soft_attack(tt, 0.0015)
        nz = fft_filter(white(len(tt), rng), lo=420, hi=1850, order=2.0, tilt_db_oct=-3.8) * env_exp(tt, 0.016, 0.0016)
        snap += 0.70 * norm_rms(nz)
        add_at(out, snap, st, gain=0.40 * (1.0 - 0.18 * k) * rng.uniform(0.8, 1.0))

    # 4) Leaf burst: fluttering high band peaking ~85 ms, decaying over ~0.6 s.
    leaf = fft_filter(white(n, rng), lo=1900, hi=4900, order=2.0, tilt_db_oct=-5.2)
    le = env_swell(t, 0.085, 0.060, 0.62)
    g = fft_filter(white(n, rng), lo=11, hi=36, order=1.2)
    g = 0.42 + 0.58 * np.clip(np.abs(g) / (np.std(g) + 1e-9), 0.0, 2.3) / 2.3
    out += 0.25 * norm_rms(leaf * le * g)

    # 5) Dull debris crumble tail (sparse low-mid pops over ~0.85 s).
    out += 0.95 * crackle(dur, rng, count=int(rng.integers(14, 21)), t0=0.06, t1=0.88, lo=260, hi=1500,
                          tau=(0.005, 0.014), gain=(0.07, 0.20), decay_with_t=True)

    out = fft_filter(out, lo=28.0, hi=4700.0, order=2.0)
    return finalize(fade(out, 0.004, 0.24), target_rms_db=-17.5, peak_ceiling_db=-3.0)


def gen_shrub_snap(seed: int, variant: int) -> np.ndarray:
    """Soft twig/shrub snap: 2-3 dry mid snaps + woody knock + fibre tear + leaf shake (less bright than Stage 2)."""
    rng = np.random.default_rng(seed)
    dur = 0.55 + 0.06 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    nsnaps = int(rng.integers(2, 4))
    for k in range(nsnaps):
        st = 0.0 if k == 0 else 0.03 + 0.03 * k + 0.015 * rng.random()
        tt = t_axis(dur - st)
        lo = 600.0 + 160.0 * k + 60.0 * variant
        snap = fft_filter(white(len(tt), rng), lo=lo, hi=3600, order=2.0, tilt_db_oct=-3.8) * env_exp(tt, 0.007, 0.0007)
        snap = norm_rms(snap) + 0.50 * sine_mode(tt, 330.0 + 40.0 * variant + 30.0 * k, 0.022, 0.0, glide=-0.15) * soft_attack(tt, 0.0015)
        add_at(out, snap, st, gain=0.85 * (0.72 ** k))
    out += 0.40 * sine_mode(t, 150.0 + 15.0 * variant, 0.040, 0.0, glide=-0.20) * soft_attack(t, 0.002)
    tear = fft_filter(white(n, rng), lo=500, hi=2000, order=2.0, tilt_db_oct=-4.0) * env_soft(t, 0.050, 0.004)
    out += 0.32 * norm_rms(tear)
    leaf = fft_filter(white(n, rng), lo=2100, hi=4900, order=2.0, tilt_db_oct=-5.2) * env_swell(t, 0.055, 0.045, 0.30)
    out += 0.11 * norm_rms(leaf) * (0.6 + 0.4 * np.abs(np.sin(2 * np.pi * 24.0 * t + rng.random() * 6.28)))
    out = fft_filter(out, lo=60.0, hi=4700.0, order=2.0)
    return finalize(fade(out, 0.001, 0.08), target_rms_db=-20.0, peak_ceiling_db=-4.5)


def gen_leaves_rustle(seed: int, variant: int) -> np.ndarray:
    """Softened canopy rustle (warmer bands, -27 dBFS RMS, top rolled off at 4.2 kHz)."""
    rng = np.random.default_rng(seed)
    dur = 1.35 + 0.3 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    for lo, hi, tilt, gain in ((720.0, 1900.0, -3.0, 1.0), (1600.0, 3400.0, -4.2, 0.52), (2900.0, 5000.0, -6.0, 0.16)):
        band = fft_filter(white(n, rng), lo=lo, hi=hi, tilt_db_oct=tilt)
        grain = fft_filter(white(n, rng), lo=13 + 5 * rng.random(), hi=38, order=1.0)
        grain = 0.35 + 0.65 * np.clip(np.abs(grain) / (np.std(grain) + 1e-9), 0.0, 2.5) / 2.5
        out += gain * norm_rms(band) * grain
    swell = env_swell(t, dur * (0.35 + 0.2 * rng.random()), dur * 0.36, dur * 0.60)
    out *= swell * (0.8 + 0.2 * np.sin(2 * np.pi * 1.3 * t + rng.random() * 6.28))
    out = fft_filter(out, lo=60.0, hi=4200.0, order=2.0)
    return finalize(fade(out, 0.06, 0.14), target_rms_db=-27.0, peak_ceiling_db=-8.0)


# ---------------------------------------------------------------------------
# Sound registries
# ---------------------------------------------------------------------------

TREES_SOUNDS = [
    ("S_TreeChop_1", lambda: gen_tree_chop(5501, 0), "Axe chop 1: muffled wooden knock + splinter crackle + debris/leaf rustle, soft"),
    ("S_TreeChop_2", lambda: gen_tree_chop(5502, 1), "Axe chop 2: slightly higher/lower-knock variant"),
    ("S_TreeChop_3", lambda: gen_tree_chop(5503, 2), "Axe chop 3: fuller thock, a touch more leaf rustle"),
    ("S_TreeChop_4", lambda: gen_tree_chop(5504, 3), "Axe chop 4: rounder hollow knock"),
    ("S_TreeChop_5", lambda: gen_tree_chop(5505, 4), "Axe chop 5: higher knock, drier crackle"),
    ("S_TreeChopBreak_1", lambda: gen_tree_chop_break(5511, 0), "Felling notch 1: deep split pops + fibrous tear + splinter crackle"),
    ("S_TreeChopBreak_2", lambda: gen_tree_chop_break(5512, 1), "Felling notch 2: heavier low split + leaf rustle"),
    ("S_TreeChopBreak_3", lambda: gen_tree_chop_break(5513, 2), "Felling notch 3: drier, more crackle"),
    ("S_TreeCreak_1", lambda: gen_tree_creak(5521, 0), "Trunk stress creak 1: low stick-slip groan + sparse stress ticks (quiet)"),
    ("S_TreeCreak_2", lambda: gen_tree_creak(5522, 1), "Trunk stress creak 2: higher, shorter groan"),
    ("S_TreeCreak_3", lambda: gen_tree_creak(5523, 2), "Trunk stress creak 3: deeper, longer with more crackle"),
    ("S_TreeFall_1", lambda: gen_tree_fall(5531, 0), "Falling whoosh 1: slow airy swell through branches + accelerating branch crackle + leaf rustle"),
    ("S_TreeFall_2", lambda: gen_tree_fall(5532, 1), "Falling whoosh 2: longer, stronger leaf rustle"),
    ("S_TreeFall_3", lambda: gen_tree_fall(5533, 2), "Falling whoosh 3: lower air rumble, denser branch crackle"),
    ("S_TreeImpact_1", lambda: gen_tree_impact(5541, 0), "Tree fall impact 1: heavy dull thud (soft onset) + branch snaps + leaf burst + debris crumble"),
    ("S_TreeImpact_2", lambda: gen_tree_impact(5542, 1), "Tree fall impact 2: deeper thud, more branch snaps"),
    ("S_TreeImpact_3", lambda: gen_tree_impact(5543, 2), "Tree fall impact 3: tighter thud, longer leaf burst"),
    ("S_ShrubSnap_1", lambda: gen_shrub_snap(5551, 0), "Shrub/twig snap 1: soft mid snaps + fibre tear + leaf shake"),
    ("S_ShrubSnap_2", lambda: gen_shrub_snap(5552, 1), "Shrub/twig snap 2: lower, crunchier"),
    ("S_ShrubSnap_3", lambda: gen_shrub_snap(5553, 2), "Shrub/twig snap 3: drier, three snaps"),
]

VEG_SOUNDS = [
    ("S_Chop_Wood_1", lambda: gen_tree_chop(101, 0), "Stage 5.5 legacy refresh: axe chop (muffled wooden knock + splinter + leaf rustle)"),
    ("S_Chop_Wood_2", lambda: gen_tree_chop(202, 1), "Stage 5.5 legacy refresh: axe chop variant 2"),
    ("S_Chop_Wood_3", lambda: gen_tree_chop(303, 2), "Stage 5.5 legacy refresh: axe chop variant 3"),
    ("S_Chop_Break_1", lambda: gen_tree_chop_break(404, 0), "Stage 5.5 legacy refresh: felling notch break 1"),
    ("S_Chop_Break_2", lambda: gen_tree_chop_break(505, 1), "Stage 5.5 legacy refresh: felling notch break 2"),
    ("S_TreeCreak_1", lambda: gen_tree_creak(606, 0), "Stage 5.5 legacy refresh: subtle stress creak 1"),
    ("S_TreeCreak_2", lambda: gen_tree_creak(707, 1), "Stage 5.5 legacy refresh: subtle stress creak 2"),
    ("S_TreeFall_1", lambda: gen_tree_fall(808, 0), "Stage 5.5 legacy refresh: falling whoosh 1"),
    ("S_TreeFall_2", lambda: gen_tree_fall(909, 1), "Stage 5.5 legacy refresh: falling whoosh 2"),
    ("S_TreeImpact_1", lambda: gen_tree_impact(111, 0), "Stage 5.5 legacy refresh: heavy dull impact 1"),
    ("S_TreeImpact_2", lambda: gen_tree_impact(222, 1), "Stage 5.5 legacy refresh: heavy dull impact 2"),
    ("S_LeavesRustle_1", lambda: gen_leaves_rustle(333, 0), "Stage 5.5 legacy refresh: soft canopy rustle 1"),
    ("S_LeavesRustle_2", lambda: gen_leaves_rustle(444, 1), "Stage 5.5 legacy refresh: soft canopy rustle 2"),
    ("S_ShrubBreak_1", lambda: gen_shrub_snap(555, 0), "Stage 5.5 legacy refresh: shrub/twig snap 1"),
    ("S_ShrubBreak_2", lambda: gen_shrub_snap(666, 1), "Stage 5.5 legacy refresh: shrub/twig snap 2"),
]


def build_set(sounds: list, out_dir: Path, import_path: str, force: bool) -> list[dict]:
    out_dir.mkdir(parents=True, exist_ok=True)
    entries = []
    for name, fn, desc in sounds:
        path = out_dir / f"{name}.wav"
        if path.is_file() and not force:
            # Re-measure existing WAV so the manifest stays truthful.
            import wave as _wave
            with _wave.open(str(path), "rb") as w:
                nfr = w.getnframes()
                raw = np.frombuffer(w.readframes(nfr), dtype=np.int16).astype(np.float64) / 32768.0
                dur = nfr / float(w.getframerate())
            x = raw
        else:
            x = fn()
            if not np.all(np.isfinite(x)):
                raise RuntimeError(f"{name}: non-finite samples")
            if float(np.max(np.abs(x))) >= 0.999:
                raise RuntimeError(f"{name}: would clip")
            write_wav(path, x)
            dur = len(x) / SR
        m = measure(x)
        entry = {
            "name": name, "wav": f"Audio/{name}.wav", "sound_wave": f"{import_path}/{name}.{name}",
            "loop": False, "duration_s": round(dur, 3), "channels": 1, "sample_rate": SR, "bit_depth": 16,
            "description": desc, "bytes": path.stat().st_size,
            "peak_dbfs": m["peak_dbfs"], "rms_dbfs": m["rms_dbfs"],
            "spectrum": spectrum_summary(x),
        }
        entries.append(entry)
        print(f"[trees-audio] {name:<20} {dur:.2f}s  peak {m['peak_dbfs']:.1f} dBFS  rms {m['rms_dbfs']:.1f} dBFS  "
              f"centroid {entry['spectrum']['centroid_hz']:.0f} Hz  {path.stat().st_size / 1024:.0f} KB", flush=True)
    return entries


def write_manifest(out_dir: Path, entries: list[dict], generated_by: str, import_path: str, note: str) -> None:
    manifest = {
        "schema": 1,
        "generated_by": generated_by,
        "stage": "Stage 5.5 (Agent AUDIO): softer, richer layered tree / shrub SFX",
        "origin": "Original procedural synthesis with numpy (no third-party samples: filtered noise, damped sine modes, micro-crackle banks, swells). Owned by ExoWorld, released CC0 1.0.",
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "format": {"sample_rate": SR, "bit_depth": 16, "channels": 1, "container": "WAV (PCM)", "dither": "deterministic 1 LSB triangular"},
        "import_path": import_path,
        "notes": note,
        "sounds": entries,
        "total_bytes": sum(e["bytes"] for e in entries),
        "total_seconds": round(sum(e["duration_s"] for e in entries), 3),
    }
    (out_dir / "audio_manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--only", choices=["trees", "veg", "all"], default="all")
    args = ap.parse_args()
    t0 = time.time()
    if args.only in ("trees", "all"):
        entries = build_set(TREES_SOUNDS, TREES_DIR, "/Game/Audio/Trees", args.force)
        write_manifest(TREES_DIR, entries, "Scripts/audio/synthesize_audio_stage55.py", "/Game/Audio/Trees",
                       "Primary tree SFX set (Stage 5.5). Consumed by ExoAudio::PlayTreeEvent -> /Game/Audio/Trees/<name>. No loops.")
    if args.only in ("veg", "all"):
        entries = build_set(VEG_SOUNDS, VEG_DIR, "/Game/Audio/Vegetation", args.force)
        write_manifest(VEG_DIR, entries, "Scripts/audio/synthesize_audio_stage55.py", "/Game/Audio/Vegetation",
                       "Legacy vegetation sound names refreshed in Stage 5.5 with the improved tree/shrub algorithms so existing "
                       "ExoTreeActor / ExoPlayerCharacter / ExoVegAudio call sites get softer sounds without code changes.")
    print(f"[trees-audio] Done in {time.time() - t0:.1f}s")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        sys.exit(1)
