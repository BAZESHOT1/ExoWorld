// ExoWorld Stage 5/5.2 — refiner & assembler recipe registry (data-driven, no recipes hard-coded in machine logic or UI).
// Implemented by Agent INDUSTRY in Construction/ExoIndustryRegistry.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoIndustry
{
	EXOWORLD_API void EnsureInit();
	/** All machine recipes in definition order: 9 refiner + 12 regular assembler + 7 rare (advanced assembler). */
	EXOWORLD_API const TArray<FExoMachineRecipe>& Recipes();
	EXOWORLD_API const FExoMachineRecipe* FindRecipe(FName Id);
	/** Refiner recipe consuming InputItem (nullptr when that item cannot be refined). */
	EXOWORLD_API const FExoMachineRecipe* FindRefinerRecipe(FName InputItemId);
	/** All assembler-type recipes (regular "assembler" + rare "assembler_advanced") in definition order. */
	EXOWORLD_API TArray<const FExoMachineRecipe*> AssemblerRecipes();
	/** Assembler-type recipes that produce OutputItem (regular + rare). */
	EXOWORLD_API TArray<const FExoMachineRecipe*> RecipesProducing(FName OutputItemId);
	EXOWORLD_API FString RecipeName(const FExoMachineRecipe& Recipe);
	/** Localized recipe name by id (empty string when unknown). */
	EXOWORLD_API FString RecipeNameById(FName RecipeId);
	/** Complete ingredient list of a recipe: InputItem/InputCount followed by ExtraInputs (duplicates merged). */
	EXOWORLD_API void GetRecipeIngredients(const FExoMachineRecipe& Recipe, TArray<FExoCraftIngredient>& OutIngredients);
	/** True when Machine == "refiner". */
	EXOWORLD_API bool IsRefinerRecipe(const FExoMachineRecipe& Recipe);
	/** True for assembler-type recipes: Machine == "assembler" OR "assembler_advanced". */
	EXOWORLD_API bool IsAssemblerRecipe(const FExoMachineRecipe& Recipe);
	/** Stage 5.2: true when Machine == "assembler_advanced" (rare recipe, advanced assembler only). */
	EXOWORLD_API bool IsAdvancedRecipe(const FExoMachineRecipe& Recipe);
	/**
	 * Stage 5.2: can MachineDef run recipe R?
	 *  - Refiner          -> refiner recipes only
	 *  - Assembler        -> regular "assembler" recipes only
	 *  - AssemblerAdvanced-> any assembler-type recipe (regular + rare)
	 *  - anything else    -> false
	 */
	EXOWORLD_API bool RecipeAllowedForBlock(const FExoBlockDef& MachineDef, const FExoMachineRecipe& R);
	/** Stage 5.2: recipes a block may craft, in definition order (UI recipe pickers / control panel use this). */
	EXOWORLD_API TArray<const FExoMachineRecipe*> RecipesForBlock(const FExoBlockDef& MachineDef);
	/** True when ItemId is the primary input of a refiner recipe. */
	EXOWORLD_API bool IsRefinerInput(FName ItemId);
	/** True when ItemId appears in the ingredient list of any assembler-type recipe (regular or rare). */
	EXOWORLD_API bool IsAssemblerIngredient(FName ItemId);
}
