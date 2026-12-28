#pragma once

#include "CoreMinimal.h"
#include "Vegetation/ExoVegetationTypes.h"

/**
 * Shared access to Content/Vegetation/render_manifest.json (written by the Stage 2 asset pipeline).
 *
 * Manifest schema (version 1):
 * {
 *   "version": 1,
 *   "trees":  { "<species key>": { "detailed": [ { "mesh": "/Game/...", "ground_offset_cm": 0.0 }, ... ],
 *                                   "low":      [ { "mesh": "/Game/...", "ground_offset_cm": 0.0 } ] }, ... },
 *   "shrubs": { "<species key>": { "detailed": [...], "low": [...] }, ... },
 *   "grass":  { "<species key>": { "detailed": [...], "low": [...] }, ... }
 * }
 *
 * Species keys: spruce, fir, pine, birch, oak, beech, shrub_low, shrub_thicket, shrub_tall,
 * shrub_broad, grass_meadow, grass_tall, grass_dry. Missing manifest/assets fall back to the
 * naming convention SM_Tree_<key>_<variant> / SM_Tree_<key>_lod etc. under /Game/Meshes/Vegetation/.
 * All functions are thread-safe after the first Load() (called on the game thread).
 */
/**
 * Stage 4 (Agent LF): Light Foliage pack mapping (/Game/Light_Foliage, read-only user pack).
 *
 * Grass and shrub/small-plant species are rendered with pack meshes instead of the old procedural
 * grass clumps / Frostscape bushes. Trees are no longer rendered by the old vegetation system
 * (Agent ALDER owns the new Black Alder tree system under Source/ExoWorld/Trees).
 */
namespace ExoLightFoliage
{
	inline const TCHAR* const PackRoot = TEXT("/Game/Light_Foliage");
	inline const TCHAR* const MeshDir = TEXT("/Game/Light_Foliage/Meshes");
	inline const TCHAR* const MaterialDir = TEXT("/Game/Light_Foliage/Materials");
	/** Derived material instances built from the pack master by Scripts/vegetation/build_light_foliage_assets.py. */
	inline const TCHAR* const DerivedMaterialDir = TEXT("/Game/Vegetation/LF");

	struct FEntry
	{
		/** Mesh asset name under /Game/Light_Foliage/Meshes (e.g. "SM_Grass_01"). */
		const TCHAR* MeshName = nullptr;
		/** Uniform visual scale applied on top of the spawn scale (normalises pack mesh size to the species). */
		float EntryScale = 1.0f;
		/** Pivot/ground offset in cm added along world Z (pack pivots sit at ground level: 0). */
		float GroundOffsetCm = 0.0f;
		/** Dry straw palette (MI_LF_Dry_Grass_XX derived instances). */
		bool bDryGrass = false;
		/** Decorative flower variant (SM_Flowers_01). */
		bool bFlower = false;
	};
}

class EXOWORLD_API FExoVegetationRenderLibrary
{
public:
	struct FMeshEntry
	{
		FString MeshPath;
		float GroundOffsetCm = 0.0f;
		/** Optional per-entry uniform scale multiplier from the manifest ("scale", default 1).
		 *  Lets large source meshes (e.g. Frostscape Hemlock / bushes) be normalised to our species size. */
		float Scale = 1.0f;
	};

	static void EnsureLoaded();
	static void Reload();
	static bool HasManifest();

	/** Index 0..VariantCount-1 for detailed; bLow selects the low LOD entry (index clamped/fallback). */
	static FMeshEntry GetMeshEntry(EVegetationSpecies Species, uint8 Variant, bool bLow);

	// ------------------------------------------------------------------ Stage 4 Light Foliage mapping
	/** Pack mapping entries for a grass/shrub species (empty for tree species: old trees are disabled). */
	static TArray<ExoLightFoliage::FEntry> GetLightFoliageEntries(EVegetationSpecies Species);
	/** Full object path of a Light Foliage pack mesh: /Game/Light_Foliage/Meshes/<MeshName>.<MeshName>. */
	static FString GetLightFoliageMeshPath(const ExoLightFoliage::FEntry& Entry);
	/**
	 * Derived material path under /Game/Vegetation/LF for a pack source material asset name
	 * (e.g. "MI_Grass_04" -> "/Game/Vegetation/LF/MI_LF_Grass_04.MI_LF_Grass_04"; with bDryGrass
	 * "MI_LF_Dry_Grass_04"; bFar appends "_Far"). Empty when the source material is not mapped.
	 */
	static FString GetLightFoliageMaterialPath(const FString& SourceMaterialName, bool bDryGrass, bool bFar);
	/** True when MeshPath points into the Light Foliage pack. */
	static bool IsLightFoliageMesh(const FString& MeshPath);
	static FString GetMeshPath(EVegetationSpecies Species, uint8 Variant, bool bLow);
	static float GetGroundOffsetCm(const FString& MeshPath);

	/** Asset key: "spruce", "shrub_low", "grass_meadow", ... */
	static FString GetSpeciesKey(EVegetationSpecies Species);
	/** Convenience: /Script/Engine.StaticMesh path loading with quiet warnings. */
	static class UStaticMesh* LoadMesh(const FString& MeshPath);

	/**
	 * Stage 2.5: Frostscape-native meshes (SM_Hemlock*, SM_Fern*, SM_Bush*) are re-skinned with our calm-wind
	 * material instances (M_ExoTreeBark / M_ExoTreeFoliage, MPC_ExoWind) because the pack's own Pivot Painter 2.0
	 * wind is far too fast/twitchy (whole trunk rotating). Returns true for those mesh paths.
	 */
	static bool IsFrostscapeOverrideMesh(const FString& MeshPath);
	/**
	 * Applies our material instances to a component that uses a Frostscape-native mesh:
	 *   slot Leafs/Leaves -> MI_Foliage_hemlock / MI_Foliage_fern / MI_Foliage_bush
	 *   slot Bark         -> MI_Bark_hemlock / MI_Bark_bush
	 *   slot Snow         -> left native (hidden while MPC_Season.WinterAmount == 0)
	 * Returns the number of overridden slots. The caller keeps WPO enabled (our masters animate on Nanite + ISM).
	 */
	static int32 ApplyFrostscapeMaterialOverrides(class UStaticMeshComponent* Component);
};
