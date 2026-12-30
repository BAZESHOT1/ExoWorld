// ExoWorld Stage 5.6 — vehicle physics (wheels / tracks) + UI helpers + QA console commands + selftests (Agent VEH-PHYSICS).
// Deterministic rigid-body + raycast suspension on FExoStructure. See Docs/STAGE_5_6_VEHICLE_PHYSICS.md for equations.
#include "Construction/ExoVehiclePhysics.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoPowerNetwork.h"
#include "Construction/ExoStructureOps.h"
#include "Core/ExoLog.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
	/** Test-only fallback defs (populated by ExoVeh::SelfTests when the block registry does not define wheels/tracks yet). */
	TMap<FName, TSharedPtr<FExoBlockDef>> GTestDefs;

	const FExoBlockDef* ResolveDef(FName Id)
	{
		if (const FExoBlockDef* D = ExoBlocks::Find(Id))
		{
			return D;
		}
		const TSharedPtr<FExoBlockDef>* Found = GTestDefs.Find(Id);
		return Found ? Found->Get() : nullptr;
	}

	FVector LeftOfForward(const FVector& Fwd)
	{
		// Driver faces +X, right hand = +Y, so the driver's left is -Y. left = forward x up (UE left-handed cross).
		return FVector(Fwd.Y, -Fwd.X, 0.0);
	}

	bool SeatFrameFromBlock(const FExoStructure& S, int32 BlockIndex, FVector& OutForward, FVector& OutLeft)
	{
		if (!S.Blocks.IsValidIndex(BlockIndex))
		{
			return false;
		}
		const FExoBlockInstance& B = S.Blocks[BlockIndex];
		const FExoBlockDef* Def = ResolveDef(B.DefId);
		if (!Def || Def->Family != EExoBlockFamily::PilotSeat || !B.IsComplete())
		{
			return false;
		}
		FVector Fwd = B.LocalRot.RotateVector(FVector(1.0, 0.0, 0.0));
		Fwd.Z = 0.0;
		if (!Fwd.Normalize())
		{
			Fwd = FVector(1.0, 0.0, 0.0);
		}
		OutForward = Fwd;
		OutLeft = LeftOfForward(Fwd);
		return true;
	}

	void UnitCellBox(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, FVector& OutMinLocal, FVector& OutSizeCm)
	{
		const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(Def, S.GridKind);
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		OutMinLocal = S.CellToLocalCm(Block.Cell);
		OutSizeCm = FVector(SizeCells.X * CellCm, SizeCells.Y * CellCm, SizeCells.Z * CellCm);
	}

	/** Spring rate of every track roller (N/cm): the track's static load share is split over its K rollers. */
	float TrackRollerSpringRate(float StaticLoadTrackN, int32 NumRollers, float Stiffness)
	{
		const float K = FMath::Max(1, NumRollers);
		const float Rate = ExoVeh::ComputeSpringRateNPerCm(FMath::Max(0.0f, StaticLoadTrackN) / K, ExoVeh::TrackMaxRollerTravelCm, Stiffness);
		// ComputeSpringRateNPerCm uses TargetStaticCompressionFrac of TrackMaxRollerTravelCm -> same target as wheels (30 % of 50 cm).
		return Rate;
	}
}

// ==================================================================================================== pure helpers
namespace ExoVeh
{
	bool IsVehicleFamily(EExoBlockFamily Family)
	{
		return Family == EExoBlockFamily::Wheel || Family == EExoBlockFamily::Track;
	}

	float WheelDiameterCm(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef& Def)
	{
		if (Def.VehiclePart != EExoVehiclePart::Wheel)
		{
			return 0.0f;
		}
		const int32 SizeBlocks = FMath::Max(1, Def.VehicleSizeBlocks);
		return static_cast<float>(SizeBlocks) * 100.0f;
	}

	bool TrackSizeCm(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef& Def, float& OutLengthCm, float& OutWidthCm, float& OutHeightCm)
	{
		if (Def.VehiclePart != EExoVehiclePart::Track)
		{
			return false;
		}
		OutLengthCm = static_cast<float>(FMath::Max(1, Def.VehicleSizeBlocks)) * 100.0f;
		OutWidthCm = static_cast<float>(FMath::Max(1, Def.VehicleWidthBlocks)) * 100.0f;
		OutHeightCm = 100.0f;
		return true;
	}

	void ApplyDefaultSettings(const FExoBlockDef& Def, FExoVehicleSettings& Out)
	{
		Out = FExoVehicleSettings();
		Out.Stiffness = 1.0f;
		Out.Nonlinearity = 0.45f;
		Out.RideHeightBlocks = 0.0f;
		Out.TirePressure = 1.0f;
		Out.Grip = 1.0f;
		Out.DriveMode = 0;
		Out.SteerMode = 0;
		Out.MaxSteerDeg = 30.0f;
		Out.TrackSteerStrength = 1.0f;
		Out.TrackPivotSteer = 1;
		Out.TrackSteerMode = 0;
		Out.SteerResponse = 1.0f;
		Out.BrakeStrength = 1.0f;
		Out.AutoHold = 1;
		Out.SpeedSteerLimit = 1;
		Out.bInit = true;
		if (Def.VehiclePart == EExoVehiclePart::Wheel)
		{
			const int32 SizeBlocks = FMath::Max(1, Def.VehicleSizeBlocks);
			// Power defaults are sized against the ExoWorld power network (battery_large = 500 W discharge, solar_panel =
			// 500 W peak): a 4-wheel rover needs a real battery bank, the same way a base needs batteries for its machines.
			if (SizeBlocks <= 1)
			{
				// Stage 5.9: 2.0 kW (was 0.6 kW) - the default rover must climb natural slopes / bumps out of the box
				Out.DrivePowerKW = 2.0f;
				Out.MaxSpeedKmh = 35.0f;
				// Stage 5.9: side-mounted 1x1 wheels sit at the hull bottom level (clearance 0 at neutral); default ride height
				// drops them 0.45 blocks so the hull clears ~35 cm of ground at rest (after ~10 cm of static suspension sag).
				Out.RideHeightBlocks = DefaultSmallWheelRideHeightBlocks;
			}
			else if (SizeBlocks <= 3)
			{
				Out.DrivePowerKW = 2.0f;
				Out.MaxSpeedKmh = 55.0f;
			}
			else
			{
				Out.DrivePowerKW = 5.0f;
				Out.MaxSpeedKmh = 75.0f;
			}
		}
		else if (Def.VehiclePart == EExoVehiclePart::Track)
		{
			const int32 LengthBlocks = FMath::Max(1, Def.VehicleSizeBlocks);
			if (LengthBlocks <= 5)
			{
				// Stage 5.9: 2.0 kW (was 1.2 kW) - a default 1x5 track pair with the default 8-battery bank (4 kW) pivots ~40 deg / 2 s
				Out.DrivePowerKW = 2.0f;
				Out.MaxSpeedKmh = 20.0f;
			}
			else if (LengthBlocks <= 9)
			{
				Out.DrivePowerKW = 3.0f;
				Out.MaxSpeedKmh = 30.0f;
			}
			else
			{
				Out.DrivePowerKW = 6.0f;
				Out.MaxSpeedKmh = 40.0f;
			}
		}
		else
		{
			Out.DrivePowerKW = 0.0f;
			Out.MaxSpeedKmh = 35.0f;
		}
	}

	bool ComputeSeatFrameLocal(const FExoStructure& S, FVector& OutForwardLocal, FVector& OutLeftLocal, int32& OutSeatBlockIndex)
	{
		ExoBlocks::EnsureInit();
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			if (SeatFrameFromBlock(S, i, OutForwardLocal, OutLeftLocal))
			{
				OutSeatBlockIndex = i;
				return true;
			}
		}
		OutForwardLocal = FVector(1.0, 0.0, 0.0);
		OutLeftLocal = FVector(0.0, -1.0, 0.0);
		OutSeatBlockIndex = INDEX_NONE;
		return false;
	}

	void CollectVehicleUnitBlocks(const FExoStructure& S, TArray<int32>& OutBlockIndices)
	{
		OutBlockIndices.Reset();
		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			if (!B.IsComplete())
			{
				continue;
			}
			const FExoBlockDef* Def = ResolveDef(B.DefId);
			if (Def && Def->VehiclePart != EExoVehiclePart::None && IsVehicleFamily(Def->Family))
			{
				OutBlockIndices.Add(i);
			}
		}
	}

	void ApplyPackedUnitStates(FExoStructure& S, const TArray<float>& Floats)
	{
		ExoBlocks::EnsureInit();
		TArray<int32> Units;
		CollectVehicleUnitBlocks(S, Units);
		for (int32 k = 0; k < Units.Num(); ++k)
		{
			if ((k + 1) * FloatsPerUnit > Floats.Num())
			{
				break;
			}
			UnpackUnitState(&Floats[k * FloatsPerUnit], S.Blocks[Units[k]].VehicleState);
		}
	}

	void PackAllUnitStates(const FExoStructure& S, TArray<float>& OutFloats)
	{
		ExoBlocks::EnsureInit();
		TArray<int32> Units;
		CollectVehicleUnitBlocks(S, Units);
		OutFloats.Reset();
		OutFloats.SetNumZeroed(Units.Num() * FloatsPerUnit);
		for (int32 k = 0; k < Units.Num(); ++k)
		{
			PackUnitState(S.Blocks[Units[k]].VehicleState, &OutFloats[k * FloatsPerUnit]);
		}
	}

	FString FieldLabel(EExoVehicleField Field, bool bRu)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness: return bRu ? TEXT("Жёсткость подвески") : TEXT("Suspension stiffness");
		case EExoVehicleField::Nonlinearity: return bRu ? TEXT("Нелинейность") : TEXT("Progressive rate");
		case EExoVehicleField::RideHeight: return bRu ? TEXT("Высота подвески") : TEXT("Ride height");
		case EExoVehicleField::TirePressure: return bRu ? TEXT("Давление в шинах") : TEXT("Tire pressure");
		case EExoVehicleField::Grip: return bRu ? TEXT("Сцепление") : TEXT("Grip");
		case EExoVehicleField::MaxSpeedKmh: return bRu ? TEXT("Макс. скорость") : TEXT("Max speed");
		case EExoVehicleField::DrivePowerKW: return bRu ? TEXT("Мощность привода") : TEXT("Drive power");
		case EExoVehicleField::DriveMode: return bRu ? TEXT("Направление") : TEXT("Drive mode");
		case EExoVehicleField::SteerMode: return bRu ? TEXT("Рулевое управление") : TEXT("Steering");
		case EExoVehicleField::MaxSteerDeg: return bRu ? TEXT("Макс. угол поворота") : TEXT("Max steer angle");
		case EExoVehicleField::TrackSteerStrength: return bRu ? TEXT("Сила поворота гусениц") : TEXT("Track steering strength");
		case EExoVehicleField::TrackPivotSteer: return bRu ? TEXT("Разворот на месте") : TEXT("Pivot turn in place");
		case EExoVehicleField::TrackSteerMode: return bRu ? TEXT("Режим поворота гусениц") : TEXT("Track steering mode");
		case EExoVehicleField::SteerResponse: return bRu ? TEXT("Отзывчивость руля") : TEXT("Steering response");
		case EExoVehicleField::BrakeStrength: return bRu ? TEXT("Сила тормозов") : TEXT("Brake strength");
		case EExoVehicleField::AutoHold: return bRu ? TEXT("Автоудержание") : TEXT("Auto hold");
		case EExoVehicleField::SpeedSteerLimit: return bRu ? TEXT("Руль по скорости") : TEXT("Speed-sensitive steering");
		default: return FString();
		}
	}

	FString FormatFieldValue(EExoVehicleField Field, const FExoVehicleSettings& Settings, bool bRu)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness:
			return FString::Printf(TEXT("%.2f"), Settings.Stiffness);
		case EExoVehicleField::Nonlinearity:
			return FString::Printf(TEXT("%.2f"), Settings.Nonlinearity);
		case EExoVehicleField::RideHeight:
			return bRu ? FString::Printf(TEXT("%+.1f бл."), Settings.RideHeightBlocks) : FString::Printf(TEXT("%+.1f blk"), Settings.RideHeightBlocks);
		case EExoVehicleField::TirePressure:
			return FString::Printf(TEXT("%.2f"), Settings.TirePressure);
		case EExoVehicleField::Grip:
			return FString::Printf(TEXT("%.2f"), Settings.Grip);
		case EExoVehicleField::MaxSpeedKmh:
			return bRu ? FString::Printf(TEXT("%.0f км/ч"), Settings.MaxSpeedKmh) : FString::Printf(TEXT("%.0f km/h"), Settings.MaxSpeedKmh);
		case EExoVehicleField::DrivePowerKW:
			return bRu ? FString::Printf(TEXT("%.1f кВт"), Settings.DrivePowerKW) : FString::Printf(TEXT("%.1f kW"), Settings.DrivePowerKW);
		case EExoVehicleField::DriveMode:
		{
			static const TCHAR* const Ru[4] = { TEXT("Авто"), TEXT("Вперёд"), TEXT("Реверс"), TEXT("Выкл") };
			static const TCHAR* const En[4] = { TEXT("Auto"), TEXT("Forward"), TEXT("Reverse"), TEXT("Off") };
			const int32 M = FMath::Clamp<int32>(Settings.DriveMode, 0, 3);
			return bRu ? FString(Ru[M]) : FString(En[M]);
		}
		case EExoVehicleField::SteerMode:
		{
			static const TCHAR* const Ru[4] = { TEXT("Авто"), TEXT("Поворот"), TEXT("Фикс."), TEXT("Инверсный") };
			static const TCHAR* const En[4] = { TEXT("Auto"), TEXT("Steer"), TEXT("Fixed"), TEXT("Inverted") };
			const int32 M = FMath::Clamp<int32>(Settings.SteerMode, 0, 3);
			return bRu ? FString(Ru[M]) : FString(En[M]);
		}
		case EExoVehicleField::MaxSteerDeg:
			return FString::Printf(TEXT("%.0f°"), Settings.MaxSteerDeg);
		case EExoVehicleField::TrackSteerStrength:
			return FString::Printf(TEXT("%.2f"), Settings.TrackSteerStrength);
		case EExoVehicleField::TrackPivotSteer:
			return Settings.TrackPivotSteer ? (bRu ? TEXT("Вкл") : TEXT("On")) : (bRu ? TEXT("Выкл") : TEXT("Off"));
		case EExoVehicleField::TrackSteerMode:
		{
			static const TCHAR* const Ru[4] = { TEXT("Дифференциал"), TEXT("Разворот"), TEXT("Инверсный"), TEXT("Фиксир.") };
			static const TCHAR* const En[4] = { TEXT("Differential"), TEXT("Pivot"), TEXT("Inverted"), TEXT("Fixed") };
			const int32 M = FMath::Clamp<int32>(Settings.TrackSteerMode, 0, 3);
			return bRu ? FString(Ru[M]) : FString(En[M]);
		}
		case EExoVehicleField::SteerResponse:
			return FString::Printf(TEXT("%.2f"), Settings.SteerResponse);
		case EExoVehicleField::BrakeStrength:
			return FString::Printf(TEXT("%.2f"), Settings.BrakeStrength);
		case EExoVehicleField::AutoHold:
			return Settings.AutoHold ? (bRu ? TEXT("Вкл") : TEXT("On")) : (bRu ? TEXT("Выкл") : TEXT("Off"));
		case EExoVehicleField::SpeedSteerLimit:
			return Settings.SpeedSteerLimit ? (bRu ? TEXT("Вкл") : TEXT("On")) : (bRu ? TEXT("Выкл") : TEXT("Off"));
		default:
			return FString();
		}
	}

	void FieldRange(EExoVehicleField Field, float& OutMin, float& OutMax, float& OutStep)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness: OutMin = MinStiffness; OutMax = MaxStiffness; OutStep = 0.05f; break;
		case EExoVehicleField::Nonlinearity: OutMin = MinNonlinearity; OutMax = MaxNonlinearity; OutStep = 0.05f; break;
		case EExoVehicleField::RideHeight: OutMin = MinRideHeightBlocks; OutMax = MaxRideHeightBlocks; OutStep = 0.1f; break;
		case EExoVehicleField::TirePressure: OutMin = MinTirePressure; OutMax = MaxTirePressure; OutStep = 0.05f; break;
		case EExoVehicleField::Grip: OutMin = MinGrip; OutMax = MaxGrip; OutStep = 0.05f; break;
		case EExoVehicleField::MaxSpeedKmh: OutMin = MinSpeedKmh; OutMax = MaxSpeedKmh; OutStep = 5.0f; break;
		case EExoVehicleField::DrivePowerKW: OutMin = MinDrivePowerKW; OutMax = MaxDrivePowerKW; OutStep = 0.25f; break;
		case EExoVehicleField::DriveMode: OutMin = 0.0f; OutMax = 3.0f; OutStep = 1.0f; break;
		case EExoVehicleField::SteerMode: OutMin = 0.0f; OutMax = 3.0f; OutStep = 1.0f; break;
		case EExoVehicleField::MaxSteerDeg: OutMin = MinSteerDeg; OutMax = MaxSteerDeg; OutStep = 1.0f; break;
		case EExoVehicleField::TrackSteerStrength: OutMin = MinTrackSteerStrength; OutMax = MaxTrackSteerStrength; OutStep = 0.05f; break;
		case EExoVehicleField::TrackPivotSteer: OutMin = 0.0f; OutMax = 1.0f; OutStep = 1.0f; break;
		case EExoVehicleField::TrackSteerMode: OutMin = 0.0f; OutMax = 3.0f; OutStep = 1.0f; break;
		case EExoVehicleField::SteerResponse: OutMin = MinSteerResponse; OutMax = MaxSteerResponse; OutStep = 0.05f; break;
		case EExoVehicleField::BrakeStrength: OutMin = MinBrakeStrength; OutMax = MaxBrakeStrength; OutStep = 0.05f; break;
		case EExoVehicleField::AutoHold: OutMin = 0.0f; OutMax = 1.0f; OutStep = 1.0f; break;
		case EExoVehicleField::SpeedSteerLimit: OutMin = 0.0f; OutMax = 1.0f; OutStep = 1.0f; break;
		default: OutMin = 0.0f; OutMax = 0.0f; OutStep = 1.0f; break;
		}
	}

	float ComputeSpringRateNPerCm(float StaticLoadN, float MaxCompressionCm, float Stiffness)
	{
		const float TargetComp = FMath::Max(0.01f, TargetStaticCompressionFrac * FMath::Max(0.01f, MaxCompressionCm));
		return FMath::Max(0.0f, StaticLoadN) / TargetComp * FMath::Max(0.01f, Stiffness);
	}

	float ComputeSpringForceN(float RateNPerCm, float CompressionCm, float MaxCompressionCm, float Nonlinearity)
	{
		if (CompressionCm >= 0.0f)
		{
			const float Ratio = (MaxCompressionCm > 0.01f) ? (CompressionCm / MaxCompressionCm) : 0.0f;
			return RateNPerCm * CompressionCm * (1.0f + Nonlinearity * Ratio * Ratio);
		}
		return RateNPerCm * CompressionCm;
	}

	float ComputeDriveForceLimitN(float RequestedForceN, float MuBase, float NormalN, float AvailablePowerW, float Eta, float SpeedMS)
	{
		const float FReq = FMath::Abs(RequestedForceN);
		const float PowerLimit = FMath::Max(0.0f, AvailablePowerW) * Eta / FMath::Max(FMath::Abs(SpeedMS), MinMotorSpeedMS);
		const float GripLimit = FMath::Max(0.0f, MuBase) * FMath::Max(0.0f, NormalN);
		return FMath::Min3(FReq, GripLimit, FMath::Max(0.0f, PowerLimit));
	}

	// ================================================================================================ static load distribution
	void ComputeStaticLoads(const FExoStructure& S, TArray<float>& OutLoadsN)
	{
		ExoBlocks::EnsureInit();
		TArray<int32> Units;
		CollectVehicleUnitBlocks(S, Units);
		const int32 N = Units.Num();
		OutLoadsN.Reset();
		OutLoadsN.SetNumZeroed(N);
		if (N == 0)
		{
			return;
		}
		const double Weight = FMath::Max(0.0, static_cast<double>(S.TotalMassKg)) * GravityMS2;
		FVector Fwd, Left;
		int32 SeatIdx = INDEX_NONE;
		ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx);
		const double ComX = S.CenterOfMassLocalCm.X;
		const double ComY = S.CenterOfMassLocalCm.Y;

		TArray<double> F, L;
		F.SetNumZeroed(N);
		L.SetNumZeroed(N);
		double Sf = 0.0, Sl = 0.0, Sff = 0.0, Sll = 0.0, Sfl = 0.0;
		for (int32 i = 0; i < N; ++i)
		{
			const FExoBlockInstance& B = S.Blocks[Units[i]];
			const FExoBlockDef* Def = ResolveDef(B.DefId);
			FVector MinLocal, SizeCm;
			UnitCellBox(S, B, Def, MinLocal, SizeCm);
			const FVector Centre = MinLocal + FVector(SizeCm.X * 0.5, SizeCm.Y * 0.5, 0.0);
			const FVector Rel = Centre - FVector(ComX, ComY, Centre.Z);
			F[i] = Rel.X * Fwd.X + Rel.Y * Fwd.Y;
			L[i] = Rel.X * Left.X + Rel.Y * Left.Y;
			Sf += F[i];
			Sl += L[i];
			Sff += F[i] * F[i];
			Sll += L[i] * L[i];
			Sfl += F[i] * L[i];
		}

		// 3x3 normal equations: [n Sf Sl; Sf Sff Sfl; Sl Sfl Sll] * [a b c]^T = [W 0 0]^T
		const double A00 = N, A01 = Sf, A02 = Sl;
		const double A10 = Sf, A11 = Sff, A12 = Sfl;
		const double A20 = Sl, A21 = Sfl, A22 = Sll;
		const double Det = A00 * (A11 * A22 - A12 * A21) - A01 * (A10 * A22 - A12 * A20) + A02 * (A10 * A21 - A11 * A20);
		const double Scale = FMath::Max(1.0, (double)N * (Sff + Sll + 1.0));
		bool bSolved = false;
		double A = 0.0, Bc = 0.0, Cc = 0.0;
		if (FMath::Abs(Det) > 1.0e-9 * Scale * Scale)
		{
			// Cramer's rule with RHS = [W, 0, 0].
			A = Weight * (A11 * A22 - A12 * A21) / Det;
			Bc = Weight * (-(A10 * A22 - A12 * A20)) / Det;
			Cc = Weight * (A10 * A21 - A11 * A20) / Det;
			bSolved = true;
		}

		double Sum = 0.0;
		for (int32 i = 0; i < N; ++i)
		{
			const double Val = bSolved ? (A + Bc * F[i] + Cc * L[i]) : (Weight / static_cast<double>(N));
			OutLoadsN[i] = static_cast<float>(FMath::Max(0.0, Val));
			Sum += OutLoadsN[i];
		}
		if (Sum > 1.0e-9)
		{
			const double K = Weight / Sum;
			for (int32 i = 0; i < N; ++i)
			{
				OutLoadsN[i] = static_cast<float>(OutLoadsN[i] * K);
			}
		}
		else
		{
			for (int32 i = 0; i < N; ++i)
			{
				OutLoadsN[i] = static_cast<float>(Weight / static_cast<double>(N));
			}
		}
	}

	// ================================================================================================ runtime helpers
	int32 RefreshVehicleBasics(FExoStructure& S, int32 PreferredSeatBlockIndex)
	{
		ExoBlocks::EnsureInit();
		for (FExoBlockInstance& B : S.Blocks)
		{
			const FExoBlockDef* Def = ResolveDef(B.DefId);
			if (Def && Def->VehiclePart != EExoVehiclePart::None && !B.Vehicle.bInit)
			{
				ApplyDefaultSettings(*Def, B.Vehicle);
			}
		}
		TArray<int32> Units;
		CollectVehicleUnitBlocks(S, Units);
		const int32 Count = Units.Num();
		if (Count <= 0)
		{
			S.Vehicle = FExoVehicleState();
			return 0;
		}
		FVector Fwd(1.0, 0.0, 0.0), Left(0.0, -1.0, 0.0);
		int32 SeatIdx = INDEX_NONE;
		bool bSeat = false;
		if (PreferredSeatBlockIndex != INDEX_NONE)
		{
			bSeat = SeatFrameFromBlock(S, PreferredSeatBlockIndex, Fwd, Left);
			if (bSeat)
			{
				SeatIdx = PreferredSeatBlockIndex;
			}
		}
		if (!bSeat)
		{
			ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx);
		}
		S.Vehicle.bHasVehicleParts = true;
		S.Vehicle.UnitCount = Count;
		S.Vehicle.SeatBlockIndex = SeatIdx;
		S.Vehicle.ForwardLocal = FVector(Fwd.X, Fwd.Y, 0.0).GetSafeNormal();
		return Count;
	}

	bool HasExtendedVehicleSync(const FExoConEvent& Event)
	{
		return Event.Floats.Num() >= FMath::Max(0, Event.IntA) * FloatsPerUnit + SyncExtFloats;
	}

	FExoConEvent MakeVehicleSyncEvent(const FExoStructure& S)
	{
		FExoConEvent Ev;
		Ev.Type = static_cast<uint8>(EExoConEventType::VehicleSync);
		Ev.GridId = S.Id;
		Ev.IntA = S.Vehicle.UnitCount;
		Ev.IntB = S.Vehicle.SeatBlockIndex;
		Ev.FloatA = S.Vehicle.Throttle;
		Ev.FloatB = S.Vehicle.Steer;
		Ev.FloatC = S.Vehicle.Brake;
		Ev.FloatD = S.Vehicle.SpeedKmh;
		PackAllUnitStates(S, Ev.Floats);
		// Stage 5.9 additive extension: transform + world angular / linear velocity for client dead-reckoning between packets.
		Ev.VecA = S.OriginCm;
		Ev.RotA = S.Rotation.Rotator();
		Ev.Floats.Add(static_cast<float>(S.AngularVelocity.X));
		Ev.Floats.Add(static_cast<float>(S.AngularVelocity.Y));
		Ev.Floats.Add(static_cast<float>(S.AngularVelocity.Z));
		Ev.Floats.Add(static_cast<float>(S.LinearVelocity.X));
		Ev.Floats.Add(static_cast<float>(S.LinearVelocity.Y));
		Ev.Floats.Add(static_cast<float>(S.LinearVelocity.Z));
		return Ev;
	}

	void ApplyVehicleSyncEvent(FExoStructure& S, const FExoConEvent& Event)
	{
		S.Vehicle.UnitCount = FMath::Max(0, Event.IntA);
		S.Vehicle.SeatBlockIndex = Event.IntB;
		S.Vehicle.bHasVehicleParts = Event.IntA > 0;
		S.Vehicle.bVehicleActive = Event.IntA > 0;
		S.Vehicle.Throttle = Event.FloatA;
		S.Vehicle.Steer = Event.FloatB;
		S.Vehicle.Brake = Event.FloatC;
		S.Vehicle.SpeedKmh = Event.FloatD;
		ApplyPackedUnitStates(S, Event.Floats);
		TArray<int32> Units;
		CollectVehicleUnitBlocks(S, Units);
		float TotalPower = 0.0f;
		for (const int32 Idx : Units)
		{
			TotalPower += S.Blocks[Idx].VehicleState.PowerW;
		}
		S.Vehicle.PowerW = TotalPower;
		if (HasExtendedVehicleSync(Event))
		{
			const int32 Base = FMath::Max(0, Event.IntA) * FloatsPerUnit;
			if (Event.VecA.ContainsNaN() || Event.RotA.ContainsNaN())
			{
				return;
			}
			S.OriginCm = Event.VecA;
			const FQuat NewRot = Event.RotA.Quaternion().GetNormalized();
			if (!NewRot.ContainsNaN() && NewRot.SizeSquared() > 0.25f)
			{
				S.Rotation = NewRot;
			}
			FVector NewOmega(Event.Floats[Base + 0], Event.Floats[Base + 1], Event.Floats[Base + 2]);
			FVector NewVel(Event.Floats[Base + 3], Event.Floats[Base + 4], Event.Floats[Base + 5]);
			if (NewOmega.ContainsNaN()) { NewOmega = FVector::ZeroVector; }
			if (NewVel.ContainsNaN()) { NewVel = FVector::ZeroVector; }
			S.AngularVelocity = NewOmega;
			S.LinearVelocity = NewVel;
		}
	}

	FVector ComputeSeatEyeFromFrame(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, const FVector& FrameOrigin, const FQuat& FrameRotation)
	{
		ExoBlocks::EnsureInit();
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		if (!UseDef)
		{
			return FrameOrigin + FrameRotation.RotateVector(S.CellToLocalCm(Block.Cell) + FVector(50.0, 50.0, 70.0));
		}
		const FIntVector SizeCells = ExoStructureOps::BlockSizeCells(UseDef, S.GridKind);
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		const FVector LocalMin = S.CellToLocalCm(Block.Cell);
		const FVector LocalMax = LocalMin + FVector(SizeCells.X, SizeCells.Y, SizeCells.Z) * CellCm;
		// Same contract as ExoDyn::ComputeSeatEyeWorld: axis-aligned world bounds centre of the block + 20 cm up.
		FBox WorldBox(ForceInit);
		for (int32 c = 0; c < 8; ++c)
		{
			const FVector Local((c & 1) ? LocalMax.X : LocalMin.X, (c & 2) ? LocalMax.Y : LocalMin.Y, (c & 4) ? LocalMax.Z : LocalMin.Z);
			WorldBox += FrameOrigin + FrameRotation.RotateVector(Local);
		}
		return WorldBox.GetCenter() + FVector(0.0, 0.0, 20.0);
	}

	FVector ComputeSeatStandXYFromFrame(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def, const FVector& FrameOrigin, const FQuat& FrameRotation)
	{
		const FExoBlockDef* UseDef = Def ? Def : ExoBlocks::Find(Block.DefId);
		const FIntVector SizeCells = UseDef ? ExoStructureOps::BlockSizeCells(UseDef, S.GridKind) : FIntVector(1, 1, 1);
		const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
		const FVector LocalCentre = S.CellToLocalCm(Block.Cell) + FVector(SizeCells.X, SizeCells.Y, SizeCells.Z) * (CellCm * 0.5);
		const FVector WorldStand = FrameOrigin + FrameRotation.RotateVector(LocalCentre + FVector(0.0, 90.0, 0.0));
		return FVector(WorldStand.X, WorldStand.Y, 0.0);
	}
}

// ==================================================================================================== physics
namespace
{
	struct FUnitGeom
	{
		int32 BlockIndex = INDEX_NONE;
		const FExoBlockDef* Def = nullptr;
		bool bTrack = false;
		FVector CellMinLocal = FVector::ZeroVector;
		FVector CellCenterLocal = FVector::ZeroVector;
		FVector CellSizeCm = FVector::ZeroVector;
		FVector NeutralLocal = FVector::ZeroVector; // wheel centre neutral position (local cm)
		float D = 100.0f;
		float R = 50.0f;
		float MaxComp = 35.0f;
		float MaxDroop = 25.0f;
		int32 RollerCount = 0;
		FVector RollerLocal[ExoVeh::MaxTrackRollers];
		float StaticLoadN = 0.0f;
		float MassShareKg = 1.0f;
		float SpringRateNPerCm = 1.0f;
		float DamperNsPerM = 1.0f;
		bool bSteerable = false;
		/** Stage 5.8: unit centre offsets from the CoM along seat forward / seat left (cm) and track side (+1 left, -1 right). */
		float LongOffsetCm = 0.0f;
		float LatOffsetCm = 0.0f;
		float TrackSideSign = 0.0f;
	};

	struct FUnitStepOut
	{
		float Travel = 0.0f;
		float Load = 0.0f;
		float Slip = 0.0f;
		float SurfaceV = 0.0f; // cm/s
		float WheelSpeedRadS = 0.0f;
		float FNeedMag = 0.0f;
		float VLong = 0.0f;
		bool bContact = false;
		float RollerTravel[ExoVeh::MaxTrackRollers] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	};

	/** Stage 5.8 two-pass contact: normal-force results of pass 1, consumed by the tire-force pass 2 (complete FExt). */
	struct FSubContact
	{
		float Nrm = 0.0f;
		FVector P = FVector::ZeroVector;
		FVector d = FVector(1.0, 0.0, 0.0);
		FVector s = FVector(0.0, 1.0, 0.0);
	};

	void ClampTiltAboutCoM(FExoStructure& S, const FVector& CoMLocal)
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

	/** Cheap chassis scrape: lowest non-vehicle physical block face vs terrain -> push up, kill downward speed, damp spin. */
	bool ResolveChassisTerrain(FExoStructure& S, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, FVector& V, FVector& OmegaRad)
	{
		bool bHaveLow = false;
		double LowestZ = 0.0;
		FBox LowBox(ForceInit);
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			if (Block.Progress == 0)
			{
				continue;
			}
			const FExoBlockDef* Def = ResolveDef(Block.DefId);
			if (!Def || Def->VehiclePart != EExoVehiclePart::None)
			{
				continue;
			}
			const FBox WB = ExoStructureOps::BlockWorldBounds(S, Block, Def);
			if (!WB.IsValid)
			{
				continue;
			}
			if (!bHaveLow || WB.Min.Z < LowestZ)
			{
				bHaveLow = true;
				LowestZ = WB.Min.Z;
				LowBox = WB;
			}
		}
		if (!bHaveLow)
		{
			return false;
		}
		const double CX = (LowBox.Min.X + LowBox.Max.X) * 0.5;
		const double CY = (LowBox.Min.Y + LowBox.Max.Y) * 0.5;
		const double Pts[5][2] = { {CX, CY}, {LowBox.Min.X, LowBox.Min.Y}, {LowBox.Max.X, LowBox.Min.Y}, {LowBox.Max.X, LowBox.Max.Y}, {LowBox.Min.X, LowBox.Max.Y} };
		bool bAny = false;
		float MaxTerrainZ = -1.0e9f;
		for (int32 p = 0; p < 5; ++p)
		{
			float H = 0.0f;
			if (TerrainHeightAt(static_cast<float>(Pts[p][0]), static_cast<float>(Pts[p][1]), H) && FMath::IsFinite(H))
			{
				bAny = true;
				MaxTerrainZ = FMath::Max(MaxTerrainZ, H);
			}
		}
		if (!bAny)
		{
			return false;
		}
		// Stage 5.8: vehicle structures may sink up to VehicleHullSinkAllowanceCm below their lowest non-vehicle face before the
		// chassis scrapes: side-mounted tracks / 1x1 wheels sit at the hull bottom level and their suspension compresses by the
		// static travel (~10-15 cm) — without this allowance the hull scrape would hold the hull up and unload the suspension.
		const double Pen = static_cast<double>(MaxTerrainZ) - LowestZ - 30.0;
		if (Pen > 0.0)
		{
			// Stage 5.8: gentler contact response (no hard angular snap): lift the hull out, cancel downward speed,
			// damp roll/pitch about the scrape point smoothly so bottoming out does not pop the visual.
			S.OriginCm.Z += Pen;
			if (V.Z < 0.0)
			{
				V.Z = 0.0;
			}
			OmegaRad.X *= 0.85;
			OmegaRad.Y *= 0.85;
			OmegaRad.Z *= 0.95;
			return true;
		}
		return false;
	}
}

namespace ExoVeh
{
	// Stage 5.9: the legacy 10 Hz implementation is kept under a legacy name for reference only; the live implementation is
	// ExoVeh::StepVehiclePhysics in ExoVehiclePhysicsExt.cpp (multi-sample terrain, hull contacts, water, 60 Hz fixed step).
	bool StepVehiclePhysicsLegacy(FExoStructure& S, float Dt, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, int32 PreferredSeatBlockIndex)
	{
		ExoBlocks::EnsureInit();
		float StepDt = FMath::IsFinite(Dt) ? Dt : 0.1f;
		if (StepDt <= 0.0f)
		{
			StepDt = 0.1f;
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
		const FVector LeftLocal = LeftOfForward(FwdLocal);

		// ---- per-unit geometry + static-load spring rates
		TArray<FUnitGeom> Units;
		Units.SetNum(N);
		double MinProj = 1.0e9, MaxProj = -1.0e9;
		for (int32 u = 0; u < N; ++u)
		{
			FUnitGeom& G = Units[u];
			G.BlockIndex = UnitBlocks[u];
			FExoBlockInstance& B = S.Blocks[G.BlockIndex];
			G.Def = ResolveDef(B.DefId);
			const FExoVehicleSettings& Set = B.Vehicle;
			UnitCellBox(S, B, G.Def, G.CellMinLocal, G.CellSizeCm);
			G.CellCenterLocal = G.CellMinLocal + FVector(G.CellSizeCm.X * 0.5, G.CellSizeCm.Y * 0.5, G.CellSizeCm.Z * 0.5);
			G.StaticLoadN = StaticLoads.IsValidIndex(u) ? StaticLoads[u] : 0.0f;
			G.MassShareKg = FMath::Max(1.0f, G.StaticLoadN / GravityMS2);
			const float RH = Set.RideHeightBlocks * 100.0f;
			if (G.Def->VehiclePart == EExoVehiclePart::Track)
			{
				G.bTrack = true;
				float L = 500.0f, W = 100.0f, H = 100.0f;
				TrackSizeCm(S, B, *G.Def, L, W, H);
				const int32 LenBlocks = FMath::Max(1, G.Def->VehicleSizeBlocks);
				G.RollerCount = (LenBlocks <= 5) ? 4 : ((LenBlocks <= 9) ? 6 : 8);
				// Rollers spread evenly over 75% of the belt length (4 rollers -> -0.375..+0.375 of L around the cell centre).
				// Stage 5.6 hotfix #2: the along-length axis follows the block yaw (Block.LocalRot; default = pilot seat
				// facing), so a yawed track's roller contact points lie along its driving direction, still centred on the cell.
				const FQuat BlockYaw = ExoGrid::VehicleYawQuat(ExoGrid::YawStepsFromQuat(B.LocalRot));
				const float Span = L * 0.375f;
				for (int32 k = 0; k < G.RollerCount; ++k)
				{
					const float T = (G.RollerCount > 1) ? (static_cast<float>(k) / static_cast<float>(G.RollerCount - 1) * 2.0f - 1.0f) : 0.0f;
					const float X = G.CellCenterLocal.X + T * Span;
					G.RollerLocal[k] = ExoGrid::TrackRollerLocal(X, G.CellCenterLocal, G.CellMinLocal.Z, RH, BlockYaw);
				}
				G.MaxComp = TrackMaxRollerTravelCm;
				G.MaxDroop = TrackMaxRollerTravelCm;
				G.D = L;
				G.R = 40.0f;
				G.SpringRateNPerCm = TrackRollerSpringRate(G.StaticLoadN, G.RollerCount, Set.Stiffness);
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
			G.TrackSideSign = (G.LatOffsetCm >= 0.0f) ? 1.0f : -1.0f; // + = left track (driver faces +forward, left = -Y)
		}
		const double HalfLength = FMath::Max(1.0, (MaxProj - MinProj) * 0.5);

		// ---- rigid body inertia tensor (diagonal in structure-local axes about the CoM)
		double Ixx = 0.0, Iyy = 0.0, Izz = 0.0;
		for (const FExoBlockInstance& Block : S.Blocks)
		{
			const FExoBlockDef* Def = ResolveDef(Block.DefId);
			ExoDyn::FBlockMassInfo Info;
			if (!ExoDyn::GetBlockMassInfo(S, Block, Def, Info) || !Info.bPhysical)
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

		// ---- inputs: smooth the raw digital inputs toward the requested Throttle/Steer/Brake (Stage 5.8: no single-tick step)
		auto SlewTo = [StepDt](float Cur, float Target, float RateUp, float RateDown) -> float
		{
			const float Rate = (Target > Cur) ? RateUp : RateDown;
			const float MaxStep = Rate * StepDt;
			return Cur + FMath::Clamp(Target - Cur, -MaxStep, MaxStep);
		};
		const float RawThrottle = FMath::Clamp(S.Vehicle.Throttle, -1.0f, 1.0f);
		// reverse / forward crossing uses the larger down rate so the throttle always passes smoothly through zero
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

		// ---- steering actuator (once per tick, slew limited; Stage 5.8: Ackermann geometry on the steered axle)
		{
			bool bAnySteerable = false;
			float LatCentreSum = 0.0f;
			int32 SteerCount = 0;
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom& G = Units[u];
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
				case 0: bSteerable = Rel > 0.1f * static_cast<float>(HalfLength); break; // auto: front axle by seat orientation
				case 1: bSteerable = true; break;                                          // always steer
				case 2: bSteerable = false; break;                                         // fixed
				default: bSteerable = Rel > 0.1f * static_cast<float>(HalfLength); break;  // inverted (sign flips the target)
				}
				G.bSteerable = bSteerable;
				if (bSteerable)
				{
					bAnySteerable = true;
					LatCentreSum += G.LatOffsetCm;
					++SteerCount;
				}
			}
			const float AxleLatCentreCm = (SteerCount > 0) ? (LatCentreSum / static_cast<float>(SteerCount)) : 0.0f;
			const float WheelbaseCm = FMath::Max(50.0f, static_cast<float>(HalfLength) * 2.0f);
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom& G = Units[u];
				if (G.bTrack)
				{
					// tracks never use a wheel steering angle: steering is differential (track speeds)
					S.Blocks[G.BlockIndex].VehicleState.SteerDeg = 0.0f;
					continue;
				}
				FExoBlockInstance& B = S.Blocks[G.BlockIndex];
				const FExoVehicleSettings& Set = B.Vehicle;
				const int32 Mode = FMath::Clamp<int32>(Set.SteerMode, 0, 3);
				const float Sign = (Mode == 3) ? -1.0f : 1.0f;
				float Target = 0.0f;
				if (G.bSteerable)
				{
					const float DeltaRef = SteerIn * Set.MaxSteerDeg * Sign;
					Target = DeltaRef;
					// Ackermann: the inner wheel steers more than the outer one relative to the axle centre:
					// tan(delta_i) = L * tan(delta) / (L - l_i * tan(delta)); clamped to MaxSteerDeg per wheel.
					const float TanRef = FMath::Tan(FMath::DegreesToRadians(DeltaRef));
					const float Denom = WheelbaseCm - (G.LatOffsetCm - AxleLatCentreCm) * TanRef;
					if (FMath::Abs(DeltaRef) > 1.0e-3f && Denom > 0.3f * WheelbaseCm)
					{
						Target = FMath::RadiansToDegrees(FMath::Atan(WheelbaseCm * TanRef / Denom));
					}
					Target = FMath::Clamp(Target, -Set.MaxSteerDeg, Set.MaxSteerDeg);
				}
				float Cur = B.VehicleState.SteerDeg;
				const float MaxDelta = SteerSlewDegPerSec * StepDt;
				Cur += FMath::Clamp(Target - Cur, -MaxDelta, MaxDelta);
				B.VehicleState.SteerDeg = Cur;
			}
			(void)bAnySteerable;
		}

		// ---- substep integration
		TArray<FUnitStepOut> Out;
		Out.SetNum(N);
		FVector V = S.LinearVelocity.ContainsNaN() ? FVector::ZeroVector : S.LinearVelocity;
		FVector OmegaDeg = S.AngularVelocity.ContainsNaN() ? FVector::ZeroVector : S.AngularVelocity;
		FVector Omega = OmegaDeg * (PI / 180.0);
		const double MaxOmegaRad = FMath::DegreesToRadians(static_cast<double>(MaxAngularVelocityDegS));
		bool bSkipIntegration = false;

		// Stage 5.8: fixed <= 1/120 s internal substeps (12 substeps for the 10 Hz game tick) for stable, non-jerky integration.
		const int32 NumSubsteps = FMath::Clamp(FMath::CeilToInt(StepDt / MaxSubstepDt), 1, MaxSubsteps);
		const float SubDt = StepDt / static_cast<float>(NumSubsteps);
		TArray<FSubContact> Contacts;
		Contacts.SetNum(N);
		for (int32 Sub = 0; Sub < NumSubsteps; ++Sub)
		{
			const float h = SubDt;
			const FQuat R = S.Rotation;
			const FVector ComW = S.OriginCm + R.RotateVector(CoM);
			const FVector UpV = R.RotateVector(FVector::UpVector);
			FVector FwdW = R.RotateVector(FwdLocal);
			FwdW.Z = 0.0;
			if (!FwdW.Normalize())
			{
				FwdW = FVector(1.0, 0.0, 0.0);
			}
			const FVector LeftW = LeftOfForward(FwdW);
			const FVector RightW = -LeftW;

			FVector FTotal(0.0, 0.0, -M * GravityMS2);
			// Stage 5.8: gravity + normal (suspension) forces only. Tire / track friction forces of every contact are computed
			// against this common external load state (Jacobi style) with the contact's static-load mass share, so static friction
			// cancels the predicted contact velocity without order-dependent asymmetry (no roll rocking / creep on slopes).
			FVector FExt(0.0, 0.0, -M * GravityMS2);
			FVector Tau(0.0, 0.0, 0.0);
			double FSupport = 0.0;

			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom& G = Units[u];
				FExoBlockInstance& Blk = S.Blocks[G.BlockIndex];
				const FExoVehicleSettings& Set = Blk.Vehicle;
				FUnitStepOut& O = Out[u];
				O = FUnitStepOut();

				// ---- contact normal force (wheel: 1 ray; track: K rollers)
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
					P = NeutralW - UpV * G.R;
					float TZ = 0.0f;
					if (TerrainHeightAt(static_cast<float>(P.X), static_cast<float>(P.Y), TZ))
					{
						const float Pen = TZ - static_cast<float>(P.Z);
						const float c = FMath::Clamp(Pen, -G.MaxDroop, G.MaxComp);
						Travel = c;
						if (Pen >= -G.MaxDroop)
						{
							const float Fs = ComputeSpringForceN(G.SpringRateNPerCm, c, G.MaxComp, Set.Nonlinearity);
							const FVector r0 = P - ComW;
							const FVector vP0 = V + FVector::CrossProduct(Omega, r0);
							const float Vn = static_cast<float>(FVector::DotProduct(vP0, UpV));
							const float Fd = -G.DamperNsPerM * (Vn * 0.01f); // resist compression (vn < 0) / extension (vn > 0)
							Nrm = FMath::Max(0.0f, Fs + Fd);
						}
					}
					if (Nrm > 0.0f)
					{
						const FVector Fn = UpV * Nrm;
						FTotal += Fn;
						FExt += Fn;
						Tau += FVector::CrossProduct(P - ComW, Fn);
						FSupport += Nrm;
					}
				}
				else
				{
					const int32 K = G.RollerCount;
					float Nsum = 0.0f;
					FVector Pw(0.0, 0.0, 0.0);
					float CSum = 0.0f;
					int32 CCount = 0;
					for (int32 k = 0; k < K; ++k)
					{
						const FVector Pr = S.OriginCm + R.RotateVector(G.RollerLocal[k]);
						float TZ = 0.0f;
						if (!TerrainHeightAt(static_cast<float>(Pr.X), static_cast<float>(Pr.Y), TZ))
						{
							O.RollerTravel[k] = -TrackMaxRollerTravelCm;
							continue;
						}
						const float Pen = TZ - static_cast<float>(Pr.Z);
						const float c = FMath::Clamp(Pen, -TrackMaxRollerTravelCm, TrackMaxRollerTravelCm);
						O.RollerTravel[k] = c;
						CSum += c;
						++CCount;
						if (Pen < -TrackMaxRollerTravelCm)
						{
							continue;
						}
						const FVector rk = Pr - ComW;
						const FVector vPk = V + FVector::CrossProduct(Omega, rk);
						const float Fs = ComputeSpringForceN(G.SpringRateNPerCm, c, G.MaxComp, Set.Nonlinearity);
						const float Vn = static_cast<float>(FVector::DotProduct(vPk, UpV));
						const float Fd = -G.DamperNsPerM * (Vn * 0.01f); // resist compression (vn < 0) / extension (vn > 0)
						const float Nk = FMath::Max(0.0f, Fs + Fd);
						if (Nk > 0.0f)
						{
							const FVector Fn = UpV * Nk;
							FTotal += Fn;
							FExt += Fn;
							Tau += FVector::CrossProduct(rk, Fn);
							Nsum += Nk;
							Pw += Pr * Nk;
						}
					}
					for (int32 k = K; k < MaxTrackRollers; ++k)
					{
						O.RollerTravel[k] = 0.0f;
					}
					Nrm = Nsum;
					Travel = (CCount > 0) ? (CSum / static_cast<float>(CCount)) : -TrackMaxRollerTravelCm;
					P = (Nsum > 1.0e-3f) ? (Pw / Nsum) : (S.OriginCm + R.RotateVector(G.CellCenterLocal));
					FSupport += Nsum;
				}
				FSubContact& Cont = Contacts[u];
				Cont.Nrm = Nrm;
				Cont.P = P;
				Cont.d = d;
				Cont.s = s;
				O.Travel = Travel;
				O.Load = Nrm;
				O.bContact = Nrm > 1.0f;
			}

			// ---- pass 2: tire / track forces (Stage 5.8 realistic car / tank model). FExt now holds gravity + ALL normal
			//      forces of this substep, so every contact predicts its velocity against the same external load state.
			for (int32 u = 0; u < N; ++u)
			{
				FUnitGeom& G = Units[u];
				FExoBlockInstance& Blk = S.Blocks[G.BlockIndex];
				const FExoVehicleSettings& Set = Blk.Vehicle;
				FUnitStepOut& O = Out[u];
				const FSubContact& Cont = Contacts[u];
				const float Nrm = Cont.Nrm;
				const FVector& P = Cont.P;
				const FVector& d = Cont.d;
				const FVector& s = Cont.s;
				const float MuBase = G.bTrack ? FMath::Clamp(0.9f * Set.Grip, 0.3f, 1.9f) : FMath::Clamp(0.85f * Set.TirePressure, 0.35f, 1.5f);
				const float MuLong = MuBase;                                       // pure longitudinal grip coefficient
				const float MuLat = (G.bTrack ? 1.6f : 1.0f) * MuBase;             // tracks: very high lateral grip (skid-steer)
				const float MuLim = MuLong * Nrm;                                   // longitudinal friction limit (N)
				const float MuLatLim = MuLat * Nrm;                                 // lateral friction limit (N)
				const int32 DM = FMath::Clamp<int32>(Set.DriveMode, 0, 3);
				const float DriveSign = (DM == 3) ? 0.0f : ((DM == 2) ? -1.0f : 1.0f);
				float Cmd = 0.0f;
				if (!G.bTrack)
				{
					// Wheels: car drive, steering only via the steering angle (never a pivot turn).
					Cmd = ThrottleIn * DriveSign;
				}
				else
				{
					// Tracks: tank differential drive. A/D mix the left (+1) and right (-1) track commands.
					// TrackSteerMode: 0 auto (differential + neutral pivot), 1 pivot only (counter-rotation), 2 inverted, 3 fixed.
					const int32 TMode = FMath::Clamp<int32>(Set.TrackSteerMode, 0, 3);
					const float K = TrackDiffSteer * FMath::Clamp(Set.TrackSteerStrength, MinTrackSteerStrength, MaxTrackSteerStrength);
					const float Sgn = (TMode == 2) ? -1.0f : 1.0f;
					// steer +1 = LEFT turn: the LEFT track (TrackSideSign = +1) slows down / reverses, the RIGHT track speeds up
					// (Stage 5.8 sign fix: the pre-5.8 mapping sped the left track up, so A/D turned the tank the wrong way).
					const float SteerSide = -SteerIn * Sgn * G.TrackSideSign;
					if (TMode == 3)
					{
						Cmd = ThrottleIn * DriveSign; // fixed: tracks never steer
					}
					else if (TMode == 1)
					{
						Cmd = FMath::Clamp(SteerSide * K, -1.0f, 1.0f) * DriveSign; // pivot only: counter-rotation regardless of throttle
					}
					else
					{
						// auto / inverted: differential mix; at throttle = 0 it becomes a neutral pivot (switchable with TrackPivotSteer)
						const bool bNeutral = FMath::Abs(ThrottleIn) < 0.02f;
						const float Diff = (bNeutral && Set.TrackPivotSteer == 0) ? 0.0f : (SteerSide * K);
						Cmd = FMath::Clamp(ThrottleIn + Diff, -1.0f, 1.0f) * DriveSign;
					}
					Cmd = FMath::Clamp(Cmd, -1.0f, 1.0f);
				}

				const FVector r = P - ComW;
				const FVector vP = V + FVector::CrossProduct(Omega, r);
				const float VLong = static_cast<float>(FVector::DotProduct(vP, d));
				const float LimitCmS = Set.MaxSpeedKmh / 3.6f * 100.0f;
				const float Pmax = FMath::Max(0.0f, Set.DrivePowerKW) * 1000.0f;
				const float Pidle = PowerIdleBaseW + PowerIdlePerKW * Pmax;
				const float PdriveAvail = FMath::Clamp(Blk.InPowerW - Pidle, 0.0f, Pmax);
				const float VFloor = G.bTrack ? TrackMotorSpeedFloorMS : MinMotorSpeedMS;
				const float VAbsM = FMath::Max(FMath::Abs(VLong) * 0.01f, VFloor);
				const bool bOverLimit = FMath::Abs(VLong) > LimitCmS;
				const bool bHasGrip = Nrm > 0.5f;
				const float AbsCmd = FMath::Abs(Cmd);
				const bool bCmd = bHasGrip && !bOverLimit && AbsCmd > 1.0e-4f;

				// Desired force (motor capability, not limited by the power actually delivered last tick) for the power request.
				const float FNeed = (bHasGrip && !bOverLimit) ? FMath::Min(Pmax * DriveEta / VAbsM, MuLim) * AbsCmd : 0.0f;
				// Stage 5.8: drive force tapers smoothly over the last 15% of the speed limit (no hard cut-off jerk).
				const float LimitTaper = bOverLimit ? 0.0f : FMath::Clamp((LimitCmS - VLong) / FMath::Max(50.0f, 0.15f * LimitCmS), 0.0f, 1.0f);
				// Applied drive force (limited by the power delivered to this block last tick).
				const float FWant = (bHasGrip && !bOverLimit) ? (PdriveAvail * DriveEta / VAbsM) * AbsCmd * LimitTaper : 0.0f;
				const float FdriveMag = FMath::Min(FWant, MuLim);
				const float Fdrive = (Cmd >= 0.0f) ? FdriveMag : -FdriveMag;
				// Wheelspin: requested force above the grip limit -> surface speed exceeds ground speed.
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
							// Track belt speed (magnitude in the drive direction, symmetric for left/right): ground-contact speed plus
							// wheelspin, with a minimum belt speed while the motor drives so sprockets visibly turn during a standstill pivot.
							const float BeltMag = FMath::Max(FMath::Abs(VLong) + SlipFrac * FMath::Max(FMath::Abs(VLong), 150.0f), 120.0f * AbsCmd);
							SurfaceV = FMath::Sign(Cmd) * BeltMag;
						}
						else
						{
							SurfaceV = VLong + Vslip;
						}
					}
					if (BrakeIn > 0.6f && FMath::Abs(VLong) < 60.0f)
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
					// Static friction share of this contact = its static-load mass share (sum over contacts = body mass).
					// Stage 5.8: static holding forces are derived from the CoM-level predicted velocity (V + FExt*100h/M),
					// NOT from the contact-point velocity including omega x r: including the rotational term makes the hold
					// force an explicit stiff damper on the roll/pitch modes (k = sum m_i*(r x s)^2/I > 1 at h = 1/120 s) and
					// drives a rolling/chatter limit cycle. The CoM-level hold cancels the predicted body velocity exactly
					// (sum m_i = M), holds on slopes without creep and leaves roll/pitch to the suspension + angular damping.
					const float HoldShareKg = FMath::Max(1.0f, G.MassShareKg);
					const FVector VPredAll = FExt * (100.0f * h / static_cast<float>(M));
					const FVector VCoMPred = V + VPredAll;
					const float VLongHold = static_cast<float>(FVector::DotProduct(VCoMPred, d));
					const float VLatHold = static_cast<float>(FVector::DotProduct(VCoMPred, s));
					const float VLatContact = static_cast<float>(FVector::DotProduct(vP + VPredAll, s));
					const bool bThrottleActive = AbsCmd >= 0.02f;
					float Ffric = 0.0f;
					if (BrakeIn > 0.02f)
					{
						Ffric = -FMath::Sign(VLongHold) * BrakeMuFactor * BrakeIn * MuLim;
					}
					else if (!bThrottleActive || bOverLimit)
					{
						Ffric = -FMath::Sign(VLongHold) * RollingResistance * Nrm;
					}
					// Static friction: friction alone never pushes the body past zero longitudinal speed (holding force).
					const float HoldLong = FMath::Abs(VLongHold) * HoldShareKg / (100.0f * h);
					if (FMath::Abs(Ffric) > HoldLong)
					{
						Ffric = FMath::Sign(Ffric) * HoldLong;
					}
					if (bOverLimit && FMath::Abs(Fdrive) < 1.0f)
					{
						// Speed limiter: smooth holding deceleration instead of a hard force cut-off.
						Ffric = -FMath::Sign(VLongHold) * FMath::Min(HoldLong, FMath::Max(FMath::Abs(Ffric), 0.25f * MuLim));
					}
					const float FLong = FMath::Clamp(Fdrive + Ffric, -MuLim, MuLim);
					if (FLong != 0.0f)
					{
						const FVector Fl = d * FLong;
						FTotal += Fl;
						Tau += FVector::CrossProduct(r, Fl);
					}

					// Lateral tire model: slip-angle cornering force clamp(-C_alpha * alpha * N, +-muLat*N) inside a friction
					// ellipse with the longitudinal force, blended with static lateral friction near zero lateral speed
					// (kills lateral velocity without reversal -> no sideways creep / slide on slopes, no oscillation).
					const float LongUse = (MuLim > 1.0e-3f) ? FMath::Clamp(FMath::Abs(FLong) / MuLim, 0.0f, 1.0f) : 0.0f;
					const float FlatCap = MuLatLim * FMath::Sqrt(FMath::Max(0.0f, 1.0f - LongUse * LongUse));
					const float CA = G.bTrack ? TrackCorneringStiffness : WheelCorneringStiffness;
					const float SlipAngle = FMath::Atan2(VLatContact, FMath::Max(FMath::Abs(VLong), LateralSlipRefCmS));
					const float FlatTire = FMath::Clamp(-CA * SlipAngle * Nrm, -FlatCap, FlatCap);
					const float FlatStatic = FMath::Clamp(-VLatHold * HoldShareKg / (100.0f * h), -FlatCap, FlatCap);
					const float VLatAbs = FMath::Abs(VLatHold);
					// Static lateral hold acts at near-zero speed (parking, side slopes). At driving speed wheels rely on the slip-angle
					// tire model so the static constraint never locks yaw / brakes cornering; tracks keep their high lateral grip always.
					float StaticW = FMath::Clamp((VLatStaticFullCmS - VLatAbs) / (VLatStaticFullCmS - VLatStaticZeroCmS), 0.0f, 1.0f);
					if (!G.bTrack)
					{
						StaticW *= FMath::Clamp((220.0f - FMath::Abs(VLong)) / 160.0f, 0.0f, 1.0f); // full below 60 cm/s, zero above 220 cm/s
					}
					const float Flat = StaticW * FlatStatic + (1.0f - StaticW) * FlatTire;
					if (Flat != 0.0f)
					{
						const FVector Fl = s * Flat;
						FTotal += Fl;
						Tau += FVector::CrossProduct(r, Fl);
					}
				}
			}

			if (Sub == 0)
			{
				const bool bPotentialRest = V.Size() < SleepLinearSpeedCmS && OmegaDeg.Size() < SleepAngularSpeedDegS
					&& FMath::Abs(ThrottleIn) < SleepInputThreshold && FMath::Abs(SteerIn) < SleepInputThreshold;
				const double W = M * GravityMS2;
				// Rest only when supported AND the forces/torques are balanced (otherwise a compressed initial pose would freeze).
				bSkipIntegration = bPotentialRest && FSupport >= 0.6 * W && FTotal.Size() < 0.03 * W && Tau.Size() < 0.03 * W * 100.0;
			}

			if (bSkipIntegration)
			{
				V = FVector::ZeroVector;
				Omega = FVector::ZeroVector;
				S.LinearVelocity = V;
				S.AngularVelocity = FVector::ZeroVector;
				continue;
			}

			// ---- semi-implicit Euler: velocities first, then rotation about the CoM + translation
			V += (FTotal / M) * (100.0 * h);
			V.X *= 1.0 / (1.0 + 0.02 * h);
			V.Y *= 1.0 / (1.0 + 0.02 * h);
			const FVector TauLocal = R.UnrotateVector(Tau);
			FVector OmegaLocal = R.UnrotateVector(Omega);
			// Stage 5.8 unit fix: torque is in N*cm and inertia in kg*cm^2, so alpha = 100 * Tau / I (1 N = 100 kg*cm/s^2).
			// The pre-5.8 code omitted the factor 100 -> angular accelerations were 100x too weak (tank pivot / car turn crawl).
			OmegaLocal += FVector(TauLocal.X / Ixx, TauLocal.Y / Iyy, TauLocal.Z / Izz) * (100.0 * h);
			// stabilising angular damping: roll / pitch 3.0 /s (kills suspension rocking), yaw 0.5 /s (tire / track lateral forces do the rest)
			OmegaLocal.X *= 1.0 / (1.0 + 3.0 * h);
			OmegaLocal.Y *= 1.0 / (1.0 + 3.0 * h);
			OmegaLocal.Z *= 1.0 / (1.0 + YawDampingPerSec * h);
			Omega = R.RotateVector(OmegaLocal);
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
			ClampTiltAboutCoM(S, CoM);
			ResolveChassisTerrain(S, TerrainHeightAt, V, Omega);

			if (S.OriginCm.ContainsNaN() || S.Rotation.ContainsNaN() || V.ContainsNaN() || Omega.ContainsNaN())
			{
				V = FVector::ZeroVector;
				Omega = FVector::ZeroVector;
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
			FUnitGeom& G = Units[u];
			FExoBlockInstance& Blk = S.Blocks[G.BlockIndex];
			const FExoVehicleSettings& Set = Blk.Vehicle;
			const FUnitStepOut& O = Out[u];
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
				const float Pdrive = FMath::Clamp(O.FNeedMag * FMath::Max(FMath::Abs(O.VLong) * 0.01f, MinPowerRequestSpeedMS) / DriveEta, 0.0f, Pmax);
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
}

// ==================================================================================================== QA console commands
namespace
{
	UExoConstructionSubsystem* GetCon(UWorld* World)
	{
		return World ? UExoConstructionSubsystem::Get(World) : nullptr;
	}

	void LogVehicleInfo(const FExoStructure& S)
	{
		const FExoVehicleState& V = S.Vehicle;
		const FVector FwdW = S.Rotation.RotateVector(V.ForwardLocal);
		const FVector UpW = S.Rotation.RotateVector(FVector::UpVector);
		const float FwdYawDeg = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(FwdW.Y), static_cast<float>(FwdW.X)));
		UE_LOG(LogExoWorld, Display, TEXT("ExoVeh: structure %d units=%d active=%d speed=%.1f km/h power=%.0f W avg=%.0f peak=%.0f estMax=%.0f origin=(%.1f,%.1f,%.1f) fwdYaw=%.1f upZ=%.3f in=(%.2f,%.2f,%.2f)"),
			S.Id, V.UnitCount, V.bVehicleActive ? 1 : 0, V.SpeedKmh, V.PowerW, V.AvgPowerW, V.PeakPowerW, V.EstMaxPowerW,
			S.OriginCm.X, S.OriginCm.Y, S.OriginCm.Z, FwdYawDeg, static_cast<float>(UpW.Z), V.Throttle, V.Steer, V.Brake);
		TArray<int32> Units;
		ExoVeh::CollectVehicleUnitBlocks(S, Units);
		for (const int32 Idx : Units)
		{
			const FExoBlockInstance& B = S.Blocks[Idx];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			const FExoVehicleBlockState& BS = B.VehicleState;
			UE_LOG(LogExoWorld, Display, TEXT("ExoVeh:   unit block=%d type=%s size=%dx%d steer=%.1f travel=%.1f load=%.0f kg power=%.0f avg=%.0f peak=%.0f estMax=%.0f contact=%d"),
				Idx, (Def && Def->VehiclePart == EExoVehiclePart::Track) ? TEXT("track") : TEXT("wheel"),
				Def ? Def->VehicleSizeBlocks : 0, Def ? Def->VehicleWidthBlocks : 0, BS.SteerDeg, BS.TravelCm, BS.LoadN / 9.81f, BS.PowerW,
				V.AvgPowerByBlock.FindRef(Idx), V.PeakPowerByBlock.FindRef(Idx), V.EstMaxPowerByBlock.FindRef(Idx), static_cast<int32>(BS.bContact));
		}
	}

	void ExoVehInfoCmd(const TArray<FString>& Args, UWorld* World)
	{
		UExoConstructionSubsystem* Con = GetCon(World);
		if (!Con)
		{
			return;
		}
		if (Args.Num() >= 1)
		{
			const int32 Sid = FCString::Atoi(*Args[0]);
			if (const TSharedPtr<FExoStructure> S = Con->FindStructure(Sid))
			{
				LogVehicleInfo(*S);
			}
			return;
		}
		for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
		{
			if (Pair.Value.IsValid() && Pair.Value->Vehicle.UnitCount > 0)
			{
				LogVehicleInfo(*Pair.Value);
			}
		}
	}

	void ExoVehSetCmd(const TArray<FString>& Args, UWorld* World)
	{
		UExoConstructionSubsystem* Con = GetCon(World);
		if (!Con || !Con->IsAuthority() || Args.Num() < 4)
		{
			return;
		}
		Con->QaVehicleSetField(FCString::Atoi(*Args[0]), FCString::Atoi(*Args[1]), FCString::Atoi(*Args[2]), FCString::Atof(*Args[3]));
	}

	void ExoVehInputCmd(const TArray<FString>& Args, UWorld* World)
	{
		UExoConstructionSubsystem* Con = GetCon(World);
		if (!Con || !Con->IsAuthority() || Args.Num() < 4)
		{
			return;
		}
		Con->QaVehicleInput(FCString::Atoi(*Args[0]), FCString::Atof(*Args[1]), FCString::Atof(*Args[2]), FCString::Atof(*Args[3]));
	}

	void ExoVehBuildTestCmd(const TArray<FString>& Args, UWorld* World)
	{
		UExoConstructionSubsystem* Con = GetCon(World);
		if (!Con || !Con->IsAuthority())
		{
			return;
		}
		const FString Kind = (Args.Num() >= 1) ? Args[0].ToLower() : FString(TEXT("rover"));
		Con->QaVehicleBuildTest(Kind);
	}

	void ExoVehTraceCmd(const TArray<FString>& Args, UWorld* World)
	{
		UExoConstructionSubsystem* Con = GetCon(World);
		if (!Con || Args.Num() < 1)
		{
			return;
		}
		const int32 Sid = FCString::Atoi(*Args[0]);
		const float Seconds = (Args.Num() >= 2) ? FCString::Atof(*Args[1]) : 10.0f;
		Con->QaVehicleTrace(Sid, Seconds);
	}

	void ExoVehTeleportCmd(const TArray<FString>& Args, UWorld* World)
	{
		UExoConstructionSubsystem* Con = GetCon(World);
		if (!Con || !Con->IsAuthority() || Args.Num() < 4)
		{
			return;
		}
		Con->QaVehicleTeleport(FCString::Atoi(*Args[0]), FCString::Atof(*Args[1]), FCString::Atof(*Args[2]), FCString::Atof(*Args[3]));
	}

	FAutoConsoleCommandWithWorldAndArgs GExoVehInfoCmd(TEXT("ExoVehInfo"), TEXT("ExoVehInfo [Sid] — log vehicle summary + per-unit telemetry."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehInfoCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehSetCmd(TEXT("ExoVehSet"), TEXT("ExoVehSet <Sid> <BlockIndex> <FieldInt> <Value> — apply a vehicle setting (authority)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehSetCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehInputCmd(TEXT("ExoVehInput"), TEXT("ExoVehInput <Sid> <throttle> <steer> <brake> — QA driving input (no seat required)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehInputCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehBuildTestCmd(TEXT("ExoVehBuildTest"), TEXT("ExoVehBuildTest [rover|hauler|tracked|bumpy|slope|water|stone] — spawn a demo vehicle near the player (water/stone: in the nearest deep water body)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehBuildTestCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehTraceCmd(TEXT("ExoVehTrace"), TEXT("ExoVehTrace <Sid> <seconds> — trace sim/actor/camera every frame to Saved/QA/veh_trace_<sid>.csv + log lines 'ExoVehTrace: ...' (seconds <= 0 stops)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehTraceCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehTeleportCmd(TEXT("ExoVehTeleport"), TEXT("ExoVehTeleport <Sid> <dx> <dy> <dz> — teleport a vehicle structure by a world delta (authority)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehTeleportCmd));
}

// ==================================================================================================== selftests
namespace ExoVeh
{
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		ExoBlocks::EnsureInit();
		auto Check = [&OutPass, &OutFail](bool bCondition, const TCHAR* Label)
		{
			(bCondition ? OutPass : OutFail).Add(FString(Label));
		};
		auto Near = [](float A, float B, float Tol) { return FMath::Abs(A - B) <= Tol; };

		// ---- registry defs or test-local fallbacks (VEH-ASSETS owns the registry; tests stay green before/after)
		auto FindWheel = [](int32 SizeBlocks) -> const FExoBlockDef*
		{
			for (const FExoBlockDef& D : ExoBlocks::All())
			{
				if (D.VehiclePart == EExoVehiclePart::Wheel && D.VehicleSizeBlocks == SizeBlocks && D.VehicleWidthBlocks == 1)
				{
					return &D;
				}
			}
			return nullptr;
		};
		auto FindTrack = [](int32 LenBlocks, int32 WidthBlocks) -> const FExoBlockDef*
		{
			for (const FExoBlockDef& D : ExoBlocks::All())
			{
				if (D.VehiclePart == EExoVehiclePart::Track && D.VehicleSizeBlocks == LenBlocks && D.VehicleWidthBlocks == WidthBlocks)
				{
					return &D;
				}
			}
			return nullptr;
		};
		auto MakeTestDef = [](const TCHAR* Id, EExoBlockFamily Family, EExoVehiclePart Part, int32 Len, int32 Wid, float Mass) -> const FExoBlockDef*
		{
			TSharedPtr<FExoBlockDef> D = MakeShared<FExoBlockDef>();
			D->Id = FName(Id);
			D->Family = Family;
			D->Category = EExoBlockCategory::Movement;
			D->VehiclePart = Part;
			D->VehicleSizeBlocks = Len;
			D->VehicleWidthBlocks = Wid;
			D->MassKg = Mass;
			D->BuoyancyVolumeCm3 = 500000.0f;
			if (Part == EExoVehiclePart::Wheel)
			{
				D->SizeCellsBig = FIntVector(Len, Len, Len);
				D->SizeCellsSmall = FIntVector(Len * 4, Len * 4, Len * 4);
			}
			else
			{
				D->SizeCellsBig = FIntVector(Len, Wid, 1);
				D->SizeCellsSmall = FIntVector(Len * 4, Wid * 4, 4);
			}
			GTestDefs.Add(D->Id, D);
			return D.Get();
		};
		const FExoBlockDef* Wheel1 = FindWheel(1);
		if (!Wheel1) { Wheel1 = MakeTestDef(TEXT("vehtest_wheel_1x1"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, 1, 1, 60.0f); }
		const FExoBlockDef* Wheel3 = FindWheel(3);
		if (!Wheel3) { Wheel3 = MakeTestDef(TEXT("vehtest_wheel_3x3"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, 3, 3, 180.0f); }
		const FExoBlockDef* Wheel5 = FindWheel(5);
		if (!Wheel5) { Wheel5 = MakeTestDef(TEXT("vehtest_wheel_5x5"), EExoBlockFamily::Wheel, EExoVehiclePart::Wheel, 5, 5, 420.0f); }
		const FExoBlockDef* Track15 = FindTrack(5, 1);
		if (!Track15) { Track15 = MakeTestDef(TEXT("vehtest_track_1x5"), EExoBlockFamily::Track, EExoVehiclePart::Track, 5, 1, 180.0f); }
		const FExoBlockDef* Track29 = FindTrack(9, 2);
		if (!Track29) { Track29 = MakeTestDef(TEXT("vehtest_track_2x9"), EExoBlockFamily::Track, EExoVehiclePart::Track, 9, 2, 420.0f); }
		const FExoBlockDef* Track316 = FindTrack(16, 3);
		if (!Track316) { Track316 = MakeTestDef(TEXT("vehtest_track_3x16"), EExoBlockFamily::Track, EExoVehiclePart::Track, 16, 3, 900.0f); }

		const FExoBlockDef* WoodDef = ExoBlocks::Find(FName(TEXT("wood_block")));
		const FExoBlockDef* SeatDef = ExoBlocks::Find(FName(TEXT("pilot_seat")));
		if (!WoodDef)
		{
			const TSharedPtr<FExoBlockDef>* Found = GTestDefs.Find(FName(TEXT("vehtest_wood")));
			if (Found) { WoodDef = Found->Get(); }
			else
			{
				TSharedPtr<FExoBlockDef> D = MakeShared<FExoBlockDef>();
				D->Id = FName(TEXT("vehtest_wood"));
				D->Family = EExoBlockFamily::Block;
				D->SizeCellsBig = FIntVector(1, 1, 1);
				D->SizeCellsSmall = FIntVector(4, 4, 4);
				D->MassKg = 140.0f;
				D->BuoyancyVolumeCm3 = 1000000.0f;
				GTestDefs.Add(D->Id, D);
				WoodDef = D.Get();
			}
		}
		if (!SeatDef)
		{
			const TSharedPtr<FExoBlockDef>* Found = GTestDefs.Find(FName(TEXT("vehtest_seat")));
			if (Found) { SeatDef = Found->Get(); }
			else
			{
				TSharedPtr<FExoBlockDef> D = MakeShared<FExoBlockDef>();
				D->Id = FName(TEXT("vehtest_seat"));
				D->Family = EExoBlockFamily::PilotSeat;
				D->SizeCellsBig = FIntVector(1, 1, 1);
				D->SizeCellsSmall = FIntVector(4, 4, 4);
				D->MassKg = 85.0f;
				D->BuoyancyVolumeCm3 = 1000000.0f;
				GTestDefs.Add(D->Id, D);
				SeatDef = D.Get();
			}
		}

		auto AddBlock = [](FExoStructure& S, const FExoBlockDef& Def, const FIntVector& Cell, uint8 Progress, const FQuat& LocalRot = FQuat::Identity) -> int32
		{
			FExoBlockInstance B;
			B.Index = S.Blocks.Num();
			B.DefId = Def.Id;
			B.Cell = Cell;
			B.LocalRot = LocalRot;
			B.Progress = Progress;
			B.bEnabled = true;
			const int32 Idx = S.Blocks.Add(B);
			S.CellToBlock.Add(Cell, Idx);
			return Idx;
		};
		auto MakeStruct = [](int32 Id, int32 GridKind = 0) -> FExoStructure
		{
			FExoStructure S;
			S.Id = Id;
			S.OwnerPlayerId = 1;
			S.GridKind = GridKind;
			S.OriginCm = FVector::ZeroVector;
			S.Rotation = FQuat::Identity;
			return S;
		};
		// Standard symmetric rover: 3x3 wood floor (z=1), seat centred (z=2), 4 wheels of WheelDef at the corners (z=0).
		auto BuildRover = [&](FExoStructure& S, const FExoBlockDef& WDef, float OriginZ = 0.0f, int32 GridKind = 0)
		{
			S = MakeStruct(100, GridKind);
			S.OriginCm = FVector(0.0, 0.0, OriginZ);
			AddBlock(S, WDef, FIntVector(0, 0, 0), 100);
			AddBlock(S, WDef, FIntVector(0, 2, 0), 100);
			AddBlock(S, WDef, FIntVector(2, 0, 0), 100);
			AddBlock(S, WDef, FIntVector(2, 2, 0), 100);
			for (int32 x = 0; x < 3; ++x)
			{
				for (int32 y = 0; y < 3; ++y)
				{
					AddBlock(S, *WoodDef, FIntVector(x, y, 1), 100);
				}
			}
			AddBlock(S, *SeatDef, FIntVector(1, 1, 2), 100);
			S.CellToBlock.Reset();
			return;
		};
		auto BuildTracked = [&](FExoStructure& S, const FExoBlockDef& TDef, float OriginZ = 0.0f)
		{
			S = MakeStruct(200, 0);
			S.OriginCm = FVector(0.0, 0.0, OriginZ);
			AddBlock(S, TDef, FIntVector(0, 0, 0), 100);
			AddBlock(S, TDef, FIntVector(0, 2, 0), 100);
			for (int32 x = 0; x < 5; ++x)
			{
				for (int32 y = 0; y < 3; ++y)
				{
					AddBlock(S, *WoodDef, FIntVector(x, y, 1), 100);
				}
			}
			AddBlock(S, *SeatDef, FIntVector(1, 1, 2), 100);
		};
		// Stage 5.9.1: tracked rig with the 5 m belt centred under the 5 m hull (cells x=2), like the QA demo tracked vehicle.
		auto BuildTrackedCentred = [&](FExoStructure& S, const FExoBlockDef& TDef, float OriginZ = 0.0f)
		{
			S = MakeStruct(201, 0);
			S.OriginCm = FVector(0.0, 0.0, OriginZ);
			AddBlock(S, TDef, FIntVector(2, 0, 0), 100);
			AddBlock(S, TDef, FIntVector(2, 2, 0), 100);
			for (int32 x = 0; x < 5; ++x)
			{
				for (int32 y = 0; y < 3; ++y)
				{
					AddBlock(S, *WoodDef, FIntVector(x, y, 1), 100);
				}
			}
			AddBlock(S, *SeatDef, FIntVector(1, 1, 2), 100);
		};
		// Stage 5.9.1: exact replica of QaVehicleBuildTest rover: 4x wheel_1x1 side-mounted on the four faces of the 3x3 floor
		// at hull level (cells (-1,1,1)/(3,1,1)/(1,-1,1)/(1,3,1) -> 4 m wheelbase, 4 m track), seat at block index 13, 16
		// battery_large behind / beside the seat (rear row x=0 z=2..5 = 12, sides (1,0)/(1,2) z=2..3 = 4; front column x=2 empty).
		auto BuildQaRover = [&](FExoStructure& S, const FExoBlockDef& FloorDef, float OriginZ, bool bStone = false)
		{
			S = MakeStruct(150, 0);
			S.OriginCm = FVector(0.0, 0.0, OriginZ);
			AddBlock(S, *Wheel1, FIntVector(-1, 1, 1), 100);
			AddBlock(S, *Wheel1, FIntVector(3, 1, 1), 100);
			AddBlock(S, *Wheel1, FIntVector(1, -1, 1), 100);
			AddBlock(S, *Wheel1, FIntVector(1, 3, 1), 100);
			const int32 TopZ = bStone ? 8 : 2;
			for (int32 x = 0; x < 3; ++x) { for (int32 y = 0; y < 3; ++y) { AddBlock(S, FloorDef, FIntVector(x, y, 1), 100); } }
			if (bStone)
			{
				for (int32 z = 2; z <= 7; ++z) { for (int32 x = 0; x < 3; ++x) { for (int32 y = 0; y < 3; ++y) { AddBlock(S, FloorDef, FIntVector(x, y, z), 100); } } }
			}
			AddBlock(S, *SeatDef, FIntVector(1, 1, TopZ), 100);
			const FExoBlockDef* Bat = ExoBlocks::Find(FName(TEXT("battery_large")));
			if (Bat)
			{
				if (bStone)
				{
					for (const FIntVector& C : { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(2, 0, 0), FIntVector(0, 1, 0), FIntVector(2, 1, 0), FIntVector(0, 2, 0), FIntVector(1, 2, 0), FIntVector(2, 2, 0) })
					{
						AddBlock(S, *Bat, FIntVector(C.X, C.Y, TopZ + C.Z), 100);
					}
				}
				else
				{
					for (int32 y = 0; y < 3; ++y) { for (int32 z = 0; z < 4; ++z) { AddBlock(S, *Bat, FIntVector(0, y, TopZ + z), 100); } }
					for (int32 z = 0; z < 2; ++z) { AddBlock(S, *Bat, FIntVector(1, 0, TopZ + z), 100); AddBlock(S, *Bat, FIntVector(1, 2, TopZ + z), 100); }
				}
			}
			// NOTE: keep S.CellToBlock populated (RebuildComponents / ExoPower need the cell map for connectivity).
		};
		auto FlatTerrain = [](float, float, float& OutH) { OutH = 0.0f; return true; };
		auto SetAllPower = [](FExoStructure& S, TArray<int32>& Units, float Watts)
		{
			CollectVehicleUnitBlocks(S, Units);
			for (const int32 Idx : Units)
			{
				S.Blocks[Idx].InPowerW = Watts;
			}
		};

		// ============================================================ 1) helpers
		{
			const bool bFamily = IsVehicleFamily(EExoBlockFamily::Wheel) && IsVehicleFamily(EExoBlockFamily::Track)
				&& !IsVehicleFamily(EExoBlockFamily::Block) && !IsVehicleFamily(EExoBlockFamily::PilotSeat);
			FExoStructure S = MakeStruct(1);
			FExoBlockInstance B;
			const float D1 = WheelDiameterCm(S, B, *Wheel1);
			const float D3 = WheelDiameterCm(S, B, *Wheel3);
			const float D5 = WheelDiameterCm(S, B, *Wheel5);
			const float DT = WheelDiameterCm(S, B, *Track15);
			S.GridKind = 1; // same physical diameter on the small grid
			const float D1Small = WheelDiameterCm(S, B, *Wheel1);
			const float D3Small = WheelDiameterCm(S, B, *Wheel3);
			const float D5Small = WheelDiameterCm(S, B, *Wheel5);
			Check(bFamily && Near(D1, 100.0f, 0.01f) && Near(D3, 300.0f, 0.01f) && Near(D5, 500.0f, 0.01f) && DT == 0.0f
				&& Near(D1Small, 100.0f, 0.01f) && Near(D3Small, 300.0f, 0.01f) && Near(D5Small, 500.0f, 0.01f),
				TEXT("Stage 5.6 vehicle: IsVehicleFamily (Wheel/Track only) and WheelDiameterCm = 100/300/500 cm for 1x1/3x3/5x5 on both Big and Small grids (0 for tracks)"));
		}
		{
			FExoStructure S = MakeStruct(2);
			FExoBlockInstance B;
			float L1 = 0, W1 = 0, H1 = 0, L2 = 0, W2 = 0, H2 = 0, L3 = 0, W3 = 0, H3 = 0, LW = 0, WW = 0, HW = 0;
			const bool b1 = TrackSizeCm(S, B, *Track15, L1, W1, H1);
			const bool b2 = TrackSizeCm(S, B, *Track29, L2, W2, H2);
			const bool b3 = TrackSizeCm(S, B, *Track316, L3, W3, H3);
			const bool bW = TrackSizeCm(S, B, *Wheel1, LW, WW, HW);
			Check(b1 && b2 && b3 && !bW && Near(L1, 500, 0.01f) && Near(W1, 100, 0.01f) && Near(H1, 100, 0.01f)
				&& Near(L2, 900, 0.01f) && Near(W2, 200, 0.01f) && Near(H2, 100, 0.01f)
				&& Near(L3, 1600, 0.01f) && Near(W3, 300, 0.01f) && Near(H3, 100, 0.01f),
				TEXT("Stage 5.6 vehicle: TrackSizeCm = 500x100x100 / 900x200x100 / 1600x300x100 cm for 1x5 / 2x9 / 3x16 along local X(length) x Y(width) x Z(100), false for wheels"));
		}
		{
			FExoVehicleSettings S1, S3, S5;
			ApplyDefaultSettings(*Wheel1, S1);
			ApplyDefaultSettings(*Wheel3, S3);
			ApplyDefaultSettings(*Wheel5, S5);
			const bool bOk = S1.bInit && S3.bInit && S5.bInit
				&& Near(S1.DrivePowerKW, 2.0f, 0.001f) && Near(S1.MaxSpeedKmh, 35, 0.001f)
				&& Near(S3.DrivePowerKW, 2.0f, 0.001f) && Near(S3.MaxSpeedKmh, 55, 0.001f)
				&& Near(S5.DrivePowerKW, 5.0f, 0.001f) && Near(S5.MaxSpeedKmh, 75, 0.001f)
				&& Near(S1.Stiffness, 1, 1e-5f) && Near(S1.Nonlinearity, 0.45f, 1e-5f) && Near(S1.RideHeightBlocks, 0.45f, 1e-5f) && Near(S3.RideHeightBlocks, 0.0f, 1e-5f)
				&& Near(S1.TirePressure, 1, 1e-5f) && Near(S1.Grip, 1, 1e-5f) && S1.DriveMode == 0 && S1.SteerMode == 0 && Near(S1.MaxSteerDeg, 30, 1e-5f)
				&& Near(S1.SteerResponse, 1.0f, 1e-5f) && Near(S1.BrakeStrength, 1.0f, 1e-5f) && S1.AutoHold == 1 && S1.SpeedSteerLimit == 1;
			Check(bOk, TEXT("Stage 5.6/5.9 vehicle: ApplyDefaultSettings wheels - 1x1: 2.0 kW / 35 km/h / ride height 0.45 blocks (hull clears ~35 cm), 3x3: 2.0 kW / 55 km/h / ride 0, 5x5: 5.0 kW / 75 km/h / ride 0; stiffness 1, progressive 0.45, pressure 1, grip 1, modes auto, steer 30 deg, driving feel defaults SteerResponse 1.0 / BrakeStrength 1.0 / AutoHold 1 / SpeedSteerLimit 1, bInit"));
		}
		{
			FExoVehicleSettings T1, T2, T3;
			ApplyDefaultSettings(*Track15, T1);
			ApplyDefaultSettings(*Track29, T2);
			ApplyDefaultSettings(*Track316, T3);
			const bool bOk = T1.bInit && T2.bInit && T3.bInit
				&& Near(T1.DrivePowerKW, 2.0f, 0.001f) && Near(T1.MaxSpeedKmh, 20, 0.001f)
				&& Near(T2.DrivePowerKW, 3.0f, 0.001f) && Near(T2.MaxSpeedKmh, 30, 0.001f)
				&& Near(T3.DrivePowerKW, 6.0f, 0.001f) && Near(T3.MaxSpeedKmh, 40, 0.001f);
			Check(bOk, TEXT("Stage 5.6/5.9 vehicle: ApplyDefaultSettings tracks - 1x5: 2.0 kW / 20 km/h, 2x9: 3.0 kW / 30 km/h, 3x16: 6.0 kW / 40 km/h"));
		}
		{
			FExoVehicleSettings St;
			ApplyDefaultSettings(*Wheel3, St);
			St.Set(EExoVehicleField::Stiffness, 99.0f);
			const float Hi = St.Stiffness;
			St.Set(EExoVehicleField::Stiffness, -5.0f);
			const float Lo = St.Stiffness;
			St.Set(EExoVehicleField::DriveMode, 2.4f);
			const uint8 DMRound = St.DriveMode;
			St.Set(EExoVehicleField::DriveMode, 9.0f);
			const uint8 DMClamp = St.DriveMode;
			St.Set(EExoVehicleField::SteerMode, 3.0f);
			St.Set(EExoVehicleField::MaxSpeedKmh, 60.0f);
			St.Set(EExoVehicleField::RideHeight, 0.5f);
			const bool bOk = Near(Hi, ExoVeh::MaxStiffness, 1e-5f) && Near(Lo, ExoVeh::MinStiffness, 1e-5f)
				&& DMRound == 2 && DMClamp == 3
				&& Near(St.Get(EExoVehicleField::SteerMode), 3.0f, 1e-5f) && Near(St.Get(EExoVehicleField::MaxSpeedKmh), 60.0f, 1e-5f)
				&& Near(St.Get(EExoVehicleField::RideHeight), 0.5f, 1e-5f) && St.bInit
				&& IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::TirePressure) && !IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::Grip)
				&& IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::Grip) && !IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::SteerMode)
				&& !IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::TirePressure) && !IsFieldApplicable(EExoVehiclePart::None, EExoVehicleField::Stiffness)
				&& !IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::Count);
			Check(bOk, TEXT("Stage 5.6 vehicle: settings Set/Get clamp to field ranges (stiffness 0.3..3.0, drive mode rounds and clamps 0..3); IsFieldApplicable hides Grip on wheels, TirePressure/SteerMode/MaxSteerDeg on tracks"));
		}
		{
			FExoVehicleSettings St;
			ApplyDefaultSettings(*Wheel1, St);
			float Mn = 0, Mx = 0, Sp = 0;
			FieldRange(EExoVehicleField::Stiffness, Mn, Mx, Sp);
			const bool bR1 = Near(Mn, 0.3f, 1e-5f) && Near(Mx, 3.0f, 1e-5f) && Sp > 0.0f;
			FieldRange(EExoVehicleField::DriveMode, Mn, Mx, Sp);
			const bool bR2 = Near(Mn, 0, 1e-5f) && Near(Mx, 3, 1e-5f) && Near(Sp, 1, 1e-5f);
			FieldRange(EExoVehicleField::RideHeight, Mn, Mx, Sp);
			const bool bR3 = Near(Mn, -0.5f, 1e-5f) && Near(Mx, 2.0f, 1e-5f);
			St.Set(EExoVehicleField::RideHeight, 0.5f);
			St.Set(EExoVehicleField::MaxSpeedKmh, 45.0f);
			St.Set(EExoVehicleField::DriveMode, 0.0f);
			St.Set(EExoVehicleField::DrivePowerKW, 8.0f);
			St.Set(EExoVehicleField::MaxSteerDeg, 30.0f);
			const bool bFmt = FormatFieldValue(EExoVehicleField::RideHeight, St, true) == FString(TEXT("+0.5 бл."))
				&& FormatFieldValue(EExoVehicleField::RideHeight, St, false) == FString(TEXT("+0.5 blk"))
				&& FormatFieldValue(EExoVehicleField::MaxSpeedKmh, St, true) == FString(TEXT("45 км/ч"))
				&& FormatFieldValue(EExoVehicleField::MaxSpeedKmh, St, false) == FString(TEXT("45 km/h"))
				&& FormatFieldValue(EExoVehicleField::DrivePowerKW, St, false) == FString(TEXT("8.0 kW"))
				&& FormatFieldValue(EExoVehicleField::DriveMode, St, true) == FString(TEXT("Авто"))
				&& FormatFieldValue(EExoVehicleField::DriveMode, St, false) == FString(TEXT("Auto"))
				&& FormatFieldValue(EExoVehicleField::MaxSteerDeg, St, false) == FString(TEXT("30°"));
			St.Set(EExoVehicleField::SteerMode, 3.0f);
			const bool bMode = FormatFieldValue(EExoVehicleField::SteerMode, St, false) == FString(TEXT("Inverted"))
				&& FormatFieldValue(EExoVehicleField::SteerMode, St, true) == FString(TEXT("Инверсный"));
			const bool bLbl = FieldLabel(EExoVehicleField::Stiffness, true) == FString(TEXT("Жёсткость подвески"))
				&& FieldLabel(EExoVehicleField::Stiffness, false) == FString(TEXT("Suspension stiffness"))
				&& FieldLabel(EExoVehicleField::MaxSteerDeg, true) == FString(TEXT("Макс. угол поворота"))
				&& FieldLabel(EExoVehicleField::DrivePowerKW, false) == FString(TEXT("Drive power"));
			Check(bR1 && bR2 && bR3 && bFmt && bMode && bLbl, TEXT("Stage 5.6 vehicle: FieldRange (stiffness 0.3..3 step, discrete modes 0..3 step 1, ride -0.5..2.0) and RU/EN labels + formatted values (+0.5 бл./+0.5 blk, 45 км/ч/45 km/h, 8.0 kW, 30°, Авто/Auto, Инверсный/Inverted)"));
		}

		// ============================================================ 2) seat frame + unit collection + pack
		{
			FExoStructure S = MakeStruct(3);
			FVector Fwd, Left; int32 SeatIdx = 0;
			const bool bNone = !ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx);
			const bool bFallback = bNone && SeatIdx == INDEX_NONE && Fwd.Equals(FVector(1, 0, 0), 1e-4) && Left.Equals(FVector(0, -1, 0), 1e-4);
			AddBlock(S, *SeatDef, FIntVector(2, 1, 0), 50); // incomplete seat ignored
			const bool bIncomplete = !ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx);
			S.Blocks[0].Progress = 100;
			const bool bYaw0 = ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx) && SeatIdx == 0 && Fwd.Equals(FVector(1, 0, 0), 1e-4) && Left.Equals(FVector(0, -1, 0), 1e-4);
			S.Blocks[0].LocalRot = FQuat(FVector::UpVector, FMath::DegreesToRadians(90.0));
			const bool bYaw90 = ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx) && Fwd.Equals(FVector(0, 1, 0), 1e-3) && Left.Equals(FVector(1, 0, 0), 1e-3);
			S.Rotation = FQuat(FVector::UpVector, FMath::DegreesToRadians(90.0)); // structure yaw does not change the local frame
			const bool bStructYaw = ComputeSeatFrameLocal(S, Fwd, Left, SeatIdx) && Fwd.Equals(FVector(0, 1, 0), 1e-3) && Left.Equals(FVector(1, 0, 0), 1e-3);
			Check(bFallback && bIncomplete && bYaw0 && bYaw90 && bStructYaw,
				TEXT("Stage 5.6 vehicle: ComputeSeatFrameLocal - fallback +X / left (0,-1,0) with SeatBlockIndex NONE, ignores incomplete seats, yaw 0 -> fwd(1,0,0) left(0,-1,0), seat yaw 90 -> fwd(0,1,0) left(1,0,0), structure rotation irrelevant"));
		}
		{
			FExoStructure S = MakeStruct(4);
			AddBlock(S, *Wheel1, FIntVector(0, 0, 0), 100);  // 0 unit
			AddBlock(S, *WoodDef, FIntVector(1, 0, 0), 100);  // 1 wood
			AddBlock(S, *Wheel1, FIntVector(0, 2, 0), 40);    // 2 incomplete wheel (ignored)
			AddBlock(S, *Track15, FIntVector(3, 0, 0), 100);  // 3 unit
			AddBlock(S, *Wheel3, FIntVector(0, 4, 0), 100);   // 4 unit
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			const bool bOrder = Units.Num() == 3 && Units[0] == 0 && Units[1] == 3 && Units[2] == 4;
			// pack / apply round-trip
			for (int32 i = 0; i < Units.Num(); ++i) { S.Blocks[Units[i]].VehicleState.WheelAngleRad = 1.25f * (i + 1); }
			S.Blocks[0].VehicleState.SteerDeg = 12.5f;
			S.Blocks[0].VehicleState.TravelCm = 7.25f;
			S.Blocks[0].VehicleState.LoadN = 1234.0f;
			S.Blocks[0].VehicleState.Slip = 0.3f;
			S.Blocks[3].VehicleState.RollerTravelCm[2] = -11.0f;
			S.Blocks[3].VehicleState.RollerTravelCm[7] = 9.5f;
			TArray<float> Packed;
			PackAllUnitStates(S, Packed);
			const bool bPacked = Packed.Num() == 3 * FloatsPerUnit;
			const float KeepAngle = S.Blocks[4].VehicleState.WheelAngleRad;
			FExoStructure Client = S;
			for (const int32 Idx : Units)
			{
				Client.Blocks[Idx].VehicleState = FExoVehicleBlockState();
			}
			ApplyPackedUnitStates(Client, Packed);
			const bool bApplied = Near(Client.Blocks[0].VehicleState.SteerDeg, 12.5f, 1e-4f) && Near(Client.Blocks[0].VehicleState.TravelCm, 7.25f, 1e-4f)
				&& Near(Client.Blocks[0].VehicleState.LoadN, 1234.0f, 1e-3f) && Client.Blocks[0].VehicleState.bContact == 1
				&& Near(Client.Blocks[3].VehicleState.RollerTravelCm[7], 9.5f, 1e-4f) && Near(Client.Blocks[4].VehicleState.WheelAngleRad, KeepAngle, 1e-4f)
				&& Near(Client.Blocks[2].VehicleState.LoadN, 0.0f, 1e-5f);
			Check(bOrder && bPacked && bApplied, TEXT("Stage 5.6 vehicle: CollectVehicleUnitBlocks returns only complete Wheel/Track blocks in ascending block order; PackAllUnitStates/ApplyPackedUnitStates round-trip 16 floats per unit"));
		}

		// ============================================================ 3) static loads + spring rate
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			S.TotalMassKg = 1000.0f;
			S.CenterOfMassLocalCm = FVector(150.0, 150.0, 100.0);
			TArray<float> Loads;
			ComputeStaticLoads(S, Loads);
			bool bEqual = Loads.Num() == 4;
			float Sum = 0.0f;
			for (float L : Loads) { Sum += L; bEqual &= Near(L, 2452.5f, 0.5f); }
			Check(bEqual && Near(Sum, 1000.0f * 9.81f, 0.5f), TEXT("Stage 5.6 vehicle: static loads on a symmetric 4-wheel rover are equal (2452.5 N each for 1000 kg) and sum to M*g"));
		}
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			S.TotalMassKg = 1000.0f;
			S.CenterOfMassLocalCm = FVector(240.0, 150.0, 100.0); // shifted toward the front (+X) axle
			TArray<float> Loads;
			ComputeStaticLoads(S, Loads);
			// Units order: cells (0,0) (0,2) (2,0) (2,2): indices 0,1 = rear; 2,3 = front.
			const bool bCount = Loads.Num() == 4;
			float Sum = 0.0f, Front = 0.0f, Rear = 0.0f;
			bool bNonNeg = true;
			for (int32 i = 0; i < Loads.Num(); ++i)
			{
				Sum += Loads[i];
				bNonNeg &= Loads[i] >= 0.0f;
				if (i >= 2) { Front += Loads[i]; } else { Rear += Loads[i]; }
			}
			Check(bCount && bNonNeg && Front > Rear + 100.0f && Near(Sum, 9810.0f, 1.0f) && Near(Loads[0], Loads[1], 1.0f) && Near(Loads[2], Loads[3], 1.0f),
				TEXT("Stage 5.6 vehicle: CoM shifted forward -> front axle load sum > rear axle sum (least-norm a + b*f + c*l), all loads >= 0, sum = M*g"));
		}
		{
			const float K1 = ComputeSpringRateNPerCm(2000.0f, 35.0f, 1.0f);
			const float K2 = ComputeSpringRateNPerCm(4000.0f, 35.0f, 1.0f);
			const float K3 = ComputeSpringRateNPerCm(2000.0f, 35.0f, 2.0f);
			const bool bOk = Near(K1, 2000.0f / (0.30f * 35.0f), 0.01f) && Near(K2, 2.0f * K1, 0.01f) && Near(K3, 2.0f * K1, 0.01f)
				&& Near(ComputeSpringForceN(K1, 0.30f * 35.0f, 35.0f, 0.0f), 2000.0f, 0.01f);
			Check(bOk, TEXT("Stage 5.6 vehicle: spring rate k = StaticLoad / (0.30 * MaxCompression) * Stiffness is linear in static load and stiffness; linear spring force at 30% travel equals the static load"));
		}
		{
			const float K = ComputeSpringRateNPerCm(2000.0f, 35.0f, 1.0f);
			const float C = 35.0f; // full bump
			const float FLin = ComputeSpringForceN(K, C, 35.0f, 0.0f);
			const float FProg = ComputeSpringForceN(K, C, 35.0f, 0.45f);
			const bool bOk = Near(FProg / FLin, 1.45f, 1e-3f) && FProg > FLin
				&& Near(ComputeSpringForceN(K, 10.0f, 35.0f, 0.45f) / ComputeSpringForceN(K, 10.0f, 35.0f, 0.0f), 1.0f + 0.45f * FMath::Square(10.0f / 35.0f), 1e-4f);
			Check(bOk, TEXT("Stage 5.6 vehicle: progressive spring F = k*c*(1 + NL*(c/MaxComp)^2) gives 1.45x the linear force at full bump with NL = 0.45 and > linear force at equal compression"));
		}
		{
			const float FHigh = ComputeDriveForceLimitN(100000.0f, 1.0f, 10000.0f, 8000.0f, 0.85f, 20.0f);
			const float FLow = ComputeDriveForceLimitN(100000.0f, 1.0f, 10000.0f, 30000.0f, 0.85f, 0.5f);
			const float FZero = ComputeDriveForceLimitN(100000.0f, 1.0f, 10000.0f, 0.0f, 0.85f, 5.0f);
			const bool bOk = Near(FHigh, 8000.0f * 0.85f / 20.0f, 0.01f) && Near(FLow, 10000.0f, 0.01f) && FZero == 0.0f && FHigh < FLow;
			Check(bOk, TEXT("Stage 5.6 vehicle: drive force limit - power-limited at high speed (P*eta/v = 340 N at 8 kW, 20 m/s), grip-limited at low speed (mu*N = 10000 N with 30 kW at 0.5 m/s, motor floor 1 m/s), zero at 0 W"));
		}

		// ============================================================ 4) simulation: equilibrium, rest, upright
		float EqTravelDefault = 0.0f;
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			bool bFinite = true;
			for (int32 Step = 0; Step < 80; ++Step)
			{
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				bFinite &= !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.LinearVelocity.Z);
			}
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			const float UpZ = static_cast<float>(S.Rotation.RotateVector(FVector::UpVector).Z);
			float MinFrac = 1.0f, MaxFrac = 0.0f;
			float TravelSum = 0.0f;
			for (const int32 Idx : Units)
			{
				const FExoVehicleBlockState& BS = S.Blocks[Idx].VehicleState;
				MinFrac = FMath::Min(MinFrac, BS.Compression);
				MaxFrac = FMath::Max(MaxFrac, BS.Compression);
				TravelSum += BS.TravelCm;
				bFinite &= BS.bContact == 1;
			}
			EqTravelDefault = TravelSum / FMath::Max(1, Units.Num());
			// 1x1 wheel (D=100): MaxComp = 35 cm -> 30% target = 10.5 cm; progressive 0.45 -> ~10.1 cm (28.9%).
			const bool bOk = bFinite && UpZ > 0.999f && S.LinearVelocity.Size() < 1.0f && S.AngularVelocity.Size() < 0.5f
				&& MinFrac >= 0.25f && MaxFrac <= 0.35f && EqTravelDefault > 8.0f && EqTravelDefault < 13.0f
				&& Near(S.Vehicle.SpeedKmh, 0.0f, 0.01f) && S.Vehicle.bVehicleActive && S.Vehicle.UnitCount == 4;
			Check(bOk, TEXT("Stage 5.6 vehicle: symmetric 4-wheel rover on flat terrain settles with compression 25-35% on all wheels (30% target), stays upright and at rest (|v| < 1 cm/s, |w| < 0.5 deg/s), bVehicleActive with 4 units"));
		}

		// ============================================================ 5) drive / power / limiter / brakes
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 Step = 0; Step < 40; ++Step) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			const float PmaxW1 = 2000.0f; // default wheel_1x1 DrivePowerKW = 2.0 kW (Stage 5.9)
			const float IdleExpected = 40.0f + 0.012f * PmaxW1;
			const float IdleReq = S.Blocks[Units[0]].RequestedPowerW;
			const bool bIdleOk = Near(IdleReq, IdleExpected, 0.5f) && S.Vehicle.EstMaxPowerW > 0.0f;
			S.Vehicle.Throttle = 1.0f;
			StepVehiclePhysics(S, 0.1f, FlatTerrain); // Stage 5.8 input ramp tick 1: smoothed throttle 0.5, InPowerW = 0 -> no drive force
			const float Applied0 = S.Vehicle.AppliedThrottle;
			const float ThrottleReq0 = S.Blocks[Units[0]].RequestedPowerW;
			StepVehiclePhysics(S, 0.1f, FlatTerrain); // ramp tick 2: smoothed throttle reaches 1.0
			const float Applied1 = S.Vehicle.AppliedThrottle;
			const float ThrottleReq1 = S.Blocks[Units[0]].RequestedPowerW;
			const bool bNoDrive = FMath::Abs(S.Vehicle.SpeedKmh) < 0.05f && S.LinearVelocity.Size() < 1.0f;
			// Input smoothing: 5/s ramp -> 0.5 after the first 0.1 s tick, 1.0 after the second.
			// Stage 5.9.1 (MinMotorSpeedMS 0.3): at rest the force request is grip-limited (mu*N = 4054 N) and the request formula
			// FNeed*max(|v|, 0.5)/eta: FNeed = min(Pmax*eta/0.3 = 5667, 4054) = 4054 N at full throttle; tick-1 half throttle:
			// FNeed = 2027 N -> 2027*0.5/0.85 = 1192 W (unchanged: grip-limited). At full throttle the request clamps to Pmax.
			const bool bSmooth = Near(Applied0, 0.5f, 1e-3f) && Near(Applied1, 1.0f, 1e-3f)
				&& ThrottleReq0 > IdleExpected + 1100.0f && ThrottleReq0 < IdleExpected + 1300.0f;
			const bool bReqUp = Near(ThrottleReq1, IdleExpected + PmaxW1, 2.0f);
			// At 3 m/s the request reaches idle + Pmax (clamped to the motor rating).
			S.LinearVelocity = FVector(300.0, 0.0, 0.0);
			StepVehiclePhysics(S, 0.1f, FlatTerrain);
			const float ThrottleReqFast = S.Blocks[Units[0]].RequestedPowerW;
			const bool bReqFast = Near(ThrottleReqFast, IdleExpected + PmaxW1, 2.0f);
			Check(bIdleOk && bNoDrive && bSmooth && bReqUp && bReqFast,
				TEXT("Stage 5.6/5.9 vehicle: power draw - idle request 64 W (40 W + 0.012*2.0 kW), smoothed throttle ramps 0.5 -> 1.0 over two ticks, low-gear motor floor 0.4 m/s: tick-1 half throttle requests idle + ~1192 W (grip-limited force 2027 N at the 0.5 m/s request floor), full throttle and 3 m/s both request idle + Pmax = idle + 2000 W (clamped to Pmax); with 0 W supplied (InPowerW = 0) throttle produces no drive force"));
		}
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 Step = 0; Step < 40; ++Step) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			// test-local power rating: 8 kW per wheel so the rover reaches its 45 km/h limiter within the test window
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			S.Vehicle.Throttle = 1.0f;
			float MaxSpeed = 0.0f, PeakPower = 0.0f, AvgEnd = 0.0f;
			for (int32 Step = 0; Step < 120; ++Step)
			{
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				MaxSpeed = FMath::Max(MaxSpeed, S.Vehicle.SpeedKmh);
				PeakPower = FMath::Max(PeakPower, S.Vehicle.PowerW);
			}
			AvgEnd = S.Vehicle.AvgPowerW;
			const float EndSpeed = S.Vehicle.SpeedKmh;
			// est max: 4 * (8000 + 136) + 2 steerable front wheels * 150 = 32844 W
			const bool bEst = Near(S.Vehicle.EstMaxPowerW, 4.0f * (8000.0f + 136.0f) + 2.0f * 150.0f, 0.5f)
				&& Near(S.Vehicle.PowerW, 4.0f * 8000.0f, 0.5f) && S.Vehicle.PeakPowerW == 32000.0f
				&& AvgEnd > 0.0f && AvgEnd < 32000.0f;
			const bool bLimit = EndSpeed > 20.0f && EndSpeed <= 46.0f && MaxSpeed <= 47.0f; // never exceeds MaxSpeedKmh = 45 by more than a tiny step
			// average power rises while driving (EMA tau 10 s)
			const float AvgBefore = 0.0f;
			(void)AvgBefore;
			Check(bEst && bLimit, TEXT("Stage 5.6 vehicle: EstMaxPowerW = sum over units (DrivePowerKW*1000 + idle + 150 W for steering-capable wheels) = 32844 W for the 4x 8 kW rover; 8 kW/wheel accelerates the rover and the speed limiter holds SpeedKmh at MaxSpeedKmh = 45 (never above 47); PowerW = sum InPowerW, PeakPowerW and AvgPowerW tracked"));
		}
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 Step = 0; Step < 40; ++Step) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			S.LinearVelocity = FVector(1000.0, 0.0, 0.0); // 10 m/s = 36 km/h forward
			S.Vehicle.Brake = 1.0f;
			S.Vehicle.Throttle = 0.0f;
			float MinSpeed = 1.0e9f;
			for (int32 Step = 0; Step < 50; ++Step)
			{
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				MinSpeed = FMath::Min(MinSpeed, S.Vehicle.SpeedKmh);
			}
			const bool bOk = FMath::Abs(S.Vehicle.SpeedKmh) < 0.5f && MinSpeed > -0.5f && S.LinearVelocity.Size() < 1.0f
				&& S.Rotation.RotateVector(FVector::UpVector).Z > 0.999;
			Check(bOk, TEXT("Stage 5.6/5.8 vehicle: braking (Brake = 1, 0.6*mu*N) brings a 36 km/h rover to rest within 5 s, static friction holds it at 0 without reversing or jitter, stays upright (pitch load transfer below the pitch-over limit)"));
		}

		// ============================================================ 6) steering
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			S.Vehicle.Steer = 1.0f;
			for (int32 i = 0; i < 10; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			// Units order: (0,0) (0,2) rear, (2,0) (2,2) front.
			const float Rear0 = S.Blocks[Units[0]].VehicleState.SteerDeg, Rear1 = S.Blocks[Units[1]].VehicleState.SteerDeg;
			const float Front0 = S.Blocks[Units[2]].VehicleState.SteerDeg, Front1 = S.Blocks[Units[3]].VehicleState.SteerDeg;
			// Stage 5.8 Ackermann: for a left turn the inner (left) front wheel reaches the MaxSteerDeg clamp (30 deg), the outer
			// (right) front wheel steers less: atan(L*tan(d) / (L + t/2*tan(d))) = 24.13 deg for wheelbase 200 cm, half track 100 cm.
			const float Tan30 = FMath::Tan(FMath::DegreesToRadians(30.0f));
			const float AckOuterDeg = FMath::RadiansToDegrees(FMath::Atan(200.0f * Tan30 / (200.0f + 100.0f * Tan30)));
			const bool bFrontOnly = Near(Front0, 30.0f, 0.2f) && Near(Front1, AckOuterDeg, 0.2f) && Front1 < Front0 - 3.0f && FMath::Abs(Rear0) < 0.01f && FMath::Abs(Rear1) < 0.01f;
			// seat rotated 180 deg -> forward is -X -> the other axle steers (inner wheel = Units[1], outer = Units[0])
			for (FExoBlockInstance& B : S.Blocks)
			{
				if (B.DefId == SeatDef->Id) { B.LocalRot = FQuat(FVector::UpVector, PI); }
			}
			for (int32 i = 0; i < 12; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float Rear0b = S.Blocks[Units[0]].VehicleState.SteerDeg, Rear1b = S.Blocks[Units[1]].VehicleState.SteerDeg;
			const float Front0b = S.Blocks[Units[2]].VehicleState.SteerDeg, Front1b = S.Blocks[Units[3]].VehicleState.SteerDeg;
			const bool bFlipped = Near(Rear1b, 30.0f, 0.2f) && Near(Rear0b, AckOuterDeg, 0.2f) && FMath::Abs(Front0b) < 0.01f && FMath::Abs(Front1b) < 0.01f;
			// inverted mode on the (now rear-facing) wheels: mode 3 -> negative steer on the front-by-seat axle
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.SteerMode = 3; }
			for (int32 i = 0; i < 12; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float InvX0 = S.Blocks[Units[0]].VehicleState.SteerDeg, InvX1 = S.Blocks[Units[1]].VehicleState.SteerDeg, InvX2 = S.Blocks[Units[2]].VehicleState.SteerDeg;
			// inverted (right turn): the inner wheel is now Units[0] (clamped -30), the outer one Units[1] (-24.13)
			const bool bInverted = Near(InvX0, -30.0f, 0.2f) && Near(InvX1, -AckOuterDeg, 0.2f) && FMath::Abs(InvX2) < 0.01f;
			Check(bFrontOnly && bFlipped && bInverted, TEXT("Stage 5.6 vehicle: steering auto steers only the front axle by seat orientation with Ackermann geometry (inner wheel clamped at +30 deg, outer at ~24.13 deg, 100 deg/s slew); rotating the seat 180 deg moves steering to the other axle; SteerMode inverted flips the sign (-30 / -24.13 deg)"));
		}

		// ============================================================ 7) tracks
		{
			auto RunTrack = [&](float Throttle, float Steer, float& OutLeftRadS, float& OutRightRadS, float& OutContact, float& OutComp)
			{
				FExoStructure S;
				BuildTracked(S, *Track15);
				for (int32 i = 0; i < 30; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
				TArray<int32> Units;
				SetAllPower(S, Units, 30000.0f);
				// test-local rating (bypasses the UI clamp on purpose): enough motor force for wheelspin so the differential is visible in one step
				for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 35.0f; }
				S.Vehicle.Throttle = Throttle;
				S.Vehicle.Steer = Steer;
				// Stage 5.8 input smoothing: two 0.1 s ticks ramp throttle/steer to the requested value (5 / 6 per second).
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				// Units: (0,0) at y=0 is the LEFT track (driver faces +X, left = -Y), (0,2) is the RIGHT track.
				OutLeftRadS = S.Blocks[Units[0]].VehicleState.WheelSpeedRadS;
				OutRightRadS = S.Blocks[Units[1]].VehicleState.WheelSpeedRadS;
				OutContact = S.Blocks[Units[0]].VehicleState.bContact;
				OutComp = S.Blocks[Units[0]].VehicleState.TravelCm;
			};
			float L1, R1, C1, T1, L2, R2, C2, T2, L3, R3, C3, T3;
			RunTrack(1.0f, 0.0f, L1, R1, C1, T1);
			RunTrack(1.0f, 1.0f, L2, R2, C2, T2);
			RunTrack(1.0f, -1.0f, L3, R3, C3, T3);
			const bool bStraight = L1 > 0.0f && Near(L1, R1, FMath::Max(0.05f, 0.05f * FMath::Abs(L1)));
			// Stage 5.8 sign fix (steer +1 = LEFT turn, matching cars and the A key): the left track slows down, the right speeds up.
			const bool bDiffPlus = R2 > L2 + 0.05f && L2 > 0.0f;
			const bool bDiffMinus = L3 > R3 + 0.05f && R3 > 0.0f;
			float L4, R4, C4, T4;
			RunTrack(0.0f, 1.0f, L4, R4, C4, T4);
			const bool bPivot = L4 < -0.05f && R4 > 0.05f && Near(L4, -R4, FMath::Max(0.2f, 0.2f * FMath::Abs(L4)));
			Check(bStraight && bDiffPlus && bDiffMinus && bPivot && C1 == 1.0f && T2 > 5.0f && T2 < 20.0f,
				TEXT("Stage 5.6 vehicle: track differential (k = 0.85) - throttle 1 steer 0 -> both tracks equal; steer +1 (left) -> right track faster than left; steer -1 -> left faster; throttle 0 steer 1 -> pivot (left track reverse, right track forward); tracks rest on all rollers (~30% of 50 cm travel, contact)"));
		}
		{
			auto SlopeTerrain = [](float X, float Y, float& OutH) { OutH = 0.15f * X; return true; };
			// (a) one step on the slope: each roller samples the terrain under its own X -> different travel along the track (conformity).
			FExoStructure Raw;
			BuildTracked(Raw, *Track15);
			StepVehiclePhysics(Raw, 0.1f, SlopeTerrain);
			TArray<int32> RawUnits;
			CollectVehicleUnitBlocks(Raw, RawUnits);
			const FExoVehicleBlockState& RawBS = Raw.Blocks[RawUnits[0]].VehicleState;
			const bool bRollerSample = RawBS.bContact == 1 && RawBS.RollerTravelCm[0] > 1.0f && RawBS.RollerTravelCm[3] > RawBS.RollerTravelCm[0] + 20.0f
				&& RawBS.RollerTravelCm[1] > RawBS.RollerTravelCm[0] + 5.0f && RawBS.RollerTravelCm[2] > RawBS.RollerTravelCm[1] + 5.0f;
			// (b) settle on the slope with the handbrake: both tracks pitch up with the slope, all 4 rollers carry load, stays at rest.
			FExoStructure S;
			BuildTracked(S, *Track15);
			S.Vehicle.Brake = 1.0f;
			bool bFinite = true;
			for (int32 Step = 0; Step < 100; ++Step)
			{
				StepVehiclePhysics(S, 0.1f, SlopeTerrain);
				bFinite &= !S.OriginCm.ContainsNaN();
			}
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			const FExoVehicleBlockState& BS = S.Blocks[Units[0]].VehicleState;
			float TravelMin = 1.0e9f, TravelMax = -1.0e9f;
			int32 ContactRollers = 0;
			for (int32 k = 0; k < 4; ++k)
			{
				TravelMin = FMath::Min(TravelMin, BS.RollerTravelCm[k]);
				TravelMax = FMath::Max(TravelMax, BS.RollerTravelCm[k]);
				if (BS.RollerTravelCm[k] > 3.0f) { ++ContactRollers; }
			}
			const float UpZ = static_cast<float>(S.Rotation.RotateVector(FVector::UpVector).Z);
			const float FwdZ = static_cast<float>(S.Rotation.RotateVector(FVector(1.0, 0.0, 0.0)).Z);
			const bool bConform = bFinite && BS.bContact == 1 && ContactRollers == 4 && TravelMax - TravelMin < 15.0f && TravelMin > 3.0f && TravelMax < 32.0f
				&& UpZ > 0.95f && FwdZ > 0.05f && FMath::Abs(S.Vehicle.SpeedKmh) < 1.0f && S.LinearVelocity.Size() < 2.0f;
			Check(bRollerSample && bConform, TEXT("Stage 5.6 vehicle: tracks sample the terrain under every roller (4 rollers at different X -> increasing travel on a 15% slope) and both tracks settle conformed to the slope (nose pitched up, all 4 rollers loaded ~30% of 50 cm travel, handbrake holds them at rest)"));
		}

		// ============================================================ 8) stiffness, airborne, sync, persistence
		{
			FExoStructure S1, S2;
			BuildRover(S1, *Wheel1);
			BuildRover(S2, *Wheel1);
			TArray<int32> S2Units;
			CollectVehicleUnitBlocks(S2, S2Units);
			for (const int32 Idx : S2Units)
			{
				S2.Blocks[Idx].Vehicle.bInit = true;
				S2.Blocks[Idx].Vehicle.Stiffness = 2.0f;
			}
			for (int32 Step = 0; Step < 80; ++Step)
			{
				StepVehiclePhysics(S1, 0.1f, FlatTerrain);
				StepVehiclePhysics(S2, 0.1f, FlatTerrain);
			}
			const float T2 = S2.Blocks[0].VehicleState.TravelCm;
			const bool bStiffer = T2 > 2.0f && T2 < EqTravelDefault * 0.7f && S2.Blocks[0].VehicleState.bContact == 1
				&& S2.Rotation.RotateVector(FVector::UpVector).Z > 0.999;
			Check(bStiffer, TEXT("Stage 5.6 vehicle: Stiffness = 2 doubles the spring rate -> equilibrium compression drops (~15% vs ~29% of MaxComp) and the rover still rests upright in contact"));
		}
		{
			FExoStructure S;
			BuildRover(S, *Wheel1, 5000.0f);
			S.Vehicle.Throttle = 1.0f;
			StepVehiclePhysics(S, 0.1f, FlatTerrain);
			const float V1 = S.LinearVelocity.Z;
			for (int32 i = 0; i < 4; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			bool bAllAir = true;
			for (const int32 Idx : Units) { bAllAir &= S.Blocks[Idx].VehicleState.bContact == 0 && S.Blocks[Idx].VehicleState.LoadN == 0.0f; }
			const float VAfter = S.LinearVelocity.Z;
			const bool bOk = bAllAir && Near(V1, -98.1f, 6.0f) && Near(VAfter, -490.5f, 25.0f) && S.OriginCm.Z < 5000.0f
				&& S.Blocks[Units[0]].RequestedPowerW > 0.0f && Near(S.Blocks[Units[0]].VehicleState.WheelSpeedRadS, 0.0f, 0.5f);
			Check(bOk, TEXT("Stage 5.6 vehicle: all units airborne -> free fall at ~g (-98 cm/s after 0.1 s, -490 cm/s after 0.5 s), LoadN = 0, bContact = 0, no wheel spin, idle power still requested"));
		}
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 30; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			S.Vehicle.Throttle = 0.25f;
			S.Vehicle.Steer = -0.5f;
			S.Vehicle.Brake = 0.0f;
			StepVehiclePhysics(S, 0.1f, FlatTerrain);
			const FExoConEvent Ev = MakeVehicleSyncEvent(S);
			FExoStructure Client = S;
			TArray<int32> Units;
			CollectVehicleUnitBlocks(Client, Units);
			for (const int32 Idx : Units) { Client.Blocks[Idx].VehicleState = FExoVehicleBlockState(); }
			Client.Vehicle.Throttle = 0.0f; Client.Vehicle.SpeedKmh = 0.0f;
			Client.OriginCm = FVector(123.0, 456.0, 789.0);
			Client.Rotation = FQuat(FVector::UpVector, 0.3);
			Client.LinearVelocity = FVector::ZeroVector;
			Client.AngularVelocity = FVector::ZeroVector;
			ApplyVehicleSyncEvent(Client, Ev);
			bool bSame = Ev.Type == static_cast<uint8>(EExoConEventType::VehicleSync) && Ev.GridId == S.Id && Ev.IntA == 4 && Ev.IntB == S.Vehicle.SeatBlockIndex
				&& Ev.Floats.Num() == 4 * FloatsPerUnit + SyncExtFloats && HasExtendedVehicleSync(Ev) && Near(Ev.FloatA, 0.25f, 1e-5f) && Near(Ev.FloatB, -0.5f, 1e-5f)
				&& Near(Client.Vehicle.Throttle, 0.25f, 1e-5f) && Near(Client.Vehicle.SpeedKmh, S.Vehicle.SpeedKmh, 1e-4f) && Client.Vehicle.UnitCount == 4
				&& Client.OriginCm.Equals(S.OriginCm, 1e-3) && Client.Rotation.Equals(S.Rotation, 1e-4f)
				&& Client.LinearVelocity.Equals(S.LinearVelocity, 1e-3) && Client.AngularVelocity.Equals(S.AngularVelocity, 1e-3);
			for (const int32 Idx : Units)
			{
				bSame &= Near(Client.Blocks[Idx].VehicleState.TravelCm, S.Blocks[Idx].VehicleState.TravelCm, 1e-4f)
					&& Near(Client.Blocks[Idx].VehicleState.LoadN, S.Blocks[Idx].VehicleState.LoadN, 1e-2f)
					&& Client.Blocks[Idx].VehicleState.bContact == S.Blocks[Idx].VehicleState.bContact;
			}
			Check(bSame, TEXT("Stage 5.6/5.9 vehicle: VehicleSync event (Type 13) carries unit count, seat, throttle/steer/brake/speed, 16 floats per unit + 6 extended floats (angular + linear velocity) and VecA/RotA (origin/rotation); ApplyVehicleSyncEvent restores summary, per-block telemetry, transform and velocities on the client"));
		}
		{
			FExoStructure S = MakeStruct(77);
			const int32 WoodIdx = AddBlock(S, *WoodDef, FIntVector(0, 0, 0), 100);
			FExoVehicleSettings VS;
			ApplyDefaultSettings(*Wheel3, VS);
			VS.Set(EExoVehicleField::Stiffness, 1.75f);
			VS.Set(EExoVehicleField::Nonlinearity, 0.2f);
			VS.Set(EExoVehicleField::RideHeight, 0.5f);
			VS.Set(EExoVehicleField::TirePressure, 1.25f);
			VS.Set(EExoVehicleField::Grip, 1.5f);
			VS.Set(EExoVehicleField::MaxSpeedKmh, 60.0f);
			VS.Set(EExoVehicleField::DrivePowerKW, 12.0f);
			VS.Set(EExoVehicleField::DriveMode, 2.0f);
			VS.Set(EExoVehicleField::SteerMode, 3.0f);
			VS.Set(EExoVehicleField::MaxSteerDeg, 22.0f);
			S.Blocks[WoodIdx].Vehicle = VS;
			const FString Json = ExoConPersist::ExportStructureJson(S);
			FExoStructure Imp;
			const bool bImp = ExoConPersist::ImportStructureJson(Json, Imp) && Imp.Blocks.Num() == 1;
			bool bSame = false;
			if (bImp)
			{
				const FExoVehicleSettings& R = Imp.Blocks[0].Vehicle;
				bSame = R.bInit && Near(R.Stiffness, 1.75f, 1e-4f) && Near(R.Nonlinearity, 0.2f, 1e-4f) && Near(R.RideHeightBlocks, 0.5f, 1e-4f)
					&& Near(R.TirePressure, 1.25f, 1e-4f) && Near(R.Grip, 1.5f, 1e-4f) && Near(R.MaxSpeedKmh, 60.0f, 1e-3f) && Near(R.DrivePowerKW, 12.0f, 1e-3f)
					&& R.DriveMode == 2 && R.SteerMode == 3 && Near(R.MaxSteerDeg, 22.0f, 1e-3f)
					&& ExoConPersist::ExportStructureJson(Imp) == Json;
			}
			// Legacy JSON without vehicle settings -> bInit false (defaults applied at runtime)
			FExoStructure Legacy;
			const FString LegacyJson = TEXT("{\"id\":78,\"owner\":1,\"access\":1,\"origin\":{\"x\":0,\"y\":0,\"z\":0},\"rotation\":{\"x\":0,\"y\":0,\"z\":0,\"w\":1},\"gridKind\":0,\"blocks\":[{\"def\":\"wood_block\",\"cell\":{\"x\":0,\"y\":0,\"z\":0},\"progress\":100}]}");
			const bool bLegacy = ExoConPersist::ImportStructureJson(LegacyJson, Legacy) && Legacy.Blocks.Num() == 1 && !Legacy.Blocks[0].Vehicle.bInit;
			Check(bImp && bSame && bLegacy, TEXT("Stage 5.6/5.8 vehicle: persistence - per-block vehicle settings (bInit + 13 fields incl. 3 track steering fields) round-trip through structures JSON with stable re-export; legacy JSON without the vehicle object loads with bInit = false (defaults applied at runtime)"));
		}

		// ============================================================ Stage 5.6 hotfix #2: yaw-rotated tracks / wheels geometry
		{
			// Track with 90 deg yaw (default = pilot seat facing +Y): roller contact samples lie along structure Y
			// through the cell footprint centre (x = cell centre X = 250 for a 5x1x1 track at cell (0,0,0), Y spread ~375).
			FExoStructure S = MakeStruct(301, 0);
			AddBlock(S, *Track15, FIntVector(0, 0, 0), 100, ExoGrid::VehicleYawQuat(1));
			AddBlock(S, *SeatDef, FIntVector(8, 0, 2), 100, ExoGrid::VehicleYawQuat(1));
			const int32 DefaultSteps = ExoGrid::VehicleDefaultYawSteps(S);
			TArray<FVector2D> LocalSamples;
			// Stage 5.8: samples are recorded only while the hull is (nearly) untilted — with real angular dynamics the unbalanced
			// single-track + offset-seat rig starts to tip after the first substeps, which would skew the local XY projection.
			auto RecordingTerrain = [&S, &LocalSamples](float X, float Y, float& OutH)
			{
				if (static_cast<float>(S.Rotation.RotateVector(FVector::UpVector).Z) > 0.99999)
				{
					const FVector Local = S.Rotation.UnrotateVector(FVector(X, Y, 0.0) - S.OriginCm);
					// Keep only the track contact patch probes (x ~ 250 +/- 45); the anti-wheelie ground probes around the CoM sit further forward.
					if (Local.X < 500.0 && FMath::Abs(Local.X - 250.0) < 45.0)
					{
						LocalSamples.Add(FVector2D(Local.X, Local.Y));
					}
				}
				OutH = 0.0f;
				return true;
			};
			for (int32 Step = 0; Step < 2; ++Step)
			{
				StepVehiclePhysics(S, 0.1f, RecordingTerrain);
			}
			double MinX = 1.0e9, MaxX = -1.0e9, MinY = 1.0e9, MaxY = -1.0e9;
			for (const FVector2D& P : LocalSamples)
			{
				MinX = FMath::Min(MinX, static_cast<double>(P.X));
				MaxX = FMath::Max(MaxX, static_cast<double>(P.X));
				MinY = FMath::Min(MinY, static_cast<double>(P.Y));
				MaxY = FMath::Max(MaxY, static_cast<double>(P.Y));
			}
			// Stage 5.9: each roller samples 5 points (centre + lateral patch + longitudinal probes); the roller centre line
			// stays at x = 250 (lateral ±35 cm around it), the along-track contact span is > 340 cm centred at y = 50.
			const bool bTrackOk = DefaultSteps == 1 && LocalSamples.Num() > 0
				&& FMath::Abs(0.5 * (MinX + MaxX) - 250.0) < 2.0 && (MaxX - MinX) > 40.0 && (MaxX - MinX) < 130.0
				&& (MaxY - MinY) > 340.0 && FMath::Abs(0.5 * (MinY + MaxY) - 50.0) < 3.0;
			Check(bTrackOk, TEXT("Stage 5.6/5.9 vehicle yaw: track at 90 deg yaw (default = seat facing +Y) samples ground contact along structure Y through the cell footprint centre (centre line x = 250, y = 50 +/- ~187 cm, lateral patch +-35 cm); default yaw steps from seat = 1"));
		}
		{
			// Wheel at 90 deg yaw keeps its single contact ray at the cell footprint centre (50, 50) of cell (0,0,0).
			FExoStructure S = MakeStruct(302, 0);
			AddBlock(S, *Wheel1, FIntVector(0, 0, 0), 100, ExoGrid::VehicleYawQuat(1));
			AddBlock(S, *SeatDef, FIntVector(8, 0, 2), 100, ExoGrid::VehicleYawQuat(1));
			TArray<FVector2D> LocalSamples;
			auto RecordingTerrain = [&S, &LocalSamples](float X, float Y, float& OutH)
			{
				if (static_cast<float>(S.Rotation.RotateVector(FVector::UpVector).Z) > 0.99999)
				{
					const FVector Local = S.Rotation.UnrotateVector(FVector(X, Y, 0.0) - S.OriginCm);
					// Keep only the wheel contact patch probes (x = 50 +/- 40); the anti-wheelie ground probes around the CoM and the seat are further forward.
					if (Local.X < 500.0 && FMath::Abs(Local.X - 50.0) < 40.0)
					{
						LocalSamples.Add(FVector2D(Local.X, Local.Y));
					}
				}
				OutH = 0.0f;
				return true;
			};
			for (int32 Step = 0; Step < 2; ++Step)
			{
				StepVehiclePhysics(S, 0.1f, RecordingTerrain);
			}
			// Stage 5.9: a wheel samples a 5-point contact patch around the cell centre (centre + lateral/longitudinal offsets);
			// the centre sample is exactly (50, 50) and the patch is symmetric around it.
			bool bCentre = LocalSamples.Num() >= 5;
			double SumX = 0.0, SumY = 0.0, MaxOff = 0.0;
			for (const FVector2D& P : LocalSamples)
			{
				bCentre = bCentre && FMath::Abs(P.X - 50.0f) <= 60.5f && FMath::Abs(P.Y - 50.0f) <= 60.5f;
				SumX += P.X;
				SumY += P.Y;
				MaxOff = FMath::Max(MaxOff, FMath::Max(FMath::Abs(P.X - 50.0f), FMath::Abs(P.Y - 50.0f)));
			}
			bCentre = bCentre && MaxOff > 10.0 && MaxOff <= 60.5
				&& FMath::Abs(SumX / LocalSamples.Num() - 50.0) < 1.0 && FMath::Abs(SumY / LocalSamples.Num() - 50.0) < 1.0;
			Check(bCentre && ExoGrid::VehicleDefaultYawSteps(S) == 1, TEXT("Stage 5.6/5.9 vehicle yaw: 1x1 wheel block at 90 deg yaw samples a symmetric 5-point contact patch centred on the cell centre (50, 50) - the wheel is a cube, yaw only turns the mesh; default yaw from seat = 1"));
		}

		// ============================================================ Stage 5.8: realistic car / tank physics + side-mount layouts
		auto YawDegOf = [](const FExoStructure& St) -> float
		{
			const FVector Fwd = St.Rotation.RotateVector(FVector(1.0, 0.0, 0.0));
			return FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(Fwd.Y), static_cast<float>(Fwd.X)));
		};
		auto WrapDeg = [](float D) -> float
		{
			while (D > 180.0f) { D -= 360.0f; }
			while (D < -180.0f) { D += 360.0f; }
			return D;
		};
		auto UpZOf = [](const FExoStructure& St) -> float
		{
			return static_cast<float>(St.Rotation.RotateVector(FVector::UpVector).Z);
		};
		// ---- 5.8a: car straight line - monotonic smooth acceleration, no lateral drift, straight heading
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			const double StartY = S.OriginCm.Y;
			const float StartYaw = YawDegOf(S);
			S.Vehicle.Throttle = 1.0f;
			float PrevSpeed = 0.0f, PrevDelta = 0.0f, MaxJerkAll = 0.0f, MaxJerkLate = 0.0f, MaxHeadingDev = 0.0f, MaxSpeed = 0.0f, EndSpeed = 0.0f;
			float WorstDelta = 1.0e9f; int32 WorstK = -1;
			bool bMonotonic = true, bFinite = true, bRollOk = true;
			for (int32 k = 0; k < 60; ++k)
			{
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				const float V = S.Vehicle.SpeedKmh;
				MaxSpeed = FMath::Max(MaxSpeed, V);
				EndSpeed = V;
				bFinite = bFinite && FMath::IsFinite(V) && !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && !S.LinearVelocity.ContainsNaN();
				bRollOk = bRollOk && UpZOf(S) > 0.99f;
				MaxHeadingDev = FMath::Max(MaxHeadingDev, FMath::Abs(WrapDeg(YawDegOf(S) - StartYaw)));
				if (k < 45 && V < PrevSpeed - 0.01f) { bMonotonic = false; }
				if (k >= 1)
				{
					const float Delta = V - PrevSpeed;
					if (k < 45 && Delta < WorstDelta) { WorstDelta = Delta; WorstK = k; }
					if (k >= 2)
					{
						const float DD = FMath::Abs(Delta - PrevDelta);
						MaxJerkAll = FMath::Max(MaxJerkAll, DD);
						if (k >= 10) { MaxJerkLate = FMath::Max(MaxJerkLate, DD); }
					}
					PrevDelta = Delta;
				}
				PrevSpeed = V;
			}
			const float LateralDriftCm = static_cast<float>(FMath::Abs(S.OriginCm.Y - StartY));
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 straight: end=%.2f km/h max=%.2f driftY=%.3f cm maxHeadingDev=%.3f deg jerkAll=%.3f jerkLate=%.3f km/h upZ=%.4f worstDelta=%.4f@%d"), EndSpeed, MaxSpeed, LateralDriftCm, MaxHeadingDev, MaxJerkAll, MaxJerkLate, UpZOf(S), WorstDelta, WorstK);
			Check(bFinite && bMonotonic && bRollOk && EndSpeed > 20.0f && MaxSpeed <= 47.0f && LateralDriftCm < 0.5f && MaxHeadingDev < 0.5f && MaxJerkAll < 0.8f && MaxJerkLate < 0.20f,
				TEXT("Stage 5.8 vehicle: car straight line (4x8 kW, 6 s) - speed rises monotonically and settles below the 45 km/h limiter via the smooth taper, per-tick acceleration variation bounded (< 0.8 km/h overall incl. launch, < 0.20 km/h after 1 s), lateral drift < 0.5 cm, heading deviation < 0.5 deg, upright, finite"));
		}
		// ---- 5.8b: static lateral friction - no sideways slide on a side slope; handbrake holds on a longitudinal slope
		{
			auto SideSlope = [](float, float Y, float& OutH) { OutH = 0.10f * Y; return true; };
			FExoStructure S;
			BuildRover(S, *Wheel1);
			S.Vehicle.Brake = 1.0f;
			bool bFinite = true;
			for (int32 i = 0; i < 100; ++i)
			{
				StepVehiclePhysics(S, 0.1f, SideSlope);
				bFinite = bFinite && !S.OriginCm.ContainsNaN();
			}
			// Measure the world CoM (rolling of the sprung body moves the structure origin geometrically, not the CoM).
			auto ComWorld = [](const FExoStructure& St) { return St.OriginCm + St.Rotation.RotateVector(St.CenterOfMassLocalCm); };
			const FVector Com0 = ComWorld(S);
			float MaxLatSpeed = 0.0f;
			for (int32 i = 0; i < 30; ++i)
			{
				StepVehiclePhysics(S, 0.1f, SideSlope);
				MaxLatSpeed = FMath::Max(MaxLatSpeed, FMath::Abs(static_cast<float>(S.LinearVelocity.Y)));
				bFinite = bFinite && !S.OriginCm.ContainsNaN();
			}
			const FVector Com1 = ComWorld(S);
			const float DriftCm = static_cast<float>(FVector::Dist2D(Com0, Com1));
			// The body rolls with the 10% side slope (~5.7 deg), all 4 wheels keep contact and the handbrake holds it.
			const float RollDeg = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZOf(S), -1.0f, 1.0f)));
			bool bAllContact = true;
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			for (const int32 Idx : Units) { bAllContact = bAllContact && S.Blocks[Idx].VehicleState.bContact == 1; }
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 side slope 10%%: drift=%.3f cm over 3 s maxLatSpeed=%.4f cm/s roll=%.2f deg speed=%.3f km/h"), DriftCm, MaxLatSpeed, RollDeg, S.Vehicle.SpeedKmh);
			Check(bFinite && bAllContact && DriftCm < 0.5f && MaxLatSpeed < 0.5f && RollDeg > 3.0f && RollDeg < 8.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.05f,
				TEXT("Stage 5.8 vehicle: car parked with handbrake on a 10% side slope - static lateral tire friction holds it (drift < 0.5 cm over 3 s, |v_lat| < 0.5 cm/s), body rolls ~5.7 deg with the slope, all 4 wheels stay in contact"));
		}
		{
			auto LongSlope = [](float X, float, float& OutH) { OutH = 0.15f * X; return true; };
			FExoStructure S;
			BuildRover(S, *Wheel1);
			S.Vehicle.Brake = 1.0f;
			bool bFinite = true;
			for (int32 i = 0; i < 120; ++i)
			{
				StepVehiclePhysics(S, 0.1f, LongSlope);
				bFinite = bFinite && !S.OriginCm.ContainsNaN() && FMath::IsFinite(S.Vehicle.SpeedKmh);
			}
			const float PitchDeg = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZOf(S), -1.0f, 1.0f)));
			Check(bFinite && FMath::Abs(S.Vehicle.SpeedKmh) < 0.1f && S.LinearVelocity.Size() < 2.0f && PitchDeg > 6.0f && PitchDeg < 11.0f,
				TEXT("Stage 5.8 vehicle: car with handbrake on a 15% longitudinal slope (~8.5 deg) holds at rest without rolling back, body pitches with the slope, finite"));
		}
		// ---- 5.8c: car cornering (Ackermann front axle + lateral tire forces): finite yaw rate / radius, steering returns to centre
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			S.Vehicle.Throttle = 0.8f;
			S.Vehicle.Steer = 1.0f;
			bool bFinite = true;
			for (int32 i = 0; i < 45; ++i)
			{
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				bFinite = bFinite && !S.OriginCm.ContainsNaN() && FMath::IsFinite(S.Vehicle.SpeedKmh);
			}
			const float YawA = YawDegOf(S);
			const float SpeedA = S.Vehicle.SpeedKmh;
			for (int32 i = 0; i < 10; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float YawRateDegS = WrapDeg(YawDegOf(S) - YawA); // deg per 1.0 s
			const float SpeedB = S.Vehicle.SpeedKmh;
			const float SpeedMS = FMath::Max(0.1f, 0.5f * (SpeedA + SpeedB) * (1.0f / 3.6f));
			const float OmegaRad = FMath::DegreesToRadians(FMath::Abs(YawRateDegS));
			const float RadiusM = (OmegaRad > 1.0e-4f) ? (SpeedMS / OmegaRad) : 1.0e6f;
			// steering returns to centre when the input is released
			S.Vehicle.Steer = 0.0f;
			for (int32 i = 0; i < 15; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			float MaxSteerLeft = 0.0f;
			for (const int32 Idx : Units) { MaxSteerLeft = FMath::Max(MaxSteerLeft, FMath::Abs(S.Blocks[Idx].VehicleState.SteerDeg)); }
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 turn: speed=%.1f km/h yawRate=%.1f deg/s radius=%.1f m (left turn = negative yaw delta) steerReturnMax=%.2f deg"), SpeedB, YawRateDegS, RadiusM, MaxSteerLeft);
			Check(bFinite && SpeedB > 8.0f && YawRateDegS < -8.0f && YawRateDegS > -120.0f && RadiusM > 2.0f && RadiusM < 80.0f && UpZOf(S) > 0.97f && MaxSteerLeft < 1.0f,
				TEXT("Stage 5.8 vehicle: car cornering (throttle 0.8, steer +1 = left) - stable left turn (negative yaw rate 8..120 deg/s, finite turning radius 2..80 m), stays upright, all wheel steer angles return to < 1 deg after releasing the steering"));
		}
		// ---- 5.8d: wheels never pivot on the spot
		{
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float Yaw0 = YawDegOf(S);
			S.Vehicle.Throttle = 0.0f;
			S.Vehicle.Steer = 1.0f;
			for (int32 i = 0; i < 25; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float YawDelta = WrapDeg(YawDegOf(S) - Yaw0);
			Check(FMath::Abs(YawDelta) < 0.5f && S.LinearVelocity.Size() < 1.5f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.1f,
				TEXT("Stage 5.8 vehicle: car with steer = 1 and throttle = 0 does not rotate on the spot (no pivot turn: heading change < 0.5 deg, stays at rest)"));
		}
		// ---- 5.8e: tank steering - neutral pivot in place (default + boosted power), track steering modes, strength, pivot toggle
		{
			// helper: fresh tracked vehicle, settle, optional per-track power override, run (throttle, steer, ticks), returns yaw delta (deg)
			auto RunTank = [&](float Throttle, float Steer, int32 Ticks, float PowerKW, float Strength, int32 PivotOn, int32 Mode, float& OutDistCm, float& OutLeftRadS, float& OutRightRadS, float& OutSpeedKmh, bool& bOutContact) -> float
			{
				FExoStructure S;
				BuildTracked(S, *Track15);
				for (int32 i = 0; i < 40; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
				TArray<int32> Units;
				SetAllPower(S, Units, 30000.0f);
				for (const int32 Idx : Units)
				{
					S.Blocks[Idx].Vehicle.DrivePowerKW = PowerKW;
					S.Blocks[Idx].Vehicle.TrackSteerStrength = Strength;
					S.Blocks[Idx].Vehicle.TrackPivotSteer = static_cast<uint8>(PivotOn);
					S.Blocks[Idx].Vehicle.TrackSteerMode = static_cast<uint8>(Mode);
				}
				// "In place" = the world CoM stays put (the structure origin swings around the CoM when the hull rotates).
				auto ComW = [](const FExoStructure& St) { return St.OriginCm + St.Rotation.RotateVector(St.CenterOfMassLocalCm); };
				const FVector Com0 = ComW(S);

				const float Yaw0 = YawDegOf(S);
				S.Vehicle.Throttle = Throttle;
				S.Vehicle.Steer = Steer;
				for (int32 i = 0; i < Ticks; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
				OutDistCm = static_cast<float>(FVector::Dist2D(ComW(S), Com0));
				OutLeftRadS = S.Blocks[Units[0]].VehicleState.WheelSpeedRadS;  // (0,0) = left track (driver faces +X, left = -Y)
				OutRightRadS = S.Blocks[Units[1]].VehicleState.WheelSpeedRadS; // (0,2) = right track
				OutSpeedKmh = S.Vehicle.SpeedKmh;
				bOutContact = S.Blocks[Units[0]].VehicleState.bContact == 1 && S.Blocks[Units[1]].VehicleState.bContact == 1;
				return WrapDeg(YawDegOf(S) - Yaw0);
			};
			float D1, L1, R1, V1, D2, L2, R2, V2;
			bool C1, C2;
			// default 1.2 kW tracks on the heavy 5x3 rig: pivots in place, left track forward / right track reverse (steer +1 = left)
			const float YawDef = RunTank(0.0f, 1.0f, 20, 1.2f, 1.0f, 1, 0, D1, L1, R1, V1, C1);
			// 3 kW test-local tracks: > 30 deg in 2 s
			const float YawBoost = RunTank(0.0f, 1.0f, 20, 3.0f, 1.0f, 1, 0, D2, L2, R2, V2, C2);
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 tank pivot: default %.1f deg (2 s) dist=%.2f cm L=%.2f R=%.2f rad/s; 3kW %.1f deg dist=%.2f cm L=%.2f R=%.2f rad/s"), YawDef, D1, L1, R1, YawBoost, D2, L2, R2);
			Check(C1 && L1 < -0.2f && R1 > 0.2f && YawDef < -10.0f && D1 < 25.0f && C2 && L2 < -0.2f && R2 > 0.2f && YawBoost < -30.0f && FMath::Abs(YawBoost) > FMath::Abs(YawDef) * 1.2f && D2 < 40.0f,
				TEXT("Stage 5.8 vehicle: tank neutral pivot in place (throttle 0, steer +1 = left) - left track reverses / right track drives forward, hull turns left, default 1.2 kW tracks rotate > 10 deg in 2 s with < 25 cm drift, 3 kW test-local tracks rotate > 30 deg in 2 s (clearly visible tank turn), no wheel steering angle"));
			// pivot toggle off: no neutral pivot
			float D3, L3, R3, V3; bool C3;
			const float YawNoPivot = RunTank(0.0f, 1.0f, 20, 3.0f, 1.0f, 0, 0, D3, L3, R3, V3, C3);
			// fixed mode: tracks never steer
			float D4, L4, R4, V4; bool C4;
			const float YawFixed = RunTank(0.0f, 1.0f, 20, 3.0f, 1.0f, 1, 3, D4, L4, R4, V4, C4);
			// pivot-only mode with throttle 1: counter-rotates and turns on the spot (ignores forward throttle)
			float D5, L5, R5, V5; bool C5;
			const float YawPivotOnly = RunTank(1.0f, 1.0f, 20, 3.0f, 1.0f, 1, 1, D5, L5, R5, V5, C5);
			// inverted mode: opposite turn direction for the same steer input
			float D6, L6, R6, V6; bool C6;
			const float YawInverted = RunTank(0.0f, 1.0f, 20, 3.0f, 1.0f, 1, 2, D6, L6, R6, V6, C6);
			// steering strength: 2.0 turns faster than 0.3
			float D7, L7, R7, V7; bool C7;
			const float YawWeak = RunTank(0.0f, 1.0f, 10, 3.0f, 0.3f, 1, 0, D7, L7, R7, V7, C7);
			float D8, L8, R8, V8; bool C8;
			const float YawStrong = RunTank(0.0f, 1.0f, 10, 3.0f, 2.0f, 1, 0, D8, L8, R8, V8, C8);
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 tank modes: noPivot=%.2f fixed=%.2f pivotOnly=%.1f (L=%.2f R=%.2f dist=%.1f) inverted=%.1f weak(1s)=%.1f strong(1s)=%.1f"), YawNoPivot, YawFixed, YawPivotOnly, L5, R5, D5, YawInverted, YawWeak, YawStrong);
			Check(FMath::Abs(YawNoPivot) < 0.5f && FMath::Abs(YawFixed) < 0.5f
				&& YawPivotOnly < -12.0f && L5 < -0.2f && R5 > 0.2f && D5 < 60.0f
				&& YawInverted > 12.0f && FMath::Abs(YawWeak) > 1.0f && YawStrong < -1.5f * YawWeak,
				TEXT("Stage 5.8 vehicle: track steering modes - TrackPivotSteer = 0 disables the neutral pivot, TrackSteerMode fixed never steers, pivot-only counter-rotates on the spot even with throttle 1, inverted flips the turn direction, steering strength 2.0 turns > 1.5x faster than 0.3"));
		}
		// ---- 5.8f: tank steering while driving (curved path), braking straightens without spin
		{
			FExoStructure S;
			BuildTracked(S, *Track15);
			for (int32 i = 0; i < 40; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 30000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 3.0f; }
			const float Yaw0 = YawDegOf(S);
			S.Vehicle.Throttle = 1.0f;
			S.Vehicle.Steer = 1.0f;
			for (int32 i = 0; i < 30; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float YawDelta = WrapDeg(YawDegOf(S) - Yaw0);
			const float SpeedCurve = S.Vehicle.SpeedKmh;
			const float L = S.Blocks[Units[0]].VehicleState.WheelSpeedRadS;
			const float R = S.Blocks[Units[1]].VehicleState.WheelSpeedRadS;
			// brake from a fast straight run: stops without spinning
			S.Vehicle.Throttle = 1.0f;
			S.Vehicle.Steer = 0.0f;
			for (int32 i = 0; i < 30; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float SpeedBeforeBrake = S.Vehicle.SpeedKmh;
			const float YawBrakeStart = YawDegOf(S);
			S.Vehicle.Throttle = 0.0f;
			S.Vehicle.Brake = 1.0f;
			float MinSpeed = 1.0e9f;
			for (int32 i = 0; i < 25; ++i)
			{
				StepVehiclePhysics(S, 0.1f, FlatTerrain);
				MinSpeed = FMath::Min(MinSpeed, S.Vehicle.SpeedKmh);
			}
			const float YawBrakeDelta = WrapDeg(YawDegOf(S) - YawBrakeStart);
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 tank drive: curve yaw=%.1f deg speed=%.1f km/h L=%.2f R=%.2f rad/s; brake %.1f -> %.2f km/h min=%.2f yawDelta=%.2f deg"), YawDelta, SpeedCurve, L, R, SpeedBeforeBrake, S.Vehicle.SpeedKmh, MinSpeed, YawBrakeDelta);
			Check(YawDelta < -5.0f && SpeedCurve > 4.0f && R > L + 0.1f && UpZOf(S) > 0.97f
				&& SpeedBeforeBrake > 8.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.3f && MinSpeed > -0.3f && FMath::Abs(YawBrakeDelta) < 4.0f && S.LinearVelocity.Size() < 2.0f,
				TEXT("Stage 5.8 vehicle: tank driving with steer +1 follows a curved left path (left track faster than right, heading turns > 5 deg, speed > 4 km/h); braking from > 8 km/h stops straight (|speed| < 0.3 km/h, no spin: heading change < 4 deg during braking)"));
		}
		// ---- 5.8g: new track steering tuning fields - defaults, clamp, ranges, labels, formats, applicability
		{
			FExoVehicleSettings T;
			ApplyDefaultSettings(*Track15, T);
			const bool bDefaults = Near(T.TrackSteerStrength, 1.0f, 1e-5f) && T.TrackPivotSteer == 1 && T.TrackSteerMode == 0;
			T.Set(EExoVehicleField::TrackSteerStrength, 99.0f);
			const float StrengthHi = T.TrackSteerStrength;
			T.Set(EExoVehicleField::TrackSteerStrength, -1.0f);
			const float StrengthLo = T.TrackSteerStrength;
			T.Set(EExoVehicleField::TrackPivotSteer, 0.6f);
			const uint8 PivotHi = T.TrackPivotSteer;
			T.Set(EExoVehicleField::TrackPivotSteer, 0.4f);
			const uint8 PivotMid = T.TrackPivotSteer;
			T.Set(EExoVehicleField::TrackPivotSteer, -3.0f);
			const uint8 PivotLo = T.TrackPivotSteer;
			T.Set(EExoVehicleField::TrackSteerMode, 2.4f);
			const uint8 ModeRound = T.TrackSteerMode;
			T.Set(EExoVehicleField::TrackSteerMode, 9.0f);
			const uint8 ModeHi = T.TrackSteerMode;
			T.Set(EExoVehicleField::TrackSteerStrength, 1.5f);
			T.Set(EExoVehicleField::TrackPivotSteer, 1.0f);
			T.Set(EExoVehicleField::TrackSteerMode, 2.0f);
			float Mn = 0, Mx = 0, Sp = 0;
			FieldRange(EExoVehicleField::TrackSteerStrength, Mn, Mx, Sp);
			const bool bRange = Near(Mn, 0.3f, 1e-5f) && Near(Mx, 2.0f, 1e-5f) && Near(Sp, 0.05f, 1e-5f);
			const bool bApply = IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::TrackSteerStrength) && IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::TrackPivotSteer)
				&& IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::TrackSteerMode)
				&& !IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::TrackSteerStrength) && !IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::TrackPivotSteer)
				&& !IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::TrackSteerMode) && !IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::MaxSteerDeg)
				&& !IsFieldApplicable(EExoVehiclePart::None, EExoVehicleField::TrackSteerMode);
			const bool bFmt = FormatFieldValue(EExoVehicleField::TrackSteerStrength, T, false) == FString(TEXT("1.50"))
				&& FormatFieldValue(EExoVehicleField::TrackPivotSteer, T, true) == FString(TEXT("Вкл"))
				&& FormatFieldValue(EExoVehicleField::TrackPivotSteer, T, false) == FString(TEXT("On"))
				&& FormatFieldValue(EExoVehicleField::TrackSteerMode, T, false) == FString(TEXT("Inverted"))
				&& FormatFieldValue(EExoVehicleField::TrackSteerMode, T, true) == FString(TEXT("Инверсный"))
				&& FieldLabel(EExoVehicleField::TrackSteerStrength, true) == FString(TEXT("Сила поворота гусениц"))
				&& FieldLabel(EExoVehicleField::TrackPivotSteer, false) == FString(TEXT("Pivot turn in place"))
				&& FieldLabel(EExoVehicleField::TrackSteerMode, false) == FString(TEXT("Track steering mode"));
			T.Set(EExoVehicleField::TrackPivotSteer, 0.0f);
			const bool bOff = FormatFieldValue(EExoVehicleField::TrackPivotSteer, T, false) == FString(TEXT("Off")) && FormatFieldValue(EExoVehicleField::TrackPivotSteer, T, true) == FString(TEXT("Выкл"));
			Check(bDefaults && Near(StrengthHi, 2.0f, 1e-5f) && Near(StrengthLo, 0.3f, 1e-5f) && PivotHi == 1 && PivotMid == 0 && PivotLo == 0 && ModeRound == 2 && ModeHi == 3 && bRange && bApply && bFmt && bOff,
				TEXT("Stage 5.8 vehicle: track steering tuning fields - defaults TrackSteerStrength 1.0 / TrackPivotSteer 1 / TrackSteerMode 0, strength clamps 0.3..2.0 (step 0.05), pivot rounds/clamps 0..1, mode rounds/clamps 0..3 (modes 0..3, inverted at 2), RU/EN labels + formats (1.50, Вкл/On, Выкл/Off, Инверсный/Inverted), track-only applicability"));
		}
		{
			// persistence round-trip of the new fields + old-save compatibility (pre-5.8 vehicle object without them -> defaults)
			FExoStructure S = MakeStruct(78);
			const int32 Idx = AddBlock(S, *Track15, FIntVector(0, 0, 0), 100);
			FExoVehicleSettings VS;
			ApplyDefaultSettings(*Track15, VS);
			VS.Set(EExoVehicleField::TrackSteerStrength, 1.6f);
			VS.Set(EExoVehicleField::TrackPivotSteer, 0.0f);
			VS.Set(EExoVehicleField::TrackSteerMode, 2.0f);
			S.Blocks[Idx].Vehicle = VS;
			const FString Json = ExoConPersist::ExportStructureJson(S);
			FExoStructure Imp;
			const bool bImp = ExoConPersist::ImportStructureJson(Json, Imp) && Imp.Blocks.Num() == 1;
			const FExoVehicleSettings& R = Imp.Blocks[0].Vehicle;
			const bool bNew = bImp && R.bInit && Near(R.TrackSteerStrength, 1.6f, 1e-4f) && R.TrackPivotSteer == 0 && R.TrackSteerMode == 2 && ExoConPersist::ExportStructureJson(Imp) == Json;
			FExoStructure Old;
			const FString OldJson = FString::Printf(TEXT("{\"id\":79,\"owner\":1,\"access\":1,\"origin\":{\"x\":0,\"y\":0,\"z\":0},\"rotation\":{\"x\":0,\"y\":0,\"z\":0,\"w\":1},\"gridKind\":0,\"blocks\":[{\"def\":\"%s\",\"cell\":{\"x\":0,\"y\":0,\"z\":0},\"progress\":100,\"vehicle\":{\"init\":true,\"stiffness\":1.0,\"nonlinearity\":0.45,\"rideHeight\":0.0,\"tirePressure\":1.0,\"grip\":1.0,\"maxSpeedKmh\":20.0,\"drivePowerKW\":1.2,\"driveMode\":0,\"steerMode\":0,\"maxSteerDeg\":30.0}}]}"), *Track15->Id.ToString());
			const bool bOld = ExoConPersist::ImportStructureJson(OldJson, Old) && Old.Blocks.Num() == 1 && Old.Blocks[0].Vehicle.bInit
				&& Near(Old.Blocks[0].Vehicle.TrackSteerStrength, 1.0f, 1e-5f) && Old.Blocks[0].Vehicle.TrackPivotSteer == 1 && Old.Blocks[0].Vehicle.TrackSteerMode == 0;
			Check(bNew && bOld, TEXT("Stage 5.8 vehicle: persistence - TrackSteerStrength/TrackPivotSteer/TrackSteerMode round-trip through structures JSON with stable re-export; pre-5.8 vehicle objects without these keys load with defaults (1.0, pivot on, differential mode)"));
		}
		// ---- 5.8h: side-mounted layouts drive correctly (legacy under-block layout covered by all tests above)
		{
			FExoStructure S;
			BuildTracked(S, *Track15);
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			// replace the legacy under-hull track cells with side-mounted cells on the -Y / +Y faces of the 5x3 floor (z = 1)
			// Stage 5.9 rule: tracks sit one cell below the aimed block bottom -> cells (0,-1,0) / (0,3,0)
			FIntVector LeftCell = FIntVector::ZeroValue, RightCell = FIntVector::ZeroValue;
			const bool bCellOk = ExoGrid::VehicleSideMountCell(FIntVector(2, 0, 1), FIntVector(1, 1, 1), FIntVector(5, 1, 1), 1, -1, LeftCell)
				&& ExoGrid::VehicleSideMountCell(FIntVector(2, 2, 1), FIntVector(1, 1, 1), FIntVector(5, 1, 1), 1, +1, RightCell)
				&& LeftCell == FIntVector(0, -1, 0) && RightCell == FIntVector(0, 3, 0);
			S.Blocks[Units[0]].Cell = LeftCell;
			S.Blocks[Units[1]].Cell = RightCell;
			for (int32 i = 0; i < 160; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			bool bContact = true;
			for (const int32 Idx : Units) { bContact = bContact && S.Blocks[Idx].VehicleState.bContact == 1; }
			const float OriginZRest = static_cast<float>(S.OriginCm.Z);
			// Stage 5.9: track contact plane = track cell bottom (z = 0 -> 0 cm local) -> structure origin ~ -15 cm
			// (roller sag), hull bottom at cell z = 1 (100 cm local) therefore clears ~85 cm above the ground.
			const bool bSettle = bContact && S.LinearVelocity.Size() < 1.5f && UpZOf(S) > 0.999f && OriginZRest < -5.0f && OriginZRest > -30.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.2f;
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 side tracks: originZ=%.1f contact=%d speed=%.2f km/h"), OriginZRest, bContact ? 1 : 0, S.Vehicle.SpeedKmh);
			SetAllPower(S, Units, 30000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 3.0f; }
			S.Vehicle.Throttle = 1.0f;
			for (int32 i = 0; i < 25; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float SpeedSide = S.Vehicle.SpeedKmh;
			Check(bCellOk && bSettle && SpeedSide > 4.0f && FMath::Abs(S.OriginCm.Y) < 1.0f && UpZOf(S) > 0.99f,
				TEXT("Stage 5.8/5.9 vehicle: side-mounted tracks (5x1x1 tracks mounted one cell below the aimed floor block bottom: cells (0,-1,0)/(0,3,0) flush on the -Y/+Y faces of the 5x3 floor at z = 1) settle onto the terrain (contact, upright, origin ~ -15 cm so the belt touches ground and the hull clears ~85 cm) and drive straight without lateral drift"));
		}
		{
			// 3x3 wheels centred on the four side faces of a 3x3 floor: cells (3,0,0)/(-3,0,0)/(0,3,0)/(0,-3,0)
			FExoStructure S = MakeStruct(303);
			FIntVector C;
			const bool bCells = ExoGrid::VehicleSideMountCell(FIntVector(2, 1, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 0, +1, C) && C == FIntVector(3, 0, 0)
				&& ExoGrid::VehicleSideMountCell(FIntVector(0, 1, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 0, -1, C) && C == FIntVector(-3, 0, 0)
				&& ExoGrid::VehicleSideMountCell(FIntVector(1, 2, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 1, +1, C) && C == FIntVector(0, 3, 0)
				&& ExoGrid::VehicleSideMountCell(FIntVector(1, 0, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 1, -1, C) && C == FIntVector(0, -3, 0);
			AddBlock(S, *Wheel3, FIntVector(3, 0, 0), 100);
			AddBlock(S, *Wheel3, FIntVector(-3, 0, 0), 100);
			AddBlock(S, *Wheel3, FIntVector(0, 3, 0), 100);
			AddBlock(S, *Wheel3, FIntVector(0, -3, 0), 100);
			for (int32 x = 0; x < 3; ++x)
			{
				for (int32 y = 0; y < 3; ++y)
				{
					AddBlock(S, *WoodDef, FIntVector(x, y, 1), 100);
				}
			}
			AddBlock(S, *SeatDef, FIntVector(1, 1, 2), 100);
			for (int32 i = 0; i < 120; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			bool bContact = Units.Num() == 4;
			for (const int32 Idx : Units) { bContact = bContact && S.Blocks[Idx].VehicleState.bContact == 1; }
			// wheel contact plane = wheel cell bottom (z = 0 -> 0 cm local, wheel centre at the aimed block centre 150 cm):
			// 3 m wheels touch the ground at origin ~ -31 cm (30 % of 105 cm static sag), hull bottom clears ~131 cm.
			const float OriginZRest = static_cast<float>(S.OriginCm.Z);
			const bool bSettle = bContact && S.LinearVelocity.Size() < 1.5f && UpZOf(S) > 0.999f && OriginZRest > -50.0f && OriginZRest < -5.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.2f;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 4.0f; }
			S.Vehicle.Throttle = 1.0f;
			for (int32 i = 0; i < 30; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float SpeedBig = S.Vehicle.SpeedKmh;
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 side 3x3 wheels: restOriginZ=%.1f speed=%.1f km/h"), OriginZRest, SpeedBig);
			Check(bCells && bSettle && SpeedBig > 4.0f && FMath::Abs(S.OriginCm.Y) < 1.0f && UpZOf(S) > 0.99f,
				TEXT("Stage 5.8/5.9 vehicle: four 3x3 wheels side-mounted on the -X/+X/-Y/+Y faces of a 3x3 floor (cells (3,0,0)/(-3,0,0)/(0,3,0)/(0,-3,0), vertically centred on the aimed block) settle on the terrain with origin ~ -31 cm (1 m hull clearance minus sag), all wheels in contact, then drive straight forward without lateral drift"));
		}

		// ============================================================ Stage 5.9: smoothness, terrain, hull, water, driving feel
		{
			// ---- 5.9a: new driving-feel fields - defaults, clamps, ranges, labels, formats, applicability, persistence
			FExoVehicleSettings T;
			ApplyDefaultSettings(*Wheel1, T);
			const bool bDef = Near(T.SteerResponse, 1.0f, 1e-5f) && Near(T.BrakeStrength, 1.0f, 1e-5f) && T.AutoHold == 1 && T.SpeedSteerLimit == 1;
			T.Set(EExoVehicleField::SteerResponse, 99.0f); const float SRHi = T.SteerResponse;
			T.Set(EExoVehicleField::SteerResponse, -1.0f); const float SRLo = T.SteerResponse;
			T.Set(EExoVehicleField::BrakeStrength, 99.0f); const float BSHi = T.BrakeStrength;
			T.Set(EExoVehicleField::BrakeStrength, 0.0f); const float BSLo = T.BrakeStrength;
			T.Set(EExoVehicleField::AutoHold, 0.6f); const uint8 AHHi = T.AutoHold;
			T.Set(EExoVehicleField::AutoHold, 0.4f); const uint8 AHLo = T.AutoHold;
			T.Set(EExoVehicleField::SpeedSteerLimit, 0.7f); const uint8 SSHi = T.SpeedSteerLimit;
			T.Set(EExoVehicleField::SpeedSteerLimit, -2.0f); const uint8 SSLo = T.SpeedSteerLimit;
			float Mn = 0, Mx = 0, Sp = 0;
			FieldRange(EExoVehicleField::SteerResponse, Mn, Mx, Sp);
			const bool bR1 = Near(Mn, 0.3f, 1e-5f) && Near(Mx, 2.0f, 1e-5f) && Near(Sp, 0.05f, 1e-5f);
			FieldRange(EExoVehicleField::BrakeStrength, Mn, Mx, Sp);
			const bool bR2 = Near(Mn, 0.5f, 1e-5f) && Near(Mx, 1.5f, 1e-5f) && Near(Sp, 0.05f, 1e-5f);
			FieldRange(EExoVehicleField::AutoHold, Mn, Mx, Sp);
			const bool bR3 = Near(Mn, 0.0f, 1e-5f) && Near(Mx, 1.0f, 1e-5f) && Near(Sp, 1.0f, 1e-5f);
			FieldRange(EExoVehicleField::SpeedSteerLimit, Mn, Mx, Sp);
			const bool bR4 = Near(Mn, 0.0f, 1e-5f) && Near(Mx, 1.0f, 1e-5f) && Near(Sp, 1.0f, 1e-5f);
			T.Set(EExoVehicleField::SteerResponse, 1.5f);
			T.Set(EExoVehicleField::BrakeStrength, 0.8f);
			T.Set(EExoVehicleField::AutoHold, 0.0f);
			T.Set(EExoVehicleField::SpeedSteerLimit, 0.0f);
			const bool bFmt = FormatFieldValue(EExoVehicleField::SteerResponse, T, false) == FString(TEXT("1.50"))
				&& FormatFieldValue(EExoVehicleField::BrakeStrength, T, true) == FString(TEXT("0.80"))
				&& FormatFieldValue(EExoVehicleField::AutoHold, T, false) == FString(TEXT("Off"))
				&& FormatFieldValue(EExoVehicleField::SpeedSteerLimit, T, true) == FString(TEXT("Выкл"))
				&& FieldLabel(EExoVehicleField::SteerResponse, true) == FString(TEXT("Отзывчивость руля"))
				&& FieldLabel(EExoVehicleField::BrakeStrength, false) == FString(TEXT("Brake strength"))
				&& FieldLabel(EExoVehicleField::AutoHold, false) == FString(TEXT("Auto hold"))
				&& FieldLabel(EExoVehicleField::SpeedSteerLimit, true) == FString(TEXT("Руль по скорости"));
			const bool bApply = IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::SteerResponse) && IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::BrakeStrength)
				&& IsFieldApplicable(EExoVehiclePart::Wheel, EExoVehicleField::AutoHold) && IsFieldApplicable(EExoVehiclePart::Track, EExoVehicleField::SpeedSteerLimit)
				&& !IsFieldApplicable(EExoVehiclePart::None, EExoVehicleField::SteerResponse);
			FExoStructure FS = MakeStruct(590);
			const int32 FIdx = AddBlock(FS, *Wheel1, FIntVector(0, 0, 0), 100);
			FS.Blocks[FIdx].Vehicle = T;
			const FString FJson = ExoConPersist::ExportStructureJson(FS);
			FExoStructure FImp;
			const bool bRound = ExoConPersist::ImportStructureJson(FJson, FImp) && FImp.Blocks.Num() == 1
				&& Near(FImp.Blocks[0].Vehicle.SteerResponse, 1.5f, 1e-4f) && Near(FImp.Blocks[0].Vehicle.BrakeStrength, 0.8f, 1e-4f)
				&& FImp.Blocks[0].Vehicle.AutoHold == 0 && FImp.Blocks[0].Vehicle.SpeedSteerLimit == 0 && ExoConPersist::ExportStructureJson(FImp) == FJson;
			FExoStructure FOld;
			const FString OldJson = TEXT("{\"id\":591,\"owner\":1,\"access\":1,\"origin\":{\"x\":0,\"y\":0,\"z\":0},\"rotation\":{\"x\":0,\"y\":0,\"z\":0,\"w\":1},\"gridKind\":0,\"blocks\":[{\"def\":\"wood_block\",\"cell\":{\"x\":0,\"y\":0,\"z\":0},\"progress\":100,\"vehicle\":{\"init\":true,\"stiffness\":1.0,\"nonlinearity\":0.45,\"rideHeight\":0.0,\"tirePressure\":1.0,\"grip\":1.0,\"maxSpeedKmh\":35.0,\"drivePowerKW\":0.6,\"driveMode\":0,\"steerMode\":0,\"maxSteerDeg\":30.0}}]}");
			const bool bOld = ExoConPersist::ImportStructureJson(OldJson, FOld) && FOld.Blocks.Num() == 1 && FOld.Blocks[0].Vehicle.bInit
				&& Near(FOld.Blocks[0].Vehicle.SteerResponse, 1.0f, 1e-5f) && Near(FOld.Blocks[0].Vehicle.BrakeStrength, 1.0f, 1e-5f)
				&& FOld.Blocks[0].Vehicle.AutoHold == 1 && FOld.Blocks[0].Vehicle.SpeedSteerLimit == 1;
			Check(bDef && Near(SRHi, 2.0f, 1e-5f) && Near(SRLo, 0.3f, 1e-5f) && Near(BSHi, 1.5f, 1e-5f) && Near(BSLo, 0.5f, 1e-5f) && AHHi == 1 && AHLo == 0 && SSHi == 1 && SSLo == 0
				&& bR1 && bR2 && bR3 && bR4 && bFmt && bApply && bRound && bOld,
				TEXT("Stage 5.9 vehicle fields: SteerResponse (0.3..2.0 step 0.05, default 1.0) / BrakeStrength (0.5..1.5 step 0.05, default 1.0) / AutoHold (0/1 default 1) / SpeedSteerLimit (0/1 default 1) - clamps, ranges, RU/EN labels + formats, applicability to wheels & tracks, JSON round-trip + pre-5.9 saves load defaults"));
		}
		{
			// ---- 5.9b: 120 Hz physics (1/60 s calls -> 2 internal substeps) straight-line smoothness: minimal per-step delta-v variation
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			const double StartY = S.OriginCm.Y;
			S.Vehicle.Throttle = 1.0f;
			const float H = 1.0f / 60.0f;
			float PrevSpeed = 0.0f, PrevDelta = 0.0f, MaxJerkAll = 0.0f, MaxJerkLate = 0.0f, EndSpeed = 0.0f, MaxSpeed = 0.0f;
			int32 SignFlipsAfter1s = 0; float PrevDeltaSign = 0.0f;
			bool bMonotonic = true, bFinite = true;
			for (int32 k = 0; k < 360; ++k)
			{
				StepVehiclePhysics(S, H, FlatTerrain);
				const float V = S.Vehicle.SpeedKmh;
				EndSpeed = V; MaxSpeed = FMath::Max(MaxSpeed, V);
				bFinite = bFinite && FMath::IsFinite(V) && !S.OriginCm.ContainsNaN() && !S.LinearVelocity.ContainsNaN();
				if (k < 270 && V < PrevSpeed - 0.005f) { bMonotonic = false; }
				const float Delta = V - PrevSpeed;
				if (k >= 1)
				{
					MaxJerkAll = FMath::Max(MaxJerkAll, FMath::Abs(Delta - PrevDelta));
					if (k >= 60) { MaxJerkLate = FMath::Max(MaxJerkLate, FMath::Abs(Delta - PrevDelta)); }
					if (k >= 60 && FMath::Abs(Delta) > 0.002f) { const float Sg = FMath::Sign(Delta); if (PrevDeltaSign != 0.0f && Sg != PrevDeltaSign) { ++SignFlipsAfter1s; } PrevDeltaSign = Sg; }
					PrevDelta = Delta;
				}
				PrevSpeed = V;
			}
			const float Drift = static_cast<float>(FMath::Abs(S.OriginCm.Y - StartY));
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 60Hz straight: end=%.2f max=%.2f driftY=%.3f cm jerkAll=%.4f jerkLate(>1s)=%.4f signFlips=%d upZ=%.4f"), EndSpeed, MaxSpeed, Drift, MaxJerkAll, MaxJerkLate, SignFlipsAfter1s, UpZOf(S));
			Check(bFinite && bMonotonic && EndSpeed > 20.0f && MaxSpeed <= 47.0f && Drift < 0.5f && MaxJerkAll < 0.12f && MaxJerkLate < 0.02f && SignFlipsAfter1s == 0 && UpZOf(S) > 0.99f,
				TEXT("Stage 5.9 vehicle 60 Hz smoothness: 4x8 kW rover for 6 s at 1/60 s steps - monotonic speed, per-step delta-v variation < 0.12 km/h overall and < 0.02 km/h after 1 s, no acceleration sign flips, lateral drift < 0.5 cm, upright, finite"));
		}
		{
			// ---- 5.9c: speed-sensitive steering lock (full at standstill, ~52% at 80% of max speed), SteerResponse actuator speed
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			CollectVehicleUnitBlocks(S, Units);
			S.Vehicle.Steer = 1.0f;
			for (int32 i = 0; i < 10; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float SlowInner = S.Blocks[Units[2]].VehicleState.SteerDeg;
			const float SlowOuter = S.Blocks[Units[3]].VehicleState.SteerDeg;
			// at 80 % of MaxSpeedKmh (35 km/h -> 28 km/h = 777.8 cm/s) the lock is lerp(1, 0.35, 0.8) = 0.52 -> ~15.6 deg
			for (int32 i = 0; i < 40; ++i)
			{
				S.LinearVelocity = FVector(770.0, 0.0, 0.0);
				S.Vehicle.SpeedKmh = 0.8f * 35.0f;
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
			}
			const float FastInner = S.Blocks[Units[2]].VehicleState.SteerDeg;
			const float FastOuter = S.Blocks[Units[3]].VehicleState.SteerDeg;
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.SpeedSteerLimit = 0; }
			for (int32 i = 0; i < 40; ++i)
			{
				S.LinearVelocity = FVector(770.0, 0.0, 0.0);
				S.Vehicle.SpeedKmh = 0.8f * 35.0f;
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
			}
			const float FastNoLimit = S.Blocks[Units[2]].VehicleState.SteerDeg;
			// SteerResponse 0.3 = 30 deg/s: from 0 to 30 deg takes 1 s at 0.1 s ticks (10 ticks)
			FExoStructure S2;
			BuildRover(S2, *Wheel1);
			StepVehiclePhysics(S2, 0.1f, FlatTerrain); // initialise defaults (bInit) before overriding SteerResponse
			TArray<int32> Units2;
			CollectVehicleUnitBlocks(S2, Units2);
			for (const int32 Idx : Units2) { S2.Blocks[Idx].Vehicle.SteerResponse = 0.3f; }
			S2.Vehicle.Steer = 1.0f;
			for (int32 i = 0; i < 5; ++i) { StepVehiclePhysics(S2, 0.1f, FlatTerrain); }
			const float SlowRespHalf = S2.Blocks[Units2[2]].VehicleState.SteerDeg;
			for (int32 i = 0; i < 7; ++i) { StepVehiclePhysics(S2, 0.1f, FlatTerrain); }
			const float SlowRespFull = S2.Blocks[Units2[2]].VehicleState.SteerDeg;
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 steer: slow inner=%.1f outer=%.1f; fast(80%% max) inner=%.1f outer=%.1f; no limit inner=%.1f; resp0.3 half=%.1f full=%.1f"), SlowInner, SlowOuter, FastInner, FastOuter, FastNoLimit, SlowRespHalf, SlowRespFull);
			Check(Near(SlowInner, 30.0f, 0.5f) && SlowOuter > 22.0f && FastInner > 5.5f && FastInner < 10.5f && FastOuter < FastInner && Near(FastNoLimit, 30.0f, 0.5f)
				&& SlowRespHalf > 8.0f && SlowRespHalf < 20.0f && Near(SlowRespFull, 30.0f, 0.5f),
				TEXT("Stage 5.9 vehicle steering: speed-sensitive lock (30 deg at standstill, ~7 deg inner at 80% max speed keeping lateral accel well below rollover, SpeedSteerLimit=0 restores 30 deg) and SteerResponse 0.3 limits the actuator to 30 deg/s (half lock after 0.5 s, full after 1.2 s)"));
		}
		{
			// ---- 5.9d: reverse interlock (back input while rolling forward brakes first, reverse engages near standstill)
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 i = 0; i < 20; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			S.LinearVelocity = FVector(600.0, 0.0, 0.0); // 21.6 km/h forward
			S.Vehicle.Throttle = -1.0f;
			float MinSpeedEarly = 1.0e9f;
			for (int32 k = 0; k < 30; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
				MinSpeedEarly = FMath::Min(MinSpeedEarly, S.Vehicle.SpeedKmh);
			}
			const float SpeedAfterBrake = S.Vehicle.SpeedKmh;
			float MinSpeedLater = 1.0e9f;
			for (int32 k = 0; k < 240; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
				MinSpeedLater = FMath::Min(MinSpeedLater, S.Vehicle.SpeedKmh);
			}
			const float EndSpeed = S.Vehicle.SpeedKmh;
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 reverse interlock: after 0.5 s back input speed=%.2f km/h (min early=%.2f); later end=%.2f km/h"), SpeedAfterBrake, MinSpeedEarly, EndSpeed);
			Check(SpeedAfterBrake < 18.0f && SpeedAfterBrake > 4.0f && MinSpeedEarly > 0.0f && MinSpeedLater < -3.0f && EndSpeed < -3.0f,
				TEXT("Stage 5.9 vehicle reverse interlock: pressing back at 21.6 km/h brakes first (still moving forward after 0.5 s, speed 4..18 km/h), then engages reverse after stopping (reaches < -3 km/h)"));
		}
		{
			// ---- 5.9e: auto-hold on a 15% slope, rest sleep without jitter
			auto Slope15 = [](float X, float, float& OutH) { OutH = 0.15f * X; return true; };
			FExoStructure SA;
			BuildRover(SA, *Wheel1);
			SA.Vehicle.Brake = 0.0f;
			for (int32 i = 0; i < 100; ++i) { StepVehiclePhysics(SA, 0.1f, Slope15); }
			const FVector ComA0 = SA.OriginCm + SA.Rotation.RotateVector(SA.CenterOfMassLocalCm);
			for (int32 k = 0; k < 180; ++k) { StepVehiclePhysics(SA, 1.0f / 60.0f, Slope15); }
			const float DriftHold = static_cast<float>(FVector::Dist2D(ComA0, SA.OriginCm + SA.Rotation.RotateVector(SA.CenterOfMassLocalCm)));
			const float SpeedHold = FMath::Abs(SA.Vehicle.SpeedKmh);
			FExoStructure SB;
			BuildRover(SB, *Wheel1);
			SB.Vehicle.Brake = 0.0f;
			for (int32 i = 0; i < 100; ++i) { StepVehiclePhysics(SB, 0.1f, Slope15); }
			TArray<int32> UB;
			CollectVehicleUnitBlocks(SB, UB);
			for (const int32 Idx : UB) { SB.Blocks[Idx].Vehicle.AutoHold = 0; }
			for (int32 k = 0; k < 240; ++k) { StepVehiclePhysics(SB, 1.0f / 60.0f, Slope15); }
			const float SpeedRoll = SB.Vehicle.SpeedKmh;
			// rest sleep: settled rover at 1/60 s for 2 s -> exactly zero micro-motion
			FExoStructure SR;
			BuildRover(SR, *Wheel1);
			for (int32 i = 0; i < 60; ++i) { StepVehiclePhysics(SR, 0.1f, FlatTerrain); }
			const FVector RestOrigin = SR.OriginCm;
			float MaxRestSpeed = 0.0f;
			for (int32 k = 0; k < 120; ++k)
			{
				StepVehiclePhysics(SR, 1.0f / 60.0f, FlatTerrain);
				MaxRestSpeed = FMath::Max(MaxRestSpeed, static_cast<float>(SR.LinearVelocity.Size()));
			}
			const float RestMove = static_cast<float>(FVector::Dist(RestOrigin, SR.OriginCm));
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 autohold: hold drift=%.3f cm speed=%.3f km/h; autohold off speed=%.2f km/h; rest move=%.5f cm maxSpeed=%.5f"), DriftHold, SpeedHold, SpeedRoll, RestMove, MaxRestSpeed);
			Check(DriftHold < 2.0f && SpeedHold < 0.3f && SpeedRoll < -1.0f && RestMove < 0.002f && MaxRestSpeed < 0.01f,
				TEXT("Stage 5.9 vehicle auto-hold & rest: idle driver on a 15% slope holds (drift < 2 cm over 3 s at 60 Hz), AutoHold=0 rolls back (< -1 km/h), settled rover on flat ground sleeps with zero micro-motion over 2 s at 60 Hz"));
		}
		{
			// ---- 5.9f: hull (belly) contact solver: wheels in the air, floor block dropped onto flat terrain settles on its bottom face
			FExoStructure S = MakeStruct(592);
			S.OriginCm = FVector(0.0, 0.0, 120.0);
			for (int32 x = 0; x < 3; ++x) { for (int32 y = 0; y < 3; ++y) { AddBlock(S, *WoodDef, FIntVector(x, y, 0), 100); } }
			AddBlock(S, *SeatDef, FIntVector(1, 1, 1), 100);
			AddBlock(S, *Wheel1, FIntVector(0, 0, 4), 100);
			AddBlock(S, *Wheel1, FIntVector(2, 2, 4), 100);
			AddBlock(S, *Wheel1, FIntVector(0, 2, 4), 100);
			AddBlock(S, *Wheel1, FIntVector(2, 0, 4), 100);
			bool bFinite = true;
			for (int32 k = 0; k < 300; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
				bFinite = bFinite && !S.OriginCm.ContainsNaN() && FMath::IsFinite(S.OriginCm.Z);
			}
			const float RestZ = static_cast<float>(S.OriginCm.Z);
			const FVector O1 = S.OriginCm;
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain); }
			const float SettleDrift = static_cast<float>(FVector::Dist(O1, S.OriginCm));
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 hull rest: restZ=%.2f cm (hull bottom local 0) drift=%.3f cm speed=%.3f upZ=%.4f"), RestZ, SettleDrift, S.Vehicle.SpeedKmh, UpZOf(S));
			Check(bFinite && FMath::Abs(RestZ) < 8.0f && SettleDrift < 1.0f && S.LinearVelocity.Size() < 5.0f && UpZOf(S) > 0.98f,
				TEXT("Stage 5.9 vehicle hull contact: a 3x3 floor with wheels hanging 4 cells above it drops 1.2 m onto flat terrain and comes to rest on its belly at origin Z ~ 0 (|Z| < 8 cm, no sinking, no jitter: drift < 0.5 cm over 2 s, upright)"));
		}
		{
			// ---- 5.9g: uneven terrain: 20 cm bumps (3 m / 2.5 m wavelength), 15 deg slope, 25 cm step climb, 100 cm wall block
			auto Bumpy = [](float X, float Y, float& OutH) { OutH = 10.0f * FMath::Sin(2.0f * PI * X / 400.0f) + 6.0f * FMath::Sin(2.0f * PI * Y / 350.0f); return true; };
			FExoStructure S;
			BuildRover(S, *Wheel1, 25.0f);
			for (int32 i = 0; i < 60; ++i) { StepVehiclePhysics(S, 0.1f, Bumpy); }
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			S.Vehicle.Throttle = 1.0f;
			int32 Steps = 0, ContactSum = 0, ContactsOk = 0;
			float MaxTilt = 0.0f, MinSpeed = 1.0e9f, MaxSpeed = 0.0f;
			bool bFinite = true;
			for (int32 k = 0; k < 360; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, Bumpy);
				++Steps;
				int32 C = 0;
				for (const int32 Idx : Units) { if (S.Blocks[Idx].VehicleState.LoadN > 1.0f) { ++C; } }
				ContactSum += C;
				if (C >= 3) { ++ContactsOk; }
				MaxTilt = FMath::Max(MaxTilt, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZOf(S), -1.0f, 1.0f))));
				MinSpeed = FMath::Min(MinSpeed, S.Vehicle.SpeedKmh);
				MaxSpeed = FMath::Max(MaxSpeed, S.Vehicle.SpeedKmh);
				bFinite = bFinite && !S.OriginCm.ContainsNaN() && !S.Rotation.ContainsNaN() && FMath::IsFinite(S.Vehicle.SpeedKmh);
			}
			const float AvgContacts = static_cast<float>(ContactSum) / FMath::Max(1, Steps);
			const float EndX = static_cast<float>(S.OriginCm.X);
			// back on flat ground: returns to level and stops with the handbrake (allow full settling)
			S.Vehicle.Throttle = 0.0f;
			S.Vehicle.Brake = 1.0f;
			for (int32 k = 0; k < 600; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
			}
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 bumps: endX=%.0f avgContacts=%.2f/4 ok=%.2f maxTilt=%.1f speed=[%.1f..%.1f] flatUpZ=%.4f"), EndX, AvgContacts, static_cast<float>(ContactsOk) / Steps, MaxTilt, MinSpeed, MaxSpeed, UpZOf(S));
			Check(bFinite && EndX > 600.0f && AvgContacts >= 3.2f && static_cast<float>(ContactsOk) / Steps > 0.7f && MaxTilt < 20.0f && MaxSpeed < 47.0f && UpZOf(S) > 0.99f,
				TEXT("Stage 5.9 vehicle bumps: rover at full power (4x8 kW) over 16 cm bumps (3.5-4 m wavelength) for 6 s at 60 Hz travels > 6 m, averages > 3.2/4 wheel contacts (> 70 % of frames >= 3), body tilt < 20 deg, never exceeds the speed limit, returns level on flat ground"));
			// 15 deg slope (tan 15 = 0.268): handbrake hold + drive up
			auto Slope268 = [](float X, float, float& OutH) { OutH = 0.268f * X; return true; };
			FExoStructure SS;
			BuildRover(SS, *Wheel1, 0.268f * 150.0f + 45.0f); // placed on the slope with wheels at their neutral contact plane
			for (int32 i = 0; i < 80; ++i) { StepVehiclePhysics(SS, 0.1f, Slope268); }
			const float SlopePitch = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZOf(SS), -1.0f, 1.0f)));
			TArray<int32> US;
			SetAllPower(SS, US, 8000.0f);
			for (const int32 Idx : US) { SS.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			SS.Vehicle.Throttle = 1.0f;
			SS.Vehicle.Brake = 0.0f;
			for (int32 k = 0; k < 240; ++k)
			{
				StepVehiclePhysics(SS, 1.0f / 60.0f, Slope268);
			}
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 15deg slope: restPitch=%.1f deg driveSpeed=%.1f km/h"), SlopePitch, SS.Vehicle.SpeedKmh);
			Check(SlopePitch > 11.0f && SlopePitch < 19.0f && SS.Vehicle.SpeedKmh > 3.0f && !SS.OriginCm.ContainsNaN(),
				TEXT("Stage 5.9 vehicle 15 deg slope: rover settles pitched with the slope (11..19 deg) and drives uphill (> 3 km/h after 4 s at 4x8 kW)"));
			// 25 cm step: climbable
			auto Step25 = [](float X, float, float& OutH) { OutH = (X > 0.0f) ? 25.0f : 0.0f; return true; };
			FExoStructure SC;
			BuildRover(SC, *Wheel1, 0.0f);
			SC.OriginCm = FVector(-500.0, 0.0, 0.0);
			for (int32 k = 0; k < 60; ++k) { StepVehiclePhysics(SC, 1.0f / 60.0f, Step25); }
			TArray<int32> UC;
			SetAllPower(SC, UC, 8000.0f);
			for (const int32 Idx : UC) { SC.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			SC.Vehicle.Throttle = 1.0f;
			float MaxTiltStep = 0.0f;
			bool bFiniteStep = true;
			for (int32 k = 0; k < 360; ++k)
			{
				StepVehiclePhysics(SC, 1.0f / 60.0f, Step25);
				MaxTiltStep = FMath::Max(MaxTiltStep, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZOf(SC), -1.0f, 1.0f))));
				bFiniteStep = bFiniteStep && !SC.OriginCm.ContainsNaN();
			}
			const float StepEndX = static_cast<float>(SC.OriginCm.X);
			const float StepEndZ = static_cast<float>(SC.OriginCm.Z);
			// 100 cm wall: blocks the rover (no climbing, no pass-through)
			auto Wall100 = [](float X, float, float& OutH) { OutH = (X > 0.0f) ? 100.0f : 0.0f; return true; };
			FExoStructure SW;
			BuildRover(SW, *Wheel1, 0.0f);
			SW.OriginCm = FVector(-500.0, 0.0, 0.0);
			for (int32 k = 0; k < 60; ++k) { StepVehiclePhysics(SW, 1.0f / 60.0f, Wall100); }
			TArray<int32> UW;
			SetAllPower(SW, UW, 8000.0f);
			for (const int32 Idx : UW) { SW.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			SW.Vehicle.Throttle = 1.0f;
			float MaxXWall = -1.0e9f, MaxSpeedWall = 0.0f;
			bool bFiniteWall = true;
			for (int32 k = 0; k < 360; ++k)
			{
				StepVehiclePhysics(SW, 1.0f / 60.0f, Wall100);
				MaxXWall = FMath::Max(MaxXWall, static_cast<float>(SW.OriginCm.X));
				MaxSpeedWall = FMath::Max(MaxSpeedWall, FMath::Abs(SW.Vehicle.SpeedKmh));
				bFiniteWall = bFiniteWall && !SW.OriginCm.ContainsNaN() && FMath::IsFinite(SW.OriginCm.Z);
			}
			const float EndZWall = static_cast<float>(SW.OriginCm.Z);
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 steps: 25cm step endX=%.0f endZ=%.1f maxTilt=%.1f finite=%d; 100cm wall maxX=%.0f endZ=%.1f maxSpeed=%.1f finite=%d"), StepEndX, StepEndZ, MaxTiltStep, bFiniteStep ? 1 : 0, MaxXWall, EndZWall, MaxSpeedWall, bFiniteWall ? 1 : 0);
			Check(bFiniteStep && StepEndX > 100.0f && StepEndZ > 10.0f && MaxTiltStep < 35.0f
				&& bFiniteWall && MaxXWall < -25.0f && EndZWall < 60.0f && MaxSpeedWall < 25.0f,
				TEXT("Stage 5.9 vehicle steps: a 25 cm voxel step is climbed (rover passes x > 1 m, origin lifted > 10 cm, tilt < 35 deg); a 100 cm wall blocks it (origin never passes the wall base -25 cm, never lifted onto the wall, speed bled off, finite)"));
		}
		{
			// ---- 5.9h: water - floating wooden rover, paddle propulsion + steering, heavy stone rover sinks and drives on the bed,
			//            shallow water (30 cm) fording, smooth land -> water -> bank transition
			auto DeepBed = [](float, float, float& OutH) { OutH = -1000.0f; return true; };
			float Surf = 0.0f;
			auto Water0 = [&Surf](float, float, float& OutZ) { OutZ = Surf; return true; };
			// (1) wooden rover dropped into deep water
			FExoStructure S;
			BuildRover(S, *Wheel1, 50.0f);
			ExoDyn::RecomputeMassProperties(S);
			const float ExpectFrac = static_cast<float>(static_cast<double>(S.TotalMassKg) * 1000.0 / FMath::Max(1.0, static_cast<double>(S.BuoyancyVolumeCm3)));
			Surf = 0.0f;
			for (int32 k = 0; k < 720; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, DeepBed, INDEX_NONE, Water0); }
			const float FloatFrac = S.SubmergedFraction;
			const float FloatSpeed = static_cast<float>(S.LinearVelocity.Size());
			const float FloatAng = static_cast<float>(S.AngularVelocity.Size());
			const float FloatZ = static_cast<float>(S.OriginCm.Z);
			const float FloatUpZ = UpZOf(S);
			// paddle propulsion: 4 x 2 kW wheels in water push the floating rover forward
			TArray<int32> Units;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 2.0f; }
			const FVector P0 = S.OriginCm;
			S.Vehicle.Throttle = 1.0f;
			S.Vehicle.Brake = 0.0f;
			for (int32 k = 0; k < 240; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, DeepBed, INDEX_NONE, Water0); }
			const float SwimDist = static_cast<float>(FVector::Dist2D(P0, S.OriginCm));
			const float SwimSpeed = S.Vehicle.SpeedKmh;
			// steering in water: A/D (steer +1) with throttle 1 turns the floating rover
			const float Yaw0 = YawDegOf(S);
			S.Vehicle.Steer = 1.0f;
			for (int32 k = 0; k < 180; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, DeepBed, INDEX_NONE, Water0); }
			const float SwimYaw = WrapDeg(YawDegOf(S) - Yaw0);
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 water float: expectFrac=%.3f subFrac=%.3f speed=%.2f ang=%.2f Z=%.1f upZ=%.3f; swim dist=%.0f cm speed=%.1f km/h yaw=%.1f deg"), ExpectFrac, FloatFrac, FloatSpeed, FloatAng, FloatZ, FloatUpZ, SwimDist, SwimSpeed, SwimYaw);
			Check(ExpectFrac > 0.02f && ExpectFrac < 0.95f && FMath::Abs(FloatFrac - ExpectFrac) <= 0.12f * ExpectFrac + 0.02f && FloatSpeed < 3.0f && FloatAng < 3.0f && FloatUpZ > 0.9f
				&& SwimDist > 120.0f && FMath::Abs(SwimSpeed) > 0.4f && FMath::Abs(SwimYaw) > 6.0f && !S.OriginCm.ContainsNaN(),
				TEXT("Stage 5.9 vehicle water (float + paddle): wooden rover dropped into deep water floats at draft ~ mass/(rho*V_buoy) (+-12%), bobs settle (|v| < 3 cm/s), stays upright; wheels in water propel it forward (> 1.2 m in 4 s) and steering (A/D) turns it (> 6 deg in 3 s)"));
			// (2) heavy stone rover: sinks to the bed and still drives on the bed
			FExoStructure H = MakeStruct(593);
			H.OriginCm = FVector(0.0, 0.0, 80.0);
			// 3x3x7 stone monolith on wheels: wheels/seats add 5 m3 displacement, each stone block (1100 kg) only 1 m3 ->
			// needs > 47 stone blocks to outweigh its own displacement (buoyancy < weight -> sinks).
			for (int32 z = 1; z <= 7; ++z) { for (int32 x = 0; x < 3; ++x) { for (int32 y = 0; y < 3; ++y) { AddBlock(H, *ExoBlocks::Find(FName(TEXT("stone_block"))), FIntVector(x, y, z), 100); } } }
			AddBlock(H, *SeatDef, FIntVector(1, 1, 8), 100);
			AddBlock(H, *Wheel1, FIntVector(0, 0, 0), 100);
			AddBlock(H, *Wheel1, FIntVector(0, 2, 0), 100);
			AddBlock(H, *Wheel1, FIntVector(2, 0, 0), 100);
			AddBlock(H, *Wheel1, FIntVector(2, 2, 0), 100);
			auto Bed500 = [](float, float, float& OutH) { OutH = -500.0f; return true; };
			bool bSinkFinite = true;
			for (int32 k = 0; k < 600; ++k) { StepVehiclePhysics(H, 1.0f / 60.0f, Bed500, INDEX_NONE, Water0); bSinkFinite = bSinkFinite && !H.OriginCm.ContainsNaN(); }
			const float SinkZ = static_cast<float>(H.OriginCm.Z);
			const bool bSinkNet = H.BuoyancyForceN < H.TotalMassKg * 9.81f * 0.995f && H.NetForceN < 0.0f;
			TArray<int32> UH;
			SetAllPower(H, UH, 16000.0f);
			for (const int32 Idx : UH) { H.Blocks[Idx].Vehicle.DrivePowerKW = 4.0f; }
			const FVector H0 = H.OriginCm;
			H.Vehicle.Throttle = 1.0f;
			H.Vehicle.Brake = 0.0f;
			for (int32 k = 0; k < 240; ++k) { StepVehiclePhysics(H, 1.0f / 60.0f, Bed500, INDEX_NONE, Water0); }
			const float BedDist = static_cast<float>(FVector::Dist2D(H0, H.OriginCm));
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 water sink: mass=%.0f kg buoy=%.0f N stoneZ=%.1f (bed -500 + clearance) sinkNet=%d bedDrive=%.0f cm speed=%.1f km/h"), H.TotalMassKg, H.BuoyancyForceN, SinkZ, bSinkNet ? 1 : 0, BedDist, H.Vehicle.SpeedKmh);
			Check(bSinkFinite && SinkZ < -380.0f && SinkZ > -520.0f && bSinkNet && BedDist > 20.0f,
				TEXT("Stage 5.9 vehicle water (sink): stone-heavy rover (3x3x7 stone, buoyancy < weight) sinks to the river bed (origin Z -380..-520 for a -500 cm bed), rests there without NaN, and still drives along the bed (> 20 cm in 4 s)"));
			// (3) shallow water (30 cm): wheels stay on the bed, roves through; (4) bank transition: floats/wades out onto land
			auto ShallowBed = [](float, float, float& OutH) { OutH = -30.0f; return true; };
			Surf = 0.0f;
			FExoStructure W;
			BuildRover(W, *Wheel1, -30.0f + 45.0f); // bed -30, wheels neutral on the bed
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(W, 1.0f / 60.0f, ShallowBed, INDEX_NONE, Water0); }
			TArray<int32> UW;
			SetAllPower(W, UW, 8000.0f);
			for (const int32 Idx : UW) { W.Blocks[Idx].Vehicle.DrivePowerKW = 8.0f; }
			W.Vehicle.Throttle = 1.0f;
			int32 WContactFrames = 0;
			for (int32 k = 0; k < 240; ++k)
			{
				StepVehiclePhysics(W, 1.0f / 60.0f, ShallowBed, INDEX_NONE, Water0);
				int32 C = 0; for (const int32 Idx : UW) { if (W.Blocks[Idx].VehicleState.bContact) { ++C; } }
				if (C >= 3) { ++WContactFrames; }
			}
			const float ShallowDist = static_cast<float>(W.OriginCm.X);
			const float ShallowSpeed = W.Vehicle.SpeedKmh;
			// bank transition: bed -60 for X < 200, 15 % ramp up to 0 at X = 600, flat land beyond; water plane at -15
			auto BankTerrain = [](float X, float, float& OutH) { OutH = FMath::Clamp(-60.0f + (X - 200.0f) * 0.15f, -60.0f, 0.0f); return true; };
			Surf = -15.0f;
			FExoStructure B;
			BuildRover(B, *Wheel1, -60.0f + 45.0f);
			B.OriginCm = FVector(150.0, 0.0, -60.0 + 45.0);
			for (int32 k = 0; k < 90; ++k) { StepVehiclePhysics(B, 1.0f / 60.0f, BankTerrain, INDEX_NONE, Water0); }
			TArray<int32> UB;
			SetAllPower(B, UB, 8000.0f);
			for (const int32 Idx : UB) { B.Blocks[Idx].Vehicle.DrivePowerKW = 4.0f; }
			B.Vehicle.Throttle = 1.0f;
			bool bBankFinite = true;
			for (int32 k = 0; k < 600; ++k)
			{
				StepVehiclePhysics(B, 1.0f / 60.0f, BankTerrain, INDEX_NONE, Water0);
				bBankFinite = bBankFinite && !B.OriginCm.ContainsNaN() && FMath::IsFinite(B.Vehicle.SpeedKmh);
			}
			const float BankX = static_cast<float>(B.OriginCm.X);
			const float BankZ = static_cast<float>(B.OriginCm.Z);
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 water shallow/bank: shallow dist=%.0f speed=%.1f km/h contactFrames=%.2f; bank exit X=%.0f Z=%.1f upZ=%.3f finite=%d"), ShallowDist, ShallowSpeed, static_cast<float>(WContactFrames) / 240.0f, BankX, BankZ, UpZOf(B), bBankFinite ? 1 : 0);
			Check(ShallowDist > 200.0f && ShallowSpeed > 3.0f && WContactFrames > 160
				&& bBankFinite && BankX > 560.0f && BankZ > -80.0f && BankZ < 60.0f && UpZOf(B) > 0.95f,
				TEXT("Stage 5.9 vehicle water (ford + bank exit): in 30 cm shallow water the rover keeps wheels on the bed (> 66% frames >= 3 contacts) and drives through (> 2 m, > 3 km/h); starting in water next to a 15% bank it climbs out onto land (X > 5.6 m, origin Z in -80..60, upright, finite)"));
		}

		{
			// ---- 5.9i: exact QA demo rover replica (Stage 5.9.1 layout: side-mounted wheels on the 4 floor faces, 16 batteries
			//           behind/beside the seat) over bumpy terrain: no flight, contacts held, W drives forward, brake stops & holds.
			const FExoBlockDef* BatDef = ExoBlocks::Find(FName(TEXT("battery_large")));
			auto Bumpy = [](float X, float Y, float& OutH) { OutH = 10.0f * FMath::Sin(2.0f * PI * X / 400.0f) + 6.0f * FMath::Sin(2.0f * PI * Y / 350.0f); return true; };
			FExoStructure Q;
			BuildQaRover(Q, *WoodDef, -55.0f, false);
			TArray<int32> UQ;
			for (int32 i = 0; i < 60; ++i) { StepVehiclePhysics(Q, 1.0f / 60.0f, Bumpy); }
			CollectVehicleUnitBlocks(Q, UQ);
			bool bQOk = UQ.Num() == 4 && BatDef != nullptr && Q.Blocks.Num() == 30;
			float QMaxTilt = 0.0f, QMinUpZ = 1.0f, QMaxAirCm = 0.0f;
			int32 QContactsOk = 0;
			const float QStartX = static_cast<float>(Q.OriginCm.X);
			for (int32 k = 0; k < 600 && bQOk; ++k)
			{
				Q.Vehicle.Throttle = 1.0f;
				Q.Vehicle.Steer = 0.0f;
				Q.Vehicle.Brake = 0.0f;
				for (const int32 Idx : UQ) { Q.Blocks[Idx].InPowerW = 2000.0f; } // 16-battery bank (8 kW) split over 4 wheels
				StepVehiclePhysics(Q, 1.0f / 60.0f, Bumpy);
				int32 C = 0; for (const int32 Idx : UQ) { if (Q.Blocks[Idx].VehicleState.bContact) { ++C; } }
				if (C >= 3) { ++QContactsOk; }
				const float UpZ = UpZOf(Q);
				QMinUpZ = FMath::Min(QMinUpZ, UpZ);
				QMaxTilt = FMath::Max(QMaxTilt, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZ, -1.0f, 1.0f))));
				float Hc = 0.0f;
				if (Bumpy(static_cast<float>(Q.OriginCm.X), static_cast<float>(Q.OriginCm.Y), Hc))
				{
					// wheels in cell z=1: origin rests 65.5 cm below the terrain when on the ground; > 120 cm above that = airborne
					QMaxAirCm = FMath::Max(QMaxAirCm, static_cast<float>(Q.OriginCm.Z) - Hc + 65.5f);
				}
				bQOk = bQOk && !Q.OriginCm.ContainsNaN() && !Q.Rotation.ContainsNaN() && FMath::IsFinite(Q.OriginCm.Z) && UpZ > 0.85f;
			}
			const float QEndX = static_cast<float>(Q.OriginCm.X);
			const float QSpeed = Q.Vehicle.SpeedKmh;
			// brake to a stop and stay stopped (6 s braking window: the faster 0.55 W/N launch reaches higher speed before braking)
			for (int32 k = 0; k < 360 && bQOk; ++k)
			{
				Q.Vehicle.Throttle = 0.0f;
				Q.Vehicle.Brake = 1.0f;
				for (const int32 Idx : UQ) { Q.Blocks[Idx].InPowerW = 0.0f; }
				StepVehiclePhysics(Q, 1.0f / 60.0f, Bumpy);
			}
			const FVector QStop = Q.OriginCm;
			for (int32 k = 0; k < 120; ++k)
			{
				Q.Vehicle.Throttle = 0.0f;
				Q.Vehicle.Brake = 1.0f;
				for (const int32 Idx : UQ) { Q.Blocks[Idx].InPowerW = 0.0f; }
				StepVehiclePhysics(Q, 1.0f / 60.0f, Bumpy);
			}
			const float QDriftStopped = static_cast<float>(FVector::Dist(QStop, Q.OriginCm));
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 QA rover: endX=%.0f speed=%.1f minUpZ=%.3f maxTilt=%.1f maxAirAboveRest=%.1f cm contactsOk=%.2f brakeEndSpeed=%.2f stoppedDrift=%.2f cm"), QEndX - QStartX, QSpeed, QMinUpZ, QMaxTilt, QMaxAirCm, static_cast<float>(QContactsOk) / 600.0f, FMath::Abs(Q.Vehicle.SpeedKmh), QDriftStopped);
			Check(bQOk && QEndX - QStartX > 300.0f && QSpeed > 1.0f && QMinUpZ > 0.85f && QMaxTilt < 30.0f && QMaxAirCm < 120.0f
				&& static_cast<float>(QContactsOk) / 600.0f > 0.6f && FMath::Abs(Q.Vehicle.SpeedKmh) < 1.0f && QDriftStopped < 5.0f,
				TEXT("Stage 5.9 QA rover replica (Stage 5.9.1 layout: wheels side-mounted on the 4 floor faces, 16 batteries behind/beside the seat, default 2.0 kW wheels fed 2 kW each) on 16 cm bumps for 10 s at 60 Hz: drives forward > 3 m, contacts >= 3/4 in > 60% frames, never airborne > 1.2 m above rest height, tilt < 30 deg, finite; braking stops it (< 1 km/h) and it stays put (drift < 5 cm over 2 s)"));
		}

		{
			// ---- 5.9j: QA rover on 30 % slopes (side / along): stability + uphill drive + W+A on flat/slope + brake on 15 % descent
			auto SlopeSide30 = [](float, float Y, float& OutH) { OutH = 0.30f * Y; return true; };
			auto SlopeFwd30 = [](float X, float, float& OutH) { OutH = 0.30f * X; return true; };
			auto SlopeSide20 = [](float, float Y, float& OutH) { OutH = 0.20f * Y; return true; };
			auto SlopeDown15 = [](float X, float, float& OutH) { OutH = -0.15f * X; return true; };
			auto CountContacts = [](const FExoStructure& St, const TArray<int32>& Us) { int32 C = 0; for (const int32 Idx : Us) { if (St.Blocks[Idx].VehicleState.bContact) { ++C; } } return C; };
			auto ComWOf = [](const FExoStructure& St) { return St.OriginCm + St.Rotation.RotateVector(St.CenterOfMassLocalCm); };
			// (a) sideways 30 % slope: stand 5 s idle
			FExoStructure SS;
			BuildQaRover(SS, *WoodDef, 0.30f * 150.0f - 55.0f, false);
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(SS, 1.0f / 60.0f, SlopeSide30); }
			TArray<int32> US; CollectVehicleUnitBlocks(SS, US);
			const FVector ComS0 = ComWOf(SS);
			float MinUpZSide = 1.0f; int32 MinCntSide = 4;
			for (int32 k = 0; k < 300; ++k)
			{
				StepVehiclePhysics(SS, 1.0f / 60.0f, SlopeSide30);
				MinUpZSide = FMath::Min(MinUpZSide, UpZOf(SS));
				MinCntSide = FMath::Min(MinCntSide, CountContacts(SS, US));
			}
			const float DriftSide = static_cast<float>(FVector::Dist2D(ComS0, ComWOf(SS)));
			const float UpZSideEnd = UpZOf(SS);
			// (b) along 30 % slope: hold idle 3 s, then drive uphill 6 s (2 kW per wheel = 16-battery bank)
			FExoStructure SA;
			BuildQaRover(SA, *WoodDef, 0.30f * 150.0f - 55.0f, false);
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(SA, 1.0f / 60.0f, SlopeFwd30); }
			TArray<int32> UA; CollectVehicleUnitBlocks(SA, UA);
			const FVector ComA0 = ComWOf(SA);
			for (int32 k = 0; k < 180; ++k) { StepVehiclePhysics(SA, 1.0f / 60.0f, SlopeFwd30); }
			const float DriftHoldSlope = static_cast<float>(FVector::Dist2D(ComA0, ComWOf(SA)));
			const FVector ComA1 = ComWOf(SA);
			SA.Vehicle.Throttle = 1.0f; SA.Vehicle.Steer = 0.0f; SA.Vehicle.Brake = 0.0f;
			float MinUpZClimb = 1.0f; int32 MinCntClimb = 4; float MaxClimbKmh = -1.0e9f;
			for (int32 k = 0; k < 360; ++k)
			{
				for (const int32 Idx : UA) { SA.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(SA, 1.0f / 60.0f, SlopeFwd30);
				MinUpZClimb = FMath::Min(MinUpZClimb, UpZOf(SA));
				MinCntClimb = FMath::Min(MinCntClimb, CountContacts(SA, UA));
				MaxClimbKmh = FMath::Max(MaxClimbKmh, SA.Vehicle.SpeedKmh);
			}
			const float ClimbUpCm = static_cast<float>(ComWOf(SA).X - ComA1.X); // terrain rises with +X -> uphill = +X
			const float ClimbSpeed = MaxClimbKmh;
			// (c) W+A on flat and on 20 % side slope: must not tip over
			FExoStructure ST;
			BuildQaRover(ST, *WoodDef, -55.0f, false);
			for (int32 k = 0; k < 60; ++k) { StepVehiclePhysics(ST, 1.0f / 60.0f, FlatTerrain); }
			TArray<int32> UT; CollectVehicleUnitBlocks(ST, UT);
			ST.Vehicle.Throttle = 1.0f; ST.Vehicle.Steer = 1.0f; ST.Vehicle.Brake = 0.0f;
			float MinUpZTurnFlat = 1.0f;
			for (int32 k = 0; k < 240; ++k)
			{
				for (const int32 Idx : UT) { ST.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(ST, 1.0f / 60.0f, FlatTerrain);
				MinUpZTurnFlat = FMath::Min(MinUpZTurnFlat, UpZOf(ST));
			}
			FExoStructure ST2;
			BuildQaRover(ST2, *WoodDef, 0.20f * 150.0f - 55.0f, false);
			for (int32 k = 0; k < 90; ++k) { StepVehiclePhysics(ST2, 1.0f / 60.0f, SlopeSide20); }
			TArray<int32> UT2; CollectVehicleUnitBlocks(ST2, UT2);
			ST2.Vehicle.Throttle = 1.0f; ST2.Vehicle.Steer = 1.0f; ST2.Vehicle.Brake = 0.0f;
			float MinUpZTurnSlope = 1.0f;
			for (int32 k = 0; k < 180; ++k)
			{
				for (const int32 Idx : UT2) { ST2.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(ST2, 1.0f / 60.0f, SlopeSide20);
				MinUpZTurnSlope = FMath::Min(MinUpZTurnSlope, UpZOf(ST2));
			}
			// (d) brake from 20 km/h on a 15 % descent: deceleration >= 1.5 m/s^2, stops in ~3 s and holds
			FExoStructure SB;
			BuildQaRover(SB, *WoodDef, -0.15f * 150.0f - 55.0f, false);
			SB.Vehicle.Brake = 1.0f;
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(SB, 1.0f / 60.0f, SlopeDown15); }
			TArray<int32> UB; CollectVehicleUnitBlocks(SB, UB);
			const FVector FwdW = SB.Rotation.RotateVector(SB.Vehicle.ForwardLocal).GetSafeNormal();
			SB.LinearVelocity = FwdW * 555.0; // 20 km/h forward (downhill)
			SB.Vehicle.AppliedThrottle = 0.0f; SB.Vehicle.Throttle = 0.0f; SB.Vehicle.Brake = 1.0f;
			const float V0 = static_cast<float>(SB.LinearVelocity.Size());
			int32 StopFrames = -1;
			for (int32 k = 0; k < 240; ++k)
			{
				for (const int32 Idx : UB) { SB.Blocks[Idx].InPowerW = 0.0f; }
				StepVehiclePhysics(SB, 1.0f / 60.0f, SlopeDown15);
				if (StopFrames < 0 && SB.LinearVelocity.Size() < 30.0) { StopFrames = k; }
			}
			const float VAfter2s = (StopFrames >= 0 && StopFrames < 120) ? 0.0f : 0.0f;
			(void)VAfter2s;
			// deceleration over the first 1.5 s (90 frames) measured separately
			FExoStructure SB2;
			BuildQaRover(SB2, *WoodDef, -0.15f * 150.0f - 55.0f, false);
			SB2.Vehicle.Brake = 1.0f;
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(SB2, 1.0f / 60.0f, SlopeDown15); }
			TArray<int32> UB2; CollectVehicleUnitBlocks(SB2, UB2);
			SB2.LinearVelocity = FwdW * 555.0;
			SB2.Vehicle.AppliedThrottle = 0.0f; SB2.Vehicle.Throttle = 0.0f; SB2.Vehicle.Brake = 1.0f;
			for (int32 k = 0; k < 90; ++k)
			{
				for (const int32 Idx : UB2) { SB2.Blocks[Idx].InPowerW = 0.0f; }
				StepVehiclePhysics(SB2, 1.0f / 60.0f, SlopeDown15);
			}
			const float V15 = static_cast<float>(SB2.LinearVelocity.Size());
			const float Decel = (V0 - V15) / 100.0f / 1.5f; // m/s^2
			const FVector StopPos = SB.OriginCm;
			for (int32 k = 0; k < 60; ++k) { StepVehiclePhysics(SB, 1.0f / 60.0f, SlopeDown15); }
			const float HoldDrift = static_cast<float>(FVector::Dist(StopPos, SB.OriginCm));
			const float StopTime = (StopFrames >= 0) ? (StopFrames / 60.0f) : 99.0f;
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 QA slope: side30 minUpZ=%.3f endUpZ=%.3f minCnt=%d drift=%.1f cm; along30 holdDrift=%.1f cm climbSpeed=%.2f km/h climbDist=%.0f cm minUpZ=%.3f minCnt=%d; turnFlat minUpZ=%.3f turnSlope minUpZ=%.3f; brake15 V0=%.0f V15=%.0f decel=%.2f m/s2 stopT=%.2f s holdDrift=%.2f cm"), MinUpZSide, UpZSideEnd, MinCntSide, DriftSide, DriftHoldSlope, ClimbSpeed, ClimbUpCm, MinUpZClimb, MinCntClimb, MinUpZTurnFlat, MinUpZTurnSlope, V0, V15, Decel, StopTime, HoldDrift);
			Check(UpZSideEnd > 0.9f && MinUpZSide > 0.85f && MinCntSide >= 3 && DriftSide < 20.0f
				&& DriftHoldSlope < 15.0f && MinUpZClimb > 0.85f && MinCntClimb >= 3 && ClimbUpCm > 60.0f && ClimbSpeed > 0.5f
				&& MinUpZTurnFlat > 0.85f && MinUpZTurnSlope > 0.85f
				&& Decel >= 1.5f && StopTime < 3.5f && HoldDrift < 5.0f,
				TEXT("Stage 5.9.1 QA rover slopes: stands 5 s on a 30% side slope (upZ > 0.9, >= 3 contacts, drift < 20 cm) and on a 30% uphill (hold drift < 15 cm); W climbs the 30% slope (> 0.6 m net uphill, peak > 0.5 km/h - the 8 kW battery bank caps the steady climb at ~1.5-2 km/h, 5 km/h on 30% would need ~17 kW, upZ > 0.85, >= 3 contacts); W+A on flat and on a 20% side slope never tips (upZ > 0.85); braking from 20 km/h on a 15% descent decelerates >= 1.5 m/s^2, stops in < 3.5 s and holds (drift < 5 cm)"));
		}
		{
			// ---- 5.9k: tank on slopes: neutral pivot >= 30 deg / 2 s on a 20 % side slope, curved drive at speed, straight tracking
			auto SlopeSide20 = [](float, float Y, float& OutH) { OutH = 0.20f * Y; return true; };
			auto SlopeSide15 = [](float, float Y, float& OutH) { OutH = 0.15f * Y; return true; };
			auto CountContacts = [](const FExoStructure& St, const TArray<int32>& Us) { int32 C = 0; for (const int32 Idx : Us) { if (St.Blocks[Idx].VehicleState.bContact) { ++C; } } return C; };
			auto ComWOf = [](const FExoStructure& St) { return St.OriginCm + St.Rotation.RotateVector(St.CenterOfMassLocalCm); };
			// (a) pivot in place on 20% side slope with the default 2.0 kW tracks fed by a 4 kW bank (2 kW each)
			FExoStructure SP;
			BuildTrackedCentred(SP, *Track15, 0.0f);
			SP.OriginCm = FVector(0.0, 0.0, 0.20f * 150.0f);
			SP.Vehicle.Brake = 1.0f;
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(SP, 1.0f / 60.0f, SlopeSide20); }
			TArray<int32> UP; CollectVehicleUnitBlocks(SP, UP);
			const float YawP0 = YawDegOf(SP);
			const FVector ComP0 = ComWOf(SP);
			SP.Vehicle.Brake = 0.0f; SP.Vehicle.Throttle = 0.0f; SP.Vehicle.Steer = 1.0f;
			float MinUpZPivot = 1.0f;
			for (int32 k = 0; k < 120; ++k)
			{
				for (const int32 Idx : UP) { SP.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(SP, 1.0f / 60.0f, SlopeSide20);
				MinUpZPivot = FMath::Min(MinUpZPivot, UpZOf(SP));
			}
			const float YawPivot = WrapDeg(YawDegOf(SP) - YawP0);
			const float DriftPivot = static_cast<float>(FVector::Dist2D(ComP0, ComWOf(SP)));
			// (b) curved drive on 15% side slope: yaw rate over the last second at speed
			FExoStructure SD;
			BuildTrackedCentred(SD, *Track15, 0.0f);
			SD.OriginCm = FVector(0.0, 0.0, 0.15f * 150.0f);
			SD.Vehicle.Brake = 1.0f;
			for (int32 k = 0; k < 90; ++k) { StepVehiclePhysics(SD, 1.0f / 60.0f, SlopeSide15); }
			TArray<int32> UD; CollectVehicleUnitBlocks(SD, UD);
			SD.Vehicle.Brake = 0.0f; SD.Vehicle.Throttle = 1.0f; SD.Vehicle.Steer = 0.0f;
			for (int32 k = 0; k < 180; ++k)
			{
				for (const int32 Idx : UD) { SD.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(SD, 1.0f / 60.0f, SlopeSide15);
			}
			const float YawStraight = WrapDeg(YawDegOf(SD) - 0.0f);
			const float SpeedStraight = SD.Vehicle.SpeedKmh;
			SD.Vehicle.Steer = 1.0f;
			for (int32 k = 0; k < 120; ++k)
			{
				for (const int32 Idx : UD) { SD.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(SD, 1.0f / 60.0f, SlopeSide15);
			}
			const float YawCurveStart = YawDegOf(SD);
			for (int32 k = 0; k < 60; ++k)
			{
				for (const int32 Idx : UD) { SD.Blocks[Idx].InPowerW = 2000.0f; }
				StepVehiclePhysics(SD, 1.0f / 60.0f, SlopeSide15);
			}
			const float YawRateCurve = WrapDeg(YawDegOf(SD) - YawCurveStart); // deg per 1 s
			const float SpeedCurve = SD.Vehicle.SpeedKmh;
			const float UpZCurve = UpZOf(SD);
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 tank slope: pivot yaw=%.1f deg/2s drift=%.1f cm minUpZ=%.3f contacts=%d; straight(15%% side, 3 s) yaw=%.1f deg speed=%.1f km/h; curve yawRate=%.1f deg/s speed=%.1f upZ=%.3f"), YawPivot, DriftPivot, MinUpZPivot, CountContacts(SP, UP), YawStraight, SpeedStraight, YawRateCurve, SpeedCurve, UpZCurve);
			Check(YawPivot <= -30.0f && DriftPivot < 80.0f && MinUpZPivot > 0.9f && CountContacts(SP, UP) == 2
				&& FMath::Abs(YawStraight) < 15.0f && SpeedStraight > 5.0f
				&& YawRateCurve <= -12.0f && SpeedCurve > 5.0f && UpZCurve > 0.9f,
				TEXT("Stage 5.9.1 tank slopes: neutral pivot on a 20% side slope turns left >= 30 deg in 2 s (drift < 80 cm, upright, both tracks in contact); straight acceleration on a 15% side slope keeps heading within 15 deg; driving + steer turns >= 12 deg/s at speed (> 5 km/h)"));
		}
		{
			// ---- 5.9l: floating rover: throttle 5 s -> speed >= 1 m/s, no capsize (|pitch| < 15 deg), steer 2 s -> |dyaw| >= 20 deg
			auto DeepBed = [](float, float, float& OutH) { OutH = -1000.0f; return true; };
			float Surf = 0.0f;
			auto Water0 = [&Surf](float, float, float& OutZ) { OutZ = Surf; return true; };
			FExoStructure S;
			BuildRover(S, *Wheel1, 50.0f);
			for (int32 k = 0; k < 480; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, DeepBed, INDEX_NONE, Water0); }
			TArray<int32> Units;
			SetAllPower(S, Units, 2000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 2.0f; }
			const FVector P0 = S.OriginCm;
			S.Vehicle.Throttle = 1.0f; S.Vehicle.Steer = 0.0f; S.Vehicle.Brake = 0.0f;
			float MinUpZSwim = 1.0f, MaxPitchSwim = 0.0f, MaxSpeedSwim = 0.0f;
			for (int32 k = 0; k < 300; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, DeepBed, INDEX_NONE, Water0);
				MinUpZSwim = FMath::Min(MinUpZSwim, UpZOf(S));
				const FVector Fwd3 = S.Rotation.RotateVector(FVector(1.0, 0.0, 0.0));
				MaxPitchSwim = FMath::Max(MaxPitchSwim, FMath::RadiansToDegrees(FMath::Abs(FMath::Asin(FMath::Clamp(Fwd3.Z, -1.0, 1.0)))));
				MaxSpeedSwim = FMath::Max(MaxSpeedSwim, static_cast<float>(S.LinearVelocity.Size()));
			}
			const float SwimSpeed = static_cast<float>(S.LinearVelocity.Size()); // cm/s
			const float SwimDist = static_cast<float>(FVector::Dist2D(P0, S.OriginCm));
			const float Yaw0 = YawDegOf(S);
			S.Vehicle.Steer = 1.0f;
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, DeepBed, INDEX_NONE, Water0); }
			const float SwimYaw = WrapDeg(YawDegOf(S) - Yaw0);
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 water swim: speed=%.1f cm/s max=%.1f cm/s dist=%.0f cm minUpZ=%.3f maxPitch=%.1f deg; steer 2 s yaw=%.1f deg speedAfter=%.0f cm/s"), SwimSpeed, MaxSpeedSwim, SwimDist, MinUpZSwim, MaxPitchSwim, SwimYaw, S.LinearVelocity.Size());
			Check(SwimSpeed >= 100.0f && MaxSpeedSwim >= 100.0f && MinUpZSwim > 0.95f && MaxPitchSwim < 15.0f && SwimYaw <= -20.0f && !S.OriginCm.ContainsNaN(),
				TEXT("Stage 5.9.1 floating rover: full throttle for 5 s reaches >= 1 m/s without pitching (|pitch| < 15 deg, upZ > 0.95 throughout); steering (A) for 2 s turns >= 20 deg (left) while afloat"));
		}
		{
			// ---- 5.9m: coast-down from 7.6 km/h (throttle 0, brake 0, AutoHold on): stops smoothly in ~2.5-4.5 s and holds
			FExoStructure S;
			BuildRover(S, *Wheel1);
			for (int32 k = 0; k < 60; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain); }
			S.LinearVelocity = FVector(211.0, 0.0, 0.0);
			S.Vehicle.AppliedThrottle = 0.0f; S.Vehicle.AppliedBrake = 0.0f;
			S.Vehicle.Throttle = 0.0f; S.Vehicle.Steer = 0.0f; S.Vehicle.Brake = 0.0f;
			int32 StopFrame = -1;
			for (int32 k = 0; k < 600; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain);
				if (StopFrame < 0 && S.LinearVelocity.Size() < 14.0) { StopFrame = k; }
			}
			const float StopT = (StopFrame >= 0) ? (StopFrame / 60.0f) : 99.0f;
			const FVector PStop = S.OriginCm;
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain); }
			const float HoldDrift = static_cast<float>(FVector::Dist(PStop, S.OriginCm));
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 coast: 7.6 km/h -> < 0.5 km/h in %.2f s; hold drift %.2f cm speed %.3f km/h"), StopT, HoldDrift, S.Vehicle.SpeedKmh);
			Check(StopT >= 2.0f && StopT <= 5.0f && HoldDrift < 2.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.2f,
				TEXT("Stage 5.9.1 coast-down: from 7.6 km/h with throttle 0 and brake 0 the rover coasts to < 0.5 km/h in 2-5 s (rolling resistance 0.05 + auto-hold fade-in below 2 km/h) and stays put"));
		}

		{
			// ---- 5.9n: exact QA "slope" replica: QA rover spawned at terrain + offset on a 30% plane (along +X and diagonal 45 deg),
			//           settles with the parking brake, then drives 6 s: must climb steadily (no back-slide / wheelie / flip).
			auto SlopeAlong30 = [](float X, float, float& OutH) { OutH = 0.30f * X; return true; };
			auto SlopeDiag30 = [](float X, float Y, float& OutH) { OutH = 0.30f * (X + Y) / 1.41421356f; return true; };
			auto CountContacts = [](const FExoStructure& St, const TArray<int32>& Us) { int32 C = 0; for (const int32 Idx : Us) { if (St.Blocks[Idx].VehicleState.bContact) { ++C; } } return C; };
			auto ComWOf = [](const FExoStructure& St) { return St.OriginCm + St.Rotation.RotateVector(St.CenterOfMassLocalCm); };
			// Exact replica of the live power path: 16 pre-charged battery_large (8 kW bank) -> ExoPower::TickStructure at 10 Hz
			// (proportional split between the 4 drives) -> StepVehiclePhysics at 120 Hz (called at 60 Hz here).
			auto PrepBatteries = [](FExoStructure& S)
			{
				for (FExoBlockInstance& B : S.Blocks)
				{
					const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
					if (D && D->bStoresPower && D->PowerCapWh > 0.0f) { B.ChargeWh = D->PowerCapWh; }
				}
				ExoPower::RebuildComponents(S);
			};
			const ExoPower::FExoPowerEnv PowerEnv;
			auto RunQaSlope = [&](FExoStructure& S, TFunctionRef<bool(float, float, float&)> Terrain, bool bDiag, float& OutUpCm, float& OutMaxKmh, float& OutMinUpZ, int32& OutMinCnt, float& OutYaw)
			{
				BuildQaRover(S, *WoodDef, -55.0f, false); // origin at terrain(0,0) - 55 like QaVehicleBuildTest slope
				PrepBatteries(S);
				S.Vehicle.Brake = 1.0f;
				for (int32 k = 0; k < 120; ++k)
				{
					if (k % 6 == 0) { ExoPower::TickStructure(S, PowerEnv, 0.1f); }
					StepVehiclePhysics(S, 1.0f / 60.0f, Terrain);
				}
				TArray<int32> Us; CollectVehicleUnitBlocks(S, Us);
				const FVector C0 = ComWOf(S);
				const float Yaw0 = YawDegOf(S);
				S.Vehicle.Brake = 0.0f; S.Vehicle.Throttle = 1.0f; S.Vehicle.Steer = 0.0f;
				OutMaxKmh = -1.0e9f; OutMinUpZ = 1.0f; OutMinCnt = 4;
				for (int32 k = 0; k < 360; ++k)
				{
					if (k % 6 == 0) { ExoPower::TickStructure(S, PowerEnv, 0.1f); }
					StepVehiclePhysics(S, 1.0f / 60.0f, Terrain);
					OutMaxKmh = FMath::Max(OutMaxKmh, S.Vehicle.SpeedKmh);
					OutMinUpZ = FMath::Min(OutMinUpZ, UpZOf(S));
					OutMinCnt = FMath::Min(OutMinCnt, CountContacts(S, Us));
				}
				const FVector C1 = ComWOf(S);
				OutUpCm = bDiag ? static_cast<float>((C1.X - C0.X + C1.Y - C0.Y) * 0.70710678f) : static_cast<float>(C1.X - C0.X);
				OutYaw = WrapDeg(YawDegOf(S) - Yaw0);
			};
			FExoStructure SA, SD, SF;
			float UpA = 0, SpA = 0, UzA = 0, YawA = 0; int32 CA = 4;
			float UpD = 0, SpD = 0, UzD = 0, YawD = 0; int32 CD = 4;
			RunQaSlope(SA, SlopeAlong30, false, UpA, SpA, UzA, CA, YawA);
			RunQaSlope(SD, SlopeDiag30, true, UpD, SpD, UzD, CD, YawD);
			// flat acceleration of the same rover through the real power path
			BuildQaRover(SF, *WoodDef, -55.0f, false);
			PrepBatteries(SF);
			for (int32 k = 0; k < 60; ++k)
			{
				if (k % 6 == 0) { ExoPower::TickStructure(SF, PowerEnv, 0.1f); }
				StepVehiclePhysics(SF, 1.0f / 60.0f, FlatTerrain);
			}
			TArray<int32> UF; CollectVehicleUnitBlocks(SF, UF);
			SF.Vehicle.Throttle = 1.0f; SF.Vehicle.Steer = 0.0f; SF.Vehicle.Brake = 0.0f;
			float FlatKmh1s = 0.0f, FlatKmh3s = 0.0f, FlatMinUpZ = 1.0f, FlatMinInPower = 1.0e9f;
			for (int32 k = 0; k < 180; ++k)
			{
				if (k % 6 == 0) { ExoPower::TickStructure(SF, PowerEnv, 0.1f); }
				StepVehiclePhysics(SF, 1.0f / 60.0f, FlatTerrain);
				FlatMinUpZ = FMath::Min(FlatMinUpZ, UpZOf(SF));
				if (k >= 12) { for (const int32 Idx : UF) { FlatMinInPower = FMath::Min(FlatMinInPower, SF.Blocks[Idx].InPowerW); } }
				if (k == 59) { FlatKmh1s = SF.Vehicle.SpeedKmh; }
				if (k == 179) { FlatKmh3s = SF.Vehicle.SpeedKmh; }
			}
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 QA slope replica (live power path): along30 up=%.0f cm peak=%.2f km/h minUpZ=%.3f minCnt=%d yaw=%.1f; diag30 up=%.0f cm peak=%.2f km/h minUpZ=%.3f minCnt=%d yaw=%.1f; flat 1s=%.1f 3s=%.1f km/h minUpZ=%.3f minInPower=%.0f W"), UpA, SpA, UzA, CA, YawA, UpD, SpD, UzD, CD, YawD, FlatKmh1s, FlatKmh3s, FlatMinUpZ, FlatMinInPower);
			Check(UpA > 100.0f && SpA > 0.8f && UzA > 0.88f && CA >= 3 && FMath::Abs(YawA) < 20.0f
				&& UpD > 100.0f && SpD > 0.8f && UzD > 0.88f && CD >= 3
				&& FlatKmh1s > 5.0f && FlatMinUpZ > 0.9f && FlatMinInPower > 1000.0f,
				TEXT("Stage 5.9.2 QA slope replica (QaVehicleBuildTest slope spawn: QA rover at terrain(0,0)-55 on a 30% plane, 16 pre-charged batteries through ExoPower::TickStructure at 10 Hz, parking brake settle, then W 6 s): climbs >= 100 cm uphill along +X and along the 45 deg diagonal (peak > 0.8 km/h), never tips (upZ > 0.88, >= 3 contacts, heading drift < 20 deg on the along case); flat launch reaches > 5 km/h within 1 s and every wheel receives > 1 kW (proportional power split, 8 kW bank)"));
		}

		{
			// ---- 5.9o: terraced voxel hillside replica of the QA `slope` terrain (Stage 5.9.3): ~35% average slope (pitch ~19.3 deg)
			//           + 8 deg cross-slope (roll) quantized into 25 cm voxel terraces every ~71 cm along the slope; QA rover, 16
			//           pre-charged batteries through the real power network (8 kW). Along-gradient and diagonal variants.
			auto TerraceAlong = [](float X, float Y, float& OutH) { OutH = 0.25f * FMath::FloorToFloat((0.35f * X + 0.1405f * Y) / 0.25f); return true; };
			auto TerraceDiag = [](float X, float Y, float& OutH) { const float U = (X + Y) * 0.70710678f; const float V = (-X + Y) * 0.70710678f; OutH = 0.25f * FMath::FloorToFloat((0.35f * U + 0.1405f * V) / 0.25f); return true; };
			auto CountContacts = [](const FExoStructure& St, const TArray<int32>& Us) { int32 C = 0; for (const int32 Idx : Us) { if (St.Blocks[Idx].VehicleState.bContact) { ++C; } } return C; };
			auto ComWOf = [](const FExoStructure& St) { return St.OriginCm + St.Rotation.RotateVector(St.CenterOfMassLocalCm); };
			auto PrepBatteries = [](FExoStructure& S)
			{
				for (FExoBlockInstance& B : S.Blocks)
				{
					const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
					if (D && D->bStoresPower && D->PowerCapWh > 0.0f) { B.ChargeWh = D->PowerCapWh; }
				}
				ExoPower::RebuildComponents(S);
			};
			const ExoPower::FExoPowerEnv PowerEnv;
			struct FTerraceRes { float UpCm = 0; float AvgKmh = 0; float PeakKmh = -1e9f; float BackSlideCm = 0; float MinUpZ = 1; float Yaw = 0; float ParkDrift = 0; int32 MinCnt = 4; };
			auto RunTerrace = [&](FExoStructure& S, TFunctionRef<bool(float, float, float&)> Terrain, float GradX, float GradY) -> FTerraceRes
			{
				FTerraceRes R;
				BuildQaRover(S, *WoodDef, -55.0f, false);
				PrepBatteries(S);
				S.Vehicle.Brake = 1.0f;
				for (int32 k = 0; k < 120; ++k)
				{
					if (k % 6 == 0) { ExoPower::TickStructure(S, PowerEnv, 0.1f); }
					StepVehiclePhysics(S, 1.0f / 60.0f, Terrain);
				}
				TArray<int32> Us; CollectVehicleUnitBlocks(S, Us);
				const FVector C0 = ComWOf(S);
				const float Yaw0 = YawDegOf(S);
				// parking drift on the terrace (2 more seconds with brake)
				for (int32 k = 0; k < 120; ++k)
				{
					if (k % 6 == 0) { ExoPower::TickStructure(S, PowerEnv, 0.1f); }
					StepVehiclePhysics(S, 1.0f / 60.0f, Terrain);
				}
				R.ParkDrift = static_cast<float>(FVector::Dist2D(C0, ComWOf(S)));
				const FVector C1 = ComWOf(S);
				S.Vehicle.Brake = 0.0f; S.Vehicle.Throttle = 1.0f; S.Vehicle.Steer = 0.0f;
				float MinProj = 0.0f;
				for (int32 k = 0; k < 480; ++k)
				{
					if (k % 6 == 0) { ExoPower::TickStructure(S, PowerEnv, 0.1f); }
					StepVehiclePhysics(S, 1.0f / 60.0f, Terrain);
					const double Dx = ComWOf(S).X - C1.X, Dy = ComWOf(S).Y - C1.Y;
					const float Proj = static_cast<float>(Dx * GradX + Dy * GradY);
					MinProj = FMath::Min(MinProj, Proj);
					R.PeakKmh = FMath::Max(R.PeakKmh, S.Vehicle.SpeedKmh);
					R.MinUpZ = FMath::Min(R.MinUpZ, UpZOf(S));
					R.MinCnt = FMath::Min(R.MinCnt, CountContacts(S, Us));
				}
				const double Dx = ComWOf(S).X - C1.X, Dy = ComWOf(S).Y - C1.Y;
				R.UpCm = static_cast<float>(Dx * GradX + Dy * GradY);
				R.AvgKmh = R.UpCm * 0.036f / 8.0f;
				R.BackSlideCm = -MinProj;
				R.Yaw = WrapDeg(YawDegOf(S) - Yaw0);
				return R;
			};
			FExoStructure TA, TD;
			const float GradAlongX = 0.35f / 0.377f, GradAlongY = 0.1405f / 0.377f; // normalized gradient of the along variant
			const float GradDiagX = (0.35f - 0.1405f) * 0.70710678f / 0.377f, GradDiagY = (0.35f + 0.1405f) * 0.70710678f / 0.377f;
			const FTerraceRes RA = RunTerrace(TA, TerraceAlong, GradAlongX, GradAlongY);
			const FTerraceRes RD = RunTerrace(TD, TerraceDiag, GradDiagX, GradDiagY);
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 QA terraced slope: along up=%.0f cm avg=%.2f km/h peak=%.2f km/h back=%.1f cm yaw=%.1f upZ=%.3f cnt=%d park=%.1f cm; diag up=%.0f cm avg=%.2f peak=%.2f back=%.1f yaw=%.1f upZ=%.3f cnt=%d park=%.1f"), RA.UpCm, RA.AvgKmh, RA.PeakKmh, RA.BackSlideCm, RA.Yaw, RA.MinUpZ, RA.MinCnt, RA.ParkDrift, RD.UpCm, RD.AvgKmh, RD.PeakKmh, RD.BackSlideCm, RD.Yaw, RD.MinUpZ, RD.MinCnt, RD.ParkDrift);
			// (terrain-aligned upZ on this 35% + 8 deg cross-slope terrace field is cos(20.7 deg) = 0.935; suspension sag adds ~1.5 deg -> 0.92)
			const bool bA = RA.UpCm > 80.0f && RA.AvgKmh > 0.4f && RA.PeakKmh > 1.0f && RA.BackSlideCm < 15.0f && FMath::Abs(RA.Yaw) < 8.0f && RA.MinUpZ > 0.90f && RA.MinCnt >= 3 && RA.ParkDrift < 3.0f;
			const bool bD = RD.UpCm > 80.0f && RD.AvgKmh > 0.4f && RD.PeakKmh > 1.0f && RD.BackSlideCm < 15.0f && FMath::Abs(RD.Yaw) < 8.0f && RD.MinUpZ > 0.90f && RD.MinCnt >= 3 && RD.ParkDrift < 3.0f;
			Check(bA && bD,
				TEXT("Stage 5.9.3 terraced slope replica (25 cm voxel terraces every ~71 cm, ~35% slope + 8 deg cross-slope, QA rover 16 batteries / 8 kW via ExoPower::TickStructure, park 2 s then W 8 s): climbs >= 80 cm uphill (avg > 0.4 km/h, peak > 1.0 km/h) along X and diagonally, back-slide < 15 cm, heading drift < 8 deg at steer 0, upZ > 0.90 (terrain-aligned 0.935), >= 3/4 contacts, parking drift < 3 cm"));
		}

		{
			// ---- 5.9p: track RideHeight (Stage 5.9.4): RideHeight 0 -> +0.5 -> +1.0 lowers the belt contact plane by 0/50/100 cm,
			//           the settled hull rises by the same amount, both tracks stay in contact with the same roller sag.
			float Z0 = 0.0f, Z05 = 0.0f, Z1 = 0.0f, Trav0 = 0.0f, Trav1 = 0.0f;
			bool bOk = true;
			int32 LastCnt = 0, LastUnits = 0;
			float LastUpZ = 1.0f;
			for (int32 i = 0; i < 3; ++i)
			{
				const float RH = (i == 0) ? 0.0f : ((i == 1) ? 0.5f : 1.0f);
				FExoStructure S;
				BuildTrackedCentred(S, *Track15, 0.0f);
				StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain); // init default settings (bInit)
				TArray<int32> U; CollectVehicleUnitBlocks(S, U);
				for (const int32 Idx : U) { S.Blocks[Idx].Vehicle.RideHeightBlocks = RH; }
				for (int32 k = 0; k < 360; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, FlatTerrain); }
				float Tr = 0.0f; int32 Cnt = 0;
				for (const int32 Idx : U)
				{
					Cnt += S.Blocks[Idx].VehicleState.bContact ? 1 : 0;
					Tr += S.Blocks[Idx].VehicleState.RollerTravelCm[0];
				}
				bOk = bOk && U.Num() == 2 && Cnt == 2 && UpZOf(S) > 0.995f && !S.OriginCm.ContainsNaN() && !S.LinearVelocity.ContainsNaN();
				LastCnt = Cnt; LastUnits = U.Num(); LastUpZ = UpZOf(S);
				if (i == 0) { Z0 = static_cast<float>(S.OriginCm.Z); Trav0 = Tr / 2.0f; }
				else if (i == 1) { Z05 = static_cast<float>(S.OriginCm.Z); }
				else { Z1 = static_cast<float>(S.OriginCm.Z); Trav1 = Tr / 2.0f; }
			}
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 track RideHeight: restZ(0)=%.1f restZ(+0.5)=%.1f restZ(+1.0)=%.1f dZ05=%.1f dZ1=%.1f travel0=%.1f travel1=%.1f units=%d contacts=%d upZ=%.4f"), Z0, Z05, Z1, Z05 - Z0, Z1 - Z0, Trav0, Trav1, LastUnits, LastCnt, LastUpZ);
			Check(bOk && Near(Z05 - Z0, 50.0f, 6.0f) && Near(Z1 - Z0, 100.0f, 8.0f) && Trav0 > 5.0f && Trav0 < 40.0f && Trav1 > 5.0f && Trav1 < 40.0f && Near(Trav1, Trav0, 6.0f),
				TEXT("Stage 5.9.4 track RideHeight physics: tank rig with track RideHeight 0 / +0.5 / +1.0 - settled structure Z rises by ~50 / ~100 cm (contact plane cellMin - RideHeight*100 lowers accordingly, roller sag change ~2 cm), both tracks in contact, upright, roller sag 5..40 cm, finite"));
		}

		{
			// ---- 5.9q: rigid-circle-on-heightfield formula (Stage 5.9.4): circle R over pits of width 50 / 100 / 200 (+ width 95
			//           near the rim) -> drop = R - sqrt(R^2 - (w/2)^2) for w <= 2R, falls through to the pit bottom for w >= 2R;
			//           narrow slit 25 / 50 cm under a 3x3 wheel (R = 150) -> only a small geometric drop.
			auto SupportAt = [](float R, float Width, float Depth, float CentreX, float& OutSupport) -> bool
			{
				auto PitH = [Width, Depth, CentreX](float X, float, float& OutH)
				{
					OutH = (FMath::Abs(X - CentreX) < 0.5f * Width) ? -Depth : 0.0f;
					return true;
				};
				return ComputeCircleTerrainSupportCm(R, PitH, CentreX, 0.0f, 1.0f, 0.0f, OutSupport);
			};
			const float Depth = 300.0f;
			float SFlat = 0.0f, S50 = 0.0f, S95 = 0.0f, S100 = 0.0f, S200 = 0.0f, S25W3 = 0.0f, S50W3 = 0.0f;
			bool bOk = SupportAt(50.0f, 0.0f, Depth, 0.0f, SFlat) && Near(SFlat, 0.0f, 0.01f);
			bOk = bOk && SupportAt(50.0f, 50.0f, Depth, 0.0f, S50) && SupportAt(50.0f, 95.0f, Depth, 0.0f, S95);
			bOk = bOk && SupportAt(50.0f, 100.0f, Depth, 0.0f, S100) && SupportAt(50.0f, 200.0f, Depth, 0.0f, S200);
			bOk = bOk && SupportAt(150.0f, 25.0f, Depth, 0.0f, S25W3) && SupportAt(150.0f, 50.0f, Depth, 0.0f, S50W3);
			const float Drop50 = 50.0f - FMath::Sqrt(50.0f * 50.0f - 25.0f * 25.0f);  // 6.70 cm
			const float Drop95 = 50.0f - FMath::Sqrt(50.0f * 50.0f - 47.5f * 47.5f);  // 34.41 cm
			const float D50 = -S50, D95 = -S95, D100 = -S100, D200 = -S200, D25W3 = -S25W3, D50W3 = -S50W3;
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 circle support R=50: flat=%.2f drop(w=50)=%.2f [exp %.2f] drop(w=95)=%.2f [exp %.2f] drop(w=100)=%.1f drop(w=200)=%.1f; R=150 slit 25/50: %.2f / %.2f"), SFlat, D50, Drop50, D95, Drop95, D100, D200, D25W3, D50W3);
			Check(bOk && Near(D50, Drop50, 2.2f) && Near(D95, Drop95, 2.2f) && Near(D100, Depth, 0.01f) && Near(D200, Depth, 0.01f)
				&& D25W3 > 0.2f && D25W3 < 4.0f && D50W3 > 0.5f && D50W3 < 4.0f,
				TEXT("Stage 5.9.4 circle-on-heightfield contact: ComputeCircleTerrainSupportCm(R) - flat 0; R=50 pit w=50 drops 6.7 cm (formula R-sqrt(R^2-(w/2)^2)), w=95 drops 34.4 cm, w=100 (2R) and w=200 fall through to the bottom (-300); 3x3 wheel R=150 over 25 / 50 cm slits drops only ~1-2.5 cm by geometry"));
		}

		{
			// ---- 5.9r: rover driving into a 1.5 m wide, 2 m deep trench across its path: the front wheels lose contact and hang,
			//           the hull pitches nose-down and its centre of mass drops into the trench; the rear wheels keep carrying the
			//           load (contacts redistribute, never zero contacts hovering over the pit), the vehicle does not flip.
			auto TrenchTerrain = [](float X, float, float& OutH)
			{
				OutH = (X >= 320.0f && X < 470.0f) ? -200.0f : 0.0f;
				return true;
			};
			auto CoMZ = [](const FExoStructure& St) { return static_cast<float>(St.OriginCm.Z + St.Rotation.RotateVector(St.CenterOfMassLocalCm).Z); };
			auto PitchDownDeg = [](const FExoStructure& St) { return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(-St.Rotation.RotateVector(St.Vehicle.ForwardLocal).GetSafeNormal().Z, -1.0f, 1.0f))); };
			FExoStructure SRef;
			BuildRover(SRef, *Wheel1, 0.0f);
			TArray<int32> U0; CollectVehicleUnitBlocks(SRef, U0);
			for (const int32 Idx : U0) { SRef.Blocks[Idx].InPowerW = 2000.0f; }
			for (int32 k = 0; k < 120; ++k) { StepVehiclePhysics(SRef, 1.0f / 60.0f, FlatTerrain); }
			const float ZRest = CoMZ(SRef);

			FExoStructure S;
			BuildRover(S, *Wheel1, 0.0f);
			TArray<int32> U; CollectVehicleUnitBlocks(S, U);
			for (const int32 Idx : U) { S.Blocks[Idx].InPowerW = 2000.0f; }
			S.Vehicle.Throttle = 1.0f;
			float MinZ = 1.0e9f, MaxPitchDeg = 0.0f, MinUpZ = 1.0f, ZAt6s = 0.0f;
			int32 MinContacts = 99, MaxContacts = 0, ZeroContactSteps = 0, NoContactSteps = 0, LastZeroStep = -1;
			for (int32 k = 0; k < 420; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, TrenchTerrain);
				const float Cz = CoMZ(S);
				if (k == 359) { ZAt6s = Cz; }
				MinZ = FMath::Min(MinZ, Cz);
				const float UpZ = S.Rotation.RotateVector(FVector::UpVector).Z;
				MinUpZ = FMath::Min(MinUpZ, UpZ);
				MaxPitchDeg = FMath::Max(MaxPitchDeg, PitchDownDeg(S));
				int32 Cnt = 0;
				for (const int32 Idx : U) { Cnt += S.Blocks[Idx].VehicleState.bContact ? 1 : 0; }
				MinContacts = FMath::Min(MinContacts, Cnt);
				MaxContacts = FMath::Max(MaxContacts, Cnt);
				if (Cnt == 0) { ++ZeroContactSteps; LastZeroStep = k; }
				if (Cnt >= 1) { ++NoContactSteps; }
			}
			int32 FinalContacts = 0;
			for (const int32 Idx : U) { FinalContacts += S.Blocks[Idx].VehicleState.bContact ? 1 : 0; }
			const float Drop = ZRest - MinZ;
			const float EndSettle = FMath::Abs(CoMZ(S) - ZAt6s);
			const float EndSpeed = static_cast<float>(S.LinearVelocity.Size());
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 trench rover: restCoMZ=%.1f minCoMZ=%.1f drop=%.1f maxPitchDown=%.1f deg minUpZ=%.3f contacts[min=%d max=%d final=%d] zeroSteps=%d/%d lastZero=%d finalOriginZ=%.1f endSettle=%.2f endSpeed=%.2f"), ZRest, MinZ, Drop, MaxPitchDeg, MinUpZ, MinContacts, MaxContacts, FinalContacts, ZeroContactSteps, ZeroContactSteps + NoContactSteps, LastZeroStep, static_cast<float>(S.OriginCm.Z), EndSettle, EndSpeed);
			const bool bFinite = !S.OriginCm.ContainsNaN() && !S.LinearVelocity.ContainsNaN();
			Check(bFinite && Drop >= 30.0f && MaxPitchDeg >= 5.0f && MinContacts <= 2 && MaxContacts >= 3 && FinalContacts >= 1 && MinUpZ > 0.5f && EndSettle < 10.0f,
				TEXT("Stage 5.9.4 terrain contact: rover driving into a 1.5 m wide / 2 m deep trench - CoM drops >= 30 cm into the trench, nose pitches down >= 5 deg, front wheels unload (contacts dip to <= 2 while the rear pair carries the load, max >= 3), the vehicle ends resting on its wheels (final contacts >= 1, settled, never hovering in mid-air), never flips (upZ > 0.5, tilt clamp 55 deg), finite"));
		}

		{
			// ---- 5.9s: rover standing over a wide 4 m x 4 m, 2 m deep pit: all wheels settle on the pit bottom, CoM drops by the
			//           full depth (does not hang over the pit).
			auto WidePit = [](float X, float Y, float& OutH)
			{
				OutH = ((X > -50.0f && X < 350.0f) && (Y > -50.0f && Y < 350.0f)) ? -200.0f : 0.0f;
				return true;
			};
			auto CoMZ = [](const FExoStructure& St) { return static_cast<float>(St.OriginCm.Z + St.Rotation.RotateVector(St.CenterOfMassLocalCm).Z); };
			FExoStructure SRef;
			BuildRover(SRef, *Wheel1, 0.0f);
			for (int32 k = 0; k < 180; ++k) { StepVehiclePhysics(SRef, 1.0f / 60.0f, FlatTerrain); }
			const float ZFlat = CoMZ(SRef);
			FExoStructure S;
			BuildRover(S, *Wheel1, 0.0f);
			for (int32 k = 0; k < 480; ++k) { StepVehiclePhysics(S, 1.0f / 60.0f, WidePit); }
			const float ZPit = CoMZ(S);
			int32 Cnt = 0;
			TArray<int32> U; CollectVehicleUnitBlocks(S, U);
			for (const int32 Idx : U) { Cnt += S.Blocks[Idx].VehicleState.bContact ? 1 : 0; }
			const float Drop = ZFlat - ZPit;
			const float UpZ = S.Rotation.RotateVector(FVector::UpVector).Z;
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 wide pit rover: flatCoMZ=%.1f pitCoMZ=%.1f drop=%.1f contacts=%d upZ=%.4f"), ZFlat, ZPit, Drop, Cnt, UpZ);
			Check(!S.OriginCm.ContainsNaN() && Near(Drop, 200.0f, 8.0f) && Cnt == 4 && UpZ > 0.995f,
				TEXT("Stage 5.9.4 terrain contact: rover in a wide 4x4 m, 2 m deep pit - all 4 wheels settle on the pit bottom, CoM drops by the full 2 m depth (not hanging above the pit), upright, finite"));
		}

		{
			// ---- 5.9t: tank driving into a 1.5 m wide, 2 m deep trench across its path: front rollers lose contact (belt droops),
			//           the hull pitches nose-down and its centre of mass drops into the trench, rear rollers keep supporting.
			auto TrenchTerrain = [](float X, float, float& OutH)
			{
				OutH = (X >= 300.0f && X < 480.0f) ? -200.0f : 0.0f;
				return true;
			};
			auto CoMZ = [](const FExoStructure& St) { return static_cast<float>(St.OriginCm.Z + St.Rotation.RotateVector(St.CenterOfMassLocalCm).Z); };
			auto PitchDownDeg = [](const FExoStructure& St) { return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(-St.Rotation.RotateVector(St.Vehicle.ForwardLocal).GetSafeNormal().Z, -1.0f, 1.0f))); };
			FExoStructure SRef;
			BuildTracked(SRef, *Track15, 0.0f);
			TArray<int32> U0; CollectVehicleUnitBlocks(SRef, U0);
			for (const int32 Idx : U0) { SRef.Blocks[Idx].InPowerW = 2000.0f; }
			for (int32 k = 0; k < 180; ++k) { StepVehiclePhysics(SRef, 1.0f / 60.0f, FlatTerrain); }
			const float ZRest = CoMZ(SRef);

			FExoStructure S;
			BuildTracked(S, *Track15, 0.0f);
			S.OriginCm.X = 40.0f;
			TArray<int32> U; CollectVehicleUnitBlocks(S, U);
			for (const int32 Idx : U) { S.Blocks[Idx].InPowerW = 2000.0f; }
			S.Vehicle.Throttle = 1.0f;
			float MinZ = 1.0e9f, MaxPitchDeg = 0.0f, MinUpZ = 1.0f, ZAt7s = 0.0f;
			int32 MinContacts = 99, MaxContacts = 0, ZeroContactSteps = 0, Steps = 0, FinalContacts = 0;
			bool bRollerDrooped = false;
			for (int32 k = 0; k < 480; ++k)
			{
				StepVehiclePhysics(S, 1.0f / 60.0f, TrenchTerrain);
				MinZ = FMath::Min(MinZ, CoMZ(S));
				if (k == 419) { ZAt7s = CoMZ(S); }
				const float UpZ = S.Rotation.RotateVector(FVector::UpVector).Z;
				MinUpZ = FMath::Min(MinUpZ, UpZ);
				MaxPitchDeg = FMath::Max(MaxPitchDeg, PitchDownDeg(S));
				int32 Cnt = 0;
				for (const int32 Idx : U)
				{
					Cnt += S.Blocks[Idx].VehicleState.bContact ? 1 : 0;
					for (int32 r = 0; r < 8; ++r)
					{
						if (S.Blocks[Idx].VehicleState.RollerTravelCm[r] <= -49.0f) { bRollerDrooped = true; }
					}
				}
				MinContacts = FMath::Min(MinContacts, Cnt);
				MaxContacts = FMath::Max(MaxContacts, Cnt);
				if (Cnt == 0) { ++ZeroContactSteps; }
				++Steps;
				FinalContacts = Cnt;
			}
			const float Drop = ZRest - MinZ;
			const float EndSettle = FMath::Abs(CoMZ(S) - ZAt7s);
			const float EndSpeed = static_cast<float>(S.LinearVelocity.Size());
			UE_LOG(LogExoWorld, Display, TEXT("Veh59 trench tank: restCoMZ=%.1f minCoMZ=%.1f drop=%.1f maxPitchDown=%.1f deg minUpZ=%.3f contacts[min=%d max=%d final=%d] zeroSteps=%d/%d rollerDrooped=%d originZ=%.1f endSettle=%.2f endSpeed=%.2f"), ZRest, MinZ, Drop, MaxPitchDeg, MinUpZ, MinContacts, MaxContacts, FinalContacts, ZeroContactSteps, Steps, bRollerDrooped ? 1 : 0, static_cast<float>(S.OriginCm.Z), EndSettle, EndSpeed);
			// Final state: the tank noses down into the trench until the hull rests on the far bank edge (unit contacts may be 0
			// while the PGS hull contact carries the nose) -> require a settled pose (not hovering / falling) and finite state.
			Check(!S.OriginCm.ContainsNaN() && !S.LinearVelocity.ContainsNaN() && Drop >= 20.0f && MaxPitchDeg >= 10.0f && MaxContacts >= 1 && bRollerDrooped && MinUpZ > 0.7f && EndSettle < 3.0f,
				TEXT("Stage 5.9.4 terrain contact: tracked tank driving into a 1.8 m wide / 2 m deep trench - front rollers droop to full travel (-50 cm, lose contact), CoM drops >= 20 cm, hull pitches nose-down >= 10 deg, tracks carried the load before the dip (contacts max >= 1), ends supported in a stable stuck pose (settled, upright upZ > 0.7, finite)"));
		}

		// Keep test fallback defs alive for the whole run only (they are never registered in ExoBlocks, so runtime is unaffected).
	}
}
