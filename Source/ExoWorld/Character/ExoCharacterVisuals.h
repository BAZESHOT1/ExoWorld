// ExoWorld Stage 5.1/5.2 (Agent CHAR) — character visuals:
//   * Stage 5.2: third-person remote body = Survival Character (Fab "Survival Character" by Arberry, user-supplied asset
//     under /Game/Survival_Character) with its own animation set, plus a procedural crouch (the asset has no crouch clip);
//   * Stage 5.2: first-person arm = the Survival Character's right arm/hand (USkeletalMeshComponent on the camera, all
//     non-arm bones collapsed through UExoFpArmComponent) holding the selected item/block/tool in the hand bone frame;
//   * first-person held-item viewmodel: build-mode block > pinned hotbar block > selected hotbar stack item > empty hand.
//
//  UExoRemoteBodyComponent : USkeletalMeshComponent
//      Plays the In-Place animations, wraps looping clips manually (the imported clips have loop=false) and, after the
//      engine evaluated the pose, lowers/leans the upper body and solves a two-bone IK for both legs (thigh/calf bones,
//      feet stay planted) in the component-space pose to produce a clearly crouched stance (alpha-blended).
//
//  UExoFpArmComponent : USkeletalMeshComponent
//      Reference-pose right arm (upperarm_r + descendants visible; every other bone's component-space transform is
//      scaled to ~0 so only the sleeve/glove/hand of the right arm render). Attached to the camera, owner-only.
//
//  UExoCharacterVisuals : UObject helper owned by AExoPlayerCharacter
//      UpdateRemoteBody(): visibility, body placement on the capsule bottom, clip selection from movement state,
//                          crouch alpha, QA third-person camera (Exo.Char.DebugThirdPerson / Exo.Char.ShowRemoteBody).
//      UpdateHeldVisual(): held mesh/material selection + per-category grip, arm swing/kick/bob envelope, attaches
//                          ToolMesh to the FP hand bone each frame (world = HandWorld * GripOffset).
//
//  QA-only console variables / commands (registered in ExoCharacterVisuals.cpp, harmless in normal play):
//      Exo.Char.ShowRemoteBody 1     show the remote body on the locally controlled pawn (standalone QA)
//      Exo.Char.DebugThirdPerson 1   move the local camera in front of the pawn, looking back at the body
//      Exo.Char.QAInfo               log held viewmodel + remote body state
//      Exo.Char.QAPinBlock <cell> <blockId>
//      -ExoCharQAFile=<file>         deferred QA script runner (see namespace ExoQA in the .cpp)
#pragma once

#include "CoreMinimal.h"
#include "Components/SkeletalMeshComponent.h"
#include "UObject/Object.h"
#include "ExoCharacterVisuals.generated.h"

class AExoPlayerCharacter;
class UAnimSequence;
class UCameraComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class USkeletalMesh;
class UStaticMesh;
class UStaticMeshComponent;

/** How the held mesh is posed in the hand and animated. */
enum class EExoHeldStyle : uint8
{
	None = 0,
	/** Grip-pivot tool (axe, mallet, pickaxe, drills): pivot at the grip, +Z along the barrel. */
	ToolGrip,
	/** Construction block: pivot at the footprint min corner, normalised by bounds and centred in the hand. */
	Block,
	/** Small resource / component item: centred on its bounds, normalised to a hand-held size. */
	SmallItem
};

// ============================================================================ remote body component (third person)

/**
 * Skeletal mesh component for the third-person Survival Character.
 * Looping is driven manually by the single-node wrapper in UExoCharacterVisuals; this subclass only adds the
 * procedural crouch: after the engine refreshed the pose it lowes/leans the upper body and bends both legs with a
 * two-bone IK so the feet stay exactly where the walk/idle clip planted them. The resulting component-space transforms
 * are what the renderer / GPU skin cache consumes in SendRenderDynamicData_Concurrent later in the same frame.
 */
UCLASS()
class EXOWORLD_API UExoRemoteBodyComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	UExoRemoteBodyComponent();

	/** 0 = standing, 1 = fully crouched (blended by UExoCharacterVisuals). */
	void SetCrouchAlpha(float InAlpha) { CrouchAlpha = FMath::Clamp(InAlpha, 0.0f, 1.0f); }
	float GetCrouchAlpha() const { return CrouchAlpha; }

	/** Distance (cm) the pelvis is lowered at CrouchAlpha = 1 (default 30 cm: 93 cm hip → 63 cm). */
	float CrouchDropCm = 30.0f;
	/** Forward lean of the upper body at CrouchAlpha = 1, degrees. */
	float CrouchLeanDeg = 17.0f;
	/** Pelvis offset along the character's back axis at CrouchAlpha = 1, cm (keeps balance over the feet). */
	float CrouchBackShiftCm = 7.0f;

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** Caches bone indices / leg sets / facing from the current skeletal mesh (call after SetSkeletalMesh). */
	void CacheCrouchBones();

	/** Applies the procedural crouch to the current pose (called from TickComponent after Super). */
	void ApplyCrouchPose();

private:
	float CrouchAlpha = 0.0f;
	bool bCrouchBonesCached = false;
	int32 PelvisIdx = INDEX_NONE;
	int32 ThighIdx[2] = { INDEX_NONE, INDEX_NONE };
	int32 CalfIdx[2] = { INDEX_NONE, INDEX_NONE };
	int32 FootIdx[2] = { INDEX_NONE, INDEX_NONE };
	/** Descendants of pelvis that are NOT part of either leg chain (torso, arms, head, backpack...). */
	TArray<int32> UpperBones;
	/** All descendants of thigh_l / thigh_r (handled by the IK; feet stay planted). */
	TArray<bool> bLegBone;
	/** Horizontal forward axis of the character in mesh component space (from foot toward toe in the reference pose). */
	FVector Forward2D = FVector(0.0, 1.0, 0.0);
};

// ============================================================================ first-person arm component

/**
 * Reference-pose right arm of the Survival Character used as the player's first-person hand.
 * Only upperarm_r and its descendants render: every other bone's component-space transform gets a near-zero scale
 * each frame (collapsed triangles), which is independent of the bone-visibility parent propagation rules.
 */
UCLASS()
class EXOWORLD_API UExoFpArmComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	UExoFpArmComponent();

	/** Computes the visible bone set (upperarm_r + descendants) and hides/collapses everything else. */
	void SetupArmMask();

	/** True when the arm mask was built (the skeletal mesh has the upperarm_r chain). */
	bool IsArmMaskReady() const { return bArmMaskReady; }

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

private:
	void ApplyArmMask();
	TArray<bool> bVisibleBone;
	bool bArmMaskReady = false;
};

// ============================================================================ character visuals helper

UCLASS()
class EXOWORLD_API UExoCharacterVisuals : public UObject
{
	GENERATED_BODY()

public:
	/** Binds to the owning pawn, loads the remote-body + FP-arm assets and primes the viewmodel. */
	void Initialize(AExoPlayerCharacter* InOwner);

	/** Per-frame first-person viewmodel update (called from AExoPlayerCharacter::UpdateToolVisual → Tick, local owner). */
	void UpdateHeldVisual(float DeltaSeconds);

	/** Re-evaluates mesh / material selection immediately (called from AExoPlayerCharacter::ApplyToolMeshForMode). */
	void RefreshHeldVisual();

	/** Per-frame third-person body + QA camera update (called from AExoPlayerCharacter::Tick for every pawn). */
	void UpdateRemoteBody(float DeltaSeconds);

	/** True when the skeletal remote body is currently rendered (visible to others, or forced by the QA cvar). */
	bool IsRemoteBodyVisible() const { return bRemoteBodyVisible; }

	/** True when the remote-body skeletal mesh + clips loaded (the QA script runner waits for this). */
	bool IsRemoteBodyReady() const { return bRemoteBodyInitialized && BodyMesh != nullptr; }

	/** True when the first-person Survival Character arm is active (else the old SM_Item_Hand fallback is used). */
	bool IsFpArmReady() const { return bFpArmReady; }

	/** Currently shown held item/block id (NAME_None for the empty hand). */
	FName GetHeldItemId() const { return HeldItemId; }
	/** Human-readable source label ("build_block", "pinned_block", "hotbar_item", "empty_hand", "none"). */
	const FString& GetHeldSourceLabel() const { return HeldSource; }
	/** Asset path of the held mesh currently applied (empty when nothing is shown). */
	const FString& GetHeldMeshPath() const { return HeldMeshPath; }
	/** Index of the remote-body clip currently playing (-1 when the body is not initialised). */
	int32 GetRemoteClipIndex() const { return CurrentClip; }
	/** True when the QA third-person camera is active this frame. */
	bool IsDebugThirdPersonCamera() const { return bDebugThirdPersonActive; }
	/** Build-preview yaw currently applied to the held block (0 unless a ghost block is shown). */
	float GetDebugGhostYaw() const { return AppliedGhostTint ? AppliedGhostYaw : 0.0f; }

	/** Extra diagnostic string appended to the Exo.Char.QAInfo log line (body + FP arm state). */
	FString BuildQaDiagString() const;

private:
	// ------------------------------------------------------------------ held viewmodel data
	struct FHeldDesc
	{
		FString Key;                 // identifies mesh + material variant; change => re-apply mesh/materials
		FString MeshPath;            // UStaticMesh object path ("/Game/....SM_X.SM_X")
		EExoHeldStyle Style = EExoHeldStyle::None;
		/** > 0: uniform scale normalising the mesh's largest bound dimension to this size (cm). */
		float TargetSizeCm = 0.0f;
		/** Used when TargetSizeCm <= 0 (grip-pivot tools): explicit uniform scale. */
		float FixedScale = 1.0f;
		/** Swing envelope strength (tools=1, blocks/items=0.3). */
		float SwingScale = 0.3f;
		bool bTool = false;          // grip-pivot tool: mining vibration / drill recoil applies
		bool bDrill = false;         // adds high-frequency drill recoil while mining
		bool bTintable = false;      // override the "CharTintable" slot with a MID carrying Tint
		bool bMatteTint = false;     // tintable slot rendered matte (ores / soil / sand) instead of metallic (ingots)
		FLinearColor Tint = FLinearColor::White;
		FLinearColor FallbackTint = FLinearColor::White;
		bool bAxeMaterials = false;  // darkened walnut / gunmetal MIDs for SM_Axe
		bool bGhostTint = false;     // subtle orange blueprint glow on every slot (build-mode block)
		float GhostYawDeg = 0.0f;    // build-preview yaw applied to the block
		FName ItemId = NAME_None;
		FString Source;              // "build_block" | "pinned_block" | "hotbar_item" | "empty_hand" | "none"
	};

	/** Per-style pose of the held mesh relative to the FP arm frame (origin = palm anchor, X = along forearm,
	 *  Y = arm side axis, Z = arm up axis), in cm / degrees. */
	struct FHeldGrip
	{
		FVector Pos = FVector::ZeroVector;
		FRotator Rot = FRotator::ZeroRotator;
		float ScaleMul = 1.0f;
	};

	void ResolveHeld();
	void RebuildHeld(const FHeldDesc& Desc);
	void ApplyGhostOverrides();
	UStaticMesh* LoadMeshCached(const FString& Path);
	UMaterialInstanceDynamic* GetTintMID(const FString& Key, const FLinearColor& Color, bool bMatte);
	void BuildItemDesc(FName ItemId, FHeldDesc& Out) const;
	void BuildBlockDesc(FName BlockId, bool bGhost, float GhostYawDeg, const FString& Source, FHeldDesc& Out) const;
	FHeldGrip GetHeldGrip(EExoHeldStyle Style, bool bAxe, bool bDrill) const;

	// ------------------------------------------------------------------ remote body / FP arm helpers
	void InitRemoteBody();
	void InitFpArm();
	void UpdateRemoteBodyAnimation(USkeletalMeshComponent* Body, float DeltaSeconds);
	void UpdateFpArmTransform(float DeltaSeconds, bool bViewmodelVisible);
	void UpdateQaCamera();

	/** Reference-pose helpers (component space, cm): bone transforms are cached once per skeletal mesh. */
	void CacheRefPose(USkeletalMesh* Mesh);
	FTransform GetRefCS(int32 BoneIdx) const;
	int32 FindBone(const TCHAR* Name) const;

	UPROPERTY(Transient)
	TObjectPtr<AExoPlayerCharacter> Owner;

	// ---- viewmodel runtime state
	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UStaticMesh>> MeshCache;

	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UMaterialInstanceDynamic>> TintMIDs;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> GhostMIDs;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> AxeHandleMID;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> AxeHeadMID;

	FString AppliedKey;
	FString HeldMeshPath;
	FString HeldSource;
	FName HeldItemId = NAME_None;
	EExoHeldStyle AppliedStyle = EExoHeldStyle::None;
	bool AppliedAxe = false;
	bool AppliedDrill = false;
	float AppliedFixedScale = 1.0f;
	float AppliedSwingScale = 0.3f;
	float AppliedTargetSizeCm = 0.0f;
	FVector AppliedBaseScale = FVector::OneVector;
	FVector AppliedBoundsOffset = FVector::ZeroVector;
	float AppliedGhostYaw = 0.0f;
	bool AppliedGhostTint = false;
	bool AppliedMatteTint = false;
	bool bHeldShowRequested = false;

	// ---- remote body runtime state
	UPROPERTY(Transient)
	TObjectPtr<USkeletalMesh> BodyMesh;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UAnimSequence>> BodyAnims;

	int32 CurrentClip = -1;
	float CurrentRate = 1.0f;
	bool bCurrentLoop = true;
	float GaitPhase01 = 0.0f;
	float LandTimer = 0.0f;
	bool bWasAirborne = false;
	bool bRemoteBodyInitialized = false;
	bool bRemoteBodyVisible = false;
	bool bDebugThirdPersonActive = false;
	float CrouchAlpha = 0.0f;
	float CurrentClipLength = 1.0f;

	// ---- reference pose cache (component space, cm)
	TArray<FTransform> RefPoseCS;
	TMap<FName, int32> BoneIndexByName;
	FTransform RefHandCS;
	FVector RefForearmDir = FVector(1.0, 0.0, 0.0);
	FVector RefFingerDir = FVector(1.0, 0.0, 0.0);
	FVector RefFacing = FVector(0.0, 1.0, 0.0);
	bool bRefPoseCached = false;

	// ---- first-person arm state
	bool bFpArmReady = false;
	FVector ArmRestLocation = FVector(40.0, 16.0, -16.0);
	FRotator ArmRestRotation = FRotator::ZeroRotator;
	/** Hand bone transform in FP-arm component space (ref pose) + arm frame (X along forearm toward the hand, Z up). */
	FTransform FpHandCS = FTransform::Identity;
	/** Maps arm-frame axes into hand-bone local axes: local = HandCS^-1 * ArmFrame. */
	FTransform FpArmFrameInHand = FTransform::Identity;
	/** Palm anchor (hand + fingers + palm offset) in FP-arm component space and in hand-bone local space. */
	FVector FpPalmAnchorCS = FVector::ZeroVector;
	FVector FpPalmAnchorHand = FVector::ZeroVector;
	/** Current FP arm relative transform (base pose + swing/kick/bob), applied to the component every frame. */
	FVector FpArmCurrentLoc = FVector::ZeroVector;
	FRotator FpArmCurrentRot = FRotator::ZeroRotator;
};
