// ExoWorld Stage 4 — per-player building mode (ghost preview, grid snapping, placement requests, upgrades).
// Attached to AExoPlayerController. Local build mode state lives on the owning client; placements/upgrades
// are validated and applied on the server (replicated AExoBuildBlockActor + UExoBuildingSubsystem).
// Contract file — implemented by Agent CORE.
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Engine/NetSerialization.h"
#include "Stage4/ExoStage4Types.h"
#include "ExoBuildComponent.generated.h"

class AExoBuildBlockActor;
class UStaticMeshComponent;
class UMaterialInstanceDynamic;
class AExoPlayerController;

DECLARE_MULTICAST_DELEGATE(FOnExoBuildModeChanged);

UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoBuildComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	static constexpr float GridLargeCm = 100.0f;
	static constexpr float GridSmallCm = 25.0f;
	static constexpr float MaxPlaceDistanceCm = 700.0f;

	UExoBuildComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	// ------------------------------------------------------------------ local build mode state (owning client)
	bool IsInBuildMode() const { return bBuildMode; }
	FName GetSelectedBlockId() const { return SelectedBlockId; }
	float GetGridCm() const { return GridCm; }
	bool IsHorizontalSnapEnabled() const { return bHorizontalSnap; }
	float GetPreviewYawDegrees() const { return PreviewYawDeg; }
	FVector GetPreviewLocationCm() const { return PreviewLocation; }
	bool IsPreviewValid() const { return bPreviewValid; }
	/** Last reason the preview is invalid (for the HUD build panel): "Недостаточно ресурсов", "Занято", "Далеко". */
	FString GetPreviewInvalidReason() const { return InvalidReason; }

	/** Enters build mode with a block definition (inventory closes; ghost preview appears). Client-local. */
	void EnterBuildMode(FName BlockId);
	void ExitBuildMode();
	void ToggleGridSize();
	void SetGridSize(float InGridCm);
	void ToggleHorizontalSnap();
	void RotateBlock(int32 Steps = 1);
	/** Places the ghost block via Server_RequestPlaceBlock when the local preview is valid. */
	void ConfirmPlacement();
	/** Requests a hammer/mallet upgrade of a placed block (stage 0→1→2). */
	void RequestUpgradeBlock(AExoBuildBlockActor* Block);

	UFUNCTION(Server, Reliable)
	void Server_RequestPlaceBlock(FName BlockId, FVector_NetQuantize Location, float YawDeg, float InGridCm);

	UFUNCTION(Server, Reliable)
	void Server_RequestUpgradeBlock(AExoBuildBlockActor* Block);

	/** Fired whenever build mode state / preview / grid / yaw changes (HUD listens). */
	FOnExoBuildModeChanged OnBuildStateChanged;

private:
	void UpdateGhostTransform();
	void RefreshPreview();
	void DestroyGhost();
	void EnsureGhost();
	void BroadcastStateChanged();
	void ServerPlaceBlockInternal(FName BlockId, const FVector& Location, float YawDeg);
	void ServerUpgradeBlockInternal(AExoBuildBlockActor* Block);
	AExoPlayerController* GetOwnerController() const;

	bool bBuildMode = false;
	FName SelectedBlockId;
	float GridCm = GridLargeCm;
	bool bHorizontalSnap = true;
	float PreviewYawDeg = 0.0f;
	FVector PreviewLocation = FVector::ZeroVector;
	bool bPreviewValid = false;
	FString InvalidReason;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> GhostMesh;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> GhostMID;
};
