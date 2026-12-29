#include "Rendering/ExoSkyVisuals.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/StaticMeshComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Core/ExoLog.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"

// ============================================================================
// Console variables (Stage 5.5 sky)
// ============================================================================
static TAutoConsoleVariable<int32> CVarExoSkyStars(
	TEXT("Exo.Sky.Stars"),
	1,
	TEXT("Stage 5.5 night star dome: 1 = on (default), 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoSkyStarIntensity(
	TEXT("Exo.Sky.StarIntensity"),
	38.0f,
	TEXT("Star dome emissive scale at full night (default 38; calibrated against the Stage 5.6 night exposure band EV 9.6-10.2)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoSkyMoon(
	TEXT("Exo.Sky.Moon"),
	1,
	TEXT("Stage 5.5 explicit lunar disc mesh: 1 = on (default), 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoSkyMoonBrightness(
	TEXT("Exo.Sky.MoonBrightness"),
	110.0f,
	TEXT("Lunar disc emissive scale at full night (default 110; calibrated against the Stage 5.6 night exposure band EV 9.6-10.2)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoSkyClouds(
	TEXT("Exo.Sky.Clouds"),
	-1,
	TEXT("Stage 5.5 clouds: -1 = auto by quality preset (default), 0 = off, 1 = volumetric-lite, 2 = volumetric."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoSkyCloudQuality(
	TEXT("Exo.Sky.CloudQuality"),
	-1,
	TEXT("Volumetric cloud quality profile: -1 = auto by quality preset (default), 0 = off, 1 = medium, 2 = high, 3 = ultra."),
	ECVF_Default);

// ----------------------------------------------------------------------------
// Stage 5.7 (OPT-RENDER) - cloud shadow map / cloud sky AO / tracing overrides.
// The cloud shadow map (~1.9 ms) and cloud sky AO (~1.5 ms) are the two most expensive
// cloud passes on the 2070 SUPER baseline; Medium disables both and keeps the volumetric look.
// ----------------------------------------------------------------------------
static TAutoConsoleVariable<int32> CVarExoSkyCloudShadowMap(
	TEXT("Exo.Sky.CloudShadowMap"),
	-1,
	TEXT("Volumetric cloud shadow map (r.VolumetricCloud.ShadowMap): -1 = auto by cloud profile (Low/Medium off, High/Ultra on), 0 = off, 1 = on."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoSkyCloudSkyAO(
	TEXT("Exo.Sky.CloudSkyAO"),
	-1,
	TEXT("Volumetric cloud sky ambient occlusion map (r.VolumetricCloud.SkyAO): -1 = auto by cloud profile (Low/Medium off, High/Ultra on), 0 = off, 1 = on."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoSkyCloudTracingMaxKm(
	TEXT("Exo.Sky.CloudTracingMaxKm"),
	-1.0f,
	TEXT("Override cloud tracing max distance in km (-1 = profile default: Medium 14, High 24, Ultra 45). 8-14 cuts far empty-space cloud marching."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoSkyCloudViewScale(
	TEXT("Exo.Sky.CloudViewSampleScale"),
	-1.0f,
	TEXT("Override the cloud view ray sample count scale (-1 = profile default: Medium 0.45, High 0.65, Ultra 1.0)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoSkyCloudShadowMapRes(
	TEXT("Exo.Sky.CloudShadowMapRes"),
	-1,
	TEXT("Override the cloud shadow map max resolution (-1 = profile default: High 512, Ultra 2048)."),
	ECVF_Default);

namespace
{
	FActorSpawnParameters MakeSkySpawnParams()
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bNoFail = true;
		return Params;
	}

	struct FExoCloudProfile
	{
		bool bEnabled;
		const TCHAR* Name;
		float ViewSampleScale;
		float ReflectionSampleScale;
		float ShadowSampleScale;
		float ShadowReflectionSampleScale;
		float TracingStartMaxKm;
		float TracingMaxKm;
		float ShadowTracingKm;
		float StopTracingTransmittance;
		float SkyLightCloudBottomOcclusion;
		float Coverage;
		float Density;
		// Stage 5.7 (OPT-RENDER): renderer budgets per profile.
		int32 ViewRaySampleCap;        // r.VolumetricCloud.ViewRaySampleMaxCount (engine caps 96 * ViewSampleScale to this)
		int32 ReflectionRaySampleCap;  // r.VolumetricCloud.ReflectionRaySampleMaxCount
		int32 ShadowRaySampleCap;      // r.VolumetricCloud.Shadow.ViewRaySampleMaxCount
		int32 DistanceToSampleMaxKm;   // r.VolumetricCloud.DistanceToSampleMaxCount
		int32 SampleMinCount;          // r.VolumetricCloud.SampleMinCount
		bool bShadowMap;               // r.VolumetricCloud.ShadowMap (1.88 ms @ 1080p medium baseline)
		int32 ShadowMapMaxRes;         // r.VolumetricCloud.ShadowMap.MaxResolution
		int32 ShadowMapRaySamples;     // r.VolumetricCloud.ShadowMap.RaySampleMaxCount
		bool bSkyAO;                   // r.VolumetricCloud.SkyAO (1.50 ms @ 1080p medium baseline)
		int32 SkyAOMaxRes;             // r.VolumetricCloud.SkyAO.MaxResolution
		int32 SkyAOTraceSamples;       // r.VolumetricCloud.SkyAO.TraceSampleCount
	};

	// Index = quality profile 0 (Low, off) .. 3 (Ultra). Coverage/Density override the MI_ExoClouds values.
	// Stage 5.5 follow-up: coverage 0.12 / density 0.011 produced a full grey overcast sheet at noon and bright grey
	// clouds at night. Coverage -0.36 + density 0.0085 keeps ~30-45 % distinct cumulus with blue sky between them.
	//
	// Stage 5.7 perf profiles (look preserved: same coverage/density/material, cheaper tracing budgets):
	//   Medium: volumetric clouds stay visible, but the cloud shadow map and cloud sky AO map are OFF
	//           (-3.38 ms GPU measured), tracing 22 -> 14 km, fewer view/reflection samples, earlier transmittance exit.
	//   High:   shadow map ON at 512 (vs 2048, ~16x fewer texels) with 48-ray budget (vs 128), sky AO ON at 1024
	//           with 8 trace samples (vs 2048/10), tracing 32 -> 24 km, view 0.75 -> 0.65.
	//   Ultra:  previous full quality (2048 shadow map + 2048 sky AO, 45 km, 1.0 / 0.75 sample scales).
	const FExoCloudProfile GCloudProfiles[4] =
	{
		// enabled, name, view, refl, shadow, shadowRefl, traceStart, traceMax, shadowTrace, stopTrans, skyBottomOcc, coverage, density, viewCap, reflCap, shadowCap, distToSampleMaxKm, sampleMin, shadowMap, shadowMapRes, shadowMapRays, skyAO, skyAORes, skyAOTrace
		{ false, TEXT("off"),       0.00f, 0.00f, 0.00f, 0.00f, 350.0f,  1.0f,  1.0f, 0.10f,  0.50f, -0.20f, 0.0000f,   0,  0,  0,  1, 1, false,  256,  16, false,  256,  4 },
		{ true,  TEXT("medium"),    0.45f, 0.20f, 0.00f, 0.00f, 350.0f, 14.0f,  6.0f, 0.030f, 0.50f, -0.36f, 0.0085f,  64, 32, 12, 10, 1, false,  512,  32, false,  512,  6 },
		{ true,  TEXT("high"),      0.65f, 0.35f, 0.50f, 0.35f, 350.0f, 24.0f,  8.0f, 0.015f, 0.50f, -0.36f, 0.0085f,  96, 48, 24, 12, 2, true,   512,  48, true,  1024,  8 },
		{ true,  TEXT("ultra"),     1.00f, 0.75f, 1.00f, 0.75f, 350.0f, 45.0f, 15.0f, 0.005f, 0.50f, -0.36f, 0.0085f, 128, 80, 32, 15, 2, true,  2048, 128, true,  2048, 10 },
	};

	void SetCVarByConsole(const TCHAR* Name, const TCHAR* Value)
	{
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			CVar->Set(Value, ECVF_SetByConsole);
		}
	}

	void SetCVarByConsole(const TCHAR* Name, int32 Value)
	{
		SetCVarByConsole(Name, *FString::FromInt(Value));
	}

	void SetCVarByConsole(const TCHAR* Name, float Value)
	{
		SetCVarByConsole(Name, *FString::SanitizeFloat(Value));
	}
}

// ============================================================================
// AExoStarDome
// ============================================================================
AExoStarDome::AExoStarDome()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickInterval = 0.0f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
	if (Root)
	{
		Root->SetMobility(EComponentMobility::Movable);
	}
}

AExoStarDome* AExoStarDome::EnsureForWorld(UWorld* World, AExoWorldEnvironment* Env)
{
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}
	for (TActorIterator<AExoStarDome> It(World); It; ++It)
	{
		It->EnvPtr = Env;
		It->InitDome(Env);
		return *It;
	}
	FActorSpawnParameters Params = MakeSkySpawnParams();
	AExoStarDome* Dome = World->SpawnActor<AExoStarDome>(AExoStarDome::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Dome)
	{
		Dome->EnvPtr = Env;
		Dome->InitDome(Env);
	}
	return Dome;
}

void AExoStarDome::InitDome(AExoWorldEnvironment* Env)
{
	if (bInitialized)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	// Safety: make sure the far clip plane stays comfortably beyond the 12 km star dome / 9 km moon disc.
	if (IConsoleVariable* FarClip = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SetFarClipPlane")))
	{
		FarClip->Set(3000000.0f, ECVF_SetByConsole);
	}
	DomeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Sky/SM_SkyDome.SM_SkyDome"));
	DomeMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Sky/M_SkyStars.M_SkyStars"));
	if (!DomeMesh || !DomeMaterial)
	{
		UE_LOG(LogExoRender, Warning, TEXT("ExoStarDome: missing /Game/Sky assets (mesh %s, material %s) - stars disabled. Run Scripts/sky/build_sky_assets.py."),
			DomeMesh ? TEXT("ok") : TEXT("MISSING"), DomeMaterial ? TEXT("ok") : TEXT("MISSING"));
		bInitialized = true;
		return;
	}
	DomeComponent = NewObject<UStaticMeshComponent>(this, TEXT("StarDome"));
	if (!DomeComponent)
	{
		return;
	}
	DomeComponent->SetMobility(EComponentMobility::Movable);
	DomeComponent->SetStaticMesh(DomeMesh);
	DomeComponent->SetupAttachment(GetRootComponent());
	DomeComponent->RegisterComponent();
	DomeMID = UMaterialInstanceDynamic::Create(DomeMaterial, this);
	DomeComponent->SetMaterial(0, DomeMID);
	DomeComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	DomeComponent->SetGenerateOverlapEvents(false);
	DomeComponent->SetCastShadow(false);
	DomeComponent->bAffectDistanceFieldLighting = false;
	DomeComponent->bAffectDynamicIndirectLighting = false;
	DomeComponent->bReceivesDecals = false;
	DomeComponent->bUseAsOccluder = false;
	DomeComponent->SetCanEverAffectNavigation(false);
	DomeComponent->SetVisibleInRayTracing(false);
	DomeComponent->bVisibleInRealTimeSkyCaptures = false;
	DomeComponent->bVisibleInReflectionCaptures = false;
	DomeComponent->SetRenderCustomDepth(false);
	DomeComponent->SetWorldScale3D(FVector(DomeScale));
	DomeComponent->SetVisibility(false);
	DomeComponent->SetBoundsScale(1.5f);
	// Explicit lunar disc (Stage 5.5 follow-up): SM_SkyDome reused as a small sphere 60 km away along the moon
	// direction, 2.0 deg angular radius, M_MoonDisc (procedural lunar albedo, limb darkening, additive-free translucency).
	MoonMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Sky/M_MoonDisc.M_MoonDisc"));
	if (MoonMaterial)
	{
		MoonComponent = NewObject<UStaticMeshComponent>(this, TEXT("MoonDisc"));
		if (MoonComponent)
		{
			MoonComponent->SetMobility(EComponentMobility::Movable);
			MoonComponent->SetStaticMesh(DomeMesh);
			MoonComponent->SetupAttachment(GetRootComponent());
			MoonComponent->RegisterComponent();
			MoonMID = UMaterialInstanceDynamic::Create(MoonMaterial, this);
			MoonComponent->SetMaterial(0, MoonMID);
			MoonComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			MoonComponent->SetGenerateOverlapEvents(false);
			MoonComponent->SetCastShadow(false);
			MoonComponent->bAffectDistanceFieldLighting = false;
			MoonComponent->bAffectDynamicIndirectLighting = false;
			MoonComponent->bReceivesDecals = false;
			MoonComponent->bUseAsOccluder = false;
			MoonComponent->SetCanEverAffectNavigation(false);
			MoonComponent->SetVisibleInRayTracing(false);
			MoonComponent->bVisibleInRealTimeSkyCaptures = false;
			MoonComponent->bVisibleInReflectionCaptures = false;
			MoonComponent->SetRenderCustomDepth(false);
			const float MoonScale = MoonDistanceCm * FMath::Tan(FMath::DegreesToRadians(MoonAngularRadiusDeg)) / 100.0f;
			MoonComponent->SetWorldScale3D(FVector(MoonScale));
			MoonComponent->SetBoundsScale(2.0f);
			MoonComponent->SetVisibility(false);
		}
	}
	bInitialized = true;
	bDomeVisible = false;
	bMoonVisible = false;
	UE_LOG(LogExoRender, Log, TEXT("ExoStarDome: initialized (mesh SM_SkyDome, material M_SkyStars, dome radius %.1f km, moon disc %.1f km / %.1f deg radius %s: %s)."),
		100.0f * DomeScale * 0.00001f, MoonDistanceCm * 0.00001f, MoonAngularRadiusDeg, MoonComponent ? TEXT("on") : TEXT("OFF"), MoonMaterial ? TEXT("/Game/Sky/M_MoonDisc") : TEXT("missing material"));
}

void AExoStarDome::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	AExoWorldEnvironment* Env = EnvPtr.Get();
	if (!bInitialized || !Env || !GetWorld())
	{
		return;
	}
	ApplySkyTime(Env->GetWorldTimeHours(), Env->GetNightAmount01(), DeltaSeconds);
}

void AExoStarDome::ApplySkyTime(float Hour, float NightAmt, float DeltaSeconds)
{
	if (!bInitialized || !DomeMID || !DomeComponent)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	// Stars fade in as the sun drops under the horizon (NightAmt: 0 day .. 1 deep night).
	const float Fade = FMath::SmoothStep(0.10f, 0.82f, NightAmt);
	LastFade = Fade;
	const int32 StarsCvar = CVarExoSkyStars.GetValueOnGameThread();
	const float CvarOn = StarsCvar != 0 ? 1.0f : 0.0f;
	const float Scale = FMath::Clamp(CVarExoSkyStarIntensity.GetValueOnGameThread(), 0.0f, 50.0f);
	const float Intensity = Scale * Fade * CvarOn;
	CurrentIntensity = Intensity;

	// Stage 5.7 perf: in daylight Fade == 0 -> the dome is hidden; only push MID parameters when the value actually
	// changed (quantised), and push the two constant parameters once.
	const bool bWantVisible = Intensity > 0.004f;
	if (FMath::Abs(Intensity - LastPushedStarIntensity) > 0.002f)
	{
		LastPushedStarIntensity = Intensity;
		DomeMID->SetScalarParameterValue(TEXT("StarIntensity"), Intensity);
	}
	if (!bStarConstPushed)
	{
		bStarConstPushed = true;
		DomeMID->SetScalarParameterValue(TEXT("HorizonFade"), 0.07f);
		DomeMID->SetScalarParameterValue(TEXT("TwinkleAmount"), 0.22f);
	}
	if (bWantVisible != bDomeVisible)
	{
		bDomeVisible = bWantVisible;
		DomeComponent->SetVisibility(bDomeVisible);
	}

	// --- Explicit lunar disc: far beyond the terrain, inside the star dome, textured with the procedural lunar
	//     albedo; fades in with MoonStrength (moon above horizon + sun below horizon) and is hidden in daytime.
	bool bWantMoon = false;
	FVector MoonDir = FVector::UpVector;
	float MoonOpacity = 0.0f;
	float MoonBrightness = 0.0f;
	if (MoonComponent && MoonMID && EnvPtr.IsValid() && CVarExoSkyMoon.GetValueOnGameThread() != 0 && StarsCvar >= 0)
	{
		const AExoWorldEnvironment* Env = EnvPtr.Get();
		MoonDir = Env->GetMoonDirectionWorld();
		const float MoonStrength = Env->GetMoonStrength01();
		MoonOpacity = FMath::SmoothStep(0.02f, 0.40f, MoonStrength);
		bWantMoon = MoonOpacity > 0.01f && MoonDir.Z > -0.02f;
		if (bWantMoon)
		{
			MoonBrightness = FMath::Clamp(CVarExoSkyMoonBrightness.GetValueOnGameThread(), 0.1f, 200.0f) * MoonOpacity;
		}
	}
	if (bWantMoon != bMoonVisible && MoonComponent)
	{
		bMoonVisible = bWantMoon;
		MoonComponent->SetVisibility(bMoonVisible);
	}

	// Camera position only when at least one of the two sky bodies is actually visible (in daylight both are hidden:
	// zero work in this function besides the fade maths).
	FVector Cam = LastDomeCam;
	if (bWantVisible || bWantMoon)
	{
		Cam = GetActorLocation();
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (PC->PlayerCameraManager)
			{
				Cam = PC->PlayerCameraManager->GetCameraLocation();
			}
		}
	}
	if (bWantVisible)
	{
		// Follow the camera and wheel around the celestial pole with the hour angle (-ha, right-hand rule).
		// Quantised: update the actor transform only when the camera moved > 0.25 cm or the dome rotated > 0.05 deg.
		const float H = ExoTime::WrapHours(Hour);
		const FQuat DesiredQuat(ExoTime::GetCelestialPoleAxis(), -ExoTime::GetHourAngleRadians(H));
		const bool bCamMoved = !bDomeTransformValid || FVector::DistSquared(Cam, LastDomeCam) > 0.0625f;
		const bool bRotChanged = !bDomeTransformValid || !DesiredQuat.Equals(LastDomeQuat, 0.0009f);
		if (bCamMoved || bRotChanged)
		{
			LastDomeCam = Cam;
			LastDomeQuat = DesiredQuat;
			bDomeTransformValid = true;
			SetActorLocationAndRotation(Cam, DesiredQuat);
		}
	}
	else
	{
		bDomeTransformValid = false;
	}

	if (bWantMoon && MoonComponent && MoonMID)
	{
		const FVector Pos = Cam + MoonDir * MoonDistanceCm;
		// Local -X maps the centre of the equirect lunar texture; yaw it towards the camera.
		const FRotator Rot(0.0f, MoonDir.Rotation().Yaw, 0.0f);
		if (!bMoonTransformValid || FVector::DistSquared(Pos, LastMoonPos) > 1.0f || !Rot.Equals(LastMoonRot, 0.05f))
		{
			LastMoonPos = Pos;
			LastMoonRot = Rot;
			bMoonTransformValid = true;
			MoonComponent->SetWorldLocationAndRotation(Pos, Rot);
		}
		if (FMath::Abs(MoonOpacity - LastPushedMoonOpacity) > 0.002f)
		{
			LastPushedMoonOpacity = MoonOpacity;
			MoonMID->SetScalarParameterValue(TEXT("MoonOpacity"), MoonOpacity);
		}
		if (LastPushedMoonBrightness < 0.0f || FMath::Abs(MoonBrightness - LastPushedMoonBrightness) > FMath::Max(0.004f, LastPushedMoonBrightness * 0.004f))
		{
			LastPushedMoonBrightness = MoonBrightness;
			MoonMID->SetScalarParameterValue(TEXT("MoonBrightness"), MoonBrightness);
		}
	}
	else
	{
		bMoonTransformValid = false;
	}
}

// ============================================================================
// AExoCloudField
// ============================================================================
AExoCloudField::AExoCloudField()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickInterval = 0.0f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
}

AExoCloudField* AExoCloudField::EnsureForWorld(UWorld* World, AExoWorldEnvironment* Env)
{
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}
	for (TActorIterator<AExoCloudField> It(World); It; ++It)
	{
		It->EnvPtr = Env;
		It->InitCloud(Env);
		return *It;
	}
	FActorSpawnParameters Params = MakeSkySpawnParams();
	AExoCloudField* Field = World->SpawnActor<AExoCloudField>(AExoCloudField::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Field)
	{
		Field->EnvPtr = Env;
		Field->InitCloud(Env);
	}
	return Field;
}

void AExoCloudField::InitCloud(AExoWorldEnvironment* Env)
{
	if (bInitialized)
	{
		ApplySettings(false);
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	bInitialized = true;

	FActorSpawnParameters Params = MakeSkySpawnParams();
	CloudActor = World->SpawnActor<AVolumetricCloud>(AVolumetricCloud::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	CloudMaterialAsset = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Sky/MI_ExoClouds.MI_ExoClouds"));
	if (!CloudMaterialAsset)
	{
		// Fallback: the engine's stock volumetric cloud instance (exists in every UE install).
		CloudMaterialAsset = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud_Inst.m_SimpleVolumetricCloud_Inst"));
		UE_LOG(LogExoRender, Warning, TEXT("ExoCloudField: /Game/Sky/MI_ExoClouds missing, falling back to engine m_SimpleVolumetricCloud_Inst."));
	}
	UVolumetricCloudComponent* Comp = CloudActor ? CloudActor->FindComponentByClass<UVolumetricCloudComponent>() : nullptr;
	bCloudMaterialOk = Comp != nullptr && CloudMaterialAsset != nullptr;
	if (!CloudActor || !Comp)
	{
		UE_LOG(LogExoRender, Warning, TEXT("ExoCloudField: could not spawn AVolumetricCloud - clouds disabled."));
		ActiveBackend = 0;
		return;
	}
	if (CloudMaterialAsset)
	{
		CloudMID = UMaterialInstanceDynamic::Create(CloudMaterialAsset, this);
		UMaterialInterface* CloudMat = CloudMID ? static_cast<UMaterialInterface*>(CloudMID) : static_cast<UMaterialInterface*>(CloudMaterialAsset);
		Comp->SetMaterial(CloudMat);
	}
	Comp->SetLayerBottomAltitude(LayerBottomAltitudeKm);
	Comp->SetLayerHeight(LayerHeightKm);
	Comp->SetPlanetRadius(6360.0f);
	Comp->SetGroundAlbedo(FColor(88, 82, 70, 255));
	Comp->SetbUsePerSampleAtmosphericLightTransmittance(true);
	UE_LOG(LogExoRender, Log, TEXT("ExoCloudField: spawned AVolumetricCloud (material %s, layer %.2f..%.2f km)."),
		CloudMaterialAsset ? *CloudMaterialAsset->GetPathName() : TEXT("<none>"), LayerBottomAltitudeKm, LayerBottomAltitudeKm + LayerHeightKm);
	LastSeenCloudsCVar = -999;
	LastSeenQualityCVar = -999;
	ApplySettings(true);
}

void AExoCloudField::SetCloudVisible(bool bVisible)
{
	if (!CloudActor)
	{
		return;
	}
	if (UVolumetricCloudComponent* Comp = CloudActor->FindComponentByClass<UVolumetricCloudComponent>())
	{
		Comp->SetVisibility(bVisible);
	}
	CloudActor->SetActorHiddenInGame(!bVisible);
}

const TCHAR* AExoCloudField::GetActiveBackendName() const
{
	switch (ActiveBackend)
	{
	case 2: return TEXT("volumetric");
	case 1: return TEXT("volumetric-lite");
	default: return TEXT("off");
	}
}

FString AExoCloudField::DescribeActiveBackend() const
{
	if (ActiveBackend == 0 || ActiveProfile < 0 || ActiveProfile > 3)
	{
		return FString::Printf(TEXT("off(backend=%d, profile=%d)"), ActiveBackend, ActiveProfile);
	}
	const FExoCloudProfile& P = GCloudProfiles[ActiveProfile];
	return FString::Printf(TEXT("%s(profile=%s, view=%.2f, shadow=%.2f, refl=%.2f, tracing=%.0f..%.0fkm, shadowTrace=%.0fkm, skyOcc=%.2f, shadowMap=%d@%d, skyAO=%d@%d)"),
		GetActiveBackendName(), P.Name, P.ViewSampleScale, P.ShadowSampleScale, P.ReflectionSampleScale, P.TracingStartMaxKm, P.TracingMaxKm, P.ShadowTracingKm, P.SkyLightCloudBottomOcclusion,
		bActiveShadowMap ? 1 : 0, bActiveShadowMap ? P.ShadowMapMaxRes : 0, bActiveSkyAO ? 1 : 0, bActiveSkyAO ? P.SkyAOMaxRes : 0);
}

void AExoCloudField::ApplySettings(bool bForce)
{
	if (!bInitialized)
	{
		return;
	}
	const double Start = FPlatformTime::Seconds();

	int32 Preset = 1;
	if (const UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(this))
	{
		Preset = FMath::Clamp(static_cast<int32>(Quality->GetPreset()), 0, 3);
	}
	const int32 QualityCVar = CVarExoSkyCloudQuality.GetValueOnGameThread();
	const int32 CloudsCVar = CVarExoSkyClouds.GetValueOnGameThread();
	const int32 ShadowMapCVar = FMath::Clamp(CVarExoSkyCloudShadowMap.GetValueOnGameThread(), -1, 1);
	const int32 SkyAOCVar = FMath::Clamp(CVarExoSkyCloudSkyAO.GetValueOnGameThread(), -1, 1);
	const int32 ShadowResCVar = CVarExoSkyCloudShadowMapRes.GetValueOnGameThread();
	const float TracingOverrideKm = CVarExoSkyCloudTracingMaxKm.GetValueOnGameThread();
	const float ViewScaleOverride = CVarExoSkyCloudViewScale.GetValueOnGameThread();
	const int32 TracingMeters = TracingOverrideKm > 0.0f ? FMath::RoundToInt(FMath::Clamp(TracingOverrideKm, 2.0f, 100.0f) * 1000.0f) : -1;
	const int32 ViewScaleMilli = ViewScaleOverride > 0.0f ? FMath::RoundToInt(FMath::Clamp(ViewScaleOverride, 0.05f, 2.0f) * 1000.0f) : -1;
	// Stage 5.7: preset + every input cvar (incl. the new shadow/AO/tracing overrides) are polled; switching
	// Exo.Quality now re-applies the cloud profile live (the old code only watched Exo.Sky.Clouds/CloudQuality).
	if (!bForce
		&& QualityCVar == LastSeenQualityCVar && CloudsCVar == LastSeenCloudsCVar && Preset == LastSeenPreset
		&& ShadowMapCVar == LastSeenShadowMapCVar && SkyAOCVar == LastSeenSkyAOCVar && ShadowResCVar == LastSeenShadowResCVar
		&& TracingMeters == LastSeenTracingMaxMeters && ViewScaleMilli == LastSeenViewScaleMilli)
	{
		return;
	}
	LastSeenQualityCVar = QualityCVar;
	LastSeenCloudsCVar = CloudsCVar;
	LastSeenPreset = Preset;
	LastSeenShadowMapCVar = ShadowMapCVar;
	LastSeenSkyAOCVar = SkyAOCVar;
	LastSeenShadowResCVar = ShadowResCVar;
	LastSeenTracingMaxMeters = TracingMeters;
	LastSeenViewScaleMilli = ViewScaleMilli;

	const int32 ProfileFromCVar = FMath::Clamp(QualityCVar >= 0 ? QualityCVar : Preset, 0, 3);
	int32 DesiredBackend = 0;
	if (CloudsCVar == 0)
	{
		DesiredBackend = 0;
	}
	else if (CloudsCVar == 1)
	{
		DesiredBackend = 1;
	}
	else if (CloudsCVar == 2)
	{
		DesiredBackend = 2;
	}
	else
	{
		// Auto: Low preset = no clouds, Medium/High/Ultra = volumetric.
		DesiredBackend = GCloudProfiles[ProfileFromCVar].bEnabled ? 2 : 0;
	}
	int32 DesiredProfile = ProfileFromCVar;
	if (DesiredBackend == 1)
	{
		DesiredProfile = FMath::Clamp(DesiredProfile, 1, 1); // volumetric-lite = Medium sample budget
	}
	else if (DesiredBackend == 2 && DesiredProfile == 0)
	{
		DesiredProfile = 1; // forced volumetric on a Low preset still uses the lean profile
	}

	const bool bChanged = bForce || DesiredBackend != ActiveBackend || DesiredProfile != ActiveProfile || ActiveProfile < 0;
	ActiveBackend = DesiredBackend;
	ActiveProfile = DesiredProfile;

	UVolumetricCloudComponent* Comp = CloudActor ? CloudActor->FindComponentByClass<UVolumetricCloudComponent>() : nullptr;
	if (ActiveBackend == 0 || !Comp || !bCloudMaterialOk)
	{
		SetCloudVisible(false);
		// Kill the cloud passes outright: r.VolumetricCloud alone removes the view trace, but the shadow map /
		// sky AO are driven by separate cvars (and by the directional light's Cast Cloud Shadows).
		SetCVarByConsole(TEXT("r.VolumetricCloud"), 0);
		SetCVarByConsole(TEXT("r.VolumetricCloud.ShadowMap"), 0);
		SetCVarByConsole(TEXT("r.VolumetricCloud.SkyAO"), 0);
		bActiveShadowMap = false;
		bActiveSkyAO = false;
		ActiveTracingMaxKm = 0.0f;
		if (bChanged)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoCloudField: clouds OFF (Exo.Sky.Clouds=%d, quality=%d, preset=%d, material %s)."),
				CloudsCVar, QualityCVar, Preset, bCloudMaterialOk ? TEXT("ok") : TEXT("missing"));
		}
		LastApplyMs = static_cast<float>((FPlatformTime::Seconds() - Start) * 1000.0);
		return;
	}

	const FExoCloudProfile& P = GCloudProfiles[ActiveProfile];
	const bool bShadowMap = ShadowMapCVar >= 0 ? (ShadowMapCVar != 0) : P.bShadowMap;
	const bool bSkyAO = SkyAOCVar >= 0 ? (SkyAOCVar != 0) : P.bSkyAO;
	const float TracingMaxKm = TracingMeters > 0 ? static_cast<float>(TracingMeters) * 0.001f : P.TracingMaxKm;
	const float ViewScale = ViewScaleMilli > 0 ? static_cast<float>(ViewScaleMilli) * 0.001f : P.ViewSampleScale;
	const int32 ShadowRes = ShadowResCVar > 0 ? FMath::Clamp(ShadowResCVar, 64, 4096) : P.ShadowMapMaxRes;
	bActiveShadowMap = bShadowMap;
	bActiveSkyAO = bSkyAO;
	ActiveTracingMaxKm = TracingMaxKm;

	SetCVarByConsole(TEXT("r.VolumetricCloud"), 1);
	// Cloud shadow map + sky AO toggles (1.88 + 1.50 ms on the Medium baseline). Set before the resolution cvars.
	SetCVarByConsole(TEXT("r.VolumetricCloud.ShadowMap"), bShadowMap ? 1 : 0);
	SetCVarByConsole(TEXT("r.VolumetricCloud.SkyAO"), bSkyAO ? 1 : 0);
	SetCVarByConsole(TEXT("r.VolumetricCloud.ShadowMap.MaxResolution"), ShadowRes);
	SetCVarByConsole(TEXT("r.VolumetricCloud.ShadowMap.RaySampleMaxCount"), FMath::Max(8, P.ShadowMapRaySamples));
	SetCVarByConsole(TEXT("r.VolumetricCloud.SkyAO.MaxResolution"), FMath::Max(64, P.SkyAOMaxRes));
	SetCVarByConsole(TEXT("r.VolumetricCloud.SkyAO.TraceSampleCount"), FMath::Max(2, P.SkyAOTraceSamples));
	// Per-profile tracing / sampling budgets. NOTE: the engine cvar names are ViewRaySampleMaxCount /
	// Shadow.ViewRaySampleMaxCount (the old code wrote ...SampleCountMax, which does not exist in the engine).
	SetCVarByConsole(TEXT("r.VolumetricCloud.ViewRaySampleMaxCount"), FMath::Max(8, P.ViewRaySampleCap));
	SetCVarByConsole(TEXT("r.VolumetricCloud.ReflectionRaySampleMaxCount"), FMath::Max(4, P.ReflectionRaySampleCap));
	SetCVarByConsole(TEXT("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount"), FMath::Max(2, P.ShadowRaySampleCap));
	SetCVarByConsole(TEXT("r.VolumetricCloud.DistanceToSampleMaxCount"), FMath::Max(1, P.DistanceToSampleMaxKm));
	SetCVarByConsole(TEXT("r.VolumetricCloud.SampleMinCount"), FMath::Clamp(P.SampleMinCount, 1, 8));

	Comp->SetLayerBottomAltitude(LayerBottomAltitudeKm);
	Comp->SetLayerHeight(LayerHeightKm);
	// Shadow ray scales are 0 on the Medium profile (shadow map off); if a test forces Exo.Sky.CloudShadowMap 1 on
	// such a profile fall back to a usable scale instead of the 2-sample minimum.
	const float ShadowViewScale = bShadowMap ? (P.ShadowSampleScale > 0.01f ? P.ShadowSampleScale : 0.5f) : 0.0f;
	const float ShadowReflScale = bShadowMap ? (P.ShadowReflectionSampleScale > 0.01f ? P.ShadowReflectionSampleScale : 0.25f) : 0.0f;
	Comp->SetTracingStartMaxDistance(P.TracingStartMaxKm);
	Comp->SetTracingMaxDistance(TracingMaxKm);
	Comp->SetShadowTracingDistance(P.ShadowTracingKm);
	Comp->SetViewSampleCountScale(ViewScale);
	Comp->SetReflectionViewSampleCountScale(P.ReflectionSampleScale);
	Comp->SetShadowViewSampleCountScale(ShadowViewScale);
	Comp->SetShadowReflectionViewSampleCountScale(ShadowReflScale);
	Comp->SetStopTracingTransmittanceThreshold(P.StopTracingTransmittance);
	Comp->SetSkyLightCloudBottomOcclusion(P.SkyLightCloudBottomOcclusion);
	if (CloudMID)
	{
		CloudMID->SetScalarParameterValue(TEXT("Cloud_GlobalCoverage"), P.Coverage);
		CloudMID->SetScalarParameterValue(TEXT("Cloud_GlobalDensity"), P.Density);
		CloudMID->SetScalarParameterValue(TEXT("StormClouds"), 0.0f);
	}
	SetCloudVisible(true);

	LastApplyMs = static_cast<float>((FPlatformTime::Seconds() - Start) * 1000.0);
	UE_LOG(LogExoRender, Log, TEXT("ExoCloudField: backend=%s tracingMax=%.0fkm viewScale=%.2f (Exo.Sky.Clouds=%d, Exo.Sky.CloudQuality=%d, preset=%d) apply %.2f ms."),
		*DescribeActiveBackend(), ActiveTracingMaxKm, ViewScale, CloudsCVar, QualityCVar, Preset, LastApplyMs);
}

void AExoCloudField::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!bInitialized)
	{
		return;
	}
	// Poll cvars / preset twice per second (cheap).
	const double Now = FPlatformTime::Seconds();
	if (Now - LastPollRealTime < 0.5)
	{
		return;
	}
	LastPollRealTime = Now;
	ApplySettings(false);
}
