#pragma once

#include "CoreMinimal.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "ExoCharacterMovement.generated.h"

/**
 * Stage 5.5 pure movement math shared by the mantle controller, the jump-feel logic and the self-tests.
 * Everything here is deterministic and free of engine state (no UWorld), so it can be unit-tested in the
 * ExoSelfTest commandlet (ExoMovement::SelfTests) and is reused 1:1 by the runtime code below.
 *
 * Units: cm, cm/s, seconds, degrees (Unreal 1 uu = 1 cm, gravity -980 cm/s^2 == 9.81 m/s^2).
 */
namespace ExoMovement
{
	/** Default Stage 5.5 tuning (cm, cm/s, seconds, degrees). */
	namespace Defaults
	{
		/** Real-world gravity: 9.81 m/s^2. Applied by CharacterMovement with GravityScale = 1.0 (no fake gravity). */
		constexpr float GravityCmS2 = 980.0f;
		/** Jump take-off speed (cm/s): apex 94.3 cm, air time 0.88 s (full held jump). */
		constexpr float JumpZVelocity = 430.0f;
		/** Variable jump height: releasing Space while rising keeps this fraction of the upward velocity. */
		constexpr float VariableJumpCutScale = 0.50f;
		/** Coyote time: jump still allowed this long after walking off a ledge. */
		constexpr float CoyoteTimeSeconds = 0.14f;
		/** Jump input buffer: a press this long before landing fires the jump on touchdown. */
		constexpr float JumpBufferSeconds = 0.14f;
		/** Air steering authority (0 = none, 1 = full ground acceleration in the air). */
		constexpr float AirControl = 0.36f;
		/** Almost no air braking: horizontal momentum carries naturally across a jump / fall. */
		constexpr float BrakingDecelerationFalling = 60.0f;
		/** Ground braking / start acceleration (walking): softer than the Stage 1 arcade values (8 / 2048 / 2400).
		 *  UE applies GroundFriction * BrakingFrictionFactor(2) + BrakingDecelerationWalking: a 560 cm/s walk stops in
		 *  ~0.26 s (~55 cm slide) instead of ~0.10 s (~29 cm). */
		constexpr float GroundFriction = 3.0f;
		constexpr float BrakingDecelerationWalking = 900.0f;
		constexpr float MaxAcceleration = 2000.0f;
		/** Extra ledge "perch" distance beyond MaxStepHeight (was 40: kept the pawn glued to drops up to ~90 cm). */
		constexpr float PerchAdditionalHeight = 12.0f;

		/** Mantle reach (ledge top above the feet): grounded walk-up vs jumping / airborne. */
		constexpr float MantleReachGroundCm = 125.0f;
		constexpr float MantleReachAirCm = 118.0f;
		/** Lowest ledge handled by the mantle (lower ledges are regular MaxStepHeight steps). */
		constexpr float MantleMinHeightCm = 58.0f;
		/** Mantle duration: short hop 0.30 s, 1 m block ~0.40 s, top of reach 0.44 s. */
		constexpr float MantleBaseDurationSeconds = 0.27f;
		constexpr float MantleDurationPerMeter = 0.13f;
		constexpr float MantleMinDurationSeconds = 0.30f;
		constexpr float MantleMaxDurationSeconds = 0.44f;
		/** Pause after a finished mantle before the next one may start. */
		constexpr float MantleCooldownSeconds = 0.25f;
		/** Small hop arc (cm) while sliding over the lip onto the top surface. */
		constexpr float MantleArcHeightCm = 6.0f;
	}

	/**
	 * Stage 5.6 water movement: jumps out of the water, one-shot surface leap and water -> ledge mantle.
	 * Units: cm, cm/s, seconds (depth values are positive BELOW the water surface, negative = above the surface).
	 */
	namespace Water
	{
		/** Shallow-wading jump: take-off velocity multiplier while the feet are at least 10 cm under water. */
		constexpr float WadingJumpScale = 0.90f;
		/** One-shot leap out of deep water at the surface: vertical take-off velocity (apex 112.7 cm at g = 980). */
		constexpr float LeapVelocityCmS = 470.0f;
		/** Horizontal boost along the input / facing direction when leaping (cm/s, small: mostly vertical). */
		constexpr float LeapForwardBoostCmS = 90.0f;
		/** Minimum time between two leaps (s). */
		constexpr float LeapCooldownSeconds = 0.45f;
		/** The body counts as "at the surface" when the head (capsule top) is at most this deep below the surface (cm) ... */
		constexpr float LeapMaxHeadDepthCm = 55.0f;
		/** ... or when the feet are at most this deep below the surface (cm); deeper = Space only swims up. */
		constexpr float LeapMaxFeetDepthCm = 135.0f;
		/** Free space required above the head for a leap (cm). */
		constexpr float LeapMinHeadroomCm = 120.0f;
		/** Safety timeout of the leap state (s): after this the swim controller takes over again. */
		constexpr float LeapMaxDurationSeconds = 2.5f;
		/** Water -> ledge mantle: ledge top may be at most this high above the WATER SURFACE (cm). */
		constexpr float MantleReachAboveSurfaceCm = 122.0f;
		/** Water -> ledge mantle: lip must be at least this high above the water surface (lower banks are walked out of). */
		constexpr float MantleMinLipAboveSurfaceCm = 35.0f;
		/** Water-anchored mantle only while wading at least this deep (cm); shallower wading uses the ground-anchored mantle. */
		constexpr float MantleMinWadingDepthCm = 50.0f;
		/** Water mantle duration: 0.34 s + 1.4 ms/cm of total climb (feet -> lip), clamped 0.46 .. 0.66 s. */
		constexpr float MantleBaseDurationSeconds = 0.34f;
		constexpr float MantleDurationPerCm = 0.0014f;
		constexpr float MantleMinDurationSeconds = 0.46f;
		constexpr float MantleMaxDurationSeconds = 0.66f;
	}

	/** Maximum jump apex height (cm) for an initial upward velocity and gravity (positive magnitude, cm/s^2). */
	float JumpApexHeightCm(float JumpVelocityCmS, float GravityCmS2 = Defaults::GravityCmS2);

	/** Time (s) to fall HeightCm from rest (free fall, no air drag). */
	float FreeFallTimeSeconds(float HeightCm, float GravityCmS2 = Defaults::GravityCmS2);

	/** Impact speed (cm/s, positive magnitude) after falling HeightCm from rest. */
	float FreeFallImpactSpeedCmS(float HeightCm, float GravityCmS2 = Defaults::GravityCmS2);

	/** True when a ledge whose top is LedgeHeightCm above the feet is within the mantle reach for the grounded/airborne state. */
	bool IsLedgeMantleReachable(float LedgeHeightCm, bool bAirborne, float GroundReachCm = Defaults::MantleReachGroundCm,
		float AirReachCm = Defaults::MantleReachAirCm, float MinHeightCm = Defaults::MantleMinHeightCm);

	/** Mantle duration (s) for a climb of HeightCm (clamped to 0.30 .. 0.44 s). */
	float ComputeMantleDurationSeconds(float HeightCm);

	/** Variable jump height: upward velocity left after releasing Space while rising. Non-positive Vz is unchanged. */
	float ComputeJumpCutVelocity(float CurrentVz, float CutScale = Defaults::VariableJumpCutScale);

	/** Remaining coyote window after TimeSinceGrounded seconds in the air (full window while grounded, 0 once expired). */
	float RemainingCoyoteSeconds(float TimeSinceGrounded, bool bGrounded, float CoyoteWindowSeconds = Defaults::CoyoteTimeSeconds);

	/** Remaining jump buffer (full window on a fresh press, decaying with TimeSincePressed, 0 once expired). */
	float RemainingJumpBufferSeconds(float TimeSincePressed, bool bFreshPress, float BufferWindowSeconds = Defaults::JumpBufferSeconds);

	/**
	 * Mantle trajectory (feet position) at normalized time Alpha in [0, 1].
	 *  - phase 1 [0, RiseEnd = 0.58]: ease-out rise straight up from StartFeet to StageFeet (keeps the start XY, pulls up along the wall);
	 *  - phase 2 [MoveStart = 0.42, 1]: smoothstep slide from the start XY to EndFeet.XY (over the lip) plus a sin() hop arc;
	 *    the vertical component settles from StageFeet.Z down to EndFeet.Z during the slide.
	 * Alpha = 0 returns StartFeet, Alpha = 1 returns EndFeet exactly; XY does not move before MoveStart.
	 */
	FVector EvaluateMantleFeet(float Alpha, const FVector& StartFeet, const FVector& StageFeet, const FVector& EndFeet, float ArcHeightCm);

	/** Total horizontal travel of a mantle (cm). */
	float MantleHorizontalDistanceCm(const FVector& StartFeet, const FVector& EndFeet);

	// ------------------------------------------------------------------ Stage 5.6: water leaps / water -> ledge mantle (pure)
	/**
	 * True when the swimmer may perform the one-shot surface leap: in water, not under a ceiling, close enough to the
	 * surface (head depth <= MaxHeadDepthCm OR feet depth <= MaxFeetDepthCm; depths are positive below the surface) and
	 * the cooldown since the last leap elapsed. Deep underwater it returns false (Space only swims up there).
	 */
	bool CanWaterLeap(bool bInWater, float HeadDepthBelowSurfaceCm, float FeetDepthBelowSurfaceCm, bool bUnderCeiling, double Now, double LastLeapTime,
		float MaxHeadDepthCm = Water::LeapMaxHeadDepthCm, float MaxFeetDepthCm = Water::LeapMaxFeetDepthCm, float CooldownSeconds = Water::LeapCooldownSeconds);

	/** Leap take-off velocity: vertical impulse UpSpeedCmS + a small forward boost along DirXY (any length, normalised). */
	FVector ComputeWaterLeapVelocity(const FVector& DirXY, float ForwardSpeedCmS = Water::LeapForwardBoostCmS, float UpSpeedCmS = Water::LeapVelocityCmS);

	/** Apex height (cm) above the take-off point of a water leap (vertical impulse only; horizontal boost does not change it). */
	float WaterLeapApexHeightCm(float UpSpeedCmS = Water::LeapVelocityCmS, float GravityCmS2 = Defaults::GravityCmS2);

	/**
	 * True when a ledge whose lip is LipAboveSurfaceCm above the water surface is a valid water -> ledge mantle target:
	 * lip within [MinLipCm, MaxReachAboveSurfaceCm] and the body at the surface (feet depth <= MaxFeetDepthCm).
	 * A 1 m block lip seen by a floating swimmer (feet ~110 cm under, head above water) qualifies; a 3 m wall does not.
	 */
	bool WaterMantleReachOk(float LipAboveSurfaceCm, float FeetDepthBelowSurfaceCm, float MaxReachAboveSurfaceCm = Water::MantleReachAboveSurfaceCm,
		float MinLipCm = Water::MantleMinLipAboveSurfaceCm, float MaxFeetDepthCm = Water::LeapMaxFeetDepthCm);

	/** Water -> ledge pull-up duration (s) for a climb of HeightCm (feet to lip): 0.34 s + 1.4 ms/cm, clamped 0.46 .. 0.66 s. */
	float ComputeWaterMantleDurationSeconds(float HeightCm);

	/** Wading jump: take-off velocity, scaled by WadingJumpScale when the feet are at least MinScaleDepthCm under water. */
	float ComputeWadingJumpVelocity(float JumpZVelocityCmS, float WadingDepthCm, float MinScaleDepthCm = 10.0f, float Scale = Water::WadingJumpScale);

	/**
	 * Pure self-tests for the movement math (jump apex / free fall, mantle reach + trajectory, variable jump cut,
	 * coyote / buffer windows, water leap / water mantle predicates). Appends one label per passing / failing check;
	 * the ExoSelfTest commandlet wires this.
	 */
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

/**
 * Stage 5.5 ExoWorld character movement.
 *
 * Extends the stock UCharacterMovementComponent with real-feel jump input assist (the physics itself stays stock:
 * 9.81 m/s^2 gravity with GravityScale 1.0, no fake downward forces):
 *  - coyote time: a jump still fires for JumpCoyoteSeconds after walking off a ledge (no double jump: the window is
 *    consumed by the jump itself and only exists for the first jump);
 *  - jump input buffering: Space pressed up to JumpBufferSeconds before landing fires the jump on touchdown;
 *  - variable jump height: releasing Space while rising cuts the upward velocity once (JumpCutScale, ~50 %).
 * The buffered / coyote jump itself goes through the regular ACharacter::Jump() -> CheckJumpInput -> DoJump path,
 * so crouch, water and movement-mode gates of the stock component keep working unchanged.
 */
UCLASS()
class EXOWORLD_API UExoCharacterMovementComponent : public UCharacterMovementComponent
{
	GENERATED_BODY()

public:
	UExoCharacterMovementComponent(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	/** Coyote time: seconds after walking off a ledge during which Jump still fires (0 disables). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Movement", meta = (ClampMin = "0.0", ClampMax = "0.5"))
	float JumpCoyoteSeconds = ExoMovement::Defaults::CoyoteTimeSeconds;

	/** Jump input buffer: a press this many seconds before landing fires the jump on touchdown (0 disables). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Movement", meta = (ClampMin = "0.0", ClampMax = "0.5"))
	float JumpBufferSeconds = ExoMovement::Defaults::JumpBufferSeconds;

	/** Variable jump height: releasing Space while rising scales the upward velocity by this factor (1 disables). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Movement", meta = (ClampMin = "0.05", ClampMax = "1.0"))
	float JumpCutScale = ExoMovement::Defaults::VariableJumpCutScale;

	/** Stage 5.6: shallow-wading jump take-off velocity multiplier (water drag, 1 = no reduction). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|Water", meta = (ClampMin = "0.3", ClampMax = "1.0"))
	float WadingJumpScale = ExoMovement::Water::WadingJumpScale;

	// ------------------------------------------------------------------ jump feel input API (called by the character)
	/** Jump key pressed: buffers the press; the jump fires when grounded or within the coyote window. */
	void RequestJump();
	/** Jump key released: variable jump height cut while still rising from the player's jump. */
	void ReleaseJump();
	/** Clears coyote / buffer / cut / hold state (mantle start, teleport, freeze, seat, death). */
	void ResetJumpAssist();

	bool CanCoyoteJump() const { return CoyoteRemaining > 0.0f; }
	bool IsJumpHeld() const { return bJumpHeld; }
	bool IsJumpCutAvailable() const { return bJumpCutAvailable; }
	float GetCoyoteRemainingSeconds() const { return CoyoteRemaining; }
	float GetJumpBufferRemainingSeconds() const { return JumpBufferRemaining; }
	/** Peak downward speed (cm/s, positive) of the current / just-finished fall (for landing feedback). */
	float GetFallSpeedPeakCmS() const { return FallSpeedPeakCmS; }
	/** Seconds spent airborne in the current / just-finished fall. */
	float GetCurrentAirTimeSeconds() const { return AirTimeSeconds; }
	float GetLastLandingSpeedCmS() const { return LastLandingSpeedCmS; }
	float GetLastAirTimeSeconds() const { return LastAirTimeSeconds; }
	float GetLastJumpBufferAgeSeconds() const { return LastJumpBufferAgeSeconds; }
	float GetLastCoyoteAgeSeconds() const { return LastCoyoteAgeSeconds; }
	FString GetLastJumpKind() const { return LastJumpKind; }

	/** QA: log one "ExoMove: T ..." telemetry line per frame while enabled. */
	void SetTraceEnabled(bool bInTraceEnabled) { bTraceEnabled = bInTraceEnabled; }
	bool IsTraceEnabled() const { return bTraceEnabled; }

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual bool DoJump(bool bReplayingMoves) override;
	virtual bool DoJump(bool bReplayingMoves, float DeltaTime) override;

private:
	void UpdateJumpAssist(float DeltaTime);
	void TryCutJump();
	void LogTrace() const;

	/** Seconds of jump still allowed after leaving the ground (coyote window, consumed by a jump). */
	float CoyoteRemaining = 0.0f;
	/** Seconds left on a buffered Space press. */
	float JumpBufferRemaining = 0.0f;
	/** True while the Jump key is held (variable jump height). */
	bool bJumpHeld = false;
	/** True after a player jump while still rising: releasing Space cuts the rise once. */
	bool bJumpCutAvailable = false;
	bool bWasGrounded = false;

	/** Air time of the current fall (s) and its peak downward speed (cm/s). */
	float AirTimeSeconds = 0.0f;
	float FallSpeedPeakCmS = 0.0f;
	/** Values captured at the last landing (landing camera dip / QA). */
	float LastLandingSpeedCmS = 0.0f;
	float LastAirTimeSeconds = 0.0f;
	/** Diagnostics of the last executed jump ("ground" / "coyote" / "buffer" + measured age in seconds). */
	FString LastJumpKind;
	float LastJumpBufferAgeSeconds = 0.0f;
	float LastCoyoteAgeSeconds = 0.0f;
	/** Pending tag set by UpdateJumpAssist right before CharacterOwner->Jump(); consumed by DoJump. */
	FString PendingJumpKind;
	float PendingJumpAge = 0.0f;

	bool bTraceEnabled = false;
};
