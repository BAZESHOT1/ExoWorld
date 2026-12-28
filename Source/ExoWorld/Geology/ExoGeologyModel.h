#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"

/** Terrain context passed from the world generator for a solid sample. */
struct FExoGeologyContext
{
	float SurfaceHeightCm = 0.0f;
	float Slope = 0.0f;
	float MountainMask = 0.0f;
	float SandMask = 0.0f;
	float Moisture = 0.0f;
};

/**
 * Deterministic geology model: matrix lithology (soil / sand / stone) and volumetric ore bodies.
 * Pure value class, safe to call from worker threads after Initialize().
 *
 * Implemented in ExoGeologyModel.cpp. The model is intentionally independent of chunk layout:
 * classification depends only on world position and terrain context, which guarantees that
 * shared chunk boundaries receive identical materials.
 */
class EXOWORLD_API FExoGeologyModel
{
public:
	FExoGeologyModel();

	void Initialize(uint32 InSeed);
	uint32 GetSeed() const { return Seed; }

	/**
	 * Classifies one solid sample. Never returns Air.
	 * @param WorldPosCm World-space position of the sample.
	 * @param Context    Terrain context derived from the low-frequency surface model.
	 */
	EExoMaterial ClassifySolidSample(const FVector& WorldPosCm, const FExoGeologyContext& Context) const;

	/** 0..1 ore probability field for HUD/debug overlays. Returns 0 when depth does not permit the ore. */
	float QueryOrePotential(EExoMaterial Ore, const FVector& WorldPosCm, float DepthMeters) const;

	/** Produces the ore that should replace the matrix at a point, or Air when none is present. */
	EExoMaterial SampleOre(const FVector& WorldPosCm, float DepthMeters, const FExoGeologyContext& Context) const;

	/** Matrix-only classification (Soil / Sand / Stone) without ore override. */
	EExoMaterial ClassifyMatrix(const FVector& WorldPosCm, const FExoGeologyContext& Context) const;

private:
	uint32 Seed = 1;
};
