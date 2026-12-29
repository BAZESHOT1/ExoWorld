#pragma once

#include "CoreMinimal.h"
#include "Water/ExoHydrology.h"

/**
 * Internal helpers of the Stage 3 hydrology module (Agent A3).
 *
 * NOT part of the public contract in ExoHydrology.h. Only ExoWorldGenerator.cpp (carve hook +
 * spawn avoidance), ExoHydrology.cpp and the self-test include this header. Other systems
 * (water simulation, mesher, water world actor, HUD) must use ExoHydrology.h only.
 *
 * Everything prefixed Debug* is a deterministic diagnostic helper for HYDROLOGY.md /
 * ExoSelfTest and has no runtime cost unless called.
 */
namespace ExoHydrology
{
	/** Carved samples within this distance (cm) of the carve surface take the bed/bank material; deeper samples keep geology. */
	constexpr float CarveMaterialShellCm = 250.0f;
	/** Only bed samples at least this far (cm) below the water surface get the bed material (Sand); shallower margins stay Soil. */
	constexpr float CarveBedMinDepthCm = 24.0f;

	/**
	 * Per-column carve profile for one world XY. Carving of a sample (X, Y, Z) is:
	 *   carveSdfCm = (Zcm - TargetZcm) * InvSlope;   final = max(baseSdfCm, carveSdfCm)
	 * The column is bActive only when the carve target lies within 1 m of the natural terrain (and,
	 * for bank columns, the bank blend has not faded out); inactive columns leave the base SDF and
	 * material untouched.
	 */
	struct FCarveColumn
	{
		float TargetZcm = 0.0f;
		float InvSlope = 1.0f;
		uint8 BedMaterial = 2;        // EExoMaterial of the submerged bed (Sand/Soil/Stone)
		uint8 BankMaterial = 1;       // EExoMaterial of the dry carved bank / exposed bed margin (Soil, or Stone on steep rock)
		bool bInsideFootprint = false;
		bool bUseBedMaterial = false; // column surface is > CarveBedMinDepthCm below the water -> BedMaterial, else BankMaterial
		bool bActive = false;
	};

	/** Evaluates the carve profile of one world column. Thread-safe. NaturalHeightCm = base ground height at (X,Y). */
	void PrepareCarveColumn(uint32 WorldSeed, float XCm, float YCm, float NaturalHeightCm, FCarveColumn& Out);

	/** Applies a prepared carve column to one SDF sample (cm, air positive). Pure arithmetic. */
	FORCEINLINE float ApplyCarveColumnCm(const FCarveColumn& Col, float ZCm, float InSdfCm, uint8& InOutMaterial)
	{
		if (!Col.bActive)
		{
			return InSdfCm;
		}
		const float CarveSdf = (ZCm - Col.TargetZcm) * Col.InvSlope;
		if (CarveSdf > InSdfCm)
		{
			if (CarveSdf >= 0.0f)
			{
				InOutMaterial = static_cast<uint8>(EExoMaterial::Air);
			}
			else if (CarveSdf > -CarveMaterialShellCm)
			{
				// Material is chosen per column from the depth of the carved surface below the water, so every solid
				// sample of a column (including the 1 m surface lattice sample) shares one material: submerged bed
				// -> sand/soil/stone; dry bank and shallow exposed margin -> soil. The material boundary therefore
				// follows the underwater depth contour instead of forming a bright sawtooth band on dry ground.
				InOutMaterial = Col.bUseBedMaterial ? Col.BedMaterial : Col.BankMaterial;
			}
			return CarveSdf;
		}
		return InSdfCm;
	}

	/** One-shot variant: prepares the column and applies the carve. Used by SampleField / CarveSdfCm. */
	float ApplyCarveCm(uint32 WorldSeed, float XCm, float YCm, float ZCm, float NaturalHeightCm, float InSdfCm, uint8& InOutMaterial);

	/**
	 * Stage 5.2: carved ground elevation (cm) at world XY: the hydrology carve target when the column is
	 * carved (river/lake bank or bed), otherwise the natural terrain height. Used as the bank-crest basis
	 * of the live bank-confinement rule and for source head caps. Thread-safe, deterministic.
	 */
	float GetCarvedGroundHeightCm(uint32 WorldSeed, float XCm, float YCm);

	/** Cheap test: does any hydrology water footprint (plus bank margin) overlap the XY box? Builds/looks up the overlapping tiles. */
	bool ChunkNeedsCarve(uint32 WorldSeed, float MinXCm, float MaxXCm, float MinYCm, float MaxYCm);

	// ------------------------------------------------------------------ diagnostics (tests / docs)

	struct FTileStats
	{
		int32 CoreCells = 0;
		int32 StreamCells = 0;
		int32 RiverCells = 0;
		int32 WaterfallCells = 0;
		int32 LakeCells = 0;
		int32 LakeBodies = 0;
		int32 LakeBodyMaxArea = 0;
		int32 FlowBodies = 0;
		float MaxLakeDepthCm = 0.0f;
	};

	/** Counts core hydrology cells of one 256 m tile by type (builds the tile if needed). */
	void DebugGetTileStats(uint32 WorldSeed, int32 TileX, int32 TileY, FTileStats& OutStats);

	struct FFlowValidation
	{
		int32 CoreCells = 0;
		int32 WaterCells = 0;
		int32 FlowCells = 0;
		int32 CheckedLinks = 0;
		int32 UphillLinks = 0;
		float MaxUphillCm = 0.0f;
		int32 FreeboardViolations = 0;
		float MaxFreeboardOverCm = 0.0f;
		int32 BedAboveSurface = 0;
		int32 LakeCellsChecked = 0;
		int32 LakeLevelSteps = 0;
		float MaxLakeLevelStepCm = 0.0f;
	};

	/**
	 * Validates the core cells of one tile: D8 links never gain surface elevation downstream,
	 * flowing surfaces stay below the local terrain, beds stay below surfaces, lake bodies are flat.
	 */
	void DebugValidateTile(uint32 WorldSeed, int32 TileX, int32 TileY, FFlowValidation& Out);

	struct FDebugLakeInfo
	{
		FVector2D CenterCm = FVector2D::ZeroVector;
		float RadiusCm = 0.0f;
		float SurfaceZcm = 0.0f;      // lake level (flat)
		float MaxDepthCm = 0.0f;      // deepest core cell of the body (level - terrain)
		int32 CellCount = 0;
		uint16 RegionId = 0;
	};

	/** Grouped lake bodies whose centre lies in BoxCm, with depth / radius statistics from the surrounding tiles. */
	void DebugCollectLakeInfos(uint32 WorldSeed, const FBox2D& BoxCm, TArray<FDebugLakeInfo>& OutLakes);

	struct FDebugWaterfall
	{
		int32 GX = 0, GY = 0;
		float XCm = 0.0f, YCm = 0.0f;
		float TopZcm = 0.0f;          // waterfall cell surface
		float BottomZcm = 0.0f;       // downstream water surface
		float DropCm = 0.0f;
		uint16 RegionId = 0;
	};

	/** All Waterfall-typed core cells of the tiles in [TX0..TX1] x [TY0..TY1] (deterministic tile-order scan). */
	void DebugCollectWaterfalls(uint32 WorldSeed, int32 TX0, int32 TX1, int32 TY0, int32 TY1, TArray<FDebugWaterfall>& OutWaterfalls);

	/**
	 * Stage 5.4 river generation audit over the core cells of the tiles [TX0..TX1] x [TY0..TY1].
	 * Independently measures the Stage 5.4 guarantees from the cached tiles + public queries:
	 * upland sources (drop to terminus, watershed percentile, no lake adjacency, catchment relief),
	 * strictly descending surfaces, topology (receivers flow/lake/edge/none, confluences, source reach
	 * terminations, cross-tile receiver consistency), bank safety (1-cell ring + perpendicular bank
	 * clearance, spill-neighbourhood natural terrain, dry 1 m columns) and prints failure details.
	 */
	struct FRiverAudit
	{
		int32 FlowCells = 0, StreamCells = 0, RiverCells = 0, WaterfallCells = 0;
		int32 SourceHeads = 0;
		float MinSourceDropCm = 1.0e9f;
		int32 SourceDropViolations = 0;
		int32 SourceBasinViolations = 0;
		float MinSourceBasinFrac = 1.0f;
		int32 SourceAdjacentLake = 0;
		int32 SourceLowRelief = 0;
		float MinSourceReliefCm = 1.0e9f;
		int32 SourceWithUpstreamFlow = 0;       // source heads that have an upstream flowing cell (must be 0)
		int32 SourceReachHigherThanHead = 0;    // source reaches where a downstream cell surface > head surface + 1 cm (must be 0)
		int32 FlowLinks = 0, UphillLinks = 0, FlatLinks = 0;
		float MinLinkDropCm = 1.0e9f, MaxLinkRiseCm = 0.0f;
		float MinSourcePathDropCm = 1.0e9f;
		int32 SourcePathZeroDrop = 0;
		int32 LakeEntryLinks = 0, LakeEntryBelowLake = 0;
		float MinLakeEntryMarginCm = 1.0e9f;
		int32 ReceiversFlow = 0, ReceiversLake = 0, ReceiversEdge = 0, ReceiversNone = 0;
		int32 Confluences = 0;
		int32 SourceEndMerge = 0, SourceEndMergeNotBigger = 0, SourceEndLake = 0, SourceEndEdge = 0, SourceEndHanging = 0;
		int32 SourceEndSeam = 0;              // trace stopped at a tile-border copy mismatch (existing 2-cell ring seam; reported, not hanging)
		int32 CrossTileLinks = 0, CrossTileMismatch = 0;
		int32 RingChecks = 0, RingViolations = 0;
		float MinRingClearanceCm = 1.0e9f;
		int32 PerpChecks = 0, PerpViolations = 0;
		float MinPerpClearanceCm = 1.0e9f;
		int32 SpillChecks = 0, SpillViolations = 0;
		float MinSpillMarginCm = 1.0e9f;
		int32 ColChecks = 0, ColViolations = 0;
		float MinColMarginCm = 1.0e9f;
		TArray<FString> Details;
	};
	void DebugAuditRiverBlock(uint32 WorldSeed, int32 TX0, int32 TX1, int32 TY0, int32 TY1, FRiverAudit& Out);
}
