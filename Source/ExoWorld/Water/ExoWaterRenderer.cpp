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
	/** Stage 5.9 chute strips (water slides / rapids): wet flowing edges with this level difference get a curved strip. */
	constexpr float MinChuteDropCm = 40.0f;
	constexpr float MaxChuteDropCm = 700.0f;
	/** Hard cap of chute strips per chunk (largest drops kept) so steep rapids never explode vertex counts. */
	constexpr int32 MaxChuteStripsPerChunk = 128;
	/** Chute strips are cut into this many sloped rows. */
	constexpr int32 ChuteSegments = 4;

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

	/**
	 * Stage 5.9 WPO surface-wave amplitude multiplier (x 10 cm) = Exo.Water.WaveHeight. Negative = AUTO by Exo.Water.Quality:
	 * Low 0.35 (3.5 cm), Medium 0.70 (7 cm), High 0.90 (9 cm), Ultra 1.0 (10 cm). 0 = no WPO displacement
	 * (and no WPO wave slope in the normal). Waterfall / chute geometry never gets WPO.
	 */
	// NOTE: cvar name is Exo.Water.WaveHeight (NOT Exo.Water.Waves: the simulation owns the int 0/1 wind-wave
	// energy toggle Exo.Water.Waves in ExoWaterSimulation.cpp; both files share one unity translation unit).
	TAutoConsoleVariable<float> CVarWaterVisWaveHeight(
		TEXT("Exo.Water.WaveHeight"), -1.0f,
		TEXT("Visual WPO surface-wave amplitude multiplier (WaveAmpCm = 10 * value; negative = AUTO by Exo.Water.Quality: 0.35 / 0.70 / 0.90 / 1.0; 0 = flat WPO, normal-map waves still scroll)."),
		ECVF_Default);

	/**
	 * Stage 5.9 waterfall / chute geometry detail. Negative = AUTO by Exo.Water.Quality:
	 * Low 0 (2-segment straight drops, no chute strips), Medium 1 (4+ segments, curved drift, chute strips),
	 * High 2 (6+ segments), Ultra 3 (8+ segments, strongest curvature). Geometry changes rebuild chunks.
	 */
	TAutoConsoleVariable<int32> CVarWaterVisFallDetail(
		TEXT("Exo.Water.WaterfallDetail"), -1,
		TEXT("Waterfall / chute geometry detail (negative = AUTO by Exo.Water.Quality: Low 0, Medium 1, High 2, Ultra 3; 0 = 2-segment straight drops and no chute strips)."),
		ECVF_Default);

	/** Stage 5.9 helpers: resolve the AUTO cvars against the live water quality level (0..3). */
	float ResolveWaterVisWaveMul(int32 Level)
	{
		static const float Auto[4] = { 0.35f, 0.70f, 0.90f, 1.0f };
		const float Raw = CVarWaterVisWaveHeight.GetValueOnGameThread();
		return FMath::Clamp(Raw >= 0.0f ? Raw : Auto[FMath::Clamp(Level, 0, 3)], 0.0f, 2.0f);
	}

	int32 ResolveWaterVisFallDetail(int32 Level)
	{
		static const int32 Auto[4] = { 0, 1, 2, 3 };
		const int32 Raw = CVarWaterVisFallDetail.GetValueOnGameThread();
		return FMath::Clamp(Raw >= 0 ? Raw : Auto[FMath::Clamp(Level, 0, 3)], 0, 3);
	}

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
		/** Stage 6.0 WATER-FX: column was just vacated by a moving construction / floating structure (refilling). */
		bool bDisturbed = false;
		/** Column body is Stream / River / Waterfall: selects the river material for this column's cells. */
		bool bFlowingBody = false;
		bool bLipFoam = false;
		float SurfaceZ = 0.0f;
		float DepthCm = 0.0f;
		float Speed = 0.0f;
		FVector2D Flow = FVector2D::ZeroVector;
		uint8 Body = 0;
		/** Stage 5.9: sim aeration 0..1 (rapids / plunge pools) and local lake wave energy 0..1 (WATER-SIM cell fields). */
		float SimAer = 0.0f;
		float WaveEnergy = 0.0f;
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
		/** Stage 5.9: raw surface slope magnitude (|grad Z|) of the sampled height field -> rapids aeration. */
		float Slope = 0.0f;
		/** Stage 5.9: UV3.x whitewater aeration 0..1 (speed x steepness on flat water). */
		float Aeration = 0.0f;
		/** Stage 5.9: UV3.y wave energy 0..1 on flat water = sim WaveEnergy01 (0 calm / rivers, 1 windy lake). */
		float WaveEnergy = 0.0f;
		/** Interpolated sim aeration / lake wave energy (inputs to Aeration / WaveEnergy above). */
		float SimAer = 0.0f;
		float SimWave = 0.0f;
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
		float Aer = 0.0f;
		float Wave = 0.0f;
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
		if (!A.bWet || !A.bWaterfall || A.bDisturbed)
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
		// Spilling into air: extend the fall sheet further (Stage 5.9: 280..700 cm, subdivided into segments).
		return A.SurfaceZ - FMath::Clamp(FMath::Max(A.DepthCm + 60.0f, 280.0f), 280.0f, 700.0f);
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
			TEXT("ExoWaterRenderStats: quality=%d radius=%d chunks=%d pending=%d verts=%d tris=%d waterfalls=%d chutes=%d splash=%d rebuilds=%d skips=%d uploads=%d lastUpdate=%.2f ms peak=%.2f ms lastRebuild=%.2f ms"),
			S.Quality, Renderer->RenderRadiusChunks, S.ActiveChunks, S.PendingChunks, S.Vertices, S.Triangles,
			S.WaterfallMarkers, S.ChuteStrips, S.SplashMarkers, S.Rebuilds, S.RebuildSkips, S.Uploads,
			S.LastUpdateMs, S.PeakUpdateMs, S.LastRebuildMs);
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
	LastWfDetailCvarValue = ResolveWaterVisFallDetail(Quality);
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
	// Stage 5.9: refraction is Medium+ only (Low = IOR 1.0 / no bending); Ultra gets a slightly stronger bend.
	const float Refrac = (bFlat || !bRefraction || Quality == 0) ? 1.0f : (Quality == 1 ? 1.33f : Quality == 2 ? 1.35f : 1.38f);
	// Stage 5.9 WPO waves: Waves (AUTO by quality 0.35 / 0.70 / 0.90 / 1.0) x 10 cm peak displacement.
	const float WavesMul = ResolveWaterVisWaveMul(Quality);
	const float WaveAmpCm = bFlat ? 0.0f : WavesMul * 10.0f;

	// Base values mirror the MI assets built by Scripts/water/build_water_assets.py (Stage 4 + Stage 5.9:
	// NormalStrength, NormalStrengthB, SparkleStrength, Roughness, Specular, FoamStrength, BaseOpacity,
	// FresnelOpacity, GeoNormalStrength, WaveChop, WaveSpeedW, WpoNormal, SSSStrength). F0 = 0.16 * Specular^2
	// (0.35 -> ~0.02), roughness 0.085-0.18 clear water, foam matte, no emissive foam/sparkle lift: the 60000-lux
	// sun never blooms into a white wall.
	struct FBase { float Normal; float NormalB; float Sparkle; float Rough; float Spec; float Foam; float Opacity; float FresnelOp; float GeoNormal; float Chop; float SpeedW; float WpoNormal; float SSS; };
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
		// Stage 5.9: WPO waves (flat water only; Waterfall MID gets 0), matched normal slope, subsurface scatter.
		MID->SetScalarParameterValue(TEXT("WaveAmpCm"), WaveAmpCm);
		MID->SetScalarParameterValue(TEXT("WaveChop"), bFlat ? 0.0f : B.Chop);
		MID->SetScalarParameterValue(TEXT("WaveSpeedW"), B.SpeedW);
		MID->SetScalarParameterValue(TEXT("WpoNormal"), bFlat ? 0.0f : B.WpoNormal);
		MID->SetScalarParameterValue(TEXT("SSSStrength"), bFlat ? 0.0f : B.SSS * (Quality == 0 ? 0.6f : 1.0f));
	};
	Apply(LakeMID, { 0.52f, 0.32f, 0.15f, 0.085f, 0.35f, 0.62f, 0.72f, 0.50f, 1.0f, 0.50f, 1.00f, 1.00f, 0.30f });
	Apply(RiverMID, { 0.72f, 0.44f, 0.20f, 0.10f, 0.35f, 0.74f, 0.82f, 0.50f, 1.0f, 0.75f, 1.35f, 1.15f, 0.34f });
	Apply(WaterfallMID, { 0.95f, 0.62f, 0.20f, 0.18f, 0.32f, 0.90f, 0.80f, 0.35f, 0.6f, 0.0f, 1.00f, 0.0f, 0.22f });
	// Waterfall / chute geometry has no flat surface: WPO waves are masked off by VCG = 1 in the material as well.
	if (WaterfallMID)
	{
		WaterfallMID->SetScalarParameterValue(TEXT("WaveAmpCm"), 0.0f);
		WaterfallMID->SetScalarParameterValue(TEXT("WpoNormal"), 0.0f);
	}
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
	LastWfDetailCvarValue = ResolveWaterVisFallDetail(Level);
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
	SplashMarkers.Reset();
	LastFocusChunk = FIntPoint(MAX_int32, MAX_int32);
	bWasWorldInitialized = false;
	bLoggedFirstMesh = false;
	Stats.ActiveChunks = 0;
	Stats.PendingChunks = 0;
	Stats.Vertices = 0;
	Stats.Triangles = 0;
	Stats.WaterfallMarkers = 0;
	Stats.ChuteStrips = 0;
	Stats.SplashMarkers = 0;
}

void AExoWaterWorldActor::RecomputeAggregates()
{
	int32 Verts = 0;
	int32 Tris = 0;
	int32 Active = 0;
	int32 Chutes = 0;
	WaterfallMarkers.Reset();
	SplashMarkers.Reset();
	for (const TPair<FIntPoint, FExoWaterChunkRender>& Pair : Chunks)
	{
		const FExoWaterChunkRender& R = Pair.Value;
		if (R.Component && R.bBuilt && R.NumVertices > 0)
		{
			++Active;
			Verts += R.NumVertices;
			Tris += R.NumTriangles;
			Chutes += R.NumChuteStrips;
		}
		WaterfallMarkers.Append(R.Markers);
		SplashMarkers.Append(R.Splash);
	}
	Stats.ActiveChunks = Active;
	Stats.PendingChunks = PendingChunks.Num();
	Stats.Vertices = Verts;
	Stats.Triangles = Tris;
	Stats.WaterfallMarkers = WaterfallMarkers.Num();
	Stats.SplashMarkers = SplashMarkers.Num();
	Stats.ChuteStrips = Chutes;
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
	// Stage 5.9: waterfall / chute geometry detail (AUTO by quality, live cvar): geometry change -> dirty chunks.
	const int32 WantWfDetail = ResolveWaterVisFallDetail(Quality);
	if (WantWfDetail != LastWfDetailCvarValue)
	{
		LastWfDetailCvarValue = WantWfDetail;
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterRenderer: Exo.Water.WaterfallDetail -> %d (0 = 2-seg straight drops, no chutes)."), WantWfDetail);
		MarkFocusAreaDirty(LastFocusChunk.X != MAX_int32 ? LastFocusChunk : FocusChunk);
	}
	const int32 DebugSig = (CVarWaterDebugFlat.GetValueOnGameThread() != 0 ? 1 : 0) * 1000000
		+ (CVarWaterRefraction.GetValueOnGameThread() != 0 ? 1 : 0) * 100000
		+ FMath::RoundToInt(CVarWaterSpecularOverride.GetValueOnGameThread() * 1000.0f) * 10
		+ FMath::RoundToInt(CVarWaterRoughnessOverride.GetValueOnGameThread() * 1000.0f) * 7
		+ FMath::RoundToInt(CVarWaterFoamOverride.GetValueOnGameThread() * 1000.0f) * 3
		+ FMath::RoundToInt(CVarWaterOpacityOverride.GetValueOnGameThread() * 1000.0f)
		+ FMath::RoundToInt(CVarWaterVisWaveHeight.GetValueOnGameThread() * 1000.0f) * 13;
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
			Col.bDisturbed = Cell.bDisturbed;
			Col.SurfaceZ = Cell.SurfaceZcm;
			Col.DepthCm = FMath::Clamp(Cell.DepthCm, 0.0f, 5000.0f);
			Col.Flow = FVector2D(Cell.Velocity.X, Cell.Velocity.Y);
			Col.Speed = Col.Flow.Size();
			Col.Body = Cell.BodyType;
			Col.bFlowingBody = (Col.Body == static_cast<uint8>(EExoWaterBody::Stream) || Col.Body == static_cast<uint8>(EExoWaterBody::River) || Col.Body == static_cast<uint8>(EExoWaterBody::Waterfall));
			// Stage 5.9: WATER-SIM cell aeration / wind-wave energy feed the visual whitewater + WPO amplitude.
			Col.SimAer = FMath::IsFinite(Cell.Aeration01) ? FMath::Clamp(Cell.Aeration01, 0.0f, 1.0f) : 0.0f;
			Col.WaveEnergy = FMath::IsFinite(Cell.WaveEnergy01) ? FMath::Clamp(Cell.WaveEnergy01, 0.0f, 1.0f) : 0.0f;
		}
	}

	// --- 1b. Stage 5.7 OPT-WORLD: input hash skip. Everything below (lip foam, smoothing passes, 67x67 sub-grid
	// sampling, shore SDF clipping, triangulation) depends ONLY on these quantized columns + the section mask.
	// Flowing water dirties its chunk every sim step; when the quantized inputs did not change the whole mesh
	// generation is skipped (not just the GPU upload). Order independent (sum of mixed per-cell hashes).
	FExoWaterChunkRender& Render = Chunks.FindOrAdd(ChunkCoord);
	// Stage 5.9: waterfall / chute geometry detail is part of the input so a detail change always rebuilds.
	const int32 WfDetail = ResolveWaterVisFallDetail(Quality);
	uint64 InputHash = 1469598103934665603ull ^ static_cast<uint64>(FMath::Clamp(CVarWaterSections.GetValueOnGameThread(), 0, 7))
		^ (static_cast<uint64>(WfDetail + 1) * 0x9E3779B97F4A7C15ull);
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
			const uint64 Flags = static_cast<uint64>(Cell.BodyType) | (Cell.bWaterfall ? 0x100ull : 0ull) | (Cell.bDisturbed ? 0x200ull : 0ull);
			// Stage 5.9: quantized sim aeration / lake wave energy (16 levels each) so whitewater + WPO amplitude follow them.
			const uint64 QAer = static_cast<uint64>(FMath::RoundToInt(FMath::Clamp(FMath::IsFinite(Cell.Aeration01) ? Cell.Aeration01 : 0.0f, 0.0f, 1.0f) * 16.0f));
			const uint64 QWave = static_cast<uint64>(FMath::RoundToInt(FMath::Clamp(FMath::IsFinite(Cell.WaveEnergy01) ? Cell.WaveEnergy01 : 0.0f, 0.0f, 1.0f) * 16.0f));
			Mix((static_cast<uint64>(GX) << 48) ^ (static_cast<uint64>(GY) << 40) ^ QZ);
			Mix(QD ^ (QVX << 24) ^ (QVY << 44) ^ (Flags << 32) ^ (QAer << 16) ^ (QWave << 22));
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
			if (!A.bWet || !A.bWaterfall || A.bDisturbed)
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
	TArray<float> SmSpeed, SmDepth, SmFlowX, SmFlowY, SmBody, SmAer, SmWave;
	SmSpeed.SetNumZeroed(GridCols * GridCols);
	SmDepth.SetNumZeroed(GridCols * GridCols);
	SmFlowX.SetNumZeroed(GridCols * GridCols);
	SmFlowY.SetNumZeroed(GridCols * GridCols);
	SmBody.SetNumZeroed(GridCols * GridCols);
	SmAer.SetNumZeroed(GridCols * GridCols);
	SmWave.SetNumZeroed(GridCols * GridCols);
	for (int32 GY = 1; GY <= GridCols - 2; ++GY)
	{
		for (int32 GX = 1; GX <= GridCols - 2; ++GX)
		{
			const FColInfo& C = Cols[GY * GridCols + GX];
			if (!C.bWet)
			{
				continue;
			}
			float SumSpeed = 0.0f, SumDepth = 0.0f, SumFX = 0.0f, SumFY = 0.0f, SumBody = 0.0f, SumAer = 0.0f, SumWave = 0.0f, Weight = 0.0f;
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
					SumAer += N.SimAer * W;
					SumWave += N.WaveEnergy * W;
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
			SmAer[Idx] = SumAer * Inv;
			SmWave[Idx] = SumWave * Inv;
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
		double SumW = 0.0, SumZ = 0.0, SumSpeed = 0.0, SumDepth = 0.0, SumBody = 0.0, SumAer = 0.0, SumWave = 0.0;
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
				SumAer += Wgt * static_cast<double>(SmAer[Idx]);
				SumWave += Wgt * static_cast<double>(SmWave[Idx]);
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
		Out.Aer = static_cast<float>(SumAer / SumW);
		Out.Wave = static_cast<float>(SumWave / SumW);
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
			float SumW = 0.0f, SumSpeed = 0.0f, SumDepth = 0.0f, SumBody = 0.0f, SumAer = 0.0f, SumWave = 0.0f;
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
					SumAer += CW * SmAer[AttrIdx];
					SumWave += CW * SmWave[AttrIdx];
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
			S.SimAer = SumAer * Inv;
			S.SimWave = SumWave * Inv;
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
			S.SimAer = E.Aer * 0.5f;
			S.SimWave = E.Wave * 0.5f;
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
			S.Slope = FMath::IsFinite(SlopeLen) ? SlopeLen : 0.0f;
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

	// 5d. Stage 5.9 rapids aeration (UV3.x): fast water over a locally steep surface entrains air -> whitewater.
	for (int32 SJ = 0; SJ < SampleCount; ++SJ)
	{
		for (int32 SI = 0; SI < SampleCount; ++SI)
		{
			FSubSample& S = Samples[SJ * SampleCount + SI];
			if (S.bWet)
			{
				const float Fast = Clamp01((S.Speed - 90.0f) / 130.0f);
				const float Steep = Clamp01(0.28f + S.Slope * 1.6f);
				// Whitewater = max(geometry-derived speed x steepness, WATER-SIM cell Aeration01 from slope / plunge).
				S.Aeration = FMath::Max(Fast * Steep, Clamp01(S.SimAer));
			}
			else
			{
				S.Aeration = Clamp01(S.SimAer);
			}
			S.WaveEnergy = S.bWet || S.bExt ? Clamp01(S.SimWave) : 0.0f;
		}
	}

	// --- 6. Build mesh sections (indexed 0.5 m grid per section).
	TArray<FVector> LV[3];
	TArray<int32> LT[3];
	TArray<FVector> LN[3];
	TArray<FVector2D> LUV0[3];
	TArray<FVector2D> LUV1[3];
	TArray<FVector2D> LUV2[3];
	TArray<FVector2D> LUV3[3];
	TArray<FLinearColor> LC[3];
	TArray<FProcMeshTangent> LTG[3];
	TArray<int32> VIdx[3];
	for (int32 Sec = 0; Sec < 3; ++Sec)
	{
		VIdx[Sec].Init(-1, SampleCount * SampleCount);
	}
	TArray<FExoWaterfallMarker> Markers;
	TArray<FExoSplashMarker> Splash;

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
		// UV3 = (Aeration01, Chute/WaveEnergy): flat quads carry whitewater aeration + sim lake wave energy; drop
		// faces / chute strips carry aeration + Chute01 (material masks by VCG).
		LUV3[Section].Add(FVector2D(Clamp01(S.Aeration), Clamp01(S.WaveEnergy)));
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
	// Stage 5.9: subdivided curved cascades. Each face is cut into 2..9 vertical segments; the rows drift outward
	// along the horizontal flow (parabolic t^1.55 trajectory), widen slightly toward the base and carry
	// UV3 = (aeration 0.42..1, chute=0). Lip overlaps into the top sheet by 6 cm; VCA 0 -> 1 drives the
	// material's plunge fade. Low detail (WfDetail 0) keeps 2-segment straight drops (cheap legacy silhouette).
	auto EmitDropFace = [&](const FColInfo& A, const FColInfo& B, int32 DirX, int32 DirY, double EdgeMidX, double EdgeMidY)
	{
		const FVector2D Nf(static_cast<float>(DirX), static_cast<float>(DirY));
		// S = (Nf.y, -Nf.x): edge direction so that the first quad columns match the legacy winding.
		const FVector2D S(Nf.Y, -Nf.X);
		const float ZTop = A.SurfaceZ + 6.0f; // overlap up into the lip sheet so no slit shows at the top edge
		const float ZBot = DropFaceBottomZ(A, B);
		const float Drop = ZTop - (B.bWet ? B.SurfaceZ : ZBot);
		if (Drop <= MinDropFaceCm)
		{
			return;
		}
		const bool bEdgeAlongY = FMath::Abs(DirX) > 0;
		const FVector2D FlowDir = (A.Speed > 10.0f && !A.Flow.IsNearlyZero()) ? A.Flow.GetSafeNormal() : Nf;
		// Drift direction: blend of outward face normal and horizontal flow (water leaving the lip keeps its momentum).
		FVector2D DriftDir = Nf * 0.70f + FlowDir * 0.55f;
		if (!DriftDir.Normalize())
		{
			DriftDir = Nf;
		}
		const float DriftCm = (WfDetail >= 1 ? 1.0f : 0.35f) * FMath::Clamp(Drop * 0.11f, 16.0f, 60.0f);
		const float Widen = WfDetail >= 1 ? 0.18f : 0.06f;
		const float SegLenCm = WfDetail <= 0 ? 230.0f : (WfDetail == 1 ? 115.0f : (WfDetail == 2 ? 80.0f : 58.0f));
		const int32 Segs = FMath::Clamp(FMath::CeilToInt(Drop / SegLenCm), WfDetail <= 0 ? 1 : 3, 9);
		const FVector2D UV2(Clamp01(A.Speed / 200.0f), FMath::Max(A.DepthCm * 0.01f, 0.0f));

		int32 PrevL = INDEX_NONE;
		int32 PrevR = INDEX_NONE;
		for (int32 r = 0; r <= Segs; ++r)
		{
			const float T = static_cast<float>(r) / static_cast<float>(Segs);
			const float Z = FMath::Lerp(ZTop, ZBot, T);
			const float Drift = DriftCm * FMath::Pow(T, 1.55f);
			const float HalfW = 50.0f * (1.0f + Widen * T);
			const double MidX = EdgeMidX + static_cast<double>(DriftDir.X) * Drift;
			const double MidY = EdgeMidY + static_cast<double>(DriftDir.Y) * Drift;
			const FVector2D PL(static_cast<float>(MidX - S.X * HalfW), static_cast<float>(MidY - S.Y * HalfW));
			const FVector2D PR(static_cast<float>(MidX + S.X * HalfW), static_cast<float>(MidY + S.Y * HalfW));
			// Curved normal: outward face normal tilting down/outward with the fall trajectory.
			FVector N3(Nf.X + DriftDir.X * 0.30f * T, Nf.Y + DriftDir.Y * 0.30f * T, -0.32f * T - 0.10f * T * T);
			if (!N3.Normalize(1.0e-4))
			{
				N3 = FVector(Nf.X, Nf.Y, 0.0);
			}
			const float Aer = FMath::Lerp(0.42f, 1.0f, T);
			auto AddDropVertex = [&](const FVector2D& P) -> int32
			{
				const int32 Index = LV[SectionWaterfall].Num();
				LV[SectionWaterfall].Add(FVector(P.X, P.Y, static_cast<double>(Z)));
				LN[SectionWaterfall].Add(N3);
				const double U = (bEdgeAlongY ? P.Y : P.X) * 0.01;
				LUV0[SectionWaterfall].Add(FVector2D(U, -static_cast<double>(Z) * 0.01));
				LUV1[SectionWaterfall].Add(FlowDir);
				LUV2[SectionWaterfall].Add(UV2);
				LUV3[SectionWaterfall].Add(FVector2D(Aer, 0.0f));
				// A = 0 at the lip, 1 at the plunge: the material brightens foam downward and fades the plunge edge.
				LC[SectionWaterfall].Add(FLinearColor(1.0f, 1.0f, 1.0f, T));
				LTG[SectionWaterfall].Add(FProcMeshTangent(-S.X, -S.Y, 0.0f));
				return Index;
			};
			const int32 IL = AddDropVertex(PL);
			const int32 IR = AddDropVertex(PR);
			if (r > 0)
			{
				// (PrevL top-left, IL bottom-left, PrevR top-right) + (PrevR, IL, IR): matches legacy winding.
				LT[SectionWaterfall].Add(PrevL); LT[SectionWaterfall].Add(IL); LT[SectionWaterfall].Add(PrevR);
				LT[SectionWaterfall].Add(PrevR); LT[SectionWaterfall].Add(IL); LT[SectionWaterfall].Add(IR);
			}
			PrevL = IL;
			PrevR = IR;
		}

		if (Drop >= MistDropCm)
		{
			FExoWaterfallMarker Marker;
			Marker.Location = FVector(EdgeMidX + static_cast<double>(DriftDir.X) * DriftCm, EdgeMidY + static_cast<double>(DriftDir.Y) * DriftCm,
				static_cast<double>(B.bWet ? B.SurfaceZ : ZBot));
			Marker.TopZ = ZTop;
			Marker.BottomZ = ZBot;
			Marker.DropCm = Drop;
			Marker.Strength = Clamp01(Drop / 400.0f);
			Marker.Dir = DriftDir;
			Marker.WidthCm = 100.0f * (1.0f + Widen);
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

	// 6c. Stage 5.9: sloped CHUTE STRIPS (water slides / steep rapids, "скаты").
	// Non-waterfall flowing edges whose smoothed level differs by 40..700 cm get a curved sloped strip in the
	// waterfall section (SectionWaterfall, whitewater material branch): 4 sloped rows, curved downhill profile
	// (accelerating slide, slightly convex over the flat ramp -> covers it from above), UV0 = (across metres,
	// -Z/100 + 0.9*t), VCA = t (top lip -> base), UV3 = (aeration 0.5..1, chute=1). Capped at 128 strips per chunk
	// (largest drop x speed kept) and disabled at WaterfallDetail 0 (Low) so chunk vertex counts stay bounded.
	int32 ChuteStrips = 0;
	static const int32 DXs[4] = { 1, -1, 0, 0 };
	static const int32 DYs[4] = { 0, 0, 1, -1 };
	if (WfDetail >= 1)
	{
		struct FChuteCand
		{
			int32 I;
			int32 J;
			int32 DirX;
			int32 DirY;
			float Drop;
			float Score;
		};
		TArray<FChuteCand> ChuteCands;
		ChuteCands.Reserve(64);
		for (int32 J = 0; J < ChunkCells; ++J)
		{
			for (int32 I = 0; I < ChunkCells; ++I)
			{
				const int32 GX = I + Margin;
				const int32 GY = J + Margin;
				const FColInfo& A = Cols[GY * GridCols + GX];
				if (!A.bWet || A.bWaterfall || A.bDisturbed)
				{
					continue;
				}
				for (int32 K = 0; K < 4; ++K)
				{
					const int32 NX = GX + DXs[K];
					const int32 NY = GY + DYs[K];
					const FColInfo& B = Cols[NY * GridCols + NX];
					if (!B.bWet || B.bDisturbed)
					{
						continue;
					}
					const float Drop = A.SurfaceZ - B.SurfaceZ;
					if (Drop < MinChuteDropCm || Drop > MaxChuteDropCm)
					{
						continue;
					}
					const float MaxSpd = FMath::Max(A.Speed, B.Speed);
					if (!(A.bFlowingBody || B.bFlowingBody || MaxSpd > 55.0f))
					{
						continue; // steep shore / lake bank step, not flowing water
					}
					FChuteCand Cand;
					Cand.I = I;
					Cand.J = J;
					Cand.DirX = DXs[K];
					Cand.DirY = DYs[K];
					Cand.Drop = Drop;
					Cand.Score = Drop * (0.5f + 0.5f * Clamp01(MaxSpd / 220.0f));
					ChuteCands.Add(Cand);
				}
			}
		}
		if (ChuteCands.Num() > MaxChuteStripsPerChunk)
		{
			ChuteCands.Sort([](const FChuteCand& L, const FChuteCand& R) { return L.Score > R.Score; });
			ChuteCands.SetNum(MaxChuteStripsPerChunk);
		}
		for (const FChuteCand& Cand : ChuteCands)
		{
			const int32 GX = Cand.I + Margin;
			const int32 GY = Cand.J + Margin;
			const FColInfo& A = Cols[GY * GridCols + GX];
			const FColInfo& B = Cols[(GY + Cand.DirY) * GridCols + (GX + Cand.DirX)];
			const FVector2D Nf(static_cast<float>(Cand.DirX), static_cast<float>(Cand.DirY));
			const FVector2D S(Nf.Y, -Nf.X);
			const double CX = X0 + (static_cast<double>(Cand.I) + 0.5) * 100.0; // top column centre
			const double CY = Y0 + (static_cast<double>(Cand.J) + 0.5) * 100.0;
			const int32 IdxA = GY * GridCols + GX;
			const int32 IdxB = (GY + Cand.DirY) * GridCols + (GX + Cand.DirX);
			const float ZA = SmoothZ[IdxA];
			const float ZB = SmoothZ[IdxB];
			const float Drop = ZA - ZB;
			if (Drop <= 1.0f)
			{
				continue;
			}
			const FVector2D FlowDir = (A.Speed > 10.0f && !A.Flow.IsNearlyZero()) ? A.Flow.GetSafeNormal() : Nf;
			const FVector2D UV2(Clamp01(FMath::Max(A.Speed, B.Speed) / 200.0f), FMath::Max(A.DepthCm * 0.01f, 0.0f) * 0.6f);
			constexpr float HalfW = 50.0f;
			// Direction-dependent lift (1.6..4.0 cm) keeps overlapping strips from the same / neighbouring cells
			// apart so two downhill edges of one steep cell never z-fight.
			const float Lift = 1.6f + 0.45f * static_cast<float>((Cand.DirX + 1) * 3 + (Cand.DirY + 1));
			int32 PrevL = INDEX_NONE;
			int32 PrevR = INDEX_NONE;
			for (int32 r = 0; r <= ChuteSegments; ++r)
			{
				const float T = static_cast<float>(r) / static_cast<float>(ChuteSegments);
				// Accelerating slide: stays near the lip level first, then plunges (convex up, hovers a few cm above
				// the bilinear flat ramp so it visually replaces the ramp without z-fighting).
				const float Z = ZA - Drop * FMath::Pow(T, 1.32f) + Lift;
				const double PX = CX + static_cast<double>(Cand.DirX) * 100.0 * T;
				const double PY = CY + static_cast<double>(Cand.DirY) * 100.0 * T;
				const double LX = PX - S.X * HalfW;
				const double LY = PY - S.Y * HalfW;
				const double RX = PX + S.X * HalfW;
				const double RY = PY + S.Y * HalfW;
				const float DzDx = -Drop * 1.32f * FMath::Pow(FMath::Max(T, 0.04f), 0.32f) / 100.0f;
				FVector N3(-DzDx * Nf.X, -DzDx * Nf.Y, 1.0);
				if (!N3.Normalize(1.0e-4))
				{
					N3 = FVector(0.0, 0.0, 1.0);
				}
				const float Aer = FMath::Lerp(0.50f, 1.0f, T);
				auto AddChuteVertex = [&](double PXv, double PYv) -> int32
				{
					const int32 Index = LV[SectionWaterfall].Num();
					LV[SectionWaterfall].Add(FVector(PXv, PYv, static_cast<double>(Z)));
					LN[SectionWaterfall].Add(N3);
					const double U = (S.X * PXv + S.Y * PYv) * 0.01;                        // metres across the flow
					const double V = -static_cast<double>(Z) * 0.01 + static_cast<double>(T) * 0.9; // grows downhill (+ stretch)
					LUV0[SectionWaterfall].Add(FVector2D(U, V));
					LUV1[SectionWaterfall].Add(FlowDir);
					LUV2[SectionWaterfall].Add(UV2);
					LUV3[SectionWaterfall].Add(FVector2D(Aer, 1.0f));
					LC[SectionWaterfall].Add(FLinearColor(1.0f, 1.0f, 1.0f, T));
					LTG[SectionWaterfall].Add(FProcMeshTangent(S.X, S.Y, 0.0f));
					return Index;
				};
				const int32 IL = AddChuteVertex(LX, LY);
				const int32 IR = AddChuteVertex(RX, RY);
				if (r > 0)
				{
					LT[SectionWaterfall].Add(PrevL); LT[SectionWaterfall].Add(IL); LT[SectionWaterfall].Add(PrevR);
					LT[SectionWaterfall].Add(PrevR); LT[SectionWaterfall].Add(IL); LT[SectionWaterfall].Add(IR);
				}
				PrevL = IL;
				PrevR = IR;
			}
			++ChuteStrips;
			if (Drop >= 90.0f)
			{
				FExoSplashMarker Sm;
				Sm.Location = FVector(CX + Nf.X * 50.0, CY + Nf.Y * 50.0, static_cast<double>(ZB) + 4.0);
				Sm.Flow = FlowDir;
				Sm.SpeedCmS = FMath::Max(A.Speed, B.Speed);
				Sm.RadiusCm = 110.0f;
				Sm.Strength = Clamp01(Drop / 220.0f) * 0.85f;
				Sm.Kind = 1;
				Splash.Add(Sm);
			}
		}
	}

	// 6d. Stage 5.9: rapid / churn splash markers on fast flat columns (deterministic sparse hash, max 6 per chunk).
	if (WfDetail >= 1)
	{
		int32 NumRapidSplash = 0;
		for (int32 J = 0; J < ChunkCells && NumRapidSplash < 6; ++J)
		{
			for (int32 I = 0; I < ChunkCells && NumRapidSplash < 6; ++I)
			{
				const int32 GX = I + Margin;
				const int32 GY = J + Margin;
				const FColInfo& A = Cols[GY * GridCols + GX];
				if (!A.bWet || A.bWaterfall || A.bDisturbed)
				{
					continue;
				}
				const float Spd = SmSpeed[GY * GridCols + GX];
				if (Spd < 140.0f)
				{
					continue;
				}
				const uint32 CellX = static_cast<uint32>(BaseCellX + GX);
				const uint32 CellY = static_cast<uint32>(BaseCellY + GY);
				const uint32 Hash = (CellX * 73856093u) ^ (CellY * 19349663u);
				if ((Hash & 3u) != 0u)
				{
					continue;
				}
				// Local drop to any wet 4-neighbour = steepness proxy.
				float MaxDrop = 0.0f;
				for (int32 K = 0; K < 4; ++K)
				{
					const int32 NX = GX + DXs[K];
					const int32 NY = GY + DYs[K];
					if (NX < 0 || NX >= GridCols || NY < 0 || NY >= GridCols)
					{
						continue;
					}
					const FColInfo& B = Cols[NY * GridCols + NX];
					if (B.bWet)
					{
						MaxDrop = FMath::Max(MaxDrop, FMath::Abs(A.SurfaceZ - B.SurfaceZ));
					}
				}
				const float Churn = Clamp01((Spd - 110.0f) / 140.0f) * Clamp01(0.35f + MaxDrop / 90.0f);
				if (Churn < 0.45f)
				{
					continue;
				}
				FExoSplashMarker Sm;
				Sm.Location = FVector(X0 + (static_cast<double>(I) + 0.5) * 100.0, Y0 + (static_cast<double>(J) + 0.5) * 100.0,
					static_cast<double>(SmoothZ[GY * GridCols + GX]) + 5.0);
				Sm.Flow = (A.Speed > 10.0f && !A.Flow.IsNearlyZero()) ? A.Flow.GetSafeNormal() : WindDriftDir;
				Sm.SpeedCmS = Spd;
				Sm.RadiusCm = 90.0f;
				Sm.Strength = Churn;
				Sm.Kind = 0;
				Splash.Add(Sm);
				++NumRapidSplash;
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
	Render.Splash = MoveTemp(Splash);
	const bool bFirstNonEmptyBuild = !Render.bBuilt || Render.NumVertices <= 0;
	Render.NumVertices = TotalVerts;
	Render.NumTriangles = TotalTris;
	Render.NumChuteStrips = ChuteStrips;
	Render.bBuilt = true;
	Render.LastRebuildSeconds = StartSeconds;

	if (TotalTris == 0)
	{
		Render.NumChuteStrips = 0;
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
		HashArray(LUV3[Sec].GetData(), LUV3[Sec].Num() * sizeof(FVector2D));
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
	for (int32 Sec = 0; Sec < 3; ++Sec)
	{
		if (LT[Sec].Num() >= 3 && (SectionMask & (1 << Sec)))
		{
			// Stage 5.9: UV3 = (Aeration01, Chute01) now carries data (was an empty channel).
			Comp->CreateMeshSection_LinearColor(Sec, LV[Sec], LT[Sec], LN[Sec], LUV0[Sec], LUV1[Sec], LUV2[Sec], LUV3[Sec], LC[Sec], LTG[Sec], /*bCreateCollision*/ false, /*bSRGBConversion*/ false);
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
