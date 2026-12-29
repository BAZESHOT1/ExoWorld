#include "World/ExoWorldManager.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoChunkActor.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Character/ExoPlayerController.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Mining/ExoMiningTools.h"
#include "Networking/ExoDeltaBatcher.h"
#include "Networking/ExoVegBatcher.h"
#include "Networking/ExoWaterBatcher.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Voxel/ExoVoxelData.h"
#include "Water/ExoWaterSimulation.h"
#include "Vegetation/ExoVegetationSubsystem.h"
#include "Trees/ExoTreeSubsystem.h"
#include "Physics/ExoDebrisField.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Net/UnrealNetwork.h"

// ============================================================================
// STAGE 4 — resource yield from terrain digs and vegetation removal (Agent CORE)
// ============================================================================
namespace
{
	/** ~1 resource item per 7 removed solid samples, at least 1 when anything was removed. */
	constexpr int32 GDigRemovedSamplesPerItem = 7;
	/** Per-dig cap so one big blast can never flood the inventory / network. */
	constexpr int32 GDigMaxItemsPerOp = 40;
	constexpr int32 GTreeWoodLogMin = 4;
	constexpr int32 GTreeWoodLogMax = 6;
	constexpr int32 GShrubFiberMin = 1;
	constexpr int32 GShrubFiberMax = 2;

	/** Stage 4: the player who should receive a resource yield (requester, else the local host / first player). */
	AExoPlayerController* ResolveResourceRecipient(UWorld* World, AExoPlayerController* Requester)
	{
		if (Requester && Requester->GetInventory())
		{
			return Requester;
		}
		if (!World)
		{
			return nullptr;
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
			if (PC && PC->GetInventory() && PC->IsLocalController())
			{
				return PC;
			}
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
			if (PC && PC->GetInventory())
			{
				return PC;
			}
		}
		return nullptr;
	}

	FName ItemIdForRemovedMaterial(EExoMaterial Material)
	{
		switch (Material)
		{
		case EExoMaterial::Soil:      return FName(TEXT("soil"));
		case EExoMaterial::Sand:      return FName(TEXT("sand"));
		case EExoMaterial::Stone:     return FName(TEXT("stone"));
		case EExoMaterial::Iron:      return FName(TEXT("iron_ore"));
		case EExoMaterial::Copper:    return FName(TEXT("copper_ore"));
		case EExoMaterial::Gold:      return FName(TEXT("gold_ore"));
		case EExoMaterial::Silver:    return FName(TEXT("silver_ore"));
		case EExoMaterial::Uranium:   return FName(TEXT("uranium_ore"));
		case EExoMaterial::Cobalt:    return FName(TEXT("cobalt_ore"));
		case EExoMaterial::Philonite: return FName(TEXT("philonite_ore"));
		default:                      return NAME_None;
		}
	}

	/**
	 * Stage 5.5 (Agent PICKUPS): dig yields are no longer granted straight to the inventory. Every removed material
	 * (soil / sand / stone / ores, same amounts formula + per-op budget) is spilled as ONE real pickup chunk actor
	 * (AExoItemPickupActor with the SM_Chunk_<id> mesh) scattered 20..70 cm around the excavation point on the
	 * terrain surface. The chunks fall, bounce, rest on the ground and are then taken with [F] or by the 1 s
	 * walk-over auto-pickup, which is what fills the inventory and the pickup feed.
	 */
	void GrantDigResources(AExoWorldManager* Manager, AExoPlayerController* Requester, const int32 RemovedByMaterial[16], const FVector& DigCenterCm)
	{
		UWorld* World = Manager ? Manager->GetWorld() : nullptr;
		if (!World)
		{
			return;
		}
		UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
		const bool bTerrainReady = Chunks && Chunks->IsWorldInitialized();

		// 1) One pickup per removed material: merge the samples into a single stack (budget shared across materials).
		TArray<FName> YieldIds;
		TArray<int32> YieldAmounts;
		int32 Budget = GDigMaxItemsPerOp;
		for (int32 MatIndex = 1; MatIndex < static_cast<int32>(EExoMaterial::Count) && Budget > 0; ++MatIndex)
		{
			const int32 Removed = RemovedByMaterial[MatIndex];
			if (Removed <= 0)
			{
				continue;
			}
			const FName ItemId = ItemIdForRemovedMaterial(static_cast<EExoMaterial>(MatIndex));
			if (ItemId.IsNone())
			{
				continue;
			}
			const int32 Amount = FMath::Clamp(Removed / GDigRemovedSamplesPerItem, 1, Budget);
			if (Amount > 0)
			{
				YieldIds.Add(ItemId);
				YieldAmounts.Add(Amount);
				Budget -= Amount;
			}
		}
		const int32 NumYields = YieldIds.Num();
		if (NumYields == 0)
		{
			return;
		}

		// 2) Spill the chunks around the excavation point.
		const float BaseAngle = FMath::FRandRange(0.0f, 2.0f * PI);
		for (int32 Yi = 0; Yi < NumYields; ++Yi)
		{
			const FName ItemId = YieldIds[Yi];
			const int32 Amount = YieldAmounts[Yi];
			const float Angle = BaseAngle + (static_cast<float>(Yi) / static_cast<float>(NumYields)) * 2.0f * PI + FMath::FRandRange(-0.40f, 0.40f);
			const float Radius = FMath::FRandRange(24.0f, 58.0f) + 12.0f * Yi;
			const FVector Offset(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, 0.0);
			FVector SpawnLoc = DigCenterCm + Offset;
			if (bTerrainReady)
			{
				// Rest height is resolved by the pickup actor itself (terrain + mesh bottom offset); spawn slightly above it.
				const float GroundZ = Chunks->GetTerrainHeightCm(static_cast<float>(SpawnLoc.X), static_cast<float>(SpawnLoc.Y));
				SpawnLoc.Z = FMath::Max(static_cast<double>(GroundZ) + 6.0, DigCenterCm.Z - 10.0);
				if (SpawnLoc.Z > static_cast<double>(GroundZ) + 70.0)
				{
					SpawnLoc.Z = static_cast<double>(GroundZ) + 18.0;
				}
			}
			else
			{
				SpawnLoc.Z = DigCenterCm.Z - 6.0;
			}
			const FVector OutDir = Offset.GetSafeNormal2D();
			const FVector Velocity = OutDir * FMath::FRandRange(40.0f, 90.0f) + FVector(0.0, 0.0, FMath::FRandRange(70.0f, 140.0f));
			if (AExoItemPickupActor* Pickup = World->SpawnActor<AExoItemPickupActor>(AExoItemPickupActor::StaticClass(), FTransform(FRotator::ZeroRotator, SpawnLoc)))
			{
				Pickup->InitPickupServer(ItemId, Amount, Velocity);
			}
			UE_LOG(LogExoMining, Log, TEXT("Dig drop: %s x%d spawned at (%.0f, %.0f, %.0f) around dig centre (%.0f, %.0f, %.0f)."),
				*ItemId.ToString(), Amount, SpawnLoc.X, SpawnLoc.Y, SpawnLoc.Z, DigCenterCm.X, DigCenterCm.Y, DigCenterCm.Z);
		}
	}

	/** Vegetation events only carry the owning chunk coordinate: its centre is accurate enough to pick the nearest player. */
	FVector ApproxVegEventLocation(const FExoVegEvent& Ev)
	{
		const UExoWorldSettings* Settings = UExoWorldSettings::Get();
		const int32 Cells = FMath::Clamp(Settings ? Settings->ChunkCells : ExoWorldConst::DefaultChunkCells, 1, 4096);
		const float VoxelSize = (Settings && Settings->VoxelSizeCm > 0.0f) ? Settings->VoxelSizeCm : ExoWorldConst::DefaultVoxelSizeCm;
		const double Extent = static_cast<double>(Cells) * static_cast<double>(VoxelSize);
		return FVector((Ev.ChunkCoord.X + 0.5) * Extent, (Ev.ChunkCoord.Y + 0.5) * Extent, (Ev.ChunkCoord.Z + 0.5) * Extent);
	}

	/** Nearest player (with a pawn + inventory) to the batch's vegetation events; falls back to the local host. */
	AExoPlayerController* ResolveVegEventRecipient(UWorld* World, const TArray<FExoVegEvent>& Events)
	{
		if (!World)
		{
			return nullptr;
		}
		FVector Sum = FVector::ZeroVector;
		int32 Count = 0;
		for (const FExoVegEvent& Ev : Events)
		{
			const EVegEventType Type = static_cast<EVegEventType>(Ev.Type);
			if (Type == EVegEventType::Fell || Type == EVegEventType::TreeDestroyed
				|| Type == EVegEventType::ShrubRemoved || Type == EVegEventType::LogCreated)
			{
				Sum += ApproxVegEventLocation(Ev);
				++Count;
			}
		}
		if (Count == 0)
		{
			return ResolveResourceRecipient(World, nullptr);
		}
		const FVector Center = Sum / static_cast<double>(Count);
		AExoPlayerController* Best = nullptr;
		double BestDistSq = TNumericLimits<double>::Max();
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
			if (!PC || !PC->GetInventory() || !PC->GetPawn())
			{
				continue;
			}
			const double DistSq = FVector::DistSquared(PC->GetPawn()->GetActorLocation(), Center);
			if (DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				Best = PC;
			}
		}
		return Best ? Best : ResolveResourceRecipient(World, nullptr);
	}

	void GrantVegetationResources(AExoWorldManager* Manager, const TArray<FExoVegEvent>& Events)
	{
		if (!Manager)
		{
			return;
		}
		AExoPlayerController* Recipient = ResolveVegEventRecipient(Manager->GetWorld(), Events);
		UExoInventoryComponent* Inventory = Recipient ? Recipient->GetInventory() : nullptr;
		if (!Inventory)
		{
			return;
		}
		TSet<uint64> GrantedTrees;
		for (const FExoVegEvent& Ev : Events)
		{
			const EVegEventType Type = static_cast<EVegEventType>(Ev.Type);
			if (Type == EVegEventType::Fell || Type == EVegEventType::TreeDestroyed)
			{
				if (GrantedTrees.Contains(Ev.Id))
				{
					continue; // one wood yield per tree even if Fell + TreeDestroyed arrive in the same batch
				}
				GrantedTrees.Add(Ev.Id);
				const uint64 Span = static_cast<uint64>(GTreeWoodLogMax - GTreeWoodLogMin + 1);
				const int32 Logs = GTreeWoodLogMin + static_cast<int32>((Ev.Id ^ (Ev.Id >> 17)) % Span);
				Inventory->GrantItem(FName(TEXT("wood_log")), Logs);
			}
			else if (Type == EVegEventType::ShrubRemoved)
			{
				const uint64 Span = static_cast<uint64>(GShrubFiberMax - GShrubFiberMin + 1);
				const int32 Fibers = GShrubFiberMin + static_cast<int32>((Ev.Id ^ (Ev.Id >> 13)) % Span);
				Inventory->GrantItem(FName(TEXT("plant_fiber")), Fibers);
			}
		}
	}
}

AExoWorldManager::AExoWorldManager()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	bReplicates = true;
	bAlwaysRelevant = true;
	bNetUseOwnerRelevancy = false;
	bOnlyRelevantToOwner = false;
	SetCanBeDamaged(false);
	SetReplicateMovement(false);
	NetPriority = 10.0f;
}

void AExoWorldManager::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoWorldManager, ReplicatedSeed);
	DOREPLIFETIME(AExoWorldManager, ReplicatedSlot);
}

AExoWorldManager* AExoWorldManager::Find(const UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	for (TActorIterator<AExoWorldManager> It(const_cast<UWorld*>(World)); It; ++It)
	{
		return *It;
	}
	return nullptr;
}

UExoChunkSubsystem* AExoWorldManager::GetSubsystem() const
{
	UWorld* World = GetWorld();
	return World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
}

UVegetationSubsystem* AExoWorldManager::GetVeg() const
{
	UWorld* World = GetWorld();
	return World ? World->GetSubsystem<UVegetationSubsystem>() : nullptr;
}

UExoWaterSubsystem* AExoWorldManager::GetWater() const
{
	UWorld* World = GetWorld();
	return World ? World->GetSubsystem<UExoWaterSubsystem>() : nullptr;
}

void AExoWorldManager::BeginPlay()
{
	Super::BeginPlay();

	if (!HasAuthority() && ReplicatedSeed != 0 && !bClientWorldInitialized)
	{
		// Initial replication normally calls OnRep before BeginPlay, but be defensive.
		OnRep_ReplicatedWorld();
	}
}

void AExoWorldManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (HasAuthority())
	{
		if (UExoChunkSubsystem* Subsystem = GetSubsystem())
		{
			if (Subsystem->IsWorldInitialized())
			{
				Subsystem->FlushDirtyChunks();
			}
		}
		SaveVegDirty_Internal();
		SaveWaterDirty_Internal();
	}
	Super::EndPlay(EndPlayReason);
}

void AExoWorldManager::InitializeWorld(uint32 InSeed, const FString& InSaveSlot, bool bResetSave)
{
	if (!HasAuthority())
	{
		return;
	}
	InitializeAuthoritative(InSeed, InSaveSlot, bResetSave);
}

void AExoWorldManager::InitializeAuthoritative(uint32 InSeed, const FString& InSaveSlot, bool bResetSave)
{
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem)
	{
		UE_LOG(LogExoWorld, Error, TEXT("AExoWorldManager: UExoChunkSubsystem unavailable."));
		return;
	}

	if (DebrisField)
	{
		DebrisField->RecycleAll();
	}

	OpLog.Reset();
	ServerSequence = 0;
	VegEventLog.Reset();
	VegSequence = 0;
	VegOverlayByChunk.Reset();
	DirtyVegKeys.Reset();
	LastAxeRequestTime.Reset();
	WaterEventLog.Reset();
	WaterSequence = 0;
	WaterOverlayByChunk.Reset();
	DirtyWaterKeys.Reset();
	bWaterLoggedTruncated = false;
	PlayerNetStates.Reset();
	LastDigRequestTime.Reset();
	bLoggedTruncated = false;
	bVegLoggedTruncated = false;
	bClientWorldInitialized = false;

	UVegetationSubsystem* Veg = GetVeg();
	if (Veg)
	{
		Veg->ShutdownWorld();
	}
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		Trees->ShutdownWorld();
	}
	UExoWaterSubsystem* Water = GetWater();
	if (Water)
	{
		Water->ShutdownWorld();
	}

	Subsystem->InitializeWorld(InSeed, InSaveSlot, bResetSave, true);
	// Water is initialized right after the chunk subsystem (before PrimeArea) so active regions can
	// materialize as soon as the first chunks stream in; vegetation and trees stay after it.
	if (Water)
	{
		Water->InitializeWorld(InSeed, true);
	}
	if (Veg)
	{
		Veg->InitializeWorld(InSeed, true);
	}
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		Trees->InitializeWorld(InSeed, true);
	}
	WorldSeed = InSeed;
	ServerSequence = 0;
	bServerInitialized = Subsystem->IsWorldInitialized();
	ReplicatedSeed = InSeed;
	ReplicatedSlot = Subsystem->GetEffectiveSaveSlot();

	RebuildServerOpLogFromSave();
	RebuildVegLogFromSave();
	RebuildWaterLogFromSave();
	if (Water && bServerInitialized)
	{
		// Restore saved water deltas into the subsystem before chunks stream in. The journal above is
		// synthesized from the same files, so clients replay deterministic state from sequence 1.
		Water->RebuildDeltasFromPersistence();
	}
	EnsureDebrisField();

	// Build the spawn neighbourhood before any pawn exists so it never falls through unloaded terrain.
	const FVector SpawnCm = Subsystem->FindSpawnPointCm();
	Subsystem->PrimeArea(SpawnCm, 1);
	Subsystem->SetStreamFocus(SpawnCm);
	bCollisionRefreshed = false;

	UE_LOG(LogExoNet, Log, TEXT("Authoritative world ready: seed=%u slot=%s opLog=%d seq=%u"), WorldSeed, *ReplicatedSlot, OpLog.Num(), ServerSequence);
	if (HasAuthority())
	{
		ForceNetUpdate();
	}
}

void AExoWorldManager::InitializeAsClient(uint32 InSeed, const FString& InSlot)
{
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem)
	{
		return;
	}
	if (bClientWorldInitialized && WorldSeed == InSeed)
	{
		return;
	}

	WorldSeed = InSeed;
	ServerSequence = 0;
	OpLog.Reset();
	VegEventLog.Reset();
	VegSequence = 0;
	VegOverlayByChunk.Reset();
	DirtyVegKeys.Reset();
	WaterEventLog.Reset();
	WaterSequence = 0;
	WaterOverlayByChunk.Reset();
	DirtyWaterKeys.Reset();
	bWaterLoggedTruncated = false;
	PlayerNetStates.Reset();
	LastAxeRequestTime.Reset();
	UVegetationSubsystem* Veg = GetVeg();
	if (Veg)
	{
		Veg->ShutdownWorld();
	}
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		Trees->ShutdownWorld();
	}
	UExoWaterSubsystem* Water = GetWater();
	if (Water)
	{
		Water->ShutdownWorld();
	}
	Subsystem->InitializeWorld(InSeed, InSlot, false, false);
	if (Water)
	{
		Water->InitializeWorld(InSeed, false);
	}
	if (Veg)
	{
		Veg->InitializeWorld(InSeed, false);
	}
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		Trees->InitializeWorld(InSeed, false);
	}
	Subsystem->SetStreamFocus(Subsystem->FindSpawnPointCm());
	EnsureDebrisField();
	bClientWorldInitialized = true;
	bCollisionRefreshed = false;

	UE_LOG(LogExoNet, Log, TEXT("Client world initialised locally: seed=%u slot=%s"), WorldSeed, *InSlot);
}

void AExoWorldManager::EnsureDebrisField()
{
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem)
	{
		return;
	}
	if (!DebrisField)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		DebrisField = GetWorld()->SpawnActor<AExoDebrisField>(AExoDebrisField::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	}
	if (!DebrisField)
	{
		return;
	}
	if (DebrisField->GetPoolCapacity() == 0)
	{
		TArray<UMaterialInterface*> Mats;
		const TArray<TObjectPtr<UMaterialInterface>>& RenderMats = Subsystem->GetMaterialInterfaces();
		Mats.SetNum(static_cast<int32>(EExoMaterial::Count));
		for (int32 i = 0; i < Mats.Num(); ++i)
		{
			Mats[i] = RenderMats.IsValidIndex(i) ? RenderMats[i].Get() : nullptr;
		}
		const UExoWorldSettings* Settings = UExoWorldSettings::Get();
		DebrisField->Initialize(Settings ? Settings->MaxActiveFragments : 80, Mats);
	}
}

void AExoWorldManager::OnRep_ReplicatedWorld()
{
	if (HasAuthority() || ReplicatedSeed == 0)
	{
		return;
	}
	if (bClientWorldInitialized && WorldSeed == ReplicatedSeed)
	{
		return;
	}
	InitializeAsClient(ReplicatedSeed, ReplicatedSlot);
}

void AExoWorldManager::RebuildServerOpLogFromSave()
{
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	FExoWorldPersistence* Persistence = Subsystem ? Subsystem->GetPersistence() : nullptr;
	if (!Persistence || !Persistence->IsOpen())
	{
		return;
	}

	TArray<FIntVector> SavedChunks;
	Persistence->ListSavedChunks(SavedChunks);
	TMap<uint32, FExoDigOp> Unique;
	uint32 MaxSeq = 0;
	for (const FIntVector& Coord : SavedChunks)
	{
		TArray<FExoDigOp> Ops;
		if (Persistence->LoadChunkOps(Coord, Ops))
		{
			for (const FExoDigOp& Op : Ops)
			{
				if (Op.Sequence > 0)
				{
					Unique.Add(Op.Sequence, Op);
					MaxSeq = FMath::Max(MaxSeq, Op.Sequence);
				}
			}
		}
	}

	TArray<uint32> Keys;
	Unique.GetKeys(Keys);
	Keys.Sort();
	OpLog.Reserve(Keys.Num());
	for (uint32 Key : Keys)
	{
		OpLog.Add(Unique[Key]);
	}
	ServerSequence = MaxSeq;
	bLoggedTruncated = false;
	if (OpLog.Num() > 0)
	{
		UE_LOG(LogExoNet, Log, TEXT("Restored op log from disk: %d ops, latest sequence %u."), OpLog.Num(), ServerSequence);
	}
}

int32 AExoWorldManager::FindFirstOpIndexAfter(const TArray<FExoDigOp>& Log, uint32 Sequence)
{
	int32 Lo = 0;
	int32 Hi = Log.Num();
	while (Lo < Hi)
	{
		const int32 Mid = Lo + (Hi - Lo) / 2;
		if (Log[Mid].Sequence <= Sequence)
		{
			Lo = Mid + 1;
		}
		else
		{
			Hi = Mid;
		}
	}
	return Lo;
}

bool AExoWorldManager::IsWorldReady() const
{
	const UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem || !Subsystem->IsWorldInitialized())
	{
		return false;
	}
	return HasAuthority() ? bServerInitialized : bClientWorldInitialized;
}

bool AExoWorldManager::IsAuthoritative() const
{
	return HasAuthority();
}

FString AExoWorldManager::GetSaveSlot() const
{
	if (const UExoChunkSubsystem* Subsystem = GetSubsystem())
	{
		if (Subsystem->IsWorldInitialized())
		{
			return Subsystem->GetEffectiveSaveSlot();
		}
	}
	return ReplicatedSlot;
}

FVector AExoWorldManager::GetSpawnPointCm() const
{
	const UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (Subsystem && Subsystem->IsWorldInitialized())
	{
		return Subsystem->FindSpawnPointCm();
	}
	return FVector(0.0, 0.0, 300.0);
}

FVector AExoWorldManager::ComputeStreamFocus() const
{
	if (const UExoChunkSubsystem* Subsystem = GetSubsystem())
	{
		if (APlayerController* PC = GetWorld()->GetFirstPlayerController())
		{
			if (const APawn* Pawn = PC->GetPawn())
			{
				return Pawn->GetActorLocation();
			}
		}
		return Subsystem->GetStreamFocusCm();
	}
	return FVector::ZeroVector;
}

void AExoWorldManager::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem || !IsWorldReady())
	{
		return;
	}

	// Chunks primed during InitGame were cooked before the physics scene existed. Recreate their
	// collision on the first tick after play has begun; characters stay frozen until this is done.
	if (!bCollisionRefreshed && GetWorld()->HasBegunPlay())
	{
		Subsystem->RefreshAllChunkCollision();
		bCollisionRefreshed = true;
	}

	const FVector Focus = ComputeStreamFocus();
	Subsystem->SetStreamFocus(Focus);

	// Stage 3: the simulation runs on the authority and on clients (visual prediction); only the
	// authority submits the drained events to the journal/replication. Clients apply confirmed events.
	if (UExoWaterSubsystem* Water = GetWater())
	{
		if (Water->IsWorldInitialized())
		{
			Water->SetFocus(Focus);
			TArray<FExoWaterEvent> DrainedWaterEvents;
			Water->DrainPendingEvents(DrainedWaterEvents);
			if (HasAuthority() && DrainedWaterEvents.Num() > 0)
			{
				SubmitWaterEvents(DrainedWaterEvents);
			}
		}
	}

	if (DebrisField)
	{
		DebrisField->CullDistant(Focus, 7500.0f);
		Subsystem->SetActiveFragmentCountDebug(DebrisField->GetActiveCount(), DebrisField->GetPoolCapacity());
	}

	if (!HasAuthority())
	{
		return;
	}

	// Keep the local authoritative replica's streaming focus tight around the host pawn (handled above).
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	if (Settings && Settings->bAutoSave)
	{
		AutoSaveAccumulator += DeltaSeconds;
		if (AutoSaveAccumulator >= FMath::Max(2.0f, Settings->AutoSaveIntervalSeconds))
		{
			AutoSaveAccumulator = 0.0;
			if (Subsystem->GetDirtyOpKeyCount() > 0)
			{
				Subsystem->FlushDirtyChunks();
			}
			if (DirtyVegKeys.Num() > 0)
			{
				SaveVegDirty_Internal();
			}
			SaveWaterDirty_Internal(); // early-outs when no water chunk is dirty
		}
	}

	if (GetWorld()->GetNetMode() != NM_Standalone)
	{
		NetFlushAccumulator += DeltaSeconds;
		if (NetFlushAccumulator >= NetFlushInterval)
		{
			NetFlushAccumulator = 0.0;
			FlushNetQueues();
		}
	}
}

void AExoWorldManager::AuthoritativeApplyDig(const FExoDigOp& ClientOp, AExoPlayerController* Requester)
{
	if (!HasAuthority())
	{
		return;
	}
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem || !IsWorldReady())
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();
	if (Requester)
	{
		double& Last = LastDigRequestTime.FindOrAdd(Requester);
		if (Last > 0.0 && Now - Last < 0.075)
		{
			return; // rate limit
		}
		Last = Now;
	}

	FExoDigOp Op = ClientOp;
	if (Op.Center.ContainsNaN() || Op.Axis.ContainsNaN() || !FMath::IsFinite(Op.RadiusCm) || !FMath::IsFinite(Op.LengthCm))
	{
		return;
	}
	if (Op.Profile > 2)
	{
		Op.Profile = 0;
	}
	// Player tool requests (Requester != nullptr) stay inside the largest tool envelope; explicit
	// host/debug digs (Requester == nullptr, e.g. ExoDig / ExoWaterUndam) may use larger radii.
	const float MaxRadiusCm = Requester ? 160.0f : 400.0f;
	Op.RadiusCm = FMath::Clamp(Op.RadiusCm, 20.0f, MaxRadiusCm);
	Op.LengthCm = FMath::Clamp(Op.LengthCm, 0.0f, 320.0f);
	FVector Axis = Op.Axis;
	if (!Axis.Normalize())
	{
		Axis = FVector(0.0, 0.0, -1.0);
	}
	Op.Axis = Axis;
	if (Op.Profile == static_cast<uint8>(EExoDigProfile::Sphere))
	{
		Op.LengthCm = 0.0f;
	}
	Op.bCollapse = false;

	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	if (Requester)
	{
		const APawn* Pawn = Requester->GetPawn();
		const FVector Origin = Pawn ? Pawn->GetActorLocation() + FVector(0, 0, 60) : FVector::ZeroVector;
		const float MaxDist = (Settings ? Settings->InteractRangeCm : 520.0f) + Op.RadiusCm + 180.0f;
		if (Pawn && FVector::Dist(Origin, Op.Center) > MaxDist)
		{
			UE_LOG(LogExoNet, Verbose, TEXT("Rejected out-of-range dig request (%.0f cm)."), FVector::Dist(Origin, Op.Center));
			return;
		}
	}

	// Query materials before carving so debris and collapse hints match what was removed.
	auto SampleMaterial = [Subsystem](const FVector& P) -> EExoMaterial
	{
		EExoMaterial M = Subsystem->GetMaterialAtWorldCm(P);
		return M == EExoMaterial::Air ? EExoMaterial::Stone : M;
	};
	const EExoMaterial Dominant = SampleMaterial(Op.Center + Axis * 30.0f);
	TArray<EExoMaterial> Extras;
	Extras.AddUnique(SampleMaterial(Op.Center - FVector(0, 0, 40.0f)));
	Extras.AddUnique(SampleMaterial(Op.Center + FVector(0, 0, 40.0f)));
	Extras.Remove(Dominant);

	Op.Sequence = ++ServerSequence;
	Op.bCollapse = false;
	// Stage 4: capture how many solid samples of each material this dig opens to air (thread-local accumulator
	// inside FExoVoxelOps::ApplyDigOp, collected across every loaded chunk the op touches).
	FExoVoxelOps::BeginRemovedCountCapture();
	const bool bChanged = Subsystem->ApplyDigOp(Op);
	int32 RemovedByMaterial[16] = {};
	FExoVoxelOps::EndRemovedCountCapture(RemovedByMaterial);

	if (!bChanged)
	{
		return;
	}

	OpLog.Add(Op);
	if (Requester)
	{
		LastDigRequestTime[Requester] = Now;
	}
	GrantDigResources(this, Requester, RemovedByMaterial, Op.Center);

	int32 CollapseCount = 0;
	FString CollapseReason;
	if (Settings ? Settings->bEnableCollapses : true)
	{
		const FExoStabilityResult Stability = Subsystem->EvaluateStability(Op);
		if (Stability.bCollapseTriggered)
		{
			CollapseReason = Stability.Reason;
			for (FExoDigOp CollapseOp : Stability.CollapseOps)
			{
				CollapseOp.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
				CollapseOp.bCollapse = true;
				CollapseOp.Sequence = ++ServerSequence;
				if (Subsystem->ApplyDigOp(CollapseOp))
				{
					OpLog.Add(CollapseOp);
					++CollapseCount;
				}
			}
			if (DebrisField && Stability.Fragments.Num() > 0)
			{
				DebrisField->SpawnCollapse(Stability.Fragments, Dominant);
			}
			UE_LOG(LogExoMining, Log, TEXT("Stability collapse at (%.0f, %.0f, %.0f): %s, ops=%d, fragmentsHint=%d"),
				Op.Center.X, Op.Center.Y, Op.Center.Z, *CollapseReason, CollapseCount, Stability.Fragments.Num());
		}
		Subsystem->SetLastCollapseDebug(CollapseReason, CollapseCount);
	}

	if (DebrisField)
	{
		DebrisField->SpawnForDig(Op, Dominant, Extras);
	}

	UE_LOG(LogExoMining, Verbose, TEXT("Dig seq=%u center=(%.0f,%.0f,%.0f) r=%.0f mat=%s collapse=%d"),
		Op.Sequence, Op.Center.X, Op.Center.Y, Op.Center.Z, Op.RadiusCm, *FExoMaterialRegistry::GetKey(Dominant), CollapseCount);
}

void AExoWorldManager::AuthoritativeApplyFill(const FExoDigOp& FillOp)
{
	if (!HasAuthority())
	{
		return;
	}
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem || !IsWorldReady())
	{
		return;
	}

	FExoDigOp Op = FillOp;
	if (Op.Center.ContainsNaN() || Op.Axis.ContainsNaN() || !FMath::IsFinite(Op.RadiusCm) || !FMath::IsFinite(Op.LengthCm))
	{
		return;
	}
	if (!Op.IsFillProfile())
	{
		return; // additive fills only; subtractive mining goes through AuthoritativeApplyDig
	}
	Op.RadiusCm = FMath::Clamp(Op.RadiusCm, 20.0f, 800.0f);
	Op.LengthCm = FMath::Clamp(Op.LengthCm, 0.0f, 800.0f);
	FVector Axis = Op.Axis;
	if (!Axis.Normalize())
	{
		Axis = FVector(0.0, 0.0, 1.0);
	}
	Op.Axis = Axis;
	if (Op.GetProfile() == EExoDigProfile::FillSphere)
	{
		Op.LengthCm = 0.0f;
	}
	Op.bCollapse = false;

	// Same op pipeline as digs: server sequence, chunk overlay/persistence dirty keys, synchronous
	// remesh, vegetation support re-check and water terrain hook happen inside ApplyDigOp.
	Op.Sequence = ++ServerSequence;
	const bool bChanged = Subsystem->ApplyDigOp(Op);
	if (!bChanged)
	{
		return;
	}

	OpLog.Add(Op);

	// Adding soil never opens cavities: no stability evaluation and no collapse/debris fragments.
	UE_LOG(LogExoMining, Verbose, TEXT("Fill seq=%u profile=%u center=(%.0f,%.0f,%.0f) r=%.0f len=%.0f"),
		Op.Sequence, static_cast<uint32>(Op.Profile), Op.Center.X, Op.Center.Y, Op.Center.Z, Op.RadiusCm, Op.LengthCm);
}

void AExoWorldManager::HandleSyncRequest(AExoPlayerController* Requester, uint32 ClientLastSequence)
{
	if (!HasAuthority() || !Requester)
	{
		return;
	}

	FExoPlayerNetState& State = PlayerNetStates.FindOrAdd(Requester);
	State.Controller = Requester;
	State.NextOpIndexToSend = FindFirstOpIndexAfter(OpLog, ClientLastSequence);
	State.bSyncRequested = true;
	State.bSyncInfoSent = false;

	UE_LOG(LogExoNet, Log, TEXT("Sync request from %s (client has seq %u): server log=%d, starting at index %d."),
		*Requester->GetName(), ClientLastSequence, OpLog.Num(), State.NextOpIndexToSend);

	if (State.NextOpIndexToSend >= OpLog.Num())
	{
		FExoWorldSyncInfo Info;
		Info.WorldSeed = WorldSeed;
		Info.LatestSequence = ServerSequence;
		Info.TotalOps = OpLog.Num();
		Info.bDeltaLogTruncated = bLoggedTruncated;
		Requester->Client_ReceiveSyncInfo(Info);
		State.bSyncInfoSent = true;
		State.LastSendTime = FPlatformTime::Seconds();
	}
}

void AExoWorldManager::FlushNetQueues()
{
	if (!HasAuthority())
	{
		return;
	}
	if (OpLog.Num() == 0 && VegEventLog.Num() == 0 && WaterEventLog.Num() == 0 && PlayerNetStates.Num() == 0)
	{
		return;
	}

	TArray<TWeakObjectPtr<AExoPlayerController>> Stale;
	for (auto& Pair : PlayerNetStates)
	{
		AExoPlayerController* PC = Pair.Key.Get();
		FExoPlayerNetState& State = Pair.Value;
		if (!PC)
		{
			Stale.Add(Pair.Key);
			continue;
		}
		if (!State.bSyncRequested && !State.bWaterSyncRequested)
		{
			continue;
		}
		if (PC->IsLocalController())
		{
			continue; // host already applied ops/events locally
		}

		// ---- Stage 1: terrain op stream ----
		if (State.bSyncRequested)
		{
			State.NextOpIndexToSend = FMath::Clamp(State.NextOpIndexToSend, 0, OpLog.Num());
			int32 BatchesThisFlush = 0;
			while (State.NextOpIndexToSend < OpLog.Num() && BatchesThisFlush < MaxBatchesPerFlushPerPlayer)
			{
				const int32 Count = FMath::Min(MaxOpsPerNetBatch, OpLog.Num() - State.NextOpIndexToSend);
				TArray<FExoDigOp> Subset;
				Subset.Reserve(Count);
				for (int32 i = 0; i < Count; ++i)
				{
					Subset.Add(OpLog[State.NextOpIndexToSend + i]);
				}

				TArray<FExoDeltaBatch> Built;
				const bool bSync = !State.bSyncInfoSent;
				FExoDeltaBatcher::BuildBatches(Subset, WorldSeed, bSync, MaxOpsPerNetBatch, Built);
				for (FExoDeltaBatch& Batch : Built)
				{
					PC->Client_ReceiveDeltaBatch(Batch);
					++BatchesThisFlush;
				}
				State.NextOpIndexToSend += Subset.Num();
				State.LastSendTime = FPlatformTime::Seconds();
			}

			if (State.NextOpIndexToSend >= OpLog.Num() && !State.bSyncInfoSent)
			{
				FExoWorldSyncInfo Info;
				Info.WorldSeed = WorldSeed;
				Info.LatestSequence = ServerSequence;
				Info.TotalOps = OpLog.Num();
				Info.bDeltaLogTruncated = bLoggedTruncated;
				PC->Client_ReceiveSyncInfo(Info);
				State.bSyncInfoSent = true;
			}

			// ---- Stage 2: vegetation event stream (independent sequence and backlog) ----
			if (State.bVegSyncRequested)
			{
				State.NextVegEventIndex = FMath::Clamp(State.NextVegEventIndex, 0, VegEventLog.Num());
				int32 VegBatchesThisFlush = 0;
				while (State.NextVegEventIndex < VegEventLog.Num() && VegBatchesThisFlush < MaxBatchesPerFlushPerPlayer)
				{
					const int32 Count = FMath::Min(24, VegEventLog.Num() - State.NextVegEventIndex);
					TArray<FExoVegEvent> Subset;
					Subset.Reserve(Count);
					for (int32 i = 0; i < Count; ++i)
					{
						Subset.Add(VegEventLog[State.NextVegEventIndex + i]);
					}
					TArray<FExoVegEventBatch> Built;
					FExoVegBatcher::BuildBatches(Subset, WorldSeed, !State.bVegSyncInfoSent, 32, Built);
					for (FExoVegEventBatch& Batch : Built)
					{
						PC->Client_ReceiveVegEventBatch(Batch);
						++VegBatchesThisFlush;
					}
					State.NextVegEventIndex += Subset.Num();
					State.LastSendTime = FPlatformTime::Seconds();
				}
				if (State.NextVegEventIndex >= VegEventLog.Num() && !State.bVegSyncInfoSent)
				{
					FExoVegSyncInfo Info;
					Info.WorldSeed = WorldSeed;
					Info.LatestSequence = VegSequence;
					Info.TotalEvents = VegEventLog.Num();
					Info.bTruncated = bVegLoggedTruncated;
					PC->Client_ReceiveVegSyncInfo(Info);
					State.bVegSyncInfoSent = true;
				}
			}
		}

		// ---- Stage 3: water event stream (independent sequence and backlog) ----
		// A player that has requested the water sync streams the backlog from its cursor; a player
		// that has only requested the terrain sync (already connected & ready) also receives live
		// water events from its cursor so the water state keeps flowing between syncs. The cursor
		// is clamped every flush: if the journal was trimmed the server rebases the cursor at 0 and
		// the client's sequence dedupe drops anything it has already applied.
		if (State.bWaterSyncRequested || State.bSyncRequested)
		{
			State.NextWaterEventIndex = FMath::Clamp(State.NextWaterEventIndex, 0, WaterEventLog.Num());
			int32 WaterBatchesThisFlush = 0;
			const int32 SliceLimit = FMath::Max(1, MaxWaterBatchesPerFlushPerPlayer) * FExoWaterBatcher::BudgetedEventsPerBatch;
			while (State.NextWaterEventIndex < WaterEventLog.Num() && WaterBatchesThisFlush < MaxWaterBatchesPerFlushPerPlayer)
			{
				const int32 Remaining = WaterEventLog.Num() - State.NextWaterEventIndex;
				const int32 SliceCount = FMath::Min(SliceLimit, Remaining);
				TArray<FExoWaterEvent> Subset;
				Subset.Reserve(SliceCount);
				for (int32 i = 0; i < SliceCount; ++i)
				{
					Subset.Add(WaterEventLog[State.NextWaterEventIndex + i]);
				}
				TArray<FExoWaterEventBatch> Built;
				const bool bWaterSync = !State.bWaterSyncInfoSent;
				FExoWaterBatcher::BuildBatches(Subset, WorldSeed, bWaterSync, FExoWaterBatcher::MaxEventsPerBatchCap, Built);
				int32 EventsSent = 0;
				for (FExoWaterEventBatch& Batch : Built)
				{
					if (WaterBatchesThisFlush >= MaxWaterBatchesPerFlushPerPlayer)
					{
						break;
					}
					PC->Client_ReceiveWaterEventBatch(Batch);
					++WaterBatchesThisFlush;
					EventsSent += Batch.Events.Num();
				}
				if (EventsSent <= 0)
				{
					break;
				}
				State.NextWaterEventIndex += EventsSent;
				State.LastSendTime = FPlatformTime::Seconds();
			}
			if (State.bWaterSyncRequested && State.NextWaterEventIndex >= WaterEventLog.Num() && !State.bWaterSyncInfoSent)
			{
				FExoWaterSyncInfo Info;
				Info.WorldSeed = WorldSeed;
				Info.LatestSequence = WaterSequence;
				Info.TotalEvents = WaterEventLog.Num();
				Info.bTruncated = bWaterLoggedTruncated;
				PC->Client_ReceiveWaterSyncInfo(Info);
				State.bWaterSyncInfoSent = true;
			}
		}
	}

	for (const TWeakObjectPtr<AExoPlayerController>& Key : Stale)
	{
		PlayerNetStates.Remove(Key);
	}
}

void AExoWorldManager::ApplyClientBatch(const FExoDeltaBatch& Batch)
{
	if (HasAuthority() || !IsWorldReady())
	{
		return;
	}
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	if (!Subsystem || Batch.WorldSeed != WorldSeed || Batch.Ops.Num() == 0)
	{
		return;
	}

	// Sample the removed material before carving so cosmetic debris matches it.
	TArray<EExoMaterial> Dominants;
	TArray<TArray<EExoMaterial>> Extras;
	Dominants.Reserve(Batch.Ops.Num());
	Extras.SetNum(Batch.Ops.Num());
	for (int32 i = 0; i < Batch.Ops.Num(); ++i)
	{
		const FExoDigOp& Op = Batch.Ops[i];
		const FVector Axis(Op.Axis.X, Op.Axis.Y, Op.Axis.Z);
		auto SampleMat = [Subsystem](const FVector& P) -> EExoMaterial
		{
			const EExoMaterial M = Subsystem->GetMaterialAtWorldCm(P);
			return M == EExoMaterial::Air ? EExoMaterial::Stone : M;
		};
		const EExoMaterial Dom = SampleMat(Op.Center + Axis * 30.0f);
		Dominants.Add(Dom);
		Extras[i].AddUnique(SampleMat(Op.Center - FVector(0, 0, 40.0f)));
		Extras[i].AddUnique(SampleMat(Op.Center + FVector(0, 0, 40.0f)));
		Extras[i].Remove(Dom);
	}

	Subsystem->ApplyRemoteBatch(Batch.Ops);

	if (DebrisField)
	{
		for (int32 i = 0; i < Batch.Ops.Num(); ++i)
		{
			DebrisField->SpawnForDig(Batch.Ops[i], Dominants[i], Extras[i]);
		}
	}
	ServerSequence = FMath::Max(ServerSequence, Batch.LastSequence);
}

int32 AExoWorldManager::GetPendingNetBatchCount() const
{
	int32 Total = 0;
	for (const auto& Pair : PlayerNetStates)
	{
		const int32 Remaining = FMath::Max(0, OpLog.Num() - Pair.Value.NextOpIndexToSend);
		Total += (Remaining + MaxOpsPerNetBatch - 1) / MaxOpsPerNetBatch;
	}
	return Total;
}

void AExoWorldManager::SaveNow()
{
	if (!HasAuthority())
	{
		return;
	}
	if (UExoChunkSubsystem* Subsystem = GetSubsystem())
	{
		const int32 Written = Subsystem->FlushDirtyChunks();
		SaveVegDirty_Internal();
		SaveWaterDirty_Internal();
		UE_LOG(LogExoSave, Log, TEXT("Manual save complete: %d chunk delta file(s) written (vegetation and water deltas flushed)."), Written);
	}
}

bool AExoWorldManager::RegenerateWorld(uint32 NewSeed, bool bResetSave)
{
	if (!HasAuthority())
	{
		return false;
	}
	if (GetNetMode() != NM_Standalone)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("World regeneration is only supported in standalone mode in Stage 1."));
		return false;
	}

	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	const FString BaseSlot = Settings ? Settings->SaveSlot : FString(TEXT("Stage1"));
	const FString NewSlot = FString::Printf(TEXT("%s_seed%u"), *BaseSlot, NewSeed);
	InitializeAuthoritative(NewSeed, NewSlot, bResetSave);
	return IsWorldReady();
}

// ============================================================================
// STAGE 2 — vegetation events: persistence, validation, replication
// ============================================================================

namespace
{
	int32 FindFirstVegIndexAfter(const TArray<FExoVegEvent>& Log, uint32 Sequence)
	{
		int32 Lo = 0;
		int32 Hi = Log.Num();
		while (Lo < Hi)
		{
			const int32 Mid = Lo + (Hi - Lo) / 2;
			if (Log[Mid].Sequence <= Sequence)
			{
				Lo = Mid + 1;
			}
			else
			{
				Hi = Mid;
			}
		}
		return Lo;
	}
}

void AExoWorldManager::RebuildVegLogFromSave()
{
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	FExoWorldPersistence* Persistence = Subsystem ? Subsystem->GetPersistence() : nullptr;
	if (!Persistence || !Persistence->IsOpen())
	{
		return;
	}

	TArray<FIntVector> SavedVegChunks;
	Persistence->ListSavedVegChunks(SavedVegChunks);
	TMap<uint32, FExoVegEvent> Unique;
	uint32 MaxSeq = 0;
	for (const FIntVector& Coord : SavedVegChunks)
	{
		TArray<FExoVegEvent> Events;
		if (Persistence->LoadChunkVegEvents(Coord, Events))
		{
			for (const FExoVegEvent& Ev : Events)
			{
				if (Ev.Sequence > 0)
				{
					Unique.Add(Ev.Sequence, Ev);
					MaxSeq = FMath::Max(MaxSeq, Ev.Sequence);
				}
			}
		}
	}

	TArray<uint32> Keys;
	Unique.GetKeys(Keys);
	Keys.Sort();
	VegEventLog.Reset();
	VegEventLog.Reserve(Keys.Num());
	for (uint32 Key : Keys)
	{
		VegEventLog.Add(Unique[Key]);
	}
	VegSequence = MaxSeq;
	bVegLoggedTruncated = false;

	if (UVegetationSubsystem* Veg = GetVeg())
	{
		for (const FExoVegEvent& Ev : VegEventLog)
		{
			Veg->ApplyBaselineVegEvent(Ev);
		}
	}
	if (VegEventLog.Num() > 0)
	{
		UE_LOG(LogExoNet, Log, TEXT("Restored vegetation event log from disk: %d events, latest sequence %u."), VegEventLog.Num(), VegSequence);
	}
}

void AExoWorldManager::SaveVegDirty_Internal()
{
	if (!HasAuthority() || DirtyVegKeys.Num() == 0)
	{
		return;
	}
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	FExoWorldPersistence* Persistence = Subsystem ? Subsystem->GetPersistence() : nullptr;
	if (!Persistence || !Persistence->IsOpen())
	{
		return;
	}

	TArray<int64> Keys = DirtyVegKeys.Array();
	int32 Written = 0;
	for (int64 Key : Keys)
	{
		const TArray<FExoVegEvent>* Overlay = VegOverlayByChunk.Find(Key);
		if (!Overlay || Overlay->Num() == 0)
		{
			DirtyVegKeys.Remove(Key);
			continue;
		}
		const FIntVector Coord = FExoChunkKey::Unpack(Key);
		TArray<FExoVegEvent> Existing;
		Persistence->LoadChunkVegEvents(Coord, Existing);
		uint32 MaxSeq = 0;
		for (const FExoVegEvent& Old : Existing)
		{
			MaxSeq = FMath::Max(MaxSeq, Old.Sequence);
		}
		bool bAdded = false;
		for (const FExoVegEvent& NewEv : *Overlay)
		{
			if (NewEv.Sequence > MaxSeq)
			{
				Existing.Add(NewEv);
				MaxSeq = NewEv.Sequence;
				bAdded = true;
			}
		}
		if (bAdded || Existing.Num() > 0)
		{
			if (Persistence->SaveChunkVegEvents(Coord, Existing))
			{
				++Written;
			}
			else
			{
				UE_LOG(LogExoSave, Error, TEXT("Failed to save vegetation delta chunk (%d,%d,%d): %s"), Coord.X, Coord.Y, Coord.Z, *Persistence->GetLastError());
				continue;
			}
		}
		DirtyVegKeys.Remove(Key);
	}
	if (Written > 0)
	{
		UE_LOG(LogExoSave, Log, TEXT("Saved %d dirty vegetation delta file(s) for slot '%s'."), Written, *GetSaveSlot());
	}
}

void AExoWorldManager::SaveVegDirty()
{
	SaveVegDirty_Internal();
}

void AExoWorldManager::SubmitVegetationEvents(TArray<FExoVegEvent>& Events)
{
	if (!HasAuthority() || Events.Num() == 0)
	{
		return;
	}
	for (FExoVegEvent& Ev : Events)
	{
		if (Ev.Sequence == 0)
		{
			Ev.Sequence = ++VegSequence;
		}
		else
		{
			VegSequence = FMath::Max(VegSequence, Ev.Sequence);
		}
		VegEventLog.Add(Ev);
		const int64 Key = FExoChunkKey::Pack(Ev.ChunkCoord);
		VegOverlayByChunk.FindOrAdd(Key).Add(Ev);
		DirtyVegKeys.Add(Key);
	}
	// Stage 4: felled trees yield wood_log (4-6) and destroyed shrubs yield plant_fiber (1-2) to the player
	// nearest to the event (the chopper / digger), falling back to the local host.
	GrantVegetationResources(this, Events);
	if (!HasAuthority())
	{
		return;
	}
	if (GetWorld()->GetNetMode() != NM_Standalone)
	{
		// Flushing is time-sliced on Tick (20 Hz); callers from gameplay paths can rely on the next tick.
	}
}

void AExoWorldManager::HandleVegSyncRequest(AExoPlayerController* Requester, uint32 ClientLastVegSequence)
{
	if (!HasAuthority() || !Requester)
	{
		return;
	}
	FExoPlayerNetState& State = PlayerNetStates.FindOrAdd(Requester);
	State.Controller = Requester;
	State.NextVegEventIndex = FindFirstVegIndexAfter(VegEventLog, ClientLastVegSequence);
	State.bVegSyncRequested = true;
	State.bVegSyncInfoSent = false;

	UE_LOG(LogExoNet, Log, TEXT("Veg sync request from %s (client veg seq %u): server veg log=%d, starting at index %d."),
		*Requester->GetName(), ClientLastVegSequence, VegEventLog.Num(), State.NextVegEventIndex);

	if (State.NextVegEventIndex >= VegEventLog.Num())
	{
		FExoVegSyncInfo Info;
		Info.WorldSeed = WorldSeed;
		Info.LatestSequence = VegSequence;
		Info.TotalEvents = VegEventLog.Num();
		Info.bTruncated = bVegLoggedTruncated;
		Requester->Client_ReceiveVegSyncInfo(Info);
		State.bVegSyncInfoSent = true;
	}
}

void AExoWorldManager::ApplyClientVegBatch(const FExoVegEventBatch& Batch)
{
	if (HasAuthority() || !IsWorldReady() || Batch.WorldSeed != WorldSeed || Batch.Events.Num() == 0)
	{
		return;
	}
	if (UVegetationSubsystem* Veg = GetVeg())
	{
		Veg->ApplyClientVegEvents(Batch.Events);
	}
}

void AExoWorldManager::AuthoritativeAxeHit(uint64 TargetId, EVegTargetKind TargetKind, const FVector& HitPoint, const FVector& HitDirection, float Damage, uint8 Seed, AExoPlayerController* Requester)
{
	if (!HasAuthority() || !IsWorldReady() || TargetId == 0)
	{
		return;
	}
	const bool bTreeHit = (TargetKind == EVegTargetKind::Tree);
	UVegetationSubsystem* Veg = bTreeHit ? nullptr : GetVeg();
	UExoTreeSubsystem* Trees = bTreeHit ? UExoTreeSubsystem::Get(this) : nullptr;
	if (bTreeHit ? (!Trees || !Trees->IsWorldInitialized()) : (!Veg || !Veg->IsWorldInitialized()))
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	if (Requester)
	{
		double& Last = LastAxeRequestTime.FindOrAdd(Requester);
		if (Last > 0.0 && Now - Last < 0.12)
		{
			return;
		}
		Last = Now;
		if (const APawn* Pawn = Requester->GetPawn())
		{
			const FVector Eye = Pawn->GetActorLocation() + FVector(0.0, 0.0, 60.0);
			if (FVector::Dist(Eye, HitPoint) > 520.0)
			{
				UE_LOG(LogExoNet, Verbose, TEXT("Rejected out-of-range axe hit (%.0f cm)."), FVector::Dist(Eye, HitPoint));
				return;
			}
		}
	}
	if (!FMath::IsFinite(Damage) || HitPoint.ContainsNaN() || HitDirection.ContainsNaN())
	{
		return;
	}
	const float ClampedDamage = FMath::Clamp(Damage, 1.0f, 60.0f);
	FVector Dir = HitDirection;
	if (!Dir.Normalize())
	{
		Dir = FVector::ForwardVector;
	}
	if (bTreeHit)
	{
		// Stage 4: every tree is a Black Alder from the new tree subsystem (own HP / felling / wood yield)
		Trees->ApplyAxeHit(TargetId, HitPoint, Dir, ClampedDamage, Seed, Requester);
		return;
	}
	// Shrubs keep using the Light Foliage era vegetation subsystem.
	Veg->AuthoritativeAxeHit(TargetId, TargetKind, HitPoint, Dir, ClampedDamage, Seed);
}

// ============================================================================
// STAGE 4 - Black Alder tree journal forwarding (events live in UExoTreeSubsystem)
// ============================================================================

void AExoWorldManager::BroadcastTreeEvent(const FExoTreeNetEvent& Event)
{
	if (!HasAuthority())
	{
		return;
	}
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		Trees->BroadcastEvent(Event);
	}
}

void AExoWorldManager::HandleTreeSyncRequest(AExoPlayerController* Requester)
{
	if (!HasAuthority() || !Requester)
	{
		return;
	}
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		if (Trees->IsWorldInitialized())
		{
			Trees->SendSyncTo(Requester);
		}
	}
}

// ============================================================================
// STAGE 3 — water journal, persistence, replication
// ============================================================================

namespace
{
	/**
	 * Memory safety valve for the in-memory water journal. Water events can be numerous (cell deltas
	 * after edits and barrier changes), so when the log exceeds this cap the oldest slice is dropped
	 * and bWaterLoggedTruncated is set. Per-player cursors are rebased; the journal is only a
	 * replication backlog, never the source of truth (the saved w_*.exow deltas are).
	 */
	constexpr int32 MaxWaterEventLogEvents = 50000;
	constexpr int32 WaterLogTrimSlack = 4096;

	int32 FindFirstWaterIndexAfter(const TArray<FExoWaterEvent>& Log, uint32 Sequence)
	{
		// WaterEventLog is kept in strictly ascending Sequence order (assigned on submit/synthesis).
		int32 Lo = 0;
		int32 Hi = Log.Num();
		while (Lo < Hi)
		{
			const int32 Mid = Lo + (Hi - Lo) / 2;
			if (Log[Mid].Sequence <= Sequence)
			{
				Lo = Mid + 1;
			}
			else
			{
				Hi = Mid;
			}
		}
		return Lo;
	}
}

void AExoWorldManager::RebuildWaterLogFromSave()
{
	WaterEventLog.Reset();
	WaterSequence = 0;
	WaterOverlayByChunk.Reset();
	DirtyWaterKeys.Reset();
	bWaterLoggedTruncated = false;

	UExoChunkSubsystem* Subsystem = GetSubsystem();
	FExoWorldPersistence* Persistence = Subsystem ? Subsystem->GetPersistence() : nullptr;
	if (!Persistence || !Persistence->IsOpen())
	{
		return;
	}

	// Water delta files store absolute state without sequences. After a restart the replication
	// journal is synthesized from them: every saved cell/barrier becomes one synthetic event with a
	// fresh sequential number (1..N). State is deterministic; only sequence numbers reset, so
	// clients resync from sequence 0 (the PC resets its water frontier when the seed changes).
	TArray<FIntVector> SavedWaterChunks;
	Persistence->ListSavedWaterChunks(SavedWaterChunks);
	uint32 Sequence = 0;
	int32 LoadedChunks = 0;
	for (const FIntVector& Coord : SavedWaterChunks)
	{
		FExoWaterChunkDelta Delta;
		if (!Persistence->LoadChunkWaterDelta(Coord, Delta))
		{
			UE_LOG(LogExoNet, Warning, TEXT("RebuildWaterLogFromSave: skipping unreadable water delta chunk (%d,%d,%d)."), Coord.X, Coord.Y, Coord.Z);
			continue;
		}
		++LoadedChunks;
		for (const FExoWaterCellRecord& Rec : Delta.Cells)
		{
			FExoWaterEvent Ev;
			Ev.Sequence = ++Sequence;
			Ev.Type = static_cast<uint8>(EExoWaterEventType::WaterCellsDelta);
			Ev.Cell = Rec.Cell;
			Ev.VolumeCm3 = Rec.VolumeCm3;
			Ev.Value = 0.0f;
			WaterEventLog.Add(Ev);
			WaterOverlayByChunk.FindOrAdd(FExoChunkKey::Pack(ExoWater::CellToChunkCoord(Rec.Cell))).Add(Ev);
		}
		for (const FExoWaterBarrierRecord& Rec : Delta.Barriers)
		{
			FExoWaterEvent Ev;
			Ev.Sequence = ++Sequence;
			Ev.Type = static_cast<uint8>(EExoWaterEventType::WaterBarrierDelta);
			Ev.Cell = Rec.Cell;
			Ev.Cause = Rec.Kind;
			Ev.Value = 1.0f; // barrier added
			Ev.Flags = 0;
			WaterEventLog.Add(Ev);
			WaterOverlayByChunk.FindOrAdd(FExoChunkKey::Pack(ExoWater::CellToChunkCoord(Rec.Cell))).Add(Ev);
		}
	}
	WaterSequence = Sequence;
	if (WaterEventLog.Num() > 0)
	{
		UE_LOG(LogExoNet, Log, TEXT("Restored water journal from disk: %d event(s) synthesized from %d water delta file(s), latest sequence %u."), WaterEventLog.Num(), LoadedChunks, WaterSequence);
	}
}

void AExoWorldManager::SaveWaterDirty_Internal()
{
	if (!HasAuthority())
	{
		return;
	}
	UExoWaterSubsystem* Water = GetWater();
	UExoChunkSubsystem* Subsystem = GetSubsystem();
	FExoWorldPersistence* Persistence = Subsystem ? Subsystem->GetPersistence() : nullptr;
	if (!Water || !Water->IsWorldInitialized() || !Persistence || !Persistence->IsOpen())
	{
		return;
	}

	// Chunks the subsystem marked dirty (simulation edits, applied deltas) + journal-overlay chunks.
	TArray<FIntVector> SubsystemDirty;
	Water->DrainDirtyChunkDeltas(SubsystemDirty);
	for (const FIntVector& Coord : SubsystemDirty)
	{
		DirtyWaterKeys.Add(FExoChunkKey::Pack(Coord));
	}
	if (DirtyWaterKeys.Num() == 0)
	{
		return;
	}

	TArray<int64> Keys = DirtyWaterKeys.Array();
	Keys.Sort(); // deterministic save order
	int32 Written = 0;
	int32 Deleted = 0;
	for (int64 Key : Keys)
	{
		const FIntVector Coord = FExoChunkKey::Unpack(Key);
		const FExoWaterChunkDelta Current = Water->CaptureChunkDelta(Coord);

		FExoWaterChunkDelta Existing;
		const bool bHadFile = Persistence->LoadChunkWaterDelta(Coord, Existing);

		// Merge policy:
		//  - cells: absolute per-cell volumes; existing records for other cells in the chunk are kept,
		//    current records replace same-cell entries and are appended otherwise;
		//  - barriers: current barrier set of the chunk is authoritative (a removed dam disappears).
		FExoWaterChunkDelta Merged;
		Merged.ChunkCoord = Coord;
		if (bHadFile)
		{
			TSet<FIntVector> CurrentCells;
			CurrentCells.Reserve(Current.Cells.Num());
			for (const FExoWaterCellRecord& Rec : Current.Cells)
			{
				CurrentCells.Add(Rec.Cell);
			}
			Merged.Cells.Reserve(Existing.Cells.Num() + Current.Cells.Num());
			for (const FExoWaterCellRecord& Old : Existing.Cells)
			{
				if (!CurrentCells.Contains(Old.Cell))
				{
					Merged.Cells.Add(Old);
				}
			}
		}
		Merged.Cells.Append(Current.Cells);
		Merged.Barriers = Current.Barriers;

		if (Merged.IsEmpty())
		{
			if (bHadFile)
			{
				if (!Persistence->DeleteChunkWaterDelta(Coord))
				{
					UE_LOG(LogExoSave, Error, TEXT("Failed to delete empty water delta chunk (%d,%d,%d): %s"), Coord.X, Coord.Y, Coord.Z, *Persistence->GetLastError());
					continue;
				}
				++Deleted;
			}
			DirtyWaterKeys.Remove(Key);
			continue;
		}

		if (Persistence->SaveChunkWaterDelta(Coord, Merged))
		{
			++Written;
			DirtyWaterKeys.Remove(Key);
		}
		else
		{
			UE_LOG(LogExoSave, Error, TEXT("Failed to save water delta chunk (%d,%d,%d): %s"), Coord.X, Coord.Y, Coord.Z, *Persistence->GetLastError());
		}
	}
	if (Written > 0 || Deleted > 0)
	{
		UE_LOG(LogExoSave, Log, TEXT("Saved %d dirty water delta file(s) (%d removed) for slot '%s'."), Written, Deleted, *GetSaveSlot());
	}
}

void AExoWorldManager::SaveWaterDirty()
{
	SaveWaterDirty_Internal();
}

void AExoWorldManager::TrimWaterEventLog()
{
	if (WaterEventLog.Num() <= MaxWaterEventLogEvents)
	{
		return;
	}
	const int32 DropCount = FMath::Clamp(WaterEventLog.Num() - MaxWaterEventLogEvents + WaterLogTrimSlack, 1, WaterEventLog.Num());
	WaterEventLog.RemoveAt(0, DropCount);
	for (auto& Pair : PlayerNetStates)
	{
		// Rebase per-player cursors: late/slow clients restart from the new oldest event; the PC
		// drops already-applied sequences, so replaying the tail is harmless.
		Pair.Value.NextWaterEventIndex = FMath::Max(0, Pair.Value.NextWaterEventIndex - DropCount);
	}
	bWaterLoggedTruncated = true;
	UE_LOG(LogExoNet, Warning, TEXT("Water journal trimmed: dropped the oldest %d event(s) (log holds %d, latest sequence %u)."), DropCount, WaterEventLog.Num(), WaterSequence);
}

void AExoWorldManager::SubmitWaterEvents(TArray<FExoWaterEvent>& Events)
{
	if (!HasAuthority() || Events.Num() == 0)
	{
		return;
	}
	for (FExoWaterEvent& Ev : Events)
	{
		if (Ev.Sequence == 0)
		{
			Ev.Sequence = ++WaterSequence;
		}
		else
		{
			WaterSequence = FMath::Max(WaterSequence, Ev.Sequence);
		}
		WaterEventLog.Add(Ev);
		const int64 Key = FExoChunkKey::Pack(ExoWater::CellToChunkCoord(Ev.Cell));
		WaterOverlayByChunk.FindOrAdd(Key).Add(Ev);
		DirtyWaterKeys.Add(Key);
	}
	TrimWaterEventLog();
	// Replication is time-sliced on Tick (20 Hz FlushNetQueues); callers rely on the next flush.
}

void AExoWorldManager::HandleWaterSyncRequest(AExoPlayerController* Requester, uint32 ClientLastWaterSequence)
{
	if (!HasAuthority() || !Requester)
	{
		return;
	}
	FExoPlayerNetState& State = PlayerNetStates.FindOrAdd(Requester);
	State.Controller = Requester;
	State.NextWaterEventIndex = FindFirstWaterIndexAfter(WaterEventLog, ClientLastWaterSequence);
	State.bWaterSyncRequested = true;
	State.bWaterSyncInfoSent = false;

	const bool bClientBehindTrimmedTail = WaterEventLog.Num() > 0
		&& static_cast<uint64>(WaterEventLog[0].Sequence) > static_cast<uint64>(ClientLastWaterSequence) + 1ull;

	UE_LOG(LogExoNet, Log, TEXT("Water sync request from %s (client water seq %u): server water log=%d, latest seq %u, starting at index %d%s."),
		*Requester->GetName(), ClientLastWaterSequence, WaterEventLog.Num(), WaterSequence, State.NextWaterEventIndex,
		(bWaterLoggedTruncated || bClientBehindTrimmedTail) ? TEXT(" (truncated)") : TEXT(""));

	if (State.NextWaterEventIndex >= WaterEventLog.Num())
	{
		FExoWaterSyncInfo Info;
		Info.WorldSeed = WorldSeed;
		Info.LatestSequence = WaterSequence;
		Info.TotalEvents = WaterEventLog.Num();
		Info.bTruncated = bWaterLoggedTruncated || bClientBehindTrimmedTail;
		Requester->Client_ReceiveWaterSyncInfo(Info);
		State.bWaterSyncInfoSent = true;
	}
}

void AExoWorldManager::ApplyClientWaterBatch(const FExoWaterEventBatch& Batch)
{
	if (HasAuthority() || !IsWorldReady() || Batch.WorldSeed != WorldSeed || Batch.Events.Num() == 0)
	{
		return;
	}
	if (UExoWaterSubsystem* Water = GetWater())
	{
		if (Water->IsWorldInitialized())
		{
			Water->ApplyConfirmedEvents(Batch.Events);
		}
	}
}
