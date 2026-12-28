#pragma once

/**
 * Tunable constants of the world generator that other systems (docs, tests, debug overlays,
 * future settings UI) may want to reference. Internal shaping constants live in
 * ExoWorldGenerator.cpp next to the code that uses them.
 *
 * Units: see the names. World space is Unreal centimetres; noise frequencies are 1/metre.
 */
namespace ExoWorldGen
{
	// ---------------------------------------------------------------- field / SDF
	/** Stored |SDF| clamp in metres (int16 units are 1/256 m, so 11 m = 2816 units). */
	constexpr float FieldClampMeters = 11.0f;

	/** Authored terrain height range (metres). */
	constexpr float HeightMinMeters = -9.0f;
	constexpr float HeightMaxMeters = 88.0f;

	/**
	 * Maximum outward reach of the 3D rock perturbation (metres): RockAmp <= 2.0 m times
	 * (1.25 * |fbm| + 1.1 * |band|) <= 2.0 * 1.8 = 3.6 m.
	 */
	constexpr float MaxRockPerturbMeters = 3.7f;

	/**
	 * Conservative upper bound for any solid sample (metres): authored height max plus rock
	 * perturbation plus a rounding margin. Used by IsChunkAllAir.
	 */
	constexpr float MaxTerrainTopMeters = HeightMaxMeters + MaxRockPerturbMeters + 0.3f;
	constexpr float MaxTerrainTopCm = MaxTerrainTopMeters * 100.0f;

	/** Spawn clearance above the sampled surface height (cm). */
	constexpr float SpawnClearanceCm = 140.0f;

	// ---------------------------------------------------------------- caves (metres)
	/** Caves are fully faded out below this depth below the (slope-corrected) surface. */
	constexpr float CaveMaxDepthMeters = 68.0f;

	/** SDF blending radius between the surface field and the cave air field (metres). */
	constexpr float CaveBlendK = 0.8f;

	/** Depth range over which the tunnel radius grows from TubeRadiusMin to TubeRadiusMax. */
	constexpr float TubeRadiusMinMeters = 3.3f;
	constexpr float TubeRadiusMaxMeters = 5.0f;

	/** Chamber ("cheese") cave: field threshold and air-metres per unit of field above it. */
	constexpr float ChamberThreshold = 0.37f;
	constexpr float ChamberScaleMeters = 50.0f;
	constexpr float ChamberMinDepthMeters = 10.0f;

	/** Near-surface fade: flat ground keeps a roof of ~4.5 m, cliffs ~0 m, entrance zones ~0.7 m. */
	constexpr float CaveFlatFadeStartMeters = 4.5f;
	constexpr float CaveFadeRangeMeters = 6.5f;

	/** 3D rock perturbation banding wavelength (metres). */
	constexpr float RockBandPeriodMeters = 2.7f;
}
