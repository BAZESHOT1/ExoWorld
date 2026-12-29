#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoSkyQA.generated.h"

/**
 * Stage 5.5 (Agent SKY) - self-tests for the clock math, persistence format and sky helpers.
 * Integrator: call ExoSky::SelfTests(Pass, Fail) from ExoSelfTestCommandlet.
 */
namespace ExoSky
{
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

/**
 * Stage 5.5 built-in QA sequence (windowed): launched with -ExoSkyQA=<output dir> [-ExoSkyQAMode=full|mountain|shots].
 * Focus-independent scripted capture: waits for the world / hill teleport, sets the clock, aims the camera, requests
 * FScreenshotRequest captures, runs ExoPerf windows (clouds on/off, mountain fog off, stars off) and tests the
 * automatic clock progression + underwater restore. Logs "ExoSkyQA: ..." lines. Inactive without the command line.
 */
UCLASS()
class EXOWORLD_API UExoSkyQASubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override;

	void LogSkySnapshot(const TCHAR* Tag) const;

private:
	struct FQAStep
	{
		enum class EKind : uint8
		{
			WaitReady, WaitSettled, Wait, Info, Shot, ShotMoon, ShotSun, Bodies, Exec, SetTime, SetDayLength, SetScale, HighPoint, PerfWindow, LogClock, Aim, Done
		};
		EKind Kind = EKind::Wait;
		float A = 0.0f;
		float B = 0.0f;
		float C = 0.0f;
		FString Str;
	};

	void BuildSteps(const FString& Mode);
	void TickQA(UWorld& World, double NowReal);
	bool IsWorldReady(UWorld& World) const;
	bool FindVantage(UWorld& World, float RadiusCm, FVector& OutLocation) const;

	bool bQAEnabled = false;
	bool bDone = false;
	FString QADir;
	TArray<FQAStep> Steps;
	int32 StepIndex = 0;
	int32 Phase = 0;
	double NextTimeReal = 0.0;
	double StepDeadlineReal = 0.0;
	double QAStartReal = 0.0;
	bool bPhaseTimerActive = false;
	FString LastTag;
};
