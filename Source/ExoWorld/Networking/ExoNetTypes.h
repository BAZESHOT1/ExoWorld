#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "ExoNetTypes.generated.h"

/**
 * Compact network packet of confirmed world edits. A batch contains only dig operations:
 * geometry is regenerated locally from the shared Seed, so no mesh data is ever sent.
 */
USTRUCT()
struct FExoDeltaBatch
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FExoDigOp> Ops;

	UPROPERTY()
	uint32 WorldSeed = 0;

	UPROPERTY()
	uint32 FirstSequence = 0;

	UPROPERTY()
	uint32 LastSequence = 0;

	/** True for backlog/sync batches sent to a single late-joining client. */
	UPROPERTY()
	bool bSyncBatch = false;

	UPROPERTY()
	int32 BatchIndex = 0;

	UPROPERTY()
	int32 BatchCount = 1;

	bool IsEmpty() const { return Ops.Num() == 0; }
};

/** Summary returned to a client that requests synchronization. */
USTRUCT()
struct FExoWorldSyncInfo
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 WorldSeed = 0;

	UPROPERTY()
	uint32 LatestSequence = 0;

	UPROPERTY()
	int32 TotalOps = 0;

	UPROPERTY()
	bool bDeltaLogTruncated = false;
};
