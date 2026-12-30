// ExoWorld Stage 6.0 — pure wall-merge logic + selftests (Agent BLOCK-GEN).
#include "Construction/ExoBlockMerge.h"
#include "Construction/ExoBlockRegistry.h"

namespace ExoBlockMerge
{
	EMergeClass ClassForDef(const FExoBlockDef& Def)
	{
		const FString Id = Def.Id.ToString();
		if (Id == TEXT("wood_block")) { return EMergeClass::WoodBlock; }
		if (Id == TEXT("stone_block")) { return EMergeClass::StoneBlock; }
		if (Id == TEXT("iron_sheathing")) { return EMergeClass::MetalBlock; }
		if (Id == TEXT("wood_wall")) { return EMergeClass::WoodWall; }
		if (Id == TEXT("stone_wall")) { return EMergeClass::StoneWall; }
		if (Id == TEXT("wood_floor")) { return EMergeClass::WoodFloor; }
		if (Id == TEXT("stone_floor")) { return EMergeClass::StoneFloor; }
		if (Id == TEXT("wood_ceiling")) { return EMergeClass::WoodCeiling; }
		if (Id == TEXT("stone_ceiling")) { return EMergeClass::StoneCeiling; }
		if (Id == TEXT("plate_wood")) { return EMergeClass::WoodPlate; }
		if (Id == TEXT("plate_stone")) { return EMergeClass::StonePlate; }
		if (Id == TEXT("plate_metal")) { return EMergeClass::MetalPlate; }
		return EMergeClass::None;
	}

	uint8 AllowedAxes(EMergeClass Class)
	{
		switch (Class)
		{
		case EMergeClass::WoodBlock:
		case EMergeClass::StoneBlock:
		case EMergeClass::MetalBlock:
			return 0x7; // X | Y | Z
		case EMergeClass::WoodWall:
		case EMergeClass::StoneWall:
		case EMergeClass::WoodPlate:
		case EMergeClass::StonePlate:
		case EMergeClass::MetalPlate:
			return 0x5; // X | Z (one vertical plane)
		case EMergeClass::WoodFloor:
		case EMergeClass::StoneFloor:
		case EMergeClass::WoodCeiling:
		case EMergeClass::StoneCeiling:
			return 0x3; // X | Y (one horizontal plane)
		default:
			return 0;
		}
	}

	FString MeshPathForClass(EMergeClass Class)
	{
		const TCHAR* Name = nullptr;
		switch (Class)
		{
		case EMergeClass::WoodBlock:
		case EMergeClass::StoneBlock:
		case EMergeClass::MetalBlock:
			Name = TEXT("SM_Con_merge_cube");
			break;
		case EMergeClass::WoodWall:
		case EMergeClass::StoneWall:
			Name = TEXT("SM_Con_merge_wall");
			break;
		case EMergeClass::WoodPlate:
		case EMergeClass::StonePlate:
		case EMergeClass::MetalPlate:
			Name = TEXT("SM_Con_merge_plate");
			break;
		case EMergeClass::WoodFloor:
		case EMergeClass::StoneFloor:
			Name = TEXT("SM_Con_merge_floor");
			break;
		case EMergeClass::WoodCeiling:
		case EMergeClass::StoneCeiling:
			Name = TEXT("SM_Con_merge_ceiling");
			break;
		default:
			return FString();
		}
		return FString::Printf(TEXT("/Game/Construction/Meshes/%s.%s"), Name, Name);
	}

	FString MaterialPathForClass(EMergeClass Class)
	{
		const TCHAR* Name = nullptr;
		switch (Class)
		{
		case EMergeClass::WoodBlock:
		case EMergeClass::WoodWall:
		case EMergeClass::WoodFloor:
		case EMergeClass::WoodCeiling:
		case EMergeClass::WoodPlate:
			Name = TEXT("MI_Con_Merge_WoodPlanks");
			break;
		case EMergeClass::StoneBlock:
		case EMergeClass::StoneWall:
		case EMergeClass::StoneFloor:
		case EMergeClass::StoneCeiling:
		case EMergeClass::StonePlate:
			Name = TEXT("MI_Con_Merge_StoneBrick");
			break;
		case EMergeClass::MetalBlock:
			Name = TEXT("MI_Con_Merge_MetalDark");
			break;
		case EMergeClass::MetalPlate:
			Name = TEXT("MI_Con_Merge_MetalPanel");
			break;
		default:
			return FString();
		}
		return FString::Printf(TEXT("/Game/Construction/Materials/%s.%s"), Name, Name);
	}

	bool IsMergeCandidate(const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		if (!Def || Block.Progress < 100)
		{
			return false;
		}
		if (ClassForDef(*Def) == EMergeClass::None)
		{
			return false;
		}
		// Rotated blocks keep the legacy per-block rendering (a rotated cube never lines up flush in the lattice).
		const FQuat Rot = Block.LocalRot.GetNormalized();
		return FMath::Abs(Rot.W) >= 0.9995f;
	}

	namespace
	{
		struct FCandidate
		{
			int32 BlockIndex = INDEX_NONE;
			FIntVector Cell = FIntVector::ZeroValue;
			EMergeClass Class = EMergeClass::None;
		};

		bool CellLess(const FCandidate& A, const FCandidate& B)
		{
			if (A.Cell.X != B.Cell.X) { return A.Cell.X < B.Cell.X; }
			if (A.Cell.Y != B.Cell.Y) { return A.Cell.Y < B.Cell.Y; }
			return A.Cell.Z < B.Cell.Z;
		}

		FIntVector AxisStep(int32 Axis)
		{
			return Axis == 0 ? FIntVector(1, 0, 0) : (Axis == 1 ? FIntVector(0, 1, 0) : FIntVector(0, 0, 1));
		}

		void EmitRun(const TArray<FCandidate>& Cands, const TArray<int32>& RunCands, EMergeClass Class, int32 Axis,
			const FIntVector& Start, int32 Length, TArray<FRun>& OutRuns, TArray<uint8>& OutHandled)
		{
			FRun Run;
			Run.Class = Class;
			Run.Axis = Axis;
			Run.Start = Start;
			Run.Length = Length;
			Run.Size = FIntVector(1, 1, 1);
			if (Length > 1)
			{
				if (Axis == 0) { Run.Size.X = Length; }
				else if (Axis == 1) { Run.Size.Y = Length; }
				else { Run.Size.Z = Length; }
			}
			Run.BlockIndices.Reserve(RunCands.Num());
			for (const int32 CandIdx : RunCands)
			{
				Run.BlockIndices.Add(Cands[CandIdx].BlockIndex);
				OutHandled[Cands[CandIdx].BlockIndex] = 1;
			}
			OutRuns.Add(MoveTemp(Run));
		}
	}

	void ComputeRuns(const FExoStructure& S, TArray<FRun>& OutRuns, TArray<uint8>& OutHandled)
	{
		OutRuns.Reset();
		const int32 NumBlocks = S.Blocks.Num();
		OutHandled.Reset();
		OutHandled.SetNumZeroed(NumBlocks);
		if (NumBlocks == 0)
		{
			return;
		}
		ExoBlocks::EnsureInit();

		TArray<FCandidate> Cands;
		Cands.Reserve(NumBlocks);
		for (int32 i = 0; i < NumBlocks; ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!IsMergeCandidate(B, Def))
			{
				continue;
			}
			if (ExoBlocks::SizeCellsFor(*Def, S.GridKind) != FIntVector(1, 1, 1))
			{
				continue;
			}
			FCandidate C;
			C.BlockIndex = i;
			C.Cell = B.Cell;
			C.Class = ClassForDef(*Def);
			Cands.Add(C);
		}
		if (Cands.Num() == 0)
		{
			return;
		}
		Cands.Sort(&CellLess);

		TMap<FIntVector, int32> CellToCand;
		CellToCand.Reserve(Cands.Num());
		for (int32 c = 0; c < Cands.Num(); ++c)
		{
			CellToCand.Add(Cands[c].Cell, c);
		}

		auto FindCand = [&CellToCand, &Cands](const FIntVector& Cell, EMergeClass Class) -> int32
		{
			const int32* Found = CellToCand.Find(Cell);
			if (Found && Cands.IsValidIndex(*Found) && Cands[*Found].Class == Class)
			{
				return *Found;
			}
			return INDEX_NONE;
		};

		const int32 NumClasses = static_cast<int32>(EMergeClass::Num);
		for (int32 ClassIdx = 1; ClassIdx < NumClasses; ++ClassIdx)
		{
			const EMergeClass Class = static_cast<EMergeClass>(ClassIdx);
			const uint8 Axes = AllowedAxes(Class);
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				if ((Axes & (1u << Axis)) == 0)
				{
					continue;
				}
				const FIntVector Step = AxisStep(Axis);
				for (int32 c = 0; c < Cands.Num(); ++c)
				{
					if (Cands[c].Class != Class || OutHandled[Cands[c].BlockIndex] != 0)
					{
						continue;
					}
					// Start only at the lowest cell of a line: an unhandled same-class neighbour behind us means this
					// block will be consumed by the run that starts there (earlier in sorted order).
					const int32 Prev = FindCand(Cands[c].Cell - Step, Class);
					if (Prev != INDEX_NONE && OutHandled[Cands[Prev].BlockIndex] == 0)
					{
						continue;
					}
					TArray<int32> RunCands;
					RunCands.Add(c);
					FIntVector Cur = Cands[c].Cell;
					while (true)
					{
						Cur = Cur + Step;
						const int32 Next = FindCand(Cur, Class);
						if (Next == INDEX_NONE || OutHandled[Cands[Next].BlockIndex] != 0)
						{
							break;
						}
						RunCands.Add(Next);
					}
					if (RunCands.Num() >= 2)
					{
						EmitRun(Cands, RunCands, Class, Axis, Cands[c].Cell, RunCands.Num(), OutRuns, OutHandled);
					}
				}
			}
		}

		// Singletons: every remaining candidate is emitted as a 1x1x1 run (same flush mesh/material as merged runs).
		for (int32 c = 0; c < Cands.Num(); ++c)
		{
			if (OutHandled[Cands[c].BlockIndex] != 0)
			{
				continue;
			}
			TArray<int32> One;
			One.Add(c);
			EmitRun(Cands, One, Cands[c].Class, 0, Cands[c].Cell, 1, OutRuns, OutHandled);
		}
	}

	// ======================================================================== selftests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Report = [&OutPass, &OutFail](bool bOk, const FString& Line)
		{
			if (bOk) { OutPass.Add(Line); } else { OutFail.Add(Line); }
		};
		ExoBlocks::EnsureInit();

		auto MakeStruct = [](int32 GridKind) -> FExoStructure
		{
			FExoStructure S;
			S.Id = 1;
			S.GridKind = static_cast<uint8>(GridKind);
			return S;
		};
		auto AddBlock = [](FExoStructure& S, const TCHAR* Id, const FIntVector& Cell, uint8 Progress = 100, const FQuat& Rot = FQuat::Identity) -> int32
		{
			FExoBlockInstance B;
			B.Index = S.Blocks.Num();
			B.DefId = FName(Id);
			B.Cell = Cell;
			B.Progress = Progress;
			B.LocalRot = Rot;
			B.bEnabled = true;
			return S.Blocks.Add(B);
		};
		auto Run = [](const FExoStructure& S, TArray<FRun>& Runs, TArray<uint8>& Handled)
		{
			ComputeRuns(S, Runs, Handled);
		};
		auto CountHandled = [](const TArray<uint8>& Handled) -> int32
		{
			int32 N = 0;
			for (const uint8 H : Handled) { N += H ? 1 : 0; }
			return N;
		};
		auto FindRun = [](const TArray<FRun>& Runs, EMergeClass Class, int32 Axis, const FIntVector& Start, int32 Length) -> const FRun*
		{
			for (const FRun& R : Runs)
			{
				if (R.Class == Class && R.Axis == Axis && R.Start == Start && R.Length == Length && R.BlockIndices.Num() == Length)
				{
					return &R;
				}
			}
			return nullptr;
		};

		// ---- 1) class mapping + paths
		{
			int32 BadMap = 0;
			auto ExpectClass = [&BadMap](const TCHAR* Id, EMergeClass Want, const TCHAR* MeshSuffix, const TCHAR* MatSuffix)
			{
				const FExoBlockDef* D = ExoBlocks::Find(FName(Id));
				if (!D || ClassForDef(*D) != Want)
				{
					++BadMap;
					return;
				}
				const FString Mesh = MeshPathForClass(Want);
				const FString Mat = MaterialPathForClass(Want);
				if (!Mesh.EndsWith(FString::Printf(TEXT("/%s.%s"), MeshSuffix, MeshSuffix)) || !Mat.EndsWith(FString::Printf(TEXT("/%s.%s"), MatSuffix, MatSuffix)))
				{
					++BadMap;
				}
			};
			ExpectClass(TEXT("wood_block"), EMergeClass::WoodBlock, TEXT("SM_Con_merge_cube"), TEXT("MI_Con_Merge_WoodPlanks"));
			ExpectClass(TEXT("stone_block"), EMergeClass::StoneBlock, TEXT("SM_Con_merge_cube"), TEXT("MI_Con_Merge_StoneBrick"));
			ExpectClass(TEXT("iron_sheathing"), EMergeClass::MetalBlock, TEXT("SM_Con_merge_cube"), TEXT("MI_Con_Merge_MetalDark"));
			ExpectClass(TEXT("wood_wall"), EMergeClass::WoodWall, TEXT("SM_Con_merge_wall"), TEXT("MI_Con_Merge_WoodPlanks"));
			ExpectClass(TEXT("stone_wall"), EMergeClass::StoneWall, TEXT("SM_Con_merge_wall"), TEXT("MI_Con_Merge_StoneBrick"));
			ExpectClass(TEXT("wood_floor"), EMergeClass::WoodFloor, TEXT("SM_Con_merge_floor"), TEXT("MI_Con_Merge_WoodPlanks"));
			ExpectClass(TEXT("stone_ceiling"), EMergeClass::StoneCeiling, TEXT("SM_Con_merge_ceiling"), TEXT("MI_Con_Merge_StoneBrick"));
			ExpectClass(TEXT("plate_wood"), EMergeClass::WoodPlate, TEXT("SM_Con_merge_plate"), TEXT("MI_Con_Merge_WoodPlanks"));
			ExpectClass(TEXT("plate_stone"), EMergeClass::StonePlate, TEXT("SM_Con_merge_plate"), TEXT("MI_Con_Merge_StoneBrick"));
			ExpectClass(TEXT("plate_metal"), EMergeClass::MetalPlate, TEXT("SM_Con_merge_plate"), TEXT("MI_Con_Merge_MetalPanel"));
			for (const TCHAR* Id : { TEXT("wood_stairs"), TEXT("stone_slope"), TEXT("wood_corner"), TEXT("wood_frame"), TEXT("iron_frame"), TEXT("glass_block"), TEXT("glass_wall"), TEXT("glass_window"), TEXT("door_wood"), TEXT("door_metal"), TEXT("garage_door"), TEXT("mech_rotor"), TEXT("mech_piston"), TEXT("mech_hinge"), TEXT("conveyor"), TEXT("container"), TEXT("lamp"), TEXT("pilot_seat") })
			{
				const FExoBlockDef* D = ExoBlocks::Find(FName(Id));
				if (!D || ClassForDef(*D) != EMergeClass::None || !MeshPathForClass(EMergeClass::None).IsEmpty() || !MaterialPathForClass(EMergeClass::None).IsEmpty())
				{
					++BadMap;
				}
			}
			const bool bAxes = AllowedAxes(EMergeClass::WoodBlock) == 0x7 && AllowedAxes(EMergeClass::StoneWall) == 0x5 && AllowedAxes(EMergeClass::MetalPlate) == 0x5
				&& AllowedAxes(EMergeClass::WoodFloor) == 0x3 && AllowedAxes(EMergeClass::StoneCeiling) == 0x3 && AllowedAxes(EMergeClass::None) == 0;
			Report(BadMap == 0 && bAxes, FString::Printf(TEXT("blockmerge: class mapping + flush mesh / seamless material paths + axis masks (blocks XYZ, walls/plates XZ, floors/ceilings XY; non-mergeable families -> None; %d bad)"), BadMap));
		}

		// ---- 2) empty + single block
		{
			FExoStructure Empty = MakeStruct(0);
			TArray<FRun> Runs; TArray<uint8> Handled;
			Run(Empty, Runs, Handled);
			const bool bEmpty = Runs.Num() == 0 && Handled.Num() == 0;

			FExoStructure One = MakeStruct(0);
			const int32 I0 = AddBlock(One, TEXT("wood_wall"), FIntVector(2, 3, 4));
			Run(One, Runs, Handled);
			const FRun* R = FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(2, 3, 4), 1);
			const bool bSingle = Runs.Num() == 1 && R && R->Size == FIntVector(1, 1, 1) && R->BlockIndices.Num() == 1 && R->BlockIndices[0] == I0
				&& Handled.Num() == 1 && Handled[0] == 1 && CountHandled(Handled) == 1;
			Report(bEmpty && bSingle, TEXT("blockmerge: empty structure -> no runs; single wood_wall -> one length-1 run (1x1x1) covering the block"));
		}

		// ---- 3) horizontal runs of 3 and 5, broken by material / gap / door
		{
			FExoStructure S3 = MakeStruct(0);
			AddBlock(S3, TEXT("wood_wall"), FIntVector(0, 0, 0));
			AddBlock(S3, TEXT("wood_wall"), FIntVector(1, 0, 0));
			AddBlock(S3, TEXT("wood_wall"), FIntVector(2, 0, 0));
			TArray<FRun> Runs; TArray<uint8> Handled;
			Run(S3, Runs, Handled);
			const bool b3 = Runs.Num() == 1 && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 0), 3) && CountHandled(Handled) == 3;

			FExoStructure S5 = MakeStruct(0);
			for (int32 i = 0; i < 5; ++i) { AddBlock(S5, TEXT("wood_wall"), FIntVector(i, 0, 0)); }
			Run(S5, Runs, Handled);
			const FRun* R5 = FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 0), 5);
			bool bOrder = R5 != nullptr;
			if (R5)
			{
				for (int32 i = 0; i < 5; ++i) { bOrder = bOrder && R5->BlockIndices[i] == i; }
			}
			const bool b5 = Runs.Num() == 1 && bOrder && R5 && R5->Size == FIntVector(5, 1, 1) && CountHandled(Handled) == 5;

			// wood, wood, stone, wood, wood -> 3 runs (wood run 2, stone singleton, wood run 2)
			FExoStructure SM = MakeStruct(0);
			AddBlock(SM, TEXT("wood_wall"), FIntVector(0, 0, 0));
			AddBlock(SM, TEXT("wood_wall"), FIntVector(1, 0, 0));
			AddBlock(SM, TEXT("stone_wall"), FIntVector(2, 0, 0));
			AddBlock(SM, TEXT("wood_wall"), FIntVector(3, 0, 0));
			AddBlock(SM, TEXT("wood_wall"), FIntVector(4, 0, 0));
			Run(SM, Runs, Handled);
			const bool bMix = Runs.Num() == 3
				&& FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 0), 2) && FindRun(Runs, EMergeClass::StoneWall, 0, FIntVector(2, 0, 0), 1)
				&& FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(3, 0, 0), 2) && CountHandled(Handled) == 5;

			// gap: wood at x=0,1 and x=3,4 (cell 2 empty) + a door at x=5 never merges
			FExoStructure SG = MakeStruct(0);
			AddBlock(SG, TEXT("wood_wall"), FIntVector(0, 0, 0));
			AddBlock(SG, TEXT("wood_wall"), FIntVector(1, 0, 0));
			AddBlock(SG, TEXT("wood_wall"), FIntVector(3, 0, 0));
			AddBlock(SG, TEXT("wood_wall"), FIntVector(4, 0, 0));
			const int32 DoorIdx = AddBlock(SG, TEXT("door_wood"), FIntVector(5, 0, 0));
			Run(SG, Runs, Handled);
			const bool bGap = Runs.Num() == 2 && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 0), 2) && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(3, 0, 0), 2)
				&& Handled.IsValidIndex(DoorIdx) && Handled[DoorIdx] == 0 && CountHandled(Handled) == 4;

			// door in the middle of a wall row splits the run: wood, door(1x1x2), wood -> 2 singleton wood runs, door untouched
			FExoStructure SD = MakeStruct(0);
			AddBlock(SD, TEXT("stone_wall"), FIntVector(0, 0, 0));
			const int32 DoorIdx2 = AddBlock(SD, TEXT("door_metal"), FIntVector(1, 0, 0));
			AddBlock(SD, TEXT("stone_wall"), FIntVector(2, 0, 0));
			AddBlock(SD, TEXT("stone_wall"), FIntVector(2, 1, 0)); // other Y plane -> separate
			Run(SD, Runs, Handled);
			const bool bDoorSplit = Runs.Num() == 3 && FindRun(Runs, EMergeClass::StoneWall, 0, FIntVector(0, 0, 0), 1) && FindRun(Runs, EMergeClass::StoneWall, 0, FIntVector(2, 0, 0), 1)
				&& FindRun(Runs, EMergeClass::StoneWall, 0, FIntVector(2, 1, 0), 1) && Handled[DoorIdx2] == 0;
			Report(b3 && b5 && bMix && bGap && bDoorSplit, FString::Printf(TEXT("blockmerge: straight runs — 3 wood_wall -> one 3-cell run; 5 -> one 5-cell run (ordered indices); wood/wood/stone/wood/wood -> runs 2+1+2; gap and door split runs; door blocks never merge (%d,%d,%d,%d,%d)"), b3, b5, bMix, bGap, bDoorSplit));
		}

		// ---- 4) vertical runs, floors/ceilings 2D, plates, perpendicular walls, blocks along Y
		{
			FExoStructure SV = MakeStruct(0);
			for (int32 z = 0; z < 3; ++z) { AddBlock(SV, TEXT("wood_wall"), FIntVector(0, 0, z)); }
			TArray<FRun> Runs; TArray<uint8> Handled;
			Run(SV, Runs, Handled);
			const bool bVert = Runs.Num() == 1 && FindRun(Runs, EMergeClass::WoodWall, 2, FIntVector(0, 0, 0), 3) && Runs[0].Size == FIntVector(1, 1, 3);

			// 2x2 stone floor -> two X runs of length 2 (rows along Y)
			FExoStructure SF = MakeStruct(0);
			for (int32 y = 0; y < 2; ++y) { for (int32 x = 0; x < 2; ++x) { AddBlock(SF, TEXT("stone_floor"), FIntVector(x, y, 0)); } }
			Run(SF, Runs, Handled);
			const bool bFloor = Runs.Num() == 2 && FindRun(Runs, EMergeClass::StoneFloor, 0, FIntVector(0, 0, 0), 2) && FindRun(Runs, EMergeClass::StoneFloor, 0, FIntVector(0, 1, 0), 2) && CountHandled(Handled) == 4;

			// 3 wood ceilings in a row along Y -> one Y run of length 3
			FExoStructure SC = MakeStruct(0);
			for (int32 y = 0; y < 3; ++y) { AddBlock(SC, TEXT("wood_ceiling"), FIntVector(0, y, 5)); }
			Run(SC, Runs, Handled);
			const bool bCeil = Runs.Num() == 1 && FindRun(Runs, EMergeClass::WoodCeiling, 1, FIntVector(0, 0, 5), 3) && Runs[0].Size == FIntVector(1, 3, 1);

			// 4 wood plates in a row along X + metal plate row along Z + stone plate adjacent to wood plate in the same line does not merge
			FExoStructure SP = MakeStruct(0);
			for (int32 x = 0; x < 4; ++x) { AddBlock(SP, TEXT("plate_wood"), FIntVector(x, 0, 0)); }
			AddBlock(SP, TEXT("plate_stone"), FIntVector(4, 0, 0));
			AddBlock(SP, TEXT("plate_metal"), FIntVector(10, 0, 0));
			AddBlock(SP, TEXT("plate_metal"), FIntVector(10, 0, 1));
			AddBlock(SP, TEXT("plate_metal"), FIntVector(10, 0, 2));
			Run(SP, Runs, Handled);
			const bool bPlates = Runs.Num() == 3 && FindRun(Runs, EMergeClass::WoodPlate, 0, FIntVector(0, 0, 0), 4) && FindRun(Runs, EMergeClass::StonePlate, 0, FIntVector(4, 0, 0), 1)
				&& FindRun(Runs, EMergeClass::MetalPlate, 2, FIntVector(10, 0, 0), 3) && CountHandled(Handled) == 8;

			// perpendicular walls: L shape at z=0 -> X run of 2 + singleton; walls in different Y planes never merge
			FExoStructure SL = MakeStruct(0);
			AddBlock(SL, TEXT("wood_wall"), FIntVector(0, 0, 0));
			AddBlock(SL, TEXT("wood_wall"), FIntVector(1, 0, 0));
			AddBlock(SL, TEXT("wood_wall"), FIntVector(0, 0, 1));
			AddBlock(SL, TEXT("wood_wall"), FIntVector(1, 1, 0));
			Run(SL, Runs, Handled);
			const bool bL = Runs.Num() == 3 && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 0), 2)
				&& FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 1), 1) && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(1, 1, 0), 1);

			// blocks merge along Y as a beam of 3
			FExoStructure SB = MakeStruct(0);
			for (int32 y = 0; y < 3; ++y) { AddBlock(SB, TEXT("wood_block"), FIntVector(0, y, 0)); }
			AddBlock(SB, TEXT("iron_sheathing"), FIntVector(5, 0, 0));
			AddBlock(SB, TEXT("iron_sheathing"), FIntVector(6, 0, 0));
			Run(SB, Runs, Handled);
			const bool bBeam = Runs.Num() == 2 && FindRun(Runs, EMergeClass::WoodBlock, 1, FIntVector(0, 0, 0), 3) && Runs[0].Size == FIntVector(1, 3, 1)
				&& FindRun(Runs, EMergeClass::MetalBlock, 0, FIntVector(5, 0, 0), 2);
			Report(bVert && bFloor && bCeil && bPlates && bL && bBeam, FString::Printf(TEXT("blockmerge: vertical wall run (Z, len 3); 2x2 stone_floor -> two X runs; wood_ceiling row along Y -> Y run; plates merge per material (4 wood / stone singleton / 3 metal along Z); perpendicular walls and different planes stay separate; wood_block beam along Y 3 + iron_sheathing run 2 (%d,%d,%d,%d,%d,%d)"), bVert, bFloor, bCeil, bPlates, bL, bBeam));
		}

		// ---- 5) stage / rotation / mixed grid / determinism / old-save fallback
		{
			FExoStructure S = MakeStruct(0);
			AddBlock(S, TEXT("wood_wall"), FIntVector(0, 0, 0), 100);
			AddBlock(S, TEXT("wood_wall"), FIntVector(1, 0, 0), 40);  // partial -> legacy rendering
			AddBlock(S, TEXT("wood_wall"), FIntVector(2, 0, 0), 0);   // frame -> legacy
			AddBlock(S, TEXT("wood_wall"), FIntVector(3, 0, 0), 100);
			const int32 RotIdx = AddBlock(S, TEXT("wood_wall"), FIntVector(4, 0, 0), 100, FQuat(FVector(0, 0, 1), HALF_PI));
			AddBlock(S, TEXT("wood_wall"), FIntVector(5, 0, 0), 100);
			const int32 UnknownIdx = AddBlock(S, TEXT("legacy_unknown_block"), FIntVector(6, 0, 0), 100);
			AddBlock(S, TEXT("glass_window"), FIntVector(7, 0, 0), 100);
			AddBlock(S, TEXT("mech_rotor"), FIntVector(8, 0, 0), 100);
			TArray<FRun> Runs; TArray<uint8> Handled;
			Run(S, Runs, Handled);
			// merge candidates: blocks 0,3,5 (+ rotated 4 and partial/frame excluded); all isolated -> 3 singleton runs
			const bool bStages = Runs.Num() == 3 && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(0, 0, 0), 1) && FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(3, 0, 0), 1)
				&& FindRun(Runs, EMergeClass::WoodWall, 0, FIntVector(5, 0, 0), 1) && Handled[1] == 0 && Handled[2] == 0 && Handled[RotIdx] == 0 && Handled[UnknownIdx] == 0
				&& Handled[6] == 0 && Handled[7] == 0 && Handled[8] == 0 && CountHandled(Handled) == 3;

			// mixed grids: small grid (GridKind 1) row of 3 wood blocks -> one run
			FExoStructure SS = MakeStruct(1);
			AddBlock(SS, TEXT("wood_block"), FIntVector(0, 0, 0));
			AddBlock(SS, TEXT("wood_block"), FIntVector(4, 0, 0));
			AddBlock(SS, TEXT("wood_block"), FIntVector(8, 0, 0));
			TArray<FRun> RunsS; TArray<uint8> HandledS;
			Run(SS, RunsS, HandledS);
			// cells are 1 m apart (4 small cells each) -> NOT adjacent -> three singleton runs
			const bool bSmallGrid = RunsS.Num() == 3 && FindRun(RunsS, EMergeClass::WoodBlock, 0, FIntVector(0, 0, 0), 1) && FindRun(RunsS, EMergeClass::WoodBlock, 0, FIntVector(4, 0, 0), 1)
				&& FindRun(RunsS, EMergeClass::WoodBlock, 0, FIntVector(8, 0, 0), 1);

			// small grid row of 1-cell wood blocks (4 cells = 1 m plate) -> plates at every cell merge
			FExoStructure SS2 = MakeStruct(1);
			for (int32 x = 0; x < 3; ++x) { AddBlock(SS2, TEXT("wood_block"), FIntVector(x, 0, 0)); }
			Run(SS2, RunsS, HandledS);
			const bool bSmallGrid2 = RunsS.Num() == 1 && FindRun(RunsS, EMergeClass::WoodBlock, 0, FIntVector(0, 0, 0), 3);

			// determinism: two runs produce identical results
			TArray<FRun> RunsB; TArray<uint8> HandledB;
			Run(S, RunsB, HandledB);
			bool bDeterministic = Runs.Num() == RunsB.Num() && Handled == HandledB;
			for (int32 i = 0; bDeterministic && i < Runs.Num(); ++i)
			{
				bDeterministic = Runs[i].Class == RunsB[i].Class && Runs[i].Axis == RunsB[i].Axis && Runs[i].Start == RunsB[i].Start
					&& Runs[i].Size == RunsB[i].Size && Runs[i].BlockIndices == RunsB[i].BlockIndices;
			}
			Report(bStages && bSmallGrid && bSmallGrid2 && bDeterministic, FString::Printf(TEXT("blockmerge: partial/frame stages, rotated blocks, unknown old-save ids, glass_window and mech_rotor stay on legacy rendering; mixed grid cells respected (1 m cells 4 apart do not merge; adjacent 1-cell blocks do); deterministic repeat (%d,%d,%d,%d)"), bStages, bSmallGrid, bSmallGrid2, bDeterministic));
		}
	}
}
