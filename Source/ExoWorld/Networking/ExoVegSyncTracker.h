#pragma once

#include "CoreMinimal.h"
#include "Networking/ExoVegEvents.h"

/**
 * Header-only, UE-networking-free bookkeeping for confirmed vegetation event batches on the client.
 *
 * Optional Stage 2 counterpart of FExoNetSyncTracker (Networking/ExoNetSyncTracker.h), with the same
 * sequence-window model applied to FExoVegEventBatch / FExoVegEvent:
 *   1. Which events in a received batch are new?  (dedupe by Event.Sequence)
 *   2. Did we miss anything?                      (gap detection -> NeedsResync)
 *   3. How far have we applied contiguously?      (LastAppliedSequence, separate from terrain)
 *
 * Vegetation sequences form their own stream (VegSequence in AExoWorldManager) and never share numbers
 * with terrain FExoDigOp sequences. The integrator may instead keep a simple ordered frontier
 * (LastVegSequence, drop Sequence <= frontier); this tracker adds out-of-order tolerance and explicit
 * gap detection on top of the same contract.
 *
 * Model:
 *   - LastAppliedSequence is the contiguous frontier: every event with nonzero Sequence <= frontier has
 *     been applied. Accepted events beyond the frontier are remembered in a 256-bit sliding window
 *     (bit i == sequence LastApplied + 1 + i). The frontier advances as soon as the next expected
 *     sequence is present, so out-of-order batches inside the window are supported.
 *   - Event.Sequence == 0 means "unsequenced" (offline/local only): such events are always returned as
 *     new and never advance the frontier. Live servers assign nonzero sequences starting at 1, or start
 *     the frontier above 1 with Reset(Seed, InitialFrontier) once a compacted baseline exists.
 *   - A gap (next sequence != frontier + 1) still returns the new events so the world stays as close as
 *     possible, and sets the sticky NeedsResync flag. The owner clears it with ClearNeedsResync() once
 *     the backlog has filled the hole (HasPendingGap() == false).
 *   - Batches with a different WorldSeed are rejected and set NeedsResync.
 *   - Within one plant, ordering matters: Fell must arrive before the matching Settled. The server
 *     appends events to its log in emission order and batches are consecutive slices, so reliable
 *     ordered batch delivery preserves that order; a gap-triggered resync replays from the frontier.
 *
 * Threading: plain value type, no locks or globals; use it on one thread (game thread).
 */
class FExoVegSyncTracker
{
public:
	/** Number of sequences above the contiguous frontier tracked individually. */
	static constexpr uint32 WindowBits = 256;
	static constexpr int32 NumWindowWords = static_cast<int32>(WindowBits / 64);

	FExoVegSyncTracker()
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
	 * Clears all state and pins the world seed. InitialFrontier is the highest vegetation sequence
	 * already reflected in the local state (0 for freshly generated vegetation + no modifications, or
	 * a compacted baseline's sequence once baseline snapshots exist).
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
	 * - OutNewEvents is always reset first and receives the batch events not applied before, in batch
	 *   order (the caller should apply exactly these events, in order).
	 * - Returns true when OutNewEvents is non-empty.
	 * - Empty batches return false and change nothing.
	 * - A batch whose WorldSeed differs from the pinned seed fills nothing and sets NeedsResync.
	 * - A batch that skips sequences sets NeedsResync; its new events are still returned.
	 */
	bool AcceptBatch(const FExoVegEventBatch& Batch, TArray<FExoVegEvent>& OutNewEvents)
	{
		OutNewEvents.Reset();
		if (Batch.Events.Num() == 0)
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

		OutNewEvents.Reserve(Batch.Events.Num());
		for (const FExoVegEvent& Event : Batch.Events)
		{
			const uint32 Sequence = Event.Sequence;
			if (Sequence == 0)
			{
				// Unsequenced event: cannot be deduped or ordered, always hand it to the caller.
				OutNewEvents.Add(Event);
				continue;
			}

			if (IsSequenceApplied(Sequence))
			{
				continue; // Duplicate or stale (already reflected in the local vegetation state).
			}

			if (Sequence != LastAppliedSequence + 1)
			{
				// Missing sequences between the frontier and this event: record the gap.
				bNeedsResync = true;
			}

			OutNewEvents.Add(Event);
			LatestSeenSequence = FMath::Max(LatestSeenSequence, Sequence);

			if (!MarkApplied(Sequence))
			{
				// Sequence lies beyond the 256-entry window and cannot be tracked; keep the gap flag.
				bNeedsResync = true;
			}
		}

		return OutNewEvents.Num() > 0;
	}

	/** True once a world seed is known (pinned explicitly or adopted from a batch). */
	bool HasWorldSeed() const { return bSeedPinned; }
	uint32 GetWorldSeed() const { return WorldSeed; }

	/** Highest sequence such that every sequenced event up to and including it has been applied. */
	uint32 GetLastAppliedSequence() const { return LastAppliedSequence; }

	/** Highest event sequence ever accepted (may be ahead of the frontier while a gap is open). */
	uint32 GetLatestSeenSequence() const { return LatestSeenSequence; }

	/** True when a gap, seed mismatch, truncation, or explicit RequestResync() needs a server sync. */
	bool NeedsResync() const { return bNeedsResync; }

	/** Explicitly flags that the client needs a (re)sync, e.g. on bTruncated sync info. */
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
