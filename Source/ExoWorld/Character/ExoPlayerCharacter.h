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
class UMaterialInstanceDynamic;
class UExoVegetationEffectsComponent;
class AExoPlayerController;
class UExoChunkSubsystem;
class AExoWorldManager;
class UCharacterMovementComponent;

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
 * First-person ExoWorld player character.
 *
 *  - Capsule 36 / 90 cm, CharacterMovement tuned for responsive exploration (walk 560, sprint 880,
 *    crouch 260 cm/s, jump 470 cm/s, 48 degree slopes, 48 cm steps).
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

public:
	AExoPlayerCharacter();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;
	virtual void OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	virtual void OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;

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
	/** R key: toggles between axe mode (Stage 2 default) and the Stage 1 mining tools. */
	void ToggleAxeMode();

	// ==================================================================== Axe mode (Stage 2)
	/** Switches between axe mode (true) and mining mode (false), cancelling the other mode's action. */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Axe")
	void SetAxeMode(bool bEnabled);

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	bool IsAxeMode() const { return bAxeMode; }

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

	/** "AXE" or "MINER" (HUD mode label). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	FString GetAxeModeName() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	float GetAxeReachCm() const { return AxeReachCm; }

	/** Effective axe damage per hit: 34 with tool_axe owned (Stage 5), 20 without. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Axe")
	float GetAxeDamage() const { return GetEffectiveAxeDamage(); }

	/** True when the owning player's inventory holds at least one of ItemId. */
	bool PlayerOwnsItem(FName ItemId) const;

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

	bool CanProcessInput() const;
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

	/** Simple body proxy shown to other players (capsule-like cylinder); hidden from the owner. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "ExoWorld|Body")
	TObjectPtr<UStaticMeshComponent> RemoteBodyMesh;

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

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float JumpVelocity = 470.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float AirControl = 0.28f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MaxWalkableFloorAngle = 48.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float MaxStepHeightCm = 48.0f;

	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float CrouchedHalfHeight = 52.0f;

	/** Falling below this world Z (cm) counts as "out of world" and triggers a respawn. */
	UPROPERTY(EditAnywhere, Category = "ExoWorld|Movement")
	float KillPlaneZ = -9000.0f;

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

	// Axe mode state (Stage 2: axe is the default mode, R toggles to the Stage 1 mining tools).
	bool bAxeMode = true;
	bool bAxeHeld = false;
	bool bAxeSwinging = false;
	bool bAxeHitApplied = false;
	float AxeSwingTimer = 0.0f;
	float AxeCooldownRemaining = 0.0f;
	uint32 AxeHitCounter = 0;
	FExoAxeTarget AxeTarget;

	// Respawn throttling.
	bool bRespawnPending = false;
	double LastRespawnRequestTime = -1000.0;

	// Smooth crouch camera.
	float CurrentCameraZ = 68.0f;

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

	// Land movement parameters captured from CharacterMovement in the constructor (restored when not in water).
	float BaseGroundFriction = 8.0f;
	float BaseBrakingDecelerationWalking = 2048.0f;
	float BaseMaxAcceleration = 2400.0f;
	float BaseBrakingDecelerationFlying = 0.0f;
	float BaseMaxFlySpeed = 600.0f;

	// Cached world manager (re-resolved when stale).
	TWeakObjectPtr<AExoWorldManager> CachedManager;
};
