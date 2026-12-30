// ExoWorld Stage 5.9 — vehicle physics, high-rate edition (Agent VEH-CORE).
// Deterministic rigid body on FExoStructure: per-wheel / per-roller multi-sample terrain contact with step climbing and wall
// blocking, multi-point hull contact solver, exact hydrostatics + water drag + paddle thrust, tires / tracks, 1/60 s steps.
#include "Construction/ExoVehiclePhysics.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoStructureOps.h"
#include "Core/ExoLog.h"

// Named namespace (not anonymous): UBT unity builds merge .cpp files into one TU, so anonymous-namespace helpers would collide
// with the legacy helpers in ExoVehiclePhysics.cpp.
namespace ExoVehExtDetail
{
	FVector LeftOfForward59(const FVector& Fwd)
	{
		return FVector(Fwd.Y, -Fwd.X, 0.0);
	}

	void UnitCellBox59(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, FVector& OutMinLocal, FVector& OutSizeCm)
	{
		const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(Def, S.GridKind);
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		OutMinLocal = S.CellToLocalCm(Block.Cell);
		OutSizeCm = FVector(SizeCells.X * CellCm, SizeCells.Y * CellCm, SizeCells.Z * CellCm);
	}

	float TrackRollerSpringRate59(float StaticLoadTrackN, int32 NumRollers, float Stiffness)
	{
		const float K = FMath::Max(1, NumRollers);
		return ExoVeh::ComputeSpringRateNPerCm(FMath::Max(0.0f, StaticLoadTrackN) / K, ExoVeh::TrackMaxRollerTravelCm, Stiffness);
	}

	float SmoothStep0159(float X)
	{
		X = FMath::Clamp(X, 0.0f, 1.0f);
		return X * X * (3.0f - 2.0f * X);
	}

	// ---- Stage 5.9.4: rigid-circle-on-heightfield contact sampling
	// Wheel sample offsets along the rolling direction as fractions of R (index 0 = centre; signed pairs at +/- fracs[1..10]).
	// Denser near the centre (narrow slits under a big wheel) and near the rim (pit edges close to a full wheel width).
	constexpr int32 WheelCircleNumFracs = 11;
	constexpr float WheelCircleSampleFracs59[WheelCircleNumFracs] = { 0.0f, 0.08f, 0.18f, 0.30f, 0.42f, 0.54f, 0.66f, 0.78f, 0.88f, 0.95f, 0.99f };
	constexpr int32 WheelCircleOffsets59 = 2 * (WheelCircleNumFracs - 1) + 1; // 21
	// Track roller: circle of the visual road-roller radius (cm) sampled along the belt direction (0, +/-0.18..0.97 R).
	constexpr float TrackRollerCircleRadiusCm = 24.0f;
	constexpr int32 RollerCircleNumFracs = 6;
	constexpr float RollerCircleSampleFracs59[RollerCircleNumFracs] = { 0.0f, 0.18f, 0.42f, 0.66f, 0.86f, 0.97f };
	constexpr int32 RollerCircleOffsets59 = 2 * (RollerCircleNumFracs - 1) + 1; // 11

	/** Signed longitudinal sample offset (cm) for sample index idx (0 = centre, odd = -frac, even = +frac). */
	float CircleSampleOffset59(const float* Fracs, int32 Idx, float Radius)
	{
		if (Idx <= 0)
		{
			return 0.0f;
		}
		const int32 k = (Idx + 1) / 2;
		const float Fr = Fracs[k];
		return (((Idx & 1) != 0) ? -Fr : Fr) * Radius;
	}

	void Sort559(float* V)
	{
		for (int32 i = 1; i < 5; ++i)
		{
			const float Key = V[i];
			int32 j = i - 1;
			while (j >= 0 && V[j] > Key)
			{
				V[j + 1] = V[j];
				--j;
			}
			V[j + 1] = Key;
		}
	}

	void ClampTiltAboutCoM59(FExoStructure& S, const FVector& CoMLocal)
	{
		const FVector UpW = S.Rotation.RotateVector(FVector::UpVector);
		const double Tilt = FMath::Acos(FMath::Clamp(UpW.Z, -1.0, 1.0));
		const double MaxTilt = FMath::DegreesToRadians(static_cast<double>(ExoVeh::MaxTiltDeg));
		if (Tilt <= MaxTilt)
		{
			return;
		}
		FVector Axis = FVector::CrossProduct(UpW, FVector::UpVector);
		if (!Axis.Normalize())
		{
			return;
		}
		const FQuat Fix(Axis, Tilt - MaxTilt);
		const FVector ComW = S.OriginCm + S.Rotation.RotateVector(CoMLocal);
		S.Rotation = (Fix * S.Rotation).GetNormalized();
		S.OriginCm = ComW + Fix.RotateVector(S.OriginCm - ComW);
	}

	struct FUnitGeom59
	{
		int32 BlockIndex = INDEX_NONE;
		const FExoBlockDef* Def = nullptr;
		bool bTrack = false;
		FVector CellMinLocal = FVector::ZeroVector;
		FVector CellCenterLocal = FVector::ZeroVector;
		FVector CellSizeCm = FVector::ZeroVector;
		FVector NeutralLocal = FVector::ZeroVector;
		FQuat BlockYaw = FQuat::Identity;
		float D = 100.0f;
		float R = 50.0f;
		float TrackWidthCm = 100.0f;
		float MaxComp = 35.0f;
		float MaxDroop = 25.0f;
		int32 RollerCount = 0;
		FVector RollerLocal[ExoVeh::MaxTrackRollers];
		float StaticLoadN = 0.0f;
		float MassShareKg = 1.0f;
		float SpringRateNPerCm = 1.0f;
		float DamperNsPerM = 1.0f;
		bool bSteerable = false;
		float LongOffsetCm = 0.0f;
		float LatOffsetCm = 0.0f;
		float TrackSideSign = 0.0f;
	};

	struct FUnitStepOut59
	{
		float Travel = 0.0f;
		float Load = 0.0f;
		float Slip = 0.0f;
		float SurfaceV = 0.0f;
		float WheelSpeedRadS = 0.0f;
		float FNeedMag = 0.0f;
		float PaddleReqW = 0.0f; // paddle (water) electric power request of this unit
		float VLong = 0.0f;
		bool bContact = false;
		float RollerTravel[ExoVeh::MaxTrackRollers] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	};

	struct FSubContact59
	{
		float Nrm = 0.0f;
		FVector P = FVector::ZeroVector;
		FVector d = FVector(1.0, 0.0, 0.0);
		FVector s = FVector(0.0, 1.0, 0.0);
	};

	struct FHullContact59
	{
		FVector P = FVector::ZeroVector;
		FVector R = FVector::ZeroVector;
		FVector N = FVector(0.0, 0.0, 1.0);
		double Pen = 0.0;
		double Jn = 0.0;
	};
}

namespace ExoVeh
{
	using namespace ExoVehExtDetail;

	bool StepVehiclePhysics(FExoStructure& S, float Dt, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, int32 PreferredSeatBlockIndex)
	{
		auto NoWater = [](float, float, float&) -> bool { return false; };
		return StepVehiclePhysics(S, Dt, TerrainHeightAt, PreferredSeatBlockIndex, NoWater);
	}

	bool StepVehiclePhysics(FExoStructure& S, float Dt, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt,
		int32 PreferredSeatBlockIndex, TFunctionRef<bool(float XCm, float YCm, float& OutSurfaceZcm)> WaterSurfaceAt)
	{
		ExoBlocks::EnsureInit();
		float StepDt = FMath::IsFinite(Dt) ? Dt : VehicleFixedStepSec;
		if (StepDt <= 0.0f)
		{
			StepDt = VehicleFixedStepSec;
		}
		StepDt = FMath::Min(StepDt, 0.25f);

		const int32 UnitCount = RefreshVehicleBasics(S, PreferredSeatBlockIndex);
		if (UnitCount <= 0)
		{
			S.Vehicle.bVehicleActive = false;
			return false;
		}
		ExoDyn::RecomputeMassProperties(S);

		const FVector OldOrigin = S.OriginCm;
		const FQuat OldRotation = S.Rotation;

		const int32 N = UnitCount;
		TArray<int32> UnitBlocks;
		CollectVehicleUnitBlocks(S, UnitBlocks);
		TArray<float> StaticLoads;
		ComputeStaticLoads(S, StaticLoads);

		const double M = FMath::Max(1.0, static_cast<double>(S.TotalMassKg));
		const FVector CoM = S.CenterOfMassLocalCm;
		FVector FwdLocal = S.Vehicle.ForwardLocal;
		FwdLocal.Z = 0.0;
		if (!FwdLocal.Normalize())
		{
			FwdLocal = FVector(1.0, 0.0, 0.0);
		}
		const FVector LeftLocal = LeftOfForward59(FwdLocal);

		// ---- per-unit geometry + static-load spring rates
		TArray<FUnitGeom59> Units;
		Units.SetNum(N);
		double MinProj = 1.0e9, MaxProj = -1.0e9;
		for (int32 u = 0; u < N; ++u)
		{
			FUnitGeom59& G = Units[u];
			G.BlockIndex = UnitBlocks[u];
			FExoBlockInstance& B = S.Blocks[G.BlockIndex];
			G.Def = ExoBlocks::Find(B.DefId);
			if (!G.Def)
			{
				continue;
			}
			const FExoVehicleSettings& Set = B.Vehicle;
			UnitCellBox59(S, B, G.Def, G.CellMinLocal, G.CellSizeCm);
			G.CellCenterLocal = G.CellMinLocal + FVector(G.CellSizeCm.X * 0.5, G.CellSizeCm.Y * 0.5, G.CellSizeCm.Z * 0.5);
			G.StaticLoadN = StaticLoads.IsValidIndex(u) ? StaticLoads[u] : 0.0f;
			G.MassShareKg = FMath::Max(1.0f, G.StaticLoadN / GravityMS2);
			const float RH = Set.RideHeightBlocks * 100.0f;
			G.BlockYaw = ExoGrid::VehicleYawQuat(ExoGrid::YawStepsFromQuat(B.LocalRot));
			if (G.Def->VehiclePart == EExoVehiclePart::Track)
			{
				G.bTrack = true;
				float L = 500.0f, W = 100.0f, H = 100.0f;
				TrackSizeCm(S, B, *G.Def, L, W, H);
				G.TrackWidthCm = W;
				const int32 LenBlocks = FMath::Max(1, G.Def->VehicleSizeBlocks);
				G.RollerCount = (LenBlocks <= 5) ? 4 : ((LenBlocks <= 9) ? 6 : 8);
				const float Span = L * 0.375f;
				for (int32 k = 0; k < G.RollerCount; ++k)
				{
					const float T = (G.RollerCount > 1) ? (static_cast<float>(k) / static_cast<float>(G.RollerCount - 1) * 2.0f - 1.0f) : 0.0f;
					const float X = G.CellCenterLocal.X + T * Span;
					G.RollerLocal[k] = ExoGrid::TrackRollerLocal(X, G.CellCenterLocal, G.CellMinLocal.Z, RH, G.BlockYaw);
				}
				G.MaxComp = TrackMaxRollerTravelCm;
				G.MaxDroop = TrackMaxRollerTravelCm;
				G.D = L;
				G.R = 40.0f;
				G.SpringRateNPerCm = TrackRollerSpringRate59(G.StaticLoadN, G.RollerCount, Set.Stiffness);
				const float Mk = FMath::Max(0.25f, G.MassShareKg / G.RollerCount);
				G.DamperNsPerM = 2.0f * DamperZeta * FMath::Sqrt(FMath::Max(1.0f, G.SpringRateNPerCm * 100.0f) * Mk);
			}
			else
			{
				G.bTrack = false;
				G.D = WheelDiameterCm(S, B, *G.Def);
				G.R = G.D * 0.5f;
				G.MaxComp = G.D * WheelMaxCompressionFrac;
				G.MaxDroop = G.D * WheelMaxDroopFrac;
				G.NeutralLocal = FVector(G.CellCenterLocal.X, G.CellCenterLocal.Y, G.CellMinLocal.Z + G.R - RH);
				G.SpringRateNPerCm = ComputeSpringRateNPerCm(G.StaticLoadN, G.MaxComp, Set.Stiffness);
				G.DamperNsPerM = 2.0f * DamperZeta * FMath::Sqrt(FMath::Max(1.0f, G.SpringRateNPerCm * 100.0f) * G.MassShareKg);
			}
			const FVector RelCentre = G.CellCenterLocal - CoM;
			const double Proj = FVector::DotProduct(RelCentre, FwdLocal);
			MinProj = FMath::Min(MinProj, Proj);
			MaxProj = FMath::Max(MaxProj, Proj);
			G.LongOffsetCm = static_cast<float>(Proj);
			G.LatOffsetCm = static_cast<float>(FVector::DotProduct(RelCentre, LeftLocal));
			G.TrackSideSign = (G.LatOffsetCm >= 0.0f) ? 1.0f : -1.0f;
		}
		const double HalfLength = FMath::Max(1.0, (MaxProj - MinProj) * 0.5);
		// Stage 5.9: CG height above the wheel / belt contact plane (local cm) for the anti-rollover brake limiter.
		double ContactPlaneLocalZ = 0.0;
		{
			double SumZ = 0.0;
			int32 Cnt = 0;
			for (const FUnitGeom59& G : Units)
			{
				if (!G.Def)
				{
					continue;
				}
				SumZ += G.bTrack ? G.RollerLocal[0].Z : (G.NeutralLocal.Z - G.R);
				++Cnt;
			}
			ContactPlaneLocalZ = (Cnt > 0) ? (SumZ / Cnt) : 0.0;
		}
		const double HcgCm = FMath::Max(50.0, CoM.Z - ContactPlaneLocalZ);
		// Stage 5.9: braking stability lever uses the wheelbase when the units span the chassis; for tracks (both units at the same
		// longitudinal position) it falls back to the hull half-length.
		double HullHalfLengthCm = 100.0;
		double HullFrontLeverCm = 100.0;
		{
			double MinP = 1.0e18, MaxP = -1.0e18;
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				if (!Def || Def->VehiclePart != EExoVehiclePart::None)
				{
					continue;
				}
				ExoDyn::FBlockMassInfo Info;
				if (!ExoDyn::GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				const double ProjC = FVector::DotProduct(Info.LocalCentreCm - CoM, FwdLocal);
				const double Extent = 0.5 * (FMath::Abs(FwdLocal.X) * Info.SizeCm.X + FMath::Abs(FwdLocal.Y) * Info.SizeCm.Y);
				MinP = FMath::Min(MinP, ProjC - Extent);
				MaxP = FMath::Max(MaxP, ProjC + Extent);
			}
			HullHalfLengthCm = (MaxP > MinP) ? FMath::Max(50.0, (MaxP - MinP) * 0.5) : 100.0;
			HullFrontLeverCm = (MaxP > -1.0e17) ? FMath::Max(50.0, MaxP) : 100.0;
		}
		// Stage 5.9.1: braking stability lever = distance from the CoM to the front contact line along forward (units when they
		// span the chassis, hull front extent for tracks). A rear-weighted battery deck therefore gets its real, longer lever.
		double BrakeLeverCm = 100.0;
		{
			double MaxUnitLong = -1.0e18;
			for (const FUnitGeom59& G : Units)
			{
				if (G.Def)
				{
					MaxUnitLong = FMath::Max(MaxUnitLong, static_cast<double>(G.LongOffsetCm));
				}
			}
			BrakeLeverCm = (HalfLength >= 50.0 && MaxUnitLong > 10.0) ? FMath::Max(50.0, MaxUnitLong) : HullFrontLeverCm;
		}

		// ---- rigid body inertia tensor (diagonal in structure-local axes about the CoM)
		double Ixx = 0.0, Iyy = 0.0, Izz = 0.0;
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
			ExoDyn::FBlockMassInfo Info;
			if (!Def || !ExoDyn::GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
			{
				continue;
			}
			const double m = FMath::Max(0.0, static_cast<double>(Info.MassKg));
			const FVector Rel = Info.LocalCentreCm - CoM;
			const double sx = Info.SizeCm.X, sy = Info.SizeCm.Y, sz = Info.SizeCm.Z;
			Ixx += m * (sy * sy + sz * sz) / 12.0 + m * (Rel.Y * Rel.Y + Rel.Z * Rel.Z);
			Iyy += m * (sx * sx + sz * sz) / 12.0 + m * (Rel.X * Rel.X + Rel.Z * Rel.Z);
			Izz += m * (sx * sx + sy * sy) / 12.0 + m * (Rel.X * Rel.X + Rel.Y * Rel.Y);
		}
		Ixx = FMath::Max(Ixx, 1.0);
		Iyy = FMath::Max(Iyy, 1.0);
		Izz = FMath::Max(Izz, 1.0);

		// ---- hull (chassis) contact points: bottom faces of the lowest layer of non-vehicle physical blocks
		TArray<FVector> HullPtsLocal;
		{
			struct FBoxInfo { FVector Centre; FVector Size; };
			TArray<FBoxInfo, TInlineAllocator<64>> Infos;
			double LowestZ = 1.0e18;
			for (const FExoBlockInstance& Block : S.Blocks)
			{
				const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
				if (!Def || Def->VehiclePart != EExoVehiclePart::None)
				{
					continue;
				}
				ExoDyn::FBlockMassInfo Info;
				if (!ExoDyn::GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
				{
					continue;
				}
				const double Bottom = Info.LocalCentreCm.Z - Info.SizeCm.Z * 0.5;
				LowestZ = FMath::Min(LowestZ, Bottom);
				Infos.Add({ Info.LocalCentreCm, Info.SizeCm });
			}
			if (Infos.Num() > 0)
			{
				for (const FBoxInfo& BI : Infos)
				{
					const double Bottom = BI.Centre.Z - BI.Size.Z * 0.5;
					if (Bottom > LowestZ + 50.0)
					{
						continue;
					}
					const double HX = BI.Size.X * 0.5, HY = BI.Size.Y * 0.5;
					const double CX = BI.Centre.X, CY = BI.Centre.Y;
					HullPtsLocal.Add(FVector(CX - HX, CY - HY, Bottom));
					HullPtsLocal.Add(FVector(CX + HX, CY - HY, Bottom));
					HullPtsLocal.Add(FVector(CX + HX, CY + HY, Bottom));
					HullPtsLocal.Add(FVector(CX - HX, CY + HY, Bottom));
					HullPtsLocal.Add(FVector(CX, CY, Bottom));
				}
				if (HullPtsLocal.Num() > 48)
				{
					TArray<FVector> Sub;
					const int32 Stride = FMath::DivideAndRoundUp(HullPtsLocal.Num(), 48);
					for (int32 i = 0; i < HullPtsLocal.Num(); i += Stride)
					{
						Sub.Add(HullPtsLocal[i]);
					}
					HullPtsLocal = MoveTemp(Sub);
				}
			}
		}

		// ---- inputs: smooth the raw digital inputs toward the requested Throttle/Steer/Brake
		auto SlewTo = [StepDt](float Cur, float Target, float RateUp, float RateDown) -> float
		{
			const float Rate = (Target > Cur) ? RateUp : RateDown;
			const float MaxStep = Rate * StepDt;
			return Cur + FMath::Clamp(Target - Cur, -MaxStep, MaxStep);
		};
		const float RawThrottle = FMath::Clamp(S.Vehicle.Throttle, -1.0f, 1.0f);
		{
			const float Cur = FMath::Clamp(S.Vehicle.AppliedThrottle, -1.0f, 1.0f);
			const float Rate = (FMath::Abs(RawThrottle) > FMath::Abs(Cur) && RawThrottle * Cur >= 0.0f) ? ThrottleSlewUp : ThrottleSlewDown;
			S.Vehicle.AppliedThrottle = FMath::Clamp(Cur + FMath::Clamp(RawThrottle - Cur, -Rate * StepDt, Rate * StepDt), -1.0f, 1.0f);
		}
		S.Vehicle.AppliedSteer = SlewTo(FMath::Clamp(S.Vehicle.AppliedSteer, -1.0f, 1.0f), FMath::Clamp(S.Vehicle.Steer, -1.0f, 1.0f), SteerSlewUp, SteerSlewDown);
		S.Vehicle.AppliedBrake = FMath::Clamp(SlewTo(FMath::Clamp(S.Vehicle.AppliedBrake, 0.0f, 1.0f), FMath::Clamp(S.Vehicle.Brake, 0.0f, 1.0f), BrakeSlewUp, BrakeSlewDown), 0.0f, 1.0f);
		const float ThrottleIn = S.Vehicle.AppliedThrottle;
		const float SteerIn = S.Vehicle.AppliedSteer;
		const float BrakeIn = S.Vehicle.AppliedBrake;

		// ---- steering actuator (once per tick, slew limited; speed-sensitive lock; Ackermann geometry on the steered axle)
		{
			float LatCentreSum = 0.0f;
			int32 SteerCount = 0;
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom59& G = Units[u];
				if (G.bTrack)
				{
					G.bSteerable = false;
					continue;
				}
				const FExoVehicleSettings& Set = S.Blocks[G.BlockIndex].Vehicle;
				const float Rel = G.LongOffsetCm;
				const int32 Mode = FMath::Clamp<int32>(Set.SteerMode, 0, 3);
				bool bSteerable = false;
				switch (Mode)
				{
				case 0: bSteerable = Rel > 0.1f * static_cast<float>(HalfLength); break;
				case 1: bSteerable = true; break;
				case 2: bSteerable = false; break;
				default: bSteerable = Rel > 0.1f * static_cast<float>(HalfLength); break;
				}
				G.bSteerable = bSteerable;
				if (bSteerable)
				{
					LatCentreSum += G.LatOffsetCm;
					++SteerCount;
				}
			}
			const float AxleLatCentreCm = (SteerCount > 0) ? (LatCentreSum / static_cast<float>(SteerCount)) : 0.0f;
			const float WheelbaseCm = FMath::Max(50.0f, static_cast<float>(HalfLength) * 2.0f);
			// Stage 6.0: articulated steering hinges - effective steering offset (deg, + = left) for wheels inside the moving
			// group of a hinge with SteerActuator=1 (empty for every structure without a steering hinge).
			TMap<int32, float> JointSteerOffsets;
			ExoJoints::ComputeSteerAssist(S, JointSteerOffsets);
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom59& G = Units[u];
				if (!G.Def)
				{
					continue;
				}
				FExoBlockInstance& B = S.Blocks[G.BlockIndex];
				if (G.bTrack)
				{
					B.VehicleState.SteerDeg = 0.0f;
					continue;
				}
				const FExoVehicleSettings& Set = B.Vehicle;
				const int32 Mode = FMath::Clamp<int32>(Set.SteerMode, 0, 3);
				const float Sign = (Mode == 3) ? -1.0f : 1.0f;
				float Target = 0.0f;
				if (G.bSteerable)
				{
					float SteerFactor = 1.0f;
					if (Set.SpeedSteerLimit != 0)
					{
						SteerFactor = FMath::Clamp(1.0f / (1.0f + WheelSteerSpeedFalloffPerKmh * FMath::Abs(S.Vehicle.SpeedKmh)), SpeedSteerMinFactor, 1.0f);
					}
					const float DeltaRef = SteerIn * Set.MaxSteerDeg * Sign * SteerFactor;
					Target = DeltaRef;
					const float TanRef = FMath::Tan(FMath::DegreesToRadians(DeltaRef));
					const float Denom = WheelbaseCm - (G.LatOffsetCm - AxleLatCentreCm) * TanRef;
					if (FMath::Abs(DeltaRef) > 1.0e-3f && Denom > 0.3f * WheelbaseCm)
					{
						Target = FMath::RadiansToDegrees(FMath::Atan(WheelbaseCm * TanRef / Denom));
					}
					Target = FMath::Clamp(Target, -Set.MaxSteerDeg, Set.MaxSteerDeg);
				}
				// Stage 6.0: steering hinge assist. Wheels carried by the moving side of a hinge with SteerActuator=1 get the
				// hinge's yaw-equivalent steer angle (steer-by-wire): configured Fixed wheels (SteerMode 2) turn with the hinge,
				// configured steering is added on top. Clamped to the wheel steering range.
				if (const float* JointOff = JointSteerOffsets.Find(G.BlockIndex))
				{
					Target = FMath::Clamp(Target + *JointOff, -ExoJoints::MaxSteerAssistDeg, ExoJoints::MaxSteerAssistDeg);
				}
				float Cur = B.VehicleState.SteerDeg;
				const float MaxDelta = SteerSlewDegPerSec * FMath::Max(0.1f, Set.SteerResponse) * StepDt;
				Cur += FMath::Clamp(Target - Cur, -MaxDelta, MaxDelta);
				B.VehicleState.SteerDeg = Cur;
			}
		}

		// ---- substep integration
		TArray<FUnitStepOut59> Out;
		Out.SetNum(N);
		FVector V = S.LinearVelocity.ContainsNaN() ? FVector::ZeroVector : S.LinearVelocity;
		FVector OmegaDeg = S.AngularVelocity.ContainsNaN() ? FVector::ZeroVector : S.AngularVelocity;
		FVector Omega = OmegaDeg * (PI / 180.0);
		const double MaxOmegaRad = FMath::DegreesToRadians(static_cast<double>(MaxAngularVelocityDegS));
		bool bSkipIntegration = false;

		const int32 NumSubsteps = FMath::Clamp(FMath::CeilToInt(StepDt / MaxSubstepDt), 1, MaxSubsteps);
		const float SubDt = StepDt / static_cast<float>(NumSubsteps);
		TArray<FSubContact59> Contacts;
		Contacts.SetNum(N);
		TArray<FHullContact59, TInlineAllocator<48>> HullContacts;

		for (int32 Sub = 0; Sub < NumSubsteps; ++Sub)
		{
			const float h = SubDt;
			const FQuat R = S.Rotation;
			const FVector ComW = S.OriginCm + R.RotateVector(CoM);
			const FVector UpV = R.RotateVector(FVector::UpVector);
			// Stage 5.9: suspension / terrain contact forces act along WORLD up, not along the body axis. Using the body up
			// (tilted with the slope) gave the normal forces a huge backward component on inclines (W*sin(pitch) ~ 6 kN on a
			// 15 deg slope) so vehicles could not climb hills / rolled backwards. World-vertical springs keep slopes drivable.
			const FVector WorldUp(0.0, 0.0, 1.0);
			FVector FwdW = R.RotateVector(FwdLocal);
			FwdW.Z = 0.0;
			if (!FwdW.Normalize())
			{
				FwdW = FVector(1.0, 0.0, 0.0);
			}
			const FVector LeftW = LeftOfForward59(FwdW);
			const FVector RightW = -LeftW;

			// ---- water: exact hydrostatics of the current pose (refreshes S.Submerged* / S.BuoyancyForceN)
			double VSubM3 = 0.0, BuoyN = 0.0, AddedMassKg = 0.0, SubFrac = 0.0, MEff = M;
			bool bWaterNow = false;
			FVector CoBWorld = ComW;
			{
				FVector CoBLocal = CoM;
				bWaterNow = ExoDyn::ComputeBuoyancy(S, WaterSurfaceAt, &CoBLocal);
				if (bWaterNow)
				{
					constexpr double PureWaterDensityKgM3 = 1000.0;
					VSubM3 = FMath::Max(0.0, static_cast<double>(S.SubmergedVolumeCm3)) * 1.0e-6;
					BuoyN = PureWaterDensityKgM3 * GravityMS2 * VSubM3;
					AddedMassKg = static_cast<double>(ExoDyn::AddedMassCoefficient) * PureWaterDensityKgM3 * VSubM3;
					MEff = M + AddedMassKg;
					SubFrac = FMath::Clamp(static_cast<double>(S.SubmergedFraction), 0.0, 1.0);
					CoBWorld = S.OriginCm + R.RotateVector(CoBLocal);
				}
				else
				{
					MEff = M;
				}
			}

			FVector FTotal(0.0, 0.0, -M * GravityMS2);
			FVector FExt(0.0, 0.0, -M * GravityMS2);
			FVector Tau(0.0, 0.0, 0.0);
			double FSupport = 0.0;
			double WheelNrmTotal = 0.0, WheelNrmFront = 0.0;
			double WheelStaticSum = 0.0;
			int32 WheelCount = 0;
			double TrackNrmSum = 0.0;
			int32 TrackNrmCount = 0;
			bool bAnyTrackUnit = false;
			if (bWaterNow && BuoyN > 0.0)
			{
				const FVector Fb(0.0, 0.0, BuoyN);
				FTotal += Fb;
				FExt += Fb;
				Tau += FVector::CrossProduct(CoBWorld - ComW, Fb);
			}

			// ---- hull contacts at the current pose (orientation from the terrain gradient)
			HullContacts.Reset();
			if (HullPtsLocal.Num() > 0)
			{
				for (const FVector& LP : HullPtsLocal)
				{
					const FVector Pw = S.OriginCm + R.RotateVector(LP);
					float HT = 0.0f;
					if (!TerrainHeightAt(static_cast<float>(Pw.X), static_cast<float>(Pw.Y), HT) || !FMath::IsFinite(HT))
					{
						continue;
					}
					const double Pen = static_cast<double>(HT) - Pw.Z;
					if (Pen <= 0.0)
					{
						continue;
					}
					// terrain normal from the height gradient (step 15 cm)
					float Hx0 = HT, Hx1 = HT, Hy0 = HT, Hy1 = HT;
					TerrainHeightAt(static_cast<float>(Pw.X) - 15.0f, static_cast<float>(Pw.Y), Hx0);
					TerrainHeightAt(static_cast<float>(Pw.X) + 15.0f, static_cast<float>(Pw.Y), Hx1);
					TerrainHeightAt(static_cast<float>(Pw.X), static_cast<float>(Pw.Y) - 15.0f, Hy0);
					TerrainHeightAt(static_cast<float>(Pw.X), static_cast<float>(Pw.Y) + 15.0f, Hy1);
					FVector Nn(-(Hx1 - Hx0) / 30.0, -(Hy1 - Hy0) / 30.0, 1.0);
					if (!Nn.ContainsNaN() && Nn.Normalize())
					{
						FHullContact59 HC;
						HC.P = FVector(Pw.X, Pw.Y, static_cast<double>(HT));
						HC.R = HC.P - ComW;
						HC.N = Nn;
						HC.Pen = Pen;
						HullContacts.Add(HC);
					}
				}
			}

			// ---- pass 1: unit normal forces (multi-sample terrain contact, step climbing, wall blocking)
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom59& G = Units[u];
				FExoBlockInstance& Blk = S.Blocks[G.BlockIndex];
				const FExoVehicleSettings& Set = Blk.Vehicle;
				FUnitStepOut59& O = Out[u];
				O = FUnitStepOut59();

				float Nrm = 0.0f;
				float Travel = -G.MaxDroop;
				FVector P = ComW;
				FVector d = FwdW;
				FVector s = RightW;
				if (!G.bTrack)
				{
					const float Th = FMath::DegreesToRadians(Blk.VehicleState.SteerDeg);
					d = FwdW * FMath::Cos(Th) + LeftW * FMath::Sin(Th);
					s = FVector(-d.Y, d.X, 0.0);
					const FVector NeutralW = S.OriginCm + R.RotateVector(G.NeutralLocal);
					const FVector ContactBase = NeutralW - WorldUp * G.R;
					P = ContactBase;
					const float Rad = G.R;
					const float LatHalf = FMath::Min(0.30f * G.D, 90.0f);
					// Stage 5.9.4: rigid circle of radius R resting on the heightfield. A terrain sample at horizontal offset
					// (a along the rolling direction, b laterally) touches the wheel when the wheel-bottom reference height Zc
					// satisfies Zc >= H + sqrt(R^2 - a^2), i.e. its effective ground height is H - sag(a) with
					// sag(a) = R - sqrt(R^2 - a^2) (0 under the centre, R at the rim). Heff = max over the sampled patch:
					//  - flat ground: H;  - pit of width w: H_edge - (R - sqrt(R^2 - (w/2)^2)) -> the wheel drops into the pit by
					//    pure geometry instead of bridging it;  - pit wider than 2 R: the centre sample reaches the bottom.
					// Samples: 3 lateral strips (b = -LatHalf, 0, +LatHalf) x 17 longitudinal offsets (0, +/-0.12..0.97 R).
					float Hstrip[3][WheelCircleOffsets59];
					bool bOk[3][WheelCircleOffsets59];
					for (int32 bi = 0; bi < 3; ++bi)
					{
						const float BOff = (bi == 0) ? -LatHalf : ((bi == 1) ? 0.0f : LatHalf);
						for (int32 ai = 0; ai < WheelCircleOffsets59; ++ai)
						{
							const FVector Off = d * CircleSampleOffset59(WheelCircleSampleFracs59, ai, Rad) + s * BOff;
							float TZ = 0.0f;
							bOk[bi][ai] = TerrainHeightAt(static_cast<float>(ContactBase.X + Off.X), static_cast<float>(ContactBase.Y + Off.Y), TZ) && FMath::IsFinite(TZ);
							Hstrip[bi][ai] = bOk[bi][ai] ? TZ : 0.0f;
						}
					}
					if (bOk[1][0])
					{
						const float Hcentre = Hstrip[1][0];
						for (int32 bi = 0; bi < 3; ++bi)
						{
							for (int32 ai = 0; ai < WheelCircleOffsets59; ++ai)
							{
								if (!bOk[bi][ai])
								{
									Hstrip[bi][ai] = Hcentre;
								}
							}
						}
						// Lateral plane trend at a = 0 removed from the lateral strip heights: a rigid wheel on a uniform cross-slope
						// keeps the no-lift behaviour (relief is measured relative to the local plane); pits / bumps off to the side
						// of the tyre still lift or drop the wheel.
						const float GLat = (Hstrip[2][0] - Hstrip[0][0]) / FMath::Max(1.0f, 2.0f * LatHalf);
						float MaxE = -1.0e9f;
						float FrontHigh = Hcentre;
						for (int32 bi = 0; bi < 3; ++bi)
						{
							const float BOff = (bi == 0) ? -LatHalf : ((bi == 1) ? 0.0f : LatHalf);
							for (int32 ai = 0; ai < WheelCircleOffsets59; ++ai)
							{
								const float AOff = CircleSampleOffset59(WheelCircleSampleFracs59, ai, Rad);
								const float AClamp = FMath::Clamp(AOff, -Rad, Rad);
								const float Sag = Rad - FMath::Sqrt(FMath::Max(0.0f, Rad * Rad - AClamp * AClamp));
								MaxE = FMath::Max(MaxE, (Hstrip[bi][ai] - Hcentre - GLat * BOff) - Sag);
								if (ai > 0 && (ai & 1) == 0)
								{
									FrontHigh = FMath::Max(FrontHigh, Hstrip[bi][ai]);
								}
							}
						}
						const float ClimbLim = WheelClimbFracOfRadius * G.R;
						// Climb cap: the suspension lifts the wheel at most ClimbLim above the terrain under its bottom reference
						// point; taller rises ahead are blocked by the wall force below (1 m walls still block, terraces climb).
						const float Heff = FMath::Min(Hcentre + MaxE, Hcentre + ClimbLim);
						const float RiseAhead = FrontHigh - Hcentre;
						// Wall: terrain ahead rises above the climb limit -> horizontal blocking force, ramped smoothly over 50 % of ClimbLim.
						const float WallW = (FrontHigh > static_cast<float>(ContactBase.Z) + 1.0f)
							? SmoothStep0159((RiseAhead - ClimbLim) / FMath::Max(10.0f, 0.5f * ClimbLim)) : 0.0f;
						if (WallW > 0.0f)
						{
							const FVector Pwall = ContactBase + d * (0.42f * Rad);
							const FVector rw = Pwall - ComW;
							const FVector vw = V + FVector::CrossProduct(Omega, rw);
							const double Vn = FVector::DotProduct(vw, d);
							const double PenW = FMath::Clamp(static_cast<double>(FrontHigh) - ContactBase.Z, 0.0, 60.0);
							double Fw = PenW * G.SpringRateNPerCm * 0.5;
							if (Vn > 0.0)
							{
								Fw += FMath::Min(Vn * (M / static_cast<double>(h)) * 0.5, 4.0 * M * GravityMS2);
							}
							Fw *= WallW;
							const FVector Fwall = -d * Fw;
							FTotal += Fwall;
							Tau += FVector::CrossProduct(rw, Fwall);
						}
						const float Pen = Heff - static_cast<float>(ContactBase.Z);
						const float c = FMath::Clamp(Pen, -G.MaxDroop, G.MaxComp);
						Travel = c;
						if (Pen >= -G.MaxDroop)
						{
							// Stage 5.9: spring force acts along the TERRAIN NORMAL (height gradient under the tyre): centre-line
							// heights at +/-0.42 R (sample indices 8 / 7) and lateral heights at +/-LatHalf (strips 2 / 0).
							const float ALongRef = 2.0f * WheelCircleSampleFracs59[4] * Rad;
							FVector GN = WorldUp - (d * ((Hstrip[1][8] - Hstrip[1][7]) / FMath::Max(1.0f, ALongRef))
								+ s * ((Hstrip[2][0] - Hstrip[0][0]) / FMath::Max(1.0f, 2.0f * LatHalf)));
							if (!GN.Normalize())
							{
								GN = WorldUp;
							}
							// smooth bump-stop saturation: Fcap*tanh(Fs/Fcap) -> deep penetration / landings lift smoothly, never launch
							const float FsRaw = ComputeSpringForceN(G.SpringRateNPerCm, c, G.MaxComp, Set.Nonlinearity);
							const float Fcap = MaxBumpStopLoadFactor * FMath::Max(1.0f, G.StaticLoadN);
							const float Fs = Fcap * FMath::Tanh(FsRaw / Fcap);
							const FVector r0 = P - ComW;
							const FVector vP0 = V + FVector::CrossProduct(Omega, r0);
							const float Vn = static_cast<float>(FVector::DotProduct(vP0, GN));
							const float Fd = -G.DamperNsPerM * (Vn * 0.01f);
							Nrm = FMath::Max(0.0f, Fs + Fd);
							if (Nrm > 0.0f)
							{
								const FVector Fn = GN * Nrm;
								FTotal += Fn;
								FExt += Fn;
								Tau += FVector::CrossProduct(P - ComW, Fn);
								FSupport += Nrm;
								WheelNrmTotal += Nrm;
								if (G.LongOffsetCm > 0.0f) { WheelNrmFront += Nrm; }
							}
						}
					}
				}
				else
				{
					const int32 K = G.RollerCount;
					const FVector dT = R.RotateVector(G.BlockYaw.RotateVector(FVector(1.0, 0.0, 0.0))).GetSafeNormal2D();
					const FVector sT = FVector(-dT.Y, dT.X, 0.0);
					const float LatHalf = FMath::Clamp(0.35f * G.TrackWidthCm, 20.0f, 120.0f);
					const float LongProbe = 40.0f;
					const float RollerR = TrackRollerCircleRadiusCm;
					// Stage 5.9.4: each road roller is a rigid circle of its radius on the heightfield (same circle support as the
					// wheels: effective ground height H - sag(a), sag(a) = R - sqrt(R^2 - a^2)); 3 lateral strips x 11 offsets.
					float AOff[RollerCircleOffsets59];
					float ASag[RollerCircleOffsets59];
					for (int32 ai = 0; ai < RollerCircleOffsets59; ++ai)
					{
						AOff[ai] = CircleSampleOffset59(RollerCircleSampleFracs59, ai, RollerR);
						const float AC = FMath::Clamp(AOff[ai], -RollerR, RollerR);
						ASag[ai] = RollerR - FMath::Sqrt(FMath::Max(0.0f, RollerR * RollerR - AC * AC));
					}
					float Nsum = 0.0f;
					FVector Pw(0.0, 0.0, 0.0);
					float CSum = 0.0f;
					int32 CCount = 0;
					for (int32 k = 0; k < K; ++k)
					{
						const FVector Pr = S.OriginCm + R.RotateVector(G.RollerLocal[k]);
						float Hstrip[3][RollerCircleOffsets59];
						bool bOk[3][RollerCircleOffsets59];
						auto SampleAt = [&](const FVector& Off, float& OutH) -> bool
						{
							float TZ = 0.0f;
							if (!TerrainHeightAt(static_cast<float>(Pr.X + Off.X), static_cast<float>(Pr.Y + Off.Y), TZ) || !FMath::IsFinite(TZ))
							{
								return false;
							}
							OutH = TZ;
							return true;
						};
						for (int32 bi = 0; bi < 3; ++bi)
						{
							const float BOff = (bi == 0) ? -LatHalf : ((bi == 1) ? 0.0f : LatHalf);
							for (int32 ai = 0; ai < RollerCircleOffsets59; ++ai)
							{
								bOk[bi][ai] = SampleAt(dT * AOff[ai] + sT * BOff, Hstrip[bi][ai]);
							}
						}
						if (!bOk[1][0])
						{
							O.RollerTravel[k] = -TrackMaxRollerTravelCm;
							continue;
						}
						const float Hcentre = Hstrip[1][0];
						for (int32 bi = 0; bi < 3; ++bi)
						{
							for (int32 ai = 0; ai < RollerCircleOffsets59; ++ai)
							{
								if (!bOk[bi][ai]) { Hstrip[bi][ai] = Hcentre; }
							}
						}
						float HProbeF = Hcentre, HProbeB = Hcentre;
						float TmpF = 0.0f, TmpB = 0.0f;
						if (SampleAt(dT * LongProbe, TmpF)) { HProbeF = TmpF; }
						if (SampleAt(dT * -LongProbe, TmpB)) { HProbeB = TmpB; }
						// Rigid-circle support height per lateral strip + highest forward terrain (wall / climb detection).
						float HeffStrip[3];
						float FrontHigh = FMath::Max(Hcentre, HProbeF);
						for (int32 bi = 0; bi < 3; ++bi)
						{
							float Best = -1.0e9f;
							for (int32 ai = 0; ai < RollerCircleOffsets59; ++ai)
							{
								Best = FMath::Max(Best, Hstrip[bi][ai] - ASag[ai]);
								if (ai > 0 && (ai & 1) == 0)
								{
									FrontHigh = FMath::Max(FrontHigh, Hstrip[bi][ai]);
								}
							}
							HeffStrip[bi] = Best;
						}
						const float HgeoAll = FMath::Max3(HeffStrip[0], HeffStrip[1], HeffStrip[2]);
						const float Heff = FMath::Min(HgeoAll, Hcentre + TrackClimbCm);
						const float RiseAhead = FrontHigh - Hcentre;
						const float WallW = (FrontHigh > static_cast<float>(Pr.Z) + 1.0f)
							? SmoothStep0159((RiseAhead - TrackClimbCm) / FMath::Max(6.0f, 0.3f * TrackClimbCm)) : 0.0f;
						if (WallW > 0.0f)
						{
							const FVector Pwall = Pr + dT * LongProbe;
							const FVector rw = Pwall - ComW;
							const FVector vw = V + FVector::CrossProduct(Omega, rw);
							const double Vn = FVector::DotProduct(vw, dT);
							const double PenW = FMath::Clamp(static_cast<double>(FrontHigh) - Pr.Z, 0.0, 60.0);
							double Fw = PenW * G.SpringRateNPerCm * 0.5;
							if (Vn > 0.0)
							{
								Fw += FMath::Min(Vn * (M / static_cast<double>(h)) * 0.5, 4.0 * M * GravityMS2);
							}
							Fw *= WallW;
							const FVector Fwall = -dT * Fw;
							FTotal += Fwall;
							Tau += FVector::CrossProduct(rw, Fwall);
						}
						// terrain normal under this roller (from the height gradient along / across the belt)
						FVector GN = WorldUp - (dT * ((HProbeF - HProbeB) / (2.0f * LongProbe)) + sT * ((Hstrip[2][0] - Hstrip[0][0]) / FMath::Max(1.0f, 2.0f * LatHalf)));
						if (!GN.Normalize())
						{
							GN = WorldUp;
						}
						// two lateral sub-contacts (left / right of the belt): conform to cross-slope and bumps; a roller whose
						// strip drops into a pit (circle support far below) loses that contact and the suspension droops.
						float cAvg = 0.0f;
						for (int32 Side = -1; Side <= 1; Side += 2)
						{
							const float HSideRaw = HeffStrip[(Side > 0) ? 2 : 0];
							const float HSide = FMath::Clamp(HSideRaw, Heff - TrackCrossClampCm, Heff + TrackCrossClampCm);
							const float PenS = HSide - static_cast<float>(Pr.Z);
							const float c = FMath::Clamp(PenS, -TrackMaxRollerTravelCm, TrackMaxRollerTravelCm);
							cAvg += (PenS >= -TrackMaxRollerTravelCm) ? c : -TrackMaxRollerTravelCm;
							if (PenS < -TrackMaxRollerTravelCm)
							{
								continue;
							}
							const FVector Ps = Pr + sT * (Side * LatHalf);
							const FVector rk = Ps - ComW;
							const FVector vPk = V + FVector::CrossProduct(Omega, rk);
							const float FsRaw = ComputeSpringForceN(G.SpringRateNPerCm * 0.5f, c, G.MaxComp, Set.Nonlinearity);
							const float Fcap = MaxBumpStopLoadFactor * 0.5f * FMath::Max(1.0f, G.StaticLoadN) / FMath::Max(1, K);
							const float Fs = Fcap * FMath::Tanh(FsRaw / Fcap);
							const float Vn = static_cast<float>(FVector::DotProduct(vPk, GN));
							const float Fd = -G.DamperNsPerM * 0.5f * (Vn * 0.01f);
							const float Nk = FMath::Max(0.0f, Fs + Fd);
							if (Nk > 0.0f)
							{
								const FVector Fn = GN * Nk;
								FTotal += Fn;
								FExt += Fn;
								Tau += FVector::CrossProduct(rk, Fn);
								Nsum += Nk;
								Pw += Ps * Nk;
							}
						}
						O.RollerTravel[k] = 0.5f * cAvg;
						CSum += 0.5f * cAvg;
						++CCount;
					}
					for (int32 k = K; k < MaxTrackRollers; ++k)
					{
						O.RollerTravel[k] = 0.0f;
					}
					Nrm = Nsum;
					Travel = (CCount > 0) ? (CSum / static_cast<float>(CCount)) : -TrackMaxRollerTravelCm;
					P = (Nsum > 1.0e-3f) ? (Pw / Nsum) : (S.OriginCm + R.RotateVector(G.CellCenterLocal));
					FSupport += Nsum;
					TrackNrmSum += Nsum;
					++TrackNrmCount;
				}
				FSubContact59& Cont = Contacts[u];
				Cont.Nrm = Nrm;
				Cont.P = P;
				Cont.d = d;
				Cont.s = s;
				O.Travel = Travel;
				O.Load = Nrm;
				O.bContact = Nrm > 1.0f;
			}

			// ---- pass 2: tire / track forces + water paddle thrust
			for (int32 u = 0; u < N; ++u)
			{
				if (Units[u].bTrack) { bAnyTrackUnit = true; }
				else if (Units[u].Def) { WheelStaticSum += Units[u].StaticLoadN; ++WheelCount; }
			}
			// anti-wheelie / traction cap uses the AVERAGE wheel static load (W/N), not the per-wheel static distribution: for a
			// heavy rear battery deck the static distribution almost unloads the front wheel and would cut its drive to nothing.
			const float WheelAvgStaticN = (WheelCount > 0) ? static_cast<float>(WheelStaticSum / WheelCount) : 0.0f;
			// buoyancy relief: the supported weight fraction (1 - buoyancy / weight) scales the wheel traction cap, so a partially
			// floating rover (shallow water) gets proportionally less drive and never wheelies.
			const float SupportFrac = FMath::Clamp(1.0f - static_cast<float>((bWaterNow ? BuoyN : 0.0) / (M * GravityMS2)), 0.05f, 1.0f);
			// terrain-parallel body stabilizer (active anti-roll / anti-pitch): body up is driven to the terrain normal while
			// grounded (keeps the tall rover / tank from rolling or pitching over on slopes and bumps, without arcade snapping).
			FVector TerrainNormalW = WorldUp;
			bool bProbeOk = false;
			float RelPitchNoseUp = 0.0f;
			{
				float Hf = 0.0f, Hb = 0.0f, Hl = 0.0f, Hr = 0.0f;
				bProbeOk = TerrainHeightAt(static_cast<float>(ComW.X + 80.0 * FwdW.X), static_cast<float>(ComW.Y + 80.0 * FwdW.Y), Hf)
					&& TerrainHeightAt(static_cast<float>(ComW.X - 80.0 * FwdW.X), static_cast<float>(ComW.Y - 80.0 * FwdW.Y), Hb)
					&& TerrainHeightAt(static_cast<float>(ComW.X + 80.0 * RightW.X), static_cast<float>(ComW.Y + 80.0 * RightW.Y), Hr)
					&& TerrainHeightAt(static_cast<float>(ComW.X - 80.0 * RightW.X), static_cast<float>(ComW.Y - 80.0 * RightW.Y), Hl);
				if (bProbeOk)
				{
					const FVector Grad = FwdW * ((Hf - Hb) / 160.0) + RightW * ((Hr - Hl) / 160.0);
					TerrainNormalW = (WorldUp - Grad).GetSafeNormal();
					if (TerrainNormalW.IsNearlyZero())
					{
						TerrainNormalW = WorldUp;
					}
					const double TerrainPitch = FMath::Atan2(static_cast<double>(Hf) - Hb, 160.0);
					const FVector Fwd3 = R.RotateVector(FwdLocal);
					const double BodyPitch = FMath::Asin(FMath::Clamp(Fwd3.Z, -1.0, 1.0));
					RelPitchNoseUp = static_cast<float>(BodyPitch - TerrainPitch);
				}
			}
			// anti-wheelie: nose-up beyond 9 deg relative to the terrain starts fading drive, zero at 20 deg (the stabilizer keeps
			// terrain-following on bumps within ~4 deg; the QA rover's static tipping angle is ~33 deg nose-up).
			const float AntiWheelieScale = 1.0f - SmoothStep0159((RelPitchNoseUp - 0.157f) / 0.192f);
			// symmetric track thrust: both tracks of a tank are clamped by the average track normal load, so a slope load split
			// cannot turn equal commands into a net downhill / turning force; the skipped grip stays available as drift hold.
			const float TrackSymNrm = (TrackNrmCount > 0) ? static_cast<float>(TrackNrmSum / TrackNrmCount) : 0.0f;
			double StabDampRollPitch = 0.0;
			bool bAnyAutoHold59 = false;
			const double WeightNow = M * GravityMS2;
			const bool bGroundedStab = bProbeOk && (HullContacts.Num() > 0 || FSupport >= 0.3 * WeightNow);
			const bool bWaterStab = bWaterNow && SubFrac > 0.02;
			if (bGroundedStab)
			{
				FVector EL = R.UnrotateVector(FVector::CrossProduct(UpV, TerrainNormalW));
				const double ELen = EL.Size();
				if (ELen > 0.6) { EL *= 0.6 / ELen; }
				Tau += R.RotateVector(FVector((TerrainAlignStiffness * EL.X / 100.0) * Ixx, (TerrainAlignStiffness * EL.Y / 100.0) * Iyy, 0.0));
				StabDampRollPitch += TerrainAlignDamping;
			}
			if (bWaterStab)
			{
				// water keel: hydrostatic righting toward world up + extra roll/pitch damping (floating bodies settle upright and
				// never pitch under paddle thrust)
				FVector EW = R.UnrotateVector(FVector::CrossProduct(UpV, WorldUp));
				const double EWLen = EW.Size();
				if (EWLen > 0.6) { EW *= 0.6 / EWLen; }
				const double KS = WaterKeelStiffness * SubFrac;
				Tau += R.RotateVector(FVector((KS * EW.X / 100.0) * Ixx, (KS * EW.Y / 100.0) * Iyy, 0.0));
				StabDampRollPitch += WaterKeelDamping * SubFrac;
			}
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom59& G = Units[u];
				if (!G.Def)
				{
					continue;
				}
				FExoBlockInstance& Blk = S.Blocks[G.BlockIndex];
				const FExoVehicleSettings& Set = Blk.Vehicle;
				FUnitStepOut59& O = Out[u];
				const FSubContact59& Cont = Contacts[u];
				const float Nrm = Cont.Nrm;
				const FVector& P = Cont.P;
				const FVector& d = Cont.d;
				const FVector& s = Cont.s;
				const float MuBase = G.bTrack ? FMath::Clamp(0.9f * Set.Grip, 0.3f, 1.9f) : FMath::Clamp(0.85f * Set.TirePressure, 0.35f, 1.5f);
				const float MuLong = MuBase;
				const float MuLat = (G.bTrack ? 1.6f : 1.0f) * MuBase;
				const float MuLim = MuLong * Nrm;
				const float MuLatLim = MuLat * Nrm;
				const int32 DM = FMath::Clamp<int32>(Set.DriveMode, 0, 3);
				const float DriveSign = (DM == 3) ? 0.0f : ((DM == 2) ? -1.0f : 1.0f);

				// Stage 5.9 reverse interlock (continuous, slew + hysteresis): pressing back while rolling forward brakes first;
				// reverse engages only after the body has slowed below ReverseBrakeSpeedKmh - 1.5 km/h.
				const float FwdKmhNow = S.Vehicle.SpeedKmh;
				float RevBlendTarget = S.Vehicle.ReverseBrakeBlend;
				if (ThrottleIn < -0.02f)
				{
					if (FwdKmhNow > ReverseBrakeSpeedKmh) { RevBlendTarget = 1.0f; }
					else if (FwdKmhNow < ReverseBrakeSpeedKmh - 1.5f) { RevBlendTarget = 0.0f; }
				}
				else
				{
					RevBlendTarget = 0.0f;
				}
				S.Vehicle.ReverseBrakeBlend = FMath::Clamp(S.Vehicle.ReverseBrakeBlend + FMath::Clamp(RevBlendTarget - S.Vehicle.ReverseBrakeBlend, -12.0f * h, 12.0f * h), 0.0f, 1.0f);
				const float RevBlend = SmoothStep0159(S.Vehicle.ReverseBrakeBlend);
				float CmdThrottle = ThrottleIn * (1.0f - RevBlend);
				const float BrakeAssist = FMath::Abs(FMath::Min(ThrottleIn, 0.0f)) * RevBlend;
				const float BrakeEff = FMath::Clamp(FMath::Max(BrakeIn, BrakeAssist), 0.0f, 1.0f) * FMath::Max(0.1f, Set.BrakeStrength);
				// Auto-hold weight (continuous): fades out with throttle, steering on tracks and speed -> no on/off step.
				float AutoHoldW = 0.0f;
				if (Set.AutoHold != 0 && DM != 3)
				{
					const float WThr = 1.0f - SmoothStep0159((FMath::Abs(ThrottleIn) - 0.02f) / 0.06f);
					const float WSpd = 1.0f - SmoothStep0159(FMath::Abs(FwdKmhNow) / FMath::Max(0.1f, AutoHoldSpeedKmh));
					const float WStr = G.bTrack ? (1.0f - SmoothStep0159((FMath::Abs(SteerIn) - 0.02f) / 0.06f)) : 1.0f;
					AutoHoldW = WThr * WSpd * WStr;
					if (AutoHoldW > 0.5f) { bAnyAutoHold59 = true; }
				}
				float SpeedSteerFactor = 1.0f;
				if (Set.SpeedSteerLimit != 0)
				{
					SpeedSteerFactor = FMath::Clamp(1.0f / (1.0f + TrackSteerSpeedFalloffPerKmh * FMath::Abs(S.Vehicle.SpeedKmh)), TrackSteerMinFactor, 1.0f);
				}

				float Cmd = 0.0f;
				if (!G.bTrack)
				{
					Cmd = CmdThrottle * DriveSign;
				}
				else
				{
					const int32 TMode = FMath::Clamp<int32>(Set.TrackSteerMode, 0, 3);
					const float K = TrackDiffSteer * FMath::Clamp(Set.TrackSteerStrength, MinTrackSteerStrength, MaxTrackSteerStrength) * SpeedSteerFactor;
					const float Sgn = (TMode == 2) ? -1.0f : 1.0f;
					const float SteerSide = -SteerIn * Sgn * G.TrackSideSign;
					if (TMode == 3)
					{
						Cmd = CmdThrottle * DriveSign;
					}
					else if (TMode == 1)
					{
						Cmd = FMath::Clamp(SteerSide * K, -1.0f, 1.0f) * DriveSign;
					}
					else
					{
						const bool bNeutral = FMath::Abs(CmdThrottle) < 0.02f && BrakeAssist <= 0.0f;
						const float Diff = (bNeutral && Set.TrackPivotSteer == 0) ? 0.0f : (SteerSide * K);
						Cmd = FMath::Clamp(CmdThrottle + Diff, -1.0f, 1.0f) * DriveSign;
					}
					Cmd = FMath::Clamp(Cmd, -1.0f, 1.0f);
				}

				const FVector r = P - ComW;
				const FVector vP = V + FVector::CrossProduct(Omega, r);
				const float VLong = static_cast<float>(FVector::DotProduct(vP, d));
				const float LimitCmS = Set.MaxSpeedKmh / 3.6f * 100.0f;
				const float Pmax = FMath::Max(0.0f, Set.DrivePowerKW) * 1000.0f;
				const float Pidle = PowerIdleBaseW + PowerIdlePerKW * Pmax;
				float PdriveAvail = FMath::Clamp(Blk.InPowerW - Pidle, 0.0f, Pmax);
				// low-power creep: a starved drive still gets a small share of whatever power arrives (smooth, never dead below idle)
				if (PdriveAvail <= 0.0f && Blk.InPowerW > 0.0f && Pmax > 0.0f)
				{
					PdriveAvail = FMath::Min(Pmax, Blk.InPowerW) * 0.5f;
				}
				const float VFloor = G.bTrack ? TrackMotorSpeedFloorMS : MinMotorSpeedMS;
				// tracks deliver their rated motor torque from standstill through the whole speed range (0.5 m/s floor; the speed
				// limiter caps top speed): keeps steering / pivoting authority at 15-20 km/h with a 4 kW battery bank.
				const float VAbsM = G.bTrack ? VFloor : FMath::Max(FMath::Abs(VLong) * 0.01f, VFloor);
				// tracks: the speed limit is evaluated on the BODY forward speed, not on each track's contact speed (outer track in a
				// turn moves faster than the body and used to hit the limiter -> drive cut -> steering died at 15-20 km/h); no taper.
				const float VLongLimit = G.bTrack ? static_cast<float>(FVector::DotProduct(V, d)) : VLong;
				const bool bOverLimit = FMath::Abs(VLongLimit) > LimitCmS;
				const bool bHasGrip = Nrm > 0.05f;
				const float AbsCmd = FMath::Abs(Cmd);
				const bool bCmd = bHasGrip && !bOverLimit && AbsCmd > 1.0e-4f;

				const float FNeed = (bHasGrip && !bOverLimit) ? FMath::Min(Pmax * DriveEta / VAbsM, MuLim) * AbsCmd : 0.0f;
				// Stage 5.9.1: tracks skip the speed-limit force taper - at 15-20 km/h the limiter used to cut the drive to ~10 %, which
				// tracks: no speed-limit force taper (wheels taper smoothly over the last 15 %); over the limit all drive is cut and the
				// holding friction below brings the tank back.
				const float LimitTaper = bOverLimit ? 0.0f : (G.bTrack ? 1.0f : FMath::Clamp((LimitCmS - VLong) / FMath::Max(50.0f, 0.15f * LimitCmS), 0.0f, 1.0f));
				// never reverse thrust through the limiter when rolling forward fast in reverse gear (limit taper is symmetric on |v|)
				float FWant = (bHasGrip && !bOverLimit) ? (PdriveAvail * DriveEta / VAbsM) * AbsCmd * LimitTaper : 0.0f;
				// anti-wheelie traction cap for wheels: force <= 0.35 * static load scaled by the current supported weight fraction
				// (buoyancy / partial contact unload the wheels -> drive is scaled down too, so shallow-water driving never wheelies)
				if (!G.bTrack)
				{
					FWant = FMath::Min(FWant, WheelDriveLoadCapFactor * WheelAvgStaticN * AbsCmd * SupportFrac) * AntiWheelieScale;
				}
				else if (TrackSymNrm > 0.0f)
				{
					// tank steering boost: a differential / pivot command gets 2x motor authority (counter-rotating tracks have no
					// rolling speed, a real tank's steering gear multiplies torque), then both tracks are capped by the average load.
					FWant = FMath::Min(FWant * (1.0f + 1.6f * FMath::Abs(SteerIn)), MuLong * TrackSymNrm);
				}
				const float FdriveMag = FMath::Min(FWant, MuLim);
				const float Fdrive = (Cmd >= 0.0f) ? FdriveMag : -FdriveMag;
				float SlipFrac = 0.0f;
				if (bCmd && FWant > MuLim && MuLim > 1.0f)
				{
					SlipFrac = FMath::Clamp((FWant - MuLim) / FMath::Max(MuLim, 100.0f), 0.0f, 1.0f);
				}
				float SurfaceV = VLong;
				if (bHasGrip)
				{
					if (bCmd)
					{
						const float Vslip = FMath::Sign(Cmd) * SlipFrac * FMath::Max(FMath::Abs(VLong), 150.0f);
						if (G.bTrack)
						{
							const float BeltMag = FMath::Max(FMath::Abs(VLong) + SlipFrac * FMath::Max(FMath::Abs(VLong), 150.0f), 120.0f * AbsCmd);
							SurfaceV = FMath::Sign(Cmd) * BeltMag;
						}
						else
						{
							SurfaceV = VLong + Vslip;
						}
					}
					if (BrakeEff > 0.6f && FMath::Abs(VLong) < 60.0f)
					{
						SurfaceV = 0.0f;
					}
				}
				O.VLong = VLong;
				O.FNeedMag = FNeed;
				O.SurfaceV = SurfaceV;
				O.Slip = bHasGrip ? (G.bTrack ? FMath::Clamp(FMath::Sign(Cmd) * SlipFrac, -1.0f, 1.0f)
					: FMath::Clamp((SurfaceV - VLong) / FMath::Max(100.0f, FMath::Abs(VLong)), -1.0f, 1.0f)) : 0.0f;
				O.WheelSpeedRadS = G.bTrack ? (SurfaceV * 0.01f / TrackSprocketRadiusM) : (SurfaceV / G.R);

				if (bHasGrip)
				{
					const float HoldShareKg = FMath::Max(1.0f, G.MassShareKg);
					const FVector VPredAll = FExt * (100.0f * h / static_cast<float>(M));
					const FVector VCoMPred = V + VPredAll;
					const float VLongHold = static_cast<float>(FVector::DotProduct(VCoMPred, d));
					const float VLatHold = static_cast<float>(FVector::DotProduct(VCoMPred, s));
					const float VLatContact = static_cast<float>(FVector::DotProduct(vP + VPredAll, s));
					const bool bThrottleActive = AbsCmd >= 0.02f;
					// anti-rollover brake limiter: per-unit brake force cannot exceed 55 % of the static pitch-over limit
					// (see BrakeStabilityFactor) - hard braking on the tall rover layout slows safely instead of nose-standing.
					const float SafeBrakeN = BrakeStabilityFactor * static_cast<float>(BrakeLeverCm / HcgCm) * G.StaticLoadN;
					float Ffric = 0.0f;
					if (BrakeIn > 0.02f || BrakeAssist > 0.02f)
					{
						Ffric = -FMath::Sign(VLongHold) * FMath::Min(BrakeMuFactor * BrakeEff * MuLim, SafeBrakeN * BrakeEff);
					}
					else if (AutoHoldW > 0.001f)
					{
						Ffric = -FMath::Sign(VLongHold) * FMath::Min(FMath::Min(FMath::Abs(VLongHold) * HoldShareKg / (100.0f * h), 0.75f * MuLim), SafeBrakeN) * AutoHoldW;
					}
					else if (!bThrottleActive || bOverLimit)
					{
						Ffric = -FMath::Sign(VLongHold) * RollingResistance * Nrm;
					}
					const float HoldLong = FMath::Abs(VLongHold) * HoldShareKg / (100.0f * h);
					if (FMath::Abs(Ffric) > HoldLong)
					{
						Ffric = FMath::Sign(Ffric) * HoldLong;
					}
					if (G.bTrack && BrakeIn <= 0.02f && BrakeAssist <= 0.02f && (bThrottleActive || FMath::Abs(SteerIn) > 0.02f))
					{
						// tracks keep the grip not used by drive as a static hold: cancels the external (gravity / terrain-normal) drift
						// while driving / pivoting without ever fighting the commanded thrust; during a neutral pivot it stops the tank
						// sliding down a slope instead of turning.
						const float ResidualCap = FMath::Max(0.0f, TrackResidualHoldGrip * MuLim - FMath::Abs(Fdrive));
						const float VLongExt = static_cast<float>(FVector::DotProduct(FExt, d)) * (100.0f * h / static_cast<float>(M));
						Ffric = FMath::Clamp(Ffric - VLongExt * HoldShareKg / (100.0f * h), -ResidualCap, ResidualCap);
					}
					if (bOverLimit && FMath::Abs(Fdrive) < 1.0f)
					{
						Ffric = -FMath::Sign(VLongHold) * FMath::Min(HoldLong, FMath::Max(FMath::Abs(Ffric), 0.25f * MuLim));
					}
					// wheels keep 15 % of the longitudinal grip for lateral stability (friction ellipse): braking / driving never
					// wipes out sideways grip on a cross-slope, so the rover does not slide sideways to a stop on bumpy ground.
					const float LongLimit = G.bTrack ? MuLim : 0.85f * MuLim;
					const float FLongForce = FMath::Clamp(Fdrive + Ffric, -LongLimit, LongLimit);
					if (FLongForce != 0.0f)
					{
						const FVector Fl = d * FLongForce;
						FTotal += Fl;
						Tau += FVector::CrossProduct(r, Fl);
					}

					const float LongUse = (MuLim > 1.0e-3f) ? FMath::Clamp(FMath::Abs(FLongForce) / MuLim, 0.0f, 1.0f) : 0.0f;
					const float FlatCap = MuLatLim * FMath::Sqrt(FMath::Max(0.0f, 1.0f - LongUse * LongUse));
					const float CA = G.bTrack ? TrackCorneringStiffness : WheelCorneringStiffness;
					const float SlipAngle = FMath::Atan2(VLatContact, FMath::Max(FMath::Abs(VLong), LateralSlipRefCmS));
					const float FlatTireRaw = FMath::Clamp(-CA * SlipAngle * Nrm, -FlatCap, FlatCap);
					// skid-steer: while the driver steers, track lateral scrub resistance is released (1 - 0.94*steerWeight) so the
					// differential thrust can actually yaw the tank at speed; static CoM-level lateral hold still keeps slopes.
					const float TurnScrub = G.bTrack ? (1.0f - 0.94f * SmoothStep0159(FMath::Abs(SteerIn) / 0.2f)) : 1.0f;
					const float FlatTire = FlatTireRaw * TurnScrub;
					const float FlatStatic = FMath::Clamp(-VLatHold * HoldShareKg / (100.0f * h), -FlatCap, FlatCap);
					const float VLatAbs = FMath::Abs(VLatHold);
					float StaticW = FMath::Clamp((VLatStaticFullCmS - VLatAbs) / (VLatStaticFullCmS - VLatStaticZeroCmS), 0.0f, 1.0f);
					if (!G.bTrack)
					{
						StaticW *= FMath::Clamp((220.0f - FMath::Abs(VLong)) / 160.0f, 0.0f, 1.0f);
					}
					const float Flat = StaticW * FlatStatic + (1.0f - StaticW) * FlatTire;
					if (Flat != 0.0f)
					{
						const FVector Fl = s * Flat;
						FTotal += Fl;
						// tracks: lateral friction is distributed along the whole belt, so the fore-aft offset of the unit from the CoM
						// must not create a spurious yaw moment (it used to yaw the tank downhill on side slopes and block steering)
						const FVector rLat = G.bTrack ? (r - d * FVector::DotProduct(r, d)) : r;
						Tau += FVector::CrossProduct(rLat, Fl);
					}
				}

				// ---- water paddle thrust: submerged wheels / tracks push water even without ground contact (floating / wading).
				// Stage 5.9.1: thrust is applied at CoM height (horizontal offset of the unit from the CoM, zero vertical offset) ->
				// yaw torque for steering / differential drive, NO pitch torque (the old below-CoM application capsized the rover).
				// Wheels steer in water by a left/right paddle differential (like tracks), so a floating rover turns on the spot.
				{
					float WaterCmd = Cmd;
					if (!G.bTrack)
					{
						WaterCmd = FMath::Clamp(CmdThrottle * DriveSign - SteerIn * PaddleSteerDiff * G.TrackSideSign, -1.0f, 1.0f);
					}
					if (bWaterNow && DM != 3 && FMath::Abs(WaterCmd) > 0.02f)
					{
						const FVector UnitCentreW = S.OriginCm + R.RotateVector(G.CellCenterLocal);
						float WZ = 0.0f;
						if (WaterSurfaceAt(static_cast<float>(UnitCentreW.X), static_cast<float>(UnitCentreW.Y), WZ) && FMath::IsFinite(WZ))
						{
							const float UnitBottomLocalZ = G.bTrack ? (G.CellMinLocal.Z - Set.RideHeightBlocks * 100.0f) : (G.NeutralLocal.Z - G.R);
							const FVector UnitBottomW = S.OriginCm + R.RotateVector(FVector(G.CellCenterLocal.X, G.CellCenterLocal.Y, UnitBottomLocalZ));
							const float HeightCm = G.bTrack ? 100.0f : G.D;
							const float UnitSub = FMath::Clamp((WZ - static_cast<float>(UnitBottomW.Z)) / FMath::Max(10.0f, HeightCm), 0.0f, 1.0f);
							const float SubW = SmoothStep0159(UnitSub / 0.12f);
							if (SubW > 0.0f)
							{
								// a unit that still has ground grip mostly pushes the body, not water: 25 % paddle authority and power
								const float FreeWaterW = bHasGrip ? 0.25f : 1.0f;
								const float WaterAbsCmd = FMath::Abs(WaterCmd);
								// power request for the paddle (the power network serves RequestedPowerW; without this a floating rover
								// only asked for idle power and paddled at idle watts)
								O.PaddleReqW = FMath::Max(O.PaddleReqW, Pmax * WaterAbsCmd * SubW * FreeWaterW);
								const float PaddleAvail = FMath::Clamp(Blk.InPowerW, 0.0f, Pmax);
								const float VWaterAbsM = FMath::Max(FMath::Abs(VLong) * 0.01f, PaddleMinSpeedMS);
								float FThrust = WaterCmd * (PaddleAvail * DriveEta * PaddleEfficiency / VWaterAbsM) * SubW * FreeWaterW;
								const float FCap = PaddleMaxWeightFrac * static_cast<float>(M) * GravityMS2 * SubW * FreeWaterW;
								FThrust = FMath::Clamp(FThrust, -FCap, FCap);
								if (FMath::Abs(FThrust) > 0.01f)
								{
									const FVector RH(UnitCentreW.X - ComW.X, UnitCentreW.Y - ComW.Y, 0.0);
									const FVector Pw = ComW + RH;
									const FVector Ft = d * FThrust;
									FTotal += Ft;
									Tau += FVector::CrossProduct(Pw - ComW, Ft);
								}
								if (!bHasGrip)
								{
									const float Belt = FMath::Max(FMath::Abs(VLong) + 120.0f * WaterAbsCmd * SubW, 100.0f * WaterAbsCmd * SubW);
									const float SV = FMath::Sign(WaterCmd) * Belt;
									O.WheelSpeedRadS = G.bTrack ? (SV * 0.01f / TrackSprocketRadiusM) : (SV / G.R);
									O.SurfaceV = SV;
								}
							}
						}
					}
				}
			}

			if (Sub == 0)
			{
				const bool bInputsNeutral = FMath::Abs(ThrottleIn) < SleepInputThreshold && FMath::Abs(SteerIn) < SleepInputThreshold;
				const bool bSlowLin = V.Size() < SleepLinearSpeedCmS;
				const bool bSlowAng = OmegaDeg.Size() < SleepAngularSpeedDegS;
				const bool bPotentialRest = bSlowLin && bSlowAng && bInputsNeutral;
				const double W = M * GravityMS2;
				const double SupportTotal = FSupport + (bWaterNow ? BuoyN : 0.0);
				const bool bBalanced = FTotal.Size() < 0.03 * W && Tau.Size() < 0.03 * W * 100.0;
				// hull / water support: contact impulses balance gravity, so only the speeds need to be tiny
				const bool bHullSupported = HullContacts.Num() > 0 || (bWaterNow && BuoyN >= 0.5 * W && bBalanced);
				// braked / auto-held standstill on uneven ground: static friction forces at differently loaded wheels can leave a small
				// parasitic yaw torque (one light wheel at its grip limit; ~0.5-1 deg/s, zero linear speed) -> sleep once practically
				// still, so a parked rover never creeps around its CoM. Moving vehicles (linear speed above 1 cm/s) are unaffected.
				const bool bHeldRest = bInputsNeutral && bSlowLin && (BrakeIn > 0.1f || bAnyAutoHold59) && OmegaDeg.Size() < 4.0f;
				const bool bRestCond = (bHeldRest && (SupportTotal >= 0.6 * W || bHullSupported)) || (bPotentialRest && ((SupportTotal >= 0.6 * W && bBalanced) || bHullSupported));
				// sleep hysteresis: rest must persist ~50 ms before integration is skipped (no sleep/wake chatter at thresholds)
				if (bRestCond)
				{
					S.Vehicle.RestTimeSec += h;
					bSkipIntegration = S.Vehicle.RestTimeSec >= 0.05f;
				}
				else
				{
					S.Vehicle.RestTimeSec = FMath::Max(0.0f, S.Vehicle.RestTimeSec - 2.0f * h);
					bSkipIntegration = false;
				}
			}

			if (bSkipIntegration)
			{
				V = FVector::ZeroVector;
				Omega = FVector::ZeroVector;
				OmegaDeg = FVector::ZeroVector;
				S.LinearVelocity = V;
				S.AngularVelocity = FVector::ZeroVector;
				continue;
			}

			// ---- semi-implicit Euler: forces -> velocities
			V += (FTotal / MEff) * (100.0 * h);
			V.X *= 1.0 / (1.0 + 0.02 * h);
			V.Y *= 1.0 / (1.0 + 0.02 * h);
			if (bWaterNow && VSubM3 > 0.0)
			{
				// extra vertical (heave) damping while breaking the surface: kills the spawn-drop bobbing faster
				V.Z *= 1.0 / (1.0 + 1.5 * SubFrac * h);
				// linear (wave-making / viscous) + quadratic (bluff-body) water drag, same formulas as ExoDyn::StepDynamicPhysics
				const double SpeedMs = V.Size() * 0.01;
				if (SpeedMs > 1.0e-3)
				{
					const double FullM3 = FMath::Max(1.0e-6, static_cast<double>(S.BuoyancyVolumeCm3) * 1.0e-6);
					const double ARefM2 = FMath::Pow(FMath::Max(VSubM3, 0.02 * FullM3), 2.0 / 3.0);
					const double LCharM = FMath::Pow(FullM3, 1.0 / 3.0);
					constexpr double PureWaterDensityKgM3 = 1000.0;
					const double AWpM2 = FMath::Max(0.0, static_cast<double>(S.WaterplaneAreaCm2)) * 1.0e-4;
					const double CLin = static_cast<double>(ExoDyn::WaterHeaveDamping) * PureWaterDensityKgM3 * AWpM2 * FMath::Sqrt(GravityMS2 * FMath::Max(0.05, LCharM));
					const double DragN = VehicleWaterDragScale * (CLin * SpeedMs + 0.5 * PureWaterDensityKgM3 * ExoDyn::WaterDragCoefficient * ARefM2 * SpeedMs * SpeedMs);
					const double DVcm = FMath::Min(SpeedMs * 100.0, (DragN / MEff) * static_cast<double>(h) * 100.0);
					V -= (V / (SpeedMs * 100.0)) * DVcm;
				}
			}
			const FVector TauLocal = R.UnrotateVector(Tau);
			FVector OmegaLocal = R.UnrotateVector(Omega);
			OmegaLocal += FVector(TauLocal.X / Ixx, TauLocal.Y / Iyy, TauLocal.Z / Izz) * (100.0 * h);
			const double WaterExtraDamp = bWaterNow ? (ExoDyn::WaterAngularDamping * SubFrac) : 0.0;
			const double WaterQuadDamp = (bWaterNow && SubFrac > 0.0) ? (ExoDyn::WaterQuadraticAngularDrag * 1.5 * SubFrac * OmegaLocal.Size()) : 0.0;
			// straight-line yaw stabilizer: extra yaw damping while the steer input is neutral (tracks 3.5/s, wheels 10/s at low and
			// driving speeds alike) -> asymmetric terraces / cross-slope load split cannot rotate the vehicle (no wander / drift).
			const double WheelYawStab = FMath::Abs(SteerIn) < 0.05f ? (bAnyTrackUnit ? TrackStraightYawDamping : WheelStraightYawDamping) : 0.0;
			// near standstill with neutral steering the heading is held hard: static lateral hold forces at the contact points of a
			// cross-slope / bumpy stop have a small parasitic yaw moment (static load estimate vs actual wheel loads); this damping
			// keeps a parked braked rover from creeping around its CoM (yaw < 0.1 deg/s, no drift).
			const double LowSpeedYawHold = (FMath::Abs(SteerIn) < 0.05f && FMath::Abs(S.Vehicle.SpeedKmh) < 2.5f) ? 40.0 : 0.0;
			const double TrackYawStab = WheelYawStab + LowSpeedYawHold;
			OmegaLocal.X *= 1.0 / (1.0 + (3.0 + WaterExtraDamp + StabDampRollPitch) * h);
			OmegaLocal.Y *= 1.0 / (1.0 + (3.0 + WaterExtraDamp + StabDampRollPitch) * h);
			OmegaLocal.Z *= 1.0 / (1.0 + (YawDampingPerSec + WaterExtraDamp + WaterQuadDamp + TrackYawStab) * h);
			Omega = R.RotateVector(OmegaLocal);

			// ---- hull contact velocity solve (PGS impulses with Coulomb friction)
			if (HullContacts.Num() > 0)
			{
				auto ApplyImp = [&](const FVector& rr, const FVector& J)
				{
					V += J * (100.0 / M);
					const FVector rJl = R.UnrotateVector(FVector::CrossProduct(rr, J));
					Omega += R.RotateVector(FVector(rJl.X / Ixx, rJl.Y / Iyy, rJl.Z / Izz) * 100.0);
				};
				auto DeltaVPerJn = [&](const FVector& rr, const FVector& Nn) -> FVector
				{
					const FVector rNl = R.UnrotateVector(FVector::CrossProduct(rr, Nn));
					const FVector dOm = R.RotateVector(FVector(rNl.X / Ixx, rNl.Y / Iyy, rNl.Z / Izz) * 100.0);
					return Nn * (100.0 / M) + FVector::CrossProduct(dOm, rr);
				};
				for (int32 Iter = 0; Iter < 4; ++Iter)
				{
					for (FHullContact59& C : HullContacts)
					{
						const FVector vP = V + FVector::CrossProduct(Omega, C.R);
						const double Vn = FVector::DotProduct(vP, C.N);
						if (Vn < 0.0)
						{
							const double K = FMath::Max(1.0e-9, FVector::DotProduct(DeltaVPerJn(C.R, C.N), C.N));
							const double Jn = -Vn / K;
							ApplyImp(C.R, C.N * Jn);
							C.Jn += Jn;
						}
					}
				}
				for (int32 Iter = 0; Iter < 2; ++Iter)
				{
					for (FHullContact59& C : HullContacts)
					{
						const double MaxJt = HullFrictionMu * C.Jn;
						if (MaxJt <= 1.0e-9)
						{
							continue;
						}
						const FVector vP = V + FVector::CrossProduct(Omega, C.R);
						const FVector Vt = vP - C.N * FVector::DotProduct(vP, C.N);
						const double VtLen = Vt.Size();
						if (VtLen > 1.0e-6)
						{
							const FVector T = Vt / VtLen;
							const double K = FMath::Max(1.0e-9, FVector::DotProduct(DeltaVPerJn(C.R, T), T));
							const double Jt = FMath::Min(VtLen / K, MaxJt);
							ApplyImp(C.R, T * -Jt);
						}
					}
				}
			}

			OmegaDeg = Omega * (180.0 / PI);
			if (V.SizeSquared() > static_cast<double>(MaxSpeedCmS) * MaxSpeedCmS)
			{
				V = V.GetSafeNormal() * MaxSpeedCmS;
			}
			const double OmMag = Omega.Size();
			if (OmMag > MaxOmegaRad)
			{
				Omega *= MaxOmegaRad / OmMag;
				OmegaDeg = Omega * (180.0 / PI);
			}

			const double DTheta = Omega.Size() * h;
			if (DTheta > 1.0e-10)
			{
				const FQuat DeltaQ(Omega.GetSafeNormal(), DTheta);
				const FVector PrevOrigin = S.OriginCm;
				S.Rotation = (DeltaQ * R).GetNormalized();
				S.OriginCm = ComW + DeltaQ.RotateVector(PrevOrigin - ComW);
			}
			S.OriginCm += V * h;
			ClampTiltAboutCoM59(S, CoM);

			// hull position projection: lift the deepest penetration out along world up (no velocity change)
			if (HullContacts.Num() > 0)
			{
				const FQuat RNew = S.Rotation;
				double MaxPen = 0.0;
				for (const FHullContact59& C : HullContacts)
				{
					const FVector LocalP = R.Inverse().RotateVector(C.P) - CoM; // hull-local offset from CoM at contact time
					const FVector PwNow = S.OriginCm + RNew.RotateVector(CoM + LocalP);
					float HT = 0.0f;
					if (TerrainHeightAt(static_cast<float>(PwNow.X), static_cast<float>(PwNow.Y), HT) && FMath::IsFinite(HT))
					{
						MaxPen = FMath::Max(MaxPen, static_cast<double>(HT) - PwNow.Z);
					}
				}
				if (MaxPen > HullPosSlopCm)
				{
					S.OriginCm.Z += FMath::Min((MaxPen - HullPosSlopCm) * HullPosCorrectionFrac, static_cast<double>(HullMaxPosCorrectionCm));
				}
			}

			if (S.OriginCm.ContainsNaN() || S.Rotation.ContainsNaN() || V.ContainsNaN() || Omega.ContainsNaN())
			{
				V = FVector::ZeroVector;
				Omega = FVector::ZeroVector;
				OmegaDeg = FVector::ZeroVector;
				if (S.Rotation.ContainsNaN() || !(S.Rotation.SizeSquared() > 0.5))
				{
					S.Rotation = FQuat::Identity;
				}
				else
				{
					S.Rotation = S.Rotation.GetNormalized();
				}
			}
			S.LinearVelocity = V;
			S.AngularVelocity = Omega * (180.0 / PI);
		}

		// ---- telemetry, wheel spin, power requests + statistics
		const float Alpha = FMath::Clamp(StepDt / PowerAvgTauSec, 0.0f, 1.0f);
		float TotalPower = 0.0f, TotalAvg = 0.0f, TotalEst = 0.0f;
		TSet<int32> LiveBlocks;
		for (int32 u = 0; u < N; ++u)
		{
			FUnitGeom59& G = Units[u];
			if (!G.Def)
			{
				continue;
			}
			FExoBlockInstance& Blk = S.Blocks[G.BlockIndex];
			const FExoVehicleSettings& Set = Blk.Vehicle;
			const FUnitStepOut59& O = Out[u];
			FExoVehicleBlockState& BS = Blk.VehicleState;
			BS.TravelCm = O.Travel;
			BS.LoadN = O.Load;
			BS.Slip = O.Slip;
			BS.bContact = O.bContact ? 1 : 0;
			BS.WheelSpeedRadS = FMath::IsFinite(O.WheelSpeedRadS) ? O.WheelSpeedRadS : 0.0f;
			BS.WheelAngleRad = FMath::Clamp(BS.WheelAngleRad + BS.WheelSpeedRadS * StepDt, -1.0e6f, 1.0e6f);
			for (int32 k = 0; k < MaxTrackRollers; ++k)
			{
				BS.RollerTravelCm[k] = G.bTrack ? O.RollerTravel[k] : 0.0f;
			}
			BS.Compression = FMath::Clamp(O.Travel / FMath::Max(0.01f, G.MaxComp), 0.0f, 1.0f);

			const float Pmax = FMath::Max(0.0f, Set.DrivePowerKW) * 1000.0f;
			const float Pidle = PowerIdleBaseW + PowerIdlePerKW * Pmax;
			float Psteer = 0.0f;
			if (!G.bTrack && G.bSteerable)
			{
				Psteer = PowerSteerMaxW * FMath::Clamp(FMath::Abs(SteerIn) * 0.7f + FMath::Abs(BS.SteerDeg) / FMath::Max(1.0f, Set.MaxSteerDeg), 0.0f, 1.0f);
			}
			float Preq = 0.0f;
			float Est = 0.0f;
			if (Set.DriveMode != 3)
			{
				const float Pdrive = FMath::Clamp(FMath::Max(O.FNeedMag * FMath::Max(FMath::Abs(O.VLong) * 0.01f, MinPowerRequestSpeedMS) / DriveEta, O.PaddleReqW), 0.0f, Pmax);
				Preq = Pidle + Pdrive + Psteer;
				Est = Pmax + Pidle + ((!G.bTrack && G.bSteerable) ? PowerSteerMaxW : 0.0f);
			}
			Blk.bRequestPower = true;
			Blk.RequestedPowerW = FMath::IsFinite(Preq) ? FMath::Max(0.0f, Preq) : 0.0f;
			Blk.VehicleState.PowerW = FMath::IsFinite(Blk.InPowerW) ? FMath::Max(0.0f, Blk.InPowerW) : 0.0f;

			const float PrevAvg = S.Vehicle.AvgPowerByBlock.FindRef(G.BlockIndex);
			const float NewAvg = PrevAvg + (Blk.VehicleState.PowerW - PrevAvg) * Alpha;
			const float NewPeak = FMath::Max(S.Vehicle.PeakPowerByBlock.FindRef(G.BlockIndex), Blk.VehicleState.PowerW);
			S.Vehicle.AvgPowerByBlock.Add(G.BlockIndex, NewAvg);
			S.Vehicle.PeakPowerByBlock.Add(G.BlockIndex, NewPeak);
			S.Vehicle.EstMaxPowerByBlock.Add(G.BlockIndex, Est);
			LiveBlocks.Add(G.BlockIndex);
			TotalPower += Blk.VehicleState.PowerW;
			TotalAvg += NewAvg;
			TotalEst += Est;
		}
		for (auto It = S.Vehicle.AvgPowerByBlock.CreateIterator(); It; ++It)
		{
			if (!LiveBlocks.Contains(It.Key())) { It.RemoveCurrent(); }
		}
		for (auto It = S.Vehicle.PeakPowerByBlock.CreateIterator(); It; ++It)
		{
			if (!LiveBlocks.Contains(It.Key())) { It.RemoveCurrent(); }
		}
		for (auto It = S.Vehicle.EstMaxPowerByBlock.CreateIterator(); It; ++It)
		{
			if (!LiveBlocks.Contains(It.Key())) { It.RemoveCurrent(); }
		}
		S.Vehicle.bHasVehicleParts = true;
		S.Vehicle.bVehicleActive = true;
		S.Vehicle.UnitCount = N;
		S.Vehicle.PowerW = TotalPower;
		S.Vehicle.AvgPowerW = TotalAvg;
		S.Vehicle.PeakPowerW = FMath::Max(S.Vehicle.PeakPowerW, TotalPower);
		S.Vehicle.EstMaxPowerW = TotalEst;
		const FVector FwdWorld = S.Rotation.RotateVector(FwdLocal).GetSafeNormal();
		const float SpeedKmh = static_cast<float>(FVector::DotProduct(S.LinearVelocity, FwdWorld)) * 0.036f;
		S.Vehicle.SpeedKmh = FMath::IsFinite(SpeedKmh) ? SpeedKmh : 0.0f;

		return !S.OriginCm.Equals(OldOrigin, 0.01) || !S.Rotation.Equals(OldRotation, 1.0e-6f);
	}

	// Stage 5.9.4: rigid-circle-on-heightfield support along one rolling line (the wheel / roller contact formula used by
	// StepVehiclePhysics): the circle of radius RadiusCm touches the terrain when OutSupportCm >= H(a) - sag(a) at every
	// longitudinal offset a (|a| <= R), sag(a) = R - sqrt(R^2 - a^2); OutSupportCm = max_a (H(Centre + a*Dir) - sag(a)) is the
	// height of the circle's lowest point (reference plane) for which it just rests on the heightfield. Flat ground -> H;
	// pit of width w -> H_edge - (R - sqrt(R^2 - (w/2)^2)); w >= 2R -> the circle falls to the bottom.
	bool ComputeCircleTerrainSupportCm(float RadiusCm, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt,
		float CentreX, float CentreY, float DirX, float DirY, float& OutSupportCm)
	{
		OutSupportCm = 0.0f;
		if (!(RadiusCm > 0.0f) || !FMath::IsFinite(RadiusCm))
		{
			return false;
		}
		FVector D(DirX, DirY, 0.0);
		if (!D.Normalize())
		{
			D = FVector(1.0, 0.0, 0.0);
		}
		float HC = 0.0f;
		if (!TerrainHeightAt(CentreX, CentreY, HC) || !FMath::IsFinite(HC))
		{
			return false;
		}
		float Best = HC; // centre sample: sag(0) = 0
		for (int32 ai = 1; ai < WheelCircleOffsets59; ++ai)
		{
			const float A = FMath::Clamp(CircleSampleOffset59(WheelCircleSampleFracs59, ai, RadiusCm), -RadiusCm, RadiusCm);
			const float Sag = RadiusCm - FMath::Sqrt(FMath::Max(0.0f, RadiusCm * RadiusCm - A * A));
			float H = 0.0f;
			if (TerrainHeightAt(static_cast<float>(CentreX + D.X * A), static_cast<float>(CentreY + D.Y * A), H) && FMath::IsFinite(H))
			{
				Best = FMath::Max(Best, H - Sag);
			}
		}
		OutSupportCm = Best;
		return true;
	}
}
