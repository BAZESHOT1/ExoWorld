# Stage 5.8 — PHYSICS: realistic falling / tumbling blocks and buoyancy (Agent PHYS-DYN)

Status: implemented, Editor build Succeeded, headless `ExoSelfTest`: **682 checks, 0 failures**
(ExoDyn dynamics block: 19 checks = 8 legacy Stage 5.4 + 11 new Stage 5.8; the rest of the total is owned by other
Stage 5.8 agents and grew from the 626 baseline while this work was in flight).

User complaint (RU): «физика падения блоков и структур, а так же физика плавучести блоков и структур все еще достаточно
топорная — улучши её. Блоки почему то не могут вращаться при падении и замерют над землей, нужно чтобы они вели себя прям
очень реалистично».

---

## 1. Root causes found in the old implementation

| Symptom | Cause in the old code (`ExoDyn::StepDynamicPhysics`, `TickDynamics`) |
|---|---|
| Blocks never rotate while falling | Angular velocity started at 0, the only torque source was buoyancy (ad-hoc metacentric spring); no gravity torque in flight, no contact torque at all. |
| Structure "freezes" on the first touch | `bTouched` became true as soon as the lowest world-AABB face was within 12 cm of the terrain; `TickDynamics` converted the structure to grounded/static on that very tick → no bounce, no tumbling, no settling. |
| Hovering above the ground / on slopes | Terrain collision lifted the whole structure until the lowest AABB face cleared `max(terrain)` over 5 samples of that face → on any slope (or on an edge) the body was raised to the highest point. |
| Rotation killed on impact | `AngVelDeg *= 0.25f` on contact and a hard `MaxTiltDeg = 30°` clamp in air (full 360° tumbling impossible). |
| No tipping / sliding of grounded structures | A static structure stayed static as long as any corner was within 12 cm of the terrain, regardless of where the CoM was or how steep the slope was. |
| Simplified buoyancy | Submerged fraction from the world-AABB height at the block centre (`(surfaceZ - zmin)/height`), wrong for rotated blocks; CoB at the block centre instead of the submerged centroid; flat water surface only; righting moment from a `MetacentricStiffness * tilt` spring instead of real hydrostatics. |
| Spin/bob behaviour | Constant `MaxAngularVelocityDegS = 75°/s`, coarse 2 × Dt/2 substeps (`Dt = 0.1 s` at 10 Hz → 0.05 s steps). |

## 2. New model

All physics logic lives in `ExoDyn` (`Source/ExoWorld/Construction/ExoBaseSummary.cpp`, lines ≈853–3190;
declarations in `ExoBaseSummary.h`). Deterministic, no allocations inside the inner loops beyond small inline arrays.

### 2.1 Rigid body + inertia tensor
* `ExoDyn::RecomputeMassProperties` now also builds the body-space 3×3 inertia tensor about the CoM:
  * per physical block: box inertia `m/12·(sy²+sz², sx²+sz², sx²+sy²)` in local axes (cm→m);
  * parallel-axis term `m·((r·r)·E − r rᵀ)` for the block centre offset from the CoM;
  * inventory mass is counted at its storage block centre (`m_block = Def.MassKg + Σ item mass`, same CoM as before);
  * degenerate/thin shapes: every diagonal is floored at 2 % of the largest one before inversion.
  * Stored in `FExoStructure::InertiaBodyKgM2` / `InverseInertiaBodyKgM2` (transient, never serialized) with
    `bInertiaValid`; `StepDynamicPhysics` recomputes them when the cache is invalid (first call after JSON import/load),
    `TickDynamics` keeps refreshing every 0.5 s and on dirty. World tensors are rebuilt every substep:
    `I_w = R·I_body·Rᵀ`, `Iinv_w = R·Iinv_body·Rᵀ`.
* Semantics unchanged: `LinearVelocity` (cm/s, world), `AngularVelocity` (deg/s, world, vector), `OriginCm`, `Rotation`,
  `MakeMotionSyncEvent` (`FloatD = |AngularVelocity|`), `ApplyMotionSyncEvent`, JSON export/import (new fields are transient
  and do not appear in JSON — re-export stays byte-identical).

### 2.2 Free flight and integration
* Gravity at the CoM: `a = (0, 0, −981 cm/s²)` (implemented in SI: m/s², N, kg·m²).
* **No air tilt clamp** — a structure can tumble through full 360°. Angular damping in air 0.15 /s, linear 0.05 /s.
* Gyroscopic term `−ω × (I_w ω)` (explicit, skipped when submerged > 50 %, change limited to 5 % of |ω| per substep).
* `StepDynamicPhysics` internally splits `Dt` into adaptive substeps:
  `Num = clamp(ceil(Dt / 0.01), 1, 10)`, `h = min(Dt / Num, 0.0125 s)` (at the 10 Hz sim tick: 10 × 0.01 s).
* Quaternion integration about the CoM: `dq = quat(ω_rad, |ω|·h)`, `Rotation = (dq·R).Normalized()`,
  `Origin = CoM − R·CoMLocal` (the CoM itself translates by `v·h`).
* Speed clamps raised: `MaxAngularVelocityDegS = 540 °/s`, `MaxLinearSpeedCmS = 6000 cm/s`; NaN guards at every entry/exit.

### 2.3 Terrain / solid contact solver (the core fix)
* **Contact manifold**: every physical block (Progress > 0) is an ORIENTED box (local cell centre + cell box size, transformed
  by `S.Rotation`/`OriginCm` — no world AABB, no `BlockWorldBounds`). 26 sample points per block: 8 corners, 6 face centres,
  12 edge midpoints. Sample surface height = terrain heightfield (`TerrainHeightAt`) and, when provided, other structures'
  cached top faces (`SolidTopAt`). Contact when penetration `d = surfaceZ − p.z > 0`.
* **Terrain normal**: `n = normalize(−dH/dx, −dH/dy, 1)` from ±20 cm central finite differences (one-sided fallback if a
  neighbour sample fails, `(0,0,1)` if none). Solid top faces use `(0,0,1)`.
* **Sequential-impulse velocity solve (PGS)**, 12 iterations, alternating forward/backward sweeps (order independent):
  * `v_p = v + ω × r` (r = contact − CoM, m);
  * normal: `k_n = 1/m + n·((Iinv_w (r×n)) × r)`, `Δj_n = −(v_n − v_target)/k_n`, accumulated `j_n` clamped ≥ 0;
    `v_target = −e·v_n0` when the pre-solve approach speed exceeds `RestitutionVelocityThresholdCmS = 60 cm/s`, else 0
    (`TerrainRestitution = 0.1`) → no micro-bouncing at rest;
  * Coulomb friction: accumulated tangent impulse `J_t` (3D, perpendicular to n), `ΔJ_t = −v_t/k_t`, clamped to the cone
    `|J_t| ≤ μ·j_n` (`TerrainFrictionMu = 0.7`);
  * impulses applied to `v` and `ω` with `Iinv_w`.
* **Position projection** (separate from velocity, adds no energy): after integration, 4 nonlinear Gauss-Seidel passes over
  the penetrating samples: `λ = β·min(d − slop, 2 cm)/k_n` (β = 0.7, slop = 0.35 cm), applied as a pseudo-impulse to the
  pose: CoM translated by `λ·invMass·n`, rotation by `Iinv_w·(r × λn)` (rotation step additionally bounded so the contact
  point moves at most half of the excess → cannot overshoot or launch the body). Result: bodies rest with their lowest
  support points `slop` (0.35 cm) into the terrain — no hover, no sink, no jitter, deep high-speed impacts resolved over
  a few substeps.
* **Resting rule**: touching solid ground (`d > 0` at the sub-step start) AND `|v| < 4 cm/s` AND `|ω| < 6 °/s`
  continuously for `RestHoldTimeSec = 0.25 s` (transient `FExoStructure::DynamicsRestTimeSec`) → velocities zeroed and the
  step returns `true` ("resting"). Sliding / tumbling / bouncing bodies keep returning `false`. While in contact a small
  ground damping is applied (`GroundLinearDamping = 0.4 /s`, `GroundAngularDamping = 1.5 /s`) as creeping + rolling resistance.

### 2.4 Static stability (grounded structures wake when physically unsupportable)
* `IsStructureGrounded` now uses the 8 **oriented corners** of every physical block: min clearance `p.z − H(p.x, p.y) ≤ ToleranceCm`
  (12 cm). Unknown terrain → grounded (same as before); frame-only → grounded. Legacy test 2 (z = 0 grounded, z = 10
  grounded, z = 15 dynamic, unknown terrain grounded, frame-only grounded) passes unchanged; the "max terrain over the
  footprint" hover is gone.
* New `IsStructureStaticallyStable(S, TerrainHeightAt, ContactToleranceCm, bOutTerrainKnown, FrictionMu = 0.7)`:
  1. contact set = block corners with clearance ≤ `SupportContactToleranceCm` (4 cm);
  2. convex hull (Andrew monotone chain, CCW) of those points in XY; requires ≥ 3 non-collinear points and area ≥ 4 cm²
     (hovering or point/edge-balanced → unstable);
  3. hull is shrunk inward by `min(3 cm, 10 % of the vertex distance to the hull centroid)`; the horizontal projection of
     the world CoM must be inside it;
  4. terrain slope at the CoM `atan(|∇H|)` must not exceed `atan(FrictionMu) + 0.5°`.
  Unknown terrain → stable (`bOutTerrainKnown = false`); frame-only → stable.
* `TickDynamics` classification (static structures only, at the existing cadence: dirty or 2 Hz):
  `bNowGrounded = IsStructureGrounded && IsStructureStaticallyStable`; if false → wake: `bDynamic = true, bGrounded = false`,
  zero velocities, `DynamicsRestTimeSec = 0`, log `Con: structure %d became DYNAMIC (mass …, buoyancy …, grounded=…, stable=…)`,
  `BroadcastStructureSync`. The solver then tips / slides the structure with no scripted velocity.
  **A dynamic structure is never converted back to grounded by the classification** (that was the freeze-on-first-touch bug);
  only the solver's resting result (`StepDynamicPhysics` returns true) + `IsStructureGrounded && bTerrainKnown && IsStructureStaticallyStable`
  grounds it (existing landed log / `ClearBuoyancy` / `NotifyWaterConstructionChanged` / `BroadcastStructureSync` / sync cache reset).
* Consequence: a static block resting 5 cm above the terrain (within the old 12 cm tolerance) is now woken and falls 5 cm
  onto the terrain instead of hovering.

### 2.5 Buoyancy overhaul (exact clipping)
* **Water plane**: `FitWaterPlane` samples `WaterSurfaceAt` at 5 points (structure bounds centre ±400 cm in X/Y) and fits
  `z = a + b·x + c·y` by centred least squares (≥ 3 valid samples, degenerate → flat average); gradient clamped to
  ±`MaxWaterPlaneSlope` (0.6 ≈ 31°). In `TickDynamics` the existing 8-sample ring 2.5 m outside the structure is now fitted
  with the same plane (≥ 3 valid samples, else flat average, gradient clamped) and the callback returns `a + b·x + c·y`, so
  the exact same signature carries a sloped free surface.
* **Convex clipping**: `ClipBoxByPlane` clips each block OBB against `N·p ≤ D` (the submerged half-space):
  every box face polygon is clipped with Sutherland–Hodgman, the cut cap polygon is rebuilt from on-plane vertices + strict
  edge/plane crossings sorted around their centroid, and volume + centroid are summed from tetrahedra rooted at the average
  clipped vertex (inside the convex solid → winding independent). Full submersion hits an exact fast path.
  `V_sub_block = Def.BuoyancyVolumeCm3 × (clipped volume / bbox volume)` (keeps porous/effective def volumes for walls and
  frames), `CoB_local` = volume-weighted clipped centroid in structure-local cm.
  Fills `SubmergedVolumeCm3`, `SubmergedFraction`, `WaterplaneAreaCm2`, `BuoyancyForceN = ρ g V_sub`, `GravityForceN`,
  `NetForceN`.
* **Forces**: buoyancy `F = (0, 0, +ρ g V_sub)` along world up at the CoB, gravity at the CoM →
  torque `τ = (CoB_world − CoM_world) × F` gives the true righting/heeling moment for any shape and orientation.
  The ad-hoc `MetacentricStiffness` spring is REMOVED. The hard `MaxTiltDeg` clamp is REMOVED from the integrator as well
  (the constant stays in the header for API/test compatibility); test 6 passes because exact buoyancy never tilts the
  platform beyond its initial 20° (`MaxTilt ≈ 20° ≤ 30.5°`).
* **Added mass**: `m_eff = m + 0.5·ρ·V_sub` for the linear (heave/drag) response.
* **Drag** (relative to still water):
  * linear: `F_lin = −c_lin·v`, `c_lin = WaterHeaveDamping·ρ·A_wp·sqrt(g·L)`, `A_wp` = effective waterplane area =
    `Σ BuoyancyVolume / vertical extent` over the blocks cut by the surface (`Frac < 1`), `L = V_full^(1/3)`,
    `WaterHeaveDamping = 0.6`. Only bodies piercing the surface get it; a fully submerged body has `A_wp = 0` and feels
    quadratic drag only (stone cube sinks at its real ≈1.3 m/s terminal speed instead of crawling under an artificial
    mass-proportional damping — the first tuning attempt with a constant 7 /s rate made the stone take > 60 s to reach the bed).
  * quadratic: `F_quad = −0.5·ρ·Cd·A_ref·|v|·v`, `Cd = 1.1`, `A_ref = max(V_sub, 0.02·V_full)^(2/3)`.
  * rotational: `ω *= exp(−(lerp(AirAngularDamping, WaterAngularDamping, SubFrac) + WaterQuadraticAngularDrag·SubFrac·|ω|)·h)`,
    `WaterAngularDamping = 4 /s`, `WaterQuadraticAngularDrag = 0.8 /s per rad/s` (rate form = the suggested
    `τ = −(c1·SubFrac·ω + c2·SubFrac·|ω|·ω)` with c1, c2 proportional to the world inertia → size invariant).
* **Sleep** (unchanged rule): `bAnyWater && SubFrac > 0.02 && |v| < 1 cm/s && |ω| < 0.4 °/s && |NetForceN| < 3 N` → zero
  velocities, no integration, returns `false` (not "resting on terrain"). Tuned damping (ζ ≈ 0.58 heave for the wood cube)
  reaches it within ~2–4 s of simulation.

### 2.6 Structure-vs-structure landing (optional item 7 — implemented)
* New `StepDynamicPhysics(..., SolidTopAt = no-op)` optional 5th parameter
  (`TFunctionRef<bool(float XCm, float YCm, float MaxZCm, float& OutTopZCm)>`); existing 4-argument calls/tests compile unchanged.
* `AppendStructureTopFaces` caches the world pose of other structures' physical blocks; `QuerySolidTopAt` returns the
  highest block top face (`local +Z` face, tested in the block's XY frame, `|Az.Z| ≥ 0.2`) under `(x,y)` with
  `topZ ≤ MaxZ` and depth ≤ `SolidTopSearchDepthCm = 600 cm`; contact capture margin above the sample point
  `SolidTopCaptureAboveCm = 25 cm`. Such contacts use normal `(0,0,1)` and go through the same PGS solver and position
  projection.
* `TickDynamics` builds the cache once per tick per dynamic structure from other structures whose world bounds intersect
  the falling structure's bounds expanded by (1200, 1200, 2500) cm.
* A structure that comes to rest on a roof stays `bDynamic` but motionless (solver resting → zero velocities; terrain
  grounding is not reached so it is not converted to static); if the support disappears it falls again.
* Limitation: only top (+Z) faces are landing surfaces — no side-face / wall collision and no block-vs-block collision inside
  the same structure (it is one rigid body). Very deep high-speed overlap is resolved over a few substeps (bounded
  position correction).

## 3. Tunables (all `constexpr` in `ExoBaseSummary.h` → `namespace ExoDyn`)

| Constant | Value | Meaning |
|---|---|---|
| `TargetSubstepDt` / `MaxSubstepDt` / `MaxSubstepsPerCall` | 0.01 / 0.0125 s / 10 | adaptive substeps inside `StepDynamicPhysics` |
| `ContactVelocityIterations` | 12 | PGS sweeps per substep |
| `TerrainFrictionMu` / `TerrainRestitution` | 0.7 / 0.1 | Coulomb μ, restitution e |
| `RestitutionVelocityThresholdCmS` | 60 | no restitution below this approach speed |
| `ContactSlopCm` / `PositionCorrectionBeta` / `PositionCorrectionPasses` / `MaxPositionCorrectionPerPassCm` | 0.35 cm / 0.7 / 4 / 2 cm | position projection |
| `GroundLinearDamping` / `GroundAngularDamping` | 0.4 /s, 1.5 /s | contact creeping + rolling resistance |
| `RestLinearSpeedCmS` / `RestAngularSpeedDegS` / `RestHoldTimeSec` | 4 cm/s / 6 °/s / 0.25 s | resting rule |
| `SupportContactToleranceCm` / `SupportPolygonShrinkCm` / `SupportSlopeMarginDeg` | 4 cm / 3 cm / 0.5° | static stability |
| `MaxAngularVelocityDegS` / `MaxLinearSpeedCmS` | 540 °/s / 6000 cm/s | speed clamps (was 75 / 3000) |
| `MaxTiltDeg` | 30° | legacy constant only, clamp removed |
| `AirLinearDamping` / `AirAngularDamping` | 0.05 /s / 0.15 /s | air damping (was 0.15 / 0.8) |
| `WaterHeaveDamping` | 0.6 | waterplane linear drag coefficient (replaces `WaterLinearDamping = 1.2 /s`) |
| `WaterDragCoefficient` | 1.1 | quadratic form drag |
| `WaterAngularDamping` / `WaterQuadraticAngularDrag` | 4 /s / 0.8 | water rotational drag |
| `AddedMassCoefficient` | 0.5 | added mass m + 0.5 ρ V_sub |
| `WaterPlaneSampleRadiusCm` / `MaxWaterPlaneSlope` | 400 cm / 0.6 | water plane fit |
| `SleepLinearSpeedCmS` / `SleepAngularSpeedDegS` / `SleepNetForceN` | 1 / 0.4 / 3 | floating equilibrium sleep |
| `SolidTopCaptureAboveCm` / `SolidTopSearchDepthCm` | 25 cm / 600 cm | structure-vs-structure landing query |

Removed: `MetacentricStiffness`, `WaterLinearDamping` (rate-based).
Transient fields appended to `FExoStructure` (`ExoConstructionTypes.h`, next to `LinearVelocity`/`AngularVelocity`, not serialized):
`FMatrix InertiaBodyKgM2`, `FMatrix InverseInertiaBodyKgM2`, `bool bInertiaValid`, `float DynamicsRestTimeSec`,
`float WaterplaneAreaCm2`.

## 4. Files / lines changed

| File | What |
|---|---|
| `Source/ExoWorld/Construction/ExoBaseSummary.h` | `ExoDyn` block rewritten (lines 93–255): tunables, `FSolidTopFace`, `IsStructureStaticallyStable`, `AppendStructureTopFaces`, `QuerySolidTopAt`, optional `SolidTopAt` on `StepDynamicPhysics`, updated docs. `ExoBase` section untouched. |
| `Source/ExoWorld/Construction/ExoBaseSummary.cpp` | `namespace ExoDyn` replaced (lines 853–3190): `DynDetail` helpers (3×3 tensor math, `ClipBoxByPlane`, `FitWaterPlane`, `BuildContacts`, `SolveVelocityContacts`, `CorrectPenetration`, `Substep`), `RecomputeMassProperties` (+inertia), `IsStructureGrounded` (oriented corners), new `IsStructureStaticallyStable`, `ComputeBuoyancy` (clipping), `ClearBuoyancy` (+waterplane area), `AppendStructureTopFaces`/`QuerySolidTopAt`, new `StepDynamicPhysics`, `SelfTests` (8 legacy + 11 new checks). `MakeMotionSyncEvent`, `ApplyMotionSyncEvent`, `ComputeSeatEyeWorld`, `ComputeSeatStandWorld` unchanged; `ExoBase` sections untouched. |
| `Source/ExoWorld/Construction/ExoConstructionTypes.h` | 5 transient dynamics fields in `FExoStructure` (lines ≈276–282). Enums/blocks untouched. |
| `Source/ExoWorld/Construction/ExoConstructionSubsystem.cpp` | `TickDynamics` only (lines ≈2858–3040): classification/wake logic, water-ring plane fit, solid-top cache, single adaptive `StepDynamicPhysics` call, resting + grounded/stable check before grounding. Vehicles path, sync emission, water notify, seated riders untouched. |
| `Docs/STAGE_5_8_PHYSICS.md` | this document |

`Construction/ExoStructureActor.cpp` was **not** modified (another agent owns glass rendering there) — see §6.

## 5. Tests

Legacy ExoDyn tests 1–8 all still pass. One expectation was corrected because the semantics truly improved:
* **Old test 3** (centre of buoyancy of a half-submerged block): the wood block at cell (1,0,2) spans z = 200…300 and the
  surface is at z = 250, so the true submerged centroid is z = 225. The old test expected z = 250 because the old code
  weighted the whole block centre. Updated `V1 * 250.0 → V1 * 225.0` (label unchanged); fractions/forces unchanged.
* Old tests 4, 5, 6, 7, 8 unchanged (test 4: 18 % draft, sleeps, no drift; test 5: stone reaches the bed in < 20 s;
  test 6: platform rights itself from 20°, MaxTilt ≈ 20° ≤ 30.5°, |ω| ≤ clamp; test 7: airborne cube lands at z ≈ 0,
  free fall ~g, sync/JSON unchanged; test 8: seat helpers).

New checks inside `ExoDyn::SelfTests` (11 Checks, all deterministic, each simulation ≤ 800 calls × 1–4 blocks):

| # | Check | What it proves |
|---|---|---|
| 9 | Inertia tensor | 1 m wood cube I = m/6 = 30 kg·m² per axis; 2-block row I = (60, 150, 150) (box + parallel axis); `I·Iinv = Identity` (all 9 entries); L-shape off-diagonal `Ixz = −90`, symmetric. |
| 10 | Free tumbling in air | 2-block structure tilted 20°, ω = 140 °/s about Y, 1 s free fall: tilt passes 90° (max 149.9°), ω_y ≈ 120.5 °/s (no tilt clamp, air damping only), CoM falls ≈ 488 cm (0.5 g t²), no NaN, not "touched". |
| 11 | Tilted cube landing | 30°-tilted wood cube dropped from 150 cm onto flat terrain: impacts on a corner, tumbles, lands flush on a face: lowest corner z = 0 ± 2 cm, vertical extent 100 ± 2 cm, resting velocities, grounded + statically stable. |
| 12 | 20° slope (μ = 0.7, friction angle 35°) | Dropped cube tumbles/lands flush on a face aligned with the slope (tilt = 20° mod 90° ± 6°), 4 bottom corners within 3 cm of the surface (no hover), rests, grounded + stable. |
| 13 | 50° slope (above friction angle) | Box slides downhill > 30 cm in 2 s and is never reported resting; static stability honours the friction angle (flush block on a 40° slope: unstable μ = 0.7, stable μ = 1.0; on 50°: unstable even μ = 1.5 because the CoM projects outside the base). |
| 14 | Overhang / stability | 3-block tower stable; 5 cm hovering tower not statically stable; unknown terrain stays static; L-shape with overhanging arm (CoM outside base support polygon) unstable, tips from rest (rotation ≈ 18.5°, CoM drops 125 → 86.7 cm onto its arm corner as a prop) and settles grounded + stable. |
| 15 | Exact clipping | 45°-rotated cube, water plane through its centre: `V_sub = 50.0 %`, CoB local (66.67, 50, 33.33) (triangle prism). Same cube lifted so only a 35.355 cm apex wedge is submerged: `V_sub = 12.5 %`, CoB local (83.33, 50, 16.67). Both match the analytical prism values. |
| 16 | Rotated floating cube | 45°-rotated wood cube dropped into deep water floats at `frac = mass/(ρV) = 0.18 ± 0.012`, `V_sub` within 3 % of 180 000 cm³, |NetForce| small, sleeps without drift (stays in the corner-down stable pose, which for density 0.18 has the larger metacentric height). |
| 17 | Draft ∝ mass | Container (85 kg) floats at 8.5 % draft; same container with 60 iron ore (193 kg) at 19.3 %; both match `mass/(ρV) ± 0.012` and sink `frac × 100 cm` (± 4 cm). |
| 18 | Sloped water plane | Surface `z = 0.02·x` (1.15°): floating cube heels toward the plane (`up.x ≈ −0.13`, `+X` end floats higher; measured −7.6°, linear estimate −10°), keeps 18 % ± 2 % displaced volume, sleeps. |
| 19 | Structure-vs-structure landing | Cube dropped from 280 cm onto a static 2×2 stone platform (top at z = 100) comes to rest on the platform top (z = 100 ± 1.5, XY drift < 4 cm); without the `SolidTopAt` query the same cube falls through to the terrain (z ≈ 0); the platform stays grounded + stable. |

White-box values quoted above (149.9°, 120.5 °/s, 488 cm, 18.5°, 125 → 86.7 cm, −0.13) were read from diagnostic runs;
the assertions use the stated tolerances.

## 6. Verified headlessly vs unverified at runtime

Verified headlessly (ExoSelfTest, deterministic): everything in §5, plus compile/link of the subsystem integration.

Not verified at runtime (no windowed game was launched, per constraints):
* Visual feel in the live game (tumble speed, bounce heights, how the 10 Hz sim + actor interpolation looks).
* `AExoStructureActor::SetMotionTarget` / `Tick` rotation interpolation — inspected read-only: `SetMotionTarget` stores
  origin + normalized rotation, snaps when far (> 200 cm), otherwise `Tick` slerps rotation (`FQuat::Slerp(CurrentRot,
  MotionTargetRotation, 1 − exp(−12·Dt))`) and lerps location, finishing when within tolerances. `TickDynamics` already calls
  it with the simulated `Rotation` every tick and `ApplyMotionSyncEvent` restores the client rotation, so rotated/tumbled
  structures should display correctly. **No follow-up strictly required**; two minor observations for the owner of that file:
  (1) `MotionAngularSpeedDegS` is stored but not used by the interpolation (timing is the fixed 12 /s exponential);
  (2) `CachedWorldBounds` is only shifted by translation, not recomputed for rotated bounds (actor bounds are not used by
  the server physics, so this is cosmetic). Motion-sync `FloatD` still carries only the angular speed magnitude.
* Water ring sampling in the real water subsystem: `WaterAtForStructure` fits a plane through the 8 samples 2.5 m outside
  the structure; if some of those columns are dry/land and `GetColumnSurface` returns terrain-like heights there, the fitted
  gradient is clamped to ±0.6 but may still bias a structure floating next to a shore. Not exercised headlessly (the tests
  use analytic callbacks that match the callback contract).
* Structure-vs-structure landing in the live world: cache proximity margins (1200 cm XY / 2500 cm Z around the falling
  structure's bounds), roofs only (top faces), static and dynamic structures both supply top faces. Structures resting on
  another structure stay dynamic-but-motionless (not converted to static) — intended, not visually verified.
* Performance in a busy world: static classification at 2 Hz now checks 8 oriented corners per block twice (grounded +
  stability) instead of 5 footprint samples; dynamic structures cost 26 terrain queries per block per substep (≈10 substeps
  per 0.1 s tick, gradient queries only for penetrating samples) plus up to 12 PGS sweeps over the contact list, and the
  solid-top cache scan over nearby structures once per tick. For typical 1–20 block structures this is well under a
  millisecond, but it was not profiled in a live session.

## 7. Known limitations / possible follow-ups

* No block-vs-block collision inside one structure (always one rigid body) and no side-face collision against other
  structures (top faces only).
* No global gyroscopic implicit integrator (explicit gyroscopic term limited to 5 % of |ω| per substep; skipped when
  submerged > 50 %).
* Water drag uses the effective waterplane area of blocks cut by the fitted plane; splash/spray particles are out of scope.
* Material-specific friction/restitution (wood vs stone vs glass) is not differentiated yet — single `TerrainFrictionMu`.
* `MaxTiltDeg` remains only as a compatibility constant.
