# Stage 5.8 — Vehicle drive rework: side mounting, realistic car / tank physics, track steering tuning (Agent VEH-TRACK)

RU / EN summary. Files: `Construction/ExoVehicleTypes.h`, `Construction/ExoVehiclePhysics.h/.cpp`,
`Construction/ExoGridMath.h/.cpp`, `Construction/ExoStructureActor.h/.cpp`, `Construction/ExoConstructionSubsystem.cpp`
(vehicle-only regions), `Construction/ExoConstructionPersistence.cpp` (additive vehicle fields), `Stage4/ExoBuildComponent.cpp`
(vehicle placement/ghost), `UI/SExoBasePanel.cpp` (vehicle tab helpers only).

## 1. Root causes found

| Symptom (user feedback) | Root cause in the Stage 5.6 code |
| --- | --- |
| Vehicles jerk / physics far from ideal | (a) 10 Hz tick with only 3 substeps of 33 ms and purely explicit spring/damper + friction; (b) raw digital inputs applied in one tick; (c) speed limiter cut the drive force hard; (d) **torque integration missing the N→kg·cm/s² factor 100**: `Omega += (Tau / I) * h` with Tau in N·cm and I in kg·cm², so every angular acceleration (yaw, pitch, roll) was 100× too weak; (e) client actor interpolation was an exponential lerp with a hard snap threshold, fed by 15 Hz sync, so target updates produced visible velocity steps; (f) chassis scrape zeroed Vz and halved Omega discontinuously. |
| Vehicles slide sideways although they should have grip | Lateral force was a pure velocity damper `clamp(-k·v_lat, ±(mu_lat·N − |F_drive|))` with no static-friction structure: at rest `v_lat = 0` → zero lateral force (creeps down any side slope), at full throttle the lateral budget went to (or below) zero, and there was no friction ellipse. |
| Tracks cannot be steered (A/D) | (a) **Sign inversion**: steer +1 (A / left) sped the LEFT track up and slowed the right one → the tank pivoted to the RIGHT; (b) track motor force used the wheel stall floor (1 m/s), and power request was scaled by the delivered power: with default 1.2 kW tracks the pivot torque gave only ~10°/s and any power shortfall (all-or-nothing power allocation) gave zero torque; (c) the pilot panel hid `SteerMode`/`MaxSteerDeg` for tracks and offered no track steering settings at all; (d) yaw acceleration was 100× too weak (above). |
| Wheels/tracks attach under the structure | `VehicleMountCell` placed the unit below the aimed block (top face flush with the aim block bottom). |

## 2. Side mounting (placement rule)

New grid helpers (`ExoGridMath.h/.cpp`):
* `VehicleSideMountCell(AimedBlockCell, AimedBlockSize, VehicleSizeCells, FaceAxis, FaceSign, OutCell)` — the unit is attached to a
  horizontal side face of the aimed structure block: `FaceAxis` 0 = ±X face, 1 = ±Y face, `FaceSign` ±1.
  * flush against the face plane: `OutCell.X = Aimed.X + AimedSize.X` (positive face) or `Aimed.X − VehSize.X` (negative face) (same for Y);
  * centred along the other horizontal axis on the aimed block face: `AimedMin + floor((AimedSize − VehSize) / 2)`;
  * top-aligned with the aimed block: `OutCell.Z = Aimed.Z + AimedSize.Z − VehSize.Z`. A 1-cell-high track sits at the aimed block Z
    level (flush with the hull bottom), a 3×3 / 5×5 wheel hangs 2 / 4 cells below the hull bottom (it then naturally protrudes below the hull).
  * yaw-independent (uses the unrotated base footprint, exactly like the old helper); works on Big and Small grids (e.g. small-grid
    3×3 wheel = 12×12×12 cells).
* `VehicleSideMountFromAim(StructureRotation, AimDirWorld, HitNormalWorld, AimedBlockCell, AimedBlockSize, VehicleSizeCells, OutCell, OutFaceAxis, OutFaceSign)`:
  1. mostly horizontal hit normal (`|nx| ≥ 0.5` or `|ny| ≥ 0.5`, structure-local): that face is used;
  2. top/bottom hit or zero normal: horizontal aim direction selects the axis, face = the side facing the player (`sign = −sign(aim)`);
  3. fully vertical aim: deterministic fallback +X face.
* `VehicleMountCell` (Stage 5.6 under-block helper) is kept unchanged for legacy tests/tools only; placement no longer uses it.

Client build (`ExoBuildComponent::RefreshPreview` vehicle branch): calls `VehicleSideMountFromAim` with `BlockPick.NormalCm` and the view
direction; `PreviewCell` = side cell, `PreviewCentreWorld` = cell box centre (ghost housing in `GhostMesh`, tire in `GhostMesh2`),
yaw = seat default yaw + user 90° steps as before; invalid if the footprint (`IsCellFree(MountCell, SizeBase)`) is occupied / not reachable
→ red ghost + hint «Колёса и гусеницы крепятся к боковой грани блока постройки» / "Wheels and tracks attach to a side face of a structure block"
(also when aiming at nothing: vehicle parts can never start a new structure). There are no world-coordinate bounds in the construction model;
the existing reach limit is the only extent check.

Server (`ExoConstructionSubsystem.cpp::HandlePlaceBlock`, vehicle branch): keeps the footprint-free check (now via the shared
`PlacementFootprint` of STRUCT-CONNECT) and replaces the old "occupied cell above the footprint + upright" rule with: upright
(local pitch/roll ≤ 1.5°, yaw multiple of 90°) **and** at least one footprint cell has an occupied horizontal neighbour (±X/±Y, same Z)
belonging to a non-vehicle block of the structure. Old saves with under-block vehicles are not re-validated: they load, keep their
cells, and drive/visualise as before (physics/wheel/track geometry is purely cell-based).

Physics: wheel contact is still the cell bottom (`CellMinLocal.Z + R − RH` neutral centre, contact = centre − R), track rollers still
contact at `CellMinLocal.Z − RH`; so side-mounted cells work without special cases. Because side-mounted tracks and 1×1 wheels at the hull
bottom level now sit level with the hull, the chassis-terrain scrape (`ResolveChassisTerrain`) allows the hull to sink up to 30 cm before
pushing up (`Pen = terrain − lowestFace − 30 cm`, gentler angular damping 0.85/0.95 instead of zeroing Vz / halving Ω). Without this the
scrape would hold the hull up and unload the suspension. For 1×1 wheels at hull-bottom level the hull sinks by the static suspension
sag (~10 cm); use `RideHeight` (+0.1..+0.2 blocks) to hang small wheels lower. 3×3 / 5×5 wheels and side tracks at a raised aim block
behave naturally (seen in tests: side 3×3 wheels lift the origin by ~+70 cm, side tracks settle with origin ≈ −115 cm).

## 3. Physics model (Stage 5.8)

`ExoVeh::StepVehiclePhysics(S, Dt, TerrainHeightAt, PreferredSeatBlockIndex)` — same signature and contract.

1. **Fixed internal substeps**: `NumSubsteps = clamp(ceil(Dt / (1/120 s)), 1, 48)` (12 substeps for the 10 Hz game tick), `SubstepsPerStep = 3`
   is kept as a legacy constant only. All forces/contacts/limits run per substep (semi-implicit Euler).
2. **Input smoothing** (`S.Vehicle.AppliedThrottle/Steer/Brake`, server-internal, not synced): throttle up 5/s, down 8/s; steer up 6/s,
   down 9/s; brake up 6/s, down 8/s. Raw `Throttle/Steer/Brake` stay the replicated/requested inputs; physics and power use the smoothed
   values (a 0→1 digital key step reaches 0.5 after the first 0.1 s tick and 1.0 after the second).
3. **Rigid body**: `V += F/M·100·h`; `OmegaLocal += (100·Tau/I)·h` (**unit fix**: Tau in N·cm, I in kg·cm² → 1 N = 100 kg·cm/s²);
   roll/pitch damping 3.0/s, yaw damping 0.5/s (tire/track lateral forces now provide the physical yaw damping), linear damping 0.02/s.
4. **Suspension / normal forces**: unchanged spring model (`k = StaticLoad/(0.30·MaxComp)·Stiffness`, progressive `NL`, damper
   `zeta = 0.55`), 1 ray per wheel, 4/6/8 rollers per track; wheels/tracks conform to terrain as before. Gravity + normal forces are
   accumulated separately in `FExt`.
5. **Drive**: same power contract (`F_need`, `F_want` from `InPowerW − P_idle`, grip limit `mu_long·N`, efficiency 0.85, power request
   `P_idle + P_drive + P_steer`). Wheels use the 1.0 m/s motor floor, **tracks use 0.5 m/s** (`TrackMotorSpeedFloorMS`) so a tank pivots
   from standstill with useful torque. The speed limiter is a smooth taper over the last 15 % of `MaxSpeedKmh` (plus a holding friction
   if exceeded) instead of a hard cut.
6. **Tires (wheels)**:
   * friction coefficients `mu_long = clamp(0.85·TirePressure, 0.35, 1.5)`, `mu_lat = mu_long`;
   * longitudinal: drive + brake (`BrakeMuFactor = 0.6` → ~0.5 g, keeps pitch load transfer below the pitch-over limit of tall rovers)
     / rolling resistance (`0.035·N`), static clamp `|F_fric| ≤ |v_long,pred|·M·cos(tilt)/(g·100·h)` (no reversal), total clamped to `±mu_long·N`;
   * lateral: `F_lat = clamp(−C_alpha · alpha · N, ±cap)`, `C_alpha = 9`, `alpha = atan2(v_lat,pred, max(|v_long|, 250 cm/s))`,
     friction ellipse with the longitudinal force: `cap = mu_lat·N·sqrt(1 − (F_long/(mu_long·N))²)`;
   * static lateral zone at near-zero CoM lateral speed: for `|v_lat,hold| ≤ 6 cm/s` lateral force is `−v_lat,hold·m_i/(100h)` (kills
     lateral body velocity, holds on side slopes), blending to the slip-angle tire force at 18 cm/s; for wheels the static blend also
     fades out above 60..220 cm/s longitudinal speed so it never locks yaw/cornering while driving.
   * **Two-pass contact solve per substep**: pass 1 computes every unit's normal forces / contact geometry and accumulates `FExt =
     gravity + ALL normal forces`; pass 2 computes the tire / track forces from that common external state (no sequential bias
     between contacts, no "walking" of the body sideways).
   * **Static friction is evaluated at CoM level**: `v_hold = V + FExt·100h/M`, `F_hold = −v_hold·m_i/(100h)` with the contact's
     static-load mass share `m_i` (`Σ m_i = M`). It cancels the predicted body velocity exactly (verified: 0.000 cm drift on a 10 %
     side slope over 3 s) and, because it does not contain the contact-point `ω × r` term, it is NOT a stiff explicit damper on the
     roll/pitch modes (including `ω × r` gave an explicit rotational coefficient `Σ m_i·(r×s)²/I ≈ 1.3 > 1` at 1/120 s and drove a
     rocking/chatter limit cycle — the earlier creep/rocking cause). Roll/pitch stay with the suspension dampers + angular damping;
     the slip-angle cornering force still uses the contact-point velocity (`vP + FExt·100h/M`).
   * Speed limiter: drive force tapers linearly to zero over the last 15 % of `MaxSpeedKmh` (`LimitTaper`), plus a holding friction
     if the limit is still exceeded (no hard cut-off jerk).
7. **Tracks (tank)**: `mu_long = clamp(0.9·Grip, 0.3, 1.9)`, `mu_lat = 1.6·mu_long` (very high lateral grip), `C_alpha = 25`, static
   lateral hold always active (no speed fade). Steering = differential track commands (`TrackDiffSteer = 0.85` × `TrackSteerStrength`):
   * steer +1 = LEFT turn (matching cars / the A key): left track slows down / reverses, right track speeds up (`TrackSideSign` = +1 left, −1 right);
   * `TrackSteerMode`: 0 auto (differential mix `T ∓ steer·k`, at throttle 0 it is a neutral pivot when `TrackPivotSteer = 1`; with
     `TrackPivotSteer = 0` there is no neutral pivot), 1 pivot only (counter-rotation regardless of throttle), 2 inverted, 3 fixed (no steering);
   * no wheel steering angle for tracks (`SteerDeg = 0`);
   * track sprocket / belt telemetry uses a belt speed magnitude `max(|v_long| + slip·max(|v_long|, 150), 120·|cmd|)` signed by the
     drive command (symmetric left/right, floor so sprockets and pads visibly move during a standstill pivot); `Slip` telemetry for
     tracks = signed wheelspin fraction; power draw uses the normal request path (idle + `F_need·max(|v_long|, 0.5)/eta`).
8. **Wheels (car)**: front axle steering (by seat orientation / `SteerMode` auto/always/fixed/inverted) with **Ackermann geometry**:
   `tan(delta_i) = L·tan(delta) / (L − l_i·tan(delta))`, `L = 2·HalfLength`, `l_i` = wheel lateral offset from the axle centre, each
   wheel clamped to `±MaxSteerDeg`; slew 100°/s; returns to 0 when steering is released. No pivot turn (throttle 0 + steer ≠ 0 gives no
   drive force; lateral forces on an unrolled, unpowered wheel produce no yaw torque).
9. Unchanged: static-load distribution, tilt clamp 55°, speed/angular clamps, NaN guard, rest sleep (now uses smoothed inputs), power
   request/statistics (`PowerW = Σ InPowerW`, `AvgPowerW`, `PeakPowerW`, `EstMaxPowerW`), `SpeedKmh` telemetry, `FloatsPerUnit = 16`.

Tunables (constants in `ExoVehiclePhysics.h`): `MaxSubstepDt`, `MaxSubsteps`, `ThrottleSlewUp/Down`, `SteerSlewUp/Down`, `BrakeSlewUp/Down`,
`TrackMotorSpeedFloorMS = 0.5`, `TrackDiffSteer = 0.85`, `WheelCorneringStiffness = 9`, `TrackCorneringStiffness = 25`,
`LateralSlipRefCmS = 250`, `VLatStaticZeroCmS = 6`, `VLatStaticFullCmS = 18`, `YawDampingPerSec = 0.5`, `BrakeMuFactor = 0.6`,
`SyncHz = 25`.

Physics knob summary (what to change if the feel needs tuning): softer/tighter steering → `WheelCorneringStiffness`, `MaxSteerDeg`,
`SteerSlewUp`; more/less tank pivot authority → `TrackSteerStrength` (per track), `TrackDiffSteer`, `TrackMotorSpeedFloorMS`,
`YawDampingPerSec`; braking strength/stoppie margin → `BrakeMuFactor`; lateral hold/slide → `VLatStaticZeroCmS/FullCmS`, `MuLat` factors.

## 4. Track steering tuning in the pilot seat

New fields in `EExoVehicleField` (`ExoVehicleTypes.h`), appended after `MaxSteerDeg` (`Count = 13`):

| Field id | Settings member | Range / step | Default | Applies to | RU / EN label |
| --- | --- | --- | --- | --- | --- |
| `TrackSteerStrength = 10` | `TrackSteerStrength` | 0.3..2.0, step 0.05 | 1.0 | tracks | Сила поворота гусениц / Track steering strength |
| `TrackPivotSteer = 11` | `TrackPivotSteer` (uint8) | 0..1 (rounded) | 1 | tracks | Разворот на месте / Pivot turn in place |
| `TrackSteerMode = 12` | `TrackSteerMode` (uint8) | 0..3 (rounded) | 0 (auto/differential) | tracks | Режим поворота гусениц / Track steering mode |

* `IsFieldApplicable`: wheels keep `SteerMode`/`MaxSteerDeg` and hide the three track fields; tracks hide `SteerMode`, `MaxSteerDeg`,
  `TirePressure` and show `TrackSteerStrength`, `TrackPivotSteer`, `TrackSteerMode` (plus the shared fields). `SetVehicleSettings` /
  `QaVehicleSetField` validate through `IsFieldApplicable` + `ClampFieldValue` as before.
* Formats (`ExoVeh::FormatFieldValue`): strength `1.50`; pivot `Вкл/Выкл` (RU) / `On/Off` (EN); mode `Дифференциал/Разворот/Инверсный/Фиксир.`
  (RU) / `Differential/Pivot/Inverted/Fixed` (EN). `FieldRange` returns the ranges above.
* Pilot/base panel (`UI/SExoBasePanel.cpp`): `VehFieldRange`, `VehFieldLabelDisp`, `VehFormatValueDisp`, `VehChipLabelDisp`,
  `VehIsDiscrete` extended (`TrackSteerMode` is a 4-chip row, `TrackPivotSteer` is a 0/1 slider, `TrackSteerStrength` a slider). Rows are
  generated from `IsFieldApplicable`, so tracks get their three new rows in «Движение» / Movement automatically.
* Persistence (`ExoConstructionPersistence.cpp`): additive JSON keys `trackSteerStrength`, `trackPivotSteer`, `trackSteerMode` inside
  the existing per-block `vehicle` object; pre-5.8 saves without the keys load with the defaults above (1.0 / 1 / 0); values are clamped
  on import. `FloatsPerUnit` and `VehicleSync` are unchanged.

## 5. Client presentation / sync

* `ExoVeh::SyncHz` raised 15 → 25 Hz (`VehicleSync` event layout unchanged; final sync on stop and dirty sync on settings change unchanged).
  `TickDynamics` vehicle branch logic otherwise unchanged (substepping is internal to `StepVehiclePhysics`).
* `AExoStructureActor` motion smoothing: replaced the exponential lerp (`alpha = 1 − e^(−12·dt)`) by a **critically damped smoother**
  (`VehActorSmoothDamp`) for translation and for rotation (shortest-arc quaternion error → rotation vector, smooth-damped per axis),
  smooth time 0.07 s / 0.06 s, velocity states `MotionSmoothVel` / `MotionRotVel` reset on snap. Target updates from 10 Hz physics /
  25 Hz sync now produce C1-continuous motion (no velocity step at each update), still snaps when > 200 cm away and settles exactly on
  the target (then stops ticking when no animated parts).
* Wheel/track animation: unchanged pipeline (`SetMotionTarget` → `Tick`, `ApplyVehicleRuntime` → `UpdateVehicleDynamicTransforms`);
  wheel instance = cell box centre (yawed) + travel/steer/spin; track sub-parts pivot about the cell centre with block yaw; with side
  mounting the cells are simply beside the hull so visuals sit flush on the side face. Telemetry fields (`SteerDeg`, `WheelSpeedRadS`,
  `WheelAngleRad`, `TravelCm`, `Compression`, `LoadN`, `Slip`, `RollerTravelCm`) keep their meaning (tracks: `Slip` = commanded wheelspin
  fraction signed by drive direction, belt speed floor for sprocket animation).

## 6. Selftests (headless, deterministic)

Updated existing tests:
* Stage 5.6 power draw test: throttle ramps 0.5 → 1.0 over two 0.1 s ticks (input smoothing); request numbers unchanged (idle 47.2 W,
  idle + 300 W at rest, idle + 600 W at 3 m/s, 0 W → no drive).
* Stage 5.6 steering test: Ackermann inner wheel at +30° (clamp), outer at ≈ 24.13°, rear 0; seat rotated 180° moves steering to the other
  axle; inverted mode −30° / −24.13° (inner/outer swap for a right turn).
* Stage 5.6 track differential test: corrected sign convention (steer +1 = left: right track faster; pivot left track reverse / right forward).
* Stage 5.6 braking test label: brake coefficient 0.6·mu·N (see §3.6); same pass criteria.
* Stage 5.6 yaw geometry tests (track/wheel at 90°): samples are recorded only while the rig is (nearly) untilted — with real angular
  dynamics the unbalanced single-track + offset-seat rig tips after the first substeps; the sampled roller/ray positions are unchanged.

New Stage 5.8 tests (`ExoVeh::SelfTests`):
1. car straight line (4×8 kW, 6 s): monotonic speed, per-tick acceleration variation < 0.8 km/h overall / < 0.2 km/h after 1 s, lateral
   drift < 0.5 cm, heading deviation < 0.5°, upright, finite.
2. car with handbrake on a 10 % side slope: CoM drift < 0.5 cm over 3 s, |v_lat| < 0.5 cm/s, body rolls ~5.7° (6.5°), all wheels in contact;
   handbrake on a 15 % longitudinal slope holds at rest, pitches with the slope.
3. car cornering (throttle 0.8, steer +1): left turn yaw rate 8..120 °/s, radius 2..80 m, upright; steering returns to < 1°.
4. car with steer = 1, throttle = 0 does not pivot (< 0.5° heading change).
5. tank neutral pivot (throttle 0, steer +1): left track reverses, right track forward, hull turns left; default 1.2 kW tracks > 10°/2 s
   with < 25 cm CoM drift; 3 kW test-local tracks > 30°/2 s; `TrackPivotSteer = 0` → no pivot; `TrackSteerMode` fixed → no steer, pivot-only
   → counter-rotates on the spot even with throttle 1, inverted → opposite direction; strength 2.0 > 1.5× strength 0.3 in 1 s.
6. tank driving with steer +1: curved left path (left track slower, heading turns, speed > 4 km/h); braking from > 8 km/h stops straight
   without spin.
7. new fields: defaults, clamp/round, `FieldRange`, `IsFieldApplicable` (track-only), RU/EN labels + formats; persistence round-trip and
   pre-5.8 save compatibility.
8. side-mounted layouts: side tracks at `(0,-1,1)/(0,3,1)` flush on the ±Y faces of a 5×3 floor settle (origin ≈ −115 cm, contact, rest)
   and drive straight; four 3×3 wheels at `(3,0,-1)/(-3,0,-1)/(0,3,-1)/(0,-3,-1)` around a 3×3 floor lift the origin to ≈ +70 cm
   (wheel contact at cell bottom), all in contact, rest, then drive straight without lateral drift.
9. `ExoGridMath` tests: `VehicleSideMountCell` for +X/−X/+Y/−Y faces (1×1, 3×3, 5×5, small-grid 12³ wheel; 1×5, 2×9, 3×16 tracks),
   multi-cell aimed blocks, flush checks, invalid inputs; `VehicleSideMountFromAim` (hit normal, top-hit aim direction, vertical fallback,
   rotated structure). Old `VehicleMountCell` tests kept (legacy helper).

### Measured headless results (final run, 791 checks, 1 failure = `Cine: backdrop day` not owned by this agent)

| Check | Result |
| --- | --- |
| Car straight line 4×8 kW, 6 s | end 33.8 km/h, drift 0.000 cm, heading dev 0.000°, max accel jitter 0.381 km/h (0.083 after 1 s), UpZ 1.000 |
| Car handbrake on 10 % side slope, 3 s | CoM drift 0.000 cm, max lateral speed 0.000 cm/s, roll 6.64°, all wheels in contact |
| Car handbrake on 15 % longitudinal slope | at rest, pitch ≈ slope, finite |
| Car cornering (0.8 throttle, steer +1) | 19.8 km/h, yaw rate −55.4 °/s (left), radius 6.0 m, steer returns to 0.00° |
| Car steer = 1, throttle = 0 | heading change < 0.5°, no motion |
| Tank pivot in place, 1.2 kW default tracks | −25.6° in 2 s, CoM drift 3.0 cm, left track −2.55 rad/s (reverse), right +2.55 rad/s |
| Tank pivot in place, 3 kW test-local tracks | −58.6° in 2 s, CoM drift 1.4 cm |
| Track steering modes | pivot-off 0.00°, fixed 0.00°, pivot-only −58.6° (L −2.55 / R +2.55), inverted +58.6°, 1 s pivot: strength 0.3 → −5.4°, strength 2.0 → −22.3° |
| Tank curved driving / braking | yaw −32.3° in 3 s, 6.5 km/h, L 3.98 < R 4.99 rad/s; brake 11.1 → 0.00 km/h, min 0.00, heading change −1.99° |
| Side-mounted tracks `(0,-1,1)/(0,3,1)` | settle origin Z −115.0 cm, both contact, at rest, drive straight (no lateral drift) |
| Side-mounted 3×3 wheels `(3,0,-1)/(-3,0,-1)/(0,3,-1)/(0,-3,-1)` | settle origin Z +69.9 cm, 4 contacts, at rest, drive straight, 15.0 km/h |
| Grid / BUILD-ROT suite | 34 passed, 0 failed (incl. 2 new side-mount tests) |
| ExoVeh suite (Stage 5.6 + Stage 5.8) | all passed (Stage 5.8 adds 12 checks in `ExoVeh` + 2 grid checks) |

## 7. Unverified / risks

* Actual driving feel in the live packaged game was not exercised (no windowed run allowed while the user is playing); all numbers come
  from headless 10 Hz simulations.
* Visual placement of side-mounted wheels/tracks (ghost + built actor) on the aimed face was verified only by the grid-math tests and by
  reading the transform code; the ghost/mesh transforms were not inspected on screen. In particular, 3×3 / 5×5 wheels hanging 2 / 4 cells
  below the aimed block need empty cells there (red ghost if blocked) and side tracks at hull-bottom level make the hull sink visually by
  ~15 cm (chassis sink allowance) unless the tracks are mounted on a block one level above the hull bottom or `RideHeight` is used.
* UI layout of the three new track rows (long chip labels for `TrackSteerMode`) was not inspected visually; the panel builds rows from
  `IsFieldApplicable` and the helpers.
* Network bandwidth of 25 Hz `VehicleSync` (16 floats × units per event) was not measured; revert `SyncHz` to 15–20 if needed.
* Power-starved vehicles: the power network allocates all-or-nothing per consumer; default 1×5 tracks request up to ~1.2 kW each when
  pivoting, so a single small battery still yields zero torque — battery sizing is still required (existing Stage 5.6 balance).
* Ackermann steering uses `L = 2·HalfLength` (unit centre span) and the lateral offset from the mean steered-wheel lateral position;
  asymmetric layouts (spare wheels, trikes) are approximated.
* Existing unpinned `RideHeight`/small-wheel sink behaviour: 1×1 wheels flush with the hull bottom need `RideHeight` ≥ ~+0.15 blocks to
  avoid the hull sinking ~10 cm into the ground.
