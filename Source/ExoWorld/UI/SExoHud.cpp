// ExoWorld UI — in-game HUD widget (compass, network pill, stats, interaction prompt, hotbar, build HUD, chat panel,
// floating multiplayer nametags — Stage 5.6 follow-up, cvars Exo.UI.NameTags / Exo.UI.NameTagDistance).
// "ExoWorld Minimal Dark Glass": dark graphite translucent panels, thin white@10% borders, Roboto text, single orange
// accent. Custom-painted SLeafWidget that fills the viewport; every size is in 1920x1080 reference pixels * S where
// S = ExoUI::Scale(LocalSize).
//
// Input model
//  - The widget only grabs keyboard focus while the chat input is open (UISubsystem::OpenChatInput focuses it; Tick
//    re-asserts focus as a safety net). OnKeyChar / OnKeyDown return Unhandled when chat is closed so gameplay keys
//    are never swallowed.
//  - Build-mode hotkeys (G / V / R / LMB place, RMB exit, Esc exit when gameplay is not blocked) are polled in Tick
//    with PC->WasInputKeyJustPressed so normal GameOnly mouse-look capture stays untouched.
//  - RMB is the primary build-mode exit key. Esc also exits build mode when the HUD sees it before the pause
//    manager does; if UISubsystem opened the pause menu first (IsGameplayInputBlocked) the HUD leaves it alone.
//
// QA hooks (harmless debug cvars, default off)
//  - Exo.UI.QATestChat 1                     runs the built-in scripted chat test (Cyrillic Global/Local/Team/Direct,
//                                            notice paths, English line) with >= 0.62 s between steps so the server
//                                            rate limit is respected; leaves the chat input open for screenshots.
//                                            The first step runs 1.6 s after the cvar is set so the dev console can close.
//  - Exo.UI.QAChat "<op>;<op>;..."           custom script. Ops:
//      open | close | enter | tab | chan:<Global|Local|Team|Direct> | type:<text> | append:<text>
//      send:<Channel>:<Target>:<text> | burst:<Channel>:<text> | notice:<text> | count
//      build:<BlockId> | build:off | lang:<ru|en> | wait:<seconds> (delays the next step) | mark:<name> (no-op marker)
//  - Command line (no dev console needed; one whitespace-free token): -ExoQAScript="op|op|..." where '|' separates
//    steps and '~' stands for a space (e.g. -ExoQAScript=open|type:Hello~world|enter|mark:done -ExoQADelay=11).
//    The script is queued once when Gameplay starts, the first step runs ExoQADelay seconds later; every executed
//    step is logged ("LogExoHud: QA op '<op>'") so an external driver can trigger screenshots on "mark:..." steps.
//  - Exo.UI.QABar <0..100> (+ Exo.UI.QABarLabel "<label>")  Stage 5.1: forces the HUD progress bar preview to that
//    percentage with the given label (default Постройка / Construction); -1 turns the preview off.
#include "UI/ExoUIWidgets.h"
#include "UI/ExoUISubsystem.h"
#include "UI/ExoUIStyle.h"
#include "UI/ExoLocalization.h"
#include "UI/ExoSeatedHudModel.h"

#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Core/ExoDisplayName.h"
#include "Geology/ExoMaterialRegistry.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoChatComponent.h"
#include "Stage4/ExoInteraction.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoProfileComponent.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "World/ExoWorldManager.h"

#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Character.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Misc/Char.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Widgets/SLeafWidget.h"

// ============================================================================ QA cvars
static int32 GExoQAHudTestChat = 0;
static FAutoConsoleVariableRef CVarExoQAHudTestChat(
	TEXT("Exo.UI.QATestChat"), GExoQAHudTestChat,
	TEXT("QA: 1 = run the built-in scripted chat/HUD test through the real chat component (self-clears to 0)."),
	ECVF_Default);

static FString GExoQAHudScript;
static FAutoConsoleVariableRef CVarExoQAHudScript(
	TEXT("Exo.UI.QAChat"), GExoQAHudScript,
	TEXT("QA: semicolon-separated HUD/chat script (open, close, enter, tab, chan:<Ch>, type:<text>, append:<text>, send:<Ch>:<Target>:<text>, burst:<Ch>:<text>, notice:<text>, count, build:<BlockId|off>, lang:<ru|en>)."),
	ECVF_Default);

// Stage 5.1 QA hook (harmless debug cvars, never read by gameplay code): force the HUD progress bar preview so the
// bar can be screenshotted without chopping a real tree / aiming at a real incomplete block.
//   Exo.UI.QABar -1 = off, 0..100 = forced percentage; Exo.UI.QABarLabel = optional label (default Постройка / Construction).
static int32 GExoUIQABar = -1;
static FAutoConsoleVariableRef CVarExoUIQABar(
	TEXT("Exo.UI.QABar"), GExoUIQABar,
	TEXT("ExoWorld UI QA: -1 off; 0..100 forces the HUD progress bar preview to that percentage (label: Exo.UI.QABarLabel)."),
	ECVF_Cheat);
static FString GExoUIQABarLabel;
static FAutoConsoleVariableRef CVarExoUIQABarLabel(
	TEXT("Exo.UI.QABarLabel"), GExoUIQABarLabel,
	TEXT("ExoWorld UI QA: label for the Exo.UI.QABar preview bar (default: Постройка / Construction)."),
	ECVF_Cheat);

// Stage 5.6 follow-up (Agent NAMETAGS): floating nicknames above other players' characters (listen host + clients).
//   Exo.UI.NameTags 1|0               draw nametags (default 1; 0 hides them completely)
//   Exo.UI.NameTagDistance <cm>       max camera-to-head distance in cm (default 5000 = 50 m; fades out over the last 30%)
static int32 GExoUINameTags = 1;
static FAutoConsoleVariableRef CVarExoUINameTags(
	TEXT("Exo.UI.NameTags"), GExoUINameTags,
	TEXT("ExoWorld UI: 1 = floating nicknames above other players in multiplayer (default), 0 = off."),
	ECVF_Default);

static float GExoUINameTagDistance = 5000.0f;
static FAutoConsoleVariableRef CVarExoUINameTagDistance(
	TEXT("Exo.UI.NameTagDistance"), GExoUINameTagDistance,
	TEXT("ExoWorld UI: max distance in cm at which player nametags are drawn (default 5000 = 50 m; alpha fades out over the last 30% of the range)."),
	ECVF_Default);

// Stage 6.0 (Agent SEAT-HUD): pilot-seat cockpit HUD (charge / generation / consumption / diagnostics card above the
// hotbar while seated with the pilot panel closed). 1 = on (default), 0 = off.
static int32 GExoHudSeated = 1;
static FAutoConsoleVariableRef CVarExoHudSeated(
	TEXT("Exo.Hud.Seated"), GExoHudSeated,
	TEXT("ExoWorld HUD: 1 = pilot-seat cockpit HUD (charge, generation, consumption, drivetrain diagnostics) while seated (default), 0 = off."),
	ECVF_Default);

DEFINE_LOG_CATEGORY_STATIC(LogExoHud, Log, All);

// Named namespace (not anonymous) so unity builds never collide with other Stage 4 translation units' helpers.
namespace ExoHudPrivate
{
	// ------------------------------------------------------------------ small helpers
	FORCEINLINE FLinearColor Fade(const FLinearColor& C, float Alpha)
	{
		return FLinearColor(C.R, C.G, C.B, C.A * Alpha);
	}

	FORCEINLINE float Clamp01(float V)
	{
		return FMath::Clamp(V, 0.0f, 1.0f);
	}

	// ---- Stage 5.4: pilot seat / seated state + build projection access. The detection idiom keeps the HUD compiling
	// while BACKEND's seated API and BUILDSNAP's projection getters are still landing; once they exist the real calls
	// are compiled in and used automatically (same pattern as BACKEND's THasShowSpawnSelect).
	template <typename T, typename = void> struct THudHasSeated : std::false_type {};
	template <typename T> struct THudHasSeated<T, std::void_t<decltype(std::declval<const T&>().IsSeated()), decltype(std::declval<const T&>().GetSeatedStructureId()), decltype(std::declval<const T&>().GetSeatedBlockIndex())>> : std::true_type {};
	template <typename T, typename = void> struct THudHasProjection : std::false_type {};
	template <typename T> struct THudHasProjection<T, std::void_t<decltype(std::declval<const T&>().GetProjectionDistanceCm()), decltype(std::declval<const T&>().IsAirProjectionActive())>> : std::true_type {};

	bool HudPCIsSeated(const AExoPlayerController* PC)
	{
		if (!PC) { return false; }
		if constexpr (THudHasSeated<AExoPlayerController>::value) { return PC->IsSeated(); }
		else { return false; }
	}

	float HudProjectionDistanceCm(const UExoBuildComponent* Build)
	{
		if (!Build) { return 0.0f; }
		if constexpr (THudHasProjection<UExoBuildComponent>::value) { return Build->GetProjectionDistanceCm(); }
		else { return 0.0f; }
	}

	bool HudAirProjectionActive(const UExoBuildComponent* Build)
	{
		if (!Build) { return false; }
		if constexpr (THudHasProjection<UExoBuildComponent>::value) { return Build->IsAirProjectionActive(); }
		else { return false; }
	}

	/** Draws single-line text vertically centered on CenterY (DrawText takes the top of the line). */
	void DrawTextCenteredY(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text,
		float SizePx, const FLinearColor& Color, bool bBold, float AlignX, bool bShadow)
	{
		if (Text.IsEmpty())
		{
			return;
		}
		const FVector2D Size = ExoUI::MeasureText(Text, SizePx, bBold);
		ExoUI::DrawText(Out, Layer, Geo, FVector2D(X, CenterY - Size.Y * 0.5f), Text, SizePx, Color, bBold, AlignX, bShadow);
	}

	// ------------------------------------------------------------------ chat channel helpers
	FString ChannelTag(EExoChatChannel Channel)
	{
		switch (Channel)
		{
		case EExoChatChannel::Local:  return EXOLOC("Л", "L");
		case EExoChatChannel::Team:   return EXOLOC("К", "T");
		case EExoChatChannel::Direct: return EXOLOC("ЛС", "PM");
		case EExoChatChannel::Global:
		default:                      return EXOLOC("О", "G");
		}
	}

	FString ChannelFullLabel(EExoChatChannel Channel)
	{
		switch (Channel)
		{
		case EExoChatChannel::Local:  return EXOLOC("Локальный", "Local");
		case EExoChatChannel::Team:   return EXOLOC("Команда", "Team");
		case EExoChatChannel::Direct: return EXOLOC("Личные", "Direct");
		case EExoChatChannel::Global:
		default:                      return EXOLOC("Общий", "Global");
		}
	}

	FLinearColor ChannelColor(EExoChatChannel Channel)
	{
		switch (Channel)
		{
		case EExoChatChannel::Local:  return ExoUI::ColCyan;
		case EExoChatChannel::Team:   return ExoUI::ColGreen;
		case EExoChatChannel::Direct: return FLinearColor(0.76f, 0.56f, 1.0f, 1.0f);
		case EExoChatChannel::Global:
		default:                      return ExoUI::ColAccent;
		}
	}

	FLinearColor ChannelTextColor(EExoChatChannel Channel)
	{
		return FLinearColor::LerpUsingHSV(ChannelColor(Channel), FLinearColor::White, 0.38f);
	}

	constexpr int32 NumChatChannels = 4;

	// ------------------------------------------------------------------ word wrap (Cyrillic + Latin, surrogate-safe)
	/**
	 * Greedy word wrap using measured pixel widths. FirstW is the available width for the first line, RestW for
	 * subsequent lines (hanging indent). Words longer than a line are hard-split by character.
	 */
	void WrapChatText(const FString& Text, float FontPx, float FirstW, float RestW, TArray<FString>& OutLines)
	{
		OutLines.Reset();
		TArray<FString> Words;
		Text.ParseIntoArray(Words, TEXT(" "), true);
		if (Words.Num() == 0)
		{
			return;
		}
		float LineMax = FMath::Max(12.0f, FirstW);
		const float RestMax = FMath::Max(12.0f, RestW);
		int32 WordIdx = 0;
		while (WordIdx < Words.Num())
		{
			FString Remaining = Words[WordIdx++];
			// Hard-split an over-long word so its tail starts the next line.
			while (Remaining.Len() > 1 && ExoUI::MeasureText(Remaining, FontPx, false).X > LineMax)
			{
				int32 Fit = 0;
				int32 Lo = 1;
				int32 Hi = Remaining.Len() - 1;
				while (Lo <= Hi)
				{
					const int32 Mid = (Lo + Hi) / 2;
					if (ExoUI::MeasureText(Remaining.Left(Mid), FontPx, false).X <= LineMax)
					{
						Fit = Mid;
						Lo = Mid + 1;
					}
					else
					{
						Hi = Mid - 1;
					}
				}
				if (Fit <= 0)
				{
					Fit = 1;
				}
				if (Fit < Remaining.Len() && Remaining[Fit] >= 0xDC00 && Remaining[Fit] <= 0xDFFF)
				{
					Fit = FMath::Max(1, Fit - 1);
				}
				OutLines.Add(Remaining.Left(Fit));
				Remaining = Remaining.Mid(Fit);
				LineMax = RestMax;
			}
			// Greedily append following words while they fit on this line.
			FString Current = Remaining;
			while (WordIdx < Words.Num())
			{
				const FString Candidate = Current + TEXT(" ") + Words[WordIdx];
				if (ExoUI::MeasureText(Candidate, FontPx, false).X <= LineMax)
				{
					Current = Candidate;
					++WordIdx;
				}
				else
				{
					break;
				}
			}
			OutLines.Add(Current);
			LineMax = RestMax;
		}
	}

	/** Formats a server world-time stamp as local wall-clock HH:MM (offset = real local now minus current world time). */
	FString FormatChatTime(double NowWorldSeconds, const FDateTime& NowReal, float MessageWorldSeconds)
	{
		double Delta = static_cast<double>(MessageWorldSeconds) - NowWorldSeconds;
		Delta = FMath::Clamp(Delta, -86400.0 * 30.0, 86400.0);
		const int64 Ticks = NowReal.GetTicks() + static_cast<int64>(Delta * static_cast<double>(ETimespan::TicksPerSecond));
		const FDateTime MessageTime(FMath::Clamp<int64>(Ticks, 0, MAX_int64 - 1));
		return FString::Printf(TEXT("%02d:%02d"), MessageTime.GetHour(), MessageTime.GetMinute());
	}

	/** Localized prompt name for a mined voxel material. */
	FString MaterialPromptName(EExoMaterial Material)
	{
		switch (Material)
		{
		case EExoMaterial::Soil:      return EXOLOC("Почва", "Soil");
		case EExoMaterial::Sand:      return EXOLOC("Песок", "Sand");
		case EExoMaterial::Stone:     return EXOLOC("Камень", "Stone");
		case EExoMaterial::Iron:      return EXOLOC("Железная руда", "Iron ore");
		case EExoMaterial::Copper:    return EXOLOC("Медная руда", "Copper ore");
		case EExoMaterial::Gold:      return EXOLOC("Золотая руда", "Gold ore");
		case EExoMaterial::Silver:    return EXOLOC("Серебряная руда", "Silver ore");
		case EExoMaterial::Uranium:   return EXOLOC("Урановая руда", "Uranium ore");
		case EExoMaterial::Cobalt:    return EXOLOC("Кобальтовая руда", "Cobalt ore");
		case EExoMaterial::Philonite: return EXOLOC("Филонит", "Philonite");
		default:
			return EXOLOC("Порода", "Rock");
		}
	}

	/** Parses the text of a Direct message: "\"Имя\" текст", "Имя: текст" (names with spaces) or "Имя текст". */
	bool ParseDirectInput(const FString& In, FString& OutTarget, FString& OutText)
	{
		OutTarget.Reset();
		OutText.Reset();
		const FString S = In.TrimStartAndEnd();
		if (S.IsEmpty())
		{
			return false;
		}
		// Quoted target: "Имя" текст / «Имя» текст
		if (S.StartsWith(TEXT("\"")) || S.StartsWith(TEXT("«")))
		{
			const TCHAR Close = S.StartsWith(TEXT("«")) ? TEXT('»') : TEXT('"');
			FString CloseStr;
			CloseStr.AppendChar(Close);
			const int32 CloseIdx = S.Find(CloseStr, ESearchCase::CaseSensitive, ESearchDir::FromStart, 1);
			if (CloseIdx > 0)
			{
				OutTarget = S.Mid(1, CloseIdx - 1).TrimStartAndEnd();
				OutText = S.Mid(CloseIdx + 1).TrimStartAndEnd();
				return !OutTarget.IsEmpty() && !OutText.IsEmpty();
			}
		}
		// "Имя: текст" — preferred when the name contains spaces.
		int32 ColonIdx = INDEX_NONE;
		if (S.FindChar(TEXT(':'), ColonIdx) && ColonIdx > 0)
		{
			OutTarget = S.Left(ColonIdx).TrimStartAndEnd();
			OutText = S.Mid(ColonIdx + 1).TrimStartAndEnd();
			return !OutTarget.IsEmpty() && !OutText.IsEmpty();
		}
		// "Имя текст" — first whitespace-delimited token is the name.
		int32 SpaceIdx = INDEX_NONE;
		if (S.FindChar(TEXT(' '), SpaceIdx) && SpaceIdx > 0)
		{
			OutTarget = S.Left(SpaceIdx).TrimStartAndEnd();
			OutText = S.Mid(SpaceIdx + 1).TrimStartAndEnd();
			return !OutTarget.IsEmpty() && !OutText.IsEmpty();
		}
		return false;
	}

	/** Splits the first whitespace-delimited token from the rest ("/w Иван привет" -> Cmd="w", Rest="Иван привет"). */
	bool SplitCommand(const FString& In, FString& OutCmd, FString& OutRest)
	{
		OutCmd.Reset();
		OutRest.Reset();
		if (In.Len() < 2 || In[0] != TEXT('/'))
		{
			return false;
		}
		const FString Body = In.Mid(1);
		int32 SpaceIdx = INDEX_NONE;
		if (!Body.FindChar(TEXT(' '), SpaceIdx))
		{
			return false;
		}
		OutCmd = Body.Left(SpaceIdx);
		OutRest = Body.Mid(SpaceIdx + 1).TrimStartAndEnd();
		return !OutCmd.IsEmpty();
	}

	EExoChatChannel ParseChannelName(const FString& Name, EExoChatChannel Fallback)
	{
		if (Name.Equals(TEXT("Local"), ESearchCase::IgnoreCase))  return EExoChatChannel::Local;
		if (Name.Equals(TEXT("Team"), ESearchCase::IgnoreCase))   return EExoChatChannel::Team;
		if (Name.Equals(TEXT("Direct"), ESearchCase::IgnoreCase)) return EExoChatChannel::Direct;
		if (Name.Equals(TEXT("Global"), ESearchCase::IgnoreCase)) return EExoChatChannel::Global;
		return Fallback;
	}
}

using namespace ExoHudPrivate;

// ============================================================================ SExoHud
class SExoHud : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SExoHud) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, UExoUISubsystem* InUI);

	// SWidget
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(1920.0f, 1080.0f); }
	virtual bool SupportsKeyboardFocus() const override { return true; }
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
	virtual FReply OnKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent) override;
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

private:
	// ------------------------------------------------------------------ change notifications
	void MarkDirty();
	void HandleChatMessage(const FExoChatMessage& Message);
	void EnsureBindings(AExoPlayerController* PC);

	// ------------------------------------------------------------------ per-frame state
	void UpdatePromptState(AExoPlayerController* PC, float DeltaTime);
	void UpdateProgressState(AExoPlayerController* PC, float DeltaTime);
	void TickQA(AExoPlayerController* PC, UExoUISubsystem* U);
	void ExecuteQAOp(const FString& Op, AExoPlayerController* PC, UExoUISubsystem* U);

	// ------------------------------------------------------------------ chat input state machine
	void AppendInputChar(TCHAR Char);
	void RemoveLastInputChar();
	void PasteClipboard();
	void SubmitChatInput();
	void CycleChannel(int32 Direction);
	void SelectChannel(EExoChatChannel NewChannel);
	void BrowseSentHistory(int32 Direction);
	void ScrollChat(int32 DeltaLines);

	// ------------------------------------------------------------------ paint sections
	void PaintCompass(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, AExoPlayerController* PC) const;
	void PaintNetworkPill(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, AExoPlayerController* PC, UExoUISubsystem* U) const;
	void PaintStats(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, AExoPlayerController* PC) const;
	/** Stage 5.5 (Agent PICKUPS): top-centre stack of "+N  Item" pills for everything picked up (manual / auto / take-all). */
	void PaintPickupFeed(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, UExoUISubsystem* U) const;
	void PaintInteractionPrompt(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H) const;
	void PaintProgressBar(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H) const;
	void PaintHotbar(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC) const;
	void PaintBuildPanel(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC) const;
	/** Stage 5.4: centred-bottom pill «[F] / [Esc] — покинуть кресло» while the player sits in a pilot seat (no modal open). */
	void PaintSeatedHint(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC, UExoUISubsystem* U) const;
	void PaintChat(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC, UExoUISubsystem* U, bool bChatOpen) const;
	void EnsureChatCache(const TArray<FExoChatMessage>& History, float S, float PanelW) const;

	// ------------------------------------------------------------------ chat visual line cache
	struct FChatLine
	{
		FString TimeText;
		FString Tag;
		FString Sender;   // "Имя:" / "Система:"
		FString Body;
		float TimeW = 0.0f;
		float ChipW = 0.0f;
		float SenderW = 0.0f;
		float PrefixW = 0.0f;
		bool bFirstLine = true;
		bool bSystem = false;
		EExoChatChannel Channel = EExoChatChannel::Global;
	};

	TWeakObjectPtr<UExoUISubsystem> UI;

	// Component bindings (re-bound when the local controller changes).
	TWeakObjectPtr<AExoPlayerController> BoundPC;
	TWeakObjectPtr<UExoInventoryComponent> BoundInventory;
	TWeakObjectPtr<UExoProfileComponent> BoundProfile;
	TWeakObjectPtr<UExoChatComponent> BoundChat;
	TWeakObjectPtr<UExoBuildComponent> BoundBuild;
	FDelegateHandle InvChangedHandle;
	FDelegateHandle HotbarChangedHandle;
	FDelegateHandle ProfileChangedHandle;
	FDelegateHandle ChatMessageHandle;
	FDelegateHandle BuildChangedHandle;

	// Compass
	float SmoothedHeading = 0.0f;
	bool bHeadingInit = false;

	// Interaction prompt
	bool bPromptValid = false;
	float PromptAlpha = 0.0f;
	FString PromptKey;
	FString PromptAction;
	FString PromptTarget;
	FString PromptSub;
	/** Last ExoInteraction::Compute result (reused by the progress bar for UpgradeBlock Progress01). */
	FExoInteractionInfo PromptInfo;
	/** Top Y (local px) of the interaction prompt pill painted this frame; -1 when no prompt is drawn. */
	mutable float LastPromptTopY = -1.0f;

	// Stage 5.1 progress bar (tree chopping / placed block construction): one shared widget, single fade.
	bool bBarValid = false;
	float BarAlpha = 0.0f;
	float BarValue = 0.0f;      // 0..1
	bool bBarDanger = false;    // tree health < 30% → red fill + red percentage
	FString BarLabel;

	// Chat input
	bool bChatWasOpen = false;
	EExoChatChannel CurrentChannel = EExoChatChannel::Global;
	FString InputBuffer;
	TArray<FString> SentHistory;
	int32 SentHistoryCursor = -1;
	FString DraftBeforeHistory;
	mutable int32 ScrollOffset = 0;

	// Chat line cache
	mutable TArray<FChatLine> ChatLines;
	mutable int32 ChatCacheCount = -1;
	mutable float ChatCacheLastTime = -1.0f;
	mutable int32 ChatCacheLastSender = -1;
	mutable int32 ChatCacheLastLen = -1;
	mutable FString ChatCacheLastText;
	mutable float ChatCacheS = -1.0f;
	mutable FString ChatCacheLang;
	mutable int32 ChatCacheMaxScroll = 0;

	// Hit regions in widget-local pixels (valid after the first paint).
	mutable TArray<FSlateRect> ChannelPillRects;
	mutable FSlateRect InputChannelChipRect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);
	mutable FSlateRect ScrollDownRect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);
	mutable FSlateRect ChatPanelRect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);

	// QA script queue
	TArray<FString> QAPending;
	double QANextRealTime = 0.0;
	FString PendingStartupScript;
	float StartupDelay = 1.5f;
};

// ============================================================================ construction / binding
void SExoHud::Construct(const FArguments& InArgs, UExoUISubsystem* InUI)
{
	UI = InUI;
	SetCanTick(true);
	ChannelPillRects.SetNum(NumChatChannels);

	// QA: optional startup script from the command line (see the header comment). '|' separates steps and '~' is a
	// space so the whole script is a single whitespace-free token.
	FString StartupScript;
	// bShouldStopOnSeparator = false: commas inside message text must not truncate the script.
	if (FParse::Value(FCommandLine::Get(), TEXT("ExoQAScript="), StartupScript, false) && !StartupScript.IsEmpty())
	{
		StartupScript.ReplaceInline(TEXT("|"), TEXT(";"));
		StartupScript.ReplaceInline(TEXT("~"), TEXT(" "));
		PendingStartupScript = MoveTemp(StartupScript);
		float DelayArg = 0.0f;
		if (FParse::Value(FCommandLine::Get(), TEXT("ExoQADelay="), DelayArg))
		{
			StartupDelay = FMath::Clamp(DelayArg, 0.0f, 120.0f);
		}
	}
}

void SExoHud::MarkDirty()
{
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::HandleChatMessage(const FExoChatMessage& Message)
{
	// Newest messages are always at the bottom: snap the scroll back to live on a new message.
	ScrollOffset = 0;
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::EnsureBindings(AExoPlayerController* PC)
{
	if (BoundPC.Get() == PC)
	{
		return;
	}
	if (UExoInventoryComponent* Inv = BoundInventory.Get())
	{
		Inv->OnInventoryChanged.Remove(InvChangedHandle);
		Inv->OnHotbarChanged.Remove(HotbarChangedHandle);
	}
	if (UExoProfileComponent* Prof = BoundProfile.Get())
	{
		Prof->OnChanged.Remove(ProfileChangedHandle);
	}
	if (UExoChatComponent* Chat = BoundChat.Get())
	{
		Chat->OnMessage.Remove(ChatMessageHandle);
	}
	if (UExoBuildComponent* Build = BoundBuild.Get())
	{
		Build->OnBuildStateChanged.Remove(BuildChangedHandle);
	}
	BoundInventory = nullptr;
	BoundProfile = nullptr;
	BoundChat = nullptr;
	BoundBuild = nullptr;
	BoundPC = PC;
	if (!PC)
	{
		return;
	}
	if (UExoInventoryComponent* Inv = PC->GetInventory())
	{
		BoundInventory = Inv;
		InvChangedHandle = Inv->OnInventoryChanged.AddSP(this, &SExoHud::MarkDirty);
		HotbarChangedHandle = Inv->OnHotbarChanged.AddSP(this, &SExoHud::MarkDirty);
	}
	if (UExoProfileComponent* Prof = PC->GetProfile())
	{
		BoundProfile = Prof;
		ProfileChangedHandle = Prof->OnChanged.AddSP(this, &SExoHud::MarkDirty);
	}
	if (UExoChatComponent* Chat = PC->GetChat())
	{
		BoundChat = Chat;
		ChatMessageHandle = Chat->OnMessage.AddSP(this, &SExoHud::HandleChatMessage);
	}
	if (UExoBuildComponent* Build = PC->GetBuildSystem())
	{
		BoundBuild = Build;
		BuildChangedHandle = Build->OnBuildStateChanged.AddSP(this, &SExoHud::MarkDirty);
	}
}

// ============================================================================ tick
void SExoHud::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	UExoUISubsystem* U = UI.Get();
	UWorld* World = U ? U->GetWorld() : nullptr;
	AExoPlayerController* PC = U ? U->GetExoPC() : nullptr;

	// QA hooks run even when the HUD is not visible yet.
	if (U && PC)
	{
		TickQA(PC, U);
	}
	else if (GExoQAHudTestChat != 0)
	{
		GExoQAHudTestChat = 0;
	}

	if (!U || !World || !PC)
	{
		return;
	}

	EnsureBindings(PC);

	const bool bChatOpen = U->IsChatInputOpen();
	const bool bHudVisible = U->IsHudVisible();
	const bool bHiddenByUser = PC->IsHudHidden() && !bChatOpen;

	// ---- chat input focus lifecycle
	if (bChatOpen && bHudVisible)
	{
		if (!bChatWasOpen)
		{
			ScrollOffset = 0;
			SentHistoryCursor = -1;
			DraftBeforeHistory.Reset();
		}
		// UISubsystem focuses the HUD widget in OpenChatInput; re-assert here as a safety net.
		if (!HasKeyboardFocus())
		{
			FSlateApplication::Get().SetKeyboardFocus(SharedThis(this), EFocusCause::SetDirectly);
		}
	}
	else if (bChatWasOpen && !bChatOpen)
	{
		// Input closed (Enter on empty buffer, Escape, channel/state change): drop the draft, keep sent history.
		InputBuffer.Reset();
		SentHistoryCursor = -1;
		DraftBeforeHistory.Reset();
		ScrollOffset = 0;
		if (HasKeyboardFocus() && U->GetState() == EExoUIState::Gameplay && !U->IsInventoryOpen())
		{
			// Safety net: never leave keyboard focus on the HUD when chat closes during gameplay.
			FSlateApplication::Get().SetAllUserFocusToGameViewport();
		}
	}
	bChatWasOpen = bChatOpen;

	// ---- compass: smooth heading toward camera yaw (world +X = East, +Y = South; heading clockwise from North = yaw + 90)
	const float ViewYaw = PC->GetControlRotation().Yaw;
	const float TargetHeading = FRotator::NormalizeAxis(ViewYaw + 90.0f);
	if (!bHeadingInit)
	{
		SmoothedHeading = TargetHeading;
		bHeadingInit = true;
	}
	else
	{
		SmoothedHeading = FRotator::NormalizeAxis(FMath::FixedTurn(SmoothedHeading, TargetHeading, FMath::Max(1.0f, 1080.0f * InDeltaTime)));
	}

	// ---- interaction prompt (compute + fade) + Stage 5.1 progress bar (tree health / block construction)
	UpdatePromptState(PC, InDeltaTime);
	UpdateProgressState(PC, InDeltaTime);

	// ---- build mode hotkeys (polls only while gameplay input is live and the HUD is visible).
	// Stage 5: G grid, Tab alignment, H snap, V horizontal snap, R/Shift+R yaw ±90°, T/Shift+T pitch ±90°,
	// Y/Shift+Y roll ±90°, Z/Shift+Z yaw ±5°, X reset rotation, LMB place (never over UI), RMB exit.
	if (UExoBuildComponent* Build = PC->GetBuildSystem())
	{
		if (Build->IsInBuildMode() && bHudVisible && !bHiddenByUser && !U->IsGameplayInputBlocked() && PC->IsLocalController())
		{
			const bool bShift = PC->IsInputKeyDown(EKeys::LeftShift) || PC->IsInputKeyDown(EKeys::RightShift);
			if (PC->WasInputKeyJustPressed(EKeys::G))
			{
				Build->ToggleGridKind();
			}
			if (PC->WasInputKeyJustPressed(EKeys::Tab))
			{
				Build->CycleAlignMode(bShift ? -1 : 1);
			}
			if (PC->WasInputKeyJustPressed(EKeys::H))
			{
				Build->CycleSnapMode(bShift ? -1 : 1);
			}
			if (PC->WasInputKeyJustPressed(EKeys::V))
			{
				Build->ToggleHorizontalSnap();
			}
			if (PC->WasInputKeyJustPressed(EKeys::R))
			{
				Build->RotateYaw(bShift ? -1 : 1);
			}
			if (PC->WasInputKeyJustPressed(EKeys::T))
			{
				Build->RotatePitch(bShift ? -1 : 1);
			}
			if (PC->WasInputKeyJustPressed(EKeys::Y))
			{
				Build->RotateRoll(bShift ? -1 : 1);
			}
			if (PC->WasInputKeyJustPressed(EKeys::Z))
			{
				Build->NudgeYaw(bShift ? -5.0f : 5.0f);
			}
			if (PC->WasInputKeyJustPressed(EKeys::X))
			{
				Build->ResetPreviewRotation();
			}
			// LMB place: only when no UI surface owns the mouse (IsGameplayInputBlocked is false here).
			if (PC->WasInputKeyJustPressed(EKeys::LeftMouseButton) && !U->IsGameplayInputBlocked() && !U->IsControlPanelOpen() && !U->IsInventoryOpen())
			{
				Build->ConfirmPlacement();
			}
			if (PC->WasInputKeyJustPressed(EKeys::RightMouseButton) || PC->WasInputKeyJustPressed(EKeys::Escape))
			{
				Build->ExitBuildMode();
			}
		}
	}

	if (bHudVisible && !PC->IsHudHidden())
	{
		// Repaint every frame while visible: compass smoothing, caret blink, prompt fade and live stats are all animated.
		Invalidate(EInvalidateWidgetReason::Paint);
	}
}

void SExoHud::UpdatePromptState(AExoPlayerController* PC, float DeltaTime)
{
	bool bValid = false;
	FString Key, Action, Target, Sub;

	FExoInteractionInfo Info = ExoInteraction::Compute(PC);
	if (HudPCIsSeated(PC))
	{
		// Stage 5.4: a seated player never sees gameplay prompts (no [F] Управление / build hints while sitting).
		Info = FExoInteractionInfo();
	}
	PromptInfo = Info; // reused by UpdateProgressState (UpgradeBlock Progress01)
	if (Info.bValid)
	{
		bValid = true;
		Key = Info.KeyLabel;
		switch (Info.Kind)
		{
		// Stage 5.5: item pickups carry "Подобрать" / "Pick up"; the stick pile carries "Забрать все" / "Take all".
		case EExoInteractKind::Pickup:       Action = Info.Action.IsEmpty() ? EXOLOC("Подобрать", "Pick up") : Info.Action; break;
		case EExoInteractKind::Drink:        Action = EXOLOC("Выпить", "Drink"); break;
		// Stage 5: Info.Action is already localized by ExoInteraction (mallet hint / control panel prompt).
		case EExoInteractKind::UpgradeBlock: Action = Info.Action.IsEmpty() ? EXOLOC("Построить", "Build") : Info.Action; break;
		case EExoInteractKind::UseBlock:     Action = Info.Action.IsEmpty() ? EXOLOC("Управление", "Controls") : Info.Action; break;
		// Stage 5.4: pilot seat [F] "Сесть" / "Sit" (Info.Action / Info.Target "Кресло пилота" filled by ExoInteraction).
		case EExoInteractKind::SitSeat:      Action = Info.Action.IsEmpty() ? EXOLOC("Сесть", "Sit") : Info.Action; break;
		// Stage 5.1: loose rock [F] "Подобрать" / "Pick up" (Info.Action / Info.Target / Info.SubTarget filled by
		// ExoInteraction → UExoLooseRockSubsystem::FindRockTarget; key badge comes from Info.KeyLabel "F").
		case EExoInteractKind::PickRock:     Action = Info.Action.IsEmpty() ? EXOLOC("Подобрать", "Pick up") : Info.Action; break;
		case EExoInteractKind::HarvestLog:   Action = Info.Action.IsEmpty() ? EXOLOC("Забрать всё", "Take all") : Info.Action; break;
		case EExoInteractKind::ChopTree:     Action = EXOLOC("Срубить", "Chop"); break;
		case EExoInteractKind::MineTerrain:  Action = EXOLOC("Добыть", "Mine"); break;
		default:                             Action = Info.Action; break;
		}
		if (Action.IsEmpty())
		{
			Action = Info.Action;
		}
		// Interaction::Compute returns a localized key label ("F" / "ЛКМ"); when the live language differs from the
		// language the label was produced in, normalise the left-mouse label and default to "F".
		if (Info.Kind == EExoInteractKind::ChopTree || Info.Kind == EExoInteractKind::MineTerrain || Key.Equals(TEXT("ЛКМ"), ESearchCase::CaseSensitive))
		{
			Key = EXOLOC("ЛКМ", "LMB");
		}
		else if (Key.IsEmpty())
		{
			Key = TEXT("F");
		}
		Target = Info.Target;
		Sub = Info.SubTarget;
	}
	else if (const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn()))
	{
		if (Char->IsAxeMode())
		{
			const FExoAxeTarget& AxeTarget = Char->GetAxeTarget();
			if (AxeTarget.bHit)
			{
				bValid = true;
				Key = EXOLOC("ЛКМ", "LMB");
				Action = EXOLOC("Срубить", "Chop");
				Target = FExoVegetationSpeciesRegistry::GetDisplayName(AxeTarget.Species);
			}
		}
		else if (Char->HasMiningTarget() && Char->IsTargetMineable())
		{
			bValid = true;
			Key = EXOLOC("ЛКМ", "LMB");
			Action = EXOLOC("Добыть", "Mine");
			Target = MaterialPromptName(Char->GetMiningTargetMaterial());
		}
	}

	if (bValid)
	{
		PromptKey = Key;
		PromptAction = Action;
		PromptTarget = Target;
		PromptSub = Sub;
	}
	bPromptValid = bValid;

	// Smooth fade in / out over ~0.15 s (constant-speed lerp).
	const float TargetAlpha = bValid ? 1.0f : 0.0f;
	PromptAlpha = FMath::FInterpConstantTo(PromptAlpha, TargetAlpha, FMath::Max(DeltaTime, 0.0f), 1.0f / 0.15f);
	if (FMath::Abs(PromptAlpha - TargetAlpha) < 0.002f)
	{
		PromptAlpha = TargetAlpha;
	}
}

// Stage 5.1 — one shared HUD progress bar for:
//   (a) chopping a tree: live Health / MaxHealth of the aimed tree from AExoPlayerCharacter::GetAxeTarget()
//       (refreshed every tick by the character; covers both axe mode and bare-hand chopping), label = species name
//       ("Ольха чёрная" / "Black Alder"), fill turns red below 30%; and
//   (b) a damaged / incomplete placed block: ExoInteraction::Compute → UpgradeBlock with Progress01 (0..1) while
//       aiming with the mallet, label = block name, fill = Progress01 (0% shows the empty track as a frame).
// Tree bar wins when both would somehow apply. QA preview: Exo.UI.QABar 0..100 (+ Exo.UI.QABarLabel).
void SExoHud::UpdateProgressState(AExoPlayerController* PC, float DeltaTime)
{
	bool bValid = false;
	FString Label;
	float Value = 0.0f;
	bool bDanger = false;

	// ---- QA preview (forced percentage; harmless debug hook).
	if (GExoUIQABar >= 0)
	{
		bValid = true;
		Label = GExoUIQABarLabel.IsEmpty() ? EXOLOC("Постройка", "Construction") : GExoUIQABarLabel;
		Value = Clamp01(static_cast<float>(GExoUIQABar) / 100.0f);
	}

	// ---- (a) tree chopping progress.
	if (!bValid)
	{
		if (const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn()))
		{
			const FExoAxeTarget& Target = Char->GetAxeTarget();
			if (Target.bHit && Target.Kind == EVegetationKind::Tree && Target.MaxHealth > 0.0f)
			{
				bValid = true;
				Label = FExoVegetationSpeciesRegistry::GetDisplayName(Target.Species);
				Value = Clamp01(Target.Health / Target.MaxHealth);
				bDanger = Value < 0.30f;
			}
		}
	}

	// ---- (b) placed block construction progress (mallet hint). 0% shows the empty frame, 100% hides the bar.
	if (!bValid && PromptInfo.bValid && PromptInfo.Kind == EExoInteractKind::UpgradeBlock
		&& FMath::IsFinite(PromptInfo.Progress01) && PromptInfo.Progress01 < 0.999f)
	{
		bValid = true;
		Label = PromptInfo.Target.IsEmpty() ? EXOLOC("Постройка", "Construction") : PromptInfo.Target;
		Value = Clamp01(PromptInfo.Progress01); // 0% → empty track frame (aiming at a frame with the mallet)
		bDanger = false;
	}

	if (bValid)
	{
		BarLabel = Label;
		BarValue = Value;
		bBarDanger = bDanger;
	}
	bBarValid = bValid;

	// Smooth show / hide fade over ~0.15 s (same constant-speed lerp as the interaction prompt).
	const float TargetAlpha = bValid ? 1.0f : 0.0f;
	BarAlpha = FMath::FInterpConstantTo(BarAlpha, TargetAlpha, FMath::Max(DeltaTime, 0.0f), 1.0f / 0.15f);
	if (FMath::Abs(BarAlpha - TargetAlpha) < 0.002f)
	{
		BarAlpha = TargetAlpha;
	}
}

// ============================================================================ QA hooks
void SExoHud::TickQA(AExoPlayerController* PC, UExoUISubsystem* U)
{
	if (!PendingStartupScript.IsEmpty() && U->GetState() == EExoUIState::Gameplay)
	{
		const FString StartupScript = PendingStartupScript;
		PendingStartupScript.Reset();
		QAPending.Reset();
		StartupScript.ParseIntoArray(QAPending, TEXT(";"), true);
		QANextRealTime = FPlatformTime::Seconds() + StartupDelay;
		UE_LOG(LogExoHud, Log, TEXT("QA startup script queued (%d steps, first step in %.1fs)."), QAPending.Num(), StartupDelay);
	}
	if (GExoQAHudTestChat != 0)
	{
		GExoQAHudTestChat = 0;
		static const TCHAR* TestScript =
			TEXT("open;")
			TEXT("type:Привет, ExoWorld! Проверка общего чата.;enter;")
			TEXT("chan:Local;type:Локальный чат слышно в радиусе 30 метров.;enter;")
			TEXT("chan:Team;type:Есть команда?;enter;")
			TEXT("chan:Direct;type:Иван: Привет;enter;")
			TEXT("chan:Global;type:English text works too.;enter");
		QAPending.Reset();
		FString(TestScript).ParseIntoArray(QAPending, TEXT(";"), true);
		// Delay the first step so the dev console used to set the cvar can close before the script opens chat input.
		QANextRealTime = FPlatformTime::Seconds() + 1.6;
		UE_LOG(LogExoHud, Log, TEXT("QA test chat script queued (%d steps)."), QAPending.Num());
	}
	if (!GExoQAHudScript.IsEmpty())
	{
		const FString Script = GExoQAHudScript;
		GExoQAHudScript.Empty();
		QAPending.Reset();
		Script.ParseIntoArray(QAPending, TEXT(";"), true);
		QANextRealTime = FPlatformTime::Seconds() + 1.6;
		UE_LOG(LogExoHud, Log, TEXT("QA chat script queued (%d steps)."), QAPending.Num());
	}
	if (QAPending.Num() == 0)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	if (Now < QANextRealTime)
	{
		return;
	}
	const FString Op = QAPending[0];
	QAPending.RemoveAt(0);
	// Space the steps above the 0.45 s server rate limit and give the HUD frames to process focus/repaint in between.
	QANextRealTime = Now + 0.62;
	ExecuteQAOp(Op, PC, U);
	UE_LOG(LogExoHud, Log, TEXT("QA op '%s' (%d remaining)"), *Op, QAPending.Num());
}

void SExoHud::ExecuteQAOp(const FString& Op, AExoPlayerController* PC, UExoUISubsystem* U)
{
	UExoChatComponent* Chat = PC ? PC->GetChat() : nullptr;
	if (Op == TEXT("open"))
	{
		U->OpenChatInput();
	}
	else if (Op == TEXT("close"))
	{
		U->CloseChatInput();
	}
	else if (Op.StartsWith(TEXT("type:")))
	{
		if (U->IsChatInputOpen())
		{
			InputBuffer = Op.Mid(5);
			SentHistoryCursor = -1;
			ScrollOffset = 0;
		}
	}
	else if (Op.StartsWith(TEXT("append:")))
	{
		if (U->IsChatInputOpen())
		{
			InputBuffer += Op.Mid(7);
			SentHistoryCursor = -1;
		}
	}
	else if (Op == TEXT("enter"))
	{
		SubmitChatInput();
	}
	else if (Op == TEXT("tab"))
	{
		CycleChannel(1);
	}
	else if (Op.StartsWith(TEXT("chan:")))
	{
		SelectChannel(ParseChannelName(Op.Mid(5), CurrentChannel));
	}
	else if (Op.StartsWith(TEXT("send:")) || Op.StartsWith(TEXT("burst:")))
	{
		const bool bBurst = Op.StartsWith(TEXT("burst:"));
		FString Rest = Op.Mid(bBurst ? 6 : 5);
		FString ChannelStr, Target, Text;
		int32 FirstColon = INDEX_NONE;
		if (Rest.FindChar(TEXT(':'), FirstColon))
		{
			ChannelStr = Rest.Left(FirstColon);
			Rest = Rest.Mid(FirstColon + 1);
			int32 SecondColon = INDEX_NONE;
			if (Rest.FindChar(TEXT(':'), SecondColon))
			{
				Target = Rest.Left(SecondColon);
				Text = Rest.Mid(SecondColon + 1);
			}
			else
			{
				Text = Rest;
			}
		}
		else
		{
			ChannelStr = Rest;
		}
		const EExoChatChannel Channel = ParseChannelName(ChannelStr, EExoChatChannel::Global);
		if (Chat)
		{
			Chat->SendChat(Channel, Text, Target);
			if (bBurst)
			{
				// Second send in the same frame must be dropped by the 0.45 s rate limit.
				Chat->SendChat(Channel, Text, Target);
			}
		}
	}
	else if (Op.StartsWith(TEXT("notice:")))
	{
		if (Chat)
		{
			Chat->AddLocalNotice(Op.Mid(7));
		}
	}
	else if (Op == TEXT("count"))
	{
		if (Chat)
		{
			UE_LOG(LogExoHud, Log, TEXT("QA chat history count = %d"), Chat->GetHistory().Num());
		}
	}
	else if (Op.StartsWith(TEXT("build:")))
	{
		if (UExoBuildComponent* Build = PC ? PC->GetBuildSystem() : nullptr)
		{
			const FString Arg = Op.Mid(6);
			if (Arg.Equals(TEXT("off"), ESearchCase::IgnoreCase))
			{
				Build->ExitBuildMode();
			}
			else if (!Arg.IsEmpty())
			{
				Build->EnterBuildMode(FName(*Arg));
			}
		}
	}
	else if (Op.StartsWith(TEXT("lang:")))
	{
		ExoLoc::SetLanguage(Op.Mid(5).Equals(TEXT("en"), ESearchCase::IgnoreCase) ? EExoLanguage::English : EExoLanguage::Russian);
	}
	else if (Op.StartsWith(TEXT("wait:")))
	{
		// Delays the next step (e.g. to leave time for externally injected key/typing input or a screenshot).
		QANextRealTime += FMath::Clamp(FCString::Atof(*Op.Mid(5)), 0.0f, 600.0f);
	}
	else if (Op.StartsWith(TEXT("mark:")))
	{
		// No-op marker: TickQA logs "QA op 'mark:<name>'" after this returns, which external drivers watch for.
	}
	Invalidate(EInvalidateWidgetReason::Paint);
}

// ============================================================================ Stage 5.6 follow-up: floating player nametags
// Painted inside the HUD pipeline (after hotbar / prompts / build panel, under the chat panel) while the HUD is visible.
// Works on the listen host AND on clients: remote APlayerControllers only replicate to their own connection
// (APlayerController::IsNetRelevantFor) so players are enumerated through AGameStateBase::PlayerArray (replicated to
// everyone) and each player's pawn comes from APlayerState::GetPawn(); the controller (and its UExoProfileComponent) is
// looked up when it exists locally (listen host / standalone), otherwise the replicated PlayerState name is used.
namespace ExoHudPrivate
{
	constexpr int32 NameTagMaxChars = 28;
	constexpr float NameTagHeadClearanceCm = 28.0f; // gap between the top of the capsule and the tag anchor
	constexpr float NameTagFallbackHalfHeightCm = 90.0f;
	constexpr float NameTagNearFadeStartCm = 1200.0f; // full size within 12 m, shrinking to 80% at the max distance
	constexpr float NameTagMinDistScale = 0.80f;
	constexpr int32 NameTagMaxDrawn = 32;

	struct FNameTagDraw
	{
		FString Name;
		FLinearColor Accent = FLinearColor(1.0f, 0.43f, 0.06f, 1.0f);
		FVector2D Screen = FVector2D::ZeroVector;
		float DistCm = 0.0f;
		float Alpha = 1.0f;
		float DistScale = 1.0f;
	};

	/**
	 * Picks the nametag text for another player (sanitising lives in Core/ExoDisplayName.h, shared with the name sync).
	 *  1. Replicated APlayerState name when it is a real nickname (not empty and not the engine placeholder "Player<N>").
	 *     AExoPlayerController::Server_SetDisplayName writes the owner's chosen nickname into PlayerState->SetPlayerName
	 *     on the server and PlayerNamePrivate replicates to every connection, so the listen host and all clients agree.
	 *  2. Placeholder / empty PlayerState name (player never chose a nickname, or the sync has not arrived yet): fall back
	 *     to the profile-name heuristic when the remote controller exists locally (listen host) — a personalised profile
	 *     name that is neither the "Выживший"/"Survivor" placeholder nor identical to the local player's own name (the
	 *     server-side profile of a remote PC loads the host's shared profile.exop, so that name would be the host's own).
	 *  3. Last resort: localised "Игрок N" / "Player N" from the replicated PlayerState id.
	 */
	void ResolveNameTag(const APlayerState* PS, const AExoPlayerController* OtherPC, const FString& LocalProfileName, FString& OutName, FLinearColor& OutAccent)
	{
		OutName.Reset();
		const int32 PlayerId = FMath::Max(0, PS ? PS->GetPlayerId() : 0);
		// Stable per-player accent colour derived from the replicated PlayerState id (0 = orange, then cyan/green/...).
		OutAccent = ExoUI::AccentForIndex(static_cast<uint8>(PlayerId % 6));

		const FString PSName = ExoNameTag::SanitizeDisplayName(PS ? PS->GetPlayerName() : FString(), NameTagMaxChars);
		if (!PSName.IsEmpty() && !ExoNameTag::IsPlaceholderName(PSName))
		{
			OutName = PSName;
			return;
		}
		if (OtherPC)
		{
			if (const UExoProfileComponent* Prof = OtherPC->GetProfile())
			{
				const FString ProfName = ExoNameTag::SanitizeDisplayName(Prof->GetEffectiveName(), NameTagMaxChars);
				if (!ProfName.IsEmpty() && !ExoNameTag::IsDefaultProfileName(ProfName) && !ProfName.Equals(LocalProfileName, ESearchCase::IgnoreCase))
				{
					OutName = ProfName;
					OutAccent = ExoUI::AccentForIndex(Prof->AccentIndex);
					return;
				}
			}
		}
		OutName = FString::Printf(TEXT("%s %d"), *EXOLOC("Игрок", "Player"), PlayerId);
	}

	void PaintNameTags(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, const AExoPlayerController* PC)
	{
		if (GExoUINameTags == 0 || !PC)
		{
			return;
		}
		UWorld* World = PC->GetWorld();
		if (!World || World->GetNetMode() == NM_DedicatedServer)
		{
			return;
		}
		AGameStateBase* GameState = World->GetGameState();
		if (!GameState || GameState->PlayerArray.Num() <= 1)
		{
			return; // standalone / nobody else connected: nothing to draw
		}

		const float MaxDist = FMath::Clamp(GExoUINameTagDistance, 500.0f, 100000.0f);
		const float FadeStartDist = MaxDist * 0.7f; // default 3500..5000 cm

		FVector ViewLoc = FVector::ZeroVector;
		FRotator ViewRot = FRotator::ZeroRotator;
		PC->GetPlayerViewPoint(ViewLoc, ViewRot);

		const APlayerState* LocalPS = PC->PlayerState;
		const APawn* LocalPawn = PC->GetPawn();
		FString LocalProfileName;
		if (const UExoProfileComponent* LocalProf = PC->GetProfile())
		{
			LocalProfileName = LocalProf->GetEffectiveName();
		}

		TArray<FNameTagDraw> Tags;
		for (APlayerState* PS : GameState->PlayerArray)
		{
			if (!PS || PS == LocalPS)
			{
				continue;
			}
			APawn* Pawn = PS->GetPawn();
			if (!IsValid(Pawn) || Pawn == LocalPawn || Pawn->IsHidden())
			{
				continue;
			}
			if (const AExoPlayerCharacter* ExoChar = Cast<AExoPlayerCharacter>(Pawn))
			{
				if (ExoChar->IsDeadState())
				{
					continue;
				}
			}

			// Remote controller (profile name / accent / authoritative dead flag) exists only where the PC is local to this
			// machine: on the listen host for every client, and on clients only for the local player (already skipped).
			const AExoPlayerController* OtherPC = nullptr;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				const AExoPlayerController* Candidate = Cast<AExoPlayerController>(It->Get());
				if (Candidate && Candidate != PC && !Candidate->IsLocalController() && Candidate->PlayerState == PS)
				{
					OtherPC = Candidate;
					break;
				}
			}
			if (OtherPC && OtherPC->IsDead())
			{
				continue; // authoritative dead flag on the listen host (mirrored to the owner only, so not usable on clients)
			}

			// Anchor above the head: capsule half height + clearance.
			float HalfHeight = NameTagFallbackHalfHeightCm;
			if (const ACharacter* Char = Cast<ACharacter>(Pawn))
			{
				if (const UCapsuleComponent* Capsule = Char->GetCapsuleComponent())
				{
					HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
				}
			}
			const FVector Head = Pawn->GetActorLocation() + FVector(0.0f, 0.0f, HalfHeight + NameTagHeadClearanceCm);
			const float DistCm = static_cast<float>(FVector::Dist(ViewLoc, Head));
			if (DistCm > MaxDist)
			{
				continue;
			}

			// Project through the local player's own camera/viewport; false behind the camera or with no local player.
			FVector2D Screen;
			if (!PC->ProjectWorldLocationToScreen(Head, Screen, true))
			{
				continue;
			}
			if (Screen.X < 0.0f || Screen.X > W || Screen.Y < 0.0f || Screen.Y > H)
			{
				continue; // outside the viewport
			}

			FNameTagDraw& Tag = Tags.AddDefaulted_GetRef();
			ResolveNameTag(PS, OtherPC, LocalProfileName, Tag.Name, Tag.Accent);
			Tag.Screen = Screen;
			Tag.DistCm = DistCm;
			Tag.Alpha = (MaxDist > FadeStartDist) ? Clamp01((MaxDist - DistCm) / (MaxDist - FadeStartDist)) : 1.0f;
			const float ScaleT = Clamp01((DistCm - NameTagNearFadeStartCm) / FMath::Max(1.0f, MaxDist - NameTagNearFadeStartCm));
			Tag.DistScale = FMath::Lerp(1.0f, NameTagMinDistScale, ScaleT);
		}
		if (Tags.Num() == 0)
		{
			return;
		}

		// Far -> near so the closest player's tag is drawn on top when tags overlap.
		Tags.Sort([](const FNameTagDraw& A, const FNameTagDraw& B) { return A.DistCm > B.DistCm; });

		const int32 NumDrawn = FMath::Min(Tags.Num(), NameTagMaxDrawn);
		for (int32 i = 0; i < NumDrawn; ++i)
		{
			const FNameTagDraw& Tag = Tags[i];
			const float A = Clamp01(Tag.Alpha);
			if (A <= 0.01f)
			{
				continue;
			}
			const float DS = Tag.DistScale;

			// Dark-glass pill: accent bar on the left + white semibold name, thin border, soft shadow.
			const float FontPx = 13.5f * S * DS;
			const FVector2D TextSize = ExoUI::MeasureText(Tag.Name, FontPx, true);
			const float PadL = 11.0f * S * DS; // also offsets the accent bar from the left edge
			const float PadR = 12.0f * S * DS;
			const float BarW = 3.0f * S * DS;
			const float Gap = 7.0f * S * DS;
			const float PillH = FMath::Max(TextSize.Y + 11.0f * S * DS, 26.0f * S * DS);
			const float PillW = PadL + BarW + Gap + TextSize.X + PadR;
			const float Radius = FMath::Min(11.0f * S * DS, PillH * 0.5f);

			// Pixel-snapped placement above the head, clamped so the whole pill stays inside the viewport near edges.
			const float Margin = 4.0f * S;
			const float RawX = FMath::RoundToFloat(Tag.Screen.X - PillW * 0.5f);
			const float RawY = FMath::RoundToFloat(Tag.Screen.Y - PillH - 6.0f * S * DS);
			const float X = FMath::Clamp(RawX, Margin, FMath::Max(Margin, W - PillW - Margin));
			const float Y = FMath::Clamp(RawY, Margin, FMath::Max(Margin, H - PillH - Margin));

			ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(X, Y), FVector2D(PillW, PillH), Radius, 6.0f * S * DS, 0.30f * A);
			ExoUI::DrawRounded(Out, LB, Geo, FVector2D(X, Y), FVector2D(PillW, PillH), Radius,
				Fade(FLinearColor(0.045f, 0.050f, 0.060f, 0.82f), A), Fade(ExoUI::ColBorder, A), 1.0f * S);

			const float BarH = FMath::Max(6.0f * S, PillH - 12.0f * S * DS);
			const float BarX = FMath::RoundToFloat(X + PadL);
			const float BarY = FMath::RoundToFloat(Y + (PillH - BarH) * 0.5f);
			ExoUI::DrawRounded(Out, LT, Geo, FVector2D(BarX, BarY), FVector2D(BarW, BarH), BarW * 0.5f, Fade(Tag.Accent, A));

			const float TextX = FMath::RoundToFloat(X + PadL + BarW + Gap);
			const float TextY = FMath::RoundToFloat(Y + (PillH - TextSize.Y) * 0.5f);
			ExoUI::DrawText(Out, LT, Geo, FVector2D(TextX, TextY), Tag.Name, FontPx, Fade(ExoUI::ColText, A), true, 0.0f, false);
		}
	}
}

// ============================================================================ paint
int32 SExoHud::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	UExoUISubsystem* U = UI.Get();
	if (!U || !U->IsHudVisible())
	{
		return LayerId;
	}
	AExoPlayerController* PC = U->GetExoPC();
	if (!PC)
	{
		return LayerId;
	}
	const bool bChatOpen = U->IsChatInputOpen();
	if (PC->IsHudHidden() && !bChatOpen)
	{
		return LayerId;
	}

	const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	const float W = LocalSize.X;
	const float H = LocalSize.Y;
	const float S = FMath::Max(0.1f, ExoUI::Scale(LocalSize));
	const int32 LB = LayerId + 1; // panels / shapes
	const int32 LT = LayerId + 2; // icons / text

	PaintCompass(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, PC);
	PaintNetworkPill(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, PC, U);
	PaintPickupFeed(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H, U);
	PaintStats(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, PC);
	PaintHotbar(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H, PC);
	PaintSeatedHint(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H, PC, U);
	PaintInteractionPrompt(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H);
	PaintProgressBar(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H);
	PaintBuildPanel(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H, PC);
	PaintNameTags(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H, PC);
	PaintChat(OutDrawElements, LayerId, LB, LT, AllottedGeometry, S, W, H, PC, U, bChatOpen);

	return LT + 1;
}

// ---------------------------------------------------------------------------- compass
void SExoHud::PaintCompass(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, AExoPlayerController* PC) const
{
	const FVector2D C(90.0f * S, 90.0f * S);
	const float R = 56.0f * S;

	// Dark translucent disc with a thin border.
	ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(C.X - R, C.Y - R), FVector2D(R * 2.0f, R * 2.0f), R, 9.0f * S, 0.30f);
	ExoUI::DrawCircle(Out, LB, Geo, C, R, FLinearColor(0.028f, 0.032f, 0.042f, 0.72f), FLinearColor(1.0f, 1.0f, 1.0f, 0.18f), 1.2f * S);

	const float Heading = SmoothedHeading; // degrees clockwise from North shown at the top of the ring

	// Ticks every 22.5 degrees; cardinal ticks are longest.
	for (int32 i = 0; i < 16; ++i)
	{
		const float Bearing = i * 22.5f;
		const float Theta = FMath::DegreesToRadians(Bearing - Heading);
		const FVector2D Dir(FMath::Sin(Theta), -FMath::Cos(Theta));
		const bool bCardinal = (i % 4) == 0;
		const bool bInter = (i % 2) == 0; // 45-degree points (i = 2, 6, 10, 14)
		const float Inner = R - (bCardinal ? 10.0f * S : (bInter ? 7.0f * S : 4.5f * S));
		const float Outer = R - 2.0f * S;
		const FLinearColor TickColor = bCardinal ? FLinearColor(1.0f, 1.0f, 1.0f, 0.88f)
			: (bInter ? FLinearColor(1.0f, 1.0f, 1.0f, 0.55f) : FLinearColor(1.0f, 1.0f, 1.0f, 0.30f));
		ExoUI::DrawLine(Out, LT, Geo, C + Dir * Inner, C + Dir * Outer, TickColor, (bCardinal ? 1.7f : 1.1f) * S);
	}

	// Cardinal + intercardinal labels (localized: С/В/Ю/З + СВ/... in Russian, N/E/S/W + NE/... in English).
	struct FCompassLabel { float Bearing; const TCHAR* Ru; const TCHAR* En; bool bCardinal; };
	static const FCompassLabel Labels[8] =
	{
		{ 0.0f,   TEXT("С"),  TEXT("N"),  true  },
		{ 45.0f,  TEXT("СВ"), TEXT("NE"), false },
		{ 90.0f,  TEXT("В"),  TEXT("E"),  true  },
		{ 135.0f, TEXT("ЮВ"), TEXT("SE"), false },
		{ 180.0f, TEXT("Ю"),  TEXT("S"),  true  },
		{ 225.0f, TEXT("ЮЗ"), TEXT("SW"), false },
		{ 270.0f, TEXT("З"),  TEXT("W"),  true  },
		{ 315.0f, TEXT("СЗ"), TEXT("NW"), false },
	};
	for (const FCompassLabel& Label : Labels)
	{
		const float Theta = FMath::DegreesToRadians(Label.Bearing - Heading);
		const float LabelR = R - (Label.bCardinal ? 19.5f * S : 18.0f * S);
		const FVector2D Pos = C + FVector2D(FMath::Sin(Theta), -FMath::Cos(Theta)) * LabelR;
		const FString Text = ExoLoc::Tr(Label.Ru, Label.En);
		const float FontPx = (Label.bCardinal ? 10.8f : 7.6f) * S;
		const FLinearColor Color = Label.bCardinal ? FLinearColor(0.96f, 0.96f, 0.97f, 0.96f) : FLinearColor(0.68f, 0.70f, 0.74f, 0.88f);
		DrawTextCenteredY(Out, LT, Geo, Pos.X, Pos.Y, Text, FontPx, Color, Label.bCardinal, 0.5f, false);
	}

	// Orange view-direction marker at the center, pointing up (outward from the ring top).
	{
		const float TopY = -7.5f * S;
		const float BotY = 5.0f * S;
		const float HalfW = 5.6f * S;
		const int32 Strokes = 8;
		const float StrokeThickness = (BotY - TopY) / Strokes + 0.7f * S;
		for (int32 k = 0; k < Strokes; ++k)
		{
			const float T = (k + 0.5f) / Strokes;
			const float Y = C.Y + FMath::Lerp(TopY, BotY, T);
			const float HW = HalfW * T;
			ExoUI::DrawLine(Out, LT + 1, Geo, FVector2D(C.X - HW, Y), FVector2D(C.X + HW, Y), ExoUI::ColAccent, StrokeThickness);
		}
	}
}

// ---------------------------------------------------------------------------- network pill
void SExoHud::PaintNetworkPill(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, AExoPlayerController* PC, UExoUISubsystem* U) const
{
	UWorld* World = PC->GetWorld();
	if (!World)
	{
		return;
	}

	const ENetMode NetMode = World->GetNetMode();
	const AGameStateBase* GameState = World->GetGameState();
	const int32 PlayerCount = GameState ? GameState->PlayerArray.Num() : 0;

	FString Text;
	FLinearColor DotColor = ExoUI::ColGreen;
	FName IconId(TEXT("wifi"));

	switch (NetMode)
	{
	case NM_Standalone:
		Text = EXOLOC("Локально", "Local");
		DotColor = ExoUI::ColGreen;
		IconId = TEXT("wifi");
		break;

	case NM_DedicatedServer:
		Text = EXOLOC("Сервер", "Server");
		DotColor = ExoUI::ColGreen;
		IconId = TEXT("wifi");
		break;

	case NM_ListenServer:
		Text = FString::Printf(TEXT("%s · %d"), *EXOLOC("Хост", "Host"), PlayerCount);
		DotColor = PlayerCount > 0 ? ExoUI::ColGreen : FLinearColor(1.0f, 0.68f, 0.18f, 1.0f);
		IconId = TEXT("wifi");
		break;

	case NM_Client:
	default:
	{
		// PlayerState exists once the server has replicated our login; before that we are still connecting.
		if (PC->PlayerState == nullptr)
		{
			Text = EXOLOC("Подключение…", "Connecting…");
			DotColor = FLinearColor(1.0f, 0.68f, 0.18f, 1.0f);
			IconId = TEXT("signal");
		}
		else if (U->GetWorldManager() != nullptr && U->GetWorldManager()->IsWorldReady())
		{
			Text = FString::Printf(TEXT("%s · %d"), *EXOLOC("В сети", "Online"), PlayerCount);
			int32 PingMs = FMath::RoundToInt(PC->GetPingSeconds() * 1000.0f);
			if (PingMs <= 0 && PC->PlayerState)
			{
				// APlayerState::GetPingInMilliseconds() reports seconds despite its name.
				PingMs = FMath::RoundToInt(PC->PlayerState->GetPingInMilliseconds() * 1000.0f);
			}
			if (PingMs > 0)
			{
				Text += FString::Printf(TEXT(" · %d %s"), PingMs, *EXOLOC("мс", "ms"));
			}
			DotColor = ExoUI::ColGreen;
			IconId = TEXT("wifi");
		}
		else
		{
			Text = EXOLOC("Нет соединения", "No connection");
			DotColor = ExoUI::ColRed;
			IconId = TEXT("wifi");
		}
		break;
	}
	}

	const float FontPx = 12.0f * S;
	const float TextW = ExoUI::MeasureText(Text, FontPx, false).X;
	const float PillH = 34.0f * S;
	const float PadL = 12.0f * S;
	const float PadR = 14.0f * S;
	const float DotD = 7.0f * S;
	const float IconSize = 15.0f * S;
	const float Gap1 = 7.0f * S;
	const float Gap2 = 6.0f * S;
	const float PillW = PadL + DotD + Gap1 + IconSize + Gap2 + TextW + PadR;
	const FVector2D Pos(160.0f * S, 20.0f * S);
	const float CY = Pos.Y + PillH * 0.5f;

	ExoUI::DrawShadow(Out, LayerId, Geo, Pos, FVector2D(PillW, PillH), PillH * 0.5f, 8.0f * S, 0.30f);
	ExoUI::DrawRounded(Out, LB, Geo, Pos, FVector2D(PillW, PillH), PillH * 0.5f, FLinearColor(0.045f, 0.050f, 0.062f, 0.82f), FLinearColor(1.0f, 1.0f, 1.0f, 0.10f), 1.0f * S);

	const float DotCX = Pos.X + PadL + DotD * 0.5f;
	ExoUI::DrawCircle(Out, LT, Geo, FVector2D(DotCX, CY), DotD * 0.5f, DotColor);
	const float IconCX = Pos.X + PadL + DotD + Gap1 + IconSize * 0.5f;
	ExoUI::DrawIcon(Out, LT, Geo, FVector2D(IconCX, CY), IconSize, IconId, FLinearColor(0.96f, 0.96f, 0.97f, 0.92f), 1.6f * S);
	const float TextX = Pos.X + PadL + DotD + Gap1 + IconSize + Gap2;
	DrawTextCenteredY(Out, LT, Geo, TextX, CY, Text, FontPx, ExoUI::ColText, false, 0.0f, false);
}

// ---------------------------------------------------------------------------- Stage 5.5 pickup feed (top centre)
void SExoHud::PaintPickupFeed(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, UExoUISubsystem* U) const
{
	if (!U || !U->HasActivePickupFeed())
	{
		return;
	}
	const TArray<FExoPickupFeedEntry>& Feed = U->GetPickupFeed();
	if (Feed.Num() == 0)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	const float RowH = 36.0f * S;
	const float Gap = 6.0f * S;
	const float TopY = 24.0f * S; // top-centre: clear of the compass (top-left) and the network pill
	const float IconSize = 23.0f * S;
	const float CountFont = 13.5f * S;
	const float NameFont = 12.5f * S;
	const float PadL = 10.0f * S;
	const float PadR = 15.0f * S;
	const float AccentW = 3.5f * S;
	const float FadeInSeconds = 0.15f;
	const float HoldSeconds = 2.6f;
	const float FadeOutSeconds = 0.35f;

	int32 Row = 0;
	for (const FExoPickupFeedEntry& E : Feed)
	{
		const float SinceAdd = static_cast<float>(Now - E.LastAddedTime);
		if (SinceAdd > HoldSeconds + FadeOutSeconds)
		{
			continue;
		}
		const float SinceFirst = static_cast<float>(Now - E.FirstAddedTime);
		const float AlphaIn = Clamp01(SinceFirst / FadeInSeconds);
		const float AlphaOut = (SinceAdd <= HoldSeconds) ? 1.0f : Clamp01(1.0f - (SinceAdd - HoldSeconds) / FadeOutSeconds);
		const float A = FMath::Min(AlphaIn, AlphaOut);
		if (A <= 0.01f)
		{
			continue;
		}

		const FExoItemDef* Def = ExoItems::Find(E.ItemId);
		const FString Name = ExoItems::DisplayName(E.ItemId);
		const FName IconId = Def ? Def->IconId : FName(TEXT("misc"));
		const FLinearColor Tint = Def ? Def->Tint : FLinearColor::White;
		const FString CountStr = FString::Printf(TEXT("+%d"), E.Count);
		const FVector2D CountTS = ExoUI::MeasureText(CountStr, CountFont, true);
		const FVector2D NameTS = ExoUI::MeasureText(Name, NameFont, false);
		const float ContentW = IconSize + 7.0f * S + CountTS.X + 8.0f * S + NameTS.X;
		const float PillW = AccentW + PadL + ContentW + PadR;
		const float Slide = (1.0f - AlphaIn) * -10.0f * S; // slides down into place while fading in
		const float X = (W - PillW) * 0.5f;
		const float Y = TopY + Row * (RowH + Gap) + Slide;
		++Row;

		ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(X, Y), FVector2D(PillW, RowH), RowH * 0.5f, 8.0f * S, 0.28f * A);
		ExoUI::DrawRounded(Out, LB, Geo, FVector2D(X, Y), FVector2D(PillW, RowH), RowH * 0.5f,
			FLinearColor(0.040f, 0.046f, 0.058f, 0.84f * A), FLinearColor(1.0f, 0.62f, 0.25f, 0.30f * A), 1.0f * S);
		ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(X + 3.0f * S, Y + RowH * 0.27f), FVector2D(AccentW, RowH * 0.46f), AccentW * 0.5f,
			FLinearColor(1.0f, 0.43f, 0.06f, 0.95f * A));

		const float CY = Y + RowH * 0.5f;
		float CurX = X + AccentW + PadL;
		ExoUI::DrawItemIcon(Out, LT, Geo, FVector2D(CurX + IconSize * 0.5f, CY), IconSize, IconId, Tint, A);
		CurX += IconSize + 7.0f * S;
		DrawTextCenteredY(Out, LT, Geo, CurX, CY, CountStr, CountFont, FLinearColor(1.0f, 0.58f, 0.20f, A), true, 0.0f, true);
		CurX += CountTS.X + 8.0f * S;
		DrawTextCenteredY(Out, LT, Geo, CurX, CY, Name, NameFont, FLinearColor(0.97f, 0.97f, 0.98f, A), false, 0.0f, true);
	}
}

// ---------------------------------------------------------------------------- stats (health / water / energy)
void SExoHud::PaintStats(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, AExoPlayerController* PC) const
{
	const UExoProfileComponent* Profile = PC->GetProfile();
	if (!Profile)
	{
		return;
	}

	struct FStatRow { FName Icon; FLinearColor Color; float Value01; float Value; };
	const FStatRow Rows[3] =
	{
		{ FName(TEXT("heart")), ExoUI::ColRed,       Profile->GetHealth01(), Profile->Health },
		{ FName(TEXT("drop")),  ExoUI::ColCyan,      Profile->GetWater01(),  Profile->Water  },
		{ FName(TEXT("bolt")),  ExoUI::ColStatOrange, Profile->GetEnergy01(), Profile->Energy },
	};

	const float SX = 22.0f * S;
	const float SY = 158.0f * S;
	const float RowH = 21.0f * S;
	const float IconSize = 15.0f * S;
	const float BarW = 92.0f * S;
	const float BarH = 5.0f * S;
	const float BarX = SX + 24.0f * S;
	const float NumFont = 11.5f * S;
	const float NumX = BarX + BarW + 9.0f * S;

	// Subtle translucent backing for legibility over bright sky / water.
	ExoUI::DrawRounded(Out, LB, Geo, FVector2D(SX - 9.0f * S, SY - 7.0f * S), FVector2D(160.0f * S, RowH * 3.0f + 8.0f * S), 12.0f * S, FLinearColor(0.028f, 0.032f, 0.042f, 0.40f), FLinearColor(1.0f, 1.0f, 1.0f, 0.07f), 1.0f * S);

	for (int32 i = 0; i < 3; ++i)
	{
		const FStatRow& Row = Rows[i];
		const float CY = SY + i * RowH + 7.0f * S;

		ExoUI::DrawIcon(Out, LT, Geo, FVector2D(SX + 8.0f * S, CY), IconSize, Row.Icon, Row.Color, 1.6f * S);

		const FVector2D BarPos(BarX, CY - BarH * 0.5f);
		ExoUI::DrawRounded(Out, LT, Geo, BarPos, FVector2D(BarW, BarH), BarH * 0.5f, FLinearColor(1.0f, 1.0f, 1.0f, 0.14f));
		const float FillW = BarW * Clamp01(Row.Value01);
		if (FillW > 0.75f * S)
		{
			const float DrawW = FMath::Max(FillW, BarH);
			ExoUI::DrawRounded(Out, LT, Geo, BarPos, FVector2D(DrawW, BarH), BarH * 0.5f, Row.Color);
		}

		const FString ValueText = FString::FromInt(FMath::RoundToInt(Row.Value));
		DrawTextCenteredY(Out, LT, Geo, NumX, CY, ValueText, NumFont, ExoUI::ColText, true, 0.0f, true);
	}
}

// ---------------------------------------------------------------------------- interaction prompt
void SExoHud::PaintInteractionPrompt(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H) const
{
	if (PromptAlpha <= 0.01f || PromptAction.IsEmpty())
	{
		LastPromptTopY = -1.0f; // progress bar falls back to its default anchor above the hotbar
		return;
	}
	const float A = Clamp01(PromptAlpha);

	const float KeyFont = 11.5f * S;
	const float ActionFont = 13.5f * S;
	const float TargetFont = 10.5f * S;
	const float SubFont = 9.5f * S;

	const FVector2D KeyTS = ExoUI::MeasureText(PromptKey, KeyFont, true);
	const FVector2D ActTS = ExoUI::MeasureText(PromptAction, ActionFont, true);
	const FVector2D TgtTS = PromptTarget.IsEmpty() ? FVector2D::ZeroVector : ExoUI::MeasureText(PromptTarget, TargetFont, false);
	const FVector2D SubTS = PromptSub.IsEmpty() ? FVector2D::ZeroVector : ExoUI::MeasureText(PromptSub, SubFont, false);

	const float KeyH = 28.0f * S;
	const float KeyW = FMath::Max(KeyH, KeyTS.X + 16.0f * S);
	const float Gap = 10.0f * S;
	const float PadX = 14.0f * S;
	const float PadY = 10.0f * S;
	const float TopLineH = FMath::Max(KeyH, ActTS.Y);
	const float TextW = FMath::Max(ActTS.X, FMath::Max(TgtTS.X, SubTS.X));
	const float PillW = PadX + KeyW + Gap + TextW + PadX;
	float PillH = PadY + TopLineH + PadY;
	if (!PromptTarget.IsEmpty())
	{
		PillH += 2.0f * S + TgtTS.Y;
	}
	if (!PromptSub.IsEmpty())
	{
		PillH += 1.0f * S + SubTS.Y;
	}

	const float X = (W - PillW) * 0.5f;
	const float BottomY = H - 160.0f * S;
	const float Y = BottomY - PillH;
	LastPromptTopY = Y; // the progress bar is anchored 12·S above this line (no overlap with the prompt pill)

	ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(X, Y), FVector2D(PillW, PillH), 10.0f * S, 10.0f * S, 0.35f * A);
	ExoUI::DrawRounded(Out, LB, Geo, FVector2D(X, Y), FVector2D(PillW, PillH), 10.0f * S, Fade(FLinearColor(0.045f, 0.050f, 0.060f, 0.86f), A), Fade(ExoUI::ColBorder, A), 1.0f * S);

	// Key badge.
	const float KeyX = X + PadX;
	const float KeyY = Y + PadY + (TopLineH - KeyH) * 0.5f;
	ExoUI::DrawRounded(Out, LT, Geo, FVector2D(KeyX, KeyY), FVector2D(KeyW, KeyH), 6.0f * S, Fade(FLinearColor(1.0f, 1.0f, 1.0f, 0.10f), A), Fade(FLinearColor(1.0f, 1.0f, 1.0f, 0.42f), A), 1.2f * S);
	DrawTextCenteredY(Out, LT, Geo, KeyX + KeyW * 0.5f, KeyY + KeyH * 0.5f, PromptKey, KeyFont, Fade(ExoUI::ColText, A), true, 0.5f, false);

	// Action + target (+ optional sub line).
	const float TX = KeyX + KeyW + Gap;
	float TY = Y + PadY + (TopLineH - ActTS.Y) * 0.5f;
	ExoUI::DrawText(Out, LT, Geo, FVector2D(TX, TY), PromptAction, ActionFont, Fade(ExoUI::ColText, A), true, 0.0f, false);
	TY = Y + PadY + TopLineH + 2.0f * S;
	if (!PromptTarget.IsEmpty())
	{
		ExoUI::DrawText(Out, LT, Geo, FVector2D(TX, TY), PromptTarget, TargetFont, Fade(ExoUI::ColTextDim, A), false, 0.0f, false);
		TY += TgtTS.Y + 1.0f * S;
	}
	if (!PromptSub.IsEmpty())
	{
		ExoUI::DrawText(Out, LT, Geo, FVector2D(TX, TY), PromptSub, SubFont, Fade(ExoUI::ColTextFaint, A), false, 0.0f, false);
	}
}

// ---------------------------------------------------------------------------- Stage 5.1 progress bar
// Compact dark-glass pill: label (left) + NN% (right) on top, 220·S × 7·S rounded track below with an orange fill
// (red when the tree is below 30% health). Sits 12·S above the interaction prompt pill when a prompt is visible (so the
// two never overlap regardless of prompt height), otherwise above the hotbar at H-200·S. Fades in/out over ~0.15 s.
void SExoHud::PaintProgressBar(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H) const
{
	// Note: the fade-out keeps painting the last stored label/value (bBarValid is already false by then).
	if (BarAlpha <= 0.01f)
	{
		return;
	}
	const float A = Clamp01(BarAlpha);
	const float Value = Clamp01(BarValue);

	const float PillW = 244.0f * S;
	const float PadX = 12.0f * S;
	const float TrackW = PillW - PadX * 2.0f; // 220·S
	const float TrackH = 7.0f * S;
	const float LabelFont = 13.0f * S;
	const float PctFont = 13.0f * S;
	const float RowH = 17.0f * S;
	const float PadY = 10.0f * S;
	const float Gap = 6.0f * S;
	const float PillH = PadY + RowH + Gap + TrackH + PadY;

	const float X = (W - PillW) * 0.5f;
	const float AnchorBottom = (LastPromptTopY > 0.0f) ? (LastPromptTopY - 12.0f * S) : (H - 200.0f * S);
	const float Y = AnchorBottom - PillH;
	const FLinearColor Glass(0.045f, 0.050f, 0.060f, 0.90f * A);

	ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(X, Y), FVector2D(PillW, PillH), 12.0f * S, 10.0f * S, 0.38f * A);
	ExoUI::DrawRounded(Out, LB, Geo, FVector2D(X, Y), FVector2D(PillW, PillH), 12.0f * S, Glass, Fade(ExoUI::ColBorder, A), 1.0f * S);

	// Label (left, bold, shadowed for readability) + NN% (right, bold, accent / red when low).
	const float RowCy = Y + PadY + RowH * 0.5f;
	const int32 PctInt = FMath::Clamp(FMath::RoundToInt(Value * 100.0f), 0, 100);
	const FString PctText = FString::Printf(TEXT("%d%%"), PctInt);
	const float LabelMaxW = FMath::Max(20.0f * S, TrackW - 64.0f * S);
	const FString ShownLabel = ExoUI::Ellipsize(BarLabel, LabelFont, true, LabelMaxW);
	ExoUI::DrawText(Out, LT, Geo, FVector2D(X + PadX, RowCy - ExoUI::MeasureText(ShownLabel, LabelFont, true).Y * 0.5f), ShownLabel, LabelFont,
		Fade(ExoUI::ColText, A), true, 0.0f, true);
	const FLinearColor PctCol = bBarDanger ? Fade(ExoUI::ColRed, A) : Fade(ExoUI::ColAccentHi, A);
	ExoUI::DrawText(Out, LT, Geo, FVector2D(X + PadX + TrackW, RowCy - ExoUI::MeasureText(PctText, PctFont, true).Y * 0.5f), PctText, PctFont,
		PctCol, true, 1.0f, true);

	// Track (dark glass groove) + fill (horizontal gradient rounded pill).
	const float TrackX = X + PadX;
	const float TrackY = Y + PadY + RowH + Gap;
	ExoUI::DrawRounded(Out, LB, Geo, FVector2D(TrackX, TrackY), FVector2D(TrackW, TrackH), TrackH * 0.5f,
		FLinearColor(1.0f, 1.0f, 1.0f, 0.13f * A), FLinearColor(1.0f, 1.0f, 1.0f, 0.12f * A), 1.0f * S);
	if (Value > 0.001f)
	{
		const float FillW = FMath::Clamp(TrackW * Value, TrackH, TrackW);
		const FLinearColor FillL = bBarDanger ? FLinearColor(1.0f, 0.38f, 0.30f, A) : FLinearColor(ExoUI::ColAccentHi.R, ExoUI::ColAccentHi.G, ExoUI::ColAccentHi.B, A);
		const FLinearColor FillR = bBarDanger ? FLinearColor(0.86f, 0.18f, 0.16f, A) : FLinearColor(ExoUI::ColAccent.R, ExoUI::ColAccent.G, ExoUI::ColAccent.B, A);
		ExoUI::DrawGradient(Out, LB + 1, Geo, FVector2D(TrackX, TrackY), FVector2D(FillW, TrackH), FillL, FillR, false, TrackH * 0.5f);
		// Thin glossy highlight along the top of the fill.
		if (FillW > TrackH * 1.5f)
		{
			ExoUI::DrawRounded(Out, LT, Geo, FVector2D(TrackX + TrackH * 0.6f, TrackY + 1.3f * S), FVector2D(FillW - TrackH * 1.2f, 1.6f * S), 0.8f * S,
				FLinearColor(1.0f, 1.0f, 1.0f, 0.30f * A));
		}
	}
	// Small leading dot marker at the fill head for 0% (shows where the fill starts from).
	if (Value <= 0.001f)
	{
		ExoUI::DrawCircle(Out, LT, Geo, FVector2D(TrackX + TrackH * 0.5f, TrackY + TrackH * 0.5f), TrackH * 0.32f, FLinearColor(1.0f, 1.0f, 1.0f, 0.35f * A));
	}
}

// ---------------------------------------------------------------------------- hotbar
void SExoHud::PaintHotbar(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC) const
{
	const UExoInventoryComponent* Inv = PC->GetInventory();
	const int32 NumCells = ExoUI::HotbarNumSlots; // 8
	const float Cell = 56.0f * S;
	// Shared geometry with SExoInventory (drag & drop onto the hotbar) and the double-RMB hit test.
	FBox2D SlotRects[ExoUI::HotbarNumSlots];
	ExoUI::HotbarSlotRects(FVector2D(W, H), SlotRects);
	const int32 Selected = Inv ? Inv->GetSelectedHotbar() : 0;

	for (int32 i = 0; i < NumCells; ++i)
	{
		const FVector2D Pos(SlotRects[i].Min.X, SlotRects[i].Min.Y);
		const bool bSelected = (i == Selected);
		// Stage 5: a cell can pin a construction block (build-mode shortcut) instead of an inventory item stack.
		const FName BlockId = Inv ? Inv->GetHotbarBlockId(i) : NAME_None;
		const bool bBlock = !BlockId.IsNone();

		if (bSelected)
		{
			ExoUI::DrawShadow(Out, LayerId, Geo, Pos, FVector2D(Cell, Cell), 8.0f * S, 7.0f * S, 0.38f);
		}
		FLinearColor Fill;
		FLinearColor Border;
		if (bBlock)
		{
			// Pinned construction block: slightly orange-tinted glass cell (stronger when selected in build mode).
			Fill = bSelected ? FLinearColor(0.21f, 0.125f, 0.068f, 0.93f) : FLinearColor(0.135f, 0.105f, 0.078f, 0.86f);
			Border = bSelected ? ExoUI::ColAccent : FLinearColor(1.0f, 0.62f, 0.28f, 0.36f);
		}
		else
		{
			Fill = bSelected ? FLinearColor(0.17f, 0.115f, 0.075f, 0.90f) : FLinearColor(0.090f, 0.098f, 0.114f, 0.78f);
			Border = bSelected ? ExoUI::ColAccent : ExoUI::ColBorder;
		}
		ExoUI::DrawRounded(Out, LB, Geo, Pos, FVector2D(Cell, Cell), 8.0f * S, Fill, Border, (bSelected ? 2.0f : 1.0f) * S);

		// Cell number top-left (always shown; for pinned blocks it acts as the build shortcut hint).
		const FString NumStr = FString::FromInt(i + 1);
		ExoUI::DrawText(Out, LT, Geo, Pos + FVector2D(5.5f * S, 3.0f * S), NumStr, 8.5f * S,
			bSelected ? ExoUI::ColAccentHi : (bBlock ? FLinearColor(1.0f, 0.72f, 0.45f, 0.85f) : ExoUI::ColTextFaint), bSelected, 0.0f, false);

		if (bBlock)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(BlockId);
			FLinearColor Tint = Def ? Def->Tint : FLinearColor(1.0f, 0.55f, 0.18f, 1.0f);
			// Keep dark block tints readable on the dark glass cell.
			const float Mx = FMath::Max3(Tint.R, Tint.G, Tint.B);
			if (Mx > 0.001f && Mx < 0.72f)
			{
				const float K = 0.72f / Mx;
				Tint = FLinearColor(FMath::Min(1.0f, Tint.R * K), FMath::Min(1.0f, Tint.G * K), FMath::Min(1.0f, Tint.B * K), 1.0f);
			}
			const FName IconId = Def ? Def->IconId : FName(TEXT("block_wood"));
			// Soft orange plate + vector block glyph (no stack count for blocks).
			ExoUI::DrawRounded(Out, LB + 1, Geo, Pos + FVector2D(7.0f * S, 10.0f * S), FVector2D(Cell - 14.0f * S, Cell - 20.0f * S), 6.0f * S,
				FLinearColor(1.0f, 0.43f, 0.06f, bSelected ? 0.24f : 0.12f));
			ExoUI::DrawIcon(Out, LT, Geo, Pos + FVector2D(Cell * 0.5f, Cell * 0.5f + 0.5f * S), 25.0f * S, IconId, Tint, 2.0f);
			// Top orange stripe: "pinned construction block" marker.
			ExoUI::DrawRounded(Out, LT + 1, Geo, Pos + FVector2D(Cell * 0.5f - 11.0f * S, 4.2f * S), FVector2D(22.0f * S, 2.6f * S), 1.3f * S,
				bSelected ? ExoUI::ColAccent : FLinearColor(1.0f, 0.55f, 0.18f, 0.78f));
		}
		else if (Inv)
		{
			const FExoItemStack Stack = Inv->GetHotbarStack(i);
			if (!Stack.IsEmpty())
			{
				const FExoItemDef* Def = ExoItems::Find(Stack.ItemId);
				const FName IconId = Def ? Def->IconId : FName(TEXT("misc"));
				const FLinearColor Tint = Def ? Def->Tint : FLinearColor::White;
				ExoUI::DrawItemIcon(Out, LT, Geo, Pos + FVector2D(Cell * 0.5f, Cell * 0.5f + 0.5f * S), 33.0f * S, IconId, Tint, 1.0f);

				if (Stack.Count > 1)
				{
					const FString CountStr = FString::FromInt(Stack.Count);
					const float CountFont = 9.5f * S;
					const FVector2D CS = ExoUI::MeasureText(CountStr, CountFont, true);
					ExoUI::DrawText(Out, LT + 1, Geo, FVector2D(Pos.X + Cell - 4.0f * S - CS.X, Pos.Y + Cell - 3.0f * S - CS.Y), CountStr, CountFont, ExoUI::ColText, true, 0.0f, true);
				}
			}
		}
	}
}

// ---------------------------------------------------------------------------- build HUD (Stage 5: UExoBuildComponent API)
// ---------------------------------------------------------------------------- Stage 5.4: seated HUD
// Stage 6.0 (SEAT-HUD): pilot-seat cockpit dashboard card above the hotbar — dark glass + orange accent:
//   header   : title / speed + direction badge / throttle-steer-brake mini indicators / active pill
//   energy   : charge % + battery bar (bucket colour) + stored/capacity + state pill, generation (total + solar/wind/hydro
//              breakdown), consumption, signed net balance, supply limit (gen + battery discharge)
//   diagnose : prioritized "why the craft drives badly" lines (top 1..3, red critical / amber warning) or green
//              "Ходовая в норме" + one info note, drive power supplied vs requested, ground contacts, tilt
//   footer   : key hints (F/Esc, K, W/S, A/D, Space)
// Free seated gameplay only: the pilot panel (K) covers the HUD, other modals hide the card. Exo.Hud.Seated 0 = off.
void SExoHud::PaintSeatedHint(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC, UExoUISubsystem* U) const
{
	if (GExoHudSeated == 0 || !HudPCIsSeated(PC) || !U || U->IsGameplayInputBlocked() || U->IsPilotPanelOpen())
	{
		return;
	}

	// ---- gather the seated structure's replicated power + vehicle telemetry into the pure model input
	ExoSeatedHud::FInput In;
	In.bRussian = (ExoLoc::GetLanguage() == EExoLanguage::Russian);
	if constexpr (THudHasSeated<AExoPlayerController>::value)
	{
		const int32 SeatSid = PC->GetSeatedStructureId();
		const UWorld* World = PC->GetWorld();
		const UExoConstructionSubsystem* Con = (SeatSid != 0 && World) ? UExoConstructionSubsystem::Get(World) : nullptr;
		const TSharedPtr<FExoStructure> Struct = Con ? Con->FindStructure(SeatSid) : nullptr;
		if (Struct.IsValid())
		{
			const FExoStructure& St = *Struct;
			In.StoredWh = St.StoredWh;
			In.CapacityWh = St.CapacityWh;
			In.GenW = St.TotalGenW;
			In.UseW = St.TotalUseW;
			In.DischargeW = St.TotalDischargeW;
			In.ChargeW = St.TotalChargeW;
			In.SpeedKmh = St.Vehicle.SpeedKmh;
			In.Throttle = St.Vehicle.Throttle;
			In.Steer = St.Vehicle.Steer;
			In.Brake = St.Vehicle.Brake;
			In.EstMaxPowerW = St.Vehicle.EstMaxPowerW;
			In.bHasVehicleParts = St.Vehicle.bHasVehicleParts;
			In.MassKg = St.TotalMassKg > 0.0f ? St.TotalMassKg : St.BlockMassKg;
			In.UpZ = static_cast<float>(St.Rotation.RotateVector(FVector::UpVector).Z);
			ExoBlocks::EnsureInit();
			for (const FExoBlockInstance& B : St.Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (!Def)
				{
					continue;
				}
				if (B.IsComplete())
				{
					// generation breakdown: current gross output of complete solar / wind / hydro blocks (OutPowerW, W now)
					const float OutW = FMath::Max(0.0f, B.OutPowerW);
					if (Def->Family == EExoBlockFamily::Solar) { In.GenSolarW += OutW; }
					else if (Def->Family == EExoBlockFamily::WindTurbine) { In.GenWindW += OutW; }
					else if (Def->Family == EExoBlockFamily::HydroTurbine) { In.GenHydroW += OutW; }
					// usable battery discharge limit (enabled complete batteries only; an empty battery is gated in the model)
					if (Def->bStoresPower && B.bEnabled && Def->PowerCapWh > 0.0f)
					{
						In.BatteryMaxDischargeW += FMath::Max(0.0f, Def->MaxDischargeW);
					}
					// steering hinge actuator (lets fixed-steer wheels steer via the hinge)
					if (Def->Family == EExoBlockFamily::Hinge && B.Joint.SteerActuator != 0)
					{
						In.bSteerActuatorPresent = true;
					}
				}
				if (Def->VehiclePart == EExoVehiclePart::Wheel || Def->VehiclePart == EExoVehiclePart::Track)
				{
					if (!B.IsComplete())
					{
						++In.IncompleteDriveCount;
						continue;
					}
					++In.UnitCount;
					if (B.VehicleState.bContact != 0)
					{
						++In.ContactCount;
					}
					In.DriveRequestW += FMath::Max(0.0f, B.RequestedPowerW);
					In.DriveSuppliedW += FMath::Max(0.0f, B.InPowerW);
					if (B.Vehicle.AutoHold != 0 && B.Vehicle.DriveMode != 3)
					{
						In.bAutoHoldSetting = true;
					}
					if (Def->VehiclePart == EExoVehiclePart::Wheel)
					{
						++In.WheelCount;
						if (B.Vehicle.SteerMode == 2 || B.Vehicle.MaxSteerDeg <= 0.5f)
						{
							++In.FixedSteerWheelCount;
						}
					}
				}
			}
		}
	}
	const ExoSeatedHud::FModel M = ExoSeatedHud::BuildModel(In);

	// ---- colours
	const FLinearColor ColAmber(1.0f, 0.72f, 0.18f, 1.0f);
	auto BucketCol = [&ColAmber](ExoSeatedHud::EChargeBucket B) -> FLinearColor
	{
		switch (B)
		{
		case ExoSeatedHud::EChargeBucket::High: return ExoUI::ColAccentHi;
		case ExoSeatedHud::EChargeBucket::Mid: return ColAmber;
		default: return ExoUI::ColRed;
		}
	};
	auto SevCol = [&ColAmber](ExoSeatedHud::EDiagSeverity Sv) -> FLinearColor
	{
		switch (Sv)
		{
		case ExoSeatedHud::EDiagSeverity::Critical: return ExoUI::ColRed;
		case ExoSeatedHud::EDiagSeverity::Warn: return ColAmber;
		default: return ExoUI::ColTextDim;
		}
	};
	const FLinearColor BucketColor = BucketCol(M.ChargeBucket);

	// ---- layout metrics (1920x1080 reference pixels * S)
	const float Pad = 14.0f * S;
	const float CardW = FMath::Min(660.0f * S, FMath::Max(320.0f * S, W - 16.0f * S));
	const float InnerW = FMath::Max(40.0f * S, CardW - Pad * 2.0f);
	const float HeaderH = M.bShowDrive ? 40.0f * S : 22.0f * S;
	const float EnergyH = 80.0f * S;
	const float SectionGap = 8.0f * S;
	const float DiagLineH = 19.0f * S;
	const float DriveRowH = M.bShowDrive ? 18.0f * S : 0.0f;
	const float FooterH = 17.0f * S;
	int32 DiagLines = 0;
	if (M.bShowDrive)
	{
		DiagLines = (M.WarningCount > 0) ? FMath::Min(3, M.Diagnostics.Num()) : (1 + FMath::Min(1, M.Diagnostics.Num()));
	}
	const float DiagH = DiagLines * DiagLineH;
	const float CardH = 10.0f * S + HeaderH + EnergyH + 2.0f * SectionGap + DiagH + DriveRowH + SectionGap + FooterH + 9.0f * S;

	const float HotbarTop = H - 22.0f * S - 56.0f * S;
	const float X = FMath::Max(8.0f * S, (W - CardW) * 0.5f);
	const float Y = FMath::Max(8.0f * S, HotbarTop - 12.0f * S - CardH);
	const float RightX = X + CardW - Pad;

	// card shell: shadow + dark glass + thin accent top line
	ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(X, Y), FVector2D(CardW, CardH), 14.0f * S, 10.0f * S, 0.38f);
	ExoUI::DrawRounded(Out, LB, Geo, FVector2D(X, Y), FVector2D(CardW, CardH), 14.0f * S, FLinearColor(0.040f, 0.045f, 0.056f, 0.90f), ExoUI::ColBorderHi, 1.1f * S);
	ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(X + Pad, Y + 5.0f * S), FVector2D(CardW - Pad * 2.0f, 2.0f * S), 1.0f * S, Fade(ExoUI::ColAccent, 0.80f));

	float CY = Y + 10.0f * S;

	// ================= header
	if (M.bShowDrive)
	{
		DrawTextCenteredY(Out, LT, Geo, X + Pad, CY + 5.0f * S, M.Title, 8.5f * S, ExoUI::ColAccentHi, true, 0.0f, false);
		{
			const FLinearColor PillCol = In.bHasVehicleParts ? ExoUI::ColGreen : ExoUI::ColTextFaint;
			const float PillFont = 8.5f * S;
			const float PillW = static_cast<float>(ExoUI::MeasureText(M.StatusPillText, PillFont, true).X) + 22.0f * S;
			const float PillH = 16.0f * S;
			const float PX = RightX - PillW;
			ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(PX, CY + 5.0f * S - PillH * 0.5f), FVector2D(PillW, PillH), PillH * 0.5f, Fade(PillCol, 0.14f), Fade(PillCol, 0.5f), 1.0f * S);
			ExoUI::DrawCircle(Out, LB + 2, Geo, FVector2D(PX + 8.0f * S, CY + 5.0f * S), 2.6f * S, PillCol);
			DrawTextCenteredY(Out, LT, Geo, PX + 13.0f * S, CY + 5.0f * S, M.StatusPillText, PillFont, PillCol, true, 0.0f, false);
		}

		// speed + direction badge (left)
		const float RowCY = CY + 24.0f * S;
		const bool bMoving = FMath::Abs(In.SpeedKmh) > 0.5f;
		float TX = X + Pad;
		DrawTextCenteredY(Out, LT, Geo, TX, RowCY, M.SpeedValueText, 24.0f * S, bMoving ? ExoUI::ColText : ExoUI::ColTextDim, true, 0.0f, false);
		TX += static_cast<float>(ExoUI::MeasureText(M.SpeedValueText, 24.0f * S, true).X) + 5.0f * S;
		DrawTextCenteredY(Out, LT, Geo, TX, RowCY + 4.0f * S, M.SpeedUnitText, 10.0f * S, ExoUI::ColTextDim, true, 0.0f, false);
		TX += static_cast<float>(ExoUI::MeasureText(M.SpeedUnitText, 10.0f * S, true).X) + 9.0f * S;
		{
			const float BFont = 9.0f * S;
			const float BW = static_cast<float>(ExoUI::MeasureText(M.DirBadgeText, BFont, true).X) + 16.0f * S;
			const float BH = 17.0f * S;
			const FLinearColor BCol = bMoving ? ExoUI::ColAccentHi : ExoUI::ColTextFaint;
			ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(TX, RowCY - BH * 0.5f), FVector2D(BW, BH), 6.0f * S, Fade(bMoving ? ExoUI::ColAccent : ExoUI::ColTextFaint, 0.16f), Fade(BCol, 0.55f), 1.0f * S);
			DrawTextCenteredY(Out, LT, Geo, TX + BW * 0.5f, RowCY, M.DirBadgeText, BFont, BCol, true, 0.5f, false);
		}

		// input indicators on the right: throttle / steer (center origin: + = left) / brake
		{
			const float BarW = 40.0f * S;
			auto MiniBar = [&](float BarRightX, const FString& Label, float Value, bool bCenterOrigin, const FLinearColor& FillCol)
			{
				const float BarH = 4.0f * S;
				const float BX = BarRightX - BarW;
				const float BY = RowCY + 6.0f * S;
				DrawTextCenteredY(Out, LT, Geo, BX, RowCY - 6.0f * S, Label, 7.5f * S, ExoUI::ColTextFaint, true, 0.0f, false);
				ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(BX, BY), FVector2D(BarW, BarH), BarH * 0.5f, FLinearColor(1.0f, 1.0f, 1.0f, 0.10f));
				const float V = FMath::Clamp(Value, -1.0f, 1.0f);
				if (bCenterOrigin)
				{
					if (FMath::Abs(V) > 0.02f)
					{
						const float HalfW = BarW * 0.5f;
						const float FW = FMath::Max(BarH, HalfW * FMath::Abs(V));
						const float FX = V > 0.0f ? (BX + HalfW - FW) : (BX + HalfW);
						ExoUI::DrawRounded(Out, LB + 2, Geo, FVector2D(FX, BY), FVector2D(FW, BarH), BarH * 0.5f, FillCol);
					}
				}
				else if (FMath::Abs(V) > 0.02f)
				{
					ExoUI::DrawRounded(Out, LB + 2, Geo, FVector2D(BX, BY), FVector2D(FMath::Max(BarH, BarW * FMath::Abs(V)), BarH), BarH * 0.5f, FillCol);
				}
			};
			const float Gap = 10.0f * S;
			float BRight = RightX;
			MiniBar(BRight, EXOLOC("ТОРМОЗ", "BRAKE"), M.BrakeClamped, false, ExoUI::ColRed);
			BRight -= BarW + Gap;
			MiniBar(BRight, EXOLOC("РУЛЬ", "STEER"), M.SteerClamped, true, ExoUI::ColAccentHi);
			BRight -= BarW + Gap;
			MiniBar(BRight, EXOLOC("ГАЗ", "GAS"), M.ThrottleClamped, false, ExoUI::ColAccentHi);
		}
	}
	else
	{
		DrawTextCenteredY(Out, LT, Geo, X + Pad, CY + 5.0f * S, M.Title, 9.0f * S, ExoUI::ColAccentHi, true, 0.0f, false);
	}
	CY += HeaderH;

	// ================= energy section
	{
		const float EX = X + Pad;
		// row 0: caption + percent + stored/capacity (left), state pill (right)
		float TX = EX;
		DrawTextCenteredY(Out, LT, Geo, TX, CY + 8.0f * S, M.ChargeCaption, 8.5f * S, ExoUI::ColTextFaint, true, 0.0f, false);
		TX += static_cast<float>(ExoUI::MeasureText(M.ChargeCaption, 8.5f * S, true).X) + 8.0f * S;
		DrawTextCenteredY(Out, LT, Geo, TX, CY + 8.0f * S, M.ChargePctText, 14.0f * S, BucketColor, true, 0.0f, false);
		TX += static_cast<float>(ExoUI::MeasureText(M.ChargePctText, 14.0f * S, true).X) + 10.0f * S;
		DrawTextCenteredY(Out, LT, Geo, TX, CY + 9.0f * S, M.ChargeText, 10.5f * S, ExoUI::ColText, true, 0.0f, false);
		{
			const float SFont = 8.5f * S;
			const float SW = static_cast<float>(ExoUI::MeasureText(M.StateText, SFont, true).X) + 18.0f * S;
			const float SH = 16.0f * S;
			const float SX = RightX - SW;
			const bool bCharging = In.ChargeW > 1.0f || (In.DischargeW <= 1.0f && (In.GenW - In.UseW) > 1.0f);
			const bool bDischarging = In.DischargeW > 1.0f || (In.DischargeW <= 1.0f && (In.GenW - In.UseW) < -1.0f);
			const FLinearColor SCol = bDischarging ? ColAmber : (bCharging ? ExoUI::ColGreen : ExoUI::ColTextDim);
			ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(SX, CY + 8.0f * S - SH * 0.5f), FVector2D(SW, SH), SH * 0.5f, Fade(SCol, 0.14f), Fade(SCol, 0.5f), 1.0f * S);
			DrawTextCenteredY(Out, LT, Geo, SX + SW * 0.5f, CY + 8.0f * S, M.StateText, SFont, SCol, true, 0.5f, false);
		}
		// charge bar with 20 % / 50 % threshold ticks
		const float BarY = CY + 20.0f * S;
		const float BarH = 7.0f * S;
		ExoUI::DrawRounded(Out, LB + 1, Geo, FVector2D(EX, BarY), FVector2D(InnerW, BarH), BarH * 0.5f, FLinearColor(1.0f, 1.0f, 1.0f, 0.10f), Fade(ExoUI::ColBorder, 0.8f), 1.0f * S);
		if (M.Charge01 > 0.001f)
		{
			ExoUI::DrawRounded(Out, LB + 2, Geo, FVector2D(EX, BarY), FVector2D(FMath::Max(BarH, InnerW * M.Charge01), BarH), BarH * 0.5f, BucketColor);
		}
		ExoUI::DrawRect(Out, LB + 3, Geo, FVector2D(EX + InnerW * ExoSeatedHud::LowChargeFraction, BarY), FVector2D(1.0f * S, BarH), FLinearColor(0.0f, 0.0f, 0.0f, 0.45f));
		ExoUI::DrawRect(Out, LB + 3, Geo, FVector2D(EX + InnerW * ExoSeatedHud::HighChargeFraction, BarY), FVector2D(1.0f * S, BarH), FLinearColor(0.0f, 0.0f, 0.0f, 0.45f));

		// row 2: generation (left) / consumption (right)
		const float R2 = CY + 40.0f * S;
		DrawTextCenteredY(Out, LT, Geo, EX, R2, M.GenText, 10.0f * S, M.GenW > 0.5f ? ExoUI::ColText : ExoUI::ColTextDim, true, 0.0f, false);
		DrawTextCenteredY(Out, LT, Geo, RightX, R2, M.UseText, 10.0f * S, ExoUI::ColTextDim, false, 1.0f, false);

		// row 3: net balance (left, coloured) / supply limit (right)
		const float R3 = CY + 56.0f * S;
		const FLinearColor NetCol = M.NetW > 0.5f ? ExoUI::ColGreen : (M.NetW < -0.5f ? ColAmber : ExoUI::ColTextDim);
		DrawTextCenteredY(Out, LT, Geo, EX, R3, M.NetText, 10.0f * S, NetCol, true, 0.0f, false);
		DrawTextCenteredY(Out, LT, Geo, RightX, R3, M.SupplyText, 9.0f * S, ExoUI::ColTextDim, false, 1.0f, false);

		// row 4: generation breakdown (solar / wind / hydro), dim, ellipsized
		DrawTextCenteredY(Out, LT, Geo, EX, CY + 71.0f * S, ExoUI::Ellipsize(M.GenBreakdownText, 8.5f * S, false, InnerW), 8.5f * S, ExoUI::ColTextFaint, false, 0.0f, false);
	}
	CY += EnergyH + SectionGap;

	auto Divider = [&]()
	{
		ExoUI::DrawRect(Out, LB, Geo, FVector2D(X + Pad, CY), FVector2D(InnerW, 1.0f * S), FLinearColor(1.0f, 1.0f, 1.0f, 0.08f));
		CY += SectionGap;
	};
	Divider();

	// ================= diagnostics + drive telemetry
	if (M.bShowDrive && DiagLines > 0)
	{
		int32 LineIdx = 0;
		if (M.WarningCount > 0)
		{
			for (int32 i = 0; i < M.Diagnostics.Num() && LineIdx < DiagLines; ++i)
			{
				const ExoSeatedHud::FDiagnostic& D = M.Diagnostics[i];
				const float LCY = CY + LineIdx * DiagLineH + 8.0f * S;
				const FLinearColor Col = SevCol(D.Severity);
				const bool bBold = (D.Severity == ExoSeatedHud::EDiagSeverity::Critical);
				ExoUI::DrawCircle(Out, LB + 2, Geo, FVector2D(X + Pad + 4.0f * S, LCY), 3.2f * S, Col);
				DrawTextCenteredY(Out, LT, Geo, X + Pad + 15.0f * S, LCY, ExoUI::Ellipsize(D.Text, 10.0f * S, bBold, InnerW - 16.0f * S), 10.0f * S, Col, bBold, 0.0f, false);
				++LineIdx;
			}
		}
		else
		{
			// healthy: green status line + at most one informational note (auto-hold / parking brake)
			const float LCY = CY + 8.0f * S;
			ExoUI::DrawCircle(Out, LB + 2, Geo, FVector2D(X + Pad + 4.0f * S, LCY), 3.2f * S, ExoUI::ColGreen);
			DrawTextCenteredY(Out, LT, Geo, X + Pad + 15.0f * S, LCY, ExoUI::Ellipsize(M.HealthText, 10.0f * S, true, InnerW - 16.0f * S), 10.0f * S, ExoUI::ColGreen, true, 0.0f, false);
			++LineIdx;
			if (M.Diagnostics.Num() > 0 && LineIdx < DiagLines)
			{
				const ExoSeatedHud::FDiagnostic& D = M.Diagnostics[0];
				const float NCY = CY + LineIdx * DiagLineH + 8.0f * S;
				ExoUI::DrawCircle(Out, LB + 2, Geo, FVector2D(X + Pad + 4.0f * S, NCY), 3.2f * S, ExoUI::ColTextFaint);
				DrawTextCenteredY(Out, LT, Geo, X + Pad + 15.0f * S, NCY, ExoUI::Ellipsize(D.Text, 9.5f * S, false, InnerW - 16.0f * S), 9.5f * S, ExoUI::ColTextDim, false, 0.0f, false);
			}
		}
		CY += DiagH;

		// drive telemetry row: drive power supplied/requested (left) · contacts + tilt (right)
		{
			const float RCY = CY + 8.0f * S;
			const bool bDeficit = In.DriveRequestW > ExoSeatedHud::DeficitRequestMinW && In.DriveSuppliedW < ExoSeatedHud::DeficitSupplyRatio * In.DriveRequestW;
			const FLinearColor PowCol = bDeficit ? (M.DriveRatioPct < 50 ? ExoUI::ColRed : ColAmber)
				: (In.DriveSuppliedW > 0.5f ? ExoUI::ColText : ExoUI::ColTextDim);
			DrawTextCenteredY(Out, LT, Geo, X + Pad, RCY, ExoUI::Ellipsize(M.PowerText, 9.5f * S, false, InnerW * 0.56f), 9.5f * S, PowCol, false, 0.0f, false);
			const FString RightTxt = M.ContactText + TEXT("  ·  ") + M.TiltText;
			const FLinearColor ConCol = M.ContactCount <= 0 ? ExoUI::ColRed : (M.ContactCount < In.UnitCount ? ColAmber : ExoUI::ColTextDim);
			DrawTextCenteredY(Out, LT, Geo, RightX, RCY, RightTxt, 9.5f * S, ConCol, false, 1.0f, false);
			CY += DriveRowH;
		}
		Divider();
	}

	// ================= footer hint line
	DrawTextCenteredY(Out, LT, Geo, X + CardW * 0.5f, CY + FooterH * 0.5f, ExoUI::Ellipsize(M.FooterHintText, 9.0f * S, false, InnerW), 9.0f * S, ExoUI::ColTextDim, false, 0.5f, false);
}

void SExoHud::PaintBuildPanel(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC) const
{
	const UExoBuildComponent* Build = PC->GetBuildSystem();
	if (!Build || !Build->IsInBuildMode())
	{
		return;
	}

	const float Pad = 14.0f * S;
	const float PanelW = 376.0f * S;
	const float TitleH = 24.0f * S;
	const float RowH = 20.0f * S;
	const float StatusH = 18.0f * S;
	const float DivH = 9.0f * S; // gap above + 1px line + gap below

	const FName BlockId = Build->GetSelectedBlockId();
	ExoBlocks::EnsureInit();
	const FExoBlockDef* BlockDef = ExoBlocks::Find(BlockId);
	const FString Title = BlockDef ? ExoBlocks::DisplayName(BlockId) : BlockId.ToString();

	// ---- info rows (label left, value right-aligned) --------------------------------------------------------
	struct FInfoRow { FString Label; FString Value; FLinearColor ValueCol; };
	TArray<FInfoRow, TInlineAllocator<8>> InfoRows;

	const int32 GridKind = Build->GetGridKind();
	InfoRows.Add({ EXOLOC("Сетка", "Grid"), GridKind == 0 ? EXOLOC("1 м (большая)", "1 m (big)") : EXOLOC("0.25 м (малая)", "0.25 m (small)"), ExoUI::ColText });

	FString AlignTxt;
	switch (Build->GetAlignMode())
	{
	case EExoBuildAlign::Surface:   AlignTxt = EXOLOC("По поверхности", "Surface"); break;
	case EExoBuildAlign::World:     AlignTxt = EXOLOC("По миру", "World"); break;
	case EExoBuildAlign::Structure: AlignTxt = EXOLOC("По постройке", "Structure"); break;
	case EExoBuildAlign::Free:
	default:                        AlignTxt = EXOLOC("Свободно", "Free"); break;
	}
	InfoRows.Add({ EXOLOC("Выравнивание", "Alignment"), AlignTxt, ExoUI::ColText });

	FString SnapTxt;
	switch (Build->GetSnapMode())
	{
	case EExoBuildSnap::AutoFace: SnapTxt = EXOLOC("Авто", "Auto"); break;
	case EExoBuildSnap::Face:     SnapTxt = EXOLOC("Грань", "Face"); break;
	case EExoBuildSnap::Edge:     SnapTxt = EXOLOC("Ребро", "Edge"); break;
	case EExoBuildSnap::Corner:   SnapTxt = EXOLOC("Угол", "Corner"); break;
	case EExoBuildSnap::Center:   SnapTxt = EXOLOC("Центр", "Center"); break;
	case EExoBuildSnap::Free:
	default:                      SnapTxt = EXOLOC("Свободно", "Free"); break;
	}
	InfoRows.Add({ EXOLOC("Привязка", "Snap"), SnapTxt, ExoUI::ColText });

	const bool bHoriz = Build->IsHorizontalSnapEnabled();
	InfoRows.Add({ EXOLOC("Гориз. привязка", "Horizontal snap"), bHoriz ? EXOLOC("Вкл", "On") : EXOLOC("Выкл", "Off"), bHoriz ? ExoUI::ColGreen : ExoUI::ColTextDim });
	// Stage 5.4: build projection distance & mode (Surface / Air) from the build component (Ctrl+wheel changes it).
	{
		const float ProjDistM = HudProjectionDistanceCm(Build) / 100.0f;
		const bool bAirProj = HudAirProjectionActive(Build);
		const FString ModeTxt = bAirProj ? EXOLOC("Воздух", "Air") : EXOLOC("Поверхность", "Surface");
		const FString ProjTxt = FString::Printf(TEXT("%.1f %s · %s · Ctrl+%s"), ProjDistM, *EXOLOC("м", "m"), *ModeTxt, *EXOLOC("колесо", "wheel"));
		InfoRows.Add({ EXOLOC("Дистанция", "Distance"), ProjTxt, bAirProj ? ExoUI::ColCyan : ExoUI::ColText });
	}


	const FRotator PR = Build->GetPreviewRotation().Rotator();
	const int32 YawDeg = FMath::RoundToInt(FRotator::NormalizeAxis(PR.Yaw));
	const int32 PitchDeg = FMath::RoundToInt(FRotator::NormalizeAxis(PR.Pitch));
	const int32 RollDeg = FMath::RoundToInt(FRotator::NormalizeAxis(PR.Roll));
	InfoRows.Add({ EXOLOC("Поворот", "Rotation"), FString::Printf(TEXT("Yaw %d° · Pitch %d° · Roll %d°"), YawDeg, PitchDeg, RollDeg), ExoUI::ColText });

	const int32 TargetId = Build->GetTargetStructureId();
	const FString TargetTxt = TargetId == 0 ? EXOLOC("Новая постройка", "New structure") : FString::Printf(TEXT("%s #%d"), *EXOLOC("Постройка", "Structure"), TargetId);
	InfoRows.Add({ EXOLOC("Цель", "Target"), TargetTxt, TargetId == 0 ? ExoUI::ColText : ExoUI::ColAccentHi });

	// ---- key hints ------------------------------------------------------------------------------------------
	struct FKeyHint { FString Key; FString Label; };
	TArray<FKeyHint, TInlineAllocator<12>> Hints;
	Hints.Add({ TEXT("G"), EXOLOC("Сетка", "Grid") });
	Hints.Add({ TEXT("Tab"), EXOLOC("Выравнивание", "Alignment") });
	Hints.Add({ TEXT("H"), EXOLOC("Привязка", "Snap") });
	Hints.Add({ TEXT("V"), EXOLOC("Гориз. привязка", "Horizontal snap") });
	Hints.Add({ TEXT("R / Shift+R"), TEXT("Yaw ±90°") });
	Hints.Add({ TEXT("T / Shift+T"), TEXT("Pitch ±90°") });
	Hints.Add({ TEXT("Y / Shift+Y"), TEXT("Roll ±90°") });
	Hints.Add({ TEXT("Z / Shift+Z"), TEXT("Yaw ±5°") });
	Hints.Add({ TEXT("X"), EXOLOC("Сброс поворота", "Reset rotation") });
	Hints.Add({ EXOLOC("ЛКМ", "LMB"), EXOLOC("Установить", "Place") });
	Hints.Add({ EXOLOC("ПКМ", "RMB"), EXOLOC("Выход", "Exit") });

	const bool bValid = Build->IsPreviewValid();
	const FString Reason = Build->GetPreviewInvalidReason();
	const FString StatusText = bValid ? EXOLOC("Можно установить", "Can place")
		: (Reason.IsEmpty() ? EXOLOC("Нельзя установить", "Cannot place") : Reason);
	const FLinearColor StatusColor = bValid ? ExoUI::ColGreen : ExoUI::ColRed;

	const float InfoH = (float)InfoRows.Num() * RowH;
	const float HintsH = (float)Hints.Num() * RowH;
	const float PanelH = Pad + TitleH + 2.0f * S + InfoH + DivH + HintsH + DivH + StatusH + Pad;
	const float X = W - 24.0f * S - PanelW;
	const float Y = H - 22.0f * S - PanelH;

	ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(X, Y), FVector2D(PanelW, PanelH), 12.0f * S, 12.0f * S, 0.35f);
	ExoUI::DrawRounded(Out, LB, Geo, FVector2D(X, Y), FVector2D(PanelW, PanelH), 12.0f * S, FLinearColor(0.045f, 0.050f, 0.062f, 0.86f), ExoUI::ColBorder, 1.0f * S);

	float CY = Y + Pad;

	// Title row: block icon + block name.
	{
		const FLinearColor Tint = BlockDef ? BlockDef->Tint : FLinearColor(0.55f, 0.38f, 0.22f);
		const FName IconId = BlockDef ? BlockDef->IconId : FName(TEXT("block_wood"));
		ExoUI::DrawItemIcon(Out, LT, Geo, FVector2D(X + Pad + 11.0f * S, CY + TitleH * 0.5f), 23.0f * S, IconId, Tint, 1.0f);
		const FString ShownTitle = ExoUI::Ellipsize(Title, 14.0f * S, true, PanelW - Pad * 2.0f - 30.0f * S);
		DrawTextCenteredY(Out, LT, Geo, X + Pad + 29.0f * S, CY + TitleH * 0.5f, ShownTitle, 14.0f * S, ExoUI::ColText, true, 0.0f, false);
		CY += TitleH + 2.0f * S;
	}

	// Info rows: grid / alignment / snap / horizontal snap / rotation / target.
	{
		const float LabelColW = 122.0f * S;
		const float ValMaxW = FMath::Max(40.0f * S, PanelW - Pad * 2.0f - LabelColW);
		for (const FInfoRow& Row : InfoRows)
		{
			const float RowCY = CY + RowH * 0.5f;
			DrawTextCenteredY(Out, LT, Geo, X + Pad, RowCY, ExoUI::Ellipsize(Row.Label, 10.5f * S, false, LabelColW - 6.0f * S), 10.5f * S, ExoUI::ColTextDim, false, 0.0f, false);
			const FString ShownVal = ExoUI::Ellipsize(Row.Value, 10.5f * S, true, ValMaxW);
			DrawTextCenteredY(Out, LT, Geo, X + PanelW - Pad, RowCY, ShownVal, 10.5f * S, Row.ValueCol, true, 1.0f, false);
			CY += RowH;
		}
	}

	// Divider.
	CY += DivH * 0.5f;
	ExoUI::DrawRect(Out, LB, Geo, FVector2D(X + Pad, CY), FVector2D(PanelW - Pad * 2.0f, 1.0f * S), FLinearColor(1.0f, 1.0f, 1.0f, 0.08f));
	CY += DivH * 0.5f + 1.0f * S;

	// Key hint rows: uniformly wide key badges + label.
	{
		const float BadgeH = 17.0f * S;
		const float BadgeFont = 8.5f * S;
		float KeyColW = 24.0f * S;
		for (const FKeyHint& Hint : Hints)
		{
			KeyColW = FMath::Max(KeyColW, (float)ExoUI::MeasureText(Hint.Key, BadgeFont, true).X + 12.0f * S);
		}
		KeyColW = FMath::Clamp(KeyColW, 24.0f * S, 96.0f * S);
		const float LabelX = X + Pad + KeyColW + 8.0f * S;
		for (const FKeyHint& Hint : Hints)
		{
			const float RowCY = CY + RowH * 0.5f;
			ExoUI::DrawRounded(Out, LT, Geo, FVector2D(X + Pad, RowCY - BadgeH * 0.5f), FVector2D(KeyColW, BadgeH), 4.5f * S, FLinearColor(1.0f, 1.0f, 1.0f, 0.09f), FLinearColor(1.0f, 1.0f, 1.0f, 0.34f), 1.0f * S);
			DrawTextCenteredY(Out, LT, Geo, X + Pad + KeyColW * 0.5f, RowCY, Hint.Key, BadgeFont, ExoUI::ColText, true, 0.5f, false);
			const FString ShownLabel = ExoUI::Ellipsize(Hint.Label, 11.0f * S, false, X + PanelW - Pad - LabelX);
			DrawTextCenteredY(Out, LT, Geo, LabelX, RowCY, ShownLabel, 11.0f * S, ExoUI::ColText, false, 0.0f, false);
			CY += RowH;
		}
	}

	// Divider.
	CY += DivH * 0.5f;
	ExoUI::DrawRect(Out, LB, Geo, FVector2D(X + Pad, CY), FVector2D(PanelW - Pad * 2.0f, 1.0f * S), FLinearColor(1.0f, 1.0f, 1.0f, 0.08f));
	CY += DivH * 0.5f + 1.0f * S;

	// Status line: green "Can place" or red reason.
	{
		const float StatusCY = CY + StatusH * 0.5f;
		ExoUI::DrawCircle(Out, LT, Geo, FVector2D(X + Pad + 4.0f * S, StatusCY), 3.2f * S, StatusColor);
		const FString ShownStatus = ExoUI::Ellipsize(StatusText, 11.0f * S, true, PanelW - Pad * 2.0f - 16.0f * S);
		DrawTextCenteredY(Out, LT, Geo, X + Pad + 14.0f * S, StatusCY, ShownStatus, 11.0f * S, StatusColor, true, 0.0f, false);
	}
}

// ---------------------------------------------------------------------------- chat
void SExoHud::EnsureChatCache(const TArray<FExoChatMessage>& History, float S, float PanelW) const
{
	const FString Lang = ExoLoc::LanguageCode();
	const int32 Count = History.Num();
	const float LastTime = Count > 0 ? History[Count - 1].TimeSeconds : -1.0f;
	const int32 LastSender = Count > 0 ? History[Count - 1].SenderId : -1;
	const FString EmptyText;
	const FString& LastText = Count > 0 ? History[Count - 1].Text : EmptyText;
	if (Count == ChatCacheCount && LastTime == ChatCacheLastTime && LastSender == ChatCacheLastSender && LastText.Len() == ChatCacheLastLen
		&& LastText == ChatCacheLastText && S == ChatCacheS && Lang == ChatCacheLang)
	{
		return;
	}

	ChatCacheCount = Count;
	ChatCacheLastTime = LastTime;
	ChatCacheLastSender = LastSender;
	ChatCacheLastLen = LastText.Len();
	ChatCacheLastText = LastText;
	ChatCacheS = S;
	ChatCacheLang = Lang;
	ChatLines.Reset();

	UWorld* World = UI.IsValid() ? UI->GetWorld() : nullptr;
	const double NowWorld = World ? static_cast<double>(World->GetTimeSeconds()) : 0.0;
	const FDateTime NowReal = FDateTime::Now();

	const float PadX = 12.0f * S;
	const float InnerW = PanelW - 2.0f * PadX;
	const float TimeFont = 9.5f * S;
	const float BadgeFont = 8.0f * S;
	const float SenderFont = 10.5f * S;
	const float BodyFont = 10.5f * S;
	const float Gap = 5.0f * S;

	for (int32 MsgIdx = 0; MsgIdx < Count; ++MsgIdx)
	{
		const FExoChatMessage& Msg = History[MsgIdx];

		const FString TimeStr = FString::Printf(TEXT("[%s]"), *FormatChatTime(NowWorld, NowReal, Msg.TimeSeconds));
		const float TimeW = ExoUI::MeasureText(TimeStr, TimeFont, false).X;

		const FString TagText = ChannelTag(Msg.Channel);
		const float TagW = ExoUI::MeasureText(TagText, BadgeFont, true).X;
		const float ChipW = FMath::Max(17.0f * S, TagW + 8.0f * S);

		const FString SenderStr = (Msg.bSystem ? EXOLOC("Система", "System") : Msg.SenderName) + TEXT(":");
		float SenderW = ExoUI::MeasureText(SenderStr, SenderFont, true).X;
		float PrefixW = TimeW + Gap + ChipW + Gap + SenderW + Gap;
		FString SenderShown = SenderStr;

		// Keep most of the line for the message body even with pathological sender names.
		const float MaxPrefix = InnerW * 0.62f;
		if (PrefixW > MaxPrefix)
		{
			const float SenderBudget = FMath::Max(18.0f * S, MaxPrefix - (TimeW + Gap + ChipW + Gap + Gap));
			SenderShown = ExoUI::Ellipsize(SenderStr, SenderFont, true, SenderBudget);
			SenderW = ExoUI::MeasureText(SenderShown, SenderFont, true).X;
			PrefixW = TimeW + Gap + ChipW + Gap + SenderW + Gap;
		}

		const float BodyW = FMath::Max(40.0f * S, InnerW - PrefixW);
		TArray<FString> Wrapped;
		WrapChatText(Msg.Text, BodyFont, BodyW, BodyW, Wrapped);
		if (Wrapped.Num() == 0)
		{
			Wrapped.Add(FString());
		}

		for (int32 LineIdx = 0; LineIdx < Wrapped.Num(); ++LineIdx)
		{
			FChatLine Line;
			Line.TimeText = TimeStr;
			Line.TimeW = TimeW;
			Line.Tag = TagText;
			Line.ChipW = ChipW;
			Line.Sender = SenderShown;
			Line.SenderW = SenderW;
			Line.PrefixW = PrefixW;
			Line.Body = Wrapped[LineIdx];
			Line.bFirstLine = (LineIdx == 0);
			Line.bSystem = Msg.bSystem;
			Line.Channel = Msg.Channel;
			ChatLines.Add(MoveTemp(Line));
		}
	}
	ChatCacheMaxScroll = FMath::Max(0, ChatLines.Num() - 8);
}

void SExoHud::PaintChat(FSlateWindowElementList& Out, int32 LayerId, int32 LB, int32 LT, const FGeometry& Geo, float S, float W, float H, AExoPlayerController* PC, UExoUISubsystem* U, bool bChatOpen) const
{
	const UExoChatComponent* Chat = PC->GetChat();
	static const TArray<FExoChatMessage> EmptyHistory;
	const TArray<FExoChatMessage>& History = Chat ? Chat->GetHistory() : EmptyHistory;

	for (FSlateRect& Rect : ChannelPillRects)
	{
		Rect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);
	}
	InputChannelChipRect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);
	ScrollDownRect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);

	const float PanelX = 20.0f * S;
	const float PanelW = 460.0f * S;
	const float PadX = 12.0f * S;
	const float InnerX = PanelX + PadX;
	const float PanelBottom = H - 22.0f * S;
	const float BodyFont = 10.5f * S;
	const float TimeFont = 9.5f * S;
	const float BadgeFont = 8.0f * S;
	const float LineH = 17.5f * S;
	const float BadgeH = 13.0f * S;
	const float HeaderFont = 10.0f * S;
	const int32 MaxVisibleLines = 8;

	EnsureChatCache(History, S, PanelW);

	const int32 TotalLines = ChatLines.Num();
	const int32 MaxScroll = FMath::Max(0, TotalLines - MaxVisibleLines);
	ChatCacheMaxScroll = MaxScroll;
	ScrollOffset = FMath::Clamp(ScrollOffset, 0, MaxScroll);

	const int32 End = TotalLines - ScrollOffset;
	const int32 Start = FMath::Max(0, End - MaxVisibleLines);
	const int32 Visible = FMath::Clamp(End - Start, 0, MaxVisibleLines);

	if (!bChatOpen && Visible == 0)
	{
		ChatPanelRect = FSlateRect(0.0f, 0.0f, 0.0f, 0.0f);
		return;
	}

	// ---- geometry
	const float HeaderH = 24.0f * S;
	const float InputH = 34.0f * S;
	const float PadTop = 10.0f * S;
	const float PadBottom = 10.0f * S;
	const float ListH = Visible * LineH;
	float PanelH = 0.0f;
	if (bChatOpen)
	{
		PanelH = PadTop + HeaderH + (Visible > 0 ? 6.0f * S + ListH : 4.0f * S) + 8.0f * S + InputH + PadBottom;
	}
	const float PanelTop = bChatOpen ? (PanelBottom - PanelH) : (PanelBottom - ListH);
	const float PanelLeft = PanelX;
	const float PanelRight = PanelX + PanelW;
	const float ListTop = bChatOpen ? (PanelTop + PadTop + HeaderH + (Visible > 0 ? 6.0f * S : 0.0f)) : (PanelBottom - ListH);
	const float ClosedTop = ListTop - 9.0f * S;
	const float ClosedBottom = PanelBottom + 7.0f * S;

	if (bChatOpen)
	{
		ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(PanelX, PanelTop), FVector2D(PanelW, PanelH), 12.0f * S, 12.0f * S, 0.35f);
		ExoUI::DrawRounded(Out, LB, Geo, FVector2D(PanelX, PanelTop), FVector2D(PanelW, PanelH), 12.0f * S, FLinearColor(0.040f, 0.046f, 0.056f, 0.84f), ExoUI::ColBorder, 1.0f * S);
		ChatPanelRect = FSlateRect(PanelLeft - 4.0f * S, PanelTop - 4.0f * S, PanelRight + 4.0f * S, PanelBottom + 4.0f * S);
	}
	else
	{
		// Compact mode (chat closed): a slightly lighter dark-glass strip keeps the recent history readable over bright
		// terrain / sky while keeping the world visible behind it.
		ExoUI::DrawShadow(Out, LayerId, Geo, FVector2D(PanelX, ClosedTop), FVector2D(PanelW, ClosedBottom - ClosedTop), 12.0f * S, 9.0f * S, 0.25f);
		ExoUI::DrawRounded(Out, LB, Geo, FVector2D(PanelX, ClosedTop), FVector2D(PanelW, ClosedBottom - ClosedTop), 12.0f * S, FLinearColor(0.034f, 0.039f, 0.050f, 0.62f), FLinearColor(1.0f, 1.0f, 1.0f, 0.08f), 1.0f * S);
		ChatPanelRect = FSlateRect(PanelX, ClosedTop, PanelX + PanelW, ClosedBottom);
	}

	// ---- header channel pills (clickable) only while the input is open
	if (bChatOpen)
	{
		static const EExoChatChannel Channels[NumChatChannels] = { EExoChatChannel::Global, EExoChatChannel::Local, EExoChatChannel::Team, EExoChatChannel::Direct };
		const float PillH = 22.0f * S;
		const float PillY = PanelTop + PadTop + (HeaderH - PillH) * 0.5f;
		float PillX = PanelX + PadX;
		for (int32 i = 0; i < NumChatChannels; ++i)
		{
			const EExoChatChannel Ch = Channels[i];
			const bool bActive = (CurrentChannel == Ch);
			const FString Label = ChannelFullLabel(Ch);
			const float TextW = ExoUI::MeasureText(Label, HeaderFont, bActive).X;
			const float PillW = TextW + 18.0f * S;
			const FSlateRect Rect(PillX, PillY, PillX + PillW, PillY + PillH);
			if (ChannelPillRects.IsValidIndex(i))
			{
				ChannelPillRects[i] = Rect;
			}
			const FLinearColor ChColor = ChannelColor(Ch);
			if (bActive)
			{
				ExoUI::DrawRounded(Out, LB, Geo, FVector2D(PillX, PillY), FVector2D(PillW, PillH), PillH * 0.5f, ChColor);
				DrawTextCenteredY(Out, LT, Geo, PillX + PillW * 0.5f, PillY + PillH * 0.5f, Label, HeaderFont, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), true, 0.5f, false);
			}
			else
			{
				ExoUI::DrawRounded(Out, LB, Geo, FVector2D(PillX, PillY), FVector2D(PillW, PillH), PillH * 0.5f, FLinearColor(1.0f, 1.0f, 1.0f, 0.05f), ExoUI::ColBorder, 1.0f * S);
				DrawTextCenteredY(Out, LT, Geo, PillX + PillW * 0.5f, PillY + PillH * 0.5f, Label, HeaderFont, ExoUI::ColTextDim, false, 0.5f, false);
			}
			PillX += PillW + 6.0f * S;
		}
	}

	// ---- message lines (oldest on top, newest at the bottom)
	for (int32 j = 0; j < Visible; ++j)
	{
		const FChatLine& Line = ChatLines[Start + j];
		const float LineTop = ListTop + j * LineH;
		const float CY = LineTop + LineH * 0.5f;
		// Older lines fade toward 45 % opacity; the newest line is fully opaque.
		const float AgeAlpha = (Visible > 1) ? FMath::Lerp(0.45f, 1.0f, static_cast<float>(j) / static_cast<float>(Visible - 1)) : 1.0f;
		const bool bShadow = !bChatOpen;

		const FLinearColor ChColor = ChannelColor(Line.Channel);
		const FLinearColor TimeColor = Fade(ExoUI::ColTextFaint, AgeAlpha);
		const FLinearColor SenderColor = Line.bSystem ? Fade(ExoUI::ColTextDim, AgeAlpha * 0.95f) : Fade(ExoUI::ColAccent, AgeAlpha);
		const FLinearColor BodyColor = Line.bSystem ? Fade(ExoUI::ColTextDim, AgeAlpha) : Fade(ExoUI::ColText, AgeAlpha);

		// [HH:MM]
		DrawTextCenteredY(Out, LT, Geo, InnerX, CY, Line.TimeText, TimeFont, TimeColor, false, 0.0f, bShadow);
		const float XAfterTime = InnerX + Line.TimeW + 5.0f * S;

		// Channel badge chip + sender name on the first line of each message; continuation lines are indented.
		if (Line.bFirstLine)
		{
			const FVector2D ChipPos(XAfterTime, CY - BadgeH * 0.5f);
			ExoUI::DrawRounded(Out, LT, Geo, ChipPos, FVector2D(Line.ChipW, BadgeH), BadgeH * 0.5f, Fade(ChColor, 0.20f * AgeAlpha), Fade(ChColor, 0.55f * AgeAlpha), 1.0f * S);
			DrawTextCenteredY(Out, LT + 1, Geo, ChipPos.X + Line.ChipW * 0.5f, CY, Line.Tag, BadgeFont, Fade(ChannelTextColor(Line.Channel), AgeAlpha), true, 0.5f, false);

			const float SenderX = XAfterTime + Line.ChipW + 5.0f * S;
			DrawTextCenteredY(Out, LT, Geo, SenderX, CY, Line.Sender, BodyFont, SenderColor, true, 0.0f, bShadow);
		}

		// Message body (hanging indent at the prefix width).
		DrawTextCenteredY(Out, LT, Geo, InnerX + Line.PrefixW, CY, Line.Body, BodyFont, BodyColor, false, 0.0f, bShadow);
	}

	// ---- "scroll to bottom" indicator
	if (bChatOpen && ScrollOffset > 0)
	{
		const FString Label = EXOLOC("вниз", "down");
		const float FontPx = 9.0f * S;
		const FVector2D TS = ExoUI::MeasureText(Label, FontPx, true);
		const float PillW = 12.0f * S + 8.0f * S + 4.0f * S + TS.X + 10.0f * S;
		const float PillH = 18.0f * S;
		const float PillX = (PanelLeft + PanelRight) * 0.5f - PillW * 0.5f;
		const float PillY = ListTop + ListH - PillH - 2.0f * S;
		ScrollDownRect = FSlateRect(PillX, PillY, PillX + PillW, PillY + PillH);
		ExoUI::DrawRounded(Out, LT + 1, Geo, FVector2D(PillX, PillY), FVector2D(PillW, PillH), PillH * 0.5f, FLinearColor(0.02f, 0.025f, 0.03f, 0.92f), Fade(ExoUI::ColAccent, 0.7f), 1.0f * S);
		// Small down-pointing triangle drawn as three shrinking strokes.
		const float TriCX = PillX + 10.0f * S;
		const float TriCY = PillY + PillH * 0.5f;
		for (int32 k = 0; k < 3; ++k)
		{
			const float T = (k + 0.5f) / 3.0f;
			const float HW = 3.6f * S * (1.0f - T * 0.85f);
			ExoUI::DrawLine(Out, LT + 2, Geo, FVector2D(TriCX - HW, TriCY - 2.6f * S + T * 4.4f * S), FVector2D(TriCX + HW, TriCY - 2.6f * S + T * 4.4f * S), ExoUI::ColAccent, 1.6f * S);
		}
		DrawTextCenteredY(Out, LT + 2, Geo, PillX + 22.0f * S, PillY + PillH * 0.5f, Label, FontPx, ExoUI::ColText, true, 0.0f, false);
	}

	// ---- input row
	if (bChatOpen)
	{
		const float InX = PanelX + PadX;
		const float InW = PanelW - 2.0f * PadX;
		const float InY = PanelBottom - PadBottom - InputH;
		const float InCY = InY + InputH * 0.5f;

		ExoUI::DrawRounded(Out, LT, Geo, FVector2D(InX, InY), FVector2D(InW, InputH), 9.0f * S, FLinearColor(0.075f, 0.082f, 0.096f, 0.92f), FLinearColor(1.0f, 1.0f, 1.0f, 0.22f), 1.0f * S);

		// Current-channel chip (click to cycle).
		const FString TagText = ChannelTag(CurrentChannel);
		const float ChipH = 20.0f * S;
		const float ChipW = FMath::Max(22.0f * S, ExoUI::MeasureText(TagText, 9.0f * S, true).X + 12.0f * S);
		const float ChipX = InX + 7.0f * S;
		const float ChipY = InCY - ChipH * 0.5f;
		InputChannelChipRect = FSlateRect(ChipX, ChipY, ChipX + ChipW, ChipY + ChipH);
		const FLinearColor ChColor = ChannelColor(CurrentChannel);
		ExoUI::DrawRounded(Out, LT + 1, Geo, FVector2D(ChipX, ChipY), FVector2D(ChipW, ChipH), ChipH * 0.5f, Fade(ChColor, 0.22f), Fade(ChColor, 0.70f), 1.0f * S);
		DrawTextCenteredY(Out, LT + 2, Geo, ChipX + ChipW * 0.5f, InCY, TagText, 9.0f * S, ChannelTextColor(CurrentChannel), true, 0.5f, false);

		const float TextX = ChipX + ChipW + 8.0f * S;
		const float TextAreaW = (InX + InW - 9.0f * S) - TextX;
		const float InputFont = 11.5f * S;
		float CaretX = TextX;

		if (InputBuffer.IsEmpty())
		{
			const FString Placeholder = (CurrentChannel == EExoChatChannel::Direct)
				? EXOLOC("Кому: Имя — текст", "To: Name — message")
				: (CurrentChannel == EExoChatChannel::Team
					? EXOLOC("Сообщение команде…", "Message to team…")
					: (CurrentChannel == EExoChatChannel::Local
						? EXOLOC("Локальное сообщение…", "Message nearby…")
						: EXOLOC("Сообщение…", "Message…")));
			DrawTextCenteredY(Out, LT + 2, Geo, TextX, InCY, ExoUI::Ellipsize(Placeholder, InputFont, false, TextAreaW), InputFont, FLinearColor(0.56f, 0.58f, 0.63f, 0.85f), false, 0.0f, false);
		}
		else
		{
			// Trim from the left while typing so the caret always stays visible at the right edge.
			FString Shown = InputBuffer;
			while (Shown.Len() > 1 && ExoUI::MeasureText(Shown, InputFont, false).X > TextAreaW)
			{
				Shown = Shown.Mid(1);
				if (Shown.Len() > 0 && Shown[0] >= 0xDC00 && Shown[0] <= 0xDFFF)
				{
					Shown = Shown.Mid(1);
				}
			}
			const float TextW = ExoUI::MeasureText(Shown, InputFont, false).X;
			ExoUI::DrawText(Out, LT + 2, Geo, FVector2D(TextX, InCY - ExoUI::MeasureText(Shown, InputFont, false).Y * 0.5f), Shown, InputFont, ExoUI::ColText, false, 0.0f, false);
			CaretX = TextX + TextW + 1.5f * S;
		}

		// Blinking orange caret.
		const bool bCaretOn = FMath::Fmod(static_cast<float>(FPlatformTime::Seconds()), 1.06f) < 0.56f;
		if (bCaretOn)
		{
			ExoUI::DrawRect(Out, LT + 3, Geo, FVector2D(CaretX, InCY - 8.0f * S), FVector2D(1.5f * S, 16.0f * S), ExoUI::ColAccent);
		}
	}
}

// ============================================================================ chat input handling
void SExoHud::AppendInputChar(TCHAR Char)
{
	const int32 MaxBufferLen = UExoChatComponent::MaxMessageLength + 28;
	if (InputBuffer.Len() >= MaxBufferLen)
	{
		return;
	}
	InputBuffer.AppendChar(Char);
	SentHistoryCursor = -1;
	ScrollOffset = 0;
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::RemoveLastInputChar()
{
	if (InputBuffer.IsEmpty())
	{
		return;
	}
	int32 Chop = 1;
	if (InputBuffer.Len() >= 2)
	{
		const TCHAR Last = InputBuffer[InputBuffer.Len() - 1];
		const TCHAR Prev = InputBuffer[InputBuffer.Len() - 2];
		if (Last >= 0xDC00 && Last <= 0xDFFF && Prev >= 0xD800 && Prev <= 0xDBFF)
		{
			Chop = 2;
		}
	}
	InputBuffer.LeftChopInline(Chop);
	SentHistoryCursor = -1;
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::PasteClipboard()
{
	FString Clip;
	FPlatformApplicationMisc::ClipboardPaste(Clip);
	if (Clip.IsEmpty())
	{
		return;
	}
	// Chat is single-line: newlines / tabs become spaces, other control characters are dropped.
	FString Clean;
	Clean.Reserve(Clip.Len());
	for (int32 i = 0; i < Clip.Len(); ++i)
	{
		TCHAR C = Clip[i];
		if (C == TEXT('\r') || C == TEXT('\n') || C == TEXT('\t'))
		{
			C = TEXT(' ');
		}
		if (C >= 32 && C != 127)
		{
			Clean.AppendChar(C);
		}
	}
	const int32 MaxBufferLen = UExoChatComponent::MaxMessageLength + 28;
	const int32 Room = MaxBufferLen - InputBuffer.Len();
	if (Room > 0 && !Clean.IsEmpty())
	{
		InputBuffer += Clean.Left(Room);
		SentHistoryCursor = -1;
		ScrollOffset = 0;
		Invalidate(EInvalidateWidgetReason::Paint);
	}
}

void SExoHud::CycleChannel(int32 Direction)
{
	const int32 Count = NumChatChannels;
	int32 Index = (static_cast<int32>(CurrentChannel) + Direction) % Count;
	if (Index < 0)
	{
		Index += Count;
	}
	CurrentChannel = static_cast<EExoChatChannel>(Index);
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::SelectChannel(EExoChatChannel NewChannel)
{
	CurrentChannel = NewChannel;
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::BrowseSentHistory(int32 Direction)
{
	if (SentHistory.Num() == 0)
	{
		return;
	}
	if (SentHistoryCursor == -1)
	{
		if (Direction > 0)
		{
			return; // already at the live draft
		}
		DraftBeforeHistory = InputBuffer;
		SentHistoryCursor = SentHistory.Num() - 1;
	}
	else
	{
		SentHistoryCursor += Direction;
		if (SentHistoryCursor < 0)
		{
			SentHistoryCursor = 0;
		}
		if (SentHistoryCursor >= SentHistory.Num())
		{
			SentHistoryCursor = -1;
			InputBuffer = DraftBeforeHistory;
			Invalidate(EInvalidateWidgetReason::Paint);
			return;
		}
	}
	if (SentHistory.IsValidIndex(SentHistoryCursor))
	{
		InputBuffer = SentHistory[SentHistoryCursor];
	}
	ScrollOffset = 0;
	Invalidate(EInvalidateWidgetReason::Paint);
}

void SExoHud::ScrollChat(int32 DeltaLines)
{
	const int32 NewOffset = FMath::Clamp(ScrollOffset + DeltaLines, 0, FMath::Max(0, ChatCacheMaxScroll));
	if (NewOffset != ScrollOffset)
	{
		ScrollOffset = NewOffset;
		Invalidate(EInvalidateWidgetReason::Paint);
	}
}

void SExoHud::SubmitChatInput()
{
	UExoUISubsystem* U = UI.Get();
	AExoPlayerController* PC = U ? U->GetExoPC() : nullptr;
	if (!U || !PC)
	{
		return;
	}
	const FString Raw = InputBuffer.TrimStartAndEnd();
	if (Raw.IsEmpty())
	{
		// Second Enter on an empty buffer closes the chat input.
		U->CloseChatInput();
		InputBuffer.Reset();
		SentHistoryCursor = -1;
		DraftBeforeHistory.Reset();
		return;
	}

	EExoChatChannel Channel = CurrentChannel;
	FString Target;
	FString Text = Raw;

	// Optional slash commands: "/w <имя> <текст>" (Direct), "/g", "/l", "/t" switch the channel for this message only.
	FString Cmd;
	FString Rest;
	if (Raw.StartsWith(TEXT("/")) && SplitCommand(Raw, Cmd, Rest))
	{
		const FString CmdLower = Cmd.ToLower();
		if (CmdLower == TEXT("w") || CmdLower == TEXT("whisper") || CmdLower == TEXT("tell") || CmdLower == TEXT("pm") || CmdLower == TEXT("d") || CmdLower == TEXT("ш") || CmdLower == TEXT("лс"))
		{
			Channel = EExoChatChannel::Direct;
			Text = Rest;
		}
		else if (CmdLower == TEXT("g") || CmdLower == TEXT("global") || CmdLower == TEXT("о"))
		{
			Channel = EExoChatChannel::Global;
			Text = Rest;
		}
		else if (CmdLower == TEXT("l") || CmdLower == TEXT("local") || CmdLower == TEXT("л"))
		{
			Channel = EExoChatChannel::Local;
			Text = Rest;
		}
		else if (CmdLower == TEXT("t") || CmdLower == TEXT("team") || CmdLower == TEXT("к"))
		{
			Channel = EExoChatChannel::Team;
			Text = Rest;
		}
	}
	else if (Raw.StartsWith(TEXT("/")))
	{
		// "/w" with nothing after it: not a valid command, leave the draft untouched.
		if (Raw.TrimStartAndEnd().Equals(TEXT("/w"), ESearchCase::IgnoreCase))
		{
			return;
		}
	}

	if (Channel == EExoChatChannel::Direct)
	{
		FString ParsedTarget;
		FString ParsedText;
		if (!ParseDirectInput(Text, ParsedTarget, ParsedText))
		{
			// No recipient / no message: keep the draft so the player can fix it ("Имя текст" or "Имя: текст").
			return;
		}
		Target = ParsedTarget;
		Text = ParsedText;
	}

	if (UExoChatComponent* Chat = PC->GetChat())
	{
		Chat->SendChat(Channel, Text, Target);
	}

	// Remember the sent raw line for Up/Down recall; the message itself comes back through the server echo.
	SentHistory.Add(Raw);
	if (SentHistory.Num() > 30)
	{
		SentHistory.RemoveAt(0, SentHistory.Num() - 30);
	}
	SentHistoryCursor = -1;
	DraftBeforeHistory.Reset();
	InputBuffer.Reset();
	ScrollOffset = 0;
	Invalidate(EInvalidateWidgetReason::Paint);
	UE_LOG(LogExoHud, Log, TEXT("Chat submitted: channel=%d target='%s' text='%s'"), static_cast<int32>(Channel), *Target, *Text);
}

// ============================================================================ key events
FReply SExoHud::OnKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U || !U->IsChatInputOpen() || !U->IsHudVisible())
	{
		return FReply::Unhandled();
	}
	const TCHAR Char = InCharacterEvent.GetCharacter();
	// Ctrl+V arrives as SYN (0x16) on some platforms; handle it here as well as in OnKeyDown.
	if (Char == 0x16)
	{
		PasteClipboard();
		return FReply::Handled();
	}
	if (Char < 32 || Char == 127)
	{
		return FReply::Handled();
	}
	AppendInputChar(Char);
	return FReply::Handled();
}

FReply SExoHud::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U || !U->IsChatInputOpen() || !U->IsHudVisible())
	{
		return FReply::Unhandled();
	}

	const FKey Key = InKeyEvent.GetKey();
	const bool bShift = InKeyEvent.IsShiftDown();
	const bool bCtrl = InKeyEvent.IsControlDown();

	if (Key == EKeys::Enter)
	{
		SubmitChatInput();
		return FReply::Handled();
	}
	if (Key == EKeys::Escape)
	{
		U->CloseChatInput();
		return FReply::Handled();
	}
	if (Key == EKeys::Tab)
	{
		CycleChannel(bShift ? -1 : 1);
		return FReply::Handled();
	}
	if (Key == EKeys::BackSpace)
	{
		RemoveLastInputChar();
		return FReply::Handled();
	}
	if (Key == EKeys::Up)
	{
		if (bCtrl)
		{
			ScrollChat(4);
		}
		else
		{
			BrowseSentHistory(-1);
		}
		return FReply::Handled();
	}
	if (Key == EKeys::Down)
	{
		if (bCtrl)
		{
			ScrollChat(-4);
		}
		else
		{
			BrowseSentHistory(1);
		}
		return FReply::Handled();
	}
	if (Key == EKeys::PageUp)
	{
		ScrollChat(4);
		return FReply::Handled();
	}
	if (Key == EKeys::PageDown)
	{
		ScrollChat(-4);
		return FReply::Handled();
	}
	if (Key == EKeys::V && bCtrl)
	{
		PasteClipboard();
		return FReply::Handled();
	}
	// Swallow every other key while typing so nothing leaks into gameplay.
	return FReply::Handled();
}

// ============================================================================ mouse events
FReply SExoHud::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U || !U->IsHudVisible())
	{
		return FReply::Unhandled();
	}
	const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	// Double right-click on a hotbar cell clears it (shared helper; works whenever the HUD receives the event, e.g. chat open).
	if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
	{
		FBox2D SlotRects[ExoUI::HotbarNumSlots];
		ExoUI::HotbarSlotRects(MyGeometry.GetLocalSize(), SlotRects);
		for (int32 i = 0; i < ExoUI::HotbarNumSlots; ++i)
		{
			if (Local.X >= SlotRects[i].Min.X && Local.X <= SlotRects[i].Max.X && Local.Y >= SlotRects[i].Min.Y && Local.Y <= SlotRects[i].Max.Y)
			{
				U->HandleHotbarRightClick(i);
				return FReply::Handled();
			}
		}
	}
	if (!U->IsChatInputOpen())
	{
		return FReply::Unhandled();
	}
	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		for (int32 i = 0; i < ChannelPillRects.Num() && i < NumChatChannels; ++i)
		{
			if (ChannelPillRects[i].ContainsPoint(Local))
			{
				SelectChannel(static_cast<EExoChatChannel>(i));
				return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
			}
		}
		if (InputChannelChipRect.ContainsPoint(Local))
		{
			CycleChannel(1);
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
		}
		if (ScrollDownRect.ContainsPoint(Local))
		{
			ScrollOffset = 0;
			Invalidate(EInvalidateWidgetReason::Paint);
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
		}
	}
	// While the chat input is open the HUD swallows mouse buttons and keeps keyboard focus.
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
}

FReply SExoHud::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	// The second click of a rapid right double-click arrives here in Slate: route it through the normal handler
	// (double right-click on a hotbar cell clears it).
	if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
	{
		return OnMouseButtonDown(MyGeometry, MouseEvent);
	}
	return FReply::Unhandled();
}

FReply SExoHud::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (U && U->IsChatInputOpen() && U->IsHudVisible())
	{
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

FReply SExoHud::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	// Informational only: the cursor is driven by Slate; never consume move events.
	return FReply::Unhandled();
}

FReply SExoHud::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	UExoUISubsystem* U = UI.Get();
	if (!U || !U->IsChatInputOpen() || !U->IsHudVisible())
	{
		return FReply::Unhandled();
	}
	const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	if (!ChatPanelRect.ContainsPoint(Local))
	{
		return FReply::Unhandled();
	}
	const float Delta = MouseEvent.GetWheelDelta();
	if (Delta != 0.0f)
	{
		ScrollChat(Delta > 0.0f ? 3 : -3);
	}
	return FReply::Handled();
}

// ============================================================================ factory
namespace ExoUI
{
	TSharedRef<SWidget> CreateHudWidget(UExoUISubsystem* UISubsystem)
	{
		return SNew(SExoHud, UISubsystem);
	}
}
