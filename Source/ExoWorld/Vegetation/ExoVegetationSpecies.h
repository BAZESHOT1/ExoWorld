#pragma once

#include "CoreMinimal.h"
#include "Vegetation/ExoVegetationTypes.h"

/** Static gameplay/visual parameters for one tree, shrub or grass species. */
struct FExoSpeciesDef
{
	EVegetationSpecies Species = EVegetationSpecies::Spruce;
	EVegetationKind Kind = EVegetationKind::Tree;
	FString Key;              // "spruce", "fir", ..., "shrub_low", "grass_meadow"
	FString DisplayName;
	bool bConifer = false;

	/** World-space size ranges in cm (tree height / shrub or grass clump height). */
	float HeightMinCm = 900.0f;
	float HeightMaxCm = 1800.0f;

	/** Trunk radius for trees; footprint radius for shrubs; blade-cluster radius for grass. */
	float RadiusMinCm = 22.0f;
	float RadiusMaxCm = 48.0f;

	/** Axe durability in hit points. Axe base damage 25 * AxeDamageScale is subtracted per hit. */
	float BaseHealth = 100.0f;
	float AxeDamageScale = 1.0f;

	float WoodDensityKgM3 = 650.0f;
	float WindSwayScale = 1.0f;
	float WindFlutterScale = 1.0f;
	bool bHasCollision = false;
	int32 VariantCount = 3;

	/** Relative ecological density multiplier used by the generator. */
	float DensityWeight = 1.0f;

	/** Asset key used in render_manifest.json: mesh base name, e.g. SM_Tree_spruce_0 / _lod. */
	FString VisualKey;
	/** Sound profile key ("conifer", "broadleaf", "birch", "shrub", "grass"). */
	FString AudioProfile;
};

/**
 * Thread-safe species registry. Built-in definitions are implemented in ExoVegetationSpecies.cpp
 * (required species keys are listed in ExoVegetationTypes.h). Get() never returns null.
 */
class EXOWORLD_API FExoVegetationSpeciesRegistry
{
public:
	static const FExoSpeciesDef& Get(EVegetationSpecies Species);
	static const FExoSpeciesDef& GetByIndex(int32 Index);
	static int32 Num() { return static_cast<int32>(EVegetationSpecies::Count); }
	static bool IsTree(EVegetationSpecies Species) { return static_cast<uint8>(Species) <= static_cast<uint8>(EVegetationSpecies::Beech); }
	static bool IsShrub(EVegetationSpecies Species);
	static bool IsGrass(EVegetationSpecies Species);
	static EVegetationKind GetKind(EVegetationSpecies Species);
	static FString GetKey(EVegetationSpecies Species);
	static FString GetDisplayName(EVegetationSpecies Species);
	static int32 VariantCount(EVegetationSpecies Species);
};
