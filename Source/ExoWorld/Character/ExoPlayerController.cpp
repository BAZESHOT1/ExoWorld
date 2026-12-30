#include "Character/ExoPlayerController.h"

#include "Character/ExoPlayerCharacter.h"
#include "Trees/ExoStickPileActor.h"
#include "Trees/ExoTreeRegistry.h"
#include "Trees/ExoTreeSubsystem.h"
#include "Core/ExoDisplayName.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Gameplay/ExoGameMode.h"
#include "Mining/ExoMiningTools.h"
#include "Physics/ExoDebrisField.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "Rocks/ExoLooseRockSubsystem.h"
#include "Rocks/ExoLooseRockWorldActor.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Vegetation/ExoVegetationSubsystem.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoRiverSources.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"
#include "World/ExoChunkActor.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"
#include "Stage4/ExoInteraction.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoStructureActor.h"
#include "Construction/ExoVehiclePhysics.h"
#include "Construction/ExoIndustryRegistry.h"
#include "UI/ExoLocalization.h"
#include "UI/ExoUISubsystem.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/InputComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"
#include "InputCoreTypes.h"
#include "Net/UnrealNetwork.h"
#include "UnrealClient.h"

#include <type_traits>

namespace
{
	constexpr float GToastDefaultDuration = 3.0f;
	constexpr double GSyncRetryIntervalSeconds = 1.25;
	constexpr double GSyncStallSeconds = 3.0;

	/**
	 * Detection idiom for AExoDebrisField::SpawnWaterProbe(Location, Density, SizeCm), which Agent A6
	 * adds to the debris field in parallel. Calling through this keeps the water console command
	 * compiling whether or not the method has landed yet, and it is used automatically once present.
	 */
	template <typename T, typename = void>
	struct THasSpawnWaterProbe : std::false_type {};

	template <typename T>
	struct THasSpawnWaterProbe<T, std::void_t<decltype(std::declval<T&>().SpawnWaterProbe(
		std::declval<const FVector&>(), std::declval<float>(), std::declval<float>()))>> : std::true_type {};

	template <typename T>
	bool TrySpawnWaterProbeImpl(T* Debris, const FVector& LocationCm, float Density, float SizeCm, std::true_type)
	{
		Debris->SpawnWaterProbe(LocationCm, Density, SizeCm);
		return true;
	}

	template <typename T>
	bool TrySpawnWaterProbeImpl(T* /*Debris*/, const FVector& /*LocationCm*/, float /*Density*/, float /*SizeCm*/, std::false_type)
	{
		return false;
	}

	template <typename T>
	bool TrySpawnWaterProbe(T* Debris, const FVector& LocationCm, float Density, float SizeCm)
	{
		return TrySpawnWaterProbeImpl(Debris, LocationCm, Density, SizeCm, THasSpawnWaterProbe<T>());
	}

	// ---- Stage 5.2: detection idioms for the UI-BASE methods added to UExoUISubsystem in parallel.
	// They keep this file compiling before the UI header lands and route to the real widgets as soon as they exist.
	template <typename T, typename = void> struct THasShowSpawnSelect : std::false_type {};
	template <typename T> struct THasShowSpawnSelect<T, std::void_t<decltype(std::declval<T&>().ShowSpawnSelect(std::declval<const TArray<FExoSpawnOption>&>()))>> : std::true_type {};

	template <typename T, typename = void> struct THasHideSpawnSelect : std::false_type {};
	template <typename T> struct THasHideSpawnSelect<T, std::void_t<decltype(std::declval<T&>().HideSpawnSelect())>> : std::true_type {};

	template <typename T, typename = void> struct THasSetPlayerDead : std::false_type {};
	template <typename T> struct THasSetPlayerDead<T, std::void_t<decltype(std::declval<T&>().SetPlayerDead(true))>> : std::true_type {};

	template <typename T, typename = void> struct THasSetPlayerList : std::false_type {};
	template <typename T> struct THasSetPlayerList<T, std::void_t<decltype(std::declval<T&>().SetPlayerList(std::declval<const TArray<FExoPlayerInfo>&>()))>> : std::true_type {};

	// ---- Stage 5.4: pilot panel methods added by UI-BASE to UExoUISubsystem in parallel (detection idiom keeps this
	// file compiling before they land and routes to them automatically once present).
	template <typename T, typename = void> struct THasOpenPilotPanel : std::false_type {};
	template <typename T> struct THasOpenPilotPanel<T, std::void_t<decltype(std::declval<T&>().OpenPilotPanel(0, 0))>> : std::true_type {};
	template <typename T, typename = void> struct THasClosePilotPanel : std::false_type {};
	template <typename T> struct THasClosePilotPanel<T, std::void_t<decltype(std::declval<T&>().ClosePilotPanel())>> : std::true_type {};

	// ---- Stage 5.6: VehicleInput payload carries steer / brake in FExoConRequest::FloatB / FloatC (added by the
	// vehicle server agent in parallel). Detection idiom keeps this file compiling before they land and sends them
	// automatically once present.
	template <typename T, typename = void>
	struct THasVehRequestSteerBrake : std::false_type {};

	template <typename T>
	struct THasVehRequestSteerBrake<T, std::void_t<decltype(std::declval<T&>().FloatB = 0.0f), decltype(std::declval<T&>().FloatC = 0.0f)>> : std::true_type {};

	template <typename T>
	void SetVehRequestInputImpl(T& Req, float Throttle, float Steer, float Brake, std::true_type)
	{
		Req.FloatA = Throttle;
		Req.FloatB = Steer;
		Req.FloatC = Brake;
	}

	template <typename T>
	void SetVehRequestInputImpl(T& Req, float Throttle, float /*Steer*/, float /*Brake*/, std::false_type)
	{
		Req.FloatA = Throttle;
	}

	/** Fills FloatA = throttle, FloatB = steer (+ left), FloatC = brake for a VehicleInput request. */
	template <typename T>
	void SetVehRequestInput(T& Req, float Throttle, float Steer, float Brake)
	{
		SetVehRequestInputImpl(Req, Throttle, Steer, Brake, THasVehRequestSteerBrake<T>());
	}
}

AExoPlayerController::AExoPlayerController()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.bTickEvenWhenPaused = false;
	bShowMouseCursor = false;
	bMenuOpen = false;
	bDebugVisible = false;
	bHudHidden = false;
	DebugView = EExoDebugView::Off;

	// Stage 4: gameplay components live on the controller so their Server/Client RPCs are owned by this connection.
	Inventory = CreateDefaultSubobject<UExoInventoryComponent>(TEXT("Inventory"));
	Chat = CreateDefaultSubobject<UExoChatComponent>(TEXT("Chat"));
	Profile = CreateDefaultSubobject<UExoProfileComponent>(TEXT("Profile"));
	BuildSystem = CreateDefaultSubobject<UExoBuildComponent>(TEXT("BuildSystem"));
}

void AExoPlayerController::BeginPlay()
{
	Super::BeginPlay();

	if (IsLocalController())
	{
		bMenuOpen = false;
		bShowMouseCursor = false;
		ApplyMenuInputMode();

		// Network clients (and any map without the rig) get the same outdoor lighting as the host.
		if (GetWorld() && GetWorld()->GetNetMode() != NM_DedicatedServer)
		{
			AExoWorldEnvironment::EnsureForWorld(GetWorld());
		}
	}
}

void AExoPlayerController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Super::EndPlay(EndPlayReason);
}

void AExoPlayerController::SetupInputComponent()
{
	Super::SetupInputComponent();
	if (!InputComponent)
	{
		return;
	}

	InputComponent->BindAction(TEXT("ToggleMenu"), IE_Pressed, this, &AExoPlayerController::HandleToggleMenu);
	InputComponent->BindAction(TEXT("ToggleDebug"), IE_Pressed, this, &AExoPlayerController::HandleToggleDebug);
	InputComponent->BindAction(TEXT("ToggleHUD"), IE_Pressed, this, &AExoPlayerController::HandleToggleHud);
	InputComponent->BindAction(TEXT("QuickSave"), IE_Pressed, this, &AExoPlayerController::HandleQuickSave);
	InputComponent->BindAction(TEXT("Screenshot"), IE_Pressed, this, &AExoPlayerController::HandleScreenshot);
	// F4 cycles the chunk debug view. It has no action mapping in DefaultInput.ini, so bind the key directly.
	InputComponent->BindKey(EKeys::F4, IE_Pressed, this, &AExoPlayerController::HandleToggleDebugViewKey);

	// Stage 4 / UI: single routing point — every key is handed to the centralized UI State Manager (UExoUISubsystem),
	// which decides whether the key belongs to gameplay, the inventory, chat or the menu.
	InputComponent->BindKey(EKeys::I, IE_Pressed, this, &AExoPlayerController::HandleUIToggleInventory);
	InputComponent->BindKey(EKeys::E, IE_Pressed, this, &AExoPlayerController::HandleUIToggleInventory);
	InputComponent->BindKey(EKeys::B, IE_Pressed, this, &AExoPlayerController::HandleUIBuildMenu);
	InputComponent->BindKey(EKeys::Enter, IE_Pressed, this, &AExoPlayerController::HandleUIChat);
	InputComponent->BindKey(EKeys::F, IE_Pressed, this, &AExoPlayerController::HandleUIInteract);
	InputComponent->BindKey(EKeys::One, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey1);
	InputComponent->BindKey(EKeys::Two, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey2);
	InputComponent->BindKey(EKeys::Three, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey3);
	InputComponent->BindKey(EKeys::Four, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey4);
	InputComponent->BindKey(EKeys::Five, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey5);
	InputComponent->BindKey(EKeys::Six, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey6);
	InputComponent->BindKey(EKeys::Seven, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey7);
	InputComponent->BindKey(EKeys::Eight, IE_Pressed, this, &AExoPlayerController::HandleHotbarKey8);
	InputComponent->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &AExoPlayerController::HandleUIHotbarPrev);
	InputComponent->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &AExoPlayerController::HandleUIHotbarNext);
}

// ============================================================================ Tick

void AExoPlayerController::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	UpdatePing(DeltaSeconds);
	// Stage 5.6 follow-up (Agent NAMETAGS): keep the replicated PlayerState name in sync with the player's nickname.
	if (IsLocalController())
	{
		UpdateDisplayNameSync(DeltaSeconds);
	}

	// Stage 5.5 (Agent COMMANDS): remote client proxies on the server follow the owner's gamemode movement mode
	// (Spectator flight / noclip, Creative flight) so the server-side CharacterMovement accepts the client's moves.
	if (HasAuthority() && !IsLocalController() && Gamemode != 0)
	{
		ApplyServerPawnGamemodeMode();
	}
	// Stage 5.8 (SEAT-CTRL): remote seated client's server proxy body follows the seat forward while the vehicle turns.
	if (HasAuthority() && !IsLocalController() && bSeated)
	{
		UpdateSeatedProxyFacing();
	}

	if (ToastTimeRemaining > 0.0f)
	{
		ToastTimeRemaining = FMath::Max(0.0f, ToastTimeRemaining - DeltaSeconds);
		if (ToastTimeRemaining <= 0.0f)
		{
			ToastText.Reset();
		}
	}

	if (IsLocalController() || HasAuthority())
	{
		UpdateWorldSync(DeltaSeconds);
		UpdateVegSync(DeltaSeconds);
		UpdateTreeSync(DeltaSeconds);
		UpdateWaterSync(DeltaSeconds);
		UpdateRockSync(DeltaSeconds);
		UpdateRiverSourceSync(DeltaSeconds);
		if (HasAuthority())
		{
			TickAxeTest();
			TickConDemo();
			TickRockTest();
		}
		TickBaseUsePanel();
		TickTreeTakeAllTest();
	}
}

AExoWorldManager* AExoPlayerController::GetWorldManager() const
{
	return GetWorld() ? AExoWorldManager::Find(GetWorld()) : nullptr;
}

void AExoPlayerController::UpdatePing(float DeltaSeconds)
{
	float NewPing = 0.0f;
	if (PlayerState)
	{
		// Despite the name, APlayerState::GetPingInMilliseconds() returns seconds in UE5
		// (ExactPing is accumulated from the net driver's round-trip values, CompressedPing * 4 is seconds too).
		const float Raw = PlayerState->GetPingInMilliseconds();
		NewPing = FMath::IsFinite(Raw) ? FMath::Clamp(Raw, 0.0f, 5.0f) : 0.0f;
	}

	if (PlayerState)
	{
		const float Delta = FMath::Abs(NewPing - PingSeconds);
		// Exponential smoothing; jitter only moves on real changes.
		JitterSeconds = FMath::Lerp(JitterSeconds, Delta, FMath::Clamp(DeltaSeconds * 1.5f, 0.0f, 1.0f));
	}
	PingSeconds = NewPing;
}

// ============================================================================ Stage 5.6 follow-up: display-name sync (Agent NAMETAGS)
// The replicated PlayerState name is the single source for the HUD nametags (and anything else that wants a player's
// nickname on every machine). The local controller advertises its nickname; the server validates it and writes it into
// PlayerState->SetPlayerName(), whose PlayerNamePrivate replicates to every connection.
void AExoPlayerController::UpdateDisplayNameSync(float DeltaSeconds)
{
	if (!IsLocalController())
	{
		return;
	}
	NameSyncPollTimer -= DeltaSeconds;
	if (NameSyncPollTimer > 0.0f)
	{
		return;
	}
	NameSyncPollTimer = 0.5f;
	SyncDisplayNameToServer();
}

void AExoPlayerController::ApplyDisplayNameServer(const FString& CleanName)
{
	if (!HasAuthority() || !PlayerState || CleanName.IsEmpty())
	{
		return;
	}
	if (PlayerState->GetPlayerName() == CleanName)
	{
		return; // already advertised: no redundant rep notify / log
	}
	const int32 PlayerId = PlayerState->GetPlayerId();
	PlayerState->SetPlayerName(CleanName);
	UE_LOG(LogExoWorld, Log, TEXT("ProfileNameSync: player %d display name '%s'."), PlayerId, *CleanName);
}

void AExoPlayerController::Server_SetDisplayName_Implementation(const FString& Name)
{
	if (!HasAuthority() || !PlayerState)
	{
		return;
	}
	// Never trust the client: trim, strip control chars, collapse whitespace, cap at 24 chars.
	FString Clean = ExoNameTag::SanitizeDisplayName(Name, ExoNameTag::MaxDisplayNameChars);
	// Empty / placeholder ("Выживший", "Survivor", "Player<N>") -> unique engine-style fallback "Player<id>".
	if (!ExoNameTag::IsCustomNickname(Clean))
	{
		Clean = ExoNameTag::FallbackName(PlayerState->GetPlayerId());
	}
	ApplyDisplayNameServer(Clean);
}

void AExoPlayerController::SyncDisplayNameToServer()
{
	if (!IsLocalController())
	{
		return; // only the local player's own controller advertises a nickname (remote PCs on the host are driven by their owner)
	}
	APlayerState* PS = PlayerState;
	if (!PS)
	{
		NameSyncPlayerState = nullptr;
		return;
	}
	FString Desired;
	if (HasAuthority())
	{
		// Listen host / standalone: this PC's profile is the local player's own profile.
		Desired = ExoNameTag::SanitizeDisplayName(Profile ? Profile->GetEffectiveName() : FString(), ExoNameTag::MaxDisplayNameChars);
	}
	else
	{
		// Remote client: this PC's replicated profile is the host's shared profile.exop (the server-side profile component
		// loads it for every PC), so advertise the nickname stored on THIS machine (written by RequestSetProfile when the
		// local player saves a profile) instead of echoing the host's name back to the server.
		Desired = ExoNameTag::GetLocalProfileName();
	}
	if (!ExoNameTag::IsCustomNickname(Desired))
	{
		Desired = ExoNameTag::FallbackName(PS->GetPlayerId());
	}
	const bool bNewPlayerState = (NameSyncPlayerState.Get() != PS);
	const bool bDesiredChanged = (Desired != NameSyncLastDesired);
	const bool bMismatch = (PS->GetPlayerName() != Desired);
	if (!bNewPlayerState && !bDesiredChanged && !bMismatch)
	{
		return; // already synced and nothing changed
	}
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (!bNewPlayerState && !bDesiredChanged && bMismatch && (Now - NameSyncLastTime) < 2.0)
	{
		return; // pending mismatch (RPC in flight / replication delay): retry at most every 2 s
	}
	NameSyncPlayerState = PS;
	NameSyncLastDesired = Desired;
	NameSyncLastTime = Now;
	if (HasAuthority())
	{
		ApplyDisplayNameServer(Desired);
	}
	else
	{
		Server_SetDisplayName(Desired);
	}
}

void AExoPlayerController::UpdateWorldSync(float DeltaSeconds)
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoChunkSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!Manager || !Subsystem)
	{
		return;
	}
	if (!Manager->IsWorldReady() || !Subsystem->IsWorldInitialized())
	{
		return;
	}

	const uint32 Seed = Manager->GetWorldSeed();
	if (Seed != ObservedWorldSeed)
	{
		ResetSyncState(Seed, true);
	}

	// The host / standalone never needs to sync with itself.
	if (HasAuthority())
	{
		return;
	}

	const double Now = GetWorld()->GetTimeSeconds();
	const bool bComplete = IsSyncComplete();
	if (bSyncInfoReceived && !bComplete && !SyncTracker.HasPendingGap())
	{
		// Sync info arrived ahead of the backlog (should not happen with ordered reliable RPCs, but a
		// re-request with the current frontier is cheap and repairs the state).
		SyncTracker.RequestResync();
	}

	if (!bSyncRequested)
	{
		bSyncRequested = true;
		LastSyncRequestTimeSeconds = Now;
		LastSyncProgressTimeSeconds = Now;
		Server_RequestWorldSync(LastReceivedSequence);
		UE_LOG(LogExoNet, Log, TEXT("Client requesting world sync from sequence %u (seed %u)."), LastReceivedSequence, Seed);
		return;
	}

	if (bComplete)
	{
		return;
	}

	// Retry when the tracker detected a missing sequence range (gap), or when the backlog stalled.
	// Throttled so a misbehaving server never receives a request storm.
	const bool bStalled = (Now - LastSyncProgressTimeSeconds) > GSyncStallSeconds;
	const bool bGap = SyncTracker.NeedsResync() && SyncTracker.HasPendingGap();
	if ((bStalled || bGap) && (Now - LastSyncRequestTimeSeconds) > GSyncRetryIntervalSeconds)
	{
		LastSyncRequestTimeSeconds = Now;
		LastSyncProgressTimeSeconds = Now;
		SyncTracker.ClearNeedsResync();
		Server_RequestWorldSync(LastReceivedSequence);
		UE_LOG(LogExoNet, Verbose, TEXT("Client re-requesting world sync from sequence %u (gap=%d stalled=%d)."), LastReceivedSequence, bGap ? 1 : 0, bStalled ? 1 : 0);
	}
}

void AExoPlayerController::ResetSyncState(uint32 NewSeed, bool bPinTracker)
{
	ObservedWorldSeed = NewSeed;
	LastReceivedSequence = 0;
	LatestServerSequence = 0;
	TotalServerOps = 0;
	BatchesReceived = 0;
	OpsReceived = 0;
	bSyncRequested = false;
	bSyncComplete = false;
	bSyncInfoReceived = false;
	LastBatchTimeSeconds = -1.0;
	LastSyncRequestTimeSeconds = -1.0;
	LastSyncProgressTimeSeconds = -1.0;
	if (bPinTracker)
	{
		SyncTracker.Reset(NewSeed, 0);
	}
	else
	{
		SyncTracker.Reset();
	}
	// A new world seed invalidates the vegetation event stream as well.
	ResetVegSyncState(NewSeed);
}

// ============================================================================ Vegetation sync (Stage 2)

void AExoPlayerController::ResetVegSyncState(uint32 NewSeed)
{
	ObservedVegSeed = NewSeed;
	LastReceivedVegSequence = 0;
	LatestVegSequence = 0;
	TotalVegEvents = 0;
	VegEventsReceived = 0;
	VegBatchesReceived = 0;
	bVegSyncRequested = false;
	bVegSyncComplete = false;
	bVegSyncInfoReceived = false;
	LastVegSyncRequestTimeSeconds = -1.0;
	LastVegSyncProgressTimeSeconds = -1.0;
	// A new world / seed invalidates the tree and water event streams as well.
	ResetTreeSyncState(NewSeed);
	ResetWaterSyncState(NewSeed);
}

// ============================================================================ Black Alder tree sync (Stage 4)

void AExoPlayerController::ResetTreeSyncState(uint32 NewSeed)
{
	ObservedTreeSeed = NewSeed;
	bTreeSyncRequested = false;
	bTreeSyncComplete = false;
	TreeEventsReceived = 0;
	LastTreeSyncRequestTimeSeconds = -1.0;
}

void AExoPlayerController::UpdateTreeSync(float DeltaSeconds)
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	UWorld* World = GetWorld();
	if (!Manager || !World || !Trees || !Manager->IsWorldReady() || !Trees->IsWorldInitialized())
	{
		return;
	}
	const uint32 Seed = Manager->GetWorldSeed();
	if (Seed != ObservedTreeSeed)
	{
		ResetTreeSyncState(Seed);
	}
	if (HasAuthority())
	{
		bTreeSyncComplete = true;
		return;
	}
	if (!IsLocalController())
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (!bTreeSyncRequested || (!bTreeSyncComplete && (Now - LastTreeSyncRequestTimeSeconds) > GSyncRetryIntervalSeconds))
	{
		bTreeSyncRequested = true;
		LastTreeSyncRequestTimeSeconds = Now;
		Server_RequestTreeSync();
		UE_LOG(LogExoNet, Log, TEXT("Client requesting Black Alder tree sync (seed %u)."), Seed);
	}
}

// ============================================================================ Loose rock sync (Stage 5.1, Agent ROCKS)

void AExoPlayerController::UpdateRockSync(float DeltaSeconds)
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this);
	UWorld* World = GetWorld();
	if (!Manager || !World || !Rocks || !Manager->IsWorldReady() || !Rocks->IsWorldInitialized())
	{
		return;
	}
	const uint32 Seed = Manager->GetWorldSeed();
	if (Seed != ObservedRockSeed)
	{
		ObservedRockSeed = Seed;
		bRockSyncRequested = false;
		bRockSyncComplete = false;
		RockEventsReceived = 0;
		LastRockSyncRequestTimeSeconds = -1.0;
	}
	// Host / standalone owns the authoritative picked set: nothing to request.
	if (HasAuthority())
	{
		bRockSyncComplete = true;
		return;
	}
	if (!IsLocalController())
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (!bRockSyncRequested || (!bRockSyncComplete && (Now - LastRockSyncRequestTimeSeconds) > GSyncRetryIntervalSeconds))
	{
		bRockSyncRequested = true;
		LastRockSyncRequestTimeSeconds = Now;
		Server_RequestRockSync();
		UE_LOG(LogExoNet, Log, TEXT("Client requesting loose rock sync (seed %u)."), Seed);
	}
}

// ============================================================================ River source sync (Stage 5.3, Agent RIVERS)

void AExoPlayerController::UpdateRiverSourceSync(float DeltaSeconds)
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	UWorld* World = GetWorld();
	if (!Manager || !World || !Water || !Manager->IsWorldReady() || !Water->IsWorldInitialized())
	{
		return;
	}
	const uint32 Seed = Manager->GetWorldSeed();
	if (Seed != ObservedRiverSourceSeed)
	{
		ObservedRiverSourceSeed = Seed;
		bRiverSourceSyncRequested = false;
		bRiverSourceSyncComplete = false;
		RiverSourceRevision = 0;
		RiverSourceSnapshotsReceived = 0;
		LastRiverSourceSyncRequestTimeSeconds = -1.0;
	}
	// Host / standalone owns the authoritative river source state: nothing to request.
	if (HasAuthority())
	{
		bRiverSourceSyncComplete = true;
		return;
	}
	if (!IsLocalController())
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (!bRiverSourceSyncComplete)
	{
		// Wait for the water event sync first so the snapshot is applied on top of the synced water.
		if (!IsWaterSyncComplete())
		{
			return;
		}
		if (!bRiverSourceSyncRequested || (Now - LastRiverSourceSyncRequestTimeSeconds) >= ExoRiver::SnapshotRetrySeconds)
		{
			bRiverSourceSyncRequested = true;
			LastRiverSourceSyncRequestTimeSeconds = Now;
			Server_RequestRiverSourceSync();
			UE_LOG(LogExoNet, Log, TEXT("Client requesting river source sync (seed %u, attempt %d, applied rev %d)."), Seed, RiverSourceSnapshotsReceived + 1, RiverSourceRevision);
		}
		return;
	}
	// Keepalive re-check (cheap, reliable): re-requests the snapshot every few seconds so a missed
	// broadcast or a server-side change applied while a client was lagging is healed.
	if ((Now - LastRiverSourceSyncRequestTimeSeconds) >= ExoRiver::SnapshotKeepaliveSeconds)
	{
		LastRiverSourceSyncRequestTimeSeconds = Now;
		Server_RequestRiverSourceSync();
	}
}

// ============================================================================ Water sync (Stage 3)

void AExoPlayerController::ResetWaterSyncState(uint32 NewSeed)
{
	ObservedWaterSeed = NewSeed;
	LastReceivedWaterSequence = 0;
	LatestWaterSequence = 0;
	TotalWaterEvents = 0;
	WaterEventsReceived = 0;
	WaterBatchesReceived = 0;
	bWaterSyncRequested = false;
	bWaterSyncComplete = false;
	bWaterSyncInfoReceived = false;
	LastWaterSyncRequestTimeSeconds = -1.0;
	LastWaterSyncProgressTimeSeconds = -1.0;
}

void AExoPlayerController::UpdateWaterSync(float DeltaSeconds)
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	UWorld* World = GetWorld();
	if (!Manager || !World || !Water || !Manager->IsWorldReady() || !Water->IsWorldInitialized())
	{
		return;
	}

	const uint32 Seed = Manager->GetWorldSeed();
	if (Seed != ObservedWaterSeed)
	{
		ResetWaterSyncState(Seed);
	}

	// Host / standalone owns the authoritative water state: nothing to request.
	if (HasAuthority())
	{
		bWaterSyncComplete = true;
		return;
	}
	if (!IsLocalController())
	{
		return;
	}

	// Water events are only requested once the vegetation sync has completed, so confirmed water
	// cells/barriers never arrive on top of terrain or vegetation that has not been synced yet.
	if (!bWaterSyncRequested)
	{
		if (!IsVegSyncComplete())
		{
			return;
		}
		const double Now = World->GetTimeSeconds();
		bWaterSyncRequested = true;
		LastWaterSyncRequestTimeSeconds = Now;
		LastWaterSyncProgressTimeSeconds = Now;
		Server_RequestWaterSync(LastReceivedWaterSequence);
		UE_LOG(LogExoNet, Log, TEXT("Client requesting water sync from sequence %u (seed %u)."), LastReceivedWaterSequence, Seed);
		return;
	}

	if (bWaterSyncComplete)
	{
		return;
	}

	// The server flushes the backlog in bounded batches. Retry only when nothing arrived for a while
	// (e.g. the request or the sync summary was lost) so a slow backlog never causes a request storm.
	const double Now = World->GetTimeSeconds();
	const bool bStalled = (Now - LastWaterSyncProgressTimeSeconds) > GSyncStallSeconds;
	if (bStalled && (Now - LastWaterSyncRequestTimeSeconds) > GSyncRetryIntervalSeconds)
	{
		LastWaterSyncRequestTimeSeconds = Now;
		LastWaterSyncProgressTimeSeconds = Now;
		Server_RequestWaterSync(LastReceivedWaterSequence);
		UE_LOG(LogExoNet, Verbose, TEXT("Client re-requesting water sync from sequence %u (stalled)."), LastReceivedWaterSequence);
	}
}

void AExoPlayerController::UpdateVegSync(float DeltaSeconds)
{
	AExoWorldManager* Manager = GetWorldManager();
	UVegetationSubsystem* Veg = UVegetationSubsystem::Get(this);
	UWorld* World = GetWorld();
	if (!Manager || !World || !Veg || !Manager->IsWorldReady() || !Veg->IsWorldInitialized())
	{
		return;
	}

	const uint32 Seed = Manager->GetWorldSeed();
	if (Seed != ObservedVegSeed)
	{
		ResetVegSyncState(Seed);
	}

	// Host / standalone owns the authoritative vegetation state: nothing to request.
	if (HasAuthority())
	{
		bVegSyncComplete = true;
		return;
	}
	if (!IsLocalController())
	{
		return;
	}

	// Vegetation events are only requested once the terrain delta sync has completed, so the
	// client never rebuilds plants on top of not-yet-applied terrain edits.
	if (!bVegSyncRequested)
	{
		if (!IsSyncComplete())
		{
			return;
		}
		const double Now = World->GetTimeSeconds();
		bVegSyncRequested = true;
		LastVegSyncRequestTimeSeconds = Now;
		LastVegSyncProgressTimeSeconds = Now;
		Server_RequestVegSync(LastReceivedVegSequence);
		UE_LOG(LogExoNet, Log, TEXT("Client requesting vegetation sync from sequence %u (seed %u)."), LastReceivedVegSequence, Seed);
		return;
	}

	if (bVegSyncComplete)
	{
		return;
	}

	// The server flushes the backlog in bounded batches. Retry only when nothing arrived for a while
	// (e.g. the request or the sync summary was lost) so a slow backlog never causes a request storm.
	const double Now = World->GetTimeSeconds();
	const bool bStalled = (Now - LastVegSyncProgressTimeSeconds) > GSyncStallSeconds;
	if (bStalled && (Now - LastVegSyncRequestTimeSeconds) > GSyncRetryIntervalSeconds)
	{
		LastVegSyncRequestTimeSeconds = Now;
		LastVegSyncProgressTimeSeconds = Now;
		Server_RequestVegSync(LastReceivedVegSequence);
		UE_LOG(LogExoNet, Verbose, TEXT("Client re-requesting vegetation sync from sequence %u (stalled)."), LastReceivedVegSequence);
	}
}

// ============================================================================ Networking RPCs

bool AExoPlayerController::IsDigOpBlockedByBaseProtection(const FExoDigOp& Op)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		return false;
	}
	// Sphere ops: the centre. Capsule / directional ops: both ends + the swept shape's centre.
	TArray<FVector, TInlineAllocator<3>> Points;
	Points.Add(Op.Center);
	const EExoDigProfile DigProfile = Op.GetProfile();
	if ((DigProfile == EExoDigProfile::Capsule || DigProfile == EExoDigProfile::Directional) && Op.LengthCm > 0.0f)
	{
		FVector Axis = Op.Axis;
		if (!Axis.Normalize())
		{
			Axis = FVector(0.0, 0.0, -1.0);
		}
		const FVector End = Op.Center + Axis * static_cast<double>(Op.LengthCm);
		Points.Add(End);
		Points.Add((Op.Center + End) * 0.5);
	}
	bool bProtected = false;
	for (const FVector& P : Points)
	{
		if (Con->IsLocationProtectedFor(this, P))
		{
			bProtected = true;
			break;
		}
	}
	if (!bProtected)
	{
		return false;
	}
	// Reject with a throttled log + toast (the op is never applied).
	const double Now = FPlatformTime::Seconds();
	if (Now - LastProtectDenyLogTime >= 1.5)
	{
		LastProtectDenyLogTime = Now;
		UE_LOG(LogExoWorld, Log, TEXT("Dig rejected: (%.0f, %.0f, %.0f) is within 50 m of another player's base without build access (player %d)."),
			Op.Center.X, Op.Center.Y, Op.Center.Z, PlayerState ? PlayerState->GetPlayerId() : 0);
		if (IsLocalController())
		{
			ShowToast(EXOLOC("Территория защищена чужой базой (50 м)", "Protected by another player's base (50 m)"), 2.2f);
		}
		else
		{
			Client_NotifyProtectedDenied();
		}
	}
	return true;
}

void AExoPlayerController::RequestDig(const FExoDigOp& Op)
{
	if (HasAuthority())
	{
		// Stage 5.5 (Agent COMMANDS): Adventure / Spectator cannot dig or fill terrain.
		if (IsBlockedFromBuildingByGamemode(TEXT("Dig")))
		{
			return;
		}
		// Stage 5.2: terrain edits inside another player's 50 m base zone are denied without build access.
		if (IsDigOpBlockedByBaseProtection(Op))
		{
			return;
		}
		if (AExoWorldManager* Manager = GetWorldManager())
		{
			Manager->AuthoritativeApplyDig(Op, this);
		}
		return;
	}

	Server_RequestDig(Op);
}

void AExoPlayerController::Server_RequestDig_Implementation(const FExoDigOp& Op)
{
	// Stage 5.5 (Agent COMMANDS): Adventure / Spectator cannot dig or fill terrain (server-authoritative).
	if (IsBlockedFromBuildingByGamemode(TEXT("Dig")))
	{
		return;
	}
	// Stage 5.2: server-authoritative 50 m base protection check before the manager applies anything.
	if (IsDigOpBlockedByBaseProtection(Op))
	{
		return;
	}
	// Server side: the manager owns validation, rate limiting, stability, debris and persistence.
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->AuthoritativeApplyDig(Op, this);
	}
}

bool AExoPlayerController::Server_RequestDig_Validate(const FExoDigOp& Op)
{
	// Basic sanity only (runs on both ends). Authoritative clamping and range checks happen in the manager.
	if (Op.Center.ContainsNaN() || Op.Axis.ContainsNaN())
	{
		return false;
	}
	if (!FMath::IsFinite(Op.RadiusCm) || !FMath::IsFinite(Op.LengthCm))
	{
		return false;
	}
	if (Op.RadiusCm < 1.0f || Op.RadiusCm > 300.0f)
	{
		return false;
	}
	if (Op.LengthCm < 0.0f || Op.LengthCm > 640.0f)
	{
		return false;
	}
	if (Op.Profile > 2)
	{
		return false;
	}
	if (Op.Axis.SizeSquared() < 0.25f)
	{
		return false;
	}
	// Clients may only request regular tool digs; collapses are authored by the server.
	if (Op.bCollapse)
	{
		return false;
	}
	return true;
}

void AExoPlayerController::Server_RequestWorldSync_Implementation(uint32 ClientLastSequence)
{
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->HandleSyncRequest(this, ClientLastSequence);
	}
}

bool AExoPlayerController::Server_RequestWorldSync_Validate(uint32 ClientLastSequence)
{
	return true;
}

void AExoPlayerController::Client_ReceiveDeltaBatch_Implementation(const FExoDeltaBatch& Batch)
{
	UWorld* World = GetWorld();
	AExoWorldManager* Manager = GetWorldManager();
	if (!World || !Manager || !Manager->IsWorldReady())
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveDeltaBatch ignored: world not ready (%d ops)."), Batch.Ops.Num());
		return;
	}

	const uint32 ManagerSeed = Manager->GetWorldSeed();
	if (Batch.WorldSeed != ManagerSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveDeltaBatch: seed mismatch (batch %u, local %u), ignoring %d ops."), Batch.WorldSeed, ManagerSeed, Batch.Ops.Num());
		return;
	}

	if (ObservedWorldSeed != ManagerSeed)
	{
		ResetSyncState(ManagerSeed, true);
	}

	if (Batch.Ops.Num() == 0)
	{
		return;
	}

	++BatchesReceived;
	LastBatchTimeSeconds = World->GetTimeSeconds();

	// Dedupe by sequence, tolerate out-of-order batches and detect gaps (see FExoNetSyncTracker).
	TArray<FExoDigOp> NewOps;
	if (!SyncTracker.AcceptBatch(Batch, NewOps) || NewOps.Num() == 0)
	{
		return;
	}

	FExoDeltaBatch Filtered;
	Filtered.WorldSeed = Batch.WorldSeed;
	Filtered.Ops = MoveTemp(NewOps);
	Filtered.FirstSequence = Filtered.Ops[0].Sequence;
	Filtered.LastSequence = Filtered.Ops.Last().Sequence;
	Filtered.bSyncBatch = Batch.bSyncBatch;
	Filtered.BatchIndex = Batch.BatchIndex;
	Filtered.BatchCount = Batch.BatchCount;

	const uint32 FrontierBefore = LastReceivedSequence;
	LastReceivedSequence = SyncTracker.GetLastAppliedSequence();
	if (Filtered.LastSequence > 0)
	{
		LatestServerSequence = FMath::Max(LatestServerSequence, Filtered.LastSequence);
	}
	OpsReceived += Filtered.Ops.Num();

	if (LastReceivedSequence != FrontierBefore || OpsReceived > 0)
	{
		LastSyncProgressTimeSeconds = World->GetTimeSeconds();
	}

	Manager->ApplyClientBatch(Filtered);

	if (bSyncInfoReceived && LastReceivedSequence >= LatestServerSequence)
	{
		bSyncComplete = true;
		if (!SyncTracker.HasPendingGap())
		{
			SyncTracker.ClearNeedsResync();
		}
	}

	UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveDeltaBatch: %d new ops applied (frontier %u -> %u, server latest %u, batches %d, ops %d, sync=%d)."),
		Filtered.Ops.Num(), FrontierBefore, LastReceivedSequence, LatestServerSequence, BatchesReceived, OpsReceived, bSyncComplete ? 1 : 0);
}

void AExoPlayerController::Client_ReceiveSyncInfo_Implementation(const FExoWorldSyncInfo& Info)
{
	AExoWorldManager* Manager = GetWorldManager();
	const uint32 ManagerSeed = Manager ? Manager->GetWorldSeed() : 0;
	if (!Manager || !Manager->IsWorldReady() || Info.WorldSeed != ManagerSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveSyncInfo ignored: seed mismatch (info %u, local %u) or world not ready."), Info.WorldSeed, ManagerSeed);
		return;
	}

	if (ObservedWorldSeed != ManagerSeed)
	{
		ResetSyncState(ManagerSeed, true);
	}

	LatestServerSequence = FMath::Max(LatestServerSequence, Info.LatestSequence);
	TotalServerOps = Info.TotalOps;
	bSyncInfoReceived = true;
	if (!SyncTracker.HasPendingGap())
	{
		SyncTracker.ClearNeedsResync();
	}
	bSyncComplete = (LastReceivedSequence >= Info.LatestSequence);
	if (GetWorld())
	{
		LastSyncProgressTimeSeconds = GetWorld()->GetTimeSeconds();
	}

	UE_LOG(LogExoNet, Log, TEXT("Client_ReceiveSyncInfo: seed=%u latestSeq=%u totalOps=%d truncated=%d | local frontier=%u -> %s"),
		Info.WorldSeed, Info.LatestSequence, Info.TotalOps, Info.bDeltaLogTruncated ? 1 : 0, LastReceivedSequence,
		bSyncComplete ? TEXT("SYNCED") : TEXT("PENDING"));
}

// ============================================================================ Vegetation RPCs (Stage 2)

void AExoPlayerController::RequestAxeHit(uint64 TargetId, EVegTargetKind TargetKind, const FVector& HitPoint, const FVector& HitDirection, float Damage, uint8 Seed)
{
	if (HasAuthority())
	{
		if (AExoWorldManager* Manager = GetWorldManager())
		{
			Manager->AuthoritativeAxeHit(TargetId, TargetKind, HitPoint, HitDirection, Damage, Seed, this);
		}
		return;
	}
	Server_RequestAxeHit(TargetId, TargetKind, FVector_NetQuantize(HitPoint), FVector_NetQuantizeNormal(HitDirection), Damage, Seed);
}

void AExoPlayerController::Server_RequestAxeHit_Implementation(uint64 TargetId, EVegTargetKind TargetKind, FVector_NetQuantize HitPoint, FVector_NetQuantizeNormal HitDirection, float Damage, uint8 Seed)
{
	// Server side: the world manager validates range / rate, applies the damage through the
	// vegetation subsystem and queues the resulting event(s) for logging, persistence and broadcast.
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->AuthoritativeAxeHit(TargetId, TargetKind, FVector(HitPoint), FVector(HitDirection), Damage, Seed, this);
	}
}

bool AExoPlayerController::Server_RequestAxeHit_Validate(uint64 TargetId, EVegTargetKind TargetKind, FVector_NetQuantize HitPoint, FVector_NetQuantizeNormal HitDirection, float Damage, uint8 Seed)
{
	if (TargetId == 0)
	{
		return false;
	}
	if (static_cast<uint8>(TargetKind) > static_cast<uint8>(EVegTargetKind::Shrub))
	{
		return false;
	}
	if (!FMath::IsFinite(Damage) || Damage < 1.0f || Damage > 100.0f)
	{
		return false;
	}
	if (HitPoint.ContainsNaN() || HitDirection.ContainsNaN())
	{
		return false;
	}
	if (!FMath::IsFinite(HitPoint.X) || !FMath::IsFinite(HitPoint.Y) || !FMath::IsFinite(HitPoint.Z)
		|| !FMath::IsFinite(HitDirection.X) || !FMath::IsFinite(HitDirection.Y) || !FMath::IsFinite(HitDirection.Z))
	{
		return false;
	}
	if (FVector(HitDirection).SizeSquared() < 0.25f)
	{
		return false; // degenerate aim direction
	}
	return true;
}

void AExoPlayerController::Server_RequestVegSync_Implementation(uint32 LastVegSequence)
{
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->HandleVegSyncRequest(this, LastVegSequence);
	}
}

bool AExoPlayerController::Server_RequestVegSync_Validate(uint32 LastVegSequence)
{
	return true;
}

void AExoPlayerController::Client_ReceiveVegEventBatch_Implementation(const FExoVegEventBatch& Batch)
{
	UWorld* World = GetWorld();
	AExoWorldManager* Manager = GetWorldManager();
	if (!World || !Manager || !Manager->IsWorldReady())
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveVegEventBatch ignored: world not ready (%d events)."), Batch.Events.Num());
		return;
	}

	const uint32 ManagerSeed = Manager->GetWorldSeed();
	if (Batch.WorldSeed != ManagerSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveVegEventBatch: seed mismatch (batch %u, local %u), ignoring %d events."), Batch.WorldSeed, ManagerSeed, Batch.Events.Num());
		return;
	}
	if (ObservedVegSeed != ManagerSeed)
	{
		ResetVegSyncState(ManagerSeed);
	}
	if (Batch.Events.Num() == 0)
	{
		return;
	}
	++VegBatchesReceived;

	// Ordered reliable RPCs: events with Sequence <= frontier are duplicates (overlapping sync /
	// live batches) and are dropped. Unsequenced events (Sequence == 0) always pass.
	FExoVegEventBatch Filtered;
	Filtered.WorldSeed = Batch.WorldSeed;
	Filtered.bSyncBatch = Batch.bSyncBatch;
	Filtered.BatchIndex = Batch.BatchIndex;
	Filtered.BatchCount = Batch.BatchCount;
	Filtered.Events.Reserve(Batch.Events.Num());

	uint32 HighestFilteredSequence = 0;
	for (const FExoVegEvent& Event : Batch.Events)
	{
		if (Event.Sequence == 0 || Event.Sequence > LastReceivedVegSequence)
		{
			Filtered.Events.Add(Event);
			HighestFilteredSequence = FMath::Max(HighestFilteredSequence, Event.Sequence);
		}
	}

	// Frontier known on the server: header last sequence plus every accepted event.
	LatestVegSequence = FMath::Max(LatestVegSequence, FMath::Max(Batch.LastSequence, HighestFilteredSequence));

	if (Filtered.Events.Num() == 0)
	{
		if (bVegSyncInfoReceived && LastReceivedVegSequence >= LatestVegSequence)
		{
			bVegSyncComplete = true;
		}
		return;
	}

	LastReceivedVegSequence = FMath::Max(LastReceivedVegSequence, HighestFilteredSequence);
	Filtered.FirstSequence = Filtered.Events[0].Sequence;
	Filtered.LastSequence = HighestFilteredSequence > 0 ? HighestFilteredSequence : Filtered.Events.Last().Sequence;
	VegEventsReceived += Filtered.Events.Num();
	LastVegSyncProgressTimeSeconds = World->GetTimeSeconds();

	Manager->ApplyClientVegBatch(Filtered);

	// Live events may push the frontier beyond the sync summary; completion is re-evaluated here.
	if (bVegSyncInfoReceived && LastReceivedVegSequence >= LatestVegSequence)
	{
		bVegSyncComplete = true;
	}

	UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveVegEventBatch: %d/%d new events applied (frontier %u, latest %u, batches %d, events %d, sync=%d)."),
		Filtered.Events.Num(), Batch.Events.Num(), LastReceivedVegSequence, LatestVegSequence, VegBatchesReceived, VegEventsReceived, bVegSyncComplete ? 1 : 0);
}

void AExoPlayerController::Client_ReceiveVegSyncInfo_Implementation(const FExoVegSyncInfo& Info)
{
	AExoWorldManager* Manager = GetWorldManager();
	const uint32 ManagerSeed = Manager ? Manager->GetWorldSeed() : 0;
	if (!Manager || !Manager->IsWorldReady() || Info.WorldSeed != ManagerSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveVegSyncInfo ignored: seed mismatch (info %u, local %u) or world not ready."), Info.WorldSeed, ManagerSeed);
		return;
	}
	if (ObservedVegSeed != ManagerSeed)
	{
		ResetVegSyncState(ManagerSeed);
	}

	LatestVegSequence = FMath::Max(LatestVegSequence, Info.LatestSequence);
	TotalVegEvents = Info.TotalEvents;
	bVegSyncInfoReceived = true;
	bVegSyncComplete = (LastReceivedVegSequence >= Info.LatestSequence);
	if (UWorld* World = GetWorld())
	{
		LastVegSyncProgressTimeSeconds = World->GetTimeSeconds();
	}

	UE_LOG(LogExoNet, Log, TEXT("Client_ReceiveVegSyncInfo: seed=%u latestSeq=%u totalEvents=%d truncated=%d | local frontier=%u -> %s"),
		Info.WorldSeed, Info.LatestSequence, Info.TotalEvents, Info.bTruncated ? 1 : 0, LastReceivedVegSequence, bVegSyncComplete ? TEXT("SYNCED") : TEXT("PENDING"));
}

// ============================================================================ Black Alder tree RPCs (Stage 4)

void AExoPlayerController::Server_RequestTreeSync_Implementation()
{
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->HandleTreeSyncRequest(this);
	}
}

bool AExoPlayerController::Server_RequestTreeSync_Validate()
{
	return true;
}

void AExoPlayerController::Client_ReceiveTreeEvent_Implementation(const FExoTreeNetEvent& Event)
{
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	if (!Trees || !Trees->IsWorldInitialized())
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveTreeEvent ignored: tree subsystem not ready."));
		return;
	}
	Trees->ApplyNetEvent(Event);
	++TreeEventsReceived;
}

void AExoPlayerController::Client_ReceiveTreeSync_Implementation(const TArray<FExoTreeNetEvent>& Events, uint32 InWorldSeed)
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	if (!Manager || !Trees || !Trees->IsWorldInitialized())
	{
		return;
	}
	if (Manager->GetWorldSeed() != InWorldSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveTreeSync ignored: seed mismatch (sync %u, local %u)."), InWorldSeed, Manager->GetWorldSeed());
		return;
	}
	for (const FExoTreeNetEvent& Event : Events)
	{
		Trees->ApplyNetEvent(Event);
	}
	TreeEventsReceived += Events.Num();
	bTreeSyncComplete = true;
	UE_LOG(LogExoNet, Log, TEXT("Client_ReceiveTreeSync: %d modified tree record(s) applied (seed %u)."), Events.Num(), InWorldSeed);
}

void AExoPlayerController::Server_RequestTreeHarvest_Implementation(uint64 TreeId, bool bAll)
{
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		// Stage 5.6: plain F takes ONE log (ServerHarvestLog); Shift+F takes ALL remaining logs + sticks (ServerHarvestLogsAll).
		if (bAll)
		{
			Trees->ServerHarvestLogsAll(this, TreeId);
		}
		else
		{
			Trees->ServerHarvestLog(this, TreeId);
		}
	}
}

bool AExoPlayerController::Server_RequestTreeHarvest_Validate(uint64 TreeId, bool bAll)
{
	return TreeId != 0;
}

void AExoPlayerController::Server_RequestStickPilePickup_Implementation(uint64 TreeId, bool bAll)
{
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this))
	{
		// Stage 5.6: plain F takes ONE stick; Shift+F takes the whole pile (ServerPickupStickPile handles both via bAll).
		Trees->ServerPickupStickPile(this, TreeId, bAll);
	}
}

bool AExoPlayerController::Server_RequestStickPilePickup_Validate(uint64 TreeId, bool bAll)
{
	return TreeId != 0;
}

// ============================================================================ Construction RPCs (Stage 5)

void AExoPlayerController::Server_ConRequest_Implementation(const FExoConRequest& Req)
{
	// Server side: the construction subsystem validates access rights, distance, indices and materials,
	// applies the request authoritatively and queues the resulting events for broadcast.
	if (UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(this))
	{
		Sub->HandleRequestServer(this, Req);
	}
	else
	{
		UE_LOG(LogExoNet, Warning, TEXT("Server_ConRequest ignored: construction subsystem unavailable (%s)."), *GetName());
	}
}

bool AExoPlayerController::Server_ConRequest_Validate(const FExoConRequest& Req)
{
	if (Req.Type < static_cast<uint8>(EExoConRequestType::PlaceBlock) || Req.Type > static_cast<uint8>(EExoConRequestType::SitSeat))
	{
		return false;
	}
	if (Req.Loc.ContainsNaN() || Req.Rot.ContainsNaN())
	{
		return false;
	}
	if (!FMath::IsFinite(Req.FloatA))
	{
		return false;
	}
	return true;
}

void AExoPlayerController::Server_ConSyncRequest_Implementation()
{
	// Server side: send one full StructureSync snapshot per structure to THIS requester only.
	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(this);
	if (!Sub)
	{
		return;
	}
	int32 Sent = 0;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Sub->GetStructures())
	{
		const TSharedPtr<FExoStructure>& S = Pair.Value;
		if (!S.IsValid())
		{
			continue;
		}
		FExoConEvent Ev;
		Ev.Type = static_cast<uint8>(EExoConEventType::StructureSync);
		Ev.GridId = S->Id;
		Ev.Blob = ExoConPersist::ExportStructureJson(*S);
		Client_ReceiveConEvent(Ev);
		++Sent;
	}
	UE_LOG(LogExoNet, Log, TEXT("Server_ConSyncRequest: sent %d structure snapshot(s) to %s."), Sent, *GetName());
}

bool AExoPlayerController::Server_ConSyncRequest_Validate()
{
	return true;
}

void AExoPlayerController::Client_ReceiveConEvent_Implementation(const FExoConEvent& Event)
{
	if (UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(this))
	{
		Sub->HandleEvent(Event);
	}
}

// ============================================================================ Base panel / respawn RPCs (Stage 5.2, Agent BACKEND)

void AExoPlayerController::Server_RequestPlayerList_Implementation()
{
	const TArray<FExoPlayerInfo> Players = ExoBase::BuildPlayerList(GetWorld(), UExoConstructionSubsystem::Get(this));
	Client_ReceivePlayerList(Players);
	UE_LOG(LogExoNet, Log, TEXT("Server_RequestPlayerList: %d player(s) sent to %s."), Players.Num(), *GetName());
}

bool AExoPlayerController::Server_RequestPlayerList_Validate()
{
	return true;
}

void AExoPlayerController::Client_ReceivePlayerList_Implementation(const TArray<FExoPlayerInfo>& Players)
{
	CachedPlayerList = Players;
	if (UExoUISubsystem* UI = UExoUISubsystem::Get(this))
	{
		if constexpr (THasSetPlayerList<UExoUISubsystem>::value)
		{
			UI->SetPlayerList(Players);
		}
	}
	UE_LOG(LogExoNet, Log, TEXT("Client_ReceivePlayerList: %d player(s) received by %s."), Players.Num(), *GetName());
}

void AExoPlayerController::Server_RequestSpawnOptions_Implementation()
{
	if (!bDead)
	{
		return;
	}
	CachedSpawnOptions = ExoBase::BuildSpawnOptions(GetWorld(), this);
	Client_ShowSpawnSelect(CachedSpawnOptions);
	UE_LOG(LogExoNet, Log, TEXT("Server_RequestSpawnOptions: re-sent %d option(s) to %s."), CachedSpawnOptions.Num(), *GetName());
}

bool AExoPlayerController::Server_RequestSpawnOptions_Validate()
{
	return true;
}

void AExoPlayerController::Client_ShowSpawnSelect_Implementation(const TArray<FExoSpawnOption>& Options)
{
	CachedSpawnOptions = Options;
	bDead = true;
	if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		Char->SetDeadState(true);
	}
	if (UExoUISubsystem* UI = UExoUISubsystem::Get(this))
	{
		if constexpr (THasSetPlayerDead<UExoUISubsystem>::value)
		{
			UI->SetPlayerDead(true);
		}
		if constexpr (THasShowSpawnSelect<UExoUISubsystem>::value)
		{
			UI->ShowSpawnSelect(Options);
		}
	}
	UE_LOG(LogExoNet, Log, TEXT("Client_ShowSpawnSelect: %d option(s) shown to %s."), Options.Num(), *GetName());
}

void AExoPlayerController::Server_RequestRespawn_Implementation(int32 StructureId)
{
	if (!bDead)
	{
		UE_LOG(LogExoNet, Log, TEXT("Server_RequestRespawn ignored: %s is not dead (option=%d)."), *GetName(), StructureId);
		return;
	}
	// Stage 5.4: a seated player (edge case: respawn requested while still seated) stands up before teleporting.
	if (bSeated)
	{
		RequestSitSeat(SeatedStructureId, SeatedBlockIndex, false);
	}
	FVector WorldSpawn = FVector(0.0, 0.0, 300.0);
	ExoBase::GetWorldSpawnLocation(GetWorld(), WorldSpawn);
	const int32 Pid = PlayerState ? PlayerState->GetPlayerId() : 0;
	FVector Target = WorldSpawn;
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con || !ExoBase::ResolveRespawnLocation(*Con, StructureId, Pid, WorldSpawn, Target))
	{
		UE_LOG(LogExoNet, Log, TEXT("Server_RequestRespawn rejected: option %d is not valid for player %d (%s); re-sending options."), StructureId, Pid, *GetName());
		CachedSpawnOptions = ExoBase::BuildSpawnOptions(GetWorld(), this);
		Client_ShowSpawnSelect(CachedSpawnOptions);
		return;
	}

	// Face the base centre for base respawns; keep the current yaw at the world start point.
	float Yaw = FRotator::NormalizeAxis(GetControlRotation().Yaw);
	if (StructureId > 0)
	{
		if (const TSharedPtr<FExoStructure> S = Con->FindStructure(StructureId))
		{
			const FVector Centre = S->GetBoundsWorld().GetCenter();
			const FVector To(Centre.X - Target.X, Centre.Y - Target.Y, 0.0);
			if (!To.IsNearlyZero(1.0))
			{
				Yaw = FMath::RadiansToDegrees(FMath::Atan2(To.Y, To.X));
			}
		}
	}

	// Revive the profile (Health = 100, Water/Energy at least 60) and clear the dead flags.
	if (UExoProfileComponent* Prof = GetProfile())
	{
		Prof->ReviveAfterRespawn();
	}
	bDead = false;

	if (APawn* LocalPawn = GetPawn())
	{
		if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(LocalPawn))
		{
			Char->NotifyTeleported();
		}
		if (ACharacter* AsChar = Cast<ACharacter>(LocalPawn))
		{
			if (UCharacterMovementComponent* Move = AsChar->GetCharacterMovement())
			{
				Move->StopMovementImmediately();
				Move->Velocity = FVector::ZeroVector;
			}
		}
		LocalPawn->SetActorLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
		LocalPawn->SetActorRotation(FRotator(0.0f, Yaw, 0.0f));
		SetControlRotation(FRotator(0.0f, Yaw, 0.0f));
		if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(LocalPawn))
		{
			Char->SetDeadState(false);
		}
	}
	UE_LOG(LogExoWorld, Log, TEXT("Server_RequestRespawn: %s respawned at option=%d location=(%.1f, %.1f, %.1f) yaw=%.1f."),
		*GetName(), StructureId, Target.X, Target.Y, Target.Z, Yaw);
	Client_HideSpawnSelect();
	Client_OnRespawned();
}

bool AExoPlayerController::Server_RequestRespawn_Validate(int32 StructureId)
{
	return StructureId >= -1 && StructureId <= 1000000;
}

void AExoPlayerController::Client_HideSpawnSelect_Implementation()
{
	if (UExoUISubsystem* UI = UExoUISubsystem::Get(this))
	{
		if constexpr (THasHideSpawnSelect<UExoUISubsystem>::value)
		{
			UI->HideSpawnSelect();
		}
	}
}

void AExoPlayerController::Client_OnRespawned_Implementation()
{
	bDead = false;
	CachedSpawnOptions.Reset();
	if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		Char->SetDeadState(false);
	}
	if (UExoUISubsystem* UI = UExoUISubsystem::Get(this))
	{
		if constexpr (THasSetPlayerDead<UExoUISubsystem>::value)
		{
			UI->SetPlayerDead(false);
		}
		if constexpr (THasHideSpawnSelect<UExoUISubsystem>::value)
		{
			UI->HideSpawnSelect();
		}
	}
	UE_LOG(LogExoNet, Log, TEXT("Client_OnRespawned: %s is alive again."), *GetName());
}

void AExoPlayerController::Client_NotifyProtectedDenied_Implementation()
{
	ShowToast(EXOLOC("Территория защищена чужой базой (50 м)", "Protected by another player's base (50 m)"), 2.2f);
}

// ============================================================================ Pilot seat (Stage 5.4)

void AExoPlayerController::RequestSitSeat(int32 StructureId, int32 BlockIndex, bool bSit)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		return;
	}
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::SitSeat);
	Req.A = StructureId;
	Req.B = BlockIndex;
	Req.C = bSit ? 1 : 0;
	Con->SendRequest(this, Req); // authority -> HandleRequestServer directly; client -> Server_ConRequest
}

void AExoPlayerController::SetSeatedState_Server(bool bInSeated, int32 InStructureId, int32 InBlockIndex)
{
	bSeated = bInSeated;
	SeatedStructureId = bInSeated ? InStructureId : 0;
	SeatedBlockIndex = bInSeated ? InBlockIndex : INDEX_NONE;
	// Stage 5.8 (SEAT-CTRL): on the server's proxy of a REMOTE client (not the listening host) the Client RPC below does
	// not execute locally, so face the proxy body along the seat forward here; the replicated body then reads as seated
	// facing the seat on every other client. The owning client snaps its own view/body in Client_OnPilotSeatChanged.
	// (Tick → UpdateSeatedProxyFacing keeps the proxy aligned as the vehicle turns.)
	if (bInSeated && !IsLocalController())
	{
		UpdateSeatedProxyFacing();
	}
	// Client RPC: executes locally on the listen host, replicated to the owning client otherwise.
	Client_OnPilotSeatChanged(bInSeated, InStructureId, InBlockIndex);
}

void AExoPlayerController::Client_OnPilotSeatChanged_Implementation(bool bInSeated, int32 InStructureId, int32 InBlockIndex)
{
	bSeated = bInSeated;
	SeatedStructureId = bInSeated ? InStructureId : 0;
	SeatedBlockIndex = bInSeated ? InBlockIndex : INDEX_NONE;
	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn());
	if (bInSeated)
	{
		// Stage 5.8 (SEAT-CTRL): sit facing the seat forward — look yaw = seat forward, pitch 0, body capsule = seat forward.
		BeginSeatedView(Char);
	}
	else
	{
		// Stage 5.8 (SEAT-CTRL): stand up with the last horizontal look yaw (no view jump), pitch levelled; body follows look again.
		EndSeatedView(Char);
	}
	if (Char)
	{
		Char->SetSeatedState(bInSeated);
		if (!bInSeated && Char->bIsCrouched)
		{
			Char->UnCrouch();
		}
	}
	if (UExoUISubsystem* UI = UExoUISubsystem::Get(this))
	{
		if (bInSeated)
		{
			if constexpr (THasOpenPilotPanel<UExoUISubsystem>::value)
			{
				UI->OpenPilotPanel(InStructureId, InBlockIndex);
			}
		}
		else
		{
			if constexpr (THasClosePilotPanel<UExoUISubsystem>::value)
			{
				UI->ClosePilotPanel();
			}
		}
	}
	UE_LOG(LogExoNet, Log, TEXT("Client_OnPilotSeatChanged: %s seated=%d structure=%d block=%d."), *GetName(), bInSeated ? 1 : 0, InStructureId, InBlockIndex);
}

// ============================================================================ Pilot seat view / free look (Stage 5.8, Agent SEAT-CTRL)

bool AExoPlayerController::ComputeSeatedWorldYaw(int32 StructureId, int32 BlockIndex, float& OutYawDeg) const
{
	const UWorld* World = GetWorld();
	const UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	const TSharedPtr<FExoStructure> S = (Con && StructureId > 0) ? Con->FindStructure(StructureId) : nullptr;
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	const FExoBlockInstance& Block = S->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	if (!Def || Def->Family != EExoBlockFamily::PilotSeat || !Block.IsComplete())
	{
		return false;
	}
	// Seat mesh look direction = +X of the pilot seat block, rotated by the block LocalRot (same axis as
	// ExoVeh::ComputeSeatFrameLocal / SeatFrameFromBlock), then by the structure world rotation.
	// Stage 5.9: prefer the presentation actor's smoothed frame so the proxy faces the visually smooth vehicle.
	FQuat FrameRot = S->Rotation;
	if (Con)
	{
		if (const AExoStructureActor* Actor = Con->FindStructureActor(StructureId))
		{
			if (IsValid(Actor) && Actor->HasSmoothedTransform())
			{
				FrameRot = Actor->GetSmoothedRotation();
			}
		}
	}
	const FVector SeatForwardWorld = FrameRot.RotateVector(Block.LocalRot.RotateVector(FVector(1.0, 0.0, 0.0)));
	const float StructureYawDeg = FrameRot.Rotator().Yaw;
	OutYawDeg = ExoSeat::ForwardYawDeg(SeatForwardWorld, StructureYawDeg);
	return FMath::IsFinite(OutYawDeg);
}

void AExoPlayerController::BeginSeatedView(AExoPlayerCharacter* Char)
{
	// Default look = straight along the seat forward, pitch 0 (level). The offset is relative to the seat frame, so
	// mouse look and vehicle rotation compose cleanly in UpdateSeatedCamera.
	float SeatYawDeg = 0.0f;
	const bool bHaveSeat = ComputeSeatedWorldYaw(SeatedStructureId, SeatedBlockIndex, SeatYawDeg);
	SeatedLookOffset = ExoSeat::FLookOffset();
	if (bHaveSeat)
	{
		bSeatedViewActive = true;
		SeatedSeatYawDeg = SeatYawDeg;
		if (IsLocalController())
		{
			SetControlRotation(ExoSeat::ResolveSitView(SeatedSeatYawDeg));
		}
		if (Char)
		{
			Char->SetSeatedViewFacing(true); // body capsule keeps facing the seat forward while the head (control rotation) looks around
			if (IsLocalController())
			{
				Char->SetActorRotation(FRotator(0.0f, SeatedSeatYawDeg, 0.0f));
			}
		}
	}
	else
	{
		// Structure data not available yet (should not happen: the server validated the seat): UpdateSeatedCamera retries the
		// snap on the next local tick; the body already gets the seated facing so it never spins with the mouse.
		bSeatedViewActive = false;
		if (Char)
		{
			Char->SetSeatedViewFacing(true);
		}
	}
	UE_LOG(LogExoWorld, Log, TEXT("SeatView: sit snap structure=%d block=%d seatYaw=%.1f (haveSeat=%d, local=%d)."),
		SeatedStructureId, SeatedBlockIndex, SeatedSeatYawDeg, bHaveSeat ? 1 : 0, IsLocalController() ? 1 : 0);
}

void AExoPlayerController::EndSeatedView(AExoPlayerCharacter* Char)
{
	if (IsLocalController())
	{
		// Stand-up: keep the horizontal look yaw the player was last looking at (seat yaw + relative look yaw), level the
		// pitch so the walking view does not jump sideways or start staring at the sky.
		const FRotator StandRot = bSeatedViewActive
			? ExoSeat::ResolveStandView(SeatedSeatYawDeg, SeatedLookOffset)
			: ExoSeat::ResolveStandViewFromControl(GetControlRotation());
		SetControlRotation(StandRot);
		if (Char)
		{
			Char->SetSeatedViewFacing(false); // restore bUseControllerRotationYaw: the body follows the control yaw again
			Char->SetActorRotation(FRotator(0.0f, StandRot.Yaw, 0.0f));
		}
		UE_LOG(LogExoWorld, Log, TEXT("SeatView: stand structure=%d block=%d -> control yaw=%.1f pitch=0 (seatYaw=%.1f lookYaw=%.1f)."),
			SeatedStructureId, SeatedBlockIndex, StandRot.Yaw, SeatedSeatYawDeg, SeatedLookOffset.YawDeg);
	}
	else if (Char)
	{
		Char->SetSeatedViewFacing(false);
	}
	bSeatedViewActive = false;
	SeatedSeatYawDeg = 0.0f;
	SeatedLookOffset = ExoSeat::FLookOffset();
}

void AExoPlayerController::UpdateSeatedProxyFacing()
{
	// Server proxy of a remote seated client: no local camera here, only the replicated body transform. Keep it facing
	// the seat forward so other clients see the player seated facing the pilot direction, also while the vehicle turns.
	if (!HasAuthority() || IsLocalController() || !bSeated)
	{
		return;
	}
	float SeatYawDeg = 0.0f;
	if (!ComputeSeatedWorldYaw(SeatedStructureId, SeatedBlockIndex, SeatYawDeg))
	{
		return;
	}
	if (AExoPlayerCharacter* ProxyChar = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		const FRotator ActorRot = ProxyChar->GetActorRotation();
		if (FMath::Abs(ExoSeat::NormalizeYawDeg(ActorRot.Yaw - SeatYawDeg)) > 0.05f
			|| !FMath::IsNearlyZero(ActorRot.Pitch, 0.05f) || !FMath::IsNearlyZero(ActorRot.Roll, 0.05f))
		{
			ProxyChar->SetActorRotation(FRotator(0.0f, SeatYawDeg, 0.0f));
		}
	}
}

void AExoPlayerController::AddSeatedLookInput(float DeltaYawDeg, float DeltaPitchDeg)
{
	if (!bSeated || !IsLocalController() || bDead)
	{
		return;
	}
	// Mouse look is only relative state; UpdateSeatedCamera (PlayerTick, every frame while seated) turns it into the
	// control rotation relative to the CURRENT seat frame yaw, so the offsets survive vehicle turns without drift.
	SeatedLookOffset = ExoSeat::ApplyLookDelta(SeatedLookOffset, DeltaYawDeg, DeltaPitchDeg, SeatedLookPitchLimitDeg);
}

void AExoPlayerController::UpdateSeatedCamera(float DeltaSeconds)
{
	if (!IsLocalController())
	{
		return;
	}
	const bool bDeadNow = IsDead() || (Profile && Profile->IsDead());
	if (!bSeated || bDeadNow)
	{
		// Stand-up / death already ended the seated view (Client_OnPilotSeatChanged -> EndSeatedView); just drop the flag.
		bSeatedViewActive = false;
		return;
	}
	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn());
	UWorld* World = GetWorld();
	const UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	const TSharedPtr<FExoStructure> S = Con ? Con->FindStructure(SeatedStructureId) : nullptr;
	if (!S.IsValid() || !S->Blocks.IsValidIndex(SeatedBlockIndex))
	{
		// Structure streamed out / not synced yet: keep the last view, retry next tick.
		return;
	}
	const FExoBlockInstance& Block = S->Blocks[SeatedBlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
	if (!Def || Def->Family != EExoBlockFamily::PilotSeat || !Block.IsComplete())
	{
		return;
	}
	// Stage 5.9: seat camera & capsule follow the smoothed presentation frame of the vehicle actor (not the raw 10 Hz sim
	// transform), so the seated view and body move continuously every frame. Fallback: raw structure transform.
	FVector FrameOrigin = S->OriginCm;
	FQuat FrameRot = S->Rotation;
	if (Con)
	{
		if (const AExoStructureActor* Actor = Con->FindStructureActor(SeatedStructureId))
		{
			if (IsValid(Actor) && Actor->HasSmoothedTransform())
			{
				FrameOrigin = Actor->GetSmoothedOriginCm();
				FrameRot = Actor->GetSmoothedRotation();
			}
		}
	}
	// Stage 6.0 mechanisms: a seat on a moving joint group (rotor / hinge / piston, incl. nested groups) follows the
	// actor's extrapolated structure-local joint delta (rest pose -> animated pose of the seat block's group).
	FTransform JointDelta = FTransform::Identity;
	if (Con)
	{
		if (const AExoStructureActor* JointActor = Con->FindStructureActor(SeatedStructureId))
		{
			if (IsValid(JointActor) && JointActor->GetJointGroupCount() > 0)
			{
				JointDelta = JointActor->GetJointBlockDelta(SeatedBlockIndex);
			}
		}
	}
	const FVector SeatForwardLocal = JointDelta.TransformVectorNoScale(Block.LocalRot.RotateVector(FVector(1.0, 0.0, 0.0)));
	const float SeatYawDeg = ExoSeat::ForwardYawDeg(FrameRot.RotateVector(SeatForwardLocal), FrameRot.Rotator().Yaw);
	if (!bSeatedViewActive)
	{
		// Deferred sit snap (structure data arrived after the seat RPC): face the seat forward, pitch 0, zero offset.
		bSeatedViewActive = true;
		SeatedSeatYawDeg = SeatYawDeg;
		SeatedLookOffset = ExoSeat::FLookOffset();
		UE_LOG(LogExoWorld, Log, TEXT("SeatView: deferred sit snap structure=%d block=%d seatYaw=%.1f."), SeatedStructureId, SeatedBlockIndex, SeatedSeatYawDeg);
	}
	else if (!FMath::IsNearlyEqual(SeatedSeatYawDeg, SeatYawDeg, 0.001f))
	{
		// Vehicle / structure yaw changed (steering, physics): the look offsets stay relative to the new seat frame,
		// so the camera turns together with the seat.
		SeatedSeatYawDeg = SeatYawDeg;
	}

	// 1) Camera rotation = current seat forward yaw + relative look offset (pitch clamped to +/-85 deg).
	SetControlRotation(ExoSeat::ComposeSeatedView(SeatedSeatYawDeg, SeatedLookOffset, SeatedLookPitchLimitDeg));

	if (Char)
	{
		// 2) Body capsule keeps facing the seat forward (bUseControllerRotationYaw is disabled while seated), independent of
		//    where the player looks. bUseControllerRotation* for pitch / roll are off, so only yaw is ever applied here.
		const FRotator ActorRot = Char->GetActorRotation();
		if (FMath::Abs(ExoSeat::NormalizeYawDeg(ActorRot.Yaw - SeatedSeatYawDeg)) > 0.05f
			|| !FMath::IsNearlyZero(ActorRot.Pitch, 0.05f) || !FMath::IsNearlyZero(ActorRot.Roll, 0.05f))
		{
			Char->SetActorRotation(FRotator(0.0f, SeatedSeatYawDeg, 0.0f));
		}
		// 3) Seat eye point follows the smoothed actor frame (stage 5.9: no 10 Hz steps). Remote clients get the extended
		//    VehicleSync transform/velocities and dead-reckon between packets; the server does the same in UpdateSeatedRiders.
		const double CamZ = static_cast<double>(Char->GetCrouchedCameraZ());
		FVector SeatEye = ExoVeh::ComputeSeatEyeFromFrame(*S, Block, Def, FrameOrigin, FrameRot);
		if (!JointDelta.Equals(FTransform::Identity, 1.0e-6f))
		{
			// world = Frame * Delta(restLocal): the seat rides the moving joint group.
			const FVector LocalEye = FrameRot.UnrotateVector(SeatEye - FrameOrigin);
			SeatEye = FrameOrigin + FrameRot.RotateVector(JointDelta.TransformPosition(LocalEye));
		}
		const FVector Target(SeatEye.X, SeatEye.Y, SeatEye.Z - CamZ);
		if (FVector::DistSquared(Char->GetActorLocation(), Target) > 0.0004) // > 0.02 cm
		{
			Char->SetActorLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
		}
	}
}

void AExoPlayerController::NotifyPlayerDied()
{
	if (!HasAuthority() || bDead)
	{
		return;
	}
	// Stage 5.4: dying while seated in a pilot seat -> stand up first (closes the pilot panel, leaves the seat).
	if (bSeated)
	{
		RequestSitSeat(SeatedStructureId, SeatedBlockIndex, false);
	}
	bDead = true;
	if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		Char->SetDeadState(true);
	}
	FlushPressedKeys();
	CachedSpawnOptions = ExoBase::BuildSpawnOptions(GetWorld(), this);
	int32 BaseOptions = 0;
	for (const FExoSpawnOption& Option : CachedSpawnOptions)
	{
		BaseOptions += (Option.StructureId > 0) ? 1 : 0;
	}
	UE_LOG(LogExoWorld, Log, TEXT("NotifyPlayerDied: %s died -> spawn select with %d option(s) (%d base(s) with a respawn point)."),
		*GetName(), CachedSpawnOptions.Num(), BaseOptions);
	Client_ShowSpawnSelect(CachedSpawnOptions);
}

void AExoPlayerController::RequestRespawn(int32 StructureId)
{
	if (!bDead)
	{
		return;
	}
	if (HasAuthority())
	{
		Server_RequestRespawn_Implementation(StructureId);
	}
	else
	{
		Server_RequestRespawn(StructureId);
	}
}

void AExoPlayerController::HandleKillPlaneRespawn()
{
	if (!HasAuthority())
	{
		return;
	}
	UExoProfileComponent* Prof = GetProfile();
	if (!bDead && !(Prof && Prof->IsDead()))
	{
		return;
	}
	bDead = false;
	if (Prof && Prof->IsDead())
	{
		Prof->ReviveAfterRespawn();
	}
	if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		Char->SetDeadState(false);
	}
	Client_HideSpawnSelect();
	Client_OnRespawned();
	UE_LOG(LogExoWorld, Log, TEXT("Kill-plane respawn: %s revived and the spawn select was cleared."), *GetName());
}

// ============================================================================ Loose rock RPCs (Stage 5.1, Agent ROCKS)

void AExoPlayerController::Server_RequestPickRock_Implementation(int32 RockId)
{
	if (UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this))
	{
		Rocks->ServerPickRock(this, RockId);
	}
}

bool AExoPlayerController::Server_RequestPickRock_Validate(int32 RockId)
{
	return RockId > 0;
}

void AExoPlayerController::Server_RequestRockSync_Implementation()
{
	if (UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this))
	{
		Rocks->HandleSyncRequest(this);
	}
}

bool AExoPlayerController::Server_RequestRockSync_Validate()
{
	return true;
}

void AExoPlayerController::Client_ReceiveRockPick_Implementation(int32 RockId)
{
	if (UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this))
	{
		Rocks->HandlePickEvent(RockId);
		++RockEventsReceived;
	}
}

void AExoPlayerController::Client_ReceiveRockSyncDone_Implementation(int32 PickedCount)
{
	bRockSyncComplete = true;
	UE_LOG(LogExoNet, Log, TEXT("Client loose rock sync complete: %d picked rock id(s) replayed (%d event(s) received)."), PickedCount, RockEventsReceived);
}

// ============================================================================ Pickup feed RPC (Stage 5.5, Agent PICKUPS)

void AExoPlayerController::Client_ReceivePickupFeed_Implementation(const TArray<FExoItemStack>& Items)
{
	if (UExoUISubsystem* UI = UExoUISubsystem::Get(this))
	{
		UI->PushPickupFeedBatch(Items);
	}
}

// ============================================================================ River source RPCs (Stage 5.3, Agent RIVERS)

void AExoPlayerController::Server_RequestRiverSourceSync_Implementation()
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		return;
	}
	if (!HasAuthority())
	{
		return;
	}
	ExoRiver::HandleSyncRequest(*Water, this);
}

bool AExoPlayerController::Server_RequestRiverSourceSync_Validate()
{
	return true;
}

void AExoPlayerController::Client_ReceiveRiverSources_Implementation(const FString& Snapshot)
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveRiverSources ignored: water world not ready (%d chars)."), Snapshot.Len());
		return;
	}
	int32 AppliedRevision = 0;
	const ExoRiver::EExoRiverSnapshotResult Result = ExoRiver::ApplyClientSnapshot(*Water, Snapshot, &AppliedRevision);
	const TCHAR* ResultName = TEXT("REJECTED");
	switch (Result)
	{
	case ExoRiver::EExoRiverSnapshotResult::Applied: ResultName = TEXT("APPLIED"); break;
	case ExoRiver::EExoRiverSnapshotResult::AlreadyCurrent: ResultName = TEXT("ALREADY_CURRENT"); break;
	case ExoRiver::EExoRiverSnapshotResult::Stale: ResultName = TEXT("STALE"); break;
	default: break;
	}
	if (Result == ExoRiver::EExoRiverSnapshotResult::Applied || Result == ExoRiver::EExoRiverSnapshotResult::AlreadyCurrent)
	{
		const bool bWasSynced = bRiverSourceSyncComplete;
		bRiverSourceSyncComplete = true;
		RiverSourceRevision = AppliedRevision;
		++RiverSourceSnapshotsReceived;
		if (Result == ExoRiver::EExoRiverSnapshotResult::Applied)
		{
			UE_LOG(LogExoNet, Log, TEXT("Client river sources %s: rev=%d (%d chars, applied %d, received %d, seed %u)."),
				bWasSynced ? TEXT("updated") : TEXT("SYNCED"), AppliedRevision, Snapshot.Len(), RiverSourceRevision, RiverSourceSnapshotsReceived, ObservedRiverSourceSeed);
		}
		else
		{
			UE_LOG(LogExoNet, Verbose, TEXT("Client river sources keep-alive: rev=%d already current (%d chars, received %d)."), AppliedRevision, Snapshot.Len(), RiverSourceSnapshotsReceived);
		}
	}
	else
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveRiverSources ignored (%s): %d chars, local rev %d (seed %u)."), ResultName, Snapshot.Len(), RiverSourceRevision, ObservedRiverSourceSeed);
	}
}

// ============================================================================ Water RPCs (Stage 3)

void AExoPlayerController::Server_RequestWaterSync_Implementation(uint32 LastWaterSequence)
{
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->HandleWaterSyncRequest(this, LastWaterSequence);
	}
}

bool AExoPlayerController::Server_RequestWaterSync_Validate(uint32 LastWaterSequence)
{
	return true;
}

void AExoPlayerController::Client_ReceiveWaterEventBatch_Implementation(const FExoWaterEventBatch& Batch)
{
	UWorld* World = GetWorld();
	AExoWorldManager* Manager = GetWorldManager();
	if (!World || !Manager || !Manager->IsWorldReady())
	{
		UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveWaterEventBatch ignored: world not ready (%d events)."), Batch.Events.Num());
		return;
	}

	const uint32 ManagerSeed = Manager->GetWorldSeed();
	if (Batch.WorldSeed != ManagerSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveWaterEventBatch: seed mismatch (batch %u, local %u), ignoring %d events."), Batch.WorldSeed, ManagerSeed, Batch.Events.Num());
		return;
	}
	if (ObservedWaterSeed != ManagerSeed)
	{
		ResetWaterSyncState(ManagerSeed);
	}
	if (Batch.Events.Num() == 0)
	{
		return;
	}
	++WaterBatchesReceived;

	// Ordered reliable RPCs: events with Sequence <= frontier are duplicates (overlapping sync /
	// live batches) and are dropped. Unsequenced events (Sequence == 0) always pass.
	FExoWaterEventBatch Filtered;
	Filtered.WorldSeed = Batch.WorldSeed;
	Filtered.bSyncBatch = Batch.bSyncBatch;
	Filtered.BatchIndex = Batch.BatchIndex;
	Filtered.BatchCount = Batch.BatchCount;
	Filtered.Events.Reserve(Batch.Events.Num());

	uint32 HighestFilteredSequence = 0;
	for (const FExoWaterEvent& Event : Batch.Events)
	{
		if (Event.Sequence == 0 || Event.Sequence > LastReceivedWaterSequence)
		{
			Filtered.Events.Add(Event);
			HighestFilteredSequence = FMath::Max(HighestFilteredSequence, Event.Sequence);
		}
	}

	// Frontier known on the server: header last sequence plus every accepted event.
	LatestWaterSequence = FMath::Max(LatestWaterSequence, FMath::Max(Batch.LastSequence, HighestFilteredSequence));

	if (Filtered.Events.Num() == 0)
	{
		if (bWaterSyncInfoReceived && LastReceivedWaterSequence >= LatestWaterSequence)
		{
			bWaterSyncComplete = true;
		}
		return;
	}

	LastReceivedWaterSequence = FMath::Max(LastReceivedWaterSequence, HighestFilteredSequence);
	Filtered.FirstSequence = Filtered.Events[0].Sequence;
	Filtered.LastSequence = HighestFilteredSequence > 0 ? HighestFilteredSequence : Filtered.Events.Last().Sequence;
	WaterEventsReceived += Filtered.Events.Num();
	LastWaterSyncProgressTimeSeconds = World->GetTimeSeconds();

	Manager->ApplyClientWaterBatch(Filtered);

	// Live events may push the frontier beyond the sync summary; completion is re-evaluated here.
	if (bWaterSyncInfoReceived && LastReceivedWaterSequence >= LatestWaterSequence)
	{
		bWaterSyncComplete = true;
	}

	UE_LOG(LogExoNet, Verbose, TEXT("Client_ReceiveWaterEventBatch: %d/%d new events applied (frontier %u, latest %u, batches %d, events %d, sync=%d)."),
		Filtered.Events.Num(), Batch.Events.Num(), LastReceivedWaterSequence, LatestWaterSequence, WaterBatchesReceived, WaterEventsReceived, bWaterSyncComplete ? 1 : 0);
}

void AExoPlayerController::Client_ReceiveWaterSyncInfo_Implementation(const FExoWaterSyncInfo& Info)
{
	AExoWorldManager* Manager = GetWorldManager();
	const uint32 ManagerSeed = Manager ? Manager->GetWorldSeed() : 0;
	if (!Manager || !Manager->IsWorldReady() || Info.WorldSeed != ManagerSeed)
	{
		UE_LOG(LogExoNet, Warning, TEXT("Client_ReceiveWaterSyncInfo ignored: seed mismatch (info %u, local %u) or world not ready."), Info.WorldSeed, ManagerSeed);
		return;
	}
	if (ObservedWaterSeed != ManagerSeed)
	{
		ResetWaterSyncState(ManagerSeed);
	}

	LatestWaterSequence = FMath::Max(LatestWaterSequence, Info.LatestSequence);
	TotalWaterEvents = Info.TotalEvents;
	bWaterSyncInfoReceived = true;
	bWaterSyncComplete = (LastReceivedWaterSequence >= Info.LatestSequence);
	if (UWorld* World = GetWorld())
	{
		LastWaterSyncProgressTimeSeconds = World->GetTimeSeconds();
	}

	UE_LOG(LogExoNet, Log, TEXT("Client_ReceiveWaterSyncInfo: seed=%u latestSeq=%u totalEvents=%d truncated=%d | local frontier=%u -> %s"),
		Info.WorldSeed, Info.LatestSequence, Info.TotalEvents, Info.bTruncated ? 1 : 0, LastReceivedWaterSequence, bWaterSyncComplete ? TEXT("SYNCED") : TEXT("PENDING"));
}

bool AExoPlayerController::IsSyncComplete() const
{
	if (HasAuthority())
	{
		return true;
	}
	return bSyncInfoReceived && LastReceivedSequence >= LatestServerSequence;
}

bool AExoPlayerController::IsWaitingForSync() const
{
	return !HasAuthority() && !IsSyncComplete();
}

float AExoPlayerController::GetLastBatchAgeSeconds() const
{
	if (LastBatchTimeSeconds < 0.0 || !GetWorld())
	{
		return -1.0f;
	}
	return static_cast<float>(FMath::Max(0.0, GetWorld()->GetTimeSeconds() - LastBatchTimeSeconds));
}

// ============================================================================ UI state

void AExoPlayerController::ApplyMenuInputMode()
{
	if (!IsLocalController())
	{
		return;
	}

	if (bMenuOpen)
	{
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		SetInputMode(Mode);
		bShowMouseCursor = true;
	}
	else
	{
		FInputModeGameOnly Mode;
		Mode.SetConsumeCaptureMouseDown(false);
		SetInputMode(Mode);
		bShowMouseCursor = false;
	}
}

void AExoPlayerController::SetMenuOpen(bool bOpen)
{
	if (bMenuOpen == bOpen)
	{
		ApplyMenuInputMode();
		return;
	}

	bMenuOpen = bOpen;
	if (IsLocalController())
	{
		// Opening or closing the menu drops any held mouse/key so mining and movement stop cleanly.
		FlushPressedKeys();
		ApplyMenuInputMode();
	}
}

void AExoPlayerController::SetDebugOverlayVisible(bool bVisible)
{
	bDebugVisible = bVisible;
	if (IsLocalController())
	{
		ShowToast(bDebugVisible ? TEXT("Debug overlay ON (F3)") : TEXT("Debug overlay OFF"), 1.5f);
	}
}

void AExoPlayerController::SetDebugView(EExoDebugView InView)
{
	DebugView = InView;
	if (IsLocalController())
	{
		ShowToast(FString::Printf(TEXT("Debug view: %s"), *GetDebugViewName(DebugView)), 1.75f);
	}
}

void AExoPlayerController::CycleDebugView()
{
	const int32 Count = static_cast<int32>(EExoDebugView::Water) + 1;
	const int32 Next = (static_cast<int32>(DebugView) + 1) % Count;
	SetDebugView(static_cast<EExoDebugView>(Next));
}

FString AExoPlayerController::GetDebugViewName(EExoDebugView View)
{
	switch (View)
	{
	case EExoDebugView::Off:          return TEXT("Off");
	case EExoDebugView::ChunkBounds:  return TEXT("Chunk Bounds");
	case EExoDebugView::LOD:          return TEXT("LOD");
	case EExoDebugView::MaterialProbe:return TEXT("Material Probe");
	case EExoDebugView::SdfProbe:     return TEXT("SDF Probe");
	case EExoDebugView::Collision:    return TEXT("Collision");
	case EExoDebugView::Instability:  return TEXT("Instability");
	case EExoDebugView::OreProbe:     return TEXT("Ore Probe");
	case EExoDebugView::Vegetation:   return TEXT("Vegetation");
	case EExoDebugView::Water:        return TEXT("Water");
	default:                         return TEXT("Unknown");
	}
}

void AExoPlayerController::ShowToast(const FString& Message, float DurationSeconds)
{
	ToastText = Message;
	ToastDuration = FMath::Max(0.1f, DurationSeconds);
	ToastTimeRemaining = ToastDuration;
}

void AExoPlayerController::ClearToast()
{
	ToastText.Reset();
	ToastTimeRemaining = 0.0f;
}

// ============================================================================ Input handlers

bool AExoPlayerController::IsGameplayBlockedByUI() const
{
	if (bMenuOpen)
	{
		return true;
	}
	if (const UWorld* World = GetWorld())
	{
		if (const UExoUISubsystem* UI = World->GetSubsystem<UExoUISubsystem>())
		{
			return UI->IsGameplayInputBlocked();
		}
	}
	return false;
}

bool AExoPlayerController::IsMenuOpen() const
{
	return IsGameplayBlockedByUI();
}

void AExoPlayerController::HandleToggleMenu()
{
	// Esc goes through the centralized UI State Manager (closes the topmost surface or opens the pause menu).
	if (UExoUISubsystem* UI = GetWorld() ? GetWorld()->GetSubsystem<UExoUISubsystem>() : nullptr)
	{
		if (UI->GetState() != EExoUIState::Boot)
		{
			UI->OnEscape();
			return;
		}
	}
	SetMenuOpen(!bMenuOpen);
}

void AExoPlayerController::HandleUIToggleInventory()
{
	if (!IsLocalController())
	{
		return;
	}
	if (UExoUISubsystem* UI = GetWorld() ? GetWorld()->GetSubsystem<UExoUISubsystem>() : nullptr)
	{
		UI->OnGameKey_Inventory();
	}
}

void AExoPlayerController::HandleUIBuildMenu()
{
	if (!IsLocalController())
	{
		return;
	}
	if (UExoUISubsystem* UI = GetWorld() ? GetWorld()->GetSubsystem<UExoUISubsystem>() : nullptr)
	{
		UI->OnGameKey_Build();
	}
}

void AExoPlayerController::HandleUIChat()
{
	if (!IsLocalController())
	{
		return;
	}
	if (UExoUISubsystem* UI = GetWorld() ? GetWorld()->GetSubsystem<UExoUISubsystem>() : nullptr)
	{
		UI->OnGameKey_Chat();
	}
}

void AExoPlayerController::HandleUIHotbarKey(int32 Index)
{
	if (!IsLocalController() || IsGameplayBlockedByUI() || !Inventory)
	{
		return;
	}
	Inventory->PreviewSelectHotbar(Index);
}

void AExoPlayerController::HandleUIHotbarPrev()
{
	if (!IsLocalController() || IsGameplayBlockedByUI() || !Inventory)
	{
		return;
	}
	// Stage 5.4: Ctrl + wheel in build mode adjusts the build projection distance (wheel up = farther) and never
	// switches the hotbar (the same Ctrl+wheel branch also lives in UExoUISubsystem::OnMouseWheel).
	if (IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl))
	{
		if (UExoBuildComponent* Build = GetBuildSystem())
		{
			if (Build->IsInBuildMode())
			{
				Build->AdjustProjectionDistance(1.0f);
				return;
			}
		}
	}
	Inventory->PreviewSelectHotbar((Inventory->GetSelectedHotbar() + UExoInventoryComponent::NumHotbar - 1) % UExoInventoryComponent::NumHotbar);
}

void AExoPlayerController::HandleUIHotbarNext()
{
	if (!IsLocalController() || IsGameplayBlockedByUI() || !Inventory)
	{
		return;
	}
	// Stage 5.4: Ctrl + wheel in build mode adjusts the build projection distance (wheel down = closer).
	if (IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl))
	{
		if (UExoBuildComponent* Build = GetBuildSystem())
		{
			if (Build->IsInBuildMode())
			{
				Build->AdjustProjectionDistance(-1.0f);
				return;
			}
		}
	}
	Inventory->PreviewSelectHotbar((Inventory->GetSelectedHotbar() + 1) % UExoInventoryComponent::NumHotbar);
}

void AExoPlayerController::HandleUIInteract()
{
	if (!IsLocalController() || bDead || IsGameplayBlockedByUI())
	{
		return;
	}
	// Stage 5.4: F while seated (pilot panel closed) stands the player up.
	if (bSeated)
	{
		RequestSitSeat(SeatedStructureId, SeatedBlockIndex, false);
		return;
	}
	ExoInteraction::Execute(this);
}

void AExoPlayerController::HandleToggleDebug()
{
	SetDebugOverlayVisible(!bDebugVisible);
}

void AExoPlayerController::HandleToggleHud()
{
	bHudHidden = !bHudHidden;
}

void AExoPlayerController::HandleToggleDebugViewKey()
{
	CycleDebugView();
}

void AExoPlayerController::HandleQuickSave()
{
	if (!HasAuthority())
	{
		ShowToast(TEXT("Quick save is only available on the host"), GToastDefaultDuration);
		return;
	}
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->SaveNow();
		const FString Slot = Manager->GetSaveSlot();
		ShowToast(FString::Printf(TEXT("World saved to slot '%s'"), *Slot), GToastDefaultDuration);
		UE_LOG(LogExoSave, Log, TEXT("Quick save requested by %s (slot %s)."), *GetName(), *Slot);
	}
	else
	{
		ShowToast(TEXT("Quick save failed: world manager missing"), GToastDefaultDuration);
	}
}

void AExoPlayerController::HandleScreenshot()
{
	FScreenshotRequest::RequestScreenshot(false);
	ShowToast(TEXT("Screenshot saved to Saved/Screenshots"), 2.0f);
}

// ============================================================================ Console commands

void AExoPlayerController::PrintMessage(const FString& Message, bool bToast, bool bWarning)
{
	if (bWarning)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("%s"), *Message);
	}
	else
	{
		UE_LOG(LogExoWorld, Log, TEXT("%s"), *Message);
	}
	if (bToast && IsLocalController())
	{
		ShowToast(Message, GToastDefaultDuration);
	}
}

void AExoPlayerController::RegenerateFromConsole(int32 Seed, bool bResetSave)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoSeed/ExoResetWorld: server only (run it on the host or in standalone)."), true, true);
		return;
	}

	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager)
	{
		PrintMessage(TEXT("ExoSeed/ExoResetWorld: world manager is not available."), true, true);
		return;
	}

	const uint32 NewSeed = static_cast<uint32>(FMath::Max(Seed, 0));
	if (Manager->RegenerateWorld(NewSeed, bResetSave))
	{
		UE_LOG(LogExoWorld, Log, TEXT("World regenerated from console: seed=%u resetSave=%d."), NewSeed, bResetSave ? 1 : 0);
		HandleWorldRegenerated();
		ShowToast(FString::Printf(TEXT("World regenerated: seed %u%s"), NewSeed, bResetSave ? TEXT(" (save reset)") : TEXT("")), GToastDefaultDuration);
	}
	else
	{
		PrintMessage(TEXT("World regeneration failed (Stage 1 supports it in standalone only)."), true, true);
	}
}

void AExoPlayerController::HandleWorldRegenerated()
{
	AExoWorldManager* Manager = GetWorldManager();
	UExoChunkSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	const uint32 Seed = Manager ? Manager->GetWorldSeed() : 0;

	ResetSyncState(Seed, true);
	ClearToast();

	if (!IsLocalController())
	{
		return;
	}

	APawn* LocalPawn = GetPawn();
	if (!LocalPawn && Manager)
	{
		// No pawn yet (rare): nothing to move, the game mode spawns the next one at the new spawn.
		return;
	}

	// FindSpawnPointCm() is already ~120-140 cm above the ground; add a small safety margin.
	FVector Spawn = Manager ? Manager->GetSpawnPointCm() : FVector(0.0, 0.0, 300.0);
	Spawn.Z += 20.0;

	FRotator FaceRotation(0.0f, 0.0f, 0.0f);
	if (Subsystem && Subsystem->IsWorldInitialized())
	{
		FaceRotation.Yaw = AExoGameMode::ComputeVistaYaw(Subsystem, Spawn);
	}
	TeleportLocalPawnTo(Spawn, &FaceRotation);
}

void AExoPlayerController::TeleportLocalPawnTo(const FVector& LocationCm, const FRotator* FaceRotation)
{
	APawn* LocalPawn = GetPawn();
	if (!LocalPawn)
	{
		return;
	}

	if (ACharacter* LocalCharacter = Cast<ACharacter>(LocalPawn))
	{
		if (UCharacterMovementComponent* Move = LocalCharacter->GetCharacterMovement())
		{
			Move->StopMovementImmediately();
		}
	}
	if (AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(LocalPawn))
	{
		ExoChar->NotifyTeleported();
	}

	LocalPawn->SetActorLocation(LocationCm, false, nullptr, ETeleportType::TeleportPhysics);
	if (FaceRotation)
	{
		// The camera follows the control rotation (bUsePawnControlRotation), so this re-aims the view.
		SetControlRotation(*FaceRotation);
		LocalPawn->SetActorRotation(FRotator(0.0f, FaceRotation->Yaw, 0.0f));
	}
}

void AExoPlayerController::ExoSeed(int32 Seed)
{
	RegenerateFromConsole(Seed, false);
}

void AExoPlayerController::ExoResetWorld(int32 Seed)
{
	RegenerateFromConsole(Seed, true);
}

void AExoPlayerController::ExoSave()
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoSave: server only (quick save F5 works on the host)."), true, true);
		return;
	}
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		Manager->SaveNow();
		PrintMessage(TEXT("ExoSave: dirty chunk deltas flushed to disk."), true, false);
	}
	else
	{
		PrintMessage(TEXT("ExoSave: world manager is not available."), true, true);
	}
}

void AExoPlayerController::ExoDig(float Radius)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoDig: server only (run it on the host or in standalone)."), true, true);
		return;
	}

	UWorld* World = GetWorld();
	AExoWorldManager* Manager = GetWorldManager();
	APawn* LocalPawn = GetPawn();
	if (!World || !Manager || !LocalPawn)
	{
		PrintMessage(TEXT("ExoDig: world manager or local pawn is not available."), true, true);
		return;
	}

	FVector ViewLocation = FVector::ZeroVector;
	FVector Direction = FVector::ForwardVector;
	if (const AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(LocalPawn))
	{
		// Use the character camera helpers (camera location + current control-rotation forward).
		ViewLocation = ExoChar->GetCameraLocation();
		Direction = ExoChar->GetCameraForward();
	}
	else
	{
		FRotator ViewRotation = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLocation, ViewRotation);
		Direction = ViewRotation.Vector();
	}

	// Long debug trace so the command also works when aiming at a distant cliff.
	constexpr float DebugTraceDistanceCm = 30000.0f;
	FHitResult Hit;
	FCollisionQueryParams Params(FName(TEXT("ExoDebugDig")), false);
	const bool bHit = World->LineTraceSingleByObjectType(
		Hit, ViewLocation, ViewLocation + Direction * DebugTraceDistanceCm, FCollisionObjectQueryParams(ECC_WorldStatic), Params);
	if (!bHit)
	{
		PrintMessage(TEXT("ExoDig: no world-static surface in front of the camera."), true, true);
		return;
	}

	const float ClampedRadius = FMath::Clamp(Radius, 50.0f, 300.0f);
	// Sink the sphere centre into the surface so most of the carve is buried. Larger spheres sit the
	// full 100 cm in; smaller ones stay shallower so the blast still breaks the surface.
	const float InsetCm = FMath::Min(100.0f, ClampedRadius * 0.7f);

	FExoDigOp Op;
	Op.Center = FVector_NetQuantize(Hit.ImpactPoint - Hit.ImpactNormal * InsetCm);
	Op.Axis = FVector_NetQuantizeNormal(-Hit.ImpactNormal);
	Op.RadiusCm = ClampedRadius;
	Op.LengthCm = 0.0f;
	Op.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
	Op.Seed = static_cast<uint8>(FMath::RandRange(0, 255));
	Op.Sequence = 0;
	Op.bCollapse = false;

	// Requester == nullptr: an explicit debug blast, not subject to the player's short tool range.
	Manager->AuthoritativeApplyDig(Op, nullptr);
	PrintMessage(FString::Printf(TEXT("ExoDig: sphere r=%.0f at (%.0f, %.0f, %.0f)."), ClampedRadius, Op.Center.X, Op.Center.Y, Op.Center.Z), true, false);
}

void AExoPlayerController::ExoRaise(float Radius, int32 Stacks, float HeightStep)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoRaise: server/standalone only (run it on the host)."), true, true);
		return;
	}
	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager || !Manager->IsWorldReady())
	{
		PrintMessage(TEXT("ExoRaise: world manager is not ready yet."), true, true);
		return;
	}
	if (!FMath::IsFinite(Radius) || !FMath::IsFinite(HeightStep))
	{
		PrintMessage(TEXT("ExoRaise: radius and height step must be finite numbers."), true, true);
		return;
	}

	FVector Aim = FVector::ZeroVector;
	if (!ResolveRaiseAimPointCm(Aim))
	{
		PrintMessage(TEXT("ExoRaise: could not resolve an aim point."), true, true);
		return;
	}
	const float ClampedRadius = FMath::Clamp(Radius, 80.0f, 400.0f);
	const int32 ClampedStacks = FMath::Clamp(Stacks, 1, 12);
	const float ClampedStep = FMath::Clamp(HeightStep, 10.0f, 200.0f);
	const int32 Placed = PlaceSoilFillSpheres(Aim, ClampedRadius, ClampedStacks, ClampedStep);
	PrintMessage(FString::Printf(TEXT("ExoRaise: placed %d soil spheres (r=%.0f, step=%.0f) at (%.0f, %.0f, %.0f)."),
		Placed, ClampedRadius, ClampedStep, Aim.X, Aim.Y, Aim.Z), true, Placed == 0);
}

void AExoPlayerController::ExoTool(int32 Index)
{
	AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(GetPawn());
	if (!ExoChar)
	{
		PrintMessage(TEXT("ExoTool: no local ExoWorld character."), true, true);
		return;
	}
	if (Index < 0 || Index >= FExoMiningTools::NumTools())
	{
		PrintMessage(FString::Printf(TEXT("ExoTool: invalid index %d (valid 0..%d)."), Index, FExoMiningTools::NumTools() - 1), true, true);
		return;
	}
	ExoChar->SetToolIndex(Index);
	PrintMessage(FString::Printf(TEXT("Tool %d: %s"), Index, *FExoMiningTools::GetName(Index)), true, false);
}

void AExoPlayerController::ExoDebugView(int32 View)
{
	const int32 MaxView = static_cast<int32>(EExoDebugView::Water);
	const int32 Clamped = FMath::Clamp(View, 0, MaxView);
	SetDebugView(static_cast<EExoDebugView>(Clamped));
	UE_LOG(LogExoWorld, Log, TEXT("ExoDebugView: %d (%s)."), Clamped, *GetDebugViewName(DebugView));
}

void AExoPlayerController::ExoTeleport(float X, float Y)
{
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Subsystem = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!Subsystem || !Subsystem->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoTeleport: world is not initialized yet."), true, true);
		return;
	}
	if (!GetPawn())
	{
		PrintMessage(TEXT("ExoTeleport: no local pawn to teleport."), true, true);
		return;
	}
	if (!FMath::IsFinite(X) || !FMath::IsFinite(Y))
	{
		PrintMessage(TEXT("ExoTeleport: X and Y must be finite numbers."), true, true);
		return;
	}

	// World is Z-up: horizontal coordinates are (X, Y); terrain height is returned along Z.
	// GetTerrainHeightCm(XCm, ZCm) takes the two horizontal ground coordinates, i.e. world X and world Y.
	const float GroundZ = Subsystem->GetTerrainHeightCm(X, Y);
	const FVector Target(X, Y, static_cast<double>(GroundZ) + 140.0);
	TeleportLocalPawnTo(Target, nullptr);
	PrintMessage(FString::Printf(TEXT("ExoTeleport: (%.0f, %.0f, %.0f) [terrain height %.0f + 140]."), Target.X, Target.Y, Target.Z, GroundZ), true, false);
}

// ============================================================================ Pickup QA exec commands (Stage 5.5, Agent PICKUPS)

void AExoPlayerController::ExoPickupSpawn(const FString& ItemId, int32 Count, float ForwardCm, float SideCm)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoPickupSpawn: server only (run it on the host or in standalone)."), true, true);
		return;
	}
	const FName Id(*ItemId);
	if (!ExoItems::Find(Id))
	{
		PrintMessage(FString::Printf(TEXT("ExoPickupSpawn: unknown item id '%s'."), *ItemId), true, true);
		return;
	}
	UWorld* World = GetWorld();
	APawn* LocalPawn = GetPawn();
	if (!World || !LocalPawn)
	{
		PrintMessage(TEXT("ExoPickupSpawn: world or pawn is not available."), true, true);
		return;
	}
	const float FwdCm = FMath::Clamp(ForwardCm, 40.0f, 900.0f);
	const float RightCm = FMath::Clamp(SideCm, -600.0f, 600.0f);
	const FRotator YawRot(0.0f, LocalPawn->GetActorRotation().Yaw, 0.0f);
	const FVector Fwd = YawRot.Vector().GetSafeNormal2D();
	const FVector Right = FVector::CrossProduct(FVector::UpVector, Fwd).GetSafeNormal();
	const FVector Loc = LocalPawn->GetActorLocation() + Fwd * FwdCm + Right * RightCm + FVector(0.0, 0.0, 30.0);
	const FVector Vel = Right * FMath::FRandRange(-35.0f, 35.0f) + FVector(0.0, 0.0, FMath::FRandRange(60.0f, 110.0f));
	const int32 SafeCount = FMath::Clamp(Count, 1, 99);
	if (AExoItemPickupActor* Pickup = World->SpawnActor<AExoItemPickupActor>(AExoItemPickupActor::StaticClass(), FTransform(FRotator::ZeroRotator, Loc)))
	{
		Pickup->InitPickupServer(Id, SafeCount, Vel);
		PrintMessage(FString::Printf(TEXT("ExoPickupSpawn: %s x%d at (%.0f, %.0f, %.0f) fwd=%.0f side=%.0f."), *ItemId, SafeCount, Loc.X, Loc.Y, Loc.Z, FwdCm, RightCm), true, false);
	}
}

void AExoPlayerController::ExoPickupFeedTest(const FString& ItemId, int32 Count)
{
	const FName Id(*ItemId);
	if (!ExoItems::Find(Id) || Count <= 0)
	{
		PrintMessage(FString::Printf(TEXT("ExoPickupFeedTest: unknown item '%s' or count <= 0."), *ItemId), true, true);
		return;
	}
	if (Inventory)
	{
		Inventory->NotifyOwnerPickup(Id, Count);
	}
	PrintMessage(FString::Printf(TEXT("ExoPickupFeedTest: feed +%d %s."), Count, *ItemId), true, false);
}

void AExoPlayerController::ExoLookAt(float PitchDeg, float YawOffsetDeg)
{
	APawn* LocalPawn = GetPawn();
	if (!LocalPawn)
	{
		PrintMessage(TEXT("ExoLookAt: no local pawn."), true, true);
		return;
	}
	const FRotator Cur = GetControlRotation();
	const FRotator NewRot(FMath::Clamp(PitchDeg, -85.0f, 45.0f), FRotator::NormalizeAxis(Cur.Yaw + FMath::Clamp(YawOffsetDeg, -180.0f, 180.0f)), 0.0f);
	// The first-person camera follows the control rotation (bUsePawnControlRotation); keep the body yaw aligned too.
	SetControlRotation(NewRot);
	LocalPawn->SetActorRotation(FRotator(0.0f, NewRot.Yaw, 0.0f));
	UE_LOG(LogExoWorld, Log, TEXT("ExoLookAt: pitch=%.1f yaw=%.1f."), NewRot.Pitch, NewRot.Yaw);
}

// Stage 5.5 QA: take ALL logs from a felled Black Alder in one F press + stick pile prompt/pickup.
void AExoPlayerController::ExoTreeTakeAllTest(int32 MinLogs)
{
	const int32 NeedLogs = FMath::Clamp(MinLogs, 1, 4);
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoTreeTakeAllTest: server only (run it on the host or in standalone)."), true, true);
		return;
	}
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	APawn* LocalPawn = GetPawn();
	if (!Trees || !Trees->IsAuthoritative() || !LocalPawn)
	{
		PrintMessage(TEXT("ExoTreeTakeAllTest: tree subsystem or pawn is not available."), true, true);
		return;
	}
	TArray<FExoTreeMod> Mods;
	Trees->ExportMods(Mods);
	const FVector PawnLoc = LocalPawn->GetActorLocation();
	uint64 BestId = 0;
	float BestDist = TNumericLimits<float>::Max();
	for (const FExoTreeMod& Mod : Mods)
	{
		if (Mod.State != EExoTreeState::Felled || static_cast<int32>(Mod.LogsRemaining) < NeedLogs)
		{
			continue;
		}
		FExoTreeInfo Info;
		if (!Trees->GetTreeInfo(Mod.TreeId, Info) || !Info.bFelledSettled)
		{
			continue;
		}
		const float D = static_cast<float>(FVector::Dist2D(Info.RestLoc, PawnLoc));
		if (D < BestDist)
		{
			BestDist = D;
			BestId = Mod.TreeId;
		}
	}
	if (BestId == 0)
	{
		PrintMessage(FString::Printf(TEXT("ExoTreeTakeAllTest: no settled felled tree with >= %d logs remaining (fell a tree first, e.g. ExoFellNearest)."), NeedLogs), true, true);
		return;
	}
	FVector NearPoint = FVector::ZeroVector;
	float DistCm = 0.0f;
	if (!Trees->ComputeTrunkNearPoint(BestId, PawnLoc, NearPoint, DistCm))
	{
		PrintMessage(TEXT("ExoTreeTakeAllTest: could not compute the trunk point."), true, true);
		return;
	}
	FVector2D Away(PawnLoc.X - NearPoint.X, PawnLoc.Y - NearPoint.Y);
	if (!Away.Normalize())
	{
		Away = FVector2D(1.0, 0.0);
	}
	const FVector Stand(NearPoint.X + Away.X * 175.0, NearPoint.Y + Away.Y * 175.0, NearPoint.Z + 110.0);
	const FVector Eye = Stand + FVector(0.0, 0.0, 68.0);
	const FVector LookAt = NearPoint + FVector(0.0, 0.0, 18.0);
	const FRotator Face = (LookAt - Eye).Rotation();
	TeleportLocalPawnTo(Stand, &Face);
	TreeTakeAllId = BestId;
	TreeTakeAllPhase = 1;
	TreeTakeAllTime = FPlatformTime::Seconds();
	UE_LOG(LogExoWorld, Log, TEXT("ExoTreeTakeAllTest: tree #%016llx (logs remaining=%u), teleported to (%.0f, %.0f, %.0f) looking at (%.0f, %.0f, %.0f)."),
		static_cast<unsigned long long>(BestId), static_cast<uint32>(Mods.FindByPredicate([BestId](const FExoTreeMod& M) { return M.TreeId == BestId; })->LogsRemaining),
		Stand.X, Stand.Y, Stand.Z, LookAt.X, LookAt.Y, LookAt.Z);
}

void AExoPlayerController::TickTreeTakeAllTest()
{
	if (TreeTakeAllPhase <= 0)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	UExoInventoryComponent* Inv = GetInventory();
	if (!Trees || !Inv || !GetPawn())
	{
		TreeTakeAllPhase = 0;
		return;
	}
	auto FindLogs = [this, Trees]() -> int32
	{
		TArray<FExoTreeMod> Mods;
		Trees->ExportMods(Mods);
		for (const FExoTreeMod& M : Mods)
		{
			if (M.TreeId == TreeTakeAllId)
			{
				return static_cast<int32>(M.LogsRemaining);
			}
		}
		return -1;
	};

	if (TreeTakeAllPhase == 1)
	{
		if (Now - TreeTakeAllTime < 0.9)
		{
			return;
		}
		const FExoInteractionInfo Info = ExoInteraction::Compute(this);
		TreeTakeAllLogsBefore = static_cast<uint8>(FMath::Max(0, FindLogs()));
		TreeTakeAllWoodBefore = Inv->CountItem(FName(TEXT("wood_log")));
		TreeTakeAllSticksBefore = Inv->CountItem(FName(TEXT("stick")));
		TreeTakeAllPromptOk = Info.bValid && Info.Kind == EExoInteractKind::HarvestLog && Info.TargetId == TreeTakeAllId && !Info.Action.IsEmpty();
		UE_LOG(LogExoWorld, Log, TEXT("ExoTreeTakeAllTest: prompt valid=%d kind=%d key='%s' action='%s' target='%s' sub='%s' logs=%d/%d (expect HarvestLog; execute uses explicit bAll=true / Shift+F)."),
			Info.bValid ? 1 : 0, static_cast<int32>(Info.Kind), *Info.KeyLabel, *Info.Action, *Info.Target, *Info.SubTarget,
			TreeTakeAllLogsBefore, static_cast<int32>(TreeTakeAllLogsBefore));
		TreeTakeAllPhase = 2;
		TreeTakeAllTime = Now;
		return;
	}
	if (TreeTakeAllPhase == 2)
	{
		// Short pause so the HUD can be captured with the "Забрать всё" prompt before the single F press executes.
		if (Now - TreeTakeAllTime < 1.6)
		{
			return;
		}
		// Stage 5.6: explicit take-all (Shift+F) path; plain F would only take one log.
		const bool bExec = ExoInteraction::Execute(this, true);
		const int32 LogsAfter = FindLogs();
		const int32 DWood = Inv->CountItem(FName(TEXT("wood_log"))) - TreeTakeAllWoodBefore;
		const int32 DSticks = Inv->CountItem(FName(TEXT("stick"))) - TreeTakeAllSticksBefore;
		const int32 LogsTaken = FMath::Max(0, static_cast<int32>(TreeTakeAllLogsBefore) - LogsAfter);
		const bool bOk = TreeTakeAllPromptOk && bExec && LogsAfter == 0 && DWood == LogsTaken && DWood >= 1
			&& DSticks >= DWood && DSticks <= DWood * 2;
		UE_LOG(LogExoWorld, Log, TEXT("ExoTreeTakeAllTest: %s take-all one press: logs %d -> %d, wood_log +%d, stick +%d, execute=%d (promptOk=%d)."),
			bOk ? TEXT("PASS") : TEXT("FAIL"), static_cast<int32>(TreeTakeAllLogsBefore), LogsAfter, DWood, DSticks, bExec ? 1 : 0, TreeTakeAllPromptOk ? 1 : 0);

		// Next: stick pile left behind by the fully harvested trunk.
		TreeTakeAllPhase = 0;
		AExoStickPileActor* Pile = Trees->FindStickPile(TreeTakeAllId);
		if (Pile && !Pile->IsLooted())
		{
			const FVector PileLoc = Pile->GetActorLocation();
			const FVector Stand(PileLoc.X + 135.0, PileLoc.Y, PileLoc.Z + 100.0);
			const FRotator Face = ((PileLoc + FVector(0.0, 0.0, 15.0)) - (Stand + FVector(0.0, 0.0, 68.0))).Rotation();
			TeleportLocalPawnTo(Stand, &Face);
			TreeTakeAllPhase = 3;
			TreeTakeAllTime = Now;
		}
		return;
	}
	if (TreeTakeAllPhase == 3)
	{
		if (Now - TreeTakeAllTime < 0.9)
		{
			return;
		}
		const FExoInteractionInfo Info = ExoInteraction::Compute(this);
		const AExoStickPileActor* Pile = Cast<AExoStickPileActor>(Info.Actor.Get());
		const bool bPromptOk = Info.bValid && Info.Kind == EExoInteractKind::Pickup && Pile != nullptr && Pile->GetTreeId() == TreeTakeAllId;
		const int32 Before = Inv->CountItem(FName(TEXT("stick")));
		// Stage 5.6: explicit take-all (Shift+F) path for the stick pile; plain F takes one stick and keeps the pile.
		const bool bExec = bPromptOk ? ExoInteraction::Execute(this, true) : false;
		const int32 After = Inv->CountItem(FName(TEXT("stick")));
		const bool bOk = bPromptOk && bExec && (After - Before) >= 1 && !Trees->FindStickPile(TreeTakeAllId);
		UE_LOG(LogExoWorld, Log, TEXT("ExoTreeTakeAllTest: stick pile %s prompt action='%s' target='%s' sub='%s' execute=%d stick +%d."),
			bOk ? TEXT("PASS") : TEXT("FAIL"), *Info.Action, *Info.Target, *Info.SubTarget, bExec ? 1 : 0, After - Before);
		TreeTakeAllPhase = 0;
	}
}

// ============================================================================ Vegetation debug exec commands (Stage 2)

void AExoPlayerController::ExoWind(float DirectionDegrees, float Strength)
{
	if (!FMath::IsFinite(DirectionDegrees) || !FMath::IsFinite(Strength))
	{
		PrintMessage(TEXT("ExoWind: direction and strength must be finite numbers."), true, true);
		return;
	}
	UExoWindSubsystem* Wind = UExoWindSubsystem::Get(this);
	if (!Wind)
	{
		PrintMessage(TEXT("ExoWind: wind subsystem is not available."), true, true);
		return;
	}
	if (Strength < 0.0f)
	{
		Wind->ClearWindOverride();
		PrintMessage(TEXT("ExoWind: override cleared (natural wind restored)."), true, false);
		return;
	}
	const float Direction = FRotator::NormalizeAxis(DirectionDegrees);
	const float ClampedStrength = FMath::Clamp(Strength, 0.0f, 1.5f);
	Wind->SetWindOverride(Direction, ClampedStrength);
	PrintMessage(FString::Printf(TEXT("ExoWind: override dir %.0f deg, strength %.2f (0..1.5)."), Direction, ClampedStrength), true, false);
}

void AExoPlayerController::ExoVegDensity(float TreeScale, float ShrubScale, float GrassScale)
{
	if (!FMath::IsFinite(TreeScale) || !FMath::IsFinite(ShrubScale) || !FMath::IsFinite(GrassScale))
	{
		PrintMessage(TEXT("ExoVegDensity: scales must be finite numbers."), true, true);
		return;
	}
	UVegetationSubsystem* Veg = UVegetationSubsystem::Get(this);
	if (!Veg || !Veg->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoVegDensity: vegetation subsystem is not initialized."), true, true);
		return;
	}
	const float Tree = FMath::Clamp(TreeScale, 0.0f, 1.0f);
	const float Shrub = FMath::Clamp(ShrubScale, 0.0f, 1.0f);
	const float Grass = FMath::Clamp(GrassScale, 0.0f, 1.0f);
	Veg->SetDensityScales(Tree, Shrub, Grass);
	PrintMessage(FString::Printf(TEXT("ExoVegDensity: tree %.2f, shrub %.2f, grass %.2f."), Tree, Shrub, Grass), true, false);
}

void AExoPlayerController::ExoFellNearest(float FallYawDegrees)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoFellNearest: server only (run it on the host or in standalone)."), true, true);
		return;
	}
	if (!FMath::IsFinite(FallYawDegrees))
	{
		PrintMessage(TEXT("ExoFellNearest: fall yaw must be a finite number."), true, true);
		return;
	}
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	APawn* LocalPawn = GetPawn();
	if (!Trees || !Trees->IsWorldInitialized() || !LocalPawn)
	{
		PrintMessage(TEXT("ExoFellNearest: tree subsystem or local pawn is not ready."), true, true);
		return;
	}

	FVector ViewLocation = LocalPawn->GetActorLocation();
	FRotator ViewRotation = FRotator::ZeroRotator;
	GetPlayerViewPoint(ViewLocation, ViewRotation);

	constexpr float SearchRadiusCm = 4000.0f;
	FExoAxeTarget Nearest;
	if (!Trees->FindNearestTree(ViewLocation, SearchRadiusCm, Nearest) || !Nearest.bHit)
	{
		PrintMessage(TEXT("ExoFellNearest: no standing Black Alder within 40 m."), true, true);
		return;
	}

	// Default (-9999 sentinel): tip the tree away from the viewer; otherwise use the requested yaw.
	const bool bAutoYaw = FallYawDegrees < -9000.0f;
	const float FallYaw = bAutoYaw ? FRotator::NormalizeAxis(ViewRotation.Yaw + 180.0f) : FRotator::NormalizeAxis(FallYawDegrees);

	if (Trees->DebugFellTree(Nearest.Id, FallYaw))
	{
		PrintMessage(FString::Printf(TEXT("ExoFellNearest: felling Black Alder #%06x (%.1f m away) toward yaw %.0f deg."),
			static_cast<uint32>(Nearest.Id & 0xFFFFFFu), Nearest.DistanceCm * 0.01f, FallYaw), true, false);
	}
	else
	{
		PrintMessage(FString::Printf(TEXT("ExoFellNearest: Black Alder #%06x could not be felled (already falling/felled)."), static_cast<uint32>(Nearest.Id & 0xFFFFFFu)), true, true);
	}
}

void AExoPlayerController::ExoTrees()
{
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	if (!Trees || !Trees->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoTrees: tree subsystem is not initialized."), true, true);
		return;
	}
	const FExoTreeStats S = Trees->GetStats();
	UE_LOG(LogExoWorld, Log, TEXT("ExoTrees: seed=%u auth=%d chunks=%d pending=%d trees=%d standing=%d damaged=%d felled=%d hism=%d actors=%d falling=%d modified=%d wood=%d chunkMs(last/avg)=%.2f/%.2f tickMs=%.2f"),
		S.Seed, S.bAuthoritative ? 1 : 0, S.LoadedChunks, S.PendingChunks, S.TreesLoaded, S.StandingTrees, S.DamagedTrees, S.FelledTrees,
		S.HismInstances, S.ActiveActors, S.FallingActors, S.ModifiedRecords, S.WoodGrantedTotal, S.LastChunkGenMs, S.AvgChunkGenMs, S.LastStreamTickMs);
	PrintMessage(FString::Printf(TEXT("Trees: %d loaded (HISM %d) | chunks %d (+%d pending) | damaged %d felled %d actors %d | wood +%d"),
		S.TreesLoaded, S.HismInstances, S.LoadedChunks, S.PendingChunks, S.DamagedTrees, S.FelledTrees, S.ActiveActors, S.WoodGrantedTotal), true, false);
}

void AExoPlayerController::ExoVegInfo()
{
	UVegetationSubsystem* Veg = UVegetationSubsystem::Get(this);
	if (!Veg || !Veg->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoVegInfo: vegetation subsystem is not initialized."), true, true);
		return;
	}
	const FExoVegetationStats S = Veg->GetStats();
	PrintMessage(FString::Printf(TEXT("ExoVegInfo: seed=%u %s chunks=%d gen(last/avg)=%.1f/%.1f ms"), S.Seed, S.bAuthoritative ? TEXT("server") : TEXT("client"), S.LoadedChunks, S.LastVegGenMs, S.AvgVegGenMs), false, false);
	PrintMessage(FString::Printf(TEXT("  trees: generated=%d standing=%d damaged=%d felled=%d | shrubs: generated=%d present=%d removed=%d | grass: generated=%d visible=%d"), S.TreesGenerated, S.TreesStanding, S.TreesDamaged, S.TreesFelled, S.ShrubsGenerated, S.ShrubsPresent, S.ShrubsRemoved, S.GrassGenerated, S.GrassVisibleInstances), false, false);
	PrintMessage(FString::Printf(TEXT("  actors: treeActors=%d falling=%d pendingFell=%d | modified=%d | HISM comps=%d visual instances=%d"), S.ActiveTreeActors, S.ActiveFallingActors, S.PendingFellEvents, S.ModifiedPlants, S.HismComponents, S.VisualInstances), false, false);
	PrintMessage(FString::Printf(TEXT("  density: tree=%.2f shrub=%.2f grass=%.2f | wind: dir=%.0f deg strength=%.2f"), S.TreeDensityScale, S.ShrubDensityScale, S.GrassDensityScale, S.WindDirectionDegrees, S.WindStrength), false, false);
	ShowToast(FString::Printf(TEXT("Veg: trees %d standing / %d damaged / %d felled | shrubs %d | grass %d | actors %d | modified %d"),
		S.TreesStanding, S.TreesDamaged, S.TreesFelled, S.ShrubsPresent, S.GrassVisibleInstances, S.ActiveTreeActors, S.ModifiedPlants), GToastDefaultDuration);
}

void AExoPlayerController::ExoAxeTest()
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoAxeTest: server only (run it on the host or in standalone)."), true, true);
		return;
	}
	UWorld* World = GetWorld();
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	if (!World || !Trees || !Trees->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoAxeTest: tree subsystem is not ready."), true, true);
		return;
	}
	if (bAxeTestActive)
	{
		bAxeTestActive = false;
		AxeTestTreeId = 0;
		PrintMessage(TEXT("ExoAxeTest: cancelled."), true, false);
		return;
	}
	bAxeTestActive = true;
	AxeTestTreeId = 0;
	AxeTestHits = 0;
	AxeTestStartTime = World->GetTimeSeconds();
	AxeTestDeadline = AxeTestStartTime + 30.0;
	AxeTestNextHitTime = AxeTestStartTime + 0.5;
	PrintMessage(TEXT("ExoAxeTest: searching for the nearest Black Alder within 150 m (waiting for chunks if needed)..."), true, false);
}

void AExoPlayerController::TickAxeTest()
{
	if (!bAxeTestActive)
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(this);
	APawn* LocalPawn = GetPawn();
	auto Fail = [this](const FString& Reason)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoAxeTest: FAIL %s"), *Reason);
		PrintMessage(FString::Printf(TEXT("ExoAxeTest: FAIL - %s"), *Reason), true, true);
		bAxeTestActive = false;
		AxeTestTreeId = 0;
	};
	if (!World || !Trees || !Trees->IsWorldInitialized() || !LocalPawn)
	{
		Fail(TEXT("world, pawn or tree subsystem became unavailable"));
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (Now > AxeTestDeadline)
	{
		Fail(FString::Printf(TEXT("timeout after %d hit(s) (tree id #%06x)"), AxeTestHits, static_cast<uint32>(AxeTestTreeId & 0xFFFFFFu)));
		return;
	}

	FVector ViewLocation = LocalPawn->GetActorLocation();
	FRotator ViewRotation = FRotator::ZeroRotator;
	GetPlayerViewPoint(ViewLocation, ViewRotation);

	// ---- 1) Pick the nearest standing tree, teleport in front of it and start hammering.
	if (AxeTestTreeId == 0)
	{
		FExoAxeTarget Nearest;
		if (!Trees->FindNearestTree(ViewLocation, 15000.0f, Nearest) || !Nearest.bHit)
		{
			return; // chunks still streaming in: keep polling until the deadline
		}
		FExoTreeInfo Info;
		if (!Trees->GetTreeInfo(Nearest.Id, Info) || Info.State == EExoTreeState::Felled || Info.State == EExoTreeState::Falling)
		{
			return;
		}
		// Stand 170 cm from the trunk surface on the side the viewer is currently on, facing the tree.
		FVector Side = ViewLocation - Info.BasePositionCm;
		Side.Z = 0.0;
		if (!Side.Normalize())
		{
			Side = FRotator(0.0f, ViewRotation.Yaw, 0.0f).Vector();
		}
		const FVector Stand = Info.BasePositionCm + Side * (Info.TrunkRadiusCm + 170.0f) + FVector(0.0, 0.0, 135.0);
		const FVector ToTree = FVector(Info.BasePositionCm.X - Stand.X, Info.BasePositionCm.Y - Stand.Y, 0.0).GetSafeNormal();
		const FRotator FaceRotation(0.0f, ToTree.Rotation().Yaw, 0.0f);
		TeleportLocalPawnTo(Stand, &FaceRotation);

		AxeTestTreeId = Nearest.Id;
		AxeTestNextHitTime = Now + 0.55;
		UE_LOG(LogExoWorld, Log, TEXT("ExoAxeTest: target %s #%06x hp %.0f/%.0f height %.0f cm, trunk radius %.0f cm, standing %.0f cm in front of it."),
			*FExoTreeRegistry::Get(Info.Variant).AssetName, static_cast<uint32>(Info.Id & 0xFFFFFFu), Info.Health, Info.MaxHealth, Info.HeightCm, Info.TrunkRadiusCm, Info.TrunkRadiusCm + 170.0f);
		return;
	}

	// ---- 2) Track the chosen tree.
	FExoTreeInfo Info;
	if (!Trees->GetTreeInfo(AxeTestTreeId, Info))
	{
		Fail(TEXT("target tree unloaded before it fell"));
		return;
	}
	if (Info.State == EExoTreeState::Felled && Info.bFelledSettled)
	{
		const FExoTreeStats S = Trees->GetStats();
		UE_LOG(LogExoWorld, Log, TEXT("ExoAxeTest: PASS Black Alder %s #%06x felled after %d hit(s) in %.2f s; rest=(%.1f, %.1f, %.1f) fallYaw %.1f; wood_log granted total %d (last yield %d)."),
			*FExoTreeRegistry::Get(Info.Variant).AssetName, static_cast<uint32>(Info.Id & 0xFFFFFFu), AxeTestHits, static_cast<float>(Now - AxeTestStartTime),
			Info.RestLoc.X, Info.RestLoc.Y, Info.RestLoc.Z, Info.FallYaw, S.WoodGrantedTotal, S.LastWoodYield);
		PrintMessage(FString::Printf(TEXT("ExoAxeTest: PASS - Black Alder felled & settled after %d axe hit(s) in %.1f s (wood_log +%d)."), AxeTestHits, static_cast<float>(Now - AxeTestStartTime), S.LastWoodYield), true, false);
		bAxeTestActive = false;
		AxeTestTreeId = 0;
		return;
	}
	if (Info.State == EExoTreeState::Felled || Trees->IsActorFalling(AxeTestTreeId))
	{
		return; // waiting for the fall animation to settle
	}
	if (Now < AxeTestNextHitTime)
	{
		return;
	}

	// ---- 3) Send one real axe hit request through the normal controller entry point.
	FVector ToTree = Info.BasePositionCm - LocalPawn->GetActorLocation();
	ToTree.Z = 0.0;
	if (!ToTree.Normalize())
	{
		ToTree = FRotator(0.0f, ViewRotation.Yaw, 0.0f).Vector();
	}
	float MinZ = 20.0f, MaxZ = 170.0f;
	FExoTreeRegistry::ChopBand(Info.Variant, Info.Scale, MinZ, MaxZ);
	const float HitZ = FMath::Clamp(105.0f, MinZ, MaxZ);
	const float R = FExoTreeRegistry::TrunkRadiusAtZ(Info.Variant, Info.Scale, HitZ);
	const FVector HitPoint = Info.BasePositionCm - ToTree * FMath::Max(R * 0.85f, 6.0f) + FVector(0.0, 0.0, HitZ);
	++AxeTestHits;
	const uint8 Seed = static_cast<uint8>(((AxeTestHits * 37 + 11) & 0xFF) | 1);
	const FVector Eye = LocalPawn->GetActorLocation() + FVector(0.0, 0.0, 60.0);
	UE_LOG(LogExoWorld, Log, TEXT("ExoAxeTest: hit %d -> #%06x hp %.0f, hit=(%.0f, %.0f, %.0f), eye=(%.0f, %.0f, %.0f), dist %.0f cm."),
		AxeTestHits, static_cast<uint32>(AxeTestTreeId & 0xFFFFFFu), Info.Health, HitPoint.X, HitPoint.Y, HitPoint.Z, Eye.X, Eye.Y, Eye.Z, FVector::Dist(Eye, HitPoint));
	RequestAxeHit(AxeTestTreeId, EVegTargetKind::Tree, HitPoint, ToTree, 25.0f, Seed);
	AxeTestNextHitTime = Now + 0.70; // swing 0.52 s + cooldown 0.12 s + margin
}

// ============================================================================ Water debug exec commands (Stage 3)

bool AExoPlayerController::ResolveAimPointCm(float MaxTraceCm, float ForwardFallbackCm, bool bAllowForwardFallback, FVector& OutAimCm) const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	FVector ViewLocation = FVector::ZeroVector;
	FVector Direction = FVector::ForwardVector;
	if (const AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		ViewLocation = ExoChar->GetCameraLocation();
		Direction = ExoChar->GetCameraForward();
	}
	else
	{
		FRotator ViewRotation = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLocation, ViewRotation);
		Direction = ViewRotation.Vector();
	}

	FHitResult Hit;
	FCollisionQueryParams Params(FName(TEXT("ExoWaterDebugAim")), false);
	if (World->LineTraceSingleByObjectType(Hit, ViewLocation, ViewLocation + Direction * MaxTraceCm, FCollisionObjectQueryParams(ECC_WorldStatic), Params))
	{
		OutAimCm = Hit.ImpactPoint;
		return true;
	}
	if (bAllowForwardFallback)
	{
		OutAimCm = ViewLocation + Direction * ForwardFallbackCm;
		return true;
	}
	return false;
}

bool AExoPlayerController::ResolveRaiseAimPointCm(FVector& OutAimCm) const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	FVector ViewLocation = FVector::ZeroVector;
	FVector Direction = FVector::ForwardVector;
	if (const AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(GetPawn()))
	{
		ViewLocation = ExoChar->GetCameraLocation();
		Direction = ExoChar->GetCameraForward();
	}
	else
	{
		FRotator ViewRotation = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLocation, ViewRotation);
		Direction = ViewRotation.Vector();
	}

	// Building aim: ~6 m camera trace. Without a hit, build 3 m ahead of the camera lowered by 80 cm
	// so the mound still starts near the ground instead of floating at eye level.
	constexpr float RaiseTraceCm = 600.0f;
	FHitResult Hit;
	FCollisionQueryParams Params(FName(TEXT("ExoRaiseAim")), false);
	if (World->LineTraceSingleByObjectType(Hit, ViewLocation, ViewLocation + Direction * RaiseTraceCm, FCollisionObjectQueryParams(ECC_WorldStatic), Params))
	{
		OutAimCm = Hit.ImpactPoint;
		return true;
	}
	OutAimCm = ViewLocation + Direction * 300.0f - FVector(0.0, 0.0, 80.0);
	return true;
}

int32 AExoPlayerController::PlaceSoilFillSpheres(const FVector& BaseCm, float RadiusCm, int32 Stacks, float HeightStepCm)
{
	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager || !HasAuthority())
	{
		return 0;
	}
	int32 Placed = 0;
	for (int32 StackIndex = 0; StackIndex < Stacks; ++StackIndex)
	{
		FExoDigOp Op;
		Op.Center = FVector_NetQuantize(BaseCm + FVector(0.0, 0.0, static_cast<double>(HeightStepCm) * static_cast<double>(StackIndex)));
		Op.Axis = FVector_NetQuantizeNormal(FVector(0.0, 0.0, 1.0));
		Op.RadiusCm = RadiusCm;
		Op.LengthCm = 0.0f;
		Op.Profile = static_cast<uint8>(EExoDigProfile::FillSphere);
		Op.Seed = static_cast<uint8>(FMath::RandRange(0, 255));
		Op.Sequence = 0;
		Op.bCollapse = false;
		Manager->AuthoritativeApplyFill(Op);
		++Placed;
	}
	return Placed;
}

int32 AExoPlayerController::PlaceSphereDigs(const FVector& BaseCm, float RadiusCm, int32 Stacks, float HeightStepCm)
{
	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager || !HasAuthority())
	{
		return 0;
	}
	int32 Placed = 0;
	for (int32 StackIndex = 0; StackIndex < Stacks; ++StackIndex)
	{
		FExoDigOp Op;
		Op.Center = FVector_NetQuantize(BaseCm + FVector(0.0, 0.0, static_cast<double>(HeightStepCm) * static_cast<double>(StackIndex)));
		Op.Axis = FVector_NetQuantizeNormal(FVector(0.0, 0.0, -1.0));
		Op.RadiusCm = RadiusCm;
		Op.LengthCm = 0.0f;
		Op.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
		Op.Seed = static_cast<uint8>(FMath::RandRange(0, 255));
		Op.Sequence = 0;
		Op.bCollapse = false;
		// Requester == nullptr: explicit host debug dig, not limited to the player tool envelope.
		Manager->AuthoritativeApplyDig(Op, nullptr);
		++Placed;
	}
	return Placed;
}

void AExoPlayerController::ExoWaterInfo()
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterInfo: water subsystem is not initialized."), true, true);
		return;
	}
	const FExoWaterStats S = Water->GetStats();
	const FExoWaterMassLedger M = S.Mass;
	AExoWorldManager* Manager = GetWorldManager();
	PrintMessage(FString::Printf(TEXT("ExoWaterInfo: seed=%u %s regions=%d activeCells=%d waterCells=%d barriers=%d waterfalls=%d pending=%d sim(last/avg)=%.2f/%.2f ms steps=%d ticks=%llu"),
		S.Seed, S.bAuthoritative ? TEXT("server") : TEXT("client"), S.ActiveRegions, S.ActiveCells, S.WaterCells, S.BarrierCells, S.Waterfalls, S.PendingEvents,
		S.LastSimMs, S.AvgSimMs, S.SimStepsLastTick, static_cast<unsigned long long>(S.TickCount)), false, false);
	PrintMessage(FString::Printf(TEXT("  mass: current=%.2f m3 initial=%.2f inflow=%.3f outflow=%.3f boundary=%.3f/%.3f debug=%.3f/%.3f error=%.4f m3 (%.1f cm3)"),
		M.CurrentVolumeCm3 / 1.0e6, M.InitialVolumeCm3 / 1.0e6, M.InflowCm3 / 1.0e6, M.OutflowCm3 / 1.0e6,
		M.BoundaryInflowCm3 / 1.0e6, M.BoundaryOutflowCm3 / 1.0e6, M.DebugInjectedCm3 / 1.0e6, M.DebugRemovedCm3 / 1.0e6, M.ErrorCm3 / 1.0e6, M.ErrorCm3), false, false);
	PrintMessage(FString::Printf(TEXT("  journal(host): events=%d latestSeq=%u dirtyChunks=%d savedWaterChunks=%d"),
		Manager ? Manager->GetWaterLogCount() : 0, Manager ? Manager->GetServerWaterSequence() : 0u, Manager ? Manager->GetDirtyWaterKeyCount() : 0, S.SavedChunkDeltas), false, false);
	ShowToast(FString::Printf(TEXT("Water: %d cells (%d active, %d regions) | %d barriers | mass %.1f m3 | err %.4f m3 | sim %.2f ms"),
		S.WaterCells, S.ActiveCells, S.ActiveRegions, S.BarrierCells, M.CurrentVolumeCm3 / 1.0e6, M.ErrorCm3 / 1.0e6, S.LastSimMs), GToastDefaultDuration);
}

void AExoPlayerController::ExoWaterFill()
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterFill: server/standalone only (run it on the host)."), true, true);
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterFill: water subsystem is not initialized."), true, true);
		return;
	}
	FVector Aim = FVector::ZeroVector;
	if (!ResolveAimPointCm(30000.0f, 400.0f, true, Aim))
	{
		PrintMessage(TEXT("ExoWaterFill: could not resolve an aim point."), true, true);
		return;
	}
	constexpr float RadiusCm = 250.0f;
	constexpr float VolumeCm3 = 2000000.0f;
	const float Added = Water->InjectWater(Aim, RadiusCm, VolumeCm3);
	PrintMessage(FString::Printf(TEXT("ExoWaterFill: injected %.0f cm3 (requested %.0f) in r=%.0f cm at (%.0f, %.0f, %.0f)."),
		Added, VolumeCm3, RadiusCm, Aim.X, Aim.Y, Aim.Z), true, false);
}

void AExoPlayerController::ExoWaterDrain()
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterDrain: server/standalone only (run it on the host)."), true, true);
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterDrain: water subsystem is not initialized."), true, true);
		return;
	}
	FVector Aim = FVector::ZeroVector;
	if (!ResolveAimPointCm(30000.0f, 400.0f, true, Aim))
	{
		PrintMessage(TEXT("ExoWaterDrain: could not resolve an aim point."), true, true);
		return;
	}
	constexpr float RadiusCm = 250.0f;
	const float Removed = Water->DrainWater(Aim, RadiusCm);
	PrintMessage(FString::Printf(TEXT("ExoWaterDrain: removed %.0f cm3 in r=%.0f cm at (%.0f, %.0f, %.0f)."),
		Removed, RadiusCm, Aim.X, Aim.Y, Aim.Z), true, false);
}

void AExoPlayerController::ExoWaterDam(float Radius)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterDam: server/standalone only (run it on the host)."), true, true);
		return;
	}
	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager || !Manager->IsWorldReady())
	{
		PrintMessage(TEXT("ExoWaterDam: world manager is not ready yet."), true, true);
		return;
	}
	if (!FMath::IsFinite(Radius))
	{
		PrintMessage(TEXT("ExoWaterDam: radius must be a finite number."), true, true);
		return;
	}
	const float ClampedRadius = FMath::Clamp(Radius, 80.0f, 400.0f);
	FVector Aim = FVector::ZeroVector;
	if (!ResolveRaiseAimPointCm(Aim))
	{
		PrintMessage(TEXT("ExoWaterDam: could not resolve an aim point."), true, true);
		return;
	}
	// Real soil embankment: 3 stacked FillSphere ops (55 cm steps -> ~1.1 m of extra crest height)
	// that grow solid Soil voxels out of the terrain. The water subsystem re-reads solidity for the
	// affected cells via OnTerrainEditedAuthoritative, so the stream is blocked by real ground.
	constexpr int32 DamStacks = 3;
	constexpr float DamHeightStepCm = 55.0f;
	const int32 Placed = PlaceSoilFillSpheres(Aim, ClampedRadius, DamStacks, DamHeightStepCm);
	PrintMessage(FString::Printf(TEXT("ExoWaterDam: placed soil dam (%d spheres, r=%.0f, step=%.0f) at (%.0f, %.0f, %.0f)."),
		Placed, ClampedRadius, DamHeightStepCm, Aim.X, Aim.Y, Aim.Z), true, Placed == 0);
}

void AExoPlayerController::ExoWaterUndam(float Radius)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterUndam: server/standalone only (run it on the host)."), true, true);
		return;
	}
	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager || !Manager->IsWorldReady())
	{
		PrintMessage(TEXT("ExoWaterUndam: world manager is not ready yet."), true, true);
		return;
	}
	if (!FMath::IsFinite(Radius))
	{
		PrintMessage(TEXT("ExoWaterUndam: radius must be a finite number."), true, true);
		return;
	}
	const float ClampedRadius = FMath::Clamp(Radius, 50.0f, 400.0f);
	FVector Aim = FVector::ZeroVector;
	if (!ResolveAimPointCm(30000.0f, 400.0f, true, Aim))
	{
		PrintMessage(TEXT("ExoWaterUndam: could not resolve an aim point."), true, true);
		return;
	}
	// Normal subtractive sphere digs matching the dam stack (3 spheres, 55 cm steps) so the whole
	// embankment is removed and the water can flow again.
	constexpr int32 DamStacks = 3;
	constexpr float DamHeightStepCm = 55.0f;
	const int32 Placed = PlaceSphereDigs(Aim, ClampedRadius, DamStacks, DamHeightStepCm);
	PrintMessage(FString::Printf(TEXT("ExoWaterUndam: placed %d sphere dig(s) (r=%.0f, step=%.0f) at (%.0f, %.0f, %.0f) to remove the soil dam."),
		Placed, ClampedRadius, DamHeightStepCm, Aim.X, Aim.Y, Aim.Z), true, Placed == 0);
}

void AExoPlayerController::ExoWaterBarrier(float Radius)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterBarrier: server/standalone only (run it on the host)."), true, true);
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterBarrier: water subsystem is not initialized."), true, true);
		return;
	}
	if (!FMath::IsFinite(Radius))
	{
		PrintMessage(TEXT("ExoWaterBarrier: radius must be a finite number."), true, true);
		return;
	}
	Radius = FMath::Clamp(Radius, 50.0f, 800.0f);
	FVector Aim = FVector::ZeroVector;
	if (!ResolveAimPointCm(30000.0f, 400.0f, true, Aim))
	{
		PrintMessage(TEXT("ExoWaterBarrier: could not resolve an aim point."), true, true);
		return;
	}
	const int32 Changed = Water->AddBarrier(Aim, Radius, 0);
	PrintMessage(FString::Printf(TEXT("ExoWaterBarrier: %d pure water-barrier cell(s) added (r=%.0f cm, no terrain) around (%.0f, %.0f, %.0f)."),
		Changed, Radius, Aim.X, Aim.Y, Aim.Z), true, Changed == 0);
}

void AExoPlayerController::ExoWaterUnbarrier(float Radius)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterUnbarrier: server/standalone only (run it on the host)."), true, true);
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterUnbarrier: water subsystem is not initialized."), true, true);
		return;
	}
	if (!FMath::IsFinite(Radius))
	{
		PrintMessage(TEXT("ExoWaterUnbarrier: radius must be a finite number."), true, true);
		return;
	}
	Radius = FMath::Clamp(Radius, 50.0f, 800.0f);
	FVector Aim = FVector::ZeroVector;
	if (!ResolveAimPointCm(30000.0f, 400.0f, true, Aim))
	{
		PrintMessage(TEXT("ExoWaterUnbarrier: could not resolve an aim point."), true, true);
		return;
	}
	const int32 Changed = Water->RemoveBarrier(Aim, Radius);
	PrintMessage(FString::Printf(TEXT("ExoWaterUnbarrier: %d pure water-barrier cell(s) removed (r=%.0f cm) around (%.0f, %.0f, %.0f)."),
		Changed, Radius, Aim.X, Aim.Y, Aim.Z), true, false);
}

void AExoPlayerController::ExoWaterGravity(int32 Enabled)
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterGravity: water subsystem is not initialized."), true, true);
		return;
	}
	const bool bEnabled = Enabled != 0;
	Water->SetGravityEnabled(bEnabled);
	PrintMessage(FString::Printf(TEXT("ExoWaterGravity: gravity %s (local simulation setting)."), bEnabled ? TEXT("ON") : TEXT("OFF")), true, false);
}

void AExoPlayerController::ExoWaterSpeed(float Scale)
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterSpeed: water subsystem is not initialized."), true, true);
		return;
	}
	if (!FMath::IsFinite(Scale))
	{
		PrintMessage(TEXT("ExoWaterSpeed: scale must be a finite number."), true, true);
		return;
	}
	const float Clamped = FMath::Clamp(Scale, 0.05f, 8.0f);
	Water->SetSpeedScale(Clamped);
	PrintMessage(FString::Printf(TEXT("ExoWaterSpeed: simulation speed scale %.2f (clamped 0.05..8.0; local simulation setting)."), Clamped), true, false);
}

void AExoPlayerController::ExoWaterMass()
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterMass: water subsystem is not initialized."), true, true);
		return;
	}
	const FExoWaterMassLedger M = Water->GetMassLedger();
	const bool bConserved = Water->IsMassConserved(100.0);
	PrintMessage(FString::Printf(TEXT("ExoWaterMass: current=%.4f m3 initial=%.4f inflow=%.4f outflow=%.4f boundaryIn=%.4f boundaryOut=%.4f debugIn=%.4f debugOut=%.4f | error=%.4f m3 (%.1f cm3) -> %s"),
		M.CurrentVolumeCm3 / 1.0e6, M.InitialVolumeCm3 / 1.0e6, M.InflowCm3 / 1.0e6, M.OutflowCm3 / 1.0e6,
		M.BoundaryInflowCm3 / 1.0e6, M.BoundaryOutflowCm3 / 1.0e6, M.DebugInjectedCm3 / 1.0e6, M.DebugRemovedCm3 / 1.0e6,
		M.ErrorCm3 / 1.0e6, M.ErrorCm3, bConserved ? TEXT("CONSERVED") : TEXT("DRIFT")), true, !bConserved);
}

void AExoPlayerController::ExoWaterForce()
{
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterForce: water subsystem is not initialized."), true, true);
		return;
	}
	Water->ForceSimulateSteps(20);
	const FExoWaterStats S = Water->GetStats();
	PrintMessage(FString::Printf(TEXT("ExoWaterForce: ran 20 step(s); last sim %.2f ms, steps/tick %d, pending events %d."),
		S.LastSimMs, S.SimStepsLastTick, S.PendingEvents), true, false);
}

void AExoPlayerController::ExoWaterProbe(float DensityKgM3)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterProbe: server/standalone only (run it on the host)."), true, true);
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoWaterProbe: water subsystem is not initialized."), true, true);
		return;
	}
	AExoWorldManager* Manager = GetWorldManager();
	AExoDebrisField* Debris = Manager ? Manager->GetDebrisField() : nullptr;
	if (!Debris)
	{
		PrintMessage(TEXT("ExoWaterProbe: debris field is not available."), true, true);
		return;
	}
	FVector Aim = FVector::ZeroVector;
	if (!ResolveAimPointCm(30000.0f, 350.0f, true, Aim))
	{
		PrintMessage(TEXT("ExoWaterProbe: could not resolve an aim point."), true, true);
		return;
	}
	// AExoDebrisField::SpawnWaterProbe takes density in kg/m^3 (water ~ 1000); 0.05..20 would be a
	// relative density, so clamp to a physically sensible absolute range instead.
	const float ClampedDensity = FMath::IsFinite(DensityKgM3) ? FMath::Clamp(DensityKgM3, 1.0f, 30000.0f) : 1000.0f;
	constexpr float ProbeSizeCm = 40.0f;
	if (TrySpawnWaterProbe(Debris, Aim, ClampedDensity, ProbeSizeCm))
	{
		PrintMessage(FString::Printf(TEXT("ExoWaterProbe: spawned probe at (%.0f, %.0f, %.0f), density %.0f kg/m3, size %.0f cm."),
			Aim.X, Aim.Y, Aim.Z, ClampedDensity, ProbeSizeCm), true, false);
	}
	else
	{
		PrintMessage(TEXT("ExoWaterProbe: AExoDebrisField::SpawnWaterProbe is not available in this build (probe skipped)."), true, true);
	}
}

void AExoPlayerController::ExoWaterTest()
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoWaterTest: server/standalone only (run it on the host)."), true, true);
		return;
	}
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	AExoWorldManager* Manager = GetWorldManager();
	if (!Water || !Water->IsWorldInitialized() || !Manager || !Manager->IsWorldReady())
	{
		PrintMessage(TEXT("ExoWaterTest: water subsystem or world manager is not ready yet."), true, true);
		return;
	}
	const FExoWaterStats S = Water->GetStats();
	const FExoWaterMassLedger M = S.Mass;
	const bool bConserved = Water->IsMassConserved(100.0);
	UE_LOG(LogExoWorld, Log, TEXT("ExoWaterTest: DIAGNOSTIC seed=%u authoritative=%d regions=%d activeCells=%d waterCells=%d barriers=%d waterfalls=%d pending=%d sim=%.2f/%.2f ms massCurrent=%.2f m3 massError=%.4f m3 conserved=%d savedChunks=%d journal=%d/%u dirtyChunks=%d"),
		S.Seed, S.bAuthoritative ? 1 : 0, S.ActiveRegions, S.ActiveCells, S.WaterCells, S.BarrierCells, S.Waterfalls, S.PendingEvents,
		S.LastSimMs, S.AvgSimMs, M.CurrentVolumeCm3 / 1.0e6, M.ErrorCm3 / 1.0e6, bConserved ? 1 : 0,
		S.SavedChunkDeltas, Manager->GetWaterLogCount(), Manager->GetServerWaterSequence(), Manager->GetDirtyWaterKeyCount());
	UE_LOG(LogExoWorld, Log, TEXT("ExoWaterTest: scripted QA sequence (host): 1) ExoWaterLake / ExoWaterRiver / ExoWaterWaterfall to reach baseline water; 2) ExoWaterDam 220 (real soil embankment: 3 fill spheres) at a stream bank, wait for upstream backup / ExoWaterInfo; 3) ExoWaterUndam 260 (sphere digs remove the soil dam) and check flow restores; 4) ExoWaterBarrier 200 / ExoWaterUnbarrier 250 for the old pure water-barrier comparison; 5) ExoWaterFill then ExoWaterForce; 6) ExoWaterMass (error within 100 cm3); 7) ExoWaterGravity 0/1 and ExoWaterSpeed 2; 8) ExoWaterDrain then ExoWaterForce; 9) ExoSave and verify c_*.exod / w_*.exow files; 10) late-join a client and check WaterNet SYNCED + matching ExoWaterInfo counts. The automated headless scenario belongs to the self-test/integrator."));
	PrintMessage(FString::Printf(TEXT("ExoWaterTest: diagnostic logged (%d cells, %d active, %d regions, %d barriers, mass err %.4f m3, conserved=%d)."),
		S.WaterCells, S.ActiveCells, S.ActiveRegions, S.BarrierCells, M.ErrorCm3 / 1.0e6, bConserved ? 1 : 0), true, !bConserved);
}

void AExoPlayerController::ExoWaterLake()
{
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Subsystem = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	AExoWorldManager* Manager = GetWorldManager();
	APawn* LocalPawn = GetPawn();
	if (!Subsystem || !Subsystem->IsWorldInitialized() || !Manager)
	{
		PrintMessage(TEXT("ExoWaterLake: world is not initialized yet."), true, true);
		return;
	}
	if (!LocalPawn)
	{
		PrintMessage(TEXT("ExoWaterLake: no local pawn to teleport."), true, true);
		return;
	}

	const uint32 Seed = Manager->GetWorldSeed();
	const FVector PlayerLoc = LocalPawn->GetActorLocation();
	auto CollectLakesInRadius = [Seed, &PlayerLoc](float HalfExtentCm, TArray<ExoHydrology::FDebugLake>& OutLakes)
	{
		const FBox2D Box(FVector2D(PlayerLoc.X - HalfExtentCm, PlayerLoc.Y - HalfExtentCm), FVector2D(PlayerLoc.X + HalfExtentCm, PlayerLoc.Y + HalfExtentCm));
		ExoHydrology::CollectLakesInBox(Seed, Box, OutLakes);
	};

	TArray<ExoHydrology::FDebugLake> Lakes;
	CollectLakesInRadius(25600.0f, Lakes); // 256 m
	if (Lakes.Num() == 0)
	{
		CollectLakesInRadius(76800.0f, Lakes); // 768 m fallback
	}
	if (Lakes.Num() == 0)
	{
		PrintMessage(TEXT("ExoWaterLake: no baseline lake within 768 m."), true, true);
		return;
	}

	const FVector2D PlayerXY(PlayerLoc.X, PlayerLoc.Y);
	const ExoHydrology::FDebugLake* Best = nullptr;
	double BestDistSq = TNumericLimits<double>::Max();
	for (const ExoHydrology::FDebugLake& Lake : Lakes)
	{
		const double DeltaX = Lake.CenterCm.X - PlayerXY.X;
		const double DeltaY = Lake.CenterCm.Y - PlayerXY.Y;
		const double DistSq = DeltaX * DeltaX + DeltaY * DeltaY;
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = &Lake;
		}
	}
	if (!Best)
	{
		PrintMessage(TEXT("ExoWaterLake: no usable lake sample."), true, true);
		return;
	}

	// Stand on the shore nearest to the player (center + outward dir * (radius * 1.15 + 150)) so the
	// lake is in front of the camera; clamp the height to the water surface for deep basins.
	const FVector2D Center = Best->CenterCm;
	FVector2D ShoreDir = (PlayerXY - Center).GetSafeNormal();
	if (ShoreDir.IsNearlyZero())
	{
		ShoreDir = FVector2D(1.0, 0.0);
	}
	const double ShoreDist = FMath::Max(static_cast<double>(Best->RadiusCm) * 1.15 + 150.0, 300.0);
	const FVector2D StandXY = Center + ShoreDir * ShoreDist;
	const float X = static_cast<float>(StandXY.X);
	const float Y = static_cast<float>(StandXY.Y);
	const float GroundZ = Subsystem->GetTerrainHeightCm(X, Y);
	const float StandZ = FMath::Max(GroundZ, Best->SurfaceZcm) + 140.0f;
	const FVector Target(X, Y, StandZ);
	const FVector ToCenter(Center.X - X, Center.Y - Y, 0.0);
	const FRotator Face(0.0f, ToCenter.Rotation().Yaw, 0.0f);
	TeleportLocalPawnTo(Target, &Face);

	PrintMessage(FString::Printf(TEXT("ExoWaterLake: lake r=%.0f m at (%.0f, %.0f), surface %.1f m; teleported to shore (%.0f, %.0f, %.0f), %.0f m from the lake."),
		Best->RadiusCm * 0.01f, Center.X, Center.Y, Best->SurfaceZcm * 0.01f, X, Y, StandZ, FMath::Sqrt(BestDistSq) * 0.01f), true, false);
}

void AExoPlayerController::ExoWaterRiver()
{
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Subsystem = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	AExoWorldManager* Manager = GetWorldManager();
	APawn* LocalPawn = GetPawn();
	if (!Subsystem || !Subsystem->IsWorldInitialized() || !Manager)
	{
		PrintMessage(TEXT("ExoWaterRiver: world is not initialized yet."), true, true);
		return;
	}
	if (!LocalPawn)
	{
		PrintMessage(TEXT("ExoWaterRiver: no local pawn to teleport."), true, true);
		return;
	}

	const uint32 Seed = Manager->GetWorldSeed();
	const FVector PlayerLoc = LocalPawn->GetActorLocation();
	constexpr float SearchRadiusCm = 20000.0f; // 200 m
	constexpr float SampleStepCm = 600.0f;
	const int32 HalfSteps = FMath::CeilToInt(SearchRadiusCm / SampleStepCm);
	const double RadiusSq = static_cast<double>(SearchRadiusCm) * SearchRadiusCm;

	bool bFound = false;
	double BestDistSq = TNumericLimits<double>::Max();
	FVector BestPos = FVector::ZeroVector;
	FExoHydroSample BestSample;
	for (int32 StepY = -HalfSteps; StepY <= HalfSteps; ++StepY)
	{
		for (int32 StepX = -HalfSteps; StepX <= HalfSteps; ++StepX)
		{
			const double X = PlayerLoc.X + static_cast<double>(StepX) * SampleStepCm;
			const double Y = PlayerLoc.Y + static_cast<double>(StepY) * SampleStepCm;
			const double DistSq = FMath::Square(X - PlayerLoc.X) + FMath::Square(Y - PlayerLoc.Y);
			if (DistSq > RadiusSq || DistSq >= BestDistSq)
			{
				continue;
			}
			const FExoHydroSample Sample = ExoHydrology::SampleColumn(Seed, static_cast<float>(X), static_cast<float>(Y));
			if ((Sample.Type == EExoWaterBody::River || Sample.Type == EExoWaterBody::Stream) && Sample.DepthCm > 10.0f)
			{
				BestDistSq = DistSq;
				BestPos = FVector(X, Y, 0.0);
				BestSample = Sample;
				bFound = true;
			}
		}
	}
	if (!bFound)
	{
		PrintMessage(TEXT("ExoWaterRiver: no baseline river or stream within 200 m."), true, true);
		return;
	}

	const float GroundZ = Subsystem->GetTerrainHeightCm(static_cast<float>(BestPos.X), static_cast<float>(BestPos.Y));
	const float StandZ = FMath::Max(GroundZ, BestSample.SurfaceZcm) + 140.0f;
	const FVector Target(BestPos.X, BestPos.Y, StandZ);
	// Face downstream when hydrology reports a flow direction, otherwise keep the current yaw.
	FRotator Face = FRotator(0.0f, static_cast<float>(PlayerLoc.Rotation().Yaw), 0.0f);
	if (!BestSample.FlowDir.IsNearlyZero())
	{
		Face.Yaw = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(BestSample.FlowDir.Y, BestSample.FlowDir.X)));
	}
	TeleportLocalPawnTo(Target, &Face);

	const TCHAR* BodyName = BestSample.Type == EExoWaterBody::River ? TEXT("river") : TEXT("stream");
	PrintMessage(FString::Printf(TEXT("ExoWaterRiver: nearest %s at (%.0f, %.0f), surface %.1f m, depth %.0f cm, flow %.0f cm/s; teleported to (%.0f, %.0f, %.0f), %.0f m away."),
		BodyName, BestPos.X, BestPos.Y, BestSample.SurfaceZcm * 0.01f, BestSample.DepthCm, BestSample.FlowSpeedCmS, Target.X, Target.Y, Target.Z, FMath::Sqrt(BestDistSq) * 0.01f), true, false);
}

void AExoPlayerController::ExoWaterWaterfall()
{
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Subsystem = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	AExoWorldManager* Manager = GetWorldManager();
	APawn* LocalPawn = GetPawn();
	if (!Subsystem || !Subsystem->IsWorldInitialized() || !Manager)
	{
		PrintMessage(TEXT("ExoWaterWaterfall: world is not initialized yet."), true, true);
		return;
	}
	if (!LocalPawn)
	{
		PrintMessage(TEXT("ExoWaterWaterfall: no local pawn to teleport."), true, true);
		return;
	}

	const uint32 Seed = Manager->GetWorldSeed();
	const FVector PlayerLoc = LocalPawn->GetActorLocation();
	const FVector Spawn = Manager->GetSpawnPointCm();

	// Coarse grid scan of ExoHydrology::SampleColumn for baseline Waterfall cells (nearest wins).
	auto FindNearestWaterfall = [Seed](const FVector& Origin, float SearchRadiusCm, float StepCm, FVector& OutPos, FExoHydroSample& OutSample) -> bool
	{
		const int32 HalfSteps = FMath::CeilToInt(SearchRadiusCm / StepCm);
		const double RadiusSq = static_cast<double>(SearchRadiusCm) * SearchRadiusCm;
		bool bFound = false;
		double BestDistSq = TNumericLimits<double>::Max();
		for (int32 StepY = -HalfSteps; StepY <= HalfSteps; ++StepY)
		{
			for (int32 StepX = -HalfSteps; StepX <= HalfSteps; ++StepX)
			{
				const double X = Origin.X + static_cast<double>(StepX) * StepCm;
				const double Y = Origin.Y + static_cast<double>(StepY) * StepCm;
				const double DistSq = FMath::Square(X - Origin.X) + FMath::Square(Y - Origin.Y);
				if (DistSq > RadiusSq || DistSq >= BestDistSq)
				{
					continue;
				}
				const FExoHydroSample Sample = ExoHydrology::SampleColumn(Seed, static_cast<float>(X), static_cast<float>(Y));
				if (Sample.Type == EExoWaterBody::Waterfall && Sample.DepthCm > 0.0f)
				{
					BestDistSq = DistSq;
					OutPos = FVector(X, Y, 0.0);
					OutSample = Sample;
					bFound = true;
				}
			}
		}
		return bFound;
	};

	FVector FallPos = FVector::ZeroVector;
	FExoHydroSample FallSample;
	// 1) Dense 4 m grid within 160 m of the player and of spawn (catches the 8 m hydrology waterfall
	//    cells along rivers, which a coarse grid can alias past).
	// 2) Coarser 8 m grid within 300 m of the player / spawn, then 15 m within 600 m of spawn.
	bool bFound = FindNearestWaterfall(PlayerLoc, 16000.0f, 400.0f, FallPos, FallSample)
		|| FindNearestWaterfall(Spawn, 16000.0f, 400.0f, FallPos, FallSample)
		|| FindNearestWaterfall(PlayerLoc, 30000.0f, 800.0f, FallPos, FallSample)
		|| FindNearestWaterfall(Spawn, 30000.0f, 800.0f, FallPos, FallSample)
		|| FindNearestWaterfall(Spawn, 60000.0f, 1500.0f, FallPos, FallSample);
	if (!bFound)
	{
		PrintMessage(TEXT("ExoWaterWaterfall: no baseline waterfall cell found within 300 m of the player or 600 m of spawn."), true, true);
		return;
	}

	// Stand on a dry bank a few metres lateral to the fall, facing it, so the camera sees the drop.
	const FVector2D FlowDir = FallSample.FlowDir.IsNearlyZero() ? FVector2D(1.0, 0.0) : FallSample.FlowDir.GetSafeNormal();
	const FVector2D Perp(-FlowDir.Y, FlowDir.X);
	FVector2D StandXY(FallPos.X, FallPos.Y);
	bool bDryBank = false;
	const double LateralOffsetsCm[] = { 600.0, 900.0, 1300.0 };
	for (int32 Side = -1; Side <= 1 && !bDryBank; Side += 2)
	{
		for (const double OffsetCm : LateralOffsetsCm)
		{
			const double BankX = FallPos.X + Perp.X * OffsetCm * static_cast<double>(Side);
			const double BankY = FallPos.Y + Perp.Y * OffsetCm * static_cast<double>(Side);
			const FExoHydroSample BankSample = ExoHydrology::SampleColumn(Seed, static_cast<float>(BankX), static_cast<float>(BankY));
			if (BankSample.Type != EExoWaterBody::None)
			{
				continue; // still in a water body: keep looking for a dry bank
			}
			StandXY = FVector2D(BankX, BankY);
			bDryBank = true;
			break;
		}
	}

	const float GroundZ = Subsystem->GetTerrainHeightCm(static_cast<float>(StandXY.X), static_cast<float>(StandXY.Y));
	const float StandZ = FMath::Max(GroundZ, FallSample.SurfaceZcm) + 140.0f;
	const FVector Target(StandXY.X, StandXY.Y, StandZ);
	const FVector ToFall(FallPos.X - StandXY.X, FallPos.Y - StandXY.Y, 0.0);
	const FRotator Face(-10.0f, ToFall.Rotation().Yaw, 0.0f);
	TeleportLocalPawnTo(Target, &Face);

	const double StandDistCm = FVector2D::Distance(FVector2D(FallPos.X, FallPos.Y), StandXY);
	PrintMessage(FString::Printf(TEXT("ExoWaterWaterfall: teleporting to waterfall at (%.0f, %.0f), surface %.1f m, depth %.0f cm, flow %.0f cm/s; standing on %s bank at (%.0f, %.0f, %.0f), %.0f m from the fall, facing it."),
		FallPos.X, FallPos.Y, FallSample.SurfaceZcm * 0.01f, FallSample.DepthCm, FallSample.FlowSpeedCmS, bDryBank ? TEXT("dry") : TEXT("fall-side"),
		Target.X, Target.Y, Target.Z, StandDistCm * 0.01), true, false);
}

void AExoPlayerController::ExoSetTime(float Hour)
{
	if (!FMath::IsFinite(Hour))
	{
		return;
	}
	// Stage 5.5 (Agent COMMANDS): drive the day/night clock through UExoTimeSubsystem when it is present so the
	// console command and the chat "/time set" command share one authoritative clock (the subsystem applies it to
	// AExoWorldEnvironment). The direct environment path stays as the fallback.
	if (UExoTimeSubsystem* TimeSys = UExoTimeSubsystem::Get(this))
	{
		TimeSys->SetTimeOfDayHours(Hour);
		if (AExoWorldEnvironment* Env = AExoWorldEnvironment::EnsureForWorld(GetWorld()))
		{
			PrintMessage(FString::Printf(TEXT("ExoSetTime: %.2f h via UExoTimeSubsystem (sun pitch %.1f, yaw %.1f)."), Hour, Env->GetSunPitch(), Env->GetSunYaw()), true, false);
		}
		else
		{
			PrintMessage(FString::Printf(TEXT("ExoSetTime: %.2f h via UExoTimeSubsystem."), Hour), true, false);
		}
		return;
	}
	if (AExoWorldEnvironment* Env = AExoWorldEnvironment::EnsureForWorld(GetWorld()))
	{
		Env->SetTimeOfDay(Hour);
		PrintMessage(FString::Printf(TEXT("ExoSetTime: %.2f h (sun pitch %.1f, yaw %.1f)."), Hour, Env->GetSunPitch(), Env->GetSunYaw()), true, false);
	}
	else
	{
		PrintMessage(TEXT("ExoSetTime: no environment on this world (dedicated server)."), true, true);
	}
}

// ============================================================================ Stage 5 construction debug exec commands

namespace
{
	/** World position (cm) of a structure cell min corner (Big-grid demo: cell = 100 cm along the structure axes). */
	FVector ExoConCellToWorldCm(const FExoStructure& S, const FIntVector& Cell)
	{
		return S.OriginCm + S.Rotation.RotateVector(FVector(Cell.X, Cell.Y, Cell.Z) * 100.0);
	}

	FString ExoConFormatStacks(const TArray<FExoItemStack>& Stacks)
	{
		FString Out;
		for (int32 I = 0; I < Stacks.Num(); ++I)
		{
			if (Stacks[I].IsEmpty())
			{
				continue;
			}
			if (!Out.IsEmpty())
			{
				Out += TEXT(", ");
			}
			Out += FString::Printf(TEXT("[%d] %s x%d"), I, *Stacks[I].ItemId.ToString(), Stacks[I].Count);
		}
		return Out.IsEmpty() ? FString(TEXT("-")) : Out;
	}

	const TCHAR* ExoConMachineStateName(EExoMachineState State)
	{
		switch (State)
		{
		case EExoMachineState::Off: return TEXT("Off");
		case EExoMachineState::Idle: return TEXT("Idle");
		case EExoMachineState::Working: return TEXT("Working");
		case EExoMachineState::NoPower: return TEXT("NoPower");
		case EExoMachineState::NoInput: return TEXT("NoInput");
		case EExoMachineState::OutputFull: return TEXT("OutputFull");
		case EExoMachineState::Blocked: return TEXT("Blocked");
		default: return TEXT("?");
		}
	}

	bool ExoConIsFunctional(const FExoBlockDef* Def)
	{
		return Def && (Def->bFunctional || Def->bStoresItems || Def->bIsPipe || Def->bGeneratesPower || Def->bConsumesPower || Def->bStoresPower);
	}

	void ExoConLogStructure(const FExoStructure& S)
	{
		int32 Complete = 0;
		int32 Functional = 0;
		for (const FExoBlockInstance& B : S.Blocks)
		{
			Complete += B.IsComplete() ? 1 : 0;
			Functional += ExoConIsFunctional(ExoBlocks::Find(B.DefId)) ? 1 : 0;
		}
		const FVector OriginLocal = S.Rotation.UnrotateVector(S.OriginCm);
		UE_LOG(LogExoWorld, Log, TEXT("ExoConInfo: structure #%d owner=%d access=%d grid=%s origin=(%.1f, %.1f, %.1f) blocks=%d complete=%d functional=%d version=%u"),
			S.Id, S.OwnerPlayerId, static_cast<int32>(S.AccessMode), S.GridKind == 0 ? TEXT("Big 1m") : TEXT("Small 0.25m"),
			S.OriginCm.X, S.OriginCm.Y, S.OriginCm.Z, S.Blocks.Num(), Complete, Functional, S.Version);
		UE_LOG(LogExoWorld, Log, TEXT("  power: gen=%.1fW use=%.1fW charge=%.1fW discharge=%.1fW stored=%.1f/%.1fWh balance=%.1fW (|origin|=%.0f)"),
			S.TotalGenW, S.TotalUseW, S.TotalChargeW, S.TotalDischargeW, S.StoredWh, S.CapacityWh, S.BalanceW, OriginLocal.Size());
		for (const FExoBlockInstance& B : S.Blocks)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			FString Line = FString::Printf(TEXT("  block #%d %s cell=(%d,%d,%d) progress=%d enabled=%d"),
				B.Index, *B.DefId.ToString(), B.Cell.X, B.Cell.Y, B.Cell.Z, static_cast<int32>(B.Progress), B.bEnabled ? 1 : 0);
			if (ExoConIsFunctional(Def))
			{
				Line += FString::Printf(TEXT(" | state=%s"), ExoConMachineStateName(B.MachineState));
				if (Def->bGeneratesPower)
				{
					Line += FString::Printf(TEXT(" out=%.1fW"), B.OutPowerW);
				}
				if (Def->bConsumesPower)
				{
					Line += FString::Printf(TEXT(" in=%.1fW request=%d powered=%d"), B.InPowerW, B.bRequestPower ? 1 : 0, B.bPowered ? 1 : 0);
				}
				if (Def->bStoresPower)
				{
					Line += FString::Printf(TEXT(" batteryMode=%d charge=%.1f/%.1fWh chg=%.1fW dis=%.1fW"),
						static_cast<int32>(B.BatteryMode), B.ChargeWh, Def->PowerCapWh, B.ChargeW, B.DischargeW);
				}
				if (!B.CurrentRecipe.IsNone())
				{
					Line += FString::Printf(TEXT(" recipe=%s %.2f/%.2fs"), *B.CurrentRecipe.ToString(), B.ProgressSeconds, B.ProgressTotal);
				}
				if (B.Queue.Num() > 0)
				{
					FString QueueStr;
					for (int32 I = 0; I < B.Queue.Num(); ++I)
					{
						QueueStr += FString::Printf(TEXT("%s%s x%d"), I > 0 ? TEXT(", ") : TEXT(""), *B.Queue[I].RecipeId.ToString(), B.Queue[I].Count);
					}
					Line += FString::Printf(TEXT(" queue=[%s]"), *QueueStr);
				}
				if (Def->bStoresItems)
				{
					Line += FString::Printf(TEXT(" input=[%s] output=[%s]"), *ExoConFormatStacks(B.InputItems), *ExoConFormatStacks(B.OutputItems));
					if (Def->Family == EExoBlockFamily::Container)
					{
						Line += FString::Printf(TEXT(" filter=%d"), static_cast<int32>(B.Filter));
					}
				}
			}
			UE_LOG(LogExoWorld, Log, TEXT("%s"), *Line);
		}
	}
}

void AExoPlayerController::ExoConDemo()
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoConDemo: host/standalone only (run it on the server / listen host)."), true, true);
		return;
	}
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Sub = World ? UExoConstructionSubsystem::Get(this) : nullptr;
	if (!Sub)
	{
		PrintMessage(TEXT("ExoConDemo: construction subsystem is not available."), true, true);
		return;
	}
	AExoWorldManager* Manager = GetWorldManager();
	UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>();
	if (!Manager || !Manager->IsWorldReady() || !Chunks || !Chunks->IsWorldInitialized())
	{
		// -ExecCmds="ExoConDemo" fires at startup before the world/pawn exist: defer until Tick sees a ready world.
		if (!bConDemoPending)
		{
			bConDemoPending = true;
			ConDemoRequestTime = FPlatformTime::Seconds();
			UE_LOG(LogExoWorld, Log, TEXT("ExoConDemo: world is not ready yet - deferred until the world has loaded."));
			PrintMessage(TEXT("ExoConDemo: queued until the world has loaded..."), true, false);
		}
		return;
	}
	APawn* LocalPawn = GetPawn();
	UExoInventoryComponent* Inv = GetInventory();
	if (!LocalPawn || !Inv)
	{
		PrintMessage(TEXT("ExoConDemo: no local pawn / inventory on this controller."), true, true);
		return;
	}
	bConDemoPending = false;
	ExoBlocks::EnsureInit();
	ExoIndustry::EnsureInit();

	FVector ViewLoc = LocalPawn->GetActorLocation();
	FRotator ViewRot = FRotator::ZeroRotator;
	GetPlayerViewPoint(ViewLoc, ViewRot);
	const FVector Forward2D = FRotator(0.0f, ViewRot.Yaw, 0.0f).Vector();
	const FVector PawnLoc = LocalPawn->GetActorLocation();

	// ---- 1) Debug stock: frame placement (1 unit of the first ingredient) + 4 mallet hits per block are paid from here.
	struct FStockEntry { const TCHAR* Id; int32 Count; };
	const FStockEntry Stock[] = {
		{ TEXT("plank"), 80 }, { TEXT("stick"), 20 }, { TEXT("stone"), 80 }, { TEXT("frame"), 48 },
		{ TEXT("iron_ingot"), 48 }, { TEXT("copper_ingot"), 48 }, { TEXT("wire"), 40 }, { TEXT("circuit"), 20 },
		{ TEXT("motor"), 12 }, { TEXT("gear"), 8 }, { TEXT("steel_plate"), 20 },
		// Stage 5.2: base_panel + wind_turbine_small materials (metal_grid, fasteners).
		{ TEXT("metal_grid"), 12 }, { TEXT("fasteners"), 12 },
	};
	for (const FStockEntry& Entry : Stock)
	{
		Inv->GrantItem(FName(Entry.Id), Entry.Count);
	}

	// ---- 2) Pick a world-aligned footprint ~6.5 m ahead of the player: base spans 8 m x 2 m x 2 m (Big grid, 1 m cells).
	const FVector BaseCenterXY = PawnLoc + Forward2D * 650.0;
	const double OriginX = FMath::RoundToDouble((BaseCenterXY.X - 400.0) / 100.0) * 100.0;
	const double OriginY = FMath::RoundToDouble((BaseCenterXY.Y - 100.0) / 100.0) * 100.0;
	float MaxGroundZ = -1000000.0f;
	for (int32 Ix = 0; Ix <= 2; ++Ix)
	{
		for (int32 Iy = 0; Iy <= 1; ++Iy)
		{
			MaxGroundZ = FMath::Max(MaxGroundZ, Chunks->GetTerrainHeightCm(static_cast<float>(OriginX) + Ix * 400.0f, static_cast<float>(OriginY) + Iy * 200.0f));
		}
	}
	const double OriginZ = FMath::CeilToDouble(static_cast<double>(MaxGroundZ) / 100.0) * 100.0;
	const FVector Contact(OriginX, OriginY, OriginZ);

	// ---- 3) Stand 2.4 m to the side of the base so every block stays inside the 600 cm op range (MoveItem/queue/toggle).
	const double StandX = OriginX + 400.0;
	const double StandY = OriginY - 290.0;
	const FVector BuildStand(StandX, StandY, static_cast<double>(Chunks->GetTerrainHeightCm(static_cast<float>(StandX), static_cast<float>(StandY))) + 140.0);
	const FVector LookAt(OriginX + 400.0, OriginY + 100.0, OriginZ + 60.0);
	FRotator StandFace = (LookAt - BuildStand).Rotation();
	StandFace.Pitch = FMath::Clamp(StandFace.Pitch, -35.0f, 10.0f);
	StandFace.Roll = 0.0f;
	TeleportLocalPawnTo(BuildStand, &StandFace);

	// ---- 4) Create the structure with the first block (World alignment => axes = world X/Y/Z, origin snapped to the 1 m grid).
	TSet<int32> IdsBefore;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Sub->GetStructures())
	{
		IdsBefore.Add(Pair.Key);
	}
	{
		FExoConRequest Req;
		Req.Type = static_cast<uint8>(EExoConRequestType::PlaceBlock);
		Req.Key = FName(TEXT("wood_wall"));
		Req.A = 0; // Big grid (1 m)
		Req.B = static_cast<int32>(EExoBuildAlign::World);
		Req.C = 0; // create a new structure
		Req.Loc = Contact;
		Req.Rot = FRotator::ZeroRotator;
		Sub->SendRequest(this, Req);
	}
	int32 StructId = 0;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Sub->GetStructures())
	{
		if (!IdsBefore.Contains(Pair.Key) && Pair.Value.IsValid())
		{
			StructId = Pair.Key;
			break;
		}
	}
	if (StructId == 0)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: FAIL - the first PlaceBlock (wood_wall at %.0f, %.0f, %.0f) did not create a structure."), Contact.X, Contact.Y, Contact.Z);
		PrintMessage(TEXT("ExoConDemo: FAIL - first block was rejected (see log)."), true, true);
		return;
	}

	TSharedPtr<FExoStructure> S = Sub->FindStructure(StructId);
	if (!S.IsValid() || S->Blocks.Num() == 0)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: FAIL - structure #%d has no blocks after creation."), StructId);
		return;
	}
	// Anchor = the first block's actual lattice cell (robust against basis snapping).
	FIntVector Anchor = S->Blocks[0].Cell;
	for (const FExoBlockInstance& B : S->Blocks)
	{
		if (B.DefId == FName(TEXT("wood_wall")))
		{
			Anchor = B.Cell;
			break;
		}
	}

	// Finds the block (array index) whose footprint covers Cell; INDEX_NONE when the cell is free.
	auto FindBlockIndexAtCell = [Sub, StructId](const FIntVector& Cell) -> int32
	{
		const TSharedPtr<FExoStructure> Cur = Sub->FindStructure(StructId);
		if (!Cur.IsValid())
		{
			return INDEX_NONE;
		}
		for (int32 I = 0; I < Cur->Blocks.Num(); ++I)
		{
			const FExoBlockInstance& B = Cur->Blocks[I];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			const FIntVector Size = Def ? ExoBlocks::SizeCellsFor(*Def, Cur->GridKind) : FIntVector(1, 1, 1);
			if (Cell.X >= B.Cell.X && Cell.X < B.Cell.X + Size.X
				&& Cell.Y >= B.Cell.Y && Cell.Y < B.Cell.Y + Size.Y
				&& Cell.Z >= B.Cell.Z && Cell.Z < B.Cell.Z + Size.Z)
			{
				return I;
			}
		}
		return INDEX_NONE;
	};

	// ---- 5) Place the remaining frames through real PlaceBlock requests (C = structure, D/E/F = snapped cell min corner,
	//         Loc = the same cell's world position so both server cell derivations agree).
	// Row Y=0 (near the viewer): 3x1 wood_wall | battery_small + battery_large | 2x1 stone_floor
	// Row Y=1 (behind):          container -> refiner -> conveyor -> assembler -> conveyor -> container
	// Z=1:                       solar_panel (2x1) on top of the two batteries
	// Stage 5.2:                 base_panel above the stone_floor (x=6) + wind_turbine_small (1x1x2) above the wood_wall (x=0)
	struct FCellSpec { const TCHAR* Def; int32 X; int32 Y; int32 Z; };
	const FCellSpec Specs[] = {
		{ TEXT("wood_wall"), 0, 0, 0 }, { TEXT("wood_wall"), 1, 0, 0 }, { TEXT("wood_wall"), 2, 0, 0 },
		{ TEXT("battery_small"), 4, 0, 0 }, { TEXT("battery_large"), 5, 0, 0 },
		{ TEXT("stone_floor"), 6, 0, 0 }, { TEXT("stone_floor"), 7, 0, 0 },
		{ TEXT("container"), 0, 1, 0 },
		{ TEXT("refiner"), 1, 1, 0 },
		{ TEXT("conveyor"), 3, 1, 0 },
		{ TEXT("assembler"), 4, 1, 0 },
		{ TEXT("conveyor"), 6, 1, 0 },
		{ TEXT("container"), 7, 1, 0 },
		{ TEXT("solar_panel"), 4, 0, 1 },
		{ TEXT("base_panel"), 6, 0, 1 },
		{ TEXT("wind_turbine_small"), 0, 0, 1 },
	};
	int32 Rejected = 0;
	for (const FCellSpec& Spec : Specs)
	{
		const FIntVector Cell = Anchor + FIntVector(Spec.X, Spec.Y, Spec.Z);
		if (FindBlockIndexAtCell(Cell) != INDEX_NONE)
		{
			continue; // the first block created with the structure
		}
		if (!ExoBlocks::Find(FName(Spec.Def)))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: block definition '%s' is not registered."), Spec.Def);
			++Rejected;
			continue;
		}
		const TSharedPtr<FExoStructure> Cur = Sub->FindStructure(StructId);
		if (!Cur.IsValid())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: structure #%d disappeared while placing %s."), StructId, Spec.Def);
			++Rejected;
			continue;
		}
		const FVector CellWorld = ExoConCellToWorldCm(*Cur, Cell);
		FExoConRequest Req;
		Req.Type = static_cast<uint8>(EExoConRequestType::PlaceBlock);
		Req.Key = FName(Spec.Def);
		Req.A = static_cast<int32>(Cur->GridKind);
		Req.B = static_cast<int32>(EExoBuildAlign::Structure);
		Req.C = StructId;
		Req.Loc = CellWorld;
		Req.Rot = FRotator::ZeroRotator;
		Req.D = Cell.X;
		Req.E = Cell.Y;
		Req.F = Cell.Z;
		Sub->SendRequest(this, Req);
		if (FindBlockIndexAtCell(Cell) == INDEX_NONE)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: PlaceBlock %s at cell (%d,%d,%d) was rejected."), Spec.Def, Cell.X, Cell.Y, Cell.Z);
			++Rejected;
		}
	}

	// ---- 6) Complete every block with 4 real mallet hits (UpgradeBlock requests spend the granted stock).
	{
		S = Sub->FindStructure(StructId);
		const int32 NumBlocks = S.IsValid() ? S->Blocks.Num() : 0;
		for (int32 BlockIdx = 0; BlockIdx < NumBlocks; ++BlockIdx)
		{
			for (int32 Hit = 0; Hit < 4; ++Hit)
			{
				TSharedPtr<FExoStructure> Cur = Sub->FindStructure(StructId);
				if (!Cur.IsValid() || !Cur->Blocks.IsValidIndex(BlockIdx))
				{
					break;
				}
				if (Cur->Blocks[BlockIdx].Progress >= 100)
				{
					break;
				}
				const uint8 ProgressBefore = Cur->Blocks[BlockIdx].Progress;
				const FName DefId = Cur->Blocks[BlockIdx].DefId;
				FExoConRequest Req;
				Req.Type = static_cast<uint8>(EExoConRequestType::UpgradeBlock);
				Req.A = StructId;
				Req.B = BlockIdx;
				Sub->SendRequest(this, Req);
				Cur = Sub->FindStructure(StructId);
				if (!Cur.IsValid() || !Cur->Blocks.IsValidIndex(BlockIdx) || Cur->Blocks[BlockIdx].Progress <= ProgressBefore)
				{
					UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: UpgradeBlock #%d (%s) stalled at progress %d on hit %d."), BlockIdx, *DefId.ToString(), static_cast<int32>(ProgressBefore), Hit);
					break;
				}
			}
		}
	}
	int32 StalledBlocks = 0;
	if (S.IsValid())
	{
		for (const FExoBlockInstance& B : S->Blocks)
		{
			StalledBlocks += B.IsComplete() ? 0 : 1;
		}
	}

	// ---- 7) Seed the demo inventories + assembler queue directly on the authority, then sync clients.
	S = Sub->FindStructure(StructId);
	if (!S.IsValid())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: FAIL - structure #%d vanished during upgrades."), StructId);
		return;
	}
	auto FindAtRel = [&S, &Anchor](const TCHAR* Def, int32 X, int32 Y, int32 Z) -> int32
	{
		const FIntVector Cell = Anchor + FIntVector(X, Y, Z);
		for (int32 I = 0; I < S->Blocks.Num(); ++I)
		{
			if (S->Blocks[I].Cell == Cell && S->Blocks[I].DefId == FName(Def))
			{
				return I;
			}
		}
		return INDEX_NONE;
	};
	auto PutSlot = [](TArray<FExoItemStack>& Slots, int32 Slot, const TCHAR* Item, int32 Count)
	{
		if (Slots.IsValidIndex(Slot))
		{
			Slots[Slot].ItemId = FName(Item);
			Slots[Slot].Count = Count;
		}
	};

	// Input container (behind the refiner's -X input port): ores for the refiner.
	const int32 ContainerIn = FindAtRel(TEXT("container"), 0, 1, 0);
	if (ContainerIn != INDEX_NONE)
	{
		TArray<FExoItemStack>& Slots = S->Blocks[ContainerIn].InputItems;
		PutSlot(Slots, 0, TEXT("iron_ore"), 8);
		PutSlot(Slots, 1, TEXT("copper_ore"), 6);
		PutSlot(Slots, 2, TEXT("gold_ore"), 4);
	}
	// Refiner input: iron_ore x8 so the first refinement starts immediately.
	const int32 RefinerIdx = FindAtRel(TEXT("refiner"), 1, 1, 0);
	if (RefinerIdx != INDEX_NONE)
	{
		PutSlot(S->Blocks[RefinerIdx].InputItems, 0, TEXT("iron_ore"), 8);
	}
	// Assembler queue: gear x2 and wire x1 (recipes resolved from the industry registry, no hard-coded ids).
	const int32 AssemblerIdx = FindAtRel(TEXT("assembler"), 4, 1, 0);
	if (AssemblerIdx != INDEX_NONE)
	{
		FExoBlockInstance& AB = S->Blocks[AssemblerIdx];
		bool bHasGear = false;
		bool bHasWire = false;
		for (const FExoQueueItem& Q : AB.Queue)
		{
			bHasGear |= Q.RecipeId == FName(TEXT("gear"));
			bHasWire |= Q.RecipeId == FName(TEXT("wire"));
		}
		if (!bHasGear)
		{
			const TArray<const FExoMachineRecipe*> GearRecipes = ExoIndustry::RecipesProducing(FName(TEXT("gear")));
			if (GearRecipes.Num() > 0 && GearRecipes[0])
			{
				AB.Queue.Add(FExoQueueItem{ GearRecipes[0]->Id, 2 });
			}
		}
		if (!bHasWire)
		{
			const TArray<const FExoMachineRecipe*> WireRecipes = ExoIndustry::RecipesProducing(FName(TEXT("wire")));
			if (WireRecipes.Num() > 0 && WireRecipes[0])
			{
				AB.Queue.Add(FExoQueueItem{ WireRecipes[0]->Id, 1 });
			}
		}
	}

	// Bump the version and push a full snapshot to remote clients (authority keeps its live state).
	++S->Version;
	{
		FExoConEvent SyncEv;
		SyncEv.Type = static_cast<uint8>(EExoConEventType::StructureSync);
		SyncEv.GridId = S->Id;
		SyncEv.Blob = ExoConPersist::ExportStructureJson(*S);
		Sub->EmitEvent(SyncEv);
	}

	// ---- 8) Summary.
	int32 CompleteBlocks = 0;
	for (const FExoBlockInstance& B : S->Blocks)
	{
		CompleteBlocks += B.IsComplete() ? 1 : 0;
	}
	const int32 IncompleteBlocks = S->Blocks.Num() - CompleteBlocks;
	UE_LOG(LogExoWorld, Log, TEXT("ExoConDemo: built structure #%d with %d blocks (%d complete, %d incomplete, %d placement(s) rejected, %d stalled) at origin (%.0f, %.0f, %.0f), grid=Big; ore in refiner=iron_ore x8, container=iron_ore x8 + copper_ore x6 + gold_ore x4, assembler queue gear x2 + wire x1."),
		S->Id, S->Blocks.Num(), CompleteBlocks, IncompleteBlocks, Rejected, StalledBlocks, S->OriginCm.X, S->OriginCm.Y, S->OriginCm.Z);
	ExoConLogStructure(*S);
	PrintMessage(FString::Printf(TEXT("ExoConDemo: built structure #%d with %d blocks (%d complete) | rejected %d, stalled %d"), S->Id, S->Blocks.Num(), CompleteBlocks, Rejected, StalledBlocks), true, IncompleteBlocks > 0 || Rejected > 0);
}

void AExoPlayerController::TickConDemo()
{
	// Command-line QA hooks (more reliable than -ExecCmds, which fires before the player controller exists):
	//   -ExoConDemo            run ExoConDemo automatically once the world is ready
	//   -ExoConInfoAt=<sec>    log ExoConInfo <sec> seconds after the demo finished (power / industry / item state)
	if (!bConDemoAutoChecked)
	{
		bConDemoAutoChecked = true;
		const TCHAR* CmdLine = FCommandLine::Get();
		if (HasAuthority() && FParse::Param(CmdLine, TEXT("ExoBaseSelfTest")))
		{
			bBaseSelfTestPending = true;
			BaseSelfTestRequestTime = FPlatformTime::Seconds();
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseSelfTest: scheduled from the command line (-ExoBaseSelfTest)."));
		}
		if (HasAuthority())
		{
			float InfoDelay = 0.0f;
			const bool bHasInfoDelay = FParse::Value(CmdLine, TEXT("ExoConInfoAt="), InfoDelay) && InfoDelay > 0.0f;
			if (FParse::Param(CmdLine, TEXT("ExoConDemo")))
			{
				bConDemoPending = true;
				ConDemoRequestTime = FPlatformTime::Seconds();
				if (bHasInfoDelay)
				{
					ConInfoDelaySeconds = static_cast<double>(InfoDelay);
				}
				UE_LOG(LogExoWorld, Log, TEXT("ExoConDemo: scheduled from the command line (-ExoConDemo)."));
			}
			else if (bHasInfoDelay)
			{
				// Without -ExoConDemo: log ExoConInfo <delay> seconds after startup (e.g. after reloading a save).
				ConInfoAtRealTime = FPlatformTime::Seconds() + static_cast<double>(InfoDelay);
				UE_LOG(LogExoWorld, Log, TEXT("ExoConInfo: scheduled from the command line in %.0f s (-ExoConInfoAt)."), InfoDelay);
			}
		}
	}
	if (ConInfoAtRealTime > 0.0 && FPlatformTime::Seconds() >= ConInfoAtRealTime)
	{
		ConInfoAtRealTime = -1.0;
		UE_LOG(LogExoWorld, Log, TEXT("ExoConInfo: scheduled summary (-ExoConInfoAt)."));
		ExoConInfo();
	}
	// Stage 5.2 QA: -ExoBaseSelfTest runs ExoBase::SelfTests once the world is ready (command line switches fire before the PC exists).
	if (bBaseSelfTestPending)
	{
		const AExoWorldManager* SelfTestManager = GetWorldManager();
		const double Elapsed = FPlatformTime::Seconds() - BaseSelfTestRequestTime;
		if (SelfTestManager && SelfTestManager->IsWorldReady() && Elapsed >= 1.0)
		{
			bBaseSelfTestPending = false;
			ExoBaseSelfTest();
		}
		else if (Elapsed > 60.0)
		{
			bBaseSelfTestPending = false;
			UE_LOG(LogExoWorld, Warning, TEXT("ExoBaseSelfTest: timed out waiting for the world to become ready."));
		}
	}
	if (!bConDemoPending)
	{
		return;
	}
	if (FPlatformTime::Seconds() - ConDemoRequestTime > 60.0)
	{
		bConDemoPending = false;
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConDemo: timed out waiting for the world to become ready."));
		return;
	}
	const UWorld* World = GetWorld();
	const AExoWorldManager* Manager = GetWorldManager();
	const UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!Manager || !Manager->IsWorldReady() || !Chunks || !Chunks->IsWorldInitialized() || !GetPawn() || !GetInventory())
	{
		return;
	}
	ExoConDemo();
	if (ConInfoDelaySeconds > 0.0)
	{
		ConInfoAtRealTime = FPlatformTime::Seconds() + ConInfoDelaySeconds;
		ConInfoDelaySeconds = 0.0;
	}
}

void AExoPlayerController::ExoConInfo()
{
	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(this);
	if (!Sub)
	{
		PrintMessage(TEXT("ExoConInfo: construction subsystem is not available."), true, true);
		return;
	}
	ExoBlocks::EnsureInit();
	const TMap<int32, TSharedPtr<FExoStructure>>& Structures = Sub->GetStructures();
	UE_LOG(LogExoWorld, Log, TEXT("ExoConInfo: %d structure(s), authority=%d"), Structures.Num(), HasAuthority() ? 1 : 0);

	int32 TotalBlocks = 0;
	int32 TotalComplete = 0;
	int32 TotalFunctional = 0;
	float TotalGen = 0.0f;
	float TotalUse = 0.0f;
	float TotalStored = 0.0f;
	float TotalCapacity = 0.0f;
	float TotalBalance = 0.0f;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		const TSharedPtr<FExoStructure>& S = Pair.Value;
		if (!S.IsValid())
		{
			continue;
		}
		ExoConLogStructure(*S);
		for (const FExoBlockInstance& B : S->Blocks)
		{
			TotalBlocks++;
			TotalComplete += B.IsComplete() ? 1 : 0;
			TotalFunctional += ExoConIsFunctional(ExoBlocks::Find(B.DefId)) ? 1 : 0;
		}
		TotalGen += S->TotalGenW;
		TotalUse += S->TotalUseW;
		TotalStored += S->StoredWh;
		TotalCapacity += S->CapacityWh;
		TotalBalance += S->BalanceW;
	}
	PrintMessage(FString::Printf(TEXT("ConInfo: %d structure(s) | %d blocks (%d complete, %d functional) | gen %.0f W, use %.0f W, battery %.0f/%.0f Wh, balance %.0f W"),
		Structures.Num(), TotalBlocks, TotalComplete, TotalFunctional, TotalGen, TotalUse, TotalStored, TotalCapacity, TotalBalance), true, false);
}

void AExoPlayerController::ExoConPanel(int32 StructureId, int32 BlockIndex)
{
	if (!IsLocalController())
	{
		return;
	}
	UExoUISubsystem* UI = GetWorld() ? GetWorld()->GetSubsystem<UExoUISubsystem>() : nullptr;
	UExoConstructionSubsystem* Sub = UExoConstructionSubsystem::Get(this);
	if (!UI || !Sub)
	{
		PrintMessage(TEXT("ExoConPanel: UI or construction subsystem is not available."), true, true);
		return;
	}
	if (StructureId == 0)
	{
		UI->CloseControlPanel();
		PrintMessage(TEXT("ExoConPanel: control panel closed."), true, false);
		return;
	}
	if (StructureId < 0)
	{
		// Auto: first structure (lowest id) with at least one complete functional / storage block.
		ExoBlocks::EnsureInit();
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Sub->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		StructureId = 0;
		for (const int32 Id : Ids)
		{
			const TSharedPtr<FExoStructure> S = Sub->FindStructure(Id);
			if (!S.IsValid())
			{
				continue;
			}
			for (const FExoBlockInstance& B : S->Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (Def && B.IsComplete() && (Def->bFunctional || Def->bStoresItems))
				{
					StructureId = Id;
					break;
				}
			}
			if (StructureId != 0)
			{
				break;
			}
		}
	}
	if (StructureId <= 0)
	{
		PrintMessage(TEXT("ExoConPanel: no structure with a complete functional block found (run ExoConDemo first)."), true, true);
		return;
	}
	UI->OpenControlPanel(StructureId, BlockIndex);
	PrintMessage(FString::Printf(TEXT("ExoConPanel: open=%d structure=%d block=%d"),
		UI->IsControlPanelOpen() ? 1 : 0, UI->GetControlPanelStructureId(), UI->GetControlPanelBlockIndex()), true, false);
}

void AExoPlayerController::ExoConBuild(const FString& BlockId)
{
	UExoBuildComponent* Build = GetBuildSystem();
	if (!Build)
	{
		PrintMessage(TEXT("ExoConBuild: build component is not available."), true, true);
		return;
	}
	if (BlockId.IsEmpty() || BlockId.Equals(TEXT("none"), ESearchCase::IgnoreCase))
	{
		Build->ExitBuildMode();
		PrintMessage(TEXT("ExoConBuild: build mode off."), true, false);
		return;
	}
	ExoBlocks::EnsureInit();
	const FName Id(*BlockId);
	if (!ExoBlocks::Find(Id))
	{
		PrintMessage(FString::Printf(TEXT("ExoConBuild: unknown block id '%s'."), *BlockId), true, true);
		return;
	}
	Build->EnterBuildMode(Id);
	PrintMessage(FString::Printf(TEXT("ExoConBuild: build mode on, selected '%s' (inBuild=%d)."), *BlockId, Build->IsInBuildMode() ? 1 : 0), true, false);
}

// ============================================================================ Stage 5.2 base / respawn QA commands

void AExoPlayerController::ExoKill()
{
	UExoProfileComponent* Prof = GetProfile();
	if (!Prof)
	{
		PrintMessage(TEXT("ExoKill: profile component is not available."), true, true);
		return;
	}
	if (HasAuthority())
	{
		Prof->Server_Kill(TEXT("ExoKill"));
	}
	else
	{
		Prof->Server_RequestKill();
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoKill: requested (authority=%d, dead=%d, health=%.1f)."), HasAuthority() ? 1 : 0, bDead ? 1 : 0, Prof->Health);
}

void AExoPlayerController::ExoRespawn(int32 StructureId)
{
	if (!bDead)
	{
		PrintMessage(TEXT("ExoRespawn: the player is not dead (use ExoKill first)."), true, true);
		return;
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoRespawn: requesting option=%d (authority=%d)."), StructureId, HasAuthority() ? 1 : 0);
	RequestRespawn(StructureId);
}

void AExoPlayerController::ExoBaseInfo(int32 StructureId)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		PrintMessage(TEXT("ExoBaseInfo: construction subsystem is not available."), true, true);
		return;
	}
	// Stage 5.3 QA: watertight construction mirror (mask cells / construction-solid live cells / change serial driven by
	// the construction subsystem's NotifyConstructionChanged hooks).
	if (const UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this))
	{
		if (Water->IsWorldInitialized())
		{
			int32 MaskCells = 0;
			int32 SolidCells = 0;
			uint32 Serial = 0;
			Water->GetConstructionStats(MaskCells, SolidCells, Serial);
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseInfo: water construction: maskCells=%d solidCells=%d serial=%u"), MaskCells, SolidCells, Serial);
		}
	}
	TArray<int32> Ids;
	if (StructureId > 0)
	{
		Ids.Add(StructureId);
	}
	else
	{
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
	}
	if (Ids.Num() == 0)
	{
		PrintMessage(TEXT("ExoBaseInfo: no structures."), true, true);
		return;
	}
	for (const int32 Id : Ids)
	{
		const FExoBaseSummary Sum = ExoBase::GatherBase(*Con, Id);
		UE_LOG(LogExoWorld, Log, TEXT("ExoBaseInfo: structure #%d owner=%d blocks=%d functional=%d machines=%d | items=%d weight=%.2f kg | energy stored=%.1f/%.1f Wh gen=%.1f W use=%.1f W balance=%.1f W | respawn=%d (%.1f, %.1f, %.1f) | allowedUse=[%s] allowedBuild=[%s]"),
			Sum.StructureId, Sum.OwnerPlayerId, Sum.BlockCount, Sum.FunctionalBlockCount, Sum.MachineCount, Sum.TotalItemCount, Sum.TotalItemsMassKg,
			Sum.StoredWh, Sum.CapacityWh, Sum.TotalGenW, Sum.TotalUseW, Sum.BalanceW, Sum.bHasRespawnPoint ? 1 : 0,
			Sum.RespawnLocationCm.X, Sum.RespawnLocationCm.Y, Sum.RespawnLocationCm.Z,
			*FString::JoinBy(Sum.AllowedUsePlayers, TEXT(","), [](int32 V) { return FString::FromInt(V); }),
			*FString::JoinBy(Sum.AllowedBuildPlayers, TEXT(","), [](int32 V) { return FString::FromInt(V); }));
		for (const FExoBaseStorage& Storage : Sum.Storages)
		{
			UE_LOG(LogExoWorld, Log, TEXT("  storage block=%d '%s' kind=%d (%s) slots=%d items=%d weight=%.2f kg"),
				Storage.BlockIndex, *Storage.Name, Storage.InvKind, Storage.InvKind == 0 ? TEXT("input") : TEXT("output"), Storage.SlotCount, Storage.ItemCount, Storage.MassKg);
		}
		if (StructureId > 0)
		{
			PrintMessage(FString::Printf(TEXT("BaseInfo #%d: blocks %d (functional %d, machines %d) | weight %.2f kg (%d items) | energy %.0f/%.0f Wh | gen %.0f W use %.0f W | respawn=%d"),
				Sum.StructureId, Sum.BlockCount, Sum.FunctionalBlockCount, Sum.MachineCount, Sum.TotalItemsMassKg, Sum.TotalItemCount, Sum.StoredWh, Sum.CapacityWh, Sum.TotalGenW, Sum.TotalUseW, Sum.bHasRespawnPoint ? 1 : 0), true, false);
		}
	}
}

void AExoPlayerController::ExoBaseSetRespawn(int32 StructureId, int32 bAdd)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		PrintMessage(TEXT("ExoBaseSetRespawn: construction subsystem is not available."), true, true);
		return;
	}
	int32 Sid = StructureId;
	if (Sid <= 0)
	{
		// Default: lowest structure id with blocks.
		Sid = 0;
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		Sid = Ids.Num() > 0 ? Ids[0] : 0;
	}
	if (Sid <= 0)
	{
		PrintMessage(TEXT("ExoBaseSetRespawn: no structure found (run ExoConDemo first)."), true, true);
		return;
	}
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::SetRespawnPoint);
	Req.A = Sid;
	Req.B = bAdd != 0 ? 1 : 0;
	Con->SendRequest(this, Req);
	UE_LOG(LogExoWorld, Log, TEXT("ExoBaseSetRespawn: sent SetRespawnPoint structure=%d add=%d."), Sid, bAdd != 0 ? 1 : 0);
}

void AExoPlayerController::ExoBaseAccess(int32 StructureId, int32 PlayerId, int32 Flags, int32 bAllow)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		PrintMessage(TEXT("ExoBaseAccess: construction subsystem is not available."), true, true);
		return;
	}
	int32 Sid = StructureId;
	if (Sid <= 0)
	{
		Sid = 0;
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		Sid = Ids.Num() > 0 ? Ids[0] : 0;
	}
	if (Sid <= 0)
	{
		PrintMessage(TEXT("ExoBaseAccess: no structure found (run ExoConDemo first)."), true, true);
		return;
	}
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::SetPlayerAccess);
	Req.A = Sid;
	Req.B = PlayerId;
	Req.C = Flags;
	Req.D = bAllow != 0 ? 1 : 0;
	Con->SendRequest(this, Req);
	UE_LOG(LogExoWorld, Log, TEXT("ExoBaseAccess: sent SetPlayerAccess structure=%d player=%d flags=%d allow=%d."), Sid, PlayerId, Flags, bAllow != 0 ? 1 : 0);
}

void AExoPlayerController::ExoBaseDismantle(int32 BlockIndex)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		PrintMessage(TEXT("ExoBaseDismantle: construction subsystem is not available."), true, true);
		return;
	}
	int32 Sid = 0;
	TArray<int32> Ids;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
	{
		if (Pair.Value.IsValid())
		{
			Ids.Add(Pair.Key);
		}
	}
	Ids.Sort();
	Sid = Ids.Num() > 0 ? Ids[0] : 0;
	const TSharedPtr<FExoStructure> S = Sid > 0 ? Con->FindStructure(Sid) : nullptr;
	if (!S.IsValid() || S->Blocks.Num() == 0)
	{
		PrintMessage(TEXT("ExoBaseDismantle: no structure found (run ExoConDemo first)."), true, true);
		return;
	}
	int32 Bid = BlockIndex;
	if (Bid < 0 || !S->Blocks.IsValidIndex(Bid))
	{
		Bid = S->Blocks.Num() - 1;
	}
	const FName DefId = S->Blocks[Bid].DefId;
	const int32 Progress = static_cast<int32>(S->Blocks[Bid].Progress);
	FExoConRequest Req;
	Req.Type = static_cast<uint8>(EExoConRequestType::RemoveBlock);
	Req.A = Sid;
	Req.B = Bid;
	Con->SendRequest(this, Req);
	const TSharedPtr<FExoStructure> After = Con->FindStructure(Sid);
	const bool bRemoved = !After.IsValid() || After->Blocks.Num() == S->Blocks.Num() - 1 || !After->Blocks.IsValidIndex(Bid) || After->Blocks[Bid].DefId != DefId;
	UE_LOG(LogExoWorld, Log, TEXT("ExoBaseDismantle: sent RemoveBlock structure=%d block=%d '%s' progress=%d -> removed=%d (blocks now %d)."),
		Sid, Bid, *DefId.ToString(), Progress, bRemoved ? 1 : 0, After.IsValid() ? After->Blocks.Num() : 0);
	PrintMessage(FString::Printf(TEXT("Dismantle %s (%d%%) -> removed=%d (see the refund lines in the log)"), *DefId.ToString(), Progress, bRemoved ? 1 : 0), true, !bRemoved);
}

void AExoPlayerController::ExoBaseUsePanel()
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con || !GetPawn())
	{
		PrintMessage(TEXT("ExoBaseUsePanel: construction subsystem or pawn is not available."), true, true);
		return;
	}
	ExoBlocks::EnsureInit();
	// First complete BasePanel block in the lowest structure id.
	TArray<int32> Ids;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
	{
		if (Pair.Value.IsValid())
		{
			Ids.Add(Pair.Key);
		}
	}
	Ids.Sort();
	int32 Sid = 0;
	int32 BIdx = INDEX_NONE;
	FVector Centre = FVector::ZeroVector;
	for (const int32 Id : Ids)
	{
		const TSharedPtr<FExoStructure> S = Con->FindStructure(Id);
		if (!S.IsValid())
		{
			continue;
		}
		for (int32 i = 0; i < S->Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S->Blocks[i];
			const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
			if (D && B.IsComplete() && D->Family == EExoBlockFamily::BasePanel)
			{
				Sid = Id;
				BIdx = i;
				const FIntVector Size = ExoBlocks::SizeCellsFor(*D, S->GridKind);
				Centre = S->OriginCm + S->Rotation.RotateVector((S->CellToLocalCm(B.Cell) + S->CellToLocalCm(B.Cell + Size)) * 0.5);
				break;
			}
		}
		if (BIdx != INDEX_NONE)
		{
			break;
		}
	}
	if (BIdx == INDEX_NONE)
	{
		PrintMessage(TEXT("ExoBaseUsePanel: no complete BasePanel block found (run ExoConDemo first)."), true, true);
		return;
	}
	// Stand 2.3 m in front of the panel on its -Y side at eye height and look straight at the block centre.
	const FVector Stand = Centre - FVector(0.0, 230.0, 68.0);
	const FRotator Face(0.0f, 90.0f, 0.0f); // looking along +Y
	TeleportLocalPawnTo(Stand, &Face);
	// The camera view point updates on the next frame: run the prompt check from TickBaseUsePanel a few frames later.
	bBaseUsePanelPending = true;
	BaseUsePanelTime = FPlatformTime::Seconds();
	BaseUsePanelStructureId = Sid;
	BaseUsePanelBlockIndex = BIdx;
	UE_LOG(LogExoWorld, Log, TEXT("ExoBaseUsePanel: teleported in front of base_panel structure=%d block=%d at (%.0f, %.0f, %.0f), checking the prompt next frame."),
		Sid, BIdx, Stand.X, Stand.Y, Stand.Z);
}

void AExoPlayerController::TickBaseUsePanel()
{
	if (!bBaseUsePanelPending)
	{
		return;
	}
	if (FPlatformTime::Seconds() - BaseUsePanelTime < 0.2)
	{
		return;
	}
	bBaseUsePanelPending = false;
	UExoUISubsystem* UI = UExoUISubsystem::Get(this);
	const FExoInteractionInfo Info = ExoInteraction::Compute(this);
	UE_LOG(LogExoWorld, Log, TEXT("ExoBaseUsePanel: prompt valid=%d kind=%d key='%s' action='%s' target='%s' sub='%s' structure=%d block=%d (expect structure=%d block=%d)."),
		Info.bValid ? 1 : 0, static_cast<int32>(Info.Kind), *Info.KeyLabel, *Info.Action, *Info.Target, *Info.SubTarget, Info.StructureId, Info.BlockIndex,
		BaseUsePanelStructureId, BaseUsePanelBlockIndex);
	// Verify the prompt on the expected block, then run the F-key path once.
	const bool bPromptOk = Info.bValid && Info.Kind == EExoInteractKind::UseBlock && Info.StructureId == BaseUsePanelStructureId && Info.BlockIndex == BaseUsePanelBlockIndex
		&& Info.KeyLabel == TEXT("F") && !Info.SubTarget.IsEmpty();
	const bool bExec = bPromptOk ? ExoInteraction::Execute(this) : false;
	bool bOpen = false;
	int32 OpenSid = 0;
	int32 OpenBlk = -1;
	if (UI)
	{
		bOpen = UI->IsBasePanelOpen();
		OpenSid = UI->GetBasePanelStructureId();
		OpenBlk = UI->GetBasePanelBlockIndex();
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoBaseUsePanel: %s execute=%d basePanelOpen=%d structure=%d block=%d (expect %d/%d)."),
		bPromptOk ? TEXT("PASS") : TEXT("FAIL"), bExec ? 1 : 0, bOpen ? 1 : 0, OpenSid, OpenBlk, BaseUsePanelStructureId, BaseUsePanelBlockIndex);
	PrintMessage(FString::Printf(TEXT("BasePanel prompt: [%s] %s — %s (%s) | F -> open=%d"), *Info.KeyLabel, *Info.Action, *Info.Target, *Info.SubTarget, bOpen ? 1 : 0), true, !bOpen);
}

void AExoPlayerController::ExoBaseSelfTest()
{
	TArray<FString> Pass;
	TArray<FString> Fail;
	ExoBase::SelfTests(Pass, Fail);
	for (const FString& Line : Pass)
	{
		UE_LOG(LogExoWorld, Display, TEXT("[PASS] Stage 5.2 base: %s"), *Line);
	}
	for (const FString& Line : Fail)
	{
		UE_LOG(LogExoWorld, Error, TEXT("[FAIL] Stage 5.2 base: %s"), *Line);
	}
	UE_LOG(LogExoWorld, Display, TEXT("Stage 5.2 base selftests: %d passed, %d failed"), Pass.Num(), Fail.Num());
	PrintMessage(FString::Printf(TEXT("Stage 5.2 base selftests: %d passed, %d failed"), Pass.Num(), Fail.Num()), true, Fail.Num() > 0);
}

// ============================================================================ Stage 5.4 QA: dynamic structures + pilot seat

void AExoPlayerController::ExoDynInfo()
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	const UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Con)
	{
		PrintMessage(TEXT("ExoDynInfo: construction subsystem is not available."), true, true);
		return;
	}
	int32 NumDynamic = 0;
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
	{
		const TSharedPtr<FExoStructure>& S = Pair.Value;
		if (!S.IsValid())
		{
			continue;
		}
		NumDynamic += S->bDynamic ? 1 : 0;
		const FVector Up = S->Rotation.RotateVector(FVector(0.0, 0.0, 1.0));
		const float TiltDeg = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(Up.Z), -1.0f, 1.0f)));
		const FBox Bounds = S->GetBoundsWorld();
		const FVector Centre = Bounds.IsValid ? Bounds.GetCenter() : S->OriginCm;
		float TerrainZ = 0.0f;
		bool bTerrain = false;
		if (Chunks && Chunks->IsWorldInitialized())
		{
			const float H = Chunks->GetTerrainHeightCm(static_cast<float>(Centre.X), static_cast<float>(Centre.Y));
			if (FMath::IsFinite(H))
			{
				TerrainZ = H;
				bTerrain = true;
			}
		}
		float WaterZ = 0.0f;
		bool bWater = false;
		if (Water && Water->IsWorldInitialized())
		{
			uint8 BodyType = 0;
			float Speed = 0.0f;
			bWater = Water->GetColumnSurface(static_cast<float>(Centre.X), static_cast<float>(Centre.Y), WaterZ, BodyType, Speed);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoDynInfo: struct #%d %s/%s mass=%.1f kg (blocks %.1f + items %.1f) CoM=(%.1f,%.1f,%.1f) buoyVol=%.0f cm3 sub=%.0f (%.1f%%) Fbuoy=%.1f Fgrav=%.1f Fnet=%.1f N vel=(%.1f,%.1f,%.1f) angVel=(%.1f,%.1f,%.1f) deg/s tilt=%.1f origin=(%.1f,%.1f,%.1f) terrainZ=%s%.1f waterZ=%s%.1f"),
			S->Id, S->bDynamic ? TEXT("DYNAMIC") : TEXT("static"), S->bGrounded ? TEXT("grounded") : TEXT("air/water"),
			S->TotalMassKg, S->BlockMassKg, S->InventoryMassKg, S->CenterOfMassLocalCm.X, S->CenterOfMassLocalCm.Y, S->CenterOfMassLocalCm.Z,
			S->BuoyancyVolumeCm3, S->SubmergedVolumeCm3, S->SubmergedFraction * 100.0f, S->BuoyancyForceN, S->GravityForceN, S->NetForceN,
			S->LinearVelocity.X, S->LinearVelocity.Y, S->LinearVelocity.Z, S->AngularVelocity.X, S->AngularVelocity.Y, S->AngularVelocity.Z, TiltDeg,
			S->OriginCm.X, S->OriginCm.Y, S->OriginCm.Z, bTerrain ? TEXT("") : TEXT("?"), TerrainZ, bWater ? TEXT("") : TEXT("?"), WaterZ);
	}
	PrintMessage(FString::Printf(TEXT("DynInfo: %d structure(s), %d dynamic (see log)"), Con->GetStructures().Num(), NumDynamic), true, false);
}

void AExoPlayerController::ExoDynTest(int32 Material, int32 bOverWater)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	APawn* LocalPawn = GetPawn();
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoDynTest: host/standalone only."), true, true);
		return;
	}
	if (!Con || !LocalPawn || !Chunks || !Chunks->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoDynTest: construction / chunk subsystem or pawn is not ready."), true, true);
		return;
	}
	const FVector PawnLoc = LocalPawn->GetActorLocation();
	const FVector Forward2D = FRotator(0.0f, GetControlRotation().Yaw, 0.0f).Vector();
	double OriginX = 0.0;
	double OriginY = 0.0;
	float BaseZ = 0.0f;
	bool bWaterSpot = false;
	if (bOverWater != 0 && Water && Water->IsWorldInitialized())
	{
		// Search snapped 1 m platform origins around the player. A water spot needs all 5 sampled columns of the 3x3
		// footprint (centre + 4 corner cell centres) to be wet so the platform floats without catching the bank.
		auto IsWet = [Water](double X, double Y, float& OutZ) -> bool
		{
			uint8 BodyType = 0;
			float Speed = 0.0f;
			return Water->GetColumnSurface(static_cast<float>(X), static_cast<float>(Y), OutZ, BodyType, Speed) && FMath::IsFinite(OutZ);
		};
		bool bFound = false;
		for (int32 Ring = 0; Ring <= 16 && !bFound; ++Ring)
		{
			const double R = 300.0 + Ring * 300.0;
			const int32 Samples = 16;
			for (int32 k = 0; k < Samples; ++k)
			{
				const double Ang = (2.0 * PI * k) / Samples;
				const double OX = FMath::RoundToDouble((PawnLoc.X + FMath::Cos(Ang) * R - 150.0) / 100.0) * 100.0;
				const double OY = FMath::RoundToDouble((PawnLoc.Y + FMath::Sin(Ang) * R - 150.0) / 100.0) * 100.0;
				float Z0 = 0.0f, Z1 = 0.0f, Z2 = 0.0f, Z3 = 0.0f, Z4 = 0.0f;
				if (IsWet(OX + 150.0, OY + 150.0, Z0) && IsWet(OX + 50.0, OY + 50.0, Z1) && IsWet(OX + 250.0, OY + 50.0, Z2)
					&& IsWet(OX + 50.0, OY + 250.0, Z3) && IsWet(OX + 250.0, OY + 250.0, Z4))
				{
					OriginX = OX;
					OriginY = OY;
					BaseZ = Z0;
					bWaterSpot = true;
					bFound = true;
					break;
				}
			}
		}
		if (!bFound)
		{
			// Fallback: first wet column up to ~90 m, platform centred on it.
			for (int32 Ring = 0; Ring <= 18 && !bFound; ++Ring)
			{
				const double R = 300.0 + Ring * 500.0;
				const int32 Samples = 12 + Ring * 4;
				for (int32 k = 0; k < Samples; ++k)
				{
					const double Ang = (2.0 * PI * k) / Samples;
					float Z = 0.0f;
					if (IsWet(PawnLoc.X + FMath::Cos(Ang) * R, PawnLoc.Y + FMath::Sin(Ang) * R, Z))
					{
						OriginX = FMath::RoundToDouble((PawnLoc.X + FMath::Cos(Ang) * R - 150.0) / 100.0) * 100.0;
						OriginY = FMath::RoundToDouble((PawnLoc.Y + FMath::Sin(Ang) * R - 150.0) / 100.0) * 100.0;
						BaseZ = Z;
						bWaterSpot = true;
						bFound = true;
						break;
					}
				}
			}
		}
		if (!bFound)
		{
			PrintMessage(TEXT("ExoDynTest: no water within ~90 m; placing above the ground instead."), true, false);
		}
	}
	if (!bWaterSpot)
	{
		const double TX = PawnLoc.X + Forward2D.X * 450.0;
		const double TY = PawnLoc.Y + Forward2D.Y * 450.0;
		OriginX = FMath::RoundToDouble((TX - 150.0) / 100.0) * 100.0;
		OriginY = FMath::RoundToDouble((TY - 150.0) / 100.0) * 100.0;
		BaseZ = Chunks->GetTerrainHeightCm(static_cast<float>(OriginX + 150.0), static_cast<float>(OriginY + 150.0));
	}
	// 3x3 platform 3 m above the base surface (terrain or water surface), snapped to the 1 m grid.
	const FVector Origin(OriginX, OriginY, FMath::CeilToDouble(static_cast<double>(BaseZ) + 300.0));
	const TSharedPtr<FExoStructure> S = Con->CreateStructureAuthoritative(Origin, FQuat::Identity, 0, PlayerState ? PlayerState->GetPlayerId() : 0);
	if (!S.IsValid())
	{
		PrintMessage(TEXT("ExoDynTest: failed to create the test structure."), true, true);
		return;
	}
	int32 Added = 0;
	for (int32 X = 0; X < 3; ++X)
	{
		for (int32 Y = 0; Y < 3; ++Y)
		{
			FName DefId(TEXT("wood_block"));
			if (Material == 1)
			{
				DefId = FName(TEXT("stone_block"));
			}
			else if (Material == 2)
			{
				DefId = ((X + Y) % 2 == 0) ? FName(TEXT("wood_block")) : FName(TEXT("stone_block"));
			}
			const FVector CellLoc = Origin + FVector(X * 100.0, Y * 100.0, 0.0);
			if (Con->AddBlockAuthoritative(*S, DefId, CellLoc, FQuat::Identity, 100) != INDEX_NONE)
			{
				++Added;
			}
		}
	}
	// Stand ~9 m to the side of the platform (terrain or just above the water surface), looking slightly below the spawn
	// point so both the drop and the resting/floating position (3 m lower) are in view.
	const FVector LookAt(Origin.X + 150.0, Origin.Y + 150.0, Origin.Z - 150.0);
	const FVector StandXY(Origin.X + 450.0, Origin.Y - 700.0, 0.0);
	float StandZ = Chunks->GetTerrainHeightCm(static_cast<float>(StandXY.X), static_cast<float>(StandXY.Y)) + 150.0f;
	if (Water && Water->IsWorldInitialized())
	{
		float SurfZ = 0.0f;
		uint8 BodyType = 0;
		float Speed = 0.0f;
		if (Water->GetColumnSurface(static_cast<float>(StandXY.X), static_cast<float>(StandXY.Y), SurfZ, BodyType, Speed))
		{
			StandZ = FMath::Max(StandZ, SurfZ + 160.0f);
		}
	}
	const FVector StandPos(StandXY.X, StandXY.Y, StandZ);
	FRotator Face = (LookAt - StandPos).Rotation();
	Face.Pitch = FMath::Clamp(Face.Pitch, -35.0f, 4.0f);
	Face.Roll = 0.0f;
	TeleportLocalPawnTo(StandPos, &Face);
	const TCHAR* MatName = Material == 1 ? TEXT("stone") : (Material == 2 ? TEXT("mixed") : TEXT("wood"));
	UE_LOG(LogExoWorld, Log, TEXT("ExoDynTest: created structure %d with %d block(s) (%s%s) at origin (%.0f, %.0f, %.0f), baseZ=%.1f."),
		S->Id, Added, MatName, bWaterSpot ? TEXT(" over water") : TEXT(" over terrain"), Origin.X, Origin.Y, Origin.Z, BaseZ);
	PrintMessage(FString::Printf(TEXT("DynTest: structure #%d %s%s (%d blocks) at Z=%.0f — run ExoDynInfo to watch it"), S->Id, MatName,
		bWaterSpot ? TEXT(" over water") : TEXT(""), Added, Origin.Z), true, Added < 9);
}

void AExoPlayerController::ExoPilotTest()
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	UWorld* World = GetWorld();
	UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	APawn* LocalPawn = GetPawn();
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoPilotTest: host/standalone only."), true, true);
		return;
	}
	if (!Con || !LocalPawn || !Chunks || !Chunks->IsWorldInitialized())
	{
		PrintMessage(TEXT("ExoPilotTest: construction / chunk subsystem or pawn is not ready."), true, true);
		return;
	}
	if (!ExoBlocks::Find(FName(TEXT("pilot_seat"))))
	{
		PrintMessage(TEXT("ExoPilotTest: block definition 'pilot_seat' is not registered."), true, true);
		return;
	}
	const FVector PawnLoc = LocalPawn->GetActorLocation();
	const FVector Forward2D = FRotator(0.0f, GetControlRotation().Yaw, 0.0f).Vector();
	const double TX = PawnLoc.X + Forward2D.X * 500.0;
	const double TY = PawnLoc.Y + Forward2D.Y * 500.0;
	const float GroundZ = Chunks->GetTerrainHeightCm(static_cast<float>(TX), static_cast<float>(TY));
	const FVector Origin(FMath::RoundToDouble(TX / 100.0) * 100.0, FMath::RoundToDouble(TY / 100.0) * 100.0, FMath::CeilToDouble(static_cast<double>(GroundZ) + 300.0));
	const TSharedPtr<FExoStructure> S = Con->CreateStructureAuthoritative(Origin, FQuat::Identity, 0, PlayerState ? PlayerState->GetPlayerId() : 0);
	if (!S.IsValid())
	{
		PrintMessage(TEXT("ExoPilotTest: failed to create the test structure."), true, true);
		return;
	}
	int32 Added = 0;
	for (int32 X = 0; X < 3; ++X)
	{
		for (int32 Y = 0; Y < 3; ++Y)
		{
			if (Con->AddBlockAuthoritative(*S, FName(TEXT("wood_block")), Origin + FVector(X * 100.0, Y * 100.0, 0.0), FQuat::Identity, 100) != INDEX_NONE)
			{
				++Added;
			}
		}
	}
	const int32 SeatIdx = Con->AddBlockAuthoritative(*S, FName(TEXT("pilot_seat")), Origin + FVector(100.0, 100.0, 100.0), FQuat::Identity, 100);
	if (SeatIdx == INDEX_NONE)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotTest: pilot_seat placement failed on structure %d."), S->Id);
	}
	// Stand ~3.6 m from the platform centre on the terrain, facing it (inside the 500 cm seat reach once it has landed).
	const FVector LookAt = Origin + FVector(150.0, 150.0, 100.0);
	const FVector StandXY(Origin.X + 300.0, Origin.Y - 180.0, 0.0);
	const FVector StandPos(StandXY.X, StandXY.Y, Chunks->GetTerrainHeightCm(static_cast<float>(StandXY.X), static_cast<float>(StandXY.Y)) + 140.0f);
	FRotator Face = (LookAt - StandPos).Rotation();
	Face.Pitch = FMath::Clamp(Face.Pitch, -35.0f, 10.0f);
	Face.Roll = 0.0f;
	TeleportLocalPawnTo(StandPos, &Face);
	UE_LOG(LogExoWorld, Log, TEXT("ExoPilotTest: created structure %d with %d blocks + pilot_seat block=%d at origin (%.0f, %.0f, %.0f)."), S->Id, Added, SeatIdx, Origin.X, Origin.Y, Origin.Z);
	PrintMessage(FString::Printf(TEXT("PilotTest: structure #%d, pilot_seat block=%d — wait for the platform to land, then ExoSitSeat %d %d"), S->Id, SeatIdx, S->Id, SeatIdx), true, SeatIdx == INDEX_NONE);
}

void AExoPlayerController::ExoSitSeat(int32 StructureId, int32 BlockIndex)
{
	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	if (!Con)
	{
		PrintMessage(TEXT("ExoSitSeat: construction subsystem is not available."), true, true);
		return;
	}
	if (IsSeated())
	{
		PrintMessage(TEXT("ExoSitSeat: already seated."), true, false);
		return;
	}
	ExoBlocks::EnsureInit();
	int32 Sid = StructureId;
	int32 Bid = BlockIndex;
	if (Sid <= 0 || Bid < 0)
	{
		Sid = 0;
		Bid = INDEX_NONE;
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		for (const int32 Id : Ids)
		{
			const TSharedPtr<FExoStructure> S = Con->FindStructure(Id);
			if (!S.IsValid())
			{
				continue;
			}
			for (int32 i = 0; i < S->Blocks.Num(); ++i)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(S->Blocks[i].DefId);
				if (Def && Def->Family == EExoBlockFamily::PilotSeat && S->Blocks[i].IsComplete())
				{
					Sid = Id;
					Bid = i;
					break;
				}
			}
			if (Bid != INDEX_NONE)
			{
				break;
			}
		}
	}
	if (Sid <= 0 || Bid == INDEX_NONE || Bid < 0)
	{
		PrintMessage(TEXT("ExoSitSeat: no complete pilot_seat block found (run ExoPilotTest first)."), true, true);
		return;
	}
	RequestSitSeat(Sid, Bid, true);
	UE_LOG(LogExoWorld, Log, TEXT("ExoSitSeat: requested structure=%d block=%d (authority=%d, seated=%d)."), Sid, Bid, HasAuthority() ? 1 : 0, IsSeated() ? 1 : 0);
}

void AExoPlayerController::ExoStandUp()
{
	if (!IsSeated())
	{
		PrintMessage(TEXT("ExoStandUp: not seated."), true, false);
		return;
	}
	RequestSitSeat(SeatedStructureId, SeatedBlockIndex, false);
	UE_LOG(LogExoWorld, Log, TEXT("ExoStandUp: requested stand-up from structure=%d block=%d (seated=%d)."), SeatedStructureId, SeatedBlockIndex, IsSeated() ? 1 : 0);
}

void AExoPlayerController::ExoLooseRocksInfo()
{
	UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this);
	if (!Rocks)
	{
		PrintMessage(TEXT("ExoLooseRocksInfo: loose rock subsystem is not available."), true, true);
		return;
	}
	const FExoLooseRockStats S = Rocks->GetStats();
	UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksInfo: seed=%u auth=%d init=%d focus=(%.0f, %.0f) chunks=%d pending=%d rocks=%d instances=%d picked=%d highlight=%d stoneGranted=%d syncComplete=%d eventsReceived=%d"),
		S.Seed, S.bAuthoritative ? 1 : 0, S.bInitialized ? 1 : 0, S.FocusCm.X, S.FocusCm.Y, S.LoadedChunks, S.PendingChunks, S.LoadedRocks, S.VisibleInstances,
		S.PickedCount, S.HighlightRockId, S.StoneGrantedTotal, IsRockSyncComplete() ? 1 : 0, RockEventsReceived);
	FVector RefPos = S.FocusCm;
	if (APawn* LocalPawn = GetPawn())
	{
		FVector ViewLoc = LocalPawn->GetActorLocation();
		FRotator ViewRot = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLoc, ViewRot);
		RefPos = ViewLoc;
	}
	// Nearest 5 loaded, unpicked rocks to the local camera (QA / debugging aid).
	TArray<FExoLooseRockGen> Nearest;
	TArray<float> NearestDist;
	Rocks->CollectNearestRocks(RefPos, 3000.0f, 5, Nearest, NearestDist);
	for (int32 J = 0; J < Nearest.Num(); ++J)
	{
		UE_LOG(LogExoWorld, Log, TEXT("  rock #%d: id=%d variant=%d source=%d loc=(%.0f, %.0f, %.0f) scale=%.2f yaw=%.0f dist=%.0f cm stone=%d"),
			J, Nearest[J].Id, static_cast<int32>(Nearest[J].Variant), static_cast<int32>(Nearest[J].Source),
			Nearest[J].LocationCm.X, Nearest[J].LocationCm.Y, Nearest[J].LocationCm.Z, Nearest[J].Scale, Nearest[J].YawDeg, NearestDist[J], ExoLooseRocks::PickAmountFor(Nearest[J].Id));
	}
	PrintMessage(FString::Printf(TEXT("LooseRocks: %d loaded in %d chunk(s) (%d inst, %d pending) | picked %d | highlight %d | stone granted %d | sync %s"),
		S.LoadedRocks, S.LoadedChunks, S.VisibleInstances, S.PendingChunks, S.PickedCount, S.HighlightRockId, S.StoneGrantedTotal, IsRockSyncComplete() ? TEXT("OK") : TEXT("pending")), true, !S.bInitialized);
}

void AExoPlayerController::ExoLooseRocksTest(int32 RockIndex)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoLooseRocksTest: host/standalone only (run it on the host)."), true, true);
		return;
	}
	if (bRockTestActive || bRockTestPending)
	{
		bRockTestActive = false;
		bRockTestPending = false;
		PrintMessage(TEXT("ExoLooseRocksTest: cancelled."), true, false);
		return;
	}
	bRockTestPending = true;
	bRockTestActive = false;
	bRockTestExecOk = false;
	RockTestState = 0;
	RockTestRockId = 0;
	RockTestRequestedIndex = FMath::Max(0, RockIndex);
	RockTestStartRealTime = FPlatformTime::Seconds();
	bRockTestAutoChecked = true;
	UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksTest: scheduled (waiting for the world and the first loose rocks)..."));
	PrintMessage(TEXT("ExoLooseRocksTest: starting..."), true, false);
}

void AExoPlayerController::TickRockTest()
{
	if (!bRockTestAutoChecked)
	{
		bRockTestAutoChecked = true;
		if (HasAuthority() && FParse::Param(FCommandLine::Get(), TEXT("ExoLooseRocksTest")))
		{
			int32 RequestedIndex = -1;
			FParse::Value(FCommandLine::Get(), TEXT("ExoLooseRocksTestIndex="), RequestedIndex);
			ExoLooseRocksTest(RequestedIndex);
		}
	}
	if (!bRockTestPending && !bRockTestActive)
	{
		return;
	}
	const double NowReal = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(this);
	UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	APawn* LocalPawn = GetPawn();
	AExoWorldManager* Manager = GetWorldManager();
	if (NowReal - RockTestStartRealTime > 70.0)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoLooseRocksTest: FAIL timeout (state %d, rock id=%d)."), RockTestState, RockTestRockId);
		PrintMessage(TEXT("ExoLooseRocksTest: FAIL - timeout."), true, true);
		bRockTestPending = false;
		bRockTestActive = false;
		return;
	}

	if (bRockTestPending)
	{
		// Warm-up: let terrain / vegetation / textures / shaders finish streaming first, so the QA screenshots
		// show the fully rendered scene (and the highlight material is compiled) instead of the load screen.
		if (NowReal - RockTestStartRealTime < 15.0)
		{
			return;
		}
		if (!World || !Rocks || !Rocks->IsWorldInitialized() || !Chunks || !LocalPawn || !Manager || !Manager->IsWorldReady())
		{
			return;
		}
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLoc, ViewRot);
		TArray<FExoLooseRockGen> Nearest;
		TArray<float> NearestDists;
		Rocks->CollectNearestRocks(ViewLoc, 4000.0f, 12, Nearest, NearestDists);
		if (Nearest.Num() == 0)
		{
			return; // chunks / rocks still streaming in
		}
		const int32 PickIdx = FMath::Clamp(RockTestRequestedIndex, 0, Nearest.Num() - 1);
		const FExoLooseRockGen Rock = Nearest[PickIdx];
		const float Dist = NearestDists[PickIdx];
		// Stand 170 cm from the rock on the side that faces the player's current position; capsule half-height is 90 cm,
		// so ground + 93 cm is the normal standing pose (eye ~ ground + 158 cm).
		FVector Dir = ViewLoc - Rock.CenterCm;
		Dir.Z = 0.0;
		if (!Dir.Normalize())
		{
			Dir = FVector(1.0, 0.0, 0.0);
		}
		const double StandX = Rock.CenterCm.X + Dir.X * 170.0;
		const double StandY = Rock.CenterCm.Y + Dir.Y * 170.0;
		const float GroundZ = Chunks->GetTerrainHeightCm(static_cast<float>(StandX), static_cast<float>(StandY));
		const FVector Stand(StandX, StandY, static_cast<double>(GroundZ) + 93.0);
		TeleportLocalPawnTo(Stand, nullptr);
		RockTestRockId = Rock.Id;
		RockTestRockCenter = Rock.CenterCm;
		RockTestStoneBefore = Inventory ? Inventory->CountItem(FName(TEXT("stone"))) : 0;
		bRockTestPending = false;
		bRockTestActive = true;
		RockTestState = 1;
		RockTestNextTime = NowReal + 0.6;
		UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksTest: target rock #%d (index %d of %d) id=%d variant=%d source=%d at (%.0f, %.0f, %.0f) (%.0f cm from the old view); standing 170 cm away at (%.0f, %.0f, %.0f)."),
			PickIdx, PickIdx, Nearest.Num(), Rock.Id, static_cast<int32>(Rock.Variant), static_cast<int32>(Rock.Source), Rock.CenterCm.X, Rock.CenterCm.Y, Rock.CenterCm.Z, Dist, Stand.X, Stand.Y, Stand.Z);
		return;
	}

	if (RockTestState == 1)
	{
		// Aim the camera at the rock centre (control rotation drives the first-person camera).
		if (NowReal < RockTestNextTime)
		{
			return;
		}
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLoc, ViewRot);
		const FVector To = RockTestRockCenter - ViewLoc;
		if (LocalPawn)
		{
			LocalPawn->SetActorRotation(FRotator(0.0, To.Rotation().Yaw, 0.0));
		}
		SetControlRotation(To.Rotation());
		// Bare-rock window: the rock is centred but no highlight / prompt is shown yet (QA screenshot
		// "rocks on the ground": stage51_rocks_on_ground.png).
		UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksTest: PEEK - aimed at rock %d without highlight (bare rock, stone=%d)."),
			RockTestRockId, Inventory ? Inventory->CountItem(FName(TEXT("stone"))) : 0);
		RockTestState = 2;
		RockTestNextTime = NowReal + 2.8;
		return;
	}

	if (RockTestState == 2)
	{
		// Prompt + highlight check through the real interaction query (also drives the highlight shell).
		if (NowReal < RockTestNextTime)
		{
			return;
		}
		const FExoInteractionInfo Info = ExoInteraction::Compute(this);
		const int32 HighlightId = Rocks ? Rocks->GetHighlightRockId() : 0;
		const bool bHighlightVisible = Rocks && Rocks->GetWorldActor() && Rocks->GetWorldActor()->IsHighlightVisible();
		const bool bPromptOk = Info.bValid && Info.Kind == EExoInteractKind::PickRock && Info.TargetId == static_cast<uint64>(RockTestRockId)
			&& Info.KeyLabel == TEXT("F") && !Info.Action.IsEmpty() && !Info.Target.IsEmpty();
		const bool bHighlightOk = HighlightId == RockTestRockId && bHighlightVisible;
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLoc, ViewRot);
		UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksTest: AIM %s - prompt valid=%d kind=%d key='%s' action='%s' target='%s' sub='%s' targetId=%llu (want %d); highlight rock=%d visible=%d; view=(%.0f, %.0f, %.0f) rock=(%.0f, %.0f, %.0f) dist=%.0f cm."),
			(bPromptOk && bHighlightOk) ? TEXT("OK") : TEXT("MISMATCH"), Info.bValid ? 1 : 0, static_cast<int32>(Info.Kind), *Info.KeyLabel, *Info.Action, *Info.Target, *Info.SubTarget,
			static_cast<unsigned long long>(Info.TargetId), RockTestRockId, HighlightId, bHighlightVisible ? 1 : 0,
			ViewLoc.X, ViewLoc.Y, ViewLoc.Z, RockTestRockCenter.X, RockTestRockCenter.Y, RockTestRockCenter.Z, FVector::Dist(ViewLoc, RockTestRockCenter));
		// Keep the aim steady while the screenshot window is open (~4 s).
		SetControlRotation((RockTestRockCenter - ViewLoc).Rotation());
		RockTestState = 3;
		RockTestNextTime = NowReal + 4.0;
		return;
	}

	if (RockTestState == 3)
	{
		// Press F through the real interaction pipeline.
		if (NowReal < RockTestNextTime)
		{
			return;
		}
		// Refresh the camera aim (the pawn may have settled a few cm) and snapshot the stone count right before the pick.
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLoc, ViewRot);
		SetControlRotation((RockTestRockCenter - ViewLoc).Rotation());
		RockTestStoneBefore = Inventory ? Inventory->CountItem(FName(TEXT("stone"))) : 0;
		bRockTestExecOk = ExoInteraction::Execute(this);
		RockTestState = 4;
		RockTestNextTime = NowReal + 1.5; // > 1 s persistence throttle so rocks.exost is written before the check
		UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksTest: EXECUTE (F) -> %s (rock id=%d, stone before=%d)."), bRockTestExecOk ? TEXT("executed") : TEXT("returned false"), RockTestRockId, RockTestStoneBefore);
		return;
	}

	if (RockTestState == 4)
	{
		if (NowReal < RockTestNextTime)
		{
			return;
		}
		const int32 Amount = ExoLooseRocks::PickAmountFor(RockTestRockId);
		const int32 StoneAfter = Inventory ? Inventory->CountItem(FName(TEXT("stone"))) : 0;
		const bool bStillAvailable = Rocks ? Rocks->IsRockAvailable(RockTestRockId) : true;
		const bool bPicked = Rocks && Rocks->IsPicked(RockTestRockId);
		const int32 HighlightId = Rocks ? Rocks->GetHighlightRockId() : -1;
		const bool bHighlightHidden = HighlightId == 0;
		const bool bGrant = StoneAfter == RockTestStoneBefore + Amount;
		const FString Slot = Manager ? Manager->GetSaveSlot() : FString();
		const FString SavePath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), Slot, ExoLooseRockPersistence::FileName());
		const bool bSaved = !Slot.IsEmpty() && FPaths::FileExists(SavePath);
		const bool bPass = bRockTestExecOk && bPicked && !bStillAvailable && bHighlightHidden && bGrant && bSaved;
		UE_LOG(LogExoWorld, Log, TEXT("ExoLooseRocksTest: %s - rock %d picked=%d stillAvailable=%d highlight=%d stone %d -> %d (expected +%d, granted=%d) pickedCount=%d savedFile=%d (%s)."),
			bPass ? TEXT("PASS") : TEXT("FAIL"), RockTestRockId, bPicked ? 1 : 0, bStillAvailable ? 1 : 0, HighlightId, RockTestStoneBefore, StoneAfter,
			Amount, bGrant ? 1 : 0, Rocks ? Rocks->NumPickedRocks() : -1, bSaved ? 1 : 0, *SavePath);
		PrintMessage(FString::Printf(TEXT("ExoLooseRocksTest: %s - rock %d %s, stone %d -> %d (+%d), saved=%d"), bPass ? TEXT("PASS") : TEXT("FAIL"), RockTestRockId, bPass ? TEXT("picked") : TEXT("not picked"), RockTestStoneBefore, StoneAfter, Amount, bSaved ? 1 : 0), true, !bPass);
		bRockTestActive = false;
	}
}

void AExoPlayerController::ExoHelp()
{
	const TCHAR* Lines[] = {
		TEXT("ExoWorld console commands:"),
		TEXT("  ExoSeed <n>        regenerate world with seed n (standalone/listen host)"),
		TEXT("  ExoResetWorld <n>  regenerate world with seed n and wipe that seed's save (standalone)"),
		TEXT("  ExoSave            flush dirty chunk deltas (host)"),
		TEXT("  ExoDig <radius>    immediate spherical dig at the camera hit, radius 50..300"),
		TEXT("  ExoRaise [r] [stacks] [step]  host: stack soil fill spheres at the aim point (default 220, 2, 55)"),
		TEXT("  ExoTool <0..3>     select mining tool (switches to mining mode)"),
		TEXT("  ExoDebugView <0..9> 0 off, 1 bounds, 2 LOD, 3 material, 4 SDF, 5 collision, 6 instability, 7 ore, 8 vegetation, 9 water"),
		TEXT("  ExoTeleport <x> <y> teleport to terrain surface at world X Y"),
		TEXT("  ExoSetTime <hour>  cosmetic time of day 0..24"),
		TEXT("  ExoWind <dirDeg> <strength>  wind override (strength < 0 clears; 0 = +X, 90 = +Y)"),
		TEXT("  ExoVegDensity <tree> <shrub> <grass>  runtime density thinning 0..1"),
		TEXT("  ExoFellNearest [fallYaw]  host: fell nearest tree within 40 m (default: away from view)"),
		TEXT("  ExoVegInfo         log vegetation statistics and show a summary toast"),
		TEXT("  ExoAxeTest         host QA: chop the nearest tree with real axe hits until it falls, log PASS/FAIL"),
		TEXT("  ExoWaterInfo       log water stats (cells, regions, mass ledger, sim ms, pending events)"),
		TEXT("  ExoWaterFill       host: inject 2 m3 of water in r=250 cm at the camera aim point"),
		TEXT("  ExoWaterDrain      host: drain all water in r=250 cm at the camera aim point"),
		TEXT("  ExoWaterDam [r]    host: raise a real soil dam (3 fill spheres, r=220 default) at the aim point"),
		TEXT("  ExoWaterUndam [r]  host: dig out the soil dam at the aim point (3 sphere digs, r=260 default)"),
		TEXT("  ExoWaterBarrier [r]    host debug: pure water-barrier cells (no terrain) r=200 default at the aim point"),
		TEXT("  ExoWaterUnbarrier [r]  host debug: remove pure water-barrier cells r=250 default at the aim point"),
		TEXT("  ExoWaterGravity <0|1>  toggle gravity in the local water simulation"),
		TEXT("  ExoWaterSpeed <scale>  water simulation speed scale 0.05..8.0"),
		TEXT("  ExoWaterMass       log the mass ledger and the conservation check"),
		TEXT("  ExoWaterForce      run 20 water simulation steps immediately"),
		TEXT("  ExoWaterProbe [densityKgM3]  host: spawn a water probe at the aim point (default 1000 = water)"),
		TEXT("  ExoWaterTest       host QA: log water diagnostic + scripted scenario instructions"),
		TEXT("  ExoWaterLake       teleport to the shore of the nearest baseline lake"),
		TEXT("  ExoWaterRiver      teleport to the nearest baseline river/stream within 200 m"),
		TEXT("  ExoWaterWaterfall  teleport to the nearest baseline waterfall (player/spawn scan), facing the fall"),
		TEXT("  ExoConDemo         host QA: build the Stage 5 demo base (walls, floor, solar, batteries, container, refiner, assembler, pipes)"),
		TEXT("  ExoConInfo         log all structures: blocks, machine states, power totals and inventories"),
		TEXT("  ExoConPanel [sid] [block]  QA: open the control panel (<0 auto = first functional block, 0 closes)"),
		TEXT("  ExoConBuild <blockId>  QA: enter build mode with a block (empty / 'none' leaves build mode)"),
		TEXT("  ExoBaseInfo [sid]  log the Stage 5.2 base summary: blocks, weight, energy, storages, respawn point, permissions"),
		TEXT("  ExoKill            QA: kill the local player (Health = 0) -> spawn select screen"),
		TEXT("  ExoGamemode <0..3> host QA: 0 survival, 1 creative (free instant building + double-tap Space flight), 2 adventure (no building/digging), 3 spectator (noclip flight, no building)"),
		TEXT("  ExoGamemodeStatus  log the gamemode, flight state and pawn location"),
		TEXT("  ExoDigRequest [r]  QA: spherical dig at the camera hit through the real RequestDig path (gamemode + protection checks apply)"),
		TEXT("  ExoRespawn [sid]   QA: respawn while dead (-1 = world start, >= 1 = base id with a respawn point)"),
		TEXT("  ExoBaseSetRespawn [sid] [0|1]  QA: add/remove the base respawn point through SetRespawnPoint"),
		TEXT("  ExoBaseAccess [sid] <playerId> <flags> <0|1>  QA: grant/revoke use(1)/build(2) through SetPlayerAccess"),
		TEXT("  ExoBaseSelfTest    QA: run the Stage 5.2 base selftests (permissions, protection, respawn, queue, item transfer, summary, persistence, rotor, refund)"),
		TEXT("  ExoBaseUsePanel    QA: aim at the first BasePanel block, log the F prompt and open the base panel through ExoInteraction::Execute"),
		TEXT("  ExoBaseDismantle [blockIndex]  QA: send a RemoveBlock request (RMB mallet dismantle) and log the material refund"),
		TEXT("  ExoDynInfo         log every structure's dynamic state: grounded/dynamic, masses, CoM, buoyancy, submerged fraction, forces, velocities"),
		TEXT("  ExoDynTest [0 wood|1 stone|2 mixed] [0 ground|1 over water]  host QA: spawn a 3x3 platform 3 m above the ground/water (becomes dynamic)"),
		TEXT("  ExoPilotTest       host QA: spawn a 3x3 platform with a completed pilot_seat block near the player"),
		TEXT("  ExoSitSeat [sid] [block]  QA: sit in a pilot seat (default: first complete pilot_seat block) -> opens the pilot panel"),
		TEXT("  ExoStandUp         QA: stand up from the pilot seat"),
		TEXT("  ExoLooseRocksInfo  log loose rock stats (chunks, rocks, instances, picked, highlight, sync) and nearest rocks"),
		TEXT("  ExoLooseRocksTest  host QA: aim at the nearest loose rock (highlight + prompt), press F, verify removal + stone grant + save"),
	};
	for (const TCHAR* Line : Lines)
	{
		UE_LOG(LogExoWorld, Log, TEXT("%s"), Line);
	}
	if (IsLocalController())
	{
		ShowToast(TEXT("Exo* commands written to the log: ExoSeed, ExoSave, ExoDig, ExoRaise, ExoWind, ExoVegInfo, ExoWaterInfo, ExoWaterLake, ExoWaterRiver, ExoWaterWaterfall"), 4.0f);
	}
}

// ============================================================================ Stage 5.5 gamemode system (Agent COMMANDS)
//
// Gamemode (replicated uint8, 0 Survival default / 1 Creative / 2 Adventure / 3 Spectator):
//  - Server authority: SetGamemodeServer() clamps + applies side effects + replicates to the owner (and to every
//    connection; the controller is only relevant to its owner so in practice it reaches the owning client).
//  - Creative: building is free + instant (Construction subsystem checks IsCreative()), survival stats do not drain
//    and damage is ignored (UExoProfileComponent checks this controller), double-tap Space toggles flight
//    (MOVE_Flying + gravity 0 + velocity driven from WASD/Space/Ctrl in PlayerTick).
//  - Adventure: server rejects PlaceBlock / UpgradeBlock / RemoveBlock / terrain RequestDig with a throttled toast +
//    chat notice (Client_NotifyGamemodeDenied).
//  - Spectator: always flying, pawn collision disabled (noclip), building / digging rejected.
//  - /kill still works in every mode (profile Server_Kill bypasses the damage immunity).

namespace ExoGamemodePrivate
{
	constexpr double GDoubleTapSeconds = 0.35;
	constexpr float GFlySpeedCmS = 800.0f;
	constexpr float GFlySprintSpeedCmS = 1600.0f;
	constexpr float GFlyMaxFlySpeedCmS = 1800.0f;
	constexpr float GFallbackGravityScale = 1.0f;
	constexpr float GFallbackMaxFlySpeed = 600.0f;

	const TCHAR* LogName(uint8 Mode)
	{
		switch (Mode)
		{
		case 1: return TEXT("creative");
		case 2: return TEXT("adventure");
		case 3: return TEXT("spectator");
		default: return TEXT("survival");
		}
	}
}

void AExoPlayerController::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoPlayerController, Gamemode);
}

FString AExoPlayerController::GetGamemodeDisplayName(uint8 InMode)
{
	switch (InMode)
	{
	case 1: return EXOLOC("Творческий (Creative)", "Creative");
	case 2: return EXOLOC("Приключение (Adventure)", "Adventure");
	case 3: return EXOLOC("Наблюдатель (Spectator)", "Spectator");
	default: return EXOLOC("Выживание (Survival)", "Survival");
	}
}

bool AExoPlayerController::ParseGamemode(const FString& In, uint8& OutMode)
{
	const FString S = In.TrimStartAndEnd().ToLower();
	if (S.IsEmpty())
	{
		return false;
	}
	if (S == TEXT("0") || S == TEXT("survival") || S == TEXT("выживание"))
	{
		OutMode = 0;
		return true;
	}
	if (S == TEXT("1") || S == TEXT("creative") || S == TEXT("творческий") || S == TEXT("креатив"))
	{
		OutMode = 1;
		return true;
	}
	if (S == TEXT("2") || S == TEXT("adventure") || S == TEXT("приключение"))
	{
		OutMode = 2;
		return true;
	}
	if (S == TEXT("3") || S == TEXT("spectator") || S == TEXT("наблюдатель") || S == TEXT("спектатор"))
	{
		OutMode = 3;
		return true;
	}
	return false;
}

void AExoPlayerController::SetGamemodeServer(uint8 NewMode)
{
	if (!HasAuthority())
	{
		UE_LOG(LogExoWorld, Verbose, TEXT("Gamemode: SetGamemodeServer ignored on non-authority %s."), *GetName());
		return;
	}
	if (NewMode > 3)
	{
		NewMode = 0;
	}
	const uint8 OldMode = Gamemode;
	Gamemode = NewMode;
	UE_LOG(LogExoWorld, Log, TEXT("Gamemode: %s %s (%d) -> %s (%d)."), *GetName(),
		ExoGamemodePrivate::LogName(OldMode), static_cast<int32>(OldMode), ExoGamemodePrivate::LogName(NewMode), static_cast<int32>(NewMode));

	if (IsLocalController())
	{
		// Standalone / listen host: OnRep does not fire on the authority, so apply the local side effects directly.
		ApplyLocalGamemodeEffects();
		UpdateGamemodeFlight(0.0f);
		// Stage 5.6 hotfix: a mode switch refresh must never chain into the double-tap toggle.
		LastSpaceTapTime = -100.0;
	}
	else
	{
		// Remote client proxy on the server: the creative flight toggle is always off until the client asks for it.
		bCreativeFlying = false;
		ApplyServerPawnGamemodeMode();
	}
}

void AExoPlayerController::OnRep_Gamemode()
{
	if (Gamemode > 3)
	{
		Gamemode = 0;
	}
	if (!IsLocalController())
	{
		return;
	}
	ApplyLocalGamemodeEffects();
	UpdateGamemodeFlight(0.0f);
	// Stage 5.6 hotfix: a replication refresh must never chain into the double-tap toggle.
	LastSpaceTapTime = -100.0;
}

void AExoPlayerController::SetSpectatorNoClipLocal(bool bDisable)
{
	if (bSpectatorNoClip == bDisable)
	{
		return;
	}
	bSpectatorNoClip = bDisable;
	if (APawn* P = GetPawn())
	{
		P->SetActorEnableCollision(!bDisable);
	}
	UE_LOG(LogExoWorld, Log, TEXT("Spectator: noclip collision %s (%s)."), bDisable ? TEXT("OFF") : TEXT("ON"), *GetName());
}

void AExoPlayerController::ApplyLocalGamemodeEffects()
{
	if (!IsLocalController())
	{
		return;
	}
	const uint8 Mode = (Gamemode <= 3) ? Gamemode : 0;
	const bool bFirstApply = (LastLocalGamemode == 0xFF);
	const bool bAnnounce = (!bFirstApply && LastLocalGamemode != Mode);
	LastLocalGamemode = Mode;

	if (Mode == 3)
	{
		bCreativeFlying = false;
		SetSpectatorNoClipLocal(true);
	}
	else
	{
		// Leaving Spectator: restore collision (noclip off).
		SetSpectatorNoClipLocal(false);
		if (Mode != 1)
		{
			bCreativeFlying = false;
		}
	}

	if (bAnnounce)
	{
		if (Mode == 1)
		{
			ShowToast(EXOLOC("Творческий режим: стройка бесплатна и мгновенна, дважды Space — полёт", "Creative mode: free instant building, double-tap Space to fly"), 3.0f);
		}
		else if (Mode == 2)
		{
			ShowToast(EXOLOC("Приключение: строительство и копание запрещены", "Adventure mode: building and digging disabled"), 3.0f);
		}
		else if (Mode == 3)
		{
			ShowToast(EXOLOC("Наблюдатель: полёт сквозь блоки, строительство запрещено", "Spectator mode: noclip flight, building disabled"), 3.0f);
		}
		else
		{
			ShowToast(EXOLOC("Режим выживания", "Survival mode"), 3.0f);
		}
	}
}

void AExoPlayerController::ApplyServerPawnGamemodeMode()
{
	if (!HasAuthority() || IsLocalController())
	{
		return;
	}
	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn());
	UCharacterMovementComponent* Move = Char ? Char->GetCharacterMovement() : nullptr;
	if (!Char || !Move)
	{
		return;
	}
	const bool bDeadNow = bDead || (Profile && Profile->IsDead());
	const bool bSeatedNow = bSeated;
	const bool bWantFlight = !bDeadNow && !bSeatedNow && (IsSpectator() || (IsCreative() && bCreativeFlying));

	// Spectator noclip on the proxy pawn (the owning client disables collision locally as well).
	const bool bWantNoClip = IsSpectator();
	if (bWantNoClip != bServerPawnNoClipApplied)
	{
		bServerPawnNoClipApplied = bWantNoClip;
		Char->SetActorEnableCollision(!bWantNoClip);
	}

	if (bWantFlight)
	{
		Move->GravityScale = 0.0f;
		Move->BrakingDecelerationFlying = 0.0f;
		Move->MaxFlySpeed = ExoGamemodePrivate::GFlyMaxFlySpeedCmS;
		if (Move->MovementMode != MOVE_Flying)
		{
			Move->SetMovementMode(MOVE_Flying);
		}
		bServerPawnFlightApplied = true;
	}
	else if (bServerPawnFlightApplied)
	{
		bServerPawnFlightApplied = false;
		if (!bWantNoClip)
		{
			Move->GravityScale = 1.0f;
			if (Move->MovementMode == MOVE_Flying)
			{
				Move->SetMovementMode(MOVE_Falling);
			}
		}
	}
}

void AExoPlayerController::Server_SetCreativeFlying_Implementation(bool bFly)
{
	if (!HasAuthority())
	{
		return;
	}
	if (!IsCreative() || bDead)
	{
		bFly = false;
	}
	if (bCreativeFlying != bFly)
	{
		bCreativeFlying = bFly;
		UE_LOG(LogExoWorld, Log, TEXT("Creative flight %s (server proxy %s)."), bFly ? TEXT("ON") : TEXT("OFF"), *GetName());
	}
	ApplyServerPawnGamemodeMode();
}

void AExoPlayerController::ToggleCreativeFlight()
{
	if (!IsLocalController() || !IsCreative() || bInCreativeFlightToggle)
	{
		return;
	}
	bCreativeFlying = !bCreativeFlying;
	// Stage 5.6 hotfix (EXCEPTION_STACK_OVERFLOW on creative double-tap Space):
	//  - clear the double-tap window BEFORE the refresh so the still-pressed Space edge cannot arm/toggle again;
	//  - the re-entrancy guard makes the refresh skip double-tap detection entirely (the engine's just-pressed state
	//    cannot be cleared from here) while still applying the flight state.
	LastSpaceTapTime = -100.0;
	bInCreativeFlightToggle = true;
	// Refresh immediately so the movement mode flips in the same frame as the double-tap.
	UpdateGamemodeFlight(0.0f);
	bInCreativeFlightToggle = false;
	if (!HasAuthority())
	{
		Server_SetCreativeFlying(bCreativeFlying);
	}
	ShowToast(bCreativeFlying
		? EXOLOC("Полёт включён: WASD + Space вверх / Ctrl вниз, Shift — быстрее", "Flight ON: WASD + Space up / Ctrl down, Shift faster")
		: EXOLOC("Полёт выключен", "Flight OFF"), 2.5f);
	UE_LOG(LogExoWorld, Log, TEXT("Creative flight %s."), bCreativeFlying ? TEXT("ON") : TEXT("OFF"));
}

void AExoPlayerController::PlayerTick(float DeltaSeconds)
{
	Super::PlayerTick(DeltaSeconds);
	// Stage 5.8 (SEAT-CTRL): seated view first — control rotation = current seat frame yaw + relative mouse-look offset,
	// body faces the seat forward, camera follows the seat eye point. Driving input below stays in the seat/vehicle frame
	// (raw WASD), so looking around never changes throttle / steer.
	UpdateSeatedCamera(DeltaSeconds);
	UpdateGamemodeFlight(DeltaSeconds);
	UpdateVehicleDrivingInput(DeltaSeconds);
}

void AExoPlayerController::UpdateGamemodeFlight(float DeltaSeconds)
{
	if (!IsLocalController())
	{
		return;
	}
	// Spectator noclip follows the current pawn (late possession / respawn recreate or teleport it).
	if (IsSpectator() && !bSpectatorNoClip)
	{
		SetSpectatorNoClipLocal(true);
	}
	else if (!IsSpectator() && bSpectatorNoClip)
	{
		SetSpectatorNoClipLocal(false);
	}

	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(GetPawn());
	UCharacterMovementComponent* Move = Char ? Char->GetCharacterMovement() : nullptr;
	if (!Char || !Move)
	{
		return;
	}

	const bool bDeadNow = IsDead() || (Profile && Profile->IsDead()) || Char->IsDeadState();
	const bool bSeatedNow = bSeated || Char->IsSeatedState();
	const bool bUiBlocked = IsGameplayBlockedByUI();

	// Creative: two Space presses within 0.35 s toggle flight.
	// Stage 5.6 hotfix: skip double-tap detection while ToggleCreativeFlight refreshes the flight state (guard), otherwise
	// the still-just-pressed Space edge would call ToggleCreativeFlight again -> infinite mutual recursion.
	if (!bInCreativeFlightToggle)
	{
		if (IsCreative() && !bDeadNow && !bSeatedNow && !bUiBlocked)
		{
			if (WasInputKeyJustPressed(EKeys::SpaceBar))
			{
				const double Now = FPlatformTime::Seconds();
				if (Now - LastSpaceTapTime <= ExoGamemodePrivate::GDoubleTapSeconds)
				{
					LastSpaceTapTime = -100.0;
					ToggleCreativeFlight();
					return;
				}
				LastSpaceTapTime = Now;
			}
		}
		else
		{
			LastSpaceTapTime = -100.0;
		}
	}

	if (bDeadNow || bSeatedNow)
	{
		// Dead / seated: the character owns MOVE_None. Drop a pending creative flight request; Spectator re-engages
		// automatically after respawn / standing up.
		if (bDeadNow)
		{
			bCreativeFlying = false;
		}
		return;
	}

	// Remember the walking-mode values so leaving flight restores exactly what the character had.
	if (!bFlyEngaged && Move->MovementMode != MOVE_Flying && Move->GravityScale > 0.5f)
	{
		FlyBaseGravityScale = Move->GravityScale;
		FlyBaseMaxFlySpeed = Move->MaxFlySpeed;
		FlyBaseBrakingDecelFlying = Move->BrakingDecelerationFlying;
		bFlyDefaultsCached = true;
	}

	const bool bWantFlight = IsSpectator() || (IsCreative() && bCreativeFlying);
	if (bWantFlight)
	{
		if (!bFlyEngaged)
		{
			bFlyEngaged = true;
			Move->StopMovementImmediately();
			UE_LOG(LogExoWorld, Log, TEXT("%s flight ON (%s)."), IsSpectator() ? TEXT("Spectator") : TEXT("Creative"), *GetName());
		}
		// Re-apply every tick: the character's water/respawn helpers reset these fields when they run.
		Move->GravityScale = 0.0f;
		Move->BrakingDecelerationFlying = 0.0f;
		Move->MaxFlySpeed = ExoGamemodePrivate::GFlyMaxFlySpeedCmS;
		if (Move->MovementMode != MOVE_Flying)
		{
			Move->SetMovementMode(MOVE_Flying);
		}
		// Drop queued walking input so PhysFlying does not add acceleration on top of the velocity set below.
		Move->ConsumeInputVector();

		FVector Desired = FVector::ZeroVector;
		const bool bUpHeld = !bUiBlocked && IsInputKeyDown(EKeys::SpaceBar);
		const bool bDownHeld = !bUiBlocked && (IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl));
		if (!bUiBlocked)
		{
			const FRotationMatrix ViewRot(GetControlRotation());
			const FVector Fwd = ViewRot.GetUnitAxis(EAxis::X);
			const FVector Right = ViewRot.GetUnitAxis(EAxis::Y);
			const bool bSprint = IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift);
			const float Speed = bSprint ? ExoGamemodePrivate::GFlySprintSpeedCmS : ExoGamemodePrivate::GFlySpeedCmS;
			if (IsInputKeyDown(EKeys::W)) { Desired += Fwd; }
			if (IsInputKeyDown(EKeys::S)) { Desired -= Fwd; }
			if (IsInputKeyDown(EKeys::D)) { Desired += Right; }
			if (IsInputKeyDown(EKeys::A)) { Desired -= Right; }
			if (bUpHeld && !bDownHeld) { Desired += FVector::UpVector; }
			else if (bDownHeld && !bUpHeld) { Desired -= FVector::UpVector; }
			if (!Desired.IsNearlyZero())
			{
				Desired = Desired.GetSafeNormal() * Speed;
			}
		}
		// QA / debug evidence: log the vertical flight input on change and every 0.5 s while ascending or descending.
		const int32 VerticalSign = (bUpHeld == bDownHeld) ? 0 : (bUpHeld ? 1 : -1);
		const double NowReal = FPlatformTime::Seconds();
		if (VerticalSign != LastFlyVerticalSign || (VerticalSign != 0 && NowReal - LastFlyLogRealTime >= 0.5))
		{
			LastFlyVerticalSign = VerticalSign;
			LastFlyLogRealTime = NowReal;
			if (VerticalSign != 0)
			{
				UE_LOG(LogExoWorld, Log, TEXT("%s flight: %s at Z=%.0f cm (pawn %s)."), IsSpectator() ? TEXT("Spectator") : TEXT("Creative"),
					VerticalSign > 0 ? TEXT("ascending") : TEXT("descending"), Char->GetActorLocation().Z, *Char->GetName());
			}
		}
		Move->Velocity = Desired;
		return;
	}
	LastFlyVerticalSign = 0;

	if (bFlyEngaged)
	{
		bFlyEngaged = false;
		const float BaseGravity = bFlyDefaultsCached ? FlyBaseGravityScale : ExoGamemodePrivate::GFallbackGravityScale;
		const float BaseMaxFly = bFlyDefaultsCached ? FlyBaseMaxFlySpeed : ExoGamemodePrivate::GFallbackMaxFlySpeed;
		const float BaseBraking = bFlyDefaultsCached ? FlyBaseBrakingDecelFlying : 0.0f;
		Move->GravityScale = BaseGravity;
		Move->MaxFlySpeed = BaseMaxFly;
		Move->BrakingDecelerationFlying = BaseBraking;
		if (Move->MovementMode == MOVE_Flying)
		{
			Move->SetMovementMode(MOVE_Falling);
		}
		// Bleed free-flight momentum so normal gravity / walking takes over cleanly.
		Move->Velocity = FVector(Move->Velocity.X * 0.25f, Move->Velocity.Y * 0.25f, FMath::Min(Move->Velocity.Z, 0.0f));
		UE_LOG(LogExoWorld, Log, TEXT("%s flight OFF (%s)."), IsSpectator() ? TEXT("Spectator") : TEXT("Creative"), *GetName());
	}
}

// Stage 5.6 driving input from the pilot seat: raw key reads -> VehicleInput requests at ~0.15 s keepalive while held,
// one neutral request on release / stand-up / death / UI capture. The server validates the seated driver + 0.45 s timeout.
void AExoPlayerController::UpdateVehicleDrivingInput(float DeltaSeconds)
{
	if (!IsLocalController())
	{
		return;
	}
	constexpr double KeepaliveSec = 0.15;
	constexpr float CheckIntervalSec = 0.5f;

	UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(this);
	UWorld* World = GetWorld();
	const UExoUISubsystem* UI = World ? World->GetSubsystem<UExoUISubsystem>() : nullptr;

	auto SendVehInput = [this, Con](int32 StructureId, float Throttle, float Steer, float Brake)
	{
		if (!Con || StructureId <= 0)
		{
			return;
		}
		FExoConRequest Req;
		Req.Type = static_cast<uint8>(EExoConRequestType::VehicleInput);
		Req.A = StructureId;
		SetVehRequestInput(Req, Throttle, Steer, Brake);
		Con->SendRequest(this, Req);
	};

	auto ClearVehInputState = [this]()
	{
		VehDriveLastStructureId = 0;
		VehDriveLastThrottle = 0.0f;
		VehDriveLastSteer = 0.0f;
		VehDriveLastBrake = 0.0f;
		VehDriveLastSendTime = -100.0;
	};

	// One neutral request to the structure that last received non-neutral input (if any), then silence.
	auto NeutralizeVehInput = [this, &SendVehInput, &ClearVehInputState](const TCHAR* Reason)
	{
		if (VehDriveLastStructureId > 0)
		{
			const int32 Sid = VehDriveLastStructureId;
			SendVehInput(Sid, 0.0f, 0.0f, 0.0f);
			UE_LOG(LogExoWorld, Log, TEXT("VehDrive: neutral (%s) structure %d"), Reason, Sid);
		}
		ClearVehInputState();
	};

	const bool bDeadNow = IsDead() || (Profile && Profile->IsDead());
	const int32 SeatedSid = (IsSeated() && !bDeadNow) ? SeatedStructureId : 0;

	// 1) Stood up / died / dismounted: stop the vehicle once and drop the seat cache.
	if (SeatedSid <= 0)
	{
		NeutralizeVehInput(bDeadNow ? TEXT("dead") : TEXT("stood up"));
		VehDriveCheckedStructureId = -1;
		bVehDriveHasVehicleParts = false;
		VehDriveCheckTimer = 0.0f;
		return;
	}

	// 2) Chat input / pause menu / main menu own the keyboard: neutral once and wait. The pilot panel itself does NOT
	// block driving (it is the normal state while seated), so IsGameplayInputBlocked() is deliberately not used here.
	const bool bUiCapture = (UI && (UI->IsChatInputOpen() || UI->IsPausedMenuVisible() || UI->IsMainMenuVisible()))
		|| (World && World->IsPaused());
	if (bUiCapture)
	{
		NeutralizeVehInput(TEXT("input blocked"));
		return;
	}

	// 3) Re-seated into another structure: neutralize the previous one before driving the new one.
	if (VehDriveLastStructureId > 0 && VehDriveLastStructureId != SeatedSid)
	{
		NeutralizeVehInput(TEXT("seat changed"));
	}

	// 4) Cache whether the seated structure has any complete wheel / track block (refresh ~2 Hz and on seat change).
	VehDriveCheckTimer -= DeltaSeconds;
	if (SeatedSid != VehDriveCheckedStructureId || VehDriveCheckTimer <= 0.0f)
	{
		VehDriveCheckTimer = CheckIntervalSec;
		VehDriveCheckedStructureId = SeatedSid;
		// Stage 5.8 (SEAT-CTRL): ONE predicate for wheel AND track vehicles (ExoSeat::HasCompleteVehicleParts, covered by
		// selftests): any complete Wheel or Track block makes the seated structure drivable — tracks are never gated out
		// here, and the same (throttle, steer, brake) tuple reaches the server for both families (it integrates wheel
		// steering and tank-style differential / pivot steering from Steer).
		bool bHasParts = false;
		if (Con)
		{
			if (const TSharedPtr<FExoStructure> S = Con->FindStructure(SeatedSid))
			{
				TArray<ExoSeat::FVehiclePartProbe> Probes;
				Probes.Reserve(S->Blocks.Num());
				for (const FExoBlockInstance& Block : S->Blocks)
				{
					const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
					ExoSeat::FVehiclePartProbe Probe;
					Probe.bComplete = Block.IsComplete();
					if (Def && Def->Family == EExoBlockFamily::Wheel)
					{
						Probe.Family = ExoSeat::EVehiclePartFamily::Wheel;
					}
					else if (Def && Def->Family == EExoBlockFamily::Track)
					{
						Probe.Family = ExoSeat::EVehiclePartFamily::Track;
					}
					Probes.Add(Probe);
				}
				bHasParts = ExoSeat::HasCompleteVehicleParts(Probes);
			}
		}
		bVehDriveHasVehicleParts = bHasParts;
	}
	if (!bVehDriveHasVehicleParts)
	{
		// Plain pilot seat (no wheels / tracks): zero packets.
		NeutralizeVehInput(TEXT("no vehicle parts"));
		return;
	}

	// 5) Raw key reads (Slate-focus independent, like creative flight): W/Up forward, S/Down reverse, A/Left steer left,
	// D/Right steer right, Space brake. Shift / Ctrl stay free for other systems. The keys are read in the seat/vehicle
	// frame (world raw keys, never the camera look direction), so free mouse look in the seat does not affect driving.
	const bool bFwd = IsInputKeyDown(EKeys::W) || IsInputKeyDown(EKeys::Up);
	const bool bBack = IsInputKeyDown(EKeys::S) || IsInputKeyDown(EKeys::Down);
	const bool bLeft = IsInputKeyDown(EKeys::A) || IsInputKeyDown(EKeys::Left);
	const bool bRight = IsInputKeyDown(EKeys::D) || IsInputKeyDown(EKeys::Right);
	ExoSeat::FDriveKeys DriveKeys;
	DriveKeys.bFwd = bFwd;
	DriveKeys.bBack = bBack;
	DriveKeys.bLeft = bLeft;
	DriveKeys.bRight = bRight;
	DriveKeys.bBrake = IsInputKeyDown(EKeys::SpaceBar);
	const ExoSeat::FDriveInput Drive = ExoSeat::CombineDriveInput(DriveKeys);
	const float Throttle = Drive.Throttle;
	const float Steer = Drive.Steer;
	const float Brake = Drive.Brake;
	const bool bNonZero = !Drive.IsNeutral();
	const bool bChanged = Throttle != VehDriveLastThrottle || Steer != VehDriveLastSteer || Brake != VehDriveLastBrake;
	const double Now = FPlatformTime::Seconds();

	if (bNonZero)
	{
		// Send at once when the tuple changes, then a keepalive every 0.15 s while anything is held (timeout is 0.45 s).
		if (bChanged || Now - VehDriveLastSendTime >= KeepaliveSec)
		{
			SendVehInput(SeatedStructureId, Throttle, Steer, Brake);
			VehDriveLastStructureId = SeatedStructureId;
			VehDriveLastSendTime = Now;
			if (bChanged)
			{
				VehDriveLastThrottle = Throttle;
				VehDriveLastSteer = Steer;
				VehDriveLastBrake = Brake;
				UE_LOG(LogExoWorld, Log, TEXT("VehDrive: structure %d input throttle=%.0f steer=%.0f brake=%.0f (seated block %d)"),
					SeatedStructureId, Throttle, Steer, Brake, SeatedBlockIndex);
			}
		}
	}
	else if (VehDriveLastStructureId > 0 || bChanged)
	{
		// All keys released: exactly one neutral request, then silence until a key is pressed again.
		SendVehInput(SeatedStructureId, 0.0f, 0.0f, 0.0f);
		UE_LOG(LogExoWorld, Log, TEXT("VehDrive: structure %d input neutral (seated block %d)"), SeatedStructureId, SeatedBlockIndex);
		ClearVehInputState();
	}
}

void AExoPlayerController::DeliverGamemodeNotice(const FString& Reason)
{
	if (IsLocalController())
	{
		ShowToast(Reason, 2.2f);
		if (Chat)
		{
			Chat->AddLocalNotice(Reason);
		}
	}
	else
	{
		Client_NotifyGamemodeDenied(Reason);
	}
}

bool AExoPlayerController::IsBlockedFromBuildingByGamemode(const TCHAR* ActionName)
{
	if (!IsAdventure() && !IsSpectator())
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	if (Now - LastGamemodeDenyNotifyTime >= 1.0)
	{
		LastGamemodeDenyNotifyTime = Now;
		const bool bAdv = IsAdventure();
		const FString Reason = bAdv
			? EXOLOC("Приключение: строительство запрещено (Adventure: building disabled)", "Adventure: building disabled")
			: EXOLOC("Наблюдатель: строительство запрещено (Spectator: building disabled)", "Spectator: building disabled");
		UE_LOG(LogExoWorld, Log, TEXT("GamemodeDenied: %s: %s blocked (player %s, id %d, gamemode %s)."),
			bAdv ? TEXT("Adventure: building disabled") : TEXT("Spectator: building disabled"),
			ActionName ? ActionName : TEXT("Action"), *GetName(), PlayerState ? PlayerState->GetPlayerId() : 0,
			ExoGamemodePrivate::LogName(Gamemode));
		DeliverGamemodeNotice(Reason);
	}
	return true;
}

void AExoPlayerController::NotifyGamemodeDenied(const FString& Reason, double ThrottleSeconds)
{
	const double Now = FPlatformTime::Seconds();
	if (Now - LastGamemodeDenyNotifyTime < ThrottleSeconds)
	{
		return;
	}
	LastGamemodeDenyNotifyTime = Now;
	UE_LOG(LogExoWorld, Log, TEXT("GamemodeDenied: %s (player %s, gamemode %s)."), *Reason, *GetName(), ExoGamemodePrivate::LogName(Gamemode));
	DeliverGamemodeNotice(Reason);
}

void AExoPlayerController::Client_NotifyGamemodeDenied_Implementation(const FString& Reason)
{
	ShowToast(Reason, 2.2f);
	if (Chat)
	{
		Chat->AddLocalNotice(Reason);
	}
	UE_LOG(LogExoWorld, Log, TEXT("Client_NotifyGamemodeDenied: %s (%s)."), *Reason, *GetName());
}

bool AExoPlayerController::TeleportPawnServer(const FVector& LocationCm)
{
	if (!HasAuthority() || LocationCm.ContainsNaN())
	{
		return false;
	}
	if (!FMath::IsFinite(LocationCm.X) || !FMath::IsFinite(LocationCm.Y) || !FMath::IsFinite(LocationCm.Z))
	{
		return false;
	}
	APawn* P = GetPawn();
	if (!P || !IsValid(P))
	{
		return false;
	}
	if (ACharacter* C = Cast<ACharacter>(P))
	{
		if (UCharacterMovementComponent* Move = C->GetCharacterMovement())
		{
			Move->StopMovementImmediately();
		}
	}
	if (AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(P))
	{
		ExoChar->NotifyTeleported();
	}
	const bool bMoved = P->SetActorLocation(LocationCm, false, nullptr, ETeleportType::TeleportPhysics);
	// Note: NotifyTeleported() above resets water/swim state (and transiently clears MOVE_Flying); flying modes re-engage
	// on the next PlayerTick.
	UE_LOG(LogExoWorld, Log, TEXT("TeleportPawnServer: %s -> (%.0f, %.0f, %.0f) cm (moved=%d, authority=%d)."),
		*GetName(), LocationCm.X, LocationCm.Y, LocationCm.Z, bMoved ? 1 : 0, HasAuthority() ? 1 : 0);
	return bMoved;
}

void AExoPlayerController::ExoGamemode(int32 Mode)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoGamemode: server only (run it on the host or in standalone)."), true, true);
		return;
	}
	const uint8 NewMode = static_cast<uint8>(FMath::Clamp(Mode, 0, 3));
	SetGamemodeServer(NewMode);
	PrintMessage(FString::Printf(TEXT("ExoGamemode: %d (%s)"), static_cast<int32>(NewMode), *GetGamemodeDisplayName(NewMode)), true, false);
}

void AExoPlayerController::ExoGamemodeStatus()
{
	const APawn* P = GetPawn();
	const FVector Loc = P ? P->GetActorLocation() : FVector::ZeroVector;
	const UExoProfileComponent* Prof = GetProfile();
	UE_LOG(LogExoWorld, Log, TEXT("ExoGamemodeStatus: %s gamemode=%d (%s) flying=%d flyEngaged=%d canFly=%d collision=%d dead=%d health=%.0f water=%.0f energy=%.0f pawn=%s loc=(%.0f, %.0f, %.0f) cm."),
		*GetName(), GetGamemode(), ExoGamemodePrivate::LogName(Gamemode), (IsCreative() && bCreativeFlying) || (IsSpectator() && bFlyEngaged) ? 1 : 0,
		bFlyEngaged ? 1 : 0, CanFly() ? 1 : 0, (P && P->GetActorEnableCollision()) ? 1 : 0, IsDead() ? 1 : 0,
		Prof ? Prof->Health : -1.0f, Prof ? Prof->Water : -1.0f, Prof ? Prof->Energy : -1.0f, P ? *P->GetName() : TEXT("none"), Loc.X, Loc.Y, Loc.Z);
}

void AExoPlayerController::ExoDigRequest(float Radius)
{
	UWorld* World = GetWorld();
	APawn* LocalPawn = GetPawn();
	if (!World || !LocalPawn)
	{
		PrintMessage(TEXT("ExoDigRequest: no pawn available."), true, true);
		return;
	}
	FVector ViewLocation = FVector::ZeroVector;
	FVector Direction = FVector::ForwardVector;
	if (const AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(LocalPawn))
	{
		ViewLocation = ExoChar->GetCameraLocation();
		Direction = ExoChar->GetCameraForward();
	}
	else
	{
		FRotator ViewRotation = FRotator::ZeroRotator;
		GetPlayerViewPoint(ViewLocation, ViewRotation);
		Direction = ViewRotation.Vector();
	}
	constexpr float DebugTraceDistanceCm = 30000.0f;
	FHitResult Hit;
	FCollisionQueryParams Params(FName(TEXT("ExoDigRequest")), false);
	const bool bHit = World->LineTraceSingleByObjectType(
		Hit, ViewLocation, ViewLocation + Direction * DebugTraceDistanceCm, FCollisionObjectQueryParams(ECC_WorldStatic), Params);
	if (!bHit)
	{
		PrintMessage(TEXT("ExoDigRequest: no world-static surface in front of the camera."), true, true);
		return;
	}
	const float ClampedRadius = FMath::Clamp(Radius, 50.0f, 300.0f);
	const float InsetCm = FMath::Min(100.0f, ClampedRadius * 0.7f);
	FExoDigOp Op;
	Op.Center = FVector_NetQuantize(Hit.ImpactPoint - Hit.ImpactNormal * InsetCm);
	Op.Axis = FVector_NetQuantizeNormal(-Hit.ImpactNormal);
	Op.RadiusCm = ClampedRadius;
	Op.LengthCm = 0.0f;
	Op.Profile = static_cast<uint8>(EExoDigProfile::Sphere);
	Op.Seed = static_cast<uint8>(FMath::RandRange(0, 255));
	Op.Sequence = 0;
	Op.bCollapse = false;
	UE_LOG(LogExoWorld, Log, TEXT("ExoDigRequest: RequestDig r=%.0f at (%.0f, %.0f, %.0f) gamemode=%d (authority=%d)."),
		ClampedRadius, Op.Center.X, Op.Center.Y, Op.Center.Z, GetGamemode(), HasAuthority() ? 1 : 0);
	// Real gameplay entry point: RequestDig -> authority gate (gamemode + base protection) or Server_RequestDig on clients.
	RequestDig(Op);
}

void AExoPlayerController::ExoGive(const FString& ItemId, int32 Count)
{
	if (!HasAuthority())
	{
		PrintMessage(TEXT("ExoGive: server only (run it on the host or in standalone)."), true, true);
		return;
	}
	UExoInventoryComponent* Inv = GetInventory();
	const FName Id(*ItemId);
	if (!Inv || Id.IsNone())
	{
		PrintMessage(TEXT("ExoGive: inventory unavailable or empty item id."), true, true);
		return;
	}
	const int32 Before = Inv->CountItem(Id);
	const int32 Added = Inv->GrantItem(Id, Count);
	const int32 After = Inv->CountItem(Id);
	UE_LOG(LogExoWorld, Log, TEXT("ExoGive: %s x%d -> inventory %s %d -> %d (leftover %d)."), *Id.ToString(), Count, *Id.ToString(), Before, After, Added);
}

void AExoPlayerController::ExoCount(const FString& ItemId)
{
	const UExoInventoryComponent* Inv = GetInventory();
	const FName Id(*ItemId);
	const int32 Held = Inv ? Inv->CountItem(Id) : -1;
	UE_LOG(LogExoWorld, Log, TEXT("ExoCount: inventory holds %s x%d."), *Id.ToString(), Held);
}
