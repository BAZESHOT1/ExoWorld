// ExoWorld UI — centralized UI State Manager (single owner of active screen/modal, cursor capture, character
// input lock, Escape priority, inventory tab, main-menu camera, save list, settings and viewport widget lifetime).
// See UI/ExoUISubsystem.h for the contract.
#include "UI/ExoUISubsystem.h"

#include "Engine/NetSerialization.h" // FVector_NetQuantize (used by Core/ExoTypes.h before its own includes)

#include "UI/ExoLocalization.h"
#include "UI/ExoUIWidgets.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/GameUserSettings.h"
#include "Gameplay/ExoGameMode.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Serialization/MemoryReader.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoProfileComponent.h"
#include "Widgets/SWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

// ============================================================================ QA console variables (harmless debug hooks)
static int32 GExoUIQAState = 0;
static FAutoConsoleVariableRef CVarExoUIQAState(
	TEXT("Exo.UI.QAState"), GExoUIQAState,
	TEXT("ExoWorld UI QA: 0 off, 1 MainMenu/Saves, 2 Network, 3 Settings, 4 Character, 5 Pause."),
	ECVF_Cheat);

static FString GExoUIQALang;
static FAutoConsoleVariableRef CVarExoUIQALang(
	TEXT("Exo.UI.QALang"), GExoUIQALang,
	TEXT("ExoWorld UI QA language override: ru / en (empty = off)."),
	ECVF_Cheat);

static int32 GExoUIQASettingsCat = -1;
static FAutoConsoleVariableRef CVarExoUIQASettingsCat(
	TEXT("Exo.UI.QASettingsCat"), GExoUIQASettingsCat,
	TEXT("ExoWorld UI QA: force Settings category 0..4 (-1 = off). Read by SExoMainMenu."),
	ECVF_Cheat);

namespace
{
	const TCHAR* const GSettingsSection = TEXT("ExoWorld.Settings");

/**
 * Base renderer values of each quality preset (must mirror UExoQualitySubsystem's preset cvar tables):
 * Low: viewScale 0.5, TAA, VSM bias 2.0 | Medium: 0.6, TAA, 2.0 | High: 1.0, TSR, 0 | Ultra: 1.0, TSR, -0.5.
 * Settings defaults therefore FOLLOW the active preset — otherwise the UI display overrides undo Medium
 * (0.6 / TAA / bias 2.0) at StartGameplay and FPS drops from ~100 to ~55.
 * ShadowQuality index: 0 = bias 2.0 (cheap), 1 = 0.5, 2 = 0 (high). AA: 0 = TSR (r.AntiAliasingMethod 4), 1 = TAA (2).
 */
void ExoPresetDisplayDefaults(EExoQualityPreset Preset, float& OutViewDist, int32& OutShadowQ, int32& OutAA)
{
	switch (Preset)
	{
	case EExoQualityPreset::Low:    OutViewDist = 0.5f; OutShadowQ = 0; OutAA = 1; break;
	case EExoQualityPreset::High:   OutViewDist = 1.0f; OutShadowQ = 2; OutAA = 0; break;
	case EExoQualityPreset::Ultra:  OutViewDist = 1.0f; OutShadowQ = 2; OutAA = 0; break;
	case EExoQualityPreset::Medium:
	default:                        OutViewDist = 0.6f; OutShadowQ = 0; OutAA = 1; break;
	}
}
	const TCHAR* const GUISection = TEXT("ExoWorld.UI");
	const TCHAR* const GLastSaveKey = TEXT("LastSaveSlot");
	const TCHAR* const GSaveRootDir = TEXT("WorldSaves");
	const TCHAR* const GMapPackage = TEXT("ExoWorld");
	constexpr uint32 GManifestMagic = 0x574F5845u; // "EXOW"

	constexpr int32 ZOrderHud = 10;
	constexpr int32 ZOrderInventory = 20;
	constexpr int32 ZOrderMainMenu = 30;

	/** Per-instance runtime bookkeeping that is not part of the contract header. */
	struct FExoUIRuntime
	{
		bool bMenuAdded = false;
		bool bHudAdded = false;
		bool bInvAdded = false;
		int32 LastQAState = 0;
		FString LastQALang;
	};

	TMap<TWeakObjectPtr<const UExoUISubsystem>, FExoUIRuntime> GExoUIRuntime;

	FExoUIRuntime& RuntimeOf(const UExoUISubsystem* UI)
	{
		return GExoUIRuntime.FindOrAdd(UI);
	}

	FString SanitizeSlotName(const FString& In, const FString& Fallback)
	{
		FString Out;
		Out.Reserve(In.Len());
		for (int32 i = 0; i < In.Len() && Out.Len() < 32; ++i)
		{
			const TCHAR C = In[i];
			if (FChar::IsAlnum(C) || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
			}
		}
		return Out.IsEmpty() ? Fallback : Out;
	}

	void SyncOneWidget(const TSharedPtr<SWidget>& Widget, bool bWant, int32 ZOrder, bool& bAdded)
	{
		if (!Widget.IsValid())
		{
			bAdded = false;
			return;
		}
		UGameViewportClient* Viewport = (GEngine ? GEngine->GameViewport : nullptr);
		if (bWant && !bAdded)
		{
			if (Viewport)
			{
				Viewport->AddViewportWidgetContent(Widget.ToSharedRef(), ZOrder);
				bAdded = true;
			}
		}
		else if (!bWant && bAdded)
		{
			if (Viewport)
			{
				Viewport->RemoveViewportWidgetContent(Widget.ToSharedRef());
			}
			bAdded = false;
		}
	}

	/** Adds/removes the three viewport widgets according to the current state (HUD 10, inventory 20, menu 30). */
	void SyncViewportWidgets(UExoUISubsystem* UI)
	{
		if (!UI)
		{
			return;
		}
		FExoUIRuntime& RT = RuntimeOf(UI);
		const EExoUIState St = UI->GetState();
		AExoPlayerController* PC = UI->GetExoPC();
		const bool bMenuWant = (St == EExoUIState::MainMenu || St == EExoUIState::Paused);
		const bool bHudWant = (St == EExoUIState::Gameplay || St == EExoUIState::Paused) && !(PC && PC->IsHudHidden());
		const bool bInvWant = (St == EExoUIState::Gameplay) && UI->IsInventoryOpen();
		SyncOneWidget(UI->GetMainMenuWidget(), bMenuWant, ZOrderMainMenu, RT.bMenuAdded);
		SyncOneWidget(UI->GetHudWidget(), bHudWant, ZOrderHud, RT.bHudAdded);
		SyncOneWidget(UI->GetInventoryWidget(), bInvWant, ZOrderInventory, RT.bInvAdded);
	}

}

// ============================================================================ lifecycle

UExoUISubsystem* UExoUISubsystem::Get(const UObject* WorldContext)
{
	if (!WorldContext)
	{
		return nullptr;
	}
	const UWorld* World = WorldContext->GetWorld();
	return World ? World->GetSubsystem<UExoUISubsystem>() : nullptr;
}

void UExoUISubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	State = EExoUIState::Boot;
	MenuPage = EExoMainMenuPage::Root;
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	bWorldPauseApplied = false;
	bMenuCameraActive = false;
	bSavesDirty = true;
	RuntimeOf(this);
	LoadUserSettings();
	RebuildSaves();
}

void UExoUISubsystem::Deinitialize()
{
	// Remove widgets from the viewport first (GEngine/GameViewport may already be shutting down).
	FExoUIRuntime* RT = GExoUIRuntime.Find(this);
	const bool bMenuAdded = RT ? RT->bMenuAdded : false;
	const bool bHudAdded = RT ? RT->bHudAdded : false;
	const bool bInvAdded = RT ? RT->bInvAdded : false;
	if (GEngine && GEngine->GameViewport)
	{
		if (bInvAdded && InventoryWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(InventoryWidget.ToSharedRef());
		}
		if (bHudAdded && HudWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(HudWidget.ToSharedRef());
		}
		if (bMenuAdded && MainMenuWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(MainMenuWidget.ToSharedRef());
		}
	}
	GExoUIRuntime.Remove(this);

	if (bWorldPauseApplied)
	{
		if (AExoPlayerController* PC = GetExoPC())
		{
			PC->SetPause(false);
		}
		bWorldPauseApplied = false;
	}

	// Restore the pawn view target before the camera actor dies with the world.
	if (MenuCamera)
	{
		if (AExoPlayerController* PC = GetExoPC())
		{
			if (PC->GetViewTarget() == MenuCamera && PC->GetPawn())
			{
				PC->SetViewTargetWithBlend(PC->GetPawn(), 0.0f);
			}
		}
		MenuCamera = nullptr;
	}
	bMenuCameraActive = false;

	MainMenuWidget.Reset();
	HudWidget.Reset();
	InventoryWidget.Reset();

	State = EExoUIState::Boot;
	Super::Deinitialize();
}

bool UExoUISubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoUISubsystem::IsTickable() const
{
	return !IsTemplate() && GetWorld() != nullptr;
}

TStatId UExoUISubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoUISubsystem, STATGROUP_Tickables);
}

AExoPlayerController* UExoUISubsystem::GetExoPC() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	if (APlayerController* BasePC = World->GetFirstPlayerController())
	{
		return Cast<AExoPlayerController>(BasePC);
	}
	return nullptr;
}

AExoWorldManager* UExoUISubsystem::GetWorldManager() const
{
	UWorld* World = GetWorld();
	return World ? AExoWorldManager::Find(World) : nullptr;
}

bool UExoUISubsystem::IsBuildModeActive() const
{
	const AExoPlayerController* PC = GetExoPC();
	return PC && PC->GetBuildSystem() && PC->GetBuildSystem()->IsInBuildMode();
}

// ============================================================================ tick

void UExoUISubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	AExoPlayerController* PC = GetExoPC();
	AExoWorldManager* Manager = GetWorldManager();

	if (State == EExoUIState::Boot)
	{
		// World readiness: the world manager is initialized and the local pawn exists.
		if (Manager && Manager->IsWorldReady() && PC && PC->GetPawn())
		{
			bool bSkipMenu = true;
			if (AExoGameMode* GM = World->GetAuthGameMode<AExoGameMode>())
			{
				bSkipMenu = GM->ShouldSkipMainMenu();
			}
			else
			{
				// Clients do not run the authoritative game mode: always skip the main menu.
				bSkipMenu = World->GetNetMode() == NM_Client;
			}
			HandleWorldReady(bSkipMenu);
		}
		return;
	}

	FExoUIRuntime& RT = RuntimeOf(this);

	// QA language override (Exo.UI.QALang en|ru).
	if (!GExoUIQALang.IsEmpty() && GExoUIQALang != RT.LastQALang)
	{
		RT.LastQALang = GExoUIQALang;
		const EExoLanguage NewLanguage = GExoUIQALang.StartsWith(TEXT("en"), ESearchCase::IgnoreCase) ? EExoLanguage::English : EExoLanguage::Russian;
		ExoLoc::SetLanguage(NewLanguage);
	}

	// QA page override (Exo.UI.QAState 1..5), applied once per value change.
	if (GExoUIQAState != RT.LastQAState)
	{
		RT.LastQAState = GExoUIQAState;
		const int32 QA = GExoUIQAState;
		if (QA >= 1 && QA <= 4)
		{
			if (State == EExoUIState::Paused)
			{
				ResumeFromPause();
			}
			if (State == EExoUIState::MainMenu)
			{
				SetMainMenuPage(static_cast<EExoMainMenuPage>(QA));
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: MainMenu page %d."), QA);
			}
		}
		else if (QA == 5)
		{
			if (State == EExoUIState::MainMenu)
			{
				StartGameplay();
				EnterPause();
			}
			else if (State == EExoUIState::Gameplay)
			{
				EnterPause();
			}
			else if (State == EExoUIState::Paused && MenuPage != EExoMainMenuPage::Pause)
			{
				SetMainMenuPage(EExoMainMenuPage::Pause);
			}
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: pause page (state %d)."), static_cast<int32>(State));
		}
	}

	if (State == EExoUIState::MainMenu)
	{
		if (bSavesDirty)
		{
			RebuildSaves();
		}
		UpdateMenuCamera(DeltaTime);
		if (PC && MenuCamera && PC->GetViewTarget() != MenuCamera)
		{
			PC->SetViewTargetWithBlend(MenuCamera, 0.0f);
		}
	}
	else if (State == EExoUIState::Gameplay)
	{
		// Picks up toggles that bypass the subsystem (e.g. F1 hides the HUD via the player controller).
		SyncViewportWidgets(this);
	}
}

// ============================================================================ lifecycle / navigation

void UExoUISubsystem::HandleWorldReady(bool bSkipMenu)
{
	if (State != EExoUIState::Boot)
	{
		return;
	}
	AExoPlayerController* PC = GetExoPC();
	if (!PC)
	{
		return;
	}

	// Remember the slot this world was booted with so "Продолжить" resumes it next time.
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		if (Manager->IsAuthoritative() && GConfig)
		{
			GConfig->SetString(GUISection, GLastSaveKey, *Manager->GetSaveSlot(), GGameUserSettingsIni);
			GConfig->Flush(false, GGameUserSettingsIni);
		}
	}

	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: world ready -> %s."), bSkipMenu ? TEXT("Gameplay (skip menu)") : TEXT("MainMenu"));
	State = EExoUIState::MainMenu;
	MenuPage = EExoMainMenuPage::Root;
	if (bSkipMenu)
	{
		StartGameplay();
	}
	else
	{
		StartMainMenu();
	}
}

void UExoUISubsystem::StartMainMenu()
{
	AExoPlayerController* PC = GetExoPC();
	if (!PC)
	{
		return;
	}
	State = EExoUIState::MainMenu;
	MenuPage = EExoMainMenuPage::Root;
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	InventoryTab = EExoInventoryTab::Inventory;
	bSavesDirty = true;

	SetPausedInternal(false);
	EnsureWidgets();
	RebuildSaves();

	DestroyMenuCamera();

	UWorld* World = GetWorld();
	AExoWorldManager* Manager = GetWorldManager();
	if (World && Manager)
	{
		const FVector Spawn = Manager->GetSpawnPointCm();
		UExoChunkSubsystem* Chunks = Manager->GetSubsystem();
		const float Yaw = AExoGameMode::ComputeVistaYaw(Chunks, Spawn);
		const FVector Fwd = FRotator(0.0f, Yaw, 0.0f).Vector();
		MenuCameraBase = Spawn + FVector(0.0, 0.0, 125.0) - Fwd * 210.0;
		MenuCameraYaw = Yaw;
		MenuCameraTime = 0.0f;

		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.Owner = PC;
		Params.Name = FName(TEXT("ExoMenuCamera"));
		ACameraActor* Cam = World->SpawnActor<ACameraActor>(ACameraActor::StaticClass(), FTransform(FRotator(-3.5f, Yaw, 0.0f), MenuCameraBase), Params);
		if (!Cam)
		{
			Params.Name = NAME_None;
			Cam = World->SpawnActor<ACameraActor>(ACameraActor::StaticClass(), FTransform(FRotator(-3.5f, Yaw, 0.0f), MenuCameraBase), Params);
		}
		if (Cam)
		{
			if (UCameraComponent* CamComp = Cam->GetCameraComponent())
			{
				CamComp->SetFieldOfView(78.0f);
				CamComp->bConstrainAspectRatio = false;
				CamComp->PostProcessBlendWeight = 0.0f;
			}
			MenuCamera = Cam;
		}
	}

	UpdateMenuCamera(0.0f);
	if (MenuCamera)
	{
		PC->SetViewTargetWithBlend(MenuCamera, 0.0f);
		bMenuCameraActive = true;
	}

	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: main menu opened (camera=%s, saves=%d)."), MenuCamera ? TEXT("yes") : TEXT("no"), Saves.Num());
}

void UExoUISubsystem::StartGameplay()
{
	AExoPlayerController* PC = GetExoPC();
	if (!PC)
	{
		return;
	}
	State = EExoUIState::Gameplay;
	MenuPage = EExoMainMenuPage::Root;
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	InventoryTab = EExoInventoryTab::Inventory;

	SetPausedInternal(false);
	DestroyMenuCamera();
	if (PC->GetPawn() && PC->GetViewTarget() != PC->GetPawn())
	{
		PC->SetViewTargetWithBlend(PC->GetPawn(), 0.0f);
	}

	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();

	// Apply persisted display settings (FOV on the pawn camera, view distance, shadows, AA, volume).
	if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn()))
	{
		if (UCameraComponent* CamComp = Char->GetCamera())
		{
			CamComp->SetFieldOfView(FMath::Clamp(GetSettingFloat(TEXT("FOV"), 92.0f), 60.0f, 120.0f));
		}
	}
	float DefVD = 0.6f;
	int32 DefShadow = 0;
	int32 DefAA = 1;
	ExoPresetDisplayDefaults(GetQualityPreset(), DefVD, DefShadow, DefAA);
	const float ViewDist = FMath::Clamp(GetSettingFloat(TEXT("ViewDistance"), DefVD), 0.5f, 2.0f);
	const int32 ShadowQ = FMath::Clamp(GetSettingInt(TEXT("ShadowQuality"), DefShadow), 0, 2);
	const TCHAR* Bias = ShadowQ <= 0 ? TEXT("2.0") : (ShadowQ == 1 ? TEXT("0.5") : TEXT("0"));
	PC->ConsoleCommand(FString::Printf(TEXT("r.ViewDistanceScale %0.2f"), ViewDist), true);
	PC->ConsoleCommand(TEXT("r.Shadow.Virtual.Enable 1"), true);
	PC->ConsoleCommand(FString::Printf(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional %s"), Bias), true);
	PC->ConsoleCommand(FString::Printf(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving %s"), Bias), true);
	PC->ConsoleCommand(FString::Printf(TEXT("r.AntiAliasingMethod %d"), GetSettingInt(TEXT("AA"), DefAA) == 1 ? 2 : 4), true);
	FApp::SetVolumeMultiplier(FMath::Clamp(GetSettingFloat(TEXT("Volume"), 80.0f) / 100.0f, 0.0f, 1.0f));
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: gameplay started (HUD widget %s)."), HudWidget.IsValid() ? TEXT("ready") : TEXT("missing"));
}

void UExoUISubsystem::EnterPause()
{
	if (State != EExoUIState::Gameplay)
	{
		return;
	}
	State = EExoUIState::Paused;
	MenuPage = EExoMainMenuPage::Pause;
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	SetPausedInternal(true);
	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
}

void UExoUISubsystem::ResumeFromPause()
{
	if (State != EExoUIState::Paused)
	{
		return;
	}
	State = EExoUIState::Gameplay;
	MenuPage = EExoMainMenuPage::Root;
	SetPausedInternal(false);
	SyncViewportWidgets(this);
	ApplyInputMode();
}

void UExoUISubsystem::OpenInventory(EExoInventoryTab Tab)
{
	if (State != EExoUIState::Gameplay || bChatInputOpen)
	{
		return;
	}
	bInventoryOpen = true;
	InventoryTab = Tab;
	bQuickBuild = false;
	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
}

void UExoUISubsystem::CloseInventory()
{
	if (!bInventoryOpen)
	{
		return;
	}
	bInventoryOpen = false;
	bQuickBuild = false;
	SyncViewportWidgets(this);
	ApplyInputMode();
}

void UExoUISubsystem::SetInventoryTab(EExoInventoryTab Tab)
{
	InventoryTab = Tab;
	bQuickBuild = false;
}

void UExoUISubsystem::OpenBuildMenu()
{
	if (State != EExoUIState::Gameplay || bChatInputOpen)
	{
		return;
	}
	if (bInventoryOpen)
	{
		if (InventoryTab == EExoInventoryTab::Build)
		{
			CloseInventory();
		}
		else
		{
			InventoryTab = EExoInventoryTab::Build;
			bQuickBuild = true;
			// Keep the inventory modal open and focused: re-apply the input mode so the widget gets focus back.
			ApplyInputMode();
		}
		return;
	}
	bInventoryOpen = true;
	InventoryTab = EExoInventoryTab::Build;
	bQuickBuild = true;
	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
}

void UExoUISubsystem::OpenChatInput()
{
	if (State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen)
	{
		return;
	}
	bChatInputOpen = true;
	ApplyInputMode();
}

void UExoUISubsystem::CloseChatInput()
{
	if (!bChatInputOpen)
	{
		return;
	}
	bChatInputOpen = false;
	ApplyInputMode();
}

// ============================================================================ input entry points

void UExoUISubsystem::OnGameKey_Inventory()
{
	if (State != EExoUIState::Gameplay || bChatInputOpen)
	{
		return;
	}
	if (bInventoryOpen)
	{
		CloseInventory();
	}
	else
	{
		OpenInventory(EExoInventoryTab::Inventory);
	}
}

void UExoUISubsystem::OnGameKey_Build()
{
	if (State != EExoUIState::Gameplay || bChatInputOpen)
	{
		return;
	}
	OpenBuildMenu();
}

void UExoUISubsystem::OnGameKey_Chat()
{
	if (State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen)
	{
		return;
	}
	OpenChatInput();
}

void UExoUISubsystem::OnEscape()
{
	switch (State)
	{
	case EExoUIState::Boot:
		return;

	case EExoUIState::Gameplay:
		if (bChatInputOpen)
		{
			CloseChatInput();
		}
		else if (bInventoryOpen)
		{
			CloseInventory();
		}
		else
		{
			EnterPause();
		}
		return;

	case EExoUIState::Paused:
		if (MenuPage != EExoMainMenuPage::Pause)
		{
			SetMainMenuPage(EExoMainMenuPage::Pause);
		}
		else
		{
			ResumeFromPause();
		}
		return;

	case EExoUIState::MainMenu:
		if (MenuPage != EExoMainMenuPage::Root)
		{
			SetMainMenuPage(EExoMainMenuPage::Root);
		}
		return;
	}
}

void UExoUISubsystem::OnMouseWheel(float Delta)
{
	if (State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen)
	{
		return;
	}
	AExoPlayerController* PC = GetExoPC();
	UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	if (!Inv || FMath::IsNearlyZero(Delta))
	{
		return;
	}
	constexpr int32 N = UExoInventoryComponent::NumHotbar;
	const int32 Cur = Inv->GetSelectedHotbar();
	const int32 Step = Delta > 0.0f ? -1 : 1; // wheel up = previous slot
	Inv->PreviewSelectHotbar((Cur + Step + N) % N);
}

void UExoUISubsystem::SetMainMenuPage(EExoMainMenuPage Page)
{
	MenuPage = Page;
	if (Page == EExoMainMenuPage::Saves || Page == EExoMainMenuPage::Root)
	{
		bSavesDirty = true;
	}
}

// ============================================================================ main menu actions

void UExoUISubsystem::RefreshSaves()
{
	bSavesDirty = true;
	RebuildSaves();
}

void UExoUISubsystem::RebuildSaves()
{
	Saves.Reset();
	bSavesDirty = false;

	const FString Root = FPaths::Combine(FPaths::ProjectSavedDir(), GSaveRootDir);
	IFileManager& FM = IFileManager::Get();
	if (!FM.DirectoryExists(*Root))
	{
		return;
	}

	TArray<FString> Dirs;
	FM.FindFiles(Dirs, *(Root / TEXT("*")), false, true);
	for (const FString& Dir : Dirs)
	{
		const FString SlotDir = Root / Dir;
		const FString ManifestPath = SlotDir / TEXT("world.exom");
		if (!FM.FileExists(*ManifestPath))
		{
			continue; // not a save slot
		}

		FExoSaveInfo Info;
		Info.Slot = Dir;
		Info.DisplayName = Dir;

		// Manifest header: uint32 Magic, uint32 Version, uint32 WorldSeed.
		TArray<uint8> Header;
		if (FFileHelper::LoadFileToArray(Header, *ManifestPath) && Header.Num() >= 12)
		{
			FMemoryReader Reader(Header);
			uint32 Magic = 0;
			uint32 Version = 0;
			uint32 Seed = 0;
			Reader << Magic << Version << Seed;
			if (Magic == GManifestMagic)
			{
				Info.Version = static_cast<int32>(Version);
				Info.Seed = Seed;
			}
		}

		// Folder size + newest modification time.
		TArray<FString> Files;
		FM.FindFilesRecursive(Files, *SlotDir, TEXT("*"), true, false);
		int64 TotalBytes = 0;
		FDateTime Newest = FDateTime::MinValue();
		for (const FString& File : Files)
		{
			const FFileStatData Stat = FM.GetStatData(*File);
			if (!Stat.bIsValid || Stat.bIsDirectory)
			{
				continue;
			}
			TotalBytes += Stat.FileSize;
			if (Stat.ModificationTime > Newest)
			{
				Newest = Stat.ModificationTime;
			}
		}
		Info.SizeBytes = TotalBytes;
		Info.Modified = Newest;

		Saves.Add(MoveTemp(Info));
	}

	// Newest first.
	Saves.Sort([](const FExoSaveInfo& A, const FExoSaveInfo& B)
	{
		if (A.Modified != B.Modified)
		{
			return A.Modified > B.Modified;
		}
		return A.Slot < B.Slot;
	});

	UE_LOG(LogExoWorld, Verbose, TEXT("ExoUI: %d save slot(s) found in %s."), Saves.Num(), *Root);
}

FString UExoUISubsystem::GetLastSaveSlot() const
{
	FString Slot;
	if (GConfig && GConfig->GetString(GUISection, GLastSaveKey, Slot, GGameUserSettingsIni) && !Slot.IsEmpty())
	{
		return Slot;
	}
	if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
	{
		if (!Settings->SaveSlot.IsEmpty())
		{
			return Settings->SaveSlot;
		}
	}
	UExoUISubsystem* MutableThis = const_cast<UExoUISubsystem*>(this);
	if (Saves.Num() == 0 && bSavesDirty)
	{
		MutableThis->RebuildSaves();
	}
	return Saves.Num() > 0 ? Saves[0].Slot : FString();
}

void UExoUISubsystem::ContinueGame()
{
	if (State != EExoUIState::MainMenu)
	{
		return;
	}
	const FString Last = GetLastSaveSlot();
	AExoWorldManager* Manager = GetWorldManager();
	const FString Booted = Manager ? Manager->GetSaveSlot() : FString();
	if (Manager && Manager->IsWorldReady() && (Last.IsEmpty() || Last == Booted))
	{
		// The booted preview world is the last save: enter gameplay right away.
		StartGameplay();
		return;
	}
	if (!Last.IsEmpty())
	{
		LoadSave(Last);
		return;
	}
	StartGameplay();
}

void UExoUISubsystem::LoadSave(const FString& Slot)
{
	const FString CleanSlot = SanitizeSlotName(Slot, FString());
	if (CleanSlot.IsEmpty())
	{
		return;
	}
	const FString Options = FString::Printf(TEXT("SaveSlot=%s&SkipMenu=1&Quality=%s"), *CleanSlot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	ReopenLevelWithOptions(Options, false);
}

void UExoUISubsystem::DeleteSave(const FString& Slot)
{
	if (Slot.IsEmpty() || Slot.Contains(TEXT("/")) || Slot.Contains(TEXT("\\")) || Slot.Contains(TEXT("..")))
	{
		return;
	}
	const FString SlotDir = FPaths::Combine(FPaths::ProjectSavedDir(), GSaveRootDir, Slot);
	IFileManager& FM = IFileManager::Get();
	if (FM.DirectoryExists(*SlotDir))
	{
		FM.DeleteDirectory(*SlotDir, false, true);
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: deleted save slot '%s'."), *Slot);
	}
	RefreshSaves();
}

void UExoUISubsystem::StartNewWorld()
{
	const FDateTime Now = FDateTime::Now();
	const FString Slot = FString::Printf(TEXT("World_%s"), *Now.ToString(TEXT("%Y%m%d_%H%M%S")));
	const FString Options = FString::Printf(TEXT("SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=%s"), *Slot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	ReopenLevelWithOptions(Options, false);
}

void UExoUISubsystem::HostGame(uint32 Seed, const FString& Slot)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const ENetMode NetMode = World->GetNetMode();
	if (NetMode == NM_Client || NetMode == NM_DedicatedServer)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: HostGame is only available on a standalone/listen host."));
		return;
	}
	const FString CleanSlot = SanitizeSlotName(Slot, TEXT("MP_Server"));
	const FString Options = FString::Printf(TEXT("Seed=%u&SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=%s"),
		Seed, *CleanSlot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: hosting listen server (seed=%u, slot=%s)."), Seed, *CleanSlot);
	ReopenLevelWithOptions(Options, true);
}

void UExoUISubsystem::JoinGame(const FString& Address)
{
	if (State == EExoUIState::Boot)
	{
		return;
	}
	FString Addr = Address.TrimStartAndEnd();
	if (Addr.IsEmpty())
	{
		return;
	}
	AExoPlayerController* PC = GetExoPC();
	if (!PC)
	{
		return;
	}
	if (bWorldPauseApplied)
	{
		PC->SetPause(false);
		bWorldPauseApplied = false;
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: joining server '%s'."), *Addr);
	PC->ClientTravel(Addr, TRAVEL_Absolute);
}

void UExoUISubsystem::ReopenLevelWithOptions(const FString& Options, bool bListen)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Persist the world we are leaving (authority only) and all pending config writes.
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		if (Manager->IsAuthoritative())
		{
			Manager->SaveNow();
		}
	}
	if (bWorldPauseApplied)
	{
		if (AExoPlayerController* PC = GetExoPC())
		{
			PC->SetPause(false);
		}
		bWorldPauseApplied = false;
	}

	// Remove our widgets right away so nothing stale lingers over the loading transition.
	FExoUIRuntime& RT = RuntimeOf(this);
	if (GEngine && GEngine->GameViewport)
	{
		SyncOneWidget(MainMenuWidget, false, ZOrderMainMenu, RT.bMenuAdded);
		SyncOneWidget(HudWidget, false, ZOrderHud, RT.bHudAdded);
		SyncOneWidget(InventoryWidget, false, ZOrderInventory, RT.bInvAdded);
	}
	if (GConfig)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}

	if (bListen)
	{
		// ServerTravel URL: "/Game/Maps/ExoWorld?listen?Key=Value&Key=Value" (the game mode accepts '?' and '&').
		const FString Url = FString::Printf(TEXT("/Game/Maps/%s?listen?%s"), GMapPackage, *Options);
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: ServerTravel %s"), *Url);
		World->ServerTravel(Url, true, false);
	}
	else
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: OpenLevel %s?%s"), GMapPackage, *Options);
		UGameplayStatics::OpenLevel(this, FName(GMapPackage), true, Options);
	}
}

void UExoUISubsystem::QuitToMainMenu()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (World->GetNetMode() == NM_Client)
	{
		return; // remote clients simply disconnect with the server
	}
	AExoWorldManager* Manager = GetWorldManager();
	const FString Slot = SanitizeSlotName(Manager ? Manager->GetSaveSlot() : FString(TEXT("Stage1")), TEXT("Stage1"));
	const uint32 Seed = Manager ? Manager->GetWorldSeed() : 0u;
	// No SkipMenu option: the game mode boots into the main menu over this world.
	const FString Options = FString::Printf(TEXT("Seed=%u&SaveSlot=%s&Quality=%s"),
		Seed, *Slot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	ReopenLevelWithOptions(Options, false);
}

void UExoUISubsystem::QuitToDesktop()
{
	if (AExoWorldManager* Manager = GetWorldManager())
	{
		if (Manager->IsAuthoritative())
		{
			Manager->SaveNow();
		}
	}
	if (GConfig)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}
	FPlatformMisc::RequestExit(false);
}

void UExoUISubsystem::RequestExitGame()
{
	QuitToDesktop();
}

// ============================================================================ settings

int32 UExoUISubsystem::GetSettingInt(const TCHAR* Key, int32 Default) const
{
	int32 Value = Default;
	if (GConfig && GConfig->GetInt(GSettingsSection, Key, Value, GGameUserSettingsIni))
	{
		return Value;
	}
	return Default;
}

float UExoUISubsystem::GetSettingFloat(const TCHAR* Key, float Default) const
{
	float Value = Default;
	if (GConfig && GConfig->GetFloat(GSettingsSection, Key, Value, GGameUserSettingsIni))
	{
		return Value;
	}
	return Default;
}

FString UExoUISubsystem::GetSettingString(const TCHAR* Key, const FString& Default) const
{
	FString Value;
	if (GConfig && GConfig->GetString(GSettingsSection, Key, Value, GGameUserSettingsIni))
	{
		return Value;
	}
	return Default;
}

void UExoUISubsystem::SetSettingInt(const TCHAR* Key, int32 Value)
{
	if (GConfig)
	{
		GConfig->SetInt(GSettingsSection, Key, Value, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::SetSettingFloat(const TCHAR* Key, float Value)
{
	if (GConfig)
	{
		GConfig->SetFloat(GSettingsSection, Key, Value, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::SetSettingString(const TCHAR* Key, const FString& Value)
{
	if (GConfig)
	{
		GConfig->SetString(GSettingsSection, Key, *Value, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::LoadUserSettings()
{
	if (!GConfig)
	{
		return;
	}
	bool bWroteDefaults = false;
	auto EnsureFloat = [&](const TCHAR* Key, float Default)
	{
		float Value = 0.0f;
		if (!GConfig->GetFloat(GSettingsSection, Key, Value, GGameUserSettingsIni))
		{
			GConfig->SetFloat(GSettingsSection, Key, Default, GGameUserSettingsIni);
			bWroteDefaults = true;
		}
	};
	auto EnsureInt = [&](const TCHAR* Key, int32 Default)
	{
		int32 Value = 0;
		if (!GConfig->GetInt(GSettingsSection, Key, Value, GGameUserSettingsIni))
		{
			GConfig->SetInt(GSettingsSection, Key, Default, GGameUserSettingsIni);
			bWroteDefaults = true;
		}
	};

	// First run: seed resolution / window mode from the engine's current user settings.
	int32 ResX = 1920;
	int32 ResY = 1080;
	int32 WindowMode = 1;
	if (GEngine)
	{
		if (UGameUserSettings* GUS = GEngine->GetGameUserSettings())
		{
			// Prefer the desktop resolution for the persisted display mode (the window may be booted at any size).
			const FIntPoint Desk = GUS->GetDesktopResolution();
			const FIntPoint Res = Desk.X >= 640 && Desk.Y >= 360 ? Desk : GUS->GetScreenResolution();
			if (Res.X >= 640 && Res.Y >= 360)
			{
				ResX = Res.X;
				ResY = Res.Y;
			}
			const EWindowMode::Type Mode = GUS->GetFullscreenMode();
			WindowMode = Mode == EWindowMode::Windowed ? 0 : (Mode == EWindowMode::WindowedFullscreen ? 1 : 2);
		}
	}

	float PresetVD = 0.6f;
	int32 PresetShadow = 0;
	int32 PresetAA = 1;
	ExoPresetDisplayDefaults(UExoWorldSettings::Get()->Quality, PresetVD, PresetShadow, PresetAA);
	EnsureFloat(TEXT("FOV"), 92.0f);
	EnsureFloat(TEXT("ViewDistance"), PresetVD);
	EnsureInt(TEXT("ShadowQuality"), PresetShadow);
	EnsureInt(TEXT("AA"), PresetAA); // followed the active preset on first run (Medium: TAA = 1)
	EnsureFloat(TEXT("Volume"), 80.0f);
	EnsureInt(TEXT("ResX"), ResX);
	EnsureInt(TEXT("ResY"), ResY);
	EnsureInt(TEXT("WindowMode"), WindowMode);
	EnsureInt(TEXT("QualityPreset"), static_cast<int32>(UExoWorldSettings::Get()->Quality));

	if (bWroteDefaults)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::SaveUserSettings()
{
	if (!GConfig)
	{
		return;
	}
	// Keep the persisted quality preset aligned with what is applied right now.
	GConfig->SetInt(GSettingsSection, TEXT("QualityPreset"), static_cast<int32>(GetQualityPreset()), GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);

	// Anti-aliasing mode (0 = TSR, 1 = TAA) and master volume.
	const int32 AA = GetSettingInt(TEXT("AA"), 0);
	const FString AACmd = FString::Printf(TEXT("r.AntiAliasingMethod %d"), AA == 1 ? 2 : 4);
	if (AExoPlayerController* PC = GetExoPC())
	{
		PC->ConsoleCommand(AACmd, true);
	}
	else if (GEngine && GetWorld())
	{
		GEngine->Exec(GetWorld(), *AACmd);
	}
	FApp::SetVolumeMultiplier(FMath::Clamp(GetSettingFloat(TEXT("Volume"), 80.0f) / 100.0f, 0.0f, 1.0f));
}

EExoQualityPreset UExoUISubsystem::GetQualityPreset() const
{
	if (const UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(this))
	{
		return Quality->GetPreset();
	}
	const int32 Stored = GetSettingInt(TEXT("QualityPreset"), -1);
	if (Stored >= 0 && Stored <= 3)
	{
		return static_cast<EExoQualityPreset>(Stored);
	}
	return UExoWorldSettings::Get()->Quality;
}

void UExoUISubsystem::ApplyQualityPreset(EExoQualityPreset Preset)
{
	const EExoQualityPreset Clamped = static_cast<EExoQualityPreset>(FMath::Clamp(static_cast<int32>(Preset), 0, 3));
	if (UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(this))
	{
		Quality->ApplyPreset(Clamped, TEXT("UI"));
	}
	else if (UExoWorldSettings* Settings = GetMutableDefault<UExoWorldSettings>())
	{
		Settings->Quality = Clamped;
	}
	SetSettingInt(TEXT("QualityPreset"), static_cast<int32>(Clamped));
	// Re-align the advanced display overrides with the newly chosen preset's base values (the settings page can
	// then tune them individually; ApplyDisplaySettings runs right after with the same preset defaults).
	float PresetVD = 0.6f;
	int32 PresetShadow = 0;
	int32 PresetAA = 1;
	ExoPresetDisplayDefaults(Clamped, PresetVD, PresetShadow, PresetAA);
	SetSettingFloat(TEXT("ViewDistance"), PresetVD);
	SetSettingInt(TEXT("ShadowQuality"), PresetShadow);
	SetSettingInt(TEXT("AA"), PresetAA);
	if (GConfig)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::ApplyDisplaySettings(int32 ResX, int32 ResY, int32 WindowMode, float ViewDistanceScale, int32 ShadowQuality, float FieldOfView)
{
	const int32 ClampedX = FMath::Clamp(ResX, 640, 7680);
	const int32 ClampedY = FMath::Clamp(ResY, 360, 4320);
	const int32 ClampedWM = FMath::Clamp(WindowMode, 0, 2);
	const float ClampedVD = FMath::Clamp(ViewDistanceScale, 0.5f, 2.0f);
	const int32 ClampedShadow = FMath::Clamp(ShadowQuality, 0, 2);
	const float ClampedFOV = FMath::Clamp(FieldOfView, 60.0f, 120.0f);

	SetSettingInt(TEXT("ResX"), ClampedX);
	SetSettingInt(TEXT("ResY"), ClampedY);
	SetSettingInt(TEXT("WindowMode"), ClampedWM);
	SetSettingFloat(TEXT("ViewDistance"), ClampedVD);
	SetSettingInt(TEXT("ShadowQuality"), ClampedShadow);
	SetSettingFloat(TEXT("FOV"), ClampedFOV);

	// Resolution + window mode through the engine user settings.
	if (GEngine)
	{
		if (UGameUserSettings* GUS = GEngine->GetGameUserSettings())
		{
			GUS->SetScreenResolution(FIntPoint(ClampedX, ClampedY));
			const EWindowMode::Type Mode = ClampedWM == 0 ? EWindowMode::Windowed : (ClampedWM == 1 ? EWindowMode::WindowedFullscreen : EWindowMode::Fullscreen);
			GUS->SetFullscreenMode(Mode);
			GUS->ApplyResolutionSettings(false);
			GUS->SaveSettings();
		}
	}

	// Renderer cvars: view distance, shadows, FOV. AA + master volume are applied in SaveUserSettings().
	UWorld* World = GetWorld();
	AExoPlayerController* PC = GetExoPC();
	auto Exec = [&](const FString& Cmd)
	{
		if (PC)
		{
			PC->ConsoleCommand(Cmd, true);
		}
		else if (GEngine && World)
		{
			GEngine->Exec(World, *Cmd);
		}
	};
	Exec(FString::Printf(TEXT("r.ViewDistanceScale %0.2f"), ClampedVD));
	const TCHAR* Bias = ClampedShadow <= 0 ? TEXT("2.0") : (ClampedShadow == 1 ? TEXT("0.5") : TEXT("0"));
	Exec(TEXT("r.Shadow.Virtual.Enable 1"));
	Exec(FString::Printf(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional %s"), Bias));
	Exec(FString::Printf(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving %s"), Bias));

	if (PC)
	{
		if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn()))
		{
			if (UCameraComponent* CamComp = Char->GetCamera())
			{
				CamComp->SetFieldOfView(ClampedFOV);
			}
		}
	}

	if (GConfig)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}

// ============================================================================ character profile

void UExoUISubsystem::ApplyCharacterProfile(const FString& DisplayName, uint8 AccentIndex)
{
	AExoPlayerController* PC = GetExoPC();
	if (!PC)
	{
		return;
	}
	if (UExoProfileComponent* Profile = PC->GetProfile())
	{
		Profile->RequestSetProfile(DisplayName, static_cast<uint8>(AccentIndex % FMath::Max(1, 6)));
	}
}

// ============================================================================ input mode

void UExoUISubsystem::ApplyInputMode()
{
	UWorld* World = GetWorld();
	AExoPlayerController* PC = GetExoPC();
	if (!World || !PC || !PC->IsLocalController())
	{
		return;
	}
	if (State == EExoUIState::Boot)
	{
		return;
	}

	// Dropping held keys on every transition keeps movement/mining from sticking.
	PC->FlushPressedKeys();

	const bool bInventory = (State == EExoUIState::Gameplay) && bInventoryOpen;
	const bool bChat = (State == EExoUIState::Gameplay) && bChatInputOpen && !bInventoryOpen;
	const bool bMenu = (State == EExoUIState::MainMenu) || (State == EExoUIState::Paused);

	if (State == EExoUIState::Gameplay && !bInventory && !bChat)
	{
		// Pure gameplay: mouse captured, no cursor, keyboard focus back on the game viewport.
		FInputModeGameOnly Mode;
		Mode.SetConsumeCaptureMouseDown(false);
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = false;
		PC->SetIgnoreMoveInput(false);
		PC->SetIgnoreLookInput(false);
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocusToGameViewport();
		}
	}
	else if (bInventory)
	{
		// Inventory modal: cursor visible, widget focused for keyboard, character input locked.
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		if (InventoryWidget.IsValid())
		{
			Mode.SetWidgetToFocus(InventoryWidget);
		}
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = true;
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);
		if (InventoryWidget.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocus(InventoryWidget.ToSharedRef(), EFocusCause::SetDirectly);
		}
	}
	else if (bChat)
	{
		// Chat overlay: the HUD widget owns the keyboard; the OS cursor stays hidden like a classic chat line.
		FInputModeUIOnly Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		if (HudWidget.IsValid())
		{
			Mode.SetWidgetToFocus(HudWidget);
		}
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = false;
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);
		if (HudWidget.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocus(HudWidget.ToSharedRef(), EFocusCause::SetDirectly);
		}
	}
	else if (bMenu)
	{
		// Main menu / pause overlay: UI only, cursor visible, main-menu widget owns keyboard (Esc → OnEscape).
		FInputModeUIOnly Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		if (MainMenuWidget.IsValid())
		{
			Mode.SetWidgetToFocus(MainMenuWidget);
		}
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = true;
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);
		if (MainMenuWidget.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocus(MainMenuWidget.ToSharedRef(), EFocusCause::SetDirectly);
		}
	}
	else
	{
		// Fallback: behave like gameplay.
		FInputModeGameOnly Mode;
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = false;
		PC->SetIgnoreMoveInput(false);
		PC->SetIgnoreLookInput(false);
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocusToGameViewport();
		}
	}
}

void UExoUISubsystem::SetPausedInternal(bool bPaused)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (bPaused)
	{
		// Only a true standalone session pauses the world; listen servers keep simulating for their clients.
		if (!bWorldPauseApplied && World->GetNetMode() == NM_Standalone)
		{
			if (AExoPlayerController* PC = GetExoPC())
			{
				PC->SetPause(true);
				bWorldPauseApplied = true;
			}
		}
	}
	else if (bWorldPauseApplied)
	{
		if (AExoPlayerController* PC = GetExoPC())
		{
			PC->SetPause(false);
		}
		bWorldPauseApplied = false;
	}
}

// ============================================================================ widgets & camera

void UExoUISubsystem::EnsureWidgets()
{
	if (!GEngine || !GEngine->GameViewport)
	{
		return;
	}
	if (!MainMenuWidget.IsValid())
	{
		MainMenuWidget = ExoUI::CreateMainMenuWidget(this);
	}
	if (!HudWidget.IsValid())
	{
		HudWidget = ExoUI::CreateHudWidget(this);
	}
	if (!InventoryWidget.IsValid())
	{
		InventoryWidget = ExoUI::CreateInventoryWidget(this);
	}
}

void UExoUISubsystem::UpdateMenuCamera(float DeltaSeconds)
{
	if (!MenuCamera)
	{
		return;
	}
	MenuCameraTime += FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	const float T = MenuCameraTime;
	const FVector Fwd = FRotator(0.0f, MenuCameraYaw, 0.0f).Vector();
	const FVector Right = FVector(-Fwd.Y, Fwd.X, 0.0f);

	// Slow cinematic drift: lateral sway + gentle dolly + a hint of vertical bob and yaw sway.
	const FVector Loc = MenuCameraBase
		+ Right * (FMath::Sin(T * 0.10f) * 170.0f)
		+ Fwd * (FMath::Sin(T * 0.063f + 0.7f) * 75.0f)
		+ FVector(0.0, 0.0, FMath::Sin(T * 0.14f) * 14.0f);
	const float Yaw = MenuCameraYaw + FMath::Sin(T * 0.085f) * 2.4f;
	const float Pitch = -3.5f + FMath::Sin(T * 0.05f + 1.2f) * 0.9f;
	MenuCamera->SetActorLocationAndRotation(Loc, FRotator(Pitch, Yaw, 0.0f), false, nullptr, ETeleportType::TeleportPhysics);
}

void UExoUISubsystem::DestroyMenuCamera()
{
	if (MenuCamera)
	{
		if (AExoPlayerController* PC = GetExoPC())
		{
			if (PC->GetViewTarget() == MenuCamera && PC->GetPawn())
			{
				PC->SetViewTargetWithBlend(PC->GetPawn(), 0.0f);
			}
		}
		MenuCamera->Destroy();
		MenuCamera = nullptr;
	}
	bMenuCameraActive = false;
}
