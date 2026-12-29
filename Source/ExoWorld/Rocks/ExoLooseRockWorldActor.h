#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoLooseRockWorldActor.generated.h"

class UInstancedStaticMeshComponent;
class UStaticMeshComponent;
class USceneComponent;
class UStaticMesh;
class UMaterialInterface;

/**
 * Stage 5.1 — single render actor for all loose rocks of the local world.
 *
 * Owns one UInstancedStaticMeshComponent per rock variant (5 total, created lazily) plus one movable
 * overlay shell component that draws the hover highlight (slightly scaled copy of the aimed rock's mesh
 * with /Game/Rocks/Materials/M_RockHighlight). No collision, no tick, not replicated: every machine
 * (server + clients) builds the same deterministic visuals locally; picked rocks are removed on all
 * machines through the rock subsystem.
 */
UCLASS()
class EXOWORLD_API AExoLooseRockWorldActor : public AActor
{
	GENERATED_BODY()

public:
	AExoLooseRockWorldActor();

	/** Adds one visible rock instance (world-space transform). Returns false when the variant mesh is missing. */
	bool AddRock(int32 RockId, int32 Variant, const FTransform& WorldTransform);
	/** Removes the instance of RockId (swap-remove aware). Returns false when not present. */
	bool RemoveRock(int32 RockId);
	void ClearAllRocks();
	bool HasRock(int32 RockId) const { return RockToInstance.Contains(RockId); }
	int32 GetInstanceCount() const;

	/**
	 * Hover highlight overlay: shows a 1.13x scaled shell of RockId's mesh with M_RockHighlight.
	 * RockId == 0 (or a rock that is not rendered) hides the shell. Cheap: only one extra draw call.
	 */
	void SetHighlightRock(int32 RockId);
	int32 GetHighlightRockId() const { return HighlightRockId; }
	bool IsHighlightVisible() const;

	UInstancedStaticMeshComponent* GetVariantComponent(int32 Variant) const;

	// ------------------------------------------------------------------ Stage 5.5 spawn-in growth
	/** Enables / disables the small scale-in animation of rocks streamed near the player (cvar Exo.Rock.SpawnAnim). */
	void SetSpawnAnimationEnabled(bool bEnable) { bSpawnAnimEnabled = bEnable; }
	void SetGrowthFocus(const FVector& InFocusCm) { GrowthFocusCm = InFocusCm; }
	/** Advances the scale-in animation (0.22 -> 1.0 over 0.35-0.6 s); no cost once every rock is grown. */
	void AdvanceSpawnAnimation(float DeltaSeconds);
	int32 GetGrowingInstanceCount() const { return Growing.Num(); }
	double GetLastAnimMs() const { return LastAnimMs; }
	/** Rocks added within this distance of the view focus grow in; farther ones are added at full size. */
	static constexpr float GrowthNearRadiusCm = 3500.0f;

	/** Loads /Game/Rocks/Meshes/SM_LooseRock_<Variant+1> (cached; may return nullptr if the asset is missing). */
	static UStaticMesh* LoadVariantMesh(int32 Variant);
	static UMaterialInterface* LoadHighlightMaterial();
	static constexpr int32 NumVariants = 5;
	/** Shell scale relative to the highlighted rock (1.0 = coplanar, 1.13 = visible outline/shell). */
	static constexpr float HighlightScale = 1.13f;

private:
	void EnsureRoot();
	UInstancedStaticMeshComponent* EnsureVariantComponent(int32 Variant);
	void EnsureHighlightComponent();
	/**
	 * Stage 5.7 OPT-VEG: polls Exo.Rock.Shadows (0 = loose-rock pebbles cast no dynamic shadow, default;
	 * 1 = cast shadows; -1 = auto, off for every preset) and updates all variant ISM components when it changed.
	 * Called once per frame from AdvanceSpawnAnimation (before its idle early-out), cheap no-op when unchanged.
	 */
	void RefreshPerfSettings();
	/** Assigns M_RockHighlight to EVERY material slot of the shell: the rock meshes have 1..3 slots (stone / moss / soil) and the shell copy must be uniform orange, not keep its moss/soil materials. */
	void ApplyHighlightMaterial();

	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> VariantComponents;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> HighlightComponent;

	/** VariantComponents[Variant] -> RockId per ISM instance index (mirrors ISM swap-remove). */
	TArray<TArray<int32>> IndexToRockId;
	/** RockId -> (Variant, instance index). */
	TMap<int32, TPair<int32, int32>> RockToInstance;
	int32 HighlightRockId = 0;

	/** Stage 5.5 spawn-in growth entry of one rock instance. */
	struct FGrowthInstance
	{
		int32 Variant = 0;
		int32 InstanceIndex = INDEX_NONE;
		int32 RockId = 0;
		FTransform FullTransform = FTransform::Identity;
		float StartClock = 0.0f;
		float Delay = 0.0f;
		float Duration = 0.45f;
		float StartScale = 0.22f;
		bool bFinished = false;
	};
	TArray<FGrowthInstance> Growing;
	float GrowthClock = 0.0f;
	FVector GrowthFocusCm = FVector::ZeroVector;
	bool bSpawnAnimEnabled = true;
	int32 SpawnAnimatedTotal = 0;
	double LastAnimMs = 0.0;
	void PatchGrowthOnRemove(int32 Variant, int32 RemovedIndex, int32 LastIndex);
	/** Stage 5.7 OPT-VEG cached render setting: 1 = loose rocks cast dynamic shadows, 0 = no shadows (default). */
	int32 AppliedRockShadows = 0;
	bool bPerfSettingsValid = false;
};
