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
#include "World/ExoChunkSubsystem.h"
#include "Vegetation/ExoVegPerf.h"

namespace
{
	constexpr int32 ChunkCells = 32;          // 32 m x 32 m column chunk
	/**
	 * 4-cell margin around every chunk: two 3x3 height-smoothing passes (radius 2) need raw columns up to 2 cells
	 * outside the smoothed range that the 0.5 m sub-grid evaluates (smoothed cells -2..33 -> raw -4..35).
	 */
	constexpr int32 Margin = 4;
	constexpr int32 GridCols = ChunkCells + 2 * Margin;       // 40 columns  (local -4..35)
	constexpr double ChunkSizeCm = 3200.0;

	/** Flat surface sub-grid: 0.5 m (2 sub-cells per 1 m column -> 64x64 sub-quads per chunk, 65x65 vertices). */
	constexpr int32 SubX = 2;
	constexpr int32 SubCellCm = 100 / SubX;                   // 50 cm
	constexpr int32 SubN = ChunkCells * SubX;                 // 64 sub-cells per chunk axis
	/** Sample lattice = chunk lattice (0..SubN) plus one ring on each side (ks = -1..SubN+1) for analytic normals. */
	constexpr int32 SampleCount = SubN + 3;                   // 67 samples per axis

	/** Shore skirt: water may continue over dry bank terrain below the water level up to this far from a wet column. */
	constexpr float ExtendDistCm = 100.0f;
	/** Bank vertices are placed this far BELOW the sampled bank surface so the sheet's outer edge is buried. */
	constexpr float BankSinkCm = 3.0f;
	/** A bank vertex never rises more than this above the local water level (steeper banks stay buried inside the cliff). */
	constexpr float MaxBankRiseCm = 120.0f;
	/** Two neighbouring 1 m water columns with a height jump above this are NOT blended by the smoothing passes. */
	constexpr float SmoothMaxStepCm = 70.0f;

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

	/**
	 * Stage 5.7 OPT-WORLD: max rebuild frequency of one water chunk column while its simulation cells keep
	 * changing (flowing rivers dirty their chunks every sim step). Negative = AUTO from the quality preset
	 * (UExoWorldSettings::Quality): Low 1.6, Medium 2.8, High 4.0, Ultra 6.5 Hz - matches the legacy per-quality
	 * intervals (0.60 / 0.35 / 0.25 / 0.15 s). 0 = legacy fixed intervals, > 0 = explicit Hz.
	 */
	TAutoConsoleVariable<float> CVarWaterUpdateHz(
		TEXT("Exo.Water.UpdateHz"), -1.0f,
		TEXT("Max rebuild frequency (Hz) of a water chunk column (negative = AUTO per quality preset: 1.6 / 2.8 / 4.0 / 6.5; 0 = legacy intervals; >0 explicit Hz)."),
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

	/** One 0.5 m sub-grid sample of the water surface / shoreline field. */
	struct FSubSample
	{
		/** Bilinear wet-column weight sum > 0: the sample lies inside the wet-column interpolation support. */
		bool bWet = false;
		/** Corner of at least one emitted flat quad: wet support or extended water / bank skirt vertex. */
		bool bWater = false;
		/** Dry column but covered by water at the local water level (sheet continues to the real waterline). */
		bool bExt = false;
		/** Dry bank vertex: placed at the sampled bank terrain (buried slightly below it). */
		bool bBank = false;
		float Z = 0.0f;
		/** Wet weight sum (0..1): < 1 near the edge of the wet columns -> shoreline foam hint. */
		float W = 0.0f;
		float Speed = 0.0f;
		float DepthM = 0.0f;
		float Body01 = 0.0f;
		float Shallow = 0.0f;
		FVector2D Flow = WindDriftDir;
		FVector Normal = FVector(0.0, 0.0, 1.0);
	};

	/** Extrapolated water level / attributes at a dry sub-vertex (kernel-weighted wet columns within 180 cm). */
	struct FExtrapResult
	{
		bool bAny = false;
		float Z = 0.0f;
		float Speed = 0.0f;
		float DepthM = 0.0f;
		float Body01 = 0.0f;
		float Lip = 0.0f;
		float MinDistCm = 1.0e9f;
		FVector2D Flow = WindDriftDir;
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

	// Base values mirror the MI assets built by Scripts/water/build_water_assets.py (Stage 4: NormalStrength,
	// NormalStrengthB, SparkleStrength, Roughness, Specular, FoamStrength, BaseOpacity, FresnelOpacity,
	// GeoNormalStrength). F0 = 0.16 * Specular^2 (0.35 -> ~0.02), roughness 0.085-0.18 clear water, foam matte,
	// no emissive foam/sparkle lift: the 60000-lux sun never blooms into a white wall.
	struct FBase { float Normal; float NormalB; float Sparkle; float Rough; float Spec; float Foam; float Opacity; float FresnelOp; float GeoNormal; };
	auto Apply = [&](UMaterialInstanceDynamic* MID, const FBase& B)
	{
		if (!MID)
		{
			return;
		}
		MID->SetScalarParameterValue(TEXT("SecondLayerStrength"), Layer2);
		MID->SetScalarParameterValue(TEXT("NormalStrength"), B.Normal * NormMul);
		MID->SetScalarParameterValue(TEXT("NormalStrengthB"), B.NormalB * NormMul);
		MID->SetScalarParameterValue(TEXT("GeoNormalStrength"), bFlat ? 0.0f : B.GeoNormal);
		MID->SetScalarParameterValue(TEXT("SparkleStrength"), B.Sparkle * SparkMul);
		MID->SetScalarParameterValue(TEXT("FoamEmissive"), 0.0f);
		MID->SetScalarParameterValue(TEXT("RefractionStrength"), Refrac);
		MID->SetScalarParameterValue(TEXT("Roughness"), bFlat ? 1.0f : (OverRough >= 0.0f ? OverRough : B.Rough));
		MID->SetScalarParameterValue(TEXT("Specular"), bFlat ? 0.0f : (OverSpec >= 0.0f ? OverSpec : B.Spec));
		MID->SetScalarParameterValue(TEXT("FoamStrength"), bFlat ? 0.0f : (OverFoam >= 0.0f ? OverFoam : B.Foam));
		MID->SetScalarParameterValue(TEXT("BaseOpacity"), bFlat ? 1.0f : (OverOpacity >= 0.0f ? OverOpacity : B.Opacity));
		MID->SetScalarParameterValue(TEXT("FresnelOpacity"), bFlat ? 0.0f : B.FresnelOp);
	};
	Apply(LakeMID, { 0.52f, 0.32f, 0.15f, 0.085f, 0.35f, 0.62f, 0.72f, 0.50f, 1.0f });
	Apply(RiverMID, { 0.72f, 0.44f, 0.20f, 0.10f, 0.35f, 0.74f, 0.82f, 0.50f, 1.0f });
	Apply(WaterfallMID, { 0.95f, 0.62f, 0.20f, 0.18f, 0.32f, 0.90f, 0.80f, 0.35f, 0.6f });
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
	// its PMC scene proxy, so each chunk is throttled to at most once per MinInterval (by quality), the least
	// recently built eligible chunk is picked first (no chunk starves under continuous dirtying) and the update
	// stops after ~4.5 ms so a heavy rebuild never stalls the frame twice.
	const double NowSeconds = FPlatformTime::Seconds();
	double MinInterval = Quality <= 0 ? 0.60 : Quality == 1 ? 0.35 : Quality == 2 ? 0.25 : 0.15;
	{
		// Stage 5.7 OPT-WORLD: Exo.Water.UpdateHz (AUTO by quality preset; 0 = legacy intervals above).
		const float UpdateHzRaw = CVarWaterUpdateHz.GetValueOnGameThread();
		if (UpdateHzRaw > 0.0f)
		{
			MinInterval = 1.0 / static_cast<double>(FMath::Clamp(UpdateHzRaw, 0.25f, 60.0f));
		}
		else if (UpdateHzRaw < 0.0f)
		{
			static const float AutoHz[4] = { 1.6f, 2.8f, 4.0f, 6.5f };
			const float Hz = ExoVegPerf::ResolveAuto(-1.0f, AutoHz);
			MinInterval = 1.0 / static_cast<double>(FMath::Max(0.25f, Hz));
		}
	}
	const int32 Budget = bForce ? FMath::Max(FMath::Max(1, MaxChunksPerUpdate), 4) : FMath::Max(1, MaxChunksPerUpdate);
	int32 Rebuilt = 0;
	bool bChanged = false;
	for (auto It = PendingChunks.CreateIterator(); It; ++It)
	{
		if (!InRadius(*It, NewFocus, RenderRadiusChunks))
		{
			It.RemoveCurrent();
		}
	}
	while (Rebuilt < Budget)
	{
		if (Rebuilt > 0 && (FPlatformTime::Seconds() - StartSeconds) * 1000.0 > 4.5)
		{
			break;
		}
		FIntPoint Best(0, 0);
		double BestLast = TNumericLimits<double>::Max();
		bool bFound = false;
		for (const FIntPoint& C : PendingChunks)
		{
			const FExoWaterChunkRender* Existing = Chunks.Find(C);
			const bool bWasBuilt = Existing && Existing->bBuilt;
			if (bWasBuilt && !bForce && (NowSeconds - Existing->LastRebuildSeconds) < MinInterval)
			{
				continue; // keep queued for a later tick
			}
			const double Last = bWasBuilt ? Existing->LastRebuildSeconds : -1.0;
			if (!bFound || Last < BestLast)
			{
				Best = C;
				BestLast = Last;
				bFound = true;
			}
		}
		if (!bFound)
		{
			break;
		}
		RebuildChunk(Best, Water);
		PendingChunks.Remove(Best);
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
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterRender: chunks=%d pending=%d verts=%d tris=%d waterfalls=%d rebuilds=%d skips=%d uploads=%d lastMs=%.2f peakMs=%.2f rebuildMs=%.2f quality=%d radius=%d."),
				Stats.ActiveChunks, Stats.PendingChunks, Stats.Vertices, Stats.Triangles, Stats.WaterfallMarkers,
				Stats.Rebuilds, Stats.RebuildSkips, Stats.Uploads, Stats.LastUpdateMs, Stats.PeakUpdateMs, Stats.LastRebuildMs, Quality, RenderRadiusChunks);
		}
	}
}

void AExoWaterWorldActor::RebuildChunk(const FIntPoint& ChunkCoord, UExoWaterSubsystem& Water)
{
	const double StartSeconds = FPlatformTime::Seconds();
	const double X0 = static_cast<double>(ChunkCoord.X) * ChunkSizeCm;
	const double Y0 = static_cast<double>(ChunkCoord.Y) * ChunkSizeCm;

	// --- 1. Collect live cells in the chunk + 4 m margin (40 x 40 columns, full vertical range).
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

	// --- 1b. Stage 5.7 OPT-WORLD: input hash skip. Everything below (lip foam, smoothing passes, 67x67 sub-grid
	// sampling, shore SDF clipping, triangulation) depends ONLY on these quantized columns + the section mask.
	// Flowing water dirties its chunk every sim step; when the quantized inputs did not change the whole mesh
	// generation is skipped (not just the GPU upload). Order independent (sum of mixed per-cell hashes).
	FExoWaterChunkRender& Render = Chunks.FindOrAdd(ChunkCoord);
	uint64 InputHash = 1469598103934665603ull ^ static_cast<uint64>(FMath::Clamp(CVarWaterSections.GetValueOnGameThread(), 0, 7));
	{
		uint64 Sum = 0;
		int32 Count = 0;
		auto Mix = [&Sum](uint64 V)
		{
			V *= 0x9E3779B97F4A7C15ull;
			V ^= V >> 29;
			Sum += V ^ (V >> 32);
		};
		for (const FExoWaterCellView& Cell : Cells)
		{
			if (Cell.Fill <= 0.02f || !FMath::IsFinite(Cell.SurfaceZcm))
			{
				continue;
			}
			// Same 40x40 window as the Cols fill loop above (cells outside it are ignored there).
			const int32 GX = Cell.Cell.X - BaseCellX;
			const int32 GY = Cell.Cell.Y - BaseCellY;
			if (GX < 0 || GX >= GridCols || GY < 0 || GY >= GridCols)
			{
				continue;
			}
			// Quantized so sub-millimetre / sub-cm-per-second simulation jitter does not trigger a rebuild.
			const uint64 QZ = static_cast<uint64>(static_cast<int64>(FMath::RoundToInt(Cell.SurfaceZcm * 2.0f)) + (1ll << 40));
			const uint64 QD = static_cast<uint64>(static_cast<int64>(FMath::RoundToInt(FMath::Clamp(Cell.DepthCm, 0.0f, 5000.0f))) + (1ll << 24));
			const uint64 QVX = static_cast<uint64>(static_cast<int64>(FMath::RoundToInt(FMath::Clamp(Cell.Velocity.X, -2000.0f, 2000.0f) * 0.5f)) + (1ll << 24));
			const uint64 QVY = static_cast<uint64>(static_cast<int64>(FMath::RoundToInt(FMath::Clamp(Cell.Velocity.Y, -2000.0f, 2000.0f) * 0.5f)) + (1ll << 24));
			const uint64 Flags = static_cast<uint64>(Cell.BodyType) | (Cell.bWaterfall ? 0x100ull : 0ull);
			Mix((static_cast<uint64>(GX) << 48) ^ (static_cast<uint64>(GY) << 40) ^ QZ);
			Mix(QD ^ (QVX << 24) ^ (QVY << 44) ^ (Flags << 32));
			++Count;
		}
		InputHash ^= static_cast<uint64>(Count) + (Sum * 0xBF58476D1CE4E5B9ull);
		InputHash *= 1099511628211ull;
	}
	if (Render.bHasInputHash && Render.InputHash == InputHash)
	{
		// Quantized input unchanged: skip lip-foam / smoothing / sub-grid meshing entirely.
		Render.LastRebuildSeconds = StartSeconds;
		++Stats.Rebuilds;
		++Stats.RebuildSkips;
		Stats.LastRebuildMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}
	Render.InputHash = InputHash;
	Render.bHasInputHash = true;

	// --- 2. Lip foam hint: only columns with an outgoing waterfall drop face (plus their neighbours) get foam.
	for (int32 GY = 1; GY <= GridCols - 2; ++GY)
	{
		for (int32 GX = 1; GX <= GridCols - 2; ++GX)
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

	// --- 3. Height smoothing over the 1 m columns: two deterministic 3x3 passes (centre 4, edges 2, corners 1)
	// normalised over wet neighbours, skipping neighbours that differ by more than SmoothMaxStepCm so waterfall lips
	// and sharp rapids stay crisp. Pass 1 covers local columns -3..34 (grid 1..GridCols-2), pass 2 covers -2..33
	// (grid 2..GridCols-3) = SmoothZ. Deterministic from the column data only -> identical at shared chunk borders.
	TArray<float> Pass1;
	Pass1.SetNumZeroed(GridCols * GridCols);
	for (int32 GY = 1; GY <= GridCols - 2; ++GY)
	{
		for (int32 GX = 1; GX <= GridCols - 2; ++GX)
		{
			const FColInfo& C = Cols[GY * GridCols + GX];
			if (!C.bWet)
			{
				continue;
			}
			float Sum = 0.0f;
			float Weight = 0.0f;
			for (int32 DY = -1; DY <= 1; ++DY)
			{
				for (int32 DX = -1; DX <= 1; ++DX)
				{
					const FColInfo& N = Cols[(GY + DY) * GridCols + GX + DX];
					if (!N.bWet || FMath::Abs(N.SurfaceZ - C.SurfaceZ) > SmoothMaxStepCm)
					{
						continue;
					}
					const float W = static_cast<float>((DX == 0 ? 2 : 1) * (DY == 0 ? 2 : 1));
					Sum += N.SurfaceZ * W;
					Weight += W;
				}
			}
			Pass1[GY * GridCols + GX] = Sum / FMath::Max(Weight, 1.0f);
		}
	}
	TArray<float> SmoothZ;
	SmoothZ.SetNumZeroed(GridCols * GridCols);
	for (int32 GY = 2; GY <= GridCols - 3; ++GY)
	{
		for (int32 GX = 2; GX <= GridCols - 3; ++GX)
		{
			const FColInfo& C = Cols[GY * GridCols + GX];
			if (!C.bWet)
			{
				continue;
			}
			float Sum = 0.0f;
			float Weight = 0.0f;
			for (int32 DY = -1; DY <= 1; ++DY)
			{
				for (int32 DX = -1; DX <= 1; ++DX)
				{
					const int32 NGX = GX + DX;
					const int32 NGY = GY + DY;
					const FColInfo& N = Cols[NGY * GridCols + NGX];
					if (!N.bWet || FMath::Abs(N.SurfaceZ - C.SurfaceZ) > SmoothMaxStepCm)
					{
						continue;
					}
					const float W = static_cast<float>((DX == 0 ? 2 : 1) * (DY == 0 ? 2 : 1));
					Sum += Pass1[NGY * GridCols + NGX] * W;
					Weight += W;
				}
			}
			SmoothZ[GY * GridCols + GX] = Sum / FMath::Max(Weight, 1.0f);
		}
	}

	// 3b. Smooth the flow attributes (speed, direction, depth, body) with one 3x3 pass over wet neighbours so
	// flow streaks / normal panning do not jump between neighbouring 1 m columns (no triangle-shaped seams).
	TArray<float> SmSpeed, SmDepth, SmFlowX, SmFlowY, SmBody;
	SmSpeed.SetNumZeroed(GridCols * GridCols);
	SmDepth.SetNumZeroed(GridCols * GridCols);
	SmFlowX.SetNumZeroed(GridCols * GridCols);
	SmFlowY.SetNumZeroed(GridCols * GridCols);
	SmBody.SetNumZeroed(GridCols * GridCols);
	for (int32 GY = 1; GY <= GridCols - 2; ++GY)
	{
		for (int32 GX = 1; GX <= GridCols - 2; ++GX)
		{
			const FColInfo& C = Cols[GY * GridCols + GX];
			if (!C.bWet)
			{
				continue;
			}
			float SumSpeed = 0.0f, SumDepth = 0.0f, SumFX = 0.0f, SumFY = 0.0f, SumBody = 0.0f, Weight = 0.0f;
			for (int32 DY = -1; DY <= 1; ++DY)
			{
				for (int32 DX = -1; DX <= 1; ++DX)
				{
					const FColInfo& N = Cols[(GY + DY) * GridCols + GX + DX];
					if (!N.bWet)
					{
						continue;
					}
					const float W = static_cast<float>((DX == 0 ? 2 : 1) * (DY == 0 ? 2 : 1));
					SumSpeed += N.Speed * W;
					SumDepth += N.DepthCm * W;
					SumFX += N.Flow.X * W;
					SumFY += N.Flow.Y * W;
					SumBody += (N.bFlowingBody ? 1.0f : 0.0f) * W;
					Weight += W;
				}
			}
			const float Inv = 1.0f / FMath::Max(Weight, 1.0f);
			const int32 Idx = GY * GridCols + GX;
			SmSpeed[Idx] = SumSpeed * Inv;
			SmDepth[Idx] = SumDepth * Inv;
			SmFlowX[Idx] = SumFX * Inv;
			SmFlowY[Idx] = SumFY * Inv;
			SmBody[Idx] = SumBody * Inv;
		}
	}

	// Flat-water section per CHUNK: River when the majority of the chunk's wet columns are flowing bodies
	// (Stream / River / Waterfall), Lake otherwise. One material per chunk removes per-cell material seams
	// (rectangular patches) where the hydrology body type changes along a reach.
	int32 WetOwned = 0;
	int32 FlowingOwned = 0;
	for (int32 GY = Margin; GY < Margin + ChunkCells; ++GY)
	{
		for (int32 GX = Margin; GX < Margin + ChunkCells; ++GX)
		{
			const FColInfo& C = Cols[GY * GridCols + GX];
			if (!C.bWet)
			{
				continue;
			}
			++WetOwned;
			if (C.bFlowingBody || C.bWaterfall)
			{
				++FlowingOwned;
			}
		}
	}
	const bool bChunkRiver = (FlowingOwned * 2 > WetOwned);
	const int32 FlatSection = bChunkRiver ? SectionRiver : SectionLake;

	// --- 4. Continuous water-surface / shoreline sampling on the global 0.5 m sub-grid ---------------------------
	auto FloorDiv2 = [](int32 V) -> int32 { return V >= 0 ? (V >> 1) : -((1 - V) >> 1); };
	auto CellAt = [&](int32 CX, int32 CY) -> const FColInfo*
	{
		const int32 GX = CX - BaseCellX;
		const int32 GY = CY - BaseCellY;
		if (GX < 0 || GX >= GridCols || GY < 0 || GY >= GridCols)
		{
			return nullptr;
		}
		return &Cols[GY * GridCols + GX];
	};

	/**
	 * Water-surface height at a global sub-grid point (Px, Py in 50 cm units). Depends only on global inputs, so
	 * neighbouring chunks evaluate shared border points bit-identically. Catmull-Rom over a fully wet 4x4 stencil
	 * (C1-continuous, no per-metre gradient kinks); otherwise normalised bilinear among the wet columns only (the
	 * sheet never sags toward dry zeros). OutW = wet bilinear weight sum (0..1); false when there is no wet support.
	 */
	auto EvalWaterHeight = [&](int32 Px, int32 Py, float& OutZ, float& OutW) -> bool
	{
		const int32 I0 = FloorDiv2(Px - 1);
		const int32 J0 = FloorDiv2(Py - 1);
		const float TX = 0.5f * static_cast<float>(Px - (2 * I0 + 1));
		const float TY = 0.5f * static_cast<float>(Py - (2 * J0 + 1));
		const int32 IX[4] = { I0 - 1, I0, I0 + 1, I0 + 2 };
		const int32 JY[4] = { J0 - 1, J0, J0 + 1, J0 + 2 };
		const FColInfo* Stencil[4][4];
		float SZ[4][4];
		bool bCubic = true;
		for (int32 B = 0; B < 4; ++B)
		{
			for (int32 A = 0; A < 4; ++A)
			{
				const FColInfo* C = CellAt(IX[A], JY[B]);
				Stencil[B][A] = C;
				const int32 GX = IX[A] - BaseCellX;
				const int32 GY = JY[B] - BaseCellY;
				if (!C || !C->bWet || GX < 2 || GX > GridCols - 3 || GY < 2 || GY > GridCols - 3)
				{
					bCubic = false;
					SZ[B][A] = 0.0f;
				}
				else
				{
					SZ[B][A] = SmoothZ[GY * GridCols + GX];
				}
			}
		}
		const float MX[2] = { 1.0f - TX, TX };
		const float MY[2] = { 1.0f - TY, TY };
		float WSum = 0.0f;
		float ZSum = 0.0f;
		float MinZ = 1.0e9f;
		float MaxZ = -1.0e9f;
		for (int32 B = 0; B < 2; ++B)
		{
			for (int32 A = 0; A < 2; ++A)
			{
				const FColInfo* C = Stencil[B + 1][A + 1];
				if (!C || !C->bWet)
				{
					continue;
				}
				const float W = MX[A] * MY[B];
				if (W <= 0.0f)
				{
					continue;
				}
				// The 2x2 corners of any lattice sample (ks -1..SubN+1) lie inside the pass-2 smoothed range.
				const float Z = SmoothZ[(JY[B + 1] - BaseCellY) * GridCols + (IX[A + 1] - BaseCellX)];
				WSum += W;
				ZSum += W * Z;
				MinZ = FMath::Min(MinZ, Z);
				MaxZ = FMath::Max(MaxZ, Z);
			}
		}
		if (WSum <= 1.0e-6f)
		{
			OutZ = 0.0f;
			OutW = 0.0f;
			return false;
		}
		if (bCubic)
		{
			const float T2X = TX * TX, T3X = T2X * TX;
			const float T2Y = TY * TY, T3Y = T2Y * TY;
			const float CXW[4] = { -0.5f * T3X + T2X - 0.5f * TX, 1.5f * T3X - 2.5f * T2X + 1.0f, -1.5f * T3X + 2.0f * T2X + 0.5f * TX, 0.5f * T3X - 0.5f * T2X };
			const float CYW[4] = { -0.5f * T3Y + T2Y - 0.5f * TY, 1.5f * T3Y - 2.5f * T2Y + 1.0f, -1.5f * T3Y + 2.0f * T2Y + 0.5f * TY, 0.5f * T3Y - 0.5f * T2Y };
			float CubicZ = 0.0f;
			for (int32 B = 0; B < 4; ++B)
			{
				for (int32 A = 0; A < 4; ++A)
				{
					CubicZ += CXW[A] * CYW[B] * SZ[B][A];
				}
			}
			OutZ = FMath::Clamp(CubicZ, MinZ, MaxZ);
			OutW = WSum;
			return true;
		}
		OutZ = ZSum / WSum;
		OutW = WSum;
		return true;
	};

	/** Kernel-weighted water level / attributes extrapolated from wet columns near a dry sub-vertex (inverse-square distance kernel, columns within 180 cm). */
	auto EvalExtrap = [&](int32 Px, int32 Py, FExtrapResult& Out) -> void
	{
		Out = FExtrapResult();
		const int32 PCX = FloorDiv2(Px);
		const int32 PCY = FloorDiv2(Py);
		const double WX = static_cast<double>(Px) * static_cast<double>(SubCellCm);
		const double WY = static_cast<double>(Py) * static_cast<double>(SubCellCm);
		double SumW = 0.0, SumZ = 0.0, SumSpeed = 0.0, SumDepth = 0.0, SumBody = 0.0;
		FVector2D SumFlow(0.0f, 0.0f);
		float MinDist = 1.0e9f;
		bool bLip = false;
		for (int32 DY = -2; DY <= 2; ++DY)
		{
			for (int32 DX = -2; DX <= 2; ++DX)
			{
				const int32 GX = PCX + DX - BaseCellX;
				const int32 GY = PCY + DY - BaseCellY;
				if (GX < 0 || GX >= GridCols || GY < 0 || GY >= GridCols)
				{
					continue;
				}
				const FColInfo& C = Cols[GY * GridCols + GX];
				if (!C.bWet)
				{
					continue;
				}
				const double MinX = static_cast<double>(PCX + DX) * 100.0;
				const double MinY = static_cast<double>(PCY + DY) * 100.0;
				const double RX = FMath::Max3(MinX - WX, 0.0, WX - (MinX + 100.0));
				const double RY = FMath::Max3(MinY - WY, 0.0, WY - (MinY + 100.0));
				const double D = FMath::Sqrt(RX * RX + RY * RY);
				if (D < static_cast<double>(MinDist))
				{
					MinDist = static_cast<float>(D);
				}
				if (D > 180.0 || GX < 2 || GX > GridCols - 3 || GY < 2 || GY > GridCols - 3)
				{
					continue;
				}
				const double Wgt = 1.0 / (D * D + 45.0 * 45.0);
				const int32 Idx = GY * GridCols + GX;
				SumW += Wgt;
				SumZ += Wgt * static_cast<double>(SmoothZ[Idx]);
				SumSpeed += Wgt * static_cast<double>(SmSpeed[Idx]);
				SumDepth += Wgt * static_cast<double>(SmDepth[Idx]);
				SumBody += Wgt * static_cast<double>(SmBody[Idx]);
				SumFlow += static_cast<float>(Wgt) * FVector2D(SmFlowX[Idx], SmFlowY[Idx]);
				bLip |= C.bLipFoam;
			}
		}
		if (SumW <= 0.0)
		{
			return;
		}
		Out.bAny = true;
		Out.Z = static_cast<float>(SumZ / SumW);
		Out.Speed = static_cast<float>(SumSpeed / SumW);
		Out.DepthM = static_cast<float>(SumDepth / SumW) * 0.01f;
		Out.Body01 = static_cast<float>(SumBody / SumW);
		Out.MinDistCm = MinDist;
		Out.Lip = bLip ? 1.0f : 0.0f;
		const FVector2D AvgFlow = SumFlow * static_cast<float>(1.0 / SumW);
		Out.Flow = AvgFlow.SizeSquared() > 9.0f ? AvgFlow.GetSafeNormal() : WindDriftDir;
	};

	/** Lean variant of EvalExtrap returning only the extrapolated water level (used for shoreline normals). */
	auto EvalExtrapLevel = [&](int32 Px, int32 Py, float& OutLevel) -> bool
	{
		const int32 PCX = FloorDiv2(Px);
		const int32 PCY = FloorDiv2(Py);
		const double WX = static_cast<double>(Px) * static_cast<double>(SubCellCm);
		const double WY = static_cast<double>(Py) * static_cast<double>(SubCellCm);
		double SumW = 0.0, SumZ = 0.0;
		for (int32 DY = -2; DY <= 2; ++DY)
		{
			for (int32 DX = -2; DX <= 2; ++DX)
			{
				const int32 GX = PCX + DX - BaseCellX;
				const int32 GY = PCY + DY - BaseCellY;
				if (GX < 2 || GX > GridCols - 3 || GY < 2 || GY > GridCols - 3)
				{
					continue;
				}
				const FColInfo& C = Cols[GY * GridCols + GX];
				if (!C.bWet)
				{
					continue;
				}
				const double MinX = static_cast<double>(PCX + DX) * 100.0;
				const double MinY = static_cast<double>(PCY + DY) * 100.0;
				const double RX = FMath::Max3(MinX - WX, 0.0, WX - (MinX + 100.0));
				const double RY = FMath::Max3(MinY - WY, 0.0, WY - (MinY + 100.0));
				const double D = FMath::Sqrt(RX * RX + RY * RY);
				if (D > 180.0)
				{
					continue;
				}
				const double Wgt = 1.0 / (D * D + 45.0 * 45.0);
				SumW += Wgt;
				SumZ += Wgt * static_cast<double>(SmoothZ[GY * GridCols + GX]);
			}
		}
		if (SumW <= 0.0)
		{
			return false;
		}
		OutLevel = static_cast<float>(SumZ / SumW);
		return true;
	};

	// Terrain surface query around the local water level using the loaded chunk SDF (air > 0, solid < 0). Returns
	// the zero crossing in world Z (cm). Falls back to the analytic terrain height when no chunk is loaded.
	UExoChunkSubsystem* ChunkSub = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	auto QueryTerrainZ = [ChunkSub](double WX, double WY, float RefZ, float& OutT) -> bool
	{
		if (ChunkSub && ChunkSub->IsWorldInitialized())
		{
			float S0 = 0.0f;
			if (ChunkSub->SampleLoadedSdfCm(FVector(WX, WY, static_cast<double>(RefZ)), S0))
			{
				constexpr float StepCm = 12.0f;
				if (S0 >= 0.0f)
				{
					// Air at the water level: terrain lies below (beach / lake bed). Probe downward.
					float ZPrev = RefZ;
					float SPrev = S0;
					for (int32 K = 1; K <= 12; ++K)
					{
						const float Z = RefZ - StepCm * static_cast<float>(K);
						float S = 0.0f;
						if (!ChunkSub->SampleLoadedSdfCm(FVector(WX, WY, static_cast<double>(Z)), S))
						{
							break;
						}
						if (S < 0.0f)
						{
							const float F = FMath::Clamp(SPrev / FMath::Max(SPrev - S, 1.0e-4f), 0.0f, 1.0f);
							OutT = ZPrev + (Z - ZPrev) * F;
							return true;
						}
						ZPrev = Z;
						SPrev = S;
					}
					OutT = RefZ - StepCm * 12.0f - 50.0f; // no solid within 144 cm: deep water / inactive-region edge
					return true;
				}
				// Solid at the water level: bank / cliff above. Probe upward.
				float ZPrev = RefZ;
				float SPrev = S0;
				for (int32 K = 1; K <= 24; ++K)
				{
					const float Z = RefZ + StepCm * static_cast<float>(K);
					float S = 0.0f;
					if (!ChunkSub->SampleLoadedSdfCm(FVector(WX, WY, static_cast<double>(Z)), S))
					{
						break;
					}
					if (S >= 0.0f)
					{
						const float F = FMath::Clamp(SPrev / FMath::Max(SPrev - S, 1.0e-4f), 0.0f, 1.0f);
						OutT = ZPrev + (Z - ZPrev) * F;
						return true;
					}
					ZPrev = Z;
					SPrev = S;
				}
				OutT = RefZ + StepCm * 24.0f + 50.0f; // cliff higher than the probe (capped when placed)
				return true;
			}
			OutT = ChunkSub->GetTerrainHeightCm(static_cast<float>(WX), static_cast<float>(WY));
			return true;
		}
		OutT = RefZ;
		return false;
	};

	// --- 5. Sub-grid samples ------------------------------------------------------------------------------------
	TArray<FSubSample> Samples;
	Samples.SetNumZeroed(SampleCount * SampleCount);
	const int32 ChunkSubOriginX = ChunkCoord.X * (ChunkCells * SubX);
	const int32 ChunkSubOriginY = ChunkCoord.Y * (ChunkCells * SubX);

	// 5a. Water-supported samples (bilinear / Catmull-Rom surface + attributes from the wet columns).
	for (int32 SJ = 0; SJ < SampleCount; ++SJ)
	{
		for (int32 SI = 0; SI < SampleCount; ++SI)
		{
			const int32 Px = ChunkSubOriginX + (SI - 1);
			const int32 Py = ChunkSubOriginY + (SJ - 1);
			float Z = 0.0f, W = 0.0f;
			if (!EvalWaterHeight(Px, Py, Z, W))
			{
				continue;
			}
			const int32 I0 = FloorDiv2(Px - 1);
			const int32 J0 = FloorDiv2(Py - 1);
			const float TX = 0.5f * static_cast<float>(Px - (2 * I0 + 1));
			const float TY = 0.5f * static_cast<float>(Py - (2 * J0 + 1));
			const float MX[2] = { 1.0f - TX, TX };
			const float MY[2] = { 1.0f - TY, TY };
			float SumW = 0.0f, SumSpeed = 0.0f, SumDepth = 0.0f, SumBody = 0.0f;
			FVector2D SumFlow(0.0f, 0.0f);
			bool bLip = false;
			for (int32 B = 0; B < 2; ++B)
			{
				for (int32 A = 0; A < 2; ++A)
				{
					const FColInfo* C = CellAt(I0 + A, J0 + B);
					if (!C || !C->bWet)
					{
						continue;
					}
					const float CW = MX[A] * MY[B];
					if (CW <= 0.0f)
					{
						continue;
					}
					const int32 AttrIdx = (J0 + B - BaseCellY) * GridCols + (I0 + A - BaseCellX);
					SumW += CW;
					SumSpeed += CW * SmSpeed[AttrIdx];
					SumDepth += CW * SmDepth[AttrIdx];
					SumBody += CW * SmBody[AttrIdx];
					SumFlow += CW * FVector2D(SmFlowX[AttrIdx], SmFlowY[AttrIdx]);
					bLip |= C->bLipFoam;
				}
			}
			const float Inv = 1.0f / FMath::Max(SumW, 1.0e-6f);
			FSubSample& S = Samples[SJ * SampleCount + SI];
			S.bWet = true;
			S.bWater = true;
			S.Z = Z;
			S.W = W;
			S.Speed = SumSpeed * Inv;
			S.DepthM = FMath::Max(SumDepth * Inv * 0.01f, 0.0f);
			S.Body01 = SumBody * Inv;
			const FVector2D AvgFlow = SumFlow * Inv;
			S.Flow = AvgFlow.SizeSquared() > 9.0f ? AvgFlow.GetSafeNormal() : WindDriftDir;
			const float Boundary = Clamp01((1.0f - W) * 2.0f);
			const float ShallowDepth = Clamp01(1.0f - S.DepthM / 0.45f);
			S.Shallow = FMath::Max3(Boundary, bLip ? 1.0f : 0.0f, ShallowDepth);
		}
	}

	// 5b. Dry lattice samples near water: extend the sheet over bank terrain below the water level (up to 1 m from a
	// wet column) or place a bank vertex slightly below the terrain surface so the sheet intersects the bank.
	for (int32 SJ = 1; SJ <= SubN + 1; ++SJ)
	{
		for (int32 SI = 1; SI <= SubN + 1; ++SI)
		{
			FSubSample& S = Samples[SJ * SampleCount + SI];
			if (S.bWet)
			{
				continue;
			}
			const int32 Px = ChunkSubOriginX + (SI - 1);
			const int32 Py = ChunkSubOriginY + (SJ - 1);
			FExtrapResult E;
			EvalExtrap(Px, Py, E);
			if (!E.bAny)
			{
				continue;
			}
			const double WX = static_cast<double>(Px) * static_cast<double>(SubCellCm);
			const double WY = static_cast<double>(Py) * static_cast<double>(SubCellCm);
			float T = E.Z;
			if (!QueryTerrainZ(WX, WY, E.Z, T))
			{
				continue;
			}
			S.Speed = E.Speed * 0.5f;
			S.DepthM = 0.0f;
			S.Body01 = E.Body01;
			S.Flow = E.Flow;
			S.Shallow = 1.0f;
			const bool bCovered = (T < E.Z - 0.5f);
			if (bCovered && E.MinDistCm <= ExtendDistCm + 0.01f)
			{
				// Water continues over the dry bank at the local water level until the real waterline.
				S.bWater = true;
				S.bExt = true;
				S.Z = E.Z;
				S.DepthM = FMath::Max(0.0f, (E.Z - T) * 0.01f);
				S.Shallow = FMath::Max(Clamp01(1.0f - S.DepthM / 0.45f), 0.85f);
			}
			else
			{
				S.bBank = true;
				if (bCovered)
				{
					// Terrain below water but beyond the 1 m skirt (active-region edge / barrier drop): gentle lip.
					S.Z = E.Z - 2.0f;
				}
				else
				{
					// Bank vertex slightly BELOW the sampled bank surface: the sheet dives into the bank and the
					// terrain hides the outer edge along the real waterline. Steep banks are capped (buried inside).
					S.Z = FMath::Min(T, E.Z + MaxBankRiseCm) - BankSinkCm;
				}
			}
		}
	}

	// 5c. Vertex normals: central differences of the sampled height grid (+-50 cm); one-sided at wet boundaries.
	// Dry bank/extended samples use finite differences of the extrapolated water-level field. Sanitised, up-clamped.
	for (int32 SJ = 0; SJ < SampleCount; ++SJ)
	{
		for (int32 SI = 0; SI < SampleCount; ++SI)
		{
			FSubSample& S = Samples[SJ * SampleCount + SI];
			if (!S.bWet && !S.bWater && !S.bBank)
			{
				S.Normal = FVector(0.0, 0.0, 1.0);
				continue;
			}
			float Hx = 0.0f;
			float Hy = 0.0f;
			if (S.bWet)
			{
				auto WetNeighborZ = [&](int32 NSI, int32 NSJ, float& OutZ) -> bool
				{
					if (NSI < 0 || NSI >= SampleCount || NSJ < 0 || NSJ >= SampleCount)
					{
						return false;
					}
					const FSubSample& N = Samples[NSJ * SampleCount + NSI];
					if (!N.bWet)
					{
						return false;
					}
					OutZ = N.Z;
					return true;
				};
				float ZL = 0.0f, ZR = 0.0f, ZD = 0.0f, ZU = 0.0f;
				const bool bL = WetNeighborZ(SI - 1, SJ, ZL);
				const bool bR = WetNeighborZ(SI + 1, SJ, ZR);
				const bool bD = WetNeighborZ(SI, SJ - 1, ZD);
				const bool bU = WetNeighborZ(SI, SJ + 1, ZU);
				const float Z0X = bL ? ZL : S.Z;
				const float Z1X = bR ? ZR : S.Z;
				const float Z0Y = bD ? ZD : S.Z;
				const float Z1Y = bU ? ZU : S.Z;
				const float Dx = (bL ? static_cast<float>(SubCellCm) : 0.0f) + (bR ? static_cast<float>(SubCellCm) : 0.0f);
				const float Dy = (bD ? static_cast<float>(SubCellCm) : 0.0f) + (bU ? static_cast<float>(SubCellCm) : 0.0f);
				Hx = Dx > 0.5f ? (Z1X - Z0X) / Dx : 0.0f;
				Hy = Dy > 0.5f ? (Z1Y - Z0Y) / Dy : 0.0f;
			}
			else
			{
				const int32 Px = ChunkSubOriginX + (SI - 1);
				const int32 Py = ChunkSubOriginY + (SJ - 1);
				float Base = 0.0f;
				const float LRef = EvalExtrapLevel(Px, Py, Base) ? Base : S.Z;
				float ZL = LRef, ZR = LRef, ZD = LRef, ZU = LRef, Tmp = 0.0f;
				if (EvalExtrapLevel(Px - 1, Py, Tmp)) { ZL = Tmp; }
				if (EvalExtrapLevel(Px + 1, Py, Tmp)) { ZR = Tmp; }
				if (EvalExtrapLevel(Px, Py - 1, Tmp)) { ZD = Tmp; }
				if (EvalExtrapLevel(Px, Py + 1, Tmp)) { ZU = Tmp; }
				const float InvStep = 1.0f / (2.0f * static_cast<float>(SubCellCm));
				Hx = (ZR - ZL) * InvStep;
				Hy = (ZU - ZD) * InvStep;
			}
			const float SlopeLen = FMath::Sqrt(Hx * Hx + Hy * Hy);
			if (SlopeLen > 1.2f)
			{
				const float Scale = 1.2f / SlopeLen;
				Hx *= Scale;
				Hy *= Scale;
			}
			FVector N(-Hx, -Hy, 1.0);
			if (!FMath::IsFinite(N.X) || !FMath::IsFinite(N.Y) || !FMath::IsFinite(N.Z) || !N.Normalize(1.0e-4))
			{
				N = FVector(0.0, 0.0, 1.0);
			}
			S.Normal = N;
		}
	}

	// --- 6. Build mesh sections (indexed 0.5 m grid per section).
	TArray<FVector> LV[3];
	TArray<int32> LT[3];
	TArray<FVector> LN[3];
	TArray<FVector2D> LUV0[3];
	TArray<FVector2D> LUV1[3];
	TArray<FVector2D> LUV2[3];
	TArray<FLinearColor> LC[3];
	TArray<FProcMeshTangent> LTG[3];
	TArray<int32> VIdx[3];
	for (int32 Sec = 0; Sec < 3; ++Sec)
	{
		VIdx[Sec].Init(-1, SampleCount * SampleCount);
	}
	TArray<FExoWaterfallMarker> Markers;

	auto AddFlatVertex = [&](int32 Section, int32 SI, int32 SJ) -> int32
	{
		int32& Existing = VIdx[Section][SJ * SampleCount + SI];
		if (Existing >= 0)
		{
			return Existing;
		}
		const FSubSample& S = Samples[SJ * SampleCount + SI];
		const int32 Index = LV[Section].Num();
		Existing = Index;
		const double WX = X0 + static_cast<double>(SI - 1) * static_cast<double>(SubCellCm);
		const double WY = Y0 + static_cast<double>(SJ - 1) * static_cast<double>(SubCellCm);
		const float Z = FMath::IsFinite(S.Z) ? S.Z : 0.0f;
		FVector N = S.Normal;
		if (!FMath::IsFinite(N.X) || !FMath::IsFinite(N.Y) || !FMath::IsFinite(N.Z) || N.SizeSquared() < 1.0e-6)
		{
			N = FVector(0.0, 0.0, 1.0);
		}
		N = N.GetSafeNormal();
		if (N.Z < 0.25)
		{
			N.Z = 0.25;
			N = N.GetSafeNormal();
		}
		const FVector2D Flow = (FMath::IsFinite(S.Flow.X) && FMath::IsFinite(S.Flow.Y)) ? S.Flow : WindDriftDir;
		LV[Section].Add(FVector(WX, WY, static_cast<double>(Z)));
		LN[Section].Add(N);
		LUV0[Section].Add(FVector2D(WX * 0.01, WY * 0.01));
		LUV1[Section].Add(Flow);
		LUV2[Section].Add(FVector2D(Clamp01(S.Speed / 200.0f), FMath::Max(S.DepthM, 0.0f)));
		LC[Section].Add(FLinearColor(Clamp01(S.Shallow), 0.0f, Clamp01(S.Body01), 1.0f));
		LTG[Section].Add(FProcMeshTangent(1.0f, 0.0f, 0.0f));
		return Index;
	};

	// 6a. Flat water surface: 64x64 sub-quads per chunk; a quad is emitted when at least one corner is water
	// (wet support or extended water). Dry corners are shoreline/bank vertices placed on the bank terrain.
	for (int32 J = 0; J < SubN; ++J)
	{
		for (int32 I = 0; I < SubN; ++I)
		{
			const FSubSample& S00 = Samples[(J + 1) * SampleCount + (I + 1)];
			const FSubSample& S01 = Samples[(J + 2) * SampleCount + (I + 1)];
			const FSubSample& S10 = Samples[(J + 1) * SampleCount + (I + 2)];
			const FSubSample& S11 = Samples[(J + 2) * SampleCount + (I + 2)];
			const int32 WaterCount = (S00.bWater ? 1 : 0) + (S01.bWater ? 1 : 0) + (S10.bWater ? 1 : 0) + (S11.bWater ? 1 : 0);
			if (WaterCount == 0)
			{
				continue;
			}
			const int32 Section = FlatSection;
			// Winding: front face up (+Z): (v00, v01, v10) and (v10, v01, v11).
			const int32 A = AddFlatVertex(Section, I + 1, J + 1);
			const int32 B = AddFlatVertex(Section, I + 1, J + 2);
			const int32 C = AddFlatVertex(Section, I + 2, J + 1);
			const int32 D = AddFlatVertex(Section, I + 2, J + 2);
			LT[Section].Add(A); LT[Section].Add(B); LT[Section].Add(C);
			LT[Section].Add(C); LT[Section].Add(B); LT[Section].Add(D);
		}
	}

	// 6b. Waterfall / drop faces (owned by the chunk containing the high column).
	auto EmitDropFace = [&](const FColInfo& A, const FColInfo& B, int32 DirX, int32 DirY, double EdgeMidX, double EdgeMidY)
	{
		const FVector2D Nf(static_cast<float>(DirX), static_cast<float>(DirY));
		// S = (Nf.y, -Nf.x): edge direction so that cross(S, -Z) = Nf (front face points at the lower column).
		const FVector2D S(Nf.Y, -Nf.X);
		const FVector2D P0 = FVector2D(EdgeMidX, EdgeMidY) - S * 50.0f;
		const FVector2D P1 = FVector2D(EdgeMidX, EdgeMidY) + S * 50.0f;
		const float ZTop = A.SurfaceZ + 8.0f; // small overlap up into the lip sheet so no slit shows at the top edge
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

		auto AddDropVertex = [&](const FVector2D& P, float Z, float V) -> int32
		{
			const int32 Index = LV[SectionWaterfall].Num();
			LV[SectionWaterfall].Add(FVector(P.X, P.Y, static_cast<double>(Z)));
			LN[SectionWaterfall].Add(Normal);
			const double U = (bEdgeAlongY ? P.Y : P.X) * 0.01;
			LUV0[SectionWaterfall].Add(FVector2D(U, -static_cast<double>(Z) * 0.01));
			LUV1[SectionWaterfall].Add(FlowDir);
			LUV2[SectionWaterfall].Add(UV2);
			// A = 0 at the lip, 1 at the plunge: the material fades the lower edge into the splash zone.
			LC[SectionWaterfall].Add(FLinearColor(1.0f, 1.0f, 1.0f, V));
			LTG[SectionWaterfall].Add(FProcMeshTangent(TangentX.X, TangentX.Y, 0.0f));
			return Index;
		};
		// A0 = top P0, B0 = bottom P0, A1 = top P1, B1 = bottom P1; triangles (A0, B0, A1) and (A1, B0, B1).
		const int32 IA0 = AddDropVertex(P0, ZTop, 0.0f);
		const int32 IB0 = AddDropVertex(P0, ZBot, 1.0f);
		const int32 IA1 = AddDropVertex(P1, ZTop, 0.0f);
		const int32 IB1 = AddDropVertex(P1, ZBot, 1.0f);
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

	// --- 7. Upload to the chunk's PMC (or clear it when empty).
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
		Render.bHasGeometry = false;
		Render.GeometryHash = 0;
		++Stats.Rebuilds;
		Stats.LastRebuildMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	// FNV-1a hash of the sections that will be uploaded: an identical rebuild (settled lake / unchanged shore)
	// skips the PMC proxy update entirely.
	const int32 SectionMask = FMath::Clamp(CVarWaterSections.GetValueOnGameThread(), 0, 7);
	uint64 GeoHash = 1469598103934665603ull ^ static_cast<uint64>(SectionMask);
	auto HashArray = [&GeoHash](const void* Data, SIZE_T Bytes)
	{
		if (!Data || Bytes == 0)
		{
			return;
		}
		const uint8* P = static_cast<const uint8*>(Data);
		SIZE_T i = 0;
		if ((reinterpret_cast<uintptr_t>(P) & 7u) == 0)
		{
			for (; i + 8 <= Bytes; i += 8)
			{
				uint64 V = 0;
				FMemory::Memcpy(&V, P + i, 8);
				GeoHash ^= V;
				GeoHash *= 1099511628211ull;
			}
		}
		for (; i < Bytes; ++i)
		{
			GeoHash ^= P[i];
			GeoHash *= 1099511628211ull;
		}
	};
	for (int32 Sec = 0; Sec < 3; ++Sec)
	{
		if (LT[Sec].Num() < 3 || !(SectionMask & (1 << Sec)))
		{
			continue;
		}
		HashArray(LV[Sec].GetData(), LV[Sec].Num() * sizeof(FVector));
		HashArray(LT[Sec].GetData(), LT[Sec].Num() * sizeof(int32));
		HashArray(LUV0[Sec].GetData(), LUV0[Sec].Num() * sizeof(FVector2D));
		HashArray(LUV1[Sec].GetData(), LUV1[Sec].Num() * sizeof(FVector2D));
		HashArray(LUV2[Sec].GetData(), LUV2[Sec].Num() * sizeof(FVector2D));
		HashArray(LC[Sec].GetData(), LC[Sec].Num() * sizeof(FLinearColor));
	}
	if (Render.bHasGeometry && Render.Component && Render.GeometryHash == GeoHash)
	{
		// Bit-identical geometry: keep the existing PMC sections, no proxy recreation, no GPU upload.
		++Stats.Rebuilds;
		++Stats.RebuildSkips;
		Stats.LastRebuildMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	UProceduralMeshComponent* Comp = Render.Component ? Render.Component.Get() : GetOrCreateChunkComponent(ChunkCoord);
	if (!Comp)
	{
		return;
	}
	static const TArray<FVector2D> EmptyUV3;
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
	Render.bHasGeometry = true;
	Render.GeometryHash = GeoHash;
	++Stats.Uploads;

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
