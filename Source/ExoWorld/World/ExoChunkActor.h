#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Core/ExoTypes.h"
#include "Voxel/ExoMeshTypes.h"
#include "ExoChunkActor.generated.h"

class UExoChunkMeshComponent;
class UMaterialInterface;

/**
 * Runtime actor representing one loaded voxel chunk. It owns a UExoChunkMeshComponent whose
 * sections are rebuilt from FExoMeshBuffers. Chunk actors are spawned/updated/destroyed only by
 * UExoChunkSubsystem on the game thread and are never replicated: clients derive them locally
 * from the shared seed plus confirmed dig ops.
 */
UCLASS()
class EXOWORLD_API AExoChunkActor : public AActor
{
	GENERATED_BODY()

public:
	AExoChunkActor();

	void SetupChunk(const FIntVector& InCoord, const FVector& WorldMinCm, float InExtentCm, int32 InLOD);
	void ApplyMeshData(const FExoMeshBuffers& InMesh, const TArray<UMaterialInterface*>& SectionMaterials, bool bCreateCollision);
	/** Stage 5.5 collision-only path: enables collision on an already-built mesh without re-uploading geometry. */
	void NotifyCollisionEnabled(bool bEnabled);
	void ClearChunkMesh();

	FIntVector GetChunkCoord() const { return ChunkCoord; }
	int32 GetCurrentLOD() const { return CurrentLOD; }
	int32 GetTriangleCount() const { return TriangleCount; }
	bool HasChunkCollision() const { return bHasCollision; }
	float GetExtentCm() const { return ExtentCm; }
	UExoChunkMeshComponent* GetChunkMesh() const { return Mesh; }

private:
	UPROPERTY(VisibleAnywhere, Category = "Chunk")
	TObjectPtr<UExoChunkMeshComponent> Mesh;

	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	int32 CurrentLOD = 0;
	int32 TriangleCount = 0;
	bool bHasCollision = false;
	float ExtentCm = 3200.0f;
};
