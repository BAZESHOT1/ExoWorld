#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"

/**
 * Dense SDF + material sample grid for one chunk.
 *
 * The sample grid is (Cells + 3)^3: one ghost sample on each side in addition to the
 * (Cells + 1)^3 corner samples of the chunk. Sample index i maps to local coordinate
 * (i - 1) * VoxelSizeCm, so index 1..Cells+1 are the chunk's own corners.
 *
 * Sign convention: negative = solid, positive = air. Units are int16 in 1/256 m.
 * Material is stored per sample (uint8 EExoMaterial); Air for non-solid samples.
 */
struct EXOWORLD_API FExoChunkData
{
	FIntVector Coord = FIntVector(0, 0, 0);
	int32 Cells = 0;
	float VoxelSizeCm = 100.0f;
	/** World seed of the generator that produced this chunk (drives ExoTurf masks in background mesh jobs). */
	uint32 WorldSeed = 0;
	TArray<int16> Sdf;
	TArray<uint8> Material;

	void Allocate(int32 InCells, float InVoxelSizeCm);

	FORCEINLINE int32 Dim() const { return Cells + 3; }
	FORCEINLINE bool IsAllocated() const { return Cells > 0 && Sdf.Num() == Dim() * Dim() * Dim() && Material.Num() == Sdf.Num(); }
	FORCEINLINE int32 Index(int32 X, int32 Y, int32 Z) const
	{
		const int32 D = Dim();
		return (X * D + Y) * D + Z;
	}
	FORCEINLINE bool InGrid(int32 X, int32 Y, int32 Z) const
	{
		const int32 D = Dim();
		return X >= 0 && Y >= 0 && Z >= 0 && X < D && Y < D && Z < D;
	}
	FORCEINLINE int16 GetSdf(int32 X, int32 Y, int32 Z) const { return Sdf[Index(X, Y, Z)]; }
	FORCEINLINE uint8 GetMaterial(int32 X, int32 Y, int32 Z) const { return Material[Index(X, Y, Z)]; }
	FORCEINLINE void SetSample(int32 X, int32 Y, int32 Z, int16 InSdf, uint8 InMaterial)
	{
		const int32 I = Index(X, Y, Z);
		Sdf[I] = InSdf;
		Material[I] = InMaterial;
	}

	/** World position of the chunk's minimum corner [origin, origin + Cells*VoxelSize]. */
	FVector GetOriginCm() const;
	FVector GetSizeCm() const { return FVector(Cells * VoxelSizeCm); }
	FVector GetBoundsMinCm() const { return GetOriginCm(); }
	FVector GetBoundsMaxCm() const { return GetOriginCm() + GetSizeCm(); }
	FVector GetSampleWorldPosCm(int32 X, int32 Y, int32 Z) const;
	FVector GetCellCenterWorldCm(int32 X, int32 Y, int32 Z) const;

	/** Trilinear SDF sample in centimetres (air positive). Clamps to the available grid. */
	float SampleSdfCm(const FVector& WorldPosCm) const;

	/** Nearest grid sample for a world position (clamped to the ghost-inclusive grid). */
	int32 NearestIndexForWorldCm(const FVector& WorldPosCm, int32& OutX, int32& OutY, int32& OutZ) const;

	/** Nearest material at a world position. */
	uint8 GetMaterialAtWorldCm(const FVector& WorldPosCm) const;

	int32 CountSolidSamples() const;
};

/** Returns the current world-space edit operation bounds (for dirty-chunk culling). */
namespace FExoVoxelOps
{
	/** Signed pseudo-distance in cm: positive INSIDE the carved volume, negative outside. */
	float DigShapeSignedDistanceCm(const FVector& PointCm, const FExoDigOp& Op);

	/** AABB of the carved shape (already padded by one sample). */
	void GetDigBoundsCm(const FExoDigOp& Op, FVector& OutMinCm, FVector& OutMaxCm);

	/**
	 * Applies a dig operation to the dense samples of one chunk (including ghost samples).
	 * Returns true if at least one sample changed. Carving is monotonic (air only grows).
	 */
	bool ApplyDigOp(FExoChunkData& Data, const FExoDigOp& Op);
}
