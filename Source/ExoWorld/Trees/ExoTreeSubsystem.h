#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Trees/ExoTreeTypes.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "ExoTreeSubsystem.generated.h"

class AExoTreeWorldActor;
class AExoAlderActor;
class AExoStickPileActor;
class AExoPlayerController;
class UMaterialParameterCollection;
class UMaterialParameterCollectionInstance;

/**
 * STAGE 4 — Black Alder tree subsystem (server + client).
 *
 * Replaces the old tree layer of UVegetationSubsystem. Owns:
 *  - deterministic tree streaming around the local focus: generates FExoTreeGenEntry lists per
 *    32 m chunk (time-sliced, nearest chunks first), keeps them in AExoTreeWorldActor HISM
 *    components and unloads chunks beyond the quality view radius;
 *  - authoritative chopping state: ApplyAxeHit() applies damage / felling, computes the terrain
 *    aware rest pose, spawns AExoAlderActor for damaged / falling / felled trees, grants wood_log
 *    through the Stage 4 inventory, persists trees.exot and broadcasts FExoTreeNetEvent;
 *  - client replication: ApplyNetEvent() (live + replay), SendSyncTo() (late join snapshot);
 *  - axe target queries: TraceAxeTarget() (exact ray vs trunk + aim assist) and FindNearestTree();
 *  - wind bridge: feeds the Megaplant MPC_GlobalFoliageActor wind parameters from ExoWindSubsystem
 *    (the pack materials read this collection for their SimpleWind vertex animation).
 */
UCLASS()
class EXOWORLD_API UExoTreeSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaTime) override;

	static UExoTreeSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ Lifecycle
	void InitializeWorld(uint32 InSeed, bool bInAuthoritative);
	void ShutdownWorld();
	bool IsWorldInitialized() const { return bWorldInitialized; }
	bool IsAuthoritative() const { return bAuthoritative; }
	uint32 GetWorldSeed() const { return WorldSeed; }

	// ------------------------------------------------------------------ Queries (server + client local)
	/** Ray vs standing/damaged trunk cylinders with aim assist; fills the HUD-ready FExoAxeTarget. */
	bool TraceAxeTarget(const FVector& OriginCm, const FVector& Direction, float MaxDistanceCm, FExoAxeTarget& OutTarget) const;
	/** Nearest standing/damaged tree whose trunk surface is within MaxDistanceCm of PositionCm. */
	bool FindNearestTree(const FVector& PositionCm, float MaxDistanceCm, FExoAxeTarget& OutTarget) const;
	bool GetTreeInfo(uint64 TreeId, FExoTreeInfo& OutInfo) const;
	int32 NumLoadedTrees() const { return LoadedTrees.Num(); }
	/** Stage 5.5 QA: number of tree instances still in their spawn-in growth phase. */
	int32 GetGrowingInstanceCount() const;
	/** Stage 5.5 QA: unloads and reloads the tree chunks within RadiusChunks of the local focus (observe/capture spawn-in growth). */
	void DebugRegrowNearFocus(int32 RadiusChunks);
	/** Stage 5.5 QA: number of streamed chunks currently pending build. */
	int32 GetPendingChunkCount() const { return PendingChunks.Num(); }
	FExoTreeStats GetStats() const;
	bool IsActorFalling(uint64 TreeId) const;

	// ------------------------------------------------------------------ Authoritative edits (server / standalone)
	/** Applies one validated axe hit. Returns true when damage was applied. */
	bool ApplyAxeHit(uint64 TreeId, const FVector& HitPointCm, const FVector& HitDirection, float Damage, uint8 Seed, AExoPlayerController* Requester);
	/** Server debug: force a tree to fall toward FallYawDegrees without resource rewards. */
	bool DebugFellTree(uint64 TreeId, float FallYawDegrees);

	// ------------------------------------------------------------------ Felled-trunk harvesting (F key)
	/**
	 * Finds the felled log under the player's view within ReachCm: looks at every lying trunk with logs
	 * remaining and returns the best (closest to the view ray / within reach) target.
	 */
	bool FindHarvestTarget(const FVector& ViewLoc, const FVector& ViewDir, float ReachCm, FExoTreeInfo& OutInfo, uint64& OutTreeId) const;
	/** View-independent check used by the server: closest point on the lying trunk to Pos and its distance. */
	bool ComputeTrunkNearPoint(uint64 TreeId, const FVector& Pos, FVector& OutPoint, float& OutDistCm) const;
	/** Client entry point: harvests one log (bAll = false, plain F) or all remaining logs + sticks (bAll = true, Shift+F); server-authoritative. */
	void RequestHarvestLog(AExoPlayerController* PC, uint64 TreeId, bool bAll = false);
	/** Server: validates reach / cooldown / inventory, grants wood_log x1 + stick x1..2, removes the trunk after the last log and leaves a stick pile. */
	bool ServerHarvestLog(AExoPlayerController* PC, uint64 TreeId);
	/** Stage 5.5 (Agent PICKUPS): server take-all — grants ALL remaining logs (+ sticks) in one press (partial take when the inventory fills up), removes the trunk after the last log and leaves the stick pile. */
	bool ServerHarvestLogsAll(AExoPlayerController* PC, uint64 TreeId);
	/** Client entry point: picks up the whole stick pile (bAll = true, default / Shift+F) or one stick (bAll = false, plain F). */
	void RequestPickupStickPile(AExoPlayerController* PC, uint64 TreeId, bool bAll = true);
	/** Server: bAll = true grants `stick` x StickCount, marks the pile looted and destroys the actor; bAll = false grants
	 *  `stick` x1 and decrements the pile (looted/destroyed only when it reaches 0). */
	bool ServerPickupStickPile(AExoPlayerController* PC, uint64 TreeId, bool bAll = true);
	AExoStickPileActor* FindStickPile(uint64 TreeId) const;
	/** Deterministic world position of the stick pile of a harvested tree (near the butt end). */
	FVector ComputePileLocation(const FExoTreeMod& Mod) const;

	// ------------------------------------------------------------------ Replication
	void ApplyNetEvent(const FExoTreeNetEvent& Event);
	void SendSyncTo(AExoPlayerController* Requester);
	/** Server-only: sends Event to every remote (non-local) player controller. */
	void BroadcastEvent(const FExoTreeNetEvent& Event);

	// ------------------------------------------------------------------ Persistence
	/** Writes trees.exot (server only, atomic temp+replace). Returns true on success. */
	bool SaveToDisk();
	/** Loads trees.exot into Mods (server only). Returns true when records were loaded. */
	bool LoadFromDisk();
	bool IsDirty() const { return bDirty; }
	void ExportMods(TArray<FExoTreeMod>& OutMods) const;
	/** Restores mod records (used by tests and save slot reset). */
	void ImportMods(const TArray<FExoTreeMod>& InMods);
	/** Drops all modified records and refreshes visuals (QA / ResetSave). */
	void ResetAllTrees();

private:
	struct FLoadedTree
	{
		FExoTreeGenEntry Gen;
		FIntPoint Chunk = FIntPoint(0, 0);
	};

	struct FChunkRuntime
	{
		FIntPoint Coord = FIntPoint(0, 0);
		TArray<uint64> TreeIds;
	};

	// streaming
	void TickStreaming(float DeltaSeconds);
	void RefreshDesiredChunks(const FVector& Focus);
	void BuildChunk(const FIntPoint& Coord);
	void UnloadChunk(int64 Key);
	FVector ComputeFocus() const;
	void EnsureWorldActor();
	void TickWind(float DeltaSeconds);
	void EnsureWindCollection();
	static int64 PackChunk(const FIntPoint& C) { return (static_cast<int64>(static_cast<uint32>(C.X)) << 32) | static_cast<int64>(static_cast<uint32>(C.Y)); }
	static int32 ChebyshevDistance(const FIntPoint& A, const FIntPoint& B) { return FMath::Max(FMath::Abs(A.X - B.X), FMath::Abs(A.Y - B.Y)); }

	// mods / actors
	FExoTreeMod MakeModFromGen(const FExoTreeGenEntry& Gen) const;
	FExoTreeInfo MakeInfo(const FLoadedTree& Tree) const;
	EExoTreeState GetTreeState(uint64 TreeId) const;
	bool ComputeRestTransform(const FExoTreeGenEntry& Gen, float FallYawDeg, FVector& OutLoc, FRotator& OutRot) const;
	FExoTreeNetEvent MakeEvent(const FExoTreeMod& Mod, EExoTreeEventType Type, bool bSilent) const;
	AExoAlderActor* SpawnActor(const FLoadedTree& Tree, const FExoTreeMod& Mod);
	void RemoveActorForTree(uint64 TreeId);
	void RemoveVisualForTree(uint64 TreeId);
	/** Makes the actor state match Mods[TreeId] for a loaded tree (damaged standing / falling / resting). */
	void SyncActorForTree(uint64 TreeId, bool bJustFelledLive, bool bPlayFx, uint8 HitSeed);
	void OnActorSettled(AExoAlderActor* Actor, uint64 TreeId, const FVector& RestLoc, const FRotator& RestRot);
	void MarkDirty() { bDirty = true; }
	AExoPlayerController* FindLocalController() const;

	// collision (pooled blocking trunk capsules near the local player)
	void RefreshCollidersNow();
	// stick piles
	void SpawnStickPileIfNeeded(uint64 TreeId);
	void DestroyStickPile(uint64 TreeId);

	UPROPERTY(Transient)
	TObjectPtr<AExoTreeWorldActor> WorldActor;

	UPROPERTY(Transient)
	TMap<uint64, TObjectPtr<AExoAlderActor>> Actors;

	/** Stick piles spawned by this (authoritative) subsystem, keyed by tree id. */
	UPROPERTY(Transient)
	TMap<uint64, TObjectPtr<AExoStickPileActor>> StickPiles;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialParameterCollection> WindMPC;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialParameterCollectionInstance> WindMPCInstance;

	TMap<int64, FChunkRuntime> Chunks;
	TMap<uint64, FLoadedTree> LoadedTrees;
	TMap<uint64, FExoTreeMod> Mods;

	uint32 WorldSeed = 0;
	bool bWorldInitialized = false;
	bool bAuthoritative = false;
	FString SlotDir;

	// streaming
	FIntPoint FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	FVector SpawnClearPos = FVector(0.0, 0.0, -1.0e9);
	TArray<FIntPoint> PendingChunks;
	double StreamTimer = 0.0;
	int32 ViewRadiusChunks = 6;
	float FarCullCm = 18500.0f;
	int32 MaxChunkBuildsPerTick = 2;

	// wind (QA override via -AlderWind=strength,speed,noise,tiling on the command line)
	double WindTimer = 0.0;
	bool bWindCollectionFailed = false;
	bool bHasWindOverride = false;
	float WindOverrideStrength = 0.6f;
	float WindOverrideSpeed = 0.08f;
	float WindOverrideNoise = 2.0f;
	float WindOverrideTiling = 0.5f;

	// collider refresh
	double ColliderTimer = 0.0;
	int32 LastColliderLogCount = -1;

	// persistence
	bool bDirty = false;
	double LastSaveRealTime = -1000.0;
	double LastSaveWorldTime = -1000.0;

	// rate limit (per requester)
	TMap<TWeakObjectPtr<AExoPlayerController>, double> LastHitRealTime;
	TMap<TWeakObjectPtr<AExoPlayerController>, double> LastHarvestRealTime;

	// stats
	double LastChunkGenMs = 0.0;
	double TotalChunkGenMs = 0.0;
	int32 ChunkGenSamples = 0;
	int32 WoodGrantedTotal = 0;
	int32 LastWoodYield = 0;
	int32 LogsHarvestedTotal = 0;
	int32 SyncEventsSent = 0;
	double LastStreamTickMs = 0.0;
};
