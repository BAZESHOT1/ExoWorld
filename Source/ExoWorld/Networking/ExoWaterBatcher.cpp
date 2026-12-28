#include "Networking/ExoWaterBatcher.h"

void FExoWaterBatcher::BuildBatches(
	const TArray<FExoWaterEvent>& Events,
	uint32 WorldSeed,
	bool bSyncBatch,
	int32 MaxEventsPerBatch,
	TArray<FExoWaterEventBatch>& OutBatches)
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

		FExoWaterEventBatch& Batch = OutBatches.AddDefaulted_GetRef();
		Batch.Events.Reserve(End - Start);
		for (int32 EventIndex = Start; EventIndex < End; ++EventIndex)
		{
			Batch.Events.Add(Events[EventIndex]); // Order is preserved; events keep their original Sequence values.
		}

		Batch.WorldSeed = WorldSeed;

		// Sequence 0 means "not assigned yet": fall back to the zero-based batch index (same rule as FExoDeltaBatcher/FExoVegBatcher).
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

int32 FExoWaterBatcher::EstimateEventBytes(const FExoWaterEvent& /*Event*/)
{
	// Fixed conservative estimate: optional fields do not change the budget class of an event,
	// so every event is accounted at the same worst-case size.
	return EstimatedEventBytes;
}

int32 FExoWaterBatcher::EstimateBatchBytes(const FExoWaterEventBatch& Batch)
{
	int32 TotalBytes = HeaderBytes;
	for (const FExoWaterEvent& Event : Batch.Events)
	{
		TotalBytes += EstimateEventBytes(Event);
	}
	return TotalBytes;
}

void FExoWaterBatcher::FilterRelevantEvents(
	const TArray<FExoWaterEvent>& Events,
	const FIntVector& CenterChunk,
	int32 RadiusChunks,
	TArray<FExoWaterEvent>& OutEvents)
{
	OutEvents.Reset();
	if (Events.Num() == 0)
	{
		return;
	}

	// 64-bit math so extreme chunk coordinates cannot overflow the distance check.
	const int64 Radius = FMath::Max<int64>(static_cast<int64>(RadiusChunks), 0);
	const int64 CenterX = static_cast<int64>(CenterChunk.X);
	const int64 CenterY = static_cast<int64>(CenterChunk.Y);
	const int64 CenterZ = static_cast<int64>(CenterChunk.Z);

	OutEvents.Reserve(Events.Num());
	for (const FExoWaterEvent& Event : Events)
	{
		// Owning chunk = 32 m chunk of the event's primary cell (same key as persistence/overlay).
		const FIntVector OwningChunk = ExoWater::CellToChunkCoord(Event.Cell);
		const int64 ChunkX = static_cast<int64>(OwningChunk.X);
		const int64 ChunkY = static_cast<int64>(OwningChunk.Y);
		const int64 ChunkZ = static_cast<int64>(OwningChunk.Z);

		// Exact Chebyshev distance (cube of chunks) <= radius; no extra padding.
		const int64 DeltaX = FMath::Abs(ChunkX - CenterX);
		const int64 DeltaY = FMath::Abs(ChunkY - CenterY);
		const int64 DeltaZ = FMath::Abs(ChunkZ - CenterZ);
		if (FMath::Max3(DeltaX, DeltaY, DeltaZ) <= Radius)
		{
			OutEvents.Add(Event);
		}
	}
}
