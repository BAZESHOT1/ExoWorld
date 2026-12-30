// ExoWorld Stage 5 — construction world subsystem (Agent GRID).
// Server-authoritative structures: placement / mallet upgrade / removal+split / merge, power+industry+item sim at 10 Hz,
// 2 Hz functional structure sync, persistence load/save, client sync requests + event application, ISM actor management.
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoIndustry.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoItemNetwork.h"
#include "Construction/ExoPowerNetwork.h"
#include "Construction/ExoStructureActor.h"
#include "Construction/ExoStructureOps.h"
#include "Construction/ExoVehiclePhysics.h" // Stage 5.6 vehicle physics + helpers (Agent VEH-PHYSICS)
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoProfileComponent.h"
#include "UI/ExoLocalization.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "Water/ExoWaterSimulation.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

#include "Components/CapsuleComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Engine/DirectionalLight.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Stats/Stats.h"

namespace
{
	constexpr float GConBlockOpReachCm = 900.0f;
	constexpr float GConControlReachCm = 600.0f;
	constexpr float GConReachSlackCm = 100.0f;
	constexpr int32 GConMaxQueueEntries = 20;
	constexpr int32 GConMaxQueueItemCount = 99;
	constexpr double GConSimStepSeconds = 0.1;
	constexpr double GConPowerSyncInterval = 0.5;
	constexpr double GConSaveInterval = 2.0;
	constexpr double GConPruneInterval = 2.0;
	constexpr double GConClientSyncRetrySeconds = 2.0;
	constexpr double GConClientSyncTimeoutSeconds = 8.0;
	/** Stage 5.3: margin added around the changed block(s) before notifying the water simulation (cm). */
	constexpr double GConWaterNotifyMarginCm = 100.0;

	int32 PlayerIdOf(const AExoPlayerController* PC)
	{
		return (PC && PC->PlayerState) ? PC->PlayerState->GetPlayerId() : 0;
	}

	bool IsNoPlayerStateHost(const AExoPlayerController* PC)
	{
		return PC && PC->PlayerState == nullptr;
	}

	FVector PlayerEyePos(const AExoPlayerController* PC)
	{
		if (!PC)
		{
			return FVector::ZeroVector;
		}
		// Server-side reach validation uses the authoritative pawn position (camera view can lag behind teleports).
		if (const APawn* Pawn = PC->GetPawn())
		{
			return Pawn->GetActorLocation() + FVector(0.0, 0.0, 68.0);
		}
		FVector Loc = FVector::ZeroVector;
		FRotator Rot = FRotator::ZeroRotator;
		PC->GetPlayerViewPoint(Loc, Rot);
		return Loc;
	}

	FVector BlockCenterWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		// Visual centre: generic blocks rotate about the cell min corner (mesh pivot), vehicle parts about the cell box centre.
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector Size = ExoStructureOps::BlockSizeCells(UseDef, S.GridKind);
		const double CellCm = ExoGrid::CellCm(S.GridKind);
		const FVector Half = FVector(Size.X, Size.Y, Size.Z) * (CellCm * 0.5);
		const bool bCentrePivot = UseDef && UseDef->VehiclePart != EExoVehiclePart::None;
		const FVector Local = S.CellToLocalCm(Block.Cell) + (bCentrePivot ? Half : Block.LocalRot.GetNormalized().RotateVector(Half));
		return S.OriginCm + S.Rotation.RotateVector(Local);
	}

	/** World AABB of an axis-aligned block box given its min-corner origin and rotation. */
	FBox MakeWorldBlockBox(const FVector& OriginCm, const FQuat& Rotation, const FIntVector& SizeCells, double CellCm)
	{
		const FVector LocalMax(SizeCells.X * CellCm, SizeCells.Y * CellCm, SizeCells.Z * CellCm);
		FBox Box(ForceInit);
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector P(
				(Corner & 1) ? LocalMax.X : 0.0,
				(Corner & 2) ? LocalMax.Y : 0.0,
				(Corner & 4) ? LocalMax.Z : 0.0);
			Box += OriginCm + Rotation.RotateVector(P);
		}
		return Box;
	}

	FExoBlockInstance MakeBlockInstance(FName DefId, const FExoBlockDef& Def, const FIntVector& Cell, const FQuat& LocalRot, uint8 Progress, int32 Index)
	{
		FExoBlockInstance B;
		B.Index = Index;
		B.DefId = DefId;
		B.Cell = Cell;
		B.LocalRot = LocalRot.GetNormalized();
		B.Progress = static_cast<uint8>(FMath::Clamp<int32>(Progress, 0, 100));
		B.bEnabled = true;
		B.Filter = Def.DefaultFilter;
		B.InputItems.SetNum(FMath::Max(0, Def.InputSlots));
		B.OutputItems.SetNum(FMath::Max(0, Def.OutputSlots));
		return B;
	}

	/** Sums required counts per item id and checks the inventory holds all of them. */
	bool CanAfford(UExoInventoryComponent* Inv, const TArray<FExoCraftIngredient>& Cost)
	{
		if (!Inv)
		{
			return Cost.Num() == 0;
		}
		TMap<FName, int32> Need;
		for (const FExoCraftIngredient& C : Cost)
		{
			if (C.Count > 0 && !C.ItemId.IsNone())
			{
				Need.FindOrAdd(C.ItemId) += C.Count;
			}
		}
		for (const TPair<FName, int32>& Pair : Need)
		{
			if (Inv->CountItem(Pair.Key) < Pair.Value)
			{
				return false;
			}
		}
		return true;
	}

	/** Consumes aggregated per-item counts (call after CanAfford). Returns false if something went missing mid-way. */
	bool ConsumeAffordable(UExoInventoryComponent* Inv, const TArray<FExoCraftIngredient>& Cost)
	{
		if (!Inv)
		{
			return Cost.Num() == 0;
		}
		TMap<FName, int32> Need;
		for (const FExoCraftIngredient& C : Cost)
		{
			if (C.Count > 0 && !C.ItemId.IsNone())
			{
				Need.FindOrAdd(C.ItemId) += C.Count;
			}
		}
		for (const TPair<FName, int32>& Pair : Need)
		{
			if (!Inv->ConsumeItem(Pair.Key, Pair.Value))
			{
				return false;
			}
		}
		Inv->NotifyInventoryChanged();
		return true;
	}

	/** Appends a stack into a block inventory array: same-item merge first, then the first empty slot. Returns leftover count. */
	int32 AddStackToArray(TArray<FExoItemStack>& Slots, const FExoItemStack& Stack)
	{
		if (Stack.IsEmpty())
		{
			return 0;
		}
		const FExoItemDef* ItemDef = ExoItems::Find(Stack.ItemId);
		const int32 MaxStack = FMath::Max(1, ItemDef ? ItemDef->MaxStack : 99);
		int32 Remaining = Stack.Count;
		for (FExoItemStack& S : Slots)
		{
			if (Remaining <= 0)
			{
				break;
			}
			if (S.ItemId == Stack.ItemId && S.Count > 0 && S.Count < MaxStack)
			{
				const int32 Move = FMath::Min(MaxStack - S.Count, Remaining);
				S.Count += Move;
				Remaining -= Move;
			}
		}
		for (FExoItemStack& S : Slots)
		{
			if (Remaining <= 0)
			{
				break;
			}
			if (S.IsEmpty())
			{
				S.ItemId = Stack.ItemId;
				S.Count = Remaining;
				Remaining = 0;
			}
		}
		return Remaining;
	}

	/** Validates structure / block / access / distance for block-level operations. Keeps inventory arrays sized. */
	bool ValidateBlockOp(UExoConstructionSubsystem& Sub, AExoPlayerController* PC, int32 StructureId, int32 BlockIndex, bool bForBuild,
		float ReachCm, const TCHAR* OpName, TSharedPtr<FExoStructure>& OutS, FExoBlockInstance*& OutBlock, const FExoBlockDef*& OutDef)
	{
		OutS.Reset();
		OutBlock = nullptr;
		OutDef = nullptr;
		if (!PC)
		{
			return false;
		}
		OutS = Sub.FindStructure(StructureId);
		if (!OutS.IsValid())
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: %s rejected: structure %d not found."), OpName, StructureId);
			return false;
		}
		if (!Sub.IsStructureAccessAllowed(*OutS, PC, bForBuild))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: %s rejected: access denied (structure %d, player %d, owner %d, access %d)."),
				OpName, StructureId, PlayerIdOf(PC), OutS->OwnerPlayerId, static_cast<int32>(OutS->AccessMode));
			return false;
		}
		const FExoBlockInstance* Block = nullptr;
		const FExoBlockDef* Def = nullptr;
		if (!Sub.GetBlock(StructureId, BlockIndex, Block, Def) || !Block || !Def)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: %s rejected: bad block index %d on structure %d."), OpName, BlockIndex, StructureId);
			return false;
		}
		const double Dist = FVector::Dist(PlayerEyePos(PC), BlockCenterWorld(*OutS, *Block, Def));
		if (Dist > static_cast<double>(ReachCm) + GConReachSlackCm)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: %s rejected: too far (%.0f cm > %.0f cm) block %d of structure %d."),
				OpName, Dist, static_cast<double>(ReachCm), BlockIndex, StructureId);
			return false;
		}
		OutBlock = &OutS->Blocks[BlockIndex];
		OutDef = Def;
		// Defensive: make sure inventory arrays match the def (e.g. after loading an older snapshot).
		if (OutBlock->InputItems.Num() < Def->InputSlots)
		{
			OutBlock->InputItems.SetNum(Def->InputSlots);
		}
		if (OutBlock->OutputItems.Num() < Def->OutputSlots)
		{
			OutBlock->OutputItems.SetNum(Def->OutputSlots);
		}
		return true;
	}

	/** Sun direction (towards the sun) + daylight factor from the environment sun light, with a deterministic fallback. */
	ExoPower::FExoPowerEnv BuildPowerEnv(UWorld* World)
	{
		ExoPower::FExoPowerEnv Env;
		FRotator SunRot(-32.0f, 35.0f, 0.0f);
		bool bFound = false;
		float OverrideDaylight = -1.0f;   // Stage 5.5: smooth daylight from the sky rig clock when available
		if (World)
		{
			if (AExoWorldEnvironment* ExoEnv = AExoWorldEnvironment::EnsureForWorld(World))
			{
				if (ExoEnv->GetSunLight())
				{
					SunRot = ExoEnv->GetSunLight()->GetActorRotation();
					bFound = true;
				}
				else if (ExoEnv->IsBuilt())
				{
					SunRot = FRotator(ExoEnv->GetSunPitch(), ExoEnv->GetSunYaw(), 0.0f);
					bFound = true;
				}
				if (ExoEnv->IsBuilt())
				{
					OverrideDaylight = ExoEnv->GetDaylight01();
				}
			}
			if (!bFound)
			{
				for (TActorIterator<ADirectionalLight> It(World); It; ++It)
				{
					if (IsValid(*It))
					{
						SunRot = It->GetActorRotation();
						bFound = true;
						break;
					}
				}
			}
		}
		// A directional light shines along its forward vector: the sun sits in the opposite direction.
		FVector SunDir = -SunRot.Vector();
		if (!SunDir.Normalize())
		{
			SunDir = FVector(0.3, 0.2, 0.9).GetSafeNormal();
		}
		Env.SunDirWorld = SunDir;
		// Stage 5.5: daylight is a smooth 0..1 factor of the sun elevation: exactly 0 with the sun at/below the horizon
		// (solar power = 0 at night), 1 at high sun. Prefer the sky rig's GetDaylight01() (same smoothstep(0..10 deg)
		// the time subsystem exposes); the local fallback gives the same 0..1 ramp without an environment.
		const float Elevation = static_cast<float>(SunDir.Z);
		Env.Daylight01 = OverrideDaylight >= 0.0f
			? FMath::Clamp(OverrideDaylight, 0.0f, 1.0f)
			: FMath::Clamp(FMath::SmoothStep(0.0f, 0.12f, Elevation), 0.0f, 1.0f);
		return Env;
	}

	FExoCraftIngredient MakeIngredient(FName ItemId, int32 Count)
	{
		FExoCraftIngredient C;
		C.ItemId = ItemId;
		C.Count = Count;
		return C;
	}

	bool IsPlayerIdOnline(const UWorld* World, int32 PlayerId)
	{
		if (!World)
		{
			return false;
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (const AExoPlayerController* C = Cast<AExoPlayerController>(It->Get()))
			{
				if (PlayerIdOf(C) == PlayerId)
				{
					return true;
				}
			}
		}
		return false;
	}
}

// ============================================================================ subsystem lifecycle
UExoConstructionSubsystem* UExoConstructionSubsystem::Get(const UObject* WorldContext)
{
	if (!WorldContext)
	{
		return nullptr;
	}
	UWorld* World = WorldContext->GetWorld();
	return World ? World->GetSubsystem<UExoConstructionSubsystem>() : nullptr;
}

void UExoConstructionSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Structures.Reset();
	StructureActors.Reset();
	SyncedActorVersions.Reset();
	NextStructureId = 1;
	SimAccumulator = 0.0;
	SaveAccumulator = 0.0;
	bDirtySave = false;
	bClientSyncRequested = false;
	LastSyncRequestTime = -100.0;
	bAuthorityLoaded = false;
	bClientGotState = false;
	ClientSyncStartTime = -1.0;
	LastPowerSyncTime = -1000.0;
	LastPruneTime = -1000.0;
	bWaterInitNotified = false;
}

void UExoConstructionSubsystem::Deinitialize()
{
	if (IsAuthority() && bAuthorityLoaded && bDirtySave && GetWorld())
	{
		SaveToDisk();
	}
	Structures.Reset();
	StructureActors.Reset();
	SyncedActorVersions.Reset();
	Super::Deinitialize();
}

bool UExoConstructionSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoConstructionSubsystem::IsTickable() const
{
	const UWorld* World = GetWorld();
	return !IsTemplate() && World != nullptr && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE);
}

TStatId UExoConstructionSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoConstructionSubsystem, STATGROUP_Tickables);
}

bool UExoConstructionSubsystem::IsAuthority() const
{
	const UWorld* World = GetWorld();
	return World != nullptr && World->GetNetMode() != NM_Client;
}

void UExoConstructionSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	UWorld* World = GetWorld();
	if (!World || !IsTickable())
	{
		return;
	}
	AExoWorldManager* Manager = AExoWorldManager::Find(World);
	if (!Manager || !Manager->IsWorldReady())
	{
		return;
	}
	if (IsAuthority())
	{
		TickAuthority(DeltaTime, Manager);
	}
	else
	{
		TickClient(DeltaTime, Manager);
	}
	// Stage 5.9: per-frame QA vehicle trace (sim / actor / camera), local player or the traced structure actor.
	TickVehicleTrace(DeltaTime);

	// Stage 5.3: once the water world is initialized, push every existing structure into its solid occupancy exactly once
	// (covers load ordering: saved buildings installed before the water world came up, and late-arriving client syncs).
	if (!bWaterInitNotified)
	{
		UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
		if (Water && Water->IsWorldInitialized())
		{
			bWaterInitNotified = true;
			NotifyWaterAllStructures();
		}
	}
}

// ============================================================================ state access
TSharedPtr<FExoStructure> UExoConstructionSubsystem::FindStructure(int32 StructureId) const
{
	const TSharedPtr<FExoStructure>* Found = Structures.Find(StructureId);
	return Found ? *Found : TSharedPtr<FExoStructure>();
}

bool UExoConstructionSubsystem::GetBlock(int32 StructureId, int32 BlockIndex, const FExoBlockInstance*& OutBlock, const FExoBlockDef*& OutDef) const
{
	OutBlock = nullptr;
	OutDef = nullptr;
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	OutBlock = &S->Blocks[BlockIndex];
	ExoBlocks::EnsureInit();
	OutDef = ExoBlocks::Find(OutBlock->DefId);
	return true;
}

bool UExoConstructionSubsystem::TraceBlock(const FVector& OriginCm, const FVector& DirCm, float MaxDistCm, int32& OutStructureId, int32& OutBlockIndex, FVector& OutHitCm) const
{
	OutStructureId = 0;
	OutBlockIndex = INDEX_NONE;
	OutHitCm = FVector::ZeroVector;
	FVector D = DirCm;
	if (!D.Normalize() || MaxDistCm <= 0.0f)
	{
		return false;
	}
	ExoBlocks::EnsureInit();

	double BestT = static_cast<double>(MaxDistCm);
	bool bFound = false;

	auto ClipSlab = [](double O, double Dir, double Min, double Max, double& TMin, double& TMax) -> bool
	{
		if (FMath::Abs(Dir) < 1e-9)
		{
			return O >= Min && O <= Max;
		}
		double T1 = (Min - O) / Dir;
		double T2 = (Max - O) / Dir;
		if (T1 > T2)
		{
			Swap(T1, T2);
		}
		TMin = FMath::Max(TMin, T1);
		TMax = FMath::Min(TMax, T2);
		return TMin <= TMax;
	};

	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		const FExoStructure* S = Pair.Value.Get();
		if (!S || S->Blocks.Num() == 0)
		{
			continue;
		}
		const FVector LocalO = S->Rotation.UnrotateVector(OriginCm - S->OriginCm);
		const FVector LocalD = S->Rotation.UnrotateVector(D);

		for (int32 i = 0; i < S->Blocks.Num(); ++i)
		{
			const FExoBlockInstance& Block = S->Blocks[i];
			// Stage 5.8 STRUCT-CONNECT: trace the block's visual (rotated) box so rotated blocks are hit where they are drawn.
			const FBox LocalBox = ExoStructureOps::BlockLocalBounds(*S, Block);
			const FVector Min = LocalBox.Min;
			const FVector Max = LocalBox.Max;

			double TMin = 0.0;
			double TMax = BestT;
			if (!ClipSlab(LocalO.X, LocalD.X, Min.X, Max.X, TMin, TMax))
			{
				continue;
			}
			if (!ClipSlab(LocalO.Y, LocalD.Y, Min.Y, Max.Y, TMin, TMax))
			{
				continue;
			}
			if (!ClipSlab(LocalO.Z, LocalD.Z, Min.Z, Max.Z, TMin, TMax))
			{
				continue;
			}
			if (TMin <= static_cast<double>(MaxDistCm) && (!bFound || TMin < BestT - 1e-3))
			{
				bFound = true;
				BestT = TMin;
				OutStructureId = Pair.Key;
				OutBlockIndex = i;
			}
		}
	}

	if (bFound)
	{
		OutHitCm = OriginCm + D * BestT;
	}
	return bFound;
}

int32 UExoConstructionSubsystem::FindNearestFunctionalBlock(int32 StructureId, const FVector& WorldPos) const
{
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return INDEX_NONE;
	}
	ExoBlocks::EnsureInit();
	int32 Best = INDEX_NONE;
	double BestDistSq = TNumericLimits<double>::Max();
	for (int32 i = 0; i < S->Blocks.Num(); ++i)
	{
		const FExoBlockInstance& Block = S->Blocks[i];
		const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
		if (!Def || !Def->bFunctional)
		{
			continue;
		}
		const double DistSq = FVector::DistSquared(BlockCenterWorld(*S, Block, Def), WorldPos);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = i;
		}
	}
	return Best;
}

bool UExoConstructionSubsystem::StructureAllowsUse(const FExoStructure& S, int32 PlayerId)
{
	if (S.OwnerPlayerId == PlayerId)
	{
		return true;
	}
	return S.AccessMode >= 1 || S.AllowedUsePlayers.Contains(PlayerId);
}

bool UExoConstructionSubsystem::StructureAllowsBuild(const FExoStructure& S, int32 PlayerId)
{
	if (S.OwnerPlayerId == PlayerId)
	{
		return true;
	}
	return S.AccessMode >= 2 || S.AllowedBuildPlayers.Contains(PlayerId);
}

bool UExoConstructionSubsystem::CanUseStructure(const FExoStructure& S, const AExoPlayerController* PC) const
{
	if (!PC)
	{
		return false;
	}
	if (IsNoPlayerStateHost(PC) && S.OwnerPlayerId == 0)
	{
		// Standalone / test controllers without a PlayerState own the default structures.
		return true;
	}
	return StructureAllowsUse(S, PlayerIdOf(PC));
}

bool UExoConstructionSubsystem::CanBuildStructure(const FExoStructure& S, const AExoPlayerController* PC) const
{
	if (!PC)
	{
		return false;
	}
	if (IsNoPlayerStateHost(PC) && S.OwnerPlayerId == 0)
	{
		return true;
	}
	return StructureAllowsBuild(S, PlayerIdOf(PC));
}

bool UExoConstructionSubsystem::IsStructureAccessAllowed(const FExoStructure& S, const AExoPlayerController* PC, bool bForBuild) const
{
	// Stage 5.2: delegates to the per-player permission matrix (owner / public mode / AllowedUse / AllowedBuild lists).
	// The existing signature and owner/public behaviour are unchanged.
	return bForBuild ? CanBuildStructure(S, PC) : CanUseStructure(S, PC);
}

bool UExoConstructionSubsystem::IsLocationProtectedForPlayer(int32 PlayerId, const FVector& WorldLocCm) const
{
	if (WorldLocCm.ContainsNaN())
	{
		return false;
	}
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		const FExoStructure* S = Pair.Value.Get();
		if (!S || S->Blocks.Num() == 0)
		{
			continue;
		}
		if (S->OwnerPlayerId == 0 || S->OwnerPlayerId == PlayerId)
		{
			continue; // unowned or the player's own structure never protects
		}
		if (StructureAllowsBuild(*S, PlayerId))
		{
			continue; // build permission (public build or per-player grant) lifts protection
		}
		const FBox Bounds = S->GetBoundsWorld();
		if (!Bounds.IsValid)
		{
			continue;
		}
		const double R = static_cast<double>(ExoBase::ProtectionRadiusCm);
		if (WorldLocCm.X >= Bounds.Min.X - R && WorldLocCm.X <= Bounds.Max.X + R
			&& WorldLocCm.Y >= Bounds.Min.Y - R && WorldLocCm.Y <= Bounds.Max.Y + R
			&& WorldLocCm.Z >= Bounds.Min.Z - R && WorldLocCm.Z <= Bounds.Max.Z + R)
		{
			return true;
		}
	}
	return false;
}

bool UExoConstructionSubsystem::IsLocationProtectedFor(const AExoPlayerController* PC, const FVector& WorldLocCm) const
{
	if (!PC)
	{
		return false;
	}
	const UWorld* World = GetWorld();
	if (World && World->GetNetMode() == NM_Standalone)
	{
		return false; // single player is never blocked
	}
	return IsLocationProtectedForPlayer(PlayerIdOf(PC), WorldLocCm);
}

bool UExoConstructionSubsystem::GetStructurePower(int32 StructureId, FExoStructure& OutCopy) const
{
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return false;
	}
	OutCopy = *S;
	return true;
}

// ============================================================================ requests / events
void UExoConstructionSubsystem::SendRequest(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return;
	}
	if (PC->HasAuthority())
	{
		HandleRequestServer(PC, Req);
	}
	else
	{
		PC->Server_ConRequest(Req);
	}
}

void UExoConstructionSubsystem::HandleRequestServer(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC || !PC->HasAuthority())
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	AExoWorldManager* Manager = AExoWorldManager::Find(World);
	if (!Manager || !Manager->IsWorldReady())
	{
		UE_LOG(LogExoWorld, Verbose, TEXT("Con: request type=%d rejected: world not ready."), static_cast<int32>(Req.Type));
		return;
	}
	ExoBlocks::EnsureInit();
	ExoIndustry::EnsureInit();

	switch (static_cast<EExoConRequestType>(Req.Type))
	{
	case EExoConRequestType::PlaceBlock:      HandlePlaceBlock(PC, Req); break;
	case EExoConRequestType::UpgradeBlock:    HandleUpgradeBlock(PC, Req); break;
	case EExoConRequestType::RemoveBlock:     HandleRemoveBlock(PC, Req); break;
	case EExoConRequestType::ToggleBlock:     HandleToggleBlock(PC, Req); break;
	case EExoConRequestType::SetBatteryMode:  HandleSetBatteryMode(PC, Req); break;
	case EExoConRequestType::SetFilter:
	case EExoConRequestType::SetBlockFilter:  HandleSetFilter(PC, Req); break;
	case EExoConRequestType::QueueRecipe:     HandleQueueRecipe(PC, Req); break;
	case EExoConRequestType::CancelQueue:     HandleCancelQueue(PC, Req); break;
	case EExoConRequestType::PrioritizeQueue: HandlePrioritizeQueue(PC, Req); break;
	case EExoConRequestType::MoveItem:        HandleMoveItem(PC, Req); break;
	case EExoConRequestType::SetAccess:       HandleSetAccess(PC, Req); break;
	case EExoConRequestType::ClaimStructure:  HandleClaimStructure(PC, Req); break;
	case EExoConRequestType::SetPlayerAccess: HandleSetPlayerAccess(PC, Req); break;
	case EExoConRequestType::SetRespawnPoint: HandleSetRespawnPoint(PC, Req); break;
	case EExoConRequestType::AdjustQueue:     HandleAdjustQueue(PC, Req); break;
	case EExoConRequestType::MoveItemBetween: HandleMoveItemBetween(PC, Req); break;
	case EExoConRequestType::RequestPlayerList: HandleRequestPlayerList(PC, Req); break;
	case EExoConRequestType::SitSeat:         HandleSitSeat(PC, Req); break;
	case EExoConRequestType::SetVehicleSettings: HandleSetVehicleSettings(PC, Req); break; // Stage 5.6
	case EExoConRequestType::VehicleInput:       HandleVehicleInput(PC, Req); break;        // Stage 5.6
	case EExoConRequestType::SetJointField:      HandleSetJointField(PC, Req); break;      // Stage 6.0 mechanisms
	default:
		UE_LOG(LogExoWorld, Warning, TEXT("Con: unknown request type %d from player %d."), static_cast<int32>(Req.Type), PlayerIdOf(PC));
		break;
	}
}

void UExoConstructionSubsystem::HandleEvent(const FExoConEvent& Event)
{
	switch (static_cast<EExoConEventType>(Event.Type))
	{
	case EExoConEventType::StructureSync:
	{
		if (Event.Blob.IsEmpty())
		{
			break;
		}
		FExoStructure Parsed;
		if (!ExoConPersist::ImportStructureJson(Event.Blob, Parsed))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Con: HandleEvent StructureSync: failed to parse structure JSON (%d chars)."), Event.Blob.Len());
			break;
		}
		const int32 Sid = (Event.GridId != 0) ? Event.GridId : Parsed.Id;
		Parsed.Id = Sid;
		Parsed.GridKind = (Parsed.GridKind == 1) ? 1 : 0;
		if (!(Parsed.Rotation.SizeSquared() > 0.5))
		{
			Parsed.Rotation = FQuat::Identity;
		}
		Parsed.Rotation = Parsed.Rotation.GetNormalized();
		for (int32 i = 0; i < Parsed.Blocks.Num(); ++i)
		{
			Parsed.Blocks[i].Index = i;
		}
		ExoStructureOps::RebuildOccupancy(Parsed);
		// Stage 5.3: union of the old + new bounds so both removed and added solids are re-read by the water simulation.
		FBox WaterAffectedBox(ForceInit);
		if (const TSharedPtr<FExoStructure>* Old = Structures.Find(Sid))
		{
			if (Old->IsValid())
			{
				WaterAffectedBox += (*Old)->GetBoundsWorld();
			}
		}
		TSharedPtr<FExoStructure> NewStructure = MakeShared<FExoStructure>(MoveTemp(Parsed));
		WaterAffectedBox += NewStructure->GetBoundsWorld();
		Structures.Add(Sid, NewStructure);
		NextStructureId = FMath::Max(NextStructureId, Sid + 1);
		SyncStructureActor(Sid);
		bClientGotState = true;
		bClientSyncRequested = true;
		NotifyWaterConstructionChanged(WaterAffectedBox);
		break;
	}
	case EExoConEventType::StructureRemoved:
	{
		const int32 Sid = (Event.GridId != 0) ? Event.GridId : Event.IntA;
		FBox WaterOldBox(ForceInit);
		if (const TSharedPtr<FExoStructure>* Old = Structures.Find(Sid))
		{
			if (Old->IsValid())
			{
				WaterOldBox = (*Old)->GetBoundsWorld();
			}
		}
		Structures.Remove(Sid);
		DestroyStructureActor(Sid);
		bClientGotState = true;
		bClientSyncRequested = true;
		NotifyWaterConstructionChanged(WaterOldBox);
		UE_LOG(LogExoWorld, Verbose, TEXT("Con: client StructureRemoved %d."), Sid);
		break;
	}
	case EExoConEventType::StructureMerged:
	{
		// IntA = absorbed structure, IntB = keeper (a Keeper StructureSync wins in the same frame).
		const int32 OldId = Event.IntA;
		FBox WaterOldBox(ForceInit);
		if (const TSharedPtr<FExoStructure>* Old = Structures.Find(OldId))
		{
			if (Old->IsValid())
			{
				WaterOldBox = (*Old)->GetBoundsWorld();
			}
		}
		if (OldId != 0 && OldId != Event.IntB)
		{
			Structures.Remove(OldId);
			DestroyStructureActor(OldId);
		}
		bClientGotState = true;
		bClientSyncRequested = true;
		NotifyWaterConstructionChanged(WaterOldBox);
		break;
	}
	case EExoConEventType::StructureMotionSync:
	{
		// Stage 5.4: client applies the moving dynamic structure's transform (StructureSync carries masses/forces every ~0.5 s).
		const int32 Sid = (Event.GridId != 0) ? Event.GridId : Event.IntA;
		const TSharedPtr<FExoStructure>* Found = Structures.Find(Sid);
		if (Found && Found->IsValid())
		{
			FExoStructure& S = **Found;
			const FBox OldBounds = S.GetBoundsWorld();
			ExoDyn::ApplyMotionSyncEvent(S, Event);
			const FBox NewBounds = S.GetBoundsWorld();
			// Actor: interpolate toward the new transform (no ISM rebuild; the visual hash doesn't change for pure motion here).
			if (AExoStructureActor* Actor = StructureActors.FindRef(Sid).Get())
			{
				if (IsValid(Actor))
				{
					Actor->SetMotionTarget(S.OriginCm, S.Rotation, static_cast<float>(S.LinearVelocity.Size()), Event.FloatD);
				}
			}
			// Stage 5.3: moving solids change the water occupancy masks (old + new footprint).
			FBox Affected(ForceInit);
			Affected += OldBounds;
			Affected += NewBounds;
			NotifyWaterConstructionChanged(Affected);
		}
		break;
	}
	case EExoConEventType::VehicleSync:
	{
		// Stage 5.6: vehicle telemetry/animation sync (server authority broadcasts ~15 Hz while driving).
		const int32 Sid = (Event.GridId != 0) ? Event.GridId : Event.IntA;
		const TSharedPtr<FExoStructure>* Found = Structures.Find(Sid);
		if (Found && Found->IsValid())
		{
			FExoStructure& S = **Found;
			ExoVeh::ApplyVehicleSyncEvent(S, Event);
			if (AExoStructureActor* Actor = StructureActors.FindRef(Sid).Get())
			{
				if (IsValid(Actor))
				{
					// Stage 5.9: extended VehicleSync carries transform + velocities -> dead-reckoned, smoothly damped target.
					if (ExoVeh::HasExtendedVehicleSync(Event))
					{
						Actor->SetExtrapolatedMotionTarget(S.OriginCm, S.Rotation, S.LinearVelocity, S.AngularVelocity);
					}
					Actor->ApplyVehicleRuntime(S);
				}
			}
		}
		break;
	}
	case EExoConEventType::BlockChanged:
	case EExoConEventType::BlockRemoved:
	case EExoConEventType::PowerSync:
	case EExoConEventType::MachineSync:
	case EExoConEventType::ItemMoved:
	case EExoConEventType::StructureCreated:
	default:
		// Full StructureSync snapshots (immediate on mutation + 2 Hz for functional structures) carry all state, so the
		// solidity changes arrive through StructureSync above (which notifies the water simulation).
		break;
	}
}

void UExoConstructionSubsystem::EmitEvent(const FExoConEvent& Ev)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (!IsAuthority())
	{
		HandleEvent(Ev);
		return;
	}
	// Authority: state is already applied locally (host reads live structures + synced actors); remote clients get the event.
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		// Skip only the local authority (host reads live state directly); remote and local non-authority controllers need the event.
		if (PC && !(PC->IsLocalController() && PC->HasAuthority()))
		{
			PC->Client_ReceiveConEvent(Ev);
		}
	}
}

void UExoConstructionSubsystem::BroadcastStructureSync(int32 StructureId)
{
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return;
	}
	if (IsAuthority())
	{
		SyncStructureActor(StructureId);
	}
	FExoConEvent Ev;
	Ev.Type = static_cast<uint8>(EExoConEventType::StructureSync);
	Ev.GridId = StructureId;
	Ev.Blob = ExoConPersist::ExportStructureJson(*S);
	EmitEvent(Ev);
}

// ============================================================================ watertight construction hooks (Stage 5.3)

void UExoConstructionSubsystem::NotifyWaterConstructionChanged(const FBox& AffectedWorldBox)
{
	if (!AffectedWorldBox.IsValid)
	{
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		return;
	}
	// RIVERS' NotifyConstructionChanged expands the box to water cells (+2 m internally), re-reads the construction
	// solids from this subsystem and marks the touched cells/regions dirty (single-block edits are cheap).
	// The extra 100 cm margin here keeps water cells straddling the block border covered.
	Water->NotifyConstructionChanged(AffectedWorldBox.ExpandBy(GConWaterNotifyMarginCm));
}

void UExoConstructionSubsystem::NotifyWaterAllStructures()
{
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		const FExoStructure* S = Pair.Value.Get();
		if (S && S->Blocks.Num() > 0)
		{
			NotifyWaterConstructionChanged(S->GetBoundsWorld());
		}
	}
}

// ============================================================================ structure mutations
TSharedPtr<FExoStructure> UExoConstructionSubsystem::CreateStructureAuthoritative(const FVector& OriginCm, const FQuat& Rotation, int32 GridKind, int32 OwnerPlayerId)
{
	TSharedPtr<FExoStructure> S = MakeShared<FExoStructure>();
	S->Id = NextStructureId++;
	S->OwnerPlayerId = OwnerPlayerId;
	S->AccessMode = 1; // public use by default, building stays owner-only until SetAccess(2)
	S->OriginCm = OriginCm;
	S->Rotation = (Rotation.SizeSquared() > 0.5) ? Rotation.GetNormalized() : FQuat::Identity;
	S->GridKind = (GridKind == 1) ? 1 : 0;
	S->Version = 1;
	S->bDirtyPower = true;
	Structures.Add(S->Id, S);
	MarkDirty();
	return S;
}

int32 UExoConstructionSubsystem::AddBlockAuthoritative(FExoStructure& S, FName DefId, const FVector& WorldLocCm, const FQuat& LocalRot, uint8 InitialProgress)
{
	ExoBlocks::EnsureInit();
	const FExoBlockDef* Def = ExoBlocks::Find(DefId);
	if (!Def)
	{
		return INDEX_NONE;
	}
	// Stage 5.8 (POWER-GEN): big-grid-only blocks (hydro_generator) cannot be added to a Small-grid structure.
	if (!ExoBlocks::IsAllowedOnGrid(*Def, S.GridKind))
	{
		return INDEX_NONE;
	}
	FIntVector Cell = FIntVector::ZeroValue;
	if (!S.WorldToCell(WorldLocCm, LocalRot, Cell))
	{
		return INDEX_NONE;
	}
	const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(Def, S.GridKind);
	if (!ExoStructureOps::IsCellFreeForBlock(S, Def, Cell, LocalRot))
	{
		return INDEX_NONE;
	}
	FExoBlockInstance Block = MakeBlockInstance(DefId, *Def, Cell, LocalRot, InitialProgress, S.Blocks.Num());
	// Stage 5.6: freshly added wheel/track blocks get the default settings for their size (single choke point for
	// placement, demo/test vehicles and other authoritative additions; persistence loads keep their saved settings).
	if (Def->VehiclePart != EExoVehiclePart::None)
	{
		ExoVeh::ApplyDefaultSettings(*Def, Block.Vehicle);
	}
	ExoStructureOps::OccupyBlock(S, Block, Def);
	S.Blocks.Add(Block);
	S.Version++;
	ExoPower::RebuildComponents(S);
	MarkDirty();
	// Stage 5.3: occupancy changed -> let the water simulation re-read the solids around the new block (a Progress 0 frame
	// is still non-solid for water, but notify anyway: harmless and keeps upgrades/future solid rules consistent).
	NotifyWaterConstructionChanged(ExoStructureOps::BlockWorldBounds(S, Block, Def));
	MarkDynamicsDirty(S.Id); // Stage 5.4: mass / CoM / buoyancy / grounding may change
	return Block.Index;
}

void UExoConstructionSubsystem::RebuildStructureGraph(int32 StructureId)
{
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return;
	}
	ExoPower::RebuildComponents(*S);
	S->Version++;
}

bool UExoConstructionSubsystem::UpgradeBlockAuthoritative(int32 StructureId, int32 BlockIndex, AExoPlayerController* By)
{
	// Stage 5.5 (Agent COMMANDS): Adventure / Spectator cannot build; Creative upgrades are free and instant.
	if (By && By->IsBlockedFromBuildingByGamemode(TEXT("UpgradeBlock")))
	{
		return false;
	}
	const bool bCreative = By && By->IsCreative();
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, By, StructureId, BlockIndex, true, GConBlockOpReachCm, TEXT("UpgradeBlock"), S, Block, Def))
	{
		return false;
	}
	if (Block->Progress >= 100)
	{
		return false;
	}
	UExoInventoryComponent* Inv = By->GetInventory();
	if (!Inv)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: UpgradeBlock rejected: no inventory (player %d)."), PlayerIdOf(By));
		return false;
	}

	const int32 OldProgress = Block->Progress;
	if (bCreative)
	{
		// Creative: one mallet hit / build request completes the block for free (no material check or consumption).
		Block->Progress = 100;
		UE_LOG(LogExoWorld, Log, TEXT("Con: UpgradeBlock creative: structure=%d block=%d '%s' progress %d->100 (free, instant; player %d)."),
			StructureId, BlockIndex, *Def->Id.ToString(), OldProgress, PlayerIdOf(By));
	}
	else
	{
		const TArray<FExoCraftIngredient>& Cost = ExoBlocks::CostFor(*Def, S->GridKind);
		const int32 HitStep = ExoStructureOps::MalletStepForProgress(Block->Progress);
		TArray<FExoCraftIngredient> StepCost;
		ExoStructureOps::GetMalletStepCost(Cost, HitStep, StepCost);
		if (!CanAfford(Inv, StepCost))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: UpgradeBlock rejected: not enough materials for hit %d on structure %d block %d '%s'."),
				HitStep, StructureId, BlockIndex, *Def->Id.ToString());
			return false;
		}
		if (!ConsumeAffordable(Inv, StepCost))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Con: UpgradeBlock cost consumption failed mid-way on structure %d block %d."), StructureId, BlockIndex);
			return false;
		}
		Block->Progress = static_cast<uint8>(FMath::Min(100, static_cast<int32>(Block->Progress) + 25));
	}
	const bool bCompleted = Block->Progress >= 100;
	S->Version++;
	MarkDirty();

	// Stage 5.3: progress changes solidity (0 -> 25 frame becomes solid, 25..75 partial, -> 100 complete):
	// notify the water simulation with the block's world bounds (computed before RebuildStructureGraph touches the graph).
	NotifyWaterConstructionChanged(ExoStructureOps::BlockWorldBounds(*S, *Block, Def));
	MarkDynamicsDirty(StructureId); // Stage 5.4: progress changes mass/buoyancy/solidity

	if (bCompleted)
	{
		RebuildStructureGraph(StructureId);
		UE_LOG(LogExoWorld, Log, TEXT("Con: UpgradeBlock complete structure=%d block=%d '%s' progress %d->100 (player %d)."),
			StructureId, BlockIndex, *Def->Id.ToString(), OldProgress, PlayerIdOf(By));
	}
	else
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: UpgradeBlock structure=%d block=%d '%s' progress %d->%d (player %d)."),
			StructureId, BlockIndex, *Def->Id.ToString(), OldProgress, static_cast<int32>(Block->Progress), PlayerIdOf(By));
	}
	BroadcastStructureSync(StructureId);
	return true;
}

bool UExoConstructionSubsystem::RemoveBlockAuthoritative(int32 StructureId, int32 BlockIndex, AExoPlayerController* By)
{
	TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	if (By)
	{
		// Stage 5.5 (Agent COMMANDS): Adventure / Spectator cannot dismantle; Creative dismantles for free without refund.
		if (By->IsBlockedFromBuildingByGamemode(TEXT("RemoveBlock")))
		{
			return false;
		}
		if (!IsStructureAccessAllowed(*S, By, true))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock rejected: access denied (structure %d, player %d)."), StructureId, PlayerIdOf(By));
			return false;
		}
		ExoBlocks::EnsureInit();
		const FExoBlockInstance& BlockRef = S->Blocks[BlockIndex];
		const FExoBlockDef* DefRef = ExoBlocks::Find(BlockRef.DefId);
		const double Dist = FVector::Dist(PlayerEyePos(By), BlockCenterWorld(*S, BlockRef, DefRef));
		if (Dist > static_cast<double>(GConBlockOpReachCm) + GConReachSlackCm)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock rejected: too far (%.0f cm) structure %d block %d."), Dist, StructureId, BlockIndex);
			return false;
		}
	}

	ExoBlocks::EnsureInit();
	const FExoBlockInstance Removed = S->Blocks[BlockIndex];
	const FExoBlockDef* RemovedDef = ExoBlocks::Find(Removed.DefId);
	// Stage 5.3: watertight hooks need the boxes BEFORE the block is detached from the structure.
	const FBox RemovedWorldBox = ExoStructureOps::BlockWorldBounds(*S, Removed, RemovedDef);
	const FBox OldStructureWorldBox = S->GetBoundsWorld();

	// ---- Stage 5.2 follow-up: material refund for player removals (RMB mallet dismantle / RemoveBlock requests).
	// Access and range rejections returned above, so a rejected removal never reaches this point. System removals
	// (By == nullptr) get no refund. Refund = materials actually invested so far (placement frame + hits applied);
	// at Progress 100 this is the full block cost. Items that do not fit in the inventory drop as a pickup at the feet.
	TArray<FExoCraftIngredient> Refund;
	if (By && By->IsCreative())
	{
		// Stage 5.5 (Agent COMMANDS): Creative builds for free, so dismantling refunds nothing (no material duplication).
		UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock creative: structure=%d block=%d '%s' progress=%d -> no refund (creative dismantle is free; player %d)."),
			StructureId, BlockIndex, *Removed.DefId.ToString(), static_cast<int32>(Removed.Progress), PlayerIdOf(By));
	}
	else if (By && By->GetInventory() && RemovedDef)
	{
		ExoBase::ComputeInvestedMaterials(ExoBlocks::CostFor(*RemovedDef, S->GridKind), static_cast<int32>(Removed.Progress), Refund);
		for (const FExoCraftIngredient& Entry : Refund)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock refund structure=%d block=%d '%s' progress=%d -> %s x%d"),
				StructureId, BlockIndex, *Removed.DefId.ToString(), static_cast<int32>(Removed.Progress), *Entry.ItemId.ToString(), Entry.Count);
		}
		TArray<FExoCraftIngredient> RefundOverflow;
		const int32 RefundLeftover = ExoBase::GrantRemoveRefund(By->GetInventory(), Refund, &RefundOverflow);
		if (RefundLeftover > 0)
		{
			UWorld* RefundWorld = GetWorld();
			APawn* RefundPawn = By->GetPawn();
			for (const FExoCraftIngredient& Entry : RefundOverflow)
			{
				if (Entry.Count <= 0 || Entry.ItemId.IsNone())
				{
					continue;
				}
				if (RefundWorld && RefundPawn)
				{
					// Inventory full: drop the remaining refund in front of the player (same fallback as the inventory's overflow drop).
					FVector Forward = RefundPawn->GetActorForwardVector().GetSafeNormal2D();
					if (Forward.IsNearlyZero())
					{
						Forward = FVector::ForwardVector;
					}
					const FVector Origin = RefundPawn->GetActorLocation() + Forward * 70.0 + FVector(0.0, 0.0, -40.0);
					const FVector Velocity = Forward * 240.0 + FVector(0.0, 0.0, 200.0);
					AExoItemPickupActor* Pickup = RefundWorld->SpawnActor<AExoItemPickupActor>(AExoItemPickupActor::StaticClass(), FTransform(FRotator::ZeroRotator, Origin));
					if (Pickup)
					{
						Pickup->InitPickupServer(Entry.ItemId, Entry.Count, Velocity);
						UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock refund overflow structure=%d '%s' x%d dropped as a pickup at the player's feet (inventory full)."),
							StructureId, *Entry.ItemId.ToString(), Entry.Count);
					}
					else
					{
						UE_LOG(LogExoWorld, Warning, TEXT("Con: RemoveBlock refund overflow structure=%d '%s' x%d could not be dropped (pickup spawn failed)."),
							StructureId, *Entry.ItemId.ToString(), Entry.Count);
					}
				}
				else
				{
					UE_LOG(LogExoWorld, Warning, TEXT("Con: RemoveBlock refund overflow structure=%d '%s' x%d lost (no world / pawn to drop it)."),
						StructureId, *Entry.ItemId.ToString(), Entry.Count);
				}
			}
		}
	}

	// Remove the block, reindex the remaining blocks (Blocks[i].Index = i) and rebuild the occupancy from their
	// visual footprints (handles rotated multi-cell footprints and overlapping old-save layouts; no stale CellToBlock).
	S->Blocks.RemoveAt(BlockIndex);
	ExoStructureOps::RebuildOccupancy(*S);
	MarkDirty();

	// ---- last block: the structure disappears
	if (S->Blocks.Num() == 0)
	{
		const int32 Sid = S->Id;
		Structures.Remove(Sid);
		DestroyStructureActor(Sid);
		SyncedActorVersions.Remove(Sid);
		FExoConEvent Ev;
		Ev.Type = static_cast<uint8>(EExoConEventType::StructureRemoved);
		Ev.GridId = Sid;
		EmitEvent(Ev);
		// Stage 5.3: the whole structure disappeared -> the water simulation must re-read its old footprint.
		NotifyWaterConstructionChanged(OldStructureWorldBox);
		UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock structure=%d block=%d '%s' -> last block removed, structure destroyed."),
			Sid, BlockIndex, *Removed.DefId.ToString());
		return true;
	}

	// ---- split into face-connected components (any stage connects)
	const TArray<TArray<int32>> Comps = ExoStructureOps::SplitDisconnected(*S);
	if (Comps.Num() <= 1)
	{
		S->Version++;
		ExoPower::RebuildComponents(*S);
		UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock structure=%d block=%d '%s' cell=(%d,%d,%d) removed, %d blocks remain."),
			StructureId, BlockIndex, *Removed.DefId.ToString(), Removed.Cell.X, Removed.Cell.Y, Removed.Cell.Z, S->Blocks.Num());
		BroadcastStructureSync(StructureId);
		// Stage 5.3: the removed block's footprint opened up for water.
		NotifyWaterConstructionChanged(RemovedWorldBox);
		MarkDynamicsDirty(StructureId); // Stage 5.4: mass / CoM / buoyancy / grounding changed
		return true;
	}

	// ---- multiple components: first component (contains the lowest block index) keeps the structure id
	const TArray<FExoBlockInstance> AllBlocks = S->Blocks;
	S->Blocks.Reset();
	for (const int32 SrcIdx : Comps[0])
	{
		if (AllBlocks.IsValidIndex(SrcIdx))
		{
			S->Blocks.Add(AllBlocks[SrcIdx]);
			S->Blocks.Last().Index = S->Blocks.Num() - 1;
		}
	}
	ExoStructureOps::RebuildOccupancy(*S);
	S->Version++;
	ExoPower::RebuildComponents(*S);

	UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock SPLIT structure=%d after removing block=%d '%s' (%d blocks) -> %d components."),
		StructureId, BlockIndex, *Removed.DefId.ToString(), AllBlocks.Num(), Comps.Num());

	TArray<int32> NewIds;
	for (int32 c = 1; c < Comps.Num(); ++c)
	{
		TSharedPtr<FExoStructure> NewS = MakeShared<FExoStructure>();
		NewS->Id = NextStructureId++;
		NewS->OwnerPlayerId = S->OwnerPlayerId;
		NewS->AccessMode = S->AccessMode;
		NewS->OriginCm = S->OriginCm;
		NewS->Rotation = S->Rotation;
		NewS->GridKind = S->GridKind;
		// Stage 5.2: split components inherit the respawn point + per-player permissions of the original structure.
		NewS->bHasRespawnPoint = S->bHasRespawnPoint;
		NewS->RespawnLocationCm = S->RespawnLocationCm;
		NewS->AllowedUsePlayers = S->AllowedUsePlayers;
		NewS->AllowedBuildPlayers = S->AllowedBuildPlayers;
		NewS->Version = 1;
		NewS->bDirtyPower = true;
		for (const int32 SrcIdx : Comps[c])
		{
			if (AllBlocks.IsValidIndex(SrcIdx))
			{
				NewS->Blocks.Add(AllBlocks[SrcIdx]);
				NewS->Blocks.Last().Index = NewS->Blocks.Num() - 1;
			}
		}
		ExoStructureOps::RebuildOccupancy(*NewS);
		ExoPower::RebuildComponents(*NewS);
		const int32 NewId = NewS->Id;
		Structures.Add(NewId, NewS);
		SyncedActorVersions.Remove(NewId);
		NewIds.Add(NewId);
		BroadcastStructureSync(NewId);
		MarkDynamicsDirty(NewId); // Stage 5.4
	}
	BroadcastStructureSync(StructureId);
	MarkDynamicsDirty(StructureId); // Stage 5.4
	// Stage 5.3: split components + kept component (ids changed, same solids) and the removed block are re-read by water.
	NotifyWaterConstructionChanged(RemovedWorldBox);
	NotifyWaterConstructionChanged(S->GetBoundsWorld());
	for (const int32 NewId : NewIds)
	{
		if (const TSharedPtr<FExoStructure> NewS = FindStructure(NewId))
		{
			NotifyWaterConstructionChanged(NewS->GetBoundsWorld());
		}
	}
	UE_LOG(LogExoWorld, Log, TEXT("Con: RemoveBlock split kept structure=%d (%d blocks), new structures=%s."),
		StructureId, S->Blocks.Num(), *FString::JoinBy(NewIds, TEXT(","), [](int32 Id) { return FString::FromInt(Id); }));
	return true;
}

bool UExoConstructionSubsystem::HandlePlaceBlock(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	// Stage 5.5 (Agent COMMANDS): Adventure / Spectator cannot build; Creative places blocks for free and complete.
	if (PC->IsBlockedFromBuildingByGamemode(TEXT("PlaceBlock")))
	{
		return false;
	}
	const bool bCreative = PC->IsCreative();
	const FExoBlockDef* Def = ExoBlocks::Find(Req.Key);
	if (!Def)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: unknown block '%s'."), *Req.Key.ToString());
		return false;
	}
	// Stage 5.6/5.8: wheels/tracks are mounted on a side face of a structural block — they can never be the first block
	// of a new structure.
	if (Req.C == 0 && Def->VehiclePart != EExoVehiclePart::None)
	{
		UE_LOG(LogExoWorld, Log, TEXT("VehPlace: rejected (no side mount block / not upright / vehicle part cannot be the first block) '%s'."), *Def->Id.ToString());
		return false;
	}
	UExoInventoryComponent* Inv = PC->GetInventory();
	if (!Inv)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: no inventory."));
		return false;
	}
	const FVector Eye = PlayerEyePos(PC);
	const FVector Loc = Req.Loc;
	const FQuat RotQ = Req.Rot.Quaternion().GetNormalized();
	if (Loc.ContainsNaN() || !FMath::IsFinite(Req.Rot.Pitch) || !FMath::IsFinite(Req.Rot.Yaw) || !FMath::IsFinite(Req.Rot.Roll)
		|| RotQ.ContainsNaN() || FMath::Abs(RotQ.SizeSquared() - 1.0) > 1e-2)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: non-finite transform."));
		return false;
	}

	// ================================================================ create a new structure
	if (Req.C == 0)
	{
		const int32 GridKind = (Req.A == 1) ? 1 : 0;
		// Stage 5.8 (POWER-GEN): big-grid-only blocks (hydro_generator) are rejected on the Small (0.25 m) grid.
		if (!ExoBlocks::IsAllowedOnGrid(*Def, GridKind))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: '%s' is only placeable on the Big (1 m) grid (requested grid %d)."), *Def->Id.ToString(), GridKind);
			return false;
		}
		const int32 Align = FMath::Clamp(Req.B, 0, 3);
		const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(Def, GridKind);
		const double Cell = static_cast<double>(ExoGrid::CellCm(GridKind));
		FVector Origin = Loc;
		if (Align == static_cast<int32>(EExoBuildAlign::World))
		{
			// World alignment is the one mode fully derivable server-side without the surface normal: re-snap the origin.
			const ExoGrid::FBasis Basis = ExoGrid::ComputeFirstBasis(Loc, FVector::UpVector, FQuat::Identity, EExoBuildAlign::World, GridKind);
			Origin = Basis.OriginCm;
		}
		const FVector NewCenter = Origin + RotQ.RotateVector(FVector(SizeCells.X, SizeCells.Y, SizeCells.Z) * (Cell * 0.5));
		const double CenterDist = FVector::Dist(Eye, NewCenter);
		if (CenterDist > static_cast<double>(GConBlockOpReachCm) + SizeCells.Size() * Cell * 0.5 + GConReachSlackCm)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: new structure too far (%.0f cm)."), CenterDist);
			return false;
		}
		if (IsLocationProtectedFor(PC, NewCenter))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: location protected by another player's base at (%.0f,%.0f,%.0f) (player %d)."),
				NewCenter.X, NewCenter.Y, NewCenter.Z, PlayerIdOf(PC));
			return false;
		}
		const FBox BlockBox = MakeWorldBlockBox(Origin, RotQ, SizeCells, Cell);
		if (!ExoStructureOps::IsWorldBoxFreeOfStructures(Structures, BlockBox, 0, 1.0f))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: new structure overlaps an existing structure at (%.0f,%.0f,%.0f)."), Origin.X, Origin.Y, Origin.Z);
			return false;
		}
		const TArray<FExoCraftIngredient>& Cost = ExoBlocks::CostFor(*Def, GridKind);
		const int32 FrameIdx = ExoStructureOps::FrameIngredientIndex(Cost);
		TArray<FExoCraftIngredient> FrameCost;
		if (FrameIdx != INDEX_NONE)
		{
			FrameCost.Add(MakeIngredient(Cost[FrameIdx].ItemId, 1));
			if (!bCreative && !CanAfford(Inv, FrameCost))
			{
				UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: not enough frame material (%s) for '%s'."), *Cost[FrameIdx].ItemId.ToString(), *Def->Id.ToString());
				return false;
			}
		}
		if (!bCreative && !ConsumeAffordable(Inv, FrameCost))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Con: PlaceBlock frame cost consumption failed for '%s'."), *Def->Id.ToString());
			return false;
		}
		const TSharedPtr<FExoStructure> S = CreateStructureAuthoritative(Origin, RotQ, GridKind, PlayerIdOf(PC));
		if (!S.IsValid())
		{
			return false;
		}
		// Stage 5.5 (Agent COMMANDS): Creative places a finished block (Progress 100) in one request, no frame cost.
		FExoBlockInstance Block = MakeBlockInstance(Def->Id, *Def, FIntVector::ZeroValue, FQuat::Identity, bCreative ? 100 : 0, 0);
		ExoStructureOps::OccupyBlock(*S, Block, Def);
		S->Blocks.Add(Block);
		S->Version++;
		ExoPower::RebuildComponents(*S);
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock created structure=%d '%s' grid=%d align=%d owner=%d at (%.0f,%.0f,%.0f) rot=(P%.0f,Y%.0f,R%.0f) frameCost=%d."),
			S->Id, *Def->Id.ToString(), GridKind, Align, S->OwnerPlayerId, Origin.X, Origin.Y, Origin.Z, Req.Rot.Pitch, Req.Rot.Yaw, Req.Rot.Roll, bCreative ? 0 : FrameCost.Num());
		if (bCreative)
		{
			// A complete block (Progress 100) needs the functional/power graph rebuilt the same way UpgradeBlock completion does.
			RebuildStructureGraph(S->Id);
			UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock creative: structure=%d '%s' block=0 progress=100 (free, instant, no frame cost consumed; player %d)."),
				S->Id, *Def->Id.ToString(), PlayerIdOf(PC));
		}
		MarkDirty();
		// Stage 5.3: new solid candidate in the world -> water re-reads the block box (MergeAdjacentStructures also notifies
		// the final structure bounds, covering any structures merged into it).
		NotifyWaterConstructionChanged(ExoStructureOps::BlockWorldBounds(*S, Block, Def));
		MarkDynamicsDirty(S->Id); // Stage 5.4
		MergeAdjacentStructures(S->Id);
		return true;
	}

	// ================================================================ add a block to an existing structure
	TSharedPtr<FExoStructure> S = FindStructure(Req.C);
	if (!S.IsValid())
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: structure %d not found."), Req.C);
		return false;
	}
	if (!IsStructureAccessAllowed(*S, PC, true))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: access denied (structure %d, player %d)."), Req.C, PlayerIdOf(PC));
		return false;
	}
	const int32 GridKind = S->GridKind;
	// Stage 5.8 (POWER-GEN): big-grid-only blocks (hydro_generator) are rejected on Small-grid structures.
	if (!ExoBlocks::IsAllowedOnGrid(*Def, GridKind))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: '%s' is only placeable on the Big (1 m) grid (structure %d grid %d)."), *Def->Id.ToString(), S->Id, GridKind);
		return false;
	}
	const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(Def, GridKind);
	const FIntVector Cell(Req.D, Req.E, Req.F);
	const FQuat LocalRot = (S->Rotation.Inverse() * RotQ).GetNormalized();
	// Stage 5.8 STRUCT-CONNECT: validate the block's real occupied cells (visual footprint for quarter-turn rotations;
	// identical to the base footprint for unrotated blocks / arbitrary tilt).
	const ExoStructureOps::FExoBlockFootprint PlacementFootprint = ExoStructureOps::BlockFootprintForPlacement(Def, GridKind, Cell, LocalRot);
	if (!S->IsCellFree(PlacementFootprint.MinCell, PlacementFootprint.SizeCells))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: cell (%d,%d,%d) occupied on structure %d."), Cell.X, Cell.Y, Cell.Z, S->Id);
		return false;
	}
	if (Def->VehiclePart != EExoVehiclePart::None)
	{
		// Stage 5.8 side-mount rule: the wheel/track must be upright (local pitch/roll ~ 0, yaw multiple of 90 deg is fine) and
		// its footprint must touch the side of an existing non-vehicle structure block: at least one footprint cell has an
		// occupied horizontal neighbour (+/-X, +/-Y) at the same Z level (free footprint already checked above).
		const FQuat LocalRotV = (S->Rotation.Inverse() * RotQ).GetNormalized();
		const FRotator LR(LocalRotV);
		const float YawMod = FMath::Abs(FMath::Fmod(FMath::Abs(LR.Yaw), 90.0f));
		const bool bUpright = FMath::Abs(LR.Pitch) <= 1.5f && FMath::Abs(LR.Roll) <= 1.5f && (YawMod <= 1.5f || YawMod >= 88.5f);
		bool bMounted = false;
		if (bUpright)
		{
			// Stage 5.9: side mounting is cell-exact but wheels/tracks may sit centred on or one cell below the aimed block
			// (tracks: below the aimed block bottom; 3x3/5x5 wheels: centred one/two cells lower), so the mount test accepts a
			// non-vehicle block in the 26-cell neighbourhood of any footprint cell (face, edge or corner contact).
			static const FIntVector SideOffsets[4] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0) };
			// Stage 5.9.4: iterate the block's real (rotated) footprint cells, not the unrotated base box: a yawed track's occupied
			// cells sit around the centre-pivoted footprint (MakeBlockFootprint inverse of the mount cell).
			const FIntVector FootMin = PlacementFootprint.MinCell;
			const FIntVector FootSize = PlacementFootprint.SizeCells;
			for (int32 dz = 0; dz < FootSize.Z && !bMounted; ++dz)
			{
				for (int32 dy = 0; dy < FootSize.Y && !bMounted; ++dy)
				{
					for (int32 dx = 0; dx < FootSize.X && !bMounted; ++dx)
					{
						const FIntVector CellP(FootMin.X + dx, FootMin.Y + dy, FootMin.Z + dz);
						for (int32 k = 0; k < 16 && !bMounted; ++k)
						{
							// 4 horizontal neighbours x 3 vertical layers (below / same / above) + directly above & below
							const FIntVector Off = (k < 12) ? (SideOffsets[k % 4] + FIntVector(0, 0, k / 4 - 1)) : FIntVector(0, 0, (k == 12) ? 1 : -1);
							const int32 NIdx = S->FindBlockAtCell(CellP + Off);
							if (NIdx != INDEX_NONE && S->Blocks.IsValidIndex(NIdx))
							{
								const FExoBlockDef* NDef = ExoBlocks::Find(S->Blocks[NIdx].DefId);
								if (!NDef || NDef->VehiclePart == EExoVehiclePart::None)
								{
									bMounted = true;
									break;
								}
							}
						}
					}
				}
			}
		}
		if (!bUpright || !bMounted)
		{
			UE_LOG(LogExoWorld, Log, TEXT("VehPlace: rejected (no side attachment to a structure block / not upright) structure=%d block='%s' cell=(%d,%d,%d) upright=%d mounted=%d."),
				S->Id, *Def->Id.ToString(), Cell.X, Cell.Y, Cell.Z, bUpright ? 1 : 0, bMounted ? 1 : 0);
			return false;
		}
	}
	const double CellCm = static_cast<double>(ExoGrid::CellCm(GridKind));
	const FVector HalfSizeCm = FVector(SizeCells.X, SizeCells.Y, SizeCells.Z) * (CellCm * 0.5);
	const bool bCentrePivot = Def->VehiclePart != EExoVehiclePart::None;
	const FVector Center = S->OriginCm + S->Rotation.RotateVector(S->CellToLocalCm(Cell) + (bCentrePivot ? HalfSizeCm : LocalRot.RotateVector(HalfSizeCm)));
	const double CenterDist = FVector::Dist(Eye, Center);
	if (CenterDist > static_cast<double>(GConBlockOpReachCm) + SizeCells.Size() * CellCm * 0.5 + GConReachSlackCm)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: too far (%.0f cm) for cell (%d,%d,%d) on structure %d."), CenterDist, Cell.X, Cell.Y, Cell.Z, S->Id);
		return false;
	}
	if (IsLocationProtectedFor(PC, Center))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: location protected by another player's base for cell (%d,%d,%d) on structure %d at (%.0f,%.0f,%.0f) (player %d)."),
			Cell.X, Cell.Y, Cell.Z, S->Id, Center.X, Center.Y, Center.Z, PlayerIdOf(PC));
		return false;
	}
	const TArray<FExoCraftIngredient>& Cost = ExoBlocks::CostFor(*Def, GridKind);
	const int32 FrameIdx = ExoStructureOps::FrameIngredientIndex(Cost);
	TArray<FExoCraftIngredient> FrameCost;
	if (FrameIdx != INDEX_NONE)
	{
		FrameCost.Add(MakeIngredient(Cost[FrameIdx].ItemId, 1));
		if (!bCreative && !CanAfford(Inv, FrameCost))
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock rejected: not enough frame material (%s) for '%s'."), *Cost[FrameIdx].ItemId.ToString(), *Def->Id.ToString());
			return false;
		}
	}
	if (!bCreative && !ConsumeAffordable(Inv, FrameCost))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("Con: PlaceBlock frame cost consumption failed for '%s'."), *Def->Id.ToString());
		return false;
	}
	// Stage 5.5 (Agent COMMANDS): Creative places a finished block (Progress 100) in one request, no frame cost.
	FExoBlockInstance Block = MakeBlockInstance(Def->Id, *Def, Cell, LocalRot, bCreative ? 100 : 0, S->Blocks.Num());
	if (Def->VehiclePart != EExoVehiclePart::None)
	{
		ExoVeh::ApplyDefaultSettings(*Def, Block.Vehicle); // Stage 5.6: default wheel/track settings for the block size
	}
	ExoStructureOps::OccupyBlock(*S, Block, Def);
	S->Blocks.Add(Block);
	S->Version++;
	UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock structure=%d + '%s' block=%d cell=(%d,%d,%d) blocks=%d (player %d)."),
		S->Id, *Def->Id.ToString(), Block.Index, Cell.X, Cell.Y, Cell.Z, S->Blocks.Num(), PlayerIdOf(PC));
	if (bCreative)
	{
		RebuildStructureGraph(S->Id);
		UE_LOG(LogExoWorld, Log, TEXT("Con: PlaceBlock creative: structure=%d '%s' block=%d progress=100 (free, instant, no frame cost consumed; player %d)."),
			S->Id, *Def->Id.ToString(), Block.Index, PlayerIdOf(PC));
	}
	MarkDirty();
	// Stage 5.3: watertight hook for the newly added block (then the merged structure bounds).
	NotifyWaterConstructionChanged(ExoStructureOps::BlockWorldBounds(*S, Block, Def));
	MarkDynamicsDirty(S->Id); // Stage 5.4
	MergeAdjacentStructures(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleUpgradeBlock(AExoPlayerController* PC, const FExoConRequest& Req)
{
	return UpgradeBlockAuthoritative(Req.A, Req.B, PC);
}

bool UExoConstructionSubsystem::HandleRemoveBlock(AExoPlayerController* PC, const FExoConRequest& Req)
{
	const bool bRemoved = RemoveBlockAuthoritative(Req.A, Req.B, PC);
	if (bRemoved)
	{
		// Stage 5.4: a seated player whose seat block/structure disappeared stands up automatically.
		ValidateSeatedPlayers();
	}
	return bRemoved;
}

bool UExoConstructionSubsystem::HandleToggleBlock(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("ToggleBlock"), S, Block, Def))
	{
		return false;
	}
	Block->bEnabled = !Block->bEnabled;
	if (!Block->bEnabled)
	{
		Block->bRequestPower = false;
	}
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: ToggleBlock structure=%d block=%d '%s' enabled=%d (player %d)."),
		S->Id, Req.B, *Def->Id.ToString(), Block->bEnabled ? 1 : 0, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleSetBatteryMode(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("SetBatteryMode"), S, Block, Def))
	{
		return false;
	}
	if (!Def->bStoresPower)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetBatteryMode rejected: block %d '%s' is not a battery."), Req.B, *Def->Id.ToString());
		return false;
	}
	const int32 Mode = FMath::Clamp(Req.C, 0, 2);
	Block->BatteryMode = static_cast<EExoBatteryMode>(Mode);
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: SetBatteryMode structure=%d block=%d mode=%d (player %d)."), S->Id, Req.B, Mode, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleSetFilter(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("SetFilter"), S, Block, Def))
	{
		return false;
	}
	if (!Def->bStoresItems)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetFilter rejected: block %d '%s' has no storage filter."), Req.B, *Def->Id.ToString());
		return false;
	}
	// EExoItemFilter: All=0, Ores=1, Ingots=2, Components=3, Tools=4, Misc=5.
	const int32 Filter = FMath::Clamp(Req.C, 0, static_cast<int32>(EExoItemFilter::Misc));
	Block->Filter = static_cast<EExoItemFilter>(Filter);
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: SetFilter structure=%d block=%d filter=%d (player %d)."), S->Id, Req.B, Filter, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleQueueRecipe(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("QueueRecipe"), S, Block, Def))
	{
		return false;
	}
	// Stage 5.2: regular assembler + advanced assembler (the advanced machine also accepts the rare recipes).
	if (Def->Family != EExoBlockFamily::Assembler && Def->Family != EExoBlockFamily::AssemblerAdvanced)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: QueueRecipe rejected: block %d '%s' is not an assembler."), Req.B, *Def->Id.ToString());
		return false;
	}
	const FExoMachineRecipe* Recipe = ExoIndustry::FindRecipe(Req.Key);
	if (!Recipe || !ExoIndustry::IsAssemblerRecipe(*Recipe) || !ExoIndustry::RecipeAllowedForBlock(*Def, *Recipe))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: QueueRecipe rejected: recipe '%s' is not available in '%s'."), *Req.Key.ToString(), *Def->Id.ToString());
		return false;
	}
	const int32 Count = FMath::Clamp(Req.C <= 0 ? 1 : Req.C, 1, GConMaxQueueItemCount);
	FExoQueueItem* Existing = Block->Queue.FindByPredicate([&Req](const FExoQueueItem& Q) { return Q.RecipeId == Req.Key; });
	if (Existing)
	{
		Existing->Count = FMath::Clamp(Existing->Count + Count, 1, GConMaxQueueItemCount);
	}
	else
	{
		if (Block->Queue.Num() >= GConMaxQueueEntries)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: QueueRecipe rejected: queue full (%d entries) on structure %d block %d."), Block->Queue.Num(), S->Id, Req.B);
			return false;
		}
		FExoQueueItem& NewItem = Block->Queue.AddDefaulted_GetRef();
		NewItem.RecipeId = Req.Key;
		NewItem.Count = Count;
	}
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: QueueRecipe structure=%d block=%d recipe='%s' +%d queueEntries=%d (player %d)."),
		S->Id, Req.B, *Req.Key.ToString(), Count, Block->Queue.Num(), PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleCancelQueue(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("CancelQueue"), S, Block, Def))
	{
		return false;
	}
	if (Req.C < 0)
	{
		Block->Queue.Reset();
	}
	else if (Block->Queue.IsValidIndex(Req.C))
	{
		Block->Queue.RemoveAt(Req.C);
	}
	else
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: CancelQueue rejected: bad queue index %d."), Req.C);
		return false;
	}
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: CancelQueue structure=%d block=%d index=%d queueEntries=%d (player %d)."), S->Id, Req.B, Req.C, Block->Queue.Num(), PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandlePrioritizeQueue(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("PrioritizeQueue"), S, Block, Def))
	{
		return false;
	}
	if (!Block->Queue.IsValidIndex(Req.C))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: PrioritizeQueue rejected: bad queue index %d."), Req.C);
		return false;
	}
	const int32 NewIndex = FMath::Clamp(Req.C + (Req.D > 0 ? 1 : -1), 0, Block->Queue.Num() - 1);
	if (NewIndex != Req.C)
	{
		Block->Queue.Swap(Req.C, NewIndex);
		MarkDirty();
	}
	UE_LOG(LogExoWorld, Log, TEXT("Con: PrioritizeQueue structure=%d block=%d index=%d->%d (player %d)."), S->Id, Req.B, Req.C, NewIndex, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleMoveItem(AExoPlayerController* PC, const FExoConRequest& Req)
{
	TSharedPtr<FExoStructure> S;
	FExoBlockInstance* Block = nullptr;
	const FExoBlockDef* Def = nullptr;
	if (!ValidateBlockOp(*this, PC, Req.A, Req.B, false, GConControlReachCm, TEXT("MoveItem"), S, Block, Def))
	{
		return false;
	}
	UExoInventoryComponent* Inv = PC->GetInventory();
	if (!Inv)
	{
		return false;
	}
	// C=fromInv (0 block input/container, 1 block output, 2 player), D=fromSlot, E=toInv, F=toSlot, G=count (<=0 whole stack)
	const int32 FromInv = Req.C;
	const int32 FromSlot = Req.D;
	const int32 ToInv = Req.E;
	const int32 ToSlot = Req.F;
	if (FromInv < 0 || FromInv > 2 || ToInv < 0 || ToInv > 2 || FromInv == ToInv)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItem rejected: invalid inventory pair %d -> %d."), FromInv, ToInv);
		return false;
	}
	if ((FromInv == 2 && ToInv == 2))
	{
		return false;
	}
	auto ResolveArray = [Block](int32 InvKind) -> TArray<FExoItemStack>*
	{
		if (InvKind == 0)
		{
			return &Block->InputItems;
		}
		if (InvKind == 1)
		{
			return &Block->OutputItems;
		}
		return nullptr;
	};
	TArray<FExoItemStack>* FromArr = ResolveArray(FromInv);
	TArray<FExoItemStack>* ToArr = ResolveArray(ToInv);
	if ((FromInv != 2 && (!FromArr || !FromArr->IsValidIndex(FromSlot)))
		|| (ToInv != 2 && (!ToArr || !ToArr->IsValidIndex(ToSlot)))
		|| (FromInv == 2 && !Inv->GetSlots().IsValidIndex(FromSlot))
		|| (ToInv == 2 && !Inv->GetSlots().IsValidIndex(ToSlot)))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItem rejected: bad slot (from %d:%d, to %d:%d)."), FromInv, FromSlot, ToInv, ToSlot);
		return false;
	}
	if (FromArr == ToArr && FromArr != nullptr)
	{
		return false;
	}

	// ---- atomic remove from source
	FExoItemStack Taken;
	if (FromInv == 2)
	{
		const FExoItemStack SrcPreview = Inv->GetSlot(FromSlot);
		if (SrcPreview.IsEmpty())
		{
			return false;
		}
		const int32 Want = Req.G <= 0 ? SrcPreview.Count : FMath::Min(Req.G, SrcPreview.Count);
		if (Want <= 0 || !Inv->ServerTakeFromSlot(FromSlot, Want, Taken) || Taken.IsEmpty())
		{
			return false;
		}
	}
	else
	{
		FExoItemStack& Src = (*FromArr)[FromSlot];
		if (Src.IsEmpty())
		{
			return false;
		}
		const int32 Want = Req.G <= 0 ? Src.Count : FMath::Min(Req.G, Src.Count);
		if (Want <= 0)
		{
			return false;
		}
		Taken.ItemId = Src.ItemId;
		Taken.Count = Want;
		Src.Count -= Want;
		if (Src.Count <= 0)
		{
			Src.Clear();
		}
	}

	// ---- add to destination; leftover goes back to the source (atomic, never duplicates)
	const int32 MovedTotal = Taken.Count;
	int32 Leftover = 0;
	if (ToInv == 2)
	{
		Leftover = Inv->ServerPutToSlot(ToSlot, Taken);
	}
	else
	{
		FExoItemStack& Dst = (*ToArr)[ToSlot];
		if (Dst.IsEmpty())
		{
			Dst = Taken;
			Leftover = 0;
		}
		else if (Dst.ItemId == Taken.ItemId)
		{
			const FExoItemDef* ItemDef = ExoItems::Find(Taken.ItemId);
			const int32 MaxStack = FMath::Max(1, ItemDef ? ItemDef->MaxStack : 99);
			const int32 Move = FMath::Clamp(MaxStack - Dst.Count, 0, Taken.Count);
			Dst.Count += Move;
			Leftover = Taken.Count - Move;
		}
		else
		{
			Leftover = Taken.Count;
		}
	}
	if (Leftover > 0)
	{
		FExoItemStack Back;
		Back.ItemId = Taken.ItemId;
		Back.Count = Leftover;
		if (FromInv == 2)
		{
			int32 Rest = Inv->ServerPutToSlot(FromSlot, Back);
			if (Rest > 0)
			{
				Back.Count = Rest;
				Inv->ServerPutToAnySlot(Back);
			}
		}
		else
		{
			FExoItemStack& Src = (*FromArr)[FromSlot];
			if (Src.IsEmpty())
			{
				Src = Back;
			}
			else if (Src.ItemId == Back.ItemId)
			{
				Src.Count += Back.Count;
			}
			else
			{
				AddStackToArray(*FromArr, Back);
			}
		}
	}
	if (FromInv == 2 || ToInv == 2)
	{
		Inv->NotifyInventoryChanged();
	}
	const int32 Moved = MovedTotal - Leftover;
	if (Moved > 0)
	{
		MarkDirty();
		MarkDynamicsDirty(S->Id); // Stage 5.4: inventory mass changed -> structure weight/CoM changed
	}
	UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItem structure=%d block=%d %d:%d -> %d:%d '%s' moved=%d leftover=%d (player %d)."),
		S->Id, Req.B, FromInv, FromSlot, ToInv, ToSlot, *Taken.ItemId.ToString(), Moved, Leftover, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return Moved > 0;
}

bool UExoConstructionSubsystem::HandleSetAccess(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		return false;
	}
	const int32 Pid = PlayerIdOf(PC);
	const bool bOwner = (S->OwnerPlayerId == Pid) || (IsNoPlayerStateHost(PC) && S->OwnerPlayerId == 0);
	if (!bOwner)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetAccess rejected: player %d is not the owner of structure %d (owner %d)."), Pid, S->Id, S->OwnerPlayerId);
		return false;
	}
	const uint8 Mode = static_cast<uint8>(FMath::Clamp(Req.C, 0, 2));
	if (S->AccessMode != Mode)
	{
		S->AccessMode = Mode;
		MarkDirty();
	}
	UE_LOG(LogExoWorld, Log, TEXT("Con: SetAccess structure=%d access=%d (player %d)."), S->Id, static_cast<int32>(Mode), Pid);
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleClaimStructure(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		return false;
	}
	const int32 Pid = PlayerIdOf(PC);
	const bool bOwner = (S->OwnerPlayerId == Pid);
	const bool bUnowned = (S->OwnerPlayerId == 0);
	const bool bOwnerOffline = !bOwner && !bUnowned && !IsPlayerIdOnline(GetWorld(), S->OwnerPlayerId);
	if (!bOwner && !bUnowned && !bOwnerOffline)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: ClaimStructure rejected: structure %d is owned by online player %d (requester %d)."), S->Id, S->OwnerPlayerId, Pid);
		return false;
	}
	if (!bOwner)
	{
		const int32 OldOwner = S->OwnerPlayerId;
		S->OwnerPlayerId = Pid;
		MarkDirty();
		UE_LOG(LogExoWorld, Log, TEXT("Con: ClaimStructure structure=%d owner %d -> %d."), S->Id, OldOwner, Pid);
	}
	BroadcastStructureSync(S->Id);
	return true;
}

// ============================================================================ Stage 5.2 handlers (permissions / respawn / base panel requests)

bool UExoConstructionSubsystem::HandleSetPlayerAccess(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetPlayerAccess rejected: structure %d not found."), Req.A);
		return false;
	}
	const int32 Pid = PlayerIdOf(PC);
	const bool bOwner = (S->OwnerPlayerId == Pid) || (IsNoPlayerStateHost(PC) && S->OwnerPlayerId == 0);
	if (!bOwner)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetPlayerAccess rejected: player %d is not the owner of structure %d (owner %d)."), Pid, S->Id, S->OwnerPlayerId);
		return false;
	}
	const bool bAllow = Req.D != 0;
	if (!ExoBase::ApplySetPlayerAccess(*S, Req.B, Req.C, bAllow))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetPlayerAccess rejected: invalid target=%d flags=%d allow=%d (structure %d, requester %d)."),
			Req.B, Req.C, Req.D, S->Id, Pid);
		return false;
	}
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: SetPlayerAccess structure=%d target=%d flags=%d allow=%d -> use=[%s] build=[%s] (owner %d)."),
		S->Id, Req.B, Req.C, Req.D,
		*FString::JoinBy(S->AllowedUsePlayers, TEXT(","), [](int32 Id) { return FString::FromInt(Id); }),
		*FString::JoinBy(S->AllowedBuildPlayers, TEXT(","), [](int32 Id) { return FString::FromInt(Id); }), Pid);
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleSetRespawnPoint(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetRespawnPoint rejected: structure %d not found."), Req.A);
		return false;
	}
	if (!CanUseStructure(*S, PC))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetRespawnPoint rejected: use access denied (structure %d, player %d, owner %d)."), S->Id, PlayerIdOf(PC), S->OwnerPlayerId);
		return false;
	}
	const UWorld* World = GetWorld();
	const UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	const bool bAdd = Req.B != 0;
	if (!ExoBase::ApplySetRespawnPoint(*S, bAdd, Chunks))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SetRespawnPoint rejected: could not compute a finite location (structure %d, add=%d)."), S->Id, bAdd ? 1 : 0);
		return false;
	}
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: SetRespawnPoint structure=%d %s respawn=(%.1f, %.1f, %.1f) (player %d)."),
		S->Id, bAdd ? TEXT("added") : TEXT("removed"), S->RespawnLocationCm.X, S->RespawnLocationCm.Y, S->RespawnLocationCm.Z, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleAdjustQueue(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: AdjustQueue rejected: structure %d not found."), Req.A);
		return false;
	}
	if (!CanUseStructure(*S, PC))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: AdjustQueue rejected: use access denied (structure %d, player %d, owner %d)."), S->Id, PlayerIdOf(PC), S->OwnerPlayerId);
		return false;
	}
	if (!ExoBase::ApplyAdjustQueue(*S, Req.B, Req.Key, Req.C))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: AdjustQueue rejected: structure=%d block=%d recipe='%s' delta=%d (player %d)."),
			S->Id, Req.B, *Req.Key.ToString(), Req.C, PlayerIdOf(PC));
		return false;
	}
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: AdjustQueue structure=%d block=%d recipe='%s' delta=%+d (player %d)."), S->Id, Req.B, *Req.Key.ToString(), Req.C, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleMoveItemBetween(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItemBetween rejected: structure %d not found."), Req.A);
		return false;
	}
	if (!CanUseStructure(*S, PC))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItemBetween rejected: use access denied (structure %d, player %d, owner %d)."), S->Id, PlayerIdOf(PC), S->OwnerPlayerId);
		return false;
	}
	int32 Moved = 0;
	if (!ExoBase::ApplyMoveItemBetween(*S, Req.B, Req.C, Req.D, Req.E, Req.F, Req.G, Req.FloatA, &Moved))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItemBetween rejected: structure=%d block %d:%d:%d -> %d:%d:%d count=%.1f (player %d)."),
			S->Id, Req.B, Req.C, Req.D, Req.E, Req.F, Req.G, Req.FloatA, PlayerIdOf(PC));
		return false;
	}
	MarkDirty();
	MarkDynamicsDirty(S->Id); // Stage 5.4: inventory mass changed -> structure weight/CoM changed
	UE_LOG(LogExoWorld, Log, TEXT("Con: MoveItemBetween structure=%d block %d:%d:%d -> %d:%d:%d moved=%d (player %d)."),
		S->Id, Req.B, Req.C, Req.D, Req.E, Req.F, Req.G, Moved, PlayerIdOf(PC));
	BroadcastStructureSync(S->Id);
	return true;
}

bool UExoConstructionSubsystem::HandleRequestPlayerList(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TArray<FExoPlayerInfo> Players = ExoBase::BuildPlayerList(GetWorld(), this);
	PC->Client_ReceivePlayerList(Players);
	UE_LOG(LogExoWorld, Log, TEXT("Con: RequestPlayerList -> %d player(s) sent to %s (requester %d)."), Players.Num(), *PC->GetName(), PlayerIdOf(PC));
	return true;
}

// ============================================================================ Stage 5.4: pilot seat + dynamic structures

bool UExoConstructionSubsystem::HandleSitSeat(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	ExoBlocks::EnsureInit();
	const bool bSit = Req.C != 0;
	if (!bSit)
	{
		// Standing up is always allowed while seated (even if the seat block/structure is already gone).
		if (!PC->IsSeated())
		{
			return false;
		}
		StandUpFromSeat(PC);
		return true;
	}

	// ---- sit down
	if (PC->IsDead() || PC->IsSeated())
	{
		return false;
	}
	if (const UExoProfileComponent* Prof = PC->GetProfile())
	{
		if (Prof->IsDead())
		{
			return false;
		}
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(Req.B))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat rejected: structure %d block %d not found (player %d)."), Req.A, Req.B, PlayerIdOf(PC));
		return false;
	}
	FExoBlockInstance& Block = S->Blocks[Req.B];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	if (!Def || Def->Family != EExoBlockFamily::PilotSeat || !Block.IsComplete())
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat rejected: block %d '%s' on structure %d is not a complete pilot seat."), Req.B, *Block.DefId.ToString(), Req.A);
		return false;
	}
	if (!CanUseStructure(*S, PC))
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat rejected: use access denied (structure %d, player %d)."), Req.A, PlayerIdOf(PC));
		return false;
	}
	const FBox SeatBox = ExoStructureOps::BlockWorldBounds(*S, Block, Def);
	const FVector SeatCentre = SeatBox.IsValid ? SeatBox.GetCenter() : S->OriginCm;
	const double Reach = FVector::Dist(PlayerEyePos(PC), SeatCentre);
	if (Reach > 500.0 + GConReachSlackCm)
	{
		UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat rejected: seat too far (%.0f cm > 500 cm, structure %d block %d, player %d)."), Reach, Req.A, Req.B, PlayerIdOf(PC));
		return false;
	}
	// Only one player per seat.
	if (UWorld* World = GetWorld())
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* Other = Cast<AExoPlayerController>(It->Get());
			if (Other && Other != PC && Other->IsSeated() && Other->GetSeatedStructureId() == Req.A && Other->GetSeatedBlockIndex() == Req.B)
			{
				UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat rejected: seat structure=%d block=%d is occupied by player %d (requester %d)."), Req.A, Req.B, PlayerIdOf(Other), PlayerIdOf(PC));
				return false;
			}
		}
	}

	// Reserve the seat and sync the owner client (Client_OnPilotSeatChanged executes locally on the host too -> opens the pilot panel).
	PC->SetSeatedState_Server(true, Req.A, Req.B);
	if (APawn* Pawn = PC->GetPawn())
	{
		if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(Pawn))
		{
			Char->NotifyTeleported();
			Char->Crouch(); // before locking movement: crouched pose on remote bodies + lowered camera
			Char->SetSeatedState(true);
			const FVector SeatEye = ExoDyn::ComputeSeatEyeWorld(*S, Block, Def);
			const double CamZ = static_cast<double>(Char->GetCrouchedCameraZ());
			Char->SetActorLocation(FVector(SeatEye.X, SeatEye.Y, SeatEye.Z - CamZ), false, nullptr, ETeleportType::TeleportPhysics);
			if (UCharacterMovementComponent* Move = Char->GetCharacterMovement())
			{
				Move->StopMovementImmediately();
			}
		}
	}
	UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat player %d sat in seat structure=%d block=%d '%s' (seat eye %.1f, %.1f, %.1f)."),
		PlayerIdOf(PC), Req.A, Req.B, *Def->Id.ToString(), SeatCentre.X, SeatCentre.Y, SeatCentre.Z + 20.0);
	return true;
}

// ============================================================================ Stage 5.6 vehicle requests + QA hooks
void UExoConstructionSubsystem::QaVehicleSetField(int32 StructureId, int32 BlockIndex, int32 FieldInt, float Value)
{
	if (!IsAuthority())
	{
		return;
	}
	ExoBlocks::EnsureInit();
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return;
	}
	FExoBlockInstance& Block = S->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	if (!Def || Def->VehiclePart == EExoVehiclePart::None || !Block.IsComplete())
	{
		return;
	}
	if (FieldInt < 0 || FieldInt >= static_cast<int32>(EExoVehicleField::Count))
	{
		return;
	}
	const EExoVehicleField Field = static_cast<EExoVehicleField>(FieldInt);
	if (!ExoVeh::IsFieldApplicable(Def->VehiclePart, Field))
	{
		UE_LOG(LogExoWorld, Log, TEXT("VehSettings: rejected - field %d is not applicable to '%s' (structure %d block %d)."), FieldInt, *Def->Id.ToString(), StructureId, BlockIndex);
		return;
	}
	if (!Block.Vehicle.bInit)
	{
		ExoVeh::ApplyDefaultSettings(*Def, Block.Vehicle);
	}
	Block.Vehicle.Set(Field, Value);
	Block.Vehicle.bInit = true;
	MarkDynamicsDirty(StructureId);
	MarkDirty();
	VehicleSyncDirtyStructures.Add(StructureId);
	UE_LOG(LogExoWorld, Log, TEXT("VehSettings: structure %d block %d field %s = %s"),
		StructureId, BlockIndex, *ExoVeh::FieldLabel(Field, false), *ExoVeh::FormatFieldValue(Field, Block.Vehicle, false));
	BroadcastStructureSync(StructureId); // clients get the settings in the snapshot + a refreshed actor
}

bool UExoConstructionSubsystem::HandleSetVehicleSettings(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	ExoBlocks::EnsureInit();
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(Req.B))
	{
		return false;
	}
	const FExoBlockInstance& Block = S->Blocks[Req.B];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	if (!Def || Def->VehiclePart == EExoVehiclePart::None || !Block.IsComplete())
	{
		UE_LOG(LogExoWorld, Log, TEXT("VehSettings: rejected - structure %d block %d is not a complete wheel/track (player %d)."), Req.A, Req.B, PlayerIdOf(PC));
		return false;
	}
	if (Req.C < 0 || Req.C >= static_cast<int32>(EExoVehicleField::Count))
	{
		return false;
	}
	const EExoVehicleField Field = static_cast<EExoVehicleField>(Req.C);
	if (!ExoVeh::IsFieldApplicable(Def->VehiclePart, Field))
	{
		UE_LOG(LogExoWorld, Log, TEXT("VehSettings: rejected - field %d is not applicable to '%s' (structure %d block %d, player %d)."), Req.C, *Def->Id.ToString(), Req.A, Req.B, PlayerIdOf(PC));
		return false;
	}
	// Owner, public-use (AccessMode >= 1) or granted "use" players may tune vehicle parts (pilot panel + base panel users).
	if (!CanUseStructure(*S, PC))
	{
		UE_LOG(LogExoWorld, Log, TEXT("VehSettings: rejected - use access denied (structure %d, player %d)."), Req.A, PlayerIdOf(PC));
		return false;
	}
	QaVehicleSetField(Req.A, Req.B, Req.C, Req.FloatA);
	return true;
}

bool UExoConstructionSubsystem::HandleVehicleInput(AExoPlayerController* PC, const FExoConRequest& Req)
{
	UWorld* World = GetWorld();
	if (!PC || !World)
	{
		return false;
	}
	if (!(PC->IsSeated() && PC->GetSeatedStructureId() == Req.A))
	{
		return false; // only the seated driver of this structure may drive it
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid())
	{
		return false;
	}
	TArray<int32> Units;
	ExoVeh::CollectVehicleUnitBlocks(*S, Units);
	if (Units.Num() == 0)
	{
		return false;
	}
	S->Vehicle.Throttle = FMath::Clamp(Req.FloatA, -1.0f, 1.0f);
	S->Vehicle.Steer = FMath::Clamp(Req.FloatB, -1.0f, 1.0f);
	S->Vehicle.Brake = FMath::Clamp(Req.FloatC, 0.0f, 1.0f);
	S->Vehicle.LastInputTimeSec = World->GetTimeSeconds();
	return true;
}

void UExoConstructionSubsystem::QaVehicleInput(int32 StructureId, float Throttle, float Steer, float Brake)
{
	if (!IsAuthority())
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return;
	}
	TArray<int32> Units;
	ExoVeh::CollectVehicleUnitBlocks(*S, Units);
	if (Units.Num() == 0)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoVehInput: structure %d has no complete vehicle units."), StructureId);
		return;
	}
	S->Vehicle.Throttle = FMath::Clamp(Throttle, -1.0f, 1.0f);
	S->Vehicle.Steer = FMath::Clamp(Steer, -1.0f, 1.0f);
	S->Vehicle.Brake = FMath::Clamp(Brake, 0.0f, 1.0f);
	const double Now = World->GetTimeSeconds();
	S->Vehicle.LastInputTimeSec = Now;
	QaVehicleInputUntil.Add(StructureId, Now + static_cast<double>(ExoVeh::InputTimeoutSec) + 0.5); // QA bypasses the seated-driver check
}

// ============================================================================ Stage 6.0 mechanisms (rotors / pistons / hinges)
bool UExoConstructionSubsystem::GetJointBlockState(int32 StructureId, int32 BlockIndex, FExoJointSettings& OutSettings, FExoJointState& OutState) const
{
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	ExoBlocks::EnsureInit();
	const FExoBlockInstance& Block = S->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	if (!Def || !ExoJoints::IsJointFamily(Def->Family))
	{
		return false;
	}
	OutSettings = Block.Joint;
	OutState = Block.JointState;
	return true;
}

void UExoConstructionSubsystem::RequestSetJointField(int32 StructureId, int32 BlockIndex, EExoJointField Field, float Value)
{
	UWorld* World = GetWorld();
	AExoPlayerController* PC = nullptr;
	if (World)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* C = Cast<AExoPlayerController>(It->Get());
			if (C && C->IsLocalController())
			{
				PC = C;
				break;
			}
		}
	}
	if (PC)
	{
		// Authority applies immediately; remote clients send Server_ConRequest(SetJointField).
		FExoConRequest Req;
		Req.Type = static_cast<uint8>(EExoConRequestType::SetJointField);
		Req.A = StructureId;
		Req.B = BlockIndex;
		Req.C = static_cast<int32>(Field);
		Req.FloatA = Value;
		SendRequest(PC, Req);
		return;
	}
	if (IsAuthority())
	{
		// No local controller (dedicated/server-side scripts, QA tools): apply directly on the authority.
		ApplyJointFieldAuthoritative(StructureId, BlockIndex, Field, Value);
	}
}

bool UExoConstructionSubsystem::ApplyJointFieldAuthoritative(int32 StructureId, int32 BlockIndex, EExoJointField Field, float Value)
{
	if (!IsAuthority())
	{
		return false;
	}
	ExoBlocks::EnsureInit();
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	FExoBlockInstance& Block = S->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	const EExoJointKind Kind = Def ? ExoJoints::KindForFamily(Def->Family) : EExoJointKind::None;
	if (Kind == EExoJointKind::None || !Block.IsComplete())
	{
		UE_LOG(LogExoWorld, Log, TEXT("JointSettings: rejected - structure %d block %d is not a complete rotor/piston/hinge."), StructureId, BlockIndex);
		return false;
	}
	if (static_cast<uint8>(Field) >= static_cast<uint8>(ExoJoints::EExoJointField::Count) || !ExoJoints::IsFieldApplicable(Kind, Field))
	{
		UE_LOG(LogExoWorld, Log, TEXT("JointSettings: rejected - field %d is not applicable to '%s' (structure %d block %d)."), static_cast<int32>(Field), *Block.DefId.ToString(), StructureId, BlockIndex);
		return false;
	}
	ExoJoints::ClampSettings(Kind, Block.Joint);
	ExoJoints::SetField(Field, Value, Block.Joint);
	// Axis / MaxExtension changes affect the cached graph: force a rebuild on the next joint tick.
	JointGraphSignatures.Remove(StructureId);
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("JointSettings: structure %d block %d (%s) %s = %s"),
		StructureId, BlockIndex, *Block.DefId.ToString(), ExoJoints::FieldLabel(Field, false), *ExoJoints::FormatValue(Field, Block.Joint, false));
	BroadcastStructureSync(StructureId); // clients get the new settings in the snapshot (+ refreshed actor)
	return true;
}

int32 UExoConstructionSubsystem::QaBlockBuildTest(const FString& Kind)
{
	if (!IsAuthority())
	{
		return 0;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return 0;
	}
	ExoBlocks::EnsureInit();
	AExoPlayerController* LocalPC = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		if (PC && PC->IsLocalController())
		{
			LocalPC = PC;
			break;
		}
	}
	FVector BaseLoc(0.0, 0.0, 0.0);
	bool bHaveLoc = false;
	if (LocalPC && LocalPC->GetPawn())
	{
		const FRotator YawRot(0.0f, LocalPC->GetControlRotation().Yaw, 0.0f);
		BaseLoc = LocalPC->GetPawn()->GetActorLocation() + YawRot.Vector() * 520.0 - FVector(0.0, 0.0, 60.0);
		bHaveLoc = true;
	}
	if (!bHaveLoc)
	{
		BaseLoc = FVector(0.0, 0.0, 100.0);
	}
	double GroundZ = FMath::FloorToDouble(BaseLoc.Z / 100.0) * 100.0;
	if (UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
	{
		if (Chunks->IsWorldInitialized())
		{
			const float H = Chunks->GetTerrainHeightCm(static_cast<float>(BaseLoc.X), static_cast<float>(BaseLoc.Y));
			if (FMath::IsFinite(H))
			{
				GroundZ = static_cast<double>(H) - 5.0;
			}
		}
	}
	const FVector Origin(FMath::FloorToDouble(BaseLoc.X / 100.0) * 100.0 - 150.0, FMath::FloorToDouble(BaseLoc.Y / 100.0) * 100.0, GroundZ);
	const TSharedPtr<FExoStructure> S = CreateStructureAuthoritative(Origin, FQuat::Identity, 0, LocalPC ? PlayerIdOf(LocalPC) : 0);
	if (!S.IsValid())
	{
		return 0;
	}
	auto Put = [this, &S, &Origin](const TCHAR* DefId, int32 Cx, int32 Cy, int32 Cz) -> int32
	{
		const FVector WorldLoc = Origin + FVector(Cx * 100.0 + 50.0, Cy * 100.0 + 50.0, Cz * 100.0 + 50.0);
		return AddBlockAuthoritative(*S, FName(DefId), WorldLoc, FQuat::Identity, 100);
	};
	// Back wall along X (y=0): stone row (z=0), wood row (z=1), plates/window on top (z=2); doors and garage.
	for (int32 x = -4; x <= -1; ++x) { Put(TEXT("stone_wall"), x, 0, 0); Put(TEXT("wood_wall"), x, 0, 1); }
	const int32 DoorWoodIdx = Put(TEXT("door_wood"), 0, 0, 0);
	Put(TEXT("wood_wall"), 1, 0, 0); Put(TEXT("wood_wall"), 1, 0, 1);
	const int32 DoorMetalIdx = Put(TEXT("door_metal"), 2, 0, 0);
	Put(TEXT("stone_wall"), 3, 0, 0); Put(TEXT("stone_wall"), 3, 0, 1);
	Put(TEXT("plate_metal"), -4, 0, 2); Put(TEXT("plate_metal"), -3, 0, 2);
	Put(TEXT("glass_window"), -2, 0, 2); Put(TEXT("glass_window"), -1, 0, 2);
	Put(TEXT("plate_wood"), 1, 0, 2); Put(TEXT("plate_stone"), 2, 0, 2); Put(TEXT("plate_stone"), 3, 0, 2);
	// Garage door 3x1x3 to the right of the wall (x=5..7, z=0..2, y=0) with a stone jambs column.
	const int32 GarageIdx = Put(TEXT("garage_door"), 5, 0, 0);
	// Floor runs in front (y=1): wood floor + stone floor (merge along X), blocks row behind.
	for (int32 x = -4; x <= -1; ++x) { Put(TEXT("wood_floor"), x, 1, 0); }
	for (int32 x = 0; x <= 3; ++x) { Put(TEXT("stone_floor"), x, 1, 0); }
	Put(TEXT("wood_block"), -4, 1, 1); Put(TEXT("wood_block"), -3, 1, 1);
	Put(TEXT("stone_block"), -2, 1, 1); Put(TEXT("stone_block"), -1, 1, 1);
	Put(TEXT("iron_sheathing"), 0, 1, 1); Put(TEXT("iron_sheathing"), 1, 1, 1);
	// Row of wooden plates on the left side (y=2) -> seamless plate run.
	for (int32 x = -4; x <= -2; ++x) { Put(TEXT("plate_wood"), x, 2, 1); }
	JointGraphSignatures.Remove(S->Id);
	UE_LOG(LogExoWorld, Log, TEXT("ExoBlockBuildTest: spawned block demo structure=%d blocks=%d at (%.0f, %.0f, %.0f) doors wood=%d metal=%d garage=%d."), S->Id, S->Blocks.Num(), Origin.X, Origin.Y, Origin.Z, DoorWoodIdx, DoorMetalIdx, GarageIdx);
	BroadcastStructureSync(S->Id);
	return S->Id;
}

bool UExoConstructionSubsystem::QaToggleBlockEnabled(int32 StructureId, int32 BlockIndex)
{
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	FExoBlockInstance& B = S->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
	if (!Def)
	{
		return false;
	}
	B.bEnabled = !B.bEnabled;
	MarkDirty();
	UE_LOG(LogExoWorld, Log, TEXT("Con: QAToggleBlock structure=%d block=%d '%s' enabled=%d."), StructureId, BlockIndex, *Def->Id.ToString(), B.bEnabled ? 1 : 0);
	BroadcastStructureSync(StructureId);
	return true;
}

int32 UExoConstructionSubsystem::QaJointBuildTest(const FString& Kind)
{
	if (!IsAuthority())
	{
		return 0;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return 0;
	}
	ExoBlocks::EnsureInit();
	const FString Mode = Kind.IsEmpty() ? FString(TEXT("rotor")) : Kind.ToLower();
	AExoPlayerController* LocalPC = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		if (PC && PC->IsLocalController())
		{
			LocalPC = PC;
			break;
		}
	}
	FVector BaseLoc(0.0, 0.0, 0.0);
	bool bHaveLoc = false;
	if (LocalPC && LocalPC->GetPawn())
	{
		const FRotator YawRot(0.0f, LocalPC->GetControlRotation().Yaw, 0.0f);
		BaseLoc = LocalPC->GetPawn()->GetActorLocation() + YawRot.Vector() * 450.0;
		bHaveLoc = true;
	}
	if (!bHaveLoc)
	{
		BaseLoc = FVector(0.0, 0.0, 100.0);
	}
	const FVector Origin(FMath::FloorToDouble(BaseLoc.X / 100.0) * 100.0, FMath::FloorToDouble(BaseLoc.Y / 100.0) * 100.0, FMath::FloorToDouble(BaseLoc.Z / 100.0) * 100.0);
	const TSharedPtr<FExoStructure> S = CreateStructureAuthoritative(Origin, FQuat::Identity, 0, LocalPC ? PlayerIdOf(LocalPC) : 0);
	if (!S.IsValid())
	{
		return 0;
	}
	auto Put = [this, &S, &Origin](const TCHAR* DefId, int32 Cx, int32 Cy, int32 Cz) -> int32
	{
		const FVector WorldLoc = Origin + FVector(Cx * 100.0 + 50.0, Cy * 100.0 + 50.0, Cz * 100.0 + 50.0);
		return AddBlockAuthoritative(*S, FName(DefId), WorldLoc, FQuat::Identity, 100);
	};
	const bool bRotor = Mode == TEXT("rotor");
	const bool bHinge = Mode == TEXT("hinge");
	const bool bPiston = Mode == TEXT("piston");
	if (!bRotor && !bHinge && !bPiston)
	{
		return 0;
	}
	// heavy iron base arm on -X (stays), mechanism block at the origin cell, light wood arm on +X (moves)
	Put(TEXT("iron_sheathing"), -3, 0, 0);
	Put(TEXT("iron_sheathing"), -2, 0, 0);
	Put(TEXT("iron_sheathing"), -1, 0, 0);
	const int32 JointIdx = Put(bRotor ? TEXT("mech_rotor") : (bHinge ? TEXT("mech_hinge") : TEXT("mech_piston")), 0, 0, 0);
	const int32 HeadLen = bRotor ? 2 : (bHinge ? 3 : 2);
	for (int32 x = 1; x <= HeadLen; ++x)
	{
		Put(TEXT("wood_block"), x, 0, 0);
	}
	if (S->Blocks.IsValidIndex(JointIdx))
	{
		FExoBlockInstance& JB = S->Blocks[JointIdx];
		if (bRotor)
		{
			JB.Joint.Mode = 0;
			JB.Joint.TargetSpeedDegS = 90.0f;
		}
		else if (bHinge)
		{
			JB.Joint.Axis = 2; // vertical axis: horizontal swing
			JB.Joint.TargetAngleDeg = 45.0f;
			JB.Joint.SpeedDegS = 45.0f;
		}
		else
		{
			JB.Joint.MaxExtensionCm = 200.0f;
			JB.Joint.TargetExtensionCm = 120.0f;
			JB.Joint.ExtendSpeedCmS = 30.0f;
		}
	}
	JointGraphSignatures.Remove(S->Id);
	UE_LOG(LogExoWorld, Log, TEXT("ExoJointBuildTest: spawned '%s' rig structure=%d at (%.0f, %.0f, %.0f), joint block=%d."), *Mode, S->Id, Origin.X, Origin.Y, Origin.Z, JointIdx);
	BroadcastStructureSync(S->Id);
	return S->Id;
}

bool UExoConstructionSubsystem::HandleSetJointField(AExoPlayerController* PC, const FExoConRequest& Req)
{
	if (!PC)
	{
		return false;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(Req.A);
	if (!S.IsValid() || !S->Blocks.IsValidIndex(Req.B))
	{
		return false;
	}
	if (Req.C < 0 || Req.C >= static_cast<int32>(ExoJoints::EExoJointField::Count))
	{
		return false;
	}
	// Same access rule as vehicle settings: owner, public-use (AccessMode >= 1) or granted "use" players.
	if (!CanUseStructure(*S, PC))
	{
		UE_LOG(LogExoWorld, Log, TEXT("JointSettings: rejected - use access denied (structure %d, player %d)."), Req.A, PlayerIdOf(PC));
		return false;
	}
	return ApplyJointFieldAuthoritative(Req.A, Req.B, static_cast<ExoJoints::EExoJointField>(Req.C), Req.FloatA);
}

void UExoConstructionSubsystem::TickJoints(float Dt)
{
	UWorld* World = GetWorld();
	if (!World || Dt <= 0.0f || Structures.Num() == 0)
	{
		return;
	}
	ExoBlocks::EnsureInit();
	const double Now = FPlatformTime::Seconds();
	const double SimTime = World->GetTimeSeconds();
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		FExoStructure* S = Pair.Value.Get();
		if (!S || S->Blocks.Num() == 0)
		{
			continue;
		}
		// Cheap skip for structures without complete joints (most structures); drops stale caches.
		if (!ExoJoints::StructureHasCompleteJoint(*S))
		{
			if (JointGraphs.Contains(Pair.Key) || JointGraphSignatures.Contains(Pair.Key) || JointWasMoving.Contains(Pair.Key))
			{
				JointGraphs.Remove(Pair.Key);
				JointGraphSignatures.Remove(Pair.Key);
				JointWasMoving.Remove(Pair.Key);
			}
			continue;
		}
		// Graph cache: rebuilt when the topology / joint Axis / inventory signature changes.
		const uint32 Sig = ExoJoints::JointTopologySignature(*S);
		ExoJoints::FExoJointGraph& Graph = JointGraphs.FindOrAdd(Pair.Key);
		if (JointGraphSignatures.FindRef(Pair.Key) != Sig || Graph.BlockGroup.Num() != S->Blocks.Num())
		{
			ExoJoints::BuildGraph(*S, Graph);
			JointGraphSignatures.Add(Pair.Key, Sig);
		}
		// Steering input for steering hinges: only a seated driver (or the QA input override) with vehicle parts present.
		bool bDriverSteers = false;
		if (S->Vehicle.UnitCount > 0)
		{
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				const AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
				if (PC && PC->IsSeated() && PC->GetSeatedStructureId() == Pair.Key)
				{
					bDriverSteers = true;
					break;
				}
			}
			if (!bDriverSteers && QaVehicleInputUntil.Contains(Pair.Key) && SimTime <= QaVehicleInputUntil.FindRef(Pair.Key))
			{
				bDriverSteers = true;
			}
		}
		const bool bChanged = ExoJoints::TickStructure(*S, Dt, bDriverSteers, S->Vehicle.Steer, &Graph);
		if (bChanged)
		{
			MarkDirty();
		}
		bool bAnyMoving = false;
		for (const FExoBlockInstance& B : S->Blocks)
		{
			if (B.Progress < 100 || B.JointState.bMoving == 0)
			{
				continue;
			}
			const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
			if (D && ExoJoints::IsJointFamily(D->Family))
			{
				bAnyMoving = true;
				break;
			}
		}
		bool& bWasMoving = JointWasMoving.FindOrAdd(Pair.Key);
		const double LastSync = LastJointSyncTime.FindRef(Pair.Key);
		if (bAnyMoving)
		{
			// Moving: broadcast the joint pose (inside the StructureSync snapshot) at ~10 Hz.
			if (Now - LastSync >= static_cast<double>(ExoJoints::JointSyncIntervalSec))
			{
				LastJointSyncTime.Add(Pair.Key, Now);
				BroadcastStructureSync(Pair.Key);
			}
			bWasMoving = true;
		}
		else if (bWasMoving || bChanged)
		{
			// Final sync when everything stopped (or a single authoritative state refresh on e.g. a settings change).
			LastJointSyncTime.Add(Pair.Key, Now);
			BroadcastStructureSync(Pair.Key);
			bWasMoving = false;
		}
	}
}

int32 UExoConstructionSubsystem::QaVehicleBuildTest(const FString& Kind)
{
	if (!IsAuthority())
	{
		return 0;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return 0;
	}
	ExoBlocks::EnsureInit();
	const FString Mode = Kind.IsEmpty() ? FString(TEXT("rover")) : Kind.ToLower();
	const FExoBlockDef* WheelDef = nullptr;
	const FExoBlockDef* TrackDef = nullptr;
	for (const FExoBlockDef& D : ExoBlocks::All())
	{
		if (D.VehiclePart == EExoVehiclePart::Wheel && D.VehicleSizeBlocks == 1 && D.VehicleWidthBlocks == 1 && !WheelDef)
		{
			WheelDef = &D;
		}
		if (D.VehiclePart == EExoVehiclePart::Track && D.VehicleSizeBlocks == 5 && D.VehicleWidthBlocks == 1 && !TrackDef)
		{
			TrackDef = &D;
		}
	}
	const FExoBlockDef* Wood = ExoBlocks::Find(FName(TEXT("wood_block")));
	const FExoBlockDef* Iron = ExoBlocks::Find(FName(TEXT("iron_sheathing")));
	const FExoBlockDef* Seat = ExoBlocks::Find(FName(TEXT("pilot_seat")));
	const FExoBlockDef* Battery = ExoBlocks::Find(FName(TEXT("battery_large"))); // QA demo vehicles carry a small battery bank (8 x 500 W discharge)
	if (!Wood || !Seat)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoVehBuildTest: missing wood_block / pilot_seat defs."));
		return 0;
	}

	AExoPlayerController* LocalPC = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		if (PC && PC->IsLocalController())
		{
			LocalPC = PC;
			break;
		}
	}
	const int32 OwnerId = PlayerIdOf(LocalPC);
	FVector PlayerLoc = FVector(0.0, 0.0, 300.0);
	if (LocalPC && LocalPC->GetPawn())
	{
		PlayerLoc = LocalPC->GetPawn()->GetActorLocation();
	}
	else
	{
		ExoBase::GetWorldSpawnLocation(World, PlayerLoc);
	}
	// QA helper: spawn 2.8 m ahead of the player so the demo vehicle is visible and its seat is within the 5 m SitSeat reach.
	double OriginX = FMath::FloorToDouble((PlayerLoc.X + 280.0) / 100.0) * 100.0;
	double OriginY = FMath::FloorToDouble(PlayerLoc.Y / 100.0) * 100.0;
	double OriginZ = PlayerLoc.Z - 80.0;
	UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
	const bool bTerrainReady = Chunks && Chunks->IsWorldInitialized();
	auto TerrainZAt = [Chunks, bTerrainReady](double X, double Y, double& OutZ) -> bool
	{
		if (!bTerrainReady)
		{
			return false;
		}
		const float H = Chunks->GetTerrainHeightCm(static_cast<float>(X), static_cast<float>(Y));
		if (!FMath::IsFinite(H))
		{
			return false;
		}
		OutZ = static_cast<double>(H);
		return true;
	};
	// Stage 5.9.1 spawn height: wheel contact plane on the terrain (tracks: cell bottom; 1x1 wheels in cell z=1 with ride height
	// 0.45 -> contact plane 55 cm below the cell bottom; legacy under-block wheels in cell z=0: 45 cm below).
	const double SpawnOffsetZ = (Mode == TEXT("hauler")) ? 45.0 : ((Mode == TEXT("tracked")) ? 0.0 : -55.0);
	if (Mode == TEXT("slope") || Mode == TEXT("bumpy") || Mode == TEXT("water") || Mode == TEXT("stone"))
	{
		if (TerrainZAt(OriginX + 250.0, OriginY + 150.0, OriginZ))
		{
			OriginZ += SpawnOffsetZ;
		}
	}
	else if (TerrainZAt(OriginX + 250.0, OriginY + 150.0, OriginZ))
	{
		OriginZ += SpawnOffsetZ;
	}
	if (Mode == TEXT("slope"))
	{
		// Stage 5.9 QA: nearest reasonably steep hillside around the player (slope 7..20 deg).
		double BestScore = -1.0, BestX = OriginX, BestY = OriginY, BestZ = OriginZ;
		for (int32 r = 8; r <= 90; r += 6)
		{
			for (int32 a = 0; a < 16; ++a)
			{
				const double Ang = (a / 16.0) * 2.0 * PI;
				const double X = FMath::RoundToDouble((PlayerLoc.X + FMath::Cos(Ang) * r * 100.0) / 100.0) * 100.0;
				const double Y = FMath::RoundToDouble((PlayerLoc.Y + FMath::Sin(Ang) * r * 100.0) / 100.0) * 100.0;
				double H0 = 0, Hx = 0, Hy = 0;
				if (!TerrainZAt(X, Y, H0) || !TerrainZAt(X + 100.0, Y, Hx) || !TerrainZAt(X, Y + 100.0, Hy))
				{
					continue;
				}
				const double Grad = FVector2D(Hx - H0, Hy - H0).Size() / 100.0;
				if (Grad >= 0.12 && Grad <= 0.36)
				{
					const double Score = Grad - r * 0.001;
					if (Score > BestScore)
					{
						BestScore = Score;
						BestX = X; BestY = Y; BestZ = H0 + SpawnOffsetZ;
					}
				}
			}
		}
		OriginX = BestX; OriginY = BestY; OriginZ = BestZ;
		UE_LOG(LogExoWorld, Log, TEXT("ExoVehBuildTest: slope scenario at (%.0f, %.0f, %.0f) score=%.3f."), OriginX, OriginY, OriginZ, BestScore);
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if ((Mode == TEXT("water") || Mode == TEXT("stone")) && Water && Water->IsWorldInitialized())
	{
		// Stage 5.9 QA: nearest water body deep enough to float / sink (depth >= 2 m) within ~250 m.
		double BestDist = 1.0e18, BestX = OriginX, BestY = OriginY, BestZ = OriginZ;
		bool bFound = false;
		for (int32 r = 6; r <= 240 && !bFound; r += 6)
		{
			for (int32 a = 0; a < 16; ++a)
			{
				const double Ang = (a / 16.0) * 2.0 * PI;
				const double X = FMath::RoundToDouble((PlayerLoc.X + FMath::Cos(Ang) * r * 100.0) / 100.0) * 100.0;
				const double Y = FMath::RoundToDouble((PlayerLoc.Y + FMath::Sin(Ang) * r * 100.0) / 100.0) * 100.0;
				uint8 BodyType = 0;
				float SpeedCmS = 0.0f, SurfZ = 0.0f, BedZ = 0.0f;
				if (!Water->GetColumnSurface(static_cast<float>(X), static_cast<float>(Y), SurfZ, BodyType, SpeedCmS) || !FMath::IsFinite(SurfZ))
				{
					continue;
				}
				if (!Chunks || !Chunks->IsWorldInitialized())
				{
					continue;
				}
				const float H = Chunks->GetTerrainHeightCm(static_cast<float>(X), static_cast<float>(Y));
				if (!FMath::IsFinite(H) || (SurfZ - H) < 200.0f)
				{
					continue;
				}
				const double Dist = FVector2D(X - PlayerLoc.X, Y - PlayerLoc.Y).Size();
				if (Dist < BestDist)
				{
					BestDist = Dist;
					BestX = X; BestY = Y; BestZ = static_cast<double>(SurfZ) + 100.0;
					bFound = true;
				}
			}
		}
		if (bFound)
		{
			OriginX = BestX; OriginY = BestY; OriginZ = BestZ;
			UE_LOG(LogExoWorld, Log, TEXT("ExoVehBuildTest: %s scenario in water at (%.0f, %.0f, surface+100 = %.0f)."), *Mode, OriginX, OriginY, OriginZ);
		}
		else
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoVehBuildTest: no water body (depth >= 2 m) found within 240 m; spawning '%s' near the player on land."), *Mode);
		}
	}
	const FVector Origin(OriginX, OriginY, OriginZ);
	const double CellCm = static_cast<double>(ExoGrid::CellCm(0));
	const FExoBlockDef* StoneDef = ExoBlocks::Find(FName(TEXT("stone_block")));
	const FExoBlockDef* FloorDef = (Mode == TEXT("hauler") && Iron) ? Iron : ((Mode == TEXT("stone") && StoneDef) ? StoneDef : Wood);

	struct FVehPart { const FExoBlockDef* Def; int32 X; int32 Y; int32 Z; };
	TArray<FVehPart> Parts;
	if (Mode == TEXT("tracked"))
	{
		if (!TrackDef)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoVehBuildTest: no track_1x5 (5x1) block def registered."));
			return 0;
		}
		const FIntVector TS = ExoBlocks::SizeCellsFor(*TrackDef, 0);
		if (TS.X != 5 || TS.Y != 1)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoVehBuildTest: track 1x5 footprint is %dx%dx%d cells (expected 5x1x1)."), TS.X, TS.Y, TS.Z);
			return 0;
		}
		// Stage 5.9.1: tracks centred under the hull (cell x=2 = hull centre): the 5 m belt (contact span x 63..437) then sits
		// around the CoM (x ~ 220) instead of hanging behind it (an aligned belt does not yaw the tank on side slopes and the
		// differential steering / pivot authority is not wasted fighting a large lever arm).
		Parts.Add(FVehPart{ TrackDef, 2, 0, 0 }); // left track
		Parts.Add(FVehPart{ TrackDef, 2, 2, 0 }); // right track
		for (int32 x = 0; x < 5; ++x)
		{
			for (int32 y = 0; y < 3; ++y)
			{
				Parts.Add(FVehPart{ FloorDef, x, y, TS.Z });
			}
		}
		Parts.Add(FVehPart{ Seat, 1, 1, TS.Z + 1 });
		if (Battery)
		{
			for (int32 x : { 0, 2, 4 })
			{
				Parts.Add(FVehPart{ Battery, x, 0, TS.Z + 1 });
				Parts.Add(FVehPart{ Battery, x, 2, TS.Z + 1 });
			}
			Parts.Add(FVehPart{ Battery, 3, 1, TS.Z + 1 });
			Parts.Add(FVehPart{ Battery, 0, 1, TS.Z + 1 });
		}
	}
	else if (Mode == TEXT("hauler"))
	{
		if (!WheelDef)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoVehBuildTest: no wheel_1x1 block def registered."));
			return 0;
		}
		for (int32 x = 0; x < 5; ++x)
		{
			for (int32 y = 0; y < 2; ++y)
			{
				Parts.Add(FVehPart{ FloorDef, x, y, 1 });
			}
		}
		for (int32 x = 0; x <= 4; x += 2)
		{
			for (int32 y = 0; y < 2; ++y)
			{
				Parts.Add(FVehPart{ WheelDef, x, y, 0 });
			}
		}
		Parts.Add(FVehPart{ Seat, 1, 0, 2 });
		if (Battery)
		{
			for (int32 z = 2; z <= 3; ++z)
			{
				for (int32 x : { 0, 2, 4 })
				{
					Parts.Add(FVehPart{ Battery, x, 1, z });
				}
				Parts.Add(FVehPart{ Battery, 3, 1, z });
			}
		}
	}
	else // rover
	{
		if (!WheelDef)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoVehBuildTest: no wheel_1x1 block def registered."));
			return 0;
		}
		// Stage 5.9.1 QA rover layout (view + stability):
		//  * 4 x 1x1 wheels side-mounted on the four faces of the 3x3 floor at hull level: cells (-1,1,1)/(3,1,1)/(1,-1,1)/(1,3,1)
		//    (wheelbase 4 m, track 4 m -> wide stable stance, wheels flush with the hull sides);
		//  * seat at block index 13 (4 wheels + 9 floor + seat);
		//  * 16 batteries BEHIND the seat / beside it (rear row x=0 z=2..5 = 12, side cells (1,0)/(1,2) z=2..3 = 4) -> nothing
		//    in front of the pilot (x=2 column is empty), 8 kW bank kept; low+rearward enough for stable braking/climbing.
		// "stone": 3x3x7 stone monolith on the same wheels + 8 batteries around the seat on top (buoyancy < weight -> sinks).
		Parts.Add(FVehPart{ WheelDef, -1, 1, 1 });
		Parts.Add(FVehPart{ WheelDef, 3, 1, 1 });
		Parts.Add(FVehPart{ WheelDef, 1, -1, 1 });
		Parts.Add(FVehPart{ WheelDef, 1, 3, 1 });
		for (int32 x = 0; x < 3; ++x)
		{
			for (int32 y = 0; y < 3; ++y)
			{
				Parts.Add(FVehPart{ FloorDef, x, y, 1 });
			}
		}
		const int32 RoverTopZ = (Mode == TEXT("stone")) ? 8 : 2;
		if (Mode == TEXT("stone"))
		{
			for (int32 z = 2; z <= 7; ++z)
			{
				for (int32 x = 0; x < 3; ++x)
				{
					for (int32 y = 0; y < 3; ++y)
					{
						Parts.Add(FVehPart{ FloorDef, x, y, z });
					}
				}
			}
		}
		Parts.Add(FVehPart{ Seat, 1, 1, RoverTopZ });
		if (Battery)
		{
			if (Mode == TEXT("stone"))
			{
				for (const FIntVector& C : { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(2, 0, 0), FIntVector(0, 1, 0), FIntVector(2, 1, 0), FIntVector(0, 2, 0), FIntVector(1, 2, 0), FIntVector(2, 2, 0) })
				{
					Parts.Add(FVehPart{ Battery, C.X, C.Y, RoverTopZ });
				}
			}
			else
			{
				// rear battery tower (3 columns x 4 layers = 12) + two side columns x 2 layers = 4 -> 16 batteries (8 kW)
				for (int32 y = 0; y < 3; ++y)
				{
					for (int32 z = 0; z < 4; ++z)
					{
						Parts.Add(FVehPart{ Battery, 0, y, RoverTopZ + z });
					}
				}
				for (int32 z = 0; z < 2; ++z)
				{
					Parts.Add(FVehPart{ Battery, 1, 0, RoverTopZ + z });
					Parts.Add(FVehPart{ Battery, 1, 2, RoverTopZ + z });
				}
			}
		}
	}

	const TSharedPtr<FExoStructure> S = CreateStructureAuthoritative(Origin, FQuat::Identity, 0, OwnerId);
	if (!S.IsValid())
	{
		return 0;
	}
	int32 Added = 0;
	for (const FVehPart& Part : Parts)
	{
		const FVector WorldLoc = Origin + FVector(Part.X, Part.Y, Part.Z) * CellCm;
		if (Part.Def && AddBlockAuthoritative(*S, Part.Def->Id, WorldLoc, FQuat::Identity, 100) != INDEX_NONE)
		{
			++Added;
		}
	}
	// QA demo vehicles: batteries come pre-charged (a player-built battery starts empty and is charged by generators).
	for (FExoBlockInstance& B : S->Blocks)
	{
		const FExoBlockDef* BDef = ExoBlocks::Find(B.DefId);
		if (BDef && BDef->bStoresPower && BDef->PowerCapWh > 0.0f)
		{
			B.ChargeWh = BDef->PowerCapWh;
		}
	}
	S->Vehicle.LastInputTimeSec = -1.0e9;
	S->Vehicle.Brake = 1.0f; // parking brake until the first driver/QAA input
	MarkDynamicsDirty(S->Id);
	MarkDirty();
	BroadcastStructureSync(S->Id);
	UE_LOG(LogExoWorld, Log, TEXT("ExoVehBuildTest: spawned '%s' structure=%d blocks=%d/%d at (%.0f, %.0f, %.0f) owner=%d."),
		*Mode, S->Id, Added, Parts.Num(), Origin.X, Origin.Y, Origin.Z, OwnerId);
	return S->Id;
}

void UExoConstructionSubsystem::StandUpFromSeat(AExoPlayerController* PC)
{
	if (!PC || !PC->IsSeated())
	{
		return;
	}
	UWorld* World = GetWorld();
	const int32 Sid = PC->GetSeatedStructureId();
	const int32 Bidx = PC->GetSeatedBlockIndex();
	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn());
	FVector StandPos = Char ? Char->GetActorLocation() : FVector::ZeroVector;
	const TSharedPtr<FExoStructure> S = FindStructure(Sid);
	if (S.IsValid() && S->Blocks.IsValidIndex(Bidx))
	{
		const FExoBlockInstance& Block = S->Blocks[Bidx];
		const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
		// Standing capsule half height (~90 cm) + margin; the seat side offset is 90 cm in structure-local +Y.
		const float HalfHeight = 90.0f + 4.0f;
		// Stage 5.9: use the same smoothed actor frame as the seat camera so standing up does not pop sideways.
		FVector FrameOrigin = S->OriginCm;
		FQuat FrameRot = S->Rotation;
		if (const AExoStructureActor* Actor = StructureActors.FindRef(Sid).Get())
		{
			if (IsValid(Actor) && Actor->HasSmoothedTransform())
			{
				FrameOrigin = Actor->GetSmoothedOriginCm();
				FrameRot = Actor->GetSmoothedRotation();
			}
		}
		const FVector StandXY = ExoVeh::ComputeSeatStandXYFromFrame(*S, Block, Def, FrameOrigin, FrameRot);
		const FVector FlatStand(StandXY.X, StandXY.Y, 0.0);
		float GroundZ = static_cast<float>(S->OriginCm.Z);
		bool bTerrain = false;
		if (UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr)
		{
			if (Chunks->IsWorldInitialized())
			{
				const float H = Chunks->GetTerrainHeightCm(static_cast<float>(FlatStand.X), static_cast<float>(FlatStand.Y));
				if (FMath::IsFinite(H))
				{
					GroundZ = H;
					bTerrain = true;
				}
			}
		}
		StandPos = bTerrain ? FVector(FlatStand.X, FlatStand.Y, static_cast<double>(GroundZ) + static_cast<double>(HalfHeight) + 2.0)
			: FVector(FlatStand.X, FlatStand.Y, FMath::Max(static_cast<double>(GroundZ), S->OriginCm.Z + 100.0));
	}
	if (Char)
	{
		Char->SetSeatedState(false);
		if (Char->bIsCrouched)
		{
			Char->UnCrouch();
		}
		Char->NotifyTeleported();
		if (UCharacterMovementComponent* Move = Char->GetCharacterMovement())
		{
			Move->StopMovementImmediately();
		}
		Char->SetActorLocation(StandPos, false, nullptr, ETeleportType::TeleportPhysics);
	}
	PC->SetSeatedState_Server(false, 0, INDEX_NONE);
	UE_LOG(LogExoWorld, Log, TEXT("Con: SitSeat player %s stood up from seat structure=%d block=%d -> (%.0f, %.0f, %.0f)."),
		*PC->GetName(), Sid, Bidx, StandPos.X, StandPos.Y, StandPos.Z);
}

void UExoConstructionSubsystem::ValidateSeatedPlayers()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		if (!PC || !PC->IsSeated())
		{
			continue;
		}
		bool bValid = false;
		if (const TSharedPtr<FExoStructure> S = FindStructure(PC->GetSeatedStructureId()))
		{
			const int32 Bidx = PC->GetSeatedBlockIndex();
			if (S->Blocks.IsValidIndex(Bidx))
			{
				const FExoBlockInstance& Block = S->Blocks[Bidx];
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				bValid = Def && Def->Family == EExoBlockFamily::PilotSeat && Block.IsComplete();
			}
		}
		if (!bValid)
		{
			UE_LOG(LogExoWorld, Log, TEXT("Con: seated player %s lost the pilot seat (structure %d block %d) -> standing up."),
				*PC->GetName(), PC->GetSeatedStructureId(), PC->GetSeatedBlockIndex());
			StandUpFromSeat(PC);
		}
	}
}

void UExoConstructionSubsystem::UpdateSeatedRiders(const FExoStructure& S)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		if (!PC || !PC->IsSeated() || PC->GetSeatedStructureId() != S.Id)
		{
			continue;
		}
		const int32 Bidx = PC->GetSeatedBlockIndex();
		if (!S.Blocks.IsValidIndex(Bidx))
		{
			continue;
		}
		AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn());
		if (!Char)
		{
			continue;
		}
		const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[Bidx].DefId);
		// Stage 5.9: riders follow the actor's smoothed presentation frame (same frame as the local seat camera), not the raw 10 Hz state.
		FVector FrameOrigin = S.OriginCm;
		FQuat FrameRot = S.Rotation;
		if (const AExoStructureActor* Actor = StructureActors.FindRef(S.Id).Get())
		{
			if (IsValid(Actor) && Actor->HasSmoothedTransform())
			{
				FrameOrigin = Actor->GetSmoothedOriginCm();
				FrameRot = Actor->GetSmoothedRotation();
			}
		}
		FVector SeatEye = ExoVeh::ComputeSeatEyeFromFrame(S, S.Blocks[Bidx], Def, FrameOrigin, FrameRot);
		// Stage 6.0: a seat on a moving joint group (rotor / hinge / piston, incl. nested groups) follows the actor's
		// extrapolated structure-local joint delta: world = Frame * Delta(restLocal).
		if (const AExoStructureActor* JointActor = StructureActors.FindRef(S.Id).Get())
		{
			if (IsValid(JointActor) && JointActor->GetJointGroupCount() > 0)
			{
				const FTransform JointDelta = JointActor->GetJointBlockDelta(Bidx);
				const FVector LocalEye = FrameRot.UnrotateVector(SeatEye - FrameOrigin);
				SeatEye = FrameOrigin + FrameRot.RotateVector(JointDelta.TransformPosition(LocalEye));
			}
		}
		const double CamZ = static_cast<double>(Char->GetCrouchedCameraZ());
		const FVector Target(SeatEye.X, SeatEye.Y, SeatEye.Z - CamZ);
		if (FVector::DistSquared(Char->GetActorLocation(), Target) > 0.0004) // > 0.02 cm (avoid redundant teleports while still tracking smoothly)
		{
			Char->SetActorLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
		}
	}
}

// ============================================================================ Stage 5.9 high-rate vehicle loop + QA helpers
AExoStructureActor* UExoConstructionSubsystem::FindStructureActor(int32 StructureId) const
{
	return StructureActors.FindRef(StructureId).Get();
}

void UExoConstructionSubsystem::ResetVehicleLoopCaches()
{
	VehicleStepAccumulator.Reset();
	VehicleRuntimePushTime.Reset();
}

void UExoConstructionSubsystem::TickVehicles(float DeltaTime)
{
	if (!IsAuthority())
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
	const bool bTerrainReady = Chunks != nullptr && Chunks->IsWorldInitialized();
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	const bool bWaterReady = Water != nullptr && Water->IsWorldInitialized();
	auto TerrainAt = [Chunks, bTerrainReady](float XCm, float YCm, float& OutHeightCm) -> bool
	{
		if (!bTerrainReady)
		{
			return false;
		}
		const float H = Chunks->GetTerrainHeightCm(XCm, YCm);
		if (!FMath::IsFinite(H))
		{
			return false;
		}
		OutHeightCm = H;
		return true;
	};
	auto WaterAt = [Water, bWaterReady](float XCm, float YCm, float& OutSurfaceZcm) -> bool
	{
		if (!bWaterReady)
		{
			return false;
		}
		uint8 BodyType = 0;
		float SpeedCmS = 0.0f;
		return Water->GetColumnSurface(XCm, YCm, OutSurfaceZcm, BodyType, SpeedCmS) && FMath::IsFinite(OutSurfaceZcm);
	};

	const double FrameDt = FMath::Clamp(static_cast<double>(DeltaTime), 0.0, 0.1);
	if (FrameDt <= 0.0)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	const double FixedStep = static_cast<double>(ExoVeh::VehicleFixedStepSec);

	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		FExoStructure* S = Pair.Value.Get();
		if (!S || S->Blocks.Num() == 0)
		{
			continue;
		}
		bool bHasDriver = false;
		int32 SeatedSeatIndex = INDEX_NONE;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			const AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
			if (PC && PC->IsSeated() && PC->GetSeatedStructureId() == Pair.Key && S->Blocks.IsValidIndex(PC->GetSeatedBlockIndex()))
			{
				bHasDriver = true;
				SeatedSeatIndex = PC->GetSeatedBlockIndex();
				break;
			}
		}
		const int32 VehUnits = ExoVeh::RefreshVehicleBasics(*S, SeatedSeatIndex);
		if (VehUnits <= 0)
		{
			VehicleStepAccumulator.Remove(Pair.Key);
			VehicleRuntimePushTime.Remove(Pair.Key);
			LastVehicleSyncTime.Remove(Pair.Key);
			VehicleWasSyncing.Remove(Pair.Key);
			VehicleSyncDirtyStructures.Remove(Pair.Key);
			QaVehicleInputUntil.Remove(Pair.Key);
			continue;
		}
		S->bDynamic = true;
		S->bGrounded = false;
		const bool bTimedOut = (Now - S->Vehicle.LastInputTimeSec) > ExoVeh::InputTimeoutSec;
		const bool bQaOverride = QaVehicleInputUntil.Contains(Pair.Key) && Now <= QaVehicleInputUntil.FindRef(Pair.Key);
		if (bTimedOut || (!bHasDriver && !bQaOverride))
		{
			// No fresh input (or nobody seated): controls neutral, parking brake on (unmanned vehicles never roll away).
			S->Vehicle.Throttle = 0.0f;
			S->Vehicle.Steer = 0.0f;
			S->Vehicle.Brake = 1.0f;
		}

		double& Acc = VehicleStepAccumulator.FindOrAdd(Pair.Key);
		Acc += FrameDt;
		const FBox OldBounds = S->GetBoundsWorld();
		const FVector OldOrigin = S->OriginCm;
		const FQuat OldRotation = S->Rotation;
		int32 Steps = 0;
		while (Acc >= FixedStep && Steps < ExoVeh::VehicleMaxCatchupSteps)
		{
			Acc -= FixedStep;
			++Steps;
			ExoVeh::StepVehiclePhysics(*S, static_cast<float>(FixedStep), TerrainAt, SeatedSeatIndex, WaterAt);
		}
		if (Steps >= ExoVeh::VehicleMaxCatchupSteps)
		{
			Acc = 0.0; // drop backlog instead of spiralling (low FPS)
		}
		Acc = FMath::Min(Acc, FixedStep);
		const bool bMoved = !S->OriginCm.Equals(OldOrigin, 0.02) || !S->Rotation.Equals(OldRotation, 1.0e-5f);

		// Local presentation actor follows the 60 Hz simulation state; telemetry pushed at ~30 Hz.
		if (AExoStructureActor* LocalActor = StructureActors.FindRef(Pair.Key).Get())
		{
			if (IsValid(LocalActor))
			{
				if (bMoved || Steps > 0)
				{
					LocalActor->SetMotionTarget(S->OriginCm, S->Rotation, static_cast<float>(S->LinearVelocity.Size()), static_cast<float>(S->AngularVelocity.Size()));
				}
				// Stage 5.9 smoothness: telemetry is pushed every rendered frame (120 Hz sim state) so wheel spin / steer / travel
				// and the actor transform update every frame, never in 10-25 Hz steps.
				const double LastPush = VehicleRuntimePushTime.FindRef(Pair.Key);
				if (Steps > 0 || LastPush <= 0.0)
				{
					VehicleRuntimePushTime.Add(Pair.Key, Now);
					LocalActor->ApplyVehicleRuntime(*S);
				}
			}
		}

		if (Steps > 0)
		{
			// Seated riders (server proxies + host) follow the smoothed actor frame.
			UpdateSeatedRiders(*S);
			if (bMoved)
			{
				const FVector LastNotify = LastDynamicWaterNotifyOrigin.FindRef(Pair.Key);
				if ((S->OriginCm - LastNotify).SizeSquared() > FMath::Square(25.0))
				{
					LastDynamicWaterNotifyOrigin.Add(Pair.Key, S->OriginCm);
					FBox Affected = OldBounds;
					Affected += S->GetBoundsWorld();
					NotifyWaterConstructionChanged(Affected);
				}
			}
		}

		// VehicleSync at 25 Hz real time (transform + velocities + unit telemetry); one initial / dirty sync and one final sync on stop.
		const bool bInputsActive = FMath::Abs(S->Vehicle.Throttle) > 0.02f || FMath::Abs(S->Vehicle.Steer) > 0.02f || FMath::Abs(S->Vehicle.Brake) > 0.02f;
		const bool bSyncing = FMath::Abs(S->Vehicle.SpeedKmh) > 0.5f || S->LinearVelocity.Size() > 2.0f || S->AngularVelocity.Size() > 1.0f || bInputsActive || bMoved;
		const bool bDirtySync = VehicleSyncDirtyStructures.Contains(Pair.Key);
		const bool bEverSynced = LastVehicleSyncTime.Contains(Pair.Key);
		const double LastSync = LastVehicleSyncTime.FindRef(Pair.Key);
		const bool bWasSyncing = VehicleWasSyncing.FindRef(Pair.Key);
		const double SyncInterval = 1.0 / FMath::Max(1.0f, ExoVeh::SyncHz);
		bool bEmitSync = false;
		if (!bEverSynced || bDirtySync)
		{
			bEmitSync = true;
		}
		else if (bSyncing)
		{
			bEmitSync = (Now - LastSync) >= SyncInterval;
		}
		else if (bWasSyncing)
		{
			bEmitSync = true; // final sync when the vehicle comes to rest
		}
		if (bEmitSync)
		{
			LastVehicleSyncTime.Add(Pair.Key, Now);
			VehicleWasSyncing.Add(Pair.Key, bSyncing);
			VehicleSyncDirtyStructures.Remove(Pair.Key);
			EmitEvent(ExoVeh::MakeVehicleSyncEvent(*S));
		}
		else if (bSyncing)
		{
			VehicleWasSyncing.Add(Pair.Key, true);
		}
	}
}

void UExoConstructionSubsystem::QaVehicleTeleport(int32 StructureId, float Dx, float Dy, float Dz)
{
	if (!IsAuthority())
	{
		return;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return;
	}
	S->OriginCm += FVector(Dx, Dy, Dz);
	S->LinearVelocity = FVector::ZeroVector;
	S->AngularVelocity = FVector::ZeroVector;
	S->Vehicle.AppliedThrottle = 0.0f;
	S->Vehicle.AppliedSteer = 0.0f;
	S->Vehicle.AppliedBrake = 1.0f;
	S->Vehicle.SpeedKmh = 0.0f;
	MarkDynamicsDirty(StructureId);
	MarkDirty();
	VehicleSyncDirtyStructures.Add(StructureId);
	if (AExoStructureActor* Actor = StructureActors.FindRef(StructureId).Get())
	{
		if (IsValid(Actor) && Actor->HasSmoothedTransform())
		{
			Actor->SnapActorToTransform(S->OriginCm, S->Rotation);
		}
	}
	EmitEvent(ExoVeh::MakeVehicleSyncEvent(*S));
	UE_LOG(LogExoWorld, Log, TEXT("ExoVehTeleport: structure %d -> (%.1f, %.1f, %.1f)."), StructureId, S->OriginCm.X, S->OriginCm.Y, S->OriginCm.Z);
}

void UExoConstructionSubsystem::QaVehicleTrace(int32 StructureId, float Seconds)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (QaVehTraceSid != 0 && (StructureId == QaVehTraceSid || Seconds <= 0.0f))
	{
		if (QaVehTraceBuffer.Len() > 0)
		{
			FFileHelper::SaveStringToFile(QaVehTraceBuffer, *QaVehTracePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoVehTrace: stopped structure %d (%d frames, file %s)."), QaVehTraceSid, QaVehTraceBuffer.Len() > 0 ? 1 : 0, *QaVehTracePath);
		QaVehTraceSid = 0;
		QaVehTraceUntil = -1.0;
		QaVehTraceBuffer.Reset();
		if (Seconds <= 0.0f || StructureId == 0)
		{
			return;
		}
	}
	if (StructureId == 0 || Seconds <= 0.0f)
	{
		return;
	}
	QaVehTraceSid = StructureId;
	QaVehTraceStart = Now;
	QaVehTraceUntil = Now + static_cast<double>(Seconds);
	QaVehTracePath = FPaths::ProjectSavedDir() / TEXT("QA") / FString::Printf(TEXT("veh_trace_%d.csv"), StructureId);
	QaVehTraceBuffer = TEXT("t,sim_x,sim_y,sim_z,sim_yaw,sim_pitch,sim_roll,pred_x,pred_y,pred_z,pred_yaw,pred_pitch,pred_roll,actor_x,actor_y,actor_z,actor_yaw,actor_pitch,actor_roll,cam_x,cam_y,cam_z,cam_yaw,cam_pitch,vel_x,vel_y,vel_z,omega_x,omega_y,omega_z,in_seat\n");
	UE_LOG(LogExoWorld, Log, TEXT("ExoVehTrace: started structure %d for %.1f s -> %s (log lines 'ExoVehTrace: ...')."), StructureId, Seconds, *QaVehTracePath);
}

void UExoConstructionSubsystem::TickVehicleTrace(float DeltaTime)
{
	if (QaVehTraceSid == 0)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	const float T = static_cast<float>(Now - QaVehTraceStart);
	const TSharedPtr<FExoStructure> S = FindStructure(QaVehTraceSid);
	if (S.IsValid())
	{
		const FRotator SimR = S->Rotation.Rotator();
		FVector ActorLoc = S->OriginCm;
		FQuat ActorRot = S->Rotation;
		FVector PredLoc = S->OriginCm;
		FQuat PredRot = S->Rotation;
		if (const AExoStructureActor* Actor = StructureActors.FindRef(QaVehTraceSid).Get())
		{
			if (IsValid(Actor) && Actor->HasSmoothedTransform())
			{
				ActorLoc = Actor->GetSmoothedOriginCm();
				ActorRot = Actor->GetSmoothedRotation();
				PredLoc = Actor->GetMotionTargetOriginCm();
				PredRot = Actor->GetMotionTargetRotation();
			}
		}
		const FRotator ActorR = ActorRot.Rotator();
		const FRotator PredR = PredRot.Rotator();
		// Local camera: local player when seated in this structure (or controlling the actor's view), otherwise the pawn.
		FVector CamLoc = ActorLoc;
		FRotator CamR = ActorR;
		bool bSeatedHere = false;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
			if (!PC || !PC->IsLocalController())
			{
				continue;
			}
			bSeatedHere = PC->IsSeated() && PC->GetSeatedStructureId() == QaVehTraceSid;
			CamR = PC->GetControlRotation();
			if (const APawn* Pawn = PC->GetPawn())
			{
				CamLoc = Pawn->GetActorLocation();
			}
			break;
		}
		QaVehTraceBuffer += FString::Printf(TEXT("%.4f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d\n"),
			T, S->OriginCm.X, S->OriginCm.Y, S->OriginCm.Z, SimR.Yaw, SimR.Pitch, SimR.Roll,
			PredLoc.X, PredLoc.Y, PredLoc.Z, PredR.Yaw, PredR.Pitch, PredR.Roll,
			ActorLoc.X, ActorLoc.Y, ActorLoc.Z, ActorR.Yaw, ActorR.Pitch, ActorR.Roll,
			CamLoc.X, CamLoc.Y, CamLoc.Z, CamR.Yaw, CamR.Pitch,
			S->LinearVelocity.X, S->LinearVelocity.Y, S->LinearVelocity.Z, S->AngularVelocity.X, S->AngularVelocity.Y, S->AngularVelocity.Z,
			bSeatedHere ? 1 : 0);
		UE_LOG(LogExoWorld, Display, TEXT("ExoVehTrace: t=%.4f sim=(%.2f,%.2f,%.2f,%.2f,%.2f,%.2f) pred=(%.2f,%.2f,%.2f,%.2f,%.2f,%.2f) actor=(%.2f,%.2f,%.2f,%.2f,%.2f,%.2f) cam=(%.2f,%.2f,%.2f,%.2f,%.2f) simv=(%.2f,%.2f,%.2f) angv=(%.2f,%.2f,%.2f) seat=%d"),
			T, S->OriginCm.X, S->OriginCm.Y, S->OriginCm.Z, SimR.Yaw, SimR.Pitch, SimR.Roll,
			PredLoc.X, PredLoc.Y, PredLoc.Z, PredR.Yaw, PredR.Pitch, PredR.Roll,
			ActorLoc.X, ActorLoc.Y, ActorLoc.Z, ActorR.Yaw, ActorR.Pitch, ActorR.Roll,
			CamLoc.X, CamLoc.Y, CamLoc.Z, CamR.Yaw, CamR.Pitch,
			S->LinearVelocity.X, S->LinearVelocity.Y, S->LinearVelocity.Z, S->AngularVelocity.X, S->AngularVelocity.Y, S->AngularVelocity.Z,
			bSeatedHere ? 1 : 0);
	}
	if (Now >= QaVehTraceUntil)
	{
		if (QaVehTraceBuffer.Len() > 0)
		{
			FFileHelper::SaveStringToFile(QaVehTraceBuffer, *QaVehTracePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoVehTrace: finished structure %d -> %s."), QaVehTraceSid, *QaVehTracePath);
		QaVehTraceSid = 0;
		QaVehTraceUntil = -1.0;
		QaVehTraceBuffer.Reset();
	}
}

void UExoConstructionSubsystem::TickDynamics(float Dt)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
	const bool bTerrainReady = Chunks != nullptr && Chunks->IsWorldInitialized();
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	const bool bWaterReady = Water != nullptr && Water->IsWorldInitialized();
	auto TerrainAt = [Chunks, bTerrainReady](float XCm, float YCm, float& OutHeightCm) -> bool
	{
		if (!bTerrainReady)
		{
			return false;
		}
		const float H = Chunks->GetTerrainHeightCm(XCm, YCm);
		if (!FMath::IsFinite(H))
		{
			return false;
		}
		OutHeightCm = H;
		return true;
	};
	auto WaterAt = [Water, bWaterReady](float XCm, float YCm, float& OutSurfaceZcm) -> bool
	{
		if (!bWaterReady)
		{
			return false;
		}
		uint8 BodyType = 0;
		float SpeedCmS = 0.0f;
		return Water->GetColumnSurface(XCm, YCm, OutSurfaceZcm, BodyType, SpeedCmS) && FMath::IsFinite(OutSurfaceZcm);
	};

	DynamicsMassRefreshAccumulator += static_cast<double>(Dt);
	const bool bPeriodicMassRefresh = DynamicsMassRefreshAccumulator >= 0.5; // ~2 Hz (inventory changes from industry/item network)
	if (bPeriodicMassRefresh)
	{
		DynamicsMassRefreshAccumulator = 0.0;
	}
	DynamicsClassifyAccumulator += static_cast<double>(Dt);
	const bool bPeriodicClassify = DynamicsClassifyAccumulator >= 0.5;
	if (bPeriodicClassify)
	{
		DynamicsClassifyAccumulator = 0.0;
		// Stage 5.4: seated players periodically validated (~2 Hz) in case the seat block changed under them.
		ValidateSeatedPlayers();
	}
	const bool bClassifyAll = bDynamicsClassifyAll || bPeriodicClassify;
	bDynamicsClassifyAll = false;

	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		FExoStructure* S = Pair.Value.Get();
		if (!S || S->Blocks.Num() == 0)
		{
			continue;
		}
		const bool bDirty = DynamicsDirtyStructures.Contains(Pair.Key);
		if (bPeriodicMassRefresh || bDirty || S->TotalMassKg <= 0.0f)
		{
			ExoDyn::RecomputeMassProperties(*S);
		}

		// ================================================================ Stage 5.6/5.9: vehicle structures (wheels / tracks)
		// 10 Hz bookkeeping only: RefreshVehicleBasics + seated-driver input decay / parking brake. Physics, riders, actor
		// follow and VehicleSync are driven by UExoConstructionSubsystem::TickVehicles (60 Hz fixed step, 25 Hz sync).
		{
			bool bHasDriver = false;
			int32 SeatedSeatIndex = INDEX_NONE;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				const AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
				if (PC && PC->IsSeated() && PC->GetSeatedStructureId() == Pair.Key && S->Blocks.IsValidIndex(PC->GetSeatedBlockIndex()))
				{
					bHasDriver = true;
					SeatedSeatIndex = PC->GetSeatedBlockIndex();
					break;
				}
			}
			const int32 VehUnits = ExoVeh::RefreshVehicleBasics(*S, SeatedSeatIndex);
			if (VehUnits > 0)
			{
				S->bDynamic = true;
				S->bGrounded = false;
				const double Now = World->GetTimeSeconds();
				const bool bTimedOut = (Now - S->Vehicle.LastInputTimeSec) > ExoVeh::InputTimeoutSec;
				const bool bQaOverride = QaVehicleInputUntil.Contains(Pair.Key) && Now <= QaVehicleInputUntil.FindRef(Pair.Key);
				if (bTimedOut || (!bHasDriver && !bQaOverride))
				{
					S->Vehicle.Throttle = 0.0f;
					S->Vehicle.Steer = 0.0f;
					S->Vehicle.Brake = 1.0f;
				}
				continue;
			}
			LastVehicleSyncTime.Remove(Pair.Key);
			VehicleWasSyncing.Remove(Pair.Key);
			VehicleSyncDirtyStructures.Remove(Pair.Key);
			QaVehicleInputUntil.Remove(Pair.Key);
		}

		// ---- grounded / dynamic classification (Stage 5.8: static structures stay static only while physically supportable)
		if (!S->bDynamic)
		{
			if (bDirty || bClassifyAll)
			{
				bool bTerrainKnown = false;
				const bool bGrounded = ExoDyn::IsStructureGrounded(*S, TerrainAt, ExoDyn::GroundToleranceCm, bTerrainKnown);
				bool bStable = true;
				if (bGrounded && bTerrainKnown)
				{
					// Stage 5.8: the CoM projection must lie inside the (shrunk) support polygon of the terrain-touching block corners
					// and the contact slope must not exceed the friction angle. Unknown terrain keeps the structure static.
					bool bSupportKnown = false;
					bStable = ExoDyn::IsStructureStaticallyStable(*S, TerrainAt, ExoDyn::SupportContactToleranceCm, bSupportKnown);
				}
				if (!bGrounded || !bStable)
				{
					// Wake: unsupported / unstable -> dynamic with ZERO initial velocity; the contact solver tips / slides it naturally.
					S->bGrounded = false;
					S->bDynamic = true;
					S->LinearVelocity = FVector::ZeroVector;
					S->AngularVelocity = FVector::ZeroVector;
					S->DynamicsRestTimeSec = 0.0f;
					UE_LOG(LogExoWorld, Log, TEXT("Con: structure %d became DYNAMIC (mass %.1f kg, buoyancy %.0f cm3, grounded=%d stable=%d)"), S->Id, S->TotalMassKg, S->BuoyancyVolumeCm3, bGrounded ? 1 : 0, bStable ? 1 : 0);
					BroadcastStructureSync(S->Id);
				}
				else
				{
					S->bGrounded = true;
				}
			}
			if (!S->bDynamic)
			{
				continue;
			}
			// (a DYNAMIC structure is converted back to grounded only by the solver's resting result below — never at first touch.)
		}

		// ---- dynamic: Stage 5.8 rigid-body step (adaptive substeps, PGS terrain/solid contacts, exact buoyancy)
		const FBox OldBounds = S->GetBoundsWorld();
		const FVector OldOrigin = S->OriginCm;
		const FQuat OldRotation = S->Rotation;
		// Stage 5.4: the buoyancy water surface is sampled on a ring 2.5 m outside the structure bounds. RIVERS' watertight
		// construction treats the structure's own cells as solid walls (their water is displaced), so sampling the
		// structure's own columns would read dry cells once it enters the water. The ring sees the surrounding free surface.
		// Stage 5.8: the 8 ring samples are fitted with a plane z = a + b*x + c*y by least squares (>= 3 valid samples, gradient
		// clamped to +-ExoDyn::MaxWaterPlaneSlope; flat average fallback), so a sloped free surface tilts the displaced-water
		// plane used by the exact block clipping in ExoDyn::ComputeBuoyancy / StepDynamicPhysics.
		auto WaterAtForStructure = [&WaterAt, &OldBounds](float XCm, float YCm, float& OutSurfaceZcm) -> bool
		{
			if (!OldBounds.IsValid)
			{
				return false;
			}
			const double CX = (OldBounds.Min.X + OldBounds.Max.X) * 0.5;
			const double CY = (OldBounds.Min.Y + OldBounds.Max.Y) * 0.5;
			const double M = 250.0;
			const double X0 = OldBounds.Min.X - M;
			const double X1 = OldBounds.Max.X + M;
			const double Y0 = OldBounds.Min.Y - M;
			const double Y1 = OldBounds.Max.Y + M;
			const double Pts[8][2] = { {X0, CY}, {X1, CY}, {CX, Y0}, {CX, Y1}, {X0, Y0}, {X1, Y0}, {X0, Y1}, {X1, Y1} };
			int32 Count = 0;
			double Sx = 0.0, Sy = 0.0, Sz = 0.0, Sxx = 0.0, Sxy = 0.0, Syy = 0.0, Sxz = 0.0, Syz = 0.0;
			for (int32 p = 0; p < 8; ++p)
			{
				float Z = 0.0f;
				if (WaterAt(static_cast<float>(Pts[p][0]), static_cast<float>(Pts[p][1]), Z) && FMath::IsFinite(Z))
				{
					const double x = Pts[p][0], y = Pts[p][1], z = static_cast<double>(Z);
					++Count;
					Sx += x; Sy += y; Sz += z;
					Sxx += x * x; Sxy += x * y; Syy += y * y;
					Sxz += x * z; Syz += y * z;
				}
			}
			if (Count == 0)
			{
				return false;
			}
			const double Mx = Sx / Count, My = Sy / Count, Mz = Sz / Count;
			double B = 0.0, C = 0.0;
			if (Count >= 3)
			{
				const double Cxx = Sxx - Count * Mx * Mx;
				const double Cyy = Syy - Count * My * My;
				const double Cxy = Sxy - Count * Mx * My;
				const double Cxz = Sxz - Count * Mx * Mz;
				const double Cyz = Syz - Count * My * Mz;
				const double Det = Cxx * Cyy - Cxy * Cxy;
				const double Scale = (Cxx + Cyy) * (Cxx + Cyy);
				if (FMath::Abs(Det) > 1.0e-6 * FMath::Max(1.0, Scale) && FMath::IsFinite(Det))
				{
					B = (Cxz * Cyy - Cyz * Cxy) / Det;
					C = (Cyz * Cxx - Cxz * Cxy) / Det;
				}
			}
			const double MaxSlope = static_cast<double>(ExoDyn::MaxWaterPlaneSlope);
			B = FMath::Clamp(B, -MaxSlope, MaxSlope);
			C = FMath::Clamp(C, -MaxSlope, MaxSlope);
			const double A = Mz - B * Mx - C * My;
			const double Z = A + B * static_cast<double>(XCm) + C * static_cast<double>(YCm);
			if (!FMath::IsFinite(Z))
			{
				return false;
			}
			OutSurfaceZcm = static_cast<float>(Z);
			return true;
		};
		// Stage 5.8 structure-vs-structure landing: cache the top faces of nearby OTHER structures' physical blocks once per tick.
		// A falling structure's block sample points then collide with those top faces (flat +Z normal contact) instead of passing through.
		TArray<ExoDyn::FSolidTopFace> SolidTopFaces;
		if (Structures.Num() > 1)
		{
			const FBox QueryBounds = OldBounds.ExpandBy(FVector(1200.0, 1200.0, 2500.0));
			for (const TPair<int32, TSharedPtr<FExoStructure>>& OtherPair : Structures)
			{
				if (OtherPair.Key == Pair.Key || !OtherPair.Value.IsValid() || OtherPair.Value->Blocks.Num() == 0)
				{
					continue;
				}
				const FBox OtherBounds = OtherPair.Value->GetBoundsWorld();
				if (!OtherBounds.IsValid || !OtherBounds.Intersect(QueryBounds))
				{
					continue;
				}
				ExoDyn::AppendStructureTopFaces(*OtherPair.Value, SolidTopFaces);
			}
		}
		auto SolidTopAt = [&SolidTopFaces](float XCm, float YCm, float MaxZCm, float& OutTopZcm) -> bool
		{
			return SolidTopFaces.Num() > 0 && ExoDyn::QuerySolidTopAt(SolidTopFaces, XCm, YCm, MaxZCm, OutTopZcm);
		};
		// One call per tick: StepDynamicPhysics splits Dt into adaptive substeps (<= TargetSubstepDt, clamped to MaxSubstepsPerCall,
		// each <= MaxSubstepDt). It returns true only when the structure is RESTING on solid ground (terrain contact + low speeds for
		// RestHoldTimeSec); sliding / tumbling / bouncing bodies keep simulating.
		const bool bRestingOnSolid = ExoDyn::StepDynamicPhysics(*S, TerrainAt, WaterAtForStructure, Dt, SolidTopAt);

		if (bRestingOnSolid)
		{
			bool bTerrainKnown = false;
			if (ExoDyn::IsStructureGrounded(*S, TerrainAt, ExoDyn::GroundToleranceCm, bTerrainKnown) && bTerrainKnown)
			{
				bool bSupportKnown = false;
				const bool bStable = ExoDyn::IsStructureStaticallyStable(*S, TerrainAt, ExoDyn::SupportContactToleranceCm, bSupportKnown);
				if (bStable)
				{
					// Landed and physically settled: static again, keep the resting OriginCm/Rotation, zero velocities, resync + water masks.
					S->bGrounded = true;
					S->bDynamic = false;
					S->LinearVelocity = FVector::ZeroVector;
					S->AngularVelocity = FVector::ZeroVector;
					S->DynamicsRestTimeSec = 0.0f;
					ExoDyn::ClearBuoyancy(*S);
					UE_LOG(LogExoWorld, Log, TEXT("Con: structure %d landed -> GROUNDED (mass %.1f kg, origin %.1f, %.1f, %.1f)"), S->Id, S->TotalMassKg, S->OriginCm.X, S->OriginCm.Y, S->OriginCm.Z);
					NotifyWaterConstructionChanged(S->GetBoundsWorld());
					BroadcastStructureSync(S->Id);
					LastMotionSyncOrigin.Remove(Pair.Key);
					LastMotionSyncRotation.Remove(Pair.Key);
					LastDynamicWaterNotifyOrigin.Remove(Pair.Key);
					continue;
				}
			}
			// Resting on another structure's top face (terrain not reached): stays dynamic but motionless (zero velocities); if the
			// support is later removed it simply falls, and the next solver pass picks a new resting contact.
		}

		const bool bMoved = !S->OriginCm.Equals(OldOrigin, 0.02) || !S->Rotation.Equals(OldRotation, 1.0e-5f);
		if (bMoved)
		{
			// Seated players ride the moving structure.
			UpdateSeatedRiders(*S);
			// Local authority actor follows the simulated transform (EmitEvent does not echo to the listen host / standalone).
			if (AExoStructureActor* LocalActor = StructureActors.FindRef(Pair.Key).Get())
			{
				if (IsValid(LocalActor))
				{
					LocalActor->SetMotionTarget(S->OriginCm, S->Rotation, static_cast<float>(S->LinearVelocity.Size()), static_cast<float>(S->AngularVelocity.Size()));
				}
			}
		}

		// Motion sync ~10 Hz, only when the transform actually changed (or the body is still visibly moving).
		const FVector LastOrigin = LastMotionSyncOrigin.FindRef(Pair.Key);
		const FQuat LastRotation = LastMotionSyncRotation.FindRef(Pair.Key);
		const bool bChangedEnough = !S->OriginCm.Equals(LastOrigin, 0.15) || !S->Rotation.Equals(LastRotation, 2.0e-4f) || S->LinearVelocity.Size() > 2.0f;
		if (bChangedEnough)
		{
			LastMotionSyncOrigin.Add(Pair.Key, S->OriginCm);
			LastMotionSyncRotation.Add(Pair.Key, S->Rotation);
			EmitEvent(ExoDyn::MakeMotionSyncEvent(*S));
		}
		if (bMoved)
		{
			// Stage 5.3: moving solids change the water construction masks; throttled to every 25 cm of travel so a bobbing
			// dynamic structure does not churn the water cells every tick (landing/grounding always notifies above).
			const FVector LastNotify = LastDynamicWaterNotifyOrigin.FindRef(Pair.Key);
			if ((S->OriginCm - LastNotify).SizeSquared() > FMath::Square(25.0))
			{
				LastDynamicWaterNotifyOrigin.Add(Pair.Key, S->OriginCm);
				FBox Affected = OldBounds;
				Affected += S->GetBoundsWorld();
				NotifyWaterConstructionChanged(Affected);
			}
		}
	}
	DynamicsDirtyStructures.Reset();
}

// ============================================================================ merge / split helpers
int32 UExoConstructionSubsystem::MergeAdjacentStructures(int32 StructureId)
{
	TSharedPtr<FExoStructure> Start = FindStructure(StructureId);
	if (!Start.IsValid())
	{
		return StructureId;
	}

	// BFS over structures: two structures join when their lattices coincide and any blocks face-touch.
	TSet<int32> Group;
	TArray<int32> Queue;
	Group.Add(StructureId);
	Queue.Add(StructureId);
	for (int32 qi = 0; qi < Queue.Num(); ++qi)
	{
		const TSharedPtr<FExoStructure> Cur = FindStructure(Queue[qi]);
		if (!Cur.IsValid())
		{
			continue;
		}
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			if (Group.Contains(Pair.Key) || !Pair.Value.IsValid())
			{
				continue;
			}
			FIntVector Offset;
			if (!ExoStructureOps::CanMergeStructures(*Cur, *Pair.Value, Offset))
			{
				continue;
			}
			if (ExoStructureOps::AreStructuresTouching(*Cur, *Pair.Value, Offset))
			{
				Group.Add(Pair.Key);
				Queue.Add(Pair.Key);
			}
		}
	}

	if (Group.Num() <= 1)
	{
		BroadcastStructureSync(StructureId);
		// Stage 5.3: single structure (possibly with a freshly placed block) -> re-read its solids in the water simulation.
		if (const TSharedPtr<FExoStructure> Cur = FindStructure(StructureId))
		{
			NotifyWaterConstructionChanged(Cur->GetBoundsWorld());
			MarkDynamicsDirty(StructureId); // Stage 5.4
		}
		return StructureId;
	}

	TArray<int32> Ids = Group.Array();
	Ids.Sort();
	const int32 KeeperId = Ids[0];
	TSharedPtr<FExoStructure> Keeper = FindStructure(KeeperId);
	if (!Keeper.IsValid())
	{
		return StructureId;
	}

	TArray<int32> Absorbed;
	for (int32 i = 1; i < Ids.Num(); ++i)
	{
		const TSharedPtr<FExoStructure> Other = FindStructure(Ids[i]);
		if (!Other.IsValid())
		{
			continue;
		}
		FIntVector Offset = FIntVector::ZeroValue;
		if (!ExoStructureOps::CanMergeStructures(*Keeper, *Other, Offset))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Con: Merge skipped structure %d: incompatible lattice with keeper %d."), Ids[i], KeeperId);
			continue;
		}
		// Stage 5.2: merged structures keep the keeper's respawn point (or adopt the absorbed one when the keeper has none)
		// and the union of the per-player permission lists.
		if (Other->bHasRespawnPoint && !Keeper->bHasRespawnPoint)
		{
			Keeper->bHasRespawnPoint = true;
			Keeper->RespawnLocationCm = Other->RespawnLocationCm;
		}
		for (const int32 AllowedPid : Other->AllowedUsePlayers)
		{
			if (AllowedPid > 0 && !Keeper->AllowedUsePlayers.Contains(AllowedPid))
			{
				Keeper->AllowedUsePlayers.Add(AllowedPid);
			}
		}
		for (const int32 AllowedPid : Other->AllowedBuildPlayers)
		{
			if (AllowedPid > 0 && !Keeper->AllowedBuildPlayers.Contains(AllowedPid))
			{
				Keeper->AllowedBuildPlayers.Add(AllowedPid);
			}
		}
		Keeper->AllowedUsePlayers.Sort();
		Keeper->AllowedBuildPlayers.Sort();
		ExoStructureOps::MergeBlocksInto(*Keeper, *Other, Offset);
		Absorbed.Add(Ids[i]);
	}
	Keeper->Version++;
	ExoPower::RebuildComponents(*Keeper);
	MarkDirty();

	for (const int32 Id : Absorbed)
	{
		Structures.Remove(Id);
		DestroyStructureActor(Id);
		SyncedActorVersions.Remove(Id);
		FExoConEvent RemovedEv;
		RemovedEv.Type = static_cast<uint8>(EExoConEventType::StructureRemoved);
		RemovedEv.GridId = Id;
		EmitEvent(RemovedEv);
	}
	// Stage 5.3: the merged keeper footprint (keeper + absorbed blocks) is re-read by the water simulation.
	NotifyWaterConstructionChanged(Keeper->GetBoundsWorld());
	MarkDynamicsDirty(KeeperId); // Stage 5.4
	// Stage 5.4: seated players whose seat structure was absorbed lose their seat (stand up automatically).
	ValidateSeatedPlayers();
	UE_LOG(LogExoWorld, Log, TEXT("Con: Merge structures [%s] -> keeper=%d blocks=%d."),
		*FString::JoinBy(Absorbed, TEXT(","), [](int32 Id) { return FString::FromInt(Id); }), KeeperId, Keeper->Blocks.Num());
	BroadcastStructureSync(KeeperId);
	return KeeperId;
}

// ============================================================================ simulation / tick
void UExoConstructionSubsystem::SimTick(float Dt)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	ExoPower::FExoPowerEnv Env = BuildPowerEnv(World);
	// Stage 5.2: real wind speed for wind turbines (default 6 m/s when no wind subsystem is available).
	if (const UExoWindSubsystem* Wind = UExoWindSubsystem::Get(World))
	{
		const float SpeedMps = Wind->GetWindState().SpeedMetersPerSecond;
		if (FMath::IsFinite(SpeedMps))
		{
			Env.WindSpeedMps = FMath::Max(0.0f, SpeedMps);
		}
	}
	// Stage 5.8 (POWER-GEN): world samplers for the power tick — water columns for hydro generators (live/baseline water
	// surface + current) and terrain height for wind hub-height shear relative to the ground.
	{
		UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(World);
		const bool bWaterReady = Water != nullptr && Water->IsWorldInitialized();
		Env.WaterColumnAt = [Water, bWaterReady](float XCm, float YCm, float& OutSurfaceZcm, float& OutSpeedCmS) -> bool
		{
			if (!bWaterReady)
			{
				return false;
			}
			uint8 BodyType = 0;
			return Water->GetColumnSurface(XCm, YCm, OutSurfaceZcm, BodyType, OutSpeedCmS) && FMath::IsFinite(OutSurfaceZcm);
		};
		UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
		const bool bTerrainReady = Chunks != nullptr && Chunks->IsWorldInitialized();
		Env.GroundZAt = [Chunks, bTerrainReady](float XCm, float YCm, float& OutGroundZcm) -> bool
		{
			if (!bTerrainReady)
			{
				return false;
			}
			const float HeightCm = Chunks->GetTerrainHeightCm(XCm, YCm);
			if (!FMath::IsFinite(HeightCm))
			{
				return false;
			}
			OutGroundZcm = HeightCm;
			return true;
		};
	}
	for (TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		const TSharedPtr<FExoStructure> Ptr = Pair.Value;
		if (!Ptr.IsValid() || Ptr->Blocks.Num() == 0)
		{
			continue;
		}
		FExoStructure& S = *Ptr;
		ExoPower::TickStructure(S, Env, Dt);
		ExoIndustrySim::TickStructure(S, Dt);
		ExoItemNetwork::TickStructure(S, Dt);
	}
	// Stage 5.4: dynamic structures (mass / CoM refresh, grounding classification, buoyancy physics, motion sync).
	TickDynamics(Dt);
}

void UExoConstructionSubsystem::TickAuthority(float DeltaTime, AExoWorldManager* Manager)
{
	UWorld* World = GetWorld();
	if (!World || !Manager)
	{
		return;
	}
	const uint32 WorldKey = HashCombine(Manager->GetWorldSeed(), GetTypeHash(Manager->GetSaveSlot()));
	if (!bAuthorityLoaded)
	{
		bAuthorityLoaded = true;
		CachedWorldKey = WorldKey;
		ExoBlocks::EnsureInit();
		ExoIndustry::EnsureInit();
		LoadFromDisk();
	}
	else if (WorldKey != CachedWorldKey)
	{
		// World regenerated (ExoSeed / ExoResetWorld): drop the previous world's structures and load the new save slot.
		CachedWorldKey = WorldKey;
		bDirtySave = false;
		SaveAccumulator = 0.0;
		SimAccumulator = 0.0;
		bWaterInitNotified = false; // Stage 5.3: new world -> re-push all structures to the water simulation once it is up
		// Stage 5.4: forget per-structure dynamics caches of the old world.
		DynamicsDirtyStructures.Reset();
		LastMotionSyncOrigin.Reset();
		LastMotionSyncRotation.Reset();
		LastDynamicWaterNotifyOrigin.Reset();
		// Stage 5.6: forget per-structure vehicle sync/QA caches of the old world.
		LastVehicleSyncTime.Reset();
		VehicleWasSyncing.Reset();
		VehicleSyncDirtyStructures.Reset();
		QaVehicleInputUntil.Reset();
		ResetVehicleLoopCaches();
		// Stage 6.0: forget per-structure joint caches of the old world.
		JointGraphs.Reset();
		JointGraphSignatures.Reset();
		LastJointSyncTime.Reset();
		JointWasMoving.Reset();
		JointTickAccumulator = 0.0;
		bDynamicsClassifyAll = true;
		UE_LOG(LogExoWorld, Log, TEXT("Con: world key changed -> reloading structures for slot '%s'."), *Manager->GetSaveSlot());
		LoadFromDisk();
	}

	// ---- power / industry / item simulation at 10 Hz
	SimAccumulator += static_cast<double>(DeltaTime);
	int32 Steps = 0;
	while (SimAccumulator >= GConSimStepSeconds && Steps < 5)
	{
		SimAccumulator -= GConSimStepSeconds;
		++Steps;
		SimTick(static_cast<float>(GConSimStepSeconds));
	}
	if (Steps >= 5)
	{
		SimAccumulator = 0.0; // drop backlog instead of spiralling
	}

	// ---- Stage 5.9: high-rate fixed-step (1/60 s) vehicle simulation every frame with the real frame DeltaTime
	TickVehicles(static_cast<float>(DeltaTime));

	// ---- Stage 6.0: mechanism simulation (rotors / pistons / hinges) at 20 Hz; StructureSync throttled while moving
	{
		JointTickAccumulator += static_cast<double>(DeltaTime);
		const double JointFixed = 1.0 / static_cast<double>(ExoJoints::JointTickHz);
		int32 JointSteps = 0;
		while (JointTickAccumulator >= JointFixed && JointSteps < 4)
		{
			JointTickAccumulator -= JointFixed;
			++JointSteps;
			TickJoints(static_cast<float>(JointFixed));
		}
		if (JointSteps >= 4)
		{
			JointTickAccumulator = 0.0; // drop backlog instead of spiralling
		}
	}

	// ---- 2 Hz state sync for structures with functional blocks (power / machine / inventory snapshots)
	const double Now = FPlatformTime::Seconds();
	if (Now - LastPowerSyncTime >= GConPowerSyncInterval)
	{
		LastPowerSyncTime = Now;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			const TSharedPtr<FExoStructure>& S = Pair.Value;
			if (!S.IsValid())
			{
				continue;
			}
			bool bHasFunctional = false;
			for (const FExoBlockInstance& Block : S->Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				if (Def && Def->bFunctional)
				{
					bHasFunctional = true;
					break;
				}
			}
			if (bHasFunctional)
			{
				BroadcastStructureSync(Pair.Key);
			}
		}
	}

	// ---- visual actors follow the structure block/stage version
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		const TSharedPtr<FExoStructure>& S = Pair.Value;
		if (!S.IsValid())
		{
			continue;
		}
		const uint32 SyncedVersion = SyncedActorVersions.FindRef(Pair.Key);
		const AExoStructureActor* Actor = StructureActors.FindRef(Pair.Key).Get();
		if (!IsValid(Actor) || SyncedVersion != S->Version)
		{
			SyncStructureActor(Pair.Key);
		}
	}
	if (Now - LastPruneTime >= GConPruneInterval)
	{
		LastPruneTime = Now;
		PruneStaleActors();
	}

	// ---- throttled persistence
	SaveAccumulator += static_cast<double>(DeltaTime);
	if (bDirtySave && SaveAccumulator >= GConSaveInterval)
	{
		SaveAccumulator = 0.0;
		SaveToDisk();
	}
}

void UExoConstructionSubsystem::TickClient(float DeltaTime, AExoWorldManager* Manager)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	// World changed under us (ExoSeed / ExoResetWorld): forget client state and request the new world's structures.
	const uint32 WorldKey = HashCombine(Manager ? Manager->GetWorldSeed() : 0u, GetTypeHash(Manager ? Manager->GetSaveSlot() : FString()));
	if (CachedWorldKey != WorldKey)
	{
		const bool bFirst = (CachedWorldKey == 0);
		CachedWorldKey = WorldKey;
		if (!bFirst)
		{
			for (const TPair<int32, TWeakObjectPtr<AExoStructureActor>>& Pair : StructureActors)
			{
				if (AExoStructureActor* Actor = Pair.Value.Get())
				{
					if (IsValid(Actor))
					{
						Actor->Destroy();
					}
				}
			}
			StructureActors.Reset();
			SyncedActorVersions.Reset();
			Structures.Reset();
			NextStructureId = 1;
			bClientGotState = false;
			bClientSyncRequested = false;
			ClientSyncStartTime = -1.0;
			LastSyncRequestTime = -100.0;
			bWaterInitNotified = false; // Stage 5.3: new world -> re-push all synced structures to the water simulation
			// Stage 5.4: forget per-structure dynamics caches of the old world.
			DynamicsDirtyStructures.Reset();
			LastMotionSyncOrigin.Reset();
			LastMotionSyncRotation.Reset();
			LastDynamicWaterNotifyOrigin.Reset();
			ResetVehicleLoopCaches();
			JointGraphs.Reset();
			JointGraphSignatures.Reset();
			LastJointSyncTime.Reset();
			JointWasMoving.Reset();
			JointTickAccumulator = 0.0;
			bDynamicsClassifyAll = true;
		}
	}
	const double Now = FPlatformTime::Seconds();
	if (ClientSyncStartTime < 0.0)
	{
		ClientSyncStartTime = Now;
	}
	if (!bClientGotState && Now - ClientSyncStartTime > GConClientSyncTimeoutSeconds)
	{
		// Nothing arrived in time (e.g. server has no structures): stop retrying.
		bClientGotState = true;
		bClientSyncRequested = true;
		UE_LOG(LogExoWorld, Log, TEXT("Con: client sync timed out after %.0f s."), GConClientSyncTimeoutSeconds);
	}
	if (bClientGotState)
	{
		return;
	}
	if (Now - LastSyncRequestTime < GConClientSyncRetrySeconds)
	{
		return;
	}
	// Local player controller asks the server for one StructureSync per structure (retry every 2 s until first event / 8 s).
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
		if (PC && PC->IsLocalController())
		{
			LastSyncRequestTime = Now;
			bClientSyncRequested = true;
			PC->Server_ConSyncRequest();
			break;
		}
	}
}

// ============================================================================ actors
void UExoConstructionSubsystem::SyncStructureActor(int32 StructureId)
{
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		// Dedicated servers have no visuals: skip actor/mesh creation entirely.
		SyncedActorVersions.Add(StructureId, FindStructure(StructureId).IsValid() ? FindStructure(StructureId)->Version : 0);
		return;
	}
	const TSharedPtr<FExoStructure> S = FindStructure(StructureId);
	if (!S.IsValid())
	{
		return;
	}
	AExoStructureActor* Actor = StructureActors.FindRef(StructureId).Get();
	if (!IsValid(Actor))
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.ObjectFlags |= RF_Transient;
		Actor = World->SpawnActor<AExoStructureActor>(AExoStructureActor::StaticClass(), FTransform(S->Rotation, S->OriginCm), Params);
		if (!Actor)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Con: failed to spawn structure actor for structure %d."), StructureId);
			return;
		}
		StructureActors.Add(StructureId, Actor);
	}
	Actor->SyncFromStructure(*S);
	// Stage 5.6: push the latest vehicle telemetry right after snapshot/sync (wheels, steering, suspension, track rollers).
	Actor->ApplyVehicleRuntime(*S);
	SyncedActorVersions.Add(StructureId, S->Version);
}

void UExoConstructionSubsystem::DestroyStructureActor(int32 StructureId)
{
	if (const TWeakObjectPtr<AExoStructureActor>* Found = StructureActors.Find(StructureId))
	{
		if (AExoStructureActor* Actor = Found->Get())
		{
			if (IsValid(Actor))
			{
				Actor->Destroy();
			}
		}
		StructureActors.Remove(StructureId);
	}
	SyncedActorVersions.Remove(StructureId);
}

void UExoConstructionSubsystem::SyncAllActors()
{
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		SyncStructureActor(Pair.Key);
	}
	PruneStaleActors();
}

void UExoConstructionSubsystem::PruneStaleActors()
{
	TArray<int32> Stale;
	for (const TPair<int32, TWeakObjectPtr<AExoStructureActor>>& Pair : StructureActors)
	{
		if (!Structures.Contains(Pair.Key) || !Pair.Value.IsValid())
		{
			Stale.Add(Pair.Key);
		}
	}
	for (const int32 Id : Stale)
	{
		DestroyStructureActor(Id);
	}
}

// ============================================================================ persistence
bool UExoConstructionSubsystem::SaveToDisk()
{
	if (!IsAuthority())
	{
		return false;
	}
	UWorld* World = GetWorld();
	AExoWorldManager* Manager = World ? AExoWorldManager::Find(World) : nullptr;
	if (!Manager)
	{
		return false;
	}
	const FString Slot = Manager->GetSaveSlot();
	const bool bOk = ExoConPersist::Save(*this, Slot);
	if (bOk)
	{
		bDirtySave = false;
		SaveAccumulator = 0.0;
		UE_LOG(LogExoWorld, Verbose, TEXT("Con: SaveToDisk slot='%s' structures=%d."), *Slot, Structures.Num());
	}
	else
	{
		UE_LOG(LogExoWorld, Warning, TEXT("Con: SaveToDisk FAILED slot='%s' structures=%d."), *Slot, Structures.Num());
	}
	return bOk;
}

bool UExoConstructionSubsystem::LoadFromDisk()
{
	if (!IsAuthority())
	{
		return false;
	}
	UWorld* World = GetWorld();
	AExoWorldManager* Manager = World ? AExoWorldManager::Find(World) : nullptr;
	if (!Manager)
	{
		return false;
	}
	const FString Slot = Manager->GetSaveSlot();

	TArray<TSharedPtr<FExoStructure>> Loaded;
	ExoConPersist::ParseFile(Slot, Loaded);

	// ---- replace current state
	for (TPair<int32, TWeakObjectPtr<AExoStructureActor>>& Pair : StructureActors)
	{
		if (AExoStructureActor* Actor = Pair.Value.Get())
		{
			if (IsValid(Actor))
			{
				Actor->Destroy();
			}
		}
	}
	StructureActors.Reset();
	SyncedActorVersions.Reset();
	Structures.Reset();

	int32 MaxId = 0;
	for (const TSharedPtr<FExoStructure>& Ptr : Loaded)
	{
		if (Ptr.IsValid() && Ptr->Id > MaxId)
		{
			MaxId = Ptr->Id;
		}
	}
	NextStructureId = FMath::Max(1, MaxId + 1);

	ExoBlocks::EnsureInit();
	int32 Installed = 0;
	for (const TSharedPtr<FExoStructure>& Ptr : Loaded)
	{
		if (!Ptr.IsValid())
		{
			continue;
		}
		int32 Id = Ptr->Id;
		if (Id <= 0 || Structures.Contains(Id))
		{
			Id = NextStructureId++;
			Ptr->Id = Id;
		}
		Ptr->GridKind = (Ptr->GridKind == 1) ? 1 : 0;
		if (!(Ptr->Rotation.SizeSquared() > 0.5))
		{
			Ptr->Rotation = FQuat::Identity;
		}
		Ptr->Rotation = Ptr->Rotation.GetNormalized();
		ExoStructureOps::RebuildOccupancy(*Ptr);
		ExoPower::RebuildComponents(*Ptr);
		Ptr->Version = FMath::Max(1u, Ptr->Version + 1);
		Structures.Add(Id, Ptr);
		++Installed;
		UE_LOG(LogExoWorld, Log, TEXT("Con: LoadFromDisk structure=%d grid=%d blocks=%d owner=%d origin=(%.0f,%.0f,%.0f)."),
			Id, static_cast<int32>(Ptr->GridKind), Ptr->Blocks.Num(), Ptr->OwnerPlayerId, Ptr->OriginCm.X, Ptr->OriginCm.Y, Ptr->OriginCm.Z);
	}
	NextStructureId = FMath::Max(NextStructureId, MaxId + 1);
	SyncAllActors();
	// Stage 5.3: saved buildings must be watertight right after load -> push every installed structure's bounds into
	// the water simulation (no-op if the water world is not initialized yet; the first-tick check in Tick covers that).
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		if (Pair.Value.IsValid() && Pair.Value->Blocks.Num() > 0)
		{
			NotifyWaterConstructionChanged(Pair.Value->GetBoundsWorld());
		}
	}
	// Stage 5.4: loaded dynamic fields (origin/rotation/masses/buoyancy) are refreshed + classified on the next dynamics
	// tick (a structure saved floating resumes floating; one saved mid-air resumes falling until it lands).
	DynamicsDirtyStructures.Reset();
	LastMotionSyncOrigin.Reset();
	LastMotionSyncRotation.Reset();
	LastDynamicWaterNotifyOrigin.Reset();
	bDynamicsClassifyAll = true;
	bWaterInitNotified = false; // re-push all structures to the water simulation once it is initialized
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		if (Pair.Value.IsValid())
		{
			DynamicsDirtyStructures.Add(Pair.Key);
		}
	}
	ValidateSeatedPlayers(); // stage 5.4: a seated player whose seat vanished with the old structures stands up
	UE_LOG(LogExoWorld, Log, TEXT("Con: LoadFromDisk slot='%s' loaded=%d installed=%d nextId=%d."), *Slot, Loaded.Num(), Installed, NextStructureId);
	return true;
}
