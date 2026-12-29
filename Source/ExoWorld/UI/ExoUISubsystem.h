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
// the Stage 5 structure control panel (F on a completed functional block; OpenControlPanel/CloseControlPanel),
// the Stage 5.2 base control panel (F on a completed BasePanel block; OpenBasePanel/CloseBasePanel — overview,
// component crafting, base↔base / base↔player item transfer, access rights, respawn point), the Stage 5.2 death /
// spawn-select screen (ShowSpawnSelect/HideSpawnSelect; Esc does not dismiss it) and Chat input (overlay inside the HUD).
// IsGameplayInputBlocked() covers all of them; ApplyInputMode() shows the cursor while a modal is open.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Widgets/SWidget.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Construction/ExoBaseSummary.h"
#include "Stage4/ExoStage4Types.h"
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

/** Stage 5.5 (Agent PICKUPS): one line of the top-of-screen "picked up" feed. */
struct FExoPickupFeedEntry
{
	FName ItemId;
	int32 Count = 0;
	/** FPlatformTime::Seconds() when the line first appeared (fade/slide-in reference). */
	double FirstAddedTime = 0.0;
	/** FPlatformTime::Seconds() of the last added batch (duplicates within the merge window accumulate here). */
	double LastAddedTime = 0.0;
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
	/** True while a UI surface owns the mouse/keyboard (main menu, pause, inventory, chat input, control panel, base panel, spawn select). */
	bool IsGameplayInputBlocked() const { return State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen; }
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

	// ------------------------------------------------------------------ base control panel modal (Stage 5.2)
	/**
	 * Opens the base control panel on a completed BasePanel block (StructureId + BlockIndex from ExoInteraction).
	 * Closes the inventory / chat / control panel modals, requests the player list from the server (both host and
	 * client call PC->Server_RequestPlayerList(); the host executes locally) and refreshes the structure snapshot view.
	 * Invalid / missing BlockIndex falls back to the first complete BasePanel block, then the first functional block.
	 */
	void OpenBasePanel(int32 StructureId, int32 BlockIndex);
	void CloseBasePanel();
	bool IsBasePanelOpen() const { return bBasePanelOpen; }
	int32 GetBasePanelStructureId() const { return BasePanelStructureId; }
	int32 GetBasePanelBlockIndex() const { return BasePanelBlockIndex; }
	/** Active tab of the base panel: 0 Overview, 1 Component crafting, 2 Inventories, 3 Access, 4 Movement (Stage 5.6). */
	int32 GetBasePanelTab() const { return BasePanelTab; }
	void SetBasePanelTab(int32 Tab);
	/** QA debug hook: jumps the base panel to a tab (0..4); also stores the tab for the next open. */
	void SetBasePanelQATab(int32 Tab);
	/**
	 * Sidebar selection of the base panel. SelA / SelB are block indices (INDEX_NONE = none) and InvA / InvB the
	 * inventory kind inside that block (0 = input/container storage, 1 = machine output).
	 */
	int32 GetBasePanelSelA() const { return BasePanelSelA; }
	int32 GetBasePanelSelB() const { return BasePanelSelB; }
	int32 GetBasePanelSelAInv() const { return BasePanelSelAInv; }
	int32 GetBasePanelSelBInv() const { return BasePanelSelBInv; }
	void SetBasePanelSelection(int32 InSelA, int32 InInvA, int32 InSelB, int32 InInvB);
	/**
	 * Sidebar click helper: selects BlockIndex as the primary storage (bAsSecondary = false, like Shift/right click:
	 * target storage B). Returns true when the block is a complete storage / machine block (the widget then switches
	 * to the Inventories tab for primary clicks). Non-storage functional blocks are ignored (returns false).
	 */
	bool SelectBasePanelBlock(int32 BlockIndex, bool bAsSecondary);

	// ------------------------------------------------------------------ pilot seat panel modal (Stage 5.4)
	/**
	 * Opens the pilot-seat control panel on a completed PilotSeat block (Client_OnPilotSeatChanged → here). It shares the
	 * base control panel widget, tabs and sidebar (Overview / Component crafting / Inventories / Access) and adds the
	 * «Динамика и плавучесть» card block on top of the Overview tab for mobile bases. Invalid / missing BlockIndex falls
	 * back to the first complete PilotSeat block, then the first functional block.
	 */
	void OpenPilotPanel(int32 StructureId, int32 BlockIndex);
	void ClosePilotPanel();
	bool IsPilotPanelOpen() const { return bPilotPanelOpen; }
	int32 GetPilotPanelStructureId() const { return PilotPanelStructureId; }
	int32 GetPilotPanelBlockIndex() const { return PilotPanelBlockIndex; }
	/** Structure id of whichever shared panel (base control panel or pilot seat panel) is open right now (0 = none). */
	int32 GetActivePanelStructureId() const { return bPilotPanelOpen ? PilotPanelStructureId : BasePanelStructureId; }

	// ------------------------------------------------------------------ death / spawn select modal (Stage 5.2)
	/** Shows the full-screen respawn point selection screen (Client_ShowSpawnSelect → here). */
	void ShowSpawnSelect(const TArray<FExoSpawnOption>& Options);
	void HideSpawnSelect();
	bool IsSpawnSelectOpen() const { return bSpawnSelectOpen; }
	/** Dead flag mirrored from the controller (SetPlayerDead(false) also hides the spawn select screen). */
	void SetPlayerDead(bool bDead);
	bool IsPlayerDead() const { return bPlayerDead; }
	/** Options currently listed by the spawn select screen (index 0 = start point). */
	const TArray<FExoSpawnOption>& GetSpawnOptions() const { return SpawnOptions; }
	/** Player list for the base panel «Access» tab (Client_ReceivePlayerList → here; cached in the controller too). */
	void SetPlayerList(const TArray<FExoPlayerInfo>& InPlayers);
	const TArray<FExoPlayerInfo>& GetPlayerList() const { return PlayerList; }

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
	/** Starts a new single-player world with the configured default seed (UExoWorldSettings::WorldSeed). */
	void StartNewWorld();
	/** Stage 5.3: starts a new single-player world with an explicit seed chosen on the Saves page (SaveSlot=World_<timestamp>). */
	void StartNewWorld(uint32 Seed);
	void HostGame(uint32 Seed, const FString& Slot);
	void JoinGame(const FString& Address);
	void QuitToMainMenu();
	void QuitToDesktop();
	/** Play sound/UI feedback? (no-op hook; optional). */
	void PlayUISound(FName SoundId) {}

	// ------------------------------------------------------------------ Stage 5.5 pickup feed (Agent PICKUPS)
	/**
	 * Adds Count x ItemId to the top-of-screen pickup feed. Duplicates of the same item within ~1.2 s of the last
	 * addition accumulate into the same line (count sums, display timer refreshes); at most 4 lines stay visible,
	 * older entries are dropped. Safe to call from anywhere (host / standalone / Client_ReceivePickupFeed).
	 */
	void PushPickupFeed(FName ItemId, int32 Count);
	/** Batched variant: every stack becomes (or merges into) a feed line in the same frame. */
	void PushPickupFeedBatch(const TArray<FExoItemStack>& Items);
	/** Oldest first; entries older than the hold+fade lifetime are still returned until pruned by PrunePickupFeed. */
	const TArray<FExoPickupFeedEntry>& GetPickupFeed() const { return PickupFeed; }
	/** Drops expired lines (called from Tick and by the HUD before painting). */
	void PrunePickupFeed();
	/** True while at least one feed line is still animating (the HUD keeps repainting anyway, QA hook). */
	bool HasActivePickupFeed() const;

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
	TSharedPtr<SWidget> GetBasePanelWidget() const { return BasePanelWidget; }
	TSharedPtr<SWidget> GetSpawnSelectWidget() const { return SpawnSelectWidget; }

private:
	void EnsureWidgets();
	void ApplyInputMode();
	/** Picks the initial storage A / target B for the shared base/pilot panel on StructureId. */
	void InitPanelSelection(const FExoStructure& Struct, int32 StructureId);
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

	// Stage 5.2: base control panel + death spawn-select state
	bool bBasePanelOpen = false;
	int32 BasePanelStructureId = 0;
	int32 BasePanelBlockIndex = INDEX_NONE;
	int32 BasePanelTab = 0;
	int32 BasePanelSelA = INDEX_NONE;
	int32 BasePanelSelAInv = 0;
	int32 BasePanelSelB = INDEX_NONE;
	int32 BasePanelSelBInv = 0;
	// Stage 5.4: pilot seat panel (shares the base panel widget / tab / selection state — only one is open at a time)
	bool bPilotPanelOpen = false;
	int32 PilotPanelStructureId = 0;
	int32 PilotPanelBlockIndex = INDEX_NONE;
	bool bSpawnSelectOpen = false;
	bool bPlayerDead = false;
	TArray<FExoSpawnOption> SpawnOptions;
	TArray<FExoPlayerInfo> PlayerList;

	TSharedPtr<SWidget> MainMenuWidget;
	TSharedPtr<SWidget> HudWidget;
	TSharedPtr<SWidget> InventoryWidget;
	TSharedPtr<SWidget> ControlPanelWidget;
	TSharedPtr<SWidget> BasePanelWidget;
	TSharedPtr<SWidget> SpawnSelectWidget;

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

	// Stage 5.5 pickup feed (oldest first, max 4 lines).
	TArray<FExoPickupFeedEntry> PickupFeed;
};
