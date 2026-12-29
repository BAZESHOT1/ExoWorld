// ExoWorld Stage 5.8 (Agent LIGHTS) — mains-powered light blocks: constants + pure helpers + pooled dynamic-light
// subsystem. See Construction/ExoStructureLights.h for the model summary.
#include "Construction/ExoStructureLights.h"

#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoPowerNetwork.h"
#include "Construction/ExoStructureActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoStage4Types.h"
#include "UI/ExoLocalization.h"
#include "Rendering/ExoQualitySubsystem.h"

#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CoreMisc.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"

#include <limits>

// =================================================================================================== cvars
static TAutoConsoleVariable<int32> CVarExoLightBlocksEnabled(
	TEXT("Exo.Light.Blocks"), 1,
	TEXT("Stage 5.8 powered light blocks (lamp / spotlight): 1 = pool + dynamic lights active, 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoLightBlocksMaxActive(
	TEXT("Exo.Light.BlocksMaxActive"), ExoLights::DefaultMaxActiveLights,
	TEXT("Maximum number of structure light blocks with a real dynamic light component (nearest to the camera win; clamped 0..32)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightBlocksMaxDistance(
	TEXT("Exo.Light.BlocksMaxDistanceCm"), ExoLights::DefaultMaxActiveDistanceCm,
	TEXT("Structure light blocks farther than this from the local camera are culled from the dynamic pool (cm)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoLightStructureShadows(
	TEXT("Exo.Light.StructureShadows"), -1,
	TEXT("Shadow casting for spotlight blocks: -1 = auto (High/Ultra presets only), 0 = never, 1 = always. Lamp point lights never cast shadows."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightLampIntensity(
	TEXT("Exo.Light.LampIntensityCd"), ExoLights::LampIntensityCd,
	TEXT("Lamp (lamp block) point light intensity at full power, candelas."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightLampRadius(
	TEXT("Exo.Light.LampRadiusCm"), ExoLights::LampAttenuationRadiusCm,
	TEXT("Lamp point light attenuation radius, cm."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightSpotIntensity(
	TEXT("Exo.Light.SpotIntensityCd"), ExoLights::SpotIntensityCd,
	TEXT("Spotlight (spotlight block) beam intensity at full power, candelas."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightSpotRadius(
	TEXT("Exo.Light.SpotRadiusCm"), ExoLights::SpotAttenuationRadiusCm,
	TEXT("Spotlight beam attenuation radius, cm."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightSpotInner(
	TEXT("Exo.Light.SpotInnerDeg"), ExoLights::SpotInnerConeDeg,
	TEXT("Spotlight inner cone half-angle, degrees."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoLightSpotOuter(
	TEXT("Exo.Light.SpotOuterDeg"), ExoLights::SpotOuterConeDeg,
	TEXT("Spotlight outer cone half-angle, degrees."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoLightBlocksDebug(
	TEXT("Exo.Light.BlocksDebug"), 0,
	TEXT("Log the structure light pool state whenever it changes (1 = on)."),
	ECVF_Default);

namespace
{
	/** EmissiveStrength of the glow-overlay MID at full power (multiplies the material's EmissiveColor). */
	constexpr float GLightGlowFullStrength = 34.0f;
	/** Radius of the SM_Con_light_glow sphere in cm (authored r = 50 cm, pivot at centre). */
	constexpr float GLightGlowMeshRadiusCm = 50.0f;

	FORCEINLINE float Clamp01Finite(float V)
	{
		return FMath::IsFinite(V) ? FMath::Clamp(V, 0.0f, 1.0f) : 0.0f;
	}
}

namespace ExoLights
{
	FLinearColor LampColor()
	{
		return FLinearColor(1.0f, 0.745f, 0.47f); // ~2900 K warm LED
	}

	FLinearColor SpotColor()
	{
		return FLinearColor(1.0f, 0.95f, 0.86f); // ~5400 K cool white floodlight
	}

	bool IsLightDef(const FExoBlockDef& Def)
	{
		return Def.Family == EExoBlockFamily::Light;
	}

	bool IsSpotlightDef(FName DefId)
	{
		return DefId == FName(TEXT("spotlight"));
	}

	bool IsFlashlightItem(FName ItemId)
	{
		return ItemId == FName(TEXT("flashlight"));
	}

	float PowerFraction(float SuppliedW, float RatedW)
	{
		if (!FMath::IsFinite(SuppliedW) || !FMath::IsFinite(RatedW) || RatedW <= 0.0f || SuppliedW <= 0.0f)
		{
			return 0.0f;
		}
		return FMath::Clamp(SuppliedW / RatedW, 0.0f, 1.0f);
	}

	float LampIntensityFor(float InPowerFraction, float MaxCd)
	{
		return FMath::Max(0.0f, FMath::IsFinite(MaxCd) ? MaxCd : 0.0f) * Clamp01Finite(InPowerFraction);
	}

	float SpotIntensityFor(float InPowerFraction, float MaxCd)
	{
		return FMath::Max(0.0f, FMath::IsFinite(MaxCd) ? MaxCd : 0.0f) * Clamp01Finite(InPowerFraction);
	}

	float GlowStrengthFor(float InPowerFraction, float MaxStrength)
	{
		return FMath::Max(0.0f, FMath::IsFinite(MaxStrength) ? MaxStrength : 0.0f) * Clamp01Finite(InPowerFraction);
	}

	void SelectActiveLights(const TArray<FLightCandidate>& Candidates, const FVector& ViewPos, int32 MaxCount, float MaxDistCm, FLightSelection& Out)
	{
		Out.CandidateIndices.Reset();
		Out.PoweredInRange = 0;
		Out.PoweredTotal = 0;
		if (MaxCount <= 0 || !(MaxDistCm > 0.0f) || !FMath::IsFinite(MaxDistCm))
		{
			// Still report the powered totals for diagnostics.
			for (const FLightCandidate& C : Candidates)
			{
				if (C.PowerFraction > 0.0f)
				{
					++Out.PoweredTotal;
				}
			}
			return;
		}
		const double MaxDistSq = static_cast<double>(MaxDistCm) * static_cast<double>(MaxDistCm);
		struct FEntry
		{
			int32 Index;
			double DistSq;
			int32 StructureId;
			int32 BlockIndex;
		};
		TArray<FEntry> Eligible;
		Eligible.Reserve(Candidates.Num());
		for (int32 i = 0; i < Candidates.Num(); ++i)
		{
			const FLightCandidate& C = Candidates[i];
			if (!(C.PowerFraction > 0.0f))
			{
				continue; // unpowered / disabled lights never take a pool slot
			}
			++Out.PoweredTotal;
			const double DistSq = FVector::DistSquared(C.WorldPos, ViewPos);
			if (DistSq <= MaxDistSq)
			{
				++Out.PoweredInRange;
				Eligible.Add({ i, DistSq, C.StructureId, C.BlockIndex });
			}
		}
		Eligible.Sort([](const FEntry& A, const FEntry& B)
		{
			if (A.DistSq != B.DistSq)
			{
				return A.DistSq < B.DistSq;
			}
			if (A.StructureId != B.StructureId)
			{
				return A.StructureId < B.StructureId;
			}
			return A.BlockIndex < B.BlockIndex;
		});
		const int32 Num = FMath::Min(MaxCount, Eligible.Num());
		Out.CandidateIndices.Reserve(Num);
		for (int32 i = 0; i < Num; ++i)
		{
			Out.CandidateIndices.Add(Eligible[i].Index);
		}
	}

	float CellSizeCmForGrid(int32 GridKind)
	{
		return (GridKind == 1) ? 25.0f : 100.0f;
	}

	FTransform BlockLocalTransform(const FIntVector& Cell, const FQuat& LocalRot, int32 GridKind)
	{
		const double CellCm = static_cast<double>(CellSizeCmForGrid(GridKind));
		const FVector Loc(static_cast<double>(Cell.X) * CellCm, static_cast<double>(Cell.Y) * CellCm, static_cast<double>(Cell.Z) * CellCm);
		FQuat Rot = LocalRot.GetNormalized();
		if (!(Rot.SizeSquared() > 0.5))
		{
			Rot = FQuat::Identity;
		}
		return FTransform(Rot, Loc, FVector::OneVector);
	}

	FTransform BlockWorldTransform(const FTransform& StructureXf, const FIntVector& Cell, const FQuat& LocalRot, int32 GridKind)
	{
		const FTransform Local = BlockLocalTransform(Cell, LocalRot, GridKind);
		// StructureXf * Local: apply block-local first, then the structure transform.
		const FQuat Rot = (StructureXf.GetRotation() * Local.GetRotation()).GetNormalized();
		const FVector Loc = StructureXf.GetRotation().RotateVector(Local.GetTranslation()) + StructureXf.GetTranslation();
		return FTransform(Rot, Loc, FVector::OneVector);
	}

	FVector LocalOffsetToWorld(const FTransform& BlockWorldXf, const float OffsetCm[3])
	{
		const FVector Local(OffsetCm[0], OffsetCm[1], OffsetCm[2]);
		return BlockWorldXf.GetRotation().RotateVector(Local) + BlockWorldXf.GetTranslation();
	}

	bool SpotlightShadowsEnabled(int32 PresetIndex, int32 CvarOverride)
	{
		if (CvarOverride == 0)
		{
			return false;
		}
		if (CvarOverride > 0)
		{
			return true;
		}
		return PresetIndex >= static_cast<int32>(EExoQualityPreset::High);
	}

	FString DescribePoolState(int32 ActiveLamps, int32 ActiveSpots, int32 PoweredInRange, int32 PoweredTotal)
	{
		return FString::Printf(TEXT("lights: %d active (lamp %d, spot %d), powered in range %d, powered total %d"),
			ActiveLamps + ActiveSpots, ActiveLamps, ActiveSpots, FMath::Max(0, PoweredInRange), FMath::Max(0, PoweredTotal));
	}
}

// =================================================================================================== subsystem
bool UExoStructureLightsSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

UExoStructureLightsSubsystem* UExoStructureLightsSubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UExoStructureLightsSubsystem>() : nullptr;
}

void UExoStructureLightsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bWorldBegun = false;
	RefreshAccum = 0.0;
}

void UExoStructureLightsSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	if (InWorld.IsNetMode(NM_DedicatedServer))
	{
		return; // dedicated servers render nothing
	}
	bWorldBegun = true;
	UE_LOG(LogTemp, Log, TEXT("ExoLights: structure light pool active (max %d lights, %.0f cm cull, lamp %.0f cd / %.0f cm, spot %.0f cd / %.0f cm / %.0f-%.0f deg)."),
		ExoLights::DefaultMaxActiveLights, ExoLights::DefaultMaxActiveDistanceCm, ExoLights::LampIntensityCd, ExoLights::LampAttenuationRadiusCm,
		ExoLights::SpotIntensityCd, ExoLights::SpotAttenuationRadiusCm, ExoLights::SpotInnerConeDeg, ExoLights::SpotOuterConeDeg);
}

void UExoStructureLightsSubsystem::Deinitialize()
{
	for (int32 i = 0; i < Slots.Num(); ++i)
	{
		DeactivateSlot(i);
	}
	if (IsValid(PoolActor))
	{
		PoolActor->Destroy();
	}
	PoolActor = nullptr;
	PoolKeepAlive.Reset();
	Slots.Reset();
	ActiveLamps = 0;
	ActiveSpots = 0;
	LastPoweredInRange = 0;
	LastPoweredTotal = 0;
	bWorldBegun = false;
	Super::Deinitialize();
}

TStatId UExoStructureLightsSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoStructureLightsSubsystem, STATGROUP_Tickables);
}

bool UExoStructureLightsSubsystem::IsTickable() const
{
	return bWorldBegun && !IsTemplate();
}

void UExoStructureLightsSubsystem::ForceRefreshNow()
{
	RefreshCandidates();
}

AActor* UExoStructureLightsSubsystem::EnsurePoolActor()
{
	if (IsValid(PoolActor))
	{
		return PoolActor;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags = RF_Transient;
	PoolActor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
	if (PoolActor)
	{
		USceneComponent* Root = NewObject<USceneComponent>(PoolActor, TEXT("ExoLightPoolRoot"));
		if (Root)
		{
			Root->SetMobility(EComponentMobility::Movable);
			PoolActor->SetRootComponent(Root);
			Root->RegisterComponent();
		}
	}
	return PoolActor;
}

void UExoStructureLightsSubsystem::EnsurePool(int32 RequiredSlots)
{
	const int32 Target = FMath::Clamp(RequiredSlots, 0, ExoLights::HardMaxActiveLights);
	if (Slots.Num() >= Target)
	{
		return;
	}
	AActor* Actor = EnsurePoolActor();
	if (!Actor)
	{
		return;
	}
	USceneComponent* Root = Actor->GetRootComponent();
	UStaticMesh* GlowMesh = LoadObject<UStaticMesh>(nullptr, ExoLights::LightGlowMeshPath);
	UMaterialInterface* GlowMat = LoadObject<UMaterialInterface>(nullptr, ExoLights::LightEmissiveMaterialPath);

	while (Slots.Num() < Target)
	{
		FPoolSlot Slot;

		// ---- lamp: omnidirectional point light (warm, no shadows)
		Slot.Point = NewObject<UPointLightComponent>(Actor, NAME_None, RF_Transient);
		if (Slot.Point)
		{
			Slot.Point->SetMobility(EComponentMobility::Movable);
			if (Root)
			{
				Slot.Point->SetupAttachment(Root);
			}
			Slot.Point->SetIntensityUnits(ELightUnits::Candelas);
			Slot.Point->SetIntensity(0.0f);
			Slot.Point->SetAttenuationRadius(ExoLights::LampAttenuationRadiusCm);
			Slot.Point->SetLightColor(ExoLights::LampColor());
			Slot.Point->SetCastShadows(false);
			Slot.Point->SetSourceRadius(ExoLights::LampSourceRadiusCm);
			Slot.Point->SetSoftSourceRadius(ExoLights::LampSourceRadiusCm);
			Slot.Point->SetVolumetricScatteringIntensity(ExoLights::LampVolumetricScattering);
			Slot.Point->SetSpecularScale(0.55f);
			Slot.Point->SetVisibility(false);
			Slot.Point->RegisterComponent();
		}

		// ---- spotlight: directional spot light (cool white, shadows on High/Ultra unless overridden)
		Slot.Spot = NewObject<USpotLightComponent>(Actor, NAME_None, RF_Transient);
		if (Slot.Spot)
		{
			Slot.Spot->SetMobility(EComponentMobility::Movable);
			if (Root)
			{
				Slot.Spot->SetupAttachment(Root);
			}
			Slot.Spot->SetIntensityUnits(ELightUnits::Candelas);
			Slot.Spot->SetIntensity(0.0f);
			Slot.Spot->SetAttenuationRadius(ExoLights::SpotAttenuationRadiusCm);
			Slot.Spot->SetInnerConeAngle(ExoLights::SpotInnerConeDeg);
			Slot.Spot->SetOuterConeAngle(ExoLights::SpotOuterConeDeg);
			Slot.Spot->SetLightColor(ExoLights::SpotColor());
			Slot.Spot->SetCastShadows(false);
			Slot.Spot->SetSourceRadius(ExoLights::SpotSourceRadiusCm);
			Slot.Spot->SetVolumetricScatteringIntensity(ExoLights::SpotVolumetricScattering);
			Slot.Spot->SetSpecularScale(0.85f);
			Slot.Spot->SetVisibility(false);
			Slot.Spot->RegisterComponent();
		}

		// ---- emissive glow overlay (bright lens while powered; the block mesh's own lens material stays dim)
		Slot.Glow = NewObject<UStaticMeshComponent>(Actor, NAME_None, RF_Transient);
		if (Slot.Glow)
		{
			Slot.Glow->SetMobility(EComponentMobility::Movable);
			if (Root)
			{
				Slot.Glow->SetupAttachment(Root);
			}
			Slot.Glow->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Slot.Glow->SetGenerateOverlapEvents(false);
			Slot.Glow->SetCastShadow(false);
			Slot.Glow->SetReceivesDecals(false);
			Slot.Glow->SetCanEverAffectNavigation(false);
			if (GlowMesh)
			{
				Slot.Glow->SetStaticMesh(GlowMesh);
			}
			if (GlowMat)
			{
				Slot.GlowMID = UMaterialInstanceDynamic::Create(GlowMat, this);
				if (Slot.GlowMID)
				{
					Slot.GlowMID->SetScalarParameterValue(TEXT("EmissiveStrength"), 0.0f);
					Slot.Glow->SetMaterial(0, Slot.GlowMID);
					PoolKeepAlive.Add(Slot.GlowMID);
				}
			}
			Slot.Glow->SetVisibility(false);
			Slot.Glow->RegisterComponent();
		}

		Slots.Add(MoveTemp(Slot));
	}
}

void UExoStructureLightsSubsystem::DeactivateSlot(int32 SlotIndex)
{
	if (!Slots.IsValidIndex(SlotIndex))
	{
		return;
	}
	FPoolSlot& S = Slots[SlotIndex];
	if (S.Point)
	{
		S.Point->SetIntensity(0.0f);
		S.Point->SetVisibility(false);
	}
	if (S.Spot)
	{
		S.Spot->SetIntensity(0.0f);
		S.Spot->SetVisibility(false);
	}
	if (S.Glow)
	{
		S.Glow->SetVisibility(false);
	}
	S.bActive = false;
	S.bSpotlight = false;
	S.PowerFraction = 0.0f;
	S.StructureId = 0;
	S.BlockIndex = INDEX_NONE;
	S.StructureActor = nullptr;
}

FTransform UExoStructureLightsSubsystem::ComputeSlotBlockXf(const FPoolSlot& Slot) const
{
	FTransform StructXf = Slot.SnapshotStructureXf;
	if (AActor* Actor = Slot.StructureActor.Get())
	{
		if (IsValid(Actor))
		{
			StructXf = Actor->GetActorTransform();
		}
	}
	return ExoLights::BlockWorldTransform(StructXf, Slot.Cell, Slot.LocalRot, Slot.GridKind);
}

void UExoStructureLightsSubsystem::ApplySlotVisuals(int32 SlotIndex)
{
	if (!Slots.IsValidIndex(SlotIndex))
	{
		return;
	}
	FPoolSlot& S = Slots[SlotIndex];
	const bool bOn = S.bActive;
	if (S.Point)
	{
		S.Point->SetVisibility(bOn && !S.bSpotlight);
	}
	if (S.Spot)
	{
		const bool bSpotOn = bOn && S.bSpotlight;
		if (bSpotOn && S.bShadowWanted != S.bShadowApplied)
		{
			S.Spot->SetCastShadows(S.bShadowWanted);
			S.Spot->MarkRenderStateDirty();
			S.bShadowApplied = S.bShadowWanted;
		}
		S.Spot->SetVisibility(bSpotOn);
	}
	if (S.Glow)
	{
		S.Glow->SetVisibility(bOn);
	}
	if (!bOn)
	{
		if (S.Point) { S.Point->SetIntensity(0.0f); }
		if (S.Spot) { S.Spot->SetIntensity(0.0f); }
		return;
	}

	const FTransform BlockXf = ComputeSlotBlockXf(S);
	const FQuat Rot = BlockXf.GetRotation();
	if (S.bSpotlight)
	{
		const FVector Loc = ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::SpotLightOffsetCm);
		if (S.Spot)
		{
			S.Spot->SetWorldLocationAndRotation(Loc, Rot);
			S.Spot->SetIntensity(ExoLights::SpotIntensityFor(S.PowerFraction, FMath::Max(0.0f, CVarExoLightSpotIntensity.GetValueOnGameThread())));
		}
		if (S.Glow)
		{
			const FVector GlowLoc = ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::SpotGlowOffsetCm);
			S.Glow->SetWorldLocationAndRotation(GlowLoc, Rot);
			S.Glow->SetWorldScale3D(FVector(ExoLights::SpotGlowHalfExtentsCm[0] / GLightGlowMeshRadiusCm, ExoLights::SpotGlowHalfExtentsCm[1] / GLightGlowMeshRadiusCm, ExoLights::SpotGlowHalfExtentsCm[2] / GLightGlowMeshRadiusCm));
		}
		if (S.GlowMID)
		{
			S.GlowMID->SetVectorParameterValue(TEXT("EmissiveColor"), FLinearColor(1.0f, 0.94f, 0.84f, 1.0f));
			S.GlowMID->SetScalarParameterValue(TEXT("EmissiveStrength"), ExoLights::GlowStrengthFor(S.PowerFraction, GLightGlowFullStrength));
		}
	}
	else
	{
		const FVector Loc = ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::LampLightOffsetCm);
		if (S.Point)
		{
			S.Point->SetWorldLocation(Loc);
			S.Point->SetIntensity(ExoLights::LampIntensityFor(S.PowerFraction, FMath::Max(0.0f, CVarExoLightLampIntensity.GetValueOnGameThread())));
		}
		if (S.Glow)
		{
			const FVector GlowLoc = ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::LampGlowOffsetCm);
			S.Glow->SetWorldLocationAndRotation(GlowLoc, Rot);
			S.Glow->SetWorldScale3D(FVector(ExoLights::LampGlowHalfExtentsCm[0] / GLightGlowMeshRadiusCm, ExoLights::LampGlowHalfExtentsCm[1] / GLightGlowMeshRadiusCm, ExoLights::LampGlowHalfExtentsCm[2] / GLightGlowMeshRadiusCm));
		}
		if (S.GlowMID)
		{
			S.GlowMID->SetVectorParameterValue(TEXT("EmissiveColor"), FLinearColor(1.0f, 0.72f, 0.42f, 1.0f));
			S.GlowMID->SetScalarParameterValue(TEXT("EmissiveStrength"), ExoLights::GlowStrengthFor(S.PowerFraction, GLightGlowFullStrength));
		}
	}
}

void UExoStructureLightsSubsystem::RefreshCandidates()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const int32 bEnabled = CVarExoLightBlocksEnabled.GetValueOnGameThread();
	const int32 MaxActive = FMath::Clamp(CVarExoLightBlocksMaxActive.GetValueOnGameThread(), 0, ExoLights::HardMaxActiveLights);
	const float MaxDist = FMath::Max(0.0f, CVarExoLightBlocksMaxDistance.GetValueOnGameThread());

	// ---- local viewer position (camera); without a local camera there is nothing to light locally.
	FVector ViewPos = FVector::ZeroVector;
	bool bHasView = false;
	if (APlayerController* PC = World->GetFirstPlayerController())
	{
		if (PC->PlayerCameraManager)
		{
			ViewPos = PC->PlayerCameraManager->GetCameraLocation();
			bHasView = true;
		}
	}

	TArray<ExoLights::FLightCandidate> Candidates;
	struct FCandidateExtra
	{
		FIntVector Cell = FIntVector::ZeroValue;
		FQuat LocalRot = FQuat::Identity;
		int32 GridKind = 0;
		TWeakObjectPtr<AActor> Actor;
		FTransform SnapshotXf = FTransform::Identity;
	};
	TArray<FCandidateExtra> Extras;

	UExoConstructionSubsystem* Con = bEnabled && bHasView && MaxActive > 0 ? UExoConstructionSubsystem::Get(World) : nullptr;
	if (Con)
	{
		// Structure actors interpolate motion (dynamic structures) -> cache them by structure id.
		TMap<int32, TWeakObjectPtr<AActor>> ActorsByStructure;
		for (TActorIterator<AExoStructureActor> It(World); It; ++It)
		{
			AExoStructureActor* A = *It;
			if (IsValid(A) && A->GetStructureId() > 0)
			{
				ActorsByStructure.Add(A->GetStructureId(), A);
			}
		}

		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			const FExoStructure* St = Pair.Value.Get();
			if (!St)
			{
				continue;
			}
			TWeakObjectPtr<AActor> Actor;
			FTransform SnapshotXf(St->Rotation, St->OriginCm, FVector::OneVector);
			FTransform ActiveXf = SnapshotXf;
			if (const TWeakObjectPtr<AActor>* Found = ActorsByStructure.Find(St->Id))
			{
				Actor = *Found;
				if (AActor* A = Actor.Get())
				{
					if (IsValid(A))
					{
						ActiveXf = A->GetActorTransform();
					}
				}
			}
			for (int32 bi = 0; bi < St->Blocks.Num(); ++bi)
			{
				const FExoBlockInstance& B = St->Blocks[bi];
				if (!B.IsComplete() || !B.bEnabled)
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (!Def || Def->Family != EExoBlockFamily::Light)
				{
					continue;
				}
				const FTransform BlockXf = ExoLights::BlockWorldTransform(ActiveXf, B.Cell, B.LocalRot, St->GridKind);
				ExoLights::FLightCandidate C;
				C.StructureId = St->Id;
				C.BlockIndex = bi;
				C.DefId = B.DefId;
				C.bSpotlight = ExoLights::IsSpotlightDef(B.DefId);
				C.PowerFraction = ExoLights::PowerFraction(B.InPowerW, Def->PowerUseW);
				C.WorldPos = BlockXf.TransformPosition(FVector(50.0, 50.0, 50.0));
				Candidates.Add(C);
				FCandidateExtra E;
				E.Cell = B.Cell;
				E.LocalRot = B.LocalRot;
				E.GridKind = St->GridKind;
				E.Actor = Actor;
				E.SnapshotXf = SnapshotXf;
				Extras.Add(E);
			}
		}
	}

	ExoLights::FLightSelection Selection;
	ExoLights::SelectActiveLights(Candidates, ViewPos, MaxActive, MaxDist, Selection);

	// Shadow policy (spotlights only).
	int32 PresetIndex = static_cast<int32>(EExoQualityPreset::Medium);
	if (const UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(World))
	{
		PresetIndex = static_cast<int32>(Quality->GetPreset());
	}
	const int32 ShadowOverride = CVarExoLightStructureShadows.GetValueOnGameThread();
	const bool bSpotShadows = ExoLights::SpotlightShadowsEnabled(PresetIndex, ShadowOverride);

	// ---- deactivate everything, then fill the first N slots with the selected candidates.
	for (int32 i = 0; i < Slots.Num(); ++i)
	{
		if (Slots[i].bActive)
		{
			DeactivateSlot(i);
		}
	}
	const int32 NumSelected = Selection.CandidateIndices.Num();
	if (NumSelected > 0)
	{
		EnsurePool(NumSelected);
	}
	ActiveLamps = 0;
	ActiveSpots = 0;
	const int32 NumAssign = FMath::Min(NumSelected, Slots.Num());
	for (int32 k = 0; k < NumAssign; ++k)
	{
		const int32 CandIdx = Selection.CandidateIndices[k];
		if (!Candidates.IsValidIndex(CandIdx) || !Extras.IsValidIndex(CandIdx))
		{
			continue;
		}
		const ExoLights::FLightCandidate& C = Candidates[CandIdx];
		const FCandidateExtra& E = Extras[CandIdx];
		FPoolSlot& S = Slots[k];
		S.bActive = true;
		S.bSpotlight = C.bSpotlight;
		S.PowerFraction = C.PowerFraction;
		S.StructureId = C.StructureId;
		S.BlockIndex = C.BlockIndex;
		S.Cell = E.Cell;
		S.LocalRot = E.LocalRot;
		S.GridKind = E.GridKind;
		S.StructureActor = E.Actor;
		S.SnapshotStructureXf = E.SnapshotXf;
		S.bShadowWanted = C.bSpotlight && bSpotShadows;
		ApplySlotVisuals(k);
		if (C.bSpotlight) { ++ActiveSpots; } else { ++ActiveLamps; }
	}
	LastPoweredInRange = Selection.PoweredInRange;
	LastPoweredTotal = Selection.PoweredTotal;

	if (CVarExoLightBlocksDebug.GetValueOnGameThread() != 0)
	{
		UE_LOG(LogTemp, Log, TEXT("ExoLights: %s"), *ExoLights::DescribePoolState(ActiveLamps, ActiveSpots, LastPoweredInRange, LastPoweredTotal));
	}
}

void UExoStructureLightsSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	if (!bWorldBegun)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}
	RefreshAccum += FMath::Clamp(static_cast<double>(DeltaTime), 0.0, 0.25);
	if (RefreshAccum >= static_cast<double>(ExoLights::RefreshIntervalSeconds))
	{
		RefreshAccum = 0.0;
		RefreshCandidates();
	}
	// Per-frame follow for the (few) active lights: moving / floating structures drag their lights along.
	for (int32 i = 0; i < Slots.Num(); ++i)
	{
		if (!Slots[i].bActive)
		{
			continue;
		}
		const FPoolSlot& S = Slots[i];
		const FTransform BlockXf = ComputeSlotBlockXf(S);
		if (S.bSpotlight)
		{
			if (S.Spot)
			{
				S.Spot->SetWorldLocationAndRotation(ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::SpotLightOffsetCm), BlockXf.GetRotation());
			}
			if (S.Glow)
			{
				S.Glow->SetWorldLocationAndRotation(ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::SpotGlowOffsetCm), BlockXf.GetRotation());
			}
		}
		else
		{
			if (S.Point)
			{
				S.Point->SetWorldLocation(ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::LampLightOffsetCm));
			}
			if (S.Glow)
			{
				S.Glow->SetWorldLocationAndRotation(ExoLights::LocalOffsetToWorld(BlockXf, ExoLights::LampGlowOffsetCm), BlockXf.GetRotation());
			}
		}
	}
}

// =================================================================================================== QA getters
FVector UExoStructureLightsSubsystem::GetSlotLightLocation(int32 SlotIndex) const
{
	if (!Slots.IsValidIndex(SlotIndex) || !Slots[SlotIndex].bActive)
	{
		return FVector::ZeroVector;
	}
	const FPoolSlot& S = Slots[SlotIndex];
	const FTransform BlockXf = ComputeSlotBlockXf(S);
	return ExoLights::LocalOffsetToWorld(BlockXf, S.bSpotlight ? ExoLights::SpotLightOffsetCm : ExoLights::LampLightOffsetCm);
}

FQuat UExoStructureLightsSubsystem::GetSlotLightRotation(int32 SlotIndex) const
{
	if (!Slots.IsValidIndex(SlotIndex) || !Slots[SlotIndex].bActive)
	{
		return FQuat::Identity;
	}
	return ComputeSlotBlockXf(Slots[SlotIndex]).GetRotation();
}

float UExoStructureLightsSubsystem::GetSlotIntensityCd(int32 SlotIndex) const
{
	if (!Slots.IsValidIndex(SlotIndex) || !Slots[SlotIndex].bActive)
	{
		return 0.0f;
	}
	const FPoolSlot& S = Slots[SlotIndex];
	if (S.bSpotlight)
	{
		return ExoLights::SpotIntensityFor(S.PowerFraction, CVarExoLightSpotIntensity.GetValueOnGameThread());
	}
	return ExoLights::LampIntensityFor(S.PowerFraction, CVarExoLightLampIntensity.GetValueOnGameThread());
}

// =================================================================================================== SelfTests
namespace
{
	FExoStructure MakeLightsTestStructure()
	{
		FExoStructure S;
		S.Id = 1;
		S.GridKind = 0; // Big grid (1 m cells)
		S.Rotation = FQuat::Identity;
		return S;
	}

	int32 AddLightsTestBlock(FExoStructure& S, const TCHAR* DefId, const FIntVector& Cell, uint8 Progress = 100, bool bEnabled = true)
	{
		const FName DefName(DefId);
		const FExoBlockDef* Def = ExoBlocks::Find(DefName);
		FExoBlockInstance Inst;
		Inst.Index = S.Blocks.Num();
		Inst.DefId = DefName;
		Inst.Cell = Cell;
		Inst.Progress = Progress;
		Inst.bEnabled = bEnabled;
		Inst.PowerComponent = -1;
		const int32 Index = S.Blocks.Add(Inst);
		FIntVector Size(1, 1, 1);
		if (Def)
		{
			Size = ExoBlocks::SizeCellsFor(*Def, S.GridKind);
		}
		for (int32 X = 0; X < FMath::Max(1, Size.X); ++X)
		{
			for (int32 Y = 0; Y < FMath::Max(1, Size.Y); ++Y)
			{
				for (int32 Z = 0; Z < FMath::Max(1, Size.Z); ++Z)
				{
					S.CellToBlock.Add(Cell + FIntVector(X, Y, Z), Index);
				}
			}
		}
		return Index;
	}

	ExoPower::FExoPowerEnv LightsNoonEnv()
	{
		ExoPower::FExoPowerEnv E;
		E.SunDirWorld = FVector(0.0, 0.0, 1.0);
		E.Daylight01 = 1.0f;
		return E;
	}
}

void ExoLights::SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
{
	int32 PassCount = 0;
	int32 FailCount = 0;
	auto Check = [&OutPass, &OutFail, &PassCount, &FailCount](bool bOk, const FString& Line)
	{
		if (bOk) { ++PassCount; OutPass.Add(FString::Printf(TEXT("Lights: %s"), *Line)); }
		else { ++FailCount; OutFail.Add(FString::Printf(TEXT("Lights: %s"), *Line)); }
	};
	auto Near = [](float A, float B, float Eps) { return FMath::Abs(A - B) <= Eps; };
	auto CostEquals = [](const TArray<FExoCraftIngredient>& Cost, std::initializer_list<TPair<const TCHAR*, int32>> Expected) -> bool
	{
		if (Cost.Num() != static_cast<int32>(Expected.size()))
		{
			return false;
		}
		for (const TPair<const TCHAR*, int32>& E : Expected)
		{
			bool bFound = false;
			for (const FExoCraftIngredient& Ing : Cost)
			{
				if (Ing.ItemId == FName(E.Key) && Ing.Count == E.Value)
				{
					bFound = true;
					break;
				}
			}
			if (!bFound)
			{
				return false;
			}
		}
		return true;
	};

	// ------------------------------------------------------------------ 1) block definitions
	{
		const FExoBlockDef* Lamp = ExoBlocks::Find(FName(TEXT("lamp")));
		const FExoBlockDef* Spot = ExoBlocks::Find(FName(TEXT("spotlight")));
		const FString LampMesh = TEXT("/Game/Construction/Meshes/SM_Con_lamp.SM_Con_lamp");
		const FString SpotMesh = TEXT("/Game/Construction/Meshes/SM_Con_spotlight.SM_Con_spotlight");
		const bool bLampOk = Lamp && Lamp->Family == EExoBlockFamily::Light && Lamp->Category == EExoBlockCategory::Energy
			&& Lamp->NameRu == TEXT("Лампа") && Lamp->NameEn == TEXT("Lamp")
			&& Lamp->SizeCellsBig == FIntVector(1, 1, 1) && Lamp->SizeCellsSmall == FIntVector(4, 4, 4)
			&& Lamp->bFunctional && Lamp->bConductive && Lamp->bConsumesPower && !Lamp->bGeneratesPower && !Lamp->bStoresPower
			&& !Lamp->bStoresItems && !Lamp->bIsPipe && Lamp->PowerUseW == 60.0f && Lamp->PowerUseW == LampPowerW
			&& Lamp->PowerPeakW == 0.0f && Lamp->PowerCapWh == 0.0f && Lamp->InputSlots == 0 && Lamp->OutputSlots == 0 && Lamp->Ports.Num() == 0
			&& Lamp->MeshCompletePath == LampMesh && Lamp->IconId == FName(TEXT("block_lamp"))
			&& Lamp->MassKg > 0.0f && Lamp->BuoyancyVolumeCm3 > 0.0f
			&& CostEquals(Lamp->CostBig, { { TEXT("glass"), 2 }, { TEXT("steel_plate"), 2 }, { TEXT("wire"), 2 }, { TEXT("circuit"), 1 } })
			&& CostEquals(Lamp->CostSmall, { { TEXT("glass"), 1 }, { TEXT("steel_plate"), 1 }, { TEXT("wire"), 1 }, { TEXT("circuit"), 1 } });
		const bool bSpotOk = Spot && Spot->Family == EExoBlockFamily::Light && Spot->Category == EExoBlockCategory::Energy
			&& Spot->NameRu == TEXT("Прожектор") && Spot->NameEn == TEXT("Spotlight")
			&& Spot->SizeCellsBig == FIntVector(1, 1, 1) && Spot->SizeCellsSmall == FIntVector(4, 4, 4)
			&& Spot->bFunctional && Spot->bConductive && Spot->bConsumesPower && !Spot->bGeneratesPower && !Spot->bStoresPower
			&& !Spot->bStoresItems && !Spot->bIsPipe && Spot->PowerUseW == 400.0f && Spot->PowerUseW == SpotlightPowerW
			&& Spot->PowerPeakW == 0.0f && Spot->PowerCapWh == 0.0f && Spot->InputSlots == 0 && Spot->OutputSlots == 0 && Spot->Ports.Num() == 0
			&& Spot->MeshCompletePath == SpotMesh && Spot->IconId == FName(TEXT("block_spotlight"))
			&& Spot->MassKg > 0.0f && Spot->BuoyancyVolumeCm3 > 0.0f
			&& CostEquals(Spot->CostBig, { { TEXT("glass"), 2 }, { TEXT("steel_plate"), 3 }, { TEXT("wire"), 2 }, { TEXT("circuit"), 1 }, { TEXT("metal_grid"), 1 } })
			&& CostEquals(Spot->CostSmall, { { TEXT("glass"), 1 }, { TEXT("steel_plate"), 2 }, { TEXT("wire"), 1 }, { TEXT("circuit"), 1 } });
		const bool bPredicates = Lamp && Spot && IsLightDef(*Lamp) && IsLightDef(*Spot) && !IsSpotlightDef(Lamp->Id) && IsSpotlightDef(Spot->Id);
		Check(bLampOk && bSpotOk && bPredicates,
			TEXT("block defs — lamp (Лампа / Lamp, 60 W, 1x1x1 big / 4x4x4 small, glass 2+steel_plate 2+wire 2+circuit 1 / glass 1+steel_plate 1+wire 1+circuit 1, SM_Con_lamp, icon block_lamp) and spotlight (Прожектор / Spotlight, 400 W, glass 2+steel_plate 3+wire 2+circuit 1+metal_grid 1 / glass 1+steel_plate 2+wire 1+circuit 1, SM_Con_spotlight, icon block_spotlight): family Light, category Energy, functional conductive consumers, no storage/ports"));
	}

	// ------------------------------------------------------------------ 2) flashlight item / recipe / icon / no power draw
	{
		const EExoLanguage PrevLang = ExoLoc::GetLanguage();
		ExoLoc::SetLanguage(EExoLanguage::Russian);
		const FExoItemDef* FDef = ExoItems::Find(FName(TEXT("flashlight")));
		const bool bDefRu = FDef && FDef->Category == EExoItemCategory::Tool && FDef->MaxStack == 1 && FDef->IconId == FName(TEXT("flashlight"))
			&& FDef->Name == TEXT("Фонарик") && FDef->Description.Contains(TEXT("[T]")) && FDef->Description.Contains(TEXT("не расходует энергию"))
			&& FMath::IsNearlyEqual(FDef->MassKg, 0.4f, 0.001f)
			&& FDef->WorldMeshPath == TEXT("/Game/Construction/Meshes/SM_Con_flashlight.SM_Con_flashlight");
		ExoLoc::SetLanguage(EExoLanguage::English);
		const FString NameEn = ExoItems::DisplayName(FName(TEXT("flashlight")));
		const bool bDefEn = NameEn == TEXT("Flashlight") && ExoItems::Description(FName(TEXT("flashlight"))).Contains(TEXT("[T]"))
			&& FDef && ExoLoc::Tr(TEXT("Фонарик"), TEXT("Flashlight")) == TEXT("Flashlight");
		ExoLoc::SetLanguage(PrevLang);
		const FExoCraftRecipe* Rec = ExoItems::FindRecipe(FName(TEXT("flashlight")));
		bool bRecipeOk = false;
		if (Rec && Rec->ResultItemId == FName(TEXT("flashlight")) && Rec->ResultCount == 1 && Rec->Category == TEXT("Инструменты") && Rec->Ingredients.Num() == 3 && !Rec->Description.IsEmpty())
		{
			bRecipeOk = true;
			const TPair<const TCHAR*, int32> Want[] = { { TEXT("glass"), 1 }, { TEXT("wire"), 2 }, { TEXT("energy_cell"), 1 } };
			for (const TPair<const TCHAR*, int32>& W : Want)
			{
				bool bFound = false;
				for (const FExoCraftIngredient& Ing : Rec->Ingredients)
				{
					if (Ing.ItemId == FName(W.Key) && Ing.Count == W.Value && ExoItems::Find(Ing.ItemId) != nullptr)
					{
						bFound = true;
					}
				}
				bRecipeOk &= bFound;
			}
		}
		// The flashlight is a hand tool: no block def, no machine recipe, never appears in any power demand list.
		const bool bNoBlockNoMachine = ExoBlocks::Find(FName(TEXT("flashlight"))) == nullptr
			&& ExoIndustry::FindRecipe(FName(TEXT("flashlight"))) == nullptr
			&& ExoIndustry::RecipesProducing(FName(TEXT("flashlight"))).Num() == 0
			&& IsFlashlightItem(FName(TEXT("flashlight"))) && !IsFlashlightItem(FName(TEXT("tool_axe")));
		Check(bDefRu && bDefEn && NameEn == TEXT("Flashlight") && IsFlashlightItem(FName(TEXT("flashlight"))) && bRecipeOk && bNoBlockNoMachine,
			TEXT("flashlight — item «Фонарик» / Flashlight (Tool, stack 1, 0.4 kg, icon flashlight, held mesh SM_Con_flashlight, description documents [T] toggle and zero energy use), player recipe flashlight = glass 1 + wire 2 + energy_cell 1 (Tools), not a block / machine recipe / power consumer"));
	}

	// ------------------------------------------------------------------ 3) pure math
	{
		const bool bFrac = Near(PowerFraction(0.0f, 60.0f), 0.0f, 1e-6f) && Near(PowerFraction(60.0f, 60.0f), 1.0f, 1e-6f)
			&& Near(PowerFraction(30.0f, 60.0f), 0.5f, 1e-6f) && Near(PowerFraction(80.0f, 60.0f), 1.0f, 1e-6f)
			&& Near(PowerFraction(400.0f, 400.0f), 1.0f, 1e-6f) && Near(PowerFraction(200.0f, 400.0f), 0.5f, 1e-6f)
			&& Near(PowerFraction(-5.0f, 60.0f), 0.0f, 1e-6f) && Near(PowerFraction(60.0f, 0.0f), 0.0f, 1e-6f)
			&& Near(PowerFraction(std::numeric_limits<float>::quiet_NaN(), 60.0f), 0.0f, 1e-6f)
			&& Near(PowerFraction(60.0f, std::numeric_limits<float>::quiet_NaN()), 0.0f, 1e-6f);
		Check(bFrac, TEXT("PowerFraction — 0 W -> 0, rated -> 1, half -> 0.5, over-rated clamped to 1, non-positive / NaN inputs -> 0"));
		const bool bInt = Near(LampIntensityFor(0.5f, LampIntensityCd), 225.0f, 0.01f) && Near(LampIntensityFor(0.0f, LampIntensityCd), 0.0f, 1e-6f)
			&& Near(LampIntensityFor(1.0f, LampIntensityCd), 450.0f, 0.01f) && Near(SpotIntensityFor(0.2f, SpotIntensityCd), 1800.0f, 0.05f)
			&& Near(SpotIntensityFor(3.0f, SpotIntensityCd), 9000.0f, 0.05f) && Near(GlowStrengthFor(0.5f, 34.0f), 17.0f, 0.01f)
			&& Near(GlowStrengthFor(-1.0f, 34.0f), 0.0f, 1e-6f);
		Check(bInt, TEXT("intensity curves — lamp 450 cd * frac (225 cd at 50 %), spotlight 9000 cd * frac (1800 cd at 20 %), glow 34 * frac, zero at 0 / clamped at 1"));
		const bool bShadow = !SpotlightShadowsEnabled(0, -1) && !SpotlightShadowsEnabled(1, -1) && SpotlightShadowsEnabled(2, -1) && SpotlightShadowsEnabled(3, -1)
			&& !SpotlightShadowsEnabled(3, 0) && SpotlightShadowsEnabled(0, 1) && SpotlightShadowsEnabled(1, 1);
		Check(bShadow, TEXT("shadow policy — auto off on Low/Medium, on on High/Ultra; cvar 0 forces off, 1 forces on"));
	}

	// ------------------------------------------------------------------ 4) geometry helpers (both grids, rotation, offsets)
	{
		const bool bCells = Near(CellSizeCmForGrid(0), 100.0f, 1e-4f) && Near(CellSizeCmForGrid(1), 25.0f, 1e-4f);
		const FTransform BigXf = BlockWorldTransform(FTransform(FQuat::Identity, FVector(1000.0, 2000.0, 300.0), FVector::OneVector), FIntVector(2, 0, 0), FQuat::Identity, 0);
		const FTransform SmallXf = BlockWorldTransform(FTransform(FQuat::Identity, FVector::ZeroVector, FVector::OneVector), FIntVector(4, 0, 0), FQuat::Identity, 1);
		const FTransform SmallBigXf = BlockWorldTransform(FTransform(FQuat::Identity, FVector::ZeroVector, FVector::OneVector), FIntVector(0, 4, 0), FQuat::Identity, 1);
		const FQuat Yaw90 = FRotator(0.0, 90.0, 0.0).Quaternion();
		const FTransform RotXf = BlockWorldTransform(FTransform(Yaw90, FVector(1000.0, 2000.0, 300.0), FVector::OneVector), FIntVector(2, 0, 0), FQuat::Identity, 0);
		// Small grid block 4x4x4 cells = 1 m: cell (4,0,0) -> 100 cm; (0,4,0) -> 100 cm in Y.
		const bool bXf = bCells
			&& BigXf.GetLocation().Equals(FVector(1200.0, 2000.0, 300.0), 0.01)
			&& SmallXf.GetLocation().Equals(FVector(100.0, 0.0, 0.0), 0.01) && SmallBigXf.GetLocation().Equals(FVector(0.0, 100.0, 0.0), 0.01)
			&& RotXf.GetLocation().Equals(FVector(1000.0, 2200.0, 300.0), 0.01)
			&& RotXf.GetRotation().RotateVector(FVector::ForwardVector).Equals(FVector(0.0, 1.0, 0.0), 0.001);
		// Spotlight beam offsets rotated by yaw 90: local (90, 50, 53) -> world offset (-50, 90, 53).
		const FVector SpotLoc = LocalOffsetToWorld(RotXf, SpotLightOffsetCm);
		const FVector LampLoc = LocalOffsetToWorld(BigXf, LampLightOffsetCm);
		const bool bOffsets = SpotLoc.Equals(FVector(1000.0 - 50.0, 2200.0 + 90.0, 300.0 + 53.0), 0.01)
			&& LampLoc.Equals(FVector(1250.0, 2050.0, 360.0), 0.01);
		Check(bXf && bOffsets, TEXT("geometry — cell size 100/25 cm, block transform = Cell*cellCm (small 4x4x4 = 1 m), structure yaw 90 rotates cell offsets and the spotlight beam (+X), lamp offset (50,50,60)"));
	}

	// ------------------------------------------------------------------ 5) pool selection (nearest powered N within distance, unpowered never selected)
	{
		auto MakeCand = [](int32 StructId, int32 BlockIdx, bool bSpot, float Frac, const FVector& Pos)
		{
			FLightCandidate C;
			C.StructureId = StructId;
			C.BlockIndex = BlockIdx;
			C.DefId = FName(bSpot ? TEXT("spotlight") : TEXT("lamp"));
			C.bSpotlight = bSpot;
			C.PowerFraction = Frac;
			C.WorldPos = Pos;
			return C;
		};
		TArray<FLightCandidate> Cands;
		Cands.Add(MakeCand(1, 0, false, 1.0f, FVector(300.0, 0.0, 0.0)));   // 0: powered, 300 cm
		Cands.Add(MakeCand(1, 1, true, 0.5f, FVector(100.0, 0.0, 0.0)));    // 1: powered (dimmed), 100 cm
		Cands.Add(MakeCand(1, 2, false, 0.0f, FVector(50.0, 0.0, 0.0)));    // 2: unpowered, nearest -> never selected
		Cands.Add(MakeCand(2, 0, false, 1.0f, FVector(9000.0, 0.0, 0.0)));  // 3: powered, beyond 6500 cm cull
		Cands.Add(MakeCand(2, 1, true, 1.0f, FVector(0.0, 200.0, 0.0)));    // 4: powered, 200 cm
		Cands.Add(MakeCand(0, 5, false, 1.0f, FVector(0.0, 200.0, 0.0)));   // 5: powered, 200 cm tie with 4 -> lower StructureId first
		FLightSelection Sel;
		SelectActiveLights(Cands, FVector::ZeroVector, 2, DefaultMaxActiveDistanceCm, Sel);
		// 200 cm tie between candidate 4 (structure 2) and candidate 5 (structure 0): lower structure id wins -> ... 5, 4 ...
		const bool bTop2 = Sel.CandidateIndices.Num() == 2 && Sel.CandidateIndices[0] == 1 && Sel.CandidateIndices[1] == 5
			&& Sel.PoweredInRange == 4 && Sel.PoweredTotal == 5;
		FLightSelection SelAll;
		SelectActiveLights(Cands, FVector::ZeroVector, 12, DefaultMaxActiveDistanceCm, SelAll);
		const bool bOrder = SelAll.CandidateIndices.Num() == 4 && SelAll.CandidateIndices[0] == 1 && SelAll.CandidateIndices[1] == 5
			&& SelAll.CandidateIndices[2] == 4 && SelAll.CandidateIndices[3] == 0;
		FLightSelection SelNone, SelNoDist, SelZero;
		SelectActiveLights(Cands, FVector::ZeroVector, 0, DefaultMaxActiveDistanceCm, SelNone);
		SelectActiveLights(Cands, FVector::ZeroVector, 5, 0.0f, SelNoDist);
		SelectActiveLights(Cands, FVector::ZeroVector, 5, 1.0f, SelZero);
		// Far-away viewer: nothing in range.
		FLightSelection SelFar;
		SelectActiveLights(Cands, FVector(100000.0, 0.0, 0.0), 5, DefaultMaxActiveDistanceCm, SelFar);
		// Cap: 20 powered lights in range + MaxActive 12 -> exactly the 12 nearest.
		TArray<FLightCandidate> Many;
		for (int32 i = 0; i < 20; ++i)
		{
			Many.Add(MakeCand(1, i, (i % 2) == 0, 1.0f, FVector(100.0 * (20 - i), 0.0, 0.0)));
		}
		FLightSelection SelCap;
		SelectActiveLights(Many, FVector::ZeroVector, DefaultMaxActiveLights, DefaultMaxActiveDistanceCm, SelCap);
		bool bCapOk = SelCap.CandidateIndices.Num() == DefaultMaxActiveLights && SelCap.PoweredInRange == 20 && SelCap.PoweredTotal == 20;
		for (int32 k = 0; k < SelCap.CandidateIndices.Num(); ++k)
		{
			bCapOk &= (SelCap.CandidateIndices[k] == 19 - k); // nearest = largest x (100, 200, ... 1200 cm)
		}
		Check(bTop2 && bOrder && SelNone.CandidateIndices.Num() == 0 && SelNoDist.CandidateIndices.Num() == 0 && SelZero.CandidateIndices.Num() == 0
			&& SelNone.PoweredTotal == 5 && SelFar.CandidateIndices.Num() == 0 && SelFar.PoweredInRange == 0 && bCapOk,
			TEXT("pool selection — unpowered lights skipped, > 6500 cm culled, nearest-first order with deterministic ties (structure id, block index), MaxActive 12 cap keeps the 12 nearest of 20 in-range powered lights"));
	}

	// ------------------------------------------------------------------ 6) power accounting with real block defs (ExoPower::TickStructure)
	{
		// Solar 500 W (noon, up) -> delivered 490 W after 2 % line loss.
		const float Delivered = 500.0f * (1.0f - ExoPower::LineLoss);
		{
			// a) 1 lamp + 1 spotlight = 460 W <= 490 W -> both fully powered, surplus charges nothing (no battery).
			FExoStructure S = MakeLightsTestStructure();
			AddLightsTestBlock(S, TEXT("solar_panel"), FIntVector(0, 0, 0));
			const int32 Lamp = AddLightsTestBlock(S, TEXT("lamp"), FIntVector(2, 0, 0));
			const int32 Spot = AddLightsTestBlock(S, TEXT("spotlight"), FIntVector(3, 0, 0));
			ExoPower::TickStructure(S, LightsNoonEnv(), 1.0f);
			const bool bOk = S.Blocks[Lamp].bRequestPower && S.Blocks[Spot].bRequestPower
				&& Near(S.Blocks[Lamp].InPowerW, 60.0f, 0.01f) && S.Blocks[Lamp].bPowered
				&& Near(S.Blocks[Spot].InPowerW, 400.0f, 0.01f) && S.Blocks[Spot].bPowered
				&& Near(S.TotalUseW, 460.0f, 0.02f) && Near(S.TotalGenW, 500.0f, 0.05f)
				&& Near(PowerFraction(S.Blocks[Lamp].InPowerW, 60.0f), 1.0f, 1e-4f) && Near(PowerFraction(S.Blocks[Spot].InPowerW, 400.0f), 1.0f, 1e-4f);
			Check(bOk, TEXT("power — solar 500 W (490 W delivered): lamp draws 60 W and spotlight 400 W, both fully powered (fraction 1), TotalUseW = 460 W"));
		}
		{
			// b) 1 lamp + 2 spotlights = 860 W demand on 490 W -> shared proportionally: every light gets the same fraction.
			FExoStructure S = MakeLightsTestStructure();
			AddLightsTestBlock(S, TEXT("solar_panel"), FIntVector(0, 0, 0));
			const int32 Lamp = AddLightsTestBlock(S, TEXT("lamp"), FIntVector(2, 0, 0));
			const int32 SpotA = AddLightsTestBlock(S, TEXT("spotlight"), FIntVector(3, 0, 0));
			const int32 SpotB = AddLightsTestBlock(S, TEXT("spotlight"), FIntVector(4, 0, 0));
			ExoPower::TickStructure(S, LightsNoonEnv(), 1.0f);
			const float Frac = Delivered / 860.0f;
			const bool bOk = !S.Blocks[Lamp].bPowered && !S.Blocks[SpotA].bPowered && !S.Blocks[SpotB].bPowered
				&& Near(S.Blocks[Lamp].InPowerW, 60.0f * Frac, 0.02f) && Near(S.Blocks[SpotA].InPowerW, 400.0f * Frac, 0.05f) && Near(S.Blocks[SpotB].InPowerW, 400.0f * Frac, 0.05f)
				&& Near(S.Blocks[Lamp].InPowerW + S.Blocks[SpotA].InPowerW + S.Blocks[SpotB].InPowerW, Delivered, 0.05f)
				&& Near(PowerFraction(S.Blocks[Lamp].InPowerW, 60.0f), PowerFraction(S.Blocks[SpotA].InPowerW, 400.0f), 1e-4f)
				&& Near(PowerFraction(S.Blocks[SpotB].InPowerW, 400.0f), Frac, 1e-4f) && Near(S.TotalUseW, Delivered, 0.05f);
			Check(bOk, TEXT("power — brownout: lamp 60 W + 2 spotlights 800 W on 490 W share proportionally (fraction 490/860 = 0.5698 for each, InPowerW 34.2 / 227.9 / 227.9 W, sum = 490 W, bPowered false)"));
		}
		{
			// d) battery only: charged large battery feeds a 60 W lamp; energy drains 60 W * 1 s.
			FExoStructure S = MakeLightsTestStructure();
			const int32 Bat = AddLightsTestBlock(S, TEXT("battery_large"), FIntVector(0, 0, 0));
			const int32 Lamp = AddLightsTestBlock(S, TEXT("lamp"), FIntVector(1, 0, 0));
			S.Blocks[Bat].ChargeWh = 100.0f;
			ExoPower::TickStructure(S, LightsNoonEnv(), 1.0f);
			const float ExpectedWh = 100.0f - 60.0f / 3600.0f;
			const bool bOk = Near(S.Blocks[Lamp].InPowerW, 60.0f, 0.01f) && S.Blocks[Lamp].bPowered && Near(S.TotalUseW, 60.0f, 0.01f)
				&& Near(S.Blocks[Bat].DischargeW, 60.0f, 0.05f) && Near(S.Blocks[Bat].ChargeWh, ExpectedWh, 1e-4f)
				&& Near(S.StoredWh, ExpectedWh, 1e-4f) && Near(S.BalanceW, 0.0f, 0.05f);
			Check(bOk, TEXT("power — battery only: charged large battery discharges 60 W into the lamp (InPowerW 60, bPowered true), StoredWh drops by 60 Wh/3600 per second"));
		}
		{
			// e) small battery (80 W max discharge) + spotlight 400 W -> dimmed to 20 %.
			FExoStructure S = MakeLightsTestStructure();
			const int32 Bat = AddLightsTestBlock(S, TEXT("battery_small"), FIntVector(0, 0, 0));
			const int32 Spot = AddLightsTestBlock(S, TEXT("spotlight"), FIntVector(1, 0, 0));
			S.Blocks[Bat].ChargeWh = 200.0f;
			ExoPower::TickStructure(S, LightsNoonEnv(), 1.0f);
			const bool bOk = Near(S.Blocks[Spot].InPowerW, 80.0f, 0.02f) && !S.Blocks[Spot].bPowered
				&& Near(PowerFraction(S.Blocks[Spot].InPowerW, 400.0f), 0.2f, 1e-3f) && Near(S.Blocks[Bat].DischargeW, 80.0f, 0.05f)
				&& Near(S.TotalUseW, 80.0f, 0.05f);
			Check(bOk, TEXT("power — discharge limit: small battery (80 W max) feeding a 400 W spotlight supplies 80 W -> power fraction 0.20 (dimmed to 20 %), battery drains at 80 W"));
		}
		{
			// f) incomplete lamp does not draw; complete lamp on the same solar still gets full 60 W.
			FExoStructure S = MakeLightsTestStructure();
			AddLightsTestBlock(S, TEXT("solar_panel"), FIntVector(0, 0, 0));
			const int32 FrameLamp = AddLightsTestBlock(S, TEXT("lamp"), FIntVector(0, 1, 0), /*Progress*/ 50);
			const int32 FullLamp = AddLightsTestBlock(S, TEXT("lamp"), FIntVector(2, 0, 0));
			ExoPower::TickStructure(S, LightsNoonEnv(), 1.0f);
			const bool bOk = S.Blocks[FrameLamp].PowerComponent < 0 && !S.Blocks[FrameLamp].bRequestPower && S.Blocks[FrameLamp].InPowerW == 0.0f && !S.Blocks[FrameLamp].bPowered
				&& S.Blocks[FullLamp].PowerComponent >= 0 && Near(S.Blocks[FullLamp].InPowerW, 60.0f, 0.01f) && S.Blocks[FullLamp].bPowered
				&& Near(S.TotalUseW, 60.0f, 0.01f);
			Check(bOk, TEXT("power — incomplete lamp frame (50 %) draws nothing (no component, InPowerW 0, bRequestPower false); the complete lamp on the same solar still draws 60 W"));

			// g) disabled lamp draws nothing even on a connected structure; the other lamp keeps its 60 W.
			FExoStructure S2 = MakeLightsTestStructure();
			AddLightsTestBlock(S2, TEXT("solar_panel"), FIntVector(0, 0, 0));
			const int32 OffLamp = AddLightsTestBlock(S2, TEXT("lamp"), FIntVector(2, 0, 0), 100, /*bEnabled*/ false);
			const int32 OnLamp = AddLightsTestBlock(S2, TEXT("lamp"), FIntVector(3, 0, 0));
			S2.Blocks[OffLamp].bRequestPower = true; // stale request from before the toggle
			ExoPower::TickStructure(S2, LightsNoonEnv(), 1.0f);
			const bool bOffOk = !S2.Blocks[OffLamp].bRequestPower && S2.Blocks[OffLamp].InPowerW == 0.0f && !S2.Blocks[OffLamp].bPowered
				&& Near(S2.Blocks[OnLamp].InPowerW, 60.0f, 0.01f) && Near(S2.TotalUseW, 60.0f, 0.01f);
			// h) priority: refiner (40 W, all-or-nothing) is served first, lights share the remaining 450 W.
			FExoStructure S3 = MakeLightsTestStructure();
			AddLightsTestBlock(S3, TEXT("solar_panel"), FIntVector(0, 0, 0));
			const int32 Ref = AddLightsTestBlock(S3, TEXT("refiner"), FIntVector(2, 0, 0));
			const int32 Lamp3 = AddLightsTestBlock(S3, TEXT("lamp"), FIntVector(4, 0, 0));
			const int32 Spot3 = AddLightsTestBlock(S3, TEXT("spotlight"), FIntVector(5, 0, 0));
			S3.Blocks[Ref].bRequestPower = true;
			ExoPower::TickStructure(S3, LightsNoonEnv(), 1.0f);
			const float Remaining = Delivered - 40.0f; // 450 W
			const bool bPrioOk = Near(S3.Blocks[Ref].InPowerW, 40.0f, 0.01f) && S3.Blocks[Ref].bPowered
				&& Near(S3.Blocks[Lamp3].InPowerW, Remaining * 60.0f / 460.0f, 0.05f) && Near(S3.Blocks[Spot3].InPowerW, Remaining * 400.0f / 460.0f, 0.05f)
				&& Near(S3.TotalUseW, Delivered, 0.05f);
			Check(bOffOk && bPrioOk, TEXT("power — disabled lamp draws 0 W (stale request cleared) while the enabled lamp keeps 60 W; priority: refiner 40 W served first, remaining 450 W shared by lamp + spotlight proportionally (58.7 / 391.3 W)"));
		}
		{
			// i) zero power: no producers, no battery -> lights off (fraction 0).
			FExoStructure S = MakeLightsTestStructure();
			const int32 Lamp = AddLightsTestBlock(S, TEXT("lamp"), FIntVector(0, 0, 0));
			const int32 Spot = AddLightsTestBlock(S, TEXT("spotlight"), FIntVector(1, 0, 0));
			ExoPower::TickStructure(S, LightsNoonEnv(), 1.0f);
			const bool bOk = S.Blocks[Lamp].InPowerW == 0.0f && S.Blocks[Spot].InPowerW == 0.0f && !S.Blocks[Lamp].bPowered && !S.Blocks[Spot].bPowered
				&& S.TotalUseW == 0.0f && Near(LampIntensityFor(PowerFraction(S.Blocks[Lamp].InPowerW, 60.0f), LampIntensityCd), 0.0f, 1e-6f)
				&& Near(SpotIntensityFor(PowerFraction(S.Blocks[Spot].InPowerW, 400.0f), SpotIntensityCd), 0.0f, 1e-6f);
			Check(bOk, TEXT("power — no generation / no battery: both lights draw 0 W, fraction 0, intensities 0 cd (off)"));
		}
	}

	// ------------------------------------------------------------------ 7) nav / debug strings
	{
		const FString Text = DescribePoolState(3, 2, 7, 9);
		Check(Text.Contains(TEXT("5 active")) && Text.Contains(TEXT("lamp 3")) && Text.Contains(TEXT("spot 2")) && Text.Contains(TEXT("powered in range 7")),
			TEXT("DescribePoolState formats the pool summary (active / lamp / spot / powered in range / total)"));
	}

	UE_LOG(LogTemp, Display, TEXT("ExoLights::SelfTests: %d passed, %d failed"), PassCount, FailCount);
}
