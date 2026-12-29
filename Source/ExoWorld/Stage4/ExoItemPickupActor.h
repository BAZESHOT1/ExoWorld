// ExoWorld Stage 4 — dropped item pickup actor (created by UExoInventoryComponent::DropSlot_Server / dig drops /
// consumed by the [F] "Подобрать" interaction / pickup RPC). Replicated to all clients.
// Stage 5.5 (Agent PICKUPS): realistic chunk meshes (/Game/Pickups/Meshes/SM_Chunk_<id>) for mined materials, the
// registry's WorldMeshPath for components, /Game/Characters/Items/SM_Item_* for the other items and a tinted cube
// only as the last-resort fallback; bottom-pivot-aware rest height; 1.0 s arming delay + 160 cm walk-over radius
// with a short magnetic fly-to-player before the claim.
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

	/** Server: vertical offset from the actor pivot down to the bottom of the visual mesh (cm) so the chunk rests on the ground. */
	float GetGroundOffsetCm() const { return GroundOffsetCm; }
	/** Server: resolved visual mesh path for an item id ("" when the cube fallback is used; bOutCubeFallback is set accordingly). */
	static FString ResolveVisualPath(FName InItemId, bool& bOutCubeFallback);
	/** True when the item has a dedicated rock-chunk mesh (/Game/Pickups/Meshes/SM_Chunk_<id>). */
	static bool HasChunkMesh(FName InItemId);

	UFUNCTION()
	void OnRep_Item();

private:
	void RefreshVisual();
	void RestoreToGround();

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Item")
	TObjectPtr<UStaticMeshComponent> Mesh;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> MID;

	FVector Velocity = FVector::ZeroVector;
	float AgeSeconds = 0.0f;
	float RestTimeSeconds = 0.0f;
	float ClaimedAgeSeconds = 0.0f;
	bool bResting = false;

	/** Stage 5.5 visual state (derived from the item mesh bounds + Count). */
	float GroundOffsetCm = 9.0f;
	float VisualScale = 0.17f;
	float VisualSeed = 0.0f;
	bool bCubeFallback = true;

	/** Stage 5.5 magnetic auto-pickup (server only, movement is replicated through the root component). */
	bool bMagnetActive = false;
	float MagnetTime = 0.0f;
	FVector MagnetStartLoc = FVector::ZeroVector;
	TWeakObjectPtr<AActor> MagnetPawn;
	TWeakObjectPtr<AActor> MagnetPC;
	float AutoPickupRetryTime = 0.0f;
};
