// ExoWorld Stage 4 — building blocks: replicated placed block actor with 3 build stages
// (0 = frame / каркас, 1 = partially built, 2 = complete). Server-authoritative; visuals rebuilt in OnRep_State.
// Contract file — implemented by Agent CORE.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Stage4/ExoStage4Types.h"
#include "ExoBuildBlockActor.generated.h"

class UStaticMeshComponent;
class UInstancedStaticMeshComponent;
class UBoxComponent;
class UMaterialInstanceDynamic;

UCLASS()
class EXOWORLD_API AExoBuildBlockActor : public AActor
{
	GENERATED_BODY()

public:
	AExoBuildBlockActor();

	virtual void BeginPlay() override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Block definition id (ExoBuilding::Find(BlockId)). */
	UPROPERTY(ReplicatedUsing = OnRep_State)
	FName BlockId;

	/** 0 = frame, 1 = partially built, 2 = complete. */
	UPROPERTY(ReplicatedUsing = OnRep_State)
	int32 Stage = 0;

	UPROPERTY(ReplicatedUsing = OnRep_State)
	float YawDegrees = 0.0f;

	UPROPERTY(ReplicatedUsing = OnRep_State)
	float SizeCm = 100.0f;

	/** Server only: initialises the replicated state and builds the visuals. */
	void InitBlockServer(FName InBlockId, float InYawDegrees, float InSizeCm, int32 InStage);
	/** Server only: advances the build stage (0→1→2). Returns false when already complete. */
	bool UpgradeStageServer();
	/** AABB in world space derived from the block centre and SizeCm. */
	FBox GetBlockBounds() const;
	/** World-space centre of the block. */
	FVector GetBlockCenter() const;

	UFUNCTION()
	void OnRep_State();

private:
	void RebuildVisuals();

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Build")
	TObjectPtr<USceneComponent> Root;

	/** Solid body shown as the block fills in (stage 1 partial / stage 2 complete). */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Build")
	TObjectPtr<UStaticMeshComponent> BodyMesh;

	/** Frame beams (12 edges of the cube) shown in stage 0 and behind the filling in stage 1. */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Build")
	TObjectPtr<UInstancedStaticMeshComponent> FrameBeams;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Build")
	TObjectPtr<UBoxComponent> CollisionBox;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> BodyMID;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> BeamMID;
};
