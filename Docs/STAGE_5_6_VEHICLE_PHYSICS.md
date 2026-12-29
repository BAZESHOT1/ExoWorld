# ExoWorld Stage 5.6 — Vehicle Physics (wheels, tracks, power, requests, persistence, QA, selftests)

Agent VEH-PHYSICS. Contract types: `Construction/ExoVehicleTypes.h` / `ExoConstructionTypes.h` (unchanged).
Implementation: `Construction/ExoVehiclePhysics.h/.cpp`, vehicle branches in `ExoConstructionSubsystem.h/.cpp`,
`ExoPowerNetwork.cpp`, `ExoConstructionPersistence.cpp`.

## 1. Model overview

`ExoVeh::StepVehiclePhysics(S, Dt, TerrainHeightAt, PreferredSeatBlockIndex)` is one deterministic tick (called by
`TickDynamics` at 10 Hz, `Dt = 0.1 s`) on an `FExoStructure` that owns at least one **complete** wheel/track block.
It runs `SubstepsPerStep = 3` semi-implicit Euler substeps of `h = Dt / 3` (33 ms). Everything is done in world cm / N /
kg / seconds; torques are N·cm about the centre of mass, inertia is diagonal in structure-local axes (kg·cm²).

1. **Refresh** — `ExoVeh::RefreshVehicleBasics`: applies `ApplyDefaultSettings` to vehicle blocks with `Vehicle.bInit == false`,
   rebuilds `UnitCount`, `bHasVehicleParts`, `SeatBlockIndex`, `ForwardLocal` (first complete pilot seat, or the seat of the
   seated driver passed by the subsystem). With zero units `S.Vehicle` is reset to `FExoVehicleState()`.
2. **Mass properties** — `ExoDyn::RecomputeMassProperties(S)` (existing Stage 5.4 code): `TotalMassKg` = block masses +
   inventory masses; `CenterOfMassLocalCm` is mass weighted.
3. **Rigid body** — mass `M = TotalMassKg`; inertia tensor about the CoM: each physical block contributes
   `m/12 * (sy²+sz², sx²+sz², sx²+sy²)` plus the parallel-axis term `m * (r² δ − r rᵀ)` (diagonal approximation in local
   axes, clamped ≥ 1 kg·cm²). Gravity `F = (0, 0, −M·9.81)` N.
4. **Static load distribution** — `ExoVeh::ComputeStaticLoads(S, OutLoadsN)`:
   least-norm statically admissible normal loads per unit `F_i = a + b·f_i + c·l_i` with
   `f_i = dot(p_i − CoM, forwardLocal)`, `l_i = dot(p_i − CoM, leftLocal)`, solved from the 3×3 normal equations
   `ΣF_i = M·g`, `ΣF_i·f_i = 0`, `ΣF_i·l_i = 0` (Cramer). Negatives are clamped to 0 and the result is renormalised to
   `M·g`; collinear / single-unit layouts fall back to equal sharing (`det ≈ 0`).
5. **Springs** — spring rate `k_i = StaticLoad_i / (0.30 · MaxComp_i) · Stiffness` (N/cm):
   * every unit settles at 30 % of its travel when `Stiffness = 1`, independent of layout/mass;
   * `Stiffness` (0.3..3.0) scales `k` linearly → `Stiffness = 2` halves the static compression;
   * force `F = k·c·(1 + NL·(c/MaxComp)²)` for `c ≥ 0`, `F = k·c` for `c < 0` (droop); `NL = Nonlinearity` (default 0.45);
   * damper `C_d = 2·ζ·√(k_SI · m_i)`, `ζ = 0.55`, `m_i = StaticLoad_i / g`; `F_d = −C_d · v_n` (resists compression when
     `v_n < 0` and extension when `v_n > 0`), total normal force `N = max(0, F_s + F_d)`.
6. **Ride height** — `RideHeightBlocks` (in 100 cm blocks) lowers the neutral wheel centre / track contact plane:
   `z_neutral = cellMinZ + R − RideHeightBlocks·100`; positive values hang the wheel lower (chassis sits higher).
7. **Chassis scrape** — after each substep the lowest non-vehicle physical block (world AABB) is tested against the
   terrain (centre + 4 corners, like Stage 5.4): penetration pushes the structure up, zeroes downward velocity and halves
   angular velocity.

### Wheels
* `D = VehicleSizeBlocks · 100 cm` (1×1 → 100, 3×3 → 300, 5×5 → 500; identical on Big and Small grids), `R = D/2`.
* Neutral centre local = `(cellCentre.X, cellCentre.Y, cellMinZ + R − RH·100)`; contact point
  `P = NeutralWorld − vehicleUp·R`.
* Travel `MaxComp = 0.35·D`, `MaxDroop = 0.25·D`; `pen = terrainZ − P.z`; `c = clamp(pen, −MaxDroop, MaxComp)`;
  `pen < −MaxDroop` → airborne (N = 0). `TravelCm = c`, `Compression = clamp(c / MaxComp, 0, 1)`.
* Normal force is applied at `P` along the vehicle up vector; torque `r × F`, `r = P − CoM_world`.

### Tracks
* `L = VehicleSizeBlocks·100 cm` along local X (5/9/16 m), `W = VehicleWidthBlocks·100 cm` along Y, height 100 cm.
* `K = 4 / 6 / 8` rollers for 1×5 / 2×9 / 3×16, spread evenly over `±0.375·L` around the cell centre (X) at
  `z = cellMinZ − RH·100`.
* Each roller is an independent raycast contact with travel `±50 cm` (`pen < −50` → roller airborne), spring rate
  `k_roller = (StaticLoad_track / K) / (0.30 · 50) · Stiffness`, damper with roller mass `m_track / K`. Normal forces are
  applied at each roller → the track conforms to slopes / bumps. `RollerTravelCm[i] = c_i`; `TravelCm` = mean travel,
  `Compression = clamp(TravelCm/50, 0, 1)`, `LoadN = Σ N_i`, traction forces act at the normal-weighted contact centre.
* Steering is differential (no SteerDeg): `side = dot(cellCentre − CoM, leftLocal) ≥ 0` → left track;
  `leftCmd = clamp(throttle + steer·0.85)`, `rightCmd = clamp(throttle − steer·0.85)`, multiplied by the DriveMode sign.
  Note: this is the literal contract mapping (steer +1 → left track faster); a pivot (`throttle 0, steer ±1`) drives the
  tracks in opposite directions.

### Tires (per wheel / per track)
* Rolling direction `d`: seat forward rotated by `SteerDeg` toward the driver's left (`d = fwd·cosθ + left·sinθ`);
  right `s = (−d.y, d.x, 0)`. Tracks use `d = forward`, `s = right`.
* Contact velocity `v_c = v + ω × r`; `v_long = v_c·d`, `v_lat = v_c·s`.
* Grip: `μ_base = clamp(0.85·TirePressure, 0.35, 1.5)` (wheels) or `clamp(0.9·Grip, 0.3, 1.9)` (tracks); traction limit
  `μ_base·N`.
* **Drive**: DriveMode sign 0 auto / 1 forward = +1, 2 reverse = −1, 3 off = 0 (no power request, free wheel). Per unit
  `cmd = throttle · sign` (tracks: differential factor · sign). Motor capability force
  `F_need = |cmd| · min(P_max·η / max(|v_long|, 1 m/s), μ_base·N)` (used for the power request), applied force
  `F_drive = cmd·|cmd|⁻¹ · min(P_avail_drive·η / max(|v_long|, 1), μ_base·N) · |cmd|`, with `η = 0.85`,
  `P_avail_drive = clamp(InPowerW − P_idle, 0, P_max)` (power actually delivered by the network last tick).
  No drive force when `|v_long| > MaxSpeedKmh/3.6` (speed limiter) or `N ≈ 0`.
* **Slip**: `F_want = |cmd|·P_avail_drive·η / max(|v_long|,1)`; excess above `μ_base·N` gives a slip fraction
  `clamp((F_want − μN)/max(μN,100), 0, 1)`; surface speed `v_surf = v_long + sign(cmd)·slip·max(|v_long|, 150 cm/s)`
  → wheelspin telemetry `Slip = (v_surf − v_long)/max(100, |v_long|)` (clamped ±1).
* **Friction / brakes**: brake (`Brake > 0.02`) → `−sign(v_long_body)·0.9·Brake·μ_base·N`; rolling resistance
  `−sign(v_long_body)·0.035·N` when coasting or over the speed limit. Friction is aligned with the predicted **body**
  velocity (`V + F_accum·dt/M`) and clamped to the holding force `|v_long_body|·M/(dt·100)` so static friction never
  reverses the vehicle, holds it on slopes and does not turn suspension pitch rocking into drift. Total longitudinal
  force is clamped to `±μ_base·N`.
* **Lateral**: `F_lat = clamp(−k_lat·v_lat, ±max(0, μ_lat·N − |F_drive|))`, `k_lat = 0.6·m_i/h`,
  `μ_lat = 0.85·μ_base` (wheels) / `1.1·μ_base` (tracks).
* **Wheel spin**: wheel `ω = v_surf / R`, `WheelAngleRad += ω·dt`; track sprocket radius 0.40 m
  (`ω = v_surf / 0.40 m`, `WheelAngleRad` = belt distance / 0.40).

### Steering actuator
Target per wheel from `SteerMode`: 0 auto → steered if `dot(p − CoM, forward) > 0.1·halfLength` (front half along seat
forward) sign +1; 1 always → sign +1; 2 fixed → 0; 3 inverted → front-half rule, sign −1. `target = steerInput ·
MaxSteerDeg · sign`; `SteerDeg` slews at 100°/s toward the target (`Block.VehicleState.SteerDeg`).

### Integration, clamps, sleep
`V += (F/M)·100·h` (cm/s), `Ω_local += I⁻¹·τ_local·h`, angular damping 3.0/s roll & pitch, 1.2/s yaw, light linear
damping 0.02/s. Rotation: `ΔQ = quat(Ω, |Ω|h)` about the CoM, then `Origin += V·h`. Clamps: tilt ≤ 55° from world up
(rotated back about the CoM), `|V| ≤ 40 m/s`, `|Ω| ≤ 300 deg/s`, NaN guard (velocities zeroed, rotation renormalised).
**Rest**: when `|V| < 1 cm/s`, `|Ω| < 0.5 deg/s`, `|throttle| < 0.02`, `|steer| < 0.02`, contact support ≥ 0.6·M·g and
the accumulated force/torque residuals are < 3 % of weight (and weight·100 cm) → integration is skipped and velocities are
zeroed (the state stays at rest, telemetry/power keep updating). All units airborne → free fall at g (checked in selftests).

## 2. Power model

Per unit every tick (also at rest):
* `P_idle = 40 W + 0.012 · DrivePowerKW·1000` (electronics + suspension servos);
* `P_drive_need = clamp(F_need · max(|v_long|, 0.5 m/s) / η, 0, DrivePowerKW·1000)`;
* `P_steer = 150 W · clamp(0.7·|steer| + |SteerDeg|/MaxSteerDeg, 0, 1)` for steering-capable wheels (0 for tracks / fixed);
* `Block.bRequestPower = true`; `Block.RequestedPowerW = P_idle + P_drive_need + P_steer` (0 for DriveMode off);
* `Block.PowerW = Block.InPowerW` (power actually delivered by `ExoPower::TickStructure` this tick → drive force next tick);
* `EstMaxPowerByBlock = DrivePowerKW·1000 + P_idle (+150 W if steering-capable)`, 0 for DriveMode off.
* Structure totals: `PowerW = Σ`, `AvgPowerW = Σ per-block EMA` (α = dt/10 s, τ = 10 s, updated even at rest),
  `PeakPowerW = max`, `EstMaxPowerW = Σ`.

Power network (`ExoPowerNetwork.cpp`, `TickStructure` step 3a): for `Def->VehiclePart != None` the consumer demand is
`clamp(Inst.RequestedPowerW, 0, 400000 W)` (vehicle parts count as consumers even if `bConsumesPower` is false); machines
still use `Def.PowerUseW` — existing `ExoPower::SelfTests` unchanged. The network keeps its all-or-nothing per-component
allocation: a vehicle unit gets either its full `RequestedPowerW` (`InPowerW = demand`, `bPowered = true`) or 0 W → no drive
force until power is available again (the request itself does not depend on the delivered power, so it recovers when
generation/battery power returns).

## 3. Subsystem integration (`ExoConstructionSubsystem.cpp`)

* `TickDynamics(Dt)`: for every structure, after mass refresh: seated driver lookup, `RefreshVehicleBasics`. When
  `UnitCount > 0` → vehicle path: `bDynamic = true`, `bGrounded = false`; inputs zeroed when
  `now − LastInputTimeSec > ExoVeh::InputTimeoutSec` (0.45 s) or nobody is seated (QA `ExoVehInput` override excepted);
  `ExoVeh::StepVehiclePhysics(*S, Dt, TerrainAt, SeatedSeatIndex)`; `UpdateSeatedRiders` + actor `SetMotionTarget` when
  moved; `Actor->ApplyVehicleRuntime(*S)` every tick; `StructureMotionSync` (~10 Hz, same throttle as Stage 5.4); water
  notify every 25 cm; `VehicleSync` event (~15 Hz while moving/inputs active, initial sync, one final sync on stop, forced
  on settings change). Non-vehicle structures run the old Stage 5.4 path untouched; a structure that loses its last
  complete unit resets `S.Vehicle` and falls back to the old grounding classification on the next ticks. Vehicles do not
  use buoyancy / landing (documented limitation).
* `SyncStructureActor` (also used by `BroadcastStructureSync` and `SyncAllActors`) calls `Actor->ApplyVehicleRuntime(*S)`
  after `SyncFromStructure(*S)`, so snapshots immediately refresh wheel/track poses.
* Requests (`HandleRequestServer`): `SetVehicleSettings (20)` → `HandleSetVehicleSettings`: validates structure/block/
  complete/vehicle part, field range, `IsFieldApplicable`, `CanUseStructure` (owner / public use / granted use) →
  `Block.Vehicle.Set(field, value)` (keeps `bInit = true`), `MarkDynamicsDirty`, `MarkDirty`, `VehicleSyncDirtyStructures`,
  `BroadcastStructureSync`, log `VehSettings: structure %d block %d field %s = %s`.
  `VehicleInput (21)` → `HandleVehicleInput`: requires `PC->IsSeated() && GetSeatedStructureId() == Sid`, structure with
  complete units; clamps throttle/steer (−1..1), brake (0..1); sets `LastInputTimeSec = now`; no broadcast.
* Events (`HandleEvent`): `VehicleSync (13)` → `ExoVeh::ApplyVehicleSyncEvent` (summary + packed unit states,
  `PowerW = Σ`) and `Actor->ApplyVehicleRuntime`. `StructureSync` path gets telemetry through `SyncStructureActor`.
  `FExoConEvent::Floats` (UPROPERTY TArray<float>) replicates with the event.
* Placement (`HandlePlaceBlock`): vehicle block as the first block of a new structure is rejected. For an existing
  structure the block must be upright (local pitch/roll ≤ 1.5°, yaw a multiple of 90° ± 1.5°) and at least one cell
  directly above its footprint (`Z = Cell.Z + SizeCells.Z`) must be occupied → otherwise `VehPlace: rejected (no mounting
  block above / not upright)`, `false`. Default settings are initialized in `AddBlockAuthoritative` and in
  `HandlePlaceBlock` (single choke points; persistence loads keep saved settings; old saves get defaults at runtime).
* QA: public `QaVehicleSetField / QaVehicleInput / QaVehicleBuildTest`; `ExoVehInput` keeps a QA override window
  (`QaVehicleInputUntil`) so headless/windowed QA can drive without a seated player.
* Caches (`LastVehicleSyncTime`, `VehicleWasSyncing`, `VehicleSyncDirtyStructures`, `QaVehicleInputUntil`) are cleared on
  world reset and `InstallLoadedStructures`.

## 4. Persistence (`ExoConstructionPersistence.cpp`)

Per-block object `"vehicle": { init, stiffness, nonlinearity, rideHeight, tirePressure, grip, maxSpeedKmh, drivePowerKW,
driveMode, steerMode, maxSteerDeg }` is written only when `Block.Vehicle.bInit` is true (normal blocks keep byte-identical
JSON). Loading reads the object when present (fields clamped to legal ranges, `bInit = true`); old files without the
object leave `bInit = false` → defaults are applied at runtime. Save/import/re-export stays identical.

## 5. Console commands (authority only)

| Command | Effect |
|---|---|
| `ExoVehInfo [Sid]` | Logs `ExoVeh: structure %d units=%d active=%d speed=%.1f km/h power=%.0f W avg=%.0f peak=%.0f estMax=%.0f` + one line per unit (block, type, size, steer, travel, load kg, power, avg, peak, estMax, contact) for one structure or all with units. |
| `ExoVehSet <Sid> <BlockIndex> <FieldInt> <Value>` | Direct field apply on the authority (same path as `SetVehicleSettings`, no access check), logs `VehSettings: ...`, broadcasts snapshot. |
| `ExoVehInput <Sid> <throttle> <steer> <brake>` | Sets inputs + `LastInputTimeSec`; bypasses the seated-driver requirement for ~1 s window (re-issue to keep driving). |
| `ExoVehBuildTest [rover\|hauler\|tracked]` | Spawns a demo vehicle near the local player (700 cm toward +X, terrain-grounded): rover = 3×3 wood floor + centred seat + 4× wheel_1x1; hauler = 5×2 iron floor + 6 wheels; tracked = 2× track_1x5 + 5×3 floor + seat. Returns/logs the structure id. |

## 6. Self-tests (`ExoVeh::SelfTests`, ~24 checks, prefix `Stage 5.6 vehicle:`)

Run in `ExoSelfTest` once wired by the integrator (`RunAgentSuite(TEXT("vehphysics"), &ExoVeh::SelfTests)`). Uses the
registry vehicle defs when present, otherwise test-local fallback defs (never registered, runtime unaffected). Covers:
helpers (wheel diameters both grids, track sizes, defaults per size, clamp/apply/range, RU/EN labels/values), seat frame
(0°/90°/fallback/incomplete), unit collection order + pack/apply round-trip, static loads (equal / CoM shifted forward /
sum = M·g / non-negative), spring rate linearity and progressive force, drive-force limit (power vs grip vs 0 W),
equilibrium (25–35 % compression, upright, at rest), stiffness change, speed limiter + EstMax/Power/Peak/Avg, braking to
rest, steering (front axle by seat, seat rotated 180°, inverted sign), track differential (straight, steer ±1, pivot),
roller terrain sampling + slope conformity with handbrake, airborne free fall, VehicleSync event round-trip, JSON
persistence round-trip + legacy JSON.

## 7. Tuning constants (ExoVehiclePhysics.h)

`GravityMS2 9.81`, `SubstepsPerStep 3`, wheel travel 0.35·D up / 0.25·D droop, target static compression 0.30,
`DamperZeta 0.55`, track roller travel ±50 cm, sprocket radius 0.40 m, `DriveEta 0.85`, `RollingResistance 0.035`,
brake `0.9·μ·N`, steer slew 100°/s, track diff 0.85, tilt clamp 55°, speed clamp 40 m/s, angular clamp 300°/s, sleep
1 cm/s / 0.5°/s / 0.02 input, power idle 40 W + 1.2 % of Pmax, steer 150 W, EMA τ 10 s, demand clamp 400 kW.

## 7b. Verification (Agent VEH-PHYSICS)

* Editor build: `ExoWorldEditor Win64 Development` succeeded with these files.
* `ExoVeh::SelfTests`: 24 passed, 0 failed (run headlessly via a temporary dev-only commandlet that was removed after
  verification — `Tests/ExoSelfTestCommandlet.cpp` was not edited, as required).
* Full headless `ExoSelfTest` after the changes: `542 checks, 0 failures` (blocks, grid, power 70/70, industry, itemnet,
  crafting, base/dynamics, persistence, ... all green).
* **Integrator hook** (one line + include in `Tests/ExoSelfTestCommandlet.cpp`):
  `#include "Construction/ExoVehiclePhysics.h"` and `RunAgentSuite(TEXT("vehphysics"), &ExoVeh::SelfTests);`.

## 8. Honest limitations / not verified in-game

* No buoyancy / water floating for vehicles (the old `ExoDyn::StepDynamicPhysics` path is skipped for structures with
  vehicle units); vehicles sink/slide on terrain under water.
* Power network allocation stays all-or-nothing per component (the existing `ExoPower` contract): a vehicle unit is
  either fully powered for the tick or gets 0 W (no proportional under-supply). The idle/servo demand of a fully unpowered
  vehicle is 0 W of actual draw, as for machines.
* The contract mapping for track differential steering makes `steer = +1` speed up the left track; with a pure
  differential model this yaws the hull to the right, i.e. track steering sign is opposite to the wheel steering
  convention (+steer = left). Followed literally because the selftest contract asks for "left track faster".
* Wheel/track visuals (ISM animation, `ApplyVehicleRuntime`, block meshes) are owned by VEH-ACTOR/VEH-ASSETS; this agent
  only feeds `Block.VehicleState` telemetry and calls `ApplyVehicleRuntime`.
* UI panels / driving input (`ExoPlayerController`) are owned by VEH-UI/VEH-DRIVE and were not exercised here.
* Explicit Euler at 30 Hz with diagonal inertia + roll/pitch angular damping is stable for the tested rovers/haulers;
  extreme block layouts (very high CoM, tiny support polygon) may need more angular damping or substeps.
* No in-game (windowed) QA was run (per instructions): only Editor builds + headless commandlets. In particular
  `ExoVehBuildTest` / `ExoVehInput` / the subsystem VehicleSync & request paths are compile-verified and logic-reviewed
  but not exercised inside a running world here (QA commands need a world with chunks + power network).
* Deliberate deviation from the brief's literal formula `k = StaticLoad / (target × Stiffness)`: implemented as
  `k = StaticLoad / target × Stiffness` so that `Stiffness` really is a stiffness multiplier ("Stiffness setting scales k",
  `Stiffness = 2` → ~15 % compression instead of 60 %, `Stiffness = 0.3` does not sit at 100 % bump stop forever).
* No proto/JSON format/version bump: `vehicle` is an optional per-block object in `structures.exost`.

## 8. Stage 5.6 integration follow-up (integrator): power balance scale, partial supply, parking brake

* **Drive power scale.** Default DrivePowerKW lowered to match the base power network (attery_large = 500 W discharge,
  solar_panel = 500 W peak): wheels 1x1/3x3/5x5 = **0.6 / 2.0 / 5.0 kW**, tracks 1x5/2x9/3x16 = **1.2 / 3.0 / 6.0 kW**;
  MaxSpeedKmh defaults 35/55/75 and 20/30/40 km/h. ExoVeh::MaxDrivePowerKW is **20 kW** (UI slider step 0.25 kW,
  FormatFieldValue prints %.1f kW/%.1f кВт). Self-tests updated: defaults tables, power-draw test (idle 47.2 W = 40 W +
  0.012 x 0.6 kW; full throttle requests idle + 300 W at rest and idle + 600 W at 3 m/s), speed-limiter/track-differential tests
  set a test-local DrivePowerKW (8 / 35 kW) directly on the settings struct, persistence round-trip uses 12 kW.
* **Partial supply for vehicle units** (ExoPowerNetwork.cpp 3c-bis): after the all-or-nothing machine pass, leftover supply is
  split proportionally to demand between unpowered vehicle units (machines keep all-or-nothing). InPowerW of a vehicle unit
  can therefore be below its demand and the drive force scales with what was actually delivered.
* **Parking brake** (TickDynamics vehicle branch): when there is no seated driver (and no QA input override) or the last
  VehicleInput is older than InputTimeoutSec (0.45 s), throttle/steer reset to 0 **and Brake = 1** — an unmanned vehicle
  holds its position on slopes instead of rolling downhill. Driver releasing all keys results in the same parking state.
* **QA demo vehicles** (QaVehicleBuildTest): 8 x attery_large (4 kW discharge) on the rover / tracked vehicle, 4 on the
  hauler; batteries are pre-charged (ChargeWh = PowerCapWh, player-built batteries still start empty and are charged by
  generators); spawn offset is 2.8 m ahead of the player so the pilot seat is within the 5 m SitSeat reach; ExoVehInfo
  summary now also logs origin=(x,y,z) fwdYaw= upZ= in=(throttle,steer,brake).
* **Windowed QA status**: Scripts/qa_stage56_vehicle.py drives the whole scenario through -ExecCmds="Exo.UI.QAScript '...'"
  (wait / exec / mark) plus PrintWindow screenshots; the run was stopped early on the user's request ("no heavy tests, I am
  playing"). Captured before the stop: rover spawn (structure 1, 22/22 blocks, actor 4 wheel instances, 0 missing), ExoVehInfo
  units=4 active=1 estMax=2889 W, wheels in contact, suspension travel 6-21 cm, axle loads 511-2035 kg; tracked spawn (structure 2,
  2 tracks, actor built belt pads/rollers/sprockets/idlers, 0 missing). Powered driving / steering / braking / settings / Movement
  tab / keyboard driving were **not** re-captured in the window after the battery-charge + parking-brake fix; they are covered by
  ExoVeh::SelfTests (566 checks, 0 failures).
