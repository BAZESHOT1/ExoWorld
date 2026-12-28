#include "Character/ExoPlayerCharacter.h"

#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Mining/ExoMiningTools.h"
#include "Networking/ExoVegEvents.h"
#include "Trees/ExoTreeSubsystem.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Vegetation/ExoVegetationEffects.h"
#include "Vegetation/ExoVegetationSubsystem.h"
#include "Water/ExoWaterPhysics.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"
#include "World/ExoChunkActor.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

#include "Camera/CameraComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/InputComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SpotLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "InputCoreTypes.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	/** Rest pose of the first-person tool proxy relative to the camera (lower right, pointing forward). */
	const FVector GToolRestLocation(58.0, 26.0, -26.0);
	const FRotator GToolRestRotation(-100.0f, 8.0f, -12.0f);

	/**
	 * First-person axe rest pose (relative to the camera) for /Game/Meshes/Vegetation/SM_Axe.
	 * Authored mesh (see SourceArt/Vegetation/import_report.json): 77.7 cm long, origin mid-handle,
	 * handle along local +Z (butt -37.5, head +40.2), head at +Z with the cutting edge toward local +Y
	 * (bounds Y -5.3..+16.2, thickness X +/-2.7). Yaw ~168 deg turns the cutting edge to face
	 * left/forward towards the crosshair; Pitch +19 leans the handle up and forward so the additive
	 * swing envelope (Pitch -58 wind-up .. +58 strike) reads as "head raised back/up" followed by a
	 * forward-down chop. Scale 1.0 (mesh is already real-world size).
	 */
	const FVector GAxeRestLocation(46.0, 30.0, -27.0);
	const FRotator GAxeRestRotation(16.0f, 166.0f, 8.0f);
	const FVector GAxeMeshScale(0.75, 0.75, 0.75);
	const TCHAR* GAxeMeshPath = TEXT("/Game/Meshes/Vegetation/SM_Axe.SM_Axe");

	/** Stage 1 cylinder tool scale (kept identical for mining mode and the no-asset axe fallback). */
	const FVector GToolMeshScale(0.022, 0.022, 0.21);

	/** Capsule radius / half height. */
	constexpr float GStandingHalfHeight = 90.0f;
	constexpr float GCapsuleRadius = 36.0f;

	// Stage 5 tool effects (ownership checked through the owning player's Stage 4 inventory).
	constexpr float GAxeDamageNoTool = 20.0f;      // bare hands / no axe owned
	constexpr float GAxeDamageWithAxe = 34.0f;     // tool_axe owned: faster felling (trees clamp to 1..60 on the server)
	constexpr float GPickaxeSpeedMul = 1.6f;       // tool_pickaxe owned
	constexpr float GMiningSpeedMulNoTool = 0.7f;  // no pickaxe owned
}

AExoPlayerCharacter::AExoPlayerCharacter()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	bUseControllerRotationPitch = false;
	bUseControllerRotationYaw = true;
	bUseControllerRotationRoll = false;
	AutoPossessPlayer = EAutoReceiveInput::Disabled;

	// ---------------------------------------------------------------- capsule & movement
	UCapsuleComponent* Capsule = GetCapsuleComponent();
	Capsule->InitCapsuleSize(GCapsuleRadius, GStandingHalfHeight);

	UCharacterMovementComponent* Move = GetCharacterMovement();
	Move->MaxWalkSpeed = WalkSpeed;
	Move->MaxWalkSpeedCrouched = CrouchSpeed;
	Move->JumpZVelocity = JumpVelocity;
	Move->AirControl = AirControl;
	Move->MaxStepHeight = MaxStepHeightCm;
	Move->SetWalkableFloorAngle(MaxWalkableFloorAngle);
	Move->GravityScale = 1.0f;
	Move->SetCrouchedHalfHeight(CrouchedHalfHeight);
	Move->GetNavAgentPropertiesRef().bCanCrouch = true;
	Move->bOrientRotationToMovement = false;
	Move->bUseControllerDesiredRotation = false;
	Move->bCanWalkOffLedges = true;
	Move->bCanWalkOffLedgesWhenCrouching = true;
	Move->MaxAcceleration = 2400.0f;
	Move->BrakingDecelerationWalking = 2048.0f;
	Move->GroundFriction = 8.0f;
	Move->BrakingDecelerationFalling = 300.0f;

	// Stage 3: remember the land movement tuning so wading/swimming can restore it exactly.
	BaseGroundFriction = Move->GroundFriction;
	BaseBrakingDecelerationWalking = Move->BrakingDecelerationWalking;
	BaseMaxAcceleration = Move->MaxAcceleration;
	BaseBrakingDecelerationFlying = Move->BrakingDecelerationFlying;
	BaseMaxFlySpeed = Move->MaxFlySpeed;

	// Local cosmetic chip/sound helper for shrubs (trees use the authoritative AExoTreeActor effects).
	VegEffects = CreateDefaultSubobject<UExoVegetationEffectsComponent>(TEXT("VegEffects"));

	// Third-person skeletal mesh is not used; other players see RemoteBodyMesh instead.
	if (USkeletalMeshComponent* SkelMesh = GetMesh())
	{
		SkelMesh->SetOwnerNoSee(true);
		SkelMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		SkelMesh->SetGenerateOverlapEvents(false);
	}

	// ---------------------------------------------------------------- camera
	Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Camera->SetupAttachment(Capsule);
	Camera->SetRelativeLocation(FVector(0.0, 0.0, StandingCameraZ));
	Camera->bUsePawnControlRotation = true;
	Camera->SetFieldOfView(CameraFieldOfView);
	Camera->PostProcessBlendWeight = 0.0f;
	CurrentCameraZ = StandingCameraZ;

	// ---------------------------------------------------------------- headlamp
	Headlamp = CreateDefaultSubobject<USpotLightComponent>(TEXT("Headlamp"));
	Headlamp->SetupAttachment(Camera);
	Headlamp->SetRelativeLocation(FVector(20.0, 15.0, -10.0));
	Headlamp->SetMobility(EComponentMobility::Movable);
	Headlamp->SetIntensityUnits(ELightUnits::Candelas);
	Headlamp->SetIntensity(HeadlampIntensityCandelas);
	Headlamp->SetAttenuationRadius(HeadlampAttenuationRadiusCm);
	Headlamp->SetInnerConeAngle(HeadlampInnerConeDegrees);
	Headlamp->SetOuterConeAngle(HeadlampOuterConeDegrees);
	Headlamp->SetLightColor(HeadlampColor);
	Headlamp->SetCastShadows(true);
	Headlamp->SetVolumetricScatteringIntensity(0.12f);
	Headlamp->SetSpecularScale(0.8f);
	Headlamp->SetSourceRadius(2.0f);

	// ---------------------------------------------------------------- tool + body proxies
	ConstructorHelpers::FObjectFinder<UStaticMesh> CylinderFinder(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	ConstructorHelpers::FObjectFinder<UMaterialInterface> BasicMaterialFinder(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	ConstructorHelpers::FObjectFinder<UMaterialInterface> GridMaterialFinder(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"));
	UStaticMesh* Cylinder = CylinderFinder.Succeeded() ? CylinderFinder.Object : nullptr;
	UMaterialInterface* ProxyMaterial = BasicMaterialFinder.Succeeded() ? BasicMaterialFinder.Object
		: (GridMaterialFinder.Succeeded() ? GridMaterialFinder.Object : nullptr);

	ToolMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("ToolMesh"));
	ToolMesh->SetupAttachment(Camera);
	ToolMesh->SetRelativeLocation(GToolRestLocation);
	ToolMesh->SetRelativeRotation(GToolRestRotation);
	ToolMesh->SetRelativeScale3D(FVector(0.022, 0.022, 0.21));
	ToolMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	ToolMesh->SetGenerateOverlapEvents(false);
	ToolMesh->SetCanEverAffectNavigation(false);
	ToolMesh->SetCastShadow(false);
	ToolMesh->SetReceivesDecals(false);
	ToolMesh->SetOnlyOwnerSee(true);
	ToolMesh->SetOwnerNoSee(false);
	ToolMesh->SetMobility(EComponentMobility::Movable);
	if (Cylinder)
	{
		ToolMesh->SetStaticMesh(Cylinder);
	}
	if (ProxyMaterial)
	{
		ToolMesh->SetMaterial(0, ProxyMaterial);
	}

	RemoteBodyMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("RemoteBodyMesh"));
	RemoteBodyMesh->SetupAttachment(Capsule);
	RemoteBodyMesh->SetRelativeLocation(FVector(0.0, 0.0, -8.0));
	RemoteBodyMesh->SetRelativeScale3D(FVector(0.56, 0.56, 1.55));
	RemoteBodyMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	RemoteBodyMesh->SetGenerateOverlapEvents(false);
	RemoteBodyMesh->SetCanEverAffectNavigation(false);
	RemoteBodyMesh->SetCastShadow(true);
	RemoteBodyMesh->SetOwnerNoSee(true);
	RemoteBodyMesh->SetOnlyOwnerSee(false);
	if (Cylinder)
	{
		RemoteBodyMesh->SetStaticMesh(Cylinder);
	}
	if (ProxyMaterial)
	{
		RemoteBodyMesh->SetMaterial(0, ProxyMaterial);
	}
}

void AExoPlayerCharacter::BeginPlay()
{
	Super::BeginPlay();

	LocalSeed = static_cast<uint8>(FMath::RandRange(1, 255));
	bHeadlampOn = false; // daylight default; F toggles the lamp for caves (was blowing out the viewmodel at 18 kcd)
	CurrentCameraZ = Camera ? static_cast<float>(Camera->GetRelativeLocation().Z) : StandingCameraZ;

	SetHeadlampEnabled(bHeadlampOn);

	// Tint the simple proxies (BasicShapeMaterial exposes a "Color" vector parameter; harmless if absent).
	if (ToolMesh)
	{
		MiningToolMesh = ToolMesh->GetStaticMesh();
		if (UMaterialInterface* Base = ToolMesh->GetMaterial(0))
		{
			ToolMaterial = UMaterialInstanceDynamic::Create(Base, this);
			if (ToolMaterial)
			{
				ToolMaterial->SetVectorParameterValue(FName(TEXT("Color")), ToolColor);
				ToolMesh->SetMaterial(0, ToolMaterial);
			}
		}
	}

	// Stage 2 axe: optional asset from the vegetation pipeline; missing asset = cylinder stand-in.
	AxeToolMesh = LoadObject<UStaticMesh>(nullptr, GAxeMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	ApplyToolMeshForMode();
	if (RemoteBodyMesh)
	{
		if (UMaterialInterface* Base = RemoteBodyMesh->GetMaterial(0))
		{
			BodyMaterial = UMaterialInstanceDynamic::Create(Base, this);
			if (BodyMaterial)
			{
				BodyMaterial->SetVectorParameterValue(FName(TEXT("Color")), BodyColor);
				RemoteBodyMesh->SetMaterial(0, BodyMaterial);
			}
		}
	}

	UpdateMovementSpeed();
	UpdateCameraHeight(1.0f);

	if (IsLocallyControlled())
	{
		UpdateWorldReadiness();
	}
}

UExoChunkSubsystem* AExoPlayerCharacter::GetChunkSubsystem() const
{
	UWorld* World = GetWorld();
	return World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
}

AExoPlayerController* AExoPlayerCharacter::GetExoController() const
{
	return Cast<AExoPlayerController>(GetController());
}

FVector AExoPlayerCharacter::GetCameraLocation() const
{
	return Camera ? Camera->GetComponentLocation() : GetActorLocation();
}

FVector AExoPlayerCharacter::GetCameraForward() const
{
	if (IsLocallyControlled() && Controller)
	{
		// Control rotation is the source of truth for the local player and is updated with the latest mouse input.
		return Controller->GetControlRotation().Vector();
	}
	if (Camera)
	{
		return Camera->GetForwardVector();
	}
	return GetActorForwardVector();
}

// ============================================================================ Input binding & handlers

void AExoPlayerCharacter::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);
	if (!PlayerInputComponent)
	{
		return;
	}

	PlayerInputComponent->BindAxis(TEXT("Turn"), this, &AExoPlayerCharacter::TurnInput);
	PlayerInputComponent->BindAxis(TEXT("LookUp"), this, &AExoPlayerCharacter::LookUpInput);
	PlayerInputComponent->BindAxis(TEXT("MoveForward"), this, &AExoPlayerCharacter::MoveForward);
	PlayerInputComponent->BindAxis(TEXT("MoveRight"), this, &AExoPlayerCharacter::MoveRight);

	PlayerInputComponent->BindAction(TEXT("Jump"), IE_Pressed, this, &AExoPlayerCharacter::JumpPressed);
	PlayerInputComponent->BindAction(TEXT("Jump"), IE_Released, this, &AExoPlayerCharacter::JumpReleased);
	PlayerInputComponent->BindAction(TEXT("Sprint"), IE_Pressed, this, &AExoPlayerCharacter::SprintPressed);
	PlayerInputComponent->BindAction(TEXT("Sprint"), IE_Released, this, &AExoPlayerCharacter::SprintReleased);
	PlayerInputComponent->BindAction(TEXT("Crouch"), IE_Pressed, this, &AExoPlayerCharacter::CrouchPressed);
	PlayerInputComponent->BindAction(TEXT("Crouch"), IE_Released, this, &AExoPlayerCharacter::CrouchReleased);
	PlayerInputComponent->BindAction(TEXT("CrouchToggle"), IE_Pressed, this, &AExoPlayerCharacter::CrouchTogglePressed);
	PlayerInputComponent->BindAction(TEXT("Mine"), IE_Pressed, this, &AExoPlayerCharacter::MinePressed);
	PlayerInputComponent->BindAction(TEXT("Mine"), IE_Released, this, &AExoPlayerCharacter::MineReleased);
	PlayerInputComponent->BindAction(TEXT("CycleTool"), IE_Pressed, this, &AExoPlayerCharacter::CycleToolPressed);
	PlayerInputComponent->BindAction(TEXT("ToggleHeadlamp"), IE_Pressed, this, &AExoPlayerCharacter::ToggleHeadlampPressed);
	// Stage 2: R toggles axe / mining mode. Bound directly so DefaultInput.ini needs no new action mapping.
	// (While the console is open, key presses go to the console widget and never reach this component.)
	PlayerInputComponent->BindKey(EKeys::R, IE_Pressed, this, &AExoPlayerCharacter::ToggleAxeMode);
}

bool AExoPlayerCharacter::CanProcessInput() const
{
	if (!IsLocallyControlled())
	{
		return false;
	}
	const AExoPlayerController* PC = GetExoController();
	if (PC && PC->IsMenuOpen())
	{
		return false;
	}
	return true;
}

void AExoPlayerCharacter::TurnInput(float Value)
{
	if (Value == 0.0f || !CanProcessInput() || !Controller)
	{
		return;
	}
	AddControllerYawInput(Value);
}

void AExoPlayerCharacter::LookUpInput(float Value)
{
	if (Value == 0.0f || !CanProcessInput() || !Controller)
	{
		return;
	}
	AddControllerPitchInput(Value);

	// Clamp the control pitch to +/- LookPitchLimitDegrees (85 by default).
	FRotator ControlRot = Controller->GetControlRotation();
	const float ClampedPitch = FMath::Clamp(FRotator::NormalizeAxis(ControlRot.Pitch), -LookPitchLimitDegrees, LookPitchLimitDegrees);
	if (!FMath::IsNearlyEqual(ControlRot.Pitch, ClampedPitch, 0.01f))
	{
		ControlRot.Pitch = ClampedPitch;
		Controller->SetControlRotation(ControlRot);
	}
}

void AExoPlayerCharacter::MoveForward(float Value)
{
	if (!CanProcessInput() || bMovementFrozen)
	{
		return;
	}
	// Stage 3: while swimming the axis value is consumed by the manual 3D swim controller (camera-forward,
	// pitch included) instead of CharacterMovement's yaw-only walking input.
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		SwimForwardInput = FMath::Clamp(Value, -1.0f, 1.0f);
		return;
	}
	if (Value == 0.0f)
	{
		return;
	}
	const FRotator YawRotation(0.0f, GetControlRotation().Yaw, 0.0f);
	const FVector Direction = FRotationMatrix(YawRotation).GetUnitAxis(EAxis::X);
	AddMovementInput(Direction, Value);
}

void AExoPlayerCharacter::MoveRight(float Value)
{
	if (!CanProcessInput() || bMovementFrozen)
	{
		return;
	}
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		SwimRightInput = FMath::Clamp(Value, -1.0f, 1.0f);
		return;
	}
	if (Value == 0.0f)
	{
		return;
	}
	const FRotator YawRotation(0.0f, GetControlRotation().Yaw, 0.0f);
	const FVector Direction = FRotationMatrix(YawRotation).GetUnitAxis(EAxis::Y);
	AddMovementInput(Direction, Value);
}

void AExoPlayerCharacter::JumpPressed()
{
	if (!CanProcessInput() || bMovementFrozen)
	{
		return;
	}
	bJumpHeld = true;
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		// Space swims up (handled in UpdateWaterMovement); CharacterMovement jumping stays off in water.
		return;
	}
	if (WaterState == EExoPlayerWaterState::Wading && WaterFeetSubmersionCm > WadingNoJumpSubmersionCm)
	{
		// Too deep to jump: the water absorbs the push-off.
		return;
	}
	Jump();
}

void AExoPlayerCharacter::JumpReleased()
{
	bJumpHeld = false;
	StopJumping();
}

void AExoPlayerCharacter::SprintPressed()
{
	if (!CanProcessInput())
	{
		return;
	}
	bSprintHeld = true;
	UpdateMovementSpeed();
}

void AExoPlayerCharacter::SprintReleased()
{
	bSprintHeld = false;
	UpdateMovementSpeed();
}

void AExoPlayerCharacter::CrouchPressed()
{
	if (!CanProcessInput() || bMovementFrozen)
	{
		return;
	}
	bCrouchHold = true;
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		// While swimming Ctrl is the "dive" input; the capsule stays at full height.
		return;
	}
	if (!bCrouchToggled && !bIsCrouched)
	{
		Crouch();
	}
	UpdateMovementSpeed();
}

void AExoPlayerCharacter::CrouchReleased()
{
	bCrouchHold = false;
	if (!CanProcessInput())
	{
		return;
	}
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		return;
	}
	if (!bCrouchToggled && bIsCrouched)
	{
		UnCrouch();
	}
	UpdateMovementSpeed();
}

void AExoPlayerCharacter::CrouchTogglePressed()
{
	if (!CanProcessInput() || bMovementFrozen)
	{
		return;
	}
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		// Toggle dive while swimming (cleared again when leaving the water).
		bCrouchToggled = !bCrouchToggled;
		return;
	}
	bCrouchToggled = !bCrouchToggled;
	if (bCrouchToggled)
	{
		if (!bIsCrouched)
		{
			Crouch();
		}
	}
	else if (!bCrouchHold && bIsCrouched)
	{
		UnCrouch();
	}
	UpdateMovementSpeed();
}

void AExoPlayerCharacter::MinePressed()
{
	if (!CanProcessInput())
	{
		return;
	}
	if (bAxeMode)
	{
		// Stage 5 mallet: LMB while aiming at an incomplete placed block (within 320 cm, tool_mallet owned, not in
		// build mode) sends a mallet hit through the construction subsystem instead of an axe swing. The block
		// check runs before the tree trace, so a placed block wins even when a tree stands behind it.
		AExoPlayerController* PC = GetExoController();
		UExoBuildComponent* BuildSystem = PC ? PC->GetBuildSystem() : nullptr;
		if (PC && BuildSystem && !BuildSystem->IsInBuildMode() && !bMovementFrozen && PlayerOwnsItem(FName(TEXT("tool_mallet")))
			&& !bAxeSwinging && AxeCooldownRemaining <= 0.0f)
		{
			if (BuildSystem->TryMalletHit(PC))
			{
				// Pure swing feedback (ToolKick + swing envelope); never lands an axe hit.
				bAxeHeld = false;
				ToolKick = 1.0f;
				StartMalletSwing();
				return;
			}
		}
		// Axe: LMB starts a swing now and keeps swinging while held (see UpdateAxe).
		bAxeHeld = true;
		StartAxeSwing();
		return;
	}
	bMiningHeld = true;
}

void AExoPlayerCharacter::MineReleased()
{
	if (bAxeMode)
	{
		bAxeHeld = false;
		return;
	}
	bMiningHeld = false;
}

void AExoPlayerCharacter::CycleToolPressed()
{
	if (!CanProcessInput())
	{
		return;
	}
	if (bAxeMode)
	{
		// Q always means "mining tool": leave axe mode first, then step to the next tool.
		SetAxeMode(false);
	}
	CycleTool();
}

void AExoPlayerCharacter::ToggleAxeMode()
{
	if (!CanProcessInput())
	{
		return;
	}
	// While the build-mode ghost is active R rotates the block (handled by the HUD build panel) — do not toggle the tool mode.
	if (const AExoPlayerController* PC = GetExoController())
	{
		if (PC->GetBuildSystem() && PC->GetBuildSystem()->IsInBuildMode())
		{
			return;
		}
	}
	SetAxeMode(!bAxeMode);
}

void AExoPlayerCharacter::ToggleHeadlampPressed()
{
	if (!CanProcessInput())
	{
		return;
	}
	ToggleHeadlamp();
}

void AExoPlayerCharacter::OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	Super::OnStartCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
	UpdateMovementSpeed();
}

void AExoPlayerCharacter::OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	Super::OnEndCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
	UpdateMovementSpeed();
}

// ============================================================================ Tool & lamp

void AExoPlayerCharacter::SetToolIndex(int32 NewIndex)
{
	if (NewIndex < 0 || NewIndex >= FExoMiningTools::NumTools())
	{
		return;
	}
	if (bAxeMode)
	{
		// Selecting a mining tool (ExoTool, Q) always returns to mining mode.
		SetAxeMode(false);
	}
	if (NewIndex == ToolIndex)
	{
		return;
	}
	ToolIndex = NewIndex;
	// Switching tools always drops the current charge.
	ResetMiningState(true);
	MiningCooldownRemaining = FMath::Min(MiningCooldownRemaining, FExoMiningTools::Get(ToolIndex).CooldownSeconds);
	ToolKick = FMath::Max(ToolKick, 0.35f);
}

void AExoPlayerCharacter::CycleTool()
{
	const int32 NumTools = FMath::Max(1, FExoMiningTools::NumTools());
	SetToolIndex((ToolIndex + 1) % NumTools);
}

void AExoPlayerCharacter::SetHeadlampEnabled(bool bEnabled)
{
	bHeadlampOn = bEnabled;
	if (Headlamp)
	{
		Headlamp->SetVisibility(bEnabled);
		Headlamp->SetIntensity(bEnabled ? HeadlampIntensityCandelas : 0.0f);
	}
}

void AExoPlayerCharacter::ToggleHeadlamp()
{
	SetHeadlampEnabled(!bHeadlampOn);
}

// ============================================================================ Axe mode (Stage 2)

FString AExoPlayerCharacter::GetAxeModeName() const
{
	return bAxeMode ? FString(TEXT("AXE")) : FString(TEXT("MINER"));
}

void AExoPlayerCharacter::SetAxeMode(bool bEnabled)
{
	if (bAxeMode == bEnabled)
	{
		return;
	}
	bAxeMode = bEnabled;
	if (bAxeMode)
	{
		// Entering axe mode: drop any mining charge / hold state cleanly.
		bMiningHeld = false;
		ResetMiningState(false);
		ToolKick = 0.0f;
	}
	else
	{
		// Entering mining mode: cancel an axe swing in flight so it cannot land a late hit.
		bAxeHeld = false;
		bAxeSwinging = false;
		bAxeHitApplied = false;
		AxeSwingTimer = 0.0f;
		AxeTarget = FExoAxeTarget();
	}
	ApplyToolMeshForMode();

	if (IsLocallyControlled())
	{
		if (AExoPlayerController* PC = GetExoController())
		{
			PC->ShowToast(FString::Printf(TEXT("Mode: %s  —  %s"), *GetAxeModeName(),
				bAxeMode ? TEXT("LMB chop trees & shrubs   |   R switch") : TEXT("LMB mine   |   Q cycle tool   |   R switch")), 1.9f);
		}
		UE_LOG(LogExoMining, Verbose, TEXT("%s switched to %s mode."), *GetName(), *GetAxeModeName());
	}
}

void AExoPlayerCharacter::ApplyToolMeshForMode()
{
	if (!ToolMesh)
	{
		return;
	}
	if (bAxeMode && AxeToolMesh)
	{
		if (ToolMesh->GetStaticMesh() != AxeToolMesh)
		{
			ToolMesh->SetStaticMesh(AxeToolMesh);
			ToolMesh->EmptyOverrideMaterials();
			// The authored axe materials (MI_CutWood handle, MI_iron head) sit ~45 cm from the camera and clip
			// to pure white in direct daylight. Use darkened, rougher dynamic instances so the viewmodel reads
			// as dark walnut + gunmetal steel at any exposure.
			if (!AxeHandleMaterial)
			{
				if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/Vegetation/MI_CutWood.MI_CutWood"), nullptr, LOAD_NoWarn | LOAD_Quiet))
				{
					AxeHandleMaterial = UMaterialInstanceDynamic::Create(Base, this);
					if (AxeHandleMaterial)
					{
						AxeHandleMaterial->SetVectorParameterValue(FName(TEXT("BaseColorTint")), FLinearColor(0.085, 0.060, 0.042, 1.0));
						AxeHandleMaterial->SetScalarParameterValue(FName(TEXT("RoughnessBias")), 0.40f);
						AxeHandleMaterial->SetScalarParameterValue(FName(TEXT("SwayAmplitudeCm")), 0.0f);
					}
				}
			}
			if (!AxeHeadMaterial)
			{
				if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/MI_iron.MI_iron"), nullptr, LOAD_NoWarn | LOAD_Quiet))
				{
					AxeHeadMaterial = UMaterialInstanceDynamic::Create(Base, this);
					if (AxeHeadMaterial)
					{
						AxeHeadMaterial->SetVectorParameterValue(FName(TEXT("BaseColorTint")), FLinearColor(0.085, 0.095, 0.115, 1.0));
						AxeHeadMaterial->SetScalarParameterValue(FName(TEXT("RoughnessBias")), 0.45f);
						AxeHeadMaterial->SetScalarParameterValue(FName(TEXT("MetallicScale")), 0.65f);
						AxeHeadMaterial->SetScalarParameterValue(FName(TEXT("BaseColorGain")), 0.85f);
					}
				}
			}
			const int32 HandleSlot = ToolMesh->GetMaterialIndex(FName(TEXT("Handle")));
			const int32 HeadSlot = ToolMesh->GetMaterialIndex(FName(TEXT("AxeHead")));
			if (AxeHandleMaterial)
			{
				ToolMesh->SetMaterial(HandleSlot != INDEX_NONE ? HandleSlot : 0, AxeHandleMaterial);
			}
			if (AxeHeadMaterial)
			{
				ToolMesh->SetMaterial(HeadSlot != INDEX_NONE ? HeadSlot : 1, AxeHeadMaterial);
			}
			UE_LOG(LogExoWorld, Verbose, TEXT("Axe viewmodel materials: handle=%s (slot %d) head=%s (slot %d)"), AxeHandleMaterial ? TEXT("MID") : TEXT("MISSING"), HandleSlot, AxeHeadMaterial ? TEXT("MID") : TEXT("MISSING"), HeadSlot);
		}
		ToolMesh->SetRelativeScale3D(GAxeMeshScale);
		return;
	}
	// Mining mode, or axe mode without the optional SM_Axe asset: Stage 1 cylinder tool.
	ToolMesh->SetStaticMesh(MiningToolMesh);
	ToolMesh->SetRelativeScale3D(GToolMeshScale);
	if (ToolMaterial)
	{
		ToolMesh->SetMaterial(0, ToolMaterial);
	}
}

void AExoPlayerCharacter::ResetAxeState()
{
	bAxeHeld = false;
	bAxeSwinging = false;
	bAxeHitApplied = false;
	AxeSwingTimer = 0.0f;
	AxeTarget = FExoAxeTarget();
}

// ============================================================================ Tick

void AExoPlayerCharacter::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (IsLocallyControlled())
	{
		UpdateWorldReadiness();
	}

	// Stage 3: water state + forces first, then speed limits from the new state.
	UpdateWaterMovement(DeltaSeconds);
	UpdateMovementSpeed();

	if (IsLocallyControlled() || HasAuthority())
	{
		UpdateOutOfWorld();
	}

	UpdateCameraHeight(DeltaSeconds);

	if (MiningCooldownRemaining > 0.0f)
	{
		MiningCooldownRemaining = FMath::Max(0.0f, MiningCooldownRemaining - DeltaSeconds);
	}
	if (AxeCooldownRemaining > 0.0f)
	{
		AxeCooldownRemaining = FMath::Max(0.0f, AxeCooldownRemaining - DeltaSeconds);
	}

	if (IsLocallyControlled())
	{
		if (bAxeMode)
		{
			UpdateAxe(DeltaSeconds);
		}
		else
		{
			UpdateMining(DeltaSeconds);
		}
		UpdateToolVisual(DeltaSeconds);
	}
}

void AExoPlayerCharacter::UpdateMovementSpeed()
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (!Move)
	{
		return;
	}
	// Stage 3: wading scales walking speed down with depth (1.0 dry -> WadingDeepSpeedScale at full depth).
	const float WadingScale = (WaterState == EExoPlayerWaterState::Wading)
		? FMath::Lerp(1.0f, WadingDeepSpeedScale, FMath::Clamp(WaterDepth01, 0.0f, 1.0f))
		: 1.0f;
	Move->MaxWalkSpeedCrouched = CrouchSpeed * WadingScale;
	const bool bSprinting = bSprintHeld && !bIsCrouched && !bCrouchToggled && !bCrouchHold;
	Move->MaxWalkSpeed = (bSprinting ? SprintSpeed : WalkSpeed) * WadingScale;
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		// Motion while swimming is driven manually in UpdateWaterMovement (no AddMovementInput), so this is
		// only headroom for the velocity integrator (swim sprint + sprint-speed current must never be clamped).
		Move->MaxFlySpeed = FMath::Max(SwimMaxFlySpeed, SwimSprintSpeed * 2.0f);
	}
}

void AExoPlayerCharacter::UpdateCameraHeight(float DeltaSeconds)
{
	if (!Camera)
	{
		return;
	}
	const float TargetZ = bIsCrouched ? CrouchedCameraZ : StandingCameraZ;
	CurrentCameraZ = FMath::FInterpTo(CurrentCameraZ, TargetZ, DeltaSeconds, 14.0f);
	// Subtle swim bob (0 on land); purely visual.
	const float DesiredZ = CurrentCameraZ + SwimBobOffsetCm;
	FVector Relative = Camera->GetRelativeLocation();
	if (!FMath::IsNearlyEqual(Relative.Z, DesiredZ, 0.01f) || !FMath::IsNearlyEqual(Relative.X, 0.0f, 0.001f) || !FMath::IsNearlyEqual(Relative.Y, 0.0f, 0.001f))
	{
		Relative.X = 0.0f;
		Relative.Y = 0.0f;
		Relative.Z = DesiredZ;
		Camera->SetRelativeLocation(Relative);
	}
}

// ============================================================================ World readiness gate

void AExoPlayerCharacter::UpdateWorldReadiness()
{
	UWorld* World = GetWorld();
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (!World || !Move || !IsLocallyControlled())
	{
		return;
	}

	UExoChunkSubsystem* Subsystem = GetChunkSubsystem();
	AExoWorldManager* Manager = CachedManager.Get();
	if (!IsValid(Manager))
	{
		Manager = AExoWorldManager::Find(World);
		CachedManager = Manager;
	}

	bool bReady = Subsystem && Subsystem->IsWorldInitialized();
	if (bReady && Manager)
	{
		// On clients the seed may not have replicated yet; IsWorldReady() also waits for the sync to be possible.
		bReady = Manager->IsWorldReady();
	}
	if (bReady)
	{
		bReady = Subsystem->IsAreaReadyForPawn(GetActorLocation());
	}

	if (!bReady)
	{
		bWorldWaiting = true;
		if (!bMovementFrozen)
		{
			bMovementFrozen = true;
			Move->StopMovementImmediately();
			// Stage 3: leave the water state cleanly before freezing in MOVE_None.
			ResetWaterState(false);
			Move->SetMovementMode(MOVE_None);
			bMiningHeld = false;
			ResetMiningState(false);
			ResetAxeState();
			UE_LOG(LogExoWorld, Verbose, TEXT("ExoPlayerCharacter %s frozen: waiting for chunks."), *GetName());
		}
		return;
	}

	bWorldWaiting = false;
	if (bMovementFrozen)
	{
		bMovementFrozen = false;
		// Resume in Falling: CharacterMovement switches to Walking on the first ground contact.
		Move->SetMovementMode(MOVE_Falling);
		UE_LOG(LogExoWorld, Verbose, TEXT("ExoPlayerCharacter %s unfrozen: local chunks ready."), *GetName());
	}
}

// ============================================================================ Water movement (Stage 3)

float AExoPlayerCharacter::GetCurrentSwimSpeed() const
{
	if (WaterState != EExoPlayerWaterState::Swimming)
	{
		return 0.0f;
	}
	return bSprintHeld ? SwimSprintSpeed : SwimSpeed;
}

bool AExoPlayerCharacter::IsTouchingGroundBelow(float TraceCm) const
{
	const UWorld* World = GetWorld();
	const UCapsuleComponent* Capsule = GetCapsuleComponent();
	if (!World || !Capsule)
	{
		return false;
	}
	const FVector Loc = GetActorLocation();
	const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	const float Reach = FMath::Max(TraceCm, 0.0f);
	// Start just inside the capsule bottom and probe below it (terrain chunks are WorldStatic).
	const FVector Start(Loc.X, Loc.Y, Loc.Z - HalfHeight + 2.0f);
	const FVector End(Loc.X, Loc.Y, Loc.Z - HalfHeight - Reach);
	FCollisionQueryParams Params(FName(TEXT("ExoWaterGroundTrace")), false, this);
	FHitResult Hit;
	return World->LineTraceSingleByObjectType(Hit, Start, End, FCollisionObjectQueryParams(ECC_WorldStatic), Params);
}

void AExoPlayerCharacter::ResetWaterState(bool bRestoreMovementMode)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();

	WaterState = EExoPlayerWaterState::Dry;
	WaterColumnDepthCm = 0.0f;
	WaterFeetSubmersionCm = 0.0f;
	WaterSurfaceZcm = -1.0e9f;
	WaterDepth01 = 0.0f;
	WaterVelocity = FVector::ZeroVector;
	bCameraUnderwater = false;
	SwimForwardInput = 0.0f;
	SwimRightInput = 0.0f;
	SwimBobPhase = 0.0f;
	SwimBobOffsetCm = 0.0f;
	SwimReentryCooldown = 0.0f;
	bCrouchToggled = false;

	if (Move)
	{
		Move->GravityScale = 1.0f;
		Move->GroundFriction = BaseGroundFriction;
		Move->BrakingDecelerationWalking = BaseBrakingDecelerationWalking;
		Move->MaxAcceleration = BaseMaxAcceleration;
		Move->BrakingDecelerationFlying = BaseBrakingDecelerationFlying;
		Move->MaxFlySpeed = BaseMaxFlySpeed;
		if (bRestoreMovementMode && Move->MovementMode == MOVE_Flying)
		{
			Move->SetMovementMode(MOVE_Falling);
		}
	}
}

void AExoPlayerCharacter::EnterSwimming(UCharacterMovementComponent* Move)
{
	if (!Move)
	{
		return;
	}
	// A crouched capsule cannot swim: stand up first (the capsule grows while floating).
	if (bIsCrouched || Move->bWantsToCrouch)
	{
		UnCrouch();
	}
	// A land crouch toggle must not turn into an automatic dive on entry.
	bCrouchToggled = false;

	Move->SetMovementMode(MOVE_Flying);
	Move->GravityScale = 0.0f;
	Move->BrakingDecelerationFlying = 0.0f;
	Move->MaxFlySpeed = FMath::Max(SwimMaxFlySpeed, SwimSprintSpeed * 2.0f);
	Move->bOrientRotationToMovement = false;
	// Drop any walking input left over from the bank so Flying starts from pure swim velocity.
	Move->ConsumeInputVector();

	// Impact absorb: plunging into water caps the downward speed and bleeds some horizontal speed.
	if (Move->Velocity.Z < -SwimEntryMaxDownSpeedCmS)
	{
		Move->Velocity.Z = -SwimEntryMaxDownSpeedCmS;
	}
	Move->Velocity.X *= 0.88f;
	Move->Velocity.Y *= 0.88f;

	SwimForwardInput = 0.0f;
	SwimRightInput = 0.0f;
	SwimBobPhase = 0.0f;
}

void AExoPlayerCharacter::ExitSwimming(UCharacterMovementComponent* Move)
{
	if (!Move)
	{
		return;
	}
	Move->GravityScale = 1.0f;
	Move->BrakingDecelerationFlying = BaseBrakingDecelerationFlying;
	Move->MaxFlySpeed = BaseMaxFlySpeed;
	if (Move->MovementMode == MOVE_Flying)
	{
		// Falling -> Walking on the first ground contact (same pattern as the world-readiness unfreeze).
		Move->SetMovementMode(MOVE_Falling);
	}
	// Do not rocket out of the water with stored upward swim velocity.
	if (Move->Velocity.Z > 120.0f)
	{
		Move->Velocity.Z = 120.0f;
	}
	SwimForwardInput = 0.0f;
	SwimRightInput = 0.0f;
	bCrouchToggled = false;
}

void AExoPlayerCharacter::UpdateWaterMovement(float DeltaSeconds)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	UCapsuleComponent* Capsule = GetCapsuleComponent();
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	if (!Move || !Capsule || Dt <= 0.0f || bMovementFrozen)
	{
		return;
	}
	if (!(IsLocallyControlled() || HasAuthority()) || Move->MovementMode == MOVE_None)
	{
		return;
	}

	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water)
	{
		// Defensive: no water subsystem -> never stay stuck in MOVE_Flying.
		if (WaterState == EExoPlayerWaterState::Swimming)
		{
			ExitSwimming(Move);
			WaterState = EExoPlayerWaterState::Dry;
		}
		return;
	}

	if (IsLocallyControlled())
	{
		// Do not keep pushing the player while a menu has focus.
		const AExoPlayerController* PC = GetExoController();
		if (PC && PC->IsMenuOpen())
		{
			SwimForwardInput = 0.0f;
			SwimRightInput = 0.0f;
		}
	}

	const FVector Loc = GetActorLocation();
	const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	const float FeetZ = Loc.Z - HalfHeight;
	const FVector CameraLoc = GetCameraLocation();

	// Three cheap point queries: feet (just above the capsule bottom), waist (capsule centre), eyes (camera).
	const FExoWaterQueryResult FeetQ = Water->QueryWaterAt(FVector(Loc.X, Loc.Y, FeetZ + 2.0f));
	const FExoWaterQueryResult MidQ = Water->QueryWaterAt(Loc);
	const FExoWaterQueryResult HeadQ = Water->QueryWaterAt(CameraLoc);

	// The deepest reported column among the samples wins (queries above the surface may report no column).
	float ColumnDepth = 0.0f;
	float SurfaceZ = -1.0e9f;
	FVector FlowVelocity = FVector::ZeroVector;
	bool bWaterfall = false;
	auto ConsiderColumn = [&ColumnDepth, &SurfaceZ, &FlowVelocity, &bWaterfall](const FExoWaterQueryResult& Q)
	{
		if (Q.ColumnDepthCm > ColumnDepth && FMath::IsFinite(Q.WaterSurfaceZcm))
		{
			ColumnDepth = Q.ColumnDepthCm;
			SurfaceZ = Q.WaterSurfaceZcm;
			FlowVelocity = Q.Velocity.ContainsNaN() ? FVector::ZeroVector : Q.Velocity;
			bWaterfall = Q.bWaterfall;
		}
	};
	ConsiderColumn(FeetQ);
	ConsiderColumn(MidQ);
	ConsiderColumn(HeadQ);

	float FeetSubmersion = 0.0f;
	if (ColumnDepth > 1.0f && FMath::IsFinite(SurfaceZ))
	{
		FeetSubmersion = FMath::Clamp(SurfaceZ - FeetZ, 0.0f, ColumnDepth);
	}
	const float Depth01 = FMath::Clamp(FeetSubmersion / FMath::Max(WadingFullDepthCm, 1.0f), 0.0f, 1.0f);

	// ------------------------------------------------------------------ state machine
	SwimReentryCooldown = FMath::Max(0.0f, SwimReentryCooldown - Dt);
	const bool bWetFeet = (ColumnDepth > 1.0f && FeetSubmersion > 1.0f);
	const EExoPlayerWaterState PrevState = WaterState;
	EExoPlayerWaterState NewState = bWetFeet ? EExoPlayerWaterState::Wading : EExoPlayerWaterState::Dry;
	if (PrevState == EExoPlayerWaterState::Swimming)
	{
		// Leave the water when it becomes shallow enough to stand in, or when touching ground in
		// shallow-enough water to wade (the capsule can rest on a submerged ledge / the shore shelf).
		// Touching the bed of a deep lake keeps the player swimming.
		const bool bShallowColumn = ColumnDepth <= SwimExitColumnDepthCm;
		const bool bCanStand = FeetSubmersion <= SwimExitGroundedSubmersionCm && IsTouchingGroundBelow(14.0f);
		if (bShallowColumn || bCanStand || ColumnDepth <= 1.0f)
		{
			NewState = bWetFeet ? EExoPlayerWaterState::Wading : EExoPlayerWaterState::Dry;
			if (bCanStand)
			{
				// Standing up on a submerged ledge / shelf: short cooldown so an upward hop cannot
				// immediately re-enter swimming and bounce on the ledge.
				SwimReentryCooldown = SwimReentryCooldownSeconds;
			}
		}
		else
		{
			NewState = EExoPlayerWaterState::Swimming;
		}
	}
	else if (ColumnDepth > SwimEnterColumnDepthCm && FeetSubmersion > SwimEnterFeetSubmersionCm && SwimReentryCooldown <= 0.0f)
	{
		// Deep column, but a player standing on the bottom / a submerged boulder in water shallower
		// than chest depth keeps wading (matches the grounded exit rule above -> no wade/swim flicker).
		const bool bGroundedShallow = FeetSubmersion <= SwimExitGroundedSubmersionCm && IsTouchingGroundBelow(14.0f);
		if (!bGroundedShallow)
		{
			NewState = EExoPlayerWaterState::Swimming;
		}
	}

	if (NewState != PrevState)
	{
		if (NewState == EExoPlayerWaterState::Swimming)
		{
			EnterSwimming(Move);
		}
		else if (PrevState == EExoPlayerWaterState::Swimming)
		{
			ExitSwimming(Move);
		}
		WaterState = NewState;
	}

	// ------------------------------------------------------------------ publish sampled state
	WaterColumnDepthCm = ColumnDepth;
	WaterSurfaceZcm = (ColumnDepth > 1.0f) ? SurfaceZ : -1.0e9f;
	WaterFeetSubmersionCm = FeetSubmersion;
	WaterDepth01 = (WaterState == EExoPlayerWaterState::Wading) ? Depth01 : 0.0f;
	WaterVelocity = (ColumnDepth > 1.0f) ? FlowVelocity : FVector::ZeroVector;
	bCameraUnderwater = (ColumnDepth > 1.0f) && (HeadQ.SubmersionCm > 0.0f) && (CameraLoc.Z < SurfaceZ);

	// ------------------------------------------------------------------ swimming (3D manual velocity)
	if (WaterState == EExoPlayerWaterState::Swimming)
	{
		const float FloatTargetZ = SurfaceZ - SwimFloatDepthCm;
		const float UpDown = (bJumpHeld ? 1.0f : 0.0f) - ((bCrouchHold || bCrouchToggled) ? 1.0f : 0.0f);
		float UpInput = UpDown;
		if (UpInput > 0.0f && Loc.Z >= FloatTargetZ - 2.0f)
		{
			// Buoyancy holds the capsule at the surface line: Space cannot launch the player out of the water.
			UpInput = 0.0f;
		}

		FVector Wish = FVector::ZeroVector;
		float TargetSpeed = bSprintHeld ? SwimSprintSpeed : SwimSpeed;
		if (IsLocallyControlled())
		{
			// Camera-relative 3D swimming: W follows the look direction (pitch included), D strafes.
			const FRotator ControlRot = GetControlRotation();
			const FVector CamFwd = GetCameraForward().GetSafeNormal();
			const FVector CamRight = FRotationMatrix(ControlRot).GetUnitAxis(EAxis::Y);
			Wish = CamFwd * SwimForwardInput + CamRight * SwimRightInput;
			if (Wish.SizeSquared() > 1.0f)
			{
				Wish.Normalize();
			}
		}
		else
		{
			// Authority copy of a remote pawn: local input is not visible here, keep the horizontal motion it has.
			const FVector V = Move->Velocity;
			Wish = FVector(V.X, V.Y, 0.0f).GetSafeNormal();
			TargetSpeed = FMath::Clamp(static_cast<float>(V.Size2D()), 0.0f, SwimSprintSpeed);
		}

		FVector TargetVel = Wish * TargetSpeed;
		float TargetZ = 0.0f;
		if (UpInput != 0.0f)
		{
			// Space = rise, Ctrl / C = dive: explicit vertical intent overrides the vertical look component.
			TargetZ = UpInput * SwimVerticalSpeed;
		}
		else
		{
			const float ErrorZ = FloatTargetZ - Loc.Z; // > 0 when deeper than the float line
			const float WishDown = FMath::Clamp(-Wish.Z, 0.0f, 1.0f);
			// Swimming down along the look direction eases the buoyancy spring so dives reach depth.
			const float DiveScale = FMath::Clamp(1.0f - 1.25f * WishDown, 0.2f, 1.0f);
			const float BuoyVel = FMath::Clamp(ErrorZ * SwimFloatVelGain, -SwimFloatDownSpeed, SwimFloatRiseSpeed) * DiveScale;
			TargetZ = Wish.Z * TargetSpeed + BuoyVel;
		}
		TargetZ = FMath::Clamp(TargetZ, -FMath::Max(SwimSpeed, SwimVerticalSpeed) - 20.0f, SwimVerticalSpeed * 1.05f);

		// Water current: horizontal flow always carries the swimmer; vertical flow only in waterfalls.
		if (ColumnDepth > 1.0f)
		{
			TargetVel.X += FlowVelocity.X * SwimCurrentPush;
			TargetVel.Y += FlowVelocity.Y * SwimCurrentPush;
			if (bWaterfall)
			{
				TargetZ += FlowVelocity.Z * SwimCurrentVerticalPush;
			}
		}
		TargetVel.Z = FMath::Clamp(TargetZ, -600.0f, 400.0f);

		const bool bHasInput = !FMath::IsNearlyZero(SwimForwardInput) || !FMath::IsNearlyZero(SwimRightInput) || UpInput != 0.0f || !Wish.IsNearlyZero(0.01f);
		const float Response = bHasInput ? SwimVelocityResponse : SwimCoastResponse;
		Move->Velocity = FMath::VInterpTo(Move->Velocity, TargetVel, Dt, Response);

		// Subtle camera bob while swimming (purely visual).
		const float Speed2D = static_cast<float>(Move->Velocity.Size2D());
		SwimBobPhase += Dt * (1.6f + 2.4f * FMath::Clamp(Speed2D / FMath::Max(SwimSpeed, 1.0f), 0.0f, 1.5f));
		if (SwimBobPhase > 6.2831853f * 128.0f)
		{
			SwimBobPhase -= 6.2831853f * 128.0f;
		}
		const float BobTarget = FMath::Sin(SwimBobPhase) * SwimBobAmplitudeCm * FMath::Clamp(0.45f + Speed2D / FMath::Max(SwimSpeed, 1.0f), 0.45f, 1.0f);
		SwimBobOffsetCm = FMath::FInterpTo(SwimBobOffsetCm, BobTarget, Dt, 3.5f);
		return;
	}

	// ------------------------------------------------------------------ wading / dry
	SwimBobPhase = 0.0f;
	SwimBobOffsetCm = FMath::FInterpTo(SwimBobOffsetCm, 0.0f, Dt, 8.0f);
	SwimForwardInput = 0.0f;
	SwimRightInput = 0.0f;

	if (WaterState == EExoPlayerWaterState::Wading)
	{
		// Lighter footing in water: less ground friction, braking and acceleration with depth.
		Move->GroundFriction = FMath::Lerp(BaseGroundFriction, WadingGroundFriction, Depth01);
		Move->BrakingDecelerationWalking = FMath::Lerp(BaseBrakingDecelerationWalking, WadingBrakingDeceleration, Depth01);
		Move->MaxAcceleration = FMath::Lerp(BaseMaxAcceleration, WadingMaxAcceleration, Depth01);
		// Slight buoyancy: reduced effective gravity (matters when falling / jumping into water).
		Move->GravityScale = FMath::Lerp(1.0f, WadingGravityScale, FMath::Clamp(Depth01 * 1.25f, 0.0f, 1.0f));
		Move->BrakingDecelerationFlying = BaseBrakingDecelerationFlying;
		Move->MaxFlySpeed = BaseMaxFlySpeed;

		if (FeetSubmersion > 10.0f)
		{
			// Water resistance on the vertical axis (falling into water / landing).
			if (!Move->IsMovingOnGround())
			{
				if (Move->Velocity.Z < -WadeEntryMaxFallSpeedCmS)
				{
					Move->Velocity.Z = FMath::FInterpTo(Move->Velocity.Z, -WadeEntryMaxFallSpeedCmS, Dt, 14.0f);
				}
				else if (Move->Velocity.Z < 0.0f)
				{
					Move->Velocity.Z = FMath::FInterpTo(Move->Velocity.Z, 0.0f, Dt, 1.2f + 2.4f * Depth01);
				}
			}

			// Current push: an acceleration proportional to the flow speed; with the reduced braking above
			// a river carries the wading player downstream when no input is held.
			const FVector Current(FlowVelocity.X, FlowVelocity.Y, 0.0f);
			if (!Current.IsNearlyZero(0.5f))
			{
				const float Push = WadingCurrentPush * FMath::Clamp(Depth01 * 1.5f, 0.2f, 1.0f);
				Move->Velocity.X += Current.X * Push * WadingCurrentResponse * Dt;
				Move->Velocity.Y += Current.Y * Push * WadingCurrentResponse * Dt;
				// Keep the drift bounded (walking CalcVelocity also clamps to MaxWalkSpeed).
				const float MaxDrift = FMath::Max(Move->MaxWalkSpeed, 1.0f) + static_cast<float>(Current.Size()) * Push;
				const float VX = static_cast<float>(Move->Velocity.X);
				const float VY = static_cast<float>(Move->Velocity.Y);
				const float HSq = VX * VX + VY * VY;
				if (HSq > MaxDrift * MaxDrift)
				{
					const float ScaleXY = MaxDrift / FMath::Sqrt(HSq);
					Move->Velocity.X = VX * ScaleXY;
					Move->Velocity.Y = VY * ScaleXY;
				}
			}
		}
	}
	else
	{
		// Dry: restore the land movement tuning exactly (land controls stay unchanged).
		Move->GroundFriction = BaseGroundFriction;
		Move->BrakingDecelerationWalking = BaseBrakingDecelerationWalking;
		Move->MaxAcceleration = BaseMaxAcceleration;
		Move->GravityScale = 1.0f;
		Move->BrakingDecelerationFlying = BaseBrakingDecelerationFlying;
		Move->MaxFlySpeed = BaseMaxFlySpeed;
	}
}

// ============================================================================ Out-of-world recovery

void AExoPlayerCharacter::UpdateOutOfWorld()
{
	if (GetActorLocation().Z >= KillPlaneZ)
	{
		bRespawnPending = false;
		return;
	}

	const UWorld* World = GetWorld();
	const double Now = World ? World->GetTimeSeconds() : 0.0;
	if (bRespawnPending && (Now - LastRespawnRequestTime) < 1.0)
	{
		return;
	}
	bRespawnPending = true;
	LastRespawnRequestTime = Now;

	UE_LOG(LogExoWorld, Warning, TEXT("ExoPlayerCharacter %s fell below the kill plane (Z=%.0f); respawning (authority=%d)."),
		*GetName(), GetActorLocation().Z, HasAuthority() ? 1 : 0);

	if (HasAuthority())
	{
		PerformRespawn();
	}
	else
	{
		// Client: move locally at once so we stop falling, then let the server teleport the authoritative capsule.
		PerformRespawn();
		Server_Respawn();
	}
}

void AExoPlayerCharacter::Server_Respawn_Implementation()
{
	if (!HasAuthority())
	{
		return;
	}
	PerformRespawn();
}

void AExoPlayerCharacter::PerformRespawn()
{
	UExoChunkSubsystem* Subsystem = GetChunkSubsystem();
	// FindSpawnPointCm() is ~120-140 cm above the ground; a small extra margin keeps the 90 cm capsule clear.
	FVector Target = (Subsystem && Subsystem->IsWorldInitialized()) ? Subsystem->FindSpawnPointCm() : FVector(0.0, 0.0, 300.0);
	Target.Z += 20.0;

	if (UCharacterMovementComponent* Move = GetCharacterMovement())
	{
		Move->StopMovementImmediately();
	}
	ResetWaterState(true);
	ResetMiningState(false);
	bMiningHeld = false;
	ResetAxeState();
	bRespawnPending = false;

	SetActorLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
}

void AExoPlayerCharacter::NotifyTeleported()
{
	if (UCharacterMovementComponent* Move = GetCharacterMovement())
	{
		Move->StopMovementImmediately();
	}
	ResetWaterState(true);
	ResetMiningState(false);
	bMiningHeld = false;
	ResetAxeState();
	bRespawnPending = false;
}

// ============================================================================ Mining

void AExoPlayerCharacter::ResetMiningState(bool bKeepAim)
{
	MiningProgress = 0.0f;
	MiningTimeNeeded = 0.0f;
	bHasProgressTarget = false;
	ProgressToolIndex = -1;
	if (!bKeepAim)
	{
		bHasMiningTarget = false;
		bTargetMineable = false;
		MiningTargetMaterial = EExoMaterial::Air;
		MiningTargetPoint = FVector::ZeroVector;
		MiningTargetNormal = FVector::ZeroVector;
		MiningProbePoint = FVector::ZeroVector;
	}
}

bool AExoPlayerCharacter::ComputeMiningTarget(FHitResult& OutHit, EExoMaterial& OutMaterial) const
{
	OutMaterial = EExoMaterial::Air;
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Subsystem = GetChunkSubsystem();
	if (!World || !Subsystem || !Subsystem->IsWorldInitialized())
	{
		return false;
	}

	const FVector ViewLocation = GetCameraLocation();
	const FVector ViewDirection = GetCameraForward();

	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const float RangeCm = FMath::Max(50.0f, Settings ? Settings->InteractRangeCm : 520.0f);

	// WorldStatic only: chunk terrain blocks this trace, physics debris (PhysicsBody) is ignored.
	FCollisionQueryParams Params(FName(TEXT("ExoMiningTrace")), false, this);
	OutHit = FHitResult();
	const FVector TraceEnd = ViewLocation + ViewDirection * RangeCm;
	if (!World->LineTraceSingleByObjectType(OutHit, ViewLocation, TraceEnd, FCollisionObjectQueryParams(ECC_WorldStatic), Params))
	{
		return false;
	}
	if (!Cast<AExoChunkActor>(OutHit.GetActor()))
	{
		return false;
	}

	const FVector ImpactPoint = OutHit.ImpactPoint;
	const FVector Normal = OutHit.ImpactNormal;

	// The collision triangle is slightly outside the SDF iso-surface, so sample just inside the surface.
	const float ProbeDepth = FMath::Max(0.0f, MiningProbeDepthCm);
	const float ProbeDeep = FMath::Max(ProbeDepth, MiningProbeDeepDepthCm);
	OutMaterial = Subsystem->GetMaterialAtWorldCm(ImpactPoint - Normal * ProbeDepth);
	if (OutMaterial == EExoMaterial::Air)
	{
		OutMaterial = Subsystem->GetMaterialAtWorldCm(ImpactPoint - Normal * ProbeDeep);
	}
	if (OutMaterial == EExoMaterial::Air)
	{
		OutMaterial = Subsystem->GetMaterialAtWorldCm(ImpactPoint);
	}
	if (OutMaterial == EExoMaterial::Air)
	{
		OutMaterial = Subsystem->GetMaterialAtWorldCm(ImpactPoint - Normal * (ProbeDeep + 40.0f));
	}
	return true;
}

void AExoPlayerCharacter::UpdateMining(float DeltaSeconds)
{
	AExoPlayerController* PC = GetExoController();
	UExoChunkSubsystem* Subsystem = GetChunkSubsystem();
	const bool bCanAct = IsLocallyControlled() && PC && !PC->IsMenuOpen() && !bMovementFrozen
		&& Subsystem && Subsystem->IsWorldInitialized() && Subsystem->IsAreaReadyForPawn(GetActorLocation());

	if (!bCanAct)
	{
		if (bMiningHeld && PC && PC->IsMenuOpen())
		{
			bMiningHeld = false;
		}
		ResetMiningState(false);
		return;
	}

	// 1) Refresh the aim target every frame (even without LMB) so the HUD can show material and hardness.
	FHitResult Hit;
	EExoMaterial Material = EExoMaterial::Air;
	const bool bHit = ComputeMiningTarget(Hit, Material);

	if (bHit)
	{
		bHasMiningTarget = true;
		MiningTargetPoint = Hit.ImpactPoint;
		MiningTargetNormal = Hit.ImpactNormal;
		MiningTargetMaterial = Material;
		MiningProbePoint = Hit.ImpactPoint - Hit.ImpactNormal * MiningProbeDepthCm;
		bTargetMineable = Material != EExoMaterial::Air && Material != EExoMaterial::Count && FExoMaterialRegistry::IsMineable(Material);
	}
	else
	{
		bHasMiningTarget = false;
		bTargetMineable = false;
		MiningTargetMaterial = EExoMaterial::Air;
	}

	if (!bTargetMineable)
	{
		ResetMiningState(true);
		return;
	}

	// 2) Retarget detection: a different hit point (> 25 cm), material or tool drops the charge.
	const bool bTargetChanged = !bHasProgressTarget
		|| FVector::DistSquared(MiningTargetPoint, ProgressTargetPoint) > FMath::Square(MiningRetargetDistanceCm)
		|| MiningTargetMaterial != ProgressMaterial
		|| ToolIndex != ProgressToolIndex;
	if (bTargetChanged)
	{
		MiningProgress = 0.0f;
		bHasProgressTarget = true;
		ProgressTargetPoint = MiningTargetPoint;
		ProgressMaterial = MiningTargetMaterial;
		ProgressToolIndex = ToolIndex;
		MiningTimeNeeded = FExoMiningTools::ComputeMiningTimeSeconds(MiningTargetMaterial, ToolIndex);
	}

	// 3) Without LMB the charge decays quickly; releasing LMB never stores progress.
	if (!bMiningHeld)
	{
		if (MiningProgress > 0.0f)
		{
			MiningProgress = FMath::Max(0.0f, MiningProgress - DeltaSeconds * FMath::Max(0.0f, MiningDecayPerSecond));
			if (MiningProgress <= 0.0f)
			{
				bHasProgressTarget = false;
			}
		}
		return;
	}

	// 4) Cooldown after a confirmed dig blocks new charge until it elapses.
	if (MiningCooldownRemaining > 0.0f)
	{
		return;
	}

	// 5) Charge. Unmineable materials report a huge time; ignore them defensively.
	//    Stage 5 pickaxe: owning tool_pickaxe speeds mining progress up ×1.6, otherwise ×0.7.
	if (MiningTimeNeeded > 0.0f && MiningTimeNeeded < 1.0e8f)
	{
		const float ToolSpeedMul = PlayerOwnsItem(FName(TEXT("tool_pickaxe"))) ? GPickaxeSpeedMul : GMiningSpeedMulNoTool;
		MiningProgress += DeltaSeconds / MiningTimeNeeded * ToolSpeedMul;
	}

	if (MiningProgress >= 1.0f)
	{
		const FExoToolSpec& Tool = FExoMiningTools::Get(ToolIndex);
		const FExoDigOp Op = FExoMiningTools::MakeDigOp(ToolIndex, MiningTargetPoint, MiningTargetNormal, LocalSeed, 0);
		PC->RequestDig(Op);

		// Next dig uses a new cosmetic seed, restarts the charge on the freshly exposed surface and waits the cooldown.
		++LocalSeed;
		MiningProgress = 0.0f;
		bHasProgressTarget = false;
		MiningCooldownRemaining = FMath::Max(0.0f, Tool.CooldownSeconds);
		ToolKick = 1.0f;

		UE_LOG(LogExoMining, Verbose, TEXT("%s dug with %s at (%.0f, %.0f, %.0f) material=%s seed=%u."),
			*GetName(), *Tool.Name, Op.Center.X, Op.Center.Y, Op.Center.Z, *FExoMaterialRegistry::GetKey(MiningTargetMaterial), Op.Seed);
	}
}

// ============================================================================ Axe swing (Stage 2)

void AExoPlayerCharacter::UpdateAxe(float DeltaSeconds)
{
	UVegetationSubsystem* Veg = UVegetationSubsystem::Get(this);
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	AExoPlayerController* PC = GetExoController();
	const bool bVegReady = Veg && Veg->IsWorldInitialized();
	const bool bTreesReady = Trees && Trees->IsWorldInitialized();
	const bool bCanAct = IsLocallyControlled() && PC && !PC->IsMenuOpen() && !bMovementFrozen && (bVegReady || bTreesReady);

	if (!bCanAct)
	{
		if (bAxeHeld || bAxeSwinging || AxeTarget.bHit)
		{
			// Menu opened, world waiting/frozen or the vegetation/tree subsystems are not initialised: drop the swing silently.
			ResetAxeState();
		}
		return;
	}

	// 1) Refresh the aim target every frame so the HUD crosshair reacts before LMB is pressed.
	//    Black Alder trees come from the new tree subsystem; shrubs still come from the old
	//    vegetation subsystem (old tree hits are ignored so the legacy tree layer can never be chopped).
	FExoAxeTarget Aim;
	const bool bTreeHit = bTreesReady && Trees->TraceAxeTarget(GetCameraLocation(), GetCameraForward(), AxeReachCm, Aim) && Aim.bHit;
	if (!bTreeHit)
	{
		Aim = FExoAxeTarget();
		if (bVegReady && Veg->TraceAxeTarget(GetCameraLocation(), GetCameraForward(), AxeReachCm, Aim))
		{
			if (!Aim.bHit || Aim.Kind != EVegetationKind::Shrub)
			{
				Aim = FExoAxeTarget();
			}
		}
	}
	AxeTarget = Aim;

	// 2) Advance an active swing; the hit request fires exactly once at AxeHitTime.
	if (bAxeSwinging)
	{
		AxeSwingTimer += DeltaSeconds;
		if (!bAxeHitApplied && AxeSwingTimer >= AxeHitTime)
		{
			bAxeHitApplied = true;
			PerformAxeHit();
		}
		if (AxeSwingTimer >= AxeSwingDuration)
		{
			bAxeSwinging = false;
			bAxeHitApplied = false;
			AxeSwingTimer = 0.0f;
			AxeCooldownRemaining = FMath::Max(AxeCooldownRemaining, AxeCooldownSeconds);
		}
	}

	// 3) Holding LMB chains swings: swing 0.52 s + cooldown 0.12 s = 0.64 s per hit.
	if (!bAxeSwinging && bAxeHeld && AxeCooldownRemaining <= 0.0f)
	{
		StartAxeSwing();
	}
}

bool AExoPlayerCharacter::StartAxeSwing()
{
	if (!bAxeMode || bAxeSwinging || AxeCooldownRemaining > 0.0f || bMovementFrozen)
	{
		return false;
	}
	if (!CanProcessInput())
	{
		return false;
	}
	bAxeSwinging = true;
	bAxeHitApplied = false;
	AxeSwingTimer = 0.0f;
	return true;
}

bool AExoPlayerCharacter::StartMalletSwing()
{
	if (!bAxeMode || bAxeSwinging || AxeCooldownRemaining > 0.0f || bMovementFrozen || !CanProcessInput())
	{
		return false;
	}
	bAxeSwinging = true;
	// Mark the hit as already applied so UpdateAxe plays the swing envelope / cooldown without calling PerformAxeHit.
	bAxeHitApplied = true;
	AxeSwingTimer = 0.0f;
	return true;
}

bool AExoPlayerCharacter::PlayerOwnsItem(FName ItemId) const
{
	const AExoPlayerController* PC = GetExoController();
	const UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	return Inv && Inv->CountItem(ItemId) > 0;
}

float AExoPlayerCharacter::GetEffectiveAxeDamage() const
{
	const float Raw = PlayerOwnsItem(FName(TEXT("tool_axe"))) ? GAxeDamageWithAxe : GAxeDamageNoTool;
	return FMath::Clamp(Raw, 1.0f, 100.0f);
}

void AExoPlayerCharacter::PerformAxeHit()
{
	AExoPlayerController* PC = GetExoController();
	UVegetationSubsystem* Veg = UVegetationSubsystem::Get(this);
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	const bool bVegReady = Veg && Veg->IsWorldInitialized();
	const bool bTreesReady = Trees && Trees->IsWorldInitialized();
	if (!PC || (!bVegReady && !bTreesReady))
	{
		return;
	}

	// Fresh trace at the hit instant: the target may have been felled / removed during the wind-up.
	const FVector Origin = GetCameraLocation();
	const FVector Forward = GetCameraForward().GetSafeNormal();
	FExoAxeTarget Target;
	const bool bTreeHit = bTreesReady && Trees->TraceAxeTarget(Origin, Forward, AxeReachCm, Target) && Target.bHit;
	if (!bTreeHit)
	{
		Target = FExoAxeTarget();
		if (!bVegReady || !Veg->TraceAxeTarget(Origin, Forward, AxeReachCm, Target) || !Target.bHit || Target.Kind != EVegetationKind::Shrub)
		{
			return; // whiff: the swing animation still plays
		}
	}
	// Keep the HUD in sync immediately (the per-frame trace refreshes it again next frame).
	AxeTarget = Target;

	// Stage 5 axe effect: 34 damage with tool_axe owned, 20 without (the tree subsystem clamps 1..60 and rate-limits).
	const float Damage = GetEffectiveAxeDamage();
	++AxeHitCounter;
	// Deterministic-ish cosmetic seed per hit (used server-side for chip / sound variation).
	const uint8 Seed = static_cast<uint8>(((static_cast<uint32>(LocalSeed) * 31u + AxeHitCounter * 17u) & 0xFFu) | 1u);
	const EVegTargetKind Kind = (Target.Kind == EVegetationKind::Tree) ? EVegTargetKind::Tree : EVegTargetKind::Shrub;

	// Shrubs have no dedicated actor, so the local player provides their cosmetic feedback: a leaf /
	// bark chip burst at the hit point plus the shrub break sound. Trees get their notch, chips and
	// sounds from the authoritative AExoTreeActor driven by the confirmed vegetation events.
	if (Target.Kind == EVegetationKind::Shrub && VegEffects)
	{
		const FVector Out = Target.HitNormal.IsNearlyZero() ? -Forward : Target.HitNormal;
		VegEffects->SpawnChips(Target.HitPointCm, Out, FMath::RandRange(8, 12), EExoVegChipStyle::Foliage, Seed, 0.9f);
		if (Target.Health - Damage <= 0.01f)
		{
			// Predicted killing blow: louder break, extra splinter burst and bark chips.
			ExoVegAudio::PlayRandomVegSound(this, TEXT("S_ShrubBreak"), 1, 2, Target.HitPointCm, 1.0f);
			VegEffects->SpawnChips(Target.HitPointCm, Out, 12, EExoVegChipStyle::Wood, static_cast<uint8>(Seed ^ 0x5Au), 1.15f);
		}
		else
		{
			// Non-fatal rustle: quieter, slightly pitched.
			ExoVegAudio::PlayRandomVegSound(this, TEXT("S_ShrubBreak"), 1, 2, Target.HitPointCm, 0.55f, 0.12f);
		}
	}

	// Authority applies immediately; remote clients go through Server_RequestAxeHit.
	PC->RequestAxeHit(Target.Id, Kind, Target.HitPointCm, Forward, Damage, Seed);

	UE_LOG(LogExoMining, Verbose, TEXT("%s axe hit request: id=%016llx kind=%s dmg=%.0f seed=%u dist=%.0f cm."),
		*GetName(), static_cast<unsigned long long>(Target.Id), Kind == EVegTargetKind::Tree ? TEXT("tree") : TEXT("shrub"), Damage, Seed, Target.DistanceCm);
}

// ============================================================================ Tool proxy animation

void AExoPlayerCharacter::UpdateToolVisual(float DeltaSeconds)
{
	if (!ToolMesh)
	{
		return;
	}

	ToolKick = FMath::FInterpTo(ToolKick, 0.0f, DeltaSeconds, 9.0f);

	const float Time = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;

	// Walk bob: subtle lateral/vertical sway only while moving on the ground.
	const float Speed2D = static_cast<float>(GetVelocity().Size2D());
	const float MoveAmount = FMath::Clamp(Speed2D / FMath::Max(1.0f, SprintSpeed), 0.0f, 1.0f);
	const float BobPhase = Time * (bSprintHeld ? 11.0f : 8.0f);
	const float BobY = FMath::Sin(BobPhase) * 1.5f * MoveAmount;
	const float BobZ = -FMath::Abs(FMath::Cos(BobPhase)) * 1.7f * MoveAmount;

	if (bAxeMode)
	{
		// Axe rest pose: manifest axe when available, otherwise the Stage 1 cylinder stand-in.
		const bool bUseAxeMesh = (AxeToolMesh != nullptr);
		const FVector RestLocation = bUseAxeMesh ? GAxeRestLocation : GToolRestLocation;
		const FRotator RestRotation = bUseAxeMesh ? GAxeRestRotation : GToolRestRotation;

		// Swing envelope s in [-1..1]: negative = wind-up (raised / back), positive = strike (down / forward).
		float SwingS = 0.0f;
		if (bAxeSwinging)
		{
			const float Duration = FMath::Max(AxeSwingDuration, 0.05f);
			const float P = FMath::Clamp(AxeSwingTimer / Duration, 0.0f, 1.0f);
			const float HitFrac = FMath::Clamp(AxeHitTime / Duration, 0.15f, 0.85f);
			if (P < HitFrac)
			{
				const float A = FMath::Clamp(P / HitFrac, 0.0f, 1.0f);
				SwingS = -FMath::SmoothStep(0.0f, 1.0f, A); // wind-up
			}
			else
			{
				const float Q = FMath::Clamp((P - HitFrac) / (1.0f - HitFrac), 0.0f, 1.0f);
				if (Q < 0.42f)
				{
					SwingS = FMath::Lerp(-1.0f, 1.0f, FMath::SmoothStep(0.0f, 1.0f, Q / 0.42f)); // strike
				}
				else
				{
					SwingS = FMath::Lerp(1.0f, 0.0f, FMath::SmoothStep(0.0f, 1.0f, (Q - 0.42f) / 0.58f)); // recover
				}
			}
		}

		// The cylinder is shorter than the 75 cm axe mesh, so its motion envelope is slightly smaller.
		const float SwingScale = bUseAxeMesh ? 1.0f : 0.8f;
		FVector Location = RestLocation;
		Location.X += (SwingS * 11.0f - 2.0f) * SwingScale;
		Location.Y += BobY + SwingS * 5.0f * SwingScale;
		Location.Z += BobZ + (-FMath::Max(SwingS, 0.0f) * 9.0f + FMath::Max(-SwingS, 0.0f) * 9.0f) * SwingScale;

		FRotator Rotation = RestRotation;
		Rotation.Pitch += SwingS * 58.0f;
		Rotation.Yaw += -SwingS * 13.0f;
		Rotation.Roll += -SwingS * 30.0f;

		ToolMesh->SetRelativeLocationAndRotation(Location, Rotation);
		return;
	}

	// ----- Mining mode: Stage 1 tool animation (unchanged).
	const float Charge = (bMiningHeld && bTargetMineable) ? FMath::Clamp(MiningProgress, 0.0f, 1.0f) : 0.0f;
	const float Activity = (bMiningHeld && bTargetMineable) ? (0.35f + 0.65f * Charge) : 0.0f;

	// Mining vibration scales with the charge; the kick shoves the tool forward/down on each dig.
	const float JitterSeed = Time * 43.0f + ToolIndex * 1.7f;
	const float JitterY = FMath::Sin(JitterSeed) * 0.9f * Activity;
	const float JitterZ = FMath::Sin(JitterSeed * 1.31f + 0.7f) * 0.7f * Activity;

	FVector Location = GToolRestLocation;
	Location.X -= ToolKick * 5.0f + Activity * 1.2f;
	Location.Y += BobY + JitterY;
	Location.Z += BobZ + JitterZ - ToolKick * 3.0f;

	FRotator Rotation = GToolRestRotation;
	Rotation.Pitch += ToolKick * 13.0f + Activity * 1.5f;
	Rotation.Yaw += Activity * 1.2f * FMath::Sin(JitterSeed * 0.5f);
	Rotation.Roll += ToolKick * 7.0f + Activity * 2.2f * FMath::Sin(JitterSeed * 0.83f);

	ToolMesh->SetRelativeLocationAndRotation(Location, Rotation);
}
