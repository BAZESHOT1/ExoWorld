#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoFarTerrainSubsystem.generated.h"

class AExoFarTerrainActor;
class UMaterialInstanceDynamic;
class UMaterialInterface;
struct FExoFarTerrainImpl;

/** Snapshot of the far-terrain runtime state (ExoFarInfo / logs / QA). */
struct FExoFarTerrainStats
{
	int32 CachedTiles = 0;
	int32 WantedTiles = 0;
	/** Wanted tiles that contributed geometry (visible + partially covered tiles). */
	int32 VisibleTiles = 0;
	/** Wanted tiles skipped completely because every chunk column under them is loaded (Stage 5.6). */
	int32 CoveredTiles = 0;
	int32 PendingTiles = 0;
	int32 ActiveBakes = 0;
	int32 Triangles = 0;
	int32 Vertices = 0;
	int32 WaterQuads = 0;
	int32 Builds = 0;
	int32 Bakes = 0;
	int32 BakeFailures = 0;
	int32 ReadyChunks = 0;
	double LastBakeMs = 0.0;
	double AvgBakeMs = 0.0;
	double MaxBakeMs = 0.0;
	double LastBuildMs = 0.0;
	double MaxBuildMs = 0.0;
	double LastTickMs = 0.0;
	double AvgTickMs = 0.0;
	double MaxTickMs = 0.0;
	/** Last completed bake job: its LOD, duration and input sample count. */
	int32 LastJobLod = -1;
	float LastJobMs = 0.0f;
	int32 LastJobSamples = 0;
	float DistanceCm = 0.0f;
	float Lod0RadiusCm = 0.0f;
	float Lod1RadiusCm = 0.0f;
	uint32 Seed = 0;
	bool bActive = false;
	FString LastBuildReason;
};

/**
 * Stage 5.5 — FAR TERRAIN layer (Agent FARTERRAIN, user request #4b).
 *
 * Visually extends the world far beyond the streamed voxel chunks (which cover ~130-260 m around the
 * player depending on quality) with a cheap, coarse, camera-centred ring of terrain out to
 * ~1.7-3.6 km: distant hills, mountain silhouettes, valleys and (optionally) far lakes.
 *
 *  - DATA:   256 m tiles aligned with the hydrology tile grid. Each tile is baked on a worker thread
 *            into a ready-to-draw low-poly patch (positions, normals, vertex colours) from the pure,
 *            thread-safe generator functions (FExoWorldGenerator::SampleSurface) — no chunk data, no
 *            voxel mesher, no game-thread generator access. Three LODs by tile distance:
 *              LOD0: 16 m grid,  LOD1: 32 m grid,  LOD2: 64 m grid  (all samples on the same lattice).
 *            Optional far water (Exo.FarTerrain.WaterRadius > 0) samples ExoHydrology::SampleColumn /
 *            CarveSdfCm for near tiles only; it is OFF by default because a hydrology tile build is
 *            heavy (96x96 height grid + priority flood + river network) and shares a small LRU cache
 *            with chunk generation.
 *  - GEOMETRY: ONE AExoFarTerrainActor with one procedural mesh section (1 draw call) rebuilt on the
 *            game thread only when the camera drifts > Exo.FarTerrain.RebuildCm (default 16 m) or when
 *            tiles / ready chunks change (throttled by Exo.FarTerrain.BuildInterval). Quads whose four
 *            corners lie inside READY streamed chunks are skipped, so the far mesh fills exactly the
 *            void around the loaded world (no hole tuning, no z-fighting); the mesh is lowered by
 *            Exo.FarTerrain.ZBias (-45 cm) so any overlap with loaded chunks stays under their surface.
 *            Border skirts hide LOD seams. Collision: none. Shadows: none.
 *  - MATERIAL: /Game/Far/M_FarTerrain (opaque, Default Lit, vertex colour -> BaseColor, vertex alpha
 *            -> water gloss, distance haze blend toward the horizon colour). Fallback: engine
 *            DefaultMaterial. Fog: the mesh receives height fog (near range) and sky-atmosphere
 *            aerial perspective like every other opaque surface.
 *
 * Console commands: ExoFarInfo, ExoFarRebuild, ExoFarShot <absPath.png> [yaw] [pitch] [settleSeconds].
 * Console variables: Exo.FarTerrain (0/1), Exo.FarTerrain.Distance, Exo.FarTerrain.Lod0Radius,
 *            Exo.FarTerrain.Lod1Radius, Exo.FarTerrain.RebuildCm, Exo.FarTerrain.ZBias,
 *            Exo.FarTerrain.Workers, Exo.FarTerrain.WaterRadius, Exo.FarTerrain.Haze,
 *            Exo.FarTerrain.HazeStart, Exo.FarTerrain.HazeEnd, Exo.FarTerrain.BuildInterval,
 *            Exo.FarTerrain.Log.
 *
 * Game/PIE only; inactive on dedicated servers. Self-contained: reads the chunk subsystem and the
 * world generator read-only, edits no chunk / streaming state.
 */
UCLASS()
class EXOWORLD_API UExoFarTerrainSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	UExoFarTerrainSubsystem();
	virtual ~UExoFarTerrainSubsystem();

	// UWorldSubsystem
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	// FTickableGameObject (via UTickableWorldSubsystem)
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaTime) override;

	static UExoFarTerrainSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ API (console / QA / debug)
	/** Current runtime statistics. */
	FExoFarTerrainStats GetFarStats() const;

	/** Logs one "ExoFarTerrain: tiles=... tris=... bakeMs=... buildMs=..." line. */
	void LogFarStats(const TCHAR* Reason) const;

	/** Aims the local view (optional) and requests a screenshot to an absolute .png path after SettleSeconds. */
	void RequestFarShot(const FString& AbsolutePath, float YawDeg, float PitchDeg, float SettleSeconds, bool bOverrideView);

	/** Drops every cached tile and rebuilds the ring around the camera on the next tick. */
	void RequestFullRebuild();

	/**
	 * QA helper (ExoFarHighPoint): scans the generator height field around the camera for a high, prominent
	 * vantage point within RadiusCm and returns its terrain location (ground level). Game-thread only.
	 */
	bool FindHighVantagePoint(float RadiusCm, FVector& OutLocationCm, float& OutReliefCm) const;

	/**
	 * QA helper (ExoFarFindWater): scans the height field around the camera for the lowest basins and probes
	 * the hydrology there (at most a few hydro tiles). Returns true and the water cell location when found.
	 */
	bool FindWaterBody(float RadiusCm, FVector& OutLocationCm, float& OutSurfaceZcm, int32& OutWaterType) const;

private:
	friend struct FExoFarTerrainImpl;

	/** Raw pimpl pointer (owned; allocated in Initialize, deleted in Deinitialize / destructor). */
	FExoFarTerrainImpl* Impl = nullptr;

	/** UPROPERTY references keep the spawned actor / material alive across GC. */
	UPROPERTY(Transient)
	TObjectPtr<AExoFarTerrainActor> FarActor;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> FarMaterial;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> FarMID;
};

/**
 * Stage 5.6 (phantom brown sheets fix) — pure self-tests of the far-terrain chunk-column coverage rules:
 * no far quad, water quad or border skirt may overlap a streamed (visible) chunk column; quads outside the
 * loaded footprint are kept (void outside the streamed world stays filled). No world / asset access.
 *
 * Integrator wiring (optional, Tests/ExoSelfTestCommandlet.cpp is owned by the integrator):
 *   #include "World/ExoFarTerrainSubsystem.h"
 *   ExoFar::SelfTests(P55, F55);   // alongside ExoAudio::SelfTests / ExoMovement::SelfTests ...
 */
namespace ExoFar
{
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
