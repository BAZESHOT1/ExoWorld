#include "Voxel/ExoMeshTypes.h"

FExoMeshBuffers::FExoMeshBuffers()
{
	Sections.SetNum(static_cast<int32>(EExoMaterial::Count));
}

void FExoMeshBuffers::Reset()
{
	const int32 NumSections = static_cast<int32>(EExoMaterial::Count);
	if (Sections.Num() != NumSections)
	{
		Sections.SetNum(NumSections);
	}
	for (FExoMeshSection& Section : Sections)
	{
		// Reset() keeps the allocated capacity so buffers can be reused across rebuilds.
		Section.Reset();
	}
	Bounds = FBox(ForceInit);
	NumVertices = 0;
	NumTriangles = 0;
	LOD = 0;
	Stride = 1;
	bHasCollision = false;
}
