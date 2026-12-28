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
#include "Stage4/ExoProfileComponent.h"
#include "UI/ExoLocalization.h"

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
