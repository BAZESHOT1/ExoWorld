#include "Trees/ExoTreeRegistry.h"

#include "UI/ExoLocalization.h"
#include "Engine/StaticMesh.h"

namespace
{
	// Pack measurements (Scripts/vegetation/inspect_black_alder.py + OBJ trunk radius sampling):
	//   Forest_01 2088.8 cm / crown 825 cm / 214 289 tris  ...   Forest_09  599.4 cm / 348 cm / 39 425 tris
	//   Field_01  1605.1 cm / crown 1262 cm / 423 509 tris ...  Field_05   742.3 cm / 701 cm / 103 977 tris
	//   Sapling_01  97.9 cm ... Sapling_06 375.0 cm (uses MI_BlackAlder_TwoSided)
	// Trunk radii (R15/R40/R80/R110/R150) are the measured visual trunk radii at 15/40/80/110/150 cm
	// above the base (excluding branches and root flare lobes).
	TArray<FExoTreeVariantDef> BuildAlderVariants()
	{
		TArray<FExoTreeVariantDef> V;
		V.Reserve(20);

		auto Add = [&V](const TCHAR* AssetName, EExoTreeCategory Category, float HeightCm, float CrownRadiusCm,
			float R15, float R40, float R80, float R110, float R150, float ScaleMin, float ScaleMax, float BaseHealth, int32 WoodMin, int32 WoodMax)
		{
			FExoTreeVariantDef D;
			D.Index = static_cast<uint8>(V.Num());
			D.AssetName = AssetName;
			D.Key = FString(AssetName).ToLower();
			D.Category = Category;
			D.MeshPath = FExoTreeRegistry::MakeMeshPath(D.AssetName);
			D.MeshHeightCm = HeightCm;
			D.MeshCrownRadiusCm = CrownRadiusCm;
			D.TrunkRadii[0] = R15;
			D.TrunkRadii[1] = R40;
			D.TrunkRadii[2] = R80;
			D.TrunkRadii[3] = R110;
			D.TrunkRadii[4] = R150;
			D.ScaleMin = ScaleMin;
			D.ScaleMax = ScaleMax;
			D.BaseHealth = BaseHealth;
			D.WoodMin = WoodMin;
			D.WoodMax = WoodMax;
			V.Add(MoveTemp(D));
		};

		// ---- Forest (tall closed-canopy alders, 0..8)
		Add(TEXT("Forest_01"), EExoTreeCategory::Forest, 2088.8f, 412.0f, 51.0f, 49.0f, 40.5f, 38.0f, 37.0f, 0.82f, 1.18f, 150.0f, 5, 6);
		Add(TEXT("Forest_02"), EExoTreeCategory::Forest, 1983.1f, 318.0f, 37.6f, 32.6f, 26.5f, 25.0f, 25.0f, 0.82f, 1.18f, 140.0f, 5, 6);
		Add(TEXT("Forest_03"), EExoTreeCategory::Forest, 1766.4f, 365.0f, 62.0f, 47.4f, 30.6f, 28.3f, 28.6f, 0.84f, 1.20f, 135.0f, 5, 6);
		Add(TEXT("Forest_04"), EExoTreeCategory::Forest, 1175.6f, 302.0f, 23.0f, 18.2f, 17.2f, 18.0f, 18.0f, 0.85f, 1.22f, 105.0f, 4, 5);
		Add(TEXT("Forest_05"), EExoTreeCategory::Forest, 1107.5f, 330.0f, 23.3f, 22.2f, 22.2f, 21.0f, 20.0f, 0.85f, 1.22f, 100.0f, 4, 5);
		Add(TEXT("Forest_06"), EExoTreeCategory::Forest, 888.2f, 150.0f, 15.0f, 17.0f, 17.6f, 17.8f, 17.2f, 0.88f, 1.25f, 75.0f, 4, 5);
		Add(TEXT("Forest_07"), EExoTreeCategory::Forest, 824.4f, 200.0f, 16.8f, 16.0f, 15.0f, 14.0f, 13.0f, 0.88f, 1.25f, 70.0f, 4, 4);
		Add(TEXT("Forest_08"), EExoTreeCategory::Forest, 735.7f, 145.0f, 10.5f, 10.0f, 11.5f, 12.0f, 12.0f, 0.88f, 1.28f, 65.0f, 4, 4);
		Add(TEXT("Forest_09"), EExoTreeCategory::Forest, 599.4f, 180.0f, 16.0f, 17.0f, 15.0f, 14.0f, 13.0f, 0.90f, 1.30f, 55.0f, 4, 4);

		// ---- Field (open-grown alders with wide spreading crowns, 9..13)
		Add(TEXT("Field_01"), EExoTreeCategory::Field, 1605.1f, 610.0f, 62.0f, 47.5f, 31.0f, 28.6f, 29.0f, 0.85f, 1.20f, 120.0f, 5, 6);
		Add(TEXT("Field_02"), EExoTreeCategory::Field, 1720.3f, 815.0f, 44.0f, 41.0f, 36.0f, 33.0f, 30.0f, 0.85f, 1.20f, 125.0f, 5, 6);
		Add(TEXT("Field_03"), EExoTreeCategory::Field, 1664.5f, 530.0f, 38.0f, 35.0f, 32.0f, 29.0f, 26.0f, 0.85f, 1.20f, 120.0f, 5, 6);
		Add(TEXT("Field_04"), EExoTreeCategory::Field, 1151.3f, 345.0f, 24.0f, 18.5f, 17.2f, 17.6f, 17.0f, 0.86f, 1.22f, 95.0f, 4, 5);
		Add(TEXT("Field_05"), EExoTreeCategory::Field, 742.3f, 345.0f, 26.0f, 24.0f, 22.0f, 20.0f, 18.0f, 0.88f, 1.25f, 70.0f, 4, 5);

		// ---- Saplings (young alders, 14..19)
		Add(TEXT("Sapling_01"), EExoTreeCategory::Sapling, 97.9f, 42.0f, 1.7f, 1.6f, 1.5f, 1.4f, 1.3f, 0.90f, 1.30f, 25.0f, 1, 1);
		Add(TEXT("Sapling_02"), EExoTreeCategory::Sapling, 158.9f, 78.0f, 2.3f, 2.1f, 2.0f, 1.9f, 1.8f, 0.90f, 1.30f, 30.0f, 1, 1);
		Add(TEXT("Sapling_03"), EExoTreeCategory::Sapling, 180.9f, 74.0f, 2.4f, 2.3f, 2.1f, 2.0f, 1.8f, 0.90f, 1.30f, 35.0f, 1, 2);
		Add(TEXT("Sapling_04"), EExoTreeCategory::Sapling, 162.7f, 108.0f, 2.2f, 2.0f, 1.9f, 1.8f, 1.7f, 0.90f, 1.30f, 30.0f, 1, 1);
		Add(TEXT("Sapling_05"), EExoTreeCategory::Sapling, 102.3f, 77.0f, 1.8f, 1.7f, 1.6f, 1.5f, 1.4f, 0.90f, 1.30f, 25.0f, 1, 1);
		Add(TEXT("Sapling_06"), EExoTreeCategory::Sapling, 375.0f, 185.0f, 7.0f, 7.6f, 6.6f, 5.6f, 5.0f, 0.90f, 1.35f, 45.0f, 2, 2);
		return V;
	}

	const TArray<FExoTreeVariantDef>& GetAlderVariants()
	{
		static const TArray<FExoTreeVariantDef> Variants = BuildAlderVariants();
		return Variants;
	}

	FORCEINLINE float AlderSizeNorm(const FExoTreeVariantDef& Def, float Scale)
	{
		const float Span = FMath::Max(Def.ScaleMax - Def.ScaleMin, 1e-3f);
		return FMath::Clamp((Scale - Def.ScaleMin) / Span, 0.0f, 1.0f);
	}
}

FString FExoTreeRegistry::MakeMeshPath(const FString& AssetName)
{
	return FString::Printf(TEXT("/Game/BlackAlder/Geometry/SimpleWind/SM_BlackAlder_%s.SM_BlackAlder_%s"), *AssetName, *AssetName);
}

int32 FExoTreeRegistry::Num()
{
	return GetAlderVariants().Num();
}

const FExoTreeVariantDef& FExoTreeRegistry::Get(uint8 Variant)
{
	const TArray<FExoTreeVariantDef>& V = GetAlderVariants();
	return V[FMath::Clamp(static_cast<int32>(Variant), 0, V.Num() - 1)];
}

const TArray<FExoTreeVariantDef>& FExoTreeRegistry::All()
{
	return GetAlderVariants();
}

FString FExoTreeRegistry::GetSpeciesDisplayName()
{
	return ExoLoc::Tr(TEXT("\u041E\u043B\u044C\u0445\u0430 \u0447\u0451\u0440\u043D\u0430\u044F"), TEXT("Black Alder"));
}

int32 FExoTreeRegistry::FindByAssetName(const FString& AssetName)
{
	const TArray<FExoTreeVariantDef>& V = GetAlderVariants();
	for (int32 i = 0; i < V.Num(); ++i)
	{
		if (V[i].AssetName.Equals(AssetName, ESearchCase::IgnoreCase))
		{
			return i;
		}
	}
	return INDEX_NONE;
}

int32 FExoTreeRegistry::FindByCategory(EExoTreeCategory Category, int32 Number1Based)
{
	const TCHAR* Prefix = Category == EExoTreeCategory::Forest ? TEXT("Forest") : (Category == EExoTreeCategory::Field ? TEXT("Field") : TEXT("Sapling"));
	const FString Name = FString::Printf(TEXT("%s_%02d"), Prefix, Number1Based);
	return FindByAssetName(Name);
}

float FExoTreeRegistry::ComputeMaxHealth(uint8 Variant, float Scale)
{
	const FExoTreeVariantDef& D = Get(Variant);
	// +-5 % size variation around the variant's base durability.
	return FMath::Max(10.0f, FMath::RoundToFloat(D.BaseHealth * (0.9f + 0.1f * AlderSizeNorm(D, Scale))));
}

int32 FExoTreeRegistry::ComputeWoodYield(uint64 TreeId, uint8 Variant, float Scale)
{
	const FExoTreeVariantDef& D = Get(Variant);
	int32 MinItems = D.WoodMin;
	int32 MaxItems = FMath::Max(D.WoodMin, D.WoodMax);
	// Large individuals of a variant yield the upper bound more often.
	const float N = AlderSizeNorm(D, Scale);
	if (MaxItems > MinItems && N < 0.34f)
	{
		MaxItems = MinItems;
	}
	const uint64 H = ExoTreeIds::Mix64(TreeId ^ 0xA1DE4B0A7C0FFEE1ULL);
	const int32 Span = MaxItems - MinItems + 1;
	return MinItems + static_cast<int32>(H % static_cast<uint64>(Span));
}

int32 FExoTreeRegistry::ComputeHarvestLogs(uint8 Variant, float Scale)
{
	const FExoTreeVariantDef& D = Get(Variant);
	if (D.Category == EExoTreeCategory::Sapling)
	{
		return D.BaseHealth >= 40.0f ? 2 : 1; // Sapling_06 (3.75 m) yields two logs, the small saplings one
	}
	// Big canopy trees (>= ~11 m at their placed scale) yield four logs, smaller mature trees three.
	return TreeHeightCm(Variant, Scale) >= 1080.0f ? 4 : 3;
}

float FExoTreeRegistry::TreeHeightCm(uint8 Variant, float Scale)
{
	return Get(Variant).MeshHeightCm * FMath::Clamp(Scale, 0.3f, 2.0f);
}

float FExoTrunkProfile::Sample(float LocalZRel) const
{
	// Table heights (cm at scale 1.0): 15, 40, 80, 110, 150. Heights above the last entry taper slightly.
	static const float ZRef[5] = { 15.0f, 40.0f, 80.0f, 110.0f, 150.0f };
	const float T = FMath::Clamp(Scale, 0.3f, 2.0f);
	const float Z1 = FMath::Max(0.0f, LocalZRel) / T; // scale-1 local height
	float R;
	if (Z1 <= ZRef[0])
	{
		// Slight root flare below the first measurement.
		R = Radii[0] * (1.0f + 0.12f * (ZRef[0] - Z1) / ZRef[0]);
	}
	else if (Z1 >= ZRef[4])
	{
		const float Over = FMath::Clamp((Z1 - ZRef[4]) / FMath::Max(HeightCm / T - ZRef[4], 1.0f), 0.0f, 1.0f);
		R = Radii[4] * FMath::Lerp(1.0f, 0.55f, Over);
	}
	else
	{
		int32 Seg = 0;
		for (int32 i = 0; i < 4; ++i)
		{
			if (Z1 >= ZRef[i])
			{
				Seg = i;
			}
		}
		const float A = (Z1 - ZRef[Seg]) / (ZRef[Seg + 1] - ZRef[Seg]);
		R = FMath::Lerp(Radii[Seg], Radii[Seg + 1], A);
	}
	return FMath::Max(R * T, 1.2f);
}

FExoTrunkProfile FExoTreeRegistry::TrunkProfile(uint8 Variant, float Scale)
{
	const FExoTreeVariantDef& D = Get(Variant);
	FExoTrunkProfile P;
	P.Scale = FMath::Clamp(Scale, 0.3f, 2.0f);
	P.HeightCm = D.MeshHeightCm * P.Scale;
	for (int32 i = 0; i < 5; ++i)
	{
		P.Radii[i] = D.TrunkRadii[i];
	}
	return P;
}

float FExoTreeRegistry::TrunkRadiusAtZ(uint8 Variant, float Scale, float LocalZRel)
{
	return TrunkProfile(Variant, Scale).Sample(LocalZRel);
}

void FExoTreeRegistry::ChopBand(uint8 Variant, float Scale, float& OutMinZ, float& OutMaxZ)
{
	const FExoTreeVariantDef& D = Get(Variant);
	const float H = TreeHeightCm(Variant, Scale);
	if (D.IsSapling())
	{
		OutMinZ = FMath::Min(8.0f, H * 0.15f);
		OutMaxZ = FMath::Max(OutMinZ + 6.0f, H * 0.55f);
	}
	else
	{
		OutMinZ = 20.0f;
		OutMaxZ = FMath::Min(170.0f, FMath::Max(60.0f, H * 0.35f));
	}
}

EVegetationSpecies FExoTreeRegistry::MapToLegacySpecies(uint8 Variant)
{
	switch (Get(Variant).Category)
	{
	case EExoTreeCategory::Forest: return EVegetationSpecies::Oak;
	case EExoTreeCategory::Field: return EVegetationSpecies::Beech;
	default: return EVegetationSpecies::Birch;
	}
}

UStaticMesh* FExoTreeRegistry::LoadMesh(uint8 Variant)
{
	static TSet<uint8> Failed;
	if (Failed.Contains(Variant))
	{
		return nullptr;
	}
	const FExoTreeVariantDef& D = Get(Variant);
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, *D.MeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Mesh)
	{
		Failed.Add(Variant);
		UE_LOG(LogTemp, Warning, TEXT("ExoTreeRegistry: Black Alder mesh missing: %s"), *D.MeshPath);
	}
	return Mesh;
}
