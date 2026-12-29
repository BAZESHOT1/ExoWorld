#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Water/ExoWaterTypes.h"
#include "ExoWaterRenderer.generated.h"

class UProceduralMeshComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UExoWaterSubsystem;

/**
 * Stage 3 - Water Rendering (Agent A4). See WATER_RENDERING.md.
 *
 * One AExoWaterWorldActor exists per rendered world (spawned locally by AExoWorldEnvironment::BeginPlay via
 * EnsureForWorld, never replicated, absent on dedicated servers / null RHI). It converts the live water cells of
 * UExoWaterSubsystem into smooth translucent PMC meshes, one UProceduralMeshComponent per 32 m XY chunk column:
 *
 *   Section 0 = Lake (standing / calm water, MI_Water_Lake)        - flat top surface
 *   Section 1 = River (flowing water, MI_Water_River)              - flat top surface
 *   Section 2 = Waterfall (drop faces, MI_Water_Waterfall)         - vertical cascades
 *
 * Mesh contract (consumed by /Game/Water/M_ExoWater, built by Scripts/water/build_water_assets.py):
 *   UV0        flat quads:      (WorldX / 100, WorldY / 100)                metres
 *              waterfall quads: (horizontal edge metres, -WorldZ / 100)     V grows downward along the fall
 *   UV1        flow direction XY (unit vector; calm lake = wind drift direction)
 *   UV2        (clamp(SpeedCmS / 200, 0, 1), water depth in metres)
 *   VertexColor R = ShallowFoam01 (shore / shallow / waterfall-lip foam hint)
 *               G = Waterfall01   (1 on drop faces)
 *               B = BodyType01    (0 lake / standing, 1 river / stream / waterfall)
 *               A = 1 on flat quads; on drop faces 0 at the lip -> 1 at the plunge (material bottom fade)
 *   Normals    analytic normal of the interpolated water surface on flat quads (slope tilt, up vector at
 *              rest; sanitised, never NaN); horizontal outward normal on drop faces.
 *   Tangents   (1,0,0) on flat quads; along-edge direction on drop faces.
 *
 * Stage 4 geometry (see WATER_RENDERING.md): each 32 m chunk is rendered as an INDEXED 0.5 m sub-grid (64x64
 * sub-quads, 65x65 vertices). The 1 m column height field is smoothed with two edge-preserving 3x3 passes
 * over a 40x40 column window (4-cell margin) and evaluated at 0.5 m sub-vertices with Catmull-Rom (interior,
 * full wet 4x4 stencil) or normalised bilinear interpolation among wet columns only. Every sample depends only
 * on its global sub-grid position and the shared column data, so neighbouring chunks compute bit-identical
 * border vertices and normals -> one continuous sheet, no cracks, no per-cell steps.
 * Shoreline: quads touching the shore are emitted with 1-3 water corners. Dry sub-vertices are resolved against
 * the loaded terrain SDF: where the bank terrain lies below the local water level and is within 1 m of a wet
 * column the water sheet continues at water level (reaching the real waterline); boundary vertices are placed
 * slightly below the bank surface so the sheet intersects the bank and the terrain hides the outer edge.
 * Flat quads use ONE section per chunk: River when the majority of the chunk's wet columns are flowing bodies
 * (Stream / River / Waterfall), Lake otherwise - no per-cell material seams. The material is two-sided so the
 * surface is visible from below. Vertical drop faces are emitted ONLY for
 * columns where the simulation flagged the top cell bWaterfall (CF_Waterfall: water actually falling into air /
 * spilling over a big head) and the neighbour is lower by > 45 cm (or dry); face height is capped at 450 cm.
 * Ordinary shorelines, level steps and partial-fill differences produce no vertical geometry at all.
 * Drops >= 150 cm are recorded as waterfall markers for mist/splash (ExoWaterAtmosphere).
 */
struct FExoWaterfallMarker
{
	/** Edge midpoint at the lower lip of the drop (world cm). */
	FVector Location = FVector::ZeroVector;
	float TopZ = 0.0f;
	float BottomZ = 0.0f;
	float DropCm = 0.0f;
	/** 0..1, saturate(DropCm / 400). */
	float Strength = 0.0f;
};

/** Renderer diagnostics (HUD / console / docs). */
struct FExoWaterRenderStats
{
	int32 ActiveChunks = 0;
	int32 PendingChunks = 0;
	int32 Vertices = 0;
	int32 Triangles = 0;
	int32 WaterfallMarkers = 0;
	int32 Rebuilds = 0;
	int32 Quality = 2;
	double LastUpdateMs = 0.0;
	double PeakUpdateMs = 0.0;
	double LastRebuildMs = 0.0;
	/** Rebuilds whose geometry hash matched the previous upload (PMC update skipped). */
	int32 RebuildSkips = 0;
	int32 Uploads = 0;
};

/** One chunk column's render state (kept in a UPROPERTY map so its component stays referenced). */
USTRUCT()
struct FExoWaterChunkRender
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TObjectPtr<UProceduralMeshComponent> Component = nullptr;

	int32 NumVertices = 0;
	int32 NumTriangles = 0;
	bool bBuilt = false;
	/** True when the component currently holds uploaded flat/waterfall sections. */
	bool bHasGeometry = false;
	/** FNV-1a hash of the last uploaded geometry: an identical rebuild skips the PMC proxy update. */
	uint64 GeometryHash = 0;
	/** Stage 5.7 OPT-WORLD: hash of the quantized simulation columns the mesh was last generated from; equal -> skip meshing. */
	uint64 InputHash = 0;
	bool bHasInputHash = false;
	/** FPlatformTime::Seconds() of the last rebuild (per-chunk throttle so flowing water does not recreate PMC proxies every tick). */
	double LastRebuildSeconds = 0.0;
	TArray<FExoWaterfallMarker> Markers;
};

UCLASS()
class EXOWORLD_API AExoWaterWorldActor : public AActor
{
	GENERATED_BODY()

public:
	AExoWaterWorldActor();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

	/** Returns the water renderer for World, spawning it locally when missing (null on dedicated server / null RHI). */
	static AExoWaterWorldActor* EnsureForWorld(UWorld* World);
	static AExoWaterWorldActor* FindForWorld(const UWorld* World);

	/** Polls the water subsystem: drains dirty chunk regions, rebuilds at most a small budget of chunks. */
	void UpdateFromWater(UExoWaterSubsystem& Water, float DeltaSeconds, bool bForce = false);

	/** Marks every chunk in the active radius for rebuild (quality change / world re-init). */
	void MarkAllDirty();

	/** Destroys all chunk components and clears every pending rebuild. */
	void ClearAll();

	/** Quality preset 0 = Low, 1 = Medium, 2 = High (default), 3 = Ultra. Updates MID parameters and tick cadence. */
	void SetQuality(int32 Level);
	int32 GetQuality() const { return Quality; }

	/** Total rebuild budget per update in chunks (default 2; Low uses 1). */
	int32 MaxChunksPerUpdate = 2;

	/** Horizontal chunk-column radius around the stream focus (defaults to cvar Exo.Water.RenderRadius, 2 -> 5x5 = 25 chunks). */
	int32 RenderRadiusChunks = 2;

	const FExoWaterRenderStats& GetRenderStats() const { return Stats; }
	const TArray<FExoWaterfallMarker>& GetWaterfallMarkers() const { return WaterfallMarkers; }

private:
	void InitializeMaterials();
	void ApplyQualityToMaterials();
	void RefreshRadiusFromCVar(bool bMarkAll);
	void MarkFocusAreaDirty(const FIntPoint& FocusChunk);
	void RebuildChunk(const FIntPoint& ChunkCoord, UExoWaterSubsystem& Water);
	void PruneChunksOutsideRadius(const FIntPoint& FocusChunk);
	void RecomputeAggregates();
	UProceduralMeshComponent* GetOrCreateChunkComponent(const FIntPoint& ChunkCoord);
	void RemoveChunk(const FIntPoint& ChunkCoord);

	UPROPERTY(Transient)
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(Transient)
	TMap<FIntPoint, FExoWaterChunkRender> Chunks;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> LakeBaseMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> RiverBaseMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> WaterfallBaseMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> LakeMID;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> RiverMID;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> WaterfallMID;

	TSet<FIntPoint> PendingChunks;
	FIntPoint LastFocusChunk = FIntPoint(MAX_int32, MAX_int32);
	FIntPoint FocusChunk = FIntPoint(0, 0);
	bool bWasWorldInitialized = false;
	bool bMaterialsReady = false;
	bool bLoggedFirstMesh = false;
	double LastSummaryLogTime = 0.0;

	int32 Quality = 2;
	float UpdateAccumulator = 0.0f;

	FExoWaterRenderStats Stats;
	TArray<FExoWaterfallMarker> WaterfallMarkers;

	// Cached cvar change counters.
	int32 LastRadiusCvarValue = -1;
	int32 LastQualityCvarValue = -1;
	int32 LastRenderEnabled = 1;
	int32 LastDebugSignature = 0;
	int32 LastSectionMask = 7;
};
