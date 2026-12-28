#pragma once

#include "CoreMinimal.h"
#include "Math/Box2D.h"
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

	/**
	 * Stage 3.2 terrain-edit refresh: regenerates grass only for the 50 cm cells whose jittered
	 * anchor lies inside WorldXYBox (world cm) using the CURRENT (post-edit) chunk layer terrain
	 * `Terrain` (the chunk that owns Coord; its SDF/material include the applied ops) and a small
	 * climate cache around the box. Produces the identical plants (IDs, positions, SurfaceNormal,
	 * species, look) as GenerateChunk() would on the same terrain for those cells, so unaffected
	 * cells keep their IDs and edited cells follow the new surface.
	 */
	static void GenerateGrassCellsForChunk(const FIntVector& Coord, const FExoChunkData& Terrain, const FExoWorldGenerator& WorldGenerator, const FExoVegetationGenParams& Params, const FBox2D& WorldXYBox, TArray<FExoGrassSpawn>& Out);

	/**
	 * Jittered world anchor (cm) of the 50 cm grass candidate cell (CellX, CellY) for a world seed
	 * (identical to FExoGrassSpawn::CellX/CellY generation). Edit refreshes use it to decide which
	 * existing tufts fall inside a regeneration box without any dependence on the embedded base.
	 */
	static void GetGrassCellAnchor(uint32 Seed, int32 CellX, int32 CellY, double& OutX, double& OutY);
};
