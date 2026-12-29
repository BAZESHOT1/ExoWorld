#include "World/ExoFarTerrainActor.h"

#include "ProceduralMeshComponent.h"
#include "Materials/MaterialInterface.h"

AExoFarTerrainActor::AExoFarTerrainActor()
{
	PrimaryActorTick.bCanEverTick = false;
	PrimaryActorTick.bStartWithTickEnabled = false;
	SetCanBeDamaged(false);
	bReplicates = false;
	SetActorEnableCollision(false);

	Mesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("FarTerrainMesh"));
	RootComponent = Mesh;
	Mesh->SetMobility(EComponentMobility::Movable);
	Mesh->SetRelativeLocation(FVector::ZeroVector);
	Mesh->SetGenerateOverlapEvents(false);
	Mesh->SetCanEverAffectNavigation(false);
	Mesh->SetCollisionProfileName(TEXT("NoCollision"));
	Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Mesh->bUseAsyncCooking = false;
	Mesh->bUseComplexAsSimpleCollision = false;

	// The far layer is pure background geometry: no shadow-map / Lumen / ray-tracing / occlusion cost.
	Mesh->SetCastShadow(false);
	Mesh->SetReceivesDecals(false);
	Mesh->SetAffectDistanceFieldLighting(false);
	Mesh->SetAffectDynamicIndirectLighting(false);
	Mesh->SetVisibleInRayTracing(false);
	Mesh->bUseAsOccluder = false;
	Mesh->bVisibleInSceneCaptureOnly = false;
}

void AExoFarTerrainActor::ApplyFarMesh(const TArray<FVector>& Positions, const TArray<FVector>& Normals, const TArray<FLinearColor>& Colours,
	const TArray<int32>& Indices, UMaterialInterface* Material)
{
	if (!Mesh)
	{
		return;
	}
	if (Positions.Num() == 0 || Indices.Num() < 3)
	{
		ClearFarMesh();
		return;
	}

	// The procedural mesh component tolerates empty/short UV and tangent arrays (they fall back to zero).
	static const TArray<FVector2D> EmptyUVs;
	static const TArray<FProcMeshTangent> EmptyTangents;

	// bSRGBConversion = false: Colours are linear albedo values stored 1:1 in FColor bytes and read back
	// as linear values by the VertexColor material node.
	Mesh->CreateMeshSection_LinearColor(0, Positions, Indices, Normals, EmptyUVs, EmptyUVs, EmptyUVs, EmptyUVs, Colours, EmptyTangents,
		/*bCreateCollision*/ false, /*bSRGBConversion*/ false);
	if (Material)
	{
		Mesh->SetMaterial(0, Material);
	}
	Mesh->SetVisibility(true, true);
	TriangleCount = Indices.Num() / 3;
	VertexCount = Positions.Num();
}

void AExoFarTerrainActor::ClearFarMesh()
{
	if (Mesh)
	{
		Mesh->ClearAllMeshSections();
	}
	TriangleCount = 0;
	VertexCount = 0;
}
