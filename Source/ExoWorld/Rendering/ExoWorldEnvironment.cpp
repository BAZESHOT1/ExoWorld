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
#include "ProceduralMeshComponent.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "World/ExoFarTerrainActor.h"
#include "Rendering/ExoInteriorProbe.h"
#include "Rendering/ExoMountainFog.h"
#include "Rendering/ExoSkyVisuals.h"
#include "Rendering/ExoTimeSubsystem.h"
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

	// Stage 5.5 / 5.7: throttling of the real-time sky light capture re-arm while the celestial bodies move.
	// Stage 5.7 (OPT-RENDER): the old 1.25 s / 0.9 deg cadence re-armed the full sky capture almost continuously
	// (the sun moves 0.72 deg/s with a 20 min day, so 1.25 s == 0.9 deg). Each re-arm does one full single-frame
	// 6-face sky+cloud capture and then FreezeAfterCycles x 16 frames of time-sliced capture. Defaults are now
	// 3.0 s / 2.2 deg, automatically tightened x0.55 during golden hour (sunrise/sunset, where the sky colour
	// actually changes fast) and relaxed x2 at deep night (dim navy sky, no visible ambient change).
	TAutoConsoleVariable<float> CVarExoSkyCaptureInterval(
		TEXT("Exo.Sky.CaptureIntervalSeconds"),
		3.0f,
		TEXT("Minimum real seconds between real-time sky-light capture re-arms while the sun/moon move (default 3.0; golden hour x0.55, deep night x2)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoSkyCaptureAngle(
		TEXT("Exo.Sky.CaptureAngleDegrees"),
		2.2f,
		TEXT("Sun/moon angular movement (degrees) that triggers a sky-light capture re-arm (default 2.2; golden hour x0.55, deep night x2)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarExoSkyLightRecapture(
		TEXT("Exo.Sky.SkyLightRecapture"),
		1,
		TEXT("Periodic sky-light capture re-arm while the clock runs: 1 = on (default), 0 = off (initial capture only; for A/B)."),
		ECVF_Default);

	// Stage 5.6 tuning overrides (QA / live tuning, -1 = use the UPROPERTY defaults).
	TAutoConsoleVariable<float> CVarExoSkyNightMinEV(
		TEXT("Exo.Sky.NightMinEV"),
		-1.0f,
		TEXT("Override night auto-exposure min EV100 (-1 = NightAutoExposureMinEV100 default 15.2). Also QA probe."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoSkyNightMaxEV(
		TEXT("Exo.Sky.NightMaxEV"),
		-1.0f,
		TEXT("Override night auto-exposure max EV100 (-1 = NightAutoExposureMaxEV100 default 15.9). Also QA probe."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoSkyMoonKeyMul(
		TEXT("Exo.Sky.MoonKeyMul"),
		-1.0f,
		TEXT("Override the moon key light ratio (moonKeyLux = 60000 * value; -1 = MoonKeyIntensityRatio default 0.022)."),
		ECVF_Default);

	// Stage 5.8 (Agent LIGHT-INTERIOR): sky-visibility probe that scales the sky light (ambient) down inside caves and
	// closed structures. Defaults keep outdoor frames untouched (factor is exactly 1.0 whenever open sky is visible).
	TAutoConsoleVariable<int32> CVarExoLightInteriorOcclusion(
		TEXT("Exo.Light.InteriorOcclusion"),
		1,
		TEXT("Stage 5.8 interior/cave ambient occlusion: 1 = probe sky visibility and dim the sky light (+ cap daytime exposure) inside (default), 0 = off (factor stays 1)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoLightInteriorMinSky(
		TEXT("Exo.Light.InteriorMinSky"),
		0.08f,
		TEXT("Skylight multiplier in a fully enclosed room / deep cave (1 = open sky; 0.08 = 8 % ambient; clamped 0.02..0.5)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoLightInteriorProbeHz(
		TEXT("Exo.Light.InteriorProbeHz"),
		10.0f,
		TEXT("Sky-visibility probe rate in Hz (default 10; clamped 1..30)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoLightInteriorRayLengthCm(
		TEXT("Exo.Light.InteriorRayLengthCm"),
		2600.0f,
		TEXT("Probe ray length in cm (default 2600 = 26 m; clamped 400..8000)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoLightInteriorSmoothSeconds(
		TEXT("Exo.Light.InteriorSmoothSeconds"),
		0.35f,
		TEXT("Exponential smoothing time constant (seconds) of the interior skylight factor (default 0.35; clamped 0.05..3)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarExoLightInteriorExposureCapEV(
		TEXT("Exo.Light.InteriorExposureCapEV"),
		13.2f,
		TEXT("Daytime auto-exposure max EV100 cap while enclosed, so auto exposure cannot brighten a dark interior (default 13.2; <= 0 disables; night bands are already below the cap)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarExoLightInteriorDebug(
		TEXT("Exo.Light.InteriorDebug"),
		0,
		TEXT("Stage 5.8: 1 = log interior probe transitions / factor changes (ExoInterior: lines)."),
		ECVF_Default);

	float GetInteriorMinSky()
	{
		return FMath::Clamp(CVarExoLightInteriorMinSky.GetValueOnGameThread(), 0.02f, 0.5f);
	}

	/** Daytime auto-exposure max EV with the Stage 5.8 interior cap applied for the given quantised skylight factor. */
	float ComputeInteriorExposureMaxEV(float BaseMaxEV, float BaseMinEV, float SkyFactor)
	{
		const float Enclosure = ExoInterior::ComputeEnclosure01(SkyFactor, GetInteriorMinSky());
		const float MaxEV = ExoInterior::ComputeExposureMaxEV(BaseMaxEV, BaseMinEV, Enclosure, CVarExoLightInteriorExposureCapEV.GetValueOnGameThread());
		return FMath::Max(MaxEV, BaseMinEV + 0.5f);
	}

	struct FColorRampStop
	{
		float X;
		float R;
		float G;
		float B;
	};

	// Sun light colour (sRGB values handed to ULightComponent::SetLightColor(color, /*bSRGB*/ true)):
	// warm amber right at the horizon -> golden at a few degrees -> neutral white at high sun. Below -9 deg (deep night)
	// the ramp ends in a cool blue-grey so NO red/orange light colour exists at night (the sun light is 0 lux there).
	const FColorRampStop GSunColorRamp[] =
	{
		{ -9.0f, 0.40f, 0.50f, 0.80f },
		{ -4.0f, 1.00f, 0.36f, 0.13f },
		{  0.0f, 1.00f, 0.48f, 0.20f },
		{  3.0f, 1.00f, 0.60f, 0.32f },
		{  6.0f, 1.00f, 0.72f, 0.46f },
		{ 11.0f, 1.00f, 0.83f, 0.64f },
		{ 17.0f, 1.00f, 0.90f, 0.76f },
		{ 26.0f, 1.00f, 0.95f, 0.86f },
		{ 40.0f, 1.00f, 0.975f, 0.93f },
		{ 55.0f, 1.00f, 0.985f, 0.96f },
	};

	FLinearColor EvalColorRamp(const FColorRampStop* Stops, int32 Count, float X)
	{
		if (X <= Stops[0].X)
		{
			return FLinearColor(Stops[0].R, Stops[0].G, Stops[0].B, 1.0f);
		}
		for (int32 i = 1; i < Count; ++i)
		{
			if (X <= Stops[i].X)
			{
				const float T = (X - Stops[i - 1].X) / FMath::Max(Stops[i].X - Stops[i - 1].X, 1.0e-4f);
				return FLinearColor(
					FMath::Lerp(Stops[i - 1].R, Stops[i].R, T),
					FMath::Lerp(Stops[i - 1].G, Stops[i].G, T),
					FMath::Lerp(Stops[i - 1].B, Stops[i].B, T),
					1.0f);
			}
		}
		const FColorRampStop& Last = Stops[Count - 1];
		return FLinearColor(Last.R, Last.G, Last.B, 1.0f);
	}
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

		// Stage 5.5 sky visuals (Agent SKY): star dome, volumetric clouds, mountain fog. Local-only, visual-only.
		BuildSkyVisuals();
	}
}

void AExoWorldEnvironment::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	UpdateUnderwater(DeltaSeconds);
	UpdateSkyLightMotion(DeltaSeconds);
	UpdateInteriorLighting(DeltaSeconds);
}

// ===========================================================================
// Stage 5.5 - time of day (Agent SKY, STAGE_5_5_SKY.md)
// ===========================================================================
void AExoWorldEnvironment::ComputeTimeLook(float Hour, FTimeLook& Out) const
{
	const float H = ExoTime::WrapHours(Hour);
	Out.SunDir = ExoTime::GetSunDirection(H);
	Out.MoonDir = ExoTime::GetMoonDirection(H);
	Out.SunElevationDeg = ExoTime::GetSunElevationDegrees(H);
	Out.MoonElevationDeg = ExoTime::GetMoonElevationDegrees(H);
	Out.Daylight01 = ExoTime::ComputeDaylight01(H);
	Out.MoonStrength01 = ExoTime::ComputeMoonStrength01(H);

	const float El = Out.SunElevationDeg;
	// DayAmt: 1 once the sun is 2 deg above the horizon, 0 once it is 10 deg below (end of astronomical-ish twilight).
	const float DayAmt = FMath::SmoothStep(-10.0f, 2.0f, El);
	const float NightAmt = 1.0f - DayAmt;
	Out.NightAmt = NightAmt;
	// Golden hour: peaks with the sun ~2 deg above the horizon, zero beyond ~13 deg / below ~-9 deg.
	Out.GoldenAmt = 1.0f - FMath::SmoothStep(0.0f, 11.0f, FMath::Abs(El - 2.0f));

	// --- Sun: 0 lux below -8 deg (light hidden under the horizon), smooth rise to 60000 lux at >= 36 deg. The brighter
	//     low-sun shoulder (8k lux at 2 deg instead of 4k) gives sunrise/sunset a proper golden key light + sky glow.
	//     Between -8 and 0 deg the sun still feeds SkyAtmosphere twilight glow.
	const float SunCurve = FMath::SmoothStep(-8.0f, 36.0f, El);
	Out.SunIntensity = SunIntensity * SunCurve;
	Out.SunColor = EvalColorRamp(GSunColorRamp, UE_ARRAY_COUNT(GSunColorRamp), El);

	// --- Moon: rises with the sun's absence, fades in with the moon's own elevation.
	//     Stage 5.6: atmosphere moon (dim navy sky + ambient tint) and the shadow-casting moon key light (the only
	//     meaningful light at night) share the same moon direction and the same night/moon-up ramps.
	const float MoonNight = 1.0f - FMath::SmoothStep(-9.0f, -2.0f, El);
	const float MoonUp = FMath::SmoothStep(-2.0f, 6.0f, Out.MoonElevationDeg);
	Out.MoonIntensity = SunIntensity * MoonIntensityRatio * MoonNight * MoonUp;
	float KeyRatio = MoonKeyIntensityRatio;
	const float KeyMulOverride = CVarExoSkyMoonKeyMul.GetValueOnGameThread();
	if (KeyMulOverride >= 0.0f)
	{
		KeyRatio = KeyMulOverride;
	}
	Out.MoonKeyIntensity = SunIntensity * KeyRatio * MoonNight * MoonUp;
	Out.SunLightFraction = SunCurve;

	// --- Far-terrain material (M_FarTerrain is DefaultLit): its haze albedo and albedo multiplier follow the clock so
	//     the distant ridge blends into the warm dusk / dark navy night instead of keeping a constant teal haze.
	{
		const FLinearColor DayHaze(0.07f, 0.23f, 0.32f, 1.0f);
		const FLinearColor GoldHaze(0.36f, 0.23f, 0.12f, 1.0f);
		const FLinearColor NightHaze(0.018f, 0.032f, 0.070f, 1.0f);
		FLinearColor Haze = FMath::Lerp(DayHaze, GoldHaze, Out.GoldenAmt);
		Haze = FMath::Lerp(Haze, NightHaze, NightAmt * (1.0f - 0.5f * Out.GoldenAmt));
		Out.FarHazeColor = Haze;
		Out.FarBrightness = FMath::Lerp(FMath::Lerp(1.0f, 0.90f, Out.GoldenAmt), 0.80f, NightAmt * (1.0f - 0.5f * Out.GoldenAmt));
	}

	// --- Sky light: captured atmosphere (day / twilight / moonlit night). At night the ambient fill must DROP
	//     (0.30 vs 1.30 by day) - otherwise the skylight alone keeps the whole world day-bright under a dim moon.
	Out.SkyLightIntensity = FMath::Lerp(SkyLightIntensity, NightSkyLightIntensity, NightAmt);

	// --- Fog: thin day haze, thicker warm haze around sunrise/sunset, slightly denser at night.
	float Density = FogDensity;
	Density = FMath::Lerp(Density, Density * GoldenHourFogDensityScale, Out.GoldenAmt);
	Density = FMath::Lerp(Density, Density * NightFogDensityScale, NightAmt * (1.0f - Out.GoldenAmt));
	Out.FogDensity = Density;
	Out.FogInscattering = BaseFogInscatteringLuminance;
	Out.VolumetricAlbedo = FogVolumetricAlbedo;

	// --- Exposure: the auto-exposure clamps blend from the day range to the night range, so the histogram meter
	//     cannot brighten a moonlit night into daylight. When the night luminance needs more EV than the clamp, the
	//     image simply stays N stops darker than "normalised" - that is what makes the night dark blue yet readable.
	float NightMinEV = NightAutoExposureMinEV100;
	float NightMaxEV = NightAutoExposureMaxEV100;
	const float NightMinOverride = CVarExoSkyNightMinEV.GetValueOnGameThread();
	const float NightMaxOverride = CVarExoSkyNightMaxEV.GetValueOnGameThread();
	if (NightMinOverride >= 0.0f)
	{
		NightMinEV = NightMinOverride;
	}
	if (NightMaxOverride >= 0.0f)
	{
		NightMaxEV = NightMaxOverride;
	}
	Out.ExposureMinEV = FMath::Lerp(AutoExposureMinEV100, NightMinEV, NightAmt);
	Out.ExposureMaxEV = FMath::Lerp(AutoExposureMaxEV100, NightMaxEV, NightAmt);
	Out.ExposureBias = FMath::Lerp(ExposureCompensation, NightExposureCompensation, NightAmt);

	// --- Grade.
	Out.Saturation = FMath::Lerp(ColorSaturation, NightColorSaturation, NightAmt);
	Out.Contrast = FMath::Lerp(ColorContrast, NightColorContrast, NightAmt);
	Out.Vignette = FMath::Lerp(VignetteIntensity, NightVignetteIntensity, NightAmt);
	Out.Bloom = FMath::Lerp(BloomIntensity, NightBloomIntensity, NightAmt);
	Out.AO = AmbientOcclusionIntensity;
	Out.Sharpness = Sharpness;
	Out.WhiteTemp = FMath::Lerp(WhiteTemperature, NightWhiteTemperature, NightAmt);
	Out.GainShadows = FMath::Lerp(ColorGainShadows, NightColorGainShadows, NightAmt);
	Out.GainHighlights = FMath::Lerp(ColorGainHighlights, NightColorGainHighlights, NightAmt);
}

void AExoWorldEnvironment::ApplyBaselineLook(const FTimeLook& Look)
{
	// Stage 5.7 perf: this runs every frame while the clock advances. Light transforms are only pushed when the
	// direction really changed (0.05 deg == 2.6 cm at 30 m shadow distance), intensity/colour setters already
	// no-op in the engine when unchanged, and fog / sky-light intensities are quantised against the last push.
	// The rotation is compared with the component's ACTUAL rotation, so a manual SetSunRotation override and
	// the underwater restore path can never be skipped.
	constexpr float LightRotationToleranceDeg = 0.05f;

	// --- Sun directional light: always on the celestial arc (below the horizon at night, 0 lux there).
	if (SunLight)
	{
		if (UDirectionalLightComponent* Sun = Cast<UDirectionalLightComponent>(SunLight->GetLightComponent()))
		{
			const FRotator SunRot = (-Look.SunDir).Rotation();
			if (!SunLight->GetActorRotation().Equals(SunRot, LightRotationToleranceDeg))
			{
				SunLight->SetActorRotation(SunRot);
			}
			Sun->SetIntensity(Look.SunIntensity);
			Sun->SetLightColor(Look.SunColor, true);
		}
	}

	// --- Moon directional light: opposite arc, cool blue-white, atmosphere sun light index 1 (feeds a dim moonlit
	//     sky into SkyAtmosphere / the sky light capture; its atmosphere disc is disabled - the visible moon is the
	//     explicit lunar disc mesh managed by AExoStarDome).
	if (MoonLight)
	{
		if (UDirectionalLightComponent* Moon = Cast<UDirectionalLightComponent>(MoonLight->GetLightComponent()))
		{
			const FRotator MoonRot = (-Look.MoonDir).Rotation();
			if (!MoonLight->GetActorRotation().Equals(MoonRot, LightRotationToleranceDeg))
			{
				MoonLight->SetActorRotation(MoonRot);
			}
			Moon->SetIntensity(Look.MoonIntensity);
			Moon->SetLightColor(MoonColor, true);
		}
	}

	// --- Moon key light (Stage 5.6): plain directional light on the same moon direction, the ONLY meaningful light at
	//     night (cool blue, shadow-casting, volumetric scattering so moon shafts appear in fog/mist).
	if (MoonKeyLight)
	{
		if (UDirectionalLightComponent* MoonKey = Cast<UDirectionalLightComponent>(MoonKeyLight->GetLightComponent()))
		{
			const FRotator MoonKeyRot = (-Look.MoonDir).Rotation();
			if (!MoonKeyLight->GetActorRotation().Equals(MoonKeyRot, LightRotationToleranceDeg))
			{
				MoonKeyLight->SetActorRotation(MoonKeyRot);
			}
			MoonKey->SetIntensity(Look.MoonKeyIntensity);
			MoonKey->SetLightColor(MoonColor, true);
		}
	}

	UpdateFarTerrainTint(Look);

	// --- SkyAtmosphere Mie boost around sunrise / sunset: a bright warm (orange / yellow) horizon glow instead of a
	//     dark maroon sky. Quantised so the sky LUTs are not rebuilt every single frame.
	if (SkyAtmosphere)
	{
		if (USkyAtmosphereComponent* Atmo = SkyAtmosphere->GetComponent())
		{
			const float MieScale = AtmosphereMieScatteringScale * FMath::Lerp(1.0f, FMath::Max(GoldenHourMieBoost, 1.0f), Look.GoldenAmt);
			if (LastAppliedMieScale < 0.0f || FMath::Abs(MieScale - LastAppliedMieScale) > FMath::Max(LastAppliedMieScale * 0.04f, 0.0008f))
			{
				LastAppliedMieScale = MieScale;
				Atmo->SetMieScatteringScale(MieScale);
			}
		}
	}

	// --- Height fog: time-dependent density; the colour comes from SkyAtmosphere (warm at dusk, dark blue at night).
	//     SetFogDensity marks the component's render state dirty, so quantise it (0.15 % steps, ~0.00004 absolute
	//     at the 0.0026 day density) instead of re-registering the fog proxy every frame during dusk / night.
	if (HeightFog)
	{
		if (UExponentialHeightFogComponent* Fog = HeightFog->GetComponent())
		{
			if (LastPushedFogDensity < 0.0f || FMath::Abs(Look.FogDensity - LastPushedFogDensity) > FMath::Max(LastPushedFogDensity * 0.0015f, 1.0e-5f))
			{
				LastPushedFogDensity = Look.FogDensity;
				Fog->SetFogDensity(Look.FogDensity);
			}
			Fog->SetFogHeightFalloff(FogHeightFalloff);
			Fog->SetFogMaxOpacity(FogMaxOpacity);
			Fog->SetStartDistance(FogStartDistanceCm);
			Fog->SetFogInscatteringColor(Look.FogInscattering);
			Fog->SetVolumetricFogAlbedo(Look.VolumetricAlbedo);
		}
	}

	// --- Sky light: captured atmosphere times the time-of-day intensity times the Stage 5.8 interior factor
	//     (quantised: 0.0015 == ~0.4 % of the day value / 2.5 % of the night value; SetIntensity triggers the limited
	//     render-state fast update). Outdoors InteriorSkyFactor is exactly 1.0, so the Stage 5.6/5.7 behaviour is unchanged.
	const float InteriorFactor = FMath::Clamp(InteriorSkyFactor, 0.0f, 1.0f);
	const float EffectiveSkyLightIntensity = Look.SkyLightIntensity * InteriorFactor;
	if (SkyLight)
	{
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			if (LastPushedSkyLightIntensity < 0.0f || FMath::Abs(EffectiveSkyLightIntensity - LastPushedSkyLightIntensity) > 0.0015f)
			{
				LastPushedSkyLightIntensity = EffectiveSkyLightIntensity;
				Sky->SetIntensity(EffectiveSkyLightIntensity);
			}
		}
	}

	// --- Post process: exposure clamps, bias, grade.
	if (PostProcess)
	{
		FPostProcessSettings& S = PostProcess->Settings;
		S.bOverride_SceneColorTint = false;
		S.SceneColorTint = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);

		S.bOverride_AutoExposureMinBrightness = true;
		S.AutoExposureMinBrightness = Look.ExposureMinEV;
		S.bOverride_AutoExposureMaxBrightness = true;
		// Stage 5.8: inside a cave / closed room the daytime max EV is capped (Exo.Light.InteriorExposureCapEV) so the
		// histogram meter cannot normalise the dark interior back to daylight; factor 1 (outdoors) leaves it unchanged.
		S.AutoExposureMaxBrightness = ComputeInteriorExposureMaxEV(Look.ExposureMaxEV, Look.ExposureMinEV, InteriorFactor);
		S.bOverride_AutoExposureBias = true;
		S.AutoExposureBias = Look.ExposureBias;

		S.bOverride_ColorSaturation = true;
		S.ColorSaturation = FVector4(Look.Saturation, Look.Saturation, Look.Saturation, 1.0);
		S.bOverride_ColorContrast = true;
		S.ColorContrast = FVector4(Look.Contrast, Look.Contrast, Look.Contrast, 1.0);
		S.bOverride_ColorGainShadows = true;
		S.ColorGainShadows = FVector4(Look.GainShadows.R, Look.GainShadows.G, Look.GainShadows.B, 1.0);
		S.bOverride_ColorGainHighlights = true;
		S.ColorGainHighlights = FVector4(Look.GainHighlights.R, Look.GainHighlights.G, Look.GainHighlights.B, 1.0);
		S.bOverride_WhiteTemp = true;
		S.WhiteTemp = Look.WhiteTemp;

		S.bOverride_VignetteIntensity = true;
		S.VignetteIntensity = Look.Vignette;
		S.bOverride_BloomIntensity = true;
		S.BloomIntensity = Look.Bloom;
		S.bOverride_AmbientOcclusionIntensity = true;
		S.AmbientOcclusionIntensity = Look.AO;
		S.bOverride_Sharpen = true;
		S.Sharpen = FMath::Clamp(Look.Sharpness, 0.0f, 10.0f);
	}

	// Dynamic above-water baseline (what RestoreUnderwaterBaseline() and the underwater blend start from).
	BaseFogDensityValue = Look.FogDensity;
	BaseFogInscatteringLuminance = Look.FogInscattering;
	BaseVolumetricAlbedo = Look.VolumetricAlbedo;
	BaseFogHeightFalloff = FogHeightFalloff;
	BaseFogMaxOpacity = FogMaxOpacity;
	BaseFogStartDistance = FogStartDistanceCm;
}

void AExoWorldEnvironment::ApplyWorldTime(float Hour)
{
	if (!FMath::IsFinite(Hour))
	{
		return;
	}
	const float Wrapped = ExoTime::WrapHours(Hour);
	// A large jump of the clock (ExoSetTime / /time / load) ends a manual SetSunRotation override.
	float Delta = FMath::Fmod(Wrapped - CurrentHour + 12.0f, 24.0f);
	if (Delta < 0.0f)
	{
		Delta += 24.0f;
	}
	Delta -= 12.0f;
	const bool bJump = FMath::Abs(Delta) > 0.2f;

	CurrentHour = Wrapped;
	ComputeTimeLook(CurrentHour, TimeLook);

	if (bManualSunOverride && !bJump)
	{
		// Manual SetSunRotation override: keep the hand-placed sun, only keep TimeLook fresh for the sky visuals.
		return;
	}
	bManualSunOverride = false;
	bTimeInitialized = true;

	if (bUnderwaterApplied)
	{
		// Keep the underwater blend layered over the NEW time-of-day baseline.
		ApplyUnderwaterVisuals(UnderwaterBlend, UnderwaterDepthVis, UnderwaterPressure);
	}
	else
	{
		ApplyBaselineLook(TimeLook);
	}
}

void AExoWorldEnvironment::SetTimeOfDay(float Hour)
{
	if (!FMath::IsFinite(Hour))
	{
		return;
	}
	// A time command always ends a manual sun override.
	bManualSunOverride = false;

	UWorld* World = GetWorld();
	if (UExoTimeSubsystem* Time = World ? World->GetSubsystem<UExoTimeSubsystem>() : nullptr)
	{
		if (Time->IsAuthority())
		{
			// Authority: canonical path - wraps, persists, replicates and calls back into ApplyWorldTime().
			Time->SetTimeOfDayHours(Hour);
			return;
		}
		// Network client: apply locally as a cosmetic override; the replicated server clock re-syncs on the next update.
		ApplyWorldTime(Hour);
		UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: client-local SetTimeOfDay(%.2f) applied (cosmetic; server clock re-syncs)."), Hour);
		return;
	}

	// No time subsystem (editor preview / tests): apply the clock directly.
	ApplyWorldTime(Hour);
}

void AExoWorldEnvironment::InvalidateBaselinePushCache()
{
	LastPushedFogDensity = -1.0f;
	LastPushedSkyLightIntensity = -1.0f;
	LastAppliedMieScale = -1.0f;
	LastFarBrightness = -1.0f;
}

void AExoWorldEnvironment::UpdateSkyLightMotion(float DeltaSeconds)
{
	if (!bBuilt || !SkyLight || bManualSunOverride || !bTimeInitialized)
	{
		return;
	}
	if (CVarExoSkyLightRecapture.GetValueOnGameThread() == 0)
	{
		return; // A/B hook: keep the initial capture only
	}
	const double Now = FPlatformTime::Seconds();
	// Stage 5.7: cadence scales with how fast the sky look actually changes: x0.55 around sunrise/sunset (golden
	// hour: warm horizon glow re-tints the ambient quickly), x2.0 at deep night (dim navy sky, sun below horizon).
	const float Golden = FMath::Clamp(TimeLook.GoldenAmt, 0.0f, 1.0f);
	const float Night = FMath::Clamp(TimeLook.NightAmt, 0.0f, 1.0f);
	const float CadenceScale = FMath::Lerp(1.0f, 0.55f, Golden) * FMath::Lerp(1.0f, 2.0f, FMath::SmoothStep(0.6f, 1.0f, Night));
	const double Interval = static_cast<double>(FMath::Clamp(CVarExoSkyCaptureInterval.GetValueOnGameThread(), 0.2f, 30.0f)) * CadenceScale;
	if (Now - LastSkyLightRearmRealTime < Interval * 0.5)
	{
		return; // cheap early-out: the capture was re-armed very recently
	}
	const float AngleLimit = FMath::Clamp(CVarExoSkyCaptureAngle.GetValueOnGameThread(), 0.1f, 30.0f) * CadenceScale;

	const float SunAngle = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(TimeLook.SunDir, LastCaptureSunDir)), -1.0f, 1.0f)));
	const float MoonAngle = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(TimeLook.MoonDir, LastCaptureMoonDir)), -1.0f, 1.0f)));
	const bool bMoonRelevant = TimeLook.MoonIntensity > SunIntensity * 0.001f || TimeLook.MoonKeyIntensity > SunIntensity * 0.004f;
	const float IntensityDelta = FMath::Abs(TimeLook.SkyLightIntensity - LastCaptureSkyIntensity);
	const float SunDelta = FMath::Abs(TimeLook.SunIntensity - LastCaptureSunIntensity) / FMath::Max(SunIntensity, 1.0f);
	const bool bNeeds = SunAngle >= AngleLimit || (bMoonRelevant && MoonAngle >= AngleLimit) || IntensityDelta > 0.03f || SunDelta > 0.04f;
	if (bNeeds && Now - LastSkyLightRearmRealTime >= Interval)
	{
		// Re-arm the real-time capture: toggling recreates the proxy and resets the FreezeAfterCycles counter so the
		// sky light converges to the new sky and freezes again.
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			LastSkyLightRearmRealTime = Now;
			LastCaptureSunDir = TimeLook.SunDir;
			LastCaptureMoonDir = TimeLook.MoonDir;
			LastCaptureSunIntensity = TimeLook.SunIntensity;
			LastCaptureSkyIntensity = TimeLook.SkyLightIntensity;
			if (Sky->IsRealTimeCaptureEnabled())
			{
				Sky->SetRealTimeCapture(false);
				Sky->SetRealTimeCapture(true);
				Sky->RecaptureSky();
			}
		}
	}
}

float AExoWorldEnvironment::GetSunElevationDegrees() const
{
	return TimeLook.SunElevationDeg;
}

float AExoWorldEnvironment::GetDaylight01() const
{
	return TimeLook.Daylight01;
}

float AExoWorldEnvironment::GetMoonStrength01() const
{
	return TimeLook.MoonStrength01;
}

float AExoWorldEnvironment::GetNightAmount01() const
{
	return TimeLook.NightAmt;
}

FVector AExoWorldEnvironment::GetSunDirectionWorld() const
{
	return TimeLook.SunDir;
}

FVector AExoWorldEnvironment::GetMoonDirectionWorld() const
{
	return TimeLook.MoonDir;
}

void AExoWorldEnvironment::LogSkyState(const TCHAR* Reason) const
{
	const TCHAR* Clouds = (CloudField && CloudField->GetActiveBackendName()) ? CloudField->GetActiveBackendName() : TEXT("none");
	UE_LOG(LogExoRender, Log,
		TEXT("ExoSkyInfo: hour=%.3f sunEl=%.1f moonEl=%.1f daylight=%.2f night=%.2f golden=%.2f moon=%.2f | sunLux=%.0f sunColor=(%.2f,%.2f,%.2f) moonLux=%.0f moonKeyLux=%.0f skyLight=%.2f fogDensity=%.4f mieScale=%.4f farBright=%.2f | EV=[%.2f..%.2f] bias=%.2f | manual=%d timeDriven=%d | clouds=%s stars=%d moonDisc=%d mountainFog=%d (%s)"),
		CurrentHour, TimeLook.SunElevationDeg, TimeLook.MoonElevationDeg, TimeLook.Daylight01, TimeLook.NightAmt, TimeLook.GoldenAmt, TimeLook.MoonStrength01,
		TimeLook.SunIntensity, TimeLook.SunColor.R, TimeLook.SunColor.G, TimeLook.SunColor.B, TimeLook.MoonIntensity, TimeLook.MoonKeyIntensity, TimeLook.SkyLightIntensity, TimeLook.FogDensity, LastAppliedMieScale, TimeLook.FarBrightness,
		TimeLook.ExposureMinEV, TimeLook.ExposureMaxEV, TimeLook.ExposureBias,
		bManualSunOverride ? 1 : 0, bTimeInitialized ? 1 : 0, Clouds,
		(StarDome && StarDome->IsActive()) ? 1 : 0, (StarDome && StarDome->IsMoonActive()) ? 1 : 0, (MountainFog && MountainFog->IsActive()) ? 1 : 0,
		Reason ? Reason : TEXT("log"));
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
			UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: camera ABOVE water - pressure target 0.00, blending back to the current time-of-day grade/fog over %.2f s."), UnderwaterBlendSeconds);
		}
	}
	else if (bCameraUnderwater && FMath::Abs(TargetPressure - LastLoggedPressure) >= 0.08f)
	{
		// Log each meaningful pressure step while underwater (depth/pressure -> effective post-process values).
		LastLoggedPressure = TargetPressure;
		UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: underwater pressure %.2f at depth %.0f cm (vignette %.2f + throb, saturation x%.2f, exposure %.2f EV, AO %.2f, bloom %.2f)."),
			TargetPressure, TargetDepthCm,
			TimeLook.Vignette + UnderwaterPressureVignetteGain * TargetPressure,
			TimeLook.Saturation * FMath::Lerp(1.0f, 1.0f - UnderwaterPressureSaturationDrop, TargetPressure),
			TimeLook.ExposureBias + UnderwaterExposureBias - UnderwaterPressureExposureBias * TargetPressure,
			TimeLook.AO + UnderwaterPressureAOBoost * TargetPressure,
			FMath::Max(0.0f, TimeLook.Bloom + 0.12f - UnderwaterPressureBloomDrop * TargetPressure));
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
			const FLinearColor UnderAlbedo(UnderwaterVolumetricAlbedo);
			// Depth pressure deepens the fog colour slightly (darker, cooler) on top of the A4 blend.
			const FLinearColor PressureFog = UnderwaterFogInscattering * FMath::Lerp(FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), FLinearColor(0.72f, 0.80f, 0.94f, 1.0f), P);
			Fog->SetFogInscatteringColor(FMath::Lerp(BaseFogInscatteringLuminance, FMath::Lerp(UnderwaterFogInscattering, PressureFog, B), B));
			Fog->SetVolumetricFogAlbedo(FMath::Lerp(FLinearColor(BaseVolumetricAlbedo), UnderAlbedo * FMath::Lerp(1.0f, 0.86f, PB), B).ToFColor(false));
		}
	}

	// --- Sky light: reduced so sky fill does not flatten the depth of the underwater scene. Stage 5.8: multiplied
	//     by the interior factor as well (an underwater cave stays dark; open water is unchanged at factor 1).
	if (SkyLight)
	{
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			const float InteriorFactor = FMath::Clamp(InteriorSkyFactor, 0.0f, 1.0f);
			Sky->SetIntensity(FMath::Lerp(TimeLook.SkyLightIntensity, TimeLook.SkyLightIntensity * FMath::Clamp(UnderwaterSkyLightScale, 0.0f, 1.0f), B) * InteriorFactor);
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

		const float SatBase = TimeLook.Saturation * FMath::Lerp(1.0f, UnderwaterSaturationScale, B);
		const float Sat = SatBase * FMath::Lerp(1.0f, 1.0f - UnderwaterPressureSaturationDrop, P);
		S.bOverride_ColorSaturation = true;
		S.ColorSaturation = FVector4(Sat, Sat, Sat, 1.0);

		const float Con = TimeLook.Contrast * FMath::Lerp(1.0f, UnderwaterContrastScale, B);
		S.bOverride_ColorContrast = true;
		S.ColorContrast = FVector4(Con, Con, Con, 1.0);

		// Vignette: A4 underwater base + tunnel-vision pressure gain + a gentle 2.2 Hz "ear throb" at full pressure.
		const UWorld* TickWorld = GetWorld();
		const float Now = TickWorld ? static_cast<float>(TickWorld->GetTimeSeconds()) : 0.0f;
		const float Throb = FMath::Sin(Now * 2.0f * PI * UnderwaterPressurePulseHz) * UnderwaterPressurePulseAmplitude * PB;
		S.bOverride_VignetteIntensity = true;
		S.VignetteIntensity = FMath::Max(0.0f,
			FMath::Lerp(TimeLook.Vignette, UnderwaterVignetteIntensity, B) + UnderwaterPressureVignetteGain * PB + Throb);

		S.bOverride_AutoExposureBias = true;
		S.AutoExposureBias = TimeLook.ExposureBias + UnderwaterExposureBias * B - UnderwaterPressureExposureBias * PB;

		// Stage 5.8: keep the interior daytime max-EV cap in sync while the underwater blend is layered on top.
		S.bOverride_AutoExposureMaxBrightness = true;
		S.AutoExposureMaxBrightness = ComputeInteriorExposureMaxEV(TimeLook.ExposureMaxEV, TimeLook.ExposureMinEV, FMath::Clamp(InteriorSkyFactor, 0.0f, 1.0f));

		S.bOverride_BloomIntensity = true;
		S.BloomIntensity = FMath::Max(0.0f, TimeLook.Bloom + 0.12f * B - UnderwaterPressureBloomDrop * PB);

		// SSAO strengthens in the deep (contact shadows tighten -> heavier, more enclosed feeling).
		S.bOverride_AmbientOcclusionIntensity = true;
		S.AmbientOcclusionIntensity = TimeLook.AO + UnderwaterPressureAOBoost * PB;

		S.bOverride_Sharpen = true;
		S.Sharpen = FMath::Clamp(FMath::Lerp(TimeLook.Sharpness, TimeLook.Sharpness * 0.65f, B), 0.0f, 10.0f);
	}
}

void AExoWorldEnvironment::RestoreUnderwaterBaseline()
{
	// Restore the CURRENT time-of-day look (not the old static Stage-1 constants): ApplyBaselineLook pushes TimeLook
	// to fog, sky light and post process and refreshes the dynamic Base* fields. Stage 5.7: the underwater blend
	// overwrote fog density / sky-light intensity, so drop the quantised-write caches to force a full re-push.
	InvalidateBaselinePushCache();
	ApplyBaselineLook(TimeLook);
	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: underwater overrides restored to the current time-of-day baseline at %.2f h (fog density %.4f, falloff %.3f, maxOpacity %.2f, start %.0f cm, skylight %.2f, saturation %.2f, contrast %.2f, vignette %.2f, bias %.2f, EV [%.2f..%.2f])."),
		CurrentHour, TimeLook.FogDensity, FogHeightFalloff, FogMaxOpacity, FogStartDistanceCm, TimeLook.SkyLightIntensity, TimeLook.Saturation, TimeLook.Contrast, TimeLook.Vignette, TimeLook.ExposureBias, TimeLook.ExposureMinEV, TimeLook.ExposureMaxEV);
}

// ===========================================================================
// Stage 5.8 (Agent LIGHT-INTERIOR): interior / cave ambient occlusion - see Docs/STAGE_5_8_INTERIOR_LIGHTING.md
// ===========================================================================
void AExoWorldEnvironment::UpdateInteriorLighting(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World || !bBuilt || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}

	const bool bEnabled = CVarExoLightInteriorOcclusion.GetValueOnGameThread() != 0;
	const float MinSky = GetInteriorMinSky();
	const float Tau = FMath::Clamp(CVarExoLightInteriorSmoothSeconds.GetValueOnGameThread(), 0.05f, 3.0f);
	const float Hz = FMath::Clamp(CVarExoLightInteriorProbeHz.GetValueOnGameThread(), 1.0f, 30.0f);
	const bool bDebug = CVarExoLightInteriorDebug.GetValueOnGameThread() != 0;

	// --- Probe (throttled): local player camera only. No camera (menu / spectator without a view) = open sky.
	InteriorProbeTimer -= FMath::Max(DeltaSeconds, 0.0f);
	if (InteriorProbeTimer <= 0.0f)
	{
		InteriorProbeTimer = 1.0f / Hz;
		if (!bEnabled)
		{
			InteriorSkyVisibility = 1.0f;
			InteriorTargetFactor = 1.0f;
		}
		else
		{
			FVector CameraLocation = FVector::ZeroVector;
			bool bHasCamera = false;
			if (const APlayerController* PC = World->GetFirstPlayerController())
			{
				if (PC->PlayerCameraManager)
				{
					CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
					bHasCamera = !CameraLocation.ContainsNaN();
				}
			}
			if (bHasCamera)
			{
				const float RayLength = FMath::Clamp(CVarExoLightInteriorRayLengthCm.GetValueOnGameThread(), 400.0f, 8000.0f);
				int32 OccludedRays = 0;
				int32 TotalRays = 0;
				InteriorSkyVisibility = ExoInterior::ProbeSkyVisibility(World, CameraLocation, RayLength, /*MinStepCm*/ 25.0f, /*MaxStepCm*/ 250.0f, &OccludedRays, &TotalRays);
				InteriorTargetFactor = ExoInterior::ComputeSkyFactor(InteriorSkyVisibility, MinSky);
				if (bDebug)
				{
					UE_LOG(LogExoRender, Log, TEXT("ExoInterior: probe camera=(%.0f,%.0f,%.0f) occluded=%d/%d visibility=%.3f -> targetFactor=%.3f"),
						CameraLocation.X, CameraLocation.Y, CameraLocation.Z, OccludedRays, TotalRays, InteriorSkyVisibility, InteriorTargetFactor);
				}
			}
			else
			{
				InteriorSkyVisibility = 1.0f;
				InteriorTargetFactor = 1.0f;
			}
		}
	}

	// --- Smooth + quantise (0.005): only push when the bucket changes (no per-frame render-state dirties outdoors).
	InteriorSmoothFactor = ExoInterior::SmoothFactor(InteriorSmoothFactor, InteriorTargetFactor, DeltaSeconds, Tau);
	const float Quantised = ExoInterior::QuantizeFactor(InteriorSmoothFactor, 0.005f);
	if (Quantised != InteriorSkyFactor)
	{
		const float Previous = InteriorSkyFactor;
		InteriorSkyFactor = Quantised;
		if (bUnderwaterApplied)
		{
			ApplyUnderwaterVisuals(UnderwaterBlend, UnderwaterDepthVis, UnderwaterPressure);
		}
		else
		{
			ApplyInteriorVisuals();
		}
		if (bDebug)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoInterior: skyFactor %.3f -> %.3f (visibility %.3f) | skyLight %.3f (base %.3f) | exposureMaxEV %.2f (base %.2f, cap %.2f)"),
				Previous, InteriorSkyFactor, InteriorSkyVisibility,
				TimeLook.SkyLightIntensity * InteriorSkyFactor, TimeLook.SkyLightIntensity,
				ComputeInteriorExposureMaxEV(TimeLook.ExposureMaxEV, TimeLook.ExposureMinEV, InteriorSkyFactor),
				TimeLook.ExposureMaxEV, CVarExoLightInteriorExposureCapEV.GetValueOnGameThread());
		}
		const int32 State = InteriorSkyFactor < 0.999f ? 1 : 0;
		if (State != InteriorDebugLastState)
		{
			InteriorDebugLastState = State;
			if (State == 1)
			{
				UE_LOG(LogExoRender, Log, TEXT("ExoInterior: entering shade/enclosure - skylight scaled to %.2f (visibility %.2f), daytime exposure max EV capped to %.2f."),
					InteriorSkyFactor, InteriorSkyVisibility, ComputeInteriorExposureMaxEV(TimeLook.ExposureMaxEV, TimeLook.ExposureMinEV, InteriorSkyFactor));
			}
			else
			{
				UE_LOG(LogExoRender, Log, TEXT("ExoInterior: open sky visible again - skylight restored to %.2f (visibility %.2f), exposure clamp %.2f."),
					TimeLook.SkyLightIntensity * InteriorSkyFactor, InteriorSkyVisibility, TimeLook.ExposureMaxEV);
			}
		}
	}
}

void AExoWorldEnvironment::ApplyInteriorVisuals()
{
	// Deliberately narrow: only the two values the interior factor owns (sky light intensity, daytime exposure max EV).
	// Sun/moon/fog/atmosphere are untouched, so this is safe during a manual SetSunRotation override and never
	// re-dirties the Stage 5.7 quantised fog / sky-capture state.
	const float Factor = FMath::Clamp(InteriorSkyFactor, 0.0f, 1.0f);
	if (SkyLight && !bUnderwaterApplied)
	{
		if (USkyLightComponent* Sky = SkyLight->GetLightComponent())
		{
			const float Effective = TimeLook.SkyLightIntensity * Factor;
			if (LastPushedSkyLightIntensity < 0.0f || FMath::Abs(Effective - LastPushedSkyLightIntensity) > 0.0015f)
			{
				LastPushedSkyLightIntensity = Effective;
				Sky->SetIntensity(Effective);
			}
		}
	}
	if (PostProcess)
	{
		FPostProcessSettings& S = PostProcess->Settings;
		S.bOverride_AutoExposureMaxBrightness = true;
		S.AutoExposureMaxBrightness = ComputeInteriorExposureMaxEV(TimeLook.ExposureMaxEV, TimeLook.ExposureMinEV, Factor);
	}
}

void AExoWorldEnvironment::BuildEnvironment()
{
	if (bBuilt)
	{
		return;
	}
	bBuilt = true;

	// Sky atmosphere first: the sky light captures it and the sun + dim atmosphere moon are flagged as atmosphere lights.
	BuildSun();
	BuildMoon();
	BuildMoonKey();
	BuildSkyAtmosphere();
	BuildSkyLight();
	BuildHeightFog();
	BuildPostProcess();

	// Baseline look for the initial clock (08:30) until the time subsystem pushes its own state.
	CurrentHour = ExoTime::DefaultStartHour;
	ComputeTimeLook(CurrentHour, TimeLook);
	ApplyBaselineLook(TimeLook);
	LastCaptureSunDir = TimeLook.SunDir;
	LastCaptureMoonDir = TimeLook.MoonDir;
	LastCaptureSunIntensity = TimeLook.SunIntensity;
	LastCaptureSkyIntensity = TimeLook.SkyLightIntensity;
	LastSkyLightRearmRealTime = FPlatformTime::Seconds();

	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: built (Stage 5.5 dynamic sky: initial clock %.2f h, sun %.0f lux pitch %.0f yaw %.0f, moonLux %.0f, skylight %.2f, fog %.4f, sharpen %.2f, grain %.2f, bloom %.2f, contrast %.2f, AO %.2f, exposureBias %.2f EV, EV clamp [%.1f..%.1f])."),
		CurrentHour, TimeLook.SunIntensity, SunLight ? SunLight->GetActorRotation().Pitch : SunPitchDegrees, SunLight ? SunLight->GetActorRotation().Yaw : SunYawDegrees,
		TimeLook.MoonIntensity, TimeLook.SkyLightIntensity, TimeLook.FogDensity, Sharpness, FilmGrainIntensity, TimeLook.Bloom, TimeLook.Contrast, TimeLook.AO, TimeLook.ExposureBias, TimeLook.ExposureMinEV, TimeLook.ExposureMaxEV);
}

void AExoWorldEnvironment::BuildSkyVisuals()
{
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}
	StarDome = AExoStarDome::EnsureForWorld(World, this);
	CloudField = AExoCloudField::EnsureForWorld(World, this);
	MountainFog = AExoMountainFog::EnsureForWorld(World, this);

	// Push the current time to the visuals right away.
	if (StarDome)
	{
		StarDome->ApplySkyTime(CurrentHour, TimeLook.NightAmt, 1.0f);
	}
	if (MountainFog)
	{
		MountainFog->ApplySkyTime(CurrentHour, TimeLook.NightAmt, TimeLook.GoldenAmt, TimeLook.SunIntensity / FMath::Max(SunIntensity, 1.0f));
	}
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
	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: render state: sky clouds=%s r.VolumetricCloud=%s shadowMap=%s skyAO=%s shadowMapRes=%s skyAORes=%s viewRayMax=%s shadowViewRayMax=%s r.VolumetricRenderTarget=%s Exo.Sky.Clouds=%s Exo.Sky.CloudQuality=%s"),
		CloudField ? *CloudField->DescribeActiveBackend() : TEXT("<none>"),
		*GetCVarText(TEXT("r.VolumetricCloud")),
		*GetCVarText(TEXT("r.VolumetricCloud.ShadowMap")),
		*GetCVarText(TEXT("r.VolumetricCloud.SkyAO")),
		*GetCVarText(TEXT("r.VolumetricCloud.ShadowMap.MaxResolution")),
		*GetCVarText(TEXT("r.VolumetricCloud.SkyAO.MaxResolution")),
		*GetCVarText(TEXT("r.VolumetricCloud.ViewRaySampleMaxCount")),
		*GetCVarText(TEXT("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount")),
		*GetCVarText(TEXT("r.VolumetricRenderTarget")),
		*GetCVarText(TEXT("Exo.Sky.Clouds")),
		*GetCVarText(TEXT("Exo.Sky.CloudQuality")));
	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: render state: interior occlusion: Exo.Light.InteriorOcclusion=%s minSky=%s probeHz=%s rayLengthCm=%s smoothSeconds=%s exposureCapEV=%s | current factor=%.3f visibility=%.3f"),
		*GetCVarText(TEXT("Exo.Light.InteriorOcclusion")),
		*GetCVarText(TEXT("Exo.Light.InteriorMinSky")),
		*GetCVarText(TEXT("Exo.Light.InteriorProbeHz")),
		*GetCVarText(TEXT("Exo.Light.InteriorRayLengthCm")),
		*GetCVarText(TEXT("Exo.Light.InteriorSmoothSeconds")),
		*GetCVarText(TEXT("Exo.Light.InteriorExposureCapEV")),
		InteriorSkyFactor, InteriorSkyVisibility);
	UE_LOG(LogExoRender, Log, TEXT("ExoWorldEnvironment: render state: sky capture: realTimeCapture=%s freezeAfterCycles=%s skyLightRecapture=%s captureInterval=%s captureAngle=%s | mountainFog=%s puffs=%d/%d"),
		*GetCVarText(TEXT("r.SkyLight.RealTimeReflectionCapture")),
		*GetCVarText(TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles")),
		*GetCVarText(TEXT("Exo.Sky.SkyLightRecapture")),
		*GetCVarText(TEXT("Exo.Sky.CaptureIntervalSeconds")),
		*GetCVarText(TEXT("Exo.Sky.CaptureAngleDegrees")),
		MountainFog ? TEXT("on") : TEXT("none"),
		MountainFog ? MountainFog->GetPuffBudgetLastApplied() : 0,
		MountainFog ? MountainFog->GetActiveBankCount() : 0);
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
		Sun->SetLightColor(SunColor, true);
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

void AExoWorldEnvironment::BuildMoon()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Stage 5.5: second movable directional light = moon (UE's "second atmosphere light" setup).
	// AtmosphereSunLightIndex 1 makes SkyAtmosphere render a moon disc on the opposite arc and scatter a cool
	// moonlit sky; the light itself lights the landscape with dynamic shadows at night.
	FActorSpawnParameters Params = MakeEnvSpawnParams();
	MoonLight = World->SpawnActor<ADirectionalLight>(
		ADirectionalLight::StaticClass(),
		FVector(0.0, 0.0, 4200.0),
		FRotator(50.0f, 0.0f, 0.0f),
		Params);
	if (!MoonLight)
	{
		return;
	}
	if (USceneComponent* Root = MoonLight->GetRootComponent())
	{
		Root->SetMobility(EComponentMobility::Movable);
	}
	if (UDirectionalLightComponent* Moon = Cast<UDirectionalLightComponent>(MoonLight->GetLightComponent()))
	{
		Moon->SetMobility(EComponentMobility::Movable);
		Moon->SetIntensity(0.0f);
		Moon->SetLightColor(MoonColor, true);
		// Stage 5.6: the ATMOSPHERE moon only feeds a dim navy sky / ambient tint (220 lux). It casts no shadows and no
		// volumetric shafts - the shadow-casting light at night is the separate MoonKeyLight (BuildMoonKey).
		Moon->SetCastShadows(false);
		Moon->SetCastVolumetricShadow(false);
		Moon->SetAtmosphereSunLight(true);
		Moon->SetAtmosphereSunLightIndex(1);
		// No giant atmosphere "sun" disc for the moon light: only its scattering contribution stays; the visible moon is
		// the explicit lunar disc mesh (AExoStarDome::MoonComponent).
		Moon->SetAtmosphereSunDiskColorScale(FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
		Moon->SetIndirectLightingIntensity(0.0f);
		Moon->SetVolumetricScatteringIntensity(0.0f);
		Moon->SetSpecularScale(0.0f);
		Moon->SetEnableLightShaftOcclusion(true);
	}
}

void AExoWorldEnvironment::BuildMoonKey()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Stage 5.6: the moon as the actual night light source - a plain movable directional light (NOT an atmosphere
	// light) on the moon direction: cool blue, 1320 lux at deep night, dynamic shadows + volumetric shafts, so the
	// whole world (terrain, vegetation, blocks, characters, water, fog, clouds) is illuminated by the moon alone.
	FActorSpawnParameters Params = MakeEnvSpawnParams();
	MoonKeyLight = World->SpawnActor<ADirectionalLight>(
		ADirectionalLight::StaticClass(),
		FVector(0.0, 0.0, 4400.0),
		FRotator(50.0f, 0.0f, 0.0f),
		Params);
	if (!MoonKeyLight)
	{
		return;
	}
	if (USceneComponent* Root = MoonKeyLight->GetRootComponent())
	{
		Root->SetMobility(EComponentMobility::Movable);
	}
	if (UDirectionalLightComponent* MoonKey = Cast<UDirectionalLightComponent>(MoonKeyLight->GetLightComponent()))
	{
		MoonKey->SetMobility(EComponentMobility::Movable);
		MoonKey->SetIntensity(0.0f);
		MoonKey->SetLightColor(MoonColor, true);
		MoonKey->SetCastShadows(true);
		MoonKey->SetCastVolumetricShadow(true);
		MoonKey->SetAtmosphereSunLight(false);
		MoonKey->SetDynamicShadowDistanceMovableLight(MoonDynamicShadowDistanceCm);
		MoonKey->SetDynamicShadowCascades(3);
		MoonKey->SetIndirectLightingIntensity(1.0f);
		MoonKey->SetVolumetricScatteringIntensity(0.7f);
		MoonKey->SetLightSourceAngle(0.8f);
		MoonKey->SetEnableLightShaftOcclusion(false);
		MoonKey->SetSpecularScale(0.9f);
		MoonKey->bCastVolumetricShadow = true;
	}
}

void AExoWorldEnvironment::UpdateFarTerrainTint(const FTimeLook& Look)
{
	if (LastFarBrightness >= 0.0f
		&& FMath::IsNearlyEqual(LastFarBrightness, Look.FarBrightness, 0.004f)
		&& LastFarHazeColor.Equals(Look.FarHazeColor, 0.004f))
	{
		return;
	}
	if (!FarTerrainMID.IsValid())
	{
		UWorld* World = GetWorld();
		if (!World)
		{
			return;
		}
		AActor* FarActor = FarTerrainActor.Get();
		if (!FarActor)
		{
			for (TActorIterator<AExoFarTerrainActor> It(World); It; ++It)
			{
				FarActor = *It;
				FarTerrainActor = FarActor;
				break;
			}
		}
		if (!FarActor)
		{
			return;
		}
		UProceduralMeshComponent* Mesh = FarActor->FindComponentByClass<UProceduralMeshComponent>();
		UMaterialInterface* Mat = Mesh ? Mesh->GetMaterial(0) : nullptr;
		FarTerrainMID = Cast<UMaterialInstanceDynamic>(Mat);
		if (!FarTerrainMID.IsValid())
		{
			return;
		}
	}
	if (UMaterialInstanceDynamic* MID = FarTerrainMID.Get())
	{
		MID->SetVectorParameterValue(TEXT("HazeColor"), Look.FarHazeColor);
		MID->SetScalarParameterValue(TEXT("Brightness"), Look.FarBrightness);
		LastFarHazeColor = Look.FarHazeColor;
		LastFarBrightness = Look.FarBrightness;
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
		// Physical sky driven by the two directional lights flagged with bAtmosphereSunLight (sun index 0, moon index 1).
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

		// Capture the exact above-water baseline so the underwater blend (UpdateUnderwater) restores these values;
		// ApplyWorldTime() refreshes them for the current time of day.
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

	// --- Exposure: histogram auto exposure clamped to the dim-lux range of the sun (day values here, blended in ApplyBaselineLook).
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
	// Stage 5.5: external SetSunRotation is a MANUAL override of the time-driven sun. The clock keeps running (and the
	// sky visuals keep following it) but the lights stay hand-placed until the next SetTimeOfDay / big clock jump.
	bManualSunOverride = true;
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
				LastSkyLightRearmRealTime = FPlatformTime::Seconds();
			}
		}
	}
}

float AExoWorldEnvironment::GetSunPitch() const
{
	return SunLight ? SunLight->GetActorRotation().Pitch : SunPitchDegrees;
}

float AExoWorldEnvironment::GetSunYaw() const
{
	return SunLight ? SunLight->GetActorRotation().Yaw : SunYawDegrees;
}
