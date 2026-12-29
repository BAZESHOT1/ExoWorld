#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "Vegetation/ExoVegetationGenerator.h"
#include "Networking/ExoVegEvents.h"
#include "ExoVegetationSubsystem.generated.h"

class AExoVegetationWorldActor;
class AExoTreeActor;
class AExoPlayerController;
class UExoWaterSubsystem;

/** Read-only information about a tree or shrub for HUD/debug and gameplay queries. */
struct FExoPlantInfo
{
	uint64 Id = 0;
	EVegetationKind Kind = EVegetationKind::Tree;
	EVegetationSpecies Species = EVegetationSpecies::Spruce;
	uint8 Variant = 0;
	EVegetationState State = EVegetationState::Standing;
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	FVector BasePositionCm = FVector::ZeroVector;
	FVector CurrentPositionCm = FVector::ZeroVector;
	float TrunkRadiusCm = 30.0f;
	float HeightCm = 1000.0f;
	float CenterOfMassHeightCm = 400.0f;
	float Health = 100.0f;
	float MaxHealth = 100.0f;
	uint8 DamageStage = 0;
	float LastHitHeightCm = 0.0f;
	float LastHitYawDegrees = 0.0f;
	float FallYawDegrees = 0.0f;
	FVector FallDirection = FVector::ForwardVector;
	bool bUnstable = false;
	bool bFelledSettled = false;
	bool bBaselineEventApplied = false;
	/** Stage 3: root-zone flood depth at the last flood sweep (cm, 0 when dry). Recorded for trees. */
	float FloodDepthCm = 0.0f;
};

/** One debug-draw primitive describing a plant. */
struct FExoPlantDebugDraw
{
	FExoPlantInfo Info;
	FVector FallDirection = FVector::ForwardVector;
	bool bSelected = false;
};

/** Aggregate runtime statistics for the Stage 2 HUD / performance documentation. */
struct FExoVegetationStats
{
	bool bInitialized = false;
	bool bAuthoritative = false;
	uint32 Seed = 0;
	int32 LoadedChunks = 0;
	int32 TreesGenerated = 0;
	int32 ShrubsGenerated = 0;
	int32 GrassGenerated = 0;
	int32 TreesStanding = 0;
	int32 TreesDamaged = 0;
	int32 TreesFelled = 0;
	int32 ShrubsPresent = 0;
	int32 ShrubsRemoved = 0;
	int32 GrassVisibleInstances = 0;
	int32 VisualInstances = 0;
	int32 HismComponents = 0;
	int32 ActiveTreeActors = 0;
	int32 ActiveFallingActors = 0;
	int32 PendingFellEvents = 0;
	int32 ModifiedPlants = 0;
	double LastVegGenMs = 0.0;
	double AvgVegGenMs = 0.0;
	float TreeDensityScale = 1.0f;
	float ShrubDensityScale = 1.0f;
	float GrassDensityScale = 1.0f;
	float WindDirectionDegrees = 0.0f;
	float WindStrength = 0.0f;
	/** Stage 3 flooding: hidden submerged grass/shrubs and trees with a submerged root zone. */
	int32 FloodedPlants = 0;
	int32 FloodedTrees = 0;
};

/**
 * STAGE 2 runtime vegetation subsystem (server + client).
 *
 * Owns:
 *  - the single AExoVegetationWorldActor with global HISM components (visual instances),
 *  - per-chunk deterministic spawn data/handles (trees, shrubs, grass),
 *  - runtime health/state of loaded trees/shrubs and the replicated/persisted delta map,
 *  - damaged/felled tree actors, falling simulation (server) and playback (clients),
 *  - terrain-edit support evaluation (root support loss -> Unstable/Felled/ShrubRemoved),
 *  - debug queries for HUD (targets, IDs, stability, centers of mass, fall directions).
 *
 * Chopping flow:
 *   client Character -> PC->RequestAxeHit -> Manager->AuthoritativeAxeHit (server) ->
 *   UVegetationSubsystem::AuthoritativeAxeHit applies damage/fall locally and submits compact
 *   FExoVegEvent(s) via AExoWorldManager::SubmitVegetationEvents (assigned Sequence, logged,
 *   persisted, broadcast). Clients receive events through Manager->ApplyClientVegEvents.
 */
UCLASS()
class EXOWORLD_API UVegetationSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaTime) override;

	static UVegetationSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ Lifecycle
	void InitializeWorld(uint32 InSeed, bool bInAuthoritative);
	void ShutdownWorld();
	bool IsWorldInitialized() const { return bWorldInitialized; }
	bool IsAuthoritative() const { return bAuthoritative; }
	uint32 GetWorldSeed() const { return WorldSeed; }

	/** Parameters copied into background chunk jobs (uses current settings/quality). */
	FExoVegetationGenParams GetGenerationParams() const;

	// ------------------------------------------------------------------ Chunk integration
	/** Called on the game thread when a chunk's terrain data + deterministic vegetation list become ready. */
	void OnChunkReady(const FIntVector& Coord, const TSharedPtr<FExoVegetationChunkData>& VegData);
	/** Called before a chunk is unloaded/destroyed. Visual instances and loaded runtime states are freed. */
	void OnChunkUnloading(const FIntVector& Coord);

	// ------------------------------------------------------------------ Queries
	/** Server or client local ray-vs-trunk/capsule test against loaded standing trees and shrubs. */
	bool TraceAxeTarget(const FVector& OriginCm, const FVector& Direction, float MaxDistanceCm, FExoAxeTarget& OutTarget) const;
	bool FindNearestTree(const FVector& PositionCm, float MaxDistanceCm, FExoAxeTarget& OutTarget) const;
	bool GetPlantInfo(uint64 Id, FExoPlantInfo& OutInfo) const;

	// ------------------------------------------------------------------ Authoritative edits (server)
	/** Applies one validated axe hit. Emits Damage/Fell events through the manager. Returns true if applied. */
	bool AuthoritativeAxeHit(uint64 TargetId, EVegTargetKind Kind, const FVector& HitPointCm, const FVector& HitDirectionCm, float Damage, uint8 HitSeed);

	/** Re-evaluates root support / shrubs for plants near freshly carved volumes. Emits events via manager. */
	void OnTerrainEditedAuthoritative(const TArray<FExoDigOp>& Ops);

	/**
	 * Stage 3.2 (non-authoritative / clients): terrain ops were applied locally (dig, collapse or
	 * fill). Re-couples grass to the edited terrain surface deterministically (no gameplay events,
	 * no tree/shrub support changes — those arrive via replicated vegetation events).
	 */
	void OnTerrainEdited(const TArray<FExoDigOp>& Ops);

	/** Server debug/test: force a tree (or shrub) to fall/remove. */
	bool DebugFellTree(uint64 TargetId, float FallYawDegrees, EVegRemovalCause Cause = EVegRemovalCause::Debug);

	// ------------------------------------------------------------------ Replication / baseline replay
	/** Client: apply ordered confirmed events (called by the manager). Plays fall animations for live events. */
	void ApplyClientVegEvents(const TArray<FExoVegEvent>& Events);
	/** Server startup / sync: record a persisted event as a baseline modification without live effects. */
	void ApplyBaselineVegEvent(const FExoVegEvent& Event);

	// ------------------------------------------------------------------ Debug / tuning
	/**
	 * Runtime density scales (0..1, clamped; 0 = absent, 1 = very dense / full generation, default 1).
	 * Applied both as the linear generation density for newly generated chunks (strict subset of the
	 * scale-1 dataset) and as an ID-hash removal filter for already-loaded chunks; triggers a visual
	 * refresh. Stored trees/shrubs and their IDs/states are never modified.
	 */
	void SetDensityScales(float InTree, float InShrub, float InGrass);
	void GetDensityScales(float& OutTree, float& OutShrub, float& OutGrass) const;
	FExoVegetationStats GetStats() const;
	/** Stage 5.5 QA: clears and rebuilds grass/shrub visuals of the chunks within RadiusChunks of the local view focus (observe/capture spawn-in growth). */
	void DebugRebuildVisualsNearFocus(int32 RadiusChunks);
	/** Stage 5.5 QA: number of grass/shrub instances still in their spawn-in growth phase. */
	int32 GetGrowingInstanceCount() const;
	/** Returns trees/shrubs (prints) near Position within RadiusCm for debug overlays; at most MaxCount. */
	void CollectDebugPlants(const FVector& PositionCm, float RadiusCm, int32 MaxCount, TArray<FExoPlantDebugDraw>& OutPlants) const;

	/** Compute rest transform of a felled tree at the current terrain (shared by server settlement and clients). */
	bool ComputeFelledRestTransform(EVegetationSpecies Species, float TreeHeightCm, float TrunkRadiusCm, const FVector& BasePositionCm, float FallYawDegrees, FVector& OutLocationCm, FRotator& OutRotation) const;

private:
	friend class AExoTreeActor;

	// Internal per-plant runtime (see cpp).
	struct FLoadedPlant
	{
		uint64 Id = 0;
		EVegetationKind Kind = EVegetationKind::Tree;
		uint8 Variant = 0;
		FIntVector ChunkCoord = FIntVector(0, 0, 0);
		FVector BasePos = FVector::ZeroVector;
		FVector SurfaceNormal = FVector::UpVector;
		float Yaw = 0.0f;
		float Scale = 1.0f;
		float HeightCm = 1000.0f;
		float TrunkRadiusCm = 30.0f;
		float MaxHealth = 100.0f;
		EVegetationSpecies Species = EVegetationSpecies::Spruce;
		float GrassColorVar = 0.5f;
	};

	struct FPlantMod
	{
		EVegetationState State = EVegetationState::Standing;
		float Health = -1.0f; // < 0: use deterministic max
		uint8 DamageStage = 0;
		float LastHitHeightCm = 0.0f;
		float LastHitYawDegrees = 0.0f;
		float FallYawDegrees = 0.0f;
		uint8 Cause = 0;
		bool bUnstable = false;
		bool bHasFinal = false;
		FVector FinalLocation = FVector::ZeroVector;
		float FinalYaw = 0.0f;
		float FinalPitch = 0.0f;
		float FinalRoll = 0.0f;
	};

	/** Stage 3.2: HISM handles of one grass tuft (detailed + low LOD; 0 = no visual). */
	struct FGrassVisualRef
	{
		uint64 Detailed = 0;
		uint64 Low = 0;
	};

	struct FChunkVegetationRuntime
	{
		FIntVector Coord = FIntVector(0, 0, 0);
		TSharedPtr<FExoVegetationChunkData> Data;
		TArray<uint64> TreeVisualHandles;
		TArray<uint64> ShrubVisualHandles;
		TArray<uint64> GrassVisualHandles;
		/** Stage 3.2: aligned 1:1 with Data->Grass (per-tuft handles for incremental removal / edit refresh). */
		TArray<FGrassVisualRef> GrassRefs;
		TMap<uint64, TArray<uint64>> TreeHandlesById;
		TMap<uint64, TArray<uint64>> ShrubHandlesById;
		TArray<uint64> TreeIds;
		TArray<uint64> ShrubIds;
		int32 VisualTreeCount = 0;
		int32 VisualShrubCount = 0;
		int32 VisualGrassCount = 0;
		bool bHasVisuals = false;
		/** Stage 3 flooding: grass/shrub IDs currently submerged (visuals removed, data kept). */
		TSet<uint64> FloodedIds;
		/** Number of trees in this chunk whose root zone is currently flooded (depth > 0). */
		int32 FloodedTreeCount = 0;
	};

	FVector ComputeViewFocusCm() const;
	void EnsureWorldActor();
	void BuildChunkVisuals(FChunkVegetationRuntime& Chunk);
	/** Shrub + grass part of BuildChunkVisuals (skips FloodedIds); also used for flood visual refresh. */
	void BuildShrubAndGrassVisuals(FChunkVegetationRuntime& Chunk);
	/** Rebuilds only shrub/grass instances of one chunk (trees/tree actors untouched). */
	void RefreshFloodedChunkVisuals(FChunkVegetationRuntime& Chunk);
	/**
	 * Stage 5.5: incremental flood visual update - hides / re-shows only the individual grass tufts and shrubs
	 * whose flood state changed (batched HISM add for the re-shown ones) instead of rebuilding the whole chunk's
	 * grass/shrub visuals (which removed and re-added thousands of instances and popped visibly near rivers).
	 */
	void ApplyFloodVisualChanges(FChunkVegetationRuntime& Chunk, const TArray<int32>& GrassHide, const TArray<int32>& GrassShow, const TArray<int32>& ShrubHide, const TArray<int32>& ShrubShow);
	void ClearChunkVisuals(FChunkVegetationRuntime& Chunk);
	void RefreshAllChunkVisuals();

	// Stage 3.2: terrain-edit grass regeneration (queued per chunk, drained budgeted in Tick).
	void QueueGrassRegenForOps(const TArray<FExoDigOp>& Ops);
	void ProcessPendingGrassRegen();
	void RegenerateGrassChunk(FChunkVegetationRuntime& Chunk, const FBox2D& Box);

	// Stage 3 flooding (see VEGETATION_DENSITY.md "Stage 3 flooding").
	/** Periodic budgeted flood sweep: hides submerged grass/shrubs, restores them when dry, records tree root flood depth. */
	void TickFloodUpdate(float DeltaSeconds);
	/** Cheap chunk-level water probe (5x5 column samples) so dry chunks cost no per-plant water queries. */
	bool ChunkHasWaterNearby(const UExoWaterSubsystem& Water, const FChunkVegetationRuntime& Chunk) const;
	void AdvanceFloodChunkCursor();
	void RemoveFloodChunkFromOrder(int64 Key);
	void ResetFloodState();
	float ComputeDensityHash(uint64 Id) const;
	bool PassesDensityFilter(uint64 Id, EVegetationKind Kind) const;

	FPlantMod& GetOrCreateMod(uint64 Id, const FLoadedPlant& Plant);
	const FPlantMod* FindMod(uint64 Id) const;
	FExoPlantInfo MakePlantInfo(const FLoadedPlant& Plant, const FPlantMod* Mod) const;
	EVegetationState ResolveState(const FLoadedPlant& Plant, const FPlantMod* Mod) const;
	float ResolveHealth(const FLoadedPlant& Plant, const FPlantMod* Mod) const;

	/** Spawns/replaces the dedicated actor for a damaged/felled tree or removes it when no longer needed. */
	void SyncTreeActor(uint64 TreeId, bool bPlayEffects, bool bLiveFall);
	void RemoveTreeActor(uint64 TreeId);
	AExoTreeActor* FindTreeActor(uint64 TreeId) const;
	void HandleFallSettled(AExoTreeActor* Actor, uint64 TreeId, const FVector& FinalLocation, const FRotator& FinalRotation);
	void SubmitEventsToManager(TArray<FExoVegEvent>& Events);

	bool EvaluateTreeSupport(const FLoadedPlant& Plant, int32& OutSolidSupports, int32& OutTotalSupports) const;
	bool EvaluateShrubSupport(const FLoadedPlant& Plant) const;
	FVector ComputeFallYawDirection(uint64 Id, const FVector& BasePos, float HitYawDegrees, bool bHasHitDirection) const;
	bool QuerySdfCm(const FVector& P, float& OutSdfCm) const;
	bool HasGroundNear(float X, float Y, float RefZ, float RangeCm, float& OutGroundZ) const;
	float TopGroundZAt(float X, float Y, float RefZ) const;
	void RemoveTreeVisualsById(uint64 TreeId);
	void RemoveShrubVisualsById(uint64 ShrubId);
	void StartFellingServer(const FLoadedPlant& Plant, FPlantMod& Mod, float FallYawDegrees, uint8 Cause, TArray<FExoVegEvent>& OutEvents);
	void FillEventCommon(FExoVegEvent& Ev, const FLoadedPlant& Plant) const;

	UPROPERTY(Transient)
	TObjectPtr<AExoVegetationWorldActor> WorldActor;

	UPROPERTY(Transient)
	TMap<uint64, TObjectPtr<AExoTreeActor>> TreeActors;

	/** PlantId -> actor that is currently falling and must emit a Settled event on completion. */
	TMap<uint64, TWeakObjectPtr<AExoTreeActor>> FallingActors;

	TMap<int64, FChunkVegetationRuntime> Chunks;
	TMap<uint64, FLoadedPlant> LoadedPlants;
	TMap<uint64, FPlantMod> Mods;
	TMap<uint64, int64> PlantChunkKeys;

	uint32 WorldSeed = 0;
	bool bWorldInitialized = false;
	bool bAuthoritative = false;
	bool bWorldActorInitialized = false;

	float TreeDensityScale = 1.0f;
	float ShrubDensityScale = 1.0f;
	float GrassDensityScale = 1.0f;

	double LastVegGenMs = 0.0;
	double TotalVegGenMs = 0.0;
	int32 VegGenSamples = 0;
	int32 LastAxeHitSeedCounter = 0;
	uint32 LastAppliedVegSequence = 0;

	// Stage 3.2: queued grass-surface refresh boxes per loaded vegetation chunk (world XY box).
	TMap<int64, FBox2D> PendingGrassRegen;
	uint64 GrassRegeneratedTotal = 0;

	// Stage 3 flooding state (game thread only).
	/** Loaded vegetation chunks in Round-robin order (keys of Chunks). */
	TArray<int64> FloodChunkOrder;
	int32 FloodChunkCursor = 0;
	int32 FloodPlantCursor = 0;
	float FloodUpdateAccumulator = 0.0f;
	/** PlantId -> root-zone flood depth (cm) for trees with depth > 0. */
	TMap<uint64, float> TreeFloodDepthCm;
	/** Stage 5.5: cached live-water cell count (Water->GetStats() recomputes sim counts on every sim mutation). */
	float FloodWaterStatsAge = 0.0f;
	int32 CachedFloodWaterCells = -1;
	/** Stage 5.5 QA (-ExoGrowTest=<seconds>): one-shot regrow of nearby visuals after the delay, for growth capture runs. */
	float GrowTestDelay = -1.0f;
	double GrowTestStartTime = -1.0;
};
