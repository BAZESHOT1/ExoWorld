#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "ExoVegetationWorldActor.generated.h"

class UHierarchicalInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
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

/** One plant to batch-add into the HISM components (Stage 4: chunk visual builds use AddInstances batches). */
struct FExoVegetationVisualItem
{
	uint64 PlantId = 0;
	EVegetationSpecies Species = EVegetationSpecies::GrassMeadow;
	uint8 Variant = 0;
	/** Base transform at the terrain contact point (location / yaw+tilt rotation / spawn scale). */
	FTransform Transform = FTransform::Identity;
};

/**
 * Single world actor owning all HISM components for shrubs and grass (Stage 4 Light Foliage).
 *
 * Stage 4 (Agent LF):
 *  - Grass + shrub/small-plant species render the user-provided Light Foliage pack meshes
 *    (/Game/Light_Foliage/Meshes) with the pack master material (M_Master_Foliage) through derived
 *    material instances under /Game/Vegetation/LF (MI_LF_* near, MI_LF_*_Far for the far ring).
 *  - Old trees are removed from this system (Agent ALDER owns the new Black Alder tree system):
 *    AddTreeVisuals is a no-op and tree species have no Light Foliage mapping entries.
 *  - Instance insertion is batched: AddGrassBatch / AddShrubBatch issue ONE HISM AddInstances call
 *    per (species, variant, LOD) group per chunk instead of one AddInstance per plant (hitch fix).
 *  - Near grass/shrub components use MIDs driven by UExoWindSubsystem (WindPower / WindSpeed
 *    material parameters of the pack master); the far ring is static (no WPO, no SSS).
 *
 * The class owns a stable visual-handle table: Add*Visuals / Add*Batch return opaque uint64 handles
 * which are stored by the vegetation subsystem per chunk and removed with RemoveVisuals / RemoveAll.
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

	/** Validates the Light Foliage mapping and prepares components. Returns number of species with a loadable mesh. */
	int32 InitializeVisuals();

	/** Old tree layer is disabled: kept as a compiling no-op for callers (Agent ALDER owns new trees). */
	void AddTreeVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);
	/** Adds detailed + low-LOD instances of one shrub. Appends visual handles (detailed then low) to OutVisualHandles. */
	void AddShrubVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);
	/** Adds detailed + low-LOD instances of one grass clump. Appends visual handles (detailed then low) to OutVisualHandles. */
	void AddGrassVisuals(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);

	/**
	 * Stage 4 hitch fix: batch-add grass for a whole chunk. One AddInstances call per (species,
	 * variant, LOD) group. OutDetailed/OutLow are aligned 1:1 with Items (0 = no visual for that item).
	 */
	void AddGrassBatch(const TArray<FExoVegetationVisualItem>& Items, TArray<uint64>& OutDetailed, TArray<uint64>& OutLow);
	/** Batch-add shrubs for a whole chunk. OutHandlesPerItem[i] holds the handles of Items[i]. */
	void AddShrubBatch(const TArray<FExoVegetationVisualItem>& Items, TArray<TArray<uint64>>& OutHandlesPerItem);

	/** Removes one visual instance previously returned by Add*Visuals. */
	void RemoveVisual(uint64 VisualHandle);

	// ------------------------------------------------------------------ Stage 5.5 spawn-in growth
	/**
	 * Spawn-in growth animation (cvar Exo.Veg.SpawnAnim, default 1):
	 *  - instances added within (far cull distance + GrowthLeadCm) of the view focus start tiny (4..42 % of their
	 *    full size, scaled about their own origin so the base stays planted) and ease out to full size over
	 *    ~0.65-0.95 s after a per-plant random delay of 0..0.35 s;
	 *  - instances added farther away are already invisible (beyond the cull distance) and are added at full
	 *    size directly, so they are mature long before the player can see them (zero per-frame cost);
	 *  - only components with growing instances are touched; UpdateInstanceTransform batching runs per contiguous
	 *    run with a per-frame time/instance budget and stops completely once growth finishes.
	 */
	void SetSpawnAnimationEnabled(bool bEnable) { bSpawnAnimEnabled = bEnable; }
	bool IsSpawnAnimationEnabled() const { return bSpawnAnimEnabled; }
	void SetGrowthFocus(const FVector& InFocusCm) { GrowthFocusCm = InFocusCm; }
	const FVector& GetGrowthFocus() const { return GrowthFocusCm; }
	/** Advances growth by DeltaSeconds (call once per frame on the game thread). */
	void AdvanceSpawnAnimation(float DeltaSeconds);
	/** Jumps every growing instance to full scale immediately (world teardown / QA). */
	void FinishAllSpawnAnimation();
	/** Number of instances currently in the growth phase (QA/debug). */
	int32 GetGrowingInstanceCount() const;
	int32 GetSpawnAnimatedTotal() const { return SpawnAnimatedTotal; }
	int32 GetSpawnCompletedTotal() const { return SpawnCompletedTotal; }
	double GetLastAnimMs() const { return LastAnimMs; }
	/** Start scale for an instance at DistanceCm from the growth focus for a category with raw far cull FarCullCm (1 = add at full size). */
	float ComputeSpawnStartScale(EVegetationKind Kind, float DistanceCm) const;
	/** Growth is active inside effective far cull + this lead distance (cm). */
	static constexpr float GrowthLeadCm = 3000.0f;
	static constexpr float GrowthNearStartScale = 0.04f;
	static constexpr float GrowthFarStartScale = 0.42f;
	/** Removes several handles (handles unknown or already removed are ignored). */
	void RemoveVisuals(const TArray<uint64>& VisualHandles);
	void RemoveAllVisuals();

	/** Distance thresholds in cm (measured from the active camera); defaults scale with quality. */
	void SetLodDistances(float TreeDetailedCm, float TreeFarCm, float ShrubDetailedCm, float ShrubFarCm, float GrassDetailedCm, float GrassFarCm);
	FExoVegetationVisualStats GetVisualStats() const;
	double GetLastAddMilliseconds() const { return LastAddMs; }

private:
	/** Camera-distance thresholds (cm) of the two-tier visual LOD for shrabs and grass (trees unused). */
	struct FLodDistances
	{
		float TreeDetailedCm = 9500.0f;
		float TreeFarCm = 22000.0f;
		float ShrubDetailedCm = 4200.0f;
		float ShrubFarCm = 11000.0f;
		float GrassDetailedCm = 1900.0f;
		float GrassFarCm = 5500.0f;
	};

	/**
	 * One lazily created HISM component. IndexToHandle mirrors the component's instance array:
	 * entry [i] is the visual handle of HISM instance i (0 marks a dead slot). HISM removes
	 * instances with swap-remove, so RemoveVisual mirrors the last entry into the removed slot.
	 */
	struct FVisualComponent
	{
		TObjectPtr<UHierarchicalInstancedStaticMeshComponent> Component = nullptr;
		EVegetationKind Kind = EVegetationKind::Grass;
		uint8 bLow = 0;
		bool bLightFoliage = false;
		TArray<uint64> IndexToHandle;
		/** Near-only wind MIDs created for this component (owned by ActiveMIDs as well). */
		TArray<TObjectPtr<UMaterialInstanceDynamic>> WindMIDs;

		/** Stage 5.5 spawn-in growth entry of one HISM instance (instance index is patched on swap-remove). */
		struct FGrowthInstance
		{
			int32 InstanceIndex = INDEX_NONE;
			/** Full-size target transform (world space). */
			FTransform FullTransform = FTransform::Identity;
			/** Actor growth clock value when the instance was added. */
			float StartClock = 0.0f;
			float Delay = 0.0f;
			float Duration = 0.8f;
			float StartScale = 0.04f;
			bool bFinished = false;
		};
		/** Instances of this component still growing; kept sorted by InstanceIndex (bGrowthDirty after a swap-remove). */
		TArray<FGrowthInstance> Growing;
		bool bGrowthDirty = false;
	};

	/** Live visual handle. ComponentIndex/InstanceIndex are patched whenever HISM swap-removes. */
	struct FHandleRecord
	{
		int32 ComponentIndex = INDEX_NONE;
		int32 InstanceIndex = INDEX_NONE;
		uint64 PlantId = 0;
		EVegetationKind Kind = EVegetationKind::Grass;
		uint8 bLow = 0;
	};

	/** Shared body of AddShrubVisuals / AddGrassVisuals. Appends 0..2 handles to OutVisualHandles. */
	void AddVisualPair(EVegetationKind ExpectedKind, uint64 PlantId, EVegetationSpecies Species, uint8 Variant, const FTransform& BaseTransform, TArray<uint64>& OutVisualHandles);
	/** Adds one instance (detailed or low) and returns its handle, or 0 when no valid mesh/component exists. */
	uint64 AddInstanceInternal(uint64 PlantId, EVegetationSpecies Species, uint8 Variant, bool bLow, const FTransform& BaseTransform);
	/** Batch body shared by AddGrassBatch / AddShrubBatch. */
	void AddVisualBatch(EVegetationKind ExpectedKind, const TArray<FExoVegetationVisualItem>& Items, TArray<uint64>* OutDetailedOrNull, TArray<uint64>* OutLowOrNull, TArray<TArray<uint64>>* OutHandlesPerItemOrNull);
	/** Finds or lazily creates the HISM component for (species, resolved mapping entry, lod). */
	int32 EnsureComponent(EVegetationSpecies Species, uint8 Variant, bool bLow, float& OutGroundOffsetCm, float& OutScale);
	/** Maps a requested variant to the canonical Light Foliage mapping entry index (INDEX_NONE = no mesh). */
	int32 ResolveEntryIndex(EVegetationSpecies Species, uint8 Variant, bool bLow) const;
	/** Quiet LoadObject with a negative cache for missing meshes. */
	UStaticMesh* LoadMeshCached(const FString& MeshPath);
	/** Quiet LoadObject with a cache for derived / pack material instances. */
	UMaterialInterface* LoadMaterialCached(const FString& MaterialPath);
	/** Applies SetCullDistances + WorldPositionOffsetDisableDistance for the component's category and lod. */
	void ApplyCullDistances(FVisualComponent& Record) const;
	/**
	 * Stage 5.7 OPT-VEG: re-reads the vegetation perf cvars (Exo.Veg.ShrubShadows / Exo.Veg.WPO.CullCm /
	 * Exo.Veg.WPO.Velocity / Exo.Veg.CullScale, each -1 / auto = quality preset) and applies them to every HISM
	 * component when they changed (cheap no-op otherwise). bForce re-applies even when the cvars are unchanged
	 * (LOD distances changed). Called when a component is created, from SetLodDistances and polled once per frame
	 * from AdvanceSpawnAnimation.
	 */
	void ApplyPerfSettings(bool bForce);
	/** Applies the cached perf settings (shadow flags, WPO velocity, cull scale, WPO disable distance) to one component. */
	void ApplyPerfToComponent(FVisualComponent& Record) const;
	/** Stage 5.7: WPO disable distance (cm) for a component whose own end cull distance is ComponentEndCull (0 = never disable). */
	int32 ResolveWPODisableDistanceCm(int32 ComponentEndCull) const;
	/** Destroys every HISM component (full reset for InitializeVisuals). */
	void DestroyAllComponents();
	/** Patches the growth list of a component after HISM swap-removed LastIndex into RemovedIndex (-1: drop only). */
	void PatchGrowthOnRemove(FVisualComponent& Record, int32 RemovedIndex, int32 LastIndex);

	/** Actor-wide growth clock (seconds, advances only in AdvanceSpawnAnimation). */
	float GrowthClock = 0.0f;
	/** View / stream focus used to decide near (grow in) vs far (add at full size) when instances are added. */
	FVector GrowthFocusCm = FVector::ZeroVector;
	bool bSpawnAnimEnabled = true;
	int32 SpawnAnimatedTotal = 0;
	int32 SpawnCompletedTotal = 0;
	double LastAnimMs = 0.0;
	/** Reusable scratch buffer of one contiguous run of updated transforms. */
	TArray<FTransform> GrowthScratch;
	/** Throttled QA growth log accumulators (Exo.Stream.Log). */
	int32 GrowLogAdded = 0;
	int32 GrowLogGrow = 0;
	int32 GrowLogFull = 0;
	float GrowLogMinStart = 1.0f;
	float GrowLogMaxStart = 0.0f;
	double GrowLogLastReal = 0.0;

	/** Components in creation order; FHandleRecord::ComponentIndex indexes this array. */
	TArray<FVisualComponent> VisualComponents;
	/** (species | resolved entry index | lod) -> index into VisualComponents. */
	TMap<uint32, int32> ComponentLookup;
	/** VisualHandle -> live instance location. */
	TMap<uint64, FHandleRecord> Handles;
	/** (species, variant, lod) -> resolved mapping entry index (INDEX_NONE = no mesh). */
	mutable TMap<uint32, int32> ResolvedEntryCache;
	/** Mesh paths that failed to load; stops repeated LoadObject attempts for the same missing asset. */
	TSet<FString> FailedMeshPaths;
	/** Material paths that failed to load. */
	TSet<FString> FailedMaterialPaths;
	/** Loaded materials (pack/derived), kept alive by this UPROPERTY. */
	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UMaterialInterface>> MaterialCache;
	/** All wind MIDs created for near components (kept alive; registered with UExoWindSubsystem). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> ActiveMIDs;
	FLodDistances Lods;
	/** Stage 5.7 OPT-VEG cached render settings (resolved from cvars + quality preset, polled by ApplyPerfSettings). */
	int32 AppliedShrubShadows = 0;
	int32 AppliedWPOCullCm = 0;
	int32 AppliedWPOVelocity = 0;
	float AppliedCullScale = 1.0f;
	bool bPerfSettingsValid = false;
	/** Monotonic handle counter, never reset for the lifetime of the actor (stale handles stay invalid). */
	uint64 NextHandle = 1;
	bool bVisualsInitialized = false;
	int32 NumSpeciesWithDetailedMesh = 0;
	/** One-shot diagnostics latch for GetVisualStats when a HISM instance count disagrees with IndexToHandle. */
	mutable bool bWarnedMirrorDesync = false;
	/** One-shot material log latch (derived / fallback per mesh family). */
	TSet<FName> LoggedMaterialKinds;

	/** Snapshot of the last GetVisualStats() call (kept for debugger inspection). */
	mutable FExoVegetationVisualStats Stats;
	double LastAddMs = 0.0;
};
