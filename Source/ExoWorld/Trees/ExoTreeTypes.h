#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "Networking/ExoVegEvents.h"
#include "ExoTreeTypes.generated.h"

/**
 * STAGE 4 — Black Alder tree system (Agent ALDER).
 *
 * This module is self-contained: it replaces the Stage 2 procedural / Frostscape tree layer with
 * the Black Alder pack (/Game/BlackAlder: SM_BlackAlder_{Forest,Field,Sapling}_NN + SimpleWind
 * materials) and a brand new chopping / felling system.
 *
 *  - Placement is a pure deterministic function of (WorldSeed, tree chunk XY) -> FExoTreeGenEntry.
 *  - Undamaged standing trees are rendered by HISM components in AExoTreeWorldActor.
 *  - Trees that were hit (Damaged / Falling / Felled) are represented by an AExoAlderActor
 *    (mesh + procedural V-notch + shake + animated hinge fall + resting log).
 *  - Server-authoritative state is kept in FExoTreeMod records on UExoTreeSubsystem, persisted to
 *    Saved/WorldSaves/<slot>/trees.exot and replicated through FExoTreeNetEvent.
 */

/** Alder growth form: forest (tall closed-canopy), field (open-grown wide crown), sapling (young). */
UENUM()
enum class EExoTreeCategory : uint8
{
	Forest = 0,
	Field = 1,
	Sapling = 2
};

/** Runtime state of one Black Alder tree. Monotonic: Standing < Damaged < Felled. */
UENUM()
enum class EExoTreeState : uint8
{
	Standing = 0,
	Damaged = 1,
	/** Reserved for the short server-side fall window (recorded mods go straight to Felled). */
	Falling = 2,
	Felled = 3,
	/** Felled trunk fully harvested with F: the log actor is gone; only the stick pile remains. */
	Harvested = 4
};

/** Event kinds carried by FExoTreeNetEvent. */
UENUM()
enum class EExoTreeEventType : uint8
{
	Damage = 1,
	Fell = 2,
	Settled = 3,
	/** One log harvested from a felled trunk (LogsRemaining was decremented). */
	Harvest = 4,
	/** Last log harvested: the trunk actor disappears and the stick pile is left behind. */
	Harvested = 5
};

/**
 * Compact replicated tree event. Live events (Flags bit 0 clear) trigger hit effects / fall
 * animation on clients; replay events (Flags bit 0 set: sync snapshot, late join) place the
 * authoritative damage/felled state silently.
 */
USTRUCT()
struct FExoTreeNetEvent
{
	GENERATED_BODY()

	UPROPERTY()
	uint64 TreeId = 0;

	/** EExoTreeEventType */
	UPROPERTY()
	uint8 Type = 0;

	UPROPERTY()
	uint8 Variant = 0;

	/** Damage visual stage 0..4 (or logs remaining for Harvest / Harvested events). */
	UPROPERTY()
	uint8 Stage = 0;

	/** Logs left on a felled trunk (Harvest / Harvested / Fell events). */
	UPROPERTY()
	uint8 LogsRemaining = 0;

	UPROPERTY()
	uint8 LogsTotal = 0;

	/** Bit 0: silent replay (no animation / effects). Bit 1: Rest* fields are valid. */
	UPROPERTY()
	uint8 Flags = 0;

	UPROPERTY()
	float Health = 0.0f;

	UPROPERTY()
	float MaxHealth = 0.0f;

	/** Height of the chop above the tree base, cm (local to the tree, clamped 20..170). */
	UPROPERTY()
	float HitZ = 0.0f;

	/** World yaw from the trunk axis towards the hit point (the attacker side). */
	UPROPERTY()
	float HitYaw = 0.0f;

	/** World yaw of the horizontal fall direction. */
	UPROPERTY()
	float FallYaw = 0.0f;

	/** Base yaw of the tree mesh, degrees. */
	UPROPERTY()
	float Yaw = 0.0f;

	UPROPERTY()
	float Scale = 1.0f;

	/** Terrain contact point of the base (world cm). */
	UPROPERTY()
	FVector_NetQuantize BasePos = FVector::ZeroVector;

	/** Resting transform of the felled trunk (valid when Flags bit 1 is set). */
	UPROPERTY()
	FVector_NetQuantize RestLoc = FVector::ZeroVector;

	UPROPERTY()
	FRotator RestRot = FRotator::ZeroRotator;

	bool IsSilent() const { return (Flags & 1) != 0; }
	bool HasRest() const { return (Flags & 2) != 0; }
	void SetSilent(bool bSilent) { Flags = bSilent ? (Flags | 1) : (Flags & ~1); }
	void SetRest(const FVector& Loc, const FRotator& Rot)
	{
		RestLoc = Loc;
		RestRot = Rot;
		Flags |= 2;
	}
};

/** Persistent per-tree delta record (Damaged / Felled). Keyed by TreeId; survives chunk unload. */
struct FExoTreeMod
{
	uint64 TreeId = 0;
	uint8 Variant = 0;
	EExoTreeState State = EExoTreeState::Standing;
	float Health = 0.0f;
	float MaxHealth = 0.0f;
	uint8 Stage = 0;
	/** Last chop height above base, cm. */
	float HitZ = 0.0f;
	/** World yaw from the trunk axis towards the last hit point. */
	float HitYaw = 0.0f;
	float FallYaw = 0.0f;
	bool bHasRest = false;
	FVector RestLoc = FVector::ZeroVector;
	FRotator RestRot = FRotator::ZeroRotator;
	/** Harvestable logs on a felled trunk (F harvest, one log per action). */
	uint8 LogsRemaining = 0;
	uint8 LogsTotal = 0;
	/** True once the stick pile left after the last log was picked up. */
	bool bPileLooted = false;
	/** Cached deterministic spawn fields (needed by persistence / late-join sync without the chunk). */
	FVector BasePos = FVector::ZeroVector;
	float Yaw = 0.0f;
	float Scale = 1.0f;
};

/** Read-only runtime info about a loaded tree (HUD / debug / QA / tests). */
struct FExoTreeInfo
{
	uint64 Id = 0;
	uint8 Variant = 0;
	EExoTreeState State = EExoTreeState::Standing;
	FIntPoint ChunkCoord = FIntPoint(0, 0);
	FVector BasePositionCm = FVector::ZeroVector;
	float YawDegrees = 0.0f;
	float Scale = 1.0f;
	float HeightCm = 1000.0f;
	float TrunkRadiusCm = 20.0f;
	float CrownRadiusCm = 200.0f;
	float Health = 100.0f;
	float MaxHealth = 100.0f;
	uint8 DamageStage = 0;
	float LastHitZ = 0.0f;
	float LastHitYaw = 0.0f;
	float FallYaw = 0.0f;
	bool bHasRest = false;
	FVector RestLoc = FVector::ZeroVector;
	FRotator RestRot = FRotator::ZeroRotator;
	/** Logs still harvestable from the felled trunk (F) and the original total. */
	uint8 LogsRemaining = 0;
	uint8 LogsTotal = 0;
	/** True once the server-side fall animation reached the resting pose (or the tree was synced as felled). */
	bool bFelledSettled = false;
};

/** Deterministic generated tree (before any runtime modification). */
struct FExoTreeGenEntry
{
	uint64 Id = 0;
	uint8 Variant = 0;
	FVector Pos = FVector::ZeroVector;
	float Yaw = 0.0f;
	float Scale = 1.0f;
	float HeightCm = 0.0f;
	float TrunkRadiusCm = 0.0f;
	float MaxHealth = 100.0f;
	/** 0..1 local grove density used by the generator (debug / tests). */
	float Grove = 0.0f;
	/** Bit 0: water within 14 m, bit 1: water within 26 m, bit 2: lowland wet grove. */
	uint8 Flags = 0;
};

/** Aggregate subsystem statistics (toasts / debug / docs). */
struct FExoTreeStats
{
	bool bInitialized = false;
	bool bAuthoritative = false;
	uint32 Seed = 0;
	int32 LoadedChunks = 0;
	int32 PendingChunks = 0;
	int32 TreesLoaded = 0;
	int32 StandingTrees = 0;
	int32 DamagedTrees = 0;
	int32 FelledTrees = 0;
	int32 HarvestedTrees = 0;
	int32 HismInstances = 0;
	int32 LogsHarvested = 0;
	int32 CollidersActive = 0;
	int32 ActiveActors = 0;
	int32 FallingActors = 0;
	int32 ModifiedRecords = 0;
	int32 WoodGrantedTotal = 0;
	int32 LastWoodYield = 0;
	int32 SyncEventsSent = 0;
	double LastChunkGenMs = 0.0;
	double AvgChunkGenMs = 0.0;
	double LastStreamTickMs = 0.0;
};

namespace ExoTreeIds
{
	FORCEINLINE uint64 Mix64(uint64 X)
	{
		X ^= X >> 33;
		X *= 0xff51afd7ed558ccdULL;
		X ^= X >> 33;
		X *= 0xc4ceb9fe1a85ec53ULL;
		X ^= X >> 33;
		return X;
	}

	/** Stable 64-bit tree id from (seed, world cell, variant). Never 0. */
	FORCEINLINE uint64 MakeTreeId(uint32 Seed, int32 CellX, int32 CellY, uint8 Variant, int32 Salt = 0)
	{
		uint64 H = 1469598103934665603ULL;
		H = Mix64(H ^ (static_cast<uint64>(Seed) + 0x9e3779b97f4a7c15ULL));
		H = Mix64(H ^ (static_cast<uint64>(static_cast<uint32>(CellX)) | (static_cast<uint64>(static_cast<uint32>(CellY)) << 32)));
		H = Mix64(H ^ (static_cast<uint64>(Variant) | (static_cast<uint64>(static_cast<uint32>(Salt)) << 16)));
		// Reserve the low bit pattern for the runtime: never return 0.
		return H == 0 ? 1 : H;
	}
}

/**
 * Pure tree math shared by the subsystem, the Alder actor and the self-test.
 * All heights are relative to the tree base, all distances in cm, world Z up.
 */
namespace ExoTreeMath
{
	struct FTrunkHit
	{
		float T = 0.0f;
		FVector Point = FVector::ZeroVector;
		FVector Normal = FVector::UpVector;
	};

	/** Exact ray vs finite vertical cylinder: LowZRel..HighZRel are heights above BasePos.Z. */
	EXOWORLD_API bool RayVsTrunk(const FVector& Origin, const FVector& Dir, const FVector& BasePos, float Radius, float LowZRel, float HighZRel, float MaxDist, FTrunkHit& OutHit);

	/**
	 * Aim assist: true when the ray passes within AimAssistRadius (horizontal distance) of the
	 * trunk axis at a height between base + MinZRel and base + MaxZRel and the closest approach
	 * lies within MaxDist. OutHit is the point on the near trunk surface facing the origin.
	 */
	EXOWORLD_API bool AimAssistTrunk(const FVector& Origin, const FVector& Dir, const FVector& BasePos, float Radius, float MinZRel, float MaxZRel, float MaxDist, float AimAssistRadius, float& OutT, FTrunkHit& OutHit);

	/** Height of the mesh origin above the pivot; sink at rest (cm). */
	constexpr float RestSinkCm = 6.0f;

	/**
	 * Rest transform of a felled tree lying along FallYawDegrees. GroundAt(AlongCm) returns the
	 * terrain height (world Z, cm) at Base + FallDir * AlongCm. The trunk is hinged at
	 * PivotZ = 0.75 * TrunkRadius, tilts to follow the sampled ground profile (up to ~22 deg up /
	 * ~13 deg down) and is sunk RestSinkCm into the soil.
	 */
	EXOWORLD_API void ComputeRestPose(const FVector& BasePos, float FallYawDegrees, float HeightCm, float TrunkRadiusCm, TFunctionRef<float(float AlongCm)> GroundAt, FVector& OutLoc, FRotator& OutRot);

	/**
	 * Fall animation pose at progress U in [0,1]: rotate about the ground hinge by
	 * ThetaRest * U^EaseExp. At U == 1 the pose equals the rest pose computed by ComputeRestPose
	 * for the same ground (the sink eases in over the last 30 % of the fall).
	 */
	EXOWORLD_API void ComputeFallPose(const FVector& BasePos, float FallYawDegrees, float TrunkRadiusCm, float ThetaRestDeg, float U, float EaseExp, FVector& OutLoc, FRotator& OutRot);

	/** Theta (degrees) of a rest rotation produced by ComputeRestPose (angle between local +Z and world +Z). */
	EXOWORLD_API float ThetaFromRestRotation(const FRotator& RestRot);

	/** Fall duration seconds for a tree of HeightCm (accelerating hinge fall, 1.5..2.8 s). */
	EXOWORLD_API float FallDurationSeconds(float HeightCm);

	// ---- Stage 5.3: standing tree pose (identical to the HISM instance transform) ----

	/** Spawn rotation of a standing tree: yaw only, pitch = roll = 0 (== HISM instance rotation). */
	EXOWORLD_API FRotator StandingRotation(float TreeYawDeg);

	/**
	 * World rotation of a standing tree with a cosmetic tilt applied in TREE-LOCAL space:
	 * Q_world = Q_yaw * Q_tilt(LocalAxis, AngleRad). AngleRad == 0 returns StandingRotation exactly,
	 * and any nonzero angle is a pure tilt about the local pivot (the tree never spins about world Z).
	 */
	EXOWORLD_API FRotator StandingTiltedRotation(float TreeYawDeg, const FVector& LocalAxis, float AngleRad);

	/**
	 * Local-space (tree-space) horizontal axis for the hit shake: rotating the trunk by a positive
	 * angle about it tips the top away from an attacker standing at HitYawWorldDeg.
	 */
	EXOWORLD_API FVector StandingShakeAxisLocal(float TreeYawDeg, float HitYawWorldDeg);
}
