#include "Networking/ExoDeltaBatcher.h"

namespace ExoDeltaBatchLimits
{
	/** Hard cap on ops per reliable RPC regardless of what the caller requests. */
	constexpr int32 MaxOpsPerBatchCap = 64;
	constexpr int32 MinOpsPerBatch = 1;

	/**
	 * Serialized FExoDigOp over an RPC is roughly 36-44 bytes (FVector_NetQuantize Center, quantized
	 * normal Axis, two floats, three small fields, sequence). 48 bytes is the conservative estimate
	 * also used by EstimateBatchBytes.
	 */
	constexpr int32 EstimatedBytesPerOp = 48;

	/** Header allowance for WorldSeed, First/LastSequence, flags, indices, array/struct headers. */
	constexpr int32 HeaderBytes = 24;

	/** Conservative serialized byte budget for one FExoDeltaBatch RPC, well below the 64 KB RPC limit. */
	constexpr int32 BatchByteBudget = 1100;

	/** 1100 bytes fits 22 ops at 48 bytes each (24 + 22 * 48 = 1080 <= 1100; 23 ops would be 1128). */
	constexpr int32 BudgetedOpsPerBatch = (BatchByteBudget - HeaderBytes) / EstimatedBytesPerOp;

	static_assert(BudgetedOpsPerBatch >= MinOpsPerBatch, "Batch byte budget must fit at least one op");
	static_assert(HeaderBytes + BudgetedOpsPerBatch * EstimatedBytesPerOp <= BatchByteBudget, "Batch byte budget exceeded");
	static_assert(HeaderBytes + (BudgetedOpsPerBatch + 1) * EstimatedBytesPerOp > BatchByteBudget, "BudgetedOpsPerBatch is not the tightest fit");
	static_assert(BudgetedOpsPerBatch < MaxOpsPerBatchCap, "Byte budget should be the binding limit for typical op sizes");

	static double ChunkQuotientToDouble(double WorldCm, double ExtentCm)
	{
		// Clamp before flooring so pathological (but finite) coordinates cannot overflow the int64 conversion.
		return FMath::FloorToDouble(FMath::Clamp(WorldCm / ExtentCm, -1.0e12, 1.0e12));
	}
}

void FExoDeltaBatcher::BuildBatches(
	const TArray<FExoDigOp>& Ops,
	uint32 WorldSeed,
	bool bSyncBatch,
	int32 MaxOpsPerBatch,
	TArray<FExoDeltaBatch>& OutBatches)
{
	using namespace ExoDeltaBatchLimits;

	OutBatches.Reset();

	const int32 TotalOps = Ops.Num();
	if (TotalOps == 0)
	{
		// Never emit empty batches for empty input.
		return;
	}

	const int32 ClampedRequest = FMath::Clamp(MaxOpsPerBatch, MinOpsPerBatch, MaxOpsPerBatchCap);
	const int32 EffectiveMaxOps = FMath::Clamp(FMath::Min(ClampedRequest, BudgetedOpsPerBatch), MinOpsPerBatch, MaxOpsPerBatchCap);
	const int32 BatchCount = FMath::DivideAndRoundUp(TotalOps, EffectiveMaxOps);

	OutBatches.Reserve(BatchCount);

	for (int32 BatchIndex = 0; BatchIndex < BatchCount; ++BatchIndex)
	{
		const int32 Start = BatchIndex * EffectiveMaxOps;
		const int32 End = FMath::Min(Start + EffectiveMaxOps, TotalOps);

		FExoDeltaBatch& Batch = OutBatches.AddDefaulted_GetRef();
		Batch.Ops.Reserve(End - Start);
		for (int32 OpIndex = Start; OpIndex < End; ++OpIndex)
		{
			Batch.Ops.Add(Ops[OpIndex]); // Order is preserved; ops keep their original Sequence values.
		}

		Batch.WorldSeed = WorldSeed;

		// Sequence 0 means "assign later" on an individual op: fall back to the zero-based batch index.
		const uint32 FallbackSequence = static_cast<uint32>(BatchIndex);
		const uint32 FirstOpSequence = Batch.Ops[0].Sequence;
		const uint32 LastOpSequence = Batch.Ops.Last().Sequence;
		Batch.FirstSequence = (FirstOpSequence != 0) ? FirstOpSequence : FallbackSequence;
		Batch.LastSequence = (LastOpSequence != 0) ? LastOpSequence : FallbackSequence;

		Batch.bSyncBatch = bSyncBatch;
		Batch.BatchIndex = BatchIndex;
		Batch.BatchCount = BatchCount;
	}
}

void FExoDeltaBatcher::FilterRelevantOps(
	const TArray<FExoDigOp>& Ops,
	const FIntVector& ViewerChunk,
	int32 RelevancyRadiusChunks,
	int32 ChunkExtentCm,
	TArray<FExoDigOp>& OutOps)
{
	using namespace ExoDeltaBatchLimits;

	OutOps.Reset();
	if (Ops.Num() == 0)
	{
		return;
	}

	// Fall back to the default chunk extent for invalid input rather than dividing by zero.
	const double ExtentCm = (ChunkExtentCm > 0)
		? static_cast<double>(ChunkExtentCm)
		: static_cast<double>(ExoWorldConst::DefaultChunkCells) * static_cast<double>(ExoWorldConst::DefaultVoxelSizeCm);

	const int64 Radius = FMath::Max<int64>(static_cast<int64>(RelevancyRadiusChunks), 0);
	const int64 ViewerX = static_cast<int64>(ViewerChunk.X);
	const int64 ViewerY = static_cast<int64>(ViewerChunk.Y);
	const int64 ViewerZ = static_cast<int64>(ViewerChunk.Z);

	OutOps.Reserve(Ops.Num());
	for (const FExoDigOp& Op : Ops)
	{
		// Center-based chunk mapping: chunk = floor(center / extent), negative coordinates round down.
		const int64 ChunkX = static_cast<int64>(ChunkQuotientToDouble(Op.Center.X, ExtentCm));
		const int64 ChunkY = static_cast<int64>(ChunkQuotientToDouble(Op.Center.Y, ExtentCm));
		const int64 ChunkZ = static_cast<int64>(ChunkQuotientToDouble(Op.Center.Z, ExtentCm));

		// Exact Chebyshev distance (cube of chunks) <= radius; no extra padding.
		const int64 DeltaX = FMath::Abs(ChunkX - ViewerX);
		const int64 DeltaY = FMath::Abs(ChunkY - ViewerY);
		const int64 DeltaZ = FMath::Abs(ChunkZ - ViewerZ);
		if (FMath::Max3(DeltaX, DeltaY, DeltaZ) <= Radius)
		{
			OutOps.Add(Op);
		}
	}
}

int32 FExoDeltaBatcher::EstimateBatchBytes(const FExoDeltaBatch& Batch)
{
	using namespace ExoDeltaBatchLimits;
	return HeaderBytes + Batch.Ops.Num() * EstimatedBytesPerOp;
}
