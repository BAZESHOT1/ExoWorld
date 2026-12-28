#include "Networking/ExoVegBatcher.h"

void FExoVegBatcher::BuildBatches(
	const TArray<FExoVegEvent>& Events,
	uint32 WorldSeed,
	bool bSyncBatch,
	int32 MaxEventsPerBatch,
	TArray<FExoVegEventBatch>& OutBatches)
{
	OutBatches.Reset();

	const int32 TotalEvents = Events.Num();
	if (TotalEvents == 0)
	{
		// Never emit empty batches for empty input.
		return;
	}

	const int32 ClampedRequest = FMath::Clamp(MaxEventsPerBatch, MinEventsPerBatch, MaxEventsPerBatchCap);
	const int32 EffectiveMaxEvents = FMath::Clamp(FMath::Min(ClampedRequest, BudgetedEventsPerBatch), MinEventsPerBatch, MaxEventsPerBatchCap);
	const int32 BatchCount = FMath::DivideAndRoundUp(TotalEvents, EffectiveMaxEvents);

	OutBatches.Reserve(BatchCount);

	for (int32 BatchIndex = 0; BatchIndex < BatchCount; ++BatchIndex)
	{
		const int32 Start = BatchIndex * EffectiveMaxEvents;
		const int32 End = FMath::Min(Start + EffectiveMaxEvents, TotalEvents);

		FExoVegEventBatch& Batch = OutBatches.AddDefaulted_GetRef();
		Batch.Events.Reserve(End - Start);
		for (int32 EventIndex = Start; EventIndex < End; ++EventIndex)
		{
			Batch.Events.Add(Events[EventIndex]); // Order is preserved; events keep their original Sequence values.
		}

		Batch.WorldSeed = WorldSeed;

		// Sequence 0 means "not assigned yet": fall back to the zero-based batch index (same rule as FExoDeltaBatcher).
		const uint32 FallbackSequence = static_cast<uint32>(BatchIndex);
		const uint32 FirstEventSequence = Batch.Events[0].Sequence;
		const uint32 LastEventSequence = Batch.Events.Last().Sequence;
		Batch.FirstSequence = (FirstEventSequence != 0) ? FirstEventSequence : FallbackSequence;
		Batch.LastSequence = (LastEventSequence != 0) ? LastEventSequence : FallbackSequence;

		Batch.bSyncBatch = bSyncBatch;
		Batch.BatchIndex = BatchIndex;
		Batch.BatchCount = BatchCount;
	}
}

int32 FExoVegBatcher::EstimateEventBytes(const FExoVegEvent& /*Event*/)
{
	// Fixed conservative estimate: optional fields (Final* transform) do not change the budget class
	// of an event, so every event is accounted at the same worst-case-ish size.
	return EstimatedEventBytes;
}

int32 FExoVegBatcher::EstimateBatchBytes(const FExoVegEventBatch& Batch)
{
	int32 TotalBytes = HeaderBytes;
	for (const FExoVegEvent& Event : Batch.Events)
	{
		TotalBytes += EstimateEventBytes(Event);
	}
	return TotalBytes;
}

void FExoVegBatcher::FilterRelevantEvents(
	const TArray<FExoVegEvent>& Events,
	const FIntVector& ViewerChunk,
	int32 RelevancyRadiusChunks,
	TArray<FExoVegEvent>& OutEvents)
{
	OutEvents.Reset();
	if (Events.Num() == 0)
	{
		return;
	}

	// 64-bit math so extreme chunk coordinates cannot overflow the distance check.
	const int64 Radius = FMath::Max<int64>(static_cast<int64>(RelevancyRadiusChunks), 0);
	const int64 ViewerX = static_cast<int64>(ViewerChunk.X);
	const int64 ViewerY = static_cast<int64>(ViewerChunk.Y);
	const int64 ViewerZ = static_cast<int64>(ViewerChunk.Z);

	OutEvents.Reserve(Events.Num());
	for (const FExoVegEvent& Event : Events)
	{
		const int64 ChunkX = static_cast<int64>(Event.ChunkCoord.X);
		const int64 ChunkY = static_cast<int64>(Event.ChunkCoord.Y);
		const int64 ChunkZ = static_cast<int64>(Event.ChunkCoord.Z);

		// Exact Chebyshev distance (cube of chunks) <= radius; no extra padding.
		const int64 DeltaX = FMath::Abs(ChunkX - ViewerX);
		const int64 DeltaY = FMath::Abs(ChunkY - ViewerY);
		const int64 DeltaZ = FMath::Abs(ChunkZ - ViewerZ);
		if (FMath::Max3(DeltaX, DeltaY, DeltaZ) <= Radius)
		{
			OutEvents.Add(Event);
		}
	}
}
