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

	/** True for edible items (berries, mushroom). */
	EXOWORLD_API bool IsEdible(FName ItemId);
	/**
	 * Applies the food effect of an edible item to the player's survival stats (Stage 5):
	 * berries +2 health / +12 water / +8 energy, mushroom +4 health / +6 water / +6 energy.
	 * Unknown / non-edible ids change nothing. Every stat is clamped to 0..100 on return.
	 */
	EXOWORLD_API void ApplyFoodEffect(FName ItemId, float& InOutHealth, float& InOutWater, float& InOutEnergy);

	/** Stage 5 crafting selftest helper (Agent CRAFTING): fills Pass/Fail lines. */
	EXOWORLD_API void Stage5SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
