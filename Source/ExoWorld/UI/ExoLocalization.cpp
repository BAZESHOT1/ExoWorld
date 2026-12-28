#include "UI/ExoLocalization.h"

#include "Misc/ConfigCacheIni.h"

namespace
{
	EExoLanguage GExoLanguage = EExoLanguage::Russian;
	TArray<TFunction<void()>> GExoLanguageHandlers;
	bool GExoLanguageLoaded = false;
	const TCHAR* GExoSection = TEXT("ExoWorld.UI");
	const TCHAR* GExoKey = TEXT("Language");
}

namespace ExoLoc
{
	EExoLanguage GetLanguage()
	{
		if (!GExoLanguageLoaded)
		{
			LoadFromConfig();
		}
		return GExoLanguage;
	}

	void SetLanguage(EExoLanguage NewLanguage)
	{
		if (GExoLanguage == NewLanguage && GExoLanguageLoaded)
		{
			return;
		}
		GExoLanguage = NewLanguage;
		GExoLanguageLoaded = true;
		SaveToConfig();
		for (const TFunction<void()>& Handler : GExoLanguageHandlers)
		{
			if (Handler)
			{
				Handler();
			}
		}
	}

	FString Tr(const TCHAR* Ru, const TCHAR* En)
	{
		if (GetLanguage() == EExoLanguage::English && En != nullptr && En[0] != 0)
		{
			return FString(En);
		}
		return FString(Ru != nullptr ? Ru : TEXT(""));
	}

	FText Text(const TCHAR* Ru, const TCHAR* En)
	{
		return FText::FromString(Tr(Ru, En));
	}

	FString LanguageCode()
	{
		return GetLanguage() == EExoLanguage::English ? FString(TEXT("en")) : FString(TEXT("ru"));
	}

	void LoadFromConfig()
	{
		FString Value;
		if (GConfig && GConfig->GetString(GExoSection, GExoKey, Value, GGameUserSettingsIni))
		{
			GExoLanguage = Value.Equals(TEXT("en"), ESearchCase::IgnoreCase) ? EExoLanguage::English : EExoLanguage::Russian;
		}
		else
		{
			GExoLanguage = EExoLanguage::Russian;
		}
		GExoLanguageLoaded = true;
	}

	void SaveToConfig()
	{
		if (GConfig)
		{
			GConfig->SetString(GExoSection, GExoKey, GExoLanguage == EExoLanguage::English ? TEXT("en") : TEXT("ru"), GGameUserSettingsIni);
			GConfig->Flush(false, GGameUserSettingsIni);
		}
	}

	void AddLanguageChangedHandler(TFunction<void()> Handler)
	{
		if (Handler)
		{
			GExoLanguageHandlers.Add(MoveTemp(Handler));
		}
	}
}
