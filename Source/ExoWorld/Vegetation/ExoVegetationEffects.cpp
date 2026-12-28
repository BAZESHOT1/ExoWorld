#include "Vegetation/ExoVegetationEffects.h"

#include "Core/ExoLog.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundBase.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	/** Basic shape cube: 100 cm, centred on its origin. Chip scale is SizeCm / 100. */
	const TCHAR* GChipCubePath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* GVegFxBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	const TCHAR* GVegFxCutWoodMaterialPath = TEXT("/Game/Materials/Vegetation/MI_CutWood.MI_CutWood");

	/** Kinematic chip gravity (cm/s^2). Slightly above 980 so chips feel snappy. */
	constexpr float GChipGravity = 1080.0f;

	/** Hide transform (zero scale) for unused instances in the ISM pools. */
	FORCEINLINE FTransform HiddenChipTransform()
	{
		return FTransform(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector);
	}

	UMaterialInterface* MakeFallbackColorMaterial(UObject* Outer, const FLinearColor& Color)
	{
		UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GVegFxBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!Base)
		{
			return nullptr;
		}
		UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Base, Outer);
		if (MID)
		{
			// BasicShapeMaterial exposes a "Color" vector parameter; harmless if an engine update renames it.
			MID->SetVectorParameterValue(FName(TEXT("Color")), Color);
		}
		return MID;
	}

	// ------------------------------------------------------------------------------------------
	// Sound cache. Intentionally leaked pointers: keeps strong UObject references alive for the
	// process lifetime without relying on static destructor ordering at engine shutdown.
	// ------------------------------------------------------------------------------------------
	struct FVegSoundCache
	{
		TMap<FString, TStrongObjectPtr<USoundBase>> Loaded;
		TSet<FString> Missing;
	};

	FVegSoundCache& GetVegSoundCache()
	{
		static FVegSoundCache* Cache = new FVegSoundCache();
		return *Cache;
	}

	USoundAttenuation* GetVegSoundAttenuation()
	{
		static TStrongObjectPtr<USoundAttenuation>* Holder = nullptr;
		if (!Holder)
		{
			USoundAttenuation* Obj = NewObject<USoundAttenuation>(GetTransientPackage(), NAME_None, RF_Transient);
			Obj->Attenuation.bAttenuate = true;
			Obj->Attenuation.bSpatialize = true;
			Obj->Attenuation.DistanceAlgorithm = EAttenuationDistanceModel::NaturalSound;
			Obj->Attenuation.AttenuationShape = EAttenuationShape::Sphere;
			Obj->Attenuation.AttenuationShapeExtents = FVector(600.0f, 0.0f, 0.0f);
			Obj->Attenuation.FalloffDistance = 6500.0f;
			Obj->Attenuation.dBAttenuationAtMax = -60.0f;
			Holder = new TStrongObjectPtr<USoundAttenuation>(Obj);
		}
		return Holder->Get();
	}
}

namespace ExoVegAudio
{
	USoundBase* LoadVegSound(const FString& SoundName)
	{
		if (SoundName.IsEmpty())
		{
			return nullptr;
		}
		FVegSoundCache& Cache = GetVegSoundCache();
		if (const TStrongObjectPtr<USoundBase>* Found = Cache.Loaded.Find(SoundName))
		{
			return Found->Get();
		}
		if (Cache.Missing.Contains(SoundName))
		{
			return nullptr;
		}

		const FString Path = FString::Printf(TEXT("/Game/Audio/Vegetation/%s.%s"), *SoundName, *SoundName);
		USoundBase* Sound = LoadObject<USoundBase>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!Sound)
		{
			Cache.Missing.Add(SoundName);
			UE_LOG(LogExoWorld, Verbose, TEXT("Vegetation sound '%s' not found; playing silent."), *SoundName);
			return nullptr;
		}
		Cache.Loaded.Add(SoundName, TStrongObjectPtr<USoundBase>(Sound));
		return Sound;
	}

	void PlayVegSoundAt(const UObject* WorldContextObject, const FString& SoundName, const FVector& LocationCm, float Volume, float Pitch)
	{
		if (!WorldContextObject)
		{
			return;
		}
		USoundBase* Sound = LoadVegSound(SoundName);
		if (!Sound)
		{
			return;
		}
		// Passing a transient sphere-attenuation object guarantees 3D spatialisation even when the
		// SoundWave asset itself has no attenuation settings configured.
		UGameplayStatics::PlaySoundAtLocation(WorldContextObject, Sound, LocationCm, FRotator::ZeroRotator, Volume, Pitch, 0.0f, GetVegSoundAttenuation());
	}

	void PlayRandomVegSound(const UObject* WorldContextObject, const FString& BaseName, int32 FirstIndex, int32 LastIndex, const FVector& LocationCm, float Volume, float PitchJitter)
	{
		const int32 Lo = FMath::Min(FirstIndex, LastIndex);
		const int32 Hi = FMath::Max(FirstIndex, LastIndex);
		const int32 Variant = FMath::RandRange(Lo, Hi);
		const FString SoundName = FString::Printf(TEXT("%s_%d"), *BaseName, Variant);
		const float Pitch = 1.0f + FMath::FRandRange(-FMath::Abs(PitchJitter), FMath::Abs(PitchJitter));
		PlayVegSoundAt(WorldContextObject, SoundName, LocationCm, Volume, Pitch);
	}
}

// ============================================================================ Component

UExoVegetationEffectsComponent::UExoVegetationEffectsComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;
	bAutoActivate = true;
}

void UExoVegetationEffectsComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ClearChips();
	Super::EndPlay(EndPlayReason);
}

void UExoVegetationEffectsComponent::EnsureRng(uint8 Seed)
{
	if (Seed != 0)
	{
		Rng.Initialize(static_cast<int32>((static_cast<uint32>(Seed) * 2654435761u) ^ 0x5bd1e995u));
		bRngSeeded = true;
	}
	else if (!bRngSeeded)
	{
		Rng.GenerateNewSeed();
		bRngSeeded = true;
	}
}

UMaterialInterface* UExoVegetationEffectsComponent::GetChipMaterial(bool bFoliage)
{
	if (bFoliage)
	{
		if (!FoliageChipMaterial)
		{
			// Needles / leaf litter: earthy green. No dedicated /Game asset is assumed.
			FoliageChipMaterial = MakeFallbackColorMaterial(this, FLinearColor(0.16f, 0.27f, 0.10f));
		}
		return FoliageChipMaterial;
	}

	if (!WoodChipMaterial)
	{
		WoodChipMaterial = LoadObject<UMaterialInterface>(nullptr, GVegFxCutWoodMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!WoodChipMaterial)
		{
			// Fallback: warm light wood (matches the cut-notch fallback colour).
			WoodChipMaterial = MakeFallbackColorMaterial(this, FLinearColor(0.55f, 0.38f, 0.20f));
		}
	}
	return WoodChipMaterial;
}

UInstancedStaticMeshComponent* UExoVegetationEffectsComponent::EnsurePool(bool bFoliage)
{
	TObjectPtr<UInstancedStaticMeshComponent>& Slot = bFoliage ? FoliageInstances : WoodInstances;
	if (Slot)
	{
		return Slot;
	}

	AActor* Owner = GetOwner();
	UWorld* World = GetWorld();
	if (!Owner || !World || !World->IsGameWorld())
	{
		return nullptr;
	}
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, GChipCubePath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Cube)
	{
		return nullptr;
	}

	UInstancedStaticMeshComponent* Pool = NewObject<UInstancedStaticMeshComponent>(Owner, NAME_None, RF_Transient);
	Pool->SetMobility(EComponentMobility::Movable);
	Pool->SetStaticMesh(Cube);
	if (UMaterialInterface* Mat = GetChipMaterial(bFoliage))
	{
		Pool->SetMaterial(0, Mat);
	}
	Pool->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Pool->SetGenerateOverlapEvents(false);
	Pool->SetCastShadow(false);
	Pool->bAffectDistanceFieldLighting = false;
	Pool->bAffectDynamicIndirectLighting = false;
	Pool->bReceivesDecals = false;
	Pool->SetCanEverAffectNavigation(false);
	// The pools live in world space (absolute transform, no attachment) so chips do not rotate
	// with the tree actor while it falls. Instance transforms are therefore world-space.
	Pool->SetUsingAbsoluteLocation(true);
	Pool->SetUsingAbsoluteRotation(true);
	Pool->SetUsingAbsoluteScale(true);
	Owner->AddInstanceComponent(Pool);
	Pool->RegisterComponent();
	Pool->SetWorldTransform(FTransform::Identity);

	TArray<FTransform> Hidden;
	Hidden.Init(HiddenChipTransform(), MaxChips);
	Pool->AddInstances(Hidden, false, false, false);
	Pool->UpdateBounds();
	Pool->MarkRenderStateDirty();

	Slot = Pool;
	return Pool;
}

void UExoVegetationEffectsComponent::WriteChip(const FChip& Chip)
{
	UInstancedStaticMeshComponent* Pool = Chip.bFoliage ? FoliageInstances.Get() : WoodInstances.Get();
	if (!Pool || Chip.PoolIndex < 0 || Chip.PoolIndex >= MaxChips)
	{
		return;
	}
	if (Chip.bActive)
	{
		const float Remaining = Chip.Life - Chip.Age;
		const float Fade = FMath::Clamp(Remaining / 0.18f, 0.0f, 1.0f); // shrink during the last 0.18 s
		const float Scale = (Chip.SizeCm / 100.0f) * Fade;
		// Splinter proportions: elongated along local X, thin along Z.
		const FTransform Xf(Chip.Rot, Chip.Pos, FVector(Scale, Scale * 0.62f, Scale * 0.38f));
		Pool->UpdateInstanceTransform(Chip.PoolIndex, Xf, false, false, true);
	}
	else
	{
		Pool->UpdateInstanceTransform(Chip.PoolIndex, HiddenChipTransform(), false, false, true);
	}
	bPoolDirty[Chip.bFoliage ? 1 : 0] = true;
}

void UExoVegetationEffectsComponent::FlushPool(bool bFoliage)
{
	const int32 Style = bFoliage ? 1 : 0;
	if (!bPoolDirty[Style])
	{
		return;
	}
	bPoolDirty[Style] = false;
	UInstancedStaticMeshComponent* Pool = bFoliage ? FoliageInstances.Get() : WoodInstances.Get();
	if (Pool)
	{
		Pool->UpdateBounds();
		Pool->MarkRenderStateDirty();
	}
}

void UExoVegetationEffectsComponent::DeactivateChip(FChip& Chip)
{
	if (!Chip.bActive)
	{
		return;
	}
	Chip.bActive = false;
	ActiveChipCount = FMath::Max(0, ActiveChipCount - 1);
	WriteChip(Chip);
	if (ActiveChipCount == 0)
	{
		// Last chip died outside TickComponent (e.g. reuse): make sure the hidden state is pushed.
		FlushPool(false);
		FlushPool(true);
		SetComponentTickEnabled(false);
	}
}

void UExoVegetationEffectsComponent::SpawnOne(const FVector& Origin, const FVector& Velocity, bool bFoliage, float SizeCm, float LifeSeconds)
{
	if (!EnsurePool(bFoliage))
	{
		return;
	}

	const int32 Style = bFoliage ? 1 : 0;
	const int32 SlotIndex = PoolCursor[Style] % MaxChips;
	PoolCursor[Style] = (PoolCursor[Style] + 1) % MaxChips;

	// 1) If a live chip already renders into this pool slot, take over its record.
	FChip* Target = nullptr;
	for (FChip& Chip : Chips)
	{
		if (Chip.bActive && Chip.bFoliage == bFoliage && Chip.PoolIndex == SlotIndex)
		{
			Target = &Chip;
			break;
		}
	}
	// 2) Otherwise take a free record.
	if (!Target)
	{
		for (FChip& Chip : Chips)
		{
			if (!Chip.bActive)
			{
				Target = &Chip;
				break;
			}
		}
	}
	// 3) Budget exhausted (both pools full): recycle the chip closest to the end of its life.
	if (!Target)
	{
		float BestRemaining = TNumericLimits<float>::Max();
		for (FChip& Chip : Chips)
		{
			const float Remaining = Chip.Life - Chip.Age;
			if (Chip.bActive && Remaining < BestRemaining)
			{
				BestRemaining = Remaining;
				Target = &Chip;
			}
		}
	}
	if (!Target)
	{
		return;
	}
	if (Target->bActive)
	{
		DeactivateChip(*Target);
	}

	FChip& Chip = *Target;
	Chip = FChip();
	Chip.bActive = true;
	Chip.bFoliage = bFoliage;
	Chip.PoolIndex = SlotIndex;
	Chip.Pos = Origin;
	Chip.Vel = Velocity;
	Chip.Age = 0.0f;
	Chip.Life = FMath::Max(0.15f, LifeSeconds);
	Chip.SizeCm = FMath::Clamp(SizeCm, 1.5f, 8.0f);
	Chip.Axis = FVector(Rng.FRandRange(-1.0f, 1.0f), Rng.FRandRange(-1.0f, 1.0f), Rng.FRandRange(-1.0f, 1.0f)).GetSafeNormal();
	if (Chip.Axis.IsNearlyZero())
	{
		Chip.Axis = FVector::UpVector;
	}
	Chip.AngSpeed = FMath::DegreesToRadians(Rng.FRandRange(240.0f, 900.0f)) * (Rng.FRand() < 0.5f ? -1.0f : 1.0f);
	Chip.Rot = FQuat(Chip.Axis, Rng.FRandRange(0.0f, 2.0f * PI));
	// Chips vanish after tumbling a short distance rather than colliding with terrain (cheap, no physics).
	Chip.FloorZ = Origin.Z - Rng.FRandRange(55.0f, 150.0f);

	++ActiveChipCount;
	WriteChip(Chip);
	if (!IsComponentTickEnabled())
	{
		SetComponentTickEnabled(true);
	}
}

void UExoVegetationEffectsComponent::SpawnChips(const FVector& OriginCm, const FVector& OutwardDir, int32 Count, EExoVegChipStyle Style, uint8 Seed, float SpeedScale)
{
	const int32 NumChips = FMath::Clamp(Count, 0, 18);
	if (NumChips <= 0)
	{
		return;
	}
	EnsureRng(Seed);

	const bool bFoliage = Style == EExoVegChipStyle::Foliage;
	FVector Out(OutwardDir.X, OutwardDir.Y, 0.0);
	if (!Out.Normalize())
	{
		Out = FVector::ForwardVector;
	}
	const FVector Side = FVector::CrossProduct(FVector::UpVector, Out).GetSafeNormal();
	const float Scaled = FMath::Clamp(SpeedScale, 0.25f, 2.5f);

	for (int32 i = 0; i < NumChips; ++i)
	{
		const FVector Jitter(Rng.FRandRange(-4.0f, 4.0f), Rng.FRandRange(-4.0f, 4.0f), Rng.FRandRange(-3.0f, 5.0f));
		const float SpeedOut = Rng.FRandRange(95.0f, 260.0f) * Scaled;
		const float SpeedSide = Rng.FRandRange(-110.0f, 110.0f) * Scaled;
		const float SpeedUp = Rng.FRandRange(130.0f, 330.0f) * Scaled;
		const FVector Vel = Out * SpeedOut + Side * SpeedSide + FVector::UpVector * SpeedUp;
		const float Size = bFoliage ? Rng.FRandRange(3.0f, 6.0f) : Rng.FRandRange(2.2f, 4.8f);
		const float Life = Rng.FRandRange(0.55f, 1.05f);
		SpawnOne(OriginCm + Jitter + Out * Rng.FRandRange(1.0f, 6.0f), Vel, bFoliage, Size, Life);
	}
}

void UExoVegetationEffectsComponent::SpawnFallImpactBurst(const FVector& BaseCm, const FVector& FallDir, float TreeHeightCm, float TreeRadiusCm, int32 Count, uint8 Seed)
{
	const int32 NumChips = FMath::Clamp(Count, 20, 30);
	EnsureRng(Seed);

	FVector Dir(FallDir.X, FallDir.Y, 0.0);
	if (!Dir.Normalize())
	{
		Dir = FVector::ForwardVector;
	}
	const FVector Side = FVector::CrossProduct(FVector::UpVector, Dir).GetSafeNormal();
	const float Height = FMath::Clamp(TreeHeightCm, 200.0f, 2600.0f);
	const float Radius = FMath::Clamp(TreeRadiusCm, 6.0f, 80.0f);

	for (int32 i = 0; i < NumChips; ++i)
	{
		// Mix bark / wood splinters with leaf / needle tufts.
		const bool bFoliage = (i % 2) == 0;
		const float Along = Rng.FRandRange(0.10f, 0.88f) * Height;
		const float Lateral = Rng.FRandRange(-Radius * 1.8f, Radius * 1.8f);
		const float Lift = Radius * 0.6f + Rng.FRandRange(2.0f, 30.0f);
		const FVector Origin = BaseCm + Dir * Along + Side * Lateral + FVector::UpVector * Lift;
		FVector Vel = Side * Rng.FRandRange(-160.0f, 160.0f) + FVector::UpVector * Rng.FRandRange(95.0f, 310.0f) + Dir * Rng.FRandRange(15.0f, 180.0f);
		if (Along < Height * 0.45f)
		{
			// Stronger kick where the trunk slams the ground.
			Vel += FVector::UpVector * Rng.FRandRange(40.0f, 170.0f);
		}
		const float Size = bFoliage ? Rng.FRandRange(3.2f, 6.5f) : Rng.FRandRange(2.6f, 5.5f);
		const float Life = Rng.FRandRange(0.60f, 1.15f);
		SpawnOne(Origin, Vel, bFoliage, Size, Life);
	}
}

void UExoVegetationEffectsComponent::ClearChips()
{
	bool bAny = false;
	for (FChip& Chip : Chips)
	{
		if (Chip.bActive)
		{
			Chip.bActive = false;
			WriteChip(Chip);
			bAny = true;
		}
	}
	ActiveChipCount = 0;
	if (bAny || bPoolDirty[0] || bPoolDirty[1])
	{
		FlushPool(false);
		FlushPool(true);
	}
	SetComponentTickEnabled(false);
}

void UExoVegetationEffectsComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (ActiveChipCount == 0)
	{
		FlushPool(false);
		FlushPool(true);
		SetComponentTickEnabled(false);
		return;
	}

	const float Dt = FMath::Clamp(DeltaTime, 0.0001f, 0.05f);
	for (FChip& Chip : Chips)
	{
		if (!Chip.bActive)
		{
			continue;
		}
		Chip.Age += Dt;
		if (Chip.Age >= Chip.Life || Chip.Pos.Z < Chip.FloorZ - 40.0f)
		{
			DeactivateChip(Chip);
			continue;
		}
		Chip.Vel.Z -= GChipGravity * Dt;
		Chip.Vel *= FMath::Max(0.0f, 1.0f - 0.9f * Dt); // light air drag
		Chip.Pos += Chip.Vel * Dt;
		const FQuat Step(Chip.Axis, Chip.AngSpeed * Dt);
		Chip.Rot = (Step * Chip.Rot).GetNormalized();
		WriteChip(Chip);
	}

	FlushPool(false);
	FlushPool(true);
	if (ActiveChipCount == 0)
	{
		SetComponentTickEnabled(false);
	}
}
