#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoMountainFog.generated.h"

class AExoWorldEnvironment;
class UExoChunkSubsystem;
class UStaticMeshComponent;
class UMaterialInstanceDynamic;
class UStaticMesh;
class UMaterialInterface;

/**
 * Stage 5.5 (Agent SKY) - mountain fog / low clouds around the player.
 *
 * A local-only, visual-only actor spawned by AExoWorldEnvironment::BeginPlay. Every ~0.8 s it samples the terrain
 * height on a 15x15 world-anchored cell grid (48 m spacing, 672 m span) around the camera through
 * UExoChunkSubsystem::GetTerrainHeightCm and derives, per cell:
 *   - local relief (max - min over the 3x3 neighbourhood),
 *   - valley depth (5x5 mean - cell height)  -> VALLEY banks  : wide flat mist filling hollows / saddles,
 *   - local prominence (cell height - 5x5 mean) -> PEAK CAPS : rounded clouds sitting on summits / ridgelines.
 * A deterministic per-cell hash modulates the score so banks cluster naturally. The best candidates (up to 20,
 * at least 2 cells apart) are assigned to a pool of soft ellipsoid puffs (SM_FogPuff + M_MountainFog, the proven
 * Stage 5.3 light-grey soft mist graph: radial limb, world-space noise breakup, depth fade, near-camera fade,
 * MinEmissive floor so a bank is never black, hard MaxOpacity cap ~0.42 so it never becomes an opaque blob).
 * Banks fade in / out and ease towards their cell as the player moves, and drift slowly with UExoWindSubsystem.
 *
 * Strength follows the time of day (strong at dawn 04:00-09:00 and evening 18:00-23:00, soft around midday and
 * light at deep night); the MID colour / brightness / MinEmissive follow the environment's night / golden-hour
 * amounts (warm at sunrise/sunset, neutral light grey by day, dim blue-grey at night). When the sampled area has
 * no relief (flat plains) no bank is visible -> zero render cost. CVars: Exo.Sky.MountainFog (0/1),
 * Exo.Sky.MountainFogStrength (multiplier). Console command: ExoMountainFogStats.
 */
UCLASS()
class EXOWORLD_API AExoMountainFog : public AActor
{
	GENERATED_BODY()

public:
	AExoMountainFog();

	virtual void Tick(float DeltaSeconds) override;

	static AExoMountainFog* EnsureForWorld(UWorld* World, AExoWorldEnvironment* Env);

	/** Pushes the time-of-day look (called every Tick from the environment state). */
	void ApplySkyTime(float Hour, float NightAmt, float GoldenAmt, float SunLightFrac);

	bool IsActive() const { return ActiveBanks > 0; }
	int32 GetActiveBankCount() const { return ActiveBanks; }
	/** Stage 5.7 perf: max simultaneously active puffs for the current preset / Exo.Sky.MountainFog.MaxPuffs. */
	int32 GetPuffBudget() const;
	int32 GetPuffBudgetLastApplied() const { return AppliedPuffBudget; }
	int32 GetCandidateCount() const { return SelectedCount; }
	int32 GetSampledMaxReliefCm() const { return SampledMaxReliefCm; }
	/** 0 = none, 1 = hills/valleys, 2 = peaks/ridges (region description of the last scan). */
	const TCHAR* GetLastRegionName() const;
	/** Seconds since the last terrain scan. */
	float GetTimeSinceLastScan() const { return TimeSinceLastScan; }
	void ForceRefresh();
	void LogStats(const TCHAR* Reason) const;
	float GetLastScanMs() const { return LastScanMs; }

	// ------------------------------------------------------------------ Tunables
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	int32 MaxBanks = 20;

	/** World-anchored cell spacing of the terrain scan (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float GridSpacingCm = 4800.0f;

	/** Grid half count: (2*half+1)^2 cells centred on the camera cell (7 -> 15x15 cells, 672 m span). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	int32 GridHalfCount = 7;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float UpdateIntervalSeconds = 0.8f;

	/** Minimum 3x3 local relief (cm) for any bank candidate. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float MinReliefCm = 1500.0f;

	/** Minimum 3x3 relief (cm) for a peak-cap candidate. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float PeakReliefCm = 2200.0f;

	/** Minimum depth below the 5x5 mean (cm) for a valley bank candidate. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float MinValleyDepthCm = 500.0f;

	/** Minimum candidate score (below this a cell produces no fog). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float MinBankScore = 1500.0f;

	/** Alpha units per second while fading in / out. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float FadeAlphaPerSecond = 0.55f;

	/** Exponential easing rate of bank position / size towards the cell target. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float MoveInterpSpeed = 0.65f;

	/** Base opacity density pushed to the MID (effective alpha = min(density * limb * noise * fade, MaxOpacity)). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float BankDensity = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float BankMaxOpacity = 0.42f;

	/** Slow wind drift amplitude (cm) and speed (cm/s) around the anchor cell. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float DriftAmplitudeCm = 750.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float DriftSpeedCmS = 26.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|MountainFog")
	float BankDensityDay = 0.55f;

private:
	struct FCandidate
	{
		int64 CellKey = 0;
		int32 Gx = 0;
		int32 Gy = 0;
		FVector Anchor = FVector::ZeroVector;
		FVector Radii = FVector(3000.0f, 3000.0f, 900.0f);
		float Score = 0.0f;
		float Score01 = 0.0f;
		bool bPeakCap = false;
	};

	struct FBankState
	{
		int64 CellKey = 0;
		bool bAssigned = false;
		bool bVisible = false;
		FVector Anchor = FVector::ZeroVector;
		FVector CurLoc = FVector::ZeroVector;
		FVector TargetLoc = FVector::ZeroVector;
		FVector CurRadii = FVector(3000.0f, 3000.0f, 1000.0f);
		FVector TargetRadii = FVector(3000.0f, 3000.0f, 1000.0f);
		float CurAlpha = 0.0f;
		float TargetAlpha = 0.0f;
		float Phase = 0.0f;
		/** Stage 5.7: score of the matched candidate (refreshed by the 0.8 s scan) and last pushed MID Density. */
		float MatchedScore01 = 0.0f;
		float LastPushedDensity = -1.0f;
	};

	void InitFog(AExoWorldEnvironment* Env);
	void RefreshCandidates(UExoChunkSubsystem* Chunk, const FVector& CameraLocation);
	void PushTimeLookToMIDs();
	bool GetCameraLocation(FVector& OutLocation) const;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> BankComps;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> BankMIDs;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> PuffMesh;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> PuffMaterial;

	TWeakObjectPtr<AExoWorldEnvironment> EnvPtr;

	TArray<FCandidate> Candidates;     // selected candidates (assigned or not)
	TArray<FBankState> BankStates;     // parallel to BankComps / BankMIDs
	TSet<int64> CandidateKeys;

	bool bInitialized = false;
	bool bAssetsOk = false;
	float ScanTimer = 0.0f;
	double LastScanRealTime = -1.0e9;
	float TimeSinceLastScan = 100.0f;
	float LastScanMs = 0.0f;
	int32 SampledMaxReliefCm = 0;
	int32 SampledValleys = 0;
	int32 SampledPeaks = 0;
	int32 SelectedCount = 0;
	int32 ActiveBanks = 0;
	int32 AppliedPuffBudget = -1;
	float LastLoggedStatRealTime = -100.0f;
	bool bLoggedScanOnce = false;
	double DriftTime = 0.0;
	FVector WindDir2D = FVector(1.0f, 0.0f, 0.0f);

	// Time-of-day state (from ApplySkyTime).
	float CurHour = 10.0f;
	float CurNightAmt = 0.0f;
	float CurGoldenAmt = 0.0f;
	float CurTimeStrength = 0.7f;
	float CurMistR = 0.82f;
	float CurMistG = 0.84f;
	float CurMistB = 0.87f;
	float CurBrightness = 2.0f;
	float CurMinEmissive = 1.2f;
	float CurMaxOpacity = 0.42f;
	float PushedMistR = -1.0f;
	float PushedMistG = -1.0f;
	float PushedMistB = -1.0f;
	float PushedBrightness = -1.0f;
	float PushedMinEmissive = -1.0f;
	float PushedMaxOpacity = -1.0f;
};
