#pragma once

#include "CoreMinimal.h"

/**
 * Stage 6.0 WATER-FX - pure helpers for the volumetric lake mist (AExoWaterAtmosphere ISM pool + /Game/Water/Mist/M_LakeMist).
 *
 * Why this exists (see Docs/STAGE_6_WATER_MIST.md):
 *  - The old lake mist was ONE giant, flat ellipsoid per lake (radius = 0.95 x lake radius, height 1.4-2.6 m) using an
 *    unlit material with a fixed emissive of only ~1.25-1.6 linear. Against the HDR sky / sunlit water (auto exposure
 *    is driven by the bright scene) that fixed grey was DARKER than the scene behind it -> it read as a flat black
 *    film over every lake. The exact same material/emissive made the (false) waterfall mist plumes around floating
 *    constructions read as a huge black translucent cloud.
 *  - The new lake mist is a pool of small, flattened, soft volumetric puffs (one ISM draw call) distributed over lake
 *    surface columns near the camera, with a dedicated material (M_LakeMist: unlit + translucent + two-sided + soft
 *    particle depth fade + near/far fade + world-space 3D noise breakup + per-instance alpha) whose colour, brightness
 *    and emissive floor follow the time of day (HDR-bright white-blue by day, warm at golden hour, readable blue-grey
 *    at night - never black).
 *
 * Pure functions only (no UObject / world access) so they are covered by ExoSelfTest (ExoWaterMist::SelfTests).
 */

/** Time-of-day look pushed into M_LakeMist MIDs (and into the waterfall plume M_MistSoft MIDs). */
struct FExoLakeMistLook
{
	FLinearColor Color = FLinearColor(0.90f, 0.94f, 0.99f, 1.0f);
	float Brightness = 2.9f;
	float MinEmissive = 1.5f;
	float MaxOpacity = 0.30f;
};

/** One deterministic lake-mist puff placement (anchor XY is added by the caller; Z is absolute world cm). */
struct FExoLakeMistPlacement
{
	FVector OffsetCm = FVector::ZeroVector;
	/** Half extents of the flattened puff ellipsoid (cm). */
	FVector RadiiCm = FVector(360.0f, 280.0f, 70.0f);
	float YawDeg = 0.0f;
	/** 0..1 opacity weight (0 = hidden). */
	float Alpha = 0.0f;
	/** 0..2pi phase for drift / bob. */
	float Phase = 0.0f;
	/** Bounded XY drift radius around the anchor (cm). */
	float DriftRadiusCm = 70.0f;
};

namespace ExoWaterMist
{
	/** Golden-hour factor from sun elevation: 1 at ~2 deg, 0 from ~11 deg away (same shape as AExoMountainFog). */
	EXOWORLD_API float ComputeGoldenAmt(float SunElevationDeg);

	/**
	 * HDR-bright unlit mist look. Day: bright neutral white-blue (~2.9 linear, floor 1.5) so the mist reads LIGHTER
	 * than sunlit water/sky instead of as a dark smudge; golden hour: warm; deep night: dim blue-grey with a hard
	 * floor (0.32) so it stays visible, never black. BrightnessScale / OpacityScale are user cvars (default 1).
	 */
	EXOWORLD_API FExoLakeMistLook ComputeLook(float SunElevationDeg, float NightAmt01, float BrightnessScale = 1.0f,
		float OpacityScale = 1.0f);

	/** Lake mist budget by Exo.Water.Quality (0 Low .. 3 Ultra): AUTO 0 / 20 / 36 / 56; explicit cvar clamped 0..64. */
	EXOWORLD_API int32 ResolveBudget(int32 Quality, int32 CvarValue);

	/** Enabled by quality (AUTO: off at Low) / explicit cvar; 0 = off, 1 = on, negative = AUTO. */
	EXOWORLD_API int32 ResolveEnabled(int32 Quality, int32 CvarValue);

	/** Deterministic hash -> [0, 1). */
	EXOWORLD_API float Hash01(uint32 A, uint32 B, uint32 Salt);

	/**
	 * Deterministic placement for one candidate lake grid cell (grid step StepCm, CellX/CellY integer cell coords):
	 *  - jittered inside the cell (no visible grid),
	 *  - larger / taller / denser over deep water (Depth01 0 shore .. 1 deep), smaller near shore,
	 *  - centre 0.2..2.5 m above the water surface,
	 *  - slow bounded orbital drift + bob (TimeSec) for parallax.
	 * DistFade (0 at the range edge .. 1 close) fades alpha smoothly. TimeSec only drives the drift/yaw.
	 */
	EXOWORLD_API FExoLakeMistPlacement ComputePlacement(uint32 Seed, int32 CellX, int32 CellY, float StepCm, float SurfaceZcm,
		float Depth01, float DistFade, float TimeSec);

	/** Pure selftests (colour / budget / placement) wired into ExoSelfTestCommandlet. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
