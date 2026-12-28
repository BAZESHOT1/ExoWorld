#include "Vegetation/ExoVegetationRenderLibrary.h"

#include "Core/ExoLog.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformMisc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Vegetation/ExoVegetationSpecies.h"

/**
 * Implementation notes:
 *  - The manifest is parsed ONCE into a process-wide cache guarded by an FCriticalSection.
 *    Every public accessor takes the lock, so reads are safe from any thread after the first
 *    Load(). Actual UObject loading (LoadMesh) still has to happen on the game thread.
 *  - A species is resolved independently: if the manifest is present but has no usable
 *    "detailed" entry for a species, that species falls back to the naming convention so a
 *    partially authored manifest never hides a species.
 *  - Optional test hook: the EXO_VEG_RENDER_MANIFEST environment variable (absolute path or
 *    path relative to the project directory) overrides Content/Vegetation/render_manifest.json.
 *    Relative paths of mesh entries are not rewritten; the manifest always stores /Game/... paths.
 */

namespace
{
	using FMeshEntry = FExoVegetationRenderLibrary::FMeshEntry;

	/** Mesh entries for one species: "detailed" variants and optional dedicated low-LOD meshes. */
	struct FSpeciesMeshSet
	{
		TArray<FMeshEntry> Detailed;
		TArray<FMeshEntry> Low;
	};

	/** Process-wide manifest cache. Intentionally leaked as a function-local static (POD-ish data only). */
	struct FRenderLibraryCache
	{
		FCriticalSection Lock;
		bool bLoaded = false;
		bool bHasManifest = false;
		FString LoadedManifestPath;
		/** Indexed by static_cast<int32>(EVegetationSpecies); always has Count slots once loaded. */
		TArray<FSpeciesMeshSet> Species;
		/** Mesh asset path -> ground_offset_cm of every manifest entry (fallback entries have offset 0). */
		TMap<FString, float> GroundOffsets;

		FRenderLibraryCache()
		{
			Species.SetNum(static_cast<int32>(EVegetationSpecies::Count));
		}
	};

	FRenderLibraryCache& GetCache()
	{
		// Magic static: thread-safe initialization (C++11+). The cache only holds containers, no UObjects.
		static FRenderLibraryCache Cache;
		return Cache;
	}

	const TCHAR* CategoryForKind(EVegetationKind Kind)
	{
		switch (Kind)
		{
		case EVegetationKind::Tree: return TEXT("trees");
		case EVegetationKind::Shrub: return TEXT("shrubs");
		case EVegetationKind::Grass: return TEXT("grass");
		default: return TEXT("");
		}
	}

	const TCHAR* FallbackAssetPrefix(EVegetationKind Kind)
	{
		switch (Kind)
		{
		case EVegetationKind::Tree: return TEXT("SM_Tree_");
		case EVegetationKind::Shrub: return TEXT("SM_Shrub_");
		case EVegetationKind::Grass: return TEXT("SM_Grass_");
		default: return TEXT("SM_");
		}
	}

	FString ResolveManifestPath()
	{
		FString Override = FPlatformMisc::GetEnvironmentVariable(TEXT("EXO_VEG_RENDER_MANIFEST"));
		Override.TrimStartAndEndInline();
		if (!Override.IsEmpty())
		{
			if (FPaths::IsRelative(Override))
			{
				return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), Override));
			}
			return FPaths::ConvertRelativePathToFull(Override);
		}
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectContentDir(), ExoVegetationAssets::RenderManifestRelativePath));
	}

	/** Builds "<MeshDir>/<AssetName>.<AssetName>" for the naming-convention fallback. */
	FString MakeFallbackAssetPath(const FString& AssetName)
	{
		return FString::Printf(TEXT("%s/%s.%s"), ExoVegetationAssets::MeshDir, *AssetName, *AssetName);
	}

	/**
	 * Parses one "detailed"/"low" array of {"mesh": "/Game/...", "ground_offset_cm": number}.
	 * Malformed elements are skipped; a missing field yields an empty array.
	 */
	void ParseEntryArray(const TSharedPtr<FJsonObject>& SpeciesObject, const TCHAR* FieldName, TArray<FMeshEntry>& OutEntries, TMap<FString, float>& GroundOffsets, const FString& ContextForLog)
	{
		OutEntries.Reset();
		if (!SpeciesObject.IsValid())
		{
			return;
		}

		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!SpeciesObject->TryGetArrayField(FieldName, Values) || Values == nullptr)
		{
			return;
		}

		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			if (!Value.IsValid() || Value->Type != EJson::Object)
			{
				UE_LOG(LogExoWorld, Warning, TEXT("Vegetation render manifest: %s.%s contains a non-object entry; skipped."), *ContextForLog, FieldName);
				continue;
			}
			const TSharedPtr<FJsonObject> Object = Value->AsObject();
			if (!Object.IsValid())
			{
				continue;
			}

			FString MeshPath;
			if (!Object->TryGetStringField(TEXT("mesh"), MeshPath))
			{
				UE_LOG(LogExoWorld, Warning, TEXT("Vegetation render manifest: %s.%s entry has no 'mesh' string; skipped."), *ContextForLog, FieldName);
				continue;
			}
			MeshPath.TrimStartAndEndInline();
			if (MeshPath.IsEmpty())
			{
				continue;
			}

			double GroundOffset = 0.0;
			Object->TryGetNumberField(TEXT("ground_offset_cm"), GroundOffset);
			if (!FMath::IsFinite(GroundOffset))
			{
				GroundOffset = 0.0;
			}

			double EntryScale = 1.0;
			Object->TryGetNumberField(TEXT("scale"), EntryScale);
			if (!FMath::IsFinite(EntryScale) || EntryScale <= 0.0)
			{
				EntryScale = 1.0;
			}

			FMeshEntry Entry;
			Entry.MeshPath = MeshPath;
			Entry.GroundOffsetCm = static_cast<float>(GroundOffset);
			Entry.Scale = static_cast<float>(FMath::Clamp(EntryScale, 0.05, 20.0));
			OutEntries.Add(MoveTemp(Entry));
			GroundOffsets.Add(MeshPath, static_cast<float>(GroundOffset));
		}
	}

	/** Naming-convention fallback: SM_<Kind>_<key>_<i> for detailed, SM_<Kind>_<key>_lod for low; offset 0. */
	void BuildFallbackEntries(EVegetationSpecies Species, const FString& Key, EVegetationKind Kind, FSpeciesMeshSet& OutSet)
	{
		OutSet.Detailed.Reset();
		OutSet.Low.Reset();
		if (Key.IsEmpty())
		{
			return;
		}

		const FString BaseName = FString(FallbackAssetPrefix(Kind)) + Key;

		const int32 VariantCount = FMath::Clamp(FExoVegetationSpeciesRegistry::VariantCount(Species), 1, 255);
		OutSet.Detailed.Reserve(VariantCount);
		for (int32 Variant = 0; Variant < VariantCount; ++Variant)
		{
			FMeshEntry Entry;
			Entry.MeshPath = MakeFallbackAssetPath(FString::Printf(TEXT("%s_%d"), *BaseName, Variant));
			Entry.GroundOffsetCm = 0.0f;
			OutSet.Detailed.Add(MoveTemp(Entry));
		}

		FMeshEntry LowEntry;
		LowEntry.MeshPath = MakeFallbackAssetPath(BaseName + TEXT("_lod"));
		LowEntry.GroundOffsetCm = 0.0f;
		OutSet.Low.Add(MoveTemp(LowEntry));
	}

	/** Reads and parses the manifest; must be called with Cache.Lock held. Never leaves stale data behind. */
	void LoadManifestLocked(FRenderLibraryCache& Cache)
	{
		Cache.bLoaded = true;
		Cache.bHasManifest = false;
		Cache.LoadedManifestPath.Reset();
		Cache.GroundOffsets.Reset();

		int32 NumSpecies = FExoVegetationSpeciesRegistry::Num();
		if (NumSpecies < 1)
		{
			NumSpecies = static_cast<int32>(EVegetationSpecies::Count);
		}
		if (Cache.Species.Num() < NumSpecies)
		{
			Cache.Species.SetNum(NumSpecies);
		}
		for (FSpeciesMeshSet& Set : Cache.Species)
		{
			Set.Detailed.Reset();
			Set.Low.Reset();
		}

		const FString ManifestPath = ResolveManifestPath();
		FString JsonText;
		TSharedPtr<FJsonObject> Root;
		bool bParsed = false;

		if (!FFileHelper::LoadFileToString(JsonText, *ManifestPath))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Vegetation render manifest not found at '%s'; using naming-convention fallback."), *ManifestPath);
		}
		else
		{
			bool bDeserialized = false;
			if (!JsonText.IsEmpty())
			{
				const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(JsonText);
				bDeserialized = FJsonSerializer::Deserialize(Reader, Root);
			}
			if (!bDeserialized || !Root.IsValid())
			{
				UE_LOG(LogExoWorld, Warning, TEXT("Vegetation render manifest '%s' is not a valid JSON object; using naming-convention fallback."), *ManifestPath);
				Root.Reset();
			}
			else
			{
				bParsed = true;
				Cache.LoadedManifestPath = ManifestPath;
				double Version = 0.0;
				if (Root->TryGetNumberField(TEXT("version"), Version) && !FMath::IsNearlyEqual(Version, 1.0))
				{
					// Best effort: parse anyway, the section layout is expected to stay compatible.
					UE_LOG(LogExoWorld, Warning, TEXT("Vegetation render manifest '%s' declares version %.3f (expected 1); parsing best-effort."), *ManifestPath, Version);
				}
			}
		}

		int32 SpeciesFromManifest = 0;
		int32 SpeciesFromFallback = 0;

		for (int32 Index = 0; Index < NumSpecies; ++Index)
		{
			const EVegetationSpecies Species = static_cast<EVegetationSpecies>(Index);
			const EVegetationKind Kind = FExoVegetationSpeciesRegistry::GetKind(Species);
			const FString Key = FExoVegetationRenderLibrary::GetSpeciesKey(Species);
			FSpeciesMeshSet& Set = Cache.Species[Index];

			bool bResolved = false;

			if (bParsed && !Key.IsEmpty())
			{
				const TCHAR* CategoryName = CategoryForKind(Kind);
				const TSharedPtr<FJsonObject>* CategoryObject = nullptr;
				if (Root->TryGetObjectField(CategoryName, CategoryObject) && CategoryObject != nullptr && CategoryObject->IsValid())
				{
					const TSharedPtr<FJsonObject>* SpeciesObject = nullptr;
					if ((*CategoryObject)->TryGetObjectField(Key, SpeciesObject) && SpeciesObject != nullptr && SpeciesObject->IsValid())
					{
						const FString Context = FString::Printf(TEXT("%s.%s"), CategoryName, *Key);
						ParseEntryArray(*SpeciesObject, TEXT("detailed"), Set.Detailed, Cache.GroundOffsets, Context);
						ParseEntryArray(*SpeciesObject, TEXT("low"), Set.Low, Cache.GroundOffsets, Context);
						// A species counts as manifest-resolved only if it has at least one detailed mesh.
						// "low" may be empty: GetMeshEntry then reuses the detailed entry.
						bResolved = Set.Detailed.Num() > 0;
					}
				}
			}

			if (bResolved)
			{
				++SpeciesFromManifest;
			}
			else
			{
				BuildFallbackEntries(Species, Key, Kind, Set);
				++SpeciesFromFallback;
			}
		}

		Cache.bHasManifest = bParsed;

		int32 NumDetailed = 0;
		int32 NumLow = 0;
		for (const FSpeciesMeshSet& Set : Cache.Species)
		{
			NumDetailed += Set.Detailed.Num();
			NumLow += Set.Low.Num();
		}

		if (bParsed)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Vegetation render manifest loaded from '%s': %d species from manifest, %d from fallback (%d detailed + %d low mesh entries)."),
				*ManifestPath, SpeciesFromManifest, SpeciesFromFallback, NumDetailed, NumLow);
		}
		else
		{
			UE_LOG(LogExoWorld, Log, TEXT("Vegetation render library uses naming-convention fallback under %s: %d detailed + %d low mesh entries for %d species."),
				ExoVegetationAssets::MeshDir, NumDetailed, NumLow, NumSpecies);
		}
	}
}

void FExoVegetationRenderLibrary::EnsureLoaded()
{
	FRenderLibraryCache& Cache = GetCache();
	FScopeLock Lock(&Cache.Lock);
	if (!Cache.bLoaded)
	{
		LoadManifestLocked(Cache);
	}
}

void FExoVegetationRenderLibrary::Reload()
{
	FRenderLibraryCache& Cache = GetCache();
	FScopeLock Lock(&Cache.Lock);
	Cache.bLoaded = false;
	LoadManifestLocked(Cache);
}

// ============================================================================
// Stage 4 (Agent LF): Light Foliage pack mapping table
// ============================================================================

namespace
{
	using FLFEntry = ExoLightFoliage::FEntry;

	FLFEntry MakeLF(const TCHAR* MeshName, float Scale, bool bDry = false, bool bFlower = false)
	{
		FLFEntry E;
		E.MeshName = MeshName;
		E.EntryScale = Scale;
		E.GroundOffsetCm = 0.0f;
		E.bDryGrass = bDry;
		E.bFlower = bFlower;
		return E;
	}

	/**
	 * Measured pack bounds (probe: Scripts/vegetation/build_light_foliage_assets.py docs / STAGE_4_VEGETATION.md):
	 *   grass heights  SM_Grass_01 54, 02 96, 03 109, 04 67, 05 55, 06 89, 07 66, 08 83 cm
	 *   bush heights   SM_Bush_01 155, 02 195, 03 177, 04 120, 05 155; SM_Shrub_01 163, SM_Shrub_02 321
	 *   flowers        SM_Flowers_01 91 cm
	 * Grass is mapped by measured height: meadow = the short/medium clumps, tall = the four tallest,
	 * dry = short/medium clumps tinted straw (derived MIs). Shrubs are mapped by size using EntryScale.
	 */
	const TArray<FLFEntry>& GetLFEntriesForSpecies(EVegetationSpecies Species)
	{
		static const TArray<FLFEntry> Empty;
		switch (Species)
		{
		case EVegetationSpecies::GrassMeadow:
		{
			// Variants 0..3 = meadow clumps, variant 4 = sparse decorative flowers (see generator).
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Grass_01"), 1.00f),
				MakeLF(TEXT("SM_Grass_05"), 1.00f),
				MakeLF(TEXT("SM_Grass_04"), 1.00f),
				MakeLF(TEXT("SM_Grass_07"), 1.00f),
				MakeLF(TEXT("SM_Flowers_01"), 0.85f, false, true),
			};
			return Entries;
		}
		case EVegetationSpecies::GrassTall:
		{
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Grass_03"), 1.00f),
				MakeLF(TEXT("SM_Grass_02"), 1.00f),
				MakeLF(TEXT("SM_Grass_06"), 1.00f),
				MakeLF(TEXT("SM_Grass_08"), 1.00f),
			};
			return Entries;
		}
		case EVegetationSpecies::GrassDry:
		{
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Grass_07"), 1.00f, true),
				MakeLF(TEXT("SM_Grass_04"), 1.00f, true),
				MakeLF(TEXT("SM_Grass_08"), 1.00f, true),
				MakeLF(TEXT("SM_Grass_01"), 1.00f, true),
			};
			return Entries;
		}
		case EVegetationSpecies::ShrubLow:
		{
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Bush_04"), 0.62f), // 120 -> 74 cm, ~136 cm wide
				MakeLF(TEXT("SM_Bush_03"), 0.55f), // 177 -> 97 cm, ~101 cm wide
			};
			return Entries;
		}
		case EVegetationSpecies::ShrubThicket:
		{
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Bush_01"), 0.80f), // 155 -> 124 cm, ~180x220 cm
				MakeLF(TEXT("SM_Bush_05"), 0.80f), // 155 -> 124 cm, variant texture
			};
			return Entries;
		}
		case EVegetationSpecies::ShrubTall:
		{
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Bush_02"), 0.92f),   // 195 -> 180 cm, wide
				MakeLF(TEXT("SM_Shrub_02"), 0.55f),  // 321 -> 177 cm, tall shrub
			};
			return Entries;
		}
		case EVegetationSpecies::ShrubBroad:
		{
			static const TArray<FLFEntry> Entries = {
				MakeLF(TEXT("SM_Shrub_01"), 0.85f),  // 163 -> 138 cm, 310x334 cm
				MakeLF(TEXT("SM_Bush_04"), 1.15f),   // 120 -> 138 cm, ~252 cm broad
			};
			return Entries;
		}
		default:
			// Trees: the old tree layer is disabled (Agent ALDER owns the new Black Alder system).
			return Empty;
		}
	}

	bool IsMappedSourceMaterial(const FString& Suffix, bool& bOutIsGrass)
	{
		bOutIsGrass = false;
		if (Suffix.StartsWith(TEXT("Grass_")))
		{
			bOutIsGrass = true;
			const FString Num = Suffix.RightChop(6);
			for (const TCHAR* N : { TEXT("01"), TEXT("02"), TEXT("03"), TEXT("04"), TEXT("05"), TEXT("06"), TEXT("07"), TEXT("08") })
			{
				if (Num == N)
				{
					return true;
				}
			}
			return false;
		}
		for (const TCHAR* N : { TEXT("01"), TEXT("02"), TEXT("03"), TEXT("04"), TEXT("05") })
		{
			if (Suffix == FString(TEXT("Bush_")) + N)
			{
				return true;
			}
		}
		return Suffix == TEXT("Shrub") || Suffix == TEXT("Branch") || Suffix == TEXT("Flower_01") || Suffix == TEXT("Flower_02");
	}
}

TArray<ExoLightFoliage::FEntry> FExoVegetationRenderLibrary::GetLightFoliageEntries(EVegetationSpecies Species)
{
	return GetLFEntriesForSpecies(Species);
}

FString FExoVegetationRenderLibrary::GetLightFoliageMeshPath(const ExoLightFoliage::FEntry& Entry)
{
	if (Entry.MeshName == nullptr || Entry.MeshName[0] == 0)
	{
		return FString();
	}
	return FString::Printf(TEXT("%s/%s.%s"), ExoLightFoliage::MeshDir, Entry.MeshName, Entry.MeshName);
}

FString FExoVegetationRenderLibrary::GetLightFoliageMaterialPath(const FString& SourceMaterialName, bool bDryGrass, bool bFar)
{
	// SourceMaterialName is the asset name of a material slot's default material, e.g. "MI_Grass_04".
	FString Suffix = SourceMaterialName;
	if (Suffix.StartsWith(TEXT("MI_")))
	{
		Suffix.RightChopInline(3);
	}
	bool bIsGrass = false;
	if (Suffix.IsEmpty() || !IsMappedSourceMaterial(Suffix, bIsGrass))
	{
		return FString();
	}
	FString Derived = TEXT("MI_LF_");
	if (bDryGrass && bIsGrass)
	{
		Derived += TEXT("Dry_");
	}
	Derived += Suffix;
	if (bFar)
	{
		Derived += TEXT("_Far");
	}
	return FString::Printf(TEXT("%s/%s.%s"), ExoLightFoliage::DerivedMaterialDir, *Derived, *Derived);
}

bool FExoVegetationRenderLibrary::IsLightFoliageMesh(const FString& MeshPath)
{
	return MeshPath.StartsWith(TEXT("/Game/Light_Foliage/"));
}

bool FExoVegetationRenderLibrary::HasManifest()
{
	EnsureLoaded();
	FRenderLibraryCache& Cache = GetCache();
	FScopeLock Lock(&Cache.Lock);
	return Cache.bHasManifest;
}

FExoVegetationRenderLibrary::FMeshEntry FExoVegetationRenderLibrary::GetMeshEntry(EVegetationSpecies Species, uint8 Variant, bool bLow)
{
	EnsureLoaded();
	const int32 Index = static_cast<int32>(Species);
	if (Index < 0 || Index >= static_cast<int32>(EVegetationSpecies::Count))
	{
		return FMeshEntry();
	}

	FRenderLibraryCache& Cache = GetCache();
	FScopeLock Lock(&Cache.Lock);
	if (!Cache.Species.IsValidIndex(Index))
	{
		return FMeshEntry();
	}
	const FSpeciesMeshSet& Set = Cache.Species[Index];

	auto PickClamped = [Variant](const TArray<FMeshEntry>& Entries) -> FMeshEntry
	{
		if (Entries.Num() == 0)
		{
			return FMeshEntry();
		}
		const int32 Clamped = FMath::Clamp(static_cast<int32>(Variant), 0, Entries.Num() - 1);
		return Entries[Clamped];
	};

	if (bLow)
	{
		// Dedicated low entry: low[0] when there is a single one, clamped variant otherwise.
		// No low mesh in the manifest -> reuse the detailed mesh so the far range still renders.
		return Set.Low.Num() > 0 ? PickClamped(Set.Low) : PickClamped(Set.Detailed);
	}
	return PickClamped(Set.Detailed);
}

FString FExoVegetationRenderLibrary::GetMeshPath(EVegetationSpecies Species, uint8 Variant, bool bLow)
{
	return GetMeshEntry(Species, Variant, bLow).MeshPath;
}

float FExoVegetationRenderLibrary::GetGroundOffsetCm(const FString& MeshPath)
{
	if (MeshPath.IsEmpty())
	{
		return 0.0f;
	}
	EnsureLoaded();
	FRenderLibraryCache& Cache = GetCache();
	FScopeLock Lock(&Cache.Lock);
	const float* Found = Cache.GroundOffsets.Find(MeshPath);
	return Found != nullptr ? *Found : 0.0f;
}

FString FExoVegetationRenderLibrary::GetSpeciesKey(EVegetationSpecies Species)
{
	const int32 Index = static_cast<int32>(Species);
	if (Index < 0 || Index >= FExoVegetationSpeciesRegistry::Num())
	{
		return FString();
	}
	return FExoVegetationSpeciesRegistry::GetKey(Species);
}

UStaticMesh* FExoVegetationRenderLibrary::LoadMesh(const FString& MeshPath)
{
	if (MeshPath.IsEmpty())
	{
		return nullptr;
	}
	// Quiet + no-warn: missing vegetation assets are expected (species without art) and handled by the caller.
	// Game thread only (UObject loading). The library cache itself never caches UObject pointers.
	return LoadObject<UStaticMesh>(nullptr, *MeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
}

// ============================================================================
// Stage 2.5: Frostscape-native mesh material overrides (calm wind on our masters)
// ============================================================================

namespace
{
	UMaterialInterface* LoadVegOverrideMaterial(const TCHAR* Path)
	{
		return LoadObject<UMaterialInterface>(nullptr, Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
}

bool FExoVegetationRenderLibrary::IsFrostscapeOverrideMesh(const FString& MeshPath)
{
	if (MeshPath.IsEmpty())
	{
		return false;
	}
	const FString BaseName = FPaths::GetBaseFilename(MeshPath);
	return BaseName.StartsWith(TEXT("SM_Hemlock")) || BaseName.StartsWith(TEXT("SM_Fern")) || BaseName.StartsWith(TEXT("SM_Bush"));
}

int32 FExoVegetationRenderLibrary::ApplyFrostscapeMaterialOverrides(UStaticMeshComponent* Component)
{
	if (Component == nullptr)
	{
		return 0;
	}
	UStaticMesh* Mesh = Component->GetStaticMesh();
	if (Mesh == nullptr)
	{
		return 0;
	}
	const FString MeshName = Mesh->GetName();
	const bool bHemlock = MeshName.StartsWith(TEXT("SM_Hemlock"));
	const bool bFern = MeshName.StartsWith(TEXT("SM_Fern"));
	const bool bBush = MeshName.StartsWith(TEXT("SM_Bush"));
	if (!bHemlock && !bFern && !bBush)
	{
		return 0;
	}

	// Our calm-wind material instances (built by Scripts/vegetation/import_vegetation_assets.py).
	UMaterialInterface* LeafMI = nullptr;
	UMaterialInterface* BarkMI = nullptr;
	if (bHemlock)
	{
		LeafMI = LoadVegOverrideMaterial(TEXT("/Game/Materials/Vegetation/MI_Foliage_hemlock.MI_Foliage_hemlock"));
		BarkMI = LoadVegOverrideMaterial(TEXT("/Game/Materials/Vegetation/MI_Bark_hemlock.MI_Bark_hemlock"));
	}
	else if (bFern)
	{
		LeafMI = LoadVegOverrideMaterial(TEXT("/Game/Materials/Vegetation/MI_Foliage_fern.MI_Foliage_fern"));
	}
	else
	{
		LeafMI = LoadVegOverrideMaterial(TEXT("/Game/Materials/Vegetation/MI_Foliage_bush.MI_Foliage_bush"));
		BarkMI = LoadVegOverrideMaterial(TEXT("/Game/Materials/Vegetation/MI_Bark_bush.MI_Bark_bush"));
	}

	int32 Overridden = 0;
	const TArray<FStaticMaterial>& Materials = Mesh->GetStaticMaterials();
	for (int32 Index = 0; Index < Materials.Num(); ++Index)
	{
		const FName SlotFName = Materials[Index].MaterialSlotName.IsNone() ? Materials[Index].ImportedMaterialSlotName : Materials[Index].MaterialSlotName;
		const FString Slot = SlotFName.ToString().ToLower();
		if (Slot.Contains(TEXT("snow")))
		{
			continue; // native snow slot stays (invisible while MPC_Season.WinterAmount == 0, no wind)
		}
		UMaterialInterface* NewMaterial = nullptr;
		if (Slot.Contains(TEXT("leaf")))
		{
			NewMaterial = LeafMI; // 'Leafs' on Frostscape meshes
		}
		else if (Slot.Contains(TEXT("bark")) || Slot.Contains(TEXT("wood")) || Slot.Contains(TEXT("stem")) || Slot.Contains(TEXT("trunk")))
		{
			NewMaterial = BarkMI;
		}
		if (NewMaterial == nullptr)
		{
			continue;
		}
		Component->SetMaterial(Index, NewMaterial);
		++Overridden;
	}
	return Overridden;
}
