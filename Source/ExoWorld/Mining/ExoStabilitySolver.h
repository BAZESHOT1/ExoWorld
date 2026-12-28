#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"

/** Read-only view of the world used by the local stability solver. Implemented by UExoChunkSubsystem. */
class EXOWORLD_API IExoVoxelWorldQuery
{
public:
	virtual ~IExoVoxelWorldQuery() = default;

	/** True when the point is inside solid terrain (SDF < 0 including edits). */
	virtual bool IsSolidAtCm(const FVector& WorldPosCm) const = 0;

	/** Material at a solid point, or Air if the point is air. */
	virtual EExoMaterial GetMaterialAtCm(const FVector& WorldPosCm) const = 0;
};

struct FExoCollapseFragmentHint
{
	FVector LocationCm = FVector::ZeroVector;
	EExoMaterial Material = EExoMaterial::Stone;
	float Scale = 1.0f;
};

/**
 * Result of one local stability evaluation after a dig. CollapseOps are air-carving operations
 * with bCollapse=true that the authoritative simulation applies (and replicates) afterward.
 */
struct FExoStabilityResult
{
	bool bCollapseTriggered = false;
	FString Reason;
	TArray<FExoDigOp> CollapseOps;
	TArray<FExoCollapseFragmentHint> Fragments;
	int32 DetachedCells = 0;
	float SpanMeters = 0.0f;
	float ThresholdMeters = 0.0f;
	FVector FocusCm = FVector::ZeroVector;
};

/**
 * Lightweight local stability model (NOT a full geotechnical simulation):
 *  1. Connectivity / detachment: flood-fill solid cells in a local neighbourhood around the new
 *     cavity. Connected solid components that do not touch the neighbourhood boundary are
 *     detached blocks; they are carved and reported as physical fragments.
 *  2. Roof span: measure the largest horizontal air span of the cavity around the dig and compare
 *     with the support span of the roof rock (from material physical data). When exceeded, one or
 *     more ellipsoid rooves above the cavity collapse, producing debris and widening the cavity.
 *     Soil/sand collapse at smaller spans than stone.
 * The solver is deterministic, allocation-light, and called only after an authoritative dig.
 */
class EXOWORLD_API FExoStabilitySolver
{
public:
	static FExoStabilityResult Evaluate(
		const IExoVoxelWorldQuery& World,
		const FExoDigOp& DigOp,
		int32 InstabilityRadiusCells,
		bool bEnableCollapses,
		uint32 EvalSeed);
};
