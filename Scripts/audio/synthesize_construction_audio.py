#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent AUDIO) - synthesize construction (mallet assembly / placement / dismantle) SFX.

All sounds are original procedural numpy synthesis (no samples, no third-party audio) - CC0 1.0.
Output: 44.1 kHz, 16-bit signed PCM, mono WAV in SourceArt/Construction/Audio/ + audio_manifest.json.
Imported to /Game/Audio/Construction/<name> by Scripts/audio/import_audio_stage55.py.

Naming contract (material = Wood | Stone | Metal):
  S_Con_Hit_<Mat>_Frame_1..3     mallet hit, assembly stage 0 (progress 0->25): hollow rattly knock
  S_Con_Hit_<Mat>_Partial_1..3   mallet hit, assembly stage 1 (25->50 / 50->75): firmer knock + small debris
  S_Con_Hit_<Mat>_Final_1..3     mallet hit, assembly stage 2 (75->100): solid clunk + tiny bright completion tick
  S_Con_Break_<Mat>_1..3         dismantle / break: wood crack + splintering boards | stone crack + rubble crumble |
                                 metal clatter / ratchet + clank; layered debris tail 0.6-0.8 s
  S_Con_Place_<Mat>_1..3         frame placed: soft set-down / wooden / stone / metal clack
  S_Con_Swing_1..2               quiet mallet swing whoosh

Design: no clipping, soft raised-cosine onsets, low-passed tops (no harsh high broadband), modest peaks
(-3.5..-12 dBFS) and RMS; wood = damped low-mid modes + thock noise, stone = lower modes + gritty noise +
granular crumble, metal = inharmonic detuned ring modes + click/ratchet ticks.

Usage:  python Scripts/audio/synthesize_construction_audio.py [--force]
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
    SR, add_at, crackle, env_exp, env_soft, env_swell, fade, fft_filter, finalize, measure, norm_rms,
    sine_mode, soft_attack, spectrum_summary, t_axis, white, write_wav,
)

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "SourceArt" / "Construction" / "Audio"

# Modal / noise profiles per material.
MATERIALS = {
    "Wood": dict(
        mode_f=(168.0, 228.0), ratios=(1.0, 2.12, 3.30, 4.75), dec=(0.060, 0.042, 0.028, 0.018),
        mode_amps=(1.0, 0.55, 0.30, 0.16), noise=(170.0, 950.0), noise_tau=0.028, tilt=-2.5, sub_f=72.0, lpf=4200.0,
    ),
    "Stone": dict(
        mode_f=(96.0, 128.0), ratios=(1.0, 1.62, 2.41, 3.55, 4.80), dec=(0.044, 0.034, 0.025, 0.017, 0.011),
        mode_amps=(1.0, 0.70, 0.48, 0.30, 0.18), noise=(260.0, 2100.0), noise_tau=0.018, tilt=-4.0, sub_f=62.0, lpf=4500.0,
    ),
    "Metal": dict(
        mode_f=(300.0, 390.0), ratios=(1.0, 1.58, 2.28, 2.92, 3.66, 4.40, 5.80),
        dec=(0.160, 0.130, 0.100, 0.080, 0.065, 0.050, 0.038),
        mode_amps=(1.0, 0.80, 0.62, 0.50, 0.36, 0.26, 0.16), noise=(700.0, 3200.0), noise_tau=0.012, tilt=-3.0,
        sub_f=118.0, lpf=5600.0,
    ),
}


# ---------------------------------------------------------------------------
# Generators
# ---------------------------------------------------------------------------

def gen_hit(material: str, stage: int, seed: int, variant: int) -> np.ndarray:
    """Mallet hit on a block being assembled. stage 0 = frame (hollow rattle), 1 = partial (firm + debris),
    2 = final (solid clunk + tiny bright completion tick)."""
    rng = np.random.default_rng(seed)
    p = MATERIALS[material]
    dur = (0.26, 0.32, 0.48)[stage] + 0.02 * variant
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)

    fmul = 1.0 + 0.045 * variant + 0.02 * rng.standard_normal()
    base = rng.uniform(*p["mode_f"]) * fmul
    if stage == 0:
        base *= 0.90                       # hollow frame: lower, boxier body
    elif stage == 2:
        base *= 0.96                       # final clunk: a little heavier
    stage_gain = (0.70, 0.90, 1.0)[stage]
    decay_scale = (0.72, 0.90, 1.10)[stage]
    attack = (0.0028, 0.0020, 0.0018)[stage]

    # 1) Resonant modal body.
    modes = np.zeros(n)
    for r, dec, amp in zip(p["ratios"], p["dec"], p["mode_amps"]):
        if stage == 0 and r > 3.0:
            amp *= 0.45                    # hollow frame: fewer upper modes
        f = base * r * (1.0 + 0.02 * rng.standard_normal())
        glide = -0.06 if stage == 0 else -0.03
        m = sine_mode(t, f, dec * decay_scale, rng.random() * 6.28, glide=glide)
        if material == "Metal":
            m += 0.50 * sine_mode(t, f * 1.004, dec * decay_scale * 0.9, rng.random() * 6.28)   # slow beating
        modes += amp * m
    out += 0.90 * stage_gain * modes * soft_attack(t, attack)

    # 2) Contact noise body (material band, dark tilt, soft onset).
    lo, hi = p["noise"]
    body = fft_filter(white(n, rng), lo=lo, hi=hi, order=2.0, tilt_db_oct=p["tilt"])
    body *= env_soft(t, p["noise_tau"] * (0.9 + 0.25 * stage), attack)
    out += (0.44 + 0.10 * stage) * norm_rms(body)

    # 3) Low punch (stages 1-2; final gets the most weight).
    if stage >= 1:
        sub = sine_mode(t, p["sub_f"] * (1.0 - 0.04 * (2 - stage)), 0.060 + 0.020 * stage, 0.0, glide=-0.30)
        out += (0.24 + 0.30 * stage) * sub * soft_attack(t, 0.004)

    # 4) Material character.
    if material == "Wood":
        box = fft_filter(white(n, rng), lo=120, hi=420, order=2.0, tilt_db_oct=-2.0) * env_soft(t, 0.045 + 0.012 * stage, 0.003)
        out += 0.34 * norm_rms(box)
    elif material == "Stone":
        out += 0.80 * crackle(dur, rng, count=3 + 2 * stage, t0=0.008, t1=0.07 + 0.03 * stage, lo=900, hi=3500,
                              tau=(0.002, 0.006), gain=(0.07, 0.18), decay_with_t=True)
    else:  # Metal
        ring = fft_filter(white(n, rng), lo=900, hi=2500, order=3.0, tilt_db_oct=-3.0) * env_soft(t, 0.050 + 0.030 * stage, 0.002)
        out += 0.26 * norm_rms(ring)

    # 5) Stage 0: hollow rattle - 2-3 loose secondary knocks 28-75 ms after the hit.
    if stage == 0:
        for k in range(int(rng.integers(2, 4))):
            st = 0.028 + 0.022 * k + rng.uniform(0.0, 0.012)
            tt = t_axis(dur - st)
            rf = base * rng.uniform(1.55, 2.20)
            rattle = sine_mode(tt, rf, 0.022, rng.random() * 6.28, glide=-0.10) \
                + 0.60 * sine_mode(tt, rf * 1.47, 0.016, rng.random() * 6.28)
            rattle *= soft_attack(tt, 0.002)
            nz = fft_filter(white(len(tt), rng), lo=lo * 1.2, hi=max(hi * 0.8, lo * 2.0), order=2.0, tilt_db_oct=-4.0)
            nz *= env_soft(tt, 0.012, 0.002)
            add_at(out, 0.42 * rattle + 0.30 * norm_rms(nz), st, gain=0.50 * (0.75 ** k) * rng.uniform(0.85, 1.0))

    # 6) Stage 1: small debris tail.
    if stage == 1:
        out += 0.75 * crackle(dur, rng, count=int(rng.integers(5, 9)), t0=0.04, t1=0.22, lo=350, hi=1900,
                              tau=(0.004, 0.010), gain=(0.06, 0.17), decay_with_t=True)

    # 7) Stage 2: tiny bright completion tick - a soft two/three-note chime, far below the clunk.
    if stage == 2:
        st = 0.045
        tt = t_axis(dur - st)
        tick = 0.60 * sine_mode(tt, 1318.5, 0.055, 0.0) * soft_attack(tt, 0.004) \
            + 0.45 * sine_mode(tt, 1975.5, 0.042, 0.3) * soft_attack(tt, 0.004) \
            + 0.20 * sine_mode(tt, 2637.0, 0.028, 0.8) * soft_attack(tt, 0.003)
        add_at(out, tick, st, gain=0.085)

    out = fft_filter(out, lo=45.0, hi=p["lpf"], order=2.0)
    peak_ceiling = (-6.0, -4.5, -3.5)[stage]
    return finalize(fade(out, 0.0015, 0.05), target_rms_db=-16.0, peak_ceiling_db=peak_ceiling + 0.25 * (variant - 1))


def gen_break(material: str, seed: int, variant: int) -> np.ndarray:
    """Dismantle / break: wood crack + splintering boards, stone crack + rubble crumble, metal clatter/ratchet + clank."""
    rng = np.random.default_rng(seed)
    p = MATERIALS[material]
    dur = {"Wood": 0.86, "Stone": 0.96, "Metal": 0.82}[material] + 0.06 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    base = rng.uniform(*p["mode_f"]) * (0.92 + 0.06 * variant)

    if material == "Wood":
        # 3-5 board / crack snaps with woody resonances.
        nsnaps = int(rng.integers(3, 6))
        for k in range(nsnaps):
            st = 0.0 if k == 0 else (0.012 + 0.30 * (float(rng.random()) ** 1.2))
            tt = t_axis(dur - st)
            f0 = base * rng.uniform(0.75, 1.35) * (1.0 - 0.06 * k)
            snap = np.zeros(len(tt))
            for mult, dec, amp in ((1.0, 0.075, 1.0), (1.95, 0.050, 0.60), (2.90, 0.032, 0.34), (4.10, 0.020, 0.18)):
                snap += amp * sine_mode(tt, f0 * mult * (1.0 + 0.02 * rng.standard_normal()),
                                        dec * rng.uniform(0.8, 1.2), rng.random() * 6.28, glide=-0.10)
            snap *= soft_attack(tt, 0.0018)
            crack = fft_filter(white(len(tt), rng), lo=380, hi=2400, order=2.0, tilt_db_oct=-3.5) * env_soft(tt, 0.018, 0.0015)
            snap += 0.85 * norm_rms(crack)
            add_at(out, snap, st, gain=0.80 * (0.82 ** k) * (1.0 if k == 0 else rng.uniform(0.75, 1.0)))
        # low thump
        out += 0.55 * sine_mode(t, 74.0 + 6.0 * variant, 0.100, 0.0, glide=-0.30) * soft_attack(t, 0.005)
        # splintering boards tail (decaying crackle) + fibre tear
        out += 0.95 * crackle(dur, rng, count=int(rng.integers(16, 24)), t0=0.03, t1=0.66, lo=420, hi=2600,
                              tau=(0.003, 0.009), gain=(0.08, 0.24), decay_with_t=True)
        tear = fft_filter(white(n, rng), lo=200, hi=1100, order=2.0, tilt_db_oct=-3.5) * env_soft(t, 0.12, 0.01)
        tear *= 0.55 + 0.45 * np.abs(np.sin(2 * np.pi * (27.0 + 4.0 * variant) * t + 0.4))
        out += 0.34 * norm_rms(tear)

    elif material == "Stone":
        # main crack (granular low-mid)
        crack = fft_filter(white(n, rng), lo=180, hi=1700, order=2.0, tilt_db_oct=-3.5) * env_soft(t, 0.045, 0.003)
        crack *= 0.6 + 0.4 * np.abs(np.sin(2 * np.pi * 41.0 * t + 0.2))
        out += 0.85 * norm_rms(crack)
        # low thump + stone mode ring
        out += 0.62 * sine_mode(t, 64.0 + 5.0 * variant, 0.110, 0.0, glide=-0.28) * soft_attack(t, 0.005)
        for mult, dec, amp in ((1.0, 0.070, 0.80), (1.6, 0.050, 0.55), (2.4, 0.035, 0.35)):
            out += 0.55 * amp * sine_mode(t, base * mult, dec, rng.random() * 6.28, glide=-0.08) * soft_attack(t, 0.002)
        # secondary cracks
        for _ in range(int(rng.integers(2, 4))):
            st = 0.05 + 0.22 * rng.random()
            tt = t_axis(dur - st)
            c = fft_filter(white(len(tt), rng), lo=300, hi=2200, order=2.0, tilt_db_oct=-4.0) * env_soft(tt, 0.022, 0.002)
            add_at(out, norm_rms(c), st, gain=0.38 * rng.uniform(0.7, 1.0))
        # rubble crumble: many low-mid granular pops decaying over ~0.75 s
        out += 1.15 * crackle(dur, rng, count=int(rng.integers(22, 30)), t0=0.04, t1=0.80, lo=220, hi=1700,
                              tau=(0.004, 0.013), gain=(0.09, 0.24), decay_with_t=True)
        # dust noise swell
        dust = fft_filter(white(n, rng), lo=700, hi=3000, order=2.0, tilt_db_oct=-5.5) * env_swell(t, 0.10, 0.06, 0.62)
        out += 0.13 * norm_rms(dust)

    else:  # Metal
        # primary clank: inharmonic detuned ring modes
        clank = np.zeros(n)
        for r, dec, amp in zip(p["ratios"], p["dec"], p["mode_amps"]):
            f = base * r * (1.0 + 0.025 * rng.standard_normal())
            clank += amp * (sine_mode(t, f, dec * 1.25, rng.random() * 6.28)
                            + 0.55 * sine_mode(t, f * 1.005, dec * 1.05, rng.random() * 6.28))
        out += 0.72 * clank * soft_attack(t, 0.0018)
        # initial clank noise
        nz = fft_filter(white(n, rng), lo=650, hi=3600, order=2.0, tilt_db_oct=-3.2) * env_soft(t, 0.016, 0.0015)
        out += 0.55 * norm_rms(nz)
        # low thud
        out += 0.48 * sine_mode(t, 108.0 + 8.0 * variant, 0.065, 0.0, glide=-0.25) * soft_attack(t, 0.003)
        # ratchet / graunch: 6-10 rapid metallic ticks over ~0.18 s
        ntk = int(rng.integers(6, 11))
        for k in range(ntk):
            st = 0.035 + 0.018 * k + 0.006 * rng.random()
            tt = t_axis(dur - st)
            tf = rng.uniform(500.0, 1400.0)
            tick = sine_mode(tt, tf, 0.020, rng.random() * 6.28, glide=0.05) + 0.60 * sine_mode(tt, tf * 2.31, 0.014, rng.random() * 6.28)
            tick *= soft_attack(tt, 0.0015)
            tn = fft_filter(white(len(tt), rng), lo=900, hi=3800, order=2.0, tilt_db_oct=-4.0) * env_exp(tt, 0.006, 0.0012)
            add_at(out, tick + 0.70 * norm_rms(tn), st, gain=0.46 * (0.88 ** k) * rng.uniform(0.8, 1.0))
        # secondary clatter: loose pieces hitting the ground (0.12-0.56 s)
        for _ in range(int(rng.integers(3, 6))):
            st = 0.12 + 0.42 * rng.random()
            tt = t_axis(dur - st)
            f0 = base * rng.uniform(0.8, 1.5)
            hit = np.zeros(len(tt))
            for r, dec, amp in zip(p["ratios"][:5], p["dec"][:5], p["mode_amps"][:5]):
                hit += amp * sine_mode(tt, f0 * r, dec * 0.6, rng.random() * 6.28)
            hit *= soft_attack(tt, 0.0015)
            add_at(out, hit, st, gain=0.26 * (1.0 - 0.5 * st / 0.6) * rng.uniform(0.7, 1.0))

    out = fft_filter(out, lo=40.0, hi=p["lpf"] + 300.0, order=2.0)
    return finalize(fade(out, 0.002, 0.10), target_rms_db=-16.5, peak_ceiling_db=-4.0)


def gen_place(material: str, seed: int, variant: int) -> np.ndarray:
    """Frame placed: soft set-down / wooden-metal clack (quiet, short, low-passed, soft onset)."""
    rng = np.random.default_rng(seed)
    p = MATERIALS[material]
    dur = 0.34 + 0.04 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    base = rng.uniform(*p["mode_f"]) * (0.84 + 0.05 * variant)
    primary = np.zeros(n)
    sel = {"Wood": (1.0, 2.05, 3.10), "Stone": (0.72, 1.20, 1.85), "Metal": (1.0, 1.58, 2.28, 3.10)}[material]
    dec0 = 0.060 if material != "Metal" else 0.085
    for k, r in enumerate(sel):
        primary += (1.0 / (1.0 + 0.7 * k)) * sine_mode(t, base * r * (1.0 + 0.02 * rng.standard_normal()),
                                                       dec0 / (1.0 + 0.45 * k), rng.random() * 6.28, glide=-0.08)
    out += 0.95 * primary * soft_attack(t, 0.0045)
    out += 0.45 * sine_mode(t, p["sub_f"] * 1.15, 0.060, 0.0, glide=-0.25) * soft_attack(t, 0.006)
    nz = fft_filter(white(n, rng), lo=p["noise"][0], hi=min(p["noise"][1], 1300.0), order=2.0, tilt_db_oct=-4.5)
    out += 0.42 * norm_rms(nz * env_soft(t, 0.030, 0.005))
    if material == "Stone":
        out += 0.55 * crackle(dur, rng, count=3, t0=0.01, t1=0.07, lo=700, hi=2200, tau=(0.003, 0.007),
                              gain=(0.05, 0.12), decay_with_t=True)
    if material == "Metal":
        gr = fft_filter(white(n, rng), lo=1100, hi=2400, order=3.0, tilt_db_oct=-4.0) * env_soft(t, 0.050, 0.004)
        out += 0.16 * norm_rms(gr)
    lpf = {"Wood": 2600.0, "Stone": 2300.0, "Metal": 3600.0}[material]
    out = fft_filter(out, lo=45.0, hi=lpf, order=2.0)
    return finalize(fade(out, 0.003, 0.07), target_rms_db=-21.0, peak_ceiling_db=-8.0)


def gen_swing(seed: int, variant: int) -> np.ndarray:
    """Quiet mallet swing whoosh (soft airy swell, no highs)."""
    rng = np.random.default_rng(seed)
    dur = 0.24 + 0.03 * rng.random()
    t = t_axis(dur)
    n = len(t)
    out = np.zeros(n)
    for lo, hi, tilt, gain in ((260.0, 900.0, -3.0, 1.0), (800.0, 1900.0, -4.5, 0.4)):
        band = fft_filter(white(n, rng), lo=lo, hi=hi, order=2.0, tilt_db_oct=tilt)
        out += gain * norm_rms(band) * env_swell(t, 0.46 * dur, 0.44 * dur, 0.56 * dur)
    out = fft_filter(out, lo=180.0, hi=2200.0, order=2.0)
    return finalize(fade(out, 0.02, 0.04), target_rms_db=-25.0, peak_ceiling_db=-12.0)


def build_registry() -> list[tuple[str, object, str]]:
    sounds: list[tuple[str, object, str]] = []
    stage_names = ("Frame", "Partial", "Final")
    stage_desc = ("hollow rattly knock (assembly 0->25%)", "firmer knock + small debris (25->50 / 50->75%)",
                  "solid clunk + tiny bright completion tick (75->100%)")
    mat_desc = {"Wood": "wood", "Stone": "stone", "Metal": "metal"}
    seed = 5600
    for material in ("Wood", "Stone", "Metal"):
        for stage in range(3):
            for v in range(3):
                seed += 1
                name = f"S_Con_Hit_{material}_{stage_names[stage]}_{v + 1}"
                desc = f"Mallet hit {mat_desc[material]} stage {stage} ({stage_desc[stage]}), variant {v + 1}"
                sounds.append((name, (lambda m=material, s=stage, sd=seed, vv=v: gen_hit(m, s, sd, vv)), desc))
    for material in ("Wood", "Stone", "Metal"):
        bdesc = {"Wood": "crack + splintering boards + debris tail",
                 "Stone": "crack + rubble crumble + dust tail",
                 "Metal": "clatter/ratchet + clank + secondary clatter"}[material]
        for v in range(3):
            seed += 1
            sounds.append((f"S_Con_Break_{material}_{v + 1}",
                           (lambda m=material, sd=seed, vv=v: gen_break(m, sd, vv)),
                           f"Dismantle / break {mat_desc[material]}: {bdesc}, variant {v + 1}"))
    for material in ("Wood", "Stone", "Metal"):
        for v in range(3):
            seed += 1
            sounds.append((f"S_Con_Place_{material}_{v + 1}",
                           (lambda m=material, sd=seed, vv=v: gen_place(m, sd, vv)),
                           f"Frame placed {mat_desc[material]}: soft set-down clack, variant {v + 1}"))
    for v in range(2):
        seed += 1
        sounds.append((f"S_Con_Swing_{v + 1}", (lambda sd=seed, vv=v: gen_swing(sd, vv)),
                       f"Mallet swing whoosh {v + 1} (quiet)"))
    return sounds


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()
    t0 = time.time()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    entries = []
    for name, fn, desc in build_registry():
        path = OUT_DIR / f"{name}.wav"
        if path.is_file() and not args.force:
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
                raise RuntimeError(f"{name}: would clip (peak {float(np.max(np.abs(x))):.4f})")
            write_wav(path, x, dither_seed=1000 + len(entries))
            dur = len(x) / SR
        m = measure(x)
        entry = {
            "name": name, "wav": f"Audio/{name}.wav", "sound_wave": f"/Game/Audio/Construction/{name}.{name}",
            "loop": False, "duration_s": round(dur, 3), "channels": 1, "sample_rate": SR, "bit_depth": 16,
            "description": desc, "bytes": path.stat().st_size,
            "peak_dbfs": m["peak_dbfs"], "rms_dbfs": m["rms_dbfs"],
            "spectrum": spectrum_summary(x),
        }
        entries.append(entry)
        print(f"[con-audio] {name:<28} {dur:.2f}s  peak {m['peak_dbfs']:.1f} dBFS  rms {m['rms_dbfs']:.1f} dBFS  "
              f"centroid {entry['spectrum']['centroid_hz']:.0f} Hz  {path.stat().st_size / 1024:.0f} KB", flush=True)

    manifest = {
        "schema": 1,
        "generated_by": "Scripts/audio/synthesize_construction_audio.py",
        "stage": "Stage 5.5 (Agent AUDIO): construction / assembly / dismantle SFX",
        "origin": "Original procedural synthesis with numpy (no third-party samples: damped sine modal banks, filtered noise bursts, micro-crackle banks, swells). Owned by ExoWorld, released CC0 1.0.",
        "license": "CC0 1.0 Universal (Public Domain Dedication)",
        "format": {"sample_rate": SR, "bit_depth": 16, "channels": 1, "container": "WAV (PCM)", "dither": "deterministic 1 LSB triangular"},
        "import_path": "/Game/Audio/Construction",
        "notes": "Played by UExoGameAudioSubsystem (Audio/ExoGameAudioSubsystem) through a pooled 3D voice set; "
                 "material (Wood/Stone/Metal) + stage (Frame/Partial/Final) chosen from the block definition and progress.",
        "sounds": entries,
        "total_bytes": sum(e["bytes"] for e in entries),
        "total_seconds": round(sum(e["duration_s"] for e in entries), 3),
    }
    (OUT_DIR / "audio_manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"[con-audio] Done in {time.time() - t0:.1f}s: {len(entries)} sounds, {manifest['total_bytes'] / 1024:.0f} KB total")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        sys.exit(1)
