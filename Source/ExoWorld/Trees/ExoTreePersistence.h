#pragma once

#include "CoreMinimal.h"
#include "Trees/ExoTreeTypes.h"

/**
 * Text persistence for the Black Alder tree journal: Saved/WorldSaves/<slot>/trees.exot.
 * Format (UTF-8, line based, stable):
 *   EXOTREE 1 <seed> <count>
 *   R <TreeIdHex> <Variant> <State> <Health> <MaxHealth> <Stage> <HitZ> <HitYaw> <FallYaw>
 *     <HasRest 0|1> <RestX> <RestY> <RestZ> <RestPitch> <RestYaw> <RestRoll>
 *     <BaseX> <BaseY> <BaseZ> <Yaw> <Scale>
 * Only Damaged/Felled records with a non-zero TreeId are written. Parsing rejects wrong magic,
 * foreign seeds, truncated lines and out-of-range enum values (corrupt payloads never crash).
 */
namespace ExoTreePersistence
{
	EXOWORLD_API FString FileName();

	EXOWORLD_API FString Serialize(uint32 Seed, const TArray<FExoTreeMod>& Records);

	/**
	 * Parses the text. Returns false only when the header is missing/invalid or Seed != ExpectedSeed.
	 * Valid records are appended to OutRecords (OutRecords is reset first); malformed lines are skipped.
	 */
	EXOWORLD_API bool Parse(const FString& Text, uint32 ExpectedSeed, TArray<FExoTreeMod>& OutRecords);

	/** Atomic-ish save via FFileHelper; returns false on I/O failure. */
	EXOWORLD_API bool SaveToFile(const FString& Path, uint32 Seed, const TArray<FExoTreeMod>& Records);
	/** Returns false when the file does not exist, cannot be read or belongs to another seed. */
	EXOWORLD_API bool LoadFromFile(const FString& Path, uint32 ExpectedSeed, TArray<FExoTreeMod>& OutRecords);
}
