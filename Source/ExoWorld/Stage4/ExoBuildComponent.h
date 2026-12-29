// ExoWorld Stage 5 — per-player construction build mode (ghost preview, lattice snapping, placement & mallet requests).
// Attached to AExoPlayerController (PC->GetBuildSystem()). Local build state lives on the owning client; all mutations
// go through UExoConstructionSubsystem::SendRequest -> server-authoritative PlaceBlock / UpgradeBlock requests.
// Rewritten to the Stage 5 API (STAGE_5_ARCHITECTURE.md §6) by Agent GRID.
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Stage4/ExoStage4Types.h"
#include "Construction/ExoConstructionTypes.h"
#include "ExoBuildComponent.generated.h"

class AActor;
class UStaticMeshComponent;
class UStaticMesh;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class AExoPlayerController;

DECLARE_MULTICAST_DELEGATE(FOnExoBuildModeChanged);

/** Structure snap mode (H key cycles): AutoFace -> Face -> Edge -> Corner -> Center -> Free. */
UENUM(BlueprintType)
enum class EExoBuildSnap : uint8
{
	AutoFace = 0, // first free of Face(min-aligned) -> Center -> Edge -> Corner; primary face when all overlap
	Face = 1,     // flush against the aimed face, min-aligned to the aimed block
	Edge = 2,     // flush against the face, snapped to the nearest edge along the dominant tangential axis
	Corner = 3,   // flush against the face, snapped to the nearest corner of the aimed face
	Center = 4,   // preview centered on the aimed face
	Free = 5      // free projection of the aim point onto the structure lattice
};

UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoBuildComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	static constexpr float GridLargeCm = 100.0f;
	static constexpr float GridSmallCm = 25.0f;
	static constexpr float MaxPlaceDistanceCm = 700.0f;
	static constexpr float MalletReachCm = 320.0f;

	// Stage 5.4 (BUILDSNAP): build projection distance (Ctrl + mouse wheel in build mode).
	static constexpr float MinProjectionDistanceCm = 150.0f;
	static constexpr float MaxProjectionDistanceCm = 3000.0f;
	static constexpr float DefaultProjectionDistanceCm = 600.0f;
	static constexpr float ProjectionWheelStepCm = 50.0f;
	/** PreviewSnapKind value written when the preview is an air projection (not snapped to any structure face). */
	static constexpr int32 SnapKindAir = 20;

	UExoBuildComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	// ------------------------------------------------------------------ build mode
	/** Enters build mode with a block definition (ExoBlocks id). Client-local; keeps the ghost preview visible. */
	void EnterBuildMode(FName BlockId);
	void ExitBuildMode();
	bool IsInBuildMode() const { return bBuildMode; }
	FName GetSelectedBlockId() const { return SelectedBlockId; }

	// ------------------------------------------------------------------ alignment / grid / snap settings
	EExoBuildAlign GetAlignMode() const { return AlignMode; }
	void SetAlignMode(EExoBuildAlign NewMode);
	void CycleAlignMode(int32 Dir = 1);
	/**
	 * Grid kind of the current preview: target structure's grid when snapping to a structure, otherwise the grid
	 * selected for new structures (0 Big 1 m / 1 Small 0.25 m).
	 */
	int32 GetGridKind() const { return PreviewGridKind; }
	/** Grid kind used when creating a new structure (toggled by G). */
	int32 GetSelectedGridKind() const { return GridKind; }
	void SetGridKind(int32 NewGridKind);
	void ToggleGridKind();
	EExoBuildSnap GetSnapMode() const { return SnapMode; }
	void SetSnapMode(EExoBuildSnap NewMode);
	void CycleSnapMode(int32 Dir = 1);
	bool IsHorizontalSnapEnabled() const { return bHorizontalSnap; }
	void ToggleHorizontalSnap();

	// ------------------------------------------------------------------ preview rotation (applied in local axes)
	void RotateYaw(int32 Steps = 1);   // +90 deg * Steps around local up
	void RotatePitch(int32 Steps = 1); // +90 deg * Steps around local right
	void RotateRoll(int32 Steps = 1);  // +90 deg * Steps around local forward
	void NudgeYaw(float Degrees);      // fine yaw, e.g. +5
	void ResetPreviewRotation();

	// ------------------------------------------------------------------ preview state (HUD / UI)
	FVector GetPreviewLocationCm() const { return PreviewLocation; }
	FQuat GetPreviewRotation() const { return PreviewRotation; }
	float GetPreviewYawDeg() const;
	/** Legacy alias kept for existing callers. */
	float GetPreviewYawDegrees() const { return GetPreviewYawDeg(); }
	/** 0 = preview creates a new structure, otherwise the target structure id. */
	int32 GetTargetStructureId() const { return TargetStructureId; }
	FIntVector GetPreviewCell() const { return PreviewCell; }
	bool IsPreviewValid() const { return bPreviewValid; }
	FString GetPreviewInvalidReason() const { return InvalidReason; }
	/** Legacy compat: cell size in cm of the current preview grid. */
	float GetGridCm() const;

	// ------------------------------------------------------------------ projection distance / air projection (Stage 5.4)
	/** Current projection distance along the view ray in cm (clamped 150..3000, default 600). */
	float GetProjectionDistanceCm() const { return ProjectionDistanceCm; }
	/** Ctrl + mouse wheel: steps the projection distance (WheelDelta in notches, + = farther; 50 cm per notch) and refreshes the ghost. */
	void AdjustProjectionDistance(float WheelDelta);
	/** QA / console helper: sets the projection distance directly (clamped) and refreshes the ghost. */
	void SetProjectionDistanceCm(float NewDistanceCm);
	/** True when the current preview is an air projection (floating along the view ray at the projection distance, not on a surface/face). */
	bool IsAirProjectionActive() const { return bBuildMode && bHasPreview && bPreviewAir; }
	bool IsPreviewAirProjection() const { return bPreviewAir; }
	int32 GetPreviewSnapKind() const { return PreviewSnapKind; }
	/** Lattice face the current preview is attached to (0..2 local axis, sign ±1; -1 when not a structure-face snap). */
	int32 GetPreviewFaceAxis() const { return PreviewFaceAxis; }
	int32 GetPreviewFaceSign() const { return PreviewFaceSign; }

	// ------------------------------------------------------------------ actions
	/** Sends FExoConRequest{PlaceBlock} when the preview is valid; stays in build mode for repeated placement. */
	void ConfirmPlacement();
	/** Mallet hit: incomplete placed block under the crosshair within MalletReachCm (Progress < 100) and tool_mallet is the item actually in hand (selected hotbar stack) -> UpgradeBlock. */
	bool TryMalletHit(AExoPlayerController* PC);
	/**
	 * Mallet dismantle (Stage 5.2, RMB with the mallet in hand): ANY placed block under the crosshair within
	 * MalletReachCm (progress 0..100: frame, partial or complete) and tool_mallet is the item actually in hand ->
	 * FExoConRequest{RemoveBlock, A = StructureId, B = BlockIndex}. The server (RemoveBlockAuthoritative) removes the
	 * block, refunds invested materials and splits the structure. Returns true when a block was targeted and the
	 * request was sent; no client-side prediction.
	 */
	bool TryMalletDismantle(AExoPlayerController* PC);

	/** Fired whenever build mode state / preview / settings change (HUD listens). */
	FOnExoBuildModeChanged OnBuildStateChanged;

private:
	void RefreshPreview();
	void UpdateGhostTransform();
	void EnsureGhost();
	void DestroyGhost();
	void ApplyGhostMesh();
	void SetInvalidReasonIfEmpty(const FString& Reason);
	void BroadcastStateChanged();
	void ApplyRotationDelta(float Yaw, float Pitch, float Roll);
	AExoPlayerController* GetOwnerController() const;

	bool bBuildMode = false;
	/** True when build mode was entered by selecting a hotbar cell pinned to a block (leaving that cell exits build mode). */
	bool bBuildFromHotbar = false;
	/** Last hotbar cell seen in Tick (client-side edge detection for pinned-block activation). */
	int32 LastHotbarIndex = INDEX_NONE;
	FName SelectedBlockId;
	int32 GridKind = 0;         // grid selected for new structures
	int32 PreviewGridKind = 0;  // grid of the current preview (target structure grid when snapping)
	EExoBuildAlign AlignMode = EExoBuildAlign::Surface;
	EExoBuildSnap SnapMode = EExoBuildSnap::AutoFace;
	bool bHorizontalSnap = false;
	FQuat UserRot = FQuat::Identity; // user rotation applied on top of the structure basis (local axes)

	FVector PreviewLocation = FVector::ZeroVector;
	/** Stage 5.6 hotfix #2: world visual centre of the preview block (cell box centre for vehicles, centre-pivot rotation). */
	FVector PreviewCentreWorld = FVector::ZeroVector;
	FQuat PreviewRotation = FQuat::Identity;
	FIntVector PreviewCell = FIntVector::ZeroValue;
	int32 TargetStructureId = 0;
	int32 PreviewSnapKind = 0;
	/** Stage 5.4: lattice face the preview is attached to (structure-local axis 0..2 / sign ±1), -1 when not a face snap. */
	int32 PreviewFaceAxis = -1;
	int32 PreviewFaceSign = 0;
	/** Stage 5.4: true when the preview floats in the air at ProjectionDistanceCm along the view ray. */
	bool bPreviewAir = false;
	/** Stage 5.4: projection distance along the view ray in cm (Ctrl + mouse wheel, clamp 150..3000). */
	float ProjectionDistanceCm = DefaultProjectionDistanceCm;
	bool bPreviewValid = false;
	bool bHasPreview = false;
	FString InvalidReason;

	FName LoadedGhostBlockId;
	bool bGhostUsingFallback = false;
	/** Stage 5.6 hotfix: true while the ghost uses the block's own finished materials (Creative finished-block preview). */
	bool bGhostShowingComplete = false;

	/** Transient world actor hosting the ghost preview (spawned in the active world, never replicated). */
	UPROPERTY(Transient)
	TObjectPtr<AActor> GhostActor;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> GhostMesh;

	/** Stage 5.6 hotfix: second ghost component for wheel blocks - the tire/rim/hub mesh (MeshCompletePath) drawn at the wheel centre (neutral pose) under the suspension (GhostMesh = VehicleMountMeshPath). */
	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> GhostMesh2;

	/** Valid-preview material: MID of M_Con_FrameGhost (orange translucent) or BasicShapeMaterial fallback (orange Color). */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> GhostMID;

	/** Invalid-preview material: MID of BasicShapeMaterial tinted red (M_Con_FrameGhost has no colour parameter to override). */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> GhostInvalidMID;

	/** Material currently assigned to the ghost mesh (valid / invalid switch). */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> ActiveGhostMat;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> GhostStaticMesh;
};
