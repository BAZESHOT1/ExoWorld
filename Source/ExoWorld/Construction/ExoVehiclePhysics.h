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
	/** Physics substeps per StepVehiclePhysics call. */
	constexpr int32 SubstepsPerStep = 3;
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
	constexpr float RollingResistance = 0.035f;
	/** Brake friction as a fraction of mu * N at full brake input. */
	constexpr float BrakeMuFactor = 0.9f;
	/** Steering actuator slew rate (deg/s). */
	constexpr float SteerSlewDegPerSec = 100.0f;
	/** Track differential steering factor. */
	constexpr float TrackDiffSteer = 0.85f;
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
	constexpr float MinMotorSpeedMS = 1.0f;
	constexpr float MinPowerRequestSpeedMS = 0.5f;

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

	/** VehicleSync event (Type = 13): GridId = Id, IntA = UnitCount, IntB = SeatBlockIndex, FloatA..D = throttle/steer/brake/speed km/h, Floats = packed unit states. */
	EXOWORLD_API FExoConEvent MakeVehicleSyncEvent(const FExoStructure& S);

	/** Client apply of a VehicleSync event: summary fields + per-block telemetry via ApplyPackedUnitStates. */
	EXOWORLD_API void ApplyVehicleSyncEvent(FExoStructure& S, const FExoConEvent& Event);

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

	// ------------------------------------------------------------------ selftests (wired by the integrator into ExoSelfTest)
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
