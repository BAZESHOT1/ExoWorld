#pragma once

#include "CoreMinimal.h"
#include "Geology/ExoMaterialTypes.h"

/**
 * Thread-safe material database. Built-in defaults are always available so workers can
 * classify samples without touching UObjects. Data Assets found in /Game/Data/Materials
 * override entries on the game thread before chunk generation starts.
 */
class EXOWORLD_API FExoMaterialRegistry
{
public:
	/** Returns the active definition. Never returns null; Air has a valid neutral definition. */
	static const FExoMaterialDef& Get(EExoMaterial Id);

	/** Built-in definition, ignoring optional Data Asset overrides. */
	static const FExoMaterialDef& GetDefault(EExoMaterial Id);

	static bool IsSolid(EExoMaterial Id) { return Id != EExoMaterial::Air && Id != EExoMaterial::Count; }
	static bool IsOre(EExoMaterial Id);
	static bool IsMineable(EExoMaterial Id);
	static FString GetKey(EExoMaterial Id);
	static EExoMaterial FromKey(const FString& Key);
	static FLinearColor GetDebugColor(EExoMaterial Id);
	static FLinearColor GetDebugColor(uint8 Id) { return GetDebugColor(static_cast<EExoMaterial>(Id)); }

	/** Loads /Game/Data/Materials/DA_*.DA_* if present. Call on the game thread before jobs start. */
	static void LoadDataAssetOverrides();

	/** Game-thread only, before world jobs start. */
	static void SetOverride(const FExoMaterialDef& Def);
	static void ResetOverrides();
};
