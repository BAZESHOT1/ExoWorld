#include "World/ExoFarTerrainSubsystem.h"

#include "World/ExoFarTerrainActor.h"
#include "World/ExoChunkSubsystem.h"
#include "WorldGen/ExoWorldGenerator.h"
#include "WorldGen/ExoTurfField.h"
#include "Water/ExoHydrology.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Async/AsyncWork.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "UnrealClient.h"

// ============================================================================
// Console variables
// ============================================================================
namespace ExoFarCvars
{
	TAutoConsoleVariable<int32> CVarEnabled(
		TEXT("Exo.FarTerrain"), 1,
		TEXT("Stage 5.5 far terrain layer: 1 = on (default), 0 = off (far void returns; tiles stay cached for instant re-enable)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarDistance(
		TEXT("Exo.FarTerrain.Distance"), 280000.0f,
		TEXT("Far terrain outer radius in cm (default 280000 = 2.8 km, before the quality preset scale: Low x0.6, Medium x1.0, High x1.15, Ultra x1.3)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarLod0Radius(
		TEXT("Exo.FarTerrain.Lod0Radius"), 45000.0f,
		TEXT("Radius (cm, before quality scale) of the 16 m-spacing far tiles around the camera (default 45000 = 450 m)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarLod1Radius(
		TEXT("Exo.FarTerrain.Lod1Radius"), 140000.0f,
		TEXT("Radius (cm, before quality scale) of the 32 m-spacing far tiles; tiles beyond use 64 m spacing (default 140000 = 1.4 km)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarRebuildCm(
		TEXT("Exo.FarTerrain.RebuildCm"), 1600.0f,
		TEXT("Camera drift (cm) before the far ring is re-centred / the merged far mesh is rebuilt (default 1600 = 16 m)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarZBias(
		TEXT("Exo.FarTerrain.ZBias"), -45.0f,
		TEXT("Vertical offset (cm) applied to far terrain vertices so any overlap with loaded chunks stays below their surface (default -45)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarRimHeight(
		TEXT("Exo.FarTerrain.RimHeight"), 9800.0f,
		TEXT("Distant horizon ridge: outer-ring terrain is lifted toward this skyline height (cm, default 9800 = 98 m; 0 = off). Closes the sky-below-horizon gap beyond the far rim."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarRimStart(
		TEXT("Exo.FarTerrain.RimStart"), 0.70f,
		TEXT("Fraction of Exo.FarTerrain.Distance where the horizon ridge lift starts ramping up (default 0.70; reaches full target height at the outer rim)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWorkers(
		TEXT("Exo.FarTerrain.Workers"), 2,
		TEXT("Concurrent far tile bake tasks (1..4, default 2). Each bake is ~0.5-8 ms on a worker thread."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarWaterRadius(
		TEXT("Exo.FarTerrain.WaterRadius"), 0.0f,
		TEXT("Optional far water: sample hydrology (lakes/rivers, carved beds + flat water quads) only for far tiles within this radius (cm, default 0 = off). ")
		TEXT("Non-zero values build hydrology tiles on workers (tens of ms each) and share the 96-tile hydrology LRU with chunk generation; keep the radius <= ~90000 (about 50 hydro tiles)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarHaze(
		TEXT("Exo.FarTerrain.Haze"), 0.52f,
		TEXT("Material haze blend toward HazeColor at the outer rim (0..1, default 0.52): cools / lightens the distant horizon ridge into the sky."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarHazeStart(
		TEXT("Exo.FarTerrain.HazeStart"), 120000.0f,
		TEXT("Distance (cm) where the far-terrain material haze starts (default 120000 = 1.2 km)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarHazeEnd(
		TEXT("Exo.FarTerrain.HazeEnd"), 320000.0f,
		TEXT("Distance (cm) where the far-terrain material haze reaches HazeStrength (default 320000 = 3.2 km)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarBuildInterval(
		TEXT("Exo.FarTerrain.BuildInterval"), 0.15f,
		TEXT("Minimum seconds between two merged-mesh rebuilds while far tiles finish baking (default 0.15 s)."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarLog(
		TEXT("Exo.FarTerrain.Log"), 0,
		TEXT("1 = log every far-terrain mesh rebuild / tile batch (default 0 = only steady-state summaries and state changes)."),
		ECVF_Default);
}

// ============================================================================
// Constants & small helpers
// ============================================================================
namespace
{
	/** Far tile size: 256 m, aligned with ExoHydrology::TileSizeCm and 8 chunks. */
	constexpr float FarTileSizeCm = 25600.0f;
	constexpr int32 FarNumLods = 3;
	constexpr int32 FarMaxCachedTiles = 1400;

	struct FFarLodDef
	{
		int32 Segments;
		float SpacingCm;
		float SkirtCm;
	};

	/**
	 * Coarse heightfield LODs. All vertex positions sit on the 16 m lattice (spacing divides tile size).
	 * SkirtCm is deliberately deep: LOD boundaries on steep ridges can sag by several metres between the
	 * finer and coarser edge, and the skirt wall (rendered two-sided by M_FarTerrain) has to bridge it.
	 */
	const FFarLodDef GFarLods[FarNumLods] = {
		{ 16, 1600.0f, 800.0f },    // LOD0: 16 m grid, 17x17 samples, 512 terrain quads + 64 skirt quads
		{ 8,  3200.0f, 1900.0f },   // LOD1: 32 m grid, 9x9 samples, 128 + 32 quads
		{ 4,  6400.0f, 1900.0f },   // LOD2: 64 m grid, 5x5 samples, 32 + 16 quads
	};

	FORCEINLINE uint64 FarPackCoord(int32 X, int32 Y)
	{
		return (static_cast<uint64>(static_cast<uint32>(X)) << 32) | static_cast<uint64>(static_cast<uint32>(Y));
	}

	FORCEINLINE int32 FarFloorDiv(float Value, float Extent)
	{
		return FMath::FloorToInt(Value / Extent);
	}

	/** Grid index inside a tile grid of N x N vertices (ix along world X, iy along world Y). */
	FORCEINLINE int32 FarGridIndex(int32 Ix, int32 Iy, int32 N)
	{
		return Iy * N + Ix;
	}

	FORCEINLINE float FarSmoothStep(float E0, float E1, float X)
	{
		const float T = FMath::Clamp((X - E0) / FMath::Max(E1 - E0, 1.0e-5f), 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	}

	/** Top grid vertex index of skirt strip S (0 south, 1 east, 2 north, 3 west) at position K along the edge. */
	FORCEINLINE int32 FarSkirtTopIndex(int32 Side, int32 K, int32 N)
	{
		switch (Side)
		{
		case 0: return K;                              // south edge: y = 0, x increasing
		case 1: return K * N + (N - 1);                // east edge:  x = N-1, y increasing
		case 2: return (N - 1) * N + K;                // north edge: y = N-1, x increasing
		default: return K * N;                         // west edge:  x = 0, y increasing
		}
	}

	/**
	 * Skirt triangle list for one LOD (indices relative to the tile's first vertex; grid vertices are
	 * 0..N*N-1, skirt strip S occupies vertex indices N*N + S*N .. N*N + S*N + N - 1).
	 *
	 * Winding convention (UE left-handed, clockwise front faces): a quad on the ground with corners
	 * c00=(x0,y0), c10=(x1,y0), c01=(x0,y1), c11=(x1,y1) faces up with (c00,c01,c11),(c00,c11,c10).
	 * Skirts hang from the tile border down by SkirtCm so LOD seams never show sky through a crack:
	 * south faces -Y, east +X, north +Y, west -X.
	 */
	const TArray<int32>& GetSkirtIndices(int32 Lod)
	{
		static TArray<int32> Cache[FarNumLods];
		static bool bBuilt[FarNumLods] = { false, false, false };
		const int32 L = FMath::Clamp(Lod, 0, FarNumLods - 1);
		if (!bBuilt[L])
		{
			const int32 N = GFarLods[L].Segments + 1;
			const int32 SkirtBase = N * N;
			TArray<int32>& Out = Cache[L];
			Out.Reset();
			Out.Reserve(4 * (N - 1) * 6);
			for (int32 Side = 0; Side < 4; ++Side)
			{
				for (int32 K = 0; K < N - 1; ++K)
				{
					const int32 TopA = FarSkirtTopIndex(Side, K, N);
					const int32 TopB = FarSkirtTopIndex(Side, K + 1, N);
					const int32 BotA = SkirtBase + Side * N + K;
					const int32 BotB = BotA + 1;
					if (Side == 0 || Side == 1)
					{
						// South (-Y) / east (+X): topA -> topB -> botB faces outward.
						Out.Add(TopA); Out.Add(TopB); Out.Add(BotB);
						Out.Add(TopA); Out.Add(BotB); Out.Add(BotA);
					}
					else
					{
						// North (+Y) / west (-X): reversed.
						Out.Add(TopB); Out.Add(TopA); Out.Add(BotA);
						Out.Add(TopB); Out.Add(BotA); Out.Add(BotB);
					}
				}
			}
			bBuilt[L] = true;
		}
		return Cache[L];
	}

	// ------------------------------------------------------------------------ palette (linear albedo)
	// Calibrated against screenshots of the streamed terrain (M_ExoMaster: ochre soil, pale sand, grey
	// stone + ExoTurf green/straw patches) so the far layer reads as the same landscape under the same
	// sun / sky / exposure (measured: rendered far pixel ~= 1.1x albedo sRGB in direct sun).
	const FLinearColor FarSoilColour(0.200f, 0.118f, 0.056f, 0.0f);
	const FLinearColor FarSandColour(0.235f, 0.160f, 0.078f, 0.0f);
	const FLinearColor FarRockLightColour(0.200f, 0.190f, 0.170f, 0.0f);
	const FLinearColor FarRockDarkColour(0.080f, 0.075f, 0.068f, 0.0f);
	const FLinearColor FarGrassColour(0.078f, 0.130f, 0.030f, 0.0f);
	const FLinearColor FarGrassDryColour(0.170f, 0.130f, 0.050f, 0.0f);
	const FLinearColor FarWaterShallowColour(0.020f, 0.090f, 0.095f, 1.0f);
	const FLinearColor FarWaterDeepColour(0.005f, 0.028f, 0.048f, 1.0f);

	/** Water quads are lifted slightly above the hydrology surface to beat depth precision at range. */
	constexpr float FarWaterLiftCm = 10.0f;

	/** Large-scale ridge pattern along the horizon rim (wavelength ~600-800 m), pure function of world XY. */
	FORCEINLINE float FarRimNoise(float X, float Y)
	{
		const float A = FMath::Sin(X * 0.000085f + 1.3f * FMath::Sin(Y * 0.000070f + 0.7f));
		const float B = FMath::Sin(Y * 0.000100f - 0.8f * FMath::Sin(X * 0.000065f + 2.1f));
		const float C = FMath::Sin((X + Y) * 0.000045f + 0.4f);
		return FMath::Clamp(0.5f + 0.32f * A + 0.26f * B + 0.18f * C, 0.0f, 1.0f);
	}

	// ------------------------------------------------------------------------ bake data
	struct FFarBakeSpec
	{
		int32 TX = 0;
		int32 TY = 0;
		int32 LOD = 1;
		uint32 Seed = 0;
		int32 Epoch = 0;
		/** Sample ExoHydrology (water surfaces + carved beds) for this tile. */
		bool bWater = false;
	};

	struct FFarTile
	{
		int32 TX = 0;
		int32 TY = 0;
		int32 LOD = -1;
		uint32 Seed = 0;
		/** Terrain vertices: N*N grid + 4*N skirt vertices, world-space positions at true height. */
		TArray<FVector> Positions;
		TArray<FVector> Normals;
		TArray<FLinearColor> Colours;
		/** Optional far water quads: 4 vertices + 4 colours per quad (flat layout, 2 triangles per quad). */
		TArray<FVector> WaterPositions;
		TArray<FLinearColor> WaterColours;
		int32 NumWaterQuads = 0;
		uint64 LastUsedSerial = 0;
		double BakeMs = 0.0;
	};

	struct FFarVertexInfo
	{
		float NaturalCm = 0.0f;
		float SandMask = 0.0f;
		float MountainMask = 0.0f;
		float PlateauMask = 0.0f;
		float Moisture = 0.5f;
		float Erosion = 0.0f;
		float NaturalSlope = 0.0f;
		/** Rock likelihood implied by the generator's biome label (stone plateau tops, rocky highlands, badlands). */
		float BiomeRock = 0.0f;
		float WaterZcm = -1.0e9f;
		uint8 WaterType = 0;
	};

	/** Biome label -> base stone likelihood (matches the grey stone that dominates plateau / highland tops in the real terrain). */
	float FarBiomeRockFactor(const FName& Biome)
	{
		static const FName NPlains(TEXT("Plains"));
		static const FName NHills(TEXT("Hills"));
		static const FName NMountains(TEXT("Mountains"));
		static const FName NPlateau(TEXT("Plateau"));
		static const FName NBadlands(TEXT("Badlands"));
		static const FName NRockyHighlands(TEXT("RockyHighlands"));
		static const FName NLowlands(TEXT("Lowlands"));
		static const FName NValley(TEXT("Valley"));
		if (Biome == NPlateau) { return 0.64f; }
		if (Biome == NMountains) { return 0.58f; }
		if (Biome == NRockyHighlands) { return 0.56f; }
		if (Biome == NBadlands) { return 0.42f; }
		if (Biome == NHills) { return 0.10f; }
		if (Biome == NValley) { return 0.06f; }
		if (Biome == NLowlands) { return 0.0f; }
		if (Biome == NPlains) { return 0.0f; }
		return 0.0f;
	}

	/**
	 * Carved ground height at (X, Y) from public hydrology API only: the carve is subtractive
	 * (max(base SDF, (Z - Target) * InvSlope)), so evaluating CarveSdfCm at two heights below the
	 * natural surface yields InvSlope = (r0 - r1) / 100 and Target = Z0 - r0 / InvSlope.
	 * Returns NaturalCm when the column is not carved (single probe, exact equality test).
	 */
	float FarCarvedHeightCm(const FExoWorldGenerator& World, uint32 Seed, float X, float Y, float NaturalCm)
	{
		const float InSdfCm = -1.0e6f;   // 10 km below: always smaller than any real carve SDF (cm)
		uint8 Material = 1;
		const float R0 = ExoHydrology::CarveSdfCm(World, Seed, FVector(X, Y, NaturalCm - 50.0f), InSdfCm, Material);
		if (R0 == InSdfCm)
		{
			return NaturalCm;            // carve inactive at this column
		}
		Material = 1;
		const float R1 = ExoHydrology::CarveSdfCm(World, Seed, FVector(X, Y, NaturalCm - 150.0f), InSdfCm, Material);
		const float InvSlope = (R0 - R1) / 100.0f;
		if (!(InvSlope > 1.0e-4f) || !FMath::IsFinite(InvSlope) || !FMath::IsFinite(R0))
		{
			return NaturalCm;
		}
		const float TargetCm = (NaturalCm - 50.0f) - R0 / InvSlope;
		if (!FMath::IsFinite(TargetCm) || TargetCm >= NaturalCm || TargetCm < NaturalCm - 4000.0f)
		{
			return NaturalCm;
		}
		return TargetCm;
	}

	/**
	 * Far albedo for one terrain vertex (linear RGB, A = 0 terrain gloss mask).
	 * Uses the generator's own biome masks + the shared ExoTurf field so the colour patches line up
	 * with the real terrain: soil / sand base, stone on steep / eroded / mountain ground, green turf
	 * (with straw dry patches) on gentle lowland soil.
	 */
	FLinearColor FarTerrainColour(const FFarVertexInfo& V, const ExoTurf::FSample& Turf, float GridSlopeTan)
	{
		const float SandMix = FarSmoothStep(0.52f, 0.92f, V.SandMask);
		FLinearColor Base = FMath::Lerp(FarSoilColour, FarSandColour, SandMix);

		// Rock exposure: biome (stone plateaus / highlands), steep fine-scale slopes, eroded escarpments.
		const float Steep = FarSmoothStep(0.42f, 0.88f, V.NaturalSlope);
		float RockMix = FMath::Max(Steep * (0.55f + 0.45f * V.BiomeRock), V.BiomeRock * (0.70f + 0.30f * FarSmoothStep(0.10f, 0.45f, V.NaturalSlope)));
		RockMix = FMath::Max(RockMix, 0.90f * FarSmoothStep(0.30f, 0.85f, V.Erosion) * FarSmoothStep(0.28f, 0.62f, V.NaturalSlope + 0.22f));
		RockMix = FMath::Max(RockMix, 0.75f * FarSmoothStep(0.25f, 0.80f, V.MountainMask) * FarSmoothStep(0.22f, 0.58f, V.NaturalSlope + 0.25f * V.Erosion));
		RockMix = FMath::Max(RockMix, 0.65f * FarSmoothStep(0.35f, 0.75f, V.PlateauMask) * FarSmoothStep(0.30f, 0.75f, V.NaturalSlope));
		RockMix = FMath::Max(RockMix, 0.45f * FarSmoothStep(0.30f, 0.90f, V.MountainMask) * FarSmoothStep(0.35f, 0.85f, GridSlopeTan));
		// Patchy soil on top of stone biome ground so plateaus are not a flat grey slab.
		RockMix *= 0.72f + 0.28f * FarSmoothStep(0.25f, 0.75f, 1.0f - V.Moisture + 0.35f * Turf.Clump);
		RockMix = FMath::Clamp(RockMix, 0.0f, 1.0f);

		const FLinearColor Rock = FMath::Lerp(FarRockDarkColour, FarRockLightColour, FMath::Clamp(0.20f + 0.60f * V.Moisture + 0.25f * (1.0f - V.Erosion), 0.0f, 1.0f));
		Base = FMath::Lerp(Base, Rock, RockMix);

		// Green turf (same ExoTurf field as the mesher UV1): olive grass mixed with straw dry patches.
		const float GreenMix = FMath::Clamp(Turf.Green * 0.95f, 0.0f, 1.0f) * (1.0f - RockMix);
		const FLinearColor Grass = FMath::Lerp(FarGrassColour, FarGrassDryColour, FMath::Clamp(Turf.Dry * 0.50f + 0.25f * SandMix, 0.0f, 1.0f));
		FLinearColor Col = FMath::Lerp(Base, Grass, GreenMix);

		// Small per-vertex variation (fine clump noise) so coarse facets read as patchy ground cover.
		const float Variation = 0.90f + 0.20f * Turf.Clump;
		Col.R *= Variation;
		Col.G *= Variation;
		Col.B *= Variation;
		Col.A = 0.0f;
		return Col;
	}

	/** Bakes one far tile on a worker thread. Pure: reads only the shared const generator + hydrology caches. */
	TSharedPtr<FFarTile> BakeFarTile(const FFarBakeSpec& Spec, const FExoWorldGenerator& World)
	{
		const double StartSeconds = FPlatformTime::Seconds();
		TSharedPtr<FFarTile> Tile = MakeShared<FFarTile>();
		Tile->TX = Spec.TX;
		Tile->TY = Spec.TY;
		Tile->LOD = FMath::Clamp(Spec.LOD, 0, FarNumLods - 1);
		Tile->Seed = Spec.Seed;

		const FFarLodDef& Def = GFarLods[Tile->LOD];
		const int32 Seg = Def.Segments;
		const int32 N = Seg + 1;
		const int32 NumGrid = N * N;
		const float Spacing = Def.SpacingCm;
		const float OriginX = static_cast<float>(Spec.TX) * FarTileSizeCm;
		const float OriginY = static_cast<float>(Spec.TY) * FarTileSizeCm;

		TArray<FFarVertexInfo> Info;
		Info.SetNumZeroed(NumGrid);
		TArray<float> Heights;
		Heights.SetNumUninitialized(NumGrid);

		// 1) Sample heights + biome masks (+ optional hydrology).
		for (int32 Iy = 0; Iy < N; ++Iy)
		{
			const float Y = OriginY + static_cast<float>(Iy) * Spacing;
			for (int32 Ix = 0; Ix < N; ++Ix)
			{
				const float X = OriginX + static_cast<float>(Ix) * Spacing;
				const int32 Idx = FarGridIndex(Ix, Iy, N);

				const FExoSurfaceSample S = World.SampleSurface(X, Y);
				float Height = FMath::IsFinite(S.HeightCm) ? S.HeightCm : 0.0f;

				FFarVertexInfo& V = Info[Idx];
				V.NaturalCm = Height;
				V.SandMask = S.SandMask;
				V.MountainMask = S.MountainMask;
				V.PlateauMask = S.PlateauMask;
				V.Moisture = S.Moisture;
				V.Erosion = S.Erosion;
				V.NaturalSlope = S.Slope;
				V.BiomeRock = FarBiomeRockFactor(S.Biome);

				if (Spec.bWater)
				{
					const FExoHydroSample HS = ExoHydrology::SampleColumn(Spec.Seed, X, Y);
					if (HS.Type != EExoWaterBody::None && HS.Type != EExoWaterBody::Underground && HS.SurfaceZcm > HS.BedZcm + 1.0f && FMath::IsFinite(HS.SurfaceZcm))
					{
						V.WaterZcm = HS.SurfaceZcm;
						V.WaterType = static_cast<uint8>(HS.Type);
					}
					Height = FarCarvedHeightCm(World, Spec.Seed, X, Y, Height);
				}
				Heights[Idx] = Height;
			}
		}

		// 2) Normals from grid gradients, colours, and the vertex arrays (grid + skirt strips).
		const int32 TotalVerts = NumGrid + 4 * N;
		Tile->Positions.SetNumUninitialized(TotalVerts);
		Tile->Normals.SetNumUninitialized(TotalVerts);
		Tile->Colours.SetNumUninitialized(TotalVerts);

		for (int32 Iy = 0; Iy < N; ++Iy)
		{
			for (int32 Ix = 0; Ix < N; ++Ix)
			{
				const int32 Idx = FarGridIndex(Ix, Iy, N);
				const int32 IxM = FMath::Max(Ix - 1, 0);
				const int32 IxP = FMath::Min(Ix + 1, N - 1);
				const int32 IyM = FMath::Max(Iy - 1, 0);
				const int32 IyP = FMath::Min(Iy + 1, N - 1);
				const float DhDx = (Heights[FarGridIndex(IxP, Iy, N)] - Heights[FarGridIndex(IxM, Iy, N)]) / (static_cast<float>(IxP - IxM) * Spacing);
				const float DhDy = (Heights[FarGridIndex(Ix, IyP, N)] - Heights[FarGridIndex(Ix, IyM, N)]) / (static_cast<float>(IyP - IyM) * Spacing);
				const float GridSlopeTan = FMath::Sqrt(DhDx * DhDx + DhDy * DhDy);

				FVector Normal(-DhDx, -DhDy, 1.0);
				Normal.Normalize();

				const float X = OriginX + static_cast<float>(Ix) * Spacing;
				const float Y = OriginY + static_cast<float>(Iy) * Spacing;
				const FFarVertexInfo& V = Info[Idx];
				const uint8 TopMaterial = static_cast<uint8>(V.SandMask > 0.5f ? EExoMaterial::Sand : EExoMaterial::Soil);
				const ExoTurf::FSample Turf = ExoTurf::Sample(Spec.Seed, X, Y, V.NaturalCm, V.NaturalSlope, TopMaterial);

				Tile->Positions[Idx] = FVector(X, Y, Heights[Idx]);
				Tile->Normals[Idx] = Normal;
				Tile->Colours[Idx] = FarTerrainColour(V, Turf, GridSlopeTan);
			}
		}

		// Skirt strips: duplicate each border row, dropped by SkirtCm, same normal & colour.
		for (int32 Side = 0; Side < 4; ++Side)
		{
			for (int32 K = 0; K < N; ++K)
			{
				const int32 Top = FarSkirtTopIndex(Side, K, N);
				const int32 Dst = NumGrid + Side * N + K;
				Tile->Positions[Dst] = Tile->Positions[Top] - FVector(0.0, 0.0, Def.SkirtCm);
				Tile->Normals[Dst] = Tile->Normals[Top];
				Tile->Colours[Dst] = Tile->Colours[Top];
			}
		}

		// 3) Optional far water quads: flat quads at the hydrology surface where all 4 corners carry a
		//    consistent water body and the (carved) terrain clearly sits below it.
		if (Spec.bWater)
		{
			Tile->WaterPositions.Reserve(Seg * Seg * 4);
			Tile->WaterColours.Reserve(Seg * Seg * 4);
			for (int32 Iy = 0; Iy < Seg; ++Iy)
			{
				for (int32 Ix = 0; Ix < Seg; ++Ix)
				{
					const int32 C00 = FarGridIndex(Ix, Iy, N);
					const int32 C10 = FarGridIndex(Ix + 1, Iy, N);
					const int32 C11 = FarGridIndex(Ix + 1, Iy + 1, N);
					const int32 C01 = FarGridIndex(Ix, Iy + 1, N);
					const FFarVertexInfo& V00 = Info[C00];
					const FFarVertexInfo& V10 = Info[C10];
					const FFarVertexInfo& V11 = Info[C11];
					const FFarVertexInfo& V01 = Info[C01];
					if (V00.WaterType == 0 || V10.WaterType == 0 || V11.WaterType == 0 || V01.WaterType == 0)
					{
						continue;
					}
					const float ZMin = FMath::Min(FMath::Min(V00.WaterZcm, V10.WaterZcm), FMath::Min(V11.WaterZcm, V01.WaterZcm));
					const float ZMax = FMath::Max(FMath::Max(V00.WaterZcm, V10.WaterZcm), FMath::Max(V11.WaterZcm, V01.WaterZcm));
					if (ZMax - ZMin > 90.0f)
					{
						continue;   // waterfall / steep drop: not a flat pool
					}
					const float WaterZ = 0.25f * (V00.WaterZcm + V10.WaterZcm + V11.WaterZcm + V01.WaterZcm);
					const float BedZ = 0.25f * (Heights[C00] + Heights[C10] + Heights[C11] + Heights[C01]);
					if (BedZ > WaterZ - 25.0f)
					{
						continue;   // terrain reaches the surface here: shoreline, not open water
					}
					const float Depth01 = FMath::Clamp((WaterZ - BedZ) / 500.0f, 0.0f, 1.0f);
					const FLinearColor WaterColour = FMath::Lerp(FarWaterShallowColour, FarWaterDeepColour, Depth01);

					const int32 Q00 = FarGridIndex(Ix, Iy, N);
					const int32 Q10 = FarGridIndex(Ix + 1, Iy, N);
					const int32 Q11 = FarGridIndex(Ix + 1, Iy + 1, N);
					const int32 Q01 = FarGridIndex(Ix, Iy + 1, N);
					const float WZ = WaterZ + FarWaterLiftCm;
					Tile->WaterPositions.Add(FVector(Tile->Positions[Q00].X, Tile->Positions[Q00].Y, WZ));
					Tile->WaterPositions.Add(FVector(Tile->Positions[Q10].X, Tile->Positions[Q10].Y, WZ));
					Tile->WaterPositions.Add(FVector(Tile->Positions[Q11].X, Tile->Positions[Q11].Y, WZ));
					Tile->WaterPositions.Add(FVector(Tile->Positions[Q01].X, Tile->Positions[Q01].Y, WZ));
					Tile->WaterColours.Add(WaterColour);
					Tile->WaterColours.Add(WaterColour);
					Tile->WaterColours.Add(WaterColour);
					Tile->WaterColours.Add(WaterColour);
					++Tile->NumWaterQuads;
				}
			}
		}

		Tile->BakeMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		return Tile;
	}

	// ------------------------------------------------------------------------ bake task
	struct FFarTileBakeTask : public FNonAbandonableTask
	{
		friend class FAsyncTask<FFarTileBakeTask>;

	public:
		FFarTileBakeTask(const FFarBakeSpec& InSpec, TSharedPtr<FExoWorldGenerator> InGenerator)
			: Spec(InSpec)
			, Generator(MoveTemp(InGenerator))
		{
		}

		void DoWork()
		{
			if (Generator.IsValid())
			{
				// ExoWorld targets are built without C++ exceptions (no /EHsc): the bake is pure math on a validated
				// generator and returns an empty result on degenerate input instead of throwing.
				Result = BakeFarTile(Spec, *Generator);
			}
		}

		FORCEINLINE TStatId GetStatId() const
		{
			RETURN_QUICK_DECLARE_CYCLE_STAT(FFarTileBakeTask, STATGROUP_ThreadPoolAsyncTasks);
		}

		FFarBakeSpec Spec;
		TSharedPtr<FExoWorldGenerator> Generator;
		TSharedPtr<FFarTile> Result;
	};

	/** Quality preset multiplier for the far distances (Low is shorter, High/Ultra longer). */
	float FarQualityScale(const UWorld* World)
	{
		EExoQualityPreset Preset = EExoQualityPreset::Medium;
		if (const UExoQualitySubsystem* Quality = World ? World->GetSubsystem<UExoQualitySubsystem>() : nullptr)
		{
			Preset = Quality->GetPreset();
		}
		else if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
		{
			Preset = Settings->Quality;
		}
		switch (Preset)
		{
		case EExoQualityPreset::Low: return 0.60f;
		case EExoQualityPreset::High: return 1.15f;
		case EExoQualityPreset::Ultra: return 1.30f;
		default: return 1.00f;
		}
	}
}

// ============================================================================
// Impl
// ============================================================================
struct FExoFarTerrainImpl
{
	struct FWantedTile
	{
		int32 TX = 0;
		int32 TY = 0;
		int32 LOD = 2;
		uint64 Key = 0;
		float MinDistCm = 0.0f;
		float CenterDistCm = 0.0f;
	};

	// --- world / seed state
	uint32 Seed = 0;
	int32 Epoch = 0;
	TSharedPtr<FExoWorldGenerator> Generator;
	float ChunkExtentCm = 3200.0f;

	// --- activity / ring state
	bool bActive = false;
	bool bHasRing = false;
	float RingX = 0.0f;
	float RingY = 0.0f;
	bool bRingDirty = true;
	bool bTilesDirty = false;
	bool bWantedDirty = true;
	bool bForceFullRebuild = false;
	bool bLoggedSteady = false;
	FString DirtyReason = TEXT("init");

	// --- effective config (per tick)
	float EffDistanceCm = 0.0f;
	float EffLod0Cm = 0.0f;
	float EffLod1Cm = 0.0f;
	float EffZBiasCm = -45.0f;
	float EffWaterRadiusCm = 0.0f;
	float EffRimHeightCm = 0.0f;
	float EffRimStartFrac = 0.70f;
	float EffQScale = 1.0f;
	bool bAppliedConfig = false;
	float AppliedDistanceCm = 0.0f;
	float AppliedLod0Cm = 0.0f;
	float AppliedLod1Cm = 0.0f;
	float AppliedWaterRadiusCm = -1.0f;

	// --- tiles
	TArray<FWantedTile> Wanted;
	TSet<uint64> WantedKeys;
	TMap<uint64, TSharedPtr<FFarTile>> Cache;
	uint64 UseSerial = 1;
	TArray<TUniquePtr<FAsyncTask<FFarTileBakeTask>>> InFlight;
	TSet<uint64> InFlightKeys;
	int32 PendingCount = 0;
	bool bRequestedShotsInFlight = false;

	// --- ready chunk footprint (hole)
	uint32 ReadySignature = 0;
	double LastReadyPollSeconds = -1.0;
	TSet<uint64> ReadyChunks;
	FBox2D ReadyBox = FBox2D(ForceInit);
	bool bHasReadyBox = false;

	// --- timers / stats
	double LastBuildSeconds = -1.0;
	double LastLogSeconds = -1.0;
	double TotalBakeMs = 0.0;
	double TotalBuildMs = 0.0;
	FExoFarTerrainStats Stats;

	// --- QA screenshot (ExoFarShot console command)
	FString ShotPath;
	double ShotTime = -1.0;
	float ShotYaw = 0.0f;
	float ShotPitch = 0.0f;

	// --- built-in QA sequence: -ExoFarQA=<outDir> [-ExoFarQAMode=full|spawn|water] [-ExoFarQAYaw=deg] [-ExoFarQAPitch=deg]
	struct FQAStep
	{
		enum class EKind : uint8 { Wait, WaitSteady, Shot, Exec, Info, HighPoint, Walk, WaterPoint };
		EKind Kind = EKind::Wait;
		FString Str;       // shot file name / exec command / info tag
		float A = 0.0f;    // wait seconds / steady timeout / shot yaw / walk seconds / highpoint radius (m)
		float B = 0.0f;    // shot pitch / walk speed (cm/s) / highpoint yaw
		float C = 0.0f;    // walk yaw (deg)
	};
	TArray<FQAStep> QASteps;
	bool bQAActive = false;
	FString QADir;
	int32 QAStepIndex = 0;
	int32 QAPhase = 0;
	double QANextTime = 0.0;
	bool bQASteadyWait = false;
	double QASteadyDeadline = 0.0;
	bool bQAWalking = false;
	double QAWalkUntil = 0.0;
	double QAWalkStart = 0.0;
	double QAWalkLast = 0.0;
	float QAWalkSpeed = 0.0f;
	float QAWalkDist = 0.0f;
	FVector2D QAWalkDir = FVector2D(1.0, 0.0);
	/** Last yaw chosen by a WaterPoint QA step; Shot steps with A <= -999 look along it. */
	float QALookYaw = 90.0f;

	// --- scratch buffers for the merged mesh (reused across rebuilds)
	TArray<FVector> MeshPositions;
	TArray<FVector> MeshNormals;
	TArray<FLinearColor> MeshColours;
	TArray<int32> MeshIndices;

	// -------------------------------------------------------------------- lifecycle helpers
	void CancelInFlight()
	{
		for (TUniquePtr<FAsyncTask<FFarTileBakeTask>>& Task : InFlight)
		{
			if (Task.IsValid())
			{
				Task->EnsureCompletion();
			}
		}
		InFlight.Reset();
		InFlightKeys.Reset();
		PendingCount = 0;
	}

	void ResetWorldState()
	{
		CancelInFlight();
		Cache.Reset();
		Wanted.Reset();
		WantedKeys.Reset();
		ReadyChunks.Reset();
		ReadySignature = 0;
		ReadyBox = FBox2D(ForceInit);
		bHasReadyBox = false;
		LastReadyPollSeconds = -1.0;
		LastBuildSeconds = -1.0;
		++Epoch;
		bHasRing = false;
		bRingDirty = true;
		bTilesDirty = false;
		bWantedDirty = true;
		bLoggedSteady = false;
		DirtyReason = TEXT("seed");
		Stats = FExoFarTerrainStats();
		Stats.Seed = Seed;
		TotalBakeMs = 0.0;
		TotalBuildMs = 0.0;
		UseSerial = 1;
	}

	void RebuildWantedList()
	{
		Wanted.Reset();
		WantedKeys.Reset();
		bWantedDirty = false;

		const float T = FarTileSizeCm;
		const float RMax = EffDistanceCm;
		const int32 TX0 = FMath::FloorToInt((RingX - RMax) / T) - 1;
		const int32 TX1 = FMath::FloorToInt((RingX + RMax) / T) + 1;
		const int32 TY0 = FMath::FloorToInt((RingY - RMax) / T) - 1;
		const int32 TY1 = FMath::FloorToInt((RingY + RMax) / T) + 1;

		for (int32 TY = TY0; TY <= TY1; ++TY)
		{
			const float Y0 = static_cast<float>(TY) * T;
			const float Y1 = Y0 + T;
			const float CY = Y0 + 0.5f * T;
			const float DY = RingY < Y0 ? (Y0 - RingY) : (RingY > Y1 ? (RingY - Y1) : 0.0f);
			for (int32 TX = TX0; TX <= TX1; ++TX)
			{
				const float X0 = static_cast<float>(TX) * T;
				const float X1 = X0 + T;
				const float CX = X0 + 0.5f * T;
				const float DX = RingX < X0 ? (X0 - RingX) : (RingX > X1 ? (RingX - X1) : 0.0f);

				// Include every tile whose footprint intersects the outer disc (round rim, no missing corners).
				const float MinDistSq = DX * DX + DY * DY;
				if (MinDistSq > RMax * RMax)
				{
					continue;
				}
				const float CenterDist = FMath::Sqrt(FMath::Square(CX - RingX) + FMath::Square(CY - RingY));

				FWantedTile W;
				W.TX = TX;
				W.TY = TY;
				W.LOD = CenterDist < EffLod0Cm ? 0 : (CenterDist < EffLod1Cm ? 1 : 2);
				W.Key = FarPackCoord(TX, TY);
				W.MinDistCm = FMath::Sqrt(MinDistSq);
				W.CenterDistCm = CenterDist;
				Wanted.Add(W);
				WantedKeys.Add(W.Key);
			}
		}

		// Bake priority: nearest tiles first (the seam with the streamed chunks appears first).
		Wanted.Sort([](const FWantedTile& A, const FWantedTile& B)
		{
			if (A.MinDistCm != B.MinDistCm)
			{
				return A.MinDistCm < B.MinDistCm;
			}
			if (A.TX != B.TX)
			{
				return A.TX < B.TX;
			}
			return A.TY < B.TY;
		});
	}

	/** Polls ready chunks (throttled) and returns true when the ready footprint changed. */
	bool PollReadyChunks(UExoChunkSubsystem& Chunks, double Now)
	{
		if (Now - LastReadyPollSeconds < 0.2)
		{
			return false;
		}
		LastReadyPollSeconds = Now;

		TArray<FExoChunkDebugInfo> Loaded;
		Chunks.CollectLoadedChunks(Loaded);

		// Only chunks that can touch the ring matter; far-away chunks must not churn the signature.
		const float Relevant = FMath::Max(EffDistanceCm + FarTileSizeCm, EffDistanceCm);
		const float E = FMath::Max(ChunkExtentCm, 100.0f);

		TSet<uint64> NewReady;
		FBox2D NewBox(ForceInit);
		uint32 Sig = 0;
		for (const FExoChunkDebugInfo& Info : Loaded)
		{
			if (!Info.bReady)
			{
				continue;
			}
			const float BX0 = static_cast<float>(Info.Bounds.Min.X);
			const float BY0 = static_cast<float>(Info.Bounds.Min.Y);
			const float BX1 = static_cast<float>(Info.Bounds.Max.X);
			const float BY1 = static_cast<float>(Info.Bounds.Max.Y);
			const float Ddx = RingX < BX0 ? (BX0 - RingX) : (RingX > BX1 ? (RingX - BX1) : 0.0f);
			const float Ddy = RingY < BY0 ? (BY0 - RingY) : (RingY > BY1 ? (RingY - BY1) : 0.0f);
			if (Ddx * Ddx + Ddy * Ddy > Relevant * Relevant)
			{
				continue;
			}
			const uint64 Key = FarPackCoord(Info.Coord.X, Info.Coord.Y);
			if (NewReady.Contains(Key))
			{
				continue;
			}
			NewReady.Add(Key);
			Sig = HashCombine(Sig, GetTypeHash(Key));
			NewBox += FVector2D(BX0, BY0);
			NewBox += FVector2D(BX1, BY1);
		}
		Sig = HashCombine(Sig, GetTypeHash(static_cast<uint32>(NewReady.Num())));

		if (Sig != ReadySignature || NewReady.Num() != ReadyChunks.Num())
		{
			ReadySignature = Sig;
			ReadyChunks = MoveTemp(NewReady);
			ReadyBox = NewBox;
			bHasReadyBox = NewReady.Num() > 0 && NewBox.bIsValid;
			return true;
		}
		return false;
	}

	FORCEINLINE bool IsInsideReadyChunk(float X, float Y) const
	{
		// Same floor-division as UExoChunkSubsystem::FloorDivChunk (world cm / chunk extent).
		const double E = static_cast<double>(ChunkExtentCm);
		return ReadyChunks.Contains(FarPackCoord(FMath::FloorToInt(static_cast<double>(X) / E), FMath::FloorToInt(static_cast<double>(Y) / E)));
	}

	// -------------------------------------------------------------------- merged ring mesh
	void RebuildRingMesh(UExoFarTerrainSubsystem& Sub, UExoChunkSubsystem* Chunks, double Now)
	{
		const double StartSeconds = FPlatformTime::Seconds();

		MeshPositions.Reset();
		MeshNormals.Reset();
		MeshColours.Reset();
		MeshIndices.Reset();
		if (MeshPositions.GetAllocatedSize() < 64 * 1024)
		{
			MeshPositions.Reserve(40 * 1024);
			MeshNormals.Reserve(40 * 1024);
			MeshColours.Reserve(40 * 1024);
			MeshIndices.Reserve(180 * 1024);
		}

		const float ZBias = EffZBiasCm;
		const bool bHaveReady = bHasReadyBox && ReadyChunks.Num() > 0;
		// Distant horizon ridge: lifts the outer ring toward a skyline height so the sky-below-horizon
		// gap beyond the far rim is closed from every vantage point (applied at build time: the ridge
		// follows the ring centre, baked tiles stay reusable as the camera moves).
		const float RimHeight = EffRimHeightCm;
		const float RimStart = EffDistanceCm * EffRimStartFrac;
		const float RimSpan = FMath::Max(EffDistanceCm - RimStart, 1000.0f);
		const bool bRim = RimHeight > 1.0f;
		int32 VisibleTiles = 0;
		int32 WaterQuads = 0;
		int32 SkippedQuads = 0;

		for (const FWantedTile& W : Wanted)
		{
			const TSharedPtr<FFarTile>* FoundPtr = Cache.Find(W.Key);
			if (!FoundPtr || !FoundPtr->IsValid())
			{
				continue;
			}
			const FFarTile& Tile = **FoundPtr;
			if (Tile.LOD != W.LOD || Tile.Seed != Seed || Tile.Positions.Num() == 0)
			{
				continue;
			}

			const FFarLodDef& Def = GFarLods[Tile.LOD];
			const int32 Seg = Def.Segments;
			const int32 N = Seg + 1;
			const int32 NumTerrainVerts = Tile.Positions.Num();
			const int32 BaseVert = MeshPositions.Num();

			// Overlap with the ready-chunk footprint? Only those tiles pay the per-quad hole test.
			const float TX0 = static_cast<float>(Tile.TX) * FarTileSizeCm;
			const float TY0 = static_cast<float>(Tile.TY) * FarTileSizeCm;
			const float TX1 = TX0 + FarTileSizeCm;
			const float TY1 = TY0 + FarTileSizeCm;
			const bool bOverlapsReady = bHaveReady
				&& TX1 >= ReadyBox.Min.X && TX0 <= ReadyBox.Max.X
				&& TY1 >= ReadyBox.Min.Y && TY0 <= ReadyBox.Max.Y;

			// Terrain vertices (grid + skirts) with the Z bias (+ horizon ridge lift near the outer rim).
			for (int32 V = 0; V < NumTerrainVerts; ++V)
			{
				FVector P = Tile.Positions[V];
				P.Z += ZBias;
				if (bRim)
				{
					const float Rx = static_cast<float>(P.X) - RingX;
					const float Ry = static_cast<float>(P.Y) - RingY;
					const float Dist = FMath::Sqrt(Rx * Rx + Ry * Ry);
					if (Dist > RimStart)
					{
						const float T = FMath::Clamp((Dist - RimStart) / RimSpan, 0.0f, 1.0f);
						const float S = T * T * (3.0f - 2.0f * T);
						const float Ridge = 0.80f + 0.34f * FarRimNoise(static_cast<float>(P.X), static_cast<float>(P.Y));
						const float TargetZ = RimHeight * Ridge;
						if (TargetZ > P.Z)
						{
							P.Z += S * (TargetZ - P.Z);
						}
					}
				}
				MeshPositions.Add(P);
			}
			MeshNormals.Append(Tile.Normals);
			MeshColours.Append(Tile.Colours);

			// Terrain grid quads (skip quads whose 4 corners all lie inside ready streamed chunks).
			for (int32 Iy = 0; Iy < Seg; ++Iy)
			{
				const float Y0 = TY0 + static_cast<float>(Iy) * Def.SpacingCm;
				const float Y1 = Y0 + Def.SpacingCm;
				for (int32 Ix = 0; Ix < Seg; ++Ix)
				{
					if (bOverlapsReady)
					{
						const float X0 = TX0 + static_cast<float>(Ix) * Def.SpacingCm;
						const float X1 = X0 + Def.SpacingCm;
						if (IsInsideReadyChunk(X0, Y0) && IsInsideReadyChunk(X1, Y0) && IsInsideReadyChunk(X1, Y1) && IsInsideReadyChunk(X0, Y1))
						{
							++SkippedQuads;
							continue;
						}
					}
					const int32 C00 = BaseVert + FarGridIndex(Ix, Iy, N);
					const int32 C10 = C00 + 1;
					const int32 C01 = C00 + N;
					const int32 C11 = C01 + 1;
					// Upward-facing (clockwise in UE's left-handed space): (c00, c01, c11), (c00, c11, c10).
					MeshIndices.Add(C00); MeshIndices.Add(C01); MeshIndices.Add(C11);
					MeshIndices.Add(C00); MeshIndices.Add(C11); MeshIndices.Add(C10);
				}
			}

			// Skirts along the four tile borders (hide LOD seam cracks).
			const TArray<int32>& Skirt = GetSkirtIndices(Tile.LOD);
			for (int32 I = 0; I < Skirt.Num(); ++I)
			{
				MeshIndices.Add(BaseVert + Skirt[I]);
			}

			// Optional far water quads.
			if (Tile.NumWaterQuads > 0)
			{
				const int32 BaseWaterVert = MeshPositions.Num();
				int32 AddedQuads = 0;
				for (int32 Q = 0; Q < Tile.NumWaterQuads; ++Q)
				{
					const int32 Src = Q * 4;
					const FVector& P0 = Tile.WaterPositions[Src + 0];
					const FVector& P1 = Tile.WaterPositions[Src + 1];
					const FVector& P2 = Tile.WaterPositions[Src + 2];
					const FVector& P3 = Tile.WaterPositions[Src + 3];
					if (bHaveReady
						&& IsInsideReadyChunk(static_cast<float>(P0.X), static_cast<float>(P0.Y))
						&& IsInsideReadyChunk(static_cast<float>(P1.X), static_cast<float>(P1.Y))
						&& IsInsideReadyChunk(static_cast<float>(P2.X), static_cast<float>(P2.Y))
						&& IsInsideReadyChunk(static_cast<float>(P3.X), static_cast<float>(P3.Y)))
					{
						continue;
					}
					// Water surfaces keep their true elevation (no Z bias): the lake / river surface is
					// exact relative to the shore and only rendered outside ready chunks.
					MeshPositions.Add(P0);
					MeshPositions.Add(P1);
					MeshPositions.Add(P2);
					MeshPositions.Add(P3);
					MeshNormals.Add(FVector(0.0, 0.0, 1.0));
					MeshNormals.Add(FVector(0.0, 0.0, 1.0));
					MeshNormals.Add(FVector(0.0, 0.0, 1.0));
					MeshNormals.Add(FVector(0.0, 0.0, 1.0));
					MeshColours.Add(Tile.WaterColours[Src + 0]);
					MeshColours.Add(Tile.WaterColours[Src + 1]);
					MeshColours.Add(Tile.WaterColours[Src + 2]);
					MeshColours.Add(Tile.WaterColours[Src + 3]);
					++AddedQuads;
				}
				for (int32 Q = 0; Q < AddedQuads; ++Q)
				{
					const int32 B = BaseWaterVert + Q * 4;
					MeshIndices.Add(B + 0); MeshIndices.Add(B + 3); MeshIndices.Add(B + 2);
					MeshIndices.Add(B + 0); MeshIndices.Add(B + 2); MeshIndices.Add(B + 1);
				}
				WaterQuads += AddedQuads;
			}

			++VisibleTiles;
		}

		// Upload the merged mesh (1 section, 1 draw call).
		UMaterialInterface* Material = Sub.FarMID ? static_cast<UMaterialInterface*>(Sub.FarMID.Get()) : static_cast<UMaterialInterface*>(Sub.FarMaterial.Get());
		if (Sub.FarActor)
		{
			Sub.FarActor->ApplyFarMesh(MeshPositions, MeshNormals, MeshColours, MeshIndices, Material);
		}

		const double BuildMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
		LastBuildSeconds = Now;
		bRingDirty = false;
		bTilesDirty = false;
		++Stats.Builds;
		TotalBuildMs += BuildMs;
		Stats.LastBuildMs = BuildMs;
		Stats.MaxBuildMs = FMath::Max(Stats.MaxBuildMs, BuildMs);
		Stats.Triangles = MeshIndices.Num() / 3;
		Stats.Vertices = MeshPositions.Num();
		Stats.WaterQuads = WaterQuads;
		Stats.VisibleTiles = VisibleTiles;
		Stats.LastBuildReason = DirtyReason;

		if (Chunks)
		{
			Stats.ReadyChunks = ReadyChunks.Num();
		}

		if (ExoFarCvars::CVarLog.GetValueOnGameThread() != 0)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: build #%d reason=%s tiles=%d/%d tris=%d verts=%d water=%d skippedQuads=%d buildMs=%.2f radius=%.0fm"),
				Stats.Builds, *DirtyReason, VisibleTiles, Wanted.Num(), Stats.Triangles, Stats.Vertices, WaterQuads, SkippedQuads, BuildMs, EffDistanceCm * 0.01f);
		}
	}

	// -------------------------------------------------------------------- per-frame tick
	void Tick(UExoFarTerrainSubsystem& Sub, UWorld& World)
	{
		const double Now = FPlatformTime::Seconds();

		// QA screenshot request (works regardless of master switch).
		if (ShotTime >= 0.0 && Now >= ShotTime)
		{
			ShotTime = -1.0;
			if (!ShotPath.IsEmpty())
			{
				FScreenshotRequest::RequestScreenshot(ShotPath, /*bShowUI*/ false, /*bAddFilenameSuffix*/ false);
				UE_LOG(LogExoRender, Log, TEXT("ExoFarShot: requested '%s' (yaw %.1f pitch %.1f)."), *ShotPath, ShotYaw, ShotPitch);
			}
		}

		UExoChunkSubsystem* Chunks = World.GetSubsystem<UExoChunkSubsystem>();
		const bool bCvarOn = ExoFarCvars::CVarEnabled.GetValueOnGameThread() != 0;
		const bool bDedicated = World.GetNetMode() == NM_DedicatedServer;
		const bool bWorldReady = Chunks != nullptr && Chunks->IsWorldInitialized();

		if (!bCvarOn || bDedicated || !bWorldReady)
		{
			if (bActive)
			{
				Deactivate(Sub);
			}
			return;
		}

		// World (re)generation: reset tiles & generator copy for the new seed.
		const uint32 WorldSeed = Chunks->GetWorldSeed();
		if (WorldSeed != Seed || !Generator.IsValid())
		{
			CancelInFlight();
			Seed = WorldSeed;
			Generator = MakeShared<FExoWorldGenerator>();
			Generator->Initialize(WorldSeed, Chunks->GetGenerator().GetChunkCells(), Chunks->GetGenerator().GetVoxelSizeCm());
			ChunkExtentCm = FMath::Max(100.0f, Chunks->GetGenerator().GetChunkCells() * Chunks->GetGenerator().GetVoxelSizeCm());
			ResetWorldState();
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: world seed %u (epoch %d, chunkExtent %.0f cm)."), Seed, Epoch, ChunkExtentCm);
		}

		// Camera view (local player controller), fallback: chunk stream focus.
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		bool bHasView = false;
		if (APlayerController* PC = World.GetFirstPlayerController())
		{
			PC->GetPlayerViewPoint(ViewLoc, ViewRot);
			bHasView = FMath::IsFinite(ViewLoc.X) && FMath::IsFinite(ViewLoc.Y) && FMath::IsFinite(ViewLoc.Z);
		}
		if (!bHasView)
		{
			ViewLoc = Chunks->GetStreamFocusCm() + FVector(0.0, 0.0, 200.0);
		}

		// Effective parameters (quality preset scales the distances).
		const float QScale = FarQualityScale(&World);
		const float DistCm = FMath::Clamp(ExoFarCvars::CVarDistance.GetValueOnGameThread() * QScale, 60000.0f, 700000.0f);
		const float Lod0Cm = FMath::Clamp(ExoFarCvars::CVarLod0Radius.GetValueOnGameThread() * QScale, 20000.0f, DistCm);
		const float Lod1Cm = FMath::Clamp(ExoFarCvars::CVarLod1Radius.GetValueOnGameThread() * QScale, Lod0Cm, DistCm);
		const float RebuildDistCm = FMath::Clamp(ExoFarCvars::CVarRebuildCm.GetValueOnGameThread(), 400.0f, 12000.0f);
		const float ZBiasCm = FMath::Clamp(ExoFarCvars::CVarZBias.GetValueOnGameThread(), -400.0f, 400.0f);
		const float WaterRadiusCm = FMath::Max(0.0f, ExoFarCvars::CVarWaterRadius.GetValueOnGameThread());
		const float RimHeightCm = FMath::Clamp(ExoFarCvars::CVarRimHeight.GetValueOnGameThread(), 0.0f, 30000.0f);
		const float RimStartFrac = FMath::Clamp(ExoFarCvars::CVarRimStart.GetValueOnGameThread(), 0.30f, 0.95f);
		const int32 MaxWorkers = FMath::Clamp(ExoFarCvars::CVarWorkers.GetValueOnGameThread(), 1, 4);
		const float BuildInterval = FMath::Clamp(ExoFarCvars::CVarBuildInterval.GetValueOnGameThread(), 0.0f, 2.0f);

		EffDistanceCm = DistCm;
		EffLod0Cm = Lod0Cm;
		EffLod1Cm = Lod1Cm;
		EffZBiasCm = ZBiasCm;
		EffWaterRadiusCm = WaterRadiusCm;
		EffRimHeightCm = RimHeightCm;
		EffRimStartFrac = RimStartFrac;
		EffQScale = QScale;

		if (!bAppliedConfig || DistCm != AppliedDistanceCm || Lod0Cm != AppliedLod0Cm || Lod1Cm != AppliedLod1Cm || WaterRadiusCm != AppliedWaterRadiusCm)
		{
			bAppliedConfig = true;
			AppliedDistanceCm = DistCm;
			AppliedLod0Cm = Lod0Cm;
			AppliedLod1Cm = Lod1Cm;
			AppliedWaterRadiusCm = WaterRadiusCm;
			bWantedDirty = true;
			bRingDirty = true;
			DirtyReason = TEXT("params");
			bLoggedSteady = false;
		}

		// Actor + material (lazy).
		if (!Sub.FarActor)
		{
			FActorSpawnParameters SpawnParams;
			SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			SpawnParams.ObjectFlags |= RF_Transient;
			Sub.FarActor = World.SpawnActor<AExoFarTerrainActor>(AExoFarTerrainActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
		}
		if (!Sub.FarMaterial && !Sub.FarMID)
		{
			Sub.FarMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Far/M_FarTerrain.M_FarTerrain"), nullptr, LOAD_NoWarn | LOAD_Quiet);
			if (!Sub.FarMaterial)
			{
				Sub.FarMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"), nullptr, LOAD_NoWarn | LOAD_Quiet);
				UE_LOG(LogExoRender, Warning, TEXT("ExoFarTerrain: /Game/Far/M_FarTerrain not found; using the engine default material (far terrain will render without vertex colours)."));
			}
			if (Sub.FarMaterial)
			{
				Sub.FarMID = UMaterialInstanceDynamic::Create(Sub.FarMaterial, &Sub);
			}
		}
		if (!Sub.FarActor)
		{
			return;
		}
		if (Sub.FarMID)
		{
			Sub.FarMID->SetScalarParameterValue(TEXT("Haze"), FMath::Clamp(ExoFarCvars::CVarHaze.GetValueOnGameThread(), 0.0f, 1.0f));
			Sub.FarMID->SetScalarParameterValue(TEXT("HazeStart"), FMath::Max(0.0f, ExoFarCvars::CVarHazeStart.GetValueOnGameThread()));
			Sub.FarMID->SetScalarParameterValue(TEXT("HazeEnd"), FMath::Max(1000.0f, ExoFarCvars::CVarHazeEnd.GetValueOnGameThread()));
		}

		if (!bActive)
		{
			bActive = true;
			Sub.FarActor->SetActorHiddenInGame(false);
			bRingDirty = true;
			bLoggedSteady = false;
			DirtyReason = TEXT("activate");
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: active (seed %u, radius %.0f m, lod0 %.0f m, lod1 %.0f m, quality x%.2f, workers %d)."),
				Seed, EffDistanceCm * 0.01f, EffLod0Cm * 0.01f, EffLod1Cm * 0.01f, QScale, MaxWorkers);
		}
		Stats.bActive = true;
		Stats.Seed = Seed;

		// Ring recentre on camera drift.
		if (!bHasRing)
		{
			RingX = static_cast<float>(ViewLoc.X);
			RingY = static_cast<float>(ViewLoc.Y);
			bHasRing = true;
			bWantedDirty = true;
			bRingDirty = true;
			DirtyReason = TEXT("recenter");
		}
		else
		{
			const float Dx = static_cast<float>(ViewLoc.X) - RingX;
			const float Dy = static_cast<float>(ViewLoc.Y) - RingY;
			if (Dx * Dx + Dy * Dy > RebuildDistCm * RebuildDistCm)
			{
				RingX = static_cast<float>(ViewLoc.X);
				RingY = static_cast<float>(ViewLoc.Y);
				bWantedDirty = true;
				bRingDirty = true;
				DirtyReason = TEXT("move");
				bLoggedSteady = false;
			}
		}

		// Full cache drop request (ExoFarRebuild / seed change).
		if (bForceFullRebuild)
		{
			bForceFullRebuild = false;
			CancelInFlight();
			Cache.Reset();
			ReadySignature = 0;
			LastReadyPollSeconds = -1.0;
			bWantedDirty = true;
			bRingDirty = true;
			DirtyReason = TEXT("rebuild");
			bLoggedSteady = false;
		}

		// Ready chunk footprint (hole) poll — throttled to 5 Hz.
		if (PollReadyChunks(*Chunks, Now))
		{
			bRingDirty = true;
			if (DirtyReason.IsEmpty())
			{
				DirtyReason = TEXT("chunks");
			}
			bLoggedSteady = false;
		}

		if (bWantedDirty)
		{
			RebuildWantedList();
		}

		// Poll finished bakes.
		for (int32 I = InFlight.Num() - 1; I >= 0; --I)
		{
			FAsyncTask<FFarTileBakeTask>& Task = *InFlight[I];
			if (!Task.IsDone())
			{
				continue;
			}
			FFarTileBakeTask& Job = Task.GetTask();
			const FFarBakeSpec JobSpec = Job.Spec;
			TSharedPtr<FFarTile> Result = MoveTemp(Job.Result);
			InFlight.RemoveAtSwap(I);
			InFlightKeys.Remove(FarPackCoord(JobSpec.TX, JobSpec.TY));

			if (JobSpec.Epoch == Epoch && JobSpec.Seed == Seed && Result.IsValid() && Result->Positions.Num() > 0)
			{
				Result->LastUsedSerial = ++UseSerial;
				Cache.Add(FarPackCoord(JobSpec.TX, JobSpec.TY), Result);
				++Stats.Bakes;
				TotalBakeMs += Result->BakeMs;
				Stats.LastBakeMs = Result->BakeMs;
				Stats.MaxBakeMs = FMath::Max(Stats.MaxBakeMs, Result->BakeMs);
				Stats.AvgBakeMs = TotalBakeMs / static_cast<double>(FMath::Max(Stats.Bakes, 1));
				Stats.LastJobLod = Result->LOD;
				Stats.LastJobMs = static_cast<float>(Result->BakeMs);
				const int32 JobSeg = GFarLods[Result->LOD].Segments + 1;
				Stats.LastJobSamples = JobSeg * JobSeg;
				bTilesDirty = true;
			}
			else if (JobSpec.Epoch == Epoch)
			{
				++Stats.BakeFailures;
			}
		}

		// Ensure wanted tiles exist / are queued (nearest first; at most MaxWorkers in flight).
		int32 Pending = 0;
		for (const FWantedTile& W : Wanted)
		{
			TSharedPtr<FFarTile>* Found = Cache.Find(W.Key);
			if (Found)
			{
				if (Found->IsValid() && (*Found)->LOD == W.LOD && (*Found)->Seed == Seed)
				{
					(*Found)->LastUsedSerial = ++UseSerial;
					continue;
				}
				// Baked for another LOD / seed: drop and rebake at the wanted LOD.
				Cache.Remove(W.Key);
			}
			++Pending;
			if (InFlightKeys.Contains(W.Key))
			{
				continue;
			}
			if (InFlight.Num() >= MaxWorkers)
			{
				continue;
			}
			FFarBakeSpec Spec;
			Spec.TX = W.TX;
			Spec.TY = W.TY;
			Spec.LOD = W.LOD;
			Spec.Seed = Seed;
			Spec.Epoch = Epoch;
			Spec.bWater = EffWaterRadiusCm > 0.0f && W.MinDistCm <= EffWaterRadiusCm;
			TUniquePtr<FAsyncTask<FFarTileBakeTask>> NewTask = MakeUnique<FAsyncTask<FFarTileBakeTask>>(Spec, Generator);
			NewTask->StartBackgroundTask();
			InFlight.Add(MoveTemp(NewTask));
			InFlightKeys.Add(W.Key);
		}
		PendingCount = Pending;

		// Rebuild the merged mesh when the ring moved / chunks changed, or (throttled) when tiles arrived.
		bool bDoBuild = false;
		if (bRingDirty)
		{
			bDoBuild = true;
		}
		else if (bTilesDirty && (LastBuildSeconds < 0.0 || Now - LastBuildSeconds >= static_cast<double>(BuildInterval)))
		{
			bDoBuild = true;
			DirtyReason = TEXT("tiles");
			bLoggedSteady = false;
		}
		if (bDoBuild)
		{
			RebuildRingMesh(Sub, Chunks, Now);
		}

		// LRU trim (only when over budget; keeps a moving player's recent tiles cached).
		if (Cache.Num() > FarMaxCachedTiles)
		{
			TArray<TPair<uint64, uint64>> Candidates;
			Candidates.Reserve(Cache.Num());
			for (const TPair<uint64, TSharedPtr<FFarTile>>& Pair : Cache)
			{
				if (!WantedKeys.Contains(Pair.Key) && Pair.Value.IsValid())
				{
					Candidates.Emplace(Pair.Value->LastUsedSerial, Pair.Key);
				}
			}
			Candidates.Sort([](const TPair<uint64, uint64>& A, const TPair<uint64, uint64>& B) { return A.Key < B.Key; });
			int32 RemoveCount = Cache.Num() - FarMaxCachedTiles;
			for (int32 I = 0; I < Candidates.Num() && RemoveCount > 0; ++I, --RemoveCount)
			{
				Cache.Remove(Candidates[I].Value);
			}
		}

		// Stats.
		Stats.CachedTiles = Cache.Num();
		Stats.WantedTiles = Wanted.Num();
		Stats.PendingTiles = PendingCount;
		Stats.ActiveBakes = InFlight.Num();
		Stats.DistanceCm = EffDistanceCm;
		Stats.Lod0RadiusCm = EffLod0Cm;
		Stats.Lod1RadiusCm = EffLod1Cm;
		Stats.ReadyChunks = ReadyChunks.Num();

		// Steady-state log: once per settled ring (all wanted tiles present and uploaded); throttled so
		// chunk-by-chunk streaming around a fresh teleport does not spam one line per rebuild.
		if (!bLoggedSteady && Stats.Builds > 0 && Pending == 0 && InFlight.Num() == 0 && Stats.VisibleTiles == Wanted.Num() && !bRingDirty && !bTilesDirty
			&& Now - LastLogSeconds >= 1.5)
		{
			bLoggedSteady = true;
			LastLogSeconds = Now;
			LogStats(TEXT("steady"));
		}
	}

	void Deactivate(UExoFarTerrainSubsystem& Sub)
	{
		if (Sub.FarActor)
		{
			Sub.FarActor->ClearFarMesh();
			Sub.FarActor->SetActorHiddenInGame(true);
		}
		if (bActive)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: inactive (tiles=%d cached, %d in flight kept)."), Cache.Num(), InFlight.Num());
		}
		bActive = false;
		bHasRing = false;
		bRingDirty = true;
		bTilesDirty = false;
		bWantedDirty = true;
		bLoggedSteady = false;
		Stats.bActive = false;
		Stats.VisibleTiles = 0;
		Stats.Triangles = 0;
		Stats.Vertices = 0;
		Stats.WaterQuads = 0;
		DirtyReason = TEXT("activate");
	}

	// -------------------------------------------------------------------- built-in QA sequence
	void BuildQASteps(const FString& Mode, float HeroYaw, float HeroPitch)
	{
		QASteps.Reset();
		QAStepIndex = 0;
		QAPhase = 0;
		QANextTime = 0.0;
		bQASteadyWait = false;
		bQAWalking = false;

		auto AddWait = [this](float Seconds) { FQAStep S; S.Kind = FQAStep::EKind::Wait; S.A = Seconds; QASteps.Add(MoveTemp(S)); };
		auto AddWaitSteady = [this](float Timeout) { FQAStep S; S.Kind = FQAStep::EKind::WaitSteady; S.A = Timeout; QASteps.Add(MoveTemp(S)); };
		auto AddShot = [this](const FString& Name, float Yaw, float Pitch) { FQAStep S; S.Kind = FQAStep::EKind::Shot; S.Str = Name; S.A = Yaw; S.B = Pitch; QASteps.Add(MoveTemp(S)); };
		auto AddExec = [this](const FString& Cmd, float Settle) { FQAStep S; S.Kind = FQAStep::EKind::Exec; S.Str = Cmd; S.A = Settle; QASteps.Add(MoveTemp(S)); };
		auto AddInfo = [this](const FString& Tag) { FQAStep S; S.Kind = FQAStep::EKind::Info; S.Str = Tag; QASteps.Add(MoveTemp(S)); };
		auto AddHighPoint = [this](float RadiusM, float Yaw) { FQAStep S; S.Kind = FQAStep::EKind::HighPoint; S.A = RadiusM; S.B = Yaw; QASteps.Add(MoveTemp(S)); };
		auto AddWalk = [this](float Seconds, float SpeedCmS, float Yaw) { FQAStep S; S.Kind = FQAStep::EKind::Walk; S.A = Seconds; S.B = SpeedCmS; S.C = Yaw; QASteps.Add(MoveTemp(S)); };
		auto AddWaterPoint = [this](float RadiusM, float Yaw) { FQAStep S; S.Kind = FQAStep::EKind::WaterPoint; S.A = RadiusM; S.B = Yaw; QASteps.Add(MoveTemp(S)); };

		if (Mode == TEXT("water"))
		{
			// Optional far water (explicit opt-in cvar): locate a lake/river near the spawn, stand on dry
			// ground 80-360 m west of it, then enable hydrology sampling for far tiles within 800 m and
			// look across the water. WaterRadius stays modest so the shared 96-tile hydrology LRU is not thrashed.
			AddWaitSteady(60.0f);
			AddWait(2.0f);
			AddInfo(TEXT("spawn"));
			AddWaterPoint(1600.0f, 90.0f);
			AddWait(3.0f);
			AddWaitSteady(60.0f);
			AddExec(TEXT("Exo.FarTerrain.WaterRadius 80000"), 0.3f);
			AddExec(TEXT("ExoFarRebuild"), 0.5f);
			AddWaitSteady(240.0f);
			AddWait(0.5f);
			AddInfo(TEXT("water_view"));
			AddShot(TEXT("stage55_far_water_on.png"), -1000.0f, -16.0f);
			AddExec(TEXT("Exo.FarTerrain 0"), 0.9f);
			AddShot(TEXT("stage55_far_water_off.png"), -1000.0f, -16.0f);
			AddExec(TEXT("Exo.FarTerrain 1"), 0.9f);
			AddShot(TEXT("stage55_far_water_on2.png"), -1000.0f, -9.0f);
			AddExec(TEXT("Exo.FarTerrain.WaterRadius 0"), 0.3f);
			AddExec(TEXT("ExoFarRebuild"), 0.3f);
			AddInfo(TEXT("done"));
			return;
		}

		if (Mode == TEXT("spawn"))
		{
			AddWaitSteady(60.0f);
			AddWait(2.0f);
			AddInfo(TEXT("spawn"));
			AddShot(TEXT("stage55_far_spawn_000.png"), 0.0f, -6.0f);
			AddShot(TEXT("stage55_far_spawn_090.png"), 90.0f, -6.0f);
			AddShot(TEXT("stage55_far_spawn_180.png"), 180.0f, -6.0f);
			AddShot(TEXT("stage55_far_spawn_270.png"), 270.0f, -6.0f);
			AddInfo(TEXT("perf_spawn_on_1")); AddWait(9.6f);
			AddExec(TEXT("Exo.FarTerrain 0"), 0.7f); AddInfo(TEXT("perf_spawn_off")); AddWait(9.6f);
			AddExec(TEXT("Exo.FarTerrain 1"), 0.7f); AddInfo(TEXT("perf_spawn_on_2")); AddWait(9.6f);
			AddInfo(TEXT("done"));
		}
		else
		{
			// full: high-vantage panorama, hero + A/B, view2, perf on/off/on, simulated sprint.
			AddWaitSteady(60.0f);
			AddWait(2.0f);
			AddInfo(TEXT("spawn"));
			AddHighPoint(1800.0f, HeroYaw);
			AddWait(4.5f);
			AddWaitSteady(40.0f);
			AddWait(1.0f);
			AddInfo(TEXT("hill"));
			AddShot(TEXT("stage55_far_hill_000.png"), 0.0f, -10.0f);
			AddShot(TEXT("stage55_far_hill_090.png"), 90.0f, -10.0f);
			AddShot(TEXT("stage55_far_hill_180.png"), 180.0f, -10.0f);
			AddShot(TEXT("stage55_far_hill_270.png"), 270.0f, -10.0f);
			AddShot(TEXT("stage55_far_terrain_high_vantage.png"), 270.0f, -12.0f);
			{
				// Hero shot + A/B (far off) + second view.
				AddShot(TEXT("stage55_far_terrain_horizon.png"), HeroYaw, HeroPitch);
				AddInfo(TEXT("hill_on"));
				AddExec(TEXT("Exo.FarTerrain 0"), 0.9f);
				AddInfo(TEXT("hill_off"));
				AddShot(TEXT("stage55_far_terrain_A_off.png"), HeroYaw, HeroPitch);
				AddExec(TEXT("Exo.FarTerrain 1"), 0.9f);
				AddInfo(TEXT("hill_on_again"));
				AddShot(TEXT("stage55_far_terrain_on_again.png"), HeroYaw, HeroPitch);
				AddShot(TEXT("stage55_far_terrain_view2.png"), HeroYaw + 115.0f, HeroPitch - 3.0f);

				// Perf A/B on the hill: 3 x ~9.5 s ExoPerf windows (rows every 3 s).
				AddInfo(TEXT("perf_hill_on_1")); AddWait(9.6f);
				AddExec(TEXT("Exo.FarTerrain 0"), 0.7f); AddInfo(TEXT("perf_hill_off")); AddWait(9.6f);
				AddExec(TEXT("Exo.FarTerrain 1"), 0.7f); AddInfo(TEXT("perf_hill_on_2")); AddWait(9.6f);

				// Movement test: 8 s at 800 cm/s (sprint) in the hero direction; the far ring recentres and rebakes.
				AddExec(TEXT("ExoFarInfo"), 0.35f);
				AddWalk(8.0f, 800.0f, HeroYaw);
				AddWaitSteady(30.0f);
				AddInfo(TEXT("after_walk"));
				AddShot(TEXT("stage55_far_terrain_after_sprint.png"), HeroYaw, HeroPitch);
				AddWait(6.5f);
				AddInfo(TEXT("after_walk_perf"));
				AddInfo(TEXT("done"));
			}
		}
	}

	bool IsSteady() const
	{
		return Stats.Builds > 0 && Wanted.Num() > 0 && PendingCount == 0 && InFlight.Num() == 0
			&& Stats.VisibleTiles == Wanted.Num() && !bRingDirty && !bTilesDirty;
	}

	void TickQA(UExoFarTerrainSubsystem& Sub, UWorld& World, double Now)
	{
		if (!bQAActive || QAStepIndex >= QASteps.Num())
		{
			return;
		}
		APlayerController* PC = World.GetFirstPlayerController();
		const FQAStep& S = QASteps[QAStepIndex];

		if (S.Kind == FQAStep::EKind::WaitSteady)
		{
			if (!bQASteadyWait)
			{
				bQASteadyWait = true;
				QASteadyDeadline = Now + static_cast<double>(S.A);
				UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: wait steady (timeout %.0fs) inflight=%d pending=%d tiles=%d/%d ringDirty=%d tilesDirty=%d"),
					S.A, InFlight.Num(), PendingCount, Stats.VisibleTiles, Wanted.Num(), bRingDirty ? 1 : 0, bTilesDirty ? 1 : 0);
			}
			if (IsSteady() || Now >= QASteadyDeadline)
			{
				bQASteadyWait = false;
				UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: steady reached=%d (timeout=%d) tiles=%d/%d"),
					IsSteady() ? 1 : 0, Now >= QASteadyDeadline ? 1 : 0, Stats.VisibleTiles, Wanted.Num());
				++QAStepIndex;
				QANextTime = Now;
			}
			return;
		}

		if (S.Kind == FQAStep::EKind::Walk)
		{
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			if (!Pawn)
			{
				++QAStepIndex;
				QANextTime = Now;
				return;
			}
			if (!bQAWalking)
			{
				bQAWalking = true;
				QAWalkStart = Now;
				QAWalkLast = Now;
				QAWalkUntil = Now + static_cast<double>(S.A);
				QAWalkSpeed = S.B;
				QAWalkDist = 0.0f;
				const float YawRad = FMath::DegreesToRadians(S.C);
				QAWalkDir = FVector2D(FMath::Cos(YawRad), FMath::Sin(YawRad));
				UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: walk start %.1fs at %.0f cm/s yaw %.0f"), S.A, S.B, S.C);
			}
			const double Dt = FMath::Clamp(Now - QAWalkLast, 0.0, 0.25);
			QAWalkLast = Now;
			const float Step = QAWalkSpeed * static_cast<float>(Dt);
			const FVector Loc = Pawn->GetActorLocation();
			const float NX = static_cast<float>(Loc.X) + static_cast<float>(QAWalkDir.X) * Step;
			const float NY = static_cast<float>(Loc.Y) + static_cast<float>(QAWalkDir.Y) * Step;
			// Teleport-walk ignores collision: stay at least 2.2 m above the column surface and never
			// descend below the current altitude, so the camera cannot end up inside a cliff or cave.
			const float GroundZ = (Generator.IsValid() ? Generator->GetHeightCm(NX, NY) : static_cast<float>(Loc.Z)) + 220.0f;
			const float GZ = FMath::Max(GroundZ, static_cast<float>(Loc.Z));
			Pawn->SetActorLocation(FVector(NX, NY, GZ), false, nullptr, ETeleportType::TeleportPhysics);
			QAWalkDist += Step;
			if (Now >= QAWalkUntil)
			{
				bQAWalking = false;
				UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: walk end dist=%.0f cm in %.1fs"), QAWalkDist, static_cast<float>(Now - QAWalkStart));
				++QAStepIndex;
				QANextTime = Now;
			}
			return;
		}

		if (Now < QANextTime)
		{
			return;
		}

		switch (S.Kind)
		{
		case FQAStep::EKind::Wait:
			QANextTime = Now + static_cast<double>(S.A);
			++QAStepIndex;
			break;

		case FQAStep::EKind::Shot:
			if (QAPhase == 0)
			{
				if (PC)
				{
					const float AimYaw = S.A <= -999.0f ? QALookYaw : S.A;
					PC->SetControlRotation(FRotator(FMath::Clamp(S.B, -85.0f, 85.0f), AimYaw, 0.0f));
				}
				QAPhase = 1;
				QANextTime = Now + 0.8;   // let the view settle before the capture
			}
			else
			{
				const FString Path = QADir / S.Str;
				FScreenshotRequest::RequestScreenshot(Path, /*bShowUI*/ false, /*bAddFilenameSuffix*/ false);
				UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: shot '%s' yaw=%.1f pitch=%.1f"), *Path, S.A <= -999.0f ? QALookYaw : S.A, S.B);
				QAPhase = 0;
				QANextTime = Now + 1.6;
				++QAStepIndex;
			}
			break;

		case FQAStep::EKind::Exec:
			if (GEngine)
			{
				GEngine->Exec(&World, *S.Str);
			}
			UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: exec '%s'"), *S.Str);
			QANextTime = Now + (S.A > 0.0f ? static_cast<double>(S.A) : 0.6);
			++QAStepIndex;
			break;

		case FQAStep::EKind::Info:
			LogStats(*S.Str);
			QANextTime = Now + 0.35;
			++QAStepIndex;
			break;

		case FQAStep::EKind::HighPoint:
			{
				FVector Loc = FVector::ZeroVector;
				float ReliefCm = 0.0f;
				if (Sub.FindHighVantagePoint(S.A * 100.0f, Loc, ReliefCm))
				{
					UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: highpoint x=%.0f y=%.0f z=%.0f relief=%.0f (radius %.0f m)"), Loc.X, Loc.Y, Loc.Z, ReliefCm, S.A);
					if (AExoPlayerController* ExoPC = Cast<AExoPlayerController>(PC))
					{
						ExoPC->ExoTeleport(Loc.X, Loc.Y);
						PC->SetControlRotation(FRotator(-12.0f, S.B, 0.0f));
					}
				}
				else
				{
					UE_LOG(LogExoRender, Warning, TEXT("ExoFarQA: highpoint scan failed"));
				}
				QANextTime = Now + 0.4;
				++QAStepIndex;
			}
			break;

		case FQAStep::EKind::WaterPoint:
			{
				FVector WaterLoc = FVector::ZeroVector;
				float SurfaceZ = 0.0f;
				int32 WaterType = 0;
				if (Sub.FindWaterBody(S.A * 100.0f, WaterLoc, SurfaceZ, WaterType))
				{
					// Vantage: the highest point on rings 150-450 m around the water, looking across it.
					FVector Vantage(WaterLoc.X - 20000.0f, WaterLoc.Y, SurfaceZ);
					float BestH = -1.0e9f;
					if (Generator.IsValid())
					{
						for (int32 Dir = 0; Dir < 16; ++Dir)
						{
							const float Ang = static_cast<float>(Dir) * (2.0f * PI / 16.0f);
							for (int32 Ring = 0; Ring < 3; ++Ring)
							{
								const float Rad = 15000.0f + 15000.0f * static_cast<float>(Ring);
								const float TX = static_cast<float>(WaterLoc.X) + FMath::Cos(Ang) * Rad;
								const float TY = static_cast<float>(WaterLoc.Y) + FMath::Sin(Ang) * Rad;
								const float TH = Generator->GetHeightCm(TX, TY);
								if (TH > BestH)
								{
									BestH = TH;
									Vantage = FVector(TX, TY, TH);
								}
							}
						}
					}
					// Look from the vantage toward the water cell.
					const float LookYaw = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(WaterLoc.Y - Vantage.Y), static_cast<float>(WaterLoc.X - Vantage.X)));
					QALookYaw = LookYaw;
					UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: waterpoint water=(%.0f,%.0f,%.0f) type=%d vantage=(%.0f,%.0f,%.0f) yaw=%.0f"),
						WaterLoc.X, WaterLoc.Y, SurfaceZ, WaterType, Vantage.X, Vantage.Y, Vantage.Z, LookYaw);
					if (AExoPlayerController* ExoPC = Cast<AExoPlayerController>(PC))
					{
						ExoPC->ExoTeleport(Vantage.X, Vantage.Y);
						PC->SetControlRotation(FRotator(-14.0f, LookYaw, 0.0f));
					}
				}
				else
				{
					UE_LOG(LogExoRender, Warning, TEXT("ExoFarQA: no water body found within %.0f m"), S.A);
				}
				QANextTime = Now + 0.4;
				++QAStepIndex;
			}
			break;

		default:
			++QAStepIndex;
			break;
		}
	}

	void LogStats(const TCHAR* Reason) const
	{
		if (Stats.bActive)
		{
			UE_LOG(LogExoRender, Log,
				TEXT("ExoFarTerrain: tiles=%d/%d visible=%d cached=%d tris=%d verts=%d water=%d bakeMs(last=%.2f avg=%.2f max=%.2f) buildMs(last=%.2f avg=%.2f max=%.2f) tickMs(last=%.3f avg=%.3f max=%.3f) pending=%d active=%d bakes=%d failures=%d dist=%.0fm seed=%u (%s)"),
				Stats.VisibleTiles, Stats.WantedTiles, Stats.VisibleTiles, Stats.CachedTiles, Stats.Triangles, Stats.Vertices, Stats.WaterQuads,
				Stats.LastBakeMs, Stats.AvgBakeMs, Stats.MaxBakeMs,
				Stats.LastBuildMs, Stats.Builds > 0 ? TotalBuildMs / static_cast<double>(Stats.Builds) : 0.0, Stats.MaxBuildMs,
				Stats.LastTickMs, Stats.AvgTickMs, Stats.MaxTickMs,
				Stats.PendingTiles, Stats.ActiveBakes, Stats.Bakes, Stats.BakeFailures, Stats.DistanceCm * 0.01f, Stats.Seed, Reason ? Reason : TEXT(""));
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: inactive (tiles=0 tris=0 cached=%d pending=%d seed=%u) (%s)"),
				Stats.CachedTiles, Stats.PendingTiles, Stats.Seed, Reason ? Reason : TEXT(""));
		}
	}
};

bool UExoFarTerrainSubsystem::FindWaterBody(float RadiusCm, FVector& OutLocationCm, float& OutSurfaceZcm, int32& OutWaterType) const
{
	if (Impl == nullptr || !Impl->Generator.IsValid() || Impl->Seed == 0)
	{
		return false;
	}
	const FExoWorldGenerator& World = *Impl->Generator;
	const float CenterX = Impl->bHasRing ? Impl->RingX : 0.0f;
	const float CenterY = Impl->bHasRing ? Impl->RingY : 0.0f;
	const float Radius = FMath::Clamp(RadiusCm, 30000.0f, 400000.0f);
	const float Step = FMath::Clamp(Radius / 18.0f, 8000.0f, 18000.0f);
	const int32 Count = FMath::CeilToInt(Radius / Step);

	// Collect the lowest basins; probe hydrology at the lowest few (each first probe in a 256 m hydro tile
	// builds that tile: tens of ms - keep the probe count small).
	struct FCandidate { float H; float X; float Y; };
	TArray<FCandidate> Low;
	Low.Reserve(64);
	for (int32 Gy = -Count; Gy <= Count; ++Gy)
	{
		for (int32 Gx = -Count; Gx <= Count; ++Gx)
		{
			const float X = CenterX + static_cast<float>(Gx) * Step;
			const float Y = CenterY + static_cast<float>(Gy) * Step;
			if (X * X + Y * Y > Radius * Radius)
			{
				continue;
			}
			Low.Add({ World.GetHeightCm(X, Y), X, Y });
		}
	}
	Low.Sort([](const FCandidate& A, const FCandidate& B) { return A.H < B.H; });
	const int32 MaxProbes = FMath::Min(Low.Num(), 6);
	bool bHaveFallback = false;
	FVector FallbackLoc = FVector::ZeroVector;
	float FallbackSurfaceZ = 0.0f;
	int32 FallbackType = 0;
	for (int32 I = 0; I < MaxProbes; ++I)
	{
		const FCandidate& C = Low[I];
		// Probe the candidate's hydrology tile (the first probe in a 256 m tile builds it: tens of ms).
		const FExoHydroSample S = ExoHydrology::SampleColumn(Impl->Seed, C.X, C.Y);
		if (S.Type != EExoWaterBody::None && S.Type != EExoWaterBody::Underground && S.SurfaceZcm > S.BedZcm + 1.0f && FMath::IsFinite(S.SurfaceZcm))
		{
			if (S.Type == EExoWaterBody::Lake)
			{
				// Lakes make the best far-water showcase: flat, wide, glossy.
				OutLocationCm = FVector(C.X, C.Y, S.SurfaceZcm);
				OutSurfaceZcm = S.SurfaceZcm;
				OutWaterType = static_cast<int32>(S.Type);
				return true;
			}
			if (!bHaveFallback)
			{
				bHaveFallback = true;
				FallbackLoc = FVector(C.X, C.Y, S.SurfaceZcm);
				FallbackSurfaceZ = S.SurfaceZcm;
				FallbackType = static_cast<int32>(S.Type);
			}
		}
	}
	if (bHaveFallback)
	{
		OutLocationCm = FallbackLoc;
		OutSurfaceZcm = FallbackSurfaceZ;
		OutWaterType = FallbackType;
		return true;
	}
	return false;
}

// ============================================================================
// UExoFarTerrainSubsystem
// ============================================================================

// Defined here (where FExoFarTerrainImpl is complete) so the generated constructor/destructor never
// instantiate TUniquePtr<FExoFarTerrainImpl> with an incomplete type.
UExoFarTerrainSubsystem::UExoFarTerrainSubsystem() = default;

UExoFarTerrainSubsystem::~UExoFarTerrainSubsystem()
{
	// Deinitialize() normally already released the implementation; this is a safety net.
	delete Impl;
	Impl = nullptr;
}

void UExoFarTerrainSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	delete Impl;
	Impl = new FExoFarTerrainImpl();

	// Built-in QA sequence (windowed QA): -ExoFarQA=<output dir> [-ExoFarQAMode=full|spawn|water] [-ExoFarQAYaw=deg] [-ExoFarQAPitch=deg]
	FString QADirOpt;
	if (FParse::Value(FCommandLine::Get(), TEXT("ExoFarQA="), QADirOpt) && !QADirOpt.IsEmpty())
	{
		FString Mode = TEXT("full");
		FParse::Value(FCommandLine::Get(), TEXT("ExoFarQAMode="), Mode);
		float HeroYaw = 90.0f;
		float HeroPitch = -10.0f;
		FParse::Value(FCommandLine::Get(), TEXT("ExoFarQAYaw="), HeroYaw);
		FParse::Value(FCommandLine::Get(), TEXT("ExoFarQAPitch="), HeroPitch);
		Impl->QADir = FPaths::IsRelative(QADirOpt) ? FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / QADirOpt) : QADirOpt;
		Impl->QADir.ReplaceInline(TEXT("\\"), TEXT("/"));
		while (Impl->QADir.EndsWith(TEXT("/")))
		{
			Impl->QADir.LeftChopInline(1);
		}
		IFileManager::Get().MakeDirectory(*Impl->QADir, true);
		Impl->BuildQASteps(Mode.ToLower(), HeroYaw, HeroPitch);
		Impl->bQAActive = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoFarQA: armed mode=%s dir=%s heroYaw=%.0f heroPitch=%.0f steps=%d"), *Mode, *Impl->QADir, HeroYaw, HeroPitch, Impl->QASteps.Num());
	}
}

void UExoFarTerrainSubsystem::Deinitialize()
{
	if (Impl)
	{
		// Bakes are small (sub-10 ms on a worker): wait for the few in-flight ones instead of leaking them.
		const double Start = FPlatformTime::Seconds();
		Impl->CancelInFlight();
		Impl->Cache.Reset();
		Impl->Wanted.Reset();
		Impl->WantedKeys.Reset();
		Impl->ReadyChunks.Reset();
		const double WaitMs = (FPlatformTime::Seconds() - Start) * 1000.0;
		if (WaitMs > 1.0)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: deinitialize waited %.2f ms for in-flight tile bakes."), WaitMs);
		}
		delete Impl;
		Impl = nullptr;
	}
	FarActor = nullptr;
	FarMID = nullptr;
	FarMaterial = nullptr;
	Super::Deinitialize();
}

bool UExoFarTerrainSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoFarTerrainSubsystem::IsTickable() const
{
	// Game/PIE worlds only; Tick() itself handles world-not-ready / dedicated-server / disabled states.
	const UWorld* World = GetWorld();
	return World != nullptr && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE) && Impl != nullptr;
}

TStatId UExoFarTerrainSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoFarTerrainSubsystem, STATGROUP_Tickables);
}

UExoFarTerrainSubsystem* UExoFarTerrainSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject)
	{
		return nullptr;
	}
	const UWorld* World = WorldContextObject->GetWorld();
	return World ? World->GetSubsystem<UExoFarTerrainSubsystem>() : nullptr;
}

void UExoFarTerrainSubsystem::Tick(float DeltaTime)
{
	const double TickStart = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	if (Impl != nullptr && World)
	{
		Impl->Tick(*this, *World);
		if (Impl->bQAActive)
		{
			Impl->TickQA(*this, *World, FPlatformTime::Seconds());
		}
	}
	if (Impl != nullptr)
	{
		const double TickMs = (FPlatformTime::Seconds() - TickStart) * 1000.0;
		FExoFarTerrainStats& S = Impl->Stats;
		S.LastTickMs = TickMs;
		S.AvgTickMs = S.AvgTickMs <= 0.0 ? TickMs : (S.AvgTickMs * 0.98 + TickMs * 0.02);
		S.MaxTickMs = FMath::Max(S.MaxTickMs, TickMs);
	}
}

FExoFarTerrainStats UExoFarTerrainSubsystem::GetFarStats() const
{
	return Impl != nullptr ? Impl->Stats : FExoFarTerrainStats();
}

void UExoFarTerrainSubsystem::LogFarStats(const TCHAR* Reason) const
{
	if (Impl != nullptr)
	{
		Impl->LogStats(Reason);
	}
}

void UExoFarTerrainSubsystem::RequestFarShot(const FString& AbsolutePath, float YawDeg, float PitchDeg, float SettleSeconds, bool bOverrideView)
{
	if (Impl == nullptr)
	{
		return;
	}
	if (bOverrideView)
	{
		if (UWorld* World = GetWorld())
		{
			if (APlayerController* PC = World->GetFirstPlayerController())
			{
				PC->SetControlRotation(FRotator(FMath::Clamp(PitchDeg, -85.0f, 85.0f), YawDeg, 0.0f));
			}
		}
	}
	FString Path = AbsolutePath;
	Path.ReplaceInline(TEXT("\\"), TEXT("/"));
	Impl->ShotPath = Path;
	Impl->ShotYaw = YawDeg;
	Impl->ShotPitch = PitchDeg;
	Impl->ShotTime = FPlatformTime::Seconds() + static_cast<double>(FMath::Clamp(SettleSeconds, 0.05f, 60.0f));
	UE_LOG(LogExoRender, Log, TEXT("ExoFarShot: armed '%s' yaw=%.1f pitch=%.1f settle=%.2fs."), *Path, YawDeg, PitchDeg, SettleSeconds);
}

void UExoFarTerrainSubsystem::RequestFullRebuild()
{
	if (Impl != nullptr)
	{
		Impl->bForceFullRebuild = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: full rebuild requested (cache cleared on next tick)."));
	}
}

bool UExoFarTerrainSubsystem::FindHighVantagePoint(float RadiusCm, FVector& OutLocationCm, float& OutReliefCm) const
{
	if (Impl == nullptr || !Impl->Generator.IsValid())
	{
		return false;
	}
	const FExoWorldGenerator& World = *Impl->Generator;
	float CenterX = 0.0f;
	float CenterY = 0.0f;
	if (Impl->bHasRing)
	{
		CenterX = Impl->RingX;
		CenterY = Impl->RingY;
	}
	const float Radius = FMath::Clamp(RadiusCm, 6000.0f, 400000.0f);
	const float Step = FMath::Clamp(Radius / 20.0f, 6000.0f, 15000.0f);
	const int32 Count = FMath::CeilToInt(Radius / Step);
	const float Probe = 12000.0f;   // 120 m ring for relative prominence
	float BestScore = -1.0e30f;
	float BestX = 0.0f;
	float BestY = 0.0f;
	float BestH = 0.0f;
	float BestRelief = 0.0f;
	for (int32 Gy = -Count; Gy <= Count; ++Gy)
	{
		for (int32 Gx = -Count; Gx <= Count; ++Gx)
		{
			const float X = CenterX + static_cast<float>(Gx) * Step;
			const float Y = CenterY + static_cast<float>(Gy) * Step;
			if (X * X + Y * Y > Radius * Radius)
			{
				continue;
			}
			const float H = World.GetHeightCm(X, Y);
			const float Ring = 0.25f * (World.GetHeightCm(X + Probe, Y) + World.GetHeightCm(X - Probe, Y)
				+ World.GetHeightCm(X, Y + Probe) + World.GetHeightCm(X, Y - Probe));
			const float Relief = H - Ring;
			const float Score = H + 1.6f * Relief;
			if (Score > BestScore)
			{
				BestScore = Score;
				BestX = X;
				BestY = Y;
				BestH = H;
				BestRelief = Relief;
			}
		}
	}
	if (BestScore < -1.0e29f)
	{
		return false;
	}
	// Refine: 3x3 local hill-climb with the scan step / 3.
	float RefineX = BestX;
	float RefineY = BestY;
	float RefineH = BestH;
	float RefineRelief = BestRelief;
	float RefineScore = BestScore;
	const float SubStep = Step / 3.0f;
	for (int32 Iter = 0; Iter < 3; ++Iter)
	{
		bool bMoved = false;
		for (int32 Dy = -1; Dy <= 1; ++Dy)
		{
			for (int32 Dx = -1; Dx <= 1; ++Dx)
			{
				if (Dx == 0 && Dy == 0)
				{
					continue;
				}
				const float X = RefineX + static_cast<float>(Dx) * SubStep;
				const float Y = RefineY + static_cast<float>(Dy) * SubStep;
				const float H = World.GetHeightCm(X, Y);
				const float Ring = 0.25f * (World.GetHeightCm(X + Probe, Y) + World.GetHeightCm(X - Probe, Y)
					+ World.GetHeightCm(X, Y + Probe) + World.GetHeightCm(X, Y - Probe));
				const float Relief = H - Ring;
				const float Score = H + 1.6f * Relief;
				if (Score > RefineScore)
				{
					RefineScore = Score;
					RefineX = X;
					RefineY = Y;
					RefineH = H;
					RefineRelief = Relief;
					bMoved = true;
				}
			}
		}
		if (!bMoved)
		{
			break;
		}
	}
	OutLocationCm = FVector(RefineX, RefineY, RefineH);
	OutReliefCm = RefineRelief;
	return true;
}

// ============================================================================
// Console commands
// ============================================================================
namespace
{
	UExoFarTerrainSubsystem* FarSubsystemFromWorld(UWorld* World)
	{
		return World ? World->GetSubsystem<UExoFarTerrainSubsystem>() : nullptr;
	}

	void HandleExoFarInfo(const TArray<FString>& Args, UWorld* World)
	{
		if (UExoFarTerrainSubsystem* Far = FarSubsystemFromWorld(World))
		{
			Far->LogFarStats(TEXT("ExoFarInfo"));
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarTerrain: subsystem not available in this world."));
		}
	}

	void HandleExoFarRebuild(const TArray<FString>& Args, UWorld* World)
	{
		if (UExoFarTerrainSubsystem* Far = FarSubsystemFromWorld(World))
		{
			Far->RequestFullRebuild();
		}
	}

	void HandleExoFarShot(const TArray<FString>& Args, UWorld* World)
	{
		UExoFarTerrainSubsystem* Far = FarSubsystemFromWorld(World);
		if (!Far || Args.Num() < 1)
		{
			UE_LOG(LogExoRender, Warning, TEXT("ExoFarShot: usage ExoFarShot <absolute .png path> [yaw] [pitch] [settleSeconds]"));
			return;
		}
		float Yaw = 0.0f;
		float Pitch = 0.0f;
		float Settle = 2.0f;
		bool bOverrideView = false;
		if (Args.Num() >= 3)
		{
			Yaw = FCString::Atof(*Args[1]);
			Pitch = FCString::Atof(*Args[2]);
			bOverrideView = true;
		}
		if (Args.Num() >= 4)
		{
			Settle = FMath::Clamp(FCString::Atof(*Args[3]), 0.05f, 60.0f);
		}
		Far->RequestFarShot(Args[0], Yaw, Pitch, Settle, bOverrideView);
	}

	void HandleExoFarHighPoint(const TArray<FString>& Args, UWorld* World)
	{
		UExoFarTerrainSubsystem* Far = FarSubsystemFromWorld(World);
		if (!Far)
		{
			return;
		}
		float RadiusM = 1500.0f;
		if (Args.Num() >= 1)
		{
			RadiusM = FMath::Clamp(FCString::Atof(*Args[0]), 60.0f, 4000.0f);
		}
		const double Start = FPlatformTime::Seconds();
		FVector Location = FVector::ZeroVector;
		float ReliefCm = 0.0f;
		if (Far->FindHighVantagePoint(RadiusM * 100.0f, Location, ReliefCm))
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarHighPoint: x=%.0f y=%.0f z=%.0f relief=%.0f radiusM=%.0f scanMs=%.2f"),
				Location.X, Location.Y, Location.Z, ReliefCm, RadiusM, (FPlatformTime::Seconds() - Start) * 1000.0);
		}
		else
		{
			UE_LOG(LogExoRender, Warning, TEXT("ExoFarHighPoint: far terrain generator not ready."));
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoFarInfoCmd(
		TEXT("ExoFarInfo"),
		TEXT("ExoFarInfo: log far-terrain stats (tiles, triangles, bakeMs, buildMs, tickMs)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoFarInfo));

	FAutoConsoleCommandWithWorldAndArgs GExoFarRebuildCmd(
		TEXT("ExoFarRebuild"),
		TEXT("ExoFarRebuild: drop all cached far-terrain tiles and rebuild the ring around the camera."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoFarRebuild));

	void HandleExoFarFindWater(const TArray<FString>& Args, UWorld* World)
	{
		UExoFarTerrainSubsystem* Far = FarSubsystemFromWorld(World);
		if (!Far)
		{
			return;
		}
		float RadiusM = 2000.0f;
		if (Args.Num() >= 1)
		{
			RadiusM = FMath::Clamp(FCString::Atof(*Args[0]), 300.0f, 4000.0f);
		}
		const double Start = FPlatformTime::Seconds();
		FVector Location = FVector::ZeroVector;
		float SurfaceZ = 0.0f;
		int32 Type = 0;
		if (Far->FindWaterBody(RadiusM * 100.0f, Location, SurfaceZ, Type))
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarFindWater: x=%.0f y=%.0f surfaceZ=%.0f type=%d radiusM=%.0f scanMs=%.1f"),
				Location.X, Location.Y, SurfaceZ, Type, RadiusM, (FPlatformTime::Seconds() - Start) * 1000.0);
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoFarFindWater: no water body found within %.0f m (scanMs=%.1f)."), RadiusM, (FPlatformTime::Seconds() - Start) * 1000.0);
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoFarFindWaterCmd(
		TEXT("ExoFarFindWater"),
		TEXT("ExoFarFindWater [radiusM=2000]: QA helper, logs the lowest hydrology water body near the camera (for far-water tests)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoFarFindWater));

	FAutoConsoleCommandWithWorldAndArgs GExoFarHighPointCmd(
		TEXT("ExoFarHighPoint"),
		TEXT("ExoFarHighPoint [radiusM=1500]: QA helper, logs the highest prominent terrain point near the camera (use with ExoTeleport)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoFarHighPoint));

	FAutoConsoleCommandWithWorldAndArgs GExoFarShotCmd(
		TEXT("ExoFarShot"),
		TEXT("ExoFarShot <absolutePath.png> [yaw] [pitch] [settleSeconds]: aim the local view and save a screenshot."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoFarShot));
}
