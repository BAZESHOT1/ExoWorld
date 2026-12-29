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
};
