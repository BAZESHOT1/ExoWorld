// ExoWorld Stage 5 — refiner & assembler recipe registry (data-driven, no recipes hard-coded in machine logic or UI).
// Implemented by Agent INDUSTRY in Construction/ExoIndustryRegistry.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoIndustry
{
	EXOWORLD_API void EnsureInit();
	EXOWORLD_API const TArray<FExoMachineRecipe>& Recipes();
	EXOWORLD_API const FExoMachineRecipe* FindRecipe(FName Id);
	/** Refiner recipe consuming InputItem (nullptr when that item cannot be refined). */
	EXOWORLD_API const FExoMachineRecipe* FindRefinerRecipe(FName InputItemId);
	/** All recipes available in the assembler. */
	EXOWORLD_API TArray<const FExoMachineRecipe*> AssemblerRecipes();
	/** Assembler recipes that produce OutputItem. */
	EXOWORLD_API TArray<const FExoMachineRecipe*> RecipesProducing(FName OutputItemId);
	EXOWORLD_API FString RecipeName(const FExoMachineRecipe& Recipe);
	/** Localized recipe name by id (empty string when unknown). */
	EXOWORLD_API FString RecipeNameById(FName RecipeId);
	/** Complete ingredient list of a recipe: InputItem/InputCount followed by ExtraInputs (duplicates merged). */
	EXOWORLD_API void GetRecipeIngredients(const FExoMachineRecipe& Recipe, TArray<FExoCraftIngredient>& OutIngredients);
	/** True when Machine == "refiner". */
	EXOWORLD_API bool IsRefinerRecipe(const FExoMachineRecipe& Recipe);
	/** True when Machine == "assembler". */
	EXOWORLD_API bool IsAssemblerRecipe(const FExoMachineRecipe& Recipe);
	/** True when ItemId is the primary input of a refiner recipe. */
	EXOWORLD_API bool IsRefinerInput(FName ItemId);
	/** True when ItemId appears in the ingredient list of any assembler recipe. */
	EXOWORLD_API bool IsAssemblerIngredient(FName ItemId);
}
