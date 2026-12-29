#pragma once

#include "CoreMinimal.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoWaterTypes.h"

class UExoWaterSubsystem;
class UWorld;

/**
 * Stage 5.2 — river sources: baseline headwater sources derived from hydrology + player/creative
 * custom sources, suppression, persistence and the feed into the live water simulation.
 *
 *  - Every river branch has a baseline source at its head (a hydrology headwater cell). Its power
 *    is derived deterministically from the catchment: PowerM3s = runoff * upstream cells.
 *  - Sources can be suppressed (baseline) / removed (custom). Suppressing a baseline source stops
 *    the river from being fed: the live simulation treats the cells dominated by that source as
 *    having no baseline water and removes the source's inflow, so the reach drains and stops
 *    flowing. Restoring the source brings the inflow back and the reach flows again.
 *  - Custom sources are placed with `ExoRiverSourceAdd [powerM3s]` at the camera aim / player
 *    position and removed with `ExoRiverSourceRemove [radiusCm]`. `ExoRiverSourceList` and
 *    `ExoRiverInfo` log the source / river state at the player.
 *  - Persistence: Saved/WorldSaves/<slot>/rivers.exost (UTF-8 JSON: seed, suppressed baseline source
 *    ids, custom sources {id,x,y,z,power}). Loaded when the water world initialises, saved on every
 *    mutation. A reset save wipes the slot directory (including rivers.exost) before the water
 *    world initialises, so reset-save starts from the clean baseline.
 *
 * Console commands are registered automatically in ExoRiverSources.cpp:
 *   ExoRiverSourceAdd [powerM3s]      (default 2.0 m^3/s; camera aim, or player position)
 *   ExoRiverSourceRemove [radiusCm]   (default 500 cm; nearest source -> custom removed / baseline suppressed;
 *                                      if none is within the radius, the source feeding the river at the aim is used)
 *   ExoRiverSourceList                (all known sources + suppressed list)
 *   ExoRiverSourceRestore [all|id]    (restore suppressed baseline source(s); no arg = nearest suppressed source)
 *   ExoRiverInfo                      (nearest river / its source / power / flow at the player)
 */
namespace ExoRiver
{
	/** Keep in sync with ExoWaterCore::FTuning defaults (bank confinement + source head caps). */
	constexpr float BankFreeboardCm = 25.0f;
	constexpr float BankOverflowHeadCm = 30.0f;
	constexpr float SourceMaxHeadMarginCm = 10.0f;
	constexpr float CustomSourceDefaultConveyanceCm = 10.0f;
	constexpr float DefaultSourcePowerM3s = 2.0f;
	constexpr float DefaultRemoveRadiusCm = 500.0f;
	constexpr float SourceWindowRadiusCm = 24000.0f;   // hydrology source query window around the focus
	constexpr float MaxCustomSourcePowerM3s = 100.0f;
	constexpr float MinCustomSourcePowerM3s = 0.01f;

	/** One baseline river source (hydrology headwater cell). */
	struct FBaselineSource
	{
		int32 SourceId = 0;
		uint16 RegionId = 0;
		FVector LocationCm = FVector::ZeroVector;   // head cell centre, Z = baseline water surface
		float PowerM3s = 0.0f;
		int32 StepsToTerminus = 1;
		float DropToTerminusCm = 0.0f;
		float SlopeCapacityCm = 0.0f;
		bool bSuppressed = false;
	};

	/** One player/creative custom source. */
	struct FCustomSource
	{
		int32 CustomId = 0;
		FVector LocationCm = FVector::ZeroVector;
		float PowerM3s = DefaultSourcePowerM3s;
	};

	/** Persisted content of rivers.exost. */
	struct FRiverSourceSave
	{
		uint32 Seed = 0;
		TArray<int32> SuppressedSourceIds;      // sorted ascending
		TArray<FCustomSource> CustomSources;    // sorted by CustomId
	};

	/** Pure source model (no world dependency): shared by the runtime, commands and tests. */
	struct FRiverSourceModel
	{
		TArray<FCustomSource> CustomSources;
		TSet<int32> SuppressedSourceIds;
		int32 NextCustomId = 1;

		/** Adds a custom source (power clamped to [0.01, 100] m^3/s). Returns its CustomId (0 on invalid input). */
		int32 AddCustom(const FVector& LocationCm, float PowerM3s);
		/** Removes a custom source by id. */
		bool RemoveCustom(int32 CustomId);
		/** Suppresses a baseline source id (nonzero). */
		bool SuppressBaseline(int32 SourceId);
		/** Restores (un-suppresses) a baseline source id. */
		bool RestoreBaseline(int32 SourceId);
		bool IsBaselineSuppressed(int32 SourceId) const { return SuppressedSourceIds.Contains(SourceId); }
		/** Recomputes NextCustomId from the loaded custom sources. */
		void Normalize();
		FRiverSourceSave ToSave(uint32 Seed) const;
		void FromSave(const FRiverSourceSave& Save);
	};

	// ------------------------------------------------------------------ persistence (rivers.exost)
	FString GetSavePath(const FString& SaveSlot);
	FString SerializeSave(const FRiverSourceSave& Save);
	bool ParseSave(const FString& Json, uint32 ExpectedSeed, FRiverSourceSave& OutSave);
	bool SaveToFile(const FString& Path, const FRiverSourceSave& Save);
	bool LoadFromFile(const FString& Path, uint32 ExpectedSeed, FRiverSourceSave& OutSave);
	bool DeleteSaveFile(const FString& Path);
	bool DeleteSaveForSlot(const FString& SaveSlot);

	// ------------------------------------------------------------------ simulation feed
	/**
	 * Builds the active source feed for the live simulation around FocusCm:
	 *  - baseline sources from ExoHydrology::CollectRiverSourcesInBox inside SourceWindowRadiusCm
	 *    (suppressed ids are excluded from OutSources and reported in OutSuppressedSourceIds);
	 *  - custom sources inside the window;
	 *  - OutSuppressedSourceIds = all suppressed baseline source ids (the host zeroes the baseline of
	 *    every flow cell whose dominant source id is suppressed).
	 * Pure hydrology + model, no UWorld needed (used by the runtime and by SelfTests).
	 */
	void BuildSimFeed(uint32 Seed, const FVector& FocusCm, const FRiverSourceModel& Model,
		TArray<FExoRiverInflowSource>& OutSources, TArray<int32>& OutSuppressedSourceIds,
		TArray<FBaselineSource>* OutBaselineWindow = nullptr);

	// ------------------------------------------------------------------ runtime hooks (called by UExoWaterSubsystem)
	void OnWorldInitialized(UExoWaterSubsystem& Water, uint32 Seed, bool bAuthoritative, const FString& SaveSlot);
	void OnWorldShutdown(UExoWaterSubsystem& Water);
	void OnWaterTick(UExoWaterSubsystem& Water);
	void OnForceSimulate(UExoWaterSubsystem& Water);
	int32 GetActiveSourceCount(const UExoWaterSubsystem* Water);
	/** Fills the effective save slot / model summary for diagnostics (false when no runtime state). */
	bool GetRuntimeSummary(const UExoWaterSubsystem* Water, FString& OutSaveSlot, int32& OutCustom, int32& OutSuppressed, int32& OutActive);

	// ------------------------------------------------------------------ command helpers
	FVector ResolveAimPoint(UWorld* World, UExoWaterSubsystem* Water);
	FVector ResolvePlayerPoint(UWorld* World, UExoWaterSubsystem* Water);
	/** Adds a custom source at the chosen world location (snapped to nearby baseline water when within 10 m). */
	bool CommandAddSource(UWorld* World, const FVector& AimCm, float PowerM3s, FString* OutLog = nullptr);
	/** Removes / suppresses the nearest source within RadiusCm; falls back to the source feeding the river at AimCm. */
	int32 CommandRemoveNearest(UWorld* World, const FVector& AimCm, float RadiusCm, FString* OutLog = nullptr);
	/** Restores suppressed baseline source(s): Arg = "all", a source id, or empty = nearest suppressed source
	 *  (in the source window around AimCm, falling back to the suppressed source feeding the river at AimCm). */
	int32 CommandRestoreSource(UWorld* World, const FVector& AimCm, const FString& Arg, FString* OutLog = nullptr);
	void CommandListSources(UWorld* World, FString& OutLog);
	void CommandInfo(UWorld* World, const FVector& PosCm, FString& OutLog);

	// ------------------------------------------------------------------ self-tests (Stage 5.2 rivers block)
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
