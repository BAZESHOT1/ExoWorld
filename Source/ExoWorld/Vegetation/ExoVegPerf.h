#pragma once

#include "CoreMinimal.h"
#include "Core/ExoWorldSettings.h"

/**
 * Stage 5.7 OPT-VEG — shared quality-aware cvar helpers for grass / shrub / tree / loose-rock rendering.
 *
 * Every Stage 5.7 OPT-VEG cvar accepts a negative value = AUTO: the value is derived from the active quality
 * preset, i.e. UExoWorldSettings::Quality (CDO), which UExoQualitySubsystem::ApplyPreset() keeps in sync with the
 * live preset (0 = Low, 1 = Medium, 2 = High, 3 = Ultra). An explicit value >= 0 always wins, so the preset cvar
 * tables in ExoQualitySubsystem can simply name these cvars; the owning actors / subsystems re-poll them live
 * (console `Exo.Veg.ShrubShadows 1`, `Exo.Tree.WPO.CullCm 7000`, ... take effect within one frame, no restart).
 *
 * There is no hard dependency on UExoQualitySubsystem here (same pattern as UVegetationSubsystem /
 * UExoTreeSubsystem / UExoLooseRockSubsystem, which read UExoWorldSettings::Quality for density and LOD
 * distances); without a settings object Medium is assumed.
 */
namespace ExoVegPerf
{
	/** Active quality preset index: 0 = Low, 1 = Medium (fallback), 2 = High, 3 = Ultra. */
	inline int32 GetQualityPresetIndex()
	{
		if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
		{
			return FMath::Clamp(static_cast<int32>(Settings->Quality), 0, 3);
		}
		return 1;
	}

	/** Raw cvar value >= 0 wins; negative = auto -> AutoTable[preset] (table order: Low, Medium, High, Ultra). */
	inline int32 ResolveAuto(int32 RawValue, const int32 AutoTable[4])
	{
		return RawValue >= 0 ? RawValue : AutoTable[FMath::Clamp(GetQualityPresetIndex(), 0, 3)];
	}

	/** Raw cvar value >= 0 wins; negative = auto -> AutoTable[preset] (table order: Low, Medium, High, Ultra). */
	inline float ResolveAuto(float RawValue, const float AutoTable[4])
	{
		return RawValue >= 0.0f ? RawValue : AutoTable[FMath::Clamp(GetQualityPresetIndex(), 0, 3)];
	}

	/** "Low" / "Medium" / "High" / "Ultra" for log lines (index clamped to 0..3). */
	inline const TCHAR* PresetName(int32 PresetIndex)
	{
		switch (FMath::Clamp(PresetIndex, 0, 3))
		{
		case 0: return TEXT("Low");
		case 1: return TEXT("Medium");
		case 2: return TEXT("High");
		default: return TEXT("Ultra");
		}
	}
}
