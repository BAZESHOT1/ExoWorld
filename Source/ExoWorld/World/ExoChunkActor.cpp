#include "World/ExoChunkActor.h"
#include "Voxel/ExoChunkMeshComponent.h"
#include "Core/ExoLog.h"

AExoChunkActor::AExoChunkActor()
{
	PrimaryActorTick.bCanEverTick = false;
	PrimaryActorTick.bStartWithTickEnabled = false;
	SetCanBeDamaged(false);
	bReplicates = false;
	SetActorEnableCollision(true);

	Mesh = CreateDefaultSubobject<UExoChunkMeshComponent>(TEXT("ChunkMesh"));
	RootComponent = Mesh;
	Mesh->SetMobility(EComponentMobility::Movable);
	Mesh->SetRelativeLocation(FVector::ZeroVector);
	Mesh->SetGenerateOverlapEvents(false);
	Mesh->SetCanEverAffectNavigation(false);
}

void AExoChunkActor::SetupChunk(const FIntVector& InCoord, const FVector& WorldMinCm, float InExtentCm, int32 InLOD)
{
	ChunkCoord = InCoord;
	ExtentCm = InExtentCm;
	CurrentLOD = InLOD;
	SetActorLocation(WorldMinCm, false, nullptr, ETeleportType::TeleportPhysics);
}

void AExoChunkActor::ApplyMeshData(const FExoMeshBuffers& InMesh, const TArray<UMaterialInterface*>& SectionMaterials, bool bCreateCollision)
{
	if (!Mesh)
	{
		return;
	}

	CurrentLOD = InMesh.LOD;
	TriangleCount = InMesh.NumTriangles;
	bHasCollision = bCreateCollision && InMesh.bHasCollision && !InMesh.IsEmpty();
	Mesh->ApplyMesh(InMesh, SectionMaterials, bCreateCollision);
	SetActorEnableCollision(bHasCollision);
}

void AExoChunkActor::NotifyCollisionEnabled(bool bEnabled)
{
	bHasCollision = bEnabled;
	SetActorEnableCollision(bEnabled);
}

void AExoChunkActor::ClearChunkMesh()
{
	if (Mesh)
	{
		Mesh->ClearMesh();
	}
	TriangleCount = 0;
	bHasCollision = false;
	SetActorEnableCollision(false);
}
