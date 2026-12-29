// ExoWorld Stage 4 — server-routed multiplayer chat (Global / Local / Team / Direct).
// Attached to AExoPlayerController. All messages are validated and routed on the server;
// clients only render history received through Client_ReceiveChat (no local-only fake sending).
// Contract file — implemented by Agent HUD/CHAT (Stage4/ExoChatComponent.cpp).
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Stage4/ExoStage4Types.h"
#include "ExoChatComponent.generated.h"

class AExoPlayerController;

DECLARE_MULTICAST_DELEGATE_OneParam(FOnExoChatMessageReceived, const FExoChatMessage&);

UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoChatComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	static constexpr int32 MaxMessageLength = 200;
	static constexpr int32 MaxHistory = 100;
	static constexpr float LocalRangeCm = 3000.0f;
	static constexpr float MinSendIntervalSeconds = 0.45f;

	UExoChatComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** Recent chat messages in chronological order (received from the server; also contains local system notices). */
	const TArray<FExoChatMessage>& GetHistory() const { return History; }

	/** Fired on the local machine whenever a message is appended (server echo / client receive / local notice). */
	FOnExoChatMessageReceived OnMessage;

	/**
	 * Send a chat message. On the server the message is validated and routed (Global: all players; Local: players
	 * within LocalRangeCm of the sender's pawn; Team: players with the same TeamId (not 0); Direct: the player whose
	 * display name matches TargetName, compared case-insensitively — SenderId disambiguates equal names).
	 * On clients it goes through Server_SendChat; nothing is appended locally until the server echoes it back.
	 */
	void SendChat(EExoChatChannel Channel, const FString& Text, const FString& TargetName = FString());

	/** Local-only informational line (not sent over the network), e.g. "Игрок не найден". */
	void AddLocalNotice(const FString& Text);

	UFUNCTION(Server, Reliable)
	void Server_SendChat(EExoChatChannel Channel, const FString& Text, const FString& TargetName);

	UFUNCTION(Client, Reliable)
	void Client_ReceiveChat(const FExoChatMessage& Message);

	/** Late-join backlog: the server sends the last messages of the global chat when the client becomes ready. */
	UFUNCTION(Client, Reliable)
	void Client_ReceiveChatHistory(const TArray<FExoChatMessage>& Messages);

private:
	void AppendMessage(const FExoChatMessage& Message);
	void RouteServerMessage(AExoPlayerController* Sender, EExoChatChannel Channel, const FString& Text, const FString& TargetName);
	void SendSystemTo(AExoPlayerController* Target, const FString& Text);
	AExoPlayerController* GetOwnerController() const;
	AExoPlayerController* FindControllerByDisplayName(const FString& TargetName) const;

	/**
	 * Stage 5.5 (Agent COMMANDS): server-side slash command execution. A chat line starting with '/' is never
	 * broadcast: it is parsed here (case-insensitive, RU/EN aliases) and the reply is sent back to the requesting
	 * player only as «Сервер»/«Server» system notice lines (Client_ReceiveChat). Logs "ChatCmd: player ... -> ...".
	 */
	void ExecuteSlashCommandServer(AExoPlayerController* Sender, const FString& CommandLine);

	TArray<FExoChatMessage> History;
	double LastSendRealTime = -1000.0;
	double LastHistorySentTime = -1000.0;
	bool bHistorySent = false;
};
