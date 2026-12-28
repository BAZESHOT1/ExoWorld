#pragma once

#include "CoreMinimal.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "WorldGen/ExoWorldGenerator.h"

/** Parameters copied into the background chunk job. Density values are quality/density multipliers (0 disables a layer). */
struct FExoVegetationGenParams
{
	uint32 Seed = 12346;
	int32 ChunkCells = 32;
	float VoxelSizeCm = 100.0f;
	float TreeDensity = 1.0f;
	float ShrubDensity = 1.0f;
	float GrassDensity = 1.0f;
};

/**
 * Pure, thread-safe deterministic vegetation placement.
 *
 * GenerateChunk runs inside the background chunk generation job, after terrain generation and
 * after persisted terrain edits were applied to FExoChunkData. It never touches UObjects or world
 * state. A plant is owned by the chunk that contains its base XY cell AND the vertical layer that
 * contains its terrain surface; only that chunk emits it, so the same plant is generated exactly
 * once regardless of which neighbours are loaded.
 *
 * Placement must use:
 *  - actual terrain surface height + SDF normal from the chunk data (not only the 2D generator),
 *  - top material / sloping / cave-free ground (no plants inside rock, steep cliffs, under overhangs),
 *  - FExoSurfaceSample masks (moisture, sand, mountain, plateau, valley) for ecotone forests, clearings,
 *    shrublands, dry scrub, grassland and alpine treeline,
 *  - stable IDs from ExoVegetationId::MakeId with integer cell coordinates so IDs never change
 *    when density settings or neighbours change.
 *
 * Output lists: Trees (spaced/forest patches), Shrubs (forest edges/clearings/scrub), Grass (real
 * geometry clumps in soil/sand grasslands; not persisted).
 */
class EXOWORLD_API FExoVegetationGenerator
{
public:
	static void GenerateChunk(const FIntVector& Coord, const FExoChunkData& Terrain, const FExoWorldGenerator& WorldGenerator, const FExoVegetationGenParams& Params, FExoVegetationChunkData& Out);

	/** Coarse ecological biome label from generator masks and two world-space noise fields. */
	static EVegetationBiome ClassifyBiome(const FExoSurfaceSample& Surface, float ForestNoise, float EdgeNoise);
};
