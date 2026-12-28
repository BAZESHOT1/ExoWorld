#pragma once

#include "CoreMinimal.h"
#include "Voxel/ExoVoxelData.h"
#include "Voxel/ExoMeshTypes.h"

/**
 * Surface Nets extractor with QEF-style feature-preserving vertex placement.
 *
 * We compared Marching Cubes (naive and marching tetrahedra) with Dual Contouring / Surface Nets:
 *  - Marching Cubes is simple and manifold but produces 3-5x more triangles, rounds sharp edges
 *    and cannot use Hermite normals without extra work.
 *  - Dual Contouring preserves sharp geological creases from SDF gradients with one vertex per
 *    sign-changing cell and roughly one quad per surface crossing. Chunk-boundary ownership is
 *    clean because vertices are per cell and quads are emitted only by the chunk owning all four
 *    adjacent cells. Each chunk's boundary cells are computed from a shared ghost layer, so the
 *    neighbouring chunk computes bit-identical vertices and normals: no seams.
 *
 * LODs are built by sampling the dense field on a coarser lattice (stride 1/2/4/8). To hide
 * T-junction cracks where LODs meet, lower-detail meshes (LOD > 0) add a small skirt around
 * boundary vertices; the skirt is purely graphical and not included in collision.
 */
class EXOWORLD_API FExoChunkMesher
{
public:
	/** Vector distance is 1m at LOD0, 2m at LOD1, 4m at LOD2, 8m at LOD3. */
	static int32 StrideForLOD(int32 LOD);
	static int32 LODForStride(int32 Stride);

	/**
	 * Extracts the surface of Data at the requested LOD.
	 * @param Data       Dense samples (Cells x Cells x Cells chunk).
	 * @param LOD        Detail level 0..3.
	 * @param bAddSkirts Add boundary skirts for LOD > 0. Ignored for LOD 0.
	 * @param Out        Mesh buffers, sections indexed by material.
	 * @param OutStats   Optional timing/counts.
	 */
	static void Build(const FExoChunkData& Data, int32 LOD, bool bAddSkirts, FExoMeshBuffers& Out, FExoMeshBuildStats* OutStats = nullptr);

	/** Lower-level entry point on a stride lattice. */
	static void BuildWithStride(const FExoChunkData& Data, int32 Stride, bool bAddSkirts, FExoMeshBuffers& Out, FExoMeshBuildStats* OutStats = nullptr);
};
