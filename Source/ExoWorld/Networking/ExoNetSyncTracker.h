#pragma once

#include "CoreMinimal.h"
#include "Networking/ExoNetTypes.h"

/**
 * Header-only, UE-networking-free bookkeeping for confirmed delta batches on the receiving side.
 *
 * FExoNetSyncTracker answers three questions for the manager / chunk subsystem:
 *   1. Which ops in a received FExoDeltaBatch are new?  (dedupe by op.Sequence)
 *   2. Did we miss anything?                            (gap detection -> NeedsResync)
 *   3. How far have we applied contiguously?            (LastAppliedSequence)
 *
 * Model:
 *   - LastAppliedSequence is the contiguous frontier: every op with a nonzero Sequence <= frontier
 *     has been seen. Accepted ops beyond the frontier are remembered in a 256-bit sliding window
 *     (SeenBits, bit i == sequence LastApplied + 1 + i). The frontier advances as soon as the
 *     next expected sequence becomes present, so out-of-order batches are supported.
 *   - Op.Sequence == 0 means "unsequenced" (e.g. a batch built from ops that never got server
 *     sequence numbers). Such ops are always returned as new and do not move the frontier; dedupe
 *     and gap detection only work for server-sequenced ops. Live servers must assign nonzero
 *     sequences (starting at 1) to every confirmed op; use Reset(Seed, InitialLatest) when a
 *     snapshot/compacted log starts above 1.
 *   - Deliveries are expected over reliable ordered RPCs, so gaps normally mean a sync is in
 *     progress (backlog batches arriving while live batches are ahead) or the server op log was
 *     truncated. NeedsResync is sticky: the owner clears it with ClearNeedsResync() once it has
 *     verified the world is consistent again (HasPendingGap() == false).
 *
 * Typical client usage:
 *     FExoNetSyncTracker Tracker;
 *     // on Client_ReceiveDeltaBatch(Batch):
 *     TArray<FExoDigOp> NewOps;
 *     if (Tracker.AcceptBatch(Batch, NewOps))
 *     {
 *         ApplyOpsToChunks(NewOps);            // in NewOps order
 *     }
 *     if (Tracker.NeedsResync() || Batch.LastSequence > Tracker.GetLastAppliedSequence())
 *     {
 *         RequestWorldSyncIfNotAlreadyPending(); // e.g. once per second
 *     }
 *     // when Server_ReceiveSyncInfo says the sync completed and HasPendingGap() == false:
 *     Tracker.ClearNeedsResync();
 *
 * Threading: plain value type with no locks and no global state; use it on one thread (game thread).
 */
class FExoNetSyncTracker
{
public:
	/** Number of sequences above the contiguous frontier that are tracked individually. */
	static constexpr uint32 WindowBits = 256;
	static constexpr int32 NumWindowWords = static_cast<int32>(WindowBits / 64);

	FExoNetSyncTracker()
	{
		Reset();
	}

	/** Clears all state. The world seed is adopted from the first accepted batch. */
	void Reset()
	{
		WorldSeed = 0;
		LastAppliedSequence = 0;
		LatestSeenSequence = 0;
		bSeedPinned = false;
		bNeedsResync = false;
		for (int32 WordIndex = 0; WordIndex < NumWindowWords; ++WordIndex)
		{
			SeenBits[WordIndex] = 0;
		}
	}

	/**
	 * Clears all state and pins the world seed. InitialFrontier is the highest sequence already
	 * reflected in the local world (0 for a freshly generated world, or the snapshot's LatestSequence
	 * once snapshot support exists). Batches with a different WorldSeed are rejected as a mismatch.
	 */
	void Reset(uint32 InWorldSeed, uint32 InitialFrontier = 0)
	{
		Reset();
		WorldSeed = InWorldSeed;
		bSeedPinned = true;
		LastAppliedSequence = InitialFrontier;
		LatestSeenSequence = InitialFrontier;
	}

	/**
	 * Consumes one received batch.
	 * - OutNewOps is always reset first and receives the batch ops that were not applied before, in
	 *   batch order (caller should apply exactly these ops).
	 * - Returns true when OutNewOps is non-empty.
	 * - Empty batches return false and change nothing.
	 * - A batch whose WorldSeed differs from the pinned seed returns false, fills nothing and sets
	 *   NeedsResync(). (The manager should treat that as a configuration error and re-sync.)
	 * - A batch that skips sequences sets NeedsResync(). Its new ops are still returned so the world
	 *   stays as close as possible while the resync is in flight.
	 */
	bool AcceptBatch(const FExoDeltaBatch& Batch, TArray<FExoDigOp>& OutNewOps)
	{
		OutNewOps.Reset();
		if (Batch.Ops.Num() == 0)
		{
			return false;
		}

		if (!bSeedPinned)
		{
			WorldSeed = Batch.WorldSeed;
			bSeedPinned = true;
		}
		else if (Batch.WorldSeed != WorldSeed)
		{
			bNeedsResync = true;
			return false;
		}

		OutNewOps.Reserve(Batch.Ops.Num());
		for (const FExoDigOp& Op : Batch.Ops)
		{
			const uint32 Sequence = Op.Sequence;
			if (Sequence == 0)
			{
				// Unsequenced op: cannot be deduped or ordered, always hand it to the caller.
				OutNewOps.Add(Op);
				continue;
			}

			if (IsSequenceApplied(Sequence))
			{
				continue; // Duplicate or stale (already reflected in the world).
			}

			if (Sequence != LastAppliedSequence + 1)
			{
				// Missing sequences between the frontier and this op: record the gap.
				bNeedsResync = true;
			}

			OutNewOps.Add(Op);
			LatestSeenSequence = FMath::Max(LatestSeenSequence, Sequence);

			if (!MarkApplied(Sequence))
			{
				// Sequence lies beyond the 256-entry window and cannot be tracked; keep the gap flag.
				bNeedsResync = true;
			}
		}

		return OutNewOps.Num() > 0;
	}

	/** True when any batch has been accepted (and therefore a world seed is known). */
	bool HasWorldSeed() const { return bSeedPinned; }
	uint32 GetWorldSeed() const { return WorldSeed; }

	/** Highest sequence such that every sequenced op up to and including it has been applied. */
	uint32 GetLastAppliedSequence() const { return LastAppliedSequence; }

	/** Highest op sequence ever accepted (may be ahead of the frontier while a gap is open). */
	uint32 GetLatestSeenSequence() const { return LatestSeenSequence; }

	/** True when a gap, seed mismatch, truncation, or explicit RequestResync() needs server sync. */
	bool NeedsResync() const { return bNeedsResync; }

	/** Explicitly flags that the client needs a (re)sync, e.g. on Client_ReceiveSyncInfo.bDeltaLogTruncated. */
	void RequestResync() { bNeedsResync = true; }

	/** Clears the resync flag once the owner has re-established consistency. */
	void ClearNeedsResync() { bNeedsResync = false; }

	/** True while sequences above the contiguous frontier are missing (gap still open). */
	bool HasPendingGap() const { return LatestSeenSequence > LastAppliedSequence; }

	/** First sequence that has not been applied contiguously; 0 when there is no pending gap. */
	uint32 GetOldestMissingSequence() const
	{
		return HasPendingGap() ? (LastAppliedSequence + 1) : 0;
	}

	/** Number of accepted-but-not-yet-contiguous sequences buffered in the window. */
	int32 CountBufferedSequences() const
	{
		int32 Count = 0;
		for (int32 WordIndex = 0; WordIndex < NumWindowWords; ++WordIndex)
		{
			uint64 Word = SeenBits[WordIndex];
			while (Word != 0)
			{
				Word &= (Word - 1); // Clears the lowest set bit.
				++Count;
			}
		}
		return Count;
	}

	/** True if Sequence is at or below the frontier, or already present in the window. */
	bool IsSequenceApplied(uint32 Sequence) const
	{
		if (Sequence == 0)
		{
			return false;
		}
		if (Sequence <= LastAppliedSequence)
		{
			return true;
		}
		const uint64 Delta = static_cast<uint64>(Sequence) - static_cast<uint64>(LastAppliedSequence) - 1;
		if (Delta >= WindowBits)
		{
			return false;
		}
		const uint32 BitIndex = static_cast<uint32>(Delta);
		return (SeenBits[BitIndex >> 6] & (uint64(1) << (BitIndex & 63))) != 0;
	}

private:
	/**
	 * Marks Sequence as applied and slides the frontier over every contiguous sequence.
	 * Returns false when Sequence is too far above the frontier for the window (not marked).
	 */
	bool MarkApplied(uint32 Sequence)
	{
		if (Sequence == 0 || Sequence <= LastAppliedSequence)
		{
			return true;
		}
		const uint64 Delta = static_cast<uint64>(Sequence) - static_cast<uint64>(LastAppliedSequence) - 1;
		if (Delta >= WindowBits)
		{
			return false;
		}
		const uint32 BitIndex = static_cast<uint32>(Delta);
		SeenBits[BitIndex >> 6] |= (uint64(1) << (BitIndex & 63));
		AdvanceFrontier();
		return true;
	}

	void AdvanceFrontier()
	{
		// Bit 0 always represents LastAppliedSequence + 1; consume set bits from the bottom.
		while ((SeenBits[0] & 1) != 0)
		{
			for (int32 WordIndex = 0; WordIndex < NumWindowWords; ++WordIndex)
			{
				SeenBits[WordIndex] >>= 1;
				if (WordIndex + 1 < NumWindowWords)
				{
					SeenBits[WordIndex] |= (SeenBits[WordIndex + 1] & uint64(1)) << 63;
				}
			}
			++LastAppliedSequence;
		}
	}

	uint32 WorldSeed = 0;
	uint32 LastAppliedSequence = 0;
	uint32 LatestSeenSequence = 0;
	bool bSeedPinned = false;
	bool bNeedsResync = false;
	uint64 SeenBits[NumWindowWords] = { 0, 0, 0, 0 };
};
