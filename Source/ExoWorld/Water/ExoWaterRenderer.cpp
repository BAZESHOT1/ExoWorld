#include "Water/ExoWaterRenderer.h"

#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "ProceduralMeshComponent.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoWaterSimulation.h"

namespace
{
	constexpr int32 ChunkCells = 32;          // 32 m x 32 m column chunk
	/** 2-cell margin around every chunk: one ring for shared grid vertices + one ring for the 3x3 smoothing kernel. */
	constexpr int32 Margin = 2;
	constexpr int32 GridCols = ChunkCells + 2 * Margin;       // 36 columns  (local -2..33)
	/** 1-vertex ring (-1..33) around the 0..32 chunk vertices for the 3x3 smoothing kernel -> 35 vertices per axis. */
	constexpr int32 VertexGrid = ChunkCells + 2 * Margin - 1;
	constexpr double ChunkSizeCm = 3200.0;

	// PMC sections per chunk column: 0 = lake / standing, 1 = river / flowing, 2 = waterfall drop faces.
	constexpr int32 SectionLake = 0;
	constexpr int32 SectionRiver = 1;
	constexpr int32 SectionWaterfall = 2;

	/** A drop face needs at least this height difference between the falling column and its neighbour (cm). */
	constexpr float MinDropFaceCm = 45.0f;
	/** Drops at or above this get mist/splash markers for ExoWaterAtmosphere (cm ~ 1.5 cells). */
	constexpr float MistDropCm = 150.0f;
	/** Waterfall drop faces are capped to this height (cm): never a wall down to the world origin / bed. */
	constexpr float DropFaceMaxCm = 450.0f;

	/** Lake/calm water drift direction used when no column velocity is available. */
	const FVector2D WindDriftDir(0.94f, 0.342f);

	TAutoConsoleVariable<int32> CVarWaterQuality(
		TEXT("Exo.Water.Quality"),
		2,
		TEXT("Water rendering quality: 0 Low (single normal layer, no refraction bend, 1 chunk/update), ")
		TEXT("1 Medium, 2 High (default), 3 Ultra (stronger sparkle/normals, faster updates)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWaterRadius(
		TEXT("Exo.Water.RenderRadius"),
		2,
		TEXT("Horizontal chunk-column radius rendered around the water stream focus (2 = 5x5 = 25 chunks, 160 m across)."),
		ECVF_Default);

	/** Master visual switch: 0 hides/clears all water meshes (A/B performance and visual debugging). */
	TAutoConsoleVariable<int32> CVarWaterRender(
		TEXT("Exo.Water.Render"),
		1,
		TEXT("Render water meshes (1 = on, 0 = off/hidden; visual A/B only, simulation keeps running)."),
		ECVF_Default);

	// --- Debug/tuning overrides (applied to the three MIDs; -1 / 0 = use the MI defaults).
	TAutoConsoleVariable<int32> CVarWaterDebugFlat(
		TEXT("Exo.Water.DebugFlat"),
		0,
		TEXT("1 = sanity mode: opaque, fully rough, non-metallic, no normal maps/foam/refraction/emissive water (diagnoses glare sources)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterSpecularOverride(
		TEXT("Exo.Water.Specular"),
		-1.0f,
		TEXT("Override clear-water Specular on all water MIDs (>= 0; default -1 = MI value 0.28-0.32)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterRoughnessOverride(
		TEXT("Exo.Water.Roughness"),
		-1.0f,
		TEXT("Override water Roughness on all water MIDs (>= 0; default -1 = MI value 0.12-0.22)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterFoamOverride(
		TEXT("Exo.Water.Foam"),
		-1.0f,
		TEXT("Override FoamStrength on all water MIDs (>= 0; default -1 = MI value)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterOpacityOverride(
		TEXT("Exo.Water.Opacity"),
		-1.0f,
		TEXT("Override BaseOpacity on all water MIDs (>= 0; default -1 = MI value)."),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarWaterRefraction(
		TEXT("Exo.Water.Refraction"),
		1,
		TEXT("Refraction on water (1 = IOR 1.33, 0 = force IOR 1.0 / no bending)."),
		ECVF_Default);
	/** Bitmask of rendered sections: bit0 = lake/flat calm, bit1 = river/flat flowing, bit2 = waterfall drop faces. */
	TAutoConsoleVariable<int32> CVarWaterSections(
		TEXT("Exo.Water.Sections"),
		7,
		TEXT("Water mesh sections to render: 1 = lake flats, 2 = river flats, 4 = waterfall faces (bitmask, default 7)."),
		ECVF_Default);

	FORCEINLINE bool InRadius(const FIntPoint& C, const FIntPoint& Focus, int32 Radius)
	{
		return FMath::Abs(C.X - Focus.X) <= Radius && FMath::Abs(C.Y - Focus.Y) <= Radius;
	}

	struct FColInfo
	{
		bool bWet = false;
		bool bWaterfall = false;
		/** Column body is Stream / River / Waterfall: selects the river material for this column's cells. */
		bool bFlowingBody = false;
		bool bLipFoam = false;
		float SurfaceZ = 0.0f;
		float DepthCm = 0.0f;
		float Speed = 0.0f;
		FVector2D Flow = FVector2D::ZeroVector;
		uint8 Body = 0;
	};

	struct FVertInfo
	{
		bool bWet = false;
		float Z = 0.0f;
		float DepthM = 0.0f;
		float Speed = 0.0f;
		float Shallow = 0.0f;
		float Body01 = 0.0f;
		FVector2D FlowDir = WindDriftDir;
	};

	FORCEINLINE float Clamp01(float V)
	{
		return FMath::Clamp(V, 0.0f, 1.0f);
	}

	/**
	 * True when the shared edge from column A (high) to neighbour B produces a waterfall drop face.
	 * Only sim-flagged waterfall columns emit vertical faces (CF_Waterfall: a cell falling into air below, or spilling
	 * laterally over a large head). Ordinary shoreline/level steps, partial-fill differences, calm lake rims and the
	 * edge of the active region NEVER emit vertical quads - the flat top sheet + DepthFade handles those.
	 */
	bool ShouldEmitDrop(const FColInfo& A, const FColInfo& B)
	{
		if (!A.bWet || !A.bWaterfall)
		{
			return false;
		}
		if (B.bWet)
		{
			return (A.SurfaceZ - B.SurfaceZ) > MinDropFaceCm;
		}
		// Waterfall cell spilling into a dry / air column.
		return A.DepthCm > 15.0f;
	}

	/** Bottom Z of the drop face from A to B (capped to DropFaceMaxCm, never down to the bed for wet neighbours). */
	float DropFaceBottomZ(const FColInfo& A, const FColInfo& B)
	{
		if (B.bWet)
		{
			return FMath::Max(B.SurfaceZ - 15.0f, A.SurfaceZ - DropFaceMaxCm); // tuck 15 cm under the lower surface
		}
		return A.SurfaceZ - FMath::Clamp(A.DepthCm + 40.0f, 100.0f, 350.0f);
	}

	void HandleWaterQualityCommand(const TArray<FString>& Args, UWorld* World)
	{
		int32 Level = CVarWaterQuality.GetValueOnGameThread();
		if (Args.Num() > 0)
		{
			Level = FCString::Atoi(*Args[0]);
		}
		Level = FMath::Clamp(Level, 0, 3);
		CVarWaterQuality->Set(Level, ECVF_SetByConsole);
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterQuality: %d (%s)."), Level,
			Level == 0 ? TEXT("Low") : Level == 1 ? TEXT("Medium") : Level == 2 ? TEXT("High") : TEXT("Ultra"));
		if (World)
		{
			if (AExoWaterWorldActor* Renderer = AExoWaterWorldActor::FindForWorld(World))
			{
				Renderer->SetQuality(Level);
			}
		}
	}

	void HandleWaterRenderStatsCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World;
		if (!W && GEngine)
		{
			W = GEngine->GetWorldContexts().Num() > 0 ? GEngine->GetWorldContexts()[0].World() : nullptr;
		}
		if (!W)
		{
			return;
		}
		AExoWaterWorldActor* Renderer = AExoWaterWorldActor::FindForWorld(W);
		UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(W);
		if (!Renderer)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderStats: no AExoWaterWorldActor in this world."));
			return;
		}
		const FExoWaterRenderStats& S = Renderer->GetRenderStats();
		UE_LOG(LogExoRender, Log,
			TEXT("ExoWaterRenderStats: quality=%d radius=%d chunks=%d pending=%d verts=%d tris=%d waterfalls=%d rebuilds=%d lastUpdate=%.2f ms peak=%.2f ms lastRebuild=%.2f ms"),
			S.Quality, Renderer->RenderRadiusChunks, S.ActiveChunks, S.PendingChunks, S.Vertices, S.Triangles,
			S.WaterfallMarkers, S.Rebuilds, S.LastUpdateMs, S.PeakUpdateMs, S.LastRebuildMs);
		if (Water)
		{
			const FExoWaterStats WS = Water->GetStats();
			UE_LOG(LogExoRender, Log,
				TEXT("ExoWaterRenderStats: water subsystem init=%d authoritative=%d regions=%d activeCells=%d liveWaterCells=%d waterfalls=%d lastSim=%.2f ms focus=(%.0f, %.0f, %.0f)"),
				WS.bInitialized ? 1 : 0, WS.bAuthoritative ? 1 : 0, WS.ActiveRegions, WS.ActiveCells, WS.WaterCells, WS.Waterfalls,
				WS.LastSimMs, Water->GetFocusCm().X, Water->GetFocusCm().Y, Water->GetFocusCm().Z);
		}
		for (const FExoWaterfallMarker& M : Renderer->GetWaterfallMarkers())
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderStats: waterfall marker at (%.0f, %.0f, %.0f) top=%.0f bottom=%.0f drop=%.0f cm strength=%.2f"),
				M.Location.X, M.Location.Y, M.Location.Z, M.TopZ, M.BottomZ, M.DropCm, M.Strength);
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoWaterQualityCmd(
		TEXT("ExoWaterQuality"),
		TEXT("ExoWaterQuality [0..3]: 0 Low, 1 Medium, 2 High, 3 Ultra (also Exo.Water.Quality)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleWaterQualityCommand));

	FAutoConsoleCommandWithWorldAndArgs GExoWaterRenderStatsCmd(
		TEXT("ExoWaterRenderStats"),
		TEXT("Log water renderer stats: active chunks, vertices, triangles, waterfall markers, update timings."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleWaterRenderStatsCommand));
}

// ===========================================================================
// AExoWaterWorldActor
// ===========================================================================
AExoWaterWorldActor::AExoWaterWorldActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickInterval = 0.1f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("WaterRoot"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);
}

AExoWaterWorldActor* AExoWaterWorldActor::FindForWorld(const UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	for (TActorIterator<AExoWaterWorldActor> It(World); It; ++It)
	{
		return *It;
	}
	return nullptr;
}

AExoWaterWorldActor* AExoWaterWorldActor::EnsureForWorld(UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	// Dedicated server / headless commandlet: nothing to draw.
	if (World->IsNetMode(NM_DedicatedServer) || !FApp::CanEverRender())
	{
		return nullptr;
	}
	if (AExoWaterWorldActor* Existing = FindForWorld(World))
	{
		return Existing;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	AExoWaterWorldActor* Actor = World->SpawnActor<AExoWaterWorldActor>(AExoWaterWorldActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Actor)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: spawned AExoWaterWorldActor for world %s (net mode %d)."),
			*World->GetName(), static_cast<int32>(World->GetNetMode()));
	}
	else
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterRenderer: failed to spawn AExoWaterWorldActor for world %s."), *World->GetName());
	}
	return Actor;
}

void AExoWaterWorldActor::BeginPlay()
{
	Super::BeginPlay();
	InitializeMaterials();
	RenderRadiusChunks = FMath::Clamp(CVarWaterRadius.GetValueOnGameThread(), 0, 3);
	LastRadiusCvarValue = RenderRadiusChunks;
	Quality = FMath::Clamp(CVarWaterQuality.GetValueOnGameThread(), 0, 3);
	LastQualityCvarValue = Quality;
	ApplyQualityToMaterials();
	SetActorTickInterval(Quality <= 0 ? 0.2f : Quality >= 3 ? 0.066f : 0.1f);
	LastSummaryLogTime = FPlatformTime::Seconds();
}

void AExoWaterWorldActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ClearAll();
	Super::EndPlay(EndPlayReason);
}

void AExoWaterWorldActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!bMaterialsReady)
	{
		InitializeMaterials();
	}
	if (UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this))
	{
		UpdateFromWater(*Water, DeltaSeconds, false);
	}
	else if (Chunks.Num() > 0 || PendingChunks.Num() > 0)
	{
		ClearAll();
	}
}

void AExoWaterWorldActor::InitializeMaterials()
{
	if (bMaterialsReady)
	{
		return;
	}
	bMaterialsReady = true;
	LakeBaseMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Water/MI_Water_Lake.MI_Water_Lake"));
	RiverBaseMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Water/MI_Water_River.MI_Water_River"));
	WaterfallBaseMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Water/MI_Water_Waterfall.MI_Water_Waterfall"));
	if (LakeBaseMat)
	{
		LakeMID = UMaterialInstanceDynamic::Create(LakeBaseMat, this);
	}
	if (RiverBaseMat)
	{
		RiverMID = UMaterialInstanceDynamic::Create(RiverBaseMat, this);
	}
	if (WaterfallBaseMat)
	{
		WaterfallMID = UMaterialInstanceDynamic::Create(WaterfallBaseMat, this);
	}
	if (!LakeMID || !RiverMID || !WaterfallMID)
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterRenderer: water materials missing (/Game/Water/MI_Water_Lake|River|Waterfall). Run Scripts/water/run_water_assets.ps1. Lake=%d River=%d Waterfall=%d"),
			LakeMID ? 1 : 0, RiverMID ? 1 : 0, WaterfallMID ? 1 : 0);
	}
	else
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: water MIDs created (Lake, River, Waterfall) from /Game/Water/MI_Water_*."));
	}
}

void AExoWaterWorldActor::ApplyQualityToMaterials()
{
	const bool bFlat = CVarWaterDebugFlat.GetValueOnGameThread() != 0;
	const bool bRefraction = CVarWaterRefraction.GetValueOnGameThread() != 0;
	const float OverSpec = CVarWaterSpecularOverride.GetValueOnGameThread();
	const float OverRough = CVarWaterRoughnessOverride.GetValueOnGameThread();
	const float OverFoam = CVarWaterFoamOverride.GetValueOnGameThread();
	const float OverOpacity = CVarWaterOpacityOverride.GetValueOnGameThread();

	const float Layer2 = (Quality >= 1 && !bFlat) ? 1.0f : 0.0f;
	const float SparkMul = bFlat ? 0.0f : (Quality == 0 ? 0.2f : Quality == 1 ? 0.6f : Quality == 2 ? 1.0f : 1.35f);
	const float NormMul = bFlat ? 0.0f : (Quality == 0 ? 0.85f : Quality == 1 ? 0.95f : Quality == 2 ? 1.0f : 1.1f);
	const float Refrac = (bFlat || !bRefraction) ? 1.0f : (Quality == 0 ? 1.0f : Quality >= 3 ? 1.35f : 1.33f);

	// Base values mirror the MI assets built by Scripts/water/build_water_assets.py (NormalStrength, SparkleStrength,
	// Roughness, Specular, FoamStrength, BaseOpacity). White-out guard: weak dielectric specular 0.28-0.32 with
	// roughness 0.12-0.22 keeps the 60000-lux sun lobe from flooding the screen; no emissive sparkle/foam lift.
	struct FBase { float Normal; float Sparkle; float Rough; float Spec; float Foam; float Opacity; };
	auto Apply = [&](UMaterialInstanceDynamic* MID, const FBase& B)
	{
		if (!MID)
		{
			return;
		}
		MID->SetScalarParameterValue(TEXT("SecondLayerStrength"), Layer2);
		MID->SetScalarParameterValue(TEXT("NormalStrength"), B.Normal * NormMul);
		MID->SetScalarParameterValue(TEXT("SparkleStrength"), B.Sparkle * SparkMul);
		MID->SetScalarParameterValue(TEXT("FoamEmissive"), 0.0f);
		MID->SetScalarParameterValue(TEXT("RefractionStrength"), Refrac);
		MID->SetScalarParameterValue(TEXT("Roughness"), bFlat ? 1.0f : (OverRough >= 0.0f ? OverRough : B.Rough));
		MID->SetScalarParameterValue(TEXT("Specular"), bFlat ? 0.0f : (OverSpec >= 0.0f ? OverSpec : B.Spec));
		MID->SetScalarParameterValue(TEXT("FoamStrength"), bFlat ? 0.0f : (OverFoam >= 0.0f ? OverFoam : B.Foam));
		MID->SetScalarParameterValue(TEXT("BaseOpacity"), bFlat ? 1.0f : (OverOpacity >= 0.0f ? OverOpacity : B.Opacity));
	};
	Apply(LakeMID, { 0.55f, 0.15f, 0.115f, 0.32f, 0.55f, 0.74f });
	Apply(RiverMID, { 0.78f, 0.20f, 0.14f, 0.32f, 0.70f, 0.84f });
	Apply(WaterfallMID, { 0.95f, 0.25f, 0.22f, 0.28f, 0.85f, 0.80f });
}

void AExoWaterWorldActor::SetQuality(int32 Level)
{
	Level = FMath::Clamp(Level, 0, 3);
	if (Level == Quality)
	{
		return;
	}
	Quality = Level;
	LastQualityCvarValue = Level;
	MaxChunksPerUpdate = Level <= 0 ? 1 : 2;
	ApplyQualityToMaterials();
	SetActorTickInterval(Level <= 0 ? 0.2f : Level >= 3 ? 0.066f : 0.1f);
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: quality -> %d (%s), chunk budget %d, tick %.3f s."),
		Level, Level == 0 ? TEXT("Low") : Level == 1 ? TEXT("Medium") : Level == 2 ? TEXT("High") : TEXT("Ultra"),
		MaxChunksPerUpdate, GetActorTickInterval());
	// Rebuild visible chunks so geometry-independent params (base colour/foam untouched) and stats stay in sync.
	MarkAllDirty();
}

void AExoWaterWorldActor::RefreshRadiusFromCVar(bool bMarkAll)
{
	const int32 Want = FMath::Clamp(CVarWaterRadius.GetValueOnGameThread(), 0, 3);
	if (Want != RenderRadiusChunks)
	{
		RenderRadiusChunks = Want;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: render radius -> %d chunk columns (%dx%d = %d max chunks)."),
			Want, Want * 2 + 1, Want * 2 + 1, (Want * 2 + 1) * (Want * 2 + 1));
		bMarkAll = true;
	}
	LastRadiusCvarValue = Want;
	if (bMarkAll && LastFocusChunk.X != MAX_int32)
	{
		MarkFocusAreaDirty(LastFocusChunk);
	}
}

void AExoWaterWorldActor::MarkAllDirty()
{
	if (LastFocusChunk.X == MAX_int32)
	{
		return;
	}
	MarkFocusAreaDirty(LastFocusChunk);
}

void AExoWaterWorldActor::MarkFocusAreaDirty(const FIntPoint& Focus)
{
	LastFocusChunk = Focus;
	for (int32 DY = -RenderRadiusChunks; DY <= RenderRadiusChunks; ++DY)
	{
		for (int32 DX = -RenderRadiusChunks; DX <= RenderRadiusChunks; ++DX)
		{
			PendingChunks.Add(FIntPoint(Focus.X + DX, Focus.Y + DY));
		}
	}
	PruneChunksOutsideRadius(Focus);
}

void AExoWaterWorldActor::PruneChunksOutsideRadius(const FIntPoint& Focus)
{
	for (auto It = Chunks.CreateIterator(); It; ++It)
	{
		if (!InRadius(It.Key(), Focus, RenderRadiusChunks))
		{
			if (It.Value().Component)
			{
				It.Value().Component->DestroyComponent();
			}
			It.RemoveCurrent();
		}
	}
	for (auto It = PendingChunks.CreateIterator(); It; ++It)
	{
		if (!InRadius(*It, Focus, RenderRadiusChunks))
		{
			It.RemoveCurrent();
		}
	}
}

UProceduralMeshComponent* AExoWaterWorldActor::GetOrCreateChunkComponent(const FIntPoint& ChunkCoord)
{
	FExoWaterChunkRender& Render = Chunks.FindOrAdd(ChunkCoord);
	if (Render.Component)
	{
		return Render.Component;
	}
	UProceduralMeshComponent* Comp = NewObject<UProceduralMeshComponent>(this, NAME_None, RF_Transient);
	if (!Comp)
	{
		return nullptr;
	}
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetupAttachment(Root, NAME_None);
	Comp->bUseAsyncCooking = false;
	Comp->bUseComplexAsSimpleCollision = false;
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetCastShadow(false);
	Comp->bReceivesDecals = false;
	Comp->bUseAsOccluder = false;
	Comp->RegisterComponent();
	if (LakeMID) { Comp->SetMaterial(SectionLake, LakeMID); }
	if (RiverMID) { Comp->SetMaterial(SectionRiver, RiverMID); }
	if (WaterfallMID) { Comp->SetMaterial(SectionWaterfall, WaterfallMID); }
	Render.Component = Comp;
	return Comp;
}

void AExoWaterWorldActor::RemoveChunk(const FIntPoint& ChunkCoord)
{
	if (FExoWaterChunkRender* Render = Chunks.Find(ChunkCoord))
	{
		if (Render->Component)
		{
			Render->Component->DestroyComponent();
		}
		Chunks.Remove(ChunkCoord);
	}
	PendingChunks.Remove(ChunkCoord);
}

void AExoWaterWorldActor::ClearAll()
{
	for (TPair<FIntPoint, FExoWaterChunkRender>& Pair : Chunks)
	{
		if (Pair.Value.Component)
		{
			Pair.Value.Component->DestroyComponent();
		}
	}
	Chunks.Empty();
	PendingChunks.Empty();
	WaterfallMarkers.Reset();
	LastFocusChunk = FIntPoint(MAX_int32, MAX_int32);
	bWasWorldInitialized = false;
	bLoggedFirstMesh = false;
	Stats.ActiveChunks = 0;
	Stats.PendingChunks = 0;
	Stats.Vertices = 0;
	Stats.Triangles = 0;
	Stats.WaterfallMarkers = 0;
}

void AExoWaterWorldActor::RecomputeAggregates()
{
	int32 Verts = 0;
	int32 Tris = 0;
	int32 Active = 0;
	WaterfallMarkers.Reset();
	for (const TPair<FIntPoint, FExoWaterChunkRender>& Pair : Chunks)
	{
		const FExoWaterChunkRender& R = Pair.Value;
		if (R.Component && R.bBuilt && R.NumVertices > 0)
		{
			++Active;
			Verts += R.NumVertices;
			Tris += R.NumTriangles;
		}
		WaterfallMarkers.Append(R.Markers);
	}
	Stats.ActiveChunks = Active;
	Stats.PendingChunks = PendingChunks.Num();
	Stats.Vertices = Verts;
	Stats.Triangles = Tris;
	Stats.WaterfallMarkers = WaterfallMarkers.Num();
	Stats.Quality = Quality;
}

void AExoWaterWorldActor::UpdateFromWater(UExoWaterSubsystem& Water, float DeltaSeconds, bool bForce)
{
	const double StartSeconds = FPlatformTime::Seconds();

	// --- Quality / radius / debug cvars live (console + scalability hooks).
	const int32 WantQuality = FMath::Clamp(CVarWaterQuality.GetValueOnGameThread(), 0, 3);
	if (WantQuality != LastQualityCvarValue)
	{
		LastQualityCvarValue = WantQuality;
		if (WantQuality != Quality)
		{
			SetQuality(WantQuality);
		}
	}
	const int32 WantRadius = FMath::Clamp(CVarWaterRadius.GetValueOnGameThread(), 0, 3);
	if (WantRadius != LastRadiusCvarValue)
	{
		RefreshRadiusFromCVar(true);
	}
	const int32 DebugSig = (CVarWaterDebugFlat.GetValueOnGameThread() != 0 ? 1 : 0) * 1000000
		+ (CVarWaterRefraction.GetValueOnGameThread() != 0 ? 1 : 0) * 100000
		+ FMath::RoundToInt(CVarWaterSpecularOverride.GetValueOnGameThread() * 1000.0f) * 10
		+ FMath::RoundToInt(CVarWaterRoughnessOverride.GetValueOnGameThread() * 1000.0f) * 7
		+ FMath::RoundToInt(CVarWaterFoamOverride.GetValueOnGameThread() * 1000.0f) * 3
		+ FMath::RoundToInt(CVarWaterOpacityOverride.GetValueOnGameThread() * 1000.0f);
	if (DebugSig != LastDebugSignature)
	{
		LastDebugSignature = DebugSig;
		ApplyQualityToMaterials();
	}
	const int32 WantSections = FMath::Clamp(CVarWaterSections.GetValueOnGameThread(), 0, 7);
	if (WantSections != LastSectionMask)
	{
		LastSectionMask = WantSections;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: Exo.Water.Sections -> %d (bitmask lake=1 river=2 waterfall=4)."), WantSections);
		MarkFocusAreaDirty(LastFocusChunk.X != MAX_int32 ? LastFocusChunk : FocusChunk);
	}
	const int32 WantRender = CVarWaterRender.GetValueOnGameThread() != 0 ? 1 : 0;
	if (WantRender != LastRenderEnabled)
	{
		LastRenderEnabled = WantRender;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: Exo.Water.Render -> %d (%s)."), WantRender, WantRender ? TEXT("water meshes visible") : TEXT("water meshes hidden"));
		if (!WantRender)
		{
			ClearAll();
		}
	}
	if (WantRender == 0)
	{
		// Hidden for A/B: keep the dirty set drained so re-enabling does not rebuild stale chunks.
		TArray<FIntVector> IgnoredDirty;
		Water.DrainDirtyRenderRegions(IgnoredDirty);
		Stats.ActiveChunks = 0;
		Stats.PendingChunks = 0;
		Stats.Vertices = 0;
		Stats.Triangles = 0;
		Stats.LastUpdateMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	if (!Water.IsWorldInitialized())
	{
		if (bWasWorldInitialized || Chunks.Num() > 0)
		{
			ClearAll();
		}
		Stats.LastUpdateMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	// --- Focus chunk tracking.
	const FVector Focus = Water.GetFocusCm();
	const FIntPoint NewFocus(FMath::FloorToInt(Focus.X / ChunkSizeCm), FMath::FloorToInt(Focus.Y / ChunkSizeCm));
	const bool bFirstUpdate = !bWasWorldInitialized;
	if (bFirstUpdate)
	{
		bWasWorldInitialized = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: water world active (focus %.0f, %.0f, %.0f cm -> chunk %d,%d); rendering %dx%d chunk columns."),
			Focus.X, Focus.Y, Focus.Z, NewFocus.X, NewFocus.Y, RenderRadiusChunks * 2 + 1, RenderRadiusChunks * 2 + 1);
	}
	FocusChunk = NewFocus;
	if (bFirstUpdate || NewFocus != LastFocusChunk)
	{
		MarkFocusAreaDirty(NewFocus);
	}

	// --- Dirty chunk regions reported by the simulation (3D chunk coords -> XY columns).
	TArray<FIntVector> DirtyRegions;
	Water.DrainDirtyRenderRegions(DirtyRegions);
	for (const FIntVector& D : DirtyRegions)
	{
		const FIntPoint C(D.X, D.Y);
		if (InRadius(C, NewFocus, RenderRadiusChunks))
		{
			PendingChunks.Add(C);
		}
	}

	// --- Budgeted rebuild. Flowing water dirties its chunks every sim step (10 Hz); rebuilding a chunk recreates
	// its PMC scene proxy, so each chunk is throttled to at most once per MinInterval (0.10-0.35 s by quality).
	const double NowSeconds = FPlatformTime::Seconds();
	const double MinInterval = Quality <= 0 ? 0.35 : Quality == 1 ? 0.20 : Quality == 2 ? 0.14 : 0.10;
	int32 Budget = FMath::Max(1, MaxChunksPerUpdate);
	if (bForce)
	{
		Budget = FMath::Max(Budget, 4);
	}
	int32 Rebuilt = 0;
	bool bChanged = false;
	// NOTE: TSet iterators must always be incremented after RemoveCurrent() (TSparseArray slot stays in place
	// as a free slot), hence ++It lives in the for-header for every branch.
	for (auto It = PendingChunks.CreateIterator(); It && Rebuilt < Budget; ++It)
	{
		const FIntPoint C = *It;
		if (!InRadius(C, NewFocus, RenderRadiusChunks))
		{
			It.RemoveCurrent();
			continue;
		}
		const FExoWaterChunkRender* Existing = Chunks.Find(C);
		if (Existing && Existing->bBuilt && (NowSeconds - Existing->LastRebuildSeconds) < MinInterval)
		{
			continue; // keep queued for a later tick
		}
		RebuildChunk(C, Water);
		It.RemoveCurrent();
		++Rebuilt;
		bChanged = true;
	}
	if (bChanged || bFirstUpdate)
	{
		RecomputeAggregates();
	}
	else
	{
		Stats.PendingChunks = PendingChunks.Num();
	}

	const double EndSeconds = FPlatformTime::Seconds();
	Stats.LastUpdateMs = (EndSeconds - StartSeconds) * 1000.0;
	Stats.PeakUpdateMs = FMath::Max(Stats.PeakUpdateMs, Stats.LastUpdateMs);
	Stats.Quality = Quality;

	if (bFirstUpdate || (!bLoggedFirstMesh && Stats.ActiveChunks > 0))
	{
		bLoggedFirstMesh = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: first mesh: chunks=%d verts=%d tris=%d waterfalls=%d rebuild=%.2f ms (update %.2f ms)."),
			Stats.ActiveChunks, Stats.Vertices, Stats.Triangles, Stats.WaterfallMarkers, Stats.LastRebuildMs, Stats.LastUpdateMs);
		// Debug aid: log the baseline lakes around the focus so testers know where mist should appear.
		TArray<ExoHydrology::FDebugLake> Lakes;
		const FBox2D LakeBox(FVector2D(Focus.X - 30000.0, Focus.Y - 30000.0), FVector2D(Focus.X + 30000.0, Focus.Y + 30000.0));
		Water.CollectLakesInBox(LakeBox, Lakes);
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: %d lake(s) within 300 m of the focus (subsystem list)."), Lakes.Num());
		for (const ExoHydrology::FDebugLake& L : Lakes)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer:   lake centre (%.0f, %.0f) surface %.0f cm radius %.0f cm (%.0f m)."),
				L.CenterCm.X, L.CenterCm.Y, L.SurfaceZcm, L.RadiusCm, L.RadiusCm * 0.01f);
		}
	}

	// Periodic low-rate summary (only when something is still pending or the 10 s heartbeat fires).
	if (EndSeconds - LastSummaryLogTime >= 10.0)
	{
		LastSummaryLogTime = EndSeconds;
		if (Stats.ActiveChunks > 0 || Stats.PendingChunks > 0)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterRender: chunks=%d pending=%d verts=%d tris=%d waterfalls=%d rebuilds=%d lastMs=%.2f peakMs=%.2f quality=%d radius=%d."),
				Stats.ActiveChunks, Stats.PendingChunks, Stats.Vertices, Stats.Triangles, Stats.WaterfallMarkers,
				Stats.Rebuilds, Stats.LastUpdateMs, Stats.PeakUpdateMs, Quality, RenderRadiusChunks);
		}
	}
}

void AExoWaterWorldActor::RebuildChunk(const FIntPoint& ChunkCoord, UExoWaterSubsystem& Water)
{
	const double StartSeconds = FPlatformTime::Seconds();
	const double X0 = static_cast<double>(ChunkCoord.X) * ChunkSizeCm;
	const double Y0 = static_cast<double>(ChunkCoord.Y) * ChunkSizeCm;

	// --- 1. Collect live cells in the chunk + 2 m margin (36 x 36 columns, full vertical range).
	const double MarginCm = static_cast<double>(Margin) * 100.0;
	const FBox QueryBox(FVector(X0 - MarginCm, Y0 - MarginCm, -1000000.0), FVector(X0 + ChunkSizeCm + MarginCm, Y0 + ChunkSizeCm + MarginCm, 1000000.0));
	TArray<FExoWaterCellView> Cells;
	Water.CollectCellsInBox(QueryBox, Cells);

	TArray<FColInfo> Cols;
	Cols.SetNumZeroed(GridCols * GridCols);
	const int32 BaseCellX = ChunkCoord.X * ChunkCells - Margin;
	const int32 BaseCellY = ChunkCoord.Y * ChunkCells - Margin;
	for (const FExoWaterCellView& Cell : Cells)
	{
		if (Cell.Fill <= 0.02f || !FMath::IsFinite(Cell.SurfaceZcm))
		{
			continue;
		}
		const int32 GX = Cell.Cell.X - BaseCellX;
		const int32 GY = Cell.Cell.Y - BaseCellY;
		if (GX < 0 || GX >= GridCols || GY < 0 || GY >= GridCols)
		{
			continue;
		}
		FColInfo& Col = Cols[GY * GridCols + GX];
		if (!Col.bWet || Cell.SurfaceZcm > Col.SurfaceZ)
		{
			Col.bWet = true;
			Col.bWaterfall = Cell.bWaterfall;
			Col.SurfaceZ = Cell.SurfaceZcm;
			Col.DepthCm = FMath::Clamp(Cell.DepthCm, 0.0f, 5000.0f);
			Col.Flow = FVector2D(Cell.Velocity.X, Cell.Velocity.Y);
			Col.Speed = Col.Flow.Size();
			Col.Body = Cell.BodyType;
			Col.bFlowingBody = (Col.Body == static_cast<uint8>(EExoWaterBody::Stream) || Col.Body == static_cast<uint8>(EExoWaterBody::River) || Col.Body == static_cast<uint8>(EExoWaterBody::Waterfall));
		}
	}

	// --- 2. Lip foam hint: only columns with an outgoing waterfall drop face (plus their neighbours) get foam.
	for (int32 GY = 1; GY <= ChunkCells + 2 * Margin - 2; ++GY)
	{
		for (int32 GX = 1; GX <= ChunkCells + 2 * Margin - 2; ++GX)
		{
			FColInfo& A = Cols[GY * GridCols + GX];
			if (!A.bWet || !A.bWaterfall)
			{
				continue;
			}
			const FColInfo& PX = Cols[GY * GridCols + GX + 1];
			const FColInfo& NX = Cols[GY * GridCols + GX - 1];
			const FColInfo& PY = Cols[(GY + 1) * GridCols + GX];
			const FColInfo& NY = Cols[(GY - 1) * GridCols + GX];
			if (ShouldEmitDrop(A, PX) || ShouldEmitDrop(A, NX) || ShouldEmitDrop(A, PY) || ShouldEmitDrop(A, NY))
			{
				A.bLipFoam = true;
			}
		}
	}

	// --- 3. Grid vertex data (35 x 35 extended vertices, v = 0..34 <-> local vertex coordinate i = v - 1, i.e.
	// -1..33): mean of the up-to-4 wet columns touching the vertex. Extended vertex v touches grid columns (v, v+1).
	TArray<FVertInfo> Verts;
	Verts.SetNumZeroed(VertexGrid * VertexGrid);
	for (int32 VY = 0; VY < VertexGrid; ++VY)
	{
		for (int32 VX = 0; VX < VertexGrid; ++VX)
		{
			int32 WetCount = 0;
			bool bLip = false;
			float SumZ = 0.0f;
			float SumSpeed = 0.0f;
			float SumDepthM = 0.0f;
			float SumBody = 0.0f;
			FVector2D SumFlow(0.0f, 0.0f);
			for (int32 AY = 0; AY <= 1; ++AY)
			{
				for (int32 AX = 0; AX <= 1; ++AX)
				{
					const FColInfo& Col = Cols[(VY + AY) * GridCols + (VX + AX)];
					if (!Col.bWet)
					{
						continue;
					}
					++WetCount;
					bLip |= Col.bLipFoam;
					SumZ += Col.SurfaceZ;
					SumSpeed += Col.Speed;
					SumDepthM += Col.DepthCm * 0.01f;
					SumFlow += Col.Flow;
					SumBody += Col.bFlowingBody ? 1.0f : 0.0f;
				}
			}
			if (WetCount == 0)
			{
				continue;
			}
			FVertInfo& V = Verts[VY * VertexGrid + VX];
			V.bWet = true;
			const float Inv = 1.0f / static_cast<float>(WetCount);
			V.Z = SumZ * Inv;
			V.Speed = SumSpeed * Inv;
			V.DepthM = SumDepthM * Inv;
			V.Body01 = SumBody * Inv;
			const FVector2D AvgFlow = SumFlow * Inv;
			V.FlowDir = AvgFlow.SizeSquared() > 9.0f ? AvgFlow.GetSafeNormal() : WindDriftDir;
			// ShallowFoam01: waterline rim (vertex touches a dry/border column), waterfall lip, or shallow water.
			const float Boundary = WetCount < 4 ? 1.0f : 0.0f;
			const float ShallowDepth = Clamp01(1.0f - V.DepthM / 0.45f);
			V.Shallow = FMath::Max3(Boundary, bLip ? 1.0f : 0.0f, ShallowDepth);
		}
	}

	// --- 3b. Height smoothing: 3x3 kernel (centre weight 2, wet 4-neighbours weight 1) over the extended vertex grid.
	// Deterministic from column data and identical at shared chunk borders (the 2-cell margin covers the full
	// kernel), so the two chunks meeting at a border compute bit-identical border heights and the sheet reads as one
	// continuous surface without per-cell steps. Dry vertices keep Z = 0 and are never used as wet.
	{
		TArray<float> RawZ;
		RawZ.SetNumZeroed(VertexGrid * VertexGrid);
		for (int32 VY = 0; VY < VertexGrid; ++VY)
		{
			for (int32 VX = 0; VX < VertexGrid; ++VX)
			{
				RawZ[VY * VertexGrid + VX] = Verts[VY * VertexGrid + VX].Z;
			}
		}
		for (int32 VY = 0; VY < VertexGrid; ++VY)
		{
			for (int32 VX = 0; VX < VertexGrid; ++VX)
			{
				FVertInfo& V = Verts[VY * VertexGrid + VX];
				if (!V.bWet)
				{
					continue;
				}
				float Sum = RawZ[VY * VertexGrid + VX] * 2.0f;
				float Weight = 2.0f;
				if (VX > 0 && Verts[VY * VertexGrid + VX - 1].bWet) { Sum += RawZ[VY * VertexGrid + VX - 1]; Weight += 1.0f; }
				if (VX + 1 < VertexGrid && Verts[VY * VertexGrid + VX + 1].bWet) { Sum += RawZ[VY * VertexGrid + VX + 1]; Weight += 1.0f; }
				if (VY > 0 && Verts[(VY - 1) * VertexGrid + VX].bWet) { Sum += RawZ[(VY - 1) * VertexGrid + VX]; Weight += 1.0f; }
				if (VY + 1 < VertexGrid && Verts[(VY + 1) * VertexGrid + VX].bWet) { Sum += RawZ[(VY + 1) * VertexGrid + VX]; Weight += 1.0f; }
				V.Z = Sum / Weight;
			}
		}
	}

	// --- 4. Build mesh sections.
	TArray<FVector> LV[3];
	TArray<int32> LT[3];
	TArray<FVector> LN[3];
	TArray<FVector2D> LUV0[3];
	TArray<FVector2D> LUV1[3];
	TArray<FVector2D> LUV2[3];
	TArray<FLinearColor> LC[3];
	TArray<FProcMeshTangent> LTG[3];
	TArray<FExoWaterfallMarker> Markers;

	auto AddFlatVertex = [&](int32 Section, const FVertInfo& V, double WX, double WY)
	{
		const int32 Index = LV[Section].Num();
		LV[Section].Add(FVector(WX, WY, static_cast<double>(V.Z)));
		LN[Section].Add(FVector(0.0, 0.0, 1.0));
		LUV0[Section].Add(FVector2D(WX * 0.01, WY * 0.01));
		LUV1[Section].Add(V.FlowDir);
		LUV2[Section].Add(FVector2D(Clamp01(V.Speed / 200.0f), FMath::Max(V.DepthM, 0.0f)));
		LC[Section].Add(FLinearColor(V.Shallow, 0.0f, V.Body01, 1.0f));
		LTG[Section].Add(FProcMeshTangent(1.0f, 0.0f, 0.0f));
		return Index;
	};

	// 4a. Flat top surface quads (emit when >= 2 of 4 corners are wet).
	for (int32 J = 0; J < ChunkCells; ++J)
	{
		for (int32 I = 0; I < ChunkCells; ++I)
		{
			// Chunk vertex (I,J) = extended vertex (I+1, J+1); wet flags and smoothed heights come from the 35x35 grid.
			const FVertInfo& R00 = Verts[(J + 1) * VertexGrid + (I + 1)];
			const FVertInfo& R01 = Verts[(J + 2) * VertexGrid + (I + 1)];
			const FVertInfo& R10 = Verts[(J + 1) * VertexGrid + (I + 2)];
			const FVertInfo& R11 = Verts[(J + 2) * VertexGrid + (I + 2)];
			const int32 WetCount = (R00.bWet ? 1 : 0) + (R01.bWet ? 1 : 0) + (R10.bWet ? 1 : 0) + (R11.bWet ? 1 : 0);
			if (WetCount < 2)
			{
				continue;
			}
			// Shoreline quads (2-3 wet corners) extend ~0.5-1 m into the dry bank. Their dry corners must NOT keep
			// the zero-initialised height (Z = 0 would stretch the quad into a cliff down to world zero): clamp every
			// dry corner to the mean of this quad's wet corners and mark it as shoreline foam (ShallowFoam01 = 1).
			FVertInfo V[4] = { R00, R01, R10, R11 };
			if (WetCount < 4)
			{
				float AvgZ = 0.0f;
				float AvgSpeed = 0.0f;
				float AvgDepthM = 0.0f;
				float AvgBody = 0.0f;
				FVector2D AvgFlow(0.0f, 0.0f);
				for (int32 C = 0; C < 4; ++C)
				{
					const FVertInfo& Src = (C == 0) ? R00 : (C == 1) ? R01 : (C == 2) ? R10 : R11;
					if (Src.bWet)
					{
						AvgZ += Src.Z;
						AvgSpeed += Src.Speed;
						AvgDepthM += Src.DepthM;
						AvgBody += Src.Body01;
						AvgFlow += Src.FlowDir;
					}
				}
				const float InvW = 1.0f / static_cast<float>(WetCount);
				AvgZ *= InvW;
				AvgSpeed *= InvW;
				AvgDepthM *= InvW;
				AvgBody *= InvW;
				for (int32 C = 0; C < 4; ++C)
				{
					if (!V[C].bWet)
					{
						V[C].bWet = true;
						V[C].Z = AvgZ;
						V[C].Speed = AvgSpeed;
						V[C].DepthM = AvgDepthM;
						V[C].Body01 = AvgBody;
						V[C].FlowDir = AvgFlow.SizeSquared() > 1e-4f ? AvgFlow.GetSafeNormal() : WindDriftDir;
						V[C].Shallow = 1.0f;
					}
				}
			}
			const FVertInfo& V00 = V[0];
			const FVertInfo& V01 = V[1];
			const FVertInfo& V10 = V[2];
			const FVertInfo& V11 = V[3];
			// Section choice is per COLUMN (body type), not per speed threshold: no lake/river material alternation
			// between neighbouring cells. Shoreline quads whose own cell is dry take the majority of their wet corners.
			const FColInfo& OwnCol = Cols[(J + Margin) * GridCols + (I + Margin)];
			const float MaxBody = FMath::Max(FMath::Max(V00.Body01, V01.Body01), FMath::Max(V10.Body01, V11.Body01));
			const bool bFlowing = OwnCol.bWet ? (OwnCol.bFlowingBody || OwnCol.bWaterfall) : (MaxBody >= 0.5f);
			const int32 Section = bFlowing ? SectionRiver : SectionLake;

			const double QX = X0 + static_cast<double>(I) * 100.0;
			const double QY = Y0 + static_cast<double>(J) * 100.0;
			// Winding: front face up (+Z): (v00, v01, v10) and (v10, v01, v11)  [cross(C-A, B-A) = +Z].
			const int32 A = AddFlatVertex(Section, V00, QX, QY);
			const int32 B = AddFlatVertex(Section, V01, QX, QY + 100.0);
			const int32 C = AddFlatVertex(Section, V10, QX + 100.0, QY);
			const int32 D = AddFlatVertex(Section, V11, QX + 100.0, QY + 100.0);
			LT[Section].Add(A); LT[Section].Add(B); LT[Section].Add(C);
			LT[Section].Add(C); LT[Section].Add(B); LT[Section].Add(D);
		}
	}

	// 4b. Waterfall / drop faces (owned by the chunk containing the high column).
	auto EmitDropFace = [&](const FColInfo& A, const FColInfo& B, int32 DirX, int32 DirY, double EdgeMidX, double EdgeMidY)
	{
		const FVector2D Nf(static_cast<float>(DirX), static_cast<float>(DirY));
		// S = (Nf.y, -Nf.x): edge direction so that cross(S, -Z) = Nf (front face points at the lower column).
		const FVector2D S(Nf.Y, -Nf.X);
		const FVector2D P0 = FVector2D(EdgeMidX, EdgeMidY) - S * 50.0f;
		const FVector2D P1 = FVector2D(EdgeMidX, EdgeMidY) + S * 50.0f;
		const float ZTop = A.SurfaceZ;
		const float ZBot = DropFaceBottomZ(A, B);
		const float Drop = ZTop - (B.bWet ? B.SurfaceZ : ZBot);
		if (Drop <= MinDropFaceCm)
		{
			return;
		}
		const bool bEdgeAlongY = FMath::Abs(DirX) > 0;
		const FVector Normal(Nf.X, Nf.Y, 0.0);
		const FVector TangentX(-S.X, -S.Y, 0.0);
		const FVector2D FlowDir = (A.Speed > 10.0f && !A.Flow.IsNearlyZero()) ? A.Flow.GetSafeNormal() : Nf;
		const FVector2D UV2(Clamp01(A.Speed / 200.0f), FMath::Max(A.DepthCm * 0.01f, 0.0f));

		auto AddDropVertex = [&](const FVector2D& P, float Z)
		{
			const int32 Index = LV[SectionWaterfall].Num();
			LV[SectionWaterfall].Add(FVector(P.X, P.Y, static_cast<double>(Z)));
			LN[SectionWaterfall].Add(Normal);
			const double U = (bEdgeAlongY ? P.Y : P.X) * 0.01;
			LUV0[SectionWaterfall].Add(FVector2D(U, -static_cast<double>(Z) * 0.01));
			LUV1[SectionWaterfall].Add(FlowDir);
			LUV2[SectionWaterfall].Add(UV2);
			LC[SectionWaterfall].Add(FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
			LTG[SectionWaterfall].Add(FProcMeshTangent(TangentX.X, TangentX.Y, 0.0f));
			return Index;
		};
		// A0 = top P0, B0 = bottom P0, A1 = top P1, B1 = bottom P1; triangles (A0, B0, A1) and (A1, B0, B1).
		const int32 IA0 = AddDropVertex(P0, ZTop);
		const int32 IB0 = AddDropVertex(P0, ZBot);
		const int32 IA1 = AddDropVertex(P1, ZTop);
		const int32 IB1 = AddDropVertex(P1, ZBot);
		LT[SectionWaterfall].Add(IA0); LT[SectionWaterfall].Add(IB0); LT[SectionWaterfall].Add(IA1);
		LT[SectionWaterfall].Add(IA1); LT[SectionWaterfall].Add(IB0); LT[SectionWaterfall].Add(IB1);

		if (Drop >= MistDropCm)
		{
			FExoWaterfallMarker Marker;
			Marker.Location = FVector(EdgeMidX, EdgeMidY, static_cast<double>(B.bWet ? B.SurfaceZ : ZBot));
			Marker.TopZ = ZTop;
			Marker.BottomZ = ZBot;
			Marker.DropCm = Drop;
			Marker.Strength = Clamp01(Drop / 400.0f);
			Markers.Add(Marker);
		}
	};

	for (int32 J = 0; J < ChunkCells; ++J)
	{
		for (int32 I = 0; I < ChunkCells; ++I)
		{
			const FColInfo& A = Cols[(J + Margin) * GridCols + (I + Margin)];
			if (!A.bWet || !A.bWaterfall)
			{
				continue; // vertical drop faces are emitted only by sim-flagged waterfall columns
			}
			const double CX = X0 + static_cast<double>(I) * 100.0;
			const double CY = Y0 + static_cast<double>(J) * 100.0;
			// +X neighbour
			{
				const FColInfo& B = Cols[(J + Margin) * GridCols + (I + Margin + 1)];
				if (ShouldEmitDrop(A, B))
				{
					EmitDropFace(A, B, 1, 0, CX + 100.0, CY + 50.0);
				}
			}
			// -X neighbour
			{
				const FColInfo& B = Cols[(J + Margin) * GridCols + (I + Margin - 1)];
				if (ShouldEmitDrop(A, B))
				{
					EmitDropFace(A, B, -1, 0, CX, CY + 50.0);
				}
			}
			// +Y neighbour
			{
				const FColInfo& B = Cols[(J + Margin + 1) * GridCols + (I + Margin)];
				if (ShouldEmitDrop(A, B))
				{
					EmitDropFace(A, B, 0, 1, CX + 50.0, CY + 100.0);
				}
			}
			// -Y neighbour
			{
				const FColInfo& B = Cols[(J + Margin - 1) * GridCols + (I + Margin)];
				if (ShouldEmitDrop(A, B))
				{
					EmitDropFace(A, B, 0, -1, CX + 50.0, CY);
				}
			}
		}
	}

	// --- 5. Upload to the chunk's PMC (or clear it when empty).
	FExoWaterChunkRender& Render = Chunks.FindOrAdd(ChunkCoord);
	int32 TotalVerts = 0;
	int32 TotalTris = 0;
	for (int32 Sec = 0; Sec < 3; ++Sec)
	{
		TotalVerts += LV[Sec].Num();
		TotalTris += LT[Sec].Num() / 3;
	}
	Render.Markers = MoveTemp(Markers);
	const bool bFirstNonEmptyBuild = !Render.bBuilt || Render.NumVertices <= 0;
	Render.NumVertices = TotalVerts;
	Render.NumTriangles = TotalTris;
	Render.bBuilt = true;
	Render.LastRebuildSeconds = StartSeconds;

	if (TotalTris == 0)
	{
		if (Render.Component)
		{
			Render.Component->ClearAllMeshSections();
		}
		++Stats.Rebuilds;
		Stats.LastRebuildMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	UProceduralMeshComponent* Comp = Render.Component ? Render.Component.Get() : GetOrCreateChunkComponent(ChunkCoord);
	if (!Comp)
	{
		return;
	}
	static const TArray<FVector2D> EmptyUV3;
	const int32 SectionMask = FMath::Clamp(CVarWaterSections.GetValueOnGameThread(), 0, 7);
	for (int32 Sec = 0; Sec < 3; ++Sec)
	{
		if (LT[Sec].Num() >= 3 && (SectionMask & (1 << Sec)))
		{
			Comp->CreateMeshSection_LinearColor(Sec, LV[Sec], LT[Sec], LN[Sec], LUV0[Sec], LUV1[Sec], LUV2[Sec], EmptyUV3, LC[Sec], LTG[Sec], /*bCreateCollision*/ false, /*bSRGBConversion*/ false);
		}
		else
		{
			Comp->ClearMeshSection(Sec);
		}
	}

	// One-shot geometry diagnostics per chunk (kinds, counts, Z ranges) - helps identify runaway/oversized sections.
	if (bFirstNonEmptyBuild && TotalTris > 0)
	{
		auto ZRange = [](const TArray<FVector>& Verts) -> FString
		{
			if (Verts.Num() == 0)
			{
				return TEXT("-");
			}
			double ZMin = Verts[0].Z, ZMax = Verts[0].Z;
			for (const FVector& P : Verts)
			{
				ZMin = FMath::Min(ZMin, P.Z);
				ZMax = FMath::Max(ZMax, P.Z);
			}
			return FString::Printf(TEXT("z[%.0f..%.0f]"), ZMin, ZMax);
		};
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: chunk (%d,%d) built: lake %d v/%d t %s, river %d v/%d t %s, waterfall %d v/%d t %s, markers %d."),
			ChunkCoord.X, ChunkCoord.Y,
			LV[0].Num(), LT[0].Num() / 3, *ZRange(LV[0]),
			LV[1].Num(), LT[1].Num() / 3, *ZRange(LV[1]),
			LV[2].Num(), LT[2].Num() / 3, *ZRange(LV[2]),
			Render.Markers.Num());
	}
	// Re-assert materials (SetMaterial on UMeshComponent keeps override slots across section rebuilds; harmless).
	if (LakeMID) { Comp->SetMaterial(SectionLake, LakeMID); }
	if (RiverMID) { Comp->SetMaterial(SectionRiver, RiverMID); }
	if (WaterfallMID) { Comp->SetMaterial(SectionWaterfall, WaterfallMID); }

	++Stats.Rebuilds;
	Stats.LastRebuildMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
}
