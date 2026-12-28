#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoWaterAudio.generated.h"

class AActor;
class UAudioComponent;
class USceneComponent;
class USoundWave;
class UExoWaterSubsystem;

/** Log category for the water audio subsystem (kept local to this feature so ExoLog.h stays untouched). */
DECLARE_LOG_CATEGORY_EXTERN(LogExoWaterAudio, Log, All);

/**
 * Shared ear-pressure model (Stage 3, Agent A9) - used by the water audio subsystem AND the underwater
 * post-process in AExoWorldEnvironment so audio and visuals agree on "how deep / how much pressure".
 *
 *   Pressure = saturate((SubmersionCm - 70) / 1200)
 *
 *   depth below surface:  0.7 m -> 0.00 | 1 m -> 0.025 | 2 m -> 0.11 | 3 m -> 0.19 | 5 m -> 0.36
 *                         8 m -> 0.61 | 10 m -> 0.78 | >= 12.7 m -> 1.00
 *
 * The dead band below 0.7 m keeps the visual/audio response completely still while wading or barely dipping
 * the camera; the pressure effect stays subtle at 1-2 m and becomes clearly noticeable from ~3-5 m.
 */
namespace ExoWaterAudio
{
	/** Ear pressure 0..1 for a camera submersion depth in cm (see formula above). */
	FORCEINLINE float ComputeEarPressureFromSubmersion(float SubmersionCm)
	{
		return FMath::Clamp((SubmersionCm - 70.0f) / 1200.0f, 0.0f, 1.0f);
	}

	/** Asset names (also documented in WATER_AUDIO.md). */
	extern EXOWORLD_API const TCHAR* const StreamLoopName;
	extern EXOWORLD_API const TCHAR* const LakeWavesLoopName;
	extern EXOWORLD_API const TCHAR* const WaterfallLoopName;
	extern EXOWORLD_API const TCHAR* const UnderwaterLoopName;
	extern EXOWORLD_API const TCHAR* const EarPressureLoopName;
	extern EXOWORLD_API const TCHAR* const DiveSplashName;
	extern EXOWORLD_API const TCHAR* const FrogCroakNames[3];
}

/** Voice slots owned by the subsystem. Target-driven loops first, one-shots last. */
enum class EExoWaterAudioVoice : uint8
{
	Stream = 0,
	LakeWaves = 1,
	Waterfall = 2,
	Underwater = 3,
	EarPressure = 4,
	DiveSplash = 5,
	Frog0 = 6,
	Frog1 = 7,
	Frog2 = 8,
	Count = 9
};

/** Static description of one voice slot (used to create the UAudioComponents and to label logs). */
struct FExoWaterAudioVoiceDesc
{
	const TCHAR* Label = TEXT("");
	const TCHAR* SoundName = TEXT("");
	/** True = positional UAudioComponent (spatialised), false = 2D at the listener. */
	bool bSpatial = false;
	/** Design (near-field) audible range in cm; distance gain reaches zero there. */
	float RangeCm = 0.0f;
	/** Base volume at distance 0 (before distance gain). */
	float BaseVolume = 0.0f;
};

struct FExoWaterAudioVoiceState
{
	float CurrentVolume = 0.0f;
	float TargetVolume = 0.0f;
	float CurrentPitch = 1.0f;
	float TargetPitch = 1.0f;
	float AppliedVolume = -1.0f;
	float AppliedPitch = -1.0f;
	float StopDelay = 0.0f;
	/** Play() was called and Stop() not yet. */
	bool bStarted = false;
	/** One-shot bookkeeping (frogs, dive splash): world time at which the voice is finished. */
	double OneShotEndTime = -1.0;
	FVector LastLocation = FVector(1.0e9, 0.0, 0.0);
	bool bAppliedLowPass = false;
	bool bLowPassEnabled = false;
	float AppliedLowPassHz = -1.0f;
	/** Index into the frog croak assets (frog voices only), for diagnostics. */
	int32 SampleVariant = -1;
};

/**
 * Stage 3 (Agent A9) - local, cosmetic water audio: streaming rivers/streams, lake waves, quiet frog croaks,
 * waterfall roar, dive splash, muffled underwater ambience and a depth-scaled ear-pressure layer.
 *
 * Game/PIE only, never created/active on dedicated servers (IsTickable() is false there). One hidden owner
 * actor holds a small pool of UAudioComponents (9 voices, all RF_Transient): 5 target-driven loops, 1 dive-splash
 * one-shot and 3 frog-croak one-shot slots. Every ~0.12 s the subsystem samples the water at the local camera
 * through the published UExoWaterSubsystem API (QueryWaterAt / GetColumnSurface / CollectCellsInBox) plus
 * ExoHydrology::SampleColumn for the waterfall scan; volumes/pitches are interpolated every frame so surface
 * <-> underwater crossfades are smooth. Missing SoundWave assets are logged once and simply stay silent.
 *
 * Console:
 *   Exo.Water.Audio 0|1     master switch (default 1)
 *   Exo.Water.AudioDebug 0|1  periodic 2 s state summary in the log (default 0)
 *   ExoWaterAudioStatus     one-shot state dump
 *
 * See WATER_AUDIO.md for synthesis, placement logic, volumes and QA evidence.
 */
UCLASS()
class EXOWORLD_API UExoWaterAudioSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	static constexpr int32 NumVoices = static_cast<int32>(EExoWaterAudioVoice::Count);

	UExoWaterAudioSubsystem();

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaSeconds) override;

	static UExoWaterAudioSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ Public state (HUD / QA / docs)
	/** Smoothed ear pressure 0..1 derived from the camera submersion (ExoWaterAudio::ComputeEarPressureFromSubmersion). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water|Audio")
	float GetEarPressure() const { return EarPressure; }

	/** Raw camera submersion below the water surface in cm (0 when above water), refreshed every ~0.12 s. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water|Audio")
	float GetCurrentSubmersionCm() const { return CurrentSubmersionCm; }

	/** Raw camera underwater flag from the last sample (real QueryWaterAt, no debug force). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water|Audio")
	bool IsCameraUnderwaterAudio() const { return bCameraUnderwater; }

	/** Smoothed surface -> underwater crossfade 0..1. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Water|Audio")
	float GetUnderwaterCrossfade() const { return UnderwaterAmount; }

	/** Current smoothed volume multiplier of a voice slot (0..NumVoices-1). */
	float GetVoiceVolume(EExoWaterAudioVoice Voice) const;
	/** Current smoothed pitch of a voice slot. */
	float GetVoicePitch(EExoWaterAudioVoice Voice) const;
	/** True while the voice's UAudioComponent has been started and not stopped yet. */
	bool IsVoiceStarted(EExoWaterAudioVoice Voice) const;
	/** Number of voices currently started (loops + one-shots). */
	int32 GetStartedVoiceCount() const;
	/** Sound asset name wired to a voice slot (see FExoWaterAudioVoiceDesc). */
	static const FExoWaterAudioVoiceDesc& GetVoiceDesc(int32 VoiceIndex);

	/** One-line human-readable state (console command / logs). */
	FString BuildStatusString() const;
	/** Writes BuildStatusString() to LogExoWaterAudio. */
	void LogStatus(const TCHAR* Reason) const;

	/** True once the hidden owner actor + component pool exist. */
	bool IsAudioPoolReady() const { return OwnerActor != nullptr && VoiceComponents.Num() == NumVoices; }

private:
	// ------------------------------------------------------------------ Setup / teardown
	bool EnsureAudioPool();
	void TeardownAudioPool();
	void StopAllVoices(const TCHAR* Reason, bool bLog);
	USoundWave* LoadSoundAsset(const TCHAR* SoundName);
	UAudioComponent* CreateVoiceComponent(int32 VoiceIndex, const FExoWaterAudioVoiceDesc& Desc, USoundWave* Sound);
	void ApplyVoiceLowPass(int32 VoiceIndex, bool bEnabled, float CutoffHz);

	// ------------------------------------------------------------------ Sampling
	void SampleAndSetTargets(UExoWaterSubsystem& Water, const FVector& CamPos, double WorldTime);
	void UpdateWaterfallCandidate(UExoWaterSubsystem& Water, const FVector& CamPos, uint32 Seed);
	void TriggerFrog(UExoWaterSubsystem& Water, const FVector& CamPos, double WorldTime);
	void TriggerDiveSplash(const FVector& CamPos, double WorldTime);
	/** Plays a one-shot on a voice slot using SoundName; returns true when started. */
	bool StartOneShot(int32 VoiceIndex, USoundWave* Sound, float Volume, float Pitch, const FVector* Location, double WorldTime, float DurationSeconds);

	// ------------------------------------------------------------------ Per-frame
	void UpdateVoiceVolumes(float DeltaSeconds);
	void UpdateOneShotVoices(double WorldTime);

	// ------------------------------------------------------------------ Config / state
	UPROPERTY(Transient)
	TObjectPtr<AActor> OwnerActor;

	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> OwnerRoot;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UAudioComponent>> VoiceComponents;

	UPROPERTY(Transient)
	TMap<FName, TObjectPtr<USoundWave>> SoundCache;

	TSet<FName> MissingSoundsLogged;
	FExoWaterAudioVoiceState VoiceStates[NumVoices];
	/** Desired world location of each spatial voice (set when targets are sampled, applied while playing). */
	FVector VoiceTargetLocations[NumVoices] = {};
	bool bVoiceHasLocation[NumVoices] = {};

	/** Cached one-shot references (weak ownership kept by SoundCache). */
	TObjectPtr<USoundWave> DiveSplashSound;
	TObjectPtr<USoundWave> FrogSounds[3];

	FRandomStream Rng;
	bool bRngSeeded = false;

	// Master switch / debug cvar edge detection.
	bool bWasEnabled = true;
	bool bLoggedCvarOff = false;
	bool bLoggedDedicatedSkip = false;
	bool bLoggedMissingWorld = false;

	// Timing.
	float UpdateAccumulator = 0.0f;
	double NextSummaryLogTime = 0.0;
	double NextPeriodicLogTime = 0.0;
	double LastFrogSpawnTime = -1000.0;
	double NextFrogTime = 0.0;
	bool bFrogScheduleArmed = false;
	double UnderwaterEnterTime = 0.0;
	float DiveMaxSubmersionCm = 0.0f;
	float DiveMaxPressure = 0.0f;
	float LastLoggedUnderwaterPressure = -1.0f;

	// Audio state (raw + smoothed).
	bool bCameraUnderwater = false;
	float CurrentSubmersionCm = 0.0f;
	float CurrentColumnDepthCm = 0.0f;
	float RawEarPressure = 0.0f;
	float EarPressure = 0.0f;
	float UnderwaterAmount = 0.0f;
	float SurfaceFactor = 1.0f;

	// Surface sources from the last sample (for diagnostics / status).
	bool bHasStream = false;
	FVector StreamLocation = FVector::ZeroVector;
	float StreamDistanceCm = 0.0f;
	float StreamSpeedCmS = 0.0f;

	bool bHasLake = false;
	FVector LakeLocation = FVector::ZeroVector;
	float LakeDistanceCm = 0.0f;
	float LakeSurfaceZcm = 0.0f;

	bool bHasWaterfall = false;
	FVector WaterfallLocation = FVector::ZeroVector;
	float WaterfallDistanceCm = 0.0f;
	FString WaterfallSource;

	// Nearest calm (lake / slow) water column from the last ring sample - frog habitat reference.
	float NearestCalmSurfaceZcm = 0.0f;
	float NearestCalmDistanceCm = 1.0e9f;

	// Waterfall scan cache (baseline hydrology grid) - refreshed at 2 Hz.
	double NextWaterfallScanTime = 0.0;
	bool bBaselineFallFound = false;
	FVector BaselineFallLocation = FVector::ZeroVector;
	float BaselineFallDistCm = 0.0f;
	int32 BaselineFallCells = 0;
	/** Short hysteresis: a narrow fall column can slip between grid samples for one scan; keep it for ~2.5 s. */
	bool bHysteresisFallValid = false;
	FVector HysteresisFallLocation = FVector::ZeroVector;
	float HysteresisFallDistCm = 0.0f;
	double HysteresisFallTime = 0.0;

	// Waterfall source transition logging.
	bool bWasWaterfallNear = false;
	FVector LastLoggedFallLocation = FVector::ZeroVector;

	double CurrentWorldTime = 0.0;
};
