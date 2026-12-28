#include "Vegetation/ExoVegetationSpecies.h"
#include "UI/ExoLocalization.h"

/**
 * Built-in Stage 2 species registry.
 *
 * The 13 species are stored in one immutable table indexed by EVegetationSpecies (same order as the
 * enum: 6 trees, 4 shrubs, 3 grasses). The table is built exactly once on first access through a
 * function-local static (C++11 magic statics -> thread-safe), and every accessor is a pure read of
 * that table, so the registry is safe to query from background chunk jobs, worker threads and the
 * game thread at the same time.
 *
 * Values are the single source of truth for gameplay + visuals:
 *   - HeightMin/MaxCm, RadiusMin/MaxCm are world-space cm at spawn scale 1.0.
 *   - BaseHealth is the axe durability (axe base damage 25 * AxeDamageScale per hit).
 *   - WindSwayScale / WindFlutterScale drive per-species material amplitudes in UVegetationSubsystem.
 *   - bHasCollision marks plants that block the player / take part in axe capsule traces
 *     (all trees, shrub_thicket, shrub_tall). See TREES.md for the simplified shrub collision
 *     capsule radii used by gameplay (thicket 55 cm, tall 35 cm).
 *   - VisualKey matches the asset naming contract SM_<Tree|Shrub|Grass>_<VisualKey>_<variant>.
 *
 * Invalid species values are clamped to Spruce, Get() never returns nullptr.
 */

namespace
{
	FExoSpeciesDef ExoSpeciesMakeTree(
		EVegetationSpecies InSpecies,
		const TCHAR* InKey,
		const TCHAR* InDisplayName,
		bool bInConifer,
		float InHeightMinCm,
		float InHeightMaxCm,
		float InRadiusMinCm,
		float InRadiusMaxCm,
		float InBaseHealth,
		float InWoodDensityKgM3,
		float InWindSwayScale,
		float InWindFlutterScale,
		float InDensityWeight,
		const TCHAR* InAudioProfile)
	{
		FExoSpeciesDef Def;
		Def.Species = InSpecies;
		Def.Kind = EVegetationKind::Tree;
		Def.Key = InKey;
		Def.DisplayName = InDisplayName;
		Def.bConifer = bInConifer;
		Def.HeightMinCm = InHeightMinCm;
		Def.HeightMaxCm = InHeightMaxCm;
		Def.RadiusMinCm = InRadiusMinCm;
		Def.RadiusMaxCm = InRadiusMaxCm;
		Def.BaseHealth = InBaseHealth;
		Def.AxeDamageScale = 1.0f;
		Def.WoodDensityKgM3 = InWoodDensityKgM3;
		Def.WindSwayScale = InWindSwayScale;
		Def.WindFlutterScale = InWindFlutterScale;
		Def.bHasCollision = true;
		Def.VariantCount = 3;
		Def.DensityWeight = InDensityWeight;
		Def.VisualKey = InKey;
		Def.AudioProfile = InAudioProfile;
		return Def;
	}

	FExoSpeciesDef ExoSpeciesMakeShrub(
		EVegetationSpecies InSpecies,
		const TCHAR* InKey,
		const TCHAR* InDisplayName,
		float InHeightMinCm,
		float InHeightMaxCm,
		float InRadiusMinCm,
		float InRadiusMaxCm,
		float InBaseHealth,
		float InWindSwayScale,
		float InWindFlutterScale,
		bool bInHasCollision,
		float InDensityWeight)
	{
		FExoSpeciesDef Def;
		Def.Species = InSpecies;
		Def.Kind = EVegetationKind::Shrub;
		Def.Key = InKey;
		Def.DisplayName = InDisplayName;
		Def.bConifer = false;
		Def.HeightMinCm = InHeightMinCm;
		Def.HeightMaxCm = InHeightMaxCm;
		Def.RadiusMinCm = InRadiusMinCm;
		Def.RadiusMaxCm = InRadiusMaxCm;
		Def.BaseHealth = InBaseHealth;
		Def.AxeDamageScale = 1.0f;
		Def.WoodDensityKgM3 = 600.0f;
		Def.WindSwayScale = InWindSwayScale;
		Def.WindFlutterScale = InWindFlutterScale;
		Def.bHasCollision = bInHasCollision;
		Def.VariantCount = 2;
		Def.DensityWeight = InDensityWeight;
		Def.VisualKey = InKey;
		Def.AudioProfile = TEXT("shrub");
		return Def;
	}

	FExoSpeciesDef ExoSpeciesMakeGrass(
		EVegetationSpecies InSpecies,
		const TCHAR* InKey,
		const TCHAR* InDisplayName,
		float InHeightMinCm,
		float InHeightMaxCm,
		float InRadiusMinCm,
		float InRadiusMaxCm,
		float InWindSwayScale,
		float InWindFlutterScale,
		float InDensityWeight)
	{
		FExoSpeciesDef Def;
		Def.Species = InSpecies;
		Def.Kind = EVegetationKind::Grass;
		Def.Key = InKey;
		Def.DisplayName = InDisplayName;
		Def.bConifer = false;
		Def.HeightMinCm = InHeightMinCm;
		Def.HeightMaxCm = InHeightMaxCm;
		Def.RadiusMinCm = InRadiusMinCm;
		Def.RadiusMaxCm = InRadiusMaxCm;
		Def.BaseHealth = 0.0f;          // ground cover, never an axe target
		Def.AxeDamageScale = 0.0f;
		Def.WoodDensityKgM3 = 0.0f;     // not wood
		Def.WindSwayScale = InWindSwayScale;
		Def.WindFlutterScale = InWindFlutterScale;
		Def.bHasCollision = false;
		// Stage 4 (Agent LF): Light Foliage grass species map 4 mesh variants each (meadow also has
		// the sparse decorative flower variant 4 = SM_Flowers_01, generated separately).
		Def.VariantCount = 4;
		Def.DensityWeight = InDensityWeight;
		Def.VisualKey = InKey;
		Def.AudioProfile = TEXT("grass");
		return Def;
	}

	FExoSpeciesDef ExoSpeciesMakeDefaultSpruce()
	{
		return ExoSpeciesMakeTree(
			EVegetationSpecies::Spruce, TEXT("spruce"), TEXT("Spruce"), true,
			1700.0f, 3200.0f, 30.0f, 55.0f, 110.0f, 480.0f,
			0.95f, 1.05f, 0.90f, TEXT("conifer"));
	}

	FExoSpeciesDef ExoSpeciesBuildDef(EVegetationSpecies Species)
	{
		switch (Species)
		{
		// ------------------------------------------------------------------ Trees (0..5)
		case EVegetationSpecies::Spruce:
			// Tall, narrow, high-elevation conifer with drooping branch layers.
			return ExoSpeciesMakeDefaultSpruce();

		case EVegetationSpecies::Fir:
			// Dense, wide, shade-tolerant conifer with long lower branches.
			return ExoSpeciesMakeTree(
				EVegetationSpecies::Fir, TEXT("fir"), TEXT("Fir"), true,
				1200.0f, 2300.0f, 26.0f, 46.0f, 100.0f, 470.0f,
				0.90f, 1.10f, 1.10f, TEXT("conifer"));

		case EVegetationSpecies::Pine:
			// Tall pine: long bare lower trunk (good for planks), irregular crown at the top.
			return ExoSpeciesMakeTree(
				EVegetationSpecies::Pine, TEXT("pine"), TEXT("Pine"), true,
				1300.0f, 2600.0f, 28.0f, 50.0f, 125.0f, 520.0f,
				0.85f, 0.95f, 0.85f, TEXT("conifer"));

		case EVegetationSpecies::Birch:
			// Slender pale pioneer broadleaf: light, airy crown that flutters the most.
			return ExoSpeciesMakeTree(
				EVegetationSpecies::Birch, TEXT("birch"), TEXT("Birch"), false,
				900.0f, 1600.0f, 16.0f, 28.0f, 75.0f, 650.0f,
				1.15f, 1.30f, 1.00f, TEXT("birch"));

		case EVegetationSpecies::Oak:
			// Wide, heavy, slow-growing broadleaf: thick trunk, spreading crown, toughest wood.
			return ExoSpeciesMakeTree(
				EVegetationSpecies::Oak, TEXT("oak"), TEXT("Oak"), false,
				1100.0f, 1900.0f, 40.0f, 75.0f, 165.0f, 740.0f,
				0.80f, 0.90f, 1.05f, TEXT("broadleaf"));

		case EVegetationSpecies::Beech:
			// Tall, smooth-barked broadleaf with a dense oval crown.
			return ExoSpeciesMakeTree(
				EVegetationSpecies::Beech, TEXT("beech"), TEXT("Beech"), false,
				1200.0f, 2100.0f, 30.0f, 55.0f, 135.0f, 720.0f,
				0.95f, 1.00f, 1.00f, TEXT("broadleaf"));

		// ------------------------------------------------------------------ Shrubs (6..9)
		case EVegetationSpecies::ShrubLow:
			// Low spreading berry shrub, no collision.
			return ExoSpeciesMakeShrub(
				EVegetationSpecies::ShrubLow, TEXT("shrub_low"), TEXT("Low Shrub"),
				45.0f, 90.0f, 45.0f, 75.0f, 28.0f,
				1.50f, 1.75f, false, 1.20f);

		case EVegetationSpecies::ShrubThicket:
			// Dense many-stemmed thicket; simplified collision capsule radius 55 cm (see TREES.md).
			return ExoSpeciesMakeShrub(
				EVegetationSpecies::ShrubThicket, TEXT("shrub_thicket"), TEXT("Dense Thicket"),
				80.0f, 140.0f, 70.0f, 110.0f, 36.0f,
				1.30f, 1.55f, true, 1.05f);

		case EVegetationSpecies::ShrubTall:
			// Tall upright shrub; simplified collision capsule radius 35 cm (see TREES.md).
			return ExoSpeciesMakeShrub(
				EVegetationSpecies::ShrubTall, TEXT("shrub_tall"), TEXT("Tall Shrub"),
				140.0f, 220.0f, 55.0f, 90.0f, 45.0f,
				1.20f, 1.40f, true, 0.90f);

		case EVegetationSpecies::ShrubBroad:
			// Broad spreading shrub with large leaves, no collision.
			return ExoSpeciesMakeShrub(
				EVegetationSpecies::ShrubBroad, TEXT("shrub_broad"), TEXT("Broadleaf Shrub"),
				90.0f, 160.0f, 90.0f, 130.0f, 40.0f,
				1.40f, 1.65f, false, 0.95f);

		// ------------------------------------------------------------------ Ground cover (10..12)
		case EVegetationSpecies::GrassMeadow:
			return ExoSpeciesMakeGrass(
				EVegetationSpecies::GrassMeadow, TEXT("grass_meadow"), TEXT("Meadow Grass"),
				25.0f, 55.0f, 20.0f, 35.0f, 1.80f, 1.20f, 1.00f);

		case EVegetationSpecies::GrassTall:
			return ExoSpeciesMakeGrass(
				EVegetationSpecies::GrassTall, TEXT("grass_tall"), TEXT("Tall Grass"),
				60.0f, 120.0f, 22.0f, 35.0f, 2.10f, 1.20f, 0.80f);

		case EVegetationSpecies::GrassDry:
			return ExoSpeciesMakeGrass(
				EVegetationSpecies::GrassDry, TEXT("grass_dry"), TEXT("Dry Grass"),
				30.0f, 70.0f, 20.0f, 35.0f, 2.00f, 1.20f, 0.70f);

		default:
			return ExoSpeciesMakeDefaultSpruce();
		}
	}

	TArray<FExoSpeciesDef> ExoSpeciesBuildTable()
	{
		const int32 Count = static_cast<int32>(EVegetationSpecies::Count);
		TArray<FExoSpeciesDef> Table;
		Table.Reserve(Count);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			// Table slot i always holds the definition of enum value i.
			Table.Add(ExoSpeciesBuildDef(static_cast<EVegetationSpecies>(static_cast<uint8>(Index))));
		}
		return Table;
	}

	/** Immutable table, built once on first use; C++ magic statics make this thread-safe. */
	const TArray<FExoSpeciesDef>& ExoSpeciesGetTable()
	{
		static const TArray<FExoSpeciesDef> Table = ExoSpeciesBuildTable();
		return Table;
	}

	FORCEINLINE bool ExoSpeciesIsValidEnum(EVegetationSpecies Species)
	{
		return static_cast<int32>(Species) < FExoVegetationSpeciesRegistry::Num();
	}

	FORCEINLINE int32 ExoSpeciesClampedIndex(EVegetationSpecies Species)
	{
		// Invalid values fall back to Spruce (index 0).
		return ExoSpeciesIsValidEnum(Species) ? static_cast<int32>(Species) : 0;
	}
}

const FExoSpeciesDef& FExoVegetationSpeciesRegistry::Get(EVegetationSpecies Species)
{
	return ExoSpeciesGetTable()[ExoSpeciesClampedIndex(Species)];
}

const FExoSpeciesDef& FExoVegetationSpeciesRegistry::GetByIndex(int32 Index)
{
	const TArray<FExoSpeciesDef>& Table = ExoSpeciesGetTable();
	return Table.IsValidIndex(Index) ? Table[Index] : Table[0];
}

bool FExoVegetationSpeciesRegistry::IsShrub(EVegetationSpecies Species)
{
	return static_cast<uint8>(Species) >= static_cast<uint8>(EVegetationSpecies::ShrubLow)
		&& static_cast<uint8>(Species) <= static_cast<uint8>(EVegetationSpecies::ShrubBroad);
}

bool FExoVegetationSpeciesRegistry::IsGrass(EVegetationSpecies Species)
{
	return static_cast<uint8>(Species) >= static_cast<uint8>(EVegetationSpecies::GrassMeadow)
		&& static_cast<uint8>(Species) <= static_cast<uint8>(EVegetationSpecies::GrassDry);
}

EVegetationKind FExoVegetationSpeciesRegistry::GetKind(EVegetationSpecies Species)
{
	return Get(Species).Kind;
}

FString FExoVegetationSpeciesRegistry::GetKey(EVegetationSpecies Species)
{
	return Get(Species).Key;
}

FString FExoVegetationSpeciesRegistry::GetDisplayName(EVegetationSpecies Species)
{
	if (IsTree(Species))
	{
		// Stage 4: every tree in the world is a Black Alder from the Black Alder pack (Source/ExoWorld/Trees).
		return ExoLoc::Tr(TEXT("Ольха чёрная"), TEXT("Black Alder"));
	}
	return Get(Species).DisplayName;
}

int32 FExoVegetationSpeciesRegistry::VariantCount(EVegetationSpecies Species)
{
	return Get(Species).VariantCount;
}
