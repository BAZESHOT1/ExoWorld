#include "Rendering/ExoTimeSubsystem.h"

#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Net/UnrealNetwork.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "TimerManager.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

// ============================================================================
// Console variables
// ============================================================================
static TAutoConsoleVariable<int32> CVarExoTimeEnabled(
	TEXT("Exo.Time.Enabled"),
	1,
	TEXT("ExoWorld time cycle: 1 = day/night advances automatically (default), 0 = frozen clock."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoTimeDayLengthMinutes(
	TEXT("Exo.Time.DayLengthMinutes"),
	ExoTime::DefaultDayLengthMinutes,
	TEXT("Real minutes for one full 24 h day/night cycle on the authority (default 20)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoTimeScale(
	TEXT("Exo.Time.Scale"),
	1.0f,
	TEXT("Multiplier on the time cycle speed (default 1; e.g. 10 = 10x faster, 0.1 = 10x slower)."),
	ECVF_Default);

// ============================================================================
// ExoTime namespace - celestial math
// ============================================================================
namespace ExoTime
{
	namespace
	{
		// Equinox sun on a "latitude 28.5 deg" planet: noon elevation = 90 - 28.5 = 61.5 deg, sunrise/sunset at 06:00/18:00.
		const float GSinLat = 0.47715876f;  // sin(28.5 deg)
		const float GCosLat = 0.87881711f;  // cos(28.5 deg)
	}

	float WrapHours(float InHours)
	{
		if (!FMath::IsFinite(InHours))
		{
			return 0.0f;
		}
		float Wrapped = FMath::Fmod(InHours, 24.0f);
		if (Wrapped < 0.0f)
		{
			Wrapped += 24.0f;
		}
		if (Wrapped >= 24.0f)
		{
			Wrapped = 0.0f;
		}
		return Wrapped;
	}

	float GetHourAngleRadians(float InHours)
	{
		// Day (06:00..18:30, 12.5 h): -90 deg at sunrise -> 0 at ~12:15 transit -> +90 deg at sunset (14.4 deg/h).
		// Night (18:30..06:00, 11.5 h): +90 deg -> 270 deg (15.65 deg/h). Continuous at 06:00 and 18:30.
		const float H = WrapHours(InHours);
		float HaDeg;
		if (H >= SunriseHour && H <= SunsetHour)
		{
			HaDeg = -90.0f + (H - SunriseHour) / (SunsetHour - SunriseHour) * 180.0f;
		}
		else if (H > SunsetHour)
		{
			HaDeg = 90.0f + (H - SunsetHour) / (24.0f - SunsetHour + SunriseHour) * 180.0f;
		}
		else
		{
			HaDeg = 90.0f + (H + 24.0f - SunsetHour) / (24.0f - SunsetHour + SunriseHour) * 180.0f;
		}
		return FMath::DegreesToRadians(HaDeg);
	}

	FString FormatWorldTime(float InHours, float InDayLengthMinutes, bool bInCycleEnabled)
	{
		return FString::Printf(TEXT("hour=%.6f;dayLength=%.4f;enabled=%d\n"), WrapHours(InHours), FMath::Clamp(InDayLengthMinutes, 0.05f, 1440.0f), bInCycleEnabled ? 1 : 0);
	}

	bool ParseWorldTime(const FString& Text, float& OutHours, float& OutDayLengthMinutes, bool& bOutCycleEnabled)
	{
		float FileHour = 0.0f;
		float FileDayLength = DefaultDayLengthMinutes;
		int32 FileEnabled = 1;
		const bool bHasHour = FParse::Value(*Text, TEXT("hour="), FileHour) && FMath::IsFinite(FileHour);
		const bool bHasDayLength = FParse::Value(*Text, TEXT("dayLength="), FileDayLength) && FMath::IsFinite(FileDayLength);
		FParse::Value(*Text, TEXT("enabled="), FileEnabled);
		if (!bHasHour)
		{
			return false;
		}
		OutHours = WrapHours(FileHour);
		OutDayLengthMinutes = bHasDayLength ? FMath::Clamp(FileDayLength, 0.05f, 1440.0f) : DefaultDayLengthMinutes;
		bOutCycleEnabled = FileEnabled != 0;
		return true;
	}

	float ComputeMountainFogTimeStrength(float InHours)
	{
		const float H = WrapHours(InHours);
		auto Dist = [](float A, float B)
		{
			float D = FMath::Fmod(FMath::Abs(A - B), 24.0f);
			return D > 12.0f ? 24.0f - D : D;
		};
		const float Dawn = FMath::Exp(-FMath::Square(Dist(H, 6.75f) / 2.2f));
		const float Evening = FMath::Exp(-FMath::Square(Dist(H, 20.5f) / 2.3f));
		return FMath::Clamp(0.52f + 0.48f * FMath::Max(Dawn, Evening), 0.42f, 1.0f);
	}

	FVector GetSunDirection(float InHours)
	{
		const float H = GetHourAngleRadians(InHours);
		// Local frame: +X = east, -Y = south (noon side, matches the Stage 1 rig: noon yaw 90, pitch -62), +Z = up.
		const FVector Dir(-FMath::Sin(H), -GSinLat * FMath::Cos(H), GCosLat * FMath::Cos(H));
		return Dir.GetSafeNormal();
	}

	FVector GetMoonDirection(float InHours)
	{
		// Antipodal arc (full-moon-like: the moon rises as the sun sets) tilted ~7 deg so it is not a perfect anti-sun.
		const FVector Anti = -GetSunDirection(InHours);
		static const FVector Tilt(0.085f, -0.055f, 0.0f);
		return (Anti + Tilt).GetSafeNormal();
	}

	float GetSunElevationDegrees(float InHours)
	{
		return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(GetSunDirection(InHours).Z, -1.0f, 1.0f)));
	}

	float GetMoonElevationDegrees(float InHours)
	{
		return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(GetMoonDirection(InHours).Z, -1.0f, 1.0f)));
	}

	float ComputeDaylight01(float InHours)
	{
		const float El = GetSunElevationDegrees(InHours);
		return FMath::SmoothStep(0.0f, 10.0f, El);
	}

	float ComputeMoonStrength01(float InHours)
	{
		const float SunEl = GetSunElevationDegrees(InHours);
		const float MoonEl = GetMoonElevationDegrees(InHours);
		const float Night = 1.0f - FMath::SmoothStep(-2.0f, 6.0f, SunEl);
		const float Up = FMath::SmoothStep(-2.0f, 6.0f, MoonEl);
		return FMath::Clamp(Night * Up, 0.0f, 1.0f);
	}

	FVector GetCelestialPoleAxis()
	{
		// North celestial pole: elevation = latitude (28.5 deg) towards +Y (north is opposite the noon sun side).
		return FVector(0.0f, GCosLat, GSinLat).GetSafeNormal();
	}
}

// ============================================================================
// AExoWorldTimeSync
// ============================================================================
AExoWorldTimeSync::AExoWorldTimeSync()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	bNetLoadOnClient = false;
	bNetUseOwnerRelevancy = false;
	bOnlyRelevantToOwner = false;
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);
}

void AExoWorldTimeSync::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoWorldTimeSync, Hours);
	DOREPLIFETIME(AExoWorldTimeSync, DayLengthMinutes);
	DOREPLIFETIME(AExoWorldTimeSync, bCycleEnabled);
	DOREPLIFETIME(AExoWorldTimeSync, TimeScale);
}

void AExoWorldTimeSync::SetServerState(float InHours, float InDayLengthMinutes, bool bInCycleEnabled, float InTimeScale)
{
	const float NewHours = ExoTime::WrapHours(InHours);
	const bool bChanged = FMath::Abs(NewHours - Hours) > 0.0005f
		|| !FMath::IsNearlyEqual(InDayLengthMinutes, DayLengthMinutes, 0.001f)
		|| (bInCycleEnabled != bCycleEnabled)
		|| !FMath::IsNearlyEqual(InTimeScale, TimeScale, 0.0001f);
	if (!bChanged)
	{
		return;
	}
	Hours = NewHours;
	DayLengthMinutes = InDayLengthMinutes;
	bCycleEnabled = bInCycleEnabled;
	TimeScale = InTimeScale;
	ForceNetUpdate();
}

void AExoWorldTimeSync::OnRep_TimeState()
{
	if (UExoTimeSubsystem* Time = UExoTimeSubsystem::Get(this))
	{
		Time->ReceiveServerTime(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
	}
}

// ============================================================================
// UExoTimeSubsystem - lifecycle
// ============================================================================
bool UExoTimeSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

UExoTimeSubsystem* UExoTimeSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject)
	{
		return nullptr;
	}
	const UWorld* World = WorldContextObject->GetWorld();
	return World ? World->GetSubsystem<UExoTimeSubsystem>() : nullptr;
}

void UExoTimeSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Hours = ExoTime::DefaultStartHour;
	DayLengthMinutes = ExoTime::DefaultDayLengthMinutes;
	bCycleEnabled = true;
	TimeScale = 1.0f;
	bAuthority = false;
	bWorldBeganPlay = false;
	bSlotLoaded = false;
	bSlotSeen = false;
	bHasServerState = false;
	ClientErrorHours = 0.0f;
	LastCVarEnabled = -1;
	LastCVarDayLength = -1.0f;
	LastCVarScale = -1.0f;
	LastAppliedHours = -1.0e9f;
	bDirty = false;
}

void UExoTimeSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	bWorldBeganPlay = true;
	bAuthority = InWorld.GetNetMode() != NM_Client;

	const double Now = FPlatformTime::Seconds();
	NextPeriodicSaveRealTime = Now + 10.0;
	NextServerRepRealTime = 0.0;

	if (bAuthority)
	{
		// Cvars as initial defaults (command line / ini may have set them), then the save file wins when present.
		TimeScale = FMath::Clamp(CVarExoTimeScale.GetValueOnGameThread(), 0.01f, 1000.0f);
		LastCVarScale = TimeScale;
		DayLengthMinutes = FMath::Clamp(CVarExoTimeDayLengthMinutes.GetValueOnGameThread(), 0.05f, 1440.0f);
		bCycleEnabled = CVarExoTimeEnabled.GetValueOnGameThread() != 0;
		LastCVarEnabled = bCycleEnabled ? 1 : 0;
		LastCVarDayLength = DayLengthMinutes;

		EnsureLoaded();
		EnsureSyncActor();
		ApplyToEnvironment(true);
		UE_LOG(LogExoRender, Log, TEXT("ExoTime: authority clock started at %.3f h (dayLength %.2f min, cycle %s, scale %.2f, slot '%s')."),
			Hours, DayLengthMinutes, bCycleEnabled ? TEXT("on") : TEXT("off"), TimeScale, *TrackedSlot);
	}
	else
	{
		TimeScale = FMath::Clamp(CVarExoTimeScale.GetValueOnGameThread(), 0.01f, 1000.0f);
		LastCVarScale = TimeScale;
		UE_LOG(LogExoRender, Log, TEXT("ExoTime: client clock waiting for server state (local %.3f h)."), Hours);
	}
}

void UExoTimeSubsystem::Deinitialize()
{
	if (bAuthority && bSlotLoaded && !LoadedSlot.IsEmpty())
	{
		SaveNow(TEXT("shutdown"));
	}
	SyncActor = nullptr;
	CachedEnv = nullptr;
	Super::Deinitialize();
}

bool UExoTimeSubsystem::IsTickable() const
{
	const UWorld* World = GetWorld();
	return World != nullptr && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE);
}

TStatId UExoTimeSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoTimeSubsystem, STATGROUP_Tickables);
}

// ============================================================================
// Public API
// ============================================================================
float UExoTimeSubsystem::GetDaylight01() const
{
	return ExoTime::ComputeDaylight01(Hours);
}

FVector UExoTimeSubsystem::GetSunDirectionWorld() const
{
	return ExoTime::GetSunDirection(Hours);
}

float UExoTimeSubsystem::GetMoonStrength01() const
{
	return ExoTime::ComputeMoonStrength01(Hours);
}

void UExoTimeSubsystem::SetTimeOfDayHours(float InHours)
{
	if (!FMath::IsFinite(InHours))
	{
		return;
	}
	if (!bAuthority)
	{
		if (!bLoggedFirstClientIgnore)
		{
			bLoggedFirstClientIgnore = true;
			UE_LOG(LogExoRender, Log, TEXT("ExoTime: client received SetTimeOfDayHours(%.3f) - ignored (server-authoritative clock)."), InHours);
		}
		return;
	}
	EnsureLoaded();
	Hours = ExoTime::WrapHours(InHours);
	ClientErrorHours = 0.0f;
	ApplyToEnvironment(true);
	EnsureSyncActor();
	if (SyncActor)
	{
		SyncActor->SetServerState(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
		NextServerRepRealTime = FPlatformTime::Seconds() + 0.25;
	}
	SaveNow(TEXT("set"));
	bDirty = false;
	UE_LOG(LogExoRender, Log, TEXT("ExoTime: time set to %.3f h (sun elevation %.1f deg, daylight %.2f,%s)."),
		Hours, ExoTime::GetSunElevationDegrees(Hours), GetDaylight01(), bAuthority ? TEXT(" authority") : TEXT(""));
}

void UExoTimeSubsystem::AddTimeHours(float DeltaHours)
{
	if (!FMath::IsFinite(DeltaHours))
	{
		return;
	}
	if (!bAuthority)
	{
		if (!bLoggedFirstClientIgnore)
		{
			bLoggedFirstClientIgnore = true;
			UE_LOG(LogExoRender, Log, TEXT("ExoTime: client received AddTimeHours(%.3f) - ignored (server-authoritative clock)."), DeltaHours);
		}
		return;
	}
	SetTimeOfDayHours(Hours + DeltaHours);
}

void UExoTimeSubsystem::SetTimeCycleEnabled(bool bEnabled)
{
	if (!bAuthority)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoTime: client SetTimeCycleEnabled(%d) ignored (server-authoritative)."), bEnabled ? 1 : 0);
		return;
	}
	bCycleEnabled = bEnabled;
	if (IConsoleVariable* CVar = CVarExoTimeEnabled.AsVariable())
	{
		CVar->Set(bEnabled ? 1 : 0, ECVF_SetByConsole);
	}
	LastCVarEnabled = bEnabled ? 1 : 0;
	EnsureSyncActor();
	if (SyncActor)
	{
		SyncActor->SetServerState(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
		NextServerRepRealTime = FPlatformTime::Seconds() + 0.25;
	}
	SaveNow(TEXT("cycle"));
	UE_LOG(LogExoRender, Log, TEXT("ExoTime: cycle %s."), bEnabled ? TEXT("enabled") : TEXT("disabled"));
}

void UExoTimeSubsystem::SetDayLengthMinutes(float Minutes)
{
	if (!FMath::IsFinite(Minutes))
	{
		return;
	}
	const float Clamped = FMath::Clamp(Minutes, 0.05f, 1440.0f);
	if (!bAuthority)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoTime: client SetDayLengthMinutes(%.2f) ignored (server-authoritative)."), Clamped);
		return;
	}
	DayLengthMinutes = Clamped;
	if (IConsoleVariable* CVar = CVarExoTimeDayLengthMinutes.AsVariable())
	{
		CVar->Set(Clamped, ECVF_SetByConsole);
	}
	LastCVarDayLength = Clamped;
	EnsureSyncActor();
	if (SyncActor)
	{
		SyncActor->SetServerState(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
		NextServerRepRealTime = FPlatformTime::Seconds() + 0.25;
	}
	SaveNow(TEXT("daylength"));
	UE_LOG(LogExoRender, Log, TEXT("ExoTime: day length %.2f real minutes per 24 h."), DayLengthMinutes);
}

void UExoTimeSubsystem::NotifyEnvironmentBuilt(AExoWorldEnvironment* Env)
{
	CachedEnv = Env;
	ApplyToEnvironment(true);
}

void UExoTimeSubsystem::ReceiveServerTime(float InHours, float InDayLengthMinutes, bool bInCycleEnabled, float InTimeScale)
{
	if (bAuthority)
	{
		return;
	}
	const float NewHours = ExoTime::WrapHours(InHours);
	if (!bHasServerState)
	{
		Hours = NewHours;
		ClientErrorHours = 0.0f;
		bHasServerState = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoTime: client received initial server clock %.3f h (dayLength %.2f min, cycle %s, scale %.2f)."),
			Hours, InDayLengthMinutes, bInCycleEnabled ? TEXT("on") : TEXT("off"), InTimeScale);
	}
	else
	{
		// Shortest signed difference from the local estimate to the server clock.
		float Diff = FMath::Fmod(NewHours - Hours + 12.0f, 24.0f);
		if (Diff < 0.0f)
		{
			Diff += 24.0f;
		}
		Diff -= 12.0f;
		if (FMath::Abs(Diff) > 1.5f)
		{
			// Big jump (ExoSetTime / loaded save): snap.
			Hours = NewHours;
			ClientErrorHours = 0.0f;
		}
		else
		{
			ClientErrorHours = FMath::Clamp(ClientErrorHours + Diff, -2.0f, 2.0f);
		}
	}
	DayLengthMinutes = FMath::Clamp(InDayLengthMinutes, 0.05f, 1440.0f);
	bCycleEnabled = bInCycleEnabled;
	ApplyToEnvironment(true);
}

void UExoTimeSubsystem::ApplyToEnvironmentNow()
{
	ApplyToEnvironment(true);
}

void UExoTimeSubsystem::DebugApplyLocalHour(float Hour)
{
	Hours = ExoTime::WrapHours(Hour);
	ApplyToEnvironment(true);
}

// ============================================================================
// Tick
// ============================================================================
void UExoTimeSubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World || !bWorldBeganPlay || World->IsPaused())
	{
		return;
	}
	if (!FMath::IsFinite(DeltaTime) || DeltaTime <= 0.0f)
	{
		return;
	}
	if (bAuthority)
	{
		TickAuthority(DeltaTime);
	}
	else
	{
		TickClient(DeltaTime);
	}
}

void UExoTimeSubsystem::TickAuthority(float DeltaTime)
{
	UWorld* World = GetWorld();
	const double Now = FPlatformTime::Seconds();

	SyncSlot();
	PollCVarsAuthority();

	// Advance the clock. Clamp dt so a long hitch never jumps the sun by more than a fraction of an hour.
	const float Dt = FMath::Min(DeltaTime, 0.25f);
	if (bCycleEnabled && DayLengthMinutes > 0.0f)
	{
		const float RatePerSecond = 24.0f / (DayLengthMinutes * 60.0f) * FMath::Max(TimeScale, 0.0f);
		Hours = ExoTime::WrapHours(Hours + Dt * RatePerSecond);
	}

	ApplyToEnvironment(false);
	EnsureSyncActor();

	// Replicate the clock ~4 times per second (smooth client interpolation fills the gaps).
	if (SyncActor && Now >= NextServerRepRealTime)
	{
		SyncActor->SetServerState(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
		NextServerRepRealTime = Now + 0.25;
	}

	// Periodic + dirty saves (explicit changes call SaveNow directly).
	if (bSlotLoaded && !LoadedSlot.IsEmpty())
	{
		if (bDirty && Now >= NextDirtySaveRealTime)
		{
			NextDirtySaveRealTime = Now + 0.5;
			SaveNow(TEXT("dirty"));
			bDirty = false;
		}
		if (Now >= NextPeriodicSaveRealTime)
		{
			NextPeriodicSaveRealTime = Now + 10.0;
			if (bCycleEnabled)
			{
				SaveNow(TEXT("periodic"));
			}
		}
	}
	else if (!World->IsNetMode(NM_DedicatedServer))
	{
		// Slot unknown yet (world not initialized): keep checking in SyncSlot().
	}
}

void UExoTimeSubsystem::TickClient(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();
	(void)Now;

	// Local scale cvar only; enabled/day length are server state.
	const float CVarScale = FMath::Clamp(CVarExoTimeScale.GetValueOnGameThread(), 0.01f, 1000.0f);
	if (LastCVarScale < 0.0f || !FMath::IsNearlyEqual(CVarScale, LastCVarScale, 0.0001f))
	{
		TimeScale = CVarScale;
		LastCVarScale = CVarScale;
	}

	const float Dt = FMath::Min(DeltaTime, 0.25f);
	if (bCycleEnabled && DayLengthMinutes > 0.0f)
	{
		const float RatePerSecond = 24.0f / (DayLengthMinutes * 60.0f) * FMath::Max(TimeScale, 0.0f);
		// Advance locally at the replicated rate and absorb the accumulated replication error smoothly.
		const float Corr = ClientErrorHours * (1.0f - FMath::Exp(-Dt * 5.0f));
		ClientErrorHours -= Corr;
		Hours = ExoTime::WrapHours(Hours + Dt * RatePerSecond + Corr);
	}
	ApplyToEnvironment(false);
}

// ============================================================================
// CVar polling / environment application
// ============================================================================
void UExoTimeSubsystem::PollCVarsAuthority()
{
	// Scale: local multiplier, no persistence.
	const float CVarScale = FMath::Clamp(CVarExoTimeScale.GetValueOnGameThread(), 0.01f, 1000.0f);
	if (LastCVarScale < 0.0f || !FMath::IsNearlyEqual(CVarScale, LastCVarScale, 0.0001f))
	{
		TimeScale = CVarScale;
		LastCVarScale = CVarScale;
		bDirty = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoTime: Exo.Time.Scale -> %.2f."), TimeScale);
	}

	bool bChanged = false;
	const int32 CVarEnabled = CVarExoTimeEnabled.GetValueOnGameThread() != 0 ? 1 : 0;
	if (LastCVarEnabled >= 0 && CVarEnabled != LastCVarEnabled)
	{
		LastCVarEnabled = CVarEnabled;
		if ((CVarEnabled != 0) != bCycleEnabled)
		{
			bCycleEnabled = CVarEnabled != 0;
			bChanged = true;
			UE_LOG(LogExoRender, Log, TEXT("ExoTime: Exo.Time.Enabled -> %d (cycle %s)."), CVarEnabled, bCycleEnabled ? TEXT("on") : TEXT("off"));
		}
	}
	else if (LastCVarEnabled < 0)
	{
		LastCVarEnabled = CVarEnabled;
	}

	const float CVarDay = FMath::Clamp(CVarExoTimeDayLengthMinutes.GetValueOnGameThread(), 0.05f, 1440.0f);
	if (LastCVarDayLength > 0.0f && !FMath::IsNearlyEqual(CVarDay, LastCVarDayLength, 0.0005f))
	{
		LastCVarDayLength = CVarDay;
		if (!FMath::IsNearlyEqual(CVarDay, DayLengthMinutes, 0.0005f))
		{
			DayLengthMinutes = CVarDay;
			bChanged = true;
			UE_LOG(LogExoRender, Log, TEXT("ExoTime: Exo.Time.DayLengthMinutes -> %.2f min."), DayLengthMinutes);
		}
	}
	else if (LastCVarDayLength <= 0.0f)
	{
		LastCVarDayLength = CVarDay;
	}

	if (bChanged)
	{
		bDirty = true;
		EnsureSyncActor();
		if (SyncActor)
		{
			SyncActor->SetServerState(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
			NextServerRepRealTime = 0.0;
		}
	}
}

void UExoTimeSubsystem::PollCVarsClient()
{
}

AExoWorldEnvironment* UExoTimeSubsystem::ResolveEnvironment()
{
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}
	if (CachedEnv.IsValid())
	{
		return CachedEnv.Get();
	}
	for (TActorIterator<AExoWorldEnvironment> It(World); It; ++It)
	{
		CachedEnv = *It;
		return *It;
	}
	return nullptr;
}

void UExoTimeSubsystem::ApplyToEnvironment(bool bForce)
{
	AExoWorldEnvironment* Env = ResolveEnvironment();
	if (!Env || !Env->IsBuilt())
	{
		return;
	}
	if (!bForce && FMath::Abs(Hours - LastAppliedHours) < 1.0e-5f)
	{
		return;
	}
	LastAppliedHours = Hours;
	Env->ApplyWorldTime(Hours);
}

void UExoTimeSubsystem::EnsureSyncActor()
{
	if (!bAuthority)
	{
		return;
	}
	if (SyncActor && IsValid(SyncActor))
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	Params.Name = FName(TEXT("ExoWorldTimeSync"));
	SyncActor = World->SpawnActor<AExoWorldTimeSync>(AExoWorldTimeSync::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!SyncActor)
	{
		Params.Name = NAME_None;
		SyncActor = World->SpawnActor<AExoWorldTimeSync>(AExoWorldTimeSync::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	}
	if (SyncActor)
	{
		SyncActor->SetServerState(Hours, DayLengthMinutes, bCycleEnabled, TimeScale);
	}
}

// ============================================================================
// Persistence: Saved/WorldSaves/<slot>/worldtime.exot  (text "hour=..;dayLength=..;enabled=..")
// ============================================================================
FString UExoTimeSubsystem::ResolveSaveSlot() const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return FString();
	}
	if (const AExoWorldManager* Manager = AExoWorldManager::Find(World))
	{
		const FString Slot = Manager->GetSaveSlot();
		if (!Slot.IsEmpty())
		{
			return Slot;
		}
	}
	if (const UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
	{
		if (Chunks->IsWorldInitialized())
		{
			return Chunks->GetEffectiveSaveSlot();
		}
	}
	return FString();
}

FString UExoTimeSubsystem::WorldTimeFilePath(const FString& Slot)
{
	if (Slot.IsEmpty())
	{
		return FString();
	}
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), Slot, TEXT("worldtime.exot"));
}

void UExoTimeSubsystem::SyncSlot()
{
	if (!bAuthority)
	{
		return;
	}
	const FString Slot = ResolveSaveSlot();
	if (Slot.IsEmpty())
	{
		return;
	}
	if (!bSlotSeen)
	{
		bSlotSeen = true;
		TrackedSlot = Slot;
		// The slot may have become known after OnWorldBeginPlay's EnsureLoaded() already ran with an empty slot.
		EnsureLoaded();
		return;
	}
	if (Slot != TrackedSlot)
	{
		// World regenerated / slot switched at runtime: flush the old slot and load the new one.
		if (bSlotLoaded && !LoadedSlot.IsEmpty())
		{
			SaveNow(TEXT("slot-change"));
		}
		TrackedSlot = Slot;
		bSlotLoaded = false;
		LoadedSlot.Empty();
		EnsureLoaded();
	}
}

void UExoTimeSubsystem::EnsureLoaded()
{
	if (!bAuthority || bSlotLoaded)
	{
		return;
	}
	const FString Slot = TrackedSlot.IsEmpty() ? ResolveSaveSlot() : TrackedSlot;
	if (Slot.IsEmpty())
	{
		return;
	}
	if (TrackedSlot.IsEmpty())
	{
		TrackedSlot = Slot;
	}

	bool bLoadedFromDisk = false;
	const FString Path = WorldTimeFilePath(Slot);
	FString Text;
	if (FPaths::FileExists(Path) && FFileHelper::LoadFileToString(Text, *Path))
	{
		float FileHour = Hours;
		float FileDayLength = DayLengthMinutes;
		bool bFileEnabled = bCycleEnabled;
		if (ExoTime::ParseWorldTime(Text, FileHour, FileDayLength, bFileEnabled))
		{
			Hours = FileHour;
			DayLengthMinutes = FileDayLength;
			bCycleEnabled = bFileEnabled;
			bLoadedFromDisk = true;
		}
		if (IConsoleVariable* CVar = CVarExoTimeEnabled.AsVariable())
		{
			CVar->Set(bCycleEnabled ? 1 : 0, ECVF_SetByConsole);
		}
		if (IConsoleVariable* CVar = CVarExoTimeDayLengthMinutes.AsVariable())
		{
			CVar->Set(DayLengthMinutes, ECVF_SetByConsole);
		}
		LastCVarEnabled = bCycleEnabled ? 1 : 0;
		LastCVarDayLength = DayLengthMinutes;
	}

	bSlotLoaded = true;
	LoadedSlot = Slot;
	NextPeriodicSaveRealTime = FPlatformTime::Seconds() + 10.0;
	UE_LOG(LogExoRender, Log, TEXT("ExoTime: slot '%s' %s (hour %.3f, dayLength %.2f min, cycle %s, file '%s')."),
		*Slot, bLoadedFromDisk ? TEXT("loaded from save") : TEXT("has no saved clock - using defaults"),
		Hours, DayLengthMinutes, bCycleEnabled ? TEXT("on") : TEXT("off"), *Path);
	ApplyToEnvironment(true);
}

void UExoTimeSubsystem::SaveNow(const TCHAR* Reason)
{
	if (!bAuthority)
	{
		return;
	}
	const FString Slot = TrackedSlot.IsEmpty() ? ResolveSaveSlot() : TrackedSlot;
	if (Slot.IsEmpty() || !bSlotLoaded)
	{
		return;
	}
	// Never write into a slot we did not load (e.g. world still booting).
	if (!LoadedSlot.IsEmpty() && LoadedSlot != Slot)
	{
		return;
	}
	const FString Path = WorldTimeFilePath(Slot);
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
	const FString Text = ExoTime::FormatWorldTime(Hours, DayLengthMinutes, bCycleEnabled);
	if (!FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogExoSave, Warning, TEXT("ExoTime: failed to save '%s' (%s)."), *Path, Reason ? Reason : TEXT("?"));
		return;
	}
	UE_LOG(LogExoSave, Verbose, TEXT("ExoTime: saved %.4f h (dayLength %.2f, cycle %d) to '%s' (%s)."), Hours, DayLengthMinutes, bCycleEnabled ? 1 : 0, *Path, Reason ? Reason : TEXT("?"));
}

void UExoTimeSubsystem::LogState(const TCHAR* Reason) const
{
	UE_LOG(LogExoRender, Log,
		TEXT("ExoTimeInfo: hour=%.3f sunEl=%.1f moonEl=%.1f daylight=%.2f moon=%.2f | cycle=%d advancing=%d dayLength=%.2f min scale=%.2f | authority=%d role=%s slot='%s' loaded=%d env=%.1f | Exo.Time.Enabled=%d Exo.Time.DayLengthMinutes=%.2f Exo.Time.Scale=%.2f (%s)"),
		Hours, ExoTime::GetSunElevationDegrees(Hours), ExoTime::GetMoonElevationDegrees(Hours), GetDaylight01(), GetMoonStrength01(),
		bCycleEnabled ? 1 : 0, IsAdvancing() ? 1 : 0, DayLengthMinutes, TimeScale,
		bAuthority ? 1 : 0, bAuthority ? TEXT("authority") : TEXT("client"), *LoadedSlot, bSlotLoaded ? 1 : 0, LastAppliedHours,
		CVarExoTimeEnabled.GetValueOnGameThread(), CVarExoTimeDayLengthMinutes.GetValueOnGameThread(), CVarExoTimeScale.GetValueOnGameThread(),
		Reason ? Reason : TEXT("log"));
}

// ============================================================================
// Console command: ExoTimeInfo
// ============================================================================
namespace
{
	void HandleExoTimeInfoCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = World;
		if (!TargetWorld && GEngine)
		{
			for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
			{
				if (Ctx.World() && Ctx.World()->IsGameWorld())
				{
					TargetWorld = Ctx.World();
					break;
				}
			}
		}
		if (UExoTimeSubsystem* Time = TargetWorld ? TargetWorld->GetSubsystem<UExoTimeSubsystem>() : nullptr)
		{
			Time->LogState(TEXT("ExoTimeInfo"));
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoTimeInfo: no time subsystem in this world (Exo.Time.Enabled=%d Exo.Time.DayLengthMinutes=%.2f Exo.Time.Scale=%.2f)."),
				CVarExoTimeEnabled.GetValueOnGameThread(), CVarExoTimeDayLengthMinutes.GetValueOnGameThread(), CVarExoTimeScale.GetValueOnGameThread());
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoTimeInfoCmd(
		TEXT("ExoTimeInfo"),
		TEXT("Log the day/night clock state: hour, sun/moon elevation, daylight, cycle, day length, save slot."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoTimeInfoCommand));
}
