#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "Engine/HitResult.h"
#include "Core/ExoTypes.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "ExoPlayerCharacter.generated.h"

class UCameraComponent;
class USpotLightComponent;
class UStaticMesh;
class UStaticMeshComponent;
class USkeletalMeshComponent;
class UMaterialInstanceDynamic;
class UExoCharacterVisuals;
class UExoVegetationEffectsComponent;
class AExoPlayerController;
class UExoChunkSubsystem;
class AExoWorldManager;
class UCharacterMovementComponent;
class UExoCharacterMovementComponent;

/** Stage 3 water locomotion state of the player (see WATER_PHYSICS.md). */
UENUM(BlueprintType)
enum class EExoPlayerWaterState : uint8
{
	/** No water at the feet: land controls, speeds and jumping are unchanged. */
	Dry = 0,
	/** Feet in water but still standing/walking (shallow to ~1 m): slowdown, reduced friction, current push, no deep jump. */
	Wading = 1,
	/** Deep water: 3D swimming on camera-forward, Space rises, Ctrl/C dives, buoyancy holds the capsule at the surface line. */
	Swimming = 2
};

/**
 * Stage 5.2: what the item in hand lets the player do. Derived every Tick from the selected hotbar stack
 * (the item actually in hand), so selecting a tool with 1-8 / wheel immediately switches the action.
 */
UENUM(BlueprintType)
enum class EExoHeldMode : uint8
{
	/** tool_axe in hand: chop trees/shrubs (34 dmg) + dig loose Soil/Sand (pickaxe dig op at x0.60 speed). */
	Axe = 0,
	/** tool_pickaxe / drill in hand: dig every mineable material with that tool's own spec (radius / power / cooldown). */
	Mining = 1,
	/** tool_mallet in hand: LMB = mallet hits on incomplete placed blocks only (no chop, no digging). */
	Mallet = 2,
	/** Any other item / empty / pinned-block hotbar cell: hand chop (10 dmg) + hand dig loose Soil/Sand (x0.55). */
	Hands = 3
};

/**
 * First-person ExoWorld player character.
 *
 *  - Capsule 36 / 90 cm, CharacterMovement (UExoCharacterMovementComponent, Stage 5.5) tuned for real-feel
 *    exploration: walk 560, sprint 880, crouch 260 cm/s, jump 430 cm/s (~94 cm apex, 9.81 m/s^2 gravity),
 *    52 degree slopes, 52 cm steps; coyote time 0.14 s, jump buffer 0.14 s, variable jump height (Space release
 *    cuts the rise to 50 %); automatic ledge mantle / vault (<= 125 cm grounded, <= 118 cm above the feet while
 *    jumping -> 2 m stacks and 4 m cliffs are climbable; ~0.30-0.44 s procedural arc, no double jump).
 *  - Camera on the capsule (relative Z 68 standing / 46 crouched, FOV 92) driven by the pawn control
 *    rotation (pitch clamped to +/-85 degrees); headlamp spot light on the camera (F toggles, on by
 *    default); owner-only tool cylinder in the lower right.
 *  - World readiness gate: while the local chunk area is not ready (or the client world is still syncing)
 *    the character is frozen in MOVE_None with no gravity and the HUD shows "Generating world...".
 *  - Out-of-world recovery below Z = -9000 cm (teleport on the authority, Server_Respawn RPC from clients).
 *  - Mining: a camera line trace finds the chunk surface; the target material is sampled just inside the
 *    surface; holding LMB charges MiningProgress = time / ComputeMiningTimeSeconds(material, tool). A full
 *    charge sends FExoMiningTools::MakeDigOp through AExoPlayerController::RequestDig (authoritative on the
 *    host, Server_RequestDig on clients), then waits for the tool cooldown. Aiming/target state is refreshed
 *    every frame so the HUD can show the material, hardness and progress.
 *
 * The character never edits chunks or talks to the world manager directly; all world mutations go through
 * AExoPlayerController so the same code path works in standalone, listen server and dedicated server +
 * remote clients. Movement and crouch replicate through the standard ACharacter channels.
 */
UCLASS()
class EXOWORLD_API AExoPlayerCharacter : public ACharacter
{
	GENERATED_BODY()

	/** Stage 5.1 character visuals helper (held-item viewmodel + remote-body animation) reads tool/movement state. */
	friend class UExoCharacterVisuals;
	/** Stage 5.5 movement component (jump assist) reads the input gates. */
	friend class UExoCharacterMovementComponent;

public:
	/** Stage 5.5: swaps the default CharacterMovement subobject for UExoCharacterMovementComponent (jump assist). */
	AExoPlayerCharacter(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;
	virtual void OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	virtual void OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	/** Stage 5.5: hard landing callback (landing camera dip; the momentum itself is kept by CharacterMovement). */
	virtual void Landed(const FHitResult& Hit) override;
	/** Stage 5.5 coyote time: allows a first jump while falling inside the short window after walking off a ledge. */
	virtual bool CanJumpWhileFalling() const override;

	// ==================================================================== Input handlers
	void MoveForward(float Value);
	void MoveRight(float Value);
	void TurnInput(float Value);
	void LookUpInput(float Value);
	void JumpPressed();
	void JumpReleased();
	void SprintPressed();
	void SprintReleased();
	void CrouchPressed();
	void CrouchReleased();
	void CrouchTogglePressed();
	void MinePressed();
	void MineReleased();
	void CycleToolPressed();
	void ToggleHeadlampPressed();
	/** R key: toggles between axe and the best owned pickaxe/drill via the hotbar selection. */
	void ToggleAxeMode();

	// ==================================================================== Axe mode (Stage 2)
	/** Legacy debug switch: false = force MINING with the best owned pickaxe/drill (QA override, ignores the hotbar); true = drop the override and put the axe in hand when owned. */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Axe")
	void SetAxeMode(bool bEnabled);

	/** True in AXE and HANDS modes (tree/shrub chop + loose digging path); false in MINING and MALLET. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	bool IsAxeMode() const { return bAxeMode; }

	/** Stage 5.2: true when the mallet is the item in hand (MALLET mode: LMB = block building hits only). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	bool IsMalletMode() const { return HeldMode == EExoHeldMode::Mallet; }

	/** Stage 5.2: action currently derived from the selected hotbar item. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	EExoHeldMode GetHeldMode() const { return HeldMode; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	bool IsAxeSwinging() const { return bAxeSwinging; }

	/** 0..1 progress through the current swing (0 when idle). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	float GetAxeSwingProgress() const { return bAxeSwinging ? FMath::Clamp(AxeSwingTimer / FMath::Max(AxeSwingDuration, 0.01f), 0.0f, 1.0f) : 0.0f; }

	/** 1 right after a swing completes -> 0 when the next swing is allowed. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	float GetAxeCooldownProgress() const { return FMath::Clamp(AxeCooldownRemaining / FMath::Max(AxeCooldownSeconds, 0.01f), 0.0f, 1.0f); }

	/** Latest axe target from the per-frame aim trace (HUD crosshair / info panel). */
	const FExoAxeTarget& GetAxeTarget() const { return AxeTarget; }

	/** "AXE", "MINER", "MALLET" or "HANDS" (HUD mode label). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	FString GetAxeModeName() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	float GetAxeReachCm() const { return AxeReachCm; }

	/** Effective chop damage per hit: 34 with the axe in hand, 10 with bare hands, 8 with any other held tool (mallet / pickaxe / drill). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	float GetAxeDamage() const { return GetEffectiveAxeDamage(); }

	/** True when the owning player's inventory holds at least one of ItemId. */
	bool PlayerOwnsItem(FName ItemId) const;

	// ==================================================================== Owned tools / held item (Stage 5.1 / 5.2)
	/** True only in HANDS mode (the selected hotbar cell holds no tool): hand chop (10) + hand dig of loose Soil/Sand. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	bool IsHandMode() const { return bHandMode; }

	/** Localized name of the tool in hand ("Топор", "Кирка", "Пульсовый бур", "Киянка", ...) or «Руки» / "Hands". */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	FString GetHeldToolName() const;

	/** True when the inventory holds the axe (tool_axe). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	bool OwnsAxe() const;

	/** True when the inventory holds the mallet (tool_mallet). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	bool OwnsMallet() const;

	/** True when the inventory holds a pickaxe or any drill. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	bool OwnsAnyMiningTool() const { return GetBestOwnedMiningToolIndex() != INDEX_NONE; }

	/** Fastest owned mining tool spec index (drills 0..3 or pickaxe 4, highest Power wins); INDEX_NONE when none is owned. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Tool")
	int32 GetBestOwnedMiningToolIndex() const;

	/** Pure Stage 5.2 helper: held mode + mining spec index for the item in hand (selected hotbar stack item id). */
	static EExoHeldMode ResolveHeldModeForItem(FName ItemId, int32& OutMiningToolIndex);

	/** Pure Stage 5.2 helper: mode label for a held mode ("AXE" / "MINER" / "MALLET" / "HANDS"). */
	static const TCHAR* HeldModeLabel(EExoHeldMode Mode);

	/**
	 * Pure Stage 5.2 helper: next tool item id in the Q cycle over OWNED tool kinds in the order
	 * Axe -> best owned mining tool (pickaxe/drill with highest spec Power) -> Mallet -> Axe.
	 * Returns NAME_None when no tool is owned. Unknown current item (hands / non-tool) starts at the first owned kind.
	 */
	static FName GetNextOwnedToolItemForCycle(FName CurrentItemId, bool bOwnsAxe, int32 BestOwnedMiningToolIndex, bool bOwnsMallet);

	// ==================================================================== Tool / lamp control
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Mining")
	void SetToolIndex(int32 NewIndex);

	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Mining")
	void CycleTool();

	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Player")
	void SetHeadlampEnabled(bool bEnabled);

	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Player")
	void ToggleHeadlamp();

	// ==================================================================== HUD getters
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	int32 GetToolIndex() const { return ToolIndex; }

	/** Mining charge of the current target, 0..1. Reports 0 while axe mode is active. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	float GetMiningProgress() const { return bAxeMode ? 0.0f : FMath::Clamp(MiningProgress, 0.0f, 1.0f); }

	/** True while LMB is held on a mineable target or a charge is still decaying. Always false in axe mode. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	bool IsMining() const { return !bAxeMode && ((bMiningHeld && bTargetMineable) || MiningProgress > 0.001f); }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	bool IsMiningHeld() const { return !bAxeMode && bMiningHeld; }

	/** True when the next dig would fire as soon as LMB is held / the cooldown allows. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	bool IsMiningReady() const { return !bAxeMode && bHasMiningTarget && bTargetMineable && MiningProgress >= 1.0f && MiningCooldownRemaining <= 0.0f; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	bool HasMiningTarget() const { return !bAxeMode && bHasMiningTarget; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	bool IsTargetMineable() const { return !bAxeMode && bHasMiningTarget && bTargetMineable; }

	/** World-space impact point of the current mining target. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	FVector GetMiningTargetLocation() const { return bAxeMode ? FVector::ZeroVector : MiningTargetPoint; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	FVector GetMiningTargetNormal() const { return bAxeMode ? FVector::ZeroVector : MiningTargetNormal; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	EExoMaterial GetMiningTargetMaterial() const { return bHasMiningTarget ? MiningTargetMaterial : EExoMaterial::Air; }

	/** Seconds of continuous mining required for a full charge at the current target and tool (0 when idle). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	float GetMiningTimeNeeded() const { return MiningTimeNeeded; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Mining")
	float GetMiningCooldownRemaining() const { return MiningCooldownRemaining; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsHeadlampOn() const { return bHeadlampOn; }

	/** True while movement input is ignored / CharacterMovement is in MOVE_None because the world is not ready. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsMovementFrozen() const { return bMovementFrozen; }

	/** True while the local pawn is waiting for chunks / client world sync before it can move. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsWorldWaiting() const { return bWorldWaiting; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsSprinting() const { return bSprintHeld && !bIsCrouched; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsCrouchToggled() const { return bCrouchToggled; }

	/** Stage 5.5: true while the procedural ledge mantle / vault is playing (MOVE_None, normal falling locked). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Movement")
	bool IsMantling() const { return bMantling; }

	/** Stage 5.5: 0..1 progress through the active mantle (0 when idle). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Movement")
	float GetMantleProgress() const { return bMantling ? FMath::Clamp(MantleElapsed / FMath::Max(MantleDuration, 0.01f), 0.0f, 1.0f) : 0.0f; }

	/** Stage 5.5: switch the automatic ledge mantle on/off at runtime (ExoMove.Mantle 0|1). */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Movement")
	void SetMantleEnabled(bool bEnabled) { bMantleEnabled = bEnabled; }
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Movement")
	bool IsMantleEnabled() const { return bMantleEnabled; }
	float GetMantleReachGroundCm() const { return MantleReachGroundCm; }
	float GetMantleReachAirCm() const { return MantleReachAirCm; }
	float GetMantleMinHeightCm() const { return MantleMinHeightCm; }
	float GetMantleCooldownSeconds() const { return MantleCooldownSeconds; }

	/** QA only: cancels any mantle / jump buffer / velocity and places the capsule with its feet at Feet, facing Yaw. */
	void QATeleportToFeet(const FVector& Feet, float Yaw);

	/**
	 * QA only (ExoMove.Legacy 0|1): switches between the original Stage 1-5.4 movement tuning (jump 470, air control 0.28,
	 * 48 deg / 48 cm, friction 8 / braking 2048 / accel 2400, falling braking 300, perch +40, no mantle / coyote / buffer /
	 * jump cut) and the Stage 5.5 real-feel tuning. Used for the same-build A/B baseline measurements.
	 */
	void QASetLegacyMovementTuning(bool bLegacy);

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	uint8 GetLocalSeed() const { return LocalSeed; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	FVector GetCameraLocation() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	FVector GetCameraForward() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	UCameraComponent* GetCamera() const { return Camera; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	USpotLightComponent* GetHeadlamp() const { return Headlamp; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	UStaticMeshComponent* GetToolMesh() const { return ToolMesh; }

	/** Stage 5.1 character visuals helper (held-item viewmodel + remote-body animation). */
	UExoCharacterVisuals* GetCharacterVisuals() const { return CharacterVisuals; }

	/** Stage 5.1 third-person human model (skeletal, shown to other players; see UExoCharacterVisuals). */
	USkeletalMeshComponent* GetRemoteBodySkeletal() const { return RemoteBodySkeletal; }

	/** Stage 5.2 first-person hand: Survival Character right arm/hand (owner-only, attached to the camera). */
	USkeletalMeshComponent* GetFpArmSkeletal() const { return FpArmSkeletal; }

	// ==================================================================== Water (Stage 3)
	/** True when the pawn is Wading or Swimming (feet in a wet column). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	bool IsInWater() const { return WaterState != EExoPlayerWaterState::Dry; }

	/** True while in deep water and moving under the swimming controller (MOVE_Flying). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	bool IsSwimming() const { return WaterState == EExoPlayerWaterState::Swimming; }

	/** True while standing/walking in shallow water. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	bool IsWading() const { return WaterState == EExoPlayerWaterState::Wading; }

	/** Current water locomotion state. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	EExoPlayerWaterState GetWaterState() const { return WaterState; }

	/** True when the camera position itself is below the water surface (client post-process trigger). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	bool IsUnderwaterCamera() const { return bCameraUnderwater; }

	/** How deep the capsule bottom (feet) is below the water surface, cm (0 when dry; clamped to the column depth). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	float GetWaterSubmersionCm() const { return WaterFeetSubmersionCm; }

	/** Water column depth at the player's XY (surface to terrain bed), cm (0 when dry). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	float GetWaterDepthCm() const { return WaterColumnDepthCm; }

	/** Water surface elevation of the local column (world Z, cm); -1e9 when dry. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	float GetWaterSurfaceZcm() const { return WaterSurfaceZcm; }

	/** Smoothed flow velocity of the water at the player, cm/s. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	FVector GetWaterFlowVelocity() const { return WaterVelocity; }

	/** Active swim speed limit in cm/s (SwimSpeed, or SwimSprintSpeed while Sprint is held); 0 when not swimming. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	float GetCurrentSwimSpeed() const;

	/** Current wading speed multiplier applied to walk/sprint/crouch speeds (1 when dry, 0.45 at full wading depth). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water")
	float GetWadeSpeedScale() const { return 1.0f - (1.0f - WadingDeepSpeedScale) * WaterDepth01; }

	// ==================================================================== Teleport / respawn
	/** Called by the controller after it teleported this pawn (ExoTeleport / world regeneration). */
	void NotifyTeleported();

	/**
	 * Stage 5.2 death state: while dead the character ignores all input (CanProcessInput() == false), Tick skips
	 * gameplay updates and CharacterMovement is stopped / disabled (MOVE_None) with zero velocity. SetDeadState(false)
	 * restores falling/walking. Called by AExoPlayerController::NotifyPlayerDied / Server_RequestRespawn.
	 */
	void SetDeadState(bool bInDead);
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsDeadState() const { return bDeadState; }

	/**
	 * Stage 5.4 pilot seat state: while seated the character ignores input (CanProcessInput() == false), Tick skips
	 * gameplay updates and CharacterMovement is stopped / disabled (MOVE_None) so the controller can park the pawn at
	 * the seat eye point. SetSeatedState(false) restores falling/walking.
	 */
	void SetSeatedState(bool bInSeated);
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsSeatedState() const { return bSeatedState; }
	/**
	 * Stage 6.0 (Agent SEAT-HUD): hides the first-person viewmodel (bare-hand FP arm + held tool / item / block mesh,
	 * both owner-only camera-attached components) while the player sits in a pilot seat. Tick skips UpdateToolVisual
	 * while seated, so without this the arms / tool stayed frozen in front of the seat camera. bHide == false only
	 * clears the seated flag; the normal UpdateHeldVisual (next Tick) restores visibility from the held state.
	 */
	void ApplySeatedViewmodelHidden(bool bHide);
	/**
	 * Stage 5.8 (Agent SEAT-CTRL): while seated the body capsule must keep facing the seat forward even though the head
	 * (control rotation) can look around freely. Enabling saves and disables bUseControllerRotationYaw so the controller's
	 * FaceRotation(control yaw) no longer spins the actor; disabling restores the saved value (normally true) so the
	 * walking body follows the look yaw again. Called by AExoPlayerController::BeginSeatedView / EndSeatedView.
	 */
	void SetSeatedViewFacing(bool bEnableSeatedFacing);
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsSeatedViewFacing() const { return bSeatedFacingActive; }
	/** Camera local Z offset while crouched (cm); the pilot seat parks the pawn so the camera sits at the seat eye point. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Camera")
	float GetCrouchedCameraZ() const { return CrouchedCameraZ; }

	/** Client -> Server: request an authoritative respawn at the world spawn point (sent when falling out of the world). */
	UFUNCTION(Server, Reliable)
	void Server_Respawn();

protected:
	// -----------------------------------------------------------------=== per-frame updates
	void UpdateWorldReadiness();
	void UpdateOutOfWorld();
	void UpdateMining(float DeltaSeconds);
	void UpdateAxe(float DeltaSeconds);
	void UpdateToolVisual(float DeltaSeconds);
	void UpdateCameraHeight(float DeltaSeconds);
	void UpdateMovementSpeed();
	void ResetMiningState(bool bKeepAim);
	void ResetAxeState();
	bool StartAxeSwing();
	/** Stage 5 mallet feedback: plays the swing envelope without ever landing an axe hit (bAxeHitApplied = true). */
	bool StartMalletSwing();
	float GetEffectiveAxeDamage() const;
	void PerformAxeHit();
	void ApplyToolMeshForMode();

	// -----------------------------------------------------------------=== held item -> action selection (Stage 5.1 / 5.2)
	/** True when the inventory holds the mining tool backing spec Index (0..3 drills, 4 pickaxe). */
	bool OwnsMiningToolIndex(int32 Index) const;
	/**
	 * Per-frame local sync (Stage 5.2): derives the held action from the selected hotbar stack item id every Tick
	 * (AXE / MINING with that tool's spec / MALLET / HANDS). A change of the selected hotbar cell clears the ExoTool
	 * debug override. Silent; skipped while the inventory is missing or not replicated yet.
	 */
	void RefreshOwnedToolState();
	/**
	 * Applies a held mode (MiningToolIndex is the spec index for MINING). Cancels stale swing / charge / target state
	 * of the previous mode and refreshes the tool mesh; shows the held-tool toast when bShowToast.
	 */
	void ApplyHeldMode(EExoHeldMode NewMode, int32 MiningToolIndex, bool bShowToast);
	/** HANDS mode (non-tool or empty hotbar cell). bAxeMode stays true so the hand chop + loose dig path runs. */
	void EnterHandMode(bool bShowToast);
	/** Debug/QA override (ExoTool / SetToolIndex / CycleTool): forces MINING with InToolIndex regardless of the hotbar. */
	void SetDebugMiningOverride(int32 InToolIndex, bool bShowToast);
	/**
	 * MALLET mode update (Stage 5.2):
	 *  - LMB held: continuous mallet hits on the aimed incomplete block at the brisk mallet cadence (0.30 s swing +
	 *    0.06 s cooldown = 0.36 s per hit, 25% per hit); a single click = exactly one hit;
	 *  - RMB pressed/held: dismantles the aimed block (any progress 0..100) immediately, repeating every 0.40 s while
	 *    held (next aimed block each cycle); one press removes at most one block.
	 * No tree trace, no digging, no hints; dormant while build mode is active or input is blocked.
	 */
	void UpdateMallet(float DeltaSeconds);
	/** Switches the swing / cooldown tuning used by the shared swing envelope: short mallet cadence in MALLET mode, axe tuning otherwise. */
	void SetMalletCadence(bool bEnable);
	/** Advances an active axe / mallet swing envelope; lands PerformAxeHit for axe swings only (never for the mallet). */
	void AdvanceSwingEnvelope(float DeltaSeconds);
	/** MALLET mode: starts the mallet swing and fires UExoBuildComponent::TryMalletHit for an incomplete block in reach. */
	bool TryStartMalletHit();
	/** Selects the hotbar cell holding ItemId (binds it to the current cell when unbound). False when not owned. */
	bool SelectHotbarItem(FName ItemId, bool bShowToast);
	/** True while the build ghost is active: LMB belongs to the build component (no chop / dig / mallet actions). */
	bool IsBuildModeActive() const;
	void ShowHeldToolToast() const;

	// -----------------------------------------------------------------=== water movement (Stage 3)
	/** Samples water around the pawn, drives the Dry/Wading/Swimming state machine and applies water forces. */
	void UpdateWaterMovement(float DeltaSeconds);
	/** Resets water state and restores the land movement parameters (teleport, respawn, world freeze). */
	void ResetWaterState(bool bRestoreMovementMode);
	/** Switches CharacterMovement to the manual 3D swim controller (MOVE_Flying, gravity off, entry impact absorb). */
	void EnterSwimming(UCharacterMovementComponent* Move);
	/** Restores land movement parameters and leaves swimming (MOVE_Falling -> Walking on ground contact). */
	void ExitSwimming(UCharacterMovementComponent* Move);
	/** Short downward trace from the capsule bottom (used to stand up in shallow water while swimming). */
	bool IsTouchingGroundBelow(float TraceCm) const;

	// -----------------------------------------------------------------=== Stage 5.5 land movement (mantle / jump feel)
	/** Mantle / vault target found by FindMantleTarget (world space; feet positions). */
	struct FExoMantleTarget
	{
		/** Feet position where the capsule ends up standing on the ledge top. */
		FVector EndFeet = FVector::ZeroVector;
		/** World Z of the standable top surface. */
		float TopZ = 0.0f;
		/** Ledge height above the feet at detection time (cm). */
		float HeightCm = 0.0f;
		/** Horizontal travel of the capsule centre (cm). */
		float ForwardCm = 0.0f;
		/** Distance from the capsule centre to the wall face along the approach direction (cm). */
		float WallDistCm = 0.0f;
		/** Horizontal wall normal at the contact (points away from the wall). */
		FVector WallNormal = FVector::ZeroVector;
		/** Stage 5.6: height of the lip above the anchor (feet on land, WATER SURFACE for a water-anchored mantle). */
		float LipAboveAnchorCm = 0.0f;
	};

	/** Advances an active mantle or detects a new ledge while pushing into a wall (WishDir = world-space move input). */
	void UpdateMantle(float DeltaSeconds, const FVector& WishDir);
	/**
	 * World-collision ledge search (no axis-aligned assumption; works for voxel terrain, rocks and rotated structures):
	 *  1) blocking non-walkable wall right in front of the capsule along Dir (pressed against it);
	 *  2) drop a capsule onto the top surface just inside the wall (walkable normal, ledge height within reach);
	 *  3) headroom above the current feet (pull-up column) and a free landing capsule on top.
	 * Stage 5.6, bFromWater: the reach is anchored at the WATER SURFACE instead of the feet - the wall probes are taken
	 * above the waterline and the top must lie in [surface + MinHeightCm, surface + MaxReachCm], so a swimmer at the
	 * surface can pull onto ledges up to ~1.2 m above the water even though the feet are ~1.1 m under water.
	 */
	bool FindMantleTarget(const FVector& Dir, float MaxReachCm, float MinHeightCm, FExoMantleTarget& OutTarget, bool bFromWater = false) const;
	void StartMantle(const FExoMantleTarget& Target, bool bFromAir, bool bFromWater = false);
	void AdvanceMantle(float DeltaSeconds);
	void FinishMantle();
	/** Drops an in-progress / cooling-down mantle (freeze, seat, death, teleport, respawn) without touching the movement mode. */
	void ResetMantleState();
	/**
	 * Stage 5.6: consumes a pending water Space press (bWaterLeapPressed) as a one-shot surface leap when the pawn is
	 * swimming / chest-deep wading near the water surface with headroom and the leap cooldown elapsed (deep underwater
	 * nothing happens: Space keeps swimming up). Also used as the "water leap" half of the water -> ledge mantle: the
	 * mantle runs first in Tick; if it grabbed a lip this does nothing.
	 */
	void UpdateWaterLeap(float DeltaSeconds, const FVector& WishDir);

	bool CanProcessInput() const;
	/** Stage 5.8: seated free look is allowed while the pilot panel is closed and no modal / chat / menu captures input. */
	bool CanLookAroundSeated() const;
	void PerformRespawn();
	bool ComputeMiningTarget(FHitResult& OutHit, EExoMaterial& OutMaterial) const;
	UExoChunkSubsystem* GetChunkSubsystem() const;
	AExoPlayerController* GetExoController() const;

	// -----------------------------------------------------------------=== components
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Camera")
	TObjectPtr<UCameraComponent> Camera;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Lighting")
	TObjectPtr<USpotLightComponent> Headlamp;

	/** First-person tool proxy (cylinder); visible to the owning player only. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Tool")
	TObjectPtr<UStaticMeshComponent> ToolMesh;

	/** Simple body proxy shown to other players (capsule-like cylinder); hidden from the owner. Fallback only: hidden
	 *  whenever the Stage 5.1 skeletal RemoteBodySkeletal is available. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Body")
	TObjectPtr<UStaticMeshComponent> RemoteBodyMesh;

	/** Stage 5.2 third-person human model shown to OTHER players (Survival Character SK_Survival_Character + its Manny
	 *  animations, driven by UExoCharacterVisuals::UpdateRemoteBody). Hidden from the owning player unless QA forces it. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Body")
	TObjectPtr<USkeletalMeshComponent> RemoteBodySkeletal;

	/** Stage 5.2 first-person hand: the Survival Character's right arm/hand (owner-only, attached to the camera, kept in
	 *  its reference A-pose and masked to the upperarm_r chain by UExoFpArmComponent; carries the held item in the hand
	 *  bone frame). */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Tool")
	TObjectPtr<USkeletalMeshComponent> FpArmSkeletal;

	/** Stage 5.1/5.2 character visuals helper (held-item viewmodel + FP arm + remote-body animation, created in BeginPlay). */
	UPROPERTY(Transient)
	TObjectPtr<UExoCharacterVisuals> CharacterVisuals;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> ToolMaterial;

	/** Darkened viewmodel materials for SM_Axe (the authored MI_CutWood / MI_iron blew out to white in direct sun). */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> AxeHandleMaterial;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> AxeHeadMaterial;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> BodyMaterial;

	/** Pooled local chip/sound helper (lazily allocates an ISM pool only when a shrub is chopped). */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Axe")
	TObjectPtr<UExoVegetationEffectsComponent> VegEffects;

	/** Stage 1 cylinder mesh (restored when leaving axe mode). */
	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> MiningToolMesh;

	/** Optional /Game/Meshes/Vegetation/SM_Axe.SM_Axe; null keeps the cylinder as the axe stand-in. */
	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> AxeToolMesh;

	// -----------------------------------------------------------------=== tuning (cm, seconds, degrees)
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Camera")
	float StandingCameraZ = 68.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Camera")
	float CrouchedCameraZ = 46.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Camera")
	float CameraFieldOfView = 92.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Camera")
	float LookPitchLimitDegrees = 85.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float WalkSpeed = 560.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float SprintSpeed = 880.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float CrouchSpeed = 260.0f;

	/** Take-off speed (cm/s): 430 -> ~94 cm apex, ~0.88 s air time (full held jump); releasing Space early cuts the rise. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float JumpVelocity = 430.0f;

	/** Air steering authority (0..1): 0.36 gives moderate mid-air control without killing the jump momentum. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float AirControl = 0.36f;

	/** Walkable slope limit (degrees): 52 keeps rocky terrain slopes walkable while steeper cliffs need the mantle. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MaxWalkableFloorAngle = 52.0f;

	/** Step-up height (cm): 52 clears small voxel / rock steps; taller ledges (>= 58 cm) are mantled. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MaxStepHeightCm = 52.0f;

	// ---- Stage 5.5 mantle / vault (cm, seconds)
	/** Automatic ledge mantle while pushing into a wall on the ground (ledge top up to this high above the feet). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleReachGroundCm = 125.0f;

	/** Ledge mantle while airborne (jumping against a wall): ledge top up to this high above the current feet. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleReachAirCm = 118.0f;

	/** Ledge tops lower than this above the feet are left to the normal MaxStepHeight step-up. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleMinHeightCm = 58.0f;

	/** Mantle duration for a 0 m ledge (clamped to 0.30..0.44 s; 1 m block ~0.40 s). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleBaseDurationSeconds = 0.27f;

	/** Extra mantle duration per metre of ledge height (s/m). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleDurationPerMeter = 0.13f;

	/** Pause after a finished mantle before another one may start (s). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleCooldownSeconds = 0.25f;

	/** Small hop arc (cm) while the capsule slides over the lip onto the top surface. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MantleArcHeightCm = 6.0f;

	/** QA / comfort switch: allow the automatic ledge mantle (0 via ExoMove.Mantle 0 disables it). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	bool bMantleEnabled = true;

	/** Max landing camera dip (cm) after a hard fall (purely visual; decays in ~0.3 s). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float LandingDipMaxCm = 7.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float CrouchedHalfHeight = 52.0f;

	/** Falling below this world Z (cm) counts as "out of world" and triggers a respawn. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float KillPlaneZ = -9000.0f;

	/** Stage 5.2: true while waiting for a respawn choice (input gated, movement disabled, Tick gameplay skipped). */
	bool bDeadState = false;
	/** Stage 5.4: true while seated in a pilot seat (input gated, movement disabled, Tick gameplay skipped). */
	bool bSeatedState = false;
	/** Stage 5.8: true while the seated body-facing override is active (bUseControllerRotationYaw saved in bSeatedSavedUseControllerYaw). */
	bool bSeatedFacingActive = false;
	bool bSeatedSavedUseControllerYaw = true;

	/** How far into the surface the material probe reaches when the hit point itself reports Air. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Mining")
	float MiningProbeDepthCm = 35.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Mining")
	float MiningProbeDeepDepthCm = 60.0f;

	/** Target switches by more than this distance (cm) restart the mining charge. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Mining")
	float MiningRetargetDistanceCm = 25.0f;

	/** Charge decay per second while LMB is released (partial charges do not persist). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Mining")
	float MiningDecayPerSecond = 1.5f;

	// -----------------------------------------------------------------=== axe tuning (Stage 2)
	/** Maximum reach of the axe target trace from the camera, cm. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Axe")
	float AxeReachCm = 300.0f;

	/** Damage requested per hit (the server clamps to 1..100 and applies species resistance). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Axe")
	float AxeBaseDamage = 25.0f;

	/** Total length of one swing animation, seconds. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Axe")
	float AxeSwingDuration = 0.52f;

	/** Seconds from swing start to the hit request (must stay below AxeSwingDuration). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Axe")
	float AxeHitTime = 0.24f;

	/** Pause after a swing completes before the next swing may start (0.52 + 0.12 = 0.64 s hit interval). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Axe")
	float AxeCooldownSeconds = 0.12f;

	// -----------------------------------------------------------------=== water tuning (Stage 3, cm / cm/s / seconds)
	/** Walk/sprint/crouch speed multiplier at full wading depth (depth >= WadingFullDepthCm). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "0.1", ClampMax = "1.0"))
	float WadingDeepSpeedScale = 0.45f;

	/** Feet submersion (cm) at which the wading slowdown reaches WadingDeepSpeedScale. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "10.0"))
	float WadingFullDepthCm = 100.0f;

	/** Jumping is disabled while wading when the feet are deeper than this (cm). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WadingNoJumpSubmersionCm = 55.0f;

	/** Ground friction while wading at full depth (land value is restored when dry). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WadingGroundFriction = 2.5f;

	/** Walking braking deceleration while wading at full depth, cm/s^2. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WadingBrakingDeceleration = 480.0f;

	/** Walking acceleration while wading at full depth, cm/s^2. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WadingMaxAcceleration = 1100.0f;

	/** Effective gravity scale while wading at full depth (slight buoyancy). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "0.1", ClampMax = "1.0"))
	float WadingGravityScale = 0.78f;

	/** Fraction of the horizontal water velocity pushed into the wading player per second of push (0..1). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float WadingCurrentPush = 0.5f;

	/** How quickly the wading current push builds up, 1/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WadingCurrentResponse = 6.0f;

	/** Downward speed cap when falling into wading water, cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WadeEntryMaxFallSpeedCmS = 380.0f;

	/** Enter swimming when the water column is deeper than this (cm) ... */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimEnterColumnDepthCm = 105.0f;

	/** ... and the feet are submerged deeper than this (cm). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimEnterFeetSubmersionCm = 60.0f;

	/** Leave swimming when the column depth at the player drops below this (cm). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimExitColumnDepthCm = 92.0f;

	/** Leave swimming when touching ground with the feet submerged no deeper than this (cm). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimExitGroundedSubmersionCm = 95.0f;

	/** Swim speed without sprint, cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimSpeed = 290.0f;

	/** Swim speed with Sprint held, cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimSprintSpeed = 390.0f;

	/** Vertical speed when holding Space (swim up), cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimVerticalSpeed = 200.0f;

	/** Capsule centre depth below the surface at float equilibrium, cm (~61 % of the 180 cm capsule submerged; head above water). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimFloatDepthCm = 20.0f;

	/** Buoyancy spring gain toward the float line, 1/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimFloatVelGain = 2.2f;

	/** Max buoyancy rise speed toward the float line, cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimFloatRiseSpeed = 150.0f;

	/** Max buoyancy pull-down speed when pushed above the float line, cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimFloatDownSpeed = 90.0f;

	/** Velocity response while swim input is held, 1/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimVelocityResponse = 5.5f;

	/** Velocity response while coasting (no input), 1/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimCoastResponse = 3.0f;

	/** Downward speed cap when plunging into deep water (impact absorb), cm/s. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimEntryMaxDownSpeedCmS = 330.0f;

	/** Fraction of the horizontal water velocity carried by a swimmer (0..1). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float SwimCurrentPush = 0.55f;

	/** Fraction of a waterfall's vertical water velocity carried by a swimmer (0..1). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float SwimCurrentVerticalPush = 0.35f;

	/** Subtle camera bob amplitude while swimming, cm. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimBobAmplitudeCm = 1.4f;

	/** CharacterMovement MaxFlySpeed while swimming (headroom above swim speed + current; 0 input = manual velocity). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float SwimMaxFlySpeed = 560.0f;

	/** Seconds after standing up on a submerged ledge during which swimming cannot be re-entered (stops ledge bouncing). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water", meta = (ClampMin = "0.0"))
	float SwimReentryCooldownSeconds = 0.35f;

	// ---- Stage 5.6: jumps out of the water + water -> ledge mantle
	/** One-shot surface leap: vertical take-off velocity (cm/s); 470 -> apex 112.7 cm above the take-off point. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapVelocityCmS = 470.0f;

	/** One-shot surface leap: small forward boost (cm/s) along the input / facing direction. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapForwardBoostCmS = 90.0f;

	/** Minimum time between two leaps (s). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapCooldownSeconds = 0.45f;

	/** Leap allowed while the head (capsule top) is at most this deep below the surface (cm; negative = above water). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapMaxHeadDepthCm = 55.0f;

	/** Leap allowed while the feet are at most this deep below the surface (cm): float equilibrium is ~110 cm. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapMaxFeetDepthCm = 135.0f;

	/** Free space required above the head for a leap (cm): no leaping under a low ceiling / bridge. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapMinHeadroomCm = 120.0f;

	/** Safety timeout of the leap state (s): after this the swim controller takes over again. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterLeapMaxDurationSeconds = 2.5f;

	/** Water -> ledge mantle: the lip may be at most this high above the WATER SURFACE (cm). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterMantleReachAboveSurfaceCm = 122.0f;

	/** Water -> ledge mantle: the lip must be at least this high above the water surface (cm; lower banks are walked out). */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterMantleMinLipAboveSurfaceCm = 35.0f;

	/** Water-anchored mantle only while wading at least this deep (cm); shallower wading uses the ground-anchored mantle. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Water")
	float WaterMantleMinWadingDepthCm = 50.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Headlamp")
	float HeadlampIntensityCandelas = 7000.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Headlamp")
	float HeadlampAttenuationRadiusCm = 3200.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Headlamp")
	float HeadlampInnerConeDegrees = 22.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Headlamp")
	float HeadlampOuterConeDegrees = 46.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Headlamp")
	FLinearColor HeadlampColor = FLinearColor(1.0f, 0.93f, 0.82f);

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Tool")
	FLinearColor ToolColor = FLinearColor(0.055f, 0.06f, 0.07f);

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Body")
	FLinearColor BodyColor = FLinearColor(0.16f, 0.19f, 0.24f);

	// -----------------------------------------------------------------=== runtime state
	int32 ToolIndex = 0;
	uint8 LocalSeed = 1;

	bool bSprintHeld = false;
	bool bCrouchHold = false;
	bool bCrouchToggled = false;
	bool bMiningHeld = false;
	/** Daylight default: off. At 18 000 cd so close to the camera the lamp blew out the first-person axe to pure white. */
	bool bHeadlampOn = false;

	bool bMovementFrozen = false;
	bool bWorldWaiting = false;

	// Mining aim state (refreshed every frame on the locally controlled pawn).
	bool bHasMiningTarget = false;
	bool bTargetMineable = false;
	EExoMaterial MiningTargetMaterial = EExoMaterial::Air;
	FVector MiningTargetPoint = FVector::ZeroVector;
	FVector MiningTargetNormal = FVector::ZeroVector;
	FVector MiningProbePoint = FVector::ZeroVector;

	// Mining charge state.
	bool bHasProgressTarget = false;
	FVector ProgressTargetPoint = FVector::ZeroVector;
	EExoMaterial ProgressMaterial = EExoMaterial::Air;
	int32 ProgressToolIndex = -1;
	float MiningProgress = 0.0f;
	float MiningTimeNeeded = 0.0f;
	float MiningCooldownRemaining = 0.0f;

	// Tool visual animation.
	float ToolKick = 0.0f;

	// Held item / action state (Stage 5.1/5.2: follows the selected hotbar stack item id).
	/** Stage 5.2: action derived from the item in hand (AXE / MINING / MALLET / HANDS). */
	EExoHeldMode HeldMode = EExoHeldMode::Axe;
	/** Compatibility flag: true in AXE and HANDS modes, false in MINING and MALLET (IsAxeMode(), UExoCharacterVisuals). */
	bool bAxeMode = true;
	/** True only in HANDS mode (selected hotbar cell holds no tool). */
	bool bHandMode = false;
	/** Debug/QA override (ExoTool / SetToolIndex / SetAxeMode(false)): forces MINING with ToolIndex regardless of the hotbar. */
	bool bToolDebugOverride = false;
	/** Last selected hotbar cell seen by RefreshOwnedToolState; a change clears the debug override. */
	int32 LastSelectedHotbar = INDEX_NONE;
	/** Throttle for the "Need a pickaxe or drill" HUD hint (hands / axe on hard materials). */
	double LastHandDigHintTime = -1000.0;
	bool bAxeHeld = false;
	bool bAxeSwinging = false;
	bool bAxeHitApplied = false;
	float AxeSwingTimer = 0.0f;
	float AxeCooldownRemaining = 0.0f;
	uint32 AxeHitCounter = 0;
	FExoAxeTarget AxeTarget;

	// Stage 5.2 mallet hold-to-repeat state (LMB build cadence override + RMB dismantle cadence).
	/** Real-time seconds of the last RMB dismantle request (hold-repeat every GMalletDismantleSeconds). */
	double LastMalletDismantleTime = -1000.0;
	/** RMB state seen on the previous poll (rising-edge detection: one press = one dismantle). */
	bool bRmbWasHeld = false;
	/** True while an RMB press/hold is pending a dismantle (fires as soon as the shared swing/cooldown is free). */
	bool bRmbHoldActive = false;
	/** True while the shorter MALLET swing/cooldown cadence override is active (saved axe tuning is restored afterwards). */
	bool bMalletCadenceActive = false;
	float SavedAxeSwingDuration = 0.52f;
	float SavedAxeHitTime = 0.24f;
	float SavedAxeCooldownSeconds = 0.12f;

	// Respawn throttling.
	bool bRespawnPending = false;
	double LastRespawnRequestTime = -1000.0;

	// Smooth crouch camera.
	float CurrentCameraZ = 68.0f;

	// Stage 5.5 land movement state (mantle / landing dip / per-frame move input for the mantle probe).
	/** True while the procedural mantle / vault is playing (MovementMode is MOVE_None; Tick drives the arc). */
	bool bMantling = false;
	float MantleElapsed = 0.0f;
	float MantleDuration = 0.34f;
	float MantleCooldownRemaining = 0.0f;
	float MantleHeightCm = 0.0f;
	float MantleForwardCm = 0.0f;
	/** Feet positions of the mantle arc: start (detection), stage (straight above the start at top clearance), end (on top). */
	FVector MantleStartFeet = FVector::ZeroVector;
	FVector MantleStageFeet = FVector::ZeroVector;
	FVector MantleEndFeet = FVector::ZeroVector;
	/** Landing camera dip (cm), decays to 0 in UpdateCameraHeight. */
	float LandingDipCm = 0.0f;
	/** World-space move input accumulated by MoveForward/MoveRight this frame (consumed at the start of Tick). */
	FVector PendingMoveInput = FVector::ZeroVector;

	// Stage 3 water state (refreshed by UpdateWaterMovement every Tick).
	EExoPlayerWaterState WaterState = EExoPlayerWaterState::Dry;
	/** Water column depth at the player's XY, cm (0 when dry). */
	float WaterColumnDepthCm = 0.0f;
	/** Feet (capsule bottom) submersion below the surface, cm. */
	float WaterFeetSubmersionCm = 0.0f;
	/** Water surface elevation of the local column (world Z, cm); -1e9 when dry. */
	float WaterSurfaceZcm = -1.0e9f;
	/** Wading depth fraction 0..1 (feet submersion / WadingFullDepthCm). */
	float WaterDepth01 = 0.0f;
	/** Water flow velocity at the player, cm/s. */
	FVector WaterVelocity = FVector::ZeroVector;
	bool bCameraUnderwater = false;
	bool bJumpHeld = false;
	/** Local gameplay input captured instead of AddMovementInput while Swimming (camera-relative 3D swim). */
	float SwimForwardInput = 0.0f;
	float SwimRightInput = 0.0f;
	float SwimBobPhase = 0.0f;
	float SwimBobOffsetCm = 0.0f;
	float SwimReentryCooldown = 0.0f;

	// Stage 5.6: one-shot surface leap state.
	/** True while the pawn is flying out of the water on a leap impulse: the swim velocity controller is bypassed and
	 *  normal Falling physics (gravity + air control) runs until the pawn falls back to the float line, lands, dives or
	 *  the safety timeout expires. WaterState may still read Swimming during this phase. */
	bool bWaterLeaping = false;
	/** Edge-triggered Space press in deep water (set by JumpPressed, cleared after the Tick that consumed it). */
	bool bWaterLeapPressed = false;
	/** Seconds spent in the current leap (safety timeout). */
	float WaterLeapTime = 0.0f;
	/** World time of the last leap (cooldown). */
	double LastWaterLeapTime = -1000.0;

	// Land movement parameters captured from CharacterMovement in the constructor (restored when not in water).
	float BaseGroundFriction = 8.0f;
	float BaseBrakingDecelerationWalking = 2048.0f;
	float BaseMaxAcceleration = 2400.0f;
	float BaseBrakingDecelerationFlying = 0.0f;
	float BaseMaxFlySpeed = 600.0f;

	// Cached world manager (re-resolved when stale).
	TWeakObjectPtr<AExoWorldManager> CachedManager;
};
