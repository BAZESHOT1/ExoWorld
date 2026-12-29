#include "Trees/ExoTreeWorldActor.h"
#include "Core/ExoLog.h"
#include "Trees/ExoTreeMaterials.h"
#include "Trees/ExoTreeRegistry.h"
#include "Vegetation/ExoVegPerf.h"

#include "Components/CapsuleComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "UnrealEngine.h"

namespace
{
	// ============================================================================ Stage 5.7 OPT-VEG cvars
	// All accept -1 = auto (derive from the active quality preset, see Vegetation/ExoVegPerf.h); explicit values >= 0 win.

	/** Camera distance (cm) beyond which tree wind WPO is not evaluated / VSM pages can be cached. Auto: 6000 / 8500 / 11000 / 13000. */
	TAutoConsoleVariable<float> CVarExoTreeWPOCullCm(
		TEXT("Exo.Tree.WPO.CullCm"),
		-1.0f,
		TEXT("Stage 5.7 OPT-VEG: camera distance in cm beyond which Black Alder tree World Position Offset (wind sway) is ")
		TEXT("disabled (0 = never disable WPO). Clamped to 92% of the tree cull distance. Beyond this distance the tree ")
		TEXT("HISM instances skip the WPO vertex work in the base pass and their VSM shadow pages stop invalidating ")
		TEXT("(VirtualShadowMapIsWPOAllowed -> cacheable). -1 = auto from quality preset (Low 6000, Medium 8500, High 11000, Ultra 13000)."),
		ECVF_Default);
	const float GTreeWPOCullAutoCm[4] = { 6000.0f, 8500.0f, 11000.0f, 13000.0f };

	/** Tree WPO velocity output into the separate velocity pass. Default 0 = skip (calm slow sway, no motion vectors). */
	TAutoConsoleVariable<int32> CVarExoTreeWPOVelocity(
		TEXT("Exo.Tree.WPO.Velocity"),
		0,
		TEXT("Stage 5.7 OPT-VEG: 1 = tree wind WPO writes velocity (tree HISM renders into the velocity pass, old behaviour); ")
		TEXT("0 = trees skip the velocity pass (default; calm alder sway is slow, so missing motion vectors only mean a faint ")
		TEXT("TAA/TSR softness on the canopy edge)."),
		ECVF_Default);

	/** Multiplier on the tree HISM cull distance (FarCullCm + 1500 cm). */
	TAutoConsoleVariable<float> CVarExoTreeCullScale(
		TEXT("Exo.Tree.CullScale"),
		1.0f,
		TEXT("Stage 5.7 OPT-VEG: multiplies the Black Alder tree HISM cull distance (FarCullCm + 1500 cm; clamped 0.25..2.0, ")
		TEXT("default 1.0 = legacy per-quality distances: Low 165 m, Medium 200 m, High 235 m, Ultra 285 m)."),
		ECVF_Default);
}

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
	Growing.SetNum(NumVariants);
	GrowthDirty.SetNumZeroed(NumVariants);
}

void AExoTreeWorldActor::SetFarCullDistanceCm(float InFarCm)
{
	FarCullCm = FMath::Clamp(InFarCm, 2000.0f, 60000.0f);
	// Re-applies cull distance (with Exo.Tree.CullScale) + WPO disable distance + WPO velocity to every component.
	ApplyPerfSettings(true);
}

int32 AExoTreeWorldActor::ResolveEndCullCm() const
{
	const float CullScale = FMath::Clamp(AppliedTreeCullScale, 0.02f, 4.0f);
	return FMath::Max(1, FMath::RoundToInt((FarCullCm + 1500.0f) * CullScale));
}

int32 AExoTreeWorldActor::ResolveWPODisableDistanceCm(int32 EndCull) const
{
	if (AppliedTreeWPOCullCm <= 0)
	{
		return 0; // WPO never disabled (legacy)
	}
	// Clamped to 92% of the tree cull distance so the disable point always lies inside the visible ring.
	const int32 MaxDisableCm = FMath::Max(100, FMath::RoundToInt(static_cast<float>(FMath::Max(1, EndCull)) * 0.92f));
	return FMath::Clamp(AppliedTreeWPOCullCm, 100, MaxDisableCm);
}

void AExoTreeWorldActor::ApplyPerfSettings(bool bForce)
{
	// Stage 5.7 OPT-VEG: resolve cvars -> effective values (negative cvar = auto from the quality preset).
	const int32 WPOCullCm = FMath::Clamp(FMath::RoundToInt(ExoVegPerf::ResolveAuto(CVarExoTreeWPOCullCm.GetValueOnGameThread(), GTreeWPOCullAutoCm)), 0, 200000);
	const int32 WPOVelocity = CVarExoTreeWPOVelocity.GetValueOnGameThread() != 0 ? 1 : 0;
	const float CullScale = FMath::Clamp(CVarExoTreeCullScale.GetValueOnGameThread(), 0.25f, 2.0f);

	const bool bHadValues = bPerfSettingsValid;
	const bool bDiffers = !bHadValues
		|| WPOCullCm != AppliedTreeWPOCullCm
		|| WPOVelocity != AppliedTreeWPOVelocity
		|| !FMath::IsNearlyEqual(CullScale, AppliedTreeCullScale, 0.001f);
	if (!bForce && !bDiffers)
	{
		return;
	}

	AppliedTreeWPOCullCm = WPOCullCm;
	AppliedTreeWPOVelocity = WPOVelocity;
	AppliedTreeCullScale = CullScale;
	bPerfSettingsValid = true;

	for (UHierarchicalInstancedStaticMeshComponent* Comp : Components)
	{
		ApplyPerfToComponent(Comp);
	}

	if (bHadValues && bDiffers)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoTreePerf: wpoDisableCm=%d wpoWritesVelocity=%d cullScale=%.2f (auto resolved from %s preset) farCull=%d cm | %d HISM component(s) updated."),
			AppliedTreeWPOCullCm, AppliedTreeWPOVelocity, AppliedTreeCullScale, ExoVegPerf::PresetName(ExoVegPerf::GetQualityPresetIndex()), ResolveEndCullCm(), Components.Num());
	}
}

void AExoTreeWorldActor::ApplyPerfToComponent(UHierarchicalInstancedStaticMeshComponent* Comp) const
{
	if (Comp == nullptr)
	{
		return;
	}

	// Cull distance (with Exo.Tree.CullScale). SetCullDistances handles the render-thread update itself.
	const int32 EndCull = ResolveEndCullCm();
	Comp->SetCullDistances(0, EndCull);

	// WPO disable distance: read once when the primitive scene proxy is built (the runtime setter is a no-op for
	// non-Nanite static mesh proxies) -> rebuild the proxy when it changed.
	const int32 WPODisableCm = ResolveWPODisableDistanceCm(EndCull);
	if (Comp->GetWorldPositionOffsetDisableDistance() != WPODisableCm)
	{
		Comp->SetWorldPositionOffsetDisableDistance(WPODisableCm);
		Comp->MarkRenderStateDirty();
	}

	// WPO velocity output (velocity pass): also baked into the proxy at construction -> rebuild on change.
	const bool bWantWPOVelocity = AppliedTreeWPOVelocity != 0;
	if (Comp->bWorldPositionOffsetWritesVelocity != bWantWPOVelocity)
	{
		Comp->bWorldPositionOffsetWritesVelocity = bWantWPOVelocity;
		Comp->MarkRenderStateDirty();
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
	// Stage 5.7 OPT-VEG: refresh the cached perf cvar values before the new component is created so the proxy bakes
	// the final WPO disable distance / WPO velocity / cull distance at registration (no post-registration rebuild).
	ApplyPerfSettings(false);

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
	// Trees keep casting dynamic shadows (VSM): their canopy shadow is a major part of the forest look.
	Comp->SetCastShadow(true);
	Comp->SetReceivesDecals(false);
	Comp->bDisableCollision = true;
	Comp->bAffectDistanceFieldLighting = false;
	Comp->bAffectDynamicIndirectLighting = false;
	// Stage 5.7 OPT-VEG: trees never feed ray tracing (r.RayTracing is off in every preset; keeps Lumen/RT state lean).
	Comp->bVisibleInRayTracing = false;
	Comp->bAutoRebuildTreeOnInstanceChanges = false;
	// Stage 5.7 OPT-VEG: cull distance (incl. Exo.Tree.CullScale), wind WPO disable distance and WPO velocity output are
	// baked before RegisterComponent() (non-Nanite proxies only read the WPO settings at proxy construction).
	const int32 EndCull = ResolveEndCullCm();
	Comp->SetCullDistances(0, EndCull);
	Comp->WorldPositionOffsetDisableDistance = ResolveWPODisableDistanceCm(EndCull);
	Comp->bWorldPositionOffsetWritesVelocity = AppliedTreeWPOVelocity != 0;
	Comp->RegisterComponent();
	Components[V] = Comp;
	return Comp;
}

bool AExoTreeWorldActor::AddTree(uint64 TreeId, uint8 Variant, const FVector& BasePos, float YawDeg, float Scale)
{
	if (TreeToInstance.Contains(TreeId))
	{
		return true; // already present
	}
	const uint8 V = static_cast<uint8>(FMath::Clamp(static_cast<int32>(Variant), 0, FMath::Max(0, Components.Num() - 1)));
	TArray<FTransform> One;
	TArray<uint64> OneId;
	One.Add(FTransform(FRotator(0.0f, YawDeg, 0.0f), BasePos, FVector(Scale)));
	OneId.Add(TreeId);
	return AddTrees(V, One, OneId) > 0;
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
	TArray<FTransform> FullTransforms;
	TArray<uint64> NewIds;
	NewTransforms.Reserve(Transforms.Num());
	FullTransforms.Reserve(Transforms.Num());
	NewIds.Reserve(TreeIds.Num());
	for (int32 i = 0; i < Transforms.Num(); ++i)
	{
		if (TreeIds[i] != 0 && !TreeToInstance.Contains(TreeIds[i]))
		{
			NewTransforms.Add(Transforms[i]);
			FullTransforms.Add(Transforms[i]);
			NewIds.Add(TreeIds[i]);
		}
	}
	if (NewTransforms.Num() == 0)
	{
		return 0;
	}

	// Stage 5.5 spawn-in growth: trees streamed in near the player are inserted at ~0.82-0.88 scale (same base
	// position / yaw) and grow to 1.0 over ~0.65-0.9 s; trees far beyond the cull distance (invisible) are
	// inserted at full scale directly. The first frame never shows a growing tree at full size.
	TArray<float> StartScales;
	StartScales.SetNumZeroed(NewIds.Num());
	TArray<float> Delays;
	TArray<float> Durations;
	Delays.SetNumZeroed(NewIds.Num());
	Durations.SetNumZeroed(NewIds.Num());
	bool bAnyGrowth = false;
	for (int32 i = 0; i < NewIds.Num(); ++i)
	{
		float S = 1.0f;
		if (bSpawnAnimEnabled)
		{
			const float BaseS = ComputeSpawnStartScale(static_cast<float>(FVector::Dist2D(FullTransforms[i].GetLocation(), GrowthFocusCm)));
			if (BaseS < 0.999f)
			{
				const uint64 Id = NewIds[i];
				uint64 H = Id ^ (Id >> 33);
				H *= 0xff51afd7ed558ccdULL;
				H ^= H >> 33;
				const float R0 = static_cast<float>(H & 0xFFFFu) / 65535.0f;
				const float R1 = static_cast<float>((H >> 16) & 0xFFFFu) / 65535.0f;
				const float R2 = static_cast<float>((H >> 32) & 0xFFFFu) / 65535.0f;
				S = 0.82f + 0.06f * R0;
				Delays[i] = 0.25f * R1;
				Durations[i] = 0.65f + 0.25f * R2;
			}
		}
		StartScales[i] = S;
		if (S < 0.999f)
		{
			NewTransforms[i].SetScale3D(FullTransforms[i].GetScale3D() * static_cast<double>(S));
			bAnyGrowth = true;
		}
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

	if (bAnyGrowth)
	{
		if (!Growing.IsValidIndex(V))
		{
			Growing.SetNum(Components.Num());
		}
		if (!GrowthDirty.IsValidIndex(V))
		{
			GrowthDirty.SetNumZeroed(Components.Num());
		}
		TArray<FGrowthInstance>& List = Growing[V];
		for (int32 i = 0; i < NewIds.Num(); ++i)
		{
			if (StartScales[i] >= 0.999f)
			{
				continue;
			}
			FGrowthInstance G;
			G.InstanceIndex = FirstIndex + i;
			G.TreeId = NewIds[i];
			G.FullTransform = FullTransforms[i];
			G.StartClock = GrowthClock;
			G.Delay = Delays[i];
			G.Duration = FMath::Max(0.1f, Durations[i]);
			G.StartScale = StartScales[i];
			G.bFinished = false;
			List.Add(G);
			++SpawnAnimatedTotal;
		}
		GrowthDirty[V] = true;
	}
	if (ExoStreamLogEnabled())
	{
		for (int32 i = 0; i < NewIds.Num(); ++i)
		{
			++GrowLogAdded;
			const float S = StartScales[i];
			if (S < 0.999f)
			{
				++GrowLogGrow;
				GrowLogMinStart = FMath::Min(GrowLogMinStart, S);
				GrowLogMaxStart = FMath::Max(GrowLogMaxStart, S);
			}
			else
			{
				++GrowLogFull;
			}
		}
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
		PatchGrowthOnRemove(V, Index, -1);
		return false;
	}
	const int32 LastIndex = Mirror.Num() - 1;
	const uint64 LastId = Mirror[LastIndex];
	Comp->RemoveInstance(Index); // HISM swap-removes the last instance into Index
	PatchGrowthOnRemove(V, Index, LastIndex != Index ? LastIndex : -1);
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
		if (Growing.IsValidIndex(V))
		{
			Growing[V].Reset();
		}
		if (GrowthDirty.IsValidIndex(V))
		{
			GrowthDirty[V] = false;
		}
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

// ============================================================================ Stage 5.5 spawn-in growth

float AExoTreeWorldActor::ComputeSpawnStartScale(float DistanceCm) const
{
	if (!bSpawnAnimEnabled)
	{
		return 1.0f;
	}
	// HISM instance cull distances are multiplied by r.ViewDistanceScale on the render thread (1.0 in this project).
	const float ViewScale = FMath::Clamp(FMath::Max(1.0f, GetCachedScalabilityCVars().ViewDistanceScale), 1.0f, 4.0f);
	const float EffFar = (FarCullCm + 1500.0f) * ViewScale;
	if (DistanceCm > EffFar + GrowthLeadCm)
	{
		return 1.0f; // beyond the cull distance + lead: invisible, insert mature (no per-frame growth cost)
	}
	return 0.84f;
}

void AExoTreeWorldActor::AdvanceSpawnAnimation(float DeltaSeconds)
{
	const double StartSeconds = FPlatformTime::Seconds();
	// Stage 5.7 OPT-VEG: live cvar poll (three cvar reads + compare; no-op unless Exo.Tree.WPO.CullCm /
	// Exo.Tree.WPO.Velocity / Exo.Tree.CullScale or the quality preset changed).
	ApplyPerfSettings(false);
	GrowthClock += FMath::Max(0.0f, DeltaSeconds);
	int32 Budget = 1500;
	constexpr double MaxFrameSeconds = 0.0008; // 0.8 ms

	for (int32 V = 0; V < Growing.Num(); ++V)
	{
		TArray<FGrowthInstance>& List = Growing[V];
		if (List.Num() == 0)
		{
			continue;
		}
		UHierarchicalInstancedStaticMeshComponent* Comp = Components.IsValidIndex(V) ? Components[V].Get() : nullptr;
		if (Comp == nullptr)
		{
			List.Reset();
			continue;
		}
		if (GrowthDirty.IsValidIndex(V) && GrowthDirty[V] && List.Num() > 1)
		{
			List.Sort([](const FGrowthInstance& A, const FGrowthInstance& B) { return A.InstanceIndex < B.InstanceIndex; });
			GrowthDirty[V] = false;
		}
		const int32 InstanceCount = Comp->GetInstanceCount();
		const int32 NumEntries = List.Num();
		int32 Read = 0;
		int32 Write = 0;
		bool bStop = false;
		while (Read < NumEntries)
		{
			if (List[Read].InstanceIndex < 0 || List[Read].InstanceIndex >= InstanceCount)
			{
				++Read;
				continue;
			}
			int32 RunEnd = Read + 1;
			while (RunEnd < NumEntries
				&& List[RunEnd].InstanceIndex == List[RunEnd - 1].InstanceIndex + 1
				&& List[RunEnd].InstanceIndex < InstanceCount)
			{
				++RunEnd;
			}
			const int32 RunLen = RunEnd - Read;
			if (Budget < RunLen || FPlatformTime::Seconds() - StartSeconds > MaxFrameSeconds)
			{
				for (int32 k = Read; k < NumEntries; ++k)
				{
					if (List[k].InstanceIndex >= 0 && List[k].InstanceIndex < InstanceCount)
					{
						if (Write != k)
						{
							List[Write] = List[k];
						}
						++Write;
					}
				}
				Read = NumEntries;
				bStop = true;
				break;
			}
			GrowthScratch.Reset();
			GrowthScratch.Reserve(RunLen);
			const int32 RunStart = List[Read].InstanceIndex;
			for (int32 k = Read; k < RunEnd; ++k)
			{
				FGrowthInstance& E = List[k];
				const float Age = GrowthClock - E.StartClock - E.Delay;
				float Factor;
				bool bDone = false;
				if (Age <= 0.0f)
				{
					Factor = E.StartScale;
				}
				else if (Age >= E.Duration)
				{
					Factor = 1.0f;
					bDone = true;
				}
				else
				{
					const float T = Age / E.Duration;
					const float Inv = 1.0f - T;
					const float Ease = 1.0f - Inv * Inv * Inv; // ease-out cubic
					Factor = FMath::Lerp(E.StartScale, 1.0f, Ease);
				}
				FTransform T = E.FullTransform;
				T.SetScale3D(E.FullTransform.GetScale3D() * static_cast<double>(Factor));
				GrowthScratch.Add(T);
				E.bFinished = bDone;
			}
			Comp->BatchUpdateInstancesTransforms(RunStart, GrowthScratch, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ false, /*bTeleport*/ true);
			Budget -= RunLen;
			for (int32 k = Read; k < RunEnd; ++k)
			{
				if (!List[k].bFinished)
				{
					if (Write != k)
					{
						List[Write] = List[k];
					}
					++Write;
				}
				else
				{
					++SpawnCompletedTotal;
				}
			}
			Read = RunEnd;
			if (bStop)
			{
				break;
			}
		}
		List.SetNum(Write, EAllowShrinking::No);
	}
	LastAnimMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
	if (ExoStreamLogEnabled() && GrowLogAdded > 0 && (StartSeconds - GrowLogLastReal) >= 0.25)
	{
		GrowLogLastReal = StartSeconds;
		UE_LOG(LogExoWorld, Log, TEXT("ExoTreeGrow: added=%d trees (growing=%d startScale %.2f..%.2f, full-size far=%d) growingNow=%d anim=%.2fms farCull=%.0f"),
			GrowLogAdded, GrowLogGrow, GrowLogGrow > 0 ? GrowLogMinStart : 1.0f, GrowLogGrow > 0 ? GrowLogMaxStart : 1.0f, GrowLogFull, GetGrowingInstanceCount(), LastAnimMs, FarCullCm + 1500.0f);
		GrowLogAdded = 0;
		GrowLogGrow = 0;
		GrowLogFull = 0;
		GrowLogMinStart = 1.0f;
		GrowLogMaxStart = 0.0f;
	}
}

void AExoTreeWorldActor::FinishAllSpawnAnimation(uint64 OnlyTreeId)
{
	for (int32 V = 0; V < Growing.Num(); ++V)
	{
		TArray<FGrowthInstance>& List = Growing[V];
		if (List.Num() == 0)
		{
			continue;
		}
		UHierarchicalInstancedStaticMeshComponent* Comp = Components.IsValidIndex(V) ? Components[V].Get() : nullptr;
		int32 Write = 0;
		for (int32 k = 0; k < List.Num(); ++k)
		{
			const FGrowthInstance& E = List[k];
			if (OnlyTreeId != 0 && E.TreeId != OnlyTreeId)
			{
				if (Write != k)
				{
					List[Write] = List[k];
				}
				++Write;
				continue;
			}
			if (Comp != nullptr)
			{
				Comp->UpdateInstanceTransform(E.InstanceIndex, E.FullTransform, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ false, /*bTeleport*/ true);
			}
			++SpawnCompletedTotal;
		}
		List.SetNum(Write, EAllowShrinking::No);
	}
}

int32 AExoTreeWorldActor::GetGrowingInstanceCount() const
{
	int32 Count = 0;
	for (const TArray<FGrowthInstance>& List : Growing)
	{
		Count += List.Num();
	}
	return Count;
}

void AExoTreeWorldActor::PatchGrowthOnRemove(int32 Variant, int32 RemovedIndex, int32 LastIndex)
{
	if (!Growing.IsValidIndex(Variant) || Growing[Variant].Num() == 0)
	{
		return;
	}
	TArray<FGrowthInstance>& List = Growing[Variant];
	for (int32 i = List.Num() - 1; i >= 0; --i)
	{
		const int32 Idx = List[i].InstanceIndex;
		if (Idx == RemovedIndex)
		{
			List.RemoveAtSwap(i, 1, EAllowShrinking::No);
		}
		else if (LastIndex >= 0 && Idx == LastIndex)
		{
			List[i].InstanceIndex = RemovedIndex;
			if (GrowthDirty.IsValidIndex(Variant))
			{
				GrowthDirty[Variant] = true;
			}
		}
	}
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
