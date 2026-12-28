#pragma once

#include "CoreMinimal.h"
#include "Networking/ExoNetTypes.h"

/** Splits an operation log into bounded reliable RPC packets (batch count / op count limits). */
class EXOWORLD_API FExoDeltaBatcher
{
public:
	static void BuildBatches(
		const TArray<FExoDigOp>& Ops,
		uint32 WorldSeed,
		bool bSyncBatch,
		int32 MaxOpsPerBatch,
		TArray<FExoDeltaBatch>& OutBatches);

	/** Collects only operations from chunks within RelevancyRadiusChunks of the viewer chunk (priority sync). */
	static void FilterRelevantOps(
		const TArray<FExoDigOp>& Ops,
		const FIntVector& ViewerChunk,
		int32 RelevancyRadiusChunks,
		int32 ChunkExtentCm,
		TArray<FExoDigOp>& OutOps);

	/** Rough serialized size estimate used to keep reliable RPCs below the packet budget. */
	static int32 EstimateBatchBytes(const FExoDeltaBatch& Batch);
};
