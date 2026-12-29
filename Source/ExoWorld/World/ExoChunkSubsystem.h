#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Core/ExoTypes.h"
#include "Core/ExoWorldSettings.h"
#include "Geology/ExoMaterialTypes.h"
#include "Mining/ExoStabilitySolver.h"
#include "WorldGen/ExoWorldGenerator.h"
#include "Voxel/ExoMeshTypes.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "Vegetation/ExoVegetationGenerator.h"
#include "Persistence/ExoWorldPersistence.h"
#include "ExoChunkSubsystem.generated.h"

class AExoChunkActor;
class UMaterialInterface;

/** Marker used by the debug overlay to visualise potentially unstable regions. */
struct FExoInstabilityMarker
{
	FVector LocationCm = FVector::ZeroVector;
	float RadiusCm = 100.0f;
	float Stress = 0.0f;
};

/** Snapshot of one loaded chunk for debug drawing/HUD. */
struct FExoChunkDebugInfo
{
	FIntVector Coord = FIntVector(0, 0, 0);
	FBox Bounds = FBox(ForceInit);
	int32 LOD = -1;
	int32 Stride = 1;
	bool bReady = false;
	bool bHasCollision = false;
	int32 Triangles = 0;
	float LastBuildMs = 0.0f;
};

/** Runtime statistics shown in the debug HUD. */
struct FExoWorldStats
{
	int32 LoadedChunks = 0;
	int32 ReadyChunks = 0;
	int32 PendingJobs = 0;
	int32 QueuedChunks = 0;
	int32 DirtyOpKeys = 0;
	int32 ActiveFragments = 0;
	int32 FragmentPoolSize = 0;
	double LastGenMs = 0.0;
	double LastMeshMs = 0.0;
	double AvgGenMs = 0.0;
	double AvgMeshMs = 0.0;
	int64 MemoryBytes = 0;
	uint64 OpsApplied = 0;
	uint32 ServerSequence = 0;
	int32 OpLogCount = 0;
	int32 SavedChunkFiles = 0;
	FString SaveSlot;
	FString LastCollapseReason;
	int32 LastCollapseOps = 0;
	FExoDigOp LastDig;
	bool bHasLastDig = false;
	float StreamFocusX = 0.0f;
	float StreamFocusZ = 0.0f;
};

/** Description of one background generation or remesh job. */
struct FExoChunkJobSpec
{
	FIntVector Coord = FIntVector(0, 0, 0);
	int32 LOD = 0;
	int32 Serial = 0;
	int32 Cells = 32;
	float VoxelSizeCm = 100.0f;
	bool bGeneration = false;
	bool bCreateCollision = true;
	/** Generation: ops to replay after base generation. Remesh: ops ignored. */
	TArray<FExoDigOp> Ops;
	/** Remesh snapshot; null for generation jobs. */
	TSharedPtr<FExoChunkData> Snapshot;
	/** Only valid while the subsystem waits for all jobs before shutting down. */
	FExoWorldGenerator* Generator = nullptr;
	/** Stage 2: generate deterministic vegetation in this worker as part of a generation job. */
	bool bGenerateVegetation = false;
	FExoVegetationGenParams VegParams;
};

struct FExoChunkJobResult
{
	FIntVector Coord = FIntVector(0, 0, 0);
	int32 LOD = 0;
	int32 Serial = 0;
	bool bGeneration = false;
	bool bSuccess = false;
	double GenMs = 0.0;
	double MeshMs = 0.0;
	double VegMs = 0.0;
	/** Stage 3: subset of MeshMs spent evaluating hydrology UV2 wetness. */
	double WetnessMs = 0.0;
	int32 WetnessVertices = 0;
	TSharedPtr<FExoChunkData> Data;
	TSharedPtr<FExoMeshBuffers> Mesh;
	TSharedPtr<FExoVegetationChunkData> VegData;
};

/** Type-erased handle hiding FAsyncTask<T> from the subsystem header. */
class FExoBuildJobHandle
{
public:
	virtual ~FExoBuildJobHandle() = default;
	virtual bool IsDone() const = 0;
	virtual void EnsureCompletion() = 0;
	virtual FExoChunkJobResult TakeResult() = 0;

	static FExoBuildJobHandle* Launch(const FExoChunkJobSpec& Spec);
};

/**
 * Owns the runtime SDF world: deterministic chunk streaming, async generation/meshing,
 * LOD selection, loaded chunk data, authoritative and remote edits, local stability queries
 * and persistent world deltas.
 */
UCLASS()
class EXOWORLD_API UExoChunkSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	// UWorldSubsystem
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaTime) override;

	// ------------------------------------------------------------------ Lifecycle
	void InitializeWorld(uint32 InSeed, const FString& InSaveSlot, bool bResetSave, bool bInAuthoritative);
	void ShutdownWorld();
	bool IsWorldInitialized() const { return bWorldInitialized; }
	bool IsAuthoritative() const { return bAuthoritative; }
	uint32 GetWorldSeed() const { return WorldSeed; }
	const FString& GetEffectiveSaveSlot() const { return EffectiveSaveSlot; }

	/** Synchronously builds all chunks in a small radius around FocusCm before the player spawns. */
	void PrimeArea(const FVector& FocusCm, int32 RadiusChunks = 1);

	/**
	 * Re-creates the physics state of every collidable chunk. Chunks primed during InitGame are
	 * cooked before the world's physics scene exists, so AExoWorldManager calls this once after
	 * play has begun. Pawns stay frozen until this has completed.
	 */
	void RefreshAllChunkCollision();

	// ------------------------------------------------------------------ Queries
	FExoWorldGenerator& GetGenerator() { return Generator; }
	const FExoWorldGenerator& GetGenerator() const { return Generator; }
	FExoSurfaceSample SampleSurface(const FVector& WorldPosCm) const;
	float GetTerrainHeightCm(float XCm, float ZCm) const;
	FVector FindSpawnPointCm() const;

	EExoMaterial GetMaterialAtWorldCm(const FVector& WorldPosCm) const;
	EExoMaterial GetSurfaceMaterial(float XCm, float ZCm) const;

	UMaterialInterface* GetMaterialInterface(EExoMaterial Material) const;
	const TArray<TObjectPtr<UMaterialInterface>>& GetMaterialInterfaces() const { return RenderMaterials; }

	// ------------------------------------------------------------------ Edits
	bool ApplyDigOp(const FExoDigOp& Op);
	FExoStabilityResult EvaluateStability(const FExoDigOp& TriggerOp) const;
	void ApplyRemoteBatch(const TArray<FExoDigOp>& Ops);

	/** Saves dirty chunk deltas. Returns number of chunk files written. */
	int32 FlushDirtyChunks();
	int32 GetDirtyOpKeyCount() const;

	// ------------------------------------------------------------------ Streaming
	void SetStreamFocus(const FVector& FocusCm);
	FVector GetStreamFocusCm() const { return StreamFocusCm; }
	bool IsAreaReadyForPawn(const FVector& LocationCm) const;
	int32 GetCurrentLODAtWorldCm(const FVector& LocationCm) const;
	int32 GetLoadedChunkCount() const { return Records.Num(); }
	int32 GetReadyChunkCount() const;
	int32 GetPendingJobCount() const { return Jobs.Num(); }
	/**
	 * Stage 5.7 OPT-WORLD: bumped every time the loaded chunk record set changes (add / remove / reset).
	 * Cheap change detector for O(records) consumers (far-terrain coverage): compare before re-collecting.
	 */
	uint64 GetRecordsRevision() const { return RecordsRevision; }
	FExoWorldStats GetStats() const;
	void SetActiveFragmentCountDebug(int32 Count, int32 PoolSize);

	void CollectLoadedChunks(TArray<FExoChunkDebugInfo>& Out) const;
	const TArray<FExoInstabilityMarker>& GetInstabilityMarkers() const { return InstabilityMarkers; }

	bool SampleLoadedSdfCm(const FVector& WorldPosCm, float& OutSdfCm) const;
	const FExoChunkData* FindLoadedChunkData(const FVector& WorldPosCm) const;

	FExoWorldPersistence* GetPersistence() { return &Persistence; }
	const FExoWorldPersistence* GetPersistence() const { return &Persistence; }

	/** Manager -> HUD feedback for the latest local stability evaluation. */
	void SetLastCollapseDebug(const FString& Reason, int32 CollapseOps);

private:
	friend class FExoVoxelWorldQuery;

	struct FChunkRecord
	{
		FIntVector Coord = FIntVector(0, 0, 0);
		int32 LOD = -1;
		int32 Serial = 0;
		bool bReady = false;
		bool bHasCollision = false;
		/** Collision was requested and applied for this chunk at its current focus distance. */
		bool bCollisionApplied = false;
		/** Stage 5.5: async collision cook is in flight; bCollisionReady becomes true when the body is installed. */
		bool bCollisionCooking = false;
		bool bCollisionReady = true;
		double CollisionCookStartReal = 0.0;
		bool bVegLoaded = false;
		/** Stage 3: UExoWaterSubsystem::OnChunkReady was delivered for this chunk (once per load). */
		bool bWaterNotified = false;
		int32 Triangles = 0;
		float LastBuildMs = 0.0f;
		TSharedPtr<FExoChunkData> Data;
		TSharedPtr<FExoVegetationChunkData> VegData;
	};

	struct FDesiredChunk
	{
		int32 LOD = 3;
		float Priority = 0.0f;
	};

	// Streaming
	void RefreshDesiredChunks();
	void RemoveUndesiredChunks();
	void ScheduleJobs();
	void PollJobs();
	void ApplyJobResult(const FExoChunkJobResult& Result);
	void RebuildChunkNow(FChunkRecord& Record);

	// Stage 4 (Agent LF) hitch fix: budgeted apply/removal queues + predictive streaming focus.
	/** A finished background job waiting for its slot in the per-frame apply budget. */
	struct FPendingApply
	{
		FExoChunkJobResult Result;
		int32 ExpectedOps = -1;
		bool bGeneration = false;
	};
	TArray<FPendingApply> PendingApplies;
	/** Chunks no longer desired; unloaded at most a few per frame instead of all at once. */
	TSet<int64> PendingRemoveKeys;
	/** Applies at most Budget heavy chunk operations (0 = unlimited within budget). Returns number applied. */
	int32 PumpPendingApplies(int32 Budget, double MaxSeconds = 1.0e9);
	/** Unloads at most Budget chunks from PendingRemoveKeys. Returns number removed. */
	int32 PumpPendingRemovals(int32 Budget);
	bool IsPendingApplyValid(const FPendingApply& Pending, bool& bOutGeneration) const;
	void ReleasePendingJobKey(int64 Key);
	/** True while the player is walking (stream focus moving): heavy work is limited to 1 chunk per frame. */
	bool IsStreamMoving() const;

	FVector LeadOffsetCm = FVector::ZeroVector;
	FVector LastFocusSampleCm = FVector::ZeroVector;
	FVector SmoothedFocusVelocity = FVector::ZeroVector;
	double LastFocusSampleTime = -1.0;
	double LastFocusMoveTime = -100.0;
	FIntVector DesiredViewCenterChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	bool bLoggedPendingRemoval = false;
	/**
	 * Stage 5.7 OPT-WORLD: dirty flag for ScheduleJobs(). ScheduleJobs() scans every record + every desired
	 * chunk; it used to run on every tick even when the streaming state was settled. It now only runs when
	 * something that can create work changed (job slot freed, record applied / removed, desired set rebuilt,
	 * focus/lead chunk changed). Always set true on any Records / ActiveJobKeys / DesiredChunks mutation.
	 */
	bool bScheduleDirty = true;
	FIntVector LastScheduleLeadChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	FIntVector LastScheduleFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	/** Stage 5.7 OPT-WORLD: bumped on every Records add/remove/reset; read by far terrain instead of polling records. */
	uint64 RecordsRevision = 1;

	FExoChunkJobSpec MakeGenerationSpec(const FIntVector& Coord, int32 LOD, int32 Serial) const;
	TArray<FExoDigOp> CollectOpsForChunk(const FIntVector& Coord) const;

	FIntVector WorldToChunkCoord(const FVector& WorldPosCm) const;
	int32 ComputeLODForChunkDistance(float ChunkDistance) const;
	bool IsCollisionWantedForCoord(const FIntVector& Coord) const;
	FVector ChunkOriginCm(const FIntVector& Coord) const;
	void GetChunkRangeForBounds(const FVector& MinCm, const FVector& MaxCm, FIntVector& OutMin, FIntVector& OutMax) const;

	// Edits
	bool ApplyDigOpInternal(const FExoDigOp& Op, TArray<int64>& OutTouchedKeys);
	void RecordOverlayOp(const FIntVector& Coord, const FExoDigOp& Op);
	void RefreshInstabilityMarkers(const FExoDigOp& Op);
	void LoadRenderMaterials();

	/** Stage 3: deliver OnChunkReady to the water subsystem once per applied chunk (defers if water is not initialised yet). */
	void NotifyWaterReadyForChunk(FChunkRecord& Record);
	/** Stage 5.5: polls in-flight async collision cooks of applied chunks; marks bCollisionReady when done. */
	void PollPendingCollisionCooks();
	TArray<int64> PendingCollisionKeys;
	bool bHasPendingWaterNotify = false;
	double LastWetnessMs = 0.0;
	int32 LastWetnessVertices = 0;

	int32 ChunkCells = 32;
	float VoxelSizeCm = 100.0f;
	float ChunkExtentCm = 3200.0f;
	uint32 WorldSeed = 0;
	bool bWorldInitialized = false;
	bool bAuthoritative = false;
	bool bCollisionSceneReady = false;

	FExoWorldGenerator Generator;
	FExoWorldPersistence Persistence;
	FString EffectiveSaveSlot;

	TMap<int64, TSharedPtr<FChunkRecord>> Records;
	TMap<int64, TObjectPtr<AExoChunkActor>> ChunkActors;
	TMap<int64, TArray<FExoDigOp>> OverlayOps;
	TSet<int64> DirtyOpKeys;
	TArray<TSharedPtr<FExoBuildJobHandle>> Jobs;
	TMap<int64, FDesiredChunk> DesiredChunks;
	TSet<int64> ActiveJobKeys;
	TMap<int64, int32> ActiveJobOpCount;
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInterface>> RenderMaterials;
	TArray<UMaterialInterface*> RenderMaterialPtrs;

	FVector StreamFocusCm = FVector::ZeroVector;
	FIntVector StreamFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	FIntVector DesiredFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	bool bDesiredDirty = true;
	float StreamRefreshTimer = 0.0f;

	uint64 OpsApplied = 0;
	int32 DebugActiveFragments = 0;
	int32 DebugFragmentPool = 0;
	FString LastCollapseReason;
	int32 LastCollapseOps = 0;
	FExoDigOp LastDig;
	bool bHasLastDig = false;
	double LastGenMs = 0.0;
	double LastMeshMs = 0.0;
	double TotalGenMs = 0.0;
	double TotalMeshMs = 0.0;
	int32 GenSamples = 0;
	int32 MeshSamples = 0;
	int32 SerialCounter = 1;
	TArray<FExoInstabilityMarker> InstabilityMarkers;
	float SavedIndicatorTimer = 0.0f;

	// Stage 5.5 streaming diagnostics (Exo.Stream.Log / -ExoStreamLog). Cheap counters are always kept; the
	// per-frame CSV (Saved/Profiling/ExoStreamLog.csv) and event logs are only produced when enabled.
	void TickStreamDiagnostics(double TickStartSeconds, double FrameGapMs, double RefreshMs, double PollMs, double RemoveMs, double ApplyMs, double ScheduleMs, int32 Applied, int32 Removed);
	/** Logs a pawn-gate transition (called from IsAreaReadyForPawn with the exact state the Character sees). */
	void LogGateTransition(bool bReady, const FVector& LocationCm) const;
	void FlushStreamCsv(bool bForce);
	mutable bool bGateWasReady = true;
	mutable bool bGateEverChecked = false;
	mutable double GateFalseStartWorld = -1.0;
	mutable double GateFalseStartReal = -1.0;
	mutable int32 GateFlickerCount = 0;
	mutable int32 GateFalseFrames = 0;
	mutable int32 GateCheckCount = 0;
	mutable int32 GateFalseCount = 0;
	double LastTickRealSeconds = 0.0;
	mutable double LastHitchLogReal = -100.0;
	mutable int32 HitchCount33 = 0;
	mutable int32 HitchCount50 = 0;
	mutable double HitchMaxMs = 0.0;
	double LastStreamTickMs = 0.0;
	double PeakStreamTickMs = 0.0;
	int32 StreamSlowTickCount = 0;
	int32 LastFrameApplied = 0;
	int32 LastFrameRemoved = 0;
	// CSV diagnostics state (game thread only).
	FString StreamCsvBuffer;
	FString StreamCsvPath;
	double StreamCsvLastFlushReal = 0.0;
	double StreamCsvOpenReal = -1.0;
	int32 StreamCsvFrames = 0;
	double StreamCsvWindowStartReal = 0.0;
	double StreamCsvWindowMaxFrame = 0.0;
	int32 StreamCsvWindowHitch25 = 0;
	int32 StreamCsvWindowHitch33 = 0;
	int32 StreamCsvWindowHitch50 = 0;
	int32 StreamCsvWindowApplied = 0;
	int32 StreamCsvWindowRemoved = 0;
};
