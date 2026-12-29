#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoStickPileActor.generated.h"

class UInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;

/**
 * Stick pile left where a fully harvested Black Alder trunk was (Stage 4, Agent ALDER).
 *
 * Server-spawned and replicated. A small bundle of brown sticks drawn with one ISM component
 * (engine cube, BasicShapeMaterial MID, no collision). Picked up with [F] through
 * ExoInteraction (grants `stick` x StickCount via the tree subsystem); the server destroys the
 * actor on pickup. Looted state / persistence is owned by UExoTreeSubsystem (FExoTreeMod::bPileLooted).
 */
UCLASS()
class EXOWORLD_API AExoStickPileActor : public AActor
{
	GENERATED_BODY()

public:
	AExoStickPileActor();

	virtual void BeginPlay() override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Server: initializes identity + stick count and builds the visual. */
	void InitPile(uint64 InTreeId, int32 InStickCount);
	uint64 GetTreeId() const { return TreeId; }
	int32 GetStickCount() const { return StickCount; }
	bool IsLooted() const { return bLooted; }
	/** Server: marks the pile as looted and removes the actor (replicated destroy). */
	void LootAndDestroy();
	/** Stage 5.6: server: shrinks the pile after a single-stick pickup (rebuilds the visual; loots/destroys at 0). */
	void SetStickCountServer(int32 NewCount);

private:
	UFUNCTION()
	void OnRep_PileState();

	void BuildVisual();

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<UInstancedStaticMeshComponent> Sticks;

	UPROPERTY(ReplicatedUsing = OnRep_PileState)
	uint64 TreeId = 0;

	UPROPERTY(Replicated)
	int32 StickCount = 3;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> StickMaterial;

	bool bLooted = false;
};
