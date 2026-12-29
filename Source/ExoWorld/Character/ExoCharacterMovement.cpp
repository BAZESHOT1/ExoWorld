// Stage 5.5 (Agent MOVEMENT): pure movement math + ExoWorld character movement component.
//  - namespace ExoMovement: deterministic jump / fall / mantle math shared by the runtime code and the self-tests;
//  - UExoCharacterMovementComponent: coyote time, jump input buffering, variable jump height + QA telemetry.
// The stock UCharacterMovementComponent physics is kept (gravity 9.81 m/s^2 via GravityScale 1.0, terminal velocity
// from the physics volume, momentum-preserving falling): nothing here injects artificial downward forces or velocity resets.
#include "Character/ExoCharacterMovement.h"

#include "Character/ExoPlayerCharacter.h"
#include "Core/ExoLog.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "GameFramework/PhysicsVolume.h"

// ============================================================================ ExoMovement pure math

namespace ExoMovement
{
	float JumpApexHeightCm(float JumpVelocityCmS, float GravityCmS2)
	{
		const float G = FMath::Max(GravityCmS2, 1.0f);
		return JumpVelocityCmS > 0.0f ? (JumpVelocityCmS * JumpVelocityCmS) / (2.0f * G) : 0.0f;
	}

	float FreeFallTimeSeconds(float HeightCm, float GravityCmS2)
	{
		const float G = FMath::Max(GravityCmS2, 1.0f);
		return HeightCm > 0.0f ? FMath::Sqrt(2.0f * HeightCm / G) : 0.0f;
	}

	float FreeFallImpactSpeedCmS(float HeightCm, float GravityCmS2)
	{
		const float G = FMath::Max(GravityCmS2, 1.0f);
		return HeightCm > 0.0f ? FMath::Sqrt(2.0f * G * HeightCm) : 0.0f;
	}

	bool IsLedgeMantleReachable(float LedgeHeightCm, bool bAirborne, float GroundReachCm, float AirReachCm, float MinHeightCm)
	{
		const float Reach = bAirborne ? AirReachCm : GroundReachCm;
		return LedgeHeightCm >= MinHeightCm && LedgeHeightCm <= Reach;
	}

	float ComputeMantleDurationSeconds(float HeightCm)
	{
		const float Meters = FMath::Clamp(HeightCm, 0.0f, 300.0f) / 100.0f;
		return FMath::Clamp(Defaults::MantleBaseDurationSeconds + Defaults::MantleDurationPerMeter * Meters,
			Defaults::MantleMinDurationSeconds, Defaults::MantleMaxDurationSeconds);
	}

	float ComputeJumpCutVelocity(float CurrentVz, float CutScale)
	{
		if (CurrentVz <= 0.0f)
		{
			return CurrentVz;
		}
		return CurrentVz * FMath::Clamp(CutScale, 0.0f, 0.98f);
	}

	float RemainingCoyoteSeconds(float TimeSinceGrounded, bool bGrounded, float CoyoteWindowSeconds)
	{
		const float Window = FMath::Max(CoyoteWindowSeconds, 0.0f);
		if (bGrounded)
		{
			return Window;
		}
		return FMath::Clamp(Window - FMath::Max(TimeSinceGrounded, 0.0f), 0.0f, Window);
	}

	float RemainingJumpBufferSeconds(float TimeSincePressed, bool bFreshPress, float BufferWindowSeconds)
	{
		const float Window = FMath::Max(BufferWindowSeconds, 0.0f);
		if (bFreshPress)
		{
			return Window;
		}
		return FMath::Clamp(Window - FMath::Max(TimeSincePressed, 0.0f), 0.0f, Window);
	}

	FVector EvaluateMantleFeet(float Alpha, const FVector& StartFeet, const FVector& StageFeet, const FVector& EndFeet, float ArcHeightCm)
	{
		const float A = FMath::Clamp(Alpha, 0.0f, 1.0f);
		constexpr float RiseEnd = 0.58f;   // the pull-up finishes a little after the slide over the lip starts
		constexpr float MoveStart = 0.42f; // the forward slide starts while the pull-up is finishing (smooth arc)
		// Phase 1: ease-out rise (quick pull, gentle settle at the top height).
		const float RiseT = FMath::Clamp(A / RiseEnd, 0.0f, 1.0f);
		const float RiseInv = 1.0f - RiseT;
		const float RiseEase = 1.0f - RiseInv * RiseInv * RiseInv;
		// Phase 2: smoothstep forward slide (zero horizontal speed at both ends).
		const float MoveT = FMath::Clamp((A - MoveStart) / (1.0f - MoveStart), 0.0f, 1.0f);
		const float MoveEase = MoveT * MoveT * (3.0f - 2.0f * MoveT);
		// Vertical: start feet -> stage feet during the pull-up, then settle stage -> end feet plus a small hop over the lip.
		const float BaseZ = FMath::Lerp(StartFeet.Z, StageFeet.Z, RiseEase);
		const float Z = BaseZ + (EndFeet.Z - StageFeet.Z) * MoveEase + FMath::Sin(PI * MoveEase) * FMath::Max(ArcHeightCm, 0.0f);
		return FVector(
			FMath::Lerp(StartFeet.X, EndFeet.X, MoveEase),
			FMath::Lerp(StartFeet.Y, EndFeet.Y, MoveEase),
			Z);
	}

	float MantleHorizontalDistanceCm(const FVector& StartFeet, const FVector& EndFeet)
	{
		return static_cast<float>(FVector::Dist2D(StartFeet, EndFeet));
	}

	// ------------------------------------------------------------------ Stage 5.6: water leaps / water -> ledge mantle

	bool CanWaterLeap(bool bInWater, float HeadDepthBelowSurfaceCm, float FeetDepthBelowSurfaceCm, bool bUnderCeiling, double Now, double LastLeapTime,
		float MaxHeadDepthCm, float MaxFeetDepthCm, float CooldownSeconds)
	{
		if (!bInWater || bUnderCeiling)
		{
			return false;
		}
		// At / near the surface: either the head is above or at most MaxHeadDepthCm under water, or the feet are at most
		// MaxFeetDepthCm under water (feet at float equilibrium sit ~110 cm under the surface). Deep underwater: no leap.
		const bool bNearSurface = (HeadDepthBelowSurfaceCm <= MaxHeadDepthCm) || (FeetDepthBelowSurfaceCm <= MaxFeetDepthCm);
		if (!bNearSurface)
		{
			return false;
		}
		// Cooldown (a negative or future LastLeapTime from a world restart never blocks the leap).
		const double Since = Now - LastLeapTime;
		const float Window = FMath::Max(CooldownSeconds, 0.0f);
		return Since < 0.0 || Since >= static_cast<double>(Window);
	}

	FVector ComputeWaterLeapVelocity(const FVector& DirXY, float ForwardSpeedCmS, float UpSpeedCmS)
	{
		const FVector Dir = FVector(DirXY.X, DirXY.Y, 0.0).GetSafeNormal();
		const float Forward = FMath::Max(ForwardSpeedCmS, 0.0f);
		return FVector(Dir.X * Forward, Dir.Y * Forward, FMath::Max(UpSpeedCmS, 0.0f));
	}

	float WaterLeapApexHeightCm(float UpSpeedCmS, float GravityCmS2)
	{
		return JumpApexHeightCm(UpSpeedCmS, GravityCmS2);
	}

	bool WaterMantleReachOk(float LipAboveSurfaceCm, float FeetDepthBelowSurfaceCm, float MaxReachAboveSurfaceCm, float MinLipCm, float MaxFeetDepthCm)
	{
		if (FeetDepthBelowSurfaceCm > MaxFeetDepthCm)
		{
			return false; // deep underwater: no water-anchored mantle (Space only swims up / leaps when near the surface)
		}
		return LipAboveSurfaceCm >= MinLipCm && LipAboveSurfaceCm <= MaxReachAboveSurfaceCm;
	}

	float ComputeWaterMantleDurationSeconds(float HeightCm)
	{
		return FMath::Clamp(Water::MantleBaseDurationSeconds + Water::MantleDurationPerCm * FMath::Max(HeightCm, 0.0f),
			Water::MantleMinDurationSeconds, Water::MantleMaxDurationSeconds);
	}

	float ComputeWadingJumpVelocity(float JumpZVelocityCmS, float WadingDepthCm, float MinScaleDepthCm, float Scale)
	{
		if (WadingDepthCm < MinScaleDepthCm)
		{
			return JumpZVelocityCmS;
		}
		return JumpZVelocityCmS * FMath::Clamp(Scale, 0.3f, 1.0f);
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bCondition, const FString& Label)
		{
			if (bCondition)
			{
				OutPass.Add(Label);
			}
			else
			{
				OutFail.Add(Label);
			}
		};

		// ---- jump / gravity math (9.81 m/s^2, 430 cm/s take-off)
		const float Apex = JumpApexHeightCm(Defaults::JumpZVelocity);
		Check(FMath::IsNearlyEqual(Apex, 94.34f, 0.1f), FString::Printf(TEXT("Movement math: jump apex of %.0f cm/s at 9.81 m/s^2 = %.1f cm (~94 cm)"), Defaults::JumpZVelocity, Apex));
		Check(FMath::IsNearlyEqual(JumpApexHeightCm(430.0f, 1960.0f), Apex * 0.5f, 0.01f), TEXT("Movement math: doubling gravity halves the jump apex"));
		Check(FMath::IsNearlyZero(JumpApexHeightCm(0.0f)) && FMath::IsNearlyZero(JumpApexHeightCm(-200.0f)), TEXT("Movement math: non-positive jump velocity has zero apex"));

		const float Fall4m = FreeFallTimeSeconds(400.0f);
		const float Impact4m = FreeFallImpactSpeedCmS(400.0f);
		Check(FMath::IsNearlyEqual(Fall4m, 0.903508f, 0.002f), FString::Printf(TEXT("Movement math: 4 m free fall takes %.3f s (sqrt(2h/g))"), Fall4m));
		Check(FMath::IsNearlyEqual(Impact4m, 885.437f, 0.5f), FString::Printf(TEXT("Movement math: 4 m free fall impact speed %.0f cm/s"), Impact4m));
		Check(FMath::IsNearlyEqual(FreeFallTimeSeconds(100.0f), 0.451754f, 0.002f), TEXT("Movement math: 1 m free fall takes 0.452 s"));
		Check(FMath::IsNearlyEqual(FreeFallTimeSeconds(Apex), 2.0f * Defaults::JumpZVelocity / Defaults::GravityCmS2 * 0.5f, 0.002f), TEXT("Movement math: jump air time equals fall time from the apex"));
		Check(FMath::IsNearlyZero(FreeFallTimeSeconds(0.0f)) && FMath::IsNearlyZero(FreeFallImpactSpeedCmS(-5.0f)), TEXT("Movement math: zero height has zero fall time / impact speed"));

		// ---- variable jump height
		Check(FMath::IsNearlyEqual(ComputeJumpCutVelocity(400.0f, 0.5f), 200.0f, 0.01f), TEXT("Movement math: variable jump cut keeps 50% of a 400 cm/s rise"));
		Check(FMath::IsNearlyEqual(ComputeJumpCutVelocity(430.0f, Defaults::VariableJumpCutScale), 215.0f, 0.01f), TEXT("Movement math: default cut scale 0.5 -> 215 cm/s from the 430 cm/s take-off"));
		Check(FMath::IsNearlyEqual(ComputeJumpCutVelocity(-300.0f, 0.5f), -300.0f, 0.01f) && FMath::IsNearlyEqual(ComputeJumpCutVelocity(0.0f, 0.5f), 0.0f, 0.01f),
			TEXT("Movement math: jump cut never touches a downward / zero velocity"));
		Check(ComputeJumpCutVelocity(430.0f, 1.5f) <= 430.0f * 0.98f && ComputeJumpCutVelocity(430.0f, -1.0f) == 0.0f, TEXT("Movement math: jump cut scale is clamped to 0..0.98"));

		// ---- coyote time / jump buffer windows
		Check(FMath::IsNearlyEqual(RemainingCoyoteSeconds(0.0f, true), 0.14f, 0.001f) && FMath::IsNearlyEqual(RemainingCoyoteSeconds(0.05f, false), 0.09f, 0.001f)
			&& FMath::IsNearlyZero(RemainingCoyoteSeconds(0.2f, false)) && FMath::IsNearlyZero(RemainingCoyoteSeconds(0.5f, false, 0.0f)),
			TEXT("Movement math: coyote window 0.14 s (full on ground, 0.09 s left after 0.05 s airborne, 0 once expired)"));
		Check(FMath::IsNearlyEqual(RemainingJumpBufferSeconds(0.0f, true), 0.14f, 0.001f) && FMath::IsNearlyEqual(RemainingJumpBufferSeconds(0.07f, false), 0.07f, 0.001f)
			&& FMath::IsNearlyZero(RemainingJumpBufferSeconds(0.15f, false)) && FMath::IsNearlyZero(RemainingJumpBufferSeconds(0.05f, true, 0.0f)),
			TEXT("Movement math: jump buffer 0.14 s (fresh press resets, 0.07 s left after 0.07 s, 0 once expired)"));
		Check(RemainingCoyoteSeconds(999.0f, true) == 0.14f, TEXT("Movement math: touching the ground always refreshes the coyote window"));

		// ---- mantle reach table
		Check(IsLedgeMantleReachable(100.0f, false) && IsLedgeMantleReachable(125.0f, false) && !IsLedgeMantleReachable(125.5f, false),
			TEXT("Movement math: grounded mantle reach covers a 1 m block .. 125 cm, not 125.5 cm"));
		Check(!IsLedgeMantleReachable(57.0f, false) && IsLedgeMantleReachable(58.0f, false), TEXT("Movement math: mantle minimum height 58 cm (lower ledges are steps)"));
		Check(IsLedgeMantleReachable(118.0f, true) && !IsLedgeMantleReachable(119.0f, true), TEXT("Movement math: airborne mantle reach is 118 cm above the current feet"));
		Check(!IsLedgeMantleReachable(150.0f, false) && IsLedgeMantleReachable(150.0f, true) == false && IsLedgeMantleReachable(106.0f, true),
			TEXT("Movement math: a 200 cm stack needs the jump (106 cm above the jump apex, never reachable from the ground)"));

		// ---- mantle duration
		const float Dur58 = ComputeMantleDurationSeconds(58.0f);
		const float Dur100 = ComputeMantleDurationSeconds(100.0f);
		const float Dur125 = ComputeMantleDurationSeconds(125.0f);
		Check(Dur58 >= 0.30f && Dur100 >= 0.38f && Dur100 <= 0.42f && Dur125 <= 0.44f && Dur125 > Dur100 && Dur58 < Dur100,
			FString::Printf(TEXT("Movement math: mantle durations 58 cm %.3f s, 100 cm %.3f s, 125 cm %.3f s (all within 0.30..0.44 s)"), Dur58, Dur100, Dur125));
		Check(FMath::IsNearlyEqual(ComputeMantleDurationSeconds(-50.0f), Defaults::MantleMinDurationSeconds, 0.001f)
			&& FMath::IsNearlyEqual(ComputeMantleDurationSeconds(999.0f), Defaults::MantleMaxDurationSeconds, 0.001f),
			TEXT("Movement math: mantle duration clamps to 0.30 s / 0.44 s"));

		// ---- mantle trajectory
		const FVector Start(0.0f, 0.0f, 0.0f);
		const FVector Stage(0.0f, 0.0f, 103.0f);     // top surface 100 cm + 3 cm clearance, directly above the start
		const FVector End(80.0f, 0.0f, 100.6f);      // forward onto the ledge top (0.6 cm above the surface)
		const float Arc = Defaults::MantleArcHeightCm;
		const FVector P0 = EvaluateMantleFeet(0.0f, Start, Stage, End, Arc);
		const FVector P1 = EvaluateMantleFeet(1.0f, Start, Stage, End, Arc);
		Check(P0.Equals(Start, 0.001f) && P1.Equals(End, 0.001f), TEXT("Movement math: mantle path starts exactly at the start feet and ends exactly on the ledge top"));
		const FVector PEarly = EvaluateMantleFeet(0.30f, Start, Stage, End, Arc);
		Check(FMath::IsNearlyEqual(PEarly.X, 0.0f, 0.001f) && FMath::IsNearlyEqual(PEarly.Y, 0.0f, 0.001f) && PEarly.Z > 60.0f,
			TEXT("Movement math: mantle rises straight up along the wall first (no forward motion before 42% of the path)"));
		const FVector PStage = EvaluateMantleFeet(0.58f, Start, Stage, End, Arc);
		Check(PStage.Z >= Stage.Z - 0.01f && PStage.Z <= Stage.Z + Arc + 0.01f && PStage.X >= 0.0f && PStage.X < 35.0f,
			TEXT("Movement math: at 58% of the mantle the feet are at the top clearance (+ small arc) with only a small forward shift"));
		bool bMonotonicRise = true;
		float PrevZ = -1.0f;
		for (int32 i = 0; i <= 58; ++i)
		{
			const float Z = static_cast<float>(EvaluateMantleFeet(i / 100.0f, Start, Stage, End, Arc).Z);
			if (Z + 0.001f < PrevZ)
			{
				bMonotonicRise = false;
			}
			PrevZ = Z;
		}
		Check(bMonotonicRise, TEXT("Movement math: mantle feet height never decreases during the pull-up (0..58%)"));
		bool bMonotonicX = true;
		PrevZ = -1.0f;
		float PrevX = -1.0f;
		for (int32 i = 0; i <= 100; ++i)
		{
			const FVector P = EvaluateMantleFeet(i / 100.0f, Start, Stage, End, Arc);
			if (P.X + 0.001f < PrevX)
			{
				bMonotonicX = false;
			}
			PrevX = static_cast<float>(P.X);
		}
		Check(bMonotonicX, TEXT("Movement math: mantle forward travel is monotonic (no sliding back)"));
		const FVector PMid = EvaluateMantleFeet(0.71f, Start, Stage, End, Arc);
		Check(FMath::IsNearlyEqual(PMid.X, 40.0f, 0.01f), FString::Printf(TEXT("Movement math: smoothstep gives 40 cm horizontal at the middle of the slide (%.2f)"), PMid.X));
		float PeakZ = -1.0e9f;
		float MinSlideZ = 1.0e9f;
		for (int32 i = 60; i <= 100; ++i)
		{
			const float Z = static_cast<float>(EvaluateMantleFeet(i / 100.0f, Start, Stage, End, Arc).Z);
			PeakZ = FMath::Max(PeakZ, Z);
			MinSlideZ = FMath::Min(MinSlideZ, Z);
		}
		Check(PeakZ <= Stage.Z + Arc + 0.01f && PeakZ >= End.Z + Arc * 0.5f && MinSlideZ >= End.Z - 0.01f,
			FString::Printf(TEXT("Movement math: slide arc peaks %.1f cm (<= stage %.1f + arc %.1f) and never dips below the ledge top"), PeakZ, Stage.Z, Arc));
		Check(FMath::IsNearlyEqual(MantleHorizontalDistanceCm(Start, End), 80.0f, 0.001f)
			&& FMath::IsNearlyEqual(MantleHorizontalDistanceCm(FVector(5.0f, 5.0f, 0.0f), FVector(5.0f, 5.0f, 300.0f)), 0.0f, 0.001f),
			TEXT("Movement math: mantle horizontal travel ignores Z (80 cm forward, 0 cm straight up)"));
		// Different approach direction (rotated / arbitrary yaw): the same path evaluated along a 37 degree direction stays on the ray.
		const FVector Dir(0.8f, 0.6f, 0.0f);
		const FVector EndRot = Start + Dir * 80.0f + FVector(0.0f, 0.0f, 100.6f);
		const FVector PRot = EvaluateMantleFeet(0.5f, Start, Stage, EndRot, Arc);
		Check(FVector::CrossProduct(FVector(PRot.X, PRot.Y, 0.0f), Dir).Size() < 0.01f && PRot.X > 0.0f,
			TEXT("Movement math: mantle path follows an arbitrary approach direction (no axis-aligned assumption)"));

		// ---- Stage 5.6: water leaps / water -> ledge mantle
		// Floating at the surface: head 70 cm above the surface (-70), feet 110 cm below it -> leap allowed.
		Check(CanWaterLeap(true, -70.0f, 110.0f, false, 10.0, -1000.0), TEXT("Water math: surface float (head -70 cm, feet +110 cm) can leap"));
		Check(CanWaterLeap(true, 30.0f, 210.0f, false, 10.0, -1000.0), TEXT("Water math: head 30 cm under the surface (just submerged) can still leap"));
		Check(!CanWaterLeap(true, 90.0f, 270.0f, false, 10.0, -1000.0) && !CanWaterLeap(true, 150.0f, 330.0f, false, 10.0, -1000.0),
			TEXT("Water math: deep underwater (head 90 / 150 cm under, feet 270 / 330 cm) cannot leap - Space only swims up"));
		Check(!CanWaterLeap(true, -70.0f, 110.0f, true, 10.0, -1000.0) && !CanWaterLeap(false, -70.0f, 110.0f, false, 10.0, -1000.0),
			TEXT("Water math: no leap under a ceiling (headroom trace blocked) and no leap outside water"));
		Check(!CanWaterLeap(true, -70.0f, 110.0f, false, 10.30, 10.0) && !CanWaterLeap(true, -70.0f, 110.0f, false, 10.44, 10.0)
			&& CanWaterLeap(true, -70.0f, 110.0f, false, 10.45, 10.0) && CanWaterLeap(true, -70.0f, 110.0f, false, 1.0, 10.0),
			TEXT("Water math: leap cooldown 0.45 s (blocked at 0.30 / 0.44 s, allowed at 0.45 s; world-time reset never blocks)"));

		const float LeapApex = WaterLeapApexHeightCm();
		Check(LeapApex >= 100.0f && LeapApex <= 120.0f && FMath::IsNearlyEqual(LeapApex, 470.0f * 470.0f / (2.0f * 980.0f), 0.1f),
			FString::Printf(TEXT("Water math: leap impulse %.0f cm/s -> apex %.1f cm above the take-off point (~1.1 m)"), Water::LeapVelocityCmS, LeapApex));
		const FVector LeapVel = ComputeWaterLeapVelocity(FVector(3.0f, 4.0f, 0.0f));
		Check(FMath::IsNearlyEqual(static_cast<float>(LeapVel.Z), Water::LeapVelocityCmS, 0.01f) && FMath::IsNearlyEqual(static_cast<float>(LeapVel.Size2D()), Water::LeapForwardBoostCmS, 0.01f)
			&& FMath::IsNearlyEqual(static_cast<float>(LeapVel.X), 0.6f * Water::LeapForwardBoostCmS, 0.01f) && FMath::IsNearlyEqual(static_cast<float>(LeapVel.Y), 0.8f * Water::LeapForwardBoostCmS, 0.01f),
			FString::Printf(TEXT("Water math: leap velocity = %.0f cm/s up + %.0f cm/s along the normalised facing/input direction"), Water::LeapVelocityCmS, Water::LeapForwardBoostCmS));
		const FVector LeapStill = ComputeWaterLeapVelocity(FVector::ZeroVector);
		Check(FMath::IsNearlyZero(static_cast<float>(LeapStill.Size2D())) && FMath::IsNearlyEqual(static_cast<float>(LeapStill.Z), Water::LeapVelocityCmS, 0.01f),
			TEXT("Water math: leap with no input/facing is purely vertical (0 horizontal, no direction -> no boost)"));
		Check(Water::LeapForwardBoostCmS <= 120.0f && LeapApex > JumpApexHeightCm(Defaults::JumpZVelocity),
			TEXT("Water math: leap boost stays small (<= 120 cm/s) and the leap apex exceeds the normal 430 cm/s jump apex"));

		// Water -> ledge mantle reach, measured from the WATER SURFACE (feet ~110 cm under at float equilibrium).
		Check(WaterMantleReachOk(100.0f, 110.0f), TEXT("Water math: a 1 m block lip (100 cm above the surface) is a valid water-mantle target for a floating swimmer"));
		Check(WaterMantleReachOk(35.0f, 110.0f) && WaterMantleReachOk(122.0f, 110.0f) && !WaterMantleReachOk(34.0f, 110.0f) && !WaterMantleReachOk(123.0f, 110.0f),
			TEXT("Water math: water-mantle lip range is 35 .. 122 cm above the surface (34 / 123 cm rejected; lower banks are walked out of)"));
		Check(!WaterMantleReachOk(100.0f, 170.0f) && WaterMantleReachOk(100.0f, 135.0f) && !WaterMantleReachOk(300.0f, 110.0f) && !WaterMantleReachOk(100.0f, 190.0f) && WaterMantleReachOk(100.0f, 60.0f),
			TEXT("Water math: no water mantle from deep underwater (feet 170 cm under) / for a 3 m wall (300 cm lip); chest-deep wading (feet 60 cm under) qualifies"));
		const float WaterDur210 = ComputeWaterMantleDurationSeconds(210.0f);
		const float LandDur100 = ComputeMantleDurationSeconds(100.0f);
		Check(WaterDur210 >= 0.46f && WaterDur210 <= 0.66f && WaterDur210 > LandDur100 && WaterDur210 < 0.66f
			&& FMath::IsNearlyEqual(ComputeWaterMantleDurationSeconds(0.0f), Water::MantleMinDurationSeconds, 0.001f)
			&& FMath::IsNearlyEqual(ComputeWaterMantleDurationSeconds(9999.0f), Water::MantleMaxDurationSeconds, 0.001f),
			FString::Printf(TEXT("Water math: water pull-up duration for 110 cm feet depth + 100 cm lip = %.3f s (slower than the 0.40 s land mantle 100 cm, clamped 0.46..0.66 s)"), WaterDur210));

		// Wading jump: slightly reduced take-off while the feet are under water; still reaches a 1 m lip through the air mantle.
		const float WadingJumpV = ComputeWadingJumpVelocity(Defaults::JumpZVelocity, 60.0f);
		const float WadingApex = JumpApexHeightCm(WadingJumpV);
		Check(FMath::IsNearlyEqual(WadingJumpV, 387.0f, 0.01f) && FMath::IsNearlyEqual(WadingApex, 76.4f, 0.2f) && WadingApex >= 60.0f && WadingApex <= 90.0f,
			FString::Printf(TEXT("Water math: wading jump (60 cm deep) = 430 x 0.90 = %.0f cm/s -> apex %.1f cm"), WadingJumpV, WadingApex));
		Check(FMath::IsNearlyEqual(ComputeWadingJumpVelocity(Defaults::JumpZVelocity, 5.0f), Defaults::JumpZVelocity, 0.01f)
			&& IsLedgeMantleReachable(100.0f, true) && WaterMantleReachOk(100.0f, 60.0f),
			TEXT("Water math: dry feet keep the full 430 cm/s jump; a 1 m lip is reachable from wading by jump + air mantle (100 <= 118) and by the water-anchored mantle"));
	}
}

// ============================================================================ UExoCharacterMovementComponent

UExoCharacterMovementComponent::UExoCharacterMovementComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Stage 5.5 real-feel defaults (the character constructor also applies these so Blueprint / older data stays consistent).
	JumpCoyoteSeconds = ExoMovement::Defaults::CoyoteTimeSeconds;
	JumpBufferSeconds = ExoMovement::Defaults::JumpBufferSeconds;
	JumpCutScale = ExoMovement::Defaults::VariableJumpCutScale;
}

void UExoCharacterMovementComponent::RequestJump()
{
	bJumpHeld = true;
	// A zero buffer window still lets a fresh press fire on the next movement update (QA "legacy" tuning uses 0).
	JumpBufferRemaining = FMath::Max(JumpBufferSeconds, 0.04f);
	if (const UWorld* World = GetWorld())
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoMove: jumppress t=%.3f grounded=%d falling=%d coyote=%.3f mode=%d"),
			World->GetTimeSeconds(), IsMovingOnGround() ? 1 : 0, IsFalling() ? 1 : 0, CoyoteRemaining, static_cast<int32>(MovementMode));
	}
}

void UExoCharacterMovementComponent::ReleaseJump()
{
	bJumpHeld = false;
	TryCutJump();
}

void UExoCharacterMovementComponent::ResetJumpAssist()
{
	CoyoteRemaining = 0.0f;
	JumpBufferRemaining = 0.0f;
	bJumpHeld = false;
	bJumpCutAvailable = false;
	PendingJumpKind.Reset();
	PendingJumpAge = 0.0f;
	AirTimeSeconds = 0.0f;
	FallSpeedPeakCmS = 0.0f;
}

void UExoCharacterMovementComponent::TryCutJump()
{
	if (!bJumpCutAvailable)
	{
		return;
	}
	bJumpCutAvailable = false;
	if (!IsFalling() || Velocity.Z <= 0.0f)
	{
		return;
	}
	const float Before = static_cast<float>(Velocity.Z);
	const float After = ExoMovement::ComputeJumpCutVelocity(Before, JumpCutScale);
	Velocity.Z = After;
	if (const UWorld* World = GetWorld())
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoMove: jumpcut t=%.3f scale=%.2f vz %.0f -> %.0f cm/s"), World->GetTimeSeconds(), JumpCutScale, Before, After);
	}
}

bool UExoCharacterMovementComponent::DoJump(bool bReplayingMoves)
{
	return DoJump(bReplayingMoves, 0.0f);
}

bool UExoCharacterMovementComponent::DoJump(bool bReplayingMoves, float DeltaTime)
{
	const float PreVz = static_cast<float>(Velocity.Z);
	const bool bDidJump = Super::DoJump(bReplayingMoves, DeltaTime);
	if (bDidJump)
	{
		AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(CharacterOwner);
		LastJumpKind = PendingJumpKind.IsEmpty() ? TEXT("direct") : PendingJumpKind;
		const float JumpAge = PendingJumpAge;
		LastJumpBufferAgeSeconds = (LastJumpKind == TEXT("buffer")) ? JumpAge : 0.0f;
		LastCoyoteAgeSeconds = (LastJumpKind == TEXT("coyote")) ? JumpAge : 0.0f;
		PendingJumpKind.Reset();
		PendingJumpAge = 0.0f;
		// A jump consumes the coyote window (no double jump) and arms the variable-height cut for this rise.
		CoyoteRemaining = 0.0f;
		JumpBufferRemaining = 0.0f;
		bJumpCutAvailable = true;
		// Stage 5.6: shallow-wading jump is slightly weaker (water drag on the legs) - the 1 m lip is still cleared by the
		// air mantle (apex ~76 cm, lip 100 cm <= 118 cm air reach and <= 125 cm grounded reach).
		if (Char && Char->GetWaterState() == EExoPlayerWaterState::Wading && Char->GetWaterSubmersionCm() > 0.0f)
		{
			const float FullVz = static_cast<float>(Velocity.Z);
			const float WadingVz = ExoMovement::ComputeWadingJumpVelocity(FullVz, Char->GetWaterSubmersionCm(), 10.0f, WadingJumpScale);
			Velocity.Z = WadingVz;
		}
		if (const UWorld* World = GetWorld())
		{
			const float HH = Char && Char->GetCapsuleComponent() ? Char->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 90.0f;
			const float FeetZ = Char ? static_cast<float>(Char->GetActorLocation().Z) - HH : 0.0f;
			UE_LOG(LogExoWorld, Log, TEXT("ExoMove: jump t=%.3f kind=%s age=%.3f vz %.0f -> %.0f cm/s mode=%d feetZ=%.1f"),
				World->GetTimeSeconds(), *LastJumpKind, JumpAge, PreVz, static_cast<float>(Velocity.Z), static_cast<int32>(MovementMode), FeetZ);
		}
	}
	return bDidJump;
}

void UExoCharacterMovementComponent::UpdateJumpAssist(float DeltaTime)
{
	const float Step = FMath::Clamp(DeltaTime, 0.0f, 0.1f);
	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(CharacterOwner);
	const bool bGrounded = IsMovingOnGround();

	// Air time / peak downward speed of the current fall (read by AExoPlayerCharacter::Landed for the camera dip).
	if (IsFalling())
	{
		AirTimeSeconds += Step;
		FallSpeedPeakCmS = FMath::Max(FallSpeedPeakCmS, -static_cast<float>(Velocity.Z));
	}

	// Only the locally controlled pawn with live input runs the assist (same gates as the input handlers).
	const bool bActive = Char && Char->CanProcessInput() && !Char->IsMovementFrozen() && !Char->IsMantling() && !Char->IsSwimming()
		&& MovementMode != MOVE_None;
	if (!bActive)
	{
		CoyoteRemaining = 0.0f;
		JumpBufferRemaining = 0.0f;
		bJumpCutAvailable = false;
		bJumpHeld = false;
		PendingJumpKind.Reset();
		bWasGrounded = bGrounded;
		return;
	}

	// Coyote window: refreshed on the ground, counted down while airborne.
	CoyoteRemaining = bGrounded ? JumpCoyoteSeconds : FMath::Max(0.0f, CoyoteRemaining - Step);
	if (JumpBufferRemaining > 0.0f)
	{
		JumpBufferRemaining = FMath::Max(0.0f, JumpBufferRemaining - Step);
	}

	// Variable jump height: the key was already released while still rising from the player's jump -> cut once.
	if (bJumpCutAvailable && !bJumpHeld)
	{
		if (IsFalling() && Velocity.Z > 0.0f)
		{
			TryCutJump();
		}
		else if (Velocity.Z <= 0.0f)
		{
			bJumpCutAvailable = false;
		}
	}
	if (bJumpCutAvailable && Velocity.Z <= 0.0f)
	{
		bJumpCutAvailable = false; // passed the apex: releasing Space no longer changes anything
	}

	// Fire a buffered / coyote jump when the pawn is (or just was) on the ground.
	const bool bBuffered = JumpBufferRemaining > 0.0f;
	const bool bCoyote = !bGrounded && IsFalling() && CoyoteRemaining > 0.0f;
	if (bBuffered && (bGrounded || bCoyote) && !Char->bIsCrouched && IsJumpAllowed())
	{
		const bool bStalePress = JumpBufferRemaining < JumpBufferSeconds - 0.03f;
		PendingJumpKind = bGrounded ? (bStalePress ? TEXT("buffer") : TEXT("ground")) : TEXT("coyote");
		PendingJumpAge = bGrounded ? FMath::Max(0.0f, JumpBufferSeconds - JumpBufferRemaining) : FMath::Max(0.0f, JumpCoyoteSeconds - CoyoteRemaining);
		JumpBufferRemaining = 0.0f;
		// Regular ACharacter jump entry point: bPressedJump is consumed by CheckJumpInput -> DoJump inside Super::TickComponent below.
		Char->Jump();
	}
	bWasGrounded = bGrounded;
}

void UExoCharacterMovementComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	// The assist runs before the movement update so a jump requested this frame executes in the same frame.
	UpdateJumpAssist(DeltaTime);

	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	// Post-movement: landing capture (for the camera dip / QA) and cut-state cleanup.
	const bool bGroundedNow = IsMovingOnGround();
	if (bGroundedNow && !bWasGrounded)
	{
		if (AirTimeSeconds > 0.02f)
		{
			LastLandingSpeedCmS = FallSpeedPeakCmS;
			LastAirTimeSeconds = AirTimeSeconds;
		}
	}
	if (bGroundedNow)
	{
		AirTimeSeconds = 0.0f;
		FallSpeedPeakCmS = 0.0f;
		if (bJumpCutAvailable)
		{
			bJumpCutAvailable = false;
		}
	}
	bWasGrounded = bGroundedNow;

	LogTrace();
}

void UExoCharacterMovementComponent::LogTrace() const
{
	if (!bTraceEnabled || !CharacterOwner || !GetWorld())
	{
		return;
	}
	const float HH = CharacterOwner->GetCapsuleComponent() ? CharacterOwner->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 90.0f;
	const FVector Loc = CharacterOwner->GetActorLocation();
	const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(CharacterOwner);
	UE_LOG(LogExoWorld, Log, TEXT("ExoMove: T t=%.3f dt=%.4f mode=%d feetZ=%.1f Vz=%.0f Vxy=%.0f gnd=%d coy=%.3f buf=%.3f cut=%d mantle=%d water=%d crouch=%d"),
		GetWorld()->GetTimeSeconds(), GetWorld()->GetDeltaSeconds(), static_cast<int32>(MovementMode), static_cast<float>(Loc.Z) - HH,
		static_cast<float>(Velocity.Z), static_cast<float>(Velocity.Size2D()), IsMovingOnGround() ? 1 : 0, CoyoteRemaining, JumpBufferRemaining,
		bJumpCutAvailable ? 1 : 0, (Char && Char->IsMantling()) ? 1 : 0, Char ? static_cast<int32>(Char->GetWaterState()) : 0,
		(Char && Char->bIsCrouched) ? 1 : 0);
}
