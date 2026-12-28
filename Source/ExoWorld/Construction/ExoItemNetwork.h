// ExoWorld Stage 5 — item port / conveyor (pipe) network simulation (pure logic on FExoStructure; server authoritative).
// Implemented by Agent INDUSTRY in Construction/ExoItemNetwork.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoItemNetwork
{
	/**
	 * Ports & connectivity:
	 *  - Every item block (Def.bStoresItems) and pipe (Def.bIsPipe) exposes ports: the explicit Def.Ports list when non-empty,
	 *    otherwise all 6 cube faces (I/O, filter = block filter or All).
	 *  - Two adjacent completed blocks (face-sharing cells) are item-connected when the touching faces both expose a port
	 *    (pipe-to-anything-with-port, or port-to-port). Incomplete blocks never connect or store.
	 *  - Connected components form an item network. Pipes are logical conduits (no storage).
	 *  - TickStructure (server, ~5 Hz): for each network deterministically (block index order) pushes outputs to accepting
	 *    inventories: machine OutputItems -> containers (respecting container Filter / free space) and -> machine InputItems
	 *    if that machine accepts the item (refiner: refinable ore; assembler: ingredient of any assembler recipe);
	 *    containers -> machine inputs (ingredients/ores) up to a per-tick item budget (e.g. 8 units per network per tick).
	 *    Never duplicates or deletes items; respects MaxStack and slot capacity.
	 */
	EXOWORLD_API void TickStructure(FExoStructure& S, float Dt);

	/** True when two blocks of the same structure are connected through the item network (used by manual MoveItem). */
	EXOWORLD_API bool AreBlocksConnected(const FExoStructure& S, int32 BlockIndexA, int32 BlockIndexB);

	/** True if a machine/container block accepts ItemId into its InputItems (containers: filter only). */
	EXOWORLD_API bool BlockAcceptsItem(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef& Def, FName ItemId);

	/** Self-test helper: fills Pass/Fail lines. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
