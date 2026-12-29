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

// ============================================================================ Stage 5.4: dynamic structures
namespace ExoDyn
{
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
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				FBlockMassInfo Info;
				if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				const double BlockInvMass = StackListMassKg(Block.InputItems) + StackListMassKg(Block.OutputItems);
				BlockMass += static_cast<double>(Info.MassKg);
				InvMass += BlockInvMass;
				BuoyVol += static_cast<double>(Info.BuoyancyVolumeCm3);
				WeightedCentre += Info.LocalCentreCm * (static_cast<double>(Info.MassKg) + BlockInvMass);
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
		}

		bool IsStructureGrounded(const FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, float ToleranceCm, bool& bOutTerrainKnown)
		{
			bOutTerrainKnown = false;
			ExoBlocks::EnsureInit();
			TArray<FBox, TInlineAllocator<32>> Boxes;
			double LowestZ = TNumericLimits<double>::Max();
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				if (Block.Progress == 0)
				{
					continue; // frames are ghosts
				}
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				if (!Def)
				{
					continue;
				}
				const FBox WB = ExoStructureOps::BlockWorldBounds(S, Block, Def);
				if (!WB.IsValid)
				{
					continue;
				}
				Boxes.Add(WB);
				LowestZ = FMath::Min(LowestZ, WB.Min.Z);
			}
			if (Boxes.Num() == 0)
			{
				bOutTerrainKnown = true;
				return true;
			}
			const double FaceEps = static_cast<double>(FMath::Max(0.0f, ToleranceCm));
			bool bAnyKnown = false;
			double MaxTerrainZ = -TNumericLimits<double>::Max();
			for (const FBox& Box : Boxes)
			{
				if (Box.Min.Z > LowestZ + FaceEps)
				{
					continue; // only the lowest face(s) touch the ground
				}
				const double CX = (Box.Min.X + Box.Max.X) * 0.5;
				const double CY = (Box.Min.Y + Box.Max.Y) * 0.5;
				const double Pts[5][2] = { {CX, CY}, {Box.Min.X, Box.Min.Y}, {Box.Max.X, Box.Min.Y}, {Box.Max.X, Box.Max.Y}, {Box.Min.X, Box.Max.Y} };
				for (int32 p = 0; p < 5; ++p)
				{
					float H = 0.0f;
					if (TerrainHeightAt(static_cast<float>(Pts[p][0]), static_cast<float>(Pts[p][1]), H) && FMath::IsFinite(H))
					{
						bAnyKnown = true;
						MaxTerrainZ = FMath::Max(MaxTerrainZ, static_cast<double>(H));
					}
				}
			}
			bOutTerrainKnown = bAnyKnown;
			if (!bAnyKnown)
			{
				return true; // unknown terrain: treat as grounded (no runaway physics without terrain)
			}
			return LowestZ <= MaxTerrainZ + static_cast<double>(ToleranceCm);
		}

		bool ComputeBuoyancy(FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutSurfaceZcm)> WaterSurfaceAt, FVector* OutCentreOfBuoyancyLocalCm)
		{
			ExoBlocks::EnsureInit();
			double SubVol = 0.0;
			FVector WeightedCentre = FVector::ZeroVector;
			bool bAnyWater = false;
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				FBlockMassInfo Info;
				if (!Def || !GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				const FBox WB = ExoStructureOps::BlockWorldBounds(S, Block, Def);
				if (!WB.IsValid)
				{
					continue;
				}
				const FVector CentreWorld = WB.GetCenter();
				float SurfaceZ = 0.0f;
				if (!WaterSurfaceAt(static_cast<float>(CentreWorld.X), static_cast<float>(CentreWorld.Y), SurfaceZ) || !FMath::IsFinite(SurfaceZ))
				{
					continue;
				}
				const double Height = FMath::Max(1.0, WB.Max.Z - WB.Min.Z);
				const double Frac = FMath::Clamp((static_cast<double>(SurfaceZ) - WB.Min.Z) / Height, 0.0, 1.0);
				if (Frac <= 0.0)
				{
					continue;
				}
				bAnyWater = true;
				const double VSub = static_cast<double>(Info.BuoyancyVolumeCm3) * Frac;
				SubVol += VSub;
				WeightedCentre += Info.LocalCentreCm * VSub;
			}
			S.SubmergedVolumeCm3 = static_cast<float>(SubVol);
			S.SubmergedFraction = FMath::Clamp(static_cast<float>(SubVol / FMath::Max(1.0, static_cast<double>(S.BuoyancyVolumeCm3))), 0.0f, 1.0f);
			S.BuoyancyForceN = static_cast<float>(WaterDensityKgM3 * GravityMS2 * SubVol * 1.0e-6);
			S.GravityForceN = S.TotalMassKg * GravityMS2;
			S.NetForceN = S.BuoyancyForceN - S.GravityForceN;
			if (OutCentreOfBuoyancyLocalCm)
			{
				*OutCentreOfBuoyancyLocalCm = SubVol > 1.0e-6 ? WeightedCentre / SubVol : S.CenterOfMassLocalCm;
			}
			return bAnyWater;
		}

		void ClearBuoyancy(FExoStructure& S)
		{
			S.SubmergedVolumeCm3 = 0.0f;
			S.SubmergedFraction = 0.0f;
			S.BuoyancyForceN = 0.0f;
			S.GravityForceN = S.TotalMassKg * GravityMS2;
			S.NetForceN = 0.0f;
		}

		bool StepDynamicPhysics(FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, TFunctionRef<bool(float XCm, float YCm, float& OutSurfaceZcm)> WaterSurfaceAt, float Dt)
		{
			if (Dt <= 0.0f || S.Blocks.Num() == 0)
			{
				return false;
			}
			ExoBlocks::EnsureInit();
			RecomputeMassProperties(S);
			if (S.TotalMassKg <= 0.0f)
			{
				return false;
			}
			const FVector WorldUp(0.0, 0.0, 1.0);
			FVector CoBLocal = S.CenterOfMassLocalCm;
			const bool bAnyWater = ComputeBuoyancy(S, WaterSurfaceAt, &CoBLocal);
			const float Mass = FMath::Max(1.0f, S.TotalMassKg);
			const float SubFrac = FMath::Clamp(S.SubmergedFraction, 0.0f, 1.0f);

			// ---- linear: gravity + buoyancy along world Z, damping and quadratic water drag
			FVector Vel = S.LinearVelocity;
			Vel.Z += (S.NetForceN / Mass) * 100.0f * Dt; // N/kg = m/s^2 -> cm/s^2
			const float DampRate = FMath::Lerp(AirLinearDamping, WaterLinearDamping, SubFrac);
			Vel *= FMath::Exp(-DampRate * Dt);
			if (bAnyWater && SubFrac > 0.0f)
			{
				const float SpeedCmS = static_cast<float>(Vel.Size());
				if (SpeedCmS > 0.05f)
				{
					const float VSubM3 = FMath::Max(0.0f, S.SubmergedVolumeCm3) * 1.0e-6f;
					const float FullM3 = FMath::Max(1.0e-6f, S.BuoyancyVolumeCm3 * 1.0e-6f);
					// Bluff-body reference area ~ submerged volume^(2/3) (floored at 2 % of the full volume).
					const float ARefM2 = FMath::Pow(FMath::Max(VSubM3, 0.02f * FullM3), 2.0f / 3.0f);
					const float SpeedMs = SpeedCmS * 0.01f;
					const float DragN = 0.5f * WaterDensityKgM3 * WaterDragCoefficient * ARefM2 * SpeedMs * SpeedMs;
					const float DeltaSpeed = FMath::Min(SpeedCmS, (DragN / Mass) * 100.0f * Dt);
					Vel -= (Vel / SpeedCmS) * DeltaSpeed;
				}
			}
			if (Vel.ContainsNaN())
			{
				Vel = FVector::ZeroVector;
			}
			Vel = Vel.GetClampedToMaxSize(MaxLinearSpeedCmS);

			// ---- angular: buoyancy torque about the centre of mass + waterplane (metacentric) restoring torque
			FVector AngVelDeg = S.AngularVelocity; // world-space angular velocity vector, deg/s
			const FVector CoMWorld = S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm);
			if (bAnyWater && S.SubmergedVolumeCm3 > 0.0f && S.BuoyancyForceN > 0.0f)
			{
				float Inertia = 0.0f; // kg m^2
				for (const FExoBlockInstance& Block : S.Blocks)
				{
					const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
					FBlockMassInfo Info;
					if (Def && GetBlockMassInfo(S, Block, Def, Info) && Info.bPhysical)
					{
						const FVector Rm = (Info.LocalCentreCm - S.CenterOfMassLocalCm) * 0.01;
						const float Dm = static_cast<float>(Info.SizeCm.Size()) * 0.01f;
						Inertia += Info.MassKg * static_cast<float>(Rm.SizeSquared() + (Dm * Dm) / 6.0f);
					}
				}
				Inertia = FMath::Max(Inertia, 0.01f);
				const FVector CoBWorld = S.OriginCm + S.Rotation.RotateVector(CoBLocal);
				const FVector RBuoyM = (CoBWorld - CoMWorld) * 0.01;
				const FVector TorqueNm = FVector::CrossProduct(RBuoyM, FVector(0.0, 0.0, S.BuoyancyForceN));
				const FVector AlphaRad = TorqueNm / Inertia;
				AngVelDeg += AlphaRad * (180.0f / PI) * Dt;

				// Restoring toward upright: rotating by +TiltRad about (Up x WorldUp) maps Up onto WorldUp.
				const FVector Up = S.Rotation.RotateVector(WorldUp);
				const FVector TiltAxisRaw = FVector::CrossProduct(Up, WorldUp);
				const float SinTilt = static_cast<float>(TiltAxisRaw.Size());
				if (SinTilt > 1.0e-4f)
				{
					const float TiltRad = FMath::Atan2(SinTilt, static_cast<float>(Up.Z));
					const FVector AxisN = TiltAxisRaw / SinTilt;
					AngVelDeg += AxisN * (FMath::DegreesToRadians(MetacentricStiffness * TiltRad * SubFrac) * (180.0f / PI)) * Dt;
				}
			}
			const float AngDamp = FMath::Lerp(AirAngularDamping, WaterAngularDamping, SubFrac);
			AngVelDeg *= FMath::Exp(-AngDamp * Dt);
			if (AngVelDeg.ContainsNaN())
			{
				AngVelDeg = FVector::ZeroVector;
			}
			AngVelDeg = AngVelDeg.GetClampedToMaxSize(MaxAngularVelocityDegS);

			// ---- sleep: floating at equilibrium -> keep the structure dynamic but skip integration until disturbed
			const float SpeedCmS = static_cast<float>(Vel.Size());
			const float AngSpeedDeg = static_cast<float>(AngVelDeg.Size());
			if (bAnyWater && SubFrac > 0.02f && SpeedCmS < SleepLinearSpeedCmS && AngSpeedDeg < SleepAngularSpeedDegS && FMath::Abs(S.NetForceN) < SleepNetForceN)
			{
				S.LinearVelocity = FVector::ZeroVector;
				S.AngularVelocity = FVector::ZeroVector;
				return false;
			}

			// ---- integrate rotation about the centre of mass (world-space axis-angle), then translation
			FQuat DQ = FQuat::Identity;
			if (AngSpeedDeg > 1.0e-4f)
			{
				DQ = FQuat(AngVelDeg / AngSpeedDeg, FMath::DegreesToRadians(AngSpeedDeg) * Dt).GetNormalized();
			}
			const FVector CoMNow = S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm);
			FVector NewOrigin = CoMNow + DQ.RotateVector(S.OriginCm - CoMNow) + Vel * Dt;
			S.Rotation = (DQ * S.Rotation).GetNormalized();
			S.OriginCm = NewOrigin;

			// ---- tilt clamp relative to world up (rotate about the CoM back to MaxTiltDeg)
			{
				const FVector Up = S.Rotation.RotateVector(WorldUp);
				const float SinTilt = FMath::Sqrt(FMath::Max(0.0f, 1.0f - static_cast<float>(Up.Z) * static_cast<float>(Up.Z)));
				const float TiltRad = FMath::Atan2(SinTilt, static_cast<float>(Up.Z));
				const float MaxRad = FMath::DegreesToRadians(MaxTiltDeg);
				if (TiltRad > MaxRad)
				{
					const FVector Axis = FVector::CrossProduct(Up, WorldUp).GetSafeNormal();
					if (!Axis.IsNearlyZero())
					{
						const FQuat Fix(Axis, TiltRad - MaxRad);
						const FVector CoMFix = S.OriginCm + S.Rotation.RotateVector(S.CenterOfMassLocalCm);
						const FVector OldOrigin = S.OriginCm;
						S.Rotation = (Fix * S.Rotation).GetNormalized();
						S.OriginCm = CoMFix + Fix.RotateVector(OldOrigin - CoMFix);
						AngVelDeg *= 0.5f;
					}
				}
			}

			// ---- terrain collision: push the lowest block face up to the terrain, zero downward velocity, damp spin
			bool bTouched = false;
			{
				bool bHaveLow = false;
				double LowestZ = 0.0;
				FBox LowBox(ForceInit);
				for (const FExoBlockInstance& Block : S.Blocks)
				{
					if (Block.Progress == 0)
					{
						continue;
					}
					const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
					if (!Def)
					{
						continue;
					}
					const FBox WB = ExoStructureOps::BlockWorldBounds(S, Block, Def);
					if (!WB.IsValid)
					{
						continue;
					}
					if (!bHaveLow || WB.Min.Z < LowestZ)
					{
						bHaveLow = true;
						LowestZ = WB.Min.Z;
						LowBox = WB;
					}
				}
				if (bHaveLow)
				{
					const double CX = (LowBox.Min.X + LowBox.Max.X) * 0.5;
					const double CY = (LowBox.Min.Y + LowBox.Max.Y) * 0.5;
					const double Pts[5][2] = { {CX, CY}, {LowBox.Min.X, LowBox.Min.Y}, {LowBox.Max.X, LowBox.Min.Y}, {LowBox.Max.X, LowBox.Max.Y}, {LowBox.Min.X, LowBox.Max.Y} };
					bool bAnyTerrain = false;
					float MaxTerrainZ = -1.0e9f;
					for (int32 p = 0; p < 5; ++p)
					{
						float H = 0.0f;
						if (TerrainHeightAt(static_cast<float>(Pts[p][0]), static_cast<float>(Pts[p][1]), H) && FMath::IsFinite(H))
						{
							bAnyTerrain = true;
							MaxTerrainZ = FMath::Max(MaxTerrainZ, H);
						}
					}
					if (bAnyTerrain)
					{
						const double Penetration = static_cast<double>(MaxTerrainZ) - LowestZ;
						if (Penetration > 0.0)
						{
							S.OriginCm.Z += Penetration;
							if (Vel.Z < 0.0f)
							{
								Vel.Z = 0.0f;
							}
							AngVelDeg *= 0.25f;
							bTouched = true;
						}
						if (Penetration > -static_cast<double>(GroundToleranceCm))
						{
							bTouched = true; // resting on the terrain within tolerance
						}
					}
				}
			}

			if (S.OriginCm.ContainsNaN() || S.Rotation.ContainsNaN())
			{
				// Emergency guard (should never happen): drop velocities and stay put.
				S.LinearVelocity = FVector::ZeroVector;
				S.AngularVelocity = FVector::ZeroVector;
				return false;
			}
			S.LinearVelocity = Vel;
			S.AngularVelocity = AngVelDeg;
			return bTouched;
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
				const double ExpectZ = (V0 * 50.0 + V1 * 250.0) / (V0 + V1);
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
