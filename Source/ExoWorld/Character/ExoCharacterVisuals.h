// ExoWorld Stage 5.1/5.2/5.3 (Agent CHAR) — character visuals:
//   * Stage 5.2: third-person remote body = Survival Character (Fab "Survival Character" by Arberry, user-supplied asset
//     under /Game/Survival_Character) with its own animation set, plus a procedural crouch (the asset has no crouch clip);
//   * Stage 5.3: first-person arm = the Survival Character's right arm/hand (USkeletalMeshComponent on the camera) with
//     PROCEDURAL FINGER POSING (closed hammer grip around tool handles, open palm presenting blocks/blueprints, cupped
//     fingers around small items, relaxed empty hand) and hand-crafted keyframe swing tracks for axe / mallet / pickaxe;
//   * first-person held-item viewmodel: build-mode block > pinned hotbar block > selected hotbar stack item > empty hand.
//
//  UExoRemoteBodyComponent : USkeletalMeshComponent
//      Plays the In-Place animations, wraps looping clips manually (the imported clips have loop=false) and, after the
//      engine evaluated the pose, lowers/leans the upper body and solves a two-bone IK for both legs (thigh/calf bones,
//      feet stay planted) in the component-space pose to produce a clearly crouched stance (alpha-blended).
//
//  UExoFpArmComponent : USkeletalMeshComponent
//      Reference-pose right arm attached to the camera, owner-only. Every frame it rebuilds the pose deterministically
//      in the component-space read buffer: upperarm_r subtree from the cached reference pose, all other bones collapsed
//      (scale 0.0001 → nothing drawn), then the wrist rotation (arm-frame euler, e.g. supination for the open palm) and
//      per-phalanx finger curls / thumb opposition are applied as rigid subtree rotations about the joints.
//      It also exposes the PALM FRAME (origin = palm anchor, X = wrist→knuckles, Z = palm normal, Y = Z×X) so the held
//      mesh is attached to the palm/fist instead of the old hand-bone gizmo.
//
//  UExoCharacterVisuals : UObject helper owned by AExoPlayerCharacter
//      UpdateRemoteBody(): visibility, body placement on the capsule bottom, clip selection from movement state,
//                          crouch alpha, QA third-person camera (Exo.Char.DebugThirdPerson / Exo.Char.ShowRemoteBody).
//      UpdateHeldVisual(): held mesh/material selection, hand pose per held category (grip/palm/small/empty), keyframe
//                          swing tracks (axe chop, mallet tap, pickaxe mining strike, drill pulses) + bob/sway, and
//                          world attachment ToolMesh = PalmWorld · GripInPalm (hand and item move as one).
//
//  QA-only console variables / commands (registered in ExoCharacterVisuals.cpp, harmless in normal play):
//      Exo.Char.ShowRemoteBody 1     show the remote body on the locally controlled pawn (standalone QA)
//      Exo.Char.DebugThirdPerson 1   move the local camera in front of the pawn, looking back at the body
//      Exo.Char.NoFpArm 1            disable the Survival Character FP arm (old static-mesh hand fallback)
//      Exo.Char.QAInfo               log held viewmodel + hand pose + remote body state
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
	/** Construction block: pivot at the footprint min corner, normalised by bounds and presented on the open palm. */
	Block,
	/** Small resource / component item: centred on its bounds, held in the curled fingers/palm. */
	SmallItem
};

/** Procedural finger / wrist pose for the first-person arm (set by UExoCharacterVisuals, applied by UExoFpArmComponent). */
struct FExoFpHandPose
{
	/** Wrist rotation in the arm frame (X = along forearm toward the hand, Z = arm up, Y = Z×X): Roll = supination. */
	FRotator HandRot = FRotator::ZeroRotator;
	/** Additional wrist rotation (arm-frame axes) composed on top of HandRot — used by the swing tracks' wrist snap. */
	FQuat ExtraWristRot = FQuat::Identity;
	/** Finger curl in degrees for the first phalanx: [0]=thumb, [1]=index, [2]=middle, [3]=ring, [4]=pinky. */
	float Curl[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	/** Thumb opposition (rotation of the whole thumb chain about the palm normal, degrees) to bring it across a handle. */
	float ThumbOppose = 0.0f;
};

// ============================================================================ remote body component (third person)

/**
 * Skeletal mesh component for the third-person Survival Character.
 * Looping is driven manually by the single-node wrapper in UExoCharacterVisuals; this subclass only adds the
 * procedural crouch: after the engine refreshed the pose it lowers/leans the upper body and bends both legs with a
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
 * Reference-pose right arm of the Survival Character used as the player's first-person hand, with procedural finger
 * posing. Only upperarm_r and its descendants render: every other bone's component-space transform gets a near-zero
 * scale every frame. The arm chain is rewritten from the cached reference pose every frame, then a wrist rotation and
 * per-phalanx finger curls are applied on top, so the pose never accumulates and is independent of animation timing.
 */
UCLASS()
class EXOWORLD_API UExoFpArmComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	UExoFpArmComponent();

	/** Computes the visible bone set (upperarm_r + descendants), finger chains, palm frame from the reference pose. */
	void SetupArmMask();

	/** True when the arm mask was built (the skeletal mesh has the upperarm_r chain). */
	bool IsArmMaskReady() const { return bArmMaskReady; }

	/** Sets the finger / wrist pose applied from the next TickComponent on. */
	void SetFingerPose(const FExoFpHandPose& Pose) { DesiredPose = Pose; }
	const FExoFpHandPose& GetFingerPose() const { return DesiredPose; }

	/** Palm frame in FP-arm component space for the current hand pose (wrist rotation applied about the wrist joint):
	 *  origin = palm anchor, X = wrist→knuckles, Z = palm normal (out of the palm), Y = Z×X. */
	FTransform GetPalmFrameCS() const;

	/** Reference-pose palm frame (no wrist rotation) in component space. */
	const FTransform& GetPalmFrameRefCS() const { return PalmFrameRefCS; }
	/** Hand bone (wrist) reference transform in component space. */
	const FTransform& GetHandRefCS() const { return HandRefCS; }
	/** Degrees of Roll about the arm X axis that turns the reference palm normal to arm-frame +Z (palm up). */
	float GetSupinateRollDeg() const { return SupinateRollDeg; }
	/** Arm-frame axes of the reference palm frame (X = finger dir, Y, Z = palm normal), for logs / tuning. */
	const FVector& GetPalmNormalArm() const { return PalmNormalArm; }
	/** Reference transform (component space) of any bone index cached at SetupArmMask. */
	FTransform GetRefCS(int32 BoneIdx) const;

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

private:
	void ApplyArmPose();
	static FTransform RotateAbout(const FVector& Pivot, const FQuat& Q, const FTransform& X);

	TArray<bool> bVisibleBone;
	bool bArmMaskReady = false;
	TArray<int32> ArmChainBones;
	TArray<int32> HandSubtree;   // hand_r + all its descendants (fingers, metacarpals)
	TArray<FTransform> RefCS;
	FExoFpHandPose DesiredPose;

	// palm frame data (reference pose, component space)
	int32 HandIdx = INDEX_NONE;
	FTransform HandRefCS = FTransform::Identity;
	FTransform PalmFrameRefCS = FTransform::Identity;
	FQuat ArmFrameQuat = FQuat::Identity;   // maps arm-frame vectors → component space
	FVector PalmNormalRef = FVector(0.0, 0.0, 1.0);
	FVector PalmNormalArm = FVector(0.0, 0.0, 1.0);
	float SupinateRollDeg = 0.0f;

	// finger chains: 0=thumb, 1=index, 2=middle, 3=ring, 4=pinky
	TArray<int32> FingerBones[5];
	TArray<float> FingerWeights[5];
	TArray<FVector> FingerCurlAxes[5];   // component-space curl axis per phalanx (reference pose)
	int32 ThumbBaseIdx = INDEX_NONE;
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
	/** Name of the hand pose category currently applied ("grip", "palm", "small", "empty"). */
	const TCHAR* GetHandPoseLabel() const { return HandPoseLabel; }
	/** Name of the swing track currently driving the arm ("rest", "axe_chop", "mallet_tap", "pick_charge", "pick_strike", "drill"). */
	const TCHAR* GetSwingLabel() const { return SwingLabel; }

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
		float SwingScale = 0.3f;
		bool bTool = false;
		bool bDrill = false;
		bool bTintable = false;
		bool bMatteTint = false;
		FLinearColor Tint = FLinearColor::White;
		FLinearColor FallbackTint = FLinearColor::White;
		bool bAxeMaterials = false;
		bool bGhostTint = false;
		float GhostYawDeg = 0.0f;
		FName ItemId = NAME_None;
		FString Source;              // "build_block" | "pinned_block" | "hotbar_item" | "empty_hand" | "none"
	};

	/** Keyframe of a procedural swing track (times normalised 0..1 over the track duration). */
	struct FSwingKey
	{
		float T = 0.0f;
		/** Camera-space arm component offset (cm) added to the rest pose. */
		FVector ArmPos = FVector::ZeroVector;
		/** Camera-space arm component rotation offset (deg) added to the rest pose. */
		FRotator ArmRot = FRotator::ZeroRotator;
		/** Extra wrist rotation in the arm frame (deg), added to the hand pose. */
		FRotator WristRot = FRotator::ZeroRotator;
		/** Extra finger curl (deg) — grip tightens through the strike. */
		float CurlAdd = 0.0f;
	};

	struct FSwingSample
	{
		FVector ArmPos = FVector::ZeroVector;
		FRotator ArmRot = FRotator::ZeroRotator;
		FRotator WristRot = FRotator::ZeroRotator;
		float CurlAdd = 0.0f;
	};

	/** Hand pose + item placement in the palm frame for the current held state. */
	struct FHeldHandSpec
	{
		FExoFpHandPose Hand;
		/** Item transform in the palm frame: origin = where the item's visual centre (or grip pivot) sits in the palm
		 *  frame, rotation = item orientation relative to palm axes (X = wrist→knuckles, Z = palm normal). */
		FTransform GripInPalm = FTransform::Identity;
	};

	void ResolveHeld();
	void RebuildHeld(const FHeldDesc& Desc);
	void ApplyGhostOverrides();
	UStaticMesh* LoadMeshCached(const FString& Path);
	UMaterialInstanceDynamic* GetTintMID(const FString& Key, const FLinearColor& Color, bool bMatte);
	void BuildItemDesc(FName ItemId, FHeldDesc& Out) const;
	void BuildBlockDesc(FName BlockId, bool bGhost, float GhostYawDeg, const FString& Source, FHeldDesc& Out) const;
	/** Base hand pose + palm-frame grip for a held category (before swing tracks / sways). */
	FHeldHandSpec GetHeldHandSpec(EExoHeldStyle Style, bool bAxe, bool bDrill, bool bGhostBlock, float GhostYawDeg) const;
	/** Picks the active swing track from the owner's state and returns the sampled offset (smoothed by caller). */
	FSwingSample SampleActiveSwing(float DeltaSeconds, const TCHAR*& OutLabel, float& OutPickCharge);

	// ------------------------------------------------------------------ remote body / FP arm helpers
	void InitRemoteBody();
	void InitFpArm();
	void UpdateRemoteBodyAnimation(USkeletalMeshComponent* Body, float DeltaSeconds);
	void UpdateQaCamera();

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
	FVector AppliedHalfExtent = FVector::ZeroVector; // mesh bounds half extent × applied scale (cm)
	float AppliedGhostYaw = 0.0f;
	bool AppliedGhostTint = false;
	bool AppliedMatteTint = false;
	bool bHeldShowRequested = false;

	// ---- swing / hand-pose runtime state (smoothed so interrupted swings never snap)
	FVector SmoothArmPos = FVector::ZeroVector;
	FRotator SmoothArmRot = FRotator::ZeroRotator;
	FRotator SmoothWristRot = FRotator::ZeroRotator;
	float SmoothCurlAdd = 0.0f;
	float SmoothPickCharge = 0.0f;   // 0 = rest arm, 1 = pickaxe raised/charging
	float PickStrikeTimer = -1.0f;   // >= 0 while the pickaxe down-strike track plays (0..PickStrikeDuration)
	float PickStrikeDuration = 0.42f;
	bool bPickArmed = false;
	float DrillPulse = 0.0f;
	const TCHAR* HandPoseLabel = TEXT("none");
	const TCHAR* SwingLabel = TEXT("rest");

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
	FVector ArmRestLocation = FVector(50.0, 20.0, -18.0);
	FRotator ArmRestRotation = FRotator::ZeroRotator;
	/** Wrist joint (hand_r) reference transform in FP-arm component space. */
	FTransform FpHandCS = FTransform::Identity;
	/** Reference palm frame in FP-arm component space (origin = palm anchor). */
	FTransform FpPalmFrameRef = FTransform::Identity;
	/** Roll (deg) about the arm X axis that turns the reference palm normal to arm-frame up (for the open palm pose). */
	float FpSupinateRoll = 0.0f;
	/** Arm frame → camera space quaternion of the FP arm rest pose (for camera-space wrist targets). */
	FQuat FpArmToCam = FQuat::Identity;
	/** Reference palm frame axes expressed in the arm frame (X = finger dir, Y = across palm, Z = palm normal). */
	FVector FpPalmXArm = FVector(1.0, 0.0, 0.0);
	FVector FpPalmYArm = FVector(0.0, 1.0, 0.0);
	FVector FpPalmZArm = FVector(0.0, 0.0, 1.0);
	/** Current FP arm relative transform (base pose + swing/envelope), applied to the component every frame. */
	FVector FpArmCurrentLoc = FVector::ZeroVector;
	FRotator FpArmCurrentRot = FRotator::ZeroRotator;
	/** Camera-space shoulder joint (upperarm_r) of the rest pose: the arm swings rotate about this pivot. */
	FVector FpShoulderCam = FVector::ZeroVector;
};
