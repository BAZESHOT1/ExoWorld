// ExoWorld Stage 4 — player profile (name / accent / team) + survival stats (Health / Water / Energy) (Agent CORE).
#include "Stage4/ExoProfileComponent.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Construction/ExoBaseSummary.h"
#include "Core/ExoDisplayName.h"
#include "Core/ExoLog.h"
#include "UI/ExoLocalization.h"
#include "Water/ExoWaterSimulation.h"
#include "World/ExoWorldManager.h"

#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Net/UnrealNetwork.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	// Survival tuning (per second unless noted) — see STAGE_4_UI_ARCHITECTURE.md §3.
	constexpr float GEnergySprintDrainPerSec = 7.0f;
	constexpr float GEnergyRegenPerSec = 10.0f;
	constexpr float GEnergyRegenDelaySec = 0.8f;
	constexpr float GWaterDrainPerSec = 0.10f;
	constexpr float GDrinkRestore = 30.0f;
	constexpr double GDrinkCooldownSeconds = 1.2;
	constexpr float GHealthRegenPerSec = 1.2f;
	constexpr float GHealthDrainPerSec = 0.8f;
	constexpr float GDehydrationWaterThreshold = 35.0f;
	/** Stage 5.2: health drains to 0 (no hard floor); reaching 0 kills the player. */
	constexpr float GHealthFloor = 0.0f;
	constexpr float GWaterDrinkRayCm = 280.0f;
	constexpr float GSprintMinSpeedCmS = 60.0f;
	constexpr float GMaxFrameDeltaSeconds = 0.5f;
	constexpr float GStatBroadcastIntervalSeconds = 0.1f;
	constexpr double GProfileAutosaveIntervalSeconds = 3.0;
	constexpr int32 GDisplayNameMaxChars = 20;
	constexpr int32 GMaxAccentIndex = 5;

	/** Trims, strips control characters, collapses inner whitespace and caps at 20 characters. */
	FString SanitizeDisplayName(const FString& InName)
	{
		FString Out;
		Out.Reserve(FMath::Min(InName.Len(), GDisplayNameMaxChars));
		bool bPendingSpace = false;
		for (const TCHAR C : InName)
		{
			if (C < 0x20 || C == 0x7F)
			{
				continue; // control characters (including newlines/tabs) are dropped
			}
			const bool bSpace = FChar::IsWhitespace(C);
			if (bSpace)
			{
				bPendingSpace = Out.Len() > 0;
				continue;
			}
			if (bPendingSpace)
			{
				if (Out.Len() + 1 >= GDisplayNameMaxChars)
				{
					break;
				}
				Out.AppendChar(TEXT(' '));
				bPendingSpace = false;
			}
			Out.AppendChar(C);
			if (Out.Len() >= GDisplayNameMaxChars)
			{
				break;
			}
		}
		return Out.TrimStartAndEnd();
	}

	FString DefaultDisplayName()
	{
		return EXOLOC("Выживший", "Survivor");
	}

	FString SanitizeProfileSlotFolder(const FString& InSlot)
	{
		FString Out;
		Out.Reserve(FMath::Min(InSlot.Len(), 64));
		for (const TCHAR C : InSlot)
		{
			const bool bAlpha = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z'));
			const bool bDigit = C >= TEXT('0') && C <= TEXT('9');
			if (bAlpha || bDigit || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
				if (Out.Len() >= 64)
				{
					break;
				}
			}
		}
		return Out;
	}
}

UExoProfileComponent::UExoProfileComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	SetIsReplicatedByDefault(true);

	DisplayName = TEXT("Выживший");
	AccentIndex = 0;
	TeamId = 0;
	Health = StatMax;
	Water = StatMax;
	Energy = StatMax;
}

void UExoProfileComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(UExoProfileComponent, DisplayName);
	DOREPLIFETIME(UExoProfileComponent, AccentIndex);
	DOREPLIFETIME(UExoProfileComponent, TeamId);
	DOREPLIFETIME_CONDITION(UExoProfileComponent, Health, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(UExoProfileComponent, Water, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(UExoProfileComponent, Energy, COND_OwnerOnly);
}

void UExoProfileComponent::BeginPlay()
{
	Super::BeginPlay();
	Health = FMath::Clamp(Health, 0.0f, StatMax);
	Water = FMath::Clamp(Water, 0.0f, StatMax);
	Energy = FMath::Clamp(Energy, 0.0f, StatMax);
	AccentIndex = static_cast<uint8>(FMath::Clamp<int32>(AccentIndex, 0, GMaxAccentIndex));
	if (DisplayName.IsEmpty())
	{
		DisplayName = DefaultDisplayName();
	}
}

void UExoProfileComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (IsAuthority() && bDiskLoaded)
	{
		SaveToDisk();
	}
	Super::EndPlay(EndPlayReason);
}

AExoPlayerController* UExoProfileComponent::GetOwnerController() const
{
	return Cast<AExoPlayerController>(GetOwner());
}

bool UExoProfileComponent::IsAuthority() const
{
	const AActor* Owner = GetOwner();
	return Owner ? Owner->HasAuthority() : true;
}

void UExoProfileComponent::BroadcastChanged()
{
	OnChanged.Broadcast();
}

void UExoProfileComponent::ResetCooldowns()
{
	// Real-time clocks restart on a fresh profile load so an old timestamp can never block a drink/save.
	LastDrinkTimeSeconds = -100.0;
	LastSaveRealTime = -1000.0;
	LastStatBroadcastRealTime = -1000.0;
	SprintIdleSeconds = 0.0f;
}

// ============================================================================ profile

int32 UExoProfileComponent::GetUniquePlayerId() const
{
	const AExoPlayerController* PC = GetOwnerController();
	return (PC && PC->PlayerState) ? PC->PlayerState->GetPlayerId() : 0;
}

FString UExoProfileComponent::GetEffectiveName() const
{
	const FString Clean = SanitizeDisplayName(DisplayName);
	if (!Clean.IsEmpty())
	{
		return Clean;
	}
	return FString::Printf(TEXT("%s-%d"), *DefaultDisplayName(), GetUniquePlayerId());
}

void UExoProfileComponent::RequestSetProfile(const FString& NewName, uint8 NewAccent)
{
	const FString CleanName = SanitizeDisplayName(NewName);
	const uint8 ClampedAccent = static_cast<uint8>(FMath::Clamp<int32>(NewAccent, 0, GMaxAccentIndex));
	AExoPlayerController* PC = GetOwnerController();
	// Stage 5.6 follow-up (Agent NAMETAGS): remember the nickname this local player chose on THIS machine. A remote
	// client's replicated profile belongs to the host's save (LoadFromDisk on the server loads the host's profile.exop for
	// every PC), so the controller advertises this stored nickname to the server after joining (Server_SetDisplayName).
	if (PC && PC->IsLocalController())
	{
		ExoNameTag::SetLocalProfileName(CleanName);
	}
	if (IsAuthority())
	{
		ApplyProfileServer(CleanName, ClampedAccent);
	}
	else
	{
		Server_SetProfile(CleanName, ClampedAccent);
	}
	// Push the new nickname into the replicated PlayerState name right away (the 0.5 s controller poll is the safety net).
	if (PC && PC->IsLocalController())
	{
		PC->SyncDisplayNameToServer();
	}
}

void UExoProfileComponent::Server_SetProfile_Implementation(const FString& NewName, uint8 NewAccent)
{
	if (!IsAuthority())
	{
		return;
	}
	ApplyProfileServer(NewName, static_cast<uint8>(FMath::Clamp<int32>(NewAccent, 0, GMaxAccentIndex)));
}

void UExoProfileComponent::ApplyProfileServer(const FString& NewName, uint8 NewAccent)
{
	FString CleanName = SanitizeDisplayName(NewName);
	if (CleanName.IsEmpty())
	{
		CleanName = DefaultDisplayName();
	}
	const uint8 ClampedAccent = static_cast<uint8>(FMath::Clamp<int32>(NewAccent, 0, GMaxAccentIndex));
	if (DisplayName == CleanName && AccentIndex == ClampedAccent)
	{
		return;
	}
	DisplayName = CleanName;
	AccentIndex = ClampedAccent;
	bDirty = true;
	BroadcastChanged();
	// Listen host / standalone: the local player's own profile changed -> keep the replicated PlayerState name in sync
	// (remote client PCs on the host are not local controllers and never advertise from here; their owner client does).
	if (AExoPlayerController* PC = GetOwnerController())
	{
		if (PC->IsLocalController())
		{
			PC->SyncDisplayNameToServer();
		}
	}
}

void UExoProfileComponent::OnRep_Profile()
{
	BroadcastChanged();
	// Client: the replicated profile arrived / changed. Sync (on a client this advertises the locally stored nickname;
	// harmless if nothing changed).
	if (AExoPlayerController* PC = GetOwnerController())
	{
		if (PC->IsLocalController())
		{
			PC->SyncDisplayNameToServer();
		}
	}
}

void UExoProfileComponent::OnRep_Stats()
{
	BroadcastChanged();
}

// ============================================================================ survival stats

void UExoProfileComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (!IsAuthority())
	{
		return;
	}

	const double NowReal = FPlatformTime::Seconds();
	if (!bDiskLoaded)
	{
		AActor* Owner = GetOwner();
		AExoWorldManager* Manager = Owner && Owner->GetWorld() ? AExoWorldManager::Find(Owner->GetWorld()) : nullptr;
		if (Manager && Manager->IsWorldReady())
		{
			LoadFromDisk();
		}
		return;
	}

	// Stage 5.2: dead players are frozen until they pick a respawn point (no stat drain / regen / drink).
	if (bDead)
	{
		return;
	}
	// Stage 5.5 (Agent COMMANDS): Creative / Spectator are invulnerable — no health, water or energy drain.
	if (IsDrainImmune())
	{
		return;
	}
	if (Health <= 0.0f)
	{
		// Health already at 0 (dehydration drain, damage or loading a dead save): die once and open the spawn select.
		bDead = true;
		bDirty = true;
		BroadcastChanged();
		if (AExoPlayerController* PC = GetOwnerController())
		{
			PC->NotifyPlayerDied();
		}
		return;
	}

	const float Dt = FMath::Clamp(DeltaTime, 0.0f, GMaxFrameDeltaSeconds);
	if (Dt > 0.0f)
	{
		bool bChanged = false;

		// ---- Energy: drains while sprinting and moving; regenerates after 0.8 s of not sprint-moving.
		bool bSprintingMoving = false;
		if (const AExoPlayerController* PC = GetOwnerController())
		{
			if (const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn()))
			{
				bSprintingMoving = Char->IsSprinting() && Char->GetVelocity().Size2D() > GSprintMinSpeedCmS;
			}
		}
		const float OldEnergy = Energy;
		if (bSprintingMoving)
		{
			SprintIdleSeconds = 0.0f;
			Energy = FMath::Clamp(Energy - GEnergySprintDrainPerSec * Dt, 0.0f, StatMax);
		}
		else
		{
			SprintIdleSeconds += Dt;
			if (SprintIdleSeconds >= GEnergyRegenDelaySec)
			{
				Energy = FMath::Clamp(Energy + GEnergyRegenPerSec * Dt, 0.0f, StatMax);
			}
		}
		if (!FMath::IsNearlyEqual(OldEnergy, Energy, 0.0001f))
		{
			bChanged = true;
		}

		// ---- Water: slow drain over time (about 16 minutes from 100 to 0).
		const float OldWater = Water;
		Water = FMath::Clamp(Water - GWaterDrainPerSec * Dt, 0.0f, StatMax);
		if (!FMath::IsNearlyEqual(OldWater, Water, 0.0001f))
		{
			bChanged = true;
		}

		// ---- Health: regenerates while hydrated; drains to 0 when fully dehydrated (Stage 5.2: death at 0).
		const float OldHealth = Health;
		if (Water > GDehydrationWaterThreshold && Health < StatMax)
		{
			Health = FMath::Clamp(Health + GHealthRegenPerSec * Dt, 0.0f, StatMax);
		}
		else if (Water <= 0.0f)
		{
			Health = FMath::Clamp(Health - GHealthDrainPerSec * Dt, GHealthFloor, StatMax);
		}
		if (!FMath::IsNearlyEqual(OldHealth, Health, 0.0001f))
		{
			bChanged = true;
		}

		if (bChanged)
		{
			bDirty = true;
			if (NowReal - LastStatBroadcastRealTime >= GStatBroadcastIntervalSeconds)
			{
				LastStatBroadcastRealTime = NowReal;
				BroadcastChanged();
			}
		}

		// ---- Death: health reached 0 -> mark dead once and let the controller open the spawn select screen.
		if (Health <= 0.0f && !bDead)
		{
			Health = 0.0f;
			bDead = true;
			bDirty = true;
			UE_LOG(LogExoWorld, Log, TEXT("Profile: %s died (dehydration)."), *GetEffectiveName());
			BroadcastChanged();
			if (AExoPlayerController* PC = GetOwnerController())
			{
				PC->NotifyPlayerDied();
			}
		}
	}

	if (bDirty && NowReal - LastSaveRealTime >= GProfileAutosaveIntervalSeconds)
	{
		SaveToDisk();
	}
}

bool UExoProfileComponent::HasWaterSourceNearby() const
{
	const AExoPlayerController* PC = GetOwnerController();
	if (!PC)
	{
		return false;
	}
	const APawn* Pawn = PC->GetPawn();
	if (!Pawn)
	{
		return false;
	}
	UExoWaterSubsystem* WaterSub = UExoWaterSubsystem::Get(this);
	if (!WaterSub || !WaterSub->IsWorldInitialized())
	{
		return false;
	}
	if (const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(Pawn))
	{
		if (Char->IsInWater())
		{
			return true;
		}
	}
	const FVector PawnLoc = Pawn->GetActorLocation();
	const FVector Feet = PawnLoc - FVector(0.0, 0.0, 80.0);
	if (WaterSub->QueryWaterAt(Feet).bInWater || WaterSub->QueryWaterAt(PawnLoc).bInWater)
	{
		return true;
	}
	FVector ViewLoc = FVector::ZeroVector;
	FRotator ViewRot = FRotator::ZeroRotator;
	const_cast<AExoPlayerController*>(PC)->GetPlayerViewPoint(ViewLoc, ViewRot);
	if (ViewLoc.IsNearlyZero())
	{
		ViewLoc = PawnLoc + FVector(0.0, 0.0, 60.0);
		ViewRot = PC->GetControlRotation();
	}
	float OutDist = 0.0f;
	FVector OutHit = FVector::ZeroVector;
	float OutSurfaceZ = 0.0f;
	return WaterSub->RaycastWater(ViewLoc, ViewRot.Vector(), GWaterDrinkRayCm, OutDist, OutHit, OutSurfaceZ);
}

bool UExoProfileComponent::Server_Drink()
{
	if (!IsAuthority() || bDead)
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	if (LastDrinkTimeSeconds > 0.0 && Now - LastDrinkTimeSeconds < GDrinkCooldownSeconds)
	{
		return false;
	}
	LastDrinkTimeSeconds = Now;
	Water = FMath::Clamp(Water + GDrinkRestore, 0.0f, StatMax);
	bDirty = true;
	BroadcastChanged();
	return true;
}

void UExoProfileComponent::Server_RequestDrink_Implementation()
{
	if (!IsAuthority())
	{
		return;
	}
	// Server-side validation: only allow drinking when a water source is actually within reach.
	if (!HasWaterSourceNearby())
	{
		return;
	}
	Server_Drink();
}

bool UExoProfileComponent::Server_Eat(FName ItemId)
{
	if (!IsAuthority() || bDead || ItemId.IsNone() || !ExoItems::IsEdible(ItemId))
	{
		return false;
	}
	AExoPlayerController* PC = GetOwnerController();
	UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	if (!Inv || Inv->CountItem(ItemId) <= 0)
	{
		return false;
	}
	if (!Inv->ConsumeItem(ItemId, 1))
	{
		return false;
	}
	float NewHealth = Health;
	float NewWater = Water;
	float NewEnergy = Energy;
	ExoItems::ApplyFoodEffect(ItemId, NewHealth, NewWater, NewEnergy);
	Health = FMath::Clamp(NewHealth, 0.0f, StatMax);
	Water = FMath::Clamp(NewWater, 0.0f, StatMax);
	Energy = FMath::Clamp(NewEnergy, 0.0f, StatMax);
	bDirty = true;
	BroadcastChanged();
	UE_LOG(LogExoWorld, Verbose, TEXT("Profile: ate %s -> health %.1f, water %.1f, energy %.1f."), *ItemId.ToString(), Health, Water, Energy);
	return true;
}

void UExoProfileComponent::Server_RequestEat_Implementation(FName ItemId)
{
	if (!IsAuthority())
	{
		return;
	}
	Server_Eat(ItemId);
}

void UExoProfileComponent::RequestEat(FName ItemId)
{
	if (IsAuthority())
	{
		Server_Eat(ItemId);
	}
	else
	{
		Server_RequestEat(ItemId);
	}
}

bool UExoProfileComponent::IsDrainImmune() const
{
	const AExoPlayerController* PC = GetOwnerController();
	return PC && (PC->IsCreative() || PC->IsSpectator());
}

void UExoProfileComponent::Server_TakeDamage(float Amount, const TCHAR* Cause)
{
	if (!IsAuthority() || !FMath::IsFinite(Amount) || Amount <= 0.0f)
	{
		return;
	}
	// Stage 5.5 (Agent COMMANDS): Creative / Spectator take no damage (Server_Kill / /kill still works).
	if (IsDrainImmune())
	{
		UE_LOG(LogExoWorld, Verbose, TEXT("Profile: %s ignores %.1f damage (%s) in gamemode %d."), *GetEffectiveName(), Amount, Cause ? Cause : TEXT("unknown"), GetOwnerController()->GetGamemode());
		return;
	}
	const float Before = Health;
	Health = FMath::Clamp(Health - Amount, GHealthFloor, StatMax);
	bDirty = true;
	BroadcastChanged();
	UE_LOG(LogExoWorld, Verbose, TEXT("Profile: %.1f damage (%s) -> health %.1f (was %.1f)."), Amount, Cause ? Cause : TEXT("unknown"), Health, Before);
	if (Health <= 0.0f && !bDead)
	{
		bDead = true;
		UE_LOG(LogExoWorld, Log, TEXT("Profile: %s died (%s)."), *GetEffectiveName(), Cause ? Cause : TEXT("unknown"));
		if (AExoPlayerController* PC = GetOwnerController())
		{
			PC->NotifyPlayerDied();
		}
	}
}

void UExoProfileComponent::Server_Kill(const TCHAR* Cause)
{
	if (!IsAuthority())
	{
		return;
	}
	Health = 0.0f;
	bDirty = true;
	BroadcastChanged();
	if (!bDead)
	{
		bDead = true;
		UE_LOG(LogExoWorld, Log, TEXT("Profile: %s killed (%s)."), *GetEffectiveName(), Cause ? Cause : TEXT("kill"));
		if (AExoPlayerController* PC = GetOwnerController())
		{
			PC->NotifyPlayerDied();
		}
	}
}

void UExoProfileComponent::Server_RequestKill_Implementation()
{
	if (!IsAuthority())
	{
		return;
	}
	Server_Kill(TEXT("request"));
}

void UExoProfileComponent::ReviveAfterRespawn()
{
	if (!IsAuthority())
	{
		return;
	}
	ExoBase::ApplyRespawnVitals(Health, Water, Energy);
	Health = FMath::Clamp(Health, 0.0f, StatMax);
	Water = FMath::Clamp(Water, 0.0f, StatMax);
	Energy = FMath::Clamp(Energy, 0.0f, StatMax);
	bDead = false;
	bDirty = true;
	LastStatBroadcastRealTime = -1000.0;
	BroadcastChanged();
}

bool UExoProfileComponent::Server_Heal()
{
	if (!IsAuthority() || bDead || Health <= 0.0f)
	{
		return false;
	}
	const float OldHealth = Health;
	const float OldWater = Water;
	const float OldEnergy = Energy;
	Health = StatMax;
	Water = StatMax;
	Energy = StatMax;
	bDirty = true;
	LastStatBroadcastRealTime = -1000.0;
	BroadcastChanged();
	UE_LOG(LogExoWorld, Log, TEXT("Profile: %s healed (health %.0f->100, water %.0f->100, energy %.0f->100)."),
		*GetEffectiveName(), OldHealth, OldWater, OldEnergy);
	return true;
}

// ============================================================================ persistence

bool UExoProfileComponent::ResolveSaveFilePath(FString& OutPath) const
{
	const AExoPlayerController* PC = GetOwnerController();
	const UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (!World)
	{
		return false;
	}
	const AExoWorldManager* Manager = AExoWorldManager::Find(World);
	if (!Manager || !Manager->IsWorldReady())
	{
		return false;
	}
	const FString Slot = SanitizeProfileSlotFolder(Manager->GetSaveSlot());
	if (Slot.IsEmpty())
	{
		return false;
	}
	OutPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), Slot, TEXT("profile.exop"));
	return true;
}

void UExoProfileComponent::SaveToDisk()
{
	if (!IsAuthority())
	{
		return;
	}
	FString Path;
	if (!ResolveSaveFilePath(Path))
	{
		return;
	}

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("version"), 1);
	Root->SetStringField(TEXT("displayName"), DisplayName);
	Root->SetNumberField(TEXT("accentIndex"), static_cast<int32>(AccentIndex));
	Root->SetNumberField(TEXT("teamId"), TeamId);
	Root->SetNumberField(TEXT("health"), Health);
	Root->SetNumberField(TEXT("water"), Water);
	Root->SetNumberField(TEXT("energy"), Energy);

	FString Json;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
	FJsonSerializer::Serialize(Root, Writer);

	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
	const FString TempPath = Path + TEXT(".tmp");
	if (!FFileHelper::SaveStringToFile(Json, *TempPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Profile: failed to write '%s'."), *TempPath);
		return;
	}
	if (!IFileManager::Get().Move(*Path, *TempPath, true, true))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Profile: failed to move '%s' -> '%s'."), *TempPath, *Path);
		return;
	}
	LastSaveRealTime = FPlatformTime::Seconds();
	bDirty = false;
	UE_LOG(LogExoSave, Verbose, TEXT("Profile saved to %s."), *Path);
}

void UExoProfileComponent::LoadFromDisk()
{
	if (!IsAuthority())
	{
		return;
	}
	FString Path;
	if (!ResolveSaveFilePath(Path))
	{
		return;
	}

	FString Json;
	bool bLoaded = false;
	if (IFileManager::Get().FileExists(*Path) && FFileHelper::LoadFileToString(Json, *Path))
	{
		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		if (FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid())
		{
			FString Name;
			if (Root->TryGetStringField(TEXT("displayName"), Name))
			{
				DisplayName = SanitizeDisplayName(Name);
			}
			if (DisplayName.IsEmpty())
			{
				DisplayName = DefaultDisplayName();
			}
			double Number = 0.0;
			if (Root->TryGetNumberField(TEXT("accentIndex"), Number))
			{
				AccentIndex = static_cast<uint8>(FMath::Clamp(static_cast<int32>(Number), 0, GMaxAccentIndex));
			}
			if (Root->TryGetNumberField(TEXT("teamId"), Number))
			{
				TeamId = static_cast<int32>(Number);
			}
			if (Root->TryGetNumberField(TEXT("health"), Number))
			{
				Health = FMath::Clamp(static_cast<float>(Number), GHealthFloor, StatMax);
			}
			if (Root->TryGetNumberField(TEXT("water"), Number))
			{
				Water = FMath::Clamp(static_cast<float>(Number), 0.0f, StatMax);
			}
			if (Root->TryGetNumberField(TEXT("energy"), Number))
			{
				Energy = FMath::Clamp(static_cast<float>(Number), 0.0f, StatMax);
			}
			bLoaded = true;
			UE_LOG(LogExoSave, Log, TEXT("Profile loaded from %s (%s)."), *Path, *GetEffectiveName());
		}
		else
		{
			UE_LOG(LogExoSave, Warning, TEXT("Profile: '%s' is corrupt; using defaults."), *Path);
		}
	}

	bDiskLoaded = true;
	ResetCooldowns();
	bDirty = !bLoaded; // fresh profile is persisted on the next save tick / EndPlay
	if (bLoaded)
	{
		LastSaveRealTime = FPlatformTime::Seconds();
	}
	BroadcastChanged();
}
