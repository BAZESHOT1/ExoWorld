#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Trees/ExoTreeTypes.h"
#include "ExoTreeWorldActor.generated.h"

class UHierarchicalInstancedStaticMeshComponent;
class UCapsuleComponent;
class USceneComponent;

/** One blocking trunk collider request for a standing tree near the local player. */
struct FExoTreeColliderDesc
{
	uint64 TreeId = 0;
	FVector BasePos = FVector::ZeroVector;
	float RadiusCm = 30.0f;
	float HalfHeightCm = 180.0f;
};

/**
 * Single actor that owns the HISM components of all standing (undamaged) Black Alder trees:
 * one UHierarchicalInstancedStaticMeshComponent per pack variant (20 total), created lazily.
 *
 * The pack SimpleWind meshes ship 4..7 authored LODs (see TREES_ALDER.md), so HISM per-instance
 * LOD selection covers distance detail. Instances are added per chunk in batches and removed by
 * swap-remove with a mirror table that keeps TreeId -> instance index valid after any removal
 * order. No collision, no tick, not replicated: every machine builds the same visuals from the
 * deterministic generator; modified trees are rendered by AExoAlderActor instead.
 */
UCLASS()
class EXOWORLD_API AExoTreeWorldActor : public AActor
{
	GENERATED_BODY()

public:
	AExoTreeWorldActor();

	/** Sets the component far cull distance (cm) from the quality preset. */
	void SetFarCullDistanceCm(float InFarCm);

	/** Adds one standing tree instance. Returns false when the pack mesh is missing. */
	bool AddTree(uint64 TreeId, uint8 Variant, const FVector& BasePos, float YawDeg, float Scale);
	/** Batch variant: adds several instances of one variant and rebuilds the HISM tree once. */
	int32 AddTrees(uint8 Variant, const TArray<FTransform>& Transforms, const TArray<uint64>& TreeIds);

	/** Removes the instance of TreeId (swap-remove aware). Returns false when not present. */
	bool RemoveTree(uint64 TreeId);
	bool HasTree(uint64 TreeId) const { return TreeToInstance.Contains(TreeId); }
	void RemoveAllTrees();

	int32 GetInstanceCount() const;
	int32 GetComponentCount() const { return Components.Num(); }
	UHierarchicalInstancedStaticMeshComponent* GetComponent(uint8 Variant) const;
	/** Triggers pending async HISM tree builds (optional; AddTrees already requests them). */
	void RebuildOutdated();

	// ------------------------------------------------------------------ Stage 5.5 spawn-in growth
	/**
	 * Spawn-in growth for streamed trees (cvar Exo.Tree.SpawnAnim, default 1): trees added inside
	 * (effective far cull + GrowthLeadCm) of the view focus are inserted at ~0.82-0.88 scale at their base
	 * transform and ease out to 1.0 over ~0.65-0.9 s with a per-tree delay (0..0.25 s); trees added farther
	 * away (beyond the cull distance, invisible) are inserted at full size directly. Scale-only HISM updates run
	 * per contiguous run with a per-frame budget and stop once every tree has finished growing.
	 */
	void SetSpawnAnimationEnabled(bool bEnable) { bSpawnAnimEnabled = bEnable; }
	bool IsSpawnAnimationEnabled() const { return bSpawnAnimEnabled; }
	void SetGrowthFocus(const FVector& InFocusCm) { GrowthFocusCm = InFocusCm; }
	void AdvanceSpawnAnimation(float DeltaSeconds);
	/** Jumps every growing tree (or only TreeId when != 0) to full scale (actor handoff / teardown). */
	void FinishAllSpawnAnimation(uint64 OnlyTreeId = 0);
	int32 GetGrowingInstanceCount() const;
	int32 GetSpawnAnimatedTotal() const { return SpawnAnimatedTotal; }
	int32 GetSpawnCompletedTotal() const { return SpawnCompletedTotal; }
	double GetLastAnimMs() const { return LastAnimMs; }
	static constexpr float GrowthLeadCm = 3000.0f;

	/**
	 * Blocking trunk collision: keeps a pooled UCapsuleComponent on every tree in Desired (the
	 * standing trees near the local player). Capsules are only created on demand, reused through
	 * a free list and disabled when their tree is no longer desired (felled / damaged / streamed
	 * out). They block Pawn / Vehicle / PhysicsBody movement only; they never intercept traces.
	 */
	void UpdateColliders(const TArray<FExoTreeColliderDesc>& Desired);
	void ClearColliders();
	int32 GetActiveColliderCount() const { return TreeCollider.Num(); }
	/** Collider pool growth for tests/stats. */
	int32 GetColliderPoolSize() const { return ColliderPool.Num(); }

	/** Stage 5.7 OPT-VEG: cached tree render perf settings (resolved from cvars + quality preset). */
	int32 GetAppliedWPOCullCm() const { return AppliedTreeWPOCullCm; }
	int32 GetAppliedWPOVelocity() const { return AppliedTreeWPOVelocity != 0 ? 1 : 0; }
	float GetAppliedCullScale() const { return AppliedTreeCullScale; }

private:
	UHierarchicalInstancedStaticMeshComponent* EnsureComponent(uint8 Variant);
	/**
	 * Stage 5.7 OPT-VEG: reads Exo.Tree.WPO.CullCm / Exo.Tree.WPO.Velocity / Exo.Tree.CullScale (each -1 = auto
	 * from the quality preset) and applies them to every tree HISM when they changed (cheap no-op otherwise).
	 * bForce re-applies even when the cvars are unchanged (far cull distance changed).
	 */
	void ApplyPerfSettings(bool bForce);
	/** Applies the cached perf settings (cull distance incl. scale, WPO disable distance, WPO velocity output) to one component. */
	void ApplyPerfToComponent(UHierarchicalInstancedStaticMeshComponent* Comp) const;
	/** Stage 5.7: end cull distance (cm) for the current FarCullCm and cull scale. */
	int32 ResolveEndCullCm() const;
	/** Stage 5.7: WPO disable distance (cm) for a component with end cull EndCull (0 = never disable). */
	int32 ResolveWPODisableDistanceCm(int32 EndCull) const;

	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> Components;

	/** Components[Variant] -> TreeId per HISM instance index (mirrors HISM swap-remove). */
	TArray<TArray<uint64>> IndexToTreeId;
	/** TreeId -> (Variant, instance index). */
	TMap<uint64, TPair<uint8, int32>> TreeToInstance;
	float FarCullCm = 18500.0f;
	/** Stage 5.7 OPT-VEG cached render settings (polled by ApplyPerfSettings). */
	int32 AppliedTreeWPOCullCm = 0;
	int32 AppliedTreeWPOVelocity = 0;
	float AppliedTreeCullScale = 1.0f;
	bool bPerfSettingsValid = false;

	/** Stage 5.5 spawn-in growth entry of one HISM tree instance (local/component space == world, root at origin). */
	struct FGrowthInstance
	{
		int32 InstanceIndex = INDEX_NONE;
		uint64 TreeId = 0;
		FTransform FullTransform = FTransform::Identity;
		float StartClock = 0.0f;
		float Delay = 0.0f;
		float Duration = 0.8f;
		float StartScale = 0.84f;
		bool bFinished = false;
	};
	/** Per variant component: instances still growing (sorted by InstanceIndex when GrowthDirty is set). */
	TArray<TArray<FGrowthInstance>> Growing;
	TArray<bool> GrowthDirty;
	float GrowthClock = 0.0f;
	FVector GrowthFocusCm = FVector::ZeroVector;
	bool bSpawnAnimEnabled = true;
	int32 SpawnAnimatedTotal = 0;
	int32 SpawnCompletedTotal = 0;
	double LastAnimMs = 0.0;
	TArray<FTransform> GrowthScratch;
	/** Throttled QA growth log accumulators (Exo.Stream.Log). */
	int32 GrowLogAdded = 0;
	int32 GrowLogGrow = 0;
	int32 GrowLogFull = 0;
	float GrowLogMinStart = 1.0f;
	float GrowLogMaxStart = 0.0f;
	double GrowLogLastReal = 0.0;
	void PatchGrowthOnRemove(int32 Variant, int32 RemovedIndex, int32 LastIndex);
	float ComputeSpawnStartScale(float DistanceCm) const;

	// Blocking trunk colliders (pooled capsules on standing trees near the local player).
	UPROPERTY(Transient)
	TArray<TObjectPtr<UCapsuleComponent>> ColliderPool;
	/** ColliderPool index -> TreeId currently using that capsule (0 = free). */
	TArray<uint64> PoolTreeId;
	TArray<int32> FreeColliderSlots;
	/** TreeId -> ColliderPool index. */
	TMap<uint64, int32> TreeCollider;
};
