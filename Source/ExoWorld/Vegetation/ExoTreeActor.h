#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Vegetation/ExoVegetationTypes.h"
#include "ExoTreeActor.generated.h"

class UStaticMesh;
class UStaticMeshComponent;
class UCapsuleComponent;
class UProceduralMeshComponent;
class UMaterialInterface;
class UExoVegetationEffectsComponent;

/** Lifecycle state of a modified (damaged / falling / felled) tree actor. */
enum class EExoTreeActorState : uint8
{
	/** Damaged but upright; swap in HISM visuals already removed by the subsystem. */
	Standing = 0,
	/** Kinematic deterministic fall around a ground hinge; lands exactly on the rest pose. */
	Falling = 1,
	/** Resting on the terrain with a trunk capsule collider; never auto-destroyed. */
	Felled = 2
};

/**
 * STAGE 2 / 2.5 — actor for a tree that is no longer an untouched HISM instance.
 *
 * Undamaged standing trees stay in the global HISM components (AExoVegetationWorldActor). The
 * vegetation subsystem spawns this actor only when a tree becomes Damaged, Unstable, Falling or
 * Felled, and calls one of the three entry points below:
 *
 *   InitStanding(...)  - damaged upright tree: authored visual mesh + procedural chop notch(es)
 *                        + standing trunk capsule collider.
 *   BeginFalling(...)  - deterministic kinematic hinge fall. The rest transform is resolved ONCE in
 *                        BeginFalling via UVegetationSubsystem::ComputeFelledRestTransform (pure SDF
 *                        terrain sampling -> identical on server and clients) and cached. Every tick
 *                        builds the pose as a pure function of u = t / T:
 *                           rotation  Q(u)  = Quat(FallAxis, preLean+wobble) * Slerp(Q0, QRest, w(u))
 *                           position  P(u)  = lerp(B, Rest, w(u)) - Up * DigIn * sin^2(pi*u)
 *                           w(u) = u^FallEaseExponent,  T = clamp(sqrt(2H/g_eff), 1.6, 4.2) s
 *                        At u = 1 both formulas are exactly RestLoc/RestRot (w(1)=1, sin(pi)=0),
 *                        so FinishFall applies the cached rest pose with zero discontinuity. The
 *                        root path dips slightly below the old base mid-fall (butt/roots grind
 *                        into the soil) and rises smoothly to the bedded rest height.
 *   SnapFelled(...)    - instant placement at an authoritative rest transform (late join / sync /
 *                        persistence replay); no animation, no callback, optional silent.
 *
 * Visuals:
 *   Root (tree base pivot, actor yaw = tree yaw)
 *    +- TreeMesh         manifest mesh (FExoVegetationRenderLibrary), visual only, scale = Scale,
 *    |                   relative Z = ground offset * Scale; fallback = scaled engine cylinder.
 *    +- NotchMesh[0..5]  UProceduralMeshComponent axe bites rebuilt on every damage stage; one per
 *    |                   distinct hit location (max 6). Each notch is a 4-section mesh: bright cut
 *    |                   face, mid-tone cut face, dark apex seam, torn bark lip collar.
 *    +- ButtCapMesh      procedural cut-wood disc closing the open bottom of the trunk when felled.
 *    +- TrunkCollision   UCapsuleComponent, BlockAll / WorldStatic, disabled while falling.
 *    +- Effects          UExoVegetationEffectsComponent: pooled ISM chips + spatial sounds.
 *
 * The actor is NOT replicated: every client derives it from the shared seed plus ordered
 * FExoVegEvent entries (Damage / Fell / Settled) and the deterministic rest resolver.
 * It remains until the owning chunk unloads (the subsystem destroys it through RemoveTreeActor).
 */
UCLASS()
class EXOWORLD_API AExoTreeActor : public AActor
{
	GENERATED_BODY()

public:
	/** Maximum number of distinct chop-notch meshes kept on one trunk. */
	static constexpr int32 MaxNotches = 6;

	/** Effective tipping gravity used by the fall curve (cm/s^2). */
	static constexpr float FallGravityCm = 450.0f;
	static constexpr float FallMinDuration = 1.6f;
	static constexpr float FallMaxDuration = 4.2f;
	/** Progress exponent of the tipping weight w(u) = u^p (u = t / T). 2.15 gives a slow lean then a fast slam. */
	static constexpr float FallEaseExponent = 2.15f;

	AExoTreeActor();

	virtual void Tick(float DeltaSeconds) override;

	// ==================================================================== Subsystem API (exact signatures)

	/** Initialises / re-initialises this actor as a damaged (or merely unstable) upright tree. */
	void InitStanding(uint64 InTreeId, uint8 InSpecies, uint8 InVariant, const FVector& BaseLocationCm, float YawDegrees, float InScale, float InHeightCm, float InTrunkRadiusCm, float InMaxHealth, float InHealth, uint8 InDamageStage, float InLastHitHeightCm, float InLastHitYawDegrees);

	/**
	 * Applies one authoritative damage state. Grows / adds a notch at (InHitHeightCm, InHitYawDegrees)
	 * and optionally spawns chips + chop sound. Must only be called on a Standing actor.
	 */
	void ApplyDamageVisual(float InHealth, float InMaxHealth, uint8 InStage, float InHitHeightCm, float InHitYawDegrees, bool bPlayEffects);

	/** Resolves and caches the rest pose, then starts the deterministic hinge fall. InCause is an EVegRemovalCause value. */
	void BeginFalling(uint64 InTreeId, uint8 InSpecies, uint8 InVariant, const FVector& BaseLocationCm, float YawDegrees, float InScale, float HeightCm, float TrunkRadiusCm, float InFallYawDegrees, uint8 InCause, bool bPlayEffects);

	/** Instantly places the actor at an authoritative resting transform (no animation, no callback). */
	void SnapFelled(uint64 InTreeId, uint8 InSpecies, uint8 InVariant, const FVector& FinalLocationCm, const FRotator& FinalRotation, float InScale, bool bPlayImpact);

	/** Invoked exactly once when a played fall finishes (after state == Felled, transform applied, collision built). */
	void SetOnSettled(TFunction<void(AExoTreeActor*, uint64, const FVector&, const FRotator&)> InCallback);

	uint64 GetTreeId() const { return TreeId; }
	bool IsFallingNow() const { return State == EExoTreeActorState::Falling; }
	bool IsFelledNow() const { return State == EExoTreeActorState::Felled; }
	float GetHeightCm() const { return TreeHeightCm; }

	// ==================================================================== Extra read-only state (HUD / debug / tests)
	EExoTreeActorState GetState() const { return State; }
	uint8 GetSpecies() const { return Species; }
	float GetTrunkRadiusCm() const { return TreeTrunkRadiusCm; }
	float GetFallDurationSeconds() const { return FallDuration; }
	float GetFallElapsedSeconds() const { return FallElapsed; }
	float GetFallYawDegrees() const { return FallYawDegrees; }
	float GetHealth() const { return Health; }
	int32 GetNumNotches() const { return NotchRecords.Num(); }
	UStaticMeshComponent* GetTreeMesh() const { return TreeMesh; }
	UCapsuleComponent* GetTrunkCollision() const { return TrunkCollision; }
	UExoVegetationEffectsComponent* GetEffects() const { return Effects; }

private:
	/**
	 * One chop location on the trunk.
	 * WorldHitYawDegrees follows the subsystem convention: world yaw from the trunk centre towards the
	 * hit point (the side facing the attacker), i.e. FExoVegEvent::HitYawDegrees.
	 */
	struct FNotchRecord
	{
		float WorldHitYawDegrees = 0.0f;
		float CenterZ = 120.0f;
		float Growth = 0.0f;
	};

	void ApplyTreeMeshVisual(uint8 InSpecies, uint8 InVariant, float InScale);
	void ConfigureStandingCollision();
	void ConfigureFelledCollision();
	void DisableTrunkCollision();

	void ClearNotches();
	void AddOrUpdateNotch(float HitHeightCm, float HitYawDegrees, uint8 Stage);
	void RebuildNotchMeshes();
	UProceduralMeshComponent* EnsureNotchMesh(int32 Index);
	UProceduralMeshComponent* EnsureButtCapMesh();
	void RebuildButtCap();
	UMaterialInterface* GetNotchSectionMaterial(int32 Section);
	/** Visual trunk radius (cm) at local height LocalZcm, from the species mesh profile (or fallback cylinder). */
	float ComputeNotchVisualRadiusCm(float LocalZcm) const;
	float ClampNotchZ(float InZ) const;

	void SpawnHitEffects(float CenterZ, float LocalOutYawRad, uint8 Stage, float NewHealth);
	void PlayImpactEffects(const FVector& RestLocation, const FRotator& RestRotation);
	bool ResolveFallRest(FVector& OutLoc, FRotator& OutRot) const;
	void ApplyFallPose(float U);
	void FinishFall();
	void ComputeFallbackRest(FVector& OutLoc, FRotator& OutRot) const;

	// -------------------------------------------------------------------- components
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Tree")
	TObjectPtr<USceneComponent> Root;

	/** Authored tree mesh (visual only, NoCollision). */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Tree")
	TObjectPtr<UStaticMeshComponent> TreeMesh;

	/** Trunk collider: standing lower-trunk capsule or felled capsule lying along the trunk. */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Tree")
	TObjectPtr<UCapsuleComponent> TrunkCollision;

	/** Pooled chip + sound helper (chips live in world space, independent of this actor's rotation). */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Tree")
	TObjectPtr<UExoVegetationEffectsComponent> Effects;

	/** Dynamically created procedural notch meshes (one per distinct hit location, max MaxNotches). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UProceduralMeshComponent>> NotchMeshes;

	/** Procedural cut-wood disc that closes the open bottom of the trunk (visible once the tree lies down). */
	UPROPERTY(Transient)
	TObjectPtr<UProceduralMeshComponent> ButtCapMesh;

	/** Cached per-section materials: 0 bright cut face, 1 mid cut face, 2 deep apex seam, 3 torn bark lip. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInterface>> NotchSectionMaterials;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> BarkFallbackMaterial;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> FallbackCylinderMesh;

	// -------------------------------------------------------------------- tree identity / damage
	EExoTreeActorState State = EExoTreeActorState::Standing;
	uint64 TreeId = 0;
	uint8 Species = 0;
	uint8 Variant = 0;
	float TreeScale = 1.0f;
	float TreeHeightCm = 1000.0f;
	float TreeTrunkRadiusCm = 30.0f;
	float TreeYawDegrees = 0.0f;
	float MaxHealth = 100.0f;
	float Health = 100.0f;
	uint8 DamageStage = 0;
	float LastHitHeightCm = 0.0f;
	float LastHitYawDegrees = 0.0f;
	/** True when the plain engine cylinder fallback is shown (notch radius then uses TreeTrunkRadiusCm directly). */
	bool bFallbackTrunkMesh = false;

	TArray<FNotchRecord> NotchRecords;

	// -------------------------------------------------------------------- fall simulation
	FVector BaseLocationCm = FVector::ZeroVector;
	float FallYawDegrees = 0.0f;
	uint8 FallCause = 0;
	/** Horizontal unit axis Z x FallDir: positive rotation tips local +Z towards the fall direction. */
	FVector FallAxis = FVector::RightVector;
	FQuat BaseRotationQuat = FQuat::Identity;
	/** Rest pose resolved once in BeginFalling; Tick's pose at u = 1 equals this pose exactly. */
	FVector FallRestLocationCm = FVector::ZeroVector;
	FRotator FallRestRotation = FRotator::ZeroRotator;
	FQuat FallRestQuat = FQuat::Identity;
	bool bFallRestResolved = false;
	float FallDuration = 2.5f;
	float FallElapsed = 0.0f;
	/** Support-loss only: smooth pre-lean bump and decaying wobble (both vanish at u = 0 and u = 1). */
	float FallPreLeanRad = 0.0f;
	float FallWobbleRad = 0.0f;
	bool bSupportLostFall = false;
	bool bFallPlayEffects = false;
	bool bFallSoundPlayed = false;
	bool bSettledNotified = false;
	bool bImpactEffectsPlayed = false;

	TFunction<void(AExoTreeActor*, uint64, const FVector&, const FRotator&)> OnSettledCallback;
};
