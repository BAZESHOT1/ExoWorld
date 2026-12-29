#include "World/ExoChunkSubsystem.h"
#include "World/ExoChunkActor.h"
#include "Voxel/ExoChunkMeshComponent.h"
#include "Core/ExoLog.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Voxel/ExoVoxelData.h"
#include "Voxel/ExoChunkMesher.h"
#include "Mining/ExoStabilitySolver.h"
#include "Vegetation/ExoVegetationSubsystem.h"
#include "Trees/ExoTreeSubsystem.h"
#include "Rocks/ExoLooseRockSubsystem.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoHydrology.h"
#include "Async/AsyncWork.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Paths.h"
#include "Stats/Stats.h"
#include "HAL/IConsoleManager.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"

// ============================================================================
// Stage 5.5 streaming diagnostics (cvar Exo.Stream.Log / -ExoStreamLog)
// ============================================================================

static TAutoConsoleVariable<int32> CVarExoStreamLog(
	TEXT("Exo.Stream.Log"),
	0,
	TEXT("Stage 5.5 streaming diagnostics: 1 = log chunk/vegetation/tree/rock streaming timings, pawn-gate transitions and ")
	TEXT("slow streaming frames (LogExoWorld). Also enabled by -ExoStreamLog on the command line."),
	ECVF_Default);

bool ExoStreamLogEnabled()
{
	// NOTE: function-local static on purpose. Evaluating FCommandLine::Get() at namespace scope runs before the engine
	// initializes the command line in a monolithic game build -> CrashDuringStaticInit (exit code 777006, no log).
	static const bool bCmdLineFlag = FParse::Param(FCommandLine::Get(), TEXT("ExoStreamLog"));
	return bCmdLineFlag || CVarExoStreamLog.GetValueOnGameThread() != 0;
}

// ============================================================================
// Background work
// ============================================================================

class FExoChunkBuildTask : public FNonAbandonableTask
{
	friend class FAsyncTask<FExoChunkBuildTask>;

public:
	explicit FExoChunkBuildTask(const FExoChunkJobSpec& InSpec)
		: Spec(InSpec)
	{
	}

	void DoWork()
	{
		FExoChunkJobResult& R = Result;
		R.Coord = Spec.Coord;
		R.LOD = Spec.LOD;
		R.Serial = Spec.Serial;
		R.bGeneration = Spec.bGeneration;
		R.bSuccess = false;

		if (Spec.bGeneration)
		{
			if (!Spec.Generator)
			{
				return;
			}

			const double GenStart = FPlatformTime::Seconds();
			TSharedPtr<FExoChunkData> Data = MakeShared<FExoChunkData>();
			Spec.Generator->GenerateChunk(Spec.Coord, *Data);
			for (const FExoDigOp& Op : Spec.Ops)
			{
				FExoVoxelOps::ApplyDigOp(*Data, Op);
			}
			const double GenEnd = FPlatformTime::Seconds();
			R.GenMs = (GenEnd - GenStart) * 1000.0;

			// Stage 2: deterministic vegetation is generated on the post-edit terrain in this same
			// background job (no UObjects, no game-thread work per plant).
			if (Spec.bGenerateVegetation)
			{
				TSharedPtr<FExoVegetationChunkData> Veg = MakeShared<FExoVegetationChunkData>();
				FExoVegetationGenerator::GenerateChunk(Spec.Coord, *Data, *Spec.Generator, Spec.VegParams, *Veg);
				R.VegData = Veg;
				R.VegMs = (FPlatformTime::Seconds() - GenEnd) * 1000.0;
			}

			TSharedPtr<FExoMeshBuffers> Mesh = MakeShared<FExoMeshBuffers>();
			FExoMeshBuildStats Stats;
			FExoChunkMesher::Build(*Data, Spec.LOD, Spec.LOD > 0, *Mesh, &Stats);
			const double MeshEnd = FPlatformTime::Seconds();
			R.MeshMs = (MeshEnd - GenEnd) * 1000.0 - R.VegMs;
			R.WetnessMs = Stats.WetnessMs;
			R.WetnessVertices = Stats.WetnessVertices;
			R.Data = Data;
			R.Mesh = Mesh;
			R.bSuccess = true;
		}
		else if (Spec.Snapshot.IsValid())
		{
			const double MeshStart = FPlatformTime::Seconds();
			TSharedPtr<FExoMeshBuffers> Mesh = MakeShared<FExoMeshBuffers>();
			FExoMeshBuildStats Stats;
			FExoChunkMesher::Build(*Spec.Snapshot, Spec.LOD, Spec.LOD > 0, *Mesh, &Stats);
			R.MeshMs = (FPlatformTime::Seconds() - MeshStart) * 1000.0;
			R.WetnessMs = Stats.WetnessMs;
			R.WetnessVertices = Stats.WetnessVertices;
			R.Data = Spec.Snapshot;
			R.Mesh = Mesh;
			R.bSuccess = true;
		}
	}

	FExoChunkJobResult TakeResult()
	{
		return MoveTemp(Result);
	}

	FORCEINLINE TStatId GetStatId() const
	{
		RETURN_QUICK_DECLARE_CYCLE_STAT(FExoChunkBuildTask, STATGROUP_ThreadPoolAsyncTasks);
	}

private:
	FExoChunkJobSpec Spec;
	FExoChunkJobResult Result;
};

class FExoBuildJobHandleImpl final : public FExoBuildJobHandle
{
public:
	explicit FExoBuildJobHandleImpl(const FExoChunkJobSpec& Spec)
		: Task(Spec)
	{
		Task.StartBackgroundTask();
	}

	virtual bool IsDone() const override
	{
		return Task.IsDone();
	}

	virtual void EnsureCompletion() override
	{
		Task.EnsureCompletion();
	}

	virtual FExoChunkJobResult TakeResult() override
	{
		return Task.GetTask().TakeResult();
	}

private:
	mutable FAsyncTask<FExoChunkBuildTask> Task;
};

FExoBuildJobHandle* FExoBuildJobHandle::Launch(const FExoChunkJobSpec& Spec)
{
	check(IsInGameThread());
	return new FExoBuildJobHandleImpl(Spec);
}

// ============================================================================
// World query adapter for the stability solver
// ============================================================================

class FExoVoxelWorldQuery final : public IExoVoxelWorldQuery
{
public:
	explicit FExoVoxelWorldQuery(const UExoChunkSubsystem& InSubsystem)
		: Subsystem(InSubsystem)
	{
	}

	virtual bool IsSolidAtCm(const FVector& WorldPosCm) const override
	{
		float SdfCm = 0.0f;
		if (Subsystem.SampleLoadedSdfCm(WorldPosCm, SdfCm))
		{
			return SdfCm < 0.0f;
		}
		if (!Subsystem.IsWorldInitialized())
		{
			return false;
		}
		float SdfM = 0.0f;
		EExoMaterial Mat = EExoMaterial::Air;
		Subsystem.GetGenerator().SampleField(WorldPosCm, SdfM, Mat);
		return SdfM < 0.0f;
	}

	virtual EExoMaterial GetMaterialAtCm(const FVector& WorldPosCm) const override
	{
		return Subsystem.GetMaterialAtWorldCm(WorldPosCm);
	}

private:
	const UExoChunkSubsystem& Subsystem;
};

// ============================================================================
// Helpers
// ============================================================================

namespace
{
	FORCEINLINE FIntVector FloorDivChunk(const FVector& P, float ExtentCm)
	{
		return FIntVector(
			FMath::FloorToInt(P.X / static_cast<double>(ExtentCm)),
			FMath::FloorToInt(P.Y / static_cast<double>(ExtentCm)),
			FMath::FloorToInt(P.Z / static_cast<double>(ExtentCm)));
	}

	FORCEINLINE int32 ChunkCellsForSettings(const UExoWorldSettings* Settings)
	{
		// Sample grid must be divisible by 8 so every LOD stride (1/2/4/8) tiles it exactly.
		int32 Cells = FMath::Clamp(Settings ? Settings->ChunkCells : 32, 8, 64);
		Cells = FMath::Clamp((Cells / 8) * 8, 8, 64);
		return Cells;
	}

	int32 EffectiveViewRadius(const UExoWorldSettings* Settings)
	{
		int32 R = Settings ? Settings->ViewRadiusChunks : 6;
		if (Settings)
		{
			switch (Settings->Quality)
			{
			case EExoQualityPreset::Low: R -= 2; break;
			case EExoQualityPreset::Medium: R -= 1; break;
			case EExoQualityPreset::Ultra: R += 2; break;
			default: break;
			}
		}
		return FMath::Clamp(R, 2, 12);
	}

	int32 EstimateMeshBytes(const FExoMeshBuffers& Mesh)
	{
		int64 Bytes = 0;
		for (const FExoMeshSection& S : Mesh.Sections)
		{
			Bytes += S.Vertices.Num() * (sizeof(FVector) + sizeof(FVector) + 3 * sizeof(FVector2D) + sizeof(FLinearColor) + sizeof(FProcMeshTangent) + sizeof(int32));
			Bytes += S.Triangles.Num() * sizeof(int32);
		}
		return static_cast<int32>(FMath::Min<int64>(Bytes, MAX_int32));
	}
}

// ============================================================================
// Subsystem lifecycle
// ============================================================================

void UExoChunkSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	ChunkCells = ChunkCellsForSettings(Settings);
	VoxelSizeCm = FMath::Clamp(Settings ? Settings->VoxelSizeCm : 100.0f, 50.0f, 200.0f);
	ChunkExtentCm = ChunkCells * VoxelSizeCm;

	// Material overrides are loaded once on the game thread before any worker touches the registry.
	FExoMaterialRegistry::LoadDataAssetOverrides();
	LoadRenderMaterials();

	UE_LOG(LogExoWorld, Log, TEXT("ExoChunkSubsystem initialized (Cells=%d Voxel=%.0fcm Extent=%.0fcm)"), ChunkCells, VoxelSizeCm, ChunkExtentCm);
}

void UExoChunkSubsystem::Deinitialize()
{
	ShutdownWorld();
	RenderMaterials.Reset();
	RenderMaterialPtrs.Reset();
	Super::Deinitialize();
}

bool UExoChunkSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoChunkSubsystem::IsTickable() const
{
	return bWorldInitialized;
}

TStatId UExoChunkSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoChunkSubsystem, STATGROUP_Tickables);
}

void UExoChunkSubsystem::LoadRenderMaterials()
{
	RenderMaterials.SetNum(static_cast<int32>(EExoMaterial::Count));
	RenderMaterialPtrs.SetNum(static_cast<int32>(EExoMaterial::Count));
	RenderMaterials[0] = nullptr;
	RenderMaterialPtrs[0] = nullptr;

	UMaterialInterface* Fallback = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"), nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Fallback)
	{
		Fallback = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"), nullptr, LOAD_NoWarn | LOAD_Quiet);
	}

	for (int32 i = 1; i < static_cast<int32>(EExoMaterial::Count); ++i)
	{
		const EExoMaterial Id = static_cast<EExoMaterial>(i);
		const FString Key = FExoMaterialRegistry::GetKey(Id);
		const FString Path = FString::Printf(TEXT("/Game/Materials/MI_%s.MI_%s"), *Key, *Key);
		UMaterialInterface* Mat = LoadObject<UMaterialInterface>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!Mat)
		{
			Mat = Fallback;
			UE_LOG(LogExoRender, Warning, TEXT("Material instance %s not found; using engine fallback."), *Path);
		}
		RenderMaterials[i] = Mat;
		RenderMaterialPtrs[i] = Mat;
	}
}

void UExoChunkSubsystem::InitializeWorld(uint32 InSeed, const FString& InSaveSlot, bool bResetSave, bool bInAuthoritative)
{
	ShutdownWorld();

	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	ChunkCells = ChunkCellsForSettings(Settings);
	VoxelSizeCm = FMath::Clamp(Settings ? Settings->VoxelSizeCm : 100.0f, 50.0f, 200.0f);
	ChunkExtentCm = ChunkCells * VoxelSizeCm;

	if (RenderMaterials.Num() != static_cast<int32>(EExoMaterial::Count))
	{
		LoadRenderMaterials();
	}

	WorldSeed = InSeed;
	bAuthoritative = bInAuthoritative;
	EffectiveSaveSlot = InSaveSlot.IsEmpty() ? FString(TEXT("Stage1")) : InSaveSlot;
	EffectiveSaveSlot.ReplaceInline(TEXT(" "), TEXT("_"));
	EffectiveSaveSlot = FPaths::MakeValidFileName(EffectiveSaveSlot);

	Generator.Initialize(WorldSeed, ChunkCells, VoxelSizeCm);
	StreamFocusCm = Generator.FindSpawnPointCm();
	StreamFocusChunk = FloorDivChunk(StreamFocusCm, ChunkExtentCm);
	DesiredFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	bDesiredDirty = true;
	StreamRefreshTimer = 0.0f;

	if (bAuthoritative)
	{
		FString Error;
		const FString Root = FExoWorldPersistence::MakeDefaultRootDir();
		if (!Persistence.Open(Root, EffectiveSaveSlot, WorldSeed, ChunkCells, VoxelSizeCm, bResetSave, &Error))
		{
			// A slot saved with another seed is never overwritten silently: use a seed-qualified slot.
			const FString SeedSlot = FString::Printf(TEXT("%s_seed%u"), *EffectiveSaveSlot, WorldSeed);
			UE_LOG(LogExoSave, Warning, TEXT("Save slot '%s' not usable (%s). Using '%s'."), *EffectiveSaveSlot, *Error, *SeedSlot);
			EffectiveSaveSlot = SeedSlot;
			Error.Reset();
			if (!Persistence.Open(Root, EffectiveSaveSlot, WorldSeed, ChunkCells, VoxelSizeCm, bResetSave, &Error))
			{
				UE_LOG(LogExoSave, Error, TEXT("Could not open save slot '%s': %s. World will run without persistence."), *EffectiveSaveSlot, *Error);
			}
		}
		if (Persistence.IsOpen())
		{
			UE_LOG(LogExoSave, Log, TEXT("Persistence ready: %s (seed %u, version %u)"), *Persistence.GetSlotDir(), Persistence.GetStoredSeed(), Persistence.GetStoredVersion());
		}
	}

	bCollisionSceneReady = false;
	bWorldInitialized = true;
	bScheduleDirty = true;
	LastScheduleLeadChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	LastScheduleFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	UE_LOG(LogExoWorld, Log, TEXT("World initialized: seed=%u auth=%d slot=%s spawn=(%.0f, %.0f, %.0f)"),
		WorldSeed, bAuthoritative ? 1 : 0, *EffectiveSaveSlot, StreamFocusCm.X, StreamFocusCm.Y, StreamFocusCm.Z);
}

void UExoChunkSubsystem::ShutdownWorld()
{
	if (!bWorldInitialized && Jobs.Num() == 0 && Records.Num() == 0)
	{
		Persistence.Close();
		return;
	}

	// Persist dirty deltas before tearing anything down.
	if (bAuthoritative && bWorldInitialized)
	{
		FlushDirtyChunks();
	}

	for (TSharedPtr<FExoBuildJobHandle>& Job : Jobs)
	{
		if (Job.IsValid())
		{
			Job->EnsureCompletion();
		}
	}
	Jobs.Reset();
	ActiveJobKeys.Reset();
	ActiveJobOpCount.Reset();
	bHasPendingWaterNotify = false;
	LastWetnessMs = 0.0;
	LastWetnessVertices = 0;

	for (auto& Pair : ChunkActors)
	{
		if (AExoChunkActor* Actor = Pair.Value)
		{
			Actor->Destroy();
		}
	}
	ChunkActors.Reset();
	Records.Reset();
	++RecordsRevision;
	bScheduleDirty = true;
	DesiredChunks.Reset();
	PendingApplies.Reset();
	PendingRemoveKeys.Reset();
	PendingCollisionKeys.Reset();
	OverlayOps.Reset();
	DirtyOpKeys.Reset();
	InstabilityMarkers.Reset();
	ActiveJobKeys.Reset();
	ActiveJobOpCount.Reset();
	Persistence.Close();

	bWorldInitialized = false;
	bDesiredDirty = true;
	LeadOffsetCm = FVector::ZeroVector;
	LastFocusSampleCm = FVector::ZeroVector;
	SmoothedFocusVelocity = FVector::ZeroVector;
	LastFocusSampleTime = -1.0;
	LastFocusMoveTime = -100.0;
	DesiredViewCenterChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	bLoggedPendingRemoval = false;
	StreamFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	DesiredFocusChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	FlushStreamCsv(true);
	StreamCsvBuffer.Reset();
	StreamCsvOpenReal = -1.0;
	StreamCsvLastFlushReal = 0.0;
	StreamCsvPath.Reset();
	bGateEverChecked = false;
	bGateWasReady = true;
	GateFalseStartWorld = -1.0;
	GateFalseStartReal = -1.0;
	GateFlickerCount = 0;
	GateFalseFrames = 0;
	GateCheckCount = 0;
	GateFalseCount = 0;
	LastTickRealSeconds = 0.0;
	WorldSeed = 0;
	OpsApplied = 0;
	LastGenMs = 0.0;
	LastMeshMs = 0.0;
	TotalGenMs = 0.0;
	TotalMeshMs = 0.0;
	GenSamples = 0;
	MeshSamples = 0;
	SerialCounter = 1;
	LastCollapseReason.Reset();
	LastCollapseOps = 0;
	bHasLastDig = false;
	DebugActiveFragments = 0;
	DebugFragmentPool = 0;
}

// ============================================================================
// Streaming
// ============================================================================

void UExoChunkSubsystem::SetStreamFocus(const FVector& FocusCm)
{
	if (FocusCm.ContainsNaN())
	{
		return;
	}
	UWorld* World = GetWorld();
	const double Now = World ? World->GetTimeSeconds() : 0.0;

	// Stage 4 (Agent LF) hitch fix: predictive streaming focus. Estimate the horizontal velocity of
	// the stream focus (pawn) and lead it by up to ~1 s so the chunks the player is about to enter are
	// generated and applied BEFORE the chunk boundary is crossed (no apply burst at the crossing).
	if (LastFocusSampleTime >= 0.0)
	{
		const double Dt = Now - LastFocusSampleTime;
		const FVector Delta = FocusCm - LastFocusSampleCm;
		if (Dt > (1.0 / 240.0) && Dt < 0.5)
		{
			const FVector InstVel(Delta.X / Dt, Delta.Y / Dt, 0.0);
			if (InstVel.SizeSquared() > FMath::Square(3000.0))
			{
				SmoothedFocusVelocity = FVector::ZeroVector; // teleport: drop velocity
				LeadOffsetCm = FVector::ZeroVector;
			}
			else
			{
				const double Alpha = FMath::Clamp(Dt / 0.12, 0.0, 1.0);
				SmoothedFocusVelocity = FMath::Lerp(SmoothedFocusVelocity, InstVel, Alpha);
			}
		}
		else if (Dt >= 0.5)
		{
			SmoothedFocusVelocity = FVector::ZeroVector;
		}
	}
	LastFocusSampleCm = FocusCm;
	LastFocusSampleTime = Now;

	const double Speed2D = SmoothedFocusVelocity.Size2D();
	if (Speed2D > 120.0)
	{
		LastFocusMoveTime = Now;
		// Stage 5.5: lead the streaming disc by ~1.25 s of travel (up to 10 m) so the chunks the player is about
		// to enter are generated, applied and collision-cooked long before the chunk border is crossed.
		const double LeadSeconds = 1.25;
		const double MaxLeadCm = 1000.0;
		FVector Lead(SmoothedFocusVelocity.X * LeadSeconds, SmoothedFocusVelocity.Y * LeadSeconds, 0.0);
		const double LeadLen = Lead.Size2D();
		if (LeadLen > MaxLeadCm)
		{
			Lead *= MaxLeadCm / LeadLen;
		}
		LeadOffsetCm = Lead;
	}
	else
	{
		LeadOffsetCm = FVector::ZeroVector;
	}

	StreamFocusCm = FocusCm;
	const FIntVector NewChunk = FloorDivChunk(StreamFocusCm, ChunkExtentCm);
	if (NewChunk != StreamFocusChunk)
	{
		StreamFocusChunk = NewChunk;
		bDesiredDirty = true;
		StreamRefreshTimer = 0.0f;
	}
	// Stage 5.7 OPT-WORLD: collision-wanted depends on the focus chunk and the predictive lead chunk
	// (IsCollisionWantedForCoord); re-arm ScheduleJobs() only when either actually changed.
	const FIntVector LeadChunkNow = FloorDivChunk(StreamFocusCm + LeadOffsetCm, ChunkExtentCm);
	if (LeadChunkNow != LastScheduleLeadChunk || StreamFocusChunk != LastScheduleFocusChunk)
	{
		LastScheduleLeadChunk = LeadChunkNow;
		LastScheduleFocusChunk = StreamFocusChunk;
		bScheduleDirty = true;
	}
}

bool UExoChunkSubsystem::IsStreamMoving() const
{
	const UWorld* World = GetWorld();
	const double Now = World ? World->GetTimeSeconds() : 0.0;
	return (Now - LastFocusMoveTime) < 0.75 || SmoothedFocusVelocity.Size2D() > 100.0;
}

FVector UExoChunkSubsystem::ChunkOriginCm(const FIntVector& Coord) const
{
	return FVector(static_cast<double>(Coord.X) * ChunkExtentCm, static_cast<double>(Coord.Y) * ChunkExtentCm, static_cast<double>(Coord.Z) * ChunkExtentCm);
}

FIntVector UExoChunkSubsystem::WorldToChunkCoord(const FVector& WorldPosCm) const
{
	return FloorDivChunk(WorldPosCm, ChunkExtentCm);
}

int32 UExoChunkSubsystem::ComputeLODForChunkDistance(float ChunkDistance) const
{
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 L0 = Settings ? FMath::Max(1, Settings->LOD0Radius) : 1;
	const int32 L1 = Settings ? FMath::Max(L0 + 1, Settings->LOD1Radius) : 3;
	const int32 L2 = Settings ? FMath::Max(L1 + 1, Settings->LOD2Radius) : 5;
	if (ChunkDistance <= L0)
	{
		return 0;
	}
	if (ChunkDistance <= L1)
	{
		return 1;
	}
	if (ChunkDistance <= L2)
	{
		return 2;
	}
	return 3;
}

bool UExoChunkSubsystem::IsCollisionWantedForCoord(const FIntVector& Coord) const
{
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 Radius = FMath::Clamp(Settings ? Settings->CollisionRadiusChunks : 1, 0, 3);
	// Stage 5.5: collision follows the pawn's chunk AND the lead (prefetch) chunk. Without the lead column the
	// chunk at pawn+2 only became collision-wanted in the same frame the pawn crossed into the next chunk (where
	// it enters the 3x3 pawn gate as the new +1 neighbour), so the gate flickered false for 0.1-0.2 s until the
	// collision remesh finished. With the lead column the cook starts ~1-1.8 s before it can enter the gate.
	const FIntVector LeadChunk = FloorDivChunk(StreamFocusCm + LeadOffsetCm, ChunkExtentCm);
	auto Within = [Radius](const FIntVector& A, const FIntVector& B)
	{
		return FMath::Abs(A.X - B.X) <= Radius && FMath::Abs(A.Y - B.Y) <= Radius;
	};
	return Within(Coord, StreamFocusChunk) || Within(Coord, LeadChunk);
}

void UExoChunkSubsystem::RefreshDesiredChunks()
{
	DesiredChunks.Reset();
	if (!bWorldInitialized)
	{
		return;
	}

	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 ViewRadius = EffectiveViewRadius(Settings);
	const int32 SubSurfaceDepthCm = FMath::Clamp(Settings ? Settings->SubSurfaceDepthMeters : 36, 8, 96) * 100;
	const int32 MinZ = Settings ? Settings->MinChunkY : ExoWorldConst::MinChunkY;
	const int32 MaxZ = Settings ? Settings->MaxChunkY : ExoWorldConst::MaxChunkY;
	const float ViewRadiusSq = (ViewRadius + 0.35f) * (ViewRadius + 0.35f);

	// Unreal world: X/Y are horizontal, Z is up. Layers are selected along Z per column.
	// Stage 4 (Agent LF): the desired XY disc is centred on the predicted (lead) streaming focus so
	// chunks ahead of the walking pawn are pre-warmed before the pawn crosses the boundary; the Z
	// window / 3x3x2 pawn gate / collision radius remain anchored to the actual focus chunk.
	const FIntVector Focus = StreamFocusChunk;
	const FIntVector ViewCenter = FloorDivChunk(StreamFocusCm + LeadOffsetCm, ChunkExtentCm);
	for (int32 dy = -ViewRadius; dy <= ViewRadius; ++dy)
	{
		for (int32 dx = -ViewRadius; dx <= ViewRadius; ++dx)
		{
			const float DistSq = static_cast<float>(dx * dx + dy * dy);
			if (DistSq > ViewRadiusSq)
			{
				continue;
			}

			const int32 CX = ViewCenter.X + dx;
			const int32 CY = ViewCenter.Y + dy;
			const float CenterX = (static_cast<float>(CX) + 0.5f) * ChunkExtentCm;
			const float CenterY = (static_cast<float>(CY) + 0.5f) * ChunkExtentCm;
			const float HeightCm = Generator.GetHeightCm(CenterX, CenterY);

			int32 ZBottom = FMath::FloorToInt((HeightCm - static_cast<float>(SubSurfaceDepthCm)) / ChunkExtentCm);
			int32 ZTop = FMath::FloorToInt((HeightCm + 700.0f) / ChunkExtentCm);

			// Water surfaces (deep lakes, rivers) can sit far above the natural terrain height of a column
			// (the carve happens in the chunk SDF, not in GetHeightCm), and lake beds can sit below it. Without
			// taking hydrology into account the chunk containing the water surface is never "desired", so a
			// player swimming there fails IsAreaReadyForPawn() forever ("Generating world..." freeze far from spawn).
			if (WorldSeed != 0)
			{
				const float HalfExtent = static_cast<float>(ChunkExtentCm) * 0.5f;
				// Sample the column centre and the four corners so channels/lakes crossing a column edge are covered.
				const float SampleX[5] = { CenterX, CenterX - HalfExtent, CenterX + HalfExtent, CenterX - HalfExtent, CenterX + HalfExtent };
				const float SampleY[5] = { CenterY, CenterY - HalfExtent, CenterY - HalfExtent, CenterY + HalfExtent, CenterY + HalfExtent };
				for (int32 S = 0; S < 5; ++S)
				{
					const FExoHydroSample HS = ExoHydrology::SampleColumn(WorldSeed, SampleX[S], SampleY[S]);
					if (HS.Type == EExoWaterBody::None)
					{
						continue;
					}
					ZTop = FMath::Max(ZTop, FMath::FloorToInt((HS.SurfaceZcm + 700.0f) / ChunkExtentCm));
					ZBottom = FMath::Min(ZBottom, FMath::FloorToInt((HS.BedZcm - 400.0f) / ChunkExtentCm));
				}
			}

			// The 3x3x2 chunk neighbourhood that gates the pawn (IsAreaReadyForPawn) must ALWAYS be desired around
			// the streaming focus, even on cliffs, overhangs or deep lakes where a neighbouring column's natural
			// height (and therefore its own Z window) differs strongly from the focus column.
			// Stage 5.5: the forced column ring is widened to +-2 chunks around the focus so the column that is
			// about to enter the 3x3 pawn gate after the next border crossing already has the pawn's Z layers
			// loaded before the crossing (otherwise walking over a slope/cliff left the gate missing a fresh
			// chunk layer and froze the pawn for 0.2-0.5 s at the border).
			if (FMath::Abs(CX - Focus.X) <= 2 && FMath::Abs(CY - Focus.Y) <= 2)
			{
				ZTop = FMath::Max(ZTop, Focus.Z + 1);
				ZBottom = FMath::Min(ZBottom, Focus.Z - 2);
			}

			ZBottom = FMath::Clamp(ZBottom, MinZ, MaxZ);
			ZTop = FMath::Clamp(ZTop, MinZ, MaxZ);
			if (ZTop < ZBottom)
			{
				ZTop = ZBottom;
			}

			// LOD follows the ring around the view centre so pre-warmed leading chunks keep the same
			// LOD when the pawn crosses into them (no remesh at the boundary).
			const int32 Chebyshev = FMath::Max(FMath::Abs(dx), FMath::Abs(dy));
			const int32 LOD = ComputeLODForChunkDistance(Chebyshev);
			const int32 RelX = CX - Focus.X;
			const int32 RelY = CY - Focus.Y;
			const float FocusDistSq = static_cast<float>(RelX * RelX + RelY * RelY);

			for (int32 CZ = ZBottom; CZ <= ZTop; ++CZ)
			{
				FDesiredChunk Desired;
				Desired.LOD = LOD;
				const int32 DZ = CZ - Focus.Z;
				// Horizontal distance dominates; vertical layers below/above follow closely.
				Desired.Priority = FMath::Sqrt(FocusDistSq) + 0.35f * FMath::Abs(DZ) + ((CZ < Focus.Z - 1 || CZ > Focus.Z + 1) ? 0.5f : 0.0f);
				DesiredChunks.Add(FExoChunkKey::Pack(FIntVector(CX, CY, CZ)), Desired);
			}
		}
	}

	bDesiredDirty = false;
	// Stage 5.7 OPT-WORLD: the desired set was rebuilt -> let ScheduleJobs() run once more.
	bScheduleDirty = true;
	DesiredFocusChunk = Focus;
	DesiredViewCenterChunk = ViewCenter;
	RemoveUndesiredChunks();
}

void UExoChunkSubsystem::RemoveUndesiredChunks()
{
	// Stage 4 (Agent LF) hitch fix: do not destroy/unload all out-of-range chunks in the same frame
	// as the focus change. Queue them and unload a bounded number per frame in PumpPendingRemovals().
	for (const auto& Pair : Records)
	{
		if (!DesiredChunks.Contains(Pair.Key))
		{
			PendingRemoveKeys.Add(Pair.Key);
		}
	}
	for (auto It = PendingRemoveKeys.CreateIterator(); It; ++It)
	{
		if (DesiredChunks.Contains(*It))
		{
			It.RemoveCurrent(); // became desired again (e.g. direction change)
		}
	}
}

int32 UExoChunkSubsystem::PumpPendingRemovals(int32 Budget)
{
	if (PendingRemoveKeys.Num() == 0 || Budget <= 0)
	{
		return 0;
	}
	UVegetationSubsystem* Veg = GetWorld() ? GetWorld()->GetSubsystem<UVegetationSubsystem>() : nullptr;
	UExoWaterSubsystem* Water = GetWorld() ? GetWorld()->GetSubsystem<UExoWaterSubsystem>() : nullptr;
	const bool bWaterReady = Water && Water->IsWorldInitialized();
	int32 Removed = 0;
	TArray<int64> Candidates = PendingRemoveKeys.Array();
	for (int64 Key : Candidates)
	{
		if (Removed >= Budget)
		{
			break;
		}
		if (DesiredChunks.Contains(Key))
		{
			PendingRemoveKeys.Remove(Key);
			continue;
		}
		if (Records.Contains(Key))
		{
			const double RemoveStart = FPlatformTime::Seconds();
			FIntVector RemovedCoord(0, 0, 0);
			if (TSharedPtr<FChunkRecord>* RecordPtr = Records.Find(Key))
			{
				if ((*RecordPtr).IsValid())
				{
					RemovedCoord = (*RecordPtr)->Coord;
					if ((*RecordPtr)->bVegLoaded && Veg)
					{
						Veg->OnChunkUnloading((*RecordPtr)->Coord);
					}
					// Stage 3: water drops its active cells/regions for the unloaded chunk (deltas persist).
					if (bWaterReady)
					{
						Water->OnChunkUnloading((*RecordPtr)->Coord);
					}
				}
			}
			if (TObjectPtr<AExoChunkActor>* ActorPtr = ChunkActors.Find(Key))
			{
				if (AExoChunkActor* Actor = ActorPtr->Get())
				{
					Actor->Destroy();
				}
				ChunkActors.Remove(Key);
			}
			Records.Remove(Key);
			++RecordsRevision;
			bScheduleDirty = true;
			if (ExoStreamLogEnabled())
			{
				const double RemoveMs = (FPlatformTime::Seconds() - RemoveStart) * 1000.0;
				if (RemoveMs >= 1.0)
				{
					UE_LOG(LogExoWorld, Log, TEXT("ExoStreamRemove: t=%.3f coord=(%d,%d,%d) removeMs=%.2f pendingRemove=%d loaded=%d"),
						GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, RemovedCoord.X, RemovedCoord.Y, RemovedCoord.Z, RemoveMs, PendingRemoveKeys.Num(), Records.Num());
				}
			}
			++Removed;
		}
		PendingRemoveKeys.Remove(Key);
	}
	return Removed;
}

TArray<FExoDigOp> UExoChunkSubsystem::CollectOpsForChunk(const FIntVector& Coord) const
{
	TArray<FExoDigOp> Result;
	const int64 Key = FExoChunkKey::Pack(Coord);

	if (bAuthoritative && Persistence.IsOpen())
	{
		Persistence.LoadChunkOps(Coord, Result);
	}
	if (const TArray<FExoDigOp>* Overlay = OverlayOps.Find(Key))
	{
		Result.Append(*Overlay);
	}
	return Result;
}

FExoChunkJobSpec UExoChunkSubsystem::MakeGenerationSpec(const FIntVector& Coord, int32 LOD, int32 Serial) const
{
	FExoChunkJobSpec Spec;
	Spec.Coord = Coord;
	Spec.LOD = LOD;
	Spec.Serial = Serial;
	Spec.Cells = ChunkCells;
	Spec.VoxelSizeCm = VoxelSizeCm;
	Spec.bGeneration = true;
	Spec.Ops = CollectOpsForChunk(Coord);
	Spec.Snapshot = nullptr;
	Spec.Generator = const_cast<FExoWorldGenerator*>(&Generator);
	if (const UWorld* World = GetWorld())
	{
		if (const UVegetationSubsystem* Veg = World->GetSubsystem<UVegetationSubsystem>())
		{
			if (Veg->IsWorldInitialized())
			{
				Spec.bGenerateVegetation = true;
				Spec.VegParams = Veg->GetGenerationParams();
			}
		}
	}
	return Spec;
}

void UExoChunkSubsystem::ScheduleJobs()
{
	if (!bWorldInitialized)
	{
		return;
	}

	// Stage 5.7 OPT-WORLD: O(records + desired) scan; only run when the streaming state actually changed
	// (job slot freed, record applied/removed, desired set rebuilt, focus/lead chunk changed).
	if (!bScheduleDirty)
	{
		return;
	}
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 MaxJobs = FMath::Clamp(Settings ? Settings->MaxChunkBuildJobs : 3, 1, 8);
	if (Jobs.Num() >= MaxJobs)
	{
		return;
	}
	bScheduleDirty = false;

	// 1) LOD remesh / collision-enable jobs for already loaded chunks, NEAREST FIRST. Stage 5.5: sorting by
	// priority matters because a chunk at the edge of the collision radius (the column about to enter the pawn
	// gate) must get its collision remesh before far chunks compete for the limited job slots.
	{
		struct FRemeshCandidate
		{
			int64 Key = 0;
			float Priority = 0.0f;
			bool bNeedLOD = false;
		};
		TArray<FRemeshCandidate> RemeshCandidates;
		for (auto& Pair : Records)
		{
			const int64 Key = Pair.Key;
			FChunkRecord& Record = *Pair.Value;
			const FDesiredChunk* Desired = DesiredChunks.Find(Key);
			if (!Desired || ActiveJobKeys.Contains(Key) || !Record.Data.IsValid())
			{
				continue;
			}
			const bool bWantsCollision = IsCollisionWantedForCoord(Record.Coord);
			// Stage 5.5: collision is sticky (a cooked chunk keeps its collision body until it unloads) and chunks
			// only ever gain collision when they approach the player; leaving the collision radius no longer
			// triggers a remesh / re-cook. Remesh when the LOD changes or collision is wanted but not yet applied.
			const bool bNeedsCollision = bWantsCollision && !Record.bCollisionApplied;
			const bool bNeedLOD = Record.LOD != Desired->LOD;
			if (!bNeedLOD && !bNeedsCollision)
			{
				continue;
			}
			FRemeshCandidate C;
			C.Key = Key;
			C.Priority = Desired->Priority + (bNeedLOD ? 0.0f : 0.05f);
			C.bNeedLOD = bNeedLOD;
			RemeshCandidates.Add(C);
		}
		RemeshCandidates.Sort([](const FRemeshCandidate& A, const FRemeshCandidate& B)
		{
			if (A.Priority != B.Priority)
			{
				return A.Priority < B.Priority;
			}
			return A.Key < B.Key;
		});
		for (const FRemeshCandidate& Candidate : RemeshCandidates)
		{
			if (Jobs.Num() >= MaxJobs)
			{
				break;
			}
			const int64 Key = Candidate.Key;
			FChunkRecord& Record = *Records.FindChecked(Key);
			FExoChunkJobSpec Spec;
			Spec.Coord = Record.Coord;
			Spec.LOD = DesiredChunks.FindChecked(Key).LOD;
			Spec.Serial = Record.Serial;
			Spec.Cells = ChunkCells;
			Spec.VoxelSizeCm = VoxelSizeCm;
			Spec.bGeneration = false;
			Spec.Snapshot = MakeShared<FExoChunkData>(*Record.Data);
			if (ExoStreamLogEnabled() && !Candidate.bNeedLOD)
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoStreamRemeshJob: t=%.3f coord=(%d,%d,%d) collision-enable priority=%.2f (jobs=%d)"),
					GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Record.Coord.X, Record.Coord.Y, Record.Coord.Z, Candidate.Priority, Jobs.Num());
			}
			ActiveJobKeys.Add(Key);
			ActiveJobOpCount.Add(Key, -1);
			Jobs.Add(TSharedPtr<FExoBuildJobHandle>(FExoBuildJobHandle::Launch(Spec)));
		}
	}

	if (Jobs.Num() >= MaxJobs)
	{
		return;
	}

	// 2) Generation jobs for missing chunks, nearest first.
	struct FCandidate
	{
		int64 Key;
		FIntVector Coord;
		int32 LOD;
		float Priority;
	};
	TArray<FCandidate> Candidates;
	Candidates.Reserve(DesiredChunks.Num());
	for (const auto& Pair : DesiredChunks)
	{
		const int64 Key = Pair.Key;
		if (Records.Contains(Key) || ActiveJobKeys.Contains(Key))
		{
			continue;
		}
		Candidates.Add({ Key, FExoChunkKey::Unpack(Key), Pair.Value.LOD, Pair.Value.Priority });
	}
	Candidates.Sort([](const FCandidate& A, const FCandidate& B)
	{
		if (A.Priority != B.Priority)
		{
			return A.Priority < B.Priority;
		}
		return A.Key < B.Key;
	});

	for (const FCandidate& Candidate : Candidates)
	{
		if (Jobs.Num() >= MaxJobs)
		{
			break;
		}
		FExoChunkJobSpec Spec = MakeGenerationSpec(Candidate.Coord, Candidate.LOD, SerialCounter++);
		ActiveJobKeys.Add(Candidate.Key);
		ActiveJobOpCount.Add(Candidate.Key, Spec.Ops.Num());
		Jobs.Add(TSharedPtr<FExoBuildJobHandle>(FExoBuildJobHandle::Launch(Spec)));
	}
}

void UExoChunkSubsystem::PollJobs()
{
	if (Jobs.Num() == 0)
	{
		return;
	}

	for (int32 i = Jobs.Num() - 1; i >= 0; --i)
	{
		TSharedPtr<FExoBuildJobHandle>& Handle = Jobs[i];
		if (!Handle.IsValid() || !Handle->IsDone())
		{
			continue;
		}

		FExoChunkJobResult Result = Handle->TakeResult();
		const int64 Key = FExoChunkKey::Pack(Result.Coord);
		const int32 ExpectedOps = ActiveJobOpCount.Contains(Key) ? ActiveJobOpCount[Key] : -1;
		Jobs.RemoveAtSwap(i);
		bScheduleDirty = true; // Stage 5.7 OPT-WORLD: a job slot just freed up.

		if (!Result.bSuccess || !bWorldInitialized)
		{
			ActiveJobKeys.Remove(Key);
			ActiveJobOpCount.Remove(Key);
			continue;
		}

		// Stage 4 (Agent LF) hitch fix: do not apply finished chunks inside PollJobs. Queue the result
		// and let PumpPendingApplies() apply at most 1 heavy chunk per frame while the player moves
		// (MaxChunkApplyPerTick when idle). ActiveJobKeys stays set until the result is applied or
		// discarded, so ScheduleJobs never launches a duplicate job for a queued chunk.
		FPendingApply Pending;
		Pending.Result = MoveTemp(Result);
		Pending.ExpectedOps = ExpectedOps;
		Pending.bGeneration = Pending.Result.bGeneration;
		PendingApplies.Add(MoveTemp(Pending));
	}
}

bool UExoChunkSubsystem::IsPendingApplyValid(const FPendingApply& Pending, bool& bOutGeneration) const
{
	const FExoChunkJobResult& Result = Pending.Result;
	bOutGeneration = Pending.bGeneration;
	const int64 Key = FExoChunkKey::Pack(Result.Coord);
	const FDesiredChunk* Desired = DesiredChunks.Find(Key);
	if (!Desired || Desired->LOD != Result.LOD)
	{
		return false;
	}
	if (Pending.bGeneration)
	{
		// A record may have been primed synchronously while the job was in flight, or new edits
		// may have arrived after the job captured its op list. Both make the result stale.
		if (Records.Contains(Key))
		{
			return false;
		}
		const int32 CurrentOps = CollectOpsForChunk(Result.Coord).Num();
		if (Pending.ExpectedOps >= 0 && CurrentOps != Pending.ExpectedOps)
		{
			return false;
		}
		return true;
	}
	const TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
	if (!Found || !Found->IsValid() || (*Found)->Serial != Result.Serial)
	{
		return false;
	}
	return true;
}

void UExoChunkSubsystem::ReleasePendingJobKey(int64 Key)
{
	ActiveJobKeys.Remove(Key);
	ActiveJobOpCount.Remove(Key);
	bScheduleDirty = true; // Stage 5.7 OPT-WORLD: the chunk can be scheduled again.
}

int32 UExoChunkSubsystem::PumpPendingApplies(int32 Budget, double MaxSeconds)
{
	if (PendingApplies.Num() == 0 || Budget <= 0)
	{
		return 0;
	}
	const double PumpStart = FPlatformTime::Seconds();
	int32 Applied = 0;
	// Reject stale results first and release their job keys.
	for (int32 Index = PendingApplies.Num() - 1; Index >= 0; --Index)
	{
		bool bGeneration = false;
		if (!IsPendingApplyValid(PendingApplies[Index], bGeneration))
		{
			ReleasePendingJobKey(FExoChunkKey::Pack(PendingApplies[Index].Result.Coord));
			PendingApplies.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}
	while (Applied < Budget && PendingApplies.Num() > 0)
	{
		// Stage 5.5: time-slice the burst: always allow the first apply, further applies only while the pump
		// stays inside MaxSeconds (keeps a ring-shift burst of far chunks from adding up to a frame spike).
		if (Applied > 0 && (FPlatformTime::Seconds() - PumpStart) > MaxSeconds)
		{
			break;
		}
		// Pick the most important valid result: nearest to the actual focus chunk (collision remeshes
		// and the pawn's own column naturally come first).
		int32 BestIndex = 0;
		float BestPriority = FLT_MAX;
		for (int32 Index = 0; Index < PendingApplies.Num(); ++Index)
		{
			const int64 Key = FExoChunkKey::Pack(PendingApplies[Index].Result.Coord);
			float Priority = 1000.0f;
			if (const FDesiredChunk* Desired = DesiredChunks.Find(Key))
			{
				Priority = Desired->Priority;
			}
			if (PendingApplies[Index].bGeneration)
			{
				Priority += 0.01f; // existing chunks (remesh/collision) slightly ahead of new chunks
			}
			if (Priority < BestPriority)
			{
				BestPriority = Priority;
				BestIndex = Index;
			}
		}
		FPendingApply Pending = MoveTemp(PendingApplies[BestIndex]);
		PendingApplies.RemoveAtSwap(BestIndex, EAllowShrinking::No);
		const int64 Key = FExoChunkKey::Pack(Pending.Result.Coord);
		bool bGeneration = false;
		if (!IsPendingApplyValid(Pending, bGeneration))
		{
			ReleasePendingJobKey(Key);
			continue;
		}
		if (Pending.bGeneration)
		{
			TSharedPtr<FChunkRecord> Record = MakeShared<FChunkRecord>();
			Record->Coord = Pending.Result.Coord;
			Record->LOD = Pending.Result.LOD;
			Record->Serial = Pending.Result.Serial;
			Record->Data = Pending.Result.Data;
			Record->VegData = Pending.Result.VegData;
			Record->bVegLoaded = false;
			Record->bReady = false;
			Records.Add(Key, Record);
			++RecordsRevision;
		}
		ApplyJobResult(Pending.Result);
		ReleasePendingJobKey(Key);
		++Applied;
	}
	return Applied;
}

void UExoChunkSubsystem::ApplyJobResult(const FExoChunkJobResult& Result)
{
	const int64 Key = FExoChunkKey::Pack(Result.Coord);
	TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
	if (!Found || !Found->IsValid() || !Result.Data.IsValid() || !Result.Mesh.IsValid())
	{
		return;
	}
	FChunkRecord& Record = **Found;
	// Collision radius is independent of render LOD: only the chunks around the player are cooked.
	// Stage 5.5: collision is sticky once applied (keeps its body until the chunk unloads) so walking away never
	// triggers a re-cook or render rebuild; chunks only gain collision as they approach the player.
	const bool bCollision = IsCollisionWantedForCoord(Result.Coord) || Record.bCollisionApplied;

	AExoChunkActor* Actor = nullptr;
	if (TObjectPtr<AExoChunkActor>* Existing = ChunkActors.Find(Key))
	{
		Actor = Existing->Get();
	}
	if (!Actor)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Actor = GetWorld()->SpawnActor<AExoChunkActor>(AExoChunkActor::StaticClass(), ChunkOriginCm(Result.Coord), FRotator::ZeroRotator, Params);
		if (!Actor)
		{
			UE_LOG(LogExoVoxel, Error, TEXT("Failed to spawn chunk actor at (%d,%d,%d)"), Result.Coord.X, Result.Coord.Y, Result.Coord.Z);
			return;
		}
		Actor->SetupChunk(Result.Coord, ChunkOriginCm(Result.Coord), ChunkExtentCm, Result.LOD);
		ChunkActors.Add(Key, Actor);
	}

	// Stage 5.5: a remesh result for an unchanged chunk that only turns collision on (chunk entered the collision
	// radius) does not need to re-upload the render geometry: flip the collision flag / cook collision only.
	UExoChunkMeshComponent* ChunkMesh = Actor->GetChunkMesh();
	const bool bSameGeometry = Record.bReady && Record.LOD == Result.LOD && Record.Serial == Result.Serial
		&& ChunkMesh != nullptr && ChunkMesh->HasRenderMesh() && Record.Triangles == Result.Mesh->NumTriangles;
	const bool bCollisionOnly = bSameGeometry && bCollision && !Record.bCollisionApplied;

	Record.Data = Result.Data;
	Record.LOD = Result.LOD;
	const bool bWasCollisionOnly = bCollisionOnly;
	Record.CollisionCookStartReal = FPlatformTime::Seconds();

	int32 bAppliedAsyncCooking = 0;
	const double ApplyStart = FPlatformTime::Seconds();
	if (bWasCollisionOnly)
	{
		ChunkMesh->EnableCollisionOnly();
		Actor->NotifyCollisionEnabled(true);
		Record.bReady = true;
		Record.bCollisionApplied = true;
		Record.bHasCollision = true;
		Record.bCollisionCooking = ChunkMesh->IsAsyncCollisionPending();
		Record.bCollisionReady = !Record.bCollisionCooking;
		if (Record.bCollisionCooking)
		{
			PendingCollisionKeys.AddUnique(Key);
			bAppliedAsyncCooking = 1;
		}
		Record.Triangles = Result.Mesh->NumTriangles;
		Record.LastBuildMs = static_cast<float>(Result.MeshMs);
	}
	else
	{
		Actor->ApplyMeshData(*Result.Mesh, RenderMaterialPtrs, bCollision);
		Record.bReady = true;
		Record.bCollisionApplied = bCollision;
		Record.bHasCollision = bCollision && !Result.Mesh->IsEmpty();
		Record.bCollisionCooking = bCollision && ChunkMesh != nullptr && ChunkMesh->IsAsyncCollisionPending();
		Record.bCollisionReady = !Record.bCollisionCooking;
		if (Record.bCollisionCooking)
		{
			PendingCollisionKeys.AddUnique(Key);
			bAppliedAsyncCooking = 1;
		}
		Record.Triangles = Result.Mesh->NumTriangles;
		Record.LastBuildMs = static_cast<float>(Result.MeshMs);
	}
	const double AfterMesh = FPlatformTime::Seconds();

	// Stage 2: build visuals for the chunk's deterministic vegetation once its terrain chunk actor
	// and collision state exist. Subsequent remesh results keep the same vegetation data.
	if (!Record.bVegLoaded && Record.VegData.IsValid())
	{
		if (UVegetationSubsystem* Veg = GetWorld() ? GetWorld()->GetSubsystem<UVegetationSubsystem>() : nullptr)
		{
			if (Veg->IsWorldInitialized())
			{
				Veg->OnChunkReady(Result.Coord, Record.VegData);
				Record.bVegLoaded = true;
			}
		}
	}
	const double AfterVeg = FPlatformTime::Seconds();

	// Stage 3: tell the water subsystem once per applied chunk (independent of vegetation data).
	// Water only re-reads solids/baseline for its active cells in this chunk; no world-wide pass.
	NotifyWaterReadyForChunk(Record);
	const double AfterWater = FPlatformTime::Seconds();

	const double ApplyMs = (AfterWater - ApplyStart) * 1000.0;
	if (ExoStreamLogEnabled() && ApplyMs >= 1.5)
	{
		const UWorld* World = GetWorld();
		const FVector ChunkCenter = ChunkOriginCm(Result.Coord) + FVector(ChunkExtentCm * 0.5);
		const double DistM = FVector::Dist2D(ChunkCenter, StreamFocusCm) / 100.0;
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamApply: t=%.3f coord=(%d,%d,%d) LOD=%d gen=%d dist=%.0fm col=%d colOnly=%d asyncCook=%d tris=%d | job gen=%.1f mesh=%.1f veg=%.1f ms | apply=%.2fms (mesh=%.2f veg=%.2f water=%.2f) | jobs=%d pendingApply=%d pendingRemove=%d loaded=%d"),
			World ? World->GetTimeSeconds() : 0.0, Result.Coord.X, Result.Coord.Y, Result.Coord.Z, Result.LOD, Result.bGeneration ? 1 : 0, DistM,
			bCollision ? 1 : 0, bWasCollisionOnly ? 1 : 0, bAppliedAsyncCooking, Result.Mesh->NumTriangles, Result.GenMs, Result.MeshMs, Result.VegMs,
			(AfterWater - ApplyStart) * 1000.0, (AfterMesh - ApplyStart) * 1000.0, (AfterVeg - AfterMesh) * 1000.0, (AfterWater - AfterVeg) * 1000.0,
			Jobs.Num(), PendingApplies.Num(), PendingRemoveKeys.Num(), Records.Num());
	}
	if (ExoStreamLogEnabled() && bWasCollisionOnly)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamColOnly: t=%.3f coord=(%d,%d,%d) apply=%.2fms async=%d pendingCooks=%d"),
			GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Result.Coord.X, Result.Coord.Y, Result.Coord.Z, (AfterMesh - ApplyStart) * 1000.0,
			Record.bCollisionCooking ? 1 : 0, PendingCollisionKeys.Num());
	}

	bScheduleDirty = true; // Stage 5.7 OPT-WORLD: record LOD / collision flags changed -> re-evaluate remesh + generation work.
	LastMeshMs = Result.MeshMs;
	LastWetnessMs = Result.WetnessMs;
	LastWetnessVertices = Result.WetnessVertices;
	TotalMeshMs += Result.MeshMs;
	++MeshSamples;
	if (Result.bGeneration)
	{
		LastGenMs = Result.GenMs;
		TotalGenMs += Result.GenMs;
		++GenSamples;
	}
}

void UExoChunkSubsystem::PollPendingCollisionCooks()
{
	for (int32 i = PendingCollisionKeys.Num() - 1; i >= 0; --i)
	{
		const int64 Key = PendingCollisionKeys[i];
		const TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
		if (!Found || !Found->IsValid())
		{
			PendingCollisionKeys.RemoveAtSwap(i, 1, EAllowShrinking::No);
			continue;
		}
		FChunkRecord& Record = **Found;
		TObjectPtr<AExoChunkActor>* ActorPtr = ChunkActors.Find(Key);
		AExoChunkActor* Actor = ActorPtr ? ActorPtr->Get() : nullptr;
		UExoChunkMeshComponent* ChunkMesh = Actor ? Actor->GetChunkMesh() : nullptr;
		if (!ChunkMesh)
		{
			Record.bCollisionCooking = false;
			Record.bCollisionReady = true;
			PendingCollisionKeys.RemoveAtSwap(i, 1, EAllowShrinking::No);
			continue;
		}
		bool bTimedOut = false;
		if (ChunkMesh->PollAsyncCollision(bTimedOut))
		{
			Record.bCollisionCooking = false;
			Record.bCollisionReady = true;
			PendingCollisionKeys.RemoveAtSwap(i, 1, EAllowShrinking::No);
			if (ExoStreamLogEnabled())
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoStreamCook: t=%.3f coord=(%d,%d,%d) done ms=%.1f timedOut=%d"),
					GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Record.Coord.X, Record.Coord.Y, Record.Coord.Z,
					(FPlatformTime::Seconds() - Record.CollisionCookStartReal) * 1000.0, bTimedOut ? 1 : 0);
			}
			if (bTimedOut)
			{
				UE_LOG(LogExoWorld, Warning, TEXT("ExoChunkSubsystem: async collision cook for chunk (%d,%d,%d) timed out; synchronous fallback used."), Record.Coord.X, Record.Coord.Y, Record.Coord.Z);
			}
		}
	}
}

void UExoChunkSubsystem::NotifyWaterReadyForChunk(FChunkRecord& Record)
{
	if (Record.bWaterNotified || !Record.bReady)
	{
		return;
	}
	UExoWaterSubsystem* Water = GetWorld() ? GetWorld()->GetSubsystem<UExoWaterSubsystem>() : nullptr;
	if (Water && Water->IsWorldInitialized())
	{
		Water->OnChunkReady(Record.Coord);
		Record.bWaterNotified = true;
	}
	else
	{
		// Water world init can lag chunk application (Manager init order / clients). Tick() flushes
		// the pending OnChunkReady calls as soon as the water subsystem reports initialised.
		bHasPendingWaterNotify = true;
	}
}

void UExoChunkSubsystem::RebuildChunkNow(FChunkRecord& Record)
{
	if (!Record.Data.IsValid() || !bWorldInitialized)
	{
		return;
	}

	const int64 Key = FExoChunkKey::Pack(Record.Coord);
	int32 LOD = Record.LOD >= 0 ? Record.LOD : 0;
	if (const FDesiredChunk* Desired = DesiredChunks.Find(Key))
	{
		LOD = Desired->LOD;
	}

	const double Start = FPlatformTime::Seconds();
	TSharedPtr<FExoMeshBuffers> Mesh = MakeShared<FExoMeshBuffers>();
	FExoMeshBuildStats Stats;
	FExoChunkMesher::Build(*Record.Data, LOD, LOD > 0, *Mesh, &Stats);

	FExoChunkJobResult Result;
	Result.Coord = Record.Coord;
	Result.LOD = LOD;
	Result.Serial = Record.Serial;
	Result.bGeneration = false;
	Result.bSuccess = true;
	Result.MeshMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	Result.Data = Record.Data;
	Result.Mesh = Mesh;

	// Invalidate background rebuilds that captured older edits.
	++Record.Serial;
	ApplyJobResult(Result);
}

void UExoChunkSubsystem::PrimeArea(const FVector& FocusCm, int32 RadiusChunks)
{
	if (!bWorldInitialized)
	{
		return;
	}

	SetStreamFocus(FocusCm);
	const int32 R = FMath::Clamp(RadiusChunks, 0, 2);
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 SubSurfaceDepthCm = FMath::Clamp(Settings ? Settings->SubSurfaceDepthMeters : 36, 8, 96) * 100;
	const int32 MinZ = Settings ? Settings->MinChunkY : ExoWorldConst::MinChunkY;
	const int32 MaxZ = Settings ? Settings->MaxChunkY : ExoWorldConst::MaxChunkY;
	const FIntVector Focus = StreamFocusChunk;

	for (int32 dy = -R; dy <= R; ++dy)
	{
		for (int32 dx = -R; dx <= R; ++dx)
		{
			const int32 CX = Focus.X + dx;
			const int32 CY = Focus.Y + dy;
			const float CenterX = (static_cast<float>(CX) + 0.5f) * ChunkExtentCm;
			const float CenterY = (static_cast<float>(CY) + 0.5f) * ChunkExtentCm;
			const float HeightCm = Generator.GetHeightCm(CenterX, CenterY);
			int32 ZBottom = FMath::Clamp(FMath::FloorToInt((HeightCm - static_cast<float>(SubSurfaceDepthCm)) / ChunkExtentCm), MinZ, MaxZ);
			int32 ZTop = FMath::Clamp(FMath::FloorToInt((HeightCm + 700.0f) / ChunkExtentCm), MinZ, MaxZ);
			if (ZTop < ZBottom)
			{
				ZTop = ZBottom;
			}
			const int32 Chebyshev = FMath::Max(FMath::Abs(dx), FMath::Abs(dy));
			const int32 LOD = ComputeLODForChunkDistance(Chebyshev);

			for (int32 CZ = ZBottom; CZ <= ZTop; ++CZ)
			{
				const FIntVector Coord(CX, CY, CZ);
				const int64 Key = FExoChunkKey::Pack(Coord);
				if (Records.Contains(Key))
				{
					continue;
				}

				FExoChunkJobSpec Spec = MakeGenerationSpec(Coord, LOD, SerialCounter++);
				FExoChunkBuildTask Task(Spec);
				Task.DoWork();
				FExoChunkJobResult Result = Task.TakeResult();
				if (!Result.bSuccess)
				{
					continue;
				}

				TSharedPtr<FChunkRecord> Record = MakeShared<FChunkRecord>();
				Record->Coord = Coord;
				Record->LOD = LOD;
				Record->Serial = Result.Serial;
				Record->Data = Result.Data;
				// Stage 2: primed chunks must carry their vegetation data too, otherwise
				// ApplyJobResult() skips OnChunkReady() and the whole 3x3 spawn area renders without
				// trees/shrubs/grass (the bug that made the spawn meadow look bare).
				Record->VegData = Result.VegData;
				Record->bVegLoaded = false;
				Records.Add(Key, Record);
				++RecordsRevision;
				ApplyJobResult(Result);
			}
		}
	}

	UE_LOG(LogExoVoxel, Log, TEXT("Primed %d nearby chunks around (%d,%d,%d) in %.1f ms (last mesh %.1f ms, UV2 wetness %.2f ms / %d verts)"),
		ChunkActors.Num(), Focus.X, Focus.Y, Focus.Z, TotalGenMs, LastMeshMs, LastWetnessMs, LastWetnessVertices);
	// PrimeArea applies chunks synchronously during InitializeAuthoritative: if the water subsystem
	// was not initialised yet, ApplyJobResult() queued the chunks; deliver them now if it is ready.
	if (bHasPendingWaterNotify)
	{
		if (UExoWaterSubsystem* Water = GetWorld() ? GetWorld()->GetSubsystem<UExoWaterSubsystem>() : nullptr)
		{
			if (Water->IsWorldInitialized())
			{
				bHasPendingWaterNotify = false;
				for (auto& Pair : Records)
				{
					if (Pair.Value.IsValid() && Pair.Value->bReady && !Pair.Value->bWaterNotified)
					{
						Water->OnChunkReady(Pair.Value->Coord);
						Pair.Value->bWaterNotified = true;
					}
				}
			}
		}
	}
	bDesiredDirty = true;
	StreamRefreshTimer = 0.0f;
}

void UExoChunkSubsystem::RefreshAllChunkCollision()
{
	if (!bWorldInitialized || !GetWorld() || !GetWorld()->HasBegunPlay())
	{
		return;
	}
	int32 Refreshed = 0;
	for (const auto& Pair : ChunkActors)
	{
		AExoChunkActor* Actor = Pair.Value.Get();
		if (Actor && Actor->HasChunkCollision() && Actor->GetChunkMesh())
		{
			Actor->GetChunkMesh()->RefreshCollision();
			++Refreshed;
		}
	}
	bCollisionSceneReady = true;
	// Diagnostic trace along the focus column: collision must now block ECC_WorldStatic.
	FHitResult ProbeHit;
	FCollisionQueryParams ProbeParams(FName(TEXT("ExoCollisionProbe")), false);
	const FVector Start = StreamFocusCm + FVector(0.0, 0.0, 150.0);
	const FVector End = StreamFocusCm - FVector(0.0, 0.0, 3000.0);
	const bool bHit = GetWorld()->LineTraceSingleByObjectType(ProbeHit, Start, End, FCollisionObjectQueryParams(ECC_WorldStatic), ProbeParams);
	const float TerrainZ = Generator.GetHeightCm(static_cast<float>(StreamFocusCm.X), static_cast<float>(StreamFocusCm.Y));
	UE_LOG(LogExoVoxel, Log, TEXT("Chunk collision refreshed: %d collidable chunks, focus probe hit=%d impactZ=%.0f (terrain %.0f) actor=%s"),
		Refreshed, bHit ? 1 : 0, ProbeHit.ImpactPoint.Z, TerrainZ, ProbeHit.GetActor() ? *ProbeHit.GetActor()->GetName() : TEXT("none"));
}

void UExoChunkSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	if (!bWorldInitialized)
	{
		return;
	}

	const double TickStart = FPlatformTime::Seconds();
	const double FrameGapMs = LastTickRealSeconds > 0.0 ? (TickStart - LastTickRealSeconds) * 1000.0 : 0.0;
	LastTickRealSeconds = TickStart;

	StreamRefreshTimer -= DeltaTime;
	if (bDesiredDirty || StreamRefreshTimer <= 0.0f)
	{
		const FIntVector ViewCenterNow = FloorDivChunk(StreamFocusCm + LeadOffsetCm, ChunkExtentCm);
		if (bDesiredDirty || StreamFocusChunk != DesiredFocusChunk || ViewCenterNow != DesiredViewCenterChunk)
		{
			RefreshDesiredChunks();
		}
		StreamRefreshTimer = 0.15f;
	}
	const double AfterRefresh = FPlatformTime::Seconds();

	PollJobs();
	const double AfterPoll = FPlatformTime::Seconds();

	// Stage 4 (Agent LF) hitch fix: heavy chunk work is budgeted per frame.
	//  - while the player is moving: at most ONE heavy operation (apply or unload) per frame;
	//  - when idle: up to MaxChunkApplyPerTick (default 2) per frame.
	// This spreads chunk mesh uploads / collision cooks / vegetation builds across frames instead of
	// bursting them in the frame the pawn crosses a chunk boundary.
	const UExoWorldSettings* StreamSettings = UExoWorldSettings::Get();
	const int32 IdleBudget = FMath::Clamp(StreamSettings ? StreamSettings->MaxChunkApplyPerTick : 2, 1, 4);
	// Stage 5.5: while moving apply/remove up to 2 chunks per frame, time-sliced to ~2.5 ms (always at least one).
	// With asynchronous collision cooking the apply cost is the render-section upload only, so far-chunk bursts
	// drain quickly without adding up to a frame spike.
	const bool bMoving = IsStreamMoving();
	const int32 HeavyBudget = bMoving ? 2 : IdleBudget;
	const double ApplyTimeBudget = bMoving ? 0.0025 : 0.006;
	const int32 RemovedNow = PumpPendingRemovals(HeavyBudget);
	const double AfterRemove = FPlatformTime::Seconds();
	const double ApplySecondsBudget = FMath::Max(0.0, ApplyTimeBudget - (AfterRemove - AfterPoll));
	const int32 AppliedNow = PumpPendingApplies(FMath::Max(0, HeavyBudget - RemovedNow), ApplySecondsBudget);
	PollPendingCollisionCooks();
	const double AfterApply = FPlatformTime::Seconds();

	ScheduleJobs();
	const double AfterSchedule = FPlatformTime::Seconds();

	TickStreamDiagnostics(TickStart, FrameGapMs, (AfterRefresh - TickStart) * 1000.0, (AfterPoll - AfterRefresh) * 1000.0,
		(AfterRemove - AfterPoll) * 1000.0, (AfterApply - AfterRemove) * 1000.0, (AfterSchedule - AfterApply) * 1000.0, AppliedNow, RemovedNow);

	// Stage 3: deliver OnChunkReady to the water subsystem for chunks applied before its world was
	// initialised (e.g. PrimeArea runs before Agent A7's water init, or clients initialising late).
	if (bHasPendingWaterNotify)
	{
		if (UExoWaterSubsystem* Water = GetWorld() ? GetWorld()->GetSubsystem<UExoWaterSubsystem>() : nullptr)
		{
			if (Water->IsWorldInitialized())
			{
				bHasPendingWaterNotify = false;
				for (auto& Pair : Records)
				{
					if (Pair.Value.IsValid() && Pair.Value->bReady && !Pair.Value->bWaterNotified)
					{
						Water->OnChunkReady(Pair.Value->Coord);
						Pair.Value->bWaterNotified = true;
					}
				}
			}
		}
	}
}

void UExoChunkSubsystem::TickStreamDiagnostics(double TickStartSeconds, double FrameGapMs, double RefreshMs, double PollMs, double RemoveMs, double ApplyMs, double ScheduleMs, int32 Applied, int32 Removed)
{
	const double EndReal = FPlatformTime::Seconds();
	const double TotalMs = (EndReal - TickStartSeconds) * 1000.0;
	LastStreamTickMs = TotalMs;
	PeakStreamTickMs = FMath::Max(PeakStreamTickMs, TotalMs);
	LastFrameApplied = Applied;
	LastFrameRemoved = Removed;
	const UWorld* World = GetWorld();
	const double Now = World ? World->GetTimeSeconds() : 0.0;
	if (!ExoStreamLogEnabled())
	{
		return;
	}

	float PawnSpeed = -1.0f;
	if (const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr)
	{
		if (const APawn* Pawn = PC->GetPawn())
		{
			PawnSpeed = Pawn->GetVelocity().Size2D();
		}
	}
	int32 GrowingVeg = 0;
	int32 GrowingTrees = 0;
	int32 GrowingRocks = 0;
	if (World)
	{
		if (const UVegetationSubsystem* Veg = World->GetSubsystem<UVegetationSubsystem>())
		{
			GrowingVeg = Veg->GetGrowingInstanceCount();
		}
		if (const UExoTreeSubsystem* Trees = World->GetSubsystem<UExoTreeSubsystem>())
		{
			GrowingTrees = Trees->GetGrowingInstanceCount();
		}
		if (const UExoLooseRockSubsystem* Rocks = World->GetSubsystem<UExoLooseRockSubsystem>())
		{
			GrowingRocks = Rocks->GetGrowingInstanceCount();
		}
	}

	// Open a fresh per-session CSV (Saved/Profiling/ExoStreamLog.csv): one row per game frame.
	if (StreamCsvOpenReal < 0.0)
	{
		StreamCsvOpenReal = EndReal;
		StreamCsvWindowStartReal = EndReal;
		const FString Dir = FPaths::ProjectSavedDir() / TEXT("Profiling");
		IFileManager::Get().MakeDirectory(*Dir, true);
		StreamCsvPath = Dir / TEXT("ExoStreamLog.csv");
		IFileManager::Get().Delete(*StreamCsvPath, false, true, true);
		StreamCsvBuffer.Reset();
		StreamCsvBuffer += TEXT("worldTime,frameMs,streamTickMs,refreshMs,pollMs,removeMs,applyMs,schedMs,applied,removed,pendingApply,pendingRemove,jobs,moving,gateReady,loaded,desired,pawnSpeed,focusX,focusY,focusZ,chunkX,chunkY,chunkZ,leadX,leadY,growingVeg,growingTrees,growingRocks,streamSlowTicks\n");
		StreamCsvFrames = 0;
	}
	StreamCsvBuffer += FString::Printf(TEXT("%.3f,%.2f,%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%.0f,%.0f,%d,%d,%d,%d\n"),
		Now, FrameGapMs, TotalMs, RefreshMs, PollMs, RemoveMs, ApplyMs, ScheduleMs, Applied, Removed, PendingApplies.Num(), PendingRemoveKeys.Num(), Jobs.Num(),
		IsStreamMoving() ? 1 : 0, bGateWasReady ? 1 : 0, Records.Num(), DesiredChunks.Num(), PawnSpeed, StreamFocusCm.X, StreamFocusCm.Y, StreamFocusCm.Z,
		StreamFocusChunk.X, StreamFocusChunk.Y, StreamFocusChunk.Z, LeadOffsetCm.X, LeadOffsetCm.Y, GrowingVeg, GrowingTrees, GrowingRocks, StreamSlowTickCount);
	++StreamCsvFrames;
	StreamCsvWindowMaxFrame = FMath::Max(StreamCsvWindowMaxFrame, FrameGapMs);
	if (FrameGapMs > 25.0) { ++StreamCsvWindowHitch25; }
	if (FrameGapMs > 33.0) { ++StreamCsvWindowHitch33; }
	if (FrameGapMs > 50.0) { ++StreamCsvWindowHitch50; }
	StreamCsvWindowApplied += Applied;
	StreamCsvWindowRemoved += Removed;

	// Event logs (kept rare: UE_LOG writes to disk on this machine cost ~1 ms each).
	if (FrameGapMs >= 45.0 && (EndReal - LastHitchLogReal) >= 0.2)
	{
		LastHitchLogReal = EndReal;
		++HitchCount33;
		if (FrameGapMs >= 50.0) { ++HitchCount50; }
		HitchMaxMs = FMath::Max(HitchMaxMs, FrameGapMs);
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamHitch: t=%.3f frame=%.1fms streamTick=%.2fms (refresh=%.2f poll=%.2f remove=%.2f apply=%.2f sched=%.2f) applied=%d removed=%d pendingApply=%d pendingRemove=%d jobs=%d moving=%d gateReady=%d pawnSpeed=%.0f focus=(%.0f,%.0f,%.0f) chunk=(%d,%d,%d) growing=(veg %d, trees %d, rocks %d) loaded=%d"),
			Now, FrameGapMs, TotalMs, RefreshMs, PollMs, RemoveMs, ApplyMs, ScheduleMs, Applied, Removed, PendingApplies.Num(), PendingRemoveKeys.Num(), Jobs.Num(),
			IsStreamMoving() ? 1 : 0, bGateWasReady ? 1 : 0, PawnSpeed, StreamFocusCm.X, StreamFocusCm.Y, StreamFocusCm.Z, StreamFocusChunk.X, StreamFocusChunk.Y, StreamFocusChunk.Z,
			GrowingVeg, GrowingTrees, GrowingRocks, Records.Num());
	}

	// Flush the CSV at most every 0.5 s; log a 5 s summary (frame-time distribution + gate state).
	if ((EndReal - StreamCsvLastFlushReal) >= 0.5)
	{
		FlushStreamCsv(false);
	}
	if ((EndReal - StreamCsvWindowStartReal) >= 5.0)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamStats: t=%.2f frames=%d maxFrame=%.1fms hitch>25=%d >33=%d >50=%d | applied=%d removed=%d pendingApply=%d pendingRemove=%d jobs=%d loaded=%d desired=%d | gateReady=%d gateFlickers=%d gateFalseFrames=%d | peakStreamTick=%.2fms slowTicks=%d growing=(veg %d, trees %d, rocks %d)"),
			Now, StreamCsvFrames, StreamCsvWindowMaxFrame, StreamCsvWindowHitch25, StreamCsvWindowHitch33, StreamCsvWindowHitch50,
			StreamCsvWindowApplied, StreamCsvWindowRemoved, PendingApplies.Num(), PendingRemoveKeys.Num(), Jobs.Num(), Records.Num(), DesiredChunks.Num(),
			bGateWasReady ? 1 : 0, GateFlickerCount, GateFalseFrames, PeakStreamTickMs, StreamSlowTickCount, GrowingVeg, GrowingTrees, GrowingRocks);
		StreamCsvWindowStartReal = EndReal;
		StreamCsvFrames = 0;
		StreamCsvWindowMaxFrame = 0.0;
		StreamCsvWindowHitch25 = 0;
		StreamCsvWindowHitch33 = 0;
		StreamCsvWindowHitch50 = 0;
		StreamCsvWindowApplied = 0;
		StreamCsvWindowRemoved = 0;
		PeakStreamTickMs = 0.0;
		StreamSlowTickCount = 0;
	}
}

void UExoChunkSubsystem::FlushStreamCsv(bool bForce)
{
	if (StreamCsvBuffer.IsEmpty() || StreamCsvPath.IsEmpty())
	{
		return;
	}
	FFileHelper::SaveStringToFile(StreamCsvBuffer, *StreamCsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);
	StreamCsvBuffer.Reset();
	StreamCsvLastFlushReal = FPlatformTime::Seconds();
}

void UExoChunkSubsystem::LogGateTransition(bool bReady, const FVector& LocationCm) const
{
	const UWorld* World = GetWorld();
	const double Now = World ? World->GetTimeSeconds() : 0.0;
	const double NowReal = FPlatformTime::Seconds();
	++GateFlickerCount;
	if (ExoStreamLogEnabled())
	{
		const FIntVector C = FloorDivChunk(LocationCm, ChunkExtentCm);
		FString Missing;
		int32 MissingCount = 0;
		for (int32 DZ = 0; DZ >= -1; --DZ)
		{
			for (int32 DY = -1; DY <= 1; ++DY)
			{
				for (int32 DX = -1; DX <= 1; ++DX)
				{
					const FIntVector CC(C.X + DX, C.Y + DY, C.Z + DZ);
					const TSharedPtr<FChunkRecord>* Found = Records.Find(FExoChunkKey::Pack(CC));
					if (!Found || !Found->IsValid() || !(*Found)->bReady)
					{
						++MissingCount;
						if (MissingCount <= 9)
						{
							const bool bDesired = DesiredChunks.Contains(FExoChunkKey::Pack(CC));
							const bool bActiveJob = ActiveJobKeys.Contains(FExoChunkKey::Pack(CC));
							const bool bQueued = PendingApplies.ContainsByPredicate([&CC](const FPendingApply& P) { return P.Result.Coord == CC; });
							Missing += FString::Printf(TEXT("(%d,%d,%d)%s%s%s "), CC.X, CC.Y, CC.Z, Found && Found->IsValid() ? TEXT("[rec]") : TEXT("[none]"),
								bQueued ? TEXT("Q") : (bActiveJob ? TEXT("J") : (bDesired ? TEXT("D") : TEXT("!"))), bDesired ? TEXT("") : TEXT("UNDESIRED"));
						}
					}
				}
			}
		}
		float PawnSpeed = -1.0f;
		if (const APlayerController* PC = World->GetFirstPlayerController())
		{
			if (const APawn* Pawn = PC->GetPawn())
			{
				PawnSpeed = Pawn->GetVelocity().Size2D();
			}
		}
		const double FalseMs = bReady && GateFalseStartReal >= 0.0 ? (NowReal - GateFalseStartReal) * 1000.0 : 0.0;
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamGate: ready=%d t=%.3f falseForMs=%.0f focus=(%.0f,%.0f,%.0f) chunk=(%d,%d,%d) pawnSpeed=%.0f missing=%d %s(flickers=%d)"),
			bReady ? 1 : 0, Now, FalseMs, LocationCm.X, LocationCm.Y, LocationCm.Z, C.X, C.Y, C.Z, PawnSpeed, MissingCount, *Missing, GateFlickerCount);
	}
	if (!bReady)
	{
		GateFalseStartWorld = Now;
		GateFalseStartReal = NowReal;
	}
	else
	{
		GateFalseStartWorld = -1.0;
		GateFalseStartReal = -1.0;
	}
}

// ============================================================================
// Queries
// ============================================================================

FExoSurfaceSample UExoChunkSubsystem::SampleSurface(const FVector& WorldPosCm) const
{
	if (!bWorldInitialized)
	{
		return FExoSurfaceSample();
	}
	return Generator.SampleSurface(static_cast<float>(WorldPosCm.X), static_cast<float>(WorldPosCm.Y));
}

float UExoChunkSubsystem::GetTerrainHeightCm(float XCm, float ZCm) const
{
	return bWorldInitialized ? Generator.GetHeightCm(XCm, ZCm) : 0.0f;
}

FVector UExoChunkSubsystem::FindSpawnPointCm() const
{
	return bWorldInitialized ? Generator.FindSpawnPointCm() : FVector(0.0, 0.0, 300.0);
}

bool UExoChunkSubsystem::SampleLoadedSdfCm(const FVector& WorldPosCm, float& OutSdfCm) const
{
	if (!bWorldInitialized)
	{
		return false;
	}
	const FIntVector Coord = FloorDivChunk(WorldPosCm, ChunkExtentCm);
	const int64 Key = FExoChunkKey::Pack(Coord);
	const TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
	if (Found && Found->IsValid() && (*Found)->Data.IsValid())
	{
		OutSdfCm = (*Found)->Data->SampleSdfCm(WorldPosCm);
		return true;
	}
	return false;
}

const FExoChunkData* UExoChunkSubsystem::FindLoadedChunkData(const FVector& WorldPosCm) const
{
	if (!bWorldInitialized)
	{
		return nullptr;
	}
	const int64 Key = FExoChunkKey::Pack(FloorDivChunk(WorldPosCm, ChunkExtentCm));
	const TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
	return (Found && Found->IsValid()) ? (*Found)->Data.Get() : nullptr;
}

EExoMaterial UExoChunkSubsystem::GetMaterialAtWorldCm(const FVector& WorldPosCm) const
{
	if (!bWorldInitialized)
	{
		return EExoMaterial::Air;
	}

	const FIntVector Coord = FloorDivChunk(WorldPosCm, ChunkExtentCm);
	const int64 Key = FExoChunkKey::Pack(Coord);
	const TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
	if (Found && Found->IsValid() && (*Found)->Data.IsValid())
	{
		const FExoChunkData& Data = *(*Found)->Data;
		const uint8 Mat = Data.GetMaterialAtWorldCm(WorldPosCm);
		if (Mat != static_cast<uint8>(EExoMaterial::Air))
		{
			return static_cast<EExoMaterial>(Mat);
		}
		// Nearest sample may be on the air side of the surface. Probe a few nearby solid samples.
		static const FVector Offsets[] = {
			FVector(0, 0, -40), FVector(40, 0, 0), FVector(-40, 0, 0), FVector(0, 40, 0), FVector(0, -40, 0),
			FVector(0, 0, -90), FVector(75, 0, 0), FVector(-75, 0, 0), FVector(0, 75, 0), FVector(0, -75, 0)
		};
		for (const FVector& Offset : Offsets)
		{
			const FVector P = WorldPosCm + Offset;
			const float Sdf = Data.SampleSdfCm(P);
			if (Sdf < 0.0f)
			{
				const uint8 M = Data.GetMaterialAtWorldCm(P);
				if (M != static_cast<uint8>(EExoMaterial::Air))
				{
					return static_cast<EExoMaterial>(M);
				}
			}
		}
		return EExoMaterial::Air;
	}

	// Not loaded: deterministic generator fallback.
	static const FVector Offsets[] = { FVector::ZeroVector, FVector(0, 0, -70), FVector(60, 0, 0), FVector(-60, 0, 0), FVector(0, 60, 0), FVector(0, -60, 0) };
	for (const FVector& Offset : Offsets)
	{
		float SdfM = 0.0f;
		EExoMaterial Mat = EExoMaterial::Air;
		Generator.SampleField(WorldPosCm + Offset, SdfM, Mat);
		if (SdfM < 0.0f && Mat != EExoMaterial::Air)
		{
			return Mat;
		}
	}
	return EExoMaterial::Air;
}

EExoMaterial UExoChunkSubsystem::GetSurfaceMaterial(float XCm, float ZCm) const
{
	if (!bWorldInitialized)
	{
		return EExoMaterial::Air;
	}
	const float H = Generator.GetHeightCm(XCm, ZCm);
	float SdfM = 0.0f;
	EExoMaterial Mat = EExoMaterial::Air;
	// (XCm, ZCm) are ground-plane coordinates; height is Z.
	Generator.SampleField(FVector(XCm, ZCm, H - 80.0f), SdfM, Mat);
	return Mat;
}

UMaterialInterface* UExoChunkSubsystem::GetMaterialInterface(EExoMaterial Material) const
{
	const int32 Index = static_cast<int32>(Material);
	return RenderMaterials.IsValidIndex(Index) ? RenderMaterials[Index].Get() : nullptr;
}

bool UExoChunkSubsystem::IsAreaReadyForPawn(const FVector& LocationCm) const
{
	if (!bWorldInitialized || !bCollisionSceneReady)
	{
		return false;
	}
	const FIntVector C = FloorDivChunk(LocationCm, ChunkExtentCm);
	bool bReady = true;
	for (int32 DZ = 0; DZ >= -1 && bReady; --DZ)
	{
		for (int32 DY = -1; DY <= 1 && bReady; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				const int64 Key = FExoChunkKey::Pack(FIntVector(C.X + DX, C.Y + DY, C.Z + DZ));
				const TSharedPtr<FChunkRecord>* Found = Records.Find(Key);
				if (!Found || !Found->IsValid() || !(*Found)->bReady)
				{
					bReady = false;
					break;
				}
				// Stage 5.5: the layer the pawn moves in (DZ == 0) must also have its collision resolved: a gate chunk
				// whose async collision cook is still running or whose collision has not been applied yet is not ready.
				// Layers below the pawn (DZ == -1) only keep the original terrain-ready requirement (the pawn cannot
				// stand on them), which keeps a Z-layer transition from freezing on an unrelated cooking layer.
				const FChunkRecord& GateRecord = **Found;
				if (DZ == 0)
				{
					if (!GateRecord.bCollisionReady)
					{
						bReady = false;
						break;
					}
					if (IsCollisionWantedForCoord(GateRecord.Coord) && !GateRecord.bCollisionApplied)
					{
						bReady = false;
						break;
					}
				}
			}
		}
	}

	// Stage 5.5 diagnostics: record the exact gate state the Character sees (this call is made every frame by
	// AExoPlayerCharacter::UpdateWorldReadiness while the game runs). A true -> false transition is a pawn freeze.
	++GateCheckCount;
	if (!bReady)
	{
		++GateFalseCount;
		++GateFalseFrames;
	}
	if (!bGateEverChecked)
	{
		bGateEverChecked = true;
		bGateWasReady = bReady;
		if (!bReady)
		{
			GateFalseStartWorld = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
			GateFalseStartReal = FPlatformTime::Seconds();
			LogGateTransition(false, LocationCm);
		}
	}
	else if (bReady != bGateWasReady)
	{
		bGateWasReady = bReady;
		LogGateTransition(bReady, LocationCm);
	}
	return bReady;
}

int32 UExoChunkSubsystem::GetCurrentLODAtWorldCm(const FVector& LocationCm) const
{
	if (!bWorldInitialized)
	{
		return 3;
	}
	const FIntVector C = FloorDivChunk(LocationCm, ChunkExtentCm);
	const TSharedPtr<FChunkRecord>* Found = Records.Find(FExoChunkKey::Pack(C));
	if (Found && Found->IsValid() && (*Found)->bReady)
	{
		return (*Found)->LOD;
	}
	const int32 Dist = FMath::Max(FMath::Abs(C.X - StreamFocusChunk.X), FMath::Abs(C.Y - StreamFocusChunk.Y));
	return ComputeLODForChunkDistance(static_cast<float>(Dist));
}

int32 UExoChunkSubsystem::GetReadyChunkCount() const
{
	int32 Count = 0;
	for (const auto& Pair : Records)
	{
		if (Pair.Value.IsValid() && Pair.Value->bReady)
		{
			++Count;
		}
	}
	return Count;
}

FExoWorldStats UExoChunkSubsystem::GetStats() const
{
	FExoWorldStats S;
	S.LoadedChunks = Records.Num();
	S.ReadyChunks = GetReadyChunkCount();
	S.PendingJobs = Jobs.Num();
	for (const auto& Pair : DesiredChunks)
	{
		if (!Records.Contains(Pair.Key) && !ActiveJobKeys.Contains(Pair.Key))
		{
			++S.QueuedChunks;
		}
	}
	S.DirtyOpKeys = DirtyOpKeys.Num();
	S.ActiveFragments = DebugActiveFragments;
	S.FragmentPoolSize = DebugFragmentPool;
	S.LastGenMs = LastGenMs;
	S.LastMeshMs = LastMeshMs;
	S.AvgGenMs = GenSamples > 0 ? TotalGenMs / GenSamples : 0.0;
	S.AvgMeshMs = MeshSamples > 0 ? TotalMeshMs / MeshSamples : 0.0;
	S.OpsApplied = OpsApplied;

	int64 Bytes = 0;
	for (const auto& Pair : Records)
	{
		if (Pair.Value.IsValid() && Pair.Value->Data.IsValid())
		{
			const FExoChunkData& D = *Pair.Value->Data;
			Bytes += D.Sdf.Num() * sizeof(int16) + D.Material.Num() * sizeof(uint8);
			Bytes += 512; // record overhead estimate
		}
	}
	for (const auto& Pair : ChunkActors)
	{
		if (AExoChunkActor* A = Pair.Value.Get())
		{
			Bytes += static_cast<int64>(A->GetTriangleCount()) * 80; // conservative mesh estimate
		}
	}
	S.MemoryBytes = Bytes;
	S.SaveSlot = EffectiveSaveSlot;
	S.LastCollapseReason = LastCollapseReason;
	S.LastCollapseOps = LastCollapseOps;
	S.LastDig = LastDig;
	S.bHasLastDig = bHasLastDig;
	S.StreamFocusX = static_cast<float>(StreamFocusCm.X);
	S.StreamFocusZ = static_cast<float>(StreamFocusCm.Z);
	S.SavedChunkFiles = 0;
	return S;
}

void UExoChunkSubsystem::SetActiveFragmentCountDebug(int32 Count, int32 PoolSize)
{
	DebugActiveFragments = Count;
	DebugFragmentPool = PoolSize;
}

void UExoChunkSubsystem::SetLastCollapseDebug(const FString& Reason, int32 CollapseOps)
{
	LastCollapseReason = Reason;
	LastCollapseOps = CollapseOps;
}

void UExoChunkSubsystem::CollectLoadedChunks(TArray<FExoChunkDebugInfo>& Out) const
{
	Out.Reset();
	Out.Reserve(Records.Num());
	for (const auto& Pair : Records)
	{
		const TSharedPtr<FChunkRecord>& R = Pair.Value;
		if (!R.IsValid())
		{
			continue;
		}
		FExoChunkDebugInfo Info;
		Info.Coord = R->Coord;
		Info.LOD = R->LOD;
		Info.Stride = FExoChunkMesher::StrideForLOD(FMath::Max(0, R->LOD));
		Info.bReady = R->bReady;
		Info.bHasCollision = R->bHasCollision;
		Info.Triangles = R->Triangles;
		Info.LastBuildMs = R->LastBuildMs;
		const FVector Min = ChunkOriginCm(R->Coord);
		Info.Bounds = FBox(Min, Min + FVector(ChunkExtentCm));
		Out.Add(Info);
	}
}

// ============================================================================
// Edits
// ============================================================================

void UExoChunkSubsystem::RecordOverlayOp(const FIntVector& Coord, const FExoDigOp& Op)
{
	const int64 Key = FExoChunkKey::Pack(Coord);
	OverlayOps.FindOrAdd(Key).Add(Op);
	if (bAuthoritative)
	{
		DirtyOpKeys.Add(Key);
	}
}

bool UExoChunkSubsystem::ApplyDigOpInternal(const FExoDigOp& Op, TArray<int64>& OutTouchedKeys)
{
	if (!bWorldInitialized || !FMath::IsFinite(Op.RadiusCm) || Op.RadiusCm <= 0.0f)
	{
		return false;
	}

	FVector MinCm;
	FVector MaxCm;
	FExoVoxelOps::GetDigBoundsCm(Op, MinCm, MaxCm);
	const float GhostPadding = VoxelSizeCm * 1.75f;
	MinCm -= FVector(GhostPadding);
	MaxCm += FVector(GhostPadding);

	FIntVector MinC;
	FIntVector MaxC;
	GetChunkRangeForBounds(MinCm, MaxCm, MinC, MaxC);

	bool bAnyChanged = false;
	for (int32 CX = MinC.X; CX <= MaxC.X; ++CX)
	{
		for (int32 CY = MinC.Y; CY <= MaxC.Y; ++CY)
		{
			for (int32 CZ = MinC.Z; CZ <= MaxC.Z; ++CZ)
			{
				const FIntVector Coord(CX, CY, CZ);
				const int64 Key = FExoChunkKey::Pack(Coord);

				if (TSharedPtr<FChunkRecord>* Found = Records.Find(Key))
				{
					FChunkRecord& Record = **Found;
					if (Record.Data.IsValid() && FExoVoxelOps::ApplyDigOp(*Record.Data, Op))
					{
						++Record.Serial; // invalidate in-flight remesh snapshots
						OutTouchedKeys.AddUnique(Key);
						bAnyChanged = true;
					}
				}

				// Even if the chunk is not loaded (or only its ghost layer overlaps), remember the op
				// for this chunk so reloads and neighbours stay consistent.
				RecordOverlayOp(Coord, Op);
			}
		}
	}

	if (bAnyChanged)
	{
		++OpsApplied;
		LastDig = Op;
		bHasLastDig = true;
	}
	return bAnyChanged;
}

void UExoChunkSubsystem::GetChunkRangeForBounds(const FVector& MinCm, const FVector& MaxCm, FIntVector& OutMin, FIntVector& OutMax) const
{
	OutMin = FloorDivChunk(MinCm, ChunkExtentCm);
	OutMax = FloorDivChunk(MaxCm, ChunkExtentCm);
}

bool UExoChunkSubsystem::ApplyDigOp(const FExoDigOp& Op)
{
	TArray<int64> Touched;
	const bool bChanged = ApplyDigOpInternal(Op, Touched);
	for (int64 Key : Touched)
	{
		if (TSharedPtr<FChunkRecord>* Found = Records.Find(Key))
		{
			RebuildChunkNow(**Found);
		}
	}
	if (bChanged)
	{
		// Fill ops only add solid soil (dams/embankments); they never open cavities, so the
		// overhang/instability markers are only refreshed for subtractive digs and collapses.
		if (!Op.IsFillProfile())
		{
			RefreshInstabilityMarkers(Op);
		}
		// Stage 2: the authoritative server re-evaluates root support of trees/shrubs near fresh
		// cavities. Clients never run this; they receive confirmed vegetation events instead.
		if (bAuthoritative)
		{
			if (UVegetationSubsystem* Veg = GetWorld() ? GetWorld()->GetSubsystem<UVegetationSubsystem>() : nullptr)
			{
				if (Veg->IsWorldInitialized())
				{
					TArray<FExoDigOp> EditedOps;
					EditedOps.Add(Op);
					Veg->OnTerrainEditedAuthoritative(EditedOps);
				}
			}
		}
		// Stage 3: terrain data is updated and remesh scheduled above; now let water re-read solids
		// and baseline only for the cells overlapping this dig/collapse op (no full-world recompute).
		if (UExoWaterSubsystem* Water = GetWorld() ? GetWorld()->GetSubsystem<UExoWaterSubsystem>() : nullptr)
		{
			if (Water->IsWorldInitialized())
			{
				TArray<FExoDigOp> EditedOps;
				EditedOps.Add(Op);
				if (bAuthoritative)
				{
					Water->OnTerrainEditedAuthoritative(EditedOps);
				}
				else
				{
					Water->OnTerrainEdited(EditedOps);
				}
			}
		}
	}
	return bChanged;
}

void UExoChunkSubsystem::ApplyRemoteBatch(const TArray<FExoDigOp>& Ops)
{
	if (!bWorldInitialized || Ops.Num() == 0)
	{
		return;
	}

	// Client: remember every op (server sends them all) for chunks not yet loaded.
	TArray<int64> Touched;
	Touched.Reserve(Ops.Num() * 2);
	bool bAny = false;
	for (const FExoDigOp& Op : Ops)
	{
		bAny |= ApplyDigOpInternal(Op, Touched);
	}

	// Deferring rebuilds until all ops are applied collapses a 20 Hz batch into one rebuild per chunk.
	for (int64 Key : Touched)
	{
		if (TSharedPtr<FChunkRecord>* Found = Records.Find(Key))
		{
			RebuildChunkNow(**Found);
		}
	}
	if (bAny && Ops.Num() > 0)
	{
		RefreshInstabilityMarkers(Ops.Last());
		// Stage 3: remote ops on clients - hand the whole applied batch to water in one call so it
		// re-reads solids for the edited cells and updates its live visuals/events locally.
		if (UExoWaterSubsystem* Water = GetWorld() ? GetWorld()->GetSubsystem<UExoWaterSubsystem>() : nullptr)
		{
			if (Water->IsWorldInitialized())
			{
				Water->OnTerrainEdited(Ops);
			}
		}
		// Stage 3.2: remote ops on clients also re-couple grass to the edited terrain surface
		// (deterministic, local only: no gameplay/root-support events for vegetation here).
		if (UVegetationSubsystem* Veg = GetWorld() ? GetWorld()->GetSubsystem<UVegetationSubsystem>() : nullptr)
		{
			if (Veg->IsWorldInitialized())
			{
				Veg->OnTerrainEdited(Ops);
			}
		}
	}
}

FExoStabilityResult UExoChunkSubsystem::EvaluateStability(const FExoDigOp& TriggerOp) const
{
	FExoStabilityResult Result;
	if (!bWorldInitialized)
	{
		return Result;
	}
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	FExoVoxelWorldQuery Query(*this);
	const uint32 EvalSeed = (TriggerOp.Sequence * 2654435761u) ^ WorldSeed ^ static_cast<uint32>(FMath::RoundToInt(TriggerOp.Center.X));
	Result = FExoStabilitySolver::Evaluate(Query, TriggerOp, Settings ? Settings->InstabilityRadiusCells : 4, Settings ? Settings->bEnableCollapses : true, EvalSeed);
	return Result;
}

void UExoChunkSubsystem::RefreshInstabilityMarkers(const FExoDigOp& Op)
{
	InstabilityMarkers.Reset();
	const float Radius = FMath::Clamp(Op.RadiusCm, 55.0f, 180.0f);
	const float Step = 75.0f;
	int32 Added = 0;
	for (int32 dz = -2; dz <= 2 && Added < 24; ++dz)
	{
		for (int32 dx = -2; dx <= 2 && Added < 24; ++dx)
		{
			for (int32 dy = -1; dy <= 2 && Added < 24; ++dy)
			{
				const FVector P = Op.Center + FVector(dx * Step, dy * Step, dz * Step);
				if (GetMaterialAtWorldCm(P) == EExoMaterial::Air)
				{
					continue;
				}
				// Solid sample hanging directly above a cavity: visualise as a potential overhang marker.
				const FVector Below = P - FVector(0, Step * 1.35f, 0);
				if (GetMaterialAtWorldCm(Below) != EExoMaterial::Air)
				{
					continue;
				}
				const FExoMaterialDef& Def = FExoMaterialRegistry::Get(GetMaterialAtWorldCm(P));
				const float SpanM = FMath::Max(0.5f, Radius * 2.0f / 100.0f);
				FExoInstabilityMarker Marker;
				Marker.LocationCm = P;
				Marker.RadiusCm = Step * 0.45f;
				Marker.Stress = FMath::Clamp(SpanM / FMath::Max(0.5f, Def.Physical.SupportSpanMeters), 0.0f, 1.0f);
				InstabilityMarkers.Add(Marker);
				++Added;
			}
		}
	}
}

int32 UExoChunkSubsystem::FlushDirtyChunks()
{
	if (!bAuthoritative || !Persistence.IsOpen() || DirtyOpKeys.Num() == 0)
	{
		return 0;
	}

	int32 Written = 0;
	TArray<int64> Keys = DirtyOpKeys.Array();
	for (int64 Key : Keys)
	{
		const TArray<FExoDigOp>* Overlay = OverlayOps.Find(Key);
		if (!Overlay || Overlay->Num() == 0)
		{
			DirtyOpKeys.Remove(Key);
			continue;
		}
		const FIntVector Coord = FExoChunkKey::Unpack(Key);
		TArray<FExoDigOp> Existing;
		Persistence.LoadChunkOps(Coord, Existing);
		uint32 MaxSeq = 0;
		for (const FExoDigOp& Old : Existing)
		{
			MaxSeq = FMath::Max(MaxSeq, Old.Sequence);
		}
		bool bAdded = false;
		for (const FExoDigOp& NewOp : *Overlay)
		{
			if (NewOp.Sequence == 0 || NewOp.Sequence > MaxSeq)
			{
				Existing.Add(NewOp);
				if (NewOp.Sequence > MaxSeq)
				{
					MaxSeq = NewOp.Sequence;
				}
				bAdded = true;
			}
		}
		if (bAdded || Existing.Num() > 0)
		{
			if (Persistence.SaveChunkOps(Coord, Existing))
			{
				++Written;
			}
			else
			{
				UE_LOG(LogExoSave, Error, TEXT("Failed to save chunk (%d,%d,%d): %s"), Coord.X, Coord.Y, Coord.Z, *Persistence.GetLastError());
				continue;
			}
		}
		DirtyOpKeys.Remove(Key);
	}
	if (Written > 0)
	{
		UE_LOG(LogExoSave, Log, TEXT("Saved %d dirty chunk delta file(s) for slot '%s'."), Written, *EffectiveSaveSlot);
	}
	return Written;
}

int32 UExoChunkSubsystem::GetDirtyOpKeyCount() const
{
	return DirtyOpKeys.Num();
}
