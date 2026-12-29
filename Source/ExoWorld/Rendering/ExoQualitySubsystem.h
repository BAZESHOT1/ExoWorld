#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Core/ExoTypes.h"
#include "ExoQualitySubsystem.generated.h"

class UExoQualitySubsystem;

/**
 * Stage 3.1 — runtime quality presets + frame-time logger (Agent M).
 *
 * One place that turns an EExoQualityPreset (Low / Medium / High / Ultra) into the actual renderer state:
 *   - renderer console variables (clarity lock at 100 % screen percentage, TSR, VSM, Lumen, fog, bloom, ...),
 *   - water renderer quality (Exo.Water.Quality / Mist / RenderRadius + the ExoWaterQuality console command),
 *   - UExoWorldSettings::Quality (CDO) which drives chunk view radius and vegetation density/LOD distances.
 *
 * Default preset = Medium (UExoWorldSettings::Quality, 100 FPS @ 1080p target on the QA machine). Override order:
 *   1. Console variable Exo.Quality (0..3) — highest priority, can be changed live (polled every tick):
 *        console:  Exo.Quality 2      or   ExoQuality high      or launch: -ExecCmds="Exo.Quality 0"
 *   2. URL option ?Quality=Low|Medium|High|Ultra  (parsed by AExoGameMode, also -Quality=<name> on the command line)
 *   3. UExoWorldSettings::Quality (Config/DefaultGame.ini, default Medium).
 *
 * Frame-time logger (cvars Exo.PerfLog 1, Exo.Perf.LogInterval seconds, default 3 s; or command line -ExoPerfLog):
 *   accumulates real frame deltas and every interval logs one line
 *     LogExoRender: ExoPerf: ... avgFps ... 1%LowFps ... maxMs ... spikes>16.7/25/33ms ... GT/RT/RHIT ms
 *   and appends the same row to Saved/Profiling/ExoPerf.csv (session header + one row per interval) so stutter
 *   patterns (e.g. spikes every 20 s = autosave) can be correlated with world time.
 *
 * Console commands: ExoQuality [0..3|low|medium|high|ultra], ExoQuality.Report, ExoPerfLog [0|1].
 */
UCLASS()
class EXOWORLD_API UExoQualitySubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	// ------------------------------------------------------------------ UWorldSubsystem
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;

	// ------------------------------------------------------------------ FTickableGameObject (via UTickableWorldSubsystem)
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override;

	// ------------------------------------------------------------------ API
	static UExoQualitySubsystem* Get(const UObject* WorldContextObject);

	/**
	 * Applies a preset now (renderer cvars, water quality, UExoWorldSettings::Quality CDO) and logs what changed.
	 * bExplicitPresetChange = true for deliberate preset commands (console ExoQuality / Exo.Quality change): the UI
	 * subsystem then re-seeds the stored per-key graphics values from ExoGraphics::DefaultsForPreset() so stale
	 * [ExoWorld.Settings] overrides cannot keep a different preset's look (Stage 5.7). World-begin / URL / ini
	 * presets pass false and only re-seed when the stored preset key differs (see UExoUISubsystem::OnQualityPresetChanged).
	 */
	void ApplyPreset(EExoQualityPreset Preset, const TCHAR* Source, bool bExplicitPresetChange = false);

	/** Stage 5.7: incremented on every ApplyPreset call; UExoUISubsystem::Tick polls it to stay decoupled from the renderer subsystem. */
	uint32 GetPresetApplySerial() const { return PresetApplySerial; }

	/** Stage 5.7: true when the most recent ApplyPreset was an explicit preset command (ExoQuality / Exo.Quality). */
	bool WasLastPresetApplyExplicit() const { return bLastPresetApplyExplicit; }

	/** Effective preset currently applied to this world. */
	EExoQualityPreset GetPreset() const { return CurrentPreset; }

	/** "low" / "medium" / "high" / "ultra" or "0".."3". Returns false for anything else. */
	static bool ParsePreset(const FString& Text, EExoQualityPreset& OutPreset);

	/** "Low" / "Medium" / "High" / "Ultra". */
	static const TCHAR* PresetName(EExoQualityPreset Preset);

	/** Water quality level (Exo.Water.Quality) used by a preset. */
	static int32 WaterQualityForPreset(EExoQualityPreset Preset);

	/** Stage 5.7: water mist level (Exo.Water.Mist) used by a preset. */
	static int32 WaterMistForPreset(EExoQualityPreset Preset);

	/**
	 * Stage 5.7: effective value of a renderer cvar in a preset's table (preset table first, then GCommonCVars, which
	 * are applied last and therefore win). Returns false when the cvar is in neither table. Pure; used by
	 * ExoGraphicsReport / self-tests to guard that ExoGraphics::DefaultsForPreset() and the cvar tables agree.
	 */
	static bool GetPresetCVarValue(EExoQualityPreset Preset, const TCHAR* CVarName, FString& OutValue);

	/** Resets the frame-time statistics window. */
	void ResetPerfWindow();

	/** Logs the current effective state of the key renderer cvars (preset, viewport, clarity, VSM, Lumen, water). */
	void LogQualityReportNow(const TCHAR* Reason) const;

private:
	/** Preset from Exo.Quality cvar (if 0..3) else UExoWorldSettings::Quality. */
	EExoQualityPreset ResolveInitialPreset() const;

	/** Polls the Exo.Quality console variable and applies a preset when it changed. */
	void PollQualityCVar();

	/** Aggregates the collected frame deltas, logs the ExoPerf line and appends a CSV row. */
	void FlushPerfWindow();

	void OpenPerfCsvIfNeeded();

	EExoQualityPreset CurrentPreset = EExoQualityPreset::Medium;
	bool bApplied = false;
	bool bWorldReady = false;
	int32 LastSeenQualityCVar = -1;
	uint32 PresetApplySerial = 0;
	bool bLastPresetApplyExplicit = false;

	// --- frame-time logging
	TArray<float> WindowFrameMs;
	double WindowSeconds = 0.0;
	double SessionSeconds = 0.0;
	double WindowStartSessionSeconds = 0.0;
	double ThreadAccumGameMs = 0.0;
	double ThreadAccumRenderMs = 0.0;
	double ThreadAccumRhiMs = 0.0;
	int32 ThreadSamples = 0;
	int64 TotalLoggedFrames = 0;
	FString PerfCsvPath;
	bool bPerfCsvHeaderTried = false;
	bool bCsvHasHeader = false;
};
