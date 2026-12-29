// ExoWorld Stage 5 — construction & functional block registry (data only; no UI code).
// Implemented by Agent BLOCKS in Construction/ExoBlockRegistry.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoBlocks
{
	EXOWORLD_API void EnsureInit();
	/** All placeable blocks: wood & stone families (block/wall/floor/ceiling/corner/stairs/slope/frame) + functional devices. */
	EXOWORLD_API const TArray<FExoBlockDef>& All();
	EXOWORLD_API const FExoBlockDef* Find(FName Id);
	/** Localized (RU/EN via ExoLoc) name / description / category label. */
	EXOWORLD_API FString DisplayName(FName Id);
	EXOWORLD_API FString Description(FName Id);
	EXOWORLD_API FString CategoryLabel(EExoBlockCategory Category);
	/** Footprint in cells for a structure grid kind (0 = Big 1 m, 1 = Small 0.25 m). */
	EXOWORLD_API FIntVector SizeCellsFor(const FExoBlockDef& Def, int32 GridKind);
	/** Stage 5.8: false for big-grid-only defs (hydro_generator) on the Small (0.25 m) grid; placement and costs are rejected there. */
	EXOWORLD_API bool IsAllowedOnGrid(const FExoBlockDef& Def, int32 GridKind);
	/** Total material cost for a structure grid kind (0 = Big, 1 = Small). */
	EXOWORLD_API const TArray<FExoCraftIngredient>& CostFor(const FExoBlockDef& Def, int32 GridKind);
	/** Sum of all ingredient counts (used for mallet progress steps). */
	EXOWORLD_API int32 TotalCostUnits(const TArray<FExoCraftIngredient>& Cost);
	/** Selftest helper: fills Pass/Fail lines. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
