#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Trees/ExoTreeTypes.h"
#include "ExoAlderActor.generated.h"

class UStaticMeshComponent;
class UCapsuleComponent;
class UProceduralMeshComponent;
class UExoVegetationEffectsComponent;
class UMaterialInstanceDynamic;

/**
 * Stage 4 — actor for a Black Alder tree that is no longer an untouched HISM instance
 * (Damaged, Falling or Felled). Written from scratch for the Alder system; undamaged trees stay
 * in AExoTreeWorldActor HISM components.
 *
 * Visuals:
 *   Root (pivot on the ground at the trunk base)
 *    +- TreeMesh    pack SM_BlackAlder_* (SimpleWind mesh + pack materials), scale = tree scale
 *    +- NotchMesh   UProceduralMeshComponent: merged V-notch wedges at the hit positions (bright
 *    |              upper cut face, mid lower cut face, dark deep cavity), rebuilt on every hit
 *    +- Effects     UExoVegetationEffectsComponent: pooled wood chips + chop/impact sounds
 *
 * Behaviour:
 *  - ApplyDamage: updates health/stage, deepens/creates a V-notch, kicks a damped tilt shake
 *    (<= ~1.6 deg, ~0.65 s), spawns chips + S_Chop_Wood (and S_Chop_Break on the felling hit).
 *  - BeginFalling: deterministic hinge fall about the ground pivot in the hit direction
 *    (theta = ThetaRest * u^2.15, duration 1.5..2.8 s from height), landing exactly on the
 *    terrain-aware rest transform computed by ExoTreeMath::ComputeRestPose. Impact chips +
 *    S_TreeImpact when it settles, then the OnSettled callback fires once.
 *  - SnapFelled: instant placement at the authoritative rest transform (replay / late join).
 */
UCLASS()
class EXOWORLD_API AExoAlderActor : public AActor
{
	GENERATED_BODY()

public:
	/** Maximum distinct notch wedges kept on one trunk (oldest is replaced). */
	static constexpr int32 MaxNotches = 4;
	/** Fall progress exponent (slow lean, accelerating slam). */
	static constexpr float FallEaseExponent = 2.15f;

	AExoAlderActor();

	virtual void Tick(float DeltaSeconds) override;

	/** Initialises the actor as a (damaged) standing tree. bPlayHitFx triggers chips/sound/shake. */
	void InitStanding(uint64 InTreeId, uint8 InVariant, const FVector& BasePos, float InYawDeg, float InScale, float InHealth, float InMaxHealth, uint8 InStage, float InHitZ, float InHitYawWorld, bool bPlayHitFx, uint8 HitSeed);

	/** Applies one authoritative damage state while standing. */
	void ApplyDamage(float InHealth, float InMaxHealth, uint8 InStage, float InHitZ, float InHitYawWorld, bool bPlayHitFx, uint8 HitSeed);

	/** Starts the hinge fall toward InFallYawDeg. bAnimate=false snaps straight to the rest pose. */
	void BeginFalling(float InFallYawDeg, const FVector& InRestLoc, const FRotator& InRestRot, bool bAnimate, bool bPlayFx);

	/** Places the actor at an authoritative resting transform (replay / late join); no animation. */
	void SnapFelled(const FVector& InRestLoc, const FRotator& InRestRot);

	/** Cosmetic burst for harvesting one log from the lying trunk (chips + chop sound). */
	void PlayHarvestFx(const FVector& NearPointCm, uint8 Seed);

	/** Invoked exactly once when an animated fall reaches its resting pose. */
	void SetOnSettled(TFunction<void(AExoAlderActor*, uint64, const FVector&, const FRotator&)> InCallback) { OnSettled = MoveTemp(InCallback); }

	uint64 GetTreeId() const { return TreeId; }
	uint8 GetVariant() const { return Variant; }
	bool IsFallingNow() const { return State == EState::Falling; }
	bool IsFelledNow() const { return State == EState::Felled; }
	bool IsStandingNow() const { return State == EState::Standing; }
	bool IsShakingNow() const { return bShaking; }
	/** Spawn yaw of the HISM instance this actor replaced (degrees). */
	float GetTreeYawDegrees() const { return TreeYawDeg; }
	/** World pose of the standing tree at rest: exactly the HISM instance transform (base pos + yaw). */
	FVector GetStandingRestLocation() const { return BasePos; }
	FRotator GetStandingRestRotation() const;
	int32 GetNotchCount() const { return Notches.Num(); }
	float GetHealth() const { return Health; }
	float GetFallDurationSeconds() const { return FallDuration; }
	float GetFallYawDegrees() const { return FallYawDeg; }
	float GetTreeHeightCm() const { return TreeHeightCm; }
	UStaticMeshComponent* GetTreeMesh() const { return TreeMesh; }
	UProceduralMeshComponent* GetNotchMesh() const { return NotchMesh; }
	UExoVegetationEffectsComponent* GetEffects() const { return Effects; }

private:
	enum class EState : uint8
	{
		Standing = 0,
		Falling = 1,
		Felled = 2
	};

	struct FNotch
	{
		/** Tree-local yaw (deg) from the trunk axis towards the hit point. */
		float LocalYaw = 0.0f;
		/** Height above the tree base, cm. */
		float CenterZ = 100.0f;
		/** 0..1 wedge size. */
		float Growth = 0.3f;
	};

	void ApplyMeshVisual();
	void ClampHitZ(float& InOutZ) const;
	void AddNotch(float InHitZ, float InHitYawWorld, float InGrowth);
	void RebuildNotches();
	void ClearNotches();
	UMaterialInstanceDynamic* GetWoodMaterial(int32 Section);
	void StartShake(float InHitYawWorld, float Strength);
	void ApplyStandingPose(const FRotator& Rot);
	void RestoreStandingPose();
	void LogPose(const TCHAR* Phase) const;
	void EnableLogCollision();
	void DisableLogCollision();
	void SpawnHitFx(float InHitZ, float InHitYawWorld, uint8 Seed, bool bFellingBlow);
	void SpawnFallStartFx();
	void SpawnImpactFx();
	void FinishFall();

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<UStaticMeshComponent> TreeMesh;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<UProceduralMeshComponent> NotchMesh;

	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<UExoVegetationEffectsComponent> Effects;

	/** Blocking capsule of the lying log: disabled while the tree stands (the pooled base collider blocks then) and enabled along the trunk once felled. */
	UPROPERTY(VisibleAnywhere, Category = "ExoWorld|Alder")
	TObjectPtr<UCapsuleComponent> LogCollision;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> WoodMaterials;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> FallbackCylinder;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> FallbackBarkMaterial;

	EState State = EState::Standing;
	uint64 TreeId = 0;
	uint8 Variant = 0;
	float TreeYawDeg = 0.0f;
	float TreeScale = 1.0f;
	float TreeHeightCm = 1000.0f;
	/** Hinge / rest radius (visual trunk radius near the base) shared with ComputeRestPose. */
	float HingeRadiusCm = 10.0f;
	float Health = 100.0f;
	float MaxHealth = 100.0f;
	uint8 Stage = 0;
	FVector BasePos = FVector::ZeroVector;

	TArray<FNotch> Notches;

	// Hit shake (damped cosmetic tilt about a horizontal axis through the base). The tilt is ALWAYS
	// composed on top of TreeYawDeg: the tree never changes heading or position, and the pose at the
	// end of every shake is exactly the spawn pose (Stage 5.3 fix for the "tree turns on first hit" bug).
	bool bShaking = false;
	float ShakeElapsed = 0.0f;
	float ShakeDuration = 0.65f;
	float ShakeAmplitudeDeg = 1.0f;
	/** Shake axis in tree-local space (rotated by the tree yaw to get the world push axis). */
	FVector ShakeAxis = FVector::RightVector;

	// Fall
	float FallYawDeg = 0.0f;
	float ThetaRestDeg = 90.0f;
	float FallDuration = 2.0f;
	float FallElapsed = 0.0f;
	FVector RestLoc = FVector::ZeroVector;
	FRotator RestRot = FRotator::ZeroRotator;
	bool bFallPlayFx = false;
	bool bImpactFxPlayed = false;
	bool bSettledNotified = false;

	TFunction<void(AExoAlderActor*, uint64, const FVector&, const FRotator&)> OnSettled;
};
