#include "Vegetation/ExoVegetationGenerator.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Vegetation/ExoVegGenNoise.h"
#include "Voxel/ExoVoxelData.h"
#include "WorldGen/ExoTurfField.h"
#include "HAL/PlatformTime.h"

using enum EVegetationSpecies;

/**
 * Stage 2 deterministic vegetation placement (Agent 1 — Vegetation Architecture).
 *
 * Pipeline per surface chunk (see VEGETATION_ARCHITECTURE.md):
 *   1. Quick reject: scan the dense SDF columns for a top air->solid crossing inside this chunk's
 *      vertical layer. All-air / all-solid / sub-surface chunks return immediately.
 *   2. Climate cache: one WorldGenerator.SampleSurface() call per node of a world-aligned 4 m grid
 *      covering the chunk (+ margin). Candidate cells bilinearly interpolate this cache, so the
 *      expensive 2D column model is never evaluated per plant.
 *   3. World-space hash noise (forest patches, ecotone/clearings, fine clumps, wetness) + climate
 *      masks -> EvalBiome() -> per-layer acceptance probability -> per-cell hash roll.
 *   4. Ownership: a candidate cell belongs to the chunk column that contains its jittered anchor
 *      XY, and is emitted only by the chunk layer that contains the refined top surface
 *      floor(surfaceZ / ChunkSize) == Coord.Z. Neighbouring chunks never evaluate the same anchor,
 *      so every world cell is emitted at most once, regardless of load order.
 *   5. Terrain validation: the anchor's top surface is found from above in the local SDF via
 *      SampleSdfCm (trilinear), bracketed at half-voxel steps and bisected; the base is placed on
 *      the inward iso-surface normal, then probed (5 cm / 15 cm clearance, support below, roof
 *      rejection from the SDF gradient, top material rules).
 *
 * No UObjects, no engine world access, no static mutable state: safe inside the chunk job.
 */

/** Internal linkage helpers; a named namespace keeps unity builds free of name clashes. */
namespace ExoVegGenDetail
{
	using namespace ExoVegGen;

	// ------------------------------------------------------------------ grids & limits

	/** Candidate grids are world-aligned in XY (cell index * CellCm). */
	constexpr float TreeCellCm = 600.0f;
	constexpr float ShrubCellCm = 300.0f;
	/** 50 cm grass grid: 64x64 = 4096 owned candidate cells per 32 m chunk (Stage 2.5 dense cover). */
	constexpr float GrassCellCm = 50.0f;

	/** World-aligned climate cache spacing (node coordinates are integer multiples of it). */
	constexpr float ClimateStepCm = 400.0f;

	/**
	 * Climate cache margin beyond the chunk bounds. Neighbour rules look at tree cells in the
	 * adjacent 600 cm cells: an anchor of a tree cell that touches the chunk column from outside
	 * can lie up to 0.88 * 600 = 528 cm beyond the chunk bounds (and shrub clearance only queries
	 * such tree anchors). 900 cm covers that with headroom, so every climate query is bracketed by
	 * real grid nodes shared with the chunk that owns the anchor.
	 */
	constexpr double ClimateMarginCm = 900.0;

	/** Trees closer than this to a higher-priority potential tree cell are suppressed. */
	constexpr float TreeMinSpacingCm = 340.0f;

	/** Shrubs are skipped within this distance of a potential tree base. */
	constexpr float ShrubTreeClearanceCm = 170.0f;

	/**
	 * Hard cap of grass tuft entries per surface chunk. Stage 3.1 (lush pass, procedural 0.4-1.0 m
	 * clumps): the cap is raised to 3800; the densest meadow chunks stay around ~3000 tufts, so the
	 * cap rarely/never truncates a chunk and density scaling stays a strict subset (no order-
	 * dependent cut-off when Params.GrassDensity is lowered).
	 */
	constexpr int32 MaxGrassPerChunk = 1600;

	/**
	 * Stage 4 (Agent LF) Light Foliage grass density: the pack clumps are 0.8-2.2 m wide (vs the old
	 * 0.42-1.04 m procedural clumps), so acceptance is scaled down to 0.22 to keep the same fractional
	 * ground coverage with ~4.5x fewer, much larger clumps. Applied inside ComputeGrassAccept so the
	 * pre-roll, exact acceptance, density strict-subset semantics and the dig-refresh determinism are
	 * unchanged (same IDs/fields, only thinner).
	 */
	constexpr float LightFoliageGrassDensityScale = 0.22f;

	/** Stage 4: fraction of lush meadow tufts that become decorative SM_Flowers_01 (deterministic). */
	constexpr float LightFoliageFlowerFraction = 0.065f;

	/** Max acceptance clamp values (also keep counts inside the documented targets). */
	constexpr float MaxTreeAccept = 0.62f;
	constexpr float MaxShrubAccept = 0.36f;
	constexpr float MaxGrassAccept = 0.95f;

	/** Central-difference step for the SDF gradient normal. */
	constexpr float GradientEpsCm = 20.0f;

	/** Hash salts (independent deterministic streams). */
	enum : uint32
	{
		SaltTreeAnchor = 0x7a1c0001u,
		SaltTreeRoll = 0x7a1c0002u,
		SaltTreePriority = 0x7a1c0003u,
		SaltTreeSpecies = 0x7a1c0004u,
		SaltTreeLook = 0x7a1c0005u,
		SaltTreeSand = 0x7a1c0006u,

		SaltShrubAnchor = 0x5b2d0011u,
		SaltShrubRoll = 0x5b2d0012u,
		SaltShrubSpecies = 0x5b2d0013u,
		SaltShrubLook = 0x5b2d0014u,
		SaltShrubRock = 0x5b2d0015u,
		SaltShrubSand = 0x5b2d0016u,

		SaltGrassAnchor = 0x63e40021u,
		SaltGrassRoll = 0x63e40022u,
		SaltGrassSpecies = 0x63e40023u,
		SaltGrassLook = 0x63e40024u,
		SaltGrassSand = 0x63e40025u,

		SaltNoiseMacro = 0x4e015001u,
		SaltNoiseEdge = 0x4e015002u,
		SaltNoiseFine = 0x4e015003u,
		SaltNoiseWet = 0x4e015004u,
		SaltNoiseTuft = 0x4e015005u
	};

	/**
	 * Per-layer terrain acceptance profile.
	 *
	 * AirProbeCm / GroundProbeCm are vertical clearance probes evaluated in the local trilinear
	 * SDF: the column must have AirMarginCm of air at base + AirProbeCm and AirMarginCm more than
	 * GroundMarginCm of rock at base - GroundProbeCm. The chunk grid stores samples every 1 m, so
	 * the trilinear interpolant can deviate from the analytic 3D rock field by a few tens of cm
	 * between samples; these margins keep plants on the real iso-surface (not under a rock bulge
	 * or floating over a void) when the world is probed with FExoWorldGenerator::SampleField.
	 */
	struct FLayerProfile
	{
		float MaxSlopeTan;
		float EmbedCm;
		float ClearanceEpsCm;
		float SupportDepthCm;
		float AirProbeCm;
		float AirMarginCm;
		float GroundProbeCm;
		float GroundMarginCm;
		/** Analytic-field parity probes (0 disables): SDF(Base + Up*Up) > 0, SDF(Base - Up*Down) < 0. */
		float AnalyticUpProbeCm;
		float AnalyticDownProbeCm;
		bool bCheckNormalLineSupport;
		/** Bisection steps of the top-surface search (bracket 50 cm: 10 -> 0.05 cm, 7 -> 0.4 cm). */
		int32 BisectIters;
		/** Stage 3.2 grass: slope-aware embedding Embed = EmbedCm + min(EmbedSlopeMaxCm, SlopeTan * EmbedSlopeRadiusCm). */
		float EmbedSlopeRadiusCm;
		float EmbedSlopeMaxCm;
		/** Stage 3.2 grass: clump footprint support (0 radius disables): 4 diagonal corners on the tilted base plane. */
		float FootprintRadiusCm;
		float FootprintAirMarginCm;
		float FootprintRiseMaxCm;
	};

	constexpr FLayerProfile TreeProfile = { 0.75f, 5.0f, 1.5f, 90.0f, 55.0f, 12.0f, 60.0f, 6.0f, 50.0f, 55.0f, true, 10, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	constexpr FLayerProfile ShrubProfile = { 1.00f, 4.0f, 1.5f, 45.0f, 50.0f, 12.0f, 55.0f, 6.0f, 45.0f, 50.0f, false, 10, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	/**
	 * Grass (Stage 3.2 surface-hugging tufts): max slope tan 0.80, base embedded 4 cm + slopeTan*30
	 * (capped 16 cm extra, i.e. up to 20 cm on steep banks), support probe 22 cm deep, and a clump
	 * footprint check at 55 cm radius (Stage 4 Light Foliage clumps are 0.8-1.6 m wide, half-footprint
	 * up to ~0.78 m at spawn scale): the 4 diagonal corners of the tilted base plane must be within
	 * 3 cm of (or below) the ground, and the ground may not rise more than 24 cm through the footprint.
	 */
	constexpr FLayerProfile GrassProfile = { 0.80f, 4.0f, 1.5f, 22.0f, 30.0f, 4.0f, 25.0f, 1.0f, 0.0f, 0.0f, false, 7, 30.0f, 16.0f, 55.0f, 3.0f, 24.0f };

	// ------------------------------------------------------------------ small math helpers

	/**
	 * ExoVegetationId::MakeId packs X and Y as (uint32(X) | (uint64(uint32(Y)) << 21)). Negative X
	 * values have bits 21..31 set and would overwrite the low 11 bits of Y, so the generator feeds
	 * cell coordinates biased into [0, 2^21) (the packing's intended 21-bit field). With that bias
	 * the packing is injective for every cell within +/- 2^20 cells of the origin (+/- 524 km for
	 * the 50 cm grass grid, +/- 6 291 km for the 600 cm tree grid).
	 */
	constexpr int32 IdCellBias = 1 << 20;
	FORCEINLINE int32 IdCellCoord(int32 CellCoord) { return CellCoord + IdCellBias; }

	FORCEINLINE float Clamp01(float X) { return FMath::Clamp(X, 0.0f, 1.0f); }

	FORCEINLINE float LerpF(float A, float B, float T) { return A + (B - A) * T; }

	FORCEINLINE float SmoothStepF(float E0, float E1, float X)
	{
		const float T = Clamp01((X - E0) / (E1 - E0));
		return T * T * (3.0f - 2.0f * T);
	}

	FORCEINLINE float Wetness(const FExoSurfaceSample& S, float WetNoise)
	{
		return Clamp01(((S.Moisture - 0.35f) * 1.8f) * 0.7f + WetNoise * 0.3f);
	}

	// ------------------------------------------------------------------ climate cache

	/**
	 * Coarse grid of FExoSurfaceSample on the world-aligned lattice: node (NodeX0 + Ix, NodeY0 + Iy)
	 * sits at world ((NodeX0 + Ix) * Step, (NodeY0 + Iy) * Step). Node indices are absolute, so two
	 * chunks covering the same world XY interpolate the very same two nodes with the same
	 * fractional coordinate -> bit-identical climate values at chunk seams.
	 */
	struct FClimateGrid
	{
		int32 NX = 0;
		int32 NY = 0;
		int32 NodeX0 = 0;
		int32 NodeY0 = 0;
		float Step = ClimateStepCm;
		TArray<FExoSurfaceSample> Samples;

		FORCEINLINE const FExoSurfaceSample& At(int32 Ix, int32 Iy) const { return Samples[Ix * NY + Iy]; }
	};

	/** Bilinear interpolation of the climate cache at world XY (cm). */
	inline FExoSurfaceSample SampleClimate(const FClimateGrid& G, float X, float Y)
	{
		// Global lattice coordinate first: depends only on (X, step), never on the chunk's grid origin.
		const float Gx = X / G.Step;
		const float Gy = Y / G.Step;
		const int32 Gix = FMath::FloorToInt(Gx);
		const int32 Giy = FMath::FloorToInt(Gy);
		const float Tx = Clamp01(Gx - static_cast<float>(Gix));
		const float Ty = Clamp01(Gy - static_cast<float>(Giy));
		const int32 Ix0 = FMath::Clamp(Gix - G.NodeX0, 0, G.NX - 2);
		const int32 Iy0 = FMath::Clamp(Giy - G.NodeY0, 0, G.NY - 2);

		const FExoSurfaceSample& S00 = G.At(Ix0, Iy0);
		const FExoSurfaceSample& S10 = G.At(Ix0 + 1, Iy0);
		const FExoSurfaceSample& S01 = G.At(Ix0, Iy0 + 1);
		const FExoSurfaceSample& S11 = G.At(Ix0 + 1, Iy0 + 1);

		auto Mix4 = [Tx, Ty](float V00, float V10, float V01, float V11) -> float
		{
			const float A = V00 + (V10 - V00) * Tx;
			const float B = V01 + (V11 - V01) * Tx;
			return A + (B - A) * Ty;
		};

		FExoSurfaceSample R;
		R.HeightCm = Mix4(S00.HeightCm, S10.HeightCm, S01.HeightCm, S11.HeightCm);
		R.MountainMask = Mix4(S00.MountainMask, S10.MountainMask, S01.MountainMask, S11.MountainMask);
		R.PlateauMask = Mix4(S00.PlateauMask, S10.PlateauMask, S01.PlateauMask, S11.PlateauMask);
		R.SandMask = Mix4(S00.SandMask, S10.SandMask, S01.SandMask, S11.SandMask);
		R.Moisture = Mix4(S00.Moisture, S10.Moisture, S01.Moisture, S11.Moisture);
		R.Temperature = Mix4(S00.Temperature, S10.Temperature, S01.Temperature, S11.Temperature);
		R.ValleyMask = Mix4(S00.ValleyMask, S10.ValleyMask, S01.ValleyMask, S11.ValleyMask);
		R.Erosion = Mix4(S00.Erosion, S10.Erosion, S01.Erosion, S11.Erosion);
		R.Slope = Mix4(S00.Slope, S10.Slope, S01.Slope, S11.Slope);
		R.RockLineDepthMeters = Mix4(S00.RockLineDepthMeters, S10.RockLineDepthMeters, S01.RockLineDepthMeters, S11.RockLineDepthMeters);
		return R;
	}

	// ------------------------------------------------------------------ generation context

	struct FVegContext
	{
		const FExoChunkData* Terrain = nullptr;
		const FExoWorldGenerator* World = nullptr;
		FExoVegetationGenParams Params;
		uint32 Seed = 0;
		FIntVector Coord = FIntVector(0, 0, 0);
		int32 Cells = 0;
		int32 Dim = 0;
		float Voxel = 100.0f;
		float ChunkCm = 3200.0f;
		double ChunkSize = 3200.0;
		double OriginXd = 0.0;
		double OriginYd = 0.0;
		double OriginZd = 0.0;
		float OriginX = 0.0f;
		float OriginY = 0.0f;
		float OriginZ = 0.0f;
		const int16* Sdf = nullptr;
		const uint8* Mat = nullptr;
		/** Topmost solid sample Z index per sample column (Dim * Dim), -1 when the column is all air. */
		TArray<int16> ColTop;
		FClimateGrid Climate;

		FORCEINLINE int32 ColTopAt(int32 Ix, int32 Iy) const { return static_cast<int32>(ColTop[Ix * Dim + Iy]); }

		FORCEINLINE bool OwnsXY(double X, double Y) const
		{
			return X >= OriginXd && X < OriginXd + ChunkSize && Y >= OriginYd && Y < OriginYd + ChunkSize;
		}

		FORCEINLINE float SdfAt(const FVector& P) const { return Terrain->SampleSdfCm(P); }
		FORCEINLINE float SdfAt(float X, float Y, float Z) const { return Terrain->SampleSdfCm(FVector(static_cast<double>(X), static_cast<double>(Y), static_cast<double>(Z))); }
	};

	// ------------------------------------------------------------------ noise fields

	struct FCellNoise
	{
		/** Combined forest-patch + clearing/ecotone field in [0,1]; the forest axis of ClassifyBiome. */
		float Forest = 0.5f;
		/** Medium-scale ecotone / clearing noise in [0,1]; second argument of ClassifyBiome. */
		float Edge = 0.5f;
		/** Fine clump / gap noise in [0,1] (~9 m). */
		float Fine = 0.5f;
		/** Local wetness detail in [0,1] (~23 m). */
		float Wet = 0.5f;
		/** Tuft-scale raggedness in [0,1] (~2.3 m), breaks up grass clump borders. */
		float Tuft = 0.5f;
	};

	/** All ecological noise fields at world XY (cm). Pure function of (Seed, X, Y). */
	inline FCellNoise SampleCellNoise(uint32 Seed, float XCm, float YCm)
	{
		const float Xm = XCm * 0.01f;
		const float Ym = YCm * 0.01f;
		FCellNoise N;
		// Large forest / steppe patches: ~95 m wavelength, 2 octaves.
		const float Macro = Expand(Fbm2D(Seed, SaltNoiseMacro, Xm / 95.0f, Ym / 95.0f, 2), 1.18f);
		// Ecotones, clearings and meadow openings: ~27 m wavelength, 2 octaves.
		N.Edge = Expand(Fbm2D(Seed, SaltNoiseEdge, Xm / 27.0f, Ym / 27.0f, 2), 1.30f);
		N.Forest = Clamp01(0.68f * Macro + 0.32f * N.Edge);
		N.Fine = ValueNoise2D(Seed, SaltNoiseFine, Xm / 9.0f, Ym / 9.0f);
		N.Wet = ValueNoise2D(Seed, SaltNoiseWet, Xm / 23.0f, Ym / 23.0f);
		N.Tuft = ValueNoise2D(Seed, SaltNoiseTuft, Xm / 2.3f, Ym / 2.3f);
		return N;
	}

	// ------------------------------------------------------------------ biome model

	struct FBiomeEval
	{
		EVegetationBiome Biome = EVegetationBiome::Grassland;
		float TForest = 0.55f;
		float TWood = 0.42f;
		/** 0 at a patch edge / in the open, 1 in the dense core of the classified biome. */
		float Core = 0.0f;
	};

	/**
	 * Shared ecological classifier. ClassifyBiome() returns .Biome; the generator also uses the
	 * thresholds and core factor for density falloff and species weights.
	 */
	FBiomeEval EvalBiome(const FExoSurfaceSample& S, float ForestNoise, float EdgeNoise)
	{
		FBiomeEval R;
		const float H = S.HeightCm * 0.01f;
		const float M = Clamp01(S.Moisture);
		const float T = Clamp01(S.Temperature);
		const float Sand = Clamp01(S.SandMask);
		const float Mtn = Clamp01(S.MountainMask);
		const float Plat = Clamp01(S.PlateauMask);
		const float Slope = FMath::Max(0.0f, S.Slope);
		const float F = Clamp01(ForestNoise);
		const float E = Clamp01(EdgeNoise);

		// 1. Alpine: mountain treeline (~55 m in the mountain belt), very high ground, cold highlands.
		if ((H > 55.0f && Mtn > 0.15f) || H > 66.0f || (H > 48.0f && T < 0.25f) || (Mtn > 0.60f && H > 50.0f && T < 0.38f))
		{
			R.Biome = EVegetationBiome::Alpine;
			return R;
		}

		// 2. DryScrub: dry sand provinces. Never forested.
		if ((Sand > 0.55f && M < 0.46f) || (Sand > 0.30f && M < 0.22f))
		{
			R.Biome = EVegetationBiome::DryScrub;
			return R;
		}

		// 3. Rocky: steep slopes and plateau / mountain escarpments.
		if (Slope > 0.80f || (Slope > 0.55f && (Plat > 0.40f || Mtn > 0.40f)))
		{
			R.Biome = EVegetationBiome::Rocky;
			return R;
		}

		// 4. Woodiness thresholds driven by moisture, temperature, sand and valley shelter.
		const float Vigor = Clamp01(M + 0.10f * (T - 0.5f) - 0.40f * Sand + 0.06f * Clamp01(S.ValleyMask) - 0.05f * Plat);
		R.TForest = LerpF(0.66f, 0.36f, Vigor) - 0.06f * (E - 0.5f);
		R.TWood = LerpF(0.54f, 0.24f, Vigor) - 0.08f * (E - 0.5f);

		if (F >= R.TForest)
		{
			R.Core = SmoothStepF(0.0f, 0.16f, F - R.TForest);
			// Conifer index: cold / high / mountainous pushes toward conifers, warm lowland moisture to broadleaf.
			const float ColdHigh = 0.45f * SmoothStepF(20.0f, 55.0f, H) + 0.35f * Mtn + 0.35f * Clamp01((0.50f - T) * 2.0f);
			const float WarmWet = 0.35f * Clamp01((M - 0.35f) * 2.0f) + 0.20f * Clamp01((T - 0.40f) * 2.5f) - 0.25f * Clamp01((H - 35.0f) / 25.0f);
			const float C = ColdHigh + WarmWet + 0.12f * (E - 0.5f);
			if (C >= 0.64f)
			{
				R.Biome = EVegetationBiome::ConiferForest;
			}
			else if (C >= 0.46f)
			{
				R.Biome = EVegetationBiome::MixedForest;
			}
			else
			{
				R.Biome = EVegetationBiome::DeciduousForest;
			}
			return R;
		}

		if (F >= R.TWood)
		{
			R.Core = SmoothStepF(0.0f, 0.12f, F - R.TWood);
			R.Biome = EVegetationBiome::Woodland;
			return R;
		}

		// 5. Open ground: grassy plains vs shrubby hills / dry margins.
		R.Core = 0.0f;
		const bool bShrubby = Vigor < 0.36f || Slope > 0.30f || (E > 0.58f && Vigor < 0.55f) || (Mtn > 0.30f && H > 35.0f);
		R.Biome = bShrubby ? EVegetationBiome::Shrubland : EVegetationBiome::Grassland;
		return R;
	}

	// ------------------------------------------------------------------ density rules

	float ComputeTreeAccept(const FBiomeEval& BE, const FExoSurfaceSample& S, const FCellNoise& NZ, float Density)
	{
		// Core factor: 1 at the centre of a forest patch, 0 at its edge. For Woodland it is the
		// density inside the woodland belt; open biomes ignore it.
		const float Core = BE.Core;
		float Base = 0.0f;
		switch (BE.Biome)
		{
		case EVegetationBiome::ConiferForest:   Base = LerpF(0.21f, 0.47f, Core); break;
		case EVegetationBiome::MixedForest:     Base = LerpF(0.19f, 0.43f, Core); break;
		case EVegetationBiome::DeciduousForest: Base = LerpF(0.18f, 0.41f, Core); break;
		case EVegetationBiome::Woodland:        Base = LerpF(0.070f, 0.155f, Core); break;
		case EVegetationBiome::Shrubland:       Base = 0.026f; break;
		case EVegetationBiome::Grassland:       Base = 0.013f; break;
		case EVegetationBiome::DryScrub:        Base = 0.010f; break;
		case EVegetationBiome::Rocky:           Base = 0.010f; break;
		case EVegetationBiome::Alpine:          Base = 0.0f; break;
		default: break;
		}

		const float Hm = S.HeightCm * 0.01f;
		const float AltFade = 1.0f - 0.55f * SmoothStepF(46.0f, 55.0f, Hm);
		const float SlopeFade = 1.0f - 0.55f * SmoothStepF(0.38f, 0.75f, S.Slope);
		const float PatchMod = 0.85f + 0.30f * NZ.Fine;
		return FMath::Clamp(Base * AltFade * SlopeFade * PatchMod * FMath::Clamp(Density, 0.0f, 1.0f), 0.0f, MaxTreeAccept);
	}

	struct FResolvedSurface
	{
		FVector Pos = FVector::ZeroVector;
		FVector Normal = FVector::UpVector;
		float SurfZ = 0.0f;
		float SlopeTan = 0.0f;
	};

	// ---------------------------------------------------------------- turf-driven ground rules

	/**
	 * Shared Stage 2.5 ground-cover contract (WorldGen/ExoTurfField.h): Green = living turf (the
	 * terrain shader draws the green layer exactly where Green is high), Dry = straw tint, Clump =
	 * ~1.9 m clump noise. Both the pre-roll (flat, soil, climate height) and the exact (resolved
	 * surface normal/slope/height + real top material) acceptance use the same pure formulas; the
	 * exact acceptance is clamped to the pre-roll value so Roll < Exact always implies Roll < Pre.
	 */
	FORCEINLINE ExoTurf::FSample SampleTurfPre(const FVegContext& Ctx, const FExoSurfaceSample& S, float X, float Y)
	{
		// Upper bound: flat ground, soil, climate column height. Slope/altitude/sand only reduce Green.
		return ExoTurf::Sample(Ctx.Seed, X, Y, S.HeightCm, 0.0f, static_cast<uint8>(EExoMaterial::Soil));
	}

	FORCEINLINE ExoTurf::FSample SampleTurfExact(const FVegContext& Ctx, float X, float Y, const FResolvedSurface& RS, uint8 Mat)
	{
		return ExoTurf::Sample(Ctx.Seed, X, Y, RS.SurfZ, RS.SlopeTan, Mat);
	}

	/**
	 * Grass density response to the green turf mask:
	 *   0 below Green ~0.05 (bare brown dirt), rising smoothly to ~0.9-1.0 on lush ground
	 *   (Green >= 0.8-0.9); the Dry field thins dry/straw patches slightly; bare soil carries only
	 *   sparse Dry-driven dry tufts/weeds (~2 % of lush density at most).
	 */
	FORCEINLINE float TurfGrassResponse(float Green, float Dry)
	{
		const float Lush = SmoothStepF(0.05f, 0.74f, Green);
		const float DryFactor = 1.0f - 0.30f * Clamp01(Dry);
		// Occasional dry weed tuft on bare soil, only where the dry/straw field is strong.
		const float Weed = 0.022f * SmoothStepF(0.45f, 0.90f, Dry) * (1.0f - 0.7f * SmoothStepF(0.05f, 0.25f, Green));
		return FMath::Max(Lush * DryFactor, Weed);
	}

	/**
	 * Multi-scale clumping: ~1.9 m turf clumps (ExoTurf.Clump) blended with ~9 m meadow/gap patches
	 * (NZ.Fine) and ~2.3 m tuft-scale raggedness (NZ.Tuft). Returns ~0.34 in gaps .. ~1.34 in clumps
	 * (mean ~0.84) so grass forms natural clumps with thin spots instead of a uniform Poisson carpet.
	 */
	FORCEINLINE float TurfClumpFactor(float Clump, const FCellNoise& NZ)
	{
		const float V = 0.56f * Clump + 0.26f * NZ.Fine + 0.18f * NZ.Tuft;
		return 0.34f + 1.00f * SmoothStepF(0.20f, 0.80f, V);
	}

	/**
	 * Grass biome factor: lush open ground = 1.10, shade in forest cores, thinner scrub/rock/alpine.
	 * Stage 3.1 (procedural grass clumps 42-104 cm replaced the wide 95 cm clumps): the acceptance is
	 * raised ~1.5x over the Stage 3 reduced pass (still below Stage 2.5's 1.04 Grassland value in
	 * sparser biomes) so LUSH Grassland carries ~2300-3300 tufts/chunk, Woodland ~1500-2300 and
	 * forest cores ~250-550, while bare dirt stays nearly empty. Green->grass pattern, clumping,
	 * species mix and density scaling are unchanged.
	 */
	FORCEINLINE float GrassBiomeFactor(const FBiomeEval& BE, bool bSandy)
	{
		float Base = 0.0f;
		switch (BE.Biome)
		{
		case EVegetationBiome::Grassland:       Base = 1.10f; break;
		case EVegetationBiome::Woodland:        Base = 0.72f - 0.08f * BE.Core; break;
		case EVegetationBiome::DeciduousForest: Base = LerpF(0.92f, 0.12f, BE.Core); break;
		case EVegetationBiome::MixedForest:     Base = LerpF(0.86f, 0.11f, BE.Core); break;
		case EVegetationBiome::ConiferForest:   Base = LerpF(0.66f, 0.08f, BE.Core); break;
		case EVegetationBiome::Shrubland:       Base = 0.92f; break;
		case EVegetationBiome::DryScrub:        Base = 0.36f; break;
		case EVegetationBiome::Rocky:           Base = 0.34f; break;
		case EVegetationBiome::Alpine:          Base = 0.50f; break;
		default: break;
		}
		if (bSandy)
		{
			Base *= 0.12f; // sparse dry-grass oases on sand (only where Green > 0; no lush cover)
		}
		return Base;
	}

	/**
	 * Grass acceptance (0..MaxGrassAccept):
	 *   BiomeFactor * TurfResponse(Green, Dry) * ClumpFactor(Clump, NZ) * Density.
	 * Density is the [0,1] runtime/quality density: scaling it scales the acceptance, so a chunk
	 * generated at scale s is the strict subset (same IDs and fields, roll < Accept * s) of the
	 * scale-1 dataset.
	 */
	float ComputeGrassAccept(const FVegContext& Ctx, const FBiomeEval& BE, const FCellNoise& NZ, const ExoTurf::FSample& Turf, bool bSandy)
	{
		const float Density = FMath::Clamp(Ctx.Params.GrassDensity, 0.0f, 1.0f);
		const float Accept = GrassBiomeFactor(BE, bSandy) * TurfGrassResponse(Turf.Green, Turf.Dry)
			* TurfClumpFactor(Turf.Clump, NZ) * Density * LightFoliageGrassDensityScale;
		return FMath::Clamp(Accept, 0.0f, MaxGrassAccept);
	}

	/**
	 * Shrub ecotone weight: peaks on the green/dirt transition (Green ~0.25-0.75) and falls in bare
	 * dirt (0) and in the lush green core (~0.45), so shrubs frame meadows and grass clump edges.
	 */
	FORCEINLINE float ShrubEcotone(float Green)
	{
		const float Rise = SmoothStepF(0.06f, 0.32f, Green);
		const float Fall = 1.0f - 0.55f * SmoothStepF(0.68f, 0.97f, Green);
		return Rise * Fall;
	}

	/**
	 * Shrub acceptance (0..MaxShrubAccept): biome base * turf ecotone blend * edge/clump variation * Density.
	 * Bare soil is mostly avoided in Grassland/Woodland/Shrubland/Forest (floor 0.12-0.22) while
	 * DryScrub/Alpine/Rocky keep their scrub on open/sandy/rocky ground (floor 0.55).
	 */
	float ComputeShrubAccept(const FVegContext& Ctx, const FBiomeEval& BE, const FExoSurfaceSample& S, const FCellNoise& NZ, const ExoTurf::FSample& Turf, bool bSandy)
	{
		const float Edge01 = 1.0f - BE.Core;
		float Base = 0.0f;
		switch (BE.Biome)
		{
		case EVegetationBiome::ConiferForest:   Base = LerpF(0.035f, 0.22f, Edge01); break;
		case EVegetationBiome::MixedForest:     Base = LerpF(0.055f, 0.26f, Edge01); break;
		case EVegetationBiome::DeciduousForest: Base = LerpF(0.055f, 0.26f, Edge01); break;
		case EVegetationBiome::Woodland:        Base = 0.14f + 0.11f * BE.Core; break;
		case EVegetationBiome::Shrubland:       Base = 0.165f + 0.11f * NZ.Fine; break;
		case EVegetationBiome::DryScrub:        Base = 0.11f + 0.12f * NZ.Fine; break;
		case EVegetationBiome::Grassland:       Base = 0.006f + 0.005f * NZ.Fine; break;
		case EVegetationBiome::Rocky:           Base = 0.055f + 0.030f * NZ.Fine; break;
		case EVegetationBiome::Alpine:          Base = 0.055f; break;
		default: break;
		}

		float Floor = 0.09f;
		switch (BE.Biome)
		{
		case EVegetationBiome::DryScrub:
		case EVegetationBiome::Rocky:
		case EVegetationBiome::Alpine:          Floor = 0.55f; break;
		case EVegetationBiome::ConiferForest:
		case EVegetationBiome::MixedForest:
		case EVegetationBiome::DeciduousForest: Floor = 0.16f; break;
		default: break;
		}
		const float Eco = ShrubEcotone(Turf.Green);
		// Clump edges (Clump ~0.5) host more shrubs than clump cores/gaps; NZ.Edge adds cluster noise.
		const float ClumpEdge = 1.0f - FMath::Abs(2.0f * Turf.Clump - 1.0f);
		const float TurfMod = (Floor + (1.0f - Floor) * Eco) * (0.78f + 0.44f * NZ.Edge) * (0.72f + 0.56f * ClumpEdge);

		Base *= (1.0f - 0.35f * SmoothStepF(0.45f, 0.75f, S.Slope)) * TurfMod;
		if (bSandy && BE.Biome != EVegetationBiome::DryScrub)
		{
			Base *= 0.75f;
		}
		const float Density = FMath::Clamp(Ctx.Params.ShrubDensity, 0.0f, 1.0f);
		return FMath::Clamp(Base * Density, 0.0f, MaxShrubAccept);
	}

	// ------------------------------------------------------------------ species selection

	struct FSpeciesWeight
	{
		EVegetationSpecies Species;
		float Weight;
	};

	EVegetationSpecies PickWeighted(const FSpeciesWeight* Items, int32 Num, float Roll01)
	{
		float Total = 0.0f;
		for (int32 I = 0; I < Num; ++I)
		{
			if (Items[I].Weight > 0.0f)
			{
				Total += Items[I].Weight * FMath::Max(0.05f, FExoVegetationSpeciesRegistry::Get(Items[I].Species).DensityWeight);
			}
		}
		if (!(Total > 0.0f))
		{
			return Items[0].Species;
		}
		float Target = Roll01 * Total;
		EVegetationSpecies LastPositive = Items[0].Species;
		for (int32 I = 0; I < Num; ++I)
		{
			if (Items[I].Weight > 0.0f)
			{
				LastPositive = Items[I].Species;
				Target -= Items[I].Weight * FMath::Max(0.05f, FExoVegetationSpeciesRegistry::Get(Items[I].Species).DensityWeight);
				if (Target < 0.0f)
				{
					return Items[I].Species;
				}
			}
		}
		return LastPositive; // float rounding corner: never return a zero-weight species
	}

	EVegetationSpecies SelectTreeSpecies(const FBiomeEval& BE, const FExoSurfaceSample& S, const FCellNoise& NZ, float Roll01)
	{
		const float Wet = Wetness(S, NZ.Wet);
		const float Dry = Clamp01((0.55f - S.Moisture) * 2.2f);
		const float Cold = Clamp01((0.50f - S.Temperature) * 2.0f);
		const float Warm = Clamp01((S.Temperature - 0.45f) * 2.2f);
		const float Alt = SmoothStepF(28.0f, 54.0f, S.HeightCm * 0.01f);
		const float Slope = Clamp01(S.Slope);
		const float Sand = Clamp01(S.SandMask);
		const float EdgeMix = 0.5f * (1.0f - BE.Core) + 0.5f * NZ.Edge;

		FSpeciesWeight W[6];
		int32 N = 0;
		auto Add = [&W, &N](EVegetationSpecies Sp, float Weight)
		{
			W[N].Species = Sp;
			W[N].Weight = FMath::Max(0.0f, Weight);
			++N;
		};

		switch (BE.Biome)
		{
		case EVegetationBiome::ConiferForest:
			Add(Spruce, 0.40f + 0.35f * Wet + 0.25f * Cold + 0.20f * Alt);
			Add(Fir,    0.25f + 0.25f * Cold + 0.25f * Alt + 0.25f * EdgeMix + 0.15f * Wet);
			Add(Pine,   0.10f + 0.40f * Dry + 0.30f * Slope + 0.20f * EdgeMix + 0.15f * Sand);
			Add(Birch,  0.08f + 0.30f * EdgeMix * Wet);
			break;
		case EVegetationBiome::MixedForest:
			Add(Spruce, 0.22f + 0.30f * Cold + 0.18f * Alt);
			Add(Fir,    0.15f + 0.22f * Cold + 0.18f * Alt + 0.12f * Wet);
			Add(Pine,   0.18f + 0.25f * Dry + 0.22f * Slope + 0.10f * Sand);
			Add(Birch,  0.16f + 0.35f * EdgeMix + 0.18f * Wet);
			Add(Oak,    0.12f + 0.25f * Warm + 0.20f * Dry);
			Add(Beech,  0.14f + 0.22f * Wet + 0.15f * Warm);
			break;
		case EVegetationBiome::DeciduousForest:
			Add(Birch,  0.20f + 0.40f * EdgeMix + 0.25f * Wet);
			Add(Oak,    0.24f + 0.25f * Warm + 0.22f * Dry + 0.10f * EdgeMix);
			Add(Beech,  0.30f + 0.30f * Wet);
			Add(Pine,   0.05f + 0.18f * Dry + 0.15f * Slope);
			Add(Spruce, 0.03f + 0.12f * Cold);
			Add(Fir,    0.02f + 0.08f * Cold);
			break;
		case EVegetationBiome::Woodland:
			Add(Birch,  0.32f + 0.25f * EdgeMix + 0.20f * Wet);
			Add(Pine,   0.22f + 0.32f * Dry + 0.22f * Slope + 0.12f * Sand);
			Add(Oak,    0.20f + 0.22f * Warm + 0.12f * Dry);
			Add(Beech,  0.10f + 0.12f * Wet);
			Add(Spruce, 0.07f + 0.18f * Cold);
			Add(Fir,    0.05f + 0.12f * Cold);
			break;
		case EVegetationBiome::Shrubland:
			Add(Pine,   0.38f + 0.30f * Dry + 0.20f * Slope + 0.12f * Sand);
			Add(Birch,  0.22f + 0.25f * Wet + 0.12f * EdgeMix);
			Add(Oak,    0.24f + 0.18f * Warm);
			Add(Spruce, 0.08f + 0.12f * Cold);
			Add(Fir,    0.04f + 0.06f * Cold);
			Add(Beech,  0.04f + 0.05f * Wet);
			break;
		case EVegetationBiome::Grassland:
			Add(Birch,  0.34f + 0.25f * Wet + 0.10f * EdgeMix);
			Add(Oak,    0.32f + 0.20f * Warm);
			Add(Beech,  0.16f + 0.12f * Wet);
			Add(Pine,   0.10f + 0.10f * Dry);
			Add(Spruce, 0.05f + 0.08f * Cold);
			Add(Fir,    0.03f + 0.05f * Cold);
			break;
		case EVegetationBiome::DryScrub:
			Add(Pine,   0.70f + 0.15f * Slope);
			Add(Oak,    0.15f + 0.10f * Warm);
			Add(Birch,  0.04f);
			Add(Spruce, 0.02f);
			Add(Fir,    0.01f);
			Add(Beech,  0.01f);
			break;
		case EVegetationBiome::Rocky:
			Add(Pine,   0.72f + 0.12f * Slope);
			Add(Birch,  0.10f + 0.10f * Wet);
			Add(Spruce, 0.08f + 0.10f * Cold);
			Add(Fir,    0.05f + 0.06f * Cold);
			Add(Oak,    0.05f + 0.04f * Warm);
			Add(Beech,  0.02f);
			break;
		case EVegetationBiome::Alpine:
		default:
			Add(Pine, 1.0f);
			break;
		}
		return PickWeighted(W, N, Roll01);
	}

	EVegetationSpecies SelectShrubSpecies(const FBiomeEval& BE, const FExoSurfaceSample& S, const FCellNoise& NZ, const ExoTurf::FSample& Turf, bool bSandy, float Roll01)
	{
		const float Wet = Wetness(S, NZ.Wet);
		const float Dry = Clamp01((0.55f - S.Moisture) * 2.2f);
		const float EdgeMix = 0.5f * (1.0f - BE.Core) + 0.5f * NZ.Edge;

		float Low = 0.0f, Thicket = 0.0f, Tall = 0.0f, Broad = 0.0f;
		switch (BE.Biome)
		{
		case EVegetationBiome::ConiferForest:   Low = 0.30f + 0.25f * Dry; Thicket = 0.15f + 0.20f * EdgeMix; Tall = 0.30f + 0.20f * Wet; Broad = 0.12f + 0.15f * Wet; break;
		case EVegetationBiome::MixedForest:     Low = 0.18f + 0.20f * Dry; Thicket = 0.25f + 0.20f * EdgeMix; Tall = 0.22f + 0.15f * Wet; Broad = 0.22f + 0.20f * Wet; break;
		case EVegetationBiome::DeciduousForest: Low = 0.16f + 0.15f * Dry; Thicket = 0.25f + 0.15f * EdgeMix; Tall = 0.10f + 0.10f * Wet; Broad = 0.36f + 0.25f * Wet; break;
		case EVegetationBiome::Woodland:        Low = 0.30f + 0.20f * Dry; Thicket = 0.32f + 0.15f * EdgeMix; Tall = 0.14f + 0.10f * Wet; Broad = 0.16f + 0.15f * Wet; break;
		case EVegetationBiome::Shrubland:       Low = 0.42f + 0.20f * Dry; Thicket = 0.30f + 0.10f * EdgeMix; Tall = 0.10f + 0.05f * Wet; Broad = 0.12f + 0.15f * Wet; break;
		case EVegetationBiome::Grassland:       Low = 0.45f + 0.15f * Dry; Thicket = 0.28f + 0.10f * EdgeMix; Tall = 0.12f + 0.05f * Wet; Broad = 0.12f + 0.15f * Wet; break;
		case EVegetationBiome::DryScrub:        Low = 0.72f; Thicket = 0.14f + 0.08f * EdgeMix; Tall = 0.06f; Broad = 0.05f; break;
		case EVegetationBiome::Rocky:           Low = 0.75f; Thicket = 0.10f; Tall = 0.03f; Broad = 0.05f; break;
		case EVegetationBiome::Alpine:          Low = 0.82f; Thicket = 0.10f; Tall = 0.02f; Broad = 0.04f; break;
		default: break;
		}
		// Stage 2.5 blending: in open grassy ground prefer the small, non-colliding shrubs
		// (shrub_low / shrub_broad) so they sit inside the grass; thickets and tall shrubs remain
		// the signature of Shrubland / Woodland edges and the green/dirt ecotone.
		const float OpenOpen = (BE.Biome == EVegetationBiome::Grassland) ? 1.0f
			: ((BE.Biome == EVegetationBiome::Woodland || BE.Biome == EVegetationBiome::Shrubland) ? 0.55f : 0.30f);
		const float OpenGrass = OpenOpen * SmoothStepF(0.45f, 0.85f, Turf.Green);
		const float Eco = ShrubEcotone(Turf.Green);
		const float EdgeEco = (BE.Biome == EVegetationBiome::Shrubland || BE.Biome == EVegetationBiome::Woodland || BE.Biome == EVegetationBiome::Grassland) ? Eco : 0.35f * Eco;
		Low *= 1.0f + 0.55f * OpenGrass;
		Broad *= 1.0f + 0.45f * OpenGrass;
		Thicket *= (1.0f - 0.30f * OpenGrass) * (1.0f + 0.28f * EdgeEco);
		Tall *= (1.0f - 0.28f * OpenGrass) * (1.0f + 0.22f * EdgeEco);
		if (bSandy)
		{
			Low *= 2.2f;
			Thicket *= 0.6f;
			Tall *= 0.6f;
			Broad *= 0.6f;
		}
		const FSpeciesWeight W[4] = {
			{ ShrubLow, Low },
			{ ShrubThicket, Thicket },
			{ ShrubTall, Tall },
			{ ShrubBroad, Broad }
		};
		return PickWeighted(W, 4, Roll01);
	}

	EVegetationSpecies SelectGrassSpecies(const FBiomeEval& BE, const FExoSurfaceSample& S, const FCellNoise& NZ, const ExoTurf::FSample& Turf, bool bSandy, float Roll01)
	{
		if (bSandy)
		{
			return GrassDry; // sand only carries dry grass
		}
		const float Wet = Wetness(S, NZ.Wet);
		const float Lush = SmoothStepF(0.25f, 0.80f, Turf.Green);
		const float Dry01 = Clamp01(Turf.Dry);
		const float EdgeMix = 0.5f * (1.0f - BE.Core) + 0.5f * NZ.Edge;
		// Thick clumps and wet spots grow tall grass; dry patches go to straw.
		const float ClumpTall = SmoothStepF(0.50f, 0.85f, 0.55f * Turf.Clump + 0.45f * NZ.Fine);
		const float WetSpot = SmoothStepF(0.45f, 0.85f, Wet) * ClumpTall;

		float Meadow = 0.0f, Tall = 0.0f, DryW = 0.0f;
		switch (BE.Biome)
		{
		case EVegetationBiome::ConiferForest:   Meadow = 0.46f + 0.10f * Wet; Tall = 0.20f + 0.30f * Wet + 0.25f * ClumpTall; DryW = 0.14f + 0.30f * Dry01; break;
		case EVegetationBiome::MixedForest:     Meadow = 0.46f + 0.12f * EdgeMix; Tall = 0.24f + 0.25f * Wet + 0.30f * ClumpTall; DryW = 0.08f + 0.40f * Dry01; break;
		case EVegetationBiome::DeciduousForest: Meadow = 0.48f + 0.12f * EdgeMix; Tall = 0.26f + 0.25f * Wet + 0.30f * ClumpTall; DryW = 0.06f + 0.35f * Dry01; break;
		case EVegetationBiome::Woodland:        Meadow = 0.50f + 0.15f * EdgeMix; Tall = 0.18f + 0.22f * Wet + 0.12f * EdgeMix + 0.35f * ClumpTall; DryW = 0.10f + 0.55f * Dry01; break;
		case EVegetationBiome::Grassland:       Meadow = 0.56f + 0.22f * Lush + 0.10f * EdgeMix; Tall = 0.10f + 0.38f * ClumpTall + 0.20f * WetSpot + 0.10f * Lush; DryW = 0.06f + 0.50f * Dry01; break;
		case EVegetationBiome::Shrubland:       Meadow = 0.44f + 0.10f * Lush; Tall = 0.14f + 0.30f * ClumpTall + 0.10f * Wet; DryW = 0.22f + 0.70f * Dry01; break;
		case EVegetationBiome::DryScrub:        Meadow = 0.05f; Tall = 0.03f; DryW = 1.20f; break;
		case EVegetationBiome::Rocky:           Meadow = 0.42f + 0.12f * Lush; Tall = 0.08f + 0.20f * ClumpTall; DryW = 0.30f + 0.60f * Dry01; break;
		case EVegetationBiome::Alpine:          Meadow = 0.52f; Tall = 0.10f + 0.15f * ClumpTall; DryW = 0.25f + 0.50f * Dry01; break;
		default: break;
		}
		// Dry patches inside green ground turn to straw grass; bare-soil weeds are nearly all dry grass.
		DryW += 1.8f * Dry01 * (1.0f - Lush);
		if (Turf.Green < 0.18f)
		{
			DryW *= 1.8f;
			Meadow *= 0.25f;
			Tall *= 0.35f;
		}
		const FSpeciesWeight W[3] = {
			{ GrassMeadow, Meadow },
			{ GrassTall, Tall },
			{ GrassDry, DryW }
		};
		return PickWeighted(W, 3, Roll01);
	}

	// ------------------------------------------------------------------ SDF surface resolution

	/**
	 * Topmost air->solid crossing at world XY, refined from the chunk's dense SDF.
	 *
	 * Uses the precomputed topmost solid sample of the four surrounding sample columns as an upper
	 * bound, walks down in half-voxel steps with the trilinear field (SampleSdfCm) until the first
	 * solid value, then bisects the bracket. Starting from above guarantees that cave / undercut
	 * surfaces below the terrain top are never selected.
	 */
	bool FindTopSurface(const FVegContext& Ctx, float X, float Y, int32 BisectIters, float& OutSurfZ)
	{
		const float V = Ctx.Voxel;
		const float Fx = (X - Ctx.OriginX) / V + 1.0f;
		const float Fy = (Y - Ctx.OriginY) / V + 1.0f;
		const int32 Ix0 = FMath::Clamp(FMath::FloorToInt(Fx), 0, Ctx.Dim - 2);
		const int32 Iy0 = FMath::Clamp(FMath::FloorToInt(Fy), 0, Ctx.Dim - 2);
		const int32 ColX[4] = { Ix0, Ix0 + 1, Ix0, Ix0 + 1 };
		const int32 ColY[4] = { Iy0, Iy0, Iy0 + 1, Iy0 + 1 };

		float MaxAirZ = 0.0f;
		bool bAny = false;
		for (int32 c = 0; c < 4; ++c)
		{
			const int32 T = Ctx.ColTopAt(ColX[c], ColY[c]);
			if (T == Ctx.Dim - 1)
			{
				// Solid at the topmost grid sample: the top surface leaves this grid above; this
				// chunk layer cannot own it (steep rise or chunk above).
				return false;
			}
			if (T < 0)
			{
				continue; // column is all air in this grid
			}
			// World Z of the air sample directly above the topmost solid sample (grid index T + 1).
			const float AirZ = Ctx.OriginZ + static_cast<float>(T) * V;
			if (!bAny || AirZ > MaxAirZ)
			{
				MaxAirZ = AirZ;
				bAny = true;
			}
		}
		if (!bAny)
		{
			return false;
		}

		// The bilinear blend at MaxAirZ is a convex combination of non-negative samples.
		float ZHi = MaxAirZ;
		if (!(Ctx.SdfAt(X, Y, ZHi) >= 0.0f))
		{
			return false;
		}

		const float Step = 0.5f * V;
		const float GridBottomZ = Ctx.OriginZ - V;
		const int32 MaxSteps = 2 * Ctx.Cells + 8;
		float ZLo = ZHi;
		bool bFound = false;
		for (int32 It = 0; It < MaxSteps; ++It)
		{
			ZLo = ZHi - Step;
			if (ZLo < GridBottomZ)
			{
				return false;
			}
			if (Ctx.SdfAt(X, Y, ZLo) < 0.0f)
			{
				bFound = true;
				break;
			}
			ZHi = ZLo;
		}
		if (!bFound)
		{
			return false;
		}

		// Bisection on the trilinear field: 10 iterations shrink a 50 cm bracket to ~0.05 cm, 7 to
		// ~0.4 cm (ample for grass tufts; the ownership test uses the same refined SurfZ everywhere).
		for (int32 It = 0; It < BisectIters; ++It)
		{
			const float Mid = 0.5f * (ZLo + ZHi);
			if (Ctx.SdfAt(X, Y, Mid) >= 0.0f)
			{
				ZHi = Mid;
			}
			else
			{
				ZLo = Mid;
			}
		}
		OutSurfZ = 0.5f * (ZLo + ZHi);
		return true;
	}

	/**
	 * Resolves the terrain surface at the anchor XY for one plant layer:
	 *  - topmost SDF crossing + vertical layer ownership,
	 *  - SDF gradient normal, slope and roof/overhang rejection,
	 *  - base placed slightly embedded on the inward iso-surface normal,
	 *  - clearance probes (SDF(base + Up*15) air, SDF(base + Up*5) >= -eps) with gradient stepping,
	 *  - per-layer air / ground probes further out (FLayerProfile) against rock bulges and voids,
	 *  - support probe below the base (no floating / cave-roof plants).
	 */
	bool ResolveSurface(const FVegContext& Ctx, float AnchorX, float AnchorY, const FLayerProfile& P, FResolvedSurface& Out)
	{
		float SurfZ = 0.0f;
		if (!FindTopSurface(Ctx, AnchorX, AnchorY, P.BisectIters, SurfZ))
		{
			return false;
		}
		if (!FMath::IsFinite(SurfZ))
		{
			return false;
		}
		// Ownership: only the chunk layer that contains the refined top surface emits the plant.
		if (FMath::FloorToInt(SurfZ / Ctx.ChunkCm) != Ctx.Coord.Z)
		{
			return false;
		}

		// SDF gradient normal (central differences of the trilinear field).
		const float H = GradientEpsCm;
		const float Gx = Ctx.SdfAt(AnchorX + H, AnchorY, SurfZ) - Ctx.SdfAt(AnchorX - H, AnchorY, SurfZ);
		const float Gy = Ctx.SdfAt(AnchorX, AnchorY + H, SurfZ) - Ctx.SdfAt(AnchorX, AnchorY - H, SurfZ);
		const float Gz = Ctx.SdfAt(AnchorX, AnchorY, SurfZ + H) - Ctx.SdfAt(AnchorX, AnchorY, SurfZ - H);
		FVector N(static_cast<double>(Gx), static_cast<double>(Gy), static_cast<double>(Gz));
		const double Len = N.Size();
		if (!(Len > 0.05))
		{
			return false;
		}
		N /= Len;
		const float Nz = static_cast<float>(N.Z);
		if (Nz < 0.55f)
		{
			return false; // roof, overhang or near-vertical cliff face
		}
		const float HLen = FMath::Sqrt(Clamp01(static_cast<float>(N.X * N.X + N.Y * N.Y)));
		const float SlopeTan = HLen / Nz;
		if (SlopeTan > P.MaxSlopeTan)
		{
			return false;
		}

		// Stage 3.2: slope-aware embed. On a slope the clump is tilted to the surface normal, so the
		// base plane stays parallel to the ground; the extra embed (up to EmbedSlopeMaxCm) sinks the
		// wide clump footprint into the bank so no corner can hover over downhill ground.
		const float Embed = P.EmbedCm + FMath::Min(P.EmbedSlopeMaxCm, SlopeTan * P.EmbedSlopeRadiusCm);

		// Keep the embedded base inside the owning chunk's horizontal bounds (it only drifts by a
		// few cm along the normal; the ownership decision itself was made on the anchor XY).
		const double MinX = Ctx.OriginXd + 0.25;
		const double MaxX = Ctx.OriginXd + Ctx.ChunkSize - 0.25;
		const double MinY = Ctx.OriginYd + 0.25;
		const double MaxY = Ctx.OriginYd + Ctx.ChunkSize - 0.25;
		// The embedded base must also stay inside this chunk's vertical layer (PosCm.Z in the layer
		// that owns the top surface), even when the iso-surface sits within a few cm of the bottom.
		const double MinZ = Ctx.OriginZd + 0.01;

		const FVector P0(static_cast<double>(AnchorX), static_cast<double>(AnchorY), static_cast<double>(SurfZ));
		FVector B = P0 - N * static_cast<double>(Embed);
		B.X = FMath::Clamp(B.X, MinX, MaxX);
		B.Y = FMath::Clamp(B.Y, MinY, MaxY);
		B.Z = FMath::Max(B.Z, MinZ);

		bool bOk = false;
		for (int32 Attempt = 0; Attempt < 5; ++Attempt)
		{
			const float SB = Ctx.SdfAt(B);
			const float S5 = Ctx.SdfAt(B + FVector(0.0, 0.0, 5.0));
			const float S15 = Ctx.SdfAt(B + FVector(0.0, 0.0, 15.0));
			if (SB > 1.0f || SB < -(Embed + 12.0f))
			{
				break; // would float in air or is pushed too deep into rock
			}
			if (!(S15 > 0.0f))
			{
				break; // rock / roof within 15 cm above the base: stepping toward air cannot help
			}
			// Vertical clearance probes against rock bulges / overhangs above and voids below.
			if (!(Ctx.SdfAt(B + FVector(0.0, 0.0, static_cast<double>(P.AirProbeCm))) > P.AirMarginCm))
			{
				break;
			}
			if (!(Ctx.SdfAt(B - FVector(0.0, 0.0, static_cast<double>(P.GroundProbeCm))) < -P.GroundMarginCm))
			{
				break;
			}
			if (S5 >= -P.ClearanceEpsCm)
			{
				bool bSupport = Ctx.SdfAt(B - FVector(0.0, 0.0, static_cast<double>(P.SupportDepthCm))) < 0.0f;
				if (bSupport && P.bCheckNormalLineSupport)
				{
					// Trees additionally reject cave voids / overhang roofs directly under the root line.
					bSupport = Ctx.SdfAt(B - N * 140.0) < 0.0f;
				}
				if (bSupport)
				{
					bOk = true;
				}
				break;
			}
			// Buried at 5 cm above the base: step toward air along the SDF gradient and retry.
			B += N * 4.0;
			B.X = FMath::Clamp(B.X, MinX, MaxX);
			B.Y = FMath::Clamp(B.Y, MinY, MaxY);
			B.Z = FMath::Max(B.Z, MinZ);
		}
		if (!bOk)
		{
			return false;
		}

		// Stage 3.2 footprint support (grass, and any profile with FootprintRadiusCm > 0): the wide
		// clump footprint must rest on ground. The 4 diagonal corners of the tilted base plane
		// (perpendicular to the surface normal through B) are probed in the same trilinear SDF:
		//  - if the ground drops away under a corner the SDF at that plane point becomes air
		//    (positive > FootprintAirMarginCm) -> the clump would hover over the edge / air -> reject;
		//  - if the ground rises steeply through the footprint the SDF becomes very negative
		//    (below -(Embed + FootprintRiseMaxCm)) -> clump buried in a bank / wall -> reject.
		if (P.FootprintRadiusCm > 0.0f)
		{
			const float PlaneFx = static_cast<float>(N.X / N.Z);
			const float PlaneFy = static_cast<float>(N.Y / N.Z);
			const float Diag = P.FootprintRadiusCm * 0.70710678f;
			const float Bx = static_cast<float>(B.X);
			const float By = static_cast<float>(B.Y);
			const float Bz = static_cast<float>(B.Z);
			const float MinCx = Ctx.OriginX + 5.0f;
			const float MaxCx = Ctx.OriginX + Ctx.ChunkCm - 5.0f;
			const float MinCy = Ctx.OriginY + 5.0f;
			const float MaxCy = Ctx.OriginY + Ctx.ChunkCm - 5.0f;
			for (int32 Corner = 0; Corner < 4; ++Corner)
			{
				const float Sx = (Corner == 0 || Corner == 3) ? 1.0f : -1.0f;
				const float Sy = (Corner == 0 || Corner == 1) ? 1.0f : -1.0f;
				const float Cx = FMath::Clamp(AnchorX + Sx * Diag, MinCx, MaxCx);
				const float Cy = FMath::Clamp(AnchorY + Sy * Diag, MinCy, MaxCy);
				const float ZPlane = Bz - PlaneFx * (Cx - Bx) - PlaneFy * (Cy - By);
				const float Sc = Ctx.SdfAt(Cx, Cy, ZPlane);
				if (Sc > P.FootprintAirMarginCm)
				{
					return false; // gap under the clump corner (bank / cliff edge / overhang)
				}
				if (Sc < -(Embed + P.FootprintRiseMaxCm))
				{
					return false; // ground wall rises through the clump footprint
				}
			}
		}

		Out.Pos = B;
		Out.Normal = N;
		Out.SurfZ = SurfZ;
		Out.SlopeTan = SlopeTan;
		return true;
	}

	/**
	 * Parity guard against the analytic 3D generator field (WorldGenerator.SampleField, unedited
	 * terrain). The chunk stores 1 m samples, so its trilinear interpolant can differ from the
	 * analytic field by a few tens of cm in rough rock terrain; trees and shrubs are additionally
	 * required to pass the same up/down probes the Stage 2 self-test uses on the analytic field.
	 * Not applied to grass (ground cover may colonise freshly dug / edited surfaces, where the
	 * analytic pre-edit field is intentionally stale). Only fully validated candidates pay for
	 * these two calls.
	 */
	bool PassesAnalyticClearance(const FVegContext& Ctx, const FVector& Base, const FLayerProfile& P)
	{
		if (!(P.AnalyticUpProbeCm > 0.0f) || !Ctx.World)
		{
			return true;
		}
		float UpSdfMeters = 0.0f;
		float DownSdfMeters = 0.0f;
		EExoMaterial Mat = EExoMaterial::Air;
		Ctx.World->SampleField(Base + FVector(0.0, 0.0, static_cast<double>(P.AnalyticUpProbeCm)), UpSdfMeters, Mat);
		if (!(UpSdfMeters > 0.0f))
		{
			return false;
		}
		Ctx.World->SampleField(Base - FVector(0.0, 0.0, static_cast<double>(P.AnalyticDownProbeCm)), DownSdfMeters, Mat);
		return DownSdfMeters < 0.0f;
	}

	/** Material of the nearest surface sample (topmost solid sample of the nearest sample column). */
	uint8 GetTopMaterial(const FVegContext& Ctx, float X, float Y, float ZRef)
	{
		const float V = Ctx.Voxel;
		const int32 Ix = FMath::Clamp(FMath::RoundToInt((X - Ctx.OriginX) / V) + 1, 1, Ctx.Cells + 1);
		const int32 Iy = FMath::Clamp(FMath::RoundToInt((Y - Ctx.OriginY) / V) + 1, 1, Ctx.Cells + 1);
		const int32 D = Ctx.Dim;
		const int32 Base = (Ix * D + Iy) * D;
		const int32 T = Ctx.ColTopAt(Ix, Iy);
		if (T >= 1 && T <= D - 2)
		{
			const float SolidZ = Ctx.OriginZ + static_cast<float>(T - 1) * V;
			if (SolidZ >= ZRef - 2.0f * V && SolidZ <= ZRef + 0.5f * V)
			{
				const uint8 M = Ctx.Mat[Base + T];
				if (M != static_cast<uint8>(EExoMaterial::Air))
				{
					return M;
				}
			}
		}
		// Fallback: nearest solid sample at or below the surface height in the nearest column.
		int32 Iz = FMath::Clamp(FMath::FloorToInt((ZRef - Ctx.OriginZ) / V + 1.0f), 0, D - 1);
		for (int32 It = 0; It < 4 && Iz >= 0; ++It, --Iz)
		{
			if (Ctx.Sdf[Base + Iz] < 0)
			{
				return Ctx.Mat[Base + Iz];
			}
		}
		return static_cast<uint8>(EExoMaterial::Air);
	}

	// ------------------------------------------------------------------ trees

	struct FTreeCell
	{
		bool bPotential = false;
		double AnchorXd = 0.0;
		double AnchorYd = 0.0;
		float AnchorX = 0.0f;
		float AnchorY = 0.0f;
		uint32 Priority = 0;
		EVegetationBiome Biome = EVegetationBiome::Grassland;
		FExoSurfaceSample Climate;
		FCellNoise Noise;
		FBiomeEval BE;
	};

	/**
	 * Evaluates one tree-grid cell without any chunk / SDF dependency: anchor position, climate,
	 * biome, acceptance roll. Pure function of (Seed, Density, cell) so it can be reused for
	 * neighbour cells in other chunks (spacing suppression, shrub clearance) and gives identical
	 * answers at chunk seams.
	 *
	 * Neighbour rules (spacing suppression, shrub clearance) always pass Density = 1 (the reference
	 * "potential tree" set): the suppression pattern and shrub clearance then do not depend on
	 * Params.TreeDensity, so lowering the tree density only removes trees (strict subset, same IDs
	 * and fields) and never moves a shrub.
	 */
	void EvalTreeCellRaw(const FVegContext& Ctx, int32 CellX, int32 CellY, float Density, FTreeCell& Out)
	{
		const uint32 HAnchor = HashCell(Ctx.Seed, SaltTreeAnchor, CellX, CellY);
		const float Jx = 0.12f + 0.76f * HashToUnit01(SubHash(HAnchor, 0x51u));
		const float Jy = 0.12f + 0.76f * HashToUnit01(SubHash(HAnchor, 0x52u));
		Out.AnchorXd = (static_cast<double>(CellX) + static_cast<double>(Jx)) * static_cast<double>(TreeCellCm);
		Out.AnchorYd = (static_cast<double>(CellY) + static_cast<double>(Jy)) * static_cast<double>(TreeCellCm);
		Out.AnchorX = static_cast<float>(Out.AnchorXd);
		Out.AnchorY = static_cast<float>(Out.AnchorYd);
		Out.Priority = HashCell(Ctx.Seed, SaltTreePriority, CellX, CellY);

		Out.Climate = SampleClimate(Ctx.Climate, Out.AnchorX, Out.AnchorY);
		Out.Noise = SampleCellNoise(Ctx.Seed, Out.AnchorX, Out.AnchorY);
		Out.BE = EvalBiome(Out.Climate, Out.Noise.Forest, Out.Noise.Edge);
		Out.Biome = Out.BE.Biome;

		const float Accept = ComputeTreeAccept(Out.BE, Out.Climate, Out.Noise, Density);
		const float Roll = HashToUnit01(HashCell(Ctx.Seed, SaltTreeRoll, CellX, CellY));
		Out.bPotential = Roll < Accept;
	}

	/** True when a reference-potential tree base (Density = 1) lies within ShrubTreeClearanceCm. */
	bool IsNearPotentialTree(const FVegContext& Ctx, float X, float Y)
	{
		const int32 Tx = FMath::FloorToInt(X / TreeCellCm);
		const int32 Ty = FMath::FloorToInt(Y / TreeCellCm);
		const double R2 = static_cast<double>(ShrubTreeClearanceCm) * static_cast<double>(ShrubTreeClearanceCm);
		for (int32 Dy = -1; Dy <= 1; ++Dy)
		{
			for (int32 Dx = -1; Dx <= 1; ++Dx)
			{
				FTreeCell T;
				EvalTreeCellRaw(Ctx, Tx + Dx, Ty + Dy, 1.0f, T);
				if (!T.bPotential)
				{
					continue;
				}
				const double Ddx = T.AnchorXd - static_cast<double>(X);
				const double Ddy = T.AnchorYd - static_cast<double>(Y);
				if (Ddx * Ddx + Ddy * Ddy < R2)
				{
					return true;
				}
			}
		}
		return false;
	}

	void GenerateTrees(const FVegContext& Ctx, FExoVegetationChunkData& Out, int32* BiomeCounts, int32& OutBiomeTotal)
	{
		// Stage 4 (Agent LF): the old tree layer is disabled. All old trees (Frostscape hemlock,
		// procedural birch/oak/beech/conifer) are removed from the old vegetation system; Agent ALDER
		// owns the new Black Alder tree system under Source/ExoWorld/Trees (its own generator/actors).
		// Kept as an empty hook so tree-related call sites / signatures keep compiling.
#if 0 // Stage 4: old tree generation disabled (Agent ALDER owns the new Trees/ system)
		const float Density = FMath::Clamp(Ctx.Params.TreeDensity, 0.0f, 1.0f);
		const int32 Ix0 = FMath::FloorToInt32(Ctx.OriginXd / static_cast<double>(TreeCellCm)) - 1;
		const int32 Iy0 = FMath::FloorToInt32(Ctx.OriginYd / static_cast<double>(TreeCellCm)) - 1;
		const int32 Ix1 = FMath::FloorToInt32((Ctx.OriginXd + Ctx.ChunkSize) / static_cast<double>(TreeCellCm)) + 1;
		const int32 Iy1 = FMath::FloorToInt32((Ctx.OriginYd + Ctx.ChunkSize) / static_cast<double>(TreeCellCm)) + 1;
		const double MinDist2 = static_cast<double>(TreeMinSpacingCm) * static_cast<double>(TreeMinSpacingCm);

		for (int32 Cy = Iy0; Cy <= Iy1; ++Cy)
		{
			for (int32 Cx = Ix0; Cx <= Ix1; ++Cx)
			{
				FTreeCell C;
				EvalTreeCellRaw(Ctx, Cx, Cy, Density, C);
				if (!Ctx.OwnsXY(C.AnchorXd, C.AnchorYd))
				{
					continue; // belongs to another chunk column
				}
				++BiomeCounts[static_cast<int32>(C.Biome)];
				++OutBiomeTotal;
				if (Density <= 0.0f || !C.bPotential)
				{
					continue;
				}

				// Deterministic spacing: a potential tree is suppressed when a higher-priority
				// potential tree of a neighbouring cell sits closer than TreeMinSpacingCm. Because
				// the rule only uses pure per-cell potentials, both cells agree on the outcome even
				// when they are owned by different chunks.
				bool bSuppressed = false;
				for (int32 Dy = -1; Dy <= 1 && !bSuppressed; ++Dy)
				{
					for (int32 Dx = -1; Dx <= 1 && !bSuppressed; ++Dx)
					{
						if (Dx == 0 && Dy == 0)
						{
							continue;
						}
						FTreeCell O;
						EvalTreeCellRaw(Ctx, Cx + Dx, Cy + Dy, 1.0f, O);
						if (!O.bPotential)
						{
							continue;
						}
						const double Ddx = O.AnchorXd - C.AnchorXd;
						const double Ddy = O.AnchorYd - C.AnchorYd;
						if (Ddx * Ddx + Ddy * Ddy >= MinDist2)
						{
							continue;
						}
						if (O.Priority > C.Priority || (O.Priority == C.Priority && (Dx > 0 || (Dx == 0 && Dy > 0))))
						{
							bSuppressed = true;
						}
					}
				}
				if (bSuppressed)
				{
					continue;
				}

				FResolvedSurface RS;
				if (!ResolveSurface(Ctx, C.AnchorX, C.AnchorY, TreeProfile, RS))
				{
					continue;
				}

				// Species selection is independent of terrain material and density values.
				const float SpeciesRoll = HashToUnit01(HashCell(Ctx.Seed, SaltTreeSpecies, Cx, Cy));
				const EVegetationSpecies Species = SelectTreeSpecies(C.BE, C.Climate, C.Noise, SpeciesRoll);

				const uint8 Mat = GetTopMaterial(Ctx, static_cast<float>(RS.Pos.X), static_cast<float>(RS.Pos.Y), RS.SurfZ);
				if (Mat == static_cast<uint8>(EExoMaterial::Sand))
				{
					// Trees root in soil; only isolated dry pines rarely tolerate sandy ground.
					if (Species != Pine)
					{
						continue;
					}
					if (HashToUnit01(HashCell(Ctx.Seed, SaltTreeSand, Cx, Cy)) >= 0.30f)
					{
						continue;
					}
				}
				else if (Mat != static_cast<uint8>(EExoMaterial::Soil))
				{
					continue; // stone / rock / ore / air
				}
				if (!PassesAnalyticClearance(Ctx, RS.Pos, TreeProfile))
				{
					continue;
				}

				const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::Get(Species);
				const uint32 HLook = HashCell(Ctx.Seed, SaltTreeLook, Cx, Cy);
				const float Size01 = HashToUnit01(SubHash(HLook, 1u));
				const float Scale = 0.85f + 0.30f * HashToUnit01(SubHash(HLook, 2u));
				const float Yaw = 360.0f * HashToUnit01(SubHash(HLook, 3u));
				const uint8 Variant = static_cast<uint8>(SubHash(HLook, 4u) % static_cast<uint32>(FMath::Max(1, Def.VariantCount)));

				FExoTreeSpawn Spawn;
				Spawn.Species = Species;
				Spawn.Variant = Variant;
				Spawn.PosCm = RS.Pos;
				Spawn.SurfaceNormal = RS.Normal;
				Spawn.YawDegrees = Yaw;
				Spawn.Scale = Scale;
				Spawn.HeightCm = FMath::Lerp(Def.HeightMinCm, Def.HeightMaxCm, Size01) * Scale;
				Spawn.TrunkRadiusCm = FMath::Lerp(Def.RadiusMinCm, Def.RadiusMaxCm, Size01) * Scale;
				Spawn.MaxHealth = Def.BaseHealth * (0.8f + 0.4f * Size01);
				Spawn.ChunkCoord = Ctx.Coord;
				Spawn.Biome = C.Biome;
				const int32 CellZ = FMath::FloorToInt(static_cast<float>(RS.Pos.Z) / TreeCellCm);
				Spawn.Id = ExoVegetationId::MakeId(Ctx.Seed, Ctx.Coord, static_cast<uint8>(EVegetationKind::Tree),
					IdCellCoord(Cx), IdCellCoord(Cy), CellZ, static_cast<uint8>(Species), Variant);
				Out.Trees.Add(Spawn);
			}
		}
	}
#endif // Stage 4: old tree generation disabled
	}

	// ------------------------------------------------------------------ shrubs

	void GenerateShrubs(const FVegContext& Ctx, FExoVegetationChunkData& Out)
	{
		const float Density = FMath::Clamp(Ctx.Params.ShrubDensity, 0.0f, 1.0f);
		if (Density <= 0.0f)
		{
			return;
		}
		const int32 Ix0 = FMath::FloorToInt32(Ctx.OriginXd / static_cast<double>(ShrubCellCm)) - 1;
		const int32 Iy0 = FMath::FloorToInt32(Ctx.OriginYd / static_cast<double>(ShrubCellCm)) - 1;
		const int32 Ix1 = FMath::FloorToInt32((Ctx.OriginXd + Ctx.ChunkSize) / static_cast<double>(ShrubCellCm)) + 1;
		const int32 Iy1 = FMath::FloorToInt32((Ctx.OriginYd + Ctx.ChunkSize) / static_cast<double>(ShrubCellCm)) + 1;

		for (int32 Cy = Iy0; Cy <= Iy1; ++Cy)
		{
			for (int32 Cx = Ix0; Cx <= Ix1; ++Cx)
			{
				const uint32 HAnchor = HashCell(Ctx.Seed, SaltShrubAnchor, Cx, Cy);
				const float Jx = 0.12f + 0.76f * HashToUnit01(SubHash(HAnchor, 0x51u));
				const float Jy = 0.12f + 0.76f * HashToUnit01(SubHash(HAnchor, 0x52u));
				const double AXd = (static_cast<double>(Cx) + static_cast<double>(Jx)) * static_cast<double>(ShrubCellCm);
				const double AYd = (static_cast<double>(Cy) + static_cast<double>(Jy)) * static_cast<double>(ShrubCellCm);
				if (!Ctx.OwnsXY(AXd, AYd))
				{
					continue;
				}
				const float AX = static_cast<float>(AXd);
				const float AY = static_cast<float>(AYd);

				const FExoSurfaceSample S = SampleClimate(Ctx.Climate, AX, AY);
				const FCellNoise NZ = SampleCellNoise(Ctx.Seed, AX, AY);
				const FBiomeEval BE = EvalBiome(S, NZ.Forest, NZ.Edge);
				// Cheap upper-bound pre-roll with the flat/soil/climate-height turf before the SDF
				// surface resolve; the exact turf sample is re-evaluated after ResolveSurface and the
				// effective acceptance is min(exact, pre) so lowering Density stays a strict subset.
				const ExoTurf::FSample PreTurf = SampleTurfPre(Ctx, S, AX, AY);
				const float PreAccept = ComputeShrubAccept(Ctx, BE, S, NZ, PreTurf, false);
				const float Roll = HashToUnit01(HashCell(Ctx.Seed, SaltShrubRoll, Cx, Cy));
				if (!(Roll < PreAccept))
				{
					continue;
				}

				FResolvedSurface RS;
				if (!ResolveSurface(Ctx, AX, AY, ShrubProfile, RS))
				{
					continue;
				}

				const uint8 Mat = GetTopMaterial(Ctx, static_cast<float>(RS.Pos.X), static_cast<float>(RS.Pos.Y), RS.SurfZ);
				const bool bSandy = Mat == static_cast<uint8>(EExoMaterial::Sand);
				if (Mat == static_cast<uint8>(EExoMaterial::Soil) || bSandy)
				{
					// ok
				}
				else if (Mat == static_cast<uint8>(EExoMaterial::Stone))
				{
					// Rocky soil: sparse low shrubs on gentle rock ledges of open / dry biomes.
					const bool bOpen = BE.Biome == EVegetationBiome::Shrubland || BE.Biome == EVegetationBiome::DryScrub
						|| BE.Biome == EVegetationBiome::Rocky || BE.Biome == EVegetationBiome::Alpine || BE.Biome == EVegetationBiome::Woodland;
					if (!bOpen || HashToUnit01(HashCell(Ctx.Seed, SaltShrubRock, Cx, Cy)) >= 0.30f)
					{
						continue;
					}
				}
				else
				{
					continue;
				}

				const ExoTurf::FSample Turf = SampleTurfExact(Ctx, static_cast<float>(RS.Pos.X), static_cast<float>(RS.Pos.Y), RS, Mat);
				const float ExactAccept = FMath::Min(ComputeShrubAccept(Ctx, BE, S, NZ, Turf, bSandy), PreAccept);
				if (!(Roll < ExactAccept))
				{
					continue;
				}

				if (IsNearPotentialTree(Ctx, static_cast<float>(RS.Pos.X), static_cast<float>(RS.Pos.Y)))
				{
					continue;
				}
				if (!PassesAnalyticClearance(Ctx, RS.Pos, ShrubProfile))
				{
					continue;
				}

				const float SpeciesRoll = HashToUnit01(HashCell(Ctx.Seed, SaltShrubSpecies, Cx, Cy));
				const EVegetationSpecies Species = SelectShrubSpecies(BE, S, NZ, Turf, bSandy, SpeciesRoll);
				const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::Get(Species);
				const uint32 HLook = HashCell(Ctx.Seed, SaltShrubLook, Cx, Cy);
				const float Size01 = HashToUnit01(SubHash(HLook, 1u));
				// Broader size variety (0.74..1.28): some young small shrubs next to full-size ones.
				const float Scale = FMath::Clamp(0.78f + 0.42f * HashToUnit01(SubHash(HLook, 2u)) + 0.08f * (Turf.Clump - 0.5f), 0.72f, 1.28f);
				const float Yaw = 360.0f * HashToUnit01(SubHash(HLook, 3u));
				const uint8 Variant = static_cast<uint8>(SubHash(HLook, 4u) % static_cast<uint32>(FMath::Max(1, Def.VariantCount)));

				FExoShrubSpawn Spawn;
				Spawn.Species = Species;
				Spawn.Variant = Variant;
				Spawn.PosCm = RS.Pos;
				Spawn.SurfaceNormal = RS.Normal;
				Spawn.YawDegrees = Yaw;
				Spawn.Scale = Scale;
				Spawn.RadiusCm = FMath::Lerp(Def.RadiusMinCm, Def.RadiusMaxCm, Size01) * Scale;
				Spawn.MaxHealth = Def.BaseHealth * (0.8f + 0.4f * Size01);
				Spawn.ChunkCoord = Ctx.Coord;
				Spawn.Biome = BE.Biome;
				const int32 CellZ = FMath::FloorToInt(static_cast<float>(RS.Pos.Z) / ShrubCellCm);
				Spawn.Id = ExoVegetationId::MakeId(Ctx.Seed, Ctx.Coord, static_cast<uint8>(EVegetationKind::Shrub),
					IdCellCoord(Cx), IdCellCoord(Cy), CellZ, static_cast<uint8>(Species), Variant);
				Out.Shrubs.Add(Spawn);
			}
		}
	}

	// ------------------------------------------------------------------ grass

	/** Jittered world anchor of one 50 cm grass grid cell (pure function of seed + cell). */
	FORCEINLINE void GrassAnchorForCell(uint32 Seed, int32 Cx, int32 Cy, double& OutXd, double& OutYd)
	{
		const uint32 HAnchor = HashCell(Seed, SaltGrassAnchor, Cx, Cy);
		const float Jx = 0.12f + 0.76f * HashToUnit01(SubHash(HAnchor, 0x51u));
		const float Jy = 0.12f + 0.76f * HashToUnit01(SubHash(HAnchor, 0x52u));
		OutXd = (static_cast<double>(Cx) + static_cast<double>(Jx)) * static_cast<double>(GrassCellCm);
		OutYd = (static_cast<double>(Cy) + static_cast<double>(Jy)) * static_cast<double>(GrassCellCm);
	}

	/**
	 * Evaluates one 50 cm grass candidate cell against the context's terrain (SDF grid + materials)
	 * and climate cache. Pure deterministic function of (Ctx, Cx, Cy): returns true and fills
	 * OutSpawn when the cell carries a tuft. Shared by the full-chunk pass (GenerateGrass) and the
	 * terrain-edit refresh (GenerateGrassCellsForChunk), so a regenerated cell produces the identical
	 * plant (ID, position, species, look) for the same terrain.
	 */
	bool EvaluateGrassCell(const FVegContext& Ctx, int32 Cx, int32 Cy, FExoGrassSpawn& OutSpawn)
	{
		const float Density = FMath::Clamp(Ctx.Params.GrassDensity, 0.0f, 1.0f);
		if (Density <= 0.0f)
		{
			return false;
		}
		double AXd = 0.0, AYd = 0.0;
		GrassAnchorForCell(Ctx.Seed, Cx, Cy, AXd, AYd);
		if (!Ctx.OwnsXY(AXd, AYd))
		{
			return false;
		}
		const float AX = static_cast<float>(AXd);
		const float AY = static_cast<float>(AYd);

		const FExoSurfaceSample S = SampleClimate(Ctx.Climate, AX, AY);
		const FCellNoise NZ = SampleCellNoise(Ctx.Seed, AX, AY);
		const FBiomeEval BE = EvalBiome(S, NZ.Forest, NZ.Edge);

		// 1. Cheap pre-roll: flat soil at climate height is an upper bound of the exact green turf
		//    (slope, altitude fade and sand can only lower Green). Most bare-dirt cells are rejected
		//    here before paying for the SDF surface resolve.
		const ExoTurf::FSample PreTurf = SampleTurfPre(Ctx, S, AX, AY);
		const float PreAccept = ComputeGrassAccept(Ctx, BE, NZ, PreTurf, false);
		if (!(PreAccept > 0.0f))
		{
			return false;
		}
		const float Roll = HashToUnit01(HashCell(Ctx.Seed, SaltGrassRoll, Cx, Cy));
		if (!(Roll < PreAccept))
		{
			return false;
		}

		// 2. Exact surface: SDF top crossing, normal/slope, surface-hugging embed + footprint support,
		//    top material, then the same turf model evaluated on the real surface.
		FResolvedSurface RS;
		if (!ResolveSurface(Ctx, AX, AY, GrassProfile, RS))
		{
			return false;
		}

		const uint8 Mat = GetTopMaterial(Ctx, static_cast<float>(RS.Pos.X), static_cast<float>(RS.Pos.Y), RS.SurfZ);
		const bool bSandy = Mat == static_cast<uint8>(EExoMaterial::Sand);
		if (!bSandy && Mat != static_cast<uint8>(EExoMaterial::Soil))
		{
			return false; // no grass on stone, rock, ore or air
		}
		const ExoTurf::FSample Turf = SampleTurfExact(Ctx, static_cast<float>(RS.Pos.X), static_cast<float>(RS.Pos.Y), RS, Mat);

		// 3. Stage 3.2: thin grass on steep slopes (wide clump footprints would overhang / erode):
		//    slope tan 0.45 -> 1.0, 0.70 -> 0.44, 0.80 -> 0.30. Exact <= Pre is preserved (factor <= 1).
		const float SlopeThin = 1.0f - 0.70f * SmoothStepF(0.45f, 0.80f, RS.SlopeTan);
		const float ExactAccept = FMath::Min(ComputeGrassAccept(Ctx, BE, NZ, Turf, bSandy) * SlopeThin, PreAccept);
		if (!(Roll < ExactAccept))
		{
			return false;
		}

		const float SpeciesRoll = HashToUnit01(HashCell(Ctx.Seed, SaltGrassSpecies, Cx, Cy));
		const EVegetationSpecies Species = SelectGrassSpecies(BE, S, NZ, Turf, bSandy, SpeciesRoll);
		const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::Get(Species);
		const uint32 HLook = HashCell(Ctx.Seed, SaltGrassLook, Cx, Cy);
		const float RandColor = HashToUnit01(SubHash(HLook, 1u));
		const float RandScale = HashToUnit01(SubHash(HLook, 2u));
		const float Yaw = 360.0f * HashToUnit01(SubHash(HLook, 3u));
		uint8 Variant = static_cast<uint8>(SubHash(HLook, 4u) % static_cast<uint32>(FMath::Max(1, Def.VariantCount)));
		// Stage 4 (Agent LF): sparse decorative flowers (SM_Flowers_01) as a cheap variant of lush
		// meadow grass: deterministic hash in the look stream (independent of density), species stays
		// GrassMeadow so species mix / biome logic is unchanged; variant 4 maps to the flower mesh.
		if (Species == EVegetationSpecies::GrassMeadow && !bSandy && Turf.Green >= 0.55f && Turf.Dry <= 0.35f
			&& HashToUnit01(SubHash(HLook, 5u)) < LightFoliageFlowerFraction)
		{
			Variant = 4;
		}

		// Per-plant look: thick clumps / lush spots are taller and fuller, gaps thin. Stage 4 Light
		// Foliage clumps are already 0.8-2.2 m wide, so the spawn scale range is tightened to
		// 0.72..1.20 (was 0.80..1.45 for the old small procedural clumps). The colour variation
		// leans straw in dry patches and towards deep green in lush clumps.
		const float ClumpNorm = Clamp01((Turf.Clump - 0.15f) / 0.70f);
		const float Lush01 = SmoothStepF(0.35f, 0.90f, Turf.Green) * (1.0f - 0.60f * Clamp01(Turf.Dry));
		const float FineClump = SmoothStepF(0.30f, 0.80f, NZ.Fine);
		const float Scale = FMath::Clamp(0.70f + 0.20f * ClumpNorm + 0.20f * RandScale + 0.14f * Lush01 + 0.08f * FineClump, 0.72f, 1.20f);
		const float ColorVariation = Clamp01(0.12f + 0.34f * ClumpNorm + 0.36f * Clamp01(Turf.Dry) + 0.26f * RandColor + 0.10f * NZ.Fine);

		OutSpawn = FExoGrassSpawn();
		OutSpawn.Species = Species;
		OutSpawn.Variant = Variant;
		OutSpawn.PosCm = RS.Pos;
		OutSpawn.SurfaceNormal = RS.Normal; // Stage 3.2: HISM instance is tilted to the terrain surface
		OutSpawn.CellX = Cx;
		OutSpawn.CellY = Cy;
		OutSpawn.YawDegrees = Yaw;
		OutSpawn.Scale = Scale;
		OutSpawn.ColorVariation = ColorVariation;
		OutSpawn.ChunkCoord = Ctx.Coord;
		const int32 CellZ = FMath::FloorToInt(static_cast<float>(RS.Pos.Z) / GrassCellCm);
		OutSpawn.Id = ExoVegetationId::MakeId(Ctx.Seed, Ctx.Coord, static_cast<uint8>(EVegetationKind::Grass),
			IdCellCoord(Cx), IdCellCoord(Cy), CellZ, static_cast<uint8>(Species), Variant);
		return true;
	}

	void GenerateGrass(const FVegContext& Ctx, FExoVegetationChunkData& Out)
	{
		if (FMath::Clamp(Ctx.Params.GrassDensity, 0.0f, 1.0f) <= 0.0f)
		{
			return;
		}
		const int32 Ix0 = FMath::FloorToInt32(Ctx.OriginXd / static_cast<double>(GrassCellCm)) - 1;
		const int32 Iy0 = FMath::FloorToInt32(Ctx.OriginYd / static_cast<double>(GrassCellCm)) - 1;
		const int32 Ix1 = FMath::FloorToInt32((Ctx.OriginXd + Ctx.ChunkSize) / static_cast<double>(GrassCellCm)) + 1;
		const int32 Iy1 = FMath::FloorToInt32((Ctx.OriginYd + Ctx.ChunkSize) / static_cast<double>(GrassCellCm)) + 1;

		FExoGrassSpawn Spawn;
		for (int32 Cy = Iy0; Cy <= Iy1; ++Cy)
		{
			for (int32 Cx = Ix0; Cx <= Ix1; ++Cx)
			{
				if (!EvaluateGrassCell(Ctx, Cx, Cy, Spawn))
				{
					continue;
				}
				Out.Grass.Add(Spawn);
				if (Out.Grass.Num() >= MaxGrassPerChunk)
				{
					return;
				}
			}
		}
	}

	/** Regenerates grass for cells whose jittered anchor lies inside WorldBox (terrain-edit refresh). */
	void GenerateGrassCellsInBox(const FVegContext& Ctx, const FBox2D& WorldBox, TArray<FExoGrassSpawn>& Out)
	{
		if (FMath::Clamp(Ctx.Params.GrassDensity, 0.0f, 1.0f) <= 0.0f)
		{
			return;
		}
		const int32 Ix0 = FMath::FloorToInt32(static_cast<float>(WorldBox.Min.X) / GrassCellCm) - 1;
		const int32 Ix1 = FMath::FloorToInt32(static_cast<float>(WorldBox.Max.X) / GrassCellCm) + 1;
		const int32 Iy0 = FMath::FloorToInt32(static_cast<float>(WorldBox.Min.Y) / GrassCellCm) - 1;
		const int32 Iy1 = FMath::FloorToInt32(static_cast<float>(WorldBox.Max.Y) / GrassCellCm) + 1;
		FExoGrassSpawn Spawn;
		for (int32 Cy = Iy0; Cy <= Iy1; ++Cy)
		{
			for (int32 Cx = Ix0; Cx <= Ix1; ++Cx)
			{
				double AXd = 0.0, AYd = 0.0;
				GrassAnchorForCell(Ctx.Seed, Cx, Cy, AXd, AYd);
				if (AXd < static_cast<double>(WorldBox.Min.X) || AXd > static_cast<double>(WorldBox.Max.X)
					|| AYd < static_cast<double>(WorldBox.Min.Y) || AYd > static_cast<double>(WorldBox.Max.Y))
				{
					continue;
				}
				if (EvaluateGrassCell(Ctx, Cx, Cy, Spawn))
				{
					Out.Add(Spawn);
				}
			}
		}
	}

	/** Fills a vegetation context for one chunk layer (shared by GenerateChunk and the edit refresh). */
	void InitVegContext(FVegContext& Ctx, const FIntVector& Coord, const FExoChunkData& Terrain, const FExoWorldGenerator& WorldGenerator, const FExoVegetationGenParams& Params)
	{
		Ctx.Terrain = &Terrain;
		Ctx.World = &WorldGenerator;
		Ctx.Params = Params;
		Ctx.Seed = Params.Seed;
		Ctx.Coord = Coord;
		Ctx.Cells = Terrain.Cells;
		Ctx.Dim = Terrain.Dim();
		Ctx.Voxel = Terrain.VoxelSizeCm;
		Ctx.ChunkCm = static_cast<float>(Terrain.Cells) * Terrain.VoxelSizeCm;
		Ctx.ChunkSize = static_cast<double>(Terrain.Cells) * static_cast<double>(Terrain.VoxelSizeCm);
		const FVector Origin = Terrain.GetOriginCm();
		Ctx.OriginXd = Origin.X;
		Ctx.OriginYd = Origin.Y;
		Ctx.OriginZd = Origin.Z;
		Ctx.OriginX = static_cast<float>(Origin.X);
		Ctx.OriginY = static_cast<float>(Origin.Y);
		Ctx.OriginZ = static_cast<float>(Origin.Z);
		Ctx.Sdf = Terrain.Sdf.GetData();
		Ctx.Mat = Terrain.Material.GetData();
	}

	/** Topmost solid sample per column; returns false when this chunk layer has no air/solid surface crossing. */
	bool BuildColumnTop(FVegContext& Ctx)
	{
		const int32 Dim = Ctx.Dim;
		Ctx.ColTop.SetNumUninitialized(Dim * Dim);
		bool bHasSurfaceCrossing = false;
		for (int32 Ix = 0; Ix < Dim; ++Ix)
		{
			for (int32 Iy = 0; Iy < Dim; ++Iy)
			{
				const int16* Col = Ctx.Sdf + (Ix * Dim + Iy) * Dim;
				int32 Top = -1;
				for (int32 Iz = Dim - 1; Iz >= 0; --Iz)
				{
					if (Col[Iz] < 0)
					{
						Top = Iz;
						break;
					}
				}
				Ctx.ColTop[Ix * Dim + Iy] = static_cast<int16>(Top);
				// A crossing belongs to this chunk layer when the topmost solid sample is a real /
				// ghost sample with an air sample above it inside this grid (indices 1..Dim-2).
				if (Top >= 1 && Top <= Dim - 2)
				{
					bHasSurfaceCrossing = true;
				}
			}
		}
		return bHasSurfaceCrossing;
	}

	/** World-aligned climate cache covering [MinX..MaxX] x [MinY..MaxY] expanded by MarginCm. */
	void BuildClimateGrid(FVegContext& Ctx, double MinX, double MinY, double MaxX, double MaxY, double MarginCm)
	{
		FClimateGrid& G = Ctx.Climate;
		G.Step = ClimateStepCm;
		const double StepD = static_cast<double>(ClimateStepCm);
		const int32 NX0 = FMath::FloorToInt32((MinX - MarginCm) / StepD);
		const int32 NY0 = FMath::FloorToInt32((MinY - MarginCm) / StepD);
		const int32 NX1 = FMath::FloorToInt32((MaxX + MarginCm) / StepD) + 1;
		const int32 NY1 = FMath::FloorToInt32((MaxY + MarginCm) / StepD) + 1;
		G.NodeX0 = NX0;
		G.NodeY0 = NY0;
		G.NX = NX1 - NX0 + 1;
		G.NY = NY1 - NY0 + 1;
		G.Samples.SetNumUninitialized(G.NX * G.NY);
		for (int32 Ix = 0; Ix < G.NX; ++Ix)
		{
			const float Wx = static_cast<float>(static_cast<double>(NX0 + Ix) * StepD);
			for (int32 Iy = 0; Iy < G.NY; ++Iy)
			{
				const float Wy = static_cast<float>(static_cast<double>(NY0 + Iy) * StepD);
				G.Samples[Ix * G.NY + Iy] = Ctx.World->SampleSurface(Wx, Wy);
			}
		}
	}
}

// ============================================================================
// Public API
// ============================================================================

EVegetationBiome FExoVegetationGenerator::ClassifyBiome(const FExoSurfaceSample& Surface, float ForestNoise, float EdgeNoise)
{
	return ExoVegGenDetail::EvalBiome(Surface, ForestNoise, EdgeNoise).Biome;
}

void FExoVegetationGenerator::GetGrassCellAnchor(uint32 Seed, int32 CellX, int32 CellY, double& OutX, double& OutY)
{
	ExoVegGenDetail::GrassAnchorForCell(Seed, CellX, CellY, OutX, OutY);
}

void FExoVegetationGenerator::GenerateGrassCellsForChunk(const FIntVector& Coord, const FExoChunkData& Terrain, const FExoWorldGenerator& WorldGenerator, const FExoVegetationGenParams& Params, const FBox2D& WorldXYBox, TArray<FExoGrassSpawn>& Out)
{
	using namespace ExoVegGenDetail;
	Out.Reset();
	if (!Terrain.IsAllocated() || Terrain.Cells <= 0 || !(Terrain.VoxelSizeCm > 0.0f) || FMath::Clamp(Params.GrassDensity, 0.0f, 1.0f) <= 0.0f)
	{
		return;
	}
	const FVector Origin = Terrain.GetOriginCm();
	const double Margin = static_cast<double>(Terrain.Cells) * static_cast<double>(Terrain.VoxelSizeCm) - 1.0;
	if (WorldXYBox.Max.X < Origin.X || WorldXYBox.Min.X > Origin.X + Margin || WorldXYBox.Max.Y < Origin.Y || WorldXYBox.Min.Y > Origin.Y + Margin)
	{
		return; // box does not overlap this chunk column
	}
	FVegContext Ctx;
	InitVegContext(Ctx, Coord, Terrain, WorldGenerator, Params);
	if (!BuildColumnTop(Ctx))
	{
		return;
	}
	// The climate cache only needs to bracket the requested box (+ one 4 m lattice step).
	BuildClimateGrid(Ctx, static_cast<double>(WorldXYBox.Min.X), static_cast<double>(WorldXYBox.Min.Y), static_cast<double>(WorldXYBox.Max.X), static_cast<double>(WorldXYBox.Max.Y), 400.0);
	GenerateGrassCellsInBox(Ctx, WorldXYBox, Out);
}

void FExoVegetationGenerator::GenerateChunk(const FIntVector& Coord, const FExoChunkData& Terrain, const FExoWorldGenerator& WorldGenerator, const FExoVegetationGenParams& Params, FExoVegetationChunkData& Out)
{
	using namespace ExoVegGenDetail;
	const double StartSeconds = FPlatformTime::Seconds();
	Out.Reset();
	Out.ChunkCoord = Coord;
	Out.Biome = EVegetationBiome::Grassland;
	Out.DensityScale = FMath::Max(0.0f, Params.TreeDensity) * FMath::Max(0.0f, Params.ShrubDensity) * FMath::Max(0.0f, Params.GrassDensity);

	if (!Terrain.IsAllocated() || Terrain.Cells <= 0 || !(Terrain.VoxelSizeCm > 0.0f))
	{
		Out.GenerationMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	FVegContext Ctx;
	InitVegContext(Ctx, Coord, Terrain, WorldGenerator, Params);

	// 1. Column top scan (also the fast reject for all-air / all-solid / sub-surface chunks).
	if (!BuildColumnTop(Ctx))
	{
		Out.GenerationMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return;
	}

	// 2. World-aligned climate cache: one SampleSurface() per node, bilinearly interpolated later.
	BuildClimateGrid(Ctx, Ctx.OriginXd, Ctx.OriginYd, Ctx.OriginXd + Ctx.ChunkSize, Ctx.OriginYd + Ctx.ChunkSize, ClimateMarginCm);

	Out.Trees.Reserve(0);
	Out.Shrubs.Reserve(40);
	Out.Grass.Reserve(1024);

	// 3. Layers. Stage 4 (Agent LF): the old tree layer is disabled (GenerateTrees is an empty hook;
	// Agent ALDER owns the new Black Alder tree system). The chunk biome label is evaluated at the
	// chunk centre from the climate/noise fields (previously the mode of the tree-cell histogram).
	const float CenterX = Ctx.OriginX + 0.5f * Ctx.ChunkCm;
	const float CenterY = Ctx.OriginY + 0.5f * Ctx.ChunkCm;
	const FExoSurfaceSample CenterSurface = SampleClimate(Ctx.Climate, CenterX, CenterY);
	const FCellNoise CenterNoise = SampleCellNoise(Ctx.Seed, CenterX, CenterY);
	Out.Biome = EvalBiome(CenterSurface, CenterNoise.Forest, CenterNoise.Edge).Biome;

	GenerateShrubs(Ctx, Out);

	// Shrubs are generated before grass; the grass pass enforces the per-chunk cap.
	GenerateGrass(Ctx, Out);

	Out.GenerationMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
}

