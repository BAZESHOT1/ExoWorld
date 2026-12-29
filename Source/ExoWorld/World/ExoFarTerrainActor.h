#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoFarTerrainActor.generated.h"

class UProceduralMeshComponent;
class UMaterialInterface;

/**
 * Stage 5.5 — render actor for the far terrain layer (Agent FARTERRAIN).
 *
 * Owns ONE procedural mesh component with ONE section that merges every visible far-terrain tile
 * (terrain + optional far water surfaces) into a single draw call. The actor is spawned and driven
 * exclusively by UExoFarTerrainSubsystem on the game thread (never replicated, no collision, no
 * shadows, not part of Lumen / ray tracing / distance fields).
 *
 * Vertex colours carry linear albedo in RGB and the "far water gloss" mask in A (0 = terrain,
 * 1 = water surface) for /Game/Far/M_FarTerrain.
 */
UCLASS()
class EXOWORLD_API AExoFarTerrainActor : public AActor
{
	GENERATED_BODY()

public:
	AExoFarTerrainActor();

	/**
	 * Replaces the merged far mesh. World-space vertices (cm); an empty triangle list clears the mesh.
	 * @param Material Material applied to section 0 (MID of /Game/Far/M_FarTerrain, or a fallback).
	 */
	void ApplyFarMesh(const TArray<FVector>& Positions, const TArray<FVector>& Normals, const TArray<FLinearColor>& Colours,
		const TArray<int32>& Indices, UMaterialInterface* Material);

	/** Removes all far-terrain geometry. */
	void ClearFarMesh();

	UProceduralMeshComponent* GetMesh() const { return Mesh; }
	int32 GetTriangleCount() const { return TriangleCount; }
	int32 GetVertexCount() const { return VertexCount; }

private:
	UPROPERTY(VisibleAnywhere, Category = "FarTerrain")
	TObjectPtr<UProceduralMeshComponent> Mesh;

	int32 TriangleCount = 0;
	int32 VertexCount = 0;
};
