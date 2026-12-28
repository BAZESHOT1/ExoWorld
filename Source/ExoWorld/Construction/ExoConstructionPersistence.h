// ExoWorld Stage 5 — construction persistence (Saved/WorldSaves/<slot>/structures.exost).
// Implemented by Agent MP in Construction/ExoConstructionPersistence.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

class UExoConstructionSubsystem;

namespace ExoConPersist
{
	/** Server: serialise all structures (blocks, progress, inventories, queues, battery charge, flags) + next id. */
	EXOWORLD_API bool Save(const UExoConstructionSubsystem& Sub, const FString& SaveSlot);
	/** Server: load structures into the subsystem (called once when the world is ready; no file = empty world). */
	EXOWORLD_API bool Load(UExoConstructionSubsystem& Sub, const FString& SaveSlot);
	/** Server: parse structures.exost for a slot into OutStructures (empty when missing; corrupt entries skipped). */
	EXOWORLD_API bool ParseFile(const FString& SaveSlot, TArray<TSharedPtr<FExoStructure>>& OutStructures);
	/** JSON snapshot used for save file and full client sync. */
	EXOWORLD_API FString ExportJson(const UExoConstructionSubsystem& Sub);
	/** JSON of one structure (used for StructureSync events / Blob). */
	EXOWORLD_API FString ExportStructureJson(const FExoStructure& S);
	/** Parses one structure JSON into Out (returns false on invalid input). */
	EXOWORLD_API bool ImportStructureJson(const FString& Json, FExoStructure& Out);
}
