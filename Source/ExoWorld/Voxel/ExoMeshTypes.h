#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "ProceduralMeshComponent.h"

/** One render/collision section, owned by exactly one material. */
struct EXOWORLD_API FExoMeshSection
{
	TArray<FVector> Vertices;
	TArray<int32> Triangles;
	TArray<FVector> Normals;
	TArray<FVector2D> UV0;
	/** UV1 = (Green, Dry) ground-cover mask from ExoTurf::SampleFromNormal (Stage 2.5 turf blend). */
	TArray<FVector2D> UV1;
	/**
	 * UV2 = (Wetness, SubmergedDepth) from baseline hydrology (Stage 3 water shading).
	 * Wetness 0..1 (baseline water + capillary fringe), SubmergedDepth 0..1 = clamp((surfaceZ - Z)/100, 0, 1).
	 * Only Soil/Sand/Stone carry values; ores, metals and air keep (0, 0). See WATER_TERRAIN_INTERACTION.md.
	 */
	TArray<FVector2D> UV2;
	TArray<FLinearColor> Colors;
	TArray<FProcMeshTangent> Tangents;

	void Reset()
	{
		Vertices.Reset();
		Triangles.Reset();
		Normals.Reset();
		UV0.Reset();
		UV1.Reset();
		UV2.Reset();
		Colors.Reset();
		Tangents.Reset();
	}
	bool IsEmpty() const { return Vertices.Num() == 0 || Triangles.Num() == 0; }
};

/** Mesh extraction result. Sections are indexed by EExoMaterial (Air section stays empty). */
struct EXOWORLD_API FExoMeshBuffers
{
	TArray<FExoMeshSection> Sections;
	FBox Bounds = FBox(ForceInit);
	int32 NumVertices = 0;
	int32 NumTriangles = 0;
	int32 LOD = 0;
	int32 Stride = 1;
	bool bHasCollision = false;

	FExoMeshBuffers();
	void Reset();
	bool IsEmpty() const { return NumTriangles == 0; }
};

struct FExoMeshBuildStats
{
	double MeshingMs = 0.0;
	int32 Vertices = 0;
	int32 Triangles = 0;
	int32 Sections = 0;
	/** Stage 3: time spent in UV2 wetness evaluation (subset of MeshingMs) and vertices that queried hydrology. */
	double WetnessMs = 0.0;
	int32 WetnessVertices = 0;
};
