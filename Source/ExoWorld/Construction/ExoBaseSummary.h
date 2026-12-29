// ExoWorld Stage 5.2 — base summary API, permissions helpers, respawn / spawn options, player list (Agent BACKEND).
// Pure-ish helpers over the shared construction snapshot so the server request handlers, the UI and the selftests
// all exercise the same code paths.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"
#include "ExoBaseSummary.generated.h"

class UExoConstructionSubsystem;
class UExoChunkSubsystem;
class UExoInventoryComponent;
class AExoPlayerController;
class UWorld;

/** One player entry for the base access page (online PCs + offline ids that already appear in access lists). */
USTRUCT()
struct FExoPlayerInfo
{
	GENERATED_BODY()

	UPROPERTY()
	int32 PlayerId = 0;

	UPROPERTY()
	FString Name;

	UPROPERTY()
	bool bOnline = false;
};

/** One respawn choice shown on the death / spawn-select screen. StructureId = -1 is the world start point. */
USTRUCT()
struct FExoSpawnOption
{
	GENERATED_BODY()

	UPROPERTY()
	int32 StructureId = -1;

	UPROPERTY()
	FString Name;

	UPROPERTY()
	FVector LocationCm = FVector::ZeroVector;

	UPROPERTY()
	float DistanceCm = 0.0f;

	UPROPERTY()
	int32 OwnerPlayerId = 0;
};

/** One storage slot array of a base block (container input, machine input or machine output). */
struct FExoBaseStorage
{
	int32 BlockIndex = INDEX_NONE;
	FName DefId;
	FString Name;
	/** 0 = InputItems / container storage, 1 = OutputItems. */
	int32 InvKind = 0;
	int32 SlotCount = 0;
	int32 ItemCount = 0;
	float MassKg = 0.0f;
};

/** Everything the base control panel / QA summary needs about one structure (computed from the synced snapshot). */
struct FExoBaseSummary
{
	int32 StructureId = 0;
	int32 BlockCount = 0;
	int32 FunctionalBlockCount = 0;
	int32 MachineCount = 0; // refiner + assembler + assembler_advanced
	float TotalItemsMassKg = 0.0f;
	int32 TotalItemCount = 0;
	float StoredWh = 0.0f;
	float CapacityWh = 0.0f;
	float TotalGenW = 0.0f;
	float TotalUseW = 0.0f;
	float BalanceW = 0.0f;
	bool bHasRespawnPoint = false;
	FVector RespawnLocationCm = FVector::ZeroVector;
	int32 OwnerPlayerId = 0;
	TArray<int32> AllowedUsePlayers;
	TArray<int32> AllowedBuildPlayers;
	TArray<FExoBaseStorage> Storages;
};

/**
 * Stage 5.4: dynamic structures (not connected to the ground) — mass / centre of mass / buoyancy / deterministic physics.
 * Pure logic on FExoStructure so the subsystem simulation and the selftests share the exact same code.
 */
namespace ExoDyn
{
	constexpr float WaterDensityKgM3 = 1000.0f;
	constexpr float GravityMS2 = 9.81f;
	/** Fallback dry density (kg/m^3) for block defs with MassKg <= 0 (auto mass from the occupied cell bbox volume). */
	constexpr float FallbackBlockDensityKgM3 = 600.0f;
	/** Resting tolerance (cm): the lowest physical block corner within this distance of the terrain counts as grounded. */
	constexpr float GroundToleranceCm = 12.0f;
	/**
	 * Stage 5.8: legacy hydrostatic tilt limit (deg). The hard clamp was REMOVED from the integrator (free tumbling is never
	 * clamped and exact buoyancy torque replaces the old metacentric spring); the constant is kept for API/test compatibility.
	 */
	constexpr float MaxTiltDeg = 30.0f;
	/** Speed clamps for dynamic structures (guard the integrator against explosions / NaN). */
	constexpr float MaxAngularVelocityDegS = 540.0f;
	constexpr float MaxLinearSpeedCmS = 6000.0f;

	// ---- Stage 5.8 rigid-body tunables (see Docs/STAGE_5_8_PHYSICS.md)
	/** Adaptive substep: StepDynamicPhysics splits Dt into Clamp(ceil(Dt/TargetSubstepDt), 1, MaxSubstepsPerCall) substeps of at most MaxSubstepDt. */
	constexpr float TargetSubstepDt = 0.01f;
	constexpr float MaxSubstepDt = 0.0125f;
	constexpr int32 MaxSubstepsPerCall = 10;
	/** Sequential-impulse (PGS) velocity iterations per substep. */
	constexpr int32 ContactVelocityIterations = 12;
	/** Coulomb friction coefficient and normal restitution of terrain contacts. */
	constexpr float TerrainFrictionMu = 0.7f;
	constexpr float TerrainRestitution = 0.1f;
	/** Restitution is ignored below this approach speed (cm/s) to avoid micro-bouncing of resting contacts. */
	constexpr float RestitutionVelocityThresholdCmS = 60.0f;
	/** Penetration tolerated by the position projection (cm) and the fraction of the excess removed per pass. */
	constexpr float ContactSlopCm = 0.35f;
	constexpr float PositionCorrectionBeta = 0.7f;
	constexpr int32 PositionCorrectionPasses = 4;
	/** Maximum penetration excess (cm) a single contact removes per position-projection pass (bounds deep high-speed impacts). */
	constexpr float MaxPositionCorrectionPerPassCm = 2.0f;
	/** Ground contact damping (1/s): creeping + rolling resistance applied only while touching terrain. */
	constexpr float GroundLinearDamping = 0.4f;
	constexpr float GroundAngularDamping = 1.5f;
	/** Resting rule: touching terrain + speeds below these thresholds for RestHoldTimeSec -> zero velocities, report "resting". */
	constexpr float RestLinearSpeedCmS = 4.0f;
	constexpr float RestAngularSpeedDegS = 6.0f;
	constexpr float RestHoldTimeSec = 0.25f;
	/** Static stability: block corners within this distance (cm) of the terrain form the support contact set. */
	constexpr float SupportContactToleranceCm = 4.0f;
	/** Support polygon is shrunk inward by this much (cm, capped to 10 % of each hull vertex's distance from the hull centroid). */
	constexpr float SupportPolygonShrinkCm = 3.0f;
	/** Extra slope margin (deg) above atan(mu) before a grounded structure is considered sliding. */
	constexpr float SupportSlopeMarginDeg = 0.5f;

	// ---- hydrodynamics
	/** Quadratic drag coefficient of a bluff body in water. */
	constexpr float WaterDragCoefficient = 1.1f;
	/**
	 * Water linear (heave / drift) drag: c_lin = WaterHeaveDamping * rho * A_wp * sqrt(g * L) [N*s/m], where A_wp is the
	 * effective waterplane area (sum of BuoyancyVolume / vertical extent over the blocks cut by the free surface) and
	 * L = BuoyancyVolume^(1/3). It only acts on bodies breaking the surface — a fully submerged body feels quadratic drag
	 * only (so a stone cube sinks at its real ~1.3 m/s terminal speed instead of crawling in molasses).
	 */
	constexpr float WaterHeaveDamping = 0.6f;
	/** Linear damping rate in air (1/s). */
	constexpr float AirLinearDamping = 0.05f;
	constexpr float WaterAngularDamping = 4.0f; // 1/s at full submersion (scales with world inertia)
	constexpr float AirAngularDamping = 0.15f;
	/** Quadratic rotational drag rate (1/s per rad/s) in water at full submersion (scales with world inertia). */
	constexpr float WaterQuadraticAngularDrag = 0.8f;
	/** Added mass: m_eff = m + AddedMassCoefficient * rho * V_sub. */
	constexpr float AddedMassCoefficient = 0.5f;
	/** XY radius (cm) around the structure bounds centre where WaterSurfaceAt is sampled to fit the local water plane. */
	constexpr float WaterPlaneSampleRadiusCm = 400.0f;
	/** Maximum water plane gradient |dz/dx|, |dz/dy| accepted by the least-squares fit (0.6 = 31 deg). */
	constexpr float MaxWaterPlaneSlope = 0.6f;
	/** Sleep thresholds: floating at equilibrium -> no integration until disturbed (force/level/mass change). */
	constexpr float SleepLinearSpeedCmS = 1.0f;
	constexpr float SleepAngularSpeedDegS = 0.4f;
	constexpr float SleepNetForceN = 3.0f;
	/** How far (cm) above a block sample point another structure's top face is still captured as a contact, and the search depth below. */
	constexpr float SolidTopCaptureAboveCm = 25.0f;
	constexpr float SolidTopSearchDepthCm = 600.0f;

	/** Per-block physical properties derived from the block def + occupied cell bbox. */
	struct FBlockMassInfo
	{
		/** Progress > 0 (frames at Progress 0 are ghosts: no mass, no buoyancy). */
		bool bPhysical = false;
		/** Block centre in structure-local cm. */
		FVector LocalCentreCm = FVector::ZeroVector;
		/** Occupied cell box size in cm. */
		FVector SizeCm = FVector::ZeroVector;
		float MassKg = 0.0f;
		float BuoyancyVolumeCm3 = 0.0f;
	};

	/** Stage 5.8: cached world pose of one physical block's top face (structure-vs-structure landing). */
	struct FSolidTopFace
	{
		FVector CentreWorldCm = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		FVector HalfCm = FVector::ZeroVector;
	};

	EXOWORLD_API bool GetBlockMassInfo(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, FBlockMassInfo& OutInfo);
	/**
	 * Recomputes BlockMassKg (Σ Def.MassKg, fallback bbox volume * 600 kg/m^3), InventoryMassKg (Σ item MassKg * count in
	 * every block's InputItems/OutputItems), TotalMassKg, CenterOfMassLocalCm (block centres weighted by block + inventory
	 * mass; falls back to the block bounds centre when mass is 0), BuoyancyVolumeCm3 (Σ Def.BuoyancyVolumeCm3, fallback
	 * occupied cell box volume) and GravityForceN = TotalMassKg * g. Stage 5.8: also builds the body-space inertia tensor
	 * about the CoM (InertiaBodyKgM2: per-block box inertia m/12*(sy²+sz², sx²+sz², sx²+sy²) in local axes + parallel-axis
	 * term for the block centre offset; inventory mass counted at the block centre) and its inverse
	 * (InverseInertiaBodyKgM2), and marks the cached tensor valid (bInertiaValid).
	 */
	EXOWORLD_API void RecomputeMassProperties(FExoStructure& S);
	/**
	 * Grounded test: the lowest oriented corner of any physical block is within ToleranceCm of the terrain height sampled
	 * at that corner's XY. When the terrain is unknown at every corner (bOutTerrainKnown = false) the structure is treated
	 * as grounded (no runaway physics without terrain). A structure with no physical blocks is grounded.
	 */
	EXOWORLD_API bool IsStructureGrounded(const FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, float ToleranceCm, bool& bOutTerrainKnown);
	/**
	 * Stage 5.8 static stability: a grounded structure can stay static only if (a) the convex hull (XY) of its physical
	 * block corners within ContactToleranceCm of the terrain, shrunk inward slightly, contains the horizontal projection of
	 * the world CoM, (b) the support set is a non-degenerate polygon (>= 3 non-collinear contact points) and (c) the terrain
	 * slope at the CoM does not exceed atan(FrictionMu) + SupportSlopeMarginDeg. Unknown terrain -> stable
	 * (bOutTerrainKnown = false); frame-only structure -> stable. No contact point while the terrain is known -> unstable.
	 */
	EXOWORLD_API bool IsStructureStaticallyStable(const FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, float ContactToleranceCm, bool& bOutTerrainKnown, float FrictionMu = TerrainFrictionMu);
	/**
	 * Exact hydrostatic state of a structure: the water surface plane z = a + b*x + c*y is least-squares fitted to
	 * WaterSurfaceAt sampled at 5 points around the structure bounds (flat average fallback; gradient clamped to
	 * +-MaxWaterPlaneSlope). Every physical block OBB is clipped against that plane (convex polyhedron clipping); the
	 * clipped volume fraction scales Def.BuoyancyVolumeCm3 -> SubmergedVolumeCm3, and the clipped centroid (volume-weighted,
	 * structure-local cm) is the centre of buoyancy. Fills SubmergedVolumeCm3, SubmergedFraction, BuoyancyForceN
	 * (= 1000 * 9.81 * V_sub * 1e-6), GravityForceN, NetForceN and writes the CoB when OutCentreOfBuoyancyLocalCm is given.
	 * Returns true when any block has submerged volume.
	 */
	EXOWORLD_API bool ComputeBuoyancy(FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutSurfaceZcm)> WaterSurfaceAt, FVector* OutCentreOfBuoyancyLocalCm = nullptr);
	/** Clears the underwater state of a grounded structure: submerged 0, buoyancy 0, net 0, gravity = TotalMass * g. */
	EXOWORLD_API void ClearBuoyancy(FExoStructure& S);
	/** Appends the world-pose top faces of every physical block of S (used as landing surfaces for other dynamic structures). */
	EXOWORLD_API void AppendStructureTopFaces(const FExoStructure& S, TArray<FSolidTopFace>& OutFaces);
	/** Structure-vs-structure landing query: highest cached top face with Z <= BelowZ covering world XY (searched down SolidTopSearchDepthCm). */
	EXOWORLD_API bool QuerySolidTopAt(const TArray<FSolidTopFace>& Faces, float XCm, float YCm, float BelowZ, float& OutTopZcm);
	/**
	 * Stage 5.8 deterministic rigid-body step for a DYNAMIC structure, internally split into adaptive substeps of
	 * <= MaxSubstepDt. Per substep: gravity at the CoM + exact buoyancy force along world up at the centre of buoyancy
	 * (torque (CoB - CoM) x F, true righting/heeling), added mass, linear damping, quadratic water drag, linear + quadratic
	 * rotational water drag, speed clamps; then a sequential-impulse (PGS) contact solve against the terrain heightfield
	 * (oriented block sample points: 8 corners + 6 face centres + 12 edge midpoints; terrain normal from the height
	 * gradient; normal impulse with restitution, Coulomb friction |Jt| <= mu*Jn) and optional other-structure top faces
	 * (SolidTopAt: (XCm, YCm, MaxZCm, OutTopZCm) -> top surface Z of another structure's block under the point);
	 * quaternion integration dq = quat(omega_rad, |omega|*Dt) about the CoM; nonlinear position projection (penetration ->
	 * slop, no velocity change); free 360 deg tumbling in air is never clamped. Returns true when the structure is RESTING
	 * on solid ground (terrain contact + speeds below the rest thresholds for RestHoldTimeSec): velocities are zeroed and
	 * the caller may convert it to grounded/static. Water sleep (floating equilibrium) zeroes velocities and returns false.
	 */
	EXOWORLD_API bool StepDynamicPhysics(
		FExoStructure& S,
		TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt,
		TFunctionRef<bool(float XCm, float YCm, float& OutSurfaceZcm)> WaterSurfaceAt,
		float Dt,
		TFunctionRef<bool(float XCm, float YCm, float MaxZCm, float& OutTopZcm)> SolidTopAt = [](float, float, float, float&) { return false; });
	/** Motion sync event: Type = StructureMotionSync (12), GridId = Id, IntA = GridKind, VecA = OriginCm, RotA = Rotation, FloatA..C = LinearVelocity, FloatD = |AngularVelocity| deg/s. */
	EXOWORLD_API FExoConEvent MakeMotionSyncEvent(const FExoStructure& S);
	/** Client apply: updates OriginCm/Rotation (and velocity snapshot) from a StructureMotionSync event. */
	EXOWORLD_API void ApplyMotionSyncEvent(FExoStructure& S, const FExoConEvent& Event);
	/** Pilot seat world eye point: block world AABB centre + 20 cm up. */
	EXOWORLD_API FVector ComputeSeatEyeWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def);
	/** Stand-up point beside the seat: block centre + structure-local +Y * 90 cm at the given terrain height + capsule half height. */
	EXOWORLD_API FVector ComputeSeatStandWorld(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, float TerrainZ, float CapsuleHalfHeightCm);
	/** Stage 5.4 / 5.8 dynamic-structure selftests (called from ExoBase::SelfTests so the ExoSelfTest commandlet picks them up). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
} // namespace ExoDyn

namespace ExoBase
{
	/** Distance from a structure's block bounds inside which non-permitted players may not build or dig (cm). */
	constexpr float ProtectionRadiusCm = 5000.0f;
	/** Vertical offset of a computed respawn point above the terrain surface (capsule half height + margin). */
	constexpr float RespawnHeightAboveGroundCm = 100.0f;
	/** Horizontal step outside the structure bounds when placing a respawn point (cm). */
	constexpr float RespawnEdgeMarginCm = 80.0f;
	/** Maximum total queued items per assembler (AdjustQueue clamp). */
	constexpr int32 MaxTotalQueuedPerBlock = 64;
	/** Maximum |delta| applied by one AdjustQueue request. */
	constexpr int32 MaxQueueDeltaPerRequest = 32;
	/** Upper bound of queue entries per block (same as QueueRecipe). */
	constexpr int32 MaxQueueEntriesPerBlock = 20;

	// ------------------------------------------------------------------ summary
	/** Mass of one unit of ItemId in kg (0 when the item is unknown). */
	EXOWORLD_API float ItemMassKg(FName ItemId);
	/** Sum of MassKg * Count over the stacks; optionally reports the total item count. */
	EXOWORLD_API float StacksMassKg(const TArray<FExoItemStack>& Slots, int32* OutItemCount = nullptr);
	/** Computes the base summary from a structure snapshot. Returns a zeroed summary for an unknown structure id. */
	EXOWORLD_API FExoBaseSummary GatherBase(const UExoConstructionSubsystem& Con, int32 StructureId);

	// ------------------------------------------------------------------ respawn / spawn options
	/**
	 * Computes a safe spawn location near the structure: bounds centre, then stepped outside the occupied block
	 * bounds (edge + 80 cm) along +X, -X, +Y, -Y (picks the candidate whose terrain height is closest to the
	 * structure base). Final Z = terrain height at that XY + 100 cm (fallback: bounds min Z when no chunk world).
	 */
	EXOWORLD_API FVector ComputeRespawnLocation(const FExoStructure& S, const UExoChunkSubsystem* Chunks);
	/** Applies "add respawn point" (bAdd) / "remove respawn point" to a structure. Returns true when applied. */
	EXOWORLD_API bool ApplySetRespawnPoint(FExoStructure& S, bool bAdd, const UExoChunkSubsystem* Chunks);

	/** World start/spawn location (world manager spawn, chunk FindSpawnPointCm, fallback (0,0,300)). */
	EXOWORLD_API bool GetWorldSpawnLocation(UWorld* World, FVector& OutLocation);
	/** Spawn options for a player id at PlayerLocCm: option 0 = world start, then usable structures with a respawn point. */
	EXOWORLD_API TArray<FExoSpawnOption> BuildSpawnOptionsFor(UWorld* World, const UExoConstructionSubsystem* Con, int32 PlayerId, const FVector& PlayerLocCm);
	/** Spawn options for the controller's player (resolves player id + pawn location). */
	EXOWORLD_API TArray<FExoSpawnOption> BuildSpawnOptions(UWorld* World, AExoPlayerController* PC);
	/**
	 * Validates a respawn request: StructureId == -1 -> the world spawn; otherwise the structure must exist, have
	 * a respawn point and the player must be allowed to use it. Returns false when the option is not valid.
	 */
	EXOWORLD_API bool ResolveRespawnLocation(const UExoConstructionSubsystem& Con, int32 StructureId, int32 PlayerId, const FVector& WorldSpawnCm, FVector& OutLocation);
	/** Respawn vitals rule: Health = 100, Water = max(Water, 60), Energy = max(Energy, 60), clamped 0..100. */
	EXOWORLD_API void ApplyRespawnVitals(float& InOutHealth, float& InOutWater, float& InOutEnergy);

	// ------------------------------------------------------------------ permissions / access lists
	/** Applies a SetPlayerAccess request to a structure's AllowedUse/AllowedBuild lists (sorted, unique). */
	EXOWORLD_API bool ApplySetPlayerAccess(FExoStructure& S, int32 TargetPlayerId, int32 Flags, bool bAllow);

	// ------------------------------------------------------------------ queue / item transfer
	/**
	 * AdjustQueue core: Delta > 0 queues up to Delta (clamped 1..32, total queued items per block <= 64) of RecipeId
	 * on BlockIndex, or on an auto-picked capable assembler when BlockIndex == -1 (regular recipes prefer Assembler,
	 * fall back to AssemblerAdvanced; advanced recipes only AssemblerAdvanced). Merges into the last existing entry
	 * with the same recipe id. Delta < 0 removes up to |Delta| from the last queue entries backwards across the
	 * capable assemblers of the structure (or only BlockIndex when >= 0). Returns true when the queue changed.
	 */
	EXOWORLD_API bool ApplyAdjustQueue(FExoStructure& S, int32 BlockIndex, FName RecipeId, int32 Delta);
	/**
	 * MoveItemBetween core: atomically moves up to Count (<= 0 = whole stack) items from block FromBlock's inventory
	 * FromInv (0 input/container, 1 output) slot FromSlot into block ToBlock's inventory ToInv, merging into same-item
	 * stacks then filling empty slots starting at ToSlot. Leftover stays at the source. Never duplicates.
	 */
	EXOWORLD_API bool ApplyMoveItemBetween(FExoStructure& S, int32 FromBlock, int32 FromInv, int32 FromSlot, int32 ToBlock, int32 ToInv, int32 ToSlot, float Count, int32* OutMoved = nullptr);

	// ------------------------------------------------------------------ player list
	/** Online PCs (id + display name) followed by offline ids already granted in any structure's access lists. */
	EXOWORLD_API TArray<FExoPlayerInfo> BuildPlayerList(UWorld* World, const UExoConstructionSubsystem* Con);

	// ------------------------------------------------------------------ block removal refund (Stage 5.2 follow-up)
	/**
	 * Materials actually invested in a placed block so far (mirrors placement + UpgradeBlock mallet consumption):
	 *   placement consumed 1 unit of the frame ingredient (first cost entry, FrameIngredientIndex);
	 *   hits applied h = clamp(Progress / 25, 0, 4) (0% -> 0, 25% -> 1, 50% -> 2, 75% -> 3, 100% -> 4);
	 *   invested_i = [i == frame] + floor(max(0, C_i - [i == frame]) * h / 4).
	 * Sum over hits k of (floor(R*(k+1)/4) - floor(R*k/4)) = floor(R*h/4), so at Progress 100 the refund is the full cost.
	 * Entries with zero invested count are omitted.
	 */
	EXOWORLD_API void ComputeInvestedMaterials(const TArray<FExoCraftIngredient>& Cost, int32 Progress, TArray<FExoCraftIngredient>& OutInvested);
	/**
	 * Grants the refund entries into the inventory (UExoInventoryComponent::GrantItem merges into existing stacks, then fills
	 * empty slots). Items that do not fit are appended to OutOverflow (when given) and their total is returned; the caller
	 * drops them as pickups (overflow) so nothing is lost silently. Null inventory -> everything is reported as overflow.
	 */
	EXOWORLD_API int32 GrantRemoveRefund(UExoInventoryComponent* Inv, const TArray<FExoCraftIngredient>& Refund, TArray<FExoCraftIngredient>* OutOverflow = nullptr);

	// ------------------------------------------------------------------ selftests
	/** Fills Pass/Fail lines (wired by the integrator into the ExoSelfTest commandlet). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
