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

// ---------------------------------------------------------------------------- Stage 5.6 expanded graphics settings helpers
// Pure, engine-independent mappings shared by UExoUISubsystem, SExoMainMenu and the self-tests.
namespace ExoGraphics
{
	/** Shadow level: 0 = Off, 1 = Low, 2 = Medium, 3 = High. */
	enum EShadowLevel : int32 { ShadowOff = 0, ShadowLow = 1, ShadowMedium = 2, ShadowHigh = 3 };
	/** Anti-aliasing mode: 0 = Off, 1 = FXAA, 2 = TAA, 3 = TSR. */
	enum EAntiAliasing : int32 { AAOff = 0, AAFXAA = 1, AATAA = 2, AATSR = 3 };
	/** Clouds: 0 = Off, 1 = Lite, 2 = Full. */
	enum EClouds : int32 { CloudsOff = 0, CloudsLite = 1, CloudsFull = 2 };

	/** A full set of Graphics-page values (draft / persisted / preset defaults). Every toggle has a full "off" value. */
	struct FValues
	{
		float ViewDistance = 0.6f;           // r.ViewDistanceScale 0.20..1.50
		int32 ShadowLevel = 2;               // 0 off, 1 low, 2 medium, 3 high
		int32 AntiAliasing = 2;              // 0 off, 1 FXAA, 2 TAA, 3 TSR
		int32 LumenGI = 1;                   // 0/1 (r.DynamicGlobalIlluminationMethod + r.Lumen.DiffuseIndirect.Allow)
		int32 Reflections = 0;               // 0/1 (r.Lumen.Reflections.Allow)
		int32 Bloom = 1;                     // 0/1 (r.BloomQuality)
		int32 MotionBlur = 0;                // 0/1 (r.MotionBlurQuality)
		int32 LensFlare = 0;                 // 0/1 (r.LensFlareQuality)
		int32 Clouds = 2;                    // 0 off, 1 lite, 2 full (Exo.Sky.Clouds)
		int32 MountainFog = 1;               // 0/1 (Exo.Sky.MountainFog)
		int32 SkyBodies = 1;                 // 0/1 stars + moon (Exo.Sky.Stars / Exo.Sky.Moon)
		int32 WaterQuality = 1;              // 0..3 (Exo.Water.Quality)
		int32 WaterMist = 1;                 // 0/1 (Exo.Water.Mist)
		int32 FarTerrain = 1;                // 0/1 (Exo.FarTerrain)
		float FarTerrainDistance = 2800.0f;  // meters 400..4000 (Exo.FarTerrain.Distance cm)
		float GrassDensity = 1.0f;           // 0..1 grass + shrubs density scale (0 = off)
		int32 Animations = 1;                // 0/1 spawn grow animations + wind (Exo.Veg/Tree/Rock.SpawnAnim, Exo.Wind.Enable)
		int32 ScreenPercentage = 100;        // 50..100 (r.ScreenPercentage)
		int32 MaxFPS = 0;                    // 0 = unlimited, or 30/60/75/90/120/144/165/240 (t.MaxFPS)
		int32 VSync = 0;                     // 0/1 (r.VSync + GUS)
	};

	/** Preset defaults: PresetIndex matches EExoQualityPreset (0 Low, 1 Medium, 2 High, 3 Ultra); bMinimum = one-click weak-PC preset. */
	EXOWORLD_API FValues DefaultsForPreset(int32 PresetIndex, bool bMinimum);
	EXOWORLD_API int32 ClampShadowLevel(int32 In);
	EXOWORLD_API int32 ClampAntiAliasing(int32 In);
	/** 0 = unlimited, otherwise snaps to the nearest allowed cap (30/60/75/90/120/144/165/240). */
	EXOWORLD_API int32 ClampMaxFPS(int32 In);
	/** r.AntiAliasingMethod for a mode: 0 None, 1 FXAA, 2 TAA, 4 TSR. */
	EXOWORLD_API int32 AAMethodForMode(int32 Mode);
	/** Legacy binary 'AA' key value (1 = TAA, 0 = TSR-like) for a mode. */
	EXOWORLD_API int32 LegacyAAForMode(int32 Mode);
	/** Legacy 'AA' key (0 = TSR, 1 = TAA) -> mode. */
	EXOWORLD_API int32 ModeFromLegacyAA(int32 LegacyAA);
	/** r.ShadowQuality for a level (0 Off, 1, 2, 3). */
	EXOWORLD_API int32 ShadowCVarQualityForLevel(int32 Level);
	/** r.DistanceFieldShadowing for a level (off only when shadows are off). */
	EXOWORLD_API int32 ShadowDistanceFieldForLevel(int32 Level);
	/** r.ContactShadows for a level (on for Medium/High). */
	EXOWORLD_API int32 ShadowContactForLevel(int32 Level);
	/** VSM directional LOD bias for a level: "2.0" (Off/Low/Medium = half-resolution VSM, matches GCVarsLow/Medium), "0" (High = full resolution, matches GCVarsHigh). */
	EXOWORLD_API const TCHAR* ShadowBiasForLevel(int32 Level);
	/** Stage 5.7: VSM bias for a shadow level in the context of the active preset: Ultra + High shadows = "-0.5" (sharper VSM, GCVarsUltra), otherwise ShadowBiasForLevel(). */
	EXOWORLD_API const TCHAR* ShadowBiasForPresetLevel(int32 Level, int32 PresetIndex);
	/** r.BloomQuality used when Bloom is on (Low 2, Medium 3, High 4, Ultra 5). */
	EXOWORLD_API int32 BloomQualityForPreset(int32 PresetIndex);
	EXOWORLD_API float ClampViewDistance(float In);             // 0.20..1.50
	EXOWORLD_API float ClampScreenPercentage(float In);         // 50..100
	EXOWORLD_API float ClampGrassDensity(float In);             // 0..1
	EXOWORLD_API float ClampFarTerrainMeters(float In);         // 400..4000
	EXOWORLD_API int32 ClampWaterQuality(int32 In);             // 0..3
	EXOWORLD_API int32 ClampClouds(int32 In);                   // 0..2
	/** Allowed FPS caps in display order (the first entry 0 = unlimited). */
	EXOWORLD_API const TArray<int32>& MaxFPSOptions();

	// ------------------------------------------------------------------------ Stage 5.7 stored-settings / preset reconciliation
	/**
	 * [ExoWorld.Settings] bookkeeping keys (Stage 5.7):
	 *   GraphicsPresetApplied  = EncodeAppliedGraphicsPreset(preset, minimum) of the preset whose defaults were last
	 *                            written into the individual graphics keys (0..3 = Low..Ultra, +4 = «Минимум»).
	 *                            Missing key = legacy save (pre-5.7): its keys are kept on first load.
	 *   GraphicsTableVersion   = schema / table revision of the stored key set (diagnostics + ExoGraphicsReport).
	 *   SettingsVersion        = 2 (Stage 5.6 layout migration marker, unchanged).
	 */
	EXOWORLD_API int32 EncodeAppliedGraphicsPreset(int32 PresetIndex, bool bMinimum);
	/** Preset index 0..3 decoded from GraphicsPresetApplied, or -1 for a missing/invalid value. */
	EXOWORLD_API int32 DecodeAppliedGraphicsPreset(int32 Encoded);
	/** True when the encoded GraphicsPresetApplied value belongs to the «Минимум (слабый ПК)» preset. */
	EXOWORLD_API bool IsAppliedGraphicsPresetMinimum(int32 Encoded);
	/** Current revision of the stored graphics key set (GraphicsTableVersion). */
	EXOWORLD_API int32 GraphicsTableVersion();

	/**
	 * Pure decision (headless-testable): should the individual graphics keys be overwritten with the active preset's
	 * defaults (ExoGraphics::DefaultsForPreset)?
	 *   - bExplicitPresetApply (console ExoQuality / Exo.Quality change, UI preset apply): always YES.
	 *   - stored QualityPreset differs from the active preset (URL ?Quality=, -Quality=, Exo.Quality, ini): YES.
	 *   - GraphicsPresetApplied (AppliedGraphicsPreset) >= 0 and differs from the active preset or from the
	 *     «Минимум» state (StoredMinPreset): YES.
	 *   - legacy save without GraphicsPresetApplied (INDEX_NONE) and the same preset: NO -> keep the user's keys.
	 *   - first run / steady state: NO (defaults are / were already written).
	 */
	EXOWORLD_API bool ShouldReseedGraphicsKeys(bool bExplicitPresetApply, int32 StoredQualityPreset, int32 AppliedGraphicsPreset, int32 StoredMinPreset, int32 ActivePresetIndex);
}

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
	/** Active tab of the base panel: 0 Overview, 1 Component crafting, 2 Inventories, 3 Access, 4 Movement (Stage 5.6 / 6.0 3D), 5 Mechanisms (Stage 6.0). */
	int32 GetBasePanelTab() const { return BasePanelTab; }
	void SetBasePanelTab(int32 Tab);
	/** QA debug hook: jumps the base panel to a tab (0..5); also stores the tab for the next open. */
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

	// ------------------------------------------------------------------ Stage 5.6 multiplayer UI (pause LAN + host saved world)
	/**
	 * Pause menu «Открыть мир для сети» / "Open world to LAN": reopens the CURRENT local standalone world as a listen
	 * server without touching its save (same seed + slot, progress kept):
	 *   ServerTravel("/Game/Maps/ExoWorld?listen?Seed=<current>&SaveSlot=<current>&ResetSave=0&SkipMenu=1&Quality=<preset>")
	 * Ignored (log + return) when the world is not NM_Standalone (already a client / listen server / dedicated server).
	 * After the reload the host gets a one-shot chat system notice + toast + log with the address to share.
	 */
	void HostCurrentWorldAsLan();
	/**
	 * Multiplayer page «Открыть для сети» / "Host selected world": loads a SAVED local world (existing slot, saved seed
	 * from the manifest, progress kept) as a listen server:
	 *   ServerTravel("/Game/Maps/ExoWorld?listen?Seed=<save seed>&SaveSlot=<slot>&ResetSave=0&SkipMenu=1&Quality=<preset>")
	 * Ignored when the slot has no local save or the caller is a client / dedicated server.
	 */
	void HostSavedWorld(const FString& Slot);
	/** "ip:port" the listen host shares with friends (detected local IPv4 + World->URL.Port, else 7777). */
	FString GetLanHostAddress() const;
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
	/** Stage 5.6: ShadowLevel is 0 Off / 1 Low / 2 Medium / 3 High; also applies VSync, all renderer cvars and the camera FOV. */
	void ApplyDisplaySettings(int32 ResX, int32 ResY, int32 WindowMode /*0 windowed,1 borderless fullscreen,2 exclusive*/, float ViewDistanceScale, int32 ShadowLevel /*0 off,1 low,2 med,3 high*/, float FieldOfView);
	void SaveUserSettings();
	void LoadUserSettings();
	/**
	 * Stage 5.7: reconciles [ExoWorld.Settings] with a preset applied by UExoQualitySubsystem (polled from Tick via
	 * GetPresetApplySerial()). bExplicitPresetApply = console ExoQuality / Exo.Quality change: always overwrites the
	 * individual graphics keys with ExoGraphics::DefaultsForPreset(NewPreset) and applies them. Otherwise only when the
	 * stored keys belong to a different preset / «Минимум» state (ShouldReseedGraphicsKeys); a legacy save with the same
	 * preset keeps the user's keys and just gets stamped with GraphicsPresetApplied.
	 */
	void OnQualityPresetChanged(EExoQualityPreset NewPreset, bool bExplicitPresetApply);
	/** Stage 5.6: reads every expanded graphics key from [ExoWorld.Settings] (with safe defaults) into one value set. */
	ExoGraphics::FValues GetStoredGraphicsValues() const;
	/** Stage 5.6: applies all persisted graphics keys now (renderer cvars, sky/water/far terrain, veg density, wind, FPS cap, VSync, FOV). */
	void ApplyGraphicsSettings();
	/** Stage 5.6: logs the persisted graphics keys + effective cvar values (console command ExoGraphicsReport). */
	void LogGraphicsSettingsReport(const TCHAR* Reason) const;
	/** Stage 5.6: primary desktop resolution (fallback 1920x1080) — default resolution for borderless fullscreen. */
	FIntPoint GetDesktopResolution() const;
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
	/** Stage 5.6: after a UI-started listen-server travel, posts the host address notice once (chat system line + toast + log). */
	void AnnounceHostInfoIfPending();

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

	// Stage 5.6: one-shot re-apply of the persisted graphics settings on the first tick after the world began play
	// (UExoQualitySubsystem::OnWorldBeginPlay applies its preset cvars after our Initialize(), so this restores the
	// user's individual overrides on top of the preset).
	bool bGraphicsSettingsPending = true;
	/** Stage 5.7: last UExoQualitySubsystem::GetPresetApplySerial() processed by Tick. */
	uint32 LastSeenPresetApplySerial = 0;
};
