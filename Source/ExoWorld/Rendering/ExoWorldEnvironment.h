#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoWorldEnvironment.generated.h"

class ADirectionalLight;
class ASkyLight;
class ASkyAtmosphere;
class AExponentialHeightFog;
class APostProcessVolume;

/**
 * Self-contained outdoor lighting rig for ExoWorld.
 *
 * The map is intentionally empty: the first caller (AExoGameMode on the server/standalone, or the local
 * AExoPlayerController on a network client) calls EnsureForWorld(), which spawns this actor locally
 * (never replicated). On BeginPlay it spawns and owns the five rendering actors:
 *
 *   ADirectionalLight        Movable sun, warm white, 60000 lux, atmosphere sun light, dynamic shadows.
 *   ASkyAtmosphere           Physical sky that follows the sun (Rayleigh + Mie).
 *   ASkyLight                Movable real-time capture sky light fed by the atmosphere (time-sliced, frozen after
 *                            a few cycles by r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles, re-armed
 *                            whenever SetSunRotation()/SetTimeOfDay() moves the sun).
 *   AExponentialHeightFog    Thin aerial perspective + short-range volumetric fog for light shafts.
 *   APostProcessVolume       Unbound grade: auto exposure clamp, subtle bloom, light vignette, no film grain,
 *                            AO, Lumen short-range AO, tonemapper sharpening, contrast + warm/cool split grade.
 *
 * Lumen GI/reflections, Virtual Shadow Maps and volumetric fog are enabled globally in Config/DefaultEngine.ini.
 * Stage 2.5 clarity/perf pass: the defaults below were tuned for a crisp native-resolution (no upscaling) image
 * with deep shadows; see RENDERING_QUALITY.md for the measurements and how to tune them.
 * All tunables are UPROPERTYs so they can be changed in a Blueprint child or in the details panel; they are
 * read in BuildEnvironment() when the rig is created.
 *
 * Stage 3 water visuals (Agent A4, WATER_RENDERING.md):
 *   - BeginPlay also spawns the local-only AExoWaterWorldActor (water surface meshes) and AExoWaterAtmosphere
 *     (lake / waterfall mist via /Game/FogArea BP_FogArea).
 *   - Tick runs UpdateUnderwater(): queries UExoWaterSubsystem::QueryWaterAt(camera) and blends a subtle teal-green
 *     post-process, denser depth-scaled height fog, dimmer sky light and higher vignette while the camera is
 *     submerged (smoothstep over 0..25 cm submersion, 0.25 s interpolation). When above water the exact static
 *     values from the tunables above are restored; M's above-water tuning is never overwritten.
 *   - Stage 3 ear-pressure visuals (Agent A9, WATER_AUDIO.md / WATER_RENDERING.md addendum): the same query drives
 *     Pressure = saturate((SubmersionCm - 70) / 1200) (0 below 0.7 m, 1 at >= 12.7 m; see ExoWaterAudio.h). As
 *     pressure rises the underwater grade gets tunnel vision (vignette +0.30 at full pressure with a +/-0.03
 *     throb at 2.2 Hz), slightly desaturated/darker/bluer, less bloom, more SSAO and a little darker exposure.
 *     The effect is ~0 at 1 m, subtle at 2 m and clearly visible from ~3-5 m; everything is derived from the
 *     static tunables and fully restored by RestoreUnderwaterBaseline() on surfacing.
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
	ASkyLight* GetSkyLight() const { return SkyLight; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	ASkyAtmosphere* GetSkyAtmosphere() const { return SkyAtmosphere; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	AExponentialHeightFog* GetHeightFog() const { return HeightFog; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	APostProcessVolume* GetPostProcess() const { return PostProcess; }

	/** Sets the sun rotation in degrees. Pitch -90 = noon (straight down), 0 = on the horizon. */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Environment")
	void SetSunRotation(float Pitch, float Yaw);

	/**
	 * Simple time-of-day helper (0..24 hours). The sun rises in the east at 06:00, peaks at ~72 degrees
	 * elevation at 12:00, sets at 18:00 and dips below the horizon at night (moonless dark sky).
	 * This is cosmetic; there is no day/night simulation.
	 */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Environment")
	void SetTimeOfDay(float Hour);

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetSunPitch() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Environment")
	float GetSunYaw() const;

	/** True once the child lighting actors exist. */
	bool IsBuilt() const { return bBuilt; }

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
	 * environment blends these over the static grade/fog/sky settings; when it surfaces the exact static values
	 * (tunables above) are restored. Nothing here changes the above-water look.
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
	/** Sun illuminance in lux. Stage 1 uses a dim "alien morning" sun; exposure is clamped below to compensate. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	float SunIntensity = 60000.0f;

	/** Warm late-afternoon key light: contrasts with the cool sky fill and keeps foliage greens rich. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sun")
	FLinearColor SunColor = FLinearColor(1.0f, 0.92f, 0.81f);

	/**
	 * -32 deg instead of the Stage 1 -38: the lower sun rakes across the turf, stretches the hemlock /
	 * broadleaf shadows (~1.6x object height instead of ~1.28x) and models the terrain instead of flatly
	 * lighting it from above.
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

	/** Sky fill: 1.3 adds cool blue-green bounce in the hemlock shade so shadowed foliage does not crush to black. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Sky")
	float SkyLightIntensity = 1.3f;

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
	/** Height fog density cut from 0.0045 to 0.0026: thin morning haze that no longer flattens contrast. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Fog")
	float FogDensity = 0.0026f;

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

	// ------------------------------------------------------------------ Post process tunables
	/**
	 * Auto exposure clamp in EV100. The sun is ~10 lux (roughly 13 stops below real daylight), so the
	 * usable range sits around EV100 -2..6 instead of 10..16.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float AutoExposureMinEV100 = 8.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float AutoExposureMaxEV100 = 15.5f;

	/** -0.5 EV (was -0.4): protects sunlit grass / turquoise highlights from clipping. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float ExposureCompensation = -0.5f;

	/** Subtle bloom only (0.35 -> 0.15): the old value was a large part of the "soapy" glow. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float BloomIntensity = 0.15f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float VignetteIntensity = 0.12f;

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

	/** 1.06 -> 1.10: restores mid-tone separation that the fog + bloom veil used to flatten. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float ColorContrast = 1.10f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|PostProcess")
	float WhiteTemperature = 6300.0f;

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

private:
	/** Spawns and configures the child lighting actors. Idempotent. */
	void BuildEnvironment();
	void BuildSun();
	void BuildSkyAtmosphere();
	void BuildSkyLight();
	void BuildHeightFog();
	void BuildPostProcess();

	/** One-shot diagnostic log (3 s after BeginPlay): viewport size, screen percentage, TSR / VSM / Lumen cvars. */
	void LogRenderState();

	/** Per-frame underwater update: queries the water subsystem at the camera and blends the visuals. */
	void UpdateUnderwater(float DeltaSeconds);
	/** Applies the underwater overrides (Blend 0..1, DepthVis 0..1, Pressure 0..1) on top of the static settings. */
	void ApplyUnderwaterVisuals(float Blend, float DepthVis, float Pressure);
	/** Restores the exact static (above-water) post-process / fog / sky-light values. */
	void RestoreUnderwaterBaseline();

	/** Captured at build time so underwater restore is exact regardless of live edits to the fog component. */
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

	UPROPERTY(Transient)
	TObjectPtr<ADirectionalLight> SunLight;

	UPROPERTY(Transient)
	TObjectPtr<ASkyLight> SkyLight;

	UPROPERTY(Transient)
	TObjectPtr<ASkyAtmosphere> SkyAtmosphere;

	UPROPERTY(Transient)
	TObjectPtr<AExponentialHeightFog> HeightFog;

	UPROPERTY(Transient)
	TObjectPtr<APostProcessVolume> PostProcess;

	FTimerHandle RenderStateLogTimer;

	bool bBuilt = false;
};
