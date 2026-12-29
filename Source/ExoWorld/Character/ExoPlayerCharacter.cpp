#include "Character/ExoPlayerCharacter.h"

#include "Character/ExoCharacterVisuals.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Mining/ExoMiningTools.h"
#include "Networking/ExoVegEvents.h"
#include "Trees/ExoTreeSubsystem.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "UI/ExoLocalization.h"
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
#include "GameFramework/GameUserSettings.h"
#include "InputCoreTypes.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ConfigCacheIni.h"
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

	// Stage 5.1/5.2 tool effects (action follows the item in hand: 34 axe, 10 bare hands, 8 any other tool).
	constexpr float GAxeDamageWithAxe = 34.0f;     // tool_axe in hand (trees clamp to 1..60 on the server)
	constexpr float GAxeDamageHands = 10.0f;       // HANDS mode (selected hotbar item is not a tool)
	constexpr float GAxeDamageOtherTool = 8.0f;    // pickaxe / drill / mallet in hand (never chops anyway)
	/** Bare-hand digging speed multiplier on top of the pickaxe spec (Soil / Sand only, HANDS mode). */
	constexpr float GHandMiningSpeedMul = 0.55f;
	/** Stage 5.2: axe-as-shovel speed multiplier on top of the pickaxe spec (Soil / Sand only, AXE mode, no tree aimed at). */
	constexpr float GAxeDigSpeedMul = 0.60f;

	// Stage 5.2 mallet cadence (shorter than the 0.52 + 0.12 s axe swing while the mallet is in hand):
	//  - held LMB builds continuously: 0.30 s swing + 0.06 s cooldown = 0.36 s per mallet hit (25% per hit -> 4 hits
	//    from 0% to 100%: first hit immediately on press, the block completes ~1.1 s later);
	//  - held RMB dismantles one block per GMalletDismantleSeconds (first block immediately on press).
	constexpr float GMalletSwingSeconds = 0.30f;
	constexpr float GMalletSwingHitSeconds = 0.14f; // visual impact fraction ~0.47 of the swing (same rhythm as the axe)
	constexpr float GMalletCooldownSeconds = 0.06f;
	constexpr float GMalletHitInterval = GMalletSwingSeconds + GMalletCooldownSeconds;
	constexpr float GMalletDismantleSeconds = 0.40f;

	// Stage 5.1 mouse sensitivity (Settings -> Controls writes [ExoWorld.Settings] MouseSensitivity).
	constexpr float GDefaultMouseSensitivity = 1.0f;
	constexpr float GMinMouseSensitivity = 0.2f;
	constexpr float GMaxMouseSensitivity = 3.0f;
	constexpr double GMouseSensitivityCacheSeconds = 0.5;

	/**
	 * Mouse sensitivity from GameUserSettings.ini [ExoWorld.Settings] MouseSensitivity, default 1.0, clamped 0.2..3.0.
	 * Cached for 0.5 s so the live slider applies quickly without touching the ini on every mouse event.
	 */
	float GetMouseSensitivityCached()
	{
		static float CachedSensitivity = GDefaultMouseSensitivity;
		static double LastReadTime = -1.0e9;
		const double Now = FPlatformTime::Seconds();
		if (Now - LastReadTime >= GMouseSensitivityCacheSeconds || Now < LastReadTime)
		{
			float Value = GDefaultMouseSensitivity;
			if (GConfig && GConfig->GetFloat(TEXT("ExoWorld.Settings"), TEXT("MouseSensitivity"), Value, GGameUserSettingsIni))
			{
				if (!FMath::IsFinite(Value))
				{
					Value = GDefaultMouseSensitivity;
				}
			}
			CachedSensitivity = FMath::Clamp(Value, GMinMouseSensitivity, GMaxMouseSensitivity);
			LastReadTime = Now;
		}
		return CachedSensitivity;
	}

	/** Materials a bare-handed player may dig (loose ground only; stone, ores and everything else need a pickaxe or drill). */
	FORCEINLINE bool IsLooseHandMaterial(EExoMaterial Material)
	{
		return Material == EExoMaterial::Soil || Material == EExoMaterial::Sand;
	}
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

	// Stage 5.2: third-person human model for OTHER players = the user-supplied Survival Character (Fab "Survival
	// Character" by Arberry, /Game/Survival_Character) with its Manny animation set. UExoRemoteBodyComponent adds the
	// procedural crouch (the pack has no crouch clip). The mesh is authored in cm (z 0..187) and faces +Y like the
	// template mannequin: yaw -90 turns it to the pawn's forward (+X); feet sit at the capsule bottom (Z = -half height).
	UExoRemoteBodyComponent* RemoteBodyComp = CreateDefaultSubobject<UExoRemoteBodyComponent>(TEXT("RemoteBodySkeletal"));
	RemoteBodySkeletal = RemoteBodyComp;
	RemoteBodyComp->SetupAttachment(Capsule);
	RemoteBodyComp->SetRelativeLocation(FVector(0.0, 0.0, -GStandingHalfHeight));
	RemoteBodyComp->SetRelativeRotation(FRotator(0.0f, -90.0f, 0.0f));
	RemoteBodyComp->SetRelativeScale3D(FVector(1.0, 1.0, 1.0));
	RemoteBodyComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	RemoteBodyComp->SetGenerateOverlapEvents(false);
	RemoteBodyComp->SetCanEverAffectNavigation(false);
	RemoteBodyComp->SetCastShadow(true);
	RemoteBodyComp->SetReceivesDecals(false);
	RemoteBodyComp->SetOwnerNoSee(false);
	RemoteBodyComp->SetOnlyOwnerSee(false);
	RemoteBodyComp->SetVisibility(false);

	// Stage 5.2: first-person hand = the Survival Character's right arm/hand (owner-only, attached to the camera and
	// placed by UExoCharacterVisuals::InitFpArm; UExoFpArmComponent collapses every bone outside the upperarm_r chain).
	UExoFpArmComponent* FpArmComp = CreateDefaultSubobject<UExoFpArmComponent>(TEXT("FpArmSkeletal"));
	FpArmSkeletal = FpArmComp;
	FpArmComp->SetupAttachment(Camera);
	FpArmComp->SetRelativeLocation(FVector(40.0, 16.0, -16.0));
	FpArmComp->SetRelativeScale3D(FVector(1.0, 1.0, 1.0));
	FpArmComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	FpArmComp->SetGenerateOverlapEvents(false);
	FpArmComp->SetCanEverAffectNavigation(false);
	FpArmComp->SetCastShadow(false);
	FpArmComp->SetReceivesDecals(false);
	FpArmComp->SetOnlyOwnerSee(true);
	FpArmComp->SetOwnerNoSee(false);
	FpArmComp->SetVisibility(false);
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

	// Stage 5.1 visuals: held-item viewmodel (tool mesh, selected item / block / blueprint) + remote-body animation.
	CharacterVisuals = NewObject<UExoCharacterVisuals>(this, TEXT("CharacterVisuals"));
	CharacterVisuals->Initialize(this);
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
	if (!IsLocallyControlled() || bDeadState || bSeatedState)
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

void AExoPlayerCharacter::SetSeatedState(bool bInSeated)
{
	// Stage 5.4: seated in a pilot seat — like the dead state: input gated, movement disabled (MOVE_None), zero velocity,
	// Tick skips gameplay updates (axe / mining / mallet / build). The controller teleports the pawn to the seat.
	if (bSeatedState == bInSeated)
	{
		if (bInSeated)
		{
			if (UCharacterMovementComponent* Move = GetCharacterMovement())
			{
				Move->StopMovementImmediately();
			}
		}
		return;
	}
	bSeatedState = bInSeated;
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (bInSeated)
	{
		bMiningHeld = false;
		bSprintHeld = false;
		bRespawnPending = false;
		ResetMiningState(false);
		ResetAxeState();
		ResetWaterState(false);
		if (Move)
		{
			Move->StopMovementImmediately();
			Move->DisableMovement(); // MOVE_None + zero velocity (no gravity while sitting)
		}
	}
	else
	{
		bRespawnPending = false;
		ResetWaterState(true);
		if (Move && !bMovementFrozen && !bDeadState)
		{
			Move->SetMovementMode(MOVE_Falling); // walks on the next ground contact
		}
	}
}

void AExoPlayerCharacter::SetDeadState(bool bInDead)
{
	if (bDeadState == bInDead)
	{
		if (bInDead)
		{
			if (UCharacterMovementComponent* Move = GetCharacterMovement())
			{
				Move->StopMovementImmediately();
			}
		}
		return;
	}
	bDeadState = bInDead;
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (bInDead)
	{
		// Stop every action: no sprint / mining / swing state may survive into the dead state.
		bMiningHeld = false;
		bSprintHeld = false;
		bRespawnPending = false;
		ResetMiningState(false);
		ResetAxeState();
		ResetWaterState(false);
		if (Move)
		{
			Move->StopMovementImmediately();
			Move->DisableMovement(); // MOVE_None + zero velocity
		}
	}
	else
	{
		bRespawnPending = false;
		ResetWaterState(true);
		if (Move && !bMovementFrozen)
		{
			// Resume in Falling: CharacterMovement switches to Walking on the first ground contact (same as unfreeze).
			Move->SetMovementMode(MOVE_Falling);
		}
	}
}

void AExoPlayerCharacter::TurnInput(float Value)
{
	if (Value == 0.0f || !CanProcessInput() || !Controller)
	{
		return;
	}
	// Stage 5.1: mouse sensitivity from Settings -> Controls ([ExoWorld.Settings] MouseSensitivity, 1.0 by default).
	AddControllerYawInput(Value * GetMouseSensitivityCached());
}

void AExoPlayerCharacter::LookUpInput(float Value)
{
	if (Value == 0.0f || !CanProcessInput() || !Controller)
	{
		return;
	}
	AddControllerPitchInput(Value * GetMouseSensitivityCached());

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
	// Stage 5.2: LMB always follows the item in hand. Refresh first so the press acts on the hotbar item selected
	// right now (covers a hotbar change that happened since the last Tick).
	RefreshOwnedToolState();
	if (IsBuildModeActive())
	{
		// Build mode ghost is active: LMB places blocks through the build component (handled by the HUD build panel).
		bAxeHeld = false;
		bMiningHeld = false;
		return;
	}

	switch (HeldMode)
	{
	case EExoHeldMode::Mallet:
		// MALLET mode: LMB = mallet hits only (no tree chop, no digging). Holding LMB keeps bAxeHeld true and
		// UpdateMallet repeats hits after each swing + cooldown.
		bMiningHeld = false;
		bAxeHeld = true;
		TryStartMalletHit();
		return;
	case EExoHeldMode::Axe:
	case EExoHeldMode::Hands:
		// AXE / HANDS: LMB starts the swing (tree/shrub chop: 34 with the axe, 10 bare hands) and arms the
		// loose-material dig (UpdateMining only digs Soil/Sand while no tree/shrub is under the crosshair).
		bAxeHeld = true;
		bMiningHeld = true;
		StartAxeSwing();
		return;
	case EExoHeldMode::Mining:
	default:
		// MINING: pickaxe / drill digs every mineable material with its own spec; no tree chopping.
		bAxeHeld = false;
		bMiningHeld = true;
		return;
	}
}

void AExoPlayerCharacter::MineReleased()
{
	// Release always clears both actions (axe/hand/mallet swing and mining charge) so a mode switch mid-hold cannot stick.
	bAxeHeld = false;
	bMiningHeld = false;
}

void AExoPlayerCharacter::CycleToolPressed()
{
	if (!CanProcessInput())
	{
		return;
	}
	// Stage 5.2: Q cycles the tool kinds the player OWNS, in hand:
	//   Axe -> best owned mining tool (pickaxe/drill with the highest spec Power) -> Mallet -> Axe.
	// "Current kind" is the tool item of the selected hotbar stack; selecting switches the selected hotbar cell
	// to the cell holding that item (or binds the item to the current cell when it has no cell yet).
	// With no tool owned nothing happens (stays in HANDS, no error).
	bToolDebugOverride = false;
	const AExoPlayerController* PC = GetExoController();
	const UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	if (!Inv || Inv->GetSlots().Num() == 0)
	{
		return; // inventory missing / not replicated yet
	}
	const FExoItemStack Stack = Inv->GetSelectedHotbarStack();
	const FName CurrentItem = Stack.IsEmpty() ? NAME_None : Stack.ItemId;
	const FName TargetItem = GetNextOwnedToolItemForCycle(CurrentItem, OwnsAxe(), GetBestOwnedMiningToolIndex(), OwnsMallet());
	if (TargetItem.IsNone())
	{
		RefreshOwnedToolState(); // clears a pending debug override; hands stay hands
		return;
	}
	SelectHotbarItem(TargetItem, true);
}

void AExoPlayerCharacter::ToggleAxeMode()
{
	if (!CanProcessInput())
	{
		return;
	}
	// While the build-mode ghost is active R rotates the block (handled by the HUD build panel) — do not toggle the tool mode.
	AExoPlayerController* PC = GetExoController();
	if (PC && PC->GetBuildSystem() && PC->GetBuildSystem()->IsInBuildMode())
	{
		return;
	}
	// Stage 5.2: R toggles Axe <-> best owned mining tool through the hotbar selection.
	// Target kind not owned -> toast, current mode stays; neither owned -> toast, nothing to switch.
	bToolDebugOverride = false;
	const bool bHasAxe = OwnsAxe();
	const int32 BestMining = GetBestOwnedMiningToolIndex();
	const bool bHasMining = BestMining != INDEX_NONE;
	if (!bHasAxe && !bHasMining)
	{
		if (PC)
		{
			PC->ShowToast(EXOLOC("Нет инструментов для смены — голые руки", "No tools to switch to — bare hands"), 1.4f);
		}
		RefreshOwnedToolState();
		return;
	}

	// AXE -> mining; MINING / MALLET / HANDS -> axe. (In HANDS the selected cell holds a non-tool, so axe comes first.)
	const bool bWantAxe = (HeldMode != EExoHeldMode::Axe);
	if (bWantAxe)
	{
		if (bHasAxe)
		{
			SelectHotbarItem(FName(TEXT("tool_axe")), true);
		}
		else
		{
			if (PC)
			{
				PC->ShowToast(EXOLOC("Нужен топор", "Need an axe"), 1.4f);
			}
			RefreshOwnedToolState();
		}
		return;
	}
	if (bHasMining)
	{
		if (const TCHAR* MiningItem = FExoMiningTools::ItemIdForTool(BestMining))
		{
			SelectHotbarItem(FName(MiningItem), true);
		}
	}
	else
	{
		if (PC)
		{
			PC->ShowToast(EXOLOC("Нужна кирка или бур", "Need a pickaxe or drill"), 1.4f);
		}
		RefreshOwnedToolState();
	}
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
	// Explicit QA/debug selection (ExoTool console command / Blueprint / CycleTool): forces MINING with this spec
	// index regardless of the hotbar (bToolDebugOverride) until Q / R is pressed or the selected hotbar cell changes.
	SetDebugMiningOverride(NewIndex, true);
}

void AExoPlayerCharacter::CycleTool()
{
	// Raw spec cycle over all mining specs (Blueprint / legacy debug helper); the Q key (CycleToolPressed) cycles
	// owned tool kinds through the hotbar selection instead.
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
	return FString(HeldModeLabel(HeldMode));
}

const TCHAR* AExoPlayerCharacter::HeldModeLabel(EExoHeldMode Mode)
{
	switch (Mode)
	{
	case EExoHeldMode::Axe:    return TEXT("AXE");
	case EExoHeldMode::Mining: return TEXT("MINER");
	case EExoHeldMode::Mallet: return TEXT("MALLET");
	case EExoHeldMode::Hands:
	default:                   return TEXT("HANDS");
	}
}

void AExoPlayerCharacter::SetAxeMode(bool bEnabled)
{
	// Stage 5.2: SetAxeMode(false) is the explicit QA override (forces MINING with the best owned pickaxe/drill, or
	// the current spec index when none is owned, regardless of the hotbar). SetAxeMode(true) drops the override and
	// puts the axe in hand through the hotbar when it is owned.
	if (!bEnabled)
	{
		const int32 BestMining = GetBestOwnedMiningToolIndex();
		const int32 Index = (BestMining != INDEX_NONE) ? BestMining : FMath::Clamp(ToolIndex, 0, FExoMiningTools::NumTools() - 1);
		SetDebugMiningOverride(Index, true);
		return;
	}
	bToolDebugOverride = false;
	if (OwnsAxe() && SelectHotbarItem(FName(TEXT("tool_axe")), true))
	{
		return;
	}
	RefreshOwnedToolState();
}

// ============================================================================ Owned tool selection (Stage 5.1)

bool AExoPlayerCharacter::OwnsAxe() const
{
	return PlayerOwnsItem(FName(TEXT("tool_axe")));
}

bool AExoPlayerCharacter::OwnsMallet() const
{
	return PlayerOwnsItem(FName(TEXT("tool_mallet")));
}

bool AExoPlayerCharacter::OwnsMiningToolIndex(int32 Index) const
{
	const TCHAR* ItemId = FExoMiningTools::ItemIdForTool(Index);
	return ItemId != nullptr && PlayerOwnsItem(FName(ItemId));
}

int32 AExoPlayerCharacter::GetBestOwnedMiningToolIndex() const
{
	// Fastest owned mining tool = highest spec Power (lower MiningTime): drills 0..3 over the pickaxe (4).
	// Ties keep the lower index, so the mapping is deterministic.
	int32 BestIndex = INDEX_NONE;
	float BestPower = -1.0f;
	for (int32 Index = 0; Index < FExoMiningTools::NumTools(); ++Index)
	{
		if (!OwnsMiningToolIndex(Index))
		{
			continue;
		}
		const float Power = FExoMiningTools::Get(Index).Power;
		if (Power > BestPower + 1.0e-4f)
		{
			BestPower = Power;
			BestIndex = Index;
		}
	}
	return BestIndex;
}

EExoHeldMode AExoPlayerCharacter::ResolveHeldModeForItem(FName ItemId, int32& OutMiningToolIndex)
{
	OutMiningToolIndex = INDEX_NONE;
	if (ItemId.IsNone())
	{
		return EExoHeldMode::Hands;
	}
	if (ItemId == FName(TEXT("tool_axe")))
	{
		return EExoHeldMode::Axe;
	}
	if (ItemId == FName(TEXT("tool_mallet")))
	{
		return EExoHeldMode::Mallet;
	}
	const int32 ToolIndexForItem = FExoMiningTools::ToolIndexForItem(ItemId);
	if (ToolIndexForItem != INDEX_NONE)
	{
		OutMiningToolIndex = ToolIndexForItem;
		return EExoHeldMode::Mining;
	}
	// Any other item (resources, components, food, blocks...) or an empty / pinned-block cell: bare hands.
	return EExoHeldMode::Hands;
}

FName AExoPlayerCharacter::GetNextOwnedToolItemForCycle(FName CurrentItemId, bool bOwnsAxe, int32 BestOwnedMiningToolIndex, bool bOwnsMallet)
{
	// Ordered owned tool kinds: Axe -> best owned mining tool (pickaxe or owned drill) -> Mallet. Only owned tools participate.
	FName Owned[3];
	int32 NumOwned = 0;
	if (bOwnsAxe)
	{
		Owned[NumOwned++] = FName(TEXT("tool_axe"));
	}
	if (const TCHAR* MiningItem = FExoMiningTools::ItemIdForTool(BestOwnedMiningToolIndex))
	{
		Owned[NumOwned++] = FName(MiningItem);
	}
	if (bOwnsMallet)
	{
		Owned[NumOwned++] = FName(TEXT("tool_mallet"));
	}
	if (NumOwned == 0)
	{
		return NAME_None;
	}
	for (int32 I = 0; I < NumOwned; ++I)
	{
		if (Owned[I] == CurrentItemId)
		{
			return Owned[(I + 1) % NumOwned];
		}
	}
	// Current item is not an owned tool (hands / non-tool item): start at the first owned kind.
	return Owned[0];
}

FString AExoPlayerCharacter::GetHeldToolName() const
{
	switch (HeldMode)
	{
	case EExoHeldMode::Axe:
		return ExoItems::DisplayName(FName(TEXT("tool_axe")));
	case EExoHeldMode::Mallet:
		return ExoItems::DisplayName(FName(TEXT("tool_mallet")));
	case EExoHeldMode::Mining:
		if (const TCHAR* ItemId = FExoMiningTools::ItemIdForTool(ToolIndex))
		{
			return ExoItems::DisplayName(FName(ItemId));
		}
		return FString();
	case EExoHeldMode::Hands:
	default:
		return EXOLOC("Руки", "Hands");
	}
}

void AExoPlayerCharacter::ShowHeldToolToast() const
{
	if (!IsLocallyControlled())
	{
		return;
	}
	if (AExoPlayerController* PC = GetExoController())
	{
		PC->ShowToast(FString::Printf(TEXT("%s: %s"), *GetAxeModeName(), *GetHeldToolName()), 1.5f);
	}
}

void AExoPlayerCharacter::ApplyHeldMode(EExoHeldMode NewMode, int32 MiningToolIndex, bool bShowToast)
{
	if (NewMode == EExoHeldMode::Mining)
	{
		if (MiningToolIndex < 0 || MiningToolIndex >= FExoMiningTools::NumTools())
		{
			MiningToolIndex = FExoMiningTools::PickaxeToolIndex;
		}
	}

	// Keep the compatibility flags consistent even when no transition is needed.
	const bool bSameMode = (HeldMode == NewMode) && (NewMode != EExoHeldMode::Mining || ToolIndex == MiningToolIndex);
	bAxeMode = (NewMode == EExoHeldMode::Axe || NewMode == EExoHeldMode::Hands);
	bHandMode = (NewMode == EExoHeldMode::Hands);
	// Stage 5.2: while the mallet is in hand the shared swing envelope runs at the shorter mallet cadence
	// (0.30 s swing + 0.06 s cooldown) so held LMB builds fast; all other modes keep the original axe tuning.
	SetMalletCadence(NewMode == EExoHeldMode::Mallet);
	if (bSameMode)
	{
		return;
	}

	HeldMode = NewMode;
	if (NewMode == EExoHeldMode::Mining)
	{
		ToolIndex = MiningToolIndex;
	}

	// Mode changed: drop every stale action from the previous mode (held LMB action, swing in flight, mining charge,
	// aim targets) so nothing leaks across tools (e.g. an axe swing cannot land after switching to a drill).
	bAxeHeld = false;
	bMiningHeld = false;
	bAxeSwinging = false;
	bAxeHitApplied = false;
	AxeSwingTimer = 0.0f;
	AxeTarget = FExoAxeTarget();
	ResetMiningState(false);
	ToolKick = 0.0f;
	// RMB dismantle needs a fresh press after any mode change: an RMB held across the switch (e.g. the button that
	// just exited build mode) is not treated as a dismantle press until it has been released once.
	bRmbHoldActive = false;
	bRmbWasHeld = true;
	if (NewMode == EExoHeldMode::Mining)
	{
		MiningCooldownRemaining = FMath::Min(MiningCooldownRemaining, FExoMiningTools::Get(ToolIndex).CooldownSeconds);
		ToolKick = 0.35f;
	}
	if (NewMode == EExoHeldMode::Mallet)
	{
		// A leftover axe cooldown must not delay the first mallet hit / dismantle beyond the short mallet cooldown.
		AxeCooldownRemaining = FMath::Min(AxeCooldownRemaining, AxeCooldownSeconds);
	}
	ApplyToolMeshForMode();

	if (bShowToast)
	{
		ShowHeldToolToast();
	}
	if (IsLocallyControlled())
	{
		UE_LOG(LogExoMining, Verbose, TEXT("%s switched to %s mode (%s)."), *GetName(), *GetAxeModeName(), *GetHeldToolName());
	}
}

void AExoPlayerCharacter::EnterHandMode(bool bShowToast)
{
	// HANDS mode: bAxeMode stays true so the axe update (tree/shrub trace + swing envelope) drives hand chopping;
	// UpdateMining is ticked as well for loose Soil/Sand digging (pickaxe dig op at x0.55).
	ApplyHeldMode(EExoHeldMode::Hands, INDEX_NONE, bShowToast);
}

void AExoPlayerCharacter::SetDebugMiningOverride(int32 InToolIndex, bool bShowToast)
{
	if (InToolIndex < 0 || InToolIndex >= FExoMiningTools::NumTools())
	{
		return;
	}
	bToolDebugOverride = true;
	// Remember the current hotbar cell so the override survives until the player actually selects another cell.
	if (const AExoPlayerController* PC = GetExoController())
	{
		if (const UExoInventoryComponent* Inv = PC->GetInventory())
		{
			LastSelectedHotbar = Inv->GetSelectedHotbar();
		}
	}
	ApplyHeldMode(EExoHeldMode::Mining, InToolIndex, bShowToast);
}

void AExoPlayerCharacter::RefreshOwnedToolState()
{
	const AExoPlayerController* PC = GetExoController();
	const UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	if (!Inv || Inv->GetSlots().Num() == 0)
	{
		return; // inventory missing or not replicated yet: keep the current action
	}

	// Stage 5.2: the action follows the item in hand = selected hotbar stack. Selecting another cell (1-8 / wheel)
	// is an explicit item choice: the QA ExoTool override ends and the new item's action applies immediately.
	const int32 SelectedHotbar = Inv->GetSelectedHotbar();
	if (SelectedHotbar != LastSelectedHotbar)
	{
		LastSelectedHotbar = SelectedHotbar;
		bToolDebugOverride = false;
	}

	if (bToolDebugOverride)
	{
		// Explicit QA selection (ExoTool / SetToolIndex / SetAxeMode(false)): force MINING with ToolIndex.
		ApplyHeldMode(EExoHeldMode::Mining, ToolIndex, false);
		return;
	}

	const FExoItemStack Stack = Inv->GetSelectedHotbarStack();
	const FName ItemId = Stack.IsEmpty() ? NAME_None : Stack.ItemId;
	int32 MiningIndex = INDEX_NONE;
	EExoHeldMode NewMode = ResolveHeldModeForItem(ItemId, MiningIndex);
	if (NewMode == EExoHeldMode::Mining && MiningIndex == INDEX_NONE)
	{
		NewMode = EExoHeldMode::Hands; // defensive: never stay in MINING without a spec
	}
	ApplyHeldMode(NewMode, MiningIndex, false);
}

bool AExoPlayerCharacter::SelectHotbarItem(FName ItemId, bool bShowToast)
{
	AExoPlayerController* PC = GetExoController();
	UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	if (!Inv || ItemId.IsNone() || Inv->GetSlots().Num() == 0)
	{
		return false;
	}
	const int32 Slot = Inv->FindSlotWithItem(ItemId);
	if (Slot == INDEX_NONE)
	{
		return false; // not owned: never select a tool the player does not have
	}
	const int32 NumCells = UExoInventoryComponent::NumHotbar;
	const int32 CurCell = FMath::Clamp(Inv->GetSelectedHotbar(), 0, NumCells - 1);
	int32 Cell = INDEX_NONE;
	for (int32 I = 0; I < NumCells; ++I)
	{
		if (Inv->GetHotbarSlot(I) == Slot)
		{
			Cell = I;
			break;
		}
	}

	if (Cell == INDEX_NONE)
	{
		// The tool sits in the inventory but has no hotbar cell yet: bind it to the currently selected cell and keep
		// that cell selected. Authority applies immediately; clients get the replicated binding on a later Tick.
		Inv->RequestAssignHotbar(CurCell, Slot);
		Inv->RequestSelectHotbar(CurCell);
	}
	else if (Cell != CurCell)
	{
		// Switch the selected hotbar cell (authority: immediate; client: optimistic local preview + reliable RPC).
		Inv->PreviewSelectHotbar(Cell);
	}

	// Derive the action right away where the local selection is already up to date (host / standalone, optimistic client).
	RefreshOwnedToolState();
	if (bShowToast)
	{
		// If the local selection has not updated yet (client waiting for the replicated binding), describe the
		// requested tool instead of the stale one.
		const FString WantedName = ExoItems::DisplayName(ItemId);
		if (GetHeldToolName() == WantedName)
		{
			ShowHeldToolToast();
		}
		else if (IsLocallyControlled())
		{
			int32 MiningIndex = INDEX_NONE;
			const EExoHeldMode WantedMode = ResolveHeldModeForItem(ItemId, MiningIndex);
			PC->ShowToast(FString::Printf(TEXT("%s: %s"), HeldModeLabel(WantedMode), *WantedName), 1.5f);
		}
	}
	return true;
}

bool AExoPlayerCharacter::IsBuildModeActive() const
{
	const AExoPlayerController* PC = GetExoController();
	const UExoBuildComponent* Build = PC ? PC->GetBuildSystem() : nullptr;
	return Build && Build->IsInBuildMode();
}

bool AExoPlayerCharacter::TryStartMalletHit()
{
	if (HeldMode != EExoHeldMode::Mallet || bAxeSwinging || AxeCooldownRemaining > 0.0f || bMovementFrozen || !CanProcessInput())
	{
		return false;
	}
	// Mallet swing feedback plays even on a whiff; the hit itself only fires for an incomplete placed block in reach
	// (UExoBuildComponent::TryMalletHit additionally requires tool_mallet to be the selected hotbar item).
	if (!StartMalletSwing())
	{
		return false;
	}
	AExoPlayerController* PC = GetExoController();
	UExoBuildComponent* BuildSystem = PC ? PC->GetBuildSystem() : nullptr;
	if (PC && BuildSystem && !BuildSystem->IsInBuildMode() && BuildSystem->TryMalletHit(PC))
	{
		ToolKick = 1.0f;
		return true;
	}
	return false;
}

void AExoPlayerCharacter::AdvanceSwingEnvelope(float DeltaSeconds)
{
	if (!bAxeSwinging)
	{
		return;
	}
	AxeSwingTimer += DeltaSeconds;
	if (!bAxeHitApplied && AxeSwingTimer >= AxeHitTime)
	{
		// Axe / hand swings only: the mallet sets bAxeHitApplied = true so it can never land an axe hit here.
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

void AExoPlayerCharacter::SetMalletCadence(bool bEnable)
{
	if (bEnable == bMalletCadenceActive)
	{
		return;
	}
	if (bEnable)
	{
		// Remember the designer / axe tuning and switch the shared swing envelope to the brisk mallet cadence.
		SavedAxeSwingDuration = AxeSwingDuration;
		SavedAxeHitTime = AxeHitTime;
		SavedAxeCooldownSeconds = AxeCooldownSeconds;
		AxeSwingDuration = GMalletSwingSeconds;
		AxeHitTime = GMalletSwingHitSeconds;
		AxeCooldownSeconds = GMalletCooldownSeconds;
		AxeCooldownRemaining = FMath::Clamp(AxeCooldownRemaining, 0.0f, GMalletCooldownSeconds);
		bMalletCadenceActive = true;
	}
	else
	{
		AxeSwingDuration = SavedAxeSwingDuration;
		AxeHitTime = SavedAxeHitTime;
		AxeCooldownSeconds = SavedAxeCooldownSeconds;
		bMalletCadenceActive = false;
	}
}

void AExoPlayerCharacter::UpdateMallet(float DeltaSeconds)
{
	// Stage 5.2: MALLET mode (tool_mallet in hand) — LMB held builds continuously (one mallet hit per ~0.36 s cycle),
	// RMB pressed/held dismantles the aimed block (any progress) immediately and repeats every ~0.40 s.
	// No tree/shrub trace (AxeTarget stays empty so the HUD tree prompt and progress bar never show), no digging,
	// no "need a pickaxe" hints.
	AxeTarget = FExoAxeTarget();
	if (bHasMiningTarget || bTargetMineable || MiningProgress > 0.0f)
	{
		ResetMiningState(false);
	}
	AExoPlayerController* PC = GetExoController();
	const bool bCanAct = IsLocallyControlled() && PC && !PC->IsMenuOpen() && !bDeadState && !bMovementFrozen
		&& !IsBuildModeActive() && CanProcessInput();
	if (!bCanAct)
	{
		// Menu opened / world frozen / dead / build mode: drop every held action and any swing in flight silently.
		if (bAxeHeld || bAxeSwinging || bAxeHitApplied)
		{
			ResetAxeState();
		}
		bMiningHeld = false;
		bRmbHoldActive = false;
		// Latch the live RMB state so a button held across this gap (e.g. RMB that exited build mode) never counts as a press.
		bRmbWasHeld = PC ? PC->IsInputKeyDown(EKeys::RightMouseButton) : false;
		return;
	}

	// 1) Advance the active swing envelope (never lands an axe hit: bAxeHitApplied is true for mallet swings).
	AdvanceSwingEnvelope(DeltaSeconds);

	// 2) Live key state (robust even if a release event was missed while UI / mode changed).
	const bool bLmbDown = PC->IsInputKeyDown(EKeys::LeftMouseButton);
	const bool bRmbDown = PC->IsInputKeyDown(EKeys::RightMouseButton);
	const double Now = FPlatformTime::Seconds();

	// RMB: rising edge starts a dismantle (due immediately), holding repeats every GMalletDismantleSeconds.
	// Only polled here (no pressed-handler path), gated by the shared swing + cooldown, so one press can remove at
	// most one block and one frame never sends two RemoveBlock requests.
	if (!bRmbDown)
	{
		bRmbHoldActive = false;
	}
	else if (!bRmbHoldActive && !bRmbWasHeld)
	{
		bRmbHoldActive = true;
		LastMalletDismantleTime = -1000.0; // due immediately; the swing/cooldown below still gates the actual request
	}
	bRmbWasHeld = bRmbDown;

	// LMB: drop the armed hold as soon as the button is up; MinePressed arms bAxeHeld, live key state keeps it alive.
	if (!bLmbDown)
	{
		bAxeHeld = false;
	}
	const bool bLmbHeld = bAxeHeld || bLmbDown;

	// 3) RMB: dismantle the aimed placed block (frame / partial / complete) when the swing and cooldown are free.
	bool bSwingUsedByDismantle = false;
	if (bRmbHoldActive && !bAxeSwinging && AxeCooldownRemaining <= 0.0f
		&& (Now - LastMalletDismantleTime) >= static_cast<double>(GMalletDismantleSeconds))
	{
		if (StartMalletSwing())
		{
			LastMalletDismantleTime = Now;
			bSwingUsedByDismantle = true;
			UExoBuildComponent* BuildSystem = PC->GetBuildSystem();
			if (BuildSystem && !BuildSystem->IsInBuildMode() && BuildSystem->TryMalletDismantle(PC))
			{
				ToolKick = 1.0f;
			}
		}
	}

	// 4) LMB: continuous building. The pressed handler lands the first hit immediately (TryStartMalletHit); every
	//    subsequent free swing + cooldown cycle (~0.36 s) lands exactly one more UpgradeBlock hit while LMB is held.
	if (!bSwingUsedByDismantle && bLmbHeld && !bAxeSwinging && AxeCooldownRemaining <= 0.0f)
	{
		TryStartMalletHit();
	}
}

void AExoPlayerCharacter::ApplyToolMeshForMode()
{
	// Stage 5.1: the first-person viewmodel shows the actually selected item / pinned block / build-mode blueprint
	// (priority build block > pinned block > selected hotbar item > bare hand), no longer the axe/mining mode proxy.
	// UExoCharacterVisuals re-evaluates the held mesh immediately; mode switches only cancel the other action state.
	if (CharacterVisuals)
	{
		CharacterVisuals->RefreshHeldVisual();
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

	// Stage 5.2/5.4: dead or seated (pilot seat) state - no input, no movement, no mining/axe/mallet updates; only the
	// camera settles (seated: down to the crouched eye height at the seat).
	if (bDeadState || bSeatedState)
	{
		if (UCharacterMovementComponent* Move = GetCharacterMovement())
		{
			Move->StopMovementImmediately();
		}
		UpdateCameraHeight(DeltaSeconds);
		return;
	}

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
		// Stage 5.2: derive the held action from the item in hand (selected hotbar stack) every frame; silent.
		RefreshOwnedToolState();
		if (IsBuildModeActive())
		{
			// Build mode: LMB places / RMB exits through the build component + HUD. No chop / dig / mallet actions and
			// no tree or terrain targets, so HUD chop/mine prompts and progress bars never show while building.
			bAxeHeld = false;
			bMiningHeld = false;
			bRmbHoldActive = false;
			// Latch the live RMB state so the button that exits build mode never counts as a dismantle press in MALLET mode.
			if (const AExoPlayerController* InputPC = GetExoController())
			{
				bRmbWasHeld = InputPC->IsInputKeyDown(EKeys::RightMouseButton);
			}
			if (bAxeSwinging || bAxeHitApplied || AxeTarget.bHit)
			{
				ResetAxeState();
			}
			if (bHasMiningTarget || bTargetMineable || MiningProgress > 0.0f)
			{
				ResetMiningState(false);
			}
		}
		else if (HeldMode == EExoHeldMode::Mallet)
		{
			// MALLET: mallet swing + repeated block hits only (no tree trace, no digging).
			UpdateMallet(DeltaSeconds);
		}
		else if (HeldMode == EExoHeldMode::Mining)
		{
			// MINING: pickaxe / drill in hand digs every mineable material with its own spec.
			UpdateMining(DeltaSeconds);
		}
		else
		{
			// AXE / HANDS: UpdateAxe refreshes AxeTarget and drives the chop swing (34 axe / 10 hands); UpdateMining
			// then digs loose Soil/Sand only when no tree/shrub is under the crosshair (tree target has priority).
			UpdateAxe(DeltaSeconds);
			UpdateMining(DeltaSeconds);
		}
		UpdateToolVisual(DeltaSeconds);
	}

	// Stage 5.1: third-person remote body (all non-owning clients; also drives the QA third-person camera).
	if (CharacterVisuals)
	{
		CharacterVisuals->UpdateRemoteBody(DeltaSeconds);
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
	// Stage 5.2: the kill-plane respawn clears a pending death state as well (otherwise the pawn would stay frozen).
	const bool bWasDead = bDeadState;
	bDeadState = false;
	ResetWaterState(true);
	ResetMiningState(false);
	bMiningHeld = false;
	ResetAxeState();
	bRespawnPending = false;

	SetActorLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
	if (bWasDead)
	{
		if (UCharacterMovementComponent* Move = GetCharacterMovement())
		{
			if (!bMovementFrozen)
			{
				Move->SetMovementMode(MOVE_Falling);
			}
		}
		if (AExoPlayerController* PC = GetExoController())
		{
			PC->HandleKillPlaneRespawn();
		}
	}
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

	// Stage 5.2: UpdateMining is ticked in MINING (selected pickaxe/drill), AXE (selected tool_axe) and HANDS (any
	// other selected item / empty cell) modes. The rules follow the item in hand:
	//  - MINING: every mineable material, dig spec = held tool's spec index, speed from its Power (pickaxe 0.625 =
	//    1.6x base mining time; drills 1.0..1.6), radius / cooldown from the spec;
	//  - AXE: loose ground only (Soil, Sand) with the pickaxe dig op (index 4, 110 cm sphere) at x0.60 speed, and only
	//    when no tree/shrub is under the crosshair (the axe chops those with UpdateAxe);
	//  - HANDS: loose ground only with the same pickaxe dig op at x0.55 speed, same tree priority.
	// Stone, ores and all other non-loose materials make no progress in AXE / HANDS and show a throttled hint.
	const bool bLooseRules = (HeldMode == EExoHeldMode::Axe || HeldMode == EExoHeldMode::Hands);
	const int32 DigToolIndex = bLooseRules ? FExoMiningTools::PickaxeToolIndex : ToolIndex;
	const float LooseSpeedMul = (HeldMode == EExoHeldMode::Axe) ? GAxeDigSpeedMul : GHandMiningSpeedMul;

	// 1) Refresh the aim target every frame (even without LMB) so the HUD can show material and hardness.
	FHitResult Hit;
	EExoMaterial Material = EExoMaterial::Air;
	const bool bHit = ComputeMiningTarget(Hit, Material);
	bool bToolMineable = false;
	if (bHit)
	{
		bHasMiningTarget = true;
		MiningTargetPoint = Hit.ImpactPoint;
		MiningTargetNormal = Hit.ImpactNormal;
		MiningTargetMaterial = Material;
		MiningProbePoint = Hit.ImpactPoint - Hit.ImpactNormal * MiningProbeDepthCm;
		bToolMineable = Material != EExoMaterial::Air && Material != EExoMaterial::Count && FExoMaterialRegistry::IsMineable(Material);
		if (bLooseRules)
		{
			// AXE / HANDS (or the bare-hand ExoTool case): loose ground only, never while a tree/shrub is aimed at.
			bTargetMineable = bToolMineable && !AxeTarget.bHit && IsLooseHandMaterial(Material);
		}
		else
		{
			bTargetMineable = bToolMineable;
		}
	}
	else
	{
		bHasMiningTarget = false;
		bTargetMineable = false;
		MiningTargetMaterial = EExoMaterial::Air;
	}

	if (!bTargetMineable)
	{
		// Axe / bare hands on stone or ore (a material that needs a pickaxe or drill) with LMB held: explain why
		// nothing happens (same 2 s throttle for both AXE and HANDS).
		if (bLooseRules && bMiningHeld && bHit && bToolMineable && !IsLooseHandMaterial(Material) && !AxeTarget.bHit)
		{
			const double Now = FPlatformTime::Seconds();
			if (Now - LastHandDigHintTime >= 2.0)
			{
				LastHandDigHintTime = Now;
				PC->ShowToast(EXOLOC("Нужна кирка или бур", "Need a pickaxe or drill"), 1.6f);
			}
		}
		ResetMiningState(true);
		return;
	}

	// 2) Retarget detection: a different hit point (> 25 cm), material or tool drops the charge.
	const bool bTargetChanged = !bHasProgressTarget
		|| FVector::DistSquared(MiningTargetPoint, ProgressTargetPoint) > FMath::Square(MiningRetargetDistanceCm)
		|| MiningTargetMaterial != ProgressMaterial
		|| DigToolIndex != ProgressToolIndex;
	if (bTargetChanged)
	{
		MiningProgress = 0.0f;
		bHasProgressTarget = true;
		ProgressTargetPoint = MiningTargetPoint;
		ProgressMaterial = MiningTargetMaterial;
		ProgressToolIndex = DigToolIndex;
		MiningTimeNeeded = FExoMiningTools::ComputeMiningTimeSeconds(MiningTargetMaterial, DigToolIndex);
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
	//    Stage 5.2: MINING speed comes from the dig spec (pickaxe Power 0.625 = x1.6 base time; drills 1.0..1.6);
	//    AXE / HANDS dig loose materials at x0.60 / x0.55 on top of the pickaxe spec.
	if (MiningTimeNeeded > 0.0f && MiningTimeNeeded < 1.0e8f)
	{
		const float SpeedMul = bLooseRules ? LooseSpeedMul : 1.0f;
		MiningProgress += DeltaSeconds / MiningTimeNeeded * SpeedMul;
	}

	if (MiningProgress >= 1.0f)
	{
		const FExoToolSpec& Tool = FExoMiningTools::Get(DigToolIndex);
		const FExoDigOp Op = FExoMiningTools::MakeDigOp(DigToolIndex, MiningTargetPoint, MiningTargetNormal, LocalSeed, 0);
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
	// Only AXE (tool_axe) and HANDS (non-tool item) run the tree/shrub trace and chop swing; MINING and MALLET never do.
	if (!bAxeMode)
	{
		AxeTarget = FExoAxeTarget();
		return;
	}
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

	// 2) Advance an active swing; the hit request fires exactly once at AxeHitTime (never for a mallet swing).
	AdvanceSwingEnvelope(DeltaSeconds);

	// 3) Holding LMB chains swings: swing 0.52 s + cooldown 0.12 s = 0.64 s per hit.
	if (!bAxeSwinging && bAxeHeld && AxeCooldownRemaining <= 0.0f)
	{
		StartAxeSwing();
	}
}

bool AExoPlayerCharacter::StartAxeSwing()
{
	// Only AXE and HANDS modes swing the axe / bare hand (bAxeMode is true exactly for those two modes).
	if (!bAxeMode || HeldMode == EExoHeldMode::Mallet || bAxeSwinging || AxeCooldownRemaining > 0.0f || bMovementFrozen)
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
	// Stage 5.2: the mallet swing exists only in MALLET mode (tool_mallet in hand). bAxeHitApplied = true so the
	// envelope never lands an axe hit (UpdateMallet advances it; PerformAxeHit is never called for the mallet).
	if (HeldMode != EExoHeldMode::Mallet || bAxeSwinging || AxeCooldownRemaining > 0.0f || bMovementFrozen || !CanProcessInput())
	{
		return false;
	}
	bAxeSwinging = true;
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
	// Stage 5.2: 34 with tool_axe in hand (AXE), 10 with bare hands (HANDS), 8 with any other held tool (pickaxe,
	// drill or mallet in hand).
	float Raw = GAxeDamageOtherTool;
	switch (HeldMode)
	{
	case EExoHeldMode::Axe:
		Raw = GAxeDamageWithAxe;
		break;
	case EExoHeldMode::Hands:
		Raw = GAxeDamageHands;
		break;
	case EExoHeldMode::Mining:
	case EExoHeldMode::Mallet:
	default:
		Raw = GAxeDamageOtherTool;
		break;
	}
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
	// Stage 5.1: first-person viewmodel (selected tool / item / block blueprint / bare hand) with swing, mining
	// vibration, drill recoil and walk bob. Implemented by UExoCharacterVisuals::UpdateHeldVisual.
	if (CharacterVisuals)
	{
		CharacterVisuals->UpdateHeldVisual(DeltaSeconds);
	}
}
