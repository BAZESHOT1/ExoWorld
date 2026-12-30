// ExoWorld Stage 5 — construction world subsystem (structures, blocks, placement, power/industry/item ticks, rendering).
// Contract header (integrator). Implemented by Agent GRID in Construction/ExoConstructionSubsystem.cpp.
// Network RPCs live on AExoPlayerController (Agent MP):
//   Server_ConRequest(const FExoConRequest&)  -> UExoConstructionSubsystem::HandleRequestServer(this, Req)
//   Server_ConSyncRequest()                   -> server sends one StructureSync event per structure to the requester
//   Client_ReceiveConEvent(const FExoConEvent&) -> UExoConstructionSubsystem::HandleEvent(Event)
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "ExoConstructionSubsystem.generated.h"

class AExoPlayerController;
class AExoWorldManager;
class AExoStructureActor;

UCLASS()
class EXOWORLD_API UExoConstructionSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	static UExoConstructionSubsystem* Get(const UObject* WorldContext);

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	// ------------------------------------------------------------------ state access (server + synced clients)
	const TMap<int32, TSharedPtr<FExoStructure>>& GetStructures() const { return Structures; }
	TSharedPtr<FExoStructure> FindStructure(int32 StructureId) const;
	/** Looks up a block instance + definition; nullptr-safe (returns false when missing). */
	bool GetBlock(int32 StructureId, int32 BlockIndex, const FExoBlockInstance*& OutBlock, const FExoBlockDef*& OutDef) const;
	/** Ray vs solid block cells (all placed blocks, any stage) — used for F prompt / mallet / camera aim. */
	bool TraceBlock(const FVector& OriginCm, const FVector& DirCm, float MaxDistCm, int32& OutStructureId, int32& OutBlockIndex, FVector& OutHitCm) const;
	/** Nearest functional (bFunctional) block of a structure to a world point (control panel default selection). */
	int32 FindNearestFunctionalBlock(int32 StructureId, const FVector& WorldPos) const;
	/** True when the local player's structure access allows this action (owner, public use/build or admin). */
	bool IsStructureAccessAllowed(const FExoStructure& S, const AExoPlayerController* PC, bool bForBuild) const;
	/** Power/industry/item graph totals for a structure (copied from the structure snapshot). */
	bool GetStructurePower(int32 StructureId, FExoStructure& OutCopy) const;

	// ------------------------------------------------------------------ Stage 6.0 mechanisms (rotors / pistons / hinges)
	/**
	 * Client -> server request to change one joint field (EExoJointField) of a joint block. Authority applies it immediately
	 * (validates joint block / applicable field / use access and clamps); remote clients go through Server_ConRequest.
	 */
	void RequestSetJointField(int32 StructureId, int32 BlockIndex, EExoJointField Field, float Value);
	/** True when BlockIndex is a Rotor / Piston / Hinge block: copies its joint settings + current runtime state. */
	bool GetJointBlockState(int32 StructureId, int32 BlockIndex, FExoJointSettings& OutSettings, FExoJointState& OutState) const;
	/** Stage 6.0 QA (`ExoJointBuildTest <rotor|hinge|piston>`): spawns a demo mechanism rig in front of the local player; returns the new structure id or 0. */
	int32 QaJointBuildTest(const FString& Kind);
	/** Stage 6.0 QA (`ExoBlockBuildTest`): spawns a demo structure with merged walls/plates/floors/blocks/doors/garage/window in front of the local player; returns structure id or 0. */
	int32 QaBlockBuildTest(const FString& Kind);
	/** Stage 6.0 QA (`ExoToggleBlock <Sid> <Block>`): toggles bEnabled (doors open/close) on authority. */
	bool QaToggleBlockEnabled(int32 StructureId, int32 BlockIndex);

	// ------------------------------------------------------------------ Stage 5.2 permissions (server authoritative)
	/**
	 * Pure permission rules for a player id: CanUse = owner || AccessMode >= 1 || AllowedUsePlayers.Contains(Pid);
	 * CanBuild = owner || AccessMode == 2 || AllowedBuildPlayers.Contains(Pid). OwnerPlayerId 0 counts as owned by Pid 0.
	 */
	static bool StructureAllowsUse(const FExoStructure& S, int32 PlayerId);
	static bool StructureAllowsBuild(const FExoStructure& S, int32 PlayerId);
	/** Controller wrappers (player id from PlayerState; no-PlayerState host owns unowned structures). */
	bool CanUseStructure(const FExoStructure& S, const AExoPlayerController* PC) const;
	bool CanBuildStructure(const FExoStructure& S, const AExoPlayerController* PC) const;
	/**
	 * 50 m protection: true when ANY structure owned by another player (OwnerPlayerId != 0 and != Pid) has WorldLocCm
	 * inside its block bounds expanded by 5000 cm AND the player has no build permission on that structure.
	 * Single player (NM_Standalone) is never protected.
	 */
	bool IsLocationProtectedFor(const AExoPlayerController* PC, const FVector& WorldLocCm) const;
	bool IsLocationProtectedForPlayer(int32 PlayerId, const FVector& WorldLocCm) const;

	// ------------------------------------------------------------------ Stage 5.4: pilot seat (server authoritative)
	/** Forces every seated player whose seat block disappeared to stand up (called after removals / merges / loads / ~2 Hz). */
	void ValidateSeatedPlayers();
	/** Teleports the seated player's pawn with the moving dynamic structure it sits on (called after each physics step when moved). */
	void UpdateSeatedRiders(const FExoStructure& S);

	// ------------------------------------------------------------------ requests (UI / gameplay -> server)
	/** Routes a request: applies locally on the authority, otherwise calls PC->Server_ConRequest. */
	void SendRequest(AExoPlayerController* PC, const FExoConRequest& Req);
	/** Server entry: validates, applies, records events and broadcasts them. */
	void HandleRequestServer(AExoPlayerController* PC, const FExoConRequest& Req);
	/** Applies a replicated/broadcast event on this machine (server local echo or client). */
	void HandleEvent(const FExoConEvent& Event);

	// ------------------------------------------------------------------ structure mutations (authoritative helpers used by HandleRequestServer)
	/** Creates a new structure from a first block transform (Origin = contact/lattice point, Rotation = structure axes). */
	TSharedPtr<FExoStructure> CreateStructureAuthoritative(const FVector& OriginCm, const FQuat& Rotation, int32 GridKind, int32 OwnerPlayerId);
	/** Adds a block to an existing structure (computes Cell from world transform); returns block index or INDEX_NONE. */
	int32 AddBlockAuthoritative(FExoStructure& S, FName DefId, const FVector& WorldLocCm, const FQuat& LocalRot, uint8 InitialProgress);
	/** Removes a block; splits the structure into connected components (power-block adjacency of complete blocks + any blocks
	 *  connected through incomplete blocks? — blocks connect by face adjacency regardless of stage for structure membership). */
	bool RemoveBlockAuthoritative(int32 StructureId, int32 BlockIndex, AExoPlayerController* By);
	/** Mallet upgrade hit (server): spends materials from the player's inventory, advances progress, completes at 100. */
	bool UpgradeBlockAuthoritative(int32 StructureId, int32 BlockIndex, AExoPlayerController* By);
	/** Recomputes structure connectivity (splits disconnected parts) and graph caches. Call after add/remove/complete. */
	void RebuildStructureGraph(int32 StructureId);
	/** Broadcast one event to all remote (and local) clients; also applied locally on clients only. On authority: queue for broadcast. */
	void EmitEvent(const FExoConEvent& Ev);

	// ------------------------------------------------------------------ persistence (Agent MP: Construction/ExoConstructionPersistence.cpp)
	bool SaveToDisk();
	bool LoadFromDisk();
	/**
	 * Persistence helper (Agent MP): replaces all structures with a loaded snapshot and advances NextStructureId past the
	 * highest loaded id. Inline so ExoConPersist::Load can install a parsed save file without extra .cpp coupling.
	 */
	void InstallLoadedStructures(TArray<TSharedPtr<FExoStructure>>&& InStructures)
	{
		Structures.Reset();
		int32 MaxId = 0;
		for (TSharedPtr<FExoStructure>& S : InStructures)
		{
			if (S.IsValid() && S->Id > 0)
			{
				Structures.Add(S->Id, S);
				MaxId = FMath::Max(MaxId, S->Id);
			}
		}
		NextStructureId = FMath::Max(1, MaxId + 1);
		// Stage 5.4: installed structures get fresh mass/CoM/buoyancy + grounding classification on the next dynamics tick.
		DynamicsDirtyStructures.Reset();
		// Stage 5.6: vehicle tick caches are per loaded world as well.
		LastVehicleSyncTime.Reset();
		VehicleWasSyncing.Reset();
		VehicleSyncDirtyStructures.Reset();
		QaVehicleInputUntil.Reset();
		ResetVehicleLoopCaches();
		// Stage 6.0: joint graph cache / sync throttles are per loaded world as well.
		JointGraphs.Reset();
		JointGraphSignatures.Reset();
		LastJointSyncTime.Reset();
		JointWasMoving.Reset();
		JointTickAccumulator = 0.0;
		bDynamicsClassifyAll = true;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			DynamicsDirtyStructures.Add(Pair.Key);
			// Stage 5.3: structures installed from a save must be solid for the water simulation (no-op without a water world).
			if (Pair.Value.IsValid() && Pair.Value->Blocks.Num() > 0)
			{
				NotifyWaterConstructionChanged(Pair.Value->GetBoundsWorld());
			}
		}
	}

	/** True on the authoritative machine (standalone / listen host / dedicated). */
	bool IsAuthority() const;

	// ------------------------------------------------------------------ Stage 5.6 QA hooks (console commands ExoVehSet / ExoVehInput / ExoVehBuildTest)
	/** QA: directly applies one vehicle field on the authority (validates block/field, broadcasts sync). */
	void QaVehicleSetField(int32 StructureId, int32 BlockIndex, int32 FieldInt, float Value);
	/** QA: sets driving inputs without seat validation (keeps the input alive for a short window). */
	void QaVehicleInput(int32 StructureId, float Throttle, float Steer, float Brake);
	/** QA: spawns a demo vehicle ("rover" | "hauler" | "tracked" | "bumpy" | "slope" | "water" | "stone") near the local player; returns the new structure id or 0. */
	int32 QaVehicleBuildTest(const FString& Kind);
	/** Stage 5.9 QA: teleports a vehicle structure by a world delta, zeroes velocities and forces an immediate VehicleSync. */
	void QaVehicleTeleport(int32 StructureId, float Dx, float Dy, float Dz);
	/** Stage 5.9 QA: starts/stops per-frame tracing of one vehicle (sim / actor / camera) to Saved/QA/veh_trace_<sid>.csv + log. */
	void QaVehicleTrace(int32 StructureId, float Seconds);
	/** Stage 5.9: actor of a structure (may be null on dedicated servers / before sync). Used by seat camera & riders. */
	AExoStructureActor* FindStructureActor(int32 StructureId) const;
	/** Stage 5.9: high-rate (frame-rate fixed 1/60 s) vehicle simulation loop, called every TickAuthority with real frame dt. */
	void TickVehicles(float DeltaTime);

private:
	// ---- internal helpers (Agent GRID; additive private section)
	void TickAuthority(float DeltaTime, AExoWorldManager* Manager);
	void TickClient(float DeltaTime, AExoWorldManager* Manager);
	void SimTick(float Dt);
	void SyncStructureActor(int32 StructureId);
	void DestroyStructureActor(int32 StructureId);
	void SyncAllActors();
	void PruneStaleActors();
	void MarkDirty() { bDirtySave = true; }
	void BroadcastStructureSync(int32 StructureId);
	/**
	 * Stage 5.3 watertight construction hook: notifies the water simulation (UExoWaterSubsystem::NotifyConstructionChanged)
	 * when the set of solid construction blocks changes. AffectedWorldBox = world-space box of the changed block(s)
	 * (expanded here by a 100 cm margin); no-op when there is no initialized water world.
	 */
	void NotifyWaterConstructionChanged(const FBox& AffectedWorldBox);
	/** Notifies the bounds of every current structure (world ready / water world becomes initialized / save loaded). */
	void NotifyWaterAllStructures();
	/** Finds all structures face-adjacent (transitively) to StructureId; absorbs them into the lowest id. Always emits a StructureSync. */
	int32 MergeAdjacentStructures(int32 StructureId);

	bool HandlePlaceBlock(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleUpgradeBlock(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleRemoveBlock(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleToggleBlock(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleSetBatteryMode(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleSetFilter(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleQueueRecipe(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleCancelQueue(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandlePrioritizeQueue(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleMoveItem(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleSetAccess(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleClaimStructure(AExoPlayerController* PC, const FExoConRequest& Req);
	// Stage 5.2
	bool HandleSetPlayerAccess(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleSetRespawnPoint(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleAdjustQueue(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleMoveItemBetween(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleRequestPlayerList(AExoPlayerController* PC, const FExoConRequest& Req);
	// Stage 5.4
	bool HandleSitSeat(AExoPlayerController* PC, const FExoConRequest& Req);
	// Stage 5.6 vehicle requests
	bool HandleSetVehicleSettings(AExoPlayerController* PC, const FExoConRequest& Req);
	bool HandleVehicleInput(AExoPlayerController* PC, const FExoConRequest& Req);
	// Stage 6.0 mechanism requests + joint simulation (server authority)
	bool HandleSetJointField(AExoPlayerController* PC, const FExoConRequest& Req);
	/** Authority: validates + clamps + writes one joint field of a joint block, forces a graph rebuild and syncs. */
	bool ApplyJointFieldAuthoritative(int32 StructureId, int32 BlockIndex, EExoJointField Field, float Value);
	/** Advances joint states at ~20 Hz for structures with complete joints, broadcasts StructureSync while moving. */
	void TickJoints(float Dt);
	/** Stands a seated player up beside the seat (falls back to the current pawn location when the seat is gone). */
	void StandUpFromSeat(AExoPlayerController* PC);
	/** Stage 5.4 dynamics: mass refresh, grounded/dynamic classification, buoyancy physics (10 Hz) + motion sync events. */
	void TickDynamics(float Dt);
	void MarkDynamicsDirty(int32 StructureId) { DynamicsDirtyStructures.Add(StructureId); }

	TMap<int32, TSharedPtr<FExoStructure>> Structures;
	TMap<int32, TWeakObjectPtr<AExoStructureActor>> StructureActors;
	/** Structure visual version last pushed into the actor (rebuild only when blocks/stage change). */
	TMap<int32, uint32> SyncedActorVersions;
	int32 NextStructureId = 1;
	double SimAccumulator = 0.0;
	double SaveAccumulator = 0.0;
	bool bDirtySave = false;
	bool bClientSyncRequested = false;
	double LastSyncRequestTime = -100.0;
	bool bAuthorityLoaded = false;
	bool bClientGotState = false;
	double ClientSyncStartTime = -1.0;
	double LastPowerSyncTime = -1000.0;
	double LastPruneTime = -1000.0;
	/** Seed + save slot fingerprint; a change (ExoSeed / ExoResetWorld) reloads the structures for the new world. */
	uint32 CachedWorldKey = 0;
	/** Stage 5.3: true once all existing structures were pushed into the initialized water world (reset on world change). */
	bool bWaterInitNotified = false;
	// ---- Stage 5.4 dynamic structures
	/** Structures whose mass/CoM/buoyancy/grounding must be recomputed on the next dynamics tick (after mutations). */
	TSet<int32> DynamicsDirtyStructures;
	double DynamicsMassRefreshAccumulator = 0.0;
	double DynamicsClassifyAccumulator = 0.0;
	bool bDynamicsClassifyAll = true;
	/** Last transform pushed to clients via StructureMotionSync (throttle: only emit when changed). */
	TMap<int32, FVector> LastMotionSyncOrigin;
	TMap<int32, FQuat> LastMotionSyncRotation;
	/** Last origin at which a moving dynamic structure notified the water construction masks (throttle: every 25 cm). */
	TMap<int32, FVector> LastDynamicWaterNotifyOrigin;
	// ---- Stage 5.6 vehicle tick caches
	/** World time of the last VehicleSync event emitted per structure. */
	TMap<int32, double> LastVehicleSyncTime;
	/** True while the vehicle was moving/syncing (drives the final sync when it stops). */
	TMap<int32, bool> VehicleWasSyncing;
	/** Structures whose vehicle settings changed -> force a VehicleSync on the next vehicle tick. */
	TSet<int32> VehicleSyncDirtyStructures;
	/** QA ExoVehInput override expiry (world seconds) per structure: bypasses the "no driver seated" input decay. */
	TMap<int32, double> QaVehicleInputUntil;
	// ---- Stage 5.9 high-rate vehicle loop + trace caches
	/** Per-structure accumulator for the fixed 1/60 s vehicle step. */
	TMap<int32, double> VehicleStepAccumulator;
	/** Per-structure world time of the last local actor telemetry push (throttled ~30 Hz). */
	TMap<int32, double> VehicleRuntimePushTime;
	// ---- Stage 6.0 mechanism (joint) tick caches
	/** Cached joint graph per structure (rebuilt when JointTopologySignature changes). */
	TMap<int32, ExoJoints::FExoJointGraph> JointGraphs;
	/** Signature of the structure the cached joint graph was built from. */
	TMap<int32, uint32> JointGraphSignatures;
	/** World time (FPlatformTime::Seconds) of the last joint StructureSync per structure (throttle while moving). */
	TMap<int32, double> LastJointSyncTime;
	/** True while at least one joint of the structure was moving (drives the final sync when everything stops). */
	TMap<int32, bool> JointWasMoving;
	/** Accumulator for the 20 Hz joint simulation. */
	double JointTickAccumulator = 0.0;
	/** Stage 5.9 QA trace state (per-frame sim / actor / camera sampling). */
	int32 QaVehTraceSid = 0;
	double QaVehTraceUntil = -1.0;
	double QaVehTraceStart = -1.0;
	FString QaVehTracePath;
	FString QaVehTraceBuffer;
	/** Called every Tick (authority and client): appends trace lines while a trace is active. */
	void TickVehicleTrace(float DeltaTime);
	/** Clears per-structure vehicle loop caches (called when the world changes). */
	void ResetVehicleLoopCaches();
};
