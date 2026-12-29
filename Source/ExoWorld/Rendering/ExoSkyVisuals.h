#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoSkyVisuals.generated.h"

class AExoWorldEnvironment;
class AVolumetricCloud;
class UStaticMeshComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UStaticMesh;

/**
 * Stage 5.5 (Agent SKY) - night star field on a far dome.
 *
 * /Game/Sky/SM_SkyDome (48x24 UV sphere) is scaled to an 80 km radius dome that follows the camera every frame.
 * M_SkyStars is Unlit + Additive + TwoSided with translucency fog DISABLED, so height fog never touches it; the
 * material looks up /Game/Sky/T_SkyStars with the view ray (equirect), fades stars near the horizon and twinkles
 * them slightly. The dome rotates around the celestial pole with the hour angle (stars wheel across the night sky
 * with the clock) and the StarIntensity parameter fades the whole field in as NightAmt rises (invisible in day).
 * Volumetric clouds composite AFTER translucency, so clouds correctly occlude the stars.
 *
 * Cvars: Exo.Sky.Stars (0/1, default 1), Exo.Sky.StarIntensity (emissive scale, default 2.4).
 */
UCLASS()
class EXOWORLD_API AExoStarDome : public AActor
{
	GENERATED_BODY()

public:
	AExoStarDome();

	virtual void Tick(float DeltaSeconds) override;

	static AExoStarDome* EnsureForWorld(UWorld* World, AExoWorldEnvironment* Env);

	/** Immediate push of the clock state (also called each Tick). */
	void ApplySkyTime(float Hour, float NightAmt, float DeltaSeconds);

	bool IsActive() const { return bDomeVisible; }
	bool IsMoonActive() const { return bMoonVisible; }
	float GetStarIntensity() const { return CurrentIntensity; }
	float GetLastFade() const { return LastFade; }

private:
	void InitDome(AExoWorldEnvironment* Env);

	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> DomeComponent;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> DomeMID;

	/** Explicit lunar disc (Stage 5.5 follow-up): small emissive moon sphere 60 km away along the moon direction. */
	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> MoonComponent;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> MoonMID;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> MoonMaterial;

	bool bMoonVisible = false;
	/** Distance of the moon disc from the camera (cm) and its angular radius (degrees). Must stay inside the far clip plane. */
	static constexpr float MoonDistanceCm = 900000.0f;
	static constexpr float MoonAngularRadiusDeg = 2.3f;

	// Stage 5.7 perf: last-applied state so hidden / steady-state ticks skip MID writes and transform updates.
	float LastPushedStarIntensity = -1.0f;
	bool bStarConstPushed = false;
	FVector LastDomeCam = FVector(1.0e9, 0.0, 0.0);
	FQuat LastDomeQuat = FQuat::Identity;
	bool bDomeTransformValid = false;
	float LastPushedMoonOpacity = -1.0f;
	float LastPushedMoonBrightness = -1.0f;
	FVector LastMoonPos = FVector(1.0e9, 0.0, 0.0);
	FRotator LastMoonRot = FRotator(0.0f, 0.0f, 0.0f);
	bool bMoonTransformValid = false;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> DomeMesh;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> DomeMaterial;

	TWeakObjectPtr<AExoWorldEnvironment> EnvPtr;
	bool bInitialized = false;
	bool bDomeVisible = false;
	float CurrentIntensity = 0.0f;
	float LastFade = 0.0f;
	/**
	 * Dome radius 7.5 km / mesh radius 100 cm (scale 7500): beyond the volumetric cloud layer (top 5.45 km) and the
	 * far terrain rim (3.6 km) but safely inside the camera far clip plane. Stage 5.5 follow-up: 80 km (and even 12 km)
	 * was clipped by the far plane, so stars and the moon disc never rendered.
	 */
	static constexpr float DomeScale = 7500.0f;
};

/**
 * Stage 5.5 (Agent SKY) - volumetric cloud field.
 *
 * Spawns AVolumetricCloud with /Game/Sky/MI_ExoClouds (instance of the engine's m_SimpleVolumetricCloud_Inst:
 * Volume domain, additive, noise-driven volumetric cumulus). Layer altitude, tracing distances and sample-count
 * scales are driven by the quality preset (Low = off, Medium = lean, High = rich, Ultra = full) and can be
 * overridden live with Exo.Sky.Clouds (-1 auto, 0 off, 1 volumetric-lite, 2 volumetric) and
 * Exo.Sky.CloudQuality (-1 auto, 0..3).
 */
UCLASS()
class EXOWORLD_API AExoCloudField : public AActor
{
	GENERATED_BODY()

public:
	AExoCloudField();

	virtual void Tick(float DeltaSeconds) override;

	static AExoCloudField* EnsureForWorld(UWorld* World, AExoWorldEnvironment* Env);

	/** 0 = off, 1 = volumetric-lite, 2 = volumetric. */
	int32 GetActiveBackend() const { return ActiveBackend; }
	const TCHAR* GetActiveBackendName() const;
	FString DescribeActiveBackend() const;
	/** Stage 5.7: effective per-profile switches (including Exo.Sky.CloudShadowMap / CloudSkyAO overrides). */
	int32 GetActiveProfile() const { return ActiveProfile; }
	bool IsShadowMapActive() const { return bActiveShadowMap; }
	bool IsSkyAOActive() const { return bActiveSkyAO; }
	float GetActiveTracingMaxKm() const { return ActiveTracingMaxKm; }

	/** Forces a re-evaluation of cvars / preset now. */
	void ApplySettings(bool bForce);

	// Tunables (km / scales).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Clouds")
	float LayerBottomAltitudeKm = 0.85f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Clouds")
	float LayerHeightKm = 4.6f;

	float GetLastApplyMs() const { return LastApplyMs; }

private:
	void InitCloud(AExoWorldEnvironment* Env);
	void SetCloudVisible(bool bVisible);

	TWeakObjectPtr<AExoWorldEnvironment> EnvPtr;

	UPROPERTY(Transient)
	TObjectPtr<AVolumetricCloud> CloudActor;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> CloudMID;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> CloudMaterialAsset;

	bool bInitialized = false;
	bool bCloudMaterialOk = false;
	int32 ActiveBackend = 0;
	int32 ActiveProfile = -1;   // 0 low, 1 medium, 2 high, 3 ultra
	bool bActiveShadowMap = false;
	bool bActiveSkyAO = false;
	float ActiveTracingMaxKm = 0.0f;
	/** Stage 5.7: everything that feeds ApplySettings (preset + cvars) is tracked so preset/override changes apply live. */
	int32 LastSeenCloudsCVar = -999;
	int32 LastSeenQualityCVar = -999;
	int32 LastSeenPreset = -999;
	int32 LastSeenShadowMapCVar = -999;
	int32 LastSeenSkyAOCVar = -999;
	int32 LastSeenShadowResCVar = -999;
	int32 LastSeenTracingMaxMeters = -999999;
	int32 LastSeenViewScaleMilli = -999999;
	double LastPollRealTime = -1.0;
	float LastApplyMs = 0.0f;
};
