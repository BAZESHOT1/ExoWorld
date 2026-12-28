#include "Trees/ExoTreeWorldActor.h"
#include "Trees/ExoTreeMaterials.h"
#include "Trees/ExoTreeRegistry.h"

#include "Components/CapsuleComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"

AExoTreeWorldActor::AExoTreeWorldActor()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	SetCanBeDamaged(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Static);
	SetRootComponent(Root);

	const int32 NumVariants = FExoTreeRegistry::Num();
	Components.SetNum(NumVariants);
	IndexToTreeId.SetNum(NumVariants);
}

void AExoTreeWorldActor::SetFarCullDistanceCm(float InFarCm)
{
	FarCullCm = FMath::Clamp(InFarCm, 2000.0f, 60000.0f);
	for (UHierarchicalInstancedStaticMeshComponent* Comp : Components)
	{
		if (Comp)
		{
			Comp->SetCullDistances(0, FMath::RoundToInt(FarCullCm + 1500.0f));
		}
	}
}

UHierarchicalInstancedStaticMeshComponent* AExoTreeWorldActor::EnsureComponent(uint8 Variant)
{
	const int32 V = FMath::Clamp(static_cast<int32>(Variant), 0, Components.Num() - 1);
	if (Components.IsValidIndex(V) && Components[V])
	{
		return Components[V];
	}
	if (!GetWorld() || !Root)
	{
		return nullptr;
	}
	UStaticMesh* Mesh = FExoTreeRegistry::LoadMesh(static_cast<uint8>(V));
	if (!Mesh)
	{
		return nullptr;
	}
	const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(static_cast<uint8>(V));
	const FName CompName = MakeUniqueObjectName(this, UHierarchicalInstancedStaticMeshComponent::StaticClass(), FName(*FString::Printf(TEXT("Alder_%s"), *Def.Key)));
	UHierarchicalInstancedStaticMeshComponent* Comp = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, CompName);
	if (!Comp)
	{
		return nullptr;
	}
	Comp->SetMobility(EComponentMobility::Static);
	Comp->SetupAttachment(Root);
	Comp->SetStaticMesh(Mesh);
	ExoTreeMaterials::ApplyCalmOverrides(Comp);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetCastShadow(true);
	Comp->SetReceivesDecals(false);
	Comp->bDisableCollision = true;
	Comp->bAffectDistanceFieldLighting = false;
	Comp->bAffectDynamicIndirectLighting = false;
	Comp->bAutoRebuildTreeOnInstanceChanges = false;
	Comp->SetCullDistances(0, FMath::RoundToInt(FarCullCm + 1500.0f));
	Comp->RegisterComponent();
	Components[V] = Comp;
	return Comp;
}

bool AExoTreeWorldActor::AddTree(uint64 TreeId, uint8 Variant, const FVector& BasePos, float YawDeg, float Scale)
{
	const int32 V = FMath::Clamp(static_cast<int32>(Variant), 0, Components.Num() - 1);
	UHierarchicalInstancedStaticMeshComponent* Comp = EnsureComponent(static_cast<uint8>(V));
	if (!Comp)
	{
		return false;
	}
	if (TreeToInstance.Contains(TreeId))
	{
		return true; // already present
	}
	const FTransform Xf(FRotator(0.0f, YawDeg, 0.0f), BasePos, FVector(Scale));
	const int32 Index = Comp->AddInstance(Xf, /*bWorldSpace*/ false);
	if (Index == INDEX_NONE)
	{
		return false;
	}
	// Defensive: HISM appends at the end.
	while (IndexToTreeId[V].Num() <= Index)
	{
		IndexToTreeId[V].Add(0);
	}
	IndexToTreeId[V][Index] = TreeId;
	TreeToInstance.Add(TreeId, TPair<uint8, int32>(static_cast<uint8>(V), Index));
	return true;
}

int32 AExoTreeWorldActor::AddTrees(uint8 Variant, const TArray<FTransform>& Transforms, const TArray<uint64>& TreeIds)
{
	const int32 V = FMath::Clamp(static_cast<int32>(Variant), 0, Components.Num() - 1);
	if (Transforms.Num() == 0 || Transforms.Num() != TreeIds.Num())
	{
		return 0;
	}
	UHierarchicalInstancedStaticMeshComponent* Comp = EnsureComponent(static_cast<uint8>(V));
	if (!Comp)
	{
		return 0;
	}
	TArray<FTransform> NewTransforms;
	TArray<uint64> NewIds;
	NewTransforms.Reserve(Transforms.Num());
	NewIds.Reserve(TreeIds.Num());
	for (int32 i = 0; i < Transforms.Num(); ++i)
	{
		if (TreeIds[i] != 0 && !TreeToInstance.Contains(TreeIds[i]))
		{
			NewTransforms.Add(Transforms[i]);
			NewIds.Add(TreeIds[i]);
		}
	}
	if (NewTransforms.Num() == 0)
	{
		return 0;
	}
	const int32 FirstIndex = Comp->GetInstanceCount();
	Comp->AddInstances(NewTransforms, /*bShouldReturnIndices*/ false, /*bWorldSpace*/ false, /*bUpdateNavigation*/ false);
	for (int32 i = 0; i < NewIds.Num(); ++i)
	{
		const int32 Index = FirstIndex + i;
		while (IndexToTreeId[V].Num() <= Index)
		{
			IndexToTreeId[V].Add(0);
		}
		IndexToTreeId[V][Index] = NewIds[i];
		TreeToInstance.Add(NewIds[i], TPair<uint8, int32>(static_cast<uint8>(V), Index));
	}
	Comp->BuildTreeIfOutdated(/*bAsync*/ true, /*bForceUpdate*/ false);
	return NewIds.Num();
}

bool AExoTreeWorldActor::RemoveTree(uint64 TreeId)
{
	const TPair<uint8, int32>* Found = TreeToInstance.Find(TreeId);
	if (!Found)
	{
		return false;
	}
	const int32 V = Found->Key;
	const int32 Index = Found->Value;
	TreeToInstance.Remove(TreeId);
	TArray<uint64>& Mirror = IndexToTreeId[V];
	UHierarchicalInstancedStaticMeshComponent* Comp = Components.IsValidIndex(V) ? Components[V].Get() : nullptr;
	if (!Comp || !Mirror.IsValidIndex(Index))
	{
		return false;
	}
	const int32 LastIndex = Mirror.Num() - 1;
	const uint64 LastId = Mirror[LastIndex];
	Comp->RemoveInstance(Index); // HISM swap-removes the last instance into Index
	Mirror[Index] = LastId;
	Mirror.Pop(EAllowShrinking::No);
	if (LastId != 0 && LastId != TreeId)
	{
		if (TPair<uint8, int32>* Moved = TreeToInstance.Find(LastId))
		{
			Moved->Value = Index;
		}
	}
	Comp->BuildTreeIfOutdated(/*bAsync*/ true, /*bForceUpdate*/ false);
	return true;
}

// ============================================================================ Blocking trunk colliders

void AExoTreeWorldActor::UpdateColliders(const TArray<FExoTreeColliderDesc>& Desired)
{
	if (!GetWorld() || !Root)
	{
		return;
	}

	// 1) Release colliders whose tree is no longer desired (felled, damaged, streamed out).
	TSet<uint64> DesiredIds;
	DesiredIds.Reserve(Desired.Num());
	for (const FExoTreeColliderDesc& D : Desired)
	{
		if (D.TreeId != 0)
		{
			DesiredIds.Add(D.TreeId);
		}
	}
	for (auto It = TreeCollider.CreateIterator(); It; ++It)
	{
		if (DesiredIds.Contains(It.Key()))
		{
			continue;
		}
		const int32 Slot = It.Value();
		if (ColliderPool.IsValidIndex(Slot) && ColliderPool[Slot])
		{
			ColliderPool[Slot]->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
		if (PoolTreeId.IsValidIndex(Slot))
		{
			PoolTreeId[Slot] = 0;
			FreeColliderSlots.AddUnique(Slot);
		}
		It.RemoveCurrent();
	}

	// 2) Assign free (or newly created) capsules to the new trees.
	for (const FExoTreeColliderDesc& D : Desired)
	{
		if (D.TreeId == 0 || TreeCollider.Contains(D.TreeId))
		{
			continue;
		}
		int32 Slot = INDEX_NONE;
		while (FreeColliderSlots.Num() > 0 && Slot == INDEX_NONE)
		{
			const int32 Candidate = FreeColliderSlots.Pop(EAllowShrinking::No);
			if (ColliderPool.IsValidIndex(Candidate) && PoolTreeId.IsValidIndex(Candidate) && PoolTreeId[Candidate] == 0)
			{
				Slot = Candidate;
			}
		}
		if (Slot == INDEX_NONE)
		{
			UCapsuleComponent* Capsule = NewObject<UCapsuleComponent>(this, MakeUniqueObjectName(this, UCapsuleComponent::StaticClass(), TEXT("TrunkCollider")));
			if (!Capsule)
			{
				continue;
			}
			Capsule->SetMobility(EComponentMobility::Movable);
			Capsule->SetupAttachment(Root);
			Capsule->InitCapsuleSize(30.0f, 180.0f);
			Capsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Capsule->SetCollisionObjectType(ECC_WorldStatic);
			Capsule->SetCollisionResponseToAllChannels(ECR_Ignore);
			Capsule->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);
			Capsule->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Block);
			Capsule->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
			Capsule->SetGenerateOverlapEvents(false);
			Capsule->SetCanEverAffectNavigation(false);
			Capsule->SetHiddenInGame(true);
			Capsule->RegisterComponent();
			Slot = ColliderPool.Add(Capsule);
			PoolTreeId.Add(0);
		}
		UCapsuleComponent* Capsule = ColliderPool[Slot];
		if (!Capsule)
		{
			continue;
		}
		Capsule->SetCapsuleSize(FMath::Clamp(D.RadiusCm, 8.0f, 120.0f), FMath::Max(D.HalfHeightCm, D.RadiusCm + 2.0f), true);
		Capsule->SetWorldLocation(D.BasePos + FVector(0.0, 0.0, FMath::Max(D.HalfHeightCm, D.RadiusCm + 2.0f) + 2.0f));
		Capsule->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		PoolTreeId[Slot] = D.TreeId;
		TreeCollider.Add(D.TreeId, Slot);
	}
}

void AExoTreeWorldActor::ClearColliders()
{
	for (int32 Slot = 0; Slot < ColliderPool.Num(); ++Slot)
	{
		if (ColliderPool[Slot])
		{
			ColliderPool[Slot]->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
		if (PoolTreeId.IsValidIndex(Slot))
		{
			PoolTreeId[Slot] = 0;
		}
	}
	TreeCollider.Reset();
	FreeColliderSlots.Reset();
	for (int32 Slot = ColliderPool.Num() - 1; Slot >= 0; --Slot)
	{
		FreeColliderSlots.Add(Slot);
	}
}

void AExoTreeWorldActor::RemoveAllTrees()
{
	ClearColliders();
	for (int32 V = 0; V < Components.Num(); ++V)
	{
		if (Components[V])
		{
			Components[V]->ClearInstances();
		}
		IndexToTreeId[V].Reset();
	}
	TreeToInstance.Reset();
}

int32 AExoTreeWorldActor::GetInstanceCount() const
{
	int32 Count = 0;
	for (const UHierarchicalInstancedStaticMeshComponent* Comp : Components)
	{
		if (Comp)
		{
			Count += Comp->GetInstanceCount();
		}
	}
	return Count;
}

UHierarchicalInstancedStaticMeshComponent* AExoTreeWorldActor::GetComponent(uint8 Variant) const
{
	const int32 V = FMath::Clamp(static_cast<int32>(Variant), 0, Components.Num() - 1);
	return Components.IsValidIndex(V) ? Components[V].Get() : nullptr;
}

void AExoTreeWorldActor::RebuildOutdated()
{
	for (UHierarchicalInstancedStaticMeshComponent* Comp : Components)
	{
		if (Comp)
		{
			Comp->BuildTreeIfOutdated(/*bAsync*/ true, /*bForceUpdate*/ false);
		}
	}
}
