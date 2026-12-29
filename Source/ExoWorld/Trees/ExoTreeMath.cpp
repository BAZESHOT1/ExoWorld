#include "Trees/ExoTreeTypes.h"

namespace ExoTreeMath
{
	namespace
	{
		FORCEINLINE FVector AlderFallDirFromYaw(float YawDeg)
		{
			const float R = FMath::DegreesToRadians(YawDeg);
			return FVector(FMath::Cos(R), FMath::Sin(R), 0.0);
		}

		/** Horizontal unit axis Z x FallDir: positive rotation about it tips local +Z towards FallDir. */
		FORCEINLINE FVector AlderHingeAxis(float YawDeg)
		{
			const FVector D = AlderFallDirFromYaw(YawDeg);
			return FVector(-D.Y, D.X, 0.0).GetSafeNormal();
		}

		FORCEINLINE float AlderHingePivotZ(float TrunkRadiusCm)
		{
			return FMath::Max(0.75f * FMath::Clamp(TrunkRadiusCm, 2.0f, 140.0f), 3.0f);
		}

		/** Smoothstep 0..1. */
		FORCEINLINE float AlderSmooth01(float T)
		{
			T = FMath::Clamp(T, 0.0f, 1.0f);
			return T * T * (3.0f - 2.0f * T);
		}
	}

	bool RayVsTrunk(const FVector& Origin, const FVector& Dir, const FVector& BasePos, float Radius, float LowZRel, float HighZRel, float MaxDist, FTrunkHit& OutHit)
	{
		const double OZ = Origin.Z - BasePos.Z;
		const double LowZ = static_cast<double>(LowZRel);
		const double HighZ = static_cast<double>(FMath::Max(HighZRel, LowZRel + 1.0f));
		const double OX = Origin.X - BasePos.X;
		const double OY = Origin.Y - BasePos.Y;
		const double DX = Dir.X;
		const double DY = Dir.Y;
		const double DZ = Dir.Z;
		const double R = FMath::Max(4.0, static_cast<double>(Radius));
		const double A = DX * DX + DY * DY;
		const double MaxD = FMath::Max(1.0, static_cast<double>(MaxDist));

		if (A < 1e-9)
		{
			// Nearly vertical ray: test whether its XY column is inside the trunk.
			if (OX * OX + OY * OY > R * R || FMath::Abs(DZ) < 1e-6)
			{
				return false;
			}
			const double THigh = (HighZ - OZ) / DZ;
			const double TLow = (LowZ - OZ) / DZ;
			const double TMin = FMath::Min(TLow, THigh);
			const double TMax = FMath::Max(TLow, THigh);
			const double T = FMath::Max(0.0, TMin);
			if (TMax < T || T > MaxD)
			{
				return false;
			}
			OutHit.T = static_cast<float>(T);
			OutHit.Point = Origin + Dir * OutHit.T;
			OutHit.Normal = FVector(OX, OY, 0.0).GetSafeNormal();
			if (OutHit.Normal.IsNearlyZero())
			{
				OutHit.Normal = FVector::UpVector;
			}
			return true;
		}

		const double B = 2.0 * (OX * DX + OY * DY);
		const double C = OX * OX + OY * OY - R * R;
		const double Disc = B * B - 4.0 * A * C;
		if (Disc < 0.0)
		{
			return false;
		}
		const double SqrtD = FMath::Sqrt(Disc);
		const double T0 = (-B - SqrtD) / (2.0 * A);
		const double T1 = (-B + SqrtD) / (2.0 * A);
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			double T = Pass == 0 ? T0 : T1;
			if (T < 0.0)
			{
				// Origin inside the infinite cylinder: use the exit root once.
				if (Pass == 0 && C < 0.0)
				{
					T = T1;
				}
				else
				{
					continue;
				}
			}
			if (T > MaxD)
			{
				continue;
			}
			const double Z = OZ + T * DZ;
			if (Z >= LowZ && Z <= HighZ)
			{
				OutHit.T = static_cast<float>(T);
				OutHit.Point = Origin + Dir * OutHit.T;
				OutHit.Normal = FVector(OutHit.Point.X - BasePos.X, OutHit.Point.Y - BasePos.Y, 0.0).GetSafeNormal();
				if (OutHit.Normal.IsNearlyZero())
				{
					OutHit.Normal = FVector::UpVector;
				}
				return true;
			}
		}
		return false;
	}

	bool AimAssistTrunk(const FVector& Origin, const FVector& Dir, const FVector& BasePos, float Radius, float MinZRel, float MaxZRel, float MaxDist, float AimAssistRadius, float& OutT, FTrunkHit& OutHit)
	{
		const float R = FMath::Max(4.0f, Radius);
		const float Reach = FMath::Max(AimAssistRadius, R);
		const FVector D = Dir.GetSafeNormal();
		if (D.IsNearlyZero() || MaxDist <= 0.0f)
		{
			return false;
		}
		const FVector O = Origin - BasePos; // relative to the trunk base

		// Closest approach of the ray to the vertical trunk axis in XY.
		const double Dxy2 = static_cast<double>(D.X) * D.X + static_cast<double>(D.Y) * D.Y;
		if (Dxy2 < 1e-6)
		{
			// Looking almost straight up/down: only assist when the origin column is already near the trunk axis.
			const double HLen = FMath::Sqrt(static_cast<double>(O.X) * O.X + static_cast<double>(O.Y) * O.Y);
			if (HLen > Reach || FMath::Abs(D.Z) < 1e-4)
			{
				return false;
			}
			FVector OutXy(O.X, O.Y, 0.0);
			if (!OutXy.Normalize())
			{
				OutXy = FVector::ForwardVector;
			}
			// Choose the ray parameter at which the ray height is inside the trunk band (prefer closest to the band centre).
			const float BandMid = 0.5f * (MinZRel + MaxZRel);
			float T = (BandMid - static_cast<float>(O.Z)) / D.Z;
			if (T < 0.0f || T > MaxDist)
			{
				T = FMath::Clamp((FMath::Clamp(static_cast<float>(O.Z), MinZRel, MaxZRel) - static_cast<float>(O.Z)) / D.Z, 0.0f, MaxDist);
			}
			const float HitZ = FMath::Clamp(static_cast<float>(O.Z) + T * D.Z, MinZRel, MaxZRel);
			OutT = T;
			OutHit.Point = BasePos + OutXy * R + FVector(0.0, 0.0, HitZ);
			OutHit.Normal = OutXy;
			return true;
		}

		const double TStar = -(static_cast<double>(O.X) * D.X + static_cast<double>(O.Y) * D.Y) / Dxy2;
		const FVector Closest = O + D * TStar; // relative to base
		const double HDist = FMath::Sqrt(static_cast<double>(Closest.X) * Closest.X + static_cast<double>(Closest.Y) * Closest.Y);
		if (HDist > static_cast<double>(Reach))
		{
			return false;
		}
		// The ray enters the assist radius around the trunk at TStar - sqrt(Reach^2 - HDist^2); the aim
		// assist may look slightly past the trunk axis (through it) as long as the assist corridor
		// is reached within MaxDist.
		const double TEnter = TStar - FMath::Sqrt(FMath::Max(0.0, static_cast<double>(Reach) * Reach - HDist * HDist));
		if (TStar < 0.0 || TEnter > static_cast<double>(MaxDist))
		{
			return false;
		}
		const float RelZ = static_cast<float>(Closest.Z);
		// Allow a little vertical slack so aiming slightly above/below the usable trunk still snaps.
		if (RelZ < MinZRel - 60.0f || RelZ > MaxZRel + 60.0f)
		{
			return false;
		}
		// The chop lands on the trunk surface facing the shooter (ray origin), not on the side the
		// ray happens to pass: OutXy points from the trunk axis towards the ray origin in XY.
		FVector OutXy(O.X, O.Y, 0.0);
		if (!OutXy.Normalize())
		{
			OutXy = FVector(-D.X, -D.Y, 0.0).GetSafeNormal();
			if (OutXy.IsNearlyZero())
			{
				OutXy = FVector::ForwardVector;
			}
		}
		const float HitZ = FMath::Clamp(RelZ, MinZRel, MaxZRel);
		OutT = static_cast<float>(FMath::Min(TStar, static_cast<double>(MaxDist)));
		OutHit.Point = BasePos + OutXy * R + FVector(0.0, 0.0, HitZ);
		OutHit.Normal = OutXy;
		return true;
	}

	void ComputeRestPose(const FVector& BasePos, float FallYawDegrees, float HeightCm, float TrunkRadiusCm, TFunctionRef<float(float AlongCm)> GroundAt, FVector& OutLoc, FRotator& OutRot)
	{
		const FVector Up = FVector::UpVector;
		const FVector Dir = AlderFallDirFromYaw(FallYawDegrees);
		const FVector Axis = AlderHingeAxis(FallYawDegrees);
		const float H = FMath::Max(HeightCm, 40.0f);
		const float R = FMath::Clamp(TrunkRadiusCm, 2.0f, 140.0f);
		const float PivotZ = AlderHingePivotZ(R);
		const float BedOffset = 0.35f * R; // trunk axis rests ~0.35 R above the local ground (partly bedded)

		// cos(theta) must be at least the value required by every sampled ground contact.
		float MaxCos = -0.24f;
		static const float Fracs[] = { 0.16f, 0.30f, 0.45f, 0.60f, 0.75f, 0.88f, 1.0f };
		for (float F : Fracs)
		{
			const float S = PivotZ + F * H;       // distance along the trunk from the mesh base
			const float Along = F * H;            // horizontal offset of that point from the base at rest
			const float GroundZ = GroundAt(Along);
			const float Denom = FMath::Max(S - PivotZ, 1.0f);
			// World Z of the trunk axis at S: BaseZ - Sink + PivotZ + (S - PivotZ) * cos(theta)
			const float Need = (GroundZ + BedOffset - (BasePos.Z - RestSinkCm + PivotZ)) / Denom;
			MaxCos = FMath::Max(MaxCos, Need);
		}
		MaxCos = FMath::Clamp(MaxCos, -0.24f, 0.36f);
		const float ThetaRad = FMath::Acos(MaxCos);
		const FQuat Q(Axis, ThetaRad);
		const FVector RotAxis = Q.RotateVector(Up);
		OutLoc = BasePos + Up * (PivotZ - RestSinkCm) - RotAxis * PivotZ;
		OutRot = Q.Rotator();
		(void)Dir;
	}

	void ComputeFallPose(const FVector& BasePos, float FallYawDegrees, float TrunkRadiusCm, float ThetaRestDeg, float U, float EaseExp, FVector& OutLoc, FRotator& OutRot)
	{
		const FVector Up = FVector::UpVector;
		const FVector Axis = AlderHingeAxis(FallYawDegrees);
		const float R = FMath::Clamp(TrunkRadiusCm, 2.0f, 140.0f);
		const float PivotZ = AlderHingePivotZ(R);
		const float Clamped = FMath::Clamp(U, 0.0f, 1.0f);
		const float Eased = FMath::Pow(Clamped, FMath::Max(EaseExp, 1.0f));
		const float ThetaRad = FMath::DegreesToRadians(ThetaRestDeg) * Eased;
		const FQuat Q(Axis, ThetaRad);
		const FVector RotAxis = Q.RotateVector(Up);
		// Sink eases in over the last 30 % of the fall so U == 1 matches ComputeRestPose exactly.
		const float Sink = RestSinkCm * AlderSmooth01((Clamped - 0.70f) / 0.30f);
		OutLoc = BasePos + Up * (PivotZ - Sink) - RotAxis * PivotZ;
		OutRot = Q.Rotator();
	}

	float ThetaFromRestRotation(const FRotator& RestRot)
	{
		const FVector Axis = RestRot.RotateVector(FVector::UpVector);
		return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Axis.Z, -1.0, 1.0)));
	}

	float FallDurationSeconds(float HeightCm)
	{
		// Accelerating hinge fall: T = sqrt(2 H / g_eff), g_eff = 520 cm/s^2, clamped to a natural range.
		return FMath::Clamp(FMath::Sqrt(2.0f * FMath::Max(HeightCm, 60.0f) / 520.0f), 1.5f, 2.8f);
	}

	// ---- Stage 5.3: standing tree pose ----

	FRotator StandingRotation(float TreeYawDeg)
	{
		return FRotator(0.0f, FRotator::NormalizeAxis(TreeYawDeg), 0.0f);
	}

	FRotator StandingTiltedRotation(float TreeYawDeg, const FVector& LocalAxis, float AngleRad)
	{
		const FQuat YawQ(StandingRotation(TreeYawDeg));
		const FVector Axis = LocalAxis.GetSafeNormal();
		if (Axis.IsNearlyZero() || FMath::IsNearlyZero(AngleRad))
		{
			// No tilt (or a degenerate axis): the standing tree keeps its exact spawn rotation.
			return YawQ.Rotator();
		}
		// The root component IS the actor transform, so the tilt must be composed with the tree yaw
		// (Q_yaw * Q_tilt). Assigning a bare tilt quat to the root replaced the yaw with 0 and made
		// the tree visibly turn to world yaw 0 on the first axe hit (Stage 5.3 bug).
		return (YawQ * FQuat(Axis, AngleRad)).Rotator();
	}

	FVector StandingShakeAxisLocal(float TreeYawDeg, float HitYawWorldDeg)
	{
		// The trunk is pushed away from the attacker: push dir = (trunk centre -> attacker) reversed.
		const float Rad = FMath::DegreesToRadians(HitYawWorldDeg);
		const FVector Away(-FMath::Cos(Rad), -FMath::Sin(Rad), 0.0);
		FVector WorldAxis = FVector::CrossProduct(FVector::UpVector, Away).GetSafeNormal();
		if (WorldAxis.IsNearlyZero())
		{
			WorldAxis = FVector::RightVector;
		}
		FVector Local = FRotator(0.0f, -FRotator::NormalizeAxis(TreeYawDeg), 0.0f).RotateVector(WorldAxis).GetSafeNormal();
		if (Local.IsNearlyZero())
		{
			Local = FVector::RightVector;
		}
		return Local;
	}
}
