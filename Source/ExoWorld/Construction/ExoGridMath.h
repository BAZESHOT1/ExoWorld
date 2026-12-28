// ExoWorld Stage 5 — building grid math (local coordinate system, alignment, rotation, snapping).
// Implemented by Agent GRID in Construction/ExoGridMath.cpp. Pure functions -> testable headless.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoGrid
{
	/** Cell edge length in cm for a grid kind (0 = Big 1 m = 100 cm, 1 = Small 0.25 m = 25 cm). */
	constexpr float CellCm(int32 GridKind) { return GridKind == 0 ? 100.0f : 25.0f; }

	/**
	 * Builds the local basis of a new structure from a surface hit:
	 *  - contact point (world cm), surface normal; local +Z = up axis, local +X = forward (yaw of player), local +Y = right.
	 *  - Surface mode: +Z = surface normal (clamped so slopes steeper than ~50° fall back to horizontal blend),
	 *    +X = player forward projected onto the contact plane.
	 *  - World mode: identity axes (world horizontal), origin = contact snapped to grid step.
	 *  - Free mode: contact point + yaw/pitch/roll given by the player.
	 *  - Result origin is snapped to CellCm(GridKind) grid along the local axes.
	 */
	struct FBasis
	{
		FVector OriginCm = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
	};
	EXOWORLD_API FBasis ComputeFirstBasis(const FVector& ContactCm, const FVector& Normal, const FQuat& ViewRotation, EExoBuildAlign Align, int32 GridKind);

	/** Applies yaw/pitch/roll steps (degrees, multiples of 45 or arbitrary for fine tuning) to a preview rotation. */
	EXOWORLD_API FQuat AddLocalRotation(const FQuat& Base, float YawDeg, float PitchDeg, float RollDeg);

	/**
	 * Given a structure, an aim hit (world point + normal + aimed block/cell), preview footprint size (cells) and local rotation,
	 * computes the snapped preview min-corner cell. Modes: face-adjacent placement (primary), corner/edge alignment, center, free local plane.
	 * Returns true when a snapped candidate exists.
	 */
	EXOWORLD_API bool SnapPreviewToStructure(const FExoStructure& S, const FVector& AimPointCm, const FVector& AimNormalCm, const FIntVector& SizeCells,
		const FQuat& LocalRot, bool bHorizontalSnap, FIntVector& OutCell, int32& OutSnapKind);

	/** Computes the frame transform (world) of a preview block from structure + cell + local rot. */
	EXOWORLD_API FTransform PreviewWorldTransform(const FExoStructure& S, const FIntVector& Cell, const FQuat& LocalRot, const FIntVector& SizeCells, int32 GridKind);

	/** Selftest helper: fills Pass/Fail lines. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
