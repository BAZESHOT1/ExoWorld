#include "Vegetation/ExoVegetationSubsystem.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Vegetation/ExoVegetationRenderLibrary.h"
#include "Vegetation/ExoVegetationWorldActor.h"
#include "Vegetation/ExoTreeActor.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Water/ExoWaterSimulation.h"
#include "HAL/IConsoleManager.h"
#include "Trees/ExoTreeSubsystem.h"
#include "Rocks/ExoLooseRockSubsystem.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Stats/Stats.h"

namespace
{
	// Stage 5.5 spawn-in growth A/B switch: 1 = grass/shrub instances grow in smoothly when streamed in near
	// the player, 0 = legacy instant full-size insertion.
	TAutoConsoleVariable<int32> CVarExoVegSpawnAnim(
		TEXT("Exo.Veg.SpawnAnim"),
		1,
		TEXT("Stage 5.5: 1 = grass/shrub spawn-in growth animation when a chunk streams in near the player (default); 0 = legacy instant full-size insertion (A/B QA)."),
		ECVF_Default);

	constexpr float TreeFellSupportThreshold = 4.0f;      // <=4 of 9 ground samples: falls
	constexpr float TreeUnstableSupportThreshold = 6.0f;  // <=6 of 9: unstable
	constexpr int32 TreeSupportPoints = 9;

	// Stage 5.5 flooding sweep: refills every 50 ms with a tiny budget instead of every 250 ms with a big one.
	// (Water column queries cost ~15-25 us each; the old budgets produced a 3-6 ms frame spike 4 times a second
	// while walking. Spreading the same work over 20 Hz ticks keeps each tick around 0.3-0.8 ms.)
	// Only chunks within FloodMaxChunksFromFocus of the local focus are evaluated: beyond that distance plants
	// are outside the shrub/grass cull range (and live water only exists in the radius-2 active columns anyway).
	constexpr float FloodUpdateIntervalSeconds = 0.05f;
	constexpr int32 FloodPlantBudgetPerTick = 24;     // grass/shrub/tree evaluations per sweep tick
	constexpr int32 FloodMaxWetChunksPerTick = 1;     // chunks that need per-plant water queries per tick
	constexpr int32 FloodMaxCheapProbesPerTick = 1;   // chunks probed and skipped as dry per tick
	constexpr int32 FloodMaxChunksFromFocus = 4;      // Chebyshev chunk radius around the local focus
	/** Water surface above the plant base by more than this hides grass / shrubs (cm). */
	constexpr float GrassFloodHideAboveBaseCm = 15.0f;
	constexpr float ShrubFloodHideAboveBaseCm = 25.0f;

	// Stage 3.2 terrain-edit grass refresh: XY margin around an edit op (covers 50 cm cell jitter,
	// clump footprint and bank edges), Z margin for layer changes, and per-tick candidate-cell budget.
	constexpr float GrassRegenMarginCm = 250.0f;
	constexpr float GrassRegenZMarginCm = 150.0f;
	constexpr int32 GrassRegenCellsPerTick = 700;
	constexpr double GrassMaxTiltDegrees = 32.0;

	/** Stage 3.2: tilts a grass clump to its terrain surface normal (clamped to 32 deg) and applies yaw. */
	FTransform MakeGrassTransform(const FExoGrassSpawn& Spawn)
	{
		FVector N = Spawn.SurfaceNormal;
		if (!N.Normalize())
		{
			N = FVector::UpVector;
		}
		const double CosMax = FMath::Cos(FMath::DegreesToRadians(GrassMaxTiltDegrees));
		if (N.Z < CosMax)
		{
			const double Nz = FMath::Clamp(N.Z, CosMax, 1.0);
			const double H = FMath::Sqrt(FMath::Max(0.0, 1.0 - Nz * Nz));
			const double HLen = FMath::Sqrt(FMath::Max(0.0, N.X * N.X + N.Y * N.Y));
			if (HLen > 1e-5)
			{
				N.X *= H / HLen;
				N.Y *= H / HLen;
			}
			N.Z = Nz;
		}
		const FQuat YawQuat(FVector::UpVector, FMath::DegreesToRadians(Spawn.YawDegrees));
		const FQuat TiltQuat = FQuat::FindBetweenNormals(FVector::UpVector, N);
		const FQuat Rot = (TiltQuat * YawQuat).GetNormalized();
		return FTransform(Rot, Spawn.PosCm, FVector(Spawn.Scale));
	}

	FORCEINLINE double DensityHash01(uint64 Id)
	{
		uint64 H = Id ^ (Id >> 33);
		H *= 0xff51afd7ed558ccdULL;
		H ^= H >> 33;
		return static_cast<double>(H & 0xFFFFFFULL) / 16777215.0;
	}

	FORCEINLINE float YawFromVectorXY(const FVector& V)
	{
		return FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X));
	}

	FORCEINLINE FVector VectorFromYawDeg(float YawDeg)
	{
		const float R = FMath::DegreesToRadians(YawDeg);
		return FVector(FMath::Cos(R), FMath::Sin(R), 0.0);
	}

	/** Ray against a finite vertical cylinder (trunk/shrub proxy). */
	bool RayVsVerticalCylinder(const FVector& Origin, const FVector& Dir, const FVector& BasePos, float Radius, float Height, float MaxDist, float& OutT, FVector& OutPoint, FVector& OutNormal)
	{
		const double OZ = Origin.Z - (BasePos.Z + 4.0);
		const double LowZ = 0.0;
		const double HighZ = FMath::Max(20.0, static_cast<double>(Height) * 0.92);
		const double OX = Origin.X - BasePos.X;
		const double OY = Origin.Y - BasePos.Y;
		const double DX = Dir.X;
		const double DY = Dir.Y;
		const double DZ = Dir.Z;
		const double R = FMath::Max(6.0, static_cast<double>(Radius));
		const double A = DX * DX + DY * DY;

		if (A < 1e-9)
		{
			// Nearly vertical ray: test whether its XY column is inside the trunk.
			if (OX * OX + OY * OY > R * R || FMath::Abs(DZ) < 1e-6)
			{
				return false;
			}
			const double THigh = (HighZ - OZ) / DZ;
			const double TLow = (LowZ - OZ) / DZ;
			const double T = FMath::Max(0.0, FMath::Min(TLow, THigh));
			const double TMax = FMath::Min(FMath::Max(TLow, THigh), MaxDist);
			if (TMax < T || TMax < 0.0)
			{
				return false;
			}
			OutT = static_cast<float>(FMath::Clamp(T <= 0.0 ? TMax : T, 0.0, TMax));
			OutPoint = Origin + Dir * OutT;
			OutNormal = FVector(OX, OY, 0.0).GetSafeNormal();
			if (OutNormal.IsNearlyZero())
			{
				OutNormal = FVector::UpVector;
			}
			return true;
		}

		const double B = 2.0 * (OX * DX + OY * DY);
		const double C = OX * OX + OY * OY - R * R;
		const double Disc = B * B - 4.0 * A * C;
		if (Disc < 0.0)
		{
			return false;
		}
		const double SqrtD = FMath::Sqrt(Disc);
		const double T0 = (-B - SqrtD) / (2.0 * A);
		const double T1 = (-B + SqrtD) / (2.0 * A);
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			double T = Pass == 0 ? T0 : T1;
			if (T < 0.0)
			{
				// Inside the infinite cylinder: fall back to the exit root.
				if (C < 0.0 && Pass == 0)
				{
					T = T1;
				}
				else
				{
					continue;
				}
			}
			if (T > MaxDist)
			{
				continue;
			}
			const double Z = OZ + T * DZ;
			if (Z >= LowZ && Z <= HighZ)
			{
				OutT = static_cast<float>(T);
				OutPoint = Origin + Dir * OutT;
				OutNormal = FVector(OutPoint.X - BasePos.X, OutPoint.Y - BasePos.Y, 0.0).GetSafeNormal();
				if (OutNormal.IsNearlyZero())
				{
					OutNormal = FVector::UpVector;
				}
				return true;
			}
		}
		return false;
	}
}

// ============================================================================
// Subsystem lifecycle
// ============================================================================

void UVegetationSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UVegetationSubsystem::Deinitialize()
{
	ShutdownWorld();
	Super::Deinitialize();
}

bool UVegetationSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UVegetationSubsystem::IsTickable() const
{
	return bWorldInitialized;
}

TStatId UVegetationSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UVegetationSubsystem, STATGROUP_Tickables);
}

UVegetationSubsystem* UVegetationSubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UVegetationSubsystem>() : nullptr;
}

void UVegetationSubsystem::EnsureWorldActor()
{
	if (WorldActor || !GetWorld())
	{
		return;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	WorldActor = GetWorld()->SpawnActor<AExoVegetationWorldActor>(AExoVegetationWorldActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!WorldActor)
	{
		UE_LOG(LogExoWorld, Error, TEXT("Vegetation: failed to spawn AExoVegetationWorldActor."));
		return;
	}
	const int32 SpeciesWithVisuals = WorldActor->InitializeVisuals();
	bWorldActorInitialized = true;

	// Stage 3.1 LOD defaults: procedural 0.4-1.0 m grass clumps + ~1.5x more tufts than the reduced
	// pass; grass rings stay short (High detailed 1900 cm, far 5500 cm) and shrubs at 4200/11000.
	// Trees stay 9500/22000. Low: T 6500/15000, S 3000/8000, G 1200/2800. Medium: T 8000/18500,
	// S 3600/9500, G 1600/3800. Ultra: T 11000/27000, S 4800/12000, G 2400/6000.
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	float TreeDetailed = 9500.0f, TreeFar = 22000.0f;
	float ShrubDetailed = 4200.0f, ShrubFar = 11000.0f;
	float GrassDetailed = 1900.0f, GrassFar = 5500.0f;
	if (Settings)
	{
		switch (Settings->Quality)
		{
		case EExoQualityPreset::Low:
			TreeDetailed = 6500.0f; TreeFar = 15000.0f; ShrubDetailed = 3000.0f; ShrubFar = 8000.0f; GrassDetailed = 1200.0f; GrassFar = 2800.0f;
			break;
		case EExoQualityPreset::Medium:
			TreeDetailed = 8000.0f; TreeFar = 18500.0f; ShrubDetailed = 3600.0f; ShrubFar = 9500.0f; GrassDetailed = 1600.0f; GrassFar = 3800.0f;
			break;
		case EExoQualityPreset::Ultra:
			TreeDetailed = 11000.0f; TreeFar = 27000.0f; ShrubDetailed = 4800.0f; ShrubFar = 12000.0f; GrassDetailed = 2400.0f; GrassFar = 6000.0f;
			break;
		default:
			break;
		}
	}
	WorldActor->SetLodDistances(TreeDetailed, TreeFar, ShrubDetailed, ShrubFar, GrassDetailed, GrassFar);
	UE_LOG(LogExoWorld, Log, TEXT("Vegetation world actor ready: %d species with visual meshes (manifest %s)."), SpeciesWithVisuals, FExoVegetationRenderLibrary::HasManifest() ? TEXT("loaded") : TEXT("missing, using conventions"));
}

void UVegetationSubsystem::InitializeWorld(uint32 InSeed, bool bInAuthoritative)
{
	ShutdownWorld();
	WorldSeed = InSeed;
	bAuthoritative = bInAuthoritative;
	TreeDensityScale = 1.0f;
	ShrubDensityScale = 1.0f;
	GrassDensityScale = 1.0f;
	LastVegGenMs = 0.0;
	TotalVegGenMs = 0.0;
	VegGenSamples = 0;
	LastAxeHitSeedCounter = 0;
	GrowTestDelay = -1.0f;
	GrowTestStartTime = -1.0;
	FParse::Value(FCommandLine::Get(), TEXT("ExoGrowTest="), GrowTestDelay);
	bWorldInitialized = true;

	EnsureWorldActor();
	if (UExoWindSubsystem* Wind = UExoWindSubsystem::Get(this))
	{
		Wind->InitializeForWorld(InSeed);
	}
	UE_LOG(LogExoWorld, Log, TEXT("Vegetation subsystem initialized: seed=%u auth=%d"), WorldSeed, bAuthoritative ? 1 : 0);
}

void UVegetationSubsystem::ShutdownWorld()
{
	for (auto& Pair : TreeActors)
	{
		if (AExoTreeActor* Actor = Pair.Value)
		{
			Actor->Destroy();
		}
	}
	TreeActors.Reset();
	FallingActors.Reset();

	if (WorldActor)
	{
		WorldActor->RemoveAllVisuals();
		WorldActor->Destroy();
		WorldActor = nullptr;
	}
	bWorldActorInitialized = false;

	Chunks.Reset();
	LoadedPlants.Reset();
	Mods.Reset();
	PlantChunkKeys.Reset();
	PendingGrassRegen.Reset();
	GrassRegeneratedTotal = 0;
	ResetFloodState();
	bWorldInitialized = false;
}

FExoVegetationGenParams UVegetationSubsystem::GetGenerationParams() const
{
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	FExoVegetationGenParams P;
	P.Seed = WorldSeed;
	P.ChunkCells = Settings ? Settings->ChunkCells : 32;
	P.VoxelSizeCm = Settings ? Settings->VoxelSizeCm : 100.0f;
	// Quality preset controls the base ecological density; the runtime density scales
	// (SetDensityScales, 0 = absent .. 1 = full/very dense) multiply it. Both enter the generator
	// as the linear acceptance factor, so a chunk generated at scale s is the strict subset of the
	// scale-1 dataset (same IDs and plant fields, only thinner), matching PassesDensityFilter which
	// thins already-loaded chunks. The combined density is clamped to [0, 1] (1 = full generation).
	float TreeMul = 1.0f, ShrubMul = 1.0f, GrassMul = 1.0f;
	if (Settings)
	{
		switch (Settings->Quality)
		{
		case EExoQualityPreset::Low: TreeMul = 0.55f; ShrubMul = 0.60f; GrassMul = 0.45f; break;
		case EExoQualityPreset::Medium: TreeMul = 0.80f; ShrubMul = 0.85f; GrassMul = 0.75f; break;
		case EExoQualityPreset::Ultra: TreeMul = 1.0f; ShrubMul = 1.0f; GrassMul = 1.0f; break;
		default: break;
		}
	}
	P.TreeDensity = FMath::Clamp(TreeMul * TreeDensityScale, 0.0f, 1.0f);
	P.ShrubDensity = FMath::Clamp(ShrubMul * ShrubDensityScale, 0.0f, 1.0f);
	P.GrassDensity = FMath::Clamp(GrassMul * GrassDensityScale, 0.0f, 1.0f);
	return P;
}

void UVegetationSubsystem::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!bWorldInitialized)
	{
		return;
	}
	const double TickStart = FPlatformTime::Seconds();
	// Prune stale entries for destroyed actors (e.g. world teardown).
	for (auto It = FallingActors.CreateIterator(); It; ++It)
	{
		if (!It.Value().IsValid())
		{
			It.RemoveCurrent();
		}
	}
	// Stage 3: periodic budgeted vegetation <-> water flood update.
	TickFloodUpdate(DeltaSeconds);
	const double AfterFlood = FPlatformTime::Seconds();
	// Stage 3.2: budgeted grass regeneration for terrain edits (dig / collapse / fill).
	ProcessPendingGrassRegen();
	const double TickEndBeforeAnim = FPlatformTime::Seconds();
	// Stage 5.5 QA (-ExoGrowTest=<seconds>): one-shot rebuild of the visuals around the player so the spawn-in
	// growth animation can be captured in a scripted run (same code path as Exo.Veg.Regrow / Exo.Tree.Regrow).
	if (GrowTestDelay >= 0.0f)
	{
		const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
		if (GrowTestStartTime < 0.0)
		{
			GrowTestStartTime = Now;
		}
		if (Now - GrowTestStartTime >= static_cast<double>(GrowTestDelay))
		{
			GrowTestDelay = -1.0f;
			UE_LOG(LogExoWorld, Log, TEXT("ExoGrowTest: triggering regrow at t=%.2f (veg growing=%d)"), Now, GetGrowingInstanceCount());
			if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
			{
				Trees->DebugRegrowNearFocus(1);
			}
			if (UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this))
			{
				Rocks->DebugRegrowNearFocus(1);
			}
			DebugRebuildVisualsNearFocus(1);
		}
	}
	// Stage 5.5: spawn-in growth animation for newly streamed grass/shrub instances (budgeted, no cost once grown).
	if (WorldActor)
	{
		WorldActor->SetSpawnAnimationEnabled(CVarExoVegSpawnAnim.GetValueOnGameThread() != 0);
		WorldActor->SetGrowthFocus(ComputeViewFocusCm());
		WorldActor->AdvanceSpawnAnimation(DeltaSeconds);
	}
	const double TickEnd = FPlatformTime::Seconds();
	if (ExoStreamLogEnabled())
	{
		const double TotalMs = (TickEnd - TickStart) * 1000.0;
		if (TotalMs >= 3.0)
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoStreamVeg: t=%.3f tick=%.2fms (flood=%.2f regen=%.2f anim=%.2f) chunks=%d growing=%d"),
				GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, TotalMs, (AfterFlood - TickStart) * 1000.0, (TickEndBeforeAnim - AfterFlood) * 1000.0,
				(TickEnd - TickEndBeforeAnim) * 1000.0, Chunks.Num(), WorldActor ? WorldActor->GetGrowingInstanceCount() : 0);
		}
	}
}

FVector UVegetationSubsystem::ComputeViewFocusCm() const
{
	if (const UWorld* World = GetWorld())
	{
		if (const APlayerController* PC = World->GetFirstPlayerController())
		{
			if (PC->IsLocalController())
			{
				if (const APawn* Pawn = PC->GetPawn())
				{
					return Pawn->GetActorLocation();
				}
				if (PC->PlayerCameraManager)
				{
					return PC->PlayerCameraManager->GetCameraLocation();
				}
			}
		}
		if (const UExoChunkSubsystem* ChunksSub = World->GetSubsystem<UExoChunkSubsystem>())
		{
			if (ChunksSub->IsWorldInitialized())
			{
				return ChunksSub->GetStreamFocusCm();
			}
		}
	}
	return FVector::ZeroVector;
}

// ============================================================================
// Chunk integration
// ============================================================================

float UVegetationSubsystem::ComputeDensityHash(uint64 Id) const
{
	return static_cast<float>(DensityHash01(Id));
}

bool UVegetationSubsystem::PassesDensityFilter(uint64 Id, EVegetationKind Kind) const
{
	// Runtime density scales are 0..1 (1 = full generation, 0 = absent). Already-loaded chunks are
	// thinned by a hash of the plant ID: the filter only ever removes instances (strict subset),
	// so positions, IDs and persisted states of the surviving plants never change.
	const float Scale = FMath::Clamp(
		Kind == EVegetationKind::Tree ? TreeDensityScale : (Kind == EVegetationKind::Shrub ? ShrubDensityScale : GrassDensityScale),
		0.0f, 1.0f);
	if (Scale <= 0.0f)
	{
		return false;
	}
	if (Scale >= 1.0f)
	{
		return true;
	}
	return static_cast<float>(DensityHash01(Id)) < Scale;
}

void UVegetationSubsystem::OnChunkReady(const FIntVector& Coord, const TSharedPtr<FExoVegetationChunkData>& VegData)
{
	if (!bWorldInitialized || !VegData.IsValid())
	{
		return;
	}
	const int64 Key = FExoChunkKey::Pack(Coord);
	if (Chunks.Contains(Key))
	{
		return;
	}

	FChunkVegetationRuntime Runtime;
	Runtime.Coord = Coord;
	Runtime.Data = VegData;
	LastVegGenMs = VegData->GenerationMs;
	TotalVegGenMs += VegData->GenerationMs;
	++VegGenSamples;

	// Stage 4 (Agent LF): old trees are disabled — no old tree plants, visuals or AExoTreeActor
	// spawns from this subsystem (VegData->Trees is always empty from the generator; even if an event
	// journal delivered a tree modification it is ignored below). Agent ALDER owns the new Black Alder
	// tree system under Source/ExoWorld/Trees.
	for (const FExoShrubSpawn& Spawn : VegData->Shrubs)
	{
		if (Spawn.Id == 0 || LoadedPlants.Contains(Spawn.Id))
		{
			continue;
		}
		const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::Get(Spawn.Species);
		FLoadedPlant Plant;
		Plant.Id = Spawn.Id;
		Plant.Kind = EVegetationKind::Shrub;
		Plant.Variant = Spawn.Variant;
		Plant.ChunkCoord = Spawn.ChunkCoord;
		Plant.BasePos = Spawn.PosCm;
		Plant.SurfaceNormal = Spawn.SurfaceNormal;
		Plant.Yaw = Spawn.YawDegrees;
		Plant.Scale = Spawn.Scale;
		Plant.HeightCm = FMath::Lerp(Def.HeightMinCm, Def.HeightMaxCm, 0.5f) * Spawn.Scale;
		Plant.TrunkRadiusCm = Spawn.RadiusCm;
		Plant.MaxHealth = Spawn.MaxHealth;
		Plant.Species = Spawn.Species;
		LoadedPlants.Add(Plant.Id, Plant);
		PlantChunkKeys.Add(Plant.Id, Key);
		Runtime.ShrubIds.Add(Plant.Id);
	}

	UVegetationSubsystem::FChunkVegetationRuntime& Stored = Chunks.Add(Key, MoveTemp(Runtime));
	if (WorldActor)
	{
		// Stage 5.5: decide near (grow in) vs far (added at full size, invisible beyond cull) against the current view focus.
		WorldActor->SetSpawnAnimationEnabled(CVarExoVegSpawnAnim.GetValueOnGameThread() != 0);
		WorldActor->SetGrowthFocus(ComputeViewFocusCm());
	}
	BuildChunkVisuals(Stored);
	FloodChunkOrder.Add(Key);
}

void UVegetationSubsystem::OnChunkUnloading(const FIntVector& Coord)
{
	const int64 Key = FExoChunkKey::Pack(Coord);
	FChunkVegetationRuntime* Runtime = Chunks.Find(Key);
	if (!Runtime)
	{
		return;
	}
	ClearChunkVisuals(*Runtime);

	for (uint64 TreeId : Runtime->TreeIds)
	{
		RemoveTreeActor(TreeId);
		LoadedPlants.Remove(TreeId);
		PlantChunkKeys.Remove(TreeId);
		TreeFloodDepthCm.Remove(TreeId);
	}
	for (uint64 ShrubId : Runtime->ShrubIds)
	{
		LoadedPlants.Remove(ShrubId);
		PlantChunkKeys.Remove(ShrubId);
	}
	RemoveFloodChunkFromOrder(Key);
	PendingGrassRegen.Remove(Key);
	Chunks.Remove(Key);
}

void UVegetationSubsystem::ClearChunkVisuals(FChunkVegetationRuntime& Chunk)
{
	if (WorldActor)
	{
		for (auto& Pair : Chunk.TreeHandlesById)
		{
			WorldActor->RemoveVisuals(Pair.Value);
		}
		for (auto& Pair : Chunk.ShrubHandlesById)
		{
			WorldActor->RemoveVisuals(Pair.Value);
		}
		WorldActor->RemoveVisuals(Chunk.GrassVisualHandles);
	}
	Chunk.TreeHandlesById.Reset();
	Chunk.ShrubHandlesById.Reset();
	Chunk.TreeVisualHandles.Reset();
	Chunk.ShrubVisualHandles.Reset();
	Chunk.GrassVisualHandles.Reset();
	Chunk.GrassRefs.Reset();
	Chunk.VisualTreeCount = 0;
	Chunk.VisualShrubCount = 0;
	Chunk.VisualGrassCount = 0;
	Chunk.bHasVisuals = false;
	// NOTE: Chunk.FloodedIds is intentionally kept: flooding is a runtime visual overlay that
	// survives density refreshes / chunk visual rebuilds and is cleared only by the flood sweep.
}

void UVegetationSubsystem::BuildChunkVisuals(FChunkVegetationRuntime& Chunk)
{
	if (!WorldActor || !Chunk.Data.IsValid() || Chunk.bHasVisuals)
	{
		return;
	}
	// Stage 4 (Agent LF): no old tree visuals (trees removed from the old system).
	BuildShrubAndGrassVisuals(Chunk);
	Chunk.bHasVisuals = true;
}

void UVegetationSubsystem::BuildShrubAndGrassVisuals(FChunkVegetationRuntime& Chunk)
{
	if (!WorldActor || !Chunk.Data.IsValid())
	{
		return;
	}

	// Stage 4 hitch fix: batched HISM insertion. All shrubs of the chunk are added with one
	// AddInstances call per (species, variant, LOD) group instead of one AddInstance per plant.
	if (Chunk.Data->Shrubs.Num() > 0)
	{
		TArray<FExoVegetationVisualItem> ShrubItems;
		ShrubItems.Reserve(Chunk.Data->Shrubs.Num());
		for (const FExoShrubSpawn& Spawn : Chunk.Data->Shrubs)
		{
			if (Chunk.FloodedIds.Contains(Spawn.Id))
			{
				continue; // Stage 3: submerged shrub hidden until the water recedes
			}
			if (!PassesDensityFilter(Spawn.Id, EVegetationKind::Shrub))
			{
				continue;
			}
			const FLoadedPlant* Plant = LoadedPlants.Find(Spawn.Id);
			if (!Plant)
			{
				continue;
			}
			const FPlantMod* Mod = Mods.Find(Spawn.Id);
			if (ResolveState(*Plant, Mod) == EVegetationState::Removed)
			{
				continue;
			}
			FExoVegetationVisualItem Item;
			Item.PlantId = Spawn.Id;
			Item.Species = Spawn.Species;
			Item.Variant = Spawn.Variant;
			Item.Transform = FTransform(FRotator(0.0f, Spawn.YawDegrees, 0.0f), Spawn.PosCm, FVector(Spawn.Scale));
			ShrubItems.Add(Item);
		}
		if (ShrubItems.Num() > 0)
		{
			TArray<TArray<uint64>> HandlesPerShrub;
			WorldActor->AddShrubBatch(ShrubItems, HandlesPerShrub);
			for (int32 Index = 0; Index < ShrubItems.Num() && Index < HandlesPerShrub.Num(); ++Index)
			{
				const TArray<uint64>& Handles = HandlesPerShrub[Index];
				if (Handles.Num() > 0)
				{
					Chunk.ShrubHandlesById.Add(ShrubItems[Index].PlantId, Handles);
					Chunk.ShrubVisualHandles.Append(Handles);
					++Chunk.VisualShrubCount;
				}
			}
		}
	}

	// Grass: GrassRefs stays aligned 1:1 with Data->Grass (zero refs for flooded / filtered tufts).
	Chunk.GrassRefs.Reset();
	Chunk.GrassRefs.SetNum(Chunk.Data->Grass.Num());
	TArray<FExoVegetationVisualItem> GrassItems;
	TArray<int32> GrassItemToSpawn;
	const int32 NumGrass = Chunk.Data->Grass.Num();
	GrassItems.Reserve(NumGrass);
	GrassItemToSpawn.Reserve(NumGrass);
	for (int32 SpawnIndex = 0; SpawnIndex < NumGrass; ++SpawnIndex)
	{
		const FExoGrassSpawn& Spawn = Chunk.Data->Grass[SpawnIndex];
		if (Chunk.FloodedIds.Contains(Spawn.Id) || !PassesDensityFilter(Spawn.Id, EVegetationKind::Grass))
		{
			continue;
		}
		FExoVegetationVisualItem Item;
		Item.PlantId = Spawn.Id;
		Item.Species = Spawn.Species;
		Item.Variant = Spawn.Variant;
		Item.Transform = MakeGrassTransform(Spawn);
		GrassItems.Add(Item);
		GrassItemToSpawn.Add(SpawnIndex);
	}
	if (GrassItems.Num() > 0)
	{
		TArray<uint64> DetailedHandles;
		TArray<uint64> LowHandles;
		WorldActor->AddGrassBatch(GrassItems, DetailedHandles, LowHandles);
		Chunk.GrassVisualHandles.Reserve(Chunk.GrassVisualHandles.Num() + GrassItems.Num() * 2);
		for (int32 ItemIndex = 0; ItemIndex < GrassItems.Num(); ++ItemIndex)
		{
			FGrassVisualRef Ref;
			if (DetailedHandles.IsValidIndex(ItemIndex))
			{
				Ref.Detailed = DetailedHandles[ItemIndex];
			}
			if (LowHandles.IsValidIndex(ItemIndex))
			{
				Ref.Low = LowHandles[ItemIndex];
			}
			if (Ref.Detailed != 0 || Ref.Low != 0)
			{
				Chunk.GrassRefs[GrassItemToSpawn[ItemIndex]] = Ref;
				if (Ref.Detailed != 0)
				{
					Chunk.GrassVisualHandles.Add(Ref.Detailed);
				}
				if (Ref.Low != 0)
				{
					Chunk.GrassVisualHandles.Add(Ref.Low);
				}
				++Chunk.VisualGrassCount;
			}
		}
	}
}

void UVegetationSubsystem::RefreshFloodedChunkVisuals(FChunkVegetationRuntime& Chunk)
{
	if (!WorldActor || !Chunk.Data.IsValid() || !Chunk.bHasVisuals)
	{
		return;
	}
	// Only shrubs and grass are flooded visually; tree visuals and damaged/felled tree actors are
	// left untouched (trees only record root-zone flood depth).
	const double RefreshStart = FPlatformTime::Seconds();
	const int32 OldShrubCount = Chunk.VisualShrubCount;
	const int32 OldGrassCount = Chunk.VisualGrassCount;
	for (auto& Pair : Chunk.ShrubHandlesById)
	{
		WorldActor->RemoveVisuals(Pair.Value);
	}
	WorldActor->RemoveVisuals(Chunk.GrassVisualHandles);
	Chunk.ShrubHandlesById.Reset();
	Chunk.ShrubVisualHandles.Reset();
	Chunk.GrassVisualHandles.Reset();
	Chunk.VisualShrubCount = 0;
	Chunk.VisualGrassCount = 0;
	BuildShrubAndGrassVisuals(Chunk);
	if (ExoStreamLogEnabled())
	{
		const double Ms = (FPlatformTime::Seconds() - RefreshStart) * 1000.0;
		if (Ms >= 1.0)
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoStreamVegFloodRefresh: t=%.3f coord=(%d,%d,%d) removed=(shrubs %d, grass %d) added=(shrubs %d, grass %d) ms=%.2f floodedIds=%d"),
				GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Chunk.Coord.X, Chunk.Coord.Y, Chunk.Coord.Z, OldShrubCount, OldGrassCount,
				Chunk.VisualShrubCount, Chunk.VisualGrassCount, Ms, Chunk.FloodedIds.Num());
		}
	}
}

void UVegetationSubsystem::ApplyFloodVisualChanges(FChunkVegetationRuntime& Chunk, const TArray<int32>& GrassHide, const TArray<int32>& GrassShow, const TArray<int32>& ShrubHide, const TArray<int32>& ShrubShow)
{
	if (!WorldActor || !Chunk.Data.IsValid() || !Chunk.bHasVisuals)
	{
		return;
	}
	const double StartSeconds = FPlatformTime::Seconds();
	// Defensive: per-tuft handle list must stay 1:1 with the spawn list; otherwise fall back to a full rebuild.
	if (Chunk.GrassRefs.Num() != Chunk.Data->Grass.Num())
	{
		RefreshFloodedChunkVisuals(Chunk);
		return;
	}

	// ---- grass: hide flooded tufts (remove their HISM instances)
	if (GrassHide.Num() > 0)
	{
		TArray<uint64> RemoveHandles;
		RemoveHandles.Reserve(GrassHide.Num() * 2);
		for (const int32 Index : GrassHide)
		{
			if (!Chunk.GrassRefs.IsValidIndex(Index))
			{
				continue;
			}
			FGrassVisualRef& Ref = Chunk.GrassRefs[Index];
			if (Ref.Detailed != 0)
			{
				RemoveHandles.Add(Ref.Detailed);
			}
			if (Ref.Low != 0)
			{
				RemoveHandles.Add(Ref.Low);
			}
			if (Ref.Detailed != 0 || Ref.Low != 0)
			{
				Chunk.VisualGrassCount = FMath::Max(0, Chunk.VisualGrassCount - 1);
			}
			Ref = FGrassVisualRef();
		}
		if (RemoveHandles.Num() > 0)
		{
			WorldActor->RemoveVisuals(RemoveHandles);
			Chunk.GrassVisualHandles.RemoveAll([&RemoveHandles](uint64 H) { return RemoveHandles.Contains(H); });
		}
	}

	// ---- grass: re-show tufts that left the water (one batched HISM add for the whole tick)
	if (GrassShow.Num() > 0)
	{
		TArray<FExoVegetationVisualItem> Items;
		TArray<int32> ItemToSpawn;
		Items.Reserve(GrassShow.Num());
		ItemToSpawn.Reserve(GrassShow.Num());
		for (const int32 Index : GrassShow)
		{
			if (!Chunk.Data->Grass.IsValidIndex(Index))
			{
				continue;
			}
			const FGrassVisualRef& Ref = Chunk.GrassRefs[Index];
			if (Ref.Detailed != 0 || Ref.Low != 0)
			{
				continue; // already visible
			}
			const FExoGrassSpawn& Spawn = Chunk.Data->Grass[Index];
			if (Chunk.FloodedIds.Contains(Spawn.Id) || !PassesDensityFilter(Spawn.Id, EVegetationKind::Grass))
			{
				continue;
			}
			FExoVegetationVisualItem Item;
			Item.PlantId = Spawn.Id;
			Item.Species = Spawn.Species;
			Item.Variant = Spawn.Variant;
			Item.Transform = MakeGrassTransform(Spawn);
			Items.Add(Item);
			ItemToSpawn.Add(Index);
		}
		if (Items.Num() > 0)
		{
			TArray<uint64> DetailedHandles;
			TArray<uint64> LowHandles;
			WorldActor->AddGrassBatch(Items, DetailedHandles, LowHandles);
			for (int32 i = 0; i < Items.Num(); ++i)
			{
				FGrassVisualRef Ref;
				if (DetailedHandles.IsValidIndex(i))
				{
					Ref.Detailed = DetailedHandles[i];
				}
				if (LowHandles.IsValidIndex(i))
				{
					Ref.Low = LowHandles[i];
				}
				if (Ref.Detailed != 0 || Ref.Low != 0)
				{
					Chunk.GrassRefs[ItemToSpawn[i]] = Ref;
					if (Ref.Detailed != 0)
					{
						Chunk.GrassVisualHandles.Add(Ref.Detailed);
					}
					if (Ref.Low != 0)
					{
						Chunk.GrassVisualHandles.Add(Ref.Low);
					}
					++Chunk.VisualGrassCount;
				}
			}
		}
	}

	// ---- shrubs: hide submerged shrubs
	if (ShrubHide.Num() > 0 && Chunk.Data->Shrubs.Num() > 0)
	{
		TArray<uint64> RemoveHandles;
		for (const int32 Index : ShrubHide)
		{
			if (!Chunk.Data->Shrubs.IsValidIndex(Index))
			{
				continue;
			}
			const uint64 ShrubId = Chunk.Data->Shrubs[Index].Id;
			if (TArray<uint64>* Handles = Chunk.ShrubHandlesById.Find(ShrubId))
			{
				RemoveHandles.Append(*Handles);
				Chunk.ShrubHandlesById.Remove(ShrubId);
				Chunk.VisualShrubCount = FMath::Max(0, Chunk.VisualShrubCount - 1);
			}
		}
		if (RemoveHandles.Num() > 0)
		{
			WorldActor->RemoveVisuals(RemoveHandles);
			Chunk.ShrubVisualHandles.RemoveAll([&RemoveHandles](uint64 H) { return RemoveHandles.Contains(H); });
		}
	}

	// ---- shrubs: re-show shrubs that left the water (batched)
	if (ShrubShow.Num() > 0 && Chunk.Data->Shrubs.Num() > 0)
	{
		TArray<FExoVegetationVisualItem> Items;
		Items.Reserve(ShrubShow.Num());
		for (const int32 Index : ShrubShow)
		{
			if (!Chunk.Data->Shrubs.IsValidIndex(Index))
			{
				continue;
			}
			const FExoShrubSpawn& Spawn = Chunk.Data->Shrubs[Index];
			if (Chunk.ShrubHandlesById.Contains(Spawn.Id) || Chunk.FloodedIds.Contains(Spawn.Id) || !PassesDensityFilter(Spawn.Id, EVegetationKind::Shrub))
			{
				continue;
			}
			const FLoadedPlant* Plant = LoadedPlants.Find(Spawn.Id);
			if (!Plant)
			{
				continue;
			}
			const FPlantMod* Mod = Mods.Find(Spawn.Id);
			if (ResolveState(*Plant, Mod) == EVegetationState::Removed)
			{
				continue;
			}
			FExoVegetationVisualItem Item;
			Item.PlantId = Spawn.Id;
			Item.Species = Spawn.Species;
			Item.Variant = Spawn.Variant;
			Item.Transform = FTransform(FRotator(0.0f, Spawn.YawDegrees, 0.0f), Spawn.PosCm, FVector(Spawn.Scale));
			Items.Add(Item);
		}
		if (Items.Num() > 0)
		{
			TArray<TArray<uint64>> HandlesPerShrub;
			WorldActor->AddShrubBatch(Items, HandlesPerShrub);
			for (int32 i = 0; i < Items.Num() && i < HandlesPerShrub.Num(); ++i)
			{
				if (HandlesPerShrub[i].Num() > 0)
				{
					Chunk.ShrubHandlesById.Add(Items[i].PlantId, HandlesPerShrub[i]);
					Chunk.ShrubVisualHandles.Append(HandlesPerShrub[i]);
					++Chunk.VisualShrubCount;
				}
			}
		}
	}

	if (ExoStreamLogEnabled())
	{
		const double Ms = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		if (Ms >= 0.5)
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoStreamVegFloodUpdate: t=%.3f coord=(%d,%d,%d) grassHide=%d grassShow=%d shrubHide=%d shrubShow=%d ms=%.2f"),
				GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Chunk.Coord.X, Chunk.Coord.Y, Chunk.Coord.Z,
				GrassHide.Num(), GrassShow.Num(), ShrubHide.Num(), ShrubShow.Num(), Ms);
		}
	}
}

void UVegetationSubsystem::RefreshAllChunkVisuals()
{
	for (auto& Pair : Chunks)
	{
		FChunkVegetationRuntime& Chunk = Pair.Value;
		ClearChunkVisuals(Chunk);
		BuildChunkVisuals(Chunk);
	}
}

// ============================================================================
// Stage 3: vegetation <-> water flooding
// ============================================================================

void UVegetationSubsystem::ResetFloodState()
{
	FloodChunkOrder.Reset();
	FloodChunkCursor = 0;
	FloodPlantCursor = 0;
	FloodUpdateAccumulator = 0.0f;
	TreeFloodDepthCm.Reset();
	FloodWaterStatsAge = 0.0f;
	CachedFloodWaterCells = -1;
}

void UVegetationSubsystem::AdvanceFloodChunkCursor()
{
	FloodPlantCursor = 0;
	++FloodChunkCursor;
	if (FloodChunkCursor >= FloodChunkOrder.Num())
	{
		FloodChunkCursor = 0;
	}
}

void UVegetationSubsystem::RemoveFloodChunkFromOrder(int64 Key)
{
	const int32 Idx = FloodChunkOrder.Find(Key);
	if (Idx == INDEX_NONE)
	{
		return;
	}
	if (Idx < FloodChunkCursor)
	{
		--FloodChunkCursor;
	}
	else if (Idx == FloodChunkCursor)
	{
		FloodPlantCursor = 0;
	}
	FloodChunkOrder.RemoveAt(Idx);
	if (FloodChunkCursor < 0)
	{
		FloodChunkCursor = 0;
	}
	if (FloodChunkCursor >= FloodChunkOrder.Num())
	{
		FloodChunkCursor = 0;
		FloodPlantCursor = 0;
	}
}

bool UVegetationSubsystem::ChunkHasWaterNearby(const UExoWaterSubsystem& Water, const FChunkVegetationRuntime& Chunk) const
{
	// 5x5 column samples (every ~6.4 m for a 32 m chunk, same chunk extent as the generator): cheap
	// per-chunk gate so dry chunks cost no per-plant water queries. Returns true when any column
	// (live water or baseline hydrology, whichever GetColumnSurface reports) carries water.
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const float Extent = static_cast<float>(FMath::Max(1, Settings ? Settings->ChunkCells : 32)) * (Settings ? Settings->VoxelSizeCm : 100.0f);
	const float Step = Extent / 5.0f;
	const float X0 = static_cast<float>(Chunk.Coord.X) * Extent;
	const float Y0 = static_cast<float>(Chunk.Coord.Y) * Extent;
	for (int32 Iy = 0; Iy < 5; ++Iy)
	{
		const float Y = Y0 + (static_cast<float>(Iy) + 0.5f) * Step;
		for (int32 Ix = 0; Ix < 5; ++Ix)
		{
			const float X = X0 + (static_cast<float>(Ix) + 0.5f) * Step;
			float SurfaceZ = 0.0f;
			float Speed = 0.0f;
			uint8 Body = 0;
			if (Water.GetColumnSurface(X, Y, SurfaceZ, Body, Speed))
			{
				return true;
			}
		}
	}
	return false;
}

/**
 * Periodic, budgeted flood sweep (called from Tick every ~0.25 s):
 *  - skips everything when the water subsystem is unavailable or world dry with nothing flooded;
 *  - round-robins over loaded chunks; dry chunks are rejected by a 5x5 column probe;
 *  - evaluates at most FloodPlantBudgetPerTick plants (grass, then shrubs, then trees) across at
 *    most FloodMaxWetChunksPerTick wet chunks per tick;
 *  - grass: hidden when water surface > base + 15 cm; shrubs: hidden when > base + 25 cm. Hidden
 *    plants are added to Chunk.FloodedIds (their spawn data stays intact) and only the chunk's
 *    shrub/grass visuals are rebuilt when the flood set changed; trees only record a root-zone
 *    flood depth (TreeFloodDepthCm, exposed via FExoPlantInfo::FloodDepthCm) for future damage work.
 */
void UVegetationSubsystem::TickFloodUpdate(float DeltaSeconds)
{
	if (!bWorldInitialized || FloodChunkOrder.Num() == 0)
	{
		return;
	}
	FloodUpdateAccumulator += FMath::Max(0.0f, DeltaSeconds);
	if (FloodUpdateAccumulator < FloodUpdateIntervalSeconds)
	{
		return;
	}
	FloodUpdateAccumulator = FMath::Min(FloodUpdateAccumulator - FloodUpdateIntervalSeconds, FloodUpdateIntervalSeconds);

	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		return;
	}
	// Stage 5.5: Water->GetStats() runs Sim.ComputeCounts() whenever the water sim mutated (flowing rivers mutate
	// every tick), which measured 3-5 ms per call and was paid on every flood tick. Sample it at most once per
	// second and cache the water cell count.
	FloodWaterStatsAge += FloodUpdateIntervalSeconds;
	if (CachedFloodWaterCells < 0 || FloodWaterStatsAge >= 1.0f)
	{
		FloodWaterStatsAge = 0.0f;
		CachedFloodWaterCells = Water->GetStats().WaterCells;
	}
	// Skip entirely while there is no live water and no plant is still marked flooded (restore pass).
	if (CachedFloodWaterCells <= 0)
	{
		int32 NumFlooded = TreeFloodDepthCm.Num();
		if (NumFlooded == 0)
		{
			for (const auto& Pair : Chunks)
			{
				NumFlooded += Pair.Value.FloodedIds.Num();
				if (NumFlooded > 0)
				{
					break;
				}
			}
		}
		if (NumFlooded == 0)
		{
			return;
		}
	}

	int32 PlantBudget = FloodPlantBudgetPerTick;
	int32 WetChunkBudget = FloodMaxWetChunksPerTick;
	int32 CheapProbeBudget = FloodMaxCheapProbesPerTick;
	const int32 MaxSteps = FloodChunkOrder.Num() * 2 + 8;
	int32 Steps = 0;
	// Stage 5.5: only chunks near the local focus need flood evaluation (see FloodMaxChunksFromFocus).
	FIntVector FocusChunk(INT32_MAX, INT32_MAX, INT32_MAX);
	if (const UExoChunkSubsystem* ChunksSub = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr)
	{
		if (ChunksSub->IsWorldInitialized())
		{
			const FVector FocusCm = ComputeViewFocusCm();
			const float Extent = static_cast<float>(FMath::Max(1, UExoWorldSettings::Get() ? UExoWorldSettings::Get()->ChunkCells : 32))
				* (UExoWorldSettings::Get() ? UExoWorldSettings::Get()->VoxelSizeCm : 100.0f);
			FocusChunk = FIntVector(FMath::FloorToInt(FocusCm.X / static_cast<double>(Extent)), FMath::FloorToInt(FocusCm.Y / static_cast<double>(Extent)), 0);
		}
	}
	while (PlantBudget > 0 && WetChunkBudget > 0 && CheapProbeBudget > 0 && Steps < MaxSteps)
	{
		++Steps;
		if (FloodChunkOrder.Num() == 0)
		{
			break;
		}
		if (FloodChunkCursor < 0 || FloodChunkCursor >= FloodChunkOrder.Num())
		{
			FloodChunkCursor = 0;
			FloodPlantCursor = 0;
		}
		const int64 Key = FloodChunkOrder[FloodChunkCursor];
		FChunkVegetationRuntime* Chunk = Chunks.Find(Key);
		if (!Chunk || !Chunk->Data.IsValid())
		{
			AdvanceFloodChunkCursor();
			continue;
		}
		if (FloodPlantCursor == 0 && FocusChunk.X != INT32_MAX
			&& (FMath::Abs(Chunk->Coord.X - FocusChunk.X) > FloodMaxChunksFromFocus || FMath::Abs(Chunk->Coord.Y - FocusChunk.Y) > FloodMaxChunksFromFocus))
		{
			AdvanceFloodChunkCursor(); // far from the player: skip without spending water-query budget
			continue;
		}
		const TArray<FExoGrassSpawn>& Grass = Chunk->Data->Grass;
		const TArray<FExoShrubSpawn>& Shrubs = Chunk->Data->Shrubs;
		const TArray<FExoTreeSpawn>& Trees = Chunk->Data->Trees;
		const int32 NGrass = Grass.Num();
		const int32 NShrub = Shrubs.Num();
		const int32 NTotal = NGrass + NShrub + Trees.Num();
		if (NTotal == 0)
		{
			AdvanceFloodChunkCursor();
			continue;
		}
		if (FloodPlantCursor < 0 || FloodPlantCursor > NTotal)
		{
			FloodPlantCursor = 0;
		}

		if (FloodPlantCursor == 0)
		{
			// Starting a fresh chunk pass: probe once. Chunks with no water nearby and nothing
			// currently flooded are skipped without any per-plant water query.
			const bool bHasFlooded = Chunk->FloodedIds.Num() > 0 || Chunk->FloodedTreeCount > 0;
			if (!bHasFlooded)
			{
				--CheapProbeBudget;
				if (!ChunkHasWaterNearby(*Water, *Chunk))
				{
					AdvanceFloodChunkCursor();
					continue;
				}
			}
		}
		if (FloodPlantCursor >= NTotal)
		{
			AdvanceFloodChunkCursor();
			continue;
		}
		--WetChunkBudget;

		struct FFloodChunkChange
		{
			int64 ChunkKey = 0;
			TArray<int32> GrassHide;
			TArray<int32> GrassShow;
			TArray<int32> ShrubHide;
			TArray<int32> ShrubShow;
		};
		TArray<FFloodChunkChange> Changes;
		auto GetChange = [&Changes](int64 InKey) -> FFloodChunkChange&
		{
			for (FFloodChunkChange& C : Changes)
			{
				if (C.ChunkKey == InKey)
				{
					return C;
				}
			}
			FFloodChunkChange& C = Changes.AddDefaulted_GetRef();
			C.ChunkKey = InKey;
			return C;
		};
		int32 P = FloodPlantCursor;
		for (; P < NTotal && PlantBudget > 0; ++P, --PlantBudget)
		{
			const bool bIsGrass = P < NGrass;
			const bool bIsShrub = !bIsGrass && P < NGrass + NShrub;
			FVector BasePos;
			uint64 Id = 0;
			if (bIsGrass)
			{
				const FExoGrassSpawn& Spawn = Grass[P];
				BasePos = Spawn.PosCm;
				Id = Spawn.Id;
			}
			else if (bIsShrub)
			{
				const FExoShrubSpawn& Spawn = Shrubs[P - NGrass];
				BasePos = Spawn.PosCm;
				Id = Spawn.Id;
			}
			else
			{
				const FExoTreeSpawn& Spawn = Trees[P - NGrass - NShrub];
				BasePos = Spawn.PosCm;
				Id = Spawn.Id;
			}
			float SurfaceZ = 0.0f;
			float Speed = 0.0f;
			uint8 Body = 0;
			const bool bWet = Water->GetColumnSurface(static_cast<float>(BasePos.X), static_cast<float>(BasePos.Y), SurfaceZ, Body, Speed);

			if (bIsGrass || bIsShrub)
			{
				const float HideAbove = bIsGrass ? GrassFloodHideAboveBaseCm : ShrubFloodHideAboveBaseCm;
				const bool bFlooded = bWet && SurfaceZ > static_cast<float>(BasePos.Z) + HideAbove;
				const bool bWasFlooded = Chunk->FloodedIds.Contains(Id);
				if (bFlooded != bWasFlooded)
				{
					if (bFlooded)
					{
						Chunk->FloodedIds.Add(Id);
					}
					else
					{
						Chunk->FloodedIds.Remove(Id);
					}
					// Stage 5.5: remember the exact plant so only this tuft/shrub is hidden or re-shown.
					FFloodChunkChange& Change = GetChange(Key);
					if (bIsGrass)
					{
						(bFlooded ? Change.GrassHide : Change.GrassShow).Add(P);
					}
					else
					{
						(bFlooded ? Change.ShrubHide : Change.ShrubShow).Add(P - NGrass);
					}
				}
			}
			else
			{
				// Trees: record the root-zone flood depth only (future prolonged-inundation damage hook).
				const float Depth = (bWet && SurfaceZ > static_cast<float>(BasePos.Z)) ? (SurfaceZ - static_cast<float>(BasePos.Z)) : 0.0f;
				const bool bWasFlooded = TreeFloodDepthCm.Contains(Id);
				if (Depth > 0.5f)
				{
					TreeFloodDepthCm.Add(Id, Depth);
					if (!bWasFlooded)
					{
						++Chunk->FloodedTreeCount;
					}
				}
				else if (bWasFlooded)
				{
					const float OldDepth = TreeFloodDepthCm.FindRef(Id);
					TreeFloodDepthCm.Remove(Id);
					if (OldDepth > 0.5f)
					{
						Chunk->FloodedTreeCount = FMath::Max(0, Chunk->FloodedTreeCount - 1);
					}
				}
			}
		}
		FloodPlantCursor = P;
		if (P >= NTotal)
		{
			AdvanceFloodChunkCursor();
		}
		// Stage 5.5: apply the visual hide/show of this chunk's changed plants now (batched, incremental).
		for (const FFloodChunkChange& Change : Changes)
		{
			if (Change.ChunkKey != Key)
			{
				continue;
			}
			if (!Change.GrassHide.Num() && !Change.GrassShow.Num() && !Change.ShrubHide.Num() && !Change.ShrubShow.Num())
			{
				continue;
			}
			FChunkVegetationRuntime* ChangeChunk = Chunks.Find(Key);
			if (ChangeChunk)
			{
				ApplyFloodVisualChanges(*ChangeChunk, Change.GrassHide, Change.GrassShow, Change.ShrubHide, Change.ShrubShow);
			}
		}
		Changes.Reset();
	}
}

// ============================================================================
// State helpers
// ============================================================================

UVegetationSubsystem::FPlantMod& UVegetationSubsystem::GetOrCreateMod(uint64 Id, const FLoadedPlant& Plant)
{
	if (FPlantMod* Existing = Mods.Find(Id))
	{
		return *Existing;
	}
	FPlantMod NewMod;
	NewMod.Health = Plant.MaxHealth;
	return Mods.Add(Id, NewMod);
}

const UVegetationSubsystem::FPlantMod* UVegetationSubsystem::FindMod(uint64 Id) const
{
	return Mods.Find(Id);
}

EVegetationState UVegetationSubsystem::ResolveState(const FLoadedPlant& Plant, const FPlantMod* Mod) const
{
	if (!Mod)
	{
		return EVegetationState::Standing;
	}
	if (Mod->State == EVegetationState::Removed || Mod->State == EVegetationState::Felled || Mod->State == EVegetationState::Falling)
	{
		return Mod->State;
	}
	const float Health = ResolveHealth(Plant, Mod);
	if (Health < Plant.MaxHealth - 0.01f)
	{
		return EVegetationState::Damaged;
	}
	if (Mod->bUnstable)
	{
		return EVegetationState::Unstable;
	}
	return EVegetationState::Standing;
}

float UVegetationSubsystem::ResolveHealth(const FLoadedPlant& Plant, const FPlantMod* Mod) const
{
	if (Mod && Mod->Health >= 0.0f)
	{
		return FMath::Clamp(Mod->Health, 0.0f, Plant.MaxHealth);
	}
	return Plant.MaxHealth;
}

FExoPlantInfo UVegetationSubsystem::MakePlantInfo(const FLoadedPlant& Plant, const FPlantMod* Mod) const
{
	FExoPlantInfo Info;
	Info.Id = Plant.Id;
	Info.Kind = Plant.Kind;
	Info.Species = Plant.Species;
	Info.Variant = Plant.Variant;
	Info.ChunkCoord = Plant.ChunkCoord;
	Info.State = ResolveState(Plant, Mod);
	Info.BasePositionCm = Plant.BasePos;
	Info.CurrentPositionCm = Plant.BasePos;
	Info.TrunkRadiusCm = Plant.TrunkRadiusCm;
	Info.HeightCm = Plant.HeightCm;
	Info.CenterOfMassHeightCm = Plant.HeightCm * (Plant.Kind == EVegetationKind::Tree ? 0.42f : 0.5f);
	Info.Health = ResolveHealth(Plant, Mod);
	Info.MaxHealth = Plant.MaxHealth;
	if (Mod)
	{
		Info.DamageStage = Mod->DamageStage;
		Info.LastHitHeightCm = Mod->LastHitHeightCm;
		Info.LastHitYawDegrees = Mod->LastHitYawDegrees;
		Info.FallYawDegrees = Mod->FallYawDegrees;
		Info.bUnstable = Mod->bUnstable || Mod->State == EVegetationState::Falling;
		Info.bFelledSettled = Mod->bHasFinal;
		Info.bBaselineEventApplied = Mod->State != EVegetationState::Standing || Mod->bUnstable || Mod->Health >= 0.0f;
		if (Mod->bHasFinal)
		{
			Info.CurrentPositionCm = Mod->FinalLocation;
		}
		else if (Mod->State == EVegetationState::Felled || Mod->State == EVegetationState::Falling)
		{
			Info.CurrentPositionCm = Plant.BasePos + VectorFromYawDeg(Mod->FallYawDegrees) * (Plant.HeightCm * 0.45f);
		}
	}
	Info.FallDirection = VectorFromYawDeg(Info.FallYawDegrees > 0.0f || Info.State == EVegetationState::Felled || Info.State == EVegetationState::Falling ? Info.FallYawDegrees : 0.0f);
	// Stage 3: root-zone flood depth from the last flood sweep (trees; 0 when dry).
	if (Plant.Kind == EVegetationKind::Tree)
	{
		Info.FloodDepthCm = TreeFloodDepthCm.FindRef(Plant.Id);
	}
	return Info;
}

bool UVegetationSubsystem::GetPlantInfo(uint64 Id, FExoPlantInfo& OutInfo) const
{
	const FLoadedPlant* Plant = LoadedPlants.Find(Id);
	if (!Plant)
	{
		return false;
	}
	OutInfo = MakePlantInfo(*Plant, Mods.Find(Id));
	return true;
}

// ============================================================================
// Queries / targeting
// ============================================================================

bool UVegetationSubsystem::TraceAxeTarget(const FVector& OriginCm, const FVector& Direction, float MaxDistanceCm, FExoAxeTarget& OutTarget) const
{
	OutTarget = FExoAxeTarget();
	if (!bWorldInitialized || MaxDistanceCm <= 0.0f)
	{
		return false;
	}
	FVector Dir = Direction;
	if (!Dir.Normalize())
	{
		return false;
	}

	bool bFound = false;
	float BestT = MaxDistanceCm;
	for (const auto& Pair : LoadedPlants)
	{
		const FLoadedPlant& Plant = Pair.Value;
		// Stage 4: only shrubs are axe targets in this subsystem (old trees are disabled; Agent ALDER
		// owns tree hit detection in the new Black Alder tree system).
		if (Plant.Kind != EVegetationKind::Shrub)
		{
			continue;
		}
		const FPlantMod* Mod = Mods.Find(Plant.Id);
		const EVegetationState State = ResolveState(Plant, Mod);
		if (State == EVegetationState::Felled || State == EVegetationState::Falling || State == EVegetationState::Removed)
		{
			continue;
		}
		// Stage 4: shrub hit bounds follow the Light Foliage bush sizes (up to ~4 m wide / 2.3 m tall
		// after species scale); the ray proxy is the inner foliage capsule.
		const float Radius = FMath::Clamp(Plant.TrunkRadiusCm * 0.85f + 5.0f, 20.0f, 150.0f);
		const float Height = FMath::Min(Plant.HeightCm, 240.0f);
		float T = 0.0f;
		FVector Point;
		FVector Normal;
		if (RayVsVerticalCylinder(OriginCm, Dir, Plant.BasePos, Radius, Height, BestT, T, Point, Normal) && T < BestT)
		{
			BestT = T;
			bFound = true;
			OutTarget.bHit = true;
			OutTarget.Id = Plant.Id;
			OutTarget.Kind = Plant.Kind;
			OutTarget.Species = Plant.Species;
			OutTarget.ChunkCoord = Plant.ChunkCoord;
			OutTarget.HitPointCm = Point;
			OutTarget.HitNormal = Normal;
			OutTarget.DistanceCm = T;
			OutTarget.Health = ResolveHealth(Plant, Mod);
			OutTarget.MaxHealth = Plant.MaxHealth;
		}
	}
	return bFound;
}

bool UVegetationSubsystem::FindNearestTree(const FVector& PositionCm, float MaxDistanceCm, FExoAxeTarget& OutTarget) const
{
	// Stage 4 (Agent LF): no old trees exist in this subsystem anymore -> no tree target.
	(void)PositionCm; (void)MaxDistanceCm;
	OutTarget = FExoAxeTarget();
#if 0 // Stage 4: old tree query disabled (no old trees in this subsystem)
	bool bFound = false;
	double BestDistSq = static_cast<double>(MaxDistanceCm) * MaxDistanceCm;
	for (const auto& Pair : LoadedPlants)
	{
		const FLoadedPlant& Plant = Pair.Value;
		if (Plant.Kind != EVegetationKind::Tree)
		{
			continue;
		}
		const FPlantMod* Mod = Mods.Find(Plant.Id);
		const EVegetationState State = ResolveState(Plant, Mod);
		if (State == EVegetationState::Felled || State == EVegetationState::Falling || State == EVegetationState::Removed)
		{
			continue;
		}
		const FVector ToTree = Plant.BasePos - PositionCm;
		const double DistSq = ToTree.X * ToTree.X + ToTree.Y * ToTree.Y;
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			bFound = true;
			OutTarget.bHit = true;
			OutTarget.Id = Plant.Id;
			OutTarget.Kind = EVegetationKind::Tree;
			OutTarget.Species = Plant.Species;
			OutTarget.ChunkCoord = Plant.ChunkCoord;
			OutTarget.HitPointCm = Plant.BasePos + FVector(0.0, 0.0, FMath::Clamp(Plant.HeightCm * 0.35f, 45.0f, 130.0f));
			OutTarget.HitNormal = FVector(ToTree.X, ToTree.Y, 0.0).GetSafeNormal();
			OutTarget.DistanceCm = static_cast<float>(FMath::Sqrt(DistSq));
			OutTarget.Health = ResolveHealth(Plant, Mod);
			OutTarget.MaxHealth = Plant.MaxHealth;
		}
	}
	return bFound;
#endif
	return false;
}

bool UVegetationSubsystem::QuerySdfCm(const FVector& P, float& OutSdfCm) const
{
	if (UExoChunkSubsystem* ChunksSub = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr)
	{
		if (ChunksSub->SampleLoadedSdfCm(P, OutSdfCm))
		{
			return true;
		}
		if (ChunksSub->IsWorldInitialized())
		{
			float SdfM = 0.0f;
			EExoMaterial Mat = EExoMaterial::Air;
			ChunksSub->GetGenerator().SampleField(P, SdfM, Mat);
			OutSdfCm = SdfM * 100.0f;
			return true;
		}
	}
	return false;
}

bool UVegetationSubsystem::HasGroundNear(float X, float Y, float RefZ, float RangeCm, float& OutGroundZ) const
{
	const float Step = 25.0f;
	float AboveZ = RefZ + RangeCm;
	float SdfAbove = 0.0f;
	if (!QuerySdfCm(FVector(X, Y, AboveZ), SdfAbove))
	{
		return false;
	}
	if (SdfAbove < 0.0f)
	{
		// Solid already at the top of the probe range (wall / elevated rock): counts as support.
		OutGroundZ = AboveZ;
		return true;
	}
	for (float Z = AboveZ - Step; Z >= RefZ - RangeCm; Z -= Step)
	{
		float Sdf = 0.0f;
		if (!QuerySdfCm(FVector(X, Y, Z), Sdf))
		{
			return false;
		}
		if (Sdf < 0.0f)
		{
			// Linear refinement between the last air sample (Z + Step) and this solid sample.
			const float T = SdfAbove / FMath::Max(1e-3f, SdfAbove - Sdf);
			OutGroundZ = FMath::Lerp(Z + Step, Z, T);
			return true;
		}
		SdfAbove = Sdf;
	}
	return false;
}

float UVegetationSubsystem::TopGroundZAt(float X, float Y, float RefZ) const
{
	const float StartZ = RefZ + 1200.0f;
	const float EndZ = RefZ - 900.0f;
	const float Step = 40.0f;
	float PrevZ = StartZ;
	float PrevSdf = 0.0f;
	if (!QuerySdfCm(FVector(X, Y, StartZ), PrevSdf))
	{
		return RefZ;
	}
	bool bHasPrev = true;
	if (PrevSdf < 0.0f)
	{
		return StartZ;
	}
	for (float Z = StartZ - Step; Z >= EndZ; Z -= Step)
	{
		float Sdf = 0.0f;
		if (!QuerySdfCm(FVector(X, Y, Z), Sdf))
		{
			return RefZ;
		}
		if (Sdf < 0.0f && bHasPrev)
		{
			const float T = PrevSdf / FMath::Max(1e-3f, PrevSdf - Sdf);
			return FMath::Lerp(PrevZ, Z, T);
		}
		PrevZ = Z;
		PrevSdf = Sdf;
	}
	return RefZ;
}

bool UVegetationSubsystem::ComputeFelledRestTransform(EVegetationSpecies Species, float TreeHeightCm, float TrunkRadiusCm, const FVector& BasePositionCm, float FallYawDegrees, FVector& OutLocationCm, FRotator& OutRotation) const
{
	// STAGE 2.5 — terrain-aware felled rest pose with slight soil bedding (no floating butt, no lift pop).
	//
	// Pure SDF sampling, deterministic on server and clients (same function, same inputs):
	//   * the butt stays at the old base XY and beds onto the ground at BedFrac * radius (root disc
	//     slightly dug in, trunk axis at ~0.45 R above ground);
	//   * the trunk pitch follows a lower-trunk-weighted least-squares line through the ground profile
	//     ahead of the tree (two-pass probe: far stations are probed around the coarse-predicted
	//     elevation so steep hills stay inside TopGroundZAt's probe window);
	//   * the line is then lifted (capped at MaxButtLift so the root never floats) and/or pitched up just
	//     enough that the rigid trunk clears every station by BedFrac * local radius (never buried in
	//     bumps / rising hillsides);
	//   * downhill pitch is limited so the crown does not point steeply into a slope.
	// The returned rotation maps local +Z onto (D, Slope); AExoTreeActor always animates towards exactly
	// this transform, and SnapFelled / persistence replay use the same function.
	const float H = FMath::Clamp(TreeHeightCm, 80.0f, 6000.0f);
	const float Rg = FMath::Clamp(TrunkRadiusCm, 4.0f, 200.0f);
	const FVector D = VectorFromYawDeg(FallYawDegrees);
	const float Length = FMath::Clamp(H * 0.86f, 320.0f, 2600.0f);

	// Local trunk radius used for bedding clearance: full butt radius -> ~0.55 * radius toward the crown.
	auto RadiusAt = [Rg, H](float Scm) -> float
	{
		const float T = FMath::Clamp(Scm / FMath::Max(1.0f, 0.55f * H), 0.0f, 1.0f);
		return Rg * (1.0f - 0.45f * T);
	};
	// Fraction of the local trunk radius kept above ground: 0.45 => the lower ~55 % of the butt is
	// bedded into the soil and the trunk lies on / slightly in the ground along its length.
	const float BedFrac = 0.45f;
	const float MaxButtLift = 0.55f * Rg;
	const float MinSlope = -0.34f;
	const float MaxSlope = 0.36f;

	auto ProbeAt = [this, &BasePositionCm, &D, Length](float S, float RefZ) -> float
	{
		return TopGroundZAt(static_cast<float>(BasePositionCm.X + D.X * S * Length), static_cast<float>(BasePositionCm.Y + D.Y * S * Length), RefZ);
	};

	// Pass 1: coarse slope around the base (probe window centred on the old base height).
	const float G0 = ProbeAt(0.0f, static_cast<float>(BasePositionCm.Z));
	const float GMid = ProbeAt(0.45f, G0);
	const float CoarseSlope = FMath::Clamp((GMid - G0) / FMath::Max(1.0f, 0.45f * Length), -0.60f, 0.60f);

	// Pass 2: probe every station around the coarse-predicted elevation.
	constexpr int32 NumStations = 12;
	float Ground[NumStations + 1];
	for (int32 i = 0; i <= NumStations; ++i)
	{
		const float S = static_cast<float>(i) / static_cast<float>(NumStations);
		Ground[i] = (i == 0) ? G0 : ProbeAt(S, G0 + CoarseSlope * S * Length);
	}

	// Desired axis height above ground at every station: ground + bedded clearance. Lower-trunk
	// weighting (1 / (1 + s / 350 cm)) makes the trunk hug the ground near the butt where it rests.
	float Desired[NumStations + 1];
	float SumW = 0.0f, SumWS = 0.0f, SumWE = 0.0f, SumWSS = 0.0f, SumWSE = 0.0f;
	for (int32 i = 0; i <= NumStations; ++i)
	{
		const float S = static_cast<float>(i) / static_cast<float>(NumStations);
		const float Scm = S * Length;
		Desired[i] = Ground[i] + BedFrac * RadiusAt(Scm);
		const float W = 1.0f / (1.0f + Scm / 350.0f);
		SumW += W;
		SumWS += W * Scm;
		SumWE += W * Desired[i];
		SumWSS += W * Scm * Scm;
		SumWSE += W * Scm * Desired[i];
	}
	const float Denom = SumW * SumWSS - SumWS * SumWS;
	float Slope = Denom > 1e-3f ? (SumW * SumWSE - SumWS * SumWE) / Denom : CoarseSlope;
	Slope = FMath::Clamp(Slope, MinSlope, MaxSlope);

	// Butt (station 0) sits exactly at its bedded height; clear bumps / hillsides from there.
	float RootZ = Desired[0];
	{
		// 1) Lift the whole line for nearby bumps, capped so the root disc never floats.
		float NeedLift = 0.0f;
		for (int32 i = 1; i <= NumStations; ++i)
		{
			const float Scm = (static_cast<float>(i) / static_cast<float>(NumStations)) * Length;
			NeedLift = FMath::Max(NeedLift, Desired[i] - (RootZ + Slope * Scm));
		}
		if (NeedLift > 0.0f)
		{
			RootZ += FMath::Min(NeedLift, MaxButtLift);
		}
		// 2) Pitch up toward whatever still is not cleared (hillside / big rise further away).
		float NeedSlope = Slope;
		for (int32 i = 1; i <= NumStations; ++i)
		{
			const float Scm = (static_cast<float>(i) / static_cast<float>(NumStations)) * Length;
			NeedSlope = FMath::Max(NeedSlope, (Desired[i] - RootZ) / FMath::Max(1.0f, Scm));
		}
		Slope = FMath::Clamp(NeedSlope, MinSlope, MaxSlope);
		// 3) Final capped lift if the slope clamp left a near-field bump (RootZ never exceeds the cap).
		float FinalLift = 0.0f;
		for (int32 i = 1; i <= NumStations; ++i)
		{
			const float Scm = (static_cast<float>(i) / static_cast<float>(NumStations)) * Length;
			FinalLift = FMath::Max(FinalLift, Desired[i] - (RootZ + Slope * Scm));
		}
		if (FinalLift > 0.0f)
		{
			RootZ = FMath::Min(RootZ + FinalLift, Desired[0] + MaxButtLift);
		}
	}

	// Rotation that maps local +Z (tree up) onto the terrain-following trunk direction.
	FVector D3(D.X, D.Y, Slope);
	D3.Normalize();
	FVector Axis = FVector::CrossProduct(FVector::UpVector, D3);
	if (!Axis.Normalize())
	{
		Axis = FVector(0.0, 1.0, 0.0);
	}
	const float Angle = FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(FVector::UpVector, D3)), -1.0f, 1.0f));
	const FQuat Q(Axis, Angle);

	OutLocationCm = FVector(BasePositionCm.X, BasePositionCm.Y, RootZ);
	OutRotation = Q.Rotator();
	return true;
}

// ============================================================================
// Visual synchronisation for damaged / felled trees
// ============================================================================

AExoTreeActor* UVegetationSubsystem::FindTreeActor(uint64 TreeId) const
{
	if (const TObjectPtr<AExoTreeActor>* Found = TreeActors.Find(TreeId))
	{
		return Found->Get();
	}
	return nullptr;
}

void UVegetationSubsystem::RemoveTreeActor(uint64 TreeId)
{
	FallingActors.Remove(TreeId);
	if (TObjectPtr<AExoTreeActor>* Found = TreeActors.Find(TreeId))
	{
		if (AExoTreeActor* Actor = Found->Get())
		{
			Actor->Destroy();
		}
		TreeActors.Remove(TreeId);
	}
}

void UVegetationSubsystem::RemoveTreeVisualsById(uint64 TreeId)
{
	const int64* KeyPtr = PlantChunkKeys.Find(TreeId);
	if (!KeyPtr)
	{
		return;
	}
	FChunkVegetationRuntime* Runtime = Chunks.Find(*KeyPtr);
	if (!Runtime)
	{
		return;
	}
	if (TArray<uint64>* Handles = Runtime->TreeHandlesById.Find(TreeId))
	{
		if (WorldActor)
		{
			WorldActor->RemoveVisuals(*Handles);
		}
		Runtime->TreeHandlesById.Remove(TreeId);
		Runtime->TreeVisualHandles.RemoveAll([Handles](uint64 H) { return Handles->Contains(H); });
		Runtime->VisualTreeCount = FMath::Max(0, Runtime->VisualTreeCount - 1);
	}
}

void UVegetationSubsystem::RemoveShrubVisualsById(uint64 ShrubId)
{
	const int64* KeyPtr = PlantChunkKeys.Find(ShrubId);
	if (!KeyPtr)
	{
		return;
	}
	FChunkVegetationRuntime* Runtime = Chunks.Find(*KeyPtr);
	if (!Runtime)
	{
		return;
	}
	if (TArray<uint64>* Handles = Runtime->ShrubHandlesById.Find(ShrubId))
	{
		if (WorldActor)
		{
			WorldActor->RemoveVisuals(*Handles);
		}
		Runtime->ShrubHandlesById.Remove(ShrubId);
		Runtime->ShrubVisualHandles.RemoveAll([Handles](uint64 H) { return Handles->Contains(H); });
		Runtime->VisualShrubCount = FMath::Max(0, Runtime->VisualShrubCount - 1);
	}
}

void UVegetationSubsystem::SyncTreeActor(uint64 TreeId, bool bPlayEffects, bool bLiveFall)
{
	// Stage 4: old tree actors disabled (Agent LF)
	// Stage 4 (Agent LF): old AExoTreeActor tree visuals are disabled — this subsystem never spawns
	// old tree actors anymore. Agent ALDER owns the new Black Alder tree system under Trees/.
	(void)TreeId;
	(void)bPlayEffects;
	(void)bLiveFall;
	return;
}
#if 0 // Stage 4: old tree actor body disabled (kept for reference only; not compiled)
	const FLoadedPlant* PlantPtr = LoadedPlants.Find(TreeId);
	if (!PlantPtr)
	{
		return;
	}
	const FLoadedPlant& Plant = *PlantPtr;
	FPlantMod* Mod = Mods.Find(TreeId);

	if (!PassesDensityFilter(TreeId, EVegetationKind::Tree))
	{
		RemoveTreeActor(TreeId);
		return;
	}

	const EVegetationState State = ResolveState(Plant, Mod);
	if (State == EVegetationState::Removed)
	{
		RemoveTreeActor(TreeId);
		return;
	}

	const float MaxHealth = Plant.MaxHealth;
	const float Health = ResolveHealth(Plant, Mod);
	const uint8 Stage = Mod ? Mod->DamageStage : 0;
	const float HitH = Mod ? Mod->LastHitHeightCm : 0.0f;
	const float HitYaw = Mod ? Mod->LastHitYawDegrees : 0.0f;

	AExoTreeActor* Actor = FindTreeActor(TreeId);
	auto EnsureActor = [&]() -> AExoTreeActor*
	{
		if (Actor)
		{
			return Actor;
		}
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Actor = GetWorld()->SpawnActor<AExoTreeActor>(AExoTreeActor::StaticClass(), Plant.BasePos, FRotator(0.0f, Plant.Yaw, 0.0f), Params);
		if (!Actor)
		{
			UE_LOG(LogExoWorld, Error, TEXT("Vegetation: failed to spawn AExoTreeActor for tree %llu."), static_cast<unsigned long long>(TreeId));
			return nullptr;
		}
		Actor->SetOnSettled([this](AExoTreeActor* InActor, uint64 InId, const FVector& FinalLoc, const FRotator& FinalRot)
		{
			HandleFallSettled(InActor, InId, FinalLoc, FinalRot);
		});
		TreeActors.Add(TreeId, Actor);
		return Actor;
	};

	const bool bFinalFelled = (Mod && Mod->State == EVegetationState::Felled && Mod->bHasFinal);
	if (bFinalFelled)
	{
		bool bNewActor = false;
		if (!Actor)
		{
			Actor = EnsureActor();
			bNewActor = true;
		}
		if (!Actor)
		{
			return;
		}
		if (bNewActor)
		{
			Actor->InitStanding(TreeId, static_cast<uint8>(Plant.Species), Plant.Variant, Plant.BasePos, Plant.Yaw, Plant.Scale, Plant.HeightCm, Plant.TrunkRadiusCm, MaxHealth, 0.0f, 4, HitH, HitYaw);
		}
		const FRotator FinalRot(Mod->FinalPitch, Mod->FinalYaw, Mod->FinalRoll);
		const bool bPlayImpact = bPlayEffects && !bNewActor && !Actor->IsFelledNow();
		Actor->SnapFelled(TreeId, static_cast<uint8>(Plant.Species), Plant.Variant, Mod->FinalLocation, FinalRot, Plant.Scale, bPlayImpact);
		FallingActors.Remove(TreeId);
		return;
	}

	if (State == EVegetationState::Falling || (Mod && Mod->State == EVegetationState::Felled && !Mod->bHasFinal))
	{
		if (Actor && Actor->IsFelledNow())
		{
			// The actor already settled locally (e.g. client finished playing a fall before the server
			// Settled event arrived). Wait for the authoritative final transform.
			return;
		}
		bool bNewActor = false;
		if (!Actor)
		{
			Actor = EnsureActor();
			bNewActor = true;
		}
		if (!Actor)
		{
			return;
		}
		if (bNewActor)
		{
			Actor->InitStanding(TreeId, static_cast<uint8>(Plant.Species), Plant.Variant, Plant.BasePos, Plant.Yaw, Plant.Scale, Plant.HeightCm, Plant.TrunkRadiusCm, MaxHealth, 0.0f, 4, HitH, HitYaw);
		}
		if (!Actor->IsFallingNow())
		{
			const float FallYaw = Mod ? Mod->FallYawDegrees : 0.0f;
			const uint8 Cause = Mod ? Mod->Cause : 0;
			Actor->BeginFalling(TreeId, static_cast<uint8>(Plant.Species), Plant.Variant, Plant.BasePos, Plant.Yaw, Plant.Scale, Plant.HeightCm, Plant.TrunkRadiusCm, FallYaw, Cause, bPlayEffects);
		}
		FallingActors.Add(TreeId, Actor);
		return;
	}

	// Standing / unstable / damaged tree.
	if (Health >= MaxHealth - 0.01f)
	{
		return;
	}
	bool bNewActor = false;
	if (!Actor)
	{
		Actor = EnsureActor();
		bNewActor = true;
	}
	if (!Actor)
	{
		return;
	}
	if (bNewActor)
	{
		Actor->InitStanding(TreeId, static_cast<uint8>(Plant.Species), Plant.Variant, Plant.BasePos, Plant.Yaw, Plant.Scale, Plant.HeightCm, Plant.TrunkRadiusCm, MaxHealth, Health, Stage, HitH, HitYaw);
	}
	Actor->ApplyDamageVisual(Health, MaxHealth, Stage, HitH, HitYaw, bPlayEffects);
}
#endif // Stage 4: old tree actor body disabled

void UVegetationSubsystem::HandleFallSettled(AExoTreeActor* Actor, uint64 TreeId, const FVector& FinalLocation, const FRotator& FinalRotation)
{
	FallingActors.Remove(TreeId);
	const FLoadedPlant* Plant = LoadedPlants.Find(TreeId);
	if (!Plant)
	{
		return;
	}
	FPlantMod& Mod = Mods.FindOrAdd(TreeId);
	const bool bWasFinal = Mod.bHasFinal;
	Mod.State = EVegetationState::Felled;
	Mod.Health = 0.0f;
	Mod.bHasFinal = true;
	Mod.FinalLocation = FinalLocation;
	Mod.FinalYaw = FinalRotation.Yaw;
	Mod.FinalPitch = FinalRotation.Pitch;
	Mod.FinalRoll = FinalRotation.Roll;

	UE_LOG(LogExoWorld, Verbose, TEXT("Tree %llu settled at (%.0f, %.0f, %.0f) yaw %.1f pitch %.1f roll %.1f (auth=%d)."),
		static_cast<unsigned long long>(TreeId), FinalLocation.X, FinalLocation.Y, FinalLocation.Z, FinalRotation.Yaw, FinalRotation.Pitch, FinalRotation.Roll, bAuthoritative ? 1 : 0);

	if (bAuthoritative && !bWasFinal)
	{
		FExoVegEvent Ev;
		FillEventCommon(Ev, *Plant);
		Ev.Type = static_cast<uint8>(EVegEventType::Settled);
		Ev.TargetKind = static_cast<uint8>(EVegTargetKind::Tree);
		Ev.Health = 0.0f;
		Ev.FallYawDegrees = Mod.FallYawDegrees;
		Ev.SetFinalTransform(FinalLocation, FinalRotation.Yaw, FinalRotation.Pitch, FinalRotation.Roll);
		TArray<FExoVegEvent> Events;
		Events.Add(Ev);
		SubmitEventsToManager(Events);
	}
}

void UVegetationSubsystem::FillEventCommon(FExoVegEvent& Ev, const FLoadedPlant& Plant) const
{
	Ev.Id = Plant.Id;
	Ev.ChunkCoord = Plant.ChunkCoord;
	Ev.Species = static_cast<uint8>(Plant.Species);
	Ev.TargetKind = static_cast<uint8>(Plant.Kind == EVegetationKind::Shrub ? EVegTargetKind::Shrub : EVegTargetKind::Tree);
}

void UVegetationSubsystem::SubmitEventsToManager(TArray<FExoVegEvent>& Events)
{
	if (!bAuthoritative || Events.Num() == 0 || !GetWorld())
	{
		return;
	}
	if (AExoWorldManager* Manager = AExoWorldManager::Find(GetWorld()))
	{
		Manager->SubmitVegetationEvents(Events);
	}
}

void UVegetationSubsystem::StartFellingServer(const FLoadedPlant& Plant, FPlantMod& Mod, float FallYawDegrees, uint8 Cause, TArray<FExoVegEvent>& OutEvents)
{
	// Stage 4 (Agent LF): old tree felling is disabled (no old trees exist in this subsystem).
	(void)Plant; (void)Mod; (void)FallYawDegrees; (void)Cause; (void)OutEvents;
	return;
}
#if 0 // Stage 4: old tree felling body disabled
void OldFellingBody()
{
	FLoadedPlant& Plant = *static_cast<FLoadedPlant*>(nullptr); FPlantMod& Mod = *static_cast<FPlantMod*>(nullptr); TArray<FExoVegEvent>& OutEvents = *static_cast<TArray<FExoVegEvent>*>(nullptr);
	Mod.State = EVegetationState::Falling;
	Mod.Health = 0.0f;
	Mod.FallYawDegrees = FallYawDegrees;
	Mod.bHasFinal = false;
	Mod.Cause = Cause;
	Mod.DamageStage = 4;
	Mod.bUnstable = true;

	RemoveTreeVisualsById(Plant.Id);

	FExoVegEvent Ev;
	FillEventCommon(Ev, Plant);
	Ev.Type = static_cast<uint8>(EVegEventType::Fell);
	Ev.TargetKind = static_cast<uint8>(EVegTargetKind::Tree);
	Ev.Cause = Cause;
	Ev.Health = 0.0f;
	Ev.Stage = 4;
	Ev.FallYawDegrees = FallYawDegrees;
	Ev.HitHeightCm = Mod.LastHitHeightCm;
	Ev.HitYawDegrees = Mod.LastHitYawDegrees;
	OutEvents.Add(Ev);

	SyncTreeActor(Plant.Id, true, true);
}
#endif // Stage 4: old tree felling body disabled

bool UVegetationSubsystem::AuthoritativeAxeHit(uint64 TargetId, EVegTargetKind Kind, const FVector& HitPointCm, const FVector& HitDirectionCm, float Damage, uint8 HitSeed)
{
	if (!bAuthoritative || !bWorldInitialized || TargetId == 0)
	{
		return false;
	}
	FLoadedPlant* PlantPtr = LoadedPlants.Find(TargetId);
	if (!PlantPtr)
	{
		return false;
	}
	const FLoadedPlant& Plant = *PlantPtr;
	// Stage 4: only shrubs are valid axe targets here; tree hits are a safe no-op (Agent ALDER owns the
	// new Black Alder tree chopping system).
	if (Kind == EVegTargetKind::Tree || Plant.Kind != EVegetationKind::Shrub)
	{
		return false;
	}
	const EVegTargetKind PlantKind = EVegTargetKind::Shrub;
	if (PlantKind != Kind)
	{
		return false;
	}

	FPlantMod* ExistingMod = Mods.Find(TargetId);
	const EVegetationState StateBefore = ResolveState(Plant, ExistingMod);
	if (StateBefore == EVegetationState::Felled || StateBefore == EVegetationState::Falling || StateBefore == EVegetationState::Removed)
	{
		return false;
	}

	FPlantMod& Mod = GetOrCreateMod(TargetId, Plant);
	Mod.Health = ResolveHealth(Plant, &Mod);
	const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::Get(Plant.Species);

	FVector HitDir = HitDirectionCm;
	if (!HitDir.Normalize())
	{
		HitDir = FVector::ForwardVector;
	}
	const FVector Delta = HitPointCm - Plant.BasePos;
	float HitYaw = YawFromVectorXY(Delta);
	if (Delta.X * Delta.X + Delta.Y * Delta.Y < 9.0)
	{
		HitYaw = YawFromVectorXY(HitDir);
	}
	const float MaxHitHeight = Plant.Kind == EVegetationKind::Shrub ? FMath::Max(30.0f, Plant.HeightCm * 0.8f) : FMath::Max(45.0f, Plant.HeightCm - 100.0f);
	const float HitHeight = FMath::Clamp(static_cast<float>(HitPointCm.Z - Plant.BasePos.Z), 20.0f, MaxHitHeight);
	const float EffectiveDamage = FMath::Max(0.1f, Damage) * FMath::Max(0.1f, Def.AxeDamageScale);
	const float NewHealth = FMath::Max(0.0f, Mod.Health - EffectiveDamage);
	Mod.Health = NewHealth;
	Mod.LastHitHeightCm = HitHeight;
	Mod.LastHitYawDegrees = HitYaw;
	const float Frac = Plant.MaxHealth > 0.0f ? NewHealth / Plant.MaxHealth : 0.0f;

	TArray<FExoVegEvent> Events;

	if (NewHealth > 0.0f)
	{
		Mod.DamageStage = static_cast<uint8>(FMath::Clamp(FMath::CeilToInt((1.0f - Frac) * 4.0f), 1, 4));
		FExoVegEvent Ev;
		FillEventCommon(Ev, Plant);
		Ev.Type = static_cast<uint8>(EVegEventType::Damage);
		Ev.Cause = static_cast<uint8>(EVegRemovalCause::Chopped);
		Ev.Health = NewHealth;
		Ev.Stage = Mod.DamageStage;
		Ev.HitHeightCm = HitHeight;
		Ev.HitYawDegrees = HitYaw;
		Ev.FallYawDegrees = 0.0f;
		Events.Add(Ev);

		if (Plant.Kind == EVegetationKind::Tree)
		{
			SyncTreeActor(TargetId, true, false);
		}
		SubmitEventsToManager(Events);
		return true;
	}

	// Fatal hit.
	if (Plant.Kind == EVegetationKind::Shrub)
	{
		Mod.State = EVegetationState::Removed;
		Mod.Health = 0.0f;
		Mod.Cause = static_cast<uint8>(EVegRemovalCause::Chopped);
		RemoveShrubVisualsById(TargetId);
		FExoVegEvent Ev;
		FillEventCommon(Ev, Plant);
		Ev.Type = static_cast<uint8>(EVegEventType::ShrubRemoved);
		Ev.Cause = static_cast<uint8>(EVegRemovalCause::Chopped);
		Ev.Health = 0.0f;
		Ev.HitHeightCm = HitHeight;
		Ev.HitYawDegrees = HitYaw;
		Events.Add(Ev);
		SubmitEventsToManager(Events);
		return true;
	}

	// Direction: the tree tips along the horizontal swing direction, with a deterministic wobble
	// seeded from the plant ID so a line of identical hits does not fell every tree at the same angle.
	const float Wobble = (static_cast<float>(DensityHash01(TargetId ^ 0x9E3779B97F4A7C15ULL)) * 36.0f) - 18.0f;
	const FVector DirXY(HitDir.X, HitDir.Y, 0.0);
	float FallYaw;
	if (DirXY.SizeSquared() > 0.04)
	{
		FallYaw = YawFromVectorXY(DirXY) + Wobble;
	}
	else
	{
		FallYaw = HitYaw + 180.0f + Wobble;
	}
	Mod.DamageStage = 4;
	StartFellingServer(Plant, Mod, FallYaw, static_cast<uint8>(EVegRemovalCause::Chopped), Events);
	SubmitEventsToManager(Events);
	return true;
}

// ============================================================================
// Root support / terrain edits
// ============================================================================

bool UVegetationSubsystem::EvaluateTreeSupport(const FLoadedPlant& Plant, int32& OutSolidSupports, int32& OutTotalSupports) const
{
	OutTotalSupports = TreeSupportPoints;
	OutSolidSupports = 0;
	const float Radius = FMath::Clamp(Plant.TrunkRadiusCm * 2.2f, 70.0f, 180.0f);
	float GZ = 0.0f;
	if (HasGroundNear(static_cast<float>(Plant.BasePos.X), static_cast<float>(Plant.BasePos.Y), static_cast<float>(Plant.BasePos.Z), 135.0f, GZ))
	{
		++OutSolidSupports;
	}
	for (int32 i = 0; i < 8; ++i)
	{
		const float Ang = (static_cast<float>(i) / 8.0f) * 2.0f * PI;
		const float X = static_cast<float>(Plant.BasePos.X) + FMath::Cos(Ang) * Radius;
		const float Y = static_cast<float>(Plant.BasePos.Y) + FMath::Sin(Ang) * Radius;
		if (HasGroundNear(X, Y, static_cast<float>(Plant.BasePos.Z), 135.0f, GZ))
		{
			++OutSolidSupports;
		}
	}
	return static_cast<float>(OutSolidSupports) > TreeUnstableSupportThreshold;
}

bool UVegetationSubsystem::EvaluateShrubSupport(const FLoadedPlant& Plant) const
{
	const float Radius = FMath::Clamp(Plant.TrunkRadiusCm * 0.55f, 28.0f, 90.0f);
	int32 Solid = 0;
	float GZ = 0.0f;
	if (HasGroundNear(static_cast<float>(Plant.BasePos.X), static_cast<float>(Plant.BasePos.Y), static_cast<float>(Plant.BasePos.Z), 115.0f, GZ))
	{
		++Solid;
	}
	for (int32 i = 0; i < 4; ++i)
	{
		const float Ang = (static_cast<float>(i) / 4.0f) * 2.0f * PI + 0.55f;
		if (HasGroundNear(static_cast<float>(Plant.BasePos.X) + FMath::Cos(Ang) * Radius, static_cast<float>(Plant.BasePos.Y) + FMath::Sin(Ang) * Radius, static_cast<float>(Plant.BasePos.Z), 115.0f, GZ))
		{
			++Solid;
		}
	}
	return Solid >= 3;
}

FVector UVegetationSubsystem::ComputeFallYawDirection(uint64 Id, const FVector& BasePos, float HitYawDegrees, bool bHasHitDirection) const
{
	const float Wobble = (static_cast<float>(DensityHash01(Id ^ 0xA5A5A5A5A5A5A5A5ULL)) * 40.0f) - 20.0f;
	return VectorFromYawDeg(HitYawDegrees + (bHasHitDirection ? 0.0f : 180.0f) + Wobble);
}

// ============================================================================
// Stage 3.2: terrain-edit grass refresh (grass follows the edited surface)
// ============================================================================

void UVegetationSubsystem::OnTerrainEdited(const TArray<FExoDigOp>& Ops)
{
	if (!bWorldInitialized || Ops.Num() == 0)
	{
		return;
	}
	QueueGrassRegenForOps(Ops);
	FloodUpdateAccumulator = FloodUpdateIntervalSeconds;
}

void UVegetationSubsystem::QueueGrassRegenForOps(const TArray<FExoDigOp>& Ops)
{
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 Cells = Settings ? Settings->ChunkCells : 32;
	const float Voxel = Settings ? Settings->VoxelSizeCm : 100.0f;
	const float Extent = static_cast<float>(FMath::Max(1, Cells)) * Voxel;
	for (const FExoDigOp& Op : Ops)
	{
		if (!FMath::IsFinite(Op.RadiusCm) || Op.RadiusCm <= 0.0f)
		{
			continue;
		}
		FVector MinCm;
		FVector MaxCm;
		FExoVoxelOps::GetDigBoundsCm(Op, MinCm, MaxCm);
		const FBox2D Box(
			FVector2D(static_cast<float>(MinCm.X) - GrassRegenMarginCm, static_cast<float>(MinCm.Y) - GrassRegenMarginCm),
			FVector2D(static_cast<float>(MaxCm.X) + GrassRegenMarginCm, static_cast<float>(MaxCm.Y) + GrassRegenMarginCm));
		const float ZMin = static_cast<float>(MinCm.Z) - GrassRegenZMarginCm;
		const float ZMax = static_cast<float>(MaxCm.Z) + GrassRegenZMarginCm;
		const int32 CX0 = FMath::FloorToInt(static_cast<float>(Box.Min.X) / Extent);
		const int32 CX1 = FMath::FloorToInt(static_cast<float>(Box.Max.X) / Extent);
		const int32 CY0 = FMath::FloorToInt(static_cast<float>(Box.Min.Y) / Extent);
		const int32 CY1 = FMath::FloorToInt(static_cast<float>(Box.Max.Y) / Extent);
		const int32 CZ0 = FMath::FloorToInt(ZMin / Extent);
		const int32 CZ1 = FMath::FloorToInt(ZMax / Extent);
		for (int32 CX = CX0; CX <= CX1; ++CX)
		{
			for (int32 CY = CY0; CY <= CY1; ++CY)
			{
				for (int32 CZ = CZ0; CZ <= CZ1; ++CZ)
				{
					const int64 Key = FExoChunkKey::Pack(FIntVector(CX, CY, CZ));
					if (!Chunks.Contains(Key))
					{
						continue; // not loaded: a later chunk load replays the op before regenerating vegetation
					}
					if (FBox2D* Existing = PendingGrassRegen.Find(Key))
					{
						*Existing += Box;
					}
					else
					{
						PendingGrassRegen.Add(Key, Box);
					}
				}
			}
		}
	}
}

void UVegetationSubsystem::ProcessPendingGrassRegen()
{
	if (!bWorldInitialized || PendingGrassRegen.Num() == 0)
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoChunkSubsystem* ChunkSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!ChunkSub || !ChunkSub->IsWorldInitialized())
	{
		return; // wait until the terrain subsystem is ready
	}
	int32 Budget = GrassRegenCellsPerTick;
	TArray<int64> Done;
	Done.Reserve(PendingGrassRegen.Num());
	for (auto& Pair : PendingGrassRegen)
	{
		FChunkVegetationRuntime* Chunk = Chunks.Find(Pair.Key);
		if (!Chunk || !Chunk->Data.IsValid())
		{
			Done.Add(Pair.Key);
			continue;
		}
		const FBox2D& Box = Pair.Value;
		const int32 EstCells = (FMath::CeilToInt(static_cast<float>(Box.Max.X - Box.Min.X) / 50.0f) + 2)
			* (FMath::CeilToInt(static_cast<float>(Box.Max.Y - Box.Min.Y) / 50.0f) + 2);
		if (Budget < EstCells && Budget < GrassRegenCellsPerTick)
		{
			break; // budget spent: remaining chunks are regenerated on the next tick
		}
		RegenerateGrassChunk(*Chunk, Box);
		Budget = FMath::Max(0, Budget - FMath::Min(Budget, EstCells));
		Done.Add(Pair.Key);
	}
	for (int64 Key : Done)
	{
		PendingGrassRegen.Remove(Key);
	}
}

void UVegetationSubsystem::RegenerateGrassChunk(FChunkVegetationRuntime& Chunk, const FBox2D& Box)
{
	if (!Chunk.Data.IsValid())
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoChunkSubsystem* ChunkSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!ChunkSub || !ChunkSub->IsWorldInitialized())
	{
		return;
	}
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const float Extent = static_cast<float>(FMath::Max(1, Settings ? Settings->ChunkCells : 32)) * (Settings ? Settings->VoxelSizeCm : 100.0f);
	const FVector Center(
		(static_cast<float>(Chunk.Coord.X) + 0.5f) * Extent,
		(static_cast<float>(Chunk.Coord.Y) + 0.5f) * Extent,
		(static_cast<float>(Chunk.Coord.Z) + 0.5f) * Extent);
	const FExoChunkData* Terrain = ChunkSub->FindLoadedChunkData(Center);
	if (!Terrain)
	{
		return;
	}
	// Defensive: the per-tuft handle list must stay aligned with the spawn list.
	if (Chunk.GrassRefs.Num() != Chunk.Data->Grass.Num())
	{
		if (Chunk.bHasVisuals)
		{
			RefreshFloodedChunkVisuals(Chunk);
		}
		if (Chunk.GrassRefs.Num() != Chunk.Data->Grass.Num())
		{
			return;
		}
	}

	// Regenerate deterministically on the CURRENT (post-edit) terrain: identical plants/IDs/fields
	// to a full GenerateChunk() on the same terrain for the cells inside Box.
	TArray<FExoGrassSpawn> NewGrass;
	const FExoVegetationGenParams Params = GetGenerationParams();
	FExoVegetationGenerator::GenerateGrassCellsForChunk(Chunk.Coord, *Terrain, ChunkSub->GetGenerator(), Params, Box, NewGrass);

	// 1. Remove old grass tufts anchored inside the edited box (data + HISM handles + flood marks).
	TArray<FExoGrassSpawn>& Grass = Chunk.Data->Grass;
	TArray<uint64> RemoveHandles;
	int32 Write = 0;
	for (int32 Read = 0; Read < Grass.Num(); ++Read)
	{
		const FExoGrassSpawn& Spawn = Grass[Read];
		// Same cell-anchor criterion as GenerateGrassCellsInBox: remove exactly the tufts whose
		// 50 cm cell anchor lies inside the box (independent of the embedded/tilted base position).
		double AnchorX = 0.0, AnchorY = 0.0;
		FExoVegetationGenerator::GetGrassCellAnchor(WorldSeed, Spawn.CellX, Spawn.CellY, AnchorX, AnchorY);
		const bool bAffected = AnchorX >= static_cast<double>(Box.Min.X) && AnchorX <= static_cast<double>(Box.Max.X)
			&& AnchorY >= static_cast<double>(Box.Min.Y) && AnchorY <= static_cast<double>(Box.Max.Y);
		if (bAffected)
		{
			const FGrassVisualRef& Ref = Chunk.GrassRefs[Read];
			if (Ref.Detailed != 0)
			{
				RemoveHandles.Add(Ref.Detailed);
			}
			if (Ref.Low != 0)
			{
				RemoveHandles.Add(Ref.Low);
			}
			if (Ref.Detailed != 0 || Ref.Low != 0)
			{
				Chunk.VisualGrassCount = FMath::Max(0, Chunk.VisualGrassCount - 1);
			}
			Chunk.FloodedIds.Remove(Spawn.Id);
			continue;
		}
		if (Write != Read)
		{
			Grass[Write] = Spawn;
			Chunk.GrassRefs[Write] = Chunk.GrassRefs[Read];
		}
		++Write;
	}
	if (Write != Grass.Num())
	{
		Grass.SetNum(Write);
		Chunk.GrassRefs.SetNum(Write);
	}
	if (RemoveHandles.Num() > 0 && WorldActor)
	{
		WorldActor->RemoveVisuals(RemoveHandles);
		Chunk.GrassVisualHandles.RemoveAll([&RemoveHandles](uint64 H) { return RemoveHandles.Contains(H); });
	}

	// 2. Append the freshly regenerated tufts and their visuals (density filter + current flood state).
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	const bool bWaterReady = Water != nullptr && Water->IsWorldInitialized();
	TArray<uint64> Handles;
	Grass.Reserve(Grass.Num() + NewGrass.Num());
	Chunk.GrassRefs.Reserve(Grass.Num() + NewGrass.Num());
	for (const FExoGrassSpawn& Spawn : NewGrass)
	{
		Grass.Add(Spawn);
		FGrassVisualRef Ref;
		bool bFlooded = false;
		if (bWaterReady)
		{
			float SurfaceZ = 0.0f;
			float Speed = 0.0f;
			uint8 Body = 0;
			if (Water->GetColumnSurface(static_cast<float>(Spawn.PosCm.X), static_cast<float>(Spawn.PosCm.Y), SurfaceZ, Body, Speed)
				&& SurfaceZ > static_cast<float>(Spawn.PosCm.Z) + GrassFloodHideAboveBaseCm)
			{
				bFlooded = true;
			}
		}
		if (bFlooded)
		{
			Chunk.FloodedIds.Add(Spawn.Id);
		}
		else if (WorldActor && Chunk.bHasVisuals && PassesDensityFilter(Spawn.Id, EVegetationKind::Grass))
		{
			Handles.Reset();
			WorldActor->AddGrassVisuals(Spawn.Id, Spawn.Species, Spawn.Variant, MakeGrassTransform(Spawn), Handles);
			if (Handles.Num() > 0)
			{
				Ref.Detailed = Handles[0];
				if (Handles.Num() > 1)
				{
					Ref.Low = Handles[1];
				}
				Chunk.GrassVisualHandles.Append(Handles);
				++Chunk.VisualGrassCount;
			}
		}
		Chunk.GrassRefs.Add(Ref);
		++GrassRegeneratedTotal;
	}
}

void UVegetationSubsystem::OnTerrainEditedAuthoritative(const TArray<FExoDigOp>& Ops)
{
	if (!bAuthoritative || !bWorldInitialized || Ops.Num() == 0)
	{
		return;
	}
	// Stage 3.2: grass is coupled to the terrain surface - queue a deterministic grass refresh for
	// the edited region (dig, collapse and fill ops); drained budgeted in Tick.
	QueueGrassRegenForOps(Ops);
	// Stage 3: digging near water can change water levels; run the next flood sweep promptly.
	FloodUpdateAccumulator = FloodUpdateIntervalSeconds;
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const int32 Cells = Settings ? Settings->ChunkCells : 32;
	const float Voxel = Settings ? Settings->VoxelSizeCm : 100.0f;
	const int32 Extent = FMath::Max(1, FMath::RoundToInt(Cells * Voxel));

	TArray<FExoVegEvent> Events;
	for (const FExoDigOp& Op : Ops)
	{
		const FVector Center = Op.Center;
		const float SearchRadius = Op.RadiusCm + Op.LengthCm * 0.5f + 700.0f;
		const int32 CX0 = FMath::FloorToInt((Center.X - SearchRadius) / Extent);
		const int32 CX1 = FMath::FloorToInt((Center.X + SearchRadius) / Extent);
		const int32 CY0 = FMath::FloorToInt((Center.Y - SearchRadius) / Extent);
		const int32 CY1 = FMath::FloorToInt((Center.Y + SearchRadius) / Extent);
		const int32 CZ0 = FMath::FloorToInt((Center.Z - SearchRadius) / Extent);
		const int32 CZ1 = FMath::FloorToInt((Center.Z + SearchRadius) / Extent);

		TSet<uint64> CandidateTrees;
		TSet<uint64> CandidateShrubs;
		for (int32 CX = CX0; CX <= CX1; ++CX)
		{
			for (int32 CY = CY0; CY <= CY1; ++CY)
			{
				for (int32 CZ = CZ0; CZ <= CZ1; ++CZ)
				{
					const FChunkVegetationRuntime* Runtime = Chunks.Find(FExoChunkKey::Pack(FIntVector(CX, CY, CZ)));
					if (!Runtime)
					{
						continue;
					}
					for (uint64 Id : Runtime->TreeIds)
					{
						CandidateTrees.Add(Id);
					}
					for (uint64 Id : Runtime->ShrubIds)
					{
						CandidateShrubs.Add(Id);
					}
				}
			}
		}

		for (uint64 Id : CandidateTrees)
		{
			const FLoadedPlant* Plant = LoadedPlants.Find(Id);
			if (!Plant)
			{
				continue;
			}
			FPlantMod* Mod = Mods.Find(Id);
			const EVegetationState State = ResolveState(*Plant, Mod);
			if (State == EVegetationState::Felled || State == EVegetationState::Falling || State == EVegetationState::Removed)
			{
				continue;
			}
			// Quick XY reject against the edit.
			const FVector ToTree = Plant->BasePos - Center;
			const float SupportReach = FMath::Clamp(Plant->TrunkRadiusCm * 2.2f, 70.0f, 180.0f) + 60.0f;
			if (ToTree.X * ToTree.X + ToTree.Y * ToTree.Y > FMath::Square(Op.RadiusCm + Op.LengthCm * 0.5f + SupportReach))
			{
				continue;
			}

			int32 Solid = 0;
			int32 Total = 0;
			EvaluateTreeSupport(*Plant, Solid, Total);
			if (static_cast<float>(Solid) <= TreeFellSupportThreshold)
			{
				FPlantMod& M = GetOrCreateMod(Id, *Plant);
				FVector Away = Plant->BasePos - Center;
				Away.Z = 0.0;
				float FallYaw;
				if (Away.Normalize())
				{
					FallYaw = YawFromVectorXY(Away) + ((static_cast<float>(DensityHash01(Id ^ 0x51ED2701ULL)) * 40.0f) - 20.0f);
				}
				else
				{
					FallYaw = (static_cast<float>(DensityHash01(Id ^ 0x51ED2701ULL)) * 360.0f);
				}
				M.Health = ResolveHealth(*Plant, Mod);
				if (M.Health < 0.0f)
				{
					M.Health = Plant->MaxHealth;
				}
				StartFellingServer(*Plant, M, FallYaw, static_cast<uint8>(EVegRemovalCause::SupportLost), Events);
				UE_LOG(LogExoWorld, Log, TEXT("Tree %llu lost root support (%d/%d) near dig at (%.0f, %.0f, %.0f): felling yaw %.1f."),
					static_cast<unsigned long long>(Id), Solid, Total, Center.X, Center.Y, Center.Z, FallYaw);
			}
			else if (static_cast<float>(Solid) <= TreeUnstableSupportThreshold)
			{
				FPlantMod& M = GetOrCreateMod(Id, *Plant);
				if (!M.bUnstable)
				{
					M.bUnstable = true;
					FExoVegEvent Ev;
					FillEventCommon(Ev, *Plant);
					Ev.Type = static_cast<uint8>(EVegEventType::Unstable);
					Ev.Health = ResolveHealth(*Plant, &M);
					Ev.Stage = M.DamageStage;
					Ev.Cause = static_cast<uint8>(EVegRemovalCause::SupportLost);
					Events.Add(Ev);
				}
			}
		}

		for (uint64 Id : CandidateShrubs)
		{
			const FLoadedPlant* Plant = LoadedPlants.Find(Id);
			if (!Plant)
			{
				continue;
			}
			FPlantMod* Mod = Mods.Find(Id);
			const EVegetationState State = ResolveState(*Plant, Mod);
			if (State == EVegetationState::Removed || State == EVegetationState::Felled || State == EVegetationState::Falling)
			{
				continue;
			}
			const FVector ToShrub = Plant->BasePos - Center;
			const float Reach = FMath::Clamp(Plant->TrunkRadiusCm * 0.55f, 28.0f, 90.0f) + 50.0f;
			if (ToShrub.X * ToShrub.X + ToShrub.Y * ToShrub.Y > FMath::Square(Op.RadiusCm + Op.LengthCm * 0.5f + Reach))
			{
				continue;
			}
			if (!EvaluateShrubSupport(*Plant))
			{
				FPlantMod& M = GetOrCreateMod(Id, *Plant);
				M.State = EVegetationState::Removed;
				M.Health = 0.0f;
				M.Cause = static_cast<uint8>(EVegRemovalCause::SupportLost);
				RemoveShrubVisualsById(Id);
				FExoVegEvent Ev;
				FillEventCommon(Ev, *Plant);
				Ev.Type = static_cast<uint8>(EVegEventType::ShrubRemoved);
				Ev.Cause = static_cast<uint8>(EVegRemovalCause::SupportLost);
				Ev.Health = 0.0f;
				Events.Add(Ev);
			}
		}
	}

	if (Events.Num() > 0)
	{
		SubmitEventsToManager(Events);
	}
}

// ============================================================================
// Client / baseline event application
// ============================================================================

void UVegetationSubsystem::ApplyClientVegEvents(const TArray<FExoVegEvent>& Events)
{
	if (!bWorldInitialized || bAuthoritative)
	{
		return;
	}
	for (const FExoVegEvent& Ev : Events)
	{
		if (Ev.Sequence != 0)
		{
			if (Ev.Sequence <= LastAppliedVegSequence)
			{
				continue;
			}
			LastAppliedVegSequence = Ev.Sequence;
		}
		const EVegTargetKind Kind = static_cast<EVegTargetKind>(Ev.TargetKind);
		if (Kind == EVegTargetKind::Tree)
		{
			// Stage 4: old tree events are ignored by the old vegetation system (no old tree actors).
			FPlantMod* ExistingTree = Mods.Find(Ev.Id);
			const FLoadedPlant* Plant = LoadedPlants.Find(Ev.Id);
			(void)ExistingTree; (void)Plant;
			continue;
		}
		FLoadedPlant* Plant = LoadedPlants.Find(Ev.Id);
		FPlantMod* Existing = Mods.Find(Ev.Id);
		if (Kind == EVegTargetKind::Tree && false)
		{
			const EVegEventType Type = static_cast<EVegEventType>(Ev.Type);
			if (Type == EVegEventType::Damage)
			{
				if (Existing && (Existing->State == EVegetationState::Falling || Existing->State == EVegetationState::Felled || Existing->State == EVegetationState::Removed))
				{
					continue;
				}
				FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);
				if (Mod.Health < 0.0f)
				{
					Mod.Health = Plant ? Plant->MaxHealth : Ev.Health;
				}
				Mod.State = EVegetationState::Standing;
				Mod.Health = Ev.Health;
				Mod.DamageStage = Ev.Stage;
				Mod.LastHitHeightCm = Ev.HitHeightCm;
				Mod.LastHitYawDegrees = Ev.HitYawDegrees;
				if (Plant)
				{
					SyncTreeActor(Ev.Id, true, false);
				}
			}
			else if (Type == EVegEventType::Fell)
			{
				FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);
				Mod.State = EVegetationState::Falling;
				Mod.Health = 0.0f;
				Mod.DamageStage = 4;
				Mod.FallYawDegrees = Ev.FallYawDegrees;
				Mod.Cause = Ev.Cause;
				Mod.bHasFinal = false;
				Mod.bUnstable = true;
				if (Ev.HitHeightCm > 0.0f)
				{
					Mod.LastHitHeightCm = Ev.HitHeightCm;
					Mod.LastHitYawDegrees = Ev.HitYawDegrees;
				}
				if (Plant)
				{
					RemoveTreeVisualsById(Ev.Id);
					SyncTreeActor(Ev.Id, true, true);
				}
			}
			else if (Type == EVegEventType::Settled)
			{
				FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);
				Mod.State = EVegetationState::Felled;
				Mod.Health = 0.0f;
				Mod.bHasFinal = true;
				Mod.FallYawDegrees = Ev.FallYawDegrees != 0.0f ? Ev.FallYawDegrees : Mod.FallYawDegrees;
				Mod.FinalLocation = Ev.FinalLocation;
				Mod.FinalYaw = Ev.FinalYawDegrees;
				Mod.FinalPitch = Ev.FinalPitchDegrees;
				Mod.FinalRoll = Ev.FinalRollDegrees;
				if (Plant)
				{
					SyncTreeActor(Ev.Id, true, false);
				}
			}
			else if (Type == EVegEventType::Unstable)
			{
				FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);
				Mod.bUnstable = true;
				if (Plant && ResolveHealth(*Plant, &Mod) < Plant->MaxHealth - 0.01f && !Mod.bHasFinal && Mod.State != EVegetationState::Falling && Mod.State != EVegetationState::Felled && Mod.State != EVegetationState::Removed)
				{
					SyncTreeActor(Ev.Id, false, false);
				}
			}
		}
		else
		{
			const EVegEventType Type = static_cast<EVegEventType>(Ev.Type);
			if (Type == EVegEventType::ShrubRemoved)
			{
				FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);
				Mod.State = EVegetationState::Removed;
				Mod.Health = 0.0f;
				Mod.Cause = Ev.Cause;
				if (Plant)
				{
					RemoveShrubVisualsById(Ev.Id);
				}
			}
			else if (Type == EVegEventType::Damage)
			{
				FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);
				if (Mod.Health < 0.0f)
				{
					Mod.Health = Plant ? Plant->MaxHealth : Ev.Health;
				}
				Mod.Health = Ev.Health;
				Mod.DamageStage = Ev.Stage;
			}
		}
	}
}

void UVegetationSubsystem::ApplyBaselineVegEvent(const FExoVegEvent& Ev)
{
	if (Ev.Id == 0)
	{
		return;
	}
	const EVegTargetKind Kind = static_cast<EVegTargetKind>(Ev.TargetKind);
	if (Kind == EVegTargetKind::Tree)
	{
		return; // Stage 4: old tree baseline events are ignored (Agent ALDER owns new tree persistence)
	}
	const EVegEventType Type = static_cast<EVegEventType>(Ev.Type);
	FPlantMod& Mod = Mods.FindOrAdd(Ev.Id);

	if (Kind == EVegTargetKind::Tree && false)
	{
		if (Type == EVegEventType::Damage)
		{
			if (Mod.State == EVegetationState::Felled || Mod.State == EVegetationState::Falling || Mod.State == EVegetationState::Removed)
			{
				return;
			}
			Mod.State = EVegetationState::Standing;
			Mod.Health = Ev.Health;
			Mod.DamageStage = Ev.Stage;
			Mod.LastHitHeightCm = Ev.HitHeightCm;
			Mod.LastHitYawDegrees = Ev.HitYawDegrees;
		}
		else if (Type == EVegEventType::Fell)
		{
			Mod.State = EVegetationState::Felled;
			Mod.Health = 0.0f;
			Mod.DamageStage = 4;
			Mod.FallYawDegrees = Ev.FallYawDegrees;
			Mod.Cause = Ev.Cause;
			Mod.bHasFinal = false;
			Mod.bUnstable = true;
			if (Ev.HitHeightCm > 0.0f)
			{
				Mod.LastHitHeightCm = Ev.HitHeightCm;
				Mod.LastHitYawDegrees = Ev.HitYawDegrees;
			}
		}
		else if (Type == EVegEventType::Settled)
		{
			Mod.State = EVegetationState::Felled;
			Mod.Health = 0.0f;
			Mod.bHasFinal = true;
			Mod.FallYawDegrees = Ev.FallYawDegrees != 0.0f ? Ev.FallYawDegrees : Mod.FallYawDegrees;
			Mod.FinalLocation = Ev.FinalLocation;
			Mod.FinalYaw = Ev.FinalYawDegrees;
			Mod.FinalPitch = Ev.FinalPitchDegrees;
			Mod.FinalRoll = Ev.FinalRollDegrees;
		}
		else if (Type == EVegEventType::Unstable)
		{
			Mod.bUnstable = true;
			if (Mod.Health < 0.0f)
			{
				Mod.Health = Ev.Health;
			}
		}
	}
	else
	{
		if (Type == EVegEventType::ShrubRemoved)
		{
			Mod.State = EVegetationState::Removed;
			Mod.Health = 0.0f;
			Mod.Cause = Ev.Cause;
		}
		else if (Type == EVegEventType::Damage)
		{
			if (Mod.State != EVegetationState::Removed)
			{
				Mod.Health = Ev.Health;
				Mod.DamageStage = Ev.Stage;
			}
		}
	}
	// If the affected chunk is already loaded, refresh its visuals immediately (shrubs only).
	if (const FLoadedPlant* Plant = LoadedPlants.Find(Ev.Id))
	{
		if (Plant->Kind == EVegetationKind::Shrub)
		{
			RemoveShrubVisualsById(Ev.Id);
		}
	}
}

bool UVegetationSubsystem::DebugFellTree(uint64 TargetId, float FallYawDegrees, EVegRemovalCause Cause)
{
	if (!bAuthoritative || !bWorldInitialized)
	{
		return false;
	}
	FLoadedPlant* Plant = LoadedPlants.Find(TargetId);
	if (!Plant)
	{
		return false;
	}
	if (Plant->Kind != EVegetationKind::Shrub)
	{
		return false; // Stage 4: old trees are disabled (only shrub removal is supported here)
	}
	FPlantMod* Existing = Mods.Find(TargetId);
	const EVegetationState State = ResolveState(*Plant, Existing);
	if (State == EVegetationState::Felled || State == EVegetationState::Falling || State == EVegetationState::Removed)
	{
		return false;
	}
	TArray<FExoVegEvent> Events;
	if (Plant->Kind == EVegetationKind::Shrub)
	{
		FPlantMod& Mod = GetOrCreateMod(TargetId, *Plant);
		Mod.State = EVegetationState::Removed;
		Mod.Health = 0.0f;
		Mod.Cause = static_cast<uint8>(Cause);
		RemoveShrubVisualsById(TargetId);
		FExoVegEvent Ev;
		FillEventCommon(Ev, *Plant);
		Ev.Type = static_cast<uint8>(EVegEventType::ShrubRemoved);
		Ev.Cause = static_cast<uint8>(Cause);
		Ev.Health = 0.0f;
		Events.Add(Ev);
		SubmitEventsToManager(Events);
		return true;
	}
	FPlantMod& Mod = GetOrCreateMod(TargetId, *Plant);
	if (Mod.Health < 0.0f)
	{
		Mod.Health = Plant->MaxHealth;
	}
	float Yaw = FallYawDegrees;
	if (!FMath::IsFinite(Yaw) || Yaw < -720.0f || Yaw > 720.0f)
	{
		Yaw = static_cast<float>(DensityHash01(TargetId ^ 0xD1CEB00CULL)) * 360.0f;
	}
	StartFellingServer(*Plant, Mod, Yaw, static_cast<uint8>(Cause), Events);
	SubmitEventsToManager(Events);
	return true;
}

// ============================================================================
// Density, stats, debug queries
// ============================================================================

void UVegetationSubsystem::SetDensityScales(float InTree, float InShrub, float InGrass)
{
	// Semantics (Stage 2.5): 0 = absent, 1 = very dense (full generation); values are clamped to
	// [0, 1] and NaN-safe (non-finite input falls back to the current value).
	auto Clean = [](float In, float Current)
	{
		return FMath::IsFinite(In) ? FMath::Clamp(In, 0.0f, 1.0f) : Current;
	};
	const float NewTree = Clean(InTree, TreeDensityScale);
	const float NewShrub = Clean(InShrub, ShrubDensityScale);
	const float NewGrass = Clean(InGrass, GrassDensityScale);
	if (FMath::IsNearlyEqual(NewTree, TreeDensityScale) && FMath::IsNearlyEqual(NewShrub, ShrubDensityScale) && FMath::IsNearlyEqual(NewGrass, GrassDensityScale))
	{
		return;
	}
	TreeDensityScale = NewTree;
	ShrubDensityScale = NewShrub;
	GrassDensityScale = NewGrass;
	if (bWorldInitialized)
	{
		RefreshAllChunkVisuals();
		UE_LOG(LogExoWorld, Log, TEXT("Vegetation density scales set: tree %.2f shrub %.2f grass %.2f."), TreeDensityScale, ShrubDensityScale, GrassDensityScale);
	}
}

void UVegetationSubsystem::GetDensityScales(float& OutTree, float& OutShrub, float& OutGrass) const
{
	OutTree = TreeDensityScale;
	OutShrub = ShrubDensityScale;
	OutGrass = GrassDensityScale;
}

int32 UVegetationSubsystem::GetGrowingInstanceCount() const
{
	return WorldActor ? WorldActor->GetGrowingInstanceCount() : 0;
}

void UVegetationSubsystem::DebugRebuildVisualsNearFocus(int32 RadiusChunks)
{
	if (!bWorldInitialized || !WorldActor)
	{
		return;
	}
	const FVector FocusCm = ComputeViewFocusCm();
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const float Extent = static_cast<float>(FMath::Max(1, Settings ? Settings->ChunkCells : 32)) * (Settings ? Settings->VoxelSizeCm : 100.0f);
	const FIntVector FocusChunk(FMath::FloorToInt(FocusCm.X / static_cast<double>(Extent)), FMath::FloorToInt(FocusCm.Y / static_cast<double>(Extent)), 0);
	WorldActor->SetSpawnAnimationEnabled(CVarExoVegSpawnAnim.GetValueOnGameThread() != 0);
	WorldActor->SetGrowthFocus(FocusCm);
	int32 Rebuilt = 0;
	for (auto& Pair : Chunks)
	{
		FChunkVegetationRuntime& Chunk = Pair.Value;
		if (FMath::Abs(Chunk.Coord.X - FocusChunk.X) > RadiusChunks || FMath::Abs(Chunk.Coord.Y - FocusChunk.Y) > RadiusChunks)
		{
			continue;
		}
		if (!Chunk.bHasVisuals)
		{
			continue;
		}
		ClearChunkVisuals(Chunk);
		BuildChunkVisuals(Chunk);
		++Rebuilt;
	}
	UE_LOG(LogExoWorld, Log, TEXT("Exo.Veg.Regrow: rebuilt visuals of %d chunk(s) around focus (%.0f,%.0f) radius=%d: growing=%d addedTotal=%d (Exo.Veg.SpawnAnim=%d)"),
		Rebuilt, FocusCm.X, FocusCm.Y, RadiusChunks, WorldActor->GetGrowingInstanceCount(), WorldActor->GetSpawnAnimatedTotal(), CVarExoVegSpawnAnim.GetValueOnGameThread());
}

static void ExoVegRegrowCommand(const TArray<FString>& Args, UWorld* World)
{
	UVegetationSubsystem* Veg = World ? World->GetSubsystem<UVegetationSubsystem>() : nullptr;
	if (!Veg || !Veg->IsWorldInitialized())
	{
		return;
	}
	const int32 Radius = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, 6) : 1;
	Veg->DebugRebuildVisualsNearFocus(Radius);
}

static FAutoConsoleCommandWithWorldAndArgs GExoVegRegrowCmd(
	TEXT("Exo.Veg.Regrow"),
	TEXT("Stage 5.5 QA: Exo.Veg.Regrow [radiusChunks=1] - clears and rebuilds grass/shrub visuals around the local player so the spawn-in growth animation can be observed / captured."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVegRegrowCommand));

FExoVegetationStats UVegetationSubsystem::GetStats() const
{
	FExoVegetationStats Stats;
	Stats.bInitialized = bWorldInitialized;
	Stats.bAuthoritative = bAuthoritative;
	Stats.Seed = WorldSeed;
	Stats.LoadedChunks = Chunks.Num();
	Stats.LastVegGenMs = LastVegGenMs;
	Stats.AvgVegGenMs = VegGenSamples > 0 ? TotalVegGenMs / VegGenSamples : 0.0;
	Stats.TreeDensityScale = TreeDensityScale;
	Stats.ShrubDensityScale = ShrubDensityScale;
	Stats.GrassDensityScale = GrassDensityScale;

	for (const auto& Pair : Chunks)
	{
		const FChunkVegetationRuntime& Runtime = Pair.Value;
		Stats.VisualInstances += Runtime.TreeVisualHandles.Num() + Runtime.ShrubVisualHandles.Num() + Runtime.GrassVisualHandles.Num();
		Stats.GrassVisibleInstances += Runtime.VisualGrassCount;
		Stats.FloodedPlants += Runtime.FloodedIds.Num();
		if (Runtime.Data.IsValid())
		{
			Stats.TreesGenerated += Runtime.Data->Trees.Num();
			Stats.ShrubsGenerated += Runtime.Data->Shrubs.Num();
			Stats.GrassGenerated += Runtime.Data->Grass.Num();
		}
	}
	Stats.FloodedTrees = TreeFloodDepthCm.Num();

	for (const auto& Pair : LoadedPlants)
	{
		const FLoadedPlant& Plant = Pair.Value;
		const FPlantMod* Mod = Mods.Find(Plant.Id);
		const EVegetationState State = ResolveState(Plant, Mod);
		if (Plant.Kind == EVegetationKind::Tree)
		{
			if (State == EVegetationState::Felled || State == EVegetationState::Falling)
			{
				++Stats.TreesFelled;
			}
			else if (State == EVegetationState::Removed)
			{
				++Stats.TreesStanding;
				++Stats.TreesFelled;
			}
			else if (State == EVegetationState::Damaged)
			{
				++Stats.TreesDamaged;
			}
			else
			{
				++Stats.TreesStanding;
			}
		}
		else if (Plant.Kind == EVegetationKind::Shrub)
		{
			if (State == EVegetationState::Removed)
			{
				++Stats.ShrubsRemoved;
			}
			else
			{
				++Stats.ShrubsPresent;
			}
		}
	}

	Stats.ActiveTreeActors = TreeActors.Num();
	for (const auto& Pair : FallingActors)
	{
		if (Pair.Value.IsValid() && Pair.Value->IsFallingNow())
		{
			++Stats.ActiveFallingActors;
		}
	}
	Stats.PendingFellEvents = Stats.ActiveFallingActors;
	Stats.ModifiedPlants = Mods.Num();

	if (WorldActor)
	{
		const FExoVegetationVisualStats VisualStats = WorldActor->GetVisualStats();
		Stats.HismComponents = VisualStats.ActiveComponents;
		Stats.VisualInstances = VisualStats.TotalInstances;
	}
	if (const UExoWindSubsystem* Wind = UExoWindSubsystem::Get(this))
	{
		const FExoWindState& State = Wind->GetWindState();
		Stats.WindDirectionDegrees = State.DirectionDegrees;
		Stats.WindStrength = State.EffectiveStrength;
	}
	return Stats;
}

void UVegetationSubsystem::CollectDebugPlants(const FVector& PositionCm, float RadiusCm, int32 MaxCount, TArray<FExoPlantDebugDraw>& OutPlants) const
{
	OutPlants.Reset();
	if (!bWorldInitialized || MaxCount <= 0)
	{
		return;
	}
	struct FCandidate
	{
		double DistSq;
		FExoPlantInfo Info;
	};
	TArray<FCandidate, TInlineAllocator<64>> Candidates;
	const double RadiusSq = static_cast<double>(RadiusCm) * RadiusCm;
	for (const auto& Pair : LoadedPlants)
	{
		const FLoadedPlant& Plant = Pair.Value;
		const double DX = Plant.BasePos.X - PositionCm.X;
		const double DY = Plant.BasePos.Y - PositionCm.Y;
		const double DZ = Plant.BasePos.Z - PositionCm.Z;
		const double DSq = DX * DX + DY * DY + DZ * DZ * 0.35;
		if (DSq > RadiusSq)
		{
			continue;
		}
		FCandidate C;
		C.DistSq = DSq;
		C.Info = MakePlantInfo(Plant, Mods.Find(Plant.Id));
		Candidates.Add(MoveTemp(C));
	}
	Candidates.Sort([](const FCandidate& A, const FCandidate& B) { return A.DistSq < B.DistSq; });
	const int32 Count = FMath::Min(MaxCount, Candidates.Num());
	OutPlants.Reserve(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		FExoPlantDebugDraw D;
		D.Info = Candidates[i].Info;
		D.FallDirection = Candidates[i].Info.FallDirection;
		D.bSelected = false;
		OutPlants.Add(D);
	}
}
