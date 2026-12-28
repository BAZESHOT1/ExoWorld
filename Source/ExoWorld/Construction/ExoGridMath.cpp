// ExoWorld Stage 5 — building grid math: structure basis, local rotations, snapping to structure cells, grid selftests (Agent GRID).
#include "Construction/ExoGridMath.h"
#include "Construction/ExoGridSnap.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoStructureOps.h"

namespace
{
	/** Maximum surface tilt from the horizontal plane for Surface alignment; steeper surfaces fall back to world up. */
	constexpr double GExoMaxSurfaceTiltDeg = 50.0;

	FIntVector FloorToCell(const FVector& LocalCm, double Cell)
	{
		return FIntVector(
			FMath::FloorToInt(LocalCm.X / Cell),
			FMath::FloorToInt(LocalCm.Y / Cell),
			FMath::FloorToInt(LocalCm.Z / Cell));
	}

	int32 FindBlockIndexInStructure(const FExoStructure& S, const FIntVector& Cell)
	{
		if (const int32* Found = S.CellToBlock.Find(Cell))
		{
			return S.Blocks.IsValidIndex(*Found) ? *Found : INDEX_NONE;
		}
		return INDEX_NONE;
	}

	/** Finds the block whose cell box contains LocalCm (CellToBlock first, then a direct box scan for manually built structures). */
	int32 FindBlockAtLocalPoint(const FExoStructure& S, const FVector& LocalCm)
	{
		const double Cell = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		const FIntVector C = FloorToCell(LocalCm, Cell);
		const int32 Mapped = FindBlockIndexInStructure(S, C);
		if (Mapped != INDEX_NONE)
		{
			return Mapped;
		}
		ExoBlocks::EnsureInit();
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& Block = S.Blocks[i];
			const FIntVector Size = ExoStructureOps::BlockSizeCells(ExoBlocks::Find(Block.DefId), S.GridKind);
			if (C.X >= Block.Cell.X && C.X < Block.Cell.X + Size.X
				&& C.Y >= Block.Cell.Y && C.Y < Block.Cell.Y + Size.Y
				&& C.Z >= Block.Cell.Z && C.Z < Block.Cell.Z + Size.Z)
			{
				return i;
			}
		}
		return INDEX_NONE;
	}

	FORCEINLINE FIntVector MaxSize(const FIntVector& Size)
	{
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}
}

namespace ExoGrid
{
	FVector SnapOriginToGrid(const FVector& ContactCm, const FQuat& Rotation, int32 GridKind)
	{
		const double Cell = static_cast<double>(CellCm(GridKind));
		const FQuat Q = Rotation.GetNormalized();
		const FVector Local = Q.UnrotateVector(ContactCm);
		const FVector Snapped(
			FMath::FloorToDouble(Local.X / Cell) * Cell,
			FMath::FloorToDouble(Local.Y / Cell) * Cell,
			FMath::FloorToDouble(Local.Z / Cell) * Cell);
		return Q.RotateVector(Snapped);
	}

	FBasis ComputeFirstBasis(const FVector& ContactCm, const FVector& Normal, const FQuat& ViewRotation, EExoBuildAlign Align, int32 GridKind)
	{
		const int32 G = (GridKind == 1) ? 1 : 0;
		const FQuat ViewQ = ViewRotation.GetNormalized();
		FVector Forward = ViewQ.GetForwardVector();
		if (!Forward.Normalize())
		{
			Forward = FVector::ForwardVector;
		}

		FBasis Out;
		Out.Rotation = FQuat::Identity;

		switch (Align)
		{
		case EExoBuildAlign::World:
		default:
			// World: identity axes (world horizontal / vertical), origin snapped on the world lattice.
			Out.Rotation = FQuat::Identity;
			break;

		case EExoBuildAlign::Free:
			// Free: the camera rotation becomes the structure axes (full yaw/pitch/roll).
			Out.Rotation = ViewQ;
			break;

		case EExoBuildAlign::Surface:
		case EExoBuildAlign::Structure:
		{
			// Surface: +Z = surface normal, clamped: surfaces tilted more than ~50 deg from horizontal (steep slopes,
			// ceilings) fall back to world up so the lattice stays usable. +X = player forward projected onto the plane.
			FVector Up = FVector::UpVector;
			FVector N = Normal.GetSafeNormal();
			if (!N.IsNearlyZero(1e-6))
			{
				const double MinCos = FMath::Cos(FMath::DegreesToRadians(GExoMaxSurfaceTiltDeg));
				if (N.Z >= MinCos)
				{
					Up = N;
				}
			}
			FVector X = Forward - Up * FVector::DotProduct(Forward, Up);
			if (!X.Normalize())
			{
				const FVector Right = ViewQ.GetRightVector();
				X = Right - Up * FVector::DotProduct(Right, Up);
				if (!X.Normalize())
				{
					// Pick any stable axis perpendicular to Up.
					const FVector Axis = (FMath::Abs(Up.X) < 0.9) ? FVector::ForwardVector : FVector::RightVector;
					X = Axis - Up * FVector::DotProduct(Axis, Up);
					X.Normalize();
				}
			}
			Out.Rotation = FRotationMatrix::MakeFromXZ(X, Up).ToQuat().GetNormalized();
			break;
		}
		}

		Out.OriginCm = SnapOriginToGrid(ContactCm, Out.Rotation, G);
		return Out;
	}

	FQuat AddLocalRotation(const FQuat& Base, float YawDeg, float PitchDeg, float RollDeg)
	{
		if (!FMath::IsFinite(YawDeg) || !FMath::IsFinite(PitchDeg) || !FMath::IsFinite(RollDeg))
		{
			return Base;
		}
		// Local axes: yaw around local +Z (up), pitch around local +Y (right), roll around local +X (forward).
		const FQuat Delta(FRotator(PitchDeg, YawDeg, RollDeg));
		return (Base.GetNormalized() * Delta).GetNormalized();
	}

	FTransform PreviewWorldTransform(const FExoStructure& S, const FIntVector& Cell, const FQuat& LocalRot, const FIntVector& SizeCells, int32 GridKind)
	{
		// SizeCells/GridKind are accepted for API symmetry; mesh scaling is applied by the caller (ExoConVisuals::MeshScaleForDef).
		(void)SizeCells;
		(void)GridKind;
		return FTransform((S.Rotation * LocalRot).GetNormalized(), S.CellToWorldCm(Cell), FVector::OneVector);
	}

	FVector EstimateBlockFaceNormalLocal(const FExoStructure& S, const FExoBlockInstance& Block, const FVector& HitWorldCm, const FExoBlockDef* Def)
	{
		const double Cell = static_cast<double>(CellCm(S.GridKind));
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector Size = ExoStructureOps::BlockSizeCells(UseDef, S.GridKind);
		const FVector Min = S.CellToLocalCm(Block.Cell);
		const FVector Max = Min + FVector(Size.X, Size.Y, Size.Z) * Cell;
		const FVector Center = (Min + Max) * 0.5;
		const FVector Half = (Max - Min) * 0.5;
		const FVector Local = S.Rotation.UnrotateVector(HitWorldCm - S.OriginCm);
		const FVector D(
			FMath::Abs(Half.X) > KINDA_SMALL_NUMBER ? (Local.X - Center.X) / Half.X : 0.0,
			FMath::Abs(Half.Y) > KINDA_SMALL_NUMBER ? (Local.Y - Center.Y) / Half.Y : 0.0,
			FMath::Abs(Half.Z) > KINDA_SMALL_NUMBER ? (Local.Z - Center.Z) / Half.Z : 0.0);
		int32 Axis = 2;
		if (FMath::Abs(D.X) >= FMath::Abs(D.Y) && FMath::Abs(D.X) >= FMath::Abs(D.Z))
		{
			Axis = 0;
		}
		else if (FMath::Abs(D.Y) >= FMath::Abs(D.X) && FMath::Abs(D.Y) >= FMath::Abs(D.Z))
		{
			Axis = 1;
		}
		FVector Out = FVector::UpVector;
		Out[Axis] = (D[Axis] >= 0.0) ? 1.0 : -1.0;
		return Out;
	}

	FVector EstimateBlockFaceNormalWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FVector& HitWorldCm, const FExoBlockDef* Def)
	{
		return S.Rotation.RotateVector(EstimateBlockFaceNormalLocal(S, Block, HitWorldCm, Def));
	}

	bool SnapPreviewToStructureMode(const FExoStructure& S, const FVector& AimPointCm, const FVector& AimNormalCm, const FIntVector& InSizeCells,
		const FQuat& LocalRot, bool bHorizontalSnap, int32 SnapMode, FIntVector& OutCell, int32& OutSnapKind)
	{
		(void)LocalRot; // occupancy boxes are axis-aligned in the structure lattice; LocalRot only orients the mesh
		OutCell = FIntVector::ZeroValue;
		OutSnapKind = static_cast<int32>(ESnapKind::FaceAligned);
		if (!FMath::IsFinite(AimPointCm.X) || !FMath::IsFinite(AimPointCm.Y) || !FMath::IsFinite(AimPointCm.Z))
		{
			return false;
		}
		if (!FMath::IsFinite(AimNormalCm.X) || !FMath::IsFinite(AimNormalCm.Y) || !FMath::IsFinite(AimNormalCm.Z))
		{
			return false;
		}

		const FIntVector Size = MaxSize(InSizeCells);
		const double Cell = static_cast<double>(CellCm(S.GridKind));
		const FVector LocalAim = S.Rotation.UnrotateVector(AimPointCm - S.OriginCm);
		FVector LocalNormal = S.Rotation.UnrotateVector(AimNormalCm);
		if (!LocalNormal.Normalize())
		{
			LocalNormal = FVector::UpVector;
		}

		// ---- dominant normal axis / sign
		int32 Axis = 2;
		if (FMath::Abs(LocalNormal.X) >= FMath::Abs(LocalNormal.Y) && FMath::Abs(LocalNormal.X) >= FMath::Abs(LocalNormal.Z))
		{
			Axis = 0;
		}
		else if (FMath::Abs(LocalNormal.Y) >= FMath::Abs(LocalNormal.X) && FMath::Abs(LocalNormal.Y) >= FMath::Abs(LocalNormal.Z))
		{
			Axis = 1;
		}
		int32 Sign = (LocalNormal[Axis] >= 0.0) ? 1 : -1;

		const FIntVector AimCell = FloorToCell(LocalAim, Cell);

		// ---- Free mode: cell under the crosshair, else the cell one step along the normal.
		if (SnapMode == static_cast<int32>(ESnapMode::Free))
		{
			OutSnapKind = static_cast<int32>(ESnapKind::FreeCell);
			const FIntVector C0 = AimCell;
			if (S.IsCellFree(C0, Size))
			{
				OutCell = C0;
				return true;
			}
			const FVector Shifted = LocalAim + LocalNormal * (0.51 * Cell);
			const FIntVector C1 = FloorToCell(Shifted, Cell);
			OutCell = S.IsCellFree(C1, Size) ? C1 : C0;
			return true;
		}

		// ---- aimed block: probe slightly inside the surface (opposite the normal)
		int32 AimedIdx = FindBlockAtLocalPoint(S, LocalAim - LocalNormal * (0.25 * Cell));
		if (AimedIdx == INDEX_NONE)
		{
			AimedIdx = FindBlockAtLocalPoint(S, LocalAim - LocalNormal * (0.02 * Cell));
		}

		// ---- horizontal snap: vertical faces are ignored, snap to the +Z (top) face of the aimed block instead
		if (bHorizontalSnap && Axis != 2)
		{
			Axis = 2;
			Sign = 1;
			if (AimedIdx == INDEX_NONE)
			{
				AimedIdx = FindBlockAtLocalPoint(S, LocalAim);
			}
		}

		FIntVector BaseCell = AimCell;
		FIntVector AimedSize(1, 1, 1);
		if (AimedIdx != INDEX_NONE && S.Blocks.IsValidIndex(AimedIdx))
		{
			const FExoBlockInstance& AimedBlock = S.Blocks[AimedIdx];
			BaseCell = AimedBlock.Cell;
			AimedSize = ExoStructureOps::BlockSizeCells(ExoBlocks::Find(AimedBlock.DefId), S.GridKind);
		}

		FVector EffNormal = FVector::ZeroVector;
		EffNormal[Axis] = static_cast<double>(Sign);

		// Primary: flush against the aimed face, min corner aligned to the aimed block on the tangential axes.
		FIntVector CandFace = BaseCell;
		CandFace[Axis] = (Sign > 0) ? (BaseCell[Axis] + AimedSize[Axis]) : (BaseCell[Axis] - Size[Axis]);

		// Center: preview centered on the aimed face center.
		const FVector FaceCenterCm =
			(FVector(BaseCell.X, BaseCell.Y, BaseCell.Z) + FVector(AimedSize.X, AimedSize.Y, AimedSize.Z) * 0.5) * Cell
			+ EffNormal * (static_cast<double>(AimedSize[Axis]) * 0.5 * Cell);
		FIntVector CandCenter;
		for (int32 i = 0; i < 3; ++i)
		{
			CandCenter[i] = FMath::FloorToInt((FaceCenterCm[i] - static_cast<double>(Size[i]) * 0.5 * Cell) / Cell + 0.5);
		}

		// Edge / Corner: tangential alignment towards the block corner nearest to the aim point.
		int32 T0 = (Axis == 0) ? 1 : 0;
		int32 T1 = (Axis == 2) ? 1 : 2;
		double Dev[3] = {0.0, 0.0, 0.0};
		int32 EndPick[3] = {0, 0, 0};
		for (const int32 T : {T0, T1})
		{
			const double BlockCenter = static_cast<double>(BaseCell[T]) + static_cast<double>(AimedSize[T]) * 0.5;
			const double AimCoord = LocalAim[T] / Cell;
			const bool bHigh = AimCoord >= BlockCenter;
			EndPick[T] = bHigh ? (BaseCell[T] + AimedSize[T] - Size[T]) : BaseCell[T];
			Dev[T] = FMath::Abs(AimCoord - BlockCenter) / FMath::Max(0.5, static_cast<double>(AimedSize[T]) * 0.5);
		}
		const int32 EdgeAxis = (Dev[T0] >= Dev[T1]) ? T0 : T1;
		const int32 OtherAxis = (EdgeAxis == T0) ? T1 : T0;

		FIntVector CandCorner = CandFace;
		CandCorner[T0] = EndPick[T0];
		CandCorner[T1] = EndPick[T1];

		FIntVector CandEdge = CandFace;
		CandEdge[EdgeAxis] = EndPick[EdgeAxis];
		CandEdge[OtherAxis] = CandCenter[OtherAxis];

		struct FCandidate
		{
			FIntVector Cell;
			ESnapKind Kind;
		};
		const FCandidate Candidates[4] = {
			{ CandFace, ESnapKind::FaceAligned },
			{ CandCenter, ESnapKind::FaceCenter },
			{ CandEdge, ESnapKind::FaceEdge },
			{ CandCorner, ESnapKind::FaceCorner },
		};
		auto Pick = [&OutCell, &OutSnapKind](const FCandidate& C)
		{
			OutCell = C.Cell;
			OutSnapKind = static_cast<int32>(C.Kind);
		};

		switch (SnapMode)
		{
		case static_cast<int32>(ESnapMode::Face):
			Pick(Candidates[0]);
			return true;
		case static_cast<int32>(ESnapMode::Center):
			Pick(Candidates[1]);
			return true;
		case static_cast<int32>(ESnapMode::Edge):
			Pick(Candidates[2]);
			return true;
		case static_cast<int32>(ESnapMode::Corner):
			Pick(Candidates[3]);
			return true;
		case static_cast<int32>(ESnapMode::AutoFace):
		default:
			for (const FCandidate& C : Candidates)
			{
				if (S.IsCellFree(C.Cell, Size))
				{
					Pick(C);
					return true;
				}
			}
			// Nothing free: keep the primary face candidate (the caller reports "occupied" for it).
			Pick(Candidates[0]);
			return true;
		}
	}

	bool SnapPreviewToStructure(const FExoStructure& S, const FVector& AimPointCm, const FVector& AimNormalCm, const FIntVector& SizeCells,
		const FQuat& LocalRot, bool bHorizontalSnap, FIntVector& OutCell, int32& OutSnapKind)
	{
		return SnapPreviewToStructureMode(S, AimPointCm, AimNormalCm, SizeCells, LocalRot, bHorizontalSnap,
			static_cast<int32>(ESnapMode::AutoFace), OutCell, OutSnapKind);
	}

	// ==================================================================================================== selftests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		int32 Passed = 0;
		int32 Failed = 0;
		auto Check = [&OutPass, &OutFail, &Passed, &Failed](bool bCond, const FString& Name)
		{
			if (bCond)
			{
				++Passed;
				OutPass.Add(FString::Printf(TEXT("Grid: %s"), *Name));
			}
			else
			{
				++Failed;
				OutFail.Add(FString::Printf(TEXT("Grid: %s"), *Name));
			}
		};

		ExoBlocks::EnsureInit();
		const FName WoodBlock(TEXT("wood_block"));

		// 1) cell sizes
		Check(FMath::IsNearlyEqual(CellCm(0), 100.0f) && FMath::IsNearlyEqual(CellCm(1), 25.0f), TEXT("CellCm 100 / 25"));

		// 2) world basis: identity axes, origin feasible-floor snapped
		{
			const FBasis B = ComputeFirstBasis(FVector(150.0, -20.0, 310.0), FVector(0.3, 0.2, 0.9), FRotator(10.0f, 40.0f, 0.0f).Quaternion(), EExoBuildAlign::World, 0);
			const bool bOk = B.Rotation.Equals(FQuat::Identity, 1e-4) && B.OriginCm.Equals(FVector(100.0, -100.0, 300.0), 1e-3);
			Check(bOk, TEXT("World basis identity + snapped origin"));
		}

		// 3) surface basis on flat ground: +Z up, +X along player forward (yaw 0), origin on the world lattice
		{
			const FBasis B = ComputeFirstBasis(FVector(50.0, 50.0, 100.0), FVector::UpVector, FQuat::Identity, EExoBuildAlign::Surface, 0);
			const FVector X = B.Rotation.GetForwardVector();
			const FVector Z = B.Rotation.GetAxisZ();
			const bool bOk = Z.Z > 0.999 && X.X > 0.999 && B.OriginCm.Equals(FVector(0.0, 0.0, 100.0), 1e-3);
			Check(bOk, TEXT("Surface flat basis (+Z up, +X forward)"));
		}

		// 4) surface basis on a moderate slope (30 deg): +Z follows the normal
		{
			const FVector N(0.0, FMath::Sin(FMath::DegreesToRadians(30.0)), FMath::Cos(FMath::DegreesToRadians(30.0)));
			const FBasis B = ComputeFirstBasis(FVector(50.0, 50.0, 100.0), N, FQuat::Identity, EExoBuildAlign::Surface, 0);
			const FVector Z = B.Rotation.GetAxisZ();
			Check(FVector::DotProduct(Z, N) > 0.999, TEXT("Surface 30 deg slope follows normal"));
		}

		// 5) steep slope (> 50 deg) falls back to world up and snaps along world axes
		{
			const FVector N = FVector(0.9, 0.0, 0.436).GetSafeNormal(); // ~64 deg from up
			const FBasis B = ComputeFirstBasis(FVector(50.0, 50.0, 120.0), N, FQuat::Identity, EExoBuildAlign::Surface, 0);
			const FVector Z = B.Rotation.GetAxisZ();
			const bool bOk = Z.Z > 0.999 && FMath::IsNearlyEqual(Z.X, 0.0, 1e-3) && B.OriginCm.Equals(FVector(0.0, 0.0, 100.0), 1e-3);
			Check(bOk, TEXT("Surface steep slope falls back to world up"));
		}

		// 6) free basis: camera rotation becomes the structure rotation; origin snapped along its axes; small grid step
		{
			const FQuat ViewQ = FRotator(-20.0f, 30.0f, 0.0f).Quaternion();
			const FVector Contact(37.0, 61.0, 12.0);
			const FBasis B = ComputeFirstBasis(Contact, FVector::UpVector, ViewQ, EExoBuildAlign::Free, 1);
			const FVector Local = B.Rotation.UnrotateVector(B.OriginCm);
			const bool bAlign = B.Rotation.Equals(ViewQ, 1e-4);
			const bool bSnap = FMath::IsNearlyZero(Local.X - FMath::RoundToDouble(Local.X / 25.0) * 25.0, 1e-2)
				&& FMath::IsNearlyZero(Local.Y - FMath::RoundToDouble(Local.Y / 25.0) * 25.0, 1e-2)
				&& FMath::IsNearlyZero(Local.Z - FMath::RoundToDouble(Local.Z / 25.0) * 25.0, 1e-2);
			Check(bAlign && bSnap && FVector::Dist(B.OriginCm, Contact) < 60.0, TEXT("Free basis uses view rotation + small-grid snap"));
		}

		// 7) rotations: local yaw composes with the base, keeps base up; 45 + 45 equals 90; 4 x yaw 90 = identity
		{
			const FQuat Base = FRotator(-15.0f, 35.0f, 10.0f).Quaternion();
			const FQuat Yaw90 = AddLocalRotation(Base, 90.0f, 0.0f, 0.0f);
			const bool bUpKept = FVector::DotProduct(Base.GetAxisZ(), Yaw90.GetAxisZ()) > 0.999;
			const bool bSameAsFRotator = FQuat(Base * FRotator(0.0f, 90.0f, 0.0f).Quaternion()).Equals(Yaw90, 1e-4);
			const FQuat Step = AddLocalRotation(AddLocalRotation(Base, 45.0f, 0.0f, 0.0f), 45.0f, 0.0f, 0.0f);
			const bool bHalf = FMath::Abs(Step | Yaw90) > 0.9999;
			FQuat Full = Base;
			for (int32 i = 0; i < 4; ++i)
			{
				Full = AddLocalRotation(Full, 90.0f, 0.0f, 0.0f);
			}
			const bool bFull = FMath::Abs(Full | Base) > 0.9999;
			Check(bUpKept && bSameAsFRotator && bHalf && bFull, TEXT("AddLocalRotation yaw/step semantics"));
		}

		// 8) rotations: pitch 90 about local right axis maps forward onto up
		{
			const FQuat Q = AddLocalRotation(FQuat::Identity, 0.0f, 90.0f, 0.0f);
			const FVector Fwd = Q.GetForwardVector();
			Check(Fwd.Z > 0.999, TEXT("AddLocalRotation pitch 90 maps +X to +Z"));
		}

		// 9) PreviewWorldTransform: structure yaw 90, cell offset, local rotation composed
		{
			FExoStructure S;
			S.OriginCm = FVector(1000.0, 0.0, 50.0);
			S.Rotation = FQuat(FVector::UpVector, HALF_PI);
			S.GridKind = 0;
			const FQuat LocalRot(FVector::UpVector, HALF_PI * 0.5); // local yaw 45
			const FTransform T = PreviewWorldTransform(S, FIntVector(1, 2, 0), LocalRot, FIntVector(1, 1, 1), 0);
			const FVector Fwd = T.GetRotation().GetForwardVector();
			const bool bOk = T.GetLocation().Equals(FVector(800.0, 100.0, 50.0), 1e-2)
				&& FMath::IsNearlyEqual(Fwd.X, -0.7071, 1e-3) && FMath::IsNearlyEqual(Fwd.Y, 0.7071, 1e-3);
			Check(bOk, TEXT("PreviewWorldTransform (yaw 90 structure, 45 local)"));
		}

		// 10) structure cell math round trip on a rotated small-grid structure
		{
			FExoStructure S;
			S.OriginCm = FVector(500.0, -300.0, 100.0);
			S.Rotation = FQuat(FVector::UpVector, HALF_PI);
			S.GridKind = 1;
			const FIntVector Cell(3, -2, 1);
			const FVector W = S.CellToWorldCm(Cell);
			FIntVector Back(999, 999, 999);
			const bool bOk = W.Equals(FVector(550.0, -225.0, 125.0), 1e-3)
				&& S.WorldToCell(W + FVector(-1.0, 2.0, 1.0), FQuat::Identity, Back)
				&& Back == Cell;
			Check(bOk, TEXT("CellToWorldCm / WorldToCell round trip (yaw 90, 25 cm)"));
		}

		// shared flat big-grid structure with one block at (0,0,0)
		FExoStructure Flat;
		Flat.OriginCm = FVector::ZeroVector;
		Flat.Rotation = FQuat::Identity;
		Flat.GridKind = 0;

		// 11) face snap on a flat structure: top face -> cell (0,0,1)
		{
			FExoBlockInstance Block;
			Block.Index = 0;
			Block.DefId = WoodBlock;
			Block.Cell = FIntVector(0, 0, 0);
			Flat.Blocks.Add(Block);
			ExoStructureOps::RebuildOccupancy(Flat);
			FIntVector OutCell;
			int32 Kind = -1;
			const bool bSnap = SnapPreviewToStructure(Flat, FVector(50.0, 50.0, 100.0), FVector::UpVector, FIntVector(1, 1, 1), FQuat::Identity, false, OutCell, Kind);
			Check(bSnap && OutCell == FIntVector(0, 0, 1) && Kind == static_cast<int32>(ESnapKind::FaceAligned) && Flat.IsCellFree(OutCell, FIntVector(1, 1, 1)),
				TEXT("Snap top face on flat structure"));
		}

		// 12) face snap on a structure rotated 90 deg around Z (world aim/normal)
		{
			FExoStructure S;
			S.OriginCm = FVector(500.0, 0.0, 0.0);
			S.Rotation = FQuat(FVector::UpVector, HALF_PI);
			S.GridKind = 0;
			FExoBlockInstance Block;
			Block.Index = 0;
			Block.DefId = WoodBlock;
			S.Blocks.Add(Block);
			ExoStructureOps::RebuildOccupancy(S);
			// world top center = origin + rot*(50,50,100) = (450, 50, 100)
			FIntVector OutCell;
			int32 Kind = -1;
			const bool bSnap = SnapPreviewToStructure(S, FVector(450.0, 50.0, 100.0), FVector::UpVector, FIntVector(1, 1, 1), FQuat::Identity, false, OutCell, Kind);
			const FVector PreviewWorld = S.CellToWorldCm(OutCell);
			Check(bSnap && OutCell == FIntVector(0, 0, 1) && Kind == 0 && PreviewWorld.Equals(FVector(500.0, 0.0, 100.0), 1e-2),
				TEXT("Snap top face on 90 deg rotated structure"));
		}

		// 13) side face snap: +X face -> (1,0,0); with horizontal snap -> top face (0,0,1)
		{
			FIntVector OutCell;
			int32 Kind = -1;
			const bool bSide = SnapPreviewToStructure(Flat, FVector(100.0, 50.0, 50.0), FVector(1.0, 0.0, 0.0), FIntVector(1, 1, 1), FQuat::Identity, false, OutCell, Kind);
			const bool bSideOk = bSide && OutCell == FIntVector(1, 0, 0);
			const bool bHoriz = SnapPreviewToStructure(Flat, FVector(100.0, 50.0, 50.0), FVector(1.0, 0.0, 0.0), FIntVector(1, 1, 1), FQuat::Identity, true, OutCell, Kind);
			Check(bSideOk && bHoriz && OutCell == FIntVector(0, 0, 1), TEXT("Side face snap + horizontal snap override"));
		}

		// 14) center snap: 2x1 preview centered on the aimed face of a 1x1 block
		{
			FIntVector OutCell;
			int32 Kind = -1;
			const bool bOk = SnapPreviewToStructureMode(Flat, FVector(50.0, 50.0, 100.0), FVector::UpVector, FIntVector(2, 1, 1), FQuat::Identity, false,
				static_cast<int32>(ESnapMode::Center), OutCell, Kind);
			Check(bOk && OutCell == FIntVector(0, 0, 1) && Kind == static_cast<int32>(ESnapKind::FaceCenter),
				TEXT("Center snap 2x1 on 1x1 face"));
		}

		// 15) corner snap: 2x1 preview aimed near the +X edge -> min corner shifted to -1 on X
		{
			FIntVector OutCell;
			int32 Kind = -1;
			const bool bOk = SnapPreviewToStructureMode(Flat, FVector(90.0, 50.0, 100.0), FVector::UpVector, FIntVector(2, 1, 1), FQuat::Identity, false,
				static_cast<int32>(ESnapMode::Corner), OutCell, Kind);
			Check(bOk && OutCell == FIntVector(-1, 0, 1) && Kind == static_cast<int32>(ESnapKind::FaceCorner),
				TEXT("Corner snap 2x1 on 1x1 face"));
		}

		// 16) occupied primary -> AutoFace falls back to another free candidate or keeps the primary; free mode projects the cell
		{
			FExoStructure S = Flat;
			FExoBlockInstance Top;
			Top.Index = 1;
			Top.DefId = WoodBlock;
			Top.Cell = FIntVector(0, 0, 1);
			S.Blocks.Add(Top);
			ExoStructureOps::RebuildOccupancy(S);
			FIntVector OutCell;
			int32 Kind = -1;
			const bool bAuto = SnapPreviewToStructure(S, FVector(50.0, 50.0, 100.0), FVector::UpVector, FIntVector(1, 1, 1), FQuat::Identity, false, OutCell, Kind);
			const bool bPrimaryOccupied = bAuto && OutCell == FIntVector(0, 0, 1) && !S.IsCellFree(OutCell, FIntVector(1, 1, 1));
			const bool bFree = SnapPreviewToStructureMode(S, FVector(50.0, 50.0, 50.0), FVector(1.0, 0.0, 0.0), FIntVector(1, 1, 1), FQuat::Identity, false,
				static_cast<int32>(ESnapMode::Free), OutCell, Kind);
			const bool bFreeOk = bFree && OutCell == FIntVector(1, 0, 0) && Kind == static_cast<int32>(ESnapKind::FreeCell);
			Check(bPrimaryOccupied && bFreeOk, TEXT("Occupied primary + free cell projection"));
		}

		// 17) occupancy / split / merge helpers
		{
			FExoStructure S;
			S.Id = 7;
			S.GridKind = 0;
			auto AddAt = [&S, &WoodBlock](const FIntVector& Cell)
			{
				FExoBlockInstance B;
				B.Index = S.Blocks.Num();
				B.DefId = WoodBlock;
				B.Cell = Cell;
				S.Blocks.Add(B);
			};
			AddAt(FIntVector(0, 0, 0));
			AddAt(FIntVector(1, 0, 0));
			AddAt(FIntVector(0, 0, 2));
			const int32 Occupied = ExoStructureOps::RebuildOccupancy(S);
			const TArray<TArray<int32>> Comps = ExoStructureOps::SplitDisconnected(S);
			const bool bSplit = Occupied == 3 && Comps.Num() == 2 && Comps[0].Num() == 2 && Comps[0][0] == 0 && Comps[0][1] == 1 && Comps[1].Num() == 1 && Comps[1][0] == 2;

			FExoStructure Keeper;
			Keeper.Id = 1;
			Keeper.GridKind = 0;
			FExoBlockInstance KBlock;
			KBlock.Index = 0;
			KBlock.DefId = WoodBlock;
			Keeper.Blocks.Add(KBlock);
			ExoStructureOps::RebuildOccupancy(Keeper);

			FExoStructure Other;
			Other.Id = 2;
			Other.GridKind = 0;
			Other.OriginCm = FVector(100.0, 0.0, 0.0);
			FExoBlockInstance OBlock;
			OBlock.Index = 0;
			OBlock.DefId = WoodBlock;
			Other.Blocks.Add(OBlock);
			ExoStructureOps::RebuildOccupancy(Other);

			FIntVector Offset;
			const bool bCompatible = ExoStructureOps::CanMergeStructures(Keeper, Other, Offset);
			const bool bTouch = bCompatible && Offset == FIntVector(1, 0, 0) && ExoStructureOps::AreStructuresTouching(Keeper, Other, Offset);
			if (bCompatible)
			{
				ExoStructureOps::MergeBlocksInto(Keeper, Other, Offset);
			}
			const bool bMerged = Keeper.Blocks.Num() == 2 && Keeper.Blocks[1].Cell == FIntVector(1, 0, 0) && Keeper.Blocks[1].Index == 1 && Keeper.CellToBlock.Num() == 2;

			Other.OriginCm = FVector(300.0, 0.0, 0.0);
			FIntVector FarOffset;
			const bool bFar = ExoStructureOps::CanMergeStructures(Keeper, Other, FarOffset) && FarOffset == FIntVector(3, 0, 0)
				&& !ExoStructureOps::AreStructuresTouching(Keeper, Other, FarOffset);

			const TSharedPtr<FExoStructure> Extracted = ExoStructureOps::ExtractComponent(S, Comps[1], 9);
			const bool bExtract = Extracted.IsValid() && Extracted->Id == 9 && Extracted->Blocks.Num() == 1 && Extracted->Blocks[0].Index == 0
				&& Extracted->Blocks[0].Cell == FIntVector(0, 0, 2) && Extracted->CellToBlock.Num() == 1;
			Check(bSplit && bTouch && bMerged && bFar && bExtract, TEXT("Occupancy, split, merge helpers"));
		}

		// 18) mallet cost formula (contract section 3): placement 1 unit of first ingredient + 4 hits sum to full cost
		{
			TArray<FExoCraftIngredient> Cost;
			FExoCraftIngredient PlankCost; PlankCost.ItemId = FName(TEXT("plank")); PlankCost.Count = 4; Cost.Add(PlankCost);
			FExoCraftIngredient StickCost; StickCost.ItemId = FName(TEXT("stick")); StickCost.Count = 1; Cost.Add(StickCost);
			TArray<FExoCraftIngredient> Step;
			int32 SumPlank = 0;
			int32 SumStick = 0;
			TArray<int32> PerHitPlank;
			for (int32 Hit = 0; Hit < 4; ++Hit)
			{
				ExoStructureOps::GetMalletStepCost(Cost, Hit, Step);
				int32 Plank = 0;
				int32 Stick = 0;
				for (const FExoCraftIngredient& E : Step)
				{
					if (E.ItemId == FName(TEXT("plank"))) { Plank = E.Count; }
					if (E.ItemId == FName(TEXT("stick"))) { Stick = E.Count; }
				}
				PerHitPlank.Add(Plank);
				SumPlank += Plank;
				SumStick += Stick;
			}
			// R = (4-1, 1) = (3, 1): hits consume plank [0,1,1,1] and stick [0,0,0,1].
			const bool bOk = ExoStructureOps::FrameIngredientIndex(Cost) == 0
				&& PerHitPlank.Num() == 4 && PerHitPlank[0] == 0 && PerHitPlank[1] == 1 && PerHitPlank[2] == 1 && PerHitPlank[3] == 1
				&& SumPlank == 3 && SumStick == 1
				&& ExoStructureOps::MalletStepForProgress(0) == 0 && ExoStructureOps::MalletStepForProgress(25) == 1
				&& ExoStructureOps::MalletStepForProgress(50) == 2 && ExoStructureOps::MalletStepForProgress(75) == 3;
			Check(bOk, TEXT("Mallet step cost formula"));
		}

		// 19) world-box clearance query
		{
			TMap<int32, TSharedPtr<FExoStructure>> Map;
			FExoStructure S;
			S.Id = 3;
			FExoBlockInstance B;
			B.Index = 0;
			B.DefId = WoodBlock;
			S.Blocks.Add(B);
			ExoStructureOps::RebuildOccupancy(S);
			Map.Add(3, MakeShared<FExoStructure>(S));
			const bool bBlocked = !ExoStructureOps::IsWorldBoxFreeOfStructures(Map, FBox(FVector(50.0, 50.0, 50.0), FVector(150.0, 150.0, 150.0)));
			const bool bFree = ExoStructureOps::IsWorldBoxFreeOfStructures(Map, FBox(FVector(200.0, 0.0, 0.0), FVector(300.0, 100.0, 100.0)));
			Check(bBlocked && bFree, TEXT("World box clearance vs structures"));
		}
	}
}
