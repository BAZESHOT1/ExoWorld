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

	// Stage 5.4 river containment constants (public for docs / tests / diagnostics).
	constexpr float RiverBankClearanceCm = 100.0f;      // bank crests and spill zone sit >= surface + 1.0 m
	constexpr int32 RiverSpillCells = 2;                // spill neighbourhood: +/- 2 hydro cells (16 m)
	constexpr float RiverMinSourceDropCm = 1200.0f;     // source surface >= terminus surface + 12 m
	constexpr float RiverMinStepDropCm = 0.25f;         // minimum surface drop per flow -> flow D8 link (strictly descending)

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

	/** Stage 5.2: river mist segment (centreline piece of a river/stream inside the query box). */
	struct FExoRiverMistSegment
	{
		FVector2D StartCm = FVector2D::ZeroVector;
		FVector2D EndCm = FVector2D::ZeroVector;
		float WidthCm = 0.0f;      // channel width
		float SurfaceZcm = 0.0f;   // water surface elevation
		uint16 RegionId = 0;       // stable river body id
		float Power = 0.0f;        // river power at its source (0..1 normalized or m^3/s, see RIVERS docs)
	};
	/** Stage 5.2: river/stream centreline segments whose bounds intersect the XY box (used for river mist). Deterministic, thread-safe. */
	void CollectRiversInBox(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FExoRiverMistSegment>& OutSegments);

	/**
	 * Stage 5.2: baseline river source (the headwater cell of a river branch).
	 *  - SourceId: stable nonzero id derived from the world seed and the head hydro-cell position;
	 *  - RegionId: river-body id of the head cell (flow cells draining to the same terminus share it);
	 *  - XCm/YCm/SurfaceZcm: head cell centre and baseline water surface;
	 *  - PowerM3s: the source's own power = nominal discharge at the head (m^3/s).
	 */
	struct FExoRiverSourceInfo
	{
		int32 SourceId = 0;
		uint16 RegionId = 0;
		float XCm = 0.0f;
		float YCm = 0.0f;
		float SurfaceZcm = 0.0f;
		float PowerM3s = 0.0f;
		/** Downstream flow links from the head to its terminus (lake inflow cell / outlet) and total surface drop (cm). */
		int32 StepsToTerminus = 1;
		float DropToTerminusCm = 0.0f;
		/** Safe per-cell water-surface gradient (cm/m-cell) that keeps the whole downstream reach within +8 cm of its baseline surface. */
		float SlopeCapacityCm = 0.0f;
	};
	/** Baseline river sources (headwaters) whose head cell centre lies inside the XY box. Deterministic, thread-safe, cached like tiles. */
	void CollectRiverSourcesInBox(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FExoRiverSourceInfo>& OutSources);

	/** Stage 5.2: detailed baseline flow-cell description (ExoRiverInfo, source runtime, tests). */
	struct FExoRiverCellInfo
	{
		int32 GX = 0, GY = 0;                 // global 8 m hydro cell
		EExoWaterBody Type = EExoWaterBody::None;
		EExoWaterBody RecType = EExoWaterBody::None; // downstream D8 receiver type (None = outlet/terminal pool)
		int32 RecGX = 0, RecGY = 0;
		float SurfaceZcm = 0.0f;
		float DepthCm = 0.0f;
		float WidthCm = 0.0f;
		float SpeedCmS = 0.0f;
		uint16 RegionId = 0;                  // river-body id (stable within a body; lake-anchored when the river ends in a lake)
		int32 SourceId = 0;                   // dominant headwater source; 0 = lake-fed outflow (no separate source)
		bool bSourceHead = false;             // this cell is the headwater source cell itself
		int32 SourceGX = 0, SourceGY = 0;     // dominant source head cell
		float SourceSurfaceZcm = 0.0f;        // baseline surface at the source head
		float SourcePowerM3s = 0.0f;          // power at the dominant source (m^3/s), constant along the mainstem
		float DischargeM3s = 0.0f;            // accumulated discharge at this cell (m^3/s) = runoff * upstream cells
		int32 StepsToTerminus = 1;            // downstream flow links from this cell to its terminus (lake inflow / outlet)
		float DropToTerminusCm = 0.0f;        // surface drop from this cell to the terminus (cm)
		float SlopeCapacityCm = 0.0f;         // safe per-cell steady gradient (cm/cell) keeping the reach in banks
	};
	/** Flow-cell info at a global 8 m hydro cell. Returns false when the cell is not a flowing water cell. Deterministic, thread-safe. */
	bool GetRiverCellInfo(uint32 WorldSeed, int32 GX, int32 GY, FExoRiverCellInfo& OutInfo);
}
