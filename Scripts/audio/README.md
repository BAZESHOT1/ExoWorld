# Scripts/audio — Stage 5.5 audio synthesis & import (Agent AUDIO)

All sounds are **original procedural numpy synthesis** (no samples, no third-party audio) and are released as
**CC0 1.0** by ExoWorld. Format: 44.1 kHz, 16-bit signed PCM, mono WAV, deterministic 1 LSB triangular dither.
No file clips (peak ceilings <= -3.0 dBFS), every onset uses a soft raised-cosine attack helper.

## Files

| File | Purpose |
|---|---|
| `audio_dsp.py` | Shared DSP helpers (FFT zero-phase band filter, band noise, smooth envelopes, damped sine modes, micro-crackle bank, soft finalize, WAV writer, spectrum/loop diagnostics). |
| `synthesize_audio_stage55.py` | Tree / shrub SFX: new `/Game/Audio/Trees` set (20 WAVs) + refreshed legacy `/Game/Audio/Vegetation` names (15 WAVs). Writes `SourceArt/Trees/Audio/audio_manifest.json` and `SourceArt/Vegetation/Audio/audio_manifest.json`. |
| `synthesize_construction_audio.py` | Construction SFX: 47 WAVs for `/Game/Audio/Construction` (mallet hit wood/stone/metal x Frame/Partial/Final x 3 variants = 27, break x 3 materials x 3 = 9, place x 3 materials x 3 = 9, swing x 2). Writes `SourceArt/Construction/Audio/audio_manifest.json`. |
| `import_audio_stage55.py` | UE Python (editor commandlet): deletes + re-imports every Stage 5.5 WAV (Water 10, Trees 20, Construction 47, Vegetation 15 = 92 SoundWaves), applies looping flags (Water `*_Loop` + `S_Water_Frogs`), saves, reloads, verifies looping flags + asset-registry/editor listings, writes `Saved/AudioStage55/import_report.json`. |
| `analyze_stage55_audio.py` | Numeric QA (no listening): before/after RMS/peak/spectrum/centroid tables, distance-gain curves, gain-envelope ramp tables, distance low-pass table, attenuation design. Writes `Saved/AudioStage55/analysis.txt`. |
| `list_audio_assets.py` | UE Python (commandlet): lists `/Game/Audio/{Water,Trees,Construction,Vegetation}` SoundWaves, verifies looping flags/classes -> `Saved/AudioStage55/asset_listing.txt`. |
| `qa_stage55_audio.py` | Windowed QA driver (1920x1080, Medium, `SaveSlot=QA55Audio`, SkipMenu): `demo` (ExoAudioSelfTest + ExoAudioTest all + real ExoBuildPlace + real ExoAxeTest) and `water` (ExoWaterLake + W/S walk with ExoWaterAudioStatus samples) -> `Saved/Logs/qa55_audio_<mode>.log`, `Saved/QA/stage55_audio_*.png`. |
| `parse_water_ramp.py` | Parses `ExoWaterAudioStatus` lines from the water QA log into `Saved/AudioStage55/water_ramp_timeline.txt` (lake distance/vol/gain/LPF, waterfall release, underwater crossfade). |
| `run_stage55_audio.ps1` | Pipeline driver: `-Mode synth|import|all|analyze` (synth also runs `Scripts/water/synthesize_water_audio.py --force`). |

Water loop synthesis lives in `Scripts/water/synthesize_water_audio.py` (Stage 5.5 updated generators for stream,
lake, waterfall, underwater, dive splash, ear pressure; manifests gain `centroid_hz` / `rolloff95_hz`).
It is imported by `Scripts/water/build_water_audio_assets.py` (Stage 3 importer) **or** by
`import_audio_stage55.py` (Stage 5.5, all sets in one pass).

## Sound sets

### `/Game/Audio/Water` (10, regenerated Stage 5.5: softer, darker, lower RMS)
| Name | Loop | Stage 3 -> 5.5 RMS (dBFS) | Change |
|---|---|---|---|
| `S_Water_Stream_Loop` | yes | -20.0 -> -23.0 | gentle river: pink-ish bed 170-2500 Hz, dark tilt, top rolled off at 3.6 kHz, low-mid body, round low-passed bubbly chirps (280-900 Hz), almost no hiss (energy >1.5 kHz 24.6% -> 4.3%) |
| `S_Water_LakeWaves_Loop` | yes | -25.0 -> -27.5 | very soft lapping hush: 55-820 Hz water body, shallower slow swells, quiet low lapping wavelets, top rolled off at 2.5 kHz |
| `S_Water_Fall_Loop` | yes | -15.8 -> -18.4 | soft roar: 70-3000 Hz low-mid bands, spray reduced to a whisper, top rolled off at 3.8 kHz (energy >1.5 kHz 16.7% -> 2.5%) |
| `S_Water_Underwater_Loop` | yes | -20.0 -> -22.0 | darker (1.7 kHz top), quieter wash/bubbles |
| `S_Water_Dive_Splash` | no | -21.9 -> -23.6 | softer thump/burst, less spray, rolled off at 6.5 kHz |
| `S_Water_EarPressure_Loop` | yes | -20.7 -> -22.7 | softer tinnitus layer, 6.5 kHz top |
| `S_Frog_Croak_1..3`, `S_Water_Frogs` | no / yes | unchanged | quiet frogs (runtime volume lowered in `ExoWaterAudio`) |

All loops use circular synthesis (FFT filtering of full-length noise + integer-cycle oscillators + wrap-around
events), so the seam is continuous: `loop_health.seam_ok == true` for every loop in the manifest.

### `/Game/Audio/Trees` (20, new primary tree set)
| Name | Count | Layers |
|---|---|---|
| `S_TreeChop_1..5` | 5 | muffled wooden knock/thunk (damped modes 90-136 Hz with downward glide, raised-cosine onset) + soft low-mid "thock" body + gentle mid axe-bite + 3-5 splinter micro-crackles + soft fluttering debris/leaf rustle; top rolled off at 5 kHz; peak -4 dBFS |
| `S_TreeChopBreak_1..3` | 3 | deeper felling-notch crack: fibrous tearing (32-48 Hz stick-slip AM) + 3-6 staggered low-mid split pops + low thud + 9-14 splinter crackles + leaf rustle |
| `S_TreeCreak_1..3` | 3 | subtle trunk stress creak (stick-slip pulse train through wood formants 92-200 Hz) + 7-11 sparse stress ticks; quiet (-25 dBFS RMS, peak -7 dBFS) |
| `S_TreeFall_1..3` | 3 | 2.1-2.5 s falling whoosh through branches: 3 airy bands swelling to 74%, 7-9 Hz flutter, 14-19 branch crackles accelerating toward the end, leaf rustle swell, low air rumble |
| `S_TreeImpact_1..3` | 3 | heavy dull thud (soft-attack 6 ms sub 58-70 Hz pitch drop + low body mode + low-passed thud noise, crunch) + 2-4 staggered branch snaps + fluttering leaf burst (~0.6 s) + 14-20 low-mid debris crumble pops |
| `S_ShrubSnap_1..3` | 3 | soft twig snap: 2-3 mid snaps + woody knock + fibre tear + leaf shake (darker than Stage 2, peak -4.5 dBFS) |

### `/Game/Audio/Vegetation` (15, legacy names refreshed with the same Stage 5.5 algorithms)
`S_Chop_Wood_1..3`, `S_Chop_Break_1..2`, `S_TreeCreak_1..2`, `S_TreeFall_1..2`, `S_TreeImpact_1..2`,
`S_LeavesRustle_1..2`, `S_ShrubBreak_1..2` — so `AExoTreeActor`, `ExoVegAudio` shrub breaks in
`ExoPlayerCharacter` and `ExoVegetationEffects` get the softer/layered sounds without touching STREAM/MOVEMENT files.

### `/Game/Audio/Construction` (47, new)
| Prefix | Count | Design |
|---|---|---|
| `S_Con_Hit_<Wood\|Stone\|Metal>_Frame_1..3` | 9 | assembly stage 0 (progress 0->25): hollow rattly knock - lower boxy body, fewer upper modes, 2-3 loose secondary knocks 28-75 ms after the hit |
| `S_Con_Hit_<Mat>_Partial_1..3` | 9 | stage 1 (25->50, 50->75): firmer modal knock + low punch + small debris crackle tail (5-8 pops) |
| `S_Con_Hit_<Mat>_Final_1..3` | 9 | stage 2 (75->100): solid clunk (strongest low punch, longer modal decay) + tiny soft three-note completion tick (1318/1976/2637 Hz, -21 dB below peak, from 45 ms) |
| `S_Con_Break_<Mat>_1..3` | 9 | dismantle: Wood = 3-5 board/crack snaps with woody resonances + fibre tear + 16-23 splinter crackles; Stone = granular main crack + stone mode + 2-3 secondary cracks + 22-29 rubble pops + dust swell; Metal = detuned inharmonic clank + 6-10 ratchet ticks + 3-5 secondary loose-piece clatters |
| `S_Con_Place_<Mat>_1..3` | 9 | frame placed: soft set-down clack (4.5 ms raised-cosine onset, low-passed 2.3-3.6 kHz, peak -8 dBFS) |
| `S_Con_Swing_1..2` | 2 | quiet mallet swing whoosh (0.24-0.25 s, peak -12 dBFS) |

Material profiles: **Wood** = damped low-mid modes 168-228 Hz + 170-950 Hz thock noise + boxy 120-420 Hz layer;
**Stone** = lower modes 96-128 Hz + gritty 260-2100 Hz noise + micro-crackle grit; **Metal** = inharmonic detuned
ring modes 300-390 Hz base with slow beating + 700-3200 Hz contact noise + short ring.

## Usage

```powershell
# everything: synth (water + trees + construction) -> numeric analysis -> UE import
.\Scripts\audio\run_stage55_audio.ps1 -Mode all

# individual steps
python Scripts\water\synthesize_water_audio.py --force
python Scripts\audio\synthesize_audio_stage55.py --force
python Scripts\audio\synthesize_construction_audio.py --force
python Scripts\audio\analyze_stage55_audio.py
.\Scripts\audio\run_stage55_audio.ps1 -Mode import

# water only through the Stage 3 pipeline (kept working)
.\Scripts\water\run_water_audio.ps1 -Mode all -Force
```

Import notes: `import_audio_stage55.py` deletes each target asset first so `looping` is always re-applied, then
reloads from disk and checks the flag + AssetRegistry entry for every package. `/Game/Audio` is already in
`DirectoriesToAlwaysCook` (Config/DefaultGame.ini), so all new folders (`Trees`, `Construction`) cook automatically.

Runtime consumers:
* `Water/ExoWaterAudio.*` -> `/Game/Audio/Water/*` (smooth gain envelope + distance low-pass, see STAGE_5_5_AUDIO.md)
* `Audio/ExoGameAudioSubsystem.*` -> `/Game/Audio/Construction/*`, `/Game/Audio/Trees/*` (pooled 3D voices)
* `Vegetation/ExoVegetationEffects.*` (ExoVegAudio, unchanged) -> `/Game/Audio/Vegetation/*` (refreshed assets)
