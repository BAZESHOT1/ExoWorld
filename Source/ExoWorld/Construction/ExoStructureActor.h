// ExoWorld Stage 5 — per-structure visual actor: renders every block into UInstancedStaticMeshComponents grouped by
// (mesh, stage material) (Agent GRID). One actor per FExoStructure; no per-block actors.
//  - Progress 0     : frame ISM  (MeshCompletePath + FrameMaterialPath ghost material), no collision
//  - Progress 1..99 : partial ISM (MeshCompletePath + PartialMaterialPath grey clay),  collision on
//  - Progress 100   : complete ISM (MeshCompletePath, own PBR materials),               collision on
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoStructureActor.generated.h"

class UInstancedStaticMeshComponent;
class USceneComponent;
class UStaticMesh;
class UMaterialInterface;
struct FExoStructure;
struct FExoBlockDef;

UCLASS(NotPlaceable, Transient)
class EXOWORLD_API AExoStructureActor : public AActor
{
	GENERATED_BODY()

public:
	AExoStructureActor();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Rebuilds all ISM instances from the structure snapshot (blocks, stages, occupancy-local transforms). */
	void SyncFromStructure(const FExoStructure& S);

	/** Removes every instance from all ISMs (keeps components for reuse). */
	void ClearAllInstances();

	/** Mesh scale rule: construction families -> CellCm(GridKind)/100, functional devices -> 1. */
	static float MeshScaleForBlock(const FExoBlockDef& Def, int32 GridKind);

	int32 GetStructureId() const { return StructureId; }
	FBox GetWorldBounds() const { return CachedWorldBounds; }
	int32 GetInstanceCount() const { return TotalInstances; }

private:
	UInstancedStaticMeshComponent* GetOrCreateIsm(const FString& MeshPath, const FString& MaterialPath, bool bCollision, bool bFrameStyle);
	UStaticMesh* GetMesh(const FString& Path);
	UMaterialInterface* GetMaterial(const FString& Path);

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Construction")
	TObjectPtr<USceneComponent> Root;

	/** Keeps the runtime-created ISM components referenced for GC. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> OwnedIsms;

	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UStaticMesh>> MeshRefs;

	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UMaterialInterface>> MatRefs;

	TMap<FString, UInstancedStaticMeshComponent*> IsmByKey;
	int32 StructureId = 0;
	int32 TotalInstances = 0;
	FBox CachedWorldBounds = FBox(ForceInit);
	/** Hash of everything that affects the ISM instances; equal hash -> SyncFromStructure is a cheap no-op. */
	uint32 LastVisualHash = 0;
	bool bHasSyncedOnce = false;
};
