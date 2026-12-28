#include "Geology/ExoGeologyModel.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Geology/ExoGeologyInternal.h"

// =====================================================================================================================
// ExoWorld geology model
//
// Two independent layers, both pure functions of seed + world position (+ terrain context for lithology):
//
//  1. Matrix lithology (ClassifyMatrix): soil / sand / stone from depth, moisture, slope, mountain and sand masks,
//     with a low-frequency 3D warp so layer boundaries undulate naturally.
//
//  2. Ore bodies (SampleOre): a world-aligned grid of 24 m cubic "prospect cells". Each cell deterministically picks at
//     most one ore type (probability-weighted) and, if picked, hosts one fully three-dimensional deposit whose geometry
//     is generated procedurally from a per-cell seed: warped ellipsoid pods, polyline veins, disseminated clusters or
//     crystalline geodes. A sample is tested against the 3x3x3 cells around it so bodies cross cell boundaries without
//     seams. Everything is derived from (seed, cell, registry definitions); a per-thread direct-mapped cache of
//     prospect summaries keeps the cost near zero for the vast majority of samples.
//
// No heap allocations, no static mutable state (thread_local cache only), safe for concurrent worker threads.
// =====================================================================================================================

namespace EGI = ExoGeologyInternal;

namespace
{
	// -----------------------------------------------------------------------------------------------------------------
	// Tunables
	// -----------------------------------------------------------------------------------------------------------------

	constexpr int32 kGeoNumOres = EGI::NumOres;
	constexpr float kGeoCellM = EGI::ProspectCellSizeMeters;            // 24 m
	constexpr float kGeoCenterMarginXY = 0.12f;                         // fraction of a cell kept free around a deposit centre
	constexpr float kGeoCenterMarginZ = 0.10f;
	constexpr float kGeoMinCenterMarginMeters = 0.10f * kGeoCellM;         // 2.4 m: smallest centre-to-cell-face distance
	constexpr float kGeoMinBuriedMeters = 1.5f;                         // ore is never generated closer than this to the surface
	constexpr float kGeoMatrixFastStoneDepthMeters = 18.0f;             // below this depth the matrix is always stone
	constexpr float kGeoPotentialHaloMeters = 8.0f;                     // halo radius of QueryOrePotential around a deposit
	constexpr float kGeoPotentialCellReachMeters = 18.0f;               // generous upper bound for deposit reach from its cell

	constexpr int32 kGeoMaxVeinNodes = 5;                               // 2..4 segments -> 3..5 nodes
	constexpr int32 kGeoMaxSatellites = 10;                             // disseminated clusters reach 10 pods
	constexpr int32 kGeoMaxSpikes = 6;                                  // geode crystal spikes
	constexpr int32 kGeoCacheEntries = 128;                             // per-thread prospect summary cache (power of two)

	// Per-ore salts for the cell qualification hash. Any distinct odd-looking constants work; never change them
	// without bumping the world format, because ore placement would move.
	constexpr uint32 kGeoOreSalts[kGeoNumOres] =
	{
		0x1F3A5C71u, 0x2B7E1D93u, 0x3C9A4E25u, 0x4D2B6F87u, 0x5E8C0A39u, 0x6FA1B54Bu, 0x71B3C96Du
	};

	// -----------------------------------------------------------------------------------------------------------------
	// Small float vector (keeps SDF math in fp32 and free of implicit double/float conversions)
	// -----------------------------------------------------------------------------------------------------------------

	struct FGeoVec3
	{
		float X, Y, Z;

		FGeoVec3() : X(0.0f), Y(0.0f), Z(0.0f) {}
		FGeoVec3(float InX, float InY, float InZ) : X(InX), Y(InY), Z(InZ) {}
	};

	FORCEINLINE FGeoVec3 operator+(const FGeoVec3& A, const FGeoVec3& B) { return FGeoVec3(A.X + B.X, A.Y + B.Y, A.Z + B.Z); }
	FORCEINLINE FGeoVec3 operator-(const FGeoVec3& A, const FGeoVec3& B) { return FGeoVec3(A.X - B.X, A.Y - B.Y, A.Z - B.Z); }
	FORCEINLINE FGeoVec3 operator*(const FGeoVec3& A, float S) { return FGeoVec3(A.X * S, A.Y * S, A.Z * S); }
	FORCEINLINE FGeoVec3 operator*(float S, const FGeoVec3& A) { return FGeoVec3(A.X * S, A.Y * S, A.Z * S); }
	FORCEINLINE FGeoVec3 operator/(const FGeoVec3& A, float S) { const float Inv = 1.0f / S; return FGeoVec3(A.X * Inv, A.Y * Inv, A.Z * Inv); }
	FORCEINLINE float GeoDot(const FGeoVec3& A, const FGeoVec3& B) { return A.X * B.X + A.Y * B.Y + A.Z * B.Z; }
	FORCEINLINE float GeoLengthSq(const FGeoVec3& A) { return A.X * A.X + A.Y * A.Y + A.Z * A.Z; }
	FORCEINLINE float GeoLength(const FGeoVec3& A) { return FMath::Sqrt(GeoLengthSq(A)); }
	FORCEINLINE FGeoVec3 GeoCross(const FGeoVec3& A, const FGeoVec3& B) { return FGeoVec3(A.Y * B.Z - A.Z * B.Y, A.Z * B.X - A.X * B.Z, A.X * B.Y - A.Y * B.X); }

	FORCEINLINE FGeoVec3 GeoNormalizeOr(const FGeoVec3& V, const FGeoVec3& Fallback)
	{
		const float LenSq = GeoLengthSq(V);
		if (LenSq < 1.0e-8f)
		{
			return Fallback;
		}
		return V * (1.0f / FMath::Sqrt(LenSq));
	}

	FORCEINLINE FGeoVec3 GeoToMetres(const FVector& P)
	{
		return FGeoVec3(float(P.X) * 0.01f, float(P.Y) * 0.01f, float(P.Z) * 0.01f);
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Hashing and noise
	// -----------------------------------------------------------------------------------------------------------------

	FORCEINLINE uint64 GeoMix64(uint64 X)
	{
		X ^= X >> 33;
		X *= 0xff51afd7ed558ccdULL;
		X ^= X >> 33;
		X *= 0xc4ceb9fe1a85ec53ULL;
		X ^= X >> 33;
		return X;
	}

	/** Independent 64-bit hash of (seed, prospect cell, salt). */
	FORCEINLINE uint64 GeoHashCellOre(uint32 Seed, int32 CX, int32 CY, int32 CZ, uint32 Salt)
	{
		uint64 H = GeoMix64((uint64(Seed) << 32) ^ (uint64(Salt) * 0x9E3779B97F4A7C15ULL));
		H ^= uint64(uint32(CX)) * 0x517CC1B727220A95ULL;
		H ^= uint64(uint32(CY)) * 0x9E3779B97F4A7C15ULL;
		H ^= uint64(uint32(CZ)) * 0xBF58476D1CE4E5B9ULL;
		return GeoMix64(H);
	}

	FORCEINLINE float GeoHashToUnit(uint64 H)
	{
		return float(H >> 40) * (1.0f / 16777216.0f);
	}

	/** SplitMix64-based deterministic RNG used only while building a prospect summary. */
	struct FGeoRng
	{
		uint64 State;

		explicit FGeoRng(uint64 InSeed) : State(InSeed) {}

		FORCEINLINE uint32 NextU32()
		{
			State += 0x9E3779B97F4A7C15ULL;
			return uint32(GeoMix64(State) >> 32);
		}

		FORCEINLINE float Next01()
		{
			return float(NextU32() >> 8) * (1.0f / 16777216.0f);
		}

		FORCEINLINE float Range(float A, float B)
		{
			return A + (B - A) * Next01();
		}

		/** Inclusive integer range [A, B]. */
		FORCEINLINE int32 RangeInt(int32 A, int32 B)
		{
			const uint32 Span = uint32(B - A + 1);
			return A + int32(NextU32() % Span);
		}

		FORCEINLINE FGeoVec3 UnitVector()
		{
			const float Z = Range(-1.0f, 1.0f);
			const float Ang = Range(0.0f, 6.28318530718f);
			const float R = FMath::Sqrt(FMath::Max(0.0f, 1.0f - Z * Z));
			return FGeoVec3(R * FMath::Cos(Ang), R * FMath::Sin(Ang), Z);
		}
	};

	FORCEINLINE float GeoLatticeValue(int32 X, int32 Y, int32 Z, uint32 Salt)
	{
		uint32 H = uint32(X) * 0x8DA6B343u ^ uint32(Y) * 0xD8163841u ^ uint32(Z) * 0xCB1AB31Fu ^ Salt;
		H ^= H >> 15;
		H *= 0x2C1B3C6Du;
		H ^= H >> 12;
		H *= 0x297A2D39u;
		H ^= H >> 15;
		return float(H >> 8) * (1.0f / 8388608.0f) - 1.0f;   // [-1, 1)
	}

	/** Smooth 3D value noise in [-1, 1], wavelength 1 unit. */
	FORCEINLINE float GeoValueNoise3(const FGeoVec3& P, uint32 Salt)
	{
		const float Fx = FMath::FloorToFloat(P.X);
		const float Fy = FMath::FloorToFloat(P.Y);
		const float Fz = FMath::FloorToFloat(P.Z);
		const int32 Ix = int32(Fx);
		const int32 Iy = int32(Fy);
		const int32 Iz = int32(Fz);
		float Tx = P.X - Fx;
		float Ty = P.Y - Fy;
		float Tz = P.Z - Fz;
		Tx = Tx * Tx * (3.0f - 2.0f * Tx);
		Ty = Ty * Ty * (3.0f - 2.0f * Ty);
		Tz = Tz * Tz * (3.0f - 2.0f * Tz);

		const float C000 = GeoLatticeValue(Ix, Iy, Iz, Salt);
		const float C100 = GeoLatticeValue(Ix + 1, Iy, Iz, Salt);
		const float C010 = GeoLatticeValue(Ix, Iy + 1, Iz, Salt);
		const float C110 = GeoLatticeValue(Ix + 1, Iy + 1, Iz, Salt);
		const float C001 = GeoLatticeValue(Ix, Iy, Iz + 1, Salt);
		const float C101 = GeoLatticeValue(Ix + 1, Iy, Iz + 1, Salt);
		const float C011 = GeoLatticeValue(Ix, Iy + 1, Iz + 1, Salt);
		const float C111 = GeoLatticeValue(Ix + 1, Iy + 1, Iz + 1, Salt);

		const float X00 = FMath::Lerp(C000, C100, Tx);
		const float X10 = FMath::Lerp(C010, C110, Tx);
		const float X01 = FMath::Lerp(C001, C101, Tx);
		const float X11 = FMath::Lerp(C011, C111, Tx);
		return FMath::Lerp(FMath::Lerp(X00, X10, Ty), FMath::Lerp(X01, X11, Ty), Tz);
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Prospect summary (one per 24 m cell, cached per thread)
	// -----------------------------------------------------------------------------------------------------------------

	struct FGeoDeposit
	{
		EExoMaterial Ore;               // Air when the cell hosts nothing
		int8 OreSlot;                   // index into EGI::OreMaterials, -1 when empty
		int8 Form;                      // EExoOreForm of the primary body
		FGeoVec3 Center;                     // world position in metres
		FGeoVec3 BoundMin;                   // world-space AABB in metres (conservative)
		FGeoVec3 BoundMax;
		uint32 Salt;                    // noise salt derived from the shape seed
		FGeoVec3 NoiseOffset;
		FGeoVec3 NoiseOffset2;
		float Ellipsoid[3];             // main pod / geode semi-axes in metres
		float Roughness;                // lump boundary roughness (higher for low-concentration ore)
		// Crystal geode
		float CoreAxes[3];              // faceted core semi-axes in its own basis
		float CoreMinAxis;
		FGeoVec3 CoreBasis[3];               // orthonormal basis of the core
		float RimWidth;                 // normalized thickness of the crystal-lined outer rim
		int32 NumSpikes;
		FGeoVec3 SpikeDir[kGeoMaxSpikes];
		float SpikeLen[kGeoMaxSpikes];
		float SpikeBase[kGeoMaxSpikes];
		// Vein polyline (relative to Center)
		int32 NumNodes;
		FGeoVec3 Nodes[kGeoMaxVeinNodes];
		float NodeRadius[kGeoMaxVeinNodes];
		float VeinThickness;
		// Satellite pods / disseminated cluster members (relative to Center)
		int32 NumSatellites;
		FGeoVec3 SatOffset[kGeoMaxSatellites];
		float SatRadius[kGeoMaxSatellites];
	};

	/** Hot per-cell directory entry (kept compact so the 27-cell neighbourhood scan stays in L1). */
	struct FGeoDepositHeader
	{
		uint64 Tag;                     // mix of (Seed, registry version); 0 = empty slot
		int32 CellX;
		int32 CellY;
		int32 CellZ;
		float MinX, MinY, MinZ;         // world-space AABB in metres (conservative)
		float MaxX, MaxY, MaxZ;
		int8 OreSlot;                   // index into EGI::OreMaterials, -1 when the cell hosts nothing
		int8 Form;
		int8 Pad0;
		int8 Pad1;
	};

	constexpr uint8 kGeoHostBitSoil = 1u << 0;
	constexpr uint8 kGeoHostBitSand = 1u << 1;
	constexpr uint8 kGeoHostBitStone = 1u << 2;

	/** Per-(seed, registry version) rules used to avoid touching the registry for every sample. */
	struct FGeoOreRules
	{
		uint64 Tag;                     // 0 = uninitialised
		float GlobalMinDepth;
		float GlobalMaxDepth;
		float MinDepth[kGeoNumOres];       // effective minimum depth (already raised to kGeoMinBuriedMeters)
		float MaxDepth[kGeoNumOres];
		float Overflow[kGeoNumOres];       // how far a deposit of this ore can reach beyond its cell's AABB
		uint8 HostBits[kGeoNumOres];       // bitmask of matrix materials each ore accepts as host
		uint8 AnyHostBits;
		uint8 Pad[3];
	};

	struct FGeoThreadCache
	{
		FGeoDepositHeader Headers[kGeoCacheEntries];
		FGeoDeposit Bodies[kGeoCacheEntries];
		FGeoOreRules Rules;
	};

	thread_local FGeoThreadCache GGeoDepositCache;

	FORCEINLINE uint32 GeoCellSlot(int32 X, int32 Y, int32 Z)
	{
		const uint32 H = uint32(X) * 0x8DA6B343u + uint32(Y) * 0xD8163841u + uint32(Z) * 0xCB1AB31Fu;
		return (H ^ (H >> 15)) & uint32(kGeoCacheEntries - 1);
	}

	FORCEINLINE uint64 GeoMakeCacheTag(uint32 Seed)
	{
		const uint64 Tag = GeoMix64((uint64(Seed) << 32) ^ uint64(EGI::GetRegistryVersion()));
		return Tag != 0 ? Tag : 0x9E3779B97F4A7C15ULL;
	}

	/**
	 * Conservative upper bound (metres from the deposit centre) of any point that can belong to a deposit created
	 * from these ore parameters. Must stay >= the generated geometry; used to decide which neighbour cells a sample
	 * even has to look at.
	 */
	FORCEINLINE float GeoBodyReachMeters(const FExoOreGeologyDef& G)
	{
		const float RMax = FMath::Max(0.15f, FMath::Max(G.DepositRadiusMinMeters, G.DepositRadiusMaxMeters));
		const float PodReach = 3.8f * RMax + 2.5f;
		const float VeinReach = 0.62f * FMath::Max(1.0f, G.VeinLengthMaxMeters) + 2.0f * FMath::Max(0.1f, G.VeinThicknessMeters) + 3.0f;
		return FMath::Max(PodReach, VeinReach);
	}

	FORCEINLINE void GeoExpandAabb(FGeoVec3& Min, FGeoVec3& Max, const FGeoVec3& P, float Pad)
	{
		Min.X = FMath::Min(Min.X, P.X - Pad);
		Min.Y = FMath::Min(Min.Y, P.Y - Pad);
		Min.Z = FMath::Min(Min.Z, P.Z - Pad);
		Max.X = FMath::Max(Max.X, P.X + Pad);
		Max.Y = FMath::Max(Max.Y, P.Y + Pad);
		Max.Z = FMath::Max(Max.Z, P.Z + Pad);
	}

	FORCEINLINE void GeoAddSatellite(FGeoDeposit& D, const FGeoVec3& Offset, float Radius)
	{
		if (D.NumSatellites < kGeoMaxSatellites)
		{
			D.SatOffset[D.NumSatellites] = Offset;
			D.SatRadius[D.NumSatellites] = Radius;
			++D.NumSatellites;
		}
	}

	/**
	 * Builds the deposit hosted by prospect cell (CX, CY, CZ). Pure function of (Seed, cell, active registry
	 * definitions). The deposit position is absolute in world space; depth bands are applied at sample time.
	 */
	void GeoBuildDeposit(uint32 Seed, int32 CX, int32 CY, int32 CZ, FGeoDeposit& D)
	{
		FMemory::Memzero(&D, sizeof(FGeoDeposit));
		D.Ore = EExoMaterial::Air;
		D.OreSlot = -1;

		// ---- 1. Pick at most one ore for the cell --------------------------------------------------------------
		// Every ore qualifies independently with probability P (hash < P). Among qualifying ores the one with the
		// smallest normalized hash (U / P) wins, so common ores stay common and rare ores stay rare.
		int32 BestSlot = -1;
		float BestScore = 2.0f;
		for (int32 i = 0; i < kGeoNumOres; ++i)
		{
			const FExoOreGeologyDef& G = FExoMaterialRegistry::Get(EGI::OreMaterials[i]).Ore;
			const float P = G.Probability;
			if (G.Form == EExoOreForm::None || !(P > 0.0f))
			{
				continue;
			}
			const float U = GeoHashToUnit(GeoHashCellOre(Seed, CX, CY, CZ, kGeoOreSalts[i]));
			if (U >= P)
			{
				continue;
			}
			const float Score = U / P;
			if (Score < BestScore)
			{
				BestScore = Score;
				BestSlot = i;
			}
		}
		if (BestSlot < 0)
		{
			return;
		}

		const EExoMaterial OreId = EGI::OreMaterials[BestSlot];
		const FExoMaterialDef& Def = FExoMaterialRegistry::Get(OreId);
		const FExoOreGeologyDef& G = Def.Ore;
		const EExoOreForm Form = G.Form;

		D.Ore = OreId;
		D.OreSlot = int8(BestSlot);
		D.Form = int8(Form);

		// ---- 2. Deterministic shape seed and parameters ---------------------------------------------------------
		const uint64 ShapeSeed = GeoHashCellOre(Seed, CX, CY, CZ, 0x9E3779B9u ^ (kGeoOreSalts[BestSlot] * 3u + 0x7F4A7C15u));
		FGeoRng Rng(ShapeSeed);
		D.Salt = uint32(ShapeSeed >> 32) | 1u;
		D.NoiseOffset = FGeoVec3(Rng.Range(-60.0f, 60.0f), Rng.Range(-60.0f, 60.0f), Rng.Range(-60.0f, 60.0f));
		D.NoiseOffset2 = FGeoVec3(Rng.Range(-60.0f, 60.0f), Rng.Range(-60.0f, 60.0f), Rng.Range(-60.0f, 60.0f));

		const float RMin = FMath::Max(0.15f, G.DepositRadiusMinMeters);
		const float RMax = FMath::Max(RMin, G.DepositRadiusMaxMeters);
		const float Conc = FMath::Clamp(G.Concentration, 0.0f, 1.0f);
		const float Incl = FMath::Clamp(G.InclusionDensity, 0.0f, 2.0f);
		const float SecW = FMath::Clamp(G.SecondaryWeight, 0.0f, 1.0f);
		const bool bSecondaryDisseminated = (G.SecondaryForm == EExoOreForm::Disseminated);

		// Centre: inside the cell but at least kGeoMinCenterMarginMeters away from every face.
		D.Center.X = (float(CX) + kGeoCenterMarginXY + (1.0f - 2.0f * kGeoCenterMarginXY) * Rng.Next01()) * kGeoCellM;
		D.Center.Y = (float(CY) + kGeoCenterMarginXY + (1.0f - 2.0f * kGeoCenterMarginXY) * Rng.Next01()) * kGeoCellM;
		D.Center.Z = (float(CZ) + kGeoCenterMarginZ + (1.0f - 2.0f * kGeoCenterMarginZ) * Rng.Next01()) * kGeoCellM;

		// ---- 3. Form-specific geometry (all offsets relative to D.Center, in metres) -----------------------------
		if (Form == EExoOreForm::Pod)
		{
			// Warped ellipsoid. Higher concentration -> larger, smoother, more continuous ore body.
			const float R = Rng.Range(RMin, RMax);
			const float SizeBoost = 0.85f + 0.30f * Conc;
			D.Ellipsoid[0] = R * Rng.Range(0.85f, 1.25f) * SizeBoost;
			D.Ellipsoid[1] = R * Rng.Range(0.85f, 1.25f) * SizeBoost;
			D.Ellipsoid[2] = R * Rng.Range(0.70f, 1.10f) * SizeBoost;
			D.Roughness = FMath::Clamp(0.35f + 0.90f * (1.0f - Conc), 0.20f, 1.30f);

			int32 SatCount = FMath::RoundToInt(Incl * 3.0f + (Rng.Next01() - 0.5f) * 1.6f + (bSecondaryDisseminated ? SecW * 2.0f : 0.0f));
			SatCount = FMath::Clamp(SatCount, 0, 5);
			for (int32 s = 0; s < SatCount; ++s)
			{
				const float SR = R * Rng.Range(0.22f, 0.45f) * SizeBoost;
				const FGeoVec3 Dir = Rng.UnitVector();
				const float Spread = Rng.Range(1.05f, 1.55f);
				const FGeoVec3 Off(
					Dir.X * (D.Ellipsoid[0] + SR) * Spread,
					Dir.Y * (D.Ellipsoid[1] + SR) * Spread,
					Dir.Z * (D.Ellipsoid[2] + SR * 0.6f) * Spread);
				GeoAddSatellite(D, Off, SR);
			}
		}
		else if (Form == EExoOreForm::Disseminated)
		{
			// Cluster of 4..9 small irregular pods around a main pod (5..10 bodies total).
			const float R = Rng.Range(RMin, RMax);
			const float MainR = R * Rng.Range(0.60f, 0.85f);
			D.Ellipsoid[0] = MainR * Rng.Range(0.90f, 1.25f);
			D.Ellipsoid[1] = MainR * Rng.Range(0.90f, 1.25f);
			D.Ellipsoid[2] = MainR * Rng.Range(0.80f, 1.15f);
			D.Roughness = FMath::Clamp(0.45f + 0.80f * (1.0f - Conc), 0.20f, 1.30f);

			const int32 Cluster = Rng.RangeInt(4, 9);
			for (int32 s = 0; s < Cluster; ++s)
			{
				const FGeoVec3 Dir = Rng.UnitVector();
				const float Dist = R * Rng.Range(0.65f, 1.95f);
				const float PR = R * Rng.Range(0.20f, 0.50f);
				const FGeoVec3 Off(Dir.X * Dist * 1.15f, Dir.Y * Dist * 1.15f, Dir.Z * Dist * 0.78f);
				GeoAddSatellite(D, Off, PR);
			}
		}
		else if (Form == EExoOreForm::Vein)
		{
			// 2..4 connected, tilted tubular segments following a jittered polyline through the cell.
			const float LMin = FMath::Max(1.0f, FMath::Min(G.VeinLengthMinMeters, G.VeinLengthMaxMeters));
			const float LMax = FMath::Max(LMin, G.VeinLengthMaxMeters);
			const float GeoLength = Rng.Range(LMin, LMax);
			const float Thick = FMath::Max(0.10f, G.VeinThicknessMeters);
			const int32 Segs = 2 + int32(Rng.NextU32() % 3u);
			D.NumNodes = Segs + 1;
			D.VeinThickness = Thick;

			FGeoVec3 Axis = Rng.UnitVector();
			Axis.Z *= 0.72f;   // slightly prefer shallow-dipping veins, but still fully 3D
			Axis = GeoNormalizeOr(Axis, FGeoVec3(1.0f, 0.0f, 0.0f));
			FGeoVec3 Side = GeoCross(Axis, FGeoVec3(0.0f, 0.0f, 1.0f));
			if (GeoLengthSq(Side) < 1.0e-4f)
			{
				Side = GeoCross(Axis, FGeoVec3(1.0f, 0.0f, 0.0f));
			}
			Side = GeoNormalizeOr(Side, FGeoVec3(0.0f, 1.0f, 0.0f));
			const FGeoVec3 Up = GeoNormalizeOr(GeoCross(Side, Axis), FGeoVec3(0.0f, 0.0f, 1.0f));

			const float SegLen = GeoLength / float(Segs);
			const float Jitter = 0.045f * GeoLength;
			for (int32 k = 0; k < D.NumNodes; ++k)
			{
				const float Along = -0.5f * GeoLength + SegLen * float(k);
				const bool bEnd = (k == 0 || k == D.NumNodes - 1);
				const float EndTaper = bEnd ? 0.45f : 1.0f;
				const float LatA = (Rng.Next01() * 2.0f - 1.0f) * Jitter * EndTaper;
				const float LatB = (Rng.Next01() * 2.0f - 1.0f) * Jitter * 0.8f * EndTaper;
				D.Nodes[k] = Axis * Along + Side * LatA + Up * LatB;
				const float Taper = bEnd ? 0.72f : 1.0f;
				D.NodeRadius[k] = Thick * Rng.Range(0.70f, 1.22f) * Taper;
			}

			// Disseminated halo: small ore pods scattered around random points of the polyline.
			int32 SatCount = FMath::RoundToInt(Incl * 1.6f + (bSecondaryDisseminated ? SecW * 5.0f * (0.55f + 0.45f * Rng.Next01()) : 0.0f) - 0.35f);
			SatCount = FMath::Clamp(SatCount, 0, 6);
			for (int32 s = 0; s < SatCount; ++s)
			{
				const int32 Seg = int32(Rng.NextU32() % uint32(Segs));
				const float T = Rng.Next01();
				const FGeoVec3 Base = D.Nodes[Seg] + (D.Nodes[Seg + 1] - D.Nodes[Seg]) * T;
				const float BaseR = FMath::Lerp(D.NodeRadius[Seg], D.NodeRadius[Seg + 1], T);
				const FGeoVec3 Dir = Rng.UnitVector();
				const float SR = FMath::Clamp(Thick * Rng.Range(0.42f, 0.95f), 0.20f, 0.80f);
				const float OffDist = BaseR + SR + Rng.Range(0.30f, 1.00f);
				GeoAddSatellite(D, Base + Dir * OffDist, SR);
			}
		}
		else if (Form == EExoOreForm::CrystalGeode)
		{
			// Hollow-ish geode: crystal-lined outer rim + faceted octahedral core + radial crystal spikes.
			const float R = Rng.Range(RMin, RMax);
			D.Ellipsoid[0] = R * Rng.Range(0.90f, 1.12f);
			D.Ellipsoid[1] = R * Rng.Range(0.90f, 1.12f);
			D.Ellipsoid[2] = R * Rng.Range(0.80f, 1.04f);
			D.Roughness = FMath::Clamp(0.40f + 0.80f * (1.0f - Conc), 0.20f, 1.20f);
			D.RimWidth = 0.22f + 0.10f * Conc;

			D.CoreBasis[0] = Rng.UnitVector();
			const FGeoVec3 Rand1 = Rng.UnitVector();
			D.CoreBasis[1] = GeoNormalizeOr(Rand1 - D.CoreBasis[0] * GeoDot(Rand1, D.CoreBasis[0]), FGeoVec3(0.0f, 1.0f, 0.0f));
			D.CoreBasis[2] = GeoNormalizeOr(GeoCross(D.CoreBasis[0], D.CoreBasis[1]), FGeoVec3(0.0f, 0.0f, 1.0f));

			const float CoreR = R * Rng.Range(0.34f, 0.46f);
			D.CoreAxes[0] = CoreR * Rng.Range(0.85f, 1.25f);
			D.CoreAxes[1] = CoreR * Rng.Range(0.85f, 1.25f);
			D.CoreAxes[2] = CoreR * Rng.Range(0.90f, 1.40f);
			D.CoreMinAxis = FMath::Min(D.CoreAxes[0], FMath::Min(D.CoreAxes[1], D.CoreAxes[2]));

			D.NumSpikes = 5 + int32(Rng.NextU32() % 2u);
			for (int32 s = 0; s < D.NumSpikes; ++s)
			{
				const FGeoVec3 Dir = Rng.UnitVector();
				D.SpikeDir[s] = Dir;
				const float Ex = Dir.X / D.Ellipsoid[0];
				const float Ey = Dir.Y / D.Ellipsoid[1];
				const float Ez = Dir.Z / D.Ellipsoid[2];
				const float ShellRadius = 1.0f / FMath::Sqrt(Ex * Ex + Ey * Ey + Ez * Ez);
				D.SpikeLen[s] = ShellRadius * Rng.Range(0.62f, 0.84f);
				D.SpikeBase[s] = FMath::Clamp(R * Rng.Range(0.20f, 0.30f), 0.18f, 0.62f);
			}

			// Small crystal clusters growing on the outside of the geode.
			int32 SatCount = FMath::RoundToInt(Incl * 2.4f + (Rng.Next01() - 0.5f) * 1.2f + (bSecondaryDisseminated ? SecW * 1.5f : 0.0f));
			SatCount = FMath::Clamp(SatCount, 0, 3);
			for (int32 s = 0; s < SatCount; ++s)
			{
				const FGeoVec3 Dir = Rng.UnitVector();
				const float SR = R * Rng.Range(0.20f, 0.34f);
				const float Spread = Rng.Range(1.45f, 2.05f);
				const FGeoVec3 Off(
					Dir.X * (D.Ellipsoid[0] + SR) * Spread,
					Dir.Y * (D.Ellipsoid[1] + SR) * Spread,
					Dir.Z * (D.Ellipsoid[2] + SR) * Spread);
				GeoAddSatellite(D, Off, SR);
			}
		}

		// ---- 4. Conservative world-space AABB -------------------------------------------------------------------
		FGeoVec3 Mn(1.0e9f, 1.0e9f, 1.0e9f);
		FGeoVec3 Mx(-1.0e9f, -1.0e9f, -1.0e9f);
		if (D.NumNodes > 1)
		{
			const float T = D.VeinThickness;
			for (int32 k = 0; k < D.NumNodes; ++k)
			{
				GeoExpandAabb(Mn, Mx, D.Nodes[k], D.NodeRadius[k] * 1.30f + 0.10f * T + 0.06f);
			}
		}
		else
		{
			const float MaxAxis = FMath::Max(D.Ellipsoid[0], FMath::Max(D.Ellipsoid[1], D.Ellipsoid[2]));
			const float Pad = MaxAxis * (Form == EExoOreForm::CrystalGeode ? 1.42f : 1.62f);
			GeoExpandAabb(Mn, Mx, FGeoVec3(0.0f, 0.0f, 0.0f), Pad);
		}
		for (int32 s = 0; s < D.NumSatellites; ++s)
		{
			GeoExpandAabb(Mn, Mx, D.SatOffset[s], D.SatRadius[s] * 1.40f);
		}
		const float Safety = 0.06f;
		D.BoundMin = D.Center + Mn - FGeoVec3(Safety, Safety, Safety);
		D.BoundMax = D.Center + Mx + FGeoVec3(Safety, Safety, Safety);
	}

	/** Rebuilds the thread-local summary of one prospect cell in both the hot header and the cold body arrays. */
	void GeoRebuildDeposit(int32 Slot, int32 CX, int32 CY, int32 CZ, uint32 Seed, uint64 Tag)
	{
		FGeoDepositHeader& H = GGeoDepositCache.Headers[Slot];
		FGeoDeposit& D = GGeoDepositCache.Bodies[Slot];
		H.Tag = 0;
		GeoBuildDeposit(Seed, CX, CY, CZ, D);
		H.CellX = CX;
		H.CellY = CY;
		H.CellZ = CZ;
		H.MinX = D.BoundMin.X;
		H.MinY = D.BoundMin.Y;
		H.MinZ = D.BoundMin.Z;
		H.MaxX = D.BoundMax.X;
		H.MaxY = D.BoundMax.Y;
		H.MaxZ = D.BoundMax.Z;
		H.OreSlot = D.OreSlot;
		H.Form = D.Form;
		H.Tag = Tag;
	}

	/** Returns the cache slot of a prospect cell, building its summary on a miss. */
	FORCEINLINE int32 GeoFindDepositSlot(int32 CX, int32 CY, int32 CZ, uint32 Seed, uint64 Tag)
	{
		const uint32 Slot = GeoCellSlot(CX, CY, CZ);
		const FGeoDepositHeader& H = GGeoDepositCache.Headers[Slot];
		if (H.Tag != Tag || H.CellX != CX || H.CellY != CY || H.CellZ != CZ)
		{
			GeoRebuildDeposit(int32(Slot), CX, CY, CZ, Seed, Tag);
		}
		return int32(Slot);
	}

	FORCEINLINE bool GeoHostAccepts(EExoMaterial Matrix, EExoMaterial HostRock)
	{
		if (HostRock == EExoMaterial::Soil || HostRock == EExoMaterial::Sand || HostRock == EExoMaterial::Stone)
		{
			return Matrix == HostRock;
		}
		// Unset or non-matrix host defaults to competent stone.
		return Matrix == EExoMaterial::Stone;
	}

	/** Per-thread rule table for the active (seed, registry version); rebuilt only when the tag changes. */
	const FGeoOreRules& GeoGetOreRules(uint64 Tag)
	{
		FGeoOreRules& R = GGeoDepositCache.Rules;
		if (R.Tag == Tag)
		{
			return R;
		}
		R.Tag = 0;
		R.GlobalMinDepth = 1.0e9f;
		R.GlobalMaxDepth = -1.0e9f;
		R.AnyHostBits = 0;
		for (int32 i = 0; i < kGeoNumOres; ++i)
		{
			const FExoOreGeologyDef& G = FExoMaterialRegistry::Get(EGI::OreMaterials[i]).Ore;
			const float MinD = FMath::Max(G.MinDepthMeters, kGeoMinBuriedMeters);
			const bool bActive = G.Form != EExoOreForm::None && G.Probability > 0.0f && MinD <= G.MaxDepthMeters;
			R.MinDepth[i] = MinD;
			R.MaxDepth[i] = bActive ? G.MaxDepthMeters : -1.0e9f;
			R.Overflow[i] = bActive ? FMath::Max(0.0f, GeoBodyReachMeters(G) - kGeoMinCenterMarginMeters) : 0.0f;
			uint8 Bits = 0;
			if (bActive)
			{
				if (GeoHostAccepts(EExoMaterial::Soil, G.HostRock)) { Bits |= kGeoHostBitSoil; }
				if (GeoHostAccepts(EExoMaterial::Sand, G.HostRock)) { Bits |= kGeoHostBitSand; }
				if (GeoHostAccepts(EExoMaterial::Stone, G.HostRock)) { Bits |= kGeoHostBitStone; }
				R.GlobalMinDepth = FMath::Min(R.GlobalMinDepth, MinD);
				R.GlobalMaxDepth = FMath::Max(R.GlobalMaxDepth, G.MaxDepthMeters);
			}
			R.HostBits[i] = Bits;
			R.AnyHostBits |= Bits;
		}
		R.Tag = Tag;
		return R;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Signed distance fields of the deposits (negative = ore). All coordinates are metres relative to the centre.
	// -----------------------------------------------------------------------------------------------------------------

	FORCEINLINE void GeoEvalLumpyEllipsoid(const FGeoDeposit& D, const FGeoVec3& L, float& InOutBest)
	{
		const float Rx = D.Ellipsoid[0];
		const float Ry = D.Ellipsoid[1];
		const float Rz = D.Ellipsoid[2];
		const float Q = FMath::Sqrt((L.X * L.X) / (Rx * Rx) + (L.Y * L.Y) / (Ry * Ry) + (L.Z * L.Z) / (Rz * Rz));
		if (Q > 1.60f)
		{
			return;   // lumpy boundary never exceeds ~1.51 of the ellipsoid radius
		}
		const float RMin = FMath::Min(Rx, FMath::Min(Ry, Rz));
		const float InvR = 1.0f / RMin;
		const float N1 = GeoValueNoise3(L * (0.85f * InvR) + D.NoiseOffset, D.Salt);
		const float N2 = GeoValueNoise3(L * (2.35f * InvR) + D.NoiseOffset2, D.Salt ^ 0x9E3779B9u);
		const float Edge = 1.0f + 0.30f * N1 + 0.16f * D.Roughness * N2;
		const float Sdf = (Q - Edge) * RMin;
		if (Sdf < InOutBest)
		{
			InOutBest = Sdf;
		}
	}

	FORCEINLINE void GeoEvalVein(const FGeoDeposit& D, const FGeoVec3& L, float& InOutBest)
	{
		// Boundary displacement noise evaluated in the deposit's local frame: gives pinch-and-swell tubes.
		const float N1 = GeoValueNoise3(L * 0.42f + D.NoiseOffset, D.Salt ^ 0x01234567u);
		const float N2 = GeoValueNoise3(L * 1.35f + D.NoiseOffset2, D.Salt ^ 0x089ABCDEu);

		float Best = InOutBest;
		for (int32 s = 0; s + 1 < D.NumNodes; ++s)
		{
			const FGeoVec3 A = D.Nodes[s];
			const FGeoVec3 AB = D.Nodes[s + 1] - A;
			const float Len2 = GeoDot(AB, AB);
			float T = Len2 > 1.0e-6f ? GeoDot(L - A, AB) / Len2 : 0.0f;
			T = FMath::Clamp(T, 0.0f, 1.0f);
			const FGeoVec3 Closest = A + AB * T;
			const float Dist = GeoLength(L - Closest);
			const float R = FMath::Lerp(D.NodeRadius[s], D.NodeRadius[s + 1], T);
			const float EffR = R + 0.24f * R * N1 + 0.10f * D.VeinThickness * N2;
			const float Sdf = Dist - EffR;
			if (Sdf < Best)
			{
				Best = Sdf;
			}
		}
		InOutBest = Best;
	}

	FORCEINLINE void GeoEvalGeode(const FGeoDeposit& D, const FGeoVec3& L, float& InOutBest)
	{
		const float Rx = D.Ellipsoid[0];
		const float Ry = D.Ellipsoid[1];
		const float Rz = D.Ellipsoid[2];
		const float RMin = FMath::Min(Rx, FMath::Min(Ry, Rz));
		const float Q = FMath::Sqrt((L.X * L.X) / (Rx * Rx) + (L.Y * L.Y) / (Ry * Ry) + (L.Z * L.Z) / (Rz * Rz));
		if (Q > 1.45f)
		{
			return;
		}

		float Best = InOutBest;

		// Crystal-lined outer rim (hollow between the rim and the core/spikes).
		const float N1 = GeoValueNoise3(L * (0.95f / RMin) + D.NoiseOffset, D.Salt);
		const float N2 = GeoValueNoise3(L * (2.60f / RMin) + D.NoiseOffset2, D.Salt ^ 0x51ED270Bu);
		const float EdgeOuter = 1.0f + 0.20f * N1 + 0.10f * D.Roughness * N2;   // <= 1.32
		const float EdgeInner = EdgeOuter - D.RimWidth;
		const float RimSdf = FMath::Max(Q - EdgeOuter, EdgeInner - Q) * RMin;
		if (RimSdf < Best)
		{
			Best = RimSdf;
		}

		// Core and crystal spikes both live well inside the shell surface.
		if (Q < 1.32f)
		{
			// Faceted octahedral core in its own rotated frame.
			const float Lu = GeoDot(L, D.CoreBasis[0]);
			const float Lv = GeoDot(L, D.CoreBasis[1]);
			const float Lw = GeoDot(L, D.CoreBasis[2]);
			const float QCore = FMath::Abs(Lu) / D.CoreAxes[0] + FMath::Abs(Lv) / D.CoreAxes[1] + FMath::Abs(Lw) / D.CoreAxes[2];
			const float CoreSdf = (QCore - 1.0f) * D.CoreMinAxis;
			if (CoreSdf < Best)
			{
				Best = CoreSdf;
			}

			// Radial crystal spikes: tapered capsules from the centre toward the shell.
			for (int32 s = 0; s < D.NumSpikes; ++s)
			{
				const FGeoVec3 Dir = D.SpikeDir[s];
				const float Len = D.SpikeLen[s];
				const float T = FMath::Clamp(GeoDot(L, Dir) / Len, 0.0f, 1.0f);
				const float Dist = GeoLength(L - Dir * (T * Len));
				const float SpikeSdf = Dist - D.SpikeBase[s] * (1.0f - 0.66f * T);
				if (SpikeSdf < Best)
				{
					Best = SpikeSdf;
				}
			}
		}
		InOutBest = Best;
	}

	FORCEINLINE void GeoEvalSatellites(const FGeoDeposit& D, const FGeoVec3& L, float& InOutBest)
	{
		float Best = InOutBest;
		for (int32 i = 0; i < D.NumSatellites; ++i)
		{
			const FGeoVec3 S = L - D.SatOffset[i];
			const float R = D.SatRadius[i];
			const float MaxR = R * 1.36f;
			const float DistSq = GeoLengthSq(S);
			if (DistSq >= MaxR * MaxR)
			{
				continue;
			}
			const float Dist = FMath::Sqrt(DistSq);
			const float N = GeoValueNoise3(S * (1.30f / R) + D.NoiseOffset2, D.Salt + 131u * uint32(i + 1));
			const float Sdf = Dist - R * (1.0f + 0.33f * N);
			if (Sdf < Best)
			{
				Best = Sdf;
			}
		}
		InOutBest = Best;
	}

	/** Returns true when L (metres, relative to the deposit centre) is inside the ore. OutSdf receives a signed distance-like value. */
	FORCEINLINE bool GeoEvalDeposit(const FGeoDeposit& D, const FGeoVec3& L, float& OutSdf)
	{
		float Best = 1.0e9f;
		switch (static_cast<EExoOreForm>(D.Form))
		{
		case EExoOreForm::Vein:
			GeoEvalVein(D, L, Best);
			break;
		case EExoOreForm::CrystalGeode:
			GeoEvalGeode(D, L, Best);
			break;
		case EExoOreForm::Pod:
		case EExoOreForm::Disseminated:
		default:
			GeoEvalLumpyEllipsoid(D, L, Best);
			break;
		}
		GeoEvalSatellites(D, L, Best);
		OutSdf = Best;
		return Best < 0.0f;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Matrix lithology
	// -----------------------------------------------------------------------------------------------------------------

	EExoMaterial GeoClassifyMatrixImpl(const FVector& WorldPosCm, const FExoGeologyContext& Context)
	{
		const float DepthMeters = (Context.SurfaceHeightCm - float(WorldPosCm.Z)) * 0.01f;
		if (DepthMeters > kGeoMatrixFastStoneDepthMeters)
		{
			return EExoMaterial::Stone;   // below any possible regolith or sand body
		}

		const float X = float(WorldPosCm.X) * 0.01f;
		const float Y = float(WorldPosCm.Y) * 0.01f;
		const float Z = float(WorldPosCm.Z) * 0.01f;

		// Low-frequency 3D warp (wavelength ~14 m, amplitude ~0.36 m) so layer contacts undulate naturally.
		const FGeoVec3 WPos(X * 0.072f, Y * 0.072f, Z * 0.072f);
		const float WarpA = GeoValueNoise3(WPos, 0x02F6E2B1u);
		const float WarpB = GeoValueNoise3(WPos + FGeoVec3(17.3f, 9.1f, 4.7f), 0x06C8E9CFu);
		const float DepthW = FMath::Max(DepthMeters, 0.0f) + 0.36f * WarpA;

		const float Moisture = FMath::Clamp(Context.Moisture, 0.0f, 1.0f);
		const float Slope = FMath::Max(Context.Slope, 0.0f);
		const float Mountain = FMath::Clamp(Context.MountainMask, 0.0f, 1.0f);
		const float SandMask = FMath::Clamp(Context.SandMask, 0.0f, 1.0f);

		// Topsoil: 0.75..2.25 m driven by moisture (~0.3..2.7 m with the 3D warp), thinner in mountains and
		// nearly absent on steep slopes (thresholds sit below 1 m so steep slopes expose stone at the 1 m sample grid).
		const float Steep = FMath::SmoothStep(0.45f, 1.10f, Slope);
		float SoilT = FMath::Lerp(0.75f, 2.25f, Moisture);
		SoilT *= FMath::Lerp(1.0f, 0.38f, Mountain);
		SoilT *= FMath::Lerp(1.0f, 0.10f, Steep);

		// Sandy facies: high sand mask, dry, flat ground.
		const float Aridity = FMath::Clamp((0.62f - Moisture) / 0.34f, 0.0f, 1.0f);
		const float Flat = 1.0f - FMath::SmoothStep(0.22f, 0.55f, Slope);
		const float Sandiness = FMath::SmoothStep(0.32f, 0.78f, SandMask * (0.35f + 0.65f * Aridity) * Flat);
		const float SandGate = FMath::SmoothStep(0.06f, 0.30f, Sandiness);

		// Sandy columns keep only a thin soil cap, or none at all when very dry.
		SoilT *= (1.0f - 0.78f * Sandiness);
		if (DepthW < SoilT + 0.12f * WarpB)
		{
			return EExoMaterial::Soil;
		}

		if (SandGate > 0.0f)
		{
			// Sand top layer 1.5..4 m, followed by 1.5..6 m of deeper semi-consolidated ("sandstone-ish") sand.
			const float SandTop = (SoilT + FMath::Lerp(1.5f, 4.0f, Sandiness) * (0.90f + 0.20f * WarpB)) * SandGate;
			const float SandExtra = FMath::Lerp(1.5f, 6.0f, Sandiness) * (0.80f + 0.40f * WarpA) * SandGate;
			if (DepthW < SandTop + SandExtra + 0.12f * WarpB)
			{
				return EExoMaterial::Sand;
			}
		}
		return EExoMaterial::Stone;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Ore sampling
	// -----------------------------------------------------------------------------------------------------------------

	EExoMaterial GeoSampleOreImpl(uint32 Seed, const FVector& WorldPosCm, float DepthMeters, EExoMaterial Matrix)
	{
		if (!FMath::IsFinite(DepthMeters) || DepthMeters < kGeoMinBuriedMeters)
		{
			return EExoMaterial::Air;
		}

		// Rules for the active (seed, registry version): cached per thread, so the usual per-sample cost is a couple of
		// float compares with no registry access at all.
		const uint64 Tag = GeoMakeCacheTag(Seed);
		const FGeoOreRules& Rules = GeoGetOreRules(Tag);
		if (DepthMeters < Rules.GlobalMinDepth || DepthMeters > Rules.GlobalMaxDepth)
		{
			return EExoMaterial::Air;
		}

		const uint8 MatrixBit = (Matrix == EExoMaterial::Soil) ? kGeoHostBitSoil
			: (Matrix == EExoMaterial::Sand) ? kGeoHostBitSand
			: (Matrix == EExoMaterial::Stone) ? kGeoHostBitStone : uint8(0);
		if ((Rules.AnyHostBits & MatrixBit) == 0)
		{
			return EExoMaterial::Air;   // e.g. soil / sand when every ore is stone-hosted
		}

		// Which ores may exist at this depth (and in this host), and how far their deposits can spill out of a cell.
		bool Eligible[kGeoNumOres];
		float MaxOverflow = -1.0f;
		for (int32 i = 0; i < kGeoNumOres; ++i)
		{
			const bool bOk = (Rules.HostBits[i] & MatrixBit) != 0
				&& DepthMeters >= Rules.MinDepth[i]
				&& DepthMeters <= Rules.MaxDepth[i];
			Eligible[i] = bOk;
			if (bOk)
			{
				MaxOverflow = FMath::Max(MaxOverflow, Rules.Overflow[i]);
			}
		}
		if (MaxOverflow < 0.0f)
		{
			return EExoMaterial::Air;
		}
		MaxOverflow = FMath::Max(0.0f, MaxOverflow);
		const float MaxOverflowSq = MaxOverflow * MaxOverflow;

		// World position in metres and position inside the sample's own prospect cell.
		const FGeoVec3 Pm = GeoToMetres(WorldPosCm);
		const float Gx = Pm.X / kGeoCellM;
		const float Gy = Pm.Y / kGeoCellM;
		const float Gz = Pm.Z / kGeoCellM;
		const int32 C0X = FMath::FloorToInt(Gx);
		const int32 C0Y = FMath::FloorToInt(Gy);
		const int32 C0Z = FMath::FloorToInt(Gz);
		const float FracX = Pm.X - float(C0X) * kGeoCellM;
		const float FracY = Pm.Y - float(C0Y) * kGeoCellM;
		const float FracZ = Pm.Z - float(C0Z) * kGeoCellM;
		const float DistNegX = FracX, DistPosX = kGeoCellM - FracX;
		const float DistNegY = FracY, DistPosY = kGeoCellM - FracY;
		const float DistNegZ = FracZ, DistPosZ = kGeoCellM - FracZ;

		EExoMaterial BestOre = EExoMaterial::Air;
		float BestSdf = 0.0f;

		// Test the 3x3x3 neighbourhood of prospect cells. Cells too far away to reach the sample are rejected before
		// their summary is even looked up; the per-cell directory header (bounds + ore slot) lives in a compact
		// array, and the geometry body is only touched for samples that fall inside its AABB.
		for (int32 Dz = -1; Dz <= 1; ++Dz)
		{
			const float DZ = Dz < 0 ? DistNegZ : (Dz > 0 ? DistPosZ : 0.0f);
			if (DZ > MaxOverflow)
			{
				continue;
			}
			for (int32 Dy = -1; Dy <= 1; ++Dy)
			{
				const float DY = Dy < 0 ? DistNegY : (Dy > 0 ? DistPosY : 0.0f);
				const float DYZSq = DY * DY + DZ * DZ;
				if (DYZSq > MaxOverflowSq)
				{
					continue;
				}
				for (int32 Dx = -1; Dx <= 1; ++Dx)
				{
					const float DX = Dx < 0 ? DistNegX : (Dx > 0 ? DistPosX : 0.0f);
					if (DYZSq + DX * DX > MaxOverflowSq)
					{
						continue;
					}

					const int32 Slot = GeoFindDepositSlot(C0X + Dx, C0Y + Dy, C0Z + Dz, Seed, Tag);
					const FGeoDepositHeader& H = GGeoDepositCache.Headers[Slot];
					if (H.OreSlot < 0 || !Eligible[H.OreSlot])
					{
						continue;
					}
					if (Pm.X < H.MinX || Pm.X > H.MaxX
						|| Pm.Y < H.MinY || Pm.Y > H.MaxY
						|| Pm.Z < H.MinZ || Pm.Z > H.MaxZ)
					{
						continue;
					}

					const FGeoDeposit& Dep = GGeoDepositCache.Bodies[Slot];
					float Sdf = 0.0f;
					if (GeoEvalDeposit(Dep, Pm - Dep.Center, Sdf))
					{
						// Overlapping deposits: the one whose boundary the sample is deepest inside wins.
						if (BestOre == EExoMaterial::Air
							|| Sdf < BestSdf
							|| (Sdf == BestSdf && static_cast<uint8>(Dep.Ore) < static_cast<uint8>(BestOre)))
						{
							BestSdf = Sdf;
							BestOre = Dep.Ore;
						}
					}
				}
			}
		}
		return BestOre;
	}

	float GeoQueryOrePotentialImpl(uint32 Seed, EExoMaterial Ore, const FVector& WorldPosCm, float DepthMeters)
	{
		if (!EGI::IsOreMaterial(Ore))
		{
			return 0.0f;
		}
		const FExoOreGeologyDef& G = FExoMaterialRegistry::Get(Ore).Ore;
		if (G.Form == EExoOreForm::None || !(G.Probability > 0.0f) || !FMath::IsFinite(DepthMeters))
		{
			return 0.0f;
		}

		const float MinD = FMath::Max(G.MinDepthMeters, kGeoMinBuriedMeters);
		const float MaxD = G.MaxDepthMeters;
		if (DepthMeters <= MinD || DepthMeters >= MaxD)
		{
			return 0.0f;
		}

		// Soft 1.5 m fade at both depth-band edges so debug overlays do not pop.
		const float FadeIn = FMath::Clamp((DepthMeters - MinD) * (1.0f / 1.5f), 0.0f, 1.0f);
		const float FadeOut = FMath::Clamp((MaxD - DepthMeters) * (1.0f / 1.5f), 0.0f, 1.0f);
		const float Fade = FadeIn * FadeOut;
		if (Fade <= 0.0f)
		{
			return 0.0f;
		}

		const float Prob = FMath::Clamp(G.Probability, 0.0f, 1.0f);
		float Score = 0.30f * Prob;   // regional background likelihood of this ore

		// Proximity to cached deposit AABBs of the requested ore.
		const FGeoVec3 Pm = GeoToMetres(WorldPosCm);
		const int32 C0X = FMath::FloorToInt(Pm.X / kGeoCellM);
		const int32 C0Y = FMath::FloorToInt(Pm.Y / kGeoCellM);
		const int32 C0Z = FMath::FloorToInt(Pm.Z / kGeoCellM);
		const float FracX = Pm.X - float(C0X) * kGeoCellM;
		const float FracY = Pm.Y - float(C0Y) * kGeoCellM;
		const float FracZ = Pm.Z - float(C0Z) * kGeoCellM;
		const float Skip = kGeoPotentialHaloMeters + kGeoPotentialCellReachMeters;
		const uint64 Tag = GeoMakeCacheTag(Seed);
		const float Peak = 0.55f + 0.45f * Prob;

		for (int32 Dz = -1; Dz <= 1; ++Dz)
		{
			const float DZ = Dz < 0 ? FracZ : (Dz > 0 ? kGeoCellM - FracZ : 0.0f);
			if (DZ > Skip)
			{
				continue;
			}
			for (int32 Dy = -1; Dy <= 1; ++Dy)
			{
				const float DY = Dy < 0 ? FracY : (Dy > 0 ? kGeoCellM - FracY : 0.0f);
				if (DY > Skip)
				{
					continue;
				}
				for (int32 Dx = -1; Dx <= 1; ++Dx)
				{
					const float DX = Dx < 0 ? FracX : (Dx > 0 ? kGeoCellM - FracX : 0.0f);
					if (DX > Skip)
					{
						continue;
					}

					const int32 Slot = GeoFindDepositSlot(C0X + Dx, C0Y + Dy, C0Z + Dz, Seed, Tag);
					const FGeoDepositHeader& H = GGeoDepositCache.Headers[Slot];
					if (H.OreSlot < 0 || EGI::OreMaterials[H.OreSlot] != Ore)
					{
						continue;
					}
					const float Ex = Pm.X < H.MinX ? (H.MinX - Pm.X) : (Pm.X > H.MaxX ? (Pm.X - H.MaxX) : 0.0f);
					const float Ey = Pm.Y < H.MinY ? (H.MinY - Pm.Y) : (Pm.Y > H.MaxY ? (Pm.Y - H.MaxY) : 0.0f);
					const float Ez = Pm.Z < H.MinZ ? (H.MinZ - Pm.Z) : (Pm.Z > H.MaxZ ? (Pm.Z - H.MaxZ) : 0.0f);
					const float Dist = FMath::Sqrt(Ex * Ex + Ey * Ey + Ez * Ez);
					if (Dist >= kGeoPotentialHaloMeters)
					{
						continue;
					}
					const float Influence = 1.0f - Dist / kGeoPotentialHaloMeters;
					Score = FMath::Max(Score, Peak * Influence);
				}
			}
		}

		return FMath::Clamp(Score * Fade, 0.0f, 1.0f);
	}
}

// =====================================================================================================================
// FExoGeologyModel
// =====================================================================================================================

FExoGeologyModel::FExoGeologyModel()
{
	Seed = 1;
}

void FExoGeologyModel::Initialize(uint32 InSeed)
{
	// Pure value: the per-thread cache tags entries with the seed, so switching seeds needs no invalidation.
	Seed = InSeed;
}

EExoMaterial FExoGeologyModel::ClassifyMatrix(const FVector& WorldPosCm, const FExoGeologyContext& Context) const
{
	return GeoClassifyMatrixImpl(WorldPosCm, Context);
}

EExoMaterial FExoGeologyModel::SampleOre(const FVector& WorldPosCm, float DepthMeters, const FExoGeologyContext& Context) const
{
	const EExoMaterial Matrix = GeoClassifyMatrixImpl(WorldPosCm, Context);
	return GeoSampleOreImpl(Seed, WorldPosCm, DepthMeters, Matrix);
}

EExoMaterial FExoGeologyModel::ClassifySolidSample(const FVector& WorldPosCm, const FExoGeologyContext& Context) const
{
	const EExoMaterial Matrix = GeoClassifyMatrixImpl(WorldPosCm, Context);
	const float DepthMeters = (Context.SurfaceHeightCm - float(WorldPosCm.Z)) * 0.01f;
	const EExoMaterial Ore = GeoSampleOreImpl(Seed, WorldPosCm, DepthMeters, Matrix);
	return Ore != EExoMaterial::Air ? Ore : Matrix;
}

float FExoGeologyModel::QueryOrePotential(EExoMaterial Ore, const FVector& WorldPosCm, float DepthMeters) const
{
	return GeoQueryOrePotentialImpl(Seed, Ore, WorldPosCm, DepthMeters);
}
