#include "Rendering/ExoSkyQA.h"

#include "Camera/PlayerCameraManager.h"
#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Rendering/ExoMountainFog.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "UnrealClient.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

// ============================================================================
// ExoSky::SelfTests - pure clock / persistence / mountain-fog helpers (no world needed)
// ============================================================================
namespace ExoSky
{
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bCond, const FString& What)
		{
			if (bCond)
			{
				OutPass.Add(What);
			}
			else
			{
				OutFail.Add(What);
			}
		};

		// --- WrapHours
		Check(FMath::IsNearlyEqual(ExoTime::WrapHours(25.0f), 1.0f, 1.0e-4f), TEXT("Sky: WrapHours(25) == 1"));
		Check(FMath::IsNearlyEqual(ExoTime::WrapHours(-1.0f), 23.0f, 1.0e-4f), TEXT("Sky: WrapHours(-1) == 23"));
		Check(FMath::IsNearlyEqual(ExoTime::WrapHours(24.0f), 0.0f, 1.0e-4f), TEXT("Sky: WrapHours(24) == 0"));
		Check(FMath::IsNearlyEqual(ExoTime::WrapHours(-25.0f), 23.0f, 1.0e-4f), TEXT("Sky: WrapHours(-25) == 23"));

		// --- Sunrise / noon / sunset geometry
		const FVector SunriseDir = ExoTime::GetSunDirection(ExoTime::SunriseHour);
		const FVector SunsetDir = ExoTime::GetSunDirection(ExoTime::SunsetHour);
		Check(FVector::DotProduct(SunriseDir, FVector(1.0f, 0.0f, 0.0f)) > 0.999f && FMath::Abs(ExoTime::GetSunElevationDegrees(ExoTime::SunriseHour)) < 0.05f,
			FString::Printf(TEXT("Sky: 06:00 sunrise due east on the horizon (dir %.3f,%.3f,%.3f el %.2f)"), SunriseDir.X, SunriseDir.Y, SunriseDir.Z, ExoTime::GetSunElevationDegrees(ExoTime::SunriseHour)));
		Check(FVector::DotProduct(SunsetDir, FVector(-1.0f, 0.0f, 0.0f)) > 0.999f && FMath::Abs(ExoTime::GetSunElevationDegrees(ExoTime::SunsetHour)) < 0.05f,
			FString::Printf(TEXT("Sky: 18:30 sunset due west on the horizon (dir %.3f,%.3f,%.3f el %.2f)"), SunsetDir.X, SunsetDir.Y, SunsetDir.Z, ExoTime::GetSunElevationDegrees(ExoTime::SunsetHour)));
		Check(ExoTime::GetSunElevationDegrees(12.0f) > 61.0f && ExoTime::GetSunElevationDegrees(12.25f) <= 61.6f,
			FString::Printf(TEXT("Sky: noon sun high (el 12:00 %.2f, 12:15 %.2f deg; max %.1f)"), ExoTime::GetSunElevationDegrees(12.0f), ExoTime::GetSunElevationDegrees(12.25f), ExoTime::MaxSunElevationDegrees));
		Check(ExoTime::GetSunElevationDegrees(0.0f) < -50.0f && ExoTime::GetSunElevationDegrees(23.0f) < -40.0f,
			FString::Printf(TEXT("Sky: deep night sun below the horizon (el 00:00 %.1f, 23:00 %.1f deg)"), ExoTime::GetSunElevationDegrees(0.0f), ExoTime::GetSunElevationDegrees(23.0f)));

		// --- Continuity + unit length across 24 h (no jumps at the day/night seam)
		float MaxStepDeg = 0.0f;
		float MaxUnitError = 0.0f;
		float MinEl = 1000.0f;
		float MaxEl = -1000.0f;
		for (float H = 0.0f; H < 24.0f; H += 0.01f)
		{
			const FVector D0 = ExoTime::GetSunDirection(H);
			const FVector D1 = ExoTime::GetSunDirection(H + 0.01f);
			MaxStepDeg = FMath::Max(MaxStepDeg, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(D0, D1)), -1.0f, 1.0f))));
			MaxUnitError = FMath::Max(MaxUnitError, FMath::Abs(static_cast<float>(D0.Size()) - 1.0f));
			const float El = ExoTime::GetSunElevationDegrees(H);
			MinEl = FMath::Min(MinEl, El);
			MaxEl = FMath::Max(MaxEl, El);
		}
		Check(MaxStepDeg < 0.25f, FString::Printf(TEXT("Sky: sun arc continuous over 24 h (max step %.4f deg per 0.01 h)"), MaxStepDeg));
		Check(MaxUnitError < 1.0e-3f, FString::Printf(TEXT("Sky: sun direction unit length everywhere (max error %.5f)"), MaxUnitError));
		Check(MinEl < -55.0f && MaxEl > 61.0f && MaxEl < 62.0f, FString::Printf(TEXT("Sky: sun elevation range [%.1f .. %.1f] deg"), MinEl, MaxEl));

		// --- Daylight factor
		Check(ExoTime::ComputeDaylight01(23.0f) <= 0.0001f && ExoTime::ComputeDaylight01(0.0f) <= 0.0001f, TEXT("Sky: Daylight01 == 0 at deep night / midnight"));
		Check(ExoTime::ComputeDaylight01(ExoTime::SunriseHour) <= 0.0001f && ExoTime::ComputeDaylight01(ExoTime::SunsetHour) <= 0.0001f, TEXT("Sky: Daylight01 == 0 with the sun on the horizon (solar 0 at sunrise/sunset)"));
		Check(ExoTime::ComputeDaylight01(12.0f) > 0.999f, TEXT("Sky: Daylight01 == 1 at noon"));
		bool bMonotonic = true;
		float Prev = -1.0f;
		for (float H = 6.0f; H <= 12.25f; H += 0.25f)
		{
			const float V = ExoTime::ComputeDaylight01(H);
			if (V < Prev - 1.0e-5f)
			{
				bMonotonic = false;
			}
			Prev = V;
		}
		Check(bMonotonic, TEXT("Sky: Daylight01 rises monotonically from sunrise to noon"));
		Check(ExoTime::ComputeDaylight01(19.5f) <= 0.0001f, TEXT("Sky: Daylight01 == 0 after sunset (19:30)"));

		// --- Moon
		Check(ExoTime::ComputeMoonStrength01(23.0f) > 0.95f && ExoTime::ComputeMoonStrength01(0.0f) > 0.95f, TEXT("Sky: moon strength ~1 at deep night (23:00, 00:00)"));
		Check(ExoTime::ComputeMoonStrength01(12.0f) < 0.01f && ExoTime::GetMoonElevationDegrees(12.0f) < 0.0f, TEXT("Sky: moon below the horizon and strength 0 at noon"));
		Check(ExoTime::GetMoonElevationDegrees(23.0f) > 40.0f, FString::Printf(TEXT("Sky: moon high at 23:00 (el %.1f deg)"), ExoTime::GetMoonElevationDegrees(23.0f)));
		{
			const FVector Sun = ExoTime::GetSunDirection(0.0f);
			const FVector Moon = ExoTime::GetMoonDirection(0.0f);
			Check(FVector::DotProduct(Moon, -Sun) > 0.97f, FString::Printf(TEXT("Sky: moon rides the antipodal arc at midnight (dot with -sun %.4f, tilt kept small)"), FVector::DotProduct(Moon, -Sun)));
		}

		// --- Celestial pole
		{
			const FVector Pole = ExoTime::GetCelestialPoleAxis();
			Check(FMath::Abs(static_cast<float>(Pole.Size()) - 1.0f) < 1.0e-4f && Pole.Z > 0.4f && Pole.Y > 0.8f, TEXT("Sky: celestial pole axis unit length, elevated 28.5 deg towards +Y"));
		}

		// --- Mountain fog time-of-day strength
		Check(ExoTime::ComputeMountainFogTimeStrength(6.75f) > ExoTime::ComputeMountainFogTimeStrength(12.0f) + 0.3f, TEXT("Sky: mountain fog stronger at dawn (06:45) than at noon"));
		Check(ExoTime::ComputeMountainFogTimeStrength(20.5f) > ExoTime::ComputeMountainFogTimeStrength(12.0f) + 0.3f, TEXT("Sky: mountain fog stronger in the evening (20:30) than at noon"));
		Check(ExoTime::ComputeMountainFogTimeStrength(23.0f) > 0.55f && ExoTime::ComputeMountainFogTimeStrength(12.0f) >= 0.42f && ExoTime::ComputeMountainFogTimeStrength(6.75f) <= 1.0f, TEXT("Sky: mountain fog strength stays in [0.42 .. 1.0], light at deep night"));

		// --- worldtime.exot text format round-trip
		{
			float H = 0.0f;
			float DL = 0.0f;
			bool bEn = false;
			const FString T1 = ExoTime::FormatWorldTime(18.5f, 20.0f, true);
			const bool bOk1 = ExoTime::ParseWorldTime(T1, H, DL, bEn) && FMath::IsNearlyEqual(H, 18.5f, 0.001f) && FMath::IsNearlyEqual(DL, 20.0f, 0.001f) && bEn;
			Check(bOk1, FString::Printf(TEXT("Sky: worldtime.exot round-trip (hour=%.3f dayLength=%.2f enabled=%d from '%s')"), H, DL, bEn ? 1 : 0, *T1.TrimStartAndEnd()));
			const FString T2 = ExoTime::FormatWorldTime(30.0f, 2.5f, false);
			const bool bOk2 = ExoTime::ParseWorldTime(T2, H, DL, bEn) && FMath::IsNearlyEqual(H, 6.0f, 0.001f) && FMath::IsNearlyEqual(DL, 2.5f, 0.001f) && !bEn;
			Check(bOk2, FString::Printf(TEXT("Sky: worldtime.exot wraps hour + round-trips enabled=0 (hour=%.3f dayLength=%.2f enabled=%d)"), H, DL, bEn ? 1 : 0));
			bool bDummy = false;
			Check(!ExoTime::ParseWorldTime(TEXT("garbage"), H, DL, bDummy), TEXT("Sky: worldtime parser rejects text without hour="));
			Check(UExoTimeSubsystem::WorldTimeFilePath(TEXT("SlotA")).EndsWith(TEXT("WorldSaves/SlotA/worldtime.exot")) || UExoTimeSubsystem::WorldTimeFilePath(TEXT("SlotA")).EndsWith(TEXT("WorldSaves\\SlotA\\worldtime.exot")),
				TEXT("Sky: worldtime path is Saved/WorldSaves/<slot>/worldtime.exot"));
			Check(UExoTimeSubsystem::WorldTimeFilePath(FString()).IsEmpty(), TEXT("Sky: empty slot never maps to a world time file"));
		}

		// --- Defaults
		Check(ExoTime::DefaultDayLengthMinutes >= 15.0f && ExoTime::DefaultDayLengthMinutes <= 30.0f && ExoTime::DefaultStartHour > 6.0f && ExoTime::DefaultStartHour < 18.0f,
			FString::Printf(TEXT("Sky: defaults sensible (start %.2f h, day length %.1f min)"), ExoTime::DefaultStartHour, ExoTime::DefaultDayLengthMinutes));
	}
}

// ============================================================================
// UExoSkyQASubsystem
// ============================================================================
bool UExoSkyQASubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UExoSkyQASubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	FString Dir;
	if (FParse::Value(FCommandLine::Get(), TEXT("ExoSkyQA="), Dir) && !Dir.IsEmpty())
	{
		FString Mode = TEXT("full");
		FParse::Value(FCommandLine::Get(), TEXT("ExoSkyQAMode="), Mode);
		QADir = FPaths::IsRelative(Dir) ? FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / Dir) : Dir;
		QADir.ReplaceInline(TEXT("\\"), TEXT("/"));
		while (QADir.EndsWith(TEXT("/")))
		{
			QADir.LeftChopInline(1);
		}
		IFileManager::Get().MakeDirectory(*QADir, true);
		BuildSteps(Mode.ToLower());
		bQAEnabled = Steps.Num() > 0;
		bDone = false;
		QAStartReal = FPlatformTime::Seconds();
		NextTimeReal = QAStartReal;
		if (bQAEnabled)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: armed mode=%s dir=%s steps=%d"), *Mode, *QADir, Steps.Num());
		}
	}
}

void UExoSkyQASubsystem::Deinitialize()
{
	bQAEnabled = false;
	Steps.Reset();
	Super::Deinitialize();
}

bool UExoSkyQASubsystem::IsTickable() const
{
	const UWorld* World = GetWorld();
	return bQAEnabled && !bDone && World != nullptr && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE);
}

TStatId UExoSkyQASubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoSkyQASubsystem, STATGROUP_Tickables);
}

void UExoSkyQASubsystem::BuildSteps(const FString& Mode)
{
	Steps.Reset();
	auto Add = [this](FQAStep::EKind Kind, float A = 0.0f, float B = 0.0f, float C = 0.0f, const TCHAR* Str = TEXT(""))
	{
		FQAStep S;
		S.Kind = Kind;
		S.A = A;
		S.B = B;
		S.C = C;
		S.Str = Str;
		Steps.Add(S);
	};
	auto Wait = [&Add](float Seconds) { Add(FQAStep::EKind::Wait, Seconds); };
	auto Info = [&Add](const TCHAR* Tag) { Add(FQAStep::EKind::Info, 0.0f, 0.0f, 0.0f, Tag); };
	auto SetTime = [&Add](float Hour, float Settle) { Add(FQAStep::EKind::SetTime, Hour, Settle); };
	auto Shot = [&Add](const TCHAR* File, float Yaw, float Pitch, float Settle = 0.9f) { Add(FQAStep::EKind::Shot, Yaw, Pitch, Settle, File); };
	auto Exec = [&Add](const TCHAR* Cmd, float Settle = 0.7f) { Add(FQAStep::EKind::Exec, Settle, 0.0f, 0.0f, Cmd); };
	auto Perf = [&Add](const TCHAR* Tag, float Yaw, float Pitch, float Seconds) { Add(FQAStep::EKind::PerfWindow, Yaw, Pitch, Seconds, Tag); };
	auto Clock = [&Add](const TCHAR* Tag) { Add(FQAStep::EKind::LogClock, 0.0f, 0.0f, 0.0f, Tag); };

	Add(FQAStep::EKind::WaitReady, 200.0f, 7.0f);
	Info(TEXT("ready"));
	Wait(2.5f);
	Add(FQAStep::EKind::HighPoint, 56000.0f);
	Add(FQAStep::EKind::WaitSettled, 70.0f, 4.0f);
	Add(FQAStep::EKind::Aim, 90.0f, -3.0f);
	Info(TEXT("hill"));

	if (Mode == TEXT("mountain"))
	{
		// Mountain fog only: dawn / noon / evening from the hill in several directions.
		SetTime(6.05f, 4.5f);
		Info(TEXT("dawn"));
		Shot(TEXT("stage55_mountain_fog_morning.png"), 270.0f, -6.0f);
		Shot(TEXT("stage55_mountain_fog_morning_090.png"), 90.0f, -6.0f);
		Shot(TEXT("stage55_mountain_fog_morning_000.png"), 0.0f, -5.0f);
		Shot(TEXT("stage55_mountain_fog_morning_180.png"), 180.0f, -8.0f);
		Info(TEXT("dawn_stats"));
		SetTime(12.0f, 4.5f);
		Info(TEXT("noon"));
		Shot(TEXT("stage55_mountain_fog_noon.png"), 270.0f, -6.0f);
		Shot(TEXT("stage55_mountain_fog_noon_090.png"), 90.0f, -6.0f);
		SetTime(20.3f, 4.5f);
		Info(TEXT("evening"));
		Shot(TEXT("stage55_mountain_fog_evening.png"), 270.0f, -4.0f);
		Add(FQAStep::EKind::Done);
		return;
	}

	if (Mode == TEXT("light"))
	{
		// Stage 5.6 LIGHTING pass: sun-only day, moon-only night, sun/moon arc sequence, shadow contrast close-ups.
		auto Bodies = [&Add](const TCHAR* Tag) { Add(FQAStep::EKind::Bodies, 0.0f, 0.0f, 0.0f, Tag); };
		auto ShotSun = [&Add](const TCHAR* File, float PitchOffset, float Settle = 0.9f) { Add(FQAStep::EKind::ShotSun, PitchOffset, 0.0f, Settle, File); };

		// --- Noon: sunlit landscape, shaded slope close-up, sky/clouds.
		SetTime(12.0f, 5.0f);
		Info(TEXT("noon"));
		Bodies(TEXT("noon"));
		Shot(TEXT("stage56_light_noon_sunlit.png"), 90.0f, -3.0f, 1.0f);
		Shot(TEXT("stage56_light_noon_shadow.png"), 250.0f, -22.0f, 1.0f);
		Shot(TEXT("stage56_light_noon_sky.png"), 270.0f, 12.0f, 0.9f);
		// --- Sun arc (07:00 .. 18:00): each shot aims at the sun azimuth (pitch = sun elevation + offset).
		for (const float H : { 7.0f, 10.0f, 15.0f, 18.0f })
		{
			SetTime(H, 3.6f);
			Bodies(*FString::Printf(TEXT("hour_%04d"), FMath::RoundToInt(H * 100.0f)));
			ShotSun(*FString::Printf(TEXT("stage56_light_seq_%04d.png"), FMath::RoundToInt(H * 100.0f)), -14.0f, 0.9f);
		}
		// --- Moon arc (21:00, 00:00, 03:00): each shot aims at the moon azimuth.
		for (const float H : { 21.0f, 0.0f, 3.0f })
		{
			SetTime(H, 4.0f);
			Bodies(*FString::Printf(TEXT("hour_%04d"), FMath::RoundToInt(H * 100.0f)));
			Add(FQAStep::EKind::ShotMoon, -12.0f, 0.0f, 0.9f, *FString::Printf(TEXT("stage56_light_seq_%04d.png"), FMath::RoundToInt(H * 100.0f)));
		}
		// --- Night at 23:00: landscape, shaded slope, clouds, moon, stars, clouds-off variants.
		SetTime(23.0f, 5.0f);
		Info(TEXT("night"));
		Bodies(TEXT("night"));
		Shot(TEXT("stage56_light_night_landscape.png"), 90.0f, -4.0f, 1.0f);
		Shot(TEXT("stage56_light_night_shadow.png"), 250.0f, -22.0f, 1.0f);
		Shot(TEXT("stage56_light_night_clouds.png"), 270.0f, 16.0f, 0.9f);
		Add(FQAStep::EKind::ShotMoon, 0.0f, 0.0f, 0.9f, TEXT("stage56_light_night_moon.png"));
		Shot(TEXT("stage56_light_night_stars.png"), 120.0f, 34.0f, 0.9f);
		Exec(TEXT("Exo.Sky.Clouds 0"), 0.9f);
		Add(FQAStep::EKind::ShotMoon, 0.0f, 0.0f, 0.9f, TEXT("stage56_light_night_moon_clear.png"));
		Shot(TEXT("stage56_light_night_stars_clear.png"), 120.0f, 34.0f, 0.9f);
		Exec(TEXT("Exo.Sky.Clouds -1"), 0.9f);
		// --- Dawn / golden hour tint on the land.
		SetTime(6.3f, 4.5f);
		Info(TEXT("dawn"));
		Bodies(TEXT("dawn"));
		ShotSun(TEXT("stage56_light_dawn_land.png"), -8.0f, 0.9f);
		SetTime(18.0f, 4.5f);
		Info(TEXT("golden"));
		Bodies(TEXT("golden"));
		ShotSun(TEXT("stage56_light_sunset_land.png"), -6.0f, 0.9f);
		Add(FQAStep::EKind::Done);
		return;
	}

	if (Mode == TEXT("evtest"))
	{
		// Diagnostic probe: night brightness vs the night auto-exposure band (override cvars), ~70 s.
		SetTime(12.0f, 5.0f);
		Shot(TEXT("stage56_ev_noon.png"), 90.0f, -3.0f, 1.0f);
		SetTime(23.0f, 5.0f);
		Info(TEXT("night_a_default"));
		Shot(TEXT("stage56_ev_night_a.png"), 90.0f, -4.0f, 1.0f);
		Exec(TEXT("Exo.Sky.NightMinEV 12.0"), 0.4f);
		Exec(TEXT("Exo.Sky.NightMaxEV 13.0"), 4.0f);
		Info(TEXT("night_b_12_13"));
		Shot(TEXT("stage56_ev_night_b.png"), 90.0f, -4.0f, 1.0f);
		Exec(TEXT("Exo.Sky.NightMinEV 10.0"), 0.4f);
		Exec(TEXT("Exo.Sky.NightMaxEV 11.0"), 4.0f);
		Info(TEXT("night_c_10_11"));
		Shot(TEXT("stage56_ev_night_c.png"), 90.0f, -4.0f, 1.0f);
		Exec(TEXT("Exo.Sky.NightMinEV 8.0"), 0.4f);
		Exec(TEXT("Exo.Sky.NightMaxEV 9.0"), 4.0f);
		Info(TEXT("night_d_8_9"));
		Shot(TEXT("stage56_ev_night_d.png"), 90.0f, -4.0f, 1.0f);
		Exec(TEXT("Exo.Sky.NightMinEV -1"), 0.4f);
		Exec(TEXT("Exo.Sky.NightMaxEV -1"), 4.0f);
		Add(FQAStep::EKind::Done);
		return;
	}

	if (Mode == TEXT("shots"))
	{
		// Fast look pass: 4 yaws at each of noon / dawn / golden / sunset / night.
		SetTime(12.0f, 4.5f);
		for (float Yaw : { 0.0f, 90.0f, 180.0f, 270.0f })
		{
			Shot(*FString::Printf(TEXT("sky_noon_%03d.png"), FMath::RoundToInt(Yaw)), Yaw, 8.0f, 0.8f);
		}
		SetTime(6.05f, 4.5f);
		for (float Yaw : { 0.0f, 90.0f, 180.0f, 270.0f })
		{
			Shot(*FString::Printf(TEXT("sky_dawn_%03d.png"), FMath::RoundToInt(Yaw)), Yaw, 5.0f, 0.8f);
		}
		SetTime(18.3f, 4.5f);
		for (float Yaw : { 0.0f, 90.0f, 180.0f, 270.0f })
		{
			Shot(*FString::Printf(TEXT("sky_golden_%03d.png"), FMath::RoundToInt(Yaw)), Yaw, 6.0f, 0.8f);
		}
		SetTime(18.5f, 4.5f);
		for (float Yaw : { 90.0f, 180.0f, 270.0f })
		{
			Shot(*FString::Printf(TEXT("sky_sunset_%03d.png"), FMath::RoundToInt(Yaw)), Yaw, 4.0f, 0.8f);
		}
		SetTime(23.0f, 5.0f);
		for (float Yaw : { 0.0f, 90.0f, 180.0f, 270.0f, 310.0f, 130.0f })
		{
			Shot(*FString::Printf(TEXT("sky_night_%03d.png"), FMath::RoundToInt(Yaw)), Yaw, 30.0f, 0.8f);
		}
		Shot(TEXT("sky_night_landscape.png"), 90.0f, -4.0f, 0.8f);
		Add(FQAStep::EKind::Done);
		return;
	}

	// ---------------------------------------------------------------- full QA (lean pass for the release deadline)
	// --- Noon
	SetTime(12.0f, 4.5f);
	Info(TEXT("noon"));
	Shot(TEXT("stage55_sky_noon.png"), 90.0f, -3.0f);
	Shot(TEXT("stage55_clouds_noon.png"), 270.0f, 12.0f);
	Shot(TEXT("stage55_sky_noon_000.png"), 0.0f, 8.0f);
	Shot(TEXT("stage55_sky_noon_180.png"), 180.0f, 8.0f);
	Info(TEXT("noon_stats"));
	// Stage 5.6 lighting evidence: sunlit landscape + shaded slope close-up at noon, sun position log.
	Add(FQAStep::EKind::Bodies, 0.0f, 0.0f, 0.0f, TEXT("noon"));
	Shot(TEXT("stage56_light_noon_sunlit.png"), 90.0f, -3.0f, 1.0f);
	Shot(TEXT("stage56_light_noon_shadow.png"), 250.0f, -22.0f, 1.0f);

	// --- Dawn (06:05: sun just above the eastern horizon)
	SetTime(6.05f, 4.5f);
	Info(TEXT("dawn"));
	Shot(TEXT("stage55_sky_dawn.png"), 0.0f, 4.0f);
	Info(TEXT("dawn_stats"));
	Shot(TEXT("stage55_mountain_fog_morning.png"), 270.0f, -6.0f);
	Shot(TEXT("stage55_mountain_fog_valley.png"), 180.0f, -10.0f);

	// --- Sunset / golden hour
	SetTime(18.3f, 4.5f);
	Info(TEXT("golden"));
	Shot(TEXT("stage55_clouds_sunset.png"), 180.0f, 8.0f);
	SetTime(18.5f, 4.0f);
	Info(TEXT("sunset"));
	Shot(TEXT("stage55_sky_sunset.png"), 180.0f, 3.0f);
	Shot(TEXT("stage55_sky_sunset_045.png"), 45.0f, 6.0f);

	// --- Night (23:00)
	SetTime(23.0f, 5.0f);
	Info(TEXT("night"));
	Add(FQAStep::EKind::Bodies, 0.0f, 0.0f, 0.0f, TEXT("night"));
	Shot(TEXT("stage55_sky_night_landscape.png"), 90.0f, -4.0f, 1.0f);
	Shot(TEXT("stage56_light_night_landscape.png"), 90.0f, -4.0f, 1.0f);
	Shot(TEXT("stage56_light_night_shadow.png"), 250.0f, -22.0f, 1.0f);
	// Aim at the moon direction (computed from the clock): A = pitch offset relative to the moon elevation.
	Add(FQAStep::EKind::ShotMoon, -18.0f, 0.0f, 0.9f, TEXT("stage55_sky_night.png"));
	Add(FQAStep::EKind::ShotMoon, 0.0f, 0.0f, 0.9f, TEXT("stage55_sky_moon.png"));
	Add(FQAStep::EKind::ShotMoon, 0.0f, 0.0f, 0.9f, TEXT("stage56_light_night_moon.png"));
	Shot(TEXT("stage55_sky_night_stars.png"), 120.0f, 34.0f, 0.9f);
	Shot(TEXT("stage56_light_night_stars.png"), 120.0f, 34.0f, 0.9f);
	Exec(TEXT("Exo.Sky.Clouds 0"), 0.9f);
	Add(FQAStep::EKind::ShotMoon, 0.0f, 0.0f, 0.9f, TEXT("stage55_sky_moon_clear.png"));
	Shot(TEXT("stage55_sky_night_clear.png"), 90.0f, 12.0f, 0.9f);
	Exec(TEXT("Exo.Sky.Clouds -1"), 0.9f);
	// Stage 5.6 sun / moon arc sequence: 07:00, 10:00, 15:00, 18:00 aim at the sun; 21:00, 00:00, 03:00 aim at the moon.
	for (const float H : { 7.0f, 10.0f, 15.0f, 18.0f })
	{
		SetTime(H, 3.6f);
		Add(FQAStep::EKind::Bodies, 0.0f, 0.0f, 0.0f, *FString::Printf(TEXT("hour_%04d"), FMath::RoundToInt(H * 100.0f)));
		Add(FQAStep::EKind::ShotSun, -14.0f, 0.0f, 0.9f, *FString::Printf(TEXT("stage56_light_seq_%04d.png"), FMath::RoundToInt(H * 100.0f)));
	}
	for (const float H : { 21.0f, 0.0f, 3.0f })
	{
		SetTime(H, 4.0f);
		Add(FQAStep::EKind::Bodies, 0.0f, 0.0f, 0.0f, *FString::Printf(TEXT("hour_%04d"), FMath::RoundToInt(H * 100.0f)));
		Add(FQAStep::EKind::ShotMoon, -12.0f, 0.0f, 0.9f, *FString::Printf(TEXT("stage56_light_seq_%04d.png"), FMath::RoundToInt(H * 100.0f)));
	}
	// Warm golden tint evidence at 18:00 (sun low in the west).
	SetTime(18.0f, 4.0f);
	Info(TEXT("golden"));
	Add(FQAStep::EKind::ShotSun, -6.0f, 0.0f, 0.9f, TEXT("stage56_light_sunset_land.png"));

	// --- Perf windows (ExoPerfLog rows every 3 s; each window ~9.9 s = 3 rows with the right options).
	SetTime(12.0f, 4.0f);
	Perf(TEXT("perf_noon_all_on"), 90.0f, -3.0f, 9.9f);
	Exec(TEXT("Exo.Sky.Clouds 0"), 0.8f);
	Perf(TEXT("perf_noon_clouds_off"), 90.0f, -3.0f, 9.9f);
	Exec(TEXT("Exo.Sky.Clouds -1"), 0.8f);
	SetTime(23.0f, 5.0f);
	Perf(TEXT("perf_night_all_on"), 310.0f, 22.0f, 9.9f);

	// --- Clock progression: 20 s at the default 20 min/day = +0.40 h (the clock keeps running through the perf windows).
	SetTime(10.0f, 2.0f);
	Clock(TEXT("clock_t0"));
	Wait(20.0f);
	Clock(TEXT("clock_t20s_expect_plus_0.40h"));

	// --- Underwater override + restore against the CURRENT time-of-day baseline (18:18 golden hour).
	SetTime(18.3f, 4.0f);
	Exec(TEXT("Exo.Water.DebugUnderwaterCm 200"), 3.2f);
	Info(TEXT("underwater_debug_on"));
	Exec(TEXT("Exo.Water.DebugUnderwaterCm 0"), 3.2f);
	Info(TEXT("underwater_restored"));
	Shot(TEXT("stage55_sky_after_underwater_restore.png"), 180.0f, 6.0f, 0.7f);

	// --- Leave the world at noon for the next agent.
	SetTime(12.0f, 1.0f);
	Add(FQAStep::EKind::Done);
}

bool UExoSkyQASubsystem::IsWorldReady(UWorld& World) const
{
	const AExoWorldManager* Manager = AExoWorldManager::Find(&World);
	if (!Manager || !Manager->IsWorldReady())
	{
		return false;
	}
	APlayerController* PC = World.GetFirstPlayerController();
	if (!PC || !PC->GetPawn())
	{
		return false;
	}
	const AExoWorldEnvironment* Env = nullptr;
	for (TActorIterator<AExoWorldEnvironment> It(&World); It; ++It)
	{
		Env = *It;
		break;
	}
	const UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>();
	return Env != nullptr && Env->IsBuilt() && Time != nullptr;
}

bool UExoSkyQASubsystem::FindVantage(UWorld& World, float RadiusCm, FVector& OutLocation) const
{
	const UExoChunkSubsystem* Chunk = World.GetSubsystem<UExoChunkSubsystem>();
	APlayerController* PC = World.GetFirstPlayerController();
	if (!Chunk || !Chunk->IsWorldInitialized() || !PC)
	{
		return false;
	}
	FVector Origin = FVector::ZeroVector;
	if (PC->PlayerCameraManager)
	{
		Origin = PC->PlayerCameraManager->GetCameraLocation();
	}
	else if (PC->GetPawn())
	{
		Origin = PC->GetPawn()->GetActorLocation();
	}
	const float Step = 1600.0f;
	const int32 Half = FMath::Clamp(FMath::RoundToInt(RadiusCm / Step), 4, 40);
	const int32 N = Half * 2 + 1;
	const int32 Cx = FMath::FloorToInt(static_cast<float>(Origin.X) / Step);
	const int32 Cy = FMath::FloorToInt(static_cast<float>(Origin.Y) / Step);
	TArray<float> H;
	H.SetNumUninitialized(N * N);
	for (int32 j = 0; j < N; ++j)
	{
		for (int32 i = 0; i < N; ++i)
		{
			H[j * N + i] = Chunk->GetTerrainHeightCm((Cx + i - Half + 0.5f) * Step, (Cy + j - Half + 0.5f) * Step);
		}
	}
	float BestScore = -1.0e9f;
	int32 BestI = Half;
	int32 BestJ = Half;
	const int32 R = 5; // 80 m ring
	for (int32 j = R; j < N - R; ++j)
	{
		for (int32 i = R; i < N - R; ++i)
		{
			const float Hc = H[j * N + i];
			float Sum = 0.0f;
			int32 Cnt = 0;
			for (int32 k = 0; k < 8; ++k)
			{
				const float Ang = (static_cast<float>(k) / 8.0f) * 2.0f * PI;
				const int32 Ri = i + FMath::RoundToInt(FMath::Cos(Ang) * R);
				const int32 Rj = j + FMath::RoundToInt(FMath::Sin(Ang) * R);
				Sum += H[Rj * N + Ri];
				++Cnt;
			}
			const float Prom = Hc - Sum / static_cast<float>(Cnt);
			const float Score = Hc * 0.5f + Prom * 1.35f;
			if (Score > BestScore)
			{
				BestScore = Score;
				BestI = i;
				BestJ = j;
			}
		}
	}
	OutLocation = FVector((Cx + BestI - Half + 0.5f) * Step, (Cy + BestJ - Half + 0.5f) * Step, H[BestJ * N + BestI]);
	return true;
}

void UExoSkyQASubsystem::LogSkySnapshot(const TCHAR* Tag) const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: info '%s'"), Tag ? Tag : TEXT(""));
	if (UExoTimeSubsystem* Time = World->GetSubsystem<UExoTimeSubsystem>())
	{
		Time->LogState(Tag);
		AExoWorldEnvironment* Env = nullptr;
		for (TActorIterator<AExoWorldEnvironment> It(World); It; ++It)
		{
			Env = *It;
			break;
		}
		if (Env)
		{
			Env->LogSkyState(Tag);
			if (Env->GetMountainFog())
			{
				Env->GetMountainFog()->LogStats(Tag);
			}
		}
	}
}

void UExoSkyQASubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	UWorld* World = GetWorld();
	if (!bQAEnabled || bDone || !World)
	{
		return;
	}
	TickQA(*World, FPlatformTime::Seconds());
}

void UExoSkyQASubsystem::TickQA(UWorld& World, double NowReal)
{
	if (Phase == 0 && StepIndex >= Steps.Num())
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: (done) elapsed=%.1fs"), NowReal - QAStartReal);
		bDone = true;
		return;
	}
	const FQAStep& S = Steps[StepIndex];
	APlayerController* PC = World.GetFirstPlayerController();

	// Handlers that do their own waiting poll every 0.35 s.
	if (S.Kind == FQAStep::EKind::WaitReady)
	{
		if (IsWorldReady(World) && NowReal - QAStartReal >= S.B)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: world ready after %.1fs"), NowReal - QAStartReal);
			++StepIndex;
			NextTimeReal = NowReal;
			return;
		}
		if (Phase == 0)
		{
			Phase = 1;
			StepDeadlineReal = NowReal + S.A;
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: waiting for world ready (timeout %.0fs)"), S.A);
		}
		if (NowReal >= StepDeadlineReal)
		{
			UE_LOG(LogExoRender, Warning, TEXT("ExoSkyQA: world ready timeout after %.0fs - continuing"), S.A);
			Phase = 0;
			++StepIndex;
			NextTimeReal = NowReal;
			return;
		}
		NextTimeReal = NowReal + 0.35;
		return;
	}
	if (NowReal < NextTimeReal)
	{
		return;
	}

	if (S.Kind == FQAStep::EKind::WaitSettled)
	{
		UExoChunkSubsystem* Chunk = World.GetSubsystem<UExoChunkSubsystem>();
		const APawn* Pawn = PC ? PC->GetPawn() : nullptr;
		const bool bSettled = Chunk && Pawn && Chunk->IsAreaReadyForPawn(Pawn->GetActorLocation()) && Chunk->GetPendingJobCount() == 0;
		if (Phase == 0)
		{
			Phase = 1;
			StepDeadlineReal = NowReal + S.A;
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: waiting for chunks to settle (timeout %.0fs, pending=%d)"), S.A, Chunk ? Chunk->GetPendingJobCount() : -1);
		}
		if (bSettled || NowReal >= StepDeadlineReal)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: settled=%d timeout=%d pending=%d"), bSettled ? 1 : 0, NowReal >= StepDeadlineReal ? 1 : 0, Chunk ? Chunk->GetPendingJobCount() : -1);
			Phase = 0;
			++StepIndex;
			NextTimeReal = NowReal + S.B;
			return;
		}
		NextTimeReal = NowReal + 0.4;
		return;
	}

	switch (S.Kind)
	{
	case FQAStep::EKind::Wait:
		NextTimeReal = NowReal + S.A;
		++StepIndex;
		break;

	case FQAStep::EKind::Info:
		LogSkySnapshot(*S.Str);
		NextTimeReal = NowReal + 0.3;
		++StepIndex;
		break;

	case FQAStep::EKind::Exec:
		if (GEngine)
		{
			GEngine->Exec(&World, *S.Str);
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: exec '%s'"), *S.Str);
		NextTimeReal = NowReal + (S.A > 0.0f ? static_cast<double>(S.A) : 0.6);
		++StepIndex;
		break;

	case FQAStep::EKind::SetTime:
		if (UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>())
		{
			Time->SetTimeOfDayHours(S.A);
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: set time %.3f h (settle %.1fs)"), S.A, S.B);
		NextTimeReal = NowReal + S.B;
		++StepIndex;
		break;

	case FQAStep::EKind::SetDayLength:
		if (UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>())
		{
			Time->SetDayLengthMinutes(S.A);
		}
		NextTimeReal = NowReal + S.B;
		++StepIndex;
		break;

	case FQAStep::EKind::Aim:
		if (PC)
		{
			PC->SetControlRotation(FRotator(FMath::Clamp(S.B, -85.0f, 85.0f), S.A, 0.0f));
		}
		NextTimeReal = NowReal + 0.8;
		++StepIndex;
		break;

	case FQAStep::EKind::LogClock:
		if (const UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>())
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: clock '%s' hour=%.4f sunEl=%.2f daylight=%.3f advancing=%d dayLength=%.2f scale=%.2f"),
				*S.Str, Time->GetTimeOfDayHours(), ExoTime::GetSunElevationDegrees(Time->GetTimeOfDayHours()), Time->GetDaylight01(), Time->IsAdvancing() ? 1 : 0, Time->GetDayLengthMinutes(), Time->GetTimeScale());
		}
		NextTimeReal = NowReal + 0.15;
		++StepIndex;
		break;

	case FQAStep::EKind::HighPoint:
		{
			FVector Loc = FVector::ZeroVector;
			if (FindVantage(World, S.A, Loc))
			{
				UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: highpoint x=%.0f y=%.0f z=%.0f (scan radius %.0f m)"), Loc.X, Loc.Y, Loc.Z, S.A * 0.01f);
				// ExoTeleport is an Exec on AExoPlayerController; go through the console so this file does not depend on
				// Character/* headers (which pull in Construction/* that other agents edit in parallel).
				if (GEngine)
				{
					GEngine->Exec(&World, *FString::Printf(TEXT("ExoTeleport %.0f %.0f"), Loc.X, Loc.Y));
				}
				PC->SetControlRotation(FRotator(-4.0f, 90.0f, 0.0f));
			}
			else
			{
				UE_LOG(LogExoRender, Warning, TEXT("ExoSkyQA: highpoint scan failed"));
			}
			NextTimeReal = NowReal + 0.5;
			++StepIndex;
		}
		break;

	case FQAStep::EKind::PerfWindow:
		if (Phase == 0)
		{
			if (PC)
			{
				PC->SetControlRotation(FRotator(FMath::Clamp(S.B, -85.0f, 85.0f), S.A, 0.0f));
			}
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: MARK %s (yaw %.0f pitch %.0f)"), *S.Str, S.A, S.B);
			Phase = 1;
			NextTimeReal = NowReal + S.C;
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: MARK_END %s"), *S.Str);
			Phase = 0;
			++StepIndex;
			NextTimeReal = NowReal + 0.2;
		}
		break;

	case FQAStep::EKind::Bodies:
		{
			const UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>();
			const float H = Time ? Time->GetTimeOfDayHours() : 12.0f;
			const FVector SunDir = ExoTime::GetSunDirection(H);
			const FVector MoonDir = ExoTime::GetMoonDirection(H);
			const FRotator SunRot = SunDir.Rotation();
			const FRotator MoonRot = MoonDir.Rotation();
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: bodies '%s' hour=%.3f | sun az=%.1f el=%.1f dir=(%.3f,%.3f,%.3f) | moon az=%.1f el=%.1f dir=(%.3f,%.3f,%.3f) | lighting=%s"),
				*S.Str, H, SunRot.Yaw, SunRot.Pitch, SunDir.X, SunDir.Y, SunDir.Z, MoonRot.Yaw, MoonRot.Pitch, MoonDir.X, MoonDir.Y, MoonDir.Z,
				SunDir.Z > 0.0f ? TEXT("sun") : (MoonDir.Z > 0.0f ? TEXT("moon") : TEXT("twilight")));
			NextTimeReal = NowReal + 0.2;
			++StepIndex;
		}
		break;

	case FQAStep::EKind::ShotSun:
		if (Phase == 0)
		{
			if (PC)
			{
				const UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>();
				const float H = Time ? Time->GetTimeOfDayHours() : 12.0f;
				const FVector SunDir = ExoTime::GetSunDirection(H);
				const FRotator SunRot = SunDir.Rotation();
				const float Pitch = FMath::Clamp(SunRot.Pitch + S.A, -85.0f, 85.0f);
				PC->SetControlRotation(FRotator(Pitch, SunRot.Yaw, 0.0f));
				UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: aim sun yaw=%.1f pitch=%.1f (sun az=%.1f el=%.1f offset=%.0f)"), SunRot.Yaw, Pitch, SunRot.Yaw, SunRot.Pitch, S.A);
			}
			Phase = 1;
			NextTimeReal = NowReal + (S.C > 0.01f ? S.C : 0.9f);
		}
		else
		{
			const FString Path = QADir / S.Str;
			FScreenshotRequest::RequestScreenshot(Path, /*bShowUI*/ false, /*bAddFilenameSuffix*/ false);
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: shot '%s' (sun aim, offset %.0f deg)"), *Path, S.A);
			Phase = 0;
			++StepIndex;
			NextTimeReal = NowReal + 1.5;
		}
		break;

	case FQAStep::EKind::ShotMoon:
		if (Phase == 0)
		{
			if (PC)
			{
				const UExoTimeSubsystem* Time = World.GetSubsystem<UExoTimeSubsystem>();
				const float H = Time ? Time->GetTimeOfDayHours() : 23.0f;
				const FVector MoonDir = ExoTime::GetMoonDirection(H);
				const FRotator MoonRot = MoonDir.Rotation();
				const float Pitch = FMath::Clamp(MoonRot.Pitch + S.A, -85.0f, 85.0f);
				PC->SetControlRotation(FRotator(Pitch, MoonRot.Yaw, 0.0f));
				UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: aim moon yaw=%.1f pitch=%.1f (moon yaw=%.1f el=%.1f offset=%.0f)"), MoonRot.Yaw, Pitch, MoonRot.Yaw, MoonRot.Pitch, S.A);
			}
			Phase = 1;
			NextTimeReal = NowReal + (S.C > 0.01f ? S.C : 0.9f);
		}
		else
		{
			const FString Path = QADir / S.Str;
			FScreenshotRequest::RequestScreenshot(Path, /*bShowUI*/ false, /*bAddFilenameSuffix*/ false);
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: shot '%s' (moon aim, offset %.0f deg)"), *Path, S.A);
			Phase = 0;
			++StepIndex;
			NextTimeReal = NowReal + 1.5;
		}
		break;

	case FQAStep::EKind::Shot:
		if (Phase == 0)
		{
			if (PC)
			{
				PC->SetControlRotation(FRotator(FMath::Clamp(S.B, -85.0f, 85.0f), S.A, 0.0f));
			}
			Phase = 1;
			NextTimeReal = NowReal + (S.C > 0.01f ? S.C : 0.9f);
		}
		else
		{
			const FString Path = QADir / S.Str;
			FScreenshotRequest::RequestScreenshot(Path, /*bShowUI*/ false, /*bAddFilenameSuffix*/ false);
			UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: shot '%s' yaw=%.1f pitch=%.1f"), *Path, S.A, S.B);
			Phase = 0;
			++StepIndex;
			NextTimeReal = NowReal + 1.5;
		}
		break;

	case FQAStep::EKind::Done:
		UE_LOG(LogExoRender, Log, TEXT("ExoSkyQA: (done) elapsed=%.1fs"), NowReal - QAStartReal);
		bDone = true;
		break;

	default:
		++StepIndex;
		break;
	}
}
