#include "Voxel/ExoVoxelData.h"

namespace
{
	/** SDF storage is 1/256 m per unit -> 0.390625 cm per unit. (Unique name: unity builds merge TUs.) */
	constexpr float GVoxelDataCmPerSdfUnit = 100.0f / ExoWorldConst::SdfUnitsPerMeter;

	FORCEINLINE double SignNotZero(double Value)
	{
		return (Value > 0.0) ? 1.0 : ((Value < 0.0) ? -1.0 : 0.0);
	}

	/** Normalises the op axis; a degenerate axis falls back to straight down (the FExoDigOp default). */
	FORCEINLINE FVector NormalizedOpAxis(const FVector& Axis)
	{
		const double LenSq = Axis.SizeSquared();
		if (LenSq > 1e-12)
		{
			return Axis / FMath::Sqrt(LenSq);
		}
		return FVector(0.0, 0.0, -1.0);
	}

	/**
	 * World-space description of a dig / fill volume.
	 *  - Sphere / FillSphere:       Tail == Head == Center, radius R.
	 *  - Capsule / FillCapsule:     Tail = Center - Axis*L/2, Head = Center + Axis*L/2, radius R at both ends.
	 *  - Directional: rounded cone (teardrop). Head = Center + Axis*L/2 has radius R, the tail
	 *                 (Center - Axis*L/2) has radius 0.35R when Length >= 0.65R; for shorter
	 *                 shapes the taper is reduced to min(0.65R, 0.9L) so the cone stays valid
	 *                 (Length == 0 degenerates to a sphere of radius R).
	 */
	struct FDigShapeGeometry
	{
		FVector Tail = FVector::ZeroVector;
		FVector Head = FVector::ZeroVector;
		double TailRadius = 0.0;
		double HeadRadius = 0.0;
		EExoDigProfile Profile = EExoDigProfile::Sphere;
	};

	FDigShapeGeometry MakeDigShapeGeometry(const FExoDigOp& Op)
	{
		FDigShapeGeometry G;
		G.Profile = Op.GetProfile();
		const double Radius = FMath::Max(0.0, static_cast<double>(Op.RadiusCm));
		const double Length = FMath::Max(0.0, static_cast<double>(Op.LengthCm));
		const FVector Axis = NormalizedOpAxis(Op.Axis);
		const FVector Half = Axis * (Length * 0.5);

		switch (G.Profile)
		{
		case EExoDigProfile::Capsule:
		case EExoDigProfile::FillCapsule:
			G.Tail = Op.Center - Half;
			G.Head = Op.Center + Half;
			G.TailRadius = Radius;
			G.HeadRadius = Radius;
			break;
		case EExoDigProfile::Directional:
			G.Tail = Op.Center - Half;
			G.Head = Op.Center + Half;
			G.HeadRadius = Radius;
			G.TailRadius = Radius - FMath::Min(0.65 * Radius, 0.9 * Length);
			break;
		case EExoDigProfile::Sphere:
		case EExoDigProfile::FillSphere:
		default:
			G.Tail = G.Head = Op.Center;
			G.TailRadius = Radius;
			G.HeadRadius = Radius;
			break;
		}
		return G;
	}
}

void FExoChunkData::Allocate(int32 InCells, float InVoxelSizeCm)
{
	Cells = FMath::Max(0, InCells);
	VoxelSizeCm = (InVoxelSizeCm > 0.0f) ? InVoxelSizeCm : ExoWorldConst::DefaultVoxelSizeCm;

	const int32 D = Dim();
	const int32 Total = (Cells > 0) ? (D * D * D) : 0;
	Sdf.SetNumUninitialized(Total);
	Material.SetNumUninitialized(Total);
	if (Total > 0)
	{
		// Units 0 == surface; Air everywhere until the generator fills the grid.
		FMemory::Memzero(Sdf.GetData(), static_cast<SIZE_T>(Total) * sizeof(int16));
		FMemory::Memset(Material.GetData(), static_cast<uint8>(EExoMaterial::Air), static_cast<SIZE_T>(Total) * sizeof(uint8));
	}
}

FVector FExoChunkData::GetOriginCm() const
{
	const double ChunkSizeCm = static_cast<double>(Cells) * static_cast<double>(VoxelSizeCm);
	return FVector(static_cast<double>(Coord.X) * ChunkSizeCm,
		static_cast<double>(Coord.Y) * ChunkSizeCm,
		static_cast<double>(Coord.Z) * ChunkSizeCm);
}

FVector FExoChunkData::GetSampleWorldPosCm(int32 X, int32 Y, int32 Z) const
{
	const double V = static_cast<double>(VoxelSizeCm);
	const FVector Origin = GetOriginCm();
	return FVector(Origin.X + static_cast<double>(X - 1) * V,
		Origin.Y + static_cast<double>(Y - 1) * V,
		Origin.Z + static_cast<double>(Z - 1) * V);
}

FVector FExoChunkData::GetCellCenterWorldCm(int32 X, int32 Y, int32 Z) const
{
	const double V = static_cast<double>(VoxelSizeCm);
	const FVector Origin = GetOriginCm();
	return FVector(Origin.X + (static_cast<double>(X) + 0.5) * V,
		Origin.Y + (static_cast<double>(Y) + 0.5) * V,
		Origin.Z + (static_cast<double>(Z) + 0.5) * V);
}

float FExoChunkData::SampleSdfCm(const FVector& WorldPosCm) const
{
	if (!IsAllocated())
	{
		return 0.0f;
	}

	const int32 D = Dim();
	const double V = static_cast<double>(VoxelSizeCm);
	const FVector Origin = GetOriginCm();
	const double InvV = 1.0 / V;
	const double MaxIndex = static_cast<double>(D - 1);

	// Continuous sample-index coordinates: index i is at world (i - 1) * V relative to the origin.
	const double FX = FMath::Clamp((WorldPosCm.X - Origin.X) * InvV + 1.0, 0.0, MaxIndex);
	const double FY = FMath::Clamp((WorldPosCm.Y - Origin.Y) * InvV + 1.0, 0.0, MaxIndex);
	const double FZ = FMath::Clamp((WorldPosCm.Z - Origin.Z) * InvV + 1.0, 0.0, MaxIndex);

	const int32 X0 = FMath::Min(static_cast<int32>(FX), D - 2);
	const int32 Y0 = FMath::Min(static_cast<int32>(FY), D - 2);
	const int32 Z0 = FMath::Min(static_cast<int32>(FZ), D - 2);
	const float TX = static_cast<float>(FX - static_cast<double>(X0));
	const float TY = static_cast<float>(FY - static_cast<double>(Y0));
	const float TZ = static_cast<float>(FZ - static_cast<double>(Z0));

	const int32 D2 = D * D;
	const int32 Base = X0 * D2 + Y0 * D + Z0;
	const int32 StepX = D2;
	const int32 StepY = D;

	const int16* S = Sdf.GetData();
	const float C000 = static_cast<float>(S[Base]);
	const float C001 = static_cast<float>(S[Base + 1]);
	const float C010 = static_cast<float>(S[Base + StepY]);
	const float C011 = static_cast<float>(S[Base + StepY + 1]);
	const float C100 = static_cast<float>(S[Base + StepX]);
	const float C101 = static_cast<float>(S[Base + StepX + 1]);
	const float C110 = static_cast<float>(S[Base + StepX + StepY]);
	const float C111 = static_cast<float>(S[Base + StepX + StepY + 1]);

	const float C00 = FMath::Lerp(C000, C001, TZ);
	const float C01 = FMath::Lerp(C010, C011, TZ);
	const float C10 = FMath::Lerp(C100, C101, TZ);
	const float C11 = FMath::Lerp(C110, C111, TZ);
	const float C0 = FMath::Lerp(C00, C01, TY);
	const float C1 = FMath::Lerp(C10, C11, TY);
	return FMath::Lerp(C0, C1, TX) * GVoxelDataCmPerSdfUnit;
}

int32 FExoChunkData::NearestIndexForWorldCm(const FVector& WorldPosCm, int32& OutX, int32& OutY, int32& OutZ) const
{
	if (!IsAllocated())
	{
		OutX = OutY = OutZ = 0;
		return INDEX_NONE;
	}

	const int32 D = Dim();
	const int32 MaxIndex = D - 1;
	const double V = static_cast<double>(VoxelSizeCm);
	const FVector Origin = GetOriginCm();

	OutX = FMath::Clamp(FMath::RoundToInt32((WorldPosCm.X - Origin.X) / V) + 1, 0, MaxIndex);
	OutY = FMath::Clamp(FMath::RoundToInt32((WorldPosCm.Y - Origin.Y) / V) + 1, 0, MaxIndex);
	OutZ = FMath::Clamp(FMath::RoundToInt32((WorldPosCm.Z - Origin.Z) / V) + 1, 0, MaxIndex);
	return Index(OutX, OutY, OutZ);
}

uint8 FExoChunkData::GetMaterialAtWorldCm(const FVector& WorldPosCm) const
{
	int32 X = 0, Y = 0, Z = 0;
	const int32 I = NearestIndexForWorldCm(WorldPosCm, X, Y, Z);
	return Material.IsValidIndex(I) ? Material[I] : static_cast<uint8>(EExoMaterial::Air);
}

int32 FExoChunkData::CountSolidSamples() const
{
	const int16* Data = Sdf.GetData();
	const int32 Num = Sdf.Num();
	int32 Count = 0;
	for (int32 I = 0; I < Num; ++I)
	{
		Count += (Data[I] < 0) ? 1 : 0;
	}
	return Count;
}

float FExoVoxelOps::DigShapeSignedDistanceCm(const FVector& PointCm, const FExoDigOp& Op)
{
	const FDigShapeGeometry G = MakeDigShapeGeometry(Op);
	if (G.HeadRadius <= 0.0 && G.TailRadius <= 0.0)
	{
		return -1.0f;
	}

	const FVector BA = G.Head - G.Tail;
	const double L2 = BA.SizeSquared();

	if (G.Profile == EExoDigProfile::Capsule || G.Profile == EExoDigProfile::FillCapsule)
	{
		if (L2 <= 1e-9)
		{
			return static_cast<float>(G.HeadRadius - FVector::Dist(PointCm, G.Head));
		}
		const double T = FMath::Clamp(FVector::DotProduct(PointCm - G.Tail, BA) / L2, 0.0, 1.0);
		const FVector Closest = G.Tail + BA * T;
		return static_cast<float>(G.HeadRadius - FVector::Dist(PointCm, Closest));
	}

	if (G.Profile == EExoDigProfile::Directional && L2 > 1e-9)
	{
		// Exact signed distance of a rounded cone (Inigo Quilez), negated so it is positive inside.
		// Tail sphere: radius R1 at G.Tail, head sphere: radius R2 at G.Head. The radius rule above
		// guarantees |R1 - R2| <= 0.9 * Length, so A2 = L2 - (R1 - R2)^2 is strictly positive.
		const double R1 = G.TailRadius;
		const double R2 = G.HeadRadius;
		const double RR = R1 - R2;
		const double A2 = L2 - RR * RR;
		const double IL2 = 1.0 / L2;
		const FVector PA = PointCm - G.Tail;
		const double Y = FVector::DotProduct(PA, BA);
		const double Z = Y - L2;
		const FVector XV = PA * L2 - BA * Y;
		const double X2 = XV.SizeSquared();
		const double Y2 = Y * Y * L2;
		const double Z2 = Z * Z * L2;
		const double K = SignNotZero(RR) * RR * RR * X2;

		double SolidDistance;
		if (SignNotZero(Z) * A2 * Z2 > K)
		{
			SolidDistance = FMath::Sqrt(X2 + Z2) * IL2 - R2;
		}
		else if (SignNotZero(Y) * A2 * Y2 < K)
		{
			SolidDistance = FMath::Sqrt(X2 + Y2) * IL2 - R1;
		}
		else
		{
			SolidDistance = (FMath::Sqrt(X2 * A2 * IL2) + Y * RR) * IL2 - R1;
		}
		return static_cast<float>(-SolidDistance);
	}

	// Sphere (and degenerate Capsule / Directional with zero length).
	return static_cast<float>(G.HeadRadius - FVector::Dist(PointCm, G.Head));
}

void FExoVoxelOps::GetDigBoundsCm(const FExoDigOp& Op, FVector& OutMinCm, FVector& OutMaxCm)
{
	const FDigShapeGeometry G = MakeDigShapeGeometry(Op);
	const double R = FMath::Max(G.TailRadius, G.HeadRadius);
	OutMinCm = FVector(FMath::Min(G.Tail.X, G.Head.X) - R, FMath::Min(G.Tail.Y, G.Head.Y) - R, FMath::Min(G.Tail.Z, G.Head.Z) - R);
	OutMaxCm = FVector(FMath::Max(G.Tail.X, G.Head.X) + R, FMath::Max(G.Tail.Y, G.Head.Y) + R, FMath::Max(G.Tail.Z, G.Head.Z) + R);

	// Conservative padding of one default sample so chunks whose ghost/sample lattice touches the
	// carved volume are considered dirty. Any positive padding keeps the bounds conservative.
	const double Pad = static_cast<double>(ExoWorldConst::DefaultVoxelSizeCm) + 2.0;
	OutMinCm.X -= Pad; OutMinCm.Y -= Pad; OutMinCm.Z -= Pad;
	OutMaxCm.X += Pad; OutMaxCm.Y += Pad; OutMaxCm.Z += Pad;
}

namespace
{
	/** Stage 4 removed-material capture (per-thread so background generation jobs never mix with the game thread). */
	thread_local bool GVoxelRemovedCaptureActive = false;
	thread_local int32 GVoxelRemovedCaptureCounts[16] = {};
	constexpr int32 GVoxelRemovedMaterialSlots = 16;

	FORCEINLINE void CountRemovedSample(uint8 Material, int32* OutRemovedByMaterial)
	{
		if (Material >= static_cast<uint8>(GVoxelRemovedMaterialSlots))
		{
			return;
		}
		if (OutRemovedByMaterial)
		{
			++OutRemovedByMaterial[Material];
		}
		if (GVoxelRemovedCaptureActive)
		{
			++GVoxelRemovedCaptureCounts[Material];
		}
	}
}

void FExoVoxelOps::BeginRemovedCountCapture()
{
	GVoxelRemovedCaptureActive = true;
	FMemory::Memzero(GVoxelRemovedCaptureCounts, sizeof(GVoxelRemovedCaptureCounts));
}

void FExoVoxelOps::EndRemovedCountCapture(int32 OutCounts[16])
{
	GVoxelRemovedCaptureActive = false;
	if (OutCounts)
	{
		for (int32 I = 0; I < GVoxelRemovedMaterialSlots; ++I)
		{
			OutCounts[I] = GVoxelRemovedCaptureCounts[I];
		}
	}
	FMemory::Memzero(GVoxelRemovedCaptureCounts, sizeof(GVoxelRemovedCaptureCounts));
}

bool FExoVoxelOps::ApplyDigOp(FExoChunkData& Data, const FExoDigOp& Op, int32* OutRemovedByMaterial)
{
	if (OutRemovedByMaterial)
	{
		FMemory::Memzero(OutRemovedByMaterial, GVoxelRemovedMaterialSlots * sizeof(int32));
	}
	if (!Data.IsAllocated() || !(Op.RadiusCm > 0.0f))
	{
		return false;
	}

	FVector BoundsMin, BoundsMax;
	GetDigBoundsCm(Op, BoundsMin, BoundsMax);

	const int32 D = Data.Dim();
	const double V = static_cast<double>(Data.VoxelSizeCm);
	const FVector Origin = Data.GetOriginCm();

	// Sample index i sits at world (i - 1) * V + Origin, so i = (world - Origin) / V + 1.
	// The bounds are already padded by one default sample; rounding outwards keeps every sample
	// inside the padded box and therefore every sample inside the carved shape.
	const int32 X0 = FMath::Clamp(FMath::FloorToInt32((BoundsMin.X - Origin.X) / V) + 1, 0, D - 1);
	const int32 X1 = FMath::Clamp(FMath::CeilToInt32((BoundsMax.X - Origin.X) / V) + 1, 0, D - 1);
	const int32 Y0 = FMath::Clamp(FMath::FloorToInt32((BoundsMin.Y - Origin.Y) / V) + 1, 0, D - 1);
	const int32 Y1 = FMath::Clamp(FMath::CeilToInt32((BoundsMax.Y - Origin.Y) / V) + 1, 0, D - 1);
	const int32 Z0 = FMath::Clamp(FMath::FloorToInt32((BoundsMin.Z - Origin.Z) / V) + 1, 0, D - 1);
	const int32 Z1 = FMath::Clamp(FMath::CeilToInt32((BoundsMax.Z - Origin.Z) / V) + 1, 0, D - 1);
	if (X0 > X1 || Y0 > Y1 || Z0 > Z1)
	{
		return false;
	}

	const int32 NumX = X1 - X0 + 1;
	const int32 NumY = Y1 - Y0 + 1;
	const int32 NumZ = Z1 - Z0 + 1;

	// Precompute world coordinates of the touched lattice lines (avoids repeated int->double work).
	TArray<double, TInlineAllocator<40>> WorldX;
	TArray<double, TInlineAllocator<40>> WorldY;
	TArray<double, TInlineAllocator<40>> WorldZ;
	WorldX.SetNumUninitialized(NumX);
	WorldY.SetNumUninitialized(NumY);
	WorldZ.SetNumUninitialized(NumZ);
	for (int32 I = 0; I < NumX; ++I) { WorldX[I] = Origin.X + static_cast<double>(X0 + I - 1) * V; }
	for (int32 I = 0; I < NumY; ++I) { WorldY[I] = Origin.Y + static_cast<double>(Y0 + I - 1) * V; }
	for (int32 I = 0; I < NumZ; ++I) { WorldZ[I] = Origin.Z + static_cast<double>(Z0 + I - 1) * V; }

	int16* SdfData = Data.Sdf.GetData();
	uint8* MatData = Data.Material.GetData();
	const int32 D2 = D * D;
	const bool bFill = Op.IsFillProfile();
	int32 NumChanged = 0;

	for (int32 IX = 0; IX < NumX; ++IX)
	{
		const double WX = WorldX[IX];
		for (int32 IY = 0; IY < NumY; ++IY)
		{
			const double WY = WorldY[IY];
			const int32 RowBase = (X0 + IX) * D2 + (Y0 + IY) * D;
			FVector P(WX, WY, WorldZ[0]);
			// The loop over Z keeps P.X / P.Y fixed; only Z changes per sample.
			for (int32 IZ = 0; IZ < NumZ; ++IZ)
			{
				P.Z = WorldZ[IZ];
				const float ShapeDistanceCm = DigShapeSignedDistanceCm(P, Op);
				if (!(ShapeDistanceCm > 0.0f))
				{
					// Outside (or on the boundary of) the shaped volume: never touched. This keeps
					// both cuts and fills strictly monotonic and avoids rounding drift outside the shape.
					continue;
				}

				const int32 SampleIndex = RowBase + (Z0 + IZ);
				const int16 OldSdf = SdfData[SampleIndex];
				if (bFill)
				{
					// Additive fill: move the SDF toward solid, symmetric to digging. CmToUnits clamps
					// to +/-MaxAbsSdf, so the negation cannot overflow int16. Solid only grows
					// (min), so replaying the same op is idempotent.
					const int16 ShapeSdf = ExoSdf::CmToUnits(ShapeDistanceCm);
					const int16 FillSdf = static_cast<int16>(-ShapeSdf);
					if (FillSdf < OldSdf)
					{
						SdfData[SampleIndex] = FillSdf;
						if (FillSdf < 0 && OldSdf >= 0)
						{
							// Newly solidified sample: Soil. Samples that were already solid keep
							// their original material (Stone/Sand/ore/Soil).
							MatData[SampleIndex] = static_cast<uint8>(EExoMaterial::Soil);
						}
						++NumChanged;
					}
					continue;
				}

				const int16 DigSdf = ExoSdf::CmToUnits(ShapeDistanceCm);
				if (DigSdf > OldSdf)
				{
					const uint8 OldMaterial = MatData[SampleIndex];
					SdfData[SampleIndex] = DigSdf;
					if (DigSdf >= 0)
					{
						MatData[SampleIndex] = static_cast<uint8>(EExoMaterial::Air);
						if (OldSdf < 0)
						{
							// This solid sample just became air: count it for the Stage 4 resource yield.
							CountRemovedSample(OldMaterial, OutRemovedByMaterial);
						}
					}
					++NumChanged;
				}
			}
		}
	}

	return NumChanged > 0;
}
