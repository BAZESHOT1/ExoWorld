#include "Rocks/ExoLooseRockWorldActor.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"

namespace
{
	const TCHAR* const GRockHighlightMaterialPath = TEXT("/Game/Rocks/Materials/M_RockHighlight.M_RockHighlight");
}

AExoLooseRockWorldActor::AExoLooseRockWorldActor()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	SetCanBeDamaged(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);

	VariantComponents.SetNum(NumVariants);
	IndexToRockId.SetNum(NumVariants);
}

void AExoLooseRockWorldActor::EnsureRoot()
{
	if (!Root)
	{
		Root = NewObject<USceneComponent>(this, TEXT("RockRoot"));
		if (Root)
		{
			Root->SetMobility(EComponentMobility::Movable);
			SetRootComponent(Root);
		}
	}
}

UStaticMesh* AExoLooseRockWorldActor::LoadVariantMesh(int32 Variant)
{
	const int32 V = FMath::Clamp(Variant, 0, NumVariants - 1);
	const FString Path = FString::Printf(TEXT("/Game/Rocks/Meshes/SM_LooseRock_%d.SM_LooseRock_%d"), V + 1, V + 1);
	return LoadObject<UStaticMesh>(nullptr, *Path);
}

UMaterialInterface* AExoLooseRockWorldActor::LoadHighlightMaterial()
{
	return LoadObject<UMaterialInterface>(nullptr, GRockHighlightMaterialPath);
}

UInstancedStaticMeshComponent* AExoLooseRockWorldActor::EnsureVariantComponent(int32 Variant)
{
	const int32 V = FMath::Clamp(Variant, 0, NumVariants - 1);
	if (VariantComponents.IsValidIndex(V) && VariantComponents[V])
	{
		return VariantComponents[V];
	}
	if (!GetWorld())
	{
		return nullptr;
	}
	EnsureRoot();
	if (!Root)
	{
		return nullptr;
	}
	UStaticMesh* Mesh = LoadVariantMesh(V);
	if (!Mesh)
	{
		return nullptr;
	}
	UInstancedStaticMeshComponent* Comp = NewObject<UInstancedStaticMeshComponent>(this,
		MakeUniqueObjectName(this, UInstancedStaticMeshComponent::StaticClass(), FName(*FString::Printf(TEXT("LooseRock_%d"), V + 1))));
	if (!Comp)
	{
		return nullptr;
	}
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetupAttachment(Root);
	Comp->SetStaticMesh(Mesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetCastShadow(true);
	Comp->SetReceivesDecals(true);
	Comp->bAffectDistanceFieldLighting = false;
	Comp->bAffectDynamicIndirectLighting = false;
	// Rocks are small and close to the camera: never cull them by the ISM default distance.
	Comp->SetCullDistances(0, 0);
	Comp->RegisterComponent();
	VariantComponents[V] = Comp;
	return Comp;
}

void AExoLooseRockWorldActor::EnsureHighlightComponent()
{
	if (HighlightComponent || !GetWorld())
	{
		return;
	}
	EnsureRoot();
	if (!Root)
	{
		return;
	}
	HighlightComponent = NewObject<UStaticMeshComponent>(this, MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), TEXT("LooseRockHighlight")));
	if (!HighlightComponent)
	{
		return;
	}
	HighlightComponent->SetMobility(EComponentMobility::Movable);
	HighlightComponent->SetupAttachment(Root);
	HighlightComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	HighlightComponent->SetGenerateOverlapEvents(false);
	HighlightComponent->SetCanEverAffectNavigation(false);
	HighlightComponent->SetCastShadow(false);
	HighlightComponent->SetReceivesDecals(false);
	HighlightComponent->bAffectDistanceFieldLighting = false;
	HighlightComponent->bAffectDynamicIndirectLighting = false;
	HighlightComponent->RegisterComponent();
	HighlightComponent->SetAbsolute(false, false, false);
	ApplyHighlightMaterial();
	HighlightComponent->SetVisibility(false);
}

void AExoLooseRockWorldActor::ApplyHighlightMaterial()
{
	if (!HighlightComponent)
	{
		return;
	}
	UMaterialInterface* Mat = LoadHighlightMaterial();
	if (!Mat)
	{
		Mat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"));
	}
	if (!Mat)
	{
		return;
	}
	// Loose rock meshes have 1..3 material slots (stone + optional moss cap / soil base). The shell copy must be
	// uniformly orange, so override every slot (0..7 covers all current and future slots safely).
	for (int32 SlotIndex = 0; SlotIndex < 8; ++SlotIndex)
	{
		HighlightComponent->SetMaterial(SlotIndex, Mat);
	}
}

UInstancedStaticMeshComponent* AExoLooseRockWorldActor::GetVariantComponent(int32 Variant) const
{
	return VariantComponents.IsValidIndex(Variant) ? VariantComponents[Variant].Get() : nullptr;
}

bool AExoLooseRockWorldActor::AddRock(int32 RockId, int32 Variant, const FTransform& WorldTransform)
{
	if (RockId == 0)
	{
		return false;
	}
	const int32 V = FMath::Clamp(Variant, 0, NumVariants - 1);
	if (RockToInstance.Contains(RockId))
	{
		return true;
	}
	UInstancedStaticMeshComponent* Comp = EnsureVariantComponent(V);
	if (!Comp)
	{
		return false;
	}
	const int32 Index = Comp->AddInstance(WorldTransform, /*bWorldSpace*/ true);
	if (Index == INDEX_NONE)
	{
		return false;
	}
	while (IndexToRockId[V].Num() <= Index)
	{
		IndexToRockId[V].Add(0);
	}
	IndexToRockId[V][Index] = RockId;
	RockToInstance.Add(RockId, TPair<int32, int32>(V, Index));
	return true;
}

bool AExoLooseRockWorldActor::RemoveRock(int32 RockId)
{
	const TPair<int32, int32>* Found = RockToInstance.Find(RockId);
	if (!Found)
	{
		return false;
	}
	const int32 V = Found->Key;
	const int32 Index = Found->Value;
	RockToInstance.Remove(RockId);
	if (HighlightRockId == RockId)
	{
		SetHighlightRock(0);
	}
	TArray<int32>& Mirror = IndexToRockId[V];
	UInstancedStaticMeshComponent* Comp = VariantComponents.IsValidIndex(V) ? VariantComponents[V].Get() : nullptr;
	if (!Comp || !Mirror.IsValidIndex(Index))
	{
		return false;
	}
	const int32 LastIndex = Mirror.Num() - 1;
	const int32 LastId = Mirror[LastIndex];
	Comp->RemoveInstance(Index); // ISM swap-removes the last instance into Index
	Mirror[Index] = LastId;
	Mirror.Pop(EAllowShrinking::No);
	if (LastId != 0 && LastId != RockId)
	{
		if (TPair<int32, int32>* Moved = RockToInstance.Find(LastId))
		{
			Moved->Value = Index;
		}
	}
	return true;
}

void AExoLooseRockWorldActor::ClearAllRocks()
{
	SetHighlightRock(0);
	for (int32 V = 0; V < VariantComponents.Num(); ++V)
	{
		if (VariantComponents[V])
		{
			VariantComponents[V]->ClearInstances();
		}
		if (IndexToRockId.IsValidIndex(V))
		{
			IndexToRockId[V].Reset();
		}
	}
	RockToInstance.Reset();
}

int32 AExoLooseRockWorldActor::GetInstanceCount() const
{
	int32 Count = 0;
	for (const UInstancedStaticMeshComponent* Comp : VariantComponents)
	{
		if (Comp)
		{
			Count += Comp->GetInstanceCount();
		}
	}
	return Count;
}

void AExoLooseRockWorldActor::SetHighlightRock(int32 RockId)
{
	if (RockId == 0)
	{
		const bool bAlreadyHidden = HighlightRockId == 0 && (!HighlightComponent || !HighlightComponent->IsVisible());
		HighlightRockId = 0;
		if (!bAlreadyHidden && HighlightComponent)
		{
			HighlightComponent->SetVisibility(false);
		}
		return;
	}
	const TPair<int32, int32>* Found = RockToInstance.Find(RockId);
	if (!Found)
	{
		HighlightRockId = 0;
		if (HighlightComponent)
		{
			HighlightComponent->SetVisibility(false);
		}
		return;
	}
	const int32 V = Found->Key;
	const int32 Index = Found->Value;
	UInstancedStaticMeshComponent* Comp = VariantComponents.IsValidIndex(V) ? VariantComponents[V].Get() : nullptr;
	if (!Comp || !Comp->GetStaticMesh())
	{
		HighlightRockId = 0;
		return;
	}
	FTransform InstanceXf;
	if (!Comp->GetInstanceTransform(Index, InstanceXf, /*bWorldSpace*/ true))
	{
		HighlightRockId = 0;
		if (HighlightComponent)
		{
			HighlightComponent->SetVisibility(false);
		}
		return;
	}
	if (HighlightRockId == RockId && HighlightComponent && HighlightComponent->IsVisible())
	{
		return; // already showing the right shell; instance transforms of loaded rocks never change
	}
	EnsureHighlightComponent();
	if (!HighlightComponent)
	{
		return;
	}
	HighlightComponent->SetStaticMesh(Comp->GetStaticMesh());
	ApplyHighlightMaterial();
	const FVector ShellLocation = InstanceXf.GetLocation() + FVector(0.0, 0.0, 0.4);
	const FVector ShellScale = InstanceXf.GetScale3D() * HighlightScale;
	HighlightComponent->SetWorldTransform(FTransform(InstanceXf.GetRotation(), ShellLocation, ShellScale));
	HighlightComponent->SetVisibility(true);
	HighlightRockId = RockId;
}

bool AExoLooseRockWorldActor::IsHighlightVisible() const
{
	return HighlightComponent != nullptr && HighlightComponent->IsVisible();
}
