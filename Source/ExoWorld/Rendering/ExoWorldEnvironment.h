#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoWorldEnvironment.generated.h"

class ADirectionalLight;
class ASkyLight;
class ASkyAtmosphere;
class AExponentialHeightFog;
class APostProcessVolume;
class AExoStarDome;
class AExoCloudField;
class AExoMountainFog;

/**
 * Self-contained outdoor lighting rig for ExoWorld.
 *
 * The map is intentionally empty: the first caller (AExoGameMode on the server/standalone, or the local
 * AExoPlayerController on a network client) calls EnsureForWorld(), which spawns this actor locally
 * (never replicated). On BeginPlay it spawns and owns the rendering actors:
 *
 *   ADirectionalLight        Movable SUN: follows the celestial arc, warm at the horizon -> neutral white at noon,
 *                            60000 lux at high sun, 0 below the horizon; AtmosphereSunLight index 0 (sun disc).
 *   ADirectionalLight        Movable MOON (Stage 5.5): opposite arc, cool blue-white, ~8.5 % of the sun, atmosphere
 *                            sun light index 1 (renders the moon disc and moonlit sky), shadows + volumetric shafts.
 *   ASkyAtmosphere           Physical sky that follows the sun and moon (Rayleigh + Mie).
 *   ASkyLight                Movable real-time capture sky light fed by the atmosphere; the capture is re-armed
 *                            (throttled) whenever the celestial bodies moved, so ambient follows the time of day.
 *   AExponentialHeightFog    Thin aerial perspective + short-range volumetric fog for light shafts.
 *   APostProcessVolume       Unbound grade: auto exposure clamp (blended day/night), bloom, vignette, no film grain,
 *                            AO, Lumen short-range AO, tonemapper sharpening, contrast + warm/cool split grade.
 *
 * Stage 5.5 (Agent SKY, STAGE_5_5_SKY.md):
 *   - DAY/NIGHT: UExoTimeSubsystem owns the clock (server-authoritative, replicated, persisted) and calls
 *     ApplyWorldTime(Hour). ApplyWorldTime computes the celestial look (sun/moon direction, light color/intensity,
 *     sky light, fog density, exposure range, grade) and applies it to the rig. SetTimeOfDay(Hour) forwards to the
 *     subsystem on the authority; SetSunRotation(Pitch, Yaw) is kept as a manual override (pauses the time-driven
 *     sun until the next SetTimeOfDay / ApplyWorldTime).
 *   - BeginPlay also spawns the local-only sky visuals: AExoStarDome (procedural star field on a far dome that
 *     rotates with the celestial pole and fades in at night), AExoCloudField (VolumetricCloud with
 *     /Game/Sky/MI_ExoClouds, quality-scaled by preset + Exo.Sky.Clouds / Exo.Sky.CloudQuality) and
 *     AExoMountainFog (pooled soft mist banks in valleys / on slopes around the player, time-of-day driven).
 *
 * Lumen GI/reflections, Virtual Shadow Maps and volumetric fog are enabled globally in Config/DefaultEngine.ini.
 * Stage 2.5 clarity/perf pass: the defaults below were tuned for a crisp native-resolution (no upscaling) image
 * with deep shadows; see RENDERING_QUALITY.md for the measurements and how to tune them.
 * All tunables are UPROPERTYs so they can be changed in a Blueprint child or in the details panel; they are
 * read in BuildEnvironment() when the rig is created.
 *
 * Stage 3 water visuals (Agent A4, WATER_RENDERING.md):
 *   - Tick runs UpdateUnderwater(): queries UExoWaterSubsystem::QueryWaterAt(camera) and blends a subtle teal-green
 *     post-process, denser depth-scaled height fog, dimmer sky light and higher vignette while the camera is
 *     submerged (smoothstep over 0..25 cm submersion, 0.25 s interpolation). When above water the current
 *     time-of-day baseline (TimeLook) is restored; M's above-water tuning is never overwritten.
 *   - Stage 3 ear-pressure visuals (Agent A9, WATER_AUDIO.md / WATER_RENDERING.md addendum): the same query drives
 *     Pressure = saturate((SubmersionCm - 70) / 1200) (0 below 0.7 m, 1 at >= 12.7 m; see ExoWaterAudio.h). As
 *     pressure rises the underwater grade gets tunnel vision (vignette +0.30 at full pressure with a +/-0.03
 *     throb at 2.2 Hz), slightly desaturated/darker/bluer, less bloom, more SSAO and a little darker exposure.
 *     The effect is ~0 at 1 m, subtle at 2 m and clearly visible from ~3-5 m; everything is derived from the
 *     time-of-day baseline and fully restored by RestoreUnderwaterBaseline() on surfacing.
 *
 * Stage 5.8 interior / cave lighting (Agent LIGHT-INTERIOR, Docs/STAGE_5_8_INTERIOR_LIGHTING.md):
 *   - Root cause: runtime voxel PMC chunks have no mesh distance field (absent from the Lumen scene / Global SDF) and
 *     structure blocks are runtime ISM instances, so the real-time-capture sky light (ambient) + Lumen indirect have no
 *     occlusion inside caves / closed rooms. Direct sun/moon shadows (VSM) already work.
 *   - Fix: Tick runs UpdateInteriorLighting(): at Exo.Light.InteriorProbeHz (10 Hz) ExoInterior::ProbeSkyVisibility casts
 *     13 cosine-weighted upward rays from the local player camera against loaded voxel SDFs + structure occupancy
 *     lattices; the weighted sky visibility maps to InteriorSkyFactor (1 = open sky .. Exo.Light.InteriorMinSky 0.08),
 *     smoothed (Exo.Light.InteriorSmoothSeconds 0.35 s) and quantised (0.005). The sky light intensity is multiplied by
 *     it and the daytime auto-exposure max EV is capped (Exo.Light.InteriorExposureCapEV 13.2) while enclosed, so the
 *     histogram meter cannot normalise a dark room back to daylight. Outdoors the factor is exactly 1.0 (no change to
 *     the Stage 5.6 look, no per-frame render-state pushes - Stage 5.7 caches stay intact). Cvars: Exo.Light.Interior*
 *     (Occlusion, MinSky, ProbeHz, RayLengthCm, SmoothSeconds, ExposureCapEV, Debug).
 */
UCLASS(Blueprintable)
class EXOWORLD_API AExoWorldEnvironment : public AActor
{
	GENERATED_BODY()

public:
	AExoWorldEnvironment();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	/**
	 * Returns the environment actor for World, spawning it locally when missing.
	 * Safe to call before or after the world has begun play; never replicates; returns null on dedicated servers.
	 */
	static AExoWorldEnvironment* EnsureForWorld(UWorld* World);

	// ------------------------------------------------------------------ Accessors
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	ADirectionalLight* GetSunLight() const { return SunLight; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	ADirectionalLight* GetMoonLight() const { return MoonLight; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	ASkyLight* GetSkyLight() const { return SkyLight; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	ASkyAtmosphere* GetSkyAtmosphere() const { return SkyAtmosphere; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	AExponentialHeightFog* GetHeightFog() const { return HeightFog; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	APostProcessVolume* GetPostProcess() const { return PostProcess; }

	/** Stage 5.5 sky visuals owned by this rig (local-only, null on dedicated servers). */
	AExoStarDome* GetStarDome() const { return StarDome; }
	AExoCloudField* GetCloudField() const { return CloudField; }
	AExoMountainFog* GetMountainFog() const { return MountainFog; }

	/** Sets the sun rotation in degrees (MANUAL override: pauses the time-driven sun until the next SetTimeOfDay/ApplyWorldTime). */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Environment")
	void SetSunRotation(float Pitch, float Yaw);

	/**
	 * Time-of-day entry point kept for ExoSetTime and existing callers. On the authority it forwards to
	 * UExoTimeSubsystem::SetTimeOfDayHours (wraps, persists, replicates, clears the manual override); on a network
	 * client it applies the hour locally as a cosmetic override (the server clock re-syncs on the next update);
	 * without a time subsystem (editor / tests) it applies ApplyWorldTime(Hour) directly.
	 */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Environment")
	void SetTimeOfDay(float Hour);

	/** Stage 5.5: applies the canonical world clock (hours 0..24) to lights, atmosphere, sky light, fog, exposure, grade and sky visuals. Clears the manual sun override. */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Environment")
	void ApplyWorldTime(float Hour);

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetSunPitch() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetSunYaw() const;

	/** True once the child lighting actors exist. */
	bool IsBuilt() const { return bBuilt; }

	// ------------------------------------------------------------------ Time-of-day state (Stage 5.5)
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	float GetWorldTimeHours() const { return CurrentHour; }

	/** Sun elevation in degrees (negative at night). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	float GetSunElevationDegrees() const;

	/** 0 at night (sun at/below horizon), 1 at high sun; smooth. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	float GetDaylight01() const;

	/** 0..1 moon visibility (1 at deep night with the moon up, 0 in daytime). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	float GetMoonStrength01() const;

	/** 0 in daylight .. 1 at deep night (drives exposure, grade and sky visuals). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	float GetNightAmount01() const;

	/** Unit vector towards the sun in world space (below the horizon at night). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	FVector GetSunDirectionWorld() const;

	/** Unit vector towards the moon in world space. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Sky")
	FVector GetMoonDirectionWorld() const;

	/** True while a manual SetSunRotation override is active (time-driven sun paused). */
	bool IsTimeDriven() const { return !bManualSunOverride && bTimeInitialized; }

	/** Logs one line with the current sky/time state (ExoSkyInfo). */
	void LogSkyState(const TCHAR* Reason) const;

	// ------------------------------------------------------------------ Interior / cave lighting (Stage 5.8, Agent LIGHT-INTERIOR)
	/**
	 * Current smoothed skylight multiplier driven by the upward sky-visibility probe (ExoInteriorProbe.h):
	 * 1.0 = open sky (outdoor look untouched; also the value when the probe is disabled or has no local camera),
	 * down to Exo.Light.InteriorMinSky (default 0.08) inside a closed structure or deep cave. Quantised to 0.005.
	 */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Light")
	float GetInteriorSkyFactor() const { return InteriorSkyFactor; }

	/** Raw weighted sky visibility of the latest probe (1 = all probe rays reached the sky, 0 = fully blocked). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Light")
	float GetInteriorSkyVisibility01() const { return InteriorSkyVisibility; }

	/** True while the interior probe dims the ambient (skylight factor below 1). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Light")
	bool IsInteriorOccluded() const { return InteriorSkyFactor < 0.999f; }

	// ------------------------------------------------------------------ Underwater (Stage 3, Agent A4)
	/** True while the local camera is below a water surface (raw query, independent of the blend). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	bool IsCameraUnderwater() const { return bCameraUnderwater; }

	/** Current smoothed underwater blend 0..1 (1 = fully submerged beyond 25 cm). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetUnderwaterBlend() const { return UnderwaterBlend; }

	/** Current camera submersion depth below the water surface in cm (0 when above water). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetUnderwaterDepthCm() const { return UnderwaterDepthCm; }

	/** Smoothed ear-pressure factor 0..1 from camera submersion depth (0 below 0.7 m, 1 at >= 12.7 m; A9). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetEarPressure() const { return UnderwaterPressure; }

	/**
	 * Underwater visual tunables (see WATER_RENDERING.md "Underwater visual"). While the camera is submerged the
	 * environment blends these over the current time-of-day grade/fog/sky settings; when it surfaces the current
	 * time-of-day values are restored. Nothing here changes the above-water look.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	FLinearColor UnderwaterTint = FLinearColor(0.55f, 0.85f, 0.80f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterSaturationScale = 0.72f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterContrastScale = 0.86f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterVignetteIntensity = 0.48f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterExposureBias = -0.35f;

	/**
	 * Underwater height-fog density at the surface (UE ExponentialHeightFog units; internally divided by 1000 per cm
	 * and evaluated as 2^(-density/1000 * distance_cm): 0.35 keeps ~70 % visibility at 20 m, ~48 % at 30 m).
	 * Scales up with camera submersion depth by UnderwaterFogDensityPerMetre.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterFogDensityAtSurface = 0.35f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterFogDensityPerMetre = 0.10f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterFogMaxDensity = 1.25f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterFogStartDistanceCm = 60.0f;

	/** Height falloff used underwater: nearly uniform so depth matters, not height above the fog actor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterFogHeightFalloff = 0.004f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	FLinearColor UnderwaterFogInscattering = FLinearColor(0.08f, 0.30f, 0.32f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	FColor UnderwaterVolumetricAlbedo = FColor(120, 200, 195, 255);

	/** Sky light intensity multiplier underwater (reduced so sky fill does not flatten the blue-green depth). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterSkyLightScale = 0.35f;

	/** Time to blend fully in or out (s). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterBlendSeconds = 0.25f;

	/** Submersion depth (cm) over which the underwater blend ramps 0 -> 1 (smoothstep). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater")
	float UnderwaterSurfaceRampCm = 25.0f;

	// ---- Depth pressure (A9): extra post-process layered on top of the underwater grade as Pressure 0 -> 1.
	//      Pressure = saturate((SubmersionCm - 70) / 1200) (ExoWaterAudio.h); all extras scale with Pressure * Blend.

	/** Extra vignette (tunnel vision) at full pressure. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressureVignetteGain = 0.30f;

	/** Amplitude of the 2.2 Hz ear-throb vignette modulation at full pressure (+/-). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressurePulseAmplitude = 0.03f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressurePulseHz = 2.2f;

	/** Fractional saturation removed on top of the underwater base at full pressure (0.25 -> x0.75). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressureSaturationDrop = 0.25f;

	/** Extra negative exposure bias (EV) at full pressure. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressureExposureBias = 0.25f;

	/** Bloom removed at full pressure (never below 0). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressureBloomDrop = 0.10f;

	/** Added SSAO intensity at full pressure. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	float UnderwaterPressureAOBoost = 0.35f;

	/** Multiplicative tint applied to SceneColorTint at full pressure: darker + bluer. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Underwater|Pressure")
	FLinearColor UnderwaterPressureTint = FLinearColor(0.78f, 0.86f, 0.98f, 1.0f);

	// ------------------------------------------------------------------ Sun & sky tunables
	/** Sun illuminance in lux at high sun (noon). Dusk/dawn and night are derived in ApplyWorldTime(). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunIntensity = 60000.0f;

	/** Legacy static key light colour (fallback before the first ApplyWorldTime). The time-driven colour ramps from warm orange at the horizon to neutral white at noon. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	FLinearColor SunColor = FLinearColor(1.0f, 0.92f, 0.81f);

	/**
	 * Stage 5.6: the moon is split into two directional lights sharing the moon direction:
	 *   - MoonLight  = atmosphere light index 1 at a TINY intensity (MoonIntensityRatio 0.0037 = 220 lux): only feeds a
	 *                  dim navy moonlit sky into SkyAtmosphere and the real-time sky-light capture (ambient tint),
	 *   - MoonKeyLight = plain shadow-casting directional light (MoonKeyIntensityRatio 0.022 = 1320 lux): the ONLY
	 *                  meaningful light at night, illuminating terrain / vegetation / blocks / clouds / fog.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float MoonIntensityRatio = 0.0025f;

	/** Moon key light intensity as a fraction of SunIntensity at deep night (0.022 = 1320 lux). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float MoonKeyIntensityRatio = 0.022f;

	/** Cool blue moon colour (sRGB, passed to ULightComponent::SetLightColor). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	FLinearColor MoonColor = FLinearColor(0.42f, 0.60f, 1.0f, 1.0f);

	/** Moon shadow distance (cm): shorter than the sun's so night VSM pages stay cheap. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float MoonDynamicShadowDistanceCm = 14000.0f;

	/**
	 * Legacy static sun rotation (manual fallback before the first ApplyWorldTime / after SetSunRotation).
	 * With the Stage 5.5 clock the sun pitch is -elevation (noon: -61.5) and the yaw follows the celestial arc.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunPitchDegrees = -32.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunYawDegrees = 35.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunDynamicShadowDistanceCm = 30000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunIndirectLightingIntensity = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunVolumetricScatteringIntensity = 1.0f;

	/** Angular diameter of the sun disc in degrees (0.5357 is the real sun; slightly larger for softer shadows). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunSourceAngleDegrees = 0.5357f;

	/**
	 * Stage 5.6 "only sun or moon lights the world": the day sky-light fill was cut from 1.30 to 0.38 so the sun is the
	 * dominant light source and shadows are clearly darker than sunlit surfaces (only a faint readable fill + GI bounce).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float SkyLightIntensity = 0.38f;

	/** Sky light intensity at deep night (tiny: the moon key light is the only meaningful light at night). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float NightSkyLightIntensity = 0.06f;

	/** Golden-hour Mie scattering boost (x on AtmosphereMieScatteringScale at sun ~2 deg): warm / bright horizon glow at sunrise and sunset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float GoldenHourMieBoost = 40.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float SkyLightVolumetricScatteringIntensity = 1.0f;

	/** Colour substituted for the lower hemisphere by the sky light (moss / turf ground bounce, was near-black). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	FLinearColor SkyLowerHemisphereColor = FLinearColor(0.045f, 0.06f, 0.04f, 1.0f);

	/** Reduced Mie haze (0.004 -> 0.0025): distance stays crisp instead of washing out into a white bloom. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float AtmosphereMieScatteringScale = 0.0025f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float AtmosphereRayleighScatteringScale = 0.0331f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float AtmosphereMultiScatteringFactor = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	FColor AtmosphereGroundAlbedo = FColor(88, 82, 70, 255);

	/** Aerial perspective on the sky atmosphere at 65% strength: still atmospheric, less milky. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float AtmosphereAerialPerspectiveDistanceScale = 0.65f;

	// ------------------------------------------------------------------ Fog tunables
	/** Height fog density cut from 0.0045 to 0.0026: thin morning haze that no longer flattens contrast (day value). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogDensity = 0.0026f;

	/** Golden-hour fog density multiplier (warm haze around sunrise / sunset). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float GoldenHourFogDensityScale = 1.65f;

	/** Night fog density multiplier. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float NightFogDensityScale = 1.15f;

	/** Exponential height-fog falloff per metre (density halves roughly every 3.5 m of height). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogHeightFalloff = 0.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogMaxOpacity = 0.65f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogStartDistanceCm = 4500.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogCutoffDistanceCm = 18000.0f;

	/** Volumetric fog only near the player (50 m): the froxel cost scales with the covered screen area. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogVolumetricDistanceCm = 5000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogVolumetricScatteringDistribution = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogVolumetricExtinctionScale = 0.8f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	FColor FogVolumetricAlbedo = FColor(204, 213, 224, 255);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogVolumetricStartDistanceCm = 800.0f;

	// ------------------------------------------------------------------ Post process tunables (day values)
	/**
	 * Auto exposure clamp in EV100 (day values). Stage 5.5 blends the upper clamp down towards NightAutoExposureMaxEV100
	 * at night, so the histogram auto exposure cannot turn moonlit night into daylight.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float AutoExposureMinEV100 = 8.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float AutoExposureMaxEV100 = 15.5f;

	/**
	 * Stage 5.6 night exposure: a narrow EV band [9.6 .. 10.2] (vs day [8.5 .. 15.5]). Measured with the evtest QA mode
	 * (moon key 1320 lux, dim atmosphere moon): EV [15.2..15.9] -> pure black (0.0 % of noon), [12..13] -> 0.6 %,
	 * [10..11] -> 7.3 % of noon, [8..9] -> 37 %. [9.6..10.2] lands the night at ~9-12 % of noon. RAISING the band
	 * makes the night darker; lowering it makes the night brighter.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightAutoExposureMaxEV100 = 10.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightAutoExposureMinEV100 = 9.6f;

	/** -0.5 EV (was -0.4): protects sunlit grass / turquoise highlights from clipping. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float ExposureCompensation = -0.5f;

	/** Auto exposure bias at deep night (EV). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightExposureCompensation = -0.10f;

	/** Subtle bloom only (0.35 -> 0.15): the old value was a large part of the "soapy" glow. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float BloomIntensity = 0.15f;

	/** Night bloom (moon glow, bright stars). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightBloomIntensity = 0.40f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float VignetteIntensity = 0.12f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightVignetteIntensity = 0.18f;

	/** Film grain removed (0.15 -> 0): it added per-pixel noise on top of TSR and the 4K foliage textures. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float FilmGrainIntensity = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float AmbientOcclusionIntensity = 0.85f;

	/** Lumen short-range AO strength (the AO that actually runs while Lumen GI is enabled), 0..1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float LumenAmbientOcclusionIntensity = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float MotionBlurAmount = 0.0f;

	/** Lens flare off (0.1 -> 0): with bloom it veiled bright sky gaps between leaves. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float LensFlareIntensity = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float ColorSaturation = 1.04f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightColorSaturation = 0.82f;

	/** 1.06 -> 1.10: restores mid-tone separation that the fog + bloom veil used to flatten. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float ColorContrast = 1.10f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightColorContrast = 1.07f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float WhiteTemperature = 6300.0f;

	/** Night white balance (cooler). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float NightWhiteTemperature = 9500.0f;

	/**
	 * Tonemapper unsharp-mask strength applied after TSR + tonemapping (0 = off, 0.5 = half, 1 = full).
	 * Fed into FPostProcessSettings::Sharpen (r.Tonemapper.Sharpen stays at -1 = "inherit from post process").
	 * 0.8 was picked from an A/B sweep (0 / 0.4 / 0.65 / 0.9 / 1.2): crisp leaf and grass-blade edges without
	 * the crunch/halo of 1.2.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float Sharpness = 0.8f;

	/** Split-tone: cool (sky-lit) shadows ... */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	FLinearColor ColorGainShadows = FLinearColor(0.97f, 0.99f, 1.03f, 1.0f);

	/** ... and warm (sun-lit) highlights = warm/cool colour depth instead of a flat single tint. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	FLinearColor ColorGainHighlights = FLinearColor(1.03f, 1.01f, 0.975f, 1.0f);

	/** Night split-tone shadows (deeper blue). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	FLinearColor NightColorGainShadows = FLinearColor(0.82f, 0.92f, 1.18f, 1.0f);

	/** Night split-tone highlights (cool moonlit). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	FLinearColor NightColorGainHighlights = FLinearColor(0.88f, 0.96f, 1.16f, 1.0f);

private:
	/** Everything ApplyWorldTime derives from the clock; also the dynamic above-water baseline restored on surfacing. */
	struct FTimeLook
	{
		float SunElevationDeg = 32.0f;
		float MoonElevationDeg = -40.0f;
		float Daylight01 = 1.0f;
		float NightAmt = 0.0f;
		float GoldenAmt = 0.0f;
		float MoonStrength01 = 0.0f;
		FVector SunDir = FVector(0.5, -0.3, 0.5);
		FVector MoonDir = FVector(-0.5, 0.3, -0.5);
		float MoonIntensity = 0.0f;
		float MoonKeyIntensity = 0.0f;
		float SunLightFraction = 1.0f;
		FLinearColor FarHazeColor = FLinearColor(0.07f, 0.23f, 0.32f, 1.0f);
		float FarBrightness = 1.0f;
		float SunIntensity = 60000.0f;
		FLinearColor SunColor = FLinearColor(1.0f, 0.92f, 0.81f, 1.0f);
		float SkyLightIntensity = 1.3f;
		float FogDensity = 0.0026f;
		FLinearColor FogInscattering = FLinearColor::Black;
		FColor VolumetricAlbedo = FColor(204, 213, 224, 255);
		float ExposureMinEV = 8.5f;
		float ExposureMaxEV = 15.5f;
		float ExposureBias = -0.5f;
		float Saturation = 1.04f;
		float Contrast = 1.10f;
		float Vignette = 0.12f;
		float Bloom = 0.15f;
		float AO = 0.85f;
		float Sharpness = 0.8f;
		float WhiteTemp = 6300.0f;
		FLinearColor GainShadows = FLinearColor(0.97f, 0.99f, 1.03f, 1.0f);
		FLinearColor GainHighlights = FLinearColor(1.03f, 1.01f, 0.975f, 1.0f);
	};

	/** Spawns and configures the child lighting actors. Idempotent. */
	void BuildEnvironment();
	void BuildSun();
	void BuildMoon();
	void BuildMoonKey();
	void BuildSkyAtmosphere();
	/** Stage 5.6: drives the far-terrain material's HazeColor / Brightness parameters from the clock (MID on AExoFarTerrainActor). */
	void UpdateFarTerrainTint(const FTimeLook& Look);
	void BuildSkyLight();
	void BuildHeightFog();
	void BuildPostProcess();
	void BuildSkyVisuals();

	/** Pure: derives the full lighting/grade look for an hour (0..24). */
	void ComputeTimeLook(float Hour, FTimeLook& Out) const;

	/** Pushes a look (time-of-day baseline) to sun, moon, fog, sky light and post process. */
	void ApplyBaselineLook(const FTimeLook& Look);

	/** Re-arms the real-time sky light capture when the sun/moon moved enough (throttled). */
	void UpdateSkyLightMotion(float DeltaSeconds);
	/** Stage 5.7: drops the quantised-write caches so the next ApplyBaselineLook pushes every value again. */
	void InvalidateBaselinePushCache();

	/** One-shot diagnostic log (3 s after BeginPlay): viewport size, screen percentage, TSR / VSM / Lumen cvars. */
	void LogRenderState();

	/** Per-frame underwater update: queries the water subsystem at the camera and blends the visuals. */
	void UpdateUnderwater(float DeltaSeconds);
	/** Applies the underwater overrides (Blend 0..1, DepthVis 0..1, Pressure 0..1) on top of the current time-of-day baseline. */
	void ApplyUnderwaterVisuals(float Blend, float DepthVis, float Pressure);
	/** Restores the current (time-of-day) above-water post-process / fog / sky-light values. */
	void RestoreUnderwaterBaseline();

	// ---- Stage 5.8 interior lighting (Agent LIGHT-INTERIOR)
	/** Throttled sky-visibility probe (Exo.Light.InteriorProbeHz) + smoothing + quantised push of the interior factor. */
	void UpdateInteriorLighting(float DeltaSeconds);
	/** Pushes the quantised interior factor (skylight intensity scale + daytime exposure max EV cap) without touching the sun/moon/fog. */
	void ApplyInteriorVisuals();

	/** Captured at build time / updated by ApplyWorldTime: the CURRENT above-water baseline (day/night aware). */
	FLinearColor BaseFogInscatteringLuminance = FLinearColor::White;
	FColor BaseVolumetricAlbedo = FColor(204, 213, 224, 255);
	float BaseFogHeightFalloff = 0.2f;
	float BaseFogMaxOpacity = 0.65f;
	float BaseFogStartDistance = 4500.0f;
	float BaseFogDensityValue = 0.0026f;

	float UnderwaterBlend = 0.0f;
	float UnderwaterDepthVis = 0.0f;
	float UnderwaterDepthCm = 0.0f;
	float UnderwaterPressure = 0.0f;
	float LastLoggedPressure = -1.0f;
	bool bCameraUnderwater = false;
	bool bUnderwaterApplied = false;

	// --- Stage 5.5 time-of-day state
	FTimeLook TimeLook;
	float CurrentHour = 8.5f;
	bool bTimeInitialized = false;
	bool bManualSunOverride = false;
	double LastSkyLightRearmRealTime = -1.0e9;
	FVector LastCaptureSunDir = FVector(0.0f, 0.0f, 1.0f);
	FVector LastCaptureMoonDir = FVector(0.0f, 0.0f, 1.0f);
	float LastCaptureSunIntensity = -1.0f;
	float LastCaptureSkyIntensity = -1.0f;
	float LastAppliedMieScale = -1.0f;
	/** Stage 5.7: last values actually pushed to the fog / sky light (quantised writes; < 0 = unknown, push next time). */
	float LastPushedFogDensity = -1.0f;
	/** Stage 5.8: last sky-light intensity actually pushed = TimeLook.SkyLightIntensity * InteriorSkyFactor (quantised). */
	float LastPushedSkyLightIntensity = -1.0f;

	// --- Stage 5.8 interior lighting state (local player only; never touched on dedicated servers)
	float InteriorSkyFactor = 1.0f;        // quantised factor currently applied (1 = open sky)
	float InteriorSmoothFactor = 1.0f;     // continuous smoothed factor feeding the quantiser
	float InteriorTargetFactor = 1.0f;     // target from the latest probe (or 1 when disabled / no camera)
	float InteriorSkyVisibility = 1.0f;    // raw weighted visibility of the latest probe (0..1)
	float InteriorProbeTimer = 0.0f;       // seconds until the next probe
	int32 InteriorDebugLastState = -1;     // last logged state for Exo.Light.InteriorDebug (0 open, 1 occluded)

	UPROPERTY(Transient)
	TObjectPtr<ADirectionalLight> SunLight;

	UPROPERTY(Transient)
	TObjectPtr<ADirectionalLight> MoonLight;

	/** Stage 5.6: shadow-casting moon key light (plain directional light, NOT an atmosphere light). */
	UPROPERTY(Transient)
	TObjectPtr<ADirectionalLight> MoonKeyLight;

	/** Stage 5.6: far-terrain material instance (HazeColor / Brightness driven by the clock). */
	TWeakObjectPtr<class AActor> FarTerrainActor;
	TWeakObjectPtr<class UMaterialInstanceDynamic> FarTerrainMID;
	FLinearColor LastFarHazeColor = FLinearColor(-1.0f, -1.0f, -1.0f, 1.0f);
	float LastFarBrightness = -1.0f;

	UPROPERTY(Transient)
	TObjectPtr<ASkyLight> SkyLight;

	UPROPERTY(Transient)
	TObjectPtr<ASkyAtmosphere> SkyAtmosphere;

	UPROPERTY(Transient)
	TObjectPtr<AExponentialHeightFog> HeightFog;

	UPROPERTY(Transient)
	TObjectPtr<APostProcessVolume> PostProcess;

	UPROPERTY(Transient)
	TObjectPtr<AExoStarDome> StarDome;

	UPROPERTY(Transient)
	TObjectPtr<AExoCloudField> CloudField;

	UPROPERTY(Transient)
	TObjectPtr<AExoMountainFog> MountainFog;

	FTimerHandle RenderStateLogTimer;

	bool bBuilt = false;
};
