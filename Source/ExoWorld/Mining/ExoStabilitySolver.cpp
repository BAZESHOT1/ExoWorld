#include "Mining/ExoStabilitySolver.h"
#include "Geology/ExoMaterialRegistry.h"

/**
 * Local, deterministic stability model. See Docs/PHYSICS.md for the full description.
 *
 * The solver samples a single world-aligned lattice of 75 cm cells around the dig centre,
 * then runs two independent checks:
 *
 *  A) Detachment: 6-connected flood fill of solid cells. A solid component that does not touch the
 *     lattice boundary is a detached block; it is carved by 1..3 collapse spheres and reported as
 *     physical fragment hints.
 *
 *  B) Roof span: the first solid cell straight above the dig centre selects the roof material (no
 *     solid in that column means open sky -> no roof collapse). Air cells that have solid material
 *     above them are "roofed"; a 4-neighbour flood fill of the roofed air around the dig on four
 *     horizontal layers gives the cavity footprint, roof axis and centroid. The final span is
 *     marched in ~2.3 cm steps along the span axis (perpendicular to a horizontal tunnel axis, or
 *     the wider footprint axis for vertical digs) through the dig centre out to the cavity walls.
 *     If the span exceeds the roof material's SupportSpanMeters (with a small deterministic
 *     early-failure chance above 85 %), 1..3 spheres inside the solid roof above the cavity are
 *     carved as a roof fall; their centres never go below the dig centre.
 *
 * Everything is a pure function of (World, DigOp, InstabilityRadiusCells, bEnableCollapses, EvalSeed).
 */

namespace
{
	constexpr float GCellSizeCm = 75.0f;
	constexpr int32 GMinRadiusCells = 3;
	constexpr int32 GMaxRadiusCells = 7;
	constexpr int32 GMaxN = GMaxRadiusCells * 2 + 1;      // 15
	constexpr int32 GMaxCells = GMaxN * GMaxN * GMaxN;    // 3375

	constexpr int32 GMaxCollapseOps = 12;
	constexpr int32 GMaxDetachedComponents = 6;
	constexpr int32 GMaxDetachedHints = 18;
	constexpr int32 GMaxDetachedHintsPerComponent = 5;
	constexpr int32 GMaxRoofHints = 10;

	/** Detached components larger than this fraction of the lattice are rejected as "almost everything". */
	constexpr float GMaxDetachedFraction = 0.60f;

	/** Step of the fine centre-line span march (~2.3 cm) so span accuracy is about +/-1 cm per side. */
	constexpr float GSpanMarchStepCm = GCellSizeCm / 32.0f;

	/** Chance per evaluation that a roof already loaded to 85% of its span gives way early. */
	constexpr float GEarlyRoofFailureChance = 0.05f;

	FORCEINLINE uint32 ExoHashMix(uint32 X)
	{
		X ^= X >> 16;
		X *= 0x7FEB352Du;
		X ^= X >> 15;
		X *= 0x846CA68Bu;
		X ^= X >> 16;
		return X;
	}

	FORCEINLINE uint32 ExoHashCombine(uint32 A, uint32 B)
	{
		return ExoHashMix(A ^ (B + 0x9E3779B9u + (A << 6) + (A >> 2)));
	}

	FORCEINLINE float ExoHashUnit(uint32 H)
	{
		return static_cast<float>(H & 0x00FFFFFFu) * (1.0f / 16777216.0f);
	}

	FORCEINLINE float ExoHashRange(uint32 H, float Min, float Max)
	{
		return Min + (Max - Min) * ExoHashUnit(H);
	}

	FORCEINLINE bool IsRenderableMaterial(EExoMaterial M)
	{
		return M != EExoMaterial::Air && M != EExoMaterial::Count;
	}

	/** Reads the support span of a material with a sane fallback if the registry entry is broken. */
	float GetSupportSpanMeters(EExoMaterial Material)
	{
		const float Raw = FExoMaterialRegistry::Get(Material).Physical.SupportSpanMeters;
		if (!FMath::IsFinite(Raw) || Raw <= 0.0f)
		{
			return 4.5f;
		}
		return FMath::Clamp(Raw, 0.3f, 60.0f);
	}
}

FExoStabilityResult FExoStabilitySolver::Evaluate(
	const IExoVoxelWorldQuery& World,
	const FExoDigOp& DigOp,
	int32 InstabilityRadiusCells,
	bool bEnableCollapses,
	uint32 EvalSeed)
{
	FExoStabilityResult Result;

	const FVector Center = DigOp.Center;
	Result.FocusCm = Center;
	if (!FMath::IsFinite(Center.X) || !FMath::IsFinite(Center.Y) || !FMath::IsFinite(Center.Z))
	{
		return Result;
	}

	const uint32 CenterHash = ExoHashCombine(
		ExoHashCombine(
			ExoHashCombine(ExoHashCombine(EvalSeed, static_cast<uint32>(FMath::RoundToInt(Center.X))), static_cast<uint32>(FMath::RoundToInt(Center.Y))),
			static_cast<uint32>(FMath::RoundToInt(Center.Z))),
		0x45786157u);

	const int32 R = FMath::Clamp(FMath::Max(GMinRadiusCells, InstabilityRadiusCells), GMinRadiusCells, GMaxRadiusCells);
	const int32 N = 2 * R + 1;
	const int32 Cells = N * N * N;
	const int32 CenterIdx = R;

	// World-aligned lattice: cell centres sit at (k + 0.5) * 75 cm. The region centre cell is the one
	// whose centre is nearest to the dig centre (within 37.5 cm).
	const double Step = static_cast<double>(GCellSizeCm);
	const double BaseX = (FMath::FloorToDouble(Center.X / Step) + 0.5) * Step;
	const double BaseY = (FMath::FloorToDouble(Center.Y / Step) + 0.5) * Step;
	const double BaseZ = (FMath::FloorToDouble(Center.Z / Step) + 0.5) * Step;
	const FVector Origin(BaseX - R * Step, BaseY - R * Step, BaseZ - R * Step);

	// Stack storage (~20 KB) keeps the solver allocation-free and cache friendly.
	uint8 Solid[GMaxCells];
	uint8 CellMat[GMaxCells];
	uint8 Visited[GMaxCells];
	int8 ColumnTop[GMaxN * GMaxN];
	int16 Queue[GMaxCells];
	int16 BestAirCells[GMaxN * GMaxN];
	uint8 CanVisit[GMaxN * GMaxN];
	uint8 LayerVisited[GMaxN * GMaxN];
	int16 LayerQueue[GMaxN * GMaxN];

	FMemory::Memzero(Solid, sizeof(Solid));
	FMemory::Memzero(CellMat, sizeof(CellMat));
	FMemory::Memzero(Visited, sizeof(Visited));
	FMemory::Memset(ColumnTop, 0xFF, sizeof(ColumnTop));

	auto Index3 = [N](int32 X, int32 Y, int32 Z) -> int32
	{
		return (X * N + Y) * N + Z;
	};
	auto CellWorld = [&Origin, Step](int32 X, int32 Y, int32 Z) -> FVector
	{
		return FVector(Origin.X + X * Step, Origin.Y + Y * Step, Origin.Z + Z * Step);
	};
	auto CellX = [N, N2 = N * N](int32 Idx) -> int32 { return Idx / N2; };
	auto CellY = [N](int32 Idx) -> int32 { return (Idx / N) % N; };
	auto CellZ = [N](int32 Idx) -> int32 { return Idx % N; };

	// ---------------------------------------------------------------------------------------------
	// Lattice sampling.
	// ---------------------------------------------------------------------------------------------
	for (int32 X = 0; X < N; ++X)
	{
		for (int32 Y = 0; Y < N; ++Y)
		{
			for (int32 Z = 0; Z < N; ++Z)
			{
				const FVector P = CellWorld(X, Y, Z);
				if (!World.IsSolidAtCm(P))
				{
					continue;
				}
				const int32 I = Index3(X, Y, Z);
				EExoMaterial M = World.GetMaterialAtCm(P);
				if (!IsRenderableMaterial(M))
				{
					// A solid cell with an unknown material: treat it as stone so physics stays sane.
					M = EExoMaterial::Stone;
				}
				Solid[I] = 1;
				CellMat[I] = static_cast<uint8>(M);
				ColumnTop[X * N + Y] = static_cast<int8>(Z); // Z ascends, so this ends as the highest solid cell.
			}
		}
	}

	// ---------------------------------------------------------------------------------------------
	// Roof identification: first solid cell directly above the dig centre.
	// ---------------------------------------------------------------------------------------------
	int32 RoofZ = -1;
	for (int32 Z = CenterIdx; Z < N; ++Z)
	{
		if (Solid[Index3(CenterIdx, CenterIdx, Z)] != 0)
		{
			RoofZ = Z;
			break;
		}
	}

	const bool bHasRoof = RoofZ >= 0;
	EExoMaterial RoofMaterial = EExoMaterial::Stone;
	float ThresholdMeters = 4.5f;
	if (bHasRoof)
	{
		RoofMaterial = static_cast<EExoMaterial>(CellMat[Index3(CenterIdx, CenterIdx, RoofZ)]);
		if (!IsRenderableMaterial(RoofMaterial))
		{
			RoofMaterial = EExoMaterial::Stone;
		}
		ThresholdMeters = GetSupportSpanMeters(RoofMaterial);
	}
	else
	{
		// Open sky above the dig: no roof span to exceed, report stone's span as neutral HUD reference.
		ThresholdMeters = GetSupportSpanMeters(EExoMaterial::Stone);
	}
	Result.ThresholdMeters = ThresholdMeters;

	// ---------------------------------------------------------------------------------------------
	// A) Detached solid components (connectivity).
	// ---------------------------------------------------------------------------------------------
	int32 DetachedCellsTotal = 0;

	if (bEnableCollapses)
	{
		FMemory::Memzero(Visited, sizeof(Visited));
		const int32 MaxDetachedCells = static_cast<int32>(Cells * GMaxDetachedFraction);
		int32 ComponentsHandled = 0;

		for (int32 SeedIdx = 0; SeedIdx < Cells; ++SeedIdx)
		{
			if (Solid[SeedIdx] == 0 || Visited[SeedIdx] != 0)
			{
				continue;
			}

			int32 Head = 0;
			int32 Tail = 0;
			Queue[Tail++] = static_cast<int16>(SeedIdx);
			Visited[SeedIdx] = 1;
			bool bTouchesBoundary = false;

			while (Head < Tail)
			{
				const int32 Cur = Queue[Head++];
				const int32 CX = CellX(Cur);
				const int32 CY = CellY(Cur);
				const int32 CZ = CellZ(Cur);
				if (CX == 0 || CY == 0 || CZ == 0 || CX == N - 1 || CY == N - 1 || CZ == N - 1)
				{
					bTouchesBoundary = true;
				}

				auto TryPush = [&](int32 Ni)
				{
					if (Solid[Ni] != 0 && Visited[Ni] == 0)
					{
						Visited[Ni] = 1;
						Queue[Tail++] = static_cast<int16>(Ni);
					}
				};

				if (CX > 0) { TryPush(Cur - N * N); }
				if (CX < N - 1) { TryPush(Cur + N * N); }
				if (CY > 0) { TryPush(Cur - N); }
				if (CY < N - 1) { TryPush(Cur + N); }
				if (CZ > 0) { TryPush(Cur - 1); }
				if (CZ < N - 1) { TryPush(Cur + 1); }
			}

			if (bTouchesBoundary)
			{
				continue;
			}
			const int32 Count = Tail;
			if (Count < 2 || Count > MaxDetachedCells)
			{
				continue;
			}

			DetachedCellsTotal += Count;

			if (ComponentsHandled >= GMaxDetachedComponents || Result.CollapseOps.Num() >= GMaxCollapseOps)
			{
				continue;
			}

			// --- Component centroid (cell index space). ---
			float AvgX = 0.0f;
			float AvgY = 0.0f;
			float AvgZ = 0.0f;
			for (int32 i = 0; i < Count; ++i)
			{
				const int32 C = Queue[i];
				AvgX += static_cast<float>(CellX(C));
				AvgY += static_cast<float>(CellY(C));
				AvgZ += static_cast<float>(CellZ(C));
			}
			const float InvCount = 1.0f / static_cast<float>(Count);
			AvgX *= InvCount;
			AvgY *= InvCount;
			AvgZ *= InvCount;

			auto Dist2Cells = [&](int32 A, int32 B) -> float
			{
				const float DX = static_cast<float>(CellX(A) - CellX(B));
				const float DY = static_cast<float>(CellY(A) - CellY(B));
				const float DZ = static_cast<float>(CellZ(A) - CellZ(B));
				return DX * DX + DY * DY + DZ * DZ;
			};

			// --- Deterministic k-means style clustering: 1..3 clusters via farthest-point seeding. ---
			const int32 K = (Count <= 6) ? 1 : (Count <= 14 ? 2 : 3);
			int32 SeedCell[3] = { Queue[0], Queue[0], Queue[0] };
			{
				float BestD = -1.0f;
				for (int32 i = 0; i < Count; ++i)
				{
					const int32 C = Queue[i];
					const float DX = static_cast<float>(CellX(C)) - AvgX;
					const float DY = static_cast<float>(CellY(C)) - AvgY;
					const float DZ = static_cast<float>(CellZ(C)) - AvgZ;
					const float D = DX * DX + DY * DY + DZ * DZ;
					if (D > BestD)
					{
						BestD = D;
						SeedCell[0] = C;
					}
				}
				if (K >= 2)
				{
					BestD = -1.0f;
					for (int32 i = 0; i < Count; ++i)
					{
						const float D = Dist2Cells(Queue[i], SeedCell[0]);
						if (D > BestD)
						{
							BestD = D;
							SeedCell[1] = Queue[i];
						}
					}
				}
				if (K >= 3)
				{
					BestD = -1.0f;
					for (int32 i = 0; i < Count; ++i)
					{
						const int32 C = Queue[i];
						const float D = FMath::Min(Dist2Cells(C, SeedCell[0]), Dist2Cells(C, SeedCell[1]));
						if (D > BestD)
						{
							BestD = D;
							SeedCell[2] = C;
						}
					}
				}
			}

			auto NearestCluster = [&](int32 C) -> int32
			{
				int32 Best = 0;
				float BestD = TNumericLimits<float>::Max();
				for (int32 s = 0; s < K; ++s)
				{
					const float D = Dist2Cells(C, SeedCell[s]);
					if (D < BestD)
					{
						BestD = D;
						Best = s;
					}
				}
				return Best;
			};

			int32 ClusterCount[3] = { 0, 0, 0 };
			float ClusterSumX[3] = { 0.0f, 0.0f, 0.0f };
			float ClusterSumY[3] = { 0.0f, 0.0f, 0.0f };
			float ClusterSumZ[3] = { 0.0f, 0.0f, 0.0f };
			for (int32 i = 0; i < Count; ++i)
			{
				const int32 C = Queue[i];
				const int32 S = NearestCluster(C);
				++ClusterCount[S];
				ClusterSumX[S] += static_cast<float>(CellX(C));
				ClusterSumY[S] += static_cast<float>(CellY(C));
				ClusterSumZ[S] += static_cast<float>(CellZ(C));
			}

			float ClusterCX[3] = { 0.0f, 0.0f, 0.0f };
			float ClusterCY[3] = { 0.0f, 0.0f, 0.0f };
			float ClusterCZ[3] = { 0.0f, 0.0f, 0.0f };
			for (int32 s = 0; s < K; ++s)
			{
				if (ClusterCount[s] > 0)
				{
					const float Inv = 1.0f / static_cast<float>(ClusterCount[s]);
					ClusterCX[s] = ClusterSumX[s] * Inv;
					ClusterCY[s] = ClusterSumY[s] * Inv;
					ClusterCZ[s] = ClusterSumZ[s] * Inv;
				}
			}

			float ClusterMaxD2[3] = { 0.0f, 0.0f, 0.0f };
			for (int32 i = 0; i < Count; ++i)
			{
				const int32 C = Queue[i];
				const int32 S = NearestCluster(C);
				const float DX = static_cast<float>(CellX(C)) - ClusterCX[S];
				const float DY = static_cast<float>(CellY(C)) - ClusterCY[S];
				const float DZ = static_cast<float>(CellZ(C)) - ClusterCZ[S];
				ClusterMaxD2[S] = FMath::Max(ClusterMaxD2[S], DX * DX + DY * DY + DZ * DZ);
			}

			// --- Collapse ops: one sphere per non-empty cluster, sized to swallow its cells. ---
			for (int32 s = 0; s < K && Result.CollapseOps.Num() < GMaxCollapseOps; ++s)
			{
				if (ClusterCount[s] <= 0)
				{
					continue;
				}
				const FVector ClusterCenterWorld(
					Origin.X + ClusterCX[s] * Step,
					Origin.Y + ClusterCY[s] * Step,
					Origin.Z + ClusterCZ[s] * Step);
				const float MaxDistCm = FMath::Sqrt(ClusterMaxD2[s]) * GCellSizeCm;
				const float OpRadius = FMath::Clamp(MaxDistCm + 0.7f * GCellSizeCm, 0.85f * GCellSizeCm, 1.9f * GCellSizeCm);

				FExoDigOp Op;
				Op.Center = FVector_NetQuantize(ClusterCenterWorld);
				Op.Axis = FVector_NetQuantizeNormal(FVector(0.0, 0.0, -1.0));
				Op.RadiusCm = OpRadius;
				Op.LengthCm = 0.0f;
				Op.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
				Op.Seed = static_cast<uint8>(ExoHashCombine(ExoHashCombine(EvalSeed, static_cast<uint32>(ComponentsHandled) * 131u + 7u), static_cast<uint32>(s)) & 0xFFu);
				Op.Sequence = 0;
				Op.bCollapse = true;
				Result.CollapseOps.Add(Op);
			}

			// --- Fragment hints: evenly spaced representative cells of the component. ---
			const int32 NumHints = FMath::Min(Count, GMaxDetachedHintsPerComponent);
			for (int32 h = 0; h < NumHints && Result.Fragments.Num() < GMaxDetachedHints; ++h)
			{
				const int32 j = FMath::Clamp((h * Count) / NumHints, 0, Count - 1);
				const int32 C = Queue[j];
				const uint32 HHash = ExoHashCombine(ExoHashCombine(EvalSeed, 0x44657461u), static_cast<uint32>(C * 17 + h));
				const float JX = ExoHashRange(HHash, -0.18f, 0.18f);
				const float JY = ExoHashRange(HHash ^ 0x7F4A7C15u, -0.18f, 0.18f);
				const float JZ = ExoHashRange(HHash ^ 0x2C1B3C6Du, -0.18f, 0.18f);
				EExoMaterial Mat = static_cast<EExoMaterial>(CellMat[C]);
				if (!IsRenderableMaterial(Mat))
				{
					Mat = EExoMaterial::Stone;
				}

				FExoCollapseFragmentHint Hint;
				Hint.LocationCm = FVector(
					Origin.X + (CellX(C) + JX) * Step,
					Origin.Y + (CellY(C) + JY) * Step,
					Origin.Z + (CellZ(C) + JZ) * Step);
				Hint.Material = Mat;
				Hint.Scale = ExoHashRange(HHash ^ 0x5BD1E995u, 0.70f, 1.35f);
				Result.Fragments.Add(Hint);
			}

			++ComponentsHandled;
		}
	}

	Result.DetachedCells = DetachedCellsTotal;

	// ---------------------------------------------------------------------------------------------
	// B) Roof span measurement (always computed so HUD / debug views get SpanMeters + ThresholdMeters).
	// ---------------------------------------------------------------------------------------------
	bool bPerpSpan = false;
	FVector PerpDir(1.0, 0.0, 0.0);
	FVector TunnelDir(0.0, 1.0, 0.0);
	{
		const FVector& A = DigOp.Axis;
		const bool bAxisFinite = FMath::IsFinite(A.X) && FMath::IsFinite(A.Y) && FMath::IsFinite(A.Z);
		if (bAxisFinite)
		{
			const double HX = A.X;
			const double HY = A.Y;
			if (HX * HX + HY * HY >= 0.35 * 0.35)
			{
				const double Len = FMath::Sqrt(HX * HX + HY * HY);
				TunnelDir = FVector(HX / Len, HY / Len, 0.0);
				PerpDir = FVector(-HY / Len, HX / Len, 0.0);
				bPerpSpan = true;
			}
		}
	}

	float BestSpanCm = 0.0f;
	int32 BestLayerAirCount = 0;
	int32 BestLayerZ = -1;
	FVector BestSpanDir(1.0, 0.0, 0.0);
	FVector BestLongDir(0.0, 1.0, 0.0);
	FVector BestCentroidRel(0.0, 0.0, 0.0); // relative to (BaseX, BaseY) horizontally
	float BestCentroidL = 0.0f;
	float BestMinL = 0.0f;
	float BestMaxL = 0.0f;

	const int32 LayerCandidates[4] = { CenterIdx - 1, CenterIdx, CenterIdx + 1, CenterIdx + 2 };
	for (int32 LayerI = 0; LayerI < 4; ++LayerI)
	{
		const int32 LZ = LayerCandidates[LayerI];
		if (LZ < 1 || LZ > N - 2)
		{
			continue;
		}

		// Air cells that have solid terrain somewhere above them (columns open to the sky are not a roof).
		bool bAnyVisit = false;
		for (int32 X = 0; X < N; ++X)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				const int32 Col = X * N + Y;
				const bool bAir = Solid[Index3(X, Y, LZ)] == 0;
				const bool bRoofed = ColumnTop[Col] > LZ;
				const uint8 bCan = (bAir && bRoofed) ? 1 : 0;
				CanVisit[Col] = bCan;
				bAnyVisit = bAnyVisit || (bCan != 0);
			}
		}
		if (!bAnyVisit)
		{
			continue;
		}

		// 4-connected flood fill of the roofed air region from the cell nearest to the dig centre.
		int32 Start = -1;
		int32 BestStartD2 = TNumericLimits<int32>::Max();
		for (int32 X = 0; X < N; ++X)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				const int32 Col = X * N + Y;
				if (CanVisit[Col] == 0)
				{
					continue;
				}
				const int32 DX = X - CenterIdx;
				const int32 DY = Y - CenterIdx;
				const int32 D2 = DX * DX + DY * DY;
				if (D2 < BestStartD2)
				{
					BestStartD2 = D2;
					Start = Col;
				}
			}
		}
		if (Start < 0)
		{
			continue;
		}

		FMemory::Memzero(LayerVisited, sizeof(LayerVisited));
		int32 Head = 0;
		int32 Tail = 0;
		LayerQueue[Tail++] = static_cast<int16>(Start);
		LayerVisited[Start] = 1;
		int32 MinX = N;
		int32 MaxX = -1;
		int32 MinY = N;
		int32 MaxY = -1;
		while (Head < Tail)
		{
			const int32 Cur = LayerQueue[Head++];
			const int32 CX = Cur / N;
			const int32 CY = Cur - CX * N;
			MinX = FMath::Min(MinX, CX);
			MaxX = FMath::Max(MaxX, CX);
			MinY = FMath::Min(MinY, CY);
			MaxY = FMath::Max(MaxY, CY);

			auto TryPushLayer = [&](int32 Ni)
			{
				if (CanVisit[Ni] != 0 && LayerVisited[Ni] == 0)
				{
					LayerVisited[Ni] = 1;
					LayerQueue[Tail++] = static_cast<int16>(Ni);
				}
			};
			if (CX > 0) { TryPushLayer(Cur - N); }
			if (CX < N - 1) { TryPushLayer(Cur + N); }
			if (CY > 0) { TryPushLayer(Cur - 1); }
			if (CY < N - 1) { TryPushLayer(Cur + 1); }
		}

		// Roof span direction: across a horizontal tunnel, otherwise the footprint's wider axis.
		const int32 ExtentX = MaxX - MinX + 1;
		const int32 ExtentY = MaxY - MinY + 1;
		FVector SpanDir;
		FVector LongDir;
		if (bPerpSpan)
		{
			SpanDir = PerpDir;
			LongDir = TunnelDir;
		}
		else if (ExtentX >= ExtentY)
		{
			SpanDir = FVector(1.0, 0.0, 0.0);
			LongDir = FVector(0.0, 1.0, 0.0);
		}
		else
		{
			SpanDir = FVector(0.0, 1.0, 0.0);
			LongDir = FVector(1.0, 0.0, 0.0);
		}

		float MinS = TNumericLimits<float>::Max();
		float MaxS = -TNumericLimits<float>::Max();
		float MinL = TNumericLimits<float>::Max();
		float MaxL = -TNumericLimits<float>::Max();
		double SumL = 0.0;
		double SumRelX = 0.0;
		double SumRelY = 0.0;
		for (int32 X = 0; X < N; ++X)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				if (LayerVisited[X * N + Y] == 0)
				{
					continue;
				}
				const double RelX = (X - CenterIdx) * Step;
				const double RelY = (Y - CenterIdx) * Step;
				const float S = static_cast<float>(RelX * SpanDir.X + RelY * SpanDir.Y);
				const float L = static_cast<float>(RelX * LongDir.X + RelY * LongDir.Y);
				MinS = FMath::Min(MinS, S);
				MaxS = FMath::Max(MaxS, S);
				MinL = FMath::Min(MinL, L);
				MaxL = FMath::Max(MaxL, L);
				SumL += L;
				SumRelX += RelX;
				SumRelY += RelY;
			}
		}

		const float CentroidL = static_cast<float>(SumL / Tail);

		// Cell centres alone quantise the cavity width to 75 cm steps (a 164 cm tunnel and a 270 cm
		// wide bore can both land on 3 cells). March outward from the extreme air cells along the
		// span axis in 1/8-cell steps to locate the real air/solid boundary. Bounded to 1.25 cells.
		const float MarchStep = GCellSizeCm * 0.125f;
		const int32 MaxMarchSteps = 10;
		auto MarchOutward = [&](int32 Col, const FVector& Dir) -> float
		{
			if (Col < 0)
			{
				return 0.0f;
			}
			const FVector StartP = CellWorld(Col / N, Col % N, LZ);
			float LastAir = 0.0f;
			for (int32 m = 1; m <= MaxMarchSteps; ++m)
			{
				const float T = static_cast<float>(m) * MarchStep;
				if (World.IsSolidAtCm(StartP + Dir * T))
				{
					return LastAir + 0.5f * (T - LastAir);
				}
				LastAir = T;
			}
			return LastAir;
		};
		int32 PosCol = -1;
		int32 NegCol = -1;
		float PosBestDelta = TNumericLimits<float>::Max();
		float NegBestDelta = TNumericLimits<float>::Max();
		for (int32 X = 0; X < N; ++X)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				const int32 Col = X * N + Y;
				if (LayerVisited[Col] == 0)
				{
					continue;
				}
				const double RelX = (X - CenterIdx) * Step;
				const double RelY = (Y - CenterIdx) * Step;
				const float S = static_cast<float>(RelX * SpanDir.X + RelY * SpanDir.Y);
				const float L = static_cast<float>(RelX * LongDir.X + RelY * LongDir.Y);
				const float DeltaCentroidL = FMath::Abs(L - CentroidL);
				if (S >= MaxS - 0.01f && DeltaCentroidL < PosBestDelta)
				{
					PosBestDelta = DeltaCentroidL;
					PosCol = Col;
				}
				if (S <= MinS + 0.01f && DeltaCentroidL < NegBestDelta)
				{
					NegBestDelta = DeltaCentroidL;
					NegCol = Col;
				}
			}
		}
		const float PosExtend = MarchOutward(PosCol, SpanDir);
		const float NegExtend = MarchOutward(NegCol, -SpanDir);
		const float SpanCm = (MaxS - MinS) + PosExtend + NegExtend;

		if (SpanCm > BestSpanCm + 0.01f)
		{
			BestSpanCm = SpanCm;
			BestLayerZ = LZ;
			BestLayerAirCount = Tail;
			BestSpanDir = SpanDir;
			BestLongDir = LongDir;
			BestCentroidRel = FVector(SumRelX / Tail, SumRelY / Tail, 0.0);
			BestCentroidL = CentroidL;
			BestMinL = MinL;
			BestMaxL = MaxL;
			for (int32 i = 0; i < Tail; ++i)
			{
				BestAirCells[i] = LayerQueue[i];
			}
		}
	}

	// Final roof span: march along the span axis straight through the dig centre in ~2.3 cm steps
	// until the cavity wall is reached. This is independent of how the lattice happens to sit
	// relative to the dig (a 2.6 m bore must always measure ~2.6 m, not 2.25 m or 3.0 m), and it
	// automatically includes neighbouring digs merged into the same opening. Each side is capped
	// at the lattice radius so a cavity opening onto a cliff or a huge cavern saturates instead of
	// reporting infinity. No roofed cavity around the dig (open pit / open sky) reports 0.
	float FinalSpanCm = 0.0f;
	if (bHasRoof && BestLayerAirCount > 0)
	{
		const int32 MaxMarchSteps = FMath::CeilToInt((R * GCellSizeCm) / GSpanMarchStepCm);
		auto MarchFromCenter = [&World, &Center, MaxMarchSteps](const FVector& Dir) -> float
		{
			float LastAir = 0.0f;
			for (int32 m = 1; m <= MaxMarchSteps; ++m)
			{
				const float T = static_cast<float>(m) * GSpanMarchStepCm;
				if (World.IsSolidAtCm(Center + Dir * T))
				{
					return LastAir + 0.5f * (T - LastAir);
				}
				LastAir = T;
			}
			return LastAir;
		};
		FinalSpanCm = MarchFromCenter(BestSpanDir) + MarchFromCenter(-BestSpanDir);
	}

	Result.SpanMeters = FinalSpanCm * 0.01f;

	// ---------------------------------------------------------------------------------------------
	// Decision: detached blocks win; otherwise the roof span decides.
	// ---------------------------------------------------------------------------------------------
	if (bEnableCollapses && Result.CollapseOps.Num() > 0)
	{
		Result.bCollapseTriggered = true;
		Result.Reason = TEXT("Detached block");
		return Result;
	}

	if (!bEnableCollapses)
	{
		return Result;
	}

	if (!bHasRoof || BestLayerAirCount == 0)
	{
		return Result;
	}

	const float ThresholdCm = ThresholdMeters * 100.0f;
	bool bRoofTriggered = false;
	if (FinalSpanCm > ThresholdCm)
	{
		bRoofTriggered = true;
	}
	else if (FinalSpanCm > 0.85f * ThresholdCm)
	{
		// Heavily loaded roof: small deterministic chance of giving way just before the limit.
		const uint32 RollHash = ExoHashCombine(CenterHash, 0x526F6F66u);
		if (ExoHashUnit(RollHash) < GEarlyRoofFailureChance)
		{
			bRoofTriggered = true;
		}
	}

	if (!bRoofTriggered)
	{
		return Result;
	}

	// ---------------------------------------------------------------------------------------------
	// Roof collapse ops: 1..3 spheres sitting in the solid roof above the cavity.
	// ---------------------------------------------------------------------------------------------
	const float SpanRadiusCm = 0.5f * FinalSpanCm;
	int32 NumOps = 1;
	if (FinalSpanCm > 1.35f * ThresholdCm)
	{
		NumOps = 2;
	}
	if (FinalSpanCm > 1.80f * ThresholdCm)
	{
		NumOps = 3;
	}

	const float RoofCellZ = static_cast<float>(Origin.Z + RoofZ * Step);
	const float CavityTopZ = RoofCellZ - 0.5f * GCellSizeCm;                 // mid-plane between ceiling air and roof solid
	const float RoofBaseZ = FMath::Max(CavityTopZ, static_cast<float>(Center.Z) + 0.5f * GCellSizeCm);
	const float LongHalfCm = 0.5f * ((BestMaxL - BestMinL) + GCellSizeCm);
	const float SafeMinL = BestMinL + 0.25f * GCellSizeCm;
	const float SafeMaxL = BestMaxL - 0.25f * GCellSizeCm;

	for (int32 OpI = 0; OpI < NumOps && Result.CollapseOps.Num() < GMaxCollapseOps; ++OpI)
	{
		const uint32 OpHash = ExoHashCombine(ExoHashCombine(EvalSeed, 0x9E3779B1u), static_cast<uint32>(OpI) + 17u);
		const float Factor = FMath::Clamp(0.62f - 0.07f * static_cast<float>(OpI) + ExoHashRange(OpHash, -0.05f, 0.05f), 0.45f, 0.75f);
		const float OpRadius = FMath::Clamp(Factor * SpanRadiusCm, 70.0f, 220.0f);

		// Spread multiple roof-fall spheres along the roof axis (tunnel direction / cavity length).
		float OffsetL = 0.0f;
		if (NumOps == 2)
		{
			OffsetL = (OpI == 0 ? -1.0f : 1.0f) * LongHalfCm * 0.45f;
		}
		else if (NumOps >= 3)
		{
			OffsetL = static_cast<float>(OpI - 1) * LongHalfCm * 0.60f;
		}
		float TargetL = BestCentroidL + OffsetL;
		if (SafeMinL <= SafeMaxL)
		{
			TargetL = FMath::Clamp(TargetL, SafeMinL, SafeMaxL);
		}
		const float DeltaL = TargetL - BestCentroidL;
		const double OpX = BaseX + BestCentroidRel.X + BestLongDir.X * DeltaL;
		const double OpY = BaseY + BestCentroidRel.Y + BestLongDir.Y * DeltaL;
		const double PreferredZ = static_cast<double>(RoofBaseZ) + static_cast<double>(OpRadius) * 0.30;

		// The sphere centre must sit inside solid roof material; nudge upward first, then slightly down.
		bool bFoundRoof = false;
		double FoundZ = PreferredZ;
		if (World.IsSolidAtCm(FVector(OpX, OpY, PreferredZ)))
		{
			bFoundRoof = true;
		}
		else
		{
			for (int32 StepI = 1; StepI <= 6 && !bFoundRoof; ++StepI)
			{
				const double TryZ = PreferredZ + StepI * 0.30 * Step;
				if (World.IsSolidAtCm(FVector(OpX, OpY, TryZ)))
				{
					bFoundRoof = true;
					FoundZ = TryZ;
				}
			}
			for (int32 StepI = 1; StepI <= 3 && !bFoundRoof; ++StepI)
			{
				const double TryZ = PreferredZ - StepI * 0.30 * Step;
				if (TryZ > Center.Z + OpRadius * 0.25 && World.IsSolidAtCm(FVector(OpX, OpY, TryZ)))
				{
					bFoundRoof = true;
					FoundZ = TryZ;
				}
			}
		}
		if (!bFoundRoof)
		{
			continue;
		}

		// Never carve below the dig centre: the bottom of the sphere stays above Center.Z.
		FoundZ = FMath::Max(FoundZ, Center.Z + static_cast<double>(OpRadius) + 2.0);

		FExoDigOp Op;
		Op.Center = FVector_NetQuantize(FVector(OpX, OpY, FoundZ));
		Op.Axis = FVector_NetQuantizeNormal(FVector(0.0, 0.0, -1.0));
		Op.RadiusCm = OpRadius;
		Op.LengthCm = 0.0f;
		Op.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
		Op.Seed = static_cast<uint8>(ExoHashCombine(OpHash, 31u) & 0xFFu);
		Op.Sequence = 0;
		Op.bCollapse = true;
		Result.CollapseOps.Add(Op);
	}

	if (Result.CollapseOps.Num() == 0)
	{
		return Result;
	}

	// Fragment hints: sample ceiling positions across the roofed cavity footprint.
	const int32 NumHints = FMath::Clamp(4 + NumOps * 2, 4, GMaxRoofHints);
	for (int32 h = 0; h < NumHints && BestLayerAirCount > 0; ++h)
	{
		const int32 AirIdx = BestAirCells[(h * BestLayerAirCount) / NumHints];
		const int32 CX = CellX(AirIdx);
		const int32 CY = CellY(AirIdx);
		const uint32 HHash = ExoHashCombine(ExoHashCombine(EvalSeed, 0x46726167u), static_cast<uint32>(h * 131 + AirIdx));

		const float JX = ExoHashRange(HHash, -0.25f, 0.25f);
		const float JY = ExoHashRange(HHash ^ 0x5BD1E995u, -0.25f, 0.25f);
		const float DropZ = 0.15f + 0.45f * ExoHashUnit(HHash ^ 0x1B873593u);

		// Immediate roof material of this column (first solid lattice cell above the measured layer).
		EExoMaterial HintMat = RoofMaterial;
		for (int32 Z = BestLayerZ + 1; Z < N; ++Z)
		{
			const int32 I = Index3(CX, CY, Z);
			if (Solid[I] != 0)
			{
				const EExoMaterial M = static_cast<EExoMaterial>(CellMat[I]);
				if (IsRenderableMaterial(M))
				{
					HintMat = M;
				}
				break;
			}
		}

		FExoCollapseFragmentHint Hint;
		Hint.LocationCm = FVector(
			Origin.X + (CX + JX) * Step,
			Origin.Y + (CY + JY) * Step,
			RoofBaseZ - DropZ * GCellSizeCm);
		Hint.Material = HintMat;
		Hint.Scale = ExoHashRange(HHash ^ 0x68E31DA4u, 0.85f, 1.75f);
		Result.Fragments.Add(Hint);
	}

	Result.bCollapseTriggered = true;
	Result.Reason = TEXT("Roof collapse");
	return Result;
}
