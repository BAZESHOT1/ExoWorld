#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "ExoSelfTestCommandlet.generated.h"

/**
 * Headless verification commandlet:
 *   UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nosplash
 *
 * Checks world determinism, chunk seam values, Surface Nets output, arbitrary boundary digging,
 * geology/ore presence, local stability, persistence round-trips and delta batching without
 * requiring a GPU or a running game world.
 */
UCLASS()
class UExoSelfTestCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UExoSelfTestCommandlet();
	virtual int32 Main(const FString& Params) override;
};
