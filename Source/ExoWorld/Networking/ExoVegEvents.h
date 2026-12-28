#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "ExoVegEvents.generated.h"

/**
 * STAGE 2 — compact vegetation events.
 *
 * Server-authoritative edits of trees, shrubs and (in future) logs are recorded as small events.
 * The initial vegetation is regenerated locally from the shared World Seed; only deltas are
 * persisted and replicated. All events carry a globally ordered Sequence assigned by
 * AExoWorldManager (separate VegSequence, independent from the terrain FExoDigOp sequence).
 */

UENUM()
enum class EVegEventType : uint8
{
	Damage = 1,       // standing tree took axe damage (Health, HitHeightCm, HitYawDegrees, Stage)
	Fell = 2,         // tree starts falling (FallYawDegrees, Cause, Health=0)
	Settled = 3,      // felled tree reached its final resting transform on the terrain
	ShrubRemoved = 4, // shrub destroyed by axe or terrain removal
	Unstable = 5,     // support weakened (visual/debug hint; tree still standing)
	// Reserved for Stage 4 resource events (never emitted in Stage 2):
	LogCreated = 6,
	TreeDestroyed = 7
};

UENUM()
enum class EVegTargetKind : uint8
{
	Tree = 0,
	Shrub = 1
};

UENUM()
enum class EVegRemovalCause : uint8
{
	Chopped = 0,
	SupportLost = 1,
	DugOut = 2,
	Debug = 3
};

USTRUCT()
struct FExoVegEvent
{
	GENERATED_BODY()

	/** Stable deterministic plant ID (ExoVegetationId::MakeId). */
	UPROPERTY()
	uint64 Id = 0;

	/** Chunk that owns the plant (chunk of its base position at generation time). */
	UPROPERTY()
	FIntVector ChunkCoord = FIntVector(0, 0, 0);

	/** Monotonic server sequence; 0 = not assigned yet. */
	UPROPERTY()
	uint32 Sequence = 0;

	/** EVegEventType */
	UPROPERTY()
	uint8 Type = 0;

	/** EVegTargetKind */
	UPROPERTY()
	uint8 TargetKind = 0;

	/** EVegetationSpecies */
	UPROPERTY()
	uint8 Species = 0;

	/** EVegRemovalCause */
	UPROPERTY()
	uint8 Cause = 0;

	/** Damage visual stage 0..4 (Damage). */
	UPROPERTY()
	uint8 Stage = 0;

	/** Remaining health after the event. */
	UPROPERTY()
	float Health = 0.0f;

	/** Height of the chop on the trunk above the base, cm (Damage). */
	UPROPERTY()
	float HitHeightCm = 0.0f;

	/** World yaw of the hit direction around the trunk, degrees (Damage, for the cut notch). */
	UPROPERTY()
	float HitYawDegrees = 0.0f;

	/** Direction the tree tips towards, world yaw degrees (Fell). */
	UPROPERTY()
	float FallYawDegrees = 0.0f;

	/** Final resting transform of a felled tree (Settled; stored as location + Euler angles). */
	UPROPERTY()
	FVector_NetQuantize FinalLocation = FVector::ZeroVector;

	UPROPERTY()
	float FinalYawDegrees = 0.0f;

	UPROPERTY()
	float FinalPitchDegrees = 0.0f;

	UPROPERTY()
	float FinalRollDegrees = 0.0f;

	/** Bit 0: Final* fields are valid. Other bits reserved. */
	UPROPERTY()
	uint8 Flags = 0;

	bool HasFinalTransform() const { return (Flags & 1) != 0; }
	void SetFinalTransform(const FVector& Location, float Yaw, float Pitch, float Roll)
	{
		FinalLocation = Location;
		FinalYawDegrees = Yaw;
		FinalPitchDegrees = Pitch;
		FinalRollDegrees = Roll;
		Flags |= 1;
	}
};

USTRUCT()
struct FExoVegEventBatch
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FExoVegEvent> Events;

	UPROPERTY()
	uint32 WorldSeed = 0;

	UPROPERTY()
	uint32 FirstSequence = 0;

	UPROPERTY()
	uint32 LastSequence = 0;

	UPROPERTY()
	bool bSyncBatch = false;

	UPROPERTY()
	int32 BatchIndex = 0;

	UPROPERTY()
	int32 BatchCount = 1;

	bool IsEmpty() const { return Events.Num() == 0; }
};

USTRUCT()
struct FExoVegSyncInfo
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 WorldSeed = 0;

	UPROPERTY()
	uint32 LatestSequence = 0;

	UPROPERTY()
	int32 TotalEvents = 0;

	UPROPERTY()
	bool bTruncated = false;
};
