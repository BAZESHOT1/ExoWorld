// ExoWorld Stage 5 — private helpers for FExoStructure occupancy, merge/split and build-cost math (Agent GRID).
// Pure logic on the shared data model; implemented in Construction/ExoStructure.cpp. Tested by ExoGrid::SelfTests.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

struct FExoBlockDef;

namespace ExoStructureOps
{
	// ------------------------------------------------------------------ occupancy / blocks
	/** Footprint of a block def on a grid kind; falls back to (1,1,1) for unknown defs. */
	FIntVector BlockSizeCells(const FExoBlockDef* Def, int32 GridKind);

	/** Local (structure-space) cm bounds of the axis-aligned block cell box. */
	FBox BlockLocalBounds(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def = nullptr);

	/** World-space AABB of one block (transforms the 8 corners of the local cell box). */
	FBox BlockWorldBounds(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def = nullptr);

	/** Reindexes Blocks[i].Index = i and rebuilds CellToBlock from block defs' footprints. Returns occupied cell count. */
	int32 RebuildOccupancy(FExoStructure& S);

	/** Clears CellToBlock and fills it from the blocks (does not touch Block.Index). Returns occupied cell count. */
	int32 FillOccupancyFromBlocks(FExoStructure& S);

	/**
	 * Splits the structure into connected components of blocks: two blocks are connected when any of their occupied cells
	 * share a face (6-neighbourhood), regardless of build stage. Returns components as sorted block-index arrays,
	 * ordered by their lowest block index (component containing block 0 first). Empty structure -> empty array.
	 */
	TArray<TArray<int32>> SplitDisconnected(const FExoStructure& S);

	// ------------------------------------------------------------------ merge
	/**
	 * Two structures can be merged when they use the same grid kind, their lattice axes coincide (rotation dot ~ 1) and
	 * the other structure's origin maps onto the keeper's cell lattice. OutCellOffset = cell offset of Other's cell (0,0,0)
	 * in Keeper's lattice (add to Other block cells to express them in Keeper's lattice).
	 */
	bool CanMergeStructures(const FExoStructure& Keeper, const FExoStructure& Other, FIntVector& OutCellOffset);

	/** True when any block of Other (shifted by OtherToKeeperOffset) face-touches any occupied cell of Keeper. */
	bool AreStructuresTouching(const FExoStructure& Keeper, const FExoStructure& Other, const FIntVector& OtherToKeeperOffset);

	/** Appends all blocks of Other to Keeper with Cell += CellOffset and reindexes/rebuilds Keeper. Other is left untouched. */
	void MergeBlocksInto(FExoStructure& Keeper, const FExoStructure& Other, const FIntVector& CellOffset);

	/** Creates a new structure holding the selected blocks of Source (reindexed, occupancy rebuilt, new id). */
	TSharedPtr<FExoStructure> ExtractComponent(const FExoStructure& Source, const TArray<int32>& BlockIndices, int32 NewId);

	// ------------------------------------------------------------------ world queries
	/** True when WorldBox does not intersect any block of any structure in Structures (except IgnoreStructureId). */
	bool IsWorldBoxFreeOfStructures(const TMap<int32, TSharedPtr<FExoStructure>>& Structures, const FBox& WorldBox,
		int32 IgnoreStructureId = 0, float ToleranceCm = 0.5f);

	// ------------------------------------------------------------------ build cost / mallet formula
	/** Index of the "frame" ingredient (first cost entry with Count > 0); INDEX_NONE when the cost is empty. */
	int32 FrameIngredientIndex(const TArray<FExoCraftIngredient>& Cost);

	/** Mallet hit index (0..3) that advances the given progress: 0 for progress 0, 1 for 1..25, 2 for 26..50, 3 for 51..99. */
	int32 MalletStepForProgress(int32 Progress);

	/**
	 * Materials consumed by mallet hit HitIndex (0..3) on a block with total cost Cost (contract §3):
	 *   placement already consumed 1 unit of the frame ingredient: R_i = C_i - (i == FrameIdx ? 1 : 0)
	 *   hit s consumes floor(R_i * (s+1) / 4) - floor(R_i * s / 4) of each ingredient.
	 * Only positive entries are appended to OutCost. Takes GridKind only through the cost array (caller passes CostFor(def, grid)).
	 */
	void GetMalletStepCost(const TArray<FExoCraftIngredient>& Cost, int32 HitIndex, TArray<FExoCraftIngredient>& OutCost);
}
