#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Core/ExoTypes.h"
#include "Mining/ExoStabilitySolver.h"
#include "Water/ExoWaterPhysics.h"
#include "ExoDebrisField.generated.h"

class UStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;
class UExoWaterSubsystem;

/**
 * Pooled Chaos rigid-body fragments for mining debris and small collapses.
 * One actor owns a fixed pool of UStaticMeshComponents; recycled fragments are reused instead of
 * spawning actors, simulate only while active, use material density for mass, rely on Chaos sleep
 * and cull themselves after FragmentLifetime or when the pool is full.
 *
 * Stage 3 (water): every active fragment queries UExoWaterSubsystem::QueryWaterAt at its location
 * and, when the column is deeper than 1 cm and the fragment is at least partly submerged, receives
 * buoyancy + hydrodynamic drag via ExoWaterPhysics::ComputeBuoyancyAndDrag (AddForce) plus angular
 * water drag (AddTorqueInRadians). Chaos gravity supplies the weight. Light bodies (wood chips,
 * probes with density < 1000 kg/m^3) bob at the surface and drift with the water velocity; rock,
 * soil and metal fragments sink slowly. Sleeping fragments are woken only when the water actually
 * pushes them (net upward force or flowing water), so floating objects can settle and sleep.
 *
 * SpawnWaterProbe() adds a pooled cube probe with an arbitrary density for console/debug tests
 * (console command ExoWaterProbe).
 */
UCLASS()
class EXOWORLD_API AExoDebrisField : public AActor
{
	GENERATED_BODY()

public:
	AExoDebrisField();

	/** Creates the pool. MaterialBySlot is indexed by EExoMaterial (missing entries fall back). */
	void Initialize(int32 MaxFragments, const TArray<UMaterialInterface*>& MaterialBySlot);

	/** Deterministic cosmetic/physical fragments for one dig. */
	void SpawnForDig(const FExoDigOp& Op, EExoMaterial DominantMaterial, const TArray<EExoMaterial>& ExtraMaterials);

	/** Fragments for stability collapse hints. */
	void SpawnCollapse(const TArray<FExoCollapseFragmentHint>& Hints, EExoMaterial DominantMaterial);

	/**
	 * Stage 3: spawn one pooled cube probe with an explicit density for water physics tests.
	 *   DensityKgM3: 600 floats (60 % submerged), 1000 is neutrally buoyant, 2600 sinks.
	 *   SizeCm: cube edge length (clamped 10..200 cm), default 40 cm.
	 * Uses a pool slot like any fragment (oldest is recycled when the pool is full); lifetime 60 s.
	 * Safe to call with an uninitialised field (returns INDEX_NONE). Returns the slot index or INDEX_NONE.
	 */
	int32 SpawnWaterProbe(const FVector& LocationCm, float DensityKgM3, float SizeCm = 40.0f);

	void Tick(float DeltaSeconds) override;

	int32 GetActiveCount() const { return ActiveCount; }
	int32 GetPoolSize() const { return Pool.Num(); }
	int32 GetPoolCapacity() const { return Capacity; }
	/** Number of active fragments that had water forces applied during the last Tick (debug/HUD). */
	int32 GetInWaterCount() const { return InWaterCount; }
	void CullDistant(const FVector& FocusCm, float MaxDistanceCm = 6500.0f);
	void RecycleAll();

private:
	struct FFractureSlot
	{
		TObjectPtr<UStaticMeshComponent> Component = nullptr;
		float SpawnTime = -1000.0f;
		float Lifetime = 22.0f;
		bool bActive = false;
		EExoMaterial Material = EExoMaterial::Stone;
		/** Stage 3 water body (mass is the Chaos mass in kg; volume in cm^3; height in cm). */
		FExoBuoyancyBody WaterBody;
		/** True when water forces were applied to this slot on the last Tick. */
		bool bInWater = false;
		/** True for ExoWaterProbe bodies (cube mesh, exact mass from DensityKgM3, 60 s lifetime). */
		bool bProbe = false;
	};

	UStaticMeshComponent* AcquireSlot(int32& OutIndex);
	void ActivateSlot(int32 Index, const FVector& LocationCm, const FVector& VelocityCmS, const FVector& AngularVelocityRadS, const FVector& Scale, EExoMaterial Material, float LifetimeSeconds, float DensityOverrideKgM3 = 0.0f, bool bProbeBody = false);
	/** Deactivates a slot (physics off, hidden, back on the free list). Idempotent. */
	void DeactivateSlot(int32 Index);
	/** Stage 3: applies buoyancy + drag (+ angular drag) to one active fragment and updates its water flag. */
	void ApplyWaterForces(int32 Index, FFractureSlot& Slot, UExoWaterSubsystem* Water, int32& InOutInWaterCount);
	UMaterialInterface* FindSlotMaterial(EExoMaterial Material) const;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> Pool;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInterface>> SlotMaterials;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMesh>> RockMeshes;

	/** Engine unit cube (1 m) used by water probes. */
	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> ProbeMesh;

	TArray<FFractureSlot> Slots;
	TArray<int32> FreeList;
	int32 Capacity = 0;
	int32 ActiveCount = 0;
	int32 InWaterCount = 0;
	int32 NextRoundRobin = 0;
	double WorldTime = 0.0;
	FRandomStream Rng;
};
