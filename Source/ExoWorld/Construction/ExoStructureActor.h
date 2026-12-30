// ExoWorld Stage 5 — per-structure visual actor: renders every block into UInstancedStaticMeshComponents grouped by
// (mesh, stage material) (Agent GRID). One actor per FExoStructure; no per-block actors.
//  - Progress 0     : frame ISM  (MeshCompletePath + FrameMaterialPath ghost material), no collision
//  - Progress 1..99 : partial ISM (MeshCompletePath + PartialMaterialPath grey clay),  collision on
//  - Progress 100   : complete ISM (MeshCompletePath, own PBR materials),               collision on
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Construction/ExoVehicleTypes.h"
#include "Construction/ExoJoints.h"
#include "ExoStructureActor.generated.h"

class UInstancedStaticMeshComponent;
class UStaticMeshComponent;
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
	/**
	 * Stage 5.9: client dead-reckoning target from an extended VehicleSync packet (origin + rotation + world angular velocity
	 * deg/s + linear velocity cm/s). Tick predicts target = base * integrate(vel, angVel, age) every frame and critically damps
	 * the actor transform toward it; small corrections are absorbed by the smoothing velocity, big jumps snap.
	 */
	void SetExtrapolatedMotionTarget(const FVector& Origin, const FQuat& Rotation, const FVector& LinearVelocityCmS, const FVector& AngularVelocityDegS);
	bool IsInterpolatingMotion() const { return bMotionActive; }
	/** Stage 5.9: true once the actor has a synced / smoothed frame (safe to use for camera & riders). */
	bool HasSmoothedTransform() const { return bHasMotionTarget; }
	FVector GetSmoothedOriginCm() const { return GetActorLocation(); }
	FQuat GetSmoothedRotation() const { return GetActorQuat(); }
	/** Stage 5.9: current (predicted / dead-reckoned) motion target used by the smoother — for QA traces and diagnostics. */
	FVector GetMotionTargetOriginCm() const { return MotionTargetOrigin; }
	FQuat GetMotionTargetRotation() const { return MotionTargetRotation; }
	FVector GetMotionTargetLinVelCmS() const { return MotionBaseLinVel; }
	FVector GetMotionTargetAngVelDegS() const { return MotionBaseAngVelRad * (180.0 / PI); }
	void SnapActorToTransform(const FVector& InOrigin, const FQuat& InRotation);

	/**
	 * Stage 5.6: pushes the latest vehicle telemetry (per-block wheel spin / steer / suspension travel / track rollers) from a
	 * structure snapshot to the dynamic wheel & track instances (no ISM rebuild, no visual-hash change). Called by
	 * UExoConstructionSubsystem on every vehicle tick/sync. Implemented by Agent VEH-ACTOR.
	 */
	void ApplyVehicleRuntime(const FExoStructure& S);

	/** Stage 5.6 QA: dynamic wheel + track instance counts (0 for normal bases). */
	/** Total dynamic vehicle instances: wheels + track pads + rollers + sprockets + idlers. */
	int32 GetVehicleDynamicInstanceCount() const { return Wheels.Num() + VehicleDynPads + VehicleDynRollers + VehicleDynSprockets + VehicleDynIdlers; }
	/** Number of animated wheel instances (one per complete wheel block that has its wheel mesh). */
	int32 GetVehicleWheelCount() const { return Wheels.Num(); }
	/** Number of animated track units (wheels / pads / sprocket / idler built for one complete track block). */
	int32 GetVehicleTrackCount() const { return Tracks.Num(); }

	int32 GetStructureId() const { return StructureId; }
	FBox GetWorldBounds() const { return CachedWorldBounds; }
	int32 GetInstanceCount() const { return TotalInstances; }
	/** Stage 6.0 QA: number of merged wall/floor/plate run instances (one scaled ISM instance per run; 1 = single block). */
	int32 GetMergedRunCount() const { return MergedInstances; }
	/** Stage 6.0 QA: dynamic door / garage leaf components (one per complete door block). */
	int32 GetDoorLeafCount() const { return DoorLeaves.Num(); }

	// ---- Stage 6.0 mechanisms (rotors / pistons / hinges): moving groups rendered via nested scene components
	/**
	 * Structure-local rest -> animated delta transform of the joint group the block belongs to (identity for static
	 * root blocks, non-joint blocks and structures without active joints). Includes the per-frame extrapolation/pull
	 * toward the last synced joint pose, so seats / cameras / riders can follow the moving group smoothly.
	 */
	FTransform GetJointBlockDelta(int32 BlockIndex) const;
	/** Animated delta transform of one joint group (0 = static root -> identity). */
	FTransform GetJointGroupDelta(int32 GroupIndex) const;
	/** Stage 6.0 QA: number of active moving joint groups (0 for normal structures). */
	int32 GetJointGroupCount() const { return JointGroupCount; }
	/** Stage 6.0 QA: number of joint head / piston rod instances rendered inside moving groups. */
	int32 GetJointHeadInstanceCount() const { return JointHeadInstances; }
	/** Stage 6.0 QA: group index (0 = static root) of a block in the last synced joint topology. */
	int32 GetBlockJointGroup(int32 BlockIndex) const { return BlockJointGroup.IsValidIndex(BlockIndex) ? BlockJointGroup[BlockIndex] : 0; }

private:
	UInstancedStaticMeshComponent* GetOrCreateIsm(const FString& MeshPath, const FString& MaterialPath, bool bCollision, bool bFrameStyle, bool bNoShadow = false);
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

	// ---- Stage 6.0 doors / garage doors (one movable leaf component per complete door block, actor-local pose)
	struct FDoorLeaf
	{
		int32 BlockIndex = INDEX_NONE;
		FName DefId;
		bool bGarage = false;
		/** Block min corner in structure-local cm. */
		FVector CellLocalCm = FVector::ZeroVector;
		/** Block LocalRot (yaw) around the cell min corner, same convention as the frame mesh. */
		FQuat LocalRot = FQuat::Identity;
		/** Mesh scale (CellCm / 100). */
		float Scale = 1.0f;
		/** 0 = closed (bEnabled), 1 = fully open (bEnabled == false). */
		float Open01 = 0.0f;
		float Target01 = 0.0f;
		bool bHasApplied = false;
		/** Collision currently enabled on the leaf component (only while (nearly) closed). */
		bool bCollisionOn = true;
	};
	TArray<FDoorLeaf> DoorLeaves;
	/** Runtime-created movable leaf components (kept referenced for GC). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> DoorLeafComponents;
	/** Last applied open fraction per block index (survives ISM rebuilds so a toggle animates from the current pose). */
	TMap<int32, float> DoorOpenByBlock;
	bool bDoorAnimating = false;
	/** Number of merged run instances emitted by the last SyncFromStructure. */
	int32 MergedInstances = 0;
	/** Stage 6.0: hash of the joint topology + axes the group components were built for (Axis / layout change detection). */
	uint32 LastJointTopologyHash = 0;
	/** Stage 6.0: refreshes the synced joint poses/speeds from a snapshot; false when the topology/axes changed (rebuild). */
	bool RefreshJointSyncState(const FExoStructure& S);

	// ---- Stage 5.6 vehicle parts (animated wheels + caterpillar tracks; actor-local cm, mesh scale 1)
	bool HasVehicleParts() const { return Wheels.Num() > 0 || Tracks.Num() > 0; }
	/** True when the actor has any part that must tick continuously (rotors, wheels/tracks, joints) or is interpolating. */
	bool HasAnimatedParts() const { return Rotors.Num() > 0 || Wheels.Num() > 0 || Tracks.Num() > 0 || bDoorAnimating || JointGroups.Num() > 1; }

	// ---- Stage 6.0 mechanisms (joints): per-group scene components + group ISMs
	/** One moving joint group: nested scene component (child of its parent group component) driven every frame. */
	struct FJointGroupVisual
	{
		int32 GroupIndex = 0;
		int32 ParentGroup = 0;
		int32 JointBlock = INDEX_NONE;
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		FVector PivotLocalCm = FVector::ZeroVector;
		FVector AxisLocal = FVector(1.0, 0.0, 0.0);
		/** Last synced authoritative pose (deg for rotor/hinge, cm for piston) and its speed. */
		float SyncedPos = 0.0f;
		float SyncedSpeed = 0.0f;
		/** Per-frame extrapolated / pulled pose used for rendering and seat deltas. */
		float VisualPos = 0.0f;
		USceneComponent* Comp = nullptr;
		// piston rod: instance inside a group ISM stretched along local +X with the extension
		TWeakObjectPtr<UInstancedStaticMeshComponent> RodIsm;
		int32 RodIndex = INDEX_NONE;
		FTransform RodBaseXf = FTransform::Identity;
		float RodScale = 1.0f;
	};
	/** Indexed by joint group index (size = Groups.Num(); element 0 = placeholder root). Empty / size 1 = no joints. */
	TArray<FJointGroupVisual> JointGroups;
	/** Parent-before-child update order of the joint groups. */
	TArray<int32> JointGroupOrder;
	/** Per block: innermost moving group index (0 = static root). */
	TArray<int32> BlockJointGroup;
	/** Per block: group index of the joint that the block itself is (INDEX_NONE otherwise). */
	TArray<int32> BlockJointOwnGroup;
	TArray<TObjectPtr<USceneComponent>> JointGroupComps;
	/** Group-local ISMs (destroyed and rebuilt on every SyncFromStructure that rebuilds visuals). */
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> JointGroupIsms;
	int32 JointGroupCount = 0;
	int32 JointHeadInstances = 0;
	/** Destroys all joint group components + group ISMs and clears the joint caches. */
	void ResetJointGroups();
	/** Builds the group component hierarchy, per-block group maps and joint pose baselines from a snapshot. */
	void BuildJointGroups(const FExoStructure& S);
	/** Group ISM attached to the group's scene component (same mesh / material / collision rules as GetOrCreateIsm). */
	UInstancedStaticMeshComponent* GetOrCreateJointGroupIsm(int32 GroupIndex, const FString& MeshPath, const FString& MaterialPath, bool bCollision, bool bFrameStyle, bool bNoShadow);
	/** Group transform relative to its parent group (structure-local rest coordinates). */
	FTransform ComputeJointGroupLocal(int32 GroupIndex) const;
	/** Per-frame joint pose extrapolation + scene component update + piston rod stretch. */
	void UpdateJointGroups(float Dt);

	void ResetDoorLeaves();
	void BuildDoorLeaf(int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FVector& CellLocalCm, float Scale);
	void UpdateDoorLeaves(float Dt, bool bSnap);

	struct FExoWheelInstance
	{
		int32 BlockIndex = INDEX_NONE;
		int32 InstanceIndex = INDEX_NONE;
		FName DefId;
		TWeakObjectPtr<UInstancedStaticMeshComponent> Ism;
		/** Block min corner in structure-local cm. */
		FVector CellLocalCm = FVector::ZeroVector;
		/** Physical wheel diameter D = VehicleSizeBlocks * 100 cm. */
		float DiameterCm = 100.0f;
		/** Stage 5.6 hotfix #2: block yaw (Block.LocalRot quarter turns about structure up); wheel centre = cell box centre. */
		FQuat LocalYaw = FQuat::Identity;
		/** Last applied telemetry inputs (skip redundant instance updates while nothing changed). */
		float LastAngleRad = 0.0f;
		float LastSteerDeg = 0.0f;
		float LastTravelCm = 0.0f;
		float LastRideHeightBlocks = 0.0f;
		bool bHasApplied = false;
	};
	TArray<FExoWheelInstance> Wheels;

	struct FExoTrackInstance
	{
		int32 BlockIndex = INDEX_NONE;
		FName DefId;
		/** Block min corner in structure-local cm. */
		FVector CellLocalCm = FVector::ZeroVector;
		/** Stage 5.6 hotfix #2: cell box size (LengthCm, WidthCm, 100) and block yaw; all track sub-parts pivot about CellLocalCm + SizeLocalCm * 0.5. */
		FVector SizeLocalCm = FVector(500.0, 100.0, 100.0);
		FQuat LocalYaw = FQuat::Identity;
		float LengthCm = 500.0f;
		float WidthCm = 100.0f;
		/** Pad instances: range [PadStart, PadStart + NumPads) inside the shared pad ISM (0 pads when the pad mesh is missing). */
		int32 NumPads = 0;
		int32 PadStart = 0;
		/** Roller instances: range [RollerStart, RollerStart + NumRollers) inside the shared roller ISM. */
		int32 NumRollers = 0;
		int32 RollerStart = 0;
		/** Instance indices inside the shared sprocket / idler ISMs (INDEX_NONE when the mesh is missing). */
		int32 SprocketIndex = INDEX_NONE;
		int32 IdlerIndex = INDEX_NONE;
		TWeakObjectPtr<UInstancedStaticMeshComponent> PadIsm;
		TWeakObjectPtr<UInstancedStaticMeshComponent> RollerIsm;
		TWeakObjectPtr<UInstancedStaticMeshComponent> SprocketIsm;
		TWeakObjectPtr<UInstancedStaticMeshComponent> IdlerIsm;
		/** Last applied telemetry inputs (a track whose inputs did not change is skipped). */
		float LastAngleRad = 0.0f;
		float LastRollerTravelCm[ExoVeh::MaxTrackRollers] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		/** Stage 5.9.4: housing / frame mesh instance (dynamic, moved together with the belt by RideHeight). */
		TWeakObjectPtr<UInstancedStaticMeshComponent> FrameIsm;
		int32 FrameIndex = INDEX_NONE;
		float LastRideHeightBlocks = 0.0f;
		bool bHasApplied = false;
	};
	TArray<FExoTrackInstance> Tracks;

	/** Telemetry + settings cache per vehicle block index (copied in ApplyVehicleRuntime; never rebuilt by it). */
	struct FExoVehicleRuntime
	{
		FExoVehicleSettings Settings;
		FExoVehicleBlockState State;
	};
	TMap<int32, FExoVehicleRuntime> VehicleRuntimeByBlock;

	/** Counters refreshed on every ISM rebuild (for the build log + QA getters). */
	int32 VehicleDynPads = 0;
	int32 VehicleDynRollers = 0;
	int32 VehicleDynSprockets = 0;
	int32 VehicleDynIdlers = 0;

	/** Paths already reported as missing (log once per actor). */
	TSet<FString> MissingVehicleMeshLogged;

	// ---- Stage 5.4 dynamic structure motion interpolation
	FVector MotionTargetOrigin = FVector::ZeroVector;
	FQuat MotionTargetRotation = FQuat::Identity;
	bool bHasMotionTarget = false;
	bool bMotionActive = false;
	float MotionLinearSpeedCmS = 0.0f;
	float MotionAngularSpeedDegS = 0.0f;
	/** Stage 5.8 critically damped motion smoothing state (cm/s and world rotation vector rate rad/s) for jitter-free presentation. */
	FVector MotionSmoothVel = FVector::ZeroVector;
	FVector MotionRotVel = FVector::ZeroVector;
	/** Stage 5.9: world time of the last ApplyVehicleRuntime telemetry push (wheel angles are integrated between pushes). */
	double VehicleRuntimeStampTime = 0.0;
	/** Stage 5.9 dead-reckoning base: target = Base * integrate(Vel, AngVel, age) evaluated every Tick. */
	FVector MotionBaseOrigin = FVector::ZeroVector;
	FQuat MotionBaseRotation = FQuat::Identity;
	FVector MotionBaseLinVel = FVector::ZeroVector;
	FVector MotionBaseAngVelRad = FVector::ZeroVector;
	double MotionBaseTime = 0.0;
	bool bMotionExtrapolate = false;
	/** Per-block target angular speed (rad/s) refreshed on EVERY SyncFromStructure (even when the visual hash matches). */
	TMap<int32, float> RotorTargetSpeedByBlock;
	/** Smoothed current angular speed (rad/s) and accumulated spin angle (radians) per block index. */
	TMap<int32, float> RotorCurrentSpeedByBlock;
	TMap<int32, float> RotorAngleByBlock;

	// ---- Stage 5.6 vehicle dynamic-part helpers (ExoStructureActor.cpp)
	/** True when the mesh exists (cached); logs "ExoVehActor: missing mesh ..." once per path and returns false otherwise. */
	bool HasVehicleMesh(const FString& MeshPath);
	/** Drops wheel/track instance lists, counters and cached meshes (ISMs are cleared by the caller). */
	void ResetVehicleDynamicParts();
	/** Adds one dynamic wheel instance (mesh Def.MeshCompletePath = SM_Con_wheel_*) for a complete wheel block. */
	void BuildWheelInstance(int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FVector& CellLocalCm, int32& OutMissingMeshes);
	/** Adds pads, rollers, sprocket and idler instances for one complete track block. */
	void BuildTrackInstance(int32 BlockIdx, const FExoBlockInstance& Block, const FExoBlockDef& Def, const FVector& CellLocalCm, int32& OutMissingMeshes);
	/** Pushes the cached telemetry into the wheel / track ISM instances (skips parts whose inputs did not change). */
	void UpdateVehicleDynamicTransforms();
};
