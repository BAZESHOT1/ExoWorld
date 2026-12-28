#include "WorldGen/ExoWorldGenerator.h"
#include "WorldGen/ExoNoise.h"
#include "WorldGen/ExoTurfField.h"
#include "WorldGen/ExoWorldGenParams.h"
#include "Core/ExoLog.h"
#include "Geology/ExoGeologyModel.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoHydrologyInternal.h"

#include <cmath>

/**
 * ExoWorld procedural generator implementation.
 *
 * Pipeline (all pure functions of world position + seed, see Docs/notes_worldgen.md):
 *   1. Column model (2D, cached per chunk column): domain warp -> continental province, mountain
 *      belt, climate -> height from plains/hills, rocky highlands, ridged mountain ranges with a
 *      closed-form talus limiter, mesa plateaus with escarpments, differential-erosion terracing,
 *      valley + gully incision and micro relief.
 *   2. Slopes are centred differences of the exact column heights over +/- one voxel.
 *   3. 3D assembly per sample: surface plane SDF (perpendicular-corrected) + bounded 3D rock
 *      perturbation (strata bands give ledges/overhangs on cliffs) + cave air field blended with a
 *      smooth maximum, clamped to +/- FieldClampMeters and quantised with ExoSdf::MetersToUnits.
 *   4. Solid samples are classified by FExoGeologyModel::ClassifySolidSample with the cached
 *      column context; air samples store EExoMaterial::Air.
 *
 * Determinism: chunks derive every sample from its global lattice index:
 *   worldCm = double(Coord * Cells + (Index - 1)) * double(VoxelSizeCm)
 * so shared samples are bit-identical between neighbouring chunks and SampleField().
 */

namespace ExoGenDetail
{
	using ExoNoise::FNoise;
	using namespace ExoWorldGen;

	FORCEINLINE float Sat(float X)
	{
		return X < 0.0f ? 0.0f : (X > 1.0f ? 1.0f : X);
	}

	FORCEINLINE float LerpF(float A, float B, float T)
	{
		return A + (B - A) * T;
	}

	/** Smoothstep with a zero derivative at both edges. */
	FORCEINLINE float SStep(float E0, float E1, float X)
	{
		const float T = Sat((X - E0) / (E1 - E0));
		return T * T * (3.0f - 2.0f * T);
	}

	/** Polynomial smooth maximum (air-positive SDF blend), K > 0. */
	FORCEINLINE float SmaxF(float A, float B, float K)
	{
		const float D = K - FMath::Abs(A - B);
		if (D <= 0.0f)
		{
			return FMath::Max(A, B);
		}
		const float H = D / K;
		return FMath::Max(A, B) + H * H * K * 0.25f;
	}

	/** One cached terrain column: everything the 3D sampler needs for a column (x, z). */
	struct FColumn
	{
		float HeightCm;
		float Slope;
		float InvSlopeNorm;
		float MountainMask;
		float PlateauMask;
		float SandMask;
		float Moisture;
		float Temperature;
		float ValleyMask;
		float Erosion;
		float LowlandMask;
		float HighlandMask;
		float HillMask;
		/** 0..1 mask where near-surface caves are allowed (occasional cave entrances on gentle ground). */
		float Entrance;
		/** Depth (m, along the approximate surface normal) where cave fade-in starts for this column. */
		float FadeStartMeters;
		/** Bounded amplitude of the 3D rock perturbation (m). */
		float RockAmp;
		/** Horizontal phase (m) of the strata bands for this column. */
		float RockPhase;
	};

	// Terrain shaping constants (metres unless noted). Frequencies are 1/metres.
	constexpr float WarpBigAmp = 62.0f;
	constexpr float WarpBigInv = 1.0f / 700.0f;
	constexpr float WarpSmallAmp = 14.0f;
	constexpr float WarpSmallInv = 1.0f / 185.0f;

	constexpr float CaveRegionInvXZ = 1.0f / 78.0f;
	constexpr float CaveRegionInvY = 1.0f / 60.0f;
	constexpr float CaveRegionE0 = -0.20f;
	constexpr float CaveRegionE1 = 0.30f;
	constexpr float CaveWarpInv = 1.0f / 47.619f;   // 0.021
	constexpr float CaveWarpInvY = 1.0f / 41.667f;  // 0.024
	constexpr float CaveWarpAmpXZ = 12.0f;
	constexpr float CaveWarpAmpY = 13.0f;
	constexpr float CaveFadeMarginMeters = 0.55f;

	constexpr float RockBandS0 = 0.10f;
	constexpr float RockBandS1 = 0.80f;
}

// ============================================================================
// Implementation state (private to this translation unit)
// ============================================================================

struct FExoWorldGenerator::Impl
{
	using FColumn = ExoGenDetail::FColumn;

	uint32_t Seed = 0u;
	int32 ChunkCells = 32;
	float VoxelSizeCm = 100.0f;

	// Independent noise streams derived from the world seed.
	ExoNoise::FNoise Geo;     // macro geography, climate, warp
	ExoNoise::FNoise Ridge;   // ridged multifractals, valleys, gullies
	ExoNoise::FNoise Detail;  // rolling hills, micro relief, 3D rock perturbation
	ExoNoise::FNoise Cave;    // 3D worm tunnels, cheese chambers, warp

	Impl()
	{
		Reset(0u, 32, 100.0f);
	}

	void Reset(uint32 InSeed, int32 InCells, float InVoxel)
	{
		Seed = InSeed;
		ChunkCells = FMath::Clamp(InCells, 8, 64);
		VoxelSizeCm = (InVoxel > 0.0f) ? InVoxel : 100.0f;
		Geo.Init(Seed ^ 0x9E3779B9u);
		Ridge.Init(Seed ^ 0x85EBCA6Bu);
		Detail.Init(Seed ^ 0xC2B2AE35u);
		Cave.Init(Seed ^ 0x27D4EB2Fu);
	}

	// ------------------------------------------------------------------------ column model

	/** Full 2D column model. Pure function of (XCm, ZCm); slope fields are filled by Finalize*. */
	FColumn ComputeColumn(float XCm, float ZCm) const
	{
		using namespace ExoGenDetail;
		using ExoNoise::FNoise;

		const float X = XCm * 0.01f;
		const float Z = ZCm * 0.01f;

		FColumn C;

		// 1) Large-scale domain warp (organic coastlines, bent ranges, sinuous valleys).
		const float WbX = Geo.Fbm2D(X * WarpBigInv + 11.3f, Z * WarpBigInv - 7.1f, 2);
		const float WbZ = Geo.Fbm2D(X * WarpBigInv + 47.9f, Z * WarpBigInv + 51.2f, 2);
		const float WsX = Detail.Noise2D(X * WarpSmallInv - 31.7f, Z * WarpSmallInv + 18.9f);
		const float WsZ = Detail.Noise2D(X * WarpSmallInv + 77.7f, Z * WarpSmallInv - 52.4f);
		const float Wdx = WarpBigAmp * WbX + WarpSmallAmp * WsX;   // warped - raw
		const float Wdz = WarpBigAmp * WbZ + WarpSmallAmp * WsZ;

		// 2) Continental province: lowlands/basins <-> plains & hills <-> uplands.
		const float Cont = Geo.Fbm2D(X / 640.0f + 133.7f, Z / 640.0f - 77.3f, 4);
		const float Prov = Sat(0.5f + Cont * 1.6f);
		const float Lowland = 1.0f - SStep(0.21f, 0.39f, Prov);
		const float Upland = SStep(0.60f, 0.84f, Prov);

		// 3) Mountain-range belt: zero-crossing bands of a very low frequency warped fbm, gated by
		//    a 1 km amplitude field so individual ranges start and stop.
		const float BeltN = 1.0f - FMath::Abs(Geo.Fbm2D((X + 0.55f * Wdx) / 640.0f + 251.3f, (Z + 0.55f * Wdz) / 640.0f - 163.9f, 3));
		const float BeltAmp = SStep(-0.10f, 0.30f, Geo.Noise2D(X / 1150.0f + 419.1f, Z / 1150.0f + 77.7f));
		const float Belt = BeltN * (0.60f + 0.40f * BeltAmp);
		const float Mtn = SStep(0.805f, 0.90f, Belt);
		const float MtnEdge = SStep(0.05f, 0.45f, Mtn);
		const float MtnLow = 1.0f - MtnEdge;

		// 4) Climate.
		const float Moisture = Sat(0.5f + Geo.Fbm2D(X / 1100.0f + 811.3f, Z / 1100.0f - 529.1f, 3) * 1.5f);
		const float Temperature = Sat(0.5f + Geo.Fbm2D(X / 1700.0f - 307.7f, Z / 1700.0f + 913.3f, 2) * 1.7f);
		const float Dry = 0.5f + (0.5f - Moisture) + 0.05f * Lowland + (0.5f - Temperature) * 0.15f;
		const float Sand = SStep(0.66f, 0.86f, Dry);

		// 5) Plateaus (mesas), rocky highlands and rolling-hill coverage.
		const float PlatN = Geo.Fbm2D((X + 0.35f * Wdx) / 390.0f + 611.7f, (Z + 0.35f * Wdz) / 390.0f - 233.1f, 3);
		const float PlatRaw = SStep(0.775f, 0.83f, 0.5f + PlatN * 2.4f);
		const float Plateau = Sat(PlatRaw * MtnLow * (1.0f - Lowland) * (0.30f + 0.70f * SStep(0.30f, 0.70f, Prov)));
		const float Highland = Sat(Upland * MtnLow * (1.0f - 0.8f * Plateau));
		const float HillF = Geo.Fbm2D(X / 260.0f + 101.3f, Z / 260.0f - 59.7f, 3);
		const float Hill = Sat(SStep(-0.12f, 0.20f, HillF) * (1.0f - Lowland) * (1.0f - 0.9f * MtnEdge) * (1.0f - 0.85f * Plateau));

		// 6) Base plain / lowland basin elevation.
		const float Base = 12.0f + 12.0f * SStep(0.18f, 0.82f, Prov);
		const float LowBowl = SStep(-0.15f, 0.30f, Geo.Fbm2D(X / 210.0f - 83.3f, Z / 210.0f + 177.9f, 2));
		float H = Base - Lowland * (5.0f + 10.5f * LowBowl);

		// 7) Rolling plains and hills.
		const float Roll = Detail.Fbm2D(X / 130.0f + 211.1f, Z / 130.0f - 97.3f, 4);
		H += (4.0f + 5.0f * Hill) * Roll;
		H += Hill * 9.0f * Ridge.Ridged2D(X / 95.0f + 29.1f, Z / 95.0f - 61.3f, 4, 2.0f, 0.5f, 1.75f, 1.10f);

		// 8) Rocky highlands: uplifted, rugged, medium-scale ridged relief.
		const float HighR = Ridge.Ridged2D((X + 0.3f * Wdx) / 120.0f + 67.1f, (Z + 0.3f * Wdz) / 120.0f - 141.3f, 4, 2.0f, 0.5f, 1.75f, 1.12f);
		H += Highland * (9.0f + 17.0f * HighR);

		// 9) Mountain ranges: ridged multifractal softened by a closed-form talus limiter
		//    (min-plus relaxation H(p) = min(H(p), H(q) + S*|p-q|) over four diagonal taps 12 m away).
		float TalusLoss = 0.0f;
		if (Mtn > 0.01f)
		{
			const float Rx = (X + 0.5f * Wdx) / 178.0f + 311.3f;
			const float Rz = (Z + 0.5f * Wdz) / 178.0f - 157.7f;
			const float Mr = Ridge.Ridged2D(Rx, Rz, 6, 2.07f, 0.5f, 1.75f, 1.12f);
			const float Soft = SStep(-0.20f, 0.25f, Geo.Noise2D(X / 520.0f - 77.7f, Z / 520.0f + 331.1f));
			const float Strength = (0.25f + 0.55f * Soft) * SStep(0.02f, 0.25f, Mtn);
			const float TapStep = 12.0f / 178.0f;
			// 0.90 m/m talus slope limit expressed in ridge units over the 12*sqrt(2) m diagonal.
			constexpr float TalusAllow = (0.90f / 50.0f) * 12.0f * 1.41421356f;
			float MrRel = Mr;
			MrRel = FMath::Min(MrRel, Ridge.Ridged2D(Rx + TapStep, Rz + TapStep, 6, 2.07f, 0.5f, 1.75f, 1.12f) + TalusAllow);
			MrRel = FMath::Min(MrRel, Ridge.Ridged2D(Rx + TapStep, Rz - TapStep, 6, 2.07f, 0.5f, 1.75f, 1.12f) + TalusAllow);
			MrRel = FMath::Min(MrRel, Ridge.Ridged2D(Rx - TapStep, Rz + TapStep, 6, 2.07f, 0.5f, 1.75f, 1.12f) + TalusAllow);
			MrRel = FMath::Min(MrRel, Ridge.Ridged2D(Rx - TapStep, Rz - TapStep, 6, 2.07f, 0.5f, 1.75f, 1.12f) + TalusAllow);
			const float MrEff = LerpF(Mr, MrRel, Strength);
			TalusLoss = (Mr - MrEff) * Mtn;
			const float Shape = Sat((MrEff - 0.22f) / 0.78f);
			H += Mtn * (12.0f + 14.0f * Mtn) + Mtn * (8.0f + 24.0f * Mtn) * Shape;
		}

		// 10) Plateaus: flat mesa caps; the smoothstep transition of Plateau gives steep escarpments.
		if (Plateau > 0.0005f)
		{
			const float MesaTop = 32.0f + 9.0f * Upland + 3.0f * Detail.Fbm2D(X / 95.0f + 501.3f, Z / 95.0f - 127.7f, 2) + 6.0f * SStep(0.30f, 0.70f, Prov);
			H = LerpF(H, FMath::Max(H, MesaTop), Plateau);
		}

		// 11) Differential-erosion benches (closed-form terracing): the fractional height inside
		//     each bed is pushed through a smootherstep, flattening benches and steepening risers.
		const float TStr = 0.72f * Sat(Mtn * 1.2f + Highland * 0.85f + Plateau * 0.45f);
		if (TStr > 0.001f)
		{
			const float TStep = 6.5f + 3.0f * Geo.Noise2D(X / 340.0f + 901.1f, Z / 340.0f - 77.3f);
			const float Q = H / TStep;
			const float Qf = FMath::FloorToFloat(Q);
			const float Fq = Q - Qf;
			const float Sm = Fq * Fq * Fq * (Fq * (Fq * 6.0f - 15.0f) + 10.0f);
			const float G = Fq + TStr * (Sm - Fq);
			H = (Qf + G) * TStep;
		}

		// 12) Valleys (hydraulic incision): V-shaped channels along zero contours of a warped
		//     low-frequency fbm, deeper where the surrounding terrain is higher.
		const float Vn = Ridge.Fbm2D((X + 0.6f * Wdx) / 240.0f + 431.7f, (Z + 0.6f * Wdz) / 240.0f - 217.1f, 2);
		const float Vc0 = Sat(1.0f - FMath::Abs(Vn) * 2.1f);
		const float Vc2 = Vc0 * Vc0;
		const float VCarve = Vc2 * Vc2 * Vc0;
		const float VDepth = 3.0f + 5.0f * Hill + 9.0f * Highland + 8.0f * Mtn + 7.0f * Plateau;
		H -= VDepth * VCarve;

		// 13) Rills / gullies: finer, sharper incision concentrated in rock.
		const float Gn = Ridge.Fbm2D((X + 0.4f * Wdx) / 72.0f + 13.3f, (Z + 0.4f * Wdz) / 72.0f - 53.9f, 2);
		const float Gc0 = Sat(1.0f - FMath::Abs(Gn) * 2.2f);
		const float GCarve = Gc0 * Gc0 * Gc0;
		const float GDepth = 0.6f + 3.8f * Highland + 4.5f * Mtn + 2.8f * Plateau + 1.2f * Hill;
		H -= GDepth * GCarve;

		// 14) Micro relief.
		const float Micro = Detail.Fbm2D(X / 24.0f + 71.7f, Z / 24.0f - 139.1f, 2);
		H += (0.18f + 0.55f * Mtn + 0.45f * Highland + 0.22f * Hill + 0.25f * Plateau) * Micro;

		// 15) Clamp to the authored world height range.
		H = FMath::Clamp(H, HeightMinMeters, HeightMaxMeters);

		C.HeightCm = H * 100.0f;
		C.Slope = 0.0f;
		C.InvSlopeNorm = 1.0f;
		C.MountainMask = Mtn;
		C.PlateauMask = Plateau;
		C.SandMask = Sand;
		C.Moisture = Moisture;
		C.Temperature = Temperature;
		C.ValleyMask = VCarve;
		C.Erosion = Sat(TalusLoss * 2.2f + GCarve * (0.25f + 0.5f * Sat(Mtn + Highland)) + VCarve * 0.35f);
		C.LowlandMask = Lowland;
		C.HighlandMask = Highland;
		C.HillMask = Hill;
		C.Entrance = SStep(0.10f, 0.42f, Geo.Fbm2D(X / 240.0f + 73.3f, Z / 240.0f - 41.9f, 2));
		C.FadeStartMeters = CaveFlatFadeStartMeters;
		C.RockAmp = 0.18f;
		C.RockPhase = Geo.Noise2D(X / 180.0f - 51.1f, Z / 180.0f + 27.3f) * 9.0f;
		return C;
	}

	/** Fills the slope-dependent fields once the slope (rise/run, dimensionless) is known. */
	void FinalizeColumn(FColumn& C, float Slope) const
	{
		using namespace ExoGenDetail;
		C.Slope = Slope;
		C.InvSlopeNorm = 1.0f / FMath::Sqrt(1.0f + Slope * Slope);
		// Rough flat ground keeps a 4.5 m rock roof; steep cliffs (slope > ~1.15) let caves reach the
		// face; entrance zones shrink the roof on gentle ground so tunnels occasionally breach.
		C.FadeStartMeters = LerpF(CaveFlatFadeStartMeters, 0.0f, SStep(0.60f, 1.15f, Slope)) * (1.0f - 0.85f * C.Entrance);
		C.RockAmp = FMath::Clamp(0.18f + 1.0f * C.MountainMask + 0.5f * C.HighlandMask + 0.32f * C.HillMask + 0.45f * C.PlateauMask + 0.55f * Sat(Slope - 0.35f), 0.18f, 2.0f);
	}

	/** Slope from the exact column heights one voxel away (identical to the chunk grid cache). */
	void FinalizeWithNeighbourSlope(FColumn& C, float XCm, float ZCm) const
	{
		const float V = VoxelSizeCm;
		const float Inv2V = 1.0f / (2.0f * V);
		const float Sx = (ComputeColumn(XCm + V, ZCm).HeightCm - ComputeColumn(XCm - V, ZCm).HeightCm) * Inv2V;
		const float Sz = (ComputeColumn(XCm, ZCm + V).HeightCm - ComputeColumn(XCm, ZCm - V).HeightCm) * Inv2V;
		FinalizeColumn(C, FMath::Sqrt(Sx * Sx + Sz * Sz));
	}

	static FName BiomeName(const FColumn& C)
	{
		using namespace ExoGenDetail;
		static const FName NPlains(TEXT("Plains"));
		static const FName NHills(TEXT("Hills"));
		static const FName NMountains(TEXT("Mountains"));
		static const FName NPlateau(TEXT("Plateau"));
		static const FName NBadlands(TEXT("Badlands"));
		static const FName NRockyHighlands(TEXT("RockyHighlands"));
		static const FName NLowlands(TEXT("Lowlands"));
		static const FName NValley(TEXT("Valley"));

		if (C.MountainMask > 0.40f)
		{
			return NMountains;
		}
		if (C.SandMask > 0.50f && C.Moisture < 0.42f && (C.ValleyMask > 0.35f || C.Slope > 0.45f))
		{
			return NBadlands;
		}
		if (C.PlateauMask > 0.45f)
		{
			return NPlateau;
		}
		if (C.ValleyMask > 0.62f && C.MountainMask < 0.40f)
		{
			return NValley;
		}
		if (C.HighlandMask > 0.45f)
		{
			return NRockyHighlands;
		}
		if (C.LowlandMask > 0.50f)
		{
			return NLowlands;
		}
		if (C.HillMask > 0.45f || C.Slope > 0.30f)
		{
			return NHills;
		}
		return NPlains;
	}

	static FExoSurfaceSample MakeSurfaceSample(const FColumn& C)
	{
		using namespace ExoGenDetail;
		FExoSurfaceSample S;
		S.HeightCm = C.HeightCm;
		S.MountainMask = C.MountainMask;
		S.PlateauMask = C.PlateauMask;
		S.SandMask = C.SandMask;
		S.Moisture = C.Moisture;
		S.Temperature = C.Temperature;
		S.ValleyMask = C.ValleyMask;
		S.Erosion = C.Erosion;
		S.Slope = C.Slope;
		S.Biome = BiomeName(C);
		S.RockLineDepthMeters = FMath::Clamp(
			(1.5f + 0.8f * C.HighlandMask + 1.2f * C.MountainMask + 0.5f * C.HillMask + 0.6f * C.PlateauMask - 0.35f * C.SandMask) * (1.0f - 0.65f * Sat(C.Slope)),
			0.30f, 5.0f);
		return S;
	}

	FExoSurfaceSample SampleSurface(float XCm, float ZCm) const
	{
		FColumn C = ComputeColumn(XCm, ZCm);
		FinalizeWithNeighbourSlope(C, XCm, ZCm);
		return MakeSurfaceSample(C);
	}

	/** Column built from a public surface sample (used by SampleCaveAirMeters). */
	FColumn ColumnFromSurface(float XCm, float ZCm, const FExoSurfaceSample& S) const
	{
		FColumn C = ComputeColumn(XCm, ZCm);
		C.HeightCm = S.HeightCm;
		C.MountainMask = S.MountainMask;
		C.PlateauMask = S.PlateauMask;
		C.SandMask = S.SandMask;
		C.Moisture = S.Moisture;
		C.Temperature = S.Temperature;
		C.ValleyMask = S.ValleyMask;
		C.Erosion = S.Erosion;
		FinalizeColumn(C, FMath::Max(0.0f, S.Slope));
		return C;
	}

	// ------------------------------------------------------------------------ caves

	/**
	 * Cave air field in metres (positive inside cave air). Returns false when the point is outside
	 * the cave zone (no cave air can exist there, so the caller must leave the surface SDF alone).
	 *  - Region: cheap 3D value noise gates karst zones (Region == 0 -> nothing is evaluated).
	 *  - Tunnels: intersection of two warped zero-isosurfaces (a 3D "noodle" network).
	 *  - Chambers: thresholded 2-octave fbm3 blobs below ~10 m depth.
	 *  - Depth fade: S = Region * Fade(overburden) * Deep(overburden); Air = AirRaw*S - (1-S)*margin.
	 */
	FORCEINLINE bool ComputeCaveAir(const FColumn& C, float X, float Y, float Z, float Overburden, float& OutAir) const
	{
		using namespace ExoGenDetail;

		const float RegN = Cave.Value3D(X * CaveRegionInvXZ + 3.1f, Y * CaveRegionInvY + 7.7f, Z * CaveRegionInvXZ - 5.3f);
		const float Region = SStep(CaveRegionE0, CaveRegionE1, RegN);
		if (Region <= 0.0f)
		{
			return false;
		}

		const float Fade = SStep(C.FadeStartMeters, C.FadeStartMeters + CaveFadeRangeMeters, Overburden);
		const float Deep = 1.0f - SStep(50.0f, CaveMaxDepthMeters, Overburden);
		const float S = Region * Fade * Deep;
		if (S <= 0.002f)
		{
			return false;
		}

		// Organic 3D warp: sinuous tunnels that rise and dive (vertical component drives entrances).
		const float Twx = X + CaveWarpAmpXZ * Cave.Noise3D(X * CaveWarpInv + 5.1f, Y * CaveWarpInvY, Z * CaveWarpInv - 2.3f);
		const float Twy = Y + CaveWarpAmpY * Cave.Noise3D(X * CaveWarpInv - 7.7f, Y * CaveWarpInvY + 3.1f, Z * CaveWarpInv + 9.2f);
		const float Twz = Z + CaveWarpAmpXZ * Cave.Noise3D(X * CaveWarpInv + 1.9f, Y * CaveWarpInvY - 8.4f, Z * CaveWarpInv + 4.6f);

		// Worm tunnels: distance to the intersection curve of two noise zero sets, in metres.
		const float N1 = Cave.Fbm3D(Twx / 44.0f + 13.7f, Twy / 44.0f - 5.2f, Twz / 44.0f + 9.4f, 2);
		const float N2 = Cave.Noise3D(Twx / 36.0f - 7.1f, Twy / 32.0f + 11.3f, Twz / 36.0f + 3.9f);
		const float D1 = N1 * 44.0f;
		const float D2 = N2 * 36.0f;
		const float Radius = TubeRadiusMinMeters + (TubeRadiusMaxMeters - TubeRadiusMinMeters) * SStep(5.0f, 32.0f, Overburden);
		float Air = Radius - FMath::Sqrt(D1 * D1 + D2 * D2);

		// Cheese chambers: sparse rounded blobs at depth.
		if (Overburden > ChamberMinDepthMeters)
		{
			const float Ch = Cave.Fbm3D(X / 64.0f + 31.1f, Y / 42.0f - 17.3f, Z / 64.0f + 5.9f, 2);
			Air = FMath::Max(Air, (Ch - ChamberThreshold) * ChamberScaleMeters);
		}

		OutAir = Air * S - (1.0f - S) * CaveFadeMarginMeters;
		return true;
	}

	/** Approximate cave air for a point when the caller already has a public surface sample. */
	float SampleCaveAirMeters(const FVector& WorldPosCm, const FExoSurfaceSample& Surface) const
	{
		using namespace ExoGenDetail;
		// Unreal world: X/Y horizontal, Z up. The internal cave model is expressed in a
		// heightfield frame where the second horizontal axis is internal Z and "up" is internal Y:
		//   internal (X, Y, Z) = (world X, world Z, world Y).
		const float XCm = static_cast<float>(WorldPosCm.X);
		const float YHorizCm = static_cast<float>(WorldPosCm.Y);
		const FColumn C = ColumnFromSurface(XCm, YHorizCm, Surface);
		const float X = static_cast<float>(WorldPosCm.X * 0.01);
		const float Y = static_cast<float>(WorldPosCm.Z * 0.01);
		const float Z = static_cast<float>(WorldPosCm.Y * 0.01);
		const float Overburden = (C.HeightCm * 0.01f - Y) * C.InvSlopeNorm;
		if (Overburden <= C.FadeStartMeters || Overburden >= CaveMaxDepthMeters)
		{
			return -FieldClampMeters;
		}
		float Air = 0.0f;
		if (!ComputeCaveAir(C, X, Y, Z, Overburden, Air))
		{
			return -FieldClampMeters;
		}
		return Air;
	}

	// ------------------------------------------------------------------------ 3D field sample

	/**
	 * Final air-positive SDF in metres for one sample given its cached column and the
	 * perpendicular-corrected surface signed distance SurfMeters. Shared by GenerateChunk and
	 * SampleField so both produce identical values.
	 */
	FORCEINLINE float EvaluateSdfMeters(const FColumn& C, float X, float Y, float Z, float SurfMeters) const
	{
		using namespace ExoGenDetail;

		float S = SurfMeters;

		// 3D rock perturbation: only near the surface where it can move the iso-surface. Bounded by
		// RockAmp * (1.25 + 0.55) <= 3.6 m. The strata band (a smooth downward step every ~2.7 m of
		// height) makes cliff faces fold into ledges/overhangs.
		const float RockReach = 1.82f * C.RockAmp + 0.02f;
		if (S > -RockReach && S < RockReach)
		{
			const float N = Detail.Fbm3D(X * 0.085f + 17.3f, Y * 0.11f - 4.1f, Z * 0.085f + 9.7f, 2);
			float Fb = (Y + C.RockPhase) / RockBandPeriodMeters;
			Fb -= FMath::FloorToFloat(Fb);
			const float Band = 0.5f - SStep(RockBandS0, RockBandS1, Fb);
			S += C.RockAmp * (1.25f * N + 1.1f * Band);
		}

		// Caves: only inside the depth window where the fade can be non-zero.
		const float Overburden = -SurfMeters;
		if (Overburden > C.FadeStartMeters && Overburden < CaveMaxDepthMeters)
		{
			float CaveAir = 0.0f;
			if (ComputeCaveAir(C, X, Y, Z, Overburden, CaveAir))
			{
				if (CaveAir > S - CaveBlendK)
				{
					S = SmaxF(S, CaveAir, CaveBlendK);
				}
			}
		}

		return FMath::Clamp(S, -FieldClampMeters, FieldClampMeters);
	}

	static void FillGeologyContext(const FColumn& C, FExoGeologyContext& Ctx)
	{
		Ctx.SurfaceHeightCm = C.HeightCm;
		Ctx.Slope = C.Slope;
		Ctx.MountainMask = C.MountainMask;
		Ctx.SandMask = C.SandMask;
		Ctx.Moisture = C.Moisture;
	}

	/** Single-sample query (SampleField): full column + neighbour slope, then the shared pipeline. */
	void SamplePoint(const FVector& WorldPosCm, float& OutSdfMeters, EExoMaterial& OutMaterial, const FExoGeologyModel& Geology) const
	{
		// World is Z-up. Column cache is indexed by its two horizontal axes (world X, world Y);
		// the shared 3D pipeline is evaluated in the heightfield frame (X, up=world Z, Y).
		const float XCm = static_cast<float>(WorldPosCm.X);
		const float YHorizCm = static_cast<float>(WorldPosCm.Y);
		FColumn C = ComputeColumn(XCm, YHorizCm);
		FinalizeWithNeighbourSlope(C, XCm, YHorizCm);

		const float X = static_cast<float>(WorldPosCm.X * 0.01);
		const float Y = static_cast<float>(WorldPosCm.Z * 0.01);
		const float Z = static_cast<float>(WorldPosCm.Y * 0.01);
		const float Surf = (Y - C.HeightCm * 0.01f) * C.InvSlopeNorm;
		float SdfCm = EvaluateSdfMeters(C, X, Y, Z, Surf) * 100.0f;
		uint8 MatByte = static_cast<uint8>(EExoMaterial::Air);

		if (SdfCm < 0.0f)
		{
			FExoGeologyContext Ctx;
			FillGeologyContext(C, Ctx);
			EExoMaterial Mat = Geology.ClassifySolidSample(WorldPosCm, Ctx);
			if (Mat == EExoMaterial::Air || Mat == EExoMaterial::Count)
			{
				Mat = EExoMaterial::Stone;
			}
			MatByte = static_cast<uint8>(Mat);
		}

		// Stage 3 hydrology carve hook (identical arithmetic to GenerateChunk's column path).
		SdfCm = ExoHydrology::ApplyCarveCm(Seed, XCm, YHorizCm, static_cast<float>(WorldPosCm.Z), C.HeightCm, SdfCm, MatByte);

		const int16 Units = ExoSdf::CmToUnits(SdfCm);
		OutSdfMeters = static_cast<float>(Units) / ExoWorldConst::SdfUnitsPerMeter;
		OutMaterial = (Units >= 0) ? EExoMaterial::Air : static_cast<EExoMaterial>(MatByte);
	}

	// ------------------------------------------------------------------------ spawn search

	bool EvaluateSpawnCandidate(float XCm, float ZCm, bool bRelaxed, float& OutScore, float* OutGreen = nullptr, float* OutDry = nullptr) const
	{
		using namespace ExoGenDetail;
		FColumn C = ComputeColumn(XCm, ZCm);
		FinalizeWithNeighbourSlope(C, XCm, ZCm);
		const float Hm = C.HeightCm * 0.01f;

		const float MinH = bRelaxed ? 6.0f : 8.0f;
		const float MaxH = bRelaxed ? 38.0f : 33.0f;
		const float MaxSlope = bRelaxed ? 0.38f : 0.26f;
		const float MaxMtn = bRelaxed ? 0.35f : 12.0f * 0.01f;
		if (Hm < MinH || Hm > MaxH || C.Slope > MaxSlope)
		{
			return false;
		}
		if (C.MountainMask > MaxMtn || C.PlateauMask > 0.25f || C.LowlandMask > 0.35f || C.HighlandMask > 0.6f || C.SandMask > 0.85f)
		{
			return false;
		}

		const float X = XCm * 0.01f;
		const float Z = ZCm * 0.01f;

		// Ground clearance at the candidate (rock bumps / cave mouths can raise or breach the SDF).
		if (EvaluateSdfMeters(C, X, Hm, Z, 0.0f) < 0.10f)
		{
			return false;
		}
		// No cave air directly beneath the landing spot.
		if (EvaluateSdfMeters(C, X, Hm - 1.6f, Z, -1.6f * C.InvSlopeNorm) > 0.0f)
		{
			return false;
		}
		// Neighbouring ground at 3.5 m in the four cardinal directions must also be solid, airy at
		// head height and roughly level (no ledge edge / overhang).
		static const float DirX[4] = { 1.0f, -1.0f, 0.0f, 0.0f };
		static const float DirZ[4] = { 0.0f, 0.0f, 1.0f, -1.0f };
		for (int32 I = 0; I < 4; ++I)
		{
			const float Qx = X + DirX[I] * 3.5f;
			const float Qz = Z + DirZ[I] * 3.5f;
			if (EvaluateSdfMeters(C, Qx, Hm - 0.25f, Qz, -0.25f * C.InvSlopeNorm) < -1.2f)
			{
				return false;   // stray rock spike at foot level nearby
			}
		}

		// Stage 3 hydrology: keep the spawn on dry meadow clear of rivers, lakes and their wet banks
		// (reject any water/wetness inside ~10 m; relaxed pass only penalises so a fallback still exists).
		float HydroPenalty = 0.0f;
		{
			float MaxWet = ExoHydrology::GetBaselineWetness(Seed, XCm, ZCm, C.HeightCm + 15.0f);
			bool bWaterNear = ExoHydrology::SampleColumn(Seed, XCm, ZCm).Type != EExoWaterBody::None;
			static const float RingX[8] = { 1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f, 0.0f, 0.70710678f };
			static const float RingZ[8] = { 0.0f, 0.70710678f, 1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f };
			for (int32 I = 0; I < 8; ++I)
			{
				const float PX = XCm + RingX[I] * 1050.0f;
				const float PZ = ZCm + RingZ[I] * 1050.0f;
				MaxWet = FMath::Max(MaxWet, ExoHydrology::GetBaselineWetness(Seed, PX, PZ, C.HeightCm - 80.0f));
			}
			if (bWaterNear || MaxWet > 0.15f)
			{
				if (!bRelaxed)
				{
					return false;
				}
				HydroPenalty = 3.0f + 2.0f * MaxWet;
			}
		}

		// Shared turf field (Stage 2.5): prefer a lush, low-dry meadow so the default spawn stands on
		// green ground with dense grass. Sampled at the candidate and a 5 m cardinal ring, using the
		// same ExoTurf::Sample contract as the mesher UV1 / vegetation density. Deterministic.
		float GreenAvg = 0.0f;
		float DryAvg = 0.0f;
		{
			static const float OffX[5] = { 0.0f, 500.0f, -500.0f, 0.0f, 0.0f };
			static const float OffZ[5] = { 0.0f, 0.0f, 0.0f, 500.0f, -500.0f };
			int32 NumGreen = 0;
			uint8 TopMat = static_cast<uint8>(EExoMaterial::Soil);
			{
				FExoGeologyModel Geology;
				Geology.Initialize(Seed);
				FExoGeologyContext Ctx;
				FillGeologyContext(C, Ctx);
				// World axes: X / horizontal-Y are (XCm, ZCm); world Z is up.
				EExoMaterial Mat = Geology.ClassifySolidSample(FVector(XCm, ZCm, C.HeightCm - 30.0f), Ctx);
				if (Mat == EExoMaterial::Air || Mat == EExoMaterial::Count)
				{
					Mat = EExoMaterial::Stone;
				}
				TopMat = static_cast<uint8>(Mat);
			}
			if (TopMat == static_cast<uint8>(EExoMaterial::Soil) || TopMat == static_cast<uint8>(EExoMaterial::Sand))
			{
				for (int32 I = 0; I < 5; ++I)
				{
					const float SX = XCm + OffX[I];
					const float SZ = ZCm + OffZ[I];
					const float SHeight = (I == 0) ? C.HeightCm : ComputeColumn(SX, SZ).HeightCm;
					const ExoTurf::FSample S = ExoTurf::Sample(Seed, SX, SZ, SHeight, C.Slope, TopMat);
					GreenAvg += S.Green;
					DryAvg += S.Dry;
					++NumGreen;
				}
			}
			if (NumGreen > 0)
			{
				GreenAvg /= static_cast<float>(NumGreen);
				DryAvg /= static_cast<float>(NumGreen);
			}
		}
		const float MeadowFlat = 1.0f - SStep(0.05f, 0.24f, C.Slope);
		const float Meadow = GreenAvg * MeadowFlat * (1.0f - 0.75f * DryAvg);
		if (OutGreen)
		{
			*OutGreen = GreenAvg;
		}
		if (OutDry)
		{
			*OutDry = DryAvg;
		}

		const float DistM = FMath::Sqrt(XCm * XCm + ZCm * ZCm) * 0.01f;
		float Score = 2.4f;
		Score -= 2.6f * C.Slope;
		// Mild elevation preference: the meadow term below must dominate the old hard pull to 18 m,
		// otherwise a bare dirt patch at 18 m beats a lush pasture at 12-26 m.
		Score -= 0.35f * FMath::Abs(Hm - 18.0f);
		Score -= 2.5f * C.MountainMask;
		Score -= 1.2f * C.PlateauMask;
		Score -= 0.6f * C.LowlandMask;
		Score -= 0.4f * C.HighlandMask;
		Score += 0.45f * C.HillMask;
		Score += 0.30f * C.ValleyMask;
		Score += 0.35f * (1.0f - C.SandMask);
		Score += 0.25f * (1.0f - FMath::Abs(C.Moisture - 0.55f) * 2.0f);
		Score += 3.0f * Meadow;
		Score -= 1.0f * DryAvg * GreenAvg;
		Score -= 0.0016f * DistM;
		Score -= HydroPenalty;
		if (bRelaxed)
		{
			Score -= 1.0f;
		}
		OutScore = Score;
		return true;
	}

	FVector FindSpawnPoint() const
	{
		using namespace ExoGenDetail;
		// Golden-angle spiral around the origin, snapped to whole metres (candidate cache friendly).
		const float Phase = (static_cast<float>(Seed & 1023u) * (6.2831853f / 1024.0f)) + 0.35f;
		const float SpacingM = 34.0f;
		FVector Best(0.0, 300.0, 0.0);
		float BestScore = -1.0e9f;
		float BestGreen = 0.0f;
		float BestDry = 0.0f;
		bool bFound = false;

		// Pass 0: preferred plains/hills; pass 1: relaxed (only if pass 0 found nothing).
		for (int32 Pass = 0; Pass < 2 && !bFound; ++Pass)
		{
			const bool bRelaxed = (Pass == 1);
			const int32 MaxSamples = bRelaxed ? 520 : 240;
			for (int32 K = 0; K < MaxSamples; ++K)
			{
				const float R = SpacingM * FMath::Sqrt(static_cast<float>(K));
				const float Ang = Phase + static_cast<float>(K) * 2.39996323f;
				const float XCm = FMath::RoundToFloat(R * FMath::Cos(Ang)) * 100.0f;
				const float ZCm = FMath::RoundToFloat(R * FMath::Sin(Ang)) * 100.0f;
				float Score = 0.0f;
				float CandGreen = 0.0f;
				float CandDry = 0.0f;
				if (EvaluateSpawnCandidate(XCm, ZCm, bRelaxed, Score, &CandGreen, &CandDry))
				{
					bFound = true;
					if (Score > BestScore)
					{
						BestScore = Score;
						BestGreen = CandGreen;
						BestDry = CandDry;
						// Spawn search works on the 2D column plane (X, Y); world output is Z-up.
						Best = FVector(static_cast<double>(XCm), static_cast<double>(ZCm), static_cast<double>(ComputeColumn(XCm, ZCm).HeightCm + SpawnClearanceCm));
					}
					// Early-out threshold includes the meadow bonus (up to +3.0) so a merely flat dry
					// spot does not stop the search before a genuinely lush meadow candidate is seen.
					if (!bRelaxed && K >= 44 && BestScore > 4.8f)
					{
						K = MaxSamples;   // good enough: stop early
					}
				}
			}
		}

		if (!bFound)
		{
			// Extremely rare: the origin neighbourhood is all cliff / basin / mountain. Use a fixed
			// point 600 m out so the result is still deterministic and above the sampled ground.
			const float XCm = FMath::RoundToFloat(600.0f * FMath::Cos(Phase)) * 100.0f;
			const float ZCm = FMath::RoundToFloat(600.0f * FMath::Sin(Phase)) * 100.0f;
			const float Hcm = ComputeColumn(XCm, ZCm).HeightCm;
			Best = FVector(static_cast<double>(XCm), static_cast<double>(ZCm), static_cast<double>(Hcm + SpawnClearanceCm));
		}
		UE_LOG(LogExoGen, Log, TEXT("Spawn point: (%.0f, %.0f, %.0f) cm, score %.2f, turf green %.2f dry %.2f (seed %u)"),
			Best.X, Best.Y, Best.Z, BestScore, BestGreen, BestDry, Seed);
		return Best;
	}

	// ------------------------------------------------------------------------ chunk generation

	void GenerateChunk(const FIntVector& Coord, FExoChunkData& Out) const
	{
		using namespace ExoGenDetail;

		const int32 Cells = ChunkCells;
		const float Voxel = VoxelSizeCm;
		Out.Allocate(Cells, Voxel);
		Out.Coord = Coord;
		Out.WorldSeed = Seed;

		const int32 D = Cells + 3;          // sample grid side (ghost on both sides)
		const int32 CDim = Cells + 5;       // column cache side with one extra halo for slopes
		const double Vd = static_cast<double>(Voxel);
		const float Inv2V = 1.0f / (2.0f * Voxel);

		// World axes: X/Y horizontal, Z up. Sample index (ix, iy, iz) maps to global lattice
		// (Coord * Cells + index - 1) on each axis, so shared samples are globally consistent.
		const int64 GX0 = static_cast<int64>(Coord.X) * Cells - 1;
		const int64 GY0 = static_cast<int64>(Coord.Y) * Cells - 1;
		const int64 GZ0 = static_cast<int64>(Coord.Z) * Cells - 1;

		// 2D column cache in the horizontal X/Y plane. Cache column (ix+1, iy+1) serves sample
		// column (ix, iy) and retains the +/-2 halo needed for centred slope differences.
		TArray<FColumn> Cols;
		Cols.SetNumUninitialized(CDim * CDim);
		{
			float ColX[72];
			float ColY[72];
			const int32 NC = FMath::Min(CDim, 72);
			for (int32 c = 0; c < NC; ++c)
			{
				ColX[c] = static_cast<float>(static_cast<double>(static_cast<int64>(Coord.X) * Cells + c - 2) * Vd);
				ColY[c] = static_cast<float>(static_cast<double>(static_cast<int64>(Coord.Y) * Cells + c - 2) * Vd);
			}
			for (int32 cx = 0; cx < CDim; ++cx)
			{
				FColumn* Row = &Cols[cx * CDim];
				for (int32 cy = 0; cy < CDim; ++cy)
				{
					Row[cy] = ComputeColumn(ColX[cx], ColY[cy]);
				}
			}
			for (int32 cx = 1; cx < CDim - 1; ++cx)
			{
				FColumn* Row = &Cols[cx * CDim];
				const FColumn* RowP = &Cols[(cx + 1) * CDim];
				const FColumn* RowM = &Cols[(cx - 1) * CDim];
				for (int32 cy = 1; cy < CDim - 1; ++cy)
				{
					const float Sx = (RowP[cy].HeightCm - RowM[cy].HeightCm) * Inv2V;
					const float Sy = (Row[cy + 1].HeightCm - Row[cy - 1].HeightCm) * Inv2V;
					FinalizeColumn(Row[cy], FMath::Sqrt(Sx * Sx + Sy * Sy));
				}
			}
		}

		FExoGeologyModel Geology;
		Geology.Initialize(Seed);

		int16* const SdfData = Out.Sdf.GetData();
		uint8* const MatData = Out.Material.GetData();

		constexpr int16 ClampUnits = static_cast<int16>(static_cast<int32>(FieldClampMeters * ExoWorldConst::SdfUnitsPerMeter + 0.5f));
		constexpr float AirFastMeters = FieldClampMeters + MaxRockPerturbMeters;   // guaranteed air
		constexpr float SolidFastMeters = -(CaveMaxDepthMeters + 0.05f);           // below the cave window

		double WX[72];
		double WY[72];
		double WZ[72];
		float Xm[72];   // shared 3D frame: (X, Y=up, Z) = (world X, world Z, world Y)
		float Ym[72];   // internal Y (vertical) = world Z
		float Zm[72];   // internal Z (horizontal) = world Y
		const int32 ND = FMath::Min(D, 72);
		for (int32 i = 0; i < ND; ++i)
		{
			WX[i] = static_cast<double>(GX0 + i) * Vd;
			WY[i] = static_cast<double>(GY0 + i) * Vd;
			WZ[i] = static_cast<double>(GZ0 + i) * Vd;
			Xm[i] = static_cast<float>(WX[i] * 0.01);
			Ym[i] = static_cast<float>(WZ[i] * 0.01);
			Zm[i] = static_cast<float>(WY[i] * 0.01);
		}

		// Stage 3 hydrology carve columns: computed once per horizontal sample column (D x D)
		// and only when a water footprint / bank overlaps the chunk (dry chunks pay one cheap
		// overlap test). Every column is evaluated from world XY alone, so chunk borders match.
		TArray<ExoHydrology::FCarveColumn> CarveCols;
		bool bCarve = false;
		if (D == ND)
		{
			bCarve = ExoHydrology::ChunkNeedsCarve(Seed, static_cast<float>(WX[0]), static_cast<float>(WX[D - 1]), static_cast<float>(WY[0]), static_cast<float>(WY[D - 1]));
			if (bCarve)
			{
				CarveCols.SetNumUninitialized(D * D);
				for (int32 ix = 0; ix < D; ++ix)
				{
					const float Xcm = static_cast<float>(WX[ix]);
					for (int32 iy = 0; iy < D; ++iy)
					{
						const FColumn& C = Cols[(ix + 1) * CDim + (iy + 1)];
						ExoHydrology::PrepareCarveColumn(Seed, Xcm, static_cast<float>(WY[iy]), C.HeightCm, CarveCols[ix * D + iy]);
					}
				}
			}
		}

		// Sample loops: ix, iy outer, iz inner so writes are contiguous along Z (Index = (X*D + Y)*D + Z).
		for (int32 ix = 0; ix < D; ++ix)
		{
			const float XmCol = Xm[ix];
			for (int32 iy = 0; iy < D; ++iy)
			{
				const FColumn& C = Cols[(ix + 1) * CDim + (iy + 1)];
				const float Zi = Zm[iy];
				int16* const SdfRow = SdfData + (ix * D + iy) * D;
				uint8* const MatRow = MatData + (ix * D + iy) * D;
				ExoHydrology::FCarveColumn CarveCol;
				if (bCarve)
				{
					CarveCol = CarveCols[ix * D + iy];
				}

				for (int32 iz = 0; iz < D; ++iz)
				{
					const float Yi = Ym[iz];
					const float Surf = (Yi - C.HeightCm * 0.01f) * C.InvSlopeNorm;

					if (Surf >= AirFastMeters)
					{
						SdfRow[iz] = ClampUnits;
						MatRow[iz] = static_cast<uint8>(EExoMaterial::Air);
						continue;
					}

					if (Surf <= SolidFastMeters)
					{
						SdfRow[iz] = static_cast<int16>(-ClampUnits);
						FExoGeologyContext Ctx;
						FillGeologyContext(C, Ctx);
						const FVector Pos(WX[ix], WY[iy], WZ[iz]);
						EExoMaterial Mat = Geology.ClassifySolidSample(Pos, Ctx);
						if (Mat == EExoMaterial::Air || Mat == EExoMaterial::Count)
						{
							Mat = EExoMaterial::Stone;
						}
						MatRow[iz] = static_cast<uint8>(Mat);
						continue;
					}

					float SdfCm = EvaluateSdfMeters(C, XmCol, Yi, Zi, Surf) * 100.0f;
					uint8 MatByte = static_cast<uint8>(EExoMaterial::Air);
					if (SdfCm < 0.0f)
					{
						FExoGeologyContext Ctx;
						FillGeologyContext(C, Ctx);
						const FVector Pos(WX[ix], WY[iy], WZ[iz]);
						EExoMaterial Mat = Geology.ClassifySolidSample(Pos, Ctx);
						if (Mat == EExoMaterial::Air || Mat == EExoMaterial::Count)
						{
							Mat = EExoMaterial::Stone;
						}
						MatByte = static_cast<uint8>(Mat);
					}

					// Same helper as SampleField / CarveSdfCm: subtractive air carve + bed/bank material shell.
					SdfCm = ExoHydrology::ApplyCarveColumnCm(CarveCol, static_cast<float>(WZ[iz]), SdfCm, MatByte);

					const int16 Units = ExoSdf::CmToUnits(SdfCm);
					SdfRow[iz] = Units;
					MatRow[iz] = (Units >= 0) ? static_cast<uint8>(EExoMaterial::Air) : MatByte;
				}
			}
		}
	}

};

// ============================================================================
// FExoWorldGenerator public API
// ============================================================================

FExoWorldGenerator::FExoWorldGenerator()
	: ImplPtr(MakeUnique<FExoWorldGenerator::Impl>())
{
}

FExoWorldGenerator::~FExoWorldGenerator() = default;
FExoWorldGenerator::FExoWorldGenerator(FExoWorldGenerator&&) noexcept = default;
FExoWorldGenerator& FExoWorldGenerator::operator=(FExoWorldGenerator&&) noexcept = default;

void FExoWorldGenerator::Initialize(uint32 InSeed, int32 InChunkCells, float InVoxelSizeCm)
{
	if (!ImplPtr.IsValid())
	{
		ImplPtr = MakeUnique<FExoWorldGenerator::Impl>();
	}
	ImplPtr->Reset(InSeed, InChunkCells, InVoxelSizeCm);
	UE_LOG(LogExoGen, Log, TEXT("World generator initialised: seed=%u cells=%d voxel=%.1f cm (height %.0f..%.0f m, SDF clamp +/-%.0f m)"),
		ImplPtr->Seed, ImplPtr->ChunkCells, ImplPtr->VoxelSizeCm, ExoWorldGen::HeightMinMeters, ExoWorldGen::HeightMaxMeters, ExoWorldGen::FieldClampMeters);
}

uint32 FExoWorldGenerator::GetSeed() const
{
	return ImplPtr.IsValid() ? ImplPtr->Seed : 0u;
}

int32 FExoWorldGenerator::GetChunkCells() const
{
	return ImplPtr.IsValid() ? ImplPtr->ChunkCells : ExoWorldConst::DefaultChunkCells;
}

float FExoWorldGenerator::GetVoxelSizeCm() const
{
	return ImplPtr.IsValid() ? ImplPtr->VoxelSizeCm : ExoWorldConst::DefaultVoxelSizeCm;
}

FExoSurfaceSample FExoWorldGenerator::SampleSurface(float XCm, float ZCm) const
{
	return ImplPtr.IsValid() ? ImplPtr->SampleSurface(XCm, ZCm) : FExoSurfaceSample();
}

float FExoWorldGenerator::GetHeightCm(float XCm, float ZCm) const
{
	return ImplPtr.IsValid() ? ImplPtr->ComputeColumn(XCm, ZCm).HeightCm : 0.0f;
}

FVector FExoWorldGenerator::FindSpawnPointCm() const
{
	return ImplPtr.IsValid() ? ImplPtr->FindSpawnPoint() : FVector(0.0, 300.0, 0.0);
}

void FExoWorldGenerator::GenerateChunk(const FIntVector& Coord, FExoChunkData& Out) const
{
	if (!ImplPtr.IsValid())
	{
		return;
	}
	ImplPtr->GenerateChunk(Coord, Out);
}

void FExoWorldGenerator::SampleField(const FVector& WorldPosCm, float& OutSdfMeters, EExoMaterial& OutMaterial) const
{
	if (!ImplPtr.IsValid())
	{
		OutSdfMeters = ExoWorldGen::FieldClampMeters;
		OutMaterial = EExoMaterial::Air;
		return;
	}
	FExoGeologyModel Geology;
	Geology.Initialize(ImplPtr->Seed);
	ImplPtr->SamplePoint(WorldPosCm, OutSdfMeters, OutMaterial, Geology);
}

bool FExoWorldGenerator::IsChunkAllAir(const FIntVector& Coord) const
{
	if (!ImplPtr.IsValid())
	{
		return true;
	}
	// Smallest ghost sample Z (world up) vs. the conservative global ceiling of all solid samples.
	const double Extent = static_cast<double>(ImplPtr->ChunkCells) * static_cast<double>(ImplPtr->VoxelSizeCm);
	const double MinGhostZ = static_cast<double>(Coord.Z) * Extent - static_cast<double>(ImplPtr->VoxelSizeCm);
	return MinGhostZ > static_cast<double>(ExoWorldGen::MaxTerrainTopCm);
}

float FExoWorldGenerator::SampleCaveAirMeters(const FVector& WorldPosCm, const FExoSurfaceSample& Surface) const
{
	return ImplPtr.IsValid() ? ImplPtr->SampleCaveAirMeters(WorldPosCm, Surface) : -ExoWorldGen::FieldClampMeters;
}
