#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Stage4/ExoStage4Types.h"
#include "ExoLooseRockSubsystem.generated.h"

class AExoLooseRockWorldActor;
class AExoPlayerController;
class UExoChunkSubsystem;

/** One deterministically scattered loose rock (pure data: server and clients produce identical results). */
struct FExoLooseRockGen
{
	int32 Id = 0;
	uint8 Variant = 0;
	/** 0 = regular per-chunk scatter, 1 = guaranteed "hero" rock near the spawn point (QA / first-minute visibility). */
	uint8 Source = 0;
	/** Ground contact point minus embed depth (pivot of the rock mesh, world cm). */
	FVector LocationCm = FVector::ZeroVector;
	/** Visual / aim centre (LocationCm raised by half the rock height, world cm). */
	FVector CenterCm = FVector::ZeroVector;
	float GroundZ = 0.0f;
	float YawDeg = 0.0f;
	float Scale = 1.0f;
	float EmbedCm = 3.0f;
	/** Approximate full height of the rock at Scale 1 (cm). */
	float HeightCm = 14.0f;
};

struct FExoLooseRockStats
{
	uint32 Seed = 0;
	bool bAuthoritative = false;
	bool bInitialized = false;
	int32 LoadedChunks = 0;
	int32 PendingChunks = 0;
	int32 LoadedRocks = 0;
	int32 VisibleInstances = 0;
	int32 PickedCount = 0;
	int32 PickEventsReceived = 0;
	int32 StoneGrantedTotal = 0;
	int32 HighlightRockId = 0;
	FVector FocusCm = FVector::ZeroVector;
};

/**
 * Stage 5.1 — pure deterministic loose-rock scatter helpers (no UWorld needed; shared by the subsystem and self-tests).
 *
 * For every 32 m chunk (2D, world XY, chunk (0,0) spans [0, 3200) cm) 1..3 rocks are placed with
 * hash(WorldSeed, ChunkX, ChunkY, index, salt): uniform XY inside the chunk, terrain height from the caller,
 * embedded 2..4 cm, skipping hydrology water cells (centre + 4 cardinal probes at 140 cm) and steep slopes
 * (tan slope >= 0.6, estimated from terrain height samples at +-90 cm). Variant 0..4, random yaw 0..360,
 * scale 0.8..1.3. Chunks within 1400 cm of the spawn point additionally receive up to 4 "hero" rocks on a
 * 7..13 m ring around spawn (validated the same way) so pickable stones are visible right at the start.
 * The rock id is hash(seed, chunk, index, salt) & 0x7FFFFFFF (never 0, probed against duplicates inside
 * the chunk); the pick yield is 1 + (Id & 1) stone.
 */
namespace ExoLooseRocks
{
	constexpr int32 NumVariants = 5;
	constexpr float ChunkSizeCm = 3200.0f;
	/** Regular scatter: 1..3 rocks per chunk. */
	constexpr int32 MinRocksPerChunk = 1;
	constexpr int32 MaxRocksPerChunk = 3;
	/** Spawn hero rocks: ring 7..13 m around the spawn point. */
	constexpr int32 NumSpawnRocks = 4;
	constexpr float SpawnRingMinCm = 700.0f;
	constexpr float SpawnRingMaxCm = 1300.0f;
	constexpr float SpawnZoneHalfExtentCm = 1400.0f;
	constexpr float EmbedMinCm = 2.0f;
	constexpr float EmbedMaxCm = 4.0f;
	constexpr float ScaleMin = 0.8f;
	constexpr float ScaleMax = 1.3f;
	constexpr float MaxSlopeTan = 0.6f;
	constexpr float SlopeProbeCm = 90.0f;
	constexpr float WaterProbeCm = 140.0f;

	/** Pick radius around the local camera (cm) and aim cones (degrees; wider assist inside AssistDistCm). */
	constexpr float PickReachCm = 260.0f;
	constexpr float PickConeDegrees = 10.0f;
	constexpr float PickAssistConeDegrees = 14.0f;
	constexpr float PickAssistDistCm = 180.0f;
	/** Authoritative max camera-to-rock distance accepted by the server (cm). */
	constexpr float ServerMaxPickDistanceCm = 350.0f;

	/** Stable 64-bit hash of (seed, chunk, index, salt). */
	EXOWORLD_API uint64 Hash(uint32 Seed, int32 ChunkX, int32 ChunkY, int32 Index, uint32 Salt);
	/** Uniform float in [0, 1) from a 64-bit hash value. */
	EXOWORLD_API float Rand01(uint64 HashValue);
	/** int32 rock id: hash & 0x7FFFFFFF, never 0. */
	EXOWORLD_API int32 MakeRockId(uint64 HashValue);
	/** Deterministic stone yield of a rock: 1 + (Id & 1) -> 1 or 2. */
	EXOWORLD_API int32 PickAmountFor(int32 RockId);

	/**
	 * Scatters the rocks of one 32 m chunk. HeightAtCm(X, Y) returns terrain height in cm, IsWaterAt(X, Y)
	 * returns true when (X, Y) is inside a baseline water body. When SpawnPointCm is within 1400 cm of the
	 * chunk's XY bounds the chunk also receives the spawn hero rocks that fall inside it.
	 * Output is appended to OutRocks (caller resets). Fully deterministic and allocation-light.
	 */
	EXOWORLD_API void ScatterChunk(uint32 Seed, const FIntPoint& ChunkCoord, const FVector& SpawnPointCm,
		TFunctionRef<float(float X, float Y)> HeightAtCm, TFunctionRef<bool(float X, float Y)> IsWaterAt, TArray<FExoLooseRockGen>& OutRocks);

	/** Scatter with the real world functions (UExoChunkSubsystem height + ExoHydrology water). Used by the subsystem. */
	EXOWORLD_API void ScatterChunkWithWorld(uint32 Seed, const FIntPoint& ChunkCoord, const FVector& SpawnPointCm, const UExoChunkSubsystem* Chunks, TArray<FExoLooseRockGen>& OutRocks);

	/** True when the height field around (X, Y) passes the slope limit (tan slope < MaxSlopeTan). */
	EXOWORLD_API bool IsSlopeGentle(float CenterHeightCm, float HeightXP, float HeightXM, float HeightYP, float HeightYM);

	/** Terrain chunk coordinate containing world XY (floor division by ChunkSizeCm). */
	EXOWORLD_API FIntPoint WorldToChunk(const FVector& WorldPosCm);

	/** Transform of a rock instance (pivot = bottom centre, LocationCm / Yaw / Scale). */
	EXOWORLD_API FTransform MakeRockTransform(const FExoLooseRockGen& Rock);
}

/** Text persistence of picked loose rocks: Saved/WorldSaves/<slot>/rocks.exost (UTF-8, line based). */
namespace ExoLooseRockPersistence
{
	/** "rocks.exost" */
	EXOWORLD_API FString FileName();
	/** EXOROCK 1 <seed> <count>\nR <id>\n... (ids sorted ascending, deduplicated, > 0). */
	EXOWORLD_API FString Serialize(uint32 Seed, const TSet<int32>& PickedIds);
	/** Parses the text; returns false on a missing/invalid header or a foreign seed (OutPicked is reset first). Malformed lines are skipped. */
	EXOWORLD_API bool Parse(const FString& Text, uint32 ExpectedSeed, TSet<int32>& OutPicked);
	/** Writes the file (atomic temp + move when possible). Returns false on I/O failure. */
	EXOWORLD_API bool SaveToFile(const FString& Path, uint32 Seed, const TSet<int32>& PickedIds);
	/** Returns false when the file is missing, unreadable or belongs to another seed. */
	EXOWORLD_API bool LoadFromFile(const FString& Path, uint32 ExpectedSeed, TSet<int32>& OutPicked);
}

/**
 * STAGE 5.1 — loose rocks subsystem (server + client).
 *
 *  - Deterministic scatter around the local streaming focus: 1..3 rocks per 32 m chunk within 6 chunks
 *    (regenerated on focus change, unloaded beyond 7), rendered through AExoLooseRockWorldActor ISMs
 *    (5 components + 1 highlight shell; no per-rock actors, no collision).
 *  - Authoritative pick state: ServerPickRock() validates the rock (loaded, unpicked, camera distance
 *    <= 350 cm), marks it picked, grants `stone` x (1 + (Id & 1)) to the requester's inventory, saves
 *    rocks.exost (throttled) and notifies every remote controller via AExoPlayerController::Client_ReceiveRockPick.
 *  - Client sync: AExoPlayerController::UpdateRockSync requests Server_RequestRockSync once the world is
 *    ready; the server replays Client_ReceiveRockPick for every picked id and finishes with
 *    Client_ReceiveRockSyncDone. HandlePickEvent() applies a pick locally on any machine (idempotent).
 *  - Interaction API (Agent TOOLS / ExoInteraction): FindRockTarget(PC, Info) performs the aim query
 *    (260 cm reach, 10 deg cone, 14 deg assist within 180 cm) and drives the hover highlight shell;
 *    RequestPickRock(PC, Id) routes to the server.
 */
UCLASS()
class EXOWORLD_API UExoLooseRockSubsystem : public UTickableWorldSubsystem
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

	static UExoLooseRockSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ Lifecycle
	void InitializeWorld(uint32 InSeed, bool bInAuthoritative);
	void ShutdownWorld();
	bool IsWorldInitialized() const { return bWorldInitialized; }
	bool IsAuthoritative() const { return bAuthoritative; }
	uint32 GetWorldSeed() const { return WorldSeed; }

	// ------------------------------------------------------------------ Interaction API (Agent TOOLS / ExoInteraction)
	/**
	 * Local aim query: best unpicked loaded rock within 260 cm of the camera view that fits the aim cone
	 * (10 deg, or 14 deg assist inside 180 cm). Fills OutInfo (Kind=PickRock, KeyLabel "F",
	 * Action EXOLOC("Подобрать","Pick up"), Target EXOLOC("Камень","Stone"), SubTarget, WorldLocation,
	 * TargetId = rock id) and shows/updates the hover highlight shell. When nothing is targeted (or the UI
	 * blocks input) the highlight is hidden and OutInfo is left untouched. Returns true when a rock was found.
	 */
	bool FindRockTarget(AExoPlayerController* PC, FExoInteractionInfo& OutInfo) const;

	/** Pick entry point: authority -> ServerPickRock; client -> PC->Server_RequestPickRock(RockId). */
	void RequestPickRock(AExoPlayerController* PC, int32 RockId);

	/** Applies a confirmed pick locally on any machine (idempotent): hides the rock, records the id, clears the highlight. */
	void HandlePickEvent(int32 RockId);

	/** True when the rock is loaded near the local focus and has not been picked. */
	bool IsRockAvailable(int32 RockId) const;

	/** Server only: validates and commits a pick request (loaded, unpicked, distance <= 350 cm, rate limit), grants stone. */
	bool ServerPickRock(AExoPlayerController* Requester, int32 RockId);

	/** Server only: replays every picked id to Requester via Client_ReceiveRockPick and finishes with Client_ReceiveRockSyncDone. */
	void HandleSyncRequest(AExoPlayerController* Requester);

	// ------------------------------------------------------------------ Queries / QA
	bool GetRockById(int32 RockId, FExoLooseRockGen& OutRock) const;
	bool FindNearestRock(const FVector& PositionCm, float MaxDistanceCm, FExoLooseRockGen& OutRock, float& OutDistCm) const;
	/** Up to MaxCount nearest unpicked loaded rocks to PositionCm within MaxDistanceCm, sorted nearest first (QA log). */
	void CollectNearestRocks(const FVector& PositionCm, float MaxDistanceCm, int32 MaxCount, TArray<FExoLooseRockGen>& OutRocks, TArray<float>& OutDistsCm) const;
	int32 NumLoadedRocks() const { return LoadedRocks.Num(); }
	/** Stage 5.5 QA: number of loose-rock instances still in their spawn-in growth phase. */
	int32 GetGrowingInstanceCount() const;
	/** Stage 5.5 QA: unloads and reloads the rock chunks within RadiusChunks of the local focus (observe/capture scale-in). */
	void DebugRegrowNearFocus(int32 RadiusChunks);
	int32 NumChunks() const { return Chunks.Num(); }
	int32 NumPickedRocks() const { return PickedRocks.Num(); }
	bool IsPicked(int32 RockId) const { return PickedRocks.Contains(RockId); }
	int32 GetHighlightRockId() const;
	AExoLooseRockWorldActor* GetWorldActor() const { return WorldActor; }
	FExoLooseRockStats GetStats() const;

	// ------------------------------------------------------------------ Persistence (Saved/WorldSaves/<slot>/rocks.exost)
	/** Writes the picked ids to rocks.exost (authority only). Returns true on success. */
	bool SaveToDisk();
	/** Loads picked ids from rocks.exost (authority only; replaces PickedRocks). Returns true when records were loaded. */
	bool LoadFromDisk();
	bool IsDirty() const { return bDirty; }

private:
	struct FChunkRuntime
	{
		FIntPoint Coord = FIntPoint(0, 0);
		TArray<FExoLooseRockGen> Rocks;
	};

	struct FLoadedRock
	{
		FExoLooseRockGen Gen;
		int64 ChunkKey = 0;
	};

	// streaming
	void TickStreaming(float DeltaSeconds);
	void RefreshDesiredChunks(const FVector& Focus);
	bool BuildChunk(const FIntPoint& Coord);
	void UnloadChunk(int64 Key);
	void AddRockVisual(const FExoLooseRockGen& Rock);
	void RemoveRockVisual(int32 RockId);
	void SetHighlightRock(int32 RockId) const;
	FVector ComputeFocus() const;
	void EnsureWorldActor();
	AExoPlayerController* FindLocalController() const;
	static int64 PackChunk(const FIntPoint& C) { return (static_cast<int64>(static_cast<uint32>(C.X)) << 32) | static_cast<int64>(static_cast<uint32>(C.Y)); }
	static int32 ChebyshevDistance(const FIntPoint& A, const FIntPoint& B) { return FMath::Max(FMath::Abs(A.X - B.X), FMath::Abs(A.Y - B.Y)); }

	UPROPERTY(Transient)
	TObjectPtr<AExoLooseRockWorldActor> WorldActor;

	TMap<int64, FChunkRuntime> Chunks;
	TMap<int32, FLoadedRock> LoadedRocks;
	/** Authoritative picked set; on clients it mirrors the received pick events + sync snapshot. */
	TSet<int32> PickedRocks;
	TArray<FIntPoint> PendingChunks;

	FIntPoint FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	FVector SpawnPointCm = FVector::ZeroVector;
	uint32 WorldSeed = 0;
	bool bWorldInitialized = false;
	bool bAuthoritative = false;
	FString SlotDir;

	int32 ViewRadiusChunks = 6;
	int32 MaxChunkBuildsPerTick = 24;
	double StreamRefreshTimer = 0.0;
	bool bLogStreamingDone = false;

	// persistence
	bool bDirty = false;
	double LastSaveRealTime = -1000.0;

	// pick rate limit (per requester, real time seconds)
	TMap<TWeakObjectPtr<AExoPlayerController>, double> LastPickRealTime;

	// stats
	int32 PickEventsReceived = 0;
	int32 StoneGrantedTotal = 0;
};
