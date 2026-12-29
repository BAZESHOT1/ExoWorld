#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "Core/ExoTypes.h"
#include "Engine/NetSerialization.h"
#include "Networking/ExoNetTypes.h"
#include "Networking/ExoNetSyncTracker.h"
#include "Networking/ExoVegEvents.h"
#include "Water/ExoWaterTypes.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoChatComponent.h"
#include "Stage4/ExoProfileComponent.h"
#include "Stage4/ExoBuildComponent.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoBaseSummary.h"
#include "Character/ExoSeatControl.h"
#include "Trees/ExoTreeTypes.h"
#include "ExoPlayerController.generated.h"

class AExoWorldManager;
class AExoPlayerCharacter;

/**
 * Player controller for ExoWorld.
 *
 * Networking responsibilities (server <-> client world edit replication):
 *  - Client -> Server: Server_RequestDig (validated dig request), Server_RequestWorldSync (backlog request).
 *  - Server -> Client: Client_ReceiveDeltaBatch (ordered reliable edit packets), Client_ReceiveSyncInfo (sync summary).
 *  - RequestDig() picks local application on the authority and Server_RequestDig on clients.
 *  - Incoming batches are deduplicated / gap-checked with FExoNetSyncTracker, then forwarded to
 *    AExoWorldManager::ApplyClientBatch(). Sequences <= LastReceivedSequence are ignored.
 *
 * Local UI responsibilities: menu (Esc), debug overlay (F3), HUD visibility (F1), debug view cycle (F4),
 * quick save (F5), screenshot (F12), toast messages, and the Exo* exec console commands.
 */
UCLASS()
class EXOWORLD_API AExoPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	AExoPlayerController();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;
	/** Stage 5.5 (Agent COMMANDS): local input handling for creative double-tap flight and gravity-free flying. */
	virtual void PlayerTick(float DeltaSeconds) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void SetupInputComponent() override;

	/** Stage 4 components (created in the constructor; replicated to the owning client). */
	UExoInventoryComponent* GetInventory() const { return Inventory; }
	UExoChatComponent* GetChat() const { return Chat; }
	UExoProfileComponent* GetProfile() const { return Profile; }
	UExoBuildComponent* GetBuildSystem() const { return BuildSystem; }

	// ==================================================================== Networking RPC contract
	/** Client -> Server: ask the authority to validate and apply a dig operation. */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestDig(const FExoDigOp& Op);

	/** Client -> Server: request all confirmed operations after ClientLastSequence. */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestWorldSync(uint32 ClientLastSequence);

	/** Server -> Client: ordered reliable packet of confirmed dig operations. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveDeltaBatch(const FExoDeltaBatch& Batch);

	/** Server -> Client: summary sent when the backlog has been flushed to the client. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveSyncInfo(const FExoWorldSyncInfo& Info);

	/**
	 * Gameplay entry point for a dig: applied immediately on the authority (standalone / listen host),
	 * otherwise sent to the server through Server_RequestDig.
	 */
	void RequestDig(const FExoDigOp& Op);

	// ==================================================================== Vegetation RPC contract (Stage 2)
	/**
	 * Gameplay entry point for an axe hit: applied immediately on the authority (standalone / listen
	 * host), otherwise sent to the server through Server_RequestAxeHit.
	 */
	void RequestAxeHit(uint64 TargetId, EVegTargetKind TargetKind, const FVector& HitPoint, const FVector& HitDirection, float Damage, uint8 Seed);

	/** Client -> Server: validated axe hit intent (authority does range / rate / health checks). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestAxeHit(uint64 TargetId, EVegTargetKind TargetKind, FVector_NetQuantize HitPoint, FVector_NetQuantizeNormal HitDirection, float Damage, uint8 Seed);

	/** Client -> Server: request all vegetation events after LastVegSequence (sent once terrain sync completed). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestVegSync(uint32 LastVegSequence);

	/** Server -> Client: ordered reliable packet of confirmed vegetation events. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveVegEventBatch(const FExoVegEventBatch& Batch);

	/** Server -> Client: vegetation sync summary (frontier of the event log). */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveVegSyncInfo(const FExoVegSyncInfo& Info);

	// ==================================================================== Vegetation sync stats (HUD / debug)
	/** Highest contiguous vegetation event sequence applied on this client (0 on a fresh world). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetLastReceivedVegSequence() const { return static_cast<int32>(LastReceivedVegSequence); }

	/** True on the authority, or on a client once the vegetation sync summary arrived and the backlog was applied. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsVegSyncComplete() const { return HasAuthority() || bVegSyncComplete; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetVegEventsReceived() const { return VegEventsReceived; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetVegBatchesReceived() const { return VegBatchesReceived; }

	/** Latest vegetation event sequence known on the server (from SyncInfo / batch headers). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetLatestVegSequence() const { return static_cast<int32>(LatestVegSequence); }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool HasPendingVegSyncRequest() const { return bVegSyncRequested; }

	// ==================================================================== Black Alder tree RPC contract (Stage 4)
	/** Server -> Client: live or replay Black Alder tree event (damage / fell / settled). */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveTreeEvent(const FExoTreeNetEvent& Event);

	/** Server -> Client: late-join snapshot of all modified Black Alder trees (one event per modified tree). */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveTreeSync(const TArray<FExoTreeNetEvent>& Events, uint32 InWorldSeed);

	/** Client -> Server: request the full modified-tree snapshot once the world is ready. */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestTreeSync();

	/** Client -> Server: harvest ONE log (bAll = false, plain F) or ALL remaining logs + sticks (bAll = true, Shift+F) from a felled Black Alder trunk (validated by UExoTreeSubsystem). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestTreeHarvest(uint64 TreeId, bool bAll);

	/** Client -> Server: pick up ONE stick (bAll = false, plain F) or the whole stick pile (bAll = true, Shift+F) left by a fully harvested Black Alder. */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestStickPilePickup(uint64 TreeId, bool bAll);

	// ==================================================================== Pickup feed RPC contract (Stage 5.5, Agent PICKUPS)
	/**
	 * Server -> owner client: item stacks that were just picked up (manual / auto-pickup / take-all tree logs / loose
	 * rocks / dismantle refund) for the top-of-screen feed. Locally executed on the host through the UI subsystem.
	 */
	UFUNCTION(Client, Reliable)
	void Client_ReceivePickupFeed(const TArray<FExoItemStack>& Items);

	/** True on the authority, or on a client once the tree sync snapshot arrived. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsTreeSyncComplete() const { return HasAuthority() || bTreeSyncComplete; }

	/** Number of tree events (live + snapshot) applied on this client. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetTreeEventsReceived() const { return TreeEventsReceived; }

	// ==================================================================== Water RPC contract (Stage 3)
	/** Client -> Server: request all water events after LastWaterSequence (sent once vegetation sync completed). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestWaterSync(uint32 LastWaterSequence);

	/** Server -> Client: ordered reliable packet of confirmed water events. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveWaterEventBatch(const FExoWaterEventBatch& Batch);

	/** Server -> Client: water journal sync summary (frontier of the event log). */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveWaterSyncInfo(const FExoWaterSyncInfo& Info);

	// ==================================================================== Water sync stats (HUD / debug)
	/** Highest contiguous water event sequence applied on this client (0 on a fresh world). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetLastReceivedWaterSequence() const { return static_cast<int32>(LastReceivedWaterSequence); }

	/** True on the authority, or on a client once the water sync summary arrived and the backlog was applied. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsWaterSyncComplete() const { return HasAuthority() || bWaterSyncComplete; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetWaterEventsReceived() const { return WaterEventsReceived; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetWaterBatchesReceived() const { return WaterBatchesReceived; }

	/** Latest water event sequence known on the server (from SyncInfo / batch headers). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetLatestWaterSequence() const { return static_cast<int32>(LatestWaterSequence); }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool HasPendingWaterSyncRequest() const { return bWaterSyncRequested; }

	// ==================================================================== Construction RPC contract (Stage 5)
	/** Client -> Server: validated construction request (place / upgrade / remove / toggle / battery / filter / queue / move item / access). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_ConRequest(const FExoConRequest& Req);

	/** Client -> Server: request a full structure snapshot (one StructureSync event per structure, to this requester only). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_ConSyncRequest();

	/** Server -> Client: construction event; StructureSync carries the whole structure JSON in Blob. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveConEvent(const FExoConEvent& Event);

	// ==================================================================== Base panel / respawn RPC contract (Stage 5.2)
	/** Client -> Server: send the player list (online PCs + offline ids from access lists) to the requester. */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestPlayerList();

	/** Server -> Client: player list answer for the base access page (also cached in GetCachedPlayerList()). */
	UFUNCTION(Client, Reliable)
	void Client_ReceivePlayerList(const TArray<FExoPlayerInfo>& Players);

	/** Client -> Server: while dead, re-send the respawn options (late join / relog / reopen). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestSpawnOptions();

	/** Server -> Client: show the death / spawn-select screen with the given options. */
	UFUNCTION(Client, Reliable)
	void Client_ShowSpawnSelect(const TArray<FExoSpawnOption>& Options);

	/** Client -> Server: respawn at the chosen option (StructureId = -1 -> world start point). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestRespawn(int32 StructureId);

	/** Server -> Client: hide the spawn-select screen. */
	UFUNCTION(Client, Reliable)
	void Client_HideSpawnSelect();

	/** Server -> Client: respawn finished (revive state, dead flag cleared). */
	UFUNCTION(Client, Reliable)
	void Client_OnRespawned();

	/** Server -> Client: a dig was rejected because the location is protected by another player's base (throttled). */
	UFUNCTION(Client, Reliable)
	void Client_NotifyProtectedDenied();

	/** Server/standalone: the local player died (health reached 0): disable the pawn and show the spawn select. */
	void NotifyPlayerDied();
	/** True while the player is dead and waiting for a respawn choice (authoritative on the server; synced to the owner via the RPCs). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Player")
	bool IsDead() const { return bDead; }
	/** Server: teleport + revive to the chosen option. Routes to the server RPC on clients. */
	void RequestRespawn(int32 StructureId);
	/** Kill-plane respawn hook (called by AExoPlayerCharacter::PerformRespawn): clears a pending dead state + revives on authority. */
	void HandleKillPlaneRespawn();
	/** Last player list received from the server (base access page). */
	const TArray<FExoPlayerInfo>& GetCachedPlayerList() const { return CachedPlayerList; }
	/** Last spawn options received from the server (death screen). */
	const TArray<FExoSpawnOption>& GetCachedSpawnOptions() const { return CachedSpawnOptions; }

	// ==================================================================== Pilot seat RPC contract (Stage 5.4)
	/** Requests sitting in / standing up from a pilot seat (routes through UExoConstructionSubsystem::SendRequest, Type = SitSeat). */
	void RequestSitSeat(int32 StructureId, int32 BlockIndex, bool bSit);
	/** True while this player is seated in a pilot seat (server authoritative; mirrored on the owner by Client_OnPilotSeatChanged). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Pilot")
	bool IsSeated() const { return bSeated; }
	int32 GetSeatedStructureId() const { return SeatedStructureId; }
	int32 GetSeatedBlockIndex() const { return SeatedBlockIndex; }
	/** Server: stores the seated state and notifies the owner (Client_OnPilotSeatChanged executes locally on the listen host too). */
	void SetSeatedState_Server(bool bInSeated, int32 InStructureId, int32 InBlockIndex);
	/** Server -> owner: sat down in / stood up from a pilot seat; the UI opens / closes the pilot panel. */
	UFUNCTION(Client, Reliable)
	void Client_OnPilotSeatChanged(bool bInSeated, int32 InStructureId, int32 InBlockIndex);

	// ---------------------------------------------------------------- Stage 5.8 pilot seat free look (Agent SEAT-CTRL)
	/**
	 * Local, seated: mouse-look delta (degrees, mouse sensitivity already applied) added to the look offset that is
	 * stored RELATIVE to the seat forward direction. Pitch is clamped to +/-SeatedLookPitchLimitDeg. The control
	 * rotation is recomposed every PlayerTick from the seat's current world yaw + this offset (UpdateSeatedCamera), so
	 * the camera rotates with the vehicle and never drifts in world space.
	 */
	void AddSeatedLookInput(float DeltaYawDeg, float DeltaPitchDeg);
	/** Local: true once the seated view is snapped to a valid seat frame (between sitting down and standing up). */
	bool IsSeatedViewActive() const { return bSeatedViewActive; }
	/** Local: current look offset relative to the seat forward (diagnostics / QA). */
	float GetSeatedLookYawOffsetDeg() const { return SeatedLookOffset.YawDeg; }
	float GetSeatedLookPitchOffsetDeg() const { return SeatedLookOffset.PitchDeg; }

	// ==================================================================== Loose rock RPC contract (Stage 5.1, Agent ROCKS)
	/** Client -> Server: pick the loose rock RockId (validated by UExoLooseRockSubsystem: loaded, unpicked, distance <= 350 cm). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestPickRock(int32 RockId);

	/** Client -> Server: request the full picked-rock snapshot once the world is ready (late join / reconnect). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestRockSync();

	/** Server -> Client: the loose rock RockId was picked (live pick or sync replay); applied through UExoLooseRockSubsystem::HandlePickEvent. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveRockPick(int32 RockId);

	/** Server -> Client: the picked-rock sync replay is complete. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveRockSyncDone(int32 PickedCount);

	/** True on the authority, or on a client once the picked-rock sync finished. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsRockSyncComplete() const { return HasAuthority() || bRockSyncComplete; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetRockEventsReceived() const { return RockEventsReceived; }

	// ==================================================================== River source sync RPC contract (Stage 5.3, Agent RIVERS)
	/** Client -> Server: request the full river source snapshot (late join / reconnect / keepalive re-check). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestRiverSourceSync();

	/** Server -> Client: full river source snapshot (JSON from ExoRiver::ExportSnapshot), applied through UExoWaterSubsystem::ApplyRiverSourceSnapshot. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveRiverSources(const FString& Snapshot);

	/** True on the authority, or on a client once a server river source snapshot has been applied for the current world. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsRiverSourceSyncComplete() const { return HasAuthority() || bRiverSourceSyncComplete; }

	/** Revision of the last applied snapshot (client) / current authoritative revision (host). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetRiverSourceRevision() const { return RiverSourceRevision; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetRiverSourceSnapshotsReceived() const { return RiverSourceSnapshotsReceived; }

	// ==================================================================== UI / input state
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|UI")
	void SetMenuOpen(bool bOpen);
	/** True while any UI surface captures input (inventory, chat input, pause, main menu) — blocks gameplay actions. */
	bool IsGameplayBlockedByUI() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|UI")
	bool IsMenuOpen() const;

	UFUNCTION(BlueprintCallable, Category = "ExoWorld|UI")
	void SetDebugOverlayVisible(bool bVisible);

	UFUNCTION(BlueprintPure, Category = "ExoWorld|UI")
	bool IsDebugVisible() const { return bDebugVisible; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|UI")
	bool IsHudHidden() const { return bHudHidden; }

	UFUNCTION(BlueprintCallable, Category = "ExoWorld|UI")
	void SetDebugView(EExoDebugView InView);

	UFUNCTION(BlueprintCallable, Category = "ExoWorld|UI")
	void CycleDebugView();

	UFUNCTION(BlueprintPure, Category = "ExoWorld|UI")
	EExoDebugView GetDebugView() const { return DebugView; }

	/** Human readable name of a debug view (for the HUD legend). */
	static FString GetDebugViewName(EExoDebugView View);

	/** Shows a short message near the bottom center of the HUD. */
	void ShowToast(const FString& Message, float DurationSeconds = 3.0f);
	void ClearToast();

	UFUNCTION(BlueprintPure, Category = "ExoWorld|UI")
	FString GetToastText() const { return ToastText; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|UI")
	float GetToastTimeRemaining() const { return ToastTimeRemaining; }

	// ==================================================================== Sync / network stats (HUD)
	/** Highest contiguous sequence applied on this client (0 on a fresh world). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetLastReceivedSequence() const { return static_cast<int32>(LastReceivedSequence); }

	/** True on the authority, or on a client once the sync summary arrived and the backlog was applied. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsSyncComplete() const;

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetLatestServerSequence() const { return static_cast<int32>(LatestServerSequence); }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetTotalServerOps() const { return TotalServerOps; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetBatchesReceived() const { return BatchesReceived; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	int32 GetOpsReceived() const { return OpsReceived; }

	/** Seconds since the last delta batch arrived; negative when no batch has arrived yet. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	float GetLastBatchAgeSeconds() const;

	/** Server round-trip time estimate in seconds (from APlayerState::GetPingInMilliseconds(), which reports seconds). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	float GetPingSeconds() const { return PingSeconds; }

	/** Smoothed absolute change of the RTT estimate, in seconds. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	float GetJitterSeconds() const { return JitterSeconds; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsSyncInfoReceived() const { return bSyncInfoReceived; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool HasPendingSyncRequest() const { return bSyncRequested; }

	/** True while the client is connected to a non-authoritative world and has not finished syncing. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|Net")
	bool IsWaitingForSync() const;

	// ==================================================================== Exec console commands (debug)
	/** Standalone/listen host: regenerate the world with a new seed (keeps the seeded save slot). */
	UFUNCTION(Exec)
	void ExoSeed(int32 Seed);

	/** Standalone: regenerate the world with a new seed and wipe that seed's saved edits. */
	UFUNCTION(Exec)
	void ExoResetWorld(int32 Seed);

	/** Flush dirty chunk deltas to disk (authority only). */
	UFUNCTION(Exec)
	void ExoSave();

	/** Server/standalone: immediate spherical dig at the camera trace hit (radius clamped 50..300 cm). */
	UFUNCTION(Exec)
	void ExoDig(float Radius);

	/**
	 * Host/standalone: additively fill soil at the camera aim point: a vertical stack of FillSphere
	 * ops (radius clamped 80..400, stacks 1..12, height step clamped 10..200 cm) that builds a real
	 * terrain mound/embankment. Uses a ~600 cm camera trace, falling back to a point 3 m ahead
	 * (lowered) when nothing is hit.
	 */
	UFUNCTION(Exec)
	void ExoRaise(float Radius = 220.0f, int32 Stacks = 2, float HeightStep = 55.0f);

	/** Select the local mining tool by index (0..3). */
	UFUNCTION(Exec)
	void ExoTool(int32 Index);

	/** Set the debug view (EExoDebugView: 0 off, 1 chunk bounds, 2 LOD, 3 material probe, 4 SDF probe, 5 collision, 6 instability, 7 ore probe, 8 vegetation, 9 water). */
	UFUNCTION(Exec)
	void ExoDebugView(int32 View);

	// ---------------------------------------------------------------- Stage 2 vegetation debug commands
	/** Wind override: direction in degrees (0 = +X, 90 = +Y), strength 0..1.5; negative strength clears it. */
	UFUNCTION(Exec)
	void ExoWind(float DirectionDegrees, float Strength);

	/** Runtime vegetation density thinning, each 0..1. */
	UFUNCTION(Exec)
	void ExoVegDensity(float TreeScale, float ShrubScale, float GrassScale);

	/** Server/standalone: fell the nearest tree within 40 m. FallYawDegrees < -9000 = away from the camera. */
	UFUNCTION(Exec)
	void ExoFellNearest(float FallYawDegrees = -9999.0f);

	/** Log the vegetation subsystem statistics (and show a compact toast). */
	UFUNCTION(Exec)
	void ExoVegInfo();

	/**
	 * Server/standalone QA: walks the real axe pipeline on the nearest tree within 150 m (teleports the
	 * local pawn next to it, requests 25-damage hits every 0.7 s until it falls, waits for the settled
	 * transform) and logs "ExoAxeTest: PASS/FAIL ...". Uses PC->RequestAxeHit ->
	 * Manager->AuthoritativeAxeHit -> UVegetationSubsystem -> AExoTreeActor. Run again to cancel.
	 */
	UFUNCTION(Exec)
	void ExoAxeTest();

	/** Log Black Alder tree subsystem statistics (loaded chunks, HISM instances, actors, wood granted). */
	UFUNCTION(Exec)
	void ExoTrees();

	// ---------------------------------------------------------------- Stage 5 construction debug commands
	/**
	 * Host/standalone QA: builds a complete demo engineering base ~6.5 m in front of the player through the real
	 * request pipeline (PlaceBlock + 4x UpgradeBlock mallet hits per block, debug stock granted to the inventory):
	 * 3x1 wood_wall row, 2x1 stone_floor, container -> refiner -> pipe -> assembler -> pipe -> container chain,
	 * solar_panel on top of battery_large + battery_small, ores in the container/refiner and an assembler queue.
	 * Logs "ExoConDemo: built structure #id with N blocks ...". Run ExoConInfo after ~10 s for power/industry state.
	 */
	UFUNCTION(Exec)
	void ExoConDemo();

	/** Log every structure: blocks, functional block states, power totals and inventories (server + synced clients). */
	UFUNCTION(Exec)
	void ExoConInfo();

	/**
	 * QA: open the structure control panel (local player). StructureId < 0 = first structure with a complete functional
	 * block; StructureId 0 = close the panel; BlockIndex < 0 = nearest functional block to the camera.
	 */
	UFUNCTION(Exec)
	void ExoConPanel(int32 StructureId = -1, int32 BlockIndex = -1);

	/** QA: enter block build mode with the given block id (e.g. ExoConBuild stone_wall) or leave it when empty. */
	UFUNCTION(Exec)
	void ExoConBuild(const FString& BlockId);

	// ---------------------------------------------------------------- Stage 5.2 base / respawn debug commands
	/** QA: kill the local player through the profile authority path (Health = 0 -> spawn select screen). */
	UFUNCTION(Exec)
	void ExoKill();

	/** QA: respawn at the given option (-1 = world start point, >= 1 = base structure id). Requires the dead state. */
	UFUNCTION(Exec)
	void ExoRespawn(int32 StructureId = -1);

	/** QA: log the Stage 5.2 base summary (blocks, weight, energy, storages, respawn, permissions) for StructureId (-1 = all structures). */
	UFUNCTION(Exec)
	void ExoBaseInfo(int32 StructureId = -1);

	/** QA: run ExoBase::SelfTests (permissions, 50 m protection, respawn, queue, item transfer, summary, persistence, rotor) and log [PASS]/[FAIL] lines. */
	UFUNCTION(Exec)
	void ExoBaseSelfTest();

	/** QA: add (1) or remove (0) the respawn point of StructureId through the real SetRespawnPoint request pipeline. */
	UFUNCTION(Exec)
	void ExoBaseSetRespawn(int32 StructureId = -1, int32 bAdd = 1);

	/** QA: grant (1) or revoke (0) per-player access (flags: bit0 use, bit1 build) through the real SetPlayerAccess request pipeline. */
	UFUNCTION(Exec)
	void ExoBaseAccess(int32 StructureId = -1, int32 PlayerId = 0, int32 Flags = 3, int32 bAllow = 1);

	/**
	 * QA: stand 2.3 m in front of the first complete BasePanel block, aim at it, log the ExoInteraction::Compute prompt
	 * (UseBlock / F / action / target / sub-target) and run ExoInteraction::Execute (F) to open the base panel.
	 */
	UFUNCTION(Exec)
	void ExoBaseUsePanel();

	/** QA: send a RemoveBlock request (RMB mallet dismantle path) for BlockIndex of the lowest structure (default: last block) and log the refund. */
	UFUNCTION(Exec)
	void ExoBaseDismantle(int32 BlockIndex = -1);

	// ---------------------------------------------------------------- Stage 5.4: dynamic structures + pilot seat QA
	/** QA: log every structure's dynamic state (grounded/dynamic, masses, CoM, buoyancy volume, submerged fraction, forces, velocities, origin, tilt). */
	UFUNCTION(Exec)
	void ExoDynInfo();

	/**
	 * QA: spawn a 3x3 test platform (Material: 0 wood, 1 stone, 2 mixed) 3 m above the ground near the player, or above the
	 * nearest water column within ~90 m when bOverWater=1. The platform becomes dynamic and floats (wood) or sinks (stone).
	 */
	UFUNCTION(Exec)
	void ExoDynTest(int32 Material = 0, int32 bOverWater = 0);

	/** QA: spawn a 3x3 wooden platform with a completed pilot_seat block on top, 3 m above the ground near the player. */
	UFUNCTION(Exec)
	void ExoPilotTest();

	/** QA: sit down in a pilot seat (StructureId/BlockIndex <= 0 -> first complete pilot seat in the lowest structure). */
	UFUNCTION(Exec)
	void ExoSitSeat(int32 StructureId = -1, int32 BlockIndex = -1);

	/** QA: stand up from the pilot seat (same as pressing F / Esc while seated). */
	UFUNCTION(Exec)
	void ExoStandUp();

	// ---------------------------------------------------------------- Stage 5.1 loose rock debug command (Agent ROCKS)
	/** Log loose rock statistics (chunks, loaded rocks, HISM instances, picked ids, highlight, sync state) and the nearest rocks around the local player. */
	UFUNCTION(Exec)
	void ExoLooseRocksInfo();

	/**
	 * Host/standalone QA: walks the real loose-rock pipeline on the nearest unpicked rock: teleports 150 cm in front of
	 * it, aims at it, checks ExoInteraction::Compute (PickRock prompt: "F" / Подобрать / Камень / TargetId) and the
	 * hover highlight shell, holds the aim for ~3.5 s (screenshot window), presses F through ExoInteraction::Execute
	 * (-> RequestPickRock -> ServerPickRock), then verifies the rock is removed, the highlight is hidden,
	 * `stone` was granted (1 + (Id & 1)) and rocks.exost was written. Logs "ExoLooseRocksTest: AIM OK/MISMATCH ..." and
	 * "ExoLooseRocksTest: PASS/FAIL ...". Also auto-starts from the command line switch -ExoLooseRocksTest
	 * (-ExoLooseRocksTestIndex=<N> selects the N-th nearest rock instead of the nearest one). Run again to cancel.
	 */
	UFUNCTION(Exec)
	void ExoLooseRocksTest(int32 RockIndex = -1);

	// ---------------------------------------------------------------- Stage 3 water debug commands
	/** Log water subsystem statistics (cells, regions, mass ledger, sim ms, pending events) and show a toast. */
	UFUNCTION(Exec)
	void ExoWaterInfo();

	/** Host/standalone: inject 2 m^3 of water in a 250 cm radius at the camera aim point. */
	UFUNCTION(Exec)
	void ExoWaterFill();

	/** Host/standalone: drain all water in a 250 cm radius at the camera aim point. */
	UFUNCTION(Exec)
	void ExoWaterDrain();

	/**
	 * Host/standalone: build a real soil dam at the camera aim point: 3 stacked FillSphere soil ops
	 * (radius default 220 cm, clamped 80..400, 55 cm steps) that raise an embankment out of terrain.
	 * The water simulation reacts to the new solid voxels through its normal terrain hook; water
	 * upstream backs up and is blocked by the terrain itself.
	 */
	UFUNCTION(Exec)
	void ExoWaterDam(float Radius = 220.0f);

	/**
	 * Host/standalone: dig the soil dam back out at the camera aim point with normal sphere dig ops
	 * (Profile Sphere, radius default 260 cm, clamped 50..400; three stacked spheres matching the
	 * dam shape) so the stream can flow again.
	 */
	UFUNCTION(Exec)
	void ExoWaterUndam(float Radius = 260.0f);

	/** Host/standalone debug: add pure water-barrier cells (no terrain) in the given radius (default 200 cm) at the aim point. */
	UFUNCTION(Exec)
	void ExoWaterBarrier(float Radius = 200.0f);

	/** Host/standalone debug: remove pure water-barrier cells in the given radius (default 250 cm) at the aim point. */
	UFUNCTION(Exec)
	void ExoWaterUnbarrier(float Radius = 250.0f);

	/** Toggle gravity in the local water simulation (0 = off, 1 = on). */
	UFUNCTION(Exec)
	void ExoWaterGravity(int32 Enabled);

	/** Scale the local water simulation speed (0.05..8.0; 1 = normal). */
	UFUNCTION(Exec)
	void ExoWaterSpeed(float Scale);

	/** Log the mass ledger and the conservation check (cm^3 and m^3). */
	UFUNCTION(Exec)
	void ExoWaterMass();

	/** Run 20 simulation steps immediately at the current focus (debug / QA). */
	UFUNCTION(Exec)
	void ExoWaterForce();

	/** Host/standalone: spawn one water probe at the aim point with the given density in kg/m^3 (default 1000 = water). */
	UFUNCTION(Exec)
	void ExoWaterProbe(float DensityKgM3 = 1000.0f);

	/** Host QA diagnostic for the Stage 3 water scenario (logs readiness, stats and scripted-test instructions). */
	UFUNCTION(Exec)
	void ExoWaterTest();

	/** Teleport the local pawn to the shore of the nearest baseline lake, facing the water. */
	UFUNCTION(Exec)
	void ExoWaterLake();

	/** Teleport the local pawn to the nearest baseline river/stream cell within 200 m. */
	UFUNCTION(Exec)
	void ExoWaterRiver();

	/**
	 * Teleport the local pawn to the nearest baseline waterfall cell (4 m hydrology scan within
	 * 160 m of the player and spawn, then coarser 300 m / 600 m fallbacks) standing on the dry bank
	 * facing the fall. Logs "ExoWaterWaterfall: teleporting to waterfall at (...)" or a warning when
	 * none is found.
	 */
	UFUNCTION(Exec)
	void ExoWaterWaterfall();

	/** Teleport the local pawn to the terrain surface at horizontal world (X, Y), 140 cm above ground. */
	UFUNCTION(Exec)
	void ExoTeleport(float X, float Y);

	/** Stage 5.5 QA: host/standalone spawns a pickup of ItemId x Count ahead (ForwardCm) / right (SideCm) of the pawn, tossed up. */
	UFUNCTION(Exec)
	void ExoPickupSpawn(const FString& ItemId, int32 Count = 1, float ForwardCm = 160.0f, float SideCm = 0.0f);

	/** Stage 5.5 QA: pushes a pickup-feed line for the local player (no inventory change). */
	UFUNCTION(Exec)
	void ExoPickupFeedTest(const FString& ItemId, int32 Count = 1);

	/** Stage 5.5 QA: host — teleport to the nearest felled trunk with at least MinLogs logs, check the "Take all" prompt, take ALL logs in ONE F press, then check the stick pile prompt + pickup. */
	UFUNCTION(Exec)
	void ExoTreeTakeAllTest(int32 MinLogs = 1);

	/** Stage 5.5 QA: set the view pitch (degrees, negative = down) and optional yaw offset; the pawn yaw follows. */
	UFUNCTION(Exec)
	void ExoLookAt(float PitchDeg, float YawOffsetDeg = 0.0f);

	/** Cosmetic time of day (0..24 hours): rotates the sun/atmosphere. */
	UFUNCTION(Exec)
	void ExoSetTime(float Hour);

	/** Lists the Exo* console commands. */
	UFUNCTION(Exec)
	void ExoHelp();

	/** Called after the authoritative world was regenerated (ExoSeed / ExoResetWorld). */
	void HandleWorldRegenerated();

	// ==================================================================== Display-name sync (Stage 5.6 follow-up, Agent NAMETAGS)
	/**
	 * Client -> Server (reliable): the owning client's chosen nickname (profile display name). The server sanitises it
	 * (ExoNameTag::SanitizeDisplayName: trim, strip control chars, collapse whitespace, <= 24 chars; empty / placeholder
	 * falls back to "Player<id>") and writes it into this controller's PlayerState (APlayerState::SetPlayerName).
	 * PlayerNamePrivate replicates to every connection, so the listen host and all clients then see the same names.
	 * Ignored on the server (HasAuthority check) and for anything that is not this controller's own PlayerState.
	 */
	UFUNCTION(Server, Reliable)
	void Server_SetDisplayName(const FString& Name);

	/**
	 * Local controller only: makes sure the replicated PlayerState name advertises this player's nickname.
	 *  - Listen host / standalone (authority): uses Profile->GetEffectiveName(); writes PlayerState->SetPlayerName directly.
	 *  - Remote client: the joined world's profile component is the host's shared profile.exop (loaded on the server for
	 *    every PC), so the client advertises the nickname stored on THIS machine (ExoNameTag::GetLocalProfileName(),
	 *    written whenever the local player saves a profile) through Server_SetDisplayName.
	 *  - Empty / placeholder ("Выживший"/"Survivor") / "Player<N>" → unique fallback "Player<id>".
	 * Sends only when the PlayerState instance, the desired name or the replicated PlayerState name changed (rate-limited
	 * mismatch retry). Cheap; safe to call repeatedly (0.5 s Tick poll + profile change hooks).
	 */
	void SyncDisplayNameToServer();

	// ==================================================================== Gamemode system + slash commands (Stage 5.5, Agent COMMANDS)
	/** Replicated gameplay mode of this player: 0 Survival (default), 1 Creative, 2 Adventure, 3 Spectator. */
	UPROPERTY(ReplicatedUsing = OnRep_Gamemode)
	uint8 Gamemode = 0;

	UFUNCTION()
	void OnRep_Gamemode();

	/** Server: sets the gamemode (clamped 0..3), applies its side effects and replicates it to the owner. */
	void SetGamemodeServer(uint8 NewMode);
	int32 GetGamemode() const { return static_cast<int32>(Gamemode); }
	bool IsCreative() const { return Gamemode == 1; }
	bool IsAdventure() const { return Gamemode == 2; }
	bool IsSpectator() const { return Gamemode == 3; }
	/** True when flight is available in the current gamemode (Creative double-tap flight / Spectator flight). */
	bool CanFly() const { return IsCreative() || IsSpectator(); }
	/** True while this player is actually flying (creative double-tap flight or spectator flight). */
	bool IsFlyingCheat() const { return bFlyEngaged; }
	/** Localised display name of a gamemode ("Творческий (Creative)") for chat and toasts. */
	static FString GetGamemodeDisplayName(uint8 InMode);
	/** Parses 0..3 or survival/creative/adventure/spectator (RU aliases too). Returns false on unknown input. */
	static bool ParseGamemode(const FString& In, uint8& OutMode);

	/**
	 * Server: true when the player's gamemode forbids building / digging (Adventure, Spectator); sends a throttled
	 * toast + chat notice to the owner and logs "GamemodeDenied: Adventure: building disabled: <Action> ...".
	 */
	bool IsBlockedFromBuildingByGamemode(const TCHAR* ActionName);

	/** Server: throttled toast + chat notice to the owner that the action is not allowed in the current gamemode. */
	void NotifyGamemodeDenied(const FString& Reason, double ThrottleSeconds = 1.0);

	/** Server -> owner: "action denied by gamemode" notice (toast + chat line). */
	UFUNCTION(Client, Reliable)
	void Client_NotifyGamemodeDenied(const FString& Reason);

	/** Server: teleports the owning pawn to LocationCm (used by /tp); returns false when there is no pawn. */
	bool TeleportPawnServer(const FVector& LocationCm);

	/** Client -> Server: creative flight toggle (double-tap Space) so the server-side pawn follows a remote client. */
	UFUNCTION(Server, Reliable)
	void Server_SetCreativeFlying(bool bFly);

	/** Host QA: set the local player's gamemode (0 survival, 1 creative, 2 adventure, 3 spectator). */
	UFUNCTION(Exec)
	void ExoGamemode(int32 Mode);

	/** QA: log the current gamemode, flight state and pawn location. */
	UFUNCTION(Exec)
	void ExoGamemodeStatus();

	/** QA: spherical dig at the camera hit (radius 50..300) through the real gameplay RequestDig path (gamemode + base protection checks apply; unlike ExoDig, which is a debug blast). */
	UFUNCTION(Exec)
	void ExoDigRequest(float Radius = 150.0f);

	/** QA: host gives ItemId x Count to the local player's inventory (debug/QA only, server authority). */
	UFUNCTION(Exec)
	void ExoGive(const FString& ItemId, int32 Count = 1);

	/** QA: log how many of ItemId the local player's inventory holds (for before/after cost checks). */
	UFUNCTION(Exec)
	void ExoCount(const FString& ItemId);

protected:
	// Input handlers (bound in SetupInputComponent)
	void HandleToggleMenu();
	void HandleUIToggleInventory();
	void HandleUIBuildMenu();
	void HandleUIChat();
	void HandleUIHotbarKey(int32 Index);
	void HandleUIHotbarPrev();
	void HandleUIHotbarNext();
	void HandleHotbarKey1() { HandleUIHotbarKey(0); }
	void HandleHotbarKey2() { HandleUIHotbarKey(1); }
	void HandleHotbarKey3() { HandleUIHotbarKey(2); }
	void HandleHotbarKey4() { HandleUIHotbarKey(3); }
	void HandleHotbarKey5() { HandleUIHotbarKey(4); }
	void HandleHotbarKey6() { HandleUIHotbarKey(5); }
	void HandleHotbarKey7() { HandleUIHotbarKey(6); }
	void HandleHotbarKey8() { HandleUIHotbarKey(7); }
	void HandleUIInteract();
	void HandleToggleDebug();
	void HandleToggleHud();
	void HandleToggleDebugViewKey();
	void HandleQuickSave();
	void HandleScreenshot();

	// Internals
	AExoWorldManager* GetWorldManager() const;
	void UpdateWorldSync(float DeltaSeconds);
	void UpdateVegSync(float DeltaSeconds);
	void UpdateTreeSync(float DeltaSeconds);
	void UpdateWaterSync(float DeltaSeconds);
	void UpdateRockSync(float DeltaSeconds);
	/** Stage 5.3: client-side river source snapshot request loop (once water sync is complete, 1.5 s retry, 4 s keepalive). */
	void UpdateRiverSourceSync(float DeltaSeconds);
	void TickRockTest();
	void TickAxeTest();
	void TickConDemo();
	/** Stage 5.2: true (and throttle-logs / toasts) when Op digs/fills inside another player's protected base area (50 m). */
	bool IsDigOpBlockedByBaseProtection(const FExoDigOp& Op);
	/** Stage 5.2 QA: deferred second half of ExoBaseUsePanel (runs a few frames after the teleport so the camera view is up to date). */
	void TickBaseUsePanel();
	/** Stage 5.5 QA: deferred steps of ExoTreeTakeAllTest (prompt capture, take-all, stick pile). */
	void TickTreeTakeAllTest();
	// Stage 5.5 gamemode helpers (Agent COMMANDS)
	/** Local: double-tap Space (Creative), flight velocity from WASD/Space/Ctrl, mode transitions of the pawn. */
	void UpdateGamemodeFlight(float DeltaSeconds);
	/** Stage 5.6: local driving input (WASD / arrows / Space brake) sent as VehicleInput while seated in a wheel/track structure. */
	void UpdateVehicleDrivingInput(float DeltaSeconds);
	// Stage 5.8 pilot seat view (Agent SEAT-CTRL, owner local):
	/** Local: each PlayerTick while seated — control rotation = seat world yaw + relative look offset; body capsule
	 *  faces the seat forward; pawn follows the current seat eye point (moving / rotating vehicle). */
	void UpdateSeatedCamera(float DeltaSeconds);
	/** World yaw of the seat forward direction of a pilot seat block: structure rotation * block LocalRot * +X. */
	bool ComputeSeatedWorldYaw(int32 StructureId, int32 BlockIndex, float& OutYawDeg) const;
	/** Sit: snap control rotation + body to the seat forward (pitch level), look offset = 0, body no longer follows look yaw. */
	void BeginSeatedView(AExoPlayerCharacter* Char);
	/** Stand: keep the horizontal look yaw as the walking control yaw, level pitch, body faces it again. */
	void EndSeatedView(AExoPlayerCharacter* Char);
	/** Server, remote-client proxy only: keeps the seated body facing the seat forward as the vehicle turns (replicated to others). */
	void UpdateSeatedProxyFacing();
	/** Local: applies collision / flight side effects after the gamemode changed (OnRep or server set). */
	void ApplyLocalGamemodeEffects();
	/** Server: keeps a remote client's proxy pawn in the same movement mode / collision as its gamemode. */
	void ApplyServerPawnGamemodeMode();
	/** Local: enables/disables noclip (collision off) on the local pawn for Spectator. */
	void SetSpectatorNoClipLocal(bool bDisable);
	/** Local (Creative): toggles double-tap flight and notifies the server when this is a remote client. */
	void ToggleCreativeFlight();
	void DeliverGamemodeNotice(const FString& Reason);
	void UpdatePing(float DeltaSeconds);
	void ResetSyncState(uint32 NewSeed, bool bPinTracker);
	void ResetVegSyncState(uint32 NewSeed);
	void ResetTreeSyncState(uint32 NewSeed);
	void ResetWaterSyncState(uint32 NewSeed);
	/** Camera aim point: world-static hit along the view ray, or (when allowed) View + Dir * ForwardCm. */
	bool ResolveAimPointCm(float MaxTraceCm, float ForwardFallbackCm, bool bAllowForwardFallback, FVector& OutAimCm) const;
	/** ExoRaise/ExoWaterDam aim: ~600 cm camera trace, else 3 m ahead of the camera lowered 80 cm. */
	bool ResolveRaiseAimPointCm(FVector& OutAimCm) const;
	/** Host-only: issues Count stacked FillSphere soil ops upward from BaseCm; returns the ops applied. */
	int32 PlaceSoilFillSpheres(const FVector& BaseCm, float RadiusCm, int32 Stacks, float HeightStepCm);
	/** Host-only: issues Count stacked sphere dig ops upward from BaseCm; returns the ops applied. */
	int32 PlaceSphereDigs(const FVector& BaseCm, float RadiusCm, int32 Stacks, float HeightStepCm);
	/** Teleports the local pawn; FaceRotation (optional) sets the control rotation (e.g. facing the vista). */
	void TeleportLocalPawnTo(const FVector& LocationCm, const FRotator* FaceRotation = nullptr);
	void ApplyMenuInputMode();
	void PrintMessage(const FString& Message, bool bToast = true, bool bWarning = false);
	void RegenerateFromConsole(int32 Seed, bool bResetSave);

	// Stage 4 components
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Stage4")
	TObjectPtr<UExoInventoryComponent> Inventory;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Stage4")
	TObjectPtr<UExoChatComponent> Chat;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Stage4")
	TObjectPtr<UExoProfileComponent> Profile;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Stage4")
	TObjectPtr<UExoBuildComponent> BuildSystem;

	// UI state
	bool bMenuOpen = false;
	bool bDebugVisible = false;
	bool bHudHidden = false;
	EExoDebugView DebugView = EExoDebugView::Off;

	FString ToastText;
	float ToastTimeRemaining = 0.0f;
	float ToastDuration = 3.0f;

	// Client sync state
	FExoNetSyncTracker SyncTracker;
	uint32 ObservedWorldSeed = 0;
	uint32 LastReceivedSequence = 0;
	uint32 LatestServerSequence = 0;
	int32 TotalServerOps = 0;
	int32 BatchesReceived = 0;
	int32 OpsReceived = 0;
	bool bSyncRequested = false;
	bool bSyncComplete = false;
	bool bSyncInfoReceived = false;
	double LastBatchTimeSeconds = -1.0;
	double LastSyncRequestTimeSeconds = -1.0;
	double LastSyncProgressTimeSeconds = -1.0;

	// Client vegetation sync state (Stage 2; independent sequence space from dig ops)
	uint32 ObservedVegSeed = 0;
	uint32 LastReceivedVegSequence = 0;
	uint32 LatestVegSequence = 0;
	int32 TotalVegEvents = 0;
	int32 VegEventsReceived = 0;
	int32 VegBatchesReceived = 0;
	bool bVegSyncRequested = false;
	bool bVegSyncComplete = false;
	bool bVegSyncInfoReceived = false;
	double LastVegSyncRequestTimeSeconds = -1.0;
	double LastVegSyncProgressTimeSeconds = -1.0;

	// Client Black Alder tree sync state (Stage 4; snapshot + live reliable events, no sequence numbers)
	uint32 ObservedTreeSeed = 0;
	bool bTreeSyncRequested = false;
	bool bTreeSyncComplete = false;
	int32 TreeEventsReceived = 0;
	double LastTreeSyncRequestTimeSeconds = -1.0;

	// Client water sync state (Stage 3; independent sequence space from terrain and vegetation)
	uint32 ObservedWaterSeed = 0;
	uint32 LastReceivedWaterSequence = 0;
	uint32 LatestWaterSequence = 0;
	int32 TotalWaterEvents = 0;
	int32 WaterEventsReceived = 0;
	int32 WaterBatchesReceived = 0;
	bool bWaterSyncRequested = false;
	bool bWaterSyncComplete = false;
	bool bWaterSyncInfoReceived = false;
	double LastWaterSyncRequestTimeSeconds = -1.0;
	double LastWaterSyncProgressTimeSeconds = -1.0;

	// Client loose-rock sync state (Stage 5.1, Agent ROCKS)
	uint32 ObservedRockSeed = 0;
	bool bRockSyncRequested = false;
	bool bRockSyncComplete = false;
	int32 RockEventsReceived = 0;
	double LastRockSyncRequestTimeSeconds = -1.0;

	// Client river source sync state (Stage 5.3, Agent RIVERS; snapshot-based, revision-guarded)
	uint32 ObservedRiverSourceSeed = 0;
	bool bRiverSourceSyncRequested = false;
	bool bRiverSourceSyncComplete = false;
	int32 RiverSourceRevision = 0;
	int32 RiverSourceSnapshotsReceived = 0;
	double LastRiverSourceSyncRequestTimeSeconds = -1.0;

	// ExoLooseRocksTest (QA) state machine
	bool bRockTestAutoChecked = false;
	bool bRockTestPending = false;
	bool bRockTestActive = false;
	bool bRockTestExecOk = false;
	int32 RockTestState = 0;
	int32 RockTestRockId = 0;
	int32 RockTestRequestedIndex = 0;
	int32 RockTestStoneBefore = 0;
	double RockTestStartRealTime = 0.0;
	double RockTestNextTime = 0.0;
	FVector RockTestRockCenter = FVector::ZeroVector;

	// ExoAxeTest (QA) state machine
	bool bAxeTestActive = false;
	uint64 AxeTestTreeId = 0;
	int32 AxeTestHits = 0;
	double AxeTestStartTime = 0.0;
	double AxeTestDeadline = 0.0;
	double AxeTestNextHitTime = 0.0;

	// ExoConDemo (QA) deferred-start state (-ExecCmds fires before the world/pawn are ready; -ExoConDemo also works)
	bool bConDemoPending = false;
	bool bConDemoAutoChecked = false;
	double ConDemoRequestTime = 0.0;
	double ConInfoAtRealTime = -1.0;
	double ConInfoDelaySeconds = 0.0;

	// Ping
	float PingSeconds = 0.0f;
	float JitterSeconds = 0.0f;

	// Stage 5.2 base panel / respawn state
	/** Deferred ExoBaseSelfTest start (-ExoBaseSelfTest command line switch fires before the world is ready). */
	bool bBaseSelfTestPending = false;
	double BaseSelfTestRequestTime = 0.0;
	/** Deferred ExoBaseUsePanel prompt check (runs after the teleport camera update). */
	bool bBaseUsePanelPending = false;
	double BaseUsePanelTime = 0.0;
	int32 BaseUsePanelStructureId = 0;
	int32 BaseUsePanelBlockIndex = INDEX_NONE;
	/** Server-authoritative dead flag (owner client mirrors it from Client_ShowSpawnSelect / Client_OnRespawned). */
	bool bDead = false;
	/** Stage 5.4: pilot seat state (server authoritative; owner client mirrors it from Client_OnPilotSeatChanged). */
	bool bSeated = false;
	int32 SeatedStructureId = 0;
	int32 SeatedBlockIndex = INDEX_NONE;
	TArray<FExoPlayerInfo> CachedPlayerList;
	TArray<FExoSpawnOption> CachedSpawnOptions;
	double LastProtectDenyLogTime = -100.0;

	// Stage 5.5 ExoTreeTakeAllTest (QA) state machine: 0 idle, 1 wait for look-at, 2 prompt logged -> execute take-all, 3 stick pile prompt -> pickup
	int32 TreeTakeAllPhase = 0;
	uint64 TreeTakeAllId = 0;
	double TreeTakeAllTime = 0.0;
	int32 TreeTakeAllWoodBefore = 0;
	int32 TreeTakeAllSticksBefore = 0;
	uint8 TreeTakeAllLogsBefore = 0;
	bool TreeTakeAllPromptOk = false;

	// Stage 5.5 gamemode / flight state (Agent COMMANDS)
	/** Creative double-tap flight request (owner local state; on the server proxy it mirrors the client RPC). */
	bool bCreativeFlying = false;
	/** True while this controller actively drives its pawn in MOVE_Flying (creative flight or spectator flight). */
	bool bFlyEngaged = false;
	/** Walking-mode movement values cached before the first flight so leaving flight restores them exactly. */
	bool bFlyDefaultsCached = false;
	float FlyBaseGravityScale = 1.0f;
	float FlyBaseMaxFlySpeed = 600.0f;
	float FlyBaseBrakingDecelFlying = 0.0f;
	/** Local: collision disabled on the pawn for Spectator noclip. */
	bool bSpectatorNoClip = false;
	/** Server (remote proxy): the proxy pawn is currently driven in fly mode by the gamemode code. */
	bool bServerPawnFlightApplied = false;
	bool bServerPawnNoClipApplied = false;
	/** Local: last gamemode whose local side effects were applied (0xFF = not applied yet). */
	uint8 LastLocalGamemode = 0xFF;
	double LastSpaceTapTime = -100.0;
	/** Stage 5.6 hotfix: re-entrancy guard around the ToggleCreativeFlight -> UpdateGamemodeFlight(0) refresh. The refresh
	 *  must still apply the flight state, but must NOT re-run double-tap detection (Space is still "just pressed" this frame). */
	bool bInCreativeFlightToggle = false;
	double LastGamemodeDenyNotifyTime = -100.0;
	/** Flight QA log: last vertical input sign (0 none, +1 Space/up, -1 Ctrl/down) and last ascend/descend log time. */
	int32 LastFlyVerticalSign = 0;
	double LastFlyLogRealTime = -100.0;

	// Stage 5.8 pilot seat view state (owner local; look offsets are relative to the seat forward frame)
	/** True between BeginSeatedView (sit snap) and EndSeatedView (stand / death / respawn). */
	bool bSeatedViewActive = false;
	/** World yaw (deg) of the seat forward direction at the last UpdateSeatedCamera. */
	float SeatedSeatYawDeg = 0.0f;
	/** Mouse look offset relative to the seat forward (yaw around seat up, pitch, clamped to +/-SeatedLookPitchLimitDeg). */
	ExoSeat::FLookOffset SeatedLookOffset;
	/** Pitch limit for the seated camera (same 85 deg as the walking look clamp in AExoPlayerCharacter::LookPitchLimitDegrees). */
	float SeatedLookPitchLimitDeg = ExoSeat::LookPitchLimitDeg;

	// Stage 5.6 vehicle driving state (owner local; VehicleInput requests are neutralized on seat exit / UI block)
	/** Structure that currently holds a non-neutral input from us (0 = none / already neutralized). */
	int32 VehDriveLastStructureId = 0;
	/** Last (throttle, steer, brake) tuple sent for the current press (used for change detection + keepalive). */
	float VehDriveLastThrottle = 0.0f;
	float VehDriveLastSteer = 0.0f;
	float VehDriveLastBrake = 0.0f;
	/** World real time (FPlatformTime::Seconds) of the last VehicleInput request. */
	double VehDriveLastSendTime = -100.0;
	/** Countdown to the next vehicle-part cache refresh of the seated structure. */
	float VehDriveCheckTimer = 0.0f;
	/** Structure id the cached bVehDriveHasVehicleParts flag belongs to (-1 = none). */
	int32 VehDriveCheckedStructureId = -1;
	/** Cached: seated structure has at least one complete wheel / track block. */
	bool bVehDriveHasVehicleParts = false;

	// Stage 5.6 follow-up (Agent NAMETAGS): display-name sync into the replicated PlayerState name
	/** Local: 0.5 s poll wrapper around SyncDisplayNameToServer() (called from Tick). */
	void UpdateDisplayNameSync(float DeltaSeconds);
	/** Server (authority): writes the already-sanitised name into PlayerState and logs the change once. */
	void ApplyDisplayNameServer(const FString& CleanName);
	/** PlayerState instance the sync last ran against (a recreated PlayerState triggers a resend). */
	TWeakObjectPtr<APlayerState> NameSyncPlayerState;
	/** Last desired / sent nickname (detects profile / stored-nickname changes). */
	FString NameSyncLastDesired;
	/** World seconds of the last sync attempt (mismatch retry rate limit). */
	double NameSyncLastTime = -100.0;
	/** Countdown to the next Tick poll. */
	float NameSyncPollTimer = 0.0f;
};
