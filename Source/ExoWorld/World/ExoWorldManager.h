#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Core/ExoTypes.h"
#include "Networking/ExoNetTypes.h"
#include "Networking/ExoVegEvents.h"
#include "Trees/ExoTreeTypes.h"
#include "Water/ExoWaterTypes.h"
#include "ExoWorldManager.generated.h"

class UExoChunkSubsystem;
class UVegetationSubsystem;
class UExoWaterSubsystem;
class AExoDebrisField;
class AExoPlayerController;
class UExoTreeSubsystem;

/**
 * Replicated world authority.
 *
 * Server / standalone: owns the world seed, the monotonically increasing operation sequence,
 * the in-memory op log, validation of client dig requests, local stability/collapse handling,
 * debris spawning and persistence flushing. Confirmed edits are sent as compact FExoDeltaBatch
 * packets (no geometry) through each client's PlayerController.
 *
 * Client: receives the replicated seed, initializes its local deterministic chunk world, asks
 * the server for missing ops and applies incoming batches. Late joiners use the same ordered
 * batch stream as live players.
 */
UCLASS()
class EXOWORLD_API AExoWorldManager : public AActor
{
	GENERATED_BODY()

public:
	AExoWorldManager();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	static AExoWorldManager* Find(const UWorld* World);

	/** Server/standalone entry point (called by AExoGameMode before players spawn). */
	void InitializeWorld(uint32 InSeed, const FString& InSaveSlot, bool bResetSave);

	/** True once the seed is known locally and the local chunk subsystem is initialized. */
	bool IsWorldReady() const;
	bool IsAuthoritative() const;
	uint32 GetWorldSeed() const { return WorldSeed; }
	FString GetSaveSlot() const;
	FVector GetSpawnPointCm() const;
	UExoChunkSubsystem* GetSubsystem() const;
	AExoDebrisField* GetDebrisField() const { return DebrisField; }
	uint32 GetServerSequence() const { return ServerSequence; }
	int32 GetOpLogCount() const { return OpLog.Num(); }
	int32 GetPendingNetBatchCount() const;
	uint32 GetServerVegSequence() const { return VegSequence; }
	int32 GetVegLogCount() const { return VegEventLog.Num(); }

	// ------------------------------------------------------------------ Stage 2 vegetation
	/** Server-only: validates and applies one axe hit, emits compact vegetation events. */
	void AuthoritativeAxeHit(uint64 TargetId, EVegTargetKind TargetKind, const FVector& HitPoint, const FVector& HitDirection, float Damage, uint8 Seed, AExoPlayerController* Requester);
	/** Server-only: called from AExoPlayerController::Server_RequestVegSync. */
	void HandleVegSyncRequest(AExoPlayerController* Requester, uint32 ClientLastVegSequence);
	/** Server-only: assigns sequences, appends to the veg log and queues for replication/persistence. */
	void SubmitVegetationEvents(TArray<FExoVegEvent>& Events);
	/** Client-side: apply a deduped batch of confirmed vegetation events. */
	void ApplyClientVegBatch(const FExoVegEventBatch& Batch);
	/** Server/standalone: flush dirty vegetation delta files. */
	void SaveVegDirty();

	// ------------------------------------------------------------------ Stage 4 Black Alder trees
	/** Server-only: forwards a live tree event (damage / fell / settled) to every remote client. */
	void BroadcastTreeEvent(const FExoTreeNetEvent& Event);
	/** Server-only: called from AExoPlayerController::Server_RequestTreeSync; sends the modified-tree snapshot. */
	void HandleTreeSyncRequest(AExoPlayerController* Requester);

	// ------------------------------------------------------------------ Stage 3 water
	/** Server-only: assigns sequences, appends to the water journal, updates the chunk overlay and persistence dirty set. */
	void SubmitWaterEvents(TArray<FExoWaterEvent>& Events);
	/** Server-only: called from AExoPlayerController::Server_RequestWaterSync. */
	void HandleWaterSyncRequest(AExoPlayerController* Requester, uint32 ClientLastWaterSequence);
	/** Client-side: apply a deduped batch of confirmed water events. */
	void ApplyClientWaterBatch(const FExoWaterEventBatch& Batch);
	/** Server/standalone: flush dirty water delta files (w_*.exow). */
	void SaveWaterDirty();
	uint32 GetServerWaterSequence() const { return WaterSequence; }
	int32 GetWaterLogCount() const { return WaterEventLog.Num(); }
	int32 GetDirtyWaterKeyCount() const { return DirtyWaterKeys.Num(); }
	bool IsWaterLoggedTruncated() const { return bWaterLoggedTruncated; }

	/**
	 * Server-only. Validates and applies a client dig request, evaluates local stability, spawns
	 * debris and appends confirmed ops to the outbound batch stream. Safe in standalone.
	 */
	void AuthoritativeApplyDig(const FExoDigOp& ClientOp, AExoPlayerController* Requester);

	/**
	 * Server/standalone-only: applies an additive soil fill op (FillSphere / FillCapsule), e.g. a
	 * dam/embankment. Assigns the server sequence, clamps the shape, applies it through the chunk
	 * subsystem (which persists, remeshes and notifies vegetation/water), appends it to the op log
	 * so it replicates to clients through the normal delta batch stream, and skips stability/debris
	 * (adding soil never collapses). Remote mining requests can never create fill profiles.
	 */
	void AuthoritativeApplyFill(const FExoDigOp& FillOp);

	/** Server-only: called from AExoPlayerController::Server_RequestWorldSync. */
	void HandleSyncRequest(AExoPlayerController* Requester, uint32 ClientLastSequence);

	/** Client-side apply after dedupe in PlayerController. */
	void ApplyClientBatch(const FExoDeltaBatch& Batch);

	/** Server/standalone: force writing dirty chunk deltas. */
	void SaveNow();

	/** Standalone debug: restart the world with a new seed (new save slot) and re-prime spawn. */
	bool RegenerateWorld(uint32 NewSeed, bool bResetSave);

private:
	UFUNCTION()
	void OnRep_ReplicatedWorld();

	void InitializeAuthoritative(uint32 InSeed, const FString& InSaveSlot, bool bResetSave);
	void InitializeAsClient(uint32 InSeed, const FString& InSlot);
	void EnsureDebrisField();
	void RebuildServerOpLogFromSave();
	static int32 FindFirstOpIndexAfter(const TArray<FExoDigOp>& Log, uint32 Sequence);
	void RebuildVegLogFromSave();
	void SaveVegDirty_Internal();
	UVegetationSubsystem* GetVeg() const;
	void RebuildWaterLogFromSave();
	void SaveWaterDirty_Internal();
	void TrimWaterEventLog();
	UExoWaterSubsystem* GetWater() const;
	void FlushNetQueues();
	void SendOpsToPlayer(AExoPlayerController* PC, struct FExoPlayerNetState& State);
	FVector ComputeStreamFocus() const;

	UPROPERTY(ReplicatedUsing = OnRep_ReplicatedWorld)
	uint32 ReplicatedSeed = 0;

	UPROPERTY(Replicated)
	FString ReplicatedSlot;

	UPROPERTY(Transient)
	TObjectPtr<AExoDebrisField> DebrisField;

	struct FExoPlayerNetState
	{
		TWeakObjectPtr<AExoPlayerController> Controller;
		int32 NextOpIndexToSend = 0;
		bool bSyncRequested = false;
		bool bSyncInfoSent = false;
		double LastSendTime = -1.0;

		// Stage 2 vegetation event stream
		int32 NextVegEventIndex = 0;
		bool bVegSyncRequested = false;
		bool bVegSyncInfoSent = false;

		// Stage 3 water event stream (independent sequence and backlog)
		int32 NextWaterEventIndex = 0;
		bool bWaterSyncRequested = false;
		bool bWaterSyncInfoSent = false;
	};

	TMap<TWeakObjectPtr<AExoPlayerController>, FExoPlayerNetState> PlayerNetStates;

	// Authoritative state
	uint32 WorldSeed = 0;
	bool bServerInitialized = false;
	uint32 ServerSequence = 0;
	TArray<FExoDigOp> OpLog;
	bool bLoggedTruncated = false;
	TMap<TWeakObjectPtr<AExoPlayerController>, double> LastDigRequestTime;

	// Stage 2 vegetation log / persistence / rate limits
	uint32 VegSequence = 0;
	TArray<FExoVegEvent> VegEventLog;
	bool bVegLoggedTruncated = false;
	TMap<int64, TArray<FExoVegEvent>> VegOverlayByChunk;
	TSet<int64> DirtyVegKeys;
	TMap<TWeakObjectPtr<AExoPlayerController>, double> LastAxeRequestTime;

	// Stage 3 water journal / persistence (sequences are regenerated from saved deltas on restart)
	uint32 WaterSequence = 0;
	TArray<FExoWaterEvent> WaterEventLog;
	bool bWaterLoggedTruncated = false;
	TMap<int64, TArray<FExoWaterEvent>> WaterOverlayByChunk;
	TSet<int64> DirtyWaterKeys;

	// Client state
	bool bClientWorldInitialized = false;
	bool bCollisionRefreshed = false;

	double NetFlushAccumulator = 0.0;
	double AutoSaveAccumulator = 0.0;
	double NetFlushInterval = 0.05;
	int32 MaxOpsPerNetBatch = 22;
	int32 MaxBatchesPerFlushPerPlayer = 2;
	int32 MaxWaterBatchesPerFlushPerPlayer = 3;
};
