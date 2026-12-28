// ExoWorld Stage 4 — per-player building mode (ghost preview, grid snapping, placement/upgrade requests) (Agent CORE).
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoBuildBlockActor.h"
#include "Stage4/ExoBuildingRegistry.h"
#include "Stage4/ExoBuildingSubsystem.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "UI/ExoLocalization.h"
#include "World/ExoChunkSubsystem.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"

namespace
{
	const TCHAR* GBuildCubeMeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* GBuildBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	constexpr float GBuildGhostScaleFactor = 0.97f;
	constexpr float GBuildFallbackAheadCm = 400.0f;
	constexpr float GBuildServerReachCm = 800.0f;
	constexpr float GBuildUpgradeReachCm = 350.0f;
	constexpr float GBuildEyeHeightCm = 60.0f;

	FLinearColor GhostColorValid() { return FLinearColor(0.20f, 0.86f, 0.36f, 1.0f); }
	FLinearColor GhostColorInvalid() { return FLinearColor(0.95f, 0.22f, 0.18f, 1.0f); }
}

UExoBuildComponent::UExoBuildComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	SetIsReplicatedByDefault(true);
	GridCm = GridLargeCm;
	bHorizontalSnap = true;
	PreviewYawDeg = 0.0f;
	SelectedBlockId = NAME_None;
}

void UExoBuildComponent::BeginPlay()
{
	Super::BeginPlay();
}

void UExoBuildComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	DestroyGhost();
	Super::EndPlay(EndPlayReason);
}

AExoPlayerController* UExoBuildComponent::GetOwnerController() const
{
	return Cast<AExoPlayerController>(GetOwner());
}

void UExoBuildComponent::BroadcastStateChanged()
{
	OnBuildStateChanged.Broadcast();
}

void UExoBuildComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !PC->IsLocalController() || !bBuildMode)
	{
		return;
	}
	RefreshPreview();
}

// ============================================================================ ghost

void UExoBuildComponent::EnsureGhost()
{
	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !PC->GetWorld())
	{
		return;
	}
	if (GhostMesh && GhostMesh->IsRegistered())
	{
		return;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, GBuildCubeMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	GhostMesh = NewObject<UStaticMeshComponent>(PC, NAME_None, RF_Transient);
	GhostMesh->SetMobility(EComponentMobility::Movable);
	GhostMesh->SetStaticMesh(CubeMesh);
	GhostMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	GhostMesh->SetGenerateOverlapEvents(false);
	GhostMesh->SetCastShadow(false);
	GhostMesh->SetCanEverAffectNavigation(false);
	GhostMesh->SetVisibility(false);
	GhostMesh->RegisterComponent();

	if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GBuildBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
	{
		GhostMID = UMaterialInstanceDynamic::Create(Base, GhostMesh);
		if (GhostMID)
		{
			GhostMID->SetVectorParameterValue(FName(TEXT("Color")), GhostColorInvalid());
			GhostMesh->SetMaterial(0, GhostMID);
		}
	}
}

void UExoBuildComponent::DestroyGhost()
{
	if (GhostMesh)
	{
		if (GhostMesh->IsRegistered())
		{
			GhostMesh->DestroyComponent();
		}
		GhostMesh = nullptr;
	}
	GhostMID = nullptr;
}

void UExoBuildComponent::UpdateGhostTransform()
{
	if (!GhostMesh)
	{
		return;
	}
	const FExoBuildBlockDef* Def = ExoBuilding::Find(SelectedBlockId);
	const float Size = Def ? Def->SizeCm : 100.0f;
	GhostMesh->SetWorldLocationAndRotation(PreviewLocation, FRotator(0.0f, PreviewYawDeg, 0.0f));
	const float Scale = (Size / 100.0f) * GBuildGhostScaleFactor;
	GhostMesh->SetWorldScale3D(FVector(Scale));
	if (GhostMID)
	{
		GhostMID->SetVectorParameterValue(FName(TEXT("Color")), bPreviewValid ? GhostColorValid() : GhostColorInvalid());
	}
	if (!GhostMesh->IsVisible())
	{
		GhostMesh->SetVisibility(true);
	}
}

// ============================================================================ local build mode

void UExoBuildComponent::EnterBuildMode(FName BlockId)
{
	if (!ExoBuilding::Find(BlockId))
	{
		return;
	}
	AExoPlayerController* PC = GetOwnerController();
	if (PC && !PC->IsLocalController())
	{
		return;
	}
	SelectedBlockId = BlockId;
	bBuildMode = true;
	bPreviewValid = false;
	InvalidReason.Reset();
	PreviewYawDeg = 0.0f;
	EnsureGhost();
	RefreshPreview();
	BroadcastStateChanged();
}

void UExoBuildComponent::ExitBuildMode()
{
	if (!bBuildMode)
	{
		return;
	}
	bBuildMode = false;
	bPreviewValid = false;
	InvalidReason.Reset();
	DestroyGhost();
	BroadcastStateChanged();
}

void UExoBuildComponent::ToggleGridSize()
{
	SetGridSize(GridCm <= GridSmallCm + 1.0f ? GridLargeCm : GridSmallCm);
}

void UExoBuildComponent::SetGridSize(float InGridCm)
{
	if (!FMath::IsFinite(InGridCm) || InGridCm <= 0.0f)
	{
		return;
	}
	const float NewGrid = FMath::Abs(InGridCm - GridSmallCm) < FMath::Abs(InGridCm - GridLargeCm) ? GridSmallCm : GridLargeCm;
	if (FMath::IsNearlyEqual(GridCm, NewGrid))
	{
		return;
	}
	GridCm = NewGrid;
	if (bBuildMode)
	{
		RefreshPreview();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::ToggleHorizontalSnap()
{
	bHorizontalSnap = !bHorizontalSnap;
	if (bBuildMode)
	{
		RefreshPreview();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::RotateBlock(int32 Steps)
{
	float NewYaw = FMath::Fmod(PreviewYawDeg + 90.0f * static_cast<float>(Steps), 360.0f);
	if (NewYaw < 0.0f)
	{
		NewYaw += 360.0f;
	}
	PreviewYawDeg = NewYaw;
	if (bBuildMode)
	{
		UpdateGhostTransform();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::RefreshPreview()
{
	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !bBuildMode)
	{
		return;
	}
	const FExoBuildBlockDef* Def = ExoBuilding::Find(SelectedBlockId);
	APawn* Pawn = PC->GetPawn();
	UWorld* World = PC->GetWorld();
	if (!Def || !Pawn || !World)
	{
		bPreviewValid = false;
		InvalidReason = EXOLOC("Нет игрока", "No player");
		UpdateGhostTransform();
		return;
	}

	// ---- camera view
	FVector ViewLoc = FVector::ZeroVector;
	FRotator ViewRot = FRotator::ZeroRotator;
	PC->GetPlayerViewPoint(ViewLoc, ViewRot);
	if (ViewLoc.IsNearlyZero())
	{
		const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(Pawn);
		ViewLoc = Char ? Char->GetCameraLocation() : Pawn->GetActorLocation() + FVector(0.0, 0.0, GBuildEyeHeightCm);
		ViewRot = PC->GetControlRotation();
	}
	const FVector Dir = ViewRot.Vector();

	// ---- aim trace 700 cm vs world static (terrain + placed blocks)
	FHitResult Hit;
	FCollisionQueryParams Params(FName(TEXT("ExoBuildAim")), false, Pawn);
	const bool bHit = World->LineTraceSingleByObjectType(
		Hit, ViewLoc, ViewLoc + Dir * MaxPlaceDistanceCm, FCollisionObjectQueryParams(ECC_WorldStatic), Params);

	FVector HitLoc = FVector::ZeroVector;
	FVector HitNormal = FVector::UpVector;
	if (bHit && Hit.bBlockingHit)
	{
		HitLoc = Hit.ImpactPoint;
		HitNormal = Hit.ImpactNormal;
		if (!HitNormal.Normalize())
		{
			HitNormal = FVector::UpVector;
		}
	}
	else
	{
		// Fallback: terrain height 400 cm ahead horizontally.
		FVector Flat(Dir.X, Dir.Y, 0.0);
		if (!Flat.Normalize())
		{
			Flat = FVector::ForwardVector;
		}
		const float AheadX = static_cast<float>(ViewLoc.X + Flat.X * GBuildFallbackAheadCm);
		const float AheadY = static_cast<float>(ViewLoc.Y + Flat.Y * GBuildFallbackAheadCm);
		UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
		float GroundZ = static_cast<float>(ViewLoc.Z) - 150.0f;
		if (Chunks && Chunks->IsWorldInitialized())
		{
			GroundZ = Chunks->GetTerrainHeightCm(AheadX, AheadY);
		}
		HitLoc = FVector(AheadX, AheadY, GroundZ);
		HitNormal = FVector::UpVector;
	}

	// ---- candidate placement: rest the cube on the surface, then snap X/Y to the grid (min corner on the lattice).
	const float Size = Def->SizeCm;
	FVector Candidate = HitLoc + HitNormal * (Size * 0.5 + 0.5);
	if (bHorizontalSnap)
	{
		const double Grid = FMath::Max(1.0f, GridCm);
		const double HalfSize = Size * 0.5;
		Candidate.X = FMath::RoundToDouble((Candidate.X - HalfSize) / Grid) * Grid + HalfSize;
		Candidate.Y = FMath::RoundToDouble((Candidate.Y - HalfSize) / Grid) * Grid + HalfSize;
	}
	PreviewLocation = Candidate;

	// ---- validity: reach, overlap, cost
	InvalidReason.Reset();
	if (FVector::Dist(ViewLoc, PreviewLocation) > MaxPlaceDistanceCm)
	{
		InvalidReason = EXOLOC("Далеко", "Too far");
	}
	else
	{
		const FVector Half(Size * 0.5);
		const FBox Bounds(PreviewLocation - Half, PreviewLocation + Half);
		if (UExoBuildingSubsystem* Building = UExoBuildingSubsystem::Get(PC))
		{
			if (Building->OverlapsExisting(Bounds))
			{
				InvalidReason = EXOLOC("Занято", "Blocked");
			}
		}
		if (InvalidReason.IsEmpty())
		{
			const UExoInventoryComponent* Inventory = PC->GetInventory();
			if (!Inventory)
			{
				InvalidReason = EXOLOC("Недостаточно ресурсов", "Not enough resources");
			}
			else
			{
				for (const FExoCraftIngredient& Cost : Def->Cost)
				{
					if (!ExoItems::Find(Cost.ItemId) || Inventory->CountItem(Cost.ItemId) < Cost.Count)
					{
						InvalidReason = EXOLOC("Недостаточно ресурсов", "Not enough resources");
						break;
					}
				}
			}
		}
	}
	bPreviewValid = InvalidReason.IsEmpty();
	UpdateGhostTransform();
}

void UExoBuildComponent::ConfirmPlacement()
{
	if (!bBuildMode)
	{
		return;
	}
	AExoPlayerController* PC = GetOwnerController();
	if (!PC)
	{
		return;
	}
	RefreshPreview();
	if (!bPreviewValid)
	{
		return;
	}
	if (PC->HasAuthority())
	{
		ServerPlaceBlockInternal(SelectedBlockId, PreviewLocation, PreviewYawDeg);
	}
	else
	{
		Server_RequestPlaceBlock(SelectedBlockId, FVector_NetQuantize(PreviewLocation), PreviewYawDeg, GridCm);
	}
	RefreshPreview();
	BroadcastStateChanged();
}

void UExoBuildComponent::RequestUpgradeBlock(AExoBuildBlockActor* Block)
{
	if (!IsValid(Block))
	{
		return;
	}
	AExoPlayerController* PC = GetOwnerController();
	if (!PC)
	{
		return;
	}
	if (PC->HasAuthority())
	{
		ServerUpgradeBlockInternal(Block);
	}
	else
	{
		Server_RequestUpgradeBlock(Block);
	}
}

// ============================================================================ server RPCs + validation

void UExoBuildComponent::Server_RequestPlaceBlock_Implementation(FName BlockId, FVector_NetQuantize Location, float YawDeg, float InGridCm)
{
	ServerPlaceBlockInternal(BlockId, FVector(Location), YawDeg);
}

void UExoBuildComponent::ServerPlaceBlockInternal(FName BlockId, const FVector& Location, float YawDeg)
{
	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !PC->HasAuthority())
	{
		return;
	}
	const FExoBuildBlockDef* Def = ExoBuilding::Find(BlockId);
	if (!Def)
	{
		return;
	}
	const APawn* Pawn = PC->GetPawn();
	if (!Pawn)
	{
		return;
	}
	UExoBuildingSubsystem* Building = UExoBuildingSubsystem::Get(PC);
	UExoInventoryComponent* Inventory = PC->GetInventory();
	if (!Building || !Inventory)
	{
		return;
	}
	if (Location.ContainsNaN() || !FMath::IsFinite(YawDeg))
	{
		return;
	}

	const float Size = Def->SizeCm;
	const FVector Eye = Pawn->GetActorLocation() + FVector(0.0, 0.0, GBuildEyeHeightCm);
	if (FVector::Dist(Eye, Location) > GBuildServerReachCm + Size * 0.5f)
	{
		UE_LOG(LogExoWorld, Verbose, TEXT("Build: rejected out-of-reach placement of '%s' at (%.0f, %.0f, %.0f)."), *BlockId.ToString(), Location.X, Location.Y, Location.Z);
		return;
	}

	// Snap yaw to the nearest 90 degrees; the block size always comes from the registry.
	const float Yaw = FRotator::NormalizeAxis(FMath::RoundToFloat(YawDeg / 90.0f) * 90.0f);
	const FVector Half(Size * 0.5);
	const FBox Bounds(Location - Half, Location + Half);
	if (Building->OverlapsExisting(Bounds))
	{
		return;
	}

	// Cost validation (all-or-nothing check before any consumption).
	for (const FExoCraftIngredient& Cost : Def->Cost)
	{
		if (Cost.Count <= 0 || !ExoItems::Find(Cost.ItemId) || Inventory->CountItem(Cost.ItemId) < Cost.Count)
		{
			return;
		}
	}
	for (const FExoCraftIngredient& Cost : Def->Cost)
	{
		if (Cost.Count > 0 && !Inventory->ConsumeItem(Cost.ItemId, Cost.Count))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Build: cost consumption failed mid-placement for '%s'."), *BlockId.ToString());
			return;
		}
	}

	if (Building->SpawnBlockServer(BlockId, Location, Yaw, Size, 0))
	{
		Building->MarkDirty();
		UE_LOG(LogExoWorld, Verbose, TEXT("Build: placed '%s' at (%.0f, %.0f, %.0f) yaw %.0f."), *BlockId.ToString(), Location.X, Location.Y, Location.Z, Yaw);
	}
}

void UExoBuildComponent::Server_RequestUpgradeBlock_Implementation(AExoBuildBlockActor* Block)
{
	ServerUpgradeBlockInternal(Block);
}

void UExoBuildComponent::ServerUpgradeBlockInternal(AExoBuildBlockActor* Block)
{
	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !PC->HasAuthority() || !IsValid(Block) || Block->IsActorBeingDestroyed())
	{
		return;
	}
	if (Block->Stage >= 2)
	{
		return;
	}
	const APawn* Pawn = PC->GetPawn();
	if (!Pawn)
	{
		return;
	}
	const FVector Eye = Pawn->GetActorLocation() + FVector(0.0, 0.0, GBuildEyeHeightCm);
	if (FVector::Dist(Eye, Block->GetBlockCenter()) > GBuildUpgradeReachCm + Block->SizeCm * 0.5f)
	{
		return;
	}
	UExoBuildingSubsystem* Building = UExoBuildingSubsystem::Get(PC);
	if (!Building)
	{
		return;
	}
	if (Block->UpgradeStageServer())
	{
		Building->MarkDirty();
		UE_LOG(LogExoWorld, Verbose, TEXT("Build: upgraded block '%s' to stage %d."), *Block->BlockId.ToString(), Block->Stage);
	}
}
