#include "Trees/ExoTreeGenerator.h"
#include "Trees/ExoTreeRegistry.h"

#include "Water/ExoHydrology.h"
#include "WorldGen/ExoWorldGenerator.h"

namespace
{
	enum : uint32
	{
		SaltJitterX = 0x414c4401u,
		SaltJitterY = 0x414c4402u,
		SaltRoll = 0x414c4403u,
		SaltVariant = 0x414c4404u,
		SaltScale = 0x414c4405u,
		SaltYaw = 0x414c4406u,
		SaltGrove = 0x414c4407u,
		SaltGroveFine = 0x414c4408u,
		SaltNoise = 0x414c4409u,
	};

	FORCEINLINE float TreeGenHash01(uint64 X)
	{
		return static_cast<float>(ExoTreeIds::Mix64(X) >> 40) * (1.0f / 16777216.0f);
	}

	FORCEINLINE uint64 TreeGenCellSeed(uint32 Seed, int32 CellX, int32 CellY, uint32 Salt)
	{
		uint64 H = static_cast<uint64>(Seed) * 0x9e3779b97f4a7c15ULL;
		H ^= (static_cast<uint64>(static_cast<uint32>(CellX)) << 32) | static_cast<uint64>(static_cast<uint32>(CellY));
		H = ExoTreeIds::Mix64(H ^ Salt);
		return H;
	}

	FORCEINLINE float TreeGenSmooth(float T)
	{
		return T * T * (3.0f - 2.0f * T);
	}

	FORCEINLINE float TreeGenClamp01(float V)
	{
		return FMath::Clamp(V, 0.0f, 1.0f);
	}

	FORCEINLINE float TreeGenSmoothStep(float E0, float E1, float X)
	{
		const float T = TreeGenClamp01((X - E0) / (E1 - E0));
		return T * T * (3.0f - 2.0f * T);
	}

	struct FTreeGenWeightedVariant
	{
		uint8 Variant;
		float Weight;
	};

	/** Weighted pick from a small table; Roll in [0,1). */
	uint8 TreeGenPickWeighted(const FTreeGenWeightedVariant* Items, int32 Num, float Roll)
	{
		float Total = 0.0f;
		for (int32 i = 0; i < Num; ++i)
		{
			Total += Items[i].Weight;
		}
		float Target = Roll * Total;
		for (int32 i = 0; i < Num; ++i)
		{
			Target -= Items[i].Weight;
			if (Target <= 0.0f)
			{
				return Items[i].Variant;
			}
		}
		return Items[Num - 1].Variant;
	}

	uint8 TreeGenSelectMatureVariant(float Roll, bool bRiparianGrove, bool bFieldBias)
	{
		// Forest_01..09 = indices 0..8, Field_01..05 = 9..13 (see ExoTreeRegistry.cpp table order).
		if (bRiparianGrove)
		{
			static const FTreeGenWeightedVariant Riparian[] = {
				{0, 10.0f}, {1, 11.0f}, {2, 12.0f}, {3, 12.0f}, {4, 12.0f}, {5, 11.0f}, {6, 9.0f}, {7, 10.0f}, {8, 13.0f}
			};
			return TreeGenPickWeighted(Riparian, UE_ARRAY_COUNT(Riparian), Roll);
		}
		if (bFieldBias)
		{
			if (Roll < 0.52f)
			{
				// Open-grown field alders on hillsides, favouring the smaller variants.
				static const FTreeGenWeightedVariant Field[] = {
					{9, 10.0f}, {10, 8.0f}, {11, 12.0f}, {12, 20.0f}, {13, 22.0f}
				};
				return TreeGenPickWeighted(Field, UE_ARRAY_COUNT(Field), Roll / 0.52f);
			}
			static const FTreeGenWeightedVariant HillForest[] = {
				{2, 8.0f}, {3, 14.0f}, {4, 16.0f}, {5, 18.0f}, {6, 16.0f}, {7, 14.0f}, {8, 14.0f}
			};
			return TreeGenPickWeighted(HillForest, UE_ARRAY_COUNT(HillForest), (Roll - 0.52f) / 0.48f);
		}
		static const FTreeGenWeightedVariant General[] = {
			{0, 6.0f}, {1, 7.0f}, {2, 9.0f}, {3, 11.0f}, {4, 11.0f}, {5, 11.0f}, {6, 9.0f}, {7, 9.0f}, {8, 9.0f},
			{9, 4.0f}, {10, 3.0f}, {11, 4.0f}, {12, 4.0f}, {13, 3.0f}
		};
		return TreeGenPickWeighted(General, UE_ARRAY_COUNT(General), Roll);
	}

	uint8 TreeGenSelectSaplingVariant(float Roll)
	{
		static const FTreeGenWeightedVariant Saplings[] = {
			{14, 13.0f}, {15, 13.0f}, {16, 13.0f}, {17, 13.0f}, {18, 13.0f}, {19, 35.0f}
		};
		return TreeGenPickWeighted(Saplings, UE_ARRAY_COUNT(Saplings), Roll);
	}
}

float FExoTreeGenerator::ValueNoise2D(uint32 Seed, uint32 Salt, float X, float Y)
{
	const int32 Ix = FMath::FloorToInt(X);
	const int32 Iy = FMath::FloorToInt(Y);
	const float Tx = TreeGenSmooth(X - static_cast<float>(Ix));
	const float Ty = TreeGenSmooth(Y - static_cast<float>(Iy));
	auto Node = [Seed, Salt](int32 Nx, int32 Ny) -> float
	{
		return TreeGenHash01(TreeGenCellSeed(Seed, Nx, Ny, Salt));
	};
	const float V00 = Node(Ix, Iy);
	const float V10 = Node(Ix + 1, Iy);
	const float V01 = Node(Ix, Iy + 1);
	const float V11 = Node(Ix + 1, Iy + 1);
	const float A = V00 + (V10 - V00) * Tx;
	const float B = V01 + (V11 - V01) * Tx;
	return A + (B - A) * Ty;
}

float FExoTreeGenerator::Fbm2D(uint32 Seed, uint32 Salt, float X, float Y, int32 Octaves)
{
	float Sum = 0.0f;
	float Amp = 0.5f;
	float Norm = 0.0f;
	float Freq = 1.0f;
	for (int32 i = 0; i < FMath::Max(Octaves, 1); ++i)
	{
		Sum += Amp * ValueNoise2D(Seed, Salt + static_cast<uint32>(i) * 977u, X * Freq, Y * Freq);
		Norm += Amp;
		Amp *= 0.5f;
		Freq *= 2.03f;
	}
	return Norm > 0.0f ? Sum / Norm : 0.5f;
}

bool FExoTreeGenerator::HasWaterAt(uint32 Seed, float XCm, float YCm)
{
	return ExoHydrology::SampleColumn(Seed, XCm, YCm).Type != EExoWaterBody::None;
}

bool FExoTreeGenerator::HasWaterInRing(uint32 Seed, float XCm, float YCm, float RadiusCm)
{
	if (RadiusCm <= 0.0f)
	{
		return HasWaterAt(Seed, XCm, YCm);
	}
	// 8 ring samples + centre (45 degree spacing keeps the angular gap small enough that a water
	// footprint cannot slip between two samples at the clearance radius).
	if (HasWaterAt(Seed, XCm, YCm))
	{
		return true;
	}
	static const float CosSin[8][2] = {
		{1.0f, 0.0f}, {0.70710678f, 0.70710678f}, {0.0f, 1.0f}, {-0.70710678f, 0.70710678f},
		{-1.0f, 0.0f}, {-0.70710678f, -0.70710678f}, {0.0f, -1.0f}, {0.70710678f, -0.70710678f}
	};
	for (int32 i = 0; i < 8; ++i)
	{
		if (HasWaterAt(Seed, XCm + CosSin[i][0] * RadiusCm, YCm + CosSin[i][1] * RadiusCm))
		{
			return true;
		}
	}
	return false;
}

bool FExoTreeGenerator::HasWaterInClearance(uint32 Seed, float XCm, float YCm)
{
	// Three concentric 8-direction rings (+ centre): no water cell can sit inside the 4.6 m
	// clearance without one of these 25 probes landing on / next to it. Bank carving extends at
	// most 260 cm past the water footprint, so accepted candidates always sit on natural ground.
	if (HasWaterAt(Seed, XCm, YCm))
	{
		return true;
	}
	return HasWaterInRing(Seed, XCm, YCm, 150.0f) || HasWaterInRing(Seed, XCm, YCm, 300.0f) || HasWaterInRing(Seed, XCm, YCm, WaterClearanceCm);
}

FIntPoint FExoTreeGenerator::WorldToChunkXY(const FVector& PosCm)
{
	return FIntPoint(FMath::FloorToInt(static_cast<float>(PosCm.X) / ChunkSizeCm), FMath::FloorToInt(static_cast<float>(PosCm.Y) / ChunkSizeCm));
}

FVector FExoTreeGenerator::ChunkOriginCm(const FIntPoint& ChunkXY)
{
	return FVector(static_cast<double>(ChunkXY.X) * ChunkSizeCm, static_cast<double>(ChunkXY.Y) * ChunkSizeCm, 0.0);
}

void FExoTreeGenerator::GenerateChunk(const FExoWorldGenerator& Generator, const FExoTreeGenParams& Params, const FIntPoint& ChunkXY, TArray<FExoTreeGenEntry>& Out)
{
	Out.Reset();
	if (Params.Seed == 0)
	{
		return;
	}
	const uint32 Seed = Params.Seed;
	const bool bCheckSpawn = Params.SpawnClearPos.Z > -1.0e8;
	Out.Reserve(10);

	for (int32 Cj = 0; Cj < CellsPerSide; ++Cj)
	{
		for (int32 Ci = 0; Ci < CellsPerSide; ++Ci)
		{
			const int32 CellX = ChunkXY.X * CellsPerSide + Ci;
			const int32 CellY = ChunkXY.Y * CellsPerSide + Cj;

			// Jitter within +-215 cm of the cell centre: adjacent cells stay >= 210 cm apart by construction.
			const float Jx = (TreeGenHash01(TreeGenCellSeed(Seed, CellX, CellY, SaltJitterX)) * 2.0f - 1.0f) * 215.0f;
			const float Jy = (TreeGenHash01(TreeGenCellSeed(Seed, CellX, CellY, SaltJitterY)) * 2.0f - 1.0f) * 215.0f;
			const float X = (static_cast<float>(CellX) + 0.5f) * CellSizeCm + Jx;
			const float Y = (static_cast<float>(CellY) + 0.5f) * CellSizeCm + Jy;

			const float Roll = TreeGenHash01(TreeGenCellSeed(Seed, CellX, CellY, SaltRoll));
			if (Roll > 0.97f)
			{
				continue; // ~3 % of cells are always empty (natural gaps)
			}

			const FExoSurfaceSample S = Generator.SampleSurface(X, Y);
			const float HeightM = S.HeightCm * 0.01f;
			const float Slope = FMath::Max(S.Slope, 0.0f);
			const float M = TreeGenClamp01(S.Moisture);
			const float T = TreeGenClamp01(S.Temperature);
			const float Sand = TreeGenClamp01(S.SandMask);
			const float Valley = TreeGenClamp01(S.ValleyMask);
			const float Mtn = TreeGenClamp01(S.MountainMask);
			const float Plat = TreeGenClamp01(S.PlateauMask);

			// ---- hard terrain rejects (same ecology as the old generator, tuned for alder)
			if (Slope > 0.62f)
			{
				continue;
			}
			if (HeightM > 58.0f || (Mtn > 0.15f && HeightM > 55.0f) || (Mtn > 0.55f && HeightM > 48.0f) || T < 0.15f)
			{
				continue; // alpine treeline
			}
			if ((Sand > 0.52f && M < 0.50f) || (Sand > 0.30f && M < 0.26f))
			{
				continue; // dry sand provinces
			}
			if (Slope > 0.48f && (Plat > 0.40f || Mtn > 0.40f))
			{
				continue; // rocky escarpments
			}

			// ---- hydrology: never in or right next to water (keeps roots dry and ground uncarved)
			if (HasWaterInClearance(Seed, X, Y))
			{
				continue;
			}

			const float GroveField = TreeGenClamp01(0.82f * Fbm2D(Seed, SaltGrove, X / 5200.0f, Y / 5200.0f, 3) + 0.18f * ValueNoise2D(Seed, SaltGroveFine, X / 1300.0f, Y / 1300.0f));
			const bool bW14 = HasWaterInRing(Seed, X, Y, WaterNearCm);
			const bool bW26 = bW14 ? true : HasWaterInRing(Seed, X, Y, WaterMidCm);

			const float Wet = TreeGenClamp01((M - 0.30f) / 0.45f);
			const float Lowland = TreeGenClamp01(Valley * 0.7f + 0.3f * TreeGenClamp01((30.0f - HeightM) / 25.0f));
			const float LowWet = Lowland * Wet;
			const bool bRiparian = bW14 || (bW26 && GroveField > 0.40f);

			float PMature = 0.0f;
			bool bRiparianGrove = false;
			bool bFieldBias = false;
			if (bRiparian)
			{
				// Dense alder groves in lowlands near water.
				const float Base = bW14 ? 0.62f : 0.40f;
				PMature = Base + 0.34f * GroveField + 0.10f * Wet;
				bRiparianGrove = true;
			}
			else
			{
				const float LowWetGrove = 0.96f * LowWet * TreeGenSmoothStep(0.40f, 0.72f, GroveField);
				float Hill = 0.0f;
				if (Slope > 0.035f && Slope <= 0.60f)
				{
					Hill = (0.20f + 0.55f * FMath::Max(0.0f, GroveField - 0.42f) + 0.22f * FMath::Max(0.0f, Wet - 0.25f)) * TreeGenClamp01((M - 0.24f) / 0.20f);
				}
				PMature = FMath::Max(LowWetGrove, Hill);
				bFieldBias = Hill >= LowWetGrove && Hill > 0.05f;
				bRiparianGrove = LowWet > 0.55f && GroveField > 0.58f && Slope < 0.10f;
			}
			PMature = TreeGenClamp01(PMature) * 0.94f;

			const uint64 H = TreeGenCellSeed(Seed, CellX, CellY, SaltVariant);
			const float AcceptRoll = TreeGenHash01(H);

			uint8 Variant = 0xFF;
			bool bSapling = false;
			if (AcceptRoll < PMature)
			{
				Variant = TreeGenSelectMatureVariant(TreeGenHash01(H ^ 0x1111u), bRiparianGrove, bFieldBias);
				bSapling = false;
			}
			else
			{
				// Saplings: sparse understory where the wood is moist enough.
				const float PSapling = 0.20f * TreeGenClamp01(Wet + 0.35f * (GroveField - 0.45f)) * (bW26 ? 1.15f : 1.0f);
				if (AcceptRoll > 1.0f - PSapling)
				{
					Variant = TreeGenSelectSaplingVariant(TreeGenHash01(H ^ 0x2222u));
					bSapling = true;
				}
			}
			if (Variant == 0xFF)
			{
				continue;
			}

			const FExoTreeVariantDef& Def = FExoTreeRegistry::Get(Variant);
			const float Scale = FMath::Lerp(Def.ScaleMin, Def.ScaleMax, TreeGenHash01(H ^ 0x3333u));
			const float Yaw = TreeGenHash01(H ^ 0x4444u) * 360.0f;

			// ---- spacing against earlier accepted candidates of this chunk
			bool bTooClose = false;
			for (const FExoTreeGenEntry& Other : Out)
			{
				const float Dx = static_cast<float>(Other.Pos.X) - X;
				const float Dy = static_cast<float>(Other.Pos.Y) - Y;
				if (Dx * Dx + Dy * Dy < FMath::Square(MinSpacingCm))
				{
					bTooClose = true;
					break;
				}
			}
			if (bTooClose)
			{
				continue;
			}

			// ---- spawn clearing (so the player never spawns inside a trunk)
			if (bCheckSpawn)
			{
				const float Dx = X - static_cast<float>(Params.SpawnClearPos.X);
				const float Dy = Y - static_cast<float>(Params.SpawnClearPos.Y);
				const float D2 = Dx * Dx + Dy * Dy;
				const float Clear = bSapling ? 170.0f : SpawnClearRadiusCm;
				if (D2 < Clear * Clear)
				{
					continue;
				}
			}

			const float GroundZ = Generator.GetHeightCm(X, Y);

			FExoTreeGenEntry E;
			E.Variant = Variant;
			E.Id = ExoTreeIds::MakeTreeId(Seed, CellX, CellY, Variant, bSapling ? 1 : 0);
			E.Pos = FVector(X, Y, static_cast<double>(GroundZ) - 3.0); // embed 3 cm into the soil
			E.Yaw = Yaw;
			E.Scale = Scale;
			E.HeightCm = Def.MeshHeightCm * Scale;
			E.TrunkRadiusCm = FExoTreeRegistry::TrunkRadiusAtZ(Variant, Scale, 80.0f);
			E.MaxHealth = FExoTreeRegistry::ComputeMaxHealth(Variant, Scale);
			E.Grove = GroveField;
			E.Flags = static_cast<uint8>((bW14 ? 1 : 0) | (bW26 ? 2 : 0) | (bRiparianGrove ? 4 : 0));
			Out.Add(E);
		}
	}
}
