// ExoWorld Stage 5.2 — base summary API, permissions helpers, respawn / spawn options, player list (Agent BACKEND).
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoStructureActor.h"
#include "Construction/ExoStructureOps.h"
#include "Character/ExoPlayerController.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoProfileComponent.h"
#include "UI/ExoLocalization.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"

namespace
{
	bool IsAssemblerFamily(EExoBlockFamily Family)
	{
		return Family == EExoBlockFamily::Assembler || Family == EExoBlockFamily::AssemblerAdvanced;
	}

	bool IsMachineFamily(EExoBlockFamily Family)
	{
		return Family == EExoBlockFamily::Refiner || Family == EExoBlockFamily::Assembler || Family == EExoBlockFamily::AssemblerAdvanced;
	}

	int32 MaxStackOf(FName ItemId)
	{
		const FExoItemDef* Def = ExoItems::Find(ItemId);
		return FMath::Max(1, Def ? Def->MaxStack : 99);
	}

	FString PlayerDisplayNameById(UWorld* World, int32 PlayerId)
	{
		if (!World || PlayerId <= 0)
		{
			return FString();
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			const AExoPlayerController* Other = Cast<AExoPlayerController>(It->Get());
			if (!Other)
			{
				continue;
			}
			const int32 Id = Other->PlayerState ? Other->PlayerState->GetPlayerId() : 0;
			if (Id != PlayerId)
			{
				continue;
			}
			if (const UExoProfileComponent* Prof = Other->GetProfile())
			{
				return Prof->GetEffectiveName();
			}
			if (Other->PlayerState)
			{
				return Other->PlayerState->GetPlayerName();
			}
		}
		return FString();
	}
}

namespace ExoBase
{
	// ============================================================================ summary
	float ItemMassKg(FName ItemId)
	{
		const FExoItemDef* Def = ExoItems::Find(ItemId);
		return Def ? FMath::Max(0.0f, Def->MassKg) : 0.0f;
	}

	float StacksMassKg(const TArray<FExoItemStack>& Slots, int32* OutItemCount)
	{
		float Mass = 0.0f;
		int32 Count = 0;
		for (const FExoItemStack& Stack : Slots)
		{
			if (Stack.IsEmpty())
			{
				continue;
			}
			Mass += ItemMassKg(Stack.ItemId) * static_cast<float>(Stack.Count);
			Count += Stack.Count;
		}
		if (OutItemCount)
		{
			*OutItemCount = Count;
		}
		return Mass;
	}

	FExoBaseSummary GatherBase(const UExoConstructionSubsystem& Con, int32 StructureId)
	{
		FExoBaseSummary Out;
		Out.StructureId = StructureId;
		const TSharedPtr<FExoStructure> S = Con.FindStructure(StructureId);
		if (!S.IsValid())
		{
			return Out;
		}
		ExoBlocks::EnsureInit();
		ExoItems::EnsureInit();

		Out.StructureId = S->Id;
		Out.OwnerPlayerId = S->OwnerPlayerId;
		Out.AllowedUsePlayers = S->AllowedUsePlayers;
		Out.AllowedBuildPlayers = S->AllowedBuildPlayers;
		Out.bHasRespawnPoint = S->bHasRespawnPoint;
		Out.RespawnLocationCm = S->RespawnLocationCm;
		Out.StoredWh = S->StoredWh;
		Out.CapacityWh = S->CapacityWh;
		Out.TotalGenW = S->TotalGenW;
		Out.TotalUseW = S->TotalUseW;
		Out.BalanceW = S->BalanceW;
		Out.BlockCount = S->Blocks.Num();

		for (int32 i = 0; i < S->Blocks.Num(); ++i)
		{
			const FExoBlockInstance& Block = S->Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			if (!Def)
			{
				continue;
			}
			if (Def->bFunctional)
			{
				++Out.FunctionalBlockCount;
			}
			if (IsMachineFamily(Def->Family))
			{
				++Out.MachineCount;
			}
			if (Def->bStoresItems)
			{
				const FString DisplayName = ExoBlocks::DisplayName(Block.DefId);
				auto AddStorage = [&Out, i, &Block, &DisplayName](int32 InvKind, const TArray<FExoItemStack>& Slots)
				{
					FExoBaseStorage Storage;
					Storage.BlockIndex = i;
					Storage.DefId = Block.DefId;
					Storage.Name = DisplayName;
					Storage.InvKind = InvKind;
					Storage.SlotCount = Slots.Num();
					Storage.MassKg = StacksMassKg(Slots, &Storage.ItemCount);
					Out.TotalItemsMassKg += Storage.MassKg;
					Out.TotalItemCount += Storage.ItemCount;
					Out.Storages.Add(Storage);
				};
				if (Block.InputItems.Num() > 0)
				{
					AddStorage(0, Block.InputItems);
				}
				if (Block.OutputItems.Num() > 0)
				{
					AddStorage(1, Block.OutputItems);
				}
			}
		}
		return Out;
	}

	// ============================================================================ respawn / spawn options
	FVector ComputeRespawnLocation(const FExoStructure& S, const UExoChunkSubsystem* Chunks)
	{
		const FBox Bounds = S.GetBoundsWorld();
		if (!Bounds.IsValid)
		{
			return S.OriginCm + FVector(0.0, 0.0, RespawnHeightAboveGroundCm);
		}
		const bool bHasTerrain = Chunks != nullptr && Chunks->IsWorldInitialized();
		auto GroundZ = [&Bounds, Chunks, bHasTerrain](double X, double Y) -> double
		{
			if (bHasTerrain)
			{
				return static_cast<double>(Chunks->GetTerrainHeightCm(static_cast<float>(X), static_cast<float>(Y)));
			}
			return Bounds.Min.Z;
		};

		const double CenterX = (Bounds.Min.X + Bounds.Max.X) * 0.5;
		const double CenterY = (Bounds.Min.Y + Bounds.Max.Y) * 0.5;
		const double Margin = static_cast<double>(RespawnEdgeMarginCm);

		// Candidate 0: the bounds centre itself (only used when it is not inside the occupied bounds, e.g. degenerate box).
		// Candidates 1..4: outside the structure bounds along +X, -X, +Y, -Y at edge + 80 cm.
		const FVector2D Cands[5] = {
			FVector2D(CenterX, CenterY),
			FVector2D(Bounds.Max.X + Margin, CenterY),
			FVector2D(Bounds.Min.X - Margin, CenterY),
			FVector2D(CenterX, Bounds.Max.Y + Margin),
			FVector2D(CenterX, Bounds.Min.Y - Margin)
		};
		const bool bCenterInside = CenterX >= Bounds.Min.X && CenterX <= Bounds.Max.X && CenterY >= Bounds.Min.Y && CenterY <= Bounds.Max.Y;
		const int32 First = bCenterInside ? 1 : 0;
		int32 Best = First;
		double BestScore = TNumericLimits<double>::Max();
		double BestGround = Bounds.Min.Z;
		for (int32 c = First; c < 5; ++c)
		{
			const double X = Cands[c].X;
			const double Y = Cands[c].Y;
			const double G = GroundZ(X, Y);
			if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(G))
			{
				continue;
			}
			// Prefer ground close to the base elevation (avoid a cliff below / a mound above the structure base level).
			const double Score = FMath::Abs(G - Bounds.Min.Z);
			if (Score < BestScore - 1.0e-6)
			{
				BestScore = Score;
				Best = c;
				BestGround = G;
			}
		}
		return FVector(Cands[Best].X, Cands[Best].Y, BestGround + static_cast<double>(RespawnHeightAboveGroundCm));
	}

	bool ApplySetRespawnPoint(FExoStructure& S, bool bAdd, const UExoChunkSubsystem* Chunks)
	{
		if (bAdd)
		{
			const FVector Loc = ComputeRespawnLocation(S, Chunks);
			if (Loc.ContainsNaN() || !FMath::IsFinite(Loc.Z))
			{
				return false;
			}
			S.bHasRespawnPoint = true;
			S.RespawnLocationCm = Loc;
		}
		else
		{
			S.bHasRespawnPoint = false;
			S.RespawnLocationCm = FVector::ZeroVector;
		}
		return true;
	}

	bool GetWorldSpawnLocation(UWorld* World, FVector& OutLocation)
	{
		OutLocation = FVector(0.0, 0.0, 300.0);
		if (!World)
		{
			return false;
		}
		if (const AExoWorldManager* Manager = AExoWorldManager::Find(World))
		{
			if (Manager->IsWorldReady())
			{
				const FVector Spawn = Manager->GetSpawnPointCm();
				if (!Spawn.ContainsNaN())
				{
					OutLocation = Spawn;
					return true;
				}
			}
		}
		if (const UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
		{
			if (Chunks->IsWorldInitialized())
			{
				const FVector Spawn = Chunks->FindSpawnPointCm();
				if (!Spawn.ContainsNaN())
				{
					OutLocation = Spawn;
					return true;
				}
			}
			// Fallback: terrain height at the origin + capsule half height + margin.
			const double GroundZ = static_cast<double>(Chunks->GetTerrainHeightCm(0.0f, 0.0f));
			if (FMath::IsFinite(GroundZ) && GroundZ != 0.0)
			{
				OutLocation = FVector(0.0, 0.0, GroundZ + RespawnHeightAboveGroundCm);
			}
		}
		return false;
	}

	TArray<FExoSpawnOption> BuildSpawnOptionsFor(UWorld* World, const UExoConstructionSubsystem* Con, int32 PlayerId, const FVector& PlayerLocCm)
	{
		TArray<FExoSpawnOption> Options;
		FVector WorldSpawn = FVector(0.0, 0.0, 300.0);
		GetWorldSpawnLocation(World, WorldSpawn);

		// Option 0: always the world start point.
		FExoSpawnOption Start;
		Start.StructureId = -1;
		Start.Name = EXOLOC("Точка старта", "Start point");
		Start.LocationCm = WorldSpawn;
		Start.DistanceCm = static_cast<float>(FVector::Dist(PlayerLocCm, WorldSpawn));
		Start.OwnerPlayerId = 0;
		Options.Add(Start);

		if (!Con)
		{
			return Options;
		}
		// Bases in ascending structure id order (deterministic): respawn point set and usable by this player.
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		for (const int32 Id : Ids)
		{
			const TSharedPtr<FExoStructure> S = Con->FindStructure(Id);
			if (!S.IsValid() || !S->bHasRespawnPoint || !UExoConstructionSubsystem::StructureAllowsUse(*S, PlayerId))
			{
				continue;
			}
			if (S->RespawnLocationCm.ContainsNaN())
			{
				continue;
			}
			FExoSpawnOption Option;
			Option.StructureId = S->Id;
			Option.LocationCm = S->RespawnLocationCm;
			Option.DistanceCm = static_cast<float>(FVector::Dist(PlayerLocCm, S->RespawnLocationCm));
			Option.OwnerPlayerId = S->OwnerPlayerId;
			Option.Name = FString::Printf(TEXT("%s #%d"), *EXOLOC("База", "Base"), S->Id);
			const FString OwnerName = PlayerDisplayNameById(World, S->OwnerPlayerId);
			if (!OwnerName.IsEmpty())
			{
				Option.Name += FString::Printf(TEXT(" — %s"), *OwnerName);
			}
			Options.Add(Option);
		}
		return Options;
	}

	TArray<FExoSpawnOption> BuildSpawnOptions(UWorld* World, AExoPlayerController* PC)
	{
		int32 Pid = 0;
		FVector Loc = FVector::ZeroVector;
		if (PC)
		{
			Pid = PC->PlayerState ? PC->PlayerState->GetPlayerId() : 0;
			if (const APawn* Pawn = PC->GetPawn())
			{
				Loc = Pawn->GetActorLocation();
			}
			else
			{
				FVector ViewLoc = FVector::ZeroVector;
				FRotator ViewRot = FRotator::ZeroRotator;
				PC->GetPlayerViewPoint(ViewLoc, ViewRot);
				Loc = ViewLoc;
			}
		}
		const UExoConstructionSubsystem* Con = World ? World->GetSubsystem<UExoConstructionSubsystem>() : nullptr;
		return BuildSpawnOptionsFor(World, Con, Pid, Loc);
	}

	bool ResolveRespawnLocation(const UExoConstructionSubsystem& Con, int32 StructureId, int32 PlayerId, const FVector& WorldSpawnCm, FVector& OutLocation)
	{
		if (StructureId == -1)
		{
			if (WorldSpawnCm.ContainsNaN())
			{
				return false;
			}
			OutLocation = WorldSpawnCm;
			return true;
		}
		if (StructureId <= 0)
		{
			return false;
		}
		const TSharedPtr<FExoStructure> S = Con.FindStructure(StructureId);
		if (!S.IsValid() || !S->bHasRespawnPoint)
		{
			return false;
		}
		if (!UExoConstructionSubsystem::StructureAllowsUse(*S, PlayerId))
		{
			return false;
		}
		if (S->RespawnLocationCm.ContainsNaN())
		{
			return false;
		}
		OutLocation = S->RespawnLocationCm;
		return true;
	}

	void ApplyRespawnVitals(float& InOutHealth, float& InOutWater, float& InOutEnergy)
	{
		InOutHealth = 100.0f;
		InOutWater = FMath::Clamp(FMath::Max(InOutWater, 60.0f), 0.0f, 100.0f);
		InOutEnergy = FMath::Clamp(FMath::Max(InOutEnergy, 60.0f), 0.0f, 100.0f);
	}

	// ============================================================================ permissions
	bool ApplySetPlayerAccess(FExoStructure& S, int32 TargetPlayerId, int32 Flags, bool bAllow)
	{
		if (TargetPlayerId <= 0 || TargetPlayerId == S.OwnerPlayerId)
		{
			return false;
		}
		const bool bUse = (Flags & 1) != 0;
		const bool bBuild = (Flags & 2) != 0;
		auto AddSorted = [](TArray<int32>& Arr, int32 Value)
		{
			if (Value > 0 && !Arr.Contains(Value))
			{
				Arr.Add(Value);
				Arr.Sort();
			}
		};
		if (bAllow)
		{
			if (!bUse && !bBuild)
			{
				return false;
			}
			if (bUse)
			{
				AddSorted(S.AllowedUsePlayers, TargetPlayerId);
			}
			if (bBuild)
			{
				AddSorted(S.AllowedBuildPlayers, TargetPlayerId);
			}
		}
		else
		{
			// Flags == 0 revokes the player from both lists; otherwise only the flagged lists are revoked.
			if (bUse || Flags == 0)
			{
				S.AllowedUsePlayers.Remove(TargetPlayerId);
			}
			if (bBuild || Flags == 0)
			{
				S.AllowedBuildPlayers.Remove(TargetPlayerId);
			}
		}
		S.AllowedUsePlayers.Sort();
		S.AllowedBuildPlayers.Sort();
		return true;
	}

	// ============================================================================ queue / item transfer
	bool ApplyAdjustQueue(FExoStructure& S, int32 BlockIndex, FName RecipeId, int32 Delta)
	{
		if (Delta == 0 || RecipeId.IsNone())
		{
			return false;
		}
		ExoBlocks::EnsureInit();
		ExoIndustry::EnsureInit();
		const FExoMachineRecipe* Recipe = ExoIndustry::FindRecipe(RecipeId);
		if (!Recipe || !ExoIndustry::IsAssemblerRecipe(*Recipe))
		{
			return false;
		}
		const bool bAdvancedRecipe = ExoIndustry::IsAdvancedRecipe(*Recipe);

		auto IsCapable = [&S, Recipe](int32 Index, const FExoBlockDef*& OutDef) -> bool
		{
			OutDef = nullptr;
			if (!S.Blocks.IsValidIndex(Index))
			{
				return false;
			}
			OutDef = ExoBlocks::Find(S.Blocks[Index].DefId);
			return OutDef != nullptr && IsAssemblerFamily(OutDef->Family) && ExoIndustry::RecipeAllowedForBlock(*OutDef, *Recipe);
		};

		if (Delta > 0)
		{
			const int32 AddDelta = FMath::Clamp(Delta, 1, MaxQueueDeltaPerRequest);
			int32 Target = INDEX_NONE;
			const FExoBlockDef* TargetDef = nullptr;
			if (BlockIndex >= 0)
			{
				if (!IsCapable(BlockIndex, TargetDef))
				{
					return false;
				}
				Target = BlockIndex;
			}
			else
			{
				// Auto-pick: regular recipes prefer the regular assembler (fallback advanced); advanced recipes need advanced.
				if (!bAdvancedRecipe)
				{
					for (int32 i = 0; i < S.Blocks.Num() && Target == INDEX_NONE; ++i)
					{
						const FExoBlockDef* Def = nullptr;
						if (IsCapable(i, Def) && Def->Family == EExoBlockFamily::Assembler)
						{
							Target = i;
						}
					}
				}
				for (int32 i = 0; i < S.Blocks.Num() && Target == INDEX_NONE; ++i)
				{
					const FExoBlockDef* Def = nullptr;
					if (IsCapable(i, Def) && Def->Family == EExoBlockFamily::AssemblerAdvanced)
					{
						Target = i;
					}
				}
				if (Target == INDEX_NONE)
				{
					return false;
				}
			}

			FExoBlockInstance& Block = S.Blocks[Target];
			int32 TotalQueued = 0;
			for (const FExoQueueItem& Q : Block.Queue)
			{
				TotalQueued += FMath::Max(0, Q.Count);
			}
			const int32 Room = MaxTotalQueuedPerBlock - TotalQueued;
			if (Room <= 0)
			{
				return false;
			}
			const int32 Add = FMath::Min(AddDelta, Room);
			// Merge into the last existing entry with the same recipe id (tidy UI); otherwise append a new entry.
			int32 Existing = INDEX_NONE;
			for (int32 q = Block.Queue.Num() - 1; q >= 0; --q)
			{
				if (Block.Queue[q].RecipeId == RecipeId)
				{
					Existing = q;
					break;
				}
			}
			if (Existing != INDEX_NONE)
			{
				Block.Queue[Existing].Count = FMath::Clamp(Block.Queue[Existing].Count + Add, 1, MaxTotalQueuedPerBlock);
			}
			else
			{
				if (Block.Queue.Num() >= MaxQueueEntriesPerBlock)
				{
					return false;
				}
				FExoQueueItem& NewItem = Block.Queue.AddDefaulted_GetRef();
				NewItem.RecipeId = RecipeId;
				NewItem.Count = Add;
			}
			return true;
		}

		// Delta < 0: remove from the last queue entries backwards.
		int32 Remaining = FMath::Clamp(-Delta, 1, MaxQueueDeltaPerRequest);
		int32 Removed = 0;
		auto RemoveFromQueue = [&](TArray<FExoQueueItem>& Queue)
		{
			for (int32 q = Queue.Num() - 1; q >= 0 && Remaining > 0; --q)
			{
				if (Queue[q].RecipeId != RecipeId)
				{
					continue;
				}
				const int32 Take = FMath::Min(FMath::Max(0, Queue[q].Count), Remaining);
				Queue[q].Count -= Take;
				Remaining -= Take;
				Removed += Take;
				if (Queue[q].Count <= 0)
				{
					Queue.RemoveAt(q);
				}
			}
		};
		if (BlockIndex >= 0)
		{
			const FExoBlockDef* Def = nullptr;
			if (!IsCapable(BlockIndex, Def))
			{
				return false;
			}
			RemoveFromQueue(S.Blocks[BlockIndex].Queue);
		}
		else
		{
			for (int32 i = S.Blocks.Num() - 1; i >= 0 && Remaining > 0; --i)
			{
				const FExoBlockDef* Def = nullptr;
				if (IsCapable(i, Def))
				{
					RemoveFromQueue(S.Blocks[i].Queue);
				}
			}
		}
		return Removed > 0;
	}

	bool ApplyMoveItemBetween(FExoStructure& S, int32 FromBlock, int32 FromInv, int32 FromSlot, int32 ToBlock, int32 ToInv, int32 ToSlot, float Count, int32* OutMoved)
	{
		if (OutMoved)
		{
			*OutMoved = 0;
		}
		if (FromBlock == ToBlock || FromBlock < 0 || ToBlock < 0)
		{
			return false;
		}
		if ((FromInv != 0 && FromInv != 1) || (ToInv != 0 && ToInv != 1))
		{
			return false;
		}
		if (!FMath::IsFinite(Count))
		{
			return false;
		}
		ExoBlocks::EnsureInit();
		auto ResolveArr = [&S](int32 BlockIdx, int32 InvKind, TArray<FExoItemStack>*& OutArr) -> bool
		{
			OutArr = nullptr;
			if (!S.Blocks.IsValidIndex(BlockIdx))
			{
				return false;
			}
			FExoBlockInstance& Block = S.Blocks[BlockIdx];
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			if (!Def)
			{
				return false;
			}
			if (InvKind == 0)
			{
				if (Block.InputItems.Num() < FMath::Max(0, Def->InputSlots))
				{
					Block.InputItems.SetNum(FMath::Max(0, Def->InputSlots));
				}
				OutArr = &Block.InputItems;
			}
			else
			{
				if (Block.OutputItems.Num() < FMath::Max(0, Def->OutputSlots))
				{
					Block.OutputItems.SetNum(FMath::Max(0, Def->OutputSlots));
				}
				OutArr = &Block.OutputItems;
			}
			return true;
		};
		TArray<FExoItemStack>* FromArr = nullptr;
		TArray<FExoItemStack>* ToArr = nullptr;
		if (!ResolveArr(FromBlock, FromInv, FromArr) || !ResolveArr(ToBlock, ToInv, ToArr) || !FromArr || !ToArr)
		{
			return false;
		}
		if (!FromArr->IsValidIndex(FromSlot) || !ToArr->IsValidIndex(ToSlot))
		{
			return false;
		}
		FExoItemStack& Src = (*FromArr)[FromSlot];
		if (Src.IsEmpty())
		{
			return false;
		}
		const FName ItemId = Src.ItemId;
		const int32 Want = Count <= 0.0f ? Src.Count : FMath::Clamp(FMath::RoundToInt(Count), 1, Src.Count);
		if (Want <= 0)
		{
			return false;
		}
		const int32 MaxStack = MaxStackOf(ItemId);
		int32 Remaining = Want;

		// Pass 1: merge into existing same-item stacks at / after ToSlot.
		for (int32 i = ToSlot; i < ToArr->Num() && Remaining > 0; ++i)
		{
			FExoItemStack& Dst = (*ToArr)[i];
			if (Dst.Count > 0 && Dst.ItemId == ItemId && Dst.Count < MaxStack)
			{
				const int32 Move = FMath::Min(MaxStack - Dst.Count, Remaining);
				Dst.Count += Move;
				Remaining -= Move;
			}
		}
		// Pass 2: fill empty slots at / after ToSlot.
		for (int32 i = ToSlot; i < ToArr->Num() && Remaining > 0; ++i)
		{
			FExoItemStack& Dst = (*ToArr)[i];
			if (Dst.IsEmpty())
			{
				const int32 Move = FMath::Min(MaxStack, Remaining);
				Dst.ItemId = ItemId;
				Dst.Count = Move;
				Remaining -= Move;
			}
		}
		const int32 Moved = Want - Remaining;
		if (Moved <= 0)
		{
			return false;
		}
		// Only touch the source once the destination accepted items -> atomic, leftover stays at the source.
		Src.Count -= Moved;
		if (Src.Count <= 0)
		{
			Src.Clear();
		}
		if (OutMoved)
		{
			*OutMoved = Moved;
		}
		return true;
	}

	// ============================================================================ player list
	TArray<FExoPlayerInfo> BuildPlayerList(UWorld* World, const UExoConstructionSubsystem* Con)
	{
		TArray<FExoPlayerInfo> Out;
		TSet<int32> Seen;
		if (World)
		{
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				const AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
				if (!PC)
				{
					continue;
				}
				const int32 Pid = PC->PlayerState ? PC->PlayerState->GetPlayerId() : 0;
				if (Pid <= 0 || Seen.Contains(Pid))
				{
					continue;
				}
				FExoPlayerInfo Info;
				Info.PlayerId = Pid;
				Info.bOnline = true;
				if (const UExoProfileComponent* Prof = PC->GetProfile())
				{
					Info.Name = Prof->GetEffectiveName();
				}
				if (Info.Name.IsEmpty() && PC->PlayerState)
				{
					Info.Name = PC->PlayerState->GetPlayerName();
				}
				if (Info.Name.IsEmpty())
				{
					Info.Name = FString::Printf(TEXT("%s #%d"), *EXOLOC("Игрок", "Player"), Pid);
				}
				Seen.Add(Pid);
				Out.Add(Info);
			}
		}
		if (Con)
		{
			for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
			{
				const TSharedPtr<FExoStructure>& S = Pair.Value;
				if (!S.IsValid())
				{
					continue;
				}
				auto AddOffline = [&Out, &Seen](int32 Id)
				{
					if (Id <= 0 || Seen.Contains(Id))
					{
						return;
					}
					Seen.Add(Id);
					FExoPlayerInfo Info;
					Info.PlayerId = Id;
					Info.Name = FString::Printf(TEXT("%s #%d"), *EXOLOC("Игрок", "Player"), Id);
					Info.bOnline = false;
					Out.Add(Info);
				};
				for (const int32 Id : S->AllowedUsePlayers)
				{
					AddOffline(Id);
				}
				for (const int32 Id : S->AllowedBuildPlayers)
				{
					AddOffline(Id);
				}
			}
		}
		Out.Sort([](const FExoPlayerInfo& A, const FExoPlayerInfo& B) { return A.PlayerId < B.PlayerId; });
		return Out;
	}

	// ============================================================================ block removal refund
	void ComputeInvestedMaterials(const TArray<FExoCraftIngredient>& Cost, int32 Progress, TArray<FExoCraftIngredient>& OutInvested)
	{
		OutInvested.Reset();
		const int32 FrameIdx = ExoStructureOps::FrameIngredientIndex(Cost);
		const int32 Hits = FMath::Clamp(Progress / 25, 0, 4);
		for (int32 i = 0; i < Cost.Num(); ++i)
		{
			if (Cost[i].ItemId.IsNone())
			{
				continue;
			}
			const int32 Total = FMath::Max(0, Cost[i].Count);
			const int32 FrameUnits = (i == FrameIdx) ? 1 : 0;
			const int32 Residual = FMath::Max(0, Total - FrameUnits);
			const int32 Invested = FrameUnits + (Residual * Hits) / 4;
			if (Invested > 0)
			{
				FExoCraftIngredient& Entry = OutInvested.AddDefaulted_GetRef();
				Entry.ItemId = Cost[i].ItemId;
				Entry.Count = Invested;
			}
		}
	}

	int32 GrantRemoveRefund(UExoInventoryComponent* Inv, const TArray<FExoCraftIngredient>& Refund, TArray<FExoCraftIngredient>* OutOverflow)
	{
		if (OutOverflow)
		{
			OutOverflow->Reset();
		}
		int32 TotalLeftover = 0;
		for (const FExoCraftIngredient& Entry : Refund)
		{
			if (Entry.Count <= 0 || Entry.ItemId.IsNone())
			{
				continue;
			}
			const int32 Leftover = Inv ? Inv->GrantItem(Entry.ItemId, Entry.Count) : Entry.Count;
			if (Inv && Entry.Count - FMath::Max(0, Leftover) > 0)
			{
				Inv->NotifyOwnerPickup(Entry.ItemId, Entry.Count - FMath::Max(0, Leftover)); // Stage 5.5: pickup feed line for dismantle refunds
			}
			if (Leftover > 0)
			{
				TotalLeftover += Leftover;
				if (OutOverflow)
				{
					FExoCraftIngredient& Overflow = OutOverflow->AddDefaulted_GetRef();
					Overflow.ItemId = Entry.ItemId;
					Overflow.Count = Leftover;
				}
			}
		}
		return TotalLeftover;
	}

} // namespace ExoBase

// ============================================================================ Stage 5.4 / 5.8: dynamic structures (rigid-body physics)
// Stage 5.8 model overview (details + tuning notes in Docs/STAGE_5_8_PHYSICS.md):
//  - Inertia: RecomputeMassProperties builds the body-space 3x3 inertia tensor about the CoM from every physical block
//    (box inertia m/12*(sy^2+sz^2, sx^2+sz^2, sx^2+sy^2) in local axes + parallel-axis term for the block centre offset;
//    inventory mass is counted at its storage block centre) and stores its inverse. StepDynamicPhysics rotates both into
//    world space every substep: I_w = R * I_body * R^T, Iinv_w = R * Iinv_body * R^T.
//  - Contacts: every physical block contributes 26 oriented sample points (8 corners, 6 face centres, 12 edge midpoints)
//    built from the ORIENTED box (S.Rotation/OriginCm + cell box), tested against the terrain heightfield and, when the
//    caller provides SolidTopAt, against other structures' block top faces. Terrain normal = normalize(-dH/dx, -dH/dy, 1)
//    from +-20 cm finite differences. Contacts are solved with a sequential-impulse (PGS) solver: normal impulse with
//    restitution (skipped below RestitutionVelocityThresholdCmS), Coulomb friction |Jt| <= mu*Jn with accumulated impulses
//    clamped every iteration. Penetration is removed by a separate nonlinear position projection (pseudo-impulses applied
//    to the pose, slop 0.35 cm) so the velocity-level solve never pumps energy into the body. Blocks therefore tumble on
//    their corners, land flat on faces, slide when tan(slope) > mu and rest exactly on the terrain (no hover, no sink).
//  - Integration: gravity at the CoM, free 360 deg tumbling (no air tilt clamp), adaptive substeps <= 12.5 ms, quaternion
//    integration dq = quat(omega_rad, |omega|*h) about the CoM, linear/angular speed clamps.
//  - Resting: terrain contact + speeds below RestLinearSpeedCmS / RestAngularSpeedDegS for RestHoldTimeSec -> velocities
//    zeroed, the step returns true ("resting on solid ground"); sliding/tumbling bodies keep returning false.
//  - Buoyancy: exact convex clipping of each block OBB against the least-squares fitted (possibly sloped) water plane
//    gives the submerged volume fraction and the centroid; F = rho*g*V_sub along world up at the CoB -> true righting /
//    heeling torque (the old ad-hoc MetacentricStiffness spring is gone). Added mass, linear + quadratic linear and
//    rotational drag, water sleep at floating equilibrium.
//  - Static stability: a grounded structure stays static only while the horizontal CoM projection lies inside the slightly
//    shrunk convex hull (XY) of its terrain-touching block corners and the terrain slope <= atan(mu); otherwise the
//    subsystem wakes it (zero velocities) and the contact solver tips / slides it.
namespace ExoDyn
{
	using FTerrainFn = TFunctionRef<bool(float, float, float&)>;
	using FWaterFn = TFunctionRef<bool(float, float, float&)>;
	using FSolidTopFn = TFunctionRef<bool(float, float, float, float&)>;

	namespace DynDetail
	{
		struct FMat3
		{
			double M[3][3];
		};

		inline FMat3 ZeroMat3()
		{
			FMat3 R;
			for (int32 r = 0; r < 3; ++r)
			{
				for (int32 c = 0; c < 3; ++c)
				{
					R.M[r][c] = 0.0;
				}
			}
			return R;
		}

		inline FMat3 IdentityMat3()
		{
			FMat3 R = ZeroMat3();
			R.M[0][0] = R.M[1][1] = R.M[2][2] = 1.0;
			return R;
		}

		inline double Dot(const FVector& A, const FVector& B)
		{
			return A.X * B.X + A.Y * B.Y + A.Z * B.Z;
		}

		inline FVector Cross(const FVector& A, const FVector& B)
		{
			return FVector::CrossProduct(A, B);
		}

		inline FVector MulVec(const FMat3& A, const FVector& V)
		{
			return FVector(
				A.M[0][0] * V.X + A.M[0][1] * V.Y + A.M[0][2] * V.Z,
				A.M[1][0] * V.X + A.M[1][1] * V.Y + A.M[1][2] * V.Z,
				A.M[2][0] * V.X + A.M[2][1] * V.Y + A.M[2][2] * V.Z);
		}

		inline FMat3 MulMat(const FMat3& A, const FMat3& B)
		{
			FMat3 R = ZeroMat3();
			for (int32 r = 0; r < 3; ++r)
			{
				for (int32 c = 0; c < 3; ++c)
				{
					R.M[r][c] = A.M[r][0] * B.M[0][c] + A.M[r][1] * B.M[1][c] + A.M[r][2] * B.M[2][c];
				}
			}
			return R;
		}

		inline FMat3 Transpose(const FMat3& A)
		{
			FMat3 R;
			for (int32 r = 0; r < 3; ++r)
			{
				for (int32 c = 0; c < 3; ++c)
				{
					R.M[r][c] = A.M[c][r];
				}
			}
			return R;
		}

		/** Body -> world rotation matrix of a quaternion, matching FQuat::RotateVector. */
		inline FMat3 RotationMatrix(const FQuat& Q)
		{
			const FQuat N = Q.GetNormalized();
			const double X = N.X, Y = N.Y, Z = N.Z, W = N.W;
			FMat3 R;
			R.M[0][0] = 1.0 - 2.0 * (Y * Y + Z * Z); R.M[0][1] = 2.0 * (X * Y - Z * W);       R.M[0][2] = 2.0 * (X * Z + Y * W);
			R.M[1][0] = 2.0 * (X * Y + Z * W);       R.M[1][1] = 1.0 - 2.0 * (X * X + Z * Z); R.M[1][2] = 2.0 * (Y * Z - X * W);
			R.M[2][0] = 2.0 * (X * Z - Y * W);       R.M[2][1] = 2.0 * (Y * Z + X * W);       R.M[2][2] = 1.0 - 2.0 * (X * X + Y * Y);
			return R;
		}

		/** World-space tensor: R * Body * R^T. */
		inline FMat3 WorldTensor(const FMat3& Body, const FQuat& Q)
		{
			const FMat3 R = RotationMatrix(Q);
			return MulMat(MulMat(R, Body), Transpose(R));
		}

		inline FMat3 FromFMatrix(const FMatrix& In)
		{
			FMat3 Out;
			for (int32 r = 0; r < 3; ++r)
			{
				for (int32 c = 0; c < 3; ++c)
				{
					Out.M[r][c] = In.M[r][c];
				}
			}
			return Out;
		}

		inline void ToFMatrix(const FMat3& In, FMatrix& Out)
		{
			Out = FMatrix::Identity;
			for (int32 r = 0; r < 3; ++r)
			{
				for (int32 c = 0; c < 3; ++c)
				{
					Out.M[r][c] = In.M[r][c];
				}
			}
		}

		/** General 3x3 inverse (cofactor / determinant). Returns false when singular / non-finite. */
		inline bool Invert3(const FMat3& A, FMat3& Out)
		{
			const double C00 = A.M[1][1] * A.M[2][2] - A.M[1][2] * A.M[2][1];
			const double C01 = A.M[1][2] * A.M[2][0] - A.M[1][0] * A.M[2][2];
			const double C02 = A.M[1][0] * A.M[2][1] - A.M[1][1] * A.M[2][0];
			const double Det = A.M[0][0] * C00 + A.M[0][1] * C01 + A.M[0][2] * C02;
			if (!FMath::IsFinite(Det) || FMath::Abs(Det) < 1.0e-18)
			{
				return false;
			}
			const double InvDet = 1.0 / Det;
			Out.M[0][0] = C00 * InvDet;
			Out.M[0][1] = (A.M[0][2] * A.M[2][1] - A.M[0][1] * A.M[2][2]) * InvDet;
			Out.M[0][2] = (A.M[0][1] * A.M[1][2] - A.M[0][2] * A.M[1][1]) * InvDet;
			Out.M[1][0] = (A.M[1][2] * A.M[2][0] - A.M[1][0] * A.M[2][2]) * InvDet;
			Out.M[1][1] = (A.M[0][0] * A.M[2][2] - A.M[0][2] * A.M[2][0]) * InvDet;
			Out.M[1][2] = (A.M[0][2] * A.M[1][0] - A.M[0][0] * A.M[1][2]) * InvDet;
			Out.M[2][0] = (A.M[1][0] * A.M[2][1] - A.M[1][1] * A.M[2][0]) * InvDet;
			Out.M[2][1] = (A.M[0][1] * A.M[2][0] - A.M[0][0] * A.M[2][1]) * InvDet;
			Out.M[2][2] = (A.M[0][0] * A.M[1][1] - A.M[0][1] * A.M[1][0]) * InvDet;
			return true;
		}

		// ------------------------------------------------------------------ block OBBs + 26 sample points
		struct FBlockBox
		{
			FVector LocalCentreCm = FVector::ZeroVector;
			FVector HalfCm = FVector::ZeroVector;
		};

		/** 26 sample offsets in half-extent units: 6 face centres, 8 corners, 12 edge midpoints. */
		static const FVector GBoxSampleOffsets[26] = {
			FVector(1, 0, 0), FVector(-1, 0, 0), FVector(0, 1, 0), FVector(0, -1, 0), FVector(0, 0, 1), FVector(0, 0, -1),
			FVector(1, 1, 1), FVector(1, 1, -1), FVector(1, -1, 1), FVector(1, -1, -1),
			FVector(-1, 1, 1), FVector(-1, 1, -1), FVector(-1, -1, 1), FVector(-1, -1, -1),
			FVector(1, 1, 0), FVector(1, -1, 0), FVector(-1, 1, 0), FVector(-1, -1, 0),
			FVector(1, 0, 1), FVector(1, 0, -1), FVector(-1, 0, 1), FVector(-1, 0, -1),
			FVector(0, 1, 1), FVector(0, 1, -1), FVector(0, -1, 1), FVector(0, -1, -1),
		};

		static void BuildBlockBoxes(const FExoStructure& S, TArray<FBlockBox, TInlineAllocator<32>>& Out)
		{
			Out.Reset();
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				if (Block.Progress == 0)
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				FBlockMassInfo Info;
				if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				FBlockBox& B = Out.AddDefaulted_GetRef();
				B.LocalCentreCm = Info.LocalCentreCm;
				B.HalfCm = Info.SizeCm * 0.5;
			}
		}

		struct FContact
		{
			FVector R = FVector::ZeroVector;        // contact point relative to the CoM (m)
			FVector N = FVector(0, 0, 1);           // unit surface normal
			FVector Jt = FVector::ZeroVector;       // accumulated tangential impulse (N*s)
			double Kn = 1.0;                        // inverse effective mass along N (kg)
			double Jn = 0.0;                        // accumulated normal impulse (N*s)
			double Friction = 0.7;
			double TargetVn = 0.0;                  // restitution target normal velocity (m/s)
		};

		inline double EffectiveInvMass(const FVector& R, const FVector& Dir, double InvMass, const FMat3& IinvW)
		{
			const FVector Rxd = Cross(R, Dir);
			const FVector A = MulVec(IinvW, Rxd);
			return InvMass + Dot(Dir, Cross(A, R));
		}

		inline void ApplyImpulse(FVector& V, FVector& Omega, double InvMass, const FMat3& IinvW, const FVector& R, const FVector& J)
		{
			V += J * InvMass;
			Omega += MulVec(IinvW, Cross(R, J));
		}

		static FVector TerrainNormalAt(FTerrainFn TerrainHeightAt, double X, double Y, double CentreH)
		{
			const double E = 20.0;
			float Hxp = 0.0f, Hxm = 0.0f, Hyp = 0.0f, Hym = 0.0f;
			const bool bXP = TerrainHeightAt(static_cast<float>(X + E), static_cast<float>(Y), Hxp) && FMath::IsFinite(Hxp);
			const bool bXM = TerrainHeightAt(static_cast<float>(X - E), static_cast<float>(Y), Hxm) && FMath::IsFinite(Hxm);
			const bool bYP = TerrainHeightAt(static_cast<float>(X), static_cast<float>(Y + E), Hyp) && FMath::IsFinite(Hyp);
			const bool bYM = TerrainHeightAt(static_cast<float>(X), static_cast<float>(Y - E), Hym) && FMath::IsFinite(Hym);
			double Dx = 0.0, Dy = 0.0;
			if (bXP && bXM) Dx = (static_cast<double>(Hxp) - static_cast<double>(Hxm)) / (2.0 * E);
			else if (bXP) Dx = (static_cast<double>(Hxp) - CentreH) / E;
			else if (bXM) Dx = (CentreH - static_cast<double>(Hxm)) / E;
			if (bYP && bYM) Dy = (static_cast<double>(Hyp) - static_cast<double>(Hym)) / (2.0 * E);
			else if (bYP) Dy = (static_cast<double>(Hyp) - CentreH) / E;
			else if (bYM) Dy = (CentreH - static_cast<double>(Hym)) / E;
			FVector N(-Dx, -Dy, 1.0);
			const double Len = N.Size();
			if (!(Len > 1.0e-9) || !FMath::IsFinite(Len))
			{
				return FVector(0.0, 0.0, 1.0);
			}
			return N / Len;
		}

		/**
		 * Clips a box (world OBB) against the half-space N.p <= D and returns the submerged volume (cm^3) + centroid (world cm).
		 * Convex polyhedron clipping: every box face polygon is clipped with Sutherland-Hodgman, the cut polygon is rebuilt
		 * from on-plane vertices + edge/plane intersections, and volume + centroid are summed from tetrahedra rooted at the
		 * average clipped vertex (which lies inside the convex clipped solid, so face winding is irrelevant).
		 */
		static bool ClipBoxByPlane(const FVector& Centre, const FVector& AxX, const FVector& AxY, const FVector& AxZ, const FVector& Half, const FVector& PlaneN, double PlaneD, double& OutVolumeCm3, FVector& OutCentroidCm)
		{
			OutVolumeCm3 = 0.0;
			OutCentroidCm = Centre;
			const double SnapEps = 1.0e-7 * FMath::Max(1.0, Half.Size());
			FVector P[8];
			double S[8];
			int32 NumInside = 0;
			for (int32 c = 0; c < 8; ++c)
			{
				const double SX = (c & 1) ? 1.0 : -1.0;
				const double SY = (c & 2) ? 1.0 : -1.0;
				const double SZ = (c & 4) ? 1.0 : -1.0;
				P[c] = Centre + AxX * (SX * Half.X) + AxY * (SY * Half.Y) + AxZ * (SZ * Half.Z);
				S[c] = Dot(PlaneN, P[c]) - PlaneD;
				if (FMath::Abs(S[c]) <= SnapEps)
				{
					S[c] = 0.0;
				}
				if (S[c] <= 0.0)
				{
					++NumInside;
				}
			}
			if (NumInside == 0)
			{
				return false;
			}
			// Fast path: the whole box is submerged -> exact box volume and centre.
			bool bAllInside = true;
			for (int32 c = 0; c < 8; ++c)
			{
				bAllInside &= (S[c] <= 0.0);
			}
			if (bAllInside)
			{
				OutVolumeCm3 = 8.0 * Half.X * Half.Y * Half.Z;
				OutCentroidCm = Centre;
				return true;
			}
			// Corner index bits: 1 = +X, 2 = +Y, 4 = +Z. Face vertex lists are cyclic around each face.
			static const int32 FaceIdx[6][4] = { {1, 3, 7, 5}, {0, 2, 6, 4}, {2, 3, 7, 6}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1} };
			static const int32 EdgeIdx[12][2] = { {0, 1}, {0, 2}, {0, 4}, {1, 3}, {1, 5}, {2, 3}, {2, 6}, {3, 7}, {4, 5}, {4, 6}, {5, 7}, {6, 7} };
			TArray<FVector, TInlineAllocator<16>> CutPts;
			for (int32 e = 0; e < 12; ++e)
			{
				const int32 A = EdgeIdx[e][0], B = EdgeIdx[e][1];
				if ((S[A] < 0.0 && S[B] > 0.0) || (S[A] > 0.0 && S[B] < 0.0))
				{
					const double T = S[A] / (S[A] - S[B]);
					CutPts.Add(P[A] + (P[B] - P[A]) * T);
				}
			}
			for (int32 c = 0; c < 8; ++c)
			{
				if (S[c] == 0.0)
				{
					CutPts.Add(P[c]);
				}
			}
			// Deduplicate cut points.
			TArray<FVector, TInlineAllocator<16>> Uniq;
			for (const FVector& Q : CutPts)
			{
				bool bDup = false;
				for (const FVector& U : Uniq)
				{
					if (FVector::DistSquared(U, Q) < 1.0e-6)
					{
						bDup = true;
						break;
					}
				}
				if (!bDup)
				{
					Uniq.Add(Q);
				}
			}
			// Clipped cap polygon: all cut points sorted by angle around their centroid in the clip plane.
			TArray<FVector, TInlineAllocator<16>> CapPoly;
			if (Uniq.Num() >= 3)
			{
				FVector CapCentroid = FVector::ZeroVector;
				for (const FVector& U : Uniq)
				{
					CapCentroid += U;
				}
				CapCentroid /= static_cast<double>(Uniq.Num());
				FVector BasisU = Uniq[0] - CapCentroid;
				BasisU -= PlaneN * Dot(BasisU, PlaneN);
				BasisU = BasisU.GetSafeNormal();
				if (!BasisU.IsNearlyZero())
				{
					const FVector BasisV = Cross(PlaneN, BasisU);
					TArray<int32, TInlineAllocator<16>> Order;
					TArray<double, TInlineAllocator<16>> Angles;
					for (int32 i = 0; i < Uniq.Num(); ++i)
					{
						const FVector D = Uniq[i] - CapCentroid;
						Angles.Add(FMath::Atan2(Dot(D, BasisV), Dot(D, BasisU)));
						Order.Add(i);
					}
					Order.Sort([&Angles](int32 A, int32 B) { return Angles[A] < Angles[B]; });
					for (const int32 Idx : Order)
					{
						CapPoly.Add(Uniq[Idx]);
					}
				}
			}
			// Reference point inside the clipped solid: average of all its vertices (convex combination -> inside / on boundary).
			FVector O = FVector::ZeroVector;
			int32 NumO = 0;
			for (int32 c = 0; c < 8; ++c)
			{
				if (S[c] <= 0.0)
				{
					O += P[c];
					++NumO;
				}
			}
			for (const FVector& U : Uniq)
			{
				O += U;
				++NumO;
			}
			if (NumO == 0)
			{
				return false;
			}
			O /= static_cast<double>(NumO);
			double Vol = 0.0;
			FVector CentSum = FVector::ZeroVector;
			auto AddTri = [&O, &Vol, &CentSum](const FVector& A, const FVector& B, const FVector& Cc)
			{
				const double TV = FMath::Abs(Dot(A - O, Cross(B - O, Cc - O))) / 6.0;
				if (TV > 0.0)
				{
					Vol += TV;
					CentSum += (O + A + B + Cc) * (TV * 0.25);
				}
			};
			for (int32 f = 0; f < 6; ++f)
			{
				FVector Poly[8];
				double PolyS[8];
				int32 Num = 0;
				for (int32 k = 0; k < 4; ++k)
				{
					const int32 c = FaceIdx[f][k];
					Poly[Num] = P[c];
					PolyS[Num] = S[c];
					++Num;
				}
				// Sutherland-Hodgman against S <= 0.
				FVector Clip[10];
				int32 ClipNum = 0;
				for (int32 i = 0; i < Num; ++i)
				{
					const int32 j = (i + 1) % Num;
					const double Si = PolyS[i], Sj = PolyS[j];
					if (Si <= 0.0)
					{
						Clip[ClipNum++] = Poly[i];
					}
					if ((Si < 0.0 && Sj > 0.0) || (Si > 0.0 && Sj < 0.0))
					{
						const double T = Si / (Si - Sj);
						Clip[ClipNum++] = Poly[i] + (Poly[j] - Poly[i]) * T;
					}
				}
				for (int32 i = 1; i + 1 < ClipNum; ++i)
				{
					AddTri(Clip[0], Clip[i], Clip[i + 1]);
				}
			}
			for (int32 i = 1; i + 1 < CapPoly.Num(); ++i)
			{
				AddTri(CapPoly[0], CapPoly[i], CapPoly[i + 1]);
			}
			if (!(Vol > 1.0e-9) || !FMath::IsFinite(Vol))
			{
				return false;
			}
			OutVolumeCm3 = Vol;
			OutCentroidCm = CentSum / Vol;
			return true;
		}

		// ------------------------------------------------------------------ water plane fit
		struct FWaterPlane
		{
			bool bValid = false;
			double A = 0.0, B = 0.0, C = 0.0; // z = A + B*x + C*y (cm)

			double SurfaceAt(double X, double Y) const
			{
				return A + B * X + C * Y;
			}
		};

		/** Least-squares plane fit z = a + b*x + c*y through WaterSurfaceAt sampled at 5 points around the structure bounds centre. */
		static FWaterPlane FitWaterPlane(const FExoStructure& S, FWaterFn WaterSurfaceAt)
		{
			FWaterPlane Plane;
			// Structure bounds centre (world XY) of the physical blocks.
			double SumCX = 0.0, SumCY = 0.0;
			int32 NumBlocks = 0;
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				if (Block.Progress == 0)
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				FBlockMassInfo Info;
				if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				const FVector WC = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
				SumCX += WC.X;
				SumCY += WC.Y;
				++NumBlocks;
			}
			if (NumBlocks == 0)
			{
				return Plane;
			}
			const double CX = SumCX / NumBlocks;
			const double CY = SumCY / NumBlocks;
			const double R = static_cast<double>(WaterPlaneSampleRadiusCm);
			const double X[5] = { CX, CX - R, CX + R, CX, CX };
			const double Y[5] = { CY, CY, CY, CY - R, CY + R };
			int32 N = 0;
			double Sx = 0.0, Sy = 0.0, Sz = 0.0, Sxx = 0.0, Sxy = 0.0, Syy = 0.0, Sxz = 0.0, Syz = 0.0;
			for (int32 i = 0; i < 5; ++i)
			{
				float H = 0.0f;
				if (!WaterSurfaceAt(static_cast<float>(X[i]), static_cast<float>(Y[i]), H) || !FMath::IsFinite(H))
				{
					continue;
				}
				const double x = X[i], y = Y[i], z = static_cast<double>(H);
				++N;
				Sx += x; Sy += y; Sz += z;
				Sxx += x * x; Sxy += x * y; Syy += y * y;
				Sxz += x * z; Syz += y * z;
			}
			if (N == 0)
			{
				return Plane;
			}
			Plane.bValid = true;
			const double Mx = Sx / N, My = Sy / N, Mz = Sz / N;
			double B = 0.0, C = 0.0;
			if (N >= 3)
			{
				const double Cxx = Sxx - N * Mx * Mx;
				const double Cyy = Syy - N * My * My;
				const double Cxy = Sxy - N * Mx * My;
				const double Cxz = Sxz - N * Mx * Mz;
				const double Cyz = Syz - N * My * Mz;
				const double Det = Cxx * Cyy - Cxy * Cxy;
				const double Scale = (Cxx + Cyy) * (Cxx + Cyy);
				if (FMath::Abs(Det) > 1.0e-6 * FMath::Max(1.0, Scale) && FMath::IsFinite(Det))
				{
					B = (Cxz * Cyy - Cyz * Cxy) / Det;
					C = (Cyz * Cxx - Cxz * Cxy) / Det;
				}
			}
			B = FMath::Clamp(B, -static_cast<double>(MaxWaterPlaneSlope), static_cast<double>(MaxWaterPlaneSlope));
			C = FMath::Clamp(C, -static_cast<double>(MaxWaterPlaneSlope), static_cast<double>(MaxWaterPlaneSlope));
			Plane.B = B;
			Plane.C = C;
			Plane.A = Mz - B * Mx - C * My;
			return Plane;
		}

		// ------------------------------------------------------------------ contact generation / solver
		/**
		 * Builds contacts for all block sample points whose signed distance to the surface is > PenetrationMinCm.
		 * Surfaces: the terrain heightfield (normal from the height gradient) and optional other-structure top faces (normal +Z).
		 */
		static void BuildContacts(
			const FExoStructure& S,
			const TArray<FBlockBox, TInlineAllocator<32>>& Boxes,
			const FVector& CoMWorldCm,
			const FVector& VelMs,
			const FVector& OmegaRad,
			double InvMass,
			const FMat3& IinvW,
			double PenetrationMinCm,
			FTerrainFn TerrainHeightAt,
			const FSolidTopFn* SolidTopAt,
			TArray<FContact, TInlineAllocator<96>>& OutContacts)
		{
			OutContacts.Reset();
			const FQuat Rot = S.Rotation;
			for (const FBlockBox& B : Boxes)
			{
				const FVector Centre = S.OriginCm + Rot.RotateVector(B.LocalCentreCm);
				for (int32 s = 0; s < 26; ++s)
				{
					const FVector& Off = GBoxSampleOffsets[s];
					const FVector P = Centre + Rot.RotateVector(FVector(Off.X * B.HalfCm.X, Off.Y * B.HalfCm.Y, Off.Z * B.HalfCm.Z));
					double SurfZ = -TNumericLimits<double>::Max();
					bool bHaveSurf = false;
					bool bSolid = false;
					double TerrainH = 0.0;
					float H = 0.0f;
					if (TerrainHeightAt(static_cast<float>(P.X), static_cast<float>(P.Y), H) && FMath::IsFinite(H))
					{
						SurfZ = static_cast<double>(H);
						TerrainH = SurfZ;
						bHaveSurf = true;
					}
					if (SolidTopAt)
					{
						float TopZ = 0.0f;
						if ((*SolidTopAt)(static_cast<float>(P.X), static_cast<float>(P.Y), static_cast<float>(P.Z + SolidTopCaptureAboveCm), TopZ)
							&& FMath::IsFinite(TopZ) && (!bHaveSurf || static_cast<double>(TopZ) > SurfZ))
						{
							SurfZ = static_cast<double>(TopZ);
							bHaveSurf = true;
							bSolid = true;
						}
					}
					if (!bHaveSurf)
					{
						continue;
					}
					const double Pen = SurfZ - P.Z;
					if (Pen <= PenetrationMinCm)
					{
						continue;
					}
					const FVector N = bSolid ? FVector(0.0, 0.0, 1.0) : TerrainNormalAt(TerrainHeightAt, P.X, P.Y, TerrainH);
					const FVector R = (P - CoMWorldCm) * 0.01;
					const FVector Vp = VelMs + Cross(OmegaRad, R);
					const double Vn0 = Dot(Vp, N);
					FContact& C = OutContacts.AddDefaulted_GetRef();
					C.R = R;
					C.N = N;
					C.Jt = FVector::ZeroVector;
					C.Jn = 0.0;
					C.Friction = static_cast<double>(TerrainFrictionMu);
					C.Kn = FMath::Max(1.0e-9, EffectiveInvMass(R, N, InvMass, IinvW));
					const double RestThresholdMs = static_cast<double>(RestitutionVelocityThresholdCmS) * 0.01;
					C.TargetVn = (Vn0 < -RestThresholdMs) ? (-static_cast<double>(TerrainRestitution) * Vn0) : 0.0;
				}
			}
		}

		/** Sequential-impulse (projected Gauss-Seidel) velocity solve: normal impulse with restitution + Coulomb friction cone. */
		static void SolveVelocityContacts(TArray<FContact, TInlineAllocator<96>>& Contacts, FVector& V, FVector& Omega, double InvMass, const FMat3& IinvW, int32 Iterations)
		{
			for (int32 Iter = 0; Iter < Iterations; ++Iter)
			{
				// symmetric Gauss-Seidel: alternate forward / backward sweeps so the result does not depend on contact order
				// (a corner-first sweep on a flat face landing would otherwise inject a large asymmetric spin).
				const bool bForward = (Iter & 1) == 0;
				const int32 NumContacts = Contacts.Num();
				for (int32 k = 0; k < NumContacts; ++k)
				{
					FContact& C = Contacts[bForward ? k : (NumContacts - 1 - k)];
					// normal: accumulated impulse clamped >= 0
					{
						const FVector Vp = V + Cross(Omega, C.R);
						const double Vn = Dot(Vp, C.N);
						double DJn = -(Vn - C.TargetVn) / C.Kn;
						const double NewJn = FMath::Max(0.0, C.Jn + DJn);
						DJn = NewJn - C.Jn;
						C.Jn = NewJn;
						if (DJn != 0.0)
						{
							ApplyImpulse(V, Omega, InvMass, IinvW, C.R, C.N * DJn);
						}
					}
					// friction: accumulated tangent impulse clamped to the Coulomb cone |Jt| <= mu * Jn
					{
						const double MaxFt = C.Friction * C.Jn;
						const FVector Vp = V + Cross(Omega, C.R);
						FVector Vt = Vp - C.N * Dot(Vp, C.N);
						const double VtLen = Vt.Size();
						if (VtLen > 1.0e-9 && MaxFt > 0.0)
						{
							const FVector T = Vt / VtLen;
							const double Kt = FMath::Max(1.0e-9, EffectiveInvMass(C.R, T, InvMass, IinvW));
							FVector NewJt = C.Jt - T * (VtLen / Kt);
							const double NewLen = NewJt.Size();
							if (NewLen > MaxFt)
							{
								NewJt *= (MaxFt / NewLen);
							}
							const FVector Delta = NewJt - C.Jt;
							C.Jt = NewJt;
							ApplyImpulse(V, Omega, InvMass, IinvW, C.R, Delta);
						}
						else if (C.Jt.SizeSquared() > MaxFt * MaxFt)
						{
							const FVector NewJt = MaxFt > 0.0 ? C.Jt.GetUnsafeNormal() * MaxFt : FVector::ZeroVector;
							const FVector Delta = NewJt - C.Jt;
							C.Jt = NewJt;
							ApplyImpulse(V, Omega, InvMass, IinvW, C.R, Delta);
						}
					}
				}
			}
		}

		/**
		 * Nonlinear Gauss-Seidel position projection: pushes penetrating samples (beyond SlopCm) out of the terrain / solid
		 * surfaces using pseudo-impulses applied to the pose (translation of the CoM + rotation via the inverse inertia).
		 * Velocities are untouched, so no energy is added. Leaves the resting body at penetration == SlopCm.
		 */
		static void CorrectPenetration(
			FExoStructure& S,
			const TArray<FBlockBox, TInlineAllocator<32>>& Boxes,
			double InvMass,
			const FMat3& IinvBody,
			FTerrainFn TerrainHeightAt,
			const FSolidTopFn* SolidTopAt,
			double SlopCm,
			double Beta,
			int32 Passes,
			double MaxPositionExcessCm)
		{
			const FVector CoMLocalCm = S.CenterOfMassLocalCm;
			for (int32 Pass = 0; Pass < Passes; ++Pass)
			{
				const FMat3 IinvW = WorldTensor(IinvBody, S.Rotation);
				bool bAny = false;
				for (const FBlockBox& B : Boxes)
				{
					const FVector Centre = S.OriginCm + S.Rotation.RotateVector(B.LocalCentreCm);
					for (int32 s = 0; s < 26; ++s)
					{
						const FVector& Off = GBoxSampleOffsets[s];
						const FVector P = Centre + S.Rotation.RotateVector(FVector(Off.X * B.HalfCm.X, Off.Y * B.HalfCm.Y, Off.Z * B.HalfCm.Z));
						double SurfZ = -TNumericLimits<double>::Max();
						bool bHaveSurf = false;
						bool bSolid = false;
						double TerrainH = 0.0;
						float H = 0.0f;
						if (TerrainHeightAt(static_cast<float>(P.X), static_cast<float>(P.Y), H) && FMath::IsFinite(H))
						{
							SurfZ = static_cast<double>(H);
							TerrainH = SurfZ;
							bHaveSurf = true;
						}
						if (SolidTopAt)
						{
							float TopZ = 0.0f;
							if ((*SolidTopAt)(static_cast<float>(P.X), static_cast<float>(P.Y), static_cast<float>(P.Z + SolidTopCaptureAboveCm), TopZ)
								&& FMath::IsFinite(TopZ) && (!bHaveSurf || static_cast<double>(TopZ) > SurfZ))
							{
								SurfZ = static_cast<double>(TopZ);
								bHaveSurf = true;
								bSolid = true;
							}
						}
						if (!bHaveSurf)
						{
							continue;
						}
						const double Pen = SurfZ - P.Z;
						if (Pen <= SlopCm)
						{
							continue;
						}
						bAny = true;
						const FVector N = bSolid ? FVector(0.0, 0.0, 1.0) : TerrainNormalAt(TerrainHeightAt, P.X, P.Y, TerrainH);
						const FVector CoM = S.OriginCm + S.Rotation.RotateVector(CoMLocalCm);
						const FVector R = (P - CoM) * 0.01;
						const double Kn = FMath::Max(1.0e-9, EffectiveInvMass(R, N, InvMass, IinvW));
						// Per-contact correction budget: a deep high-speed penetration (several cm in one substep) is resolved in
						// bounded steps so that the Gauss-Seidel sweep can never overshoot / launch the body sideways.
						const double ExcessCm = FMath::Min(Pen - SlopCm, MaxPositionExcessCm);
						const double Lambda = Beta * ExcessCm * 0.01 / Kn; // kg*m (pseudo impulse)
						// translation of the CoM
						const FVector DeltaCoMCm = N * (Lambda * InvMass) * 100.0;
						// rotation about the CoM via the inverse inertia
						FVector DeltaTheta = MulVec(IinvW, Cross(R, N * Lambda)); // rad
						const double Angle = DeltaTheta.Size();
						// Stability guard: the rotation part may move the contact point by at most half of the excess it removes
						// (|dTheta| * |r| <= 0.5 * excess), so the Gauss-Seidel sweep can never overshoot / rock the body.
						const double RLen = R.Size();
						const double MaxStep = FMath::Min(0.12, RLen > 1.0e-6 ? (0.5 * ExcessCm * 0.01 / RLen) : 0.0);
						if (Angle > MaxStep && Angle > 1.0e-12)
						{
							DeltaTheta *= MaxStep / Angle;
						}
						const double UseAngle = FMath::Min(Angle, MaxStep);
						if (UseAngle > 1.0e-9)
						{
							const FQuat DQ(DeltaTheta / Angle, UseAngle);
							S.Rotation = (DQ * S.Rotation).GetNormalized();
						}
						S.OriginCm = CoM + DeltaCoMCm - S.Rotation.RotateVector(CoMLocalCm);
					}
				}
				if (!bAny)
				{
					break;
				}
			}
		}

		// ------------------------------------------------------------------ one substep
		/** Returns true when the structure is RESTING on solid ground (velocities zeroed). */
		static bool Substep(FExoStructure& S, const TArray<FBlockBox, TInlineAllocator<32>>& Boxes, FTerrainFn TerrainHeightAt, FWaterFn WaterSurfaceAt, const FSolidTopFn* SolidTopAt, double H, const FMat3& IBody, const FMat3& IinvBody)
		{
			const double MassKg = FMath::Max(1.0, static_cast<double>(S.TotalMassKg));
			const double InvMass = 1.0 / MassKg;
			FVector CoM = S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm);
			FVector V = S.LinearVelocity * 0.01;                 // m/s
			FVector Omega = S.AngularVelocity * (PI / 180.0);   // rad/s (world space)
			if (V.ContainsNaN()) V = FVector::ZeroVector;
			if (Omega.ContainsNaN()) Omega = FVector::ZeroVector;

			// ---- buoyancy for the current pose (exact clipping; refreshes S.Submerged*, S.NetForceN)
			FVector CoBLocal = S.CenterOfMassLocalCm;
			const bool bAnyWater = ComputeBuoyancy(S, WaterSurfaceAt, &CoBLocal);
			const double SubFrac = FMath::Clamp(static_cast<double>(S.SubmergedFraction), 0.0, 1.0);
			const double VSubM3 = FMath::Max(0.0, static_cast<double>(S.SubmergedVolumeCm3)) * 1.0e-6;
			const double FullM3 = FMath::Max(1.0e-6, static_cast<double>(S.BuoyancyVolumeCm3) * 1.0e-6);
			const double AddedMassKg = bAnyWater ? static_cast<double>(AddedMassCoefficient) * WaterDensityKgM3 * VSubM3 : 0.0;
			const double MEff = MassKg + AddedMassKg;

			// ---- forces: gravity at the CoM + buoyancy along world up at the CoB -> torque (CoB - CoM) x F
			const double BuoyForceN = WaterDensityKgM3 * GravityMS2 * VSubM3;
			const double GravityN = MassKg * GravityMS2;
			V.Z += ((BuoyForceN - GravityN) / MEff) * H;
			const FMat3 IW = WorldTensor(IBody, S.Rotation);
			const FMat3 IinvW = WorldTensor(IinvBody, S.Rotation);
			if (bAnyWater && BuoyForceN > 0.0)
			{
				const FVector CoBWorld = S.OriginCm + S.Rotation.RotateVector(CoBLocal);
				const FVector RB = (CoBWorld - CoM) * 0.01;
				const FVector BuoyTorque = Cross(RB, FVector(0.0, 0.0, BuoyForceN));
				Omega += MulVec(IinvW, BuoyTorque) * H;
			}

			// ---- linear damping in air + water drag relative to still water:
			//   F_lin  = -WaterHeaveDamping * rho * A_wp * sqrt(g * L) * V   (wave-making / viscous damping, only for blocks cut by the surface)
			//   F_quad = -0.5 * rho * Cd * A_ref * |V| * V                   (bluff-body form drag; A_ref = V_sub^(2/3), floored at 2 % of V_full)
			V *= FMath::Exp(-static_cast<double>(AirLinearDamping) * H);
			if (bAnyWater && VSubM3 > 0.0)
			{
				const double SpeedMs = V.Size();
				if (SpeedMs > 0.001)
				{
					const double ARefM2 = FMath::Pow(FMath::Max(VSubM3, 0.02 * FullM3), 2.0 / 3.0);
					const double LCharM = FMath::Pow(FullM3, 1.0 / 3.0);
					const double AWpM2 = FMath::Max(0.0, static_cast<double>(S.WaterplaneAreaCm2)) * 1.0e-4;
					const double CLin = static_cast<double>(WaterHeaveDamping) * WaterDensityKgM3 * AWpM2 * FMath::Sqrt(GravityMS2 * FMath::Max(0.05, LCharM));
					const double DragN = CLin * SpeedMs + 0.5 * WaterDensityKgM3 * WaterDragCoefficient * ARefM2 * SpeedMs * SpeedMs;
					const double DeltaV = FMath::Min(SpeedMs, (DragN / MEff) * H);
					V -= (V / SpeedMs) * DeltaV;
				}
			}

			// ---- angular damping: linear (air / water) + quadratic rotational water drag (scales with world inertia -> size invariant)
			{
				const double Om = Omega.Size();
				const double Rate = FMath::Lerp(static_cast<double>(AirAngularDamping), static_cast<double>(WaterAngularDamping), SubFrac)
					+ static_cast<double>(WaterQuadraticAngularDrag) * SubFrac * Om;
				Omega *= FMath::Exp(-Rate * H);
				// gyroscopic term -omega x (I_w omega), explicit with a per-substep change guard
				if (SubFrac <= 0.5 && Om > 1.0e-4)
				{
					const FVector Gyro = Cross(Omega, MulVec(IW, Omega));
					FVector DW = MulVec(IinvW, -Gyro) * H;
					const double MaxDW = 0.05 * Om;
					const double DWLen = DW.Size();
					if (DWLen > MaxDW && DWLen > 1.0e-12)
					{
						DW *= MaxDW / DWLen;
					}
					Omega += DW;
				}
			}

			// ---- clamps + NaN guards
			if (V.ContainsNaN()) V = FVector::ZeroVector;
			if (Omega.ContainsNaN()) Omega = FVector::ZeroVector;
			{
				const double MaxVms = static_cast<double>(MaxLinearSpeedCmS) * 0.01;
				const double VLen = V.Size();
				if (VLen > MaxVms)
				{
					V *= MaxVms / VLen;
				}
				const double MaxOmRad = FMath::DegreesToRadians(static_cast<double>(MaxAngularVelocityDegS));
				const double OmLen = Omega.Size();
				if (OmLen > MaxOmRad)
				{
					Omega *= MaxOmRad / OmLen;
				}
			}

			// ---- water sleep: floating at equilibrium -> zero velocities, no integration, not "resting on terrain"
			const double SpeedCmS = V.Size() * 100.0;
			const double AngSpeedDeg = FMath::RadiansToDegrees(Omega.Size());
			if (bAnyWater && SubFrac > 0.02 && SpeedCmS < SleepLinearSpeedCmS && AngSpeedDeg < SleepAngularSpeedDegS && FMath::Abs(S.NetForceN) < SleepNetForceN)
			{
				S.LinearVelocity = FVector::ZeroVector;
				S.AngularVelocity = FVector::ZeroVector;
				S.DynamicsRestTimeSec = 0.0f;
				return false;
			}

			// ---- contacts at the current pose (pre-solve velocities give the restitution bias)
			TArray<FContact, TInlineAllocator<96>> Contacts;
			BuildContacts(S, Boxes, CoM, V, Omega, InvMass, IinvW, 0.0, TerrainHeightAt, SolidTopAt, Contacts);
			const bool bContact = Contacts.Num() > 0;
			if (bContact)
			{
				SolveVelocityContacts(Contacts, V, Omega, InvMass, IinvW, ContactVelocityIterations);
				// ground contact damping: creeping + rolling resistance (Coulomb friction handles the rest)
				V *= FMath::Exp(-static_cast<double>(GroundLinearDamping) * H);
				Omega *= FMath::Exp(-static_cast<double>(GroundAngularDamping) * H);
			}

			// ---- integrate: translation of the CoM + quaternion rotation about the CoM
			CoM += V * (H * 100.0);
			{
				const double Om = Omega.Size();
				if (Om > 1.0e-7)
				{
					const FQuat DQ(Omega / Om, Om * H);
					S.Rotation = (DQ * S.Rotation).GetNormalized();
				}
			}
			S.OriginCm = CoM - S.Rotation.RotateVector(S.CenterOfMassLocalCm);

			// ---- position projection (no velocity change): remove penetration beyond ContactSlopCm
			CorrectPenetration(S, Boxes, InvMass, IinvBody, TerrainHeightAt, SolidTopAt, static_cast<double>(ContactSlopCm), static_cast<double>(PositionCorrectionBeta), PositionCorrectionPasses, static_cast<double>(MaxPositionCorrectionPerPassCm));

			// ---- resting rule: persistent contact + speeds below the thresholds for RestHoldTimeSec
			const double FinalSpeedCmS = V.Size() * 100.0;
			const double FinalAngDeg = FMath::RadiansToDegrees(Omega.Size());
			bool bResting = false;
			if (bContact && FinalSpeedCmS < RestLinearSpeedCmS && FinalAngDeg < RestAngularSpeedDegS)
			{
				S.DynamicsRestTimeSec += static_cast<float>(H);
				if (S.DynamicsRestTimeSec >= RestHoldTimeSec)
				{
					V = FVector::ZeroVector;
					Omega = FVector::ZeroVector;
					bResting = true;
				}
			}
			else
			{
				S.DynamicsRestTimeSec = 0.0f;
			}

			// ---- write back (with the emergency NaN guard)
			if (S.OriginCm.ContainsNaN() || S.Rotation.ContainsNaN() || V.ContainsNaN() || Omega.ContainsNaN())
			{
				S.LinearVelocity = FVector::ZeroVector;
				S.AngularVelocity = FVector::ZeroVector;
				S.DynamicsRestTimeSec = 0.0f;
				return false;
			}
			S.Rotation = S.Rotation.GetNormalized();
			if (bResting)
			{
				S.LinearVelocity = FVector::ZeroVector;
				S.AngularVelocity = FVector::ZeroVector;
				return true;
			}
			S.LinearVelocity = (V * 100.0).GetClampedToMaxSize(MaxLinearSpeedCmS);
			S.AngularVelocity = (Omega * (180.0 / PI)).GetClampedToMaxSize(MaxAngularVelocityDegS);
			return false;
		}
	} // namespace DynDetail

	bool GetBlockMassInfo(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, FBlockMassInfo& OutInfo)
	{
		OutInfo = FBlockMassInfo();
		if (!Def)
		{
			return false;
		}
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(Def, S.GridKind);
		const FVector SizeCm(SizeCells.X * CellCm, SizeCells.Y * CellCm, SizeCells.Z * CellCm);
		OutInfo.SizeCm = SizeCm;
		OutInfo.LocalCentreCm = S.CellToLocalCm(Block.Cell) + SizeCm * 0.5;
		OutInfo.bPhysical = Block.Progress > 0;
		const double VolumeCm3 = SizeCm.X * SizeCm.Y * SizeCm.Z;
		OutInfo.MassKg = Def->MassKg > 0.0f ? Def->MassKg : static_cast<float>(VolumeCm3 * 1.0e-6 * FallbackBlockDensityKgM3);
		OutInfo.BuoyancyVolumeCm3 = Def->BuoyancyVolumeCm3 > 0.0f ? Def->BuoyancyVolumeCm3 : static_cast<float>(VolumeCm3);
		return true;
	}

	static double StackListMassKg(const TArray<FExoItemStack>& Stacks)
	{
		double Mass = 0.0;
		for (const FExoItemStack& Stack : Stacks)
		{
			if (Stack.IsEmpty())
			{
				continue;
			}
			const FExoItemDef* Item = ExoItems::Find(Stack.ItemId);
			if (Item && Item->MassKg > 0.0f)
			{
				Mass += static_cast<double>(Item->MassKg) * static_cast<double>(Stack.Count);
			}
		}
		return Mass;
	}

	void RecomputeMassProperties(FExoStructure& S)
	{
		ExoBlocks::EnsureInit();
		ExoItems::EnsureInit();
		double BlockMass = 0.0;
		double InvMass = 0.0;
		double BuoyVol = 0.0;
		FVector WeightedCentre = FVector::ZeroVector;
		struct FMassEntry
		{
			FVector LocalCentreCm;
			FVector SizeCm;
			double MassKg;
		};
		TArray<FMassEntry, TInlineAllocator<32>> Entries;
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			FBlockMassInfo Info;
			if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
			{
				continue;
			}
			const double BlockInvMass = StackListMassKg(Block.InputItems) + StackListMassKg(Block.OutputItems);
			const double EntryMass = static_cast<double>(Info.MassKg) + BlockInvMass;
			FMassEntry& Entry = Entries.AddDefaulted_GetRef();
			Entry.LocalCentreCm = Info.LocalCentreCm;
			Entry.SizeCm = Info.SizeCm;
			Entry.MassKg = EntryMass;
			BlockMass += static_cast<double>(Info.MassKg);
			InvMass += BlockInvMass;
			BuoyVol += static_cast<double>(Info.BuoyancyVolumeCm3);
			WeightedCentre += Info.LocalCentreCm * EntryMass;
		}
		const double Total = BlockMass + InvMass;
		S.BlockMassKg = static_cast<float>(BlockMass);
		S.InventoryMassKg = static_cast<float>(InvMass);
		S.TotalMassKg = static_cast<float>(Total);
		S.BuoyancyVolumeCm3 = static_cast<float>(BuoyVol);
		if (Total > 1.0e-6)
		{
			S.CenterOfMassLocalCm = WeightedCentre / Total;
		}
		else
		{
			// No mass: fall back to the local bounds centre.
			FBox LocalBounds(ForceInit);
			const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				const FIntVector Size = ExoStructureOps::BlockSizeCells(Def, S.GridKind);
				const FVector Min = S.CellToLocalCm(Block.Cell);
				LocalBounds += Min;
				LocalBounds += Min + FVector(Size.X * CellCm, Size.Y * CellCm, Size.Z * CellCm);
			}
			S.CenterOfMassLocalCm = LocalBounds.IsValid ? LocalBounds.GetCenter() : FVector::ZeroVector;
		}
		S.GravityForceN = S.TotalMassKg * GravityMS2;

		// ---- Stage 5.8: body-space inertia tensor about the CoM (kg*m^2), rows/cols = local X, Y, Z
		DynDetail::FMat3 Inertia = DynDetail::ZeroMat3();
		const FVector CoMM = S.CenterOfMassLocalCm * 0.01;
		for (const FMassEntry& Entry : Entries)
		{
			const double M = Entry.MassKg;
			if (M <= 0.0)
			{
				continue;
			}
			const FVector Rm = Entry.LocalCentreCm * 0.01 - CoMM;
			const double SX = Entry.SizeCm.X * 0.01, SY = Entry.SizeCm.Y * 0.01, SZ = Entry.SizeCm.Z * 0.01;
			// box inertia about the block centre + parallel-axis term m*((r.r)*E - r r^T)
			Inertia.M[0][0] += M * ((SY * SY + SZ * SZ) / 12.0 + (Rm.Y * Rm.Y + Rm.Z * Rm.Z));
			Inertia.M[1][1] += M * ((SX * SX + SZ * SZ) / 12.0 + (Rm.X * Rm.X + Rm.Z * Rm.Z));
			Inertia.M[2][2] += M * ((SX * SX + SY * SY) / 12.0 + (Rm.X * Rm.X + Rm.Y * Rm.Y));
			Inertia.M[0][1] -= M * Rm.X * Rm.Y;
			Inertia.M[0][2] -= M * Rm.X * Rm.Z;
			Inertia.M[1][2] -= M * Rm.Y * Rm.Z;
		}
		Inertia.M[1][0] = Inertia.M[0][1];
		Inertia.M[2][0] = Inertia.M[0][2];
		Inertia.M[2][1] = Inertia.M[1][2];
		bool bInertiaOk = false;
		if (Entries.Num() > 0 && Inertia.M[0][0] + Inertia.M[1][1] + Inertia.M[2][2] > 1.0e-9)
		{
			// Regularize degenerate (thin / collinear) shapes: every diagonal is at least 2 % of the largest one.
			const double MaxD = FMath::Max3(Inertia.M[0][0], Inertia.M[1][1], Inertia.M[2][2]);
			const double MinD = FMath::Max(1.0e-4, 0.02 * MaxD);
			Inertia.M[0][0] = FMath::Max(Inertia.M[0][0], MinD);
			Inertia.M[1][1] = FMath::Max(Inertia.M[1][1], MinD);
			Inertia.M[2][2] = FMath::Max(Inertia.M[2][2], MinD);
			DynDetail::FMat3 Inv;
			if (DynDetail::Invert3(Inertia, Inv))
			{
				DynDetail::ToFMatrix(Inertia, S.InertiaBodyKgM2);
				DynDetail::ToFMatrix(Inv, S.InverseInertiaBodyKgM2);
				bInertiaOk = true;
			}
		}
		if (!bInertiaOk)
		{
			// No mass / singular: identity tensors (the physics step bails out when TotalMassKg <= 0).
			S.InertiaBodyKgM2 = FMatrix::Identity;
			S.InverseInertiaBodyKgM2 = FMatrix::Identity;
		}
		S.bInertiaValid = true;
	}

	bool IsStructureGrounded(const FExoStructure& S, FTerrainFn TerrainHeightAt, float ToleranceCm, bool& bOutTerrainKnown)
	{
		bOutTerrainKnown = false;
		ExoBlocks::EnsureInit();
		const FVector AX = S.Rotation.RotateVector(FVector(1, 0, 0));
		const FVector AY = S.Rotation.RotateVector(FVector(0, 1, 0));
		const FVector AZ = S.Rotation.RotateVector(FVector(0, 0, 1));
		bool bAnyPhysical = false;
		bool bAnyKnown = false;
		double MinClearance = TNumericLimits<double>::Max();
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			if (Block.Progress == 0)
			{
				continue; // frames are ghosts
			}
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			FBlockMassInfo Info;
			if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
			{
				continue;
			}
			bAnyPhysical = true;
			const FVector Centre = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
			const FVector Half = Info.SizeCm * 0.5;
			// Stage 5.8: the 8 ORIENTED corners of the block box (not the world AABB, not "max terrain under the footprint").
			for (int32 c = 0; c < 8; ++c)
			{
				const FVector P = Centre
					+ AX * ((c & 1) ? Half.X : -Half.X)
					+ AY * ((c & 2) ? Half.Y : -Half.Y)
					+ AZ * ((c & 4) ? Half.Z : -Half.Z);
				float H = 0.0f;
				if (TerrainHeightAt(static_cast<float>(P.X), static_cast<float>(P.Y), H) && FMath::IsFinite(H))
				{
					bAnyKnown = true;
					MinClearance = FMath::Min(MinClearance, P.Z - static_cast<double>(H));
				}
			}
		}
		if (!bAnyPhysical)
		{
			bOutTerrainKnown = true;
			return true;
		}
		bOutTerrainKnown = bAnyKnown;
		if (!bAnyKnown)
		{
			return true; // unknown terrain: treat as grounded (no runaway physics without terrain)
		}
		return MinClearance <= static_cast<double>(FMath::Max(0.0f, ToleranceCm));
	}

	namespace DynDetail
	{
		inline double Cross2(const FVector2D& A, const FVector2D& B)
		{
			return A.X * B.Y - A.Y * B.X;
		}

		/** 2D convex hull (Andrew monotone chain), CCW, no collinear points. */
		static void ConvexHull2D(TArray<FVector2D, TInlineAllocator<64>>& Pts, TArray<FVector2D, TInlineAllocator<64>>& OutHull)
		{
			OutHull.Reset();
			Pts.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X || (A.X == B.X && A.Y < B.Y); });
			// drop duplicates
			int32 Unique = 0;
			for (int32 i = 0; i < Pts.Num(); ++i)
			{
				if (Unique == 0 || FVector2D::DistSquared(Pts[i], Pts[Unique - 1]) > 1.0e-8)
				{
					Pts[Unique++] = Pts[i];
				}
			}
			Pts.SetNum(Unique);
			const int32 N = Pts.Num();
			if (N < 3)
			{
				OutHull.Append(Pts);
				return;
			}
			TArray<FVector2D, TInlineAllocator<128>> H;
			H.SetNumUninitialized(2 * N);
			int32 K = 0;
			for (int32 i = 0; i < N; ++i)
			{
				while (K >= 2 && Cross2(H[K - 1] - H[K - 2], Pts[i] - H[K - 1]) <= 0.0)
				{
					--K;
				}
				H[K++] = Pts[i];
			}
			for (int32 i = N - 2, T = K + 1; i >= 0; --i)
			{
				while (K >= T && Cross2(H[K - 1] - H[K - 2], Pts[i] - H[K - 1]) <= 0.0)
				{
					--K;
				}
				H[K++] = Pts[i];
			}
			OutHull.Append(H.GetData(), K - 1);
		}
	} // namespace DynDetail

	bool IsStructureStaticallyStable(const FExoStructure& S, FTerrainFn TerrainHeightAt, float ContactToleranceCm, bool& bOutTerrainKnown, float FrictionMu)
	{
		using namespace DynDetail;
		bOutTerrainKnown = false;
		ExoBlocks::EnsureInit();
		const FVector AX = S.Rotation.RotateVector(FVector(1, 0, 0));
		const FVector AY = S.Rotation.RotateVector(FVector(0, 1, 0));
		const FVector AZ = S.Rotation.RotateVector(FVector(0, 0, 1));
		TArray<FVector2D, TInlineAllocator<64>> ContactsXY;
		bool bAnyPhysical = false;
		bool bAnyKnown = false;
		const double SupportTol = FMath::Max(0.0, static_cast<double>(ContactToleranceCm));
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			if (Block.Progress == 0)
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			FBlockMassInfo Info;
			if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
			{
				continue;
			}
			bAnyPhysical = true;
			const FVector Centre = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
			const FVector Half = Info.SizeCm * 0.5;
			for (int32 c = 0; c < 8; ++c)
			{
				const FVector P = Centre
					+ AX * ((c & 1) ? Half.X : -Half.X)
					+ AY * ((c & 2) ? Half.Y : -Half.Y)
					+ AZ * ((c & 4) ? Half.Z : -Half.Z);
				float H = 0.0f;
				if (!TerrainHeightAt(static_cast<float>(P.X), static_cast<float>(P.Y), H) || !FMath::IsFinite(H))
				{
					continue;
				}
				bAnyKnown = true;
				if (P.Z - static_cast<double>(H) <= SupportTol)
				{
					ContactsXY.Add(FVector2D(P.X, P.Y));
				}
			}
		}
		if (!bAnyPhysical)
		{
			bOutTerrainKnown = true;
			return true;
		}
		bOutTerrainKnown = bAnyKnown;
		if (!bAnyKnown)
		{
			return true; // unknown terrain: stay static (no runaway physics without terrain)
		}
		// (a) support contact set: at least 3 non-collinear terrain-touching corners
		if (ContactsXY.Num() < 3)
		{
			return false;
		}
		TArray<FVector2D, TInlineAllocator<64>> Hull;
		ConvexHull2D(ContactsXY, Hull);
		const int32 NumHull = Hull.Num();
		if (NumHull < 3)
		{
			return false;
		}
		double Area2 = 0.0;
		for (int32 i = 0; i < NumHull; ++i)
		{
			const FVector2D& A = Hull[i];
			const FVector2D& B = Hull[(i + 1) % NumHull];
			Area2 += A.X * B.Y - B.X * A.Y;
		}
		if (FMath::Abs(Area2) * 0.5 < 4.0)
		{
			return false; // degenerate support line (< 4 cm^2)
		}
		if (Area2 < 0.0)
		{
			for (int32 i = 0; i < NumHull / 2; ++i)
			{
				Swap(Hull[i], Hull[NumHull - 1 - i]);
			}
		}
		// shrink the polygon inward toward its centroid (the CoM must be safely inside the support polygon)
		FVector2D HullCentre(0.0, 0.0);
		for (const FVector2D& V : Hull)
		{
			HullCentre += V;
		}
		HullCentre /= static_cast<double>(NumHull);
		for (FVector2D& V : Hull)
		{
			const FVector2D D = V - HullCentre;
			const double Len = D.Size();
			if (Len > 1.0e-6)
			{
				const double Move = FMath::Min(static_cast<double>(SupportPolygonShrinkCm), 0.1 * Len);
				V = HullCentre + D * ((Len - Move) / Len);
			}
		}
		// (b) horizontal CoM projection inside the (shrunk) convex support polygon (CCW: every edge cross >= 0)
		const FVector CoMWorld = S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm);
		const FVector2D CoMXY(CoMWorld.X, CoMWorld.Y);
		for (int32 i = 0; i < NumHull; ++i)
		{
			const FVector2D& A = Hull[i];
			const FVector2D& B = Hull[(i + 1) % NumHull];
			if (Cross2(B - A, CoMXY - A) < 0.0)
			{
				return false;
			}
		}
		// (c) terrain slope at the CoM must not exceed the friction angle atan(mu) (+ small margin)
		{
			const double E = 20.0;
			float Hxp = 0.0f, Hxm = 0.0f, Hyp = 0.0f, Hym = 0.0f;
			const bool bXP = TerrainHeightAt(static_cast<float>(CoMWorld.X + E), static_cast<float>(CoMWorld.Y), Hxp) && FMath::IsFinite(Hxp);
			const bool bXM = TerrainHeightAt(static_cast<float>(CoMWorld.X - E), static_cast<float>(CoMWorld.Y), Hxm) && FMath::IsFinite(Hxm);
			const bool bYP = TerrainHeightAt(static_cast<float>(CoMWorld.X), static_cast<float>(CoMWorld.Y + E), Hyp) && FMath::IsFinite(Hyp);
			const bool bYM = TerrainHeightAt(static_cast<float>(CoMWorld.X), static_cast<float>(CoMWorld.Y - E), Hym) && FMath::IsFinite(Hym);
			if ((bXP && bXM) || (bYP && bYM))
			{
				const double Dx = (bXP && bXM) ? (static_cast<double>(Hxp) - static_cast<double>(Hxm)) / (2.0 * E) : 0.0;
				const double Dy = (bYP && bYM) ? (static_cast<double>(Hyp) - static_cast<double>(Hym)) / (2.0 * E) : 0.0;
				const double SlopeRad = FMath::Atan(FMath::Sqrt(Dx * Dx + Dy * Dy));
				const double FrictionAngleRad = FMath::Atan(FMath::Max(0.0, static_cast<double>(FrictionMu)))
					+ FMath::DegreesToRadians(static_cast<double>(SupportSlopeMarginDeg));
				if (SlopeRad > FrictionAngleRad + 1.0e-4)
				{
					return false;
				}
			}
		}
		return true;
	}

	bool ComputeBuoyancy(FExoStructure& S, FWaterFn WaterSurfaceAt, FVector* OutCentreOfBuoyancyLocalCm)
	{
		ExoBlocks::EnsureInit();
		const DynDetail::FWaterPlane Plane = DynDetail::FitWaterPlane(S, WaterSurfaceAt);
		double SubVol = 0.0;
		double WaterplaneAreaCm2 = 0.0;
		FVector WeightedCentreLocal = FVector::ZeroVector;
		bool bAnyWater = false;
		if (Plane.bValid)
		{
			// water plane in normal form N.p <= D (submerged side); N points up / out of the water
			const double GradLen = FMath::Sqrt(1.0 + Plane.B * Plane.B + Plane.C * Plane.C);
			const FVector PlaneN(-Plane.B / GradLen, -Plane.C / GradLen, 1.0 / GradLen);
			const double PlaneD = Plane.A / GradLen;
			const FQuat InvRot = S.Rotation.Inverse();
			const FVector AX = S.Rotation.RotateVector(FVector(1, 0, 0));
			const FVector AY = S.Rotation.RotateVector(FVector(0, 1, 0));
			const FVector AZ = S.Rotation.RotateVector(FVector(0, 0, 1));
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				if (Block.Progress == 0)
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				FBlockMassInfo Info;
				if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				const FVector Centre = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
				const FVector Half = Info.SizeCm * 0.5;
				double ClipVolCm3 = 0.0;
				FVector ClipCentroidWorld = Centre;
				if (!DynDetail::ClipBoxByPlane(Centre, AX, AY, AZ, Half, PlaneN, PlaneD, ClipVolCm3, ClipCentroidWorld))
				{
					continue;
				}
				const double BoxVolCm3 = FMath::Max(1.0, 8.0 * Half.X * Half.Y * Half.Z);
				const double Frac = FMath::Clamp(ClipVolCm3 / BoxVolCm3, 0.0, 1.0);
				if (Frac <= 0.0)
				{
					continue;
				}
				bAnyWater = true;
				// The def's displacement volume encodes porous/effective volume (walls, frames): scale the clipped bbox fraction by it.
				const double VSub = static_cast<double>(Info.BuoyancyVolumeCm3) * Frac;
				SubVol += VSub;
				WeightedCentreLocal += InvRot.RotateVector(ClipCentroidWorld - S.OriginCm) * VSub;
				// Stage 5.8: effective waterplane area = effective volume / vertical extent of the blocks cut by the surface.
				if (Frac < 0.9999)
				{
					double MinZ = TNumericLimits<double>::Max(), MaxZ = -TNumericLimits<double>::Max();
					for (int32 c = 0; c < 8; ++c)
					{
						const double SX = (c & 1) ? 1.0 : -1.0;
						const double SY = (c & 2) ? 1.0 : -1.0;
						const double SZ = (c & 4) ? 1.0 : -1.0;
						const double CZ = Centre.Z + AX.Z * (SX * Half.X) + AY.Z * (SY * Half.Y) + AZ.Z * (SZ * Half.Z);
						MinZ = FMath::Min(MinZ, CZ);
						MaxZ = FMath::Max(MaxZ, CZ);
					}
					WaterplaneAreaCm2 += static_cast<double>(Info.BuoyancyVolumeCm3) / FMath::Max(1.0, MaxZ - MinZ);
				}
			}
		}
		S.SubmergedVolumeCm3 = static_cast<float>(SubVol);
		S.WaterplaneAreaCm2 = static_cast<float>(WaterplaneAreaCm2);
		S.SubmergedFraction = FMath::Clamp(static_cast<float>(SubVol / FMath::Max(1.0, static_cast<double>(S.BuoyancyVolumeCm3))), 0.0f, 1.0f);
		S.BuoyancyForceN = static_cast<float>(WaterDensityKgM3 * GravityMS2 * SubVol * 1.0e-6);
		S.GravityForceN = S.TotalMassKg * GravityMS2;
		S.NetForceN = S.BuoyancyForceN - S.GravityForceN;
		if (OutCentreOfBuoyancyLocalCm)
		{
			*OutCentreOfBuoyancyLocalCm = SubVol > 1.0e-6 ? WeightedCentreLocal / SubVol : S.CenterOfMassLocalCm;
		}
		return bAnyWater;
	}

	void ClearBuoyancy(FExoStructure& S)
	{
		S.SubmergedVolumeCm3 = 0.0f;
		S.SubmergedFraction = 0.0f;
		S.WaterplaneAreaCm2 = 0.0f;
		S.BuoyancyForceN = 0.0f;
		S.GravityForceN = S.TotalMassKg * GravityMS2;
		S.NetForceN = 0.0f;
	}

	void AppendStructureTopFaces(const FExoStructure& S, TArray<FSolidTopFace>& OutFaces)
	{
		ExoBlocks::EnsureInit();
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			if (Block.Progress == 0)
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			FBlockMassInfo Info;
			if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
			{
				continue;
			}
			FSolidTopFace& Face = OutFaces.AddDefaulted_GetRef();
			Face.CentreWorldCm = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
			Face.Rotation = S.Rotation.GetNormalized();
			Face.HalfCm = Info.SizeCm * 0.5;
		}
	}

	bool QuerySolidTopAt(const TArray<FSolidTopFace>& Faces, float XCm, float YCm, float BelowZ, float& OutTopZcm)
	{
		bool bFound = false;
		double BestZ = -TNumericLimits<double>::Max();
		const double MinZ = static_cast<double>(BelowZ) - SolidTopSearchDepthCm;
		for (const FSolidTopFace& F : Faces)
		{
			const FVector Ax = F.Rotation.RotateVector(FVector(1, 0, 0));
			const FVector Ay = F.Rotation.RotateVector(FVector(0, 1, 0));
			const FVector Az = F.Rotation.RotateVector(FVector(0, 0, 1));
			if (FMath::Abs(Az.Z) < 0.2)
			{
				continue; // top face nearly vertical: not a landing surface
			}
			const FVector TopCentre = F.CentreWorldCm + Az * F.HalfCm.Z;
			// Solve TopCentre.XY + lx*Ax.XY + ly*Ay.XY = (XCm, YCm)
			const double Det = Ax.X * Ay.Y - Ay.X * Ax.Y;
			if (FMath::Abs(Det) < 1.0e-4)
			{
				continue;
			}
			const double Dx = static_cast<double>(XCm) - TopCentre.X;
			const double Dy = static_cast<double>(YCm) - TopCentre.Y;
			const double Lx = (Dx * Ay.Y - Dy * Ay.X) / Det;
			const double Ly = (Ax.X * Dy - Ax.Y * Dx) / Det;
			if (FMath::Abs(Lx) > F.HalfCm.X + 0.5 || FMath::Abs(Ly) > F.HalfCm.Y + 0.5)
			{
				continue;
			}
			const double TopZ = TopCentre.Z + Lx * Ax.Z + Ly * Ay.Z;
			if (TopZ <= static_cast<double>(BelowZ) && TopZ >= MinZ && TopZ > BestZ)
			{
				BestZ = TopZ;
				bFound = true;
			}
		}
		if (bFound)
		{
			OutTopZcm = static_cast<float>(BestZ);
		}
		return bFound;
	}

	bool StepDynamicPhysics(FExoStructure& S, FTerrainFn TerrainHeightAt, FWaterFn WaterSurfaceAt, float Dt, FSolidTopFn SolidTopAt)
	{
		if (Dt <= 0.0f || S.Blocks.Num() == 0)
		{
			return false;
		}
		ExoBlocks::EnsureInit();
		if (!S.bInertiaValid || S.TotalMassKg <= 0.0f)
		{
			RecomputeMassProperties(S);
		}
		if (S.TotalMassKg <= 0.0f)
		{
			return false;
		}
		if (S.OriginCm.ContainsNaN() || S.Rotation.ContainsNaN() || S.LinearVelocity.ContainsNaN() || S.AngularVelocity.ContainsNaN())
		{
			// Emergency guard (should never happen): drop velocities and stay put.
			S.LinearVelocity = FVector::ZeroVector;
			S.AngularVelocity = FVector::ZeroVector;
			return false;
		}
		if (!(S.Rotation.SizeSquared() > 0.25))
		{
			S.Rotation = FQuat::Identity;
		}
		S.Rotation = S.Rotation.GetNormalized();
		TArray<DynDetail::FBlockBox, TInlineAllocator<32>> Boxes;
		DynDetail::BuildBlockBoxes(S, Boxes);
		if (Boxes.Num() == 0)
		{
			return false;
		}
		const DynDetail::FMat3 IBody = DynDetail::FromFMatrix(S.InertiaBodyKgM2);
		const DynDetail::FMat3 IinvBody = DynDetail::FromFMatrix(S.InverseInertiaBodyKgM2);

		// ---- adaptive substeps: <= TargetSubstepDt (clamped to MaxSubstepsPerCall), each <= MaxSubstepDt
		const int32 NumSubsteps = FMath::Clamp(FMath::CeilToInt(Dt / TargetSubstepDt), 1, MaxSubstepsPerCall);
		const double H = FMath::Min(static_cast<double>(Dt) / static_cast<double>(NumSubsteps), static_cast<double>(MaxSubstepDt));
		bool bResting = false;
		for (int32 Sub = 0; Sub < NumSubsteps; ++Sub)
		{
			if (DynDetail::Substep(S, Boxes, TerrainHeightAt, WaterSurfaceAt, &SolidTopAt, H, IBody, IinvBody))
			{
				bResting = true;
				break; // resting: velocities are zeroed, the remaining time of this call is a no-op
			}
		}
		return bResting;
	}

	FExoConEvent MakeMotionSyncEvent(const FExoStructure& S)
	{
		FExoConEvent Ev;
		Ev.Type = static_cast<uint8>(EExoConEventType::StructureMotionSync);
		Ev.GridId = S.Id;
		Ev.IntA = static_cast<int32>(S.GridKind);
		Ev.VecA = S.OriginCm;
		Ev.RotA = S.Rotation.Rotator();
		Ev.FloatA = S.LinearVelocity.X;
		Ev.FloatB = S.LinearVelocity.Y;
		Ev.FloatC = S.LinearVelocity.Z;
		Ev.FloatD = static_cast<float>(S.AngularVelocity.Size());
		return Ev;
	}

	void ApplyMotionSyncEvent(FExoStructure& S, const FExoConEvent& Event)
	{
		if (Event.VecA.ContainsNaN() || Event.RotA.ContainsNaN())
		{
			return;
		}
		S.OriginCm = Event.VecA;
		FQuat NewRot = Event.RotA.Quaternion();
		if (!(NewRot.SizeSquared() > 0.5) || NewRot.ContainsNaN())
		{
			NewRot = FQuat::Identity;
		}
		S.Rotation = NewRot.GetNormalized();
		S.LinearVelocity = FVector(Event.FloatA, Event.FloatB, Event.FloatC);
		if (S.LinearVelocity.ContainsNaN())
		{
			S.LinearVelocity = FVector::ZeroVector;
		}
	}

	FVector ComputeSeatEyeWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		ExoBlocks::EnsureInit();
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FBox WB = ExoStructureOps::BlockWorldBounds(S, Block, UseDef);
		const FVector Centre = WB.IsValid ? WB.GetCenter() : (S.OriginCm + S.Rotation.RotateVector(S.CellToLocalCm(Block.Cell) + FVector(50.0, 50.0, 50.0)));
		return Centre + FVector(0.0, 0.0, 20.0);
	}

	FVector ComputeSeatStandWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, float TerrainZ, float CapsuleHalfHeightCm)
	{
		ExoBlocks::EnsureInit();
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(UseDef, S.GridKind);
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		const FVector LocalCentre = S.CellToLocalCm(Block.Cell) + FVector(SizeCells.X, SizeCells.Y, SizeCells.Z) * (CellCm * 0.5);
		const FVector LocalStand = LocalCentre + FVector(0.0, 90.0, 0.0);
		const FVector WorldStand = S.OriginCm + S.Rotation.RotateVector(LocalStand);
		return FVector(WorldStand.X, WorldStand.Y, static_cast<double>(TerrainZ) + static_cast<double>(CapsuleHalfHeightCm) + 2.0);
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		ExoBlocks::EnsureInit();
		ExoItems::EnsureInit();
		auto Check = [&OutPass, &OutFail](bool bCondition, const TCHAR* Label)
		{
			(bCondition ? OutPass : OutFail).Add(FString(Label));
		};
		auto AddBlock = [](FExoStructure& S, FName DefId, const FIntVector& Cell, uint8 Progress)
		{
			FExoBlockInstance B;
			B.Index = S.Blocks.Num();
			B.DefId = DefId;
			B.Cell = Cell;
			B.Progress = Progress;
			B.bEnabled = true;
			if (const FExoBlockDef* D = ExoBlocks::Find(DefId))
			{
				B.InputItems.SetNum(FMath::Max(0, D->InputSlots));
				B.OutputItems.SetNum(FMath::Max(0, D->OutputSlots));
			}
			S.Blocks.Add(B);
		};
		auto MakeStruct = [](int32 Id, const FVector& Origin) -> FExoStructure
		{
			FExoStructure S;
			S.Id = Id;
			S.OwnerPlayerId = 10;
			S.GridKind = 0;
			S.OriginCm = Origin;
			S.Rotation = FQuat::Identity;
			return S;
		};

		const FExoBlockDef* Wood = ExoBlocks::Find(FName(TEXT("wood_block")));
		const FExoBlockDef* Stone = ExoBlocks::Find(FName(TEXT("stone_block")));
		const FExoBlockDef* ContainerDef = ExoBlocks::Find(FName(TEXT("container")));
		const FExoBlockDef* SeatDef = ExoBlocks::Find(FName(TEXT("pilot_seat")));
		const FName WoodId(TEXT("wood_block"));
		const FName StoneId(TEXT("stone_block"));
		const FName ContainerId(TEXT("container"));
		bool bDefsOk = Wood && Stone && ContainerDef && SeatDef;
		bDefsOk &= bDefsOk && Wood->MassKg > 0.0f && Stone->MassKg > Wood->MassKg && Wood->BuoyancyVolumeCm3 > 0.0f && Stone->BuoyancyVolumeCm3 > 0.0f && SeatDef->Family == EExoBlockFamily::PilotSeat;
		Check(bDefsOk, TEXT("Stage 5.4 dynamics data: wood_block/stone_block/container/pilot_seat defs resolve with MassKg + BuoyancyVolumeCm3 (wood floats, stone is heavier than its displacement volume)"));
		if (bDefsOk)
		{
			// ---- 1) mass / CoM / buoyancy volume (blocks + inventory mass at the storage block centre; frames ignored)
			{
				FExoStructure S = MakeStruct(1, FVector::ZeroVector);
				AddBlock(S, ContainerId, FIntVector(0, 0, 0), 100);
				AddBlock(S, WoodId, FIntVector(1, 0, 0), 100);
				AddBlock(S, WoodId, FIntVector(2, 0, 0), 0); // frame (Progress 0): ghost, no mass
				const FExoItemDef* OreDef = ExoItems::Find(FName(TEXT("iron_ore")));
				const FExoItemDef* PlankDef = ExoItems::Find(FName(TEXT("plank")));
				bool bOk = OreDef && PlankDef;
				if (bOk)
				{
					S.Blocks[0].InputItems[0].ItemId = FName(TEXT("iron_ore"));
					S.Blocks[0].InputItems[0].Count = 10;
					S.Blocks[0].InputItems[1].ItemId = FName(TEXT("plank"));
					S.Blocks[0].InputItems[1].Count = 5;
					RecomputeMassProperties(S);
					const double InvMass = 10.0 * OreDef->MassKg + 5.0 * PlankDef->MassKg;
					const double BlockMass = ContainerDef->MassKg + Wood->MassKg;
					const double Total = InvMass + BlockMass;
					const double ExpectComX = ((ContainerDef->MassKg + InvMass) * 50.0 + Wood->MassKg * 150.0) / Total;
					bOk &= FMath::IsNearlyEqual(S.BlockMassKg, static_cast<float>(BlockMass), 0.01f);
					bOk &= FMath::IsNearlyEqual(S.InventoryMassKg, static_cast<float>(InvMass), 0.01f);
					bOk &= FMath::IsNearlyEqual(S.TotalMassKg, static_cast<float>(Total), 0.01f);
					bOk &= FMath::IsNearlyEqual(static_cast<float>(S.CenterOfMassLocalCm.X), static_cast<float>(ExpectComX), 0.05f);
					bOk &= FMath::IsNearlyEqual(static_cast<float>(S.CenterOfMassLocalCm.Y), 50.0f, 0.05f) && FMath::IsNearlyEqual(static_cast<float>(S.CenterOfMassLocalCm.Z), 50.0f, 0.05f);
					bOk &= FMath::IsNearlyEqual(S.BuoyancyVolumeCm3, ContainerDef->BuoyancyVolumeCm3 + Wood->BuoyancyVolumeCm3, 1.0f);
					bOk &= FMath::IsNearlyEqual(S.GravityForceN, S.TotalMassKg * GravityMS2, 0.05f);
				}
				Check(bOk, TEXT("Stage 5.4 dynamics: mass = block MassKg + item MassKg*count (inventory mass at the storage block centre), CoM weighted, frame (Progress 0) ignored, BuoyancyVolumeCm3 = sum of block volumes"));
			}

			// ---- 2) grounded classification (lowest face vs terrain at the footprint; tolerance; unknown terrain -> grounded)
			{
				auto TerrainZero = [](float, float, float& OutH) { OutH = 0.0f; return true; };
				auto TerrainUnknown = [](float, float, float&) { return false; };
				FExoStructure S = MakeStruct(2, FVector(0.0, 0.0, 0.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				bool bKnown = false, bOk = true;
				bOk &= IsStructureGrounded(S, TerrainZero, GroundToleranceCm, bKnown) && bKnown;
				S.OriginCm.Z = 10.0; // within 12 cm tolerance
				bOk &= IsStructureGrounded(S, TerrainZero, GroundToleranceCm, bKnown) && bKnown;
				S.OriginCm.Z = 15.0; // above tolerance -> dynamic
				bOk &= !IsStructureGrounded(S, TerrainZero, GroundToleranceCm, bKnown) && bKnown;
				bOk &= IsStructureGrounded(S, TerrainUnknown, GroundToleranceCm, bKnown) && !bKnown; // unknown terrain -> grounded
				// Terrain raised under the lifted structure -> grounded again.
				auto TerrainHigh = [](float, float, float& OutH) { OutH = 500.0f; return true; };
				bOk &= IsStructureGrounded(S, TerrainHigh, GroundToleranceCm, bKnown) && bKnown;
				// A frame-only structure (no physical blocks) is grounded.
				FExoStructure FrameOnly = MakeStruct(3, FVector(0.0, 0.0, 500.0));
				AddBlock(FrameOnly, WoodId, FIntVector(0, 0, 0), 0);
				bOk &= IsStructureGrounded(FrameOnly, TerrainZero, GroundToleranceCm, bKnown) && bKnown;
				Check(bOk, TEXT("Stage 5.4 dynamics: grounded when the lowest block face is within 12 cm of terrain at the lowest footprint; lifted structure is dynamic; unknown terrain and frame-only structures count as grounded"));
			}

			// ---- 3) submerged fraction + hydrostatic forces + centre of buoyancy
			{
				FExoStructure S = MakeStruct(4, FVector::ZeroVector);
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				const float V = Wood->BuoyancyVolumeCm3;
				const float G = Wood->MassKg * GravityMS2;
				auto SurfaceAt = [](float SurfaceZ)
				{
					return [SurfaceZ](float, float, float& OutZ) { OutZ = SurfaceZ; return true; };
				};
				bool bOk = true;
				// Surface at 30 cm over a 0..100 block -> 30 % submerged
				ComputeBuoyancy(S, SurfaceAt(30.0f));
				bOk &= FMath::IsNearlyEqual(S.SubmergedFraction, 0.3f, 0.001f) && FMath::IsNearlyEqual(S.SubmergedVolumeCm3, V * 0.3f, 1.0f);
				bOk &= FMath::IsNearlyEqual(S.BuoyancyForceN, WaterDensityKgM3 * GravityMS2 * V * 0.3f * 1.0e-6f, 0.05f);
				bOk &= FMath::IsNearlyEqual(S.GravityForceN, G, 0.01f) && FMath::IsNearlyEqual(S.NetForceN, S.BuoyancyForceN - G, 0.01f);
				// Water below the block -> dry
				ComputeBuoyancy(S, SurfaceAt(-50.0f));
				bOk &= S.SubmergedFraction == 0.0f && S.SubmergedVolumeCm3 == 0.0f && S.BuoyancyForceN == 0.0f && FMath::IsNearlyEqual(S.NetForceN, -G, 0.01f);
				// Water above the block -> fully submerged
				ComputeBuoyancy(S, SurfaceAt(200.0f));
				bOk &= FMath::IsNearlyEqual(S.SubmergedFraction, 1.0f, 0.0001f) && FMath::IsNearlyEqual(S.SubmergedVolumeCm3, V, 1.0f);
				bOk &= FMath::IsNearlyEqual(S.BuoyancyForceN, WaterDensityKgM3 * GravityMS2 * V * 1.0e-6f, 0.05f);
				// Centre of buoyancy: container (0..100) fully submerged + wood at cell z=2 (200..300) half submerged at surface 250
				FExoStructure B = MakeStruct(5, FVector::ZeroVector);
				AddBlock(B, ContainerId, FIntVector(0, 0, 0), 100);
				AddBlock(B, WoodId, FIntVector(1, 0, 2), 100);
				RecomputeMassProperties(B);
				FVector CoB = FVector::ZeroVector;
				ComputeBuoyancy(B, SurfaceAt(250.0f), &CoB);
				const double V0 = 1.0 * ContainerDef->BuoyancyVolumeCm3;
				const double V1 = 0.5 * Wood->BuoyancyVolumeCm3;
				const double ExpectX = (V0 * 50.0 + V1 * 150.0) / (V0 + V1);
				// Stage 5.8: the wood block spans z = 200..300 and is half submerged (surface 250) -> its submerged centroid is z = 225
				// (the old approximation used the block centre 250).
				const double ExpectZ = (V0 * 50.0 + V1 * 225.0) / (V0 + V1);
				bOk &= FMath::IsNearlyEqual(static_cast<float>(CoB.X), static_cast<float>(ExpectX), 0.5f) && FMath::IsNearlyEqual(static_cast<float>(CoB.Z), static_cast<float>(ExpectZ), 0.5f);
				Check(bOk, TEXT("Stage 5.4 dynamics: submerged fraction = clamp((surfaceZ - zmin) / height) per block; buoyancy = 1000*9.81*V_sub; net = buoyancy - gravity; centre of buoyancy is volume-weighted"));
			}

			// ---- 4) physics: wood cube falls into water, floats at equilibrium (~18 % submerged) and sleeps
			{
				FExoStructure S = MakeStruct(6, FVector(0.0, 0.0, 300.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				auto Terrain = [](float, float, float& OutH) { OutH = -500.0f; return true; };
				auto Water = [](float, float, float& OutZ) { OutZ = 0.0f; return true; };
				bool bFinite = true;
				bool bTouched = false;
				for (int32 Step = 0; Step < 800; ++Step)
				{
					bTouched |= StepDynamicPhysics(S, Terrain, Water, 0.05f);
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z) && S.OriginCm.Size() < 100000.0;
				}
				const float ExpectFrac = FMath::Clamp(Wood->MassKg / (WaterDensityKgM3 * Wood->BuoyancyVolumeCm3 * 1.0e-6f), 0.0f, 1.0f);
				const FVector SettledOrigin = S.OriginCm;
				// one more step must sleep (no movement at equilibrium)
				StepDynamicPhysics(S, Terrain, Water, 0.05f);
				bool bOk = bFinite && !bTouched;
				bOk &= FMath::IsNearlyEqual(S.SubmergedFraction, ExpectFrac, 0.05f);
				bOk &= FMath::Abs(S.NetForceN) < FMath::Max(SleepNetForceN, 0.03f * Wood->MassKg * GravityMS2);
				bOk &= S.LinearVelocity.Size() < 5.0f && S.AngularVelocity.Size() < 3.0f;
				bOk &= FMath::Abs(S.OriginCm.Z + ExpectFrac * 100.0) < 8.0; // draft: bottom at -expectedFrac * 100
				bOk &= (S.OriginCm - SettledOrigin).Size() < 0.05; // slept: no drift
				Check(bOk, TEXT("Stage 5.4 dynamics: wooden 1 m cube dropped into deep water converges to buoyancy equilibrium (submerged fraction = mass / (rho * volume)), net force ~ 0, no NaN/explosion, sleeps"));
			}

			// ---- 5) physics: stone cube sinks, lands on the bed and reports terrain contact
			{
				FExoStructure S = MakeStruct(7, FVector(0.0, 0.0, 300.0));
				AddBlock(S, StoneId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				auto Terrain = [](float, float, float& OutH) { OutH = -400.0f; return true; };
				auto Water = [](float, float, float& OutZ) { OutZ = 0.0f; return true; };
				bool bTouched = false;
				bool bFinite = true;
				for (int32 Step = 0; Step < 400; ++Step)
				{
					bTouched |= StepDynamicPhysics(S, Terrain, Water, 0.05f);
					bFinite &= !S.OriginCm.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z);
				}
				bool bKnown = false;
				const bool bGrounded = IsStructureGrounded(S, Terrain, GroundToleranceCm, bKnown);
				const bool bOk = bFinite && bTouched && bGrounded && bKnown
					&& FMath::IsNearlyEqual(static_cast<float>(S.OriginCm.Z), -400.0f, 2.0f)
					&& FMath::IsNearlyEqual(S.SubmergedFraction, 1.0f, 0.001f)
					&& S.NetForceN < -100.0f; // stone is heavier than its displacement: net downward force at full submersion
				Check(bOk, TEXT("Stage 5.4 dynamics: stone 1 m cube sinks (net force < 0 when submerged), lands on the terrain bed at zmin = terrain, is reported as grounded by the classification helper"));
			}

			// ---- 6) physics: angular — tilt restores toward upright, CoB offset produces torque, angular speed clamped
			{
				// Tilted floating platform: roll 20 deg -> restoring + water drag bring it back upright.
				FExoStructure S = MakeStruct(8, FVector(0.0, 0.0, -15.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(S, WoodId, FIntVector(1, 0, 0), 100);
				S.Rotation = FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(20.0));
				RecomputeMassProperties(S);
				auto Terrain = [](float, float, float& OutH) { OutH = -500.0f; return true; };
				auto Water = [](float, float, float& OutZ) { OutZ = 0.0f; return true; };
				const float InitialTilt = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(S.Rotation.RotateVector(FVector(0, 0, 1)).Z), -1.0f, 1.0f)));
				float MaxTilt = InitialTilt;
				bool bFinite = true;
				for (int32 Step = 0; Step < 600; ++Step)
				{
					StepDynamicPhysics(S, Terrain, Water, 0.05f);
					const float Tilt = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(S.Rotation.RotateVector(FVector(0, 0, 1)).Z), -1.0f, 1.0f)));
					MaxTilt = FMath::Max(MaxTilt, Tilt);
					bFinite &= !S.Rotation.ContainsNaN() && !S.AngularVelocity.ContainsNaN() && S.AngularVelocity.Size() <= MaxAngularVelocityDegS + 0.01f;
				}
				const float FinalTilt = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(S.Rotation.RotateVector(FVector(0, 0, 1)).Z), -1.0f, 1.0f)));
				bool bOk = bFinite && MaxTilt <= MaxTiltDeg + 0.5f && FinalTilt < InitialTilt - 3.0f && FinalTilt < 12.0f && S.AngularVelocity.Size() < 15.0f;

				// CoB offset from CoM: lower-left block half submerged, upper-right block dry -> torque tips the raised side down.
				FExoStructure T = MakeStruct(9, FVector(0.0, 0.0, 0.0));
				AddBlock(T, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(T, WoodId, FIntVector(1, 0, 1), 100); // z 100..200: dry with surface at 50
				RecomputeMassProperties(T);
				auto Water50 = [](float, float, float& OutZ) { OutZ = 50.0f; return true; };
				StepDynamicPhysics(T, Terrain, Water50, 0.05f); // terrain far below, no contact
				bOk &= T.AngularVelocity.Y > 0.0f && T.AngularVelocity.Size() <= MaxAngularVelocityDegS + 0.01f; // torque about +Y lowers the +X side
				Check(bOk, TEXT("Stage 5.4 dynamics: tilt restoring torque + damping bring a rolled floating platform back upright (tilt clamped to 30 deg, |angular velocity| clamped to 75 deg/s); buoyancy-centre offset produces torque that lowers the lighter/raised side"));
			}

			// ---- 7) grounding transitions + motion sync payload + JSON round-trip of the dynamic fields
			{
				// Airborne wood cube with terrain at 0 lands and grounds; removing support (terrain lowered) makes it dynamic again.
				FExoStructure S = MakeStruct(10, FVector(0.0, 0.0, 300.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				auto Terrain0 = [](float, float, float& OutH) { OutH = 0.0f; return true; };
				auto Dry = [](float, float, float&) { return false; };
				bool bTouched = false;
				for (int32 Step = 0; Step < 120 && !bTouched; ++Step)
				{
					bTouched = StepDynamicPhysics(S, Terrain0, Dry, 0.05f);
				}
				bool bKnown = false;
				bool bOk = bTouched && IsStructureGrounded(S, Terrain0, GroundToleranceCm, bKnown) && FMath::IsNearlyEqual(static_cast<float>(S.OriginCm.Z), 0.0f, 1.5f);
				auto TerrainLow = [](float, float, float& OutH) { OutH = -1000.0f; return true; };
				bOk &= !IsStructureGrounded(S, TerrainLow, GroundToleranceCm, bKnown);
				// Free fall in air accelerates downward at ~g (981 cm/s^2).
				FExoStructure F = MakeStruct(11, FVector(0.0, 0.0, 10000.0));
				AddBlock(F, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(F);
				StepDynamicPhysics(F, TerrainLow, Dry, 0.1f);
				bOk &= FMath::IsNearlyEqual(static_cast<float>(F.LinearVelocity.Z), -98.1f, 12.0f) && F.OriginCm.Z < 10000.0;

				// Motion sync payload
				S.OriginCm = FVector(11.0, 22.0, 33.0);
				S.Rotation = FRotator(0.0f, 30.0f, 0.0f).Quaternion();
				S.LinearVelocity = FVector(10.0, -20.0, 30.0);
				S.AngularVelocity = FVector(0.0, 5.0, 0.0);
				const FExoConEvent Ev = MakeMotionSyncEvent(S);
				bOk &= Ev.Type == static_cast<uint8>(EExoConEventType::StructureMotionSync) && Ev.GridId == S.Id && Ev.IntA == 0
					&& Ev.VecA.Equals(S.OriginCm, 0.001) && Ev.RotA.Equals(S.Rotation.Rotator(), 0.05)
					&& FMath::IsNearlyEqual(Ev.FloatA, 10.0f) && FMath::IsNearlyEqual(Ev.FloatB, -20.0f) && FMath::IsNearlyEqual(Ev.FloatC, 30.0f) && FMath::IsNearlyEqual(Ev.FloatD, 5.0f);
				FExoStructure ClientCopy = MakeStruct(12, FVector::ZeroVector);
				ApplyMotionSyncEvent(ClientCopy, Ev);
				bOk &= ClientCopy.OriginCm.Equals(S.OriginCm, 0.001) && ClientCopy.Rotation.Equals(S.Rotation, 0.002) && ClientCopy.LinearVelocity.Equals(S.LinearVelocity, 0.001);

				// JSON round-trip of the dynamic fields (and stable re-export)
				S.bDynamic = true;
				S.bGrounded = false;
				S.TotalMassKg = 123.5f;
				S.InventoryMassKg = 12.5f;
				S.BlockMassKg = 111.0f;
				S.CenterOfMassLocalCm = FVector(12.25, -3.5, 48.0);
				S.BuoyancyVolumeCm3 = 1000000.0f;
				S.SubmergedVolumeCm3 = 250000.0f;
				S.SubmergedFraction = 0.25f;
				S.BuoyancyForceN = 2452.5f;
				S.GravityForceN = 1211.5f;
				S.NetForceN = 1241.0f;
				const FString Json = ExoConPersist::ExportStructureJson(S);
				FExoStructure Imported;
				const bool bImported = ExoConPersist::ImportStructureJson(Json, Imported);
				bOk &= bImported && Imported.bDynamic && !Imported.bGrounded
					&& FMath::IsNearlyEqual(Imported.BlockMassKg, 111.0f, 0.01f) && FMath::IsNearlyEqual(Imported.InventoryMassKg, 12.5f, 0.01f)
					&& FMath::IsNearlyEqual(Imported.TotalMassKg, 123.5f, 0.01f) && Imported.CenterOfMassLocalCm.Equals(S.CenterOfMassLocalCm, 0.01)
					&& FMath::IsNearlyEqual(Imported.BuoyancyVolumeCm3, 1000000.0f, 0.5f) && FMath::IsNearlyEqual(Imported.SubmergedVolumeCm3, 250000.0f, 0.5f)
					&& FMath::IsNearlyEqual(Imported.SubmergedFraction, 0.25f, 0.0001f) && FMath::IsNearlyEqual(Imported.BuoyancyForceN, 2452.5f, 0.01f)
					&& FMath::IsNearlyEqual(Imported.GravityForceN, 1211.5f, 0.01f) && FMath::IsNearlyEqual(Imported.NetForceN, 1241.0f, 0.01f)
					&& Imported.LinearVelocity.Equals(S.LinearVelocity, 0.001) && Imported.OriginCm.Equals(S.OriginCm, 0.001) && Imported.Rotation.Equals(S.Rotation, 0.002);
				bOk &= ExoConPersist::ExportStructureJson(Imported) == Json;
				// Legacy JSON without dynamic fields -> defaults (grounded static, zero mass fields).
				const FString Legacy = TEXT("{\"id\":13,\"owner\":3,\"access\":1,\"origin\":{\"x\":0,\"y\":0,\"z\":0},\"rotation\":{\"x\":0,\"y\":0,\"z\":0,\"w\":1},\"gridKind\":0,\"blocks\":[{\"def\":\"wood_block\",\"cell\":{\"x\":0,\"y\":0,\"z\":0},\"progress\":100}]}");
				FExoStructure LegacyOut;
				bOk &= ExoConPersist::ImportStructureJson(Legacy, LegacyOut) && !LegacyOut.bDynamic && LegacyOut.bGrounded && LegacyOut.TotalMassKg == 0.0f;
				Check(bOk, TEXT("Stage 5.4 dynamics: airborne cube falls (~g), lands/grounds at the terrain, loses support -> dynamic again; StructureMotionSync payload carries origin/rotation/velocity and applies on the client; JSON round-trips dynamic fields (stable re-export), legacy JSON defaults to grounded"));
			}

			// ---- 8) pilot seat helpers: seat eye point and stand-up point (world-aligned + yaw-rotated structure)
			{
				FExoStructure S = MakeStruct(14, FVector(1000.0, 2000.0, 100.0));
				AddBlock(S, SeatDef->Id, FIntVector(0, 0, 0), 100);
				const FVector Eye = ComputeSeatEyeWorld(S, S.Blocks[0], SeatDef);
				const FVector Stand = ComputeSeatStandWorld(S, S.Blocks[0], SeatDef, 50.0f, 90.0f);
				bool bOk = Eye.Equals(FVector(1050.0, 2050.0, 170.0), 0.01) && Stand.Equals(FVector(1050.0, 2140.0, 142.0), 0.01);
				// yaw 90 deg: local (50, 140, 50) maps to world (-140, +50, +50) around the origin -> stand at (1000-140, 2000+50)
				S.Rotation = FRotator(0.0f, 90.0f, 0.0f).Quaternion();
				const FVector StandRot = ComputeSeatStandWorld(S, S.Blocks[0], SeatDef, 50.0f, 90.0f);
				bOk &= FMath::IsNearlyEqual(static_cast<float>(StandRot.X), 860.0f, 0.1f) && FMath::IsNearlyEqual(static_cast<float>(StandRot.Y), 2050.0f, 0.1f) && FMath::IsNearlyEqual(static_cast<float>(StandRot.Z), 142.0f, 0.1f);
				Check(bOk, TEXT("Stage 5.4 pilot seat helpers: seat eye = block centre + 20 cm, stand point = block centre + structure-local +Y 90 cm at terrain + capsule half height (rotates with the structure)"));
			}

			// ================================================================ Stage 5.8 physics selftests
			auto CollectCornerClearances = [](const FExoStructure& S, TFunctionRef<bool(float, float, float&)> Terrain, TArray<double>& OutClearances)
			{
				OutClearances.Reset();
				const FVector AX = S.Rotation.RotateVector(FVector(1, 0, 0));
				const FVector AY = S.Rotation.RotateVector(FVector(0, 1, 0));
				const FVector AZ = S.Rotation.RotateVector(FVector(0, 0, 1));
				for (const FExoBlockInstance& Block : S.Blocks)
				{
					if (Block.Progress == 0)
					{
						continue;
					}
					const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
					FBlockMassInfo Info;
					if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
					{
						continue;
					}
					const FVector Centre = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
					const FVector Half = Info.SizeCm * 0.5;
					for (int32 c = 0; c < 8; ++c)
					{
						const FVector P = Centre
							+ AX * ((c & 1) ? Half.X : -Half.X)
							+ AY * ((c & 2) ? Half.Y : -Half.Y)
							+ AZ * ((c & 4) ? Half.Z : -Half.Z);
						float H = 0.0f;
						if (Terrain(static_cast<float>(P.X), static_cast<float>(P.Y), H) && FMath::IsFinite(H))
						{
							OutClearances.Add(P.Z - static_cast<double>(H));
						}
					}
				}
			};
			auto CornerExtentZ = [](const FExoStructure& S)
			{
				double MinZ = TNumericLimits<double>::Max(), MaxZ = -TNumericLimits<double>::Max();
				const FVector AX = S.Rotation.RotateVector(FVector(1, 0, 0));
				const FVector AY = S.Rotation.RotateVector(FVector(0, 1, 0));
				const FVector AZ = S.Rotation.RotateVector(FVector(0, 0, 1));
				for (const FExoBlockInstance& Block : S.Blocks)
				{
					const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
					FBlockMassInfo Info;
					if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
					{
						continue;
					}
					const FVector Centre = S.OriginCm + S.Rotation.RotateVector(Info.LocalCentreCm);
					const FVector Half = Info.SizeCm * 0.5;
					for (int32 c = 0; c < 8; ++c)
					{
						const FVector P = Centre
							+ AX * ((c & 1) ? Half.X : -Half.X)
							+ AY * ((c & 2) ? Half.Y : -Half.Y)
							+ AZ * ((c & 4) ? Half.Z : -Half.Z);
						MinZ = FMath::Min(MinZ, P.Z);
						MaxZ = FMath::Max(MaxZ, P.Z);
					}
				}
				return MaxZ - MinZ;
			};
			auto TiltDegFromUp = [](const FExoStructure& S)
			{
				const FVector Up = S.Rotation.RotateVector(FVector(0, 0, 1));
				return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<double>(Up.Z), -1.0, 1.0)));
			};
			auto TerrainFlat0 = [](float, float, float& OutH) { OutH = 0.0f; return true; };
			auto TerrainUnknown = [](float, float, float&) { return false; };
			auto WaterDry = [](float, float, float&) { return false; };

			// ---- 9) Stage 5.8 inertia tensor: per-block box inertia + parallel-axis theorem, inverse consistency, products of inertia
			{
				FExoStructure Cube = MakeStruct(20, FVector(0.0, 0.0, 500.0));
				AddBlock(Cube, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(Cube);
				const double IBox = static_cast<double>(Wood->MassKg) / 6.0; // m/12 * (sy^2 + sz^2) for a 1 m cube = m/6
				bool bOk = Cube.bInertiaValid
					&& FMath::IsNearlyEqual(Cube.InertiaBodyKgM2.M[0][0], IBox, 0.01) && FMath::IsNearlyEqual(Cube.InertiaBodyKgM2.M[1][1], IBox, 0.01) && FMath::IsNearlyEqual(Cube.InertiaBodyKgM2.M[2][2], IBox, 0.01)
					&& FMath::IsNearlyEqual(Cube.InverseInertiaBodyKgM2.M[0][0], 1.0 / IBox, 1.0e-4) && FMath::Abs(Cube.InertiaBodyKgM2.M[0][2]) < 1.0e-9;
				FExoStructure Row = MakeStruct(21, FVector(0.0, 0.0, 500.0));
				AddBlock(Row, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(Row, WoodId, FIntVector(1, 0, 0), 100);
				RecomputeMassProperties(Row);
				// two 180 kg cubes centred at +-0.5 m on X: Ixx = 2*Ibox = 60, Iyy = Izz = 2*(Ibox + m*0.25) = 150 kg*m^2
				bOk &= FMath::IsNearlyEqual(Row.InertiaBodyKgM2.M[0][0], 2.0 * IBox, 0.05)
					&& FMath::IsNearlyEqual(Row.InertiaBodyKgM2.M[1][1], 2.0 * (IBox + Wood->MassKg * 0.25), 0.05)
					&& FMath::IsNearlyEqual(Row.InertiaBodyKgM2.M[2][2], 2.0 * (IBox + Wood->MassKg * 0.25), 0.05);
				for (int32 r = 0; r < 3; ++r)
				{
					for (int32 c = 0; c < 3; ++c)
					{
						double Sum = 0.0;
						for (int32 k = 0; k < 3; ++k)
						{
							Sum += Row.InertiaBodyKgM2.M[r][k] * Row.InverseInertiaBodyKgM2.M[k][c];
						}
						bOk &= FMath::IsNearlyEqual(Sum, r == c ? 1.0 : 0.0, 1.0e-6);
					}
				}
				// L-shape (0,0,0)+(1,0,1): CoM at (100,50,100) -> r = (+-0.5, 0, +-0.5) -> off-diagonal Ixz = -2 * m * 0.25 = -90
				FExoStructure L = MakeStruct(22, FVector(0.0, 0.0, 500.0));
				AddBlock(L, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(L, WoodId, FIntVector(1, 0, 1), 100);
				RecomputeMassProperties(L);
				bOk &= FMath::IsNearlyEqual(L.InertiaBodyKgM2.M[0][2], -2.0 * Wood->MassKg * 0.25, 0.05)
					&& FMath::IsNearlyEqual(L.InertiaBodyKgM2.M[0][2], L.InertiaBodyKgM2.M[2][0], 1.0e-9)
					&& FMath::Abs(L.InertiaBodyKgM2.M[0][1]) < 1.0e-6;
				Check(bOk, TEXT("Stage 5.8 dynamics: body-space inertia tensor — 1 m wood cube I = m/6 = 30 kg*m^2 on every axis, 2-block row I = (60, 150, 150) (box inertia + parallel axis), I * Iinv = Identity, L-shape has symmetric off-diagonal Ixz = -90"));
			}

			// ---- 10) Stage 5.8 free tumbling in air: no tilt clamp, spin persists, falls at ~g, no NaN
			{
				FExoStructure S = MakeStruct(23, FVector(0.0, 0.0, 5000.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(S, WoodId, FIntVector(1, 0, 0), 100);
				S.Rotation = FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(20.0));
				S.AngularVelocity = FVector(0.0, 140.0, 0.0); // deg/s about world Y
				RecomputeMassProperties(S);
				auto TerrainFar = [](float, float, float& OutH) { OutH = -100000.0f; return true; };
				float MaxTilt = 0.0f;
				bool bFinite = true, bTouched = false;
				const double StartCoMZ = (S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm)).Z;
				for (int32 Step = 0; Step < 20; ++Step) // 1.0 s
				{
					bTouched |= StepDynamicPhysics(S, TerrainFar, WaterDry, 0.05f);
					MaxTilt = FMath::Max(MaxTilt, static_cast<float>(TiltDegFromUp(S)));
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && !S.AngularVelocity.ContainsNaN() && !S.LinearVelocity.ContainsNaN();
				}
				const double EndCoMZ = (S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm)).Z;
				// 140 deg/s for 1 s (air angular damping 0.15/s -> ~120 deg): tilt passes 90 deg (the old 30 deg clamp is gone);
				// the centre of mass falls 0.5*g*t^2 = 490 cm (air linear damping 0.05/s -> ~482 cm)
				bool bOk = bFinite && !bTouched && MaxTilt > 90.0f && S.AngularVelocity.Y > 90.0f && FMath::Abs(S.AngularVelocity.X) < 1.0f && FMath::Abs(S.AngularVelocity.Z) < 1.0f;
				bOk &= S.LinearVelocity.Z < -900.0f && (StartCoMZ - EndCoMZ) > 440.0 && (StartCoMZ - EndCoMZ) < 510.0;
				Check(bOk, TEXT("Stage 5.8 dynamics: free tumbling in air — a tilted 2-block structure spinning at 140 deg/s keeps rotating past 90 deg (no air tilt clamp), keeps ~120 deg/s, its CoM falls ~490 cm in 1 s (free-fall g), no NaN"));
			}

			// ---- 11) Stage 5.8 tilted cube dropped on flat terrain: corner impact -> tumbles -> lands flush on a face, rests, grounded + stable
			{
				FExoStructure S = MakeStruct(24, FVector(0.0, 0.0, 150.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				const FQuat StartRot(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(30.0));
				S.Rotation = StartRot;
				RecomputeMassProperties(S);
				bool bRested = false, bFinite = true;
				for (int32 Step = 0; Step < 300 && !bRested; ++Step)
				{
					bRested = StepDynamicPhysics(S, TerrainFlat0, WaterDry, 0.05f);
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z) && FMath::IsFinite(S.AngularVelocity.Y);
				}
				TArray<double> Clearances;
				CollectCornerClearances(S, TerrainFlat0, Clearances);
				Clearances.Sort();
				const double LowestCorner = Clearances.Num() == 8 ? Clearances[0] : -999.0;
				const double Height = CornerExtentZ(S); // 100 only when a face lies flat on the ground
				bool bKnown = false;
				const bool bGrounded = IsStructureGrounded(S, TerrainFlat0, GroundToleranceCm, bKnown) && bKnown;
				const bool bStable = IsStructureStaticallyStable(S, TerrainFlat0, SupportContactToleranceCm, bKnown) && bKnown;
				const bool bRotatedDuringFall = !S.Rotation.Equals(StartRot, 0.02);
				const bool bOk = bFinite && bRested && bGrounded && bStable && bRotatedDuringFall
					&& FMath::Abs(LowestCorner) <= 2.0 && Height >= 98.0 && Height <= 102.0
					&& S.LinearVelocity.Size() < RestLinearSpeedCmS && S.AngularVelocity.Size() < RestAngularSpeedDegS;
				Check(bOk, TEXT("Stage 5.8 dynamics: 30-deg tilted cube dropped from 150 cm tumbles on its corner and lands flush on a face (lowest corner z = 0 +-2 cm, vertical extent 100 +-2 cm, resting velocities ~ 0, grounded + statically stable)"));
			}

			// ---- 12) Stage 5.8 slope 20 deg (< friction angle 35 deg of mu = 0.7): box lands on the slope, tips flush onto it and rests
			{
				const double TanS = FMath::Tan(FMath::DegreesToRadians(20.0));
				auto TerrainSlope = [TanS](float X, float, float& OutH) { OutH = static_cast<float>(-static_cast<double>(X) * TanS); return true; };
				FExoStructure S = MakeStruct(25, FVector(0.0, 0.0, 120.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				bool bRested = false, bFinite = true;
				for (int32 Step = 0; Step < 600 && !bRested; ++Step)
				{
					bRested = StepDynamicPhysics(S, TerrainSlope, WaterDry, 0.05f);
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN();
				}
				TArray<double> Clearances;
				CollectCornerClearances(S, TerrainSlope, Clearances);
				Clearances.Sort();
				const double Tilt = TiltDegFromUp(S);
				bool bKnown = false;
				const bool bGrounded = IsStructureGrounded(S, TerrainSlope, GroundToleranceCm, bKnown) && bKnown;
				const bool bStable = IsStructureStaticallyStable(S, TerrainSlope, SupportContactToleranceCm, bKnown) && bKnown;
				// flush on the slope: 4 bottom corners within 3 cm of the terrain, none hovering; tilt == slope angle 20 +-6 deg
				const bool bFlush = Clearances.Num() == 8 && Clearances[0] >= -2.5 && Clearances[0] <= 1.0 && Clearances[3] <= 3.0;
				// A cube resting flush on a 20-deg slope shows tilt 20 / 70 / 110 / 160 deg depending on which face it settled on
				// (any box axis along the slope normal: |Up . Z| == cos20 = 0.94 or sin20 = 0.34); it may tumble onto a side face.
				const double TiltMod = FMath::Fmod(Tilt + 45.0, 90.0) - 45.0; // signed deviation from the nearest multiple of 90 deg
				const double DevFrom20 = FMath::Min(FMath::Abs(FMath::Abs(TiltMod) - 20.0), FMath::Abs(FMath::Abs(TiltMod) - 20.0));
				const bool bOk = bFinite && bRested && bGrounded && bStable && bFlush && DevFrom20 < 6.0;
				Check(bOk, TEXT("Stage 5.8 dynamics: 20-deg slope (below the 35-deg friction angle) — the dropped box tumbles and rests flush on a face aligned with the slope (tilt = 20 deg mod 90 deg +-6 deg), all 4 bottom corners within 3 cm of the surface (no hover), grounded + statically stable"));
			}

			// ---- 13) Stage 5.8 slope 50 deg (> friction angle): box slides downhill, never freezes; slope stability honours the friction angle
			{
				const double TanS = FMath::Tan(FMath::DegreesToRadians(50.0));
				auto TerrainSteep = [TanS](float X, float, float& OutH) { OutH = static_cast<float>(-static_cast<double>(X) * TanS); return true; };
				// A block aligned flush with a 40-deg slope (CoM projection still inside the base, 50*sin40 = 32.1 < 50*cos40 = 38.3):
				// statically unstable with mu = 0.7 (friction angle 35 deg) and stable with mu = 1.0 (45 deg).
				const double Tan40 = FMath::Tan(FMath::DegreesToRadians(40.0));
				auto Terrain40 = [Tan40](float X, float, float& OutH) { OutH = static_cast<float>(-static_cast<double>(X) * Tan40); return true; };
				FExoStructure Rest = MakeStruct(27, FVector(0.0, 0.0, 0.0));
				AddBlock(Rest, WoodId, FIntVector(0, 0, 0), 100);
				Rest.Rotation = FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(40.0));
				RecomputeMassProperties(Rest);
				TArray<double> RestCl;
				CollectCornerClearances(Rest, Terrain40, RestCl);
				double MinRel = TNumericLimits<double>::Max();
				for (const double C : RestCl)
				{
					MinRel = FMath::Min(MinRel, C);
				}
				Rest.OriginCm.Z = -MinRel - 0.2; // lowest corners 0.2 cm into the slope
				bool bKnownA = false, bKnownB = false, bKnownC = false;
				const bool bStable07 = IsStructureStaticallyStable(Rest, Terrain40, SupportContactToleranceCm, bKnownA, 0.7f);
				const bool bStable10 = IsStructureStaticallyStable(Rest, Terrain40, SupportContactToleranceCm, bKnownB, 1.0f);
				// On the 50-deg slope even friction mu = 1.5 cannot help: the CoM projects outside the base (50*sin50 = 38.3 > 50*cos50 = 32.1).
				const bool bStableSteep = IsStructureStaticallyStable(Rest, TerrainSteep, SupportContactToleranceCm, bKnownC, 1.5f);
				bool bOk = bKnownA && bKnownB && bKnownC && !bStable07 && bStable10 && !bStableSteep;

				FExoStructure S = MakeStruct(26, FVector(0.0, 0.0, 150.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				const double StartX = S.OriginCm.X;
				bool bEverRested = false, bFinite = true, bLastResting = false;
				for (int32 Step = 0; Step < 40; ++Step) // 2.0 s
				{
					bLastResting = StepDynamicPhysics(S, TerrainSteep, WaterDry, 0.05f);
					bEverRested |= bLastResting;
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z) && FMath::IsFinite(S.AngularVelocity.Y);
				}
				bOk &= bFinite && !bLastResting && !bEverRested && (S.OriginCm.X - StartX) > 30.0;
				Check(bOk, TEXT("Stage 5.8 dynamics: 50-deg slope (above the 35-deg friction angle of mu = 0.7) — the box slides downhill > 30 cm in 2 s and is never reported resting; static stability honours the friction angle (flush block on a 40-deg slope: unstable for mu = 0.7, stable for mu = 1.0; on a 50-deg slope: unstable even for mu = 1.5 because the CoM projects outside the base)"));
			}

			// ---- 14) Stage 5.8 static stability: support polygon + CoM projection; overhanging L-shape tips over, tall tower stays stable
			{
				FExoStructure Tower = MakeStruct(28, FVector(0.0, 0.0, 0.0));
				AddBlock(Tower, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(Tower, WoodId, FIntVector(0, 0, 1), 100);
				AddBlock(Tower, WoodId, FIntVector(0, 0, 2), 100);
				RecomputeMassProperties(Tower);
				bool bKnown = false;
				const bool bTowerStable = IsStructureStaticallyStable(Tower, TerrainFlat0, SupportContactToleranceCm, bKnown) && bKnown;
				RecomputeMassProperties(Tower);
				const bool bUnknownStable = IsStructureStaticallyStable(Tower, TerrainUnknown, SupportContactToleranceCm, bKnown) && !bKnown; // unknown terrain -> stays static
				Tower.OriginCm.Z = 5.0; // corners 5 cm above the terrain: inside the 12 cm grounding tolerance, outside the 4 cm support tolerance
				bKnown = false;
				const bool bLiftedStable = IsStructureStaticallyStable(Tower, TerrainFlat0, SupportContactToleranceCm, bKnown); // false: hovers without support

				FExoStructure L = MakeStruct(29, FVector(0.0, 0.0, 0.05));
				AddBlock(L, WoodId, FIntVector(0, 0, 0), 100);
				AddBlock(L, WoodId, FIntVector(1, 0, 1), 100); // overhanging arm at z = 100..200, x = 100..400
				AddBlock(L, WoodId, FIntVector(2, 0, 1), 100);
				AddBlock(L, WoodId, FIntVector(3, 0, 1), 100);
				RecomputeMassProperties(L);
				bool bKnownL = false;
				const bool bLUnstable = !IsStructureStaticallyStable(L, TerrainFlat0, SupportContactToleranceCm, bKnownL) && bKnownL;
				const FQuat StartRot = L.Rotation;
				const double StartCoMZ = (L.OriginCm + L.Rotation.RotateVector(L.CenterOfMassLocalCm)).Z;
				bool bRested = false, bFinite = true;
				for (int32 Step = 0; Step < 400 && !bRested; ++Step)
				{
					bRested = StepDynamicPhysics(L, TerrainFlat0, WaterDry, 0.05f);
					bFinite &= !L.OriginCm.ContainsNaN() && !L.Rotation.ContainsNaN();
				}
				const double EndCoMZ = (L.OriginCm + L.Rotation.RotateVector(L.CenterOfMassLocalCm)).Z;
				const double RotAngleDeg = FMath::RadiansToDegrees(2.0 * FMath::Acos(FMath::Clamp(FMath::Abs(static_cast<double>(StartRot | L.Rotation)), 0.0, 1.0)));
				bool bKnownF = false;
				const bool bFinalStable = IsStructureStaticallyStable(L, TerrainFlat0, SupportContactToleranceCm, bKnownF) && bKnownF;
				const bool bFinalGrounded = IsStructureGrounded(L, TerrainFlat0, GroundToleranceCm, bKnownF) && bKnownF;
				// The overhanging arm acts as a prop: the structure tips about the base edge until the arm's far corner reaches the
				// ground (measured: rotation ~18.5 deg, CoM drops 125 -> 86.7 cm) and then stays statically stable on two supports.
				const bool bOk = bTowerStable && bUnknownStable && !bLiftedStable && bLUnstable && bFinite && bRested
					&& RotAngleDeg > 10.0 && EndCoMZ < StartCoMZ - 15.0 && bFinalStable && bFinalGrounded;
				Check(bOk, TEXT("Stage 5.8 dynamics: static stability — 3-block tower is stable, hovering tower (5 cm gap) is not, unknown terrain stays static; L-shape with an overhanging arm (CoM outside the base support polygon) is unstable, tips over from rest (rotation > 10 deg, CoM drops > 15 cm) and settles grounded + stable"));
			}

			// ---- 15) Stage 5.8 buoyancy clipping: rotated 45-deg cube half-submerged and 12.5 % apex wedge match the analytical volume + centroid
			{
				auto SurfaceAt = [](float SurfaceZ)
				{
					return [SurfaceZ](float, float, float& OutZ) { OutZ = SurfaceZ; return true; };
				};
				const double S45 = FMath::Sqrt(0.5);
				// (a) cube rotated 45 deg about Y, water plane through its centre (CoM world z = 0): exactly half submerged.
				// In local coords the submerged part is the triangle prism x > z: centroid ((0+100+100)/3, 50, (0+0+100)/3) = (66.67, 50, 33.33).
				FExoStructure S = MakeStruct(30, FVector(-100.0 * S45, 0.0, 0.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				S.Rotation = FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(45.0));
				RecomputeMassProperties(S);
				FVector CoB = FVector::ZeroVector;
				ComputeBuoyancy(S, SurfaceAt(0.0f), &CoB);
				const double V = Wood->BuoyancyVolumeCm3;
				bool bOk = FMath::IsNearlyEqual(S.SubmergedVolumeCm3, static_cast<float>(0.5 * V), static_cast<float>(0.002 * V))
					&& FMath::IsNearlyEqual(S.SubmergedFraction, 0.5f, 0.002f);
				bOk &= FMath::IsNearlyEqual(CoB.X, 200.0 / 3.0, 0.15) && FMath::IsNearlyEqual(CoB.Y, 50.0, 0.15) && FMath::IsNearlyEqual(CoB.Z, 100.0 / 3.0, 0.15);
				bOk &= FMath::IsNearlyEqual(S.BuoyancyForceN, WaterDensityKgM3 * GravityMS2 * V * 0.5f * 1.0e-6f, 1.0f);
				// (b) same rotated cube lifted 35.355 cm: only the bottom apex is submerged -> triangular prism of depth h = 35.355,
				// area h^2 = 1250 cm^2 -> 12.5 % of the volume; local centroid ((100+50+100)/3, 50, (0+0+50)/3) = (83.33, 50, 16.67).
				FExoStructure W = MakeStruct(31, FVector(-100.0 * S45, 0.0, 35.355339059)); // CoM at z = +35.355 -> apex at -35.355 (35.355 cm deep)
				AddBlock(W, WoodId, FIntVector(0, 0, 0), 100);
				W.Rotation = FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(45.0));
				RecomputeMassProperties(W);
				FVector CoBW = FVector::ZeroVector;
				ComputeBuoyancy(W, SurfaceAt(0.0f), &CoBW);
				bOk &= FMath::IsNearlyEqual(W.SubmergedVolumeCm3, static_cast<float>(0.125 * V), static_cast<float>(0.0015 * V)) && FMath::IsNearlyEqual(W.SubmergedFraction, 0.125f, 0.0015f);
				bOk &= FMath::IsNearlyEqual(CoBW.X, 250.0 / 3.0, 0.15) && FMath::IsNearlyEqual(CoBW.Y, 50.0, 0.15) && FMath::IsNearlyEqual(CoBW.Z, 50.0 / 3.0, 0.15);
				Check(bOk, TEXT("Stage 5.8 dynamics: exact OBB water-plane clipping — 45-deg rotated cube half-submerged: V_sub = 50.0 % and CoB local (66.67, 50, 33.33); lifted to a bottom apex wedge: V_sub = 12.5 % and CoB local (83.33, 50, 16.67) (both match the analytical prism values)"));
			}

			// ---- 16) Stage 5.8 buoyancy: 45-deg rotated wooden cube dropped into deep water floats at the displaced volume of its mass and sleeps
			{
				FExoStructure S = MakeStruct(32, FVector(0.0, 0.0, 40.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				S.Rotation = FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(45.0));
				RecomputeMassProperties(S);
				auto TerrainDeep = [](float, float, float& OutH) { OutH = -500.0f; return true; };
				auto Water0 = [](float, float, float& OutZ) { OutZ = 0.0f; return true; };
				bool bFinite = true, bTouched = false;
				for (int32 Step = 0; Step < 800; ++Step)
				{
					bTouched |= StepDynamicPhysics(S, TerrainDeep, Water0, 0.05f);
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z) && S.OriginCm.Size() < 100000.0;
				}
				const FVector Settled = S.OriginCm;
				const bool bSlept = !StepDynamicPhysics(S, TerrainDeep, Water0, 0.05f);
				const double ExpectFrac = Wood->MassKg / (WaterDensityKgM3 * Wood->BuoyancyVolumeCm3 * 1.0e-6);
				const bool bOk = bFinite && !bTouched && bSlept && (S.OriginCm - Settled).Size() < 0.05
					&& FMath::IsNearlyEqual(S.SubmergedFraction, static_cast<float>(ExpectFrac), 0.012f)
					&& FMath::IsNearlyEqual(S.SubmergedVolumeCm3, static_cast<float>(ExpectFrac * 1.0e6), 0.03f * 1.0e6f)
					&& FMath::Abs(S.NetForceN) < FMath::Max(SleepNetForceN, 0.03f * Wood->MassKg * GravityMS2)
					&& S.LinearVelocity.Size() < 5.0f && S.AngularVelocity.Size() < 3.0f;
				Check(bOk, TEXT("Stage 5.8 dynamics: a 45-deg rotated wooden cube dropped into deep water floats at the displaced volume of its mass (submerged fraction = mass/(rho*V) +-0.012, V_sub within 3 % of 180000 cm^3), net force ~ 0 and sleeps without drift"));
			}

			// ---- 17) Stage 5.8 buoyancy: draft is proportional to mass (unloaded container vs the same container loaded with ore)
			{
				auto TerrainDeep = [](float, float, float& OutH) { OutH = -500.0f; return true; };
				auto Water0 = [](float, float, float& OutZ) { OutZ = 0.0f; return true; };
				const FExoItemDef* OreDef = ExoItems::Find(FName(TEXT("iron_ore")));
				bool bOk = OreDef != nullptr;
				if (OreDef)
				{
					FExoStructure Light = MakeStruct(33, FVector(0.0, 0.0, 60.0));
					AddBlock(Light, ContainerId, FIntVector(0, 0, 0), 100);
					FExoStructure Heavy = MakeStruct(34, FVector(0.0, 0.0, 60.0));
					AddBlock(Heavy, ContainerId, FIntVector(0, 0, 0), 100);
					Heavy.Blocks[0].InputItems[0].ItemId = FName(TEXT("iron_ore"));
					Heavy.Blocks[0].InputItems[0].Count = 60; // +108 kg of ore at the container centre
					RecomputeMassProperties(Light);
					RecomputeMassProperties(Heavy);
					bool bFinite = true;
					for (int32 Step = 0; Step < 800; ++Step)
					{
						StepDynamicPhysics(Light, TerrainDeep, Water0, 0.05f);
						StepDynamicPhysics(Heavy, TerrainDeep, Water0, 0.05f);
						bFinite &= !Light.OriginCm.ContainsNaN() && !Heavy.OriginCm.ContainsNaN();
					}
					StepDynamicPhysics(Light, TerrainDeep, Water0, 0.05f);
					StepDynamicPhysics(Heavy, TerrainDeep, Water0, 0.05f);
					const double FracL = ContainerDef->MassKg / (WaterDensityKgM3 * ContainerDef->BuoyancyVolumeCm3 * 1.0e-6);
					const double FracH = Heavy.TotalMassKg / (WaterDensityKgM3 * ContainerDef->BuoyancyVolumeCm3 * 1.0e-6);
					bOk &= bFinite;
					bOk &= FMath::IsNearlyEqual(Light.SubmergedFraction, static_cast<float>(FracL), 0.012f) && FMath::IsNearlyEqual(Heavy.SubmergedFraction, static_cast<float>(FracH), 0.012f);
					bOk &= FMath::IsNearlyEqual(Light.SubmergedFraction, 0.085f, 0.012f) && Heavy.SubmergedFraction > 1.9f * Light.SubmergedFraction;
					bOk &= FMath::Abs(Light.OriginCm.Z + static_cast<double>(Light.SubmergedFraction) * 100.0) < 4.0;
					bOk &= FMath::Abs(Heavy.OriginCm.Z + static_cast<double>(Heavy.SubmergedFraction) * 100.0) < 4.0;
					bOk &= Light.LinearVelocity.Size() < 2.0f && Heavy.LinearVelocity.Size() < 2.0f;
				}
				Check(bOk, TEXT("Stage 5.8 dynamics: buoyancy draft is proportional to mass — an unloaded container (85 kg) floats at 8.5 % draft and the same container with 60 iron ore (193 kg) at 19.3 %: both match mass/(rho*V) +-0.012 and sink by frac*100 cm"));
			}

			// ---- 18) Stage 5.8 buoyancy: sloped water plane z = 0.02*x (1.15 deg) heels the floating cube toward the higher-water side
			{
				auto TerrainDeep = [](float, float, float& OutH) { OutH = -500.0f; return true; };
				auto SlopedWater = [](float X, float, float& OutZ) { OutZ = 0.02f * X; return true; };
				FExoStructure S = MakeStruct(35, FVector(0.0, 0.0, 30.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				bool bFinite = true, bTouched = false;
				for (int32 Step = 0; Step < 800; ++Step)
				{
					bTouched |= StepDynamicPhysics(S, TerrainDeep, SlopedWater, 0.05f);
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z) && S.OriginCm.Size() < 100000.0;
				}
				const FVector Up = S.Rotation.RotateVector(FVector(0, 0, 1));
				const bool bSlept = !StepDynamicPhysics(S, TerrainDeep, SlopedWater, 0.05f);
				// The displaced-volume plane rises toward +X, so the +X half of the hull is deeper in the water: buoyancy at the CoB
				// (shifted toward +X) lifts that side and the body heels until it lies with the water plane: up vector leans toward
				// the plane normal (-X). Linear estimate theta = -BM*beta/(BM-d) = -0.463*0.02/0.053 = -0.175 rad ~ -10 deg
				// (measured: ~ -7.6 deg -> Up.X ~ -0.13); on a flat surface Up.X == 0 (test 4).
				const bool bOk = bFinite && !bTouched && bSlept && Up.X < -0.03 && Up.Z > 0.9
					&& FMath::IsNearlyEqual(S.SubmergedFraction, 0.18f, 0.02f);
				Check(bOk, TEXT("Stage 5.8 dynamics: sloped water plane (z = 0.02*x, 1.15 deg) — the floating cube heels toward the plane (up.x < -0.03, measured ~ -0.13: its +X end floats higher), keeps the correct displaced volume (18 % +-2 %) and sleeps"));
			}

			// ---- 19) Stage 5.8 structure-vs-structure landing: a falling cube rests on a static platform's top face instead of falling through
			{
				FExoStructure Platform = MakeStruct(36, FVector(0.0, 0.0, 0.0));
				AddBlock(Platform, StoneId, FIntVector(0, 0, 0), 100);
				AddBlock(Platform, StoneId, FIntVector(1, 0, 0), 100);
				AddBlock(Platform, StoneId, FIntVector(0, 1, 0), 100);
				AddBlock(Platform, StoneId, FIntVector(1, 1, 0), 100);
				RecomputeMassProperties(Platform);
				TArray<FSolidTopFace> Faces;
				AppendStructureTopFaces(Platform, Faces);
				auto SolidTop = [&Faces](float X, float Y, float MaxZ, float& OutZ) { return QuerySolidTopAt(Faces, X, Y, MaxZ, OutZ); };
				FExoStructure S = MakeStruct(37, FVector(30.0, 25.0, 280.0));
				AddBlock(S, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(S);
				bool bRested = false, bFinite = true;
				for (int32 Step = 0; Step < 200 && !bRested; ++Step)
				{
					bRested = StepDynamicPhysics(S, TerrainFlat0, WaterDry, 0.05f, SolidTop);
					bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN();
				}
				// platform top is at z = 100: the cube's bottom (local z = 0) comes to rest there -> OriginCm.Z ~ 100, XY drift < 4 cm
				bool bOk = bFinite && bRested && FMath::Abs(S.OriginCm.Z - 100.0) < 1.5 && FMath::Abs(S.OriginCm.X - 30.0) < 4.0 && FMath::Abs(S.OriginCm.Y - 25.0) < 4.0;
				// control: without the solid-top query the same cube falls through to the terrain
				FExoStructure Free = MakeStruct(38, FVector(30.0, 25.0, 280.0));
				AddBlock(Free, WoodId, FIntVector(0, 0, 0), 100);
				RecomputeMassProperties(Free);
				bool bFreeRested = false;
				for (int32 Step = 0; Step < 200 && !bFreeRested; ++Step)
				{
					bFreeRested = StepDynamicPhysics(Free, TerrainFlat0, WaterDry, 0.05f);
				}
				bOk &= bFreeRested && Free.OriginCm.Z < 1.0;
				bool bKnown = false;
				const bool bPlatGrounded = IsStructureGrounded(Platform, TerrainFlat0, GroundToleranceCm, bKnown);
				const bool bPlatStable = IsStructureStaticallyStable(Platform, TerrainFlat0, SupportContactToleranceCm, bKnown);
				bOk &= bPlatGrounded && bPlatStable;
				Check(bOk, TEXT("Stage 5.8 dynamics: structure-vs-structure landing — a cube dropped from 280 cm onto a static platform (top at z = 100 cm) comes to rest on the platform top (z = 100 +-1.5 cm), while without the solid-top query it falls through to the terrain; the platform itself stays grounded + stable"));
			}
		}
	}
} // namespace ExoDyn


namespace ExoBase
{
	// ============================================================================ selftests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		ExoBlocks::EnsureInit();
		ExoIndustry::EnsureInit();
		ExoItems::EnsureInit();

		auto Check = [&OutPass, &OutFail](bool bCondition, const TCHAR* Label)
		{
			(bCondition ? OutPass : OutFail).Add(FString(Label));
		};

		// ---- 1) permission matrix (owner / public use / public build / per-player lists)
		{
			FExoStructure S;
			S.Id = 1;
			S.OwnerPlayerId = 10;
			S.AccessMode = 0;
			bool bOk = UExoConstructionSubsystem::StructureAllowsUse(S, 10) && UExoConstructionSubsystem::StructureAllowsBuild(S, 10);
			bOk &= !UExoConstructionSubsystem::StructureAllowsUse(S, 11) && !UExoConstructionSubsystem::StructureAllowsBuild(S, 11);
			S.AccessMode = 1; // public use
			bOk &= UExoConstructionSubsystem::StructureAllowsUse(S, 11) && !UExoConstructionSubsystem::StructureAllowsBuild(S, 11);
			S.AccessMode = 2; // public build
			bOk &= UExoConstructionSubsystem::StructureAllowsUse(S, 11) && UExoConstructionSubsystem::StructureAllowsBuild(S, 11);
			S.AccessMode = 0;
			S.AllowedUsePlayers.Add(11);
			S.AllowedBuildPlayers.Add(12);
			bOk &= UExoConstructionSubsystem::StructureAllowsUse(S, 11) && !UExoConstructionSubsystem::StructureAllowsBuild(S, 11);
			bOk &= !UExoConstructionSubsystem::StructureAllowsUse(S, 12) && UExoConstructionSubsystem::StructureAllowsBuild(S, 12);
			bOk &= !UExoConstructionSubsystem::StructureAllowsUse(S, 13) && !UExoConstructionSubsystem::StructureAllowsBuild(S, 13);
			bOk &= UExoConstructionSubsystem::StructureAllowsUse(S, 10) && UExoConstructionSubsystem::StructureAllowsBuild(S, 10);

			// SetPlayerAccess grant / revoke keeps the lists sorted + unique and never targets the owner.
			FExoStructure A;
			A.Id = 2;
			A.OwnerPlayerId = 10;
			A.AccessMode = 0;
			bool bAccessOk = ApplySetPlayerAccess(A, 30, 1, true) && A.AllowedUsePlayers.Num() == 1 && A.AllowedUsePlayers[0] == 30 && A.AllowedBuildPlayers.Num() == 0;
			bAccessOk &= ApplySetPlayerAccess(A, 20, 1, true) && A.AllowedUsePlayers.Num() == 2 && A.AllowedUsePlayers[0] == 20 && A.AllowedUsePlayers[1] == 30;
			bAccessOk &= ApplySetPlayerAccess(A, 20, 1, true) && A.AllowedUsePlayers.Num() == 2; // duplicate grant is a no-op
			bAccessOk &= ApplySetPlayerAccess(A, 20, 2, true) && A.AllowedBuildPlayers.Num() == 1 && A.AllowedBuildPlayers[0] == 20 && A.AllowedUsePlayers.Num() == 2;
			bAccessOk &= ApplySetPlayerAccess(A, 20, 3, true) && A.AllowedUsePlayers.Num() == 2 && A.AllowedBuildPlayers.Num() == 1;
			bAccessOk &= ApplySetPlayerAccess(A, 20, 1, false) && !A.AllowedUsePlayers.Contains(20) && A.AllowedBuildPlayers.Contains(20) && A.AllowedUsePlayers.Num() == 1;
			bAccessOk &= ApplySetPlayerAccess(A, 30, 0, false) && A.AllowedUsePlayers.Num() == 0; // flags 0 revokes everything
			bAccessOk &= ApplySetPlayerAccess(A, 20, 0, false) && A.AllowedBuildPlayers.Num() == 0;
			bAccessOk &= !ApplySetPlayerAccess(A, 10, 3, true) && A.AllowedUsePlayers.Num() == 0 && A.AllowedBuildPlayers.Num() == 0; // never the owner
			bAccessOk &= !ApplySetPlayerAccess(A, 0, 1, true) && !ApplySetPlayerAccess(A, 22, 0, true) && A.AllowedUsePlayers.Num() == 0 && A.AllowedBuildPlayers.Num() == 0;
			Check(bOk && bAccessOk, TEXT("Base permissions: owner/public-use/public-build/per-player matrix + SetPlayerAccess grant/revoke keeps sorted unique lists (owner untouchable)"));
		}

		// ---- shared transient subsystem + structures used by protection / respawn / spawn option tests
		UExoConstructionSubsystem* TestSub = NewObject<UExoConstructionSubsystem>(GetTransientPackage());
		TestSub->AddToRoot();

		auto MakeBlock = [](FName DefId, const FIntVector& Cell, uint8 Progress = 100) -> FExoBlockInstance
		{
			FExoBlockInstance B;
			B.DefId = DefId;
			B.Cell = Cell;
			B.Progress = Progress;
			B.bEnabled = true;
			if (const FExoBlockDef* Def = ExoBlocks::Find(DefId))
			{
				B.InputItems.SetNum(FMath::Max(0, Def->InputSlots));
				B.OutputItems.SetNum(FMath::Max(0, Def->OutputSlots));
			}
			return B;
		};
		auto MakeStruct = [](int32 Id, int32 Owner, uint8 Access, const FVector& Origin) -> TSharedPtr<FExoStructure>
		{
			TSharedPtr<FExoStructure> S = MakeShared<FExoStructure>();
			S->Id = Id;
			S->OwnerPlayerId = Owner;
			S->AccessMode = Access;
			S->OriginCm = Origin;
			S->GridKind = 0;
			return S;
		};

		// ---- 2) 50 m protection (inside / outside / after grant / revoke / owner / unowned / public build / third player)
		{
			TSharedPtr<FExoStructure> PrivateBase = MakeStruct(1, 10, 0, FVector(0.0, 0.0, 0.0));
			PrivateBase->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			TSharedPtr<FExoStructure> Unowned = MakeStruct(2, 0, 0, FVector(100000.0, 0.0, 0.0));
			Unowned->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			TArray<TSharedPtr<FExoStructure>> Loaded;
			Loaded.Add(PrivateBase);
			Loaded.Add(Unowned);
			TestSub->InstallLoadedStructures(MoveTemp(Loaded));

			bool bProt = TestSub->IsLocationProtectedForPlayer(11, FVector(2000.0, 50.0, 50.0)); // ~20 m from the base: inside
			bProt &= TestSub->IsLocationProtectedForPlayer(11, FVector(5000.0, 0.0, 0.0));        // inside the 5000 cm expansion
			bProt &= !TestSub->IsLocationProtectedForPlayer(11, FVector(5200.0, 0.0, 0.0));       // 5100 cm edge + 100 -> outside
			bProt &= !TestSub->IsLocationProtectedForPlayer(11, FVector(0.0, 0.0, -5001.0));      // below the expanded Z range
			bProt &= !TestSub->IsLocationProtectedForPlayer(10, FVector(50.0, 50.0, 50.0));       // the owner is never protected from himself
			bProt &= !TestSub->IsLocationProtectedForPlayer(11, FVector(100050.0, 50.0, 50.0));   // unowned structures never protect

			// Grant build to 11 -> protection lifted for 11 only; revoke -> protected again.
			ApplySetPlayerAccess(*PrivateBase, 11, 2, true);
			bProt &= !TestSub->IsLocationProtectedForPlayer(11, FVector(2000.0, 50.0, 50.0));
			bProt &= TestSub->IsLocationProtectedForPlayer(12, FVector(2000.0, 50.0, 50.0)); // third player still protected
			ApplySetPlayerAccess(*PrivateBase, 11, 0, false);
			bProt &= TestSub->IsLocationProtectedForPlayer(11, FVector(2000.0, 50.0, 50.0));

			// Public build (AccessMode 2) lifts protection for everyone; use-only (1) does not.
			PrivateBase->AccessMode = 1;
			bProt &= TestSub->IsLocationProtectedForPlayer(11, FVector(2000.0, 50.0, 50.0));
			PrivateBase->AccessMode = 2;
			bProt &= !TestSub->IsLocationProtectedForPlayer(11, FVector(2000.0, 50.0, 50.0));
			Check(bProt, TEXT("Base protection: 50 m around other players' bounds blocks building/digging (inside/outside edge), lifted by build grant or public build, restored on revoke, owner/unowned structures never protected"));
		}

		// ---- 3) respawn point add / safe location / remove
		{
			TSharedPtr<FExoStructure> Base = MakeStruct(5, 10, 1, FVector(0.0, 0.0, 0.0));
			Base->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			Base->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(1, 0, 0)));
			// Bounds 0..200 x 0..100 x 0..100; no chunk world -> ground fallback = bounds min Z = 0.
			const FVector Loc = ComputeRespawnLocation(*Base, nullptr);
			bool bOk = Loc.Equals(FVector(280.0, 50.0, 100.0), 0.01); // +X edge (200) + 80 cm, terrain 0 + 100 cm
			bOk &= ApplySetRespawnPoint(*Base, true, nullptr) && Base->bHasRespawnPoint && Base->RespawnLocationCm.Equals(Loc, 0.01);
			bOk &= Base->GetBoundsWorld().ExpandBy(ExoBase::RespawnEdgeMarginCm - 1.0).IsInsideOrOn(Loc) == false; // strictly outside the footprint
			bOk &= ApplySetRespawnPoint(*Base, false, nullptr) && !Base->bHasRespawnPoint && Base->RespawnLocationCm.IsNearlyZero();
			Check(bOk, TEXT("Base respawn point: computed safe spawn sits 80 cm outside the structure bounds at +X and 100 cm above the terrain, add/remove toggles the flag"));
		}

		// ---- 4) BuildSpawnOptions: world start + only granted/usable bases with respawn (private hidden)
		{
			TSharedPtr<FExoStructure> S1 = MakeStruct(11, 10, 0, FVector(0.0, 0.0, 0.0));      // granted use to 11
			S1->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			S1->bHasRespawnPoint = true;
			S1->RespawnLocationCm = FVector(180.0, 50.0, 100.0);
			ApplySetPlayerAccess(*S1, 11, 1, true);
			TSharedPtr<FExoStructure> S2 = MakeStruct(12, 12, 0, FVector(5000.0, 0.0, 0.0));   // private base owned by 12
			S2->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			S2->bHasRespawnPoint = true;
			S2->RespawnLocationCm = FVector(5180.0, 50.0, 100.0);
			TSharedPtr<FExoStructure> S3 = MakeStruct(13, 10, 1, FVector(9000.0, 0.0, 0.0));   // public use base
			S3->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			S3->bHasRespawnPoint = true;
			S3->RespawnLocationCm = FVector(9180.0, 50.0, 100.0);
			TSharedPtr<FExoStructure> S4 = MakeStruct(14, 11, 0, FVector(13000.0, 0.0, 0.0));  // owned by 11, no respawn point
			S4->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			TSharedPtr<FExoStructure> S5 = MakeStruct(15, 11, 0, FVector(17000.0, 0.0, 0.0));  // owned by 11, respawn point
			S5->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			S5->bHasRespawnPoint = true;
			S5->RespawnLocationCm = FVector(17180.0, 50.0, 100.0);
			TArray<TSharedPtr<FExoStructure>> Loaded;
			Loaded.Add(S1);
			Loaded.Add(S2);
			Loaded.Add(S3);
			Loaded.Add(S4);
			Loaded.Add(S5);
			TestSub->InstallLoadedStructures(MoveTemp(Loaded));

			const TArray<FExoSpawnOption> Options = BuildSpawnOptionsFor(nullptr, TestSub, 11, FVector(0.0, 0.0, 100.0));
			bool bOk = Options.Num() == 4;
			if (bOk)
			{
				bOk &= Options[0].StructureId == -1 && Options[0].Name == EXOLOC("Точка старта", "Start point") && Options[0].LocationCm.Equals(FVector(0.0, 0.0, 300.0), 0.01);
				bOk &= Options[1].StructureId == 11 && Options[1].LocationCm.Equals(FVector(180.0, 50.0, 100.0), 0.01) && Options[1].Name.Contains(TEXT("#11"));
				bOk &= Options[2].StructureId == 13 && Options[2].Name.Contains(TEXT("#13"));   // public use
				bOk &= Options[3].StructureId == 15 && Options[3].Name.Contains(TEXT("#15"));   // own base
				bOk &= FMath::IsNearlyEqual(Options[1].DistanceCm, static_cast<float>(FVector(180.0, 50.0, 0.0).Size()), 1.0f);
				bOk &= !Options.ContainsByPredicate([](const FExoSpawnOption& O) { return O.StructureId == 12 || O.StructureId == 14; });
			}
			// A third player (13) has no access to any of the private bases -> only the world start option.
			const TArray<FExoSpawnOption> Stranger = BuildSpawnOptionsFor(nullptr, TestSub, 13, FVector(0.0, 0.0, 100.0));
			bOk &= Stranger.Num() == 2; // world start + public-use base 13
			bOk &= Stranger.Num() > 0 && Stranger[0].StructureId == -1 && (Stranger.Num() < 2 || Stranger[1].StructureId == 13);
			Check(bOk, TEXT("Base spawn options: option 0 = world start, then respawn-enabled bases in id order only when usable (granted use / public use / own); private bases hidden from other players"));
		}

		// ---- 5) death -> respawn flow helpers (vitals + option validation)
		{
			float H = 0.0f, W = 20.0f, E = 90.0f;
			ApplyRespawnVitals(H, W, E);
			bool bOk = FMath::IsNearlyEqual(H, 100.0f) && FMath::IsNearlyEqual(W, 60.0f) && FMath::IsNearlyEqual(E, 90.0f);
			float H2 = 0.0f, W2 = 80.0f, E2 = 10.0f;
			ApplyRespawnVitals(H2, W2, E2);
			bOk &= FMath::IsNearlyEqual(H2, 100.0f) && FMath::IsNearlyEqual(W2, 80.0f) && FMath::IsNearlyEqual(E2, 60.0f);

			FVector Loc = FVector::ZeroVector;
			const FVector WorldSpawn(1.0, 2.0, 300.0);
			// Structures installed by test 4: #11 granted use to 11 with respawn; #12 private (owner 12) with respawn; #14 no respawn point.
			bOk &= ResolveRespawnLocation(*TestSub, -1, 11, WorldSpawn, Loc) && Loc.Equals(WorldSpawn, 0.01);
			bOk &= ResolveRespawnLocation(*TestSub, 11, 11, WorldSpawn, Loc) && Loc.Equals(FVector(180.0, 50.0, 100.0), 0.01);
			bOk &= !ResolveRespawnLocation(*TestSub, 12, 11, WorldSpawn, Loc); // private base -> no access
			bOk &= ResolveRespawnLocation(*TestSub, 12, 12, WorldSpawn, Loc);  // owner can respawn there
			bOk &= !ResolveRespawnLocation(*TestSub, 14, 11, WorldSpawn, Loc); // no respawn point
			bOk &= !ResolveRespawnLocation(*TestSub, 999, 11, WorldSpawn, Loc); // missing structure
			bOk &= !ResolveRespawnLocation(*TestSub, 0, 11, WorldSpawn, Loc);
			Check(bOk, TEXT("Base death/respawn helpers: respawn vitals (Health 100, Water/Energy at least 60), respawn option validation (world start -1, usable base with respawn point, rejects private/no-respawn/missing)"));
		}

		// ---- 6) AdjustQueue: add / merge / auto-pick / cap / remove backwards across assemblers
		{
			FExoStructure S;
			S.Id = 50;
			S.OwnerPlayerId = 10;
			S.GridKind = 0;
			S.Blocks.Add(MakeBlock(FName(TEXT("assembler")), FIntVector(0, 0, 0)));
			S.Blocks.Add(MakeBlock(FName(TEXT("assembler_advanced")), FIntVector(2, 0, 0)));
			S.Blocks.Add(MakeBlock(FName(TEXT("refiner")), FIntVector(4, 0, 0)));
			for (int32 i = 0; i < S.Blocks.Num(); ++i)
			{
				S.Blocks[i].Index = i;
			}
			const FName Gear(TEXT("asm_gear"));          // regular recipe
			const FName Servo(TEXT("asm_servo_drive"));  // advanced recipe
			const FName Wire(TEXT("asm_wire"));          // regular recipe

			bool bOk = ApplyAdjustQueue(S, -1, Gear, 3); // auto -> regular assembler #0
			bOk &= S.Blocks[0].Queue.Num() == 1 && S.Blocks[0].Queue[0].RecipeId == Gear && S.Blocks[0].Queue[0].Count == 3 && S.Blocks[1].Queue.Num() == 0;
			bOk &= ApplyAdjustQueue(S, -1, Gear, 2);     // merges into the same entry
			bOk &= S.Blocks[0].Queue.Num() == 1 && S.Blocks[0].Queue[0].Count == 5;
			bOk &= ApplyAdjustQueue(S, -1, Servo, 2);    // advanced recipe -> advanced assembler #1
			bOk &= S.Blocks[1].Queue.Num() == 1 && S.Blocks[1].Queue[0].RecipeId == Servo && S.Blocks[1].Queue[0].Count == 2 && S.Blocks[0].Queue.Num() == 1;
			bOk &= ApplyAdjustQueue(S, 1, Wire, 4);      // explicit advanced assembler accepts regular recipes
			bOk &= S.Blocks[1].Queue.Num() == 2 && S.Blocks[1].Queue[1].RecipeId == Wire && S.Blocks[1].Queue[1].Count == 4;
			bOk &= !ApplyAdjustQueue(S, 0, Servo, 1) && S.Blocks[0].Queue.Num() == 1; // regular assembler rejects advanced recipe
			bOk &= !ApplyAdjustQueue(S, 2, Gear, 1);     // refiner is not an assembler
			bOk &= !ApplyAdjustQueue(S, 0, FName(TEXT("refine_iron")), 1) && !ApplyAdjustQueue(S, 0, FName(TEXT("no_such_recipe")), 1);
			bOk &= !ApplyAdjustQueue(S, 0, Gear, 0) && !ApplyAdjustQueue(S, 9, Gear, 1) && !ApplyAdjustQueue(S, -1, Servo, 0);

			// delta > 32 is clamped to 32; total queued items per block capped at 64.
			FExoStructure Cap;
			Cap.Id = 51;
			Cap.OwnerPlayerId = 10;
			Cap.Blocks.Add(MakeBlock(FName(TEXT("assembler")), FIntVector(0, 0, 0)));
			bOk &= ApplyAdjustQueue(Cap, -1, Gear, 100) && Cap.Blocks[0].Queue.Num() == 1 && Cap.Blocks[0].Queue[0].Count == 32;
			bOk &= ApplyAdjustQueue(Cap, -1, Gear, 100) && Cap.Blocks[0].Queue[0].Count == 64;
			bOk &= !ApplyAdjustQueue(Cap, -1, Gear, 1) && Cap.Blocks[0].Queue[0].Count == 64;
			bOk &= !ApplyAdjustQueue(Cap, -1, Wire, 5) && Cap.Blocks[0].Queue.Num() == 1; // queue full, no new entry

			// Auto-pick fallback: only an advanced assembler exists -> regular recipes go to it.
			FExoStructure OnlyAdv;
			OnlyAdv.Id = 52;
			OnlyAdv.OwnerPlayerId = 10;
			OnlyAdv.Blocks.Add(MakeBlock(FName(TEXT("assembler_advanced")), FIntVector(0, 0, 0)));
			bOk &= ApplyAdjustQueue(OnlyAdv, -1, Gear, 1) && OnlyAdv.Blocks[0].Queue.Num() == 1 && OnlyAdv.Blocks[0].Queue[0].RecipeId == Gear;
			bOk &= !ApplyAdjustQueue(Cap, -1, Servo, 1); // no advanced assembler anywhere

			// delta < 0: removes from the last queue entries backwards across capable assemblers of the structure.
			// Advance a fresh structure: regular #0 gets Gear x5, advanced #1 gets Gear x3 (explicit) + Gear x2 (second entry).
			FExoStructure Rem;
			Rem.Id = 53;
			Rem.OwnerPlayerId = 10;
			Rem.Blocks.Add(MakeBlock(FName(TEXT("assembler")), FIntVector(0, 0, 0)));
			Rem.Blocks.Add(MakeBlock(FName(TEXT("assembler_advanced")), FIntVector(2, 0, 0)));
			bOk &= ApplyAdjustQueue(Rem, 0, Gear, 5);
			bOk &= ApplyAdjustQueue(Rem, 1, Gear, 3);
			bOk &= ApplyAdjustQueue(Rem, 1, Gear, 2); // merges -> entry count 5
			bOk &= Rem.Blocks[1].Queue.Num() == 1 && Rem.Blocks[1].Queue[0].Count == 5;
			bOk &= ApplyAdjustQueue(Rem, -1, Gear, -7); // removes 5 from block #1 (last) then 2 from block #0
			bOk &= Rem.Blocks[1].Queue.Num() == 0 && Rem.Blocks[0].Queue.Num() == 1 && Rem.Blocks[0].Queue[0].Count == 3;
			bOk &= ApplyAdjustQueue(Rem, 0, Gear, -10) && Rem.Blocks[0].Queue.Num() == 0; // explicit block remove clamps at available
			bOk &= !ApplyAdjustQueue(Rem, -1, Gear, -1); // nothing left to remove
			Check(bOk, TEXT("Base AdjustQueue: auto-pick regular/advanced assemblers, merge same-recipe entries, clamp delta 32 and total 64, remove last entries backwards across capable assemblers"));
		}

		// ---- 7) MoveItemBetween: atomic merge / partial / whole stack / full destination / no duplicates / outputs
		{
			FExoStructure S;
			S.Id = 60;
			S.OwnerPlayerId = 10;
			S.Blocks.Add(MakeBlock(FName(TEXT("container")), FIntVector(0, 0, 0)));
			S.Blocks.Add(MakeBlock(FName(TEXT("container")), FIntVector(1, 0, 0)));
			S.Blocks.Add(MakeBlock(FName(TEXT("assembler")), FIntVector(2, 0, 0)));
			for (int32 i = 0; i < S.Blocks.Num(); ++i)
			{
				S.Blocks[i].Index = i;
			}
			const FName Ore(TEXT("iron_ore"));
			const FName Ingot(TEXT("iron_ingot"));
			const FName Gear(TEXT("gear"));
			const int32 StackMax = FMath::Max(1, ExoItems::Find(Ore) ? ExoItems::Find(Ore)->MaxStack : 99);

			S.Blocks[0].InputItems[2].ItemId = Ore;
			S.Blocks[0].InputItems[2].Count = 50;
			int32 Moved = 0;
			bool bOk = ApplyMoveItemBetween(S, 0, 0, 2, 1, 0, 0, 20.0f, &Moved);
			bOk &= Moved == 20 && S.Blocks[1].InputItems[0].ItemId == Ore && S.Blocks[1].InputItems[0].Count == 20 && S.Blocks[0].InputItems[2].Count == 30;

			// Partial merge: destination slot 0 nearly full -> 5 merge into slot 0, rest fills the next empty slot.
			S.Blocks[1].InputItems[0].Count = StackMax - 5;
			bOk &= ApplyMoveItemBetween(S, 0, 0, 2, 1, 0, 0, 12.0f, &Moved);
			bOk &= Moved == 12 && S.Blocks[1].InputItems[0].Count == StackMax && S.Blocks[1].InputItems[1].ItemId == Ore && S.Blocks[1].InputItems[1].Count == 7 && S.Blocks[0].InputItems[2].Count == 18;

			// Total conserved across the following whole-stack move (no duplication / loss).
			auto CountOre = [&S, Ore]() -> int32
			{
				int32 Total = 0;
				for (const FExoBlockInstance& B : S.Blocks)
				{
					for (const FExoItemStack& St : B.InputItems)
					{
						if (St.ItemId == Ore && St.Count > 0)
						{
							Total += St.Count;
						}
					}
				}
				return Total;
			};
			const int32 OreBefore = CountOre();

			// Whole stack (count <= 0) starting at a specific destination slot.
			bOk &= ApplyMoveItemBetween(S, 0, 0, 2, 1, 0, 5, 0.0f, &Moved);
			bOk &= Moved == 18 && S.Blocks[0].InputItems[2].IsEmpty() && S.Blocks[1].InputItems[5].ItemId == Ore && S.Blocks[1].InputItems[5].Count == 18;
			bOk &= CountOre() == OreBefore;

			// Destination cannot take anything (different item + no empty slots) -> rejected, source untouched.
			FExoStructure Full;
			Full.Id = 61;
			Full.Blocks.Add(MakeBlock(FName(TEXT("container")), FIntVector(0, 0, 0)));
			Full.Blocks.Add(MakeBlock(FName(TEXT("container")), FIntVector(1, 0, 0)));
			Full.Blocks[0].InputItems[0].ItemId = Ingot;
			Full.Blocks[0].InputItems[0].Count = 10;
			for (FExoItemStack& St : Full.Blocks[1].InputItems)
			{
				St.ItemId = Gear;
				St.Count = StackMax;
			}
			bOk &= !ApplyMoveItemBetween(Full, 0, 0, 0, 1, 0, 0, 0.0f, &Moved) && Moved == 0 && Full.Blocks[0].InputItems[0].Count == 10;

			// Outputs (InvKind 1) -> container input (InvKind 0).
			FExoStructure OutTest;
			OutTest.Id = 62;
			OutTest.Blocks.Add(MakeBlock(FName(TEXT("container")), FIntVector(0, 0, 0)));
			OutTest.Blocks.Add(MakeBlock(FName(TEXT("assembler")), FIntVector(1, 0, 0)));
			OutTest.Blocks[1].OutputItems[0].ItemId = Gear;
			OutTest.Blocks[1].OutputItems[0].Count = 2;
			bOk &= ApplyMoveItemBetween(OutTest, 1, 1, 0, 0, 0, 0, 0.0f, &Moved) && Moved == 2 && OutTest.Blocks[0].InputItems[0].ItemId == Gear && OutTest.Blocks[0].InputItems[0].Count == 2 && OutTest.Blocks[1].OutputItems[0].IsEmpty();

			// Invalid requests: same block, bad inventory kind, bad slots, empty source.
			bOk &= !ApplyMoveItemBetween(S, 1, 0, 0, 1, 0, 1, 0.0f)
				&& !ApplyMoveItemBetween(S, 0, 2, 0, 1, 0, 0, 1.0f)
				&& !ApplyMoveItemBetween(S, 0, 0, 0, 1, 1, 0, 1.0f)
				&& !ApplyMoveItemBetween(S, 0, 0, 999, 1, 0, 0, 1.0f)
				&& !ApplyMoveItemBetween(S, 0, 0, 0, 99, 0, 0, 1.0f)
				&& !ApplyMoveItemBetween(S, 0, 0, 0, 1, 0, 0, 1.0f) // slot 0 is empty
				&& !ApplyMoveItemBetween(S, 0, 0, 1, 1, 0, 0, 1.0f); // slot 1 is empty
			Check(bOk, TEXT("Base MoveItemBetween: atomic partial/whole-stack moves with MaxStack merge then empty slots from ToSlot, outputs->container, full destination rejected, no duplication, invalid requests rejected"));
		}

		// ---- 8) GatherBase: counts, weights, energy snapshot, storages
		{
			TSharedPtr<FExoStructure> B = MakeStruct(70, 10, 1, FVector(1000.0, 2000.0, 3000.0));
			B->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
			B->Blocks.Add(MakeBlock(FName(TEXT("container")), FIntVector(1, 0, 0)));
			B->Blocks.Add(MakeBlock(FName(TEXT("assembler")), FIntVector(2, 0, 0)));
			B->Blocks.Add(MakeBlock(FName(TEXT("refiner")), FIntVector(4, 0, 0)));
			B->Blocks.Add(MakeBlock(FName(TEXT("solar_panel")), FIntVector(6, 0, 0)));
			B->Blocks.Add(MakeBlock(FName(TEXT("battery_large")), FIntVector(8, 0, 0)));
			for (int32 i = 0; i < B->Blocks.Num(); ++i)
			{
				B->Blocks[i].Index = i;
			}
			B->Blocks[1].InputItems[0].ItemId = FName(TEXT("iron_ore"));
			B->Blocks[1].InputItems[0].Count = 10;
			B->Blocks[2].InputItems[0].ItemId = FName(TEXT("iron_ingot"));
			B->Blocks[2].InputItems[0].Count = 5;
			B->Blocks[2].OutputItems[0].ItemId = FName(TEXT("gear"));
			B->Blocks[2].OutputItems[0].Count = 2;
			B->TotalGenW = 350.0f;
			B->TotalUseW = 60.0f;
			B->StoredWh = 1200.0f;
			B->CapacityWh = 2000.0f;
			B->BalanceW = 290.0f;
			B->bHasRespawnPoint = true;
			B->RespawnLocationCm = FVector(1234.0, 2345.0, 3100.0);
			B->AllowedUsePlayers.Add(21);
			B->AllowedBuildPlayers.Add(22);
			TArray<TSharedPtr<FExoStructure>> Loaded;
			Loaded.Add(B);
			TestSub->InstallLoadedStructures(MoveTemp(Loaded));

			const FExoBaseSummary Sum = GatherBase(*TestSub, 70);
			const int32 ExpectedFunctional = (ExoBlocks::Find(FName(TEXT("container")))->bFunctional ? 1 : 0) + (ExoBlocks::Find(FName(TEXT("assembler")))->bFunctional ? 1 : 0)
				+ (ExoBlocks::Find(FName(TEXT("refiner")))->bFunctional ? 1 : 0) + (ExoBlocks::Find(FName(TEXT("solar_panel")))->bFunctional ? 1 : 0)
				+ (ExoBlocks::Find(FName(TEXT("battery_large")))->bFunctional ? 1 : 0) + (ExoBlocks::Find(FName(TEXT("wood_wall")))->bFunctional ? 1 : 0);
			const float ExpectedMass = 10.0f * ItemMassKg(FName(TEXT("iron_ore"))) + 5.0f * ItemMassKg(FName(TEXT("iron_ingot"))) + 2.0f * ItemMassKg(FName(TEXT("gear")));
			bool bOk = Sum.StructureId == 70 && Sum.BlockCount == 6 && Sum.MachineCount == 2 && Sum.FunctionalBlockCount == ExpectedFunctional;
			bOk &= Sum.TotalItemCount == 17 && FMath::IsNearlyEqual(Sum.TotalItemsMassKg, ExpectedMass, 0.001f);
			bOk &= FMath::IsNearlyEqual(Sum.StoredWh, 1200.0f) && FMath::IsNearlyEqual(Sum.CapacityWh, 2000.0f) && FMath::IsNearlyEqual(Sum.TotalGenW, 350.0f)
				&& FMath::IsNearlyEqual(Sum.TotalUseW, 60.0f) && FMath::IsNearlyEqual(Sum.BalanceW, 290.0f);
			bOk &= Sum.bHasRespawnPoint && Sum.RespawnLocationCm.Equals(FVector(1234.0, 2345.0, 3100.0), 0.01) && Sum.OwnerPlayerId == 10;
			bOk &= Sum.AllowedUsePlayers.Num() == 1 && Sum.AllowedUsePlayers[0] == 21 && Sum.AllowedBuildPlayers.Num() == 1 && Sum.AllowedBuildPlayers[0] == 22;
			// Storages: container input (27), assembler input (8) + output (4), refiner input (6) + output (4) = 5 entries.
			bOk &= Sum.Storages.Num() == 5;
			auto FindStorage = [&Sum](int32 BlockIndex, int32 InvKind) -> const FExoBaseStorage*
			{
				return Sum.Storages.FindByPredicate([BlockIndex, InvKind](const FExoBaseStorage& St) { return St.BlockIndex == BlockIndex && St.InvKind == InvKind; });
			};
			const FExoBaseStorage* ContSt = FindStorage(1, 0);
			const FExoBaseStorage* AsmIn = FindStorage(2, 0);
			const FExoBaseStorage* AsmOut = FindStorage(2, 1);
			const FExoBaseStorage* RefIn = FindStorage(3, 0);
			const FExoBaseStorage* RefOut = FindStorage(3, 1);
			bOk &= ContSt && ContSt->SlotCount == 27 && ContSt->ItemCount == 10 && FMath::IsNearlyEqual(ContSt->MassKg, 10.0f * ItemMassKg(FName(TEXT("iron_ore"))), 0.001f) && ContSt->Name == ExoBlocks::DisplayName(FName(TEXT("container")));
			bOk &= AsmIn && AsmIn->ItemCount == 5 && AsmOut && AsmOut->InvKind == 1 && AsmOut->ItemCount == 2 && FMath::IsNearlyEqual(AsmOut->MassKg, 2.0f * ItemMassKg(FName(TEXT("gear"))), 0.001f);
			bOk &= RefIn && RefIn->ItemCount == 0 && RefIn->MassKg == 0.0f && RefOut && RefOut->InvKind == 1 && RefOut->SlotCount == 4;
			const FExoBaseSummary Missing = GatherBase(*TestSub, 9999);
			bOk &= Missing.BlockCount == 0 && Missing.TotalItemCount == 0 && Missing.Storages.Num() == 0;
			Check(bOk, TEXT("Base summary: GatherBase counts blocks/functional/machines, sums item weights from MassKg, copies power snapshot/respawn/owner/lists, lists container + machine input/output storages"));
		}

		// ---- 9) persistence JSON round-trip of respawn + allowed lists (+ old JSON without the fields)
		{
			FExoStructure P;
			P.Id = 80;
			P.OwnerPlayerId = 10;
			P.AccessMode = 1;
			P.GridKind = 0;
			P.OriginCm = FVector(1234.5, -987.25, 456.75);
			FExoBlockInstance Blk;
			Blk.Index = 0;
			Blk.DefId = FName(TEXT("wood_wall"));
			Blk.Progress = 100;
			P.Blocks.Add(Blk);
			P.bHasRespawnPoint = true;
			P.RespawnLocationCm = FVector(123.5, -456.25, 789.0);
			P.AllowedUsePlayers = { 5, 9 };
			P.AllowedBuildPlayers = { 7 };

			const FString Json = ExoConPersist::ExportStructureJson(P);
			FExoStructure Imported;
			bool bOk = ExoConPersist::ImportStructureJson(Json, Imported);
			bOk &= Json.Contains(TEXT("\"respawn\"")) && Json.Contains(TEXT("\"allowedUse\"")) && Json.Contains(TEXT("\"allowedBuild\""));
			bOk &= Imported.bHasRespawnPoint && Imported.RespawnLocationCm.Equals(P.RespawnLocationCm, 0.001) && Imported.AllowedUsePlayers == P.AllowedUsePlayers && Imported.AllowedBuildPlayers == P.AllowedBuildPlayers;
			bOk &= ExoConPersist::ExportStructureJson(Imported) == Json; // stable round-trip

			P.bHasRespawnPoint = false;
			P.RespawnLocationCm = FVector::ZeroVector;
			P.AllowedUsePlayers.Reset();
			P.AllowedBuildPlayers.Reset();
			const FString JsonOff = ExoConPersist::ExportStructureJson(P);
			FExoStructure ImportedOff;
			bOk &= ExoConPersist::ImportStructureJson(JsonOff, ImportedOff) && !ImportedOff.bHasRespawnPoint && ImportedOff.AllowedUsePlayers.Num() == 0 && ImportedOff.AllowedBuildPlayers.Num() == 0;
			bOk &= ExoConPersist::ExportStructureJson(ImportedOff) == JsonOff;

			// Old save JSON without the Stage 5.2 fields: tolerated, defaults are false / empty.
			const FString Legacy = TEXT("{\"id\":81,\"owner\":3,\"access\":1,\"origin\":{\"x\":0,\"y\":0,\"z\":0},\"rotation\":{\"x\":0,\"y\":0,\"z\":0,\"w\":1},\"gridKind\":0,\"blocks\":[{\"def\":\"wood_wall\",\"cell\":{\"x\":0,\"y\":0,\"z\":0},\"progress\":100}]}");
			FExoStructure LegacyOut;
			bOk &= ExoConPersist::ImportStructureJson(Legacy, LegacyOut) && LegacyOut.Id == 81 && LegacyOut.Blocks.Num() == 1 && !LegacyOut.bHasRespawnPoint
				&& LegacyOut.AllowedUsePlayers.Num() == 0 && LegacyOut.AllowedBuildPlayers.Num() == 0 && LegacyOut.RespawnLocationCm.IsNearlyZero();

			// Unsorted / duplicate ids in the file are normalised (sorted, unique).
			const FString Messy = JsonOff.Replace(TEXT("\"allowedUse\":[]"), TEXT("\"allowedUse\":[9,5,5,0]"));
			FExoStructure MessyOut;
			bOk &= ExoConPersist::ImportStructureJson(Messy, MessyOut) && MessyOut.AllowedUsePlayers.Num() == 2 && MessyOut.AllowedUsePlayers[0] == 5 && MessyOut.AllowedUsePlayers[1] == 9;
			Check(bOk, TEXT("Base persistence: respawn {enabled,x,y,z} + allowedUse/allowedBuild arrays round-trip through structures JSON (stable re-export), legacy JSON without them loads with defaults, ids sorted/unique"));
		}

		// ---- 10) rotor target speed helper (wind turbine): output-ratio * max rad/s, clamped 0..1.15, 0 when off/incomplete
		{
			const FExoBlockDef* Turbine = ExoBlocks::Find(FName(TEXT("wind_turbine_small")));
			bool bOk = Turbine != nullptr && !Turbine->RotorMeshPath.IsEmpty() && Turbine->RotorMaxRadPerSec > 0.0f && Turbine->PowerPeakW > 0.0f;
			if (bOk)
			{
				FExoBlockInstance Blk;
				Blk.DefId = Turbine->Id;
				Blk.Progress = 100;
				Blk.bEnabled = true;
				Blk.OutPowerW = 0.0f;
				bOk &= FMath::IsNearlyZero(AExoStructureActor::ComputeRotorTargetSpeedRad(*Turbine, Blk));
				Blk.OutPowerW = Turbine->PowerPeakW * 0.98f; // rated -> max angular speed
				bOk &= FMath::IsNearlyEqual(AExoStructureActor::ComputeRotorTargetSpeedRad(*Turbine, Blk), Turbine->RotorMaxRadPerSec, 0.01f);
				Blk.OutPowerW = Turbine->PowerPeakW * 5.0f; // clamped to 1.15x
				bOk &= FMath::IsNearlyEqual(AExoStructureActor::ComputeRotorTargetSpeedRad(*Turbine, Blk), Turbine->RotorMaxRadPerSec * 1.15f, 0.01f);
				Blk.OutPowerW = Turbine->PowerPeakW * 0.98f;
				Blk.bEnabled = false;
				bOk &= FMath::IsNearlyZero(AExoStructureActor::ComputeRotorTargetSpeedRad(*Turbine, Blk));
				Blk.bEnabled = true;
				Blk.Progress = 50;
				bOk &= FMath::IsNearlyZero(AExoStructureActor::ComputeRotorTargetSpeedRad(*Turbine, Blk));

				// Rotor pose: hub offset is rotated with the block (UE A * B = A then B) and the spin keeps the hub fixed.
				Blk.Progress = 100;
				Blk.LocalRot = FQuat::Identity;
				const FTransform Base = AExoStructureActor::ComputeRotorBaseTransform(*Turbine, Blk, FVector(0.0, 0.0, 100.0), 1.0f);
				const FVector WantHub(0.0, 0.0, 100.0);
				const FVector WantHubPos = WantHub + Turbine->RotorOffsetCm;
				bOk &= Base.GetLocation().Equals(WantHubPos, 0.01);
				const FVector BladeLocal(0.0, 46.0, 0.0); // blade tip at 46 cm in the rotor's YZ plane (rotor local space)
				const FTransform SpinA = AExoStructureActor::ComputeRotorInstanceTransform(Base, Turbine->RotorAxis, 0.0f);
				const FTransform SpinB = AExoStructureActor::ComputeRotorInstanceTransform(Base, Turbine->RotorAxis, 1.2f);
				bOk &= SpinA.GetLocation().Equals(WantHubPos, 0.01) && SpinB.GetLocation().Equals(WantHubPos, 0.01); // hub never moves
				bOk &= FMath::IsNearlyEqual(FVector::Dist(Base.GetLocation(), SpinB.TransformPosition(BladeLocal)), 46.0, 0.05); // stays on the blade circle
				bOk &= !SpinB.TransformPosition(BladeLocal).Equals(SpinA.TransformPosition(BladeLocal), 0.5); // actually rotates

				// A yaw-rotated turbine block rotates the hub offset with it: +90 deg yaw maps (85,50) -> (-50,85).
				Blk.LocalRot = FRotator(0.0f, 90.0f, 0.0f).Quaternion();
				const FTransform RotBase = AExoStructureActor::ComputeRotorBaseTransform(*Turbine, Blk, FVector(0.0, 0.0, 100.0), 1.0f);
				const FVector WantRotHub = WantHub + FRotator(0.0f, 90.0f, 0.0f).RotateVector(Turbine->RotorOffsetCm);
				bOk &= RotBase.GetLocation().Equals(WantRotHub, 0.05);
			}
			Check(bOk, TEXT("Base rotor: turbine rotor target speed = RotorMaxRadPerSec * clamp(OutPowerW / (PowerPeakW * 0.98), 0, 1.15) (0 when off/incomplete); hub offset follows the block rotation and the spin keeps the hub fixed on the blade circle"));
		}

		// ---- 11) block removal refund (Stage 5.2 follow-up): invested-materials formula, inventory grant, overflow, no-refund cases
		{
			const FExoBlockDef* WoodWall = ExoBlocks::Find(FName(TEXT("wood_wall")));
			const FExoBlockDef* Panel = ExoBlocks::Find(FName(TEXT("base_panel")));
			bool bOk = WoodWall != nullptr && Panel != nullptr;
			if (bOk)
			{
				auto ToMap = [](const TArray<FExoCraftIngredient>& List) -> TMap<FName, int32>
				{
					TMap<FName, int32> Map;
					for (const FExoCraftIngredient& E : List)
					{
						if (E.Count > 0 && !E.ItemId.IsNone())
						{
							Map.Add(E.ItemId, Map.FindRef(E.ItemId) + E.Count);
						}
					}
					return Map;
				};
				auto Expected = [](const TArray<FExoCraftIngredient>& Cost, int32 Progress) -> TMap<FName, int32>
				{
					TMap<FName, int32> Map;
					const int32 Hits = FMath::Clamp(Progress / 25, 0, 4);
					for (int32 i = 0; i < Cost.Num(); ++i)
					{
						const int32 Frame = (i == 0) ? 1 : 0;
						const int32 Residual = FMath::Max(0, Cost[i].Count - Frame);
						const int32 Invested = Frame + (Residual * Hits) / 4;
						if (Invested > 0)
						{
							Map.Add(Cost[i].ItemId, Map.FindRef(Cost[i].ItemId) + Invested);
						}
					}
					return Map;
				};
				auto RefundMap = [&ToMap](const TArray<FExoCraftIngredient>& Cost, int32 Progress) -> TMap<FName, int32>
				{
					TArray<FExoCraftIngredient> Refund;
					ComputeInvestedMaterials(Cost, Progress, Refund);
					return ToMap(Refund);
				};
				auto SameMap = [](const TMap<FName, int32>& A, const TMap<FName, int32>& B) -> bool
				{
					if (A.Num() != B.Num())
					{
						return false;
					}
					for (const TPair<FName, int32>& Pair : A)
					{
						const int32* Other = B.Find(Pair.Key);
						if (!Other || *Other != Pair.Value)
						{
							return false;
						}
					}
					return true;
				};

				const TArray<FExoCraftIngredient>& WallCost = ExoBlocks::CostFor(*WoodWall, 0);
				const TArray<FExoCraftIngredient>& PanelCost = ExoBlocks::CostFor(*Panel, 0);
				// 100 %: the full cost comes back (single-ingredient wall + multi-ingredient base panel).
				bOk &= WallCost.Num() > 0 && PanelCost.Num() > 1 && SameMap(RefundMap(WallCost, 100), ToMap(WallCost)) && SameMap(RefundMap(PanelCost, 100), ToMap(PanelCost));
				// 25 %: 1 placement unit of the frame ingredient + floor(R * 1 / 4) of every ingredient.
				bOk &= SameMap(RefundMap(WallCost, 25), Expected(WallCost, 25)) && SameMap(RefundMap(PanelCost, 25), Expected(PanelCost, 25));
				// 0 % frame: only 1 unit of the first (frame) ingredient.
				{
					TArray<FExoCraftIngredient> FrameRefund;
					ComputeInvestedMaterials(PanelCost, 0, FrameRefund);
					bOk &= FrameRefund.Num() == 1 && FrameRefund[0].ItemId == PanelCost[0].ItemId && FrameRefund[0].Count == 1;
					bOk &= WallCost.Num() > 0 && RefundMap(WallCost, 0).Num() == 1 && RefundMap(WallCost, 0).FindRef(WallCost[0].ItemId) == 1;
				}
				// Progress buckets: 1..24 % frame only, 25..49 % 1 hit, 50..74 % 2 hits, 75..99 % 3 hits, 100 % 4 hits.
				bOk &= SameMap(RefundMap(PanelCost, 24), RefundMap(PanelCost, 0)) && SameMap(RefundMap(PanelCost, 49), RefundMap(PanelCost, 25))
					&& SameMap(RefundMap(PanelCost, 74), Expected(PanelCost, 50)) && SameMap(RefundMap(PanelCost, 75), Expected(PanelCost, 75))
					&& SameMap(RefundMap(PanelCost, 99), Expected(PanelCost, 75)) && SameMap(RefundMap(PanelCost, 100), Expected(PanelCost, 100));
				// Consistency with the existing mallet step formula: placement + first h UpgradeBlock hits == refund at h*25 %.
				{
					TMap<FName, int32> Accum;
					if (PanelCost.Num() > 0)
					{
						Accum.Add(PanelCost[0].ItemId, 1);
					}
					for (int32 Hit = 0; Hit < 4; ++Hit)
					{
						TArray<FExoCraftIngredient> Step;
						ExoStructureOps::GetMalletStepCost(PanelCost, Hit, Step);
						for (const FExoCraftIngredient& E : Step)
						{
							Accum.Add(E.ItemId, Accum.FindRef(E.ItemId) + E.Count);
						}
						bOk &= SameMap(RefundMap(PanelCost, (Hit + 1) * 25), Accum);
					}
				}

				// Grant into real inventories: full refund + 25 % refund counts, then a full inventory reports the overflow.
				UExoInventoryComponent* RefundInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
				RefundInv->AddToRoot();
				UExoInventoryComponent* Inv25 = NewObject<UExoInventoryComponent>(GetTransientPackage());
				Inv25->AddToRoot();
				UExoInventoryComponent* FullInv = NewObject<UExoInventoryComponent>(GetTransientPackage());
				FullInv->AddToRoot();
				{
					TArray<FExoCraftIngredient> Refund;
					ComputeInvestedMaterials(PanelCost, 100, Refund);
					TArray<FExoCraftIngredient> Overflow;
					const int32 Leftover = GrantRemoveRefund(RefundInv, Refund, &Overflow);
					bOk &= Leftover == 0 && Overflow.Num() == 0;
					for (const FExoCraftIngredient& E : Refund)
					{
						bOk &= E.Count > 0 && RefundInv->CountItem(E.ItemId) == E.Count;
					}
					const TMap<FName, int32> Exp25 = Expected(PanelCost, 25);
					TArray<FExoCraftIngredient> Refund25;
					ComputeInvestedMaterials(PanelCost, 25, Refund25);
					TArray<FExoCraftIngredient> Overflow25;
					bOk &= GrantRemoveRefund(Inv25, Refund25, &Overflow25) == 0 && Overflow25.Num() == 0;
					for (const FExoCraftIngredient& E : Refund25)
					{
						bOk &= E.Count == Exp25.FindRef(E.ItemId) && Inv25->CountItem(E.ItemId) == E.Count;
					}
					// Full inventory: every refund item becomes overflow (no silent loss).
					const FExoItemDef* StickDef = ExoItems::Find(FName(TEXT("stick")));
					const int32 StickMax = FMath::Max(1, StickDef ? StickDef->MaxStack : 99);
					FullInv->GrantItem(FName(TEXT("stick")), UExoInventoryComponent::NumSlots * StickMax);
					TArray<FExoCraftIngredient> OverflowFull;
					const int32 LeftoverFull = GrantRemoveRefund(FullInv, Refund, &OverflowFull);
					int32 RefundTotal = 0;
					int32 OverflowTotal = 0;
					for (const FExoCraftIngredient& E : Refund)
					{
						RefundTotal += E.Count;
					}
					for (const FExoCraftIngredient& E : OverflowFull)
					{
						OverflowTotal += E.Count;
					}
					bOk &= RefundTotal > 0 && LeftoverFull == RefundTotal && OverflowTotal == RefundTotal && OverflowFull.Num() > 0;
				}
				RefundInv->RemoveFromRoot();
				Inv25->RemoveFromRoot();
				FullInv->RemoveFromRoot();

				// System removal (By == nullptr): the block is removed without any player refund.
				TSharedPtr<FExoStructure> SysS = MakeStruct(91, 7, 0, FVector(0.0, 0.0, 0.0));
				SysS->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
				SysS->Blocks[0].Index = 0;
				TArray<TSharedPtr<FExoStructure>> SysLoaded;
				SysLoaded.Add(SysS);
				TestSub->InstallLoadedStructures(MoveTemp(SysLoaded));
				bOk &= TestSub->RemoveBlockAuthoritative(91, 0, nullptr) && !TestSub->FindStructure(91).IsValid();

				// Player removal (By != nullptr): rejected access -> no removal and no refund; own structure -> full refund.
				TSharedPtr<FExoStructure> OwnS = MakeStruct(92, 0, 0, FVector(0.0, 0.0, 0.0)); // owner 0 == host without PlayerState
				OwnS->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
				OwnS->Blocks[0].Index = 0;
				OwnS->Blocks[0].Progress = 100;
				TSharedPtr<FExoStructure> ForeignS = MakeStruct(93, 42, 0, FVector(0.0, 0.0, 0.0)); // private, another owner
				ForeignS->Blocks.Add(MakeBlock(FName(TEXT("wood_wall")), FIntVector(0, 0, 0)));
				ForeignS->Blocks[0].Index = 0;
				ForeignS->Blocks[0].Progress = 100;
				TArray<TSharedPtr<FExoStructure>> PlayLoaded;
				PlayLoaded.Add(OwnS);
				PlayLoaded.Add(ForeignS);
				TestSub->InstallLoadedStructures(MoveTemp(PlayLoaded));

				AExoPlayerController* FakePC = NewObject<AExoPlayerController>(GetTransientPackage());
				bOk &= FakePC != nullptr && FakePC->GetInventory() != nullptr;
				if (FakePC && FakePC->GetInventory())
				{
					UExoInventoryComponent* FakeInv = FakePC->GetInventory();
					// Rejected access (private structure owned by player 42): block stays, nothing refunded.
					bOk &= !TestSub->RemoveBlockAuthoritative(93, 0, FakePC);
					bOk &= TestSub->FindStructure(93).IsValid() && TestSub->FindStructure(93)->Blocks.Num() == 1;
					for (const FExoCraftIngredient& E : WallCost)
					{
						bOk &= FakeInv->CountItem(E.ItemId) == 0;
					}
					// Accepted (own structure): the complete wood_wall block is removed and its full cost is refunded once.
					bOk &= TestSub->RemoveBlockAuthoritative(92, 0, FakePC) && !TestSub->FindStructure(92).IsValid();
					for (const TPair<FName, int32>& Pair : Expected(WallCost, 100))
					{
						bOk &= FakeInv->CountItem(Pair.Key) == Pair.Value;
					}
					// A partial (25 %) block refunds only the frame unit + floor(R/4).
					TSharedPtr<FExoStructure> PartialS = MakeStruct(94, 0, 0, FVector(0.0, 0.0, 0.0));
					PartialS->Blocks.Add(MakeBlock(FName(TEXT("base_panel")), FIntVector(0, 0, 0)));
					PartialS->Blocks[0].Index = 0;
					PartialS->Blocks[0].Progress = 25;
					TArray<TSharedPtr<FExoStructure>> PartialLoaded;
					PartialLoaded.Add(PartialS);
					TestSub->InstallLoadedStructures(MoveTemp(PartialLoaded));
					UExoInventoryComponent* PartialInv = FakeInv;
					const int32 PlankBefore = PartialInv->CountItem(PanelCost[0].ItemId);
					bOk &= TestSub->RemoveBlockAuthoritative(94, 0, FakePC) && !TestSub->FindStructure(94).IsValid();
					bOk &= PartialInv->CountItem(PanelCost[0].ItemId) == PlankBefore + Expected(PanelCost, 25).FindRef(PanelCost[0].ItemId);
				}
			}
			Check(bOk, TEXT("Base block refund: invested = frame unit + floor(R*h/4), h = clamp(Progress/25, 0..4) (100% = full cost, 25% = frame + floor(R/4), frame = 1 unit of first ingredient) == placement + first h UpgradeBlock hits; grants into inventory, full inventory reported as overflow, By == nullptr removes without refund, rejected access -> no removal/refund"));
		}

		TestSub->RemoveFromRoot();

		// Stage 5.4: dynamic structures (mass / CoM / buoyancy / physics / motion sync / seat helpers)
		ExoDyn::SelfTests(OutPass, OutFail);
	}
}
