#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "Core/ExoTypes.h"
#include "ExoGameMode.generated.h"

class AExoWorldManager;
class UExoChunkSubsystem;
class APlayerStart;

/**
 * Game mode for ExoWorld (Stage 1).
 *
 * Server / standalone only:
 *  - Resolves the world configuration in InitGame(): URL options (?Seed= ?SaveSlot= ?ResetSave=1) override
 *    UExoWorldSettings, and command line switches (-Seed= -SaveSlot= -ResetSave) override those.
 *  - Spawns AExoWorldManager if the map does not already contain one and initializes the authoritative world
 *    (deterministic chunk streaming, saved deltas, op log, debris field) before the first player spawns.
 *  - Makes sure the outdoor lighting rig exists (AExoWorldEnvironment).
 *  - Keeps a single tagged APlayerStart at the world spawn point, facing a scenic yaw.
 *
 * Default classes: AExoPlayerCharacter / AExoPlayerController / AExoHUD.
 */
UCLASS()
class EXOWORLD_API AExoGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	AExoGameMode();

	virtual void InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage) override;
	virtual void HandleStartingNewPlayer_Implementation(APlayerController* NewPlayer) override;
	virtual AActor* ChoosePlayerStart_Implementation(AController* Player) override;
	virtual void RestartPlayerAtPlayerStart(AController* NewPlayer, AActor* StartSpot) override;
	virtual void RestartPlayerAtTransform(AController* NewPlayer, const FTransform& SpawnTransform) override;

	/**
	 * Scenic look yaw (degrees, FRotator::Yaw convention) for a viewer at SpawnCm: samples the terrain around
	 * the spawn and picks the direction with the most interesting skyline (rising landmarks far away, no
	 * wall directly in the face). Used as the tagged APlayerStart yaw, which becomes the pawn's initial view.
	 */
	static float ComputeVistaYaw(const UExoChunkSubsystem* Subsystem, const FVector& SpawnCm);

	UFUNCTION(BlueprintPure, Category = "ExoWorld|World")
	int32 GetConfiguredSeed() const { return static_cast<int32>(ConfiguredSeed); }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|World")
	FString GetConfiguredSaveSlot() const { return ConfiguredSaveSlot; }

	UFUNCTION(BlueprintPure, Category = "ExoWorld|World")
	bool ShouldResetSave() const { return bResetSave; }

	/** Resolved quality preset (URL ?Quality=Low|Medium|High|Ultra, command line -Quality=, else UExoWorldSettings::Quality). */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|World")
	EExoQualityPreset GetConfiguredQuality() const { return ConfiguredQuality; }

	/** True when the main menu is skipped (?SkipMenu=1 / -ExoSkipMenu) or the session is a client/dedicated server. */
	UFUNCTION(BlueprintPure, Category = "ExoWorld|World")
	bool ShouldSkipMainMenu() const;

private:
	/** Parses URL options, command line and UExoWorldSettings into ConfiguredSeed / ConfiguredSaveSlot / bResetSave. */
	void ResolveConfiguration(const FString& Options);

	/** Spawns the world manager (when missing), initializes the world and ensures the lighting rig. */
	void EnsureWorldBootstrapped();

	/** Creates or moves the single tagged spawn APlayerStart. */
	APlayerStart* EnsureSpawnStart(const FVector& SpawnCm, float Yaw);

	uint32 ConfiguredSeed = 20261227;
	FString ConfiguredSaveSlot = TEXT("Stage1");
	bool bResetSave = false;
	bool bWorldBootstrapped = false;
	/** Stage 3.1: resolved quality preset; applied to the settings CDO before the world boots. */
	EExoQualityPreset ConfiguredQuality = EExoQualityPreset::Medium;
	bool bQualityFromOption = false;
	/** Stage 4: true when launched with ?SkipMenu=1 / -ExoSkipMenu (QA, tests, quick resume). */
	bool bSkipMenuOption = false;
};
