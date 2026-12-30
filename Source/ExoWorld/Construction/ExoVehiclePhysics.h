// ExoWorld Stage 5.6 — vehicle physics (wheels / tracks): deterministic rigid-body + raycast suspension + tires + power.
// Pure logic on FExoStructure so the subsystem simulation, the QA commands and the selftests share the exact same code.
// Implemented in Construction/ExoVehiclePhysics.cpp (Agent VEH-PHYSICS). Contract types live in ExoVehicleTypes.h.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoVeh
{
	// ------------------------------------------------------------------ constants (see Docs/STAGE_5_6_VEHICLE_PHYSICS.md)
	constexpr float GravityMS2 = 9.81f;
	constexpr float GravityCmS2 = 981.0f;
	/** Stage 5.8: internal fixed substep (<= 1/120 s) and substep cap per StepVehiclePhysics call (legacy SubstepsPerStep kept for reference). */
	constexpr int32 SubstepsPerStep = 3;
	constexpr float MaxSubstepDt = 1.0f / 120.0f;
	constexpr int32 MaxSubsteps = 48;
	/** Stage 5.8: input smoothing slew rates (units/s) applied to Throttle/Steer/Brake before the physics step. */
	constexpr float ThrottleSlewUp = 5.0f;
	constexpr float ThrottleSlewDown = 8.0f;
	constexpr float SteerSlewUp = 6.0f;
	constexpr float SteerSlewDown = 9.0f;
	constexpr float BrakeSlewUp = 6.0f;
	constexpr float BrakeSlewDown = 8.0f;
	/** Wheel suspension travel as fractions of the wheel diameter. */
	constexpr float WheelMaxCompressionFrac = 0.35f;
	constexpr float WheelMaxDroopFrac = 0.25f;
	/** Static target compression as a fraction of MaxCompression (default Stiffness = 1). */
	constexpr float TargetStaticCompressionFrac = 0.30f;
	/** Suspension damping ratio zeta (C_d = 2 zeta sqrt(k m)). */
	constexpr float DamperZeta = 0.55f;
	/** Track roller travel range (cm up / cm down). */
	constexpr float TrackMaxRollerTravelCm = 50.0f;
	/** Track sprocket effective radius (m) used for sprocket angle telemetry. */
	constexpr float TrackSprocketRadiusM = 0.40f;
	/** Drivetrain efficiency (mechanical power / electric power). */
	constexpr float DriveEta = 0.85f;
	/** Rolling resistance coefficient. */
	constexpr float RollingResistance = 0.06f; // Stage 5.9.1: coast-down 7.6 km/h -> stop in ~3.5 s (auto-hold fades in below 2 km/h)
	/** Brake friction as a fraction of mu * N at full brake input (Stage 5.8: 0.6 -> ~0.5 g deceleration keeps pitch load transfer below the pitch-over limit for tall rovers). */
	constexpr float BrakeMuFactor = 0.6f;
	/** Steering actuator slew rate (deg/s). */
	constexpr float SteerSlewDegPerSec = 100.0f;
	/** Track differential steering factor (base; multiplied by the per-track TrackSteerStrength, default 1.0). */
	constexpr float TrackDiffSteer = 0.85f;
	/** Stage 5.8: tracks use a lower motor speed floor (0.5 m/s) so a tank can pivot responsively from standstill. */
	constexpr float TrackMotorSpeedFloorMS = 0.5f;
	/** Stage 5.8 tire model: cornering stiffness C_alpha (per radian, normalized by normal load), slip reference speed, static lateral zone. */
	constexpr float WheelCorneringStiffness = 9.0f;
	constexpr float TrackCorneringStiffness = 25.0f;
	constexpr float LateralSlipRefCmS = 250.0f;
	constexpr float VLatStaticZeroCmS = 6.0f;
	constexpr float VLatStaticFullCmS = 18.0f;
	/** Stage 5.8: yaw angular damping (1/s) — tire / track lateral forces provide the physical damping. */
	constexpr float YawDampingPerSec = 0.5f;
	/** Tilt clamp from world up (deg), speed clamp (cm/s) and angular speed clamp (deg/s). */
	constexpr float MaxTiltDeg = 55.0f;
	constexpr float MaxSpeedCmS = 4000.0f;
	constexpr float MaxAngularVelocityDegS = 300.0f;
	/** Sleep thresholds. */
	constexpr float SleepLinearSpeedCmS = 1.0f;
	constexpr float SleepAngularSpeedDegS = 0.5f;
	constexpr float SleepInputThreshold = 0.02f;
	/** Power model constants. */
	constexpr float PowerIdleBaseW = 40.0f;
	constexpr float PowerIdlePerKW = 0.012f;
	constexpr float PowerSteerMaxW = 150.0f;
	constexpr float PowerAvgTauSec = 10.0f;
	constexpr float VehicleDemandMaxW = 400000.0f;
	/** Speed below which the motor force is computed with max(|v|, 1 m/s); power request uses max(|v|, 0.5 m/s). */
	constexpr float MinMotorSpeedMS = 0.2f; // Stage 5.9.3: 0.3 -> 0.2 m/s creep floor (stronger low-speed push over terraces, still power/request limited)
	constexpr float MinPowerRequestSpeedMS = 0.5f;

	// ---- Stage 5.9: high-rate fixed-step vehicle simulation (authority TickVehicles), terrain/water contact model
	/** Fixed physics step of the authority vehicle loop (120 Hz; TickVehicles accumulates real frame time, catch-up without dropping). */
	constexpr float VehicleFixedStepSec = 1.0f / 120.0f;
	/** Max catch-up steps per frame (16 steps = 0.133 s; TickVehicles clamps frame dt to 0.1 s = 12 steps, so steps are never dropped). */
	constexpr int32 VehicleMaxCatchupSteps = 16;
	/** VehicleSync payload extension: 6 floats appended after the unit floats: omega(3, deg/s) + velocity(3, cm/s). */
	constexpr int32 SyncExtFloats = 6;
	/** Wheel step climbing: a rise under/ahead of the tyre up to WheelClimbFracOfRadius * R is climbed via the suspension lift;
	 *  taller rises block the wheel (wall contact force). */
	constexpr float WheelClimbFracOfRadius = 0.90f; // Stage 5.9.3: 0.6R -> 0.9R (45 cm for the 1x1 wheel): 25-30 cm voxel terraces under roll/pitch are climbed smoothly; 1 m walls still block
	/** Track step climbing limit (cm) for a roller contact; taller rises block the track. */
	constexpr float TrackClimbCm = 28.0f;
	/** Max |height difference| of one lateral track sub-contact from the roller median (cross-slope clamp, cm). */
	constexpr float TrackCrossClampCm = 35.0f;
	/** Hull (chassis) terrain contact: Coulomb friction, positional correction fraction / slop / max per substep. */
	constexpr float HullFrictionMu = 0.6f;
	constexpr float HullPosCorrectionFrac = 0.6f;
	constexpr float HullPosSlopCm = 0.2f;
	constexpr float HullMaxPosCorrectionCm = 4.0f;
	/** Water: paddle (wheel / track in water) propulsion efficiency relative to electric drive power and min speed (m/s). */
	constexpr float PaddleEfficiency = 0.75f;
	constexpr float PaddleMinSpeedMS = 0.8f;
	/** Water: fraction of the vehicle weight a single submerged unit may push as paddle thrust (wheels on the bed only get 25 %). */
	constexpr float PaddleMaxWeightFrac = 0.18f;
	/** Vehicle hydrodynamics form factor: vehicle blocks are open frames / wheels, not solid rectangular hulls - the ExoDyn linear +
	 *  quadratic drag (which uses the full cell waterplane / volume) is scaled by this factor so a floating rover reaches ~1 m/s. */
	constexpr float VehicleWaterDragScale = 0.22f;
	/** Water: yaw authority of wheeled paddle steering (left / right thrust differential factor, tracks use their differential). */
	constexpr float PaddleSteerDiff = 0.80f;
	/** Terrain-parallel body stabilizer (active anti-roll / anti-pitch bars): angular acceleration (rad/s^2) per rad of
	 *  misalignment between the body up axis and the terrain normal, only while grounded; plus its damping rate (1/s). */
	constexpr float TerrainAlignStiffness = 35.0f;
	constexpr float TerrainAlignDamping = 8.0f;
	/** Water keel stabilizer for floating / deeply submerged vehicles: righting angular acceleration per rad of tilt from world up
	 *  (scaled by submerged fraction) and extra roll/pitch damping rate (1/s). */
	constexpr float WaterKeelStiffness = 25.0f;
	constexpr float WaterKeelDamping = 7.0f;
	/** Speed-sensitive steering (wheels): lock factor = clamp(1 / (1 + WheelSteerSpeedFalloffPerKmh * |v|), min, 1).
	 *  A 2 m wheelbase rover with a high CoM rolls over at large lock + speed, so lock falls quickly with speed
	 *  (20 km/h -> ~0.45, 45 km/h -> ~0.27). Tracks use a gentler falloff (differential steering authority). */
	constexpr float WheelSteerSpeedFalloffPerKmh = 0.12f;
	constexpr float TrackSteerSpeedFalloffPerKmh = 0.01f;
	constexpr float SpeedSteerMinFactor = 0.22f;
	constexpr float TrackSteerMinFactor = 0.5f;
	/** Suspension bump-stop force saturation factor: spring force is smoothly saturated as Fcap * tanh(Fs / Fcap), Fcap = factor *
	 *  unit static load (continuous, no kink at the bump stop; bounds deep penetration / landing forces so the body lifts/lands
	 *  at a controlled rate instead of launching, while still carrying ~2x static load in hard cornering/braking). */
	constexpr float MaxBumpStopLoadFactor = 3.0f;
	/** Wheel traction cap (multiple of the wheel's static load) - anti-wheelie control for the tall rover layout (CoM ~1.85 m above
	 *  the contact plane, wheelbase 2 m: total drive force is kept well below the wheelie threshold ~0.3-0.5 W). */
	constexpr float WheelDriveLoadCapFactor = 0.55f; // Stage 5.9.3: 0.38 -> 0.55 W/N per wheel (below flat wheelie threshold 0.66 W/N)
	/** Anti-rollover brake stability: maximum brake deceleration = BrakeStabilityFactor * g * halfLength / cgHeight (per unit,
	 *  scaled by its static load share), i.e. 65 % of the static pitch-over limit so dive + load transfer never nose-stands /
	 *  flips the tall rovers (~0.37 g on the 2 m wheelbase rover, ~0.25 g with a full battery deck) while still holding on 25 %
	 *  slopes. */
	constexpr float BrakeStabilityFactor = 0.65f;
	/** Reverse interlock: throttle < 0 while rolling forward faster than this (km/h) brakes instead of reversing. */
	constexpr float ReverseBrakeSpeedKmh = 4.0f;
	/** Auto-hold engages below this speed (km/h) when the driver is idle (no throttle, handbrake released). */
	constexpr float AutoHoldSpeedKmh = 2.0f;
	/** Track straight-line yaw stabilizer (extra yaw damping rate 1/s when steer input is neutral) and the residual static
	 *  friction share kept for holding / countering gravity while tracks are driving or pivoting. */
	constexpr float TrackStraightYawDamping = 3.5f;
	/** Wheels / straight-line heading stabilizer: extra yaw damping (1/s) while the steer input is neutral, so asymmetric
	 *  terrace / cross-slope / load-split thrust cannot slowly rotate the rover (yaw drift <= a few degrees at steer = 0). */
	constexpr float WheelStraightYawDamping = 10.0f;
	constexpr float TrackResidualHoldGrip = 0.9f;

	// ------------------------------------------------------------------ helpers (declared in ExoVehicleTypes.h, implemented here)
	// IsVehicleFamily, WheelDiameterCm, TrackSizeCm, ApplyDefaultSettings, ComputeSeatFrameLocal, CollectVehicleUnitBlocks,
	// ApplyPackedUnitStates, PackAllUnitStates, FormatFieldValue, FieldLabel, FieldRange.

	// ------------------------------------------------------------------ pure formulas (exposed for selftests / UI)
	/** Spring rate (N/cm) that makes a unit with StaticLoadN settle at 0.30 * MaxCompressionCm when Stiffness = 1. */
	EXOWORLD_API float ComputeSpringRateNPerCm(float StaticLoadN, float MaxCompressionCm, float Stiffness);
	/** Spring force (N) for a compression c (cm, negative = droop): k*c*(1 + NL*(c/MaxComp)^2) for c >= 0, k*c for c < 0. */
	EXOWORLD_API float ComputeSpringForceN(float RateNPerCm, float CompressionCm, float MaxCompressionCm, float Nonlinearity);
	/**
	 * Drive force magnitude (N) after the traction and power limits:
	 * min(|RequestedForceN|, MuBase * NormalN, AvailablePowerW * Eta / max(|SpeedMS|, MinMotorSpeedMS)).
	 */
	EXOWORLD_API float ComputeDriveForceLimitN(float RequestedForceN, float MuBase, float NormalN, float AvailablePowerW, float Eta, float SpeedMS);
	/**
	 * Stage 5.9.4: rigid circle of radius RadiusCm resting on a heightfield sampled along the line through (CentreX, CentreY)
	 * in direction (DirX, DirY): OutSupportCm = max_a (H(Centre + a*Dir) - sag(a)) with sag(a) = R - sqrt(R^2 - a^2) over the
	 * same 21 longitudinal offsets as the wheel contact (flat -> H; pit width w <= 2R -> H_edge - (R - sqrt(R^2 - (w/2)^2));
	 * w >= 2R -> the circle drops to the bottom sample). Returns false on invalid radius / missing centre sample.
	 */
	EXOWORLD_API bool ComputeCircleTerrainSupportCm(float RadiusCm, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt,
		float CentreX, float CentreY, float DirX, float DirY, float& OutSupportCm);

	// ------------------------------------------------------------------ static load distribution
	/**
	 * Least-norm statically admissible normal loads (N) per vehicle unit (CollectVehicleUnitBlocks order):
	 * F_i = a + b*f_i + c*l_i with f_i = dot(p_i - CoM, forward), l_i = dot(p_i - CoM, left),
	 * sum F_i = M g, sum F_i f_i = 0, sum F_i l_i = 0; negatives clamped to 0 and renormalised to M g.
	 * Uses S.TotalMassKg and S.CenterOfMassLocalCm (call ExoDyn::RecomputeMassProperties first when stale).
	 */
	EXOWORLD_API void ComputeStaticLoads(const FExoStructure& S, TArray<float>& OutLoadsN);

	// ------------------------------------------------------------------ runtime helpers
	/**
	 * Refreshes the vehicle summary of S: applies default settings to vehicle blocks with Vehicle.bInit == false,
	 * fills bHasVehicleParts/UnitCount/SeatBlockIndex/ForwardLocal. Resets the runtime statistics when UnitCount == 0.
	 * PreferredSeatBlockIndex (optional) selects the seat that defines forward/left when it is a complete pilot seat.
	 * Returns UnitCount.
	 */
	EXOWORLD_API int32 RefreshVehicleBasics(FExoStructure& S, int32 PreferredSeatBlockIndex = INDEX_NONE);

	/** VehicleSync event (Type = 13): GridId = Id, IntA = UnitCount, IntB = SeatBlockIndex, FloatA..D = throttle/steer/brake/speed km/h,
	 *  Floats = packed unit states; Stage 5.9 additive extension: VecA = OriginCm, RotA = Rotation, and 6 extra floats appended
	 *  after the unit floats: angular velocity (deg/s, world) + linear velocity (cm/s) for client dead-reckoning. */
	EXOWORLD_API FExoConEvent MakeVehicleSyncEvent(const FExoStructure& S);

	/** Client apply of a VehicleSync event: summary fields + per-block telemetry via ApplyPackedUnitStates; Stage 5.9 also
	 *  restores OriginCm/Rotation/LinearVelocity/AngularVelocity when the extended payload is present (old packets still work). */
	EXOWORLD_API void ApplyVehicleSyncEvent(FExoStructure& S, const FExoConEvent& Event);
	/** True when the event carries the Stage 5.9 extended payload (transform + velocities). */
	EXOWORLD_API bool HasExtendedVehicleSync(const FExoConEvent& Event);

	/** Stage 5.9 seat eye point computed from an arbitrary (smoothed actor) frame instead of the raw structure transform:
	 *  same math as ExoDyn::ComputeSeatEyeWorld (block world AABB centre + 20 cm up) with FrameOrigin/FrameRotation. */
	EXOWORLD_API FVector ComputeSeatEyeFromFrame(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, const FVector& FrameOrigin, const FQuat& FrameRotation);
	/** Stage 5.9 stand-up point (xy) from a smoothed frame: seat block local centre + structure-local +Y * 90 cm. */
	EXOWORLD_API FVector ComputeSeatStandXYFromFrame(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, const FVector& FrameOrigin, const FQuat& FrameRotation);

	// ------------------------------------------------------------------ simulation
	/**
	 * One deterministic vehicle simulation tick (10 Hz in game) on a structure that has vehicle units.
	 * Runs SubstepsPerStep semi-implicit Euler substeps: rigid body (mass + inertia about the CoM), per-unit static-load
	 * weighted springs + dampers, wheel raycast suspension / track rollers, tires (drive, rolling resistance, brakes,
	 * lateral grip, speed limiter), steering actuator, differential tracks, chassis terrain scrape, tilt/speed clamps,
	 * sleep. Updates Block.VehicleState telemetry for every unit, S.Vehicle summary + power statistics and writes the
	 * next tick's power demand (Block.bRequestPower / RequestedPowerW; drive force uses last tick's Block.InPowerW).
	 * Returns true when the structure moved (or rotated) this step; false when it is at rest / no units.
	 */
	EXOWORLD_API bool StepVehiclePhysics(FExoStructure& S, float Dt, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt,
		int32 PreferredSeatBlockIndex = INDEX_NONE);
	/**
	 * Stage 5.9: full vehicle step with an optional water surface sampler (same contract as ExoDyn::WaterSurfaceAt: world X/Y ->
	 * water surface Z cm, false when no water column there). Physics must be called with Dt = VehicleFixedStepSec (1/60 s) by
	 * the authority TickVehicles loop. Adds: multi-sample terrain contact with step climbing / wall blocking per wheel & roller,
	 * multi-point hull contact solver (PGS impulses + friction), exact buoyancy (ExoDyn::ComputeBuoyancy), water drag / added
	 * mass / angular drag, paddle thrust for wheels/tracks in water, auto-hold, reverse interlock, speed-sensitive steering.
	 */
	EXOWORLD_API bool StepVehiclePhysics(FExoStructure& S, float Dt, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt,
		int32 PreferredSeatBlockIndex, TFunctionRef<bool(float XCm, float YCm, float& OutSurfaceZcm)> WaterSurfaceAt);

	// ------------------------------------------------------------------ selftests (wired by the integrator into ExoSelfTest)
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
