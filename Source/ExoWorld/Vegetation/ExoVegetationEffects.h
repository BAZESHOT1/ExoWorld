#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "ExoVegetationEffects.generated.h"

class UInstancedStaticMeshComponent;
class UMaterialInterface;
class USoundBase;

/** Visual style of a chip burst. */
enum class EExoVegChipStyle : uint8
{
	/** Fresh light wood / bark chips (axe hits, tree impact). */
	Wood = 0,
	/** Leaves / needles / twigs (tree impact, shrub breaks). */
	Foliage = 1
};

/**
 * STAGE 2 — lightweight, pooled cosmetic effects shared by tree actors (and usable by shrubs).
 *
 * Chips are NOT Chaos actors and NOT individual components: one lazily-created
 * UInstancedStaticMeshComponent per style (wood / foliage) renders up to MaxChips cube instances
 * (2-6 cm) that are integrated kinematically (ballistic + tumbling) in TickComponent for ~0.4-1.2 s.
 * The component only ticks while at least one chip is alive. Pools are kept in world space
 * (absolute transforms) so chips do not rotate with a falling tree actor.
 * Total budget: at most 64 live chips per tree actor; when exhausted the oldest pool slot is reused.
 *
 * If the optional materials/meshes in /Game are missing the component silently falls back to
 * /Engine/BasicShapes/Cube + BasicShapeMaterial (dynamic MID, warm light wood / leaf green).
 */
UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoVegetationEffectsComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	static constexpr int32 MaxChips = 64;

	UExoVegetationEffectsComponent();

	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/**
	 * Spawns Count wood or foliage chips at OriginCm flying roughly along OutwardDir (world space,
	 * XY direction towards the attacker) with an upward arc. Deterministic when Seed != 0.
	 */
	void SpawnChips(const FVector& OriginCm, const FVector& OutwardDir, int32 Count, EExoVegChipStyle Style, uint8 Seed = 0, float SpeedScale = 1.0f);

	/**
	 * Tree fall impact: 20-30 chips spread along the fallen trunk (bark + foliage) and a few kicked
	 * towards the crown. BaseCm is the tree pivot on the ground, FallDir the horizontal fall direction.
	 */
	void SpawnFallImpactBurst(const FVector& BaseCm, const FVector& FallDir, float TreeHeightCm, float TreeRadiusCm, int32 Count = 26, uint8 Seed = 0);

	/** Immediately hides every live chip and stops ticking. */
	void ClearChips();

	int32 GetActiveChipCount() const { return ActiveChipCount; }

private:
	struct FChip
	{
		bool bActive = false;
		bool bFoliage = false;
		int32 PoolIndex = -1;
		FVector Pos = FVector::ZeroVector;
		FVector Vel = FVector::ZeroVector;
		FQuat Rot = FQuat::Identity;
		FVector Axis = FVector::UpVector;
		float AngSpeed = 0.0f;
		float Age = 0.0f;
		float Life = 0.8f;
		float SizeCm = 3.0f;
		float FloorZ = -1.0e9f;
	};

	void EnsureRng(uint8 Seed);
	UInstancedStaticMeshComponent* EnsurePool(bool bFoliage);
	UMaterialInterface* GetChipMaterial(bool bFoliage);
	void WriteChip(const FChip& Chip);
	void DeactivateChip(FChip& Chip);
	void FlushPool(bool bFoliage);
	void SpawnOne(const FVector& Origin, const FVector& Velocity, bool bFoliage, float SizeCm, float LifeSeconds);

	FChip Chips[MaxChips];
	int32 PoolCursor[2] = { 0, 0 };
	int32 ActiveChipCount = 0;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> WoodInstances;

	UPROPERTY(Transient)
	TObjectPtr<UInstancedStaticMeshComponent> FoliageInstances;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> WoodChipMaterial;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> FoliageChipMaterial;

	FRandomStream Rng;
	bool bRngSeeded = false;
	bool bPoolDirty[2] = { false, false };
};

/**
 * Quiet vegetation sound library for /Game/Audio/Vegetation/<Name>.
 *
 * Assets are optional: a missing sound resolves to nullptr once (cached) and stays silent without
 * warnings or crashes. Playback is spatialised through a transient sphere-attenuation object
 * (inner radius 6 m, falloff 65 m) so SoundWaves do not need their own attenuation asset.
 * Expected names: S_Chop_Wood_1..3, S_Chop_Break_1..2, S_TreeCreak_1..2, S_TreeFall_1..2,
 * S_TreeImpact_1..2, S_ShrubBreak_1..2. The shrub break pair is exposed for the vegetation
 * subsystem's shrub removal path.
 */
namespace ExoVegAudio
{
	/** Loads (and caches) a sound by asset name such as TEXT("S_Chop_Wood_2"); nullptr if absent. */
	EXOWORLD_API USoundBase* LoadVegSound(const FString& SoundName);

	/** Plays one named sound at a world location with default spatial attenuation. */
	EXOWORLD_API void PlayVegSoundAt(const UObject* WorldContextObject, const FString& SoundName, const FVector& LocationCm, float Volume = 1.0f, float Pitch = 1.0f);

	/** Plays a random variant BaseName_<First..Last> (e.g. S_Chop_Wood, 1, 3) with slight pitch jitter. */
	EXOWORLD_API void PlayRandomVegSound(const UObject* WorldContextObject, const FString& BaseName, int32 FirstIndex, int32 LastIndex, const FVector& LocationCm, float Volume = 1.0f, float PitchJitter = 0.06f);
}
