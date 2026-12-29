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
		// Stage 5.3: structures installed from a save must be solid for the water simulation (no-op without a water world).
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			if (Pair.Value.IsValid() && Pair.Value->Blocks.Num() > 0)
			{
				NotifyWaterConstructionChanged(Pair.Value->GetBoundsWorld());
			}
		}
	}

	/** True on the authoritative machine (standalone / listen host / dedicated). */
	bool IsAuthority() const;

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
};
