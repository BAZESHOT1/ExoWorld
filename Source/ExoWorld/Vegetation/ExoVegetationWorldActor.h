#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "ExoVegetationWorldActor.generated.h"

class UHierarchicalInstancedStaticMeshComponent;
class UStaticMesh;

struct FExoVegetationVisualStats
{
	int32 TreeDetailedInstances = 0;
	int32 TreeLowInstances = 0;
	int32 ShrubDetailedInstances = 0;
	int32 ShrubLowInstances = 0;
	int32 GrassDetailedInstances = 0;
	int32 GrassLowInstances = 0;
	int32 TotalInstances = 0;
	int32 ActiveComponents = 0;
	int32 PhysicalBodies = 0; // HISM visuals never create physics bodies; informative

	FString ToString() const
	{
		return FString::Printf(TEXT("trees %d+%d, shrubs %d+%d, grass %d+%d, comps %d"), TreeDetailedInstances, TreeLowInstances, ShrubDetailedInstances, ShrubLowInstances, GrassDetailedInstances, GrassLowInstances, ActiveComponents);
	}
};

/**
 * Single world actor owning all HISM components for trees, shrubs and grass (Stage 2).
 *
 * No actor is created per blade, leaf or plant. The actor reads Content/Vegetation/render_manifest.json
 * (written by the asset pipeline) and lazily creates one detailed and one low-detail HISM per
 * species/variant. Detailed components render up to a LOD switch distance, low-detail components
 * take over from there to the far cull distance, cross-fading with dithered LOD transitions.
 *
 * The class owns a stable visual-handle table: Add*Visuals returns opaque uint64 handles which are
 * stored by the vegetation subsystem per chunk and removed with RemoveVisuals / RemoveAll.
 * Removal uses HISM swap-remove internally while patching moved-instance indices, so handles remain
 * valid until removed regardless of removal order.
 *
 * Threading: every method must be called on the game thread (actors, components, UObject loading).
 * Lifecycle: spawned at the world origin by UVegetationSubsystem; the actor does not tick and is not
 * replicated (visuals are built locally on server and clients from the same deterministic data).
 */
UCLASS()
class EXOWORLD_API AExoVegetationWorldActor : public AActor
{
	GENERATED_BODY()

public:
	AExoVegetationWorldActor();

	/** Loads render_manifest.json and prepares components. Returns number of species with a valid detailed mesh. */
	int32 InitializeVisuals();

	/** Adds detailed + low-LOD instances of a tree. Returns visual handles to later pass to RemoveVisuals. */
	void AddTreeVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);
	void AddShrubVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);
	void AddGrassVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);

	/** Removes one visual instance previously returned by Add*Visuals. */
	void RemoveVisual(uint64 VisualHandle);
	/** Removes several handles (handles unknown or already removed are ignored). */
	void RemoveVisuals(const TArray<uint64>& VisualHandles);
	void RemoveAllVisuals();

	/** Distance thresholds in cm (measured from the active camera); defaults scale with quality. */
	void SetLodDistances(float TreeDetailedCm, float TreeFarCm, float ShrubDetailedCm, float ShrubFarCm, float GrassDetailedCm, float GrassFarCm);
	FExoVegetationVisualStats GetVisualStats() const;
	double GetLastAddMilliseconds() const { return LastAddMs; }

private:
	/** Camera-distance thresholds (cm) of the two-tier visual LOD for trees, shrubs and grass. */
	struct FLodDistances
	{
		float TreeDetailedCm = 9500.0f;
		float TreeFarCm = 22000.0f;
		float ShrubDetailedCm = 5500.0f;
		float ShrubFarCm = 14000.0f;
		float GrassDetailedCm = 3200.0f;
		float GrassFarCm = 9500.0f;
	};

	/**
	 * One lazily created HISM component. IndexToHandle mirrors the component's instance array:
	 * entry [i] is the visual handle of HISM instance i (0 marks a dead slot). HISM removes
	 * instances with swap-remove, so RemoveVisual mirrors the last entry into the removed slot.
	 */
	struct FVisualComponent
	{
		TObjectPtr<UHierarchicalInstancedStaticMeshComponent> Component = nullptr;
		EVegetationKind Kind = EVegetationKind::Tree;
		uint8 bLow = 0;
		TArray<uint64> IndexToHandle;
	};

	/** Live visual handle. ComponentIndex/InstanceIndex are patched whenever HISM swap-removes. */
	struct FHandleRecord
	{
		int32 ComponentIndex = INDEX_NONE;
		int32 InstanceIndex = INDEX_NONE;
		uint64 PlantId = 0;
		EVegetationKind Kind = EVegetationKind::Tree;
		uint8 bLow = 0;
	};

	/** Shared body of AddTreeVisuals / AddShrubVisuals / AddGrassVisuals. Appends 0..2 handles to OutVisualHandles. */
	void AddVisualPair(EVegetationKind ExpectedKind, uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);
	/** Adds one instance (detailed or low) and returns its handle, or 0 when no valid mesh/component exists. */
	uint64 AddInstanceInternal(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, bool bLow, const FTransform& BaseTransform);
	/** Finds or lazily creates the HISM component for (species, resolved manifest entry, lod). */
	int32 EnsureComponent(EVegetationSpecies Species, uint8 Variant, bool bLow, float& OutGroundOffsetCm, float& OutScale);
	/** Maps a requested variant to the canonical manifest entry index used by GetMeshEntry (clamped/fallback). */
	int32 ResolveEntryIndex(EVegetationSpecies Species, uint8 Variant, bool bLow) const;
	/** Quiet LoadObject with a negative cache for missing assets. */
	UStaticMesh* LoadMeshCached(const FString& MeshPath);
	/** Applies SetCullDistances for the component's category and lod from Lods. */
	void ApplyCullDistances(FVisualComponent& Record) const;
	/** Destroys every HISM component (full reset for InitializeVisuals). */
	void DestroyAllComponents();

	/** Components in creation order; FHandleRecord::ComponentIndex indexes this array. */
	TArray<FVisualComponent> VisualComponents;
	/** (species | resolved entry index | lod) -> index into VisualComponents. */
	TMap<uint32, int32> ComponentLookup;
	/** VisualHandle -> live instance location. */
	TMap<uint64, FHandleRecord> Handles;
	/** (species, variant, lod) -> resolved manifest entry index (INDEX_NONE = no mesh). */
	mutable TMap<uint32, int32> ResolvedEntryCache;
	/** Mesh paths that failed to load; stops repeated LoadObject attempts for the same missing asset. */
	TSet<FString> FailedMeshPaths;
	FLodDistances Lods;
	/** Monotonic handle counter, never reset for the lifetime of the actor (stale handles stay invalid). */
	uint64 NextHandle = 1;
	bool bVisualsInitialized = false;
	int32 NumSpeciesWithDetailedMesh = 0;
	/** One-shot diagnostics latch for GetVisualStats when a HISM instance count disagrees with IndexToHandle. */
	mutable bool bWarnedMirrorDesync = false;
	/** One-shot log latch: WPO disabled on Frostscape-native (pack Pivot Painter 2.0 wind) components. */
	bool bLoggedFrostscapeWindDisabled = false;

	/** Snapshot of the last GetVisualStats() call (kept for debugger inspection). */
	mutable FExoVegetationVisualStats Stats;
	double LastAddMs = 0.0;
};
