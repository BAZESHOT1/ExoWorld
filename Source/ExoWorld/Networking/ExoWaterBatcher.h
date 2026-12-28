#pragma once

#include "CoreMinimal.h"
#include "Water/ExoWaterTypes.h"

/**
 * Splits a water event log into bounded reliable RPC packets (Stage 3).
 *
 * Stage 3 counterpart of FExoVegBatcher: same batching contract (consecutive slices, order preserved,
 * zero-based BatchIndex/BatchCount, First/LastSequence from the slice with a zero-sequence fallback),
 * applied to the larger compact FExoWaterEvent record. All limits are public constants so tests and
 * the integrator can refer to them without duplicating magic numbers.
 */
class EXOWORLD_API FExoWaterBatcher
{
public:
	/** Hard cap on events per reliable RPC regardless of what the caller requests. */
	static constexpr int32 MaxEventsPerBatchCap = 24;
	static constexpr int32 MinEventsPerBatch = 1;

	/**
	 * Fixed conservative serialized estimate for one FExoWaterEvent on the wire (RPC), independent of
	 * which optional fields are populated. An event carries Sequence (4), Type/Cause/Flags (3),
	 * two FIntVectors (24), two floats (8), two uint16 (4) = 43 bytes of payload; 64 bytes leaves
	 * headroom for UStruct/property tags and array overhead.
	 */
	static constexpr int32 EstimatedEventBytes = 64;

	/** Header allowance: WorldSeed, First/LastSequence, flags, indices, array/struct headers. */
	static constexpr int32 HeaderBytes = 24;

	/** Serialized byte budget for one FExoWaterEventBatch RPC (well below the 64 KB RPC limit). */
	static constexpr int32 BatchByteBudget = 1100;

	/** 1100 bytes fits 16 events at 64 bytes each (24 + 16 * 64 = 1048 <= 1100; 17 events would be 1112). */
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
		const TArray<FExoWaterEvent>& Events,
		uint32 WorldSeed,
		bool bSyncBatch,
		int32 MaxEventsPerBatch,
		TArray<FExoWaterEventBatch>& OutBatches);

	/** Conservative serialized size estimate of one event (currently the fixed EstimatedEventBytes). */
	static int32 EstimateEventBytes(const FExoWaterEvent& Event);

	/** Conservative serialized size estimate of a batch: HeaderBytes + sum of event estimates. */
	static int32 EstimateBatchBytes(const FExoWaterEventBatch& Batch);

	/**
	 * Keeps events whose owning chunk (ExoWater::CellToChunkCoord(Event.Cell), the same 32 m chunk key
	 * used for persistence and overlay bookkeeping) is within exact Chebyshev distance
	 * <= RadiusChunks of CenterChunk (negative radius treated as 0). Order preserved; no padding is
	 * added. OutEvents is reset first and must not alias Events.
	 */
	static void FilterRelevantEvents(
		const TArray<FExoWaterEvent>& Events,
		const FIntVector& CenterChunk,
		int32 RadiusChunks,
		TArray<FExoWaterEvent>& OutEvents);
};
