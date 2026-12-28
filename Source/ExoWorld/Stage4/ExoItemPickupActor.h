// ExoWorld Stage 4 — dropped item pickup actor (created by UExoInventoryComponent::DropSlot_Server,
// consumed by the [F] "Подобрать" interaction / pickup RPC). Replicated to all clients.
// Contract file — implemented by Agent CORE.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoItemPickupActor.generated.h"

class UStaticMeshComponent;
class UMaterialInstanceDynamic;

UCLASS()
class EXOWORLD_API AExoItemPickupActor : public AActor
{
	GENERATED_BODY()

public:
	AExoItemPickupActor();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	UPROPERTY(ReplicatedUsing = OnRep_Item)
	FName ItemId;

	UPROPERTY(ReplicatedUsing = OnRep_Item)
	int32 Count = 1;

	/** True once a player picked it up (server sets it; the actor is destroyed shortly after). */
	UPROPERTY(Replicated)
	bool bClaimed = false;

	/** Server: initialise contents + initial toss velocity (cm/s). */
	void InitPickupServer(FName InItemId, int32 InCount, const FVector& InVelocityCmS);
	/** Server: marks the pickup as claimed. */
	void ClaimServer();
	/** Server: shrinks the stack after a partial pickup (keeps the remainder on the ground). */
	void SetCountServer(int32 NewCount);
	FString GetDisplayName() const;

	UFUNCTION()
	void OnRep_Item();

private:
	void RefreshVisual();

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Item")
	TObjectPtr<UStaticMeshComponent> Mesh;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> MID;

	FVector Velocity = FVector::ZeroVector;
	float AgeSeconds = 0.0f;
	float RestTimeSeconds = 0.0f;
	float ClaimedAgeSeconds = 0.0f;
	bool bResting = false;
};
