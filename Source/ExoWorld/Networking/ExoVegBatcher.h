#pragma once

#include "CoreMinimal.h"
#include "Networking/ExoVegEvents.h"

/**
 * Splits a vegetation event log into bounded reliable RPC packets.
 *
 * Stage 2 counterpart of FExoDeltaBatcher: same batching contract (consecutive slices, order preserved,
 * zero-based BatchIndex/BatchCount, First/LastSequence from the slice with a zero-sequence fallback),
 * applied to the larger compact FExoVegEvent record. All limits are public constants so tests and the
 * integrator can refer to them without duplicating magic numbers.
 */
class EXOWORLD_API FExoVegBatcher
{
public:
	/** Hard cap on events per reliable RPC regardless of what the caller requests. */
	static constexpr int32 MaxEventsPerBatchCap = 32;
	static constexpr int32 MinEventsPerBatch = 1;

	/**
	 * Fixed conservative serialized estimate for one FExoVegEvent on the wire (RPC), independent of
	 * which optional fields are populated. A vegetation event carries a 64-bit Id, chunk coord,
	 * sequence, enum bytes, four floats and up to six final-transform floats, so 88 bytes leaves
	 * headroom over the ~70-byte on-disk record plus UStruct/property and array overhead.
	 */
	static constexpr int32 EstimatedEventBytes = 88;

	/** Header allowance: WorldSeed, First/LastSequence, flags, indices, array/struct headers. */
	static constexpr int32 HeaderBytes = 24;

	/** Serialized byte budget for one FExoVegEventBatch RPC (well below the 64 KB RPC limit). */
	static constexpr int32 BatchByteBudget = 1100;

	/** 1100 bytes fits 12 events at 88 bytes each (24 + 12 * 88 = 1080 <= 1100; 13 events would be 1168). */
	static constexpr int32 BudgetedEventsPerBatch = (BatchByteBudget - HeaderBytes) / EstimatedEventBytes;

	static_assert(BudgetedEventsPerBatch >= MinEventsPerBatch, "Batch byte budget must fit at least one event");
	static_assert(HeaderBytes + BudgetedEventsPerBatch * EstimatedEventBytes <= BatchByteBudget, "Batch byte budget exceeded");
	static_assert(HeaderBytes + (BudgetedEventsPerBatch + 1) * EstimatedEventBytes > BatchByteBudget, "BudgetedEventsPerBatch is not the tightest fit");
	static_assert(BudgetedEventsPerBatch < MaxEventsPerBatchCap, "Byte budget should be the binding limit for typical events");

	/**
	 * Splits Events into consecutive batches of at most
	 *   min(clamp(MaxEventsPerBatch, 1, MaxEventsPerBatchCap), BudgetedEventsPerBatch)
	 * events. OutBatches is reset first; empty input produces no batches (never an empty batch).
	 * Order and every field of each event (including Sequence) are preserved. Each batch gets
	 * WorldSeed, bSyncBatch, BatchIndex/BatchCount and FirstSequence/LastSequence. A First/Last
	 * Sequence of 0 on the boundary event falls back to the zero-based BatchIndex (unassigned
	 * sequences are only expected in offline/local use; servers assign nonzero sequences).
	 */
	static void BuildBatches(
		const TArray<FExoVegEvent>& Events,
		uint32 WorldSeed,
		bool bSyncBatch,
		int32 MaxEventsPerBatch,
		TArray<FExoVegEventBatch>& OutBatches);

	/** Conservative serialized size estimate of one event (currently the fixed EstimatedEventBytes). */
	static int32 EstimateEventBytes(const FExoVegEvent& Event);

	/** Conservative serialized size estimate of a batch: HeaderBytes + sum of event estimates. */
	static int32 EstimateBatchBytes(const FExoVegEventBatch& Batch);

	/**
	 * Keeps events whose owning chunk (FExoVegEvent::ChunkCoord) is within exact Chebyshev distance
	 * <= RelevancyRadiusChunks of ViewerChunk (negative radius treated as 0). Order preserved; no
	 * padding is added. OutEvents is reset first and must not alias Events.
	 */
	static void FilterRelevantEvents(
		const TArray<FExoVegEvent>& Events,
		const FIntVector& ViewerChunk,
		int32 RelevancyRadiusChunks,
		TArray<FExoVegEvent>& OutEvents);
};
