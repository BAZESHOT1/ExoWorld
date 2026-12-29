// ExoWorld Stage 2 — global wind model, MPC_ExoWind bridge and ExoWind debug console command.
//
// The wind is a deterministic, stateless function of (Seed, ElapsedSeconds): no FMath::Rand, no random
// streams, no accumulated integrators. Two worlds with the same seed and the same elapsed time produce
// bit-identical wind, and a frame hitch cannot make the wind drift. All vegetation materials read the
// resulting values from MPC_ExoWind (see WIND_ANIMATION.md for the full contract and material formulas).

#include "Vegetation/ExoWindSubsystem.h"

#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Vegetation/ExoVegetationTypes.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/WindDirectionalSourceComponent.h"
#include "Engine/Engine.h"
#include "Engine/WindDirectionalSource.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Stats/Stats.h"

namespace
{
	/** Stage 5.6 graphics setting "Анимации" (Settings → Graphics): 0 freezes all wind-driven motion (grass/tree sway,
	 *  foliage WindPower, SpeedTree wind source, player push). Set by UExoUISubsystem::ApplyGraphicsSettings. */
	TAutoConsoleVariable<int32> CVarExoWindEnable(
		TEXT("Exo.Wind.Enable"),
		1,
		TEXT("ExoWorld graphics setting: 1 = wind animation on (default), 0 = wind frozen (no grass/tree sway, no player push)."),
		ECVF_Default);

	// ============================================================================ Model constants
	/** Effective = clamp(Strength + Gust * GustBoost, 0, StrengthCap). */
	constexpr double WindGustBoost = 0.55;
	constexpr double WindStrengthCap = 1.5;
	/** Debug speed scale: SpeedMetersPerSecond = EffectiveStrength * 14. */
	constexpr double WindMetersPerSecondPerStrength = 14.0;
	/** Steady breeze range: Strength always stays inside [0.22, 0.55]. */
	constexpr double WindStrengthMin = 0.22;
	constexpr double WindStrengthMax = 0.55;
	/** tanh shaping of the layered swell; keeps Strength away from hard clipping at the range ends. */
	constexpr double WindSwellShaping = 1.5;

	/**
	 * Gust pulses. Pulse k starts at StartOffset + k * MeanSpacing + jitter_k with jitter_k in [-Jitter, +Jitter],
	 * so consecutive pulses are always 4..9 s apart (6.5 +/- 2 * 1.25).
	 */
	constexpr double WindGustMeanSpacingSec = 6.5;
	constexpr double WindGustSpacingJitterSec = 1.25;
	constexpr double WindGustStartOffsetSec = 1.7;
	/** Newest pulses evaluated per sample. Pulse k-4 is >= 23.5 s old, its tail is < 1e-3 of its peak. */
	constexpr int32 WindGustLookback = 4;
	constexpr double WindGustTailCutoffSec = 16.0;

	constexpr double WindTwoPi = 6.283185307179586476925286766559;
	constexpr double WindGoldenRatio = 1.6180339887498948482;

	/** Material Parameter Collection constants pushed every tick (see WIND_ANIMATION.md). */
	constexpr float WindPlayerPushRadiusCm = 190.0f;
	constexpr float WindPlayerPushStrength = 0.85f;
	/** PlayerPos.Z sent while no local player has ever been observed, so nothing gets pushed near the world origin. */
	constexpr float WindNoPlayerPositionZ = -1000000.0f;

	/** Throttles for the MPC asset lookup and the parameter sanity check while missing/broken. */
	constexpr double WindCollectionRetrySeconds = 2.0;
	constexpr double WindParameterRecheckSeconds = 5.0;

	// ============================================================================ Deterministic hashing
	FORCEINLINE uint64 WindMix64(uint64 X)
	{
		X ^= X >> 33;
		X *= 0xff51afd7ed558ccdULL;
		X ^= X >> 33;
		X *= 0xc4ceb9fe1a85ec53ULL;
		X ^= X >> 33;
		return X;
	}

	/**
	 * Uniform [0, 1) value derived only from (Seed, Channel, Index). Channels are independent model knobs
	 * (base bearing, periods, phases, pulse properties), Index selects a gust pulse. 53-bit mantissa.
	 */
	FORCEINLINE double WindHash01(uint32 InSeed, uint32 Channel, uint32 Index = 0)
	{
		uint64 H = 0xA0761D6478BD642FULL;
		H ^= static_cast<uint64>(InSeed) * 0xBF58476D1CE4E5B9ULL;
		H = WindMix64(H ^ (static_cast<uint64>(Channel) * 0xD1B54A32D192ED03ULL));
		H = WindMix64(H ^ (static_cast<uint64>(Index) * 0x9E3779B97F4A7C15ULL));
		return static_cast<double>(H >> 11) * (1.0 / 9007199254740992.0);
	}

	FORCEINLINE double WindLerp(double A, double B, double Alpha)
	{
		return A + (B - A) * Alpha;
	}

	FORCEINLINE double WindClamp01(double X)
	{
		return X < 0.0 ? 0.0 : (X > 1.0 ? 1.0 : X);
	}

	/** sin(2*pi*T/PeriodSec + Phase). T is double so multi-hour sessions keep exact phases. */
	FORCEINLINE double WindSine(double T, double PeriodSec, double Phase)
	{
		return FMath::Sin(WindTwoPi * (T / PeriodSec) + Phase);
	}

	/** Wraps any angle in degrees into [0, 360). */
	FORCEINLINE double WindNormalizeDegrees360(double Degrees)
	{
		double Wrapped = FMath::Fmod(Degrees, 360.0);
		if (Wrapped < 0.0)
		{
			Wrapped += 360.0;
		}
		if (Wrapped >= 360.0)
		{
			Wrapped = 0.0;
		}
		return Wrapped;
	}

	// ============================================================================ Natural wind model
	/**
	 * Evaluates the natural (no override) wind at time T seconds after InitializeForWorld.
	 *
	 * Direction (degrees, 0 = +X, 90 = +Y, the direction the wind blows TOWARDS):
	 *   BaseBearing + WanderDeg * [0.78 sin(theta) + 0.22 sin(phi*theta + p2)] + MeanderDeg * [0.62 sin + 0.38 sin]
	 *   theta = 2*pi*T/WanderPeriod + p1, WanderPeriod in 25..60 s, WanderDeg in 35..60, MeanderDeg in 4.5..9.5.
	 *
	 * Steady strength 0.22..0.55:
	 *   Swell = 0.55 sinA + 0.30 sinB + 0.15 sinC (periods 47..83 s / 17..29 s / 6.7..11.3 s)
	 *   Strength = lerp(0.22, 0.55, 0.5 + 0.5 * tanh(1.5 * Swell))
	 *
	 * Gust envelope 0..1:
	 *   Breath = 0.16 * (1 + 0.62 sin + 0.38 sin)                        (0..0.32 layered-sine ambience)
	 *   + sum over recent pulses k of Amplitude_k * Envelope(T - Start_k)
	 *     Start_k    = 1.7 + k * 6.5 + jitter_k * 1.25 s                  (pulses 4..9 s apart)
	 *     Amplitude_k= 0.42 + 0.58 * u^1.5                                (0.42..1.0, biased to moderate gusts)
	 *     Rise_k     = 0.35..0.80 s,  Rise(u) = 1 - (1 - u)^2             (sharp-ish rise, zero slope at the peak)
	 *     Decay_k    = 1.10..2.60 s,  Decay(a) = exp(-(a - Rise_k)/Decay_k) (exponential decay)
	 *   Gust = clamp(Breath + pulses, 0, 1)
	 */
	void EvaluateNaturalWind(uint32 InSeed, double T, double& OutDirectionDegrees, double& OutStrength, double& OutGust)
	{
		// ------------------------------------------------------------------ Direction
		const double BaseBearingDeg = WindHash01(InSeed, 1) * 360.0;
		const double WanderDeg = WindLerp(35.0, 60.0, WindHash01(InSeed, 2));
		const double WanderPeriodSec = WindLerp(25.0, 60.0, WindHash01(InSeed, 3));
		const double WanderPhase = WindHash01(InSeed, 4) * WindTwoPi;
		const double WanderPhase2 = WindHash01(InSeed, 5) * WindTwoPi;
		const double MeanderDeg = WindLerp(4.5, 9.5, WindHash01(InSeed, 6));
		const double MeanderPeriodASec = WindLerp(3.1, 5.3, WindHash01(InSeed, 7));
		const double MeanderPeriodBSec = WindLerp(1.2, 2.1, WindHash01(InSeed, 8));
		const double MeanderPhaseA = WindHash01(InSeed, 9) * WindTwoPi;
		const double MeanderPhaseB = WindHash01(InSeed, 10) * WindTwoPi;

		const double Theta = WindTwoPi * (T / WanderPeriodSec) + WanderPhase;
		const double SlowWander = 0.78 * FMath::Sin(Theta) + 0.22 * FMath::Sin(WindGoldenRatio * Theta + WanderPhase2);
		const double FastMeander = 0.62 * WindSine(T, MeanderPeriodASec, MeanderPhaseA) + 0.38 * WindSine(T, MeanderPeriodBSec, MeanderPhaseB);
		OutDirectionDegrees = BaseBearingDeg + WanderDeg * SlowWander + MeanderDeg * FastMeander;

		// ------------------------------------------------------------------ Steady strength (0.22 .. 0.55)
		const double SwellPeriodASec = WindLerp(47.0, 83.0, WindHash01(InSeed, 11));
		const double SwellPeriodBSec = WindLerp(17.0, 29.0, WindHash01(InSeed, 12));
		const double SwellPeriodCSec = WindLerp(6.7, 11.3, WindHash01(InSeed, 13));
		const double SwellPhaseA = WindHash01(InSeed, 14) * WindTwoPi;
		const double SwellPhaseB = WindHash01(InSeed, 15) * WindTwoPi;
		const double SwellPhaseC = WindHash01(InSeed, 16) * WindTwoPi;

		const double Swell = 0.55 * WindSine(T, SwellPeriodASec, SwellPhaseA)
			+ 0.30 * WindSine(T, SwellPeriodBSec, SwellPhaseB)
			+ 0.15 * WindSine(T, SwellPeriodCSec, SwellPhaseC);
		const double Strength01 = 0.5 + 0.5 * FMath::Tanh(WindSwellShaping * Swell);
		OutStrength = WindLerp(WindStrengthMin, WindStrengthMax, Strength01);

		// ------------------------------------------------------------------ Gust envelope (0 .. 1)
		const double BreathPeriodASec = WindLerp(5.0, 9.0, WindHash01(InSeed, 17));
		const double BreathPeriodBSec = WindLerp(2.7, 4.2, WindHash01(InSeed, 18));
		const double BreathPhaseA = WindHash01(InSeed, 19) * WindTwoPi;
		const double BreathPhaseB = WindHash01(InSeed, 20) * WindTwoPi;

		// Layered-sine "breathing" ambience in [0, 0.32]: the gust value never sits at a dead zero between pulses.
		double Gust = 0.16 * (1.0 + 0.62 * WindSine(T, BreathPeriodASec, BreathPhaseA) + 0.38 * WindSine(T, BreathPeriodBSec, BreathPhaseB));

		// Hash-driven gust pulses. Only the newest few pulses can still contribute; all properties come from
		// (Seed, pulse index), so the pulse train is a pure function of time and needs no stored state.
		const int64 NewestPulseIndex = FMath::FloorToInt64((T - WindGustStartOffsetSec + WindGustSpacingJitterSec) / WindGustMeanSpacingSec);
		for (int32 Back = 0; Back <= WindGustLookback; ++Back)
		{
			const int64 PulseIndex = NewestPulseIndex - Back;
			if (PulseIndex < 0)
			{
				break;
			}
			const uint32 Pulse = static_cast<uint32>(static_cast<uint64>(PulseIndex) & 0xFFFFFFFFULL);

			const double PulseStartSec = WindGustStartOffsetSec
				+ static_cast<double>(PulseIndex) * WindGustMeanSpacingSec
				+ (WindHash01(InSeed, 30, Pulse) * 2.0 - 1.0) * WindGustSpacingJitterSec;
			const double AgeSec = T - PulseStartSec;
			if (AgeSec < 0.0 || AgeSec > WindGustTailCutoffSec)
			{
				continue;
			}

			const double Amplitude = 0.42 + 0.58 * FMath::Pow(WindHash01(InSeed, 31, Pulse), 1.5);
			const double RiseSec = WindLerp(0.35, 0.80, WindHash01(InSeed, 32, Pulse));
			const double DecaySec = WindLerp(1.10, 2.60, WindHash01(InSeed, 33, Pulse));

			double Envelope;
			if (AgeSec < RiseSec)
			{
				// Sharp-ish ease-out rise: fast onset, settles into the peak with zero slope.
				const double U = AgeSec / RiseSec;
				Envelope = 1.0 - (1.0 - U) * (1.0 - U);
			}
			else
			{
				// Exponential decay after the peak.
				Envelope = FMath::Exp(-(AgeSec - RiseSec) / DecaySec);
			}

			Gust += Amplitude * Envelope;
		}

		OutGust = WindClamp01(Gust);
	}

	// ============================================================================ ExoWind console command
	const TCHAR* const WindConsoleUsage =
		TEXT("ExoWind: usage: ExoWind | ExoWind <strength> | ExoWind <dirDeg> <strength> | ExoWind clear   (strength 0..1.5, negative clears, dirDeg 0=+X 90=+Y)");

	void ExoWindLogState(const UExoWindSubsystem& Wind)
	{
		const FExoWindState& S = Wind.GetWindState();
		UE_LOG(LogExoWorld, Log, TEXT("ExoWind [%s]: dir %.1f deg (x=%.3f y=%.3f)  strength %.3f  gust %.3f  effective %.3f  speed %.1f m/s  time %.2f s"),
			Wind.HasOverride() ? TEXT("override") : TEXT("auto"),
			S.DirectionDegrees, S.Direction.X, S.Direction.Y, S.Strength, S.Gust, S.EffectiveStrength, S.SpeedMetersPerSecond, S.TimeSeconds);
	}

	bool ExoWindParseNumber(const FString& Text, double& OutValue)
	{
		if (!Text.IsNumeric())
		{
			return false;
		}
		OutValue = FCString::Atod(*Text);
		return FMath::IsFinite(OutValue);
	}

	/**
	 * ExoWind                      print the current wind state
	 * ExoWind clear|auto|off       return to the natural deterministic wind
	 * ExoWind <strength>           freeze the current direction, override strength 0..1.5 (negative clears)
	 * ExoWind <dirDeg> <strength>  override direction (world degrees, 0=+X, 90=+Y) and strength 0..1.5
	 */
	void ExoWindCommand(const TArray<FString>& Args, UWorld* World)
	{
		UExoWindSubsystem* Wind = UExoWindSubsystem::Get(World);
		if (!Wind)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoWind: no wind subsystem in this world."));
			return;
		}

		if (Args.Num() == 0)
		{
			ExoWindLogState(*Wind);
			return;
		}

		if (Args.Num() == 1 && (Args[0].Equals(TEXT("clear"), ESearchCase::IgnoreCase)
			|| Args[0].Equals(TEXT("auto"), ESearchCase::IgnoreCase)
			|| Args[0].Equals(TEXT("off"), ESearchCase::IgnoreCase)
			|| Args[0].Equals(TEXT("reset"), ESearchCase::IgnoreCase)
			|| Args[0].Equals(TEXT("natural"), ESearchCase::IgnoreCase)
			|| Args[0].Equals(TEXT("stop"), ESearchCase::IgnoreCase)))
		{
			Wind->ClearWindOverride();
			UE_LOG(LogExoWorld, Log, TEXT("ExoWind: override cleared, natural wind resumed."));
			ExoWindLogState(*Wind);
			return;
		}

		// One argument: strength only, keeping the direction the wind currently blows towards.
		// Two or more arguments: <dirDeg> <strength>; extra arguments are ignored.
		double DirectionDegrees = static_cast<double>(Wind->GetWindState().DirectionDegrees);
		double Strength = 0.0;
		if (Args.Num() == 1)
		{
			if (!ExoWindParseNumber(Args[0], Strength))
			{
				UE_LOG(LogExoWorld, Warning, TEXT("%s"), WindConsoleUsage);
				return;
			}
		}
		else
		{
			if (!ExoWindParseNumber(Args[0], DirectionDegrees) || !ExoWindParseNumber(Args[1], Strength))
			{
				UE_LOG(LogExoWorld, Warning, TEXT("%s"), WindConsoleUsage);
				return;
			}
		}

		Wind->SetWindOverride(static_cast<float>(DirectionDegrees), static_cast<float>(Strength));
		if (Wind->HasOverride())
		{
			const FExoWindState& S = Wind->GetWindState();
			UE_LOG(LogExoWorld, Log, TEXT("ExoWind: override active (dir %.1f deg, strength %.2f, effective %.2f, %.1f m/s). 'ExoWind clear' returns to natural wind."),
				S.DirectionDegrees, S.Strength, S.EffectiveStrength, S.SpeedMetersPerSecond);
		}
		else
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoWind: override cleared (negative strength), natural wind resumed."));
		}
		ExoWindLogState(*Wind);
	}

	FAutoConsoleCommandWithWorldAndArgs GExoWindConsoleCommand(
		TEXT("ExoWind"),
		TEXT("ExoWorld wind debug: ExoWind | ExoWind <strength> | ExoWind <dirDeg> <strength> | ExoWind clear"),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoWindCommand));
}

// ============================================================================
// Lifecycle
// ============================================================================

void UExoWindSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	Seed = 12346;
	ElapsedSeconds = 0.0;
	bInitializedForWorld = false;
	bHasOverride = false;
	OverrideDirectionDegrees = 0.0f;
	OverrideStrength = 0.0f;
	State = FExoWindState();
	LastPlayerPosition = FVector::ZeroVector;
	bHasPlayerPosition = false;

	WindCollection = nullptr;
	FrostscapeWindCollection = nullptr;
	FrostscapeSeasonCollection = nullptr;
	bLoggedMissingCollection = false;
	bLoggedMissingParameters = false;
	bParametersVerified = false;
	NextCollectionLookupRealTime = 0.0;
	NextParameterCheckRealTime = 0.0;
	bLoggedFrostscapeCollection = false;
	bFrostscapeLoggedOnce = false;
	bFrostscapeSeasonZeroed = false;
	NextFrostscapeLookupRealTime = 0.0;

	// Stage 5.7 OPT-VEG MPC push dedup state.
	bHasLastMPCPush = false;
	LastPushedWindDir = FLinearColor::Black;
	LastPushedPlayerPos = FLinearColor::Black;
	LastPushedWindStrength = -1.0f;
	LastPushedGust = -1.0f;
	LastPushedWindTime = -1.0f;
	NextFrostscapePushRealTime = 0.0;
	bHasLastFrostscapePush = false;
	LastFrostscapeDir = -1.0f;
	LastFrostscapeSpeed = -1.0f;

	// Stage 4 Light Foliage wind bridge state.
	FoliageMIDs.Reset();
	WindSourceActor = nullptr;
	NextFoliageMIDUpdateRealTime = 0.0;
	NextWindSourceLookupRealTime = 0.0;
	LastWindSourceYawDegrees = -99999.0f;
	LastWindSourceSpeed = -1.0f;
	LastWindSourceStrength = -1.0f;
	LastWindSourceMinGust = -1.0f;
	LastWindSourceMaxGust = -1.0f;
	bLoggedWindSource = false;

	// Preload MPC_ExoWind quietly. Missing assets are tolerated: the model keeps running and Tick retries lazily.
	TryResolveWindCollection();
	TryResolveFrostscapeWindCollection();
}

void UExoWindSubsystem::Deinitialize()
{
	WindCollection = nullptr;
	FrostscapeWindCollection = nullptr;
	FrostscapeSeasonCollection = nullptr;
	FoliageMIDs.Reset();
	WindSourceActor = nullptr; // owned by the world; destroyed with it
	bInitializedForWorld = false;
	bHasOverride = false;
	Super::Deinitialize();
}

bool UExoWindSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoWindSubsystem::IsTickable() const
{
	// Only tick once a world (and its seed) has been assigned through InitializeForWorld.
	return bInitializedForWorld;
}

TStatId UExoWindSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoWindSubsystem, STATGROUP_Tickables);
}

UExoWindSubsystem* UExoWindSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject || !GEngine)
	{
		return nullptr;
	}
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
	return World ? World->GetSubsystem<UExoWindSubsystem>() : nullptr;
}

void UExoWindSubsystem::InitializeForWorld(uint32 InSeed)
{
	Seed = InSeed;
	ElapsedSeconds = 0.0;
	bHasOverride = false;
	OverrideDirectionDegrees = 0.0f;
	OverrideStrength = 0.0f;
	bInitializedForWorld = true;

	// Force an immediate MPC lookup (quiet), even if a previous attempt failed and armed the retry throttle.
	NextCollectionLookupRealTime = 0.0;
	NextFrostscapeLookupRealTime = 0.0;
	bFrostscapeSeasonZeroed = false;
	// Stage 5.7 OPT-VEG: a new world always pushes its initial wind state to the collections.
	bHasLastMPCPush = false;
	bHasLastFrostscapePush = false;
	NextFrostscapePushRealTime = 0.0;
	TryResolveWindCollection();
	TryResolveFrostscapeWindCollection();

	ComputeState(0.0f);
	PushToMaterialParameterCollection();

	UE_LOG(LogExoWorld, Log, TEXT("ExoWind: initialized for world seed %u (dir %.1f deg, strength %.3f, gust %.3f, effective %.3f)."),
		Seed, State.DirectionDegrees, State.Strength, State.Gust, State.EffectiveStrength);
}

// ============================================================================
// Overrides
// ============================================================================

void UExoWindSubsystem::SetWindOverride(float InDirectionDegrees, float InStrength)
{
	// Contract: a negative strength clears the override.
	if (!FMath::IsFinite(InStrength) || InStrength < 0.0f)
	{
		ClearWindOverride();
		return;
	}

	OverrideDirectionDegrees = static_cast<float>(WindNormalizeDegrees360(FMath::IsFinite(InDirectionDegrees) ? static_cast<double>(InDirectionDegrees) : 0.0));
	OverrideStrength = FMath::Clamp(InStrength, 0.0f, static_cast<float>(WindStrengthCap));
	bHasOverride = true;

	// Apply immediately so callers never observe a stale state between override and the next tick.
	ComputeState(0.0f);
	PushToMaterialParameterCollection();
}

void UExoWindSubsystem::ClearWindOverride()
{
	const bool bWasOverridden = bHasOverride;
	bHasOverride = false;
	OverrideDirectionDegrees = 0.0f;
	OverrideStrength = 0.0f;

	if (bWasOverridden || bInitializedForWorld)
	{
		// Snap back to the natural evolution at the current clock time.
		ComputeState(0.0f);
		PushToMaterialParameterCollection();
	}
}

// ============================================================================
// Tick / simulation
// ============================================================================

void UExoWindSubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Tick may run before the world manager calls InitializeForWorld (tests, or a world bootstrapped without
	// the manager): lazily start from the configured default seed so wind never stays frozen.
	if (!bInitializedForWorld)
	{
		uint32 DefaultSeed = 12346;
		if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
		{
			DefaultSeed = static_cast<uint32>(Settings->WorldSeed);
		}
		InitializeForWorld(DefaultSeed);
	}

	if (FMath::IsFinite(DeltaTime) && DeltaTime > 0.0f)
	{
		ElapsedSeconds += static_cast<double>(DeltaTime);
	}

	ComputeState(DeltaTime);
	PushToMaterialParameterCollection();
}

void UExoWindSubsystem::ComputeState(float DeltaSeconds)
{
	// DeltaSeconds is intentionally unused: the natural wind is a pure function of (Seed, ElapsedSeconds), so it is
	// frame-rate independent, exactly reproducible for a given seed/time and cannot drift.
	(void)DeltaSeconds;

	const double T = FMath::Max(ElapsedSeconds, 0.0);

	if (bHasOverride)
	{
		const double DirectionDegrees = WindNormalizeDegrees360(static_cast<double>(OverrideDirectionDegrees));
		const double Radians = FMath::DegreesToRadians(DirectionDegrees);
		State.Direction = FVector(FMath::Cos(Radians), FMath::Sin(Radians), 0.0);
		State.DirectionDegrees = static_cast<float>(DirectionDegrees);
		// While overridden the gust envelope is folded away: Strength carries the clamped 0..1 part of the override
		// and EffectiveStrength carries the full 0..1.5 override strength.
		State.Strength = static_cast<float>(FMath::Clamp(static_cast<double>(OverrideStrength), 0.0, 1.0));
		State.Gust = 0.0f;
		State.EffectiveStrength = static_cast<float>(FMath::Clamp(static_cast<double>(OverrideStrength), 0.0, WindStrengthCap));
	}
	else
	{
		double DirectionDegrees = 0.0;
		double Strength = 0.0;
		double Gust = 0.0;
		EvaluateNaturalWind(Seed, T, DirectionDegrees, Strength, Gust);

		DirectionDegrees = WindNormalizeDegrees360(DirectionDegrees);
		const double Radians = FMath::DegreesToRadians(DirectionDegrees);
		State.Direction = FVector(FMath::Cos(Radians), FMath::Sin(Radians), 0.0);
		State.DirectionDegrees = static_cast<float>(DirectionDegrees);
		State.Strength = static_cast<float>(FMath::Clamp(Strength, 0.0, 1.0));
		State.Gust = static_cast<float>(FMath::Clamp(Gust, 0.0, 1.0));
		State.EffectiveStrength = static_cast<float>(FMath::Clamp(Strength + Gust * WindGustBoost, 0.0, WindStrengthCap));
	}

	// Stage 5.6: "Animations" off / wind disabled -> zero strength everywhere (direction and time keep evolving so
	// re-enabling resumes smoothly without a pop).
	if (CVarExoWindEnable.GetValueOnGameThread() == 0)
	{
		State.Strength = 0.0f;
		State.Gust = 0.0f;
		State.EffectiveStrength = 0.0f;
	}

	State.TimeSeconds = static_cast<float>(ElapsedSeconds);
	State.SpeedMetersPerSecond = State.EffectiveStrength * static_cast<float>(WindMetersPerSecondPerStrength);
}

// ============================================================================
// Material Parameter Collection bridge
// ============================================================================

bool UExoWindSubsystem::TryResolveWindCollection()
{
	if (WindCollection)
	{
		return true;
	}

	const double RealNow = FPlatformTime::Seconds();
	if (RealNow < NextCollectionLookupRealTime)
	{
		return false;
	}

	// Quiet, null-outer load by package path: no warnings when the asset does not exist yet (Agent 6 pipeline may
	// still be generating Content/Vegetation).
	UMaterialParameterCollection* Loaded = LoadObject<UMaterialParameterCollection>(
		nullptr, ExoVegetationAssets::WindMpcPath, nullptr, LOAD_NoWarn | LOAD_Quiet);

	if (Loaded)
	{
		WindCollection = Loaded;
		bLoggedMissingParameters = false;
		bParametersVerified = false;
		NextParameterCheckRealTime = 0.0;
		NextCollectionLookupRealTime = 0.0;
		UE_LOG(LogExoWorld, Log, TEXT("ExoWind: material parameter collection loaded (%s)."), ExoVegetationAssets::WindMpcPath);
		return true;
	}

	NextCollectionLookupRealTime = RealNow + WindCollectionRetrySeconds;
	if (!bLoggedMissingCollection)
	{
		bLoggedMissingCollection = true;
		UE_LOG(LogExoWorld, Warning, TEXT("ExoWind: MPC '%s' not found. Wind keeps simulating, but material parameters are skipped (retrying every %.0f s). Create the collection from the asset pipeline; see WIND_ANIMATION.md."),
			ExoVegetationAssets::WindMpcPath, WindCollectionRetrySeconds);
	}
	return false;
}

void UExoWindSubsystem::RegisterFoliageMID(UMaterialInstanceDynamic* MID, float BaseWindPower, float BaseWindSpeed)
{
	if (MID == nullptr)
	{
		return;
	}
	for (FFoliageWindMID& Existing : FoliageMIDs)
	{
		if (Existing.MID.Get() == MID)
		{
			Existing.BasePower = FMath::Max(0.0f, BaseWindPower);
			Existing.BaseSpeed = FMath::Max(0.05f, BaseWindSpeed);
			return;
		}
	}
	FFoliageWindMID Entry;
	Entry.MID = MID;
	Entry.BasePower = FMath::Max(0.0f, BaseWindPower);
	Entry.BaseSpeed = FMath::Max(0.05f, BaseWindSpeed);
	FoliageMIDs.Add(Entry);
	// Apply immediately so a freshly created component never renders with a stale/default wind.
	NextFoliageMIDUpdateRealTime = 0.0;
	PushToLightFoliageWind();
}

// ============================================================================
// Stage 4 Light Foliage wind bridge (Agent LF)
// ============================================================================
// The Light Foliage pack master material (M_Master_Foliage) has two WPO wind branches:
//   * Grass=True (pack MI_Grass_* / MI_Bush_*) -> SimpleGrassWind engine function with the scalar
//     material parameters WindPower (amplitude) and WindSpeed (phase speed). Our derived MIs under
//     /Game/Vegetation/LF use this branch for every foliage piece (including shrub/branch/flower).
//   * Grass=False -> MaterialExpressionSpeedTree nodes, which read the engine's global SpeedTree wind
//     uniform buffer. That buffer is driven by the scene's directional wind sources
//     (FScene::GetDirectionalWindParameters -> AWindDirectionalSource). The pack meshes carry no
//     SpeedTreeWind data, so this branch evaluates to zero on them, but we still keep one hidden
//     directional wind source in sync with UExoWindSubsystem for completeness / future SpeedTree meshes.
// Wind sources in the scene also feed the pack's own far ring static variants when applicable.

void UExoWindSubsystem::EnsureWindDirectionalSource()
{
	if (WindSourceActor)
	{
		if (IsValid(WindSourceActor))
		{
			return;
		}
		WindSourceActor = nullptr;
	}
	UWorld* World = GetWorld();
	if (!World || !World->HasBegunPlay())
	{
		return;
	}
	const double RealNow = FPlatformTime::Seconds();
	if (RealNow < NextWindSourceLookupRealTime)
	{
		return;
	}
	NextWindSourceLookupRealTime = RealNow + 2.0;
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.ObjectFlags |= RF_Transient;
	AWindDirectionalSource* Actor = World->SpawnActor<AWindDirectionalSource>(AWindDirectionalSource::StaticClass(), FVector::ZeroVector, FRotator(0.0f, State.DirectionDegrees, 0.0f), Params);
	if (Actor)
	{
		Actor->SetActorHiddenInGame(true);
		WindSourceActor = Actor;
		LastWindSourceYawDegrees = State.DirectionDegrees;
		LastWindSourceSpeed = -1.0f;
		LastWindSourceStrength = -1.0f;
		LastWindSourceMinGust = -1.0f;
		LastWindSourceMaxGust = -1.0f;
		if (!bLoggedWindSource)
		{
			bLoggedWindSource = true;
			UE_LOG(LogExoWorld, Log, TEXT("ExoWind: Light Foliage SpeedTree wind source spawned (dir %.1f deg)."), State.DirectionDegrees);
		}
	}
}

void UExoWindSubsystem::PushToLightFoliageWind()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Stage 5.6: "Animations" off -> freeze every wind-driven material/source (0 amplitude).
	const bool bWindEnabled = CVarExoWindEnable.GetValueOnGameThread() != 0;

	// ---- 1) SpeedTree global wind via a directional wind source (cheap; only on change) ----
	EnsureWindDirectionalSource();
	if (WindSourceActor)
	{
		if (UWindDirectionalSourceComponent* Comp = WindSourceActor->GetComponent())
		{
			// EffectiveStrength is 0..1.5 (steady 0.22..0.55 + gust * 0.55). Keep the SpeedTree wind
			// calm: speed 0.36..0.85, source weight 0.55..0.95, gentle gust range.
			const float Norm = FMath::Clamp(State.EffectiveStrength / 1.5f, 0.0f, 1.0f);
			const float Strength = bWindEnabled ? (0.55f + 0.40f * Norm) : 0.0f;
			const float Speed = bWindEnabled ? (0.36f + 0.50f * Norm) : 0.0f;
			const float MinGust = bWindEnabled ? 0.25f : 0.0f;
			const float MaxGust = bWindEnabled ? (0.45f + 0.30f * State.Gust) : 0.0f;
			if (!FMath::IsNearlyEqual(LastWindSourceYawDegrees, State.DirectionDegrees, 0.02f))
			{
				LastWindSourceYawDegrees = State.DirectionDegrees;
				WindSourceActor->SetActorRotation(FRotator(0.0f, State.DirectionDegrees, 0.0f));
			}
			if (!FMath::IsNearlyEqual(LastWindSourceStrength, Strength, 0.002f))
			{
				LastWindSourceStrength = Strength;
				Comp->SetStrength(Strength);
			}
			if (!FMath::IsNearlyEqual(LastWindSourceSpeed, Speed, 0.002f))
			{
				LastWindSourceSpeed = Speed;
				Comp->SetSpeed(Speed);
			}
			if (!FMath::IsNearlyEqual(LastWindSourceMinGust, MinGust, 0.002f))
			{
				LastWindSourceMinGust = MinGust;
				Comp->SetMinimumGustAmount(MinGust);
			}
			if (!FMath::IsNearlyEqual(LastWindSourceMaxGust, MaxGust, 0.002f))
			{
				LastWindSourceMaxGust = MaxGust;
				Comp->SetMaximumGustAmount(MaxGust);
			}
		}
	}

	// ---- 2) Grass/bush MIDs: modulate WindPower / WindSpeed at ~20 Hz ----
	const double RealNow = FPlatformTime::Seconds();
	if (RealNow < NextFoliageMIDUpdateRealTime)
	{
		return;
	}
	NextFoliageMIDUpdateRealTime = RealNow + 0.05;
	for (int32 Index = FoliageMIDs.Num() - 1; Index >= 0; --Index)
	{
		if (!FoliageMIDs[Index].MID.IsValid())
		{
			FoliageMIDs.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}
	if (FoliageMIDs.Num() == 0)
	{
		return;
	}
	// Natural wind EffectiveStrength sits around 0.35..0.95; override values 0..1.5.
	const float Norm = FMath::Clamp(State.EffectiveStrength / 1.5f, 0.0f, 1.0f);
	// Calm: 0.45x base at zero wind, ~0.65x in a steady breeze, up to 1.20x in strong gusts. Disabled: 0 amplitude.
	const float PowerScale = bWindEnabled ? (0.45f + 1.10f * Norm) : 0.0f;
	const float SpeedScale = bWindEnabled ? (0.80f + 0.35f * Norm) : 0.01f;
	for (FFoliageWindMID& Entry : FoliageMIDs)
	{
		if (UMaterialInstanceDynamic* MID = Entry.MID.Get())
		{
			MID->SetScalarParameterValue(FName(TEXT("WindPower")), Entry.BasePower * PowerScale);
			MID->SetScalarParameterValue(FName(TEXT("WindSpeed")), Entry.BaseSpeed * SpeedScale);
		}
	}
}

void UExoWindSubsystem::PushToMaterialParameterCollection()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Stage 4: Light Foliage pack wind (independent of MPC_ExoWind; driven even if the MPC is missing).
	PushToLightFoliageWind();

	if (!WindCollection && !TryResolveWindCollection())
	{
		return;
	}

	// Local player position for the grass/shrub push: pawn first (one push per frame around the capsule), then the
	// camera POV, then the last rendered view location. If nothing is available the previous position is kept.
	FVector PlayerPosition = FVector::ZeroVector;
	bool bResolvedPlayer = false;
	if (APlayerController* PC = World->GetFirstPlayerController())
	{
		if (APawn* Pawn = PC->GetPawn())
		{
			PlayerPosition = Pawn->GetActorLocation();
			bResolvedPlayer = true;
		}
		else if (PC->PlayerCameraManager)
		{
			PlayerPosition = PC->PlayerCameraManager->GetCameraLocation();
			bResolvedPlayer = true;
		}
	}
	if (!bResolvedPlayer && World->ViewLocationsRenderedLastFrame.Num() > 0)
	{
		PlayerPosition = World->ViewLocationsRenderedLastFrame[0];
		bResolvedPlayer = true;
	}
	if (bResolvedPlayer)
	{
		LastPlayerPosition = PlayerPosition;
		bHasPlayerPosition = true;
	}

	UMaterialParameterCollectionInstance* Instance = World->GetParameterCollectionInstance(WindCollection);
	if (!Instance)
	{
		return;
	}

	// Parameter sanity is verified on the first push and re-checked (and warned about) at most every 5 s while the
	// collection is missing names or has a scalar/vector type mismatch. The string work only happens when broken.
	const double RealNow = FPlatformTime::Seconds();
	const bool bCheckParameters = !bParametersVerified && RealNow >= NextParameterCheckRealTime;
	FString FailedParameters;

	auto SetVectorParameter = [Instance, bCheckParameters, &FailedParameters](const TCHAR* Name, const FLinearColor& Value) -> bool
	{
		if (Instance->SetVectorParameterValue(FName(Name), Value))
		{
			return true;
		}
		if (bCheckParameters)
		{
			if (!FailedParameters.IsEmpty())
			{
				FailedParameters += TEXT(", ");
			}
			FailedParameters += Name;
		}
		return false;
	};
	auto SetScalarParameter = [Instance, bCheckParameters, &FailedParameters](const TCHAR* Name, float Value) -> bool
	{
		if (Instance->SetScalarParameterValue(FName(Name), Value))
		{
			return true;
		}
		if (bCheckParameters)
		{
			if (!FailedParameters.IsEmpty())
			{
				FailedParameters += TEXT(", ");
			}
			FailedParameters += Name;
		}
		return false;
	};

	// Before any local player has been observed, park the push position far below the world so the 3D distance test in
	// the materials fails everywhere (no phantom push around the world origin).
	const FVector& Direction = State.Direction;
	const float EffectiveStrength = State.EffectiveStrength;
	const FVector PushPosition = bHasPlayerPosition ? LastPlayerPosition : FVector(0.0, 0.0, static_cast<double>(WindNoPlayerPositionZ));

	// Stage 5.7 OPT-VEG: MPC push dedup. While wind is frozen ("Animations" off) the material WindTime clock is held
	// at the last pushed value, and the 7 writes below are skipped entirely whenever nothing the materials read has
	// changed (frozen forest + still player = zero MPC updates per frame). Live wind changes every frame (gust /
	// strength / time) and therefore keeps pushing exactly as before.
	const bool bWindEnabled = CVarExoWindEnable.GetValueOnGameThread() != 0;
	const float PushTime = bWindEnabled ? static_cast<float>(ElapsedSeconds) : (bHasLastMPCPush ? LastPushedWindTime : 0.0f);
	// Names and meanings are the Stage 2 contract in ExoVegetationAssets (ExoVegetationTypes.h) / WIND_ANIMATION.md.
	// WindDir = unit direction * effective strength (XY, Z = 0) so materials can bend harder in gusts with WindDir * WindStrength.
	const FLinearColor WindDirValue(static_cast<float>(Direction.X) * EffectiveStrength, static_cast<float>(Direction.Y) * EffectiveStrength, 0.0f, 1.0f);
	const FLinearColor PlayerPosValue(static_cast<float>(PushPosition.X), static_cast<float>(PushPosition.Y), static_cast<float>(PushPosition.Z), 1.0f);
	if (bHasLastMPCPush
		&& WindDirValue.Equals(LastPushedWindDir, 1e-4f)
		&& FMath::IsNearlyEqual(EffectiveStrength, LastPushedWindStrength, 1e-4f)
		&& FMath::IsNearlyEqual(State.Gust, LastPushedGust, 1e-4f)
		&& FMath::IsNearlyEqual(PushTime, LastPushedWindTime, 1e-3f)
		&& PlayerPosValue.Equals(LastPushedPlayerPos, 1e-4f))
	{
		// Optional Frostscape Pivot Painter 2.0 bridge: own throttle / change check inside.
		PushToFrostscapeWindCollection();
		return;
	}

	bool bAllParametersOk = true;
	bAllParametersOk &= SetVectorParameter(ExoVegetationAssets::ParamWindDir, WindDirValue);
	bAllParametersOk &= SetScalarParameter(ExoVegetationAssets::ParamWindStrength, EffectiveStrength);
	bAllParametersOk &= SetScalarParameter(ExoVegetationAssets::ParamGust, State.Gust);
	bAllParametersOk &= SetScalarParameter(ExoVegetationAssets::ParamWindTime, PushTime);
	bAllParametersOk &= SetVectorParameter(ExoVegetationAssets::ParamPlayerPos, PlayerPosValue);
	bAllParametersOk &= SetScalarParameter(ExoVegetationAssets::ParamPlayerPushRadius, WindPlayerPushRadiusCm);
	bAllParametersOk &= SetScalarParameter(ExoVegetationAssets::ParamPlayerPushStrength, WindPlayerPushStrength);

	// Optional Frostscape Pivot Painter 2.0 bridge: same wind state, separate collection. Never touches the
	// ExoWind parameter verification above; a missing pack is silently ignored.
	PushToFrostscapeWindCollection();

	if (bAllParametersOk)
	{
		bParametersVerified = true;
		// Remember what was written so an unchanged (frozen) wind state skips the next pushes.
		bHasLastMPCPush = true;
		LastPushedWindDir = WindDirValue;
		LastPushedPlayerPos = PlayerPosValue;
		LastPushedWindStrength = EffectiveStrength;
		LastPushedGust = State.Gust;
		LastPushedWindTime = PushTime;
	}
	else if (bCheckParameters)
	{
		NextParameterCheckRealTime = RealNow + WindParameterRecheckSeconds;
		if (!bLoggedMissingParameters)
		{
			bLoggedMissingParameters = true;
			UE_LOG(LogExoWorld, Warning, TEXT("ExoWind: MPC '%s' is missing or mistypes parameters: %s. Expected vectors: WindDir, PlayerPos; scalars: WindStrength, Gust, WindTime, PlayerPushRadius, PlayerPushStrength. Wind values do not reach materials until MPC_ExoWind matches WIND_ANIMATION.md."),
				ExoVegetationAssets::WindMpcPath, *FailedParameters);
		}
	}
}

// ============================================================================
// Frostscape Pivot Painter 2.0 bridge (optional paid pack in Content/Frostscape)
// ============================================================================

bool UExoWindSubsystem::TryResolveFrostscapeWindCollection()
{
	if (FrostscapeWindCollection)
	{
		return true;
	}

	const double RealNow = FPlatformTime::Seconds();
	if (RealNow < NextFrostscapeLookupRealTime)
	{
		return false;
	}

	// Quiet load: the pack is optional, the game must run unchanged without it.
	UMaterialParameterCollection* Loaded = LoadObject<UMaterialParameterCollection>(
		nullptr, TEXT("/Game/Frostscape/WorldSettings/MPC_GlobalWind.MPC_GlobalWind"), nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (Loaded)
	{
		FrostscapeWindCollection = Loaded;
		UMaterialParameterCollection* Season = LoadObject<UMaterialParameterCollection>(
			nullptr, TEXT("/Game/Frostscape/WorldSettings/MPC_Season.MPC_Season"), nullptr, LOAD_NoWarn | LOAD_Quiet);
		FrostscapeSeasonCollection = Season;
		if (!bLoggedFrostscapeCollection)
		{
			bLoggedFrostscapeCollection = true;
			UE_LOG(LogExoWorld, Log, TEXT("ExoWind: Frostscape pack detected; MPC_GlobalWind bridged for Pivot Painter 2.0 foliage wind (MPC_Season %s)."),
				Season ? TEXT("found, WinterAmount=0") : TEXT("not found"));
		}
		return true;
	}

	NextFrostscapeLookupRealTime = RealNow + 5.0;
	return false;
}

void UExoWindSubsystem::PushToFrostscapeWindCollection()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (!FrostscapeWindCollection && !TryResolveFrostscapeWindCollection())
	{
		return;
	}

	// Keep the Frostscape snow system off in ExoWorld (the pack ships a snow layer on every foliage mesh).
	if (!bFrostscapeSeasonZeroed && FrostscapeSeasonCollection)
	{
		if (UMaterialParameterCollectionInstance* SeasonInstance = World->GetParameterCollectionInstance(FrostscapeSeasonCollection))
		{
			SeasonInstance->SetScalarParameterValue(FName(TEXT("WinterAmount")), 0.0f);
			bFrostscapeSeasonZeroed = true;
		}
	}

	UMaterialParameterCollectionInstance* Instance = World->GetParameterCollectionInstance(FrostscapeWindCollection);
	if (!Instance)
	{
		return;
	}

	// Frostscape defaults: Wind Direction 0 deg, Wind Noise 5.0, Wind Strength 5.0, Wind Speed 0.3, Wind Tiling 0.5.
	// Diagnosis (Stage 2.5 round 4, read-only graph dump of MF_PivotPaint2_Wind / MF_WindLevel / MF_WindGust):
	// the pack's Pivot Painter 2.0 wind rotates every hierarchy level of the mesh (hemlock trunk + boughs, grass,
	// ferns, bushes): Wind Strength is multiplied by per-level factors 0.05..0.1 (x 'Local Wind Strength' and the
	// PP2 stiffness/noise chain), so at the old/calm values (2.3) a 20 m hemlock still tipped by metres with a fast
	// PP2 noise-driven oscillation; Wind Speed / Wind Tiling / Wind Direction feed the rotating gust angle
	// (MF_WindGust), Wind Noise / Stiffness the turbulence. Tuning the collection was not able to make the
	// hierarchy sway naturally, and Frostscape content is read-only. Therefore:
	//   * AExoVegetationWorldActor disables WPO evaluation on every Frostscape-native HISM component
	//     (SetEvaluateWorldPositionOffset(false)) -> hemlocks/ferns/bushes render static;
	//   * here we also pin the collection to zero amplitude (Wind Strength 0, tiny Wind Speed) so any other
	//     Frostscape-native mesh/material that might still read MPC_GlobalWind is frozen as well (calm beats
	//     twitching; our own materials M_ExoTree*/M_ExoGrass provide the animated vegetation via MPC_ExoWind).
	// The bridge stays in place (same params as the pack expects) and remains deterministic/continuous.
	//
	// Stage 5.7 OPT-VEG: with the pack wind pinned frozen (Strength 0, fixed Noise/Tiling, Speed 0.02..0.05) this
	// optional bridge only needs a slow refresh and only when one of the two varying values actually changed: at
	// most one push every 0.5 s instead of 5 MPC writes every rendered frame.
	const float Strength = 0.0f;
	const float Speed = 0.02f + 0.02f * State.EffectiveStrength;
	const float Noise = 4.0f;
	const float Tiling = 0.85f;
	const double RealNow = FPlatformTime::Seconds();
	if (RealNow < NextFrostscapePushRealTime)
	{
		return;
	}
	NextFrostscapePushRealTime = RealNow + 0.5;
	if (bHasLastFrostscapePush
		&& FMath::IsNearlyEqual(State.DirectionDegrees, LastFrostscapeDir, 0.05f)
		&& FMath::IsNearlyEqual(Speed, LastFrostscapeSpeed, 0.001f))
	{
		return;
	}

	bool bAllOk = true;
	bAllOk &= Instance->SetScalarParameterValue(FName(TEXT("Wind Direction")), State.DirectionDegrees);
	bAllOk &= Instance->SetScalarParameterValue(FName(TEXT("Wind Strength")), Strength);
	bAllOk &= Instance->SetScalarParameterValue(FName(TEXT("Wind Speed")), Speed);
	bAllOk &= Instance->SetScalarParameterValue(FName(TEXT("Wind Noise")), Noise);
	bAllOk &= Instance->SetScalarParameterValue(FName(TEXT("Wind Tiling")), Tiling);

	if (bAllOk)
	{
		bHasLastFrostscapePush = true;
		LastFrostscapeDir = State.DirectionDegrees;
		LastFrostscapeSpeed = Speed;
	}
	if (bAllOk && !bFrostscapeLoggedOnce)
	{
		bFrostscapeLoggedOnce = true;
		UE_LOG(LogExoWorld, Log, TEXT("ExoWind: Frostscape MPC_GlobalWind active (dir %.1f deg, strength %.2f, speed %.3f, noise %.1f, tiling %.2f)."),
			State.DirectionDegrees, Strength, Speed, Noise, Tiling);
	}
}
