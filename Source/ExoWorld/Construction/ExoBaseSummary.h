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
