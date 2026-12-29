#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoTimeSubsystem.generated.h"

class AExoWorldEnvironment;

/**
 * Stage 5.5 (Agent SKY) - celestial clock math shared by the time subsystem, the environment rig and the sky visuals.
 *
 * Model: an equinox sun on a latitude-28.5 degree planet (declination 0), with a 12.5 h day and 11.5 h night:
 *   06:00 sunrise due east (+X, elevation 0) -> ~12:15 transit at 61.5 degrees elevation towards -Y ->
 *   18:30 sunset due west (-X, elevation 0) -> night on the lower arc, nadir at ~00:15 (-61.5 degrees).
 *   The hour angle is piecewise linear in the clock (a slightly faster arc at night), so the sun still travels a
 *   smooth great circle; the moon rides the antipodal arc (tilted a few degrees so it is not a perfect anti-sun).
 * All functions here are pure and thread-safe.
 */
namespace ExoTime
{
	/** Default new-world clock values. */
	inline constexpr float DefaultStartHour = 8.5f;         // 08:30 - warm morning sun (~32 deg elevation)
	inline constexpr float DefaultDayLengthMinutes = 20.0f; // real minutes for one full 24 h cycle
	inline constexpr float MaxSunElevationDegrees = 61.5f;
	inline constexpr float SunriseHour = 6.0f;
	inline constexpr float SunsetHour = 18.5f;

	/** Wraps any hour value into [0, 24). */
	EXOWORLD_API float WrapHours(float Hours);

	/** Pure text format / parser for Saved/WorldSaves/<slot>/worldtime.exot ("hour=..;dayLength=..;enabled=.."). */
	EXOWORLD_API FString FormatWorldTime(float Hours, float DayLengthMinutes, bool bCycleEnabled);
	EXOWORLD_API bool ParseWorldTime(const FString& Text, float& OutHours, float& OutDayLengthMinutes, bool& bOutCycleEnabled);

	/** Smooth 0..1 mountain-fog time-of-day strength (strong at dawn ~06:45 and evening ~20:30, soft at midday). */
	EXOWORLD_API float ComputeMountainFogTimeStrength(float Hours);

	/** Unit vector pointing from the world towards the sun (Z < 0 at night). */
	EXOWORLD_API FVector GetSunDirection(float Hours);

	/** Unit vector pointing from the world towards the moon (roughly opposite the sun, tilted a few degrees). */
	EXOWORLD_API FVector GetMoonDirection(float Hours);

	EXOWORLD_API float GetSunElevationDegrees(float Hours);
	EXOWORLD_API float GetMoonElevationDegrees(float Hours);

	/** Smooth 0..1 daylight factor for gameplay/power: 0 with the sun at/below the horizon, 1 above ~10 degrees. */
	EXOWORLD_API float ComputeDaylight01(float Hours);

	/** Smooth 0..1 moon visibility: 1 at deep night with the moon up, 0 during the day. */
	EXOWORLD_API float ComputeMoonStrength01(float Hours);

	/** World-space unit axis of the celestial pole (the star dome rotates around it with the hour angle). */
	EXOWORLD_API FVector GetCelestialPoleAxis();

	/** Hour angle in radians (0 at noon, negative in the morning, +PI at midnight). */
	EXOWORLD_API float GetHourAngleRadians(float Hours);
}

/**
 * Replicated time-of-day holder (spawned on the authority by UExoTimeSubsystem, never placed in a map).
 * bAlwaysRelevant so late joiners immediately receive the current clock.
 */
UCLASS(NotPlaceable)
class EXOWORLD_API AExoWorldTimeSync : public AActor
{
	GENERATED_BODY()

public:
	AExoWorldTimeSync();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Authority: updates the replicated clock and forces a net update when something changed. */
	void SetServerState(float InHours, float InDayLengthMinutes, bool bInCycleEnabled, float InTimeScale);

	/** Replicated clock, hours in [0, 24). OnRep applies it to clients through the time subsystem. */
	UPROPERTY(ReplicatedUsing = OnRep_TimeState, BlueprintReadOnly, Category = "ExoWorld|Time")
	float Hours = ExoTime::DefaultStartHour;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "ExoWorld|Time")
	float DayLengthMinutes = ExoTime::DefaultDayLengthMinutes;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "ExoWorld|Time")
	bool bCycleEnabled = true;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "ExoWorld|Time")
	float TimeScale = 1.0f;

private:
	UFUNCTION()
	void OnRep_TimeState();
};

/**
 * Stage 5.5 (Agent SKY) - server-authoritative day/night clock.
 *
 *   - Authority (standalone / listen server / dedicated server): advances Hours by dt / (DayLengthMinutes * 60) * 24
 *     (times Exo.Time.Scale) while the cycle is enabled, applies the clock to AExoWorldEnvironment::ApplyWorldTime(),
 *     replicates through AExoWorldTimeSync and persists to Saved/WorldSaves/<slot>/worldtime.exot
 *     (text: "hour=..;dayLength=..;enabled=.."; saved on change, every ~10 s and on shutdown; a slot reset deletes it).
 *   - Clients: keep a local estimate advancing at the replicated rate and blend tiny corrections from the server
 *     every replication (~0.25 s), so the sky moves smoothly; SetTimeOfDayHours/AddTimeHours log and are ignored.
 *
 * Console variables: Exo.Time.Enabled (0/1, default 1), Exo.Time.DayLengthMinutes (default 20),
 * Exo.Time.Scale (default 1; multiplies the cycle speed). Console command: ExoTimeInfo.
 */
UCLASS()
class EXOWORLD_API UExoTimeSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	// ------------------------------------------------------------------ UWorldSubsystem / FTickableGameObject
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override;

	// ------------------------------------------------------------------ Public API (Stage 5.5 contract)
	static UExoTimeSubsystem* Get(const UObject* WorldContextObject);

	/** Current time of day in hours, continuous [0, 24). */
	float GetTimeOfDayHours() const { return Hours; }

	/** Authority: sets the clock (wrapped into [0, 24)), applies it, replicates and saves. Clients: logs and ignores. */
	void SetTimeOfDayHours(float Hours);

	/** Authority: adds DeltaHours (can be negative); see SetTimeOfDayHours. */
	void AddTimeHours(float DeltaHours);

	bool IsTimeCycleEnabled() const { return bCycleEnabled; }
	void SetTimeCycleEnabled(bool bEnabled);

	/** Real minutes for one full 24 h cycle. */
	float GetDayLengthMinutes() const { return DayLengthMinutes; }
	void SetDayLengthMinutes(float Minutes);

	/** 0 at night (sun at/below the horizon), 1 at high sun; smooth. */
	float GetDaylight01() const;

	/** Unit vector toward the sun in world space (below the horizon at night). */
	FVector GetSunDirectionWorld() const;

	/** 0..1 moon visibility (1 at deep night with the moon up, 0 in daytime). */
	float GetMoonStrength01() const;

	// ------------------------------------------------------------------ Extras
	bool IsAuthority() const { return bAuthority; }
	/** True while the time cycle advances (enabled and not paused). */
	bool IsAdvancing() const { return bCycleEnabled && DayLengthMinutes > 0.0f && TimeScale > 0.0f; }
	/** Local speed multiplier (Exo.Time.Scale). */
	float GetTimeScale() const { return TimeScale; }

	/** Called by AExoWorldEnvironment once its rig is built: pushes the current clock to it immediately. */
	void NotifyEnvironmentBuilt(AExoWorldEnvironment* Env);

	/** Client: called by AExoWorldTimeSync::OnRep_TimeState with the replicated server state. */
	void ReceiveServerTime(float InHours, float InDayLengthMinutes, bool bInCycleEnabled, float InTimeScale);

	/** Forces the clock into the environment right now (skips the "unchanged" check). */
	void ApplyToEnvironmentNow();

	/** Persists the current state now (authority only). */
	void SaveNow(const TCHAR* Reason);
	/** Loads the state for the current slot if not loaded yet (authority only). */
	void EnsureLoaded();

	/** One-line state dump (ExoTimeInfo). */
	void LogState(const TCHAR* Reason) const;

	/** Save slot directory name resolved from the world manager / chunk subsystem (empty when unknown). */
	FString ResolveSaveSlot() const;
	/** Full path of worldtime.exot for a slot (empty when Slot is empty). */
	static FString WorldTimeFilePath(const FString& Slot);

	/** QA / self-test helper: apply an arbitrary hour locally to the environment without touching the clock. */
	void DebugApplyLocalHour(float Hour);

private:
	void PollCVarsAuthority();
	void PollCVarsClient();
	void TickAuthority(float DeltaTime);
	void TickClient(float DeltaTime);
	void EnsureSyncActor();
	AExoWorldEnvironment* ResolveEnvironment();
	void ApplyToEnvironment(bool bForce);
	void SyncSlot();

	bool bAuthority = false;
	bool bWorldBeganPlay = false;
	bool bSlotLoaded = false;
	bool bSlotSeen = false;
	FString TrackedSlot;
	FString LoadedSlot;

	float Hours = ExoTime::DefaultStartHour;
	float DayLengthMinutes = ExoTime::DefaultDayLengthMinutes;
	bool bCycleEnabled = true;
	float TimeScale = 1.0f;

	// client-side smoothing of the replicated clock
	float ClientErrorHours = 0.0f;
	bool bHasServerState = false;

	// cvar polling (last seen values)
	int32 LastCVarEnabled = -1;
	float LastCVarDayLength = -1.0f;
	float LastCVarScale = -1.0f;

	// environment application cache
	TWeakObjectPtr<AExoWorldEnvironment> CachedEnv;
	float LastAppliedHours = -1.0e9f;

	// replication + persistence timers (real time, seconds)
	double NextServerRepRealTime = 0.0;
	double NextDirtySaveRealTime = 0.0;
	double NextPeriodicSaveRealTime = 0.0;
	bool bDirty = false;
	bool bLoggedFirstClientIgnore = false;

	UPROPERTY(Transient)
	TObjectPtr<AExoWorldTimeSync> SyncActor;
};
