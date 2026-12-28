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

	/** Client -> Server: harvest one log (F) from a felled Black Alder trunk (validated by UExoTreeSubsystem). */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestTreeHarvest(uint64 TreeId);

	/** Client -> Server: pick up the stick pile left by a fully harvested Black Alder. */
	UFUNCTION(Server, Reliable, WithValidation)
	void Server_RequestStickPilePickup(uint64 TreeId);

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

	/** Cosmetic time of day (0..24 hours): rotates the sun/atmosphere. */
	UFUNCTION(Exec)
	void ExoSetTime(float Hour);

	/** Lists the Exo* console commands. */
	UFUNCTION(Exec)
	void ExoHelp();

	/** Called after the authoritative world was regenerated (ExoSeed / ExoResetWorld). */
	void HandleWorldRegenerated();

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
	void TickAxeTest();
	void TickConDemo();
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
};
