// ExoWorld Stage 4 — server-routed multiplayer chat (Global / Local / Team / Direct).
// Contract: Stage4/ExoChatComponent.h.
//
// Protocol summary
//  - SendChat(): authority routes directly through RouteServerMessage(); clients call Server_SendChat and only
//    render the message once the server echoes it back through Client_ReceiveChat (no local fake echo).
//  - Server_SendChat(): validates sender (owning controller, authority, live pawn), sanitises the text (control
//    characters stripped, whitespace collapsed, trimmed, truncated to MaxMessageLength, empty rejected) and applies
//    a per-sender real-time rate limit (MinSendIntervalSeconds between accepted messages; excess messages dropped).
//  - Routing (server):
//      Global  -> every ready player controller with a chat component (sender included).
//      Local   -> controllers whose pawn is within LocalRangeCm of the sender's pawn; each receiver gets its own copy
//                 with DistanceCm filled in (the sender itself is at distance 0, so it always gets its echo).
//      Team    -> TeamId == 0: system notice only to the sender ("Вы не в команде"); otherwise every controller with
//                 the same non-zero TeamId.
//      Direct  -> TargetName compared case-insensitively against other players' Profile->GetEffectiveName();
//                 multiple identical names resolve to the lowest PlayerId. Not found -> system notice to the sender.
//                 Found -> delivered to the target + echoed to the sender.
//  - Late join: on the listen host the local controller's chat component acts as the server history (it receives
//    every routed Global/System message). When a remote client's proxy component becomes ready (PlayerState + pawn
//    exist) the server copies the last <= 40 Global/System messages via Client_ReceiveChatHistory, which the client
//    merges (dedupe by SenderId + TimeSeconds + Text, chronological order, capped at MaxHistory).
#include "Stage4/ExoChatComponent.h"

#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Stage4/ExoProfileComponent.h"
#include "UI/ExoLocalization.h"
#include "World/ExoWorldManager.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "Algo/StableSort.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"

DEFINE_LOG_CATEGORY_STATIC(LogExoChat, Log, All);

// Named namespace (not anonymous): ExoWorld builds with unity files, so file-local helper names must be unique
// across all Stage 4 translation units.
namespace ExoChatPrivate
{
	constexpr int32 MaxBacklogMessages = 40;
	constexpr int32 MaxTargetNameLength = 32;

	const TCHAR* ChannelName(EExoChatChannel Channel)
	{
		switch (Channel)
		{
		case EExoChatChannel::Global: return TEXT("Global");
		case EExoChatChannel::Local:  return TEXT("Local");
		case EExoChatChannel::Team:   return TEXT("Team");
		case EExoChatChannel::Direct: return TEXT("Direct");
		default:                      return TEXT("?");
		}
	}

	bool IsIgnoredControlChar(TCHAR C)
	{
		if (C < 32 || C == 127)
		{
			return true;
		}
		// Zero-width, bidi embedding/override and BOM characters: invisible but can spoof names/messages.
		if ((C >= 0x200B && C <= 0x200F) || (C >= 0x202A && C <= 0x202E) || (C >= 0x2060 && C <= 0x2064) || C == 0xFEFF)
		{
			return true;
		}
		return false;
	}

	/** Strips control chars, maps tabs/newlines/NBSP to spaces, collapses whitespace runs, trims, truncates. */
	FString SanitizeChatText(const FString& In, int32 MaxLen)
	{
		FString Out;
		Out.Reserve(FMath::Min(In.Len(), MaxLen + 2));
		bool bPendingSpace = false;
		bool bHasContent = false;

		for (int32 Index = 0; Index < In.Len(); ++Index)
		{
			const TCHAR Raw = In[Index];
			TCHAR C = Raw;
			if (C == TEXT('\t') || C == TEXT('\r') || C == TEXT('\n') || C == 0x00A0 || C == 0x2028 || C == 0x2029 || C == 0x3000)
			{
				C = TEXT(' ');
			}
			else if (IsIgnoredControlChar(C))
			{
				continue;
			}

			if (C == TEXT(' '))
			{
				bPendingSpace = bHasContent;
				continue;
			}

			if (bPendingSpace)
			{
				if (Out.Len() >= MaxLen)
				{
					break;
				}
				Out.AppendChar(TEXT(' '));
				bPendingSpace = false;
			}
			if (Out.Len() >= MaxLen)
			{
				break;
			}
			Out.AppendChar(C);
			bHasContent = true;
		}

		// Never leave a dangling high surrogate when the text was cut in the middle of a surrogate pair.
		if (Out.Len() > 0)
		{
			const TCHAR Last = Out[Out.Len() - 1];
			if (Last >= 0xD800 && Last <= 0xDBFF)
			{
				Out.LeftChopInline(1);
			}
		}
		return Out;
	}

	FString SanitizeTargetName(const FString& In)
	{
		FString Clean = SanitizeChatText(In, MaxTargetNameLength);
		// Players often type «Имя» or "Имя" when addressing someone.
		Clean.TrimQuotesInline();
		Clean.TrimStartAndEndInline();
		return Clean;
	}

	FExoChatMessage MakeSystemMessage(EExoChatChannel Channel, const FString& Text, float TimeSeconds)
	{
		FExoChatMessage Msg;
		Msg.SenderName = EXOLOC("Система", "System");
		Msg.SenderId = 0;
		Msg.Channel = Channel;
		Msg.Text = Text;
		Msg.TimeSeconds = TimeSeconds;
		Msg.DistanceCm = 0.0f;
		Msg.bSystem = true;
		return Msg;
	}

	/** A player controller is considered reachable when it still has a PlayerState (fully logged in, not tearing down). */
	bool IsDeliverableController(const AExoPlayerController* PC)
	{
		return PC != nullptr && PC->GetChat() != nullptr && PC->PlayerState != nullptr;
	}

	/** Localizes "not found" notice: Игрок «X» не найден / Player "X" not found. */
	FString MakeNotFoundNotice(const FString& TargetName)
	{
		FString Shown = TargetName;
		if (Shown.Len() > MaxTargetNameLength)
		{
			Shown.LeftInline(MaxTargetNameLength);
		}
		return FString::Format(
			*EXOLOC("Игрок «{0}» не найден", "Player \"{0}\" not found"),
			FStringFormatOrderedArguments({Shown}));
	}

	/** Server-side: delivers a system notice (bSystem = true, SenderId = 0) with the given channel to one player. */
	void DeliverSystemTo(AExoPlayerController* Target, const FString& Text, EExoChatChannel Channel)
	{
		UWorld* World = Target ? Target->GetWorld() : nullptr;
		if (!World || !IsDeliverableController(Target))
		{
			return;
		}
		const FString Clean = SanitizeChatText(Text, UExoChatComponent::MaxMessageLength);
		if (Clean.IsEmpty())
		{
			return;
		}
		const FExoChatMessage Msg = MakeSystemMessage(Channel, Clean, World->GetTimeSeconds());
		Target->GetChat()->Client_ReceiveChat(Msg);
		UE_LOG(LogExoChat, Log, TEXT("[%s] (system -> %s): %s"), ChannelName(Channel), *Target->GetName(), *Clean);
	}

	/** Server-side direct-message target lookup among all OTHER players (case-insensitive on the effective name). */
	AExoPlayerController* FindPlayerByName(const UWorld* World, const FString& TargetName, const AExoPlayerController* Exclude)
	{
		if (!World || TargetName.IsEmpty())
		{
			return nullptr;
		}
		AExoPlayerController* Best = nullptr;
		int32 BestPlayerId = MAX_int32;
		for (TActorIterator<APlayerController> It(World); It; ++It)
		{
			AExoPlayerController* PC = Cast<AExoPlayerController>(*It);
			if (!PC || PC == Exclude || !IsDeliverableController(PC))
			{
				continue;
			}
			const UExoProfileComponent* Profile = PC->GetProfile();
			if (!Profile)
			{
				continue;
			}
			FString Name = Profile->GetEffectiveName();
			Name.TrimStartAndEndInline();
			if (!Name.Equals(TargetName, ESearchCase::IgnoreCase))
			{
				continue;
			}
			const int32 PlayerId = Profile->GetUniquePlayerId();
			// Deterministic resolution for duplicate display names: always the lowest PlayerId wins.
			if (Best == nullptr || PlayerId < BestPlayerId)
			{
				Best = PC;
				BestPlayerId = PlayerId;
			}
		}
		return Best;
	}
}

using namespace ExoChatPrivate;

UExoChatComponent::UExoChatComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	// The component tick only drives the late-join backlog handshake on the server (cheap, 4 Hz is plenty).
	PrimaryComponentTick.TickInterval = 0.25f;
}

void UExoChatComponent::BeginPlay()
{
	Super::BeginPlay();
	History.Reset();
	bHistorySent = false;
	LastHistorySentTime = -1000.0;
	LastSendRealTime = -1000.0;
}

void UExoChatComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	OnMessage.Clear();
	Super::EndPlay(EndPlayReason);
}

AExoPlayerController* UExoChatComponent::GetOwnerController() const
{
	return Cast<AExoPlayerController>(GetOwner());
}

// ============================================================================ tick: late-join backlog handshake
void UExoChatComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (bHistorySent)
	{
		return;
	}
	UWorld* World = GetWorld();
	AExoPlayerController* OwnerPC = GetOwnerController();
	if (!World || !OwnerPC || !OwnerPC->HasAuthority() || OwnerPC->IsLocalController())
	{
		return;
	}
	// This component lives on a remote client's player controller (server-side proxy on the listen host).
	// Wait until the client is actually ready (PlayerState replicated + pawn spawned) before sending the backlog.
	if (!OwnerPC->PlayerState || !OwnerPC->GetPawn())
	{
		return;
	}
	const double NowReal = FPlatformTime::Seconds();
	if (NowReal - LastHistorySentTime < 0.75)
	{
		return;
	}
	LastHistorySentTime = NowReal;

	// Locate the host's own chat component: it receives every routed Global/System message and is the server history.
	const UExoChatComponent* HostChat = nullptr;
	bool bHasLocalController = false;
	for (TActorIterator<APlayerController> It(World); It; ++It)
	{
		if (const AExoPlayerController* PC = Cast<AExoPlayerController>(*It))
		{
			if (PC->IsLocalController())
			{
				bHasLocalController = true;
				if (!HostChat && PC != OwnerPC && PC->GetChat())
				{
					HostChat = PC->GetChat();
				}
			}
		}
	}
	if (!bHasLocalController)
	{
		// Dedicated server (no local host player): there is no server history to replay; stop ticking.
		bHistorySent = true;
		return;
	}
	if (!HostChat)
	{
		return; // Host chat component not available yet; retry on the next tick.
	}

	TArray<FExoChatMessage> Backlog;
	const TArray<FExoChatMessage>& HostHistory = HostChat->GetHistory();
	for (int32 Index = 0; Index < HostHistory.Num(); ++Index)
	{
		const FExoChatMessage& Msg = HostHistory[Index];
		if (Msg.Channel == EExoChatChannel::Global || Msg.bSystem)
		{
			Backlog.Add(Msg);
		}
	}
	if (Backlog.Num() > MaxBacklogMessages)
	{
		Backlog.RemoveAt(0, Backlog.Num() - MaxBacklogMessages);
	}

	bHistorySent = true;
	Client_ReceiveChatHistory(Backlog);
	UE_LOG(LogExoChat, Log, TEXT("Late-join backlog sent to %s: %d message(s)."), *OwnerPC->GetName(), Backlog.Num());
}

// ============================================================================ send path
void UExoChatComponent::SendChat(EExoChatChannel Channel, const FString& Text, const FString& TargetName)
{
	AExoPlayerController* OwnerPC = GetOwnerController();
	if (!OwnerPC)
	{
		return;
	}
	// Server RPC: on the authority (standalone / listen host) the thunk executes Server_SendChat locally; on a
	// remote client it is sent to the server, which then echoes the accepted message back through Client_ReceiveChat.
	Server_SendChat(Channel, Text, TargetName);
}

void UExoChatComponent::Server_SendChat_Implementation(EExoChatChannel Channel, const FString& Text, const FString& TargetName)
{
	AExoPlayerController* OwnerPC = GetOwnerController();
	UWorld* World = GetWorld();
	if (!OwnerPC || !World || !OwnerPC->HasAuthority())
	{
		return;
	}

	// Sender validation: the owning controller must be a live, spawned player with an existing pawn.
	APawn* SenderPawn = OwnerPC->GetPawn();
	if (!SenderPawn || !IsValid(SenderPawn) || SenderPawn->IsActorBeingDestroyed())
	{
		return;
	}
	if (!OwnerPC->PlayerState)
	{
		return;
	}

	const FString CleanText = SanitizeChatText(Text, MaxMessageLength);
	if (CleanText.IsEmpty())
	{
		return;
	}

	// Rate limit: real time between accepted messages per sender. Excess sends are silently dropped.
	const double NowReal = FPlatformTime::Seconds();
	if (NowReal - LastSendRealTime < static_cast<double>(MinSendIntervalSeconds))
	{
		UE_LOG(LogExoChat, Verbose, TEXT("Chat from %s dropped by rate limit (%.3fs since last accepted message)."), *OwnerPC->GetName(), NowReal - LastSendRealTime);
		return;
	}
	LastSendRealTime = NowReal;

	// Stage 5.5 (Agent COMMANDS): a trimmed line starting with '/' is a server command, never broadcast as chat.
	if (CleanText.StartsWith(TEXT("/")))
	{
		ExecuteSlashCommandServer(OwnerPC, CleanText);
		return;
	}

	RouteServerMessage(OwnerPC, Channel, CleanText, TargetName);
}

// ============================================================================ server routing
void UExoChatComponent::RouteServerMessage(AExoPlayerController* Sender, EExoChatChannel Channel, const FString& Text, const FString& TargetName)
{
	UWorld* World = GetWorld();
	if (!World || !Sender)
	{
		return;
	}

	const UExoProfileComponent* SenderProfile = Sender->GetProfile();
	const FString SenderName = SanitizeChatText(SenderProfile ? SenderProfile->GetEffectiveName() : FString(TEXT("Player")), 32);
	const int32 SenderId = SenderProfile ? SenderProfile->GetUniquePlayerId() : 0;
	const float NowTime = World->GetTimeSeconds();

	FExoChatMessage Base;
	Base.SenderName = SenderName;
	Base.SenderId = SenderId;
	Base.Channel = Channel;
	Base.Text = Text;
	Base.TimeSeconds = NowTime;
	Base.DistanceCm = 0.0f;
	Base.bSystem = false;

	// Collect candidate player controllers once (server world: host + remote clients).
	TArray<AExoPlayerController*> Controllers;
	for (TActorIterator<APlayerController> It(World); It; ++It)
	{
		if (AExoPlayerController* PC = Cast<AExoPlayerController>(*It))
		{
			if (IsDeliverableController(PC))
			{
				Controllers.Add(PC);
			}
		}
	}

	switch (Channel)
	{
	case EExoChatChannel::Global:
	{
		for (AExoPlayerController* PC : Controllers)
		{
			PC->GetChat()->Client_ReceiveChat(Base);
		}
		break;
	}

	case EExoChatChannel::Local:
	{
		const APawn* SenderPawn = Sender->GetPawn();
		if (!SenderPawn)
		{
			// Validated in Server_SendChat, but never route a local message without a reference position.
			FExoChatMessage SelfCopy = Base;
			if (UExoChatComponent* SenderChat = Sender->GetChat())
			{
				SenderChat->Client_ReceiveChat(SelfCopy);
			}
			break;
		}
		const FVector SenderLocation = SenderPawn->GetActorLocation();
		const float RangeSq = LocalRangeCm * LocalRangeCm;
		bool bSenderIncluded = false;
		for (AExoPlayerController* PC : Controllers)
		{
			const APawn* OtherPawn = PC->GetPawn();
			if (!OtherPawn)
			{
				continue;
			}
			const float DistSq = static_cast<float>(FVector::DistSquared(OtherPawn->GetActorLocation(), SenderLocation));
			if (PC == Sender || DistSq <= RangeSq)
			{
				FExoChatMessage Copy = Base;
				Copy.DistanceCm = (PC == Sender) ? 0.0f : FMath::Sqrt(DistSq);
				PC->GetChat()->Client_ReceiveChat(Copy);
				bSenderIncluded = bSenderIncluded || (PC == Sender);
			}
		}
		if (!bSenderIncluded)
		{
			// The sender is always echoed (distance 0) even when its own controller was filtered out above.
			if (UExoChatComponent* SenderChat = Sender->GetChat())
			{
				SenderChat->Client_ReceiveChat(Base);
			}
		}
		break;
	}

	case EExoChatChannel::Team:
	{
		const int32 SenderTeam = SenderProfile ? SenderProfile->TeamId : 0;
		if (SenderTeam == 0)
		{
			DeliverSystemTo(Sender, EXOLOC("Вы не в команде", "You are not in a team"), EExoChatChannel::Team);
			break;
		}
		for (AExoPlayerController* PC : Controllers)
		{
			const UExoProfileComponent* OtherProfile = PC->GetProfile();
			if (OtherProfile && OtherProfile->TeamId == SenderTeam)
			{
				PC->GetChat()->Client_ReceiveChat(Base);
			}
		}
		break;
	}

	case EExoChatChannel::Direct:
	{
		const FString CleanTarget = SanitizeTargetName(TargetName);
		if (CleanTarget.IsEmpty())
		{
			DeliverSystemTo(Sender, EXOLOC("Не указано имя игрока", "No player name specified"), EExoChatChannel::Direct);
			break;
		}
		AExoPlayerController* Target = FindPlayerByName(World, CleanTarget, Sender);
		if (!Target)
		{
			DeliverSystemTo(Sender, MakeNotFoundNotice(CleanTarget), EExoChatChannel::Direct);
			break;
		}
		if (UExoChatComponent* TargetChat = Target->GetChat())
		{
			TargetChat->Client_ReceiveChat(Base);
		}
		if (Target != Sender)
		{
			// Echo to the sender so the sender's own history shows the direct message exactly as delivered.
			if (UExoChatComponent* SenderChat = Sender->GetChat())
			{
				SenderChat->Client_ReceiveChat(Base);
			}
		}
		break;
	}

	default:
		break;
	}

	UE_LOG(LogExoChat, Log, TEXT("[%s] %s (id=%d, team=%d): %s%s%s"),
		ChannelName(Channel), *SenderName, SenderId, SenderProfile ? SenderProfile->TeamId : 0, *Text,
		(Channel == EExoChatChannel::Direct && !TargetName.IsEmpty()) ? TEXT(" -> ") : TEXT(""),
		(Channel == EExoChatChannel::Direct && !TargetName.IsEmpty()) ? *TargetName : TEXT(""));
}

AExoPlayerController* UExoChatComponent::FindControllerByDisplayName(const FString& TargetName) const
{
	return FindPlayerByName(GetWorld(), SanitizeTargetName(TargetName), GetOwnerController());
}

void UExoChatComponent::SendSystemTo(AExoPlayerController* Target, const FString& Text)
{
	DeliverSystemTo(Target, Text, EExoChatChannel::Global);
}

// ============================================================================ client receive path
void UExoChatComponent::Client_ReceiveChat_Implementation(const FExoChatMessage& Message)
{
	AppendMessage(Message);
	OnMessage.Broadcast(Message);
}

void UExoChatComponent::Client_ReceiveChatHistory_Implementation(const TArray<FExoChatMessage>& Messages)
{
	if (Messages.Num() == 0)
	{
		return;
	}

	auto IsSameMessage = [](const FExoChatMessage& A, const FExoChatMessage& B) -> bool
	{
		return A.SenderId == B.SenderId
			&& FMath::IsNearlyEqual(A.TimeSeconds, B.TimeSeconds, 0.0005f)
			&& A.Text.Equals(B.Text, ESearchCase::CaseSensitive);
	};

	TArray<FExoChatMessage> Added;
	for (int32 Index = 0; Index < Messages.Num(); ++Index)
	{
		const FExoChatMessage& Msg = Messages[Index];
		bool bDuplicate = false;
		for (const FExoChatMessage& Existing : History)
		{
			if (IsSameMessage(Existing, Msg))
			{
				bDuplicate = true;
				break;
			}
		}
		if (!bDuplicate)
		{
			for (const FExoChatMessage& Pending : Added)
			{
				if (IsSameMessage(Pending, Msg))
				{
					bDuplicate = true;
					break;
				}
			}
		}
		if (!bDuplicate)
		{
			Added.Add(Msg);
		}
	}
	if (Added.Num() == 0)
	{
		return;
	}

	History.Append(Added);
	// Keep chronological order (stable so equal timestamps preserve the server's routing order).
	Algo::StableSort(History, [](const FExoChatMessage& A, const FExoChatMessage& B)
	{
		return A.TimeSeconds < B.TimeSeconds;
	});
	if (History.Num() > MaxHistory)
	{
		History.RemoveAt(0, History.Num() - MaxHistory, EAllowShrinking::No);
	}

	for (const FExoChatMessage& Msg : Added)
	{
		// Only broadcast messages that survived the history cap (ancient backlog entries may have been trimmed).
		bool bStillPresent = false;
		for (const FExoChatMessage& Kept : History)
		{
			if (IsSameMessage(Kept, Msg))
			{
				bStillPresent = true;
				break;
			}
		}
		if (bStillPresent)
		{
			OnMessage.Broadcast(Msg);
		}
	}
	UE_LOG(LogExoChat, Verbose, TEXT("Chat history merged: %d new message(s), history size %d."), Added.Num(), History.Num());
}

void UExoChatComponent::AddLocalNotice(const FString& Text)
{
	UWorld* World = GetWorld();
	const FString Clean = SanitizeChatText(Text, MaxMessageLength);
	if (Clean.IsEmpty())
	{
		return;
	}
	const FExoChatMessage Msg = MakeSystemMessage(EExoChatChannel::Global, Clean, World ? World->GetTimeSeconds() : 0.0f);
	AppendMessage(Msg);
	OnMessage.Broadcast(Msg);
}

void UExoChatComponent::AppendMessage(const FExoChatMessage& Message)
{
	if (History.Num() >= MaxHistory)
	{
		History.RemoveAt(0, History.Num() - MaxHistory + 1, EAllowShrinking::No);
	}
	History.Add(Message);
}

// ============================================================================ Stage 5.5 slash commands (Agent COMMANDS)
//
// A chat line starting with '/' is intercepted on the server in Server_SendChat (after the same sender validation,
// length cap and 0.45 s rate limit as normal chat) and is NEVER broadcast. ExecuteSlashCommandServer parses it
// (case-insensitive, RU/EN aliases) and answers only the requester with «Сервер»/«Server» system notices
// (bSystem = true, SenderId = 0) delivered through Client_ReceiveChat, so every line lands in the chat log and in the
// on-screen chat history. One ChatCmd log line per command:
//   LogExoWorld: ChatCmd: player <name> (id=<n>) /time set noon -> time set to 12:00 (Day) via UExoTimeSubsystem
// All effects are server-authoritative: time goes through UExoTimeSubsystem, gamemode through
// AExoPlayerController::SetGamemodeServer, teleports through TeleportPawnServer, /kill and /heal through
// UExoProfileComponent. Singleplayer / listen host execute the same code locally; remote clients use the same
// Server_SendChat path.

namespace ExoChatCommands
{
	constexpr double MaxTeleportMeters = 50000.0;
	constexpr float MaxTimeAddHours = 100000.0f;

	/** Server: delivers one notice line to the requester with the «Сервер»/«Server» sender (bSystem = true). */
	void ReplyTo(AExoPlayerController* Sender, const FString& Line)
	{
		UWorld* World = Sender ? Sender->GetWorld() : nullptr;
		if (!World || !Sender || !Sender->GetChat() || !Sender->PlayerState)
		{
			return;
		}
		const FString Clean = ExoChatPrivate::SanitizeChatText(Line, UExoChatComponent::MaxMessageLength);
		if (Clean.IsEmpty())
		{
			return;
		}
		FExoChatMessage Msg;
		Msg.SenderName = EXOLOC("Сервер", "Server");
		Msg.SenderId = 0;
		Msg.Channel = EExoChatChannel::Global;
		Msg.Text = Clean;
		Msg.TimeSeconds = World->GetTimeSeconds();
		Msg.DistanceCm = 0.0f;
		Msg.bSystem = true;
		Sender->GetChat()->Client_ReceiveChat(Msg);
		UE_LOG(LogExoChat, Log, TEXT("[Server -> %s]: %s"), *Sender->GetName(), *Clean);
	}

	/**
	 * Stage 5.6 hotfix: only the server owner may run slash commands.
	 *  - Standalone single-player / listen host: the host's own controller is the local controller on the server.
	 *  - Server with no local host player (dedicated): the owner is the only connected player (no other clients).
	 */
	bool IsServerOwnerController(const AExoPlayerController* Sender)
	{
		if (!Sender || !Sender->HasAuthority())
		{
			return false;
		}
		if (Sender->IsLocalController())
		{
			return true;
		}
		const UWorld* World = Sender->GetWorld();
		if (!World)
		{
			return false;
		}
		int32 NumControllers = 0;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (It->Get())
			{
				++NumControllers;
			}
		}
		return NumControllers == 1;
	}

	FString WrapClock(float Hours)
	{
		float Wrapped = FMath::Fmod(Hours, 24.0f);
		if (Wrapped < 0.0f)
		{
			Wrapped += 24.0f;
		}
		int32 Minutes = FMath::RoundToInt(Wrapped * 60.0f) % 1440;
		if (Minutes < 0)
		{
			Minutes += 1440;
		}
		return FString::Printf(TEXT("%02d:%02d"), Minutes / 60, Minutes % 60);
	}

	/** Phase of the day for the clock: Утро 06-12, День 12-18, Вечер 18-22, Ночь 22-06. */
	const TCHAR* PhaseLogName(float Hours)
	{
		float Wrapped = FMath::Fmod(Hours, 24.0f);
		if (Wrapped < 0.0f)
		{
			Wrapped += 24.0f;
		}
		if (Wrapped >= 6.0f && Wrapped < 12.0f)
		{
			return TEXT("Morning");
		}
		if (Wrapped >= 12.0f && Wrapped < 18.0f)
		{
			return TEXT("Day");
		}
		if (Wrapped >= 18.0f && Wrapped < 22.0f)
		{
			return TEXT("Evening");
		}
		return TEXT("Night");
	}

	FString PhaseLocalized(float Hours)
	{
		const FString LogName = PhaseLogName(Hours);
		if (LogName == TEXT("Morning"))
		{
			return EXOLOC("Утро", "Morning");
		}
		if (LogName == TEXT("Day"))
		{
			return EXOLOC("День", "Day");
		}
		if (LogName == TEXT("Evening"))
		{
			return EXOLOC("Вечер", "Evening");
		}
		return EXOLOC("Ночь", "Night");
	}

	bool TryParseFloatStrict(const FString& In, float& Out)
	{
		const FString S = In.TrimStartAndEnd();
		if (S.IsEmpty() || !S.IsNumeric())
		{
			return false;
		}
		const double V = FCString::Atod(*S);
		if (!FMath::IsFinite(V))
		{
			return false;
		}
		Out = static_cast<float>(V);
		return true;
	}

	bool IsAllDigits(const FString& S)
	{
		if (S.IsEmpty())
		{
			return false;
		}
		for (int32 Index = 0; Index < S.Len(); ++Index)
		{
			if (S[Index] < TEXT('0') || S[Index] > TEXT('9'))
			{
				return false;
			}
		}
		return true;
	}

	/**
	 * Parses a /time set value into hours 0..24:
	 *  keywords (day 09:00, noon 12:00, evening/sunset 18:00, night 22:00, midnight 00:00, sunrise/dawn 06:00 + RU),
	 *  "HH:MM" (0..23 : 0..59) or decimal hours 0..24 (24 wraps to 0).
	 */
	bool TryParseTimeOfDay(const FString& In, float& OutHours)
	{
		const FString S = In.TrimStartAndEnd().ToLower();
		if (S.IsEmpty())
		{
			return false;
		}
		if (S == TEXT("day") || S == TEXT("день"))
		{
			OutHours = 9.0f;
			return true;
		}
		if (S == TEXT("noon") || S == TEXT("midday") || S == TEXT("полдень"))
		{
			OutHours = 12.0f;
			return true;
		}
		if (S == TEXT("evening") || S == TEXT("sunset") || S == TEXT("вечер") || S == TEXT("закат"))
		{
			OutHours = 18.0f;
			return true;
		}
		if (S == TEXT("night") || S == TEXT("ночь"))
		{
			OutHours = 22.0f;
			return true;
		}
		if (S == TEXT("midnight") || S == TEXT("полночь"))
		{
			OutHours = 0.0f;
			return true;
		}
		if (S == TEXT("sunrise") || S == TEXT("dawn") || S == TEXT("рассвет") || S == TEXT("утро"))
		{
			OutHours = 6.0f;
			return true;
		}
		if (S.Contains(TEXT(":")))
		{
			FString Left;
			FString Right;
			if (!S.Split(TEXT(":"), &Left, &Right) || !IsAllDigits(Left) || !IsAllDigits(Right))
			{
				return false;
			}
			if (Left.Len() > 2 || Right.Len() > 2)
			{
				return false;
			}
			const int32 H = FCString::Atoi(*Left);
			const int32 M = FCString::Atoi(*Right);
			if (H < 0 || H > 23 || M < 0 || M > 59)
			{
				return false;
			}
			OutHours = static_cast<float>(H) + static_cast<float>(M) / 60.0f;
			return true;
		}
		float Hours = 0.0f;
		if (!TryParseFloatStrict(S, Hours) || Hours < 0.0f || Hours > 24.0f)
		{
			return false;
		}
		OutHours = (Hours >= 24.0f) ? 0.0f : Hours;
		return true;
	}

	const TCHAR* GamemodeLogName(uint8 Mode)
	{
		switch (Mode)
		{
		case 1: return TEXT("creative");
		case 2: return TEXT("adventure");
		case 3: return TEXT("spectator");
		default: return TEXT("survival");
		}
	}

	void HandleHelp(AExoPlayerController* Sender, FString& OutLog)
	{
		const TArray<FString> Lines = {
			EXOLOC("Команды ExoWorld (регистр не важен):", "ExoWorld commands (case-insensitive):"),
			EXOLOC("Команды выполняет только владелец сервера", "Only the server owner can execute commands"),
			EXOLOC("/time set <day|noon|evening|night|midnight|sunrise|sunset|0-24|HH:MM> — установить время", "/time set <day|noon|evening|night|midnight|sunrise|sunset|0-24|HH:MM> — set the time of day"),
			EXOLOC("/time add <часы> — сдвинуть время (можно отрицательное)", "/time add <hours> — shift time (negative allowed)"),
			EXOLOC("/time [get] — текущее время, фаза и цикл", "/time [get] — current time, phase and cycle"),
			EXOLOC("/time cycle <on|off> — смена дня и ночи вкл/выкл", "/time cycle <on|off> — day/night cycle on/off"),
			EXOLOC("/gamemode <0|1|2|3|survival|creative|adventure|spectator> (или /gm) — режим игры", "/gamemode <0|1|2|3|survival|creative|adventure|spectator> (or /gm) — gamemode"),
			EXOLOC("/gamemode — показать текущий режим", "/gamemode — show the current gamemode"),
			EXOLOC("/seed — зерно мира", "/seed — world seed"),
			EXOLOC("/tp <x> <y> <z> — телепорт (метры от центра мира)", "/tp <x> <y> <z> — teleport (metres from world origin)"),
			EXOLOC("/tp <ник> — телепорт к игроку", "/tp <playerName> — teleport to a player"),
			EXOLOC("/kill — убить себя", "/kill — kill yourself"),
			EXOLOC("/heal — восстановить здоровье, воду и энергию", "/heal — restore health, water and energy"),
		};
		for (const FString& Line : Lines)
		{
			ReplyTo(Sender, Line);
		}
		OutLog = FString::Printf(TEXT("help shown (%d lines)"), Lines.Num());
	}

	void HandleTime(AExoPlayerController* Sender, const TArray<FString>& Args, FString& OutLog)
	{
		UWorld* World = Sender->GetWorld();
		UExoTimeSubsystem* TimeSys = UExoTimeSubsystem::Get(World);
		if (!TimeSys)
		{
			OutLog = TEXT("error: time subsystem unavailable");
			ReplyTo(Sender, EXOLOC("Ошибка: подсистема времени недоступна", "Error: time subsystem is unavailable"));
			return;
		}
		const FString Sub = Args.Num() > 0 ? Args[0].ToLower() : FString(TEXT("get"));
		if (Sub == TEXT("get") || Sub == TEXT("show") || Sub == TEXT("показать"))
		{
			const float Hours = TimeSys->GetTimeOfDayHours();
			const bool bCycle = TimeSys->IsTimeCycleEnabled();
			OutLog = FString::Printf(TEXT("time=%s (%s) cycle=%s"), *WrapClock(Hours), PhaseLogName(Hours), bCycle ? TEXT("on") : TEXT("off"));
			const FString CycleText = bCycle ? EXOLOC("вкл", "on") : EXOLOC("выкл", "off");
			ReplyTo(Sender, FString::Format(*EXOLOC("Время: {0} ({1}), смена дня и ночи: {2}", "Time: {0} ({1}), day/night cycle: {2}"),
				FStringFormatOrderedArguments({ WrapClock(Hours), PhaseLocalized(Hours), CycleText })));
			return;
		}
		if (Sub == TEXT("set") || Sub == TEXT("установить"))
		{
			float Hours = 0.0f;
			if (Args.Num() < 2 || !TryParseTimeOfDay(Args[1], Hours))
			{
				OutLog = (Args.Num() < 2) ? FString(TEXT("error: missing time value")) : FString::Printf(TEXT("error: invalid time value '%s'"), *Args[1]);
				ReplyTo(Sender, EXOLOC("Укажите время: day, noon, evening, night, midnight, sunrise, 0-24 или HH:MM", "Specify a time: day, noon, evening, night, midnight, sunrise, 0-24 or HH:MM"));
				return;
			}
			TimeSys->SetTimeOfDayHours(Hours);
			OutLog = FString::Printf(TEXT("time set to %s (%s) via UExoTimeSubsystem"), *WrapClock(Hours), PhaseLogName(Hours));
			ReplyTo(Sender, FString::Format(*EXOLOC("Время установлено: {0} ({1})", "Time set to {0} ({1})"),
				FStringFormatOrderedArguments({ WrapClock(Hours), PhaseLocalized(Hours) })));
			return;
		}
		if (Sub == TEXT("add") || Sub == TEXT("добавить"))
		{
			float Delta = 0.0f;
			if (Args.Num() < 2 || !TryParseFloatStrict(Args[1], Delta) || FMath::Abs(Delta) > MaxTimeAddHours)
			{
				OutLog = (Args.Num() < 2) ? FString(TEXT("error: missing hours value")) : FString::Printf(TEXT("error: invalid hours value '%s'"), *Args[1]);
				ReplyTo(Sender, EXOLOC("Укажите часы: /time add <часы> (можно отрицательное, например -2)", "Specify hours: /time add <hours> (negative allowed, e.g. -2)"));
				return;
			}
			const float Before = TimeSys->GetTimeOfDayHours();
			TimeSys->AddTimeHours(Delta);
			const float After = TimeSys->GetTimeOfDayHours();
			OutLog = FString::Printf(TEXT("time add %+.2f h: %s (%s) -> %s (%s)"), Delta, *WrapClock(Before), PhaseLogName(Before), *WrapClock(After), PhaseLogName(After));
			ReplyTo(Sender, FString::Format(*EXOLOC("Время: {0} ({1}) — сдвиг {2} ч", "Time: {0} ({1}) — shifted {2} h"),
				FStringFormatOrderedArguments({ WrapClock(After), PhaseLocalized(After), FString::Printf(TEXT("%+.2f"), Delta) })));
			return;
		}
		if (Sub == TEXT("cycle") || Sub == TEXT("цикл"))
		{
			const FString Value = Args.Num() > 1 ? Args[1].ToLower() : FString();
			bool bEnable = false;
			if (Value == TEXT("on") || Value == TEXT("1") || Value == TEXT("true") || Value == TEXT("вкл") || Value == TEXT("включить"))
			{
				bEnable = true;
			}
			else if (Value == TEXT("off") || Value == TEXT("0") || Value == TEXT("false") || Value == TEXT("выкл") || Value == TEXT("выключить"))
			{
				bEnable = false;
			}
			else
			{
				OutLog = TEXT("error: invalid /time cycle value");
				ReplyTo(Sender, EXOLOC("Использование: /time cycle <on|off>", "Usage: /time cycle <on|off>"));
				return;
			}
			TimeSys->SetTimeCycleEnabled(bEnable);
			OutLog = FString::Printf(TEXT("time cycle %s"), bEnable ? TEXT("ON") : TEXT("OFF"));
			ReplyTo(Sender, bEnable
				? EXOLOC("Смена дня и ночи включена", "Day/night cycle ON")
				: EXOLOC("Смена дня и ночи выключена", "Day/night cycle OFF"));
			return;
		}
		OutLog = FString::Printf(TEXT("error: unknown /time subcommand '%s'"), *Sub);
		ReplyTo(Sender, EXOLOC("Использование: /time [get] | /time set <значение> | /time add <часы> | /time cycle <on|off>", "Usage: /time [get] | /time set <value> | /time add <hours> | /time cycle <on|off>"));
	}

	void HandleGamemode(AExoPlayerController* Sender, const TArray<FString>& Args, FString& OutLog)
	{
		if (Args.Num() == 0)
		{
			const uint8 Mode = static_cast<uint8>(FMath::Clamp(Sender->GetGamemode(), 0, 3));
			OutLog = FString::Printf(TEXT("gamemode=%s (%d)"), GamemodeLogName(Mode), static_cast<int32>(Mode));
			ReplyTo(Sender, FString::Format(*EXOLOC("Режим игры: {0}", "Gamemode: {0}"),
				FStringFormatOrderedArguments({ AExoPlayerController::GetGamemodeDisplayName(Mode) })));
			return;
		}
		uint8 NewMode = 0;
		if (!AExoPlayerController::ParseGamemode(Args[0], NewMode))
		{
			OutLog = FString::Printf(TEXT("error: unknown gamemode '%s'"), *Args[0]);
			ReplyTo(Sender, FString::Format(*EXOLOC("Неизвестный режим «{0}». Доступно: 0 survival, 1 creative, 2 adventure, 3 spectator", "Unknown gamemode \"{0}\". Use 0 survival, 1 creative, 2 adventure, 3 spectator"),
				FStringFormatOrderedArguments({ Args[0] })));
			return;
		}
		if (!Sender->HasAuthority())
		{
			OutLog = TEXT("error: not authoritative");
			ReplyTo(Sender, EXOLOC("Ошибка: команда доступна только на сервере", "Error: server only"));
			return;
		}
		Sender->SetGamemodeServer(NewMode);
		OutLog = FString::Printf(TEXT("gamemode set to %s (%d)"), GamemodeLogName(NewMode), static_cast<int32>(NewMode));
		ReplyTo(Sender, FString::Format(*EXOLOC("Режим игры: {0}", "Gamemode: {0}"),
			FStringFormatOrderedArguments({ AExoPlayerController::GetGamemodeDisplayName(NewMode) })));
	}

	void HandleSeed(AExoPlayerController* Sender, FString& OutLog)
	{
		uint32 Seed = 0;
		bool bFound = false;
		if (AExoWorldManager* Manager = AExoWorldManager::Find(Sender->GetWorld()))
		{
			if (Manager->IsWorldReady() || Manager->GetWorldSeed() != 0)
			{
				Seed = Manager->GetWorldSeed();
				bFound = true;
			}
		}
		if (!bFound)
		{
			if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
			{
				Seed = static_cast<uint32>(FMath::Max(0, Settings->WorldSeed));
			}
		}
		OutLog = FString::Printf(TEXT("seed=%u"), Seed);
		ReplyTo(Sender, FString::Format(*EXOLOC("Зерно мира: {0}", "World seed: {0}"),
			FStringFormatOrderedArguments({ FString::Printf(TEXT("%u"), Seed) })));
	}

	void HandleTp(AExoPlayerController* Sender, const TArray<FString>& Args, FString& OutLog)
	{
		if (Args.Num() == 3)
		{
			float X = 0.0f;
			float Y = 0.0f;
			float Z = 0.0f;
			if (TryParseFloatStrict(Args[0], X) && TryParseFloatStrict(Args[1], Y) && TryParseFloatStrict(Args[2], Z))
			{
				if (FMath::Abs(X) > MaxTeleportMeters || FMath::Abs(Y) > MaxTeleportMeters || FMath::Abs(Z) > MaxTeleportMeters)
				{
					OutLog = TEXT("error: coordinates out of range");
					ReplyTo(Sender, FString::Format(*EXOLOC("Слишком далеко: |координата| <= {0} м", "Too far: |coordinate| <= {0} m"),
						FStringFormatOrderedArguments({ FString::Printf(TEXT("%.0f"), MaxTeleportMeters) })));
					return;
				}
				const FVector TargetCm(static_cast<double>(X) * 100.0, static_cast<double>(Y) * 100.0, static_cast<double>(Z) * 100.0);
				if (!Sender->TeleportPawnServer(TargetCm))
				{
					OutLog = TEXT("error: teleport failed (no pawn)");
					ReplyTo(Sender, EXOLOC("Ошибка телепорта: нет персонажа", "Teleport failed: no pawn"));
					return;
				}
				OutLog = FString::Printf(TEXT("teleported to (%.2f, %.2f, %.2f) m = (%.0f, %.0f, %.0f) cm"), X, Y, Z, TargetCm.X, TargetCm.Y, TargetCm.Z);
				ReplyTo(Sender, FString::Format(*EXOLOC("Телепорт: {0}, {1}, {2} м", "Teleported to {0}, {1}, {2} m"),
					FStringFormatOrderedArguments({ FString::Printf(TEXT("%.2f"), X), FString::Printf(TEXT("%.2f"), Y), FString::Printf(TEXT("%.2f"), Z) })));
				return;
			}
			OutLog = FString::Printf(TEXT("error: invalid coordinates (%s %s %s)"), *Args[0], *Args[1], *Args[2]);
			ReplyTo(Sender, EXOLOC("Использование: /tp <x> <y> <z> (метры) или /tp <ник>", "Usage: /tp <x> <y> <z> (metres) or /tp <playerName>"));
			return;
		}
		if (Args.Num() == 0)
		{
			OutLog = TEXT("error: missing arguments");
			ReplyTo(Sender, EXOLOC("Использование: /tp <x> <y> <z> (метры) или /tp <ник>", "Usage: /tp <x> <y> <z> (metres) or /tp <playerName>"));
			return;
		}
		const FString Name = ExoChatPrivate::SanitizeTargetName(FString::Join(Args, TEXT(" ")));
		AExoPlayerController* Target = ExoChatPrivate::FindPlayerByName(Sender->GetWorld(), Name, Sender);
		if (!Target)
		{
			OutLog = FString::Printf(TEXT("error: player '%s' not found"), *Name);
			ReplyTo(Sender, ExoChatPrivate::MakeNotFoundNotice(Name));
			return;
		}
		APawn* TargetPawn = Target->GetPawn();
		APawn* SenderPawn = Sender->GetPawn();
		if (!TargetPawn || !SenderPawn)
		{
			OutLog = TEXT("error: teleport failed (player pawn missing)");
			ReplyTo(Sender, EXOLOC("Ошибка телепорта: персонаж игрока недоступен", "Teleport failed: player pawn missing"));
			return;
		}
		// Stand 1.2 m to the side of the target so the two capsules do not overlap.
		const FVector Right = FRotationMatrix(FRotator(0.0f, TargetPawn->GetActorRotation().Yaw, 0.0f)).GetUnitAxis(EAxis::Y);
		const FVector Dest = TargetPawn->GetActorLocation() + Right * 120.0;
		if (!Sender->TeleportPawnServer(Dest))
		{
			OutLog = TEXT("error: teleport failed");
			ReplyTo(Sender, EXOLOC("Ошибка телепорта", "Teleport failed"));
			return;
		}
		const UExoProfileComponent* TargetProfile = Target->GetProfile();
		const FString TargetName = TargetProfile ? TargetProfile->GetEffectiveName() : Name;
		OutLog = FString::Printf(TEXT("teleported to player %s at (%.0f, %.0f, %.0f) cm"), *TargetName, Dest.X, Dest.Y, Dest.Z);
		ReplyTo(Sender, FString::Format(*EXOLOC("Телепорт к игроку {0}", "Teleported to player {0}"),
			FStringFormatOrderedArguments({ TargetName })));
	}

	void HandleKill(AExoPlayerController* Sender, FString& OutLog)
	{
		UExoProfileComponent* Profile = Sender->GetProfile();
		if (!Profile)
		{
			OutLog = TEXT("error: profile unavailable");
			ReplyTo(Sender, EXOLOC("Ошибка: профиль недоступен", "Error: profile unavailable"));
			return;
		}
		if (Profile->IsDead() || Sender->IsDead())
		{
			OutLog = TEXT("already dead");
			ReplyTo(Sender, EXOLOC("Вы уже мертвы", "You are already dead"));
			return;
		}
		// Server_Kill bypasses the Creative / Spectator damage immunity on purpose: /kill always works.
		Profile->Server_Kill(TEXT("command"));
		OutLog = FString::Printf(TEXT("killed self (health=%.0f, dead=%d, gamemode=%s)"), Profile->Health, Profile->IsDead() ? 1 : 0, GamemodeLogName(static_cast<uint8>(FMath::Clamp(Sender->GetGamemode(), 0, 3))));
		ReplyTo(Sender, EXOLOC("Вы убиты", "You killed yourself"));
	}

	void HandleHeal(AExoPlayerController* Sender, FString& OutLog)
	{
		UExoProfileComponent* Profile = Sender->GetProfile();
		if (!Profile)
		{
			OutLog = TEXT("error: profile unavailable");
			ReplyTo(Sender, EXOLOC("Ошибка: профиль недоступен", "Error: profile unavailable"));
			return;
		}
		const float BeforeHealth = Profile->Health;
		const float BeforeWater = Profile->Water;
		const float BeforeEnergy = Profile->Energy;
		if (!Profile->Server_Heal())
		{
			OutLog = FString::Printf(TEXT("error: cannot heal while dead (dead=%d, health=%.0f)"), Profile->IsDead() ? 1 : 0, Profile->Health);
			ReplyTo(Sender, EXOLOC("Нельзя вылечиться, пока вы мертвы — сначала возродитесь", "Cannot heal while dead — respawn first"));
			return;
		}
		OutLog = FString::Printf(TEXT("healed: health %.0f->100, water %.0f->100, energy %.0f->100"), BeforeHealth, BeforeWater, BeforeEnergy);
		ReplyTo(Sender, EXOLOC("Здоровье, вода и энергия восстановлены (100)", "Health, water and energy restored (100)"));
	}
}

void UExoChatComponent::ExecuteSlashCommandServer(AExoPlayerController* Sender, const FString& CommandLine)
{
	UWorld* World = GetWorld();
	if (!World || !Sender || !Sender->HasAuthority() || !Sender->PlayerState)
	{
		return;
	}
	const UExoProfileComponent* SenderProfile = Sender->GetProfile();
	const FString PlayerName = SenderProfile ? SenderProfile->GetEffectiveName() : FString(TEXT("Player"));
	const int32 PlayerId = SenderProfile ? SenderProfile->GetUniquePlayerId() : 0;

	TArray<FString> Tokens;
	CommandLine.ParseIntoArrayWS(Tokens);
	FString Command = Tokens.Num() > 0 ? Tokens[0].ToLower() : FString();
	while (Command.StartsWith(TEXT("/")))
	{
		Command.RightChopInline(1);
	}
	TArray<FString> Args;
	for (int32 Index = 1; Index < Tokens.Num(); ++Index)
	{
		Args.Add(Tokens[Index]);
	}

	// Stage 5.6 hotfix: slash commands are owner-only; /help stays readable for everyone (it only lists commands).
	const bool bHelpCommand = (Command == TEXT("help") || Command == TEXT("?") || Command == TEXT("помощь") || Command == TEXT("справка"));
	if (!bHelpCommand && !ExoChatCommands::IsServerOwnerController(Sender))
	{
		ExoChatCommands::ReplyTo(Sender, EXOLOC("Команды на сервере доступны только владельцу сервера", "Server commands are only available to the server owner"));
		UE_LOG(LogExoWorld, Log, TEXT("ChatCmd: denied player %s (id=%d) %s -> server owner only"), *PlayerName, PlayerId, *CommandLine);
		return;
	}

	FString OutLog;
	if (Command.IsEmpty())
	{
		OutLog = TEXT("error: empty command");
		ExoChatCommands::ReplyTo(Sender, EXOLOC("Пустая команда. Введите /help", "Empty command. Type /help"));
	}
	else if (Command == TEXT("help") || Command == TEXT("?") || Command == TEXT("помощь") || Command == TEXT("справка"))
	{
		ExoChatCommands::HandleHelp(Sender, OutLog);
	}
	else if (Command == TEXT("time") || Command == TEXT("время"))
	{
		ExoChatCommands::HandleTime(Sender, Args, OutLog);
	}
	else if (Command == TEXT("day") || Command == TEXT("день"))
	{
		// Alias: /day == /time set day (09:00)
		TArray<FString> TimeArgs;
		TimeArgs.Add(TEXT("set"));
		TimeArgs.Add(TEXT("day"));
		ExoChatCommands::HandleTime(Sender, TimeArgs, OutLog);
	}
	else if (Command == TEXT("night") || Command == TEXT("ночь"))
	{
		// Alias: /night == /time set night (22:00)
		TArray<FString> TimeArgs;
		TimeArgs.Add(TEXT("set"));
		TimeArgs.Add(TEXT("night"));
		ExoChatCommands::HandleTime(Sender, TimeArgs, OutLog);
	}
	else if (Command == TEXT("gamemode") || Command == TEXT("gm") || Command == TEXT("режим"))
	{
		ExoChatCommands::HandleGamemode(Sender, Args, OutLog);
	}
	else if (Command == TEXT("seed") || Command == TEXT("сид") || Command == TEXT("семя") || Command == TEXT("зерно"))
	{
		ExoChatCommands::HandleSeed(Sender, OutLog);
	}
	else if (Command == TEXT("tp") || Command == TEXT("teleport") || Command == TEXT("тп") || Command == TEXT("телепорт"))
	{
		ExoChatCommands::HandleTp(Sender, Args, OutLog);
	}
	else if (Command == TEXT("kill") || Command == TEXT("убить") || Command == TEXT("суицид"))
	{
		ExoChatCommands::HandleKill(Sender, OutLog);
	}
	else if (Command == TEXT("heal") || Command == TEXT("лечить") || Command == TEXT("хил"))
	{
		ExoChatCommands::HandleHeal(Sender, OutLog);
	}
	else
	{
		OutLog = FString::Printf(TEXT("error: unknown command '%s'"), *Tokens[0]);
		ExoChatCommands::ReplyTo(Sender, FString::Format(*EXOLOC("Неизвестная команда «{0}». Введите /help для списка команд.", "Unknown command \"{0}\". Type /help for the list of commands."),
			FStringFormatOrderedArguments({ Tokens[0] })));
	}

	UE_LOG(LogExoWorld, Log, TEXT("ChatCmd: player %s (id=%d) %s -> %s"), *PlayerName, PlayerId, *CommandLine, *OutLog);
}
