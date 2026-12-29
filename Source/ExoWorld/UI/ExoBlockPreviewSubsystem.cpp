// ExoWorld Stage 5.2 — real 3D block previews for the Inventory → Build tab. See UI/ExoBlockPreviewSubsystem.h.
#include "UI/ExoBlockPreviewSubsystem.h"

#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionTypes.h"
#include "Core/ExoLog.h"

#include "Components/PointLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Scene.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "TextureResource.h"

// ============================================================================ QA / tuning console variables (harmless, ECVF_Cheat)
// The preview look (light intensities, exposure, FOV, thumbnail angle) can be tuned live without rebuilding; the
// defaults below produce a neutral, readable studio look (validated with the QA screenshots in Docs/).
static float GExoPrevKeyCd = 36.0f;
static FAutoConsoleVariableRef CVarExoPrevKeyCd(
	TEXT("Exo.UI.PreviewKey"), GExoPrevKeyCd,
	TEXT("ExoWorld 3D block preview QA: warm key light intensity in candelas (default 36)."), ECVF_Cheat);
static float GExoPrevFillCd = 11.0f;
static FAutoConsoleVariableRef CVarExoPrevFillCd(
	TEXT("Exo.UI.PreviewFill"), GExoPrevFillCd,
	TEXT("ExoWorld 3D block preview QA: cool fill light intensity in candelas (default 11)."), ECVF_Cheat);
static float GExoPrevRimCd = 26.0f;
static FAutoConsoleVariableRef CVarExoPrevRimCd(
	TEXT("Exo.UI.PreviewRim"), GExoPrevRimCd,
	TEXT("ExoWorld 3D block preview QA: orange rim light intensity in candelas (default 26)."), ECVF_Cheat);
static float GExoPrevExposure = -3.0f;
static FAutoConsoleVariableRef CVarExoPrevExposure(
	TEXT("Exo.UI.PreviewExposure"), GExoPrevExposure,
	TEXT("ExoWorld 3D block preview QA: manual exposure compensation in EV (default -3)."), ECVF_Cheat);
static float GExoPrevLightDist = 3.6f;
static FAutoConsoleVariableRef CVarExoPrevLightDist(
	TEXT("Exo.UI.PreviewLightDist"), GExoPrevLightDist,
	TEXT("ExoWorld 3D block preview QA: key light distance as a multiple of the block bounding radius (default 3.6)."), ECVF_Cheat);
static float GExoPrevFov = 32.0f;
static FAutoConsoleVariableRef CVarExoPrevFov(
	TEXT("Exo.UI.PreviewFov"), GExoPrevFov,
	TEXT("ExoWorld 3D block preview QA: capture field of view in degrees (default 32)."), ECVF_Cheat);
static float GExoPrevThumbYaw = -22.0f;
static FAutoConsoleVariableRef CVarExoPrevThumbYaw(
	TEXT("Exo.UI.PreviewThumbYaw"), GExoPrevThumbYaw,
	TEXT("ExoWorld 3D block preview QA: thumbnail orbit yaw in degrees (default -22 → 3/4 view)."), ECVF_Cheat);
static float GExoPrevThumbPitch = 20.0f;
static FAutoConsoleVariableRef CVarExoPrevThumbPitch(
	TEXT("Exo.UI.PreviewThumbPitch"), GExoPrevThumbPitch,
	TEXT("ExoWorld 3D block preview QA: thumbnail camera elevation in degrees (default 20)."), ECVF_Cheat);
static int32 GExoPrevLog = 0;
static FAutoConsoleVariableRef CVarExoPrevLog(
	TEXT("Exo.UI.PreviewLog"), GExoPrevLog,
	TEXT("ExoWorld 3D block preview QA: 1 = log capture stats once per second while the preview is running."), ECVF_Cheat);
static int32 GExoPrevRefresh = 0;
static FAutoConsoleVariableRef CVarExoPrevRefresh(
	TEXT("Exo.UI.PreviewRefresh"), GExoPrevRefresh,
	TEXT("ExoWorld 3D block preview QA: set to 1 to re-render all block thumbnails (consumed once)."), ECVF_Cheat);

namespace ExoBlockPreviewPrivate
{
	/** Normalised preview size: the largest mesh half-extent is scaled to this many cm (1 m cube → 100 x 100 x 100 uu). */
	constexpr float GPreviewHalfExtent = 50.0f;
	/** Render targets. */
	constexpr int32 GMainRTNum = 256;
	constexpr int32 GThumbNum = 128;
	/** Base camera azimuth for yaw = 0 (degrees, around +Z). The camera orbits at azimuth = GBaseAzimuthDeg - Yaw. */
	constexpr float GBaseAzimuthDeg = -60.0f;
	/** Stage origin: far below the world (the actor is also flagged scene-capture-only, so the game camera never draws it). */
	const FVector GStageOrigin(0.0, 0.0, -250000.0);
	/** Minimum time between two main captures (~30 Hz). */
	constexpr double GMainCaptureInterval = 1.0 / 30.0;
	/** One thumbnail capture per tick: the capture component's proxy renders its end-of-frame state, so two captures of the
	 *  same component in one frame would overwrite each other. */
	constexpr int32 GThumbsPerTick = 1;
	/** Thumbnail self-healing: a target is validated at least this long (seconds) after its capture was requested. */
	constexpr double GThumbValidateDelay = 0.12;
	constexpr int32 GThumbMaxRetries = 5;
	/** A thumbnail counts as "rendered" when at least this many pixels are brighter than the black background. */
	constexpr int32 GThumbMinBrightPixels = 48;

	FVector SphericalDir(float AzDeg, float ElDeg)
	{
		const float Az = FMath::DegreesToRadians(AzDeg);
		const float El = FMath::DegreesToRadians(ElDeg);
		return FVector(FMath::Cos(El) * FMath::Cos(Az), FMath::Cos(El) * FMath::Sin(Az), FMath::Sin(El));
	}
}

using namespace ExoBlockPreviewPrivate;

// ============================================================================ subsystem lifecycle

UExoBlockPreviewSubsystem* UExoBlockPreviewSubsystem::Get(const UObject* WorldContext)
{
	if (!WorldContext)
	{
		return nullptr;
	}
	const UWorld* World = WorldContext->GetWorld();
	return World ? World->GetSubsystem<UExoBlockPreviewSubsystem>() : nullptr;
}

bool UExoBlockPreviewSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	if (!Super::ShouldCreateSubsystem(Outer))
	{
		return false;
	}
	const UWorld* World = Cast<UWorld>(Outer);
	if (!World)
	{
		return false;
	}
	if (World->WorldType != EWorldType::Game && World->WorldType != EWorldType::PIE)
	{
		return false;
	}
	// Headless commandlets / -nullrhi: no GPU render targets → SExoInventory keeps its 2D/software fallback.
	if (!FApp::CanEverRender())
	{
		return false;
	}
	return true;
}

bool UExoBlockPreviewSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UExoBlockPreviewSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bStageTried = false;
	bStageReady = false;
	bActive = false;
	HotUntil = 0.0;
	bPreloadQueued = false;
	ThumbQueue.Reset();
	ThumbQueued.Reset();
	ThumbDone.Reset();
	ThumbValidated.Reset();
	ThumbFailed.Reset();
	bThumbRefreshing = false;
	ThumbRefreshLeft = 1;
	ThumbPassEndTime = 0.0;
	ThumbValidateQueue.Reset();
	ThumbValidateQueued.Reset();
	ThumbRetries.Reset();
	ThumbCapturedAt.Reset();
	NextValidateTime = 0.0;
	MainBlockId = NAME_None;
	CurrentMeshBlockId = NAME_None;
	bMainDirty = false;
	bMainMeshReady = false;
	bMainNeedsCapture = true;
	MainYaw = 38.0f;
	MainPitch = 22.0f;
	LastCaptureMs = 0.0f;
	MainCaptureCount = 0;
	ThumbSize = GThumbNum;
}

void UExoBlockPreviewSubsystem::Deinitialize()
{
	DestroyStage();
	Super::Deinitialize();
}

bool UExoBlockPreviewSubsystem::IsTickable() const
{
	// FTickableGameObject::IsTickable is polled every frame: ticking only while the inventory keeps the preview hot.
	return !IsTemplate() && bActive && GetWorld() != nullptr;
}

TStatId UExoBlockPreviewSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoBlockPreviewSubsystem, STATGROUP_Tickables);
}

// ============================================================================ stage

UTextureRenderTarget2D* UExoBlockPreviewSubsystem::CreateRenderTarget(int32 Size)
{
	const int32 S = FMath::Clamp(Size, 32, 1024);
	UTextureRenderTarget2D* RT = NewObject<UTextureRenderTarget2D>(this);
	if (!RT)
	{
		return nullptr;
	}
	RT->RenderTargetFormat = RTF_RGBA8;
	RT->ClearColor = FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
	RT->bAutoGenerateMips = false;
	RT->InitAutoFormat(S, S);
	RT->UpdateResourceImmediate(true);
	return RT;
}

void UExoBlockPreviewSubsystem::ConfigureCapture(USceneCaptureComponent2D* Capture) const
{
	if (!Capture)
	{
		return;
	}
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	Capture->bAlwaysPersistRenderingState = true;
	Capture->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
	Capture->CompositeMode = ESceneCaptureCompositeMode::SCCM_Overwrite;
	Capture->ProjectionType = ECameraProjectionMode::Perspective;
	Capture->FOVAngle = MainFovDeg;
	// Render ONLY the preview actor (its mesh + the three studio point lights). Without PRM_UseShowOnlyList the engine
	// ignores ShowOnlyActors (and the capture would render the sky/atmosphere as background).
	Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
	Capture->ShowOnlyActors.Reset();
	if (PreviewActor)
	{
		Capture->ShowOnlyActors.Add(PreviewActor);
	}
	// Lighting-channel mask: the stage lights use channel 1 only, so the world's sun / sky light / skylight (channel 0)
	// cannot blow out the preview regardless of where the stage sits.
	Capture->ViewLightingChannels.bViewChannel0 = false;
	Capture->ViewLightingChannels.bViewChannel1 = true;
	Capture->ViewLightingChannels.bViewChannel2 = false;
	Capture->ViewLightingChannels.bViewChannel3 = false;
	Capture->ViewLightingChannels.bViewChannel4 = false;

	// Studio capture: only the preview mesh + the three studio point lights. No sky/atmosphere/fog/GI/bloom/shadows.
	FEngineShowFlags Flags(ESFIM_Game);
	Flags.SetPostProcessing(true);
	Flags.SetAntiAliasing(true);
	Flags.SetTemporalAA(false);
	Flags.SetEyeAdaptation(false);
	Flags.SetBloom(false);
	Flags.SetMotionBlur(false);
	Flags.SetLensFlares(false);
	Flags.SetAmbientOcclusion(false);
	Flags.SetScreenSpaceAO(false);
	Flags.SetDistanceFieldAO(false);
	Flags.SetGlobalIllumination(false);
	Flags.SetLumenGlobalIllumination(false);
	Flags.SetLumenReflections(false);
	Flags.SetScreenSpaceReflections(false);
	Flags.SetReflectionEnvironment(false);
	Flags.SetDynamicShadows(false);
	Flags.SetContactShadows(false);
	Flags.SetAtmosphere(false);
	Flags.SetFog(false);
	Flags.SetCloud(false);
	Flags.SetVolumetricFog(false);
	Flags.SetSkyLighting(false);
	Flags.SetLandscape(false);
	Flags.SetInstancedFoliage(false);
	Flags.SetInstancedGrass(false);
	Flags.SetDecals(false);
	Flags.SetParticles(false);
	Flags.SetTranslucency(true);
	Flags.SetSeparateTranslucency(false);
	Flags.SetStaticMeshes(true);
	Flags.SetLighting(true);
	Flags.SetDeferredLighting(true);
	Flags.SetIndirectLightingCache(false);
	Flags.SetSpecular(true);
	Capture->ShowFlags = Flags;
	// UE 5.5+: the capture component rebuilds its show flags from ShowFlagSettings on registration — feed the same set
	// through the official setter so the flags survive OnRegister (no atmosphere/sky/fog background, studio lights only).
	{
		TArray<FEngineShowFlagsSetting> Settings;
		auto AddFlag = [&Settings](const TCHAR* Name, bool bEnabled)
		{
			FEngineShowFlagsSetting S;
			S.ShowFlagName = Name;
			S.Enabled = bEnabled;
			Settings.Add(S);
		};
		AddFlag(TEXT("PostProcessing"), true);
		AddFlag(TEXT("AntiAliasing"), true);
		AddFlag(TEXT("TemporalAA"), false);
		AddFlag(TEXT("EyeAdaptation"), false);
		AddFlag(TEXT("Bloom"), false);
		AddFlag(TEXT("MotionBlur"), false);
		AddFlag(TEXT("AmbientOcclusion"), false);
		AddFlag(TEXT("ScreenSpaceAO"), false);
		AddFlag(TEXT("DistanceFieldAO"), false);
		AddFlag(TEXT("GlobalIllumination"), false);
		AddFlag(TEXT("LumenGlobalIllumination"), false);
		AddFlag(TEXT("LumenReflections"), false);
		AddFlag(TEXT("ScreenSpaceReflections"), false);
		AddFlag(TEXT("ReflectionEnvironment"), false);
		AddFlag(TEXT("DynamicShadows"), false);
		AddFlag(TEXT("ContactShadows"), false);
		AddFlag(TEXT("Atmosphere"), false);
		AddFlag(TEXT("Fog"), false);
		AddFlag(TEXT("Cloud"), false);
		AddFlag(TEXT("VolumetricFog"), false);
		AddFlag(TEXT("SkyLighting"), false);
		AddFlag(TEXT("Landscape"), false);
		AddFlag(TEXT("InstancedFoliage"), false);
		AddFlag(TEXT("InstancedGrass"), false);
		AddFlag(TEXT("Decals"), false);
		AddFlag(TEXT("Particles"), false);
		AddFlag(TEXT("Translucency"), true);
		AddFlag(TEXT("SeparateTranslucency"), false);
		AddFlag(TEXT("StaticMeshes"), true);
		AddFlag(TEXT("Lighting"), true);
		AddFlag(TEXT("DeferredLighting"), true);
		AddFlag(TEXT("IndirectLightingCache"), false);
		AddFlag(TEXT("Specular"), true);
		Capture->SetShowFlagSettings(Settings);
	}

	FPostProcessSettings& PP = Capture->PostProcessSettings;
	PP = FPostProcessSettings();
	PP.bOverride_AutoExposureMethod = true;
	PP.AutoExposureMethod = AEM_Manual;
	PP.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	PP.AutoExposureApplyPhysicalCameraExposure = false;
	PP.bOverride_AutoExposureBias = true;
	PP.AutoExposureBias = TuneExposure;
	PP.bOverride_BloomIntensity = true;
	PP.BloomIntensity = 0.0f;
	PP.bOverride_VignetteIntensity = true;
	PP.VignetteIntensity = 0.0f;
	PP.bOverride_MotionBlurAmount = true;
	PP.MotionBlurAmount = 0.0f;
	PP.bOverride_SceneFringeIntensity = true;
	PP.SceneFringeIntensity = 0.0f;
	PP.bOverride_FilmGrainIntensity = true;
	PP.FilmGrainIntensity = 0.0f;
	PP.bOverride_AmbientOcclusionIntensity = true;
	PP.AmbientOcclusionIntensity = 0.0f;
	PP.bOverride_LensFlareIntensity = true;
	PP.LensFlareIntensity = 0.0f;
	PP.bOverride_DynamicGlobalIlluminationMethod = true;
	PP.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::None;
	PP.bOverride_ReflectionMethod = true;
	PP.ReflectionMethod = EReflectionMethod::None;
	Capture->PostProcessBlendWeight = 1.0f;
}

bool UExoBlockPreviewSubsystem::EnsureStage()
{
	if (bStageReady)
	{
		return true;
	}
	if (bStageTried)
	{
		return false;
	}
	bStageTried = true;

	UWorld* World = GetWorld();
	const bool bNetDedicated = World && World->GetNetMode() == NM_DedicatedServer;
	if (!World || !FApp::CanEverRender() || World->Scene == nullptr || bNetDedicated)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoBlockPreview: disabled (no render scene / headless / dedicated server) — 2D fallback stays active."));
		return false;
	}
	ExoBlocks::EnsureInit();
	UpdateTunables();

	const FVector StageOrigin = GStageOrigin;
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags |= RF_Transient;
	PreviewActor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(StageOrigin), Params);
	if (!PreviewActor)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoBlockPreview: failed to spawn the preview stage actor."));
		return false;
	}
	PreviewActor->SetActorEnableCollision(false);
	PreviewActor->SetCanBeDamaged(false);

	RootComp = NewObject<USceneComponent>(PreviewActor, TEXT("ExoBlockPreviewRoot"));
	RootComp->SetMobility(EComponentMobility::Movable);
	PreviewActor->SetRootComponent(RootComp);
	PreviewActor->AddInstanceComponent(RootComp);
	RootComp->RegisterComponent();

	MeshComp = NewObject<UStaticMeshComponent>(PreviewActor, TEXT("ExoBlockPreviewMesh"));
	MeshComp->SetMobility(EComponentMobility::Movable);
	MeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	MeshComp->SetGenerateOverlapEvents(false);
	MeshComp->SetCanEverAffectNavigation(false);
	MeshComp->SetCastShadow(false);
	MeshComp->bAffectDynamicIndirectLighting = false;
	MeshComp->bAffectDistanceFieldLighting = false;
	MeshComp->bVisibleInReflectionCaptures = false;
	MeshComp->bVisibleInRayTracing = false;
	// The stage is 2.5 km below the world AND capture-only: the game camera can never draw the preview mesh.
	MeshComp->bVisibleInSceneCaptureOnly = true;
	MeshComp->SetReceivesDecals(false);
	PreviewActor->AddInstanceComponent(MeshComp);
	MeshComp->RegisterComponent();
	MeshComp->AttachToComponent(RootComp, FAttachmentTransformRules::KeepRelativeTransform);

	auto MakeLight = [this](const TCHAR* Name, const FLinearColor& Color) -> UPointLightComponent*
	{
		UPointLightComponent* L = NewObject<UPointLightComponent>(PreviewActor, Name);
		L->SetMobility(EComponentMobility::Movable);
		L->SetIntensityUnits(ELightUnits::Candelas);
		L->Intensity = 1.0f;
		L->SetLightColor(Color);
		L->AttenuationRadius = 1000.0f;
		L->SourceRadius = 4.0f;
		L->bUseInverseSquaredFalloff = true;
		L->CastShadows = false;
		L->SetCastShadows(false);
		L->bAffectsWorld = true;
		// View light masking: studio lights only affect views that enable channel 1 (the two preview captures below), so
		// the world's sun / sky light / skylight (view channel 0 only) never light the stage. The primitive lighting
		// channel stays 0 (default) so the lights match the preview mesh.
		L->ViewLightingChannels.bViewChannel0 = false;
		L->ViewLightingChannels.bViewChannel1 = true;
		L->ViewLightingChannels.bViewChannel2 = false;
		L->ViewLightingChannels.bViewChannel3 = false;
		L->ViewLightingChannels.bViewChannel4 = false;
		PreviewActor->AddInstanceComponent(L);
		L->RegisterComponent();
		L->AttachToComponent(RootComp, FAttachmentTransformRules::KeepRelativeTransform);
		return L;
	};
	KeyLight = MakeLight(TEXT("ExoBlockPreviewKey"), FLinearColor(1.0f, 0.96f, 0.90f));   // warm-white key
	FillLight = MakeLight(TEXT("ExoBlockPreviewFill"), FLinearColor(0.72f, 0.84f, 1.0f));  // cool dim fill
	RimLight = MakeLight(TEXT("ExoBlockPreviewRim"), FLinearColor(1.0f, 0.64f, 0.34f));    // orange rim / back light

	MainRT = CreateRenderTarget(GMainRTNum);
	if (!MainRT)
	{
		DestroyStage();
		return false;
	}
	// Pre-create every thumbnail render target now (32 x 128x128 RGBA8 = 2 MB): capture targets that already exist and
	// have been initialised a frame earlier render reliably on their first capture.
	for (const FExoBlockDef& B : ExoBlocks::All())
	{
		if (UTextureRenderTarget2D* T = CreateRenderTarget(ThumbSize))
		{
			Thumbs.Add(B.Id, T);
		}
	}
	ThumbDone.Reset();
	ThumbValidated.Reset();
	ThumbQueued.Reset();
	ThumbFailed.Reset();
	ThumbQueue.Reset();
	bThumbRefreshing = false;
	ThumbRefreshLeft = 1;
	ThumbPassEndTime = 0.0;
	bPreloadQueued = false;
	ThumbValidateQueue.Reset();
	ThumbValidateQueued.Reset();
	ThumbRetries.Reset();
	ThumbCapturedAt.Reset();
	NextValidateTime = 0.0;

	auto MakeCapture = [this](const TCHAR* Name) -> USceneCaptureComponent2D*
	{
		USceneCaptureComponent2D* C = NewObject<USceneCaptureComponent2D>(PreviewActor, Name);
		C->SetMobility(EComponentMobility::Movable);
		PreviewActor->AddInstanceComponent(C);
		C->RegisterComponent();
		C->AttachToComponent(RootComp, FAttachmentTransformRules::KeepRelativeTransform);
		// Apply the capture configuration AFTER registration as well so nothing OnRegister does can undo it.
		ConfigureCapture(C);
		return C;
	};
	CaptureMainComp = MakeCapture(TEXT("ExoBlockPreviewCaptureMain"));
	CaptureThumbComp = MakeCapture(TEXT("ExoBlockPreviewCaptureThumb"));
	if (!CaptureMainComp || !CaptureThumbComp)
	{
		DestroyStage();
		return false;
	}
	CaptureMainComp->TextureTarget = MainRT;

	PlaceLightsForRadius(GPreviewHalfExtent * 1.4f);
	bStageReady = true;
	UE_LOG(LogExoWorld, Log, TEXT("ExoBlockPreview: stage ready at (%.0f, %.0f, %.0f) - main RT %dx%d, thumb RT %dx%d, FOV %.0f, key/fill/rim %.0f/%.0f/%.0f cd."),
		StageOrigin.X, StageOrigin.Y, StageOrigin.Z, MainRT->SizeX, MainRT->SizeY, ThumbSize, ThumbSize, MainFovDeg, TuneKeyCd, TuneFillCd, TuneRimCd);
	return true;
}

void UExoBlockPreviewSubsystem::DestroyStage()
{
	if (PreviewActor && IsValid(PreviewActor))
	{
		PreviewActor->Destroy();
	}
	PreviewActor = nullptr;
	RootComp = nullptr;
	MeshComp = nullptr;
	CaptureMainComp = nullptr;
	CaptureThumbComp = nullptr;
	KeyLight = nullptr;
	FillLight = nullptr;
	RimLight = nullptr;
	MainRT = nullptr;
	Thumbs.Reset();
	MeshCache.Reset();
	ThumbQueue.Reset();
	ThumbQueued.Reset();
	ThumbDone.Reset();
	ThumbValidated.Reset();
	ThumbFailed.Reset();
	bThumbRefreshing = false;
	ThumbPassEndTime = 0.0;
	bPreloadQueued = false;
	ThumbRefreshLeft = 1;
	ThumbValidateQueue.Reset();
	ThumbValidateQueued.Reset();
	ThumbRetries.Reset();
	ThumbCapturedAt.Reset();
	NextValidateTime = 0.0;
	CurrentMeshBlockId = NAME_None;
	bStageReady = false;
	bActive = false;
	HotUntil = 0.0;
}

// ============================================================================ mesh / camera / lights

UStaticMesh* UExoBlockPreviewSubsystem::LoadBlockMesh(const FExoBlockDef& Def)
{
	if (Def.MeshCompletePath.IsEmpty())
	{
		return nullptr;
	}
	if (TObjectPtr<UStaticMesh>* Found = MeshCache.Find(Def.Id))
	{
		return *Found;
	}
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, *Def.MeshCompletePath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Mesh)
	{
		// Fallback for callers that stored a package path without the ".ObjectName" suffix.
		FString Pkg = Def.MeshCompletePath;
		int32 Dot = INDEX_NONE;
		if (Pkg.FindLastChar(TEXT('.'), Dot))
		{
			Pkg = Pkg.Left(Dot);
		}
		const FString Leaf = FPaths::GetCleanFilename(Pkg);
		Mesh = LoadObject<UStaticMesh>(nullptr, *FString::Printf(TEXT("%s.%s"), *Pkg, *Leaf), nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
	if (Mesh)
	{
		MeshCache.Add(Def.Id, Mesh);
	}
	else
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoBlockPreview: mesh '%s' for block '%s' could not be loaded."), *Def.MeshCompletePath, *Def.Id.ToString());
	}
	return Mesh;
}

bool UExoBlockPreviewSubsystem::AssignMesh(FName BlockId)
{
	if (!bStageReady || !MeshComp)
	{
		return false;
	}
	const FExoBlockDef* Def = ExoBlocks::Find(BlockId);
	if (!Def)
	{
		return false;
	}
	UStaticMesh* Mesh = LoadBlockMesh(*Def);
	if (!Mesh)
	{
		return false;
	}
	const FBox Box = Mesh->GetBounds().GetBox();
	FVector Center = Box.GetCenter();
	FVector Extent = Box.GetExtent();
	double MaxExt = FMath::Max3(Extent.X, Extent.Y, Extent.Z);
	if (!(MaxExt > 1.0))
	{
		Center = FVector::ZeroVector;
		Extent = FVector(50.0, 50.0, 50.0);
		MaxExt = 50.0;
	}
	const float Scale = GPreviewHalfExtent / static_cast<float>(MaxExt);
	const float SphereRadius = static_cast<float>(Extent.Size() * Scale);

	MeshComp->SetStaticMesh(Mesh);
	MeshComp->SetRelativeLocation(-Center * Scale);
	MeshComp->SetRelativeRotation(FRotator::ZeroRotator);
	MeshComp->SetRelativeScale3D(FVector(Scale));
	CurrentMeshBlockId = BlockId;
	CurrentRadius = FMath::Clamp(SphereRadius, 30.0f, 140.0f);
	PlaceLightsForRadius(CurrentRadius);
	return true;
}

void UExoBlockPreviewSubsystem::PlaceLightsForRadius(float Radius)
{
	const float R = FMath::Clamp(Radius, 30.0f, 140.0f);
	// Brightness is normalised by the bounding-sphere radius so small slabs and big turbines get the same exposure.
	const float Norm = R / GPreviewHalfExtent;
	auto Place = [R, Norm](UPointLightComponent* L, float AzDeg, float ElDeg, float DistFactor, float Cd)
	{
		if (!L)
		{
			return;
		}
		L->SetRelativeLocation(SphericalDir(AzDeg, ElDeg) * (R * DistFactor));
		L->SetIntensity(FMath::Max(0.0f, Cd) * Norm * Norm);
	};
	// Fixed studio rig around the stage (camera orbits the block, lights stay put → natural turntable lighting).
	// Key sits on the default camera side, fill on the opposite front side, rim behind → every orbit angle stays readable.
	Place(KeyLight, -100.0f, 42.0f, TuneKeyRadiusFactor, TuneKeyCd);
	Place(FillLight, -12.0f, 8.0f, 4.2f, TuneFillCd);
	Place(RimLight, 72.0f, 38.0f, 3.8f, TuneRimCd);
	const float Atten = FMath::Max(400.0f, R * TuneLightRadiusScale);
	if (KeyLight) { KeyLight->SetAttenuationRadius(Atten); }
	if (FillLight) { FillLight->SetAttenuationRadius(Atten); }
	if (RimLight) { RimLight->SetAttenuationRadius(Atten); }
}

void UExoBlockPreviewSubsystem::ComputeCameraTransform(float YawDeg, float PitchDeg, float Radius, FVector& OutLoc, FRotator& OutRot) const
{
	const float AzDeg = GBaseAzimuthDeg - YawDeg;
	const float ElDeg = FMath::Clamp(PitchDeg, -75.0f, 75.0f);
	const float HalfFovRad = FMath::DegreesToRadians(FMath::Clamp(MainFovDeg, 15.0f, 60.0f) * 0.5f);
	const float Dist = FMath::Max(90.0f, Radius / FMath::Max(0.05f, FMath::Sin(HalfFovRad)) * 0.97f);
	OutLoc = SphericalDir(AzDeg, ElDeg) * Dist;
	OutRot = (-OutLoc).Rotation();
}

void UExoBlockPreviewSubsystem::UpdateTunables()
{
	bool bLightsDirty = false;
	bool bPPDirty = false;
	const float NewKey = FMath::Max(0.0f, GExoPrevKeyCd);
	const float NewFill = FMath::Max(0.0f, GExoPrevFillCd);
	const float NewRim = FMath::Max(0.0f, GExoPrevRimCd);
	const float NewDist = FMath::Clamp(GExoPrevLightDist, 1.5f, 8.0f);
	const float NewExp = GExoPrevExposure;
	if (NewKey != TuneKeyCd) { TuneKeyCd = NewKey; bLightsDirty = true; }
	if (NewFill != TuneFillCd) { TuneFillCd = NewFill; bLightsDirty = true; }
	if (NewRim != TuneRimCd) { TuneRimCd = NewRim; bLightsDirty = true; }
	if (NewDist != TuneKeyRadiusFactor) { TuneKeyRadiusFactor = NewDist; bLightsDirty = true; }
	if (NewExp != TuneExposure) { TuneExposure = NewExp; bPPDirty = true; }
	const float NewFov = FMath::Clamp(GExoPrevFov, 15.0f, 60.0f);
	if (NewFov != MainFovDeg)
	{
		MainFovDeg = NewFov;
		if (CaptureMainComp) { CaptureMainComp->FOVAngle = NewFov; }
		if (CaptureThumbComp) { CaptureThumbComp->FOVAngle = NewFov; }
	}
	if (!bStageReady)
	{
		return;
	}
	if (bLightsDirty)
	{
		PlaceLightsForRadius(CurrentRadius);
	}
	if (bPPDirty)
	{
		if (CaptureMainComp) { CaptureMainComp->PostProcessSettings.AutoExposureBias = TuneExposure; }
		if (CaptureThumbComp) { CaptureThumbComp->PostProcessSettings.AutoExposureBias = TuneExposure; }
	}
}

// ============================================================================ public API

void UExoBlockPreviewSubsystem::SetActive(bool bInActive)
{
	const double Now = FPlatformTime::Seconds();
	if (!bInActive)
	{
		bActive = false;
		return;
	}
	if (!bStageReady && !EnsureStage())
	{
		return;
	}
	bActive = true;
	HotUntil = Now + 0.75;
	ExoBlocks::EnsureInit();
	if (!bPreloadQueued)
	{
		// One-time background preload of every registry block's thumbnail (visible rows are queued in front, see
		// GetBlockThumbnail) so scrolling the block list is instant afterwards.
		bPreloadQueued = true;
		for (const FExoBlockDef& B : ExoBlocks::All())
		{
			EnqueueThumb(B.Id, false);
		}
	}
}

bool UExoBlockPreviewSubsystem::SetMainBlock(FName BlockId)
{
	if (!bStageReady && !EnsureStage())
	{
		return false;
	}
	ExoBlocks::EnsureInit();
	const FExoBlockDef* Def = BlockId.IsNone() ? nullptr : ExoBlocks::Find(BlockId);
	if (!Def || Def->MeshCompletePath.IsEmpty())
	{
		return false;
	}
	if (MainBlockId != BlockId)
	{
		MainBlockId = BlockId;
		bMainDirty = true;
	}
	return true;
}

void UExoBlockPreviewSubsystem::SetMainSpin(float YawDeg, float PitchDeg)
{
	const float NewYaw = FRotator::NormalizeAxis(YawDeg);
	const float NewPitch = FMath::Clamp(PitchDeg, -75.0f, 75.0f);
	MainYaw = NewYaw;
	MainPitch = NewPitch;
}

UTexture* UExoBlockPreviewSubsystem::GetMainPreviewTexture() const
{
	return MainRT;
}

int32 UExoBlockPreviewSubsystem::GetMainPreviewSize() const
{
	return MainRT != nullptr ? MainRT->SizeX : GMainRTNum;
}

void UExoBlockPreviewSubsystem::EnqueueThumb(FName BlockId, bool bFront)
{
	if (BlockId.IsNone() || ThumbFailed.Contains(BlockId) || ThumbQueued.Contains(BlockId) || !Thumbs.Contains(BlockId))
	{
		return;
	}
	if (!bThumbRefreshing && ThumbDone.Contains(BlockId))
	{
		return;
	}
	if (!bStageReady)
	{
		return;
	}
	if (bFront)
	{
		ThumbQueue.Insert(BlockId, 0);
	}
	else
	{
		ThumbQueue.Add(BlockId);
	}
	ThumbQueued.Add(BlockId);
}

UTexture* UExoBlockPreviewSubsystem::GetBlockThumbnail(FName BlockId)
{
	// Only thumbnails whose read-back confirmed a non-empty image are handed out; until then (and whenever the 3D stage
	// is unavailable) the row keeps drawing the 2D atlas icon.
	if (ThumbValidated.Contains(BlockId))
	{
		if (TObjectPtr<UTextureRenderTarget2D>* Found = Thumbs.Find(BlockId))
		{
			return *Found;
		}
		return nullptr;
	}
	if (BlockId.IsNone() || ThumbFailed.Contains(BlockId))
	{
		return nullptr;
	}
	if (!bStageReady && !EnsureStage())
	{
		return nullptr;
	}
	ExoBlocks::EnsureInit();
	if (!ThumbQueued.Contains(BlockId) && !ThumbDone.Contains(BlockId))
	{
		const FExoBlockDef* Def = ExoBlocks::Find(BlockId);
		if (!Def || Def->MeshCompletePath.IsEmpty())
		{
			ThumbFailed.Add(BlockId);
			return nullptr;
		}
		EnqueueThumb(BlockId, true); // visible rows jump the preload queue
	}
	return nullptr;
}

UTexture* UExoBlockPreviewSubsystem::FindBlockThumbnail(FName BlockId) const
{
	if (!ThumbValidated.Contains(BlockId))
	{
		return nullptr;
	}
	if (const TObjectPtr<UTextureRenderTarget2D>* Found = Thumbs.Find(BlockId))
	{
		return *Found;
	}
	return nullptr;
}

// ============================================================================ per-frame work

void UExoBlockPreviewSubsystem::Tick(float DeltaTime)
{
	if (!bStageReady)
	{
		bActive = false;
		return;
	}
	const double Now = FPlatformTime::Seconds();
	if (!bActive || Now > HotUntil)
	{
		// The inventory stopped painting the Build tab (closed / switched tab / lost focus): stop all captures.
		bActive = false;
		return;
	}
	UpdateTunables();

	// QA hook: re-render every thumbnail (the automatic second pass below does the same ~1.2 s after the first pass).
	if (GExoPrevRefresh != 0)
	{
		GExoPrevRefresh = 0;
		StartThumbRefresh();
	}

	// 1) Thumbnails first: they temporarily assign their mesh to the shared mesh component (one per tick).
	if (ThumbQueue.Num() > 0)
	{
		ThumbPassEndTime = 0.0;
		ProcessThumbQueue(Now);
		if (ThumbQueue.Num() == 0)
		{
			bThumbRefreshing = false;
		}
	}
	else if (bThumbRefreshing)
	{
		bThumbRefreshing = false;
	}

	// 1b) Automatic second pass: ~1.2 s after the queue drains, every thumbnail is rendered again into its cached
	// render target (the very first captures after the stage spawn can race asset/shader readiness and come out black;
	// the refresh fixes them without ever hiding the first-pass thumbnails — the RT simply updates in place).
	if (ThumbQueue.Num() == 0 && !bThumbRefreshing && ThumbRefreshLeft > 0)
	{
		if (ThumbPassEndTime <= 0.0)
		{
			ThumbPassEndTime = Now;
		}
		else if (Now - ThumbPassEndTime >= 1.2)
		{
			--ThumbRefreshLeft;
			ThumbPassEndTime = 0.0;
			StartThumbRefresh();
		}
	}

	// 1c) Thumbnail self-healing: read back captures (one per tick, at least 0.12 s after the capture was requested) and
	// re-capture any target that came out empty (black) — e.g. a capture that raced mesh/shader readiness.
	if (ThumbValidateQueue.Num() > 0 && Now >= NextValidateTime)
	{
		const double CapturedAt = ThumbCapturedAt.FindRef(ThumbValidateQueue[0]);
		if (Now - CapturedAt >= GThumbValidateDelay)
		{
			const FName Id = ThumbValidateQueue[0];
			ThumbValidateQueue.RemoveAt(0);
			ThumbValidateQueued.Remove(Id);
			NextValidateTime = Now + 0.02;
			ValidateThumb(Id);
		}
	}

	// 2) Main preview: (re)assign its mesh when the selection changed or after a thumbnail swapped the mesh.
	if (!MainBlockId.IsNone())
	{
		if (bMainDirty)
		{
			bMainDirty = false;
			bMainMeshReady = AssignMesh(MainBlockId);
			if (!bMainMeshReady)
			{
				CurrentMeshBlockId = NAME_None;
				if (MeshComp) { MeshComp->SetStaticMesh(nullptr); }
			}
			bMainNeedsCapture = bMainMeshReady;
		}
		else if (bMainMeshReady && CurrentMeshBlockId != MainBlockId)
		{
			bMainMeshReady = AssignMesh(MainBlockId);
			bMainNeedsCapture = bMainMeshReady;
		}
	}

	// 3) Main capture (~30 Hz, immediate when the block changed).
	CaptureMain(Now);

	if (GExoPrevLog != 0 && Now - LastLogTime >= 1.0)
	{
		LastLogTime = Now;
		UE_LOG(LogExoWorld, Log, TEXT("ExoBlockPreview: main=%s yaw=%.0f pitch=%.0f ready=%d captures=%d thumbs=%d pending=%d lastCap=%.2f ms."),
			*MainBlockId.ToString(), MainYaw, MainPitch, bMainMeshReady ? 1 : 0, MainCaptureCount, ThumbValidated.Num(), ThumbQueue.Num(), LastCaptureMs);
	}
}

/** Queues every registry block for a thumbnail re-render into its cached render target (second pass / QA refresh). */
void UExoBlockPreviewSubsystem::StartThumbRefresh()
{
	if (!bStageReady)
	{
		return;
	}
	ThumbQueue.Reset();
	ThumbQueued.Reset();
	ThumbFailed.Reset();
	ThumbRetries.Reset(); // every pass gets a fresh self-healing retry budget
	bThumbRefreshing = true;
	for (const FExoBlockDef& B : ExoBlocks::All())
	{
		if (Thumbs.Contains(B.Id) && !ThumbQueued.Contains(B.Id))
		{
			ThumbQueue.Add(B.Id);
			ThumbQueued.Add(B.Id);
		}
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoBlockPreview: thumbnail refresh queued (%d blocks)."), ThumbQueue.Num());
}

void UExoBlockPreviewSubsystem::ProcessThumbQueue(double Now)
{
	if (!CaptureThumbComp || !MeshComp)
	{
		return;
	}
	int32 Done = 0;
	while (Done < GThumbsPerTick && ThumbQueue.Num() > 0)
	{
		const FName Id = ThumbQueue[0];
		ThumbQueue.RemoveAt(0);
		ThumbQueued.Remove(Id);
		if (ThumbFailed.Contains(Id) || (!bThumbRefreshing && ThumbDone.Contains(Id)))
		{
			continue;
		}
		const FExoBlockDef* Def = ExoBlocks::Find(Id);
		TObjectPtr<UTextureRenderTarget2D>* RTPtr = Thumbs.Find(Id);
		if (!Def || Def->MeshCompletePath.IsEmpty() || !RTPtr || !*RTPtr)
		{
			ThumbFailed.Add(Id);
			continue;
		}
		if (!AssignMesh(Id))
		{
			ThumbFailed.Add(Id);
			continue;
		}
		USceneCaptureComponent2D* ThumbCap = CaptureThumbComp.Get();
		FVector CamLoc;
		FRotator CamRot;
		ComputeCameraTransform(GExoPrevThumbYaw, GExoPrevThumbPitch, CurrentRadius, CamLoc, CamRot);
		ThumbCap->SetRelativeLocation(CamLoc);
		ThumbCap->SetRelativeRotation(CamRot);
		ThumbCap->FOVAngle = MainFovDeg;
		ThumbCap->TextureTarget = *RTPtr;
		const double T0 = FPlatformTime::Seconds();
		ThumbCap->CaptureScene();
		LastCaptureMs = static_cast<float>((FPlatformTime::Seconds() - T0) * 1000.0);
		ThumbDone.Add(Id);
		++Done;
		ThumbCapturedAt.Add(Id, Now);
		if (!ThumbValidateQueued.Contains(Id))
		{
			ThumbValidateQueued.Add(Id);
			ThumbValidateQueue.Add(Id);
		}
		if (GExoPrevLog != 0)
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoBlockPreview: thumb '%s' mesh='%s' radius=%.1f cam=(%.0f, %.0f, %.0f) rt=%dx%d pending=%d."),
				*Id.ToString(), *FPaths::GetCleanFilename(Def->MeshCompletePath), CurrentRadius, CamLoc.X, CamLoc.Y, CamLoc.Z,
				(*RTPtr)->SizeX, (*RTPtr)->SizeY, ThumbQueue.Num());
		}
		UE_LOG(LogExoWorld, Verbose, TEXT("ExoBlockPreview: thumbnail '%s' rendered (%.2f ms, %d done, %d pending)."), *Id.ToString(), LastCaptureMs, ThumbDone.Num(), ThumbQueue.Num());
	}
}

/**
 * Reads a thumbnail render target back and checks that it contains something brighter than the black background.
 * An empty result (all black, e.g. a capture that raced proxy/shader readiness or a broken target resource) gets a
 * fresh render target and is queued for another capture (up to GThumbMaxRetries times).
 */
void UExoBlockPreviewSubsystem::ValidateThumb(FName BlockId)
{
	TObjectPtr<UTextureRenderTarget2D>* RTPtr = Thumbs.Find(BlockId);
	if (!RTPtr || !*RTPtr || !bStageReady)
	{
		return;
	}
	FTextureRenderTargetResource* Res = (*RTPtr)->GameThread_GetRenderTargetResource();
	if (!Res)
	{
		return;
	}
	TArray<FColor> Pixels;
	if (!Res->ReadPixels(Pixels) || Pixels.Num() == 0)
	{
		return;
	}
	int32 Bright = 0;
	for (const FColor& P : Pixels)
	{
		if (FMath::Max3(P.R, P.G, P.B) > 28)
		{
			if (++Bright >= GThumbMinBrightPixels)
			{
				break;
			}
		}
	}
	if (Bright >= GThumbMinBrightPixels)
	{
		ThumbRetries.Remove(BlockId);
		ThumbValidated.Add(BlockId); // rows may now draw this render target instead of the 2D icon
		return;
	}
	int32& Retries = ThumbRetries.FindOrAdd(BlockId);
	if (Retries >= GThumbMaxRetries || !Thumbs.Contains(BlockId))
	{
		return;
	}
	++Retries;
	UE_LOG(LogExoWorld, Log, TEXT("ExoBlockPreview: thumbnail '%s' came out empty (try %d/%d) - re-capturing%s."),
		*BlockId.ToString(), Retries, GThumbMaxRetries, ThumbValidated.Contains(BlockId) ? TEXT(" (keeps the previous image until then)") : TEXT(" into a fresh target"));
	// A never-validated thumbnail gets a fresh render target (heals a bad target resource); an already validated one
	// keeps its previous good image and just captures again into the same target.
	if (!ThumbValidated.Contains(BlockId))
	{
		if (UTextureRenderTarget2D* NewRT = CreateRenderTarget(ThumbSize))
		{
			*RTPtr = NewRT;
		}
	}
	// A fresh capture for this id: force the done-check bypass, queue it in front and let the pass bookkeeping run.
	bThumbRefreshing = true;
	ThumbPassEndTime = 0.0;
	if (!ThumbQueued.Contains(BlockId))
	{
		ThumbQueue.Insert(BlockId, 0);
		ThumbQueued.Add(BlockId);
	}
}

void UExoBlockPreviewSubsystem::CaptureMain(double Now)
{
	USceneCaptureComponent2D* Cap = CaptureMainComp.Get();
	if (!Cap || !MainRT || !bMainMeshReady || CurrentMeshBlockId != MainBlockId)
	{
		return;
	}
	if (!bMainNeedsCapture && (Now - LastMainCaptureTime) < GMainCaptureInterval)
	{
		return;
	}
	FVector CamLoc;
	FRotator CamRot;
	ComputeCameraTransform(MainYaw, MainPitch, CurrentRadius, CamLoc, CamRot);
	Cap->SetRelativeLocation(CamLoc);
	Cap->SetRelativeRotation(CamRot);
	Cap->FOVAngle = MainFovDeg;
	Cap->TextureTarget = MainRT;
	const double T0 = FPlatformTime::Seconds();
	Cap->CaptureScene();
	LastCaptureMs = static_cast<float>((FPlatformTime::Seconds() - T0) * 1000.0);
	LastMainCaptureTime = Now;
	bMainNeedsCapture = false;
	++MainCaptureCount;
}
