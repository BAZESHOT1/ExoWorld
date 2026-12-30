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
#include "Character/ExoSeatControl.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Containers/Ticker.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "IPAddress.h"
#include "SocketSubsystem.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/GameUserSettings.h"
#include "Gameplay/ExoGameMode.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Serialization/MemoryReader.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoProfileComponent.h"
#include "Widgets/SWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "Vegetation/ExoVegetationSubsystem.h"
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

// Stage 5 QA hooks (harmless debug cvars used by automated screenshots; never touched by gameplay code).
static int32 GExoUIQAPanel = -2;
static FAutoConsoleVariableRef CVarExoUIQAPanel(
	TEXT("Exo.UI.QAPanel"), GExoUIQAPanel,
	TEXT("ExoWorld UI QA: structure control panel. -2 = closed, -1 = open on the nearest functional block, >=0 = open on that block index."),
	ECVF_Cheat);

static int32 GExoUIQAPanelStruct = 0;
static FAutoConsoleVariableRef CVarExoUIQAPanelStruct(
	TEXT("Exo.UI.QAPanelStruct"), GExoUIQAPanelStruct,
	TEXT("ExoWorld UI QA: structure id for Exo.UI.QAPanel (0 = lowest existing structure id)."),
	ECVF_Cheat);

static int32 GExoUIQAPanelBlock = -1;
static FAutoConsoleVariableRef CVarExoUIQAPanelBlock(
	TEXT("Exo.UI.QAPanelBlock"), GExoUIQAPanelBlock,
	TEXT("ExoWorld UI QA: select a functional block index in the open control panel (live)."),
	ECVF_Cheat);

static int32 GExoUIQABuild = 0;
static FAutoConsoleVariableRef CVarExoUIQABuild(
	TEXT("Exo.UI.QABuild"), GExoUIQABuild,
	TEXT("ExoWorld UI QA: 1 = enter build mode with the Exo.UI.QABuildBlock block, 0 = exit build mode."),
	ECVF_Cheat);

static FString GExoUIQABuildBlock = TEXT("wood_wall");
static FAutoConsoleVariableRef CVarExoUIQABuildBlock(
	TEXT("Exo.UI.QABuildBlock"), GExoUIQABuildBlock,
	TEXT("ExoWorld UI QA: block id used by Exo.UI.QABuild 1 (default wood_wall)."),
	ECVF_Cheat);

// Stage 5.2 QA hooks (base control panel / spawn select preview; harmless debug cvars, never read by gameplay code).
static int32 GExoUIQABaseTab = -1;
static FAutoConsoleVariableRef CVarExoUIQABaseTab(
	TEXT("Exo.UI.QABaseTab"), GExoUIQABaseTab,
	TEXT("ExoWorld UI QA: base panel tab 0 Overview, 1 Component crafting, 2 Inventories, 3 Access, 4 Movement (3D + units), 5 Mechanisms (-1 = off)."),
	ECVF_Cheat);

static int32 GExoUIQABaseSelectBlock = -1;
static FAutoConsoleVariableRef CVarExoUIQABaseSelectBlock(
	TEXT("Exo.UI.QABaseSelectBlock"), GExoUIQABaseSelectBlock,
	TEXT("ExoWorld UI QA: select a block of the structure as the base panel storage A (block index, -1 = off)."),
	ECVF_Cheat);

static int32 GExoUIQASpawnSelect = 0;
static FAutoConsoleVariableRef CVarExoUIQASpawnSelect(
	TEXT("Exo.UI.QASpawnSelect"), GExoUIQASpawnSelect,
	TEXT("ExoWorld UI QA: 1 = preview the death / spawn-select screen with fake options, 0 = hide the preview."),
	ECVF_Cheat);

// Stage 5.4 QA hooks: pilot seat panel (harmless debug cvars).
static int32 GExoUIQAPilot = -2;
static FAutoConsoleVariableRef CVarExoUIQAPilot(
	TEXT("Exo.UI.QAPilot"), GExoUIQAPilot,
	TEXT("ExoWorld UI QA: pilot seat panel. -2 = closed, -1 = open on the first structure / first PilotSeat block (or first functional block), >=0 = open on that block index (see Exo.UI.QAPilotStruct)."),
	ECVF_Cheat);

static int32 GExoUIQAPilotStruct = 0;
static FAutoConsoleVariableRef CVarExoUIQAPilotStruct(
	TEXT("Exo.UI.QAPilotStruct"), GExoUIQAPilotStruct,
	TEXT("ExoWorld UI QA: structure id for Exo.UI.QAPilot (0 = auto)."),
	ECVF_Cheat);

// ============================================================================ Stage 5.6 expanded graphics settings helpers
// Pure mappings shared by the persisted settings, the Settings page draft and the self-tests.

namespace ExoGraphics
{
	FValues DefaultsForPreset(int32 PresetIndex, bool bMinimum)
	{
		FValues V;
		if (bMinimum)
		{
			// «Минимум (слабый ПК)»: everything off / lowest except the resolution and a 60 FPS cap.
			V.ViewDistance = 0.20f;
			V.ShadowLevel = ShadowOff;
			V.AntiAliasing = AAOff;
			V.LumenGI = 0;
			V.Reflections = 0;
			V.Bloom = 0;
			V.MotionBlur = 0;
			V.LensFlare = 0;
			V.Clouds = CloudsOff;
			V.MountainFog = 0;
			V.SkyBodies = 0;
			V.WaterQuality = 0;
			V.WaterMist = 0;
			V.FarTerrain = 0;
			V.FarTerrainDistance = 400.0f;
			V.GrassDensity = 0.0f;
			V.Animations = 0;
			V.ScreenPercentage = 50;
			V.MaxFPS = 60;
			V.VSync = 0;
			return V;
		}
		switch (static_cast<EExoQualityPreset>(FMath::Clamp(PresetIndex, 0, 3)))
		{
		case EExoQualityPreset::Low:
			// Mirrors GCVarsLow: Lumen GI off, TAA, VSM half-density bias 2.0, 50 % view distance, water Low without mist,
			// clouds off (Exo.Sky.Clouds 0), no mountain fog. Stage 5.7: Low is the "no fog" preset.
			V.ViewDistance = 0.5f; V.ShadowLevel = ShadowLow; V.AntiAliasing = AATAA;
			V.LumenGI = 0; V.Reflections = 0; V.Bloom = 1; V.Clouds = CloudsOff;
			V.MountainFog = 0;
			V.WaterQuality = 0; V.WaterMist = 0;
			break;
		case EExoQualityPreset::High:
			// Mirrors GCVarsHigh: TSR, Lumen SPG GI + Lumen reflections, full-res VSM (bias 0), water High, clouds full.
			V.ViewDistance = 1.0f; V.ShadowLevel = ShadowHigh; V.AntiAliasing = AATSR;
			V.LumenGI = 1; V.Reflections = 1; V.Bloom = 1; V.Clouds = CloudsFull;
			V.WaterQuality = 2; V.WaterMist = 1;
			break;
		case EExoQualityPreset::Ultra:
			// Mirrors GCVarsUltra: High + water Ultra (shrub shadows ON via the preset table, still off in the UI key).
			V.ViewDistance = 1.0f; V.ShadowLevel = ShadowHigh; V.AntiAliasing = AATSR;
			V.LumenGI = 1; V.Reflections = 1; V.Bloom = 1; V.Clouds = CloudsFull;
			V.WaterQuality = 3; V.WaterMist = 1;
			break;
		case EExoQualityPreset::Medium:
		default:
			// Mirrors GCVarsMedium (Stage 5.7): Lumen GI (IFG, budget 70 / grid 48) on, Lumen reflections off (SSR 2),
			// TAA, VSM bias 2.0 (ShadowMedium -> 2.0), 60 % view distance, water Medium, volumetric clouds with the
			// Medium cloud profile (shadow map + sky AO off - auto), mountain fog 10 puffs (auto).
			V.ViewDistance = 0.6f; V.ShadowLevel = ShadowMedium; V.AntiAliasing = AATAA;
			V.LumenGI = 1; V.Reflections = 0; V.Bloom = 1; V.Clouds = CloudsFull;
			V.WaterQuality = 1; V.WaterMist = 1;
			break;
		}
		return V;
	}

	int32 ClampShadowLevel(int32 In) { return FMath::Clamp(In, 0, 3); }
	int32 ClampAntiAliasing(int32 In) { return FMath::Clamp(In, 0, 3); }
	int32 ClampWaterQuality(int32 In) { return FMath::Clamp(In, 0, 3); }
	int32 ClampClouds(int32 In) { return FMath::Clamp(In, 0, 2); }

	const TArray<int32>& MaxFPSOptions()
	{
		static const TArray<int32> Options = { 0, 30, 60, 75, 90, 120, 144, 165, 240 };
		return Options;
	}

	int32 ClampMaxFPS(int32 In)
	{
		if (In <= 0)
		{
			return 0;
		}
		// Positive values snap to the nearest allowed cap >= 30; they never collapse to 0 ("unlimited").
		const TArray<int32>& Options = MaxFPSOptions();
		int32 Best = Options[1];
		int32 BestDist = MAX_int32;
		for (int32 i = 1; i < Options.Num(); ++i)
		{
			const int32 Dist = FMath::Abs(Options[i] - In);
			if (Dist < BestDist)
			{
				BestDist = Dist;
				Best = Options[i];
			}
		}
		return Best;
	}

	int32 AAMethodForMode(int32 Mode)
	{
		switch (ClampAntiAliasing(Mode))
		{
		case AAFXAA: return 1;
		case AATAA:  return 2;
		case AATSR:  return 4;
		case AAOff:
		default:     return 0;
		}
	}

	int32 LegacyAAForMode(int32 Mode) { return ClampAntiAliasing(Mode) == AATAA ? 1 : 0; }
	int32 ModeFromLegacyAA(int32 LegacyAA) { return LegacyAA != 0 ? AATAA : AATSR; }

	int32 ShadowCVarQualityForLevel(int32 Level) { return ClampShadowLevel(Level); }
	int32 ShadowDistanceFieldForLevel(int32 Level) { return ClampShadowLevel(Level) <= 0 ? 0 : 1; }
	int32 ShadowContactForLevel(int32 Level) { return ClampShadowLevel(Level) >= 2 ? 1 : 0; }

	const TCHAR* ShadowBiasForLevel(int32 Level)
	{
		// Stage 5.7: Medium now uses the same half-resolution VSM bias as the Medium preset table (GCVarsMedium 2.0)
		// instead of 0.5, so the persisted UI defaults reproduce the preset's intended look/cost (100 FPS target).
		// High stays full resolution (0) like GCVarsHigh; Ultra's -0.5 is preset-table only.
		switch (ClampShadowLevel(Level))
		{
		case ShadowHigh:   return TEXT("0");
		case ShadowLow:
		case ShadowMedium:
		case ShadowOff:
		default:           return TEXT("2.0");
		}
	}

	const TCHAR* ShadowBiasForPresetLevel(int32 Level, int32 PresetIndex)
	{
		// Stage 5.7: Ultra keeps its sharper -0.5 VSM bias (GCVarsUltra) when shadows are on High; every other
		// preset/level combination uses the per-level table above.
		if (ClampShadowLevel(Level) == ShadowHigh && FMath::Clamp(PresetIndex, 0, 3) == 3)
		{
			return TEXT("-0.5");
		}
		return ShadowBiasForLevel(Level);
	}

	int32 BloomQualityForPreset(int32 PresetIndex)
	{
		switch (static_cast<EExoQualityPreset>(FMath::Clamp(PresetIndex, 0, 3)))
		{
		case EExoQualityPreset::Low:   return 2;
		case EExoQualityPreset::High:  return 4;
		case EExoQualityPreset::Ultra: return 5;
		case EExoQualityPreset::Medium:
		default:                       return 3;
		}
	}

	float ClampViewDistance(float In) { return FMath::IsFinite(In) ? FMath::Clamp(In, 0.20f, 1.50f) : 0.6f; }
	float ClampScreenPercentage(float In) { return FMath::IsFinite(In) ? FMath::Clamp(In, 50.0f, 100.0f) : 100.0f; }
	float ClampGrassDensity(float In) { return FMath::IsFinite(In) ? FMath::Clamp(In, 0.0f, 1.0f) : 1.0f; }
	float ClampFarTerrainMeters(float In) { return FMath::IsFinite(In) ? FMath::Clamp(In, 400.0f, 4000.0f) : 2800.0f; }

	// ---- Stage 5.7: stored-settings / preset reconciliation (pure helpers, used by UExoUISubsystem + ExoSelfTest) ----

	int32 EncodeAppliedGraphicsPreset(int32 PresetIndex, bool bMinimum)
	{
		return FMath::Clamp(PresetIndex, 0, 3) + (bMinimum ? 4 : 0);
	}

	int32 DecodeAppliedGraphicsPreset(int32 Encoded)
	{
		if (Encoded < 0 || Encoded > 7)
		{
			return INDEX_NONE;
		}
		return Encoded & 3;
	}

	bool IsAppliedGraphicsPresetMinimum(int32 Encoded)
	{
		return Encoded >= 4 && Encoded <= 7;
	}

	int32 GraphicsTableVersion()
	{
		// 2 = Stage 5.7 table (Lumen IFG budget 70 / grid 48, TLV dim 48, SSS sample set 1, FreezeAfterCycles 2,
		//     clouds off + no fog on Low, VSM Medium bias 2.0, capture cadence + veg WPO culls explicit per preset).
		return 2;
	}

	bool ShouldReseedGraphicsKeys(bool bExplicitPresetApply, int32 StoredQualityPreset, int32 AppliedGraphicsPreset, int32 StoredMinPreset, int32 ActivePresetIndex)
	{
		const int32 Active = FMath::Clamp(ActivePresetIndex, 0, 3);
		if (bExplicitPresetApply)
		{
			return true;
		}
		// The stored preset key belongs to another preset than the one being applied (URL ?Quality=, -Quality=,
		// Exo.Quality cvar, ini default): the stored keys describe the wrong preset -> re-seed.
		if (StoredQualityPreset >= 0 && StoredQualityPreset != Active)
		{
			return true;
		}
		// Legacy save (pre-5.7, no GraphicsPresetApplied key): keep the user's individual keys, only stamp them.
		if (AppliedGraphicsPreset < 0)
		{
			return false;
		}
		const int32 AppliedPreset = DecodeAppliedGraphicsPreset(AppliedGraphicsPreset);
		if (AppliedPreset != Active)
		{
			return true;
		}
		const bool bAppliedMin = IsAppliedGraphicsPresetMinimum(AppliedGraphicsPreset);
		if (bAppliedMin != (StoredMinPreset != 0))
		{
			return true; // «Минимум» state of the same preset index differs -> re-seed
		}
		return false;
	}
}

// Stage 5.7: single place that writes the persisted graphics keys ([ExoWorld.Settings]) so that SaveUserSettings(),
// LoadUserSettings() re-seeding and OnQualityPresetChanged() can never drift apart.
namespace ExoGraphicsStore
{
	const TCHAR* const GSection = TEXT("ExoWorld.Settings");

	/** Clamps + writes every graphics key, the preset bookkeeping keys and SettingsVersion (no flush, no FOV/volume). */
	void WriteNormalizedValues(const ExoGraphics::FValues& In, int32 PresetIdx, bool bMinimumPreset)
	{
		if (!GConfig)
		{
			return;
		}
		const int32 Idx = FMath::Clamp(PresetIdx, 0, 3);
		ExoGraphics::FValues V = In;
		V.ViewDistance = ExoGraphics::ClampViewDistance(V.ViewDistance);
		V.ShadowLevel = ExoGraphics::ClampShadowLevel(V.ShadowLevel);
		V.AntiAliasing = ExoGraphics::ClampAntiAliasing(V.AntiAliasing);
		V.Clouds = ExoGraphics::ClampClouds(V.Clouds);
		V.WaterQuality = ExoGraphics::ClampWaterQuality(V.WaterQuality);
		V.ScreenPercentage = FMath::RoundToInt(ExoGraphics::ClampScreenPercentage(static_cast<float>(V.ScreenPercentage)));
		V.MaxFPS = ExoGraphics::ClampMaxFPS(V.MaxFPS);
		V.FarTerrainDistance = ExoGraphics::ClampFarTerrainMeters(V.FarTerrainDistance);
		V.GrassDensity = ExoGraphics::ClampGrassDensity(V.GrassDensity);
		GConfig->SetFloat(GSection, TEXT("ViewDistance"), V.ViewDistance, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("ShadowQuality"), V.ShadowLevel, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("AntiAliasing"), V.AntiAliasing, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("AA"), ExoGraphics::LegacyAAForMode(V.AntiAliasing), GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("VSync"), V.VSync, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("MaxFPS"), V.MaxFPS, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("ScreenPercentage"), V.ScreenPercentage, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("LumenGI"), V.LumenGI, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("Reflections"), V.Reflections, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("Bloom"), V.Bloom, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("MotionBlur"), V.MotionBlur, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("LensFlare"), V.LensFlare, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("Clouds"), V.Clouds, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("MountainFog"), V.MountainFog, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("SkyBodies"), V.SkyBodies, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("WaterQuality"), V.WaterQuality, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("WaterMist"), V.WaterMist, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("FarTerrain"), V.FarTerrain, GGameUserSettingsIni);
		GConfig->SetFloat(GSection, TEXT("FarTerrainDistance"), V.FarTerrainDistance, GGameUserSettingsIni);
		GConfig->SetFloat(GSection, TEXT("GrassDensity"), V.GrassDensity, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("Animations"), V.Animations, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("SettingsVersion"), 2, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("QualityPreset"), Idx, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("MinPreset"), bMinimumPreset ? 1 : 0, GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("GraphicsPresetApplied"), ExoGraphics::EncodeAppliedGraphicsPreset(Idx, bMinimumPreset), GGameUserSettingsIni);
		GConfig->SetInt(GSection, TEXT("GraphicsTableVersion"), ExoGraphics::GraphicsTableVersion(), GGameUserSettingsIni);
	}
}

// Named namespace (not anonymous) so unity builds never collide with the other UI translation units' helpers.
namespace ExoUIFilePrivate
{
	const TCHAR* const GSettingsSection = TEXT("ExoWorld.Settings");

/**
 * Base renderer values of each quality preset (must mirror UExoQualitySubsystem's preset cvar tables):
 * Low: viewScale 0.5, TAA, VSM bias 2.0 | Medium: 0.6, TAA, 2.0 | High: 1.0, TSR, 0 | Ultra: 1.0, TSR, -0.5.
 * Settings defaults therefore FOLLOW the active preset — otherwise the UI display overrides undo Medium
 * (0.6 / TAA / bias 2.0) at StartGameplay and FPS drops from ~100 to ~55.
 * Stage 5.6: OutShadowQ is the ShadowLevel index (0 = off, 1 = low/bias 2.0, 2 = medium/0.5, 3 = high/0);
 * OutAA is the legacy binary AA key (0 = TSR-like, 1 = TAA).
 */
void ExoPresetDisplayDefaults(EExoQualityPreset Preset, float& OutViewDist, int32& OutShadowQ, int32& OutAA)
{
	const ExoGraphics::FValues D = ExoGraphics::DefaultsForPreset(static_cast<int32>(Preset), false);
	OutViewDist = D.ViewDistance;
	OutShadowQ = D.ShadowLevel;
	OutAA = ExoGraphics::LegacyAAForMode(D.AntiAliasing);
}
	const TCHAR* const GUISection = TEXT("ExoWorld.UI");
	const TCHAR* const GLastSaveKey = TEXT("LastSaveSlot");
	const TCHAR* const GSaveRootDir = TEXT("WorldSaves");
	const TCHAR* const GMapPackage = TEXT("ExoWorld");
	constexpr uint32 GManifestMagic = 0x574F5845u; // "EXOW"

	constexpr int32 ZOrderHud = 10;
	constexpr int32 ZOrderInventory = 20;
	constexpr int32 ZOrderControlPanel = 22;
	constexpr int32 ZOrderBasePanel = 24;
	constexpr int32 ZOrderSpawnSelect = 26;
	constexpr int32 ZOrderMainMenu = 30;

	/** Per-instance runtime bookkeeping that is not part of the contract header. */
	struct FExoUIRuntime
	{
		bool bMenuAdded = false;
		bool bHudAdded = false;
		bool bInvAdded = false;
		bool bControlAdded = false;
		bool bBaseAdded = false;
		bool bSpawnAdded = false;
		int32 LastQAState = 0;
		FString LastQALang;
		int32 LastQAPanel = -2;
		int32 LastQAPanelBlock = -1;
		int32 LastQAPanelStruct = 0;
		int32 LastQABuild = 0;
		int32 LastQABaseTab = -1;
		int32 LastQABaseSel = -1;
		int32 LastQASpawn = 0;
		bool bQASpawnActive = false;
		int32 LastQAPilot = -2;
		int32 LastQAPilotStruct = 0;
	};

	// ---- Stage 5.4: pilot-seat / seated state access on AExoPlayerController (BACKEND contract). The detection
	// idiom keeps the UI compiling while BACKEND's seated API is still landing; once it exists the real calls are used.
	template <typename T, typename = void> struct THasSeatedInfo : std::false_type {};
	template <typename T> struct THasSeatedInfo<T, std::void_t<decltype(std::declval<const T&>().IsSeated()), decltype(std::declval<const T&>().GetSeatedStructureId()), decltype(std::declval<const T&>().GetSeatedBlockIndex())>> : std::true_type {};
	template <typename T, typename = void> struct THasRequestSitSeat : std::false_type {};
	template <typename T> struct THasRequestSitSeat<T, std::void_t<decltype(std::declval<T&>().RequestSitSeat(0, 0, false))>> : std::true_type {};

	bool PCIsSeated(const AExoPlayerController* PC)
	{
		if (!PC) { return false; }
		if constexpr (THasSeatedInfo<AExoPlayerController>::value) { return PC->IsSeated(); }
		else { return false; }
	}

	int32 PCSeatedStructureId(const AExoPlayerController* PC)
	{
		if (!PC) { return 0; }
		if constexpr (THasSeatedInfo<AExoPlayerController>::value) { return PC->GetSeatedStructureId(); }
		else { return 0; }
	}

	int32 PCSeatedBlockIndex(const AExoPlayerController* PC)
	{
		if (!PC) { return INDEX_NONE; }
		if constexpr (THasSeatedInfo<AExoPlayerController>::value) { return PC->GetSeatedBlockIndex(); }
		else { return INDEX_NONE; }
	}

	void PCRequestSitSeat(AExoPlayerController* PC, int32 StructureId, int32 BlockIndex, bool bSit)
	{
		if (!PC) { return; }
		if constexpr (THasRequestSitSeat<AExoPlayerController>::value) { PC->RequestSitSeat(StructureId, BlockIndex, bSit); }
	}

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

	// ---- Stage 5.6 (Agent NET-UI): listen-host bookkeeping, save manifest seed lookup and local IPv4 detection ----

	/** Set when the UI starts a listen-server travel; consumed once by the host after the level reload. */
	bool GExoHostInfoPending = false;

	/** Reads Seed (+ Version) from a slot's world.exom manifest header without opening the persistence layer. */
	bool ReadSaveManifestHeader(const FString& CleanSlot, uint32& OutSeed, int32* OutVersion = nullptr)
	{
		OutSeed = 0;
		if (OutVersion)
		{
			*OutVersion = 0;
		}
		const FString ManifestPath = FPaths::Combine(FPaths::ProjectSavedDir(), GSaveRootDir, CleanSlot, TEXT("world.exom"));
		TArray<uint8> Header;
		if (!FFileHelper::LoadFileToArray(Header, *ManifestPath) || Header.Num() < 12)
		{
			return false;
		}
		FMemoryReader Reader(Header);
		uint32 Magic = 0;
		uint32 Version = 0;
		uint32 Seed = 0;
		Reader << Magic << Version << Seed;
		if (Magic != GManifestMagic)
		{
			return false;
		}
		OutSeed = Seed;
		if (OutVersion)
		{
			*OutVersion = static_cast<int32>(Version);
		}
		return true;
	}

	/** Cached result of the local IPv4 probe (needed every frame by the pause/network pages). */
	struct FLanAddressCache
	{
		bool bDone = false;
		FString Primary;
		FString FirstPrivate;
		FString FirstOther;
		TArray<FString> Candidates;
	};

	FLanAddressCache& GetLanAddressCache()
	{
		static FLanAddressCache Cache;
		return Cache;
	}

	void AddLanCandidate(FLanAddressCache& Cache, const TSharedPtr<FInternetAddr>& Addr)
	{
		if (!Addr.IsValid())
		{
			return;
		}
		const TArray<uint8> Raw = Addr->GetRawIp();
		if (Raw.Num() != 4)
		{
			return; // IPv4 only (IPv6 / mapped raw addresses are skipped)
		}
		const uint8 A = Raw[0];
		const uint8 B = Raw[1];
		if (A == 0 || A == 127 || A >= 224)
		{
			return; // unspecified / loopback / multicast
		}
		if (A == 169 && B == 254)
		{
			return; // link-local (APIPA)
		}
		const FString Str = FString::Printf(TEXT("%u.%u.%u.%u"), Raw[0], Raw[1], Raw[2], Raw[3]);
		if (Cache.Candidates.Contains(Str))
		{
			return;
		}
		Cache.Candidates.Add(Str);
		const bool bPrivate = (A == 10) || (A == 192 && B == 168) || (A == 172 && B >= 16 && B <= 31);
		if (bPrivate)
		{
			if (Cache.FirstPrivate.IsEmpty())
			{
				Cache.FirstPrivate = Str;
			}
		}
		else if (Cache.FirstOther.IsEmpty())
		{
			Cache.FirstOther = Str;
		}
	}

	/**
	 * Local IPv4 that the listen host should give to friends. Enumerates the platform adapters through
	 * ISocketSubsystem::GetLocalAdapterAddresses, keeps non-loopback IPv4 addresses and prefers RFC1918 LAN ranges
	 * (192.168/16, 10/8, 172.16-31/12); other routable IPv4 addresses (e.g. a Radmin VPN adapter) come next, then
	 * GetLocalHostAddr() and finally 127.0.0.1. The probe runs once per process and is cached (OutCandidates = all
	 * non-loopback IPv4 candidates found, in adapter order).
	 */
	const FString& DetectLanIPv4(TArray<FString>* OutCandidates = nullptr)
	{
		FLanAddressCache& Cache = GetLanAddressCache();
		if (!Cache.bDone)
		{
			Cache.bDone = true;
			Cache.Primary.Reset();
			Cache.FirstPrivate.Reset();
			Cache.FirstOther.Reset();
			Cache.Candidates.Reset();
			if (ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
			{
				TArray<TSharedPtr<FInternetAddr>> Adapters;
				if (Sockets->GetLocalAdapterAddresses(Adapters))
				{
					for (const TSharedPtr<FInternetAddr>& Adapter : Adapters)
					{
						AddLanCandidate(Cache, Adapter);
					}
				}
				if (Cache.Candidates.Num() == 0 && GLog)
				{
					bool bCanBindAll = false;
					const TSharedRef<FInternetAddr> HostAddr = Sockets->GetLocalHostAddr(*GLog, bCanBindAll);
					TSharedPtr<FInternetAddr> HostPtr = HostAddr;
					AddLanCandidate(Cache, HostPtr);
				}
			}
			Cache.Primary = !Cache.FirstPrivate.IsEmpty() ? Cache.FirstPrivate
				: (!Cache.FirstOther.IsEmpty() ? Cache.FirstOther : FString(TEXT("127.0.0.1")));
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: detected local IPv4 '%s' (candidates: %s)."),
				*Cache.Primary, Cache.Candidates.Num() > 0 ? *FString::Join(Cache.Candidates, TEXT(", ")) : TEXT("none"));
		}
		if (OutCandidates)
		{
			*OutCandidates = Cache.Candidates;
		}
		return Cache.Primary;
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

	/** Adds/removes the viewport widgets according to the current state (HUD 10, inventory 20, control panel 22,
	 *  base panel 24, spawn select 26, menu 30). */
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
		const bool bSpawnWant = (St == EExoUIState::Gameplay) && UI->IsSpawnSelectOpen();
		const bool bInvWant = (St == EExoUIState::Gameplay) && UI->IsInventoryOpen();
		const bool bControlWant = (St == EExoUIState::Gameplay) && UI->IsControlPanelOpen();
		const bool bBaseWant = (St == EExoUIState::Gameplay) && (UI->IsBasePanelOpen() || UI->IsPilotPanelOpen());
		SyncOneWidget(UI->GetMainMenuWidget(), bMenuWant, ZOrderMainMenu, RT.bMenuAdded);
		SyncOneWidget(UI->GetHudWidget(), bHudWant, ZOrderHud, RT.bHudAdded);
		SyncOneWidget(UI->GetInventoryWidget(), bInvWant, ZOrderInventory, RT.bInvAdded);
		SyncOneWidget(UI->GetControlPanelWidget(), bControlWant, ZOrderControlPanel, RT.bControlAdded);
		SyncOneWidget(UI->GetBasePanelWidget(), bBaseWant, ZOrderBasePanel, RT.bBaseAdded);
		SyncOneWidget(UI->GetSpawnSelectWidget(), bSpawnWant, ZOrderSpawnSelect, RT.bSpawnAdded);
	}

	/** QA: opens the base control panel on a structure (StructureId <= 0 -> first structure, BlockIndex < 0 -> auto). */
	void QAOpenBasePanel(UWorld* World, int32 StructureId, int32 BlockIndex)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : nullptr;
		UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
		if (!UI || !Con)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoBasePanel - UI or construction subsystem is not available."));
			return;
		}
		ExoBlocks::EnsureInit();
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		int32 Sid = StructureId;
		if (Sid <= 0 || !Con->FindStructure(Sid).IsValid())
		{
			// Prefer the first structure that owns a complete BasePanel block, else the lowest structure id.
			Sid = 0;
			for (const int32 Id : Ids)
			{
				const TSharedPtr<FExoStructure> S = Con->FindStructure(Id);
				if (!S.IsValid())
				{
					continue;
				}
				for (const FExoBlockInstance& B : S->Blocks)
				{
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (Def && B.IsComplete() && Def->Family == EExoBlockFamily::BasePanel)
					{
						Sid = Id;
						break;
					}
				}
				if (Sid != 0)
				{
					break;
				}
			}
			if (Sid == 0 && Ids.Num() > 0)
			{
				Sid = Ids[0];
			}
		}
		if (Sid <= 0)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoBasePanel - no structure found (run ExoConDemo first)."));
			return;
		}
		int32 ResolvedBlock = BlockIndex;
		const TSharedPtr<FExoStructure> S = Con->FindStructure(Sid);
		if (S.IsValid() && (!S->Blocks.IsValidIndex(ResolvedBlock) || BlockIndex < 0))
		{
			ResolvedBlock = INDEX_NONE;
			// 1) first complete BasePanel block, 2) first complete functional / storage block, 3) first block.
			for (int32 Pass = 0; Pass < 2 && ResolvedBlock == INDEX_NONE; ++Pass)
			{
				for (int32 i = 0; i < S->Blocks.Num(); ++i)
				{
					const FExoBlockInstance& B = S->Blocks[i];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (!Def || !B.IsComplete())
					{
						continue;
					}
					if (Pass == 0 ? (Def->Family == EExoBlockFamily::BasePanel) : (Def->bFunctional || Def->bStoresItems))
					{
						ResolvedBlock = i;
						break;
					}
				}
			}
		}
		UI->OpenBasePanel(Sid, ResolvedBlock);
		UE_LOG(LogExoWorld, Log, TEXT("ExoBasePanel: open=%d structure=%d block=%d (requested structure=%d block=%d)."),
			UI->IsBasePanelOpen() ? 1 : 0, UI->GetBasePanelStructureId(), UI->GetBasePanelBlockIndex(), StructureId, BlockIndex);
	}

	/** QA: fake spawn options for previewing the death / spawn-select screen without dying. */
	TArray<FExoSpawnOption> QAFakeSpawnOptions(UWorld* World, const UExoConstructionSubsystem* Con)
	{
		TArray<FExoSpawnOption> Out;
		FExoSpawnOption Start;
		Start.StructureId = -1;
		Start.Name = TEXT("Точка старта");
		if (!ExoBase::GetWorldSpawnLocation(const_cast<UWorld*>(World), Start.LocationCm))
		{
			Start.LocationCm = FVector::ZeroVector;
		}
		Start.DistanceCm = 42000.0f;
		Start.OwnerPlayerId = 0;
		Out.Add(Start);
		// Preview rows: prefer real structures with a respawn point, then synthetic bases so the list always has 3 rows.
		int32 FakeIndex = 1;
		if (Con)
		{
			for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
			{
				if (Pair.Value.IsValid() && Out.Num() < 3)
				{
					FExoSpawnOption Opt;
					Opt.StructureId = Pair.Key;
					Opt.Name = FString::Printf(TEXT("База #%d"), Pair.Key);
					Opt.LocationCm = Pair.Value->bHasRespawnPoint ? Pair.Value->RespawnLocationCm : Pair.Value->GetBoundsWorld().GetCenter();
					Opt.DistanceCm = 12500.0f + 18000.0f * static_cast<float>(FakeIndex);
					Opt.OwnerPlayerId = Pair.Value->OwnerPlayerId;
					Out.Add(Opt);
					++FakeIndex;
				}
			}
		}
		while (Out.Num() < 3)
		{
			FExoSpawnOption Opt;
			Opt.StructureId = 9000 + FakeIndex;
			Opt.Name = FString::Printf(TEXT("База #%d"), Opt.StructureId);
			Opt.LocationCm = Start.LocationCm + FVector(1200.0 * FakeIndex, 600.0 * FakeIndex, 0.0);
			Opt.DistanceCm = 12500.0f * static_cast<float>(FakeIndex) + 3500.0f;
			Opt.OwnerPlayerId = FakeIndex;
			Out.Add(Opt);
			++FakeIndex;
		}
		return Out;
	}

	/** QA (Stage 5.4): opens the pilot seat panel on a structure (StructureId <= 0 -> first structure, BlockIndex < 0 -> auto: first complete PilotSeat). */
	void QAOpenPilotPanel(UWorld* World, int32 StructureId, int32 BlockIndex)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : nullptr;
		UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
		if (!UI || !Con)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoPilotPanel - UI or construction subsystem is not available."));
			return;
		}
		ExoBlocks::EnsureInit();
		TArray<int32> Ids;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid())
			{
				Ids.Add(Pair.Key);
			}
		}
		Ids.Sort();
		int32 Sid = StructureId;
		if (Sid <= 0 || !Con->FindStructure(Sid).IsValid())
		{
			// Prefer the first structure that owns a complete PilotSeat block, else the lowest structure id.
			Sid = 0;
			for (const int32 Id : Ids)
			{
				const TSharedPtr<FExoStructure> S = Con->FindStructure(Id);
				if (!S.IsValid())
				{
					continue;
				}
				for (const FExoBlockInstance& B : S->Blocks)
				{
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (Def && B.IsComplete() && Def->Family == EExoBlockFamily::PilotSeat)
					{
						Sid = Id;
						break;
					}
				}
				if (Sid != 0)
				{
					break;
				}
			}
			if (Sid == 0 && Ids.Num() > 0)
			{
				Sid = Ids[0];
			}
		}
		if (Sid <= 0)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoPilotPanel - no structure found (run ExoConDemo / build a pilot seat first)."));
			return;
		}
		int32 ResolvedBlock = BlockIndex;
		const TSharedPtr<FExoStructure> S = Con->FindStructure(Sid);
		if (S.IsValid() && (!S->Blocks.IsValidIndex(ResolvedBlock) || BlockIndex < 0))
		{
			ResolvedBlock = INDEX_NONE;
			// 1) first complete PilotSeat block, 2) first complete functional / storage block.
			for (int32 Pass = 0; Pass < 2 && ResolvedBlock == INDEX_NONE; ++Pass)
			{
				for (int32 i = 0; i < S->Blocks.Num(); ++i)
				{
					const FExoBlockInstance& B = S->Blocks[i];
					const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
					if (!Def || !B.IsComplete())
					{
						continue;
					}
					if (Pass == 0 ? (Def->Family == EExoBlockFamily::PilotSeat) : (Def->bFunctional || Def->bStoresItems))
					{
						ResolvedBlock = i;
						break;
					}
				}
			}
		}
		UI->OpenPilotPanel(Sid, ResolvedBlock);
		UE_LOG(LogExoWorld, Log, TEXT("ExoPilotPanel: open=%d structure=%d block=%d (requested structure=%d block=%d)."),
			UI->IsPilotPanelOpen() ? 1 : 0, UI->GetPilotPanelStructureId(), UI->GetPilotPanelBlockIndex(), StructureId, BlockIndex);
	}

	/**
	 * QA-only scene helper (host/standalone): enriches the first structure (the -ExoConDemo base) with the Stage 5.2 blocks
	 * through the real server request pipeline — PlaceBlock + UpgradeBlock (mallet) requests, ingredient stock granted to
	 * the local player like ExoConDemo does, MoveItem requests that move crafting ingredients into the container and the
	 * advanced assembler input, and AdjustQueue requests for regular + rare recipes. Harmless for gameplay (console only).
	 */
	void QAEnrichBaseScene(UWorld* World)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : nullptr;
		UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
		AExoPlayerController* PC = UI ? UI->GetExoPC() : nullptr;
		UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
		if (!UI || !Con || !PC || !Inv)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoBaseQADemo: UI / construction / inventory is not available."));
			return;
		}
		if (!Con->IsAuthority())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoBaseQADemo: host/standalone only."));
			return;
		}
		ExoBlocks::EnsureInit();
		int32 Sid = 0;
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid() && Pair.Value->Blocks.Num() > 0 && (Sid == 0 || Pair.Key < Sid))
			{
				Sid = Pair.Key;
			}
		}
		TSharedPtr<FExoStructure> S = Con->FindStructure(Sid);
		if (!S.IsValid())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoBaseQADemo: no structure found (run ExoConDemo first)."));
			return;
		}
		const TCHAR* NewBlocks[] = {
			TEXT("assembler_advanced"), TEXT("pipe_corner"), TEXT("pipe_t"), TEXT("pipe_x"), TEXT("pipe_corner_t"), TEXT("iron_sheathing"), TEXT("iron_frame"),
		};
		// Free lattice cells sorted by (Z, Y, X) whose centre lies within the mallet reach (900 cm + slack) of the local pawn.
		const APawn* Pawn = PC->GetPawn();
		const FVector PawnLoc = Pawn ? Pawn->GetActorLocation() : S->CellToWorldCm(FIntVector::ZeroValue);
		TArray<FIntVector> Candidates;
		{
			int32 MinX = MAX_int32, MaxX = MIN_int32, MinY = MAX_int32, MaxY = MIN_int32;
			for (const FExoBlockInstance& B : S->Blocks)
			{
				const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
				const FIntVector Sz = D ? ExoBlocks::SizeCellsFor(*D, S->GridKind) : FIntVector(1, 1, 1);
				MinX = FMath::Min(MinX, B.Cell.X);
				MaxX = FMath::Max(MaxX, B.Cell.X + Sz.X);
				MinY = FMath::Min(MinY, B.Cell.Y);
				MaxY = FMath::Max(MaxY, B.Cell.Y + Sz.Y);
			}
			for (int32 Z = 0; Z <= 1; ++Z)
			{
				for (int32 Y = MinY; Y <= MaxY + 3; ++Y)
				{
					for (int32 X = MinX; X <= MaxX + 10; ++X)
					{
						const FIntVector C(X, Y, Z);
						if (!S->IsCellFree(C, FIntVector(1, 1, 1)))
						{
							continue;
						}
						const FVector W = S->CellToWorldCm(C) + FVector(50.0, 50.0, 50.0);
						if (FVector::Dist(W, PawnLoc) <= 880.0)
						{
							Candidates.Add(C);
						}
					}
				}
			}
			Candidates.Sort([](const FIntVector& A, const FIntVector& B)
			{
				if (A.Z != B.Z) { return A.Z < B.Z; }
				if (A.Y != B.Y) { return A.Y < B.Y; }
				return A.X < B.X;
			});
		}
		TSet<FIntVector> UsedCells;
		TArray<int32> Added;
		for (const TCHAR* Id : NewBlocks)
		{
			S = Con->FindStructure(Sid);
			const FExoBlockDef* Def = ExoBlocks::Find(FName(Id));
			if (!S.IsValid() || !Def)
			{
				continue;
			}
			bool bExists = false;
			for (const FExoBlockInstance& B : S->Blocks)
			{
				if (B.DefId == Def->Id)
				{
					bExists = true;
					break;
				}
			}
			if (bExists)
			{
				continue; // re-run safe: the block is already part of the base
			}
			const FIntVector Sz = ExoBlocks::SizeCellsFor(*Def, S->GridKind);
			FIntVector Cell = FIntVector::ZeroValue;
			bool bFound = false;
			for (const FIntVector& Cand : Candidates)
			{
				bool bOk = true;
				for (int32 dx = 0; dx < Sz.X && bOk; ++dx)
				{
					for (int32 dy = 0; dy < Sz.Y && bOk; ++dy)
					{
						for (int32 dz = 0; dz < Sz.Z && bOk; ++dz)
						{
							const FIntVector C = Cand + FIntVector(dx, dy, dz);
							if (UsedCells.Contains(C) || !S->IsCellFree(C, FIntVector(1, 1, 1)))
							{
								bOk = false;
							}
						}
					}
				}
				if (bOk)
				{
					Cell = Cand;
					bFound = true;
					break;
				}
			}
			if (!bFound)
			{
				UE_LOG(LogExoWorld, Warning, TEXT("ExoBaseQADemo: no free cell within reach for %s."), Id);
				continue;
			}
			for (const FExoCraftIngredient& Ing : ExoBlocks::CostFor(*Def, S->GridKind))
			{
				Inv->GrantItem(Ing.ItemId, FMath::Max(1, Ing.Count) * 4);
			}
			{
				FExoConRequest Req;
				Req.Type = static_cast<uint8>(EExoConRequestType::PlaceBlock);
				Req.Key = Def->Id;
				Req.A = static_cast<int32>(S->GridKind);
				Req.B = static_cast<int32>(EExoBuildAlign::Structure);
				Req.C = Sid;
				Req.Loc = S->CellToWorldCm(Cell);
				Req.D = Cell.X;
				Req.E = Cell.Y;
				Req.F = Cell.Z;
				Con->SendRequest(PC, Req);
			}
			S = Con->FindStructure(Sid);
			int32 NewIdx = INDEX_NONE;
			for (int32 i = 0; S.IsValid() && i < S->Blocks.Num(); ++i)
			{
				if (S->Blocks[i].DefId == Def->Id && S->Blocks[i].Cell == Cell)
				{
					NewIdx = i;
					break;
				}
			}
			if (NewIdx == INDEX_NONE)
			{
				UE_LOG(LogExoWorld, Warning, TEXT("ExoBaseQADemo: PlaceBlock %s at cell (%d,%d,%d) was rejected."), Id, Cell.X, Cell.Y, Cell.Z);
				continue;
			}
			for (int32 Hit = 0; Hit < 8; ++Hit)
			{
				S = Con->FindStructure(Sid);
				if (!S.IsValid() || !S->Blocks.IsValidIndex(NewIdx) || S->Blocks[NewIdx].IsComplete())
				{
					break;
				}
				FExoConRequest Req;
				Req.Type = static_cast<uint8>(EExoConRequestType::UpgradeBlock);
				Req.A = Sid;
				Req.B = NewIdx;
				Con->SendRequest(PC, Req);
			}
			S = Con->FindStructure(Sid);
			const bool bComplete = S.IsValid() && S->Blocks.IsValidIndex(NewIdx) && S->Blocks[NewIdx].IsComplete();
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: placed %s as block #%d at cell (%d,%d,%d) complete=%d."), Id, NewIdx, Cell.X, Cell.Y, Cell.Z, bComplete ? 1 : 0);
			Added.Add(NewIdx);
			for (int32 dx = 0; dx < Sz.X; ++dx)
			{
				for (int32 dy = 0; dy < Sz.Y; ++dy)
				{
					for (int32 dz = 0; dz < Sz.Z; ++dz)
					{
						UsedCells.Add(Cell + FIntVector(dx, dy, dz));
					}
				}
			}
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: structure #%d enriched with %d new block(s)."), Sid, Added.Num());

		// ---- move crafting ingredients into the base storages through real MoveItem requests ----
		auto MovePlayerItemTo = [&](FName ItemId, int32 Count, int32 ToBlock, int32 ToInv, int32 ToSlot) -> bool
		{
			S = Con->FindStructure(Sid);
			if (!S.IsValid() || !S->Blocks.IsValidIndex(ToBlock))
			{
				return false;
			}
			Inv->GrantItem(ItemId, Count);
			const int32 FromSlot = Inv->FindSlotWithItem(ItemId);
			if (FromSlot == INDEX_NONE)
			{
				return false;
			}
			if (ToSlot < 0)
			{
				// auto slot: first empty slot, else an existing stack of the same item
				const TArray<FExoItemStack>& DstArr = (ToInv == 1) ? S->Blocks[ToBlock].OutputItems : S->Blocks[ToBlock].InputItems;
				ToSlot = INDEX_NONE;
				for (int32 i = 0; i < DstArr.Num(); ++i)
				{
					if (DstArr[i].IsEmpty())
					{
						ToSlot = i;
						break;
					}
				}
				if (ToSlot == INDEX_NONE)
				{
					for (int32 i = 0; i < DstArr.Num(); ++i)
					{
						if (DstArr[i].ItemId == ItemId)
						{
							ToSlot = i;
							break;
						}
					}
				}
				if (ToSlot == INDEX_NONE)
				{
					return false;
				}
			}
			FExoConRequest Req;
			Req.Type = static_cast<uint8>(EExoConRequestType::MoveItem);
			Req.A = Sid;
			Req.B = ToBlock;
			Req.C = 2;
			Req.D = FromSlot;
			Req.E = ToInv;
			Req.F = ToSlot;
			Req.G = 0;
			Req.Key = ItemId;
			Con->SendRequest(PC, Req);
			S = Con->FindStructure(Sid);
			if (!S.IsValid() || !S->Blocks.IsValidIndex(ToBlock))
			{
				return false;
			}
			const TArray<FExoItemStack>& Arr = (ToInv == 1) ? S->Blocks[ToBlock].OutputItems : S->Blocks[ToBlock].InputItems;
			return Arr.IsValidIndex(ToSlot) && !Arr[ToSlot].IsEmpty() && Arr[ToSlot].ItemId == ItemId;
		};
		S = Con->FindStructure(Sid);
		if (!S.IsValid())
		{
			return;
		}
		int32 ContainerIdx = INDEX_NONE, AdvAsmIdx = INDEX_NONE, RegularAsmIdx = INDEX_NONE, RefinerIdx = INDEX_NONE;
		for (int32 i = 0; i < S->Blocks.Num(); ++i)
		{
			const FExoBlockDef* D = ExoBlocks::Find(S->Blocks[i].DefId);
			if (!D || !S->Blocks[i].IsComplete())
			{
				continue;
			}
			if (D->Family == EExoBlockFamily::Container && ContainerIdx == INDEX_NONE) { ContainerIdx = i; }
			if (D->Family == EExoBlockFamily::AssemblerAdvanced && AdvAsmIdx == INDEX_NONE) { AdvAsmIdx = i; }
			if (D->Family == EExoBlockFamily::Assembler && RegularAsmIdx == INDEX_NONE) { RegularAsmIdx = i; }
			if (D->Family == EExoBlockFamily::Refiner && RefinerIdx == INDEX_NONE) { RefinerIdx = i; }
		}
		if (ContainerIdx != INDEX_NONE)
		{
			struct FStock { const TCHAR* Id; int32 Count; };
			const FStock Stock[] = {
				{ TEXT("iron_ingot"), 24 }, { TEXT("copper_ingot"), 14 }, { TEXT("gold_ingot"), 3 }, { TEXT("steel_plate"), 8 },
				{ TEXT("wire"), 10 }, { TEXT("gear"), 4 }, { TEXT("motor"), 2 }, { TEXT("circuit"), 3 }, { TEXT("metal_pipe"), 3 },
				{ TEXT("metal_grid"), 2 }, { TEXT("copper_coil"), 2 }, { TEXT("bearing"), 2 }, { TEXT("fasteners"), 8 }, { TEXT("cobalt_ingot"), 2 },
			};
			int32 Moved = 0;
			for (const FStock& St : Stock)
			{
				if (MovePlayerItemTo(FName(St.Id), St.Count, ContainerIdx, 0, -1))
				{
					++Moved;
				}
			}
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: moved %d ingredient stack(s) into container #%d via MoveItem requests."), Moved, ContainerIdx);
		}
		if (AdvAsmIdx != INDEX_NONE)
		{
			const TCHAR* AdvItems[] = { TEXT("motor"), TEXT("gear"), TEXT("circuit"), TEXT("wire"), TEXT("uranium_ingot"), TEXT("cobalt_ingot"), TEXT("steel_plate"), TEXT("metal_grid"), TEXT("philonite_ingot"), TEXT("energy_cell"), TEXT("bearing"), TEXT("servo_drive") };
			const int32 AdvCounts[] = { 4, 6, 5, 10, 3, 4, 8, 3, 2, 2, 5, 3 };
			int32 Moved = 0;
			for (int32 k = 0; k < UE_ARRAY_COUNT(AdvItems); ++k)
			{
				if (MovePlayerItemTo(FName(AdvItems[k]), AdvCounts[k], AdvAsmIdx, 0, -1))
				{
					++Moved;
				}
			}
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: moved %d ingredient stack(s) into advanced assembler #%d input via MoveItem requests."), Moved, AdvAsmIdx);
			const TCHAR* QueueRecipes[] = { TEXT("asm_servo_drive"), TEXT("asm_energy_cell"), TEXT("asm_composite_plate"), TEXT("asm_philonite_core"), TEXT("asm_gyro_stabilizer"), TEXT("asm_ion_thruster") };
			const int32 QueueCounts[] = { 2, 2, 1, 1, 1, 1 };
			for (int32 k = 0; k < UE_ARRAY_COUNT(QueueRecipes); ++k)
			{
				FExoConRequest Req;
				Req.Type = static_cast<uint8>(EExoConRequestType::AdjustQueue);
				Req.A = Sid;
				Req.B = -1;
				Req.C = QueueCounts[k];
				Req.Key = FName(QueueRecipes[k]);
				Con->SendRequest(PC, Req);
			}
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: AdjustQueue requests sent for 6 rare recipes (structure #%d, auto block -1)."), Sid);
		}
		if (RegularAsmIdx != INDEX_NONE)
		{
			MovePlayerItemTo(FName(TEXT("iron_ingot")), 10, RegularAsmIdx, 0, -1);
			MovePlayerItemTo(FName(TEXT("copper_ingot")), 6, RegularAsmIdx, 0, -1);
			FExoConRequest Q1;
			Q1.Type = static_cast<uint8>(EExoConRequestType::AdjustQueue);
			Q1.A = Sid; Q1.B = -1; Q1.C = 3; Q1.Key = FName(TEXT("asm_gear"));
			Con->SendRequest(PC, Q1);
			FExoConRequest Q2;
			Q2.Type = static_cast<uint8>(EExoConRequestType::AdjustQueue);
			Q2.A = Sid; Q2.B = -1; Q2.C = 2; Q2.Key = FName(TEXT("asm_wire"));
			Con->SendRequest(PC, Q2);
		}
		if (RefinerIdx != INDEX_NONE)
		{
			MovePlayerItemTo(FName(TEXT("iron_ore")), 6, RefinerIdx, 0, -1);
			MovePlayerItemTo(FName(TEXT("copper_ore")), 4, RefinerIdx, 0, -1);
		}
		// Leave one stack of every craftable component in the player inventory (the player grid then shows all 16
		// component icons: existing steel_plate/gear/wire/circuit/motor + the 11 new comp_* icons).
		{
			struct FCompStock { const TCHAR* Id; int32 Count; };
			const FCompStock Comps[] = {
				{ TEXT("steel_plate"), 3 }, { TEXT("gear"), 2 }, { TEXT("wire"), 2 }, { TEXT("circuit"), 2 }, { TEXT("motor"), 1 },
				{ TEXT("metal_pipe"), 2 }, { TEXT("metal_grid"), 2 }, { TEXT("copper_coil"), 2 }, { TEXT("bearing"), 2 }, { TEXT("fasteners"), 4 },
				{ TEXT("servo_drive"), 1 }, { TEXT("energy_cell"), 1 }, { TEXT("composite_plate"), 1 }, { TEXT("philonite_core"), 1 }, { TEXT("gyro_stabilizer"), 1 }, { TEXT("ion_thruster"), 1 },
			};
			for (const FCompStock& C : Comps)
			{
				Inv->GrantItem(FName(C.Id), C.Count);
			}
			Inv->NotifyInventoryChanged();
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: stocked all %d component types in the player inventory (icon showcase)."), static_cast<int32>(UE_ARRAY_COUNT(Comps)));
		}
		// Grant the "use blocks" right to an offline QA player id 777 (SetPlayerAccess request) so the Access tab shows a
		// second row (offline player with toggle chips) next to the owner in single-player QA sessions.
		{
			FExoConRequest Req;
			Req.Type = static_cast<uint8>(EExoConRequestType::SetPlayerAccess);
			Req.A = Sid;
			Req.B = 777;
			Req.C = 1;
			Req.D = 1;
			Con->SendRequest(PC, Req);
			UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: SetPlayerAccess request structure=%d player=777 flags=1 allow=1 (offline QA player)."), Sid);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoBaseQADemo: done (container=%d advAsm=%d asm=%d refiner=%d)."), ContainerIdx, AdvAsmIdx, RegularAsmIdx, RefinerIdx);
	}

	/**
	 * QA-only (Stage 5.4, host/standalone): adds a completed pilot_seat on top of an existing structure (e.g. the 3x3
	 * platform created by ExoDynTest over water) through the real request pipeline — ingredients are granted like
	 * ExoConDemo does, the player is teleported within op reach, PlaceBlock + UpgradeBlock (mallet hits) place and
	 * complete the seat at the first free cell above the block centre. Logs "ExoPilotDynDemo: structure #N seat block #M".
	 */
	void QAAddPilotSeat(UWorld* World, int32 StructureId)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : nullptr;
		UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
		AExoPlayerController* PC = UI ? UI->GetExoPC() : nullptr;
		UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
		if (!UI || !Con || !PC || !Inv)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotDynDemo: UI / construction / inventory is not available."));
			return;
		}
		if (!Con->IsAuthority())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotDynDemo: host/standalone only."));
			return;
		}
		ExoBlocks::EnsureInit();
		const FExoBlockDef* SeatDef = ExoBlocks::Find(FName(TEXT("pilot_seat")));
		if (!SeatDef)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotDynDemo: block definition 'pilot_seat' is not registered."));
			return;
		}
		int32 Sid = StructureId;
		if (Sid <= 0)
		{
			// newest structure (highest id) that does not own a pilot_seat yet
			for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
			{
				if (!Pair.Value.IsValid() || Pair.Value->Blocks.Num() == 0)
				{
					continue;
				}
				bool bHasSeat = false;
				for (const FExoBlockInstance& B : Pair.Value->Blocks)
				{
					if (B.DefId == FName(TEXT("pilot_seat")))
					{
						bHasSeat = true;
						break;
					}
				}
				if (!bHasSeat && Pair.Key > Sid)
				{
					Sid = Pair.Key;
				}
			}
		}
		TSharedPtr<FExoStructure> S = Con->FindStructure(Sid);
		if (!S.IsValid() || S->Blocks.Num() == 0)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotDynDemo: no structure found (run ExoDynTest first)."));
			return;
		}
		const FVector Origin = S->OriginCm;
		FIntVector Cx(0, 0, 0);
		{
			double SX = 0.0, SY = 0.0;
			int32 N = 0, MaxZ = MIN_int32;
			for (const FExoBlockInstance& B : S->Blocks)
			{
				SX += B.Cell.X;
				SY += B.Cell.Y;
				++N;
				MaxZ = FMath::Max(MaxZ, B.Cell.Z);
			}
			Cx = FIntVector(FMath::RoundToInt(SX / FMath::Max(1, N)), FMath::RoundToInt(SY / FMath::Max(1, N)), MaxZ);
		}
		const FIntVector Sz = ExoBlocks::SizeCellsFor(*SeatDef, S->GridKind);
		FIntVector Cell = FIntVector::ZeroValue;
		bool bFound = false;
		for (int32 dz = 1; dz <= 4 && !bFound; ++dz)
		{
			for (int32 dy = 0; dy <= 2 && !bFound; ++dy)
			{
				for (int32 dx = 0; dx <= 2 && !bFound; ++dx)
				{
					for (int32 sy = -1; sy <= 1 && !bFound; ++sy)
					{
						for (int32 sx = -1; sx <= 1 && !bFound; ++sx)
						{
							const FIntVector C(Cx.X + sx, Cx.Y + sy, Cx.Z + dz);
							if (S->IsCellFree(C, Sz))
							{
								Cell = C;
								bFound = true;
							}
						}
					}
				}
			}
		}
		if (!bFound)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotDynDemo: no free cell above structure #%d."), Sid);
			return;
		}
		// QA helper: add the completed seat directly on the authority (same authoritative helpers ExoPilotTest uses),
		// rebuild the power graph and push a StructureSync so the pilot panel / clients see it immediately.
		const int32 NewIdx = Con->AddBlockAuthoritative(*S, FName(TEXT("pilot_seat")), S->CellToWorldCm(Cell), FQuat::Identity, 100);
		if (NewIdx == INDEX_NONE)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoPilotDynDemo: AddBlockAuthoritative(pilot_seat) failed on structure #%d (cell %d,%d,%d)."), Sid, Cell.X, Cell.Y, Cell.Z);
			return;
		}
		Con->RebuildStructureGraph(Sid);
		S = Con->FindStructure(Sid);
		if (S.IsValid())
		{
			++S->Version;
			FExoConEvent SyncEv;
			SyncEv.Type = static_cast<uint8>(EExoConEventType::StructureSync);
			SyncEv.GridId = S->Id;
			SyncEv.Blob = ExoConPersist::ExportStructureJson(*S);
			Con->EmitEvent(SyncEv);
		}
		const bool bComplete = S.IsValid() && S->Blocks.IsValidIndex(NewIdx) && S->Blocks[NewIdx].IsComplete();
		UE_LOG(LogExoWorld, Log, TEXT("ExoPilotDynDemo: structure #%d seat block #%d complete=%d at cell (%d,%d,%d) dynamic=%d grounded=%d."),
			Sid, NewIdx, bComplete ? 1 : 0, Cell.X, Cell.Y, Cell.Z, (S.IsValid() && S->bDynamic) ? 1 : 0, (S.IsValid() && S->bGrounded) ? 1 : 0);
	}

	/** First PIE/Game world (for console commands executed without a world argument). */
	UWorld* FindGameWorldAny()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			UWorld* World = Ctx.World();
			if (World && (Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE))
			{
				return World;
			}
		}
		return nullptr;
	}

	UExoUISubsystem* FindUIAnyWorld()
	{
		UWorld* World = FindGameWorldAny();
		return World ? UExoUISubsystem::Get(World) : nullptr;
	}

}

using namespace ExoUIFilePrivate;

// ============================================================================ Stage 5.2 QA console commands
// Harmless QA hooks (console commands, also runnable through -ExecCmds / Exo.UI.QAScript "exec <cmd>"):
//   ExoBasePanel [StructureId] [BlockIndex]  — open the base control panel (auto: first structure / BasePanel block)
//   ExoBasePanelTab <0..4>                   — 0 Overview, 1 Component crafting, 2 Inventories, 3 Access, 4 Movement (Stage 5.6)
static FAutoConsoleCommandWithWorldAndArgs GExoBasePanelCmd(
	TEXT("ExoBasePanel"),
	TEXT("QA: ExoBasePanel [StructureId] [BlockIndex] - open the base control panel (auto: first structure / BasePanel block)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World ? World : FindGameWorldAny();
		const int32 Sid = Args.Num() > 0 ? FCString::Atoi(*Args[0]) : -1;
		const int32 Block = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : -1;
		QAOpenBasePanel(W, Sid, Block);
	}));

static FAutoConsoleCommandWithWorldAndArgs GExoBasePanelTabCmd(
	TEXT("ExoBasePanelTab"),
	TEXT("QA: ExoBasePanelTab <0..4> - base/pilot panel tab (0 Overview, 1 Component crafting, 2 Inventories, 3 Access, 4 Movement)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : FindUIAnyWorld();
		if (!UI)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoBasePanelTab - UI subsystem is not available."));
			return;
		}
		const int32 Tab = Args.Num() > 0 ? FCString::Atoi(*Args[0]) : 0;
		UI->SetBasePanelQATab(Tab);
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: ExoBasePanelTab -> %d (open=%d, tab=%d)."), Tab, UI->IsBasePanelOpen() ? 1 : 0, UI->GetBasePanelTab());
	}));

// QA scene helper: enriches the -ExoConDemo base with the Stage 5.2 blocks / ingredients / queues through real requests.
static FAutoConsoleCommandWithWorldAndArgs GExoBaseQADemoCmd(
	TEXT("ExoBaseQADemo"),
	TEXT("QA: ExoBaseQADemo - host/standalone: add base_panel, advanced assembler, wind turbine, curved pipes, iron blocks + ingredient stock + queues to the first structure via real requests."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		QAEnrichBaseScene(World ? World : FindGameWorldAny());
	}));

// Stage 5.4 QA: pilot seat panel (same shared widget as the base panel, pilot mode with the dynamics card).
static FAutoConsoleCommandWithWorldAndArgs GExoPilotPanelCmd(
	TEXT("ExoPilotPanel"),
	TEXT("QA: ExoPilotPanel [StructureId] [BlockIndex] - open the pilot seat panel (auto: first structure / first complete PilotSeat block)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World ? World : FindGameWorldAny();
		const int32 Sid = Args.Num() > 0 ? FCString::Atoi(*Args[0]) : -1;
		const int32 Block = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : -1;
		QAOpenPilotPanel(W, Sid, Block);
	}));

// Stage 5.4 QA scene helper: adds a completed pilot_seat on top of an existing dynamic platform (e.g. from ExoDynTest).
static FAutoConsoleCommandWithWorldAndArgs GExoPilotDynDemoCmd(
	TEXT("ExoPilotDynDemo"),
	TEXT("QA: ExoPilotDynDemo [StructureId] - host/standalone: add a completed pilot_seat on top of the newest structure without a seat via real PlaceBlock/UpgradeBlock requests."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World ? World : FindGameWorldAny();
		const int32 Sid = Args.Num() > 0 ? FCString::Atoi(*Args[0]) : -1;
		QAAddPilotSeat(W, Sid);
	}));

// ============================================================================ Stage 5.6 QA console commands (Agent NET-UI)
//   ExoOpenLan            — pause menu «Открыть мир для сети»: reload the current standalone world as a listen server
//   ExoHostSaved <slot>   — multiplayer page «Открыть для сети»: load a saved local world as a listen server
//   ExoHostInfo           — log the host address (<ip>:<port>) + every detected local IPv4 candidate
static FAutoConsoleCommandWithWorldAndArgs GExoOpenLanCmd(
	TEXT("ExoOpenLan"),
	TEXT("QA: ExoOpenLan - open the current local (standalone) world to LAN as a listen server; same slot/seed, progress kept."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : FindUIAnyWorld();
		if (!UI)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoOpenLan - UI subsystem is not available."));
			return;
		}
		UI->HostCurrentWorldAsLan();
	}));

static FAutoConsoleCommandWithWorldAndArgs GExoHostSavedCmd(
	TEXT("ExoHostSaved"),
	TEXT("QA: ExoHostSaved <slot> - host a saved local world as a listen server; same slot/seed, progress kept."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UExoUISubsystem* UI = World ? UExoUISubsystem::Get(World) : FindUIAnyWorld();
		if (!UI)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoHostSaved - UI subsystem is not available."));
			return;
		}
		if (Args.Num() < 1 || Args[0].TrimStartAndEnd().IsEmpty())
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoUI QA: ExoHostSaved <slot> - missing save slot."));
			return;
		}
		UI->HostSavedWorld(Args[0]);
	}));

static FAutoConsoleCommandWithWorldAndArgs GExoHostInfoCmd(
	TEXT("ExoHostInfo"),
	TEXT("QA: ExoHostInfo - log the LAN host address (<ip>:<port>) and all detected local IPv4 candidates."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World ? World : FindGameWorldAny();
		TArray<FString> Candidates;
		const FString& Ip = DetectLanIPv4(&Candidates);
		UExoUISubsystem* UI = W ? UExoUISubsystem::Get(W) : nullptr;
		const FString Address = UI ? UI->GetLanHostAddress() : FString::Printf(TEXT("%s:7777"), *Ip);
		const int32 NetMode = W ? static_cast<int32>(W->GetNetMode()) : -1;
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: ExoHostInfo address=%s netMode=%d candidates=[%s]"), *Address, NetMode, *FString::Join(Candidates, TEXT(", ")));
	}));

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
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;
	BasePanelTab = 0;
	BasePanelSelA = INDEX_NONE;
	BasePanelSelAInv = 0;
	BasePanelSelB = INDEX_NONE;
	BasePanelSelBInv = 0;
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;
	bSpawnSelectOpen = false;
	bPlayerDead = false;
	SpawnOptions.Reset();
	PlayerList.Reset();
	bWorldPauseApplied = false;
	bMenuCameraActive = false;
	bSavesDirty = true;
	RuntimeOf(this);
	bGraphicsSettingsPending = true;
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
	const bool bControlAdded = RT ? RT->bControlAdded : false;
	const bool bBaseAdded = RT ? RT->bBaseAdded : false;
	const bool bSpawnAdded = RT ? RT->bSpawnAdded : false;
	if (GEngine && GEngine->GameViewport)
	{
		if (bSpawnAdded && SpawnSelectWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(SpawnSelectWidget.ToSharedRef());
		}
		if (bBaseAdded && BasePanelWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(BasePanelWidget.ToSharedRef());
		}
		if (bControlAdded && ControlPanelWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(ControlPanelWidget.ToSharedRef());
		}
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
	ControlPanelWidget.Reset();
	BasePanelWidget.Reset();
	SpawnSelectWidget.Reset();
	bControlPanelOpen = false;
	bBasePanelOpen = false;
	bPilotPanelOpen = false;
	bSpawnSelectOpen = false;
	SpawnOptions.Reset();
	PlayerList.Reset();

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

	// Stage 5.7: react to preset applications made by UExoQualitySubsystem (world-begin, URL/ini preset, console
	// ExoQuality / Exo.Quality). Re-seeds the stored per-key graphics keys from the preset defaults when the preset
	// changed (or when the apply was an explicit preset command) so stale keys can never override the chosen preset.
	if (const UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(this))
	{
		const uint32 Serial = Quality->GetPresetApplySerial();
		if (Serial != LastSeenPresetApplySerial)
		{
			LastSeenPresetApplySerial = Serial;
			OnQualityPresetChanged(Quality->GetPreset(), Quality->WasLastPresetApplyExplicit());
		}
	}

	// Stage 5.6: re-apply the persisted expanded graphics settings once the world has begun play, so the user's
	// individual overrides land on top of the quality preset cvars applied by UExoQualitySubsystem::OnWorldBeginPlay.
	if (bGraphicsSettingsPending && World->HasBegunPlay())
	{
		bGraphicsSettingsPending = false;
		ApplyGraphicsSettings();
	}

	// Stage 5.5: drop expired pickup-feed lines.
	PrunePickupFeed();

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
		// ---- QA hooks: control panel + build mode (applied once the world / structures exist) ----------------
		if (PC)
		{
			if (GExoUIQAPanel != RT.LastQAPanel || GExoUIQAPanelStruct != RT.LastQAPanelStruct)
			{
				if (GExoUIQAPanel == -2)
				{
					RT.LastQAPanel = -2;
					RT.LastQAPanelStruct = GExoUIQAPanelStruct;
					if (bControlPanelOpen)
					{
						CloseControlPanel();
					}
				}
				else if (UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(World))
				{
					int32 Sid = GExoUIQAPanelStruct;
					TSharedPtr<FExoStructure> S = Con->FindStructure(Sid);
					if (!S.IsValid())
					{
						Sid = 0;
						for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
						{
							if (Pair.Value.IsValid() && (Sid == 0 || Pair.Key < Sid))
							{
								Sid = Pair.Key;
							}
						}
						S = Con->FindStructure(Sid);
					}
					if (S.IsValid())
					{
						RT.LastQAPanel = GExoUIQAPanel;
						RT.LastQAPanelStruct = GExoUIQAPanelStruct;
						if (bInventoryOpen)
						{
							CloseInventory();
						}
						OpenControlPanel(Sid, GExoUIQAPanel >= 0 ? GExoUIQAPanel : INDEX_NONE);
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QAPanel request=%d -> structure=%d block=%d (open=%d)."),
							GExoUIQAPanel, ControlPanelStructureId, ControlPanelBlockIndex, IsControlPanelOpen() ? 1 : 0);
					}
				}
			}
			if (bControlPanelOpen && GExoUIQAPanelBlock >= 0 && GExoUIQAPanelBlock != RT.LastQAPanelBlock)
			{
				RT.LastQAPanelBlock = GExoUIQAPanelBlock;
				SetControlPanelBlock(GExoUIQAPanelBlock);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QAPanelBlock -> %d (selected=%d)."), GExoUIQAPanelBlock, ControlPanelBlockIndex);
			}
			if (GExoUIQABuild != RT.LastQABuild)
			{
				RT.LastQABuild = GExoUIQABuild;
				if (UExoBuildComponent* Build = PC->GetBuildSystem())
				{
					if (GExoUIQABuild != 0)
					{
						if (bInventoryOpen)
						{
							CloseInventory();
						}
						if (bControlPanelOpen)
						{
							CloseControlPanel();
						}
						ExoBlocks::EnsureInit();
						Build->EnterBuildMode(FName(*GExoUIQABuildBlock));
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QABuild -> enter build mode with '%s'."), *GExoUIQABuildBlock);
					}
					else
					{
						Build->ExitBuildMode();
						UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QABuild -> exit build mode."));
					}
				}
			}
		}
		// ---- QA hooks: base control panel tab / selection + spawn-select preview (Stage 5.2) ----------------------
		if (GExoUIQABaseTab != RT.LastQABaseTab)
		{
			RT.LastQABaseTab = GExoUIQABaseTab;
			if (GExoUIQABaseTab >= 0 && (bBasePanelOpen || bPilotPanelOpen))
			{
				SetBasePanelQATab(GExoUIQABaseTab);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QABaseTab -> %d."), BasePanelTab);
			}
		}
		if (GExoUIQABaseSelectBlock != RT.LastQABaseSel)
		{
			RT.LastQABaseSel = GExoUIQABaseSelectBlock;
			if (GExoUIQABaseSelectBlock >= 0 && (bBasePanelOpen || bPilotPanelOpen))
			{
				const bool bOk = SelectBasePanelBlock(GExoUIQABaseSelectBlock, false);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QABaseSelectBlock -> %d (ok=%d, selA=%d:%d, selB=%d:%d)."),
					GExoUIQABaseSelectBlock, bOk ? 1 : 0, BasePanelSelA, BasePanelSelAInv, BasePanelSelB, BasePanelSelBInv);
			}
		}
		// Stage 5.4 QA: pilot seat panel (Exo.UI.QAPilot / Exo.UI.QAPilotStruct, live changes).
		if (GExoUIQAPilot != RT.LastQAPilot || GExoUIQAPilotStruct != RT.LastQAPilotStruct)
		{
			if (GExoUIQAPilot == -2)
			{
				RT.LastQAPilot = -2;
				RT.LastQAPilotStruct = GExoUIQAPilotStruct;
				if (bPilotPanelOpen)
				{
					ClosePilotPanel();
				}
			}
			else if (UExoConstructionSubsystem* ConQA = UExoConstructionSubsystem::Get(World))
			{
				RT.LastQAPilot = GExoUIQAPilot;
				RT.LastQAPilotStruct = GExoUIQAPilotStruct;
				QAOpenPilotPanel(World, GExoUIQAPilotStruct, GExoUIQAPilot >= 0 ? GExoUIQAPilot : INDEX_NONE);
			}
		}
		if (GExoUIQASpawnSelect != RT.LastQASpawn)
		{
			RT.LastQASpawn = GExoUIQASpawnSelect;
			if (GExoUIQASpawnSelect != 0)
			{
				ShowSpawnSelect(QAFakeSpawnOptions(World, UExoConstructionSubsystem::Get(World)));
				RT.bQASpawnActive = true;
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QASpawnSelect -> preview shown (%d options)."), SpawnOptions.Num());
			}
			else if (RT.bQASpawnActive)
			{
				RT.bQASpawnActive = false;
				HideSpawnSelect();
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: QASpawnSelect -> preview hidden."));
			}
		}
		// Stage 5.4: seated player, no modal open -> F stands up (Esc is handled in OnEscape). The pilot panel is closed
		// already (when it is open, gameplay input is blocked and F is ignored).
		if (PC && PC->IsLocalController() && !IsGameplayInputBlocked() && PCIsSeated(PC))
		{
			if (PC->WasInputKeyJustPressed(EKeys::F))
			{
				const int32 SeatSid = PCSeatedStructureId(PC);
				const int32 SeatBlock = PCSeatedBlockIndex(PC);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: F while seated -> RequestSitSeat(false) (structure=%d, seat block=%d)."), SeatSid, SeatBlock);
				PCRequestSitSeat(PC, SeatSid, SeatBlock, false);
				ApplyInputMode();
			}
		}
		// Stage 5.8 (SEAT-CTRL): K while seated toggles the pilot control panel — opens it when closed (so the player can
		// look around / drive with the mouse captured) and closes it when open (so mouse look works again). K is not bound
		// to any other action. When the panel is open its widget has keyboard focus but leaves K unhandled (SExoBasePanel::
		// OnKeyDown only consumes Esc / 1..5), so the key bubbles to the viewport and PlayerInput records the press.
		// Chat / text entry / pause / main menu / spawn select / other gameplay modals block the toggle (pure state machine
		// ExoSeat::ResolvePilotPanelKey); OpenPilotPanel / ClosePilotPanel re-apply the input mode (cursor + flush keys).
		if (PC && PC->IsLocalController() && PCIsSeated(PC) && PC->WasInputKeyJustPressed(EKeys::K))
		{
			ExoSeat::FPilotPanelKeyContext Ctx;
			Ctx.bSeated = true;
			Ctx.bKeyPressed = true;
			Ctx.bDead = PC->IsDead();
			Ctx.bPilotPanelOpen = bPilotPanelOpen;
			Ctx.bChatInputOpen = bChatInputOpen;
			Ctx.bTextInputFocused = bChatInputOpen; // the chat line is the only gameplay text entry
			Ctx.bPausedMenuVisible = (State == EExoUIState::Paused);
			Ctx.bMainMenuVisible = (State == EExoUIState::MainMenu);
			Ctx.bSpawnSelectOpen = bSpawnSelectOpen;
			Ctx.bInventoryOpen = bInventoryOpen;
			Ctx.bControlPanelOpen = bControlPanelOpen;
			Ctx.bBasePanelOpen = bBasePanelOpen;
			const ExoSeat::EPilotPanelKeyAction Action = ExoSeat::ResolvePilotPanelKey(Ctx);
			const int32 SeatSid = PCSeatedStructureId(PC);
			const int32 SeatBlock = PCSeatedBlockIndex(PC);
			if (Action == ExoSeat::EPilotPanelKeyAction::Open)
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: K while seated -> open pilot panel (structure=%d, seat block=%d)."), SeatSid, SeatBlock);
				OpenPilotPanel(SeatSid, SeatBlock);
			}
			else if (Action == ExoSeat::EPilotPanelKeyAction::Close)
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: K while seated -> close pilot panel (structure=%d, seat block=%d)."), SeatSid, SeatBlock);
				ClosePilotPanel();
			}
		}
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

	// Stage 5.6: after a listen-server travel started from the UI, tell the host once which address to give friends.
	AnnounceHostInfoIfPending();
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
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;
	BasePanelSelA = INDEX_NONE;
	BasePanelSelB = INDEX_NONE;
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;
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
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;
	BasePanelSelA = INDEX_NONE;
	BasePanelSelB = INDEX_NONE;
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;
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

	// Apply persisted graphics settings (FOV on the pawn camera, view distance, shadows, AA, GI, sky, water, far
	// terrain, vegetation density, wind/spawn animations, FPS cap, VSync) and master volume. Stage 5.6: one shared
	// path for startup, Apply and gameplay start.
	ApplyGraphicsSettings();
	bGraphicsSettingsPending = false;
	FApp::SetVolumeMultiplier(FMath::Clamp(GetSettingFloat(TEXT("Volume"), 80.0f) / 100.0f, 0.0f, 1.0f));
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: gameplay started (HUD widget %s)."), HudWidget.IsValid() ? TEXT("ready") : TEXT("missing"));
}

void UExoUISubsystem::EnterPause()
{
	if (State != EExoUIState::Gameplay)
	{
		return;
	}
	if (bSpawnSelectOpen)
	{
		return; // the death screen stays until the player respawns (Esc / pause is ignored while dead)
	}
	State = EExoUIState::Paused;
	MenuPage = EExoMainMenuPage::Pause;
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;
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
	if (State != EExoUIState::Gameplay || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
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
	if (State != EExoUIState::Gameplay || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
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
	if (State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
	{
		return;
	}
	bChatInputOpen = true;
	ApplyInputMode();
}

// ---------------------------------------------------------------------------- structure control panel modal (Stage 5)

void UExoUISubsystem::OpenControlPanel(int32 StructureId, int32 BlockIndex)
{
	if (State != EExoUIState::Gameplay || bChatInputOpen || bPilotPanelOpen || bSpawnSelectOpen)
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(StructureId) : nullptr;
	if (!Struct.IsValid())
	{
		return;
	}
	ExoBlocks::EnsureInit();
	auto IsUsable = [&Struct](int32 Idx) -> bool
	{
		if (!Struct->Blocks.IsValidIndex(Idx))
		{
			return false;
		}
		const FExoBlockInstance& B = Struct->Blocks[Idx];
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		return Def && B.IsComplete() && (Def->bFunctional || Def->bStoresItems);
	};
	int32 Resolved = BlockIndex;
	if (!IsUsable(Resolved))
	{
		// Fall back to the nearest functional block of the structure (to the local player's view point).
		Resolved = INDEX_NONE;
		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		if (AExoPlayerController* P = GetExoPC())
		{
			P->GetPlayerViewPoint(ViewLoc, ViewRot);
		}
		const int32 Nearest = Con->FindNearestFunctionalBlock(StructureId, ViewLoc);
		if (IsUsable(Nearest))
		{
			Resolved = Nearest;
		}
		else
		{
			for (int32 i = 0; i < Struct->Blocks.Num(); ++i)
			{
				if (IsUsable(i))
				{
					Resolved = i;
					break;
				}
			}
		}
		if (Resolved == INDEX_NONE)
		{
			return; // no functional blocks on this structure
		}
	}
	if (bInventoryOpen)
	{
		// The control panel replaces the inventory modal.
		bInventoryOpen = false;
		bQuickBuild = false;
	}
	if (bBasePanelOpen)
	{
		// The structure control panel also replaces the base control panel modal.
		bBasePanelOpen = false;
		BasePanelStructureId = 0;
		BasePanelBlockIndex = INDEX_NONE;
	}
	if (bPilotPanelOpen)
	{
		// ... and the pilot seat panel modal.
		bPilotPanelOpen = false;
		PilotPanelStructureId = 0;
		PilotPanelBlockIndex = INDEX_NONE;
	}
	bControlPanelOpen = true;
	ControlPanelStructureId = StructureId;
	ControlPanelBlockIndex = Resolved;
	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: control panel opened (structure=%d, block=%d, requested block=%d)."), StructureId, Resolved, BlockIndex);
}

void UExoUISubsystem::CloseControlPanel()
{
	if (!bControlPanelOpen)
	{
		return;
	}
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: control panel closed."));
}

void UExoUISubsystem::SetControlPanelBlock(int32 BlockIndex)
{
	if (!bControlPanelOpen || BlockIndex < 0)
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(ControlPanelStructureId) : nullptr;
	if (!Struct.IsValid() || !Struct->Blocks.IsValidIndex(BlockIndex))
	{
		return;
	}
	ExoBlocks::EnsureInit();
	const FExoBlockInstance& B = Struct->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
	if (!Def || !(Def->bFunctional || Def->bStoresItems))
	{
		return;
	}
	ControlPanelBlockIndex = BlockIndex;
}

// ---------------------------------------------------------------------------- base control panel modal (Stage 5.2)

void UExoUISubsystem::OpenBasePanel(int32 StructureId, int32 BlockIndex)
{
	if (State != EExoUIState::Gameplay || bSpawnSelectOpen)
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(StructureId) : nullptr;
	if (!Struct.IsValid())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: OpenBasePanel ignored (structure %d not found)."), StructureId);
		return;
	}
	ExoBlocks::EnsureInit();

	// Resolve the BasePanel block: requested index -> first complete BasePanel block -> first functional / storage block.
	int32 Resolved = BlockIndex;
	bool bValidPanel = false;
	if (Struct->Blocks.IsValidIndex(Resolved))
	{
		const FExoBlockInstance& B = Struct->Blocks[Resolved];
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		bValidPanel = Def && B.IsComplete() && (Def->Family == EExoBlockFamily::BasePanel || Def->bFunctional || Def->bStoresItems);
	}
	if (!bValidPanel)
	{
		Resolved = INDEX_NONE;
		for (int32 Pass = 0; Pass < 2 && Resolved == INDEX_NONE; ++Pass)
		{
			for (int32 i = 0; i < Struct->Blocks.Num(); ++i)
			{
				const FExoBlockInstance& B = Struct->Blocks[i];
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (!Def || !B.IsComplete())
				{
					continue;
				}
				if (Pass == 0 ? (Def->Family == EExoBlockFamily::BasePanel) : (Def->bFunctional || Def->bStoresItems))
				{
					Resolved = i;
					break;
				}
			}
		}
	}

	// The base panel modal replaces every other gameplay modal.
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;

	bBasePanelOpen = true;
	BasePanelStructureId = StructureId;
	BasePanelBlockIndex = Resolved;
	BasePanelTab = 0;
	BasePanelSelA = INDEX_NONE;
	BasePanelSelAInv = 0;
	BasePanelSelB = INDEX_NONE;
	BasePanelSelBInv = 0;

	InitPanelSelection(*Struct, StructureId);

	// Request the player list (both host and client call the Server RPC; the host executes it locally) and refresh the
	// structure snapshot view (clients pull a fresh StructureSync; the authority already broadcasts its changes).
	if (AExoPlayerController* PC = GetExoPC())
	{
		if (PC->IsLocalController())
		{
			PC->Server_RequestPlayerList();
			if (World && World->GetNetMode() == NM_Client)
			{
				PC->Server_ConSyncRequest();
			}
		}
	}

	FExoUIRuntime& RT = RuntimeOf(this);
	RT.LastQABaseTab = GExoUIQABaseTab; // keep cvar tracking in sync; SetBasePanelQATab() is the QA entry point
	RT.LastQABaseSel = -1;              // let a pending Exo.UI.QABaseSelectBlock apply on the next tick

	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: base panel opened (structure=%d, block=%d, requested block=%d, selA=%d:%d, selB=%d:%d)."),
		StructureId, Resolved, BlockIndex, BasePanelSelA, BasePanelSelAInv, BasePanelSelB, BasePanelSelBInv);
}

void UExoUISubsystem::InitPanelSelection(const FExoStructure& Struct, int32 StructureId)
{
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	// Initial inventory selection: A = first container (else first machine input), B = the next storage block or the
	// machine output of A (so input + output are shown side by side).
	if (Con)
	{
		const FExoBaseSummary Summary = ExoBase::GatherBase(*Con, StructureId);
		int32 FirstContainer = INDEX_NONE;
		int32 FirstMachine = INDEX_NONE;
		for (const FExoBaseStorage& St : Summary.Storages)
		{
			if (St.BlockIndex < 0 || St.InvKind != 0 || !Struct.Blocks.IsValidIndex(St.BlockIndex))
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(Struct.Blocks[St.BlockIndex].DefId);
			if (!Def)
			{
				continue;
			}
			if (Def->OutputSlots > 0)
			{
				if (FirstMachine == INDEX_NONE)
				{
					FirstMachine = St.BlockIndex;
				}
			}
			else if (FirstContainer == INDEX_NONE)
			{
				FirstContainer = St.BlockIndex;
			}
		}
		const int32 A = FirstContainer != INDEX_NONE ? FirstContainer : FirstMachine;
		if (A != INDEX_NONE)
		{
			const FExoBlockDef* DefA = ExoBlocks::Find(Struct.Blocks[A].DefId);
			BasePanelSelA = A;
			BasePanelSelAInv = 0;
			if (DefA && DefA->OutputSlots > 0)
			{
				BasePanelSelB = A;
				BasePanelSelBInv = 1;
			}
			else
			{
				// Container as A: prefer another container as target B (container ↔ container transfer), otherwise the
				// next storage block, otherwise the output of A when it is a machine.
				const FExoBaseStorage* NextAny = nullptr;
				for (const FExoBaseStorage& St : Summary.Storages)
				{
					if (St.BlockIndex >= 0 && St.BlockIndex != A && St.InvKind == 0 && Struct.Blocks.IsValidIndex(St.BlockIndex))
					{
						if (!NextAny)
						{
							NextAny = &St;
						}
						const FExoBlockDef* OtherDef = ExoBlocks::Find(Struct.Blocks[St.BlockIndex].DefId);
						if (OtherDef && OtherDef->OutputSlots == 0)
						{
							BasePanelSelB = St.BlockIndex;
							BasePanelSelBInv = 0;
							break;
						}
					}
				}
				if (BasePanelSelB == INDEX_NONE && NextAny)
				{
					BasePanelSelB = NextAny->BlockIndex;
					BasePanelSelBInv = 0;
				}
				if (BasePanelSelB == INDEX_NONE)
				{
					for (const FExoBaseStorage& St : Summary.Storages)
					{
						if (St.BlockIndex == A && St.InvKind == 1)
						{
							BasePanelSelB = A;
							BasePanelSelBInv = 1;
							break;
						}
					}
				}
			}
		}
	}
}

void UExoUISubsystem::CloseBasePanel()
{
	if (!bBasePanelOpen)
	{
		return;
	}
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;
	BasePanelTab = 0;
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: base panel closed."));
}

// ---------------------------------------------------------------------------- pilot seat panel modal (Stage 5.4)

void UExoUISubsystem::OpenPilotPanel(int32 StructureId, int32 BlockIndex)
{
	if (State != EExoUIState::Gameplay || bSpawnSelectOpen)
	{
		return;
	}
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(StructureId) : nullptr;
	if (!Struct.IsValid())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: OpenPilotPanel ignored (structure %d not found)."), StructureId);
		return;
	}
	ExoBlocks::EnsureInit();

	// Resolve the seat block: requested index -> first complete PilotSeat block -> first functional / storage block.
	int32 Resolved = BlockIndex;
	bool bValidSeat = false;
	if (Struct->Blocks.IsValidIndex(Resolved))
	{
		const FExoBlockInstance& B = Struct->Blocks[Resolved];
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		bValidSeat = Def && B.IsComplete() && (Def->Family == EExoBlockFamily::PilotSeat || Def->Family == EExoBlockFamily::BasePanel || Def->bFunctional || Def->bStoresItems);
	}
	if (!bValidSeat)
	{
		Resolved = INDEX_NONE;
		for (int32 Pass = 0; Pass < 2 && Resolved == INDEX_NONE; ++Pass)
		{
			for (int32 i = 0; i < Struct->Blocks.Num(); ++i)
			{
				const FExoBlockInstance& B = Struct->Blocks[i];
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (!Def || !B.IsComplete())
				{
					continue;
				}
				if (Pass == 0 ? (Def->Family == EExoBlockFamily::PilotSeat) : (Def->bFunctional || Def->bStoresItems))
				{
					Resolved = i;
					break;
				}
			}
		}
	}

	// The pilot seat panel modal replaces every other gameplay modal (including the base control panel).
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;

	bPilotPanelOpen = true;
	PilotPanelStructureId = StructureId;
	PilotPanelBlockIndex = Resolved;
	BasePanelTab = 0;
	BasePanelSelA = INDEX_NONE;
	BasePanelSelAInv = 0;
	BasePanelSelB = INDEX_NONE;
	BasePanelSelBInv = 0;
	InitPanelSelection(*Struct, StructureId);

	// Same refresh as the base panel: player list (host executes locally, clients send the RPC) + fresh snapshot on clients.
	if (AExoPlayerController* PC = GetExoPC())
	{
		if (PC->IsLocalController())
		{
			PC->Server_RequestPlayerList();
			if (World && World->GetNetMode() == NM_Client)
			{
				PC->Server_ConSyncRequest();
			}
		}
	}

	FExoUIRuntime& RT = RuntimeOf(this);
	RT.LastQABaseTab = GExoUIQABaseTab;
	RT.LastQABaseSel = -1;

	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: pilot panel opened (structure=%d, seat block=%d, requested block=%d, dynamic=%d, selA=%d:%d, selB=%d:%d)."),
		StructureId, Resolved, BlockIndex, (Struct->bDynamic || !Struct->bGrounded) ? 1 : 0, BasePanelSelA, BasePanelSelAInv, BasePanelSelB, BasePanelSelBInv);
}

void UExoUISubsystem::ClosePilotPanel()
{
	if (!bPilotPanelOpen)
	{
		return;
	}
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;
	BasePanelTab = 0;
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: pilot panel closed."));
}

void UExoUISubsystem::SetBasePanelTab(int32 Tab)
{
	BasePanelTab = FMath::Clamp(Tab, 0, 5); // 5 = «Механизмы» (Stage 6.0)
}

void UExoUISubsystem::SetBasePanelQATab(int32 Tab)
{
	SetBasePanelTab(Tab);
	RuntimeOf(this).LastQABaseTab = GExoUIQABaseTab;
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: base panel tab -> %d (open=%d)."), BasePanelTab, (bBasePanelOpen || bPilotPanelOpen) ? 1 : 0);
}

void UExoUISubsystem::SetBasePanelSelection(int32 InSelA, int32 InInvA, int32 InSelB, int32 InInvB)
{
	BasePanelSelA = InSelA;
	BasePanelSelAInv = InInvA == 1 ? 1 : 0;
	BasePanelSelB = InSelB;
	BasePanelSelBInv = InInvB == 1 ? 1 : 0;
}

bool UExoUISubsystem::SelectBasePanelBlock(int32 BlockIndex, bool bAsSecondary)
{
	if (!bBasePanelOpen && !bPilotPanelOpen)
	{
		return false;
	}
	const int32 PanelSid = GetActivePanelStructureId();
	UWorld* World = GetWorld();
	UExoConstructionSubsystem* Con = World ? UExoConstructionSubsystem::Get(World) : nullptr;
	TSharedPtr<FExoStructure> S = Con ? Con->FindStructure(PanelSid) : nullptr;
	if (!S.IsValid() || !S->Blocks.IsValidIndex(BlockIndex))
	{
		return false;
	}
	const FExoBlockInstance& B = S->Blocks[BlockIndex];
	const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
	if (!Def || !B.IsComplete() || !Def->bStoresItems || (Def->InputSlots <= 0 && Def->OutputSlots <= 0))
	{
		return false;
	}
	const bool bMachine = Def->OutputSlots > 0;

	// Picks the next storage block different from A as the secondary (B) target; falls back to A's output when it is a machine.
	auto PickNextStorageB = [&]()
	{
		BasePanelSelB = INDEX_NONE;
		BasePanelSelBInv = 0;
		const FExoBaseSummary Summary = ExoBase::GatherBase(*Con, PanelSid);
		// Prefer another container (container ↔ container transfer), else any other storage block, else A's output.
		for (const FExoBaseStorage& St : Summary.Storages)
		{
			if (St.BlockIndex >= 0 && St.BlockIndex != BasePanelSelA && St.InvKind == 0 && S->Blocks.IsValidIndex(St.BlockIndex))
			{
				const FExoBlockDef* OtherDef = ExoBlocks::Find(S->Blocks[St.BlockIndex].DefId);
				if (OtherDef && OtherDef->OutputSlots == 0)
				{
					BasePanelSelB = St.BlockIndex;
					BasePanelSelBInv = 0;
					return;
				}
			}
		}
		for (const FExoBaseStorage& St : Summary.Storages)
		{
			if (St.BlockIndex >= 0 && St.BlockIndex != BasePanelSelA && St.InvKind == 0 && S->Blocks.IsValidIndex(St.BlockIndex))
			{
				BasePanelSelB = St.BlockIndex;
				BasePanelSelBInv = 0;
				return;
			}
		}
		for (const FExoBaseStorage& St : Summary.Storages)
		{
			if (St.BlockIndex == BasePanelSelA && St.InvKind == 1)
			{
				BasePanelSelB = BasePanelSelA;
				BasePanelSelBInv = 1;
				return;
			}
		}
	};

	if (bAsSecondary)
	{
		// Shift / right click on a sidebar block: assign it as target storage B.
		if (BasePanelSelA == BlockIndex && bMachine)
		{
			BasePanelSelB = BlockIndex;
			BasePanelSelBInv = (BasePanelSelAInv == 0) ? 1 : 0;
		}
		else
		{
			BasePanelSelB = BlockIndex;
			BasePanelSelBInv = 0;
		}
		return true;
	}

	const int32 OldA = BasePanelSelA;
	BasePanelSelA = BlockIndex;
	BasePanelSelAInv = 0;
	if (BasePanelSelB != INDEX_NONE && BasePanelSelB == BlockIndex && BasePanelSelBInv == 0)
	{
		// B collided with the new A.
		if (bMachine)
		{
			BasePanelSelB = BlockIndex;
			BasePanelSelBInv = 1;
		}
		else
		{
			PickNextStorageB();
		}
	}
	else if (bMachine)
	{
		// Machine as A: show its output right next to the input unless B is already another block.
		if (BasePanelSelB == INDEX_NONE || BasePanelSelB == BlockIndex)
		{
			BasePanelSelB = BlockIndex;
			BasePanelSelBInv = 1;
		}
	}
	if (OldA != BlockIndex && BasePanelSelB == OldA)
	{
		// B used to be the old A / its output: pick a fresh target.
		PickNextStorageB();
	}
	return true;
}

// ---------------------------------------------------------------------------- death / spawn select modal (Stage 5.2)

void UExoUISubsystem::ShowSpawnSelect(const TArray<FExoSpawnOption>& Options)
{
	SpawnOptions = Options;
	bSpawnSelectOpen = true;
	bPlayerDead = true;
	// The death screen replaces every gameplay modal (no Esc / pause while dead).
	bInventoryOpen = false;
	bQuickBuild = false;
	bChatInputOpen = false;
	bControlPanelOpen = false;
	ControlPanelStructureId = 0;
	ControlPanelBlockIndex = INDEX_NONE;
	bBasePanelOpen = false;
	BasePanelStructureId = 0;
	BasePanelBlockIndex = INDEX_NONE;
	bPilotPanelOpen = false;
	PilotPanelStructureId = 0;
	PilotPanelBlockIndex = INDEX_NONE;
	EnsureWidgets();
	SyncViewportWidgets(this);
	ApplyInputMode();
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: spawn select shown (%d option(s))."), SpawnOptions.Num());
}

void UExoUISubsystem::HideSpawnSelect()
{
	const bool bWasOpen = bSpawnSelectOpen;
	bSpawnSelectOpen = false;
	bPlayerDead = false;
	SpawnOptions.Reset();
	if (bWasOpen || bInventoryOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen)
	{
		SyncViewportWidgets(this);
		ApplyInputMode();
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: spawn select hidden (was open=%d)."), bWasOpen ? 1 : 0);
}

void UExoUISubsystem::SetPlayerDead(bool bDead)
{
	bPlayerDead = bDead;
	if (!bDead)
	{
		if (bSpawnSelectOpen)
		{
			HideSpawnSelect();
		}
		return;
	}
	// Dying closes every open gameplay modal; the death screen itself arrives through ShowSpawnSelect.
	if (bInventoryOpen || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen)
	{
		bInventoryOpen = false;
		bQuickBuild = false;
		bChatInputOpen = false;
		bControlPanelOpen = false;
		ControlPanelStructureId = 0;
		ControlPanelBlockIndex = INDEX_NONE;
		bBasePanelOpen = false;
		BasePanelStructureId = 0;
		BasePanelBlockIndex = INDEX_NONE;
		bPilotPanelOpen = false;
		PilotPanelStructureId = 0;
		PilotPanelBlockIndex = INDEX_NONE;
		SyncViewportWidgets(this);
		ApplyInputMode();
	}
}

void UExoUISubsystem::SetPlayerList(const TArray<FExoPlayerInfo>& InPlayers)
{
	PlayerList = InPlayers;
	UE_LOG(LogExoWorld, Verbose, TEXT("ExoUI: player list received (%d)."), PlayerList.Num());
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
	if (State != EExoUIState::Gameplay || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
	{
		return; // I/B are ignored while a modal panel or the death screen is open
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
	if (State != EExoUIState::Gameplay || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
	{
		return;
	}
	OpenBuildMenu();
}

void UExoUISubsystem::OnGameKey_Chat()
{
	if (State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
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
		if (bSpawnSelectOpen)
		{
			return; // the death / spawn-select screen stays until the player respawns (Esc does nothing)
		}
		if (bPilotPanelOpen)
		{
			ClosePilotPanel(); // pilot seat panel closes first and keeps the player seated
		}
		else if (bBasePanelOpen)
		{
			CloseBasePanel(); // base panel closes first (before chat / control panel / inventory / pause)
		}
		else if (bChatInputOpen)
		{
			CloseChatInput();
		}
		else if (bControlPanelOpen)
		{
			CloseControlPanel();
		}
		else if (bInventoryOpen)
		{
			CloseInventory();
		}
		else if (AExoPlayerController* PC = GetExoPC(); PC && PCIsSeated(PC))
		{
			// Stage 5.4: Esc while seated (and no modal open) stands up and consumes the key (no pause menu).
			const int32 SeatSid = PCSeatedStructureId(PC);
			const int32 SeatBlock = PCSeatedBlockIndex(PC);
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: Esc while seated -> RequestSitSeat(false) (structure=%d, seat block=%d)."), SeatSid, SeatBlock);
			PCRequestSitSeat(PC, SeatSid, SeatBlock, false);
			ApplyInputMode();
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
	if (State != EExoUIState::Gameplay || bInventoryOpen || bChatInputOpen || bControlPanelOpen || bBasePanelOpen || bPilotPanelOpen || bSpawnSelectOpen)
	{
		return;
	}
	AExoPlayerController* PC = GetExoPC();
	UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
	if (!Inv || FMath::IsNearlyZero(Delta))
	{
		return;
	}
	// Stage 5.4 (BUILDSNAP): Ctrl + wheel in build mode changes the build projection distance and never switches the hotbar.
	if (UExoBuildComponent* Build = PC->GetBuildSystem())
	{
		const bool bCtrlDown = PC->IsInputKeyDown(EKeys::LeftControl) || PC->IsInputKeyDown(EKeys::RightControl);
		if (bCtrlDown && Build->IsInBuildMode() && !IsGameplayInputBlocked())
		{
			Build->AdjustProjectionDistance(Delta);
			return;
		}
	}
	constexpr int32 N = UExoInventoryComponent::NumHotbar;
	const int32 Cur = Inv->GetSelectedHotbar();
	const int32 Step = Delta > 0.0f ? -1 : 1; // wheel up = previous slot
	Inv->PreviewSelectHotbar((Cur + Step + N) % N);
}

void UExoUISubsystem::HandleHotbarRightClick(int32 SlotIndex)
{
	if (SlotIndex < 0 || SlotIndex >= UExoInventoryComponent::NumHotbar)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	if (LastHotbarRClickSlot == SlotIndex && (Now - LastHotbarRClickTime) <= 0.35)
	{
		// Second right click on the same cell within 0.35 s: clear the hotbar cell (item binding + pinned block).
		LastHotbarRClickSlot = INDEX_NONE;
		LastHotbarRClickTime = -100.0;
		if (AExoPlayerController* PC = GetExoPC())
		{
			if (UExoInventoryComponent* Inv = PC->GetInventory())
			{
				Inv->RequestClearHotbar(SlotIndex);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: hotbar slot %d cleared (double RMB)."), SlotIndex + 1);
			}
		}
	}
	else
	{
		LastHotbarRClickSlot = SlotIndex;
		LastHotbarRClickTime = Now;
	}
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
	StartNewWorld(UExoWorldSettings::Get()->WorldSeed);
}

void UExoUISubsystem::StartNewWorld(uint32 Seed)
{
	// Stage 5.3: seed from the Saves page («Сид мира» field / «Случайный» button) → Seed= map option, parsed by
	// AExoGameMode::InitGame exactly like HostGame does for a listen server.
	const FDateTime Now = FDateTime::Now();
	const FString Slot = FString::Printf(TEXT("World_%s"), *Now.ToString(TEXT("%Y%m%d_%H%M%S")));
	const FString Options = FString::Printf(TEXT("Seed=%u&SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=%s"),
		Seed, *Slot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: starting new single-player world (seed=%u, slot=%s)."), Seed, *Slot);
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
	GExoHostInfoPending = true; // Stage 5.6: show the host address once after the reload as a listen server
	ReopenLevelWithOptions(Options, true);
}

// ---- Stage 5.6 (Agent NET-UI): open the current local world to LAN / host a saved local world -------------------

void UExoUISubsystem::HostCurrentWorldAsLan()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const ENetMode NetMode = World->GetNetMode();
	if (NetMode != NM_Standalone)
	{
		// Already a network session (listen host, client or dedicated): there is no local world to re-open.
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: HostCurrentWorldAsLan ignored (netMode=%s; world is already networked)."),
			NetMode == NM_ListenServer ? TEXT("ListenServer") : (NetMode == NM_Client ? TEXT("Client") : TEXT("DedicatedServer")));
		return;
	}
	AExoWorldManager* Manager = GetWorldManager();
	if (!Manager || !Manager->IsWorldReady())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: HostCurrentWorldAsLan ignored (world manager not ready)."));
		return;
	}
	const uint32 Seed = Manager->GetWorldSeed();
	const FString CleanSlot = SanitizeSlotName(Manager->GetSaveSlot(), TEXT("Stage1"));

	// Same world, same slot, progress kept. ResetSave=0 is explicit: AExoGameMode::ResolveConfiguration would otherwise
	// fall back to !UExoWorldSettings::bAutoLoadSave (a config override could wipe the save on travel). The game mode
	// parses Seed/SaveSlot/ResetSave/SkipMenu/Quality from the travel URL (ResolveConfiguration), boots the existing
	// slot with bResetSave=false, skips the main menu and becomes a listen server because of "?listen".
	const FString Options = FString::Printf(TEXT("Seed=%u&SaveSlot=%s&ResetSave=0&SkipMenu=1&Quality=%s"),
		Seed, *CleanSlot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: HostCurrentWorldAsLan slot=%s seed=%u -> ServerTravel /Game/Maps/%s?listen?%s"),
		*CleanSlot, Seed, GMapPackage, *Options);
	GExoHostInfoPending = true;
	ReopenLevelWithOptions(Options, true);
}

void UExoUISubsystem::HostSavedWorld(const FString& Slot)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const ENetMode NetMode = World->GetNetMode();
	if (NetMode == NM_Client || NetMode == NM_DedicatedServer)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: HostSavedWorld is only available on a standalone/listen host."));
		return;
	}
	const FString CleanSlot = SanitizeSlotName(Slot, FString());
	if (CleanSlot.IsEmpty())
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: HostSavedWorld ignored (invalid save slot '%s')."), *Slot);
		return;
	}

	// Resolve the saved world's seed. UExoChunkSubsystem::InitializeWorld → FExoWorldPersistence::Open rejects a slot
	// whose manifest seed differs from the requested Seed (it would silently fall back to a "<slot>_seed<seed>" copy),
	// so the seed MUST come from the save itself — not from the settings default. FExoSaveInfo.Seed already holds the
	// manifest seed; when the list is not built yet we read the manifest header directly.
	uint32 Seed = 0;
	int32 Version = 0;
	bool bFound = ReadSaveManifestHeader(CleanSlot, Seed, &Version);
	if (!bFound)
	{
		// Manifest not readable directly (unexpected): fall back to the cached save list (same header is parsed there).
		for (const FExoSaveInfo& Info : Saves)
		{
			if (Info.Slot == CleanSlot && Info.Version > 0)
			{
				Seed = Info.Seed;
				Version = Info.Version;
				bFound = true;
				break;
			}
		}
	}
	if (!bFound)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoUI: HostSavedWorld ignored (no local save in slot '%s')."), *CleanSlot);
		return;
	}

	// Mirrors LoadSave's URL (existing slot, no regeneration) + explicit ResetSave=0 + "?listen" via ReopenLevelWithOptions.
	const FString Options = FString::Printf(TEXT("Seed=%u&SaveSlot=%s&ResetSave=0&SkipMenu=1&Quality=%s"),
		Seed, *CleanSlot, UExoQualitySubsystem::PresetName(GetQualityPreset()));
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: HostSavedWorld slot=%s seed=%u (manifest v%d) -> ServerTravel /Game/Maps/%s?listen?%s"),
		*CleanSlot, Seed, Version, GMapPackage, *Options);
	GExoHostInfoPending = true;
	ReopenLevelWithOptions(Options, true);
}

FString UExoUISubsystem::GetLanHostAddress() const
{
	const UWorld* World = GetWorld();
	int32 Port = World ? World->URL.Port : 0;
	if (Port <= 0)
	{
		Port = 7777; // UE default listen port (ServerTravel "?listen" without an explicit port)
	}
	return FString::Printf(TEXT("%s:%d"), *DetectLanIPv4(), Port);
}

void UExoUISubsystem::AnnounceHostInfoIfPending()
{
	if (!GExoHostInfoPending)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() != NM_ListenServer)
	{
		// Travel did not end up as a listen host (failed / dedicated / client): drop the notice.
		GExoHostInfoPending = false;
		return;
	}
	GExoHostInfoPending = false;
	const FString Address = GetLanHostAddress();
	const FString Notice = FString::Printf(TEXT("%s %s (Radmin VPN / LAN)"),
		*ExoLoc::Tr(TEXT("Мир открыт для сети · адрес для подключения:"), TEXT("World is open to LAN · friends connect to:")), *Address);
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: HostInfo: %s"), *Notice);
	if (AExoPlayerController* PC = GetExoPC())
	{
		PC->ShowToast(Notice, 6.0f);
		if (UExoChatComponent* Chat = PC->GetChat())
		{
			Chat->AddLocalNotice(Notice);
		}
	}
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
		SyncOneWidget(ControlPanelWidget, false, ZOrderControlPanel, RT.bControlAdded);
		SyncOneWidget(BasePanelWidget, false, ZOrderBasePanel, RT.bBaseAdded);
		SyncOneWidget(SpawnSelectWidget, false, ZOrderSpawnSelect, RT.bSpawnAdded);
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

FIntPoint UExoUISubsystem::GetDesktopResolution() const
{
	if (GEngine)
	{
		if (UGameUserSettings* GUS = GEngine->GetGameUserSettings())
		{
			const FIntPoint Desk = GUS->GetDesktopResolution();
			if (Desk.X >= 640 && Desk.Y >= 360)
			{
				return Desk;
			}
			const FIntPoint Res = GUS->GetScreenResolution();
			if (Res.X >= 640 && Res.Y >= 360)
			{
				return Res;
			}
		}
	}
	return FIntPoint(1920, 1080);
}

ExoGraphics::FValues UExoUISubsystem::GetStoredGraphicsValues() const
{
	const int32 PresetIdx = FMath::Clamp(static_cast<int32>(GetQualityPreset()), 0, 3);
	const ExoGraphics::FValues D = ExoGraphics::DefaultsForPreset(PresetIdx, false);
	ExoGraphics::FValues V;
	V.ViewDistance = ExoGraphics::ClampViewDistance(GetSettingFloat(TEXT("ViewDistance"), D.ViewDistance));
	V.ShadowLevel = ExoGraphics::ClampShadowLevel(GetSettingInt(TEXT("ShadowQuality"), D.ShadowLevel));
	V.AntiAliasing = ExoGraphics::ClampAntiAliasing(GetSettingInt(TEXT("AntiAliasing"), D.AntiAliasing));
	V.LumenGI = GetSettingInt(TEXT("LumenGI"), D.LumenGI) ? 1 : 0;
	V.Reflections = GetSettingInt(TEXT("Reflections"), D.Reflections) ? 1 : 0;
	V.Bloom = GetSettingInt(TEXT("Bloom"), D.Bloom) ? 1 : 0;
	V.MotionBlur = GetSettingInt(TEXT("MotionBlur"), D.MotionBlur) ? 1 : 0;
	V.LensFlare = GetSettingInt(TEXT("LensFlare"), D.LensFlare) ? 1 : 0;
	V.Clouds = ExoGraphics::ClampClouds(GetSettingInt(TEXT("Clouds"), D.Clouds));
	V.MountainFog = GetSettingInt(TEXT("MountainFog"), D.MountainFog) ? 1 : 0;
	V.SkyBodies = GetSettingInt(TEXT("SkyBodies"), D.SkyBodies) ? 1 : 0;
	V.WaterQuality = ExoGraphics::ClampWaterQuality(GetSettingInt(TEXT("WaterQuality"), D.WaterQuality));
	V.WaterMist = GetSettingInt(TEXT("WaterMist"), D.WaterMist) ? 1 : 0;
	V.FarTerrain = GetSettingInt(TEXT("FarTerrain"), D.FarTerrain) ? 1 : 0;
	V.FarTerrainDistance = ExoGraphics::ClampFarTerrainMeters(GetSettingFloat(TEXT("FarTerrainDistance"), D.FarTerrainDistance));
	V.GrassDensity = ExoGraphics::ClampGrassDensity(GetSettingFloat(TEXT("GrassDensity"), D.GrassDensity));
	V.Animations = GetSettingInt(TEXT("Animations"), D.Animations) ? 1 : 0;
	V.ScreenPercentage = FMath::RoundToInt(ExoGraphics::ClampScreenPercentage(static_cast<float>(GetSettingInt(TEXT("ScreenPercentage"), D.ScreenPercentage))));
	V.MaxFPS = ExoGraphics::ClampMaxFPS(GetSettingInt(TEXT("MaxFPS"), D.MaxFPS));
	V.VSync = GetSettingInt(TEXT("VSync"), D.VSync) ? 1 : 0;
	return V;
}

void UExoUISubsystem::LoadUserSettings()
{
	if (!GConfig)
	{
		return;
	}
	bool bWroteDefaults = false;
	auto HasKey = [&](const TCHAR* Key)
	{
		int32 I = 0;
		float F = 0.0f;
		return GConfig->GetInt(GSettingsSection, Key, I, GGameUserSettingsIni) || GConfig->GetFloat(GSettingsSection, Key, F, GGameUserSettingsIni);
	};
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

	// Stage 5.6 migration from the pre-5.6 layout (SettingsVersion < 2):
	//  * old ShadowQuality 0..2 (0 = cheap VSM bias, 1 = 0.5, 2 = high) -> new 1..3 (0 is now "Off").
	//  * old binary AA (0 = TSR, 1 = TAA) -> AntiAliasing mode 0 Off / 1 FXAA / 2 TAA / 3 TSR.
	const int32 SettingsVersion = GetSettingInt(TEXT("SettingsVersion"), 1);
	if (SettingsVersion < 2)
	{
		if (!HasKey(TEXT("AntiAliasing")) && HasKey(TEXT("AA")))
		{
			const int32 LegacyAA = GetSettingInt(TEXT("AA"), 0);
			GConfig->SetInt(GSettingsSection, TEXT("AntiAliasing"), ExoGraphics::ModeFromLegacyAA(LegacyAA), GGameUserSettingsIni);
		}
		int32 OldShadow = 0;
		if (GConfig->GetInt(GSettingsSection, TEXT("ShadowQuality"), OldShadow, GGameUserSettingsIni) && OldShadow >= 0 && OldShadow <= 2)
		{
			// Only shift values that came from the old 3-step scale; a fresh key is written below from the preset.
			GConfig->SetInt(GSettingsSection, TEXT("ShadowQuality"), OldShadow + 1, GGameUserSettingsIni);
		}
		GConfig->SetInt(GSettingsSection, TEXT("SettingsVersion"), 2, GGameUserSettingsIni);
		bWroteDefaults = true;
	}

	// Stage 5.7: capture the stored preset bookkeeping BEFORE the Ensure* block writes first-run defaults.
	const int32 StoredQualityPreset = GetSettingInt(TEXT("QualityPreset"), -1);
	const bool bHadAppliedGraphicsPreset = HasKey(TEXT("GraphicsPresetApplied"));
	const int32 StoredAppliedGraphicsPreset = bHadAppliedGraphicsPreset ? GetSettingInt(TEXT("GraphicsPresetApplied"), INDEX_NONE) : INDEX_NONE;
	const int32 StoredMinPreset = GetSettingInt(TEXT("MinPreset"), 0);

	// First run defaults (Stage 5.6): borderless fullscreen at the desktop resolution. Saved keys always win.
	const FIntPoint Desk = GetDesktopResolution();
	int32 ResX = Desk.X;
	int32 ResY = Desk.Y;
	int32 WindowMode = 1; // borderless fullscreen

	// Stage 5.7: active preset at load = Exo.Quality cvar (0..3) if set, else UExoWorldSettings::Quality
	// (URL ?Quality= / -Quality= are already written to the CDO by AExoGameMode::InitGame before world begin play).
	int32 PresetIdx = FMath::Clamp(static_cast<int32>(UExoWorldSettings::Get()->Quality), 0, 3);
	if (const IConsoleVariable* QualityCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.Quality")))
	{
		const int32 Q = QualityCVar->GetInt();
		if (Q >= 0 && Q <= 3)
		{
			PresetIdx = Q;
		}
	}
	const ExoGraphics::FValues D = ExoGraphics::DefaultsForPreset(PresetIdx, false);
	EnsureFloat(TEXT("FOV"), 92.0f);
	EnsureFloat(TEXT("ViewDistance"), D.ViewDistance);
	EnsureInt(TEXT("ShadowQuality"), D.ShadowLevel);
	EnsureInt(TEXT("AntiAliasing"), D.AntiAliasing);
	EnsureInt(TEXT("AA"), ExoGraphics::LegacyAAForMode(GetSettingInt(TEXT("AntiAliasing"), D.AntiAliasing)));
	EnsureFloat(TEXT("Volume"), 80.0f);
	// Stage 5.1: mouse look sensitivity (Settings → Controls slider, 0.2..3.0, default 1.0). The character reads it
	// straight from [ExoWorld.Settings] MouseSensitivity, so it only needs to exist here (and be persisted on Apply).
	EnsureFloat(TEXT("MouseSensitivity"), 1.0f);
	EnsureInt(TEXT("ResX"), ResX);
	EnsureInt(TEXT("ResY"), ResY);
	EnsureInt(TEXT("WindowMode"), WindowMode);
	EnsureInt(TEXT("QualityPreset"), PresetIdx);
	// Stage 5.6 expanded graphics keys.
	EnsureInt(TEXT("VSync"), D.VSync);
	EnsureInt(TEXT("MaxFPS"), D.MaxFPS);
	EnsureInt(TEXT("ScreenPercentage"), D.ScreenPercentage);
	EnsureInt(TEXT("LumenGI"), D.LumenGI);
	EnsureInt(TEXT("Reflections"), D.Reflections);
	EnsureInt(TEXT("Bloom"), D.Bloom);
	EnsureInt(TEXT("MotionBlur"), D.MotionBlur);
	EnsureInt(TEXT("LensFlare"), D.LensFlare);
	EnsureInt(TEXT("Clouds"), D.Clouds);
	EnsureInt(TEXT("MountainFog"), D.MountainFog);
	EnsureInt(TEXT("SkyBodies"), D.SkyBodies);
	EnsureInt(TEXT("WaterQuality"), D.WaterQuality);
	EnsureInt(TEXT("WaterMist"), D.WaterMist);
	EnsureInt(TEXT("FarTerrain"), D.FarTerrain);
	EnsureFloat(TEXT("FarTerrainDistance"), D.FarTerrainDistance);
	EnsureFloat(TEXT("GrassDensity"), D.GrassDensity);
	EnsureInt(TEXT("Animations"), D.Animations);
	EnsureInt(TEXT("MinPreset"), 0);

	// Stage 5.7: reconcile the stored per-key graphics keys with the active preset.
	//  * preset key / GraphicsPresetApplied disagree with the active preset (changed via URL ?Quality=, -Quality=,
	//    Exo.Quality cvar, ini default, or the previous session ended on another preset): overwrite the individual
	//    keys with ExoGraphics::DefaultsForPreset() so a stale High-ish [ExoWorld.Settings] block can no longer
	//    override the Medium preset table (0.6 / TAA / shadow bias 2.0 / clouds Medium profile).
	//  * legacy save without GraphicsPresetApplied and the same preset: keep the user's individual keys (migration
	//    compromise for 0.10.2 players), just stamp them with the active preset. The next explicit preset change
	//    (Settings «Качество» preset chip + Apply, ExoQuality command / Exo.Quality change) re-seeds the defaults.
	//  * first run / steady state: keys are kept (Ensure* already wrote first-run defaults); only bookkeeping is aligned.
	const bool bReseed = ExoGraphics::ShouldReseedGraphicsKeys(false, StoredQualityPreset, StoredAppliedGraphicsPreset, StoredMinPreset, PresetIdx);
	if (bReseed)
	{
		ExoGraphicsStore::WriteNormalizedValues(ExoGraphics::DefaultsForPreset(PresetIdx, false), PresetIdx, false);
		bWroteDefaults = true;
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: stored graphics keys re-seeded from preset %s (%d) (stored QualityPreset=%d, GraphicsPresetApplied=%d, MinPreset=%d)."),
			UExoQualitySubsystem::PresetName(static_cast<EExoQualityPreset>(PresetIdx)), PresetIdx, StoredQualityPreset, StoredAppliedGraphicsPreset, StoredMinPreset);
	}
	else
	{
		// Never touches the individual graphics keys: only aligns QualityPreset / MinPreset / GraphicsPresetApplied /
		// GraphicsTableVersion so the next preset change is detected reliably.
		const bool bKeepMinimum = StoredMinPreset != 0 && StoredQualityPreset == PresetIdx;
		SetSettingInt(TEXT("QualityPreset"), PresetIdx);
		SetSettingInt(TEXT("MinPreset"), bKeepMinimum ? 1 : 0);
		SetSettingInt(TEXT("GraphicsPresetApplied"), ExoGraphics::EncodeAppliedGraphicsPreset(PresetIdx, bKeepMinimum));
		SetSettingInt(TEXT("GraphicsTableVersion"), ExoGraphics::GraphicsTableVersion());
		bWroteDefaults = true;
	}

	if (bWroteDefaults)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}

	// Apply the persisted display settings right away: the first-run default is borderless fullscreen at the desktop
	// resolution and saved user choices (window mode + resolution + VSync + all graphics keys) are restored on every
	// launch. ApplyDisplaySettings also calls ApplyGraphicsSettings.
	// Dev/QA override: an explicit -windowed on the command line (e.g. Scripts/run_game.ps1) keeps the windowed mode
	// and only the graphics keys are restored.
	const ExoGraphics::FValues V = GetStoredGraphicsValues();
	const float FOV = FMath::Clamp(GetSettingFloat(TEXT("FOV"), 92.0f), 60.0f, 120.0f);
	if (FParse::Param(FCommandLine::Get(), TEXT("windowed")) || FParse::Param(FCommandLine::Get(), TEXT("WinWindowed")))
	{
		ApplyGraphicsSettings();
	}
	else
	{
		ApplyDisplaySettings(GetSettingInt(TEXT("ResX"), ResX), GetSettingInt(TEXT("ResY"), ResY), GetSettingInt(TEXT("WindowMode"), 1),
			V.ViewDistance, V.ShadowLevel, FOV);
	}
	bGraphicsSettingsPending = true; // re-apply on the first tick after world begin play (preset cvars land later)
}

void UExoUISubsystem::SaveUserSettings()
{
	if (!GConfig)
	{
		return;
	}
	// Keep the persisted quality preset aligned with what is applied right now.
	const int32 PresetIdx = FMath::Clamp(static_cast<int32>(GetQualityPreset()), 0, 3);
	// Stage 5.1: keep the mouse sensitivity inside the Controls slider range (0.2..3.0) whenever settings are saved.
	GConfig->SetFloat(GSettingsSection, TEXT("MouseSensitivity"), FMath::Clamp(GetSettingFloat(TEXT("MouseSensitivity"), 1.0f), 0.2f, 3.0f), GGameUserSettingsIni);

	// Stage 5.6 + 5.7: normalise + persist every expanded graphics key (incl. the legacy binary AA key, the
	// «Минимум» flag, QualityPreset and GraphicsPresetApplied = current preset + minimum flag). Explicit user edits
	// from the Settings page ("Применить") therefore win and are recorded as belonging to the active preset.
	const bool bMinimumPreset = GetSettingInt(TEXT("MinPreset"), 0) != 0;
	ExoGraphicsStore::WriteNormalizedValues(GetStoredGraphicsValues(), PresetIdx, bMinimumPreset);
	GConfig->SetFloat(GSettingsSection, TEXT("FOV"), FMath::Clamp(GetSettingFloat(TEXT("FOV"), 92.0f), 60.0f, 120.0f), GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);

	// Master volume; renderer cvars are applied by ApplyGraphicsSettings().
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
	// Stage 5.7: re-align every stored graphics key with the newly chosen preset's defaults through the single
	// writer (also stamps QualityPreset / MinPreset=0 / GraphicsPresetApplied / GraphicsTableVersion). The Settings
	// page draft (preset defaults + per-key user edits) overwrites these keys right after in SExoMainMenu::ApplyDraft()
	// and SaveUserSettings() persists them, so explicit per-key edits still win and stay attached to this preset.
	ExoGraphicsStore::WriteNormalizedValues(ExoGraphics::DefaultsForPreset(static_cast<int32>(Clamped), false), static_cast<int32>(Clamped), false);
	if (GConfig)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::OnQualityPresetChanged(EExoQualityPreset NewPreset, bool bExplicitPresetApply)
{
	const int32 Idx = FMath::Clamp(static_cast<int32>(NewPreset), 0, 3);
	const int32 StoredPreset = GetSettingInt(TEXT("QualityPreset"), -1);
	// GetSettingInt returns INDEX_NONE when GraphicsPresetApplied is absent (legacy save): no recorded applied preset.
	const int32 Applied = GetSettingInt(TEXT("GraphicsPresetApplied"), INDEX_NONE);
	const int32 StoredMin = GetSettingInt(TEXT("MinPreset"), 0);
	if (ExoGraphics::ShouldReseedGraphicsKeys(bExplicitPresetApply, StoredPreset, Applied, StoredMin, Idx))
	{
		ExoGraphicsStore::WriteNormalizedValues(ExoGraphics::DefaultsForPreset(Idx, false), Idx, false);
		if (GConfig)
		{
			GConfig->Flush(false, GGameUserSettingsIni);
		}
		// Apply immediately (overrides any earlier one-shot pending apply) so the renderer matches the re-seeded keys.
		bGraphicsSettingsPending = false;
		ApplyGraphicsSettings();
		const ExoGraphics::FValues V = GetStoredGraphicsValues();
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: graphics keys re-seeded from preset %s (%d) [%s] -> viewDist=%.2f shadowLevel=%d aaMode=%d clouds=%d mountainFog=%d waterQ=%d waterMist=%d."),
			UExoQualitySubsystem::PresetName(static_cast<EExoQualityPreset>(Idx)), Idx, bExplicitPresetApply ? TEXT("explicit-preset") : TEXT("preset-changed"),
			V.ViewDistance, V.ShadowLevel, V.AntiAliasing, V.Clouds, V.MountainFog, V.WaterQuality, V.WaterMist);
	}
	else
	{
		// Keep the user's individual keys; only keep the bookkeeping keys aligned (cheap, no cvar writes needed).
		const bool bKeepMinimum = ExoGraphics::IsAppliedGraphicsPresetMinimum(Applied) && StoredPreset == Idx && StoredMin != 0;
		if (StoredPreset != Idx || Applied < 0 || GetSettingInt(TEXT("GraphicsTableVersion"), -1) != ExoGraphics::GraphicsTableVersion())
		{
			SetSettingInt(TEXT("QualityPreset"), Idx);
			SetSettingInt(TEXT("MinPreset"), bKeepMinimum ? 1 : 0);
			SetSettingInt(TEXT("GraphicsPresetApplied"), ExoGraphics::EncodeAppliedGraphicsPreset(Idx, bKeepMinimum));
			SetSettingInt(TEXT("GraphicsTableVersion"), ExoGraphics::GraphicsTableVersion());
			if (GConfig)
			{
				GConfig->Flush(false, GGameUserSettingsIni);
			}
		}
	}
}

void UExoUISubsystem::ApplyDisplaySettings(int32 ResX, int32 ResY, int32 WindowMode, float ViewDistanceScale, int32 ShadowLevel, float FieldOfView)
{
	const int32 ClampedX = FMath::Clamp(ResX, 640, 7680);
	const int32 ClampedY = FMath::Clamp(ResY, 360, 4320);
	const int32 ClampedWM = FMath::Clamp(WindowMode, 0, 2);
	const float ClampedVD = ExoGraphics::ClampViewDistance(ViewDistanceScale);
	const int32 ClampedShadow = ExoGraphics::ClampShadowLevel(ShadowLevel);
	const float ClampedFOV = FMath::Clamp(FieldOfView, 60.0f, 120.0f);

	SetSettingInt(TEXT("ResX"), ClampedX);
	SetSettingInt(TEXT("ResY"), ClampedY);
	SetSettingInt(TEXT("WindowMode"), ClampedWM);
	SetSettingFloat(TEXT("ViewDistance"), ClampedVD);
	SetSettingInt(TEXT("ShadowQuality"), ClampedShadow);
	SetSettingFloat(TEXT("FOV"), ClampedFOV);

	// Resolution + window mode + VSync through the engine user settings. Works in standalone / listen host / client;
	// dedicated servers never create the UI subsystem (no player controller / viewport there), and editor PIE
	// sessions (GIsEditor) keep the editor window untouched.
	if (GEngine && !IsRunningDedicatedServer() && !GIsEditor)
	{
		if (UGameUserSettings* GUS = GEngine->GetGameUserSettings())
		{
			GUS->SetScreenResolution(FIntPoint(ClampedX, ClampedY));
			const EWindowMode::Type Mode = ClampedWM == 0 ? EWindowMode::Windowed : (ClampedWM == 1 ? EWindowMode::WindowedFullscreen : EWindowMode::Fullscreen);
			GUS->SetFullscreenMode(Mode);
			GUS->SetVSyncEnabled(GetSettingInt(TEXT("VSync"), 0) != 0);
			GUS->ApplyResolutionSettings(false);
			GUS->ApplyNonResolutionSettings();
			GUS->SaveSettings();
		}
	}
	UE_LOG(LogExoWorld, Log, TEXT("ExoUI: display settings applied: %dx%d windowMode=%d (%s) vsync=%d."),
		ClampedX, ClampedY, ClampedWM,
		ClampedWM == 0 ? TEXT("windowed") : (ClampedWM == 1 ? TEXT("borderless fullscreen") : TEXT("exclusive fullscreen")),
		GetSettingInt(TEXT("VSync"), 0));

	// All renderer cvars (view distance, shadows, AA, GI, sky, water, far terrain, veg, wind, FPS cap, VSync) + FOV.
	ApplyGraphicsSettings();
	if (GConfig)
	{
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}

void UExoUISubsystem::ApplyGraphicsSettings()
{
	UWorld* World = GetWorld();
	const ExoGraphics::FValues V = GetStoredGraphicsValues();
	// Preset index for the few cvars whose "on" value scales with the quality preset (bloom).
	const int32 PresetIdx = FMath::Clamp(static_cast<int32>(GetQualityPreset()), 0, 3);

	// Cheapest possible cvar write: works at Initialize() time too (no world / player controller needed), console
	// priority so it wins over scalability groups and the quality preset tables.
	auto SetCVar = [](const TCHAR* Name, const FString& Value)
	{
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			CVar->Set(*Value, ECVF_SetByConsole);
		}
	};

	// ---- view distance (0.20..1.50)
	SetCVar(TEXT("r.ViewDistanceScale"), FString::Printf(TEXT("%.2f"), ExoGraphics::ClampViewDistance(V.ViewDistance)));

	// ---- shadows: Off / Low / Medium / High. Off disables VSM + classic dynamic shadows + contact shadows.
	const int32 ShadowLevel = ExoGraphics::ClampShadowLevel(V.ShadowLevel);
	const bool bShadows = ShadowLevel > ExoGraphics::ShadowOff;
	SetCVar(TEXT("r.Shadow.Virtual.Enable"), bShadows ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("r.ShadowQuality"), FString::FromInt(ExoGraphics::ShadowCVarQualityForLevel(ShadowLevel)));
	SetCVar(TEXT("r.DistanceFieldShadowing"), FString::FromInt(ExoGraphics::ShadowDistanceFieldForLevel(ShadowLevel)));
	SetCVar(TEXT("r.ContactShadows"), FString::FromInt(ExoGraphics::ShadowContactForLevel(ShadowLevel)));
	SetCVar(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), ExoGraphics::ShadowBiasForPresetLevel(ShadowLevel, PresetIdx));
	SetCVar(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving"), ExoGraphics::ShadowBiasForPresetLevel(ShadowLevel, PresetIdx));

	// ---- anti-aliasing: Off / FXAA / TAA / TSR -> r.AntiAliasingMethod 0/1/2/4
	SetCVar(TEXT("r.AntiAliasingMethod"), FString::FromInt(ExoGraphics::AAMethodForMode(V.AntiAliasing)));

	// ---- global illumination (Lumen) + reflections
	SetCVar(TEXT("r.DynamicGlobalIlluminationMethod"), V.LumenGI ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("r.Lumen.DiffuseIndirect.Allow"), V.LumenGI ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("r.Lumen.Reflections.Allow"), V.Reflections ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("r.ReflectionMethod"), V.Reflections ? TEXT("1") : TEXT("2")); // 1 = Lumen, 2 = Screen Space (falls back when Lumen reflections are off)
	SetCVar(TEXT("r.SSR.Quality"), V.Reflections ? TEXT("3") : TEXT("2"));

	// ---- post-processing toggles
	SetCVar(TEXT("r.BloomQuality"), V.Bloom ? FString::FromInt(ExoGraphics::BloomQualityForPreset(PresetIdx)) : TEXT("0"));
	SetCVar(TEXT("r.MotionBlurQuality"), V.MotionBlur ? TEXT("2") : TEXT("0"));
	SetCVar(TEXT("r.LensFlareQuality"), V.LensFlare ? TEXT("2") : TEXT("0"));

	// ---- sky: clouds Off / Lite / Full, mountain fog, stars + moon
	SetCVar(TEXT("Exo.Sky.Clouds"), V.Clouds <= 0 ? TEXT("0") : (V.Clouds == 1 ? TEXT("1") : TEXT("2")));
	SetCVar(TEXT("Exo.Sky.MountainFog"), V.MountainFog ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("Exo.Sky.Stars"), V.SkyBodies ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("Exo.Sky.Moon"), V.SkyBodies ? TEXT("1") : TEXT("0"));

	// ---- water quality (0..3; the water renderer polls Exo.Water.Quality every frame) + water mist
	SetCVar(TEXT("Exo.Water.Quality"), FString::FromInt(ExoGraphics::ClampWaterQuality(V.WaterQuality)));
	SetCVar(TEXT("Exo.Water.Mist"), V.WaterMist ? TEXT("1") : TEXT("0"));

	// ---- far terrain layer + distance (meters -> cm)
	SetCVar(TEXT("Exo.FarTerrain"), V.FarTerrain ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("Exo.FarTerrain.Distance"), FString::Printf(TEXT("%.0f"), ExoGraphics::ClampFarTerrainMeters(V.FarTerrainDistance) * 100.0f));

	// ---- screen percentage (50..100)
	const int32 ScreenPct = FMath::RoundToInt(ExoGraphics::ClampScreenPercentage(static_cast<float>(V.ScreenPercentage)));
	SetCVar(TEXT("r.ScreenPercentage"), FString::FromInt(ScreenPct));
	SetCVar(TEXT("r.ScreenPercentage.Default"), FString::FromInt(ScreenPct));

	// ---- grass & shrubs density (0 = fully off). Trees are gameplay resources: their density scale stays 1.
	// Only after world begin play (Initialize() runs while the subsystem collection is still being built; the
	// pending one-shot re-apply in Tick covers the startup case).
	if (World && World->HasBegunPlay())
	{
		if (UVegetationSubsystem* Veg = World->GetSubsystem<UVegetationSubsystem>())
		{
			const float Grass = ExoGraphics::ClampGrassDensity(V.GrassDensity);
			Veg->SetDensityScales(1.0f, Grass, Grass);
		}
	}

	// ---- animations: vegetation/tree/rock spawn-in growth + wind sway and player push
	SetCVar(TEXT("Exo.Veg.SpawnAnim"), V.Animations ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("Exo.Tree.SpawnAnim"), V.Animations ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("Exo.Rock.SpawnAnim"), V.Animations ? TEXT("1") : TEXT("0"));
	SetCVar(TEXT("Exo.Wind.Enable"), V.Animations ? TEXT("1") : TEXT("0"));

	// ---- FPS cap + VSync
	const int32 MaxFPS = ExoGraphics::ClampMaxFPS(V.MaxFPS);
	SetCVar(TEXT("t.MaxFPS"), FString::FromInt(MaxFPS));
	if (GEngine)
	{
		GEngine->SetMaxFPS(static_cast<float>(MaxFPS));
	}
	SetCVar(TEXT("r.VSync"), V.VSync ? TEXT("1") : TEXT("0"));

	// ---- camera FOV (main menu / pre-pawn: applied on StartGameplay and on the next Apply)
	const float FOV = FMath::Clamp(GetSettingFloat(TEXT("FOV"), 92.0f), 60.0f, 120.0f);
	AExoPlayerController* PC = GetExoPC();
	if (PC)
	{
		if (AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn()))
		{
			if (UCameraComponent* CamComp = Char->GetCamera())
			{
				CamComp->SetFieldOfView(FOV);
			}
		}
	}
}

void UExoUISubsystem::LogGraphicsSettingsReport(const TCHAR* Reason) const
{
	auto Cvar = [](const TCHAR* Name) -> FString
	{
		if (const IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			return CV->GetString();
		}
		return TEXT("<unset>");
	};
	const ExoGraphics::FValues V = GetStoredGraphicsValues();
	const int32 PresetIdx = FMath::Clamp(static_cast<int32>(GetQualityPreset()), 0, 3);
	const float EngineMaxFps = GEngine ? GEngine->GetMaxFPS() : -1.0f;
	UE_LOG(LogExoWorld, Log, TEXT("ExoGraphicsReport[%s]: preset=%s(%d) minPreset=%d appliedPreset=%d tableVer=%d (stored QualityPreset=%d GraphicsPresetApplied=%d) | display: ResX=%d ResY=%d WindowMode=%d Vsync=%d MaxFPS=%d | viewDist=%.2f shadowLevel=%d aaMode=%d lumenGI=%d reflections=%d bloom=%d motionBlur=%d lensFlare=%d clouds=%d mountainFog=%d skyBodies=%d waterQ=%d waterMist=%d farTerrain=%d farDist=%.0fm grassDensity=%.2f anim=%d screenPct=%d"),
		Reason ? Reason : TEXT("?"), UExoQualitySubsystem::PresetName(static_cast<EExoQualityPreset>(PresetIdx)), PresetIdx,
		GetSettingInt(TEXT("MinPreset"), 0),
		GetSettingInt(TEXT("GraphicsPresetApplied"), INDEX_NONE), GetSettingInt(TEXT("GraphicsTableVersion"), -1),
		GetSettingInt(TEXT("QualityPreset"), -1), GetSettingInt(TEXT("GraphicsPresetApplied"), INDEX_NONE),
		GetSettingInt(TEXT("ResX"), 1920), GetSettingInt(TEXT("ResY"), 1080), GetSettingInt(TEXT("WindowMode"), 1),
		V.VSync, V.MaxFPS, V.ViewDistance, V.ShadowLevel, V.AntiAliasing, V.LumenGI, V.Reflections, V.Bloom, V.MotionBlur,
		V.LensFlare, V.Clouds, V.MountainFog, V.SkyBodies, V.WaterQuality, V.WaterMist, V.FarTerrain, V.FarTerrainDistance,
		V.GrassDensity, V.Animations, V.ScreenPercentage);
	UE_LOG(LogExoWorld, Log, TEXT("ExoGraphicsReport[%s]: cvars: r.ViewDistanceScale=%s r.ShadowQuality=%s r.Shadow.Virtual.Enable=%s r.DistanceFieldShadowing=%s r.ContactShadows=%s r.Shadow.Virtual.ResolutionLodBiasDirectional=%s r.AntiAliasingMethod=%s r.DynamicGlobalIlluminationMethod=%s r.Lumen.DiffuseIndirect.Allow=%s r.Lumen.Reflections.Allow=%s r.ReflectionMethod=%s r.BloomQuality=%s r.MotionBlurQuality=%s r.LensFlareQuality=%s r.ScreenPercentage=%s"),
		Reason ? Reason : TEXT("?"),
		*Cvar(TEXT("r.ViewDistanceScale")), *Cvar(TEXT("r.ShadowQuality")), *Cvar(TEXT("r.Shadow.Virtual.Enable")),
		*Cvar(TEXT("r.DistanceFieldShadowing")), *Cvar(TEXT("r.ContactShadows")),
		*Cvar(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional")), *Cvar(TEXT("r.AntiAliasingMethod")),
		*Cvar(TEXT("r.DynamicGlobalIlluminationMethod")), *Cvar(TEXT("r.Lumen.DiffuseIndirect.Allow")),
		*Cvar(TEXT("r.Lumen.Reflections.Allow")), *Cvar(TEXT("r.ReflectionMethod")), *Cvar(TEXT("r.BloomQuality")),
		*Cvar(TEXT("r.MotionBlurQuality")), *Cvar(TEXT("r.LensFlareQuality")), *Cvar(TEXT("r.ScreenPercentage")));
	UE_LOG(LogExoWorld, Log, TEXT("ExoGraphicsReport[%s]: cvars: Exo.Sky.Clouds=%s Exo.Sky.MountainFog=%s Exo.Sky.Stars=%s Exo.Sky.Moon=%s Exo.Water.Quality=%s Exo.Water.Mist=%s Exo.FarTerrain=%s Exo.FarTerrain.Distance=%s Exo.Veg.SpawnAnim=%s Exo.Tree.SpawnAnim=%s Exo.Rock.SpawnAnim=%s Exo.Wind.Enable=%s t.MaxFPS=%s r.VSync=%s engineMaxFps=%.0f"),
		Reason ? Reason : TEXT("?"),
		*Cvar(TEXT("Exo.Sky.Clouds")), *Cvar(TEXT("Exo.Sky.MountainFog")), *Cvar(TEXT("Exo.Sky.Stars")), *Cvar(TEXT("Exo.Sky.Moon")),
		*Cvar(TEXT("Exo.Water.Quality")), *Cvar(TEXT("Exo.Water.Mist")), *Cvar(TEXT("Exo.FarTerrain")), *Cvar(TEXT("Exo.FarTerrain.Distance")),
		*Cvar(TEXT("Exo.Veg.SpawnAnim")), *Cvar(TEXT("Exo.Tree.SpawnAnim")), *Cvar(TEXT("Exo.Rock.SpawnAnim")), *Cvar(TEXT("Exo.Wind.Enable")),
		*Cvar(TEXT("t.MaxFPS")), *Cvar(TEXT("r.VSync")), EngineMaxFps);
}

static void HandleExoGraphicsReportCommand(const TArray<FString>& Args, UWorld* World)
{
	UWorld* TargetWorld = World;
	if (!TargetWorld && GEngine)
	{
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if (Ctx.World() && Ctx.World()->IsGameWorld())
			{
				TargetWorld = Ctx.World();
				break;
			}
		}
	}
	UExoUISubsystem* UI = TargetWorld ? TargetWorld->GetSubsystem<UExoUISubsystem>() : nullptr;
	if (UI)
	{
		UI->LogGraphicsSettingsReport(TEXT("ExoGraphicsReport"));
	}
	else
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoGraphicsReport: no UExoUISubsystem in the current world."));
	}
}

static FAutoConsoleCommandWithWorldAndArgs GExoGraphicsReportCmd(
	TEXT("ExoGraphicsReport"),
	TEXT("Stage 5.6: log the persisted graphics settings ([ExoWorld.Settings]) and the effective renderer cvar values."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoGraphicsReportCommand));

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

	const bool bSpawn = (State == EExoUIState::Gameplay) && bSpawnSelectOpen;
	const bool bBase = (State == EExoUIState::Gameplay) && (bBasePanelOpen || bPilotPanelOpen) && !bSpawn;
	const bool bControl = (State == EExoUIState::Gameplay) && bControlPanelOpen && !bSpawn && !bBase;
	const bool bInventory = (State == EExoUIState::Gameplay) && bInventoryOpen && !bControl && !bBase && !bSpawn;
	const bool bChat = (State == EExoUIState::Gameplay) && bChatInputOpen && !bInventoryOpen && !bControl && !bBase && !bSpawn;
	const bool bMenu = (State == EExoUIState::MainMenu) || (State == EExoUIState::Paused);

	if (State == EExoUIState::Gameplay && !bInventory && !bChat && !bControl && !bBase && !bSpawn)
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
	else if (bSpawn)
	{
		// Death / spawn-select screen: cursor visible, widget focused (Esc is ignored by the widget), character locked.
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		if (SpawnSelectWidget.IsValid())
		{
			Mode.SetWidgetToFocus(SpawnSelectWidget);
		}
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = true;
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);
		if (SpawnSelectWidget.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocus(SpawnSelectWidget.ToSharedRef(), EFocusCause::SetDirectly);
		}
	}
	else if (bBase)
	{
		// Base control panel modal: cursor visible, widget focused for keyboard (Esc → OnEscape), character locked.
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		if (BasePanelWidget.IsValid())
		{
			Mode.SetWidgetToFocus(BasePanelWidget);
		}
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = true;
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);
		if (BasePanelWidget.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocus(BasePanelWidget.ToSharedRef(), EFocusCause::SetDirectly);
		}
	}
	else if (bControl)
	{
		// Structure control panel modal: cursor visible, widget focused for keyboard (Esc → OnEscape), character locked.
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Mode.SetHideCursorDuringCapture(false);
		if (ControlPanelWidget.IsValid())
		{
			Mode.SetWidgetToFocus(ControlPanelWidget);
		}
		PC->SetInputMode(Mode);
		PC->bShowMouseCursor = true;
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);
		if (ControlPanelWidget.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocus(ControlPanelWidget.ToSharedRef(), EFocusCause::SetDirectly);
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
	if (!ControlPanelWidget.IsValid())
	{
		ControlPanelWidget = ExoUI::CreateControlPanelWidget(this);
	}
	if (!BasePanelWidget.IsValid())
	{
		BasePanelWidget = ExoUI::CreateBasePanelWidget(this);
	}
	if (!SpawnSelectWidget.IsValid())
	{
		SpawnSelectWidget = ExoUI::CreateSpawnSelectWidget(this);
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

// ============================================================================ Stage 5.5 pickup feed (Agent PICKUPS)
namespace ExoPickupFeedPrivate
{
	/** Duplicates of the same item added within this window accumulate into one line. */
	constexpr double GMergeWindowSeconds = 1.2;
	/** A line stays fully visible this long after its last addition, then fades out. */
	constexpr double GHoldSeconds = 2.6;
	constexpr double GFadeSeconds = 0.35;
	constexpr int32 GMaxLines = 4;
}

void UExoUISubsystem::PrunePickupFeed()
{
	const double Now = FPlatformTime::Seconds();
	const double Lifetime = ExoPickupFeedPrivate::GHoldSeconds + ExoPickupFeedPrivate::GFadeSeconds;
	PickupFeed.RemoveAll([Now, Lifetime](const FExoPickupFeedEntry& E)
	{
		return (Now - E.LastAddedTime) > Lifetime;
	});
}

bool UExoUISubsystem::HasActivePickupFeed() const
{
	const double Now = FPlatformTime::Seconds();
	const double Lifetime = ExoPickupFeedPrivate::GHoldSeconds + ExoPickupFeedPrivate::GFadeSeconds;
	for (const FExoPickupFeedEntry& E : PickupFeed)
	{
		if ((Now - E.LastAddedTime) <= Lifetime)
		{
			return true;
		}
	}
	return false;
}

void UExoUISubsystem::PushPickupFeed(FName ItemId, int32 Count)
{
	if (ItemId.IsNone() || Count <= 0)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	PrunePickupFeed();
	for (FExoPickupFeedEntry& E : PickupFeed)
	{
		if (E.ItemId == ItemId && (Now - E.LastAddedTime) <= ExoPickupFeedPrivate::GMergeWindowSeconds)
		{
			E.Count += Count;
			E.LastAddedTime = Now;
			UE_LOG(LogExoWorld, Log, TEXT("Pickup feed: +%d %s (line total %d, lines=%d)"), Count, *ItemId.ToString(), E.Count, PickupFeed.Num());
			return;
		}
	}
	FExoPickupFeedEntry Entry;
	Entry.ItemId = ItemId;
	Entry.Count = Count;
	Entry.FirstAddedTime = Now;
	Entry.LastAddedTime = Now;
	PickupFeed.Add(Entry);
	while (PickupFeed.Num() > ExoPickupFeedPrivate::GMaxLines)
	{
		PickupFeed.RemoveAt(0);
	}
	UE_LOG(LogExoWorld, Log, TEXT("Pickup feed: +%d %s (new line, lines=%d)"), Count, *ItemId.ToString(), PickupFeed.Num());
}

void UExoUISubsystem::PushPickupFeedBatch(const TArray<FExoItemStack>& Items)
{
	for (const FExoItemStack& Entry : Items)
	{
		PushPickupFeed(Entry.ItemId, Entry.Count);
	}
}

// ============================================================================ QA deferred script (Stage 5: control panel / build HUD / inventory)
// Harmless QA-only hook: "-ExecCmds=`"Exo.UI.QAScript 'wait 2; panel -1; wait 2; block 8; mark refiner'`"".
// Steps run on the core ticker once Gameplay is active (so -ExecCmds at engine start can drive the UI):
//   wait <s> | panel <-2|-1|idx> | pstruct <id> | block <idx> | build <0|1> | buildblock <id> | buildrot <yawSteps> <pitchSteps> <rollSteps>
//   | tab <n> | invtab <n> | closeinv | close | lang <ru|en> | mark <text> (logs "ExoUI QA: MARK <text>")
//   | pause | resume | settings <cat> | sliderdrag <id>:<t> | settingsaction apply|reset | exec <cmd>  (Stage 5.1)
namespace ExoUIQAPrivate
{
	FString GExoUIQAScriptStr;
	TArray<FString> GExoUIQASteps;
	int32 GExoUIQAStepIdx = 0;
	double GExoUIQANextTime = 0.0;
	double GExoUIQAStartTime = 0.0;
	FTSTicker::FDelegateHandle GExoUIQATicker;

	UExoUISubsystem* ExoUIQA_FindUI()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			UWorld* World = Ctx.World();
			if (World && (Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE))
			{
				if (UExoUISubsystem* U = UExoUISubsystem::Get(World))
				{
					return U;
				}
			}
		}
		return nullptr;
	}

	void ExoUIQA_StopScript()
	{
		if (GExoUIQATicker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(GExoUIQATicker);
			GExoUIQATicker.Reset();
		}
	}

	bool ExoUIQA_ScriptTick(float DeltaTime)
	{
		const double TNow = FPlatformTime::Seconds();
		if (TNow - GExoUIQAStartTime > 300.0)
		{
			ExoUIQA_StopScript();
			return false;
		}
		UExoUISubsystem* U = ExoUIQA_FindUI();
		const EExoUIState QASt = U ? U->GetState() : EExoUIState::Boot;
		// Wait for the world / main menu to settle into gameplay; the pause menu (incl. Settings) is scriptable too.
		if (!U || (QASt != EExoUIState::Gameplay && QASt != EExoUIState::Paused))
		{
			return true;
		}
		if (TNow < GExoUIQANextTime)
		{
			return true;
		}
		if (GExoUIQAStepIdx >= GExoUIQASteps.Num())
		{
			ExoUIQA_StopScript();
			return false;
		}
		const FString Step = GExoUIQASteps[GExoUIQAStepIdx++];
		FString Cmd = Step;
		FString Args;
		Step.Split(TEXT(" "), &Cmd, &Args);
		Cmd = Cmd.ToLower();
		Args = Args.TrimStartAndEnd();
		AExoPlayerController* PC = U->GetExoPC();
		double Delay = 0.25;

		if (Cmd == TEXT("wait"))
		{
			Delay = FMath::Clamp(FCString::Atof(*Args), 0.0, 60.0);
		}
		else if (Cmd == TEXT("panel"))
		{
			GExoUIQAPanel = FCString::Atoi(*Args);
			Delay = 0.9;
		}
		else if (Cmd == TEXT("pstruct"))
		{
			GExoUIQAPanelStruct = FCString::Atoi(*Args);
			Delay = 0.3;
		}
		else if (Cmd == TEXT("block"))
		{
			GExoUIQAPanelBlock = FCString::Atoi(*Args);
			Delay = 0.6;
		}
		else if (Cmd == TEXT("build"))
		{
			GExoUIQABuild = FCString::Atoi(*Args);
			Delay = 1.0;
		}
		else if (Cmd == TEXT("buildblock"))
		{
			GExoUIQABuildBlock = Args;
			Delay = 0.2;
		}
		else if (Cmd == TEXT("buildrot"))
		{
			TArray<FString> Parts;
			Args.ParseIntoArray(Parts, TEXT(" "), true);
			if (UExoBuildComponent* Build = PC ? PC->GetBuildSystem() : nullptr)
			{
				const int32 YawSteps = Parts.Num() > 0 ? FCString::Atoi(*Parts[0]) : 0;
				const int32 PitchSteps = Parts.Num() > 1 ? FCString::Atoi(*Parts[1]) : 0;
				const int32 RollSteps = Parts.Num() > 2 ? FCString::Atoi(*Parts[2]) : 0;
				if (YawSteps != 0) { Build->RotateYaw(YawSteps); }
				if (PitchSteps != 0) { Build->RotatePitch(PitchSteps); }
				if (RollSteps != 0) { Build->RotateRoll(RollSteps); }
			}
			Delay = 0.5;
		}
		else if (Cmd == TEXT("tab"))
		{
			U->OpenInventory((EExoInventoryTab)FMath::Clamp(FCString::Atoi(*Args), 0, 2));
			Delay = 0.8;
		}
		else if (Cmd == TEXT("invtab"))
		{
			U->SetInventoryTab((EExoInventoryTab)FMath::Clamp(FCString::Atoi(*Args), 0, 2));
			Delay = 0.6;
		}
		else if (Cmd == TEXT("closeinv") || Cmd == TEXT("close"))
		{
			if (U->IsInventoryOpen()) { U->CloseInventory(); }
			if (U->IsControlPanelOpen()) { U->CloseControlPanel(); }
			if (U->IsBasePanelOpen()) { U->CloseBasePanel(); }
			if (U->IsPilotPanelOpen()) { U->ClosePilotPanel(); }
			Delay = 0.5;
		}
		// ---- Stage 5.4: pilot seat panel QA step ("pilotpanel [StructureId] [BlockIndex]")
		else if (Cmd == TEXT("pilotpanel"))
		{
			TArray<FString> Parts;
			Args.ParseIntoArray(Parts, TEXT(" "), true);
			const int32 Sid = Parts.Num() > 0 ? FCString::Atoi(*Parts[0]) : -1;
			const int32 Blk = Parts.Num() > 1 ? FCString::Atoi(*Parts[1]) : -1;
			QAOpenPilotPanel(U->GetWorld(), Sid, Blk);
			Delay = 0.9;
		}
		// ---- Stage 5.2: base control panel + spawn-select QA steps
		else if (Cmd == TEXT("basepanel"))
		{
			// "basepanel [StructureId] [BlockIndex]" — same path as the ExoBasePanel console command.
			TArray<FString> Parts;
			Args.ParseIntoArray(Parts, TEXT(" "), true);
			const int32 Sid = Parts.Num() > 0 ? FCString::Atoi(*Parts[0]) : -1;
			const int32 Blk = Parts.Num() > 1 ? FCString::Atoi(*Parts[1]) : -1;
			QAOpenBasePanel(U->GetWorld(), Sid, Blk);
			Delay = 0.9;
		}
		else if (Cmd == TEXT("basetab"))
		{
			U->SetBasePanelQATab(FCString::Atoi(*Args));
			Delay = 0.5;
		}
		else if (Cmd == TEXT("baseselect") || Cmd == TEXT("baseselectb"))
		{
			const int32 Blk = FCString::Atoi(*Args);
			const bool bAsB = (Cmd == TEXT("baseselectb"));
			const bool bOk = U->SelectBasePanelBlock(Blk, bAsB);
			if (bOk && !bAsB)
			{
				U->SetBasePanelTab(2); // selecting a storage block switches to the Inventories tab
			}
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: %s %d -> ok=%d selA=%d:%d selB=%d:%d."), *Cmd, Blk, bOk ? 1 : 0,
				U->GetBasePanelSelA(), U->GetBasePanelSelAInv(), U->GetBasePanelSelB(), U->GetBasePanelSelBInv());
			Delay = 0.5;
		}
		else if (Cmd == TEXT("spawnselect"))
		{
			// Drives the Exo.UI.QASpawnSelect cvar so the subsystem Tick applies / hides the fake-options preview.
			if (IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.UI.QASpawnSelect")))
			{
				CV->Set(FCString::Atoi(*Args) != 0 ? 1 : 0, ECVF_SetByCode);
			}
			Delay = 0.7;
		}
		else if (Cmd == TEXT("lang"))
		{
			ExoLoc::SetLanguage(Args.StartsWith(TEXT("en"), ESearchCase::IgnoreCase) ? EExoLanguage::English : EExoLanguage::Russian);
			Delay = 0.3;
		}
		// ---- Stage 5.1: Settings → Controls (mouse sensitivity) QA steps. They only set the Exo.UI.QASliderDrag /
		// Exo.UI.QASettingsAction cvars; SExoMainMenu applies them through the same code paths as real mouse input.
		else if (Cmd == TEXT("pause"))
		{
			if (U->GetState() == EExoUIState::Gameplay)
			{
				U->EnterPause();
			}
			Delay = 0.7;
		}
		else if (Cmd == TEXT("resume"))
		{
			if (U->GetState() == EExoUIState::Paused)
			{
				U->ResumeFromPause();
			}
			Delay = 0.6;
		}
		else if (Cmd == TEXT("settings"))
		{
			// Open Settings (from pause/main menu); optional category 0..4 (0 Graphics, 1 Sound, 2 Controls, 3 Network, 4 Interface).
			if (U->GetState() == EExoUIState::Paused || U->GetState() == EExoUIState::MainMenu)
			{
				if (U->GetMenuPage() != EExoMainMenuPage::Settings)
				{
					U->SetMainMenuPage(EExoMainMenuPage::Settings);
				}
			}
			if (!Args.IsEmpty())
			{
				// Go through the console variable: writing the backing static directly is not seen by GetInt().
				if (IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.UI.QASettingsCat")))
				{
					CV->Set(FMath::Clamp(FCString::Atoi(*Args), -1, 4), ECVF_SetByCode);
				}
			}
			Delay = 0.8;
		}
		else if (Cmd == TEXT("sliderdrag") || Cmd == TEXT("slider"))
		{
			// "<sliderId>:<0..1>" — e.g. "sliderdrag 3:0.64" drags the mouse sensitivity slider to 64% of its track.
			if (IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.UI.QASliderDrag")))
			{
				CV->Set(*Args, ECVF_SetByCode);
			}
			Delay = 0.5;
		}
		else if (Cmd == TEXT("settingsaction"))
		{
			// "apply" | "reset" — triggers the Settings page Apply / Reset handlers.
			if (IConsoleVariable* CV = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.UI.QASettingsAction")))
			{
				CV->Set(*Args, ECVF_SetByCode);
			}
			Delay = 0.6;
		}
		else if (Cmd == TEXT("exec"))
		{
			// Runs a console command / Exec function through the local player controller once the world is live
			// (e.g. "exec ExoAxeTest", "exec ExoConBuild wood_frame"). The delay is chosen by the script's next wait.
			if (PC && !Args.IsEmpty())
			{
				PC->ConsoleCommand(Args, true);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: exec '%s'."), *Args);
			}
			Delay = 0.2;
		}
		else if (Cmd == TEXT("mark"))
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI QA: MARK %s"), *Args);
			Delay = 0.05;
		}
		GExoUIQANextTime = FPlatformTime::Seconds() + Delay;
		return true;
	}

	void ExoUIQA_StartScript(const FString& Script)
	{
		ExoUIQA_StopScript();
		GExoUIQASteps.Reset();
		Script.ParseIntoArray(GExoUIQASteps, TEXT(";"), true);
		for (FString& S : GExoUIQASteps)
		{
			S.TrimStartAndEndInline();
		}
		GExoUIQASteps.RemoveAll([](const FString& S) { return S.IsEmpty(); });
		GExoUIQAStepIdx = 0;
		GExoUIQANextTime = 0.0;
		GExoUIQAStartTime = FPlatformTime::Seconds();
		if (GExoUIQASteps.Num() > 0)
		{
			GExoUIQATicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&ExoUIQA_ScriptTick), 0.0f);
		}
	}

	void ExoUIQA_ScriptChanged(IConsoleVariable* Var)
	{
		const FString S = Var->GetString().TrimStartAndEnd();
		if (!S.IsEmpty())
		{
			ExoUIQA_StartScript(S);
		}
	}

	FAutoConsoleVariableRef GCVarExoUIQAScript(
		TEXT("Exo.UI.QAScript"), GExoUIQAScriptStr,
		TEXT("QA hook: ';'-separated deferred UI script (wait, panel, pstruct, block, build, buildblock, buildrot, tab, invtab, closeinv, close, lang, mark, pause, resume, settings <cat>, sliderdrag <id>:<t>, settingsaction apply|reset, exec <cmd>, basepanel [sid] [block], basetab <0..3>, baseselect <block>, baseselectb <block>, spawnselect <0|1>, pilotpanel [sid] [block])."),
		FConsoleVariableDelegate::CreateStatic(&ExoUIQA_ScriptChanged));
}

using namespace ExoUIQAPrivate;
