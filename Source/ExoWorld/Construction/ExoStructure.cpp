// ExoWorld Stage 5 — FExoStructure helpers + structure occupancy / merge / split / cost math (Agent GRID).
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoStructureOps.h"
#include "Construction/ExoConstructionSubsystem.h"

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
	namespace
	{
		/**
		 * Recognises a signed permutation matrix (quarter-turn rotation about a lattice axis: yaw/pitch/roll 90/180/270 deg,
		 * tolerance ~7 deg, same band as ExoGrid::RotatedFootprintSize). OutM[Row][Col] = image of base axis Col on lattice axis Row.
		 */
		bool TryQuarterTurnMatrix(const FQuat& LocalRot, int32 OutM[3][3])
		{
			const FQuat Q = LocalRot.GetNormalized();
			if (Q.IsIdentity(1e-4))
			{
				for (int32 I = 0; I < 3; ++I)
				{
					for (int32 B = 0; B < 3; ++B)
					{
						OutM[I][B] = (I == B) ? 1 : 0;
					}
				}
				return true;
			}
			int32 Rounded[3][3];
			for (int32 B = 0; B < 3; ++B)
			{
				FVector Axis = FVector::ZeroVector;
				Axis[B] = 1.0;
				const FVector V = Q.RotateVector(Axis);
				const double C[3] = { V.X, V.Y, V.Z };
				for (int32 I = 0; I < 3; ++I)
				{
					const double A = FMath::Abs(C[I]);
					if (A <= 0.12)
					{
						Rounded[I][B] = 0;
					}
					else if (A >= 0.88)
					{
						Rounded[I][B] = (C[I] >= 0.0) ? 1 : -1;
					}
					else
					{
						return false;
					}
				}
			}
			// Every column and every row must contain exactly one +-1 (proper axis permutation, det = +1).
			for (int32 I = 0; I < 3; ++I)
			{
				int32 RowSum = 0;
				int32 ColSum = 0;
				for (int32 B = 0; B < 3; ++B)
				{
					RowSum += FMath::Abs(Rounded[I][B]);
					ColSum += FMath::Abs(Rounded[B][I]);
				}
				if (RowSum != 1 || ColSum != 1)
				{
					return false;
				}
			}
			const int32 Det =
				Rounded[0][0] * (Rounded[1][1] * Rounded[2][2] - Rounded[1][2] * Rounded[2][1])
				- Rounded[0][1] * (Rounded[1][0] * Rounded[2][2] - Rounded[1][2] * Rounded[2][0])
				+ Rounded[0][2] * (Rounded[1][0] * Rounded[2][1] - Rounded[1][1] * Rounded[2][0]);
			if (Det != 1)
			{
				return false;
			}
			for (int32 I = 0; I < 3; ++I)
			{
				for (int32 B = 0; B < 3; ++B)
				{
					OutM[I][B] = Rounded[I][B];
				}
			}
			return true;
		}

		/** Calls Fn(Cell) for every cell of a footprint. */
		template <typename FnType>
		void ForEachFootprintCell(const FExoBlockFootprint& Footprint, FnType&& Fn)
		{
			for (int32 Z = 0; Z < Footprint.SizeCells.Z; ++Z)
			{
				for (int32 Y = 0; Y < Footprint.SizeCells.Y; ++Y)
				{
					for (int32 X = 0; X < Footprint.SizeCells.X; ++X)
					{
						Fn(FIntVector(Footprint.MinCell.X + X, Footprint.MinCell.Y + Y, Footprint.MinCell.Z + Z));
					}
				}
			}
		}

		/**
		 * Cells used for connectivity: the visual footprint plus the legacy unrotated base footprint. For unrotated blocks
		 * both are identical; for quarter-turn rotated blocks the union keeps both visually touching neighbours and blocks
		 * placed next to the recorded lattice cell (old saves, lattice snapping) in the same component.
		 */
		template <typename FnType>
		void ForEachConnectivityCell(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, FnType&& Fn)
		{
			const FExoBlockFootprint Visual = BlockFootprintCells(S, Block, Def);
			ForEachFootprintCell(Visual, Fn);
			const FExoBlockFootprint Base = BlockBaseFootprintCells(S, Block, Def);
			if (!(Base == Visual))
			{
				ForEachFootprintCell(Base, Fn);
			}
		}
	}

	FIntVector BlockSizeCells(const FExoBlockDef* Def, int32 GridKind)
	{
		if (!Def)
		{
			return FIntVector(1, 1, 1);
		}
		const FIntVector Size = ExoBlocks::SizeCellsFor(*Def, GridKind);
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	FExoBlockFootprint MakeBlockFootprint(const FIntVector& Cell, const FIntVector& BaseSizeCells, const FQuat& LocalRot, bool bCentrePivot)
	{
		const FIntVector Base(FMath::Max(1, BaseSizeCells.X), FMath::Max(1, BaseSizeCells.Y), FMath::Max(1, BaseSizeCells.Z));
		FExoBlockFootprint Out;
		Out.MinCell = Cell;
		Out.SizeCells = Base;
		if (LocalRot.GetNormalized().IsIdentity(1e-4))
		{
			return Out;
		}
		int32 M[3][3];
		if (!TryQuarterTurnMatrix(LocalRot, M))
		{
			return Out; // arbitrary tilt: legacy unrotated footprint at Cell
		}
		FIntVector RotSize(1, 1, 1);
		FIntVector Offset(0, 0, 0);
		for (int32 I = 0; I < 3; ++I)
		{
			int32 Extent = 0;
			int32 NegMin = 0;
			for (int32 B = 0; B < 3; ++B)
			{
				const int32 A = FMath::Abs(M[I][B]);
				Extent += A * Base[B];
				if (M[I][B] < 0)
				{
					NegMin += M[I][B] * Base[B];
				}
			}
			RotSize[I] = FMath::Max(1, Extent);
			if (bCentrePivot)
			{
				Offset[I] = FMath::FloorToInt(static_cast<double>(Base[I] - RotSize[I]) * 0.5);
			}
			else
			{
				Offset[I] = NegMin;
			}
		}
		Out.MinCell = Cell + Offset;
		Out.SizeCells = RotSize;
		return Out;
	}

	FExoBlockFootprint BlockFootprintCells(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector Base = BlockSizeCells(UseDef, S.GridKind);
		const bool bCentrePivot = UseDef && UseDef->VehiclePart != EExoVehiclePart::None;
		return MakeBlockFootprint(Block.Cell, Base, Block.LocalRot, bCentrePivot);
	}

	FExoBlockFootprint BlockFootprintForPlacement(const FExoBlockDef* Def, int32 GridKind, const FIntVector& Cell, const FQuat& LocalRot)
	{
		const FIntVector Base = BlockSizeCells(Def, GridKind);
		const bool bCentrePivot = Def && Def->VehiclePart != EExoVehiclePart::None;
		return MakeBlockFootprint(Cell, Base, LocalRot, bCentrePivot);
	}

	FExoBlockFootprint BlockBaseFootprintCells(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		FExoBlockFootprint Out;
		Out.MinCell = Block.Cell;
		Out.SizeCells = BlockSizeCells(Def ? Def : ExoBlocks::Find(Block.DefId), S.GridKind);
		return Out;
	}

	bool IsCellFreeForBlock(const FExoStructure& S, const FExoBlockDef* Def, const FIntVector& Cell, const FQuat& LocalRot, int32 IgnoreBlock)
	{
		const FExoBlockFootprint Footprint = BlockFootprintForPlacement(Def, S.GridKind, Cell, LocalRot);
		return S.IsCellFree(Footprint.MinCell, Footprint.SizeCells, IgnoreBlock);
	}

	void OccupyBlock(FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		const FExoBlockFootprint Footprint = BlockFootprintCells(S, Block, Def);
		ForEachFootprintCell(Footprint, [&S, &Block](const FIntVector& C)
		{
			S.CellToBlock.Add(C, Block.Index);
		});
	}

	FBox BlockLocalBounds(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector Size = BlockSizeCells(UseDef, S.GridKind);
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		const FVector CellMin = S.CellToLocalCm(Block.Cell);
		const FVector SizeCm = FVector(Size.X, Size.Y, Size.Z) * CellCm;
		const FVector Half = SizeCm * 0.5;
		const FQuat Q = Block.LocalRot.GetNormalized();
		const bool bCentrePivot = UseDef && UseDef->VehiclePart != EExoVehiclePart::None;
		// Visual box: generic blocks rotate about the cell min corner (mesh pivot), vehicle parts about the cell box centre.
		FBox Local(ForceInit);
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector P(
				(Corner & 1) ? SizeCm.X : 0.0,
				(Corner & 2) ? SizeCm.Y : 0.0,
				(Corner & 4) ? SizeCm.Z : 0.0);
			Local += bCentrePivot ? (CellMin + Half + Q.RotateVector(P - Half)) : (CellMin + Q.RotateVector(P));
		}
		return Local;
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
			const FExoBlockFootprint Footprint = BlockFootprintCells(S, Block, Def);
			ForEachFootprintCell(Footprint, [&S, i, &Count](const FIntVector& C)
			{
				S.CellToBlock.Add(C, i);
				++Count;
			});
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

		// Union-find over blocks: handles multi-cell footprints, partial face contact, overlapping footprints
		// (rotated blocks / old saves) and never loses a block.
		TArray<int32> Parent;
		Parent.SetNumUninitialized(NumBlocks);
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			Parent[i] = i;
		}
		auto FindRoot = [&Parent](int32 X)
		{
			while (Parent[X] != X)
			{
				Parent[X] = Parent[Parent[X]];
				X = Parent[X];
			}
			return X;
		};
		auto Union = [&Parent, &FindRoot](int32 A, int32 B)
		{
			A = FindRoot(A);
			B = FindRoot(B);
			if (A != B)
			{
				// Lower index becomes the root (deterministic).
				if (A < B) { Parent[B] = A; } else { Parent[A] = B; }
			}
		};

		static const FIntVector Neighbors[6] = {
			FIntVector(1, 0, 0), FIntVector(-1, 0, 0),
			FIntVector(0, 1, 0), FIntVector(0, -1, 0),
			FIntVector(0, 0, 1), FIntVector(0, 0, -1)
		};

		// Cell -> first block occupying it (derived from the blocks themselves, robust against a stale CellToBlock).
		TMap<FIntVector, int32> CellOwner;
		CellOwner.Reserve(NumBlocks * 4);
		TArray<const FExoBlockDef*> Defs;
		Defs.SetNumUninitialized(NumBlocks);
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			Defs[i] = ExoBlocks::Find(S.Blocks[i].DefId);
		}
		// Pass 1: register cells; blocks sharing any cell (overlap) are connected.
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			ForEachConnectivityCell(S, S.Blocks[i], Defs[i], [&CellOwner, &Union, i](const FIntVector& C)
			{
				int32& Owner = CellOwner.FindOrAdd(C, i);
				if (Owner != i)
				{
					Union(i, Owner);
				}
			});
		}
		// Pass 2: face adjacency (6-neighbourhood) between any occupied cells.
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			ForEachConnectivityCell(S, S.Blocks[i], Defs[i], [&CellOwner, &Union, i](const FIntVector& C)
			{
				for (const FIntVector& N : Neighbors)
				{
					if (const int32* Other = CellOwner.Find(C + N))
					{
						if (*Other != i)
						{
							Union(i, *Other);
						}
					}
				}
			});
		}

		// Collect components (blocks scanned in ascending order -> each component sorted, components ordered by first block).
		TMap<int32, int32> RootToComp;
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			const int32 Root = FindRoot(i);
			if (const int32* Existing = RootToComp.Find(Root))
			{
				Components[*Existing].Add(i);
			}
			else
			{
				const int32 NewIndex = Components.AddDefaulted();
				Components[NewIndex].Add(i);
				RootToComp.Add(Root, NewIndex);
			}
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
		KeeperCells.Reserve(Keeper.Blocks.Num() * 4);
		for (int32 i = 0; i < Keeper.Blocks.Num(); ++i)
		{
			ForEachConnectivityCell(Keeper, Keeper.Blocks[i], ExoBlocks::Find(Keeper.Blocks[i].DefId), [&KeeperCells](const FIntVector& C)
			{
				KeeperCells.Add(C);
			});
		}

		static const FIntVector Neighbors[6] = {
			FIntVector(1, 0, 0), FIntVector(-1, 0, 0),
			FIntVector(0, 1, 0), FIntVector(0, -1, 0),
			FIntVector(0, 0, 1), FIntVector(0, 0, -1)
		};

		bool bTouching = false;
		for (int32 i = 0; i < Other.Blocks.Num() && !bTouching; ++i)
		{
			const FExoBlockInstance& Block = Other.Blocks[i];
			ForEachConnectivityCell(Other, Block, ExoBlocks::Find(Block.DefId), [&KeeperCells, &OtherToKeeperOffset, &bTouching](const FIntVector& LocalCell)
			{
				if (bTouching)
				{
					return;
				}
				const FIntVector C = LocalCell + OtherToKeeperOffset;
				if (KeeperCells.Contains(C))
				{
					bTouching = true; // overlapping cells count as contact
					return;
				}
				for (const FIntVector& N : Neighbors)
				{
					if (KeeperCells.Contains(C + N))
					{
						bTouching = true;
						return;
					}
				}
			});
		}
		return bTouching;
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
		RebuildOccupancy(*Out);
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

	// ============================================================================ Stage 5.8 STRUCT-CONNECT selftests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bOk, const FString& Label)
		{
			(bOk ? OutPass : OutFail).Add(Label);
		};
		ExoBlocks::EnsureInit();
		const FName Wood(TEXT("wood_block"));
		const FName Wall(TEXT("wood_wall"));
		const FName RefinerId(TEXT("refiner"));
		const FName SolarId(TEXT("solar_panel"));
		const FName TurbineId(TEXT("wind_turbine_small"));
		const FName Track15(TEXT("track_1x5"));
		const FName Track29(TEXT("track_2x9"));
		const FName Track316(TEXT("track_3x16"));
		const FName Wheel3(TEXT("wheel_3x3"));
		const FExoBlockDef* WoodDef = ExoBlocks::Find(Wood);
		const FExoBlockDef* RefinerDef = ExoBlocks::Find(RefinerId);
		const FExoBlockDef* SolarDef = ExoBlocks::Find(SolarId);
		const FExoBlockDef* TurbineDef = ExoBlocks::Find(TurbineId);
		const FExoBlockDef* Track15Def = ExoBlocks::Find(Track15);
		const FExoBlockDef* Track29Def = ExoBlocks::Find(Track29);
		const FExoBlockDef* Track316Def = ExoBlocks::Find(Track316);
		const FExoBlockDef* Wheel3Def = ExoBlocks::Find(Wheel3);
		const bool bDefsOk = WoodDef && RefinerDef && SolarDef && TurbineDef && Track15Def && Track29Def && Track316Def && Wheel3Def;
		if (!bDefsOk)
		{
			Check(false, TEXT("Structures: block definitions resolve (wood_block, wood_wall, refiner, solar_panel, wind_turbine_small, tracks, wheel_3x3)"));
			return;
		}

		const FQuat Y90(FVector(0.0, 0.0, 1.0), HALF_PI);
		const FQuat Y180(FVector(0.0, 0.0, 1.0), PI);
		const FQuat Y270(FVector(0.0, 0.0, 1.0), -HALF_PI);
		const FQuat Y90Neg(FVector(0.0, 0.0, 1.0), -HALF_PI);
		const FQuat Y45(FVector(0.0, 0.0, 1.0), PI * 0.25);
		const FQuat Pitch90 = FRotator(90.0f, 0.0f, 0.0f).Quaternion();

		auto FP = [](const FIntVector& Min, const FIntVector& Size)
		{
			FExoBlockFootprint F;
			F.MinCell = Min;
			F.SizeCells = Size;
			return F;
		};
		auto AddBlock = [](FExoStructure& S, FName DefId, const FIntVector& Cell, const FQuat& Rot = FQuat::Identity) -> int32
		{
			FExoBlockInstance B;
			B.Index = S.Blocks.Num();
			B.DefId = DefId;
			B.Cell = Cell;
			B.LocalRot = Rot.GetNormalized();
			B.Progress = 100;
			B.bEnabled = true;
			S.Blocks.Add(B);
			return B.Index;
		};
		auto Finish = [](FExoStructure& S) { return RebuildOccupancy(S); };
		auto RemoveAt = [](FExoStructure& S, int32 Index)
		{
			if (S.Blocks.IsValidIndex(Index))
			{
				S.Blocks.RemoveAt(Index);
				RebuildOccupancy(S);
			}
		};
		auto TotalComponentBlocks = [](const TArray<TArray<int32>>& Comps)
		{
			int32 N = 0;
			for (const TArray<int32>& C : Comps) { N += C.Num(); }
			return N;
		};
		auto AllComponentsValid = [](const TArray<TArray<int32>>& Comps, int32 NumBlocks)
		{
			TArray<bool> Seen;
			Seen.Init(false, NumBlocks);
			int32 LastFirst = -1;
			bool bOk = true;
			for (const TArray<int32>& C : Comps)
			{
				if (C.Num() == 0 || C[0] <= LastFirst)
				{
					bOk = false;
				}
				LastFirst = C.Num() > 0 ? C[0] : LastFirst;
				for (int32 k = 0; k < C.Num(); ++k)
				{
					if (C[k] < 0 || C[k] >= NumBlocks || Seen[C[k]] || (k > 0 && C[k] <= C[k - 1]))
					{
						bOk = false;
						continue;
					}
					Seen[C[k]] = true;
				}
			}
			for (bool b : Seen) { bOk = bOk && b; }
			return bOk;
		};
		auto SingleComp = [](const TArray<TArray<int32>>& Comps, int32 WantCount)
		{
			if (Comps.Num() != 1 || Comps[0].Num() != WantCount)
			{
				return false;
			}
			for (int32 k = 0; k < Comps[0].Num(); ++k)
			{
				if (Comps[0][k] != k)
				{
					return false;
				}
			}
			return true;
		};

		// ---- 1) rotated-footprint occupancy: quarter-turn rotations about the min corner (generic) / centre (vehicle parts)
		{
			const FIntVector C(5, 2, 1);
			bool bOk = true;
			// 1x1x1 cube: yaw 90/180/270 shifts the visual cell around the recorded cell (mesh pivot = cell min corner)
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 1), FQuat::Identity, false) == FP(C, FIntVector(1, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 1), Y90, false) == FP(FIntVector(4, 2, 1), FIntVector(1, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 1), Y180, false) == FP(FIntVector(4, 1, 1), FIntVector(1, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 1), Y270, false) == FP(FIntVector(5, 1, 1), FIntVector(1, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 1), Y90Neg, false) == FP(FIntVector(5, 1, 1), FIntVector(1, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 1), Pitch90, false) == FP(FIntVector(4, 2, 1), FIntVector(1, 1, 1));
			// 2x1x1 solar/refiner
			bOk &= MakeBlockFootprint(C, FIntVector(2, 1, 1), Y90, false) == FP(FIntVector(4, 2, 1), FIntVector(1, 2, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(2, 1, 1), Y180, false) == FP(FIntVector(3, 1, 1), FIntVector(2, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(2, 1, 1), Y270, false) == FP(FIntVector(5, 0, 1), FIntVector(1, 2, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(2, 1, 1), Y90Neg, false) == FP(FIntVector(5, 0, 1), FIntVector(1, 2, 1));
			// 1x1x2 wind turbine pitched 90: long axis lies along X
			bOk &= MakeBlockFootprint(C, FIntVector(1, 1, 2), Pitch90, false) == FP(FIntVector(3, 2, 1), FIntVector(2, 1, 1));
			// small grid (25 cm) refiner 8x4x4 yaw 90 -> 4x8x4, offset -4 in X
			bOk &= MakeBlockFootprint(C, FIntVector(8, 4, 4), Y90, false) == FP(FIntVector(1, 2, 1), FIntVector(4, 8, 4));
			// vehicle parts rotate about the cell box centre (actor PivotAboutCentre)
			bOk &= MakeBlockFootprint(C, FIntVector(5, 1, 1), Y90, true) == FP(FIntVector(7, 0, 1), FIntVector(1, 5, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(5, 1, 1), Y180, true) == FP(C, FIntVector(5, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(5, 1, 1), Y270, true) == FP(FIntVector(7, 0, 1), FIntVector(1, 5, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(9, 2, 1), Y90, true) == FP(FIntVector(8, -2, 1), FIntVector(2, 9, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(16, 3, 1), Y90, true) == FP(FIntVector(11, -5, 1), FIntVector(3, 16, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(3, 3, 3), Y90, true) == FP(C, FIntVector(3, 3, 3));
			// arbitrary 45 deg tilt falls back to the legacy base footprint at Cell
			bOk &= MakeBlockFootprint(C, FIntVector(2, 1, 1), Y45, false) == FP(C, FIntVector(2, 1, 1));
			bOk &= MakeBlockFootprint(C, FIntVector(2, 1, 1), Y45, true) == FP(C, FIntVector(2, 1, 1));

			// instance helpers + visual bounds
			FExoStructure S;
			S.GridKind = 0;
			AddBlock(S, SolarId, C, Y90);
			AddBlock(S, Track15, FIntVector(10, 10, 0), Y90);
			const FExoBlockFootprint SolarFP = BlockFootprintCells(S, S.Blocks[0], SolarDef);
			const FExoBlockFootprint TrackFP = BlockFootprintCells(S, S.Blocks[1], Track15Def);
			bOk &= SolarFP == FP(FIntVector(4, 2, 1), FIntVector(1, 2, 1));
			bOk &= TrackFP == FP(FIntVector(12, 8, 0), FIntVector(1, 5, 1));
			const FBox SolarLocal = BlockLocalBounds(S, S.Blocks[0], SolarDef);
			bOk &= SolarLocal.Min.Equals(FVector(400.0, 200.0, 100.0), 1e-3) && SolarLocal.Max.Equals(FVector(500.0, 400.0, 200.0), 1e-3);
			const FBox TrackLocal = BlockLocalBounds(S, S.Blocks[1], Track15Def);
			bOk &= TrackLocal.Min.Equals(FVector(1200.0, 800.0, 0.0), 1e-3) && TrackLocal.Max.Equals(FVector(1300.0, 1300.0, 100.0), 1e-3);
			// cell-free checks use the visual footprint
			Finish(S);
			bOk &= !S.IsCellFree(FIntVector(4, 2, 1), FIntVector(1, 1, 1)); // visual cell of the rotated solar is occupied
			bOk &= S.IsCellFree(FIntVector(5, 2, 1), FIntVector(1, 1, 1));  // its recorded base cell is free (nothing is drawn there)
			bOk &= !IsCellFreeForBlock(S, WoodDef, FIntVector(5, 2, 1), Y90); // a rotated cube at (5,2,1) would land on (4,2,1)
			bOk &= IsCellFreeForBlock(S, WoodDef, FIntVector(5, 2, 1), FQuat::Identity);
			// occupancy map at visual cells only
			bOk &= S.FindBlockAtCell(FIntVector(4, 2, 1)) == 0 && S.FindBlockAtCell(FIntVector(4, 3, 1)) == 0
				&& S.FindBlockAtCell(FIntVector(5, 2, 1)) == INDEX_NONE
				&& S.FindBlockAtCell(FIntVector(12, 10, 0)) == 1 && S.FindBlockAtCell(FIntVector(10, 10, 0)) == INDEX_NONE;
			Check(bOk, TEXT("Structures: rotated footprints - quarter-turn yaw/pitch about the min corner (generic) and centre (wheels/tracks) map to the visual cell box for 0/90/180/270, small-grid sizes included, 45 deg falls back to the base footprint; occupancy/IsCellFree/BlockLocalBounds use it"));
		}

		// ---- 2) 2D wall with a hole: removing the centre block leaves the 8-block ring one component
		{
			FExoStructure S;
			S.GridKind = 0;
			for (int32 Z = 0; Z < 3; ++Z)
			{
				for (int32 Y = 0; Y < 3; ++Y)
				{
					AddBlock(S, Wall, FIntVector(0, Y, Z));
				}
			}
			Finish(S);
			const bool bBefore = SingleComp(SplitDisconnected(S), 9);
			RemoveAt(S, 4); // centre of the 3x3 wall
			const TArray<TArray<int32>> Comps = SplitDisconnected(S);
			Check(bBefore && S.Blocks.Num() == 8 && SingleComp(Comps, 8), TEXT("Structures: 2D 3x3 wall (wood_wall) - removing the centre block keeps all 8 remaining blocks in one face-connected component (ring with a hole)"));
		}

		// ---- 3) 3D frame: floor + 4 corner pillars + roof; removing pillar/roof blocks never splits the frame
		{
			FExoStructure S;
			S.GridKind = 0;
			for (int32 Y = 0; Y < 3; ++Y)
			{
				for (int32 X = 0; X < 3; ++X)
				{
					AddBlock(S, Wood, FIntVector(X, Y, 0)); // floor z=0
					AddBlock(S, Wood, FIntVector(X, Y, 4)); // roof z=4
				}
			}
			for (int32 Z = 1; Z <= 3; ++Z)
			{
				AddBlock(S, Wood, FIntVector(0, 0, Z));
				AddBlock(S, Wood, FIntVector(2, 0, Z));
				AddBlock(S, Wood, FIntVector(0, 2, Z));
				AddBlock(S, Wood, FIntVector(2, 2, Z));
			}
			Finish(S);
			const int32 Total = S.Blocks.Num();
			bool bOk = Total == 30 && SingleComp(SplitDisconnected(S), 30);
			// Find and remove one pillar block at (0,0,1): pillar + roof still connected to the other 3 pillars and floor.
			int32 PillarIdx = INDEX_NONE;
			for (int32 i = 0; i < S.Blocks.Num(); ++i)
			{
				if (S.Blocks[i].Cell == FIntVector(0, 0, 1)) { PillarIdx = i; break; }
			}
			RemoveAt(S, PillarIdx);
			bOk &= S.Blocks.Num() == 29 && SingleComp(SplitDisconnected(S), 29);
			// remove a roof corner too: still one component
			int32 RoofIdx = INDEX_NONE;
			for (int32 i = 0; i < S.Blocks.Num(); ++i)
			{
				if (S.Blocks[i].Cell == FIntVector(2, 2, 4)) { RoofIdx = i; break; }
			}
			RemoveAt(S, RoofIdx);
			bOk &= S.Blocks.Num() == 28 && SingleComp(SplitDisconnected(S), 28);
			Check(bOk, TEXT("Structures: 3D 3x3x5 frame (30 blocks: floor, 4 corner pillars, roof) - removing a pillar block or a roof corner keeps all remaining blocks in one component"));
		}

		// ---- 4) two rooms joined by a single bridge block: removing the bridge yields exactly 2 components
		{
			FExoStructure S;
			S.GridKind = 0;
			for (int32 Y = 0; Y < 2; ++Y) { for (int32 X = 0; X < 2; ++X) { AddBlock(S, Wood, FIntVector(X, Y, 0)); } }      // left 2x2: indices 0..3
			AddBlock(S, Wood, FIntVector(2, 0, 0));                                                                               // bridge: index 4
			for (int32 Y = 0; Y < 2; ++Y) { for (int32 X = 3; X < 5; ++X) { AddBlock(S, Wood, FIntVector(X, Y, 0)); } }      // right 2x2: indices 5..8
			Finish(S);
			bool bOk = S.Blocks.Num() == 9 && SingleComp(SplitDisconnected(S), 9);
			RemoveAt(S, 4);
			const TArray<TArray<int32>> Comps = SplitDisconnected(S);
			bOk &= AllComponentsValid(Comps, 8) && Comps.Num() == 2 && Comps[0].Num() == 4 && Comps[1].Num() == 4
				&& Comps[0][0] == 0 && Comps[0][3] == 3 && Comps[1][0] == 4 && Comps[1][3] == 7;
			Check(bOk, TEXT("Structures: two 2x2 rooms joined by one bridge block - bridge removed -> exactly 2 components {0..3} and {4..7}, sorted and deterministic"));
		}

		// ---- 5) T-junction: leaf removal keeps 1 component; hub removal separates the three arms deterministically
		{
			FExoStructure S;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(-2, 0, 0)); // 0 left arm
			AddBlock(S, Wood, FIntVector(-1, 0, 0)); // 1
			AddBlock(S, Wood, FIntVector(0, 0, 0));  // 2 junction
			AddBlock(S, Wood, FIntVector(1, 0, 0));  // 3 right arm
			AddBlock(S, Wood, FIntVector(2, 0, 0));  // 4
			AddBlock(S, Wood, FIntVector(0, 1, 0));  // 5 stem
			AddBlock(S, Wood, FIntVector(0, 2, 0));  // 6
			Finish(S);
			bool bOk = SingleComp(SplitDisconnected(S), 7);
			// leaf first: removing block 0 leaves 6 blocks connected through the hub
			FExoStructure Leaf = S;
			RemoveAt(Leaf, 0);
			bOk &= SingleComp(SplitDisconnected(Leaf), 6);
			// hub removed: 3 components {0,1} {2,3} {4,5}
			RemoveAt(S, 2);
			const TArray<TArray<int32>> Comps = SplitDisconnected(S);
			bOk &= AllComponentsValid(Comps, 6) && Comps.Num() == 3;
			if (bOk)
			{
				bOk &= Comps[0].Num() == 2 && Comps[0][0] == 0 && Comps[0][1] == 1;
				bOk &= Comps[1].Num() == 2 && Comps[1][0] == 2 && Comps[1][1] == 3;
				bOk &= Comps[2].Num() == 2 && Comps[2][0] == 4 && Comps[2][1] == 5;
			}
			Check(bOk, TEXT("Structures: T-junction (7 blocks) - removing a leaf keeps 6 blocks connected; removing the hub block splits into 3 deterministic components {0,1} {2,3} {4,5}"));
		}

		// ---- 6) diagonal-only contact is NOT a connection; a bridging block joins them; partial face contact connects
		{
			FExoStructure S;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			AddBlock(S, Wood, FIntVector(1, 1, 0));
			AddBlock(S, Wood, FIntVector(0, 0, 1));
			AddBlock(S, Wood, FIntVector(1, 1, 1));
			Finish(S);
			const TArray<TArray<int32>> CompsDiag = SplitDisconnected(S);
			bool bOk = CompsDiag.Num() == 2 && CompsDiag[0].Num() == 2 && CompsDiag[1].Num() == 2
				&& CompsDiag[0][0] == 0 && CompsDiag[0][1] == 2 && CompsDiag[1][0] == 1 && CompsDiag[1][1] == 3;
			AddBlock(S, Wood, FIntVector(1, 0, 0));
			AddBlock(S, Wood, FIntVector(0, 1, 1));
			Finish(S);
			bOk &= SingleComp(SplitDisconnected(S), 6);

			// partial face contact: 2x1x1 refiner at (0,0,0) occupies (0,0,0)+(1,0,0); a 1x1 block on the side of ONE of its cells touches
			// only half of the long face and must still connect; a distant block stays separate until a chain joins it.
			FExoStructure P;
			P.GridKind = 0;
			AddBlock(P, RefinerId, FIntVector(0, 0, 0));
			AddBlock(P, Wood, FIntVector(1, 1, 0));
			AddBlock(P, Wood, FIntVector(0, 3, 0));
			Finish(P);
			const TArray<TArray<int32>> CompsPartial = SplitDisconnected(P);
			bOk &= CompsPartial.Num() == 2 && CompsPartial[0].Num() == 2 && CompsPartial[0][0] == 0 && CompsPartial[0][1] == 1 && CompsPartial[1].Num() == 1 && CompsPartial[1][0] == 2;
			AddBlock(P, Wood, FIntVector(0, 1, 0));
			AddBlock(P, Wood, FIntVector(0, 2, 0));
			Finish(P);
			bOk &= SingleComp(SplitDisconnected(P), 5);
			Check(bOk, TEXT("Structures: diagonal-only contact separates (two diagonal pairs -> 2 components), bridging blocks connect them; multi-cell partial face contact (1x1 on one cell of a 2x1 refiner side) connects, a chain of face-contacting blocks closes the gap"));
		}

		// ---- 7) rotated 1x1 cube wall: the visual cell is the occupancy cell; neighbours around the visual box stay connected
		{
			FExoStructure S;
			S.GridKind = 0;
			AddBlock(S, Wood, FIntVector(0, 0, 0));
			AddBlock(S, Wood, FIntVector(2, 0, 0), Y90); // visual cell (1,0,0), base cell (2,0,0)
			AddBlock(S, Wood, FIntVector(2, 0, 0));      // visual/occupancy cell (2,0,0)
			AddBlock(S, Wood, FIntVector(3, 0, 0));
			Finish(S);
			bool bOk = S.FindBlockAtCell(FIntVector(1, 0, 0)) == 1 && S.FindBlockAtCell(FIntVector(2, 0, 0)) == 2
				&& S.FindBlockAtCell(FIntVector(3, 0, 0)) == 3 && S.CellToBlock.Num() == 4
				&& SingleComp(SplitDisconnected(S), 4);
			// removing the left end keeps the rotated cube + right wall connected
			FExoStructure A = S;
			RemoveAt(A, 0);
			bOk &= SingleComp(SplitDisconnected(A), 3);
			// removing the block at (2,0,0) keeps block 3 attached through the rotated cube's legacy base cell (2,0,0)
			FExoStructure B = S;
			RemoveAt(B, 2);
			bOk &= SingleComp(SplitDisconnected(B), 3);
			// the rotated cube removed: blocks 0 and 2 are separated by the removed visual cell (1,0,0)? no - block at (2,0,0) was block 2 (kept), (0,0) and (2,0) are not adjacent -> 2 components
			FExoStructure C = S;
			RemoveAt(C, 1);
			const TArray<TArray<int32>> CompsC = SplitDisconnected(C);
			bOk &= CompsC.Num() == 2 && CompsC[0].Num() == 1 && CompsC[0][0] == 0 && CompsC[1].Num() == 2 && CompsC[1][0] == 1 && CompsC[1][1] == 2;
			Check(bOk, TEXT("Structures: wall with a 90-deg yawed cube (recorded cell (2,0,0), visual cell (1,0,0)) - occupancy maps the visual cell, the wall is one component, removing the end or the neighbour keeps local contact, removing the rotated cube splits {0} and {1,2}"));
		}

		// ---- 8) rotated multi-cell solar panel (2x1x1) for all 4 yaw steps: neighbours placed around the VISUAL footprint connect
		{
			bool bOk = true;
			const FQuat Rots[4] = { FQuat::Identity, Y90, Y180, Y270 };
			for (int32 r = 0; r < 4 && bOk; ++r)
			{
				FExoStructure S;
				S.GridKind = 0;
				const FIntVector C(10, 10, 0);
				AddBlock(S, SolarId, C, Rots[r]);
				const FExoBlockFootprint F = BlockFootprintForPlacement(SolarDef, S.GridKind, C, Rots[r]);
				const int32 SolarCells = F.SizeCells.X * F.SizeCells.Y * F.SizeCells.Z;
				// 5 neighbours around the visual footprint (4 sides + top at the -X/-Y corner)
				AddBlock(S, Wood, FIntVector(F.MinCell.X + F.SizeCells.X, F.MinCell.Y, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X - 1, F.MinCell.Y, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X, F.MinCell.Y + F.SizeCells.Y, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X, F.MinCell.Y - 1, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X, F.MinCell.Y, F.MinCell.Z + 1));
				Finish(S);
				bOk &= SingleComp(SplitDisconnected(S), 6);
				bOk &= S.CellToBlock.Num() == SolarCells + 5 && S.FindBlockAtCell(F.MinCell) == 0;
				// remove the top neighbour: the remaining solar + 4 side neighbours are still one component
				RemoveAt(S, 5);
				bOk &= SingleComp(SplitDisconnected(S), 5);
				// remove the +X side neighbour too (it sits on the solar's recorded base cell for yaw 90/270): still connected
				RemoveAt(S, 1);
				bOk &= SingleComp(SplitDisconnected(S), 4);
			}
			// user scenario: solar rotated 90 in a wall/floor; breaking a nearby unrelated block must not detach the blocks resting on it
			Check(bOk, TEXT("Structures: solar panel (2x1x1) at yaw 0/90/180/270 - neighbours around its visual footprint (sides + top) are all in one component, occupancy maps the rotated cells, removing the top or +X neighbour leaves the rest connected"));
		}

		// ---- 9) vehicle tracks (centre pivot) at yaw 90/270: visual footprint connectivity, wheels invariant
		{
			bool bOk = true;
			auto CheckVehicleAt = [&](FName DefId, const FExoBlockDef* Def, const FQuat& Rot, const FIntVector& C) -> bool
			{
				FExoStructure S;
				S.GridKind = 0;
				AddBlock(S, DefId, C, Rot);
				const FExoBlockFootprint F = BlockFootprintForPlacement(Def, 0, C, Rot);
				const int32 Cells = F.SizeCells.X * F.SizeCells.Y * F.SizeCells.Z;
				// 5 neighbours around the visual footprint
				AddBlock(S, Wood, FIntVector(F.MinCell.X + F.SizeCells.X, F.MinCell.Y, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X - 1, F.MinCell.Y, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X, F.MinCell.Y + F.SizeCells.Y, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X, F.MinCell.Y - 1, F.MinCell.Z));
				AddBlock(S, Wood, FIntVector(F.MinCell.X, F.MinCell.Y, F.MinCell.Z + F.SizeCells.Z));
				Finish(S);
				bool bLocal = SingleComp(SplitDisconnected(S), 6) && S.CellToBlock.Num() == Cells + 5 && S.FindBlockAtCell(F.MinCell) == 0;
				RemoveAt(S, 1); // drop the neighbour on the +X visual side
				bLocal &= SingleComp(SplitDisconnected(S), 5);
				return bLocal;
			};
			bOk &= CheckVehicleAt(Track15, Track15Def, Y90, FIntVector(10, 10, 0));
			bOk &= CheckVehicleAt(Track15, Track15Def, Y270, FIntVector(10, 10, 0));
			bOk &= CheckVehicleAt(Track29, Track29Def, Y90, FIntVector(10, 10, 0));
			bOk &= CheckVehicleAt(Track29, Track29Def, Y180, FIntVector(10, 10, 0));
			bOk &= CheckVehicleAt(Track316, Track316Def, Y90, FIntVector(10, 10, 0));
			bOk &= CheckVehicleAt(Track316, Track316Def, Y270, FIntVector(10, 10, 0));
			bOk &= CheckVehicleAt(Wheel3, Wheel3Def, Y90, FIntVector(10, 10, 0));
			// legacy base-cell adjacency: a block mounted on the recorded base column of a yawed track stays connected
			{
				FExoStructure L;
				L.GridKind = 0;
				AddBlock(L, Track15, FIntVector(10, 10, 0), Y90);
				AddBlock(L, Wood, FIntVector(10, 10, 1)); // above the recorded base cell, far from the visual footprint
				Finish(L);
				bOk &= SingleComp(SplitDisconnected(L), 2);
			}
			Check(bOk, TEXT("Structures: tracks track_1x5/2x9/3x16 (centre-pivot rotated footprints) and wheel_3x3 at yaw 0/90/180/270 - neighbours around the visual footprint stay connected, removing a side neighbour keeps the component, legacy base-cell adjacency stays connected"));
		}

		// ---- 10) overlapping footprints / duplicate cells: union-find keeps every block in exactly one component
		{
			bool bOk = true;
			// duplicate Cell at (0,0,0): refiner (2x1) + 1x1 cube at the same min cell + cube on the refiner's second cell + neighbour
			FExoStructure A;
			A.GridKind = 0;
			AddBlock(A, RefinerId, FIntVector(0, 0, 0));
			AddBlock(A, Wood, FIntVector(0, 0, 0));
			AddBlock(A, Wood, FIntVector(1, 0, 0));
			AddBlock(A, Wood, FIntVector(2, 0, 0));
			Finish(A);
			const TArray<TArray<int32>> CompsA = SplitDisconnected(A);
			bOk &= AllComponentsValid(CompsA, 4) && SingleComp(CompsA, 4);
			// the old BFS seed-cell bug: block 0's Cell (0,0,0) is owned by the late block 1; still all connected
			FExoStructure B;
			B.GridKind = 0;
			AddBlock(B, Wood, FIntVector(0, 0, 0));          // 0
			AddBlock(B, RefinerId, FIntVector(-1, 0, 0));    // 1 occupies (-1,0,0) and (0,0,0) -> overlaps block 0
			AddBlock(B, Wood, FIntVector(1, 0, 0));          // 2 adjacent to block 0 only
			Finish(B);
			const TArray<TArray<int32>> CompsB = SplitDisconnected(B);
			bOk &= AllComponentsValid(CompsB, 3) && SingleComp(CompsB, 3);
			// rotated footprint overlapping a cube (visual cell of a yaw-90 refiner)
			FExoStructure C;
			C.GridKind = 0;
			AddBlock(C, RefinerId, FIntVector(5, 5, 0), Y90); // visual cells (4,5,0),(4,6,0)
			AddBlock(C, Wood, FIntVector(4, 6, 0));           // overlaps the visual footprint
			AddBlock(C, Wood, FIntVector(5, 7, 0));           // adjacent to (4,7)? no: (4,6)+(1,1)? not adjacent to visual cells; adjacent to nothing -> separate
			Finish(C);
			const TArray<TArray<int32>> CompsC = SplitDisconnected(C);
			bOk &= AllComponentsValid(CompsC, 3) && CompsC.Num() == 2 && CompsC[0].Num() == 2 && CompsC[0][0] == 0 && CompsC[0][1] == 1
				&& CompsC[1].Num() == 1 && CompsC[1][0] == 2;
			// a 40-block mixed rotated layout: every block appears in exactly one component
			FExoStructure D;
			D.GridKind = 0;
			for (int32 i = 0; i < 40; ++i)
			{
				const FQuat R = (i % 4 == 0) ? Y90 : ((i % 4 == 1) ? Y180 : ((i % 4 == 2) ? Y270 : FQuat::Identity));
				const FName Id = (i % 5 == 0) ? SolarId : ((i % 7 == 0) ? RefinerId : Wood);
				AddBlock(D, Id, FIntVector((i % 8) * 2, (i / 8) * 3, 0), R);
			}
			Finish(D);
			const TArray<TArray<int32>> CompsD = SplitDisconnected(D);
			bOk &= AllComponentsValid(CompsD, 40) && TotalComponentBlocks(CompsD) == 40;
			Check(bOk, TEXT("Structures: overlapping/duplicate-cell footprints (refiner+cube same cell, rotated refiner visual footprint overlapped by a cube, 40-block mixed rotated layout) - union-find puts every block in exactly one component, overlapping blocks connect"));
		}

		// ---- 11) ExtractComponent / MergeBlocksInto round-trip, CanMergeStructures / AreStructuresTouching with rotated blocks
		{
			FExoStructure S;
			S.Id = 7;
			S.GridKind = 0;
			S.OriginCm = FVector(100.0, 200.0, 0.0);
			AddBlock(S, Wood, FIntVector(0, 0, 0));          // 0 tail
			AddBlock(S, Wood, FIntVector(1, 0, 0));          // 1 bridge
			AddBlock(S, SolarId, FIntVector(3, 0, 0), Y90);  // 2 visual cells (2,0,0),(2,1,0)
			AddBlock(S, Wood, FIntVector(2, 1, 1));          // 3 on top of the solar's +Y visual cell
			AddBlock(S, Wood, FIntVector(3, 1, 0));          // 4 side neighbour of the solar visual cells
			Finish(S);
			bool bOk = SingleComp(SplitDisconnected(S), 5);
			RemoveAt(S, 1); // remove the bridge
			const TArray<TArray<int32>> Comps = SplitDisconnected(S);
			bOk &= AllComponentsValid(Comps, 4) && Comps.Num() == 2 && Comps[0].Num() == 1 && Comps[0][0] == 0 && Comps[1].Num() == 3;
			if (!bOk)
			{
				Check(false, TEXT("Structures: extract/merge round-trip body failed to produce the expected 2 components"));
			}
			else
			{
				// Extract the solar component (indices in the reduced structure: solar=1, wood on top=2, side=3)
				const TSharedPtr<FExoStructure> Extracted = ExtractComponent(S, Comps[1], 99);
				bOk &= Extracted.IsValid() && Extracted->Id == 99 && Extracted->Blocks.Num() == 3 && Extracted->OriginCm.Equals(S.OriginCm, 1e-6)
					&& Extracted->Rotation.Equals(S.Rotation, 1e-6) && Extracted->GridKind == S.GridKind;
				if (bOk)
				{
					// indices re-seeded, local rotation preserved, occupancy rebuilt at visual cells
					ExoStructureOps::RebuildOccupancy(*Extracted);
					for (int32 i = 0; i < Extracted->Blocks.Num(); ++i)
					{
						bOk &= Extracted->Blocks[i].Index == i;
					}
					bOk &= Extracted->Blocks[0].LocalRot.Equals(Y90, 1e-4);
					const FExoBlockFootprint SolarFP = BlockFootprintCells(*Extracted, Extracted->Blocks[0]);
					bOk &= SolarFP == FP(FIntVector(2, 0, 0), FIntVector(1, 2, 1));
					bOk &= Extracted->FindBlockAtCell(FIntVector(2, 0, 0)) == 0 && Extracted->FindBlockAtCell(FIntVector(2, 1, 0)) == 0
						&& Extracted->FindBlockAtCell(FIntVector(3, 0, 0)) == INDEX_NONE; // recorded base cell of the solar is free
					bOk &= Extracted->CellToBlock.Num() == 2 + 1 + 1;
					bOk &= SingleComp(SplitDisconnected(*Extracted), 3);
				}

				// Keep only the first component in S (as the RemoveBlock split path does: extracted blocks leave the source).
				{
					const FExoBlockInstance KeptBlock = S.Blocks[Comps[0][0]];
					S.Blocks.Reset();
					S.Blocks.Add(KeptBlock);
					ExoStructureOps::RebuildOccupancy(S);
				}
				// Merge round-trip: shift the extracted component next to the kept block (0,0,0) and merge.
				// Extracted occupies (2,0),(2,1),(3,1) in its own lattice; shift by (-2,1,0): solar visual cells (2,0),(2,1) -> (0,1),(0,2);
				// side (3,1) -> (1,2). Block 0 at (0,0) touches (0,1) face-to-face.
				TSharedPtr<FExoStructure> Other = MakeShared<FExoStructure>(*Extracted);
				Other->Id = 8;
				Other->OriginCm = S.OriginCm + FVector(-200.0, 100.0, 0.0);
				FIntVector Offset;
				bOk &= CanMergeStructures(S, *Other, Offset) && Offset == FIntVector(-2, 1, 0);
				bOk &= AreStructuresTouching(S, *Other, Offset);
				const FIntVector FarOffset(-10, -10, 0);
				bOk &= !AreStructuresTouching(S, *Other, FarOffset);
				if (bOk)
				{
					MergeBlocksInto(S, *Other, Offset);
					ExoStructureOps::RebuildOccupancy(S);
					bOk &= S.Blocks.Num() == 4 && S.Blocks[0].Cell == FIntVector(0, 0, 0) && S.Blocks[1].Cell == FIntVector(1, 1, 0)
						&& S.Blocks[1].LocalRot.Equals(Y90, 1e-4) && S.Blocks[3].Index == 3 && S.Blocks[3].Cell == FIntVector(1, 2, 0);
					bOk &= SingleComp(SplitDisconnected(S), 4);
					// rotated solar footprint now at (0,1),(0,2), merged neighbour at (1,2), wood on top at (0,2,1)
					bOk &= S.FindBlockAtCell(FIntVector(0, 1, 0)) == 1 && S.FindBlockAtCell(FIntVector(0, 2, 0)) == 1
						&& S.FindBlockAtCell(FIntVector(1, 2, 0)) == 3 && S.FindBlockAtCell(FIntVector(3, 0, 0)) == INDEX_NONE;
				}
				Check(bOk, TEXT("Structures: ExtractComponent + MergeBlocksInto round-trip with a yaw-90 solar panel - extracted blocks re-indexed, LocalRot kept, occupancy on visual cells; CanMergeStructures offset (-2,1,0) touches, far offset does not; MergeBlocksInto reconnects into one component"));
			}
		}

		// ---- 12) block removal at index 0 / middle / last: indices + occupancy rebuilt, no stale CellToBlock
		{
			bool bOk = true;
			FExoStructure S;
			S.GridKind = 0;
			for (int32 i = 0; i < 5; ++i)
			{
				AddBlock(S, Wood, FIntVector(i, 0, 0));
			}
			Finish(S);
			// remove index 0
			FExoStructure A = S;
			RemoveAt(A, 0);
			bOk &= A.Blocks.Num() == 4 && SingleComp(SplitDisconnected(A), 4);
			for (int32 i = 0; i < 4; ++i)
			{
				bOk &= A.Blocks[i].Index == i && A.FindBlockAtCell(FIntVector(i + 1, 0, 0)) == i;
			}
			bOk &= A.CellToBlock.Num() == 4 && A.FindBlockAtCell(FIntVector(0, 0, 0)) == INDEX_NONE;
			// remove index 4 (last)
			FExoStructure B = S;
			RemoveAt(B, 4);
			bOk &= B.Blocks.Num() == 4 && SingleComp(SplitDisconnected(B), 4) && B.CellToBlock.Num() == 4 && B.FindBlockAtCell(FIntVector(4, 0, 0)) == INDEX_NONE;
			for (int32 i = 0; i < 4; ++i)
			{
				bOk &= B.Blocks[i].Index == i && B.FindBlockAtCell(FIntVector(i, 0, 0)) == i;
			}
			// remove middle (index 2): 2 components {0,1} and {2,3}
			FExoStructure C = S;
			RemoveAt(C, 2);
			const TArray<TArray<int32>> Comps = SplitDisconnected(C);
			bOk &= Comps.Num() == 2 && Comps[0].Num() == 2 && Comps[0][0] == 0 && Comps[0][1] == 1 && Comps[1].Num() == 2 && Comps[1][0] == 2 && Comps[1][1] == 3;
			for (int32 i = 0; i < 4; ++i)
			{
				bOk &= C.Blocks[i].Index == i;
			}
			bOk &= C.FindBlockAtCell(FIntVector(2, 0, 0)) == INDEX_NONE && C.FindBlockAtCell(FIntVector(3, 0, 0)) == 2 && C.FindBlockAtCell(FIntVector(4, 0, 0)) == 3; // removed cell cleared, indices shifted down
			// removing a rotated multi-cell block restores occupancy cleanly (its visual cells become free, reindexed)
			FExoStructure D;
			D.GridKind = 0;
			AddBlock(D, RefinerId, FIntVector(0, 0, 0), Y90); // 2x1 yaw 90: min (-1,0,0), visual cells (-1,0,0),(-1,1,0)
			AddBlock(D, Wood, FIntVector(0, 0, 0));
			AddBlock(D, Wood, FIntVector(0, 1, 0));
			Finish(D);
			RemoveAt(D, 0);
			bOk &= D.Blocks.Num() == 2 && D.Blocks[0].Index == 0 && D.Blocks[1].Index == 1 && D.CellToBlock.Num() == 2;
			bOk &= D.FindBlockAtCell(FIntVector(-1, 0, 0)) == INDEX_NONE && D.FindBlockAtCell(FIntVector(-1, 1, 0)) == INDEX_NONE
				&& D.FindBlockAtCell(FIntVector(0, 0, 0)) == 0 && D.FindBlockAtCell(FIntVector(0, 1, 0)) == 1;
			Check(bOk, TEXT("Structures: removing blocks at index 0 / middle / last reindexes Blocks[i].Index = i and rebuilds CellToBlock from visual footprints (no stale cells, rotated multi-cell footprint vacated, middle removal yields 2 components)"));
		}

		// ---- 13) 100-block chain + performance sanity (400-block slab repeated splits)
		{
			FExoStructure Chain;
			Chain.GridKind = 0;
			for (int32 i = 0; i < 100; ++i)
			{
				AddBlock(Chain, Wood, FIntVector(i, 0, 0));
			}
			Finish(Chain);
			bool bOk = Chain.CellToBlock.Num() == 100 && SingleComp(SplitDisconnected(Chain), 100);
			RemoveAt(Chain, 50);
			const TArray<TArray<int32>> Comps = SplitDisconnected(Chain);
			bOk &= AllComponentsValid(Comps, 99) && Comps.Num() == 2 && Comps[0].Num() == 50 && Comps[1].Num() == 49
				&& Comps[0][0] == 0 && Comps[0][49] == 49 && Comps[1][0] == 50 && Comps[1][48] == 98;

			Check(bOk, TEXT("Structures: 100-block chain - 1 component; removing the middle block yields 2 sorted components of 50 and 49 blocks"));

			// performance sanity: 20x20 single-layer slab (400 blocks) split 20x with one hole in the middle; must stay fast.
			FExoStructure Slab;
			Slab.GridKind = 0;
			for (int32 Y = 0; Y < 20; ++Y)
			{
				for (int32 X = 0; X < 20; ++X)
				{
					AddBlock(Slab, Wood, FIntVector(X, Y, 0));
				}
			}
			Finish(Slab);
			RemoveAt(Slab, 10 * 20 + 10); // centre hole (10,10)
			bool bPerfOk = true;
			const double T0 = FPlatformTime::Seconds();
			for (int32 Iter = 0; Iter < 20; ++Iter)
			{
				const TArray<TArray<int32>> SlabComps = SplitDisconnected(Slab);
				if (SlabComps.Num() != 1 || SlabComps[0].Num() != 399)
				{
					bPerfOk = false;
				}
			}
			const double ElapsedMs = (FPlatformTime::Seconds() - T0) * 1000.0;
			bPerfOk &= ElapsedMs < 2000.0;
			Check(bPerfOk, FString::Printf(TEXT("Structures: performance - 399-block slab with a hole split 20 times in %.1f ms (all one component, < 2000 ms)"), ElapsedMs));
		}

		// ---- 14) subsystem integration: InstallLoadedStructures + RemoveBlockAuthoritative (rotated removal, split into new ids, state inheritance, last-block destroy)
		{
			UExoConstructionSubsystem* Sub = NewObject<UExoConstructionSubsystem>(GetTransientPackage());
			Sub->AddToRoot();
			bool bOk = true;
			{
				TSharedPtr<FExoStructure> S = MakeShared<FExoStructure>();
				S->Id = 7;
				S->OwnerPlayerId = 42;
				S->AccessMode = 1;
				S->OriginCm = FVector(100.0, 200.0, 300.0);
				S->Rotation = Y180; // rotated structure lattice
				S->GridKind = 0;
				S->bHasRespawnPoint = true;
				S->RespawnLocationCm = FVector(180.0, 250.0, 400.0);
				S->AllowedUsePlayers.Add(5);
				S->AllowedBuildPlayers.Add(6);
				for (int32 X = 0; X < 5; ++X)
				{
					AddBlock(*S, Wood, FIntVector(X, 0, 0)); // 0..4 row
				}
				AddBlock(*S, Wood, FIntVector(4, 1, 0), Y90); // 5: visual cell (3,1,0)? wait yaw 90 at (4,1,0) -> visual (3,1,0) above block 3
				ExoStructureOps::RebuildOccupancy(*S);
				bOk &= SingleComp(SplitDisconnected(*S), 6) && S->FindBlockAtCell(FIntVector(3, 1, 0)) == 5;

				TArray<TSharedPtr<FExoStructure>> Loaded;
				Loaded.Add(S);
				Sub->InstallLoadedStructures(MoveTemp(Loaded));
				bOk &= Sub->GetStructures().Num() == 1 && Sub->FindStructure(7).IsValid();

				// A) break the rotated block 5: remaining 5-block row stays one structure (no split), indices re-seeded, occupancy cleared at its visual cell
				bOk &= Sub->RemoveBlockAuthoritative(7, 5, nullptr);
				const TSharedPtr<FExoStructure> AfterA = Sub->FindStructure(7);
				bOk &= AfterA.IsValid() && Sub->GetStructures().Num() == 1 && AfterA->Blocks.Num() == 5;
				bOk &= AfterA->FindBlockAtCell(FIntVector(3, 1, 0)) == INDEX_NONE && AfterA->FindBlockAtCell(FIntVector(4, 0, 0)) == 4
					&& AfterA->CellToBlock.Num() == 5;
				for (int32 i = 0; i < AfterA->Blocks.Num(); ++i)
				{
					bOk &= AfterA->Blocks[i].Index == i;
				}

				// B) break the bridge block at (2,0,0) (index 2): split into kept id 7 {0,1} and new id 8 {2,3} (old cells (3,0,0),(4,0,0))
				bOk &= Sub->RemoveBlockAuthoritative(7, 2, nullptr);
				const TSharedPtr<FExoStructure> Kept = Sub->FindStructure(7);
				const TSharedPtr<FExoStructure> NewS = Sub->FindStructure(8);
				bOk &= Kept.IsValid() && NewS.IsValid() && Sub->GetStructures().Num() == 2;
				if (Kept.IsValid() && NewS.IsValid())
				{
					bOk &= Kept->Blocks.Num() == 2 && NewS->Blocks.Num() == 2;
					bOk &= Kept->Blocks[0].Cell == FIntVector(0, 0, 0) && Kept->Blocks[1].Cell == FIntVector(1, 0, 0);
					bOk &= NewS->Blocks[0].Cell == FIntVector(3, 0, 0) && NewS->Blocks[1].Cell == FIntVector(4, 0, 0);
					bOk &= Kept->CellToBlock.Num() == 2 && NewS->CellToBlock.Num() == 2;
					bOk &= Kept->Blocks[0].Index == 0 && Kept->Blocks[1].Index == 1 && NewS->Blocks[0].Index == 0 && NewS->Blocks[1].Index == 1;
					// state inheritance
					bOk &= NewS->OwnerPlayerId == 42 && NewS->AccessMode == 1 && NewS->OriginCm.Equals(S->OriginCm, 1e-6)
						&& NewS->Rotation.Equals(S->Rotation, 1e-6) && NewS->GridKind == 0 && NewS->Version == 1 && NewS->bDirtyPower;
					bOk &= NewS->bHasRespawnPoint && NewS->RespawnLocationCm.Equals(FVector(180.0, 250.0, 400.0), 1e-6)
						&& NewS->AllowedUsePlayers.Num() == 1 && NewS->AllowedUsePlayers[0] == 5
						&& NewS->AllowedBuildPlayers.Num() == 1 && NewS->AllowedBuildPlayers[0] == 6;
					bOk &= SingleComp(SplitDisconnected(*Kept), 2) && SingleComp(SplitDisconnected(*NewS), 2);
					bOk &= NewS->FindBlockAtCell(FIntVector(4, 0, 0)) == 1 && Kept->FindBlockAtCell(FIntVector(1, 0, 0)) == 1;
				}

				// C) last block removals destroy the structures
				bOk &= Sub->RemoveBlockAuthoritative(7, 1, nullptr) && Sub->FindStructure(7).IsValid() && Sub->FindStructure(7)->Blocks.Num() == 1;
				bOk &= Sub->RemoveBlockAuthoritative(7, 0, nullptr) && !Sub->FindStructure(7).IsValid();
				bOk &= Sub->GetStructures().Num() == 1 && Sub->FindStructure(8).IsValid();
				bOk &= Sub->RemoveBlockAuthoritative(8, 0, nullptr) && Sub->GetStructures().Num() == 1;
				bOk &= Sub->RemoveBlockAuthoritative(8, 0, nullptr) && Sub->GetStructures().Num() == 0;
			}
			// D) old-save layout: rotated cube stored at Cell (2,0,0) (visual (1,0,0)); neighbours snapped around its recorded cell and around its visual cell stay in one component after load
			{
				TSharedPtr<FExoStructure> Old = MakeShared<FExoStructure>();
				Old->Id = 20;
				Old->GridKind = 0;
				AddBlock(*Old, Wood, FIntVector(2, 0, 0), Y90); // 0 visual (1,0,0), base (2,0,0)
				AddBlock(*Old, Wood, FIntVector(2, 1, 0));      // 1 adjacent to base (2,0,0)
				AddBlock(*Old, Wood, FIntVector(1, 1, 0));      // 2 adjacent to visual (1,0,0)
				AddBlock(*Old, Wood, FIntVector(3, 0, 0));      // 3 adjacent to base (2,0,0) and to 2,0,0? visual footprint of 0 is (1,0,0) so 3 is 2 cells away visually
				ExoStructureOps::RebuildOccupancy(*Old);
				bOk &= Old->FindBlockAtCell(FIntVector(1, 0, 0)) == 0 && Old->FindBlockAtCell(FIntVector(2, 0, 0)) == INDEX_NONE;
				bOk &= SingleComp(SplitDisconnected(*Old), 4);
				TArray<TSharedPtr<FExoStructure>> Loaded;
				Loaded.Add(Old);
				Sub->InstallLoadedStructures(MoveTemp(Loaded));
				// remove the rotated cube: remaining blocks split into {1,2} (face-touching at (2,1),(1,1)) and {3} at (3,0,0) -> 2 structures
				bOk &= Sub->RemoveBlockAuthoritative(20, 0, nullptr);
				int32 Sum = 0;
				for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Sub->GetStructures())
				{
					if (Pair.Value.IsValid())
					{
						Sum += Pair.Value->Blocks.Num();
						bOk &= SingleComp(SplitDisconnected(*Pair.Value), Pair.Value->Blocks.Num());
					}
				}
				bOk &= Sum == 3 && Sub->GetStructures().Num() == 2;
			}
			Sub->RemoveFromRoot();
			Check(bOk, TEXT("Structures integration: transient subsystem InstallLoadedStructures + RemoveBlockAuthoritative - breaking a yaw-90 block clears its visual cells and keeps the row; breaking a bridge splits into kept id (lowest block) + new id with inherited owner/access/origin/rotation/grid/respawn/permissions, reindexed blocks and occupancy; last block destroys the structure; old-save rotated cube neighbours load connected and split cleanly when the cube is removed"));
		}
	}
}
