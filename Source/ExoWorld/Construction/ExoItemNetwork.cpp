// ExoWorld Stage 5 — item port / conveyor (pipe) network simulation (pure logic on FExoStructure; server authoritative).
// Agent INDUSTRY. Called at ~10 Hz by UExoConstructionSubsystem AFTER ExoIndustrySim::TickStructure.
//
// Model summary:
//  - Item blocks = complete blocks with Def.bStoresItems || Def.bIsPipe. Pipes are conduits without storage.
//  - Ports: explicit Def.Ports when non-empty (CellOffset relative to block min cell, Dir = local structure axis;
//    neighbor cell = Block.Cell + CellOffset + Dir; requires CellOffset inside the block footprint), otherwise all 6 faces
//    of the block footprint (neighbor cell = boundary cell + Dir). Explicit ports that yield no valid face for the
//    current grid kind fall back to the all-face default (defensive).
//  - Two adjacent item blocks are physically linked when A exposes a face into B's cell and B exposes a reciprocal face
//    (Dir == -Dir, touching the same boundary cell of A) and at least one direction is allowed by the port flags
//    (A output -> B input and/or B output -> A input). Components are undirected (DSU, root = lowest block index).
//  - Item movement follows DIRECTED reachability (output port -> input port chains through pipes); with default all-face
//    ports every link is bidirectional.
//  - TickStructure is deterministic (block index / slot index order) and budgeted: at most MaxUnitsPerNetworkPerTick
//    item units are moved per item network per call (8 units @ 10 Hz = 80 items/s per network).

#include "Construction/ExoItemNetwork.h"
#include "Construction/ExoIndustryInternal.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoBlockRegistry.h"
#include "Stage4/ExoItemRegistry.h"

namespace
{
	using namespace ExoIndustryInternal;

	/** Per-network item-unit budget per TickStructure call (all transfers of one network share it). */
	constexpr int32 MaxUnitsPerNetworkPerTick = 8;

	// ------------------------------------------------------------------------------------------ ports
	struct FNetPort
	{
		FIntVector Dir = FIntVector(1, 0, 0);       // local structure-axis face direction (unit axis vector)
		FIntVector Neighbor = FIntVector::ZeroValue; // adjacent cell across the face (outside the block)
		bool bIn = true;                             // accepts items from the neighbor
		bool bOut = true;                            // sends items to the neighbor
		EExoItemFilter Filter = EExoItemFilter::All;
	};

	FORCEINLINE bool IsUnitAxis(const FIntVector& V)
	{
		return (FMath::Abs(V.X) + FMath::Abs(V.Y) + FMath::Abs(V.Z)) == 1;
	}

	FORCEINLINE FIntVector NegateIntVector(const FIntVector& V)
	{
		return FIntVector(-V.X, -V.Y, -V.Z);
	}

	FORCEINLINE bool IsIdentityQuat(const FQuat& Q)
	{
		return FMath::Abs(Q.X) < 1e-4 && FMath::Abs(Q.Y) < 1e-4 && FMath::Abs(Q.Z) < 1e-4;
	}

	/** Rotates a lattice axis direction by LocalRot and snaps the result to the dominant lattice axis. */
	FIntVector RotateDirToAxis(const FQuat& Rot, const FIntVector& Dir)
	{
		const FVector V = Rot.RotateVector(FVector((double)Dir.X, (double)Dir.Y, (double)Dir.Z));
		const double AX = FMath::Abs(V.X), AY = FMath::Abs(V.Y), AZ = FMath::Abs(V.Z);
		FIntVector Out(0, 0, 0);
		if (AX >= AY && AX >= AZ)
		{
			Out.X = V.X >= 0.0 ? 1 : -1;
		}
		else if (AY >= AZ)
		{
			Out.Y = V.Y >= 0.0 ? 1 : -1;
		}
		else
		{
			Out.Z = V.Z >= 0.0 ? 1 : -1;
		}
		return Out;
	}

	/**
	 * Maps an explicit port to the block after LocalRot (Stage 5.2 rotation-aware ports):
	 *  - Dir is transformed by LocalRot and rounded to the nearest lattice axis.
	 *  - The port cell is rotated about the block footprint centre; the resulting cell is clamped into the
	 *    footprint and onto the rotated face (boundary cell for the new Dir), so the port never falls outside
	 *    the footprint regardless of footprint shape/rotation (never bricks the block).
	 *  - For 1x1x1 blocks the cell offset stays the single cell (0,0,0).
	 */
	FIntVector RotatePortCell(const FQuat& Rot, const FIntVector& Size, const FIntVector& CellOffset, const FIntVector& NewDir)
	{
		const FVector Center(Size.X * 0.5, Size.Y * 0.5, Size.Z * 0.5);
		const FVector P(CellOffset.X + 0.5, CellOffset.Y + 0.5, CellOffset.Z + 0.5);
		const FVector R = Center + Rot.RotateVector(P - Center);
		FIntVector Cell(
			FMath::Clamp(FMath::FloorToInt(static_cast<float>(R.X)), 0, Size.X - 1),
			FMath::Clamp(FMath::FloorToInt(static_cast<float>(R.Y)), 0, Size.Y - 1),
			FMath::Clamp(FMath::FloorToInt(static_cast<float>(R.Z)), 0, Size.Z - 1));
		// Clamp onto the boundary face in the rotated direction.
		if (NewDir.X > 0) { Cell.X = Size.X - 1; } else if (NewDir.X < 0) { Cell.X = 0; }
		if (NewDir.Y > 0) { Cell.Y = Size.Y - 1; } else if (NewDir.Y < 0) { Cell.Y = 0; }
		if (NewDir.Z > 0) { Cell.Z = Size.Z - 1; } else if (NewDir.Z < 0) { Cell.Z = 0; }
		return Cell;
	}

	/**
	 * Port faces of an item block (see file header). Boundary cell of a face = Neighbor - Dir.
	 * Explicit port validity: CellOffset inside [0, Size) and Dir a unit axis vector.
	 * Block.LocalRot (Stage 5.2) rotates explicit ports; default all-face ports are symmetric and unchanged.
	 */
	void GetPortFaces(const FExoBlockInstance& Block, const FExoBlockDef& Def, int32 GridKind, TArray<FNetPort>& Out)
	{
		Out.Reset();
		const FIntVector Size = GetBlockSize(Def, GridKind);
		const bool bContainer = IsContainerDef(Def);

		if (Def.Ports.Num() > 0)
		{
			const bool bRotated = !IsIdentityQuat(Block.LocalRot);
			for (const FExoPortDef& Port : Def.Ports)
			{
				if (!IsUnitAxis(Port.Dir) || (!Port.bInput && !Port.bOutput))
				{
					continue;
				}
				if (Port.CellOffset.X < 0 || Port.CellOffset.Y < 0 || Port.CellOffset.Z < 0
					|| Port.CellOffset.X >= Size.X || Port.CellOffset.Y >= Size.Y || Port.CellOffset.Z >= Size.Z)
				{
					continue; // port outside the block footprint for this grid kind
				}
				FIntVector Dir = Port.Dir;
				FIntVector CellOffset = Port.CellOffset;
				if (bRotated)
				{
					Dir = RotateDirToAxis(Block.LocalRot, Port.Dir);
					if (!IsUnitAxis(Dir))
					{
						continue;
					}
					CellOffset = RotatePortCell(Block.LocalRot, Size, Port.CellOffset, Dir);
				}
				FNetPort P;
				P.Dir = Dir;
				P.Neighbor = Block.Cell + CellOffset + Dir;
				P.bIn = Port.bInput;
				P.bOut = Port.bOutput;
				P.Filter = (Port.Filter == EExoItemFilter::All && bContainer) ? Block.Filter : Port.Filter;
				Out.Add(P);
			}
			if (Out.Num() > 0)
			{
				return;
			}
			// Defensive: explicit ports that do not fit this grid kind -> all-face default (never brick the block).
			Out.Reset();
		}

		const EExoItemFilter Filter = bContainer ? Block.Filter : EExoItemFilter::All;
		auto AddDefaultFace = [&Out, &Block, Filter](const FIntVector& Dir, const FIntVector& BoundaryOffset)
		{
			FNetPort P;
			P.Dir = Dir;
			P.Neighbor = Block.Cell + BoundaryOffset + Dir;
			P.bIn = true;
			P.bOut = true;
			P.Filter = Filter;
			Out.Add(P);
		};
		AddDefaultFace(FIntVector(1, 0, 0), FIntVector(Size.X - 1, 0, 0));
		AddDefaultFace(FIntVector(-1, 0, 0), FIntVector(0, 0, 0));
		AddDefaultFace(FIntVector(0, 1, 0), FIntVector(0, Size.Y - 1, 0));
		AddDefaultFace(FIntVector(0, -1, 0), FIntVector(0, 0, 0));
		AddDefaultFace(FIntVector(0, 0, 1), FIntVector(0, 0, Size.Z - 1));
		AddDefaultFace(FIntVector(0, 0, -1), FIntVector(0, 0, 0));
	}

	// ------------------------------------------------------------------------------------------ filters & machine rules
	/**
	 * Container filter mapping (item category + id heuristics):
	 *  All        -> everything
	 *  Ores       -> Category Ore (fallback id ends with "_ore")
	 *  Ingots     -> Category Component whose id ends with "_ingot"
	 *  Components -> Category Component except ingots (gear, wire, circuit, motor, steel_plate, planks, ...)
	 *  Tools      -> Category Tool
	 *  Misc       -> Category Misc or Resource (soil, sand, stone, wood...), fallback: anything not ore/ingot
	 */
	bool PassesItemFilter(FName ItemId, EExoItemFilter Filter)
	{
		if (Filter == EExoItemFilter::All)
		{
			return !ItemId.IsNone();
		}
		if (ItemId.IsNone())
		{
			return false;
		}
		const FExoItemDef* Def = ExoItems::Find(ItemId);
		const FString IdStr = ItemId.ToString();
		const bool bKnown = (Def != nullptr);
		const bool bIngot = bKnown ? (Def->Category == EExoItemCategory::Component && IdStr.EndsWith(TEXT("_ingot"))) : IdStr.EndsWith(TEXT("_ingot"));
		const bool bOre = bKnown ? (Def->Category == EExoItemCategory::Ore) : IdStr.EndsWith(TEXT("_ore"));
		switch (Filter)
		{
		case EExoItemFilter::Ores:
			return bOre;
		case EExoItemFilter::Ingots:
			return bIngot;
		case EExoItemFilter::Components:
			return bKnown && Def->Category == EExoItemCategory::Component && !bIngot;
		case EExoItemFilter::Tools:
			return bKnown && Def->Category == EExoItemCategory::Tool;
		case EExoItemFilter::Misc:
			if (!bKnown)
			{
				return !bOre && !bIngot;
			}
			return Def->Category == EExoItemCategory::Misc || Def->Category == EExoItemCategory::Resource;
		default:
			return true;
		}
	}

	/**
	 * Maximum total count of ItemId the auto-supply may keep in a machine's InputItems (buffer limit).
	 * Returns -1 when the machine does not accept the item at all.
	 *  - Refiner: 2 x recipe InputCount per refinable ore (two batches buffered).
	 *  - Assembler: while the queue is non-empty only what the queued recipes still need (minus ingredients already
	 *    reserved by the in-progress cycle); when the queue is empty a small pre-buffer (largest single-recipe
	 *    requirement of that ingredient).
	 */
	int32 MachineInputLimit(const FExoBlockInstance& Block, const FExoBlockDef& Def, FName ItemId)
	{
		if (IsRefinerDef(Def))
		{
			const FExoMachineRecipe* R = ExoIndustry::FindRefinerRecipe(ItemId);
			return R ? 2 * FMath::Max(1, R->InputCount) : -1;
		}
		if (IsAssemblerDef(Def))
		{
			// Stage 5.2: only ingredients of recipes allowed for THIS machine (regular assembler rejects rare ingredients).
			if (!MachineAcceptsIngredient(Def, ItemId))
			{
				return -1;
			}
			TArray<FExoCraftIngredient> Ings;
			int32 Needed = 0;
			bool bAnyQueued = false;
			FName FrontId = NAME_None;
			for (int32 qi = 0; qi < Block.Queue.Num(); ++qi)
			{
				const FExoQueueItem& Q = Block.Queue[qi];
				if (Q.Count <= 0)
				{
					continue;
				}
				const FExoMachineRecipe* QR = ExoIndustry::FindRecipe(Q.RecipeId);
				if (!QR || !ExoIndustry::RecipeAllowedForBlock(Def, *QR))
				{
					continue;
				}
				if (!bAnyQueued)
				{
					FrontId = QR->Id;
					bAnyQueued = true;
				}
				ExoIndustry::GetRecipeIngredients(*QR, Ings);
				for (const FExoCraftIngredient& I : Ings)
				{
					if (I.ItemId == ItemId)
					{
						Needed += I.Count * Q.Count;
					}
				}
			}
			if (!bAnyQueued)
			{
				int32 PreBuffer = 0;
				const TArray<const FExoMachineRecipe*> Recipes = ExoIndustry::RecipesForBlock(Def);
				for (const FExoMachineRecipe* R : Recipes)
				{
					ExoIndustry::GetRecipeIngredients(*R, Ings);
					for (const FExoCraftIngredient& I : Ings)
					{
						if (I.ItemId == ItemId)
						{
							PreBuffer = FMath::Max(PreBuffer, I.Count);
						}
					}
				}
				return FMath::Max(1, PreBuffer);
			}
			// Ingredients of the in-progress cycle are consumed at cycle start -> already reserved, do not count them.
			if (!Block.CurrentRecipe.IsNone() && Block.CurrentRecipe == FrontId)
			{
				if (const FExoMachineRecipe* CR = ExoIndustry::FindRecipe(Block.CurrentRecipe))
				{
					ExoIndustry::GetRecipeIngredients(*CR, Ings);
					for (const FExoCraftIngredient& I : Ings)
					{
						if (I.ItemId == ItemId)
						{
							Needed -= I.Count;
						}
					}
				}
			}
			return FMath::Max(0, Needed);
		}
		return -1;
	}

	// ------------------------------------------------------------------------------------------ graph
	struct FNetGraph
	{
		int32 NumBlocks = 0;
		TArray<int32> ItemBlocks;              // ascending block indices of complete item blocks
		TArray<uint8> IsItem;                  // per block
		TArray<int32> Parent;                  // DSU parent per block (root = lowest block index of the component)
		TArray<TArray<FNetPort>> Ports;        // per block (item blocks only)
		TArray<TArray<int32>> OutAdj;          // per block: directed neighbors (this block may send to them)

		int32 Root(int32 X) const
		{
			while (Parent[X] != X)
			{
				X = Parent[X];
			}
			return X;
		}
	};

	/** Builds DSU components (undirected physical links) + directed output->input adjacency. */
	void BuildGraph(const FExoStructure& S, FNetGraph& G)
	{
		const int32 N = S.Blocks.Num();
		G.NumBlocks = N;
		G.ItemBlocks.Reset();
		G.IsItem.Init(0, N);
		G.Parent.SetNum(N);
		G.Ports.SetNum(N);
		G.OutAdj.SetNum(N);

		// Pass 1: collect item blocks + port faces.
		for (int32 i = 0; i < N; ++i)
		{
			G.Parent[i] = i;
			G.Ports[i].Reset();
			G.OutAdj[i].Reset();
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = FindBlockDef(B.DefId);
			if (!Def || !B.IsComplete() || !IsItemBlockDef(*Def))
			{
				continue;
			}
			G.IsItem[i] = 1;
			G.ItemBlocks.Add(i);
			GetPortFaces(B, *Def, S.GridKind, G.Ports[i]);
		}

		// Pass 2: adjacency via cell occupancy + reciprocal faces.
		for (const int32 A : G.ItemBlocks)
		{
			const FExoBlockInstance& BlockA = S.Blocks[A];
			for (const FNetPort& FA : G.Ports[A])
			{
				const int32* Found = S.CellToBlock.Find(FA.Neighbor);
				if (!Found)
				{
					continue;
				}
				const int32 B = *Found;
				if (B == A || B < 0 || B >= N || !G.IsItem[B])
				{
					continue;
				}
				const FIntVector BoundaryCellA = FA.Neighbor - FA.Dir;
				for (const FNetPort& FB : G.Ports[B])
				{
					if (FB.Dir != NegateIntVector(FA.Dir) || FB.Neighbor != BoundaryCellA)
					{
						continue;
					}
					const bool bAB = FA.bOut && FB.bIn;
					const bool bBA = FB.bOut && FA.bIn;
					if (!bAB && !bBA)
					{
						continue;
					}
					const int32 RA = G.Root(A);
					const int32 RB = G.Root(B);
					if (RA != RB)
					{
						if (RA < RB) G.Parent[RB] = RA; else G.Parent[RA] = RB;
					}
					if (bAB) G.OutAdj[A].AddUnique(B);
					if (bBA) G.OutAdj[B].AddUnique(A);
					break;
				}
			}
		}
	}

	/** Directed reachability from Source (BFS over output->input edges; includes Source itself). */
	TArray<uint8> ComputeReach(const FNetGraph& G, int32 Source)
	{
		TArray<uint8> Visited;
		Visited.Init(0, G.NumBlocks);
		TArray<int32> Queue;
		Queue.Reserve(G.ItemBlocks.Num());
		Visited[Source] = 1;
		Queue.Add(Source);
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			for (const int32 Next : G.OutAdj[Queue[Head]])
			{
				if (!Visited[Next])
				{
					Visited[Next] = 1;
					Queue.Add(Next);
				}
			}
		}
		return Visited;
	}

	/**
	 * Moves up to MaxUnits units from SrcStack (verifying destination capacity first) into Dst slots.
	 * No duplication / deletion: the amount added to Dst is exactly the amount removed from SrcStack.
	 */
	int32 PushFromStack(FExoItemStack& SrcStack, TArray<FExoItemStack>& Dst, int32 MaxUnits)
	{
		if (MaxUnits <= 0 || SrcStack.Count <= 0 || SrcStack.ItemId.IsNone())
		{
			return 0;
		}
		const FName Item = SrcStack.ItemId;
		const int32 Capacity = CapacityForItem(Dst, Item);
		const int32 Move = FMath::Min(SrcStack.Count, FMath::Min(Capacity, MaxUnits));
		if (Move <= 0)
		{
			return 0;
		}
		const int32 Added = AddItem(Dst, Item, Move);
		if (Added <= 0)
		{
			return 0;
		}
		SrcStack.Count -= Added;
		if (SrcStack.Count <= 0)
		{
			SrcStack.Count = 0;
			SrcStack.ItemId = NAME_None;
		}
		return Added;
	}

	/**
	 * Transfers within one connected item network, deterministic order, shared unit budget:
	 *  Phase A: machine OutputItems -> (1) machine InputItems that accept & still need the item, then
	 *                                   (2) containers whose Filter accepts the item and that have free space.
	 *  Phase B: container InputItems -> machine InputItems that accept & still need the item (buffer limited).
	 * Containers are never filled from containers; pipes are never sources/sinks (no storage).
	 */
	void ProcessNetwork(FExoStructure& S, const FNetGraph& G, const TArray<int32>& Members)
	{
		int32 Budget = MaxUnitsPerNetworkPerTick;
		const int32 NumMembers = Members.Num();
		if (NumMembers < 2)
		{
			return;
		}

		// Directed reachability matrix for this network (members only, indexed by block index).
		TArray<TArray<uint8>> Reach;
		Reach.SetNum(NumMembers);
		for (int32 i = 0; i < NumMembers; ++i)
		{
			Reach[i] = ComputeReach(G, Members[i]);
		}

		// ---------------- Phase A: machine outputs -> sinks
		for (int32 mi = 0; mi < NumMembers && Budget > 0; ++mi)
		{
			const int32 SrcIdx = Members[mi];
			FExoBlockInstance& SrcBlock = S.Blocks[SrcIdx];
			if (!SrcBlock.bEnabled || !SrcBlock.IsComplete())
			{
				continue;
			}
			const FExoBlockDef* SrcDef = FindBlockDef(SrcBlock.DefId);
			if (!SrcDef || !IsMachineDef(*SrcDef))
			{
				continue;
			}
			EnsureSlots(SrcBlock.OutputItems, FMath::Max(0, SrcDef->OutputSlots));
			const TArray<uint8>& SrcReach = Reach[mi];

			for (int32 SrcSlot = 0; SrcSlot < SrcBlock.OutputItems.Num() && Budget > 0; ++SrcSlot)
			{
				FExoItemStack& Stack = SrcBlock.OutputItems[SrcSlot];
				if (Stack.Count <= 0 || Stack.ItemId.IsNone())
				{
					continue;
				}
				const FName Item = Stack.ItemId;

				// (1) machine inputs that accept & need the item
				for (int32 di = 0; di < NumMembers && Budget > 0 && Stack.Count > 0; ++di)
				{
					if (di == mi)
					{
						continue;
					}
					const int32 DstIdx = Members[di];
					if (!SrcReach[DstIdx])
					{
						continue;
					}
					FExoBlockInstance& DstBlock = S.Blocks[DstIdx];
					if (!DstBlock.bEnabled || !DstBlock.IsComplete())
					{
						continue;
					}
					const FExoBlockDef* DstDef = FindBlockDef(DstBlock.DefId);
					if (!DstDef || !IsMachineDef(*DstDef))
					{
						continue;
					}
					const int32 Limit = MachineInputLimit(DstBlock, *DstDef, Item);
					if (Limit < 0)
					{
						continue;
					}
					EnsureSlots(DstBlock.InputItems, FMath::Max(0, DstDef->InputSlots));
					const int32 Room = Limit - CountItem(DstBlock.InputItems, Item);
					if (Room <= 0)
					{
						continue;
					}
					const int32 Want = FMath::Min(Room, FMath::Min(Stack.Count, Budget));
					Budget -= PushFromStack(Stack, DstBlock.InputItems, Want);
				}
				if (Stack.Count <= 0 || Stack.ItemId.IsNone())
				{
					continue;
				}

				// (2) containers with free space & a filter accepting the item
				for (int32 di = 0; di < NumMembers && Budget > 0 && Stack.Count > 0; ++di)
				{
					if (di == mi)
					{
						continue;
					}
					const int32 DstIdx = Members[di];
					if (!SrcReach[DstIdx])
					{
						continue;
					}
					FExoBlockInstance& DstBlock = S.Blocks[DstIdx];
					if (!DstBlock.bEnabled || !DstBlock.IsComplete())
					{
						continue;
					}
					const FExoBlockDef* DstDef = FindBlockDef(DstBlock.DefId);
					if (!DstDef || !IsContainerDef(*DstDef))
					{
						continue;
					}
					if (!PassesItemFilter(Item, DstBlock.Filter))
					{
						continue;
					}
					EnsureSlots(DstBlock.InputItems, FMath::Max(0, DstDef->InputSlots));
					const int32 Capacity = CapacityForItem(DstBlock.InputItems, Item);
					if (Capacity <= 0)
					{
						continue;
					}
					const int32 Want = FMath::Min(Capacity, FMath::Min(Stack.Count, Budget));
					Budget -= PushFromStack(Stack, DstBlock.InputItems, Want);
				}
			}
		}

		// ---------------- Phase B: containers -> machine inputs
		for (int32 ci = 0; ci < NumMembers && Budget > 0; ++ci)
		{
			const int32 SrcIdx = Members[ci];
			FExoBlockInstance& SrcBlock = S.Blocks[SrcIdx];
			if (!SrcBlock.bEnabled || !SrcBlock.IsComplete())
			{
				continue;
			}
			const FExoBlockDef* SrcDef = FindBlockDef(SrcBlock.DefId);
			if (!SrcDef || !IsContainerDef(*SrcDef))
			{
				continue;
			}
			EnsureSlots(SrcBlock.InputItems, FMath::Max(0, SrcDef->InputSlots));
			const TArray<uint8>& SrcReach = Reach[ci];

			for (int32 SrcSlot = 0; SrcSlot < SrcBlock.InputItems.Num() && Budget > 0; ++SrcSlot)
			{
				FExoItemStack& Stack = SrcBlock.InputItems[SrcSlot];
				if (Stack.Count <= 0 || Stack.ItemId.IsNone())
				{
					continue;
				}
				const FName Item = Stack.ItemId;

				for (int32 di = 0; di < NumMembers && Budget > 0 && Stack.Count > 0; ++di)
				{
					const int32 DstIdx = Members[di];
					if (DstIdx == SrcIdx || !SrcReach[DstIdx])
					{
						continue;
					}
					FExoBlockInstance& DstBlock = S.Blocks[DstIdx];
					if (!DstBlock.bEnabled || !DstBlock.IsComplete())
					{
						continue;
					}
					const FExoBlockDef* DstDef = FindBlockDef(DstBlock.DefId);
					if (!DstDef || !IsMachineDef(*DstDef))
					{
						continue;
					}
					const int32 Limit = MachineInputLimit(DstBlock, *DstDef, Item);
					if (Limit < 0)
					{
						continue;
					}
					EnsureSlots(DstBlock.InputItems, FMath::Max(0, DstDef->InputSlots));
					const int32 Room = Limit - CountItem(DstBlock.InputItems, Item);
					if (Room <= 0)
					{
						continue;
					}
					const int32 Want = FMath::Min(Room, FMath::Min(Stack.Count, Budget));
					Budget -= PushFromStack(Stack, DstBlock.InputItems, Want);
				}
			}
		}
	}
}

// ------------------------------------------------------------------------------------------------ public API
namespace ExoItemNetwork
{
	bool AreBlocksConnected(const FExoStructure& S, int32 BlockIndexA, int32 BlockIndexB)
	{
		if (!S.Blocks.IsValidIndex(BlockIndexA) || !S.Blocks.IsValidIndex(BlockIndexB))
		{
			return false;
		}
		FNetGraph G;
		BuildGraph(S, G);
		if (!G.IsItem[BlockIndexA] || !G.IsItem[BlockIndexB])
		{
			return false;
		}
		return G.Root(BlockIndexA) == G.Root(BlockIndexB);
	}

	bool BlockAcceptsItem(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef& Def, FName ItemId)
	{
		if (ItemId.IsNone() || !Block.IsComplete() || !Def.bStoresItems)
		{
			return false;
		}
		if (IsRefinerDef(Def))
		{
			return ExoIndustry::FindRefinerRecipe(ItemId) != nullptr;
		}
		if (IsAssemblerDef(Def))
		{
			// Stage 5.2: advanced assembler accepts rare ingredients; regular assembler rejects them.
			return MachineAcceptsIngredient(Def, ItemId);
		}
		if (IsContainerDef(Def))
		{
			return PassesItemFilter(ItemId, Block.Filter);
		}
		return false;
	}

	void TickStructure(FExoStructure& S, float Dt)
	{
		// Movement is budget based (not time scaled); Dt is accepted for tick-signature symmetry.
		(void)Dt;
		if (S.Blocks.Num() == 0)
		{
			return;
		}

		// Make sure live inventories of item blocks own their defined slot counts (grow only, never shrink/drop items).
		for (FExoBlockInstance& B : S.Blocks)
		{
			if (!B.IsComplete())
			{
				continue;
			}
			const FExoBlockDef* Def = FindBlockDef(B.DefId);
			if (!Def || !IsItemBlockDef(*Def))
			{
				continue;
			}
			if (Def->bIsPipe && !Def->bStoresItems)
			{
				continue; // pure conduit: no storage slots
			}
			EnsureSlots(B.InputItems, FMath::Max(0, Def->InputSlots));
			EnsureSlots(B.OutputItems, FMath::Max(0, Def->OutputSlots));
		}

		FNetGraph G;
		BuildGraph(S, G);
		if (G.ItemBlocks.Num() < 2)
		{
			return;
		}

		// Group members per component (ascending block index inside each group).
		TMap<int32, TArray<int32>> Networks;
		for (const int32 Idx : G.ItemBlocks)
		{
			Networks.FindOrAdd(G.Root(Idx)).Add(Idx);
		}

		// Components are processed in ascending root (== lowest block index) order.
		TSet<int32> ProcessedRoots;
		for (const int32 Idx : G.ItemBlocks)
		{
			const int32 R = G.Root(Idx);
			if (ProcessedRoots.Contains(R))
			{
				continue;
			}
			ProcessedRoots.Add(R);
			if (const TArray<int32>* Members = Networks.Find(R))
			{
				ProcessNetwork(S, G, *Members);
			}
		}
	}
}

// ------------------------------------------------------------------------------------------------ self-tests
namespace
{
	using namespace ExoItemNetwork;

	struct FNetTestScope
	{
		TArray<FString>& Pass;
		TArray<FString>& Fail;
		int32 Count = 0;

		FNetTestScope(TArray<FString>& InPass, TArray<FString>& InFail) : Pass(InPass), Fail(InFail)
		{
			ExoIndustryInternal::ClearTestBlockDefs();
		}
		~FNetTestScope()
		{
			ExoIndustryInternal::ClearTestBlockDefs();
		}
		void Check(bool bCondition, const TCHAR* Name)
		{
			++Count;
			FString Line = FString::Printf(TEXT("ItemNetwork: %s"), Name);
			if (bCondition)
			{
				Pass.Add(Line);
			}
			else
			{
				Fail.Add(Line);
			}
		}
	};

	FExoBlockDef MakeNetDef(const TCHAR* Id, EExoBlockFamily Family, bool bStores, bool bPipe, int32 InputSlots, int32 OutputSlots, FIntVector Size = FIntVector(1, 1, 1))
	{
		FExoBlockDef D;
		D.Id = FName(Id);
		D.NameRu = Id;
		D.NameEn = Id;
		D.Family = Family;
		D.Category = (Family == EExoBlockFamily::Refiner || Family == EExoBlockFamily::Assembler || Family == EExoBlockFamily::AssemblerAdvanced)
			? EExoBlockCategory::Production : EExoBlockCategory::Storage;
		D.SizeCellsBig = Size;
		D.SizeCellsSmall = Size;
		D.bFunctional = true;
		D.bConductive = true;
		D.bStoresItems = bStores;
		D.bIsPipe = bPipe;
		D.bConsumesPower = Family == EExoBlockFamily::Refiner || Family == EExoBlockFamily::Assembler || Family == EExoBlockFamily::AssemblerAdvanced;
		D.InputSlots = InputSlots;
		D.OutputSlots = OutputSlots;
		D.DefaultFilter = EExoItemFilter::All;
		return D;
	}

	FExoPortDef MakeNetPort(FIntVector Offset, FIntVector Dir, bool bIn, bool bOut, EExoItemFilter Filter = EExoItemFilter::All)
	{
		FExoPortDef P;
		P.CellOffset = Offset;
		P.Dir = Dir;
		P.Filter = Filter;
		P.bInput = bIn;
		P.bOutput = bOut;
		return P;
	}

	const TCHAR* const TestBoxId = TEXT("utest_n_box");
	const TCHAR* const TestPipeId = TEXT("utest_n_pipe");
	const TCHAR* const TestRefId = TEXT("utest_n_ref");
	const TCHAR* const TestAsmId = TEXT("utest_n_asm");
	const TCHAR* const TestAdvAsmId = TEXT("utest_n_asm_advanced"); // advanced assembler 12/6 slots
	const TCHAR* const TestOutPxId = TEXT("utest_n_out_px");     // container storage, single output port +X
	const TCHAR* const TestInMxId = TEXT("utest_n_in_mx");       // container storage, single input port -X
	const TCHAR* const TestInPxId = TEXT("utest_n_in_px");       // container storage, single input port +X
	const TCHAR* const TestBothPxId = TEXT("utest_n_both_px");   // container storage, single bidirectional port +X
	const TCHAR* const TestBothMxId = TEXT("utest_n_both_mx");   // container storage, single bidirectional port -X
	const TCHAR* const TestSrcOutId = TEXT("utest_n_src_out");   // machine, single output port +X
	const TCHAR* const TestSrcOut2Id = TEXT("utest_n_src_out2"); // machine 2x1x1, single output port +X on boundary cell (1,0,0)
	const TCHAR* const TestDstInId = TEXT("utest_n_dst_in");     // container, single input port -X
	const TCHAR* const TestBadPortId = TEXT("utest_n_badport");  // container with out-of-bounds explicit port
	const TCHAR* const TestSolidId = TEXT("utest_n_solid");      // non-item block

	void RegisterNetTestDefs()
	{
		ExoIndustryInternal::ClearTestBlockDefs();
		ExoIndustryInternal::SetTestBlockDef(MakeNetDef(TestBoxId, EExoBlockFamily::Container, true, false, 27, 0));
		ExoIndustryInternal::SetTestBlockDef(MakeNetDef(TestPipeId, EExoBlockFamily::Pipe, false, true, 0, 0));
		ExoIndustryInternal::SetTestBlockDef(MakeNetDef(TestRefId, EExoBlockFamily::Refiner, true, false, 6, 4));
		ExoIndustryInternal::SetTestBlockDef(MakeNetDef(TestAsmId, EExoBlockFamily::Assembler, true, false, 8, 4));
		ExoIndustryInternal::SetTestBlockDef(MakeNetDef(TestAdvAsmId, EExoBlockFamily::AssemblerAdvanced, true, false, 12, 6));
		ExoIndustryInternal::SetTestBlockDef(MakeNetDef(TestSolidId, EExoBlockFamily::Block, false, false, 0, 0));

		{
			FExoBlockDef D = MakeNetDef(TestOutPxId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(1, 0, 0), false, true));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestInMxId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(-1, 0, 0), true, false));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestInPxId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(1, 0, 0), true, false));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestBothPxId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(1, 0, 0), true, true));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestBothMxId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(-1, 0, 0), true, true));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestSrcOutId, EExoBlockFamily::Assembler, true, false, 2, 2);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(1, 0, 0), false, true));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestSrcOut2Id, EExoBlockFamily::Assembler, true, false, 2, 2, FIntVector(2, 1, 1));
			D.Ports.Add(MakeNetPort(FIntVector(1, 0, 0), FIntVector(1, 0, 0), false, true));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestDstInId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(0, 0, 0), FIntVector(-1, 0, 0), true, false));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
		{
			FExoBlockDef D = MakeNetDef(TestBadPortId, EExoBlockFamily::Container, true, false, 4, 0);
			D.Ports.Add(MakeNetPort(FIntVector(5, 0, 0), FIntVector(1, 0, 0), true, true));
			ExoIndustryInternal::SetTestBlockDef(D);
		}
	}

	int32 AddNetBlock(FExoStructure& S, const TCHAR* DefId, FIntVector Cell, int32 Progress = 100, bool bEnabled = true, const FQuat& LocalRot = FQuat::Identity)
	{
		const FExoBlockDef* Def = ExoIndustryInternal::FindBlockDef(FName(DefId));
		FExoBlockInstance B;
		B.Index = S.Blocks.Num();
		B.DefId = FName(DefId);
		B.Cell = Cell;
		B.LocalRot = LocalRot;
		B.Progress = (uint8)FMath::Clamp(Progress, 0, 100);
		B.bEnabled = bEnabled;
		if (Def)
		{
			const FIntVector Size = ExoIndustryInternal::GetBlockSize(*Def, S.GridKind);
			B.InputItems.SetNum(FMath::Max(0, Def->InputSlots));
			B.OutputItems.SetNum(FMath::Max(0, Def->OutputSlots));
			for (int32 dx = 0; dx < Size.X; ++dx)
			{
				for (int32 dy = 0; dy < Size.Y; ++dy)
				{
					for (int32 dz = 0; dz < Size.Z; ++dz)
					{
						S.CellToBlock.Add(B.Cell + FIntVector(dx, dy, dz), B.Index);
					}
				}
			}
		}
		S.Blocks.Add(B);
		return B.Index;
	}

	void PutNetStack(FExoStructure& S, int32 BlockIdx, bool bOutput, int32 Slot, FName Item, int32 Count)
	{
		TArray<FExoItemStack>& Arr = bOutput ? S.Blocks[BlockIdx].OutputItems : S.Blocks[BlockIdx].InputItems;
		if (Arr.Num() <= Slot)
		{
			Arr.SetNum(Slot + 1);
		}
		Arr[Slot].ItemId = Item;
		Arr[Slot].Count = Count;
	}

	void AddNetQueue(FExoStructure& S, int32 BlockIdx, const TCHAR* RecipeId, int32 Count)
	{
		FExoQueueItem Q;
		Q.RecipeId = FName(RecipeId);
		Q.Count = Count;
		S.Blocks[BlockIdx].Queue.Add(Q);
	}

	void NetTicks(FExoStructure& S, int32 Ticks)
	{
		for (int32 i = 0; i < Ticks; ++i)
		{
			ExoItemNetwork::TickStructure(S, 0.1f);
		}
	}

	int32 InSlots(const FExoStructure& S, int32 BlockIdx, FName Item)
	{
		return ExoIndustryInternal::CountItem(S.Blocks[BlockIdx].InputItems, Item);
	}

	int32 OutSlots(const FExoStructure& S, int32 BlockIdx, FName Item)
	{
		return ExoIndustryInternal::CountItem(S.Blocks[BlockIdx].OutputItems, Item);
	}

	int32 TotalInStructure(const FExoStructure& S, FName Item)
	{
		int32 Total = 0;
		for (const FExoBlockInstance& B : S.Blocks)
		{
			Total += ExoIndustryInternal::CountItem(B.InputItems, Item);
			Total += ExoIndustryInternal::CountItem(B.OutputItems, Item);
		}
		return Total;
	}

	bool SlotsWithinMaxStack(const TArray<FExoItemStack>& Slots)
	{
		for (const FExoItemStack& St : Slots)
		{
			if (St.Count > ExoIndustryInternal::GetMaxStack(St.ItemId))
			{
				return false;
			}
		}
		return true;
	}
}

namespace ExoItemNetwork
{
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		FNetTestScope T(OutPass, OutFail);
		ExoIndustry::EnsureInit();
		RegisterNetTestDefs();

		// ============================================================== default all-face ports / connectivity
		{
			FExoStructure S;
			const int32 A = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 B = AddNetBlock(S, TestBoxId, FIntVector(1, 0, 0));
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(3, 0, 0));
			const int32 D = AddNetBlock(S, TestBoxId, FIntVector(4, 1, 0)); // diagonal / edge-only to C
			const int32 E = AddNetBlock(S, TestBoxId, FIntVector(0, 2, 0), 50); // incomplete
			const int32 F = AddNetBlock(S, TestBoxId, FIntVector(0, 3, 0));
			T.Check(AreBlocksConnected(S, A, B) && AreBlocksConnected(S, A, A) && !AreBlocksConnected(S, A, C),
				TEXT("default all-face ports: adjacent containers connected, separated containers not"));
			T.Check(!AreBlocksConnected(S, C, D) && !AreBlocksConnected(S, A, E) && !AreBlocksConnected(S, A, F) && !AreBlocksConnected(S, A, -1) && !AreBlocksConnected(S, A, 999),
				TEXT("diagonal / incomplete / out-of-range blocks are not connected"));
		}
		{
			// incomplete block neither connects, stores nor sources
			FExoStructure S;
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(0, 0, 0));
			const int32 B = AddNetBlock(S, TestBoxId, FIntVector(1, 0, 0), 50);
			S.Blocks[R].OutputItems[0].ItemId = FName(TEXT("iron_ingot"));
			S.Blocks[R].OutputItems[0].Count = 3;
			NetTicks(S, 3);
			const bool bBlocked = InSlots(S, B, TEXT("iron_ingot")) == 0 && OutSlots(S, R, TEXT("iron_ingot")) == 3;
			S.Blocks[B].Progress = 100;
			NetTicks(S, 2);
			T.Check(bBlocked && InSlots(S, B, TEXT("iron_ingot")) == 3 && OutSlots(S, R, TEXT("iron_ingot")) == 0,
				TEXT("incomplete container does not connect or store; completed container receives machine output"));
		}

		// ============================================================== pipes, buffers, filters
		{
			FExoStructure S;
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 P = AddNetBlock(S, TestPipeId, FIntVector(1, 0, 0));
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(2, 0, 0));
			PutNetStack(S, C, false, 0, TEXT("iron_ore"), 5);
			NetTicks(S, 4);
			const bool bPipeEmpty = ExoIndustryInternal::CountAllItems(S.Blocks[P].InputItems) == 0 && ExoIndustryInternal::CountAllItems(S.Blocks[P].OutputItems) == 0;
			T.Check(AreBlocksConnected(S, C, R) && bPipeEmpty && InSlots(S, R, TEXT("iron_ore")) == 4 && InSlots(S, C, TEXT("iron_ore")) == 1 && TotalInStructure(S, TEXT("iron_ore")) == 5,
				TEXT("pipe passes ore container -> refiner without storing; refiner buffer limit 4; total preserved"));
		}
		{
			FExoStructure S;
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(0, 0, 0));
			const int32 P = AddNetBlock(S, TestPipeId, FIntVector(1, 0, 0));
			const int32 D = AddNetBlock(S, TestBoxId, FIntVector(2, 0, 0));
			PutNetStack(S, R, true, 0, TEXT("iron_ingot"), 2);
			S.Blocks[D].Filter = EExoItemFilter::Ores;
			NetTicks(S, 3);
			const bool bRejected = OutSlots(S, R, TEXT("iron_ingot")) == 2 && InSlots(S, D, TEXT("iron_ingot")) == 0;
			S.Blocks[D].Filter = EExoItemFilter::Ingots;
			NetTicks(S, 2);
			T.Check(bRejected && InSlots(S, D, TEXT("iron_ingot")) == 2 && OutSlots(S, R, TEXT("iron_ingot")) == 0 && TotalInStructure(S, TEXT("iron_ingot")) == 2,
				TEXT("container filter: Ores rejects ingots from machine output, Ingots accepts them across a pipe"));
		}
		{
			// Filter mapping via BlockAcceptsItem
			FExoStructure S;
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			FExoBlockInstance& Blk = S.Blocks[C];
			const FExoBlockDef* Def = ExoIndustryInternal::FindBlockDef(FName(TestBoxId));
			auto Accepts = [&](EExoItemFilter Filter, const TCHAR* Item)
			{
				Blk.Filter = Filter;
				return BlockAcceptsItem(S, Blk, *Def, FName(Item));
			};
			const bool bAll = Accepts(EExoItemFilter::All, TEXT("iron_ore")) && Accepts(EExoItemFilter::All, TEXT("iron_ingot")) && Accepts(EExoItemFilter::All, TEXT("steel_plate")) && Accepts(EExoItemFilter::All, TEXT("tool_axe")) && Accepts(EExoItemFilter::All, TEXT("stone"));
			const bool bOres = Accepts(EExoItemFilter::Ores, TEXT("iron_ore")) && Accepts(EExoItemFilter::Ores, TEXT("philonite_ore")) && !Accepts(EExoItemFilter::Ores, TEXT("iron_ingot")) && !Accepts(EExoItemFilter::Ores, TEXT("stone"));
			const bool bIngots = Accepts(EExoItemFilter::Ingots, TEXT("iron_ingot")) && Accepts(EExoItemFilter::Ingots, TEXT("gold_ingot")) && !Accepts(EExoItemFilter::Ingots, TEXT("steel_plate")) && !Accepts(EExoItemFilter::Ingots, TEXT("iron_ore"));
			const bool bComponents = Accepts(EExoItemFilter::Components, TEXT("steel_plate")) && Accepts(EExoItemFilter::Components, TEXT("gear")) && Accepts(EExoItemFilter::Components, TEXT("wire")) && Accepts(EExoItemFilter::Components, TEXT("circuit")) && Accepts(EExoItemFilter::Components, TEXT("motor")) && !Accepts(EExoItemFilter::Components, TEXT("iron_ingot")) && !Accepts(EExoItemFilter::Components, TEXT("tool_axe"));
			const bool bTools = Accepts(EExoItemFilter::Tools, TEXT("tool_axe")) && Accepts(EExoItemFilter::Tools, TEXT("tool_pickaxe")) && !Accepts(EExoItemFilter::Tools, TEXT("iron_ingot"));
			const bool bMisc = Accepts(EExoItemFilter::Misc, TEXT("stone")) && Accepts(EExoItemFilter::Misc, TEXT("wood_log")) && !Accepts(EExoItemFilter::Misc, TEXT("iron_ingot")) && !Accepts(EExoItemFilter::Misc, TEXT("iron_ore")) && !Accepts(EExoItemFilter::Misc, TEXT("tool_axe"));
			Blk.Filter = EExoItemFilter::All;
			T.Check(bAll && bOres && bIngots, TEXT("container filters: All, Ores, Ingots classify correctly"));
			T.Check(bComponents && bTools && bMisc, TEXT("container filters: Components (non-ingot components), Tools, Misc (incl. resources) classify correctly"));
		}
		{
			// machine acceptance rules + pipe + incomplete
			FExoStructure S;
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(0, 0, 0));
			const int32 A = AddNetBlock(S, TestAsmId, FIntVector(2, 0, 0));
			const int32 P = AddNetBlock(S, TestPipeId, FIntVector(4, 0, 0));
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(5, 0, 0), 30);
			const FExoBlockDef* RDef = ExoIndustryInternal::FindBlockDef(FName(TestRefId));
			const FExoBlockDef* ADef = ExoIndustryInternal::FindBlockDef(FName(TestAsmId));
			const FExoBlockDef* PDef = ExoIndustryInternal::FindBlockDef(FName(TestPipeId));
			const FExoBlockDef* CDef = ExoIndustryInternal::FindBlockDef(FName(TestBoxId));
			const bool bRefiner = BlockAcceptsItem(S, S.Blocks[R], *RDef, FName(TEXT("iron_ore"))) && BlockAcceptsItem(S, S.Blocks[R], *RDef, FName(TEXT("gold_ore")))
				&& !BlockAcceptsItem(S, S.Blocks[R], *RDef, FName(TEXT("iron_ingot"))) && !BlockAcceptsItem(S, S.Blocks[R], *RDef, FName(TEXT("gear"))) && !BlockAcceptsItem(S, S.Blocks[R], *RDef, FName(TEXT("stone")));
			const bool bAsm = BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("iron_ingot"))) && BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("copper_ingot")))
				&& BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("gold_ingot"))) && BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("wire")))
				&& BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("gear"))) && BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("steel_plate")))
				&& !BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("iron_ore"))) && !BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("circuit"))) && !BlockAcceptsItem(S, S.Blocks[A], *ADef, FName(TEXT("motor")));
			const bool bPipe = !BlockAcceptsItem(S, S.Blocks[P], *PDef, FName(TEXT("iron_ore"))) && !BlockAcceptsItem(S, S.Blocks[P], *PDef, FName(TEXT("iron_ingot")));
			const bool bIncomplete = !BlockAcceptsItem(S, S.Blocks[C], *CDef, FName(TEXT("iron_ore")));
			S.Blocks[C].Progress = 100;
			const bool bComplete = BlockAcceptsItem(S, S.Blocks[C], *CDef, FName(TEXT("iron_ore")));
			T.Check(bRefiner && bAsm, TEXT("BlockAcceptsItem: refiner accepts ores only, assembler accepts recipe ingredients only"));
			T.Check(bPipe && bIncomplete && bComplete, TEXT("BlockAcceptsItem: pipes are not storage, incomplete blocks accept nothing"));
		}

		// ============================================================== machine -> machine, assembler supply
		{
			FExoStructure S;
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(0, 0, 0));
			const int32 A = AddNetBlock(S, TestAsmId, FIntVector(1, 0, 0));
			PutNetStack(S, R, true, 0, TEXT("iron_ingot"), 2);
			AddNetQueue(S, A, TEXT("asm_gear"), 1);
			NetTicks(S, 4);
			const bool bFirst = InSlots(S, A, TEXT("iron_ingot")) == 1 && OutSlots(S, R, TEXT("iron_ingot")) == 1;
			AddNetQueue(S, A, TEXT("asm_steel_plate"), 1); // now needs 1 (gear) + 2 (steel) = 3 ingots, has 1
			NetTicks(S, 3);
			T.Check(bFirst && InSlots(S, A, TEXT("iron_ingot")) == 2 && OutSlots(S, R, TEXT("iron_ingot")) == 0 && TotalInStructure(S, TEXT("iron_ingot")) == 2,
				TEXT("machine output feeds assembler input up to the queued need (gear: 1 ingot, +steel_plate: 2 more)"));
		}
		{
			FExoStructure S;
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 P = AddNetBlock(S, TestPipeId, FIntVector(1, 0, 0));
			const int32 A = AddNetBlock(S, TestAsmId, FIntVector(2, 0, 0));
			PutNetStack(S, C, false, 0, TEXT("gear"), 1);
			PutNetStack(S, C, false, 1, TEXT("copper_coil"), 1);
			PutNetStack(S, C, false, 2, TEXT("steel_plate"), 1);
			PutNetStack(S, C, false, 3, TEXT("iron_ingot"), 5);
			AddNetQueue(S, A, TEXT("asm_motor"), 1);
			NetTicks(S, 8);
			const bool bSupply = InSlots(S, A, TEXT("gear")) == 1 && InSlots(S, A, TEXT("copper_coil")) == 1 && InSlots(S, A, TEXT("steel_plate")) == 1
				&& InSlots(S, A, TEXT("iron_ingot")) == 0 && InSlots(S, C, TEXT("gear")) == 0 && InSlots(S, C, TEXT("copper_coil")) == 0
				&& InSlots(S, C, TEXT("steel_plate")) == 0 && InSlots(S, C, TEXT("iron_ingot")) == 5
				&& ExoIndustryInternal::CountAllItems(S.Blocks[P].InputItems) == 0;
			// Simulated assembler product -> network pushes it back into the container through the pipe
			PutNetStack(S, A, true, 0, TEXT("motor"), 1);
			NetTicks(S, 3);
			T.Check(bSupply && InSlots(S, C, TEXT("motor")) == 1 && OutSlots(S, A, TEXT("motor")) == 0 && InSlots(S, A, TEXT("copper_coil")) == 1,
				TEXT("asm_motor ingredients supplied across a pipe (unneeded iron stays), motor output pushed back to container"));
		}

		// ============================================================== budget, MaxStack, full container
		{
			FExoStructure S;
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 A = AddNetBlock(S, TestAsmId, FIntVector(1, 0, 0));
			PutNetStack(S, C, false, 0, TEXT("iron_ingot"), 50);
			AddNetQueue(S, A, TEXT("asm_gear"), 50);
			// independent second network far away
			const int32 C2 = AddNetBlock(S, TestBoxId, FIntVector(10, 0, 0));
			const int32 A2 = AddNetBlock(S, TestAsmId, FIntVector(11, 0, 0));
			PutNetStack(S, C2, false, 0, TEXT("iron_ingot"), 50);
			AddNetQueue(S, A2, TEXT("asm_gear"), 50);
			NetTicks(S, 1);
			const bool bTick1 = InSlots(S, A, TEXT("iron_ingot")) == 8 && InSlots(S, C, TEXT("iron_ingot")) == 42 && TotalInStructure(S, TEXT("iron_ingot")) == 100;
			const bool bSecondNet = InSlots(S, A2, TEXT("iron_ingot")) == 8 && InSlots(S, C2, TEXT("iron_ingot")) == 42;
			NetTicks(S, 1);
			const bool bTick2 = InSlots(S, A, TEXT("iron_ingot")) == 16 && InSlots(S, C, TEXT("iron_ingot")) == 34;
			NetTicks(S, 12);
			T.Check(bTick1 && bTick2, TEXT("budget: 8 units per network per tick (8 -> 16), second network gets its own budget"));
			T.Check(bSecondNet && InSlots(S, A, TEXT("iron_ingot")) == 50 && InSlots(S, C, TEXT("iron_ingot")) == 0 && InSlots(S, A2, TEXT("iron_ingot")) == 50 && TotalInStructure(S, TEXT("iron_ingot")) == 100,
				TEXT("budget refills over ticks to the queued need (50) with no duplication"));
		}
		{
			FExoStructure S;
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 A = AddNetBlock(S, TestAsmId, FIntVector(1, 0, 0));
			PutNetStack(S, C, false, 0, TEXT("wire"), 10);
			PutNetStack(S, A, false, 0, TEXT("wire"), 95);
			AddNetQueue(S, A, TEXT("asm_circuit"), 100); // needs 200 wire + 100 gold_ingot
			NetTicks(S, 6);
			const TArray<FExoItemStack>& AIn = S.Blocks[A].InputItems;
			T.Check(AIn.Num() >= 2 && AIn[0].ItemId == FName(TEXT("wire")) && AIn[0].Count == 99 && AIn[1].ItemId == FName(TEXT("wire")) && AIn[1].Count == 6
				&& InSlots(S, A, TEXT("wire")) == 105 && InSlots(S, C, TEXT("wire")) == 0 && SlotsWithinMaxStack(AIn),
				TEXT("MaxStack respected: 95 + 10 wire spills into a second slot (99 + 6), never above MaxStack"));
		}
		{
			FExoStructure S;
			const int32 D = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(1, 0, 0));
			for (int32 Slot = 0; Slot < S.Blocks[D].InputItems.Num(); ++Slot)
			{
				PutNetStack(S, D, false, Slot, TEXT("stone"), 99);
			}
			PutNetStack(S, R, true, 0, TEXT("iron_ingot"), 3);
			NetTicks(S, 3);
			const bool bBlocked = OutSlots(S, R, TEXT("iron_ingot")) == 3 && InSlots(S, D, TEXT("iron_ingot")) == 0 && InSlots(S, D, TEXT("stone")) == 27 * 99;
			S.Blocks[D].InputItems[5].Clear();
			NetTicks(S, 2);
			T.Check(bBlocked && InSlots(S, D, TEXT("iron_ingot")) == 3 && OutSlots(S, R, TEXT("iron_ingot")) == 0 && InSlots(S, D, TEXT("stone")) == 26 * 99,
				TEXT("full container: machine output waits, then fills the freed slot (capacity checked)"));
		}

		// ============================================================== chain & conservation
		{
			FExoStructure S;
			const int32 C1 = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 P1 = AddNetBlock(S, TestPipeId, FIntVector(1, 0, 0));
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(2, 0, 0));
			const int32 P2 = AddNetBlock(S, TestPipeId, FIntVector(3, 0, 0));
			const int32 C2 = AddNetBlock(S, TestBoxId, FIntVector(4, 0, 0));
			PutNetStack(S, C1, false, 0, TEXT("iron_ore"), 10);
			PutNetStack(S, C1, false, 1, TEXT("copper_ore"), 3);
			PutNetStack(S, R, true, 0, TEXT("iron_ingot"), 4);
			const int32 BeforeOre = TotalInStructure(S, TEXT("iron_ore"));
			const int32 BeforeCopper = TotalInStructure(S, TEXT("copper_ore"));
			const int32 BeforeIngot = TotalInStructure(S, TEXT("iron_ingot"));
			NetTicks(S, 20);
			T.Check(BeforeOre == 10 && BeforeCopper == 3 && BeforeIngot == 4
				&& TotalInStructure(S, TEXT("iron_ore")) == BeforeOre && TotalInStructure(S, TEXT("copper_ore")) == BeforeCopper && TotalInStructure(S, TEXT("iron_ingot")) == BeforeIngot
				&& InSlots(S, R, TEXT("iron_ore")) == 4 && InSlots(S, R, TEXT("copper_ore")) == 3
				&& ExoIndustryInternal::CountAllItems(S.Blocks[P1].InputItems) == 0 && ExoIndustryInternal::CountAllItems(S.Blocks[P2].InputItems) == 0 && ExoIndustryInternal::CountAllItems(S.Blocks[P2].OutputItems) == 0,
				TEXT("container - pipe - refiner - pipe - container chain: buffers filled, ingots drained, totals preserved, pipes hold nothing"));
			T.Check(AreBlocksConnected(S, C1, P1) && AreBlocksConnected(S, P1, R) && AreBlocksConnected(S, R, P2) && AreBlocksConnected(S, P2, C2) && AreBlocksConnected(S, C1, C2) && !AreBlocksConnected(S, C1, -1),
				TEXT("AreBlocksConnected follows the pipe chain end to end"));
		}
		{
			FExoStructure S;
			const int32 C1 = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 P = AddNetBlock(S, TestPipeId, FIntVector(1, 0, 0), 50); // incomplete pipe
			const int32 C2 = AddNetBlock(S, TestBoxId, FIntVector(2, 0, 0));
			const int32 Solid = AddNetBlock(S, TestSolidId, FIntVector(0, 1, 0)); // not an item block
			const int32 C3 = AddNetBlock(S, TestBoxId, FIntVector(10, 0, 0));
			const int32 C4 = AddNetBlock(S, TestBoxId, FIntVector(11, 0, 0));
			T.Check(!AreBlocksConnected(S, C1, C2) && !AreBlocksConnected(S, C1, Solid) && !AreBlocksConnected(S, Solid, C3) && !AreBlocksConnected(S, C1, C3) && AreBlocksConnected(S, C3, C4),
				TEXT("incomplete pipe breaks the path; non-item blocks are not part of the item network"));
		}
		{
			// disabled machines neither pull nor push
			FExoStructure S;
			const int32 C = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 0));
			const int32 R = AddNetBlock(S, TestRefId, FIntVector(1, 0, 0), 100, false);
			PutNetStack(S, C, false, 0, TEXT("iron_ore"), 5);
			PutNetStack(S, R, true, 0, TEXT("iron_ingot"), 2);
			NetTicks(S, 3);
			T.Check(InSlots(S, R, TEXT("iron_ore")) == 0 && InSlots(S, C, TEXT("iron_ore")) == 5 && OutSlots(S, R, TEXT("iron_ingot")) == 2 && InSlots(S, C, TEXT("iron_ingot")) == 0,
				TEXT("disabled machine neither pulls input nor pushes output"));
		}

		// ============================================================== explicit ports
		{
			FExoStructure S;
			const int32 A = AddNetBlock(S, TestSrcOutId, FIntVector(0, 0, 0)); // out +X
			const int32 B = AddNetBlock(S, TestDstInId, FIntVector(1, 0, 0));  // in -X
			PutNetStack(S, A, true, 0, TEXT("iron_ingot"), 2);
			NetTicks(S, 2);
			T.Check(AreBlocksConnected(S, A, B) && InSlots(S, B, TEXT("iron_ingot")) == 2 && OutSlots(S, A, TEXT("iron_ingot")) == 0,
				TEXT("explicit ports: +X output port connects to adjacent -X input port and transfers"));

			FExoStructure S2;
			const int32 A2 = AddNetBlock(S2, TestSrcOutId, FIntVector(0, 0, 0));
			const int32 B2 = AddNetBlock(S2, TestDstInId, FIntVector(-1, 0, 0)); // wrong side
			PutNetStack(S2, A2, true, 0, TEXT("iron_ingot"), 2);
			NetTicks(S2, 2);
			T.Check(!AreBlocksConnected(S2, A2, B2) && OutSlots(S2, A2, TEXT("iron_ingot")) == 2 && InSlots(S2, B2, TEXT("iron_ingot")) == 0,
				TEXT("explicit ports: mismatched faces do not connect or transfer"));
		}
		{
			FExoStructure S;
			const int32 A = AddNetBlock(S, TestInPxId, FIntVector(-1, 0, 0)); // input +X facing B
			const int32 B = AddNetBlock(S, TestInMxId, FIntVector(0, 0, 0));  // input -X facing A
			T.Check(!AreBlocksConnected(S, A, B), TEXT("explicit ports: two input-only ports facing each other do not connect"));
			FExoStructure S2;
			const int32 C = AddNetBlock(S2, TestBothPxId, FIntVector(0, 0, 0));
			const int32 D = AddNetBlock(S2, TestBothMxId, FIntVector(1, 0, 0));
			T.Check(AreBlocksConnected(S2, C, D), TEXT("explicit ports: bidirectional ports facing each other connect"));
		}
		{
			// explicit ports + pipe; multi-cell boundary offset
			FExoStructure S;
			const int32 A = AddNetBlock(S, TestSrcOutId, FIntVector(0, 0, 0));  // out +X
			const int32 P = AddNetBlock(S, TestPipeId, FIntVector(1, 0, 0));
			const int32 B = AddNetBlock(S, TestDstInId, FIntVector(2, 0, 0));  // in -X
			PutNetStack(S, A, true, 0, TEXT("iron_ingot"), 2);
			NetTicks(S, 2);
			T.Check(AreBlocksConnected(S, A, P) && AreBlocksConnected(S, P, B) && InSlots(S, B, TEXT("iron_ingot")) == 2 && OutSlots(S, A, TEXT("iron_ingot")) == 0,
				TEXT("explicit out port -> default pipe -> explicit in port transfers through the pipe"));

			FExoStructure S2;
			const int32 M = AddNetBlock(S2, TestSrcOut2Id, FIntVector(0, 0, 0)); // 2x1x1, out +X at cell (1,0,0)
			const int32 N = AddNetBlock(S2, TestDstInId, FIntVector(2, 0, 0));   // adjacent to boundary cell 1
			const int32 W = AddNetBlock(S2, TestDstInId, FIntVector(3, 0, 0));
			PutNetStack(S2, M, true, 0, TEXT("gear"), 1);
			NetTicks(S2, 2);
			T.Check(AreBlocksConnected(S2, M, N) && !AreBlocksConnected(S2, M, W) && InSlots(S2, N, TEXT("gear")) == 1 && OutSlots(S2, M, TEXT("gear")) == 0,
				TEXT("explicit port on a 2-cell block boundary (offset 1,0,0) connects only at that face"));
		}
		{
			// defensive: out-of-bounds explicit port -> all-face default
			FExoStructure S;
			const int32 A = AddNetBlock(S, TestBadPortId, FIntVector(0, 0, 0));
			const int32 B = AddNetBlock(S, TestBoxId, FIntVector(0, 0, 1));
			T.Check(AreBlocksConnected(S, A, B), TEXT("explicit ports outside the block footprint fall back to the all-face default"));
		}

		// ============================================================== real registry integration
		{
			ExoBlocks::EnsureInit();
			const FExoBlockDef* ContainerDef = ExoBlocks::Find(TEXT("container"));
			const FExoBlockDef* PipeDef = ExoBlocks::Find(TEXT("conveyor"));
			const FExoBlockDef* RefinerDef = ExoBlocks::Find(TEXT("refiner"));
			const FExoBlockDef* AssemblerDef = ExoBlocks::Find(TEXT("assembler"));
			const bool bDefs = ContainerDef && PipeDef && RefinerDef && AssemblerDef
				&& ContainerDef->bStoresItems && !ContainerDef->bIsPipe && PipeDef->bIsPipe && !PipeDef->bStoresItems
				&& RefinerDef->bStoresItems && RefinerDef->Family == EExoBlockFamily::Refiner
				&& AssemblerDef->bStoresItems && AssemblerDef->Family == EExoBlockFamily::Assembler;
			T.Check(bDefs, TEXT("ExoBlocks registry defines container, conveyor, refiner, assembler with expected storage/pipe flags"));
			if (bDefs)
			{
				FExoStructure S;
				const int32 C1 = AddNetBlock(S, TEXT("container"), FIntVector(-2, 0, 0));
				const int32 P1 = AddNetBlock(S, TEXT("conveyor"), FIntVector(-1, 0, 0));
				const int32 R = AddNetBlock(S, TEXT("refiner"), FIntVector(0, 0, 0));
				const int32 P2 = AddNetBlock(S, TEXT("conveyor"), FIntVector(2, 0, 0));
				const int32 C2 = AddNetBlock(S, TEXT("container"), FIntVector(3, 0, 0));
				PutNetStack(S, C1, false, 0, TEXT("iron_ore"), 6);
				const bool bConnected = AreBlocksConnected(S, C1, P1) && AreBlocksConnected(S, P1, R) && AreBlocksConnected(S, R, P2) && AreBlocksConnected(S, P2, C2) && AreBlocksConnected(S, C1, C2);
				const bool bFarDisconnected = !AreBlocksConnected(S, C1, AddNetBlock(S, TEXT("container"), FIntVector(10, 0, 0)));
				NetTicks(S, 4);
				const bool bSupply = InSlots(S, R, TEXT("iron_ore")) == 4 && InSlots(S, C1, TEXT("iron_ore")) == 2 && TotalInStructure(S, TEXT("iron_ore")) == 6;
				PutNetStack(S, R, true, 0, TEXT("iron_ingot"), 2);
				NetTicks(S, 2);
				T.Check(bConnected && bFarDisconnected, TEXT("real blocks: container - conveyor - refiner - conveyor - container are connected (C1/C2 via the chain), an unconnected container is not"));
				T.Check(bSupply && InSlots(S, C2, TEXT("iron_ingot")) == 2 && OutSlots(S, R, TEXT("iron_ingot")) == 0 && TotalInStructure(S, TEXT("iron_ingot")) == 2,
					TEXT("real blocks: ore flows container -> pipe -> refiner, ingots flow refiner -> pipe -> container"));
			}
			if (bDefs)
			{
				FExoStructure S;
				const int32 C = AddNetBlock(S, TEXT("container"), FIntVector(-2, 0, 0));
				const int32 P = AddNetBlock(S, TEXT("conveyor"), FIntVector(-1, 0, 0));
				const int32 A = AddNetBlock(S, TEXT("assembler"), FIntVector(0, 0, 0));
				PutNetStack(S, C, false, 0, TEXT("gear"), 1);
				PutNetStack(S, C, false, 1, TEXT("copper_coil"), 1);
				PutNetStack(S, C, false, 2, TEXT("steel_plate"), 1);
				PutNetStack(S, C, false, 3, TEXT("iron_ingot"), 5);
				AddNetQueue(S, A, TEXT("asm_motor"), 1);
				NetTicks(S, 8);
				T.Check(InSlots(S, A, TEXT("gear")) == 1 && InSlots(S, A, TEXT("copper_coil")) == 1 && InSlots(S, A, TEXT("steel_plate")) == 1
					&& InSlots(S, A, TEXT("iron_ingot")) == 0 && InSlots(S, C, TEXT("iron_ingot")) == 5
					&& InSlots(S, C, TEXT("gear")) == 0 && ExoIndustryInternal::CountAllItems(S.Blocks[P].InputItems) == 0,
					TEXT("real blocks: assembler asm_motor is supplied with gear + copper_coil + steel_plate through a conveyor pipe"));
			}
		}

		// ============================================================== Stage 5.2: new pipes, advanced assembler, rotation-aware ports
		{
			// Straight conveyor is ±X only now: it connects along X, not into a +Y neighbour.
			ExoBlocks::EnsureInit();
			FExoStructure S;
			const int32 P = AddNetBlock(S, TEXT("conveyor"), FIntVector(0, 0, 0));
			const int32 CX = AddNetBlock(S, TEXT("container"), FIntVector(1, 0, 0));
			const int32 CY = AddNetBlock(S, TEXT("container"), FIntVector(0, 1, 0));
			T.Check(AreBlocksConnected(S, P, CX) && !AreBlocksConnected(S, P, CY),
				TEXT("Stage 5.2 conveyor: explicit ±X ports connect the +X container but not a +Y neighbour (turns need curved pipes)"));

			// Curved pipe port sets from the real registry.
			auto PipeConnects = [](const TCHAR* PipeId, bool bPX, bool bMX, bool bPY, bool bMY, bool bPZ, bool bMZ) -> bool
			{
				for (int32 DirIdx = 0; DirIdx < 6; ++DirIdx)
				{
					const FIntVector Dirs[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
					const bool Want[6] = { bPX, bMX, bPY, bMY, bPZ, bMZ };
					FExoStructure PS;
					AddNetBlock(PS, PipeId, FIntVector(0, 0, 0));
					const int32 Box = AddNetBlock(PS, TEXT("container"), Dirs[DirIdx]);
					if (AreBlocksConnected(PS, 0, Box) != Want[DirIdx])
					{
						return false;
					}
				}
				return true;
			};
			const bool bCorner = PipeConnects(TEXT("pipe_corner"), true, false, true, false, false, false);
			const bool bTee = PipeConnects(TEXT("pipe_t"), true, true, true, false, false, false);
			const bool bCross = PipeConnects(TEXT("pipe_x"), true, true, true, true, false, false);
			const bool bCornerT = PipeConnects(TEXT("pipe_corner_t"), true, false, true, false, true, false);
			T.Check(bCorner && bTee && bCross && bCornerT,
				TEXT("Stage 5.2 pipes: pipe_corner (+X,+Y), pipe_t (-X,+X,+Y), pipe_x (4-way XY), pipe_corner_t (+X,+Y,+Z) connect exactly their real ports"));

			// Corner pipe rotated 90° about Z routes flow to the rotated faces (+X->+Y, +Y->-X): refiner output -> pipe -> container.
			FExoStructure R;
			const FQuat Yaw90 = FRotator(0.0f, 90.0f, 0.0f).Quaternion();
			const int32 Ref = AddNetBlock(R, TEXT("refiner"), FIntVector(-2, 0, 0));
			const int32 Corner = AddNetBlock(R, TEXT("pipe_corner"), FIntVector(0, 0, 0), 100, true, Yaw90);
			const int32 CUp = AddNetBlock(R, TEXT("container"), FIntVector(0, 1, 0));   // +Y face (rotated +X port)
			const int32 CLeft = AddNetBlock(R, TEXT("container"), FIntVector(-1, 0, 1)); // diagonal-ish, not touching
			const int32 CWrong = AddNetBlock(R, TEXT("container"), FIntVector(1, 0, 0)); // old +X face: must NOT connect now
			PutNetStack(R, Ref, true, 0, TEXT("iron_ingot"), 2);
			NetTicks(R, 4);
			T.Check(AreBlocksConnected(R, Ref, Corner) && AreBlocksConnected(R, Corner, CUp) && !AreBlocksConnected(R, Corner, CWrong) && !AreBlocksConnected(R, Corner, CLeft)
				&& InSlots(R, CUp, TEXT("iron_ingot")) == 2 && OutSlots(R, Ref, TEXT("iron_ingot")) == 0,
				TEXT("Stage 5.2 rotation: corner pipe rotated 90° about Z connects refiner -> rotated +Y face and routes ingots into the +Y container (old +X face disconnected)"));
		}
		{
			// Non-cubic machine rotated 180°: refiner input moves to +X, output to -X.
			FExoStructure S;
			const FQuat Yaw180 = FRotator(0.0f, 180.0f, 0.0f).Quaternion();
			const int32 CIn = AddNetBlock(S, TEXT("container"), FIntVector(2, 0, 0));
			const int32 Ref = AddNetBlock(S, TEXT("refiner"), FIntVector(0, 0, 0), 100, true, Yaw180);
			const int32 COut = AddNetBlock(S, TEXT("container"), FIntVector(-1, 0, 0));
			const int32 CWrong = AddNetBlock(S, TEXT("container"), FIntVector(-1, 2, 0)); // not touching the refiner
			PutNetStack(S, CIn, false, 0, TEXT("iron_ore"), 4);
			PutNetStack(S, Ref, true, 0, TEXT("iron_ingot"), 2);
			NetTicks(S, 6);
			T.Check(AreBlocksConnected(S, CIn, Ref) && AreBlocksConnected(S, Ref, COut) && !AreBlocksConnected(S, Ref, CWrong)
				&& InSlots(S, Ref, TEXT("iron_ore")) == 4 && OutSlots(S, Ref, TEXT("iron_ingot")) == 0 && InSlots(S, COut, TEXT("iron_ingot")) == 2,
				TEXT("Stage 5.2 rotation: 2x1x1 refiner rotated 180° accepts ore on +X (rotated input) and outputs ingots on -X (rotated output)"));
		}
		{
			// Advanced assembler accepts rare ingredients; regular assembler rejects them.
			FExoStructure S;
			const int32 Reg = AddNetBlock(S, TestAsmId, FIntVector(0, 0, 0));
			const int32 Adv = AddNetBlock(S, TestAdvAsmId, FIntVector(10, 0, 0));
			const FExoBlockDef* RegDef = ExoIndustryInternal::FindBlockDef(FName(TestAsmId));
			const FExoBlockDef* AdvDef = ExoIndustryInternal::FindBlockDef(FName(TestAdvAsmId));
			const bool bRegRejectsRare = RegDef && !BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("servo_drive")))
				&& !BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("energy_cell")))
				&& !BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("composite_plate")))
				&& !BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("philonite_core")))
				&& !BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("motor")))
				&& BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("copper_coil")))
				&& BlockAcceptsItem(S, S.Blocks[Reg], *RegDef, FName(TEXT("steel_plate")));
			const bool bAdvAcceptsRare = AdvDef
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("servo_drive")))
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("energy_cell")))
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("composite_plate")))
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("philonite_core")))
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("motor")))
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("circuit")))
				&& BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("copper_coil")))
				&& !BlockAcceptsItem(S, S.Blocks[Adv], *AdvDef, FName(TEXT("iron_ore")));

			// Network supply: container with rare ingredients -> advanced assembler queue asm_servo_drive.
			FExoStructure N;
			const int32 C = AddNetBlock(N, TEXT("container"), FIntVector(0, 0, 0));
			const int32 A = AddNetBlock(N, TEXT("assembler_advanced"), FIntVector(1, 0, 0));
			PutNetStack(N, C, false, 0, TEXT("motor"), 1);
			PutNetStack(N, C, false, 1, TEXT("gear"), 1);
			PutNetStack(N, C, false, 2, TEXT("circuit"), 1);
			PutNetStack(N, C, false, 3, TEXT("wire"), 1);
			AddNetQueue(N, A, TEXT("asm_servo_drive"), 1);
			NetTicks(N, 8);
			const bool bAdvSupply = InSlots(N, A, TEXT("motor")) == 1 && InSlots(N, A, TEXT("gear")) == 1 && InSlots(N, A, TEXT("circuit")) == 1 && InSlots(N, A, TEXT("wire")) == 1
				&& ExoIndustryInternal::CountAllItems(N.Blocks[C].InputItems) == 0;

			// Regular assembler with a rare queue entry pulls nothing (rare recipe pruned by the machine).
			FExoStructure N2;
			const int32 C2 = AddNetBlock(N2, TEXT("container"), FIntVector(0, 0, 0));
			const int32 A2 = AddNetBlock(N2, TEXT("assembler"), FIntVector(1, 0, 0));
			PutNetStack(N2, C2, false, 0, TEXT("motor"), 1);
			PutNetStack(N2, C2, false, 1, TEXT("servo_drive"), 1);
			AddNetQueue(N2, A2, TEXT("asm_servo_drive"), 1);
			NetTicks(N2, 4);
			const bool bRegNoSupply = InSlots(N2, A2, TEXT("motor")) == 0 && InSlots(N2, A2, TEXT("servo_drive")) == 0
				&& InSlots(N2, C2, TEXT("motor")) == 1 && InSlots(N2, C2, TEXT("servo_drive")) == 1;
			T.Check(bRegRejectsRare && bAdvAcceptsRare && bAdvSupply && bRegNoSupply,
				TEXT("Stage 5.2 advanced assembler: accepts rare ingredients and is supplied across a pipe for asm_servo_drive; regular assembler rejects rare ingredients/recipes"));
		}
	}
}
