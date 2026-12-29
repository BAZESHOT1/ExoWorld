# Stage 5.8 — LIGHTING: dark interiors and caves (Agent LIGHT-INTERIOR)

User complaint (RU): «Я так же заметил, что внутри построек и в пещерах все еще светло (Хотя доступа солнца там нет) - исправь это».

Scope (files owned / edited, no git commits):
- `Source/ExoWorld/Rendering/ExoWorldEnvironment.h/.cpp` — probe cadence + smoothing + quantised push of the interior
  factor into the sky light intensity and the daytime auto-exposure max EV; new `Exo.Light.Interior*` cvars; getters.
- `Source/ExoWorld/Rendering/ExoInteriorProbe.h/.cpp` — **new**: pure helper library (ray fan, visibility, sky-factor
  curve, exposure cap, smoothing, quantisation, ray-slab clip, 3D-DDA lattice walk, structure probe), the world probe
  (`ProbeSkyVisibility`) and `ExoInterior::SelfTests`.
- This doc.

Not edited: `Config/DefaultEngine.ini`, `Rendering/ExoQualitySubsystem.*`, `Construction/*`, `Tests/ExoSelfTestCommandlet.cpp`,
`World/ExoChunkSubsystem.*` (no new helper was needed — the existing read-only `SampleLoadedSdfCm` is used).

---

## 1. Root cause — why interiors and caves were lit without sun access

The Stage 5.6 rig (`Docs/STAGE_5_6_LIGHTING.md`) lights the world with exactly two kinds of light:

| Source | What it is | Does it know about caves / rooms? |
|---|---|---|
| Sun (60000 lux) / MoonKey (1320 lux) directional lights | direct light, Virtual Shadow Maps (VSM) | **Yes.** VSM rasterises all non-Nanite geometry: voxel terrain is a runtime `UExoChunkMeshComponent` (a `UProceduralMeshComponent`, `CastShadow=true`, `bUseAsOccluder=true`, Movable, `World/ExoChunkActor.cpp`, `Voxel/ExoChunkMeshComponent.cpp`) and structure blocks are runtime ISM instances (`Construction/ExoStructureActor.*`). A closed roof / cave ceiling blocks the direct sun/moon key. |
| `USkyLightComponent` real-time captured sky light (0.38 day / 0.06 night) + the Lumen GI indirect it feeds | ambient | **No.** The sky light is a single global cubemap captured from the sky atmosphere (actor at `(0,0,2000)`); its intensity is applied uniformly to every lit surface and Lumen bounce, regardless of where the viewer stands. |

Why Lumen cannot occlude it either: `Config/DefaultEngine.ini` has `r.DynamicGlobalIlluminationMethod=1` (Lumen),
`r.GenerateMeshDistanceFields=True`, `r.Lumen.TraceMeshSDFs=1`, hardware RT off. Lumen's scene / Global Distance Field
only contain primitives with a **mesh distance field asset** (or Nanite / landscape). The voxel terrain is generated at
runtime as procedural mesh sections — it has **no mesh distance field** — so it is absent from the Lumen scene,
the Global SDF and Lumen's screen-probe traces fall back to nothing inside a cave. Runtime ISM instances of static meshes
are also not a reliable occluder for the diffuse ambient. (Flipping `bAffectDistanceFieldLighting` / `bVisibleInRayTracing`
on the chunk PMC would not help: the engine only voxelises meshes that have a distance-field build; a runtime PMC has
none and cannot get one without an offline build.)

Net effect: inside a closed room or a dug cave the direct sun is shadowed correctly, but the **ambient sky light
(0.38 × captured sky) is still applied at full strength**, plus Lumen's sky-fed indirect, and the histogram auto exposure
(EV clamp up to 15.5 at day) normalises the dark room part of the way back toward daylight. That is the "всё ещё светло".

## 2. Chosen technique — sky-visibility probe scaling the ambient

Physically, the light that is missing inside is the sky's hemisphere irradiance. Stage 5.8 estimates how much open sky
is visible from the local player's camera and uses that as the ambient multiplier:

1. **Probe** (`ExoInterior::ProbeSkyVisibility`, 10 Hz): cast 13 cosine-weighted upward rays from the local player
   camera (`APlayerController::PlayerCameraManager->GetCameraLocation()`) of length `Exo.Light.InteriorRayLengthCm`
   (default 2600 cm = 26 m):
   - 1 ray straight up (weight 1.0 = cos 0°),
   - ring of 4 rays at 60° elevation (azimuth 45°, 135°, 225°, 315°), weight sin 60° = 0.866,
   - ring of 8 rays at 25° elevation (azimuth 0°, 45°, … 315°), weight sin 25° = 0.423.
   Per-ray weight = projected solid angle (cosine law) → the sum is a cosine-weighted hemisphere quadrature
   (weights sum 7.845). The zenith ray dominates (a roof directly overhead is "seen" immediately), the lower ring
   captures walls / cave mouths / shafts.
   - **Terrain**: adaptive march along each ray against loaded voxel chunk SDFs via the existing read-only
     `UExoChunkSubsystem::SampleLoadedSdfCm` (reflects dug tunnels and filled blocks, since it samples the live chunk
     `FExoChunkData`). Advance = clamp(SDF clearance × 0.5, 25 cm, 250 cm) — sphere-trace-like: long steps in open air,
     25 cm steps near surfaces, the 0.5 factor covers trilinear error of the 1 m voxel grid so a 1 m roof cannot be
     jumped over. A sample with `SDF < 0` (solid) blocks the ray. Unloaded chunks count as open air.
   - **Structures**: for every structure in `UExoConstructionSubsystem::GetStructures()` (pre-filtered to those within
     the probe sphere, local cell bounds computed once per probe from `CellToBlock`), the ray is transformed into the
     structure's local lattice (`OriginCm`, `Rotation`, `GridKind` → cell 100 cm Big grid / 25 cm Small grid) and a
     3D-DDA walk (`ExoInterior::WalkCellsRay`) visits the occupied cells (`CellToBlock`) between the ray's slab entry
     and exit. Any occupied cell blocks the ray, **except** block defs whose id contains `glass` (greenhouse roofs /
     windows stay sky-lit; `IsSkyTransparentBlock`), and stale occupancy entries (invalid block index) are ignored.
     Multi-cell blocks, rotated structures and small-grid (25 cm) structures work because `CellToBlock` is the
     authoritative occupancy map (same one placement uses).
2. **Visibility → factor** (`ComputeSkyFactor`): `V = Σ w_i·visible_i / Σ w_i` (0..1);
   `factor = MinSky + (1 − MinSky) · smoothstep(0.05, 0.65, V)` with `MinSky = Exo.Light.InteriorMinSky` (0.08).
   - V = 1 (open sky) → factor **exactly 1.0** → outdoor frames are bit-identical to Stage 5.6.
   - V ≤ 0.05 (cave / closed room) → factor = MinSky (8 % ambient).
   - Partial shelter (veranda roof, room with one open side, cave mouth, beside a wall) → smoothly between:
     a single overhead blocker (parasol / 1×1 eave) leaves V ≈ 0.87 > 0.65 → factor 1.0 (no popping under small eaves);
     a roof that also blocks the 60° ring gives V ≈ 0.43 → factor ≈ 0.72; only the low ring open gives V ≈ 0.22 → ≈ 0.25.
3. **Smoothing + quantisation** (`SmoothFactor`, `QuantizeFactor`): exponential smoothing τ =
   `Exo.Light.InteriorSmoothSeconds` (0.35 s; frame-rate independent, no overshoot, Δt clamped to 0.25 s) then
   quantisation to 0.005 (200 buckets, 0 and 1 exact) so the render state is only pushed when the bucket changes.
4. **Apply** (`AExoWorldEnvironment::ApplyInteriorVisuals`, `ApplyBaselineLook`, `ApplyUnderwaterVisuals`):
   - **Sky light intensity** = `TimeLook.SkyLightIntensity × factor` (the single ambient lever: sky light + Lumen
     indirect fed by it). Pushed through the existing Stage 5.7 quantised cache (`LastPushedSkyLightIntensity`, 0.0015),
     so no per-frame `SetIntensity` when nothing changes. Outdoors factor = 1.0 → cache behaves exactly as before.
   - **Daytime auto-exposure cap**: `Enclosure01 = clamp((1 − factor) / (1 − MinSky), 0, 1)` (0 at open sky, 1 at full
     enclosure); `AutoExposureMaxBrightness = lerp(BaseMaxEV, min(BaseMaxEV, cap), Enclosure01)` with
     `cap = Exo.Light.InteriorExposureCapEV` (13.2 EV100, floored at `MinEV + 0.5`). Without it the histogram meter
     would simply raise EV toward the 15.5 day clamp and re-brighten the dark room; with it the interior stays
     visibly darker than outdoors (capped at a typical noon-outdoor EV), while the night band [9.6..10.2] is already
     below the cap and stays untouched. Exposure bias/grade/fog/atmosphere/sun/moon are not modified.
   - Direct sun / moon light is **not** scaled: if VSM shadows work, a closed room stays dark and a window/door shaft
     still receives real sunlight; nothing here fakes or replaces the sun.
   - Underwater: `ApplyUnderwaterVisuals` multiplies its sky-light value by the interior factor as well (underwater
     cave stays dark) and re-applies the exposure cap.

### Why this is robust / safe
- Local per-machine effect (each client's own `AExoWorldEnvironment`), no replication, nothing stored — works in
  single-player and LAN, also covers client-side predicted digging immediately (chunk SDF is local).
- Uses only existing read-only APIs: `UExoChunkSubsystem::SampleLoadedSdfCm`, `UExoConstructionSubsystem::GetStructures`,
  `FExoStructure::CellToBlock/OriginCm/Rotation/GridKind`. No streaming / placement / physics changes.
- Dedicated server: `EnsureForWorld` returns null and `UpdateInteriorLighting` early-outs on `NM_DedicatedServer`.
- No local player camera (menu panorama / spectator without a view): visibility is treated as 1.0 → outdoor look.
- Manual `SetSunRotation` override: `ApplyInteriorVisuals` only touches the sky-light intensity and the exposure max
  EV — never the sun/moon rotation or intensity, so it cannot break the override. It does not run `ApplyBaselineLook`,
  so manual-override frames are not overwritten.
- `InvalidateBaselinePushCache` / `RestoreUnderwaterBaseline`: unchanged; the baseline push now writes
  `BaseSkyLight × InteriorSkyFactor` and the capped max EV, keeping the caches consistent.

## 3. Cvars (all `ECVF_Default`, set live via console / `[SystemSettings]`, none touched by quality presets)

| CVar | Default | Range (clamped in code) | Meaning |
|---|---|---|---|
| `Exo.Light.InteriorOcclusion` | `1` | 0 / 1 | 1 = probe + dim ambient inside (default); 0 = off → target factor 1 (smooth fade back). |
| `Exo.Light.InteriorMinSky` | `0.08` | 0.02 .. 0.5 | Skylight multiplier in a fully enclosed room / deep cave (1 = open sky). |
| `Exo.Light.InteriorProbeHz` | `10.0` | 1 .. 30 | Probe rate (Hz) while the game runs. |
| `Exo.Light.InteriorRayLengthCm` | `2600` | 400 .. 8000 | Probe ray length (cm). Must be at least the thickness of the roofs / rock you expect to occlude (26 m covers any built roof and normal cave ceilings). |
| `Exo.Light.InteriorSmoothSeconds` | `0.35` | 0.05 .. 3.0 | Exponential smoothing time constant of the factor (enter/leave fade, no popping). |
| `Exo.Light.InteriorExposureCapEV` | `13.2` | ≤ 0 disables | Daytime auto-exposure max EV100 cap while enclosed. Lower = darker interiors (e.g. 12.5); higher = brighter; must stay below the day max EV 15.5 to have an effect. |
| `Exo.Light.InteriorDebug` | `0` | 0 / 1 | Logs every probe (camera, occluded rays, visibility, target) and every factor change / enclosure transition as `ExoInterior:` lines in `LogExoRender`. |

Interior state is also logged once in the 3-second render-state diagnostic (`ExoWorldEnvironment: render state:
interior occlusion: ...`) and exposed through `AExoWorldEnvironment::GetInteriorSkyFactor()`,
`GetInteriorSkyVisibility01()`, `IsInteriorOccluded()`.

Tuning guidance:
- Interiors still feel too bright → lower `Exo.Light.InteriorMinSky` (0.08 → 0.04) and/or `Exo.Light.InteriorExposureCapEV`
  (13.2 → 12.5). Check with `Exo.Light.InteriorDebug 1` that the probe reports visibility near 0 inside.
- Interiors too dark / can't see anything → raise `InteriorMinSky` (0.12–0.15) or the cap (14.0). At night everything is
  already near-black by design (Stage 5.6 night EV band).
- Popping when crossing a doorway → raise `InteriorSmoothSeconds` (0.5–0.6) or lower `InteriorMinSky` impact via the
  curve edges (constant 0.05 / 0.65 in `ExoInteriorProbe.cpp`).
- Probe too short for a thick rock ceiling / tall structure → raise `Exo.Light.InteriorRayLengthCm`.
- A/B on/off: `Exo.Light.InteriorOcclusion 0` (fades back to factor 1 within ~1 s, exact previous behaviour).

## 4. Interaction with Stage 5.6 look and Stage 5.7 performance

- **Outdoor frames**: visibility = 1 → `ComputeSkyFactor` returns exactly `1.0f`; the sky-light intensity stays
  `Look.SkyLightIntensity`; `ComputeExposureMaxEV(..., factor 1)` returns `BaseMaxEV`; the quantised factor never changes
  from its initial 1.0, so **no render-state writes happen at all** while outdoors. Noon luma, sunrise/sunset colours,
  night darkness, clouds, fog, `ExoSkyQA` modes and the time-of-day tests are unaffected.
- **Sky capture cadence**: `UpdateSkyLightMotion` still compares base `TimeLook` values; the interior factor never
  re-arms the sky capture (the captured sky did not change, only how much of it is applied locally).
- **Stage 5.7 quantised caches**: `ApplyInteriorVisuals` reuses `LastPushedSkyLightIntensity` with the same 0.0015
  threshold; PP settings are only written when the 0.005 factor bucket changes (≤ 200 pushes for a full 1 → 0.08
  transition, typically ~15–25 in the ~0.4 s fade → ~5 pushes/s at 10 Hz probe rate during a transition, zero at rest).
- **CPU cost** (game thread, local player only, 10 Hz):
  - 13 rays; terrain march ≤ ~10–20 trilinear SDF samples per ray in open air (25 cm steps only when hugging a surface;
    worst case 26 m / 25 cm = 104 → ≤ 1352 samples ≈ ~0.04–0.1 ms), each sample = chunk map lookup + one trilinear
    interpolation of an already-resident chunk (no generation, no locks).
  - Structures: one pass over `GetStructures()` per probe (bounds = O(occupied cells)), then per ray 2 quaternion
    un-rotations + a slab clip per nearby structure; cell DDA only for structures the ray intersects (≤ ~100 cells
    for a 26 m ray on the 25 cm grid, typically < 10).
  - Total ≈ **0.05–0.15 ms once every 100 ms** (≈ 0.001–0.002 ms amortised per frame at 60 fps); all other frames only
    do one subtract + one `exp` for smoothing.

## 5. Files / key symbols

| File | Symbols |
|---|---|
| `Source/ExoWorld/Rendering/ExoInteriorProbe.h` | `ExoInterior::FProbeRay`, `NumProbeRays`, `BuildProbeRays`, `ComputeVisibility01`, `ComputeSkyFactor`, `ComputeEnclosure01`, `ComputeExposureMaxEV`, `SmoothFactor`, `QuantizeFactor`, `IsSkyTransparentBlock`, `ClipRaySlabLocal`, `WalkCellsRay`, `ComputeStructureLocalBounds`, `ProbeStructureOccludedWithBounds`, `ProbeStructureOccluded`, `ProbeSkyVisibility`, `SelfTests`. |
| `Source/ExoWorld/Rendering/ExoInteriorProbe.cpp` | implementations + `ExoInterior::SelfTests` (11 checks). |
| `Source/ExoWorld/Rendering/ExoWorldEnvironment.cpp` | `CVarExoLightInterior*` cvars; `Tick` → `UpdateInteriorLighting`; `ApplyInteriorVisuals`; effective sky light in `ApplyBaselineLook` / `ApplyUnderwaterVisuals`; exposure max EV cap in `ApplyBaselineLook` / `ApplyUnderwaterVisuals` / `ApplyInteriorVisuals`; interior line in `LogRenderState`. |
| `Source/ExoWorld/Rendering/ExoWorldEnvironment.h` | `GetInteriorSkyFactor`, `GetInteriorSkyVisibility01`, `IsInteriorOccluded`, `UpdateInteriorLighting`, `ApplyInteriorVisuals`, interior state fields (`InteriorSkyFactor`, `InteriorSmoothFactor`, `InteriorTargetFactor`, `InteriorSkyVisibility`, `InteriorProbeTimer`, `InteriorDebugLastState`). |

## 6. Self-tests — wiring for the integrator

`#include "Rendering/ExoInteriorProbe.h"` and call:

```cpp
ExoInterior::SelfTests(Pass, Fail);   // EXOWORLD_API void ExoInterior::SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
```

Same convention as `ExoSky::SelfTests(P55, F55)` in `ExoSelfTestCommandlet.cpp`: each check adds a label prefixed
`Interior:` to `OutPass` (or `OutFail`). 11 checks:

1. Probe ray fan: 13 unit-length upward rays, cosine weights (= sin elevation, sum 7.845), balanced lateral components.
2. Open sky: visibility 1 → sky factor exactly 1.0 (outdoor untouched).
3. Fully enclosed: visibility 0 → sky factor == MinSky (0.08).
4. Partial occlusion: zenith-only blocker leaves factor 1.0 (no dim under small eaves); zenith ray outweighs a low-ring
   ray in the weighted visibility; veranda roof (upper ring blocked) ≈ 0.72; side-open room ≈ 0.25 (darker than veranda);
   monotonic sweep 0 → 1.
5. Smoothing: 1.0 → 0.08 at 60 fps, τ 0.35 s: first step matches `1 − exp(−dt/τ)`, monotonic, no overshoot, converges
   (< 0.001 after 10 s), max per-frame step < 0.05; upward direction never exceeds 1.0; dt = 0 is a no-op; a 10 s hitch
   is clamped to a 0.25 s step (never jumps to the target in one frame).
6. Quantisation 0.005: bucket rounding, clamping, idempotent sweep, 0 and 1 exact (near-open sky ≥ 0.9975 snaps to
   bit-exact 1.0), sub-bucket change gives an identical value.
7. Enclosure + exposure cap: `ComputeEnclosure01` 0 at factor 1, 1 at factor ≤ MinSky, 0.5 at factor 0.54 (MinSky 0.08);
   day 15.5 → 13.2 EV when fully enclosed, 14.35 EV at half enclosure, night band 10.2 unchanged, cap 0 = disabled,
   never below MinEV + 0.5.
8. Synthetic 3×3 Big-grid roof slab: local bounds, upward DDA hit at t = 50 cm, side hit t = 100, diagonal hit
   t = 70.71, far hit t = 700, inside hit t = 0; downward / horizontal under the slab / too-short / from above = clear.
9. Rotated structure (yaw 90°, origin (1000,0,0)): hit from the correct world side, mirrored side clear; small-grid
   (25 cm cells) thin floor hit at t = 100 cm.
10. Glass block (`glass_block`) lets the ray through, `stone_block` occludes, stale occupancy entry (invalid block
    index) ignored; `IsSkyTransparentBlock` on glass / Glass_Pane_Half / stone / wood / None.
11. Ray-slab clip: hit, origin inside, miss, parallel outside, distance too short.

## 7. Verification status

- **Editor build**: `ExoWorldEditor Win64 Development` — **Succeeded** (new files compile clean; only pre-existing
  warnings from `Character/ExoCharacterVisuals.cpp`; two intermediate failures were transient in-flight edits of other
  agents in `Construction/*` and `Rendering/ExoCineLook.cpp`, resolved on retry).
- **`ExoInterior::SelfTests` executed headlessly**: verified through a temporary standalone commandlet
  (`-run=ExoInteriorSelfCheck`, rendering to the same `ExoInterior::SelfTests` function; the temporary
  `Rendering/ExoInteriorSelfCheck.h/.cpp` was deleted again and the final binary rebuilt without it — it is **not**
  part of the tree). Result: **11 passed, 0 failed** (first run caught two mistakes in the test assertions themselves —
  a reversed comparison and an un-clamped smoothing case — which were fixed in `SmoothFactor`/`ComputeExposureMaxEV`
  and in the checks before the final 11/11 run).
- **Headless `ExoSelfTest`** (new suite not yet wired, `Tests/ExoSelfTestCommandlet.cpp` is integrator-owned): a run
  against a build of the shared tree showed `627 checks, 3 failures`, all 3 in other agents' in-flight Stage 5.8
  glass/industry suites (Stage 5 blocks glass defs, Stage 5 industry recipe table, Stage 5.2/5.8 recipe API) — **0
  failures in the sky/time/lighting/environment checks**; none of them touches the interior-lighting code (which is
  runtime-only and not exercised by the pure suites). Once the integrator adds `ExoInterior::SelfTests(P55, F55)` the
  check count grows by 11 with 0 new failures expected.
- **Not verified at runtime (no windowed game/editor launched by this agent — user may be playing, only headless
  commands were used)**:
  - actual pixel brightness inside a player-built closed room, a dug cave, under a veranda roof, and at a cave mouth
    at noon / sunset / night (expected: closed room & deep cave dark with ~8 % ambient and capped exposure, window /
    door sun shaft still lit by VSM sun, outside unchanged);
  - smoothness of entering/leaving a cave while walking (expected ~0.4–1 s fade, no pop);
  - residual Lumen GI / radiance-cache leak inside interiors with `InteriorMinSky 0.08` (if a measurable glow remains in
    game, lower `InteriorMinSky` toward 0.04–0.05; the skylight + Lumen indirect are the only ambient sources scaled);
  - probe cost in a large base (estimate 0.05–0.15 ms per probe at 10 Hz; `stat unit` / `Exo.Light.InteriorDebug 1`).
- Suggested in-game QA once the integrator wires/runs the game: check `Saved/Logs/ExoWorld.log` for `ExoInterior: entering
  shade/enclosure ... skylight scaled to 0.08` while inside a closed room / cave and `ExoInterior: open sky visible again
  - skylight restored to 0.38` outside; screenshot the same vantage with `Exo.Light.InteriorOcclusion 0` vs `1`.
