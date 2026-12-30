// ExoWorld Stage 5 вЂ” per-player construction build mode (ghost preview, lattice snapping, placement/mallet requests) (Agent GRID).
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Audio/ExoGameAudioSubsystem.h"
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
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"

namespace
{
	constexpr float GBuildEyeFallbackCm = 68.0f;
	// Stage 5.4 (BUILDSNAP): mirrors the server placement reach (ExoConstructionSubsystem GConBlockOpReachCm + GConReachSlackCm:
	// the block centre must be within 900 + half diagonal + 100 cm of the player's eye).
	constexpr float GServerBuildReachCm = 900.0f;
	constexpr float GServerReachSlackCm = 100.0f;
	// Structure blocks are picked along the view ray within this range (server reach + margin).
	constexpr float GBlockAimRangeCm = 1000.0f;

	double BuildReachLimit(const FIntVector& SizeCells, double CellCm)
	{
		return static_cast<double>(GServerBuildReachCm)
			+ FVector(SizeCells.X, SizeCells.Y, SizeCells.Z).Size() * CellCm * 0.5
			+ static_cast<double>(GServerReachSlackCm);
	}

	FIntVector BuildSafeSize(const FIntVector& Size)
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
	GhostMesh2 = nullptr;
	GhostMID = nullptr;
	GhostInvalidMID = nullptr;
	ActiveGhostMat = nullptr;
	bGhostShowingComplete = false;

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

	// ---- Stage 5.6 hotfix: second component for the wheel assembly (tire/rim/hub at the wheel centre); hidden unless a wheel ghost is active
	UStaticMeshComponent* Comp2 = NewObject<UStaticMeshComponent>(Actor, TEXT("GhostMesh2"), RF_Transient);
	if (Comp2)
	{
		Comp2->SetMobility(EComponentMobility::Movable);
		Comp2->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp2->SetCollisionResponseToAllChannels(ECR_Ignore);
		Comp2->SetGenerateOverlapEvents(false);
		Comp2->SetCastShadow(false);
		Comp2->SetCanEverAffectNavigation(false);
		Comp2->bUseAsOccluder = false;
		Comp2->SetVisibility(false);
		Comp2->SetupAttachment(Root);
		Actor->AddInstanceComponent(Comp2);
		Comp2->RegisterComponent();
		GhostMesh2 = Comp2;
	}
}

void UExoBuildComponent::DestroyGhost()
{
	if (IsValid(GhostActor))
	{
		GhostActor->Destroy();
	}
	GhostActor = nullptr;
	GhostMesh = nullptr;
	GhostMesh2 = nullptr;
	GhostMID = nullptr;
	GhostInvalidMID = nullptr;
	ActiveGhostMat = nullptr;
	GhostStaticMesh = nullptr;
	LoadedGhostBlockId = NAME_None;
	bGhostUsingFallback = false;
	bGhostShowingComplete = false;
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
	// Stage 5.6 hotfix: a WHEEL block is an assembly - suspension mount (VehicleMountMeshPath, cell space, pivot at the
	// cell min corner) + wheel tire/rim/hub (MeshCompletePath, pivot at the wheel centre). The ghost draws the same two
	// meshes as AExoStructureActor does for a complete wheel block: mount at the cell min corner, wheel at the cell
	// centre (neutral pose: ride height 0, no steer/spin). Tracks keep their single cell-space complete mesh.
	UStaticMesh* Mesh = nullptr;
	UStaticMesh* WheelMesh = nullptr;
	if (Def->Family == EExoBlockFamily::Wheel)
	{
		Mesh = ExoConVisuals::LoadMeshAsset(Def->VehicleMountMeshPath);
		WheelMesh = ExoConVisuals::LoadMeshAsset(Def->MeshCompletePath);
		if (!Mesh)
		{
			Mesh = WheelMesh;
			WheelMesh = nullptr;
		}
	}
	else
	{
		Mesh = ExoConVisuals::LoadMeshAsset(Def->MeshCompletePath);
	}
	bGhostUsingFallback = (Mesh == nullptr);
	if (!Mesh)
	{
		Mesh = ExoConVisuals::GetFallbackCubeMesh();
	}
	GhostStaticMesh = Mesh;
	GhostMesh->SetStaticMesh(Mesh);
	if (GhostMesh2)
	{
		if (bGhostUsingFallback || !WheelMesh)
		{
			GhostMesh2->SetStaticMesh(nullptr);
			GhostMesh2->SetVisibility(false);
		}
		else
		{
			GhostMesh2->SetStaticMesh(WheelMesh);
		}
	}

	// ---- valid material: translucent orange M_Con_FrameGhost (no colour parameters: used as-is) or BasicShapeMaterial fallback (orange Color)
	// ---- invalid material: BasicShapeMaterial MID tinted red, because M_Con_FrameGhost is a constant-colour material.
	FString MatPath = Def->FrameMaterialPath.IsEmpty() ? FString(ExoConVisuals::FrameMaterialAssetPath) : Def->FrameMaterialPath;
	UMaterialInterface* FrameBase = ExoConVisuals::LoadMaterialAsset(MatPath);
	UMaterialInterface* Fallback = ExoConVisuals::GetFallbackMaterial();
	UMaterialInterface* ValidParent = FrameBase ? FrameBase : Fallback;

	GhostMID = nullptr;
	GhostInvalidMID = nullptr;
	ActiveGhostMat = nullptr;
	bGhostShowingComplete = false;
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
		if (GhostMesh2 && GhostMesh2->IsVisible())
		{
			GhostMesh2->SetVisibility(false);
		}
		return;
	}

	// Stage 5.6 hotfix #2: vehicle parts (wheel / track) are yaw-rotatable and pivot about the cell footprint centre:
	// the ghost transform equals the placed block transform (ExoGrid::PivotAboutCentre):
	//   Location = CentreWorld - PreviewRotation * (SizeLocalCm * 0.5), Rotation = PreviewRotation (= S.Rotation * LocalRotYaw).
	// With LocalRotYaw = Identity this reduces to PreviewLocation (cell min corner). GhostMesh2 (wheel) sits at CentreWorld.
	const bool bVehiclePivot = (Def->Family == EExoBlockFamily::Wheel || Def->Family == EExoBlockFamily::Track);
	const FIntVector GhostSizeCells = BuildSafeSize(ExoBlocks::SizeCellsFor(*Def, PreviewGridKind));
	const double GhostCellCm = static_cast<double>(ExoGrid::CellCm(PreviewGridKind));
	const FVector GhostSizeLocalCm(GhostSizeCells.X * GhostCellCm, GhostSizeCells.Y * GhostCellCm, GhostSizeCells.Z * GhostCellCm);

	if (bGhostUsingFallback)
	{
		const FVector Center = bVehiclePivot
			? PreviewCentreWorld
			: PreviewLocation + PreviewRotation.RotateVector(GhostSizeLocalCm * 0.5);
		GhostMesh->SetWorldLocationAndRotation(Center, PreviewRotation, false, nullptr, ETeleportType::TeleportPhysics);
		GhostMesh->SetWorldScale3D(FVector(GhostSizeCells.X, GhostSizeCells.Y, GhostSizeCells.Z) * (GhostCellCm / 100.0));
	}
	else if (bVehiclePivot)
	{
		const float Scale = ExoConVisuals::MeshScaleForDef(*Def, PreviewGridKind);
		const FVector PivotLoc = PreviewCentreWorld - PreviewRotation.RotateVector(GhostSizeLocalCm * 0.5);
		GhostMesh->SetWorldLocationAndRotation(PivotLoc, PreviewRotation, false, nullptr, ETeleportType::TeleportPhysics);
		GhostMesh->SetWorldScale3D(FVector(Scale));
	}
	else
	{
		const float Scale = ExoConVisuals::MeshScaleForDef(*Def, PreviewGridKind);
		GhostMesh->SetWorldLocationAndRotation(PreviewLocation, PreviewRotation, false, nullptr, ETeleportType::TeleportPhysics);
		GhostMesh->SetWorldScale3D(FVector(Scale));
	}

	// ---- Stage 5.6 hotfix: wheel assembly - tire/rim/hub mesh (MeshCompletePath) at the neutral wheel centre
	//      = block footprint centre (cell box centre = cell min + (D/2, D/2, D/2) for a D x D x D wheel block, both grids),
	//      yawed with the block (identical to AExoStructureActor's ComputeWheelTransform at ride height 0 / no steer / no spin
	//      with the block yaw). GhostMesh holds the suspension mount mesh (VehicleMountMeshPath).
	const bool bWheelMeshActive = GhostMesh2 && GhostMesh2->GetStaticMesh() != nullptr && !bGhostUsingFallback;
	if (bWheelMeshActive)
	{
		GhostMesh2->SetWorldLocationAndRotation(PreviewCentreWorld, PreviewRotation, false, nullptr, ETeleportType::TeleportPhysics);
		GhostMesh2->SetWorldScale3D(FVector::OneVector);
	}
	else if (GhostMesh2 && GhostMesh2->IsVisible())
	{
		GhostMesh2->SetVisibility(false);
	}

	auto ApplyMatToComp = [](UStaticMeshComponent* Comp, UMaterialInterface* Mat)
	{
		if (!Comp)
		{
			return;
		}
		const UStaticMesh* CompMesh = Comp->GetStaticMesh();
		const int32 NumSlots = FMath::Max(1, CompMesh ? CompMesh->GetStaticMaterials().Num() : 1);
		for (int32 Slot = 0; Slot < NumSlots; ++Slot)
		{
			Comp->SetMaterial(Slot, Mat);
		}
	};

	// ---- Stage 5.6 hotfix: Creative preview shows the FINISHED block (the block's own PBR materials) because creative
	//      placement creates a complete Progress 100 block; survival keeps the orange translucent frame ghost.
	const AExoPlayerController* OwnerPC = GetOwnerController();
	const bool bCreativeCompletePreview = OwnerPC && OwnerPC->IsCreative() && bPreviewValid && !bGhostUsingFallback;
	if (bCreativeCompletePreview)
	{
		if (!bGhostShowingComplete)
		{
			bGhostShowingComplete = true;
			ActiveGhostMat = nullptr;
			ApplyMatToComp(GhostMesh, nullptr); // nullptr = drop the override, use the finished mesh materials
			ApplyMatToComp(GhostMesh2, nullptr);
		}
	}
	else
	{
		if (bGhostShowingComplete)
		{
			bGhostShowingComplete = false;
			ActiveGhostMat = nullptr; // force the MID override to be re-applied below
		}
		// ---- valid: orange translucent ghost; invalid: opaque red tint MID
		UMaterialInstanceDynamic* ActiveMID = (bPreviewValid || !GhostInvalidMID) ? GhostMID.Get() : GhostInvalidMID.Get();
		if (ActiveMID)
		{
			if (ActiveGhostMat.Get() != ActiveMID)
			{
				ActiveGhostMat = ActiveMID;
				ApplyMatToComp(GhostMesh, ActiveMID);
				ApplyMatToComp(GhostMesh2, ActiveMID);
			}
			const FLinearColor Color = bPreviewValid ? FLinearColor(1.0f, 0.45f, 0.10f, 1.0f) : FLinearColor(0.92f, 0.06f, 0.04f, 1.0f);
			// BasicShapeMaterial reads the vector parameter "Color"; the other names are harmless aliases for fallback materials.
			ActiveMID->SetVectorParameterValue(FName(TEXT("Color")), Color);
			ActiveMID->SetVectorParameterValue(FName(TEXT("Tint")), Color);
			ActiveMID->SetVectorParameterValue(FName(TEXT("BaseColor")), Color);
			ActiveMID->SetVectorParameterValue(FName(TEXT("EmissiveColor")), bPreviewValid ? FLinearColor(0.25f, 0.10f, 0.02f) : FLinearColor(0.35f, 0.02f, 0.01f));
			ActiveMID->SetScalarParameterValue(FName(TEXT("Opacity")), bPreviewValid ? 0.45f : 0.75f);
		}
	}
	if (!GhostMesh->IsVisible())
	{
		GhostMesh->SetVisibility(true);
	}
	if (bWheelMeshActive && !GhostMesh2->IsVisible())
	{
		GhostMesh2->SetVisibility(true);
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

void UExoBuildComponent::AdjustProjectionDistance(float WheelDelta)
{
	if (!FMath::IsFinite(WheelDelta) || FMath::IsNearlyZero(WheelDelta))
	{
		return;
	}
	const float Old = ProjectionDistanceCm;
	ProjectionDistanceCm = ExoGrid::AdjustProjectionDistanceCm(ProjectionDistanceCm, WheelDelta);
	if (!FMath::IsNearlyEqual(Old, ProjectionDistanceCm, 0.01f))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: projection distance %.0f cm (was %.0f, wheel %.2f)."), ProjectionDistanceCm, Old, WheelDelta);
		if (bBuildMode)
		{
			RefreshPreview();
		}
		BroadcastStateChanged();
	}
}

void UExoBuildComponent::SetProjectionDistanceCm(float NewDistanceCm)
{
	if (!FMath::IsFinite(NewDistanceCm))
	{
		return;
	}
	const float Old = ProjectionDistanceCm;
	ProjectionDistanceCm = FMath::Clamp(NewDistanceCm, MinProjectionDistanceCm, MaxProjectionDistanceCm);
	if (!FMath::IsNearlyEqual(Old, ProjectionDistanceCm, 0.01f))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: projection distance %.0f cm (was %.0f, set)."), ProjectionDistanceCm, Old);
		if (bBuildMode)
		{
			RefreshPreview();
		}
		BroadcastStateChanged();
	}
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
	const bool bPrevAir = bPreviewAir;
	const int32 PrevFaceAxis = PreviewFaceAxis;
	const int32 PrevFaceSign = PreviewFaceSign;
	const float PrevDist = ProjectionDistanceCm;

	bPreviewValid = false;
	bHasPreview = false;
	bPreviewAir = false;
	InvalidReason.Reset();
	TargetStructureId = 0;
	PreviewGridKind = GridKind;
	PreviewCell = FIntVector::ZeroValue;
	PreviewFaceAxis = -1;
	PreviewFaceSign = 0;

	auto Finish = [this, bWasValid, &PrevReason, PrevTarget, &PrevCell, &PrevLoc, &PrevRot, PrevSnap, PrevGrid, bPrevAir, PrevFaceAxis, PrevFaceSign, PrevDist]()
	{
		UpdateGhostTransform();
		const bool bChanged = (bWasValid != bPreviewValid) || (PrevReason != InvalidReason) || (PrevTarget != TargetStructureId)
			|| (PrevCell != PreviewCell) || (PrevGrid != PreviewGridKind) || (PrevSnap != PreviewSnapKind)
			|| (bPrevAir != bPreviewAir) || (PrevFaceAxis != PreviewFaceAxis) || (PrevFaceSign != PreviewFaceSign)
			|| !FMath::IsNearlyEqual(PrevDist, ProjectionDistanceCm, 0.01f)
			|| !PrevLoc.Equals(PreviewLocation, 0.05) || !PrevRot.Equals(PreviewRotation, 1e-4);
		if (bChanged)
		{
			const int32 FaceCode = (PreviewFaceAxis >= 0) ? (PreviewFaceAxis * 2 + (PreviewFaceSign > 0 ? 1 : 0)) : -1;
			UE_LOG(LogExoWorld, Log, TEXT("Con: preview block='%s' target=%d cell=(%d,%d,%d) snap=%d face=%d grid=%d valid=%d air=%d dist=%.0f reason='%s' loc=(%.0f,%.0f,%.0f) rot=(P%.0f,Y%.0f,R%.0f)."),
				*SelectedBlockId.ToString(), TargetStructureId, PreviewCell.X, PreviewCell.Y, PreviewCell.Z, PreviewSnapKind, FaceCode, PreviewGridKind,
				bPreviewValid ? 1 : 0, bPreviewAir ? 1 : 0, ProjectionDistanceCm, *InvalidReason, PreviewLocation.X, PreviewLocation.Y, PreviewLocation.Z,
				FRotator(PreviewRotation).Pitch, FRotator(PreviewRotation).Yaw, FRotator(PreviewRotation).Roll);
			BroadcastStateChanged();
		}
	};

	ExoBlocks::EnsureInit();
	const FExoBlockDef* Def = ExoBlocks::Find(SelectedBlockId);
	if (!Def)
	{
		InvalidReason = EXOLOC("РќРµРёР·РІРµСЃС‚РЅС‹Р№ Р±Р»РѕРє", "Unknown block");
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
		InvalidReason = EXOLOC("РќРµС‚ РёРіСЂРѕРєР°", "No player");
		Finish();
		return;
	}
	const FQuat ViewQ = PC->GetControlRotation().Quaternion();
	const float ViewPitchDeg = PC->GetControlRotation().GetNormalized().Pitch;
	const double ProjDist = static_cast<double>(FMath::Clamp(FMath::IsFinite(ProjectionDistanceCm) ? ProjectionDistanceCm : DefaultProjectionDistanceCm,
		MinProjectionDistanceCm, MaxProjectionDistanceCm));

	// ---- 1) terrain / world-static trace up to max(block aim range, projection distance + 1)
	const double TraceLen = FMath::Max(static_cast<double>(GBlockAimRangeCm), ProjDist + 1.0);
	FHitResult Hit;
	FCollisionQueryParams QueryParams(FName(TEXT("ExoBuildAim")), false, Pawn);
	const bool bWorldHit = World->LineTraceSingleByObjectType(Hit, ViewLoc, ViewLoc + Dir * TraceLen,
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

	// ---- 2) Stage 5.4 magnetic block pick: ray vs structure block cell boxes (any rotation, Big/Small grid, multi-cell
	//         footprints) with a near-miss tolerance so the crosshair slightly off a face still snaps to that block.
	ExoGrid::FMagneticBlockPick BlockPick;
	const bool bBlockPicked = ExoGrid::FindMagneticBlockPick(Sub->GetStructures(), ViewLoc, Dir, static_cast<double>(GBlockAimRangeCm),
		static_cast<double>(ExoGrid::MagneticToleranceCm), BlockPick);

	const FExoBlockInstance* TargetBlock = nullptr;
	TSharedPtr<FExoStructure> TargetStructure;
	bool bUseStructureSnap = false;
	if (bBlockPicked)
	{
		// A real ray hit must be at least as near as the terrain/world hit; a near miss (magnetic assist) only counts
		// while the aim point is not clearly in front of the block along the ray.
		const double Slack = BlockPick.bHit ? 2.0 : 10.0;
		if (!bWorldHit || BlockPick.RayDistCm <= TerrainDist + Slack)
		{
			bUseStructureSnap = true;
		}
	}
	if (bUseStructureSnap)
	{
		TargetStructure = Sub->FindStructure(BlockPick.StructureId);
		if (TargetStructure.IsValid() && TargetStructure->Blocks.IsValidIndex(BlockPick.BlockIndex))
		{
			TargetBlock = &TargetStructure->Blocks[BlockPick.BlockIndex];
		}
		else
		{
			bUseStructureSnap = false;
			TargetStructure.Reset();
		}
	}

	if (TargetStructure.IsValid() && TargetBlock)
	{
		// ================================================================ snap to target structure (magnetic, all faces)
		const int32 TSid = TargetStructure->Id;
		PreviewGridKind = TargetStructure->GridKind;
		const FExoBlockDef* AimedDef = ExoBlocks::Find(TargetBlock->DefId);
		// Stage 5.6 hotfix (BUILD-ROT): the face/cell snap uses the UNROTATED footprint and local identity, so the chosen
		// face/cell depends only on the crosshair - pressing rotate never jumps the ghost to another face. The user rotation
		// is applied around the block's visual centre afterwards and the cell is re-derived (centre-preserving).
		const FIntVector SizeBase = BuildSafeSize(ExoBlocks::SizeCellsFor(*Def, TargetStructure->GridKind));
		const double CellCm = ExoGrid::CellCm(TargetStructure->GridKind);
		if (Def->VehiclePart != EExoVehiclePart::None)
		{
			// ---- Stage 5.8 (vehicles): wheels/tracks mount on a horizontal SIDE face of the aimed structure block: the unit
			//      occupies the free adjacent cells beside that face (inner face flush with the aimed face plane, centred along
			//      the other horizontal axis, top-aligned with the aimed block so big wheels hang below the hull). Handled before
			//      the generic face snap so pitch/roll/face orientation never applies. Vehicle parts are YAW-rotatable about the
			//      vertical: default yaw = pilot seat facing (so wheels/tracks roll along the vehicle direction), plus the user's
			//      yaw quarter-turn steps (pitch/roll steps are ignored - the part stays upright).
			TargetStructureId = TSid;
			bHasPreview = false;
			PreviewFaceAxis = -1;
			PreviewFaceSign = 0;
			PreviewSnapKind = static_cast<int32>(ExoGrid::ESnapKind::FaceAligned);
			const int32 DefaultYawSteps = ExoGrid::VehicleDefaultYawSteps(*TargetStructure);
			const int32 UserYawSteps = ExoGrid::YawStepsFromQuat(UserRot);
			const int32 TotalYawSteps = ExoGrid::NormalizeYawSteps(DefaultYawSteps + UserYawSteps);
			const FQuat LocalRotYaw = ExoGrid::VehicleYawQuat(TotalYawSteps);
			PreviewRotation = (TargetStructure->Rotation * LocalRotYaw).GetNormalized();
			const FIntVector AimedSize = ExoStructureOps::BlockSizeCells(AimedDef, TargetStructure->GridKind);
			FIntVector MountCell = FIntVector::ZeroValue;
			int32 MountFaceAxis = 0;
			int32 MountFaceSign = 1;
			// Stage 5.8: side mounting - the wheel/track attaches to a horizontal SIDE face of the aimed block, chosen from the aim
			// trace (hit normal; top/bottom hit -> the side facing the player derived from the aim direction; vertical fallback +X).
			const FVector AimDirW = Dir.GetSafeNormal();
			const FVector AimNormalW = BlockPick.NormalCm.IsNearlyZero() ? FVector::ZeroVector : BlockPick.NormalCm.GetSafeNormal();
			// Stage 5.9.4: yaw-aware side mount - the mounted cell is chosen so the ROTATED footprint (vehicle yaw = seat default +
			// user quarter turns; odd yaw swaps track length/width) is flush against the aimed side face and centred on it.
			if (!ExoGrid::VehicleSideMountFromAimYawed(TargetStructure->Rotation, AimDirW, AimNormalW, TargetBlock->Cell, AimedSize, SizeBase, TotalYawSteps, MountCell, MountFaceAxis, MountFaceSign))
			{
				InvalidReason = EXOLOC("Колёса и гусеницы крепятся к боковой грани блока постройки", "Wheels and tracks attach to a side face of a structure block");
			}
			else
			{
				PreviewFaceAxis = MountFaceAxis;
				PreviewFaceSign = MountFaceSign;
				PreviewCell = MountCell;
				PreviewLocation = TargetStructure->CellToWorldCm(MountCell);
				// Cell box centre in world (yaw-independent: vehicles pivot about the footprint centre).
				PreviewCentreWorld = PreviewLocation + TargetStructure->Rotation.RotateVector(FVector(SizeBase.X, SizeBase.Y, SizeBase.Z) * (CellCm * 0.5));
				bHasPreview = true;
				const double CenterDist = FVector::Dist(ViewLoc, PreviewCentreWorld);
				const double ReachLimit = BuildReachLimit(SizeBase, CellCm);
				if (PC->PlayerState && !Sub->IsStructureAccessAllowed(*TargetStructure, PC, true))
				{
					SetInvalidReasonIfEmpty(EXOLOC("РќРµС‚ РґРѕСЃС‚СѓРїР°", "Access denied"));
				}
				if (CenterDist > ReachLimit)
				{
					SetInvalidReasonIfEmpty(EXOLOC("РЎР»РёС€РєРѕРј РґР°Р»РµРєРѕ", "Too far"));
				}
				// Stage 5.9.4: occupancy check against the footprint the block will really occupy (rotated about the cell box centre by
				// the vehicle yaw) - the same footprint the server validates (BlockFootprintForPlacement) and the actor renders.
				const ExoStructureOps::FExoBlockFootprint VehFootprint = ExoStructureOps::MakeBlockFootprint(MountCell, SizeBase, LocalRotYaw, /*bCentrePivot*/ true);
				if (!TargetStructure->IsCellFree(VehFootprint.MinCell, VehFootprint.SizeCells))
				{
					SetInvalidReasonIfEmpty(EXOLOC("Р—Р°РЅСЏС‚Рѕ", "Occupied"));
				}
			}
		}
		else
		{
			FIntVector SnapCell = FIntVector::ZeroValue;
			int32 SnapKind = 0;
			int32 FaceAxis = -1;
			int32 FaceSign = 0;
			bool bSnapped = false;
			if (SnapMode != EExoBuildSnap::Free)
			{
				bSnapped = ExoGrid::SnapMagneticFace(*TargetStructure, BlockPick.BlockIndex, BlockPick, SizeBase, bHorizontalSnap,
					static_cast<int32>(SnapMode), SnapCell, SnapKind, FaceAxis, FaceSign);
			}
			if (!bSnapped)
			{
				// Free snap mode / fallback: legacy lattice projection around the hit point.
				const FVector AimNormal = BlockPick.NormalCm.IsNearlyZero()
					? ExoGrid::EstimateBlockFaceNormalWorld(*TargetStructure, *TargetBlock, BlockPick.HitCm, AimedDef) : BlockPick.NormalCm;
				ExoGrid::SnapPreviewToStructureMode(*TargetStructure, BlockPick.HitCm, AimNormal, SizeBase, FQuat::Identity, bHorizontalSnap,
					static_cast<int32>(SnapMode), SnapCell, SnapKind);
				FaceAxis = -1;
				FaceSign = 0;
			}

			// ---- BUILD-ROT: anchor = visual centre of the unrotated placement; the rotated preview keeps this centre and
			//      the cell is re-derived on the lattice (nearest free neighbour when the rounded cell is occupied).
			const FVector SizeLocalCm(SizeBase.X * CellCm, SizeBase.Y * CellCm, SizeBase.Z * CellCm);
			const FVector AnchorCentre = ExoGrid::BlockVisualCentreWorld(*TargetStructure, SnapCell, FQuat::Identity, SizeLocalCm);
			const FQuat NewLocalRot = UserRot.GetNormalized();
			const FIntVector PlaceCell = NewLocalRot.IsIdentity(1e-5)
				? SnapCell
				: ExoGrid::CentrePreservingFreeCell(*TargetStructure, AnchorCentre, NewLocalRot, SizeLocalCm, SizeBase);

			TargetStructureId = TSid;
			PreviewCell = PlaceCell;
			PreviewSnapKind = SnapKind;
			PreviewFaceAxis = FaceAxis;
			PreviewFaceSign = FaceSign;
			PreviewLocation = TargetStructure->CellToWorldCm(PlaceCell);
			PreviewRotation = (TargetStructure->Rotation * NewLocalRot).GetNormalized();
			bHasPreview = true;

			const FVector WorldCenter = ExoGrid::BlockVisualCentreWorld(*TargetStructure, PlaceCell, NewLocalRot, SizeLocalCm);
			PreviewCentreWorld = WorldCenter;
			const double CenterDist = FVector::Dist(ViewLoc, WorldCenter);
			const double ReachLimit = BuildReachLimit(SizeBase, CellCm);

			// Server enforces access; the local preview only warns when the PlayerState is already known.
			if (PC->PlayerState && !Sub->IsStructureAccessAllowed(*TargetStructure, PC, true))
			{
				SetInvalidReasonIfEmpty(EXOLOC("РќРµС‚ РґРѕСЃС‚СѓРїР°", "Access denied"));
			}
			if (CenterDist > ReachLimit)
			{
				SetInvalidReasonIfEmpty(EXOLOC("РЎР»РёС€РєРѕРј РґР°Р»РµРєРѕ", "Too far"));
			}
			// Stage 5.8 STRUCT-CONNECT: the server validates and occupies the block's visual (quarter-turn rotated) cell box.
			const ExoStructureOps::FExoBlockFootprint PlaceCells = ExoStructureOps::MakeBlockFootprint(PlaceCell, SizeBase, NewLocalRot, /*bCentrePivot*/ false);
			if (!TargetStructure->IsCellFree(PlaceCells.MinCell, PlaceCells.SizeCells))
			{
				SetInvalidReasonIfEmpty(EXOLOC("Р—Р°РЅСЏС‚Рѕ", "Occupied"));
			}
		}
	}
	else if (Def->VehiclePart != EExoVehiclePart::None)
	{
		// ---- Stage 5.6 hotfix (vehicles): wheels/tracks can never start a new structure (server rejects Req.C == 0)
		TargetStructureId = 0;
		PreviewGridKind = GridKind;
		bHasPreview = false;
		InvalidReason = EXOLOC("Колёса и гусеницы крепятся к боковой грани блока постройки", "Wheels and tracks attach to a side face of a structure block");
	}
	else
	{
		// ================================================================ new structure: surface placement vs air projection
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

		// Surface placement only when the player explicitly aims down toward the ground (view pitch <= -10 deg) AND the
		// ground hit lies within the current projection distance; otherwise the block is projected in the air along the
		// view ray at ProjectionDistanceCm (Ctrl + wheel changes it; reaching the ground lands on the surface).
		const bool bGroundWithinProjection = bWorldHit && Hit.bBlockingHit && TerrainDist <= ProjDist + 0.5;
		const bool bUseAir = ExoGrid::ShouldUseAirProjection(ViewPitchDeg, TerrainDist, ProjectionDistanceCm, bGroundWithinProjection);

		// BUILD-ROT: base (unrotated) footprint; the user rotation is applied around the block centre afterwards.
		const FIntVector SizeBase = BuildSafeSize(ExoBlocks::SizeCellsFor(*Def, GridKind));
		const double CellCm = ExoGrid::CellCm(GridKind);
		const FVector SizeLocalCm(SizeBase.X * CellCm, SizeBase.Y * CellCm, SizeBase.Z * CellCm);

		ExoGrid::FBasis Basis;
		if (bUseAir)
		{
			// ---- air projection: camera origin + view direction * projection distance, snapped to the current grid/lattice
			bPreviewAir = true;
			PreviewSnapKind = SnapKindAir;
			const FVector AirPoint = ExoGrid::AirProjectionTarget(ViewLoc, Dir, ProjectionDistanceCm);
			Basis = ExoGrid::ComputeFirstBasis(AirPoint, FVector::UpVector, ViewQ, EffectiveAlign, GridKind);
			Basis.OriginCm = ExoGrid::SnapPointToLattice(AirPoint, Basis, GridKind);
		}
		else
		{
			// ---- surface placement on the ground hit within the projection distance
			Basis = ExoGrid::ComputeFirstBasis(TerrainLoc, TerrainNormal, ViewQ, EffectiveAlign, GridKind);
		}

		// BUILD-ROT: anchor = centre of the unrotated first block; the rotated block keeps this centre (origin derived
		// from the centre and rounded on the basis lattice, never rotated around the min corner).
		const FVector AnchorCentre = Basis.OriginCm + Basis.Rotation.RotateVector(SizeLocalCm * 0.5);
		const FQuat FinalRot = (Basis.Rotation * UserRot).GetNormalized();

		TargetStructureId = 0;
		PreviewGridKind = GridKind;
		PreviewCell = FIntVector::ZeroValue;
		PreviewLocation = UserRot.GetNormalized().IsIdentity(1e-5)
			? Basis.OriginCm
			: ExoGrid::FirstBlockOriginForCentre(AnchorCentre, FinalRot, SizeLocalCm, CellCm, Basis.Rotation);
		PreviewRotation = FinalRot;
		bHasPreview = true;

		const FVector WorldCenter = PreviewLocation + PreviewRotation.RotateVector(SizeLocalCm * 0.5);
		PreviewCentreWorld = WorldCenter;
		const double CenterDist = FVector::Dist(ViewLoc, WorldCenter);
		const FBox BlockBox = MakeBlockWorldBox(PreviewLocation, PreviewRotation, SizeBase, CellCm);
		const double ReachLimit = BuildReachLimit(SizeBase, CellCm);

		if (CenterDist > ReachLimit)
		{
			SetInvalidReasonIfEmpty(EXOLOC("РЎР»РёС€РєРѕРј РґР°Р»РµРєРѕ", "Too far"));
		}
		if (!ExoStructureOps::IsWorldBoxFreeOfStructures(Sub->GetStructures(), BlockBox, 0, 1.0f))
		{
			SetInvalidReasonIfEmpty(EXOLOC("Р—Р°РЅСЏС‚Рѕ", "Occupied"));
		}
		if (bUseAir)
		{
			// The projected block must not be buried in terrain: the ray has to reach the projection point and the box
			// bottom has to stay above the terrain height field.
			if (bWorldHit && Hit.bBlockingHit && TerrainDist <= ProjDist + 1.0)
			{
				SetInvalidReasonIfEmpty(EXOLOC("РњРµС€Р°РµС‚ СЂРµР»СЊРµС„", "Terrain in the way"));
			}
			else if (const UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
			{
				if (Chunks->IsWorldInitialized())
				{
					const FVector BoxCenter = BlockBox.GetCenter();
					const double GroundZ = static_cast<double>(Chunks->GetTerrainHeightCm(static_cast<float>(BoxCenter.X), static_cast<float>(BoxCenter.Y)));
					if (BlockBox.Min.Z < GroundZ + 2.0)
					{
						SetInvalidReasonIfEmpty(EXOLOC("РњРµС€Р°РµС‚ СЂРµР»СЊРµС„", "Terrain in the way"));
					}
				}
			}
		}
	}

	// ---- frame placement rule: the player needs at least 1 unit of the frame ingredient (first cost entry).
	// Stage 5.6 hotfix: Creative places blocks finished for free (server HandlePlaceBlock uses Progress 100 and consumes
	// nothing), so the client-side preview must not reject the placement for missing frame materials either.
	if (InvalidReason.IsEmpty() && !PC->IsCreative())
	{
		const TArray<FExoCraftIngredient>& Cost = ExoBlocks::CostFor(*Def, PreviewGridKind);
		const int32 FrameIdx = ExoStructureOps::FrameIngredientIndex(Cost);
		if (FrameIdx != INDEX_NONE)
		{
			const UExoInventoryComponent* Inventory = PC->GetInventory();
			if (!Inventory || Inventory->CountItem(Cost[FrameIdx].ItemId) < 1)
			{
				SetInvalidReasonIfEmpty(EXOLOC("РќРµС‚ РјР°С‚РµСЂРёР°Р»РѕРІ", "Not enough materials"));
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

	// Stage 5.5 (AUDIO): soft frame set-down sound at the placed block centre (local player only, cosmetic).
	if (const FExoBlockDef* SfxDef = ExoBlocks::Find(SelectedBlockId))
	{
		// Stage 5.6 hotfix #2: use the true visual centre (cell box centre for yawed vehicle parts), not the min corner + rotated half size.
		const FVector SfxLoc = PreviewCentreWorld;
		ExoAudio::PlayConstructionEvent(PC, FName(TEXT("Place")), SfxLoc, SelectedBlockId);
	}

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
	// Stage 5.2: placed blocks are built only with the mallet actually in hand вЂ” the selected hotbar stack must be
	// tool_mallet. Merely owning a mallet in the inventory (while the axe / pickaxe / drill / hands are in hand) is
	// not enough, so LMB with any other tool never upgrades blocks.
	const FExoItemStack HeldStack = Inventory->GetSelectedHotbarStack();
	if (HeldStack.IsEmpty() || HeldStack.ItemId != FName(TEXT("tool_mallet")))
	{
		return false;
	}
	// Stage 5.5 (AUDIO): quiet mallet swing whoosh for every valid swing (before the request: never affects hit logic).
	ExoAudio::PlayConstructionEvent(PC, FName(TEXT("Swing")), ViewLoc + Dir * 90.0, NAME_None);
	// Copy id/progress BEFORE SendRequest: on standalone/listen authority the request may be applied inline and
	// invalidate the block pointer.
	const int32 ProgressBefore = static_cast<int32>(Block->Progress);
	const FName SfxBlockId = Def->Id;
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::UpgradeBlock);
	Req.A = Sid;
	Req.B = Bid;
	Sub->SendRequest(PC, Req);
	// Stage 5.5 (AUDIO): material + progress-stage mallet hit at the trace hit point (local player only, cosmetic).
	ExoAudio::PlayConstructionEvent(PC, FName(TEXT("Hit")), HitCm, SfxBlockId, ProgressBefore);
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
	// Stage 5.2: dismantling works on ANY build progress (frame 0%, partial, complete 100%) вЂ” no progress check here.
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
	// Copy id/progress BEFORE SendRequest (inline authority handling may remove the block -> pointer would dangle).
	const int32 ProgressBefore = static_cast<int32>(Block->Progress);
	const FName SfxBlockId = Def->Id;
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::RemoveBlock);
	Req.A = Sid;
	Req.B = Bid;
	Sub->SendRequest(PC, Req);
	UE_LOG(LogExoWorld, Log, TEXT("Mallet dismantle request: structure %d block %d '%s' progress=%d (player %s)."),
		Sid, Bid, *SfxBlockId.ToString(), ProgressBefore, *PC->GetName());
	// Stage 5.5 (AUDIO): material break/dismantle sound at the hit point (local player only, cosmetic).
	ExoAudio::PlayConstructionEvent(PC, FName(TEXT("Break")), HitCm, SfxBlockId, ProgressBefore);
	return true;
}

// ============================================================================ Stage 5.4 QA console hooks (BUILDSNAP)
namespace
{
	UExoBuildComponent* FindLocalBuildSystem(UWorld* World)
	{
		auto FromWorld = [](UWorld* W) -> UExoBuildComponent*
		{
			if (!W)
			{
				return nullptr;
			}
			AExoPlayerController* PC = Cast<AExoPlayerController>(W->GetFirstPlayerController());
			return PC ? PC->GetBuildSystem() : nullptr;
		};
		if (UExoBuildComponent* Found = FromWorld(World))
		{
			return Found;
		}
		// Console-typed / PC->ConsoleCommand invocations may not pass a world: fall back to the active game/PIE world.
		if (GEngine)
		{
			for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
			{
				if (Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE)
				{
					if (UExoBuildComponent* Found = FromWorld(Ctx.World()))
					{
						return Found;
					}
				}
			}
		}
		return nullptr;
	}

	void LogBuildQaState(const TCHAR* Tag, const UExoBuildComponent* Build)
	{
		if (!Build)
		{
			UE_LOG(LogExoWorld, Log, TEXT("%s: build system not available."), Tag);
			return;
		}
		const FVector Loc = Build->GetPreviewLocationCm();
		const FIntVector Cell = Build->GetPreviewCell();
		UE_LOG(LogExoWorld, Log, TEXT("%s: build=%d block='%s' projection=%.0f cm air=%d target=%d cell=(%d,%d,%d) snap=%d faceAxis=%d faceSign=%d grid=%d valid=%d loc=(%.0f,%.0f,%.0f) reason='%s'."),
			Tag, Build->IsInBuildMode() ? 1 : 0, *Build->GetSelectedBlockId().ToString(), Build->GetProjectionDistanceCm(),
			Build->IsAirProjectionActive() ? 1 : 0, Build->GetTargetStructureId(), Cell.X, Cell.Y, Cell.Z, Build->GetPreviewSnapKind(),
			Build->GetPreviewFaceAxis(), Build->GetPreviewFaceSign(), Build->GetGridKind(), Build->IsPreviewValid() ? 1 : 0,
			Loc.X, Loc.Y, Loc.Z, *Build->GetPreviewInvalidReason());
	}

	void ExoBuildDistCommand(const TArray<FString>& Args, UWorld* World)
	{
		UExoBuildComponent* Build = FindLocalBuildSystem(World);
		if (!Build)
		{
			LogBuildQaState(TEXT("ExoBuildDist"), nullptr);
			return;
		}
		if (Args.Num() > 0)
		{
			Build->SetProjectionDistanceCm(FCString::Atof(*Args[0]));
		}
		else
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: projection distance %.0f cm (query)."), Build->GetProjectionDistanceCm());
		}
		LogBuildQaState(TEXT("ExoBuildDist"), Build);
	}

	void ExoBuildSnapInfoCommand(const TArray<FString>& Args, UWorld* World)
	{
		LogBuildQaState(TEXT("ExoBuildSnapInfo"), FindLocalBuildSystem(World));
	}

	void ExoBuildPlaceCommand(const TArray<FString>& Args, UWorld* World)
	{
		UExoBuildComponent* Build = FindLocalBuildSystem(World);
		if (!Build)
		{
			LogBuildQaState(TEXT("ExoBuildPlace"), nullptr);
			return;
		}
		LogBuildQaState(TEXT("ExoBuildPlace"), Build);
		Build->ConfirmPlacement();
	}
}

static FAutoConsoleCommandWithWorldAndArgs GExoBuildDistCmd(
	TEXT("ExoBuildDist"),
	TEXT("Stage 5.4 QA: ExoBuildDist [cm] вЂ” query or set the build projection distance (clamped 150..3000 cm)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoBuildDistCommand));
static FAutoConsoleCommandWithWorldAndArgs GExoBuildSnapInfoCmd(
	TEXT("ExoBuildSnapInfo"),
	TEXT("Stage 5.4 QA: logs the current build preview (target structure, cell, face, air flag, projection distance, validity)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoBuildSnapInfoCommand));
static FAutoConsoleCommandWithWorldAndArgs GExoBuildPlaceCmd(
	TEXT("ExoBuildPlace"),
	TEXT("Stage 5.4 QA: confirms the current valid build preview (same as LMB in build mode)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoBuildPlaceCommand));
