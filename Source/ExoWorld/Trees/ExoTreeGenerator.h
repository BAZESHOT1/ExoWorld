#pragma once

#include "CoreMinimal.h"
#include "Trees/ExoTreeTypes.h"

class FExoWorldGenerator;

/** Inputs of the pure tree placement function. Everything is deterministic for a given (Seed, chunk). */
struct FExoTreeGenParams
{
	uint32 Seed = 12346;
	/** World cm of the spawn point; mature trees are kept 4.2 m away from it (Z < -1e8 disables the check). */
	FVector SpawnClearPos = FVector(0.0, 0.0, -1.0e9);
};

/**
 * Deterministic Black Alder placement (Stage 4, Agent ALDER).
 *
 * Pure function of (WorldSeed, chunk XY). World-aligned 6.4 m candidate cells (5 x 5 per 32 m
 * chunk) are jittered +-2.15 m, so neighbouring chunks can never produce closer candidates than
 * 2.1 m without any cross-chunk state. Rules:
 *  - dense alder groves in lowlands near water (hydrology ring probes at 4.6 m / 14 m / 26 m),
 *  - mixed forest on gentle hill slopes (Field + smaller Forest variants),
 *  - saplings as sparse understory where no mature tree was accepted,
 *  - no trees in lakes/rivers/banks (any water cell within 4.6 m rejects), on steep slopes
 *    (> 0.62), in alpine zones, dry sand provinces or rocky plateaus.
 * Ground height = generator's natural column height (no hydrology carve is active away from water).
 */
class EXOWORLD_API FExoTreeGenerator
{
public:
	static constexpr float ChunkSizeCm = 3200.0f;
	static constexpr int32 CellsPerSide = 5;
	static constexpr float CellSizeCm = ChunkSizeCm / static_cast<float>(CellsPerSide);
	/** Water clearance radius probed around each candidate (cm); > bank blend end (260 cm) + 1 m cell margin. */
	static constexpr float WaterClearanceCm = 460.0f;
	static constexpr float WaterNearCm = 1400.0f;
	static constexpr float WaterMidCm = 2600.0f;
	static constexpr float MinSpacingCm = 260.0f;
	static constexpr float SpawnClearRadiusCm = 420.0f;

	static void GenerateChunk(const FExoWorldGenerator& Generator, const FExoTreeGenParams& Params, const FIntPoint& ChunkXY, TArray<FExoTreeGenEntry>& Out);

	/** Chunk XY that owns a world XY position. */
	static FIntPoint WorldToChunkXY(const FVector& PosCm);
	static FVector ChunkOriginCm(const FIntPoint& ChunkXY);

	/** True when a baseline hydrology water body exists at (X, Y). */
	static bool HasWaterAt(uint32 Seed, float XCm, float YCm);
	/** True when any of the 8 ring samples at RadiusCm around (X, Y) (or the centre when RadiusCm <= 0) is water. */
	static bool HasWaterInRing(uint32 Seed, float XCm, float YCm, float RadiusCm);
	/** Clearance test: centre + 8-direction rings at 150, 300 and WaterClearanceCm (460) cm are all dry. */
	static bool HasWaterInClearance(uint32 Seed, float XCm, float YCm);

	/** Value noise helpers (exposed for tests/debug). */
	static float ValueNoise2D(uint32 Seed, uint32 Salt, float X, float Y);
	static float Fbm2D(uint32 Seed, uint32 Salt, float X, float Y, int32 Octaves);
};
