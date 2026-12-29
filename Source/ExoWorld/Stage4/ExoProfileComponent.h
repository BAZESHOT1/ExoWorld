// ExoWorld Stage 4 — player profile (display name / accent / team) + real survival stats (Health / Water / Energy).
// Attached to AExoPlayerController; server-authoritative, owner-replicated. Contract file — implemented by Agent CORE.
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "ExoProfileComponent.generated.h"

class AExoPlayerController;
class AExoPlayerCharacter;

DECLARE_MULTICAST_DELEGATE(FOnExoProfileChanged);

UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoProfileComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UExoProfileComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	// ------------------------------------------------------------------ profile (character editor + chat names)
	UPROPERTY(ReplicatedUsing = OnRep_Profile)
	FString DisplayName;

	/** Palette index 0..5 for the player accent colour (character page preview + chat name colour variation). */
	UPROPERTY(ReplicatedUsing = OnRep_Profile)
	uint8 AccentIndex = 0;

	UPROPERTY(Replicated)
	int32 TeamId = 0;

	/** Sanitised display name (1..20 chars, control chars stripped); falls back to a name derived from the unique player id. */
	FString GetEffectiveName() const;
	/** Unique network id of the owning player (APlayerState::GetPlayerId; 0 when unavailable). */
	int32 GetUniquePlayerId() const;
	/** Server + local UI: change display name / accent (validated, replicated to everyone via the owner). */
	void RequestSetProfile(const FString& NewName, uint8 NewAccent);
	UFUNCTION(Server, Reliable)
	void Server_SetProfile(const FString& NewName, uint8 NewAccent);

	// ------------------------------------------------------------------ survival stats (0..100, real mechanics)
	/** Health: regenerates slowly while hydrated; drains to 0 when fully dehydrated. Stage 5.2: reaching 0 kills the player (spawn select). */
	UPROPERTY(ReplicatedUsing = OnRep_Stats)
	float Health = 100.0f;

	/** Water: slowly drains over time; restored by drinking ([F] near water, cooldown 1.2 s). */
	UPROPERTY(ReplicatedUsing = OnRep_Stats)
	float Water = 100.0f;

	/** Energy / stamina: drains while sprinting, regenerates when resting. */
	UPROPERTY(ReplicatedUsing = OnRep_Stats)
	float Energy = 100.0f;

	static constexpr float StatMax = 100.0f;
	float GetHealth01() const { return FMath::Clamp(Health / StatMax, 0.0f, 1.0f); }
	float GetWater01() const { return FMath::Clamp(Water / StatMax, 0.0f, 1.0f); }
	float GetEnergy01() const { return FMath::Clamp(Energy / StatMax, 0.0f, 1.0f); }

	/** Server: drink at water (sets Water up, returns false during cooldown or while dead). */
	bool Server_Drink();
	/** Server: external damage (falls/future hazards). Reaching 0 health triggers NotifyPlayerDied once. */
	void Server_TakeDamage(float Amount, const TCHAR* Cause);
	/** Client request used by [F] interaction on water. */
	UFUNCTION(Server, Reliable)
	void Server_RequestDrink();

	// ------------------------------------------------------------------ death / respawn (Stage 5.2)
	/** True once Health reached 0; cleared by ReviveAfterRespawn (server authority state). */
	bool IsDead() const { return bDead; }
	/** Server: kills the owner (Health = 0) and notifies the controller once (ExoKill / dehydration path). */
	void Server_Kill(const TCHAR* Cause = TEXT("kill"));
	/** Client request: ask the server to kill this player (ExoKill on a network client). */
	UFUNCTION(Server, Reliable)
	void Server_RequestKill();
	/** Server: revive after choosing a respawn point: Health = 100, Water/Energy at least 60, bDead cleared. */
	void ReviveAfterRespawn();
	/**
	 * Stage 5.5 (Agent COMMANDS): /heal — restores Health/Water/Energy to 100 on the server. Returns false while dead
	 * (the dead player has to respawn first). Works in every gamemode.
	 */
	bool Server_Heal();
	/**
	 * Stage 5.5: true when the owning player's gamemode is immune to survival drain and damage (Creative / Spectator).
	 * Creative and Spectator never lose Health/Water/Energy and Server_TakeDamage is ignored for them.
	 */
	bool IsDrainImmune() const;

	// ------------------------------------------------------------------ eating (edible food items: berries, mushroom)
	/**
	 * Server: eats one edible item from the owning player's inventory. Validates ExoItems::IsEdible(ItemId) and
	 * CountItem(ItemId) > 0, consumes one item, applies ExoItems::ApplyFoodEffect(Health, Water, Energy),
	 * clamps the stats to 0..100, marks the profile dirty and broadcasts OnChanged. Returns true when eaten.
	 */
	bool Server_Eat(FName ItemId);
	/** Client request used by the inventory/crafting context menu ("Съесть" / "Eat"). */
	UFUNCTION(Server, Reliable)
	void Server_RequestEat(FName ItemId);
	/** Wrapper: authority -> Server_Eat, client -> Server_RequestEat RPC. */
	void RequestEat(FName ItemId);

	FOnExoProfileChanged OnChanged;

	// ------------------------------------------------------------------ persistence (profile.exop in the slot folder, server)
	void SaveToDisk();
	void LoadFromDisk();

	UFUNCTION()
	void OnRep_Profile();

	UFUNCTION()
	void OnRep_Stats();

private:
	AExoPlayerController* GetOwnerController() const;
	bool IsAuthority() const;
	void BroadcastChanged();
	void ApplyProfileServer(const FString& NewName, uint8 NewAccent);
	bool HasWaterSourceNearby() const;
	bool ResolveSaveFilePath(FString& OutPath) const;
	void ResetCooldowns();
	double LastDrinkTimeSeconds = -100.0;
	double LastSaveRealTime = -1000.0;
	float SprintIdleSeconds = 0.0f;
	double LastStatBroadcastRealTime = -1000.0;
	bool bDirty = false;
	bool bDiskLoaded = false;
	/** Stage 5.2: set once Health hits 0 on the authority; cleared on respawn. */
	bool bDead = false;
};
