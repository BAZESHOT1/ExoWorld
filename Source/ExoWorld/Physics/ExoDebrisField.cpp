#include "Physics/ExoDebrisField.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Water/ExoWaterSimulation.h"

namespace
{
	/** Native radius of the meshes used for debris (engine sphere = 50 cm; rock chunk meshes are authored at 1 m diameter). */
	constexpr float GBaseMeshRadiusMeters = 0.5f;

	// ---------------------------------------------------------------- Stage 3 water interaction
	/** Columns shallower than this (cm) are treated as dry for debris. */
	constexpr float GWaterMinColumnDepthCm = 1.0f;
	/** Probes live long enough to be observed floating / sinking / drifting. */
	constexpr float GProbeLifetimeSeconds = 60.0f;
	constexpr float GProbeMinDensityKgM3 = 50.0f;
	constexpr float GProbeMaxDensityKgM3 = 30000.0f;
	constexpr float GProbeMinSizeCm = 10.0f;
	constexpr float GProbeMaxSizeCm = 200.0f;
	/** Water drag tuning for pooled fragments (quadratic Cd, linear rate 1/s, angular rate 1/s). */
	constexpr float GFragWaterDragCoeff = 1.15f;
	constexpr float GFragLinearDragCoeff = 0.7f;
	constexpr float GFragAngularDragCoeff = 2.6f;
	/** Fraction of a fragment's weight that a sleeping body's net force must exceed to be woken. */
	constexpr float GWakeNetForceFraction = 0.02f;
	/** Water flow speed (cm/s) above which a sleeping fragment is woken to drift with the current. */
	constexpr float GWakeFlowSpeedCmS = 5.0f;

	constexpr int32 GMinPoolCapacity = 8;
	constexpr int32 GMaxPoolCapacity = 256;

	constexpr float GFallbackLifetimeSeconds = 22.0f;
	constexpr int32 GMaxFragmentsPerDig = 6;
	constexpr int32 GMaxCollapseFragments = 8;

	constexpr float GSoftMaterialSpeedScale = 0.65f;
	constexpr float GOreMaterialSpeedScale = 1.10f;

	FORCEINLINE uint32 ExoDebrisMix(uint32 X)
	{
		X ^= X >> 16;
		X *= 0x7FEB352Du;
		X ^= X >> 15;
		X *= 0x846CA68Bu;
		X ^= X >> 16;
		return X;
	}

	FORCEINLINE uint32 ExoDebrisSeedForDig(const FExoDigOp& Op)
	{
		uint32 Seed = 0xE70D3B17u;
		Seed = ExoDebrisMix(Seed ^ static_cast<uint32>(Op.Seed));
		Seed = ExoDebrisMix(Seed ^ (Op.Sequence * 2654435761u));
		Seed = ExoDebrisMix(Seed ^ static_cast<uint32>(FMath::RoundToInt(static_cast<double>(Op.Center.X))));
		Seed = ExoDebrisMix(Seed ^ (static_cast<uint32>(FMath::RoundToInt(static_cast<double>(Op.Center.Y))) * 73856093u));
		Seed = ExoDebrisMix(Seed ^ (static_cast<uint32>(FMath::RoundToInt(static_cast<double>(Op.Center.Z))) * 19349663u));
		return Seed;
	}

	FORCEINLINE uint32 ExoDebrisSeedForCollapse(const TArray<FExoCollapseFragmentHint>& Hints, int32 Count)
	{
		const FExoCollapseFragmentHint& First = Hints[0];
		uint32 Seed = 0x434F4C4Cu;
		Seed = ExoDebrisMix(Seed ^ static_cast<uint32>(FMath::RoundToInt(First.LocationCm.X)));
		Seed = ExoDebrisMix(Seed ^ (static_cast<uint32>(FMath::RoundToInt(First.LocationCm.Y)) * 73856093u));
		Seed = ExoDebrisMix(Seed ^ (static_cast<uint32>(FMath::RoundToInt(First.LocationCm.Z)) * 19349663u));
		Seed = ExoDebrisMix(Seed ^ (static_cast<uint32>(Count) * 83492791u) ^ static_cast<uint32>(First.Material));
		return Seed;
	}

	FORCEINLINE EExoMaterial SanitizeMaterial(EExoMaterial Material)
	{
		if (Material == EExoMaterial::Air || Material == EExoMaterial::Count)
		{
			return EExoMaterial::Stone;
		}
		return Material;
	}

	FORCEINLINE bool IsSoftMaterial(EExoMaterial Material)
	{
		const EExoMaterialType Type = FExoMaterialRegistry::Get(Material).Type;
		return Type == EExoMaterialType::Soil || Type == EExoMaterialType::Sand;
	}

	float GetConfiguredFragmentLifetime()
	{
		float Lifetime = GFallbackLifetimeSeconds;
		if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
		{
			if (FMath::IsFinite(Settings->FragmentLifetimeSeconds))
			{
				Lifetime = Settings->FragmentLifetimeSeconds;
			}
		}
		return FMath::Clamp(Lifetime, 3.0f, 180.0f);
	}
}

AExoDebrisField::AExoDebrisField()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;

	USceneComponent* RootComp = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComp->SetMobility(EComponentMobility::Movable);
	SetRootComponent(RootComp);

	SetCanBeDamaged(false);
}

void AExoDebrisField::Initialize(int32 MaxFragments, const TArray<UMaterialInterface*>& MaterialBySlot)
{
	// Allow re-initialisation: tear down any previous pool first.
	for (UStaticMeshComponent* OldComp : Pool)
	{
		if (OldComp)
		{
			OldComp->SetSimulatePhysics(false);
			OldComp->DestroyComponent();
		}
	}
	Pool.Reset();
	Slots.Reset();
	FreeList.Reset();
	ActiveCount = 0;
	InWaterCount = 0;
	NextRoundRobin = 0;
	WorldTime = 0.0;
	Capacity = 0;

	Capacity = FMath::Clamp(MaxFragments, GMinPoolCapacity, GMaxPoolCapacity);

	USceneComponent* RootComp = GetRootComponent();
	if (!RootComp)
	{
		// Defensive: the constructor always creates the root, but never assume it when called from a spawned actor.
		RootComp = NewObject<USceneComponent>(this);
		RootComp->SetMobility(EComponentMobility::Movable);
		SetRootComponent(RootComp);
		if (!RootComp->IsRegistered())
		{
			RootComp->RegisterComponent();
		}
	}

	// Material lookup table indexed by EExoMaterial. Missing entries stay null and fall back later.
	const int32 NumMaterialSlots = static_cast<int32>(EExoMaterial::Count);
	SlotMaterials.Reset();
	SlotMaterials.SetNum(NumMaterialSlots);
	for (int32 i = 0; i < NumMaterialSlots; ++i)
	{
		SlotMaterials[i] = MaterialBySlot.IsValidIndex(i) ? MaterialBySlot[i] : nullptr;
	}

	// Prefer authored rock chunk meshes; fall back to engine primitives so the pool always works.
	RockMeshes.Reset();
	{
		const TCHAR* RockPaths[] =
		{
			TEXT("/Game/Meshes/SM_RockChunk_0.SM_RockChunk_0"),
			TEXT("/Game/Meshes/SM_RockChunk_1.SM_RockChunk_1"),
			TEXT("/Game/Meshes/SM_RockChunk_2.SM_RockChunk_2")
		};
		for (const TCHAR* Path : RockPaths)
		{
			if (UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, Path, nullptr, LOAD_NoWarn | LOAD_Quiet))
			{
				RockMeshes.Add(Mesh);
			}
		}
		if (RockMeshes.Num() == 0)
		{
			const TCHAR* FallbackPaths[] =
			{
				TEXT("/Engine/BasicShapes/Icosahedron.Icosahedron"),
				TEXT("/Engine/BasicShapes/Sphere.Sphere"),
				TEXT("/Engine/BasicShapes/Cube.Cube")
			};
			for (const TCHAR* Path : FallbackPaths)
			{
				if (UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, Path, nullptr, LOAD_NoWarn | LOAD_Quiet))
				{
					RockMeshes.Add(Mesh);
					break;
				}
			}
		}
	}
	UStaticMesh* DefaultMesh = RockMeshes.Num() > 0 ? RockMeshes[0].Get() : nullptr;

	// Water probes use the engine unit cube (1 m side) so their size and volume are exact.
	ProbeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"), nullptr, LOAD_NoWarn | LOAD_Quiet);

	Pool.Reserve(Capacity);
	Slots.Reserve(Capacity);
	FreeList.Reserve(Capacity);

	for (int32 i = 0; i < Capacity; ++i)
	{
		UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(this);
		if (!Comp)
		{
			continue;
		}

		Comp->SetMobility(EComponentMobility::Movable);
		Comp->SetStaticMesh(DefaultMesh);
		Comp->AttachToComponent(RootComp, FAttachmentTransformRules::KeepRelativeTransform);

		// Pooled components start inert: no physics, no collision, hidden.
		Comp->SetSimulatePhysics(false);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetGenerateOverlapEvents(false);
		Comp->SetNotifyRigidBodyCollision(false);
		Comp->SetCanEverAffectNavigation(false);
		Comp->SetVisibility(false);
		Comp->SetHiddenInGame(true);
		Comp->RegisterComponent();

		const int32 Index = Pool.Add(Comp);
		FFractureSlot NewSlot;
		NewSlot.Component = Comp;
		NewSlot.SpawnTime = -1000.0f;
		NewSlot.Lifetime = GFallbackLifetimeSeconds;
		NewSlot.bActive = false;
		NewSlot.Material = EExoMaterial::Stone;
		Slots.Add(NewSlot);
		FreeList.Add(Index);
	}

	Capacity = Pool.Num();
	UE_LOG(LogExoMining, Log, TEXT("DebrisField initialized: %d pooled fragments, %d mesh(es), %d material slot(s)."), Capacity, RockMeshes.Num(), NumMaterialSlots);
}

UMaterialInterface* AExoDebrisField::FindSlotMaterial(EExoMaterial Material) const
{
	const int32 Index = static_cast<int32>(Material);
	if (SlotMaterials.IsValidIndex(Index) && SlotMaterials[Index])
	{
		return SlotMaterials[Index];
	}
	const int32 StoneIndex = static_cast<int32>(EExoMaterial::Stone);
	if (SlotMaterials.IsValidIndex(StoneIndex) && SlotMaterials[StoneIndex])
	{
		return SlotMaterials[StoneIndex];
	}
	for (UMaterialInterface* Mat : SlotMaterials)
	{
		if (Mat)
		{
			return Mat;
		}
	}
	return nullptr;
}

UStaticMeshComponent* AExoDebrisField::AcquireSlot(int32& OutIndex)
{
	OutIndex = INDEX_NONE;
	const int32 Num = FMath::Min(Pool.Num(), Slots.Num());
	if (Num <= 0)
	{
		return nullptr;
	}

	// 1) Prefer a free slot.
	while (FreeList.Num() > 0)
	{
		const int32 Cand = FreeList.Pop(EAllowShrinking::No);
		if (Cand >= 0 && Cand < Num && Pool[Cand] && !Slots[Cand].bActive)
		{
			OutIndex = Cand;
			NextRoundRobin = (Cand + 1) % Num;
			return Pool[Cand];
		}
	}

	// 2) Safety net: an inactive slot that somehow missed the free list.
	for (int32 i = 0; i < Num; ++i)
	{
		if (Pool[i] && !Slots[i].bActive)
		{
			OutIndex = i;
			NextRoundRobin = (i + 1) % Num;
			return Pool[i];
		}
	}

	// 3) Pool exhausted: recycle the oldest active fragment (ties resolved round-robin).
	int32 OldestIndex = INDEX_NONE;
	double OldestSpawnTime = TNumericLimits<double>::Max();
	const int32 RR = NextRoundRobin % Num;
	for (int32 Step = 0; Step < Num; ++Step)
	{
		const int32 i = (RR + Step) % Num;
		if (!Pool[i] || !Slots[i].bActive)
		{
			continue;
		}
		if (Slots[i].SpawnTime < OldestSpawnTime)
		{
			OldestSpawnTime = Slots[i].SpawnTime;
			OldestIndex = i;
		}
	}
	if (OldestIndex == INDEX_NONE)
	{
		return nullptr;
	}

	OutIndex = OldestIndex;
	NextRoundRobin = (OldestIndex + 1) % Num;
	// The stolen slot stays active: ActivateSlot sees bActive == true and keeps ActiveCount unchanged.
	return Pool[OldestIndex];
}

void AExoDebrisField::ActivateSlot(int32 Index, const FVector& LocationCm, const FVector& VelocityCmS, const FVector& AngularVelocityRadS, const FVector& Scale, EExoMaterial Material, float LifetimeSeconds, float DensityOverrideKgM3, bool bProbeBody)
{
	if (!Pool.IsValidIndex(Index) || !Slots.IsValidIndex(Index))
	{
		return;
	}
	UStaticMeshComponent* Comp = Pool[Index];
	if (!Comp)
	{
		return;
	}
	FFractureSlot& Slot = Slots[Index];

	const EExoMaterial VisualMat = SanitizeMaterial(Material);
	const FExoMaterialDef& Def = FExoMaterialRegistry::Get(VisualMat);
	const bool bSoft = IsSoftMaterial(VisualMat);
	float Density = (FMath::IsFinite(Def.Physical.DensityKgM3) && Def.Physical.DensityKgM3 > 0.0f) ? Def.Physical.DensityKgM3 : 2600.0f;
	if (bProbeBody && FMath::IsFinite(DensityOverrideKgM3) && DensityOverrideKgM3 > 0.0f)
	{
		Density = FMath::Clamp(DensityOverrideKgM3, GProbeMinDensityKgM3, GProbeMaxDensityKgM3);
	}

	const FVector SafeScale(
		FMath::Max(FMath::IsFinite(Scale.X) ? Scale.X : 0.1, 0.01),
		FMath::Max(FMath::IsFinite(Scale.Y) ? Scale.Y : 0.1, 0.01),
		FMath::Max(FMath::IsFinite(Scale.Z) ? Scale.Z : 0.1, 0.01));

	// Volume in m^3:
	//  - debris fragments: ellipsoid from the mesh's native radius (50 cm) and the per-axis scale;
	//  - water probes: the engine cube mesh is 1 m per side, so volume = sx * sy * sz m^3.
	const double SemiAxisXM = static_cast<double>(GBaseMeshRadiusMeters) * SafeScale.X;
	const double SemiAxisYM = static_cast<double>(GBaseMeshRadiusMeters) * SafeScale.Y;
	const double SemiAxisZM = static_cast<double>(GBaseMeshRadiusMeters) * SafeScale.Z;
	const double VolumeM3 = bProbeBody
		? (static_cast<double>(SafeScale.X) * SafeScale.Y * SafeScale.Z)
		: ((4.0 / 3.0) * UE_DOUBLE_PI * SemiAxisXM * SemiAxisYM * SemiAxisZM);
	const double VolumeCm3D = VolumeM3 * 1.0e6;
	// Probes keep a physically faithful mass (0.5..3000 kg) so equilibrium submerged fraction = density / 1000.
	// Debris keeps the original gameplay mass clamp (4..600 kg) for stable Chaos stacks.
	const float RawMassKg = static_cast<float>(static_cast<double>(Density) * VolumeM3);
	const float MassKg = bProbeBody ? FMath::Clamp(RawMassKg, 0.5f, 3000.0f) : FMath::Clamp(RawMassKg, 4.0f, 600.0f);

	// Mesh / material variation (slot index cycles through the loaded rock chunk meshes).
	if (bProbeBody)
	{
		UStaticMesh* Probe = ProbeMesh ? ProbeMesh.Get() : (RockMeshes.Num() > 0 ? RockMeshes[0].Get() : nullptr);
		if (Probe && Comp->GetStaticMesh() != Probe)
		{
			Comp->SetStaticMesh(Probe);
		}
	}
	else
	{
		const int32 NumMeshes = RockMeshes.Num();
		if (NumMeshes > 0)
		{
			UStaticMesh* Mesh = RockMeshes[Index % NumMeshes];
			if (Mesh && Comp->GetStaticMesh() != Mesh)
			{
				Comp->SetStaticMesh(Mesh);
			}
		}
	}
	if (UMaterialInterface* Mat = FindSlotMaterial(VisualMat))
	{
		Comp->SetMaterial(0, Mat);
	}

	// Stop simulation and collision while we teleport, rescale and retune the body.
	Comp->SetSimulatePhysics(false);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	const float RotPitch = static_cast<float>(Rng.FRandRange(-180.0, 180.0));
	const float RotYaw = static_cast<float>(Rng.FRandRange(-180.0, 180.0));
	const float RotRoll = static_cast<float>(Rng.FRandRange(-180.0, 180.0));
	Comp->SetWorldLocationAndRotation(LocationCm, FRotator(RotPitch, RotYaw, RotRoll), false, nullptr, ETeleportType::TeleportPhysics);
	Comp->SetWorldScale3D(SafeScale);
	Comp->SetVisibility(true);
	Comp->SetHiddenInGame(false);

	// Collision: blocks terrain, characters and other physics bodies, but stays invisible to
	// visibility / camera / mining traces (mining traces use ECC_WorldStatic) so surface picking
	// never hits a flying rock.
	Comp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Comp->SetCollisionObjectType(ECC_PhysicsBody);
	Comp->SetCollisionResponseToAllChannels(ECR_Block);
	Comp->SetCollisionResponseToChannel(ECC_Visibility, ECR_Ignore);
	Comp->SetCollisionResponseToChannel(ECC_Camera, ECR_Ignore);
	Comp->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Ignore);
	Comp->SetCollisionResponseToChannel(ECC_GameTraceChannel1, ECR_Ignore);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetNotifyRigidBodyCollision(false);

	Comp->SetMassOverrideInKg(NAME_None, MassKg, true);
	// Probes rely on water drag (Chaos damping stays small so the water model dominates).
	Comp->SetLinearDamping(bProbeBody ? 0.05f : (bSoft ? 0.75f : 0.35f));
	Comp->SetAngularDamping(bProbeBody ? 0.30f : (bSoft ? 1.85f : 1.10f));
	Comp->SetEnableGravity(true);

	Comp->SetSimulatePhysics(true);
	Comp->SetPhysicsLinearVelocity(VelocityCmS, false, NAME_None);
	Comp->SetPhysicsAngularVelocityInRadians(AngularVelocityRadS, false, NAME_None);
	Comp->WakeAllRigidBodies();

	// Stage 3 water body: Chaos pulls the rigid body down with MassKg * g; Tick adds buoyancy + drag.
	FExoBuoyancyBody NewBody;
	NewBody.MassKg = MassKg;
	NewBody.VolumeCm3 = static_cast<float>(VolumeCm3D);
	NewBody.HeightCm = bProbeBody
		? static_cast<float>(100.0 * SafeScale.Z)
		: static_cast<float>(100.0 * FMath::Pow(static_cast<double>(SafeScale.X) * SafeScale.Y * SafeScale.Z, 1.0 / 3.0));
	NewBody.DragAreaCm2 = bProbeBody
		? static_cast<float>(SafeScale.X * SafeScale.Y * 10000.0)
		: FMath::Pow(NewBody.VolumeCm3, 2.0f / 3.0f);
	NewBody.CenterOfMassOffsetCm = FVector::ZeroVector;
	NewBody.WaterDragCoeff = GFragWaterDragCoeff;
	NewBody.LinearDragCoeff = GFragLinearDragCoeff;
	NewBody.AngularDragCoeff = GFragAngularDragCoeff;
	NewBody.FloatHeightOffsetCm = 0.0f;
	Slot.WaterBody = NewBody;
	Slot.bInWater = false;
	Slot.bProbe = bProbeBody;

	Slot.Material = VisualMat;
	Slot.SpawnTime = static_cast<float>(WorldTime);
	Slot.Lifetime = FMath::Clamp(FMath::IsFinite(LifetimeSeconds) ? LifetimeSeconds : GFallbackLifetimeSeconds, 0.5f, 600.0f);
	if (!Slot.bActive)
	{
		Slot.bActive = true;
		++ActiveCount;
	}
}

int32 AExoDebrisField::SpawnWaterProbe(const FVector& LocationCm, float DensityKgM3, float SizeCm)
{
	if (Pool.Num() == 0 || Capacity <= 0)
	{
		return INDEX_NONE;
	}

	const float Density = FMath::Clamp(FMath::IsFinite(DensityKgM3) ? DensityKgM3 : ExoWaterPhysics::WaterDensityKgM3, GProbeMinDensityKgM3, GProbeMaxDensityKgM3);
	const float Size = FMath::Clamp(FMath::IsFinite(SizeCm) ? SizeCm : 40.0f, GProbeMinSizeCm, GProbeMaxSizeCm);
	const FVector SafeLocation = LocationCm.ContainsNaN() ? FVector::ZeroVector : LocationCm;

	int32 SlotIndex = INDEX_NONE;
	if (!AcquireSlot(SlotIndex))
	{
		return INDEX_NONE;
	}

	// Engine cube mesh is 1 m per side: scale = Size / 100.
	const float UniformScale = Size / 100.0f;
	ActivateSlot(SlotIndex, SafeLocation, FVector::ZeroVector, FVector::ZeroVector, FVector(UniformScale, UniformScale, UniformScale), EExoMaterial::Stone, GProbeLifetimeSeconds, Density, true);
	return SlotIndex;
}

void AExoDebrisField::SpawnForDig(const FExoDigOp& Op, EExoMaterial DominantMaterial, const TArray<EExoMaterial>& ExtraMaterials)
{
	if (Pool.Num() == 0 || Capacity <= 0)
	{
		return;
	}

	const EExoMaterial Dominant = SanitizeMaterial(DominantMaterial);
	const FExoMaterialDef& DominantDef = FExoMaterialRegistry::Get(Dominant);

	Rng.Initialize(static_cast<int32>(ExoDebrisSeedForDig(Op) & 0x7FFFFFFFu));

	const FVector Center = Op.Center;
	FVector Axis = Op.Axis;
	if (FMath::IsFinite(Axis.X) && FMath::IsFinite(Axis.Y) && FMath::IsFinite(Axis.Z) && !Axis.IsNearlyZero(1.0e-4))
	{
		Axis.Normalize();
	}
	else
	{
		Axis = FVector(0.0, 0.0, -1.0);
	}
	const FVector IntoCavity = -Axis; // away from the surface normal, towards the open cavity

	const float RadiusCm = FMath::Clamp(FMath::IsFinite(Op.RadiusCm) ? Op.RadiusCm : 90.0f, 30.0f, 400.0f);
	const float RadiusScale = RadiusCm / 90.0f;
	const float LifetimeBase = GetConfiguredFragmentLifetime();

	const int32 PerDig = FMath::Clamp(DominantDef.Mining.FragmentsPerDig, 0, 6);
	const int32 FragmentCount = FMath::Clamp(1 + FMath::RoundToInt(RadiusCm / 70.0f) + PerDig, 2, FMath::Min(GMaxFragmentsPerDig, Capacity));

	// Valid secondary materials (skip Air / duplicates of the dominant material).
	EExoMaterial Extras[8];
	int32 NumExtras = 0;
	for (const EExoMaterial Extra : ExtraMaterials)
	{
		if (NumExtras >= static_cast<int32>(UE_ARRAY_COUNT(Extras)))
		{
			break;
		}
		if (Extra != EExoMaterial::Air && Extra != EExoMaterial::Count && Extra != Dominant)
		{
			Extras[NumExtras++] = Extra;
		}
	}

	for (int32 i = 0; i < FragmentCount; ++i)
	{
		EExoMaterial Mat = Dominant;
		if (NumExtras > 0 && i >= 2 && (i % 2) == 0)
		{
			Mat = Extras[((i / 2) - 1) % NumExtras];
		}
		const FExoMaterialDef& Def = FExoMaterialRegistry::Get(Mat);
		const EExoMaterialType MatType = Def.Type;
		const float SpeedScale = (MatType == EExoMaterialType::Soil || MatType == EExoMaterialType::Sand)
			? GSoftMaterialSpeedScale
			: ((MatType == EExoMaterialType::Ore || MatType == EExoMaterialType::Crystal) ? GOreMaterialSpeedScale : 1.0f);
		const float FragScale = FMath::Clamp(Def.Mining.FragmentScale, 0.25f, 3.0f);

		// Sequenced RNG draws keep the result identical across compilers.
		const FVector RandomDir = Rng.GetUnitVector();
		const float SpawnDist = static_cast<float>(Rng.FRandRange(0.18, 0.55)) * RadiusCm;
		const float Speed = static_cast<float>(Rng.FRandRange(120.0, 320.0)) * SpeedScale;
		const float UpSpeed = static_cast<float>(Rng.FRandRange(80.0, 200.0)) * SpeedScale;
		const FVector AngularAxis = Rng.GetUnitVector();
		const float AngularDegPerSec = static_cast<float>(Rng.FRandRange(120.0, 600.0)) * SpeedScale;
		const float FragRadiusM = static_cast<float>(Rng.FRandRange(0.07, 0.17)) * RadiusScale * FragScale;
		const float ShapeY = static_cast<float>(Rng.FRandRange(0.72, 1.10));
		const float ShapeZ = static_cast<float>(Rng.FRandRange(0.60, 1.00));
		const float LifeJitter = static_cast<float>(Rng.FRandRange(0.85, 1.15));

		// Ejection direction: random spray biased out of the hole towards the cavity side.
		FVector OutDir = RandomDir * 0.75 + IntoCavity * 0.90 + FVector(0.0, 0.0, 0.40);
		OutDir = OutDir.GetSafeNormal();
		if (OutDir.IsNearlyZero())
		{
			OutDir = FVector(0.0, 0.0, 1.0);
		}

		const FVector SpawnLocation = Center + OutDir * SpawnDist;
		const FVector Velocity = OutDir * Speed + FVector(0.0, 0.0, UpSpeed) + IntoCavity * 60.0;
		const FVector AngularVelocity = AngularAxis * FMath::DegreesToRadians(AngularDegPerSec);

		// Uniform scale so the mesh has the requested physical radius (native mesh radius 0.5 m);
		// the Y/Z factors flatten the rock into an irregular chunk.
		const float ClampedRadiusM = FMath::Clamp(FragRadiusM, 0.03f, 0.45f);
		const float Uniform = 2.0f * ClampedRadiusM;
		const FVector Scale(Uniform, Uniform * ShapeY, Uniform * ShapeZ);

		int32 SlotIndex = INDEX_NONE;
		if (!AcquireSlot(SlotIndex))
		{
			break;
		}
		ActivateSlot(SlotIndex, SpawnLocation, Velocity, AngularVelocity, Scale, Mat, LifetimeBase * LifeJitter);
	}
}

void AExoDebrisField::SpawnCollapse(const TArray<FExoCollapseFragmentHint>& Hints, EExoMaterial DominantMaterial)
{
	if (Pool.Num() == 0 || Capacity <= 0 || Hints.Num() == 0)
	{
		return;
	}

	const EExoMaterial Dominant = SanitizeMaterial(DominantMaterial);
	const int32 Count = FMath::Min3(Hints.Num(), GMaxCollapseFragments, Capacity);
	Rng.Initialize(static_cast<int32>(ExoDebrisSeedForCollapse(Hints, Count) & 0x7FFFFFFFu));

	const float LifetimeBase = GetConfiguredFragmentLifetime() + 2.0f;

	for (int32 i = 0; i < Count; ++i)
	{
		const FExoCollapseFragmentHint& Hint = Hints[i];
		// Hints without a valid material inherit the dominant collapse material.
		const EExoMaterial Mat = (Hint.Material == EExoMaterial::Air || Hint.Material == EExoMaterial::Count) ? Dominant : Hint.Material;
		const FExoMaterialDef& Def = FExoMaterialRegistry::Get(Mat);
		const bool bSoft = IsSoftMaterial(Mat);
		const float FragScale = FMath::Clamp(Def.Mining.FragmentScale, 0.25f, 3.0f);
		const float HintScale = FMath::Clamp(FMath::IsFinite(Hint.Scale) ? Hint.Scale : 1.0f, 0.5f, 2.0f);

		const float JitterX = static_cast<float>(Rng.FRandRange(-22.0, 22.0));
		const float JitterY = static_cast<float>(Rng.FRandRange(-22.0, 22.0));
		const float JitterZ = static_cast<float>(Rng.FRandRange(-14.0, 14.0));
		const FVector RandomDir = Rng.GetUnitVector();
		const float Speed = static_cast<float>(Rng.FRandRange(80.0, 260.0)) * (bSoft ? 0.7f : 1.0f);
		const FVector AngularAxis = Rng.GetUnitVector();
		const float AngularDegPerSec = static_cast<float>(Rng.FRandRange(90.0, 360.0));
		const float BaseRadiusM = static_cast<float>(Rng.FRandRange(0.12, 0.30));
		const float ShapeY = static_cast<float>(Rng.FRandRange(0.70, 1.05));
		const float ShapeZ = static_cast<float>(Rng.FRandRange(0.60, 0.95));
		const float LifeJitter = static_cast<float>(Rng.FRandRange(0.90, 1.20));

		const FVector SpawnLocation = Hint.LocationCm + FVector(JitterX, JitterY, JitterZ);
		FVector MoveDir = RandomDir * 0.55 + FVector(0.0, 0.0, -0.85);
		MoveDir = MoveDir.GetSafeNormal();
		if (MoveDir.IsNearlyZero())
		{
			MoveDir = FVector(0.0, 0.0, -1.0);
		}
		const FVector Velocity = MoveDir * Speed + FVector(0.0, 0.0, -40.0);
		const FVector AngularVelocity = AngularAxis * FMath::DegreesToRadians(AngularDegPerSec);

		// Fallen blocks are chunkier than regular dig debris: 12..30 cm radius, nudged by hint scale.
		const float RadiusM = FMath::Clamp(BaseRadiusM * FragScale * (0.75f + 0.35f * HintScale), 0.08f, 0.42f);
		const float Uniform = 2.0f * RadiusM;
		const FVector Scale(Uniform, Uniform * ShapeY, Uniform * ShapeZ);

		int32 SlotIndex = INDEX_NONE;
		if (!AcquireSlot(SlotIndex))
		{
			break;
		}
		ActivateSlot(SlotIndex, SpawnLocation, Velocity, AngularVelocity, Scale, Mat, LifetimeBase * LifeJitter);
	}
}

void AExoDebrisField::DeactivateSlot(int32 Index)
{
	if (!Slots.IsValidIndex(Index))
	{
		return;
	}
	FFractureSlot& Slot = Slots[Index];
	if (UStaticMeshComponent* Comp = Pool.IsValidIndex(Index) ? Pool[Index].Get() : nullptr)
	{
		Comp->SetSimulatePhysics(false);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetVisibility(false);
		Comp->SetHiddenInGame(true);
	}
	if (Slot.bActive)
	{
		Slot.bActive = false;
		--ActiveCount;
		FreeList.AddUnique(Index);
	}
	Slot.bInWater = false;
	Slot.bProbe = false;
}

void AExoDebrisField::ApplyWaterForces(int32 Index, FFractureSlot& Slot, UExoWaterSubsystem* Water, int32& InOutInWaterCount)
{
	UStaticMeshComponent* Comp = (Water && Pool.IsValidIndex(Index)) ? Pool[Index].Get() : nullptr;
	if (!Comp || !Water)
	{
		Slot.bInWater = false;
		return;
	}

	// One cheap point query per active fragment; zero work for fragments in dry columns.
	const FVector LocationCm = Comp->GetComponentLocation();
	const FExoWaterQueryResult Query = Water->QueryWaterAt(LocationCm);
	if (Query.ColumnDepthCm <= GWaterMinColumnDepthCm)
	{
		Slot.bInWater = false;
		return;
	}

	const FVector LinearVelocity = Comp->GetPhysicsLinearVelocity();
	FExoBuoyancyResult Result;
	ExoWaterPhysics::ComputeBuoyancyAndDrag(Slot.WaterBody, LocationCm, LinearVelocity, Query, ExoWaterPhysics::GravityCmS2, Result);
	if (!Result.bInWater)
	{
		Slot.bInWater = false;
		return;
	}

	// Chaos gravity supplies WeightForce (SetEnableGravity(true)); only buoyancy + drag are added here.
	const FVector Force = Result.BuoyancyForce + Result.DragForce;
	const float WeightN = Slot.WaterBody.MassKg * ExoWaterPhysics::GravityCmS2;

	// Sleeping bodies ignore forces. Wake them only when the water really pushes them:
	//  - a buoyant body with net upward force (a submerged floater rising), or
	//  - moving water / large relative motion. A rock resting on a lake bed or a floating
	//    chip at equilibrium in still water stays asleep at zero cost.
	if (!Comp->IsAnyRigidBodyAwake())
	{
		const bool bNetUp = (Result.BuoyancyForce.Z + Result.WeightForce.Z) > GWakeNetForceFraction * WeightN;
		const bool bFlow = (Query.FlowSpeedCmS > GWakeFlowSpeedCmS)
			|| (Result.DragForce.Size() > GWakeNetForceFraction * WeightN && (Result.BuoyancyForce.Z + Result.WeightForce.Z) > -GWakeNetForceFraction * WeightN);
		if (!(bNetUp || bFlow))
		{
			Slot.bInWater = false;
			return;
		}
		Comp->WakeAllRigidBodies();
	}

	if (!Force.ContainsNaN() && !Force.IsNearlyZero(0.01f))
	{
		Comp->AddForce(Force, NAME_None, false);
	}

	if (Slot.WaterBody.AngularDragCoeff > 0.0f)
	{
		FVector Torque;
		ExoWaterPhysics::ComputeAngularDragTorque(Slot.WaterBody, Comp->GetPhysicsAngularVelocityInRadians(), Result.SubmergedFraction, Torque);
		if (!Torque.ContainsNaN() && !Torque.IsNearlyZero(0.01f))
		{
			Comp->AddTorqueInRadians(Torque, NAME_None, false);
		}
	}

	Slot.bInWater = true;
	++InOutInWaterCount;
}

void AExoDebrisField::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (FMath::IsFinite(DeltaSeconds) && DeltaSeconds > 0.0f)
	{
		// Ignore huge hitches so a paused / debugger-stopped frame does not wipe the pool.
		WorldTime += static_cast<double>(FMath::Min(DeltaSeconds, 0.5f));
	}

	if (ActiveCount <= 0)
	{
		InWaterCount = 0;
		return;
	}

	// Stage 3: water subsystem resolved once per tick (null-safe in worlds without water).
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	int32 NewInWaterCount = 0;

	const int32 Num = FMath::Min(Pool.Num(), Slots.Num());
	for (int32 i = 0; i < Num; ++i)
	{
		FFractureSlot& Slot = Slots[i];
		if (!Slot.bActive)
		{
			continue;
		}
		// Sleeping fragments stay alive until their lifetime expires (Chaos handles the sleep).
		if (WorldTime - static_cast<double>(Slot.SpawnTime) > static_cast<double>(Slot.Lifetime))
		{
			DeactivateSlot(i);
			continue;
		}
		// Stage 3: buoyancy + drag for fragments in water (pooled, allocation-free).
		if (Water)
		{
			ApplyWaterForces(i, Slot, Water, NewInWaterCount);
		}
		else
		{
			Slot.bInWater = false;
		}
	}
	InWaterCount = NewInWaterCount;
	ActiveCount = FMath::Clamp(ActiveCount, 0, Num);
	InWaterCount = FMath::Clamp(InWaterCount, 0, ActiveCount);
}

void AExoDebrisField::CullDistant(const FVector& FocusCm, float MaxDistanceCm)
{
	if (ActiveCount <= 0 || !FMath::IsFinite(MaxDistanceCm))
	{
		return;
	}

	const double MaxDist = static_cast<double>(FMath::Max(MaxDistanceCm, 0.0f));
	const double MaxDistSq = MaxDist * MaxDist;
	const int32 Num = FMath::Min(Pool.Num(), Slots.Num());

	for (int32 i = 0; i < Num; ++i)
	{
		FFractureSlot& Slot = Slots[i];
		if (!Slot.bActive)
		{
			continue;
		}
		UStaticMeshComponent* Comp = Pool[i];
		if (!Comp)
		{
			DeactivateSlot(i);
			continue;
		}
		if (FVector::DistSquared(Comp->GetComponentLocation(), FocusCm) > MaxDistSq)
		{
			DeactivateSlot(i);
		}
	}
	ActiveCount = FMath::Clamp(ActiveCount, 0, Num);
	InWaterCount = FMath::Clamp(InWaterCount, 0, ActiveCount);
}

void AExoDebrisField::RecycleAll()
{
	const int32 Num = FMath::Min(Pool.Num(), Slots.Num());
	for (int32 i = 0; i < Num; ++i)
	{
		DeactivateSlot(i);
		if (Slots.IsValidIndex(i))
		{
			Slots[i].SpawnTime = -1000.0f;
			Slots[i].bInWater = false;
		}
	}

	ActiveCount = 0;
	InWaterCount = 0;
	NextRoundRobin = 0;
	FreeList.Reset();
	FreeList.Reserve(Num);
	for (int32 i = 0; i < Num; ++i)
	{
		FreeList.Add(i);
	}
}
