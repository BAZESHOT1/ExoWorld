// ExoWorld Stage 5 — per-player construction build mode (ghost preview, lattice snapping, placement/mallet requests) (Agent GRID).
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConVisuals.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoGridSnap.h"
#include "Construction/ExoStructureOps.h"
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
	constexpr float GBuildFallbackAheadCm = 400.0f;
	constexpr float GBuildEyeFallbackCm = 68.0f;
	constexpr float GBuildStartupGraceCm = 60.0f;

	FIntVector SafeSize(const FIntVector& Size)
	{
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	FBox MakeBlockWorldBox(const FVector& OriginCm, const FQuat& Rotation, const FIntVector& SizeCells, double CellCm)
	{
		const FVector LocalMax(SizeCells.X * CellCm, SizeCells.Y * CellCm, SizeCells.Z * CellCm);
		FBox Box(ForceInit);
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector P(
				(Corner & 1) ? LocalMax.X : 0.0,
				(Corner & 2) ? LocalMax.Y : 0.0,
				(Corner & 4) ? LocalMax.Z : 0.0);
			Box += OriginCm + Rotation.RotateVector(P);
		}
		return Box;
	}

	bool ViewFromController(const AExoPlayerController* PC, FVector& OutLoc, FVector& OutDir)
	{
		if (!PC)
		{
			return false;
		}
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		PC->GetPlayerViewPoint(ViewLoc, ViewRot);
		if (ViewLoc.IsNearlyZero())
		{
			const APawn* Pawn = PC->GetPawn();
			if (!Pawn)
			{
				return false;
			}
			ViewLoc = Pawn->GetActorLocation() + FVector(0.0, 0.0, GBuildEyeFallbackCm);
			ViewRot = PC->GetControlRotation();
		}
		FVector Dir = ViewRot.Vector();
		if (!Dir.Normalize())
		{
			Dir = FVector::ForwardVector;
		}
		OutLoc = ViewLoc;
		OutDir = Dir;
		return true;
	}
}

UExoBuildComponent::UExoBuildComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	SetIsReplicatedByDefault(false);
	GridKind = 0;
	PreviewGridKind = 0;
	AlignMode = EExoBuildAlign::Surface;
	SnapMode = EExoBuildSnap::AutoFace;
	bHorizontalSnap = false;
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

float UExoBuildComponent::GetGridCm() const
{
	return ExoGrid::CellCm(PreviewGridKind);
}

float UExoBuildComponent::GetPreviewYawDeg() const
{
	float Yaw = FRotator(PreviewRotation).Yaw;
	if (Yaw < 0.0f)
	{
		Yaw += 360.0f;
	}
	return Yaw;
}

void UExoBuildComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !PC->IsLocalController())
	{
		return;
	}

	// ---- hotbar pinned-block activation: selecting a cell pinned to a block enters build mode for it; selecting a
	//      cell without a pin leaves build mode when it was entered from a hotbar pin (inventory "Choose" stays).
	if (UExoInventoryComponent* Inventory = PC->GetInventory())
	{
		const int32 SelectedCell = Inventory->GetSelectedHotbar();
		if (SelectedCell != LastHotbarIndex)
		{
			const bool bFirstPoll = (LastHotbarIndex == INDEX_NONE);
			LastHotbarIndex = SelectedCell;
			if (!bFirstPoll)
			{
				ExoBlocks::EnsureInit();
				const FName PinnedBlockId = Inventory->GetHotbarBlockId(SelectedCell);
				if (!PinnedBlockId.IsNone() && ExoBlocks::Find(PinnedBlockId))
				{
					if (!bBuildMode || SelectedBlockId != PinnedBlockId)
					{
						EnterBuildMode(PinnedBlockId);
						bBuildFromHotbar = true;
					}
					else
					{
						bBuildFromHotbar = true;
					}
				}
				else if (bBuildMode && bBuildFromHotbar)
				{
					ExitBuildMode();
				}
			}
		}
	}

	if (!bBuildMode)
	{
		if (GhostMesh && GhostMesh->IsVisible())
		{
			GhostMesh->SetVisibility(false);
		}
		return;
	}
	// Build mode may have been entered before the world/PC finished initialising (e.g. -ExecCmds at startup):
	// make sure the ghost component lives in the current world and carries the selected mesh.
	if (!IsValid(GhostActor) || !GhostMesh || !GhostMesh->IsRegistered() || GhostMesh->GetWorld() != PC->GetWorld())
	{
		EnsureGhost();
		LoadedGhostBlockId = NAME_None;
		GhostStaticMesh = nullptr;
	}
	if (LoadedGhostBlockId != SelectedBlockId || (GhostMesh && GhostMesh->GetStaticMesh() == nullptr))
	{
		ApplyGhostMesh();
	}
	RefreshPreview();
}

// ============================================================================ ghost preview

void UExoBuildComponent::EnsureGhost()
{
	AExoPlayerController* PC = GetOwnerController();
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (!PC || !World || !World->HasBegunPlay())
	{
		return;
	}
	if (IsValid(GhostActor) && GhostMesh && GhostMesh->IsRegistered() && GhostMesh->GetWorld() == World)
	{
		return;
	}
	// Recreate in the active world (a preview created before the map/world was running is discarded).
	if (IsValid(GhostActor))
	{
		GhostActor->Destroy();
	}
	GhostActor = nullptr;
	GhostMesh = nullptr;
	GhostMID = nullptr;
	GhostInvalidMID = nullptr;
	ActiveGhostMat = nullptr;

	// The preview lives on its own transient actor with a rooted static mesh component: a component owned by the
	// PlayerController actor is not reliably rendered in the world scene.
	FActorSpawnParameters SpawnParams;
	SpawnParams.Owner = PC;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	SpawnParams.ObjectFlags |= RF_Transient;
	AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(PreviewRotation, PreviewLocation), SpawnParams);
	if (!Actor)
	{
		return;
	}
	Actor->SetCanBeDamaged(false);
	USceneComponent* Root = NewObject<USceneComponent>(Actor, TEXT("GhostRoot"), RF_Transient);
	if (!Root)
	{
		Actor->Destroy();
		return;
	}
	Root->SetMobility(EComponentMobility::Movable);
	Actor->SetRootComponent(Root);
	Root->RegisterComponent();

	UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Actor, TEXT("GhostMesh"), RF_Transient);
	if (!Comp)
	{
		Actor->Destroy();
		return;
	}
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCollisionResponseToAllChannels(ECR_Ignore);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCastShadow(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->bUseAsOccluder = false;
	Comp->SetVisibility(false);
	Comp->SetupAttachment(Root);
	Actor->AddInstanceComponent(Comp);
	Comp->RegisterComponent();

	GhostActor = Actor;
	GhostMesh = Comp;
}

void UExoBuildComponent::DestroyGhost()
{
	if (IsValid(GhostActor))
	{
		GhostActor->Destroy();
	}
	GhostActor = nullptr;
	GhostMesh = nullptr;
	GhostMID = nullptr;
	GhostInvalidMID = nullptr;
	ActiveGhostMat = nullptr;
	GhostStaticMesh = nullptr;
	LoadedGhostBlockId = NAME_None;
	bGhostUsingFallback = false;
}

void UExoBuildComponent::ApplyGhostMesh()
{
	if (!GhostMesh)
	{
		return;
	}
	const FExoBlockDef* Def = ExoBlocks::Find(SelectedBlockId);
	if (!Def)
	{
		return;
	}
	if (LoadedGhostBlockId == SelectedBlockId && GhostStaticMesh && GhostMesh->GetStaticMesh() == GhostStaticMesh.Get())
	{
		return;
	}
	LoadedGhostBlockId = SelectedBlockId;

	// ---- mesh: the block's complete mesh, or the engine cube when the asset is not available
	UStaticMesh* Mesh = ExoConVisuals::LoadMeshAsset(Def->MeshCompletePath);
	bGhostUsingFallback = (Mesh == nullptr);
	if (!Mesh)
	{
		Mesh = ExoConVisuals::GetFallbackCubeMesh();
	}
	GhostStaticMesh = Mesh;
	GhostMesh->SetStaticMesh(Mesh);

	// ---- valid material: translucent orange M_Con_FrameGhost (no colour parameters: used as-is) or BasicShapeMaterial fallback (orange Color)
	// ---- invalid material: BasicShapeMaterial MID tinted red, because M_Con_FrameGhost is a constant-colour material.
	FString MatPath = Def->FrameMaterialPath.IsEmpty() ? FString(ExoConVisuals::FrameMaterialAssetPath) : Def->FrameMaterialPath;
	UMaterialInterface* FrameBase = ExoConVisuals::LoadMaterialAsset(MatPath);
	UMaterialInterface* Fallback = ExoConVisuals::GetFallbackMaterial();
	UMaterialInterface* ValidParent = FrameBase ? FrameBase : Fallback;

	GhostMID = nullptr;
	GhostInvalidMID = nullptr;
	ActiveGhostMat = nullptr;
	if (ValidParent)
	{
		GhostMID = UMaterialInstanceDynamic::Create(ValidParent, GhostMesh);
	}
	if (Fallback && Fallback != ValidParent)
	{
		GhostInvalidMID = UMaterialInstanceDynamic::Create(Fallback, GhostMesh);
	}
	else if (GhostMID)
	{
		// No BasicShapeMaterial available at all: keep the single MID so the ghost still renders.
		GhostInvalidMID = nullptr;
	}
}

void UExoBuildComponent::UpdateGhostTransform()
{
	if (!GhostMesh)
	{
		return;
	}
	const FExoBlockDef* Def = ExoBlocks::Find(SelectedBlockId);
	if (!bBuildMode || !bHasPreview || !Def)
	{
		if (GhostMesh->IsVisible())
		{
			GhostMesh->SetVisibility(false);
		}
		return;
	}

	if (bGhostUsingFallback)
	{
		const FIntVector Size = SafeSize(ExoBlocks::SizeCellsFor(*Def, PreviewGridKind));
		const double Cell = ExoGrid::CellCm(PreviewGridKind);
		const FVector Center = PreviewLocation + PreviewRotation.RotateVector(FVector(Size.X, Size.Y, Size.Z) * (Cell * 0.5));
		GhostMesh->SetWorldLocationAndRotation(Center, PreviewRotation, false, nullptr, ETeleportType::TeleportPhysics);
		GhostMesh->SetWorldScale3D(FVector(Size.X, Size.Y, Size.Z) * (Cell / 100.0));
	}
	else
	{
		const float Scale = ExoConVisuals::MeshScaleForDef(*Def, PreviewGridKind);
		GhostMesh->SetWorldLocationAndRotation(PreviewLocation, PreviewRotation, false, nullptr, ETeleportType::TeleportPhysics);
		GhostMesh->SetWorldScale3D(FVector(Scale));
	}

	// ---- valid: orange translucent ghost; invalid: opaque red tint MID
	UMaterialInstanceDynamic* ActiveMID = (bPreviewValid || !GhostInvalidMID) ? GhostMID.Get() : GhostInvalidMID.Get();
	if (ActiveMID)
	{
		if (ActiveGhostMat.Get() != ActiveMID)
		{
			ActiveGhostMat = ActiveMID;
			const int32 NumSlots = FMath::Max(1, GhostStaticMesh ? GhostStaticMesh->GetStaticMaterials().Num() : 1);
			for (int32 Slot = 0; Slot < NumSlots; ++Slot)
			{
				GhostMesh->SetMaterial(Slot, ActiveMID);
			}
		}
		const FLinearColor Color = bPreviewValid ? FLinearColor(1.0f, 0.45f, 0.10f, 1.0f) : FLinearColor(0.92f, 0.06f, 0.04f, 1.0f);
		// BasicShapeMaterial reads the vector parameter "Color"; the other names are harmless aliases for fallback materials.
		ActiveMID->SetVectorParameterValue(FName(TEXT("Color")), Color);
		ActiveMID->SetVectorParameterValue(FName(TEXT("Tint")), Color);
		ActiveMID->SetVectorParameterValue(FName(TEXT("BaseColor")), Color);
		ActiveMID->SetVectorParameterValue(FName(TEXT("EmissiveColor")), bPreviewValid ? FLinearColor(0.25f, 0.10f, 0.02f) : FLinearColor(0.35f, 0.02f, 0.01f));
		ActiveMID->SetScalarParameterValue(FName(TEXT("Opacity")), bPreviewValid ? 0.45f : 0.75f);
	}
	if (!GhostMesh->IsVisible())
	{
		GhostMesh->SetVisibility(true);
	}
}

// ============================================================================ local build mode

void UExoBuildComponent::EnterBuildMode(FName BlockId)
{
	ExoBlocks::EnsureInit();
	if (!ExoBlocks::Find(BlockId))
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
	bBuildFromHotbar = false;
	bPreviewValid = false;
	bHasPreview = false;
	InvalidReason.Reset();
	UserRot = FQuat::Identity;
	TargetStructureId = 0;
	PreviewCell = FIntVector::ZeroValue;
	PreviewGridKind = GridKind;
	LoadedGhostBlockId = NAME_None;
	GhostStaticMesh = nullptr;
	EnsureGhost();
	ApplyGhostMesh();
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
	bBuildFromHotbar = false;
	bPreviewValid = false;
	bHasPreview = false;
	InvalidReason.Reset();
	TargetStructureId = 0;
	if (GhostMesh)
	{
		GhostMesh->SetVisibility(false);
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::SetAlignMode(EExoBuildAlign NewMode)
{
	if (AlignMode == NewMode)
	{
		return;
	}
	AlignMode = NewMode;
	if (bBuildMode)
	{
		RefreshPreview();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::CycleAlignMode(int32 Dir)
{
	const int32 NumTones = 4;
	int32 Index = (static_cast<int32>(AlignMode) + Dir) % NumTones;
	if (Index < 0)
	{
		Index += NumTones;
	}
	SetAlignMode(static_cast<EExoBuildAlign>(Index));
}

void UExoBuildComponent::SetGridKind(int32 NewGridKind)
{
	const int32 Clamped = (NewGridKind == 1) ? 1 : 0;
	if (GridKind == Clamped)
	{
		return;
	}
	GridKind = Clamped;
	if (bBuildMode)
	{
		RefreshPreview();
	}
	else
	{
		PreviewGridKind = GridKind;
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::ToggleGridKind()
{
	SetGridKind(GridKind == 0 ? 1 : 0);
}

void UExoBuildComponent::SetSnapMode(EExoBuildSnap NewMode)
{
	if (SnapMode == NewMode)
	{
		return;
	}
	SnapMode = NewMode;
	if (bBuildMode)
	{
		RefreshPreview();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::CycleSnapMode(int32 Dir)
{
	const int32 NumModes = 6;
	int32 Index = (static_cast<int32>(SnapMode) + Dir) % NumModes;
	if (Index < 0)
	{
		Index += NumModes;
	}
	SetSnapMode(static_cast<EExoBuildSnap>(Index));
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

void UExoBuildComponent::ApplyRotationDelta(float Yaw, float Pitch, float Roll)
{
	UserRot = ExoGrid::AddLocalRotation(UserRot, Yaw, Pitch, Roll);
	if (bBuildMode)
	{
		RefreshPreview();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::RotateYaw(int32 Steps)
{
	ApplyRotationDelta(90.0f * static_cast<float>(Steps), 0.0f, 0.0f);
}

void UExoBuildComponent::RotatePitch(int32 Steps)
{
	ApplyRotationDelta(0.0f, 90.0f * static_cast<float>(Steps), 0.0f);
}

void UExoBuildComponent::RotateRoll(int32 Steps)
{
	ApplyRotationDelta(0.0f, 0.0f, 90.0f * static_cast<float>(Steps));
}

void UExoBuildComponent::NudgeYaw(float Degrees)
{
	ApplyRotationDelta(Degrees, 0.0f, 0.0f);
}

void UExoBuildComponent::ResetPreviewRotation()
{
	UserRot = FQuat::Identity;
	if (bBuildMode)
	{
		RefreshPreview();
	}
	BroadcastStateChanged();
}

void UExoBuildComponent::SetInvalidReasonIfEmpty(const FString& Reason)
{
	if (InvalidReason.IsEmpty())
	{
		InvalidReason = Reason;
	}
}

// ============================================================================ preview computation

void UExoBuildComponent::RefreshPreview()
{
	AExoPlayerController* PC = GetOwnerController();
	if (!PC || !bBuildMode)
	{
		return;
	}

	const bool bWasValid = bPreviewValid;
	const FString PrevReason = InvalidReason;
	const int32 PrevTarget = TargetStructureId;
	const FIntVector PrevCell = PreviewCell;
	const FVector PrevLoc = PreviewLocation;
	const FQuat PrevRot = PreviewRotation;
	const int32 PrevSnap = PreviewSnapKind;
	const int32 PrevGrid = PreviewGridKind;

	bPreviewValid = false;
	bHasPreview = false;
	InvalidReason.Reset();
	TargetStructureId = 0;
	PreviewGridKind = GridKind;
	PreviewCell = FIntVector::ZeroValue;

	auto Finish = [this, bWasValid, &PrevReason, PrevTarget, &PrevCell, &PrevLoc, &PrevRot, PrevSnap, PrevGrid]()
	{
		UpdateGhostTransform();
		const bool bChanged = (bWasValid != bPreviewValid) || (PrevReason != InvalidReason) || (PrevTarget != TargetStructureId)
			|| (PrevCell != PreviewCell) || (PrevGrid != PreviewGridKind) || (PrevSnap != PreviewSnapKind)
			|| !PrevLoc.Equals(PreviewLocation, 0.05) || !PrevRot.Equals(PreviewRotation, 1e-4);
		if (bChanged)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: preview block='%s' target=%d cell=(%d,%d,%d) snap=%d grid=%d valid=%d reason='%s' loc=(%.0f,%.0f,%.0f) rot=(P%.0f,Y%.0f,R%.0f)."),
				*SelectedBlockId.ToString(), TargetStructureId, PreviewCell.X, PreviewCell.Y, PreviewCell.Z, PreviewSnapKind, PreviewGridKind,
				bPreviewValid ? 1 : 0, *InvalidReason, PreviewLocation.X, PreviewLocation.Y, PreviewLocation.Z,
				FRotator(PreviewRotation).Pitch, FRotator(PreviewRotation).Yaw, FRotator(PreviewRotation).Roll);
			BroadcastStateChanged();
		}
	};

	ExoBlocks::EnsureInit();
	const FExoBlockDef* Def = ExoBlocks::Find(SelectedBlockId);
	if (!Def)
	{
		InvalidReason = EXOLOC("Неизвестный блок", "Unknown block");
		Finish();
		return;
	}

	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(PC);
	UWorld* World = PC->GetWorld();
	APawn* Pawn = PC->GetPawn();
	FVector ViewLoc = FVector::ZeroVector;
	FVector Dir = FVector::ForwardVector;
	if (!Sub || !World || !Pawn || !ViewFromController(PC, ViewLoc, Dir))
	{
		InvalidReason = EXOLOC("Нет игрока", "No player");
		Finish();
		return;
	}
	const FQuat ViewQ = PC->GetControlRotation().Quaternion();

	// ---- 1) terrain / world-static trace within 700 cm
	FHitResult Hit;
	FCollisionQueryParams QueryParams(FName(TEXT("ExoBuildAim")), false, Pawn);
	const bool bWorldHit = World->LineTraceSingleByObjectType(Hit, ViewLoc, ViewLoc + Dir * MaxPlaceDistanceCm,
		FCollisionObjectQueryParams(ECC_WorldStatic), QueryParams);
	FVector TerrainLoc = FVector::ZeroVector;
	FVector TerrainNormal = FVector::UpVector;
	double TerrainDist = TNumericLimits<double>::Max();
	if (bWorldHit && Hit.bBlockingHit)
	{
		TerrainLoc = Hit.ImpactPoint;
		TerrainNormal = Hit.ImpactNormal;
		if (!TerrainNormal.Normalize())
		{
			TerrainNormal = FVector::UpVector;
		}
		TerrainDist = Hit.Distance;
	}

	// ---- 2) block ray (subsystem lattice trace, any stage) within 700 cm
	int32 HitSid = 0;
	int32 HitBid = INDEX_NONE;
	FVector BlockHit = FVector::ZeroVector;
	const bool bBlockRayHit = Sub->TraceBlock(ViewLoc, Dir, MaxPlaceDistanceCm, HitSid, HitBid, BlockHit);
	const double BlockDist = bBlockRayHit ? FVector::Dist(ViewLoc, BlockHit) : TNumericLimits<double>::Max();

	const FExoBlockInstance* TargetBlock = nullptr;
	const FExoBlockDef* TargetDef = nullptr;
	TSharedPtr<FExoStructure> TargetStructure;
	if (bBlockRayHit && HitBid != INDEX_NONE)
	{
		const bool bNearerThanTerrain = !bWorldHit || BlockDist <= TerrainDist + 2.0;
		if (bNearerThanTerrain && Sub->GetBlock(HitSid, HitBid, TargetBlock, TargetDef) && TargetBlock)
		{
			TargetStructure = Sub->FindStructure(HitSid);
		}
	}

	const double ReachLimit = static_cast<double>(MaxPlaceDistanceCm) + 0.5 * FVector(Def->SizeCellsBig).Size() * ExoGrid::CellCm(GridKind) + GBuildStartupGraceCm;

	if (TargetStructure.IsValid() && TargetBlock)
	{
		// ================================================================ snap to target structure
		const int32 TSid = TargetStructure->Id;
		const FIntVector SizeCells = SafeSize(ExoBlocks::SizeCellsFor(*Def, TargetStructure->GridKind));
		const double CellCm = ExoGrid::CellCm(TargetStructure->GridKind);
		const FVector AimNormal = ExoGrid::EstimateBlockFaceNormalWorld(*TargetStructure, *TargetBlock, BlockHit, TargetDef);

		FIntVector SnapCell = FIntVector::ZeroValue;
		int32 SnapKind = 0;
		ExoGrid::SnapPreviewToStructureMode(*TargetStructure, BlockHit, AimNormal, SizeCells, UserRot, bHorizontalSnap,
			static_cast<int32>(SnapMode), SnapCell, SnapKind);

		TargetStructureId = TSid;
		PreviewGridKind = TargetStructure->GridKind;
		PreviewCell = SnapCell;
		PreviewSnapKind = SnapKind;
		PreviewLocation = TargetStructure->CellToWorldCm(SnapCell);
		PreviewRotation = (TargetStructure->Rotation * UserRot).GetNormalized();
		bHasPreview = true;

		const FVector LocalCenter = FVector(SnapCell.X + SizeCells.X * 0.5, SnapCell.Y + SizeCells.Y * 0.5, SnapCell.Z + SizeCells.Z * 0.5) * CellCm;
		const FVector WorldCenter = TargetStructure->OriginCm + TargetStructure->Rotation.RotateVector(LocalCenter);
		const double CenterDist = FVector::Dist(ViewLoc, WorldCenter);

		// Server enforces access; the local preview only warns when the PlayerState is already known.
		if (PC->PlayerState && !Sub->IsStructureAccessAllowed(*TargetStructure, PC, true))
		{
			SetInvalidReasonIfEmpty(EXOLOC("Нет доступа", "Access denied"));
		}
		if (CenterDist > ReachLimit || BlockDist > MaxPlaceDistanceCm + 1.0)
		{
			SetInvalidReasonIfEmpty(EXOLOC("Слишком далеко", "Too far"));
		}
		if (!TargetStructure->IsCellFree(SnapCell, SizeCells))
		{
			SetInvalidReasonIfEmpty(EXOLOC("Занято", "Occupied"));
		}
	}
	else
	{
		// ================================================================ new structure candidate on terrain
		FVector Contact = FVector::ZeroVector;
		FVector Normal = FVector::UpVector;
		if (bWorldHit && Hit.bBlockingHit)
		{
			Contact = TerrainLoc;
			Normal = TerrainNormal;
		}
		else
		{
			// No physics hit within 700 cm (aiming above the horizon / far terrain): march the view ray against the
			// terrain height field so the first-block ghost lands under the crosshair; otherwise 400 cm ahead.
			bool bTerrainMarchHit = false;
			if (const UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
			{
				if (Chunks->IsWorldInitialized())
				{
					for (double T = 80.0; T <= static_cast<double>(MaxPlaceDistanceCm); T += 25.0)
					{
						const FVector P = ViewLoc + Dir * T;
						const double GroundZ = static_cast<double>(Chunks->GetTerrainHeightCm(static_cast<float>(P.X), static_cast<float>(P.Y)));
						if (P.Z <= GroundZ + 2.0)
						{
							Contact = FVector(P.X, P.Y, GroundZ);
							bTerrainMarchHit = true;
							break;
						}
					}
				}
			}
			if (!bTerrainMarchHit)
			{
				FVector Flat(Dir.X, Dir.Y, 0.0);
				if (!Flat.Normalize())
				{
					Flat = FVector::ForwardVector;
				}
				const double AheadX = ViewLoc.X + Flat.X * GBuildFallbackAheadCm;
				const double AheadY = ViewLoc.Y + Flat.Y * GBuildFallbackAheadCm;
				double GroundZ = ViewLoc.Z - 150.0;
				if (const UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
				{
					if (Chunks->IsWorldInitialized())
					{
						GroundZ = Chunks->GetTerrainHeightCm(static_cast<float>(AheadX), static_cast<float>(AheadY));
					}
				}
				Contact = FVector(AheadX, AheadY, GroundZ);
			}
			Normal = FVector::UpVector;
		}

		// Effective alignment for a new structure: "Structure" needs a target -> World. Horizontal snap ON keeps the
		// lattice world-horizontal even in Surface mode.
		EExoBuildAlign EffectiveAlign = AlignMode;
		if (EffectiveAlign == EExoBuildAlign::Structure)
		{
			EffectiveAlign = EExoBuildAlign::World;
		}
		if (EffectiveAlign == EExoBuildAlign::Surface && bHorizontalSnap)
		{
			EffectiveAlign = EExoBuildAlign::World;
		}

		const ExoGrid::FBasis Basis = ExoGrid::ComputeFirstBasis(Contact, Normal, ViewQ, EffectiveAlign, GridKind);
		TargetStructureId = 0;
		PreviewGridKind = GridKind;
		PreviewCell = FIntVector::ZeroValue;
		PreviewSnapKind = 0;
		PreviewLocation = Basis.OriginCm;
		PreviewRotation = (Basis.Rotation * UserRot).GetNormalized();
		bHasPreview = true;

		const FIntVector SizeCells = SafeSize(ExoBlocks::SizeCellsFor(*Def, GridKind));
		const double CellCm = ExoGrid::CellCm(GridKind);
		const FVector WorldCenter = PreviewLocation + PreviewRotation.RotateVector(FVector(SizeCells.X, SizeCells.Y, SizeCells.Z) * (CellCm * 0.5));
		const double CenterDist = FVector::Dist(ViewLoc, WorldCenter);
		const FBox BlockBox = MakeBlockWorldBox(PreviewLocation, PreviewRotation, SizeCells, CellCm);

		if (CenterDist > ReachLimit)
		{
			SetInvalidReasonIfEmpty(EXOLOC("Слишком далеко", "Too far"));
		}
		if (!ExoStructureOps::IsWorldBoxFreeOfStructures(Sub->GetStructures(), BlockBox, 0, 1.0f))
		{
			SetInvalidReasonIfEmpty(EXOLOC("Занято", "Occupied"));
		}
	}

	// ---- frame placement rule: the player needs at least 1 unit of the frame ingredient (first cost entry)
	if (InvalidReason.IsEmpty())
	{
		const TArray<FExoCraftIngredient>& Cost = ExoBlocks::CostFor(*Def, PreviewGridKind);
		const int32 FrameIdx = ExoStructureOps::FrameIngredientIndex(Cost);
		if (FrameIdx != INDEX_NONE)
		{
			const UExoInventoryComponent* Inventory = PC->GetInventory();
			if (!Inventory || Inventory->CountItem(Cost[FrameIdx].ItemId) < 1)
			{
				SetInvalidReasonIfEmpty(EXOLOC("Нет материалов", "Not enough materials"));
			}
		}
	}

	bPreviewValid = InvalidReason.IsEmpty();
	Finish();
}

// ============================================================================ actions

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
	if (!bPreviewValid || !bHasPreview)
	{
		return;
	}
	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(PC);
	if (!Sub)
	{
		return;
	}

	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::PlaceBlock);
	Req.Key = SelectedBlockId;
	Req.Loc = PreviewLocation;
	Req.Rot = PreviewRotation.Rotator();
	Req.A = PreviewGridKind;
	Req.B = static_cast<int32>(AlignMode);
	if (TargetStructureId != 0)
	{
		Req.C = TargetStructureId;
		Req.D = PreviewCell.X;
		Req.E = PreviewCell.Y;
		Req.F = PreviewCell.Z;
	}
	else
	{
		Req.C = 0;
	}
	Sub->SendRequest(PC, Req);
	UE_LOG(LogExoWorld, Verbose, TEXT("Con: client PlaceBlock '%s' target=%d cell=(%d,%d,%d) grid=%d loc=(%.1f,%.1f,%.1f)."),
		*SelectedBlockId.ToString(), TargetStructureId, PreviewCell.X, PreviewCell.Y, PreviewCell.Z, PreviewGridKind,
		PreviewLocation.X, PreviewLocation.Y, PreviewLocation.Z);

	// Stay in build mode: on the authority the new block is already registered, on clients the sync follows.
	RefreshPreview();
	BroadcastStateChanged();
}

bool UExoBuildComponent::TryMalletHit(AExoPlayerController* PC)
{
	if (!PC)
	{
		return false;
	}
	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(PC);
	if (!Sub)
	{
		return false;
	}
	FVector ViewLoc = FVector::ZeroVector;
	FVector Dir = FVector::ForwardVector;
	if (!ViewFromController(PC, ViewLoc, Dir))
	{
		return false;
	}
	int32 Sid = 0;
	int32 Bid = INDEX_NONE;
	FVector HitCm = FVector::ZeroVector;
	if (!Sub->TraceBlock(ViewLoc, Dir, MalletReachCm, Sid, Bid, HitCm))
	{
		return false;
	}
	const FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!Sub->GetBlock(Sid, Bid, Block, Def) || !Block || !Def)
	{
		return false;
	}
	if (Block->Progress >= 100)
	{
		return false;
	}
	const UExoInventoryComponent* Inventory = PC->GetInventory();
	if (!Inventory || Inventory->CountItem(FName(TEXT("tool_mallet"))) <= 0)
	{
		return false;
	}
	// Stage 5.2: placed blocks are built only with the mallet actually in hand — the selected hotbar stack must be
	// tool_mallet. Merely owning a mallet in the inventory (while the axe / pickaxe / drill / hands are in hand) is
	// not enough, so LMB with any other tool never upgrades blocks.
	const FExoItemStack HeldStack = Inventory->GetSelectedHotbarStack();
	if (HeldStack.IsEmpty() || HeldStack.ItemId != FName(TEXT("tool_mallet")))
	{
		return false;
	}
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::UpgradeBlock);
	Req.A = Sid;
	Req.B = Bid;
	Sub->SendRequest(PC, Req);
	return true;
}

bool UExoBuildComponent::TryMalletDismantle(AExoPlayerController* PC)
{
	if (!PC)
	{
		return false;
	}
	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(PC);
	if (!Sub)
	{
		return false;
	}
	FVector ViewLoc = FVector::ZeroVector;
	FVector Dir = FVector::ForwardVector;
	if (!ViewFromController(PC, ViewLoc, Dir))
	{
		return false;
	}
	int32 Sid = 0;
	int32 Bid = INDEX_NONE;
	FVector HitCm = FVector::ZeroVector;
	if (!Sub->TraceBlock(ViewLoc, Dir, MalletReachCm, Sid, Bid, HitCm))
	{
		return false;
	}
	const FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!Sub->GetBlock(Sid, Bid, Block, Def) || !Block || !Def)
	{
		return false;
	}
	// Stage 5.2: dismantling works on ANY build progress (frame 0%, partial, complete 100%) — no progress check here.
	const UExoInventoryComponent* Inventory = PC->GetInventory();
	if (!Inventory || Inventory->CountItem(FName(TEXT("tool_mallet"))) <= 0)
	{
		return false;
	}
	// Only with the mallet actually in hand (selected hotbar stack == tool_mallet); ownership alone is not enough.
	const FExoItemStack HeldStack = Inventory->GetSelectedHotbarStack();
	if (HeldStack.IsEmpty() || HeldStack.ItemId != FName(TEXT("tool_mallet")))
	{
		return false;
	}
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::RemoveBlock);
	Req.A = Sid;
	Req.B = Bid;
	Sub->SendRequest(PC, Req);
	UE_LOG(LogExoWorld, Log, TEXT("Mallet dismantle request: structure %d block %d '%s' progress=%d (player %s)."),
		Sid, Bid, *Def->Id.ToString(), static_cast<int32>(Block->Progress), *PC->GetName());
	return true;
}
