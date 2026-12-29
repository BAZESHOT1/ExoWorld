#include "Trees/ExoStickPileActor.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Net/UnrealNetwork.h"

namespace
{
	const TCHAR* GStickCubePath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* GStickBasicMatPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
}

AExoStickPileActor::AExoStickPileActor()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	SetCanBeDamaged(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);

	Sticks = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("Sticks"));
	Sticks->SetupAttachment(Root);
	Sticks->SetMobility(EComponentMobility::Movable);
	Sticks->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Sticks->SetGenerateOverlapEvents(false);
	Sticks->SetCanEverAffectNavigation(false);
	Sticks->SetCastShadow(true);
	Sticks->bAffectDistanceFieldLighting = false;
}

void AExoStickPileActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoStickPileActor, TreeId);
	DOREPLIFETIME(AExoStickPileActor, StickCount);
}

void AExoStickPileActor::BeginPlay()
{
	Super::BeginPlay();
	if (StickCount > 0 && TreeId != 0)
	{
		BuildVisual();
	}
}

void AExoStickPileActor::InitPile(uint64 InTreeId, int32 InStickCount)
{
	TreeId = InTreeId;
	StickCount = FMath::Clamp(InStickCount, 1, 8);
	BuildVisual();
}

void AExoStickPileActor::OnRep_PileState()
{
	BuildVisual();
}

void AExoStickPileActor::LootAndDestroy()
{
	if (bLooted)
	{
		return;
	}
	bLooted = true;
	Destroy();
}

void AExoStickPileActor::SetStickCountServer(int32 NewCount)
{
	if (!HasAuthority() || bLooted)
	{
		return;
	}
	if (NewCount <= 0)
	{
		LootAndDestroy();
		return;
	}
	StickCount = NewCount;
	BuildVisual();
	ForceNetUpdate();
}

void AExoStickPileActor::BuildVisual()
{
	if (!Sticks)
	{
		return;
	}
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, GStickCubePath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Cube)
	{
		return;
	}
	Sticks->ClearInstances();
	Sticks->SetStaticMesh(Cube);
	if (!StickMaterial)
	{
		if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GStickBasicMatPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
		{
			StickMaterial = UMaterialInstanceDynamic::Create(Base, this);
			if (StickMaterial)
			{
				StickMaterial->SetVectorParameterValue(FName(TEXT("Color")), FLinearColor(0.26f, 0.16f, 0.085f, 1.0f));
			}
		}
	}
	if (StickMaterial)
	{
		Sticks->SetMaterial(0, StickMaterial);
	}

	const int32 NumSticks = FMath::Clamp(StickCount + 4, 5, 12);
	FRandomStream Rng(static_cast<int32>((TreeId ^ (TreeId >> 32)) & 0x7FFFFFFF) | 1);
	for (int32 i = 0; i < NumSticks; ++i)
	{
		const float Yaw = Rng.FRandRange(0.0f, 360.0f);
		const float Radius = Rng.FRandRange(0.0f, 24.0f);
		const float Ang = Rng.FRandRange(0.0f, 2.0f * PI);
		const float Length = Rng.FRandRange(0.55f, 0.85f); // metres (engine cube is 100 cm)
		const float Thick = Rng.FRandRange(0.032f, 0.050f);
		const FVector Rel(
			FMath::Cos(Ang) * Radius,
			FMath::Sin(Ang) * Radius,
			Rng.FRandRange(-9.0f, 1.0f) + static_cast<float>(i) * 1.2f);
		// Thin box lying on the ground: local Z (cube height axis) rotated to near-horizontal.
		const FRotator Rot(Rng.FRandRange(80.0f, 100.0f), Yaw, Rng.FRandRange(-12.0f, 12.0f));
		const FTransform Xf(FRotator(Rot.Pitch, Rot.Yaw, 0.0f).Quaternion(), Rel, FVector(Thick, Thick, Length));
		Sticks->AddInstance(Xf, false);
	}
}
