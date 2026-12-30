#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "ExoWaterTypes.generated.h"

/**
 * Stage 3 — ExoWorld Water Engine shared types.
 *
 * Units and coordinate system (matches the rest of ExoWorld):
 *  - world units are centimetres, Z is up (Unreal Z-up, X/Y horizontal);
 *  - one water simulation cell is a 100 cm cube aligned to the integer-metre world lattice:
 *    cell `C` covers world [C.X*100, (C.X+1)*100) on X, likewise Y, Z;
 *  - water volume is stored in cm^3: a full cell holds 1,000,000 cm^3 (1 m^3);
 *  - flow velocity is in cm/s in world space.
 *
 * Determinism: baseline hydrology is a pure function of (WorldSeed, position). Only *deltas*
 * relative to that baseline are simulated interactively, saved and replicated.
 */
namespace ExoWater
{
	constexpr float CellSizeCm = 100.0f;
	constexpr float CellAreaCm2 = 10000.0f;
	constexpr float CellVolumeCm3 = 1000000.0f;
	/** World space position of the min corner of a cell. */
	FORCEINLINE FVector CellOriginCm(const FIntVector& C) { return FVector(C.X * 100.0, C.Y * 100.0, C.Z * 100.0); }
	/** World space centre of a cell. */
	FORCEINLINE FVector CellCenterCm(const FIntVector& C) { return FVector(C.X * 100.0 + 50.0, C.Y * 100.0 + 50.0, C.Z * 100.0 + 50.0); }
	/** Cell containing a world position (floor). */
	FORCEINLINE FIntVector WorldToCell(const FVector& P)
	{
		return FIntVector(FMath::FloorToInt(P.X / 100.0), FMath::FloorToInt(P.Y / 100.0), FMath::FloorToInt(P.Z / 100.0));
	}
	/** 32 m chunk (voxel chunk) owning a water cell (floor division). */
	FORCEINLINE FIntVector CellToChunkCoord(const FIntVector& C)
	{
		auto FloorDiv = [](int32 V) -> int32 { return V >= 0 ? V / 32 : -(((-V) + 31) / 32); };
		return FIntVector(FloorDiv(C.X), FloorDiv(C.Y), FloorDiv(C.Z));
	}
}

/** Baseline hydrology body classification. */
UENUM()
enum class EExoWaterBody : uint8
{
	None = 0,
	Stream = 1,
	River = 2,
	Lake = 3,
	Waterfall = 4,
	Underground = 5
};

/** One baseline hydrology sample for a 1 m column cell. */
struct FExoHydroSample
{
	EExoWaterBody Type = EExoWaterBody::None;
	/** Free water surface elevation (cm, world Z). Valid when Type != None. */
	float SurfaceZcm = -1.0e9f;
	/** Channel / basin bed elevation (cm). Valid when Type != None. */
	float BedZcm = -1.0e9f;
	/** Horizontal flow direction (unit XY) and speed (cm/s); zero for standing water. */
	FVector2D FlowDir = FVector2D(1.0, 0.0);
	float FlowSpeedCmS = 0.0f;
	/** Stable deterministic region id for this water body (derived from seed + body roots). */
	uint16 RegionId = 0;
	/** Nominal channel/body depth (cm). */
	float DepthCm = 0.0f;
	/** Stage 5.2: dominant river source id for flowing cells (0 for lakes / lake-fed outflows / non-water). */
	int32 SourceId = 0;
};

/** State of one live water cell (query / debug / render / physics). */
struct FExoWaterCellView
{
	FIntVector Cell = FIntVector(0, 0, 0);
	/** Current water surface elevation (cm) = cell bottom + fill fraction * 100. */
	float SurfaceZcm = 0.0f;
	/** Fraction of the cell volume filled, 0..1. */
	float Fill = 0.0f;
	/** Water volume in the cell (cm^3). */
	float VolumeCm3 = 0.0f;
	/** Column depth from free surface to terrain bed below (cm), 0 if none. */
	float DepthCm = 0.0f;
	/** Smoothed flow velocity (cm/s). */
	FVector Velocity = FVector::ZeroVector;
	uint8 BodyType = 0;
	uint16 RegionId = 0;
	bool bBarrier = false;
	bool bWaterfall = false;
	bool bBaseline = false;
	/** Stage 5.9: foam / aeration / turbulence 0..1 (derived from slope, speed, plunge pools, waterfalls). */
	float Aeration01 = 0.0f;
	/** Stage 5.9: waterfall / plunge impact speed cm/s (free-fall sqrt(2 g dh), decays after the fall). */
	float ImpactSpeedCmS = 0.0f;
	/** Stage 5.9: rapids flag (Aeration01 >= threshold). */
	bool bRapids = false;
	/** Stage 5.9: local lake wave energy 0..1 (wind-driven, depth faded; 0 in rivers / calm air). */
	float WaveEnergy01 = 0.0f;
	/**
	 * Stage 6.0 WATER-FX: cell was just vacated by a moving construction / floating structure and is refilling
	 * (CF_ConRefill). The renderer must not emit drop faces, chutes or splash markers from it.
	 */
	bool bDisturbed = false;
};

/** Result of a point water query. */
struct FExoWaterQueryResult
{
	bool bInWater = false;
	/** Free surface elevation of the column (cm). */
	float WaterSurfaceZcm = -1.0e9f;
	/** Depth of the point below water surface (cm, >0 when submerged). */
	float SubmersionCm = 0.0f;
	/** Depth of water in the column from surface to bed (cm). */
	float ColumnDepthCm = 0.0f;
	FVector Velocity = FVector::ZeroVector;
	float FlowSpeedCmS = 0.0f;
	uint8 BodyType = 0;
	uint16 RegionId = 0;
	bool bWaterfall = false;
	/** Stage 5.9: foam / aeration / turbulence 0..1 at the queried cell. */
	float Aeration01 = 0.0f;
	/** Stage 5.9: waterfall / plunge impact speed cm/s (0 when none). */
	float ImpactSpeedCmS = 0.0f;
	/** Stage 5.9: rapids flag (high aeration / slope). */
	bool bRapids = false;
};

/**
 * Stage 5.9: flow sample at a world point (currents, aeration, turbulence) for vehicles / dynamic
 * structures. VelocityCmS is the smoothed simulated flow velocity (horizontal + vertical), SpeedCmS
 * its magnitude; Aeration01 / ImpactSpeedCmS describe rapids, waterfalls and plunge pools.
 */
struct FExoWaterFlowSample
{
	bool bInWater = false;
	bool bWaterfall = false;
	bool bRapids = false;
	FVector VelocityCmS = FVector::ZeroVector;
	float SpeedCmS = 0.0f;
	float Aeration01 = 0.0f;
	float ImpactSpeedCmS = 0.0f;
	float SurfaceZcm = -1.0e9f;
	float DepthCm = 0.0f;
	uint8 BodyType = 0;
	uint16 RegionId = 0;
};

/** Stage 5.9: analytic surface-wave sample (lake waves + impact ripples) for renderer WPO / buoyancy opt-in. */
struct FExoWaterWaveSample
{
	bool bValid = false;
	bool bRipple = false;
	float HeightCm = 0.0f;
	float SlopeX = 0.0f;
	float SlopeY = 0.0f;
	float Foam01 = 0.0f;
	float Energy01 = 0.0f;
	float SurfaceZcm = 0.0f;
};

/** Water barrier / dam cell (placed by player building in Stage 4 or debug now). */
struct FExoWaterBarrierRecord
{
	FIntVector Cell = FIntVector(0, 0, 0);
	/** 0 = generic solid (dam), 1 = sealed barrier, 2 = future valve/sluice. */
	uint8 Kind = 0;
};

/** Persisted absolute state of one changed water cell. */
struct FExoWaterCellRecord
{
	FIntVector Cell = FIntVector(0, 0, 0);
	float VolumeCm3 = 0.0f;
};

/** Persisted delta set of one 32 m chunk (water cells + barriers). */
struct FExoWaterChunkDelta
{
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	TArray<FExoWaterCellRecord> Cells;
	TArray<FExoWaterBarrierRecord> Barriers;
	bool IsEmpty() const { return Cells.Num() == 0 && Barriers.Num() == 0; }
};

/** Mass-conservation diagnostics (cm^3). */
struct FExoWaterMassLedger
{
	double CurrentVolumeCm3 = 0.0;
	double InitialVolumeCm3 = 0.0;
	double InflowCm3 = 0.0;
	double OutflowCm3 = 0.0;
	double BoundaryInflowCm3 = 0.0;
	double BoundaryOutflowCm3 = 0.0;
	double DebugInjectedCm3 = 0.0;
	double DebugRemovedCm3 = 0.0;
	/** Stage 5.2: continuous river-source inflow (also included in InflowCm3). */
	double SourceInflowCm3 = 0.0;
	/** Initial + Inflow - Outflow - Current (should stay ~0 within floating error). */
	double ErrorCm3 = 0.0;
};

/** Stage 5.2: one active river source fed into the live water simulation (source cell + nominal power). */
struct FExoRiverInflowSource
{
	int32 SourceId = 0;
	/** Source column XY + injection layer Z (cell coords; Z = floor((baseline surface - eps)/100) for baseline sources). */
	FIntVector Cell = FIntVector(0, 0, 0);
	/** Nominal source discharge m^3/s (the simulation further caps it to channel capacity). */
	float PowerM3s = 0.0f;
	/** Hard surface head cap at the source (cm): bank crest + overflow head + margin. */
	float MaxHeadCm = 0.0f;
	/** Normal baseline surface at the source (cm): the normal inlet head cap is this + SourceNormalHeadCm. */
	float BaseSurfaceZcm = 0.0f;
	/** True for a hydrology baseline headwater source, false for a player/creative custom source. */
	bool bBaseline = false;
};

/** Water event kinds (persisted journal + RPC; see WATER_NETWORKING.md). */
UENUM()
enum class EExoWaterEventType : uint8
{
	WaterTerrainChanged = 1,
	WaterFlowChanged = 2,
	WaterVolumeChanged = 3,
	WaterRegionConnected = 4,
	WaterRegionDisconnected = 5,
	WaterDamCreated = 6,
	WaterDamDestroyed = 7,
	WaterLevelChanged = 8,
	/** Compact batch of changed water cells (VolumeCm3 absolute values). */
	WaterCellsDelta = 9,
	/** Barrier cell added/removed. */
	WaterBarrierDelta = 10,
	/** Region reset to baseline (resync of an area). */
	WaterRegionReset = 11
};

/**
 * Compact water event / journal record. Fixed size, net-serialisable, persisted in w_*.exow.
 * Semantics by Type:
 *  - WaterCellsDelta: Cell = first cell, VolumeCm3 = volume, Value = reserved; payload in batch stream.
 *  - WaterBarrierDelta: Cell = barrier cell, Cause = barrier kind, Value = 1 add / 0 remove.
 *  - WaterLevelChanged / FlowChanged: Cell = representative cell, VolumeCm3 = surface Z, Value = speed.
 *  - DamCreated / DamDestroyed: Cell = dam centre, Value = radius cm.
 *  - RegionConnected/Disconnected: RegionId = source, RegionIdB = target, Cell = connection cell.
 */
USTRUCT()
struct FExoWaterEvent
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 Sequence = 0;

	UPROPERTY()
	uint8 Type = 0;

	UPROPERTY()
	FIntVector Cell = FIntVector(0, 0, 0);

	UPROPERTY()
	FIntVector CellB = FIntVector(0, 0, 0);

	UPROPERTY()
	float VolumeCm3 = 0.0f;

	UPROPERTY()
	float Value = 0.0f;

	UPROPERTY()
	uint16 RegionId = 0;

	UPROPERTY()
	uint16 RegionIdB = 0;

	UPROPERTY()
	uint8 Cause = 0;

	UPROPERTY()
	uint8 Flags = 0;
};

/** Batch of water events for one reliable RPC (ordered, zero-based BatchIndex). */
USTRUCT()
struct FExoWaterEventBatch
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FExoWaterEvent> Events;

	UPROPERTY()
	uint32 WorldSeed = 0;

	UPROPERTY()
	uint32 FirstSequence = 0;

	UPROPERTY()
	uint32 LastSequence = 0;

	UPROPERTY()
	bool bSyncBatch = false;

	UPROPERTY()
	int32 BatchIndex = 0;

	UPROPERTY()
	int32 BatchCount = 1;

	bool IsEmpty() const { return Events.Num() == 0; }
};

/** Sent by the server when a client has caught up with the water journal. */
USTRUCT()
struct FExoWaterSyncInfo
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 WorldSeed = 0;

	UPROPERTY()
	uint32 LatestSequence = 0;

	UPROPERTY()
	int32 TotalEvents = 0;

	UPROPERTY()
	bool bTruncated = false;
};

/** Debug-visualisation cell record (HUD / debug draw). */
struct FExoWaterDebugDraw
{
	FVector CenterCm = FVector::ZeroVector;
	FVector Velocity = FVector::ZeroVector;
	float SurfaceZcm = 0.0f;
	float DepthCm = 0.0f;
	float Fill = 0.0f;
	uint8 BodyType = 0;
	bool bBarrier = false;
};

/** Runtime statistics for HUD / performance docs. */
struct FExoWaterStats
{
	bool bInitialized = false;
	bool bAuthoritative = false;
	uint32 Seed = 0;
	int32 ActiveRegions = 0;
	int32 ActiveCells = 0;
	int32 WaterCells = 0;
	int32 BarrierCells = 0;
	int32 Waterfalls = 0;
	int32 PendingEvents = 0;
	int32 SavedChunkDeltas = 0;
	double LastSimMs = 0.0;
	double AvgSimMs = 0.0;
	double LastMeshMs = 0.0;
	double TickBudgetMs = 0.0;
	int32 SimStepsLastTick = 0;
	uint64 TickCount = 0;
	uint64 MassErrorCells = 0;
	/** Stage 5.2: active river sources in the simulation and suppressed river bodies. */
	int32 RiverSources = 0;
	int32 SuppressedRivers = 0;
	/** Stage 5.3 watertight construction: cached occupancy cells, construction-solid live cells, change counter. */
	int32 ConstructionMaskCells = 0;
	int32 ConstructionSolidCells = 0;
	uint32 ConstructionSerial = 0;
	FExoWaterMassLedger Mass;
	// ---- Stage 5.9 simulation performance / physics telemetry
	int32 FluentCells = 0;            // fluent working set size (last stats refresh)
	int32 PendingFluentCells = 0;
	int32 PendingColumns = 0;
	uint64 SimStepsTotal = 0;         // fixed sim steps executed since world init
	double PeakSimMs = 0.0;           // worst single Tick simulation block since world init
	double AvgStepMs = 0.0;           // average wall time of one Step() while active (running EMA)
	double LastActivationMs = 0.0;    // last Tick: pending-column activation
	double LastRiverTickMs = 0.0;     // last Tick: ExoRiver::OnWaterTick
	double LastEventFlushMs = 0.0;    // last Tick: FlushCellEvents
	double LastRegionMs = 0.0;        // last Tick: focus / region update
	int32 EventsEmitted = 0;          // WaterCellsDelta events emitted (cumulative)
	int32 DirtyRenderChunks = 0;      // chunks currently queued for the renderer
	float WaveEnergy01 = 0.0f;        // global wind wave energy 0..1
	int32 ActiveRipples = 0;          // live impact ripple rings
};
