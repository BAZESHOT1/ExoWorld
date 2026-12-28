#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"

/**
 * Private helpers shared by the Geology translation units. Not a gameplay-facing header.
 */
namespace ExoGeologyInternal
{
	/** Side length of one cubic ore prospect cell in metres / centimetres. Fixed, world-origin aligned. */
	constexpr float ProspectCellSizeMeters = 24.0f;
	constexpr float ProspectCellSizeCm = 2400.0f;

	/** Monotonic counter bumped whenever material overrides change. Used to tag thread-local geology caches. */
	EXOWORLD_API uint32 GetRegistryVersion();
	EXOWORLD_API void BumpRegistryVersion();

	/** Ore materials in canonical prospect-evaluation order (also used as index into per-ore tables). */
	inline constexpr EExoMaterial OreMaterials[7] =
	{
		EExoMaterial::Iron,
		EExoMaterial::Copper,
		EExoMaterial::Gold,
		EExoMaterial::Silver,
		EExoMaterial::Uranium,
		EExoMaterial::Cobalt,
		EExoMaterial::Philonite
	};

	constexpr int32 NumOres = 7;

	inline bool IsOreMaterial(EExoMaterial Id)
	{
		switch (Id)
		{
		case EExoMaterial::Iron:
		case EExoMaterial::Copper:
		case EExoMaterial::Gold:
		case EExoMaterial::Silver:
		case EExoMaterial::Uranium:
		case EExoMaterial::Cobalt:
		case EExoMaterial::Philonite:
			return true;
		default:
			return false;
		}
	}
}
