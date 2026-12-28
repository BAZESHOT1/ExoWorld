// ExoWorld Stage 5 — FExoStructure helpers + structure occupancy / merge / split / cost math (Agent GRID).
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoStructureOps.h"

// ============================================================================ FExoStructure
FVector FExoStructure::CellToLocalCm(const FIntVector& Cell) const
{
	const double CellSize = static_cast<double>(ExoGrid::CellCm(GridKind));
	return FVector(static_cast<double>(Cell.X) * CellSize, static_cast<double>(Cell.Y) * CellSize, static_cast<double>(Cell.Z) * CellSize);
}

FVector FExoStructure::CellToWorldCm(const FIntVector& Cell) const
{
	return OriginCm + Rotation.RotateVector(CellToLocalCm(Cell));
}

FTransform FExoStructure::CellToWorldTransform(const FIntVector& Cell, const FQuat& LocalBlockRot) const
{
	// World rotation = structure axes * block local rotation. Scale stays 1 (mesh scaling is a visual concern).
	return FTransform((Rotation * LocalBlockRot).GetNormalized(), CellToWorldCm(Cell), FVector::OneVector);
}

bool FExoStructure::WorldToCell(const FVector& WorldCm, const FQuat& LocalBlockRot, FIntVector& OutCell) const
{
	// The lattice is axis-aligned in structure-local space: LocalRot only orients the mesh, never the occupancy box.
	const FVector LocalCm = Rotation.UnrotateVector(WorldCm - OriginCm);
	const double CellSize = static_cast<double>(ExoGrid::CellCm(GridKind));
	const FVector Cells(LocalCm.X / CellSize, LocalCm.Y / CellSize, LocalCm.Z / CellSize);
	if (Cells.ContainsNaN())
	{
		OutCell = FIntVector::ZeroValue;
		return false;
	}
	OutCell = FIntVector(FMath::FloorToInt(Cells.X), FMath::FloorToInt(Cells.Y), FMath::FloorToInt(Cells.Z));
	return true;
}

bool FExoStructure::IsCellFree(const FIntVector& MinCell, const FIntVector& SizeCells, int32 IgnoreBlock) const
{
	for (int32 Z = 0; Z < SizeCells.Z; ++Z)
	{
		for (int32 Y = 0; Y < SizeCells.Y; ++Y)
		{
			for (int32 X = 0; X < SizeCells.X; ++X)
			{
				const int32* Found = CellToBlock.Find(FIntVector(MinCell.X + X, MinCell.Y + Y, MinCell.Z + Z));
				if (Found && *Found != IgnoreBlock)
				{
					return false;
				}
			}
		}
	}
	return true;
}

void FExoStructure::Occupy(const FExoBlockInstance& B, const FIntVector& SizeCells)
{
	for (int32 Z = 0; Z < SizeCells.Z; ++Z)
	{
		for (int32 Y = 0; Y < SizeCells.Y; ++Y)
		{
			for (int32 X = 0; X < SizeCells.X; ++X)
			{
				CellToBlock.Add(FIntVector(B.Cell.X + X, B.Cell.Y + Y, B.Cell.Z + Z), B.Index);
			}
		}
	}
}

void FExoStructure::Vacate(const FExoBlockInstance& B, const FIntVector& SizeCells)
{
	for (int32 Z = 0; Z < SizeCells.Z; ++Z)
	{
		for (int32 Y = 0; Y < SizeCells.Y; ++Y)
		{
			for (int32 X = 0; X < SizeCells.X; ++X)
			{
				const FIntVector C(B.Cell.X + X, B.Cell.Y + Y, B.Cell.Z + Z);
				const int32* Found = CellToBlock.Find(C);
				if (Found && *Found == B.Index)
				{
					CellToBlock.Remove(C);
				}
			}
		}
	}
}

int32 FExoStructure::FindBlockAtCell(const FIntVector& Cell) const
{
	const int32* Found = CellToBlock.Find(Cell);
	if (!Found || !Blocks.IsValidIndex(*Found))
	{
		return INDEX_NONE;
	}
	return *Found;
}

FBox FExoStructure::GetBoundsWorld() const
{
	FBox Bounds(ForceInit);
	for (const FExoBlockInstance& Block : Blocks)
	{
		Bounds += ExoStructureOps::BlockWorldBounds(*this, Block);
	}
	if (!Bounds.IsValid)
	{
		return FBox(OriginCm, OriginCm);
	}
	return Bounds;
}

// ============================================================================ ExoStructureOps
namespace ExoStructureOps
{
	FIntVector BlockSizeCells(const FExoBlockDef* Def, int32 GridKind)
	{
		if (!Def)
		{
			return FIntVector(1, 1, 1);
		}
		const FIntVector Size = ExoBlocks::SizeCellsFor(*Def, GridKind);
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	FBox BlockLocalBounds(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector Size = BlockSizeCells(UseDef, S.GridKind);
		const FVector Min = S.CellToLocalCm(Block.Cell);
		const FVector Max = S.CellToLocalCm(Block.Cell + Size);
		return FBox(Min, Max);
	}

	FBox BlockWorldBounds(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		const FBox Local = BlockLocalBounds(S, Block, Def);
		FBox World(ForceInit);
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector P(
				(Corner & 1) ? Local.Max.X : Local.Min.X,
				(Corner & 2) ? Local.Max.Y : Local.Min.Y,
				(Corner & 4) ? Local.Max.Z : Local.Min.Z);
			World += S.OriginCm + S.Rotation.RotateVector(P);
		}
		return World;
	}

	int32 FillOccupancyFromBlocks(FExoStructure& S)
	{
		ExoBlocks::EnsureInit();
		S.CellToBlock.Reset();
		int32 Count = 0;
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& Block = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			const FIntVector Size = BlockSizeCells(Def, S.GridKind);
			for (int32 Z = 0; Z < Size.Z; ++Z)
			{
				for (int32 Y = 0; Y < Size.Y; ++Y)
				{
					for (int32 X = 0; X < Size.X; ++X)
					{
						S.CellToBlock.Add(FIntVector(Block.Cell.X + X, Block.Cell.Y + Y, Block.Cell.Z + Z), i);
						++Count;
					}
				}
			}
		}
		return Count;
	}

	int32 RebuildOccupancy(FExoStructure& S)
	{
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			S.Blocks[i].Index = i;
		}
		return FillOccupancyFromBlocks(S);
	}

	TArray<TArray<int32>> SplitDisconnected(const FExoStructure& S)
	{
		TArray<TArray<int32>> Components;
		const int32 NumBlocks = S.Blocks.Num();
		if (NumBlocks == 0)
		{
			return Components;
		}
		ExoBlocks::EnsureInit();

		// Cell -> block ownership derived from the actual block footprints (robust against a stale CellToBlock).
		TMap<FIntVector, int32> Owner;
		TArray<FIntVector> BlockSizes;
		BlockSizes.SetNum(NumBlocks);
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			const FExoBlockInstance& Block = S.Blocks[i];
			const FIntVector Size = BlockSizeCells(ExoBlocks::Find(Block.DefId), S.GridKind);
			BlockSizes[i] = Size;
			for (int32 Z = 0; Z < Size.Z; ++Z)
			{
				for (int32 Y = 0; Y < Size.Y; ++Y)
				{
					for (int32 X = 0; X < Size.X; ++X)
					{
						Owner.Add(FIntVector(Block.Cell.X + X, Block.Cell.Y + Y, Block.Cell.Z + Z), i);
					}
				}
			}
		}

		static const FIntVector Neighbors[6] = {
			FIntVector(1, 0, 0), FIntVector(-1, 0, 0),
			FIntVector(0, 1, 0), FIntVector(0, -1, 0),
			FIntVector(0, 0, 1), FIntVector(0, 0, -1)
		};

		TArray<bool> Visited;
		Visited.Init(false, NumBlocks);
		TArray<FIntVector> Queue;

		for (int32 Start = 0; Start < NumBlocks; ++Start)
		{
			if (Visited[Start])
			{
				continue;
			}
			TArray<int32> Comp;
			Queue.Reset();
			Visited[Start] = true;
			Comp.Add(Start);
			Queue.Add(S.Blocks[Start].Cell);
			int32 Read = 0;
			while (Read < Queue.Num())
			{
				const FIntVector Cell = Queue[Read++];
				// The queue holds seed cells of visited blocks; expand every occupied cell of the block.
				const int32 OwnerIdx = Owner.FindRef(Cell);
				// (Cell belongs to OwnerIdx; walk its whole footprint.)
				const FIntVector Size = BlockSizes.IsValidIndex(OwnerIdx) ? BlockSizes[OwnerIdx] : FIntVector(1, 1, 1);
				const FIntVector Min = S.Blocks[OwnerIdx].Cell;
				for (int32 Z = 0; Z < Size.Z; ++Z)
				{
					for (int32 Y = 0; Y < Size.Y; ++Y)
					{
						for (int32 X = 0; X < Size.X; ++X)
						{
							const FIntVector C(Min.X + X, Min.Y + Y, Min.Z + Z);
							for (const FIntVector& N : Neighbors)
							{
								const int32* Other = Owner.Find(C + N);
								if (!Other || Visited[*Other])
								{
									continue;
								}
								Visited[*Other] = true;
								Comp.Add(*Other);
								Queue.Add(S.Blocks[*Other].Cell);
							}
						}
					}
				}
			}
			Comp.Sort();
			Components.Add(MoveTemp(Comp));
		}

		Components.Sort([](const TArray<int32>& A, const TArray<int32>& B)
		{
			return A[0] < B[0];
		});
		return Components;
	}

	bool CanMergeStructures(const FExoStructure& Keeper, const FExoStructure& Other, FIntVector& OutCellOffset)
	{
		OutCellOffset = FIntVector::ZeroValue;
		if (&Keeper == &Other || Keeper.GridKind != Other.GridKind)
		{
			return false;
		}
		const double RotDot = FMath::Abs(static_cast<double>(Keeper.Rotation | Other.Rotation));
		if (RotDot < 0.9999)
		{
			// Lattice axes differ -> cell boxes cannot be re-expressed as integer cells.
			return false;
		}
		const double CellSize = static_cast<double>(ExoGrid::CellCm(Keeper.GridKind));
		const FVector DeltaLocal = Keeper.Rotation.UnrotateVector(Other.OriginCm - Keeper.OriginCm);
		const FVector DeltaCells = DeltaLocal / CellSize;
		if (DeltaCells.ContainsNaN() || FMath::Abs(DeltaCells.X) > 100000.0 || FMath::Abs(DeltaCells.Y) > 100000.0 || FMath::Abs(DeltaCells.Z) > 100000.0)
		{
			return false;
		}
		const FIntVector Rounded(FMath::RoundToInt(DeltaCells.X), FMath::RoundToInt(DeltaCells.Y), FMath::RoundToInt(DeltaCells.Z));
		const FVector Residual = DeltaLocal - FVector(Rounded.X, Rounded.Y, Rounded.Z) * CellSize;
		if (Residual.Size() > 1.0)
		{
			return false;
		}
		OutCellOffset = Rounded;
		return true;
	}

	bool AreStructuresTouching(const FExoStructure& Keeper, const FExoStructure& Other, const FIntVector& OtherToKeeperOffset)
	{
		if (Keeper.Blocks.Num() == 0 || Other.Blocks.Num() == 0)
		{
			return false;
		}
		ExoBlocks::EnsureInit();
		TSet<FIntVector> KeeperCells;
		KeeperCells.Reserve(Keeper.CellToBlock.Num() + Keeper.Blocks.Num());
		for (int32 i = 0; i < Keeper.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& Block = Keeper.Blocks[i];
			const FIntVector Size = BlockSizeCells(ExoBlocks::Find(Block.DefId), Keeper.GridKind);
			for (int32 Z = 0; Z < Size.Z; ++Z)
			{
				for (int32 Y = 0; Y < Size.Y; ++Y)
				{
					for (int32 X = 0; X < Size.X; ++X)
					{
						KeeperCells.Add(FIntVector(Block.Cell.X + X, Block.Cell.Y + Y, Block.Cell.Z + Z));
					}
				}
			}
		}

		static const FIntVector Neighbors[6] = {
			FIntVector(1, 0, 0), FIntVector(-1, 0, 0),
			FIntVector(0, 1, 0), FIntVector(0, -1, 0),
			FIntVector(0, 0, 1), FIntVector(0, 0, -1)
		};

		for (const FExoBlockInstance& Block : Other.Blocks)
		{
			const FIntVector Size = BlockSizeCells(ExoBlocks::Find(Block.DefId), Other.GridKind);
			for (int32 Z = 0; Z < Size.Z; ++Z)
			{
				for (int32 Y = 0; Y < Size.Y; ++Y)
				{
					for (int32 X = 0; X < Size.X; ++X)
					{
						const FIntVector C = Block.Cell + OtherToKeeperOffset + FIntVector(X, Y, Z);
						for (const FIntVector& N : Neighbors)
						{
							if (KeeperCells.Contains(C + N))
							{
								return true;
							}
						}
					}
				}
			}
		}
		return false;
	}

	void MergeBlocksInto(FExoStructure& Keeper, const FExoStructure& Other, const FIntVector& CellOffset)
	{
		for (const FExoBlockInstance& Src : Other.Blocks)
		{
			FExoBlockInstance& Copy = Keeper.Blocks.Add_GetRef(Src);
			Copy.Cell += CellOffset;
			Copy.Index = Keeper.Blocks.Num() - 1;
		}
		RebuildOccupancy(Keeper);
	}

	TSharedPtr<FExoStructure> ExtractComponent(const FExoStructure& Source, const TArray<int32>& BlockIndices, int32 NewId)
	{
		TSharedPtr<FExoStructure> Out = MakeShared<FExoStructure>();
		Out->Id = NewId;
		Out->OwnerPlayerId = Source.OwnerPlayerId;
		Out->AccessMode = Source.AccessMode;
		Out->OriginCm = Source.OriginCm;
		Out->Rotation = Source.Rotation;
		Out->GridKind = Source.GridKind;
		Out->Version = Source.Version + 1;
		Out->bDirtyPower = true;
		Out->Blocks.Reserve(BlockIndices.Num());
		for (const int32 SrcIndex : BlockIndices)
		{
			if (!Source.Blocks.IsValidIndex(SrcIndex))
			{
				continue;
			}
			Out->Blocks.Add(Source.Blocks[SrcIndex]);
			Out->Blocks.Last().Index = Out->Blocks.Num() - 1;
		}
		FillOccupancyFromBlocks(*Out);
		return Out;
	}

	bool IsWorldBoxFreeOfStructures(const TMap<int32, TSharedPtr<FExoStructure>>& Structures, const FBox& WorldBox,
		int32 IgnoreStructureId, float ToleranceCm)
	{
		FBox Test = WorldBox;
		Test.Min += FVector(ToleranceCm);
		Test.Max -= FVector(ToleranceCm);
		if (Test.Min.X > Test.Max.X || Test.Min.Y > Test.Max.Y || Test.Min.Z > Test.Max.Z)
		{
			const FVector Center = WorldBox.GetCenter();
			Test = FBox(Center, Center);
		}
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			if (!Pair.Value || Pair.Key == IgnoreStructureId)
			{
				continue;
			}
			const FExoStructure& S = *Pair.Value;
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				const FBox BlockBox = BlockWorldBounds(S, Block);
				if (Test.Intersect(BlockBox))
				{
					return false;
				}
			}
		}
		return true;
	}

	int32 FrameIngredientIndex(const TArray<FExoCraftIngredient>& Cost)
	{
		for (int32 i = 0; i < Cost.Num(); ++i)
		{
			if (Cost[i].Count > 0 && !Cost[i].ItemId.IsNone())
			{
				return i;
			}
		}
		return INDEX_NONE;
	}

	int32 MalletStepForProgress(int32 Progress)
	{
		if (Progress <= 0)
		{
			return 0;
		}
		return FMath::Clamp(Progress / 25, 0, 3);
	}

	void GetMalletStepCost(const TArray<FExoCraftIngredient>& Cost, int32 HitIndex, TArray<FExoCraftIngredient>& OutCost)
	{
		OutCost.Reset();
		if (HitIndex < 0 || HitIndex > 3)
		{
			return;
		}
		const int32 FrameIdx = FrameIngredientIndex(Cost);
		for (int32 i = 0; i < Cost.Num(); ++i)
		{
			const int32 Total = FMath::Max(0, Cost[i].Count);
			const int32 Remaining = FMath::Max(0, Total - (i == FrameIdx ? 1 : 0));
			// floor(R*(s+1)/4) - floor(R*s/4) in exact integer arithmetic.
			const int32 Take = (Remaining * (HitIndex + 1)) / 4 - (Remaining * HitIndex) / 4;
			if (Take > 0 && !Cost[i].ItemId.IsNone())
			{
				FExoCraftIngredient& Entry = OutCost.AddDefaulted_GetRef();
				Entry.ItemId = Cost[i].ItemId;
				Entry.Count = Take;
			}
		}
	}
}
