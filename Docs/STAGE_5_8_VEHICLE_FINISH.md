# Stage 5.9 — Vehicle drive finish: high-rate simulation, smooth presentation, terrain/hull contact, water, driving feel (Agent VEH-CORE)

Files: `Construction/ExoVehicleTypes.h`, `Construction/ExoVehiclePhysics.h/.cpp`, `Construction/ExoVehiclePhysicsExt.cpp` (new,
live `ExoVeh::StepVehiclePhysics`), `Construction/ExoGridMath.h/.cpp` (vehicle side-mount helpers + grid tests only),
`Construction/ExoStructureActor.h/.cpp` (extrapolated motion target + smoothed frame accessors + wheel-angle integration),
`Construction/ExoConstructionSubsystem.h/.cpp` (vehicle regions only: `TickVehicles`, `TickDynamics` vehicle branch,
`HandlePlaceBlock` vehicle mount check, `UpdateSeatedRiders`, `StandUpFromSeat`, QA hooks, `HandleEvent(VehicleSync)`),
`Construction/ExoConstructionPersistence.cpp` (4 additive vehicle keys),
`Character/ExoPlayerController.cpp` (`ComputeSeatedWorldYaw` + `UpdateSeatedCamera` follow the smoothed actor frame).
Legacy 10 Hz implementation is kept as `ExoVeh::StepVehiclePhysicsLegacy` (unused) for diff reference.

## 1. Root causes (verified in code)

| Symptom | Root cause |
| --- | --- |
| Vehicles jerk / 10 Hz stutter | Physics ran once per 10 Hz `SimTick` (`TickDynamics`, Dt = 0.1 s) and `VehicleSync` was tied to that 10 Hz state. The seated camera (`AExoPlayerController::UpdateSeatedCamera`) and remote riders (`UpdateSeatedRiders`) used `ExoDyn::ComputeSeatEyeWorld` on the RAW structure transform → camera + capsule stepped at 10 Hz on host/standalone (main visible jerk). `VehicleSync` carried no velocity vectors → clients could not extrapolate. Telemetry reached the actor at 10 Hz; wheel spin updated in 10–25 Hz steps. |
| Rover flies off / loses ground / rolls backward on natural terrain | (a) single-point wheel ray clamped at 35 cm compression: deep initial penetration (spawn / placement / landings) produced 4.8·W bump-stop force → launch; no drag/recovery when airborne; (b) old chassis scrape allowed 30 cm sink and discontinuously zeroed velocities; (c) **suspension normal forces acted along the body up axis** — on a slope the tilted body-up gave a backward force component `W·sin(pitch)` (≈ 6 kN on 15°, 15 % slope) so rovers could not climb and rolled backwards; (d) default 1×1 wheel power 0.6 kW and 8-battery bank (4 kW) gave only ~0.1 W traction; (e) hard braking with high CG nosed over. |
| Tank weak pivot / won't steer / jerky speed | Default 1×5 track 1.2 kW with the 8-battery 4 kW bank pivoted only ~25°/2 s (QA reports −13° on uneven ground); hard step thresholds; 10 Hz torque application. |
| Water: floats / sinks weirdly | Vehicle path had no water sampler at all (only terrain height): no buoyancy, drag, paddle thrust. |
| Wheels/tracks hang or sink | `VehicleSideMountCell` top-aligned every unit with the aimed block (1×1 wheels / 1-cell tracks flush with the hull bottom; 3×3/5×5 hung 2/4 cells below). |

## 2. Architecture: rates, sync, presentation

* **Simulation** — `UExoConstructionSubsystem::TickAuthority` calls `TickVehicles(DeltaTime)` every frame with real frame dt
  (clamped 0–0.1 s). Per vehicle structure a fixed **1/120 s** step (`ExoVeh::VehicleFixedStepSec`) is accumulated; up to 16
  catch-up steps per frame (0.1 s frame = 12 steps → no step dropped inside the clamp; backlog beyond 16 is discarded).
  `StepVehiclePhysics` receives Dt = 1/120 → one internal substep. 10 Hz `SimTick` keeps power / industry / items;
  `TickDynamics` vehicle branch only refreshes basics (defaults, seat frame), applies seated-driver input decay / parking brake
  and sets `bDynamic = true, bGrounded = false`. `RefreshVehicleBasics` also runs at the top of `TickVehicles`.
* **Inputs** — RPC (`HandleVehicleInput`) and QA (`QaVehicleInput`) write raw `Throttle/Steer/Brake`; physics slews them per
  1/120 s step (`ThrottleSlewUp 5/s` = 0.20 s to full, down 8/s; steer up 6/s down 9/s; brake up 6/s down 8/s).
* **Continuous (non-step) transitions**:
  * throttle/steer/brake slew; steering actuator slew `100°/s · SteerResponse`;
  * wheel/track contact height `Heff = Hmed + min(Hmax − Hmed, ClimbLim)`; wall blocking force gated by
    `SmoothStep01((RiseAhead − ClimbLim) / (0.3·ClimbLim))`;
  * bump-stop force = `Fcap·tanh(Fs/Fcap)`, `Fcap = 3·StaticLoad` (C¹ smooth, no kink at the bump stop, no launch);
  * grip switch at `Nrm > 0.05 N` (forces already ∝ Nrm and clamped to `μ·N → 0`);
  * speed limiter: linear taper over the last 15 % of `MaxSpeedKmh` + holding friction;
  * reverse interlock: `ReverseBrakeBlend` with hysteresis (brake while rolling forward > 4 km/h, release below 2.5 km/h) and
    12/s slew → `CmdThrottle = Throttle·(1−blend)`, `BrakeAssist = |min(Throttle,0)|·blend`;
  * auto-hold weight `(1−smoothstep(|thr|))·(1−smoothstep(|v|))·(1−smoothstep(|steer|))` (steer only for tracks);
  * rest sleep: rest condition must persist 50 ms (`S.Vehicle.RestTimeSec`, decays 2×) before integration is skipped;
  * paddle submergence weight `SmoothStep01(UnitSub/0.12)`; anti-wheelie drive scale `1 − smoothstep((relPitch−16°)/9°)`.
* **VehicleSync** — emitted in `TickVehicles` at `ExoVeh::SyncHz = 25 Hz` **real time** (`World->GetTimeSeconds()`), on first
  use, on settings dirty and once on stop. Additive to `FExoConEvent` (old packets still accepted): `VecA = OriginCm`,
  `RotA = Rotation.Rotator()`, and 6 extra floats appended AFTER the `UnitCount·16` unit floats:
  `[ωx, ωy, ωz (deg/s world), vx, vy, vz (cm/s)]` (`ExoVeh::SyncExtFloats = 6`, `HasExtendedVehicleSync()`).
  `ApplyVehicleSyncEvent` restores transform + velocities + telemetry; legacy 10 Hz `StructureMotionSync` is no longer emitted
  for vehicle structures.
* **Client extrapolation + smoothing** — `AExoStructureActor::SetExtrapolatedMotionTarget(Origin, Rotation, LinVel, AngVelDeg)`
  stores base + arrival time. Every rendered frame `Tick` predicts `target = BaseOrigin + LinVel·age`,
  `Rot = quat(ω, |ω|·age)·BaseRot` (age ≤ 0.30 s) and critically damps the actor toward it (`VehActorSmoothDamp`, smoothTime
  0.05 s position / 0.045 s rotation, shortest-arc quaternion error, no overshoot; the smoothing velocity persists across packet
  updates so corrections are absorbed without snaps; snaps only for jumps > 2 m or rotation error > 2 rad = teleport).
  Authority calls `SetMotionTarget` each frame from the 120 Hz sim. Between telemetry pushes the actor advances cached
  `WheelAngleRad += WheelSpeedRadS·Dt` every rendered frame (25 Hz sync → render-rate wheel/track spin).
* **Seat camera & riders** — `UpdateSeatedCamera` and `ExoVeh::ComputeSeatEyeFromFrame` (same math as `ExoDyn::ComputeSeatEyeWorld`:
  block world AABB centre + 20 cm) use the actor's smoothed frame (`GetSmoothedOriginCm/Rotation`) for seat eye and seat yaw;
  `SeatedLookOffset` (SEAT-CTRL) stays relative to the seat yaw, camera stays level, `ExoCine` PP untouched; follow threshold
  0.02 cm. `ComputeSeatedWorldYaw` (proxy facing), `UpdateSeatedRiders` (server proxies / host) and `StandUpFromSeat` use the
  same smoothed frame (`ComputeSeatStandXYFromFrame`). Camera lag ≈ actor smooth time (~45–50 ms) + one frame; no double smoothing.
  Fallback: raw structure transform (dedicated server / before first actor sync).

### «Плавность» (smoothness) — measures & metrics

Eliminated stepping sources: 10 Hz physics, 10 Hz raw-transform camera & riders, sync tied to sim tick, no extrapolation,
30 Hz telemetry push, packet-rate wheel angles, instantaneous brake/reverse/auto-hold/hold, hard wall / bump-stop forces,
sleep/wake chatter, spawn/landing launch.

Headless 60 Hz metrics (`ExoVeh::SelfTests`, 1/60 s calls, 360 steps, 4×8 kW rover): per-step Δv variation (jerk) **0.034 km/h**
overall, **0.0018 km/h** after 1 s, **0 accel sign flips**, lateral drift 0.000 cm, end speed 34.1 km/h, upZ 1.0000. Rest sleep:
0.00000 cm movement / 0.00000 cm/s over 2 s. Straight line at 0.1 s calls (legacy cadence, now 2 substeps): 33.3–34.1 km/h,
jerk 0.16–0.26 km/h overall / 0.045–0.055 late (launch ramp only).

QA trace (`ExoVehTrace`) gives per-frame `sim / pred / actor / cam` positions + velocities for VEH-QA to compute per-frame
increment stddev / max jump (on authority and client, including host/standalone).

## 3. Terrain contact (wheels, tracks) and hull solver

* **Wheels** (per 1/120 s substep): 5 contact samples on the nominal contact plane (`centre`, `±0.30·D` (≤ 90 cm) lateral,
  `±0.22·D` (≤ 60 cm) longitudinal along the steered wheel frame). `Hmed` = median, `Hmax` = max.
  `Heff = Hmed + min(Hmax − Hmed, ClimbLim)`, `ClimbLim = 0.60·R` (1×1 30 cm, 3×3 90 cm, 5×5 150 cm): rises up to the limit are
  climbed via suspension lift, then plateau. **Wall blocking**: if front samples rise `> ClimbLim` above `Hmed`, horizontal force
  along `−d` at the front tyre edge: `Fw = WallW·(pen·k/2 + [Vn>0]·min(Vn·M/h·0.5, 4·M·g))`, `WallW = smoothstep((rise−ClimbLim)/(0.3·ClimbLim))`.
  Spring: `Fs = Fcap·tanh(Fs_raw/Fcap)` (`Fcap = 3·StaticLoad`), damper `C·Vn`, travel clamp `[−MaxDroop, +MaxComp]`.
  **Force direction = terrain normal** from the height gradient under the tyre (`N = normalize(Up − grad H)`), so slopes give a
  true downslope gravity component (rolls with AutoHold off, static friction / handbrake / auto-hold hold it) and climbing works.
* **Tracks**: per roller (4/6/8) 5 samples (`centre`, `±0.35·W` lateral, `±40 cm` longitudinal) → median/max, climb rule
  `TrackClimbCm = 28 cm`, wall blocking as wheels. Two lateral spring/damper sub-contacts per roller (`±0.35·W`, half rate each,
  side height clamped `Heff ± 35 cm`) along the roller's terrain normal → conforms to cross-slope and bumps;
  `RollerTravelCm` = average; track yaw from `Block.LocalRot` (`TrackRollerLocal`).
* **Hull (chassis) contact** — replaces `ResolveChassisTerrain`: support points = bottom faces of the lowest layer of non-vehicle
  physical blocks (`4 corners + centre` ≤ 48 points). Contacts where terrain is above a point; terrain normal from the gradient
  (step 15 cm). Velocity-level PGS impulses (4 normal passes, restitution 0, 2 friction passes, Coulomb `μ = 0.6`), then position
  projection of the deepest penetration (`slop 0.2 cm`, `β 0.6`, cap 4 cm/substep). No 30 cm sink allowance; belly rests / holds
  on slopes; supports rest sleep.
* **Suspension**: static-load springs (`k = StaticLoad/(0.30·MaxComp)·Stiffness`), `ζ = 0.55`, smooth bump-stop saturation.

## 4. Water model (amphibious / fording / sinking)

`StepVehiclePhysics(..., TerrainHeightAt, PreferredSeatBlockIndex, WaterSurfaceAt)` (5-arg; 4-arg overload = no water).
`TickVehicles` builds `WaterAt` from `UExoWaterSubsystem::GetColumnSurface` (speed/current not used yet). Per substep:

1. `ExoDyn::ComputeBuoyancy(S, WaterSurfaceAt, &CoBLocal)` → least-squares water plane (5 samples R = 400 cm, gradient clamp
   0.6), exact OBB-vs-plane clipping per physical **cell** block, `SubmergedVolumeCm3`, `SubmergedFraction`,
   `WaterplaneAreaCm2`, `BuoyancyForceN`, CoB (written to `S` as telemetry). `V_sub = SubmergedVolumeCm3·1e-6`,
   `F_b = 1000·g·V_sub` at CoB (torque `(CoB − CoM) × F_b`), added mass `0.5·ρ·V_sub` (`M_eff = M + m_added`).
2. Drag: `F_lin = 0.6·ρ·A_wp·sqrt(g·L)·v`, `F_quad = 0.5·ρ·1.1·V_sub^(2/3)·v²`; angular drag `+4·SubFrac` linear and
   `+0.8·SubFrac·|ω|` quadratic (same constants as `ExoDyn`).
3. Wheels/tracks keep normal suspension contact (buoyancy unloads the springs; `SupportFrac = 1 − BuoyN/(M·g)` scales the wheel
   drive cap so partially floating rovers do not wheelie). **Paddle thrust** per unit with
   `UnitSub = clamp((waterZ − unitBottomZ)/height, 0, 1)`, `SubW = smoothstep(UnitSub/0.12)`:
   `F_thrust = Cmd · InPowerW·η·0.30 / max(|v_long|, 0.8 m/s) · SubW · FreeWaterW`, `FreeWaterW = 1` afloat / `0.25` while the
   unit still has ground grip, capped at `0.06·M·g·SubW·FreeWaterW` per unit; applied below the unit centre. Wheel spin animation
   uses paddle surface speed when afloat.
4. Sinking: buoyancy < weight → sinks to the bed, wheels/hull contact stops it; can drive on the bed (heavier drag, reduced
   normal load). Note: registry blocks: `wood_block` 180 kg / 1 m³, `stone_block` 1100 kg / 1 m³, `wheel_1x1` 60 kg / 1 m³,
   `pilot_seat` 85 kg / 1 m³ — since wheels + seat add 5 m³ displacement, a stone vehicle needs > 47 stone blocks
   (`QaVehicleBuildTest stone`: 3×3×7 stone monolith on 4 wheels, 69.6 t vs 68 m³ → sinks).
5. Rest: floating equilibrium (`BuoyN ≥ 0.5·W` and balanced forces/torques) counts as supported → 50 ms rest hysteresis → sleep
   (bobbing decays through added mass + drag; settles to v = 0).
6. No hand-off to `ExoDyn`; vehicles stay in the vehicle loop (riders/camera/sync unchanged).

## 5. Placement clearance rules (`ExoGrid::VehicleSideMountCell`)

* **Wheels** (cube footprint `X == Y == Z`): vertically **centred on the aimed block**:
  `Cell.Z = Aimed.Z + floor((AimedSize.Z − VehSize.Z)/2)`. On a 1-cell block: 1×1 wheel at the block Z (level with hull
  bottom), 3×3 wheel 1 cell lower (centre at block centre → 1.0 m hull clearance), 5×5 2 cells lower (2.0 m); small-grid 12³
  wheel → 6 cells lower.
* **Tracks** (elongated `X != Z`, 1 cell high): `Cell.Z = Aimed.Z − 1` (one cell below the aimed block bottom): hull bottom
  sits on top of the belt → contact plane 1 m below the hull bottom, ~85 cm clearance after ~15 cm roller sag (tank-like).
* **Default RideHeight**: 1×1 wheels default `RideHeightBlocks = 0.45` (`DefaultSmallWheelRideHeightBlocks`): side-mounted 1×1
  wheels at hull-bottom level hang 45 cm lower → hull clears ~34.5 cm at rest; 3×3/5×5/tracks keep 0. Old saves keep
  cells + settings (physics cell-based). A wheel penetrating on spawn/placement is lifted smoothly by the tanh bump stop.
* Horizontal placement unchanged (flush against aimed face, centred along it); server mount check (`HandlePlaceBlock`) now accepts
  a non-vehicle block in the 26-cell neighbourhood of any footprint cell (covers centred wheels and tracks mounted one cell
  below). Footprint-free check unchanged. `ExoVehBuildTest` spawns at `terrain + 0.45 blocks` (wheels on their neutral plane).
* QA demo vehicles: rover & tracked carry 16 / 8 pre-charged `battery_large`; rover seat stays block index **13**
  (4 wheels + 9 floor + seat, batteries added after the seat).

## 6. Driving feel: new fields & behaviour

Appended to `EExoVehicleField` (`Count = 17`, old ids unchanged, old saves default):

| id | Field | Range / step | Default | RU / EN label | Format |
| --- | --- | --- | --- | --- | --- |
| 13 | `SteerResponse` | 0.3..2.0 step 0.05 | 1.0 | Отзывчивость руля / Steering response | `1.50` |
| 14 | `BrakeStrength` | 0.5..1.5 step 0.05 | 1.0 | Сила тормозов / Brake strength | `0.80` |
| 15 | `AutoHold` | 0/1 (rounded) | 1 | Автоудержание / Auto hold | Вкл/Выкл / On/Off |
| 16 | `SpeedSteerLimit` | 0/1 (rounded) | 1 | Руль по скорости / Speed-sensitive steering | Вкл/Выкл / On/Off |

Applicable to wheels and tracks; persistence keys `steerResponse`, `brakeStrength`, `autoHold`, `speedSteerLimit` (clamped on
import). VEH-UI rows are generated from `IsFieldApplicable` / `FieldRange` / labels.

* **Speed-sensitive steering**: wheels `lock factor = clamp(1/(1 + 0.12·|v km/h|), 0.22, 1)` (10 km/h ≈ 0.45, 20 km/h ≈ 0.29,
  45 km/h ≈ 0.22): full lock at standstill, rapidly reduced with speed because the 2 m-wheelbase rover's rollover threshold is
  only ≈ 0.55 g (rollover at 0.5 g lateral was observed in tests with a gentler falloff). Tracks: `1/(1 + 0.02·|v|)`, min 0.5.
  `SpeedSteerLimit = 0` disables. Steering actuator `MaxΔ = 100°/s · SteerResponse`; Ackermann unchanged.
* **Brakes / anti-rollover**: `BrakeEff = max(Brake, BrakeAssist)·BrakeStrength`; brake force per unit = `BrakeEff·min(0.6·μ·N,
  SafeBrakeN)` with `SafeBrakeN = 0.65 · (BrakeHalfLength / CG height above contact plane) · StaticLoad` (≈ 0.37 g on the 2 m
  rope rover, ≈ 0.25 g with a full battery deck): 65 % of the static pitch-over limit so hard braking never nose-stands /
  flips while still stopping 36 km/h in < 5 s and holding on 25 % slopes. `BrakeHalfLength` = wheelbase half (or hull half-length
  for tracks, whose units share one longitudinal position).
* **Anti-wheelie traction control (wheels)**: drive force per wheel ≤ `0.35 · StaticLoad · (1 − BuoyN/W) · AntiWheelieScale`,
  `AntiWheelieScale = 1 − smoothstep((relPitch − 16°)/9°)` where `relPitch` = body pitch − terrain pitch under the vehicle.
  Terrain-following on bumps/slopes is unaffected; real wheelies (steep climb surges, launches) have drive faded smoothly.
  Default **1×1 wheel power raised 0.6 → 2.0 kW**, default **1×5 track 1.2 → 2.0 kW** (2×9: 3.0 kW, 3×16: 6.0 kW) so the default
  rover / tank climb natural slopes and pivot with the demo battery banks.
* **Reverse interlock**: see §2. **Auto-hold**: idle driver below 3 km/h gets holding force `AutoHoldW·min(HoldLong, 0.75·μ·N,
  SafeBrakeN)` (holds up to ~25 % slopes; handbrake Space stronger; parking brake when unmanned).
* **Power**: power network splits partial power proportionally between unpowered vehicle drives; vehicle side
  `PdriveAvail = clamp(InPowerW − Pidle, 0, Pmax)` (+ low-power creep `0.5·min(Pmax, InPowerW)` when that is ≤ 0 but power
  arrives) → force scales linearly with delivered power (no on/off torque). Default 2.0 kW 1×5 track pair with 8 batteries
  (4 kW) pivots ~38–40° / 2 s (2.0 kW test-local override gave −25.6° at 1.2 kW-equivalent, 3 kW test tracks −58.6° / 2 s;
  default 2.0 kW measured via the ctor test).
* **Tracks**: differential steering (`TrackDiffSteer 0.85 × TrackSteerStrength × speed factor`), modes 0..3, pivot.

## 7. QA hooks

* `ExoVehInfo [Sid]` — unchanged format (`ExoVeh:` summary + per-unit lines).
* `ExoVehSet <Sid> <Block> <FieldInt> <Value>` — unchanged; logs
  `VehSettings: structure <sid> block <b> field <Label> = <formatted value>`.
* `ExoVehInput <Sid> <throttle> <steer> <brake>` — QA driving input override (no seat needed, expiry +0.95 s).
* `ExoVehTeleport <Sid> <dx> <dy> <dz>` — authority: shifts `OriginCm`, zeroes velocities & smoothed controls, snaps the local
  actor, emits extended `VehicleSync`; logs `ExoVehTeleport: structure <sid> -> (x, y, z)`.
* `ExoVehBuildTest [rover|hauler|tracked|bumpy|slope|water|stone]` — `bumpy` = rover at natural terrain next to the player;
  `slope` = rover on the nearest 7–20° hillside within 90 m; `water` = wooden rover in the nearest water body with depth ≥ 2 m
  within 240 m (origin 1 m above the surface → floats); `stone` = 3×3×7 stone-hull rover in the same water (sinks). Spawn Z
  accounts for the 0.45-block 1×1 wheel ride height.
* **`ExoVehTrace <Sid> <seconds>`** — traced every rendered frame from every Tick (authority and client) until `<seconds>`
  elapse (`<seconds> <= 0` or another id stops the current trace). Writes `Saved/QA/veh_trace_<sid>.csv` (header + one row per
  frame) and logs every frame:
  `ExoVehTrace: t=<s> sim=(x,y,z,yaw,pitch,roll) pred=(x,y,z,yaw,pitch,roll) actor=(x,y,z,yaw,pitch,roll) cam=(x,y,z,yaw,pitch) simv=(vx,vy,vz) angv=(wx,wy,wz) seat=<0|1>`
  (`sim` raw simulation state, `pred` actor dead-reckoned target, `actor` smoothed actor transform, `cam` local controller
  control rotation + pawn location; `simv` cm/s, `angv` deg/s, `seat` = local player seated in this structure).
  CSV columns: `t,sim_x,sim_y,sim_z,sim_yaw,sim_pitch,sim_roll,pred_x,pred_y,pred_z,pred_yaw,pred_pitch,pred_roll,actor_x,actor_y,actor_z,actor_yaw,actor_pitch,actor_roll,cam_x,cam_y,cam_z,cam_yaw,cam_pitch,vel_x,vel_y,vel_z,omega_x,omega_y,omega_z,in_seat`.

## 8. Selftests (headless `ExoVeh::SelfTests`, `ExoGridMath::SelfTests`)

Final run (`Saved/Logs/qa_vehcore_selftest.log`): **`=== Self-test finished: 900 checks, 0 failures ===`**.

Updated expectations (documented changes):
* Defaults: 1×1 wheel `DrivePowerKW = 2.0 kW` (was 0.6) and `RideHeightBlocks = 0.45` (was 0); 1×5 track `2.0 kW` (was 1.2);
  new fields default asserted. Power-draw test numbers follow 2.0 kW (idle 64 W).
* Wheel geometry test (yaw 90): wheel samples a symmetric 5-point patch around (50, 50). Track geometry test: centre line
  x = 250, lateral patch ±35 cm, along-track span > 340 cm.
* `VehicleSync` test: `4·16 + 6` floats + `VecA/RotA`; client restores transform + velocities.
* Side-mounted tracks: cells `(0,-1,0)/(0,3,0)`; rest origin −15.5 cm. Side 3×3 wheels: cells `(3,0,0)/(-3,0,0)/(0,3,0)/(0,-3,0)`;
  rest origin −31.5 cm.
* Grid tests: `VehicleSideMountCell` 3×3 Z 29, 5×5 Z 28, 12³ Z 24, tracks Z 29; 1×1 wheels unchanged.

New Stage 5.9 tests (1/60 s calls where noted):
1. New fields: defaults, clamps, ranges, RU/EN labels + formats, applicability, JSON round-trip, pre-5.9 save defaults.
2. 60 Hz straight-line smoothness (4×8 kW, 6 s): monotonic, jerk < 0.12 / < 0.02 km/h, 0 sign flips, drift < 0.5 cm.
3. Speed-sensitive steering + SteerResponse actuator.
4. Reverse interlock: back input at 21.6 km/h brakes to 17.2 km/h in 0.5 s (still forward), later −22.9 km/h reverse.
5. Auto-hold on 15 % slope (drift 0.000 cm, speed 0), `AutoHold=0` rolls back (−15.5 km/h); rest sleep 0.00000 cm / 2 s.
6. Hull contact: 3×3 floor with wheels 4 cells above drops 1.2 m → rests on belly at origin Z 0.03 cm, drift 0.056 cm / 2 s,
   linear speed < 5 cm/s, upZ 1.0.
7. Uneven terrain: 16 cm bumps (3.5–4 m wavelength) 4×8 kW 6 s: 32.6 m, avg contacts 3.48/4, 80 % frames ≥ 3 contacts, tilt 11.3°,
   returns flat upZ 1.0. 15° slope: rest pitch 17.4° (suspension sag adds ~2.4°), uphill 9.7 km/h. 25 cm voxel step climbed
   (origin +58 cm, tilt 11.8°); 100 cm wall blocks (max X −250 < wall base, speed bled off, never lifted).
8. Water: wooden rover floats at `mass/(ρ·V_buoy)` (expected fraction 0.139, actual 0.140, |v| = 0), paddle propulsion 130 cm /
   4 s, steering −21.2° / 3 s; 3×3×7 stone rover (69.6 t) sinks to the bed at Z −459.9 (for a −500 bed) and drives 88 cm on the
   bed; 30 cm shallow water: 405 cm, 3.9 km/h, 100 % frames 4 wheels in contact; bank exit X 48 m, Z 32.9, upright.
9. Exact QA rover replica (demo layout + 8 batteries, 2.0 kW wheels at 2 kW each): 16 cm bumps 10 s → 25.3 m, 11.5 km/h,
   min upZ 0.987, max tilt 9.1°, contacts 100 %, max height above rest 23.8 cm (never airborne); braking stops to 0.00 km/h,
   drift 0.49 cm / 2 s.

### Key measured numbers (final run)

| Check | Result |
| --- | --- |
| 60 Hz straight (4×8 kW) | 34.1 km/h, jerk 0.034 km/h overall / 0.0018 late, 0 sign flips, drift 0.000 cm |
| Side slope 10 % handbrake | drift 0.000 cm, roll 6.67° |
| Cornering (0.8 throttle, steer +1) | 31.9 km/h, yaw −19.4°/s, radius 25.2 m, steer returns 0.00° |
| Tank pivot 1.2 kW override / 3 kW | −25.6° / −58.6° in 2 s, CoM drift 0.00 cm |
| Tank drive / brake | curve yaw −28.9° in 3 s, 7.2 km/h; brake 12.0 → 0.00 km/h, yaw −1.75° |
| Side tracks / side 3×3 wheels | rest Z −15.5 / −31.5 cm, drive 15.0–16.0 km/h straight |
| Bumps / QA rover replica | see §8 items 7 & 9 |
| Water float / sink / shallow+ford | see §8 item 8 |

## 9. Unverified / tuning knobs

* Live driving feel (packaged game / listen server, 60+ fps, client extrapolation) was not exercised by this agent; VEH-QA
  runs the live windowed QA after the build. Headless tests cover physics determinism, terrain / hull / water suites and the
  60 Hz smoothness metrics.
* Camera latency: actor smooth time 0.05 s / 0.045 s → ~45–55 ms behind sim + 1 frame; knobs: `SmoothTime` in
  `AExoStructureActor::Tick` (0.035–0.07), extrapolation age clamp 0.30 s, snap thresholds 200 cm / 2 rad.
* Terrain tuning: `WheelClimbFracOfRadius 0.60`, `TrackClimbCm 28`, `TrackCrossClampCm 35`, `MaxBumpStopLoadFactor 3.0` (tanh),
  `WheelDriveLoadCapFactor 0.35`, anti-wheelie 16°..25° relative pitch, `BrakeStabilityFactor 0.65`, `HullFrictionMu 0.6`, hull
  point cap 48, `WheelSteerSpeedFalloffPerKmh 0.12` / `SpeedSteerMinFactor 0.22` (lower = sharper steering at speed but
  rollover risk on the tall rover).
* Water: `PaddleEfficiency 0.30`, `PaddleMinSpeedMS 0.8`, `PaddleMaxWeightFrac 0.06` (×0.25 when wheels still grip);
  water current from the column speed is not applied to vehicles (rivers do not drift vehicles yet). Buoyancy uses the
  **cell** boxes (as `ExoDyn`), so a wheel hung below its cell by `RideHeight` does not add buoyancy in shallow water — a
  vehicle only floats when its cell blocks (hull/wheels) reach the water. Stone is only ~10 % denser than water while each
  wheel/seat cell adds 1 m³ of displacement, so a sinking stone vehicle needs > 47 stone blocks (`stone` QA variant = 3×3×7).
* Power balance: default 1×1 wheel 2.0 kW / 1×5 track 2.0 kW; a 4-wheel rover with 8 `battery_large` (4 kW) receives ~0.95 kW
  per wheel through the power network's proportional partial-power split; the QA rover demo uses 16 batteries (8 kW) so it
  climbs natural slopes. Energy draw per km therefore increased vs 0.10.3 — tune `DrivePowerKW` per block in the pilot panel.
* Legacy `ExoVeh::StepVehiclePhysicsLegacy` remains in `ExoVehiclePhysics.cpp` unused (cleanup candidate).
* Other failures seen transiently during development (`Stage 5.2 rivers`, `Stage 5.9 slope/waterfall/waves/dormant` in
  `ExoWaterSimulation`, chunk save tests) belonged to concurrent agents' in-progress files and were green in the final run.

---

# Stage 5.9.1 — исправления по итогам живого QA (VEH-CORE, follow-up)

Живой прогон VEH-QA (`Docs/STAGE_5_8_VEHICLE_QA.md` §6) подтвердил плавность (zero-step 0.000, jitter 0.05–0.36 cm, камера в кресле 0.48 cm), плавание без газа, погружение камня, панель/кресло/K/обзор мышью, но выявил 6 FAIL-пунктов. Все исправлены; селфтест: **`=== Self-test finished: 904 checks, 0 failures ===`** (было 900/0; +4 новых теста: 5.9j–5.9m), сборка Editor Succeeded. Формат `ExoVehTrace`, QA-хуки и индекс кресла (13) не менялись.

## 1. Опрокидывание на склонах + обзор из кресла (QA §1, §5)
Причины: (a) демо-ровер был построен на 16 батареях в 2 яруса **вокруг кресла** — ЦМ ~2.9 м над землёй при колее 2 м (порог опрокидывания ~0.33 g) и батареи в переднем ряду полностью загораживали обзор; (b) не было стабилизации крена/тангажа относительно рельефа; (c) подвеска слишком мягкая на боковой перенос; (d) распределение статической нагрузки по колёсам использовалось как индивидуальный лимит тяги (переднее колесо почти разгружалось и теряло тягу).
Исправлено:
* **Новая компоновка QA-ровера** (`QaVehicleBuildTest rover|bumpy|slope|water` и реплика `BuildQaRover` в тестах): 4×`wheel_1x1` боковым креплением на 4 боковые грани пола 3×3 на уровне корпуса — клетки `(-1,1,1)/(3,1,1)/(1,-1,1)/(1,3,1)` (база 4×4 м, колёса заподлицо с бортами); кресло `(1,1,2)` — **индекс блока 13**; 16 батарей (8 кВт сохранены) — **позади кресла** (задний ряд x=0, 3 колонки × 4 яруса z=2..5 = 12) и по бокам от кресла (1,0)/(1,2) z=2..3 = 4; **передняя колонка x=2 пуста — обзор вперёд открыт**. Спавн: колёса в клетке z=1 с дефолтным RH 0.45 → контактная плоскость на 55 см ниже низа клетки, поэтому `OriginZ = terrain − 55` (для tracked спавн по низу клетки: +0; hauler: +45).
* **Стабилизатор кузова параллельно рельефу** (`TerrainAlignStiffness 35 s⁻²`, `TerrainAlignDamping 8/s`, только при опоре ≥0.3 W или контакте корпуса): активные «анти-крен/анти-тангаж» — тело удерживается вдоль нормали рельефа под колёсами, не давая крениться/задираться на склоне и кочках (не аркадное принуждение к горизонту — на склоне 30% ровер стоит с креном ~17.8°, upZ 0.952).
* **Анти-крен тормозов**: `SafeBrakeN` использует реальный рычаг от ЦМ до передней оси (`BrakeLeverCm`, для ровера 2.46 м) и `HcgCm`; для QA-ровера это ~0.68 W (≈0.65 g до MuLim), торможение с 20 км/ч на спуске 15% — 3.40 м/с², остановка 1.53 с, удержание 0 см.
* **Анти-вилли** (колёса): порог 9°..20° относительного (кузов − рельеф) задирания носа, сила ≤ `0.38·W/N·(1−Buoy/W)·TC` по **средней** статической нагрузке колеса (не по индивидуальной — переднее колесо заднецентрованного ровера больше не теряет тягу); в паре со стабилизатором ровер уверенно едет в гору без опрокидывания.
* **Фрикционный резерв 15%**: продольная сила колеса ≤ 0.85·μ·N (эллипс трения), боковое сцепление не обнуляется при торможении/тяге — ровер не сползает боком при остановке на кочках (drift после остановки 0.00 см).
* **`MinMotorSpeedMS` 1.0 → 0.3 м/с** (низшая передача): низкоскоростная тяга ограничена мощностью, а не искусственным полом 1 м/с — 8-кВт банк теперь тянет 30% склон (по мощности предел: 30% × 5 т на 5 км/ч требует ~17 кВт; с 16 батареями ровер едет вверх ~1.5–2 км/ч).

Цифры (headless, `Veh59 QA slope`): 30% поперёк — 5 с: upZ 0.952, 4 контакта, дрейф 0.0 см; 30% вдоль — удержание 0.0 см, под газом 179 см вверх за 6 с, пик 1.56 км/ч, upZ ≥ 0.951, 4 контакта; W+A на ровном/20% склоне: min upZ 1.000 / 0.978; QA-ровер по буграм: 15.0 м, 9.2 км/ч, upZ min 0.995, tilt 5.9°, контакты 98%, макс. подъём над опорой 15.9 см; тормоз — стоп 0.00 км/ч, дрейф 0.00 см.
Демо `slope` использует ту же стабильную компоновку и спавн по нормали (origin = terrain − 55).

## 2. Танк на склонах и на ходу (QA §2)
Причины: (a) демо-танк имел 5-м гусеницы в клетках x=0 (под задней частью 5-м корпуса) — центр контакта на 1.75 м позади ЦМ: боковые силы на склоне создавали рыскающий момент (танк съезжал/доворачивал вниз), а руление тратилось на борьбу с ним; (b) продольные силы треков ограничивались индивидуальной загрузкой (на косогоре неравные тяги → паразитный момент); (c) на 19–20 км/ч (лимит 20) внешняя гусеница в повороте превышала лимит → отсечка тяги → руление пропадало; (d) боковое сопротивление скольжению гусениц (C_alpha 25) на скорости полностью блокировало разворот; (e) не было удержания от сползания при нейтральном развороте.
Исправлено:
* **Демо-танк**: гусеницы по центру корпуса — клетки `(2,0,0)/(2,2,0)` (лента 5 м, контакт x 63..437 вокруг ЦМ x≈247). Headless-реплика `BuildTrackedCentred`; старый `BuildTracked` оставлен для legacy-тестов.
* **Симметрия тяги**: обе гусеницы ограничиваются средней нагрузкой треков (`TrackSymNrm`), равные команды → равные силы независимо от крена/косогора.
* **Остаточное статическое удержание** (`TrackResidualHoldGrip 0.9`): при тяге/развороте свободная часть сцепления гасит внешний (гравитационный) дрейф вдоль курса; на нейтральном развороте танк не сползает; при движении не тормозит команду (используется `VLongExt` от FExt, а не полная скорость).
* **Боковые силы гусениц**: плечо продольного смещения трека исключено из момента рыскания (лента распределена по длине) — нет паразитного доворота на косогоре; при рулении (`|Steer|`) сопротивление скольжению гусениц снижается (`TurnScrub = 1 − 0.94·smoothstep(|steer|/0.2)`) — скид-стир реально поворачивает.
* **Лимитер для гусениц**: скорость лимита считается по корпусу (`V·d`), не по контактной скорости внешней гусеницы; без taper-множителя (выше лимита — отсечка + удерживающее трение).
* **Усилитель рулевого привода танка**: при `|Steer|` тяга ×`(1 + 1.6·|Steer|)` до ограничения по средней нагрузке (поворот на месте/дифференциал получает 2.6× момента).
* **Стабилизатор курса**: при нейтральном руле доп. демпфирование рыскания `TrackStraightYawDamping 3.5/s` (нет ухода с курса при разгоне, дрейф 1.3° за 3 с на 15% косогоре); `TrackSteerSpeedFalloffPerKmh 0.01` (руление сохраняется на скорости).

Цифры: pivot в покое (тест-локальные 1.2 кВт / 3 кВт): −65.8° / −164.5° за 2 с, дрейф 0.0 см; на 20% косогоре (2 кВт/трек = 4 кВт банк): **−70.2° за 2 с**, дрейф 0.0 см, upZ 0.968, 2 контакта; прямой разгон 15% косогор: yaw −1.3° за 3 с, 17.3 км/ч; **поворот на ходу: −14.9°/с на 20 км/ч** (на 15 км/ч ~15°/с; на ровном: −104° за 3 с, 20 км/ч); торможение 20→0 без увода.

## 3. Вода: руление, дифферент, скорость (QA §3)
Причины: гребельная тяга прикладывалась на уровне контакта колёс (ниже ЦМ) → сильный дифферентующий момент и «клевок»/капотирование под газом; не было стабилизации киля; у колёс не было рулевого момента (тяга вдоль курса без дифферента); запрос мощности на греблю не заявлялся в энергосеть (на плаву запрашивался только idle).
Исправлено:
* **Тяга в воде** прикладывается на высоте ЦМ с горизонтальным плечом от ЦМ до юнита (`Pw = ComW + horizontal(UnitPos − ComW)`): момент рыскания есть, дифферентующего момента нет.
* **Руление на плаву для колёс**: дифференциал гребли левых/правых колёс `WaterCmd = Throttle ± Steer·0.80` (как у гусениц) — плавучий ровер разворачивается на месте/на ходу.
* **Мощность гребли**: `O.PaddleReqW = Pmax·|WaterCmd|·SubW·FreeWaterW` включается в `RequestedPowerW` — энергосеть реально питает греблю на плаву (раньше только idle).
* **Киль/стабилизация**: `WaterKeelStiffness 25·SubFrac` (возвращающий момент к мировой вертикали) + `WaterKeelDamping 7·SubFrac` к угловому демпфированию; квадратичное угловое сопротивление ×1.5.
* **Гидродинамика**: `VehicleWaterDragScale 0.22` (блоки-каркасы/колёса, не сплошные короба: линейное+квадратичное сопротивление ExoDyn масштабируется), `PaddleEfficiency 0.75`, `PaddleMaxWeightFrac 0.18` на юнит (×0.25 при сцеплении с грунтом).
Цифры (`Veh59 water swim`): газ 5 с — **132.6 см/с** (1.33 м/с), пройдено 5.88 м, upZ 1.000 на всём пути, max pitch 0.0°; руль 2 с — **Δyaw −33.5°**; плавучий дрейф/осадка стабильны (subFrac 0.142 при ожидаемом 0.139, |v|=0); мелководье 30 см: 14.4 м, 16.5 км/ч, 100% кадров 4 контакта; выход на берег X 64 м, upZ 1.0.

## 4. Тормоз на спуске и камень на дне (QA §4)
* Тормоз: реальный рычаг `BrakeLeverCm` (см. §1) — с 20 км/ч на спуске 15%: **3.40 м/с²**, стоп за **1.53 с**, удержание (AutoHold/тормоз) 0.00 см. На ровном старая проверка 36 км/ч → стоп < 5 с сохранена.
* Камень на дне: `stone`-вариант = 3×3×7 каменный монолит (69.6 т) на 4 боковых колёсах + 8 батарей сверху (8 кВт? 4 кВт: 8×500 Вт) — тонет (buoyancy 68 м³ < масса), ложится на дно (Z −460 при дне −500) и **едет по дну 3.4 км/ч (249 см за 4 с)**. Это не скоростной транспорт, а тяжёлый монолит; движение медленное из-за остаточного веса ~2.4 т и сопротивления воды.

## 5. Прочее (QA §6)
* **Выбег**: `RollingResistance 0.06` + плавное включение AutoHold ниже 2 км/ч (`AutoHoldSpeedKmh 2.0`, вес `1 − smoothstep(|v|/2)`): с 7.6 км/ч до < 0.5 км/ч за **3.87 с**, затем удержание (0.00 см). Тормоз Space — сильный (см. §4).
* **Увод гусеничной при steer=0**: симметрия тяги + `TrackStraightYawDamping` + удаление момента от продольного смещения ленты → −1.3° за 3 с на 15% косогоре, −2.3° на ровном за разгон.
* **Кадр 0.18 с в trace** — внешний hitch (фокус окна/ОС); в трассе по-прежнему каждый вызов Tick, `ExoVehTrace:` формат без изменений.

## 6. Новые headless-тесты Stage 5.9.1 (`ExoVeh::SelfTests`, +4 проверки → 904)
* **5.9j QA rover slopes**: 30% поперёк (5 с: upZ>0.9, ≥3 контакта, дрейф<20 см), 30% вдоль (удержание <15 см; под газом >60 см вверх, пик >0.5 км/ч, upZ>0.85, ≥3 контакта), W+A на ровном и 20% склоне (upZ>0.85), тормоз с 20 км/ч на спуске 15% (≥1.5 м/с², стоп <3.5 с, удержание <5 см).
* **5.9k tank slopes**: pivot на 20% косогоре ≥30°/2 с (факт −70.2°), дрейф <80 см, upZ>0.9, 2 контакта; прямой разгон 15% косогор: |yaw|<15° (факт −1.3°), >5 км/ч (17.3); поворот на ходу: ≤−12°/с (факт −14.9°/с) на >5 км/ч.
* **5.9l floating rover**: газ 5 с → ≥1 м/с (факт 1.33 м/с), |pitch|<15° (факт 0.0°), upZ>0.95; руль 2 с → Δyaw ≤ −20° (факт −33.5°).
* **5.9m coast-down**: 7.6 км/ч → <0.5 км/ч за 2–5 с (факт 3.87 с), удержание <2 см.

Обновлены ожидания существующих тестов: 5.9i (новая компоновка QA-ровера, спавн Z −55, порог «в воздухе» +65.5 см), тест мощности (низшая передача 0.3 м/с: запрос на отдыхе — grip-limited 4054 Н → idle+Pmax; на половине газа 1192 Вт), `ApplyDefaultSettings` без изменений (2.0 кВт колесо / 2.0 кВт трек 1×5).

## 7. Изменённые константы (итоговые)
`MinMotorSpeedMS 0.3`, `RollingResistance 0.06`, `AutoHoldSpeedKmh 2.0`, `WheelDriveLoadCapFactor 0.38`, анти-вилли 9°..20°, `WheelSteerSpeedFalloffPerKmh 0.12`, `TrackSteerSpeedFalloffPerKmh 0.01`, `TrackResidualHoldGrip 0.9`, `TrackStraightYawDamping 3.5`, `TerrainAlignStiffness 35` / `TerrainAlignDamping 8`, `WaterKeelStiffness 25` / `WaterKeelDamping 7`, `PaddleEfficiency 0.75`, `PaddleMaxWeightFrac 0.18`, `PaddleSteerDiff 0.8`, `VehicleWaterDragScale 0.22`, `BrakeStabilityFactor 0.65`, `MaxBumpStopLoadFactor 3.0` (tanh), `HullFrictionMu 0.6`.

## 8. Остаётся непроверенным вживую (для повторного прогона VEH-QA)
* Живые сценарии QA после этих правок не перезапускались этим агентом (Editor/headless только): проверить seat-тест W 1.1 с + A 0.8 с на новом ровере (ожидается без опрокидывания, W+A стабилен), `slope` sid (та же компоновка/спавн), `tracked` (гусеницы по центру, клетки x=2), `water` (тяга 1.3 м/с, руление −30°/2 с, без клевка), тормоз на спуске, `stone` на дне (~1–3 км/ч), обзор из кресла (передняя колонка пуста), выбег ~3.9 с, увод танка.
* Ограничение физики мощности: 30% подъём на 5 км/ч для 5-тонного ровера требует ~17 кВт; 16 батарей дают 8 кВт → устойчивый подъём ~1.5–2 км/ч. Для более быстрого подъёма нужно больше батарей/генераторов или уменьшить массу (меньше батарей/блоков).

---

# Stage 5.9.2 — последний FAIL живого QA (`slope`): пропорциональное распределение мощности приводам

Повторный live QA: **57 PASS / 1 FAIL** — единственный FAIL: демо `slope` (QA-ровер на склоне ~30%, диагональ): стоит устойчиво (upZ 0.936, 4/4 контакта, не переворачивается, тормоз держит), но под газом 1 почти не едет: скорость −0.5…0.0…−0.7 км/ч, путь 36 см, yaw 3→18.6°, мощность 6.6–8.0 кВт. Мелочи: разгон на ровном 4.9 км/ч вместо 8.1; вода покачивается ±7 см ~1 с после спавна.

## Причина (найдена и воспроизведена headless через реальную энергосеть)
`ExoPowerNetwork.cpp`, шаг **3c**: потребители обслуживались в порядке индексов блоков по принципу «всё или ничего» ДО шага 3c-bis (частичное питание приводов). У демо-ровера 4 колеса по 2.0 кВт (+ idle 64 Вт) → суммарный запрос ~8.05–8.26 кВт при банке 16×`battery_large` = 8.0 кВт. Первые три колеса получали полную мощность, **четвёртое (правое) — остаток ~0–100 Вт**: 3-колёсный асимметричный привод → рыскание (yaw 3→18.6°), нехватка тяги на 30% склоне (3 колеса < гравитационной составляющей 14.5 кН) → сползание, при изменении загрузки переднего колеса запрос падал ниже 8 кВт → все 4 колеса получали питание → рывок вперёд → запрос снова > 8 кВт → отключение 4-го колеса → автоколебания (−0.5…0…−0.7 км/ч). Тот же механизм тормозил разгон на ровном (3 колеса + отсечка → 4.9 км/ч вместо ~9.5).

## Исправление
* **`Construction/ExoPowerNetwork.cpp`** (минимальная точечная правка в шаге 3c, 3c-bis; единственный файл вне «своих»): приводы (колёса/гусеницы) пропускаются в all-or-nothing цикле 3c (как свет) и **все вместе** обслуживаются в 3c-bis **пропорционально запросу** (water-filling): `P_i = min(Remaining, ΣVehDemand)·Demand_i/ΣVehDemand`. Равные колёса получают равные ватты при любом дефиците → симметрия тяги сохраняется, последние по индексу юниты не голодают. Машины по-прежнему all-or-nothing; свет получает остаток в 3c-ter. Существующие power-тесты (500 Вт батареи, e5/j4 и т.п.) не затронуты (905/0).
* **Вода, спавн-покачивание**: добавлено вертикальное (heave) демпфирование `V.Z /= 1 + 1.5·SubFrac·h` в водном шаге — колебания после падения в воду затухают быстрее (осадка/стабильность/скорость плавания не изменились: 132.6 см/с, руление −33.5°/2 с, pitch 0°).

## Headless-реплика QA `slope` (новый тест 5.9n → 905 проверок)
Точная реплика `QaVehicleBuildTest slope`: `BuildQaRover` (4 колеса на боковых гранях пола 3×3, кресло блок 13, 16 батарей в корме/по бокам) в точке `(0,0)` с `OriginZ = terrain(0,0) − 55`, 16 предзаряженных `battery_large`, **реальная энергосеть** `ExoPower::TickStructure` 10 Гц + `StepVehiclePhysics` 120/60 Гц (без принудительного `InPowerW`), парковочный тормоз 2 с, затем газ 1 → 6 с:
* вдоль градиента (30% по +X): **+202 см вверх**, пик **1.61 км/ч**, upZ ≥ 0.951, 4 контакта, yaw 0.0°;
* диагональ 45° (30% по диагонали, как QA `slope`): **+246 см вверх**, пик **2.68 км/ч**, upZ ≥ 0.950, 4 контакта, yaw −1.4°;
* ровная поверхность: **5.2 км/ч за 1 с, 9.5 км/ч за 3 с**, upZ 1.000, каждый привод получает ≥ 2000 Вт (пропорциональное деление 8 кВт банка).
Порог теста: ≥ 100 см вверх вдоль и по диагонали, пик > 0.8 км/ч, upZ > 0.88, ≥ 3 контактов, |yaw| < 20°, разгон > 5 км/ч за 1 с, все колёса > 1 кВт.

### Про энергетический предел 30% подъёма
С 16 батареями (8 кВт) и массой 4.985 т установившаяся скорость вверх по 30% склону физически ограничена мощностью: `v = P·η / (m·g·sin θ) = 8000·0.85 / (4985·9.81·0.287) ≈ 0.48 м/с ≈ 1.7 км/ч` (вдоль градиента; headless 1.61 км/ч). По диагонали к градиенту продольная составляющая сопротивления меньше — 2.7 км/ч. Для 3–5 км/ч на 30% нужно ~12–17 кВт (например, больше батарей/генераторов, либо меньшая масса, либо поднять `MaxDischargeW` у `battery_large` в реестре — вне физики транспорта); с текущим балансом блоков ровер уверенно и устойчиво трогается и едет вверх без сползания/рыскания/опрокидывания. Все ранее достигнутые показатели сохранены: плавность (60 Гц jerk 0.037/0.0024 км/ч, 0 sign flips), анти-опрокидывание (30% поперёк upZ 0.952, дрейф 0), тормоз на спуске 15% (3.40 м/с², стоп 1.53 с, удержание 0), танк (pivot −65.8°/−70.2° на склоне, поворот −14.9°/с), вода (132.6 см/с, −33.5°/2 с), камень на дне (3.4 км/ч), выбег 3.87 с, хуки/формат trace/индекс кресла 13 без изменений.

---

# Stage 5.9.3 — террасированный склон + крен (`slope` live QA, финальный фикс)

Подтверждающий live QA (после 5.9.2) снова дал 57 PASS / 1 FAIL — только `slope` под газом на реальном рельефе у `(-35700, 19300)`: pitch 19.1–20.7° (≈35–38%), roll −7.8°, **террасированный воксельный** рельеф (ступени 25 см), за 6.2 с газа сползание/топтание на месте, yaw 3→18.5° при steer=0 (за 14.6 с +33°), итог +14 см; стоянка PASS.

## Причины (подтверждено headless-репликой)
1. **Распределение мощности (исправлено в 5.9.2)**: до пропорционального деления (water-filling в `ExoPowerNetwork.cpp`, 3c-bis) 4-е колесо при запросе ~8.05–8.26 кВт от банка 8 кВт получало ~0 Вт → асимметричный 3-колёсный привод, рыскание и срыв на склоне. После 5.9.2 остались пункты 2–4 (террасы/крен/стабилизация курса).
2. **Ступени 25 см + крен/тангаж**: порог подъёма колеса `ClimbLim = 0.6·R = 30 см`; на крене −8° и тангаже 20° разница высот между пробами (центр/фронт/бока) превышала 30 см → включался **wall-block** (горизонтальная блокирующая сила) на 25-см террасе → ровер упирался в ступень, сползал и доворачивал от асимметричного упора.
3. **Тяга на низкой скорости**: `WheelDriveLoadCapFactor 0.38` давал суммарно ~16.5 кН (с учётом лёгкого переднего колеса), при гравитационной составляющей ~16.1 кН на 35% — запаса на ступени не было; `MinMotorSpeedMS 0.3` ограничивал силу на трогании.
4. **Рыскание при steer=0**: у колёс не было стабилизатора курса (только 0.5/с yaw damping) — асимметричный упор в ступени/крен/разная загрузка колёс медленно доворачивали ровер; на стоянке с тормозом паразитный момент (одно разгруженное колесо на пределе сцепления) давал ~0.9°/с рыскания вокруг ЦМ (дрейф origin ~6 см/2 с).

## Исправления
* **`ExoVehiclePhysics.h`**: `WheelClimbFracOfRadius 0.60 → 0.90` (1×1 колесо R=50: подъём ступеней до 45 см — террасы 25–30 см под креном/тангажом берутся плавно; стена 100 см по-прежнему блокируется: 100 > 45); `WheelDriveLoadCapFactor 0.38 → 0.55` (0.55 W/N на колесо — ниже порога вилли на ровном 0.66 W/N, анти-вилли TC 9°..20° + стабилизатор не дают задрать нос); `MinMotorSpeedMS 0.3 → 0.2` (сильнее creep-толчок на трогании/ступенях; запрос мощности ограничен `Pmax`); новый `WheelStraightYawDamping = 10.0` (1/с).
* **`ExoVehiclePhysicsExt.cpp`**:
  * стабилизатор курса для колёс: при `|Steer| < 0.05` доп. демпфирование рыскания 10/с; при `|v| < 2.5 км/ч` и нейтральном руле — 40/с (LowSpeedYawHold): асимметрия ступеней/крена не уводит ровер (yaw −0.1° на террасах за 8 с вверх);
  * рампа wall-block мягче (`0.5·ClimbLim`), с новым порогом 45 см террасы 25 см её не достигают;
  * **сон на удержании** (`bHeldRest`): при нейтральных входах, скорости < 1 см/с, тормозе или авто-удержании и |ω| < 4°/с ровер засыпает через 50 мс даже при малом паразитном моменте рыскания от неравной загрузки колёс — стоянка с тормозом на кочках/склоне: дрейф 0.00 см (было 5.8 см);
  * вертикальное heave-демпфирование на воде (из 5.9.2).
* **`ExoPowerNetwork.cpp`** (из 5.9.2, первопричина рыскания/топтания): все приводы делят остаток мощности пропорционально запросу.

## Новый тест 5.9o «terraced slope» (итого 906 проверок, 0 ошибок)
Точная синтетика QA-рельефа: `H = 0.25·floor((0.35·X + 0.1405·Y)/0.25)` — средний уклон 35% (pitch 19.3°) + поперечный крен 8° (0.1405), ступени 25 см каждые ~71 см; вариант по диагонали 45° (`U=(X+Y)/√2`, `V=(−X+Y)/√2`). QA-ровер (`BuildQaRover`, 16 предзаряженных батарей, реальная энергосеть `ExoPower::TickStructure` 10 Гц, 8 кВт), спавн `OriginZ = terrain(0,0) − 55`, парковочный тормоз 2 с (+2 с стоянка), затем газ 1 → 8 с:
| Вариант | Вверх | Средняя | Пик | Откат | Yaw | min upZ | Контакты | Стоянка |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Вдоль X (35% + крен 8°) | **+243 см** | 1.09 км/ч | 1.44 км/ч | 1.0 см | −0.1° | 0.924 | 4/4 | 0.0 см |
| Диагональ 45° | **+258 см** | 1.16 км/ч | 3.66 км/ч* | 0.0 см | −0.9° | 0.925 | 4/4 | 0.0 см |
| Гладкий 30% вдоль / диагональ (5.9n) | +236 / +250 см | — | 1.67 / 2.42 км/ч | — | 0.0 / −0.1° | 0.949 / 0.950 | 4/4 | — |
| Ровная, 8 кВт (5.9n) | 5.2 км/ч за 1 с, **9.6 км/ч за 3 с** | | | | | | | |
*пик на диагонали — кратковременный подброс скорости на сходе со ступени; средняя 1.16 км/ч.
min upZ 0.924 = cos(20.7°)=0.935 (выравнивание по нормали рельефа) минус ~1.5° просадки подвески — не опрокидывание. Порог теста: ≥ 80 см вверх, avg > 0.4 км/ч, peak > 1.0 км/ч, откат < 15 см, |yaw| < 8°, upZ > 0.90, ≥ 3/4 контактов, стоянка < 3 см.

## Регрессии — проверено, всё зелёное (906/0)
* Ровер по 16-см буграм (5.9i): 22.3 м, 10.7 км/ч, upZ 0.997, контакты 100%, tilt 4.4°, тормоз стоп 0.00 км/ч, дрейф 0.00 см (окно торможения теста увеличено до 6 с — на новой тяге 0.55 W/N ровер успевает разогнаться сильнее).
* Плавность: 60 Гц straight jerk 0.054 / 0.0026 км/ч, 0 sign flips, drift 0.
* 30% поперёк: upZ 0.952, дрейф 0; тормоз на спуске 15%: 3.40 м/с², стоп 1.53 с, удержание 0.00 см.
* Танк: pivot −65.8° (2 с), на 20% склоне −71.3°, прямой ход −1.1°/3 с, поворот −15.0°/с на 20 км/ч.
* Вода: 132.6 см/с, −33.5°/2 с, pitch 0; осадка 0.142 (ож. 0.139); камень на дне 3.4 км/ч; выбег 3.87 с.
* Ступень 25 см берётся, стена 100 см блокируется (max X −267, скорость сброшена).

## Замечание об энергетическом пределе
На 35% склоне (sin 20.7° = 0.354) с 8 кВт и массой 4.985 т предельная установившаяся скорость `v = 8000·0.85 / (4985·9.81·0.354) ≈ 0.39 м/с ≈ 1.4 км/ч` — headless пик вдоль 1.44 км/ч точно у предела; средняя 1.09–1.16 км/ч с учётом ступеней. Для 3–5 км/ч на 35% нужно ~20–25 кВт (больше батарей/генераторов или меньше масса / выше `MaxDischargeW` `battery_large` в реестре). С текущим балансом ровер уверенно и устойчиво ползёт вверх по террасам без сползания, рыскания и опрокидывания.

---

# Stage 5.9.4 — RideHeight гусениц, yaw-крепление колёс/гусениц, контакт колёс/роликов с рельефом (круг на heightfield)

## Причины
1. **Гусеницы игнорировали RideHeight**: рама гусеницы (`SM_Con_trackframe_*`) рисовалась статичным ISM-инстансом в `SyncFromStructure`, а полотна/ролики/звёздочка/ленивец в `BuildTrackInstance` / `UpdateVehicleDynamicTransforms` строились от `CellLocalCm` без сдвига; физика же уже опускала плоскость контакта (`TrackRollerLocal` z = `CellMin.Z − RideHeight`). Теперь рама — динамический инстанс (`FrameIsm/FrameIndex` в `FExoTrackInstance`) и весь узел (рама + бельт + ролики + звёздочка + ленивец) сдвигается по Z на `−RideHeightBlocks·100` см (как колёса в `ComputeWheelTransform`), RideHeight входит в ключ пересчёта кадра (`LastRideHeightBlocks`), статичный инстанс рамы в `SyncFromStructure` пропускается для полных гусениц с существующим мешем рамы (фолбэк при отсутствии меша сохранён).
2. **Крепление «на 2 блока от постройки» при повороте**: `ExoGrid::VehicleSideMountCell/FromAim` считали клетку по НЕповёрнутому footprint (`VehicleSizeCells`: длина 5/9/16 по X, ширина 1/2/3 по Y), а визуал/коллизия (`ExoStructureActor`, `ExoStructureOps::MakeBlockFootprint`, `PivotAboutCentre`) поворачивают footprint вокруг центра коробки клетки на четверть оборота (`VehicleYawQuat`, seat default yaw + user rotation). При yaw 90/270 длина/ширина меняются местами, и занятые клетки уезжают от посадочной клетки на ~полдлины → зазор/нахлёст на корпус. Добавлены `VehicleSideMountCellYawed/FromAimYawed` (учитывают `YawSteps`), `ExoBuildComponent` (ghost/IsCellFree) и `ExoConstructionSubsystem::HandlePlaceBlock` (26-соседство по реальному rotated footprint) используют один и тот же повёрнутый footprint; старые сейвы (Cell/LocalRot) работают как раньше.
3. **Колёса/ролики «мостили» ямы/траншеи**: контакт брал 5 сэмплов и `Heff = median(H) + min(max(H) − median(H), ClimbLim)`; для ямы median уходил в дно/край и колесо не опускалось по геометрии, латеральные суб-контакты роликов держали гусеницу за кромки. Заменено на опору **жёсткого круга радиуса R на heightfield**: для смещения `a` вдоль направления качения (и поперечных полос `b`) эффективная высота земли `H(a,b) − sag(a)`, `sag(a) = R − sqrt(R² − a²)`; `Heff = max` по патчу (поперечный линейный тренд снят для колёс, чтобы не поднимать колесо на ровном поперечном склоне). Для ровного грунта `Heff = H`; для ямы шириной `w ≤ 2R` опускание `R − sqrt(R² − (w/2)²)`; при `w → 2R`/шире колесо проваливается на дно. Подъём на ступень ограничен `ClimbLim` (колесо `0.9R`, ролик `TrackClimbCm`), стена выше лимита по-прежнему блокируется (wall-force). Ролики гусеницы — каждый круг радиуса 24 см (33 сэмпла: 3 полосы × 11 продольных), суб-контакты по полосам: провалившийся в яму ролик теряет контакт/уходит в `RollerTravelCm = −50`, соседние держат. Подвеска колеса при провале уходит в полный droop (`Travel = −0.25D`), визуальный кламп в `ComputeWheelTransform` приведён к физическому диапазону (`−WheelMaxDroopFrac·D .. +WheelMaxCompressionFrac·D`), кламп роликов в акторе расширен до `−40..+36`.

## Физика/формулы
- Колесо: `samples = 3 лат. полосы (±min(0.30D,90), 0) × 21 продольных смещений {0, ±0.08R … ±0.99R}`; `Heff = Hcentre + max((H − Hcentre − gLat·b) − sag(a))`; `Pen = Heff − (NeutralZ − R)`; `Travel = clamp(Pen, −MaxDroop, +MaxComp)`; при `Pen < −MaxDroop` контакт теряется (колесо висит в воздухе). Нормаль — по градиенту (центр ±0.42R, лат. ±LatHalf), сила вдоль нормали, как в 5.9.
- Ролик: круг R=24 см, 3 полосы × 11 смещений {0, ±0.18R … ±0.97R}, порог `TrackClimbCm=28`, `TrackCrossClampCm=35`.
- Публичный `ExoVeh::ComputeCircleTerrainSupportCm(R, Terrain, X, Y, DirX, DirY, Out)` — та же формула для тестов/UI.
- Корпус: PGS-контакт днища (нижние точки нижнего слоя) опускает машину в траншею/яму до упора корпусом/колёсами; ровер и танк в тестах реально проваливаются (см. цифры).

## Изменённые файлы
- `Construction/ExoStructureActor.cpp/.h`: динамическая рама гусеницы (`FExoTrackInstance::FrameIsm/FrameIndex/LastRideHeightBlocks`), `ComputeTrackFrameTransform`, сдвиг `−RideHeight·100` для бельта/роликов/звёздочки/ленивца, ключ кадра по RideHeight, пропуск статичной рамы для полных гусениц, визуальный кламп колеса = физическому, кламп роликов −40..+36.
- `Construction/ExoGridMath.cpp/.h`: `VehicleSideMountCellYawed`, `VehicleSideMountFromAimYawed`; тест «Stage 5.9.4 vehicles: yaw-aware side mount» (6 размеров × 4 yaw × 4 стороны = 96 кейсов: rotated footprint = side-mount геометрия, flush 0 зазор, треки на клетку ниже, колёса по центру, 1×5 yaw 90 → cell (9,20,29)/footprint (11,18,29)).
- `Stage4/ExoBuildComponent.cpp`: ghost/mount/occupancy по yawed-клетке и rotated footprint.
- `Construction/ExoConstructionSubsystem.cpp`: vehicle-mount обход по rotated footprint (`PlacementFootprint`), а не по неповёрнутому боксу.
- `Construction/ExoVehiclePhysicsExt.cpp/.h`, `ExoVehiclePhysics.h`: круговая контактная геометрия колеса/ролика, `ComputeCircleTerrainSupportCm`.
- `Construction/ExoVehiclePhysics.cpp`: тесты 5.9p–5.9t.

## Тесты/цифры (headless `ExoSelfTest`, сборка Succeeded; итого 971 проверка)
Наши новые/изменённые проверки — все PASS; из 971 проверки на момент прогона не прошли только 2 чужих теста других агентов (BLOCK-GEN `blockmerge` и MECH-JOINTS `Stage 6.0 joints` — их файлы в работе), все vehicle-тесты 5.6–5.9.3 зелёные без изменений:
- **5.9p RideHeight гусениц (физика)**: restZ(0) = −43.3, restZ(+0.5) = +4.3, restZ(+1.0) = +53.1 → dZ +47.6 / +96.4 см (сдвиг контактной плоскости; разница с 50/100 — изменение осадки роликов на ~1.8 см), travel 26.7 / 28.5 см, 2/2 контакта, upZ 0.9976.
- **5.9q круг на heightfield** (`R=50`): flat 0.00; яма w=50 → опускание 7.92 см (формула 6.70; дискретизация 0.54R-сэмпла), w=95 → 34.39 см = формуле 34.41; w=100 (=2R) и w=200 → проваливается на дно (−300 см). 3×3 колесо `R=150`, щель 25/50 см → опускание 2.45 / 2.45 см (геометрия 0.52/2.08).
- **5.9r ровер в траншею** (ширина 1.5 м, глубина 2 м, поперёк пути, газ 7 с): CoM Z покоя 176.6 → минимум 19.9 (Δ = 156.7 см вниз), nose-down pitch до 55.0°, контакты перераспределяются (max 4, финал 2 — висит на задних колёсах/носе в траншее), upZ_min 0.574 (без переворота, кламп 55°), финал устойчив (settle 4.3 см за 1 с, speed 2.8 см/с), конечная OriginZ 48.6.
- **5.9s широкая яма** (4×4 м, глубина 2 м, ровер стоит над ней): CoM 176.6 → −23.6 (Δ = 200.2 см = глубина), 4/4 колеса на дне, upZ 1.0000.
- **5.9t танк в траншею** (1.8 м × 2 м, `BuildTracked` 1×5, старт X=40): передние ролики уходят в полный droop (`RollerTravelCm = −50`), pitch nose-down до 40.5°, CoM Δ=23.6 см, upZ_min 0.760, финал — устойчиво застрял, опираясь носом корпуса на дальний край (settle 0.06 см за 1 с, speed 2.8 см/с, контактов траков 0 — держит PGS корпуса).
- Регрессии 5.6–5.9.3: ровный разгон 5.2/9.6 км/ч@1/3 с (peak 34.13 км/ч, jerk 0.054/0.0026), бугры 3.55/4 контактов 10.7 км/ч, 30% склон upZ 0.949 climb 1.63 км/ч, террасы +243/+258 см, вода 132.6 см/с / −33.5°/2 с, тормоз 3.40 м/с² стоп 1.53 с, выбег 3.87 с, танк pivot −71.3° — без изменений.

## Не проверено
- Оконный/игровой прогон не выполнялся (только Editor build + headless `ExoSelfTest`): визуальный сдвиг рамы и бельта гусеницы при изменении RideHeight в пилот-панели, вид/позиционирование ghost-превью повёрнутых колёс/гусениц и проваливание машины в реальной траншее с водой на игровом рельефе — требуют ручной проверки в окне. Чужие FAIL (blockmerge/joints) на момент прогона принадлежат параллельным агентам.
