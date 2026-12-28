// ExoWorld Stage 4 — placed building block actor with 3 build stages (Agent CORE).
#include "Stage4/ExoBuildBlockActor.h"
#include "Stage4/ExoBuildingRegistry.h"
#include "Core/ExoLog.h"

#include "Components/BoxComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Net/UnrealNetwork.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	const TCHAR* GBlockBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	constexpr float GBlockStage1FillScaleXY = 0.55f;
	constexpr float GBlockStage1FillHeightFraction = 0.50f;
	constexpr float GBlockDefaultSizeCm = 100.0f;

	FLinearColor ComputeBeamColor(const FExoBuildBlockDef* Def)
	{
		// Frame beams are a lighter, warm tan relative to the block's body tint.
		const FLinearColor Base = Def ? Def->Tint : FLinearColor(0.55f, 0.38f, 0.22f, 1.0f);
		const FLinearColor Tan(0.78f, 0.66f, 0.46f, 1.0f);
		return FLinearColor(
			FMath::Lerp(Base.R, Tan.R, 0.45f),
			FMath::Lerp(Base.G, Tan.G, 0.45f),
			FMath::Lerp(Base.B, Tan.B, 0.45f),
			1.0f);
	}
}

AExoBuildBlockActor::AExoBuildBlockActor()
{
	PrimaryActorTick.bCanEverTick = false;
	PrimaryActorTick.bStartWithTickEnabled = false;

	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicateMovement(false);
	SetCanBeDamaged(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Movable);
	RootComponent = Root;

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube.Cube"));
	UStaticMesh* CubeMesh = CubeFinder.Succeeded() ? CubeFinder.Object : nullptr;

	FrameBeams = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("FrameBeams"));
	FrameBeams->SetupAttachment(Root);
	FrameBeams->SetMobility(EComponentMobility::Movable);
	FrameBeams->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	FrameBeams->SetGenerateOverlapEvents(false);
	FrameBeams->SetCanEverAffectNavigation(false);
	FrameBeams->SetCastShadow(true);
	FrameBeams->SetReceivesDecals(false);
	if (CubeMesh)
	{
		FrameBeams->SetStaticMesh(CubeMesh);
	}

	BodyMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("BodyMesh"));
	BodyMesh->SetupAttachment(Root);
	BodyMesh->SetMobility(EComponentMobility::Movable);
	BodyMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	BodyMesh->SetGenerateOverlapEvents(false);
	BodyMesh->SetCanEverAffectNavigation(false);
	BodyMesh->SetCastShadow(true);
	if (CubeMesh)
	{
		BodyMesh->SetStaticMesh(CubeMesh);
	}

	CollisionBox = CreateDefaultSubobject<UBoxComponent>(TEXT("CollisionBox"));
	CollisionBox->SetupAttachment(Root);
	CollisionBox->SetMobility(EComponentMobility::Movable);
	CollisionBox->SetBoxExtent(FVector(GBlockDefaultSizeCm * 0.5f), false);
	CollisionBox->SetCollisionObjectType(ECC_WorldStatic);
	CollisionBox->SetCollisionProfileName(TEXT("BlockAll"));
	CollisionBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	CollisionBox->SetGenerateOverlapEvents(false);
	CollisionBox->SetCanEverAffectNavigation(false);
	CollisionBox->SetHiddenInGame(true);

	BlockId = NAME_None;
	Stage = 0;
	YawDegrees = 0.0f;
	SizeCm = GBlockDefaultSizeCm;
}

void AExoBuildBlockActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoBuildBlockActor, BlockId);
	DOREPLIFETIME(AExoBuildBlockActor, Stage);
	DOREPLIFETIME(AExoBuildBlockActor, YawDegrees);
	DOREPLIFETIME(AExoBuildBlockActor, SizeCm);
}

void AExoBuildBlockActor::BeginPlay()
{
	Super::BeginPlay();
	if (!BlockId.IsNone())
	{
		RebuildVisuals();
	}
}

void AExoBuildBlockActor::InitBlockServer(FName InBlockId, float InYawDegrees, float InSizeCm, int32 InStage)
{
	if (!HasAuthority())
	{
		return;
	}
	const FExoBuildBlockDef* Def = ExoBuilding::Find(InBlockId);
	BlockId = InBlockId;
	YawDegrees = FRotator::NormalizeAxis(InYawDegrees);
	SizeCm = FMath::Clamp(InSizeCm > 0.0f ? InSizeCm : (Def ? Def->SizeCm : GBlockDefaultSizeCm), 10.0f, 500.0f);
	Stage = FMath::Clamp(InStage, 0, 2);
	SetActorRotation(FRotator(0.0f, YawDegrees, 0.0f));
	RebuildVisuals();
	ForceNetUpdate();
}

bool AExoBuildBlockActor::UpgradeStageServer()
{
	if (!HasAuthority() || Stage >= 2)
	{
		return false;
	}
	++Stage;
	RebuildVisuals();
	ForceNetUpdate();
	return true;
}

FVector AExoBuildBlockActor::GetBlockCenter() const
{
	return GetActorLocation();
}

FBox AExoBuildBlockActor::GetBlockBounds() const
{
	const FVector Center = GetBlockCenter();
	const float Half = FMath::Max(1.0f, SizeCm) * 0.5f;
	return FBox(Center - FVector(Half), Center + FVector(Half));
}

void AExoBuildBlockActor::OnRep_State()
{
	RebuildVisuals();
}

void AExoBuildBlockActor::RebuildVisuals()
{
	const FExoBuildBlockDef* Def = ExoBuilding::Find(BlockId);
	const float Size = FMath::Clamp(SizeCm > 0.0f ? SizeCm : (Def ? Def->SizeCm : GBlockDefaultSizeCm), 10.0f, 500.0f);
	const int32 ClampedStage = FMath::Clamp(Stage, 0, 2);

	UMaterialInterface* BaseMaterial = LoadObject<UMaterialInterface>(nullptr, GBlockBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!BodyMID && BaseMaterial)
	{
		BodyMID = UMaterialInstanceDynamic::Create(BaseMaterial, this);
	}
	if (!BeamMID && BaseMaterial)
	{
		BeamMID = UMaterialInstanceDynamic::Create(BaseMaterial, this);
	}
	const FLinearColor BodyColor = Def ? Def->Tint : FLinearColor(0.55f, 0.38f, 0.22f, 1.0f);
	if (BodyMID)
	{
		BodyMID->SetVectorParameterValue(FName(TEXT("Color")), FLinearColor(BodyColor.R, BodyColor.G, BodyColor.B, 1.0f));
	}
	if (BeamMID)
	{
		const FLinearColor BeamColor = ComputeBeamColor(Def);
		BeamMID->SetVectorParameterValue(FName(TEXT("Color")), BeamColor);
	}

	// ---- collision cube: always matches the full block size
	if (CollisionBox)
	{
		const float Half = Size * 0.5f;
		CollisionBox->SetRelativeLocation(FVector::ZeroVector);
		CollisionBox->SetRelativeRotation(FRotator::ZeroRotator);
		CollisionBox->SetBoxExtent(FVector(Half), true);
		CollisionBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		CollisionBox->UpdateBounds();
	}

	// ---- frame beams: 12 cube-mesh edges
	if (FrameBeams)
	{
		FrameBeams->ClearInstances();
		if (ClampedStage < 2)
		{
			const float Thickness = FMath::Clamp(Size * 0.03f, 2.5f, 3.5f);
			const float Half = Size * 0.5f;
			const float Offset = Half - Thickness * 0.5f;
			const float ThickScale = Thickness / 100.0f;
			const float LengthScale = Size / 100.0f;

			// 12 cube edges: 4 parallel to each axis, positioned at the 4 corners of the other two axes.
			for (int32 CornerX = -1; CornerX <= 1; CornerX += 2)
			{
				for (int32 CornerY = -1; CornerY <= 1; CornerY += 2)
				{
					// 4 vertical beams (along Z) at the XY corners.
					const FTransform Tz(FRotator::ZeroRotator,
						FVector(CornerX * Offset, CornerY * Offset, 0.0f),
						FVector(ThickScale, ThickScale, LengthScale));
					FrameBeams->AddInstance(Tz, false);
				}
			}
			for (int32 CornerY = -1; CornerY <= 1; CornerY += 2)
			{
				for (int32 CornerZ = -1; CornerZ <= 1; CornerZ += 2)
				{
					// 4 beams along X at Y=±Offset, Z=±Offset.
					const FTransform Tx(FRotator::ZeroRotator,
						FVector(0.0f, CornerY * Offset, CornerZ * Offset),
						FVector(LengthScale, ThickScale, ThickScale));
					FrameBeams->AddInstance(Tx, false);
				}
			}
			for (int32 CornerX = -1; CornerX <= 1; CornerX += 2)
			{
				for (int32 CornerZ = -1; CornerZ <= 1; CornerZ += 2)
				{
					// 4 beams along Y at X=±Offset, Z=±Offset.
					const FTransform Ty(FRotator::ZeroRotator,
						FVector(CornerX * Offset, 0.0f, CornerZ * Offset),
						FVector(ThickScale, LengthScale, ThickScale));
					FrameBeams->AddInstance(Ty, false);
				}
			}
			if (BeamMID)
			{
				FrameBeams->SetMaterial(0, BeamMID);
			}
			FrameBeams->SetVisibility(true, true);
			FrameBeams->MarkRenderStateDirty();
		}
		else
		{
			FrameBeams->SetVisibility(false, true);
		}
	}

	// ---- body: hidden at stage 0, partial fill at stage 1, full cube at stage 2
	if (BodyMesh)
	{
		if (ClampedStage <= 0)
		{
			BodyMesh->SetVisibility(false, true);
		}
		else
		{
			BodyMesh->SetVisibility(true, true);
			if (BodyMID)
			{
				BodyMesh->SetMaterial(0, BodyMID);
			}
			if (ClampedStage == 1)
			{
				// A 55 % wide column rising from the bottom of the frame to half its height.
				const float FillHeight = Size * GBlockStage1FillHeightFraction;
				const float ScaleXY = (Size / 100.0f) * GBlockStage1FillScaleXY;
				const float ScaleZ = FillHeight / 100.0f;
				BodyMesh->SetRelativeLocation(FVector(0.0f, 0.0f, -Size * 0.5f + FillHeight * 0.5f));
				BodyMesh->SetRelativeScale3D(FVector(ScaleXY, ScaleXY, ScaleZ));
			}
			else
			{
				BodyMesh->SetRelativeLocation(FVector::ZeroVector);
				BodyMesh->SetRelativeScale3D(FVector(Size / 100.0f));
			}
			BodyMesh->MarkRenderStateDirty();
		}
	}
}
