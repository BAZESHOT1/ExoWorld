#include "Trees/ExoTreeSubsystem.h"
#include "Trees/ExoTreeRegistry.h"
#include "Trees/ExoTreeGenerator.h"
#include "Trees/ExoTreeWorldActor.h"
#include "Trees/ExoAlderActor.h"
#include "Trees/ExoStickPileActor.h"
#include "Trees/ExoTreePersistence.h"

#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

#include "Camera/PlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Stage4/ExoItemRegistry.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "UnrealEngine.h"

namespace
{
	/** Stage 5.5 spawn-in growth A/B switch (cvar Exo.Tree.SpawnAnim): 1 = streamed trees grow in smoothly. */
	TAutoConsoleVariable<int32> CVarExoTreeSpawnAnim(
		TEXT("Exo.Tree.SpawnAnim"),
		1,
		TEXT("Stage 5.5: 1 = streamed Black Alder trees grow in smoothly (0.84 -> 1.0 scale, ease-out) when loaded near the player (default); 0 = legacy instant full-size insertion (A/B QA)."),
		ECVF_Default);

	/** Axe reach aim assist (horizontal distance from the ray to the trunk axis), cm. */
	constexpr float TreeSubAimAssistRadiusCm = 120.0f;
	/** Per-requester minimum interval between accepted tree hits (anti-spam), seconds. */
	constexpr double TreeSubHitRateLimitSeconds = 0.25;
	/** Authoritative max distance between the player and the tree base for an axe hit, cm. */
	constexpr float TreeSubMaxHitRangeFromPawnCm = 620.0f;
	constexpr float TreeSubPersistMinIntervalSeconds = 2.0;
	constexpr float TreeSubStreamRefreshSeconds = 0.25;
	constexpr double TreeSubWindUpdateIntervalSeconds = 0.10;
	constexpr int32 TreeSubMaxHpStage = 4;
	/** F harvest: reach from the lying trunk segment, per-requester cooldown, stick pile contents. */
	constexpr float TreeSubHarvestReachCm = 360.0f;
	constexpr double TreeSubHarvestRateLimitSeconds = 0.25;
	constexpr int32 TreeSubStickPileCount = 3;
	/** Blocking trunk colliders: standing mature trees within this radius of the local focus, capped. */
	constexpr float TreeSubColliderRadiusCm = 3600.0f;
	constexpr int32 TreeSubMaxColliders = 72;
	constexpr double TreeSubColliderRefreshSeconds = 0.2;

	FORCEINLINE float TreeSubYawFromVectorXY(const FVector& V)
	{
		return FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X));
	}

	FORCEINLINE FVector TreeSubVectorFromYaw(float YawDeg)
	{
		const float R = FMath::DegreesToRadians(YawDeg);
		return FVector(FMath::Cos(R), FMath::Sin(R), 0.0);
	}
}

// ============================================================================ Subsystem plumbing

void UExoTreeSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UExoTreeSubsystem::Deinitialize()
{
	ShutdownWorld();
	Super::Deinitialize();
}

bool UExoTreeSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoTreeSubsystem::IsTickable() const
{
	// Always tick in game worlds so the subsystem can lazily initialise itself once the chunk
	// subsystem / world manager are ready (and it becomes a no-op when the world is shut down).
	return !IsTemplate();
}

TStatId UExoTreeSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoTreeSubsystem, STATGROUP_Tickables);
}

UExoTreeSubsystem* UExoTreeSubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UExoTreeSubsystem>() : nullptr;
}

void UExoTreeSubsystem::InitializeWorld(uint32 InSeed, bool bInAuthoritative)
{
	ShutdownWorld();
	WorldSeed = InSeed;
	bAuthoritative = bInAuthoritative;
	bWorldInitialized = true;
	bDirty = false;
	TotalChunkGenMs = 0.0;
	ChunkGenSamples = 0;
	LastChunkGenMs = 0.0;
	WoodGrantedTotal = 0;
	LastWoodYield = 0;
	SyncEventsSent = 0;
	StreamTimer = 0.0;
	WindTimer = 0.0;
	FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	PendingChunks.Reset();
	LastHitRealTime.Reset();
	LastHarvestRealTime.Reset();
	StickPiles.Reset();
	ColliderTimer = 0.0;
	LastColliderLogCount = -1;
	LogsHarvestedTotal = 0;
	SpawnClearPos = FVector(0.0, 0.0, -1.0e9);
	SlotDir.Reset();
	// QA wind override: -AlderWind=<strength>,<speed>,<noise>,<tiling> (defaults to the tuned values).
	bHasWindOverride = false;
	FString WindOverrideString;
	if (FParse::Value(FCommandLine::Get(), TEXT("AlderWind="), WindOverrideString))
	{
		TArray<FString> Parts;
		WindOverrideString.ParseIntoArray(Parts, TEXT(","), true);
		if (Parts.Num() >= 2)
		{
			WindOverrideStrength = FCString::Atof(*Parts[0]);
			WindOverrideSpeed = FCString::Atof(*Parts[1]);
			WindOverrideNoise = Parts.Num() >= 3 ? FCString::Atof(*Parts[2]) : 2.0f;
			WindOverrideTiling = Parts.Num() >= 4 ? FCString::Atof(*Parts[3]) : 0.5f;
			bHasWindOverride = true;
		}
	}

	UWorld* World = GetWorld();
	UExoChunkSubsystem* ChunksSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (ChunksSub && ChunksSub->IsWorldInitialized())
	{
		// Spawn clearing uses the deterministic spawn point of the seed; fall back to the origin area
		// only when the chunk subsystem cannot provide one.
		const FVector Spawn = ChunksSub->FindSpawnPointCm();
		if (FMath::IsFinite(Spawn.X) && FMath::IsFinite(Spawn.Y))
		{
			SpawnClearPos = Spawn;
		}
		if (bAuthoritative)
		{
			FExoWorldPersistence* Persistence = ChunksSub->GetPersistence();
			if (Persistence && Persistence->IsOpen())
			{
				SlotDir = Persistence->GetSlotDir();
			}
		}
	}

	// Streaming radius and far cull distance by quality preset.
	ViewRadiusChunks = 6;
	FarCullCm = 18500.0f;
	if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
	{
		switch (Settings->Quality)
		{
		case EExoQualityPreset::Low:    ViewRadiusChunks = 5; FarCullCm = 15000.0f; break;
		case EExoQualityPreset::Medium: ViewRadiusChunks = 6; FarCullCm = 18500.0f; break;
		case EExoQualityPreset::High:   ViewRadiusChunks = 7; FarCullCm = 22000.0f; break;
		case EExoQualityPreset::Ultra:  ViewRadiusChunks = 9; FarCullCm = 27000.0f; break;
		default: break;
		}
	}
	// Stage 5.5 pop-in fix: the tree stream ring must lie completely beyond the HISM cull distance, otherwise whole
	// trees pop in at the visible range edge every time the player approaches a newly streamed chunk. The worst-case
	// distance from the focus to a tree of a chunk at Chebyshev ring R is (R-1)*3200 cm, so R >= 2 + floor(EffFar/3200).
	// (HISM cull distances are scaled by r.ViewDistanceScale on the render thread: 1.0 in this project, 0.6/low presets.)
	// (The main view-distance cvar is 1.0 in this project because the UI display settings override the quality
	//  preset's 0.6 at startup, so assume at least 1.0: the ring must cover the full configured cull distance.)
	{
		const float ViewScale = FMath::Clamp(FMath::Max(1.0f, GetCachedScalabilityCVars().ViewDistanceScale), 1.0f, 4.0f);
		const float EffFarCm = (FarCullCm + 1500.0f) * ViewScale;
		const int32 MinRadius = 2 + FMath::FloorToInt(EffFarCm / 3200.0f);
		ViewRadiusChunks = FMath::Max(ViewRadiusChunks, MinRadius);
		MaxChunkBuildsPerTick = 3; // ~0.15-0.3 ms per chunk; the warm-up ring (17x17 at Medium) fills in ~1.5 s
	}
	EnsureWorldActor();
	if (WorldActor)
	{
		WorldActor->SetFarCullDistanceCm(FarCullCm);
	}

	if (bAuthoritative)
	{
		int32 Loaded = 0;
		if (!SlotDir.IsEmpty())
		{
			// LoadFromDisk fills Mods (records that are not Standing; Harvested records keep the tree removed).
			if (LoadFromDisk())
			{
				Loaded = Mods.Num();
			}
		}
		bDirty = false;
		UE_LOG(LogExoWorld, Log, TEXT("Tree subsystem initialized: seed=%u auth=1 slot='%s' restored=%d mods (view radius %d chunks, far cull %.0f cm)."), WorldSeed, *SlotDir, Loaded, ViewRadiusChunks, FarCullCm);
	}
	else
	{
		UE_LOG(LogExoWorld, Log, TEXT("Tree subsystem initialized: seed=%u auth=0 (view radius %d chunks, far cull %.0f cm)."), WorldSeed, ViewRadiusChunks, FarCullCm);
	}
}

void UExoTreeSubsystem::ShutdownWorld()
{
	if (bWorldInitialized && bAuthoritative && bDirty && !SlotDir.IsEmpty())
	{
		SaveToDisk();
	}
	for (auto& Pair : Actors)
	{
		if (AExoAlderActor* A = Pair.Value)
		{
			A->SetOnSettled(nullptr);
			A->Destroy();
		}
	}
	for (auto& Pair : StickPiles)
	{
		if (AExoStickPileActor* Pile = Pair.Value)
		{
			Pile->Destroy();
		}
	}
	StickPiles.Reset();
	Actors.Reset();
	if (WorldActor)
	{
		WorldActor->RemoveAllTrees();
		WorldActor->ClearColliders();
		WorldActor->Destroy();
		WorldActor = nullptr;
	}
	Chunks.Reset();
	LoadedTrees.Reset();
	Mods.Reset();
	PendingChunks.Reset();
	LastHitRealTime.Reset();
	LastHarvestRealTime.Reset();
	FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	WorldSeed = 0;
	bWorldInitialized = false;
	bAuthoritative = false;
	bDirty = false;
	SlotDir.Reset();
}

void UExoTreeSubsystem::EnsureWorldActor()
{
	if (WorldActor || !GetWorld())
	{
		return;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	WorldActor = GetWorld()->SpawnActor<AExoTreeWorldActor>(AExoTreeWorldActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!WorldActor)
	{
		UE_LOG(LogExoWorld, Error, TEXT("Tree subsystem: failed to spawn AExoTreeWorldActor."));
	}
}

AExoPlayerController* UExoTreeSubsystem::FindLocalController() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get()))
		{
			if (PC->IsLocalController())
			{
				return PC;
			}
		}
	}
	return nullptr;
}

FVector UExoTreeSubsystem::ComputeFocus() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return FVector::ZeroVector;
	}
	if (APlayerController* PC = World->GetFirstPlayerController())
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
		return ChunksSub->GetStreamFocusCm();
	}
	return FVector::ZeroVector;
}

// ============================================================================ Tick

void UExoTreeSubsystem::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Lazy initialisation / world change detection if the world manager did not call us yet.
	UExoChunkSubsystem* ChunksSub = World->GetSubsystem<UExoChunkSubsystem>();
	if (!bWorldInitialized)
	{
		AExoWorldManager* Manager = AExoWorldManager::Find(World);
		if (Manager && Manager->IsWorldReady() && ChunksSub && ChunksSub->IsWorldInitialized())
		{
			InitializeWorld(Manager->GetWorldSeed(), Manager->IsAuthoritative());
		}
		if (!bWorldInitialized)
		{
			return;
		}
	}
	else if (ChunksSub && ChunksSub->IsWorldInitialized() && ChunksSub->GetWorldSeed() != WorldSeed)
	{
		// Seed changed without an explicit manager hook: restart cleanly.
		ShutdownWorld();
		return;
	}

	TickWind(DeltaSeconds);
	TickStreaming(DeltaSeconds);
	ColliderTimer += DeltaSeconds;
	if (ColliderTimer >= TreeSubColliderRefreshSeconds)
	{
		ColliderTimer = 0.0;
		RefreshCollidersNow();
	}

	if (bAuthoritative && bDirty)
	{
		const double NowReal = FPlatformTime::Seconds();
		if (NowReal - LastSaveRealTime >= TreeSubPersistMinIntervalSeconds)
		{
			SaveToDisk();
		}
	}
}

void UExoTreeSubsystem::TickWind(float DeltaSeconds)
{
	WindTimer += DeltaSeconds;
	if (WindTimer < TreeSubWindUpdateIntervalSeconds)
	{
		return;
	}
	WindTimer = 0.0;
	EnsureWindCollection();
	if (!WindMPCInstance)
	{
		return;
	}
	const UExoWindSubsystem* Wind = UExoWindSubsystem::Get(this);
	float Eff = 0.45f;
	float Gust = 0.2f;
	float DirDeg = 0.0f;
	if (Wind)
	{
		const FExoWindState& S = Wind->GetWindState();
		Eff = FMath::Clamp(S.EffectiveStrength, 0.0f, 1.5f);
		Gust = FMath::Clamp(S.Gust, 0.0f, 1.0f);
		DirDeg = S.DirectionDegrees;
	}
	// Calm, slow alder sway (STAGE_4_TREES.md "Wind"): the pack defaults (Strength 2.0, Speed 0.3,
	// Noise 5.0) are grass / storm speed and made the whole tree tremble. We keep the Exo wind field
	// (steady strength + gust envelope) but compress it onto low amplitudes and slow time scales:
	// ~4-10 s sway waves, small amplitude. The derived calm MIs (ExoTreeMaterials) additionally pin
	// the trunk / main-limb slots so only the canopy moves.
	float Strength = FMath::Clamp(0.20f + 0.30f * Eff + 0.05f * Gust, 0.10f, 0.60f);
	float Speed = FMath::Clamp(0.032f + 0.020f * Eff, 0.025f, 0.07f);
	float Noise = FMath::Clamp(0.8f + 1.0f * Eff, 0.5f, 2.0f);
	float Tiling = 0.5f;
	if (bHasWindOverride)
	{
		Strength = WindOverrideStrength;
		Speed = WindOverrideSpeed;
		Noise = WindOverrideNoise;
		Tiling = WindOverrideTiling;
	}
	const float DirectionRad = FMath::DegreesToRadians(DirDeg);
	WindMPCInstance->SetScalarParameterValue(FName(TEXT("Wind Strength")), Strength);
	WindMPCInstance->SetScalarParameterValue(FName(TEXT("Wind Speed")), Speed);
	WindMPCInstance->SetScalarParameterValue(FName(TEXT("Wind Direction")), DirectionRad);
	WindMPCInstance->SetScalarParameterValue(FName(TEXT("Wind Noise")), Noise);
	WindMPCInstance->SetScalarParameterValue(FName(TEXT("Wind Tiling")), Tiling);
}

void UExoTreeSubsystem::EnsureWindCollection()
{
	if (WindMPCInstance || bWindCollectionFailed || !GetWorld())
	{
		return;
	}
	if (!WindMPC)
	{
		WindMPC = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/Game/MSPresets/MS_Foliage_Material/MaterialParameterCollection/MPC_GlobalFoliageActor.MPC_GlobalFoliageActor"), nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!WindMPC)
		{
			bWindCollectionFailed = true;
			UE_LOG(LogExoWorld, Warning, TEXT("Tree subsystem: MPC_GlobalFoliageActor not found; Black Alder wind uses the collection defaults."));
			return;
		}
	}
	WindMPCInstance = GetWorld()->GetParameterCollectionInstance(WindMPC);
}

// ============================================================================ Streaming

void UExoTreeSubsystem::TickStreaming(float DeltaSeconds)
{
	const double Start = FPlatformTime::Seconds();
	const FVector Focus = ComputeFocus();
	const FIntPoint NewFocus = FExoTreeGenerator::WorldToChunkXY(Focus);
	StreamTimer += DeltaSeconds;
	if (NewFocus != FocusChunk || StreamTimer >= TreeSubStreamRefreshSeconds)
	{
		StreamTimer = 0.0;
		RefreshDesiredChunks(Focus);
	}
	if (WorldActor)
	{
		// Stage 5.5: spawn-in growth uses the same view focus as the streaming ring.
		WorldActor->SetSpawnAnimationEnabled(CVarExoTreeSpawnAnim.GetValueOnGameThread() != 0);
		WorldActor->SetGrowthFocus(Focus);
	}

	int32 Built = 0;
	while (Built < MaxChunkBuildsPerTick && PendingChunks.Num() > 0)
	{
		const FIntPoint Coord = PendingChunks.Pop(EAllowShrinking::No);
		if (Chunks.Contains(PackChunk(Coord)))
		{
			continue;
		}
		BuildChunk(Coord);
		++Built;
	}
	if (WorldActor)
	{
		WorldActor->AdvanceSpawnAnimation(DeltaSeconds);
	}
	LastStreamTickMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	if (ExoStreamLogEnabled() && LastStreamTickMs >= 2.0)
	{
		const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamTrees: t=%.3f tick=%.2fms built=%d lastChunkGen=%.2fms anim=%.2fms growing=%d pending=%d chunks=%d loadedTrees=%d focusChunk=(%d,%d) radius=%d farCull=%.0f"),
			Now, LastStreamTickMs, Built, LastChunkGenMs, WorldActor ? WorldActor->GetLastAnimMs() : 0.0, WorldActor ? WorldActor->GetGrowingInstanceCount() : 0,
			PendingChunks.Num(), Chunks.Num(), LoadedTrees.Num(), FocusChunk.X, FocusChunk.Y, ViewRadiusChunks, FarCullCm);
	}
}

void UExoTreeSubsystem::RefreshDesiredChunks(const FVector& Focus)
{
	FocusChunk = FExoTreeGenerator::WorldToChunkXY(Focus);

	// Unload chunks beyond the view radius + 1 hysteresis ring.
	for (auto It = Chunks.CreateIterator(); It; ++It)
	{
		if (ChebyshevDistance(It.Value().Coord, FocusChunk) > ViewRadiusChunks + 1)
		{
			UnloadChunk(It.Key());
			It.RemoveCurrent();
		}
	}

	// Rebuild the pending list (nearest chunks are built first; Pop takes from the end).
	PendingChunks.Reset();
	const int32 R = ViewRadiusChunks;
	for (int32 Dy = -R; Dy <= R; ++Dy)
	{
		for (int32 Dx = -R; Dx <= R; ++Dx)
		{
			const FIntPoint C(FocusChunk.X + Dx, FocusChunk.Y + Dy);
			if (!Chunks.Contains(PackChunk(C)))
			{
				PendingChunks.Add(C);
			}
		}
	}
	PendingChunks.Sort([this](const FIntPoint& A, const FIntPoint& B)
	{
		const int32 DA = FMath::Square(A.X - FocusChunk.X) + FMath::Square(A.Y - FocusChunk.Y);
		const int32 DB = FMath::Square(B.X - FocusChunk.X) + FMath::Square(B.Y - FocusChunk.Y);
		if (DA != DB)
		{
			return DA > DB; // farthest first so Pop() returns the nearest
		}
		if (A.X != B.X)
		{
			return A.X > B.X;
		}
		return A.Y > B.Y;
	});
}

void UExoTreeSubsystem::BuildChunk(const FIntPoint& Coord)
{
	const double Start = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	UExoChunkSubsystem* ChunksSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!ChunksSub || !ChunksSub->IsWorldInitialized() || !WorldActor)
	{
		return;
	}

	FExoTreeGenParams Params;
	Params.Seed = WorldSeed;
	Params.SpawnClearPos = SpawnClearPos;
	TArray<FExoTreeGenEntry> Entries;
	FExoTreeGenerator::GenerateChunk(ChunksSub->GetGenerator(), Params, Coord, Entries);

	FChunkRuntime Runtime;
	Runtime.Coord = Coord;
	Runtime.TreeIds.Reserve(Entries.Num());

	TMap<uint8, TArray<FTransform>> BatchXf;
	TMap<uint8, TArray<uint64>> BatchIds;

	for (const FExoTreeGenEntry& E : Entries)
	{
		if (E.Id == 0 || LoadedTrees.Contains(E.Id))
		{
			continue;
		}
		FLoadedTree LT;
		LT.Gen = E;
		LT.Chunk = Coord;
		LoadedTrees.Add(E.Id, LT);
		Runtime.TreeIds.Add(E.Id);

		const FExoTreeMod* Mod = Mods.Find(E.Id);
		if (Mod && Mod->State != EExoTreeState::Standing)
		{
			if (Mod->State == EExoTreeState::Harvested)
			{
				// Fully harvested: no trunk instance / actor; the server restores the stick pile if it was not looted.
				if (bAuthoritative)
				{
					SpawnStickPileIfNeeded(E.Id);
				}
			}
			else
			{
				// Persisted / replicated modification: spawn the actor directly (no HISM instance).
				SyncActorForTree(E.Id, false, false, 0);
			}
		}
		else
		{
			BatchXf.FindOrAdd(E.Variant).Add(FTransform(FRotator(0.0f, E.Yaw, 0.0f), E.Pos, FVector(E.Scale)));
			BatchIds.FindOrAdd(E.Variant).Add(E.Id);
		}
	}
	for (auto& Pair : BatchXf)
	{
		const TArray<uint64>& Ids = BatchIds.FindChecked(Pair.Key);
		WorldActor->AddTrees(Pair.Key, Pair.Value, Ids);
	}
	Chunks.Add(PackChunk(Coord), MoveTemp(Runtime));

	LastChunkGenMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	TotalChunkGenMs += LastChunkGenMs;
	++ChunkGenSamples;
	if (ExoStreamLogEnabled() && LastChunkGenMs >= 2.0)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamTrees: chunk (%d,%d) built in %.2fms (%d trees) t=%.3f"),
			Coord.X, Coord.Y, LastChunkGenMs, Entries.Num(), GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0);
	}
}

void UExoTreeSubsystem::UnloadChunk(int64 Key)
{
	FChunkRuntime* RT = Chunks.Find(Key);
	if (!RT)
	{
		return;
	}
	for (uint64 TreeId : RT->TreeIds)
	{
		if (Actors.Contains(TreeId))
		{
			RemoveActorForTree(TreeId);
		}
		else if (WorldActor)
		{
			WorldActor->RemoveTree(TreeId);
		}
		DestroyStickPile(TreeId);
		LoadedTrees.Remove(TreeId);
	}
	// NOTE: the caller removes the map entry (RefreshDesiredChunks uses It.RemoveCurrent() while iterating).
}

// ============================================================================ Mods / actors

FExoTreeMod UExoTreeSubsystem::MakeModFromGen(const FExoTreeGenEntry& Gen) const
{
	FExoTreeMod M;
	M.TreeId = Gen.Id;
	M.Variant = Gen.Variant;
	M.State = EExoTreeState::Standing;
	M.MaxHealth = Gen.MaxHealth;
	M.Health = Gen.MaxHealth;
	M.BasePos = Gen.Pos;
	M.Yaw = Gen.Yaw;
	M.Scale = Gen.Scale;
	return M;
}

EExoTreeState UExoTreeSubsystem::GetTreeState(uint64 TreeId) const
{
	if (const FExoTreeMod* M = Mods.Find(TreeId))
	{
		return M->State;
	}
	return EExoTreeState::Standing;
}

bool UExoTreeSubsystem::IsActorFalling(uint64 TreeId) const
{
	if (const TObjectPtr<AExoAlderActor>* A = Actors.Find(TreeId))
	{
		return A && (*A) && (*A)->IsFallingNow();
	}
	return false;
}

FExoTreeInfo UExoTreeSubsystem::MakeInfo(const FLoadedTree& T) const
{
	const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(T.Gen.Variant);
	FExoTreeInfo Info;
	Info.Id = T.Gen.Id;
	Info.Variant = T.Gen.Variant;
	Info.State = EExoTreeState::Standing;
	Info.ChunkCoord = T.Chunk;
	Info.BasePositionCm = T.Gen.Pos;
	Info.YawDegrees = T.Gen.Yaw;
	Info.Scale = T.Gen.Scale;
	Info.HeightCm = T.Gen.HeightCm;
	Info.TrunkRadiusCm = FExoTreeRegistry::TrunkRadiusAtZ(T.Gen.Variant, T.Gen.Scale, 80.0f);
	Info.CrownRadiusCm = Def.MeshCrownRadiusCm * T.Gen.Scale;
	Info.MaxHealth = T.Gen.MaxHealth;
	Info.Health = T.Gen.MaxHealth;
	if (const FExoTreeMod* M = Mods.Find(T.Gen.Id))
	{
		Info.State = M->State;
		Info.Health = M->Health;
		Info.MaxHealth = M->MaxHealth;
		Info.DamageStage = M->Stage;
		Info.LastHitZ = M->HitZ;
		Info.LastHitYaw = M->HitYaw;
		Info.FallYaw = M->FallYaw;
		Info.bHasRest = M->bHasRest;
		Info.RestLoc = M->RestLoc;
		Info.RestRot = M->RestRot;
		Info.LogsRemaining = M->LogsRemaining;
		Info.LogsTotal = M->LogsTotal;
		Info.bFelledSettled = (M->State == EExoTreeState::Felled) && !IsActorFalling(T.Gen.Id);
	}
	return Info;
}

bool UExoTreeSubsystem::GetTreeInfo(uint64 TreeId, FExoTreeInfo& OutInfo) const
{
	const FLoadedTree* T = LoadedTrees.Find(TreeId);
	if (!T)
	{
		return false;
	}
	OutInfo = MakeInfo(*T);
	return true;
}

bool UExoTreeSubsystem::ComputeRestTransform(const FExoTreeGenEntry& Gen, float FallYawDeg, FVector& OutLoc, FRotator& OutRot) const
{
	UWorld* World = GetWorld();
	const UExoChunkSubsystem* ChunksSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	const float DirRad = FMath::DegreesToRadians(FallYawDeg);
	const FVector Dir(FMath::Cos(DirRad), FMath::Sin(DirRad), 0.0);
	const double Bx = Gen.Pos.X;
	const double By = Gen.Pos.Y;
	auto GroundAt = [ChunksSub, &Dir, Bx, By, &Gen](float AlongCm) -> float
	{
		const float X = static_cast<float>(Bx + Dir.X * AlongCm);
		const float Y = static_cast<float>(By + Dir.Y * AlongCm);
		if (ChunksSub && ChunksSub->IsWorldInitialized())
		{
			return ChunksSub->GetTerrainHeightCm(X, Y);
		}
		return static_cast<float>(Gen.Pos.Z);
	};
	const float HingeRadius = FExoTreeRegistry::TrunkRadiusAtZ(Gen.Variant, Gen.Scale, 15.0f);
	ExoTreeMath::ComputeRestPose(Gen.Pos, FallYawDeg, Gen.HeightCm, HingeRadius, GroundAt, OutLoc, OutRot);
	return true;
}

FExoTreeNetEvent UExoTreeSubsystem::MakeEvent(const FExoTreeMod& Mod, EExoTreeEventType Type, bool bSilent) const
{
	FExoTreeNetEvent Ev;
	Ev.TreeId = Mod.TreeId;
	Ev.Type = static_cast<uint8>(Type);
	Ev.Variant = Mod.Variant;
	Ev.Stage = Mod.Stage;
	Ev.LogsRemaining = Mod.LogsRemaining;
	Ev.LogsTotal = Mod.LogsTotal;
	Ev.Health = Mod.Health;
	Ev.MaxHealth = Mod.MaxHealth;
	Ev.HitZ = Mod.HitZ;
	Ev.HitYaw = Mod.HitYaw;
	Ev.FallYaw = Mod.FallYaw;
	Ev.Yaw = Mod.Yaw;
	Ev.Scale = Mod.Scale;
	Ev.BasePos = Mod.BasePos;
	Ev.SetSilent(bSilent);
	if (Mod.bHasRest)
	{
		Ev.SetRest(Mod.RestLoc, Mod.RestRot);
	}
	return Ev;
}

void UExoTreeSubsystem::BroadcastEvent(const FExoTreeNetEvent& Event)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (World->GetNetMode() == NM_Standalone)
	{
		return;
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get()))
		{
			if (!PC->IsLocalController())
			{
				PC->Client_ReceiveTreeEvent(Event);
			}
		}
	}
}

AExoAlderActor* UExoTreeSubsystem::SpawnActor(const FLoadedTree& Tree, const FExoTreeMod& Mod)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	// Same transform as the HISM instance that represented this tree: yaw + position + uniform scale.
	AExoAlderActor* A = World->SpawnActor<AExoAlderActor>(AExoAlderActor::StaticClass(), Tree.Gen.Pos, FRotator(0.0f, Tree.Gen.Yaw, 0.0f), Params);
	if (!A)
	{
		return nullptr;
	}
	TWeakObjectPtr<UExoTreeSubsystem> WeakThis(this);
	A->SetOnSettled([WeakThis](AExoAlderActor* Actor, uint64 Id, const FVector& L, const FRotator& R)
	{
		if (UExoTreeSubsystem* Self = WeakThis.Get())
		{
			Self->OnActorSettled(Actor, Id, L, R);
		}
	});
	Actors.Add(Tree.Gen.Id, A);
	return A;
}

void UExoTreeSubsystem::RemoveActorForTree(uint64 TreeId)
{
	if (TObjectPtr<AExoAlderActor>* Found = Actors.Find(TreeId))
	{
		if (AExoAlderActor* A = *Found)
		{
			A->SetOnSettled(nullptr);
			A->Destroy();
		}
		Actors.Remove(TreeId);
	}
}

void UExoTreeSubsystem::RemoveVisualForTree(uint64 TreeId)
{
	if (TObjectPtr<AExoAlderActor>* Found = Actors.Find(TreeId))
	{
		if (*Found && !(*Found)->IsFelledNow())
		{
			return; // actor already represents the tree
		}
	}
	if (WorldActor)
	{
		WorldActor->RemoveTree(TreeId);
	}
}

void UExoTreeSubsystem::SyncActorForTree(uint64 TreeId, bool bJustFelledLive, bool bPlayFx, uint8 HitSeed)
{
	const FLoadedTree* Tree = LoadedTrees.Find(TreeId);
	const FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Tree || !Mod)
	{
		return;
	}
	// Stage 5.5: if the tree is still growing in, finish its HISM growth first so the actor (spawned at the full
	// authored scale below) takes over at the exact transform with no size jump or visible gap.
	if (WorldActor)
	{
		WorldActor->FinishAllSpawnAnimation(TreeId);
	}
	// Handoff order: create + initialise the actor with the exact HISM transform first, then
	// remove the HISM instance in the same frame -> no visible jump or gap.
	AExoAlderActor* A = nullptr;
	if (TObjectPtr<AExoAlderActor>* Found = Actors.Find(TreeId))
	{
		A = *Found;
	}
	if (!A)
	{
		A = SpawnActor(*Tree, *Mod);
	}
	if (!A)
	{
		return;
	}
	const FExoTreeGenEntry& G = Tree->Gen;
	if (Mod->State == EExoTreeState::Damaged)
	{
		if (bPlayFx)
		{
			A->InitStanding(TreeId, G.Variant, G.Pos, G.Yaw, G.Scale, Mod->Health, Mod->MaxHealth, Mod->Stage, Mod->HitZ, Mod->HitYaw, true, HitSeed);
		}
		else
		{
			A->InitStanding(TreeId, G.Variant, G.Pos, G.Yaw, G.Scale, Mod->Health, Mod->MaxHealth, Mod->Stage, Mod->HitZ, Mod->HitYaw, false, 0);
		}
	}
	else if (Mod->State == EExoTreeState::Felled)
	{
		A->InitStanding(TreeId, G.Variant, G.Pos, G.Yaw, G.Scale, Mod->Health, Mod->MaxHealth, Mod->Stage, Mod->HitZ, Mod->HitYaw, false, 0);
		FVector RestLoc = Mod->RestLoc;
		FRotator RestRot = Mod->RestRot;
		if (!Mod->bHasRest)
		{
			ComputeRestTransform(G, Mod->FallYaw, RestLoc, RestRot);
		}
		if (bJustFelledLive)
		{
			// Felling blow: chip burst + shake at the cut, then the hinge fall with creak/impact.
			A->ApplyDamage(0.0f, Mod->MaxHealth, Mod->Stage, Mod->HitZ, Mod->HitYaw, bPlayFx, HitSeed);
			A->BeginFalling(Mod->FallYaw, RestLoc, RestRot, /*bAnimate*/ true, bPlayFx);
		}
		else
		{
			A->SnapFelled(RestLoc, RestRot);
		}
	}
	if (WorldActor)
	{
		WorldActor->RemoveTree(TreeId);
	}
	RefreshCollidersNow();
}

void UExoTreeSubsystem::OnActorSettled(AExoAlderActor* Actor, uint64 TreeId, const FVector& RestLoc, const FRotator& RestRot)
{
	if (!bAuthoritative)
	{
		return;
	}
	if (FExoTreeMod* Mod = Mods.Find(TreeId))
	{
		Mod->State = EExoTreeState::Felled;
		Mod->bHasRest = true;
		Mod->RestLoc = RestLoc;
		Mod->RestRot = RestRot;
		Mod->FallYaw = Actor ? Actor->GetFallYawDegrees() : Mod->FallYaw;
		BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Settled, /*bSilent*/ true));
		MarkDirty();
	}
}

void UExoTreeSubsystem::ApplyNetEvent(const FExoTreeNetEvent& Event)
{
	if (bAuthoritative || !bWorldInitialized || Event.TreeId == 0)
	{
		return;
	}
	const EExoTreeEventType Type = static_cast<EExoTreeEventType>(Event.Type);
	FExoTreeMod* Mod = Mods.Find(Event.TreeId);
	if (!Mod)
	{
		if (Type == EExoTreeEventType::Settled)
		{
			return; // nothing to settle without a felling record
		}
		FExoTreeMod NewMod;
		NewMod.TreeId = Event.TreeId;
		Mod = &Mods.Add(Event.TreeId, NewMod);
	}
	Mod->Variant = Event.Variant;
	Mod->MaxHealth = FMath::Max(Event.MaxHealth, 1.0f);
	Mod->Health = FMath::Clamp(Event.Health, 0.0f, Mod->MaxHealth);
	Mod->Stage = Event.Stage;
	Mod->LogsRemaining = Event.LogsRemaining;
	Mod->LogsTotal = Event.LogsTotal;
	Mod->HitZ = Event.HitZ;
	Mod->HitYaw = Event.HitYaw;
	Mod->FallYaw = Event.FallYaw;
	Mod->Yaw = Event.Yaw;
	Mod->Scale = Event.Scale;
	Mod->BasePos = Event.BasePos;
	const bool bSilent = Event.IsSilent();
	const bool bLoaded = LoadedTrees.Contains(Event.TreeId);

	switch (Type)
	{
	case EExoTreeEventType::Damage:
		if (Mod->State == EExoTreeState::Felled)
		{
			return; // stale damage after felling
		}
		Mod->State = EExoTreeState::Damaged;
		if (bLoaded)
		{
			SyncActorForTree(Event.TreeId, false, !bSilent, 0);
		}
		break;

	case EExoTreeEventType::Fell:
	{
		if (Mod->State == EExoTreeState::Felled && Mod->bHasRest && bSilent)
		{
			return; // already restored as felled
		}
		const bool bWasFelledWithRest = (Mod->State == EExoTreeState::Felled) && Mod->bHasRest;
		Mod->State = EExoTreeState::Felled;
		if (Event.HasRest())
		{
			Mod->bHasRest = true;
			Mod->RestLoc = Event.RestLoc;
			Mod->RestRot = Event.RestRot;
		}
		if (bWasFelledWithRest)
		{
			break;
		}
		if (bLoaded)
		{
			SyncActorForTree(Event.TreeId, !bSilent, !bSilent, 0);
		}
		break;
	}

	case EExoTreeEventType::Settled:
	{
		Mod->State = EExoTreeState::Felled;
		if (Event.HasRest())
		{
			Mod->bHasRest = true;
			Mod->RestLoc = Event.RestLoc;
			Mod->RestRot = Event.RestRot;
		}
		if (bLoaded)
		{
			AExoAlderActor* A = Actors.FindRef(Event.TreeId);
			if (A && Mod->bHasRest)
			{
				if (!A->IsFelledNow())
				{
					A->SnapFelled(Mod->RestLoc, Mod->RestRot);
				}
			}
			else if (!A)
			{
				SyncActorForTree(Event.TreeId, false, false, 0);
			}
		}
		break;
	}
	case EExoTreeEventType::Harvest:
	{
		if (Mod->State != EExoTreeState::Felled)
		{
			return;
		}
		Mod->LogsRemaining = Event.LogsRemaining;
		Mod->LogsTotal = Event.LogsTotal;
		if (bLoaded && !bSilent)
		{
			if (AExoAlderActor* A = Actors.FindRef(Event.TreeId))
			{
				A->PlayHarvestFx(A->GetActorLocation() + FVector(0.0, 0.0, 45.0), static_cast<uint8>((Event.TreeId ^ 0x77u) & 0xFFu));
			}
		}
		break;
	}

	case EExoTreeEventType::Harvested:
	{
		Mod->State = EExoTreeState::Harvested;
		Mod->LogsRemaining = 0;
		Mod->LogsTotal = Event.LogsTotal;
		if (bLoaded)
		{
			RemoveActorForTree(Event.TreeId);
		}
		break;
	}

	default:
		break;
	}
}

void UExoTreeSubsystem::SendSyncTo(AExoPlayerController* Requester)
{
	if (!bAuthoritative || !Requester)
	{
		return;
	}
	TArray<FExoTreeNetEvent> Events;
	Events.Reserve(Mods.Num());
	for (const auto& Pair : Mods)
	{
		const FExoTreeMod& Mod = Pair.Value;
		if (Mod.State == EExoTreeState::Damaged)
		{
			Events.Add(MakeEvent(Mod, EExoTreeEventType::Damage, /*bSilent*/ true));
		}
		else if (Mod.State == EExoTreeState::Felled)
		{
			Events.Add(MakeEvent(Mod, EExoTreeEventType::Fell, /*bSilent*/ true));
		}
		else if (Mod.State == EExoTreeState::Harvested)
		{
			Events.Add(MakeEvent(Mod, EExoTreeEventType::Harvested, /*bSilent*/ true));
		}
	}
	SyncEventsSent += Events.Num();
	Requester->Client_ReceiveTreeSync(Events, WorldSeed);
	UE_LOG(LogExoNet, Log, TEXT("Tree sync snapshot sent to %s: %d record(s), seed %u."), *Requester->GetName(), Events.Num(), WorldSeed);
}

// ============================================================================ Trace / queries

bool UExoTreeSubsystem::TraceAxeTarget(const FVector& OriginCm, const FVector& Direction, float MaxDistanceCm, FExoAxeTarget& OutTarget) const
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
	uint64 BestId = 0;
	ExoTreeMath::FTrunkHit BestHit;
	float BestT = MaxDistanceCm + 1.0f;

	auto IsTargettable = [this](uint64 TreeId) -> bool
	{
		const EExoTreeState State = GetTreeState(TreeId);
		if (State == EExoTreeState::Felled || State == EExoTreeState::Harvested)
		{
			return false;
		}
		if (IsActorFalling(TreeId))
		{
			return false;
		}
		return true;
	};

	// Pass 1: exact ray vs trunk cylinder.
	for (const auto& Pair : LoadedTrees)
	{
		const FLoadedTree& T = Pair.Value;
		if (!IsTargettable(T.Gen.Id))
		{
			continue;
		}
		// Cheap reject: tree must be within reach of the ray origin.
		const float Reach = MaxDistanceCm + T.Gen.HeightCm * 0.2f + 80.0f;
		if (FVector::DistSquared2D(OriginCm, T.Gen.Pos) > Reach * Reach)
		{
			continue;
		}
		float MinZ, MaxZ;
		FExoTreeRegistry::ChopBand(T.Gen.Variant, T.Gen.Scale, MinZ, MaxZ);
		const float LowZ = FMath::Max(8.0f, MinZ - 10.0f);
		const float HighZ = MaxZ + 28.0f;
		const float Radius = FExoTreeRegistry::TrunkRadiusAtZ(T.Gen.Variant, T.Gen.Scale, FMath::Clamp(0.5f * (MinZ + MaxZ), 20.0f, 110.0f)) + 2.0f;
		ExoTreeMath::FTrunkHit Hit;
		if (ExoTreeMath::RayVsTrunk(OriginCm, Dir, T.Gen.Pos, Radius, LowZ, HighZ, MaxDistanceCm, Hit) && Hit.T < BestT)
		{
			BestT = Hit.T;
			BestId = T.Gen.Id;
			BestHit = Hit;
			bFound = true;
		}
	}

	// Pass 2: aim assist (ray passes near the trunk axis within TreeSubAimAssistRadiusCm).
	if (!bFound)
	{
		float BestScore = TNumericLimits<float>::Max();
		for (const auto& Pair : LoadedTrees)
		{
			const FLoadedTree& T = Pair.Value;
			if (!IsTargettable(T.Gen.Id))
			{
				continue;
			}
			if (FVector::DistSquared2D(OriginCm, T.Gen.Pos) > FMath::Square(MaxDistanceCm + 200.0f))
			{
				continue;
			}
			float MinZ, MaxZ;
			FExoTreeRegistry::ChopBand(T.Gen.Variant, T.Gen.Scale, MinZ, MaxZ);
			const float Radius = FExoTreeRegistry::TrunkRadiusAtZ(T.Gen.Variant, T.Gen.Scale, FMath::Clamp(0.5f * (MinZ + MaxZ), 20.0f, 110.0f));
			float HitT = 0.0f;
			ExoTreeMath::FTrunkHit Hit;
			if (ExoTreeMath::AimAssistTrunk(OriginCm, Dir, T.Gen.Pos, Radius, MinZ, MaxZ + 20.0f, MaxDistanceCm, TreeSubAimAssistRadiusCm, HitT, Hit))
			{
				// Prefer the tree whose trunk axis is closest to the ray (lateral offset + small distance weight).
				const FVector AxisPoint(T.Gen.Pos.X, T.Gen.Pos.Y, OriginCm.Z + Dir.Z * HitT);
				const FVector RayPoint = OriginCm + Dir * HitT;
				const float Lateral = FVector::Dist2D(AxisPoint, RayPoint);
				const float Score = Lateral + 0.03f * HitT;
				if (Score < BestScore)
				{
					BestScore = Score;
					BestT = HitT;
					BestId = T.Gen.Id;
					BestHit = Hit;
					bFound = true;
				}
			}
		}
	}

	if (!bFound)
	{
		return false;
	}
	const FLoadedTree* T = LoadedTrees.Find(BestId);
	if (!T)
	{
		return false;
	}
	const FExoTreeInfo Info = MakeInfo(*T);
	OutTarget.bHit = true;
	OutTarget.Id = BestId;
	OutTarget.Kind = EVegetationKind::Tree;
	OutTarget.Species = FExoTreeRegistry::MapToLegacySpecies(T->Gen.Variant);
	OutTarget.ChunkCoord = FIntVector(T->Chunk.X, T->Chunk.Y, 0);
	OutTarget.HitPointCm = BestHit.Point;
	OutTarget.HitNormal = BestHit.Normal;
	OutTarget.DistanceCm = BestT;
	OutTarget.Health = Info.Health;
	OutTarget.MaxHealth = Info.MaxHealth;
	return true;
}

bool UExoTreeSubsystem::FindNearestTree(const FVector& PositionCm, float MaxDistanceCm, FExoAxeTarget& OutTarget) const
{
	OutTarget = FExoAxeTarget();
	if (!bWorldInitialized)
	{
		return false;
	}
	bool bFound = false;
	float BestSurfaceDist = MaxDistanceCm;
	uint64 BestId = 0;
	for (const auto& Pair : LoadedTrees)
	{
		const FLoadedTree& T = Pair.Value;
		const EExoTreeState State = GetTreeState(T.Gen.Id);
		if (State == EExoTreeState::Felled || State == EExoTreeState::Harvested || IsActorFalling(T.Gen.Id))
		{
			continue;
		}
		const float Radius = FExoTreeRegistry::TrunkRadiusAtZ(T.Gen.Variant, T.Gen.Scale, 80.0f);
		const float SurfaceDist = static_cast<float>(FVector::Dist2D(PositionCm, T.Gen.Pos)) - Radius;
		if (SurfaceDist < BestSurfaceDist)
		{
			BestSurfaceDist = SurfaceDist;
			BestId = T.Gen.Id;
			bFound = true;
		}
	}
	if (!bFound)
	{
		return false;
	}
	const FLoadedTree* T = LoadedTrees.Find(BestId);
	if (!T)
	{
		return false;
	}
	const FExoTreeInfo Info = MakeInfo(*T);
	FVector ToPos(PositionCm.X - T->Gen.Pos.X, PositionCm.Y - T->Gen.Pos.Y, 0.0);
	if (!ToPos.Normalize())
	{
		ToPos = FVector::ForwardVector;
	}
	float MinZ, MaxZ;
	FExoTreeRegistry::ChopBand(T->Gen.Variant, T->Gen.Scale, MinZ, MaxZ);
	const float HitZ = FMath::Clamp(110.0f, MinZ, MaxZ);
	const float Radius = FExoTreeRegistry::TrunkRadiusAtZ(T->Gen.Variant, T->Gen.Scale, HitZ);
	OutTarget.bHit = true;
	OutTarget.Id = BestId;
	OutTarget.Kind = EVegetationKind::Tree;
	OutTarget.Species = FExoTreeRegistry::MapToLegacySpecies(T->Gen.Variant);
	OutTarget.ChunkCoord = FIntVector(T->Chunk.X, T->Chunk.Y, 0);
	OutTarget.HitPointCm = T->Gen.Pos + ToPos * Radius + FVector(0.0, 0.0, HitZ);
	OutTarget.HitNormal = ToPos;
	OutTarget.DistanceCm = FMath::Max(BestSurfaceDist, 0.0f);
	OutTarget.Health = Info.Health;
	OutTarget.MaxHealth = Info.MaxHealth;
	return true;
}

// ============================================================================ Authoritative hit

bool UExoTreeSubsystem::ApplyAxeHit(uint64 TreeId, const FVector& HitPointCm, const FVector& HitDirection, float Damage, uint8 Seed, AExoPlayerController* Requester)
{
	if (!bAuthoritative || !bWorldInitialized || TreeId == 0)
	{
		return false;
	}
	FLoadedTree* Tree = LoadedTrees.Find(TreeId);
	if (!Tree)
	{
		return false;
	}
	FExoTreeMod* Mod = Mods.Find(TreeId);
	if (Mod && (Mod->State == EExoTreeState::Felled || Mod->State == EExoTreeState::Harvested))
	{
		return false;
	}
	if (AExoAlderActor* Existing = Actors.FindRef(TreeId))
	{
		if (Existing->IsFallingNow() || Existing->IsFelledNow())
		{
			return false;
		}
	}
	if (HitPointCm.ContainsNaN() || HitDirection.ContainsNaN() || !FMath::IsFinite(Damage))
	{
		return false;
	}

	UWorld* World = GetWorld();
	const double NowReal = FPlatformTime::Seconds();
	const double NowWorld = World ? World->GetTimeSeconds() : 0.0;
	if (Requester)
	{
		double& Last = LastHitRealTime.FindOrAdd(Requester);
		if (Last > 0.0 && NowReal - Last < TreeSubHitRateLimitSeconds)
		{
			return false;
		}
		if (const APawn* Pawn = Requester->GetPawn())
		{
			const FVector PawnChest = Pawn->GetActorLocation() + FVector(0.0, 0.0, 60.0);
			if (FVector::Dist(PawnChest, Tree->Gen.Pos + FVector(0.0, 0.0, 80.0)) > TreeSubMaxHitRangeFromPawnCm)
			{
				UE_LOG(LogExoNet, Verbose, TEXT("Rejected out-of-range tree axe hit on #%016llx."), static_cast<unsigned long long>(TreeId));
				return false;
			}
		}
		else
		{
			return false;
		}
	}

	const float ClampedDamage = FMath::Clamp(Damage, 1.0f, 60.0f);
	FVector Dir = HitDirection;
	if (!Dir.Normalize())
	{
		Dir = FVector::ForwardVector;
	}

	if (!Mod)
	{
		Mod = &Mods.Add(TreeId, MakeModFromGen(Tree->Gen));
	}
	const float MaxHealth = FMath::Max(1.0f, Mod->MaxHealth);
	const float OldHealth = FMath::Clamp(Mod->Health, 0.0f, MaxHealth);
	const float NewHealth = FMath::Max(0.0f, OldHealth - ClampedDamage);

	// ---- chop position (height above the base clamped to the usable trunk band)
	float MinZ, MaxZ;
	FExoTreeRegistry::ChopBand(Tree->Gen.Variant, Tree->Gen.Scale, MinZ, MaxZ);
	const float HitZ = FMath::Clamp(static_cast<float>(HitPointCm.Z - Tree->Gen.Pos.Z), MinZ, MaxZ);
	FVector ToHit(static_cast<float>(HitPointCm.X - Tree->Gen.Pos.X), static_cast<float>(HitPointCm.Y - Tree->Gen.Pos.Y), 0.0);
	if (!ToHit.Normalize())
	{
		ToHit = FVector(-Dir.X, -Dir.Y, 0.0);
		if (!ToHit.Normalize())
		{
			ToHit = TreeSubVectorFromYaw(Tree->Gen.Yaw);
		}
	}
	const float HitYaw = TreeSubYawFromVectorXY(ToHit);

	Mod->Health = NewHealth;
	Mod->MaxHealth = MaxHealth;
	Mod->HitZ = HitZ;
	Mod->HitYaw = HitYaw;
	const float DamageFrac = 1.0f - NewHealth / MaxHealth;
	Mod->Stage = static_cast<uint8>(FMath::Clamp(FMath::CeilToInt(DamageFrac * static_cast<float>(TreeSubMaxHpStage)), 1, TreeSubMaxHpStage));
	if (NewHealth <= 0.01f)
	{
		Mod->Stage = TreeSubMaxHpStage;
	}
	if (Requester)
	{
		LastHitRealTime[Requester] = NowReal;
	}
	(void)NowWorld;

	if (NewHealth > 0.01f)
	{
		// ---- non-fatal hit: damaged standing tree
		Mod->State = EExoTreeState::Damaged;
		SyncActorForTree(TreeId, false, true, Seed);
		BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Damage, /*bSilent*/ false));
		MarkDirty();
		RefreshCollidersNow();
		UE_LOG(LogExoWorld, Log, TEXT("Black Alder hit %s #%016llx by %s: hp %.0f/%.0f stage=%u hitZ=%.0f hitYaw=%.0f."),
			*FExoTreeRegistry::Get(Tree->Gen.Variant).AssetName, static_cast<unsigned long long>(TreeId),
			Requester ? *Requester->GetName() : TEXT("host"), NewHealth, MaxHealth, static_cast<uint32>(Mod->Stage), HitZ, HitYaw);
		return true;
	}

	// ---- felling blow
	FVector FallDir(Dir.X, Dir.Y, 0.0);
	if (!FallDir.Normalize())
	{
		FallDir = ToHit * -1.0f;
	}
	const float FallYaw = TreeSubYawFromVectorXY(FallDir);
	FVector RestLoc;
	FRotator RestRot;
	ComputeRestTransform(Tree->Gen, FallYaw, RestLoc, RestRot);
	Mod->State = EExoTreeState::Felled;
	Mod->FallYaw = FallYaw;
	Mod->bHasRest = true;
	Mod->RestLoc = RestLoc;
	Mod->RestRot = RestRot;
	Mod->LogsTotal = static_cast<uint8>(FMath::Clamp(FExoTreeRegistry::ComputeHarvestLogs(Tree->Gen.Variant, Tree->Gen.Scale), 1, 4));
	Mod->LogsRemaining = Mod->LogsTotal;
	Mod->bPileLooted = false;

	// Wood yield straight into the Stage 4 inventory of the requester (host if no requester).
	const int32 Yield = FExoTreeRegistry::ComputeWoodYield(TreeId, Tree->Gen.Variant, Tree->Gen.Scale);
	AExoPlayerController* Receiver = Requester ? Requester : FindLocalController();
	int32 Granted = 0;
	if (Receiver)
	{
		if (UExoInventoryComponent* Inv = Receiver->GetInventory())
		{
			const int32 Overflow = Inv->GrantItem(FName(TEXT("wood_log")), Yield);
			Granted = Yield - FMath::Clamp(Overflow, 0, Yield);
		}
	}
	WoodGrantedTotal += Granted;
	LastWoodYield = Granted;

	// Actor: reuse the damaged actor if one exists (SyncActorForTree handles both paths).
	SyncActorForTree(TreeId, /*bJustFelledLive*/ true, /*bPlayFx*/ true, Seed);
	BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Fell, /*bSilent*/ false));
	MarkDirty();
	RefreshCollidersNow();

	UE_LOG(LogExoWorld, Log, TEXT("Felled Black Alder %s #%016llx by %s: hp=%.0f dmg=%.0f hitZ=%.0f fallYaw=%.0f rest=(%.0f,%.0f,%.0f) wood_log +%d, F-harvest logs=%u."),
		*FExoTreeRegistry::Get(Tree->Gen.Variant).AssetName, static_cast<unsigned long long>(TreeId),
		Requester ? *Requester->GetName() : TEXT("host"), OldHealth, ClampedDamage, HitZ, FallYaw, RestLoc.X, RestLoc.Y, RestLoc.Z, Granted, static_cast<uint32>(Mod->LogsTotal));
	return true;
}

bool UExoTreeSubsystem::DebugFellTree(uint64 TreeId, float FallYawDegrees)
{
	if (!bAuthoritative || !bWorldInitialized)
	{
		return false;
	}
	FLoadedTree* Tree = LoadedTrees.Find(TreeId);
	if (!Tree)
	{
		return false;
	}
	if (GetTreeState(TreeId) == EExoTreeState::Felled && !IsActorFalling(TreeId))
	{
		return false;
	}
	FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Mod)
	{
		Mod = &Mods.Add(TreeId, MakeModFromGen(Tree->Gen));
	}
	const float FallYaw = FRotator::NormalizeAxis(FallYawDegrees);
	FVector RestLoc;
	FRotator RestRot;
	ComputeRestTransform(Tree->Gen, FallYaw, RestLoc, RestRot);
	Mod->State = EExoTreeState::Felled;
	Mod->Health = 0.0f;
	Mod->Stage = TreeSubMaxHpStage;
	Mod->FallYaw = FallYaw;
	Mod->bHasRest = true;
	Mod->RestLoc = RestLoc;
	Mod->RestRot = RestRot;
	Mod->LogsTotal = static_cast<uint8>(FMath::Clamp(FExoTreeRegistry::ComputeHarvestLogs(Tree->Gen.Variant, Tree->Gen.Scale), 1, 4));
	Mod->LogsRemaining = Mod->LogsTotal;
	Mod->bPileLooted = false;
	SyncActorForTree(TreeId, true, true, static_cast<uint8>((TreeId & 0xFFu) | 1u));
	BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Fell, /*bSilent*/ false));
	MarkDirty();
	RefreshCollidersNow();
	return true;
}

// ============================================================================ Persistence

bool UExoTreeSubsystem::SaveToDisk()
{
	if (!bAuthoritative)
	{
		return false;
	}
	if (SlotDir.IsEmpty())
	{
		bDirty = false;
		return false;
	}
	TArray<FExoTreeMod> Records;
	ExportMods(Records);
	const FString Path = FPaths::Combine(SlotDir, ExoTreePersistence::FileName());
	const FString TempPath = Path + TEXT(".tmp");
	const bool bOk = ExoTreePersistence::SaveToFile(TempPath, WorldSeed, Records) && IFileManager::Get().Move(*Path, *TempPath, true, true);
	LastSaveRealTime = FPlatformTime::Seconds();
	LastSaveWorldTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (bOk)
	{
		bDirty = false;
		UE_LOG(LogExoSave, Verbose, TEXT("Saved tree journal: %d record(s) -> %s"), Records.Num(), *Path);
	}
	else
	{
		UE_LOG(LogExoSave, Warning, TEXT("Failed to save tree journal to %s"), *Path);
	}
	return bOk;
}

bool UExoTreeSubsystem::LoadFromDisk()
{
	if (SlotDir.IsEmpty())
	{
		return false;
	}
	const FString Path = FPaths::Combine(SlotDir, ExoTreePersistence::FileName());
	TArray<FExoTreeMod> Records;
	if (!ExoTreePersistence::LoadFromFile(Path, WorldSeed, Records))
	{
		return false;
	}
	Mods.Reset();
	for (const FExoTreeMod& M : Records)
	{
		if (M.TreeId != 0 && M.State != EExoTreeState::Standing)
		{
			Mods.Add(M.TreeId, M);
		}
	}
	UE_LOG(LogExoSave, Log, TEXT("Loaded tree journal: %d record(s) from %s"), Mods.Num(), *Path);
	return true;
}

void UExoTreeSubsystem::ExportMods(TArray<FExoTreeMod>& OutMods) const
{
	OutMods.Reset();
	OutMods.Reserve(Mods.Num());
	for (const auto& Pair : Mods)
	{
		if (Pair.Value.State != EExoTreeState::Standing)
		{
			OutMods.Add(Pair.Value);
		}
	}
	OutMods.Sort([](const FExoTreeMod& A, const FExoTreeMod& B) { return A.TreeId < B.TreeId; });
}

void UExoTreeSubsystem::ImportMods(const TArray<FExoTreeMod>& InMods)
{
	Mods.Reset();
	for (const FExoTreeMod& M : InMods)
	{
		if (M.TreeId != 0 && M.State != EExoTreeState::Standing)
		{
			Mods.Add(M.TreeId, M);
		}
	}
	MarkDirty();
}

void UExoTreeSubsystem::ResetAllTrees()
{
	for (auto& Pair : StickPiles)
	{
		if (AExoStickPileActor* Pile = Pair.Value)
		{
			Pile->Destroy();
		}
	}
	StickPiles.Reset();
	Mods.Reset();
	bDirty = true;
	// Refresh loaded chunks: remove actors and rebuild visuals.
	TArray<int64> Keys;
	Chunks.GetKeys(Keys);
	for (int64 Key : Keys)
	{
		UnloadChunk(Key);
	}
	Chunks.Reset();
	FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	StreamTimer = TreeSubStreamRefreshSeconds;
}

// ============================================================================ Stats

int32 UExoTreeSubsystem::GetGrowingInstanceCount() const
{
	return WorldActor ? WorldActor->GetGrowingInstanceCount() : 0;
}

void UExoTreeSubsystem::DebugRegrowNearFocus(int32 RadiusChunks)
{
	if (!bWorldInitialized || !WorldActor)
	{
		return;
	}
	const FVector Focus = ComputeFocus();
	const FIntPoint FC = FExoTreeGenerator::WorldToChunkXY(Focus);
	int32 Unloaded = 0;
	for (auto It = Chunks.CreateIterator(); It; ++It)
	{
		if (ChebyshevDistance(It.Value().Coord, FC) <= RadiusChunks)
		{
			UnloadChunk(It.Key());
			It.RemoveCurrent();
			++Unloaded;
		}
	}
	RefreshDesiredChunks(Focus);
	UE_LOG(LogExoWorld, Log, TEXT("Exo.Tree.Regrow: unloaded %d chunk(s) around focus (%.0f,%.0f) radius=%d: pending=%d growing=%d addedTotal=%d (Exo.Tree.SpawnAnim=%d)"),
		Unloaded, Focus.X, Focus.Y, RadiusChunks, PendingChunks.Num(), WorldActor->GetGrowingInstanceCount(), WorldActor->GetSpawnAnimatedTotal(), CVarExoTreeSpawnAnim.GetValueOnGameThread());
}

static void ExoTreeRegrowCommand(const TArray<FString>& Args, UWorld* World)
{
	UExoTreeSubsystem* Trees = World ? World->GetSubsystem<UExoTreeSubsystem>() : nullptr;
	if (!Trees || !Trees->IsWorldInitialized())
	{
		return;
	}
	const int32 Radius = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, 6) : 1;
	Trees->DebugRegrowNearFocus(Radius);
}

static FAutoConsoleCommandWithWorldAndArgs GExoTreeRegrowCmd(
	TEXT("Exo.Tree.Regrow"),
	TEXT("Stage 5.5 QA: Exo.Tree.Regrow [radiusChunks=1] - unloads and reloads the tree chunks around the local player so the tree spawn-in growth can be observed / captured."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoTreeRegrowCommand));

FExoTreeStats UExoTreeSubsystem::GetStats() const
{
	FExoTreeStats S;
	S.bInitialized = bWorldInitialized;
	S.bAuthoritative = bAuthoritative;
	S.Seed = WorldSeed;
	S.LoadedChunks = Chunks.Num();
	S.PendingChunks = PendingChunks.Num();
	S.TreesLoaded = LoadedTrees.Num();
	S.ModifiedRecords = Mods.Num();
	S.HismInstances = WorldActor ? WorldActor->GetInstanceCount() : 0;
	S.ActiveActors = Actors.Num();
	S.WoodGrantedTotal = WoodGrantedTotal;
	S.LogsHarvested = LogsHarvestedTotal;
	S.CollidersActive = WorldActor ? WorldActor->GetActiveColliderCount() : 0;
	S.LastWoodYield = LastWoodYield;
	S.SyncEventsSent = SyncEventsSent;
	S.LastChunkGenMs = LastChunkGenMs;
	S.AvgChunkGenMs = ChunkGenSamples > 0 ? TotalChunkGenMs / static_cast<double>(ChunkGenSamples) : 0.0;
	S.LastStreamTickMs = LastStreamTickMs;
	for (const auto& Pair : LoadedTrees)
	{
		const EExoTreeState State = GetTreeState(Pair.Key);
		if (State == EExoTreeState::Standing)
		{
			++S.StandingTrees;
		}
		else if (State == EExoTreeState::Damaged)
		{
			++S.DamagedTrees;
		}
		else if (State == EExoTreeState::Harvested)
		{
			++S.HarvestedTrees;
		}
		else
		{
			++S.FelledTrees;
		}
	}
	for (const auto& Pair : Actors)
	{
		if (Pair.Value && Pair.Value->IsFallingNow())
		{
			++S.FallingActors;
		}
	}
	return S;
}

// ============================================================================ Blocking trunk colliders

void UExoTreeSubsystem::RefreshCollidersNow()
{
	if (!WorldActor)
	{
		return;
	}
	const FVector Focus = ComputeFocus();
	struct FCand
	{
		float D2 = 0.0f;
		uint64 TreeId = 0;
	};
	TArray<FCand> Cands;
	Cands.Reserve(64);
	const float RadiusSq = TreeSubColliderRadiusCm * TreeSubColliderRadiusCm;
	for (const auto& Pair : LoadedTrees)
	{
		const FLoadedTree& T = Pair.Value;
		const EExoTreeState ColliderState = GetTreeState(T.Gen.Id);
		if (ColliderState != EExoTreeState::Standing && ColliderState != EExoTreeState::Damaged)
		{
			continue; // felled / harvested trees never block at the old trunk spot (the lying log has its own collision)
		}
		if (FExoTreeRegistry::Get(T.Gen.Variant).IsSapling())
		{
			continue; // young saplings can be walked through (no blocking collider)
		}
		const float D2 = static_cast<float>(FVector::DistSquared2D(Focus, T.Gen.Pos));
		if (D2 > RadiusSq)
		{
			continue;
		}
		FCand C;
		C.D2 = D2;
		C.TreeId = T.Gen.Id;
		Cands.Add(C);
	}
	Cands.Sort([](const FCand& A, const FCand& B) { return A.D2 < B.D2; });

	TArray<FExoTreeColliderDesc> Desired;
	const int32 Count = FMath::Min(Cands.Num(), TreeSubMaxColliders);
	Desired.Reserve(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		const FLoadedTree* T = LoadedTrees.Find(Cands[i].TreeId);
		if (!T)
		{
			continue;
		}
		FExoTreeColliderDesc D;
		D.TreeId = Cands[i].TreeId;
		D.BasePos = T->Gen.Pos;
		D.RadiusCm = FMath::Clamp(FExoTreeRegistry::TrunkRadiusAtZ(T->Gen.Variant, T->Gen.Scale, 70.0f) * 1.04f + 3.0f, 14.0f, 90.0f);
		D.HalfHeightCm = 180.0f; // 3.6 m tall blocking capsule at the trunk base
		Desired.Add(D);
	}
	WorldActor->UpdateColliders(Desired);
	const int32 Active = WorldActor->GetActiveColliderCount();
	if (Active != LastColliderLogCount)
	{
		LastColliderLogCount = Active;
		UE_LOG(LogExoWorld, Log, TEXT("Tree blocking colliders near player: %d active (pool %d, desired %d)."), Active, WorldActor->GetColliderPoolSize(), Desired.Num());
	}
}

// ============================================================================ Stick piles

AExoStickPileActor* UExoTreeSubsystem::FindStickPile(uint64 TreeId) const
{
	if (const TObjectPtr<AExoStickPileActor>* Found = StickPiles.Find(TreeId))
	{
		if (IsValid(*Found))
		{
			return *Found;
		}
	}
	return nullptr;
}

FVector UExoTreeSubsystem::ComputePileLocation(const FExoTreeMod& Mod) const
{
	// Beside the butt end of the fallen trunk, on the attacker side: clear of the lying log and
	// within [F] reach from where the player stood while chopping.
	const float Rad = FMath::DegreesToRadians(Mod.FallYaw);
	const FVector Dir(FMath::Cos(Rad), FMath::Sin(Rad), 0.0);
	const FVector Side(-Dir.Y, Dir.X, 0.0);
	FVector P = Mod.BasePos - Dir * 85.0f + Side * 95.0f;
	const UExoChunkSubsystem* ChunksSub = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	const float GroundZ = (ChunksSub && ChunksSub->IsWorldInitialized())
		? ChunksSub->GetTerrainHeightCm(static_cast<float>(P.X), static_cast<float>(P.Y))
		: static_cast<float>(Mod.BasePos.Z);
	P.Z = static_cast<double>(GroundZ) + 13.0;
	return P;
}

void UExoTreeSubsystem::SpawnStickPileIfNeeded(uint64 TreeId)
{
	if (!bAuthoritative)
	{
		return;
	}
	if (FindStickPile(TreeId))
	{
		return;
	}
	StickPiles.Remove(TreeId);
	const FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Mod || Mod->State != EExoTreeState::Harvested || Mod->bPileLooted)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const FVector Pos = ComputePileLocation(*Mod);
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AExoStickPileActor* Pile = World->SpawnActor<AExoStickPileActor>(AExoStickPileActor::StaticClass(), Pos, FRotator::ZeroRotator, Params);
	if (Pile)
	{
		Pile->InitPile(TreeId, TreeSubStickPileCount);
		StickPiles.Add(TreeId, Pile);
		UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx: stick pile spawned at (%.0f, %.0f, %.0f) with %d sticks."),
			static_cast<unsigned long long>(TreeId), Pos.X, Pos.Y, Pos.Z, TreeSubStickPileCount);
	}
}

void UExoTreeSubsystem::DestroyStickPile(uint64 TreeId)
{
	if (TObjectPtr<AExoStickPileActor>* Found = StickPiles.Find(TreeId))
	{
		if (IsValid(*Found))
		{
			(*Found)->Destroy();
		}
		StickPiles.Remove(TreeId);
	}
}

// ============================================================================ Felled-trunk harvesting

namespace
{
	void GetLyingTrunkSegment(const FExoTreeGenEntry& Gen, float FallYawDeg, FVector& OutA, FVector& OutB)
	{
		const float R = FExoTreeRegistry::TrunkRadiusAtZ(Gen.Variant, Gen.Scale, 80.0f);
		OutA = Gen.Pos + FVector(0.0, 0.0, R * 0.75 + 15.0);
		const float Rad = FMath::DegreesToRadians(FallYawDeg);
		const FVector Dir(FMath::Cos(Rad), FMath::Sin(Rad), 0.0);
		const float Len = FMath::Clamp(Gen.HeightCm * 0.55f, 120.0f, 900.0f);
		OutB = OutA + Dir * Len;
	}

	int32 InventoryCapacityFor(const UExoInventoryComponent& Inv, FName ItemId)
	{
		const FExoItemDef* Def = ExoItems::Find(ItemId);
		const int32 MaxStack = Def ? FMath::Max(Def->MaxStack, 1) : 99;
		int32 Cap = 0;
		for (const FExoItemStack& S : Inv.GetSlots())
		{
			if (S.IsEmpty())
			{
				Cap += MaxStack;
			}
			else if (S.ItemId == ItemId)
			{
				Cap += FMath::Max(0, MaxStack - S.Count);
			}
		}
		return Cap;
	}
}

bool UExoTreeSubsystem::ComputeTrunkNearPoint(uint64 TreeId, const FVector& Pos, FVector& OutPoint, float& OutDistCm) const
{
	const FLoadedTree* T = LoadedTrees.Find(TreeId);
	if (!T)
	{
		return false;
	}
	const FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Mod || Mod->State != EExoTreeState::Felled)
	{
		return false;
	}
	FVector A, B;
	GetLyingTrunkSegment(T->Gen, Mod->FallYaw, A, B);
	const FVector Seg = B - A;
	const float Len2 = FMath::Max(1.0f, static_cast<float>(Seg.SizeSquared()));
	const float Param = FMath::Clamp(static_cast<float>(FVector::DotProduct(Pos - A, Seg)) / Len2, 0.0f, 1.0f);
	OutPoint = A + Seg * Param;
	OutDistCm = static_cast<float>(FVector::Dist(Pos, OutPoint));
	return true;
}

bool UExoTreeSubsystem::FindHarvestTarget(const FVector& ViewLoc, const FVector& ViewDir, float ReachCm, FExoTreeInfo& OutInfo, uint64& OutTreeId) const
{
	OutTreeId = 0;
	if (!bWorldInitialized)
	{
		return false;
	}
	FVector Dir = ViewDir;
	if (!Dir.Normalize())
	{
		return false;
	}
	bool bFound = false;
	float BestScore = TNumericLimits<float>::Max();
	uint64 BestId = 0;
	for (const auto& Pair : LoadedTrees)
	{
		const FLoadedTree& T = Pair.Value;
		const FExoTreeMod* Mod = Mods.Find(T.Gen.Id);
		if (!Mod || Mod->State != EExoTreeState::Felled || Mod->LogsRemaining == 0)
		{
			continue;
		}
		if (IsActorFalling(T.Gen.Id))
		{
			continue;
		}
		FVector A, B;
		GetLyingTrunkSegment(T.Gen, Mod->FallYaw, A, B);
		const FVector Seg = B - A;
		const float Len2 = FMath::Max(1.0f, static_cast<float>(Seg.SizeSquared()));
		const float Param = FMath::Clamp(static_cast<float>(FVector::DotProduct(ViewLoc - A, Seg)) / Len2, 0.0f, 1.0f);
		const FVector Point = A + Seg * Param;
		const FVector To = Point - ViewLoc;
		const float Dist = static_cast<float>(To.Size());
		if (Dist > ReachCm)
		{
			continue;
		}
		const float Dot = Dist > 1.0f ? static_cast<float>(FVector::DotProduct(Dir, To / Dist)) : 1.0f;
		if (Dot < 0.20f && Dist > 170.0f)
		{
			continue; // must be looking roughly towards the trunk unless standing right next to it
		}
		const float Score = Dist * (1.7f - Dot);
		if (Score < BestScore)
		{
			BestScore = Score;
			BestId = T.Gen.Id;
			bFound = true;
		}
	}
	if (!bFound)
	{
		return false;
	}
	const FLoadedTree* T = LoadedTrees.Find(BestId);
	if (!T)
	{
		return false;
	}
	OutTreeId = BestId;
	OutInfo = MakeInfo(*T);
	return true;
}

void UExoTreeSubsystem::RequestHarvestLog(AExoPlayerController* PC, uint64 TreeId, bool bAll)
{
	if (!PC || TreeId == 0)
	{
		return;
	}
	if (PC->HasAuthority())
	{
		if (bAll)
		{
			ServerHarvestLogsAll(PC, TreeId);
		}
		else
		{
			ServerHarvestLog(PC, TreeId);
		}
		return;
	}
	PC->Server_RequestTreeHarvest(TreeId, bAll);
}

bool UExoTreeSubsystem::ServerHarvestLog(AExoPlayerController* PC, uint64 TreeId)
{
	if (!bAuthoritative || !bWorldInitialized || !PC || TreeId == 0)
	{
		return false;
	}
	FLoadedTree* Tree = LoadedTrees.Find(TreeId);
	FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Tree || !Mod || Mod->State != EExoTreeState::Felled || Mod->LogsRemaining == 0)
	{
		return false;
	}
	// The trunk must have finished falling before it can be harvested.
	if (AExoAlderActor* A = Actors.FindRef(TreeId))
	{
		if (!A->IsFelledNow())
		{
			return false;
		}
	}
	const APawn* Pawn = PC->GetPawn();
	if (!Pawn)
	{
		return false;
	}
	FVector NearPoint;
	float DistCm = 0.0f;
	if (!ComputeTrunkNearPoint(TreeId, Pawn->GetActorLocation(), NearPoint, DistCm) || DistCm > TreeSubHarvestReachCm)
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	double& Last = LastHarvestRealTime.FindOrAdd(PC);
	if (Last > 0.0 && Now - Last < TreeSubHarvestRateLimitSeconds)
	{
		return false;
	}
	UExoInventoryComponent* Inv = PC->GetInventory();
	if (!Inv)
	{
		return false;
	}
	// Server-side reach re-check with the deterministic trunk segment (the client's view cone is cosmetic).
	if (InventoryCapacityFor(*Inv, FName(TEXT("wood_log"))) < 1)
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Tree harvest rejected: inventory full for wood_log."));
		return false;
	}
	Last = Now;
	const int32 WoodOverflow = Inv->GrantItem(FName(TEXT("wood_log")), 1);
	if (WoodOverflow > 0)
	{
		return false;
	}
	const uint64 Hash = ExoTreeIds::Mix64(TreeId ^ (static_cast<uint64>(Mod->LogsRemaining) * 0x9E3779B97F4A7C15ULL));
	const int32 WantSticks = 1 + static_cast<int32>(Hash & 1ULL); // 1..2 sticks per log
	const int32 CanSticks = FMath::Min(WantSticks, InventoryCapacityFor(*Inv, FName(TEXT("stick"))));
	int32 GrantedSticks = 0;
	if (CanSticks > 0)
	{
		const int32 StickOverflow = Inv->GrantItem(FName(TEXT("stick")), CanSticks);
		GrantedSticks = CanSticks - FMath::Clamp(StickOverflow, 0, CanSticks);
	}
	// Stage 5.5: top-of-screen pickup feed (one line per granted item).
	Inv->NotifyOwnerPickup(FName(TEXT("wood_log")), 1);
	if (GrantedSticks > 0)
	{
		Inv->NotifyOwnerPickup(FName(TEXT("stick")), GrantedSticks);
	}
	++LogsHarvestedTotal;
	--Mod->LogsRemaining;
	MarkDirty();

	const uint8 FxSeed = static_cast<uint8>(((TreeId >> 7) ^ static_cast<uint64>(Mod->LogsRemaining * 31)) & 0xFFu);
	const FVector FxPoint = NearPoint + FVector(0.0, 0.0, 12.0);
	AExoAlderActor* Actor = Actors.FindRef(TreeId);
	if (Mod->LogsRemaining == 0)
	{
		// Last log: the trunk disappears and a pile of sticks is left for [F] pickup.
		Mod->State = EExoTreeState::Harvested;
		RemoveActorForTree(TreeId);
		SpawnStickPileIfNeeded(TreeId);
		BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Harvested, /*bSilent*/ false));
		UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx fully harvested by %s: wood_log +1, stick +%d (last log) -> trunk removed, stick pile left (%d sticks)."),
			static_cast<unsigned long long>(TreeId), *PC->GetName(), GrantedSticks, TreeSubStickPileCount);
	}
	else
	{
		if (Actor)
		{
			Actor->PlayHarvestFx(FxPoint, FxSeed);
		}
		BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Harvest, /*bSilent*/ false));
		UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx harvested by %s: wood_log +1, stick +%d, logs left %u/%u."),
			static_cast<unsigned long long>(TreeId), *PC->GetName(), GrantedSticks, static_cast<uint32>(Mod->LogsRemaining), static_cast<uint32>(Mod->LogsTotal));
	}
	return true;
}

// Stage 5.5 (Agent PICKUPS): one F press takes ALL remaining logs (+ sticks) from a felled trunk.
bool UExoTreeSubsystem::ServerHarvestLogsAll(AExoPlayerController* PC, uint64 TreeId)
{
	if (!bAuthoritative || !bWorldInitialized || !PC || TreeId == 0)
	{
		return false;
	}
	FLoadedTree* Tree = LoadedTrees.Find(TreeId);
	FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Tree || !Mod || Mod->State != EExoTreeState::Felled || Mod->LogsRemaining == 0)
	{
		return false;
	}
	// The trunk must have finished falling before it can be harvested.
	if (AExoAlderActor* A = Actors.FindRef(TreeId))
	{
		if (!A->IsFelledNow())
		{
			return false;
		}
	}
	const APawn* Pawn = PC->GetPawn();
	if (!Pawn)
	{
		return false;
	}
	FVector NearPoint;
	float DistCm = 0.0f;
	if (!ComputeTrunkNearPoint(TreeId, Pawn->GetActorLocation(), NearPoint, DistCm) || DistCm > TreeSubHarvestReachCm)
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	double& Last = LastHarvestRealTime.FindOrAdd(PC);
	if (Last > 0.0 && Now - Last < TreeSubHarvestRateLimitSeconds)
	{
		return false;
	}
	UExoInventoryComponent* Inv = PC->GetInventory();
	if (!Inv)
	{
		return false;
	}
	if (InventoryCapacityFor(*Inv, FName(TEXT("wood_log"))) < 1)
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Tree harvest rejected: inventory full for wood_log."));
		return false;
	}
	Last = Now;

	// Loop over every remaining log: 1 wood_log + the same deterministic 1..2 sticks per log as ServerHarvestLog.
	// Partial take: the loop stops at the first log that no longer fits (remaining logs stay on the trunk).
	int32 GrantedLogs = 0;
	int32 GrantedSticks = 0;
	while (Mod->LogsRemaining > 0)
	{
		if (InventoryCapacityFor(*Inv, FName(TEXT("wood_log"))) < 1)
		{
			break;
		}
		const int32 WoodOverflow = Inv->GrantItem(FName(TEXT("wood_log")), 1);
		if (WoodOverflow > 0)
		{
			break;
		}
		++GrantedLogs;
		const uint64 Hash = ExoTreeIds::Mix64(TreeId ^ (static_cast<uint64>(Mod->LogsRemaining) * 0x9E3779B97F4A7C15ULL));
		const int32 WantSticks = 1 + static_cast<int32>(Hash & 1ULL); // 1..2 sticks per log
		const int32 CanSticks = FMath::Min(WantSticks, InventoryCapacityFor(*Inv, FName(TEXT("stick"))));
		if (CanSticks > 0)
		{
			const int32 StickOverflow = Inv->GrantItem(FName(TEXT("stick")), CanSticks);
			GrantedSticks += CanSticks - FMath::Clamp(StickOverflow, 0, CanSticks);
		}
		++LogsHarvestedTotal;
		--Mod->LogsRemaining;
	}
	if (GrantedLogs <= 0)
	{
		return false;
	}
	MarkDirty();

	// Stage 5.5: pickup feed lines for everything taken in this single press.
	Inv->NotifyOwnerPickup(FName(TEXT("wood_log")), GrantedLogs);
	if (GrantedSticks > 0)
	{
		Inv->NotifyOwnerPickup(FName(TEXT("stick")), GrantedSticks);
	}

	const uint8 FxSeed = static_cast<uint8>(((TreeId >> 7) ^ static_cast<uint64>(Mod->LogsRemaining * 31)) & 0xFFu);
	const FVector FxPoint = NearPoint + FVector(0.0, 0.0, 12.0);
	AExoAlderActor* Actor = Actors.FindRef(TreeId);
	if (Mod->LogsRemaining == 0)
	{
		// Every log taken: the trunk disappears and a pile of sticks is left for [F] pickup.
		Mod->State = EExoTreeState::Harvested;
		RemoveActorForTree(TreeId);
		SpawnStickPileIfNeeded(TreeId);
		BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Harvested, /*bSilent*/ false));
		UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx take-all by %s: wood_log +%d, stick +%d (all remaining logs) -> trunk removed, stick pile left (%d sticks)."),
			static_cast<unsigned long long>(TreeId), *PC->GetName(), GrantedLogs, GrantedSticks, TreeSubStickPileCount);
	}
	else
	{
		if (Actor)
		{
			Actor->PlayHarvestFx(FxPoint, FxSeed);
		}
		BroadcastEvent(MakeEvent(*Mod, EExoTreeEventType::Harvest, /*bSilent*/ false));
		UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx take-all (partial) by %s: wood_log +%d, stick +%d, logs left %u/%u."),
			static_cast<unsigned long long>(TreeId), *PC->GetName(), GrantedLogs, GrantedSticks, static_cast<uint32>(Mod->LogsRemaining), static_cast<uint32>(Mod->LogsTotal));
	}
	return true;
}

void UExoTreeSubsystem::RequestPickupStickPile(AExoPlayerController* PC, uint64 TreeId, bool bAll)
{
	if (!PC || TreeId == 0)
	{
		return;
	}
	if (PC->HasAuthority())
	{
		ServerPickupStickPile(PC, TreeId, bAll);
		return;
	}
	PC->Server_RequestStickPilePickup(TreeId, bAll);
}

bool UExoTreeSubsystem::ServerPickupStickPile(AExoPlayerController* PC, uint64 TreeId, bool bAll)
{
	if (!bAuthoritative || !bWorldInitialized || !PC || TreeId == 0)
	{
		return false;
	}
	AExoStickPileActor* Pile = FindStickPile(TreeId);
	FExoTreeMod* Mod = Mods.Find(TreeId);
	if (!Pile || Pile->IsLooted() || !Mod || Mod->State != EExoTreeState::Harvested || Mod->bPileLooted)
	{
		return false;
	}
	const APawn* Pawn = PC->GetPawn();
	UExoInventoryComponent* Inv = PC->GetInventory();
	if (!Pawn || !Inv)
	{
		return false;
	}
	if (FVector::Dist(Pawn->GetActorLocation(), Pile->GetActorLocation()) > 360.0f)
	{
		return false;
	}
	// Stage 5.6: plain F (bAll = false) takes ONE stick and keeps the pile; Shift+F (bAll = true) takes the whole pile.
	const int32 PileSticks = FMath::Max(1, Pile->GetStickCount());
	const int32 Sticks = bAll ? PileSticks : 1;
	if (InventoryCapacityFor(*Inv, FName(TEXT("stick"))) < Sticks)
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Stick pile pickup rejected: inventory full for stick."));
		return false;
	}
	const int32 Overflow = Inv->GrantItem(FName(TEXT("stick")), Sticks);
	if (Overflow > 0)
	{
		return false;
	}
	const bool bEmptied = bAll || PileSticks <= 1;
	if (bEmptied)
	{
		Mod->bPileLooted = true;
		Pile->LootAndDestroy();
		StickPiles.Remove(TreeId);
		MarkDirty();
	}
	else
	{
		// Single-stick pickup: keep the pile (and its persistence flag) alive with one stick fewer.
		Pile->SetStickCountServer(PileSticks - 1);
	}
	UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx stick pile %s picked up by %s: stick +%d (pile %d -> %d, mode=%s)."),
		static_cast<unsigned long long>(TreeId), bEmptied ? TEXT("fully") : TEXT("partially"), *PC->GetName(), Sticks, PileSticks,
		bEmptied ? 0 : PileSticks - 1, bAll ? TEXT("all") : TEXT("single"));
	Inv->NotifyOwnerPickup(FName(TEXT("stick")), Sticks); // Stage 5.5: pickup feed line
	return true;
}
