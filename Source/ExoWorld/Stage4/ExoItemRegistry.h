// ExoWorld Stage 4 — static item & crafting recipe registry (C++ data tables, no UI-side recipes).
// Implemented in ExoItemRegistry.cpp (Agent CORE). UI reads only through this API.
#pragma once

#include "CoreMinimal.h"
#include "Stage4/ExoStage4Types.h"

namespace ExoItems
{
	/** Idempotent lazy init (thread-safe); every API below calls it. */
	EXOWORLD_API void EnsureInit();

	/** All item definitions in definition order. */
	EXOWORLD_API const TArray<FExoItemDef>& All();

	/** Find definition by id; nullptr when unknown. */
	EXOWORLD_API const FExoItemDef* Find(FName Id);

	/** All crafting recipes. */
	EXOWORLD_API const TArray<FExoCraftRecipe>& Recipes();

	/** Find recipe by id; nullptr when unknown. */
	EXOWORLD_API const FExoCraftRecipe* FindRecipe(FName Id);

	/** Human-readable Russian category label ("Ресурсы", "Руды", "Компоненты", "Инструменты", "Прочее"). */
	EXOWORLD_API FString CategoryLabel(EExoItemCategory Category);

	/** Localized display name for an item id ("Камень" / "Stone"); falls back to the id string. */
	EXOWORLD_API FString DisplayName(FName ItemId);
	/** Localized description for an item id. */
	EXOWORLD_API FString Description(FName ItemId);
	/** Localized recipe description (follows the live UI language). */
	EXOWORLD_API FString RecipeDescription(const FExoCraftRecipe& Recipe);
	/** Localized recipe category label for a recipe. */
	EXOWORLD_API FString RecipeCategoryLabel(const FExoCraftRecipe& Recipe);
}
