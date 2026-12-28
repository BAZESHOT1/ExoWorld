#pragma once

#include "CoreMinimal.h"
#include "Trees/ExoTreeTypes.h"
#include "Vegetation/ExoVegetationTypes.h" // EVegetationSpecies (MapToLegacySpecies): needed explicitly since Stage 5 unity regrouping

class UStaticMesh;

/**
 * Static definition of one Black Alder pack variant (/Game/BlackAlder/Geometry/SimpleWind).
 * Measured from the pack with Scripts/vegetation/inspect_black_alder.py (see TREES_ALDER.md).
 */
struct FExoTreeVariantDef
{
	uint8 Index = 0;
	/** Pack asset base name, e.g. "Forest_01" -> SM_BlackAlder_Forest_01. */
	FString AssetName;
	/** Stable lowercase key, e.g. "forest_01". */
	FString Key;
	EExoTreeCategory Category = EExoTreeCategory::Forest;
	/** /Game/BlackAlder/Geometry/SimpleWind/SM_BlackAlder_<AssetName>.<AssetName> */
	FString MeshPath;

	/** Mesh metrics at scale 1.0 (cm), measured from the pack bounds. */
	float MeshHeightCm = 1000.0f;
	float MeshCrownRadiusCm = 250.0f;
	/**
	 * Measured visual trunk radius (cm, scale 1.0, excluding branches) at local heights
	 * 15 / 40 / 80 / 110 / 150 cm above the base. Measured from the exported LOD0 geometry
	 * (see TREES_ALDER.md); interpolated by TrunkRadiusAtZ.
	 */
	float TrunkRadii[5] = { 20.0f, 19.0f, 18.0f, 17.0f, 16.0f };

	float ScaleMin = 0.85f;
	float ScaleMax = 1.25f;

	/** Axe durability at scale midpoint (base damage 25 per hit). */
	float BaseHealth = 100.0f;
	int32 WoodMin = 4;
	int32 WoodMax = 6;

	FORCEINLINE bool IsSapling() const { return Category == EExoTreeCategory::Sapling; }
};

/** Trunk radius profile used by the hit trace / notch mesh at LocalZRel above the base. */
struct FExoTrunkProfile
{
	float Scale = 1.0f;
	float HeightCm = 1000.0f;
	float Radii[5] = { 20.0f, 19.0f, 18.0f, 17.0f, 16.0f };
	/** Visual trunk radius (cm) at LocalZRel above the base. */
	float Sample(float LocalZRel) const;
};

/**
 * Black Alder variant registry (20 variants: 9 forest, 5 field, 6 sapling).
 * Thread-safe immutable table; asset loading is game-thread only.
 */
class EXOWORLD_API FExoTreeRegistry
{
public:
	static int32 Num();
	static const FExoTreeVariantDef& Get(uint8 Variant);
	static const TArray<FExoTreeVariantDef>& All();

	/** Localized species name: "Ольха чёрная" / "Black Alder". */
	static FString GetSpeciesDisplayName();

	/** Variant index from a pack asset base name ("Forest_01"); INDEX_NONE when unknown. */
	static int32 FindByAssetName(const FString& AssetName);
	/** Variant index from category + 1-based number ("forest", 3 -> Forest_03). */
	static int32 FindByCategory(EExoTreeCategory Category, int32 Number1Based);

	static float ComputeMaxHealth(uint8 Variant, float Scale);
	static int32 ComputeWoodYield(uint64 TreeId, uint8 Variant, float Scale);
	/** Number of F-harvest actions on a felled trunk: 4 for big mature trees, 3 for small mature, 2 for Sapling_06, 1 for other saplings. */
	static int32 ComputeHarvestLogs(uint8 Variant, float Scale);

	/** Tree height (cm) and trunk radius profile for a placed instance. */
	static float TreeHeightCm(uint8 Variant, float Scale);
	static FExoTrunkProfile TrunkProfile(uint8 Variant, float Scale);
	static float TrunkRadiusAtZ(uint8 Variant, float Scale, float LocalZRel);
	/** Reference height above the base where the trunk is thickest / typical (for info + defaults). */
	static float NominalTrunkRadiusCm(uint8 Variant, float Scale) { return TrunkRadiusAtZ(Variant, Scale, 80.0f); }

	/** Clamp of the usable chop band (height above base, cm) for a placed instance. */
	static void ChopBand(uint8 Variant, float Scale, float& OutMinZ, float& OutMaxZ);

	/** Legacy species bucket (HUD / old debug overlay colouring): Forest -> Oak, Field -> Beech, Sapling -> Birch. */
	static EVegetationSpecies MapToLegacySpecies(uint8 Variant);

	/** Mesh path builder (public for the inspection / QA scripts). */
	static FString MakeMeshPath(const FString& AssetName);

	/** Quiet LoadObject with a negative cache; returns nullptr when the pack asset is missing. */
	static UStaticMesh* LoadMesh(uint8 Variant);
};
