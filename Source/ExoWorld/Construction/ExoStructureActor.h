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
struct FExoBlockInstance;
struct FExoBlockDef;

UCLASS(NotPlaceable, Transient)
class EXOWORLD_API AExoStructureActor : public AActor
{
	GENERATED_BODY()

public:
	AExoStructureActor();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	/** Stage 5.2: spins wind turbine rotors toward their output-driven target angular speed. Cheap no-op without rotors. */
	virtual void Tick(float DeltaSeconds) override;

	/** Rebuilds all ISM instances from the structure snapshot (blocks, stages, occupancy-local transforms). */
	void SyncFromStructure(const FExoStructure& S);

	/** Removes every instance from all ISMs (keeps components for reuse). */
	void ClearAllInstances();

	/** Mesh scale rule: construction families -> CellCm(GridKind)/100, functional devices -> 1. */
	static float MeshScaleForBlock(const FExoBlockDef& Def, int32 GridKind);

	/**
	 * Stage 5.2 rotor target angular speed (rad/s):
	 *   RotorMaxRadPerSec * clamp(OutPowerW / max(1, PowerPeakW * 0.98), 0, 1.15)
	 * with OutPowerW treated as 0 for disabled or incomplete blocks. 0 when the def has no rotor.
	 */
	static float ComputeRotorTargetSpeedRad(const FExoBlockDef& Def, const FExoBlockInstance& Block);

	/** Rotor hub pose in actor (structure-local) space: RotorOffsetCm (child) placed by the block-local transform (parent). */
	static FTransform ComputeRotorBaseTransform(const FExoBlockDef& Def, const FExoBlockInstance& Block, const FVector& CellLocalCm, float Scale);
	/** Rotor instance pose: Spin(Axis, Angle) child * HubBaseXf (UE A * B applies A first, then B) – hub fixed, rotor spins around Axis. */
	static FTransform ComputeRotorInstanceTransform(const FTransform& HubBaseXf, const FVector& Axis, float AngleRad);

	/** Number of active rotor instances (0 for structures without wind turbines). */
	int32 GetRotorInstanceCount() const { return Rotors.Num(); }

	/**
	 * Stage 5.4: motion target for a moving dynamic structure (StructureMotionSync on clients / authority follow).
	 * Tick interpolates the actor transform toward the target (exponential ~12/s, snap when > 200 cm away) and keeps
	 * ticking while interpolation is active. SyncFromStructure also feeds this target so a StructureSync never fights
	 * the interpolation.
	 */
	void SetMotionTarget(const FVector& TargetOrigin, const FQuat& TargetRotation, float LinearSpeedCmS = 0.0f, float AngularSpeedDegS = 0.0f);
	bool IsInterpolatingMotion() const { return bMotionActive; }
	void SnapActorToTransform(const FVector& InOrigin, const FQuat& InRotation);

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
	/** Hash of everything that affects the ISM instances; equal hash -> SyncFromStructure skips the ISM rebuild (but still refreshes rotor targets). */
	uint32 LastVisualHash = 0;
	bool bHasSyncedOnce = false;

	// ---- Stage 5.2 wind turbine rotors (one ISM per rotor mesh; instances share the rotor mesh component)
	struct FExoRotorInstance
	{
		int32 BlockIndex = INDEX_NONE;
		int32 InstanceIndex = INDEX_NONE;
		TWeakObjectPtr<UInstancedStaticMeshComponent> Ism;
		/** Block-local transform (block local rot * cell offset * scale) * rotor hub offset – pre-spin rotor pose in actor space. */
		FTransform BaseXf = FTransform::Identity;
		FVector Axis = FVector(1.0, 0.0, 0.0);
	};
	TArray<FExoRotorInstance> Rotors;
	// ---- Stage 5.4 dynamic structure motion interpolation
	FVector MotionTargetOrigin = FVector::ZeroVector;
	FQuat MotionTargetRotation = FQuat::Identity;
	bool bHasMotionTarget = false;
	bool bMotionActive = false;
	float MotionLinearSpeedCmS = 0.0f;
	float MotionAngularSpeedDegS = 0.0f;
	/** Per-block target angular speed (rad/s) refreshed on EVERY SyncFromStructure (even when the visual hash matches). */
	TMap<int32, float> RotorTargetSpeedByBlock;
	/** Smoothed current angular speed (rad/s) and accumulated spin angle (radians) per block index. */
	TMap<int32, float> RotorCurrentSpeedByBlock;
	TMap<int32, float> RotorAngleByBlock;
};
