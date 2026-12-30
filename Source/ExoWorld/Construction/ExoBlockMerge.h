// ExoWorld Stage 6.0 — pure wall-merge logic (Agent BLOCK-GEN). No rendering, no engine world: headless-testable.
//
// Several adjacent mergeable construction blocks (Block/Wall/Floor/Ceiling families + the new Plate family) that lie
// in one lattice plane along a straight lattice line are grouped into a single wall / floor / beam RUN. The renderer
// (AExoStructureActor) emits ONE scaled instance per run using a flush per-cell mesh (EXACT full-cell bounds, no
// bevels, no inset) and a seamless triplanar material tiled in actor-local space (1 texture repeat per metre), so
// neighbouring blocks/runs adjoin without geometric gaps and without texture seams or stretched UVs.
//
// Merge classes are per material x shape so wood never merges with stone or metal:
//   Block       -> cube     (merges along X, Y, Z)        Wall    -> 18 cm slab  (merges along X, Z inside one Y plane)
//   Plate       -> 12 cm slab (X, Z)                      Floor   -> 16 cm slab  (X, Y inside one Z plane)
//   Ceiling     -> 16 cm slab (X, Y)
// Only COMPLETE blocks with an identity LocalRot take part; frame/partial stages, rotated blocks, doors, windows,
// glass, stairs, slopes, corners, frames, pipes and all functional blocks keep the legacy per-block rendering.
// Single mergeable blocks are emitted as length-1 runs so every mergeable block uses the same flush look.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoBlockMerge
{
	enum class EMergeClass : uint8
	{
		None = 0,
		WoodBlock,
		StoneBlock,
		MetalBlock,
		WoodWall,
		StoneWall,
		WoodFloor,
		StoneFloor,
		WoodCeiling,
		StoneCeiling,
		WoodPlate,
		StonePlate,
		MetalPlate,
		Num
	};

	/** One straight merged run (length 1 = a single mergeable block). */
	struct FRun
	{
		EMergeClass Class = EMergeClass::None;
		/** Run direction: 0 = X, 1 = Y, 2 = Z. */
		int32 Axis = 0;
		/** Min cell of the run (lattice coordinates). */
		FIntVector Start = FIntVector::ZeroValue;
		/** Size of the run in cells: Length along Axis, 1 on the other two axes. */
		FIntVector Size = FIntVector(1, 1, 1);
		/** Cells along Axis (== Size[Axis]). */
		int32 Length = 1;
		/** Indices into FExoStructure::Blocks covered by this run (ordered along +Axis). */
		TArray<int32> BlockIndices;
	};

	/** Merge class of a block definition (None for non-mergeable families/ids). Deterministic, id based. */
	EXOWORLD_API EMergeClass ClassForDef(const FExoBlockDef& Def);

	/** Flush per-cell complete mesh path for a class: SM_Con_merge_{cube,wall,plate,floor,ceiling} (empty for None). */
	EXOWORLD_API FString MeshPathForClass(EMergeClass Class);

	/** Seamless triplanar material instance path for a class: MI_Con_Merge_{WoodPlanks,StoneBrick,MetalPanel,MetalDark} (empty for None). */
	EXOWORLD_API FString MaterialPathForClass(EMergeClass Class);

	/** Allowed run axes bitmask: bit 0 = X, bit 1 = Y, bit 2 = Z. */
	EXOWORLD_API uint8 AllowedAxes(EMergeClass Class);

	/** True when the block is complete, has an identity LocalRot and resolves to a merge class. */
	EXOWORLD_API bool IsMergeCandidate(const FExoBlockInstance& Block, const FExoBlockDef* Def);

	/**
	 * Greedy straight wall-run merge over a structure snapshot.
	 *  - OutHandled has one entry per block: 1 when the block is covered by a run (the renderer must NOT emit it in the
	 *    normal per-block loop), 0 otherwise (render legacy path).
	 *  - Every merge candidate is covered by exactly one run (length >= 1).
	 *  - Order: class (enum order) -> axis (X, Y, Z in AllowedAxes order) -> blocks sorted lexicographically by cell.
	 *    A run is started only at a block whose -Axis neighbour is not an unhandled candidate of the same class, then
	 *    extended along +Axis over unhandled same-class candidates; runs of length 1 are deferred and emitted last
	 *    (Axis 0, Size 1x1x1).
	 */
	EXOWORLD_API void ComputeRuns(const FExoStructure& S, TArray<FRun>& OutRuns, TArray<uint8>& OutHandled);

	/** Headless selftests (ExoSelfTest commandlet). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
