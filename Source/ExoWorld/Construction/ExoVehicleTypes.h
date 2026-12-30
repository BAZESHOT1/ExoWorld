// ExoWorld Stage 5.6 — vehicle parts (wheels & tracks) shared data model (integrator-owned contract).
// Plain data structs shared by: block registry (block defs), physics tick (ExoConstructionSubsystem / ExoVehiclePhysics),
// structure actor (wheel + track animation), driving input (ExoPlayerController) and the pilot/base panel UI.
#pragma once

#include "CoreMinimal.h"

// Forward declarations of the construction data model (defined in ExoConstructionTypes.h, which includes this header).
enum class EExoBlockFamily : uint8;
struct FExoBlockDef;
struct FExoBlockInstance;
struct FExoStructure;

/** Which kind of drivable part a block is. None for every normal building block. */
enum class EExoVehiclePart : uint8
{
	None = 0,
	Wheel = 1, // suspension + wheel (1x1 / 3x3 / 5x5 big-grid blocks, same physical size on both grids)
	Track = 2  // caterpillar unit (1x5 / 2x9 / 3x16 big-grid blocks: width x length, same on both grids)
};

/** Per-block adjustable settings (replicated inside the structure snapshot / saved in structures.exost). Field ids for SetVehicleSettings. */
enum class EExoVehicleField : uint8
{
	Stiffness = 0,     // 0.3..3.0  suspension stiffness multiplier (default 1.0)
	Nonlinearity = 1,  // 0.0..1.0  progressive spring rate (default 0.45)
	RideHeight = 2,    // -0.5..+2.0 blocks (default 0.0; + = wheel/track hangs lower, chassis sits higher)
	TirePressure = 3,  // 0.5..1.5  tire pressure / contact patch (wheels: longitudinal + lateral grip, default 1.0)
	Grip = 4,          // 0.3..2.0  track grip / tire grip multiplier (default 1.0)
	MaxSpeedKmh = 5,   // 5..200    max wheel rotation / speed limit (km/h)
	DrivePowerKW = 6,  // 0..300    max drive power per unit (kW)
	DriveMode = 7,     // 0 = auto (all units drive, by seat), 1 = forward only, 2 = reverse (inverted), 3 = off (free wheel / trailer)
	SteerMode = 8,     // 0 = auto (steer axle in front half by seat orientation), 1 = always steer, 2 = fixed, 3 = inverted steering
	MaxSteerDeg = 9,   // 0..45     max steering angle (deg)
	TrackSteerStrength = 10, // tracks: 0.3..2.0 differential steering authority multiplier (default 1.0)
	TrackPivotSteer = 11,    // tracks: 0/1 neutral pivot turn in place when throttle = 0 and steer != 0 (default 1)
	TrackSteerMode = 12,     // tracks: 0 = auto (differential + neutral pivot), 1 = pivot only (counter-rotation), 2 = inverted, 3 = fixed
	// ---- Stage 5.9 driving feel fields (appended; old saves default to 1.0 / 1.0 / 1 / 1)
	SteerResponse = 13,      // 0.3..2.0  steering actuator speed / response multiplier (default 1.0)
	BrakeStrength = 14,      // 0.5..1.5  brake force multiplier (default 1.0)
	AutoHold = 15,           // 0/1       automatic hill-hold brake when idle with a driver (default 1)
	SpeedSteerLimit = 16,    // 0/1       speed-sensitive steering (full lock at low speed, ~35% at max speed, default 1)
	Count = 17
};

/** Limits + defaults of the adjustable fields (used by UI sliders, request validation and physics). */
namespace ExoVeh
{
	constexpr float MinStiffness = 0.3f;
	constexpr float MaxStiffness = 3.0f;
	constexpr float MinNonlinearity = 0.0f;
	constexpr float MaxNonlinearity = 1.0f;
	constexpr float MinRideHeightBlocks = -0.5f;
	constexpr float MaxRideHeightBlocks = 2.0f;
	constexpr float MinTirePressure = 0.5f;
	constexpr float MaxTirePressure = 1.5f;
	constexpr float MinGrip = 0.3f;
	constexpr float MaxGrip = 2.0f;
	constexpr float MinSpeedKmh = 5.0f;
	constexpr float MaxSpeedKmh = 200.0f;
	constexpr float MinDrivePowerKW = 0.0f;
	constexpr float MaxDrivePowerKW = 20.0f; // Stage 5.6 balance: vehicle drives are sized for the base power scale (battery_large 500 W discharge, solar 500 W peak)
	constexpr float MinSteerDeg = 0.0f;
	constexpr float MaxSteerDeg = 45.0f;
	constexpr float MinTrackSteerStrength = 0.3f;
	constexpr float MaxTrackSteerStrength = 2.0f;
	constexpr float MinTrackPivotSteer = 0.0f;
	constexpr float MaxTrackPivotSteer = 1.0f;
	constexpr float MinTrackSteerMode = 0.0f;
	constexpr float MaxTrackSteerMode = 3.0f;
	constexpr float MinSteerResponse = 0.3f;
	constexpr float MaxSteerResponse = 2.0f;
	constexpr float MinBrakeStrength = 0.5f;
	constexpr float MaxBrakeStrength = 1.5f;
	constexpr float MinAutoHold = 0.0f;
	constexpr float MaxAutoHold = 1.0f;
	constexpr float MinSpeedSteerLimit = 0.0f;
	constexpr float MaxSpeedSteerLimit = 1.0f;
	/** Stage 5.9: default ride height (blocks) for 1x1 wheels (side-mounted at the hull bottom level): hull clears ~35 cm at rest. */
	constexpr float DefaultSmallWheelRideHeightBlocks = 0.45f;

	/** Replicated/telemetry float count per vehicle unit in FExoConEvent::Floats (VehicleSync). */
	constexpr int32 FloatsPerUnit = 16;
	/** Max road-wheel contact points of one track (3x16 has 8). */
	constexpr int32 MaxTrackRollers = 8;
	/** VehicleSync replication rate (Hz). Stage 5.8: raised from 15 to 25 Hz (smoother client presentation with 10 Hz physics). */
	constexpr float SyncHz = 25.0f;
	/** Driving input timeout: no VehicleInput request for this long -> throttle/steer/brake decay to neutral. */
	constexpr float InputTimeoutSec = 0.45f;

	/** Clamps a raw field value to its allowed range (DriveMode 0..3, SteerMode 0..3, others continuous). */
	inline float ClampFieldValue(EExoVehicleField Field, float Value)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness: return FMath::Clamp(Value, MinStiffness, MaxStiffness);
		case EExoVehicleField::Nonlinearity: return FMath::Clamp(Value, MinNonlinearity, MaxNonlinearity);
		case EExoVehicleField::RideHeight: return FMath::Clamp(Value, MinRideHeightBlocks, MaxRideHeightBlocks);
		case EExoVehicleField::TirePressure: return FMath::Clamp(Value, MinTirePressure, MaxTirePressure);
		case EExoVehicleField::Grip: return FMath::Clamp(Value, MinGrip, MaxGrip);
		case EExoVehicleField::MaxSpeedKmh: return FMath::Clamp(Value, MinSpeedKmh, MaxSpeedKmh);
		case EExoVehicleField::DrivePowerKW: return FMath::Clamp(Value, MinDrivePowerKW, MaxDrivePowerKW);
		case EExoVehicleField::DriveMode: return FMath::Clamp(FMath::RoundToFloat(Value), 0.0f, 3.0f);
		case EExoVehicleField::SteerMode: return FMath::Clamp(FMath::RoundToFloat(Value), 0.0f, 3.0f);
		case EExoVehicleField::MaxSteerDeg: return FMath::Clamp(Value, MinSteerDeg, MaxSteerDeg);
		case EExoVehicleField::TrackSteerStrength: return FMath::Clamp(Value, MinTrackSteerStrength, MaxTrackSteerStrength);
		case EExoVehicleField::TrackPivotSteer: return FMath::Clamp(FMath::RoundToFloat(Value), MinTrackPivotSteer, MaxTrackPivotSteer);
		case EExoVehicleField::TrackSteerMode: return FMath::Clamp(FMath::RoundToFloat(Value), MinTrackSteerMode, MaxTrackSteerMode);
		case EExoVehicleField::SteerResponse: return FMath::Clamp(Value, MinSteerResponse, MaxSteerResponse);
		case EExoVehicleField::BrakeStrength: return FMath::Clamp(Value, MinBrakeStrength, MaxBrakeStrength);
		case EExoVehicleField::AutoHold: return FMath::Clamp(FMath::RoundToFloat(Value), MinAutoHold, MaxAutoHold);
		case EExoVehicleField::SpeedSteerLimit: return FMath::Clamp(FMath::RoundToFloat(Value), MinSpeedSteerLimit, MaxSpeedSteerLimit);
		default: return Value;
		}
	}

	/** True when the field is meaningful for the given part (UI hides N/A fields; SetVehicleSettings rejects N/A fields). */
	inline bool IsFieldApplicable(EExoVehiclePart Part, EExoVehicleField Field)
	{
		if (Part == EExoVehiclePart::Wheel)
		{
			// Wheels steer with a steering angle (SteerMode / MaxSteerDeg) and use TirePressure instead of Grip;
			// track-only steering fields are hidden / rejected.
			return Field != EExoVehicleField::Count && Field != EExoVehicleField::Grip
				&& Field != EExoVehicleField::TrackSteerStrength && Field != EExoVehicleField::TrackPivotSteer
				&& Field != EExoVehicleField::TrackSteerMode;
		}
		// Stage 5.9 driving feel fields (SteerResponse / BrakeStrength / AutoHold / SpeedSteerLimit) apply to wheels and tracks.
		if (Part == EExoVehiclePart::Track)
		{
			// Tracks steer differentially: TrackSteerStrength / TrackPivotSteer / TrackSteerMode replace the wheel steer angle fields.
			return Field != EExoVehicleField::Count && Field != EExoVehicleField::TirePressure
				&& Field != EExoVehicleField::SteerMode && Field != EExoVehicleField::MaxSteerDeg;
		}
		return false;
	}
}

/** Per-block vehicle settings. bInit = false until defaults for the block def are applied (ExoVeh::DefaultSettingsForDef). */
struct FExoVehicleSettings
{
	bool bInit = false;
	float Stiffness = 1.0f;
	float Nonlinearity = 0.45f;
	float RideHeightBlocks = 0.0f;
	float TirePressure = 1.0f;
	float Grip = 1.0f;
	float MaxSpeedKmh = 45.0f;
	float DrivePowerKW = 12.0f;
	uint8 DriveMode = 0; // 0 auto, 1 forward, 2 reverse, 3 off
	uint8 SteerMode = 0; // 0 auto, 1 always steer, 2 fixed, 3 inverted
	float MaxSteerDeg = 30.0f;
	float TrackSteerStrength = 1.0f; // tracks: differential authority multiplier 0.3..2.0 (base differential factor 0.85)
	uint8 TrackPivotSteer = 1;       // tracks: 1 = throttle 0 + steer != 0 pivots in place, 0 = no neutral pivot
	uint8 TrackSteerMode = 0;        // tracks: 0 auto (diff + pivot), 1 pivot only (counter-rotation), 2 inverted, 3 fixed
	// Stage 5.9 driving feel (appended; defaults keep old saves compatible)
	float SteerResponse = 1.0f;      // 0.3..2.0 steering actuator speed multiplier (default 1.0)
	float BrakeStrength = 1.0f;      // 0.5..1.5 brake force multiplier (default 1.0)
	uint8 AutoHold = 1;              // 1 = automatic hill-hold brake when idle with a driver (default 1)
	uint8 SpeedSteerLimit = 1;       // 1 = speed-sensitive steering lock (default 1)

	/** Reads one field by id (clamped). */
	float Get(EExoVehicleField Field) const
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness: return Stiffness;
		case EExoVehicleField::Nonlinearity: return Nonlinearity;
		case EExoVehicleField::RideHeight: return RideHeightBlocks;
		case EExoVehicleField::TirePressure: return TirePressure;
		case EExoVehicleField::Grip: return Grip;
		case EExoVehicleField::MaxSpeedKmh: return MaxSpeedKmh;
		case EExoVehicleField::DrivePowerKW: return DrivePowerKW;
		case EExoVehicleField::DriveMode: return static_cast<float>(DriveMode);
		case EExoVehicleField::SteerMode: return static_cast<float>(SteerMode);
		case EExoVehicleField::MaxSteerDeg: return MaxSteerDeg;
		case EExoVehicleField::TrackSteerStrength: return TrackSteerStrength;
		case EExoVehicleField::TrackPivotSteer: return static_cast<float>(TrackPivotSteer);
		case EExoVehicleField::TrackSteerMode: return static_cast<float>(TrackSteerMode);
		case EExoVehicleField::SteerResponse: return SteerResponse;
		case EExoVehicleField::BrakeStrength: return BrakeStrength;
		case EExoVehicleField::AutoHold: return static_cast<float>(AutoHold);
		case EExoVehicleField::SpeedSteerLimit: return static_cast<float>(SpeedSteerLimit);
		default: return 0.0f;
		}
	}

	/** Writes one field by id (value is clamped). */
	void Set(EExoVehicleField Field, float Value)
	{
		Value = ExoVeh::ClampFieldValue(Field, Value);
		switch (Field)
		{
		case EExoVehicleField::Stiffness: Stiffness = Value; break;
		case EExoVehicleField::Nonlinearity: Nonlinearity = Value; break;
		case EExoVehicleField::RideHeight: RideHeightBlocks = Value; break;
		case EExoVehicleField::TirePressure: TirePressure = Value; break;
		case EExoVehicleField::Grip: Grip = Value; break;
		case EExoVehicleField::MaxSpeedKmh: MaxSpeedKmh = Value; break;
		case EExoVehicleField::DrivePowerKW: DrivePowerKW = Value; break;
		case EExoVehicleField::DriveMode: DriveMode = static_cast<uint8>(Value); break;
		case EExoVehicleField::SteerMode: SteerMode = static_cast<uint8>(Value); break;
		case EExoVehicleField::MaxSteerDeg: MaxSteerDeg = Value; break;
		case EExoVehicleField::TrackSteerStrength: TrackSteerStrength = Value; break;
		case EExoVehicleField::TrackPivotSteer: TrackPivotSteer = static_cast<uint8>(Value); break;
		case EExoVehicleField::TrackSteerMode: TrackSteerMode = static_cast<uint8>(Value); break;
		case EExoVehicleField::SteerResponse: SteerResponse = Value; break;
		case EExoVehicleField::BrakeStrength: BrakeStrength = Value; break;
		case EExoVehicleField::AutoHold: AutoHold = static_cast<uint8>(Value); break;
		case EExoVehicleField::SpeedSteerLimit: SpeedSteerLimit = static_cast<uint8>(Value); break;
		default: break;
		}
	}
};

/** Per-block runtime telemetry / animation state (server writes; serialized FloatsPerUnit floats in VehicleSync). */
struct FExoVehicleBlockState
{
	float WheelAngleRad = 0.0f;   // [0] accumulated wheel / drive sprocket rotation (signed, rad)
	float WheelSpeedRadS = 0.0f;  // [1] signed angular velocity (rad/s)
	float SteerDeg = 0.0f;        // [2] current steering angle of this wheel (deg; + = left)
	float Compression = 0.0f;     // [3] suspension compression fraction 0..1 (0 = full droop / airborne, 1 = bump stop)
	float TravelCm = 0.0f;        // [4] signed wheel vertical travel relative to neutral (cm; + = pushed up / compressed)
	float LoadN = 0.0f;           // [5] current normal load (N)
	float PowerW = 0.0f;          // [6] current electric power draw (W)
	float Slip = 0.0f;            // [7] longitudinal slip ratio (-1..1; + = wheel spinning faster than ground)
	float RollerTravelCm[ExoVeh::MaxTrackRollers] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }; // [8..15] track: per-roller signed travel cm (0 for wheels)
	uint8 bContact = 0;           // 1 = this unit touches the ground
};

namespace ExoVeh
{
	/** Packs one unit's runtime state into FloatsPerUnit floats. */
	inline void PackUnitState(const FExoVehicleBlockState& St, float* Out)
	{
		Out[0] = St.WheelAngleRad;
		Out[1] = St.WheelSpeedRadS;
		Out[2] = St.SteerDeg;
		Out[3] = St.Compression;
		Out[4] = St.TravelCm;
		Out[5] = St.LoadN;
		Out[6] = St.PowerW;
		Out[7] = St.Slip;
		for (int32 i = 0; i < MaxTrackRollers; ++i)
		{
			Out[8 + i] = St.RollerTravelCm[i];
		}
	}

	/** Unpacks FloatsPerUnit floats into one unit's runtime state. */
	inline void UnpackUnitState(const float* In, FExoVehicleBlockState& Out)
	{
		Out.WheelAngleRad = In[0];
		Out.WheelSpeedRadS = In[1];
		Out.SteerDeg = In[2];
		Out.Compression = In[3];
		Out.TravelCm = In[4];
		Out.LoadN = In[5];
		Out.PowerW = In[6];
		Out.Slip = In[7];
		for (int32 i = 0; i < MaxTrackRollers; ++i)
		{
			Out.RollerTravelCm[i] = In[8 + i];
		}
		Out.bContact = (FMath::Abs(In[5]) > 1.0f) ? 1 : 0;
	}
}

/** Per-structure vehicle state (server authority; summary + per-unit power statistics for the UI). */
struct FExoVehicleState
{
	bool bHasVehicleParts = false;    // structure contains at least one complete Wheel/Track block
	bool bVehicleActive = false;      // simulated as a vehicle right now (on wheels/tracks, engine on/off)
	float Throttle = 0.0f;            // last input -1..1 (+ = forward, by seat orientation)
	float Steer = 0.0f;               // last input -1..1 (+ = left)
	float Brake = 0.0f;               // last input 0..1 (handbrake)
	float SpeedKmh = 0.0f;            // signed forward speed along the seat forward axis (km/h; + = forward)
	float PowerW = 0.0f;              // current total electric draw of all vehicle units (W)
	float AvgPowerW = 0.0f;           // average total draw over the last ~10 s (W, EMA)
	float PeakPowerW = 0.0f;          // max total draw observed (W)
	float EstMaxPowerW = 0.0f;        // estimated max total draw from the settings (W)
	int32 UnitCount = 0;              // number of complete vehicle blocks
	int32 SeatBlockIndex = INDEX_NONE; // pilot seat block that defines forward/left (first complete PilotSeat, or the seated one)
	FVector ForwardLocal = FVector(1.0, 0.0, 0.0); // seat forward in structure-local XY (unit, Z = 0)
	TMap<int32, float> AvgPowerByBlock; // block index -> average draw W
	TMap<int32, float> PeakPowerByBlock; // block index -> peak draw W
	TMap<int32, float> EstMaxPowerByBlock; // block index -> estimated max draw W from settings
	/** Last driver input receive time (server world seconds) — inputs older than ExoVeh::InputTimeoutSec decay to neutral. */
	double LastInputTimeSec = -1.0e9;
	/** Stage 5.8: smoothed control surfaces actually used by the physics step (server-internal, not synced; smoothed toward Throttle/Steer/Brake). */
	float AppliedThrottle = 0.0f;
	float AppliedSteer = 0.0f;
	float AppliedBrake = 0.0f;
	/** Stage 5.9: continuous time (s) the body has been in the rest condition (sleep hysteresis: no sleep/wake chatter). */
	float RestTimeSec = 0.0f;
	/** Stage 5.9: reverse interlock blend 0..1 (1 = back input is braking, 0 = reverse drive; hysteresis + slew). */
	float ReverseBrakeBlend = 0.0f;
};

namespace ExoVeh
{
	/** True for every wheel & track block (both grid kinds; physical size is grid-independent). */
	EXOWORLD_API bool IsVehicleFamily(EExoBlockFamily Family);

	/** Physical wheel diameter (cm) for a wheel block def (1x1 -> 100, 3x3 -> 300, 5x5 -> 500), 0 for non-wheels. */
	EXOWORLD_API float WheelDiameterCm(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef& Def);

	/** Track unit physical size in cm: LengthCm along structure-local X, WidthCm along Y, HeightCm along Z; false for non-tracks. */
	EXOWORLD_API bool TrackSizeCm(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef& Def, float& OutLengthCm, float& OutWidthCm, float& OutHeightCm);

	/** Default settings for a freshly placed wheel/track block (power / speed scale with block size). */
	EXOWORLD_API void ApplyDefaultSettings(const FExoBlockDef& Def, FExoVehicleSettings& Out);

	/** Seat frame: forward/left unit vectors in structure-local XY from the first complete PilotSeat block's facing (+X rotated by LocalRot). False when no complete seat. */
	EXOWORLD_API bool ComputeSeatFrameLocal(const FExoStructure& S, FVector& OutForwardLocal, FVector& OutLeftLocal, int32& OutSeatBlockIndex);

	/** Sequential ID of a block in a VehicleSync event (only complete Wheel/Track blocks, ascending block index). */
	EXOWORLD_API void CollectVehicleUnitBlocks(const FExoStructure& S, TArray<int32>& OutBlockIndices);

	/** Overwrites S.Blocks[i].VehicleState for all units from the packed Floats array (IntA = unit count). */
	EXOWORLD_API void ApplyPackedUnitStates(FExoStructure& S, const TArray<float>& Floats);

	/** Packs all complete vehicle units of S into Floats (16 per unit, in CollectVehicleUnitBlocks order). */
	EXOWORLD_API void PackAllUnitStates(const FExoStructure& S, TArray<float>& OutFloats);

	/** Human readable value for the UI ("1.20", "30°", "60 км/ч", "Авто"); RU when bRu. */
	EXOWORLD_API FString FormatFieldValue(EExoVehicleField Field, const FExoVehicleSettings& Settings, bool bRu);

	/** Short field name for the UI (RU / EN). */
	EXOWORLD_API FString FieldLabel(EExoVehicleField Field, bool bRu);

	/** Minimal / maximal legal value of a continuous field (for sliders); for discrete fields returns 0..3. */
	EXOWORLD_API void FieldRange(EExoVehicleField Field, float& OutMin, float& OutMax, float& OutStep);
}
