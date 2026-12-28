#include "Gameplay/ExoGameMode.h"

#include "Character/ExoHUD.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoTypes.h"
#include "Core/ExoWorldSettings.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerStart.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace
{
	const FName GSpawnStartTag(TEXT("ExoWorldSpawn"));

	bool ParseBoolOption(const FString& Value)
	{
		return Value.Equals(TEXT("1"), ESearchCase::CaseSensitive)
			|| Value.Equals(TEXT("true"), ESearchCase::IgnoreCase)
			|| Value.Equals(TEXT("yes"), ESearchCase::IgnoreCase)
			|| Value.Equals(TEXT("on"), ESearchCase::IgnoreCase);
	}

	/** Robust URL option parser: accepts both '?' and '&' separators, with or without a leading separator. */
	FString ParseExoOption(const FString& Options, const FString& Key)
	{
		int32 Index = 0;
		const int32 Len = Options.Len();
		while (Index < Len)
		{
			while (Index < Len && (Options[Index] == TEXT('?') || Options[Index] == TEXT('&')))
			{
				++Index;
			}
			int32 End = Index;
			while (End < Len && Options[End] != TEXT('?') && Options[End] != TEXT('&'))
			{
				++End;
			}
			if (End > Index)
			{
				const FString Pair = Options.Mid(Index, End - Index);
				int32 Eq = INDEX_NONE;
				if (Pair.FindChar(TEXT('='), Eq))
				{
					if (Pair.Left(Eq).Equals(Key, ESearchCase::IgnoreCase))
					{
						return Pair.Mid(Eq + 1);
					}
				}
			}
			Index = End;
		}
		return FString();
	}
}

AExoGameMode::AExoGameMode()
{
	DefaultPawnClass = AExoPlayerCharacter::StaticClass();
	PlayerControllerClass = AExoPlayerController::StaticClass();
	HUDClass = AExoHUD::StaticClass();
	bStartPlayersAsSpectators = false;
	// Pause menu (Stage 4 UI): standalone sessions pause the world while the pause page is open.
	bPauseable = true;
}

bool AExoGameMode::ShouldSkipMainMenu() const
{
	const ENetMode NetMode = GetNetMode();
	if (NetMode == NM_Client || NetMode == NM_DedicatedServer)
	{
		return true;
	}
	return bSkipMenuOption;
}

void AExoGameMode::InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage)
{
	Super::InitGame(MapName, Options, ErrorMessage);

	ResolveConfiguration(Options);

	const ENetMode NetMode = GetNetMode();
	UE_LOG(LogExoWorld, Log, TEXT("AExoGameMode::InitGame map='%s' options='%s' -> seed=%u slot='%s' resetSave=%d quality=%s%s netMode=%d"),
		*MapName, *Options, ConfiguredSeed, *ConfiguredSaveSlot, bResetSave ? 1 : 0,
		UExoQualitySubsystem::PresetName(ConfiguredQuality), bQualityFromOption ? TEXT(" (option)") : TEXT(" (settings)"), static_cast<int32>(NetMode));

	// Clients never run the game mode's world bootstrap; only the authority (standalone / listen / dedicated).
	if (NetMode != NM_Client)
	{
		EnsureWorldBootstrapped();
	}
}

void AExoGameMode::ResolveConfiguration(const FString& Options)
{
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();

	int64 Seed = Settings ? static_cast<int64>(Settings->WorldSeed) : 20261227LL;
	FString Slot = (Settings && !Settings->SaveSlot.IsEmpty()) ? Settings->SaveSlot : FString(TEXT("Stage1"));
	// When auto-loading is disabled in the settings the world starts from a clean slate unless overridden.
	bool bReset = Settings ? !Settings->bAutoLoadSave : false;

	// 1) URL options (?Seed=123&SaveSlot=MySlot&ResetSave=1). A listen server receives these from the travel URL.
	// The engine joins URL options with '?' when it builds the Options string, but callers that pass a raw
	// "?A=1&B=2" tail are accepted too: normalise '&' separators to '?'.
	FString NormalizedOptions = Options.Replace(TEXT("&"), TEXT("?"));
	if (!NormalizedOptions.IsEmpty() && !NormalizedOptions.StartsWith(TEXT("?")))
	{
		NormalizedOptions = TEXT("?") + NormalizedOptions;
	}
	const FString SeedOption = ParseExoOption(NormalizedOptions, TEXT("Seed"));
	if (!SeedOption.IsEmpty())
	{
		const int64 Parsed = FCString::Atoi64(*SeedOption);
		if (Parsed >= 0)
		{
			Seed = Parsed;
		}
	}
	const FString SlotOption = ParseExoOption(NormalizedOptions, TEXT("SaveSlot"));
	if (!SlotOption.IsEmpty())
	{
		Slot = SlotOption;
	}
	const FString ResetOption = ParseExoOption(NormalizedOptions, TEXT("ResetSave"));
	if (!ResetOption.IsEmpty())
	{
		bReset = ParseBoolOption(ResetOption);
	}

	// 2) Command line overrides (-Seed=123 -SaveSlot=MySlot -ResetSave).
	const TCHAR* CommandLine = FCommandLine::Get();
	int32 CmdSeed = 0;
	// Require the leading '-' so URL text such as ?SaveSlot=... is never mistaken for a command-line switch.
	if (FParse::Value(CommandLine, TEXT("-Seed="), CmdSeed) && CmdSeed >= 0)
	{
		Seed = static_cast<int64>(CmdSeed);
	}
	FString CmdSlot;
	if (FParse::Value(CommandLine, TEXT("-SaveSlot="), CmdSlot) && !CmdSlot.IsEmpty())
	{
		Slot = CmdSlot;
	}
	if (FParse::Param(CommandLine, TEXT("ResetSave")))
	{
		bReset = true;
	}

	// Stage 4: main menu is shown by default on standalone/listen startup; ?SkipMenu=1 / -ExoSkipMenu goes straight
	// into gameplay (QA scripts, tests, quick resume).
	bool bSkipMenu = false;
	const FString SkipMenuOption = ParseExoOption(NormalizedOptions, TEXT("SkipMenu"));
	if (!SkipMenuOption.IsEmpty())
	{
		bSkipMenu = ParseBoolOption(SkipMenuOption);
	}
	if (FParse::Param(CommandLine, TEXT("ExoSkipMenu")))
	{
		bSkipMenu = true;
	}
	bSkipMenuOption = bSkipMenu;

	// 3) Quality preset: URL ?Quality=Low|Medium|High|Ultra (or 0..3), command line -Quality=... overrides it.
	//    The resolved preset is written into the UExoWorldSettings CDO BEFORE the world boots so that chunk view
	//    radius (ExoChunkSubsystem) and vegetation density / LOD distances (ExoVegetationSubsystem) are generated
	//    for that preset; UExoQualitySubsystem applies the renderer + water cvars when the world begins play.
	//    The Exo.Quality console variable (0..3, default -1) can still override the preset live / from -ExecCmds.
	EExoQualityPreset Quality = Settings ? Settings->Quality : EExoQualityPreset::Medium;
	bool bQualityOption = false;
	const FString QualityOption = ParseExoOption(NormalizedOptions, TEXT("Quality"));
	if (!QualityOption.IsEmpty() && UExoQualitySubsystem::ParsePreset(QualityOption, Quality))
	{
		bQualityOption = true;
	}
	FString CmdQuality;
	if (FParse::Value(CommandLine, TEXT("-Quality="), CmdQuality) && UExoQualitySubsystem::ParsePreset(CmdQuality, Quality))
	{
		bQualityOption = true;
	}
	ConfiguredQuality = Quality;
	bQualityFromOption = bQualityOption;
	if (bQualityFromOption)
	{
		if (UExoWorldSettings* MutableSettings = GetMutableDefault<UExoWorldSettings>())
		{
			MutableSettings->Quality = ConfiguredQuality;
		}
	}

	// Seeds are uint32 world identifiers. Keep the full unsigned 32-bit range but reject negative input.
	if (Seed < 0)
	{
		Seed = 0;
	}
	if (Seed > static_cast<int64>(MAX_uint32))
	{
		Seed = static_cast<int64>(MAX_uint32);
	}
	ConfiguredSeed = static_cast<uint32>(Seed);
	ConfiguredSaveSlot = Slot;
	bResetSave = bReset;
}

void AExoGameMode::EnsureWorldBootstrapped()
{
	if (bWorldBootstrapped)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client)
	{
		return;
	}

	if (!World->GetSubsystem<UExoChunkSubsystem>())
	{
		UE_LOG(LogExoWorld, Error, TEXT("AExoGameMode: UExoChunkSubsystem is not available; cannot bootstrap the world."));
		return;
	}

	AExoWorldManager* Manager = AExoWorldManager::Find(World);
	if (!Manager)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.Name = FName(TEXT("ExoWorldManager"));
		Manager = World->SpawnActor<AExoWorldManager>(AExoWorldManager::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
		if (!Manager)
		{
			Params.Name = NAME_None;
			Manager = World->SpawnActor<AExoWorldManager>(AExoWorldManager::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
		}
	}
	if (!Manager)
	{
		UE_LOG(LogExoWorld, Error, TEXT("AExoGameMode: failed to spawn AExoWorldManager."));
		return;
	}

	if (!Manager->IsWorldReady())
	{
		Manager->InitializeWorld(ConfiguredSeed, ConfiguredSaveSlot, bResetSave);
	}

	// Same outdoor lighting on every machine (dedicated servers get nullptr and skip rendering).
	AExoWorldEnvironment::EnsureForWorld(World);

	bWorldBootstrapped = Manager->IsWorldReady();
	UE_LOG(LogExoWorld, Log, TEXT("AExoGameMode: world bootstrap %s (seed=%u, slot='%s')."),
		bWorldBootstrapped ? TEXT("complete") : TEXT("pending"), Manager->GetWorldSeed(), *Manager->GetSaveSlot());
}

APlayerStart* AExoGameMode::EnsureSpawnStart(const FVector& SpawnCm, float Yaw)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	APlayerStart* SpawnStart = nullptr;
	for (TActorIterator<APlayerStart> It(World); It; ++It)
	{
		if (It->PlayerStartTag == GSpawnStartTag)
		{
			SpawnStart = *It;
			break;
		}
	}

	const FRotator SpawnRotation(0.0f, Yaw, 0.0f);
	if (SpawnStart)
	{
		// Keep the shared start in sync with the current world seed / spawn point.
		SpawnStart->SetActorLocationAndRotation(SpawnCm, SpawnRotation);
		return SpawnStart;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	SpawnStart = World->SpawnActor<APlayerStart>(APlayerStart::StaticClass(), SpawnCm, SpawnRotation, Params);
	if (SpawnStart)
	{
		SpawnStart->PlayerStartTag = GSpawnStartTag;
	}
	return SpawnStart;
}

void AExoGameMode::HandleStartingNewPlayer_Implementation(APlayerController* NewPlayer)
{
	if (GetNetMode() != NM_Client)
	{
		// Make sure the world exists before the first pawn is placed (e.g. when the map already contains a
		// manager that was not initialized yet, or when a player joins after a regeneration).
		EnsureWorldBootstrapped();

		if (AExoWorldManager* Manager = AExoWorldManager::Find(GetWorld()))
		{
			if (!Manager->IsWorldReady())
			{
				Manager->InitializeWorld(ConfiguredSeed, ConfiguredSaveSlot, bResetSave);
			}
			if (Manager->IsWorldReady())
			{
				const FVector SpawnCm = Manager->GetSpawnPointCm();
				const float VistaYaw = ComputeVistaYaw(Manager->GetSubsystem(), SpawnCm);
				EnsureSpawnStart(SpawnCm, VistaYaw);
			}
		}
	}

	Super::HandleStartingNewPlayer_Implementation(NewPlayer);
}

AActor* AExoGameMode::ChoosePlayerStart_Implementation(AController* Player)
{
	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<APlayerStart> It(World); It; ++It)
		{
			if (It->PlayerStartTag == GSpawnStartTag && IsValid(*It))
			{
				return *It;
			}
		}
	}
	return Super::ChoosePlayerStart_Implementation(Player);
}

void AExoGameMode::RestartPlayerAtPlayerStart(AController* NewPlayer, AActor* StartSpot)
{
	// The default RestartPlayer path goes through RestartPlayerAtPlayerStart (not ...AtTransform),
	// so route it to the runtime world spawn ourselves.
	FTransform FinalTransform = StartSpot ? StartSpot->GetActorTransform() : FTransform::Identity;
	if (GetNetMode() != NM_Client)
	{
		if (AExoWorldManager* Manager = AExoWorldManager::Find(GetWorld()))
		{
			if (Manager->IsWorldReady())
			{
				const FVector SpawnCm = Manager->GetSpawnPointCm();
				const float VistaYaw = ComputeVistaYaw(Manager->GetSubsystem(), SpawnCm);
				FinalTransform = FTransform(FRotator(0.0f, VistaYaw, 0.0f), SpawnCm);
			}
		}
	}
	RestartPlayerAtTransform(NewPlayer, FinalTransform);
}

void AExoGameMode::RestartPlayerAtTransform(AController* NewPlayer, const FTransform& SpawnTransform)
{
	// The world seed defines the spawn point at runtime, so never trust the static PlayerStart baked
	// into the map. Place the pawn directly above the generated terrain surface (with a nice vista yaw).
	FTransform FinalTransform = SpawnTransform;
	if (GetNetMode() != NM_Client)
	{
		if (AExoWorldManager* Manager = AExoWorldManager::Find(GetWorld()))
		{
			if (Manager->IsWorldReady())
			{
				const FVector SpawnCm = Manager->GetSpawnPointCm();
				const float VistaYaw = ComputeVistaYaw(Manager->GetSubsystem(), SpawnCm);
				FinalTransform = FTransform(FRotator(0.0f, VistaYaw, 0.0f), SpawnCm);
				UE_LOG(LogExoWorld, Log, TEXT("Spawning player pawn at runtime world spawn (%.0f, %.0f, %.0f) yaw %.0f."),
					SpawnCm.X, SpawnCm.Y, SpawnCm.Z, VistaYaw);
			}
		}
	}
	Super::RestartPlayerAtTransform(NewPlayer, FinalTransform);
}

float AExoGameMode::ComputeVistaYaw(const UExoChunkSubsystem* Subsystem, const FVector& SpawnCm)
{
	if (!Subsystem || !Subsystem->IsWorldInitialized())
	{
		return 0.0f;
	}

	// World is Z-up: query terrain height along 16 horizontal directions and prefer a skyline that rises
	// in the distance (a mountain or ridge) without a wall directly in front of the player.
	// The returned yaw matches FRotator::Yaw / APlayerStart rotation: 0 faces +X, +90 faces +Y.
	// GetTerrainHeightCm(FirstHorizontalCm, SecondHorizontalCm) takes world X and world Y.
	const float SpawnX = static_cast<float>(SpawnCm.X);
	const float SpawnY = static_cast<float>(SpawnCm.Y);
	const float BaseHeightCm = Subsystem->GetTerrainHeightCm(SpawnX, SpawnY);
	constexpr int32 NumDirections = 16;
	constexpr float DistancesCm[3] = { 3000.0f, 6000.0f, 10500.0f };

	float BestScore = -TNumericLimits<float>::Max();
	float BestYaw = 0.0f;

	for (int32 DirIndex = 0; DirIndex < NumDirections; ++DirIndex)
	{
		const float Yaw = (360.0f / static_cast<float>(NumDirections)) * static_cast<float>(DirIndex);
		const float YawRad = FMath::DegreesToRadians(Yaw);
		const float DirX = FMath::Cos(YawRad);
		const float DirY = FMath::Sin(YawRad);

		float Rise[3];
		for (int32 i = 0; i < 3; ++i)
		{
			const float X = SpawnX + DirX * DistancesCm[i];
			const float Y = SpawnY + DirY * DistancesCm[i];
			Rise[i] = Subsystem->GetTerrainHeightCm(X, Y) - BaseHeightCm;
		}

		// Far landmarks dominate; a nearby rise means we would stare at a wall, so penalise it.
		float Score = 0.2f * Rise[0] + 0.35f * Rise[1] + 0.45f * Rise[2];
		if (Rise[0] > 700.0f)
		{
			Score -= (Rise[0] - 700.0f) * 2.0f;
		}
		// Mild preference for looking across open, slightly descending ground over looking uphill.
		if (Rise[0] < -150.0f)
		{
			Score += 150.0f;
		}

		if (Score > BestScore)
		{
			BestScore = Score;
			BestYaw = Yaw;
		}
	}

	return BestYaw;
}
