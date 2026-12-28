#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "Water/ExoWaterTypes.h"

class FExoWorldGenerator;

/**
 * Stage 3 — deterministic global hydrology (rivers, streams, lakes, waterfalls, watersheds).
 *
 * Hydrology is a pure function of (WorldSeed, world position): it does not depend on chunk
 * streaming order, current terrain edits or runtime state. It is evaluated per 256 m "hydro tile"
 * from the base terrain height field, cached in a thread-safe tile cache, and reused by:
 *   - FExoWorldGenerator (river/lake bed carving while generating SDF chunk samples);
 *   - ExoWaterSimulation (baseline water fills, boundary conditions, water body types/flows);
 *   - AExoWaterWorldActor / mist (baseline lakes for mist and far water);
 *   - mesher wetness mask (UV2) and spawn selection (avoid spawning in water).
 *
 * All functions are thread-safe and may be called from background chunk jobs.
 * See HYDROLOGY.md / RIVERS_AND_LAKES.md.
 */
namespace ExoHydrology
{
	/** Size of one cached hydrology tile in cm (256 m). */
	constexpr float TileSizeCm = 25600.0f;

	/**
	 * Baseline hydrology sample for one 100 cm water cell (cell centre / column at its XY).
	 * Returns Type=None when the cell is not inside a baseline water body. SurfaceZ/BedZ are world cm.
	 */
	FExoHydroSample GetCellSample(uint32 WorldSeed, const FIntVector& Cell);

	/** True when the cell is inside a baseline water body (river/stream/lake/waterfall) and below its surface. */
	bool IsBaselineWaterCell(uint32 WorldSeed, const FIntVector& Cell, FExoHydroSample* OutSample = nullptr);

	/**
	 * Baseline water fill (0..1) of a 100 cm cell: fraction of the cell below the baseline water
	 * surface, 0 outside water bodies. Used to initialise the live simulation and static visuals.
	 */
	float GetBaselineFill(uint32 WorldSeed, const FIntVector& Cell, FExoHydroSample* OutSample = nullptr);

	/** Baseline free surface elevation (world Z, cm) at world XY; -1e9 if no water body at that XY. */
	float GetBaselineSurfaceZ(uint32 WorldSeed, float XCm, float YCm);

	/** Baseline hydrology column sample at world XY (centre of the 1 m column). */
	FExoHydroSample SampleColumn(uint32 WorldSeed, float XCm, float YCm);

	/**
	 * Terrain carving hook called from FExoWorldGenerator::GenerateChunk for every SDF sample.
	 * Hydrologically carves river channels and lake basins into the base terrain:
	 *  - InSdfCm   base signed distance in cm (positive = air, negative = solid), from the generator;
	 *  - InOutMaterial material of the sample (unchanged for air); bed samples become sand/stone/soil.
	 * Returns the carved signed distance in cm. Must be a pure deterministic function of
	 * (WorldSeed, WorldPosCm, InSdfCm, InOutMaterial) so chunk borders stay bit-identical.
	 */
	float CarveSdfCm(const FExoWorldGenerator& World, uint32 WorldSeed, const FVector& WorldPosCm, float InSdfCm, uint8& InOutMaterial);

	/** Wetness 0..1 at a world position for terrain/rock shading (baseline water + capillary fringe). */
	float GetBaselineWetness(uint32 WorldSeed, float XCm, float YCm, float ZCm);

	/** Debug/README: describe the hydrology algorithm parameters (for HUD / docs). */
	FString DescribeAlgorithm();

	struct FDebugLake
	{
		FVector2D CenterCm = FVector2D::ZeroVector;
		float RadiusCm = 0.0f;
		float SurfaceZcm = 0.0f;
	};
	/** Lakes whose centre lies inside the XY box (used for mist placement / debug). Deterministic. */
	void CollectLakesInBox(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FDebugLake>& OutLakes);
}
