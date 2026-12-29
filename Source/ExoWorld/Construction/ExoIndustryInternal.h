// ExoWorld Stage 5 — private helpers shared by ExoIndustryRegistry.cpp / ExoIndustry.cpp / ExoItemNetwork.cpp (Agent INDUSTRY).
// Not part of the public contract; do not include from other agents' files.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoIndustryInternal
{
	// ------------------------------------------------------------------------------------------ block defs
	/** Block def lookup: selftest override map first, then ExoBlocks::Find. */
	const FExoBlockDef* FindBlockDef(FName DefId);
	/** Selftest-only: register / clear override block defs (used to test explicit ports, filters, etc.). */
	void SetTestBlockDef(const FExoBlockDef& Def);
	void ClearTestBlockDefs();

	/** Footprint in cells for a structure grid kind (0 = Big 1 m, 1 = Small 0.25 m); every axis >= 1. */
	FIntVector GetBlockSize(const FExoBlockDef& Def, int32 GridKind);
	bool IsRefinerDef(const FExoBlockDef& Def);
	/** True for both Assembler and AssemblerAdvanced families (Stage 5.2). */
	bool IsAssemblerDef(const FExoBlockDef& Def);
	bool IsMachineDef(const FExoBlockDef& Def);
	/** True when ItemId is an ingredient of any recipe allowed for this machine block (regular assembler rejects rare ingredients). */
	bool MachineAcceptsIngredient(const FExoBlockDef& Def, FName ItemId);
	/** bStoresItems && !bIsPipe && !machine (storage container). */
	bool IsContainerDef(const FExoBlockDef& Def);
	bool IsPipeDef(const FExoBlockDef& Def);
	/** Any block that participates in the item network (storage/machine or pipe). */
	bool IsItemBlockDef(const FExoBlockDef& Def);

	// ------------------------------------------------------------------------------------------ item stacks
	/** MaxStack from ExoItems registry (fallback 99 when the item is unknown). */
	int32 GetMaxStack(FName ItemId);
	/** Grows the slot array to at least MinSlots and normalizes invalid stacks (Count<=0 -> empty). */
	void EnsureSlots(TArray<FExoItemStack>& Slots, int32 MinSlots);
	/** Total count of ItemId across stacks. */
	int32 CountItem(const TArray<FExoItemStack>& Slots, FName ItemId);
	/** Total number of item units in all stacks. */
	int32 CountAllItems(const TArray<FExoItemStack>& Slots);
	/** How many units of ItemId can still be added (merge room + empty slots * MaxStack). */
	int32 CapacityForItem(const TArray<FExoItemStack>& Slots, FName ItemId);
	/** Empty slot count (ItemId none or Count<=0). */
	int32 CountEmptySlots(const TArray<FExoItemStack>& Slots);
	/** Adds up to Count units (merges into existing stacks first, then fills empty slots). Returns units added. */
	int32 AddItem(TArray<FExoItemStack>& Slots, FName ItemId, int32 Count);
	/** True when the full Count fits into the slots. */
	bool CanAddItem(const TArray<FExoItemStack>& Slots, FName ItemId, int32 Count);
	/** Removes up to Count units from the slots (lowest slot index first). Returns units removed. */
	int32 ConsumeItem(TArray<FExoItemStack>& Slots, FName ItemId, int32 Count);
}
