#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Water/ExoHydrology.h"
#include "ExoWaterAtmosphere.generated.h"

class UExoWaterSubsystem;
class USceneComponent;
class UStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;
class UMaterialInstanceDynamic;

/**
 * Stage 5.2 (Agent FOG) - water / river / lake / waterfall mist.
 * See STAGE_5_2_FOG.md and WATER_RENDERING.md "FogArea integration".
 *
 * Why the /Game/FogArea pack alone was replaced as the default visual layer:
 *   M_FogArea is a Volume-domain, Additive, ONE-SIDED (two_sided = False) post-process blendable applied after
 *   tonemapping on a single huge sphere per lake. It is only visible from outside the sphere (front faces) and
 *   fades within 'Near Camera Fade Distance' (200 cm), so standing near / inside a mist sphere looking at the water
 *   makes it disappear; and the old CollectTargets never spawned anything along rivers at all (only lake centres and
 *   waterfall wisps). The pack stays available through `Exo.Water.MistMode 2` (legacy), but the default
 *   (`Exo.Water.MistMode 1`) is our own two-sided, depth-faded, near-camera-faded translucent mist drawn from
 *   /Game/Water/Mist assets:
 *     SM_MistPuff  1 m smooth ellipsoid (radius 50 cm, origin centred)
 *     M_MistSoft   Unlit + Translucent + TwoSided: soft limb |dot(N, V)|^SoftPower, world-space noise breakup,
 *                  DepthFade vs opaque scene geometry, near-camera fade, per-MID Alpha / Density / MistColor.
 *
 * AExoWaterAtmosphere is a local-only, visual-only actor (spawned by AExoWorldEnvironment::BeginPlay via
 * EnsureForWorld; never on dedicated servers / null RHI). It ticks at 4 Hz and:
 *   1. collects targets near the camera:
 *        - waterfalls: up to MaxWaterfallWisps strong AExoWaterWorldActor waterfall markers within MistSearchRadiusCm;
 *        - lakes: nearest lakes from UExoWaterSubsystem::CollectLakesInBox (ExoHydrology fallback);
 *        - rivers/streams: ExoHydrology::CollectRiversInBox segments (deterministic grid fallback via
 *          ExoHydrology::SampleColumn when the segment list is empty), turned into deterministic mist puffs keyed by
 *          (RegionId, 13 m position bucket) and spaced along the channel inside RiverMistRangeCm (~80 m), radius
 *          scaled to the channel width, strength faded near the range edge;
 *   2. keeps a pool of <= MaxMistActors (default 12) actors: own AExoWaterMistPuff (3 overlapping ellipsoid puffs,
 *      non-uniform scale + yaw along the channel), or BP_FogArea when Exo.Water.MistMode == 2;
 *   3. dedupes by (target id, kind), reuses only empty / faded slots, fades in/out by alpha + eased scale over
 *      FadeSeconds, eases target moves, drifts slowly with UExoWindSubsystem, releases out-of-range slots.
 */
struct FExoWaterMistTarget
{
	FVector Location = FVector::ZeroVector;
	/** Per-axis puff radii in cm for our mist: X = along channel, Y = across channel, Z = vertical. */
	FVector Scale3D = FVector(1.0f, 1.0f, 1.0f);
	/** Legacy uniform actor scale for BP_FogArea (radius / MistMeshBaseRadiusCm). */
	float Scale = 1.0f;
	float YawDeg = 0.0f;
	float Strength = 1.0f;
	bool bLake = true;
	/** 0 = lake, 1 = river/stream, 2 = waterfall wisp. */
	int32 Kind = 0;
	int32 Id = 0;
	uint16 RegionId = 0;
};

/** Pooled mist slot (actor is AExoWaterMistPuff in mode 1, BP_FogArea in mode 2). */
USTRUCT()
struct FExoWaterMistSlot
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TObjectPtr<AActor> Actor = nullptr;

	FVector Location = FVector::ZeroVector;
	FVector TargetLocation = FVector::ZeroVector;
	FVector TargetScale3D = FVector(1.0f);
	FVector CurrentScale3D = FVector(1.0f);
	FVector TargetScaleVec = FVector(1.0f);
	float TargetScale = 1.0f;
	float TargetStrength = 1.0f;
	float CurrentStrength = 0.0f;
	float AppliedStrength = -1.0f;
	FRotator TargetRotation = FRotator::ZeroRotator;
	/** 0..1 faded alpha factor. */
	float CurrentAlpha = 0.0f;
	bool bHasTarget = false;
	bool bLake = true;
	bool bSnapNext = true;
	int32 Kind = 0;
	int32 TargetId = 0;
	uint16 RegionId = 0;
	float Phase = 0.0f;
};

/**
 * One pooled mist puff actor: three overlapping two-sided soft ellipsoids sharing the same material, scaled per axis
 * and yawed along the river / lake. No collision, no shadows, no tick. Driven by AExoWaterAtmosphere.
 */
UCLASS()
class EXOWORLD_API AExoWaterMistPuff : public AActor
{
	GENERATED_BODY()

public:
	AExoWaterMistPuff();

	/** Loads /Game/Water/Mist assets (engine sphere fallback), creates MIDs and configures the 3 puff components. */
	void InitializeMistPuff(const FLinearColor& InColor, float InBrightness);

	/** Applies world transform, per-axis scale (cm radii -> actor scale) and alpha/density to the MIDs. */
	void ApplyMistVisual(const FVector& WorldLocation, const FRotator& Rotation, const FVector& RadiiCm,
		float InAlpha, float InStrength, float InDensity, float InDuration);

	void SetMistHidden(bool bInHidden);
	bool IsMistInitialized() const { return bInitialized; }
	static constexpr float BaseRadiusCm = 50.0f;

private:
	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> Puffs;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> MIDs;

	/** Relative offsets (fraction of actor local space) and scales of the 3 overlapping puffs. */
	static constexpr int32 NumPuffs = 3;
	float PuffRelLoc[NumPuffs][3] = { {0.0f, 0.0f, 0.0f}, {0.20f, 0.13f, 0.18f}, {-0.19f, -0.10f, 0.10f} };
	float PuffRelScale[NumPuffs] = { 1.0f, 0.72f, 0.58f };
	float PuffAlphaMul[NumPuffs] = { 1.0f, 0.70f, 0.52f };
	float PuffDensityMul[NumPuffs] = { 1.0f, 0.85f, 0.80f };

	bool bInitialized = false;
	bool bHiddenState = true;
	float LastAlpha = -1.0f;
	float LastDensity = -1.0f;
	float LastBrightness = -1.0f;
	FLinearColor BaseColor = FLinearColor(0.58f, 0.70f, 0.82f, 1.0f);
	float BaseBrightness = 1.15f;
};

UCLASS()
class EXOWORLD_API AExoWaterAtmosphere : public AActor
{
	GENERATED_BODY()

public:
	AExoWaterAtmosphere();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

	/** Returns the atmosphere actor for World, spawning it locally when missing (null on dedicated server / null RHI). */
	static AExoWaterAtmosphere* EnsureForWorld(UWorld* World);
	static AExoWaterAtmosphere* FindForWorld(const UWorld* World);

	/** One atmosphere update; called from Tick at ~4 Hz (public so tests/tools can force a refresh). */
	void UpdateAtmosphere(UExoWaterSubsystem* Water, float DeltaSeconds, bool bForce);

	/** Number of currently visible mist actors (alpha > 0.02). */
	int32 GetActiveMistCount() const;
	int32 GetSpawnedTotal() const { return SpawnedTotal; }
	const TArray<FExoWaterMistSlot>& GetSlots() const { return Slots; }

	// Diagnostics (ExoWaterAtmosphereStats).
	int32 GetBackendMode() const { return ActiveBackend; }
	int32 GetLastLakeTargetCount() const { return LastLakeTargets; }
	int32 GetLastRiverTargetCount() const { return LastRiverTargets; }
	int32 GetLastWaterfallTargetCount() const { return LastWaterfallTargets; }
	int32 GetLastRiverSegmentCount() const { return LastRiverSegments; }
	int32 GetLastRiverSource() const { return LastRiverSource; } // 0 none, 1 CollectRiversInBox, 2 SampleColumn grid fallback
	double GetLastUpdateMs() const { return LastUpdateMs; }

	// ------------------------------------------------------------------ Tunables
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	int32 MaxMistActors = 12;

	/** Lakes / waterfall wisps whose centre lies within this XY radius of the camera are considered (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistSearchRadiusCm = 15000.0f;

	/** Ignore puddles smaller than this radius (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeMinRadiusCm = 700.0f;

	/** Mist actor centre is placed this far above the lake surface (cm) (legacy BP_FogArea mode). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeHeightAboveSurfaceCm = 70.0f;

	/**
	 * Radius (cm) of the 1 m mist mesh at actor scale 1 (SM_MistPuff and BP_FogArea sphere are both 1 m => 50 cm).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistMeshBaseRadiusCm = 50.0f;

	/** Horizontal lake mist ellipsoid radius = lake radius * this coverage. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeMistCoverage = 0.85f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistScaleMin = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistScaleMax = 80.0f;

	/** At most this many waterfall wisps are spawned (they take slots from the lake/river budget). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	int32 MaxWaterfallWisps = 2;

	/** Radius of one waterfall mist puff (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float WaterfallWispRadiusCm = 300.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float WaterfallWispHeightCm = 130.0f;

	/** Full fade-in / fade-out duration (s) driven by alpha (+ eased scale). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float FadeSeconds = 2.0f;

	// --- Stage 5.2: own mist visuals -----------------------------------------------------
	/** Base opacity density of M_MistSoft (peak alpha of one puff at Alpha=1, Strength=1 before noise). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistDensity = 0.62f;

	/** Cool light-blue unlit mist colour (linear). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	FLinearColor MistColor = FLinearColor(0.62f, 0.74f, 0.86f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistBrightness = 1.25f;

	/** Vertical ellipsoid radius of lake mist = clamp(lakeRadius * fraction, min, max): a low veil hugging the water. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float LakeMistHeightFraction = 0.12f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float LakeMistMinHeightCm = 140.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float LakeMistMaxHeightCm = 260.0f;

	/** Lake mist ellipsoid centre height above the water surface as a fraction of its vertical radius (bottom submerged). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float LakeCenterHeightFactor = 0.50f;

	/** River mist ellipsoid centre height above the water surface as a fraction of its vertical radius (bottom dips slightly, bank rises above). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistCenterHeightFactor = 0.72f;

	/** Max lake puffs within the slot budget (nearest first). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	int32 MaxLakePuffs = 4;

	/** Riverside mist search range around the camera (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistRangeCm = 8000.0f;

	/** Spacing of deterministic river mist puffs along the channel (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistSpacingCm = 1300.0f;

	/** Ellipsoid half-length along the channel = spacing * this factor (overlap with neighbours). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistAlongFactor = 0.68f;

	/** Across-channel radius = clamp(width * 0.55 + acrossBase, min, max). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistAcrossWidthFactor = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistAcrossBaseCm = 380.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistMinAcrossCm = 460.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistMaxAcrossCm = 1200.0f;

	/** Vertical radius = clamp(width * 0.42 + heightBase, min, max) - tall enough to rise above banks / grass. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistHeightWidthFactor = 0.42f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistHeightBaseCm = 180.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistMinHeightCm = 260.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistMaxHeightCm = 480.0f;

	/** Fraction of the range over which river / lake strength fades toward the edge (smooth appear/disappear). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverMistEdgeFadeFraction = 0.20f;

	/** Fallback river search grid when ExoHydrology::CollectRiversInBox returns nothing: half count & step (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	int32 RiverFallbackGridHalfCount = 8;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|River")
	float RiverFallbackGridStepCm = 800.0f;

	/** Slow wind-driven drift amplitude around the target (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistDriftMaxCm = 55.0f;

	// --- Legacy BP_FogArea tuning (mode 2) ------------------------------------------------
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|FogAreaPack")
	bool bTuneFogData = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|FogAreaPack")
	float FogDataDensity = 0.75f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|FogAreaPack")
	FLinearColor FogDataEmissive = FLinearColor(0.050f, 0.068f, 0.080f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|FogAreaPack")
	FLinearColor FogDataBaseColor = FLinearColor(0.88f, 0.94f, 1.0f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|FogAreaPack")
	float FogDataWindSpeed = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|FogAreaPack")
	float FogDataMaskMargin = 3.0f;

private:
	UClass* GetFogAreaClass();
	AActor* SpawnFogActor(const FVector& Location, float Scale, float Strength);
	AExoWaterMistPuff* SpawnMistPuffActor();
	void DestroySlotActor(FExoWaterMistSlot& S);
	void DestroyAllSlots();
	void ApplyFogGeneralData(AActor* Actor, float Strength);
	void LogFogActorDiagnostics(AActor* Actor);
	void LogOwnActorDiagnostics(AExoWaterMistPuff* Puff);
	void CollectTargets(UWorld* World, UExoWaterSubsystem* Water, bool bForPack, TArray<FExoWaterMistTarget>& OutTargets);
	void CollectRiverTargets(UWorld* World, UExoWaterSubsystem* Water, const FVector& Camera, float Range, int32 MaxCount,
		TArray<FExoWaterMistTarget>& OutTargets);
	void ScanFallbackRiverSegments(UWorld* World, UExoWaterSubsystem* Water, const FVector& Camera, float Range,
		TArray<ExoHydrology::FExoRiverMistSegment>& OutSegments);
	void ZeroBreakdownCounters();
	static bool GetCameraLocation(UWorld* World, FVector& OutLocation);

	UPROPERTY(Transient)
	TArray<FExoWaterMistSlot> Slots;

	UPROPERTY(Transient)
	TObjectPtr<UClass> FogAreaClass;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> MistMeshAsset;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> MistMaterialAsset;

	// Fallback river grid cache.
	TArray<ExoHydrology::FExoRiverMistSegment> FallbackSegments;
	FVector LastFallbackCamera = FVector(1.0e9f);
	double LastFallbackScanTime = -1.0e9;
	uint32 LastFallbackSeed = 0;

	bool bFogClassResolved = false;
	bool bMistAssetsResolved = false;
	bool bLoggedSpawnDiagnostics = false;
	bool bLoggedOwnDiagnostics = false;
	bool bLoggedMissingFunction = false;
	int32 DiagnosticsLoggedCount = 0;
	int32 SpawnedTotal = 0;
	int32 LastTargetCount = 0;
	int32 ActiveBackend = -1;
	int32 LastLoggedBackend = -1;
	int32 LastLakeTargets = 0;
	int32 LastRiverTargets = 0;
	int32 LastWaterfallTargets = 0;
	int32 LastRiverSegments = 0;
	int32 LastRiverSource = 0;
	int32 LastLoggedLakeTargets = -1;
	int32 LastLoggedRiverTargets = -1;
	int32 LastLoggedWaterfallTargets = -1;
	double LastUpdateMs = 0.0;
	double LastLogTime = 0.0;
};
