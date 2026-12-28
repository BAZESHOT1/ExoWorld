#pragma once

#include "CoreMinimal.h"

class UStaticMeshComponent;
class UMaterialInterface;

/**
 * Calm-wind material overrides for Black Alder meshes (Stage 4, Agent ALDER).
 *
 * The pack's SimpleWind MIs drive MF_SimpleWind (SimpleGrassWind + MF_WindGust) with grass-tuned
 * amplitudes: the `Tileable` slot (which contains the trunk / main limbs on most meshes) and the
 * leaf slots all wobble at grass speed, which reads as a fast whole-tree tremble. We keep the pack
 * look (same parent chain, same textures) and only override `Wind Animation Strength` on derived
 * material instances under /Game/Trees (built by Scripts/vegetation/build_alder_assets.py):
 *
 *   slot 'Tileable'         -> /Game/Trees/MI_Alder_Tileable_Calm     (very low: trunk stays still)
 *   slot 'Decoration'       -> /Game/Trees/MI_Alder_Decoration_Calm   (low: hanging bits, slow)
 *   slot 'TwoSided'         -> /Game/Trees/MI_Alder_TwoSided_Calm     (moderate: leaf canopy sway)
 *   slot 'TwoSided_Sapling' -> /Game/Trees/MI_Alder_Sapling_Calm      (moderate-low: sapling leaves)
 *   slot 'Trunk'            -> untouched pack MI (Animate Foliage = false, no WPO at all).
 *
 * Missing derived assets silently fall back to the pack materials (no crash, just the pack wind).
 */
namespace ExoTreeMaterials
{
	/** Overrides the wind-animating slots of Comp with the calm derived MIs (when present). */
	EXOWORLD_API void ApplyCalmOverrides(UStaticMeshComponent* Comp);
}
