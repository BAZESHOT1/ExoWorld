// ExoWorld Stage 5.6 — vehicle physics (wheels / tracks) + UI helpers + QA console commands + selftests (Agent VEH-PHYSICS).
// Deterministic rigid-body + raycast suspension on FExoStructure. See Docs/STAGE_5_6_VEHICLE_PHYSICS.md for equations.
#include "Construction/ExoVehiclePhysics.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoGridMath.h"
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
		Out.bInit = true;
		if (Def.VehiclePart == EExoVehiclePart::Wheel)
		{
			const int32 SizeBlocks = FMath::Max(1, Def.VehicleSizeBlocks);
			// Power defaults are sized against the ExoWorld power network (battery_large = 500 W discharge, solar_panel =
			// 500 W peak): a 4-wheel rover needs a real battery bank, the same way a base needs batteries for its machines.
			if (SizeBlocks <= 1)
			{
				Out.DrivePowerKW = 0.6f;
				Out.MaxSpeedKmh = 35.0f;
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
				Out.DrivePowerKW = 1.2f;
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
	bool StepVehiclePhysics(FExoStructure& S, float Dt, TFunctionRef<bool(float XCm, float YCm, float& OutHeightCm)> TerrainHeightAt, int32 PreferredSeatBlockIndex)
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

	FAutoConsoleCommandWithWorldAndArgs GExoVehInfoCmd(TEXT("ExoVehInfo"), TEXT("ExoVehInfo [Sid] — log vehicle summary + per-unit telemetry."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehInfoCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehSetCmd(TEXT("ExoVehSet"), TEXT("ExoVehSet <Sid> <BlockIndex> <FieldInt> <Value> — apply a vehicle setting (authority)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehSetCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehInputCmd(TEXT("ExoVehInput"), TEXT("ExoVehInput <Sid> <throttle> <steer> <brake> — QA driving input (no seat required)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehInputCmd));
	FAutoConsoleCommandWithWorldAndArgs GExoVehBuildTestCmd(TEXT("ExoVehBuildTest"), TEXT("ExoVehBuildTest [rover|hauler|tracked] — spawn a demo vehicle near the player."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoVehBuildTestCmd));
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
				&& Near(S1.DrivePowerKW, 0.6f, 0.001f) && Near(S1.MaxSpeedKmh, 35, 0.001f)
				&& Near(S3.DrivePowerKW, 2.0f, 0.001f) && Near(S3.MaxSpeedKmh, 55, 0.001f)
				&& Near(S5.DrivePowerKW, 5.0f, 0.001f) && Near(S5.MaxSpeedKmh, 75, 0.001f)
				&& Near(S1.Stiffness, 1, 1e-5f) && Near(S1.Nonlinearity, 0.45f, 1e-5f) && Near(S1.RideHeightBlocks, 0, 1e-5f)
				&& Near(S1.TirePressure, 1, 1e-5f) && Near(S1.Grip, 1, 1e-5f) && S1.DriveMode == 0 && S1.SteerMode == 0 && Near(S1.MaxSteerDeg, 30, 1e-5f);
			Check(bOk, TEXT("Stage 5.6 vehicle: ApplyDefaultSettings wheels - 1x1: 0.6 kW / 35 km/h, 3x3: 2.0 kW / 55 km/h, 5x5: 5.0 kW / 75 km/h; stiffness 1, progressive 0.45, ride 0, pressure 1, grip 1, modes auto, steer 30 deg, bInit"));
		}
		{
			FExoVehicleSettings T1, T2, T3;
			ApplyDefaultSettings(*Track15, T1);
			ApplyDefaultSettings(*Track29, T2);
			ApplyDefaultSettings(*Track316, T3);
			const bool bOk = T1.bInit && T2.bInit && T3.bInit
				&& Near(T1.DrivePowerKW, 1.2f, 0.001f) && Near(T1.MaxSpeedKmh, 20, 0.001f)
				&& Near(T2.DrivePowerKW, 3.0f, 0.001f) && Near(T2.MaxSpeedKmh, 30, 0.001f)
				&& Near(T3.DrivePowerKW, 6.0f, 0.001f) && Near(T3.MaxSpeedKmh, 40, 0.001f);
			Check(bOk, TEXT("Stage 5.6 vehicle: ApplyDefaultSettings tracks - 1x5: 1.2 kW / 20 km/h, 2x9: 3.0 kW / 30 km/h, 3x16: 6.0 kW / 40 km/h"));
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
			const float PmaxW1 = 600.0f; // default wheel_1x1 DrivePowerKW = 0.6 kW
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
			const bool bSmooth = Near(Applied0, 0.5f, 1e-3f) && Near(Applied1, 1.0f, 1e-3f) && Near(ThrottleReq0, IdleExpected + 0.5f * 0.5f * PmaxW1, 2.0f);
			// At rest the motor force uses the 1 m/s floor -> request = idle + (Pmax*eta/1 m/s)*0.5 m/s/eta = idle + 0.5*Pmax.
			const bool bReqUp = Near(ThrottleReq1, IdleExpected + 0.5f * PmaxW1, 2.0f);
			// At 3 m/s the request reaches idle + Pmax (clamped to the motor rating).
			S.LinearVelocity = FVector(300.0, 0.0, 0.0);
			StepVehiclePhysics(S, 0.1f, FlatTerrain);
			const float ThrottleReqFast = S.Blocks[Units[0]].RequestedPowerW;
			const bool bReqFast = Near(ThrottleReqFast, IdleExpected + PmaxW1, 2.0f) && ThrottleReqFast > ThrottleReq1 + 200.0f;
			Check(bIdleOk && bNoDrive && bSmooth && bReqUp && bReqFast,
				TEXT("Stage 5.6 vehicle: power draw - idle request 47.2 W (40 W + 0.012*0.6 kW), smoothed throttle ramps 0.5 -> 1.0 over two ticks, full throttle requests idle + 300 W at rest (0.5 m/s floor) and idle + 600 W at 3 m/s (clamped to Pmax); with 0 W supplied (InPowerW = 0) throttle produces no drive force"));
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
			ApplyVehicleSyncEvent(Client, Ev);
			bool bSame = Ev.Type == static_cast<uint8>(EExoConEventType::VehicleSync) && Ev.GridId == S.Id && Ev.IntA == 4 && Ev.IntB == S.Vehicle.SeatBlockIndex
				&& Ev.Floats.Num() == 4 * FloatsPerUnit && Near(Ev.FloatA, 0.25f, 1e-5f) && Near(Ev.FloatB, -0.5f, 1e-5f)
				&& Near(Client.Vehicle.Throttle, 0.25f, 1e-5f) && Near(Client.Vehicle.SpeedKmh, S.Vehicle.SpeedKmh, 1e-4f) && Client.Vehicle.UnitCount == 4;
			for (const int32 Idx : Units)
			{
				bSame &= Near(Client.Blocks[Idx].VehicleState.TravelCm, S.Blocks[Idx].VehicleState.TravelCm, 1e-4f)
					&& Near(Client.Blocks[Idx].VehicleState.LoadN, S.Blocks[Idx].VehicleState.LoadN, 1e-2f)
					&& Client.Blocks[Idx].VehicleState.bContact == S.Blocks[Idx].VehicleState.bContact;
			}
			Check(bSame, TEXT("Stage 5.6 vehicle: VehicleSync event (Type 13) carries unit count, seat, throttle/steer/brake/speed and 16 floats per unit; ApplyVehicleSyncEvent restores summary + per-block telemetry on the client"));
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
					// Keep only the track roller probes (x ~ 250); the ground-clearance probe of the seat block sits around x = 800..900.
					if (Local.X < 500.0)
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
			const bool bTrackOk = DefaultSteps == 1 && LocalSamples.Num() > 0
				&& (MaxX - MinX) < 1.0 && FMath::Abs(MinX - 250.0) < 2.0
				&& (MaxY - MinY) > 340.0 && FMath::Abs(0.5 * (MinY + MaxY) - 50.0) < 3.0;
			Check(bTrackOk, TEXT("Stage 5.6 vehicle yaw: track at 90 deg yaw (default = seat facing +Y) samples ground contact along structure Y through the cell footprint centre (x = 250 constant, y = 50 +/- ~187 cm); default yaw steps from seat = 1"));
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
					// Keep only the wheel contact ray (x = 50); the seat clearance probe sits around x = 800..900.
					if (Local.X < 500.0)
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
			bool bCentre = LocalSamples.Num() > 0;
			for (const FVector2D& P : LocalSamples)
			{
				bCentre = bCentre && FMath::Abs(P.X - 50.0f) < 0.5f && FMath::Abs(P.Y - 50.0f) < 0.5f;
			}
			Check(bCentre && ExoGrid::VehicleDefaultYawSteps(S) == 1, TEXT("Stage 5.6 vehicle yaw: 1x1 wheel block at 90 deg yaw keeps its ground contact ray at the cell centre (50, 50) - the wheel is a cube, yaw only turns the mesh; default yaw from seat = 1"));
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
			FIntVector LeftCell = FIntVector::ZeroValue, RightCell = FIntVector::ZeroValue;
			const bool bCellOk = ExoGrid::VehicleSideMountCell(FIntVector(2, 0, 1), FIntVector(1, 1, 1), FIntVector(5, 1, 1), 1, -1, LeftCell)
				&& ExoGrid::VehicleSideMountCell(FIntVector(2, 2, 1), FIntVector(1, 1, 1), FIntVector(5, 1, 1), 1, +1, RightCell)
				&& LeftCell == FIntVector(0, -1, 1) && RightCell == FIntVector(0, 3, 1);
			S.Blocks[Units[0]].Cell = LeftCell;
			S.Blocks[Units[1]].Cell = RightCell;
			// side cells sit at the hull Z level (z = 1), flush against the hull side faces y = 0 and y = 3, top-aligned with the floor
			for (int32 i = 0; i < 160; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			bool bContact = true;
			for (const int32 Idx : Units) { bContact = bContact && S.Blocks[Idx].VehicleState.bContact == 1; }
			const float OriginZRest = static_cast<float>(S.OriginCm.Z);
			// track contact plane = track cell bottom (z = 1 -> +100 cm local): the structure sinks 1 cell + ~15 cm roller compression
			// -> origin ~ -115 cm; the hull sits ~15 cm below the track plane (within the 30 cm chassis sink allowance).
			const bool bSettle = bContact && S.LinearVelocity.Size() < 1.5f && UpZOf(S) > 0.999f && OriginZRest < -100.0f && OriginZRest > -125.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.2f;
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 side tracks: originZ=%.1f contact=%d speed=%.2f km/h"), OriginZRest, bContact ? 1 : 0, S.Vehicle.SpeedKmh);
			SetAllPower(S, Units, 30000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 3.0f; }
			S.Vehicle.Throttle = 1.0f;
			for (int32 i = 0; i < 25; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float SpeedSide = S.Vehicle.SpeedKmh;
			Check(bCellOk && bSettle && SpeedSide > 4.0f && FMath::Abs(S.OriginCm.Y) < 1.0f && UpZOf(S) > 0.99f,
				TEXT("Stage 5.8 vehicle: side-mounted tracks (5x1x1 tracks in cells (0,-1,1)/(0,3,1) flush on the -Y/+Y faces of the 5x3 floor at the hull Z level) settle onto the terrain (contact, upright, origin rests so the cell bottom touches ground) and drive straight without lateral drift"));
		}
		{
			// 3x3 wheels mounted on the four side faces of a 3x3 floor: cells (3,0,-1)/(-3,0,-1)/(0,3,-1)/(0,-3,-1) -> 2 cells lower than the hull
			FExoStructure S = MakeStruct(303);
			FIntVector C;
			const bool bCells = ExoGrid::VehicleSideMountCell(FIntVector(2, 1, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 0, +1, C) && C == FIntVector(3, 0, -1)
				&& ExoGrid::VehicleSideMountCell(FIntVector(0, 1, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 0, -1, C) && C == FIntVector(-3, 0, -1)
				&& ExoGrid::VehicleSideMountCell(FIntVector(1, 2, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 1, +1, C) && C == FIntVector(0, 3, -1)
				&& ExoGrid::VehicleSideMountCell(FIntVector(1, 0, 1), FIntVector(1, 1, 1), FIntVector(3, 3, 3), 1, -1, C) && C == FIntVector(0, -3, -1);
			AddBlock(S, *Wheel3, FIntVector(3, 0, -1), 100);
			AddBlock(S, *Wheel3, FIntVector(-3, 0, -1), 100);
			AddBlock(S, *Wheel3, FIntVector(0, 3, -1), 100);
			AddBlock(S, *Wheel3, FIntVector(0, -3, -1), 100);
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
			// wheel contact plane = cell bottom (z = -1 -> -100 cm): the structure rises so the 3 m wheels touch the ground -> origin ~ +68 cm, hull bottom ~ 168 cm
			const float OriginZRest = static_cast<float>(S.OriginCm.Z);
			const bool bSettle = bContact && S.LinearVelocity.Size() < 1.5f && UpZOf(S) > 0.999f && OriginZRest > 40.0f && OriginZRest < 90.0f && FMath::Abs(S.Vehicle.SpeedKmh) < 0.2f;
			SetAllPower(S, Units, 8000.0f);
			for (const int32 Idx : Units) { S.Blocks[Idx].Vehicle.DrivePowerKW = 4.0f; }
			S.Vehicle.Throttle = 1.0f;
			for (int32 i = 0; i < 30; ++i) { StepVehiclePhysics(S, 0.1f, FlatTerrain); }
			const float SpeedBig = S.Vehicle.SpeedKmh;
			UE_LOG(LogExoWorld, Display, TEXT("Veh58 side 3x3 wheels: restOriginZ=%.1f speed=%.1f km/h"), OriginZRest, SpeedBig);
			Check(bCells && bSettle && SpeedBig > 4.0f && FMath::Abs(S.OriginCm.Y) < 1.0f && UpZOf(S) > 0.99f,
				TEXT("Stage 5.8 vehicle: four 3x3 wheels side-mounted on the -X/+X/-Y/+Y faces of a 3x3 floor (cells (3,0,-1)/(-3,0,-1)/(0,3,-1)/(0,-3,-1), 2 cells below the hull) settle on the terrain with origin lifted ~+68 cm (wheel contact at the cell bottom), all wheels in contact, then drive straight forward without lateral drift"));
		}

		// Keep test fallback defs alive for the whole run only (they are never registered in ExoBlocks, so runtime is unaffected).
	}
}
