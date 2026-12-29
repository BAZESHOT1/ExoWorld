// ExoWorld — shared player display-name helpers (Stage 5.6 follow-up, Agent NAMETAGS).
// Used by the profile component / player controller (name sync into the replicated APlayerState name, see
// AExoPlayerController::Server_SetDisplayName) and by the HUD (nametag text, UI/SExoHud.cpp).
// Header-only pure helpers + the tiny per-machine nickname store (GameUserSettings.ini [ExoWorld.Profile] LocalDisplayName).
#pragma once

#include "CoreMinimal.h"
#include "Misc/Char.h"
#include "Misc/ConfigCacheIni.h"

namespace ExoNameTag
{
	/** Max characters of a synced player display name (APlayerState name / nametag). Profile DisplayName itself is capped at 20. */
	inline constexpr int32 MaxDisplayNameChars = 24;
	inline const TCHAR* const ConfigSection = TEXT("ExoWorld.Profile");
	inline const TCHAR* const ConfigKeyLocalName = TEXT("LocalDisplayName");

	/** Trims, strips control characters, collapses inner whitespace and caps at MaxLen (surrogate-pair safe). */
	inline FString SanitizeDisplayName(const FString& In, int32 MaxLen = MaxDisplayNameChars)
	{
		if (MaxLen <= 0)
		{
			return FString();
		}
		FString Out;
		Out.Reserve(FMath::Min(In.Len(), MaxLen));
		bool bPendingSpace = false;
		for (int32 i = 0; i < In.Len(); ++i)
		{
			const TCHAR C = In[i];
			if (C < 0x20 || C == 0x7F)
			{
				continue; // control characters (newlines / tabs / etc.) are dropped
			}
			if (FChar::IsWhitespace(C))
			{
				bPendingSpace = !Out.IsEmpty();
				continue;
			}
			if (bPendingSpace)
			{
				if (Out.Len() + 1 >= MaxLen)
				{
					break;
				}
				Out.AppendChar(TEXT(' '));
				bPendingSpace = false;
			}
			const bool bPair = (C >= 0xD800 && C <= 0xDBFF) && (i + 1 < In.Len()) && (In[i + 1] >= 0xDC00 && In[i + 1] <= 0xDFFF);
			if (Out.Len() + (bPair ? 2 : 1) > MaxLen)
			{
				break; // never split a surrogate pair
			}
			Out.AppendChar(C);
			if (bPair)
			{
				Out.AppendChar(In[++i]);
			}
		}
		return Out.TrimStartAndEnd();
	}

	/** True for the engine default PlayerState name ("Player1", "Player2", ... set by AGameModeBase::InitNewPlayer). */
	inline bool IsPlaceholderName(const FString& Name)
	{
		if (Name.Len() <= 6 || !Name.StartsWith(TEXT("Player"), ESearchCase::IgnoreCase))
		{
			return false;
		}
		for (int32 i = 6; i < Name.Len(); ++i)
		{
			if (Name[i] < TEXT('0') || Name[i] > TEXT('9'))
			{
				return false;
			}
		}
		return true;
	}

	/** True for the placeholder profile name every fresh profile starts with ("Выживший" / "Survivor"). */
	inline bool IsDefaultProfileName(const FString& Name)
	{
		// Check both literals regardless of the UI language: the profile constructor hardcodes "Выживший" while
		// DefaultDisplayName() is localised, so an English client can still see the Russian placeholder and vice versa.
		return Name.Equals(TEXT("Выживший"), ESearchCase::IgnoreCase) || Name.Equals(TEXT("Survivor"), ESearchCase::IgnoreCase);
	}

	/** Unique engine-style fallback name for a PlayerState id: "Player<id>". */
	inline FString FallbackName(int32 PlayerId)
	{
		return FString::Printf(TEXT("Player%d"), FMath::Max(0, PlayerId));
	}

	/** True when Name is a usable custom nickname: non-empty, not a "Player<N>" placeholder and not the profile placeholder. */
	inline bool IsCustomNickname(const FString& Name)
	{
		return !Name.IsEmpty() && !IsPlaceholderName(Name) && !IsDefaultProfileName(Name);
	}

	/** Per-machine chosen nickname (GameUserSettings.ini [ExoWorld.Profile] LocalDisplayName); "" when none was chosen. */
	inline FString GetLocalProfileName()
	{
		FString Stored;
		if (GConfig)
		{
			GConfig->GetString(ConfigSection, ConfigKeyLocalName, Stored, GGameUserSettingsIni);
		}
		Stored = SanitizeDisplayName(Stored, MaxDisplayNameChars);
		return IsCustomNickname(Stored) ? Stored : FString();
	}

	/** Stores (or clears, for an empty / placeholder name) this machine's chosen nickname. Writes the ini only on change. */
	inline void SetLocalProfileName(const FString& Name)
	{
		if (!GConfig || IsRunningCommandlet())
		{
			return; // never let headless tests / commandlets touch the player's saved nickname
		}
		FString Clean = SanitizeDisplayName(Name, MaxDisplayNameChars);
		if (!IsCustomNickname(Clean))
		{
			Clean.Reset();
		}
		FString Existing;
		GConfig->GetString(ConfigSection, ConfigKeyLocalName, Existing, GGameUserSettingsIni);
		if (Existing == Clean)
		{
			return;
		}
		GConfig->SetString(ConfigSection, ConfigKeyLocalName, *Clean, GGameUserSettingsIni);
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}
