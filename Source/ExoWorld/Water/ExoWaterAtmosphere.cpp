#include "Water/ExoWaterAtmosphere.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "UObject/UnrealType.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoWaterMist.h"
#include "Water/ExoWaterRenderer.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"

namespace
{
	const TCHAR* FogAreaClassPath = TEXT("/Game/FogArea/Blueprints/BP_FogArea.BP_FogArea_C");
	const TCHAR* MistMeshPath = TEXT("/Game/Water/Mist/SM_MistPuff.SM_MistPuff");
	const TCHAR* MistMaterialPath = TEXT("/Game/Water/Mist/M_MistSoft.M_MistSoft");
	const TCHAR* FallbackSpherePath = TEXT("/Engine/BasicShapes/Sphere.Sphere");
	const TCHAR* SprayMaterialPath = TEXT("/Game/Water/Mist/M_Spray.M_Spray");
	const TCHAR* LakeMistMaterialPath = TEXT("/Game/Water/Mist/M_LakeMist.M_LakeMist");
	const int32 MaxMistSlots = 16;

	// --- Stage 5.9 WATER-VIS: spray droplets + waterfall mist plumes + mist pool budget ---------------
	TAutoConsoleVariable<int32> CVarWaterSpray(
		TEXT("Exo.Water.Spray"), -1,
		TEXT("Spray droplets at waterfall plunge lines and rapid churn (0 = off, 1 = on, -1 = AUTO by Exo.Water.Quality: Low 0, Medium/High/Ultra 1)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarWaterSprayBudget(
		TEXT("Exo.Water.SprayBudget"), -1,
		TEXT("Max live spray droplet instances (pooled ISM, one draw call; -1 = AUTO by Exo.Water.Quality: 0 / 24 / 48 / 72; clamped 0..128)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterSprayRange(
		TEXT("Exo.Water.SprayRange"), 2400.0f,
		TEXT("Spray / waterfall plume spawn range around the camera in cm (clamped 600..8000)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarWaterFalls(
		TEXT("Exo.Water.Falls"), -1,
		TEXT("Waterfall mist plumes from renderer waterfall markers (-1 = AUTO by Exo.Water.Quality: Low 0, Medium/High/Ultra 1; 0 = off, 1 = on). Legacy Exo.Water.MistFalls 1 also forces them on. Plumes share the mist pool."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarWaterMistBudget(
		TEXT("Exo.Water.MistBudget"), -1,
		TEXT("Mist pool size (slots) for own mist (-1 = AUTO by Exo.Water.Quality: Low 8, Medium 8, High 8, Ultra 12; clamped 1..16)."),
		ECVF_Default);

	// --- Stage 6.0 WATER-FX: volumetric lake mist (pooled ISM puffs, HDR-bright time-of-day look) ------------
	TAutoConsoleVariable<int32> CVarWaterLakeMist(
		TEXT("Exo.Water.LakeMist"), -1,
		TEXT("Volumetric lake mist puffs over lake water (0 = off, 1 = on, -1 = AUTO by Exo.Water.Quality: Low 0, Medium/High/Ultra 1). Also gated by master Exo.Water.Mist (0 = off) and Exo.Water.MistMode (0 = off)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarWaterLakeMistBudget(
		TEXT("Exo.Water.LakeMistBudget"), -1,
		TEXT("Max live lake mist puffs (pooled ISM, one draw call; -1 = AUTO by Exo.Water.Quality: 0 / 28 / 48 / 64; clamped 0..64)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterLakeMistDensity(
		TEXT("Exo.Water.LakeMistDensity"), 1.25f,
		TEXT("Lake mist density / opacity multiplier (default 1.25; clamped 0..3; 0 = invisible)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterLakeMistBrightness(
		TEXT("Exo.Water.LakeMistBrightness"), 1.0f,
		TEXT("Lake mist brightness multiplier on top of the time-of-day HDR look (default 1.0; clamped 0.2..3)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterLakeMistRange(
		TEXT("Exo.Water.LakeMistRange"), 6500.0f,
		TEXT("Lake mist draw / scan radius around the camera in cm (default 6500 = 65 m; clamped 1500..15000)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWaterMist(
		TEXT("Exo.Water.Mist"),
		1,
		TEXT("Master switch for water mist (0 = off, 1 = on; lake mist only by default)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWaterMistMode(
		TEXT("Exo.Water.MistMode"),
		1,
		TEXT("Mist rendering backend: 0 = off, 1 = own soft light-grey mist (SM_MistPuff + M_MistSoft; default, two-sided/depth-faded), 2 = legacy /Game/FogArea BP_FogArea pack (one-sided additive volume blendable)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWaterMistRivers(
		TEXT("Exo.Water.MistRivers"),
		0,
		TEXT("River / stream mist along ExoHydrology::CollectRiversInBox segments: 0 = off (Stage 5.3 default - mist exists only over lakes), 1 = on (uses RiverMist* UPROPERTY tunables)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWaterMistFalls(
		TEXT("Exo.Water.MistFalls"),
		0,
		TEXT("Waterfall mist wisps from AExoWaterWorldActor waterfall markers: 0 = off (Stage 5.3 default - lakes only), 1 = on."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarWaterMistRadius(
		TEXT("Exo.Water.MistRadius"),
		15000.0f,
		TEXT("Mist search radius around the camera in cm (clamped 1000..40000)."),
		ECVF_Default);

	// Runtime tuning knobs (negative = use the AExoWaterAtmosphere UPROPERTY defaults).
	TAutoConsoleVariable<float> CVarWaterMistDensity(
		TEXT("Exo.Water.MistDensity"),
		-1.0f,
		TEXT("Density override: own mist base opacity density (UPROPERTY MistDensity 0.62) or BP_FogArea general_data.Density; default -1 = use defaults."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterMistEmissive(
		TEXT("Exo.Water.MistEmissive"),
		-1.0f,
		TEXT("Multiplier on mist brightness/emissive (own mist: MistBrightness 2.0; pack: FogDataEmissive); default -1 = 1.0."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterMistCoverage(
		TEXT("Exo.Water.MistCoverage"),
		-1.0f,
		TEXT("Override lake mist horizontal radius / lake radius (default -1 = LakeMistCoverage 0.85)."),
		ECVF_Default);

	/** Live water quality level (Exo.Water.Quality, defined in ExoWaterRenderer.cpp; 0 Low .. 3 Ultra, fallback 2). */
	int32 GetWaterQualityLevel()
	{
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.Water.Quality")))
		{
			return FMath::Clamp(CVar->GetInt(), 0, 3);
		}
		return 2;
	}

	int32 ResolveSprayBudget()
	{
		static const int32 Auto[4] = { 0, 24, 48, 72 };
		const int32 Q = GetWaterQualityLevel();
		const int32 SprayOn = CVarWaterSpray.GetValueOnGameThread();
		if (SprayOn == 0 || (SprayOn < 0 && Q <= 0))
		{
			return 0;
		}
		const int32 Raw = CVarWaterSprayBudget.GetValueOnGameThread();
		return FMath::Clamp(Raw >= 0 ? Raw : Auto[Q], 0, 128);
	}

	int32 ResolveMistBudget()
	{
		static const int32 Auto[4] = { 8, 8, 8, 12 };
		const int32 Raw = CVarWaterMistBudget.GetValueOnGameThread();
		return FMath::Clamp(Raw > 0 ? Raw : Auto[GetWaterQualityLevel()], 1, MaxMistSlots);
	}

	bool ResolveFallsEnabled()
	{
		if (CVarWaterMistFalls.GetValueOnGameThread() != 0)
		{
			return true; // legacy Stage 5.3 opt-in still forces waterfall wisps on
		}
		const int32 Raw = CVarWaterFalls.GetValueOnGameThread();
		if (Raw == 0)
		{
			return false;
		}
		if (Raw > 0)
		{
			return true;
		}
		return GetWaterQualityLevel() >= 1; // AUTO: Medium+
	}

	int32 ResolveFallsWispCap()
	{
		if (CVarWaterMistFalls.GetValueOnGameThread() != 0)
		{
			return 2; // legacy opt-in: keep the old 2-wisp cap
		}
		static const int32 Auto[4] = { 0, 2, 3, 4 };
		const int32 Raw = CVarWaterFalls.GetValueOnGameThread();
		if (Raw > 0)
		{
			return FMath::Clamp(Raw, 1, 4);
		}
		return Auto[GetWaterQualityLevel()];
	}

	int32 ResolveRequestedBackend()
	{
		if (CVarWaterMist.GetValueOnGameThread() == 0)
		{
			return 0;
		}
		const int32 Mode = CVarWaterMistMode.GetValueOnGameThread();
		if (Mode <= 0)
		{
			return 0;
		}
		return Mode == 2 ? 2 : 1;
	}

	const TCHAR* BackendName(int32 Backend)
	{
		return Backend == 1 ? TEXT("own-mist") : (Backend == 2 ? TEXT("fogarea-pack") : TEXT("off"));
	}

	const TCHAR* KindName(int32 Kind)
	{
		return Kind == 1 ? TEXT("river") : (Kind == 2 ? TEXT("fall") : TEXT("lake"));
	}

	const TCHAR* RiverSourceName(int32 Source)
	{
		return Source == 1 ? TEXT("CollectRiversInBox") : (Source == 2 ? TEXT("SampleColumnFallback") : TEXT("none"));
	}

	int32 HashTargetId(int32 A, int32 B, int32 Salt)
	{
		return static_cast<int32>(HashCombine(HashCombine(GetTypeHash(A), GetTypeHash(B)), GetTypeHash(Salt)));
	}

	int32 MakeRiverTargetId(uint16 RegionId, int32 BucketX, int32 BucketY)
	{
		const int32 H1 = static_cast<int32>(HashCombine(GetTypeHash(static_cast<uint32>(RegionId)), GetTypeHash(static_cast<uint32>(BucketX))));
		return HashTargetId(H1, BucketY, 0x52564D); // "RVM"
	}

	bool IsRiverSample(const FExoHydroSample& S)
	{
		return (S.Type == EExoWaterBody::Stream || S.Type == EExoWaterBody::River) && FMath::IsFinite(S.SurfaceZcm);
	}

	void HandleAtmosphereStatsCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World;
		if (!W && GEngine)
		{
			W = GEngine->GetWorldContexts().Num() > 0 ? GEngine->GetWorldContexts()[0].World() : nullptr;
		}
		if (!W)
		{
			return;
		}
		AExoWaterAtmosphere* Atmo = AExoWaterAtmosphere::FindForWorld(W);
		if (!Atmo)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphereStats: no AExoWaterAtmosphere in this world."));
			return;
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphereStats: backend=%s mode=%d active=%d spawnedTotal=%d slots=%d targets=%d [lakes=%d rivers=%d falls=%d; riverSegments=%d riverSource=%s] update=%.3f ms (Exo.Water.Mist=%d Exo.Water.MistMode=%d Exo.Water.MistRivers=%d Exo.Water.MistFalls=%d radius=%.0f cm)."),
			BackendName(Atmo->GetBackendMode()), Atmo->GetBackendMode(), Atmo->GetActiveMistCount(), Atmo->GetSpawnedTotal(), Atmo->GetSlots().Num(),
			Atmo->GetLastLakeTargetCount() + Atmo->GetLastRiverTargetCount() + Atmo->GetLastWaterfallTargetCount(),
			Atmo->GetLastLakeTargetCount(), Atmo->GetLastRiverTargetCount(), Atmo->GetLastWaterfallTargetCount(),
			Atmo->GetLastRiverSegmentCount(), RiverSourceName(Atmo->GetLastRiverSource()), Atmo->GetLastUpdateMs(),
			CVarWaterMist.GetValueOnGameThread(), CVarWaterMistMode.GetValueOnGameThread(), CVarWaterMistRivers.GetValueOnGameThread(),
			CVarWaterMistFalls.GetValueOnGameThread(), CVarWaterMistRadius.GetValueOnGameThread());
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphereStats: spray active=%d/%d sources=%d spawnedTotal=%llu (Exo.Water.Spray=%d Exo.Water.SprayBudget=%d Exo.Water.SprayRange=%.0f cm; Exo.Water.Falls=%d Exo.Water.MistBudget=%d)."),
			Atmo->GetActiveSprayCount(), Atmo->GetSprayBudget(), Atmo->GetSpraySourceCount(), static_cast<unsigned long long>(Atmo->GetSpraySpawnedTotal()),
			CVarWaterSpray.GetValueOnGameThread(), CVarWaterSprayBudget.GetValueOnGameThread(), CVarWaterSprayRange.GetValueOnGameThread(),
			CVarWaterFalls.GetValueOnGameThread(), CVarWaterMistBudget.GetValueOnGameThread());
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphereStats: lakeMist active=%d/%d pool=%d (Exo.Water.LakeMist=%d Exo.Water.LakeMistBudget=%d Exo.Water.LakeMistDensity=%.2f Exo.Water.LakeMistBrightness=%.2f Exo.Water.LakeMistRange=%.0f cm)."),
			Atmo->GetActiveLakeMistCount(), Atmo->GetLakeMistBudget(), Atmo->GetLakeMistPoolSize(),
			CVarWaterLakeMist.GetValueOnGameThread(), CVarWaterLakeMistBudget.GetValueOnGameThread(), CVarWaterLakeMistDensity.GetValueOnGameThread(),
			CVarWaterLakeMistBrightness.GetValueOnGameThread(), CVarWaterLakeMistRange.GetValueOnGameThread());
		const TArray<FExoWaterMistSlot>& Slots = Atmo->GetSlots();
		for (int32 i = 0; i < Slots.Num(); ++i)
		{
			const FExoWaterMistSlot& S = Slots[i];
			UE_LOG(LogExoRender, Log, TEXT("  slot %d: actor=%s kind=%s target=%d region=%u alpha=%.2f strength=%.2f/%.2f loc=(%.0f, %.0f, %.0f) scale3d=(%.0f, %.0f, %.0f) cm"),
				i, S.Actor ? *S.Actor->GetName() : TEXT("<none>"), KindName(S.Kind), S.bHasTarget ? 1 : 0, static_cast<uint32>(S.RegionId),
				S.CurrentAlpha, S.CurrentStrength, S.TargetStrength,
				S.Location.X, S.Location.Y, S.Location.Z, S.CurrentScale3D.X, S.CurrentScale3D.Y, S.CurrentScale3D.Z);
		}
	}

	/**
	 * Stage 6.0: time-of-day look for the lake mist + waterfall plumes, derived from AExoWorldEnvironment's public
	 * clock getters (sun elevation / night amount) and the user brightness / density cvars. Falls back to a bright
	 * day look when no environment exists (tests / editor preview).
	 */
	FExoLakeMistLook ComputeLakeMistLookForWorld(UWorld* World)
	{
		float SunEl = 32.0f;
		float Night01 = 0.0f;
		if (World)
		{
			for (TActorIterator<AExoWorldEnvironment> It(World); It; ++It)
			{
				SunEl = It->GetSunElevationDegrees();
				Night01 = It->GetNightAmount01();
				break;
			}
		}
		const float BrightScale = FMath::Clamp(CVarWaterLakeMistBrightness.GetValueOnGameThread(), 0.2f, 3.0f);
		const float DensityScale = FMath::Clamp(CVarWaterLakeMistDensity.GetValueOnGameThread(), 0.0f, 3.0f);
		return ExoWaterMist::ComputeLook(SunEl, Night01, BrightScale, DensityScale);
	}

	void LogPackSlotDiagnostics(const FExoWaterMistSlot& S)
	{
		AActor* Actor = S.Actor;
		if (!Actor)
		{
			return;
		}
		const FVector Loc = Actor->GetActorLocation();
		const FVector Sc = Actor->GetActorScale3D();
		for (UActorComponent* Comp : Actor->GetComponents())
		{
			UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp);
			if (!Prim)
			{
				continue;
			}
			const FBoxSphereBounds Bounds = Prim->Bounds;
			FString Params;
			if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Prim->GetMaterial(0)))
			{
				float Density = -1.0f, GlobalWind = -1.0f, MaskMargin = -1.0f, NoiseInt = -1.0f;
				FLinearColor Emissive(0, 0, 0, 0), Base(0, 0, 0, 0);
				MID->GetScalarParameterValue(FName(TEXT("Density")), Density);
				MID->GetScalarParameterValue(FName(TEXT("Global Wind")), GlobalWind);
				MID->GetScalarParameterValue(FName(TEXT("Mask Margin")), MaskMargin);
				MID->GetScalarParameterValue(FName(TEXT("Base Noise Intensity")), NoiseInt);
				MID->GetVectorParameterValue(FName(TEXT("Emissive Color")), Emissive);
				MID->GetVectorParameterValue(FName(TEXT("Base Color")), Base);
				Params = FString::Printf(TEXT(" | MID Density=%.3f GlobalWind=%.2f MaskMargin=%.2f NoiseInt=%.2f Emissive=(%.3f,%.3f,%.3f) Base=(%.2f,%.2f,%.2f)"),
					Density, GlobalWind, MaskMargin, NoiseInt, Emissive.R, Emissive.G, Emissive.B, Base.R, Base.G, Base.B);
			}
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   pack slot actor '%s' hidden=%d loc=(%.0f, %.0f, %.0f) scale=%.2f | %s '%s' visible=%d boundsOrigin=(%.0f, %.0f, %.0f) extent=(%.0f, %.0f, %.0f) mat=%s%s"),
				*Actor->GetName(), Actor->IsHidden() ? 1 : 0, Loc.X, Loc.Y, Loc.Z, Sc.X,
				*Prim->GetClass()->GetName(), *Prim->GetName(), Prim->IsVisible() ? 1 : 0,
				Bounds.Origin.X, Bounds.Origin.Y, Bounds.Origin.Z, Bounds.BoxExtent.X, Bounds.BoxExtent.Y, Bounds.BoxExtent.Z,
				Prim->GetMaterial(0) ? *Prim->GetMaterial(0)->GetPathName() : TEXT("<none>"), *Params);
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoWaterAtmosphereStatsCmd(
		TEXT("ExoWaterAtmosphereStats"),
		TEXT("Log the lake/river/waterfall mist pool state (backend, targets breakdown, slots, alpha, update ms)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleAtmosphereStatsCommand));
}

// ===========================================================================
// AExoWaterMistPuff
// ===========================================================================
AExoWaterMistPuff::AExoWaterMistPuff()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);
	SetActorHiddenInGame(true);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("MistRoot"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);

	const TCHAR* Names[NumPuffs] = { TEXT("PuffA"), TEXT("PuffB"), TEXT("PuffC") };
	for (int32 i = 0; i < NumPuffs; ++i)
	{
		UStaticMeshComponent* Comp = CreateDefaultSubobject<UStaticMeshComponent>(Names[i]);
		Comp->SetupAttachment(Root);
		Comp->SetMobility(EComponentMobility::Movable);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetGenerateOverlapEvents(false);
		Comp->SetCastShadow(false);
		Comp->SetReceivesDecals(false);
		Comp->SetCanEverAffectNavigation(false);
		Comp->bUseAsOccluder = false;
		Comp->bAffectDistanceFieldLighting = false;
		// Nanite cannot draw translucent materials: force the plain static-mesh path.
		Comp->bDisallowNanite = true;
		Comp->SetTranslucentSortPriority(2);
		Comp->SetVisibility(false, true);
		Puffs.Add(Comp);
	}
}

void AExoWaterMistPuff::InitializeMistPuff(const FLinearColor& InColor, float InBrightness, float InMaxOpacity)
{
	BaseColor = InColor;
	BaseBrightness = InBrightness;
	BaseMaxOpacity = FMath::Clamp(InMaxOpacity, 0.05f, 1.0f);
	if (bInitialized)
	{
		for (UMaterialInstanceDynamic* MID : MIDs)
		{
			if (MID)
			{
				MID->SetVectorParameterValue(FName(TEXT("MistColor")), BaseColor);
				MID->SetScalarParameterValue(FName(TEXT("Brightness")), BaseBrightness);
				MID->SetScalarParameterValue(FName(TEXT("MaxOpacity")), BaseMaxOpacity);
			}
		}
		return;
	}
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, MistMeshPath);
	if (!Mesh)
	{
		Mesh = LoadObject<UStaticMesh>(nullptr, FallbackSpherePath);
		UE_LOG(LogExoRender, Warning, TEXT("ExoWaterAtmosphere: mist mesh %s missing; using fallback %s."), MistMeshPath, FallbackSpherePath);
	}
	UMaterialInterface* Mat = LoadObject<UMaterialInterface>(nullptr, MistMaterialPath);
	if (!Mat)
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: mist material %s missing; own mist cannot render."), MistMaterialPath);
	}
	MIDs.Reset();
	for (int32 i = 0; i < Puffs.Num() && i < NumPuffs; ++i)
	{
		UStaticMeshComponent* Comp = Puffs[i];
		if (!Comp)
		{
			MIDs.Add(nullptr);
			continue;
		}
		Comp->SetStaticMesh(Mesh);
		Comp->SetRelativeLocation(FVector(PuffRelLoc[i][0], PuffRelLoc[i][1], PuffRelLoc[i][2]));
		Comp->SetRelativeScale3D(FVector(PuffRelScale[i]));
		Comp->SetVisibility(false, true);
		UMaterialInstanceDynamic* MID = nullptr;
		if (Mat)
		{
			MID = UMaterialInstanceDynamic::Create(Mat, this);
			if (MID)
			{
				MID->SetVectorParameterValue(FName(TEXT("MistColor")), BaseColor);
				MID->SetScalarParameterValue(FName(TEXT("Brightness")), BaseBrightness);
				MID->SetScalarParameterValue(FName(TEXT("MaxOpacity")), BaseMaxOpacity);
				MID->SetScalarParameterValue(FName(TEXT("Alpha")), 0.0f);
				MID->SetScalarParameterValue(FName(TEXT("Density")), 0.0f);
				Comp->SetMaterial(0, MID);
			}
			else
			{
				Comp->SetMaterial(0, Mat);
			}
		}
		MIDs.Add(MID);
	}
	bInitialized = true;
	LastAlpha = -1.0f;
	LastDensity = -1.0f;
	LastBrightness = -1.0f;
}

void AExoWaterMistPuff::SetMistLook(const FLinearColor& InColor, float InBrightness, float InMinEmissive, float InMaxOpacity)
{
	BaseColor = InColor;
	BaseBrightness = InBrightness;
	BaseMaxOpacity = FMath::Clamp(InMaxOpacity, 0.05f, 1.0f);
	BaseMinEmissive = FMath::Clamp(InMinEmissive, 0.0f, 8.0f);
	const bool bSameColor = FMath::IsNearlyEqual(InColor.R, PushedLookColor.R, 0.004f) && FMath::IsNearlyEqual(InColor.G, PushedLookColor.G, 0.004f)
		&& FMath::IsNearlyEqual(InColor.B, PushedLookColor.B, 0.004f);
	if (bSameColor && FMath::IsNearlyEqual(BaseBrightness, PushedLookBrightness, 0.006f) && FMath::IsNearlyEqual(BaseMinEmissive, PushedLookMinEmissive, 0.004f)
		&& FMath::IsNearlyEqual(BaseMaxOpacity, PushedLookMaxOpacity, 0.004f))
	{
		return;
	}
	PushedLookColor = InColor;
	PushedLookBrightness = BaseBrightness;
	PushedLookMinEmissive = BaseMinEmissive;
	PushedLookMaxOpacity = BaseMaxOpacity;
	LastBrightness = -1.0f;
	for (UMaterialInstanceDynamic* MID : MIDs)
	{
		if (!MID)
		{
			continue;
		}
		MID->SetVectorParameterValue(FName(TEXT("MistColor")), BaseColor);
		MID->SetScalarParameterValue(FName(TEXT("Brightness")), BaseBrightness);
		MID->SetScalarParameterValue(FName(TEXT("MinEmissive")), BaseMinEmissive);
		MID->SetScalarParameterValue(FName(TEXT("MaxOpacity")), BaseMaxOpacity);
	}
}

void AExoWaterMistPuff::ApplyMistVisual(const FVector& WorldLocation, const FRotator& Rotation, const FVector& RadiiCm,
	float InAlpha, float InStrength, float InDensity, float InDuration)
{
	if (!bInitialized)
	{
		return;
	}
	const float Fade = FMath::Clamp(InAlpha, 0.0f, 1.0f);
	const float Ease = FMath::SmoothStep(0.0f, 1.0f, Fade);
	const FVector Scale(RadiiCm.X / BaseRadiusCm * (0.90f + 0.10f * Ease), RadiiCm.Y / BaseRadiusCm * (0.90f + 0.10f * Ease), RadiiCm.Z / BaseRadiusCm * (0.88f + 0.12f * Ease));
	SetActorLocationAndRotation(WorldLocation, Rotation, false, nullptr, ETeleportType::TeleportPhysics);
	SetActorScale3D(Scale);
	const float Strength = FMath::Clamp(InStrength, 0.0f, 1.5f);
	const float Brightness = BaseBrightness * (1.0f + 0.10f * Ease);
	for (int32 i = 0; i < MIDs.Num(); ++i)
	{
		UMaterialInstanceDynamic* MID = MIDs[i];
		if (!MID)
		{
			continue;
		}
		const float A = FMath::Clamp(Fade * Strength * PuffAlphaMul[i], 0.0f, 1.5f);
		const float D = InDensity * PuffDensityMul[i];
		MID->SetScalarParameterValue(FName(TEXT("Alpha")), A);
		MID->SetScalarParameterValue(FName(TEXT("Density")), D);
		if (!FMath::IsNearlyEqual(Brightness, LastBrightness, 0.01f))
		{
			MID->SetScalarParameterValue(FName(TEXT("Brightness")), Brightness);
		}
	}
	LastAlpha = Fade;
	LastDensity = InDensity;
	LastBrightness = Brightness;
}

void AExoWaterMistPuff::SetMistHidden(bool bInHidden)
{
	if (bHiddenState == bInHidden)
	{
		return;
	}
	bHiddenState = bInHidden;
	SetActorHiddenInGame(bInHidden);
	for (UStaticMeshComponent* Comp : Puffs)
	{
		if (Comp)
		{
			Comp->SetVisibility(!bInHidden, true);
		}
	}
}

// ===========================================================================
// AExoWaterAtmosphere
// ===========================================================================
AExoWaterAtmosphere::AExoWaterAtmosphere()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	// Stage 5.9: ~30 Hz tick so spray droplets glide; the heavy mist pool still refreshes at 4 Hz (accumulator in Tick).
	PrimaryActorTick.TickInterval = 0.033f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);

	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("AtmoRoot"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);

	// Stage 5.9: pooled spray droplets - one InstancedStaticMeshComponent (single draw call) driven by a fixed
	// particle array; mesh + M_Spray are attached lazily on first update.
	SprayISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("SprayISM"));
	SprayISM->SetupAttachment(Root);
	SprayISM->SetMobility(EComponentMobility::Movable);
	SprayISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SprayISM->SetGenerateOverlapEvents(false);
	SprayISM->SetCastShadow(false);
	SprayISM->SetReceivesDecals(false);
	SprayISM->SetCanEverAffectNavigation(false);
	SprayISM->bUseAsOccluder = false;
	SprayISM->bAffectDistanceFieldLighting = false;
	SprayISM->bDisallowNanite = true; // translucent material: plain static-mesh path (Nanite cannot draw translucency)
	SprayISM->SetTranslucentSortPriority(3);
	SprayISM->SetVisibility(false, true);

	// Stage 6.0 WATER-FX: pooled volumetric lake mist puffs - one InstancedStaticMeshComponent (single draw call,
	// <= 64 instances, SM_MistPuff + /Game/Water/Mist/M_LakeMist) attached lazily on the first lake scan.
	LakeMistISM = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("LakeMistISM"));
	LakeMistISM->SetupAttachment(Root);
	LakeMistISM->SetMobility(EComponentMobility::Movable);
	LakeMistISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	LakeMistISM->SetGenerateOverlapEvents(false);
	LakeMistISM->SetCastShadow(false);
	LakeMistISM->SetReceivesDecals(false);
	LakeMistISM->SetCanEverAffectNavigation(false);
	LakeMistISM->bUseAsOccluder = false;
	LakeMistISM->bAffectDistanceFieldLighting = false;
	LakeMistISM->bDisallowNanite = true;
	LakeMistISM->SetTranslucentSortPriority(1);
	LakeMistISM->SetVisibility(false, true);
}

AExoWaterAtmosphere* AExoWaterAtmosphere::FindForWorld(const UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	for (TActorIterator<AExoWaterAtmosphere> It(World); It; ++It)
	{
		return *It;
	}
	return nullptr;
}

AExoWaterAtmosphere* AExoWaterAtmosphere::EnsureForWorld(UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	if (World->IsNetMode(NM_DedicatedServer) || !FApp::CanEverRender())
	{
		return nullptr;
	}
	if (AExoWaterAtmosphere* Existing = FindForWorld(World))
	{
		return Existing;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	AExoWaterAtmosphere* Actor = World->SpawnActor<AExoWaterAtmosphere>(AExoWaterAtmosphere::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Actor)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: spawned actor for world %s (net mode %d), pool=%d, search radius %.0f m, river range %.0f m."),
			*World->GetName(), static_cast<int32>(World->GetNetMode()), Actor->MaxMistActors, Actor->MistSearchRadiusCm * 0.01f, Actor->RiverMistRangeCm * 0.01f);
	}
	else
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: failed to spawn actor for world %s."), *World->GetName());
	}
	return Actor;
}

void AExoWaterAtmosphere::BeginPlay()
{
	Super::BeginPlay();
	Slots.SetNum(ResolveMistBudget());
	for (FExoWaterMistSlot& S : Slots)
	{
		S.Actor = nullptr;
	}
	// Fixed-size spray pools: reserve once, never allocate per frame.
	SpraySources.Reserve(64);
	// Stage 6.0: fixed-size lake mist pool (<= 64) + candidate scratch, reserve once.
	LakeMistSlots.SetNum(MaxLakeMistInstances);
	LakeMistCands.Reserve(512);
	ActiveBackend = -1;
	LastLogTime = FPlatformTime::Seconds();
}

void AExoWaterAtmosphere::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	DestroyAllSlots();
	HideAllSpray();
	HideAllLakeMist();
	SpraySources.Reset();
	SprayParticles.Reset();
	LakeMistCands.Reset();
	Super::EndPlay(EndPlayReason);
}

void AExoWaterAtmosphere::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	// Stage 5.9: mist pool + target scans still refresh at 4 Hz; spray droplets integrate every tick (~30 Hz).
	SprayMistAccumulator += Dt;
	if (SprayMistAccumulator >= 0.24f)
	{
		const float MistDt = SprayMistAccumulator;
		SprayMistAccumulator = 0.0f;
		if (UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this))
		{
			UpdateAtmosphere(Water, MistDt, false);
		}
		else
		{
			UpdateAtmosphere(nullptr, MistDt, false);
		}
	}
	if (HasActorBegunPlay())
	{
		UpdateSpray(Dt);
		UpdateLakeMist(Dt);
	}
}

int32 AExoWaterAtmosphere::GetActiveMistCount() const
{
	int32 Count = 0;
	for (const FExoWaterMistSlot& S : Slots)
	{
		if (S.Actor && S.CurrentAlpha > 0.02f)
		{
			++Count;
		}
	}
	return Count;
}

int32 AExoWaterAtmosphere::GetActiveSprayCount() const
{
	int32 Count = 0;
	for (const FExoSprayParticle& P : SprayParticles)
	{
		if (P.bActive && P.Age < P.Life)
		{
			++Count;
		}
	}
	return Count;
}

void AExoWaterAtmosphere::EnsureSprayInitialized()
{
	if (bSprayInitialized)
	{
		return;
	}
	bSprayInitialized = true;
	SprayParticles.SetNum(MaxSprayInstances);
	for (FExoSprayParticle& P : SprayParticles)
	{
		P = FExoSprayParticle();
	}
	if (!SprayISM)
	{
		return;
	}
	SprayMeshAsset = LoadObject<UStaticMesh>(nullptr, FallbackSpherePath);
	SprayMaterialAsset = LoadObject<UMaterialInterface>(nullptr, SprayMaterialPath);
	if (!SprayMaterialAsset)
	{
		UE_LOG(LogExoRender, Warning, TEXT("ExoWaterAtmosphere: spray material %s missing; spray droplets disabled (run Scripts/water/run_water_assets.ps1)."), SprayMaterialPath);
	}
	if (!SprayMeshAsset || !SprayMaterialAsset)
	{
		return;
	}
	SprayISM->SetStaticMesh(SprayMeshAsset);
	SprayISM->SetMaterial(0, SprayMaterialAsset);
	if (SprayISM->GetInstanceCount() == 0)
	{
		TArray<FTransform> Init;
		Init.Init(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(0.0001f)), MaxSprayInstances);
		SprayISM->AddInstances(Init, false, true);
	}
	SprayInstanceCount = SprayISM->GetInstanceCount();
	SprayISM->SetVisibility(false, true);
	bSprayHidden = true;
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: spray pool ready (%d instances, material %s, mesh %s)."),
		SprayInstanceCount, *SprayMaterialAsset->GetName(), *SprayMeshAsset->GetName());
}

void AExoWaterAtmosphere::HideAllSpray()
{
	if (SprayISM && SprayInstanceCount > 0)
	{
		const FTransform Hidden(FRotator::ZeroRotator, FVector::ZeroVector, FVector(0.0001f));
		for (int32 i = 0; i < SprayInstanceCount; ++i)
		{
			SprayISM->UpdateInstanceTransform(i, Hidden, true, false, true);
		}
		SprayISM->MarkRenderStateDirty();
		SprayISM->SetVisibility(false, true);
	}
	bSprayHidden = true;
}

void AExoWaterAtmosphere::RefreshSpraySources(UWorld* World, const FVector& Camera)
{
	SpraySources.Reset();
	LastSpraySourceRefresh = FPlatformTime::Seconds();
	if (!World)
	{
		return;
	}
	const AExoWaterWorldActor* Renderer = AExoWaterWorldActor::FindForWorld(World);
	if (!Renderer)
	{
		return;
	}
	const float Range = FMath::Clamp(CVarWaterSprayRange.GetValueOnGameThread(), 600.0f, 8000.0f);
	const double RangeSq = static_cast<double>(Range) * Range;
	const FVector2D CamXY(Camera.X, Camera.Y);
	auto AddSource = [&](const FVector& Pos, const FVector2D& Dir, float Strength, float WidthCm, int32 Kind)
	{
		if (SpraySources.Num() >= 64 || Strength < 0.2f)
		{
			return;
		}
		const double DX = Pos.X - Camera.X;
		const double DY = Pos.Y - Camera.Y;
		if (DX * DX + DY * DY > RangeSq)
		{
			return;
		}
		FExoSpraySource S;
		S.Pos = Pos;
		S.Dir = Dir.IsNearlyZero() ? FVector2D(1.0, 0.0) : Dir.GetSafeNormal();
		S.Strength = FMath::Clamp(Strength, 0.2f, 1.0f);
		S.WidthCm = FMath::Clamp(WidthCm, 80.0f, 900.0f);
		S.Kind = Kind;
		SpraySources.Add(S);
	};
	// 1) Waterfall plunge lines: merge markers within 3.5 m into one wide source (sum widths, max strength).
	TArray<FExoSpraySource> FallGroup;
	FallGroup.Reserve(16);
	for (const FExoWaterfallMarker& M : Renderer->GetWaterfallMarkers())
	{
		if (M.Strength < 0.25f)
		{
			continue;
		}
		const FVector2D XY(M.Location.X, M.Location.Y);
		bool bMerged = false;
		for (FExoSpraySource& G : FallGroup)
		{
			if (FVector2D::DistSquared(FVector2D(G.Pos.X, G.Pos.Y), XY) < FMath::Square(350.0))
			{
				const FVector GPos = G.Pos;
				G.Pos = (GPos * G.WidthCm + M.Location * FMath::Max(M.WidthCm, 100.0f)) / (G.WidthCm + FMath::Max(M.WidthCm, 100.0f));
				G.WidthCm = FMath::Min(G.WidthCm + FMath::Max(M.WidthCm, 100.0f), 900.0f);
				G.Strength = FMath::Max(G.Strength, M.Strength);
				bMerged = true;
				break;
			}
		}
		if (!bMerged)
		{
			FExoSpraySource S;
			S.Pos = M.Location;
			S.Dir = M.Dir.IsNearlyZero() ? FVector2D(1.0, 0.0) : M.Dir.GetSafeNormal();
			S.Strength = M.Strength;
			S.WidthCm = FMath::Max(M.WidthCm, 100.0f);
			S.Kind = 1;
			FallGroup.Add(S);
		}
	}
	for (const FExoSpraySource& G : FallGroup)
	{
		AddSource(G.Pos, G.Dir, FMath::Lerp(0.55f, 1.0f, G.Strength), G.WidthCm, 1);
	}
	// 2) Chute plunge + rapid churn splash markers (dedupe rapid points within 2.2 m).
	for (const FExoSplashMarker& M : Renderer->GetSplashMarkers())
	{
		if (M.Strength < 0.35f)
		{
			continue;
		}
		bool bNear = false;
		for (const FExoSpraySource& S : SpraySources)
		{
			if (S.Kind == M.Kind && FVector2D::DistSquared(FVector2D(S.Pos.X, S.Pos.Y), FVector2D(M.Location.X, M.Location.Y)) < FMath::Square(220.0))
			{
				bNear = true;
				break;
			}
		}
		if (bNear)
		{
			continue;
		}
		AddSource(M.Location, M.Flow, M.Strength, M.RadiusCm * 2.0f, M.Kind == 1 ? 1 : 0);
	}
}

void AExoWaterAtmosphere::UpdateSpray(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	// Cheap early-out before loading spray assets: Low quality / Exo.Water.Spray 0 never touches the spray pool.
	const int32 WantBudget = World ? ResolveSprayBudget() : 0;
	if (WantBudget <= 0)
	{
		ActiveSprayBudget = 0;
		if (!bSprayHidden)
		{
			HideAllSpray();
		}
		for (FExoSprayParticle& P : SprayParticles)
		{
			P.bActive = false;
		}
		return;
	}
	EnsureSprayInitialized();
	if (!SprayISM || !SprayMaterialAsset || SprayParticles.Num() == 0)
	{
		return;
	}
	const int32 Budget = FMath::Min(WantBudget, SprayInstanceCount);
	ActiveSprayBudget = Budget;
	if (Budget <= 0)
	{
		if (!bSprayHidden)
		{
			HideAllSpray();
		}
		return;
	}
	const double Now = FPlatformTime::Seconds();
	FVector Camera = FVector::ZeroVector;
	bool bHaveCam = GetCameraLocation(World, Camera);
	if (!bHaveCam && World->GetFirstPlayerController())
	{
		Camera = World->GetFirstPlayerController()->GetPawn() ? World->GetFirstPlayerController()->GetPawn()->GetActorLocation() : FVector::ZeroVector;
		bHaveCam = true;
	}
	if (Now - LastSpraySourceRefresh > 0.6)
	{
		RefreshSpraySources(World, Camera);
	}

	// Deterministic xorshift RNG (no global state, no allocations).
	auto NextRand = [this]() -> float
	{
		SprayRandState ^= SprayRandState << 13;
		SprayRandState ^= SprayRandState >> 17;
		SprayRandState ^= SprayRandState << 5;
		return static_cast<float>(SprayRandState & 0xFFFFFFu) / 16777216.0f;
	};

	// --- Spawn: total rate = sum of source rates (falls 20/s, churn 5/s) * strength, capped by budget.
	float TotalRate = 0.0f;
	for (const FExoSpraySource& S : SpraySources)
	{
		TotalRate += (S.Kind == 1 ? 20.0f : 5.0f) * S.Strength;
	}
	if (SpraySources.Num() == 0)
	{
		TotalRate = 0.0f;
	}
	TotalRate = FMath::Min(TotalRate, static_cast<float>(Budget) * 1.5f);
	SpraySpawnAccumulator += TotalRate * DeltaSeconds;
	int32 Spawns = FMath::Min(FMath::FloorToInt(SpraySpawnAccumulator), 3);
	if (Spawns > 0)
	{
		SpraySpawnAccumulator -= static_cast<float>(Spawns);
	}
	for (int32 n = 0; n < Spawns && SpraySources.Num() > 0; ++n)
	{
		// Weighted source pick.
		float Pick = NextRand() * TotalRate;
		int32 Idx = 0;
		for (; Idx < SpraySources.Num() - 1; ++Idx)
		{
			Pick -= (SpraySources[Idx].Kind == 1 ? 20.0f : 5.0f) * SpraySources[Idx].Strength;
			if (Pick <= 0.0f)
			{
				break;
			}
		}
		const FExoSpraySource& S = SpraySources[Idx];
		int32 Slot = INDEX_NONE;
		float OldestFrac = -1.0f;
		for (int32 i = 0; i < Budget; ++i)
		{
			const FExoSprayParticle& P = SprayParticles[i];
			if (!P.bActive)
			{
				Slot = i;
				break;
			}
			const float Frac = P.Life > 0.0f ? P.Age / P.Life : 1.0f;
			if (Frac > OldestFrac)
			{
				OldestFrac = Frac;
				Slot = i;
			}
		}
		if (Slot == INDEX_NONE)
		{
			continue;
		}
		FExoSprayParticle& P = SprayParticles[Slot];
		const FVector2D Dir = S.Dir.IsNearlyZero() ? FVector2D(1.0, 0.0) : S.Dir.GetSafeNormal();
		const FVector2D Perp(-Dir.Y, Dir.X);
		const float Lateral = (NextRand() - 0.5f) * FMath::Min(S.WidthCm, 700.0f);
		const float Along = (NextRand() - 0.5f) * 40.0f;
		P.Pos = FVector(S.Pos.X + Dir.X * Along + Perp.X * Lateral, S.Pos.Y + Dir.Y * Along + Perp.Y * Lateral, S.Pos.Z + 6.0 + NextRand() * 14.0);
		if (S.Kind == 1)
		{
			const float OutSpd = 70.0f + NextRand() * 150.0f;
			const float SideSpd = (NextRand() - 0.5f) * 110.0f;
			P.Vel = FVector(Dir.X * OutSpd + Perp.X * SideSpd, Dir.Y * OutSpd + Perp.Y * SideSpd, 150.0f + NextRand() * 230.0f * (0.55f + 0.6f * S.Strength));
			P.Life = 0.65f + NextRand() * 0.65f;
			P.Size = 5.0f + NextRand() * 7.0f;
		}
		else
		{
			P.Vel = FVector(Dir.X * 40.0f + (NextRand() - 0.5f) * 70.0f, Dir.Y * 40.0f + (NextRand() - 0.5f) * 70.0f, 85.0f + NextRand() * 120.0f);
			P.Life = 0.38f + NextRand() * 0.38f;
			P.Size = 3.0f + NextRand() * 4.0f;
		}
		P.Age = 0.0f;
		P.bActive = true;
		P.Seed = NextRand();
		++SpraySpawnedTotal;
	}

	// --- Integrate + write ISM transforms.
	FVector WindVel = FVector::ZeroVector;
	if (UExoWindSubsystem* WindSys = UExoWindSubsystem::Get(World))
	{
		const FExoWindState& WS = WindSys->GetWindState();
		WindVel = FVector(WS.Direction.X, WS.Direction.Y, 0.0) * (WS.SpeedMetersPerSecond * 100.0f * 0.25f);
	}
	int32 ActiveCount = 0;
	const FTransform HiddenXf(FRotator::ZeroRotator, FVector::ZeroVector, FVector(0.0001f));
	for (int32 i = 0; i < SprayInstanceCount; ++i)
	{
		FTransform Xf = HiddenXf;
		if (i < Budget)
		{
			FExoSprayParticle& P = SprayParticles[i];
			if (P.bActive)
			{
				P.Age += DeltaSeconds;
				if (P.Age >= P.Life)
				{
					P.bActive = false;
				}
				else
				{
					P.Vel.Z -= 620.0f * DeltaSeconds;
					P.Vel += (WindVel - P.Vel) * FMath::Min(0.10f * DeltaSeconds, 0.05f);
					P.Pos += P.Vel * DeltaSeconds;
					const float T = P.Age / P.Life;
					const float Taper = FMath::Sin(FMath::Clamp(T, 0.0f, 1.0f) * PI);
					const float Scale = P.Size * (0.35f + 0.65f * Taper);
					const float Stretch = 1.0f + FMath::Min(P.Vel.Size() * 0.0035f, 1.6f);
					Xf = FTransform(P.Vel.Rotation(), P.Pos, FVector(Scale * Stretch, Scale, Scale));
					++ActiveCount;
				}
			}
		}
		SprayISM->UpdateInstanceTransform(i, Xf, true, false, true);
	}
	if (bSprayHidden || ActiveCount > 0)
	{
		SprayISM->SetVisibility(true, true);
	}
	bSprayHidden = false;
	SprayISM->MarkRenderStateDirty();
}

int32 AExoWaterAtmosphere::GetActiveLakeMistCount() const
{
	return ActiveLakeMistCount;
}

// ===========================================================================
// Stage 6.0 WATER-FX: volumetric lake mist (pooled ISM, HDR-bright time-of-day look)
// ===========================================================================
bool AExoWaterAtmosphere::IsLakeMistEnabled() const
{
	if (CVarWaterMist.GetValueOnGameThread() == 0)
	{
		return false;
	}
	if (ResolveRequestedBackend() == 0)
	{
		return false;
	}
	return ExoWaterMist::ResolveEnabled(GetWaterQualityLevel(), CVarWaterLakeMist.GetValueOnGameThread()) != 0;
}

int32 AExoWaterAtmosphere::ResolveLakeMistBudget() const
{
	if (!IsLakeMistEnabled())
	{
		return 0;
	}
	return ExoWaterMist::ResolveBudget(GetWaterQualityLevel(), CVarWaterLakeMistBudget.GetValueOnGameThread());
}

void AExoWaterAtmosphere::EnsureLakeMistInitialized()
{
	if (bLakeMistInitialized || bLakeMistAssetsMissing)
	{
		return;
	}
	bLakeMistInitialized = true;
	if (!LakeMistISM)
	{
		bLakeMistAssetsMissing = true;
		return;
	}
	LakeMistMeshAsset = LoadObject<UStaticMesh>(nullptr, MistMeshPath);
	if (!LakeMistMeshAsset)
	{
		LakeMistMeshAsset = LoadObject<UStaticMesh>(nullptr, FallbackSpherePath);
	}
	LakeMistMaterialAsset = LoadObject<UMaterialInterface>(nullptr, LakeMistMaterialPath);
	if (!LakeMistMeshAsset || !LakeMistMaterialAsset)
	{
		bLakeMistAssetsMissing = true;
		UE_LOG(LogExoRender, Warning, TEXT("ExoWaterAtmosphere: lake mist assets missing (mesh %s, material %s); lake mist disabled (run Scripts/water/run_water_assets.ps1)."),
			MistMeshPath, LakeMistMaterialPath);
		return;
	}
	LakeMistMID = UMaterialInstanceDynamic::Create(LakeMistMaterialAsset, this);
	LakeMistISM->SetStaticMesh(LakeMistMeshAsset);
	UMaterialInterface* UseMat = LakeMistMaterialAsset.Get();
	if (LakeMistMID)
	{
		UseMat = LakeMistMID.Get();
	}
	LakeMistISM->SetMaterial(0, UseMat);
	LakeMistISM->SetNumCustomDataFloats(1);
	if (LakeMistISM->GetInstanceCount() == 0)
	{
		TArray<FTransform> Init;
		Init.Init(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(0.0001f)), MaxLakeMistInstances);
		LakeMistISM->AddInstances(Init, false, true);
	}
	LakeMistInstanceCount = LakeMistISM->GetInstanceCount();
	LakeMistISM->SetVisibility(false, true);
	bLakeMistHidden = true;
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: lake mist pool ready (%d instances, material %s, mesh %s)."),
		LakeMistInstanceCount, *LakeMistMaterialAsset->GetName(), *LakeMistMeshAsset->GetName());
}

void AExoWaterAtmosphere::HideAllLakeMist()
{
	if (LakeMistISM && LakeMistInstanceCount > 0)
	{
		const FTransform Hidden(FRotator::ZeroRotator, FVector::ZeroVector, FVector(0.0001f));
		for (int32 i = 0; i < LakeMistInstanceCount; ++i)
		{
			LakeMistISM->UpdateInstanceTransform(i, Hidden, true, false, true);
			LakeMistISM->SetCustomDataValue(i, 0, 0.0f, false);
		}
		LakeMistISM->MarkRenderStateDirty();
		LakeMistISM->SetVisibility(false, true);
	}
	for (FExoLakeMistSlot& S : LakeMistSlots)
	{
		S.CurrentAlpha = 0.0f;
		S.bActive = false;
	}
	ActiveLakeMistCount = 0;
	bLakeMistHidden = true;
}

void AExoWaterAtmosphere::RefreshLakeMist(UWorld* World, UExoWaterSubsystem* Water, const FVector& Camera)
{
	LakeMistCands.Reset();
	for (FExoLakeMistSlot& S : LakeMistSlots)
	{
		S.bActive = false;
	}
	const int32 Budget = FMath::Min(ResolveLakeMistBudget(), FMath::Min(MaxLakeMistInstances, LakeMistInstanceCount > 0 ? LakeMistInstanceCount : MaxLakeMistInstances));
	ActiveLakeMistBudget = Budget;
	if (!Water || !Water->IsWorldInitialized() || Budget <= 0)
	{
		return;
	}
	LakeMistSeed = Water->GetSeed();
	const float Range = FMath::Clamp(CVarWaterLakeMistRange.GetValueOnGameThread(), 1500.0f, 15000.0f);
	const float Step = FMath::Clamp(Range / 9.0f, 320.0f, 760.0f);
	LakeMistStepCm = Step;
	const int32 N = FMath::Clamp(FMath::CeilToInt(Range / Step), 2, 12);
	const float RangeSq = Range * Range;
	const int32 BaseCX = FMath::FloorToInt(static_cast<float>(Camera.X) / Step);
	const int32 BaseCY = FMath::FloorToInt(static_cast<float>(Camera.Y) / Step);
	for (int32 IY = -N; IY <= N; ++IY)
	{
		for (int32 IX = -N; IX <= N; ++IX)
		{
			if (LakeMistCands.Num() >= 512)
			{
				break;
			}
			const int32 CX = BaseCX + IX;
			const int32 CY = BaseCY + IY;
			const float PX = (static_cast<float>(CX) + 0.5f) * Step;
			const float PY = (static_cast<float>(CY) + 0.5f) * Step;
			const float DX = PX - static_cast<float>(Camera.X);
			const float DY = PY - static_cast<float>(Camera.Y);
			const float D2 = DX * DX + DY * DY;
			if (D2 > RangeSq)
			{
				continue;
			}
			float SurfZ = 0.0f;
			uint8 BodyType = 0;
			float Speed = 0.0f;
			if (!Water->GetColumnSurface(PX, PY, SurfZ, BodyType, Speed) || !FMath::IsFinite(SurfZ))
			{
				continue;
			}
			if (BodyType != static_cast<uint8>(EExoWaterBody::Lake) || Speed > 30.0f)
			{
				continue; // lake mist only over lake water (no rivers / waterfalls / dry land)
			}
			FExoLakeMistCand C;
			C.CellX = CX;
			C.CellY = CY;
			C.X = PX;
			C.Y = PY;
			C.SurfaceZ = SurfZ;
			C.Dist = FMath::Sqrt(D2);
			// Prefer near cells but jitter the priority so the set varies instead of forming a visible grid.
			C.Score = C.Dist + (ExoWaterMist::Hash01(LakeMistSeed ^ static_cast<uint32>(CX), static_cast<uint32>(CY), 0x4C41u) - 0.5f) * Step * 0.85f;
			LakeMistCands.Add(C);
		}
	}
	LakeMistCands.Sort([](const FExoLakeMistCand& A, const FExoLakeMistCand& B) { return A.Score < B.Score; });

	uint64 ClaimedMask = 0;
	int32 Placed = 0;
	const float RangeFadeBand = FMath::Max(Range * 0.32f, 400.0f);
	for (const FExoLakeMistCand& C : LakeMistCands)
	{
		if (Placed >= Budget)
		{
			break;
		}
		// Column depth near the surface (cm): shallow shore rim gets lighter lower mist, deep water fuller mist.
		const FExoWaterQueryResult Q = Water->QueryWaterAt(FVector(C.X, C.Y, C.SurfaceZ - 25.0f));
		const float DepthCm = Q.bInWater ? Q.ColumnDepthCm : 0.0f;
		if (DepthCm < 14.0f)
		{
			continue; // puddle / shoreline rim too shallow for a mist body
		}
		const float Depth01 = FMath::Clamp((DepthCm - 14.0f) / 170.0f, 0.0f, 1.0f);
		const float EdgeT = FMath::Clamp((Range - C.Dist) / RangeFadeBand, 0.0f, 1.0f);
		const float DistFade = EdgeT * EdgeT * (3.0f - 2.0f * EdgeT);

		int32 Slot = INDEX_NONE;
		for (int32 i = 0; i < Budget; ++i)
		{
			if (((ClaimedMask >> i) & 1ull) == 0 && LakeMistSlots[i].bActive && LakeMistSlots[i].CellX == C.CellX && LakeMistSlots[i].CellY == C.CellY)
			{
				Slot = i; // same lake cell as before: keep it (smooth, no re-fade)
				break;
			}
		}
		if (Slot == INDEX_NONE)
		{
			float BestAlpha = 1.0e9f;
			for (int32 i = 0; i < Budget; ++i)
			{
				if (((ClaimedMask >> i) & 1ull) != 0)
				{
					continue;
				}
				if (LakeMistSlots[i].CurrentAlpha < BestAlpha)
				{
					BestAlpha = LakeMistSlots[i].CurrentAlpha;
					Slot = i;
				}
			}
			if (Slot != INDEX_NONE && LakeMistSlots[Slot].bActive)
			{
				// Steal the most faded slot: restart its fade-in at the new cell.
				LakeMistSlots[Slot].CurrentAlpha = FMath::Min(LakeMistSlots[Slot].CurrentAlpha, 0.12f);
			}
		}
		if (Slot == INDEX_NONE)
		{
			break;
		}
		FExoLakeMistSlot& S = LakeMistSlots[Slot];
		ClaimedMask |= (1ull << Slot);
		S.Anchor = FVector(C.X, C.Y, C.SurfaceZ);
		S.CellX = C.CellX;
		S.CellY = C.CellY;
		S.Depth01 = Depth01;
		S.DistFade = DistFade;
		S.bActive = true;
		++Placed;
	}
}

void AExoWaterAtmosphere::UpdateLakeMistLook(UWorld* World, bool bForce)
{
	const FExoLakeMistLook Look = ComputeLakeMistLookForWorld(World);
	const float DensityScale = FMath::Clamp(CVarWaterLakeMistDensity.GetValueOnGameThread(), 0.0f, 3.0f);
	FVector2D Wind2(0.94f, 0.342f);
	if (UExoWindSubsystem* WindSys = World ? UExoWindSubsystem::Get(World) : nullptr)
	{
		const FExoWindState& WS = WindSys->GetWindState();
		const FVector2D D2(WS.Direction.X, WS.Direction.Y);
		if (!D2.IsNearlyZero())
		{
			Wind2 = D2.GetSafeNormal();
		}
	}
	const bool bChanged = bForce
		|| !FMath::IsNearlyEqual(Look.Color.R, LakeMistPushedColor.R, 0.004f) || !FMath::IsNearlyEqual(Look.Color.G, LakeMistPushedColor.G, 0.004f)
		|| !FMath::IsNearlyEqual(Look.Color.B, LakeMistPushedColor.B, 0.004f)
		|| !FMath::IsNearlyEqual(Look.Brightness, LakeMistPushedBrightness, 0.006f)
		|| !FMath::IsNearlyEqual(Look.MinEmissive, LakeMistPushedMinEmissive, 0.004f)
		|| !FMath::IsNearlyEqual(Look.MaxOpacity, LakeMistPushedMaxOpacity, 0.004f)
		|| !FMath::IsNearlyEqual(DensityScale, LakeMistPushedDensity, 0.004f)
		|| FVector2D::DistSquared(Wind2, LakeMistPushedWind) > 0.0004f;
	if (!bChanged)
	{
		return;
	}
	LakeMistPushedColor = Look.Color;
	LakeMistPushedBrightness = Look.Brightness;
	LakeMistPushedMinEmissive = Look.MinEmissive;
	LakeMistPushedMaxOpacity = Look.MaxOpacity;
	LakeMistPushedDensity = DensityScale;
	LakeMistPushedWind = Wind2;
	if (LakeMistMID)
	{
		LakeMistMID->SetVectorParameterValue(FName(TEXT("MistColor")), Look.Color);
		LakeMistMID->SetScalarParameterValue(FName(TEXT("Brightness")), Look.Brightness);
		LakeMistMID->SetScalarParameterValue(FName(TEXT("MinEmissive")), Look.MinEmissive);
		LakeMistMID->SetScalarParameterValue(FName(TEXT("MaxOpacity")), Look.MaxOpacity);
		LakeMistMID->SetScalarParameterValue(FName(TEXT("Alpha")), DensityScale);
		LakeMistMID->SetVectorParameterValue(FName(TEXT("WindDir")), FLinearColor(Wind2.X, Wind2.Y, 0.0f, 1.0f));
	}
	// Waterfall mist plumes share the same HDR-bright time-of-day look (slightly denser cap than lake wisps).
	for (FExoWaterMistSlot& S : Slots)
	{
		if (S.Actor)
		{
			if (AExoWaterMistPuff* Puff = Cast<AExoWaterMistPuff>(S.Actor))
			{
				Puff->SetMistLook(Look.Color, Look.Brightness * 0.92f, Look.MinEmissive, FMath::Min(Look.MaxOpacity * 1.15f, 0.38f));
			}
		}
	}
}

void AExoWaterAtmosphere::UpdateLakeMist(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	const int32 WantBudget = World ? ResolveLakeMistBudget() : 0;
	if (WantBudget <= 0)
	{
		ActiveLakeMistBudget = 0;
		if (!bLakeMistHidden)
		{
			HideAllLakeMist();
		}
		for (FExoLakeMistSlot& S : LakeMistSlots)
		{
			S.bActive = false;
			S.CurrentAlpha = 0.0f;
		}
		return;
	}
	EnsureLakeMistInitialized();
	if (bLakeMistAssetsMissing || !LakeMistISM || LakeMistInstanceCount <= 0)
	{
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	FVector Camera = FVector::ZeroVector;
	bool bHaveCam = GetCameraLocation(World, Camera);
	if (!bHaveCam && World)
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (PC->GetPawn())
			{
				Camera = PC->GetPawn()->GetActorLocation();
				bHaveCam = true;
			}
		}
	}
	if (!bHaveCam && Water)
	{
		Camera = Water->GetFocusCm();
		bHaveCam = true;
	}
	const int32 Budget = FMath::Min(WantBudget, FMath::Min(MaxLakeMistInstances, LakeMistInstanceCount));
	ActiveLakeMistBudget = Budget;

	// Scan lake columns at ~2.8 Hz; time-of-day colour / wind at ~3.3 Hz; transforms every tick (<= 64 instances).
	LakeMistScanAccumulator += DeltaSeconds;
	LakeMistLookAccumulator += DeltaSeconds;
	if (LakeMistScanAccumulator >= 0.35f)
	{
		LakeMistScanAccumulator = 0.0f;
		RefreshLakeMist(World, Water, Camera);
	}
	if (LakeMistLookAccumulator >= 0.30f)
	{
		LakeMistLookAccumulator = 0.0f;
		UpdateLakeMistLook(World, false);
	}
	LakeMistTime += FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);

	int32 ActiveCount = 0;
	const FTransform HiddenXf(FRotator::ZeroRotator, FVector::ZeroVector, FVector(0.0001f));
	for (int32 i = 0; i < LakeMistInstanceCount; ++i)
	{
		FTransform Xf = HiddenXf;
		float InstAlpha = 0.0f;
		if (i < Budget && i < MaxLakeMistInstances)
		{
			FExoLakeMistSlot& S = LakeMistSlots[i];
			const float Target = (S.bActive && i < Budget) ? 1.0f : 0.0f;
			S.CurrentAlpha = FMath::FInterpConstantTo(S.CurrentAlpha, Target, FMath::Clamp(DeltaSeconds, 0.0f, 0.1f), 1.0f / 1.4f);
			if (S.CurrentAlpha > 0.015f)
			{
				const float TimeF = static_cast<float>(LakeMistTime);
				const FExoLakeMistPlacement P = ExoWaterMist::ComputePlacement(LakeMistSeed, S.CellX, S.CellY, LakeMistStepCm, 0.0f, S.Depth01, S.DistFade, TimeF);
				// Slow breathing / pulsing + smooth fade-in/out; visibility fade with distance is baked into P.Alpha.
				const float Pulse = 0.84f + 0.16f * FMath::Sin(TimeF * 0.55f + P.Phase * 1.3f);
				InstAlpha = FMath::Clamp(P.Alpha * S.CurrentAlpha * Pulse, 0.0f, 1.5f);
				if (InstAlpha > 0.02f)
				{
					const FVector Pos(S.Anchor.X + P.OffsetCm.X, S.Anchor.Y + P.OffsetCm.Y, S.Anchor.Z + P.OffsetCm.Z);
					const FVector Scale(P.RadiiCm.X / 50.0f, P.RadiiCm.Y / 50.0f, P.RadiiCm.Z / 50.0f);
					Xf = FTransform(FRotator(0.0f, P.YawDeg, 0.0f), Pos, Scale);
					++ActiveCount;
				}
			}
		}
		LakeMistISM->UpdateInstanceTransform(i, Xf, true, false, true);
		LakeMistISM->SetCustomDataValue(i, 0, InstAlpha, false);
	}
	ActiveLakeMistCount = ActiveCount;
	LakeMistISM->MarkRenderStateDirty();
	if (ActiveCount > 0 || !bLakeMistHidden)
	{
		LakeMistISM->SetVisibility(ActiveCount > 0, true);
	}
	bLakeMistHidden = ActiveCount <= 0;
}

bool AExoWaterAtmosphere::GetCameraLocation(UWorld* World, FVector& OutLocation)
{
	if (APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr)
	{
		if (PC->PlayerCameraManager)
		{
			OutLocation = PC->PlayerCameraManager->GetCameraLocation();
			return true;
		}
	}
	return false;
}

UClass* AExoWaterAtmosphere::GetFogAreaClass()
{
	if (bFogClassResolved)
	{
		return FogAreaClass;
	}
	bFogClassResolved = true;
	UClass* Loaded = LoadClass<AActor>(nullptr, FogAreaClassPath);
	if (!Loaded)
	{
		Loaded = StaticLoadClass(AActor::StaticClass(), nullptr, FogAreaClassPath);
	}
	FogAreaClass = Loaded;
	if (Loaded)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: loaded FogArea Blueprint class %s (super %s, native %d)."),
			*Loaded->GetPathName(), Loaded->GetSuperClass() ? *Loaded->GetSuperClass()->GetName() : TEXT("?"), Loaded->IsNative() ? 1 : 0);
	}
	else
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: could not load %s - pack mist unavailable (legacy mode 2 only)."), FogAreaClassPath);
	}
	return FogAreaClass;
}

void AExoWaterAtmosphere::ZeroBreakdownCounters()
{
	LastLakeTargets = 0;
	LastRiverTargets = 0;
	LastWaterfallTargets = 0;
	LastRiverSegments = 0;
	LastRiverSource = 0;
}

void AExoWaterAtmosphere::CollectTargets(UWorld* World, UExoWaterSubsystem* Water, bool bForPack, TArray<FExoWaterMistTarget>& OutTargets)
{
	OutTargets.Reset();
	ZeroBreakdownCounters();
	if (!World || !Water || !Water->IsWorldInitialized())
	{
		return;
	}
	FVector Camera = FVector::ZeroVector;
	if (!GetCameraLocation(World, Camera))
	{
		Camera = Water->GetFocusCm();
	}
	const float Radius = FMath::Clamp(FMath::Min(MistSearchRadiusCm, CVarWaterMistRadius.GetValueOnGameThread()), 1000.0f, 40000.0f);
	const double RadiusSq = static_cast<double>(Radius) * Radius;
	const int32 Budget = ResolveMistBudget();

	// Stage 5.3: lake mist only over lakes by default; Stage 5.9: waterfall plumes are enabled by quality AUTO
	// on Medium+ (Exo.Water.Falls) and scaled by drop strength / width; rivers stay opt-in (Exo.Water.MistRivers).
	const bool bRiversEnabled = CVarWaterMistRivers.GetValueOnGameThread() != 0;
	const bool bFallsEnabled = ResolveFallsEnabled();

	// --- 1. Stage 5.9 waterfall plumes from the renderer's drop-face markers.
	// Markers along one fall are merged (within 4.5 m) into ONE plume: summed width, max drop/strength, mean drift
	// direction -> plume size / height / downstream lean follow the fall's drop strength and width.
	int32 WispCount = 0;
	const int32 WantWisps = bFallsEnabled ? FMath::Clamp(FMath::Min(ResolveFallsWispCap(), Budget), 0, Budget) : 0;
	if (WantWisps > 0)
	{
		if (const AExoWaterWorldActor* Renderer = AExoWaterWorldActor::FindForWorld(World))
		{
			struct FWispCand
			{
				const FExoWaterfallMarker* Marker;
				double DistSq;
			};
			TArray<FWispCand> Cands;
			for (const FExoWaterfallMarker& M : Renderer->GetWaterfallMarkers())
			{
				if (M.Strength < 0.30f)
				{
					continue;
				}
				const double DX = M.Location.X - Camera.X;
				const double DY = M.Location.Y - Camera.Y;
				const double D2 = DX * DX + DY * DY;
				if (D2 <= RadiusSq)
				{
					Cands.Add({ &M, D2 });
				}
			}
			Cands.Sort([](const FWispCand& A, const FWispCand& B) { return A.Marker->Strength > B.Marker->Strength; });
			TArray<FVector2D> PickedXY;
			for (int32 i = 0; i < Cands.Num() && WispCount < WantWisps; ++i)
			{
				const FExoWaterfallMarker& Seed = *Cands[i].Marker;
				const FVector2D XY(Seed.Location.X, Seed.Location.Y);
				bool bTooClose = false;
				for (const FVector2D& Other : PickedXY)
				{
					if (FVector2D::DistSquared(XY, Other) < FMath::Square(450.0))
					{
						bTooClose = true;
						break;
					}
				}
				if (bTooClose)
				{
					continue;
				}
				PickedXY.Add(XY);
				// Merge every marker of this fall (4.5 m cluster) to measure its width / drop / drift direction.
				double SumX = 0.0, SumY = 0.0, SumZ = 0.0, SumW = 0.0;
				FVector2D DirSum(0.0, 0.0);
				float TotalWidth = 0.0f;
				float MaxDrop = 0.0f;
				float MaxStrength = 0.0f;
				for (const FWispCand& C : Cands)
				{
					const FExoWaterfallMarker& M = *C.Marker;
					if (FVector2D::DistSquared(XY, FVector2D(M.Location.X, M.Location.Y)) > FMath::Square(450.0))
					{
						continue;
					}
					const float W = FMath::Max(M.WidthCm, 100.0f);
					TotalWidth += W;
					SumX += M.Location.X * W;
					SumY += M.Location.Y * W;
					SumZ += M.Location.Z * W;
					SumW += W;
					DirSum += M.Dir * W;
					MaxDrop = FMath::Max(MaxDrop, M.DropCm);
					MaxStrength = FMath::Max(MaxStrength, M.Strength);
				}
				const double BaseX = SumW > 0.0 ? SumX / SumW : Seed.Location.X;
				const double BaseY = SumW > 0.0 ? SumY / SumW : Seed.Location.Y;
				const double BaseZ = SumW > 0.0 ? SumZ / SumW : Seed.Location.Z;
				const FVector2D DirN = DirSum.SizeSquared() > 1.0 ? DirSum.GetSafeNormal() : FVector2D(1.0, 0.0);
				const float WidthCm = FMath::Clamp(TotalWidth * 0.80f, 180.0f, 1100.0f);
				const float DropCm = FMath::Max(MaxDrop, 150.0f);
				const float Str = FMath::Clamp(MaxStrength, 0.25f, 1.0f);
				// Plume radii: wider along the merged fall, lower across; height grows with drop + strength.
				const float AlongR = FMath::Clamp(WidthCm * 0.85f + 150.0f, 280.0f, 950.0f);
				const float AcrossR = FMath::Clamp(WidthCm * 0.50f + 140.0f, 220.0f, 560.0f);
				const float VertR = FMath::Clamp(DropCm * 0.62f + 70.0f, 220.0f, 560.0f) * (0.85f + 0.25f * Str);
				FExoWaterMistTarget T;
				T.Location = FVector(BaseX + DirN.X * (70.0 + DropCm * 0.14), BaseY + DirN.Y * (70.0 + DropCm * 0.14), BaseZ + VertR * 0.50f);
				T.Scale3D = FVector(AlongR, AcrossR, VertR);
				T.Scale = FMath::Clamp(FMath::Max(AlongR, AcrossR) / FMath::Max(MistMeshBaseRadiusCm, 1.0f), MistScaleMin, MistScaleMax);
				T.YawDeg = FMath::RadiansToDegrees(FMath::Atan2(DirN.Y, DirN.X));
				T.Strength = FMath::Lerp(0.62f, 1.0f, Str) * FMath::Lerp(0.75f, 1.0f, FMath::Clamp(WidthCm / 500.0f, 0.0f, 1.0f));
				T.bLake = false;
				T.Kind = 2;
				T.Id = HashTargetId(FMath::RoundToInt(BaseX / 50.0), FMath::RoundToInt(BaseY / 50.0), 0x5F3A);
				OutTargets.Add(T);
				++WispCount;
			}
		}
	}
	LastWaterfallTargets = WispCount;

	// --- 2. Baseline lakes near the camera - LEGACY PACK ONLY (MistMode 2).
	// Stage 6.0 WATER-FX: the own backend no longer spawns one giant flat ellipsoid per lake (it covered the whole lake
	// as a flat dark film). Lakes are covered by the pooled volumetric puff ISM (UpdateLakeMist: 20/36/56 small soft
	// HDR-bright puffs over lake water). Only the legacy BP_FogArea pack still consumes lake targets here.
	int32 LakeCount = 0;
	if (bForPack)
	{
	TArray<ExoHydrology::FDebugLake> Lakes;
	const FBox2D Box(FVector2D(Camera.X - Radius, Camera.Y - Radius), FVector2D(Camera.X + Radius, Camera.Y + Radius));
	Water->CollectLakesInBox(Box, Lakes);
	if (Lakes.Num() == 0)
	{
		ExoHydrology::CollectLakesInBox(Water->GetSeed(), Box, Lakes);
	}
	struct FLakeCand
	{
		const ExoHydrology::FDebugLake* Lake;
		double DistSq;
	};
	TArray<FLakeCand> LakeCands;
	for (const ExoHydrology::FDebugLake& L : Lakes)
	{
		if (L.RadiusCm < LakeMinRadiusCm || !FMath::IsFinite(L.SurfaceZcm))
		{
			continue;
		}
		const double DX = L.CenterCm.X - Camera.X;
		const double DY = L.CenterCm.Y - Camera.Y;
		const double D2 = DX * DX + DY * DY;
		if (D2 <= RadiusSq)
		{
			LakeCands.Add({ &L, D2 });
		}
	}
	LakeCands.Sort([](const FLakeCand& A, const FLakeCand& B) { return A.DistSq < B.DistSq; });

	const float CoverageOverride = CVarWaterMistCoverage.GetValueOnGameThread();
	const float Coverage = CoverageOverride > 0.0f ? CoverageOverride : LakeMistCoverage;
	const int32 MaxLakes = FMath::Clamp(MaxLakePuffs, 0, FMath::Max(Budget - WispCount, 0));
	for (int32 i = 0; i < LakeCands.Num() && LakeCount < MaxLakes && OutTargets.Num() < Budget; ++i)
	{
		const ExoHydrology::FDebugLake& L = *LakeCands[i].Lake;
		const float Dist = FMath::Sqrt(static_cast<float>(LakeCands[i].DistSq));
		const float EdgeRaw = FMath::Clamp((Radius - Dist) / FMath::Max(Radius * 0.08f, 1.0f), 0.0f, 1.0f);
		const float Edge = EdgeRaw * EdgeRaw * (3.0f - 2.0f * EdgeRaw);
		if (Edge <= 0.02f)
		{
			continue;
		}
		const float HorizR = FMath::Max(L.RadiusCm * Coverage, 100.0f);
		const float VertR = FMath::Clamp(L.RadiusCm * LakeMistHeightFraction, LakeMistMinHeightCm, LakeMistMaxHeightCm);
		FExoWaterMistTarget T;
		if (bForPack)
		{
			T.Location = FVector(L.CenterCm.X, L.CenterCm.Y, static_cast<double>(L.SurfaceZcm) + LakeHeightAboveSurfaceCm);
			const float PackScale = FMath::Clamp(HorizR / FMath::Max(MistMeshBaseRadiusCm, 1.0f), MistScaleMin, MistScaleMax);
			T.Scale = PackScale;
			T.Scale3D = FVector(PackScale * MistMeshBaseRadiusCm, PackScale * MistMeshBaseRadiusCm, PackScale * MistMeshBaseRadiusCm);
		}
		else
		{
			// Low soft veil hugging the water: bottom submerged, top only a few metres above the surface.
			T.Location = FVector(L.CenterCm.X, L.CenterCm.Y, static_cast<double>(L.SurfaceZcm) + VertR * LakeCenterHeightFactor);
			T.Scale3D = FVector(HorizR, HorizR, VertR);
			T.Scale = FMath::Clamp(HorizR / FMath::Max(MistMeshBaseRadiusCm, 1.0f), MistScaleMin, MistScaleMax);
		}
		T.YawDeg = 0.0f;
		T.Strength = FMath::Clamp(L.RadiusCm / 3500.0f, 0.45f, 0.85f) * Edge;
		T.bLake = true;
		T.Kind = 0;
		T.Id = HashTargetId(FMath::RoundToInt(L.CenterCm.X / 100.0), FMath::RoundToInt(L.CenterCm.Y / 100.0), 0x1A4E);
		OutTargets.Add(T);
		++LakeCount;
	}
	}
	LastLakeTargets = LakeCount;

	// --- 3. Rivers / streams: opt-in only (Exo.Water.MistRivers, default 0 = off since Stage 5.3).
	const int32 RiverBudget = FMath::Max(Budget - OutTargets.Num(), 0);
	if (bRiversEnabled && RiverBudget > 0)
	{
		CollectRiverTargets(World, Water, Camera, Radius, RiverBudget, OutTargets);
	}
}

void AExoWaterAtmosphere::CollectRiverTargets(UWorld* World, UExoWaterSubsystem* Water, const FVector& Camera, float MaxRadius, int32 MaxCount,
	TArray<FExoWaterMistTarget>& OutTargets)
{
	LastRiverTargets = 0;
	LastRiverSegments = 0;
	LastRiverSource = 0;
	if (MaxCount <= 0 || !Water)
	{
		return;
	}
	const uint32 Seed = Water->GetSeed();
	const float Range = FMath::Clamp(FMath::Min(RiverMistRangeCm, MaxRadius), 500.0f, MaxRadius);
	const float Spacing = FMath::Max(RiverMistSpacingCm, 300.0f);
	const FVector2D CamXY(Camera.X, Camera.Y);
	const FBox2D RiverBox(FVector2D(CamXY.X - Range, CamXY.Y - Range), FVector2D(CamXY.X + Range, CamXY.Y + Range));

	TArray<ExoHydrology::FExoRiverMistSegment> Segments;
	ExoHydrology::CollectRiversInBox(Seed, RiverBox, Segments);
	int32 Source = Segments.Num() > 0 ? 1 : 0;
	if (Segments.Num() == 0)
	{
		// Weak fallback (e.g. hydrology provides no segments around this camera yet): local SampleColumn grid.
		ScanFallbackRiverSegments(World, Water, Camera, Range, Segments);
		Source = Segments.Num() > 0 ? 2 : 0;
	}
	LastRiverSegments = Segments.Num();
	LastRiverSource = Source;
	if (Segments.Num() == 0)
	{
		return;
	}

	struct FRiverBucketAccum
	{
		FVector2D PosSum = FVector2D::ZeroVector;
		FVector2D DirSum = FVector2D::ZeroVector;
		double ZSum = 0.0;
		double WidthSum = 0.0;
		float PowerMax = 0.0f;
		int32 Count = 0;
		uint16 RegionId = 0;
		int32 BucketX = 0;
		int32 BucketY = 0;
	};
	TMap<uint64, FRiverBucketAccum> Buckets;
	Buckets.Reserve(64);
	const double KeepSq = FMath::Square(static_cast<double>(Range) + Spacing * 0.5);
	for (const ExoHydrology::FExoRiverMistSegment& Seg : Segments)
	{
		if (!FMath::IsFinite(Seg.SurfaceZcm) || Seg.WidthCm <= 1.0f || !FMath::IsFinite(Seg.StartCm.X) || !FMath::IsFinite(Seg.EndCm.X))
		{
			continue;
		}
		const FVector2D A = Seg.StartCm;
		const FVector2D B = Seg.EndCm;
		const FVector2D Delta = B - A;
		const float Len = static_cast<float>(Delta.Size());
		if (Len < 1.0f)
		{
			continue;
		}
		const FVector2D Dir = Delta / Len;
		// Quick reject far segments by AABB distance to camera.
		const double MinX = FMath::Min(A.X, B.X), MaxX = FMath::Max(A.X, B.X);
		const double MinY = FMath::Min(A.Y, B.Y), MaxY = FMath::Max(A.Y, B.Y);
		const double ClampedX = FMath::Clamp(static_cast<double>(CamXY.X), MinX, MaxX);
		const double ClampedY = FMath::Clamp(static_cast<double>(CamXY.Y), MinY, MaxY);
		if (FMath::Square(ClampedX - CamXY.X) + FMath::Square(ClampedY - CamXY.Y) > FMath::Square(static_cast<double>(Range) + Len))
		{
			continue;
		}
		const int32 Steps = FMath::Clamp(FMath::CeilToInt(Len / FMath::Max(Spacing * 0.25f, 100.0f)), 1, 64);
		for (int32 s = 0; s <= Steps; ++s)
		{
			const float T = static_cast<float>(s) / static_cast<float>(Steps);
			const FVector2D P = A + Delta * T;
			const double D2 = FVector2D::DistSquared(P, CamXY);
			if (D2 > KeepSq)
			{
				continue;
			}
			const int32 BX = FMath::FloorToInt(static_cast<float>(P.X) / Spacing);
			const int32 BY = FMath::FloorToInt(static_cast<float>(P.Y) / Spacing);
			const uint64 Key = (static_cast<uint64>(Seg.RegionId) << 44) ^ (static_cast<uint64>(static_cast<uint32>(BX) & 0x3FFFFFu) << 22) ^ static_cast<uint64>(static_cast<uint32>(BY) & 0x3FFFFFu);
			FRiverBucketAccum& Acc = Buckets.FindOrAdd(Key);
			if (Acc.Count == 0)
			{
				Acc.RegionId = Seg.RegionId;
				Acc.BucketX = BX;
				Acc.BucketY = BY;
			}
			Acc.PosSum += P;
			Acc.DirSum += Dir;
			Acc.ZSum += Seg.SurfaceZcm;
			Acc.WidthSum += Seg.WidthCm;
			Acc.PowerMax = FMath::Max(Acc.PowerMax, Seg.Power);
			++Acc.Count;
		}
	}

	struct FRiverCand
	{
		FExoWaterMistTarget Target;
		double DistSq;
	};
	TArray<FRiverCand> Cands;
	Cands.Reserve(Buckets.Num());
	const float EdgeWidth = FMath::Max(Range * RiverMistEdgeFadeFraction, 1.0f);
	for (const TPair<uint64, FRiverBucketAccum>& Pair : Buckets)
	{
		const FRiverBucketAccum& Acc = Pair.Value;
		if (Acc.Count <= 0)
		{
			continue;
		}
		const FVector2D C = Acc.PosSum / static_cast<double>(Acc.Count);
		const double D2 = FVector2D::DistSquared(C, CamXY);
		const float Dist = FMath::Sqrt(static_cast<float>(D2));
		if (Dist > Range)
		{
			continue;
		}
		const float EdgeRaw = FMath::Clamp((Range - Dist) / EdgeWidth, 0.0f, 1.0f);
		const float Edge = EdgeRaw * EdgeRaw * (3.0f - 2.0f * EdgeRaw);
		if (Edge <= 0.02f)
		{
			continue;
		}
		const float WidthCm = static_cast<float>(Acc.WidthSum / static_cast<double>(Acc.Count));
		FVector2D Dir2 = Acc.DirSum.GetSafeNormal();
		if (Dir2.IsNearlyZero())
		{
			Dir2 = FVector2D(1.0f, 0.0f);
		}
		const float Along = Spacing * RiverMistAlongFactor;
		const float Across = FMath::Clamp(WidthCm * RiverMistAcrossWidthFactor + RiverMistAcrossBaseCm, RiverMistMinAcrossCm, RiverMistMaxAcrossCm);
		const float Vert = FMath::Clamp(WidthCm * RiverMistHeightWidthFactor + RiverMistHeightBaseCm, RiverMistMinHeightCm, RiverMistMaxHeightCm);
		const double SurfaceZ = Acc.ZSum / static_cast<double>(Acc.Count);
		FExoWaterMistTarget T;
		T.Location = FVector(C.X, C.Y, SurfaceZ + Vert * MistCenterHeightFactor);
		T.Scale3D = FVector(Along, Across, Vert);
		T.Scale = FMath::Clamp(FMath::Max(Along, Across) / FMath::Max(MistMeshBaseRadiusCm, 1.0f), MistScaleMin, MistScaleMax);
		T.YawDeg = FMath::RadiansToDegrees(FMath::Atan2(Dir2.Y, Dir2.X));
		const float WidthStrength = FMath::Clamp(0.80f + 0.20f * FMath::Clamp(WidthCm / 1500.0f, 0.0f, 1.0f), 0.72f, 1.0f);
		T.Strength = WidthStrength * Edge;
		T.bLake = false;
		T.Kind = 1;
		T.RegionId = Acc.RegionId;
		T.Id = MakeRiverTargetId(Acc.RegionId, Acc.BucketX, Acc.BucketY);
		Cands.Add({ T, D2 });
	}
	Cands.Sort([](const FRiverCand& A, const FRiverCand& B)
	{
		if (FMath::Abs(A.DistSq - B.DistSq) > 1.0)
		{
			return A.DistSq < B.DistSq;
		}
		return A.Target.Id < B.Target.Id;
	});
	const int32 Take = FMath::Min(MaxCount, Cands.Num());
	for (int32 i = 0; i < Take; ++i)
	{
		OutTargets.Add(Cands[i].Target);
	}
	LastRiverTargets = Take;
}

void AExoWaterAtmosphere::ScanFallbackRiverSegments(UWorld* World, UExoWaterSubsystem* Water, const FVector& Camera, float Range,
	TArray<ExoHydrology::FExoRiverMistSegment>& OutSegments)
{
	OutSegments.Reset();
	if (!Water)
	{
		return;
	}
	const uint32 Seed = Water->GetSeed();
	const double Now = FPlatformTime::Seconds();
	const FVector2D CamXY(Camera.X, Camera.Y);
	const double MoveSq = FVector2D::DistSquared(CamXY, FVector2D(LastFallbackCamera.X, LastFallbackCamera.Y));
	const bool bCacheValid = Seed == LastFallbackSeed && MoveSq < FMath::Square(600.0) && (Now - LastFallbackScanTime) < 2.5;
	if (bCacheValid)
	{
		OutSegments = FallbackSegments;
		return;
	}

	const int32 N = FMath::Clamp(RiverFallbackGridHalfCount, 2, 14);
	const float Step = FMath::Clamp(RiverFallbackGridStepCm, 300.0f, 1500.0f);
	const float RangeSq = FMath::Square(Range);
	TArray<ExoHydrology::FExoRiverMistSegment> Result;
	for (int32 IZ = -N; IZ <= N; ++IZ)
	{
		for (int32 IX = -N; IX <= N; ++IX)
		{
			const float X = static_cast<float>(Camera.X) + IX * Step;
			const float Y = static_cast<float>(Camera.Y) + IZ * Step;
			if (FMath::Square(X - Camera.X) + FMath::Square(Y - Camera.Y) > RangeSq)
			{
				continue;
			}
			const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, X, Y);
			if (!IsRiverSample(S))
			{
				continue;
			}
			FVector2D Dir = S.FlowDir.GetSafeNormal();
			if (Dir.IsNearlyZero())
			{
				Dir = FVector2D(1.0f, 0.0f);
			}
			const FVector2D Perp(-Dir.Y, Dir.X);
			// Estimate channel width by marching perpendicular to the flow in 2 m steps.
			float HalfWidth = Step * 0.25f;
			for (float Off = 200.0f; Off <= 1000.0f; Off += 200.0f)
			{
				const bool bA = IsRiverSample(ExoHydrology::SampleColumn(Seed, X + Perp.X * Off, Y + Perp.Y * Off));
				const bool bB = IsRiverSample(ExoHydrology::SampleColumn(Seed, X - Perp.X * Off, Y - Perp.Y * Off));
				if (bA || bB)
				{
					HalfWidth = Off + 100.0f;
				}
				else
				{
					break;
				}
			}
			ExoHydrology::FExoRiverMistSegment Seg;
			Seg.StartCm = FVector2D(X, Y) - Dir * (Step * 0.5f);
			Seg.EndCm = FVector2D(X, Y) + Dir * (Step * 0.5f);
			Seg.WidthCm = FMath::Clamp(HalfWidth * 2.0f, 150.0f, 2500.0f);
			Seg.SurfaceZcm = S.SurfaceZcm;
			Seg.RegionId = S.RegionId;
			Seg.Power = 0.5f + 0.5f * FMath::Clamp(S.DepthCm / 300.0f, 0.0f, 1.0f);
			Result.Add(Seg);
		}
	}
	FallbackSegments = MoveTemp(Result);
	LastFallbackCamera = Camera;
	LastFallbackScanTime = Now;
	LastFallbackSeed = Seed;
	OutSegments = FallbackSegments;
}

AActor* AExoWaterAtmosphere::SpawnFogActor(const FVector& Location, float Scale, float Strength)
{
	UWorld* World = GetWorld();
	UClass* Cls = GetFogAreaClass();
	if (!World || !Cls)
	{
		return nullptr;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	Params.Owner = this;
	AActor* Actor = World->SpawnActor<AActor>(Cls, Location, FRotator::ZeroRotator, Params);
	if (!Actor)
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: SpawnActor(%s) failed at (%.0f, %.0f, %.0f)."), FogAreaClassPath, Location.X, Location.Y, Location.Z);
		return nullptr;
	}
	++SpawnedTotal;
	Actor->SetCanBeDamaged(false);
	Actor->SetActorEnableCollision(false);
	// BP_FogArea's Mesh is Static by default; the mist pool moves/scales actors every tick, so switch every scene
	// component to Movable first (removes the "Mesh has to be 'Movable' if you'd like to move" warning).
	for (UActorComponent* Comp : Actor->GetComponents())
	{
		if (USceneComponent* Scene = Cast<USceneComponent>(Comp))
		{
			if (Scene->Mobility != EComponentMobility::Movable)
			{
				Scene->SetMobility(EComponentMobility::Movable);
			}
		}
	}
	Actor->SetActorHiddenInGame(true);
	Actor->SetActorScale3D(FVector(0.02f));
	Actor->SetActorLocation(Location, false, nullptr, ETeleportType::TeleportPhysics);
	LogFogActorDiagnostics(Actor);
	ApplyFogGeneralData(Actor, Strength);
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: spawned legacy BP_FogArea #%d '%s' at (%.0f, %.0f, %.0f) scale %.2f strength %.2f."),
		SpawnedTotal, *Actor->GetName(), Location.X, Location.Y, Location.Z, Scale, Strength);
	return Actor;
}

AExoWaterMistPuff* AExoWaterAtmosphere::SpawnMistPuffActor()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	if (!MistMaterialAsset)
	{
		MistMaterialAsset = LoadObject<UMaterialInterface>(nullptr, MistMaterialPath);
	}
	if (!MistMeshAsset)
	{
		MistMeshAsset = LoadObject<UStaticMesh>(nullptr, MistMeshPath);
		if (!MistMeshAsset)
		{
			MistMeshAsset = LoadObject<UStaticMesh>(nullptr, FallbackSpherePath);
		}
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	Params.Owner = this;
	AExoWaterMistPuff* Puff = World->SpawnActor<AExoWaterMistPuff>(AExoWaterMistPuff::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!Puff)
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: SpawnActor(AExoWaterMistPuff) failed."));
		return nullptr;
	}
	++SpawnedTotal;
	const float EmissiveMul = CVarWaterMistEmissive.GetValueOnGameThread();
	const float Brightness = MistBrightness * (EmissiveMul >= 0.0f ? EmissiveMul : 1.0f);
	Puff->InitializeMistPuff(MistColor, Brightness, MistMaxOpacity);
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: spawned AExoWaterMistPuff #%d '%s' (mesh %s, material %s)."),
		SpawnedTotal, *Puff->GetName(), MistMeshAsset ? *MistMeshAsset->GetName() : TEXT("<none>"), MistMaterialAsset ? *MistMaterialAsset->GetName() : TEXT("<none>"));
	return Puff;
}

void AExoWaterAtmosphere::DestroySlotActor(FExoWaterMistSlot& S)
{
	if (S.Actor)
	{
		S.Actor->Destroy();
		S.Actor = nullptr;
	}
	S.CurrentAlpha = 0.0f;
	S.bHasTarget = false;
}

void AExoWaterAtmosphere::DestroyAllSlots()
{
	for (FExoWaterMistSlot& S : Slots)
	{
		DestroySlotActor(S);
	}
}

void AExoWaterAtmosphere::LogFogActorDiagnostics(AActor* Actor)
{
	if (bLoggedSpawnDiagnostics || !Actor)
	{
		return;
	}
	bLoggedSpawnDiagnostics = true;
	UClass* Cls = Actor->GetClass();
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: BP_FogArea diagnostics: actor '%s' class %s, %d component(s)."), *Actor->GetName(), *Cls->GetPathName(), Actor->GetComponents().Num());
	for (UActorComponent* Comp : Actor->GetComponents())
	{
		if (!Comp)
		{
			continue;
		}
		FString MatInfo;
		if (UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp))
		{
			const int32 NumMats = Prim->GetNumMaterials();
			for (int32 m = 0; m < NumMats; ++m)
			{
				UMaterialInterface* Mat = Prim->GetMaterial(m);
				MatInfo += FString::Printf(TEXT(" mat%d=%s"), m, Mat ? *Mat->GetPathName() : TEXT("<none>"));
			}
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   component '%s' (%s)%s"), *Comp->GetName(), *Comp->GetClass()->GetName(), *MatInfo);
	}
	FString DataFuncs;
	for (TFieldIterator<UFunction> It(Cls); It; ++It)
	{
		const FString Name = It->GetName();
		if (Name.Contains(TEXT("Data")) || Name.Contains(TEXT("Shape")) || Name.Contains(TEXT("Noise")))
		{
			DataFuncs += Name + TEXT(" ");
		}
	}
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   BP data functions: %s"), DataFuncs.IsEmpty() ? TEXT("<none>") : *DataFuncs);
}

void AExoWaterAtmosphere::LogOwnActorDiagnostics(AExoWaterMistPuff* Puff)
{
	if (bLoggedOwnDiagnostics || !Puff)
	{
		return;
	}
	bLoggedOwnDiagnostics = true;
	FVector ActorOrigin = FVector::ZeroVector;
	FVector ActorExtent = FVector::ZeroVector;
	Puff->GetActorBounds(false, ActorOrigin, ActorExtent);
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: own-mist diagnostics: actor '%s' hidden=%d loc=(%.0f, %.0f, %.0f) scale=(%.2f, %.2f, %.2f) boundsOrigin=(%.0f, %.0f, %.0f) extent=(%.0f, %.0f, %.0f)."),
		*Puff->GetName(), Puff->IsHidden() ? 1 : 0, Puff->GetActorLocation().X, Puff->GetActorLocation().Y, Puff->GetActorLocation().Z,
		Puff->GetActorScale3D().X, Puff->GetActorScale3D().Y, Puff->GetActorScale3D().Z,
		ActorOrigin.X, ActorOrigin.Y, ActorOrigin.Z, ActorExtent.X, ActorExtent.Y, ActorExtent.Z);
	for (UActorComponent* Comp : Puff->GetComponents())
	{
		UStaticMeshComponent* SM = Cast<UStaticMeshComponent>(Comp);
		if (!SM || !SM->GetStaticMesh())
		{
			continue;
		}
		const FBoxSphereBounds B = SM->Bounds;
		FString Params;
		if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(SM->GetMaterial(0)))
		{
			float Density = -1.0f, Alpha = -1.0f, Brightness = -1.0f, SoftPower = -1.0f, MaxOpacity = -1.0f, MinEmissive = -1.0f;
			FLinearColor Col(0, 0, 0, 0);
			MID->GetScalarParameterValue(FName(TEXT("Density")), Density);
			MID->GetScalarParameterValue(FName(TEXT("Alpha")), Alpha);
			MID->GetScalarParameterValue(FName(TEXT("Brightness")), Brightness);
			MID->GetScalarParameterValue(FName(TEXT("SoftPower")), SoftPower);
			MID->GetScalarParameterValue(FName(TEXT("MaxOpacity")), MaxOpacity);
			MID->GetScalarParameterValue(FName(TEXT("MinEmissive")), MinEmissive);
			MID->GetVectorParameterValue(FName(TEXT("MistColor")), Col);
			Params = FString::Printf(TEXT(" | MID Density=%.3f Alpha=%.3f Brightness=%.2f SoftPower=%.2f MaxOpacity=%.2f MinEmissive=%.2f Color=(%.2f,%.2f,%.2f)"),
				Density, Alpha, Brightness, SoftPower, MaxOpacity, MinEmissive, Col.R, Col.G, Col.B);
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   component '%s' mesh=%s visible=%d translucent=%d shadow=%d boundsOrigin=(%.0f, %.0f, %.0f) extent=(%.0f, %.0f, %.0f) mat=%s%s"),
			*SM->GetName(), *SM->GetStaticMesh()->GetPathName(), SM->IsVisible() ? 1 : 0, SM->GetMaterial(0) && SM->GetMaterial(0)->GetMaterial()->GetBlendMode() == EBlendMode::BLEND_Translucent ? 1 : 0,
			SM->CastShadow ? 1 : 0, B.Origin.X, B.Origin.Y, B.Origin.Z, B.BoxExtent.X, B.BoxExtent.Y, B.BoxExtent.Z,
			SM->GetMaterial(0) ? *SM->GetMaterial(0)->GetPathName() : TEXT("<none>"), *Params);
	}
}

void AExoWaterAtmosphere::ApplyFogGeneralData(AActor* Actor, float Strength)
{
	if (!bTuneFogData || !Actor)
	{
		return;
	}
	UFunction* Func = Actor->GetClass()->FindFunctionByName(FName(TEXT("SetGeneralData")));
	if (!Func)
	{
		if (!bLoggedMissingFunction)
		{
			bLoggedMissingFunction = true;
			UE_LOG(LogExoRender, Warning, TEXT("ExoWaterAtmosphere: BP_FogArea has no SetGeneralData UFUNCTION; keeping pack default fog general data."));
		}
		return;
	}
	FStructProperty* StructProp = nullptr;
	for (TFieldIterator<FProperty> It(Func); It; ++It)
	{
		if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			StructProp = CastField<FStructProperty>(*It);
			if (StructProp)
			{
				break;
			}
		}
	}
	if (!StructProp || !StructProp->Struct)
	{
		return;
	}
	void* Parms = FMemory::Malloc(FMath::Max<int32>(Func->ParmsSize, 16), 16);
	FMemory::Memzero(Parms, Func->ParmsSize);
	void* StructPtr = StructProp->ContainerPtrToValuePtr<void>(Parms);
	StructProp->Struct->InitializeStruct(StructPtr);

	const float DensityOverride = CVarWaterMistDensity.GetValueOnGameThread();
	const float EmissiveMul = CVarWaterMistEmissive.GetValueOnGameThread();
	const float BaseDensity = DensityOverride >= 0.0f ? DensityOverride : FogDataDensity;
	const float Density = BaseDensity * FMath::Clamp(Strength, 0.2f, 1.5f);
	FLinearColor Emissive = FogDataEmissive;
	if (EmissiveMul >= 0.0f)
	{
		Emissive.R *= EmissiveMul;
		Emissive.G *= EmissiveMul;
		Emissive.B *= EmissiveMul;
	}
	// Field names are matched loosely (case/underscore insensitive) so Blueprint struct member renaming stays safe.
	for (TFieldIterator<FProperty> Fit(StructProp->Struct); Fit; ++Fit)
	{
		FProperty* Prop = *Fit;
		FString Key = Prop->GetName().ToLower();
		Key.ReplaceInline(TEXT("_"), TEXT(""));
		if (FFloatProperty* FP = CastField<FFloatProperty>(Prop))
		{
			float* Dst = FP->ContainerPtrToValuePtr<float>(StructPtr);
			if (Key.Contains(TEXT("density"))) { *Dst = Density; }
			else if (Key.Contains(TEXT("wind")) && Key.Contains(TEXT("speed"))) { *Dst = FogDataWindSpeed; }
			else if (Key.Contains(TEXT("margin"))) { *Dst = FogDataMaskMargin; }
		}
		else if (FDoubleProperty* DP = CastField<FDoubleProperty>(Prop))
		{
			double* Dst = DP->ContainerPtrToValuePtr<double>(StructPtr);
			if (Key.Contains(TEXT("density"))) { *Dst = Density; }
			else if (Key.Contains(TEXT("wind")) && Key.Contains(TEXT("speed"))) { *Dst = FogDataWindSpeed; }
			else if (Key.Contains(TEXT("margin"))) { *Dst = FogDataMaskMargin; }
		}
		else if (FStructProperty* SP = CastField<FStructProperty>(Prop))
		{
			if (SP->Struct == TBaseStructure<FLinearColor>::Get())
			{
				FLinearColor* Dst = SP->ContainerPtrToValuePtr<FLinearColor>(StructPtr);
				if (Key.Contains(TEXT("emissive"))) { *Dst = Emissive; }
				else if (Key.Contains(TEXT("base")) && Key.Contains(TEXT("color"))) { *Dst = FogDataBaseColor; }
			}
		}
	}
	Actor->ProcessEvent(Func, Parms);
	StructProp->Struct->DestroyStruct(StructPtr);
	FMemory::Free(Parms);
}

void AExoWaterAtmosphere::UpdateAtmosphere(UExoWaterSubsystem* Water, float DeltaSeconds, bool bForce)
{
	const double Start = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const int32 WantSlots = ResolveMistBudget();
	if (Slots.Num() != WantSlots)
	{
		if (Slots.Num() > WantSlots)
		{
			for (int32 i = WantSlots; i < Slots.Num(); ++i)
			{
				DestroySlotActor(Slots[i]);
			}
		}
		const int32 OldNum = Slots.Num();
		Slots.SetNum(WantSlots);
		for (int32 i = OldNum; i < WantSlots; ++i)
		{
			Slots[i].Actor = nullptr;
		}
	}
	const float Dt = bForce ? 0.25f : FMath::Clamp(DeltaSeconds, 0.0f, 0.5f);

	// --- 0. Backend (own mist vs legacy pack vs off). Switching destroys the pool cleanly.
	const int32 RequestedBackend = ResolveRequestedBackend();
	if (RequestedBackend != ActiveBackend)
	{
		DestroyAllSlots();
		ActiveBackend = RequestedBackend;
		LastLoggedLakeTargets = LastLoggedRiverTargets = LastLoggedWaterfallTargets = -1;
		LastLogTime = FPlatformTime::Seconds();
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: mist backend = %s (Exo.Water.Mist=%d, Exo.Water.MistMode=%d, MixRivers=%d, MistFalls=%d; own assets: mesh %s, material %s; lakes-only unless MistRivers/MistFalls enabled)."),
			BackendName(ActiveBackend), CVarWaterMist.GetValueOnGameThread(), CVarWaterMistMode.GetValueOnGameThread(),
			CVarWaterMistRivers.GetValueOnGameThread(), CVarWaterMistFalls.GetValueOnGameThread(),
			MistMeshAsset ? *MistMeshAsset->GetName() : TEXT("/Game/Water/Mist/SM_MistPuff"),
			MistMaterialAsset ? *MistMaterialAsset->GetName() : TEXT("/Game/Water/Mist/M_MistSoft"));
	}

	// --- 1. Desired targets.
	TArray<FExoWaterMistTarget> Targets;
	ZeroBreakdownCounters();
	if (ActiveBackend != 0 && Water)
	{
		CollectTargets(World, Water, ActiveBackend == 2, Targets);
	}
	LastTargetCount = Targets.Num();
	// Stage 5.9: refresh the cached spray spawn sources (waterfall plunge lines + rapid churn) at the same 4 Hz cadence.
	{
		FVector Cam = FVector::ZeroVector;
		if (!GetCameraLocation(World, Cam) && Water)
		{
			Cam = Water->GetFocusCm();
		}
		RefreshSpraySources(World, Cam);
	}

	// --- 2. Keep existing actors attached to the same target (dedupe by id + kind).
	TArray<bool> Claimed;
	Claimed.SetNumZeroed(Targets.Num());
	for (FExoWaterMistSlot& S : Slots)
	{
		S.bHasTarget = false;
		if (!S.Actor)
		{
			continue;
		}
		for (int32 t = 0; t < Targets.Num(); ++t)
		{
			if (!Claimed[t] && Targets[t].Id == S.TargetId && Targets[t].Kind == S.Kind)
			{
				Claimed[t] = true;
				S.bHasTarget = true;
				const FExoWaterMistTarget& T = Targets[t];
				S.TargetLocation = T.Location;
				S.TargetRotation = FRotator(0.0f, T.YawDeg, 0.0f);
				S.TargetScale3D = T.Scale3D;
				S.TargetScale = T.Scale;
				S.TargetStrength = T.Strength;
				S.RegionId = T.RegionId;
				S.bLake = T.bLake;
				break;
			}
		}
	}

	// --- 3. Assign unclaimed targets to empty or fully faded slots (never steal a visible mist).
	for (int32 t = 0; t < Targets.Num(); ++t)
	{
		if (Claimed[t])
		{
			continue;
		}
		const FExoWaterMistTarget& T = Targets[t];
		int32 BestSlot = INDEX_NONE;
		float BestAlpha = 0.06f; // only slots that are empty or already faded out
		for (int32 i = 0; i < Slots.Num(); ++i)
		{
			FExoWaterMistSlot& S = Slots[i];
			if (S.bHasTarget)
			{
				continue;
			}
			if (!S.Actor)
			{
				BestSlot = i;
				BestAlpha = -1.0f;
				break;
			}
			if (S.CurrentAlpha < BestAlpha)
			{
				BestSlot = i;
				BestAlpha = S.CurrentAlpha;
			}
		}
		if (BestSlot == INDEX_NONE)
		{
			continue;
		}
		FExoWaterMistSlot& S = Slots[BestSlot];
		const FRotator TargetRot(0.0f, T.YawDeg, 0.0f);
		if (!S.Actor)
		{
			S.Actor = ActiveBackend == 2 ? SpawnFogActor(T.Location, T.Scale, T.Strength) : SpawnMistPuffActor();
			if (!S.Actor)
			{
				continue;
			}
		}
		// New target on a fresh or faded-out slot: start invisible at the target, fade in.
		S.CurrentAlpha = 0.0f;
		S.CurrentStrength = T.Strength;
		S.Location = T.Location;
		S.CurrentScale3D = T.Scale3D;
		S.TargetScaleVec = T.Scale3D;
		S.AppliedStrength = -1.0f;
		S.bSnapNext = true;
		S.Actor->SetActorHiddenInGame(true);
		S.Actor->SetActorLocationAndRotation(T.Location, TargetRot, false, nullptr, ETeleportType::TeleportPhysics);
		S.Actor->SetActorScale3D(FVector(0.02f));
		Claimed[t] = true;
		S.bHasTarget = true;
		S.bLake = T.bLake;
		S.Kind = T.Kind;
		S.TargetId = T.Id;
		S.RegionId = T.RegionId;
		S.TargetLocation = T.Location;
		S.TargetRotation = TargetRot;
		S.TargetScale3D = T.Scale3D;
		S.TargetScale = T.Scale;
		S.TargetStrength = T.Strength;
		S.Phase = static_cast<float>((static_cast<uint32>(T.Id) * 2654435761u) & 0xFFFFu) / 65535.0f * 6.2831853f;
	}

	// --- 4. Advance fades / positions / scales / drift.
	const float FadeRate = 1.0f / FMath::Max(FadeSeconds, 0.1f);
	const float DensityCvar = CVarWaterMistDensity.GetValueOnGameThread();
	const float Density = DensityCvar >= 0.0f ? DensityCvar : MistDensity;
	FVector WindDir(1.0f, 0.0f, 0.0f);
	float WindSpeedCm = 300.0f;
	if (UExoWindSubsystem* WindSys = UExoWindSubsystem::Get(World))
	{
		const FExoWindState& WS = WindSys->GetWindState();
		FVector2D D2(WS.Direction.X, WS.Direction.Y);
		if (!D2.IsNearlyZero())
		{
			D2.Normalize();
			WindDir = FVector(D2.X, D2.Y, 0.0);
		}
		WindSpeedCm = FMath::Clamp(WS.SpeedMetersPerSecond * 100.0f, 50.0f, 1500.0f);
	}
	const FVector WindPerp(-WindDir.Y, WindDir.X, 0.0);
	const float WorldTime = static_cast<float>(World->GetTimeSeconds());
	const float DriftAmp = FMath::Clamp(WindSpeedCm * 0.09f, 22.0f, MistDriftMaxCm);

	for (FExoWaterMistSlot& S : Slots)
	{
		if (!S.Actor)
		{
			S.CurrentAlpha = 0.0f;
			continue;
		}
		S.CurrentAlpha = FMath::FInterpConstantTo(S.CurrentAlpha, S.bHasTarget ? 1.0f : 0.0f, Dt, FadeRate);
		if (!S.bHasTarget && S.CurrentAlpha <= 0.01f)
		{
			S.CurrentAlpha = 0.0f;
			if (ActiveBackend == 2)
			{
				S.Actor->SetActorHiddenInGame(true);
			}
			else if (AExoWaterMistPuff* Puff = Cast<AExoWaterMistPuff>(S.Actor))
			{
				Puff->SetMistHidden(true);
			}
			continue;
		}
		S.CurrentStrength = FMath::FInterpTo(S.CurrentStrength, S.TargetStrength, Dt, 2.5f);

		if (ActiveBackend == 2)
		{
			// Legacy pack behaviour: snap to target, fade by uniform scale, hide below threshold.
			if (S.bHasTarget)
			{
				S.Location = S.TargetLocation;
			}
			if (S.bHasTarget && FMath::Abs(S.AppliedStrength - S.TargetStrength) > 0.08f)
			{
				ApplyFogGeneralData(S.Actor, S.TargetStrength);
				S.AppliedStrength = S.TargetStrength;
			}
			const float Scale = FMath::Max(S.TargetScale * S.CurrentAlpha, 0.02f);
			const bool bShouldHide = S.CurrentAlpha <= 0.03f;
			if (S.Actor->IsHidden() != bShouldHide)
			{
				S.Actor->SetActorHiddenInGame(bShouldHide);
			}
			if (!bShouldHide)
			{
				S.Actor->SetActorLocation(S.Location, false, nullptr, ETeleportType::TeleportPhysics);
				S.Actor->SetActorScale3D(FVector(Scale));
			}
			continue;
		}

		AExoWaterMistPuff* Puff = Cast<AExoWaterMistPuff>(S.Actor);
		if (!Puff)
		{
			continue;
		}
		if (S.CurrentAlpha <= 0.012f)
		{
			Puff->SetMistHidden(true);
			continue;
		}
		if (S.bHasTarget)
		{
			if (S.bSnapNext)
			{
				S.Location = S.TargetLocation;
				S.CurrentScale3D = S.TargetScale3D;
				S.bSnapNext = false;
			}
			else
			{
				S.Location = FMath::VInterpTo(S.Location, S.TargetLocation, Dt, 2.5f);
				S.CurrentScale3D = FMath::VInterpTo(S.CurrentScale3D, S.TargetScale3D, Dt, 3.0f);
			}
		}
		// Slow bounded wind drift around the target (never wanders off the water).
		const FVector Drift = WindDir * (FMath::Sin(WorldTime * 0.21f + S.Phase) * DriftAmp)
			+ WindPerp * (FMath::Sin(WorldTime * 0.16f + S.Phase * 1.7f + 1.3f) * DriftAmp * 0.55f)
			+ FVector(0.0, 0.0, FMath::Sin(WorldTime * 0.29f + S.Phase * 0.6f) * 12.0);
		const float Fade = FMath::Clamp(S.CurrentAlpha, 0.0f, 1.0f);
		Puff->ApplyMistVisual(S.Location + Drift, S.TargetRotation, S.CurrentScale3D, Fade, S.CurrentStrength, Density, Dt);
		Puff->SetMistHidden(false);
	}

	// Stage 6.0: keep waterfall plume + lake mist MIDs on the time-of-day HDR look (no-op when unchanged).
	UpdateLakeMistLook(World, false);

	LastUpdateMs = (FPlatformTime::Seconds() - Start) * 1000.0;

	// --- 5. Logs (on force, breakdown change, or 20 s heartbeat).
	const double Now = FPlatformTime::Seconds();
	const bool bBreakdownChanged = (LastLoggedLakeTargets != LastLakeTargets || LastLoggedRiverTargets != LastRiverTargets || LastLoggedWaterfallTargets != LastWaterfallTargets || LastLoggedBackend != ActiveBackend);
	if (bForce || bBreakdownChanged || (Now - LastLogTime >= 20.0 && (LastTargetCount > 0 || GetActiveMistCount() > 0)))
	{
		LastLogTime = Now;
		LastLoggedLakeTargets = LastLakeTargets;
		LastLoggedRiverTargets = LastRiverTargets;
		LastLoggedWaterfallTargets = LastWaterfallTargets;
		LastLoggedBackend = ActiveBackend;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: backend=%s targets=%d (lakes=%d rivers=%d falls=%d; riverSegments=%d riverSource=%s) active=%d spawnedTotal=%d update=%.3f ms."),
			BackendName(ActiveBackend), LastTargetCount, LastLakeTargets, LastRiverTargets, LastWaterfallTargets, LastRiverSegments,
			RiverSourceName(LastRiverSource), GetActiveMistCount(), SpawnedTotal, LastUpdateMs);
		if (DiagnosticsLoggedCount == 0 && GetActiveMistCount() > 0)
		{
			DiagnosticsLoggedCount = 1;
			if (ActiveBackend == 2)
			{
				for (const FExoWaterMistSlot& S : Slots)
				{
					LogPackSlotDiagnostics(S);
				}
			}
			else
			{
				for (const FExoWaterMistSlot& S : Slots)
				{
					if (S.Actor && S.bHasTarget)
					{
						LogOwnActorDiagnostics(Cast<AExoWaterMistPuff>(S.Actor));
						break;
					}
				}
			}
		}
	}
}
