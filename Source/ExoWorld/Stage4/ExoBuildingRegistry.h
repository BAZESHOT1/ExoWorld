// ExoWorld Stage 4 — static building block registry (C++ data table; single source for Building tab + B quick menu).
#pragma once

#include "CoreMinimal.h"
#include "Stage4/ExoStage4Types.h"

namespace ExoBuilding
{
	EXOWORLD_API void EnsureInit();

	/** All placeable blocks (Wood / Stone / Frame categories). */
	EXOWORLD_API const TArray<FExoBuildBlockDef>& Blocks();

	/** Find block definition by id; nullptr when unknown. */
	EXOWORLD_API const FExoBuildBlockDef* Find(FName Id);

	/** Russian category label ("Деревянные", "Каменные", "Каркасные"). */
	EXOWORLD_API FString CategoryLabel(EExoBuildCategory Category);

	/** Localized display name for a block id; falls back to the id string. */
	EXOWORLD_API FString DisplayName(FName BlockId);
	/** Localized description for a block id. */
	EXOWORLD_API FString Description(FName BlockId);
}
