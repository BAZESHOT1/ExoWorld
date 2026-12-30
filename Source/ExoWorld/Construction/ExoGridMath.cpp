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
			// Stage 5.8 STRUCT-CONNECT: occupied cells are the block's visual (rotated) footprint.
			const ExoStructureOps::FExoBlockFootprint Footprint = ExoStructureOps::BlockFootprintCells(S, Block);
			const FIntVector& Min = Footprint.MinCell;
			const FIntVector& Size = Footprint.SizeCells;
			if (C.X >= Min.X && C.X < Min.X + Size.X
				&& C.Y >= Min.Y && C.Y < Min.Y + Size.Y
				&& C.Z >= Min.Z && C.Z < Min.Z + Size.Z)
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
		const ExoStructureOps::FExoBlockFootprint Footprint = ExoStructureOps::BlockFootprintCells(S, Block, UseDef);
		const FVector Min = S.CellToLocalCm(Footprint.MinCell);
		const FVector Max = S.CellToLocalCm(Footprint.MinCell + Footprint.SizeCells);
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
			const ExoStructureOps::FExoBlockFootprint Footprint = ExoStructureOps::BlockFootprintCells(S, AimedBlock);
			BaseCell = Footprint.MinCell;
			AimedSize = Footprint.SizeCells;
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

	// ==================================================================================================== Stage 5.4 (BUILDSNAP)

	FIntVector RotatedFootprintSize(const FIntVector& BaseSize, const FQuat& LocalRot)
	{
		const FIntVector Base = MaxSize(BaseSize);
		const FQuat Q = LocalRot.GetNormalized();
		if (Q.IsIdentity(1e-4))
		{
			return Base;
		}
		double M[3][3];
		for (int32 B = 0; B < 3; ++B)
		{
			FVector Axis = FVector::ZeroVector;
			Axis[B] = 1.0;
			const FVector V = Q.RotateVector(Axis);
			M[0][B] = V.X;
			M[1][B] = V.Y;
			M[2][B] = V.Z;
		}
		// Near a multiple of 90 deg: every |entry| is ~0 or ~1 (<= ~7 deg tilt); use rounded rotated extents.
		bool bAxisAligned = true;
		for (int32 I = 0; I < 3 && bAxisAligned; ++I)
		{
			for (int32 B = 0; B < 3; ++B)
			{
				const double A = FMath::Abs(M[I][B]);
				if (A > 0.12 && A < 0.88)
				{
					bAxisAligned = false;
					break;
				}
			}
		}
		if (!bAxisAligned)
		{
			// Arbitrary tilt: the server validates occupancy with the unrotated footprint; keep the same cells here.
			return Base;
		}
		FIntVector Out = Base;
		for (int32 I = 0; I < 3; ++I)
		{
			double Extent = 0.0;
			for (int32 B = 0; B < 3; ++B)
			{
				Extent += FMath::Abs(M[I][B]) * static_cast<double>(Base[B]);
			}
			Out[I] = FMath::Max(1, FMath::RoundToInt(Extent));
		}
		return Out;
	}

	namespace
	{
		struct FBlockBoxCandidate
		{
			int32 StructureId = 0;
			int32 BlockIndex = INDEX_NONE;
			FVector LocalHit = FVector::ZeroVector;
			FVector LocalNormal = FVector::UpVector;
			double RayDist = 0.0;
			double Miss = 0.0;
			bool bHit = false;
		};

		/** Clips the local-space ray (O + D*t) against the box [Min, Max]; returns the entry t, entry face axis/sign and exit t. */
		bool ClipRayBoxLocal(const FVector& O, const FVector& D, const FVector& Min, const FVector& Max, double MaxDist,
			double& OutTEntry, double& OutTExit, int32& OutAxis, int32& OutSign)
		{
			double TMin = 0.0;
			double TMax = MaxDist;
			int32 Axis = -1;
			int32 Sign = 0;
			for (int32 I = 0; I < 3; ++I)
			{
				const double Oi = O[I];
				const double Di = D[I];
				if (FMath::Abs(Di) < 1e-9)
				{
					if (Oi < Min[I] || Oi > Max[I])
					{
						return false;
					}
					continue;
				}
				double T1 = (Min[I] - Oi) / Di;
				double T2 = (Max[I] - Oi) / Di;
				if (T1 > T2)
				{
					Swap(T1, T2);
				}
				if (T1 > TMin)
				{
					TMin = T1;
					// Entering the slab: with Di > 0 the ray enters at Min (outward normal -axis), else at Max (+axis).
					Axis = I;
					Sign = (Di > 0.0) ? -1 : 1;
				}
				if (T2 < TMax)
				{
					TMax = T2;
				}
				if (TMin > TMax)
				{
					return false;
				}
			}
			if (TMin > MaxDist || TMax < 0.0)
			{
				return false;
			}
			if (Axis < 0)
			{
				// Origin is inside the box: exit face is the opposite of the dominant ray axis.
				int32 Dom = 0;
				if (FMath::Abs(D.Y) > FMath::Abs(D.X) && FMath::Abs(D.Y) >= FMath::Abs(D.Z)) { Dom = 1; }
				else if (FMath::Abs(D.Z) > FMath::Abs(D.X) && FMath::Abs(D.Z) > FMath::Abs(D.Y)) { Dom = 2; }
				Axis = Dom;
				Sign = (D[Dom] > 0.0) ? -1 : 1;
			}
			OutTEntry = TMin;
			OutTExit = TMax;
			OutAxis = Axis;
			OutSign = Sign;
			return true;
		}

		/** Closest approach between the local-space ray segment and the box: alternating projection (converges for convex sets). */
		double RayBoxClosestLocal(const FVector& O, const FVector& D, const FVector& Min, const FVector& Max, double MaxDist,
			double& OutT, FVector& OutQ)
		{
			const FVector Center = (Min + Max) * 0.5;
			double T = FMath::Clamp(FVector::DotProduct(Center - O, D), 0.0, MaxDist);
			FVector P = O + D * T;
			FVector Q = FVector(FMath::Clamp(P.X, Min.X, Max.X), FMath::Clamp(P.Y, Min.Y, Max.Y), FMath::Clamp(P.Z, Min.Z, Max.Z));
			double BestDist = FVector::Dist(P, Q);
			double BestT = T;
			FVector BestQ = Q;
			for (int32 It = 0; It < 16; ++It)
			{
				const double NewT = FMath::Clamp(FVector::DotProduct(Q - O, D), 0.0, MaxDist);
				P = O + D * NewT;
				Q = FVector(FMath::Clamp(P.X, Min.X, Max.X), FMath::Clamp(P.Y, Min.Y, Max.Y), FMath::Clamp(P.Z, Min.Z, Max.Z));
				const double Dist = FVector::Dist(P, Q);
				if (Dist < BestDist - 1e-6)
				{
					BestDist = Dist;
					BestT = NewT;
					BestQ = Q;
				}
				if (FMath::Abs(NewT - T) < 1e-5)
				{
					T = NewT;
					break;
				}
				T = NewT;
			}
			// Final sample at the converged T.
			P = O + D * T;
			Q = FVector(FMath::Clamp(P.X, Min.X, Max.X), FMath::Clamp(P.Y, Min.Y, Max.Y), FMath::Clamp(P.Z, Min.Z, Max.Z));
			{
				const double Dist = FVector::Dist(P, Q);
				if (Dist < BestDist)
				{
					BestDist = Dist;
					BestT = T;
					BestQ = Q;
				}
			}
			OutT = BestT;
			OutQ = BestQ;
			return BestDist;
		}

		/** Outward local normal of the box face nearest to the local point Q (dominant offset from the box centre). */
		FVector BoxFaceNormalLocal(const FVector& Center, const FVector& Half, const FVector& Q)
		{
			const FVector D(
				Half.X > KINDA_SMALL_NUMBER ? (Q.X - Center.X) / Half.X : 0.0,
				Half.Y > KINDA_SMALL_NUMBER ? (Q.Y - Center.Y) / Half.Y : 0.0,
				Half.Z > KINDA_SMALL_NUMBER ? (Q.Z - Center.Z) / Half.Z : 0.0);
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
	}

	bool FindMagneticBlockPick(const TMap<int32, TSharedPtr<FExoStructure>>& Structures, const FVector& RayOriginCm, const FVector& RayDirCm,
		double MaxDistCm, double ToleranceCm, FMagneticBlockPick& OutPick)
	{
		OutPick = FMagneticBlockPick();
		FVector D = RayDirCm;
		if (!D.Normalize() || MaxDistCm <= 0.0 || !FMath::IsFinite(RayOriginCm.X) || !FMath::IsFinite(RayOriginCm.Y) || !FMath::IsFinite(RayOriginCm.Z))
		{
			return false;
		}
		ExoBlocks::EnsureInit();

		bool bFound = false;
		FBlockBoxCandidate Best;
		int32 BestStructureId = 0;

		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
		{
			const FExoStructure* S = Pair.Value.Get();
			if (!S || S->Blocks.Num() == 0)
			{
				continue;
			}
			const FQuat Q = S->Rotation.GetNormalized();
			const FVector LocalO = Q.UnrotateVector(RayOriginCm - S->OriginCm);
			const FVector LocalD = Q.UnrotateVector(D);
			const double Cell = static_cast<double>(CellCm(S->GridKind));
			for (int32 i = 0; i < S->Blocks.Num(); ++i)
			{
				const FExoBlockInstance& Block = S->Blocks[i];
				const ExoStructureOps::FExoBlockFootprint Footprint = ExoStructureOps::BlockFootprintCells(*S, Block);
				const FVector Min(Footprint.MinCell.X * Cell, Footprint.MinCell.Y * Cell, Footprint.MinCell.Z * Cell);
				const FVector Max(Min.X + Footprint.SizeCells.X * Cell, Min.Y + Footprint.SizeCells.Y * Cell, Min.Z + Footprint.SizeCells.Z * Cell);
				const FVector Center = (Min + Max) * 0.5;
				const FVector Half = (Max - Min) * 0.5;

				FBlockBoxCandidate Cand;
				Cand.StructureId = Pair.Key;
				Cand.BlockIndex = i;
				double TEntry = 0.0;
				double TExit = 0.0;
				int32 Axis = 0;
				int32 Sign = 1;
				if (ClipRayBoxLocal(LocalO, LocalD, Min, Max, MaxDistCm, TEntry, TExit, Axis, Sign) && TExit >= 0.0)
				{
					Cand.bHit = true;
					Cand.RayDist = FMath::Max(0.0, TEntry);
					Cand.Miss = 0.0;
					Cand.LocalHit = LocalO + LocalD * Cand.RayDist;
					Cand.LocalNormal = FVector::ZeroVector;
					Cand.LocalNormal[Axis] = static_cast<double>(Sign);
				}
				else if (ToleranceCm > 0.0)
				{
					double TClosest = 0.0;
					FVector QPoint = FVector::ZeroVector;
					const double Miss = RayBoxClosestLocal(LocalO, LocalD, Min, Max, MaxDistCm, TClosest, QPoint);
					if (Miss > ToleranceCm)
					{
						continue;
					}
					Cand.bHit = false;
					Cand.RayDist = TClosest;
					Cand.Miss = Miss;
					Cand.LocalHit = QPoint;
					Cand.LocalNormal = BoxFaceNormalLocal(Center, Half, QPoint);
				}
				else
				{
					continue;
				}

				bool bBetter = false;
				if (!bFound)
				{
					bBetter = true;
				}
				else if (Cand.bHit != Best.bHit)
				{
					bBetter = Cand.bHit; // real hits always beat near misses
				}
				else if (FMath::Abs(Cand.Miss - Best.Miss) > 0.5)
				{
					bBetter = Cand.Miss < Best.Miss;
				}
				else
				{
					bBetter = Cand.RayDist < Best.RayDist - 0.01;
				}
				if (bBetter)
				{
					bFound = true;
					Best = Cand;
					BestStructureId = Pair.Key;
				}
			}
		}

		if (!bFound)
		{
			return false;
		}
		// Local -> world (the local fields stay in the picked structure's lattice so face snapping can use them directly).
		OutPick.StructureId = BestStructureId;
		OutPick.BlockIndex = Best.BlockIndex;
		OutPick.bHit = Best.bHit;
		OutPick.MissCm = Best.Miss;
		OutPick.RayDistCm = Best.RayDist;
		OutPick.LocalHitCm = Best.LocalHit;
		OutPick.LocalNormal = Best.LocalNormal;
		OutPick.LocalRayDir = D; // replaced below with the structure-local direction
		OutPick.HitCm = RayOriginCm + D * Best.RayDist;
		OutPick.NormalCm = Best.LocalNormal;
		if (const TSharedPtr<FExoStructure>* Found = Structures.Find(BestStructureId))
		{
			if (Found && Found->IsValid())
			{
				const FExoStructure& S = **Found;
				OutPick.LocalRayDir = S.Rotation.UnrotateVector(D);
				OutPick.HitCm = S.OriginCm + S.Rotation.RotateVector(Best.LocalHit);
				OutPick.NormalCm = S.Rotation.RotateVector(Best.LocalNormal);
			}
		}
		return true;
	}

	bool SnapMagneticFace(const FExoStructure& S, int32 AimedBlockIndex, const FMagneticBlockPick& Pick, const FIntVector& InSizeCells,
		bool bHorizontalSnap, int32 SnapMode, FIntVector& OutCell, int32& OutSnapKind, int32& OutFaceAxis, int32& OutFaceSign)
	{
		OutCell = FIntVector::ZeroValue;
		OutSnapKind = static_cast<int32>(ESnapKind::FaceAligned);
		OutFaceAxis = 2;
		OutFaceSign = 1;
		if (!S.Blocks.IsValidIndex(AimedBlockIndex))
		{
			return false;
		}
		ExoBlocks::EnsureInit();
		const FIntVector Size = MaxSize(InSizeCells);
		const double Cell = static_cast<double>(CellCm(S.GridKind));
		const FExoBlockInstance& Aimed = S.Blocks[AimedBlockIndex];
		// Stage 5.8 STRUCT-CONNECT: snap against the aimed block's visual (rotated) footprint box, not its recorded cell box.
		const ExoStructureOps::FExoBlockFootprint AimedFootprint = ExoStructureOps::BlockFootprintCells(S, Aimed, ExoBlocks::Find(Aimed.DefId));
		const FIntVector AimedSize = AimedFootprint.SizeCells;
		const FIntVector Base = AimedFootprint.MinCell;

		const FVector LocalHit = Pick.LocalHitCm;
		FVector LocalNormal = Pick.LocalNormal.GetSafeNormal();
		FVector LocalDir = Pick.LocalRayDir.GetSafeNormal();
		if (LocalNormal.IsNearlyZero())
		{
			LocalNormal = FVector::UpVector;
		}
		if (LocalDir.IsNearlyZero())
		{
			LocalDir = FVector::ForwardVector;
		}

		const int32 AimCellT[3] = {
			FMath::FloorToInt(LocalHit.X / Cell),
			FMath::FloorToInt(LocalHit.Y / Cell),
			FMath::FloorToInt(LocalHit.Z / Cell)
		};

		// ---- rank the 6 faces by how well their outward normal matches the hit normal and opposes the aim ray.
		struct FFaceScore { int32 Axis; int32 Sign; double Score; bool bFree; };
		FFaceScore Faces[6];
		int32 NumFaces = 0;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (int32 Sign = -1; Sign <= 1; Sign += 2)
			{
				if (bHorizontalSnap && !(Axis == 2 && Sign == 1))
				{
					continue;
				}
				FVector N = FVector::ZeroVector;
				N[Axis] = static_cast<double>(Sign);
				Faces[NumFaces].Axis = Axis;
				Faces[NumFaces].Sign = Sign;
				Faces[NumFaces].Score = 2.0 * FVector::DotProduct(N, LocalNormal) - FVector::DotProduct(N, LocalDir);
				Faces[NumFaces].bFree = false;
				++NumFaces;
			}
		}
		// insertion sort: descending score (stable, 6 entries)
		for (int32 I = 1; I < NumFaces; ++I)
		{
			const FFaceScore Key = Faces[I];
			int32 J = I - 1;
			while (J >= 0 && Faces[J].Score < Key.Score)
			{
				Faces[J + 1] = Faces[J];
				--J;
			}
			Faces[J + 1] = Key;
		}

		enum class EKind : int32 { Aligned = 0, Center = 1, Edge = 2, Corner = 3 };
		auto MakeFaceCell = [&](int32 Axis, int32 Sign, EKind Kind, FIntVector& OutC)
		{
			FIntVector C = Base;
			C[Axis] = (Sign > 0) ? (Base[Axis] + AimedSize[Axis]) : (Base[Axis] - Size[Axis]);
			int32 T0 = 1;
			int32 T1 = 2;
			if (Axis == 0) { T0 = 1; T1 = 2; }
			else if (Axis == 1) { T0 = 0; T1 = 2; }
			else { T0 = 0; T1 = 1; }
			const int32 Tang[2] = { T0, T1 };
			for (const int32 T : Tang)
			{
				if (Size[T] <= AimedSize[T])
				{
					// 1x1 (or smaller) ghost on a multi-cell face lands over the aimed cell; same size -> aligned to Base.
					C[T] = FMath::Clamp(AimCellT[T], Base[T], Base[T] + AimedSize[T] - Size[T]);
				}
				else
				{
					C[T] = Base[T];
				}
			}
			if (Kind == EKind::Aligned)
			{
				OutC = C;
				return;
			}
			if (Kind == EKind::Center)
			{
				for (const int32 T : Tang)
				{
					C[T] = FMath::RoundToInt(static_cast<double>(Base[T]) + AimedSize[T] * 0.5 - Size[T] * 0.5);
				}
				OutC = C;
				return;
			}
			int32 CenterT[3] = { C.X, C.Y, C.Z };
			for (const int32 T : Tang)
			{
				CenterT[T] = FMath::RoundToInt(static_cast<double>(Base[T]) + AimedSize[T] * 0.5 - Size[T] * 0.5);
			}
			int32 EndPick[3] = { C.X, C.Y, C.Z };
			double Dev[3] = { 0.0, 0.0, 0.0 };
			for (const int32 T : Tang)
			{
				const double BlockCenter = static_cast<double>(Base[T]) + AimedSize[T] * 0.5;
				const double AimCoord = LocalHit[T] / Cell;
				const bool bHigh = AimCoord >= BlockCenter;
				EndPick[T] = bHigh ? (Base[T] + AimedSize[T] - Size[T]) : Base[T];
				Dev[T] = FMath::Abs(AimCoord - BlockCenter) / FMath::Max(0.5, static_cast<double>(AimedSize[T]) * 0.5);
			}
			if (Kind == EKind::Corner)
			{
				C[T0] = EndPick[T0];
				C[T1] = EndPick[T1];
			}
			else
			{
				const int32 EdgeAxis = (Dev[T0] >= Dev[T1]) ? T0 : T1;
				const int32 OtherAxis = (EdgeAxis == T0) ? T1 : T0;
				C[EdgeAxis] = EndPick[EdgeAxis];
				C[OtherAxis] = CenterT[OtherAxis];
			}
			OutC = C;
		};

		auto IsFaceCandidateFree = [&](int32 Axis, int32 Sign, EKind Kind, FIntVector& OutC) -> bool
		{
			MakeFaceCell(Axis, Sign, Kind, OutC);
			return S.IsCellFree(OutC, Size);
		};

		// ---- cap preference: a hit near the top face while looking down (or near the bottom face while looking up)
		//      prefers stacking on that cap face when its cell is free.
		if (!bHorizontalSnap && NumFaces > 0)
		{
			const double TopZ = (Base.Z + AimedSize.Z) * Cell;
			const double BottomZ = Base.Z * Cell;
			int32 PrefSign = 0;
			if (LocalDir.Z < -0.1 && LocalHit.Z >= TopZ - CapFacePreferenceCm && LocalHit.Z <= TopZ + 0.5 * Cell)
			{
				PrefSign = 1;
			}
			else if (LocalDir.Z > 0.1 && LocalHit.Z <= BottomZ + CapFacePreferenceCm && LocalHit.Z >= BottomZ - 0.5 * Cell)
			{
				PrefSign = -1;
			}
			if (PrefSign != 0)
			{
				int32 PrefIndex = INDEX_NONE;
				for (int32 I = 0; I < NumFaces; ++I)
				{
					if (Faces[I].Axis == 2 && Faces[I].Sign == PrefSign)
					{
						PrefIndex = I;
						break;
					}
				}
				if (PrefIndex > 0)
				{
					FIntVector PrefCell = FIntVector::ZeroValue;
					if (IsFaceCandidateFree(2, PrefSign, EKind::Aligned, PrefCell))
					{
						// Move the preferred cap face to the front.
						const FFaceScore Pref = Faces[PrefIndex];
						for (int32 I = PrefIndex; I > 0; --I)
						{
							Faces[I] = Faces[I - 1];
						}
						Faces[0] = Pref;
					}
				}
			}
		}

		int32 PrimaryKind = static_cast<int32>(EKind::Aligned);
		if (SnapMode == static_cast<int32>(ESnapMode::Center))
		{
			PrimaryKind = static_cast<int32>(EKind::Center);
		}
		else if (SnapMode == static_cast<int32>(ESnapMode::Edge))
		{
			PrimaryKind = static_cast<int32>(EKind::Edge);
		}
		else if (SnapMode == static_cast<int32>(ESnapMode::Corner))
		{
			PrimaryKind = static_cast<int32>(EKind::Corner);
		}

		FIntVector BestCell = FIntVector::ZeroValue;
		int32 BestKind = static_cast<int32>(ESnapKind::FaceAligned);
		MakeFaceCell(Faces[0].Axis, Faces[0].Sign, static_cast<EKind>(PrimaryKind), BestCell);
		switch (PrimaryKind)
		{
		case 0: BestKind = static_cast<int32>(ESnapKind::FaceAligned); break;
		case 1: BestKind = static_cast<int32>(ESnapKind::FaceCenter); break;
		case 2: BestKind = static_cast<int32>(ESnapKind::FaceEdge); break;
		default: BestKind = static_cast<int32>(ESnapKind::FaceCorner); break;
		}

		if (SnapMode != static_cast<int32>(ESnapMode::AutoFace))
		{
			OutCell = BestCell;
			OutSnapKind = BestKind;
			OutFaceAxis = Faces[0].Axis;
			OutFaceSign = Faces[0].Sign;
			return true;
		}

		// AutoFace: probe FaceAligned -> Center -> Edge -> Corner on the chosen face; first free wins.
		const EKind Order[4] = { EKind::Aligned, EKind::Center, EKind::Edge, EKind::Corner };
		for (const EKind Kind : Order)
		{
			FIntVector C = FIntVector::ZeroValue;
			if (IsFaceCandidateFree(Faces[0].Axis, Faces[0].Sign, Kind, C))
			{
				OutCell = C;
				OutSnapKind = (Kind == EKind::Aligned) ? static_cast<int32>(ESnapKind::FaceAligned)
					: (Kind == EKind::Center ? static_cast<int32>(ESnapKind::FaceCenter)
						: (Kind == EKind::Edge ? static_cast<int32>(ESnapKind::FaceEdge) : static_cast<int32>(ESnapKind::FaceCorner)));
				OutFaceAxis = Faces[0].Axis;
				OutFaceSign = Faces[0].Sign;
				return true;
			}
		}
		// All candidates overlap: keep the FaceAligned cell so the caller can report "Occupied".
		OutCell = BestCell;
		OutSnapKind = BestKind;
		OutFaceAxis = Faces[0].Axis;
		OutFaceSign = Faces[0].Sign;
		return true;
	}

	float AdjustProjectionDistanceCm(float CurrentCm, float WheelDelta)
	{
		if (!FMath::IsFinite(CurrentCm))
		{
			CurrentCm = DefaultProjectionDistanceCm;
		}
		float Notches = FMath::IsFinite(WheelDelta) ? WheelDelta : 0.0f;
		if (FMath::Abs(Notches) >= 60.0f)
		{
			Notches /= 120.0f; // raw wheel delta (WHEEL_DELTA = 120)
		}
		const float Target = CurrentCm + Notches * ProjectionWheelStepCm;
		return FMath::Clamp(Target, MinProjectionDistanceCm, MaxProjectionDistanceCm);
	}

	bool ShouldUseAirProjection(float ViewPitchDeg, double GroundDistCm, float ProjectionDistanceCm, bool bHasGroundHit)
	{
		if (!bHasGroundHit)
		{
			return true;
		}
		if (ViewPitchDeg > GroundAimPitchDeg)
		{
			return true; // not explicitly aiming down at the ground
		}
		const double Proj = static_cast<double>(FMath::Clamp(ProjectionDistanceCm, MinProjectionDistanceCm, MaxProjectionDistanceCm));
		return GroundDistCm > Proj;
	}

	FVector AirProjectionTarget(const FVector& ViewOriginCm, const FVector& ViewDirCm, float ProjectionDistanceCm)
	{
		const FVector Dir = ViewDirCm.GetSafeNormal();
		const double Proj = static_cast<double>(FMath::Clamp(FMath::IsFinite(ProjectionDistanceCm) ? ProjectionDistanceCm : DefaultProjectionDistanceCm,
			MinProjectionDistanceCm, MaxProjectionDistanceCm));
		return ViewOriginCm + Dir * Proj;
	}

	FVector SnapPointToLattice(const FVector& WorldPointCm, const FBasis& Basis, int32 GridKind)
	{
		const double Cell = static_cast<double>(CellCm(GridKind));
		const FQuat Q = Basis.Rotation.GetNormalized();
		const FVector Local = Q.UnrotateVector(WorldPointCm - Basis.OriginCm);
		const FVector Snapped(
			FMath::FloorToDouble(Local.X / Cell) * Cell,
			FMath::FloorToDouble(Local.Y / Cell) * Cell,
			FMath::FloorToDouble(Local.Z / Cell) * Cell);
		return Basis.OriginCm + Q.RotateVector(Snapped);
	}

	// ==================================================================================================== Stage 5.6 (BUILD-ROT)
	FVector BlockVisualCentreWorld(const FExoStructure& S, const FIntVector& Cell, const FQuat& LocalRot, const FVector& SizeLocalCm)
	{
		return S.CellToWorldCm(Cell) + S.Rotation.RotateVector(LocalRot.GetNormalized().RotateVector(SizeLocalCm * 0.5));
	}

	FIntVector CentrePreservingCell(const FExoStructure& S, const FVector& CentreWorldCm, const FQuat& NewLocalRot, const FVector& SizeLocalCm)
	{
		const double Cell = static_cast<double>(CellCm(S.GridKind));
		const FVector LocalCentre = S.Rotation.UnrotateVector(CentreWorldCm - S.OriginCm);
		const FVector Half = NewLocalRot.GetNormalized().RotateVector(SizeLocalCm * 0.5);
		const FVector Cells((LocalCentre.X - Half.X) / Cell, (LocalCentre.Y - Half.Y) / Cell, (LocalCentre.Z - Half.Z) / Cell);
		if (Cells.ContainsNaN())
		{
			return FIntVector::ZeroValue;
		}
		return FIntVector(FMath::RoundToInt(Cells.X), FMath::RoundToInt(Cells.Y), FMath::RoundToInt(Cells.Z));
	}

	FIntVector CentrePreservingCell(const FExoStructure& S, const FIntVector& OldCell, const FQuat& OldLocalRot, const FQuat& NewLocalRot, const FIntVector& SizeCells)
	{
		const FIntVector Size = MaxSize(SizeCells);
		const double Cell = static_cast<double>(CellCm(S.GridKind));
		const FVector SizeLocalCm(Size.X * Cell, Size.Y * Cell, Size.Z * Cell);
		const FVector OldCentre = BlockVisualCentreWorld(S, OldCell, OldLocalRot, SizeLocalCm);
		return CentrePreservingCell(S, OldCentre, NewLocalRot, SizeLocalCm);
	}

	FIntVector CentrePreservingFreeCell(const FExoStructure& S, const FVector& CentreWorldCm, const FQuat& NewLocalRot, const FVector& SizeLocalCm, const FIntVector& InFootprintCells)
	{
		const FIntVector Footprint = MaxSize(InFootprintCells);
		// Stage 5.8 STRUCT-CONNECT: a generic block rotated about its min corner occupies the rotated (visual) cell box;
		// check the cells that will really be occupied at the candidate cell.
		auto IsFreeAt = [&S, &Footprint, &NewLocalRot](const FIntVector& CandidateCell)
		{
			const ExoStructureOps::FExoBlockFootprint Cells = ExoStructureOps::MakeBlockFootprint(CandidateCell, Footprint, NewLocalRot, /*bCentrePivot*/ false);
			return S.IsCellFree(Cells.MinCell, Cells.SizeCells);
		};
		const FIntVector Rounded = CentrePreservingCell(S, CentreWorldCm, NewLocalRot, SizeLocalCm);
		if (IsFreeAt(Rounded))
		{
			return Rounded;
		}
		FIntVector Best = Rounded;
		double BestErr = TNumericLimits<double>::Max();
		int32 BestRank = TNumericLimits<int32>::Max();
		for (int32 OffsetX = -1; OffsetX <= 1; ++OffsetX)
		{
			for (int32 OffsetY = -1; OffsetY <= 1; ++OffsetY)
			{
				for (int32 OffsetZ = -1; OffsetZ <= 1; ++OffsetZ)
				{
					const int32 Rank = FMath::Abs(OffsetX) + FMath::Abs(OffsetY) + FMath::Abs(OffsetZ);
					if (Rank == 0)
					{
						continue;
					}
					const FIntVector C = Rounded + FIntVector(OffsetX, OffsetY, OffsetZ);
					if (!IsFreeAt(C))
					{
						continue;
					}
					const FVector NewCentre = BlockVisualCentreWorld(S, C, NewLocalRot, SizeLocalCm);
					const double Err = FVector::DistSquared(NewCentre, CentreWorldCm);
					if (Err < BestErr - 1e-6 || (FMath::Abs(Err - BestErr) <= 1e-6 && Rank < BestRank))
					{
						Best = C;
						BestErr = Err;
						BestRank = Rank;
					}
				}
			}
		}
		return Best;
	}

	FVector FirstBlockOriginForCentre(const FVector& CentreWorldCm, const FQuat& Rotation, const FVector& SizeLocalCm, double CellCm, const FQuat& LatticeRotation)
	{
		const FQuat Q = Rotation.GetNormalized();
		const FVector RawOrigin = CentreWorldCm - Q.RotateVector(SizeLocalCm * 0.5);
		if (!(CellCm > 0.0) || !FMath::IsFinite(CellCm))
		{
			return RawOrigin;
		}
		const FQuat L = LatticeRotation.GetNormalized();
		const FVector Local = L.UnrotateVector(RawOrigin);
		const FVector Snapped(
			FMath::RoundToDouble(Local.X / CellCm) * CellCm,
			FMath::RoundToDouble(Local.Y / CellCm) * CellCm,
			FMath::RoundToDouble(Local.Z / CellCm) * CellCm);
		return L.RotateVector(Snapped);
	}

	bool VehicleMountCell(const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleSizeCells, FIntVector& OutCell)
	{
		if (AimedBlockSize.X <= 0 || AimedBlockSize.Y <= 0 || AimedBlockSize.Z <= 0
			|| VehicleSizeCells.X <= 0 || VehicleSizeCells.Y <= 0 || VehicleSizeCells.Z <= 0)
		{
			OutCell = FIntVector::ZeroValue;
			return false;
		}
		// Aimed footprint centre (integer cell): 1x1 -> the cell itself, 2x1 -> the min cell, 3x3 -> the middle cell.
		const FIntVector AimCentre(
			AimedBlockCell.X + (AimedBlockSize.X - 1) / 2,
			AimedBlockCell.Y + (AimedBlockSize.Y - 1) / 2,
			AimedBlockCell.Z);
		OutCell = FIntVector(
			AimCentre.X - (VehicleSizeCells.X - 1) / 2,
			AimCentre.Y - (VehicleSizeCells.Y - 1) / 2,
			AimedBlockCell.Z - VehicleSizeCells.Z);
		return true;
	}

	// ==================================================================================================== Stage 5.8 (side mounting)
	namespace
	{
		/** floor((AimedSize - VehSize) / 2) as an integer cell offset (centres the vehicle footprint on the aimed block face). */
		int32 VehSideCentreOffset(int32 AimedSize, int32 VehSize)
		{
			return FMath::FloorToInt(static_cast<float>(AimedSize - VehSize) * 0.5f);
		}
	}

	bool VehicleSideMountCell(const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleSizeCells, int32 FaceAxis, int32 FaceSign, FIntVector& OutCell)
	{
		if (AimedBlockSize.X <= 0 || AimedBlockSize.Y <= 0 || AimedBlockSize.Z <= 0
			|| VehicleSizeCells.X <= 0 || VehicleSizeCells.Y <= 0 || VehicleSizeCells.Z <= 0
			|| (FaceAxis != 0 && FaceAxis != 1) || (FaceSign != 1 && FaceSign != -1))
		{
			OutCell = FIntVector::ZeroValue;
			return false;
		}
		// Stage 5.9 clearance rules (vertical anchoring):
		//  - wheels (cube footprint X == Y == Z): vertically CENTRED on the aimed block (one block high: wheels of any size have
		//    their centre at the block centre; 1x1 -> Z level with the hull bottom, default ride height drops it 0.45 blocks;
		//    3x3 -> 1 cell below, 1 m hull clearance; 5x5 -> 2 cells below, 2 m clearance);
		//  - tracks (elongated: X != Z): one track sits directly below the aimed block bottom (Z = Aimed.Z - VehSize.Z), so the
		//    hull bottom rests on top of the belt (tank-like ~1 m clearance after roller sag).
		const bool bWheelShape = (VehicleSizeCells.X == VehicleSizeCells.Y && VehicleSizeCells.Y == VehicleSizeCells.Z);
		const int32 DZ = bWheelShape ? FMath::FloorToInt(static_cast<float>(AimedBlockSize.Z - VehicleSizeCells.Z) * 0.5f) : -VehicleSizeCells.Z;
		const int32 Z = AimedBlockCell.Z + DZ;
		if (FaceAxis == 0)
		{
			const int32 X = (FaceSign > 0) ? (AimedBlockCell.X + AimedBlockSize.X) : (AimedBlockCell.X - VehicleSizeCells.X);
			const int32 Y = AimedBlockCell.Y + VehSideCentreOffset(AimedBlockSize.Y, VehicleSizeCells.Y);
			OutCell = FIntVector(X, Y, Z);
		}
		else
		{
			const int32 Y = (FaceSign > 0) ? (AimedBlockCell.Y + AimedBlockSize.Y) : (AimedBlockCell.Y - VehicleSizeCells.Y);
			const int32 X = AimedBlockCell.X + VehSideCentreOffset(AimedBlockSize.X, VehicleSizeCells.X);
			OutCell = FIntVector(X, Y, Z);
		}
		return true;
	}

	bool VehicleSideMountFromAim(const FQuat& StructureRotation, const FVector& AimDirWorld, const FVector& HitNormalWorld,
		const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleSizeCells,
		FIntVector& OutCell, int32& OutFaceAxis, int32& OutFaceSign)
	{
		const FQuat InvRot = StructureRotation.GetNormalized().Inverse();
		const FVector NLocal = InvRot.RotateVector(HitNormalWorld);
		const FVector DLocal = InvRot.RotateVector(AimDirWorld);
		int32 Axis = 0;
		int32 Sign = 1;
		if (FMath::Abs(NLocal.X) >= 0.5 || FMath::Abs(NLocal.Y) >= 0.5)
		{
			// 1) clean horizontal hit face: the face that was hit (dominant horizontal normal component)
			if (FMath::Abs(NLocal.X) >= FMath::Abs(NLocal.Y))
			{
				Axis = 0;
				Sign = (NLocal.X >= 0.0) ? 1 : -1;
			}
			else
			{
				Axis = 1;
				Sign = (NLocal.Y >= 0.0) ? 1 : -1;
			}
		}
		else if (FMath::Abs(DLocal.X) >= 0.1 || FMath::Abs(DLocal.Y) >= 0.1)
		{
			// 2) top / bottom hit (or zero normal): horizontal aim direction -> the side facing the player (opposite the aim)
			if (FMath::Abs(DLocal.X) >= FMath::Abs(DLocal.Y))
			{
				Axis = 0;
				Sign = (DLocal.X >= 0.0) ? -1 : 1;
			}
			else
			{
				Axis = 1;
				Sign = (DLocal.Y >= 0.0) ? -1 : 1;
			}
		}
		else
		{
			// 3) deterministic fallback: +X face
			Axis = 0;
			Sign = 1;
		}
		OutFaceAxis = Axis;
		OutFaceSign = Sign;
		return VehicleSideMountCell(AimedBlockCell, AimedBlockSize, VehicleSizeCells, Axis, Sign, OutCell);
	}

	// ==================================================================================================== Stage 5.9.4 (yaw-aware side mounting)
	bool VehicleSideMountCellYawed(const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleBaseSizeCells,
		int32 YawSteps, int32 FaceAxis, int32 FaceSign, FIntVector& OutCell)
	{
		OutCell = FIntVector::ZeroValue;
		if (VehicleBaseSizeCells.X <= 0 || VehicleBaseSizeCells.Y <= 0 || VehicleBaseSizeCells.Z <= 0
			|| AimedBlockSize.X <= 0 || AimedBlockSize.Y <= 0 || AimedBlockSize.Z <= 0
			|| (FaceAxis != 0 && FaceAxis != 1) || (FaceSign != 1 && FaceSign != -1))
		{
			return false;
		}
		int32 Steps = YawSteps % 4;
		if (Steps < 0)
		{
			Steps += 4;
		}
		// Quarter-turn yaw about Z: odd steps swap X/Y (track length follows the vehicle travel direction, width points outward).
		const FIntVector RotSize = (Steps % 2 == 0) ? VehicleBaseSizeCells : FIntVector(VehicleBaseSizeCells.Y, VehicleBaseSizeCells.X, VehicleBaseSizeCells.Z);
		FIntVector DesiredMin = FIntVector::ZeroValue;
		if (!VehicleSideMountCell(AimedBlockCell, AimedBlockSize, RotSize, FaceAxis, FaceSign, DesiredMin))
		{
			return false;
		}
		// Exact inverse of ExoStructureOps::MakeBlockFootprint(Cell, Base, Yaw, bCentrePivot = true):
		// MinCell = Cell + ( floor((Base.I - RotSize.I) / 2) ).
		const FIntVector Offset(
			FMath::FloorToInt(static_cast<double>(VehicleBaseSizeCells.X - RotSize.X) * 0.5),
			FMath::FloorToInt(static_cast<double>(VehicleBaseSizeCells.Y - RotSize.Y) * 0.5),
			FMath::FloorToInt(static_cast<double>(VehicleBaseSizeCells.Z - RotSize.Z) * 0.5));
		OutCell = DesiredMin - Offset;
		return true;
	}

	bool VehicleSideMountFromAimYawed(const FQuat& StructureRotation, const FVector& AimDirWorld, const FVector& HitNormalWorld,
		const FIntVector& AimedBlockCell, const FIntVector& AimedBlockSize, const FIntVector& VehicleBaseSizeCells, int32 YawSteps,
		FIntVector& OutCell, int32& OutFaceAxis, int32& OutFaceSign)
	{
		// Face selection is identical to VehicleSideMountFromAim (aim-based, in structure-local axes); only the cell mapping
		// accounts for the vehicle's own yaw.
		int32 DummyAxis = 0, DummySign = 0;
		FIntVector DummyCell = FIntVector::ZeroValue;
		if (!VehicleSideMountFromAim(StructureRotation, AimDirWorld, HitNormalWorld, AimedBlockCell, AimedBlockSize, VehicleBaseSizeCells,
			DummyCell, DummyAxis, DummySign))
		{
			return false;
		}
		OutFaceAxis = DummyAxis;
		OutFaceSign = DummySign;
		return VehicleSideMountCellYawed(AimedBlockCell, AimedBlockSize, VehicleBaseSizeCells, YawSteps, DummyAxis, DummySign, OutCell);
	}

	// ==================================================================================================== Stage 5.6 hotfix #2 (BUILD-ROT vehicles yaw)
	int32 NormalizeYawSteps(int32 Steps)
	{
		int32 Out = Steps % 4;
		if (Out < 0)
		{
			Out += 4;
		}
		return Out;
	}

	FQuat VehicleYawQuat(int32 Steps)
	{
		const int32 S = NormalizeYawSteps(Steps);
		return FQuat(FVector::UpVector, static_cast<double>(S) * HALF_PI);
	}

	int32 YawStepsFromQuat(const FQuat& LocalRot)
	{
		const double YawDeg = static_cast<double>(FRotator(LocalRot.GetNormalized()).Yaw);
		if (!FMath::IsFinite(YawDeg))
		{
			return 0;
		}
		double Norm = FMath::Fmod(YawDeg, 360.0);
		if (Norm < 0.0)
		{
			Norm += 360.0;
		}
		return NormalizeYawSteps(FMath::RoundToInt(Norm / 90.0));
	}

	int32 VehicleDefaultYawSteps(const FExoStructure& S)
	{
		ExoBlocks::EnsureInit();
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!Def || Def->Family != EExoBlockFamily::PilotSeat || !B.IsComplete())
			{
				continue;
			}
			FVector Fwd = B.LocalRot.RotateVector(FVector(1.0, 0.0, 0.0));
			Fwd.Z = 0.0;
			if (!Fwd.Normalize())
			{
				Fwd = FVector(1.0, 0.0, 0.0);
			}
			// +X -> 0, +Y -> 1 (+90 deg about +Z), -X -> 2, -Y -> 3.
			return NormalizeYawSteps(FMath::RoundToInt(FMath::Atan2(Fwd.Y, Fwd.X) / HALF_PI));
		}
		return 0;
	}

	FTransform PivotAboutCentre(const FVector& CellMinLocalCm, const FVector& SizeLocalCm, const FQuat& Yaw)
	{
		const FQuat Q = Yaw.GetNormalized();
		const FVector Half = SizeLocalCm * 0.5;
		const FVector Translation = CellMinLocalCm + Half - Q.RotateVector(Half);
		return FTransform(Q, Translation, FVector::OneVector);
	}

	FTransform TransformTrackPartAroundCentre(const FTransform& Base, const FVector& CellMinLocalCm, const FVector& SizeLocalCm, const FQuat& Yaw)
	{
		const FQuat Q = Yaw.GetNormalized();
		const FVector Centre = CellMinLocalCm + SizeLocalCm * 0.5;
		const FVector Pos = Centre + Q.RotateVector(Base.GetTranslation() - Centre);
		return FTransform((Q * Base.GetRotation()).GetNormalized(), Pos, Base.GetScale3D());
	}

	FVector TrackRollerLocal(double BaseX, const FVector& CellCentreLocalCm, double CellMinZ, double RideHeightCm, const FQuat& Yaw)
	{
		const FVector Pivot(CellCentreLocalCm.X, CellCentreLocalCm.Y, CellMinZ - RideHeightCm);
		return Pivot + Yaw.GetNormalized().RotateVector(FVector(BaseX - CellCentreLocalCm.X, 0.0, 0.0));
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

		// ---- 20) Stage 5.6 BUILD-ROT: centre-preserving cell math
		{
			const FQuat Yaw90(FVector::UpVector, HALF_PI);
			const FQuat Yaw180(FVector::UpVector, PI);
			const FQuat Yaw270(FVector::UpVector, -HALF_PI);
			const FQuat Pitch90 = FRotator(90.0f, 0.0f, 0.0f).Quaternion();
			const FQuat Pitch180 = FRotator(180.0f, 0.0f, 0.0f).Quaternion();
			const FQuat Roll90 = FRotator(0.0f, 0.0f, 90.0f).Quaternion();
			const FQuat Roll270 = FRotator(0.0f, 0.0f, -90.0f).Quaternion();
			const FQuat Roll180 = FRotator(0.0f, 0.0f, 180.0f).Quaternion();
			FExoStructure S;
			S.OriginCm = FVector(500.0, -300.0, 40.0);
			S.Rotation = FQuat::Identity;
			S.GridKind = 0;
			const double Cell = 100.0;

			// 20a) 1x1x1 cube: the centre is preserved EXACTLY for every 90 deg yaw/pitch/roll step
			const FIntVector CubeCell(2, -1, 3);
			const FVector CubeSize(Cell, Cell, Cell);
			const FVector CubeOldCentre = BlockVisualCentreWorld(S, CubeCell, FQuat::Identity, CubeSize);
			bool bCubeExact = CubeOldCentre.Equals(S.CellToWorldCm(CubeCell) + FVector(50.0, 50.0, 50.0), 1e-3);
			for (const FQuat& Q : { Yaw90, Yaw180, Yaw270, Pitch90, Pitch180, Roll90, Roll270, Roll180 })
			{
				const FIntVector NewCell = CentrePreservingCell(S, CubeCell, FQuat::Identity, Q, FIntVector(1, 1, 1));
				const FVector NewCentre = BlockVisualCentreWorld(S, NewCell, Q, CubeSize);
				bCubeExact = bCubeExact && FVector::Dist(NewCentre, CubeOldCentre) < 1e-3;
			}
			// 4 x yaw 90 in sequence returns to the original cell with the same centre
			FIntVector StepCell = CubeCell;
			FQuat StepRot = FQuat::Identity;
			for (const FQuat& Q : { Yaw90, Yaw180, Yaw270, FQuat::Identity })
			{
				StepCell = CentrePreservingCell(S, StepCell, StepRot, Q, FIntVector(1, 1, 1));
				StepRot = Q;
			}
			FVector CubeFreeCentre = BlockVisualCentreWorld(S, StepCell, FQuat::Identity, CubeSize);
			// rotating the same cube in place never moves the cell for 4 full yaw steps; the step cells stay on the lattice ring around the anchor
			const FIntVector YawCell = CentrePreservingCell(S, CubeCell, FQuat::Identity, Yaw90, FIntVector(1, 1, 1));
			bCubeExact = bCubeExact && StepCell == CubeCell && FVector::Dist(CubeFreeCentre, CubeOldCentre) < 1e-3
				&& YawCell == FIntVector(CubeCell.X + 1, CubeCell.Y, CubeCell.Z);
			Check(bCubeExact, TEXT("Stage 5.6 BUILD-ROT: 1x1x1 cube rotated yaw/pitch/roll 90..270 about the cell centre keeps the exact visual centre (centre-preserving cell shifts on the lattice ring, 4 yaw steps return to the cell)"));

			// 20b) 2x1x1 (solar panel / refiner) yaw 90: centre stays within half a cell per axis
			{
				const FIntVector OldCell(1, 2, 3);
				const FVector SizeLocal(2.0 * Cell, Cell, Cell);
				const FVector OldCentre = BlockVisualCentreWorld(S, OldCell, FQuat::Identity, SizeLocal);
				const FIntVector NewCell = CentrePreservingCell(S, OldCell, FQuat::Identity, Yaw90, FIntVector(2, 1, 1));
				const FVector NewCentre = BlockVisualCentreWorld(S, NewCell, Yaw90, SizeLocal);
				const FVector Err = (NewCentre - OldCentre).GetAbs();
				const bool bOk = Err.X <= 0.5 * Cell + 1e-3 && Err.Y <= 0.5 * Cell + 1e-3 && Err.Z <= 0.5 * Cell + 1e-3 && NewCell != OldCell;
				Check(bOk, TEXT("Stage 5.6 BUILD-ROT: 2x1x1 block (solar panel / refiner) yaw 90 keeps the visual centre within half a cell per axis (cell re-derived, not rotated around the min corner)"));
			}

			// 20c) 1x1x2 (wind turbine) pitch 90: centre stays within half a cell per axis (cell re-derived)
			{
				const FIntVector OldCell(3, 2, 1);
				const FVector SizeLocal(Cell, Cell, 2.0 * Cell);
				const FVector OldCentre = BlockVisualCentreWorld(S, OldCell, FQuat::Identity, SizeLocal);
				const FIntVector NewCell = CentrePreservingCell(S, OldCell, FQuat::Identity, Pitch90, FIntVector(1, 1, 2));
				const FVector NewCentre = BlockVisualCentreWorld(S, NewCell, Pitch90, SizeLocal);
				const FVector Err = (NewCentre - OldCentre).GetAbs();
				const bool bOk = Err.X <= 0.5 * Cell + 1e-3 && Err.Y <= 0.5 * Cell + 1e-3 && Err.Z <= 0.5 * Cell + 1e-3;
				Check(bOk, TEXT("Stage 5.6 BUILD-ROT: 1x1x2 wind turbine pitched 90 keeps the visual centre within half a cell per axis"));
			}

			// 20d) 3x3 wheel block yaw 90: centre preserved EXACTLY (half extent 1.5 cells maps to the lattice)
			{
				const FIntVector OldCell(0, 0, 0);
				const FVector SizeLocal(3.0 * Cell, 3.0 * Cell, 3.0 * Cell);
				const FVector OldCentre = BlockVisualCentreWorld(S, OldCell, FQuat::Identity, SizeLocal);
				const FIntVector NewCell = CentrePreservingCell(S, OldCell, FQuat::Identity, Yaw90, FIntVector(3, 3, 3));
				const FVector NewCentre = BlockVisualCentreWorld(S, NewCell, Yaw90, SizeLocal);
				Check(NewCell == FIntVector(3, 0, 0) && FVector::Dist(NewCentre, OldCentre) < 1e-3,
					TEXT("Stage 5.6 BUILD-ROT: 3x3 wheel block yaw 90 keeps the visual centre exactly (cell 0,0,0 -> 3,0,0)"));
			}

			// 20e) centre-preserving cell on a rotated structure: 2x1x1 yaw 90 in structure-local axes
			{
				FExoStructure RS = S;
				RS.Rotation = FQuat(FVector::UpVector, HALF_PI);
				const FVector SizeLocal(2.0 * Cell, Cell, Cell);
				const FIntVector OldCell(2, -1, 0);
				const FVector OldCentre = BlockVisualCentreWorld(RS, OldCell, FQuat::Identity, SizeLocal);
				const FIntVector NewCell = CentrePreservingCell(RS, OldCell, FQuat::Identity, Yaw90, FIntVector(2, 1, 1));
				const FVector NewCentre = BlockVisualCentreWorld(RS, NewCell, Yaw90, SizeLocal);
				const FVector Err = (NewCentre - OldCentre).GetAbs();
				Check(Err.X <= 0.5 * Cell + 1e-3 && Err.Y <= 0.5 * Cell + 1e-3 && Err.Z <= 0.5 * Cell + 1e-3,
					TEXT("Stage 5.6 BUILD-ROT: centre-preserving cell works in structure-local axes on a yaw-90 rotated structure"));
			}

			// 20f) free-cell fallback: rounded cell occupied -> nearest free neighbour with smallest centre error
			{
				const FVector SizeLocal(2.0 * Cell, Cell, Cell);
				const FIntVector OldCell(0, 0, 0);
				const FVector OldCentre = BlockVisualCentreWorld(S, OldCell, FQuat::Identity, SizeLocal);
				const FIntVector Rounded = CentrePreservingCell(S, OldCell, FQuat::Identity, Yaw90, FIntVector(2, 1, 1));
				FExoStructure FS = S;
				ExoBlocks::EnsureInit();
				// Stage 5.8 STRUCT-CONNECT: a yaw-90 2x1 block at `Rounded` occupies its rotated visual footprint
				// (min = Rounded + (-1,0,0), size (1,2,1)); put the blocker into that real footprint cell.
				const ExoStructureOps::FExoBlockFootprint BlockedCells = ExoStructureOps::MakeBlockFootprint(Rounded, FIntVector(2, 1, 1), Yaw90, false);
				FExoBlockInstance Blocker;
				Blocker.Index = 0;
				Blocker.DefId = WoodBlock;
				Blocker.Cell = BlockedCells.MinCell;
				FS.Blocks.Add(Blocker);
				FS.Occupy(Blocker, FIntVector(1, 1, 1));
				const FIntVector FreeCell = CentrePreservingFreeCell(FS, OldCentre, Yaw90, SizeLocal, FIntVector(2, 1, 1));
				const FVector NewCentre = BlockVisualCentreWorld(FS, FreeCell, Yaw90, SizeLocal);
				const ExoStructureOps::FExoBlockFootprint FreeCells = ExoStructureOps::MakeBlockFootprint(FreeCell, FIntVector(2, 1, 1), Yaw90, false);
				const FIntVector RoundedFreeCell = CentrePreservingFreeCell(S, OldCentre, Yaw90, SizeLocal, FIntVector(2, 1, 1));
				const bool bOk = RoundedFreeCell == Rounded && FreeCell != Rounded
					&& !FS.IsCellFree(BlockedCells.MinCell, BlockedCells.SizeCells) && FS.IsCellFree(FreeCells.MinCell, FreeCells.SizeCells)
					&& FVector::Dist(NewCentre, OldCentre) <= FMath::Sqrt(0.5) * Cell + 1e-3;
				Check(bOk, TEXT("Stage 5.6 BUILD-ROT: centre-preserving free cell skips an occupied rounded cell and picks the nearest free neighbour (centre error <= half-cell diagonal)"));
			}
		}

		// ---- 21) Stage 5.6 BUILD-ROT: first-block origin keeps the block centre at the anchor
		{
			const double Cell = 100.0;
			const FQuat Yaw90(FVector::UpVector, HALF_PI);
			const FQuat Pitch90 = FRotator(90.0f, 0.0f, 0.0f).Quaternion();
			const FQuat Roll90 = FRotator(0.0f, 0.0f, 90.0f).Quaternion();
			const FQuat Yaw180(FVector::UpVector, PI);
			const FVector CubeSize(Cell, Cell, Cell);
			const FVector Anchor(350.0, 250.0, 250.0); // cell centre of lattice cell (3,2,2)
			bool bOk = FVector::Dist(FirstBlockOriginForCentre(Anchor, FQuat::Identity, CubeSize, Cell), FVector(300.0, 200.0, 200.0)) < 1e-6;
			for (const FQuat& Q : { Yaw90, Pitch90, Roll90, Yaw180 })
			{
				const FVector Origin = FirstBlockOriginForCentre(Anchor, Q, CubeSize, Cell);
				const FVector Centre = Origin + Q.RotateVector(CubeSize * 0.5);
				const bool bOnLattice = FMath::IsNearlyEqual(Origin.X, FMath::RoundToDouble(Origin.X / Cell) * Cell, 1e-6)
					&& FMath::IsNearlyEqual(Origin.Y, FMath::RoundToDouble(Origin.Y / Cell) * Cell, 1e-6)
					&& FMath::IsNearlyEqual(Origin.Z, FMath::RoundToDouble(Origin.Z / Cell) * Cell, 1e-6);
				bOk = bOk && bOnLattice && FVector::Dist(Centre, Anchor) < 1e-4;
			}
			// 2x1x1 yaw 90: rounded origin on the lattice, centre within half a cell per axis
			{
				const FVector SizeLocal(2.0 * Cell, Cell, Cell);
				const FVector BlockAnchor(200.0, 150.0, 150.0); // centre of a 2x1x1 block at origin (100,100,100)
				const FVector Origin = FirstBlockOriginForCentre(BlockAnchor, Yaw90, SizeLocal, Cell);
				const FVector Centre = Origin + Yaw90.RotateVector(SizeLocal * 0.5);
				const FVector Err = (Centre - BlockAnchor).GetAbs();
				const bool bOnLattice = FMath::IsNearlyEqual(Origin.X, FMath::RoundToDouble(Origin.X / Cell) * Cell, 1e-6)
					&& FMath::IsNearlyEqual(Origin.Y, FMath::RoundToDouble(Origin.Y / Cell) * Cell, 1e-6)
					&& FMath::IsNearlyEqual(Origin.Z, FMath::RoundToDouble(Origin.Z / Cell) * Cell, 1e-6);
				bOk = bOk && bOnLattice && Err.X <= 0.5 * Cell + 1e-3 && Err.Y <= 0.5 * Cell + 1e-3 && Err.Z <= 0.5 * Cell + 1e-3;
			}
			// rotated basis lattice: identity user rotation returns the exact basis origin
			{
				const FQuat BasisRot = FRotator(12.0f, 37.0f, 0.0f).Quaternion();
				const FVector BasisOrigin = BasisRot.RotateVector(FVector(300.0, 200.0, 100.0));
				const FVector BasisAnchor = BasisOrigin + BasisRot.RotateVector(CubeSize * 0.5);
				const FVector Origin = FirstBlockOriginForCentre(BasisAnchor, BasisRot, CubeSize, Cell, BasisRot);
				const FVector Centre = Origin + BasisRot.RotateVector(CubeSize * 0.5);
				bOk = bOk && FVector::Dist(Origin, BasisOrigin) < 1e-3 && FVector::Dist(Centre, BasisAnchor) < 1e-4;
			}
			Check(bOk, TEXT("Stage 5.6 BUILD-ROT: first-block origin = centre - Rotation*(half size) on the lattice; 1x1x1 yaw/pitch/roll 90 keeps the exact anchor centre, 2x1x1 yaw 90 within half a cell per axis, rotated basis lattice round-trips"));
		}

		// ---- 22) Stage 5.6 vehicles: wheel/track mount cell under an aimed structure block
		{
			auto AboveIsInside = [](const FIntVector& AimedCell, const FIntVector& ArmedSize, const FIntVector& VehCell, const FIntVector& VehSize) -> bool
			{
				// the aimed block cells (at Z = AimedCell.Z, directly above the vehicle top face) must lie inside the vehicle footprint column
				for (int32 DX = 0; DX < ArmedSize.X; ++DX)
				{
					for (int32 DY = 0; DY < ArmedSize.Y; ++DY)
					{
						const int32 AX = AimedCell.X + DX;
						const int32 AY = AimedCell.Y + DY;
						const bool bInX = AX >= VehCell.X && AX < VehCell.X + VehSize.X;
						const bool bInY = AY >= VehCell.Y && AY < VehCell.Y + VehSize.Y;
						const bool bZ = (VehCell.Z + VehSize.Z) == AimedCell.Z;
						if (!(bInX && bInY && bZ))
						{
							return false;
						}
					}
				}
				return true;
			};
			FIntVector C;
			const FIntVector Aim(10, 20, 30);
			const FIntVector AimSize(1, 1, 1);
			bool bOk = true;
			struct FCase { FIntVector VehSize; FIntVector Want; };
			const FCase Cases[] = {
				{ FIntVector(1, 1, 1), FIntVector(10, 20, 29) },   // wheel_1x1
				{ FIntVector(3, 3, 3), FIntVector(9, 19, 27) },    // wheel_3x3
				{ FIntVector(5, 5, 5), FIntVector(8, 18, 25) },    // wheel_5x5
				{ FIntVector(5, 1, 1), FIntVector(8, 20, 29) },    // track_1x5
				{ FIntVector(9, 2, 1), FIntVector(6, 20, 29) },    // track_2x9
				{ FIntVector(16, 3, 1), FIntVector(3, 19, 29) },   // track_3x16
				{ FIntVector(12, 12, 12), FIntVector(5, 15, 18) }, // wheel_3x3 small grid (12x12x12 cells)
			};
			for (const FCase& Case : Cases)
			{
				C = FIntVector::ZeroValue;
				bOk = bOk && VehicleMountCell(Aim, AimSize, Case.VehSize, C) && C == Case.Want && AboveIsInside(Aim, AimSize, C, Case.VehSize);
			}
			// multi-cell aimed block: wheel centred under the aimed footprint centre cell (10..11, 20..22, 30 -> centre (10,21,30))
			FIntVector CMulti = FIntVector::ZeroValue;
			const bool bMulti = VehicleMountCell(FIntVector(10, 20, 30), FIntVector(2, 3, 1), FIntVector(1, 1, 1), CMulti)
				&& CMulti == FIntVector(10, 21, 29) && (CMulti.Z + 1) == 30
				&& 10 >= CMulti.X && 10 < CMulti.X + 1 && 21 >= CMulti.Y && 21 < CMulti.Y + 1;
			// large aimed block (5x5x3) with wheel_3x3: centred under the aimed footprint middle cell (12,22,30)
			FIntVector CBig = FIntVector::ZeroValue;
			const bool bBig = VehicleMountCell(FIntVector(10, 20, 30), FIntVector(5, 5, 3), FIntVector(3, 3, 3), CBig)
				&& CBig == FIntVector(11, 21, 27) && (CBig.Z + 3) == 30
				&& 12 >= CBig.X && 12 < CBig.X + 3 && 22 >= CBig.Y && 22 < CBig.Y + 3;
			const bool bInvalid = !VehicleMountCell(Aim, AimSize, FIntVector(0, 1, 1), C) && !VehicleMountCell(Aim, FIntVector(1, 0, 1), FIntVector(1, 1, 1), C);
			Check(bOk && bMulti && bBig && bInvalid,
				TEXT("Stage 5.6 vehicles: VehicleMountCell - wheel 1x1/3x3/5x5 and tracks 1x5/2x9/3x16 (<-8,20,29> / <6,20,29> / <3,19,29>), small-grid wheel_3x3 12^3 -> <-5,-5,-12>, hangs under the aimed block (top face flush, aimed cell inside the footprint column)"));
		}

		// ---- 23) Stage 5.6 hotfix #2: vehicle yaw rotation (seat-aligned default), centre-pivot transforms, track rollers
		{
			ExoBlocks::EnsureInit();
			const FName SeatId(TEXT("pilot_seat"));
			const bool bHasSeat = ExoBlocks::Find(SeatId) != nullptr;

			// 23a) yaw steps <-> quaternion
			const bool bSteps = NormalizeYawSteps(-1) == 3 && NormalizeYawSteps(4) == 0 && NormalizeYawSteps(5) == 1
				&& VehicleYawQuat(1).RotateVector(FVector(1, 0, 0)).Equals(FVector(0, 1, 0), 1e-5)
				&& VehicleYawQuat(2).RotateVector(FVector(1, 0, 0)).Equals(FVector(-1, 0, 0), 1e-5)
				&& VehicleYawQuat(3).RotateVector(FVector(1, 0, 0)).Equals(FVector(0, -1, 0), 1e-5)
				&& VehicleYawQuat(0).Equals(FQuat::Identity, 1e-6);
			bool bFromQuat = true;
			for (int32 S = 0; S < 4; ++S)
			{
				bFromQuat = bFromQuat && YawStepsFromQuat(VehicleYawQuat(S)) == S;
			}
			// pitch/roll are ignored by the vehicle yaw extraction; yaw 85 deg rounds to 1, yaw 170 to 2, yaw -85 to 3
			bFromQuat = bFromQuat && YawStepsFromQuat(FRotator(0.0f, 85.0f, 0.0f).Quaternion()) == 1
				&& YawStepsFromQuat(FRotator(0.0f, 170.0f, 0.0f).Quaternion()) == 2
				&& YawStepsFromQuat(FRotator(0.0f, -85.0f, 0.0f).Quaternion()) == 3
				&& YawStepsFromQuat(FRotator(0.0f, 5.0f, 0.0f).Quaternion()) == 0;
			// addLocal rotation composition on top of a base: yaw +90 (UserRot) -> 1 step
			bFromQuat = bFromQuat && YawStepsFromQuat(AddLocalRotation(FQuat::Identity, 90.0f, 0.0f, 0.0f)) == 1
				&& YawStepsFromQuat(AddLocalRotation(FQuat::Identity, 0.0f, 90.0f, 0.0f)) == 0;
			Check(bSteps && bFromQuat, TEXT("Stage 5.6 vehicles yaw: NormalizeYawSteps/VehicleYawQuat (+90 about +Z maps +X to +Y), YawStepsFromQuat round-trips 0..3, rounds to the nearest quarter turn and ignores pitch/roll"));

			// 23b) default yaw from the pilot seat (0/90/180/270), incomplete seat ignored, no seat -> 0
			if (bHasSeat)
			{
				bool bDefault = VehicleDefaultYawSteps(FExoStructure()) == 0;
				for (int32 S = 0; S < 4; ++S)
				{
					FExoStructure SeatS;
					SeatS.GridKind = 0;
					FExoBlockInstance Seat;
					Seat.DefId = SeatId;
					Seat.Cell = FIntVector(0, 0, 2);
					Seat.LocalRot = VehicleYawQuat(S);
					Seat.Progress = 100;
					SeatS.Blocks.Add(Seat);
					bDefault = bDefault && VehicleDefaultYawSteps(SeatS) == S;
				}
				// first complete seat wins (scan order): incomplete seat yaw 180 before a complete seat yaw 270 -> 3
				{
					FExoStructure TwoSeats;
					TwoSeats.GridKind = 0;
					FExoBlockInstance Incomplete;
					Incomplete.DefId = SeatId;
					Incomplete.Cell = FIntVector(0, 0, 2);
					Incomplete.LocalRot = VehicleYawQuat(2);
					Incomplete.Progress = 50;
					TwoSeats.Blocks.Add(Incomplete);
					FExoBlockInstance Complete;
					Complete.DefId = SeatId;
					Complete.Cell = FIntVector(1, 0, 2);
					Complete.LocalRot = VehicleYawQuat(3);
					Complete.Progress = 100;
					TwoSeats.Blocks.Add(Complete);
					bDefault = bDefault && VehicleDefaultYawSteps(TwoSeats) == 3;
				}
				Check(bDefault, TEXT("Stage 5.6 vehicles yaw: VehicleDefaultYawSteps = pilot seat facing in quarter turns (seat yaw 0/90/180/270 -> 0/1/2/3), first complete seat wins, incomplete seats ignored, no seat -> 0"));
			}

			// 23c) centre-pivot transform: the cell box centre is a fixed point, identity reduces to the old min-corner transform
			{
				const FVector CellMin(100.0, 300.0, 50.0);
				const FVector SizeLocal(900.0, 200.0, 100.0); // 9x2x1 track on the big grid
				const FVector Centre = CellMin + SizeLocal * 0.5;
				bool bPivot = true;
				for (int32 S = 0; S < 4; ++S)
				{
					const FQuat Yaw = VehicleYawQuat(S);
					const FTransform Xf = PivotAboutCentre(CellMin, SizeLocal, Yaw);
					// mesh-space cell box centre (half size) maps to the cell-local footprint centre C
					bPivot = bPivot && Xf.TransformPosition(SizeLocal * 0.5).Equals(Centre, 1e-4)
						&& Xf.GetRotation().Equals(Yaw, 1e-5)
						&& Xf.GetScale3D().Equals(FVector::OneVector, 1e-6);
					// a base mesh point p (mesh-local, pivot at the min corner) maps to C + Yaw*(p - half)
					const FVector P(123.0, 45.0, 67.0);
					bPivot = bPivot && Xf.TransformPosition(P).Equals(Centre + Yaw.RotateVector(P - SizeLocal * 0.5), 1e-4);
				}
				const FTransform Id = PivotAboutCentre(CellMin, SizeLocal, FQuat::Identity);
				bPivot = bPivot && Id.GetLocation().Equals(CellMin, 1e-6) && Id.GetRotation().Equals(FQuat::Identity, 1e-6);
				// track sub-part helper: position/rotation rotated rigidly about the centre
				const FQuat Yaw90Q = VehicleYawQuat(1);
				const FQuat Spin(FVector(0, 1, 0), 0.3);
				const FVector BasePos = CellMin + FVector(500.0, 100.0, 30.0);
				const FTransform BaseXf(Spin, BasePos, FVector(1.0, 2.0, 1.0));
				const FTransform Mapped = TransformTrackPartAroundCentre(BaseXf, CellMin, SizeLocal, Yaw90Q);
				const FVector WantPos = Centre + Yaw90Q.RotateVector(BasePos - Centre);
				bPivot = bPivot && Mapped.GetLocation().Equals(WantPos, 1e-4)
					&& Mapped.GetRotation().Equals((Yaw90Q * Spin).GetNormalized(), 1e-5) && Mapped.GetScale3D().Equals(FVector(1.0, 2.0, 1.0), 1e-6);
				const FTransform MappedId = TransformTrackPartAroundCentre(BaseXf, CellMin, SizeLocal, FQuat::Identity);
				bPivot = bPivot && MappedId.GetLocation().Equals(BasePos, 1e-6) && MappedId.GetRotation().Equals(Spin, 1e-6);
				Check(bPivot, TEXT("Stage 5.6 vehicles yaw: PivotAboutCentre maps the cell box centre to itself for yaw 0/90/180/270, identity = old min-corner transform; TransformTrackPartAroundCentre rotates track sub-parts rigidly about the centre"));
			}

			// 23d) track roller contact points: along the block yaw axis around the cell centre
			{
				const FVector CellCentre(450.0, 100.0, 50.0);
				const FVector R0 = TrackRollerLocal(650.0, CellCentre, 0.0, 0.0, FQuat::Identity);
				const FVector R90 = TrackRollerLocal(650.0, CellCentre, 0.0, 0.0, VehicleYawQuat(1));
				const FVector R180 = TrackRollerLocal(650.0, CellCentre, 0.0, 0.0, VehicleYawQuat(2));
				const FVector R270 = TrackRollerLocal(650.0, CellCentre, 0.0, 0.0, VehicleYawQuat(3));
				const bool bOk = R0.Equals(FVector(650.0, 100.0, 0.0), 1e-4)
					&& R90.Equals(FVector(450.0, 300.0, 0.0), 1e-4)   // yaw 90: offset +200 along structure +Y
					&& R180.Equals(FVector(250.0, 100.0, 0.0), 1e-4)
					&& R270.Equals(FVector(450.0, -100.0, 0.0), 1e-4)
					&& TrackRollerLocal(450.0, CellCentre, 0.0, 0.0, VehicleYawQuat(1)).Equals(FVector(450.0, 100.0, 0.0), 1e-4);
				Check(bOk, TEXT("Stage 5.6 vehicles yaw: TrackRollerLocal - yaw 0 keeps (BaseX, centre.Y, minZ - RH); yaw 90/180/270 lay the track roller contacts along structure +/-Y (and -X) around the cell centre"));
			}

			// 23e) mount cell is independent of the vehicle yaw (cell depends on the aimed block only)
			{
				FIntVector C1 = FIntVector::ZeroValue, C2 = FIntVector::ZeroValue;
				const bool bMount = VehicleMountCell(FIntVector(10, 20, 30), FIntVector(1, 1, 1), FIntVector(9, 2, 1), C1)
					&& VehicleMountCell(FIntVector(10, 20, 30), FIntVector(1, 1, 1), FIntVector(9, 2, 1), C2) && C1 == C2 && C1 == FIntVector(6, 20, 29);
				Check(bMount, TEXT("Stage 5.6 vehicles yaw: VehicleMountCell is yaw-independent (the mount cell uses the unrotated base footprint and is derived from the aimed block only)"));
			}
		}

		// ---- 24) Stage 5.8: side mounting (wheel/track attached to a horizontal side face of the aimed block)
		{
			FIntVector C;
			const FIntVector Aim(10, 20, 30);
			const FIntVector Aim1(1, 1, 1);
			bool bFaces = VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), 0, +1, C) && C == FIntVector(11, 20, 30)   // +X face: wheel_1x1
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), 0, -1, C) && C == FIntVector(9, 20, 30)             // -X face
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), 1, +1, C) && C == FIntVector(10, 21, 30)            // +Y face
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), 1, -1, C) && C == FIntVector(10, 19, 30);           // -Y face
			// Stage 5.9 clearance: multi-cell wheels are centred on the aimed block (3x3 -> 1 cell lower, 5x5 -> 2 cells lower)
			const bool bWheels = VehicleSideMountCell(Aim, Aim1, FIntVector(3, 3, 3), 0, +1, C) && C == FIntVector(11, 19, 29)
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(3, 3, 3), 1, -1, C) && C == FIntVector(9, 17, 29)
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(5, 5, 5), 0, -1, C) && C == FIntVector(5, 18, 28)
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(12, 12, 12), 1, +1, C) && C == FIntVector(4, 21, 24); // small-grid wheel_3x3 (12^3), centre on the aimed block
			// tracks: one cell below the aimed block bottom (hull bottom sits on top of the belt); inner side face flush with the aimed face
			const bool bTracks = VehicleSideMountCell(Aim, Aim1, FIntVector(5, 1, 1), 1, +1, C) && C == FIntVector(8, 21, 29)
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(9, 2, 1), 0, -1, C) && C == FIntVector(1, 19, 29)
				&& VehicleSideMountCell(Aim, Aim1, FIntVector(16, 3, 1), 1, -1, C) && C == FIntVector(2, 17, 29);
			// flush check: for +X the vehicle min X equals the aimed block max X; for -Y the vehicle max Y equals the aimed block min Y
			const bool bFlush = (C.Y + 3) == Aim.Y;
			FIntVector CP = FIntVector::ZeroValue;
			const bool bFlush2 = VehicleSideMountCell(Aim, FIntVector(2, 3, 1), FIntVector(5, 1, 1), 0, +1, CP) && CP == FIntVector(12, 21, 29)
				&& VehicleSideMountCell(Aim, FIntVector(2, 3, 1), FIntVector(5, 1, 1), 1, +1, C) && C == FIntVector(8, 23, 29)
				&& (C.Y == Aim.Y + 3);
			// 3x3 wheel on a 1-cell block centred: 1 m hull clearance (wheel bottom = 150 - 150 = 0 local vs hull bottom 100)
			const bool bClearance = VehicleSideMountCell(FIntVector(10, 20, 31), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 0, +1, C)
				? ((C.Z * 100 + 150 - 150) <= (31 * 100 - 100)) : false;
			const bool bBad = !VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), 2, 1, C) && !VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), 0, 0, C)
				&& !VehicleSideMountCell(Aim, Aim1, FIntVector(0, 1, 1), 0, 1, C) && !VehicleSideMountCell(Aim, Aim1, FIntVector(1, 1, 1), -1, 1, C);
			Check(bFaces && bWheels && bTracks && bFlush && bFlush2 && bClearance && bBad,
				TEXT("Stage 5.9 vehicles: VehicleSideMountCell clearance rules - 1x1 wheels at the aimed block Z (11,20,30)/(9,20,30)/(10,21,30)/(10,19,30), 3x3/5x5 wheels vertically centred on the aimed block (Z 29 / 28, 12^3 small-grid wheel Z 24), tracks 1x5/2x9/3x16 one cell below the aimed block bottom (Z 29) with the inner side face flush with the aimed face, invalid axis/sign/size rejected"));

			// face derivation from aim: hit normal -> face hit; top hit -> side facing the player; vertical aim -> deterministic +X fallback; structure rotation respected
			int32 FA = -1, FS = 0;
			const FQuat Rot90(FVector::UpVector, HALF_PI);
			const bool bAim = VehicleSideMountFromAim(FQuat::Identity, FVector(1, 0, 0), FVector(-1, 0, 0), Aim, Aim1, FIntVector(1, 1, 1), C, FA, FS)
					&& FA == 0 && FS == -1 && C == FIntVector(9, 20, 30)
				&& VehicleSideMountFromAim(FQuat::Identity, FVector(0, 1, 0), FVector(0, 1, 0), Aim, Aim1, FIntVector(1, 1, 1), C, FA, FS)
					&& FA == 1 && FS == 1 && C == FIntVector(10, 21, 30)
				&& VehicleSideMountFromAim(FQuat::Identity, FVector(0.7, 0.7, -0.2), FVector(0, 0, 1), Aim, Aim1, FIntVector(1, 1, 1), C, FA, FS)
					&& FA == 0 && FS == -1 && C == FIntVector(9, 20, 30) // top hit, aiming +X/+Y -> face toward the player (-X)
				&& VehicleSideMountFromAim(FQuat::Identity, FVector(0.0, 1.0, -1.0), FVector::ZeroVector, Aim, Aim1, FIntVector(1, 1, 1), C, FA, FS)
					&& FA == 1 && FS == -1 && C == FIntVector(10, 19, 30)
				&& VehicleSideMountFromAim(FQuat::Identity, FVector(0, 0, -1), FVector::ZeroVector, Aim, Aim1, FIntVector(1, 1, 1), C, FA, FS)
					&& FA == 0 && FS == 1 && C == FIntVector(11, 20, 30) // vertical aim fallback
				&& VehicleSideMountFromAim(Rot90, FVector(0, 1, 0), FVector(0, 1, 0), Aim, Aim1, FIntVector(1, 1, 1), C, FA, FS)
					&& FA == 0 && FS == 1 && C == FIntVector(11, 20, 30); // world +Y normal = local +X after 90 deg structure yaw
			Check(bAim, TEXT("Stage 5.8 vehicles: VehicleSideMountFromAim - horizontal hit normal selects that face, top hit derives the face toward the player from the horizontal aim direction, fully vertical aim falls back to +X, structure rotation transforms the normal to local axes"));

			// ---- 25) Stage 5.9.4: yaw-aware side mounting (rotated footprint flush against the aimed face, no lateral gap)
			{
				const FIntVector AimBig(10, 20, 30);
				struct FYawCase { FIntVector Size; };
				const FYawCase Cases[] = { { FIntVector(1, 1, 1) }, { FIntVector(3, 3, 3) }, { FIntVector(5, 5, 5) }, { FIntVector(5, 1, 1) }, { FIntVector(9, 2, 1) }, { FIntVector(16, 3, 1) } };
				bool bOk = true;
				int32 Tested = 0;
				for (const FYawCase& Cs : Cases)
				{
					for (int32 Yaw = 0; Yaw < 4; ++Yaw)
					{
						for (int32 Axis = 0; Axis < 2; ++Axis)
						{
							for (int32 Sign = -1; Sign <= 1; Sign += 2)
							{
								FIntVector Cell = FIntVector::ZeroValue;
								if (!VehicleSideMountCellYawed(AimBig, Aim1, Cs.Size, Yaw, Axis, Sign, Cell))
								{
									bOk = false;
									continue;
								}
								// The real occupied footprint (MakeBlockFootprint with the same LocalRot / centre pivot the server uses)
								// must equal the side-mount geometry of the ROTATED size: flush (0 cells gap) and centred on the face.
								const ExoStructureOps::FExoBlockFootprint Fp = ExoStructureOps::MakeBlockFootprint(Cell, Cs.Size, VehicleYawQuat(Yaw), true);
								const FIntVector Rot = (Yaw % 2 == 0) ? Cs.Size : FIntVector(Cs.Size.Y, Cs.Size.X, Cs.Size.Z);
								FIntVector Exp = FIntVector::ZeroValue;
								bOk &= VehicleSideMountCell(AimBig, Aim1, Rot, Axis, Sign, Exp) && Fp.MinCell == Exp && Fp.SizeCells == Rot;
								const bool bCube = (Rot.X == Rot.Y && Rot.Y == Rot.Z);
								const int32 ExpZ = AimBig.Z + (bCube ? FMath::FloorToInt(static_cast<float>(1 - Rot.Z) * 0.5f) : -Rot.Z);
								bOk &= Fp.MinCell.Z == ExpZ;
								if (Axis == 0)
								{
									bOk &= (Sign > 0) ? (Fp.MinCell.X == AimBig.X + 1) : (Fp.MinCell.X + Fp.SizeCells.X == AimBig.X);
									bOk &= Fp.MinCell.Y == Exp.Y;
								}
								else
								{
									bOk &= (Sign > 0) ? (Fp.MinCell.Y == AimBig.Y + 1) : (Fp.MinCell.Y + Fp.SizeCells.Y == AimBig.Y);
									bOk &= Fp.MinCell.X == Exp.X;
								}
								++Tested;
							}
						}
					}
				}
				// wheels are cubes: yaw never moves the mounted cell
				FIntVector CW0, CW1, CW2, CW3;
				const bool bWheelYaw = VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(1, 1, 1), 0, 0, 1, CW0) && VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(1, 1, 1), 1, 0, 1, CW1)
					&& VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(1, 1, 1), 2, 0, 1, CW2) && VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(1, 1, 1), 3, 0, 1, CW3)
					&& CW0 == CW1 && CW1 == CW2 && CW2 == CW3 && CW0 == FIntVector(11, 20, 30);
				// 1x5 track yawed 90 deg on the +X face: belt runs along Y, flush at X = 11 (cell (9,20,29), footprint min (11,18,29), size (1,5,1))
				FIntVector CT = FIntVector::ZeroValue;
				const bool bTrackFlush = VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(5, 1, 1), 1, 0, +1, CT) && CT == FIntVector(9, 20, 29)
					&& ExoStructureOps::MakeBlockFootprint(CT, FIntVector(5, 1, 1), VehicleYawQuat(1), true).MinCell == FIntVector(11, 18, 29);
				// 1x5 track yawed 90 deg on the -Y face: footprint (10,15,29) size (1,5,1) -> max Y = 20 == aimed Y, centred in X
				int32 YawFA = 0, YawFS = 0;
				FIntVector CY = FIntVector::ZeroValue;
				const bool bFromAimYaw = VehicleSideMountFromAimYawed(FQuat::Identity, FVector(0, -1, 0), FVector(0, -1, 0), AimBig, Aim1, FIntVector(5, 1, 1), 1, CY, YawFA, YawFS)
					&& YawFA == 1 && YawFS == -1 && CY == FIntVector(8, 17, 29)
					&& ExoStructureOps::MakeBlockFootprint(CY, FIntVector(5, 1, 1), VehicleYawQuat(1), true).MinCell == FIntVector(10, 15, 29);
				// legacy unrotated helper unchanged: 1x5 track yaw 0 on -Y face -> cell (8,19,29)
				FIntVector CL = FIntVector::ZeroValue;
				const bool bLegacy = VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(5, 1, 1), 0, 1, -1, CL) && CL == FIntVector(8, 19, 29);
				const bool bBadYaw = !VehicleSideMountCellYawed(AimBig, Aim1, FIntVector(5, 1, 1), 1, 2, 1, CT);
				Check(bOk && Tested == 96 && bWheelYaw && bTrackFlush && bFromAimYaw && bLegacy && bBadYaw,
					TEXT("Stage 5.9.4 vehicles: yaw-aware side mount (VehicleSideMountCellYawed / FromAimYawed) - 6 part sizes x 4 yaws x 4 faces (96 cases): MakeBlockFootprint(cell, base, yaw, centre) equals the side-mount geometry of the rotated size, flush against the aimed face (0 gap), centred, tracks one cell below / wheels centred; wheels ignore yaw; 1x5 track yaw 90 on +X -> cell (9,20,29) footprint (11,18,29) size (1,5,1); on -Y -> cell (8,17,29) footprint (10,15,29); invalid axis rejected"));
			}
		}
	}
}
