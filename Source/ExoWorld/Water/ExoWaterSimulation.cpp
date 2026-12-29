// Stage 3 — ExoWorld Water Engine: UExoWaterSubsystem implementation.
//
// The simulation itself lives in Water/ExoWaterSimCore.h (pure C++, no Unreal headers, exercised
// offline by Tools/WaterHarness). This file is the Unreal adapter:
//   - terrain + baseline hydrology host (UExoChunkSubsystem SDF + ExoHydrology),
//   - region focus management, tick budget, stats,
//   - world-space queries (point / column / ray / boxes / debug),
//   - debug edits (inject / drain / barriers / gravity / speed),
//   - event queue, persistence deltas and chunk dirty tracking.
//
// See WATER_SIMULATION.md for the algorithm, equations, tuning and test results.

#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterSimCore.h"
#include "Water/ExoHydrologyInternal.h"
#include "Water/ExoRiverSources.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoStructureOps.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"
#include "Persistence/ExoWorldPersistence.h"
#include "Voxel/ExoVoxelData.h"
#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/App.h"

namespace
{
	FORCEINLINE FIntVector CoreToInt(const ExoWaterCore::FCellKey& K)
	{
		return FIntVector(K.X, K.Y, K.Z);
	}

	FORCEINLINE ExoWaterCore::FCellKey IntToCore(const FIntVector& V)
	{
		return ExoWaterCore::FCellKey{ V.X, V.Y, V.Z };
	}

	FORCEINLINE bool CellKeyLess(const FIntVector& A, const FIntVector& B)
	{
		return A.X != B.X ? A.X < B.X : (A.Y != B.Y ? A.Y < B.Y : A.Z < B.Z);
	}

	FORCEINLINE int32 FloorDivChunk32(int32 V)
	{
		return V >= 0 ? V / 32 : -(((-V) + 31) / 32);
	}

	constexpr int32 MaxPendingEvents = 200000;
}

// ============================================================================
// FImpl — all mutable state and logic of UExoWaterSubsystem.
// ============================================================================
struct UExoWaterSubsystem::FImpl final : public ExoWaterCore::IWaterHost
{
	using FCore = ExoWaterCore::FSimulation;
	using FCell = ExoWaterCore::FCell;
	using FCellKey = ExoWaterCore::FCellKey;
	using FChunkKey = ExoWaterCore::FChunkKey;
	using FCellTerrain = ExoWaterCore::FCellTerrain;
	using FTuning = ExoWaterCore::FTuning;
	using FColumn = ExoWaterCore::FColumn;
	using FColumnWater = ExoWaterCore::FColumnWater;

	static constexpr double CellVolume = ExoWaterCore::CellVolumeCm3;
	static constexpr double CellArea = ExoWaterCore::CellAreaCm2;

	// -------- references / state
	TWeakObjectPtr<UExoWaterSubsystem> Owner;
	TWeakObjectPtr<UExoChunkSubsystem> ChunkSub;
	TWeakObjectPtr<AExoWorldManager> Manager;

	FCore Sim;
	FExoWaterSimSettings Settings;
	uint32 Seed = 0;
	bool bWorldInitialized = false;
	bool bAuthoritative = false;

	// Stage 5.2: river sources fed into the simulation + suppressed baseline source ids.
	TArray<FExoRiverInflowSource> RiverSources;
	TSet<int32> SuppressedSourceIds;
	int32 CachedSuppressedCount = 0;

	// Stage 5.3: watertight construction. 25 cm sub-voxel occupancy mask (4x4x4 bits) per 1 m water
	// cell; only cells with non-zero occupancy are stored. Rebuilt from UExoConstructionSubsystem's
	// structures on NotifyConstructionChanged / RebuildConstructionMasks and at world init.
	TMap<FIntVector, uint64> ConstructionMasks;
	uint32 ConstructionSerial = 0;
	mutable int32 CachedConstructionSolidCells = 0;
	mutable uint32 CachedConstructionSerial = 0;

	FVector FocusCm = FVector(0.0, 0.0, 300.0);
	bool bHasExplicitFocus = false;
	bool bFocusDirty = true;
	FIntVector2 ActiveFocusChunk = FIntVector2(MIN_int32, MIN_int32);
	double FocusTimer = 0.0;
	double Accumulator = 0.0;
	double EventFlushTimer = 0.0;

	double LastSimMs = 0.0;
	double AvgSimMs = 0.0;
	int32 SimStepsLastTick = 0;
	uint64 TickCount = 0;
	uint64 MassErrorSteps = 0;
	mutable bool bRenderResetPending = true;

	// -------- stats cache
	mutable uint64 CachedMutation = ~0ull;
	mutable int32 CachedActiveCells = 0;
	mutable int32 CachedWaterCells = 0;
	mutable int32 CachedWaterfalls = 0;
	mutable int32 CachedActiveCols = 0;
	mutable int32 CachedSleepingCols = 0;
	mutable int32 CachedSavedChunks = 0;

	// -------- events / persistence
	TArray<FExoWaterEvent> PendingEvents;
	/** Last volume sent/confirmed for cells with an active cell-delta event (client sync baseline). */
	TMap<FIntVector, float> LastEmittedVolumes;
	/**
	 * Cells that are known to have a record in the persisted delta files (loaded at startup or captured
	 * for saving). CaptureChunkDelta re-emits these cells with their *current* volume, which makes a
	 * cell that returned to baseline override its stale saved record under the manager's merge policy
	 * (the record then holds the baseline volume: a harmless "tombstone").
	 */
	mutable TMap<FIntVector, FExoWaterCellRecord> AppliedDeltas;
	bool bLoadingDeltas = false;
	bool bLoggedPendingOverflow = false;
	int32 AppliedEventCount = 0;

	// ========================================================================
	// Settings / lifecycle
	// ========================================================================
	void ApplySettingsToCore()
	{
		FTuning& T = Sim.Tuning;
		T.Dt = FMath::Clamp(static_cast<double>(Settings.FixedStepSeconds), 1.0 / 240.0, 1.0);
		T.Relaxation = FMath::Clamp(static_cast<double>(Settings.Relaxation), 0.0, 1.0);
		T.HeadEpsilonCm = FMath::Clamp(static_cast<double>(Settings.HeadEpsilonCm), 0.0, 50.0);
		T.MinFillToKeep = FMath::Clamp(static_cast<double>(Settings.MinFillToKeep), 0.0, 1.0);
		T.VelocitySmoothing = FMath::Clamp(static_cast<double>(Settings.VelocitySmoothing), 0.0, 1.0);
		T.MaxFlowSpeedCmS = FMath::Max(1.0, static_cast<double>(Settings.MaxFlowSpeedCmS));
		T.bGravity = Settings.bGravityEnabled;
		Sim.SetVerticalRange(Settings.VerticalAboveCm, Settings.VerticalBelowCm);
	}

	void SanitizeSettings()
	{
		Settings.ActiveRadiusChunks = FMath::Clamp(Settings.ActiveRadiusChunks, 0, 4);
		Settings.FixedStepSeconds = FMath::Clamp(Settings.FixedStepSeconds, 1.0f / 240.0f, 1.0f);
		Settings.MaxStepsPerTick = FMath::Clamp(Settings.MaxStepsPerTick, 1, 16);
		Settings.TickBudgetMs = FMath::Clamp(Settings.TickBudgetMs, 0.0, 100.0);
		Settings.Relaxation = FMath::Clamp(Settings.Relaxation, 0.0f, 1.0f);
		Settings.HeadEpsilonCm = FMath::Clamp(Settings.HeadEpsilonCm, 0.0f, 50.0f);
		Settings.MinFillToKeep = FMath::Clamp(Settings.MinFillToKeep, 0.0f, 1.0f);
		Settings.VelocitySmoothing = FMath::Clamp(Settings.VelocitySmoothing, 0.0f, 1.0f);
		Settings.MaxFlowSpeedCmS = FMath::Max(1.0f, Settings.MaxFlowSpeedCmS);
		Settings.SpeedScale = FMath::Clamp(Settings.SpeedScale, 0.0f, 8.0f);
		Settings.VerticalAboveCm = FMath::Clamp(Settings.VerticalAboveCm, -3200, 3200);
		Settings.VerticalBelowCm = FMath::Clamp(Settings.VerticalBelowCm, 0, 3200);
	}

	void InitializeWorld(uint32 InSeed, bool bInAuthoritative)
	{
		ShutdownWorld();
		Seed = InSeed;
		bAuthoritative = bInAuthoritative;
		Settings = FExoWaterSimSettings();
		SanitizeSettings();
		Sim = FCore();
		Sim.Host = this;
		ApplySettingsToCore();
		bWorldInitialized = true;
		bHasExplicitFocus = false;
		bFocusDirty = true;
		ActiveFocusChunk = FIntVector2(MIN_int32, MIN_int32);
		FocusCm = FVector(0.0, 0.0, 300.0);
		FocusTimer = 0.0;
		Accumulator = 0.0;
		EventFlushTimer = 0.0;
		LastSimMs = 0.0;
		AvgSimMs = 0.0;
		SimStepsLastTick = 0;
		TickCount = 0;
		MassErrorSteps = 0;
		bRenderResetPending = true;
		bLoggedPendingOverflow = false;
		AppliedEventCount = 0;
		CachedMutation = ~0ull;
		PendingEvents.Reset();
		LastEmittedVolumes.Reset();
		AppliedDeltas.Reset();
		RiverSources.Reset();
		SuppressedSourceIds.Reset();
		CachedSuppressedCount = 0;

		UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
		ChunkSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
		Manager = World ? AExoWorldManager::Find(World) : nullptr;
		if (UExoChunkSubsystem* CS = ChunkSub.Get())
		{
			if (CS->IsWorldInitialized())
			{
				const FVector Spawn = CS->FindSpawnPointCm();
				if (FMath::IsFinite(Spawn.X) && FMath::IsFinite(Spawn.Y) && FMath::IsFinite(Spawn.Z))
				{
					FocusCm = Spawn;
				}
			}
		}
		UE_LOG(LogExoWorld, Log, TEXT("Water: world initialised (seed=%u, %s)."), Seed, bAuthoritative ? TEXT("authoritative") : TEXT("client"));
		if (Owner.IsValid())
		{
			// Stage 5.2: load river source overrides for this slot (rivers.exost) and mark the feed dirty.
			ExoRiver::OnWorldInitialized(*Owner, Seed, bAuthoritative, FString());
		}
		// Stage 5.3: pick up construction blocks that already exist (loaded save / client structures);
		// later changes arrive through NotifyConstructionChanged (called by the construction subsystem).
		ConstructionMasks.Reset();
		ConstructionSerial = 0;
		CachedConstructionSerial = 0;
		CachedConstructionSolidCells = 0;
		RebuildConstructionMasksInternal();
	}

	void ShutdownWorld()
	{
		if (Owner.IsValid())
		{
			ExoRiver::OnWorldShutdown(*Owner);
		}
		bWorldInitialized = false;
		RiverSources.Reset();
		SuppressedSourceIds.Reset();
		CachedSuppressedCount = 0;
		ConstructionMasks.Reset();
		ConstructionSerial = 0;
		CachedConstructionSerial = 0;
		CachedConstructionSolidCells = 0;
		Sim.Reset();
		PendingEvents.Reset();
		LastEmittedVolumes.Reset();
		AppliedDeltas.Reset();
		Accumulator = 0.0;
		SimStepsLastTick = 0;
		ActiveFocusChunk = FIntVector2(MIN_int32, MIN_int32);
		bFocusDirty = true;
		CachedMutation = ~0ull;
	}

	void SetSimSettings(const FExoWaterSimSettings& InSettings)
	{
		const FExoWaterSimSettings Old = Settings;
		Settings = InSettings;
		SanitizeSettings();
		ApplySettingsToCore();
		if (!bWorldInitialized)
		{
			return;
		}
		if (Settings.ActiveRadiusChunks != Old.ActiveRadiusChunks)
		{
			bFocusDirty = true;
		}
		if (Settings.VerticalAboveCm != Old.VerticalAboveCm || Settings.VerticalBelowCm != Old.VerticalBelowCm)
		{
			// Vertical extents changed: drop materialised columns (deltas are preserved) and re-activate.
			Sim.DeactivateAllColumns();
			bFocusDirty = true;
			bRenderResetPending = true;
		}
		if (Settings.bGravityEnabled && !Old.bGravityEnabled)
		{
			Sim.WakeAllColumns();
		}
		if (Settings.FixedStepSeconds != Old.FixedStepSeconds || Settings.SpeedScale != Old.SpeedScale)
		{
			Accumulator = 0.0;
		}
	}

	void SetGravityEnabled(bool bEnabled)
	{
		if (Settings.bGravityEnabled == bEnabled)
		{
			return;
		}
		Settings.bGravityEnabled = bEnabled;
		ApplySettingsToCore();
		if (bEnabled && bWorldInitialized)
		{
			Sim.WakeAllColumns();
		}
	}

	void SetSpeedScale(float Scale)
	{
		Settings.SpeedScale = FMath::Clamp(Scale, 0.0f, 8.0f);
	}

	void SetFocus(const FVector& InFocusCm)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		if (!FMath::IsFinite(InFocusCm.X) || !FMath::IsFinite(InFocusCm.Y) || !FMath::IsFinite(InFocusCm.Z))
		{
			return;
		}
		FocusCm = InFocusCm;
		bHasExplicitFocus = true;
		const FIntVector2 NewChunk(FMath::FloorToInt(FocusCm.X / 3200.0), FMath::FloorToInt(FocusCm.Y / 3200.0));
		if (NewChunk != ActiveFocusChunk)
		{
			UpdateRegionFocus(true);
		}
	}

	/** Recomputes the active chunk columns when the focus chunk column (or the radius / vertical range) changed. */
	void UpdateRegionFocus(bool bForce)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		UExoChunkSubsystem* CS = ChunkSub.Get();
		if (!CS || !CS->IsWorldInitialized())
		{
			bFocusDirty = true; // chunk world not ready yet; retried from Tick
			return;
		}
		if (!bHasExplicitFocus)
		{
			const FVector Spawn = CS->FindSpawnPointCm();
			if (FMath::IsFinite(Spawn.X) && FMath::IsFinite(Spawn.Y) && FMath::IsFinite(Spawn.Z))
			{
				FocusCm = Spawn;
			}
		}
		const FIntVector2 NewChunk(FMath::FloorToInt(FocusCm.X / 3200.0), FMath::FloorToInt(FocusCm.Y / 3200.0));
		if (!bForce && NewChunk == ActiveFocusChunk)
		{
			bFocusDirty = false;
			return;
		}
		ActiveFocusChunk = NewChunk;
		bFocusDirty = false;
		Sim.UpdateActiveRegions(ActiveFocusChunk.X, ActiveFocusChunk.Y, FMath::Clamp(Settings.ActiveRadiusChunks, 0, 4));
		FocusTimer = 0.0;
	}

	// ========================================================================
	// IWaterHost — terrain + baseline hydrology
	// ========================================================================
	/**
	 * Per-column hydrology scan cache filled by QueryColumnRange (called by the core right before a
	 * column is materialised). Baseline hydrology depends only on the seed and the cell XY, so the
	 * 32x32 FExoHydroSample samples computed for the vertical-range scan are reused for every cell
	 * baseline query of that column: a 40 m deep column needs 1024 hydrology calls instead of 40k.
	 */
	struct FHydroColumnCache
	{
		FIntVector2 Col = FIntVector2(MIN_int32, MIN_int32);
		TArray<FExoHydroSample> Samples; // [ly * 32 + lx]
	};

	mutable FHydroColumnCache HydroCache;

	// ========================================================================
	// Stage 5.3 watertight construction: occupancy cache + host query
	// ========================================================================
	/**
	 * Stage 5.3 host query: 4x4x4 construction sub-voxel mask of the 1 m water cell (0 = no construction).
	 * Solid blocks (Progress > 0) are stamped with ExoWaterCore::AddBoxToConstructionMask; a cell is
	 * construction-solid when >= 32 of its 64 sub-voxels are occupied.
	 */
	uint64 QueryConstructionMask(int32_t X, int32_t Y, int32_t Z) const override
	{
		const uint64* M = ConstructionMasks.Find(FIntVector(X, Y, Z));
		return M ? *M : 0ull;
	}

	/** True when the water cell is construction-solid (>= 50 % of its 25 cm sub-voxels covered by blocks). */
	bool IsConstructionSolidCell(const FIntVector& Cell) const
	{
		const uint64* M = ConstructionMasks.Find(Cell);
		return M != nullptr && ExoWaterCore::IsConstructionSolidMask(*M);
	}

	/** Collects the world AABBs of all solid construction blocks (Progress > 0) overlapping QueryBox. */
	void CollectConstructionBlockBoxes(const FBox& QueryBox, TArray<FBox, TInlineAllocator<64>>& OutBoxes) const
	{
		OutBoxes.Reset();
		const UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
		const UExoConstructionSubsystem* Con = World ? World->GetSubsystem<UExoConstructionSubsystem>() : nullptr;
		if (!Con)
		{
			return;
		}
		const TMap<int32, TSharedPtr<FExoStructure>>& Structures = Con->GetStructures();
		if (Structures.Num() == 0)
		{
			return;
		}
		ExoBlocks::EnsureInit();
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			const FExoStructure* S = Pair.Value.Get();
			if (!S || S->Blocks.Num() == 0)
			{
				continue;
			}
			if (S->GetBoundsWorld().Intersect(QueryBox) == false)
			{
				continue;
			}
			for (const FExoBlockInstance& Block : S->Blocks)
			{
				// Solid occupancy: grey partial (1..99) and complete (100) blocks are solid; a frame at
				// Progress 0 is a walk-through ghost. Disabled blocks (bEnabled == false) are still
				// physically present -> solid.
				if (Block.Progress == 0)
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				const FBox WB = ExoStructureOps::BlockWorldBounds(*S, Block, Def);
				if (WB.IsValid && WB.Intersect(QueryBox))
				{
					OutBoxes.Add(WB);
				}
			}
		}
	}

	/** Recomputes the construction masks of all 1 m cells in [CellMin, CellMax] from the current structures. */
	void RecomputeConstructionCells(const FIntVector& CellMin, const FIntVector& CellMax)
	{
		const FBox QueryBox(FVector(CellMin.X * 100.0 - 1.0, CellMin.Y * 100.0 - 1.0, CellMin.Z * 100.0 - 1.0),
			FVector((CellMax.X + 1) * 100.0 + 1.0, (CellMax.Y + 1) * 100.0 + 1.0, (CellMax.Z + 1) * 100.0 + 1.0));
		TArray<FBox, TInlineAllocator<64>> BlockBoxes;
		CollectConstructionBlockBoxes(QueryBox, BlockBoxes);
		for (int32 Z = CellMin.Z; Z <= CellMax.Z; ++Z)
		{
			for (int32 Y = CellMin.Y; Y <= CellMax.Y; ++Y)
			{
				for (int32 X = CellMin.X; X <= CellMax.X; ++X)
				{
					uint64 Mask = 0ull;
					if (BlockBoxes.Num() > 0)
					{
						const double CX0 = X * 100.0, CY0 = Y * 100.0, CZ0 = Z * 100.0;
						for (const FBox& B : BlockBoxes)
						{
							// Sub-voxel centres span [cell + 12.5, cell + 87.5]; 0.5 cm tolerance.
							if (B.Max.X < CX0 + 12.0 || B.Min.X > CX0 + 88.0 || B.Max.Y < CY0 + 12.0 || B.Min.Y > CY0 + 88.0 || B.Max.Z < CZ0 + 12.0 || B.Min.Z > CZ0 + 88.0)
							{
								continue;
							}
							Mask = ExoWaterCore::AddBoxToConstructionMask(X, Y, Z, B.Min.X, B.Min.Y, B.Min.Z, B.Max.X, B.Max.Y, B.Max.Z, Mask);
						}
					}
					const FIntVector Key(X, Y, Z);
					if (Mask != 0ull)
					{
						ConstructionMasks.Add(Key, Mask);
					}
					else
					{
						ConstructionMasks.Remove(Key);
					}
				}
			}
		}
	}

	/** Recomputes + invalidates [CellMin, CellMax] in chunks of at most 64 cells per axis (each chunk + 1 cell ring). */
	void ApplyConstructionCellRange(const FIntVector& CellMin, const FIntVector& CellMax)
	{
		if (CellMin.X > CellMax.X || CellMin.Y > CellMax.Y || CellMin.Z > CellMax.Z)
		{
			return;
		}
		const int32 Chunk = 64;
		for (int32 Z0 = CellMin.Z; Z0 <= CellMax.Z; Z0 += Chunk)
		{
			for (int32 Y0 = CellMin.Y; Y0 <= CellMax.Y; Y0 += Chunk)
			{
				for (int32 X0 = CellMin.X; X0 <= CellMax.X; X0 += Chunk)
				{
					const FIntVector Lo(X0, Y0, Z0);
					const FIntVector Hi(FMath::Min(CellMax.X, X0 + Chunk - 1), FMath::Min(CellMax.Y, Y0 + Chunk - 1), FMath::Min(CellMax.Z, Z0 + Chunk - 1));
					RecomputeConstructionCells(Lo, Hi);
					Sim.OnConstructionChanged(Lo.X - 1, Lo.Y - 1, Lo.Z - 1, Hi.X + 1, Hi.Y + 1, Hi.Z + 1);
				}
			}
		}
		CachedMutation = ~0ull;
	}

	/** Full rebuild of the occupancy cache from all current construction structures + core invalidation. */
	void RebuildConstructionMasksInternal()
	{
		FIntVector OldMin(0, 0, 0), OldMax(0, 0, 0);
		bool bHadOld = false;
		for (const TPair<FIntVector, uint64>& Pair : ConstructionMasks)
		{
			if (!bHadOld)
			{
				OldMin = OldMax = Pair.Key;
				bHadOld = true;
			}
			else
			{
				OldMin.X = FMath::Min(OldMin.X, Pair.Key.X); OldMin.Y = FMath::Min(OldMin.Y, Pair.Key.Y); OldMin.Z = FMath::Min(OldMin.Z, Pair.Key.Z);
				OldMax.X = FMath::Max(OldMax.X, Pair.Key.X); OldMax.Y = FMath::Max(OldMax.Y, Pair.Key.Y); OldMax.Z = FMath::Max(OldMax.Z, Pair.Key.Z);
			}
		}
		ConstructionMasks.Reset();
		++ConstructionSerial;
		const UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
		const UExoConstructionSubsystem* Con = World ? World->GetSubsystem<UExoConstructionSubsystem>() : nullptr;
		if (Con)
		{
			// Per-structure extents (not one global union) so scattered structures do not force a
			// huge sweep; overlapping structure boxes are simply recomputed (the per-cell mask is the
			// union of all blocks overlapping that cell, so recomputation is idempotent).
			for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
			{
				const FExoStructure* S = Pair.Value.Get();
				if (!S || S->Blocks.Num() == 0)
				{
					continue;
				}
				const FBox Bounds = S->GetBoundsWorld();
				if (!Bounds.IsValid)
				{
					continue;
				}
				const FIntVector CellMin(
					FMath::FloorToInt((Bounds.Min.X - 1.0) / 100.0), FMath::FloorToInt((Bounds.Min.Y - 1.0) / 100.0), FMath::FloorToInt((Bounds.Min.Z - 1.0) / 100.0));
				const FIntVector CellMax(
					FMath::FloorToInt((Bounds.Max.X + 1.0) / 100.0), FMath::FloorToInt((Bounds.Max.Y + 1.0) / 100.0), FMath::FloorToInt((Bounds.Max.Z + 1.0) / 100.0));
				ApplyConstructionCellRange(CellMin, CellMax);
			}
		}
		if (bHadOld)
		{
			// Cells that had masks before but are outside the new range (structures removed) must be re-read too.
			Sim.OnConstructionChanged(OldMin.X - 1, OldMin.Y - 1, OldMin.Z - 1, OldMax.X + 1, OldMax.Y + 1, OldMax.Z + 1);
		}
		CachedMutation = ~0ull;
	}

	/** Stage 5.3: NotifyConstructionChanged(WorldBoxCm) implementation (chunked, cheap for single blocks). */
	void NotifyConstructionChangedImpl(const FBox& WorldBoxCm)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		if (!WorldBoxCm.IsValid)
		{
			RebuildConstructionMasksInternal();
			return;
		}
		// 2 m margin around the reported box: catches blocks on cell borders and covers the 1-cell ring
		// whose faces can change.
		const FBox QueryBox = WorldBoxCm.ExpandBy(200.0);
		const FIntVector CellMin(FMath::FloorToInt((QueryBox.Min.X - 0.5) / 100.0), FMath::FloorToInt((QueryBox.Min.Y - 0.5) / 100.0), FMath::FloorToInt((QueryBox.Min.Z - 0.5) / 100.0));
		const FIntVector CellMax(FMath::FloorToInt((QueryBox.Max.X + 0.5) / 100.0), FMath::FloorToInt((QueryBox.Max.Y + 0.5) / 100.0), FMath::FloorToInt((QueryBox.Max.Z + 0.5) / 100.0));
		const int32 OldMaskCells = ConstructionMasks.Num();
		++ConstructionSerial;
		ApplyConstructionCellRange(CellMin, CellMax);
		UE_LOG(LogExoWorld, Verbose, TEXT("Water: construction changed in box (%.0f,%.0f,%.0f)-(%.0f,%.0f,%.0f) -> cells (%d,%d,%d)-(%d,%d,%d); mask cells %d -> %d, serial %u."),
			WorldBoxCm.Min.X, WorldBoxCm.Min.Y, WorldBoxCm.Min.Z, WorldBoxCm.Max.X, WorldBoxCm.Max.Y, WorldBoxCm.Max.Z,
			CellMin.X, CellMin.Y, CellMin.Z, CellMax.X, CellMax.Y, CellMax.Z, OldMaskCells, ConstructionMasks.Num(), ConstructionSerial);
	}

	/** Stage 5.2: true when the cell belongs to a flowing body whose dominant headwater source is suppressed. */
	bool IsFlowSourceSuppressed(uint8 BodyType, int32 SourceId) const
	{
		return SourceId != 0 && SuppressedSourceIds.Num() > 0 && SuppressedSourceIds.Contains(SourceId)
			&& (BodyType == 1 || BodyType == 2 || BodyType == 4);
	}

	FCellTerrain QueryTerrain(int32_t X, int32_t Y, int32_t Z) const override
	{
		FCellTerrain T;
		const FIntVector Cell(X, Y, Z);
		UExoChunkSubsystem* CS = ChunkSub.Get();
		float Sdf = 0.0f;
		if (CS && CS->IsWorldInitialized() && CS->SampleLoadedSdfCm(ExoWater::CellCenterCm(Cell), Sdf))
		{
			T.bLoaded = true;
			T.bSolid = Sdf < 0.0f;
		}
		else
		{
			// Unloaded chunk: treat as solid until OnChunkReady re-evaluates the cell.
			T.bLoaded = false;
			T.bSolid = true;
		}
		if (!T.bSolid)
		{
			const int32_t CX = ExoWaterCore::FloorDiv32(X);
			const int32_t CY = ExoWaterCore::FloorDiv32(Y);
			const int32_t Lx = X - CX * 32;
			const int32_t Ly = Y - CY * 32;
			if (HydroCache.Col.X == CX && HydroCache.Col.Y == CY && HydroCache.Samples.Num() == 1024)
			{
				const FExoHydroSample& S = HydroCache.Samples[Ly * 32 + Lx];
				double Fill = 0.0;
				if (S.Type != EExoWaterBody::None)
				{
					Fill = FMath::Clamp((static_cast<double>(S.SurfaceZcm) - static_cast<double>(Z) * 100.0) / 100.0, 0.0, 1.0);
				}
				T.BaselineVolCm3 = Fill * CellVolume;
				T.BodyType = static_cast<uint8>(S.Type);
				T.RegionId = S.RegionId;
				if (IsFlowSourceSuppressed(T.BodyType, S.SourceId))
				{
					T.BaselineVolCm3 = 0.0; // suppressed baseline river source: the reach drains
				}
			}
			else
			{
				FExoHydroSample Sample;
				const float Fill = ExoHydrology::GetBaselineFill(Seed, Cell, &Sample);
				T.BaselineVolCm3 = FMath::Clamp(static_cast<double>(Fill), 0.0, 1.0) * CellVolume;
				T.BodyType = static_cast<uint8>(Sample.Type);
				T.RegionId = Sample.RegionId;
				if (IsFlowSourceSuppressed(T.BodyType, Sample.SourceId))
				{
					T.BaselineVolCm3 = 0.0;
				}
			}
			// Stage 5.3: watertight construction. A construction-solid cell (>= 50 % covered by placed
			// blocks) holds no baseline water; partial blocks (< 50 %) leave the cell's water capacity.
			if (T.BaselineVolCm3 > 0.0 && IsConstructionSolidCell(Cell))
			{
				T.BaselineVolCm3 = 0.0;
			}
		}
		return T;
	}

	double QueryBaselineVolCm3(int32_t X, int32_t Y, int32_t Z) const override
	{
		if (IsConstructionSolidCell(FIntVector(X, Y, Z)))
		{
			return 0.0; // construction wall: no reservoir water inside / behind it
		}
		const int32_t CX = ExoWaterCore::FloorDiv32(X);
		const int32_t CY = ExoWaterCore::FloorDiv32(Y);
		if (HydroCache.Col.X == CX && HydroCache.Col.Y == CY && HydroCache.Samples.Num() == 1024)
		{
			const FExoHydroSample& S = HydroCache.Samples[(Y - CY * 32) * 32 + (X - CX * 32)];
			if (S.Type == EExoWaterBody::None || IsFlowSourceSuppressed(static_cast<uint8>(S.Type), S.SourceId))
			{
				return 0.0;
			}
			const double Fill = FMath::Clamp((static_cast<double>(S.SurfaceZcm) - static_cast<double>(Z) * 100.0) / 100.0, 0.0, 1.0);
			return Fill * CellVolume;
		}
		{
			const FExoHydroSample S = ExoHydrology::GetCellSample(Seed, FIntVector(X, Y, Z));
			if (S.Type == EExoWaterBody::None || IsFlowSourceSuppressed(static_cast<uint8>(S.Type), S.SourceId))
			{
				return 0.0;
			}
			const double Fill = FMath::Clamp((static_cast<double>(S.SurfaceZcm) - static_cast<double>(Z) * 100.0) / 100.0, 0.0, 1.0);
			return Fill * CellVolume;
		}
	}

	/** Stage 5.2: outside cell is a flow cell of a suppressed baseline river (drain, not a wall). */
	bool IsSuppressedFlowCell(int32_t X, int32_t Y, int32_t Z) const override
	{
		if (SuppressedSourceIds.Num() == 0)
		{
			return false;
		}
		const FExoHydroSample S = ExoHydrology::GetCellSample(Seed, FIntVector(X, Y, Z));
		return IsFlowSourceSuppressed(static_cast<uint8>(S.Type), S.SourceId);
	}

	/** Stage 5.2: column belongs to a flowing river whose dominant baseline source is suppressed. */
	bool IsCellBaselineSuppressed(int32_t X, int32_t Y, int32_t Z) const override
	{
		if (SuppressedSourceIds.Num() == 0)
		{
			return false;
		}
		const FExoHydroSample S = ExoHydrology::GetCellSample(Seed, FIntVector(X, Y, Z));
		return IsFlowSourceSuppressed(static_cast<uint8>(S.Type), S.SourceId);
	}

	/** Stage 5.2: bank crest = carved ground elevation of the cell column + BankFreeboardCm (core adds the freeboard). */
	double QueryGroundHeightCm(int32_t X, int32_t Y) const override
	{
		return static_cast<double>(ExoHydrology::GetCarvedGroundHeightCm(Seed, static_cast<float>(X) * 100.0f + 50.0f, static_cast<float>(Y) * 100.0f + 50.0f));
	}

	/** Stage 5.2: replace the active source feed + suppressed baseline source ids. */
	void SetRiverSimState(const TArray<FExoRiverInflowSource>& InSources, const TArray<int32>& InSuppressedSourceIds)
	{
		RiverSources = InSources;
		TSet<int32> NewSuppressed;
		for (const int32 Id : InSuppressedSourceIds)
		{
			if (Id != 0)
			{
				NewSuppressed.Add(Id);
			}
		}
		bool bSuppChanged = NewSuppressed.Num() != SuppressedSourceIds.Num();
		if (!bSuppChanged)
		{
			for (const int32 Id : NewSuppressed)
			{
				if (!SuppressedSourceIds.Contains(Id))
				{
					bSuppChanged = true;
					break;
				}
			}
		}
		SuppressedSourceIds = MoveTemp(NewSuppressed);
		CachedSuppressedCount = SuppressedSourceIds.Num();
		std::vector<ExoWaterCore::FSource> CoreSources;
		CoreSources.reserve(RiverSources.Num());
		for (const FExoRiverInflowSource& S : RiverSources)
		{
			if (!(S.PowerM3s > 0.0f) || !FMath::IsFinite(S.MaxHeadCm))
			{
				continue;
			}
			ExoWaterCore::FSource C;
			C.X = S.Cell.X;
			C.Y = S.Cell.Y;
			C.Z = S.Cell.Z;
			C.PowerM3s = S.PowerM3s;
			C.MaxHeadCm = S.MaxHeadCm;
			C.BaseSurfaceZcm = S.BaseSurfaceZcm;
			C.SourceId = S.SourceId;
			C.bBaseline = S.bBaseline;
			CoreSources.push_back(C);
		}
		Sim.SetSources(CoreSources);
		if (bSuppChanged && bWorldInitialized)
		{
			// Suppressed/restored river source: baseline of its flow cells changed. Refresh live cells
			// (keeps existing volumes: suppressed reaches drain, restored reaches refill).
			Sim.RefreshBaselines();
		}
		CachedMutation = ~0ull;
	}

	ExoWaterCore::FColumnRange QueryColumnRange(double CentreXCm, double CentreYCm) const override
	{
		const int32_t ColX = FMath::FloorToInt(CentreXCm / 3200.0);
		const int32_t ColY = FMath::FloorToInt(CentreYCm / 3200.0);
		HydroCache.Col = FIntVector2(ColX, ColY);
		HydroCache.Samples.SetNumUninitialized(1024);

		bool bHasWater = false;
		double MaxSurfaceZ = -1.0e30;
		double MinBedZ = 1.0e30;
		// Scan every 1 m cell column of this 32 m column (baseline hydrology is per XY column).
		for (int32 Ly = 0; Ly < 32; ++Ly)
		{
			const float YCm = static_cast<float>(ColY * 32 + Ly) * 100.0f + 50.0f;
			for (int32 Lx = 0; Lx < 32; ++Lx)
			{
				const float XCm = static_cast<float>(ColX * 32 + Lx) * 100.0f + 50.0f;
				const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, XCm, YCm);
				HydroCache.Samples[Ly * 32 + Lx] = S;
				if (S.Type == EExoWaterBody::None || !FMath::IsFinite(S.SurfaceZcm))
				{
					continue;
				}
				const double Surface = static_cast<double>(S.SurfaceZcm);
				double Depth = static_cast<double>(S.DepthCm);
				if (FMath::IsFinite(S.BedZcm))
				{
					Depth = FMath::Max(Depth, Surface - static_cast<double>(S.BedZcm));
				}
				Depth = FMath::Clamp(Depth, 0.0, 1.0e6);
				const double Bed = Surface - Depth;
				bHasWater = true;
				MaxSurfaceZ = FMath::Max(MaxSurfaceZ, Surface);
				MinBedZ = FMath::Min(MinBedZ, Bed);
			}
		}

		double TerrainHeightCm = 0.0;
		if (UExoChunkSubsystem* CS = ChunkSub.Get())
		{
			if (CS->IsWorldInitialized())
			{
				TerrainHeightCm = static_cast<double>(CS->GetTerrainHeightCm(static_cast<float>(CentreXCm), static_cast<float>(CentreYCm)));
			}
		}
		// Union of the terrain range [H - Below, H + Above] with the full baseline water interval
		// (surface + margin above, bed - margin below, water depth capped at WaterDepthCapCm).
		return ExoWaterCore::ComputeColumnRange(TerrainHeightCm, Settings.VerticalAboveCm, Settings.VerticalBelowCm, bHasWater, MaxSurfaceZ, MinBedZ);
	}

	// ========================================================================
	// Tick
	// ========================================================================
	void Tick(float DeltaSeconds)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		++TickCount;
		const double StartSeconds = FPlatformTime::Seconds();

		FocusTimer += DeltaSeconds;
		if (bFocusDirty)
		{
			UpdateRegionFocus(true);
		}
		else if (FocusTimer >= 0.3)
		{
			FocusTimer = 0.0;
			UpdateRegionFocus(false);
		}

		// Stage 5.2/5.3: refresh the active river source feed when the focus chunk changed (cheap when
		// unchanged). Runs on the authority and on clients (replicated source mirror).
		if (Owner.IsValid())
		{
			ExoRiver::OnWaterTick(*Owner);
		}

		// Incremental activation: at most one 32 m column (about 11k cells) per tick bounds the hitch.
		if (!Sim.PendingColumns.empty())
		{
			Sim.FlushPendingActivations(1);
		}

		const double FixedStep = FMath::Clamp(static_cast<double>(Settings.FixedStepSeconds), 1.0 / 240.0, 1.0);
		const double Speed = FMath::Clamp(static_cast<double>(Settings.SpeedScale), 0.0, 8.0);
		const double ClampedDelta = FMath::Clamp(static_cast<double>(DeltaSeconds), 0.0, 0.25);
		const int32 MaxSteps = FMath::Clamp(Settings.MaxStepsPerTick, 1, 16);
		const double MaxAccum = FixedStep * static_cast<double>(MaxSteps);
		Accumulator = FMath::Min(Accumulator + ClampedDelta * Speed, MaxAccum);
		const double BudgetMs = FMath::Max(0.0, static_cast<double>(Settings.TickBudgetMs));

		int32 StepsDone = 0;
		while (Accumulator >= FixedStep - 1e-9 && StepsDone < MaxSteps)
		{
			// Always allow the first step of a tick so slow machines still make progress; further
			// steps only while the wall-clock budget lasts. The budget never influences the physics
			// state itself (only how many fixed steps run this tick).
			if (StepsDone > 0 && (FPlatformTime::Seconds() - StartSeconds) * 1000.0 >= BudgetMs)
			{
				break;
			}
			if (Sim.IsIdle())
			{
				Accumulator = 0.0;
				break;
			}
			Sim.Step();
			Accumulator -= FixedStep;
			++StepsDone;
			if (FMath::Abs(Sim.Ledger.GetError()) > 100.0)
			{
				++MassErrorSteps;
			}
		}
		SimStepsLastTick = StepsDone;
		LastSimMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		AvgSimMs = (AvgSimMs <= 0.0) ? LastSimMs : (AvgSimMs * 0.9 + LastSimMs * 0.1);

		// Coalesced cell-delta events at most every 0.25 s (server only).
		EventFlushTimer += DeltaSeconds;
		if (EventFlushTimer >= 0.25)
		{
			EventFlushTimer = 0.0;
			if (bAuthoritative)
			{
				FlushCellEvents();
			}
			else
			{
				Sim.PendingEventCells.clear(); // clients never emit events
			}
		}
	}

	void ForceSimulateSteps(int32 Steps)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		if (bFocusDirty)
		{
			UpdateRegionFocus(true);
		}
		if (Owner.IsValid())
		{
			ExoRiver::OnForceSimulate(*Owner);
		}
		Sim.FlushAllPendingActivations();
		const int32 Count = FMath::Clamp(Steps, 0, 100000);
		const double T0 = FPlatformTime::Seconds();
		int32 Done = 0;
		for (int32 i = 0; i < Count; ++i)
		{
			Sim.Step();
			++Done;
			if (FMath::Abs(Sim.Ledger.GetError()) > 100.0)
			{
				++MassErrorSteps;
			}
		}
		SimStepsLastTick = Done;
		LastSimMs = (FPlatformTime::Seconds() - T0) * 1000.0;
		AvgSimMs = (AvgSimMs <= 0.0) ? LastSimMs : (AvgSimMs * 0.9 + LastSimMs * 0.1);
		Accumulator = 0.0;
		if (bAuthoritative)
		{
			FlushCellEvents();
		}
		else
		{
			Sim.PendingEventCells.clear();
		}
	}

	// ========================================================================
	// Events
	// ========================================================================
	void QueueEvent(const FExoWaterEvent& Event)
	{
		if (!bAuthoritative)
		{
			return;
		}
		if (PendingEvents.Num() >= MaxPendingEvents)
		{
			if (!bLoggedPendingOverflow)
			{
				bLoggedPendingOverflow = true;
				UE_LOG(LogExoWorld, Warning, TEXT("Water: pending event queue reached %d entries; dropping new events until drained."), MaxPendingEvents);
			}
			return;
		}
		PendingEvents.Add(Event);
	}

	/** Emits coalesced WaterCellsDelta events for cells whose volume differs from baseline beyond the threshold. */
	void FlushCellEvents()
	{
		if (!bAuthoritative || Sim.PendingEventCells.empty())
		{
			Sim.PendingEventCells.clear();
			return;
		}
		std::vector<FCellKey> Keys(Sim.PendingEventCells.begin(), Sim.PendingEventCells.end());
		Sim.PendingEventCells.clear();
		std::sort(Keys.begin(), Keys.end());
		const float Threshold = static_cast<float>(Sim.Tuning.EventCellThresholdCm3);
		for (const FCellKey& K : Keys)
		{
			const FIntVector Cell(K.X, K.Y, K.Z);
			double Cur = 0.0;
			double Base = 0.0;
			const int32_t ci = Sim.FindActiveCell(K.X, K.Y, K.Z);
			if (ci >= 0)
			{
				const FCell& C = Sim.Cells[ci];
				const bool bBlocked = (C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier)) != 0;
				Cur = bBlocked ? 0.0 : C.Volume;
				Base = bBlocked ? 0.0 : static_cast<double>(C.BaseVol);
			}
			else
			{
				if (Sim.Barriers.find(K) != Sim.Barriers.end())
				{
					Base = 0.0;
					Cur = 0.0;
				}
				else
				{
					Base = QueryBaselineVolCm3(K.X, K.Y, K.Z);
					const auto It = Sim.DeltaVolumes.find(K);
					Cur = (It != Sim.DeltaVolumes.end()) ? It->second : Base;
				}
			}
			const float CurF = static_cast<float>(FMath::Clamp(Cur, 0.0, CellVolume));
			const float BaseF = static_cast<float>(FMath::Clamp(Base, 0.0, CellVolume));
			const float DevNow = FMath::Abs(CurF - BaseF);
			const float* Last = LastEmittedVolumes.Find(Cell);
			bool bEmit = false;
			float EmitVol = CurF;
			bool bDeactivate = false;
			if (!Last)
			{
				if (DevNow > Threshold)
				{
					bEmit = true;
					EmitVol = CurF;
				}
			}
			else
			{
				if (FMath::Abs(CurF - *Last) > Threshold)
				{
					if (DevNow > Threshold)
					{
						bEmit = true;
						EmitVol = CurF;
					}
					else
					{
						// Returned to baseline: snap the client cell exactly to baseline and stop tracking.
						bEmit = true;
						EmitVol = BaseF;
						bDeactivate = true;
					}
				}
				else if (DevNow <= 1.0f)
				{
					bDeactivate = true; // drift within the threshold: client is already (nearly) at baseline
				}
			}
			if (bEmit)
			{
				FExoWaterEvent E;
				E.Type = static_cast<uint8>(EExoWaterEventType::WaterCellsDelta);
				E.Cell = Cell;
				E.VolumeCm3 = EmitVol;
				E.Value = 0.0f;
				QueueEvent(E);
			}
			if (bDeactivate)
			{
				LastEmittedVolumes.Remove(Cell);
			}
			else if (bEmit)
			{
				LastEmittedVolumes.Add(Cell, EmitVol);
			}
		}
	}

	void DrainPendingEvents(TArray<FExoWaterEvent>& OutEvents)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		// Cell-delta events are coalesced and only flushed by the 0.25 s timer in Tick (or by
		// ForceSimulateSteps / barrier edits), so draining every tick does not flood the journal.
		OutEvents.Append(PendingEvents);
		PendingEvents.Reset();
		bLoggedPendingOverflow = false;
	}

	// ========================================================================
	// Edits
	// ========================================================================
	float InjectWater(const FVector& WorldPosCm, float RadiusCm, float VolumeCm3)
	{
		if (!bWorldInitialized || !FMath::IsFinite(WorldPosCm.X) || !FMath::IsFinite(WorldPosCm.Y) || !FMath::IsFinite(WorldPosCm.Z))
		{
			return 0.0f;
		}
		if (!FMath::IsFinite(VolumeCm3) || VolumeCm3 <= 0.0f || !FMath::IsFinite(RadiusCm) || RadiusCm <= 0.0f)
		{
			return 0.0f;
		}
		return static_cast<float>(Sim.InjectWater(WorldPosCm.X, WorldPosCm.Y, WorldPosCm.Z, static_cast<double>(RadiusCm), static_cast<double>(VolumeCm3)));
	}

	float DrainWater(const FVector& WorldPosCm, float RadiusCm)
	{
		if (!bWorldInitialized || !FMath::IsFinite(WorldPosCm.X) || !FMath::IsFinite(WorldPosCm.Y) || !FMath::IsFinite(WorldPosCm.Z))
		{
			return 0.0f;
		}
		if (!FMath::IsFinite(RadiusCm) || RadiusCm <= 0.0f)
		{
			return 0.0f;
		}
		return static_cast<float>(Sim.DrainWater(WorldPosCm.X, WorldPosCm.Y, WorldPosCm.Z, static_cast<double>(RadiusCm)));
	}

	int32 AddBarrier(const FVector& WorldPosCm, float RadiusCm, uint8 Kind)
	{
		if (!bWorldInitialized || !FMath::IsFinite(WorldPosCm.X) || !FMath::IsFinite(WorldPosCm.Y) || !FMath::IsFinite(WorldPosCm.Z))
		{
			return 0;
		}
		if (!FMath::IsFinite(RadiusCm) || RadiusCm <= 0.0f)
		{
			return 0;
		}
		std::vector<FCellKey> Changed;
		const int32 Count = Sim.AddBarriers(WorldPosCm.X, WorldPosCm.Y, WorldPosCm.Z, static_cast<double>(RadiusCm), Kind, Changed);
		if (Count <= 0)
		{
			return 0;
		}
		if (bAuthoritative)
		{
			for (const FCellKey& K : Changed)
			{
				FExoWaterEvent E;
				E.Type = static_cast<uint8>(EExoWaterEventType::WaterBarrierDelta);
				E.Cell = CoreToInt(K);
				E.Cause = Kind;
				E.Value = 1.0f;
				QueueEvent(E);
			}
			FExoWaterEvent Dam;
			Dam.Type = static_cast<uint8>(EExoWaterEventType::WaterDamCreated);
			Dam.Cell = ExoWater::WorldToCell(WorldPosCm);
			Dam.Value = RadiusCm;
			Dam.Cause = Kind;
			QueueEvent(Dam);
			FlushCellEvents();
		}
		return Count;
	}

	int32 RemoveBarrier(const FVector& WorldPosCm, float RadiusCm)
	{
		if (!bWorldInitialized || !FMath::IsFinite(WorldPosCm.X) || !FMath::IsFinite(WorldPosCm.Y) || !FMath::IsFinite(WorldPosCm.Z))
		{
			return 0;
		}
		if (!FMath::IsFinite(RadiusCm) || RadiusCm <= 0.0f)
		{
			return 0;
		}
		std::vector<FCellKey> Changed;
		const int32 Count = Sim.RemoveBarriers(WorldPosCm.X, WorldPosCm.Y, WorldPosCm.Z, static_cast<double>(RadiusCm), Changed);
		if (Count <= 0)
		{
			return 0;
		}
		if (bAuthoritative)
		{
			for (const FCellKey& K : Changed)
			{
				FExoWaterEvent E;
				E.Type = static_cast<uint8>(EExoWaterEventType::WaterBarrierDelta);
				E.Cell = CoreToInt(K);
				E.Cause = 0;
				E.Value = 0.0f;
				QueueEvent(E);
			}
			FExoWaterEvent Dam;
			Dam.Type = static_cast<uint8>(EExoWaterEventType::WaterDamDestroyed);
			Dam.Cell = ExoWater::WorldToCell(WorldPosCm);
			Dam.Value = RadiusCm;
			QueueEvent(Dam);
			FlushCellEvents();
		}
		return Count;
	}

	// ========================================================================
	// Terrain coupling
	// ========================================================================
	void OnChunkReady(const FIntVector& ChunkCoord)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		Sim.OnChunkReady(ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
	}

	void ApplyTerrainOp(const FExoDigOp& Op)
	{
		FVector MinCm = FVector::ZeroVector;
		FVector MaxCm = FVector::ZeroVector;
		FExoVoxelOps::GetDigBoundsCm(Op, MinCm, MaxCm);
		const double MarginCm = 100.0; // one cell around the carved shape
		const FIntVector MinCell = ExoWater::WorldToCell(MinCm - FVector(MarginCm, MarginCm, MarginCm));
		const FIntVector MaxCell = ExoWater::WorldToCell(MaxCm + FVector(MarginCm, MarginCm, MarginCm));
		// Defensive clamp: tool/collapse ops are small, never iterate a runaway AABB.
		const int32 SpanX = FMath::Min(MaxCell.X - MinCell.X + 1, 64);
		const int32 SpanY = FMath::Min(MaxCell.Y - MinCell.Y + 1, 64);
		const int32 SpanZ = FMath::Min(MaxCell.Z - MinCell.Z + 1, 64);
		for (int32 dz = 0; dz < SpanZ; ++dz)
		{
			for (int32 dy = 0; dy < SpanY; ++dy)
			{
				for (int32 dx = 0; dx < SpanX; ++dx)
				{
					const FIntVector Cell(MinCell.X + dx, MinCell.Y + dy, MinCell.Z + dz);
					if (!Sim.FindColumn(FloorDivChunk32(Cell.X), FloorDivChunk32(Cell.Y)))
					{
						continue; // no live state outside active columns
					}
					// Signed distance is positive inside the carved volume; only cells within one
					// metre of the shape can have changed solidity or become hydraulic neighbours.
					const float Sd = FExoVoxelOps::DigShapeSignedDistanceCm(ExoWater::CellCenterCm(Cell), Op);
					if (Sd < -static_cast<float>(MarginCm))
					{
						continue;
					}
					const FCellKey K = IntToCore(Cell);
					Sim.ReevaluateCellKey(K);
					Sim.TouchCellKey(K);
				}
			}
		}
	}

	void OnTerrainEdited(const TArray<FExoDigOp>& Ops)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		for (const FExoDigOp& Op : Ops)
		{
			ApplyTerrainOp(Op);
		}
	}

	void OnTerrainEditedAuthoritative(const TArray<FExoDigOp>& Ops)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		OnTerrainEdited(Ops);
		if (bAuthoritative)
		{
			for (const FExoDigOp& Op : Ops)
			{
				FExoWaterEvent E;
				E.Type = static_cast<uint8>(EExoWaterEventType::WaterTerrainChanged);
				E.Cell = ExoWater::WorldToCell(Op.Center);
				E.Value = Op.RadiusCm;
				QueueEvent(E);
			}
		}
	}

	void TouchCell(const FIntVector& Cell)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		Sim.TouchCellKey(IntToCore(Cell));
	}

	// ========================================================================
	// Queries
	// ========================================================================
	FExoWaterQueryResult QueryBaselineAt(const FVector& P, const FIntVector& Cell) const
	{
		FExoWaterQueryResult R;
		const FVector Center = ExoWater::CellCenterCm(Cell);
		const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, static_cast<float>(Center.X), static_cast<float>(Center.Y));
		if (S.Type == EExoWaterBody::None)
		{
			return R;
		}
		const double SurfaceZ = static_cast<double>(S.SurfaceZcm);
		const double BedZ = FMath::Min(static_cast<double>(S.BedZcm), SurfaceZ);
		R.WaterSurfaceZcm = static_cast<float>(SurfaceZ);
		R.ColumnDepthCm = static_cast<float>(FMath::Max(0.0, SurfaceZ - BedZ));
		R.SubmersionCm = static_cast<float>(SurfaceZ - P.Z);
		R.bInWater = (P.Z <= SurfaceZ + 1e-3) && (P.Z >= BedZ - 1e-3);
		R.BodyType = static_cast<uint8>(S.Type);
		R.RegionId = S.RegionId;
		R.bWaterfall = (S.Type == EExoWaterBody::Waterfall);
		if (P.Z >= BedZ - 1e-3)
		{
			R.Velocity = FVector(static_cast<double>(S.FlowDir.X) * S.FlowSpeedCmS, static_cast<double>(S.FlowDir.Y) * S.FlowSpeedCmS, 0.0);
			R.FlowSpeedCmS = S.FlowSpeedCmS;
		}
		return R;
	}

	FExoWaterQueryResult QueryWaterAt(const FVector& P) const
	{
		FExoWaterQueryResult R;
		if (!bWorldInitialized || !FMath::IsFinite(P.X) || !FMath::IsFinite(P.Y) || !FMath::IsFinite(P.Z))
		{
			return R;
		}
		const FIntVector Cell = ExoWater::WorldToCell(P);
		const FColumnWater CW = Sim.GetColumnWater(Cell.X, Cell.Y);
		if (CW.bActiveColumn)
		{
			if (!CW.bHasWater)
			{
				return R; // active column is dry: simulated truth, no baseline fallback
			}
			R.WaterSurfaceZcm = static_cast<float>(CW.SurfaceZ);
			R.ColumnDepthCm = static_cast<float>(FMath::Max(0.0, CW.SurfaceZ - CW.BedZ));
			R.SubmersionCm = static_cast<float>(CW.SurfaceZ - P.Z);
			R.bInWater = (P.Z <= CW.SurfaceZ + 1e-3) && (P.Z >= CW.BedZ - 1e-3);
			const FCell& Top = Sim.Cells[CW.SurfaceCell];
			R.BodyType = Top.BodyType;
			R.RegionId = Top.RegionId;
			R.bWaterfall = (Top.Flags & ExoWaterCore::CF_Waterfall) != 0;
			// Velocity: the water cell containing P, otherwise the top water cell of the column when
			// P is at or above the bed (so floating bodies still feel the current).
			const int32_t AtIdx = Sim.FindActiveCell(Cell.X, Cell.Y, Cell.Z);
			const FCell* VelCell = nullptr;
			if (AtIdx >= 0)
			{
				const FCell& C = Sim.Cells[AtIdx];
				if ((C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier)) == 0 && C.Volume > 0.0)
				{
					VelCell = &C;
					if (C.Flags & ExoWaterCore::CF_Waterfall)
					{
						R.bWaterfall = true;
					}
					if (R.BodyType == 0)
					{
						R.BodyType = C.BodyType;
						R.RegionId = C.RegionId;
					}
				}
			}
			if (!VelCell && P.Z >= CW.BedZ - 1e-3)
			{
				VelCell = &Top;
			}
			if (VelCell)
			{
				R.Velocity = FVector(VelCell->Vel[0], VelCell->Vel[1], VelCell->Vel[2]);
				R.FlowSpeedCmS = static_cast<float>(R.Velocity.Size());
			}
			return R;
		}
		return QueryBaselineAt(P, Cell);
	}

	float GetWaterDepthAt(const FVector& WorldPosCm) const
	{
		const FExoWaterQueryResult Q = QueryWaterAt(WorldPosCm);
		return Q.bInWater ? Q.ColumnDepthCm : 0.0f;
	}

	bool GetColumnSurface(float XCm, float YCm, float& OutSurfaceZcm, uint8& OutBodyType, float& OutSpeedCmS) const
	{
		OutSurfaceZcm = 0.0f;
		OutBodyType = 0;
		OutSpeedCmS = 0.0f;
		if (!bWorldInitialized || !FMath::IsFinite(XCm) || !FMath::IsFinite(YCm))
		{
			return false;
		}
		const int32 CellX = FMath::FloorToInt(XCm / 100.0f);
		const int32 CellY = FMath::FloorToInt(YCm / 100.0f);
		const FColumnWater CW = Sim.GetColumnWater(CellX, CellY);
		if (CW.bActiveColumn)
		{
			if (!CW.bHasWater)
			{
				return false;
			}
			const FCell& Top = Sim.Cells[CW.SurfaceCell];
			OutSurfaceZcm = static_cast<float>(CW.SurfaceZ);
			OutBodyType = Top.BodyType;
			OutSpeedCmS = static_cast<float>(FMath::Sqrt(static_cast<double>(Top.Vel[0]) * Top.Vel[0] + static_cast<double>(Top.Vel[1]) * Top.Vel[1] + static_cast<double>(Top.Vel[2]) * Top.Vel[2]));
			return true;
		}
		// Outside the active region: baseline hydrology column at the cell centre XY.
		const FVector Center = ExoWater::CellCenterCm(FIntVector(CellX, CellY, 0));
		const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, static_cast<float>(Center.X), static_cast<float>(Center.Y));
		if (S.Type == EExoWaterBody::None)
		{
			return false;
		}
		OutSurfaceZcm = S.SurfaceZcm;
		OutBodyType = static_cast<uint8>(S.Type);
		OutSpeedCmS = S.FlowSpeedCmS;
		return true;
	}

	bool GetCellView(const FIntVector& Cell, FExoWaterCellView& Out) const
	{
		if (!bWorldInitialized)
		{
			return false;
		}
		const int32_t ci = Sim.FindActiveCell(Cell.X, Cell.Y, Cell.Z);
		if (ci < 0)
		{
			return false;
		}
		const FCell& C = Sim.Cells[ci];
		Out = FExoWaterCellView();
		Out.Cell = Cell;
		Out.VolumeCm3 = static_cast<float>(C.Volume);
		Out.Fill = static_cast<float>(C.Volume / CellVolume);
		Out.SurfaceZcm = static_cast<float>(ExoWaterCore::CellBottomZ(Cell.Z) + C.Volume / CellArea);
		Out.Velocity = FVector(C.Vel[0], C.Vel[1], C.Vel[2]);
		Out.BodyType = C.BodyType;
		Out.RegionId = C.RegionId;
		Out.bBarrier = (C.Flags & ExoWaterCore::CF_Barrier) != 0;
		Out.bWaterfall = (C.Flags & ExoWaterCore::CF_Waterfall) != 0;
		Out.bBaseline = static_cast<double>(C.BaseVol) > 1.0 && (C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier)) == 0;
		const FColumnWater CW = Sim.GetColumnWater(Cell.X, Cell.Y);
		Out.DepthCm = CW.bHasWater ? static_cast<float>(FMath::Max(0.0, CW.SurfaceZ - CW.BedZ)) : 0.0f;
		return true;
	}

	void CollectCellsInBox(const FBox& BoxCm, TArray<FExoWaterCellView>& OutCells) const
	{
		OutCells.Reset();
		if (!bWorldInitialized)
		{
			return;
		}
		const FIntVector MinCell = ExoWater::WorldToCell(BoxCm.Min);
		const FIntVector MaxCell = ExoWater::WorldToCell(BoxCm.Max);
		const int32 CX0 = ExoWaterCore::FloorDiv32(MinCell.X);
		const int32 CX1 = ExoWaterCore::FloorDiv32(MaxCell.X);
		const int32 CY0 = ExoWaterCore::FloorDiv32(MinCell.Y);
		const int32 CY1 = ExoWaterCore::FloorDiv32(MaxCell.Y);
		if (CX1 - CX0 > 16 || CY1 - CY0 > 16)
		{
			return; // refuse absurd boxes
		}
		for (int32 CY = CY0; CY <= CY1; ++CY)
		{
			for (int32 CX = CX0; CX <= CX1; ++CX)
			{
				const FColumn* Col = Sim.FindColumn(CX, CY);
				if (!Col)
				{
					continue;
				}
				const int32 X0 = FMath::Max(Col->CX * 32, MinCell.X);
				const int32 X1 = FMath::Min(Col->CX * 32 + 31, MaxCell.X);
				const int32 Y0 = FMath::Max(Col->CY * 32, MinCell.Y);
				const int32 Y1 = FMath::Min(Col->CY * 32 + 31, MaxCell.Y);
				const int32 Z0 = FMath::Max(Col->ZMin, MinCell.Z);
				const int32 Z1 = FMath::Min(Col->ZMax, MaxCell.Z);
				if (X0 > X1 || Y0 > Y1 || Z0 > Z1)
				{
					continue;
				}
				for (int32 Y = Y0; Y <= Y1; ++Y)
				{
					for (int32 X = X0; X <= X1; ++X)
					{
						const int32 Lx = X - Col->CX * 32;
						const int32 Ly = Y - Col->CY * 32;
						const size_t Base = (static_cast<size_t>(Ly) * 32 + Lx) * Col->Layers;
						double ColumnDepth = -1.0;
						for (int32 Z = Z1; Z >= Z0; --Z)
						{
							const int32 ci = Col->Grid[Base + static_cast<size_t>(Z - Col->ZMin)];
							if (ci < 0)
							{
								continue;
							}
							const FCell& C = Sim.Cells[ci];
							if ((C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier)) || C.Volume <= 0.0)
							{
								continue;
							}
							if (ColumnDepth < 0.0)
							{
								const FColumnWater CW = Sim.GetColumnWater(X, Y);
								ColumnDepth = CW.bHasWater ? FMath::Max(0.0, CW.SurfaceZ - CW.BedZ) : 0.0;
							}
							FExoWaterCellView V;
							V.Cell = FIntVector(X, Y, Z);
							V.VolumeCm3 = static_cast<float>(C.Volume);
							V.Fill = static_cast<float>(C.Volume / CellVolume);
							V.SurfaceZcm = static_cast<float>(ExoWaterCore::CellBottomZ(Z) + C.Volume / CellArea);
							V.DepthCm = static_cast<float>(ColumnDepth);
							V.Velocity = FVector(C.Vel[0], C.Vel[1], C.Vel[2]);
							V.BodyType = C.BodyType;
							V.RegionId = C.RegionId;
							V.bBarrier = false;
							V.bWaterfall = (C.Flags & ExoWaterCore::CF_Waterfall) != 0;
							V.bBaseline = static_cast<double>(C.BaseVol) > 1.0;
							OutCells.Add(V);
						}
					}
				}
			}
		}
	}

	bool RaycastWater(const FVector& StartCm, const FVector& Dir, float MaxDistCm, float& OutDistCm, FVector& OutHitCm, float& OutSurfaceZcm) const
	{
		OutDistCm = 0.0f;
		OutHitCm = StartCm;
		OutSurfaceZcm = 0.0f;
		if (!bWorldInitialized || !(MaxDistCm > 0.0f) || Dir.IsNearlyZero() || !FMath::IsFinite(StartCm.X) || !FMath::IsFinite(Dir.X))
		{
			return false;
		}
		const FVector D = Dir.GetSafeNormal();
		constexpr double StepCm = 25.0; // quarter cell; water cells are at least 1 m thick
		const int32 MaxSteps = FMath::Clamp(FMath::CeilToInt(static_cast<double>(MaxDistCm) / StepCm), 1, 4096);
		for (int32 i = 0; i <= MaxSteps; ++i)
		{
			const double T = FMath::Min(static_cast<double>(i) * StepCm, static_cast<double>(MaxDistCm));
			const FVector P = StartCm + D * T;
			const FExoWaterQueryResult Q = QueryWaterAt(P);
			if (Q.bInWater)
			{
				OutDistCm = static_cast<float>(T);
				OutHitCm = P;
				OutSurfaceZcm = Q.WaterSurfaceZcm;
				return true;
			}
			if (T >= static_cast<double>(MaxDistCm) - 1e-6)
			{
				break;
			}
		}
		return false;
	}

	// ========================================================================
	// Deltas / persistence
	// ========================================================================
	void MarkRenderChunk(const FIntVector& Cell)
	{
		Sim.DirtyRenderChunks.insert(IntToCore(ExoWater::CellToChunkCoord(Cell)));
	}

	FExoWaterChunkDelta CaptureChunkDelta(const FIntVector& ChunkCoord) const
	{
		FExoWaterChunkDelta Out;
		Out.ChunkCoord = ChunkCoord;
		if (!bWorldInitialized)
		{
			return Out;
		}
		TSet<FIntVector> Seen;

		auto CurrentVolumeOf = [this](const FIntVector& Cell, bool& bOutAir) -> double
		{
			const FCellKey K = IntToCore(Cell);
			const int32_t ci = Sim.FindActiveCell(Cell.X, Cell.Y, Cell.Z);
			if (ci >= 0)
			{
				const FCell& C = Sim.Cells[ci];
				if (C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier))
				{
					bOutAir = false;
					return 0.0;
				}
				bOutAir = true;
				return C.Volume;
			}
			if (Sim.Barriers.find(K) != Sim.Barriers.end())
			{
				bOutAir = false;
				return 0.0;
			}
			bOutAir = true;
			const auto It = Sim.DeltaVolumes.find(K);
			if (It != Sim.DeltaVolumes.end())
			{
				return It->second;
			}
			return QueryBaselineVolCm3(Cell.X, Cell.Y, Cell.Z);
		};

		// 1. Cells known to be persisted for this chunk (tombstones when they returned to baseline).
		for (const auto& KV : AppliedDeltas)
		{
			if (ExoWater::CellToChunkCoord(KV.Key) != ChunkCoord)
			{
				continue;
			}
			bool bAir = false;
			const double Cur = CurrentVolumeOf(KV.Key, bAir);
			Seen.Add(KV.Key);
			// Solid / barrier cells carry no water: emit 0 so an older record for the same cell is
			// overwritten instead of surviving the manager's merge.
			Out.Cells.Add(FExoWaterCellRecord{ KV.Key, bAir ? static_cast<float>(FMath::Clamp(Cur, 0.0, CellVolume)) : 0.0f });
		}

		// 2. Live cells in this chunk that deviate from baseline.
		if (const FColumn* Col = Sim.FindColumn(ChunkCoord.X, ChunkCoord.Y))
		{
			const int32 ZLo = ChunkCoord.Z * 32;
			const int32 LStart = FMath::Max(0, ZLo - Col->ZMin);
			const int32 LEnd = FMath::Min(Col->Layers - 1, ZLo + 31 - Col->ZMin);
			for (int32 Ly = 0; Ly < 32 && LStart <= LEnd; ++Ly)
			{
				for (int32 Lx = 0; Lx < 32; ++Lx)
				{
					const size_t Base = (static_cast<size_t>(Ly) * 32 + Lx) * Col->Layers;
					for (int32 L = LStart; L <= LEnd; ++L)
					{
						const int32 ci = Col->Grid[Base + L];
						if (ci < 0)
						{
							continue;
						}
						const FCell& C = Sim.Cells[ci];
						if (C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier))
						{
							continue;
						}
						const FIntVector Cell(C.Key.X, C.Key.Y, C.Key.Z);
						if (Seen.Contains(Cell))
						{
							continue;
						}
						if (FMath::Abs(C.Volume - static_cast<double>(C.BaseVol)) > Sim.Tuning.DeltaEpsilonCm3)
						{
							Seen.Add(Cell);
							Out.Cells.Add(FExoWaterCellRecord{ Cell, static_cast<float>(C.Volume) });
							AppliedDeltas.Add(Cell, FExoWaterCellRecord{ Cell, static_cast<float>(C.Volume) });
						}
					}
				}
			}
		}

		// 3. Non-live overrides (columns not materialised, e.g. saved deltas or deactivated regions).
		for (const auto& KV : Sim.DeltaVolumes)
		{
			const FIntVector Cell(KV.first.X, KV.first.Y, KV.first.Z);
			if (ExoWater::CellToChunkCoord(Cell) != ChunkCoord)
			{
				continue;
			}
			if (Seen.Contains(Cell))
			{
				continue;
			}
			if (Sim.FindActiveCell(Cell.X, Cell.Y, Cell.Z) >= 0)
			{
				continue; // live cells handled above
			}
			Seen.Add(Cell);
			Out.Cells.Add(FExoWaterCellRecord{ Cell, static_cast<float>(KV.second) });
			AppliedDeltas.Add(Cell, FExoWaterCellRecord{ Cell, static_cast<float>(KV.second) });
		}

		// 4. Barriers in this chunk (complete barrier set, not a delta).
		for (const auto& KV : Sim.Barriers)
		{
			const FIntVector Cell(KV.first.X, KV.first.Y, KV.first.Z);
			if (ExoWater::CellToChunkCoord(Cell) != ChunkCoord)
			{
				continue;
			}
			Out.Barriers.Add(FExoWaterBarrierRecord{ Cell, KV.second });
		}
		Out.Cells.Sort([](const FExoWaterCellRecord& A, const FExoWaterCellRecord& B) { return CellKeyLess(A.Cell, B.Cell); });
		Out.Barriers.Sort([](const FExoWaterBarrierRecord& A, const FExoWaterBarrierRecord& B) { return CellKeyLess(A.Cell, B.Cell); });
		CachedMutation = ~0ull; // AppliedDeltas may have grown (affects SavedChunkDeltas stat)
		return Out;
	}

	void ApplyConfirmedBarrier(const FIntVector& Cell, uint8 Kind, bool bAdd)
	{
		const FCellKey K = IntToCore(Cell);
		if (bAdd)
		{
			if (Sim.SetBarrierCell(K, Kind))
			{
				MarkRenderChunk(Cell);
				Sim.DirtyDeltaChunks.insert(ExoWaterCore::ChunkOf(K));
			}
		}
		else
		{
			if (Sim.ClearBarrierCell(K))
			{
				MarkRenderChunk(Cell);
				Sim.DirtyDeltaChunks.insert(ExoWaterCore::ChunkOf(K));
			}
		}
	}

	void ApplyChunkDelta(const FExoWaterChunkDelta& Delta)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		const bool bMarkDeltaDirty = !bLoadingDeltas;
		for (const FExoWaterBarrierRecord& Rec : Delta.Barriers)
		{
			const FCellKey K = IntToCore(Rec.Cell);
			if (Sim.SetBarrierCell(K, Rec.Kind))
			{
				MarkRenderChunk(Rec.Cell);
				if (bMarkDeltaDirty)
				{
					Sim.DirtyDeltaChunks.insert(ExoWaterCore::ChunkOf(K));
				}
			}
		}
		for (const FExoWaterCellRecord& Rec : Delta.Cells)
		{
			AppliedDeltas.Add(Rec.Cell, Rec);
			Sim.ApplyDeltaCell(IntToCore(Rec.Cell), static_cast<double>(Rec.VolumeCm3), bMarkDeltaDirty);
			MarkRenderChunk(Rec.Cell);
			// Mark the chunk of the record (header chunk may be authoritative if set).
			const FIntVector Chunk = ExoWater::CellToChunkCoord(Rec.Cell);
			if (bMarkDeltaDirty)
			{
				Sim.DirtyDeltaChunks.insert(IntToCore(Chunk));
			}
		}
		CachedMutation = ~0ull;
	}

	void ApplyConfirmedEvent(const FExoWaterEvent& Event)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		++AppliedEventCount;
		switch (static_cast<EExoWaterEventType>(Event.Type))
		{
		case EExoWaterEventType::WaterCellsDelta:
		{
			AppliedDeltas.Add(Event.Cell, FExoWaterCellRecord{ Event.Cell, Event.VolumeCm3 });
			Sim.ApplyDeltaCell(IntToCore(Event.Cell), static_cast<double>(Event.VolumeCm3), true);
			MarkRenderChunk(Event.Cell);
			Sim.DirtyDeltaChunks.insert(IntToCore(ExoWater::CellToChunkCoord(Event.Cell)));
			LastEmittedVolumes.Add(Event.Cell, Event.VolumeCm3);
			CachedMutation = ~0ull;
			break;
		}
		case EExoWaterEventType::WaterBarrierDelta:
		{
			ApplyConfirmedBarrier(Event.Cell, Event.Cause, Event.Value != 0.0f);
			break;
		}
		case EExoWaterEventType::WaterRegionReset:
		{
			// Cell carries the 32 m chunk coordinate to reset to baseline.
			Sim.ResetChunkToBaseline(IntToCore(Event.Cell));
			// Forget last-emitted volumes in that chunk so the next change is re-sent from scratch.
			const FIntVector Chunk = Event.Cell;
			for (auto It = LastEmittedVolumes.CreateIterator(); It; ++It)
			{
				if (ExoWater::CellToChunkCoord(It.Key()) == Chunk)
				{
					It.RemoveCurrent();
				}
			}
			CachedMutation = ~0ull;
			break;
		}
		case EExoWaterEventType::WaterTerrainChanged:
		{
			// A dig/collapse happened nearby: re-wake and touch live cells around the op centre.
			const FIntVector Centre = Event.Cell;
			const double Radius = FMath::Max(static_cast<double>(Event.Value), 100.0) + 200.0;
			const int32 R = FMath::Min(FMath::CeilToInt(Radius / 100.0) + 1, 12);
			for (int32 dz = -R; dz <= R; ++dz)
			{
				for (int32 dy = -R; dy <= R; ++dy)
				{
					for (int32 dx = -R; dx <= R; ++dx)
					{
						const FCellKey K{ Centre.X + dx, Centre.Y + dy, Centre.Z + dz };
						Sim.ReevaluateCellKey(K);
						Sim.TouchCellKey(K);
					}
				}
			}
			break;
		}
		default:
			// WaterDamCreated / WaterDamDestroyed / WaterFlowChanged / WaterLevelChanged /
			// WaterRegionConnected / WaterRegionDisconnected / WaterVolumeChanged: informational.
			break;
		}
	}

	void ApplyConfirmedEvents(const TArray<FExoWaterEvent>& Events)
	{
		for (const FExoWaterEvent& E : Events)
		{
			ApplyConfirmedEvent(E);
		}
	}

	void CaptureRegionSnapshot(const FIntVector& ChunkCoord, TArray<FExoWaterEvent>& OutEvents) const
	{
		if (!bWorldInitialized)
		{
			return;
		}
		TSet<FIntVector> EmittedCells;
		// Live water / deviating cells in the chunk.
		if (const FColumn* Col = Sim.FindColumn(ChunkCoord.X, ChunkCoord.Y))
		{
			const int32 ZLo = ChunkCoord.Z * 32;
			const int32 LStart = FMath::Max(0, ZLo - Col->ZMin);
			const int32 LEnd = FMath::Min(Col->Layers - 1, ZLo + 31 - Col->ZMin);
			for (int32 Ly = 0; Ly < 32 && LStart <= LEnd; ++Ly)
			{
				for (int32 Lx = 0; Lx < 32; ++Lx)
				{
					const size_t Base = (static_cast<size_t>(Ly) * 32 + Lx) * Col->Layers;
					for (int32 L = LStart; L <= LEnd; ++L)
					{
						const int32 ci = Col->Grid[Base + L];
						if (ci < 0)
						{
							continue;
						}
						const FCell& C = Sim.Cells[ci];
						if (C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier))
						{
							continue;
						}
						if (C.Volume > 0.0 || FMath::Abs(C.Volume - static_cast<double>(C.BaseVol)) > Sim.Tuning.DeltaEpsilonCm3)
						{
							FExoWaterEvent E;
							E.Type = static_cast<uint8>(EExoWaterEventType::WaterCellsDelta);
							E.Cell = CoreToInt(C.Key);
							E.VolumeCm3 = static_cast<float>(C.Volume);
							OutEvents.Add(E);
							EmittedCells.Add(E.Cell);
						}
					}
				}
			}
		}
		// Non-live saved overrides in the chunk.
		for (const auto& KV : Sim.DeltaVolumes)
		{
			const FIntVector Cell(KV.first.X, KV.first.Y, KV.first.Z);
			if (ExoWater::CellToChunkCoord(Cell) != ChunkCoord || EmittedCells.Contains(Cell))
			{
				continue;
			}
			if (Sim.FindActiveCell(Cell.X, Cell.Y, Cell.Z) >= 0)
			{
				continue;
			}
			FExoWaterEvent E;
			E.Type = static_cast<uint8>(EExoWaterEventType::WaterCellsDelta);
			E.Cell = Cell;
			E.VolumeCm3 = static_cast<float>(KV.second);
			OutEvents.Add(E);
		}
		// Barriers.
		for (const auto& KV : Sim.Barriers)
		{
			const FIntVector Cell(KV.first.X, KV.first.Y, KV.first.Z);
			if (ExoWater::CellToChunkCoord(Cell) != ChunkCoord)
			{
				continue;
			}
			FExoWaterEvent E;
			E.Type = static_cast<uint8>(EExoWaterEventType::WaterBarrierDelta);
			E.Cell = Cell;
			E.Cause = KV.second;
			E.Value = 1.0f;
			OutEvents.Add(E);
		}
	}

	void DrainDirtyChunkDeltas(TArray<FIntVector>& OutCoords)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		std::vector<FChunkKey> Sorted(Sim.DirtyDeltaChunks.begin(), Sim.DirtyDeltaChunks.end());
		Sim.DirtyDeltaChunks.clear();
		std::sort(Sorted.begin(), Sorted.end());
		OutCoords.Reserve(OutCoords.Num() + static_cast<int32>(Sorted.size()));
		for (const FChunkKey& K : Sorted)
		{
			OutCoords.Add(CoreToInt(K));
		}
	}

	void CollectDeltaChunkCoords(TSet<FIntVector>& OutChunks) const
	{
		for (const auto& KV : Sim.DeltaVolumes)
		{
			OutChunks.Add(CoreToInt(ExoWaterCore::ChunkOf(KV.first)));
		}
		for (const auto& KV : Sim.Barriers)
		{
			OutChunks.Add(CoreToInt(ExoWaterCore::ChunkOf(KV.first)));
		}
		for (const auto& KV : AppliedDeltas)
		{
			OutChunks.Add(ExoWater::CellToChunkCoord(KV.Key));
		}
	}

	void GetDirtyChunkCoords(TArray<FIntVector>& OutCoords) const
	{
		if (!bWorldInitialized)
		{
			return;
		}
		TSet<FIntVector> Chunks;
		CollectDeltaChunkCoords(Chunks);
		for (const FChunkKey& K : Sim.DirtyDeltaChunks)
		{
			Chunks.Add(CoreToInt(K));
		}
		TArray<FIntVector> Sorted = Chunks.Array();
		Sorted.Sort(CellKeyLess);
		OutCoords.Append(Sorted);
	}

	void RebuildDeltasFromPersistence()
	{
		if (!bWorldInitialized)
		{
			return;
		}
		UExoChunkSubsystem* CS = ChunkSub.Get();
		FExoWorldPersistence* Persistence = CS ? CS->GetPersistence() : nullptr;
		if (!Persistence || !Persistence->IsOpen())
		{
			return;
		}
		TArray<FIntVector> SavedChunks;
		Persistence->ListSavedWaterChunks(SavedChunks);
		bLoadingDeltas = true;
		int32 LoadedChunks = 0;
		int32 LoadedCells = 0;
		int32 LoadedBarriers = 0;
		for (const FIntVector& Coord : SavedChunks)
		{
			FExoWaterChunkDelta Delta;
			if (!Persistence->LoadChunkWaterDelta(Coord, Delta))
			{
				UE_LOG(LogExoWorld, Warning, TEXT("Water: skipping unreadable saved water delta chunk (%d,%d,%d)."), Coord.X, Coord.Y, Coord.Z);
				continue;
			}
			LoadedCells += Delta.Cells.Num();
			LoadedBarriers += Delta.Barriers.Num();
			ApplyChunkDelta(Delta);
			++LoadedChunks;
		}
		bLoadingDeltas = false;
		CachedMutation = ~0ull;
		UE_LOG(LogExoWorld, Log, TEXT("Water: restored %d saved delta chunk(s) (%d cell record(s), %d barrier(s))."), LoadedChunks, LoadedCells, LoadedBarriers);
	}

	void SaveDirtyDeltas()
	{
		if (!bWorldInitialized)
		{
			return;
		}
		AExoWorldManager* M = Manager.Get();
		if (!M)
		{
			UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
			M = World ? AExoWorldManager::Find(World) : nullptr;
			Manager = M;
		}
		if (M)
		{
			M->SaveWaterDirty();
		}
	}

	void DrainDirtyRenderRegions(TArray<FIntVector>& OutChunkCoords)
	{
		if (!bWorldInitialized)
		{
			return;
		}
		std::vector<FChunkKey> Sorted(Sim.DirtyRenderChunks.begin(), Sim.DirtyRenderChunks.end());
		Sim.DirtyRenderChunks.clear();
		std::sort(Sorted.begin(), Sorted.end());
		OutChunkCoords.Reserve(OutChunkCoords.Num() + static_cast<int32>(Sorted.size()));
		for (const FChunkKey& K : Sorted)
		{
			OutChunkCoords.Add(CoreToInt(K));
		}
	}

	bool ConsumeRenderRegionsDirty() const
	{
		const bool bAny = bRenderResetPending || !Sim.DirtyRenderChunks.empty();
		bRenderResetPending = false;
		return bAny;
	}

	// ========================================================================
	// Stats
	// ========================================================================
	void RefreshCachedCounts() const
	{
		if (CachedMutation == Sim.MutationCounter)
		{
			return;
		}
		CachedMutation = Sim.MutationCounter;
		Sim.ComputeCounts(CachedActiveCells, CachedWaterCells, CachedWaterfalls, CachedSleepingCols, CachedActiveCols);
		CachedConstructionSolidCells = Sim.CountConstructionSolidCells();
		TSet<FIntVector> Chunks;
		CollectDeltaChunkCoords(Chunks);
		CachedSavedChunks = Chunks.Num();
	}

	FExoWaterStats GetStats() const
	{
		FExoWaterStats S;
		S.bInitialized = bWorldInitialized;
		S.bAuthoritative = bAuthoritative;
		S.Seed = Seed;
		S.TickBudgetMs = Settings.TickBudgetMs;
		if (!bWorldInitialized)
		{
			return S;
		}
		RefreshCachedCounts();
		S.ActiveRegions = CachedActiveCols; // active 32 m chunk columns (R=1 -> 9, R=2 -> 25)
		S.ActiveCells = CachedActiveCells;
		S.WaterCells = CachedWaterCells;
		S.BarrierCells = static_cast<int32>(Sim.Barriers.size());
		S.Waterfalls = CachedWaterfalls;
		S.PendingEvents = PendingEvents.Num();
		S.SavedChunkDeltas = CachedSavedChunks;
		S.LastSimMs = LastSimMs;
		S.AvgSimMs = AvgSimMs;
		S.LastMeshMs = 0.0;
		S.SimStepsLastTick = SimStepsLastTick;
		S.TickCount = TickCount;
		S.MassErrorCells = MassErrorSteps;
		S.RiverSources = RiverSources.Num();
		S.SuppressedRivers = CachedSuppressedCount;
		S.ConstructionMaskCells = ConstructionMasks.Num();
		S.ConstructionSolidCells = CachedConstructionSolidCells;
		S.ConstructionSerial = ConstructionSerial;
		S.Mass = GetMassLedger();
		return S;
	}

	// ---- Stage 5.3 watertight construction entry points (called through UExoWaterSubsystem)
	void NotifyConstructionChangedCall(const FBox& WorldBoxCm)
	{
		NotifyConstructionChangedImpl(WorldBoxCm);
	}

	void RebuildConstructionMasksCall()
	{
		if (bWorldInitialized)
		{
			RebuildConstructionMasksInternal();
		}
	}

	void GetConstructionStatsCall(int32& OutMaskCells, int32& OutSolidCells, uint32& OutSerial) const
	{
		OutMaskCells = ConstructionMasks.Num();
		OutSolidCells = bWorldInitialized ? Sim.CountConstructionSolidCells() : 0;
		OutSerial = ConstructionSerial;
	}

	FExoWaterMassLedger GetMassLedger() const
	{
		FExoWaterMassLedger M;
		if (!bWorldInitialized)
		{
			return M;
		}
		const ExoWaterCore::FLedger& L = Sim.Ledger;
		M.CurrentVolumeCm3 = L.CurrentVolumeCm3;
		M.InitialVolumeCm3 = L.InitialVolumeCm3;
		M.InflowCm3 = L.InflowCm3;
		M.OutflowCm3 = L.OutflowCm3;
		M.BoundaryInflowCm3 = L.BoundaryInflowCm3;
		M.BoundaryOutflowCm3 = L.BoundaryOutflowCm3;
		M.DebugInjectedCm3 = L.DebugInjectedCm3;
		M.DebugRemovedCm3 = L.DebugRemovedCm3;
		M.SourceInflowCm3 = L.SourceInflowCm3;
		M.ErrorCm3 = L.GetError();
		return M;
	}

	void GetActiveChunkBounds(FIntVector& OutMin, FIntVector& OutMax) const
	{
		OutMin = FIntVector(0, 0, 0);
		OutMax = FIntVector(0, 0, 0);
		if (!bWorldInitialized || Sim.ColumnMap.empty())
		{
			return;
		}
		bool bFirst = true;
		for (const auto& KV : Sim.ColumnMap)
		{
			const FCellKey& K = KV.first;
			if (bFirst)
			{
				OutMin = FIntVector(K.X, K.Y, 0);
				OutMax = FIntVector(K.X, K.Y, 0);
				bFirst = false;
			}
			else
			{
				OutMin.X = FMath::Min(OutMin.X, K.X);
				OutMin.Y = FMath::Min(OutMin.Y, K.Y);
				OutMax.X = FMath::Max(OutMax.X, K.X);
				OutMax.Y = FMath::Max(OutMax.Y, K.Y);
			}
		}
	}

	void CollectDebugCells(const FVector& CenterCm, float RadiusCm, int32 MaxCount, TArray<FExoWaterDebugDraw>& OutCells) const
	{
		if (!bWorldInitialized || MaxCount <= 0)
		{
			return;
		}
		const double R2 = static_cast<double>(FMath::Max(RadiusCm, 0.0f)) * static_cast<double>(FMath::Max(RadiusCm, 0.0f));
		// Deterministic column order (ColumnMap iteration order is unspecified).
		std::vector<int32_t> ColOrder;
		ColOrder.reserve(Sim.ColumnMap.size());
		for (const auto& KV : Sim.ColumnMap)
		{
			ColOrder.push_back(KV.second);
		}
		std::sort(ColOrder.begin(), ColOrder.end(), [this](int32_t A, int32_t B)
		{
			const FColumn& CA = Sim.Columns[A];
			const FColumn& CB = Sim.Columns[B];
			return CA.CX != CB.CX ? CA.CX < CB.CX : CA.CY < CB.CY;
		});
		for (int32_t ColIdx : ColOrder)
		{
			if (OutCells.Num() >= MaxCount)
			{
				break;
			}
			const FColumn& Col = Sim.Columns[ColIdx];
			for (int32 Ly = 0; Ly < 32; ++Ly)
			{
				for (int32 Lx = 0; Lx < 32; ++Lx)
				{
					const int32 WX = Col.CX * 32 + Lx;
					const int32 WY = Col.CY * 32 + Ly;
					const double DX = (static_cast<double>(WX) * 100.0 + 50.0) - CenterCm.X;
					const double DY = (static_cast<double>(WY) * 100.0 + 50.0) - CenterCm.Y;
					const double DXY2 = DX * DX + DY * DY;
					if (DXY2 > R2)
					{
						continue;
					}
					const size_t Base = (static_cast<size_t>(Ly) * 32 + Lx) * Col.Layers;
					for (int32 L = 0; L < Col.Layers; ++L)
					{
						const int32 ci = Col.Grid[Base + L];
						if (ci < 0)
						{
							continue;
						}
						const FCell& C = Sim.Cells[ci];
						if ((C.Flags & (ExoWaterCore::CF_Solid | ExoWaterCore::CF_Barrier)) || C.Volume <= 0.0)
						{
							continue;
						}
						const double DZ = (ExoWaterCore::CellBottomZ(C.Key.Z) + 50.0) - CenterCm.Z;
						if (DXY2 + DZ * DZ > R2)
						{
							continue;
						}
						FExoWaterDebugDraw D;
						D.CenterCm = ExoWater::CellCenterCm(FIntVector(WX, WY, C.Key.Z));
						D.Velocity = FVector(C.Vel[0], C.Vel[1], C.Vel[2]);
						D.SurfaceZcm = static_cast<float>(ExoWaterCore::CellBottomZ(C.Key.Z) + C.Volume / CellArea);
						D.Fill = static_cast<float>(C.Volume / CellVolume);
						D.BodyType = C.BodyType;
						D.bBarrier = false;
						const FColumnWater CW = Sim.GetColumnWater(WX, WY);
						D.DepthCm = CW.bHasWater ? static_cast<float>(FMath::Max(0.0, CW.SurfaceZ - CW.BedZ)) : 0.0f;
						OutCells.Add(D);
						if (OutCells.Num() >= MaxCount)
						{
							return;
						}
					}
				}
			}
		}
	}
};

// ============================================================================
// UExoWaterSubsystem — thin forwarding to FImpl
// ============================================================================

UExoWaterSubsystem::UExoWaterSubsystem() = default;

UExoWaterSubsystem::~UExoWaterSubsystem()
{
	delete Impl;
	Impl = nullptr;
}

void UExoWaterSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (!Impl)
	{
		Impl = new FImpl();
		Impl->Owner = this;
	}
}

void UExoWaterSubsystem::Deinitialize()
{
	if (Impl)
	{
		Impl->ShutdownWorld();
		delete Impl;
		Impl = nullptr;
	}
	Super::Deinitialize();
}

bool UExoWaterSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoWaterSubsystem::IsTickable() const
{
	return (Impl != nullptr) && Impl->bWorldInitialized;
}

TStatId UExoWaterSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoWaterSubsystem, STATGROUP_Tickables);
}

void UExoWaterSubsystem::Tick(float DeltaSeconds)
{
	if ((Impl != nullptr))
	{
		Impl->Tick(DeltaSeconds);
	}
}

UExoWaterSubsystem* UExoWaterSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject || !GEngine)
	{
		return nullptr;
	}
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
	return World ? World->GetSubsystem<UExoWaterSubsystem>() : nullptr;
}

void UExoWaterSubsystem::InitializeWorld(uint32 InSeed, bool bInAuthoritative)
{
	if ((Impl != nullptr))
	{
		Impl->InitializeWorld(InSeed, bInAuthoritative);
	}
}

void UExoWaterSubsystem::ShutdownWorld()
{
	if ((Impl != nullptr))
	{
		Impl->ShutdownWorld();
	}
}

bool UExoWaterSubsystem::IsWorldInitialized() const
{
	return (Impl != nullptr) && Impl->bWorldInitialized;
}

bool UExoWaterSubsystem::IsAuthoritative() const
{
	return (Impl != nullptr) && Impl->bAuthoritative;
}

uint32 UExoWaterSubsystem::GetSeed() const
{
	return (Impl != nullptr) ? Impl->Seed : 0u;
}

void UExoWaterSubsystem::SetSimSettings(const FExoWaterSimSettings& InSettings)
{
	if ((Impl != nullptr))
	{
		Impl->SetSimSettings(InSettings);
	}
}

const FExoWaterSimSettings& UExoWaterSubsystem::GetSimSettings() const
{
	static const FExoWaterSimSettings Defaults;
	return (Impl != nullptr) ? Impl->Settings : Defaults;
}

void UExoWaterSubsystem::SetFocus(const FVector& FocusCm)
{
	if ((Impl != nullptr))
	{
		Impl->SetFocus(FocusCm);
	}
}

FVector UExoWaterSubsystem::GetFocusCm() const
{
	return (Impl != nullptr) ? Impl->FocusCm : FVector::ZeroVector;
}

void UExoWaterSubsystem::OnChunkReady(const FIntVector& ChunkCoord)
{
	if ((Impl != nullptr))
	{
		Impl->OnChunkReady(ChunkCoord);
	}
}

void UExoWaterSubsystem::OnChunkUnloading(const FIntVector& ChunkCoord)
{
	// Live cells cache their solidity/volume and keep simulating; OnChunkReady re-evaluates them when
	// the chunk reloads. Deltas of cells outside active columns are already in DeltaVolumes.
}

void UExoWaterSubsystem::OnTerrainEdited(const TArray<FExoDigOp>& Ops)
{
	if ((Impl != nullptr))
	{
		Impl->OnTerrainEdited(Ops);
	}
}

void UExoWaterSubsystem::OnTerrainEditedAuthoritative(const TArray<FExoDigOp>& Ops)
{
	if ((Impl != nullptr))
	{
		Impl->OnTerrainEditedAuthoritative(Ops);
	}
}

FExoWaterQueryResult UExoWaterSubsystem::QueryWaterAt(const FVector& WorldPosCm) const
{
	return (Impl != nullptr) ? Impl->QueryWaterAt(WorldPosCm) : FExoWaterQueryResult();
}

bool UExoWaterSubsystem::IsUnderwater(const FVector& WorldPosCm) const
{
	return QueryWaterAt(WorldPosCm).bInWater;
}

float UExoWaterSubsystem::GetWaterDepthAt(const FVector& WorldPosCm) const
{
	return (Impl != nullptr) ? Impl->GetWaterDepthAt(WorldPosCm) : 0.0f;
}

FVector UExoWaterSubsystem::GetWaterVelocityAt(const FVector& WorldPosCm) const
{
	return QueryWaterAt(WorldPosCm).Velocity;
}

bool UExoWaterSubsystem::GetColumnSurface(float XCm, float YCm, float& OutSurfaceZcm, uint8& OutBodyType, float& OutSpeedCmS) const
{
	if ((Impl != nullptr))
	{
		return Impl->GetColumnSurface(XCm, YCm, OutSurfaceZcm, OutBodyType, OutSpeedCmS);
	}
	OutSurfaceZcm = 0.0f;
	OutBodyType = 0;
	OutSpeedCmS = 0.0f;
	return false;
}

bool UExoWaterSubsystem::GetCellView(const FIntVector& Cell, FExoWaterCellView& Out) const
{
	return (Impl != nullptr) && Impl->GetCellView(Cell, Out);
}

void UExoWaterSubsystem::CollectCellsInBox(const FBox& BoxCm, TArray<FExoWaterCellView>& OutCells) const
{
	if ((Impl != nullptr))
	{
		Impl->CollectCellsInBox(BoxCm, OutCells);
	}
	else
	{
		OutCells.Reset();
	}
}

bool UExoWaterSubsystem::RaycastWater(const FVector& StartCm, const FVector& Dir, float MaxDistCm, float& OutDistCm, FVector& OutHitCm, float& OutSurfaceZcm) const
{
	if ((Impl != nullptr))
	{
		return Impl->RaycastWater(StartCm, Dir, MaxDistCm, OutDistCm, OutHitCm, OutSurfaceZcm);
	}
	OutDistCm = 0.0f;
	OutHitCm = StartCm;
	OutSurfaceZcm = 0.0f;
	return false;
}

float UExoWaterSubsystem::InjectWater(const FVector& WorldPosCm, float RadiusCm, float VolumeCm3)
{
	return (Impl != nullptr) ? Impl->InjectWater(WorldPosCm, RadiusCm, VolumeCm3) : 0.0f;
}

float UExoWaterSubsystem::DrainWater(const FVector& WorldPosCm, float RadiusCm)
{
	return (Impl != nullptr) ? Impl->DrainWater(WorldPosCm, RadiusCm) : 0.0f;
}

int32 UExoWaterSubsystem::AddBarrier(const FVector& WorldPosCm, float RadiusCm, uint8 Kind)
{
	return (Impl != nullptr) ? Impl->AddBarrier(WorldPosCm, RadiusCm, Kind) : 0;
}

int32 UExoWaterSubsystem::RemoveBarrier(const FVector& WorldPosCm, float RadiusCm)
{
	return (Impl != nullptr) ? Impl->RemoveBarrier(WorldPosCm, RadiusCm) : 0;
}

void UExoWaterSubsystem::SetGravityEnabled(bool bEnabled)
{
	if ((Impl != nullptr))
	{
		Impl->SetGravityEnabled(bEnabled);
	}
}

bool UExoWaterSubsystem::IsGravityEnabled() const
{
	return (Impl != nullptr) && Impl->Settings.bGravityEnabled;
}

void UExoWaterSubsystem::SetSpeedScale(float Scale)
{
	if ((Impl != nullptr))
	{
		Impl->SetSpeedScale(Scale);
	}
}

void UExoWaterSubsystem::ForceSimulateSteps(int32 Steps)
{
	if ((Impl != nullptr))
	{
		Impl->ForceSimulateSteps(Steps);
	}
}

void UExoWaterSubsystem::TouchCell(const FIntVector& Cell)
{
	if ((Impl != nullptr))
	{
		Impl->TouchCell(Cell);
	}
}

void UExoWaterSubsystem::DrainPendingEvents(TArray<FExoWaterEvent>& OutEvents)
{
	if ((Impl != nullptr))
	{
		Impl->DrainPendingEvents(OutEvents);
	}
}

void UExoWaterSubsystem::ApplyConfirmedEvent(const FExoWaterEvent& Event)
{
	if ((Impl != nullptr))
	{
		Impl->ApplyConfirmedEvent(Event);
	}
}

void UExoWaterSubsystem::ApplyConfirmedEvents(const TArray<FExoWaterEvent>& Events)
{
	if ((Impl != nullptr))
	{
		Impl->ApplyConfirmedEvents(Events);
	}
}

void UExoWaterSubsystem::CaptureRegionSnapshot(const FIntVector& ChunkCoord, TArray<FExoWaterEvent>& OutEvents) const
{
	if ((Impl != nullptr))
	{
		Impl->CaptureRegionSnapshot(ChunkCoord, OutEvents);
	}
}

FExoWaterChunkDelta UExoWaterSubsystem::CaptureChunkDelta(const FIntVector& ChunkCoord) const
{
	return (Impl != nullptr) ? Impl->CaptureChunkDelta(ChunkCoord) : FExoWaterChunkDelta();
}

void UExoWaterSubsystem::ApplyChunkDelta(const FExoWaterChunkDelta& Delta)
{
	if ((Impl != nullptr))
	{
		Impl->ApplyChunkDelta(Delta);
	}
}

void UExoWaterSubsystem::DrainDirtyChunkDeltas(TArray<FIntVector>& OutCoords)
{
	if ((Impl != nullptr))
	{
		Impl->DrainDirtyChunkDeltas(OutCoords);
	}
}

void UExoWaterSubsystem::GetDirtyChunkCoords(TArray<FIntVector>& OutCoords) const
{
	if ((Impl != nullptr))
	{
		Impl->GetDirtyChunkCoords(OutCoords);
	}
}

void UExoWaterSubsystem::RebuildDeltasFromPersistence()
{
	if ((Impl != nullptr))
	{
		Impl->RebuildDeltasFromPersistence();
	}
}

void UExoWaterSubsystem::SaveDirtyDeltas()
{
	if ((Impl != nullptr))
	{
		Impl->SaveDirtyDeltas();
	}
}

void UExoWaterSubsystem::DrainDirtyRenderRegions(TArray<FIntVector>& OutChunkCoords)
{
	if ((Impl != nullptr))
	{
		Impl->DrainDirtyRenderRegions(OutChunkCoords);
	}
}

bool UExoWaterSubsystem::ConsumeRenderRegionsDirty()
{
	return (Impl != nullptr) && Impl->ConsumeRenderRegionsDirty();
}

void UExoWaterSubsystem::CollectLakesInBox(const FBox2D& BoxCm, TArray<ExoHydrology::FDebugLake>& OutLakes) const
{
	if ((Impl != nullptr) && Impl->bWorldInitialized)
	{
		ExoHydrology::CollectLakesInBox(Impl->Seed, BoxCm, OutLakes);
	}
}

void UExoWaterSubsystem::SetRiverSimState(const TArray<FExoRiverInflowSource>& Sources, const TArray<int32>& SuppressedSourceIds)
{
	if (Impl != nullptr)
	{
		Impl->SetRiverSimState(Sources, SuppressedSourceIds);
	}
}

int32 UExoWaterSubsystem::GetActiveRiverSourceCount() const
{
	return Impl ? Impl->RiverSources.Num() : 0;
}

int32 UExoWaterSubsystem::GetSuppressedRiverSourceCount() const
{
	return Impl ? Impl->SuppressedSourceIds.Num() : 0;
}

bool UExoWaterSubsystem::ApplyRiverSourceSnapshot(const FString& Snapshot, int32* OutRevision)
{
	if (OutRevision)
	{
		*OutRevision = 0;
	}
	if (!Impl || !Impl->bWorldInitialized)
	{
		return false;
	}
	const ExoRiver::EExoRiverSnapshotResult Result = ExoRiver::ApplyClientSnapshot(*this, Snapshot, OutRevision, nullptr);
	return Result == ExoRiver::EExoRiverSnapshotResult::Applied || Result == ExoRiver::EExoRiverSnapshotResult::AlreadyCurrent;
}

void UExoWaterSubsystem::NotifyConstructionChanged(const FBox& WorldBoxCm)
{
	if (Impl != nullptr)
	{
		Impl->NotifyConstructionChangedCall(WorldBoxCm);
	}
}

void UExoWaterSubsystem::RebuildConstructionMasks()
{
	if (Impl != nullptr)
	{
		Impl->RebuildConstructionMasksCall();
	}
}

void UExoWaterSubsystem::GetConstructionStats(int32& OutMaskCells, int32& OutSolidCells, uint32& OutSerial) const
{
	OutMaskCells = OutSolidCells = 0;
	OutSerial = 0;
	if (Impl != nullptr)
	{
		Impl->GetConstructionStatsCall(OutMaskCells, OutSolidCells, OutSerial);
	}
}

bool UExoWaterSubsystem::WasCellDrainedByRiverRefresh(const FIntVector& Cell) const
{
	if (!Impl)
	{
		return false;
	}
	for (const ExoWaterCore::FCellKey& K : Impl->Sim.LastRefreshDrained)
	{
		if (K.X == Cell.X && K.Y == Cell.Y && K.Z == Cell.Z)
		{
			return true;
		}
	}
	return false;
}

bool UExoWaterSubsystem::WasCellRefilledByRiverRefresh(const FIntVector& Cell) const
{
	if (!Impl)
	{
		return false;
	}
	for (const ExoWaterCore::FCellKey& K : Impl->Sim.LastRefreshRefilled)
	{
		if (K.X == Cell.X && K.Y == Cell.Y && K.Z == Cell.Z)
		{
			return true;
		}
	}
	return false;
}

FExoWaterStats UExoWaterSubsystem::GetStats() const
{
	return (Impl != nullptr) ? Impl->GetStats() : FExoWaterStats();
}

FExoWaterMassLedger UExoWaterSubsystem::GetMassLedger() const
{
	return (Impl != nullptr) ? Impl->GetMassLedger() : FExoWaterMassLedger();
}

bool UExoWaterSubsystem::IsMassConserved(double ToleranceCm3) const
{
	return (Impl != nullptr) && Impl->bWorldInitialized && FMath::Abs(Impl->Sim.Ledger.GetError()) <= ToleranceCm3;
}

double UExoWaterSubsystem::GetLastSimMs() const
{
	return (Impl != nullptr) ? Impl->LastSimMs : 0.0;
}

void UExoWaterSubsystem::GetActiveChunkBounds(FIntVector& OutMin, FIntVector& OutMax) const
{
	if ((Impl != nullptr))
	{
		Impl->GetActiveChunkBounds(OutMin, OutMax);
	}
	else
	{
		OutMin = FIntVector(0, 0, 0);
		OutMax = FIntVector(0, 0, 0);
	}
}

void UExoWaterSubsystem::CollectDebugCells(const FVector& CenterCm, float RadiusCm, int32 MaxCount, TArray<FExoWaterDebugDraw>& OutCells) const
{
	if ((Impl != nullptr))
	{
		Impl->CollectDebugCells(CenterCm, RadiusCm, MaxCount, OutCells);
	}
}

int32 UExoWaterSubsystem::GetBarrierCount() const
{
	return ((Impl != nullptr) && Impl->bWorldInitialized) ? static_cast<int32>(Impl->Sim.Barriers.size()) : 0;
}

int32 UExoWaterSubsystem::GetLiveWaterCellCount() const
{
	if (!(Impl != nullptr) || !Impl->bWorldInitialized)
	{
		return 0;
	}
	Impl->RefreshCachedCounts();
	return Impl->CachedWaterCells;
}
