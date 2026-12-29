# Stage 5.5 — Audio rework (Agent AUDIO)

User request #1: «Доработай все звуки в игре - реки, озера, рубка деревьев, сборка блоков и ломание блоков. Фоновые
звуки должны быть тише и мягче, а так же включаться не резко, а плавно увеличиваться по мере приближения к их
источнику».

Everything below is local/cosmetic audio (never created or active on dedicated servers). All new/changed WAVs are
**original procedural numpy synthesis, CC0 1.0** (no samples, no third-party audio), 44.1 kHz / 16-bit / mono PCM,
deterministic dither, no clipping.

---

## 0. TL;DR

| Area | Before (Stage 3 / Stage 2) | Now (Stage 5.5) |
|---|---|---|
| Water loops (river, lake, waterfall, underwater, ear) | brighter, louder WAVs; base volumes 0.55 / 0.42 / 0.85; linear `FInterpConstantTo` 0.45 s slew; linear distance gain `1-(d-r0)/span`; LPF only underwater | re-synthesised **softer, darker, lower RMS**; base volumes **-4.2 … -5.3 dB**; **exponential attack/release follower** (tau 0.45 s / 0.60 s -> ~90% in 1.04 s, ~95% in 1.35 s, release 10% in 1.38 s / 5% in 1.80 s); **smootherstep distance curve** (full near, gentle fall, zero at radius); **distance low-pass** 20 kHz -> 3 kHz; smooth fade-out when a source disappears (never a hard cut) |
| Tree chopping / felling (alder) | 3 thin placeholder chops, 2 cracks, 2 creaks, 2 whooshes, 2 harsh claps; volume 0.8–1.0; pitch jitter 6%; direct `UGameplayStatics` | new `/Game/Audio/Trees` set: **5 layered chops** (muffled wooden knock + thock + splinter crackle + leaf rustle), **3 deep notch breaks**, **3 subtle stress creaks**, **3 branch whooshes**, **3 heavy dull thuds** (soft onset, branch snaps, leaf burst, debris crumble), **3 shrub snaps**; volume 0.56–0.84; pitch jitter 7–10%; round-robin variants; per-event min interval; pooled 3D voices with NaturalSound falloff 55 m + distance LPF |
| Block assembly / breaking | **no sounds at all** | new pooled `UExoGameAudioSubsystem` + 47 WAVs in `/Game/Audio/Construction`: mallet hit **wood/stone/metal x Frame/Partial/Final x 3 variants** (hollow rattle -> firm knock + debris -> solid clunk + tiny completion tick), **3 break variants per material** with debris tails 0.84–1.0 s, **3 place variants per material**, 2 quiet swing whooshes |
| Legacy vegetation names | Stage 2 placeholders in `/Game/Audio/Vegetation` (used by `AExoTreeActor`, `ExoPlayerCharacter` shrub breaks, `ExoVegAudio`) | same 15 names re-synthesised with the Stage 5.5 algorithms and re-imported (no edits to STREAM/MOVEMENT files needed) |

---

## 1. Water ambience (`Water/ExoWaterAudio.h/.cpp`, `Scripts/water/synthesize_water_audio.py`)

### 1.1 Re-synthesised loops (`SourceArt/Water/Audio` -> `/Game/Audio/Water`)

| Sound | Loop | peak dBFS 3 -> 5.5 | RMS dBFS 3 -> 5.5 | energy > 1.5 kHz 3 -> 5.5 | centroid 5.5 | seam ok |
|---|---|---|---|---|---|---|
| `S_Water_Stream_Loop` (gentle river) | yes | -4.0 -> -8.2 | -20.0 -> -23.0 | 0.246 -> 0.043 | 562 Hz | yes (step 0.0107 vs p99 0.0197) |
| `S_Water_LakeWaves_Loop` (lake hush) | yes | -10.2 -> -13.4 | -25.0 -> -27.5 | 0.026 -> 0.004 | 259 Hz | yes (step 0.0011 vs p99 0.0063) |
| `S_Water_Fall_Loop` (soft waterfall) | yes | -1.5 -> -5.0 | -15.8 -> -18.4 | 0.167 -> 0.025 | 375 Hz | yes (step 0.0103 vs p99 0.0253) |
| `S_Water_Underwater_Loop` | yes | -5.8 -> -7.8 | -20.0 -> -22.0 | 0.001 -> 0.001 | 170 Hz | yes |
| `S_Water_EarPressure_Loop` | yes | -4.0 -> -6.0 | -20.7 -> -22.7 | 0.000 -> 0.000 | 89 Hz | yes |
| `S_Water_Dive_Splash` | no | -1.0 -> -3.0 | -21.9 -> -23.6 | 0.321 -> 0.241 | 1163 Hz | - |
| `S_Frog_Croak_1..3`, `S_Water_Frogs` | no/yes | unchanged | unchanged | unchanged | 718–987 Hz | yes |

What changed in the generators (all loops stay **circularly synthesised**: FFT-filtered full-length noise, integer-cycle
modulators, wrap-around events -> mathematically periodic, no crossfade dip):
* **Stream / river**: pink-ish layers moved down (170–620 Hz main, 480–1400 Hz at 0.62, 1100–2500 Hz at 0.20), dark tilts
  (-2.2 … -4.5 dB/oct), former 3.2–6.8 kHz hiss reduced from 0.11 to a 0.03 whisper at 2.3–4.4 kHz with -6.5 dB/oct tilt,
  warmer low-mid body 95–260 Hz, 22 soft bubble clusters (2–4 round low-passed chirps 280–900 Hz, lp 2 kHz) + 7 low "plops",
  overall band-limit 70 Hz – 3.6 kHz, target RMS -23 dBFS, peak ceiling -6 dBFS.
* **Lake**: water body 55–820 Hz (-3.6 dB/oct), shallower swells (0.26..1.0 env), crest wash reduced from 900–3400 Hz/0.24
  to 750–2200 Hz/0.11 at -5.5 dB/oct, lower ripple, lapping wavelets 420–2000 Hz at 0.22 gain with soft bubbles (lp 2 kHz),
  band-limit 28 Hz – 2.5 kHz, RMS -27.5 dBFS, peak ceiling -8 dBFS.
* **Waterfall**: bands rebalanced to 70–3000 Hz (-1.8 … -5.2 dB/oct), 3–5 kHz spray reduced to 0.035 at -7.5 dB/oct, less
  turbulence depth (0.26), lower gulps, band-limit 30 Hz – 3.8 kHz, RMS -18 dBFS, peak ceiling -5 dBFS.
* **Underwater**: darker wash (0.05), quieter bubbles, band-limit 1.7 kHz, RMS -22 dBFS, peak -6 dBFS.
* **Dive splash**: darker burst (260–4800 Hz, -3.2 dB/oct), less spray (0.14, 2.2–5.6 kHz), band-limit 6.5 kHz, peak -3 dBFS.
* **Ear pressure**: softer tinnitus (0.040 vs 0.055), band-limit 6.5 kHz, RMS -22 dBFS, peak -6 dBFS.
* Manifest `spectrum` now also records `centroid_hz` and `rolloff95_hz` (`synth_spectrum_summary`).

### 1.2 Runtime: quieter base volumes, smooth curve, gain envelope, distance low-pass

Base volumes (`MakeVoiceDescs`, also shown in `ExoWaterAudioStatus`):

| Voice | Stage 3 | Stage 5.5 | change |
|---|---|---|---|
| stream | 0.55 | **0.34** | -4.2 dB |
| lake | 0.42 | **0.25** | -4.5 dB |
| waterfall | 0.85 | **0.46** | -5.3 dB |
| underwater (2D) | 0.58 | **0.34** | -4.6 dB |
| ear pressure (2D, scaled by 0.15 + 0.50*pressure) | 0.65 | **0.40** | -4.2 dB |
| dive splash | 0.85 | **0.60** | -3.0 dB (WAV also -1.7 dB RMS) |
| frogs | 0.25 (0.12–0.30) | **0.16** (0.08–0.19) | -3.9 dB |

Combined with the WAV-level reductions (-2.0 … -3.0 dB RMS for the ambient loops) the ambient beds sit **~6–8 dB**
below Stage 3 at equal distance, with much less high-frequency energy.

**Smooth distance gain** — `ExoWaterAudio::ComputeDistanceGain(Dist, Full, Zero)` is a C1 smootherstep on (1 - t):
1.0 up to `Full`, flat start, gentle middle, flat landing at 0.0 at `Zero` (no kink, no step):

| voice | full radius | zero radius | gain @25% | @50% | @75% | volume @50% (old linear) |
|---|---|---|---|---|---|---|
| stream | 150 cm | 1500 cm | 0.896 @ 487 cm | 0.500 @ 825 cm | 0.104 @ 1162 cm | 0.170 (old 0.202) |
| lake | 200 cm | 2000 cm | 0.896 @ 650 cm | 0.500 @ 1100 cm | 0.104 @ 1550 cm | 0.125 (old 0.151) |
| waterfall | 450 cm | 4600 cm | 0.896 @ 1487 cm | 0.500 @ 2525 cm | 0.104 @ 3562 cm | 0.230 (old 0.292) |

The lake duck near a river mouth is now blended with `SmoothStep01(600, 850 cm)` instead of switching at 700 cm.
The sampling ring around the camera now has a 4th radius at **1600 cm** (was 400/800/1200) so the lake's 20 m radius is
actually sampled before the source drops out.

**Smoothing envelope** — `ExoWaterAudio::StepGainEnvelope(Current, Target, Dt, AttackTau, ReleaseTau)`:
`Current += (Target - Current) * (1 - exp(-Dt / Tau))`, frame-rate independent, separate attack/release tau.

| layer | attack tau | release tau | 0->1 ramp | 1->0 ramp |
|---|---|---|---|---|
| stream / lake / waterfall loops | 0.45 s | 0.60 s | 43% @0.25 s, 67% @0.5 s, 89% @1.0 s, 95% @1.35 s | 44% @0.5 s, 19% @1.0 s, 10% @1.38 s, 5% @1.8 s |
| underwater / ear-pressure 2D layers | 0.22 s | 0.32 s | 68% @0.25 s, 90% @0.5 s, 99% @1.0 s | 21% @0.5 s, 4% @1.0 s |
| pitch | 0.33 s | 0.33 s | | |

* A loop always starts from volume 0 (`GWaterAudioMinComponentVolume`) and fades in through the envelope; the start
  threshold is target > 0.0015.
* When a source disappears (walking out of range, water region unloading, waterfall scan losing the column) the target
  becomes 0 and the voice **releases over ~1.8 s (to 5%)** while still playing at its last position; only when the
  envelope is below 0.0012 for 0.30 s is the component stopped. No hard cut.
* Surface <-> underwater crossfade (`UnderwaterAmount`) and `EarPressure` use the same exponential follower.
* Volume is applied to the component whenever it changed by > 0.0004 so quiet fades stay smooth in the mixer.

**Distance low-pass**: `ComputeDistanceLowPassHz(Closeness)` = octave-linear 20 kHz (closeness 1) -> 3 kHz (closeness 0):
0.9 -> 16.5 kHz, 0.75 -> 12.4 kHz, 0.6 -> 9.4 kHz, 0.45 -> 7.0 kHz, 0.3 -> 5.3 kHz, 0.15 -> 4.0 kHz. Closeness =
smoothed distance gain of the voice. It is combined with the existing underwater / ear-pressure low-pass
(`min(distanceLpf, 20000 -> 520 Hz / (1 + 1.6 * pressure))`), so submerged muffling still works and deep pressure
darkens it further.

**Status / logs**: `ExoWaterAudioStatus` (and `Exo.Water.AudioDebug 1`) now prints
`env=exp(attackTau 0.45s/2D 0.22s, releaseTau 0.60s/2D 0.32s; 90% 1.04s/1.38s)` and per voice
`label[on/off vol cur/target gain cur->target pitch lpf]` plus distances as before. Voice START/STOP logs mention the
follower time constants.

**Pure helpers + selftests**: `ExoWaterAudio::ComputeDistanceGain / StepGainEnvelope / ComputeDistanceLowPassHz` and
`ExoWaterAudio::SelfTests(OutPass, OutFail)` (curve shape / midpoint / soft edges, attack 90% within 0.6–1.5 s, release
10% within 1.0–2.0 s, no single-frame jump, LPF monotonic). Exposed in-game as console command `ExoAudioSelfTest`.

---

## 2. Tree / shrub SFX (`Scripts/audio/synthesize_audio_stage55.py`, `/Game/Audio/Trees`, `/Game/Audio/Vegetation`)

New `/Game/Audio/Trees` set (20 one-shots, all win over the old single hit):

| Sound | Variants | Layers | Peak / RMS (dBFS) |
|---|---|---|---|
| `S_TreeChop_1..5` | 5 | muffled wooden knock/thunk (5 damped modes, base 90–136 Hz per variant, downward glide, 2.4–3.6 ms raised-cosine onset) + soft low-mid "thock" noise (110–600 Hz, 30–45 ms) + gentler mid axe bite (420–2000 Hz, -3.8 dB/oct) + 3–5 splinter micro-crackles (800–3100 Hz) + fluttering debris/leaf rustle (2.1–5.4 kHz, 16–38 Hz grain) + low thud 62–82 Hz; low-pass 5 kHz | -4.0 / -25.5…-28.8 |
| `S_TreeChopBreak_1..3` | 3 | fibrous tearing split (150–1250 Hz, 32–48 Hz stick-slip AM) + 3–6 staggered low-mid split pops (150–320 Hz modes) + low thud 74–86 Hz + 9–14 splinter crackles + faint leaf rustle; low-pass 4.6 kHz | -3.5 / -25.3…-27.2 |
| `S_TreeCreak_1..3` | 3 | stick-slip pulse train (16–27 Hz wobble) through 4 wood formants (92–200 Hz) with 2 swells + fibre grain + 7–11 sparse stress ticks (520–2100 Hz); very quiet | -7.0…-8.1 / -25.0…-25.6 |
| `S_TreeFall_1..3` | 3 | 2.2–2.5 s whoosh: 3 airy bands (90–2300 Hz) swelling to 74% of the fall, 7–9 Hz flutter, 14–19 branch crackles whose gain/density grow toward the end, leaf-rustle swell, low air rumble 32–95 Hz | -4.0…-4.6 / -19.0…-20.0 |
| `S_TreeImpact_1..3` | 3 | heavy **dull** thud: 6 ms soft-attack sub thump 58–70 Hz pitch drop + 104–124 Hz body mode + low-passed thud noise 45–420 Hz + granular crunch + 2–4 staggered branch snaps (190–350 Hz modes + mid noise) + fluttering leaf burst (~0.6 s) + 14–20 low-mid debris crumble pops; low-pass 4.7 kHz | -3.0 / -25.1…-26.1 |
| `S_ShrubSnap_1..3` | 3 | 2–3 mid snaps (600–3600 Hz, -3.8 dB/oct) + woody knock + fibre tear + leaf shake; darker than Stage 2 | -4.5 / -30.1…-32.6 |

Legacy `/Game/Audio/Vegetation` names refreshed with the same algorithms (peak levels 3–3.5 dB lower than the old
-1 dBFS peaks, creaks -4 dB, leaf rustle -5 dB RMS, shrub snaps -4 dB RMS):
`S_Chop_Wood_1..3`, `S_Chop_Break_1..2`, `S_TreeCreak_1..2`, `S_TreeFall_1..2`, `S_TreeImpact_1..2`,
`S_LeavesRustle_1..2`, `S_ShrubBreak_1..2`. Full before/after table in `Saved/AudioStage55/analysis.txt`.

Trigger path (local player only, pooled 3D voices in `UExoGameAudioSubsystem`, "world" bucket: inner 400 cm, falloff
5500 cm, NaturalSound, dB at max -50, distance LPF 20 kHz -> 2.0 kHz over 1200–5500 cm):

| Event key | Asset | Base vol | Pitch jitter | Min interval | Round-robin |
|---|---|---|---|---|---|
| `Tree.Chop` | `S_TreeChop_1..5` | 0.64 | ±10% | 0.035 s | 5 variants |
| `Tree.ChopBreak` | `S_TreeChopBreak_1..3` | 0.76 | ±8% | 0.06 s | 3 |
| `Tree.Creak` | `S_TreeCreak_1..3` | 0.56 | ±7% | 0.25 s | 3 |
| `Tree.Fall` | `S_TreeFall_1..3` | 0.62 | ±7% | 0.30 s | 3 |
| `Tree.Impact` | `S_TreeImpact_1..3` | 0.84 | ±7% | 0.15 s | 3 |
| `Tree.Shrub` | `S_ShrubSnap_1..3` | 0.56 | ±10% | 0.04 s | 3 |

Round-robin starts at a random variant and advances by 1 each play (adjacent plays never repeat the same variant);
pitch jitter is uniform in ±jitter. Min-interval skips are counted (`ExoAudioStatus`) and logged at Verbose.

Hooks in `Trees/ExoAlderActor.cpp` (only the sound calls changed; Stage 5.3 pose/shake code untouched):
* `SpawnHitFx`: `ExoAudio::PlayTreeEvent(this, "Chop", SfxLoc, felling ? 1.08 : 1.0)`; felling blow additionally
  `"ChopBreak"` at `WorldPoint`.
* `SpawnFallStartFx`: `"Creak"` at base+60 cm, `"Fall"` at base+120 cm.
* `SpawnImpactFx`: `"Impact"` at the existing SfxLoc on the trunk.
* `PlayHarvestFx`: `"Chop"` at the harvest point with strength 0.85.
* `AExoTreeActor.cpp` (STREAM-owned) was **not edited**; it still calls `ExoVegAudio::PlayRandomVegSound` and now plays
  the refreshed softer WAVs from `/Game/Audio/Vegetation`. `ExoPlayerCharacter` shrub breaks likewise.

---

## 3. Construction SFX (`Audio/ExoGameAudioSubsystem.h/.cpp`, `/Game/Audio/Construction`)

### 3.1 Asset set (47 WAVs, `/Game/Audio/Construction`)

| Group | Count | Duration | Peak / RMS (dBFS) | Centroid | Design |
|---|---|---|---|---|---|
| `S_Con_Hit_Wood_Frame_1..3` | 3 | 0.26–0.30 s | -6.2…-5.8 / -23.9…-22.8 | 432–541 Hz | damped modes 168–228 Hz (fewer uppers) + boxy 120–420 Hz thock + 2–3 loose secondary knocks 28–75 ms later |
| `S_Con_Hit_Wood_Partial_1..3` | 3 | 0.32–0.36 s | -4.8…-4.2 / -23.7…-24.3 | 379–500 Hz | firmer modes + 170–950 Hz contact noise + low punch + 5–8 debris pops |
| `S_Con_Hit_Wood_Final_1..3` | 3 | 0.48–0.52 s | -3.8…-3.2 / -22.4…-23.8 | 414–484 Hz | solid clunk (stronger low punch 72 Hz, 1.10x decay) + tiny three-note completion tick 1318/1976/2637 Hz at -21 dB from 45 ms |
| `S_Con_Hit_Stone_*` (9) | 9 | 0.26–0.52 s | -6.2…-3.2 / -24.0…-27.6 | 666–810 Hz | low modes 96–128 Hz + gritty 260–2100 Hz noise (-4 dB/oct) + 3–7 micro-crackle grit |
| `S_Con_Hit_Metal_*` (9) | 9 | 0.26–0.52 s | -6.2…-3.2 / -25.0…-27.2 | 1257–1532 Hz | inharmonic detuned ring modes 300–390 Hz (slow beating) + 700–3200 Hz contact + short ring |
| `S_Con_Break_Wood_1..3` | 3 | 0.86–0.88 s | -4.0 / -26.0…-28.3 | 963–1038 Hz | 3–5 board/crack snaps (woody modes 168–228 Hz + 380–2400 Hz crack) + low thump + 16–23 splinter pops + 27–39 Hz fibre tear |
| `S_Con_Break_Stone_1..3` | 3 | 0.97–1.00 s | -4.0 / -24.5…-27.2 | 715–759 Hz | granular main crack (41 Hz AM) + low thump 64–74 Hz + stone modes + 2–3 secondary cracks + 22–29 rubble pops + dust swell |
| `S_Con_Break_Metal_1..3` | 3 | 0.84–0.86 s | -4.0 / -26.2…-30.0 | 1540–1660 Hz | inharmonic clank + 650–3600 Hz noise + 6–10 ratchet ticks (18 ms apart) + 3–5 secondary clatter hits |
| `S_Con_Place_<Mat>_1..3` | 9 | 0.34–0.38 s | -8.0 / -25.3…-29.8 | 297–840 Hz | soft 4.5 ms onset set-down clack, low-pass 2.3–3.6 kHz |
| `S_Con_Swing_1..2` | 2 | 0.24–0.25 s | -12.0…-12.2 / -25.0…-25.8 | 655 Hz | quiet airy whoosh (260–1900 Hz swell) |

All hits use a soft raised-cosine onset (1.8–2.8 ms), low-passed tops (4.2–5.6 kHz), peak ceilings -3.2…-8 dBFS, no
clipping; final variants are the loudest (peak -3.2…-3.8 dBFS). Full table: `Saved/AudioStage55/analysis.txt`.

### 3.2 Subsystem (`UExoGameAudioSubsystem`, world subsystem, game/PIE only, skipped on dedicated servers)

* Hidden transient owner actor + **24 pooled UAudioComponents**: 16 **action** voices (inner 180 cm, falloff 3800 cm,
  dB at max -50, distance LPF 20 kHz -> 2.6 kHz over 900–3800 cm) and 8 **world** voices (tree events: inner 400 cm,
  falloff 5500 cm, LPF -> 2.0 kHz over 1200–5500 cm). Free voice first, otherwise the oldest is reused.
* `PlayConstructionEvent(Event, Location, BlockDefId, ProgressBefore, Strength)` / `PlayTreeEvent(Event, Location,
  Strength)`; free helpers `ExoAudio::PlayConstructionEvent(const UObject* WorldContext, ...)` and
  `ExoAudio::PlayTreeEvent(...)` used by the hooks.
* Material from `ExoBlocks::Find(BlockDefId)` + `ExoAudio::ClassifyBlock`: `wood_*` / `frame` -> Wood; `stone_*` ->
  Stone; `iron_*` / `metal_*` / `steel_*` and all functional families (Pipe, Container, Battery, Solar, Refiner,
  Assembler, AssemblerAdvanced, WindTurbine, BasePanel, PilotSeat) and Storage/Production/Energy/Control categories ->
  Metal (device); fallback Wood.
* Hit stage from progress (`ExoAudio::ComputeHitStage(ProgressBefore, min(100, ProgressBefore + 25))` matching the
  server's +25 per hit): after <= 25 -> **Frame**; after >= 100 -> **Final**; otherwise **Partial**.
* Round-robin variants (random start, then +1 modulo count), pitch jitter, per-key min interval:

| Event keys | Variants | Base volume | Pitch jitter | Min interval |
|---|---|---|---|---|
| `Con.Hit.Wood.Frame / Partial / Final` | 3 | 0.60 / 0.72 / 0.86 | ±7 / ±7 / ±6% | 0.045 s |
| `Con.Hit.Stone.Frame / Partial / Final` | 3 | 0.64 / 0.76 / 0.90 | ±7 / ±7 / ±6% | 0.045 s |
| `Con.Hit.Metal.Frame / Partial / Final` | 3 | 0.58 / 0.68 / 0.80 | ±7 / ±7 / ±6% | 0.045 s |
| `Con.Break.Wood / Stone / Metal` | 3 | 0.86 / 0.88 / 0.82 | ±6% | 0.10 s |
| `Con.Place.Wood / Stone / Metal` | 3 | 0.60 / 0.62 / 0.58 | ±7% | 0.05 s |
| `Con.Swing` | 2 | 0.26 | ±8% | 0.08 s |

* Logs: `LogExoAudio`: `ExoAudio: play construction hit material=Wood stage=2(Final) block='wood_wall' progress=75 sound=S_Con_Hit_Wood_Final_2 variant=2/3 vol=0.86 pitch=0.972 at (x, y, z)`;
  same for `construction break`, `construction place`, `construction swing`, `tree event=Chop ...`. Missing assets warn
  once; skipped-by-interval is Verbose + counted.
* Console: `ExoAudioStatus` (pool, active voices, counters, attenuation summary, last event), `ExoAudioTest
  [all|construction|tree]` (plays every event once through the same code path in front of the local player, for QA),
  `ExoAudioSelfTest` (runs `ExoAudio::SelfTests` + `ExoWaterAudio::SelfTests` and logs PASS/FAIL).

### 3.3 Hook points (local player only, cosmetic, no logic changes)

`Stage4/ExoBuildComponent.cpp`:
* `ConfirmPlacement()` — after `Sub->SendRequest(PC, Req)` and the existing log: `ExoAudio::PlayConstructionEvent(PC,
  "Place", SfxLoc, SelectedBlockId)` at the placed block centre (rotation-aware, grid cell size).
* `TryMalletHit(PC)` — after the held-mallet check: quiet `"Swing"` at view + dir*90; before `SendRequest` the block id
  and progress are copied to locals (on authority the request may be applied inline and invalidate the block pointer);
  after `Sub->SendRequest`: `ExoAudio::PlayConstructionEvent(PC, "Hit", HitCm, SfxBlockId, ProgressBefore)` at the
  trace hit point.
* `TryMalletDismantle(PC)` — same local copies; after `SendRequest` + the existing log: `ExoAudio::PlayConstructionEvent(PC,
  "Break", HitCm, SfxBlockId, ProgressBefore)`. The existing log now prints the copied id/progress (identical text).
* Unrelated minimal fix: the file-local `SafeSize` helper in the anonymous namespace was renamed to `BuildSafeSize`
  because `Construction/ExoStructureActor.cpp` (another agent's file) defines an anonymous-namespace `SafeSize` too, and
  the new Audio source file changed the unity-build blob so both landed in the same translation unit (C2084). No
  behaviour change.

---

## 4. Synthesis / import tooling (`Scripts/audio/`, `Scripts/water/`)

| File | Role |
|---|---|
| `Scripts/audio/audio_dsp.py` | shared numpy DSP helpers (filters, envelopes, damped modes, crackle bank, WAV writer, diagnostics) |
| `Scripts/audio/synthesize_audio_stage55.py` | 20 tree WAVs (`SourceArt/Trees/Audio`) + 15 refreshed legacy veg WAVs (`SourceArt/Vegetation/Audio`) + manifests |
| `Scripts/audio/synthesize_construction_audio.py` | 47 construction WAVs (`SourceArt/Construction/Audio`) + manifest |
| `Scripts/water/synthesize_water_audio.py` | Stage 5.5 softened generators for the 10 water WAVs (`SourceArt/Water/Audio`) + manifest with centroid/roll-off |
| `Scripts/audio/import_audio_stage55.py` | UE Python importer: 92 SoundWaves -> `/Game/Audio/{Water,Trees,Construction,Vegetation}`, looping flags, save, reload verification, AssetRegistry check, report `Saved/AudioStage55/import_report.json` |
| `Scripts/audio/analyze_stage55_audio.py` | numeric before/after report -> `Saved/AudioStage55/analysis.txt` |
| `Scripts/audio/run_stage55_audio.ps1` | pipeline driver (`synth` / `import` / `analyze` / `all`) |
| `Scripts/audio/qa_stage55_audio.py` | windowed QA driver (1920×1080 Medium): `demo` and `water` modes |
| `Scripts/audio/README.md` | usage + full asset tables |

Import log evidence (`Saved/Logs/ExoWorld_audio_stage55_import.log`):
`Water imported 10/10 loops=6 listed=10`, `Trees imported 20/20 listed=20`, `Construction imported 47/47 listed=47`,
`Vegetation imported 15/15 listed=15`, `TOTAL SoundWaves imported: 92/92`, `DONE in 5.1s (imported=92, errors=0, warnings=0)`.
`/Game/Audio` is already in `DirectoriesToAlwaysCook`, so `Trees/` and `Construction/` cook automatically.

---

## 5. QA

### 5.1 Build & selftests

* **Editor build** (`Scripts/build.ps1 -Target Editor -Configuration Development`): **Succeeded** — full
  compile + link of `UnrealEditor-ExoWorld.dll` in `Saved/Logs/audio_stage55_build.log` and
  `audio_stage55_build2.log`; after the last `ExoWaterAudio.cpp` edit the build reported "Target is up to date,
  Result: Succeeded" (`audio_stage55_build3.log`) and the binary was used for the final QA runs below.
  Note: two transient build failures came from other agents' in-flight edits (`Character/ExoPlayerCharacter.cpp`,
  `ExoCharacterMovement.cpp`), and one real unity-build collision was fixed by renaming the file-local `SafeSize`
  helper in `ExoBuildComponent.cpp` to `BuildSafeSize` (see 3.3).
* **`ExoSelfTest` commandlet** (headless, final binary): `=== Self-test finished: 468 checks, 0 failures ===`
  (`Saved/Logs/audio_stage55_selftest_final.log`). The integrator has not yet wired `ExoAudio::SelfTests` /
  `ExoWaterAudio::SelfTests` into `ExoSelfTestCommandlet.cpp` (not my file); the same checks are run in-game through
  `ExoAudioSelfTest` (below) and are ready to be added to the commandlet.
* **`ExoAudioSelfTest` in-game** (QA demo run): **`ExoAudioSelfTest: 8 checks, 0 failures`** — material
  classification (17 block ids), hit-stage mapping, event table (volume order, min intervals, jitter 8–10%), event →
  asset naming, pool/attenuation constants, smootherstep distance curve, exponential envelope timings, distance LPF.
  (`Saved/AudioStage55/qa_demo_summary.txt`).

### 5.2 Import & asset verification

* `import_audio_stage55.py`: Water 10/10 (loops=6), Trees 20/20, Construction 47/47, Vegetation 15/15 —
  **92/92 SoundWaves, errors=0, warnings=0** (`Saved/Logs/ExoWorld_audio_stage55_import.log`,
  `Saved/AudioStage55/import_report.json`).
* `list_audio_assets.py` (UE Python listing after all runs): `/Game/Audio/Water` 10 SoundWaves (6 looping, flags
  verified), `/Game/Audio/Trees` 20, `/Game/Audio/Construction` 47, `/Game/Audio/Vegetation` 15 — **TOTAL 92, errors=0**
  (`Saved/Logs/ExoWorld_audio_stage55_list.log`, `Saved/AudioStage55/asset_listing.txt`).
* WAV-level QA: `Saved/AudioStage55/analysis.txt` (before/after RMS, peak, >1.5 kHz energy, centroid, roll-off, loop
  seams, gain curves, envelope tables, LPF table). Every loop `seam_ok == true`; no file clips.

### 5.3 Windowed QA 1 — construction + tree triggers (`Saved/Logs/qa55_audio_demo.log`, `Saved/QA/stage55_audio_demo.png`)

Launch: `/Game/Maps/ExoWorld?SaveSlot=QA55Audio&ResetSave=1&SkipMenu=1&Quality=Medium -game -windowed -ResX=1920 -ResY=1080`
driven by `Exo.UI.QAScript` (`Scripts/audio/qa_stage55_audio.py demo`).

* `ExoAudioTest all`: **21 voices started** in one frame (`active=21 totalPlays=21 skipped=1 missingAsset=0`), pool
  `24 voices (16 action construction, 8 world tree)`; `skipped=1` is the second `Con.Hit.Wood.Partial` call in the
  same frame (the demo calls progress 25 and 50 back to back -> same key -> min interval 0.045 s working as designed).
  Log examples:
  * `ExoAudio: play construction hit material=Wood stage=0(Frame) block='wood_block' progress=0 sound=S_Con_Hit_Wood_Frame_2 variant=2/3 vol=0.60 pitch=1.061 at (-39923, 19477, 2010)`
  * `ExoAudio: play construction hit material=Wood stage=1(Partial) block='wood_block' progress=25 sound=S_Con_Hit_Wood_Partial_2 variant=2/3 vol=0.72 pitch=1.000`
  * `ExoAudio: play construction hit material=Wood stage=2(Final) block='wood_block' progress=75 sound=S_Con_Hit_Wood_Final_3 variant=3/3 vol=0.86 pitch=1.000`
  * `ExoAudio: play construction hit material=Stone stage=2(Final) block='stone_block' progress=75 ... vol=0.90`
  * `ExoAudio: play construction hit material=Metal stage=2(Final) block='iron_sheathing' progress=75 sound=S_Con_Hit_Metal_Final_1 ... vol=0.80`
  * `ExoAudio: play construction break material=Wood block='wood_block' progress=100 sound=S_Con_Break_Wood_2 ... vol=0.86`
  * `ExoAudio: play construction break material=Metal block='conveyor' progress=50 sound=S_Con_Break_Metal_2 ... vol=0.82` (pipe/conveyor block classified as Metal)
  * `ExoAudio: play construction place material=Metal block='iron_sheathing' sound=S_Con_Place_Metal_1 ... vol=0.58`
  * `ExoAudio: play construction swing sound=S_Con_Swing_1 variant=1/2 vol=0.26`
  * `ExoAudio: play tree event=Chop sound=S_TreeChop_3 variant=3/5 vol=0.64 pitch=0.923`, `ChopBreak`, `Creak`, `Fall`,
    `Impact`, `Shrub` all resolved from `/Game/Audio/Trees` (no missing assets).
* **Real placement hook** (`ExoConBuild wood_block` -> `ExoBuildDist 200` -> `ExoBuildPlace`, then `stone_block`):
  `ExoAudio: play construction place material=Wood block='wood_block' sound=S_Con_Place_Wood_3 variant=3/3 ... at (-40022, 19445, 2050)`
  and `... material=Stone block='stone_block' sound=S_Con_Place_Stone_3 ... at (-40093, 19375, 2050)` fired at the
  placed block centres. (The third demo block `iron_frame` had an invalid preview 'too far', so no third live Place.)
* **Real tree chop / felling hook** (`ExoAxeTest`, real axe hits through the tree subsystem -> `AExoAlderActor`):
  `Chop` (variant 1/5, pitch 1.006) -> `Chop` felling blow (variant 2/5, strength 1.08 -> vol 0.69) -> `ChopBreak`
  (2/3) -> `Creak` (3/3) -> `Fall` (2/3) -> `Impact` (3/3, at the felled trunk 550 cm from the player);
  `ExoAxeTest: PASS - Black Alder felled & settled after 2 axe hit(s) in 2.9 s`. Final status:
  `pool=ready voices=24/24 active=0 totalPlays=29 skipped=1 missingAsset=0`.

### 5.4 Windowed QA 2 — water gain ramps near a lake (`Saved/Logs/qa55_audio_water.log`, `Saved/AudioStage55/water_ramp_timeline.txt`, `Saved/QA/stage55_audio_water.png`)

`ExoWaterLake` teleports to the shore; `ExoWaterAudioStatus` logged every ~1.2 s; real W/S key holds walk into the
lake, back out and in again (`Scripts/audio/qa_stage55_audio.py water`, 52 status lines). Excerpt (vol cur/target,
gain cur->target, LPF):

| # | time (UTC) | lake dist | lake vol cur/tgt | lake gain cur->tgt | lake LPF | context |
|---|---|---|---|---|---|---|
| 0 | 14.35.03 | 180 cm | 0.179 / 0.250 | 0.71 -> 1.00 | 11529 Hz | just teleported: voice fades in from 0 (start of the attack ramp) |
| 1 | 14.35.04 | 8 cm | 0.245 / 0.250 | 0.98 -> 1.00 | - | settled (gain 0.71->0.98 in ~1.2 s) |
| 2-7 | 14.35.06-12 | 10-24 cm | 0.250 / 0.250 | 1.00 -> 1.00 | - | at the water edge |
| 8 | 14.35.27 | 904 cm | 0.184 / 0.174 | 0.73 -> 0.70 | 12327 Hz | walking away (S) — gain falls, starts dulling |
| 9 | 14.35.28 | 1321 cm | 0.141 / 0.070 | 0.56 -> 0.28 | 8719 Hz | **current vol lags target: fade-out in progress** |
| 10 | 14.35.29 | 1359 cm | 0.049 / 0.061 | 0.19 -> 0.24 | 4311 Hz | overshoot below target -> **fade-in in progress** as distance fluctuates |
| 13 | 14.35.33 | 1484 cm | 0.046 / 0.036 | 0.19 -> 0.15 | 4303 Hz | farthest point of the walk (~15 m), gain 0.15, −16 dB LPF at 4.3 kHz |
| 17 | 14.35.38 | 1319 cm | 0.069 / 0.070 | 0.27 -> 0.28 | 4957 Hz | turning around |
| 18 | 14.35.39 | 909 cm | 0.124 / 0.173 | 0.49 -> 0.69 | 7615 Hz | walking back (W): **vol below target, ramping up smoothly** |
| 22 | 14.35.44 | 504 cm | 0.227 / 0.241 | 0.91 -> 0.96 | 16520 Hz | approaching: LPF opening (16.5 kHz) |
| 24 | 14.35.46 | 16 cm | 0.250 / 0.250 | 1.00 -> 1.00 | - | back at the shore, filter fully open |
| 26 | 14.35.49 | 133 cm | 0.148 / 0.058 | 1.00 -> 1.00 | 1192 Hz | **wading/swimming: underwater=1 submersion=108 cm, uwCrossfade 0.96, surface duck 0.23**, lake muffled to 1.2 kHz, underwater loop fades in (vol 0.274 -> 0.327) |
| 27 | 14.35.50 | 16 cm | 0.064 / 0.050 | 1.00 -> 1.00 | 2201 Hz | surfacing: uwCrossfade 0.91, surfaceScale 0.20, still ducked |
| 28 | 14.35.51 | 28 cm | 0.213 / 0.245 | 1.00 -> 1.00 | - | above water again: surface loop rises back 0.213 -> 0.245 -> 0.250, underwater loop releases 0.041 -> 0.002 -> off |
| 47-51 | 14.36.14-19 | 37 -> 986 cm | 0.250 -> 0.167 | 1.00 -> 0.62 | 10824 Hz | second walk away: gain 0.99 -> 0.97 -> 0.81 -> 0.83 -> 0.67 with vol trailing below target |

Additional evidence in the same log:
* **Waterfall source lost -> smooth release**: at arrival a live waterfall cell was detected 3482 cm away:
  `waterfall[on vol 0.070/0.057 gain 0.15->0.12 lpf 3984Hz]`; one sample later the scan lost it
  (`dist=-1cm (none within 46 m)`): `vol 0.012/0.000 gain 0.03->0.00 lpf 3191Hz` -> `0.002/0.000 lpf 3063Hz` -> off.
  No instantaneous cut: the voice released over ~2.4 s of logged samples while keeping its last position.
* **Envelope constants** echoed in every status line: `env=exp(attackTau 0.45s/2D 0.22s, releaseTau 0.60s/2D 0.32s; 90% 1.04s/1.38s)`.

Screenshots: `Saved/QA/stage55_audio_water.png` (shore view of the lake, 1920×1080 Medium) and
`Saved/QA/stage55_audio_water_after.png`; `Saved/QA/stage55_audio_demo.png` (construction/tree demo run).

### 5.5 What was NOT exercised live / known limitations

* **No listening by ear**: all verification is numeric (WAV RMS/peak/spectrum/centroid/roll-off, loop seam metrics),
  code-level selftests and runtime log evidence. Perceptual quality ("softer, warmer, less harsh") is inferred from
  the measured spectra (e.g. energy > 1.5 kHz cut by 4–8x on water, peaks lowered 2–3.5 dB, soft onsets, low-passed tops).
* **`TryMalletHit` / `TryMalletDismantle` hook lines** were not triggered through simulated mouse + hotbar input in
  QA; the same `ExoAudio::PlayConstructionEvent` path was exercised live for `Place` (`ExoBuildPlace`) and for every
  `Hit` material/stage, `Break` material, `Place` material and `Swing` via `ExoAudioTest`; stage selection and material
  classification are covered by `ExoAudioSelfTest`. The hook lines are single calls placed after `SendRequest`.
* **`AExoTreeActor.cpp` (STREAM-owned)** and `AExoPlayerCharacter` shrub breaks still call `ExoVegAudio` (not edited):
  they now play the refreshed, softer `/Game/Audio/Vegetation` WAVs, but keep the old helper's attenuation
  (inner 6 m / falloff 65 m, no distance LPF) and 6% pitch jitter. Switching them is a 1-line change per call to
  `ExoAudio::PlayTreeEvent(this, "Chop"/"Impact"/"Creak"/"Fall", Loc)` if STREAM/MOVEMENT wants the pooled 55 m voice
  with distance LPF.
* **River/stream ramp** is not separately driven in the windowed QA walk (no stream was within the lake's sampling
  rings); it uses the identical `ComputeDistanceGain` + `StepGainEnvelope` + distance-LPF code path as the lake and
  waterfall. The walk-away gain bottomed at 0.15 (dist 1484 cm) rather than 0 because terrain stopped the backward
  walk; the release-to-zero was observed on the lost waterfall source.
* **`iron_frame`** live placement had an invalid preview ('too far') in QA, so `S_Con_Place_Metal_*` was verified via
  `ExoAudioTest` only.
* `ExoAudio::SelfTests` / `ExoWaterAudio::SelfTests` are **not yet wired** into `Tests/ExoSelfTestCommandlet.cpp`
  (not edited per instructions; integrator action: call both with the existing `Pass`/`Fail` arrays).
* `ExoBuildComponent.cpp` needed a 1-line rename of the anonymous-namespace `SafeSize` helper to `BuildSafeSize` to
  avoid a unity-build collision with `Construction/ExoStructureActor.cpp` (triggered by adding the new Audio source).

---

## 6. Files changed / added

| File | Change |
|---|---|
| `Source/ExoWorld/Water/ExoWaterAudio.h/.cpp` | Stage 5.5: pure helpers (`ComputeDistanceGain`, `StepGainEnvelope`, `ComputeDistanceLowPassHz`, `SelfTests`), lower base volumes, smootherstep targets, exponential attack/release envelope, distance LPF, 4th sampling ring (1600 cm), smooth lake duck, status/log extensions, 0.0015 start threshold, ~1.8 s release before stop |
| `Source/ExoWorld/Audio/ExoGameAudioSubsystem.h/.cpp` (NEW) | pooled 24-voice subsystem (16 action + 8 world), material/stage classification, event table (base volume, jitter, min interval, round-robin), `ExoAudio::PlayConstructionEvent` / `PlayTreeEvent` / `SelfTests`, `LogExoAudio` logs, console `ExoAudioStatus`, `ExoAudioTest`, `ExoAudioSelfTest` |
| `Source/ExoWorld/Stage4/ExoBuildComponent.cpp` | sound hooks in `ConfirmPlacement`, `TryMalletHit`, `TryMalletDismantle`; include; `SafeSize` -> `BuildSafeSize` (unity collision fix) |
| `Source/ExoWorld/Trees/ExoAlderActor.cpp` | sound trigger lines replaced with `ExoAudio::PlayTreeEvent` (Chop / ChopBreak / Creak / Fall / Impact); include added |
| `Scripts/water/synthesize_water_audio.py` | Stage 5.5 softened generators (stream, lake, fall, underwater, splash, ear pressure), centroid/roll-off in manifest, updated descriptions |
| `Scripts/audio/audio_dsp.py`, `synthesize_audio_stage55.py`, `synthesize_construction_audio.py` (NEW) | shared DSP helpers; 20 tree + 15 legacy veg WAVs; 47 construction WAVs; manifests |
| `Scripts/audio/import_audio_stage55.py`, `list_audio_assets.py`, `analyze_stage55_audio.py`, `parse_water_ramp.py`, `qa_stage55_audio.py`, `run_stage55_audio.ps1`, `README.md` (NEW) | import (92 SoundWaves), listing/verification, numeric analysis, ramp parser, windowed QA driver, pipeline driver, docs |
| `SourceArt/Water/Audio/*`, `SourceArt/Trees/Audio/*` (NEW), `SourceArt/Construction/Audio/*` (NEW), `SourceArt/Vegetation/Audio/*` | regenerated WAVs + `audio_manifest.json` (Water 10, Trees 20, Construction 47, Vegetation 15) |
| `Content/Audio/Water/*` (10, re-imported), `Content/Audio/Vegetation/*` (15, re-imported), `Content/Audio/Trees/*` (20, NEW), `Content/Audio/Construction/*` (47, NEW) | SoundWave assets |
| `STAGE_5_5_AUDIO.md` (NEW), `WATER_AUDIO.md` (appended Stage 5.5 section) | docs |

QA artifacts: `Saved/Logs/audio_stage55_build*.log`, `audio_stage55_selftest*.log`, `ExoWorld_audio_stage55_import.log`,
`ExoWorld_audio_stage55_list.log`, `qa55_audio_demo.log`, `qa55_audio_water.log`; `Saved/AudioStage55/analysis.txt`,
`import_report.json`, `asset_listing.txt`, `qa_demo.txt`, `qa_demo2.txt`, `qa_demo_summary.txt`, `qa_water.txt`,
`water_ramp_timeline.txt`, `water_ramp_rows.json`; screenshots `Saved/QA/stage55_audio_demo.png`,
`Saved/QA/stage55_audio_water.png`, `Saved/QA/stage55_audio_water_after.png`.

No git commits were made.
