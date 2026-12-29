#pragma once

#include "CoreMinimal.h"
#include "ProceduralMeshComponent.h"
#include "Voxel/ExoMeshTypes.h"
#include "ExoChunkMeshComponent.generated.h"

class UMaterialInterface;
class UBodySetup;

/**
 * Render + collision component for one voxel chunk.
 *
 * Wraps UProceduralMeshComponent:
 *  - One procedural mesh section per EExoMaterial id (section index == material id; section 0 / Air
 *    always stays empty), so material assignment is simply SetMaterial(MaterialId, ...).
 *  - Collision is built ONCE for the whole component from every non-empty section that carries
 *    triangles (complex-as-simple triangle mesh). The intermediate CreateMeshSection calls are made
 *    with collision disabled, then collision is switched on for all sections and a single
 *    UpdateCollision() pass cooks them together - no per-section physics bodies.
 *  - The component is Movable so it can be spawned/attached/updated at runtime; collision profile
 *    is "BlockAll" (WorldStatic object type) when enabled and NoCollision when the mesh is empty or
 *    the caller asks for a non-colliding LOD.
 *
 * All functions must be called on the game thread.
 */
UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoChunkMeshComponent : public UProceduralMeshComponent
{
	GENERATED_BODY()

public:
	UExoChunkMeshComponent(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	/**
	 * Rebuilds render geometry (and optionally collision) from mesher output.
	 * @param InMesh           Output of FExoChunkMesher::Build / BuildWithStride.
	 * @param SectionMaterials Material per EExoMaterial id (array may be shorter or contain nulls).
	 * @param bCreateCollision Cook complex collision for this mesh. Pass true for LOD 0 (and for
	 *                         LOD 1 when the collide-with-LOD1 option is enabled); false otherwise.
	 */
	void ApplyMesh(const FExoMeshBuffers& InMesh, const TArray<UMaterialInterface*>& SectionMaterials, bool bCreateCollision);

	/** Removes all render sections and disables collision. */
	UFUNCTION(BlueprintCallable, Category = "ExoWorld|Voxel")
	void ClearMesh();

	/**
	 * Re-cooks and recreates the physics state for the current sections. Needed for chunks primed
	 * before the game world's physics scene is active: cooking during InitGame succeeds, but the
	 * resulting physics state is not attached until RecreatePhysicsState can run in a begun world.
	 */
	void RefreshCollision();

	// ------------------------------------------------------------------ Stage 5.5 async collision / fast paths
	/**
	 * True while an asynchronous collision cook is in flight for the current mesh. In a begun game world
	 * ApplyMesh() / EnableCollisionOnly() cook the complex collision off the game thread (Chaos trimesh cook
	 * takes 2-6 ms synchronously and was a major stutter source at chunk borders); the body becomes usable
	 * when PollAsyncCollision() reports completion.
	 */
	bool IsAsyncCollisionPending() const { return bAsyncCollisionPending; }
	/**
	 * Polls the in-flight async collision cook (call once per frame for components with a pending cook). Returns
	 * true once the cooked body is installed (or after a 3 s timeout, when a synchronous cook is used as fallback
	 * and bOutTimedOut is set). Returns false while the background cook is still running.
	 */
	bool PollAsyncCollision(bool& bOutTimedOut);
	/** True when render geometry is installed (non-empty mesh sections). */
	bool HasRenderMesh() const { return NumTriangles > 0; }
	/**
	 * Enables collision on an already installed mesh WITHOUT rebuilding render sections (used when a streamed
	 * chunk enters the collision radius: geometry is unchanged, only the collision flag flips). Cooks async when
	 * possible; otherwise synchronous.
	 */
	void EnableCollisionOnly();

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Voxel")
	int32 GetMeshVertexCount() const { return NumVertices; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Voxel")
	int32 GetMeshTriangleCount() const { return NumTriangles; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|Voxel")
	bool HasMeshCollision() const { return bMeshHasCollision; }

	/** Number of vertices uploaded across all render sections (informational). */
	UPROPERTY(Transient, BlueprintReadOnly, Category = "ExoWorld|Voxel")
	int32 NumVertices = 0;

	/** Number of triangles uploaded across all render sections (informational). */
	UPROPERTY(Transient, BlueprintReadOnly, Category = "ExoWorld|Voxel")
	int32 NumTriangles = 0;

	/** LOD / stride of the mesh currently applied. */
	UPROPERTY(Transient, BlueprintReadOnly, Category = "ExoWorld|Voxel")
	int32 CurrentLOD = 0;

	UPROPERTY(Transient, BlueprintReadOnly, Category = "ExoWorld|Voxel")
	int32 CurrentStride = 1;

	/** True while complex collision is enabled on this component. */
	UPROPERTY(Transient, BlueprintReadOnly, Category = "ExoWorld|Voxel")
	bool bMeshHasCollision = false;

private:
	/** Last section that contains geometry; used to trigger one UpdateCollision for the whole mesh. */
	int32 LastCollisionSection = INDEX_NONE;
	bool bCollisionRequested = false;
	/** Stage 5.5 async collision state. */
	bool bAsyncCollisionPending = false;
	double AsyncCollisionStartReal = 0.0;
	TWeakObjectPtr<UBodySetup> CollisionBodyBeforeAsync;
};
