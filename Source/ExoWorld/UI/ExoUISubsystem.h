// ExoWorld UI — centralized UI State Manager (single owner of: active screen/modal, cursor capture, character
// input lock, Escape priority, inventory tabs, viewport widget lifetime). No per-window keyboard handlers.
// Contract file — implemented by Agent UI-FOUNDATION (UI/ExoUISubsystem.cpp).
//
// States:
//   Boot      — world still booting (nothing shown or a thin loading state)
//   MainMenu  — full-screen main menu over the live 3D world backdrop (slow cinematic camera)
//   Gameplay  — playing: Slate HUD visible; Enter chat / I inventory / B build / Esc pause handled by the manager
//   Paused    — pause menu overlay (main-menu widget in pause mode); world paused in standalone only
// Modals inside Gameplay: Inventory panel (tabs: Inventory / Craft / Build; B opens it on the Build tab),
// the Stage 5 structure control panel (F on a completed functional block; OpenControlPanel/CloseControlPanel) and
// Chat input (overlay inside the HUD; blocks character input while typing).
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Widgets/SWidget.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "ExoUISubsystem.generated.h"

class AExoPlayerController;
class AExoWorldManager;
class UExoInventoryComponent;
class ACameraActor;

UENUM()
enum class EExoUIState : uint8
{
	Boot = 0,
	MainMenu = 1,
	Gameplay = 2,
	Paused = 3
};

UENUM()
enum class EExoMainMenuPage : uint8
{
	Root = 0,      // main buttons (Continue / Load / Network / Settings / Character / Exit)
	Saves = 1,     // saved worlds list + "New world"
	Network = 2,   // host / join page
	Settings = 3,  // graphics / sound / controls / network / interface categories
	Character = 4, // character editor (display name + accent colour)
	Pause = 5      // pause-root page (Continue / Settings / Character / Save & quit to menu / Exit)
};

UENUM()
enum class EExoInventoryTab : uint8
{
	Inventory = 0,
	Craft = 1,
	Build = 2
};

struct FExoSaveInfo
{
	FString Slot;
	FString DisplayName;
	FDateTime Modified;
	int64 SizeBytes = 0;
	uint32 Seed = 0;
	int32 Version = 0;
};

UCLASS()
class EXOWORLD_API UExoUISubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	static UExoUISubsystem* Get(const UObject* WorldContext);

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	// ------------------------------------------------------------------ state queries
	EExoUIState GetState() const { return State; }
	EExoMainMenuPage GetMenuPage() const { return MenuPage; }
	bool IsMainMenuVisible() const { return State == EExoUIState::MainMenu; }
	bool IsPausedMenuVisible() const { return State == EExoUIState::Paused; }
	bool IsInventoryOpen() const { return bInventoryOpen; }
	EExoInventoryTab GetInventoryTab() const { return InventoryTab; }
	/** True when the inventory panel was opened with B (build tab forced, compact "quick build" presentation). */
	bool IsQuickBuildOpen() const { return bInventoryOpen && bQuickBuild; }
	bool IsChatInputOpen() const { return bChatInputOpen; }
	/** Structure control panel modal (Stage 5): opened by F on a completed functional block. */
	bool IsControlPanelOpen() const { return bControlPanelOpen; }
	int32 GetControlPanelStructureId() const { return ControlPanelStructureId; }
	int32 GetControlPanelBlockIndex() const { return ControlPanelBlockIndex; }
	/** HUD is drawn in Gameplay and Paused (hidden in MainMenu; inventory / control panel overlay it). */
	bool IsHudVisible() const { return State == EExoUIState::Gameplay || State == EExoUIState::Paused; }
	/** True while a UI surface owns the mouse/keyboard (main menu, pause, inventory, chat input, control panel). */
	bool IsGameplayInputBlocked() const { return State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen || bControlPanelOpen; }
	/** True while the build-mode HUD hints should be visible. */
	bool IsBuildModeActive() const;

	AExoPlayerController* GetExoPC() const;
	AExoWorldManager* GetWorldManager() const;

	// ------------------------------------------------------------------ lifecycle / navigation
	/** Called by the controller once the world is ready: decides MainMenu vs Gameplay (SkipMenu / client / dedicated). */
	void HandleWorldReady(bool bSkipMenu);
	void StartMainMenu();
	void StartGameplay();
	void EnterPause();
	void ResumeFromPause();
	/** Opens the inventory modal from gameplay (default tab). */
	void OpenInventory(EExoInventoryTab Tab = EExoInventoryTab::Inventory);
	void CloseInventory();
	void SetInventoryTab(EExoInventoryTab Tab);
	/** B key: opens the quick build menu (inventory panel on the Build tab); if already open on Build, closes it. */
	void OpenBuildMenu();
	void OpenChatInput();
	void CloseChatInput();
	/** Opens the structure control panel on a functional block (falls back to the nearest functional block of the structure). */
	void OpenControlPanel(int32 StructureId, int32 BlockIndex);
	void CloseControlPanel();
	/** Selects another functional block of the currently open control panel (ignored when closed / invalid). */
	void SetControlPanelBlock(int32 BlockIndex);

	// ------------------------------------------------------------------ input entry points (called by AExoPlayerController / widgets)
	void OnGameKey_Inventory();
	void OnGameKey_Build();
	void OnGameKey_Chat();
	/** Escape priority: chat input → inventory → menu subpage → pause subpage/root → resume → open pause. */
	void OnEscape();
	/** Mouse wheel in gameplay: cycles the hotbar selection (-1/+1). Ignored while input is blocked. */
	void OnMouseWheel(float Delta);
	/**
	 * Shared double-right-click helper for the HUD hotbar (used by SExoHud, SExoInventory and SExoControlPanel):
	 * two right clicks on the same cell within 0.35 s send RequestClearHotbar (clears the item binding + pinned block).
	 */
	void HandleHotbarRightClick(int32 SlotIndex);
	void SetMainMenuPage(EExoMainMenuPage Page);

	// ------------------------------------------------------------------ main menu actions (SExoMainMenu → here)
	void ContinueGame();
	void RefreshSaves();
	const TArray<FExoSaveInfo>& GetSaves() const { return Saves; }
	bool HasAnySaves() const { return Saves.Num() > 0; }
	FString GetLastSaveSlot() const;
	void LoadSave(const FString& Slot);
	void DeleteSave(const FString& Slot);
	void StartNewWorld();
	void HostGame(uint32 Seed, const FString& Slot);
	void JoinGame(const FString& Address);
	void QuitToMainMenu();
	void QuitToDesktop();
	/** Play sound/UI feedback? (no-op hook; optional). */
	void PlayUISound(FName SoundId) {}

	// ------------------------------------------------------------------ settings (persisted in GameUserSettings.ini [ExoWorld.Settings])
	void ApplyQualityPreset(EExoQualityPreset Preset);
	EExoQualityPreset GetQualityPreset() const;
	void ApplyDisplaySettings(int32 ResX, int32 ResY, int32 WindowMode /*0 windowed,1 borderless fullscreen,2 exclusive*/, float ViewDistanceScale, int32 ShadowQuality /*0 low,1 med,2 high*/, float FieldOfView);
	void SaveUserSettings();
	void LoadUserSettings();
	int32 GetSettingInt(const TCHAR* Key, int32 Default) const;
	float GetSettingFloat(const TCHAR* Key, float Default) const;
	FString GetSettingString(const TCHAR* Key, const FString& Default) const;
	void SetSettingInt(const TCHAR* Key, int32 Value);
	void SetSettingFloat(const TCHAR* Key, float Value);
	void SetSettingString(const TCHAR* Key, const FString& Value);

	/** Character page: applies display name / accent to the local player's profile component. */
	void ApplyCharacterProfile(const FString& DisplayName, uint8 AccentIndex);
	void RequestExitGame();

	// ------------------------------------------------------------------ widgets
	TSharedPtr<SWidget> GetMainMenuWidget() const { return MainMenuWidget; }
	TSharedPtr<SWidget> GetHudWidget() const { return HudWidget; }
	TSharedPtr<SWidget> GetInventoryWidget() const { return InventoryWidget; }
	TSharedPtr<SWidget> GetControlPanelWidget() const { return ControlPanelWidget; }

private:
	void EnsureWidgets();
	void ApplyInputMode();
	void SetPausedInternal(bool bPaused);
	void UpdateMenuCamera(float DeltaSeconds);
	void DestroyMenuCamera();
	void ReopenLevelWithOptions(const FString& Options, bool bListen);
	void RebuildSaves();

	EExoUIState State = EExoUIState::Boot;
	EExoMainMenuPage MenuPage = EExoMainMenuPage::Root;
	bool bInventoryOpen = false;
	bool bQuickBuild = false;
	bool bChatInputOpen = false;
	bool bControlPanelOpen = false;
	int32 ControlPanelStructureId = 0;
	int32 ControlPanelBlockIndex = INDEX_NONE;
	EExoInventoryTab InventoryTab = EExoInventoryTab::Inventory;

	TSharedPtr<SWidget> MainMenuWidget;
	TSharedPtr<SWidget> HudWidget;
	TSharedPtr<SWidget> InventoryWidget;
	TSharedPtr<SWidget> ControlPanelWidget;

	UPROPERTY(Transient)
	TObjectPtr<ACameraActor> MenuCamera;

	FVector MenuCameraBase = FVector::ZeroVector;
	float MenuCameraYaw = 0.0f;
	float MenuCameraTime = 0.0f;

	TArray<FExoSaveInfo> Saves;
	bool bWorldPauseApplied = false;
	bool bMenuCameraActive = false;
	bool bSavesDirty = true;

	// Double right-click tracking for the HUD hotbar (HandleHotbarRightClick).
	int32 LastHotbarRClickSlot = INDEX_NONE;
	double LastHotbarRClickTime = -100.0;
};
