#include "Voxel/ExoChunkMesher.h"
#include "Core/ExoLog.h"
#include "WorldGen/ExoTurfField.h"
#include "Water/ExoHydrology.h"
#include "HAL/PlatformTime.h"
#include "HAL/IConsoleManager.h"

namespace
{
	constexpr int32 MaxMaterials = static_cast<int32>(EExoMaterial::Count);
	constexpr uint8 InvalidMaterial = 0xFF;

	/**
	 * Stage 3: UV2 wetness shading is authored only for terrain solids (Soil/Sand/Stone).
	 * Ores/metals keep UV2 = (0, 0) so ore glints stay readable through wet banks.
	 */
	FORCEINLINE bool UsesWetnessShading(uint8 Material)
	{
		switch (static_cast<EExoMaterial>(Material))
		{
		case EExoMaterial::Soil:
		case EExoMaterial::Sand:
		case EExoMaterial::Stone:
			return true;
		default:
			return false;
		}
	}

	/** Benchmark/debug switch: 0 disables the UV2 hydrology lookups (UV2 becomes (0,0)). */
	TAutoConsoleVariable<int32> CVarWaterUV2Wetness(
		TEXT("exo.Water.UV2Wetness"),
		1,
		TEXT("Stage 3: emit baseline hydrology wetness in mesh UV2 = (Wetness, SubmergedDepth) (1 = on, 0 = off)."),
		ECVF_Cheat);

	/** SDF storage is 1/256 m per unit -> 0.390625 cm per unit. */
	constexpr float CmPerSdfUnit = 100.0f / ExoWorldConst::SdfUnitsPerMeter;
	constexpr float MaxAbsSdfCm = static_cast<float>(ExoWorldConst::MaxAbsSdf) / ExoWorldConst::SdfUnitsPerCm;

	/** QEF regularisation: lambda = QefLambdaPerPlane * numPlanes (pull towards the mass point). */
	constexpr float QefLambdaPerPlane = 0.05f / 3.0f;
	constexpr float QefMin = 0.001f;
	constexpr float QefMax = 0.999f;

	/** Ambient occlusion: SDF taps along the vertex normal, expressed in coarse voxels. */
	constexpr int32 AoTapCount = 4;
	constexpr float AoTapDistance[AoTapCount] = { 0.40f, 0.85f, 1.40f, 2.00f };
	constexpr float AoTapWeight[AoTapCount] = { 0.40f, 0.30f, 0.20f, 0.10f };
	constexpr float AoStrength = 2.5f;
	constexpr float AoTargetMin = 0.35f;

	/** Skirt extrusion: max(150 cm, 0.75 coarse voxels) along the inverted vertex normal. */
	constexpr float SkirtMinDropCm = 150.0f;
	constexpr float SkirtDropCoarseVoxels = 0.75f;

	/** Minimum squared length of a triangle's doubled area vector (cm^2) before it is dropped. */
	constexpr double MinTriangleCrossSizeSq = 1.0e-4;

	/** 12 cell edges as pairs of corner indices. Corner c = (c&1) + 2*((c>>1)&1) + 4*((c>>2)&1) -> (x,y,z). */
	constexpr uint8 EdgeCornerA[12] = { 0, 2, 4, 6, 0, 1, 4, 5, 0, 1, 2, 3 };
	constexpr uint8 EdgeCornerB[12] = { 1, 3, 5, 7, 2, 3, 6, 7, 4, 5, 6, 7 };
	constexpr int32 CornerX[8] = { 0, 1, 0, 1, 0, 1, 0, 1 };
	constexpr int32 CornerY[8] = { 0, 0, 1, 1, 0, 0, 1, 1 };
	constexpr int32 CornerZ[8] = { 0, 0, 0, 0, 1, 1, 1, 1 };

	struct FCellVertex
	{
		FVector3f Local = FVector3f::ZeroVector; // offset inside the cell, [0,1]^3
		FVector Pos = FVector::ZeroVector;       // world position in cm
		FVector Normal = FVector(0.0, 0.0, 1.0); // unit normal, pointing towards air
		float AO = 1.0f;
		uint8 Material = InvalidMaterial;        // InvalidMaterial -> the cell carries no vertex
	};

	struct FGlobalTri
	{
		int32 Slot[3];
		int32 Section;
	};

	FORCEINLINE int32 CellSlotIndex(int32 CellSide, int32 X, int32 Y, int32 Z)
	{
		return ((X + 1) * CellSide + (Y + 1)) * CellSide + (Z + 1);
	}

	FORCEINLINE uint32 Hash32(uint32 X)
	{
		X ^= X >> 16;
		X *= 0x7feb352dU;
		X ^= X >> 15;
		X *= 0x846ca68bU;
		X ^= X >> 16;
		return X;
	}

	/** Deterministic per-vertex micro variation in [0,1] from the world position quantised to 0.25 cm. */
	FORCEINLINE float MicroVariation(const FVector& Pos)
	{
		const int64 QX = static_cast<int64>(FMath::RoundToDouble(Pos.X * 4.0));
		const int64 QY = static_cast<int64>(FMath::RoundToDouble(Pos.Y * 4.0));
		const int64 QZ = static_cast<int64>(FMath::RoundToDouble(Pos.Z * 4.0));
		uint32 H = static_cast<uint32>(QX) * 73856093U;
		H ^= static_cast<uint32>(QY) * 19349663U;
		H ^= static_cast<uint32>(QZ) * 83492791U;
		H = Hash32(H);
		H = Hash32(H ^ 0x9E3779B9U);
		return static_cast<float>(H & 0x00FFFFFFU) * (1.0f / 16777215.0f);
	}

	FORCEINLINE bool IsOreMaterial(uint8 Material)
	{
		switch (static_cast<EExoMaterial>(Material))
		{
		case EExoMaterial::Iron:
		case EExoMaterial::Copper:
		case EExoMaterial::Gold:
		case EExoMaterial::Silver:
		case EExoMaterial::Uranium:
		case EExoMaterial::Cobalt:
		case EExoMaterial::Philonite:
			return true;
		default:
			return false;
		}
	}

	/** Any orthonormal tangent (X axis) for a unit normal; bFlipTangentY is always false. */
	FORCEINLINE FProcMeshTangent MakeVertexTangent(const FVector& Normal)
	{
		const FVector Reference = (FMath::Abs(Normal.Z) < 0.9) ? FVector(0.0, 0.0, 1.0) : FVector(1.0, 0.0, 0.0);
		FVector TangentX = FVector::CrossProduct(Reference, Normal);
		if (!TangentX.Normalize())
		{
			TangentX = FVector(1.0, 0.0, 0.0);
		}
		return FProcMeshTangent(TangentX, false);
	}

	/**
	 * Trilinear sample of the coarse node grid in node-lattice coordinates.
	 * Node ck sits at array index ck + 1; the grid covers ck in [-1, M + 1] (K = M + 3 nodes).
	 * Queries outside the grid are clamped to the outermost node plane.
	 */
	FORCEINLINE float SampleCoarseCm(const float* NodeCm, int32 K, float QX, float QY, float QZ)
	{
		const float MaxIndex = static_cast<float>(K - 1);
		const float FX = FMath::Clamp(QX + 1.0f, 0.0f, MaxIndex);
		const float FY = FMath::Clamp(QY + 1.0f, 0.0f, MaxIndex);
		const float FZ = FMath::Clamp(QZ + 1.0f, 0.0f, MaxIndex);
		const int32 X0 = FMath::Min(static_cast<int32>(FX), K - 2);
		const int32 Y0 = FMath::Min(static_cast<int32>(FY), K - 2);
		const int32 Z0 = FMath::Min(static_cast<int32>(FZ), K - 2);
		const float TX = FX - static_cast<float>(X0);
		const float TY = FY - static_cast<float>(Y0);
		const float TZ = FZ - static_cast<float>(Z0);

		const int32 D2 = K * K;
		const int32 Base = X0 * D2 + Y0 * K + Z0;
		const float C000 = NodeCm[Base];
		const float C001 = NodeCm[Base + 1];
		const float C010 = NodeCm[Base + K];
		const float C011 = NodeCm[Base + K + 1];
		const float C100 = NodeCm[Base + D2];
		const float C101 = NodeCm[Base + D2 + 1];
		const float C110 = NodeCm[Base + D2 + K];
		const float C111 = NodeCm[Base + D2 + K + 1];

		const float C00 = C000 + (C001 - C000) * TZ;
		const float C01 = C010 + (C011 - C010) * TZ;
		const float C10 = C100 + (C101 - C100) * TZ;
		const float C11 = C110 + (C111 - C110) * TZ;
		const float C0 = C00 + (C01 - C00) * TY;
		const float C1 = C10 + (C11 - C10) * TY;
		return C0 + (C1 - C0) * TX;
	}

	/** Gradient of the trilinear interpolant of the 8 cell corners at local point (X,Y,Z) in [0,1]^3. */
	FORCEINLINE void TrilinearGradient(const float* V, float X, float Y, float Z, float& GX, float& GY, float& GZ)
	{
		const float UX = 1.0f - X, UY = 1.0f - Y, UZ = 1.0f - Z;
		GX = UY * UZ * (V[1] - V[0]) + Y * UZ * (V[3] - V[2]) + UY * Z * (V[5] - V[4]) + Y * Z * (V[7] - V[6]);
		GY = UX * UZ * (V[2] - V[0]) + X * UZ * (V[3] - V[1]) + UX * Z * (V[6] - V[4]) + X * Z * (V[7] - V[5]);
		GZ = UX * UY * (V[4] - V[0]) + X * UY * (V[5] - V[1]) + UX * Y * (V[6] - V[2]) + X * Y * (V[7] - V[3]);
	}

	/**
	 * Computes the single Surface Nets vertex of a cell and all of its attributes.
	 * Uses ONLY the 8 cell corner samples (plus the coarse grid for AO taps), so a cell computed as
	 * a ghost by one chunk is bit-identical to the owned cell computed by its neighbour.
	 */
	bool ComputeCellVertex(const float* V, const uint8* CornerMaterials, int32 CellX, int32 CellY, int32 CellZ,
		const float* NodeCm, int32 K, float CoarseVoxel, FCellVertex& Out)
	{
		int32 SolidMask = 0;
		for (int32 C = 0; C < 8; ++C)
		{
			if (V[C] < 0.0f)
			{
				SolidMask |= (1 << C);
			}
		}
		if (SolidMask == 0 || SolidMask == 255)
		{
			return false;
		}

		// --- Hermite data at every sign-changing edge: crossing point + in-cell gradient normal.
		// A checkerboard sign pattern crosses all 12 cube edges, so the buffers must hold 12.
		float CrossX[12], CrossY[12], CrossZ[12];
		int32 NumCrossings = 0;
		float MassX = 0.0f, MassY = 0.0f, MassZ = 0.0f;
		float A00 = 0.0f, A01 = 0.0f, A02 = 0.0f, A11 = 0.0f, A12 = 0.0f, A22 = 0.0f;
		float B0 = 0.0f, B1 = 0.0f, B2 = 0.0f;
		int32 NumPlanes = 0;

		for (int32 E = 0; E < 12; ++E)
		{
			const int32 CA = EdgeCornerA[E];
			const int32 CB = EdgeCornerB[E];
			if (((SolidMask >> CA) & 1) == ((SolidMask >> CB) & 1))
			{
				continue;
			}
			const float VA = V[CA];
			const float VB = V[CB];
			const float Den = VA - VB;
			float T = (FMath::Abs(Den) > 1e-12f) ? (VA / Den) : 0.5f;
			T = FMath::Clamp(T, 0.0f, 1.0f);
			const float PX = static_cast<float>(CornerX[CA]) + T * static_cast<float>(CornerX[CB] - CornerX[CA]);
			const float PY = static_cast<float>(CornerY[CA]) + T * static_cast<float>(CornerY[CB] - CornerY[CA]);
			const float PZ = static_cast<float>(CornerZ[CA]) + T * static_cast<float>(CornerZ[CB] - CornerZ[CA]);

			CrossX[NumCrossings] = PX;
			CrossY[NumCrossings] = PY;
			CrossZ[NumCrossings] = PZ;
			++NumCrossings;
			MassX += PX;
			MassY += PY;
			MassZ += PZ;

			float GX, GY, GZ;
			TrilinearGradient(V, PX, PY, PZ, GX, GY, GZ);
			const float G2 = GX * GX + GY * GY + GZ * GZ;
			if (G2 > 1e-12f)
			{
				const float InvG = 1.0f / FMath::Sqrt(G2);
				const float NX = GX * InvG, NY = GY * InvG, NZ = GZ * InvG;
				const float D = NX * PX + NY * PY + NZ * PZ;
				A00 += NX * NX; A01 += NX * NY; A02 += NX * NZ;
				A11 += NY * NY; A12 += NY * NZ; A22 += NZ * NZ;
				B0 += NX * D; B1 += NY * D; B2 += NZ * D;
				++NumPlanes;
			}
		}

		if (NumCrossings == 0)
		{
			return false;
		}

		const float InvCount = 1.0f / static_cast<float>(NumCrossings);
		const float MX = MassX * InvCount, MY = MassY * InvCount, MZ = MassZ * InvCount;

		// --- Regularised QEF: (A + lambda I) p = b + lambda * mass.
		float PX = MX, PY = MY, PZ = MZ;
		if (NumPlanes > 0)
		{
			const float Lambda = QefLambdaPerPlane * static_cast<float>(NumPlanes);
			const float D00 = A00 + Lambda, D11 = A11 + Lambda, D22 = A22 + Lambda;
			const float R0 = B0 + Lambda * MX, R1 = B1 + Lambda * MY, R2 = B2 + Lambda * MZ;
			const float C00 = D11 * D22 - A12 * A12;
			const float C01 = A02 * A12 - A01 * D22;
			const float C02 = A01 * A12 - A02 * D11;
			const float C11 = D00 * D22 - A02 * A02;
			const float C12 = A01 * A02 - D00 * A12;
			const float C22 = D00 * D11 - A01 * A01;
			const float Det = D00 * C00 + A01 * C01 + A02 * C02;
			if (FMath::Abs(Det) > 1e-12f)
			{
				const float InvDet = 1.0f / Det;
				const float SX = (R0 * C00 + R1 * C01 + R2 * C02) * InvDet;
				const float SY = (R0 * C01 + R1 * C11 + R2 * C12) * InvDet;
				const float SZ = (R0 * C02 + R1 * C12 + R2 * C22) * InvDet;
				if (FMath::Abs(SX) < 1e5f && FMath::Abs(SY) < 1e5f && FMath::Abs(SZ) < 1e5f)
				{
					PX = SX; PY = SY; PZ = SZ;
				}
			}
		}

		// A Surface Nets vertex only constrains its own cell: clamp it inside [0,1]^3.
		Out.Local = FVector3f(FMath::Clamp(PX, QefMin, QefMax), FMath::Clamp(PY, QefMin, QefMax), FMath::Clamp(PZ, QefMin, QefMax));
		const float LX = Out.Local.X, LY = Out.Local.Y, LZ = Out.Local.Z;

		// --- Normal: gradient of the in-cell trilinear field at the final vertex position.
		float GX, GY, GZ;
		TrilinearGradient(V, LX, LY, LZ, GX, GY, GZ);
		float G2 = GX * GX + GY * GY + GZ * GZ;
		if (G2 < 1e-12f)
		{
			TrilinearGradient(V, MX, MY, MZ, GX, GY, GZ);
			G2 = GX * GX + GY * GY + GZ * GZ;
		}

		if (G2 >= 1e-12f)
		{
			const float InvG = 1.0f / FMath::Sqrt(G2);
			Out.Normal = FVector(static_cast<double>(GX * InvG), static_cast<double>(GY * InvG), static_cast<double>(GZ * InvG));
		}
		else
		{
			// Geometric fallback: Newell normal of the cell's crossing polygon, oriented from the
			// solid corner centroid towards the air corner centroid.
			double SolidCX = 0.0, SolidCY = 0.0, SolidCZ = 0.0;
			double AirCX = 0.0, AirCY = 0.0, AirCZ = 0.0;
			int32 NumSolid = 0, NumAir = 0;
			for (int32 C = 0; C < 8; ++C)
			{
				if ((SolidMask >> C) & 1)
				{
					SolidCX += CornerX[C]; SolidCY += CornerY[C]; SolidCZ += CornerZ[C]; ++NumSolid;
				}
				else
				{
					AirCX += CornerX[C]; AirCY += CornerY[C]; AirCZ += CornerZ[C]; ++NumAir;
				}
			}
			const double DirX = AirCX / FMath::Max(1, NumAir) - SolidCX / FMath::Max(1, NumSolid);
			const double DirY = AirCY / FMath::Max(1, NumAir) - SolidCY / FMath::Max(1, NumSolid);
			const double DirZ = AirCZ / FMath::Max(1, NumAir) - SolidCZ / FMath::Max(1, NumSolid);
			double NX = 0.0, NY = 0.0, NZ = 0.0;
			for (int32 I = 0; I < NumCrossings; ++I)
			{
				const int32 J = (I + 1) % NumCrossings;
				const double AX = CrossX[I] - MX, AY = CrossY[I] - MY, AZ = CrossZ[I] - MZ;
				const double BX = CrossX[J] - MX, BY = CrossY[J] - MY, BZ = CrossZ[J] - MZ;
				NX += AY * BZ - AZ * BY;
				NY += AZ * BX - AX * BZ;
				NZ += AX * BY - AY * BX;
			}
			if (NX * DirX + NY * DirY + NZ * DirZ < 0.0)
			{
				NX = -NX; NY = -NY; NZ = -NZ;
			}
			const double Len = FMath::Sqrt(NX * NX + NY * NY + NZ * NZ);
			if (Len > 1e-9)
			{
				Out.Normal = FVector(NX / Len, NY / Len, NZ / Len);
			}
			else
			{
				const double DirLen = FMath::Sqrt(DirX * DirX + DirY * DirY + DirZ * DirZ);
				Out.Normal = (DirLen > 1e-9) ? FVector(DirX / DirLen, DirY / DirLen, DirZ / DirLen) : FVector(0.0, 0.0, 1.0);
			}
		}

		// --- Ambient occlusion: the coarse SDF along the normal, relative to the SDF at the vertex.
		{
			const float CX = static_cast<float>(CellX) + LX;
			const float CY = static_cast<float>(CellY) + LY;
			const float CZ = static_cast<float>(CellZ) + LZ;
			const float NX = static_cast<float>(Out.Normal.X);
			const float NY = static_cast<float>(Out.Normal.Y);
			const float NZ = static_cast<float>(Out.Normal.Z);
			const float Base = SampleCoarseCm(NodeCm, K, CX, CY, CZ);
			float Occlusion = 0.0f;
			for (int32 Tap = 0; Tap < AoTapCount; ++Tap)
			{
				const float D = AoTapDistance[Tap];
				const float S = SampleCoarseCm(NodeCm, K, CX + NX * D, CY + NY * D, CZ + NZ * D) - Base;
				const float Deficit = D * CoarseVoxel - S;
				if (Deficit > 0.0f)
				{
					Occlusion += AoTapWeight[Tap] * Deficit;
				}
			}
			Out.AO = FMath::Clamp(1.0f - AoStrength * Occlusion / CoarseVoxel, AoTargetMin, 1.0f);
		}

		// --- Material: majority of the solid non-air corners; ties go to the deepest (most negative) corner.
		int32 Counts[MaxMaterials];
		float DeepestSdf[MaxMaterials];
		for (int32 M = 0; M < MaxMaterials; ++M)
		{
			Counts[M] = 0;
			DeepestSdf[M] = 0.0f;
		}
		for (int32 C = 0; C < 8; ++C)
		{
			if (((SolidMask >> C) & 1) == 0)
			{
				continue;
			}
			const uint8 M = CornerMaterials[C];
			if (M == static_cast<uint8>(EExoMaterial::Air) || M >= MaxMaterials)
			{
				continue;
			}
			if (Counts[M] == 0 || V[C] < DeepestSdf[M])
			{
				DeepestSdf[M] = V[C];
			}
			++Counts[M];
		}
		uint8 BestMaterial = InvalidMaterial;
		int32 BestCount = 0;
		float BestDepth = 0.0f;
		for (int32 M = 1; M < MaxMaterials; ++M)
		{
			if (Counts[M] > BestCount || (Counts[M] == BestCount && Counts[M] > 0 && DeepestSdf[M] < BestDepth))
			{
				BestMaterial = static_cast<uint8>(M);
				BestCount = Counts[M];
				BestDepth = DeepestSdf[M];
			}
		}
		if (BestMaterial == InvalidMaterial)
		{
			// No material on any solid corner (inconsistent input): use the deepest non-air corner,
			// and Stone as the last resort so that vertices never land in the Air section.
			float Deepest = TNumericLimits<float>::Max();
			BestMaterial = static_cast<uint8>(EExoMaterial::Stone);
			for (int32 C = 0; C < 8; ++C)
			{
				const uint8 M = CornerMaterials[C];
				if (M != static_cast<uint8>(EExoMaterial::Air) && M < MaxMaterials && V[C] < Deepest)
				{
					Deepest = V[C];
					BestMaterial = M;
				}
			}
		}
		Out.Material = BestMaterial;
		return true;
	}
}

int32 FExoChunkMesher::StrideForLOD(int32 LOD)
{
	switch (LOD)
	{
	case 0: return 1;
	case 1: return 2;
	case 2: return 4;
	case 3: return 8;
	default: return (LOD < 0) ? 1 : 8;
	}
}

int32 FExoChunkMesher::LODForStride(int32 Stride)
{
	if (Stride <= 1) { return 0; }
	if (Stride <= 2) { return 1; }
	if (Stride <= 4) { return 2; }
	return 3;
}

void FExoChunkMesher::Build(const FExoChunkData& Data, int32 LOD, bool bAddSkirts, FExoMeshBuffers& Out, FExoMeshBuildStats* OutStats)
{
	const int32 ClampedLOD = FMath::Clamp(LOD, 0, 3);
	const int32 Stride = StrideForLOD(ClampedLOD);
	// Skirts only exist to hide LOD cracks: ignored for LOD 0.
	BuildWithStride(Data, Stride, bAddSkirts && ClampedLOD > 0, Out, OutStats);
	Out.LOD = ClampedLOD;
}

void FExoChunkMesher::BuildWithStride(const FExoChunkData& Data, int32 Stride, bool bAddSkirts, FExoMeshBuffers& Out, FExoMeshBuildStats* OutStats)
{
	const double StartSeconds = FPlatformTime::Seconds();

	Out.Reset();

	const int32 MaxStride = FMath::Max(1, Data.Cells);
	const int32 S = FMath::Clamp(Stride, 1, MaxStride);
	Out.Stride = S;
	Out.LOD = LODForStride(S);

	auto FinalizeEmpty = [&]()
	{
		Out.LOD = LODForStride(S);
		Out.Stride = S;
		Out.bHasCollision = false;
		if (OutStats)
		{
			OutStats->MeshingMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
			OutStats->Vertices = 0;
			OutStats->Triangles = 0;
			OutStats->Sections = 0;
			OutStats->WetnessMs = 0.0;
			OutStats->WetnessVertices = 0;
		}
	};

	if (!Data.IsAllocated())
	{
		FinalizeEmpty();
		return;
	}

	const int32 N = Data.Cells;
	const int32 D = Data.Dim();
	const float VoxelSizeCm = Data.VoxelSizeCm;
	const int32 M = N / S; // owned coarse cells per axis; coarse cells are 0 .. M-1
	if (M <= 0 || VoxelSizeCm <= 0.0f)
	{
		FinalizeEmpty();
		return;
	}

	// ------------------------------------------------------------------------------------------
	// Lattice layout (all indices are coarse lattice coordinates, shared globally by every chunk):
	//   coarse nodes : ck in [-1, M + 1]  -> K = M + 3 per axis, array index ck + 1
	//   owned cells  : c  in [0, M - 1]
	//   ghost cells  : any coordinate == -1 (one ring on the low side; used as the far corners
	//                  of seam-spanning quads, identical to the neighbour's owned cells)
	// Owned coarse node ck maps to full-resolution sample index i = 1 + ck * S.
	// ------------------------------------------------------------------------------------------
	const int32 K = M + 3;
	const int32 NodeCount = K * K * K;
	const double CoarseVoxelD = static_cast<double>(S) * static_cast<double>(VoxelSizeCm);
	const float CoarseVoxel = static_cast<float>(CoarseVoxelD);
	const FVector Origin = Data.GetOriginCm();
	const double ChunkSizeCm = static_cast<double>(N) * static_cast<double>(VoxelSizeCm);
	const double InvChunkSizeCm = 1.0 / ChunkSizeCm;

	// --- Fast path: chunks whose owned coarse samples are all air or all solid cannot contain any
	//     sign-changing edge and therefore produce zero triangles.
	{
		bool bAnySolid = false;
		bool bAnyAir = false;
		for (int32 GX = 0; GX <= M && !(bAnySolid && bAnyAir); ++GX)
		{
			const int32 IX = 1 + GX * S;
			for (int32 GY = 0; GY <= M && !(bAnySolid && bAnyAir); ++GY)
			{
				const int32 IY = 1 + GY * S;
				for (int32 GZ = 0; GZ <= M; ++GZ)
				{
					const int16 Value = Data.GetSdf(IX, IY, 1 + GZ * S);
					if (Value < 0) { bAnySolid = true; } else { bAnyAir = true; }
					if (bAnySolid && bAnyAir) { break; }
				}
			}
		}
		if (!bAnySolid || !bAnyAir)
		{
			FinalizeEmpty();
			return;
		}
	}

	// ------------------------------------------------------------------------------------------
	// Coarse node grid: SDF in cm + material.
	// ------------------------------------------------------------------------------------------
	TArray<float> NodeCm;
	TArray<uint8> NodeMat;
	NodeCm.SetNumUninitialized(NodeCount);
	NodeMat.SetNumUninitialized(NodeCount);

	for (int32 AX = 0; AX < K; ++AX)
	{
		const int32 IX = 1 + (AX - 1) * S;
		const bool bXValid = (IX >= 0 && IX < D);
		for (int32 AY = 0; AY < K; ++AY)
		{
			const int32 IY = 1 + (AY - 1) * S;
			const bool bYValid = (IY >= 0 && IY < D);
			for (int32 AZ = 0; AZ < K; ++AZ)
			{
				const int32 IZ = 1 + (AZ - 1) * S;
				const int32 KIndex = (AX * K + AY) * K + AZ;
				if (bXValid && bYValid && IZ >= 0 && IZ < D)
				{
					const int32 DataIndex = Data.Index(IX, IY, IZ);
					const int16 NodeSdf = Data.Sdf[DataIndex];
					NodeCm[KIndex] = static_cast<float>(NodeSdf) * CmPerSdfUnit;
					uint8 Mat = Data.Material[DataIndex];

					// LOD material reprojection: at stride S > 1 a solid coarse node can sit 1-2 coarse
					// cells below the true surface, where raw sampling only sees stone and the old
					// topsoil/ore cover vanishes (producing a checkerboard of material sections).
					// Scan the full-resolution vertical column within +/-S cells and adopt the
					// material of the solid sample closest to the surface. This is a function of the
					// dense data only, so shared coarse nodes stay identical between chunks.
					if (S > 1 && NodeSdf < 0 && Mat != static_cast<uint8>(EExoMaterial::Air))
					{
						int32 BestAbs = FMath::Abs(static_cast<int32>(NodeSdf));
						uint8 BestMat = Mat;
						const int32 Reach = S;
						for (int32 DZ = -Reach; DZ <= Reach; ++DZ)
						{
							const int32 IZ2 = IZ + DZ;
							if (IZ2 < 0 || IZ2 >= D)
							{
								continue;
							}
							const int32 OtherIndex = Data.Index(IX, IY, IZ2);
							const int16 OtherSdf = Data.Sdf[OtherIndex];
							const uint8 OtherMat = Data.Material[OtherIndex];
							if (OtherSdf < 0 && OtherMat != static_cast<uint8>(EExoMaterial::Air) && FMath::Abs(static_cast<int32>(OtherSdf)) < BestAbs)
							{
								BestAbs = FMath::Abs(static_cast<int32>(OtherSdf));
								BestMat = OtherMat;
							}
						}
						// Only accept the reprojected material when the column actually reaches the
						// near-surface zone; deep rock keeps its exact in-situ material.
						const int32 SurfaceBandUnits = S * FMath::RoundToInt(VoxelSizeCm / CmPerSdfUnit);
						if (BestAbs <= SurfaceBandUnits * 2)
						{
							Mat = BestMat;
						}
					}
					NodeMat[KIndex] = Mat;
				}
				else
				{
					// Filled in by the extrapolation passes below (only possible for S > 1).
					NodeCm[KIndex] = 0.0f;
					NodeMat[KIndex] = static_cast<uint8>(EExoMaterial::Air);
				}
			}
		}
	}

	if (S > 1)
	{
		// Ghost rings ck = -1 and ck = M + 1 fall between full-resolution samples for S > 1.
		// Linear extrapolation from the two nearest coarse nodes is exact for planar fields and
		// keeps the error second order in the coarse voxel size. Materials are clamped (copied).
		const int32 K2 = K * K;
		for (int32 Ring = 0; Ring < 2; ++Ring)
		{
			const int32 Plane = (Ring == 0) ? 0 : (K - 1);
			const int32 N0Plane = (Ring == 0) ? 1 : (K - 2); // nearest interior node (factor 2)
			const int32 N1Plane = (Ring == 0) ? 2 : (K - 3); // second interior node (factor -1)
			// X planes first (Y and Z interior) ...
			for (int32 B = 1; B < K - 1; ++B)
			{
				for (int32 C = 1; C < K - 1; ++C)
				{
					const int32 Dst = Plane * K2 + B * K + C;
					NodeCm[Dst] = FMath::Clamp(2.0f * NodeCm[N0Plane * K2 + B * K + C] - NodeCm[N1Plane * K2 + B * K + C], -MaxAbsSdfCm, MaxAbsSdfCm);
					NodeMat[Dst] = NodeMat[N0Plane * K2 + B * K + C];
				}
			}
			// ... then Y planes (all X including the X ghost planes, Z interior) ...
			for (int32 A = 0; A < K; ++A)
			{
				for (int32 C = 1; C < K - 1; ++C)
				{
					const int32 Dst = A * K2 + Plane * K + C;
					NodeCm[Dst] = FMath::Clamp(2.0f * NodeCm[A * K2 + N0Plane * K + C] - NodeCm[A * K2 + N1Plane * K + C], -MaxAbsSdfCm, MaxAbsSdfCm);
					NodeMat[Dst] = NodeMat[A * K2 + N0Plane * K + C];
				}
			}
			// ... and Z planes last (all X and Y, including already extrapolated rings) so corners
			// carry the extrapolation along every out-of-range axis.
			for (int32 A = 0; A < K; ++A)
			{
				for (int32 B = 0; B < K; ++B)
				{
					const int32 Dst = A * K2 + B * K + Plane;
					NodeCm[Dst] = FMath::Clamp(2.0f * NodeCm[A * K2 + B * K + N0Plane] - NodeCm[A * K2 + B * K + N1Plane], -MaxAbsSdfCm, MaxAbsSdfCm);
					NodeMat[Dst] = NodeMat[A * K2 + B * K + N0Plane];
				}
			}
		}
	}

	// ------------------------------------------------------------------------------------------
	// One vertex per sign-changing cell (owned cells 0..M-1 plus the ghost ring -1).
	// ------------------------------------------------------------------------------------------
	const int32 CellSide = M + 1; // cell coordinates -1 .. M-1
	const int32 NumSlots = CellSide * CellSide * CellSide;
	const float* NodeCmPtr = NodeCm.GetData();
	const int32 K2 = K * K;

	TArray<FCellVertex> CellVerts;
	CellVerts.SetNum(NumSlots);
	for (int32 I = 0; I < NumSlots; ++I)
	{
		CellVerts[I].Material = InvalidMaterial;
	}

	for (int32 CX = -1; CX < M; ++CX)
	{
		const int32 NX0 = CX + 1; // array index of the low X node plane (ck + 1)
		const int32 NX1 = CX + 2;
		for (int32 CY = -1; CY < M; ++CY)
		{
			const int32 NY0 = CY + 1;
			const int32 NY1 = CY + 2;
			for (int32 CZ = -1; CZ < M; ++CZ)
			{
				const int32 NZ0 = CZ + 1;
				const int32 NZ1 = CZ + 2;

				const int32 I000 = NX0 * K2 + NY0 * K + NZ0;
				const int32 I010 = NX0 * K2 + NY1 * K + NZ0;
				const int32 I100 = NX1 * K2 + NY0 * K + NZ0;
				const int32 I110 = NX1 * K2 + NY1 * K + NZ0;
				const int32 I001 = I000 + 1;
				const int32 I011 = I010 + 1;
				const int32 I101 = I100 + 1;
				const int32 I111 = I110 + 1;

				// Corner index c = (c&1) + 2*((c>>1)&1) + 4*((c>>2)&1) -> (X,Y,Z), matching
				// CornerX/CornerY/CornerZ and the TrilinearGradient/EdgeCorner tables.
				float Corners[8];
				Corners[0] = NodeCmPtr[I000]; Corners[1] = NodeCmPtr[I100];
				Corners[2] = NodeCmPtr[I010]; Corners[3] = NodeCmPtr[I110];
				Corners[4] = NodeCmPtr[I001]; Corners[5] = NodeCmPtr[I101];
				Corners[6] = NodeCmPtr[I011]; Corners[7] = NodeCmPtr[I111];

				bool bHasSolid = false;
				bool bHasAir = false;
				for (int32 C = 0; C < 8; ++C)
				{
					if (Corners[C] < 0.0f) { bHasSolid = true; } else { bHasAir = true; }
				}
				if (!bHasSolid || !bHasAir)
				{
					continue;
				}

				uint8 Mats[8];
				Mats[0] = NodeMat[I000]; Mats[1] = NodeMat[I100];
				Mats[2] = NodeMat[I010]; Mats[3] = NodeMat[I110];
				Mats[4] = NodeMat[I001]; Mats[5] = NodeMat[I101];
				Mats[6] = NodeMat[I011]; Mats[7] = NodeMat[I111];

				FCellVertex Vertex;
				if (!ComputeCellVertex(Corners, Mats, CX, CY, CZ, NodeCmPtr, K, CoarseVoxel, Vertex))
				{
					continue;
				}

				// World position: CellMin is evaluated in double from integer lattice coordinates so
				// that the ghost cell of one chunk and the owned cell of its neighbour produce the
				// exact same world position.
				const FVector CellMin = Origin + FVector(static_cast<double>(CX) * CoarseVoxelD,
					static_cast<double>(CY) * CoarseVoxelD,
					static_cast<double>(CZ) * CoarseVoxelD);
				Vertex.Pos = CellMin + FVector(static_cast<double>(Vertex.Local.X) * CoarseVoxelD,
					static_cast<double>(Vertex.Local.Y) * CoarseVoxelD,
					static_cast<double>(Vertex.Local.Z) * CoarseVoxelD);

				// LOD material selection: use the full-resolution sample of this coarse cell that lies
				// closest to the iso-surface. Coarse node materials alone misclassify thin topsoil/ore
				// layers and produce patchworks of stone-coloured triangles at distance.
				if (S > 1)
				{
					int32 BestAbs = MAX_int32;
					uint8 BestMat = Vertex.Material;
					const int32 GX0Cell = CX * S;
					const int32 GY0Cell = CY * S;
					const int32 GZ0Cell = CZ * S;
					for (int32 OZ = 0; OZ < S; ++OZ)
					{
						const int32 SZ = GZ0Cell + OZ + 1;
						if (SZ < 0 || SZ >= D)
						{
							continue;
						}
						for (int32 OY = 0; OY < S; ++OY)
						{
							const int32 SY = GY0Cell + OY + 1;
							if (SY < 0 || SY >= D)
							{
								continue;
							}
							for (int32 OX = 0; OX < S; ++OX)
							{
								const int32 SX = GX0Cell + OX + 1;
								if (SX < 0 || SX >= D)
								{
									continue;
								}
								const int32 SampleIdx = Data.Index(SX, SY, SZ);
								const int16 SampleSdf = Data.Sdf[SampleIdx];
								const uint8 SampleMat = Data.Material[SampleIdx];
								if (SampleSdf < 0 && SampleMat != static_cast<uint8>(EExoMaterial::Air))
								{
									const int32 AbsSdf = FMath::Abs(static_cast<int32>(SampleSdf));
									if (AbsSdf < BestAbs)
									{
										BestAbs = AbsSdf;
										BestMat = SampleMat;
									}
								}
							}
						}
					}
					Vertex.Material = BestMat;
				}

				CellVerts[CellSlotIndex(CellSide, CX, CY, CZ)] = Vertex;
			}
		}
	}

	// ------------------------------------------------------------------------------------------
	// Stage 3 wetness mask (UV2). Baseline hydrology is a pure deterministic function of
	// (WorldSeed, world position) with a thread-safe tile cache, so it is safe to evaluate here
	// in background chunk jobs. Wetness is static per vertex: digging re-meshes and refreshes it,
	// live water level changes are rendered by the water surface actor (see WATER_TERRAIN_INTERACTION.md).
	// ------------------------------------------------------------------------------------------
	const bool bComputeWetnessUV2 = CVarWaterUV2Wetness.GetValueOnAnyThread() != 0;
	double WetnessSeconds = 0.0;
	int32 WetnessVertices = 0;
	int32 WetVertices = 0; // vertices that ended up with wetness > 0 or submergedDepth > 0
	// Baseline free-surface elevation cache keyed by 1 m hydrology column (cell X, cell Y): several
	// vertices per column (surface, walls, cave roofs) share the same water surface, so this cuts
	// GetBaselineSurfaceZ calls on steep terrain and caves.
	TMap<uint64, float> ColumnSurfaceZCache;
	ColumnSurfaceZCache.Reserve(FMath::Min(M * M + 64, 4096));

	auto QueryWetnessUV2 = [&](const FVector& Pos, uint8 Material) -> FVector2D
	{
		if (!bComputeWetnessUV2 || !UsesWetnessShading(Material) || Data.WorldSeed == 0)
		{
			return FVector2D(0.0, 0.0);
		}
		const double StartWet = FPlatformTime::Seconds();
		const float WX = static_cast<float>(Pos.X);
		const float WY = static_cast<float>(Pos.Y);
		const float WZ = static_cast<float>(Pos.Z);

		const int32 CellX = FMath::FloorToInt(WX / ExoWater::CellSizeCm);
		const int32 CellY = FMath::FloorToInt(WY / ExoWater::CellSizeCm);
		const uint64 ColumnKey = (static_cast<uint64>(static_cast<uint32>(CellX)) << 32) | static_cast<uint64>(static_cast<uint32>(CellY));
		float* CachedSurfaceZ = ColumnSurfaceZCache.Find(ColumnKey);
		if (!CachedSurfaceZ)
		{
			CachedSurfaceZ = &ColumnSurfaceZCache.Add(ColumnKey, ExoHydrology::GetBaselineSurfaceZ(Data.WorldSeed, WX, WY));
		}
		const float SurfaceZ = *CachedSurfaceZ;

		// Submerged depth: 0..1 over the first metre below the baseline free surface (-1e9 = dry column).
		float Submerged = 0.0f;
		if (SurfaceZ > -1.0e8f)
		{
			Submerged = FMath::Clamp((SurfaceZ - WZ) / ExoWater::CellSizeCm, 0.0f, 1.0f);
		}

		float Wetness = ExoHydrology::GetBaselineWetness(Data.WorldSeed, WX, WY, WZ);
		Wetness = FMath::IsFinite(Wetness) ? FMath::Clamp(Wetness, 0.0f, 1.0f) : 0.0f;

		WetnessSeconds += FPlatformTime::Seconds() - StartWet;
		++WetnessVertices;
		return FVector2D(Wetness, Submerged);
	};

	// ------------------------------------------------------------------------------------------
	// Per-section vertex maps (lazily allocated for materials that actually receive triangles).
	// ------------------------------------------------------------------------------------------
	TArray<int32> SectionMaps[MaxMaterials];
	TArray<FGlobalTri> GlobalTris;
	GlobalTris.Reserve(M * M * 4 + 16);

	auto GetOrAddSectionVertex = [&](int32 Section, int32 Slot) -> int32
	{
		TArray<int32>& Map = SectionMaps[Section];
		if (Map.Num() == 0)
		{
			Map.SetNumUninitialized(NumSlots);
			FMemory::Memset(Map.GetData(), 0xFF, static_cast<SIZE_T>(NumSlots) * sizeof(int32));
		}
		int32 Local = Map[Slot];
		if (Local < 0)
		{
			const FCellVertex& Vtx = CellVerts[Slot];
			FExoMeshSection& Sec = Out.Sections[Section];
			Local = Sec.Vertices.Num();
			Map[Slot] = Local;
			Sec.Vertices.Add(Vtx.Pos);
			Sec.Normals.Add(Vtx.Normal);
			Sec.UV0.Add(FVector2D((Vtx.Pos.X - Origin.X) * InvChunkSizeCm, (Vtx.Pos.Z - Origin.Z) * InvChunkSizeCm));
			// Shared ground-cover mask: UV1 = (Green, Dry). Only Soil/Sand can carry green
			// (ExoTurf returns 0 otherwise), so stone/ore/metals keep UV1 = (0, 0).
			const ExoTurf::FSample Turf = ExoTurf::SampleFromNormal(
				Data.WorldSeed,
				static_cast<float>(Vtx.Pos.X), static_cast<float>(Vtx.Pos.Y), static_cast<float>(Vtx.Pos.Z),
				Vtx.Normal, Vtx.Material);
			Sec.UV1.Add(FVector2D(Turf.Green, Turf.Dry));
			// Stage 3 wetness mask: UV2 = (Wetness, SubmergedDepth) for Soil/Sand/Stone, (0, 0) otherwise.
			const FVector2D WetUV = QueryWetnessUV2(Vtx.Pos, Vtx.Material);
			if (WetUV.X > 0.001f || WetUV.Y > 0.001f)
			{
				++WetVertices;
			}
			Sec.UV2.Add(WetUV);
			Sec.Colors.Add(FLinearColor(Vtx.AO, MicroVariation(Vtx.Pos), IsOreMaterial(Vtx.Material) ? 1.0f : 0.0f, 1.0f));
			Sec.Tangents.Add(MakeVertexTangent(Vtx.Normal));
		}
		return Local;
	};

	auto EmitTriangle = [&](int32 SlotA, int32 SlotB, int32 SlotC)
	{
		const FCellVertex& VA = CellVerts[SlotA];
		const FCellVertex& VB = CellVerts[SlotB];
		const FCellVertex& VC = CellVerts[SlotC];
		if (VA.Material >= MaxMaterials || VB.Material >= MaxMaterials || VC.Material >= MaxMaterials)
		{
			return; // a surrounding cell has no vertex (cannot happen for consistent sign data)
		}

		// Drop degenerate triangles (zero area) - they would be dropped by the PMC anyway.
		const FVector Face = FVector::CrossProduct(VC.Pos - VA.Pos, VB.Pos - VA.Pos);
		if (Face.SizeSquared() <= MinTriangleCrossSizeSq)
		{
			return;
		}

		// Majority vote of the three vertex materials; ties/three-way splits go to the first vertex.
		const uint8 MA = VA.Material, MB = VB.Material, MC = VC.Material;
		uint8 Section = (MB == MC) ? MB : MA;
		if (Section == static_cast<uint8>(EExoMaterial::Air) || Section >= MaxMaterials)
		{
			Section = static_cast<uint8>(EExoMaterial::Stone);
		}

		const int32 Sec = static_cast<int32>(Section);
		const int32 IA = GetOrAddSectionVertex(Sec, SlotA);
		const int32 IB = GetOrAddSectionVertex(Sec, SlotB);
		const int32 IC = GetOrAddSectionVertex(Sec, SlotC);
		FExoMeshSection& SecData = Out.Sections[Sec];
		SecData.Triangles.Add(IA);
		SecData.Triangles.Add(IB);
		SecData.Triangles.Add(IC);

		FGlobalTri Tri;
		Tri.Slot[0] = SlotA; Tri.Slot[1] = SlotB; Tri.Slot[2] = SlotC;
		Tri.Section = Sec;
		GlobalTris.Add(Tri);
	};

	// ------------------------------------------------------------------------------------------
	// Quad emission. Every global lattice vertex (i,j,k) is "emitted" by the chunk that contains
	// it, i.e. i,j,k in [0, M-1]. That chunk owns the four cells around each of the three edges
	// leaving the vertex: cell coordinates in [-1, M-1] (the -1 ring is the ghost ring computed
	// above). Each grid edge of the world is therefore emitted exactly once, quads crossing a
	// chunk border are owned by the chunk on the + side (which computes the neighbour-side cell
	// from its ghost ring), no gaps and no duplicate faces.
	//
	// Winding: Unreal front faces are clockwise when seen from the front, i.e. triangle (A,B,C)
	// with vertices in clockwise order. The quad orders below are derived so that the front face
	// (cross(C-A, B-A)) points towards AIR (positive SDF) for both triangles of the quad.
	// ------------------------------------------------------------------------------------------
	for (int32 I = 0; I < M; ++I)
	{
		for (int32 J = 0; J < M; ++J)
		{
			for (int32 Kz = 0; Kz < M; ++Kz)
			{
				const int32 NodeBase = (I + 1) * K2 + (J + 1) * K + (Kz + 1);
				const bool bSolid0 = NodeCmPtr[NodeBase] < 0.0f;

				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					// Sign at the far end of the edge leaving (I,J,Kz) along Axis.
					const int32 AxisStride = (Axis == 0) ? K2 : ((Axis == 1) ? K : 1);
					const bool bSolid1 = NodeCmPtr[NodeBase + AxisStride] < 0.0f;
					if (bSolid0 == bSolid1)
					{
						continue;
					}

					const int32 AxisB = (Axis + 1) % 3;
					const int32 AxisC = (Axis + 2) % 3;

					// Cell coordinates of the four cells around the edge, ordered as
					// V(b-, c-), V(b-, c+), V(b+, c+), V(b+, c-).
					int32 Q[4][3];
					for (int32 Corner = 0; Corner < 4; ++Corner)
					{
						Q[Corner][0] = I; Q[Corner][1] = J; Q[Corner][2] = Kz;
					}
					// (b-, c-)
					Q[0][AxisB] -= 1; Q[0][AxisC] -= 1;
					// (b-, c+)
					Q[1][AxisB] -= 1;
					// (b+, c+)
					// (b+, c-) = Q[3]
					Q[3][AxisC] -= 1;

					int32 Slots[4];
					for (int32 Corner = 0; Corner < 4; ++Corner)
					{
						Slots[Corner] = CellSlotIndex(CellSide, Q[Corner][0], Q[Corner][1], Q[Corner][2]);
					}

					// bSolid0 && !bSolid1: solid at the near node, air at the far node -> air lies on
					// the +Axis side -> keep the +Axis-facing order. Otherwise air is on -Axis and
					// the quad is emitted with reversed winding.
					int32 Order[4] = { 0, 1, 2, 3 };
					if (!(bSolid0 && !bSolid1))
					{
						Order[0] = 0; Order[1] = 3; Order[2] = 2; Order[3] = 1;
					}

					const int32 S0 = Slots[Order[0]];
					const int32 S1 = Slots[Order[1]];
					const int32 S2 = Slots[Order[2]];
					const int32 S3 = Slots[Order[3]];
					EmitTriangle(S0, S1, S2);
					EmitTriangle(S0, S2, S3);
				}
			}
		}
	}

	// ------------------------------------------------------------------------------------------
	// Skirts for LOD > 0: along every open boundary edge of the chunk mesh, extrude the boundary
	// vertices into the solid (-normal) and close the gap with a quad. Front faces point away from
	// the chunk interior so the skirt is visible through T-junction cracks from the air side.
	// ------------------------------------------------------------------------------------------
	if (bAddSkirts && S > 1 && GlobalTris.Num() > 0)
	{
		const float SkirtDrop = FMath::Max(SkirtMinDropCm, SkirtDropCoarseVoxels * CoarseVoxel);

		TMap<uint64, int32> EdgeUseCount;
		EdgeUseCount.Reserve(GlobalTris.Num() * 3);
		for (const FGlobalTri& Tri : GlobalTris)
		{
			for (int32 E = 0; E < 3; ++E)
			{
				const int32 A = Tri.Slot[E];
				const int32 B = Tri.Slot[(E + 1) % 3];
				const uint64 Key = (static_cast<uint64>(static_cast<uint32>(FMath::Min(A, B))) << 32) | static_cast<uint64>(static_cast<uint32>(FMath::Max(A, B)));
				EdgeUseCount.FindOrAdd(Key)++;
			}
		}

		auto AddExtrudedVertex = [&](int32 Section, int32 SourceIndex, const FVector& Offset) -> int32
		{
			FExoMeshSection& Sec = Out.Sections[Section];
			// Copy by value: Add() may reallocate the arrays.
			const FVector P = Sec.Vertices[SourceIndex];
			const FVector N = Sec.Normals[SourceIndex];
			const FVector2D UV = Sec.UV0[SourceIndex];
			// Skirt vertices inherit the source vertex's ground-cover mask (same material/normal,
			// only shifted down along -Normal), so LOD cracks show a continuous turf edge.
			const FVector2D UV1 = Sec.UV1.IsValidIndex(SourceIndex) ? Sec.UV1[SourceIndex] : FVector2D(0.0, 0.0);
			// Skirt vertices inherit the source vertex's wetness mask too (same world XY column and
			// material, only shifted along -Normal), so LOD cracks keep a continuous wet bank.
			const FVector2D UV2 = Sec.UV2.IsValidIndex(SourceIndex) ? Sec.UV2[SourceIndex] : FVector2D(0.0, 0.0);
			const FLinearColor Color = Sec.Colors[SourceIndex];
			const FProcMeshTangent Tangent = Sec.Tangents[SourceIndex];
			const int32 NewIndex = Sec.Vertices.Num();
			Sec.Vertices.Add(P + Offset);
			Sec.Normals.Add(N);
			Sec.UV0.Add(UV);
			Sec.UV1.Add(UV1);
			Sec.UV2.Add(UV2);
			Sec.Colors.Add(Color);
			Sec.Tangents.Add(Tangent);
			return NewIndex;
		};

		for (const FGlobalTri& Tri : GlobalTris)
		{
			const int32 Sec = Tri.Section;
			for (int32 E = 0; E < 3; ++E)
			{
				const int32 SA = Tri.Slot[E];
				const int32 SB = Tri.Slot[(E + 1) % 3];
				const uint64 Key = (static_cast<uint64>(static_cast<uint32>(FMath::Min(SA, SB))) << 32) | static_cast<uint64>(static_cast<uint32>(FMath::Max(SA, SB)));
				const int32* UseCount = EdgeUseCount.Find(Key);
				if (UseCount == nullptr || *UseCount != 1)
				{
					continue; // interior edge shared by two triangles
				}

				const int32 IA = GetOrAddSectionVertex(Sec, SA);
				const int32 IB = GetOrAddSectionVertex(Sec, SB);
				FExoMeshSection& SecData = Out.Sections[Sec];
				const FVector NA = SecData.Normals[IA];
				const FVector NB = SecData.Normals[IB];
				const int32 IA2 = AddExtrudedVertex(Sec, IA, -NA * SkirtDrop);
				const int32 IB2 = AddExtrudedVertex(Sec, IB, -NB * SkirtDrop);

				// The main triangle contains the directed boundary edge A -> B. Continuing the surface
				// over that edge gives the quad (B, A, A', B'), i.e. triangles (B,A,A') and (B,A',B').
				SecData.Triangles.Add(IB); SecData.Triangles.Add(IA); SecData.Triangles.Add(IA2);
				SecData.Triangles.Add(IB); SecData.Triangles.Add(IA2); SecData.Triangles.Add(IB2);
			}
		}
	}

	// ------------------------------------------------------------------------------------------
	// Totals, bounds and stats.
	// ------------------------------------------------------------------------------------------
	FBox Bounds(ForceInit);
	int32 TotalVertices = 0;
	int32 TotalTriangles = 0;
	int32 UsedSections = 0;
	for (const FExoMeshSection& Sec : Out.Sections)
	{
		const int32 NumVerts = Sec.Vertices.Num();
		const int32 NumTris = Sec.Triangles.Num() / 3;
		if (NumVerts == 0 || NumTris == 0)
		{
			continue;
		}
		for (int32 I = 0; I < NumVerts; ++I)
		{
			Bounds += Sec.Vertices[I];
		}
		TotalVertices += NumVerts;
		TotalTriangles += NumTris;
		++UsedSections;
	}

	if (TotalTriangles > 0)
	{
		Out.Bounds = Bounds;
	}
	Out.NumVertices = TotalVertices;
	Out.NumTriangles = TotalTriangles;
	Out.LOD = LODForStride(S);
	Out.Stride = S;
	// The mesh carries collision-capable triangles. Whether a component actually gets collision
	// is the caller's per-LOD policy (ApplyMesh(..., bCreateCollision)); e.g. LOD 1 can collide when
	// bCollideWithLOD1 is enabled (its hidden skirt triangles are part of the complex trimesh then).
	Out.bHasCollision = (TotalTriangles > 0);

	if (OutStats)
	{
		OutStats->MeshingMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		OutStats->Vertices = TotalVertices;
		OutStats->Triangles = TotalTriangles;
		OutStats->Sections = UsedSections;
		OutStats->WetnessMs = WetnessSeconds * 1000.0;
		OutStats->WetnessVertices = WetnessVertices;
		if (WetnessVertices > 0)
		{
			UE_LOG(LogExoVoxel, Verbose, TEXT("Mesh UV2 wetness: stride %d, %d/%d verts queried, %d wet, %.2f ms of %.2f ms total meshing"),
				S, WetnessVertices, TotalVertices, WetVertices, OutStats->WetnessMs, OutStats->MeshingMs);
		}
	}
}
