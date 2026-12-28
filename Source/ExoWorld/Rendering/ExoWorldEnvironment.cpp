#include "Rendering/ExoWorldEnvironment.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Engine.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/GameViewportClient.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/SkyLight.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "TimerManager.h"
#include "UnrealClient.h"
#include "Core/ExoLog.h"
#include "Water/ExoWaterAtmosphere.h"
#include "Water/ExoWaterAudio.h"
#include "Water/ExoWaterRenderer.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"

namespace
{
	FActorSpawnParameters MakeEnvSpawnParams()
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bNoFail = true;
		return Params;
	}

	FString GetCVarText(const TCHAR* Name)
	{
		if (const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			return CVar->GetString();
		}
		return TEXT("<unset>");
	}

	// Debug/test hooks for the underwater visual (0 = off). ForceUnderwaterCm simulates a camera submerged by N cm;
	// with Pulse = 1 the force is released after 60 s of world time so the restore-to-baseline path can be verified.
	TAutoConsoleVariable<float> CVarDebugUnderwaterCm(
		TEXT("Exo.Water.DebugUnderwaterCm"),
		0.0f,
		TEXT("Debug: force the underwater visual as if the camera were N cm below the surface (0 = off)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarDebugUnderwaterPulse(
		TEXT("Exo.Water.DebugUnderwaterPulse"),
		0,
		TEXT("Debug: with Exo.Water.DebugUnderwaterCm > 0, release the force after 60 s of world time."),
		ECVF_Default);
}

AExoWorldEnvironment::AExoWorldEnvironment()
{
	// Ticks every frame for the underwater blend (cheap: one water query + a few lerps; early-outs when dry).
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickInterval = 0.0f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
}

AExoWorldEnvironment* AExoWorldEnvironment::EnsureForWorld(UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}

	// Nothing to light on a dedicated server.
	if (World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}

	for (TActorIterator<AExoWorldEnvironment> It(World); It; ++It)
	{
		return *It;
	}

	FActorSpawnParameters Params = MakeEnvSpawnParams();
	AExoWorldEnvironment* Env = World->SpawnActor<AExoWorldEnvironment>(AExoWorldEnvironment::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Env)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: spawned lighting rig for world %s (net mode %d)."), *World->GetName(), static_cast<int32>(World->GetNetMode()));
	}
	else
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWorldEnvironment: failed to spawn lighting rig for world %s."), *World->GetName());
	}
	return Env;
}

void AExoWorldEnvironment::BeginPlay()
{
	Super::BeginPlay();
	BuildEnvironment();

	// One-shot render-state diagnostic once the window, sky capture and streaming have settled.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimer(
			RenderStateLogTimer,
			FTimerDelegate::CreateUObject(this, &AExoWorldEnvironment::LogRenderState),
			3.0f,
			false);

		// Stage 3 water visuals (Agent A4): the environment owns the lifetime of the water renderer and the
		// lake/waterfall mist actor. Both are local-only, visual-only (null on dedicated servers / null RHI).
		AExoWaterWorldActor::EnsureForWorld(World);
		AExoWaterAtmosphere::EnsureForWorld(World);
	}
}

void AExoWorldEnvironment::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	UpdateUnderwater(DeltaSeconds);
}

// ===========================================================================
// Underwater visual (Stage 3, Agent A4) - see WATER_RENDERING.md
// ===========================================================================
void AExoWorldEnvironment::UpdateUnderwater(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World || !bBuilt)
	{
		return;
	}

	float TargetBlend = 0.0f;
	float TargetDepthCm = 0.0f;
	const float Ramp = FMath::Max(UnderwaterSurfaceRampCm, 1.0f);

	// Local camera -> water query. Never runs on a dedicated server.
	if (!World->IsNetMode(NM_DedicatedServer))
	{
		FVector CameraLocation = FVector::ZeroVector;
		bool bHasCamera = false;
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (PC->PlayerCameraManager)
			{
				CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
				bHasCamera = true;
			}
		}
		if (bHasCamera)
		{
			if (UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this))
			{
				if (Water->IsWorldInitialized())
				{
					const FExoWaterQueryResult Query = Water->QueryWaterAt(CameraLocation);
					if (Query.bInWater && Query.SubmersionCm > 0.0f)
					{
						TargetDepthCm = Query.SubmersionCm;
						// smoothstep(submersion 0..25 cm): grabbing the very surface does not slam the filter.
						TargetBlend = FMath::SmoothStep(0.0f, Ramp, Query.SubmersionCm);
					}
				}
			}
		}
	}

	// Debug hook: simulate submersion (Exo.Water.DebugUnderwaterCm, optional 45 s pulse) without swimming.
	const float ForceCm = CVarDebugUnderwaterCm.GetValueOnGameThread();
	if (ForceCm > 0.0f && !(CVarDebugUnderwaterPulse.GetValueOnGameThread() != 0 && World->GetTimeSeconds() > 60.0))
	{
		TargetDepthCm = ForceCm;
		TargetBlend = FMath::SmoothStep(0.0f, Ramp, ForceCm);
	}

	// Ear pressure from the (real or debug-forced) submersion: 0 below 0.7 m, 0.11 at 2 m, 0.19 at 3 m, 0.36 at 5 m, 1 at >= 12.7 m.
	const float TargetPressure = ExoWaterAudio::ComputeEarPressureFromSubmersion(TargetBlend > 0.0f ? TargetDepthCm : 0.0f);

	const bool bNowUnderwater = TargetBlend > 0.001f;
	if (bNowUnderwater != bCameraUnderwater)
	{
		bCameraUnderwater = bNowUnderwater;
		LastLoggedPressure = TargetPressure;
		if (bCameraUnderwater)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: camera UNDERWATER depth=%.0f cm pressure=%.2f (blend target %.2f) - blending underwater visuals + ear pressure in over %.2f s."), TargetDepthCm, TargetPressure, TargetBlend, UnderwaterBlendSeconds);
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: camera ABOVE water - pressure target 0.00, blending back to the static grade/fog over %.2f s."), UnderwaterBlendSeconds);
		}
	}
	else if (bCameraUnderwater && FMath::Abs(TargetPressure - LastLoggedPressure) >= 0.08f)
	{
		// Log each meaningful pressure step while underwater (depth/pressure -> effective post-process values).
		LastLoggedPressure = TargetPressure;
		UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: underwater pressure %.2f at depth %.0f cm (vignette %.2f + throb, saturation x%.2f, exposure %.2f EV, AO %.2f, bloom %.2f)."),
			TargetPressure, TargetDepthCm,
			FMath::Lerp(VignetteIntensity, UnderwaterVignetteIntensity, 1.0f) + UnderwaterPressureVignetteGain * TargetPressure,
			UnderwaterSaturationScale * FMath::Lerp(1.0f, 1.0f - UnderwaterPressureSaturationDrop, TargetPressure),
			ExposureCompensation + UnderwaterExposureBias - UnderwaterPressureExposureBias * TargetPressure,
			AmbientOcclusionIntensity + UnderwaterPressureAOBoost * TargetPressure,
			FMath::Max(0.0f, BloomIntensity + 0.12f - UnderwaterPressureBloomDrop * TargetPressure));
	}

	const float Rate = 1.0f / FMath::Max(UnderwaterBlendSeconds, 0.02f);
	UnderwaterBlend = FMath::FInterpConstantTo(UnderwaterBlend, TargetBlend, DeltaSeconds, Rate);
	UnderwaterDepthCm = FMath::FInterpTo(UnderwaterDepthCm, bCameraUnderwater ? TargetDepthCm : 0.0f, DeltaSeconds, Rate);
	const float DepthVis = FMath::Clamp(UnderwaterDepthCm / 500.0f, 0.0f, 1.0f);
	UnderwaterDepthVis = DepthVis;
	// Pressure follows the smoothed depth with a slightly slower slew so the tunnel vision swells in as you sink.
	UnderwaterPressure = FMath::FInterpTo(UnderwaterPressure, bCameraUnderwater ? TargetPressure : 0.0f, DeltaSeconds, 2.5f);

	if (UnderwaterBlend > 0.0001f)
	{
		ApplyUnderwaterVisuals(UnderwaterBlend, DepthVis, UnderwaterPressure);
		bUnderwaterApplied = true;
	}
	else if (bUnderwaterApplied)
	{
		UnderwaterBlend = 0.0f;
		UnderwaterDepthCm = 0.0f;
		UnderwaterDepthVis = 0.0f;
		UnderwaterPressure = 0.0f;
		LastLoggedPressure = -1.0f;
		RestoreUnderwaterBaseline();
		bUnderwaterApplied = false;
	}
}

void AExoWorldEnvironment::ApplyUnderwaterVisuals(float Blend, float DepthVis, float Pressure)
{
	const float B = FMath::Clamp(Blend, 0.0f, 1.0f);
	const float P = FMath::Clamp(Pressure, 0.0f, 1.0f);
	const float PB = P * B;
	const float DepthMetres = UnderwaterDepthCm * 0.01f;

	// --- Height fog: denser, bluer-green, near-uniform with depth (visibility shrinks as the camera goes deeper).
	if (HeightFog)
	{
		if (UExponentialHeightFogComponent* Fog = HeightFog->GetComponent())
		{
			const float UnderDensity = FMath::Clamp(UnderwaterFogDensityAtSurface + UnderwaterFogDensityPerMetre * DepthMetres, UnderwaterFogDensityAtSurface, FMath::Max(UnderwaterFogDensityAtSurface, UnderwaterFogMaxDensity));
			Fog->SetFogDensity(FMath::Lerp(BaseFogDensityValue, UnderDensity, B));
			Fog->SetFogHeightFalloff(FMath::Lerp(BaseFogHeightFalloff, UnderwaterFogHeightFalloff, B));
			Fog->SetFogMaxOpacity(FMath::Lerp(BaseFogMaxOpacity, 1.0f, B));
			Fog->SetStartDistance(FMath::Lerp(BaseFogStartDistance, UnderwaterFogStartDistanceCm, B));
			Fog->SetFogInscatteringColor(FMath::Lerp(BaseFogInscatteringLuminance, UnderwaterFogInscattering, B));
			const FLinearColor UnderAlbedo(UnderwaterVolumetricAlbedo);
			// Depth pressure deepens the fog colour slightly (darker, cooler) on top of the A4 blend.
			const FLinearColor PressureFog = UnderwaterFogInscattering * FMath::Lerp(FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), FLinearColor(0.72f, 0.80f, 0.94f, 1.0f), P);
			Fog->SetFogInscatteringColor(FMath::Lerp(BaseFogInscatteringLuminance, FMath::Lerp(UnderwaterFogInscattering, PressureFog, B), B));
			Fog->SetVolumetricFogAlbedo(FMath::Lerp(FLinearColor(BaseVolumetricAlbedo), UnderAlbedo * FMath::Lerp(1.0f, 0.86f, PB), B).ToFColor(false));
		}
	}

	// --- Sky light: reduced so sky fill does not flatten the depth of the underwater scene.
	if (SkyLight)
	{
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			Sky->SetIntensity(FMath::Lerp(SkyLightIntensity, SkyLightIntensity * FMath::Clamp(UnderwaterSkyLightScale, 0.0f, 1.0f), B));
		}
	}

	// --- Post process: subtle teal-green tint, less saturation/contrast, more vignette, slightly darker.
	//     Depth pressure (A9) layers on top of the A4 underwater grade as P rises 0 -> 1 (PB = Pressure * Blend):
	//     tunnel vision (+vignette, +/- throb), darker/bluer tint, less saturation/bloom, more SSAO, darker exposure.
	if (PostProcess)
	{
		FPostProcessSettings& S = PostProcess->Settings;
		const FLinearColor PressureMul = FMath::Lerp(FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), UnderwaterPressureTint, P);
		S.bOverride_SceneColorTint = true;
		S.SceneColorTint = FLinearColor(
			FMath::Lerp(1.0f, UnderwaterTint.R, B) * PressureMul.R,
			FMath::Lerp(1.0f, UnderwaterTint.G, B) * PressureMul.G,
			FMath::Lerp(1.0f, UnderwaterTint.B, B) * PressureMul.B,
			1.0f);

		const float SatBase = ColorSaturation * FMath::Lerp(1.0f, UnderwaterSaturationScale, B);
		const float Sat = SatBase * FMath::Lerp(1.0f, 1.0f - UnderwaterPressureSaturationDrop, P);
		S.bOverride_ColorSaturation = true;
		S.ColorSaturation = FVector4(Sat, Sat, Sat, 1.0);

		const float Con = ColorContrast * FMath::Lerp(1.0f, UnderwaterContrastScale, B);
		S.bOverride_ColorContrast = true;
		S.ColorContrast = FVector4(Con, Con, Con, 1.0);

		// Vignette: A4 underwater base + tunnel-vision pressure gain + a gentle 2.2 Hz "ear throb" at full pressure.
		const UWorld* TickWorld = GetWorld();
		const float Now = TickWorld ? static_cast<float>(TickWorld->GetTimeSeconds()) : 0.0f;
		const float Throb = FMath::Sin(Now * 2.0f * PI * UnderwaterPressurePulseHz) * UnderwaterPressurePulseAmplitude * PB;
		S.bOverride_VignetteIntensity = true;
		S.VignetteIntensity = FMath::Max(0.0f,
			FMath::Lerp(VignetteIntensity, UnderwaterVignetteIntensity, B) + UnderwaterPressureVignetteGain * PB + Throb);

		S.bOverride_AutoExposureBias = true;
		S.AutoExposureBias = ExposureCompensation + UnderwaterExposureBias * B - UnderwaterPressureExposureBias * PB;

		S.bOverride_BloomIntensity = true;
		S.BloomIntensity = FMath::Max(0.0f, BloomIntensity + 0.12f * B - UnderwaterPressureBloomDrop * PB);

		// SSAO strengthens in the deep (contact shadows tighten -> heavier, more enclosed feeling).
		S.bOverride_AmbientOcclusionIntensity = true;
		S.AmbientOcclusionIntensity = AmbientOcclusionIntensity + UnderwaterPressureAOBoost * PB;

		S.bOverride_Sharpen = true;
		S.Sharpen = FMath::Clamp(FMath::Lerp(Sharpness, Sharpness * 0.65f, B), 0.0f, 10.0f);
	}
}

void AExoWorldEnvironment::RestoreUnderwaterBaseline()
{
	// Exact restoration of the static (above-water) look: same values BuildHeightFog/BuildPostProcess applied.
	if (HeightFog)
	{
		if (UExponentialHeightFogComponent* Fog = HeightFog->GetComponent())
		{
			Fog->SetFogDensity(BaseFogDensityValue);
			Fog->SetFogHeightFalloff(BaseFogHeightFalloff);
			Fog->SetFogMaxOpacity(BaseFogMaxOpacity);
			Fog->SetStartDistance(BaseFogStartDistance);
			Fog->SetFogInscatteringColor(BaseFogInscatteringLuminance);
			Fog->SetVolumetricFogAlbedo(BaseVolumetricAlbedo);
		}
	}
	if (SkyLight)
	{
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			Sky->SetIntensity(SkyLightIntensity);
		}
	}
	if (PostProcess)
	{
		FPostProcessSettings& S = PostProcess->Settings;
		S.bOverride_SceneColorTint = false;
		S.SceneColorTint = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);

		S.bOverride_ColorSaturation = true;
		S.ColorSaturation = FVector4(ColorSaturation, ColorSaturation, ColorSaturation, 1.0);
		S.bOverride_ColorContrast = true;
		S.ColorContrast = FVector4(ColorContrast, ColorContrast, ColorContrast, 1.0);
		S.bOverride_VignetteIntensity = true;
		S.VignetteIntensity = VignetteIntensity;
		S.bOverride_AutoExposureBias = true;
		S.AutoExposureBias = ExposureCompensation;
		S.bOverride_BloomIntensity = true;
		S.BloomIntensity = BloomIntensity;
		S.bOverride_AmbientOcclusionIntensity = true;
		S.AmbientOcclusionIntensity = AmbientOcclusionIntensity;
		S.bOverride_Sharpen = true;
		S.Sharpen = FMath::Clamp(Sharpness, 0.0f, 10.0f);
	}
	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: underwater overrides restored to the static baseline (fog density %.4f, falloff %.3f, maxOpacity %.2f, start %.0f cm, skylight %.2f, saturation %.2f, contrast %.2f, vignette %.2f, bias %.2f)."),
		BaseFogDensityValue, BaseFogHeightFalloff, BaseFogMaxOpacity, BaseFogStartDistance, SkyLightIntensity, ColorSaturation, ColorContrast, VignetteIntensity, ExposureCompensation);
}

void AExoWorldEnvironment::BuildEnvironment()
{
	if (bBuilt)
	{
		return;
	}
	bBuilt = true;

	// Sky atmosphere first: the sky light captures it and the sun is flagged as its light source.
	BuildSun();
	BuildSkyAtmosphere();
	BuildSkyLight();
	BuildHeightFog();
	BuildPostProcess();

	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: built (sun %.1f lux pitch %.0f yaw %.0f, skylight %.2f, fog %.4f, sharpen %.2f, grain %.2f, bloom %.2f, contrast %.2f, AO %.2f, exposureBias %.2f EV)."),
		SunIntensity, SunPitchDegrees, SunYawDegrees, SkyLightIntensity, FogDensity, Sharpness, FilmGrainIntensity, BloomIntensity, ColorContrast, AmbientOcclusionIntensity, ExposureCompensation);
}

void AExoWorldEnvironment::LogRenderState()
{
	// Viewport + internal render resolution (proof that nothing is upscaled).
	int32 ViewX = 0, ViewY = 0;
	if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
	{
		const FIntPoint Size = GEngine->GameViewport->Viewport->GetSizeXY();
		ViewX = Size.X;
		ViewY = Size.Y;
	}

	// 0 = Disabled, 1 = Enabled, 2 = DebugForceEnabled (Engine.h EDynamicResolutionStatus).
	int32 DynResStatus = 0;
	if (GEngine)
	{
		FDynamicResolutionStateInfos DynResInfo;
		GEngine->GetDynamicResolutionCurrentStateInfos(DynResInfo);
		DynResStatus = static_cast<int32>(DynResInfo.Status);
	}

	UE_LOG(LogExoRender, Log,
		TEXT("ExoWorldEnvironment: render state: viewport %dx%d | dynamicResolutionStatus %d | r.ScreenPercentage=%s r.ScreenPercentage.Default=%s Desktop.Mode=%s r.DynamicRes.OperationMode=%s | r.AntiAliasingMethod=%s"),
		ViewX, ViewY, DynResStatus,
		*GetCVarText(TEXT("r.ScreenPercentage")),
		*GetCVarText(TEXT("r.ScreenPercentage.Default")),
		*GetCVarText(TEXT("r.ScreenPercentage.Default.Desktop.Mode")),
		*GetCVarText(TEXT("r.DynamicRes.OperationMode")),
		*GetCVarText(TEXT("r.AntiAliasingMethod")));
	UE_LOG(LogExoRender, Log,
		TEXT("ExoWorldEnvironment: render state: TSR historyScreenPct=%s resurrection=%s sharpenCvar=%s | fringe/lensflare/mblur/dof quality: %s/%s/%s/%s | bloomQuality=%s"),
		*GetCVarText(TEXT("r.TSR.History.ScreenPercentage")),
		*GetCVarText(TEXT("r.TSR.Resurrection")),
		*GetCVarText(TEXT("r.Tonemapper.Sharpen")),
		*GetCVarText(TEXT("r.SceneColorFringeQuality")),
		*GetCVarText(TEXT("r.LensFlareQuality")),
		*GetCVarText(TEXT("r.MotionBlurQuality")),
		*GetCVarText(TEXT("r.DepthOfFieldQuality")),
		*GetCVarText(TEXT("r.BloomQuality")));
	UE_LOG(LogExoRender, Log,
		TEXT("ExoWorldEnvironment: render state: VSM lodBiasDir=%s/%s SMRT=%sx%s nonNaniteCoarse=%s coarseThreshDyn=%s radiusThreshold=%s pages=%s | skylight freezeAfterCycles=%s"),
		*GetCVarText(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional")),
		*GetCVarText(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving")),
		*GetCVarText(TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional")),
		*GetCVarText(TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional")),
		*GetCVarText(TEXT("r.Shadow.Virtual.NonNanite.IncludeInCoarsePages")),
		*GetCVarText(TEXT("r.Shadow.Virtual.CoarsePagePixelThresholdDynamic")),
		*GetCVarText(TEXT("r.Shadow.RadiusThreshold")),
		*GetCVarText(TEXT("r.Shadow.Virtual.MaxPhysicalPages")),
		*GetCVarText(TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles")));
	UE_LOG(LogExoRender, Log,
		TEXT("ExoWorldEnvironment: render state: Lumen SPG downsample=%s adaptiveProbes=%s radianceBudget=%s reflDownsample=%s reflFoliageRoughness=%s reflAllow=%s | volFog grid=%s x %s, supersample=%s, distance %.0f cm | streamingPool=%s"),
		*GetCVarText(TEXT("r.Lumen.ScreenProbeGather.DownsampleFactor")),
		*GetCVarText(TEXT("r.Lumen.ScreenProbeGather.NumAdaptiveProbes")),
		*GetCVarText(TEXT("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget")),
		*GetCVarText(TEXT("r.Lumen.Reflections.DownsampleFactor")),
		*GetCVarText(TEXT("r.Lumen.Reflections.MaxRoughnessToTraceForFoliage")),
		*GetCVarText(TEXT("r.Lumen.Reflections.Allow")),
		*GetCVarText(TEXT("r.VolumetricFog.GridPixelSize")),
		*GetCVarText(TEXT("r.VolumetricFog.GridSizeZ")),
		*GetCVarText(TEXT("r.VolumetricFog.HistoryMissSupersampleCount")),
		FogVolumetricDistanceCm,
		*GetCVarText(TEXT("r.Streaming.PoolSize")));
}

void AExoWorldEnvironment::BuildSun()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params = MakeEnvSpawnParams();
	SunLight = World->SpawnActor<ADirectionalLight>(
		ADirectionalLight::StaticClass(),
		FVector(0.0, 0.0, 4000.0),
		FRotator(SunPitchDegrees, SunYawDegrees, 0.0f),
		Params);
	if (!SunLight)
	{
		return;
	}

	if (USceneComponent* Root = SunLight->GetRootComponent())
	{
		Root->SetMobility(EComponentMobility::Movable);
	}

	if (UDirectionalLightComponent* Sun = Cast<UDirectionalLightComponent>(SunLight->GetLightComponent()))
	{
		Sun->SetMobility(EComponentMobility::Movable);
		Sun->SetIntensity(SunIntensity);
		Sun->SetLightColor(SunColor);
		Sun->SetCastShadows(true);
		Sun->SetCastVolumetricShadow(true);
		Sun->SetAtmosphereSunLight(true);
		Sun->SetAtmosphereSunLightIndex(0);
		Sun->SetDynamicShadowDistanceMovableLight(SunDynamicShadowDistanceCm);
		Sun->SetDynamicShadowCascades(4);
		Sun->SetIndirectLightingIntensity(SunIndirectLightingIntensity);
		Sun->SetVolumetricScatteringIntensity(SunVolumetricScatteringIntensity);
		Sun->SetLightSourceAngle(SunSourceAngleDegrees);
		Sun->SetEnableLightShaftOcclusion(false);
		Sun->SetSpecularScale(1.0f);
		// Keep the sun's shadow from popping when the sun dips under the horizon.
		Sun->bCastVolumetricShadow = true;
	}
}

void AExoWorldEnvironment::BuildSkyAtmosphere()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params = MakeEnvSpawnParams();
	// Standard Z-up planet: the default TransformMode (PlanetTopAtAbsoluteWorldOrigin) puts the planet top at
	// the world origin with +Z as zenith, matching the Z-up ExoWorld terrain.
	SkyAtmosphere = World->SpawnActor<ASkyAtmosphere>(ASkyAtmosphere::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!SkyAtmosphere)
	{
		return;
	}

	if (USkyAtmosphereComponent* Atmo = SkyAtmosphere->GetComponent())
	{
		// Physical sky driven by the directional light flagged with bAtmosphereSunLight.
		Atmo->SetMieScatteringScale(AtmosphereMieScatteringScale);
		Atmo->SetRayleighScatteringScale(AtmosphereRayleighScatteringScale);
		Atmo->SetMultiScatteringFactor(AtmosphereMultiScatteringFactor);
		Atmo->SetGroundAlbedo(AtmosphereGroundAlbedo);
		Atmo->SetAerialPespectiveViewDistanceScale(AtmosphereAerialPerspectiveDistanceScale);
		// Slightly dustier Mie scattering for a warmer, more readable horizon on an alien world.
		Atmo->SetMieScattering(FLinearColor(0.003996f, 0.003996f, 0.003996f, 1.0f));
		Atmo->SetMieAbsorption(FLinearColor(0.000444f, 0.000444f, 0.000444f, 1.0f));
	}
}

void AExoWorldEnvironment::BuildSkyLight()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params = MakeEnvSpawnParams();
	SkyLight = World->SpawnActor<ASkyLight>(ASkyLight::StaticClass(), FVector(0.0, 0.0, 2000.0), FRotator::ZeroRotator, Params);
	if (!SkyLight)
	{
		return;
	}

	if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
	{
		Sky->SetMobility(EComponentMobility::Movable);
		Sky->SourceType = SLS_CapturedScene;
		Sky->SetRealTimeCapture(true);
		Sky->SetIntensity(SkyLightIntensity);
		Sky->SetLightColor(FLinearColor::White);
		Sky->SetVolumetricScatteringIntensity(SkyLightVolumetricScatteringIntensity);
		// Real-time capture keeps the lower hemisphere as captured sky/ground; the tint is only
		// visible when the capture is missing, which is exactly the fallback we want.
		Sky->bLowerHemisphereIsBlack = false;
		Sky->LowerHemisphereColor = SkyLowerHemisphereColor;
		Sky->bCloudAmbientOcclusion = true;
		Sky->SetCastShadows(true);
		Sky->RecaptureSky();
	}
}

void AExoWorldEnvironment::BuildHeightFog()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params = MakeEnvSpawnParams();
	HeightFog = World->SpawnActor<AExponentialHeightFog>(AExponentialHeightFog::StaticClass(), FVector(0.0, 0.0, 0.0), FRotator::ZeroRotator, Params);
	if (!HeightFog)
	{
		return;
	}

	if (UExponentialHeightFogComponent* Fog = HeightFog->GetComponent())
	{
		Fog->SetFogDensity(FogDensity);
		Fog->SetFogHeightFalloff(FogHeightFalloff);
		Fog->SetFogMaxOpacity(FogMaxOpacity);
		Fog->SetStartDistance(FogStartDistanceCm);
		Fog->SetFogCutoffDistance(FogCutoffDistanceCm);
		// Thin, forward-scattering volumetric haze so the sun and headlamp get soft light shafts.
		Fog->SetVolumetricFog(true);
		Fog->SetVolumetricFogDistance(FogVolumetricDistanceCm);
		Fog->SetVolumetricFogScatteringDistribution(FogVolumetricScatteringDistribution);
		Fog->SetVolumetricFogExtinctionScale(FogVolumetricExtinctionScale);
		Fog->SetVolumetricFogAlbedo(FogVolumetricAlbedo);
		Fog->SetVolumetricFogStartDistance(FogVolumetricStartDistanceCm);

		// Capture the exact above-water baseline so the underwater blend (UpdateUnderwater) restores these values.
		BaseFogInscatteringLuminance = Fog->FogInscatteringLuminance;
		BaseVolumetricAlbedo = Fog->VolumetricFogAlbedo;
		BaseFogHeightFalloff = Fog->FogHeightFalloff;
		BaseFogMaxOpacity = Fog->FogMaxOpacity;
		BaseFogStartDistance = Fog->StartDistance;
		BaseFogDensityValue = Fog->FogDensity;
	}
}

void AExoWorldEnvironment::BuildPostProcess()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params = MakeEnvSpawnParams();
	PostProcess = World->SpawnActor<APostProcessVolume>(APostProcessVolume::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!PostProcess)
	{
		return;
	}

	PostProcess->bEnabled = true;
	PostProcess->bUnbound = true;
	PostProcess->BlendWeight = 1.0f;
	PostProcess->Priority = 1.0f;

	FPostProcessSettings& S = PostProcess->Settings;

	// --- Exposure: histogram auto exposure clamped to the dim-lux range of the Stage 1 sun.
	S.bOverride_AutoExposureMethod = true;
	S.AutoExposureMethod = AEM_Histogram;
	S.bOverride_AutoExposureMinBrightness = true;
	S.AutoExposureMinBrightness = AutoExposureMinEV100;
	S.bOverride_AutoExposureMaxBrightness = true;
	S.AutoExposureMaxBrightness = AutoExposureMaxEV100;
	S.bOverride_AutoExposureBias = true;
	S.AutoExposureBias = ExposureCompensation;

	// --- Lens effects.
	S.bOverride_BloomIntensity = true;
	S.BloomIntensity = BloomIntensity;
	S.bOverride_VignetteIntensity = true;
	S.VignetteIntensity = VignetteIntensity;
	S.bOverride_FilmGrainIntensity = true;
	S.FilmGrainIntensity = FilmGrainIntensity;
	S.bOverride_MotionBlurAmount = true;
	S.MotionBlurAmount = MotionBlurAmount;
	S.bOverride_LensFlareIntensity = true;
	S.LensFlareIntensity = LensFlareIntensity;

	// --- Ambient occlusion: SSAO strength (used when Lumen GI is unavailable) + Lumen short-range AO.
	S.bOverride_AmbientOcclusionIntensity = true;
	S.AmbientOcclusionIntensity = AmbientOcclusionIntensity;
	S.bOverride_LumenAmbientOcclusionIntensity = true;
	S.LumenAmbientOcclusionIntensity = FMath::Clamp(LumenAmbientOcclusionIntensity, 0.0f, 1.0f);

	// --- Grade.
	S.bOverride_ColorSaturation = true;
	S.ColorSaturation = FVector4(ColorSaturation, ColorSaturation, ColorSaturation, 1.0);
	S.bOverride_ColorContrast = true;
	S.ColorContrast = FVector4(ColorContrast, ColorContrast, ColorContrast, 1.0);
	S.bOverride_ColorGainShadows = true;
	S.ColorGainShadows = FVector4(ColorGainShadows.R, ColorGainShadows.G, ColorGainShadows.B, 1.0);
	S.bOverride_ColorGainHighlights = true;
	S.ColorGainHighlights = FVector4(ColorGainHighlights.R, ColorGainHighlights.G, ColorGainHighlights.B, 1.0);
	S.bOverride_WhiteTemp = true;
	S.WhiteTemp = WhiteTemperature;

	// --- Tonemapper sharpening (after TSR + tonemap): the main clarity fix on top of native resolution,
	// no film grain, restrained bloom and native TSR history. r.Tonemapper.Sharpen stays -1 so this drives it.
	S.bOverride_Sharpen = true;
	S.Sharpen = FMath::Clamp(Sharpness, 0.0f, 10.0f);

	// --- Filmic tone curve (UE's default ACES-like filmic curve stays at its defaults; we only assert it).
	S.bOverride_ToneCurveAmount = true;
	S.ToneCurveAmount = 1.0f;
	S.bOverride_ExpandGamut = true;
	S.ExpandGamut = 0.0f;

	// --- Depth of field off: zero focal distance disables DoF while keeping the override explicit.
	S.bOverride_DepthOfFieldFocalDistance = true;
	S.DepthOfFieldFocalDistance = 0.0f;
}

void AExoWorldEnvironment::SetSunRotation(float Pitch, float Yaw)
{
	SunPitchDegrees = FMath::Clamp(Pitch, -89.0f, 89.0f);
	SunYawDegrees = Yaw;
	if (SunLight)
	{
		SunLight->SetActorRotation(FRotator(SunPitchDegrees, SunYawDegrees, 0.0f));
	}

	// The real-time sky light capture is frozen after a few cycles to save the per-frame cube capture
	// (r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles). Moving the sun re-arms it: toggling the capture
	// recreates the proxy, which resets the cycle counter so the new sky converges and freezes again.
	if (SkyLight)
	{
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			if (Sky->IsRealTimeCaptureEnabled())
			{
				Sky->SetRealTimeCapture(false);
				Sky->SetRealTimeCapture(true);
				Sky->RecaptureSky();
			}
		}
	}
}

void AExoWorldEnvironment::SetTimeOfDay(float Hour)
{
	// 06:00 sunrise (+X horizon) -> 12:00 high noon -> 18:00 sunset (-X horizon) -> below horizon at night.
	float Wrapped = FMath::Fmod(Hour, 24.0f);
	if (Wrapped < 0.0f)
	{
		Wrapped += 24.0f;
	}

	const float DayPhase = (Wrapped - 6.0f) / 12.0f; // 0 at sunrise, 0.5 at noon, 1 at sunset.
	const float ElevationRad = FMath::Sin(DayPhase * PI) * FMath::DegreesToRadians(72.0f);
	float ElevationDeg = FMath::RadiansToDegrees(ElevationRad);

	// Between 18:00 and 06:00 the sine is negative: the sun is below the horizon.
	if (DayPhase < 0.0f || DayPhase > 1.0f)
	{
		ElevationDeg = FMath::Min(ElevationDeg, -8.0f);
	}

	// Yaw sweeps from east (+X) at sunrise through south (+Y) at noon to west (-X) at sunset.
	const float Yaw = 180.0f - DayPhase * 180.0f;
	SetSunRotation(-ElevationDeg, Yaw);
}

float AExoWorldEnvironment::GetSunPitch() const
{
	return SunLight ? SunLight->GetActorRotation().Pitch : SunPitchDegrees;
}

float AExoWorldEnvironment::GetSunYaw() const
{
	return SunLight ? SunLight->GetActorRotation().Yaw : SunYawDegrees;
}
