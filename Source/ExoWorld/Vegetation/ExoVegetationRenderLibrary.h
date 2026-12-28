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
	static FString GetMeshPath(EVegetationSpecies Species, uint8 Variant, bool bLow);
	static float GetGroundOffsetCm(const FString& MeshPath);

	/** Asset key: "spruce", "shrub_low", "grass_meadow", ... */
	static FString GetSpeciesKey(EVegetationSpecies Species);
	/** Convenience: /Script/Engine.StaticMesh path loading with quiet warnings. */
	static class UStaticMesh* LoadMesh(const FString& MeshPath);
};
