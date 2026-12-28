#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "Voxel/ExoVoxelData.h"

/** Low-frequency geography sampled for a terrain column. */
struct FExoSurfaceSample
{
	float HeightCm = 0.0f;

	/** 0..1 large-scale geography masks. */
	float MountainMask = 0.0f;
	float PlateauMask = 0.0f;
	float SandMask = 0.0f;
	float Moisture = 0.5f;
	float Temperature = 0.5f;
	float ValleyMask = 0.0f;
	float Erosion = 0.0f;

	/** Rise of the surface in cm per horizontal cm (dimensionless, 0 = flat). */
	float Slope = 0.0f;

	/** Short biome label for HUD/debug: Plains, Hills, Mountains, Plateau, Badlands, RockyHighlands, Lowlands, Valley. */
	FName Biome = TEXT("Plains");

	/** Normalized depth below the locally computed surface used for strata decisions. */
	float RockLineDepthMeters = 2.0f;
};

/**
 * Deterministic procedural world generator. Every query depends only on the World Seed and
 * world position; no streaming order or shared mutable state is involved. All methods are
 * const and safe for concurrent worker-thread use after Initialize().
 *
 * The generator owns terrain shape (geography, erosion proxies, caves, SDF) and delegates
 * material classification to FExoGeologyModel (strata + ore bodies).
 */
class EXOWORLD_API FExoWorldGenerator
{
public:
	FExoWorldGenerator();
	~FExoWorldGenerator();

	FExoWorldGenerator(const FExoWorldGenerator&) = delete;
	FExoWorldGenerator& operator=(const FExoWorldGenerator&) = delete;
	FExoWorldGenerator(FExoWorldGenerator&&) noexcept;
	FExoWorldGenerator& operator=(FExoWorldGenerator&&) noexcept;

	void Initialize(uint32 InSeed, int32 InChunkCells, float InVoxelSizeCm);

	uint32 GetSeed() const;
	int32 GetChunkCells() const;
	float GetVoxelSizeCm() const;

	/** Terrain column sample at world X/Z in centimetres. */
	FExoSurfaceSample SampleSurface(float XCm, float ZCm) const;
	float GetHeightCm(float XCm, float ZCm) const;

	/** Finds a scenic, reasonably flat spawn location on the surface. Returns a point ~120 cm above ground. */
	FVector FindSpawnPointCm() const;

	/**
	 * Generates a full-resolution dense sample grid (Cells+3)^3 including the ghost layer.
	 * Lifetime: air outside, ghost samples from the same global functions so boundaries are
	 * bit-identical between chunks.
	 */
	void GenerateChunk(const FIntVector& Coord, FExoChunkData& Out) const;

	/**
	 * Generates one sample of the global field. Used for scars or tests; prefer GenerateChunk.
	 * @param OutSdf    air-positive SDF in metres, clamped to +/- FieldClampMeters.
	 * @param OutMaterial EExoMaterial (Air when OutSdf >= 0).
	 */
	void SampleField(const FVector& WorldPosCm, float& OutSdfMeters, EExoMaterial& OutMaterial) const;

	/** Cheap test used to skip generation of chunks entirely above the terrain. */
	bool IsChunkAllAir(const FIntVector& Coord) const;

	/** Approximate cave air field in metres (positive inside a cave). Exposed for debug overlays/tests. */
	float SampleCaveAirMeters(const FVector& WorldPosCm, const FExoSurfaceSample& Surface) const;

private:
	struct Impl;
	TUniquePtr<Impl> ImplPtr;
};
