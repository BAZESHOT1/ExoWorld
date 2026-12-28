// ExoWorld UI — lightweight bilingual localization (Russian = primary/default, English = secondary).
// Call sites pass both strings inline: EXOLOC(TEXT("Инвентарь"), TEXT("Inventory")).
// The Russian string doubles as the lookup key, so agents can add strings anywhere without touching a shared table.
// Persisted in GameUserSettings.ini [ExoWorld.UI] Language=ru|en. Implemented in ExoLocalization.cpp (integrator).
#pragma once

#include "CoreMinimal.h"

enum class EExoLanguage : uint8
{
	Russian = 0,
	English = 1
};

namespace ExoLoc
{
	EXOWORLD_API EExoLanguage GetLanguage();
	EXOWORLD_API void SetLanguage(EExoLanguage NewLanguage);
	/** Returns Ru when the active language is Russian (default), En when English (falls back to Ru if En is empty). */
	EXOWORLD_API FString Tr(const TCHAR* Ru, const TCHAR* En);
	EXOWORLD_API FText Text(const TCHAR* Ru, const TCHAR* En);
	/** "ru" / "en". */
	EXOWORLD_API FString LanguageCode();
	/** Loads the saved language from config; falls back to Russian. Call once early. */
	EXOWORLD_API void LoadFromConfig();
	EXOWORLD_API void SaveToConfig();
	/** Fired after SetLanguage changed the active language (widgets repaint on their own; use to refresh cached labels). */
	EXOWORLD_API void AddLanguageChangedHandler(TFunction<void()> Handler);
}

#define EXOLOC(Ru, En) ExoLoc::Tr(TEXT(Ru), TEXT(En))
