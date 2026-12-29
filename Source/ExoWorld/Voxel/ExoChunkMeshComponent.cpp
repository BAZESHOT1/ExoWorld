#include "Voxel/ExoChunkMeshComponent.h"

#include "Core/ExoLog.h"
#include "Materials/MaterialInterface.h"
#include "PhysicsEngine/BodySetup.h"
#include "Engine/World.h"

namespace
{
	constexpr int32 MaxMaterialSections = static_cast<int32>(EExoMaterial::Count);
}

UExoChunkMeshComponent::UExoChunkMeshComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Collision: complex triangle mesh used as simple collision; the whole chunk is one body.
	bUseComplexAsSimpleCollision = true;
	// Cook synchronously: dig edits must be collidable in the same frame the mesh is applied.
	bUseAsyncCooking = false;

	// Chunk components are created/destroyed/updated at runtime -> Movable.
	SetMobility(EComponentMobility::Movable);
	SetCanEverAffectNavigation(false);
	SetGenerateOverlapEvents(false);
	CastShadow = true;
	bUseAsOccluder = true;

	SetCollisionObjectType(ECC_WorldStatic);
	SetCollisionProfileName(TEXT("BlockAll"));
	// Collision stays off until ApplyMesh installs geometry with bCreateCollision = true.
	SetCollisionEnabled(ECollisionEnabled::NoCollision);
}

void UExoChunkMeshComponent::ApplyMesh(const FExoMeshBuffers& InMesh, const TArray<UMaterialInterface*>& SectionMaterials, bool bCreateCollision)
{
	// Stage 5.5: any previous async cook is superseded by this apply. Keep bUseAsyncCooking off while the
	// sections are (re)created so the intermediate UpdateCollision() calls stay trivial; it is switched on only
	// for the single final collision cook below (done off-thread in a begun game world).
	bAsyncCollisionPending = false;
	bUseAsyncCooking = false;
	// Drop previous geometry. ClearAllMeshSections also refreshes bounds/collision/render state.
	ClearAllMeshSections();
	// Disable collision while the new sections are being created so the intermediate
	// UpdateCollision() calls inside CreateMeshSection do not churn the physics state.
	SetCollisionEnabled(ECollisionEnabled::NoCollision);

	NumVertices = 0;
	NumTriangles = 0;
	CurrentLOD = InMesh.LOD;
	CurrentStride = InMesh.Stride;
	bMeshHasCollision = false;

	const int32 NumSections = FMath::Min(InMesh.Sections.Num(), MaxMaterialSections);
	int32 CreatedSections[MaxMaterialSections];
	int32 NumCreatedSections = 0;
	int32 LastCreatedSection = INDEX_NONE;
	int32 TotalTriangles = 0;
	int32 TotalVertices = 0;

	// The mesher emits vertices in world coordinates (needed for bit-identical chunk seams and
	// world-space AO). The primitive lives at the chunk origin, so convert to component-local space.
	const FVector WorldToLocal = GetOwner() ? GetOwner()->GetActorLocation() : FVector::ZeroVector;

	// Section 0 is EExoMaterial::Air and never holds geometry.
	for (int32 SectionIndex = 1; SectionIndex < NumSections; ++SectionIndex)
	{
		const FExoMeshSection& Section = InMesh.Sections[SectionIndex];
		if (Section.IsEmpty())
		{
			continue;
		}

		TArray<FVector> LocalVertices;
		LocalVertices.SetNumUninitialized(Section.Vertices.Num());
		for (int32 VertexIndex = 0; VertexIndex < Section.Vertices.Num(); ++VertexIndex)
		{
			LocalVertices[VertexIndex] = Section.Vertices[VertexIndex] - WorldToLocal;
		}

		// Collision is deliberately disabled here: each CreateMeshSection call ends with
		// UpdateCollision(), which would otherwise cook the growing triangle mesh once per
		// material. Collision is enabled for all sections below and cooked in a single pass.
		// UV0 = chunk-space material UV, UV1 = ExoTurf ground-cover mask (Green, Dry),
		// UV2 = hydrology wetness (Wetness, SubmergedDepth) consumed by M_ExoMaster, UV3 unused.
		// An empty/undersized UV array is tolerated by the PMC (falls back to zero per vertex).
		static const TArray<FVector2D> EmptyUVs;
		CreateMeshSection_LinearColor(
			SectionIndex, LocalVertices, Section.Triangles, Section.Normals,
			Section.UV0, Section.UV1, Section.UV2, EmptyUVs,
			Section.Colors, Section.Tangents, /*bCreateCollision*/ false, /*bSRGBConversion*/ false);

		if (SectionMaterials.IsValidIndex(SectionIndex) && SectionMaterials[SectionIndex] != nullptr)
		{
			SetMaterial(SectionIndex, SectionMaterials[SectionIndex]);
		}

		CreatedSections[NumCreatedSections++] = SectionIndex;
		LastCreatedSection = SectionIndex;
		TotalVertices += Section.Vertices.Num();
		TotalTriangles += Section.Triangles.Num() / 3;
	}

	bCollisionRequested = bCreateCollision && TotalTriangles > 0 && LastCreatedSection != INDEX_NONE;
	LastCollisionSection = LastCreatedSection;
	const bool bWantCollision = bCollisionRequested;
	if (bWantCollision)
	{
		// Flip the collision flag on every created section (pure data change, no physics work)...
		for (int32 Index = 0; Index < NumCreatedSections; ++Index)
		{
			if (FProcMeshSection* ProcSection = GetProcMeshSection(CreatedSections[Index]))
			{
				ProcSection->bEnableCollision = true;
			}
		}

		// ... make sure collision is enabled before the cook ...
		SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);

		// Stage 5.5: cook the complex collision asynchronously in a begun game world. The 2-6 ms synchronous Chaos
		// trimesh cook was one of the stutter sources at chunk borders; with async cooking the game thread only
		// dispatches the cook and PollAsyncCollision() reports when the body is ready (the pawn gate waits for it).
		const UWorld* World = GetWorld();
		const bool bCanAsync = World != nullptr && World->IsGameWorld() && World->HasBegunPlay();
		if (bCanAsync)
		{
			bUseAsyncCooking = true;
			CollisionBodyBeforeAsync = ProcMeshBodySetup.Get();
			AsyncCollisionStartReal = FPlatformTime::Seconds();
			bAsyncCollisionPending = true;
		}

		// ... then re-apply the last section: SetProcMeshSection triggers a single UpdateCollision()
		// pass, which cooks one triangle-mesh BodySetup for the whole component (all sections).
		if (const FProcMeshSection* LastSection = GetProcMeshSection(LastCreatedSection))
		{
			const FProcMeshSection Copy = *LastSection;
			SetProcMeshSection(LastCreatedSection, Copy);
		}
		bUseAsyncCooking = false;
		bMeshHasCollision = !bAsyncCollisionPending;
	}
	else
	{
		SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}

	NumVertices = TotalVertices;
	NumTriangles = TotalTriangles;
}

void UExoChunkMeshComponent::ClearMesh()
{
	bAsyncCollisionPending = false;
	bUseAsyncCooking = false;
	bCollisionRequested = false;
	LastCollisionSection = INDEX_NONE;
	ClearAllMeshSections();
	SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NumVertices = 0;
	NumTriangles = 0;
	CurrentLOD = 0;
	CurrentStride = 1;
	bMeshHasCollision = false;
	LastCollisionSection = INDEX_NONE;
	bCollisionRequested = false;
}

void UExoChunkMeshComponent::RefreshCollision()
{
	if (!bCollisionRequested || LastCollisionSection == INDEX_NONE || NumTriangles == 0)
	{
		return;
	}
	if (!IsRegistered() || !GetWorld() || !GetWorld()->HasBegunPlay())
	{
		return; // physics scene not ready yet; the world manager retries on its first tick
	}
	bAsyncCollisionPending = false;
	bUseAsyncCooking = false; // always synchronous here (initial physics scene attach / fallback)

	const int32 NumSections = GetNumSections();
	for (int32 Index = 0; Index < NumSections; ++Index)
	{
		if (FProcMeshSection* ProcSection = GetProcMeshSection(Index))
		{
			ProcSection->bEnableCollision = true;
		}
	}
	SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	// Re-applying the last section triggers UProceduralMeshComponent::UpdateCollision(), which
	// recooks the triangle mesh and calls RecreatePhysicsState() now that the physics scene exists.
	if (const FProcMeshSection* LastSection = GetProcMeshSection(LastCollisionSection))
	{
		const FProcMeshSection Copy = *LastSection;
		SetProcMeshSection(LastCollisionSection, Copy);
	}
	RecreatePhysicsState();
	bMeshHasCollision = true;
}

// ============================================================================ Stage 5.5 async collision / fast paths

bool UExoChunkMeshComponent::PollAsyncCollision(bool& bOutTimedOut)
{
	bOutTimedOut = false;
	if (!bAsyncCollisionPending)
	{
		return true;
	}
	// UProceduralMeshComponent::FinishPhysicsAsyncCook() swaps ProcMeshBodySetup to the freshly cooked body setup
	// on the game thread and calls RecreatePhysicsState(). Until then the old body setup (if any) stays in place.
	if (ProcMeshBodySetup != nullptr && ProcMeshBodySetup != CollisionBodyBeforeAsync.Get())
	{
		bAsyncCollisionPending = false;
		bMeshHasCollision = true;
		return true;
	}
	if (FPlatformTime::Seconds() - AsyncCollisionStartReal > 3.0)
	{
		// Cook failed / was cancelled: resolve with one synchronous cook so the chunk is never left without collision.
		bOutTimedOut = true;
		bAsyncCollisionPending = false;
		bUseAsyncCooking = false;
		RefreshCollision();
		bMeshHasCollision = true;
		return true;
	}
	return false;
}

void UExoChunkMeshComponent::EnableCollisionOnly()
{
	if (NumTriangles <= 0 || LastCollisionSection == INDEX_NONE || LastCollisionSection >= GetNumSections())
	{
		return;
	}
	bCollisionRequested = true;
	const int32 NumSections = GetNumSections();
	for (int32 Index = 0; Index < NumSections; ++Index)
	{
		if (FProcMeshSection* ProcSection = GetProcMeshSection(Index))
		{
			ProcSection->bEnableCollision = true;
		}
	}
	SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);

	const UWorld* World = GetWorld();
	const bool bCanAsync = World != nullptr && World->IsGameWorld() && World->HasBegunPlay();
	if (bCanAsync)
	{
		bUseAsyncCooking = true;
		CollisionBodyBeforeAsync = ProcMeshBodySetup.Get();
		AsyncCollisionStartReal = FPlatformTime::Seconds();
		bAsyncCollisionPending = true;
	}
	else
	{
		bAsyncCollisionPending = false;
		bUseAsyncCooking = false;
	}
	// Re-applying the last section triggers exactly one UpdateCollision() pass for the whole component.
	// Render sections are left untouched (only the collision flag changes).
	if (const FProcMeshSection* LastSection = GetProcMeshSection(LastCollisionSection))
	{
		const FProcMeshSection Copy = *LastSection;
		SetProcMeshSection(LastCollisionSection, Copy);
	}
	bUseAsyncCooking = false;
	bMeshHasCollision = !bAsyncCollisionPending;
}
