// ExoWorld Stage 6.0 — mechanisms (Agent MECH-JOINTS): rotors, pistons, hinges.
// Pure topology + kinematic solver + settings helpers + vehicle steering assist + selftests.
// Shared contract: PANEL-3D (UI), BLOCK-GEN (block defs mech_rotor / mech_piston / mech_hinge) and the integrator.
// Plain C++ only (no UObject / reflection): this header is included by ExoConstructionTypes.h before FExoBlockInstance.
#pragma once

#include "CoreMinimal.h"

enum class EExoBlockFamily : uint8;
struct FExoBlockDef;
struct FExoBlockInstance;
struct FExoStructure;

/** Stage 6.0: per-block mechanism settings (persisted in the structure snapshot / save; plain data). */
struct FExoJointSettings
{
	/** Rotor: 0 = Spin (continuous rotation at TargetSpeedDegS), 1 = Angle (hold TargetAngleDeg). Unused for hinge / piston (0). */
	uint8 Mode = 0;
	/** Rotor Spin mode signed target angular speed, -360..+360 deg/s (default 60; RPM = deg/s / 6). Also the rotor Angle-mode speed cap candidate. */
	float TargetSpeedDegS = 60.0f;
	/** Rotor angular acceleration / braking, 20..720 deg/s^2 (default 180). */
	float AccelDegS2 = 180.0f;
	/** Rotor Angle mode target, -3600..+3600 deg; Hinge target angle, -90..+90 deg (default 0). */
	float TargetAngleDeg = 0.0f;
	/** Max rotation speed for the Hinge and the Rotor Angle mode, 5..180 deg/s (default 45). */
	float SpeedDegS = 45.0f;
	/** Hinge rotation axis in block-local space: 0 = X, 1 = Y (default), 2 = Z. Rotated by the block LocalRot into structure axes. */
	uint8 Axis = 1;
	/** Piston maximum stroke, 50..600 cm (default 200). */
	float MaxExtensionCm = 200.0f;
	/** Piston target stroke, 0..MaxExtensionCm (default 0). */
	float TargetExtensionCm = 0.0f;
	/** Piston extension speed, 2..100 cm/s (default 20). */
	float ExtendSpeedCmS = 20.0f;
	/** Hinge only: 1 = steering actuator ("рулевой шарнир"): vehicle steering input (A/D) drives the hinge angle. Default 0. */
	uint8 SteerActuator = 0;
	/** Hinge steering actuator max deflection, 10..60 deg (default 30). */
	float SteerMaxDeg = 30.0f;
};

/** Stage 6.0: per-block joint runtime state (server authority; synced / saved so the pose restores). */
struct FExoJointState
{
	float AngleDeg = 0.0f;          // Rotor / Hinge current angle (deg; + = right-handed about the structure-local group axis)
	float AngularSpeedDegS = 0.0f;  // signed current angular speed (deg/s)
	float ExtensionCm = 0.0f;       // Piston current stroke (cm, 0..MaxExtensionCm)
	float ExtensionSpeedCmS = 0.0f; // signed piston rod speed (cm/s)
	uint8 bMoving = 0;              // 1 = angle / extension / speeds still changing
	uint8 bFlip = 0;                // 1 = the moving side is the joint's B side (not the +X head side); derived from the graph
	uint8 bHasHead = 0;             // 1 = both sides exist and the joint splits the structure; derived from the graph
	float MovingMassKg = 0.0f;      // lighter (moving) side mass kg; derived from the graph
	float BaseMassKg = 0.0f;        // heavier (stationary) side mass kg; derived from the graph
};

namespace ExoJoints
{
	using ::FExoJointSettings;
	using ::FExoJointState;

	enum class EExoJointKind : uint8 { None = 0, Rotor = 1, Piston = 2, Hinge = 3 };

	/** Field ids for SetJointField requests / UI sliders. */
	enum class EExoJointField : uint8
	{
		Mode = 0,           // rotor 0 Spin / 1 Angle (discrete)
		TargetSpeedDegS,    // rotor signed target angular speed
		AccelDegS2,         // rotor angular acceleration
		TargetAngleDeg,     // rotor angle target / hinge target angle
		SpeedDegS,          // hinge / rotor angle-mode max speed
		Axis,               // hinge axis 0 X / 1 Y / 2 Z (discrete)
		MaxExtensionCm,     // piston max stroke
		TargetExtensionCm,  // piston target stroke
		ExtendSpeedCmS,     // piston speed
		SteerActuator,      // hinge steering actuator 0/1 (discrete)
		SteerMaxDeg,        // hinge steering max deflection
		Count
	};

	// ------------------------------------------------------------------ tuning constants (see Docs/STAGE_6_MECH_JOINTS.md)
	constexpr float MinRotSpeedDegS = -360.0f;
	constexpr float MaxRotSpeedDegS = 360.0f;
	constexpr float MinAccelDegS2 = 20.0f;
	constexpr float MaxAccelDegS2 = 720.0f;
	constexpr float MinHingeAngleDeg = -90.0f;
	constexpr float MaxHingeAngleDeg = 90.0f;
	constexpr float MinRotorAngleDeg = -3600.0f;
	constexpr float MaxRotorAngleDeg = 3600.0f;
	constexpr float MinSpeedDegS = 5.0f;
	constexpr float MaxSpeedDegS = 180.0f;
	constexpr float MinMaxExtensionCm = 50.0f;
	constexpr float MaxMaxExtensionCm = 600.0f;
	constexpr float MinExtendSpeedCmS = 2.0f;
	constexpr float MaxExtendSpeedCmS = 100.0f;
	constexpr float MinSteerMaxDeg = 10.0f;
	constexpr float MaxSteerMaxDeg = 60.0f;
	/** Server joint simulation rate (Hz) and StructureSync throttle while a joint moves (s). */
	constexpr float JointTickHz = 20.0f;
	constexpr float JointSyncIntervalSec = 0.1f;
	/** Hinge / piston acceleration factor: accel = factor * max speed (reaches full speed in 0.25 s). */
	constexpr float HingeAccelFactor = 4.0f;
	/** Steering hinge: max effective steering offset injected into vehicle wheels (deg, same cap as wheel MaxSteerDeg). */
	constexpr float MaxSteerAssistDeg = 45.0f;

	// ------------------------------------------------------------------ geometry / mesh conventions (hardcoded for the actor)
	// Every cell-space pivot (0,0,0) = cell min corner. All joint blocks have their acting axis along block-local +X through the
	// block centre (the head side is the +X face); the hinge rotates about the selected block-local axis (default +Y).
	//  - base / housing : Def.MeshCompletePath (SM_Con_mech_rotor / SM_Con_mech_piston / SM_Con_mech_hinge) at the block cell.
	//  - rotor head     : SM_Con_mech_rotor_head,  pivot at the cell centre (50,50,50), spin axis local +X; rotates with the
	//                     moving group of the rotor.
	//  - hinge head     : SM_Con_mech_hinge_head,  pivot at the cell centre, rotates about the selected axis; rotates with the
	//                     moving group of the hinge.
	//  - piston rod     : SM_Con_mech_rod, pivot at its base end centred (Y=50, Z=50), 100 cm along +X; place at block-local
	//                     (100,50,50) and scale X = max(ExtensionCm / 100, 0.01). It translates with the moving group of the piston.
	inline constexpr const TCHAR* RotorHeadMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_rotor_head");
	inline constexpr const TCHAR* HingeHeadMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_hinge_head");
	inline constexpr const TCHAR* PistonRodMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_rod");
	inline constexpr const TCHAR* RotorBaseMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_rotor");
	inline constexpr const TCHAR* PistonBaseMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_piston");
	inline constexpr const TCHAR* HingeBaseMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_mech_hinge");
	/** Piston rod rest offset from the cell min corner (block-local cm) and the rod mesh unit length (cm). */
	inline constexpr float PistonRodBaseOffsetXCm = 100.0f;
	inline constexpr float PistonRodUnitLengthCm = 100.0f;

	// ------------------------------------------------------------------ topology graph
	/**
	 * One moving group of a structure. Group 0 is the static root (JointBlock = INDEX_NONE, identity transform).
	 * Every active complete joint block creates exactly one moving group (index = MovingGroup = its own index).
	 * Nested joints: a joint whose own block lies in the moving side of another joint becomes its child group.
	 */
	struct FExoJointGroup
	{
		int32 JointBlock = INDEX_NONE;     // block index of the joint block that drives this group (INDEX_NONE for the root)
		int32 ParentGroup = 0;             // parent group index (0 = static root)
		int32 MovingGroup = 0;             // this group's index (same as the index in FExoJointGraph::Groups)
		EExoJointKind Kind = EExoJointKind::None;
		bool bFlip = false;                // true = the moving side is the joint's B side (other 5 faces), false = +X head side
		bool bHasHead = false;             // true = both sides exist (active joint)
		FVector PivotLocalCm = FVector::ZeroVector; // rest pivot in structure-local cm (rotor / hinge = block centre; piston = rod base)
		FVector AxisLocal = FVector(1.0, 0.0, 0.0); // rest acting axis in structure-local space (unit): rotor +X, hinge selected axis, piston +X
		TArray<int32> MovingBlocks;        // every block moved by this joint (whole subtree, sorted by block index)
		TArray<int32> OwnBlocks;           // blocks directly in this group (MovingBlocks minus the child groups' MovingBlocks)
		TArray<int32> ChildGroups;         // direct child group indices
		float MovingMassKg = 0.0f;         // mass of the moving side (blocks + their inventory contents)
		float BaseMassKg = 0.0f;           // mass of the stationary side
	};

	struct FExoJointGraph
	{
		TArray<FExoJointGroup> Groups;     // Groups[0] = static root; Groups[1..] = one per active joint (ordered by joint block index)
		TArray<int32> BlockJoint;          // per block: group index of the joint (INDEX_NONE when not a joint block)
		TArray<int32> BlockGroup;          // per block: innermost moving group (0 = static root)
		TArray<int32> InactiveJoints;      // complete joint blocks without two sides (no head / no base) -> no movement
		bool bHasActiveJoint = false;

		int32 FindGroupForJoint(int32 JointBlockIndex) const
		{
			return BlockJoint.IsValidIndex(JointBlockIndex) ? BlockJoint[JointBlockIndex] : INDEX_NONE;
		}
		/** True when BlockIndex is in the moving subtree of GroupIndex (the joint's whole MovingBlocks). */
		EXOWORLD_API bool IsBlockInGroupSubtree(int32 BlockIndex, int32 GroupIndex) const;
	};

	/** Def lookup used by the pure topology / simulation functions (default: ExoBlocks::Find + self-test defs). */
	using FDefLookup = TFunction<const FExoBlockDef*(const FExoBlockInstance& Block)>;

	// ------------------------------------------------------------------ family / kind
	EXOWORLD_API EExoJointKind KindForFamily(EExoBlockFamily Family);
	EXOWORLD_API bool IsJointFamily(EExoBlockFamily Family);

	// ------------------------------------------------------------------ def lookup
	/** ExoBlocks::Find(Id); self-test synthetic defs registered with RegisterTestDef as fallback. */
	EXOWORLD_API const FExoBlockDef* ResolveDef(FName Id);
	/** Self-tests only: registers a synthetic block def (never touches the real registry). */
	EXOWORLD_API void RegisterTestDef(FName Id, EExoBlockFamily Family, float MassKg, FIntVector SizeCellsBig = FIntVector(1, 1, 1), FIntVector SizeCellsSmall = FIntVector(4, 4, 4));
	EXOWORLD_API void ClearTestDefs();

	// ------------------------------------------------------------------ settings helpers (UI sliders / requests / persistence)
	EXOWORLD_API const TCHAR* FieldLabel(EExoJointField Field, bool bRu);
	/** Slider bounds + step (kind-agnostic; TargetAngleDeg reports the rotor range -3600..3600, ClampField narrows hinges to +-90). */
	EXOWORLD_API void FieldRange(EExoJointField Field, float& OutMin, float& OutMax, float& OutStep);
	EXOWORLD_API bool IsDiscreteField(EExoJointField Field);
	/** True when the field is meaningful for the joint kind (Mode/TargetSpeed/Accel: rotor only; Axis/Steer*: hinge only; ext*: piston only). */
	EXOWORLD_API bool IsFieldApplicable(EExoJointKind Kind, EExoJointField Field);
	/** Clamps Value into the legal range for Field (TargetExtensionCm is clamped to [0, Settings.MaxExtensionCm]). */
	EXOWORLD_API float ClampField(EExoJointField Field, float Value, const FExoJointSettings& Settings);
	/** Human readable value for the UI (RU / EN). */
	EXOWORLD_API FString FormatValue(EExoJointField Field, const FExoJointSettings& Settings, bool bRu);
	/** Resets every setting to the documented default (60 deg/s, 180 deg/s^2, 45 deg/s, Axis Y, 200/0/20 cm, steer off / 30 deg, Mode 0). */
	EXOWORLD_API void ApplyDefaultSettings(EExoJointKind Kind, FExoJointSettings& OutSettings);
	/** Clamps every applicable field of a joint kind in place (corrupt saves / requests); N/A fields keep their values. */
	EXOWORLD_API void ClampSettings(EExoJointKind Kind, FExoJointSettings& InOut);
	/** Generic (kind-agnostic clamp, TargetExtensionCm uses Settings.MaxExtensionCm) field read / write. */
	EXOWORLD_API float GetField(EExoJointField Field, const FExoJointSettings& Settings);
	EXOWORLD_API void SetField(EExoJointField Field, float Value, FExoJointSettings& InOut);
	/** Clamps a runtime state against its block kind / settings (after load or sync). */
	EXOWORLD_API void ClampState(EExoJointKind Kind, const FExoJointSettings& Settings, FExoJointState& InOut);

	// ------------------------------------------------------------------ topology
	/**
	 * Builds the joint graph of a structure (pure, deterministic). Complete blocks of family Rotor / Piston / Hinge are joints.
	 * For each joint block J: remove J from the block face-adjacency graph; the blocks reachable from J's +X face neighbours
	 * (local +X rotated by LocalRot) are side A, the blocks reachable from J's other neighbours (not already in A) are side B.
	 * Missing side -> inactive joint (no movement). The lighter side (block mass + inventory mass) moves; bFlip when B is
	 * lighter. Nested joints: a joint whose own block lies in the moving side of K is a child of K (innermost K).
	 */
	EXOWORLD_API void BuildGraph(const FExoStructure& S, FExoJointGraph& OutGraph);
	EXOWORLD_API void BuildGraph(const FExoStructure& S, const FDefLookup& Lookup, FExoJointGraph& OutGraph);

	// ------------------------------------------------------------------ transforms (structure-local rest -> animated, cm)
	/**
	 * Pure group-local rigid transform from the group kind, rest pivot, rest axis and current pose value
	 * (deg for rotor / hinge, cm for piston), expressed in the parent group's rest frame:
	 *   Rotor / Hinge: rotation by Pos about AxisLocal through PivotLocalCm  -> FTransform(R, P - R*P)
	 *   Piston:        translation along AxisLocal by max(Pos, 0)
	 * Shared by GetGroupLocalTransform (API / seats) and AExoStructureActor's per-group scene component so the rendered
	 * group pose is exactly what the solver/API math defines.
	 */
	EXOWORLD_API FTransform ComputeGroupLocalTransform(EExoJointKind Kind, const FVector& PivotLocalCm, const FVector& AxisLocal, float Pos);
	/** Rigid transform of group GroupIndex relative to its parent group, expressed in structure-local rest coordinates. */
	EXOWORLD_API FTransform GetGroupLocalTransform(const FExoStructure& S, const FExoJointGraph& Graph, int32 GroupIndex);
	/** Composed transform of group GroupIndex: rest structure-local point -> animated structure-local point. */
	EXOWORLD_API FTransform GetGroupDeltaTransform(const FExoStructure& S, const FExoJointGraph& Graph, int32 GroupIndex);
	/** Transform delta of the block's group (identity for static root blocks). */
	EXOWORLD_API FTransform GetBlockJointTransform(const FExoStructure& S, const FExoJointGraph& Graph, int32 BlockIndex);
	/** Convenience: builds the graph and returns the block's delta in OutDelta; true when the block is in a moving group. */
	EXOWORLD_API bool GetBlockJointTransform(const FExoStructure& S, int32 BlockIndex, FTransform& OutDelta);

	// ------------------------------------------------------------------ simulation (server authority; deterministic)
	/** True when S has at least one complete block of family Rotor / Piston / Hinge. */
	EXOWORLD_API bool StructureHasCompleteJoint(const FExoStructure& S);
	/** Cheap hash of everything that affects BuildGraph (blocks, rotations, progress, joint Axis, inventories, Version). */
	EXOWORLD_API uint32 JointTopologySignature(const FExoStructure& S);
	/**
	 * Advances every joint state by Dt (s, clamped 5..250 ms):
	 *  - Rotor Spin: angular speed accelerates toward TargetSpeedDegS at AccelDegS2; angle accumulates (wrapped to [-180,180)).
	 *  - Rotor Angle: trapezoidal move to TargetAngleDeg (max speed SpeedDegS, accel AccelDegS2, no overshoot; angle in +-3600).
	 *  - Hinge: trapezoidal move to TargetAngleDeg clamped +-90 (max speed SpeedDegS, accel 4*SpeedDegS). With SteerActuator=1 and
	 *    bDriverSteers the target is the steering override instead: -SteerInput * SteerMaxDeg * sign(AxisLocal.Z) (steer +1 = left
	 *    for an up-pointing axis), clamped +-90. Without a driver the manual TargetAngleDeg is used.
	 *  - Piston: moves ExtensionCm toward clamp(TargetExtensionCm, 0, MaxExtensionCm) at ExtendSpeedCmS (constant speed, stops exactly).
	 * Also refreshes derived fields (bHasHead / bFlip / MovingMassKg / BaseMassKg / bMoving) for every joint block.
	 * Returns true when any joint state changed noticeably.
	 */
	EXOWORLD_API bool TickStructure(FExoStructure& S, float Dt, bool bDriverSteers, float SteerInput, const FExoJointGraph* GraphOrNull = nullptr);
	EXOWORLD_API bool TickStructure(FExoStructure& S, float Dt, bool bDriverSteers, float SteerInput, const FDefLookup& Lookup, const FExoJointGraph* GraphOrNull = nullptr);

	// ------------------------------------------------------------------ vehicle integration
	/**
	 * Pragmatic articulated steering: for every active Hinge with SteerActuator=1 returns the effective steering offset (deg,
	 * + = left) for each Wheel / Track block inside the hinge's moving group: Offset = -AngleDeg * AxisLocal.Z. The vehicle
	 * physics adds this offset to the wheel steer angle (fixed-steer wheels on the hinge turn with it), so a rover with a
	 * steering hinge on the front axle turns under A/D. Sign: steer +1 (left) -> hinge target negative about +Z -> offset > 0.
	 */
	EXOWORLD_API void ComputeSteerAssist(const FExoStructure& S, TMap<int32, float>& OutOffsetDegByBlock);
	EXOWORLD_API void ComputeSteerAssist(const FExoStructure& S, const FExoJointGraph& Graph, TMap<int32, float>& OutOffsetDegByBlock);
	EXOWORLD_API void ComputeSteerAssist(const FExoStructure& S, const FDefLookup& Lookup, const FExoJointGraph* GraphOrNull, TMap<int32, float>& OutOffsetDegByBlock);

	// ------------------------------------------------------------------ selftests (pure, wired into ExoSelfTest commandlet)
	EXOWORLD_API bool SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

// Both ExoJoints::EExoJointField and plain EExoJointField spellings are valid (contract convenience).
using ExoJoints::EExoJointKind;
using ExoJoints::EExoJointField;
