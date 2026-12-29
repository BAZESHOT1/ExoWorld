// ExoWorld Stage 5.5 (Agent AUDIO) - pooled local-player construction & tree SFX + helpers.
// Local/cosmetic only: never created/active on dedicated servers. See STAGE_5_5_AUDIO.md.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "ExoGameAudioSubsystem.generated.h"

class AActor;
class UAudioComponent;
class USceneComponent;
class USoundWave;

/** Log category for the Stage 5.5 game audio subsystem / trigger helpers. */
DECLARE_LOG_CATEGORY_EXTERN(LogExoAudio, Log, All);

/** Sound material family derived from a block definition. */
enum class EExoAudioMaterial : uint8
{
	Wood = 0,
	Stone = 1,
	Metal = 2
};

/** Assembly stage of a mallet hit (see ExoAudio::ComputeHitStage). */
enum class EExoAudioHitStage : uint8
{
	/** 0 -> 25: hollow rattly knock. */
	Frame = 0,
	/** 25 -> 50 / 50 -> 75: firmer knock + small debris. */
	Partial = 1,
	/** 75 -> 100: solid clunk + tiny bright completion tick. */
	Final = 2
};

/** Voice pool kind: short action SFX (construction) or world/tree SFX with a wider falloff. */
enum class EExoAudioPoolKind : uint8
{
	Action = 0,
	World = 1
};

/**
 * Pure helpers + trigger entry points shared by Stage4/ExoBuildComponent (construction feedback) and
 * Trees/ExoAlderActor (chopping / felling feedback). All calls are local-player cosmetic: they forward to the
 * world's UExoGameAudioSubsystem, which plays pooled 3D UAudioComponents from /Game/Audio/Construction and
 * /Game/Audio/Trees. Missing assets (or no audio subsystem, e.g. dedicated server) are silently ignored.
 */
namespace ExoAudio
{
	EXOWORLD_API const TCHAR* MaterialName(EExoAudioMaterial Material);
	EXOWORLD_API const TCHAR* HitStageName(EExoAudioHitStage Stage);

	/** Wood / Stone / Metal from the block id + category/family (pure, selftested). */
	EXOWORLD_API EExoAudioMaterial ClassifyBlock(FName BlockId, EExoBlockCategory Category, EExoBlockFamily Family);
	EXOWORLD_API EExoAudioMaterial ClassifyBlock(const FExoBlockDef* Def);

	/**
	 * Mallet hit stage from the block progress before the hit and after it (server adds 25 per hit, max 100):
	 *   after <= 25  -> Frame   (0 -> 25)
	 *   after >= 100 -> Final   (75 -> 100)
	 *   otherwise    -> Partial (25 -> 50, 50 -> 75)
	 */
	EXOWORLD_API EExoAudioHitStage ComputeHitStage(int32 ProgressBefore, int32 ProgressAfter);

	/** Per-event minimum retrigger interval in seconds (avoids machine-gun repeats; 0 = no limit). */
	EXOWORLD_API float MinIntervalForEventKey(FName EventKey);
	/** Pitch jitter half-width (fraction, e.g. 0.10 = +/-10%) for an event key. */
	EXOWORLD_API float PitchJitterForEventKey(FName EventKey);
	/** Base linear volume for an event key (before Strength). */
	EXOWORLD_API float BaseVolumeForEventKey(FName EventKey);

	/**
	 * Local-player construction feedback.
	 *   Event = "Hit":   mallet hit on a block being built; ProgressBefore = block progress before the hit (0..99,
	 *                    -1 = unknown -> Partial). Material from BlockDefId via ExoBlocks::Find.
	 *   Event = "Break": dismantle / block removed (material from BlockDefId).
	 *   Event = "Place": frame placed (material from BlockDefId).
	 *   Event = "Swing": quiet mallet swing whoosh (material ignored).
	 * Returns true when a pooled voice was started.
	 */
	EXOWORLD_API bool PlayConstructionEvent(const UObject* WorldContextObject, FName Event, const FVector& Location,
		FName BlockDefId = NAME_None, int32 ProgressBefore = -1, float Strength = 1.0f);

	/**
	 * Tree / shrub feedback (3D, wider falloff):
	 *   Event = "Chop" | "ChopBreak" | "Creak" | "Fall" | "Impact" | "Shrub".
	 */
	EXOWORLD_API bool PlayTreeEvent(const UObject* WorldContextObject, FName Event, const FVector& Location, float Strength = 1.0f);

	/** Selftests for the pure helpers (integrator wires into ExoSelfTestCommandlet). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

/**
 * Stage 5.5 - pooled local-player SFX subsystem.
 *
 * Game/PIE only, never created/active on dedicated servers. One hidden owner actor holds a fixed pool of
 * 24 transient UAudioComponents: 16 "action" voices (construction / assembly / dismantle, inner 1.8 m,
 * falloff 38 m, LPF with distance) and 8 "world" voices (tree chop / creak / fall / impact, inner 4 m,
 * falloff 55 m, LPF with distance). NaturalSound attenuation with a smooth tail and distance low-pass so
 * far sounds are both quieter and duller (no sharp cutoff). Each event key has round-robin variant selection,
 * random pitch jitter and a minimum retrigger interval to avoid machine-gun repeats.
 *
 * Console:
 *   ExoAudioStatus           one-shot state dump (pool, active voices, play counters, last event)
 *   ExoAudioTest [all|construction|tree]  plays a demo of every event in front of the local player (QA)
 *
 * Sound assets (CC0, procedural numpy synthesis, Scripts/audio/synthesize_construction_audio.py + synthesize_audio_stage55.py):
 *   /Game/Audio/Construction/S_Con_Hit_<Wood|Stone|Metal>_<Frame|Partial|Final>_1..3
 *   /Game/Audio/Construction/S_Con_Break_<Wood|Stone|Metal>_1..3
 *   /Game/Audio/Construction/S_Con_Place_<Wood|Stone|Metal>_1..3
 *   /Game/Audio/Construction/S_Con_Swing_1..2
 *   /Game/Audio/Trees/S_TreeChop_1..5, S_TreeChopBreak_1..3, S_TreeCreak_1..3, S_TreeFall_1..3,
 *                     S_TreeImpact_1..3, S_ShrubSnap_1..3
 */
UCLASS()
class EXOWORLD_API UExoGameAudioSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	static constexpr int32 NumActionVoices = 16;
	static constexpr int32 NumWorldVoices = 8;
	static constexpr int32 NumVoices = NumActionVoices + NumWorldVoices;

	/** Action voice attenuation (construction): inner radius / falloff in cm. */
	static constexpr float ActionInnerCm = 180.0f;
	static constexpr float ActionFalloffCm = 3800.0f;
	/** World voice attenuation (trees): inner radius / falloff in cm. */
	static constexpr float WorldInnerCm = 400.0f;
	static constexpr float WorldFalloffCm = 5500.0f;
	static constexpr float MaxAttenuationDb = -50.0f;
	static constexpr float ActionLpfStartCm = 900.0f;
	static constexpr float ActionLpfEndHz = 2600.0f;
	static constexpr float WorldLpfStartCm = 1200.0f;
	static constexpr float WorldLpfEndHz = 2000.0f;

	UExoGameAudioSubsystem();

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	static UExoGameAudioSubsystem* Get(const UObject* WorldContextObject);

	/** True once the hidden owner actor + component pool exist. */
	bool IsPoolReady() const { return OwnerActor != nullptr && VoiceComponents.Num() == NumVoices; }

	/** Construction events: "Hit" | "Break" | "Place" | "Swing" (see ExoAudio::PlayConstructionEvent). */
	bool PlayConstructionEvent(FName Event, const FVector& Location, FName BlockDefId, int32 ProgressBefore = -1,
		float Strength = 1.0f);
	/** Tree events: "Chop" | "ChopBreak" | "Creak" | "Fall" | "Impact" | "Shrub". */
	bool PlayTreeEvent(FName Event, const FVector& Location, float Strength = 1.0f);

	/** QA: plays a demo of all construction and/or tree events in front of the local player. Returns the number started. */
	int32 PlayDemo(const FString& Group, const FVector& Location);

	int32 GetActiveVoiceCount() const;
	int32 GetTotalPlays() const { return TotalPlays; }
	int32 GetSkippedPlays() const { return SkippedPlays; }
	FString BuildStatusString() const;
	void LogStatus(const TCHAR* Reason) const;

	/** Test/diagnostics hook: number of voice slots. */
	int32 GetVoiceCount() const { return VoiceComponents.Num(); }

private:
	void EnsurePool();
	void TeardownPool();
	USoundWave* LoadWave(const TCHAR* Folder, const FString& SoundName);
	UAudioComponent* CreateVoiceComponent(int32 Index, bool bWorldKind);
	/** Resolves asset name/kind for an event key, applies min-interval + round-robin + pitch jitter, plays on the pool. */
	bool PlayResolvedEvent(FName Key, const FVector& Location, float Strength, const FString& Desc);
	/** Core pooled playback: picks a free/oldest voice of the kind, applies attenuation bucket already set on the comp. */
	bool PlayOnPool(EExoAudioPoolKind Kind, USoundWave* Wave, const FVector& Location, float Volume, float Pitch, FName EventKey, FName SoundName);

	UPROPERTY(Transient)
	TObjectPtr<AActor> OwnerActor;

	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> OwnerRoot;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UAudioComponent>> VoiceComponents;

	/** bWorldKind per pool slot. */
	bool VoiceIsWorld[NumVoices] = {};
	/** World time (s) when the slot last started, for oldest-voice stealing. */
	double VoiceStartTime[NumVoices] = {};
	FName VoiceEventKey[NumVoices] = {};

	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<USoundWave>> WaveCache;

	TSet<FString> MissingLogged;

	/** Per-event-key state: min-interval timestamp + round-robin variant cursor. */
	struct FEventState
	{
		double LastPlayTime = -1000.0;
		int32 NextVariant = -1;
		int32 NumVariants = 0;
		int32 Plays = 0;
		int32 SkippedByInterval = 0;
	};
	TMap<FName, FEventState> EventStates;

	FRandomStream Rng;
	bool bRngSeeded = false;
	bool bLoggedDedicatedSkip = false;

	int32 TotalPlays = 0;
	int32 SkippedPlays = 0;
	int32 MissingAssetPlays = 0;
	FString LastEventString;
};
