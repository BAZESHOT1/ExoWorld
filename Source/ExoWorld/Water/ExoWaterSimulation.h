#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Water/ExoWaterTypes.h"
#include "Water/ExoHydrology.h"
#include "ExoWaterSimulation.generated.h"

class AExoWorldManager;
class UExoChunkSubsystem;
class AExoPlayerController;

/** Tunable simulation settings (authoritative simulation only; clients use visual defaults). */
struct FExoWaterSimSettings
{
	/** Active simulation radius around the stream focus, in 32 m chunks. */
	int32 ActiveRadiusChunks = 2;
	/** Fixed simulation step (s); the fixed step is sub-stepped from Tick. */
	float FixedStepSeconds = 0.10f;
	/** Max simulation steps executed per game tick. */
	int32 MaxStepsPerTick = 2;
	/** Max wall-clock milliseconds per Tick spent in simulation. */
	double TickBudgetMs = 3.0;
	/** Vertical range of active cells around the local terrain surface (cm). */
	int32 VerticalAboveCm = 200;
	int32 VerticalBelowCm = 800;
	/** Under-relaxation factor for flux transfer (0..1). */
	float Relaxation = 0.55f;
	/** Edges with head difference below this (cm) do not move water. */
	float HeadEpsilonCm = 0.05f;
	/** Cells with fill below this are cleared (volume folded into neighbours as evaporation-free trim). */
	float MinFillToKeep = 0.0005f;
	/** Flow velocity smoothing per step (0..1, larger = faster response). */
	float VelocitySmoothing = 0.35f;
	/** Max horizontal flow speed cm/s used for clamping visual/velocity. */
	float MaxFlowSpeedCmS = 600.0f;
	/** Gravity enabled (debug toggle). */
	bool bGravityEnabled = true;
	/** Simulation speed scale for debug (1 = normal). */
	float SpeedScale = 1.0f;
};

/**
 * Stage 3 — UExoWaterSubsystem: sparse volumetric water simulation, region management,
 * terrain/obstacle coupling, diagnostics, persistence deltas and event emission.
 *
 * Design summary (see WATER_SIMULATION.md):
 *  - 1 m cube cells aligned to the world lattice; water volume per cell 0..1e6 cm^3.
 *  - Sparse fluent set of active cells around the local player + edited regions; baseline water
 *    comes from ExoHydrology and is only materialised inside active regions (the rest of the world
 *    needs no simulation).
 *  - Stable conservative pair-wise flux on a 6-neighbour graph: flux is driven by free-surface
 *    head difference, clamped so a cell never sends more than it holds or fills beyond capacity;
 *    vertical edges are gravity driven. Deterministic edge order, fixed step, budgeted on the game
 *    thread (no wall-clock dependence in the physics state).
 *  - Outside active regions baseline water cells act as fixed-head boundary reservoirs; boundary
 *    in/outflow is booked into the mass ledger so the conservation error stays ~0.
 *  - The subsystem knows nothing about rendering: AExoWaterWorldActor polls dirty regions/cells.
 */
UCLASS()
class EXOWORLD_API UExoWaterSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Defined in ExoWaterSimulation.cpp where the private FImpl is complete (UHT generated code must not see it incomplete). */
	UExoWaterSubsystem();
	virtual ~UExoWaterSubsystem();

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaSeconds) override;

	static UExoWaterSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ Lifecycle
	/** (Re)initialise for a world seed. Server/standalone uses bInAuthoritative=true; clients false. */
	void InitializeWorld(uint32 InSeed, bool bInAuthoritative);
	void ShutdownWorld();
	bool IsWorldInitialized() const;
	bool IsAuthoritative() const;
	uint32 GetSeed() const;
	void SetSimSettings(const FExoWaterSimSettings& InSettings);
	const FExoWaterSimSettings& GetSimSettings() const;
	void SetFocus(const FVector& FocusCm);
	FVector GetFocusCm() const;

	/** Called when a terrain chunk is applied/unloaded: cells in that chunk re-read solids & baseline. */
	void OnChunkReady(const FIntVector& ChunkCoord);
	void OnChunkUnloading(const FIntVector& ChunkCoord);
	/** Called after any terrain edit (dig/collapse, authoritative or remote): mark affected cells dirty. */
	void OnTerrainEdited(const TArray<FExoDigOp>& Ops);
	/** Server-only variant that may also emit WaterTerrainChanged / water events. */
	void OnTerrainEditedAuthoritative(const TArray<FExoDigOp>& Ops);

	// ------------------------------------------------------------------ Queries (game thread, cheap)
	/** Point query: water surface, submersion, velocity, body type at a world position. */
	FExoWaterQueryResult QueryWaterAt(const FVector& WorldPosCm) const;
	bool IsUnderwater(const FVector& WorldPosCm) const;
	/** Depth of water at a world position (cm, 0 when dry). */
	float GetWaterDepthAt(const FVector& WorldPosCm) const;
	FVector GetWaterVelocityAt(const FVector& WorldPosCm) const;
	/** Column top free surface (cm) for world XY; returns false when the column is dry. */
	bool GetColumnSurface(float XCm, float YCm, float& OutSurfaceZcm, uint8& OutBodyType, float& OutSpeedCmS) const;
	// ------------------------------------------------------------------ Stage 5.9 flow / waves / aeration
	/**
	 * Stage 5.9: flow sample at a world position: smoothed flow velocity (cm/s), speed, aeration / foam 0..1,
	 * rapids flag, waterfall impact speed (cm/s), surface and depth. Additive query for vehicles / dynamic
	 * structures (current push + turbulence); falls back to the baseline hydrology (flow direction * speed,
	 * zero aeration) outside active regions. Returns true when the point is inside the water column.
	 */
	bool GetFlowAt(const FVector& WorldPosCm, FExoWaterFlowSample& Out) const;
	/**
	 * Stage 5.9: analytic surface wave sample (wind waves on lakes / wide calm water + impact ripples).
	 * TimeSeconds < 0 uses the internal wave clock (advanced in Tick). Heights / slopes are bounded
	 * (|height| <= 9 cm, |slope| <= 0.35). Out.bValid is false on flowing rivers, dry columns or in air.
	 */
	FExoWaterWaveSample GetSurfaceWaveAt(float XCm, float YCm, float TimeSeconds = -1.0f) const;
	/** Stage 5.9: queue an impact ripple ring (splash / injected water / gameplay hit) at a world position. */
	void AddWaterRipple(const FVector& WorldPosCm, float Strength01 = 1.0f, float RadiusCm = 900.0f);
	/** Stage 5.9: global wind-wave energy envelope 0..1 (0 = calm mirror lake). */
	float GetWaveEnergy01() const;
	/** Single cell view (cell must be inside an active region). */
	bool GetCellView(const FIntVector& Cell, FExoWaterCellView& Out) const;
	/** Collect live water cells intersecting a world-space box (for physics/render debug). */
	void CollectCellsInBox(const FBox& BoxCm, TArray<FExoWaterCellView>& OutCells) const;
	/** Ray vs water surface (topmost column surface hit within MaxDistCm); returns true on hit.  */
	bool RaycastWater(const FVector& StartCm, const FVector& Dir, float MaxDistCm, float& OutDistCm, FVector& OutHitCm, float& OutSurfaceZcm) const;

	// ------------------------------------------------------------------ Edits / debug operations
	/** Add water volume (cm^3) distributed over cells within RadiusCm around a point. Returns added volume. */
	float InjectWater(const FVector& WorldPosCm, float RadiusCm, float VolumeCm3);
	/** Remove all water in the radius; returns removed volume. */
	float DrainWater(const FVector& WorldPosCm, float RadiusCm);
	/** Add/remove barrier (dam) cells in a sphere; returns number of cells changed. */
	int32 AddBarrier(const FVector& WorldPosCm, float RadiusCm, uint8 Kind = 0);
	int32 RemoveBarrier(const FVector& WorldPosCm, float RadiusCm);
	void SetGravityEnabled(bool bEnabled);
	bool IsGravityEnabled() const;
	void SetSpeedScale(float Scale);
	/** Run N simulation steps immediately (testing/debug). */
	void ForceSimulateSteps(int32 Steps = 1);
	/** Queue a cell for activation & simulation on the next tick. */
	void TouchCell(const FIntVector& Cell);

	// ------------------------------------------------------------------ Events (server -> manager -> clients)
	/** Server/standalone: move pending events into OutEvents (assigned later by the manager). */
	void DrainPendingEvents(TArray<FExoWaterEvent>& OutEvents);
	/** Client: apply a confirmed event (cell volume / barrier / reset / region updates). */
	void ApplyConfirmedEvent(const FExoWaterEvent& Event);
	/** Client: apply a batch of events coming from Client_ReceiveWaterEventBatch. */
	void ApplyConfirmedEvents(const TArray<FExoWaterEvent>& Events);
	/** Server: capture the full current state of a region (cells + barriers) for late-join resync. */
	void CaptureRegionSnapshot(const FIntVector& ChunkCoord, TArray<FExoWaterEvent>& OutEvents) const;

	// ------------------------------------------------------------------ Persistence deltas (per 32 m chunk)
	/** Current deltas vs baseline for a chunk (changed water cells + barriers). */
	FExoWaterChunkDelta CaptureChunkDelta(const FIntVector& ChunkCoord) const;
	/** Apply persisted deltas on world start (server) or client sync. */
	void ApplyChunkDelta(const FExoWaterChunkDelta& Delta);
	/** Dirty chunk coordinates whose deltas changed since the last call (clears the dirty set). */
	void DrainDirtyChunkDeltas(TArray<FIntVector>& OutCoords);
	/** Coordinates currently holding any delta (for saving all dirty on shutdown). */
	void GetDirtyChunkCoords(TArray<FIntVector>& OutCoords) const;
	/** Server: restore saved deltas before chunks stream in (from manager/persistence v5). */
	void RebuildDeltasFromPersistence();
	/** Server/standalone: save dirty water chunk deltas through the world manager. */
	void SaveDirtyDeltas();

	// ------------------------------------------------------------------ Renderer / atmosphere notifications
	/** Cells/regions whose visual state changed since the last renderer update. */
	void DrainDirtyRenderRegions(TArray<FIntVector>& OutChunkCoords);
	bool ConsumeRenderRegionsDirty();
	/** Baseline lakes (for fog/mist placement) inside the XY box. */
	void CollectLakesInBox(const FBox2D& BoxCm, TArray<ExoHydrology::FDebugLake>& OutLakes) const;

	// ------------------------------------------------------------------ Stage 5.2 river sources
	/**
	 * Replaces the active river source feed and the suppressed baseline source ids (game thread,
	 * authoritative side; driven by ExoRiverSources runtime). Suppressed ids zero the baseline
	 * water of every hydrology flow cell whose dominant source is suppressed and refresh the live
	 * columns so suppressed reaches drain; restored reaches refill from their source/boundary.
	 */
	void SetRiverSimState(const TArray<FExoRiverInflowSource>& Sources, const TArray<int32>& SuppressedSourceIds);
	int32 GetActiveRiverSourceCount() const;
	int32 GetSuppressedRiverSourceCount() const;
	/**
	 * Stage 5.3: apply a replicated river source snapshot (JSON from ExoRiver::ExportSnapshot) to the
	 * river source runtime and the local water mirror. Works on clients (server-authoritative snapshot:
	 * validates seed + monotonic revision, replaces suppressed/custom source state, masks suppressed
	 * baseline flow cells, drains/refills affected live cells + marks render chunks dirty, feeds custom
	 * sources into the local visual prediction) and on the authority as a fallback for newer/equal
	 * revisions. Returns true when applied or already current; OutRevision receives the snapshot revision.
	 */
	bool ApplyRiverSourceSnapshot(const FString& Snapshot, int32* OutRevision = nullptr);

	// ------------------------------------------------------------------ Stage 5.3 watertight construction
	/**
	 * Stage 5.3: construction blocks within WorldBoxCm changed (placed / upgraded / removed / merged /
	 * split / loaded / synced). Recomputes the 25 cm sub-voxel occupancy masks of every 1 m water cell
	 * overlapping the box (+2 m margin), pushes the changes into the live simulation (cells that
	 * became >= 50 % occupied turn into construction walls: their water is displaced like a barrier
	 * edit; removed blocks reopen cells; faces with openings smaller than 0.5 m are sealed; changed
	 * columns wake and affected render chunks become dirty). Cheap for single-block edits; callable
	 * on the authority and on clients.
	 */
	void NotifyConstructionChanged(const FBox& WorldBoxCm);
	/** Stage 5.3: rebuilds every construction occupancy mask from all current construction structures (world init / load). */
	void RebuildConstructionMasks();
	/** Stage 5.3 diagnostics: water cells with non-zero construction occupancy, construction-solid live cells, change serial. */
	void GetConstructionStats(int32& OutMaskCells, int32& OutSolidCells, uint32& OutSerial) const;
	/** Diagnostics: was this cell drained / refilled by the latest river-source baseline refresh? */
	bool WasCellDrainedByRiverRefresh(const FIntVector& Cell) const;
	bool WasCellRefilledByRiverRefresh(const FIntVector& Cell) const;

	// ------------------------------------------------------------------ Stats / debug
	FExoWaterStats GetStats() const;
	FExoWaterMassLedger GetMassLedger() const;
	/** Recent simulation error samples / whether conservation is currently within tolerance. */
	bool IsMassConserved(double ToleranceCm3 = 100.0) const;
	double GetLastSimMs() const;
	/** Active simulation chunk column bounds (for debug draw). */
	void GetActiveChunkBounds(FIntVector& OutMin, FIntVector& OutMax) const;
	/** Debug draw helper: sample live cells near a position. */
	void CollectDebugCells(const FVector& CenterCm, float RadiusCm, int32 MaxCount, TArray<FExoWaterDebugDraw>& OutCells) const;
	/** Number of barriers / water cells (for tests). */
	int32 GetBarrierCount() const;
	int32 GetLiveWaterCellCount() const;

private:
	/**
	 * Implementation details live in ExoWaterSimulation.cpp. Raw owning pointer (deleted in the
	 * out-of-line destructor) instead of TUniquePtr: UHT's generated vtable-helper constructor would
	 * otherwise instantiate TUniquePtr<FImpl>::~TUniquePtr() with an incomplete FImpl.
	 */
	struct FImpl;
	FImpl* Impl = nullptr;
};

/**
 * Stage 5.9: water simulation / physics / wave self-tests (pure core + analytic wave model, no UWorld needed).
 * Wired into ExoSelfTestCommandlet (ExoWaterSim::SelfTests).
 */
namespace ExoWaterSim
{
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
