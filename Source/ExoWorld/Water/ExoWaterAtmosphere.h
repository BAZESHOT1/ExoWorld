#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Water/ExoHydrology.h"
#include "ExoWaterAtmosphere.generated.h"

class UExoWaterSubsystem;
class USceneComponent;
class UStaticMeshComponent;
class UInstancedStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;
class UMaterialInstanceDynamic;

/**
 * Stage 5.2/5.3 (Agent FOG) - LAKE mist (soft light grey), optional river / waterfall mist behind cvars.
 * See STAGE_5_3_FOG.md (Stage 5.3 follow-up) and STAGE_5_2_FOG.md.
 *
 * Stage 5.3 user fix: "black smoke over rivers, mist should exist only over lakes and be grey, not black".
 *   - Default target pool is LAKES ONLY. River/stream puffs (ExoHydrology::CollectRiversInBox) are behind
 *     `Exo.Water.MistRivers` (default 0) and waterfall wisps behind `Exo.Water.MistFalls` (default 0);
 *     with both off no river / waterfall target is ever created (collectors are not even called).
 *   - M_MistSoft is Unlit + Translucent + TwoSided with a bright NEUTRAL LIGHT-GREY emissive (MistColor ~0.80,
 *     Brightness ~2.0, hard MinEmissive floor) and a hard per-puff MaxOpacity cap (~0.40). The Stage 5.2 material
 *     emitted only ~0.6-1.0 linear grey with uncapped stacked alpha (3 sub-puffs x 12 tall river ellipsoids), which
 *     against the bright HDR sky / sunlit water read as dark grey "black smoke" (fixed emissive is darker than the
 *     tonemapped scene it covers).
 *
 * Backend cvars: `Exo.Water.Mist` (master 0/1), `Exo.Water.MistMode` (0 off, 1 own soft mist default, 2 legacy
 * /Game/FogArea BP_FogArea pack), `Exo.Water.MistRivers` (default 0), `Exo.Water.MistFalls` (default 0).
 *
 * AExoWaterAtmosphere is a local-only, visual-only actor (spawned by AExoWorldEnvironment::BeginPlay via
 * EnsureForWorld; never on dedicated servers / null RHI). It ticks at 4 Hz and:
 *   1. collects targets near the camera:
 *        - lakes (always): nearest lakes from UExoWaterSubsystem::CollectLakesInBox (ExoHydrology fallback);
 *        - waterfalls (only if Exo.Water.MistFalls != 0): up to MaxWaterfallWisps waterfall markers;
 *        - rivers/streams (only if Exo.Water.MistRivers != 0): ExoHydrology::CollectRiversInBox segments -> 13 m
 *          deterministic buckets (SampleColumn fallback if the list is empty);
 *   2. keeps a pool of <= MaxMistActors (default 8) actors: own AExoWaterMistPuff (3 overlapping ellipsoid puffs,
 *      non-uniform scale), or BP_FogArea when Exo.Water.MistMode == 2;
 *   3. dedupes by (target id, kind), reuses only empty / faded slots, fades in/out by alpha + eased scale over
 *      FadeSeconds, eases target moves, drifts slowly with UExoWindSubsystem, releases out-of-range slots.
 *
 * Stage 5.9 WATER-VIS additions (all pooled, zero per-frame heap allocations):
 *   - Waterfall mist plumes: `Exo.Water.Falls` (-1 = AUTO by Exo.Water.Quality: Low 0, Medium 1, High 1, Ultra 1;
 *     legacy `Exo.Water.MistFalls` 1 also forces them on). Plumes scale with the merged waterfall's drop strength
 *     and width (marker WidthCm / Dir): bigger, taller plumes leaning downstream at the plunge line.
 *   - Spray droplets: one pooled UInstancedStaticMeshComponent (1 draw call, engine sphere + /Game/Water/Mist/M_Spray)
 *     driven by a fixed-size particle array (<= 128). Sources = waterfall plunge lines (renderer markers) and rapid /
 *     churn splash markers; particles spawn with upward + downstream velocity, fall under gravity, stretch along
 *     velocity and shrink out. Budget `Exo.Water.SprayBudget` (AUTO by water quality: Low 0, Medium 24, High 48,
 *     Ultra 72; 0 disables) and `Exo.Water.Spray` (0 off, 1 on, -1 AUTO -> on for Medium+), range `Exo.Water.SprayRange`.
 *   - `Exo.Water.MistBudget` (-1 = AUTO by quality: Low 8, Medium 8, High 8, Ultra 12; clamped 1..16) sizes the mist pool.
 *   - The actor ticks at ~30 Hz for smooth spray; the existing mist pool still refreshes at 4 Hz.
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
	void InitializeMistPuff(const FLinearColor& InColor, float InBrightness, float InMaxOpacity);

	/**
	 * Stage 6.0 WATER-FX: time-of-day HDR look pushed from AExoWaterAtmosphere (day bright white-blue, golden hour
	 * warm, night readable blue-grey with an emissive floor) so waterfall plumes never read as dark / black smoke.
	 */
	void SetMistLook(const FLinearColor& InColor, float InBrightness, float InMinEmissive, float InMaxOpacity);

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
	/** Sub-puff alpha/density weights: kept low so the 3 overlapping ellipsoids never stack into opaque "smoke". */
	float PuffAlphaMul[NumPuffs] = { 1.0f, 0.55f, 0.40f };
	float PuffDensityMul[NumPuffs] = { 1.0f, 0.80f, 0.70f };

	bool bInitialized = false;
	bool bHiddenState = true;
	float LastAlpha = -1.0f;
	float LastDensity = -1.0f;
	float LastBrightness = -1.0f;
	FLinearColor BaseColor = FLinearColor(0.79f, 0.81f, 0.83f, 1.0f);
	float BaseBrightness = 2.0f;
	float BaseMaxOpacity = 0.40f;
	float BaseMinEmissive = 1.25f;
	FLinearColor PushedLookColor = FLinearColor(-1.0f, -1.0f, -1.0f, 1.0f);
	float PushedLookBrightness = -1.0f;
	float PushedLookMinEmissive = -1.0f;
	float PushedLookMaxOpacity = -1.0f;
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

	/** Stage 5.9: number of live spray droplets (age < life) and the resolved per-quality instance budget. */
	int32 GetActiveSprayCount() const;
	int32 GetSprayBudget() const { return ActiveSprayBudget; }
	int32 GetSpraySourceCount() const { return SpraySources.Num(); }
	/** Stage 5.9: total spray droplets spawned since BeginPlay (diagnostics). */
	uint64 GetSpraySpawnedTotal() const { return SpraySpawnedTotal; }

	/** Stage 6.0: live volumetric lake mist puffs (ISM instances with alpha > 0.02) and the resolved budget. */
	int32 GetActiveLakeMistCount() const;
	int32 GetLakeMistBudget() const { return ActiveLakeMistBudget; }
	int32 GetLakeMistPoolSize() const { return LakeMistInstanceCount; }

	// Diagnostics (ExoWaterAtmosphereStats).
	int32 GetBackendMode() const { return ActiveBackend; }
	int32 GetLastLakeTargetCount() const { return LastLakeTargets; }
	int32 GetLastRiverTargetCount() const { return LastRiverTargets; }
	int32 GetLastWaterfallTargetCount() const { return LastWaterfallTargets; }
	int32 GetLastRiverSegmentCount() const { return LastRiverSegments; }
	int32 GetLastRiverSource() const { return LastRiverSource; } // 0 none, 1 CollectRiversInBox, 2 SampleColumn grid fallback
	double GetLastUpdateMs() const { return LastUpdateMs; }

	// ------------------------------------------------------------------ Tunables
	/** Pool size (lakes only by default; rivers/falls are off unless Exo.Water.MistRivers / MistFalls are enabled). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	int32 MaxMistActors = 8;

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

	/** Horizontal lake mist ellipsoid radius = lake radius * this coverage (Stage 5.3: reaches close to the shore). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeMistCoverage = 0.95f;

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

	// --- Stage 5.2/5.3: own mist visuals -------------------------------------------------
	/** Stage 5.3: soft light-grey lake mist (base opacity density before noise / MaxOpacity cap). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistDensity = 0.62f;

	/** Neutral light-grey unlit mist colour (linear); Stage 5.3 replaced the dim cool blue-grey that read as black smoke. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	FLinearColor MistColor = FLinearColor(0.79f, 0.81f, 0.83f, 1.0f);

	/** Emissive multiplier: ~2.0 linear keeps the mist light grey over both bright water/sky and dark forest. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistBrightness = 2.0f;

	/** Hard per-puff opacity cap (M_MistSoft MaxOpacity): mist can never turn into an opaque grey/black blob. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	float MistMaxOpacity = 0.40f;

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

	/** Max lake puffs within the slot budget (nearest first). Stages 5.3: lakes fill the whole pool (8). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist|Own")
	int32 MaxLakePuffs = 8;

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

	// --- Stage 5.9 spray droplets (pooled ISM + fixed particle array) -----------------------
	/** One pooled spray droplet (fixed-size array, no per-frame allocations). */
	struct FExoSprayParticle
	{
		FVector Pos = FVector::ZeroVector;
		FVector Vel = FVector::ZeroVector;
		float Age = 0.0f;
		float Life = 0.0f;
		float Size = 4.0f;
		float Seed = 0.0f;
		bool bActive = false;
	};

	/** One cached spray spawn source (waterfall plunge line or rapid churn point) near the camera. */
	struct FExoSpraySource
	{
		FVector Pos = FVector::ZeroVector;
		FVector2D Dir = FVector2D(1.0, 0.0);
		float Strength = 0.0f;
		float WidthCm = 100.0f;
		/** 0 = rapid churn splash, 1 = waterfall / chute plunge. */
		int32 Kind = 0;
	};

	void EnsureSprayInitialized();
	void RefreshSpraySources(UWorld* World, const FVector& Camera);
	void UpdateSpray(float DeltaSeconds);
	void HideAllSpray();

	// --- Stage 6.0 WATER-FX: volumetric lake mist (pooled ISM, one draw call, <= 64 puffs) ----------------
	/** One pooled lake mist puff slot (deterministic anchor from the candidate lake column). */
	struct FExoLakeMistSlot
	{
		FVector Anchor = FVector::ZeroVector; // XY anchor, Z = water surface Z (cm)
		int32 CellX = 0;
		int32 CellY = 0;
		float Depth01 = 0.5f;
		float DistFade = 1.0f;
		float CurrentAlpha = 0.0f;
		bool bActive = false;
	};
	/** One lake-mist candidate grid cell found by the 3 Hz scan. */
	struct FExoLakeMistCand
	{
		int32 CellX = 0;
		int32 CellY = 0;
		float X = 0.0f;
		float Y = 0.0f;
		float SurfaceZ = 0.0f;
		float Dist = 0.0f;
		float Score = 0.0f;
	};

	void EnsureLakeMistInitialized();
	void RefreshLakeMist(UWorld* World, UExoWaterSubsystem* Water, const FVector& Camera);
	void UpdateLakeMist(float DeltaSeconds);
	void UpdateLakeMistLook(UWorld* World, bool bForce);
	void HideAllLakeMist();
	int32 ResolveLakeMistBudget() const;
	bool IsLakeMistEnabled() const;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> LakeMistISM;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> LakeMistMaterialAsset;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> LakeMistMID;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> LakeMistMeshAsset;

	static constexpr int32 MaxLakeMistInstances = 64;
	TArray<FExoLakeMistSlot> LakeMistSlots;
	TArray<FExoLakeMistCand> LakeMistCands;
	int32 LakeMistInstanceCount = 0;
	int32 ActiveLakeMistBudget = 0;
	int32 ActiveLakeMistCount = 0;
	float LakeMistStepCm = 600.0f;
	uint32 LakeMistSeed = 0;
	float LakeMistScanAccumulator = 0.0f;
	float LakeMistLookAccumulator = 0.0f;
	double LakeMistTime = 0.0;
	FVector LakeMistLastCamera = FVector(1.0e9f);
	FLinearColor LakeMistPushedColor = FLinearColor(-1.0f, -1.0f, -1.0f, 1.0f);
	float LakeMistPushedBrightness = -1.0f;
	float LakeMistPushedMinEmissive = -1.0f;
	float LakeMistPushedMaxOpacity = -1.0f;
	float LakeMistPushedDensity = -1.0f;
	FVector2D LakeMistPushedWind = FVector2D(-9.0, -9.0);
	bool bLakeMistInitialized = false;
	bool bLakeMistHidden = true;
	bool bLakeMistAssetsMissing = false;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> SprayISM;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> SprayMaterialAsset;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> SprayMeshAsset;

	static constexpr int32 MaxSprayInstances = 128;
	TArray<FExoSprayParticle> SprayParticles;
	TArray<FExoSpraySource> SpraySources;
	int32 SprayInstanceCount = 0;
	int32 ActiveSprayBudget = 0;
	uint64 SpraySpawnedTotal = 0;
	uint32 SprayRandState = 0x9E3779B9u;
	float SprayMistAccumulator = 0.0f;
	float SpraySpawnAccumulator = 0.0f;
	double LastSpraySourceRefresh = -1.0e9;
	bool bSprayInitialized = false;
	bool bSprayHidden = true;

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
