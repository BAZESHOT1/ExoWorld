// ExoWorld Stage 5 — private grid helpers shared by the build component and ExoGrid::SelfTests (Agent GRID).
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoGridMath.h"

struct FExoBlockDef;

namespace ExoGrid
{
	/** Build component snap modes (mirrors EExoBuildSnap in Stage4/ExoBuildComponent.h). */
	enum class ESnapMode : int32
	{
		AutoFace = 0, // try Face(min-aligned) -> Center -> Edge -> Corner, first free wins
		Face = 1,     // flush against the aimed face, min-aligned on the tangential axes
		Edge = 2,     // flush against the face, snapped to the nearest edge along the dominant tangential axis
		Corner = 3,   // flush against the face, snapped to the nearest corner of the aimed face
		Center = 4,   // preview centered on the aimed face
		Free = 5      // free local projection of the aim point onto the lattice (cell under the crosshair)
	};

	/** OutSnapKind values returned by SnapPreviewToStructure / SnapPreviewToStructureMode. */
	enum class ESnapKind : int32
	{
		FaceAligned = 0,
		FaceCenter = 1,
		FaceEdge = 2,
		FaceCorner = 3,
		FreeCell = 4
	};

	/** Snaps ContactCm to the CellCm(GridKind) lattice along the axes of Rotation (floor per local axis). */
	EXOWORLD_API FVector SnapOriginToGrid(const FVector& ContactCm, const FQuat& Rotation, int32 GridKind);

	/**
	 * Full snap entry point with an explicit snap mode. Same contract as SnapPreviewToStructure plus Mode.
	 * Returns true when a candidate cell was produced; the caller checks S.IsCellFree(OutCell, SizeCells).
	 * For AutoFace the first non-overlapping candidate is returned, or the primary face candidate when all overlap.
	 * bHorizontalSnap: only horizontal (structure-local +/-Z) faces are used for snapping; aiming at a vertical face
	 * snaps to the top (+Z) face of the aimed block instead.
	 */
	EXOWORLD_API bool SnapPreviewToStructureMode(const FExoStructure& S, const FVector& AimPointCm, const FVector& AimNormalCm,
		const FIntVector& SizeCells, const FQuat& LocalRot, bool bHorizontalSnap, int32 SnapMode, FIntVector& OutCell, int32& OutSnapKind);

	/** Structure-local outward face normal of a block at a world-space hit point (dominant axis of the box offset). */
	EXOWORLD_API FVector EstimateBlockFaceNormalLocal(const FExoStructure& S, const FExoBlockInstance& Block, const FVector& HitWorldCm, const FExoBlockDef* Def);

	/** World-space outward face normal (S.Rotation * local normal). */
	EXOWORLD_API FVector EstimateBlockFaceNormalWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FVector& HitWorldCm, const FExoBlockDef* Def);
}
