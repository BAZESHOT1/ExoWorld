// ExoWorld Stage 6.0 — mechanisms (Agent MECH-JOINTS): rotors, pistons, hinges.
// Pure topology + kinematic solver + settings helpers + vehicle steering assist + QA console commands + selftests.
// See Docs/STAGE_6_MECH_JOINTS.md for the model, API contract, mesh conventions and limitations.
#include "Construction/ExoJoints.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoBaseSummary.h"
#include "Construction/ExoStructureOps.h"
#include "Construction/ExoVehiclePhysics.h"
#include "Construction/ExoVehicleTypes.h"
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Stage4/ExoItemRegistry.h"
#include "Core/ExoLog.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace ExoJointsDetail
{
	/** Self-test synthetic block defs (never added to the real registry; resolved only by ExoJoints::ResolveDef). */
	TMap<FName, TSharedPtr<FExoBlockDef>> GTestDefs;

	const FIntVector GDir6[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };

	FIntVector DominantAxis(const FVector& V)
	{
		const double Ax = FMath::Abs(V.X), Ay = FMath::Abs(V.Y), Az = FMath::Abs(V.Z);
		if (Ax >= Ay && Ax >= Az)
		{
			return FIntVector(V.X >= 0.0 ? 1 : -1, 0, 0);
		}
		if (Ay >= Az)
		{
			return FIntVector(0, V.Y >= 0.0 ? 1 : -1, 0);
		}
		return FIntVector(0, 0, V.Z >= 0.0 ? 1 : -1);
	}

	/** Block mass in kg: ExoDyn block mass (Def.MassKg or bbox-volume fallback) + inventory item mass. */
	float BlockMassKg(const FExoStructure& S, const FExoBlockInstance& Block, const FExoBlockDef* Def)
	{
		float Mass = 0.0f;
		if (Def)
		{
			ExoDyn::FBlockMassInfo Info;
			if (ExoDyn::GetBlockMassInfo(S, Block, Def, Info) && Info.bPhysical)
			{
				Mass = Info.MassKg;
			}
			else
			{
				Mass = FMath::Max(0.0f, Def->MassKg);
			}
		}
		else
		{
			Mass = 100.0f; // unknown def: deterministic fallback so the lighter-side choice stays stable
		}
		Mass += ExoBase::StacksMassKg(Block.InputItems) + ExoBase::StacksMassKg(Block.OutputItems);
		return Mass;
	}

	/** One active joint candidate while building the graph. */
	struct FJointRec
	{
		int32 JointBlock = INDEX_NONE;
		EExoJointKind Kind = EExoJointKind::None;
		TArray<int32> SideA;       // reachable from the +X face neighbours (head side candidate)
		TArray<int32> SideB;       // reachable from the other neighbours (not already in A)
		TArray<int32> Moving;      // lighter side (moves)
		TArray<int32> Stationary;  // heavier side (stays)
		float MovingMassKg = 0.0f;
		float BaseMassKg = 0.0f;
		bool bFlip = false;
		int32 ParentRec = INDEX_NONE;
	};

	/** Trapezoidal point-to-point drive with acceleration limit and no overshoot (stops exactly at Target). */
	void DriveAxis(float& Pos, float& Vel, float Target, float MaxSpeed, float Accel, float Dt)
	{
		const float Dist0 = Target - Pos;
		if (FMath::Abs(Dist0) < 1.0e-4f && FMath::Abs(Vel) < 1.0e-3f)
		{
			Pos = Target;
			Vel = 0.0f;
			return;
		}
		if (Dt <= 0.0f)
		{
			return;
		}
		const float Dir = (Dist0 >= 0.0f) ? 1.0f : -1.0f;
		const float StopSpeed = FMath::Sqrt(2.0f * Accel * FMath::Abs(Dist0));
		const float Desired = Dir * FMath::Min(MaxSpeed, StopSpeed);
		Vel += FMath::Clamp(Desired - Vel, -Accel * Dt, Accel * Dt);
		const float Step = Vel * Dt;
		const float Dist = Target - Pos;
		if (Step * Dir > 0.0f && FMath::Abs(Step) >= FMath::Abs(Dist))
		{
			Pos = Target;
			Vel = 0.0f;
			return;
		}
		Pos += Step;
		if ((Target - Pos) * Dir < 0.0f)
		{
			Pos = Target;
			Vel = 0.0f;
		}
	}

	FVector AxisVectorForSetting(uint8 Axis)
	{
		switch (Axis)
		{
		case 0: return FVector(1.0, 0.0, 0.0);
		case 2: return FVector(0.0, 0.0, 1.0);
		default: return FVector(0.0, 1.0, 0.0);
		}
	}

	bool JointStateDiffers(const FExoJointState& A, const FExoJointState& B)
	{
		return FMath::Abs(A.AngleDeg - B.AngleDeg) > 1.0e-4f
			|| FMath::Abs(A.AngularSpeedDegS - B.AngularSpeedDegS) > 1.0e-3f
			|| FMath::Abs(A.ExtensionCm - B.ExtensionCm) > 1.0e-4f
			|| FMath::Abs(A.ExtensionSpeedCmS - B.ExtensionSpeedCmS) > 1.0e-3f
			|| A.bMoving != B.bMoving || A.bHasHead != B.bHasHead || A.bFlip != B.bFlip
			|| FMath::Abs(A.MovingMassKg - B.MovingMassKg) > 0.5f || FMath::Abs(A.BaseMassKg - B.BaseMassKg) > 0.5f;
	}

}

namespace ExoJoints
{
	using namespace ExoJointsDetail;

	// ============================================================================================ family / kind
	EExoJointKind KindForFamily(EExoBlockFamily Family)
	{
		switch (Family)
		{
		case EExoBlockFamily::Rotor: return EExoJointKind::Rotor;
		case EExoBlockFamily::Piston: return EExoJointKind::Piston;
		case EExoBlockFamily::Hinge: return EExoJointKind::Hinge;
		default: return EExoJointKind::None;
		}
	}

	bool IsJointFamily(EExoBlockFamily Family)
	{
		return KindForFamily(Family) != EExoJointKind::None;
	}

	// ============================================================================================ def lookup
	const FExoBlockDef* ResolveDef(FName Id)
	{
		if (const FExoBlockDef* D = ExoBlocks::Find(Id))
		{
			return D;
		}
		const TSharedPtr<FExoBlockDef>* Found = GTestDefs.Find(Id);
		return Found ? Found->Get() : nullptr;
	}

	void RegisterTestDef(FName Id, EExoBlockFamily Family, float MassKg, FIntVector SizeCellsBig, FIntVector SizeCellsSmall)
	{
		TSharedPtr<FExoBlockDef> D = MakeShared<FExoBlockDef>();
		D->Id = Id;
		D->Family = Family;
		D->MassKg = MassKg;
		D->SizeCellsBig = SizeCellsBig;
		D->SizeCellsSmall = SizeCellsSmall;
		D->bFunctional = IsJointFamily(Family);
		GTestDefs.Add(Id, D);
	}

	void ClearTestDefs()
	{
		GTestDefs.Reset();
	}

	// ============================================================================================ settings helpers
	const TCHAR* FieldLabel(EExoJointField Field, bool bRu)
	{
		switch (Field)
		{
		case EExoJointField::Mode: return bRu ? TEXT("Режим") : TEXT("Mode");
		case EExoJointField::TargetSpeedDegS: return bRu ? TEXT("Целевая скорость") : TEXT("Target speed");
		case EExoJointField::AccelDegS2: return bRu ? TEXT("Ускорение") : TEXT("Acceleration");
		case EExoJointField::TargetAngleDeg: return bRu ? TEXT("Целевой угол") : TEXT("Target angle");
		case EExoJointField::SpeedDegS: return bRu ? TEXT("Скорость поворота") : TEXT("Rotation speed");
		case EExoJointField::Axis: return bRu ? TEXT("Ось вращения") : TEXT("Rotation axis");
		case EExoJointField::MaxExtensionCm: return bRu ? TEXT("Макс. удлинение") : TEXT("Max extension");
		case EExoJointField::TargetExtensionCm: return bRu ? TEXT("Целевое удлинение") : TEXT("Target extension");
		case EExoJointField::ExtendSpeedCmS: return bRu ? TEXT("Скорость поршня") : TEXT("Piston speed");
		case EExoJointField::SteerActuator: return bRu ? TEXT("Рулевой шарнир") : TEXT("Steering hinge");
		case EExoJointField::SteerMaxDeg: return bRu ? TEXT("Макс. угол руля") : TEXT("Max steer angle");
		default: return TEXT("");
		}
	}

	void FieldRange(EExoJointField Field, float& OutMin, float& OutMax, float& OutStep)
	{
		switch (Field)
		{
		case EExoJointField::Mode: OutMin = 0.0f; OutMax = 1.0f; OutStep = 1.0f; break;
		case EExoJointField::TargetSpeedDegS: OutMin = MinRotSpeedDegS; OutMax = MaxRotSpeedDegS; OutStep = 5.0f; break;
		case EExoJointField::AccelDegS2: OutMin = MinAccelDegS2; OutMax = MaxAccelDegS2; OutStep = 10.0f; break;
		case EExoJointField::TargetAngleDeg: OutMin = MinRotorAngleDeg; OutMax = MaxRotorAngleDeg; OutStep = 1.0f; break;
		case EExoJointField::SpeedDegS: OutMin = MinSpeedDegS; OutMax = MaxSpeedDegS; OutStep = 1.0f; break;
		case EExoJointField::Axis: OutMin = 0.0f; OutMax = 2.0f; OutStep = 1.0f; break;
		case EExoJointField::MaxExtensionCm: OutMin = MinMaxExtensionCm; OutMax = MaxMaxExtensionCm; OutStep = 5.0f; break;
		case EExoJointField::TargetExtensionCm: OutMin = 0.0f; OutMax = MaxMaxExtensionCm; OutStep = 5.0f; break;
		case EExoJointField::ExtendSpeedCmS: OutMin = MinExtendSpeedCmS; OutMax = MaxExtendSpeedCmS; OutStep = 1.0f; break;
		case EExoJointField::SteerActuator: OutMin = 0.0f; OutMax = 1.0f; OutStep = 1.0f; break;
		case EExoJointField::SteerMaxDeg: OutMin = MinSteerMaxDeg; OutMax = MaxSteerMaxDeg; OutStep = 1.0f; break;
		default: OutMin = 0.0f; OutMax = 0.0f; OutStep = 1.0f; break;
		}
	}

	bool IsDiscreteField(EExoJointField Field)
	{
		return Field == EExoJointField::Mode || Field == EExoJointField::Axis || Field == EExoJointField::SteerActuator;
	}

	bool IsFieldApplicable(EExoJointKind Kind, EExoJointField Field)
	{
		if (Field == EExoJointField::Count)
		{
			return false;
		}
		switch (Kind)
		{
		case EExoJointKind::Rotor:
			return Field == EExoJointField::Mode || Field == EExoJointField::TargetSpeedDegS || Field == EExoJointField::AccelDegS2
				|| Field == EExoJointField::TargetAngleDeg || Field == EExoJointField::SpeedDegS;
		case EExoJointKind::Piston:
			return Field == EExoJointField::MaxExtensionCm || Field == EExoJointField::TargetExtensionCm || Field == EExoJointField::ExtendSpeedCmS;
		case EExoJointKind::Hinge:
			return Field == EExoJointField::TargetAngleDeg || Field == EExoJointField::SpeedDegS || Field == EExoJointField::Axis
				|| Field == EExoJointField::SteerActuator || Field == EExoJointField::SteerMaxDeg;
		default:
			return false;
		}
	}

	float ClampField(EExoJointField Field, float Value, const FExoJointSettings& Settings)
	{
		if (!FMath::IsFinite(Value))
		{
			Value = 0.0f;
		}
		switch (Field)
		{
		case EExoJointField::Mode: return FMath::Clamp(FMath::RoundToFloat(Value), 0.0f, 1.0f);
		case EExoJointField::TargetSpeedDegS: return FMath::Clamp(Value, MinRotSpeedDegS, MaxRotSpeedDegS);
		case EExoJointField::AccelDegS2: return FMath::Clamp(Value, MinAccelDegS2, MaxAccelDegS2);
		case EExoJointField::TargetAngleDeg: return FMath::Clamp(Value, MinRotorAngleDeg, MaxRotorAngleDeg);
		case EExoJointField::SpeedDegS: return FMath::Clamp(Value, MinSpeedDegS, MaxSpeedDegS);
		case EExoJointField::Axis: return FMath::Clamp(FMath::RoundToFloat(Value), 0.0f, 2.0f);
		case EExoJointField::MaxExtensionCm: return FMath::Clamp(Value, MinMaxExtensionCm, MaxMaxExtensionCm);
		case EExoJointField::TargetExtensionCm:
		{
			const float MaxExt = FMath::Clamp(Settings.MaxExtensionCm, MinMaxExtensionCm, MaxMaxExtensionCm);
			return FMath::Clamp(Value, 0.0f, MaxExt);
		}
		case EExoJointField::ExtendSpeedCmS: return FMath::Clamp(Value, MinExtendSpeedCmS, MaxExtendSpeedCmS);
		case EExoJointField::SteerActuator: return FMath::Clamp(FMath::RoundToFloat(Value), 0.0f, 1.0f);
		case EExoJointField::SteerMaxDeg: return FMath::Clamp(Value, MinSteerMaxDeg, MaxSteerMaxDeg);
		default: return 0.0f;
		}
	}

	FString FormatValue(EExoJointField Field, const FExoJointSettings& Settings, bool bRu)
	{
		switch (Field)
		{
		case EExoJointField::Mode:
			return Settings.Mode ? (bRu ? TEXT("Угол") : TEXT("Angle")) : (bRu ? TEXT("Вращение") : TEXT("Spin"));
		case EExoJointField::TargetSpeedDegS:
			return bRu ? FString::Printf(TEXT("%.0f°/с (%.0f об/мин)"), Settings.TargetSpeedDegS, Settings.TargetSpeedDegS / 6.0f)
				: FString::Printf(TEXT("%.0f°/s (%.0f rpm)"), Settings.TargetSpeedDegS, Settings.TargetSpeedDegS / 6.0f);
		case EExoJointField::AccelDegS2:
			return bRu ? FString::Printf(TEXT("%.0f°/с²"), Settings.AccelDegS2) : FString::Printf(TEXT("%.0f°/s²"), Settings.AccelDegS2);
		case EExoJointField::TargetAngleDeg:
			return FString::Printf(TEXT("%.0f°"), Settings.TargetAngleDeg);
		case EExoJointField::SpeedDegS:
			return bRu ? FString::Printf(TEXT("%.0f°/с"), Settings.SpeedDegS) : FString::Printf(TEXT("%.0f°/s"), Settings.SpeedDegS);
		case EExoJointField::Axis:
		{
			const int32 Ax = FMath::Clamp<int32>(Settings.Axis, 0, 2);
			return Ax == 0 ? FString(TEXT("X")) : (Ax == 1 ? FString(TEXT("Y")) : FString(TEXT("Z")));
		}
		case EExoJointField::MaxExtensionCm:
			return bRu ? FString::Printf(TEXT("%.0f см"), Settings.MaxExtensionCm) : FString::Printf(TEXT("%.0f cm"), Settings.MaxExtensionCm);
		case EExoJointField::TargetExtensionCm:
			return bRu ? FString::Printf(TEXT("%.0f см"), Settings.TargetExtensionCm) : FString::Printf(TEXT("%.0f cm"), Settings.TargetExtensionCm);
		case EExoJointField::ExtendSpeedCmS:
			return bRu ? FString::Printf(TEXT("%.0f см/с"), Settings.ExtendSpeedCmS) : FString::Printf(TEXT("%.0f cm/s"), Settings.ExtendSpeedCmS);
		case EExoJointField::SteerActuator:
			return Settings.SteerActuator ? (bRu ? TEXT("Вкл") : TEXT("On")) : (bRu ? TEXT("Выкл") : TEXT("Off"));
		case EExoJointField::SteerMaxDeg:
			return FString::Printf(TEXT("%.0f°"), Settings.SteerMaxDeg);
		default:
			return FString();
		}
	}

	void ApplyDefaultSettings(EExoJointKind Kind, FExoJointSettings& OutSettings)
	{
		OutSettings = FExoJointSettings();
		ClampSettings(Kind, OutSettings);
	}

	void ClampSettings(EExoJointKind Kind, FExoJointSettings& InOut)
	{
		for (int32 f = 0; f < static_cast<int32>(EExoJointField::Count); ++f)
		{
			const EExoJointField Field = static_cast<EExoJointField>(f);
			if (IsFieldApplicable(Kind, Field))
			{
				SetField(Field, GetField(Field, InOut), InOut);
			}
		}
	}

	float GetField(EExoJointField Field, const FExoJointSettings& Settings)
	{
		switch (Field)
		{
		case EExoJointField::Mode: return static_cast<float>(Settings.Mode);
		case EExoJointField::TargetSpeedDegS: return Settings.TargetSpeedDegS;
		case EExoJointField::AccelDegS2: return Settings.AccelDegS2;
		case EExoJointField::TargetAngleDeg: return Settings.TargetAngleDeg;
		case EExoJointField::SpeedDegS: return Settings.SpeedDegS;
		case EExoJointField::Axis: return static_cast<float>(Settings.Axis);
		case EExoJointField::MaxExtensionCm: return Settings.MaxExtensionCm;
		case EExoJointField::TargetExtensionCm: return Settings.TargetExtensionCm;
		case EExoJointField::ExtendSpeedCmS: return Settings.ExtendSpeedCmS;
		case EExoJointField::SteerActuator: return static_cast<float>(Settings.SteerActuator);
		case EExoJointField::SteerMaxDeg: return Settings.SteerMaxDeg;
		default: return 0.0f;
		}
	}

	void SetField(EExoJointField Field, float Value, FExoJointSettings& InOut)
	{
		Value = ClampField(Field, Value, InOut);
		switch (Field)
		{
		case EExoJointField::Mode: InOut.Mode = static_cast<uint8>(Value); break;
		case EExoJointField::TargetSpeedDegS: InOut.TargetSpeedDegS = Value; break;
		case EExoJointField::AccelDegS2: InOut.AccelDegS2 = Value; break;
		case EExoJointField::TargetAngleDeg: InOut.TargetAngleDeg = Value; break;
		case EExoJointField::SpeedDegS: InOut.SpeedDegS = Value; break;
		case EExoJointField::Axis: InOut.Axis = static_cast<uint8>(Value); break;
		case EExoJointField::MaxExtensionCm:
			InOut.MaxExtensionCm = Value;
			InOut.TargetExtensionCm = ClampField(EExoJointField::TargetExtensionCm, InOut.TargetExtensionCm, InOut);
			break;
		case EExoJointField::TargetExtensionCm: InOut.TargetExtensionCm = Value; break;
		case EExoJointField::ExtendSpeedCmS: InOut.ExtendSpeedCmS = Value; break;
		case EExoJointField::SteerActuator: InOut.SteerActuator = static_cast<uint8>(Value); break;
		case EExoJointField::SteerMaxDeg: InOut.SteerMaxDeg = Value; break;
		default: break;
		}
	}

	void ClampState(EExoJointKind Kind, const FExoJointSettings& Settings, FExoJointState& InOut)
	{
		if (!FMath::IsFinite(InOut.AngleDeg)) { InOut.AngleDeg = 0.0f; }
		if (!FMath::IsFinite(InOut.AngularSpeedDegS)) { InOut.AngularSpeedDegS = 0.0f; }
		if (!FMath::IsFinite(InOut.ExtensionCm)) { InOut.ExtensionCm = 0.0f; }
		if (!FMath::IsFinite(InOut.ExtensionSpeedCmS)) { InOut.ExtensionSpeedCmS = 0.0f; }
		if (!FMath::IsFinite(InOut.MovingMassKg)) { InOut.MovingMassKg = 0.0f; }
		if (!FMath::IsFinite(InOut.BaseMassKg)) { InOut.BaseMassKg = 0.0f; }
		InOut.bMoving = InOut.bMoving ? 1 : 0;
		InOut.bFlip = InOut.bFlip ? 1 : 0;
		InOut.bHasHead = InOut.bHasHead ? 1 : 0;
		switch (Kind)
		{
		case EExoJointKind::Rotor:
			InOut.AngleDeg = FMath::Clamp(InOut.AngleDeg, MinRotorAngleDeg, MaxRotorAngleDeg);
			InOut.AngularSpeedDegS = FMath::Clamp(InOut.AngularSpeedDegS, MinRotSpeedDegS, MaxRotSpeedDegS);
			break;
		case EExoJointKind::Hinge:
			InOut.AngleDeg = FMath::Clamp(InOut.AngleDeg, MinHingeAngleDeg, MaxHingeAngleDeg);
			InOut.AngularSpeedDegS = FMath::Clamp(InOut.AngularSpeedDegS, -MaxSpeedDegS, MaxSpeedDegS);
			break;
		case EExoJointKind::Piston:
		{
			const float MaxExt = FMath::Clamp(Settings.MaxExtensionCm, MinMaxExtensionCm, MaxMaxExtensionCm);
			InOut.ExtensionCm = FMath::Clamp(InOut.ExtensionCm, 0.0f, MaxExt);
			InOut.ExtensionSpeedCmS = FMath::Clamp(InOut.ExtensionSpeedCmS, -MaxExtendSpeedCmS, MaxExtendSpeedCmS);
			break;
		}
		default:
			// non-joint block carrying stray joint data: clamp into the widest legal joint ranges
			InOut.AngleDeg = FMath::Clamp(InOut.AngleDeg, MinRotorAngleDeg, MaxRotorAngleDeg);
			InOut.AngularSpeedDegS = FMath::Clamp(InOut.AngularSpeedDegS, MinRotSpeedDegS, MaxRotSpeedDegS);
			InOut.ExtensionCm = FMath::Clamp(InOut.ExtensionCm, 0.0f, MaxMaxExtensionCm);
			InOut.ExtensionSpeedCmS = FMath::Clamp(InOut.ExtensionSpeedCmS, -MaxExtendSpeedCmS, MaxExtendSpeedCmS);
			break;
		}
	}

	// ============================================================================================ topology
	bool FExoJointGraph::IsBlockInGroupSubtree(int32 BlockIndex, int32 GroupIndex) const
	{
		return Groups.IsValidIndex(GroupIndex) && GroupIndex > 0 && Groups[GroupIndex].MovingBlocks.Contains(BlockIndex);
	}

	void BuildGraph(const FExoStructure& S, FExoJointGraph& OutGraph)
	{
		const FDefLookup Lookup = [](const FExoBlockInstance& Block) -> const FExoBlockDef* { return ResolveDef(Block.DefId); };
		BuildGraph(S, Lookup, OutGraph);
	}

	void BuildGraph(const FExoStructure& S, const FDefLookup& Lookup, FExoJointGraph& OutGraph)
	{
		OutGraph = FExoJointGraph();
		OutGraph.Groups.Add(FExoJointGroup()); // group 0 = static root
		OutGraph.Groups[0].JointBlock = INDEX_NONE;
		OutGraph.Groups[0].ParentGroup = 0;
		OutGraph.Groups[0].MovingGroup = 0;
		const int32 N = S.Blocks.Num();
		OutGraph.BlockJoint.Init(INDEX_NONE, N);
		OutGraph.BlockGroup.Init(0, N);
		if (N == 0)
		{
			return;
		}

		// ---- 1) defs, joint kinds, masses
		TArray<const FExoBlockDef*> Defs;
		Defs.SetNum(N);
		TArray<EExoJointKind> Kinds;
		Kinds.SetNum(N);
		TArray<float> MassKg;
		MassKg.SetNum(N);
		for (int32 i = 0; i < N; ++i)
		{
			Defs[i] = Lookup(S.Blocks[i]);
			Kinds[i] = (Defs[i] && S.Blocks[i].IsComplete()) ? KindForFamily(Defs[i]->Family) : EExoJointKind::None;
			MassKg[i] = BlockMassKg(S, S.Blocks[i], Defs[i]);
		}

		// ---- 2) occupied cells per block (from CellToBlock; fallback: one cell per block)
		TArray<TArray<FIntVector>> Cells;
		Cells.SetNum(N);
		int32 CellEntries = 0;
		for (const TPair<FIntVector, int32>& Pair : S.CellToBlock)
		{
			if (S.Blocks.IsValidIndex(Pair.Value))
			{
				Cells[Pair.Value].AddUnique(Pair.Key);
				++CellEntries;
			}
		}
		if (CellEntries == 0)
		{
			for (int32 i = 0; i < N; ++i)
			{
				Cells[i].Add(S.Blocks[i].Cell);
			}
		}
		TMap<FIntVector, int32> CellOwner;
		CellOwner.Reserve(N * 2);
		for (int32 i = 0; i < N; ++i)
		{
			for (const FIntVector& C : Cells[i])
			{
				CellOwner.Add(C, i);
			}
		}

		// ---- 3) block face adjacency (6-neighbourhood over occupied cells)
		TArray<TSet<int32>> Adj;
		Adj.SetNum(N);
		for (int32 i = 0; i < N; ++i)
		{
			for (const FIntVector& C : Cells[i])
			{
				for (int32 d = 0; d < 6; ++d)
				{
					const int32* Owner = CellOwner.Find(C + GDir6[d]);
					if (Owner && *Owner != i)
					{
						Adj[i].Add(*Owner);
						Adj[*Owner].Add(i);
					}
				}
			}
		}

		// ---- 4) sides per complete joint block
		auto BfsWithout = [&Adj](int32 JointBlock, const TArray<int32>& Starts) -> TArray<int32>
		{
			TSet<int32> Vis;
			TArray<int32> Queue;
			for (const int32 Start : Starts)
			{
				if (Start == JointBlock || Vis.Contains(Start))
				{
					continue;
				}
				Vis.Add(Start);
				Queue.Add(Start);
			}
			for (int32 qi = 0; qi < Queue.Num(); ++qi)
			{
				for (const int32 Nb : Adj[Queue[qi]])
				{
					if (Nb == JointBlock || Vis.Contains(Nb))
					{
						continue;
					}
					Vis.Add(Nb);
					Queue.Add(Nb);
				}
			}
			Queue.Sort();
			return Queue;
		};

		TArray<FJointRec> Recs;
		for (int32 J = 0; J < N; ++J)
		{
			if (Kinds[J] == EExoJointKind::None)
			{
				continue;
			}
			const FIntVector DirX = DominantAxis(S.Blocks[J].LocalRot.RotateVector(FVector(1.0, 0.0, 0.0)));
			TSet<int32> HeadNb;
			TSet<int32> OtherNb;
			for (const FIntVector& C : Cells[J])
			{
				for (int32 d = 0; d < 6; ++d)
				{
					const int32* Owner = CellOwner.Find(C + GDir6[d]);
					if (!Owner || *Owner == J)
					{
						continue;
					}
					OtherNb.Add(*Owner);
					if (GDir6[d] == DirX)
					{
						HeadNb.Add(*Owner);
					}
				}
			}
			const TArray<int32> SideA = BfsWithout(J, HeadNb.Array());
			TSet<int32> InA;
			InA.Reserve(SideA.Num());
			for (const int32 B : SideA)
			{
				InA.Add(B);
			}
			TArray<int32> OtherStart;
			for (const int32 B : OtherNb)
			{
				if (!InA.Contains(B))
				{
					OtherStart.Add(B);
				}
			}
			const TArray<int32> SideB = BfsWithout(J, OtherStart);
			if (SideA.Num() == 0 || SideB.Num() == 0)
			{
				OutGraph.InactiveJoints.Add(J);
				continue;
			}
			FJointRec Rec;
			Rec.JointBlock = J;
			Rec.Kind = Kinds[J];
			Rec.SideA = SideA;
			Rec.SideB = SideB;
			float MassA = 0.0f, MassB = 0.0f;
			for (const int32 B : SideA) { MassA += MassKg[B]; }
			for (const int32 B : SideB) { MassB += MassKg[B]; }
			// lighter side moves; ties keep the +X head side moving
			Rec.bFlip = (MassB < MassA);
			Rec.Moving = Rec.bFlip ? SideB : SideA;
			Rec.Stationary = Rec.bFlip ? SideA : SideB;
			Rec.MovingMassKg = Rec.bFlip ? MassB : MassA;
			Rec.BaseMassKg = Rec.bFlip ? MassA : MassB;
			Recs.Add(MoveTemp(Rec));
		}
		OutGraph.InactiveJoints.Sort();
		if (Recs.Num() == 0)
		{
			return;
		}

		// ---- 5) hierarchy: parent(j) = innermost other joint K whose moving side contains j's own block
		const int32 NR = Recs.Num();
		for (int32 a = 0; a < NR; ++a)
		{
			int32 Best = INDEX_NONE;
			int32 BestSize = MAX_int32;
			for (int32 b = 0; b < NR; ++b)
			{
				if (b == a)
				{
					continue;
				}
				// Moving is sorted (BFS result sorted by block index)
				if (Recs[b].Moving.Contains(Recs[a].JointBlock) && Recs[b].Moving.Num() < BestSize)
				{
					Best = b;
					BestSize = Recs[b].Moving.Num();
				}
			}
			Recs[a].ParentRec = Best;
		}

		// ---- 6) groups (group index = 1 + rec index)
		OutGraph.Groups.SetNum(1 + NR);
		for (int32 a = 0; a < NR; ++a)
		{
			const FJointRec& Rec = Recs[a];
			const int32 g = 1 + a;
			FExoJointGroup& Grp = OutGraph.Groups[g];
			const int32 J = Rec.JointBlock;
			Grp.JointBlock = J;
			Grp.ParentGroup = (Rec.ParentRec >= 0) ? (1 + Rec.ParentRec) : 0;
			Grp.MovingGroup = g;
			Grp.Kind = Rec.Kind;
			Grp.bFlip = Rec.bFlip;
			Grp.bHasHead = true;
			Grp.MovingBlocks = Rec.Moving;
			Grp.MovingMassKg = Rec.MovingMassKg;
			Grp.BaseMassKg = Rec.BaseMassKg;
			OutGraph.BlockJoint[J] = g;

			// pivot / axis in structure-local rest space
			const FExoBlockInstance& JB = S.Blocks[J];
			const FBox Bounds = ExoStructureOps::BlockLocalBounds(S, JB, Defs[J]);
			const FVector Centre = Bounds.GetCenter();
			const FVector RotX = JB.LocalRot.RotateVector(FVector(1.0, 0.0, 0.0)).GetSafeNormal();
			Grp.PivotLocalCm = Centre;
			Grp.AxisLocal = RotX;
			if (Rec.Kind == EExoJointKind::Hinge)
			{
				const FVector LocalAxis = AxisVectorForSetting(JB.Joint.Axis);
				Grp.AxisLocal = JB.LocalRot.RotateVector(LocalAxis).GetSafeNormal();
			}
			else if (Rec.Kind == EExoJointKind::Piston)
			{
				// rod base at the +X face centre of the block (translation is along AxisLocal; pivot is informational)
				const float HalfExtentX = 0.5f * FMath::Abs(FVector::DotProduct(Bounds.GetSize(), Grp.AxisLocal));
				Grp.PivotLocalCm = Centre + Grp.AxisLocal * HalfExtentX;
			}
		}
		for (int32 a = 0; a < NR; ++a)
		{
			if (Recs[a].ParentRec >= 0)
			{
				OutGraph.Groups[1 + Recs[a].ParentRec].ChildGroups.Add(1 + a);
			}
		}

		// ---- 7) block -> innermost moving group (largest sets first, smallest overwrite) and OwnBlocks
		TArray<int32> Order;
		Order.Reserve(NR);
		for (int32 a = 0; a < NR; ++a) { Order.Add(a); }
		Order.Sort([&Recs](int32 L, int32 R) { return Recs[L].Moving.Num() > Recs[R].Moving.Num(); });
		for (const int32 a : Order)
		{
			for (const int32 B : Recs[a].Moving)
			{
				if (OutGraph.BlockGroup.IsValidIndex(B))
				{
					OutGraph.BlockGroup[B] = 1 + a;
				}
			}
		}
		for (int32 a = 0; a < NR; ++a)
		{
			FExoJointGroup& Grp = OutGraph.Groups[1 + a];
			TSet<int32> ChildBlocks;
			for (const int32 Child : Grp.ChildGroups)
			{
				for (const int32 B : OutGraph.Groups[Child].MovingBlocks)
				{
					ChildBlocks.Add(B);
				}
			}
			for (const int32 B : Grp.MovingBlocks)
			{
				if (!ChildBlocks.Contains(B))
				{
					Grp.OwnBlocks.Add(B);
				}
			}
		}
		OutGraph.bHasActiveJoint = true;
	}

	// ============================================================================================ transforms
	FTransform ComputeGroupLocalTransform(EExoJointKind Kind, const FVector& PivotLocalCm, const FVector& AxisLocal, float Pos)
	{
		FVector Axis = AxisLocal;
		if (!Axis.Normalize())
		{
			Axis = FVector(1.0, 0.0, 0.0);
		}
		switch (Kind)
		{
		case EExoJointKind::Rotor:
		case EExoJointKind::Hinge:
		{
			float Angle = FMath::IsFinite(Pos) ? Pos : 0.0f;
			if (Kind == EExoJointKind::Hinge)
			{
				Angle = FMath::Clamp(Angle, MinHingeAngleDeg, MaxHingeAngleDeg);
			}
			const FQuat R(Axis, FMath::DegreesToRadians(Angle));
			// Rotation about the rest pivot P: x -> R (x - P) + P = R x + (P - R P).
			return FTransform(R, PivotLocalCm - R.RotateVector(PivotLocalCm));
		}
		case EExoJointKind::Piston:
		{
			const float Ext = FMath::Clamp(FMath::IsFinite(Pos) ? Pos : 0.0f, 0.0f, MaxMaxExtensionCm);
			return FTransform(FQuat::Identity, Axis * Ext);
		}
		default:
			return FTransform::Identity;
		}
	}

	FTransform GetGroupLocalTransform(const FExoStructure& S, const FExoJointGraph& Graph, int32 GroupIndex)
	{
		if (GroupIndex <= 0 || !Graph.Groups.IsValidIndex(GroupIndex))
		{
			return FTransform::Identity;
		}
		const FExoJointGroup& Grp = Graph.Groups[GroupIndex];
		if (!S.Blocks.IsValidIndex(Grp.JointBlock))
		{
			return FTransform::Identity;
		}
		const FExoJointState& St = S.Blocks[Grp.JointBlock].JointState;
		const float Pos = (Grp.Kind == EExoJointKind::Piston) ? St.ExtensionCm : St.AngleDeg;
		return ComputeGroupLocalTransform(Grp.Kind, Grp.PivotLocalCm, Grp.AxisLocal, Pos);
	}

	FTransform GetGroupDeltaTransform(const FExoStructure& S, const FExoJointGraph& Graph, int32 GroupIndex)
	{
		FTransform Total = FTransform::Identity;
		int32 Cur = GroupIndex;
		int32 Guard = 0;
		while (Cur > 0 && Graph.Groups.IsValidIndex(Cur) && Guard++ < 256)
		{
			// UE FTransform multiplication: (A * B) applies A first, then B. We need child first, then parent, then
			// grandparent: Total = Local(g) * Local(parent) * ... (append the parent on the right).
			Total = Total * GetGroupLocalTransform(S, Graph, Cur);
			Cur = Graph.Groups[Cur].ParentGroup;
		}
		return Total;
	}

	FTransform GetBlockJointTransform(const FExoStructure& S, const FExoJointGraph& Graph, int32 BlockIndex)
	{
		if (!Graph.BlockGroup.IsValidIndex(BlockIndex))
		{
			return FTransform::Identity;
		}
		return GetGroupDeltaTransform(S, Graph, Graph.BlockGroup[BlockIndex]);
	}

	bool GetBlockJointTransform(const FExoStructure& S, int32 BlockIndex, FTransform& OutDelta)
	{
		OutDelta = FTransform::Identity;
		if (!S.Blocks.IsValidIndex(BlockIndex))
		{
			return false;
		}
		FExoJointGraph Graph;
		BuildGraph(S, Graph);
		OutDelta = GetBlockJointTransform(S, Graph, BlockIndex);
		return Graph.BlockGroup.IsValidIndex(BlockIndex) && Graph.BlockGroup[BlockIndex] > 0;
	}

	// ============================================================================================ simulation
	bool StructureHasCompleteJoint(const FExoStructure& S)
	{
		ExoBlocks::EnsureInit();
		for (const FExoBlockInstance& B : S.Blocks)
		{
			if (B.Progress < 100)
			{
				continue;
			}
			const FExoBlockDef* D = ResolveDef(B.DefId);
			if (D && IsJointFamily(D->Family))
			{
				return true;
			}
		}
		return false;
	}

	uint32 JointTopologySignature(const FExoStructure& S)
	{
		uint32 H = HashCombine(GetTypeHash(S.Blocks.Num()), GetTypeHash(S.Version));
		for (const FExoBlockInstance& B : S.Blocks)
		{
			H = HashCombine(H, GetTypeHash(B.DefId));
			H = HashCombine(H, GetTypeHash(B.Cell.X));
			H = HashCombine(H, GetTypeHash(B.Cell.Y));
			H = HashCombine(H, GetTypeHash(B.Cell.Z));
			H = HashCombine(H, GetTypeHash(static_cast<int32>(B.Progress)));
			H = HashCombine(H, GetTypeHash(FMath::RoundToInt(static_cast<float>(B.LocalRot.X) * 1000.0f)));
			H = HashCombine(H, GetTypeHash(FMath::RoundToInt(static_cast<float>(B.LocalRot.Y) * 1000.0f)));
			H = HashCombine(H, GetTypeHash(FMath::RoundToInt(static_cast<float>(B.LocalRot.Z) * 1000.0f)));
			H = HashCombine(H, GetTypeHash(FMath::RoundToInt(static_cast<float>(B.LocalRot.W) * 1000.0f)));
			H = HashCombine(H, GetTypeHash(static_cast<int32>(B.Joint.Axis)));
			uint32 Inv = 0;
			for (const FExoItemStack& St : B.InputItems) { if (!St.IsEmpty()) { Inv = HashCombine(Inv, HashCombine(GetTypeHash(St.ItemId), GetTypeHash(St.Count))); } }
			for (const FExoItemStack& St : B.OutputItems) { if (!St.IsEmpty()) { Inv = HashCombine(Inv, HashCombine(GetTypeHash(St.ItemId), GetTypeHash(St.Count))); } }
			H = HashCombine(H, Inv);
		}
		return H;
	}

	bool TickStructure(FExoStructure& S, float Dt, bool bDriverSteers, float SteerInput, const FExoJointGraph* GraphOrNull)
	{
		const FDefLookup Lookup = [](const FExoBlockInstance& Block) -> const FExoBlockDef* { return ResolveDef(Block.DefId); };
		return TickStructure(S, Dt, bDriverSteers, SteerInput, Lookup, GraphOrNull);
	}

	bool TickStructure(FExoStructure& S, float Dt, bool bDriverSteers, float SteerInput, const FDefLookup& Lookup, const FExoJointGraph* GraphOrNull)
	{
		const int32 N = S.Blocks.Num();
		if (N == 0)
		{
			return false;
		}
		Dt = FMath::Clamp(FMath::IsFinite(Dt) ? Dt : 0.0f, 0.0f, 0.25f);
		SteerInput = FMath::IsFinite(SteerInput) ? FMath::Clamp(SteerInput, -1.0f, 1.0f) : 0.0f;
		FExoJointGraph LocalGraph;
		const FExoJointGraph* G = GraphOrNull;
		if (!G || G->BlockGroup.Num() != N || G->BlockJoint.Num() != N)
		{
			BuildGraph(S, Lookup, LocalGraph);
			G = &LocalGraph;
		}

		bool bChanged = false;
		for (int32 i = 0; i < N; ++i)
		{
			FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = Lookup(B);
			const EExoJointKind Kind = (Def && B.IsComplete()) ? KindForFamily(Def->Family) : EExoJointKind::None;
			if (Kind == EExoJointKind::None)
			{
				continue;
			}
			FExoJointSettings& Set = B.Joint;
			FExoJointState& St = B.JointState;
			const FExoJointState Old = St;
			const int32 GroupIdx = G->FindGroupForJoint(i);
			if (GroupIdx <= 0 || !G->Groups.IsValidIndex(GroupIdx) || !G->Groups[GroupIdx].bHasHead)
			{
				// inactive joint (no head / no base): stays at rest, reports no head
				St.bHasHead = 0;
				St.bFlip = 0;
				St.bMoving = 0;
				St.AngularSpeedDegS = 0.0f;
				St.ExtensionSpeedCmS = 0.0f;
				St.MovingMassKg = 0.0f;
				St.BaseMassKg = 0.0f;
				if (JointStateDiffers(Old, St))
				{
					bChanged = true;
				}
				continue;
			}
			const FExoJointGroup& Grp = G->Groups[GroupIdx];
			St.bHasHead = 1;
			St.bFlip = Grp.bFlip ? 1 : 0;
			St.MovingMassKg = Grp.MovingMassKg;
			St.BaseMassKg = Grp.BaseMassKg;

			switch (Kind)
			{
			case EExoJointKind::Rotor:
			{
				const float TargetSpeed = FMath::Clamp(Set.TargetSpeedDegS, MinRotSpeedDegS, MaxRotSpeedDegS);
				const float Accel = FMath::Clamp(Set.AccelDegS2, MinAccelDegS2, MaxAccelDegS2);
				if (Set.Mode == 0)
				{
					// Spin: acceleration-limited approach to the signed target angular speed; angle accumulates and wraps.
					if (Dt > 0.0f)
					{
						St.AngularSpeedDegS += FMath::Clamp(TargetSpeed - St.AngularSpeedDegS, -Accel * Dt, Accel * Dt);
						float A = St.AngleDeg + St.AngularSpeedDegS * Dt;
						A = FMath::Fmod(A + 180.0f, 360.0f);
						if (A < 0.0f) { A += 360.0f; }
						St.AngleDeg = A - 180.0f;
					}
					// bMoving = 1 while the rotor is spinning OR still accelerating/braking (a steady spin keeps syncing).
					if (FMath::Abs(TargetSpeed - St.AngularSpeedDegS) <= 0.05f)
					{
						St.AngularSpeedDegS = TargetSpeed; // snap to the exact target speed (no drift)
					}
					St.bMoving = (FMath::Abs(St.AngularSpeedDegS) > 0.02f || FMath::Abs(TargetSpeed - St.AngularSpeedDegS) > 0.05f) ? 1 : 0;
				}
				else
				{
					// Angle: trapezoidal move to the target angle (max speed SpeedDegS, accel AccelDegS2, no overshoot)
					const float Target = FMath::Clamp(Set.TargetAngleDeg, MinRotorAngleDeg, MaxRotorAngleDeg);
					const float MaxSpeed = FMath::Clamp(Set.SpeedDegS, MinSpeedDegS, MaxSpeedDegS);
					DriveAxis(St.AngleDeg, St.AngularSpeedDegS, Target, MaxSpeed, Accel, Dt);
					St.AngleDeg = FMath::Clamp(St.AngleDeg, MinRotorAngleDeg, MaxRotorAngleDeg);
					St.bMoving = (FMath::Abs(St.AngularSpeedDegS) > 0.02f || FMath::Abs(Target - St.AngleDeg) > 0.01f) ? 1 : 0;
					if (St.bMoving == 0) { St.AngularSpeedDegS = 0.0f; }
				}
				break;
			}
			case EExoJointKind::Hinge:
			{
				float Target = FMath::Clamp(Set.TargetAngleDeg, MinHingeAngleDeg, MaxHingeAngleDeg);
				if (Set.SteerActuator != 0 && bDriverSteers)
				{
					// Steering actuator: vehicle steering drives the hinge. Steer +1 (left) must swing the head to the left:
					// for an up-pointing axis (+Z) a negative angle about +Z turns +X toward -Y (left in UE's left-handed frame);
					// an axis pointing down (-Z) flips the sign. Horizontal axes keep the -1 default.
					const float Sign = (Grp.AxisLocal.Z < -1.0e-3f) ? 1.0f : -1.0f;
					const float MaxDefl = FMath::Clamp(Set.SteerMaxDeg, MinSteerMaxDeg, MaxSteerMaxDeg);
					Target = FMath::Clamp(SteerInput * MaxDefl * Sign, MinHingeAngleDeg, MaxHingeAngleDeg);
				}
				const float MaxSpeed = FMath::Clamp(Set.SpeedDegS, MinSpeedDegS, MaxSpeedDegS);
				DriveAxis(St.AngleDeg, St.AngularSpeedDegS, Target, MaxSpeed, MaxSpeed * HingeAccelFactor, Dt);
				St.AngleDeg = FMath::Clamp(St.AngleDeg, MinHingeAngleDeg, MaxHingeAngleDeg);
				St.bMoving = (FMath::Abs(St.AngularSpeedDegS) > 0.02f || FMath::Abs(Target - St.AngleDeg) > 0.01f) ? 1 : 0;
				if (St.bMoving == 0) { St.AngularSpeedDegS = 0.0f; }
				break;
			}
			case EExoJointKind::Piston:
			{
				const float MaxExt = FMath::Clamp(Set.MaxExtensionCm, MinMaxExtensionCm, MaxMaxExtensionCm);
				const float Target = FMath::Clamp(Set.TargetExtensionCm, 0.0f, MaxExt);
				const float Speed = FMath::Clamp(Set.ExtendSpeedCmS, MinExtendSpeedCmS, MaxExtendSpeedCmS);
				float Ext = FMath::Clamp(St.ExtensionCm, 0.0f, MaxExt);
				float ExtV = 0.0f;
				const float Diff = Target - Ext;
				if (FMath::Abs(Diff) > 1.0e-3f)
				{
					const float Step = FMath::Clamp(Diff, -Speed * Dt, Speed * Dt);
					Ext += Step;
					if (FMath::Abs(Target - Ext) <= 1.0e-3f)
					{
						Ext = Target;
						St.bMoving = 0;
					}
					else
					{
						ExtV = (Dt > 0.0f) ? (Step / Dt) : 0.0f;
						St.bMoving = 1;
					}
				}
				else
				{
					Ext = Target;
					St.bMoving = 0;
				}
				St.ExtensionCm = FMath::Clamp(Ext, 0.0f, MaxExt);
				St.ExtensionSpeedCmS = St.bMoving ? ExtV : 0.0f;
				break;
			}
			default:
				break;
			}
			if (Kind == EExoJointKind::Rotor || Kind == EExoJointKind::Hinge)
			{
				St.ExtensionCm = 0.0f;
				St.ExtensionSpeedCmS = 0.0f;
			}
			else if (Kind == EExoJointKind::Piston)
			{
				St.AngleDeg = 0.0f;
				St.AngularSpeedDegS = 0.0f;
			}
			if (JointStateDiffers(Old, St))
			{
				bChanged = true;
			}
		}
		return bChanged;
	}

	// ============================================================================================ vehicle integration
	void ComputeSteerAssist(const FExoStructure& S, TMap<int32, float>& OutOffsetDegByBlock)
	{
		const FDefLookup Lookup = [](const FExoBlockInstance& Block) -> const FExoBlockDef* { return ResolveDef(Block.DefId); };
		ComputeSteerAssist(S, Lookup, nullptr, OutOffsetDegByBlock);
	}

	void ComputeSteerAssist(const FExoStructure& S, const FExoJointGraph& Graph, TMap<int32, float>& OutOffsetDegByBlock)
	{
		const FDefLookup Lookup = [](const FExoBlockInstance& Block) -> const FExoBlockDef* { return ResolveDef(Block.DefId); };
		ComputeSteerAssist(S, Lookup, &Graph, OutOffsetDegByBlock);
	}

	void ComputeSteerAssist(const FExoStructure& S, const FDefLookup& Lookup, const FExoJointGraph* GraphOrNull, TMap<int32, float>& OutOffsetDegByBlock)
	{
		OutOffsetDegByBlock.Reset();
		// fast path: only structures with a complete steering hinge block need the graph
		bool bHasSteeringHinge = false;
		for (const FExoBlockInstance& B : S.Blocks)
		{
			if (B.Progress < 100 || B.Joint.SteerActuator == 0)
			{
				continue;
			}
			const FExoBlockDef* D = Lookup(B);
			if (D && KindForFamily(D->Family) == EExoJointKind::Hinge)
			{
				bHasSteeringHinge = true;
				break;
			}
		}
		if (!bHasSteeringHinge)
		{
			return;
		}
		FExoJointGraph LocalGraph;
		const FExoJointGraph* G = GraphOrNull;
		if (!G || G->BlockGroup.Num() != S.Blocks.Num())
		{
			BuildGraph(S, Lookup, LocalGraph);
			G = &LocalGraph;
		}
		for (int32 g = 1; g < G->Groups.Num(); ++g)
		{
			const FExoJointGroup& Grp = G->Groups[g];
			if (Grp.Kind != EExoJointKind::Hinge || !Grp.bHasHead || !S.Blocks.IsValidIndex(Grp.JointBlock))
			{
				continue;
			}
			const FExoBlockInstance& HB = S.Blocks[Grp.JointBlock];
			if (HB.Joint.SteerActuator == 0)
			{
				continue;
			}
			// yaw-equivalent steer angle of the head rotation: rotation theta about AxisLocal contributes theta * AxisLocal.Z
			// yaw (right-handed about +Z = right turn in UE); steering convention is + = left -> offset = -theta * AxisLocal.Z.
			const float Offset = FMath::Clamp(-FMath::Clamp(HB.JointState.AngleDeg, MinHingeAngleDeg, MaxHingeAngleDeg) * Grp.AxisLocal.Z, -MaxSteerAssistDeg, MaxSteerAssistDeg);
			for (const int32 BIdx : Grp.MovingBlocks)
			{
				if (!S.Blocks.IsValidIndex(BIdx))
				{
					continue;
				}
				const FExoBlockDef* D = Lookup(S.Blocks[BIdx]);
				if (D && D->VehiclePart != EExoVehiclePart::None)
				{
					OutOffsetDegByBlock.Add(BIdx, Offset);
				}
			}
		}
	}

	// ============================================================================================ QA console commands
	namespace
	{
		UExoConstructionSubsystem* QaGetCon(UWorld* World)
		{
			return World ? World->GetSubsystem<UExoConstructionSubsystem>() : nullptr;
		}

		void ExoJointSetCmd(const TArray<FString>& Args, UWorld* World)
		{
			UExoConstructionSubsystem* Con = QaGetCon(World);
			if (!Con || !Con->IsAuthority() || Args.Num() < 4)
			{
				return;
			}
			const int32 Sid = FCString::Atoi(*Args[0]);
			const int32 Block = FCString::Atoi(*Args[1]);
			const int32 Field = FCString::Atoi(*Args[2]);
			const float Value = FCString::Atof(*Args[3]);
			if (Field < 0 || Field >= static_cast<int32>(EExoJointField::Count))
			{
				return;
			}
			Con->RequestSetJointField(Sid, Block, static_cast<EExoJointField>(Field), Value);
		}

		void ExoJointInfoCmd(const TArray<FString>& Args, UWorld* World)
		{
			UExoConstructionSubsystem* Con = QaGetCon(World);
			if (!Con)
			{
				return;
			}
			ExoBlocks::EnsureInit();
			const int32 OnlySid = (Args.Num() >= 1) ? FCString::Atoi(*Args[0]) : 0;
			for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Con->GetStructures())
			{
				if (OnlySid != 0 && Pair.Key != OnlySid)
				{
					continue;
				}
				if (!Pair.Value.IsValid())
				{
					continue;
				}
				for (int32 i = 0; i < Pair.Value->Blocks.Num(); ++i)
				{
					const FExoBlockInstance& B = Pair.Value->Blocks[i];
					const FExoBlockDef* D = ExoBlocks::Find(B.DefId);
					const EExoJointKind Kind = D ? KindForFamily(D->Family) : EExoJointKind::None;
					if (Kind == EExoJointKind::None)
					{
						continue;
					}
					UE_LOG(LogExoWorld, Log, TEXT("JointInfo: sid=%d block=%d def=%s kind=%d complete=%d mode=%d angle=%.1f/%.1f v=%.1f ext=%.1f/%.1f extv=%.1f axis=%d steerAct=%d steerMax=%.0f hasHead=%d flip=%d moving=%d mass=%.0f/%.0f"),
						Pair.Key, i, *B.DefId.ToString(), static_cast<int32>(Kind), B.IsComplete() ? 1 : 0, static_cast<int32>(B.Joint.Mode),
						B.JointState.AngleDeg, B.Joint.TargetAngleDeg, B.JointState.AngularSpeedDegS, B.JointState.ExtensionCm, B.Joint.TargetExtensionCm,
						B.JointState.ExtensionSpeedCmS, static_cast<int32>(B.Joint.Axis), static_cast<int32>(B.Joint.SteerActuator), B.Joint.SteerMaxDeg,
						static_cast<int32>(B.JointState.bHasHead), static_cast<int32>(B.JointState.bFlip), static_cast<int32>(B.JointState.bMoving),
						B.JointState.MovingMassKg, B.JointState.BaseMassKg);
				}
			}
		}

		void ExoJointBuildTestCmd(const TArray<FString>& Args, UWorld* World)
		{
			UExoConstructionSubsystem* Con = QaGetCon(World);
			if (Con && Con->IsAuthority())
			{
				Con->QaJointBuildTest(Args.Num() >= 1 ? Args[0] : FString(TEXT("rotor")));
			}
		}

		FAutoConsoleCommandWithWorldAndArgs GExoJointInfoCmd(TEXT("ExoJointInfo"), TEXT("ExoJointInfo [Sid] - log settings + runtime state of every rotor / piston / hinge block."),
			FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoJointInfoCmd));
		FAutoConsoleCommandWithWorldAndArgs GExoJointSetCmd(TEXT("ExoJointSet"), TEXT("ExoJointSet <Sid> <BlockIndex> <FieldInt> <Value> - apply one joint setting (authority)."),
			FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoJointSetCmd));
		FAutoConsoleCommandWithWorldAndArgs GExoJointBuildTestCmd(TEXT("ExoJointBuildTest"), TEXT("ExoJointBuildTest [rotor|hinge|piston] - spawn a demo mechanism rig in front of the player (authority)."),
			FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoJointBuildTestCmd));

		// Stage 6.0 QA: demo structure with merged walls/plates/floors/doors/garage/window (for screenshots) + door toggle.
		void ExoBlockBuildTestCmd(const TArray<FString>& Args, UWorld* World)
		{
			UExoConstructionSubsystem* Con = QaGetCon(World);
			if (Con && Con->IsAuthority())
			{
				Con->QaBlockBuildTest(Args.Num() >= 1 ? Args[0] : FString(TEXT("demo")));
			}
		}
		void ExoToggleBlockCmd(const TArray<FString>& Args, UWorld* World)
		{
			UExoConstructionSubsystem* Con = QaGetCon(World);
			if (Con && Con->IsAuthority() && Args.Num() >= 2)
			{
				Con->QaToggleBlockEnabled(FCString::Atoi(*Args[0]), FCString::Atoi(*Args[1]));
			}
		}
		FAutoConsoleCommandWithWorldAndArgs GExoBlockBuildTestCmd(TEXT("ExoBlockBuildTest"), TEXT("ExoBlockBuildTest - spawn a demo construction-block structure (walls/plates/doors/garage/window) in front of the player (authority)."),
			FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoBlockBuildTestCmd));
		FAutoConsoleCommandWithWorldAndArgs GExoToggleBlockCmd(TEXT("ExoToggleBlock"), TEXT("ExoToggleBlock <Sid> <BlockIndex> - toggle block enabled state (doors open/close) on authority."),
			FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoToggleBlockCmd));
	}

	// ============================================================================================ selftests
	bool SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		ExoBlocks::EnsureInit();
		ExoItems::EnsureInit();
		auto Check = [&OutPass, &OutFail](bool bCondition, const TCHAR* Label)
		{
			(bCondition ? OutPass : OutFail).Add(FString(Label));
		};
		auto Near = [](float A, float B, float Tol) { return FMath::Abs(A - B) <= Tol; };
		auto NearV = [](const FVector& A, const FVector& B, float Tol) { return (A - B).Size() <= Tol; };

		// self-test synthetic defs (resolved by ExoJoints::ResolveDef; real registry defs are used for everything else)
		RegisterTestDef(TEXT("jt_rotor_a"), EExoBlockFamily::Rotor, 70.0f);
		RegisterTestDef(TEXT("jt_hinge_a"), EExoBlockFamily::Hinge, 80.0f);
		RegisterTestDef(TEXT("jt_hinge_b"), EExoBlockFamily::Hinge, 80.0f);
		RegisterTestDef(TEXT("jt_piston_a"), EExoBlockFamily::Piston, 90.0f);
		RegisterTestDef(TEXT("jt_heavy"), EExoBlockFamily::Block, 500.0f);
		RegisterTestDef(TEXT("jt_light"), EExoBlockFamily::Block, 40.0f);

		struct FRig
		{
			FExoStructure S;
			FRig()
			{
				S.Id = 1;
				S.OwnerPlayerId = 1;
				S.GridKind = 0;
			}
			int32 Add(FName DefId, FIntVector Cell, const FQuat& Rot = FQuat::Identity, uint8 Progress = 100)
			{
				FExoBlockInstance B;
				B.Index = S.Blocks.Num();
				B.DefId = DefId;
				B.Cell = Cell;
				B.LocalRot = Rot;
				B.Progress = Progress;
				S.Blocks.Add(B);
				return S.Blocks.Num() - 1;
			}
			void Finish()
			{
				ExoStructureOps::RebuildOccupancy(S);
				for (int32 i = 0; i < S.Blocks.Num(); ++i) { S.Blocks[i].Index = i; }
			}
		};

		// ============================================================ 1) family / kind
		{
			const bool bOk = KindForFamily(EExoBlockFamily::Rotor) == EExoJointKind::Rotor
				&& KindForFamily(EExoBlockFamily::Piston) == EExoJointKind::Piston
				&& KindForFamily(EExoBlockFamily::Hinge) == EExoJointKind::Hinge
				&& KindForFamily(EExoBlockFamily::Block) == EExoJointKind::None
				&& KindForFamily(EExoBlockFamily::Plate) == EExoJointKind::None
				&& KindForFamily(EExoBlockFamily::Door) == EExoJointKind::None
				&& KindForFamily(EExoBlockFamily::GarageDoor) == EExoJointKind::None
				&& KindForFamily(EExoBlockFamily::Window) == EExoJointKind::None
				&& IsJointFamily(EExoBlockFamily::Rotor) && IsJointFamily(EExoBlockFamily::Piston) && IsJointFamily(EExoBlockFamily::Hinge)
				&& !IsJointFamily(EExoBlockFamily::Plate) && !IsJointFamily(EExoBlockFamily::Door) && !IsJointFamily(EExoBlockFamily::Window)
				&& !IsJointFamily(EExoBlockFamily::Wheel) && !IsJointFamily(EExoBlockFamily::GarageDoor);
			Check(bOk, TEXT("Stage 6.0 joints: KindForFamily maps Rotor/Piston/Hinge to joint kinds; Plate/Door/GarageDoor/Window/Block/Wheel map to None (IsJointFamily false)"));
		}

		// ============================================================ 2) defaults, ranges, applicability
		{
			FExoJointSettings R, P, H;
			ApplyDefaultSettings(EExoJointKind::Rotor, R);
			ApplyDefaultSettings(EExoJointKind::Piston, P);
			ApplyDefaultSettings(EExoJointKind::Hinge, H);
			const bool bDefaults = Near(R.TargetSpeedDegS, 60, 1e-4f) && Near(R.AccelDegS2, 180, 1e-4f) && Near(R.TargetAngleDeg, 0, 1e-4f)
				&& Near(R.SpeedDegS, 45, 1e-4f) && R.Mode == 0 && R.Axis == 1
				&& Near(P.MaxExtensionCm, 200, 1e-4f) && Near(P.TargetExtensionCm, 0, 1e-4f) && Near(P.ExtendSpeedCmS, 20, 1e-4f)
				&& Near(H.TargetAngleDeg, 0, 1e-4f) && Near(H.SpeedDegS, 45, 1e-4f) && H.Axis == 1 && H.SteerActuator == 0 && Near(H.SteerMaxDeg, 30, 1e-4f);
			const bool bApplic = IsFieldApplicable(EExoJointKind::Rotor, EExoJointField::Mode) && IsFieldApplicable(EExoJointKind::Rotor, EExoJointField::AccelDegS2)
				&& !IsFieldApplicable(EExoJointKind::Rotor, EExoJointField::Axis) && !IsFieldApplicable(EExoJointKind::Rotor, EExoJointField::TargetExtensionCm)
				&& !IsFieldApplicable(EExoJointKind::Rotor, EExoJointField::SteerActuator)
				&& IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::Axis) && IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::SteerActuator)
				&& IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::SteerMaxDeg) && IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::TargetAngleDeg)
				&& !IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::Mode) && !IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::MaxExtensionCm)
				&& IsFieldApplicable(EExoJointKind::Piston, EExoJointField::MaxExtensionCm) && IsFieldApplicable(EExoJointKind::Piston, EExoJointField::TargetExtensionCm)
				&& IsFieldApplicable(EExoJointKind::Piston, EExoJointField::ExtendSpeedCmS) && !IsFieldApplicable(EExoJointKind::Piston, EExoJointField::TargetAngleDeg)
				&& !IsFieldApplicable(EExoJointKind::Piston, EExoJointField::SteerActuator) && !IsFieldApplicable(EExoJointKind::None, EExoJointField::Mode)
				&& !IsFieldApplicable(EExoJointKind::Hinge, EExoJointField::Count);
			float Mn = 0, Mx = 0, Sp = 0;
			bool bRanges = true;
			FieldRange(EExoJointField::TargetSpeedDegS, Mn, Mx, Sp); bRanges &= Near(Mn, -360, 1e-4f) && Near(Mx, 360, 1e-4f) && Sp > 0;
			FieldRange(EExoJointField::AccelDegS2, Mn, Mx, Sp); bRanges &= Near(Mn, 20, 1e-4f) && Near(Mx, 720, 1e-4f);
			FieldRange(EExoJointField::TargetAngleDeg, Mn, Mx, Sp); bRanges &= Near(Mn, -3600, 1e-4f) && Near(Mx, 3600, 1e-4f);
			FieldRange(EExoJointField::SpeedDegS, Mn, Mx, Sp); bRanges &= Near(Mn, 5, 1e-4f) && Near(Mx, 180, 1e-4f);
			FieldRange(EExoJointField::Axis, Mn, Mx, Sp); bRanges &= Near(Mn, 0, 1e-4f) && Near(Mx, 2, 1e-4f) && Near(Sp, 1, 1e-4f);
			FieldRange(EExoJointField::MaxExtensionCm, Mn, Mx, Sp); bRanges &= Near(Mn, 50, 1e-4f) && Near(Mx, 600, 1e-4f);
			FieldRange(EExoJointField::TargetExtensionCm, Mn, Mx, Sp); bRanges &= Near(Mn, 0, 1e-4f) && Near(Mx, 600, 1e-4f);
			FieldRange(EExoJointField::ExtendSpeedCmS, Mn, Mx, Sp); bRanges &= Near(Mn, 2, 1e-4f) && Near(Mx, 100, 1e-4f);
			FieldRange(EExoJointField::SteerActuator, Mn, Mx, Sp); bRanges &= Near(Mn, 0, 1e-4f) && Near(Mx, 1, 1e-4f);
			FieldRange(EExoJointField::SteerMaxDeg, Mn, Mx, Sp); bRanges &= Near(Mn, 10, 1e-4f) && Near(Mx, 60, 1e-4f);
			FieldRange(EExoJointField::Mode, Mn, Mx, Sp); bRanges &= Near(Mn, 0, 1e-4f) && Near(Mx, 1, 1e-4f) && Near(Sp, 1, 1e-4f);
			Check(bDefaults && bApplic && bRanges, TEXT("Stage 6.0 joints: default settings (60 deg/s, 180 deg/s^2, angle 0, 45 deg/s, Axis Y, 200/0/20 cm, steer off / 30 deg), FieldRange bounds and IsFieldApplicable per kind (SteerActuator hinge only)"));
		}

		// ============================================================ 3) clamp / SetField
		{
			FExoJointSettings S;
			ApplyDefaultSettings(EExoJointKind::Hinge, S);
			S = FExoJointSettings();
			SetField(EExoJointField::Mode, 5.0f, S);
			const uint8 ModeHi = S.Mode;
			SetField(EExoJointField::Mode, 0.6f, S);
			const uint8 ModeRound = S.Mode;
			SetField(EExoJointField::Axis, -3.0f, S);
			const uint8 AxisLo = S.Axis;
			SetField(EExoJointField::Axis, 7.0f, S);
			const uint8 AxisHi = S.Axis;
			SetField(EExoJointField::TargetSpeedDegS, 999.0f, S);
			SetField(EExoJointField::AccelDegS2, 1.0f, S);
			SetField(EExoJointField::SpeedDegS, 500.0f, S);
			SetField(EExoJointField::MaxExtensionCm, 5000.0f, S);
			SetField(EExoJointField::TargetExtensionCm, 450.0f, S);
			const float ExtAtMax600 = S.TargetExtensionCm;
			SetField(EExoJointField::MaxExtensionCm, 200.0f, S);
			const float ExtAfterShrink = S.TargetExtensionCm;
			SetField(EExoJointField::TargetExtensionCm, -40.0f, S);
			const float ExtNeg = S.TargetExtensionCm;
			SetField(EExoJointField::ExtendSpeedCmS, 0.1f, S);
			SetField(EExoJointField::SteerMaxDeg, 120.0f, S);
			SetField(EExoJointField::SteerActuator, 0.7f, S);
			SetField(EExoJointField::TargetAngleDeg, NAN, S);
			const bool bOk = ModeHi == 1 && ModeRound == 1 && AxisLo == 0 && AxisHi == 2
				&& Near(S.TargetSpeedDegS, 360, 1e-4f) && Near(S.AccelDegS2, 20, 1e-4f) && Near(S.SpeedDegS, 180, 1e-4f)
				&& Near(ExtAtMax600, 450, 1e-4f) && Near(ExtAfterShrink, 200, 1e-4f) && Near(ExtNeg, 0, 1e-4f)
				&& Near(S.ExtendSpeedCmS, 2, 1e-4f) && Near(S.SteerMaxDeg, 60, 1e-4f) && S.SteerActuator == 1 && FMath::IsFinite(S.TargetAngleDeg);
			Check(bOk, TEXT("Stage 6.0 joints: SetField/ClampField clamp to legal ranges (Mode/Axis/SteerActuator round+clamp, speed 360, accel 20, speed 180, ext 50..600, TargetExtension <= MaxExtension and >= 0, steer 10..60, NaN safe)"));
		}

		// ============================================================ 4) labels / formatting / discrete
		{
			FExoJointSettings S;
			const bool bLabels = FCString::Strcmp(FieldLabel(EExoJointField::Mode, true), FieldLabel(EExoJointField::Mode, false)) != 0
				&& FCString::Strcmp(FieldLabel(EExoJointField::SteerActuator, true), FieldLabel(EExoJointField::SteerActuator, false)) != 0
				&& FString(FieldLabel(EExoJointField::Mode, false)) == FString(TEXT("Mode"))
				&& FString(FieldLabel(EExoJointField::SteerActuator, false)) == FString(TEXT("Steering hinge"))
				&& FString(FieldLabel(EExoJointField::Mode, true)) == FString(TEXT("Режим"))
				&& FString(FieldLabel(EExoJointField::SteerActuator, true)) == FString(TEXT("Рулевой шарнир"));
			const bool bFmt = FormatValue(EExoJointField::Mode, S, false) == TEXT("Spin") && FormatValue(EExoJointField::Mode, S, true) == TEXT("Вращение")
				&& FormatValue(EExoJointField::Axis, S, false) == TEXT("Y") && FormatValue(EExoJointField::SteerActuator, S, false) == TEXT("Off")
				&& FormatValue(EExoJointField::SteerActuator, S, true) == TEXT("Выкл") && FormatValue(EExoJointField::TargetAngleDeg, S, false) == TEXT("0°")
				&& FormatValue(EExoJointField::MaxExtensionCm, S, false) == TEXT("200 cm") && FormatValue(EExoJointField::ExtendSpeedCmS, S, true) == TEXT("20 см/с");
			const bool bDisc = IsDiscreteField(EExoJointField::Mode) && IsDiscreteField(EExoJointField::Axis) && IsDiscreteField(EExoJointField::SteerActuator)
				&& !IsDiscreteField(EExoJointField::TargetAngleDeg) && !IsDiscreteField(EExoJointField::SteerMaxDeg) && !IsDiscreteField(EExoJointField::TargetSpeedDegS);
			S.Mode = 1;
			const bool bFmt2 = FormatValue(EExoJointField::Mode, S, false) == TEXT("Angle") && FormatValue(EExoJointField::Mode, S, true) == TEXT("Угол")
				&& FormatValue(EExoJointField::SteerActuator, S, false) == TEXT("Off");
			S.SteerActuator = 1;
			const bool bFmt3 = FormatValue(EExoJointField::SteerActuator, S, false) == TEXT("On") && FormatValue(EExoJointField::SteerActuator, S, true) == TEXT("Вкл");
			Check(bLabels && bFmt && bFmt2 && bFmt3 && bDisc, TEXT("Stage 6.0 joints: RU/EN field labels + formatted values (Spin/Angle, X/Y/Z, On/Off, deg, cm, cm/s) and IsDiscreteField (Mode, Axis, SteerActuator)"));
		}

		// ============================================================ 5) single rotor splitting a chain (lighter +X head moves)
		{
			FRig Rig;
			const int32 B0 = Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			const int32 B1 = Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 B2 = Rig.Add(TEXT("jt_heavy"), FIntVector(2, 0, 0));
			const int32 Rotor = Rig.Add(TEXT("jt_rotor_a"), FIntVector(3, 0, 0));
			const int32 H1 = Rig.Add(TEXT("jt_light"), FIntVector(4, 0, 0));
			const int32 H2 = Rig.Add(TEXT("jt_light"), FIntVector(5, 0, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bOk = G.Groups.Num() == 2 && G.bHasActiveJoint && G.BlockJoint[Rotor] == 1 && G.BlockJoint[B0] == INDEX_NONE
				&& G.BlockGroup[B0] == 0 && G.BlockGroup[B1] == 0 && G.BlockGroup[B2] == 0 && G.BlockGroup[Rotor] == 0
				&& G.BlockGroup[H1] == 1 && G.BlockGroup[H2] == 1
				&& G.Groups[1].MovingBlocks.Num() == 2 && G.Groups[1].MovingBlocks.Contains(H1) && G.Groups[1].MovingBlocks.Contains(H2)
				&& !G.Groups[1].bFlip && G.Groups[1].bHasHead && G.Groups[1].ParentGroup == 0 && G.Groups[1].MovingGroup == 1
				&& G.Groups[1].Kind == EExoJointKind::Rotor && Near(G.Groups[1].MovingMassKg, 80.0f, 0.5f) && Near(G.Groups[1].BaseMassKg, 1500.0f, 0.5f)
				&& NearV(G.Groups[1].PivotLocalCm, FVector(350, 50, 50), 0.01) && NearV(G.Groups[1].AxisLocal, FVector(1, 0, 0), 0.001)
				&& G.InactiveJoints.Num() == 0;
			Check(bOk, TEXT("Stage 6.0 joints: single rotor between 3 heavy base blocks and 2 light head blocks -> head side (local +X) moves: bFlip=0, MovingBlocks = head only, mass 80/1500 kg, pivot at cell centre (350,50,50), axis +X, base + rotor block stay in root group"));
		}

		// ============================================================ 6) lighter side selection flips to side B + inventory mass
		{
			FRig Rig;
			const int32 L1 = Rig.Add(TEXT("jt_light"), FIntVector(-1, 0, 0));
			const int32 L2 = Rig.Add(TEXT("jt_light"), FIntVector(-2, 0, 0));
			const int32 Rotor = Rig.Add(TEXT("jt_rotor_a"), FIntVector(0, 0, 0));
			const int32 H1 = Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 H2 = Rig.Add(TEXT("jt_heavy"), FIntVector(2, 0, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bFlip = G.Groups.Num() == 2 && G.Groups[1].bFlip && G.Groups[1].MovingBlocks.Num() == 2
				&& G.Groups[1].MovingBlocks.Contains(L1) && G.Groups[1].MovingBlocks.Contains(L2)
				&& G.BlockGroup[H1] == 0 && G.BlockGroup[H2] == 0 && G.BlockGroup[Rotor] == 0
				&& Near(G.Groups[1].MovingMassKg, 80.0f, 0.5f) && Near(G.Groups[1].BaseMassKg, 1000.0f, 0.5f);
			// inventory mass: a light block loaded with heavy cargo becomes the heavier side -> the other (empty) side moves
			FRig Rig2;
			const int32 C1 = Rig2.Add(TEXT("jt_light"), FIntVector(0, 0, 0));
			const int32 C2 = Rig2.Add(TEXT("jt_light"), FIntVector(1, 0, 0));
			Rig2.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			const int32 E1 = Rig2.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			// side B (blocks 0,1) carries 400 units of cargo -> heavier than the empty light block on side A
			{
				FExoItemStack Stack;
				Stack.ItemId = FName(TEXT("wood_log"));
				Stack.Count = 400;
				Rig2.S.Blocks[C1].InputItems.Add(Stack);
			}
			Rig2.Finish();
			FExoJointGraph G2;
			BuildGraph(Rig2.S, G2);
			const bool bInv = G2.Groups.Num() == 2 && !G2.Groups[1].bFlip && G2.Groups[1].MovingBlocks.Contains(E1)
				&& !G2.Groups[1].MovingBlocks.Contains(C1) && !G2.Groups[1].MovingBlocks.Contains(C2)
				&& G2.Groups[1].BaseMassKg > G2.Groups[1].MovingMassKg + 100.0f;
			Check(bFlip && bInv, TEXT("Stage 6.0 joints: lighter-side selection - with a light B side (2x40 kg) and heavy +X side (2x500 kg) the rotor sets bFlip=1 and moves side B; cargo in a block's inventory counts toward its side mass (loaded B side becomes heavier -> unloaded +X side moves)"));
		}

		// ============================================================ 7) joints without a head / base are inactive
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 Rotor = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0)); // +X side empty
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			Rig.S.Blocks[Rotor].Joint.Mode = 0;
			Rig.S.Blocks[Rotor].Joint.TargetSpeedDegS = 120.0f;
			Rig.S.Blocks[Rotor].JointState.bHasHead = 1;
			const bool bChanged = TickStructure(Rig.S, 0.05f, false, 0.0f);
			const bool bOk = G.Groups.Num() == 1 && !G.bHasActiveJoint && G.InactiveJoints.Num() == 1 && G.InactiveJoints[0] == Rotor
				&& G.BlockJoint[Rotor] == INDEX_NONE && G.BlockGroup[Rotor] == 0
				&& Rig.S.Blocks[Rotor].JointState.bHasHead == 0 && Rig.S.Blocks[Rotor].JointState.bMoving == 0
				&& Near(Rig.S.Blocks[Rotor].JointState.AngleDeg, 0.0f, 1e-4f) && Near(Rig.S.Blocks[Rotor].JointState.AngularSpeedDegS, 0.0f, 1e-4f);
			// lone joint block in its own structure
			FRig Lone;
			Lone.Add(TEXT("jt_hinge_a"), FIntVector(0, 0, 0));
			Lone.Finish();
			FExoJointGraph GL;
			BuildGraph(Lone.S, GL);
			Check(bOk && GL.Groups.Num() == 1 && GL.InactiveJoints.Num() == 1, TEXT("Stage 6.0 joints: joint without a head side (rotor at the end of a chain) or without any neighbour (lone hinge) has no group, is listed in InactiveJoints and never moves (bHasHead=0, angle/speed stay 0)"));
		}

		// ============================================================ 8) hinge axis + LocalRot + pivot
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			// hinge rotated 90 deg yaw: local +X -> structure +Y, local +Y -> structure -X. Generic blocks rotate about the
			// cell min corner (engine convention), so Cell = (3,0,0) puts the rotated footprint on lattice cell (2,0,0).
			const int32 Hinge = Rig.Add(TEXT("jt_hinge_a"), FIntVector(3, 0, 0), FQuat(FVector(0, 0, 1), FMath::DegreesToRadians(90.0)));
			Rig.Add(TEXT("jt_light"), FIntVector(2, 1, 0)); // head neighbour in structure +Y (rotated +X face)
			Rig.Add(TEXT("jt_light"), FIntVector(2, 2, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bRot = G.Groups.Num() == 2 && G.Groups[1].Kind == EExoJointKind::Hinge && G.Groups[1].MovingBlocks.Num() == 2
				&& G.Groups[1].MovingBlocks.Contains(3) && G.Groups[1].MovingBlocks.Contains(4)
				&& NearV(G.Groups[1].PivotLocalCm, FVector(250, 50, 50), 0.01)
				&& NearV(G.Groups[1].AxisLocal, FVector(-1, 0, 0), 0.001); // default Axis=1 (local +Y) rotated 90 deg yaw -> structure -X
			// Axis = 2 (local Z) -> structure +Z; Axis = 0 (local X) -> structure +Y
			Rig.S.Blocks[Hinge].Joint.Axis = 2;
			BuildGraph(Rig.S, G);
			const bool bZ = G.Groups.Num() == 2 && NearV(G.Groups[1].AxisLocal, FVector(0, 0, 1), 0.001);
			Rig.S.Blocks[Hinge].Joint.Axis = 0;
			BuildGraph(Rig.S, G);
			const bool bX = G.Groups.Num() == 2 && NearV(G.Groups[1].AxisLocal, FVector(0, 1, 0), 0.001);
			Rig.S.Blocks[Hinge].Joint.Axis = 9; // out-of-range raw value falls back to the local Y default
			BuildGraph(Rig.S, G);
			const bool bRawOk = G.Groups.Num() == 2 && NearV(G.Groups[1].AxisLocal, FVector(-1, 0, 0), 0.001);
			Check(bRot && bZ && bX && bRawOk, TEXT("Stage 6.0 joints: hinge axis = selected block-local axis (X/Y/Z) rotated by LocalRot into structure space: 90 deg yaw hinge with default local Y -> structure -X, local Z -> +Z, local X -> +Y; pivot at the hinge block centre"));
		}

		// ============================================================ 9) nested rotor-on-rotor hierarchy
		{
			FRig Rig;
			const int32 Base0 = Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			const int32 Base1 = Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 R1 = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			const int32 Mid = Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			const int32 R2 = Rig.Add(TEXT("jt_rotor_a"), FIntVector(4, 0, 0));
			const int32 Head1 = Rig.Add(TEXT("jt_light"), FIntVector(5, 0, 0));
			const int32 Head2 = Rig.Add(TEXT("jt_light"), FIntVector(6, 0, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bOk = G.Groups.Num() == 3 && G.BlockJoint[R1] == 1 && G.BlockJoint[R2] == 2
				&& G.Groups[1].JointBlock == R1 && G.Groups[1].ParentGroup == 0 && G.Groups[1].MovingBlocks.Num() == 4
				&& G.Groups[2].JointBlock == R2 && G.Groups[2].ParentGroup == 1 && G.Groups[2].MovingBlocks.Num() == 2
				&& G.Groups[1].ChildGroups.Num() == 1 && G.Groups[1].ChildGroups[0] == 2 && G.Groups[2].ChildGroups.Num() == 0
				&& G.Groups[1].OwnBlocks.Num() == 2 && G.Groups[1].OwnBlocks.Contains(Mid) && G.Groups[1].OwnBlocks.Contains(R2)
				&& G.Groups[2].OwnBlocks.Num() == 2 && G.Groups[2].OwnBlocks.Contains(Head1) && G.Groups[2].OwnBlocks.Contains(Head2)
				&& G.BlockGroup[Base0] == 0 && G.BlockGroup[Base1] == 0 && G.BlockGroup[R1] == 0
				&& G.BlockGroup[Mid] == 1 && G.BlockGroup[R2] == 1 && G.BlockGroup[Head1] == 2 && G.BlockGroup[Head2] == 2
				&& G.Groups[2].MovingMassKg < G.Groups[1].MovingMassKg;
			Check(bOk, TEXT("Stage 6.0 joints: nested rotor-on-rotor - second rotor (in the moving side of the first) becomes child group 2 of group 1; block groups are innermost (mid + R2 block -> group 1, outer head -> group 2); OwnBlocks exclude child subtrees"));
		}

		// ============================================================ 10) composed transforms (rotor + hinge + piston)
		{
			// chain: base(0,0,0) base(1,0,0) rotor R1(2,0,0) mid(3,0,0) hinge H(4,0,0) head(5,0,0) head(6,0,0)
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 R1 = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			const int32 H = Rig.Add(TEXT("jt_hinge_a"), FIntVector(4, 0, 0));
			const int32 Head1 = Rig.Add(TEXT("jt_light"), FIntVector(5, 0, 0));
			const int32 Head2 = Rig.Add(TEXT("jt_light"), FIntVector(6, 0, 0));
			Rig.Finish();
			Rig.S.Blocks[R1].JointState.AngleDeg = 90.0f;
			Rig.S.Blocks[H].Joint.Axis = 2; // rotate about structure +Z
			Rig.S.Blocks[H].JointState.AngleDeg = 45.0f;
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bChain = G.Groups.Num() == 3 && G.Groups[2].JointBlock == H && G.Groups[2].ParentGroup == 1
				&& G.BlockGroup[Head1] == 2 && G.BlockGroup[Head2] == 2;
			// The rotor spins about the chain axis (+X); the child hinge rotates about structure +Z. Total = hinge first, then rotor:
			//  (650,50,50) -> hinge RotZ(45) about (450,50,50): (591.42,191.42,50) -> rotor RotX(90) about (250,50,50):
			//  offset (341.42,141.42,0) -> RotX(90) (x,-z,y) = (341.42,0,141.42) -> (591.42, 50, 191.42).
			const FTransform D2 = GetBlockJointTransform(Rig.S, G, Head2);
			const FVector P2 = D2.TransformPosition(FVector(650, 50, 50));
			const FVector Expected(591.4214f, 50.0f, 191.4214f);
			// group 1 alone (rotor RotX(90) about (250,50,50)): off-axis point (350,150,50) -> offset (100,100,0) -> (100,0,100) -> (350,50,150)
			const FTransform D1 = GetBlockJointTransform(Rig.S, G, 3);
			const FVector P1 = D1.TransformPosition(FVector(350, 150, 50));
			const FVector PB = GetBlockJointTransform(Rig.S, G, 0).TransformPosition(FVector(50, 50, 50));
			// nested chain on an off-axis point (450,150,50): hinge RotZ(45) -> (379.29,120.71,50); then rotor RotX(90) -> (379.29,50,120.71)
			const FVector PH = D2.TransformPosition(FVector(450, 150, 50));
			const FVector PHExpected(379.2893f, 50.0f, 120.7107f);
			const bool bT = NearV(P2, Expected, 0.02) && NearV(P1, FVector(350, 50, 150), 0.02) && NearV(PB, FVector(50, 50, 50), 0.001)
				&& NearV(PH, PHExpected, 0.02)
				&& Near(GetGroupDeltaTransform(Rig.S, G, 0).GetLocation().Size(), 0.0f, 1e-4f)
				&& Near(GetGroupDeltaTransform(Rig.S, G, 1).GetRotation().GetAngle(), FMath::DegreesToRadians(90.0), 1e-3f);
			// hinge clamp in transforms: 120 deg state rotates as 90 deg
			Rig.S.Blocks[H].JointState.AngleDeg = 120.0f;
			const FTransform D2c = GetBlockJointTransform(Rig.S, G, Head2);
			Rig.S.Blocks[H].JointState.AngleDeg = 90.0f;
			const FTransform D2n = GetBlockJointTransform(Rig.S, G, Head2);
			const bool bClamp = NearV(D2c.TransformPosition(FVector(650, 50, 50)), D2n.TransformPosition(FVector(650, 50, 50)), 0.01);
			// convenience overload with graph rebuild
			FTransform OutDelta;
			const bool bConv = GetBlockJointTransform(Rig.S, Head2, OutDelta) && NearV(OutDelta.TransformPosition(FVector(650, 50, 50)), D2n.TransformPosition(FVector(650, 50, 50)), 0.01)
				&& !GetBlockJointTransform(Rig.S, 0, OutDelta);
			Check(bChain && bT && bClamp && bConv, TEXT("Stage 6.0 joints: rotor(90 deg about +X) + child hinge(45 deg about Z) compose correctly (hinge first, then parent rotor): head block centre (650,50,50) -> (591.42,50,191.42); off-axis points in group 1 and in the nested chain land on the composed transforms; root block delta is identity; hinge transform clamps to +-90 deg"));
		}

		// ============================================================ 11) piston stroke + transform
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 Piston = Rig.Add(TEXT("jt_piston_a"), FIntVector(2, 0, 0));
			const int32 Head = Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(4, 0, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bGraph = G.Groups.Num() == 2 && G.Groups[1].Kind == EExoJointKind::Piston && G.BlockGroup[Head] == 1
				&& NearV(G.Groups[1].AxisLocal, FVector(1, 0, 0), 0.001) && NearV(G.Groups[1].PivotLocalCm, FVector(300, 50, 50), 0.01);
			Rig.S.Blocks[Piston].Joint.TargetExtensionCm = 80.0f;
			Rig.S.Blocks[Piston].Joint.ExtendSpeedCmS = 40.0f;
			for (int32 s = 0; s < 20; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); } // 1 s -> 40 cm
			const bool bHalf = Near(Rig.S.Blocks[Piston].JointState.ExtensionCm, 40.0f, 0.2f) && Near(Rig.S.Blocks[Piston].JointState.ExtensionSpeedCmS, 40.0f, 0.2f)
				&& Rig.S.Blocks[Piston].JointState.bMoving == 1 && Rig.S.Blocks[Piston].JointState.bHasHead == 1 && Rig.S.Blocks[Piston].JointState.bFlip == 0;
			for (int32 s = 0; s < 60; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); } // settle at 80
			const bool bEnd = Near(Rig.S.Blocks[Piston].JointState.ExtensionCm, 80.0f, 1e-3f) && Near(Rig.S.Blocks[Piston].JointState.ExtensionSpeedCmS, 0.0f, 1e-4f)
				&& Rig.S.Blocks[Piston].JointState.bMoving == 0;
			const FTransform D = GetBlockJointTransform(Rig.S, G, Head);
			const FVector P = D.TransformPosition(FVector(350, 50, 50));
			const bool bT = NearV(P, FVector(430, 50, 50), 0.01) && NearV(GetBlockJointTransform(Rig.S, G, 0).GetLocation(), FVector::ZeroVector, 1e-4f);
			// target clamps to MaxExtensionCm; shrinking works at the same speed
			SetField(EExoJointField::MaxExtensionCm, 100.0f, Rig.S.Blocks[Piston].Joint);
			SetField(EExoJointField::TargetExtensionCm, 300.0f, Rig.S.Blocks[Piston].Joint);
			const bool bClampedTarget = Near(Rig.S.Blocks[Piston].Joint.TargetExtensionCm, 100.0f, 1e-4f);
			for (int32 s = 0; s < 120; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); }
			// 80 -> 100 at 40 cm/s = 0.5 s
			const bool bGrew = Near(Rig.S.Blocks[Piston].JointState.ExtensionCm, 100.0f, 1e-3f) && Rig.S.Blocks[Piston].JointState.bMoving == 0;
			Rig.S.Blocks[Piston].Joint.TargetExtensionCm = 0.0f;
			const float MaxSpeedObserved = [&]() { float Mx = 0.0f; for (int32 s = 0; s < 80; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); Mx = FMath::Max(Mx, FMath::Abs(Rig.S.Blocks[Piston].JointState.ExtensionSpeedCmS)); } return Mx; }();
			const bool bRetract = Near(Rig.S.Blocks[Piston].JointState.ExtensionCm, 0.0f, 1e-3f) && Rig.S.Blocks[Piston].JointState.bMoving == 0 && Near(MaxSpeedObserved, 40.0f, 0.1f);
			Check(bGraph && bHalf && bEnd && bT && bClampedTarget && bGrew && bRetract, TEXT("Stage 6.0 joints: piston extends along +X at ExtendSpeedCmS (40 cm in 1 s at 40 cm/s, stops exactly at 80 cm, speed 0, bMoving 0), head block translates +80 cm, TargetExtension clamps to MaxExtension, retracts at the same speed back to 0"));
		}

		// ============================================================ 12) rotor Spin dynamics (accel-limited)
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 R = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			// defaults: Mode 0 (Spin), Target 60, Accel 180 -> reaches 60 deg/s after 1/3 s; angle(2 s) = 10 + 60*(2-1/3) = 110 deg
			float SpeedAfter1 = 0.0f;
			for (int32 s = 0; s < 40; ++s)
			{
				TickStructure(Rig.S, 0.05f, false, 0.0f, &G);
				if (s == 0) { SpeedAfter1 = Rig.S.Blocks[R].JointState.AngularSpeedDegS; }
			}
			const float V1 = SpeedAfter1; // after 0.05 s: 180*0.05 = 9
			const float Ang2s = Rig.S.Blocks[R].JointState.AngleDeg;
			const float V2s = Rig.S.Blocks[R].JointState.AngularSpeedDegS;
			// explicit Euler: speed ramps 9,18,...,54 (6 ticks), then 60; angle = 0.05*(9+..+54) + 3.0*34 = 111.45 deg
			const bool bSpin = Near(V1, 9.0f, 0.01f) && Near(V2s, 60.0f, 0.01f) && Near(Ang2s, 111.45f, 0.3f) && Rig.S.Blocks[R].JointState.bMoving == 1;
			// reverse target: speed ramps down at AccelDegS2 and settles at -120
			SetField(EExoJointField::TargetSpeedDegS, -120.0f, Rig.S.Blocks[R].Joint);
			float MinSpeed = 1000.0f;
			for (int32 s = 0; s < 60; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); MinSpeed = FMath::Min(MinSpeed, Rig.S.Blocks[R].JointState.AngularSpeedDegS); }
			const bool bRev = Near(Rig.S.Blocks[R].JointState.AngularSpeedDegS, -120.0f, 0.01f) && MinSpeed >= -120.01f;
			// stop (target 0): decays to 0 and stops
			SetField(EExoJointField::TargetSpeedDegS, 0.0f, Rig.S.Blocks[R].Joint);
			for (int32 s = 0; s < 40; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); }
			const float StopV = Rig.S.Blocks[R].JointState.AngularSpeedDegS;
			const uint8 StopMoving = Rig.S.Blocks[R].JointState.bMoving;
			const float StopAng = Rig.S.Blocks[R].JointState.AngleDeg;
			const bool bStop = Near(StopV, 0.0f, 1e-3f) && StopMoving == 0 && FMath::Abs(StopAng) <= 180.0f;
			// angle wraps: spin long enough to wrap at least once and stays in [-180, 180)
			SetField(EExoJointField::TargetSpeedDegS, 360.0f, Rig.S.Blocks[R].Joint);
			float MinA = 1000.0f, MaxA = -1000.0f;
			for (int32 s = 0; s < 60; ++s)
			{
				TickStructure(Rig.S, 0.05f, false, 0.0f, &G);
				MinA = FMath::Min(MinA, Rig.S.Blocks[R].JointState.AngleDeg);
				MaxA = FMath::Max(MaxA, Rig.S.Blocks[R].JointState.AngleDeg);
			}
			const bool bWrap = MinA >= -180.001f && MaxA < 180.0f && MaxA > 150.0f && MinA < -150.0f;
			Check(bSpin && bRev && bStop && bWrap, TEXT("Stage 6.0 joints: rotor Spin mode accelerates at AccelDegS2 (9 deg/s after 0.05 s, 60 deg/s after 2 s, angle 111.45 deg discrete), reverses toward -120 without overshoot, decays to a clean stop at target 0, and wraps the accumulated angle into [-180, 180)"));
		}

		// ============================================================ 13) rotor angle mode + hinge +-90 clamp / speed
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 R = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			// second arm: hinge on another row
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 2, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 2, 0));
			const int32 H = Rig.Add(TEXT("jt_hinge_a"), FIntVector(2, 2, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 2, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			// Rotor Angle mode: target 90, speed 45, accel 180 -> no overshoot, exact arrival in ~2.4 s
			SetField(EExoJointField::Mode, 1.0f, Rig.S.Blocks[R].Joint);
			SetField(EExoJointField::TargetAngleDeg, 90.0f, Rig.S.Blocks[R].Joint);
			SetField(EExoJointField::SpeedDegS, 45.0f, Rig.S.Blocks[R].Joint);
			float MaxRot = -1000.0f, MaxRotSpeed = 0.0f;
			for (int32 s = 0; s < 80; ++s)
			{
				TickStructure(Rig.S, 0.05f, false, 0.0f, &G);
				MaxRot = FMath::Max(MaxRot, Rig.S.Blocks[R].JointState.AngleDeg);
				MaxRotSpeed = FMath::Max(MaxRotSpeed, FMath::Abs(Rig.S.Blocks[R].JointState.AngularSpeedDegS));
			}
			const bool bRotorAngle = Near(Rig.S.Blocks[R].JointState.AngleDeg, 90.0f, 1e-3f) && Rig.S.Blocks[R].JointState.bMoving == 0
				&& MaxRot <= 90.001f && MaxRotSpeed <= 45.01f && MaxRotSpeed > 40.0f;
			// Hinge: target 120 clamps to 90; speed 30 -> 3 s; max observed speed <= 30
			SetField(EExoJointField::TargetAngleDeg, 120.0f, Rig.S.Blocks[H].Joint);
			SetField(EExoJointField::SpeedDegS, 30.0f, Rig.S.Blocks[H].Joint);
			float MaxH = -1000.0f, MaxHingeSpeed = 0.0f;
			for (int32 s = 0; s < 80; ++s)
			{
				TickStructure(Rig.S, 0.05f, false, 0.0f, &G);
				MaxH = FMath::Max(MaxH, Rig.S.Blocks[H].JointState.AngleDeg);
				MaxHingeSpeed = FMath::Max(MaxHingeSpeed, FMath::Abs(Rig.S.Blocks[H].JointState.AngularSpeedDegS));
			}
			const bool bHingePlus = Near(Rig.S.Blocks[H].JointState.AngleDeg, 90.0f, 1e-3f) && MaxH <= 90.001f && MaxHingeSpeed <= 30.01f && MaxHingeSpeed > 25.0f
				&& Rig.S.Blocks[H].JointState.bMoving == 0;
			// Hinge: target -200 clamps to -90 (180 deg at 30 deg/s = 6.25 s = 125 steps)
			Rig.S.Blocks[H].Joint.TargetAngleDeg = -200.0f;
			for (int32 s = 0; s < 150; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); }
			const bool bHingeMinus = Near(Rig.S.Blocks[H].JointState.AngleDeg, -90.0f, 1e-3f) && Rig.S.Blocks[H].JointState.bMoving == 0;
			// Rotor Angle mode to a large multi-turn target (-720) with the same cap
			SetField(EExoJointField::TargetAngleDeg, -720.0f, Rig.S.Blocks[R].Joint);
			for (int32 s = 0; s < 800; ++s) { TickStructure(Rig.S, 0.05f, false, 0.0f, &G); }
			const bool bRotorFar = Near(Rig.S.Blocks[R].JointState.AngleDeg, -720.0f, 1e-3f) && Rig.S.Blocks[R].JointState.bMoving == 0;
			Check(bRotorAngle && bHingePlus && bHingeMinus && bRotorFar, TEXT("Stage 6.0 joints: rotor Angle mode moves to TargetAngle at <= SpeedDegS with acceleration limit, never overshoots and stops exactly (90 deg; multi-turn -720 deg); hinge clamps its target and pose to +-90 deg (Target 120 -> 90, -200 -> -90) with speed limit"));
		}

		// ============================================================ 14) incomplete / removed joint block -> no group
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 R = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0), FQuat::Identity, 50); // frame at 50%: not a joint yet
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bFrame = G.Groups.Num() == 1 && !G.bHasActiveJoint && G.InactiveJoints.Num() == 0 && G.BlockGroup[3] == 0;
			// complete it -> group appears and spins
			Rig.S.Blocks[R].Progress = 100;
			BuildGraph(Rig.S, G);
			const bool bComplete = G.Groups.Num() == 2 && G.bHasActiveJoint && G.BlockGroup[3] == 1;
			TickStructure(Rig.S, 0.05f, false, 0.0f, &G);
			const bool bMoves = Rig.S.Blocks[R].JointState.AngularSpeedDegS > 0.0f && Rig.S.Blocks[R].JointState.bHasHead == 1;
			// remove the rotor from the structure (chain breaks): no joints at all
			Rig.S.Blocks.RemoveAt(R);
			Rig.Finish();
			BuildGraph(Rig.S, G);
			const bool bRemoved = G.Groups.Num() == 1 && !G.bHasActiveJoint && G.BlockGroup.Num() == 3;
			Check(bFrame && bComplete && bMoves && bRemoved, TEXT("Stage 6.0 joints: frame-stage joint (progress 50) has no group and does not move; completing it (100) creates the group and it spins; removing the joint block leaves no groups and all remaining blocks static"));
		}

		// ============================================================ 15) multiple joints on the same base (independent siblings)
		{
			FRig Rig;
			// heavy spine (x=0..1) with a column at y=1..2 so both branches attach to the same base; the two heads at y=0
			// and y=2 must not touch each other (otherwise the +X side of one joint would reach the other branch).
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 1, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 2, 0));
			const int32 R1 = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			const int32 H1 = Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			const int32 R2 = Rig.Add(TEXT("jt_hinge_a"), FIntVector(2, 2, 0));
			const int32 H2 = Rig.Add(TEXT("jt_light"), FIntVector(3, 2, 0));
			Rig.Finish();
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bGraph = G.Groups.Num() == 3 && G.BlockJoint[R1] == 1 && G.BlockJoint[R2] == 2
				&& G.Groups[1].ParentGroup == 0 && G.Groups[2].ParentGroup == 0
				&& G.Groups[1].ChildGroups.Num() == 0 && G.Groups[2].ChildGroups.Num() == 0
				&& G.BlockGroup[H1] == 1 && G.BlockGroup[H2] == 2 && G.BlockGroup[R1] == 0 && G.BlockGroup[R2] == 0;
			// independence: drive only the rotor (angle 30), hinge stays 0
			Rig.S.Blocks[R1].JointState.AngleDeg = 30.0f;
			Rig.S.Blocks[R2].JointState.AngleDeg = 0.0f;
			FTransform D1, D2;
			GetBlockJointTransform(Rig.S, H1, D1);
			GetBlockJointTransform(Rig.S, H2, D2);
			// rotor R1 spins about +X through its pivot (250,50,50). An off-axis point of its head side, e.g. (350,150,50)
			// (offset (100,100,0) from the pivot), rotates 30 deg about +X: (y,z) -> (100 cos30, 100 sin30) -> (350, 136.60, 100).
			// Rotating R1 must not move the sibling branch (hinge R2 at 0 deg -> identity delta on H2's probe).
			const float Cos30 = FMath::Cos(FMath::DegreesToRadians(30.0f));
			const float Sin30 = FMath::Sin(FMath::DegreesToRadians(30.0f));
			const bool bIndep = NearV(D1.TransformPosition(FVector(350, 150, 50)), FVector(350, 50 + 100 * Cos30, 50 + 100 * Sin30), 0.02)
				&& NearV(D2.TransformPosition(FVector(350, 150, 50)), FVector(350, 150, 50), 0.001);
			Check(bGraph && bIndep, TEXT("Stage 6.0 joints: two joints on the same base are independent sibling groups (both parent = root, no child groups); rotating one leaves the other's blocks untouched"));
		}

		// ============================================================ 16) SteerActuator (hinge only) + steering override + manual fallback
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 H = Rig.Add(TEXT("jt_hinge_a"), FIntVector(2, 0, 0));
			const int32 WheelA = Rig.Add(TEXT("wheel_1x1"), FIntVector(3, 0, 0));
			const int32 WheelB = Rig.Add(TEXT("wheel_1x1"), FIntVector(3, 1, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(4, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(4, 1, 0));
			Rig.Finish();
			FExoJointSettings& Set = Rig.S.Blocks[H].Joint;
			Set.Axis = 2; // structure +Z: yaw hinge
			Set.SteerActuator = 1;
			Set.SteerMaxDeg = 30.0f;
			Set.SpeedDegS = 180.0f;
			Set.TargetAngleDeg = 15.0f; // manual target (used only when no driver steers)
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bGraph = G.Groups.Num() == 2 && G.Groups[1].MovingBlocks.Num() == 4 && NearV(G.Groups[1].AxisLocal, FVector(0, 0, 1), 0.001);
			// driver steers left (+1): target = -30 deg about +Z (left in UE), settles within ~0.6 s
			for (int32 s = 0; s < 30; ++s) { TickStructure(Rig.S, 0.05f, true, 1.0f, &G); }
			const float LeftAngle = Rig.S.Blocks[H].JointState.AngleDeg;
			// steer assist: wheels in the moving group get +30 deg (left) steer offset; non-vehicle blocks none
			TMap<int32, float> Offsets;
			ComputeSteerAssist(Rig.S, G, Offsets);
			const bool bAssistLeft = Near(Offsets.FindRef(WheelA), 30.0f, 0.01f) && Near(Offsets.FindRef(WheelB), 30.0f, 0.01f) && Offsets.Num() == 2
				&& !Offsets.Contains(H) && !Offsets.Contains(5) && !Offsets.Contains(6);
			// steer right (-1) -> +30 deg -> assist -30
			for (int32 s = 0; s < 40; ++s) { TickStructure(Rig.S, 0.05f, true, -1.0f, &G); }
			const float RightAngle = Rig.S.Blocks[H].JointState.AngleDeg;
			ComputeSteerAssist(Rig.S, G, Offsets);
			const bool bAssistRight = Near(RightAngle, 30.0f, 0.05f) && Near(Offsets.FindRef(WheelA), -30.0f, 0.05f);
			// half steer -> 15 deg
			for (int32 s = 0; s < 40; ++s) { TickStructure(Rig.S, 0.05f, true, 0.5f, &G); }
			const bool bHalf = Near(Rig.S.Blocks[H].JointState.AngleDeg, -15.0f, 0.05f);
			// no driver -> manual TargetAngleDeg = 15 deg (positive about +Z), assist -15
			for (int32 s = 0; s < 40; ++s) { TickStructure(Rig.S, 0.05f, false, 1.0f, &G); }
			ComputeSteerAssist(Rig.S, G, Offsets);
			const bool bManual = Near(Rig.S.Blocks[H].JointState.AngleDeg, 15.0f, 0.05f) && Near(Offsets.FindRef(WheelA), -15.0f, 0.05f);
			// SteerActuator = 0: steering input ignored (manual target regardless of driver)
			Set.SteerActuator = 0;
			for (int32 s = 0; s < 40; ++s) { TickStructure(Rig.S, 0.05f, true, -1.0f, &G); }
			ComputeSteerAssist(Rig.S, G, Offsets);
			const bool bOff = Near(Rig.S.Blocks[H].JointState.AngleDeg, 15.0f, 0.05f) && Offsets.Num() == 0;
			// axis pointing down (-Z): hinge block flipped upside down (LocalRot 180 deg about X -> local X stays +X, local Z -> -Z;
			// generic blocks rotate about the cell min corner, so Cell (2,1,1) puts the footprint on lattice cell (2,0,0)).
			// The steering sign flips: a positive angle about -Z swings the head left.
			FRig Down;
			Down.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Down.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 HD = Down.Add(TEXT("jt_hinge_a"), FIntVector(2, 1, 1), FQuat(FVector(1, 0, 0), PI));
			Down.Add(TEXT("wheel_1x1"), FIntVector(3, 0, 0));
			Down.Add(TEXT("jt_light"), FIntVector(4, 0, 0));
			Down.Finish();
			Down.S.Blocks[HD].Joint.Axis = 2;
			Down.S.Blocks[HD].Joint.SteerActuator = 1;
			Down.S.Blocks[HD].Joint.SteerMaxDeg = 30.0f;
			Down.S.Blocks[HD].Joint.SpeedDegS = 180.0f;
			FExoJointGraph GD;
			BuildGraph(Down.S, GD);
			for (int32 s = 0; s < 40; ++s) { TickStructure(Down.S, 0.05f, true, 1.0f, &GD); }
			ComputeSteerAssist(Down.S, GD, Offsets);
			const bool bDown = GD.Groups.Num() == 2 && NearV(GD.Groups[1].AxisLocal, FVector(0, 0, -1), 0.001)
				&& Near(Down.S.Blocks[HD].JointState.AngleDeg, 30.0f, 0.05f) && Near(Offsets.FindRef(3), 30.0f, 0.05f);
			Check(bGraph && Near(LeftAngle, -30.0f, 0.05f) && bAssistLeft && bAssistRight && bHalf && bManual && bOff && bDown,
				TEXT("Stage 6.0 joints: SteerActuator hinge follows steering: Steer +1 (left) -> -30 deg about a +Z axis, -1 -> +30, 0.5 -> -15; wheels in the moving group get steer offset -Angle*Axis.Z (+30 left, -30 right); without a driver the manual TargetAngleDeg (15) applies; SteerActuator=0 ignores steering; a -Z axis flips the sign"));
		}

		// ============================================================ 17) persistence: joint JSON round-trip + old saves + defaults
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			const int32 R = Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Rig.Finish();
			// use real registry defs for the export/import round-trip (unknown def ids are skipped on import)
			const FExoBlockDef* Wood = ExoBlocks::Find(FName(TEXT("wood_block")));
			if (Wood)
			{
				FRig Real;
				Real.Add(Wood->Id, FIntVector(0, 0, 0));
				Real.Add(Wood->Id, FIntVector(1, 0, 0));
				const int32 A = Real.Add(Wood->Id, FIntVector(2, 0, 0));
				const int32 B = Real.Add(Wood->Id, FIntVector(3, 0, 0));
				Real.Finish();
				FExoJointSettings S1;
				ApplyDefaultSettings(EExoJointKind::Rotor, S1);
				S1.Mode = 1; S1.TargetSpeedDegS = -125.0f; S1.AccelDegS2 = 300.0f; S1.TargetAngleDeg = 185.5f; S1.SpeedDegS = 33.0f;
				Real.S.Blocks[A].Joint = S1;
				Real.S.Blocks[A].JointState.AngleDeg = 42.25f;
				Real.S.Blocks[A].JointState.AngularSpeedDegS = 12.5f;
				Real.S.Blocks[A].JointState.bHasHead = 1;
				FExoJointSettings S2;
				ApplyDefaultSettings(EExoJointKind::Piston, S2);
				S2.MaxExtensionCm = 345.0f; S2.TargetExtensionCm = 210.0f; S2.ExtendSpeedCmS = 55.0f;
				Real.S.Blocks[B].Joint = S2;
				Real.S.Blocks[B].JointState.ExtensionCm = 77.75f;
				Real.S.Blocks[B].JointState.ExtensionSpeedCmS = -12.0f;
				Real.S.Blocks[B].JointState.bMoving = 1;
				const FString Json = ExoConPersist::ExportStructureJson(Real.S);
				FExoStructure Loaded;
				const bool bImported = ExoConPersist::ImportStructureJson(Json, Loaded);
				const bool bSame = bImported && Loaded.Blocks.Num() == 4
					&& Near(Loaded.Blocks[A].Joint.TargetSpeedDegS, -125.0f, 1e-3f) && Loaded.Blocks[A].Joint.Mode == 1
					&& Near(Loaded.Blocks[A].Joint.AccelDegS2, 300.0f, 1e-3f) && Near(Loaded.Blocks[A].Joint.TargetAngleDeg, 185.5f, 1e-3f)
					&& Near(Loaded.Blocks[A].Joint.SpeedDegS, 33.0f, 1e-3f)
					&& Near(Loaded.Blocks[A].JointState.AngleDeg, 42.25f, 1e-3f) && Near(Loaded.Blocks[A].JointState.AngularSpeedDegS, 12.5f, 1e-3f)
					&& Near(Loaded.Blocks[B].Joint.MaxExtensionCm, 345.0f, 1e-3f) && Near(Loaded.Blocks[B].Joint.TargetExtensionCm, 210.0f, 1e-3f)
					&& Near(Loaded.Blocks[B].Joint.ExtendSpeedCmS, 55.0f, 1e-3f) && Near(Loaded.Blocks[B].JointState.ExtensionCm, 77.75f, 1e-3f)
					&& Near(Loaded.Blocks[B].JointState.ExtensionSpeedCmS, -12.0f, 1e-3f) && Loaded.Blocks[B].JointState.bMoving == 1;
				// deterministic re-serialization
				const FString Json2 = ExoConPersist::ExportStructureJson(Loaded);
				const bool bDet = Json == Json2;
				// default joint data is not written (normal blocks keep byte-identical JSON: no "joint" key)
				FRig Plain;
				Plain.Add(Wood->Id, FIntVector(0, 0, 0));
				Plain.Finish();
				const FString PlainJson = ExoConPersist::ExportStructureJson(Plain.S);
				const bool bPlain = !PlainJson.Contains(TEXT("\"joint\""));
				// old save (no joint fields): loads with defaults
				FExoStructure Old;
				const bool bOld = ExoConPersist::ImportStructureJson(PlainJson, Old) && Old.Blocks.Num() == 1
					&& Near(Old.Blocks[0].Joint.TargetSpeedDegS, 60.0f, 1e-4f) && Near(Old.Blocks[0].Joint.SpeedDegS, 45.0f, 1e-4f)
					&& Near(Old.Blocks[0].Joint.MaxExtensionCm, 200.0f, 1e-4f) && Old.Blocks[0].Joint.Axis == 1 && Old.Blocks[0].JointState.AngleDeg == 0.0f;
				// out-of-range values in JSON are clamped on import
				FString Corrupt = PlainJson;
				Corrupt.ReplaceInline(TEXT("\"progress\":100"), TEXT("\"progress\":100,\"joint\":{\"mode\":9,\"targetSpeed\":9999,\"axis\":-4,\"maxExtension\":99999,\"targetExtension\":99999,\"steerActuator\":7},\"jointCur\":{\"angle\":99999,\"extension\":99999}"));
				FExoStructure Bad;
				const bool bCorrupt = ExoConPersist::ImportStructureJson(Corrupt, Bad) && Bad.Blocks.Num() == 1
					&& Bad.Blocks[0].Joint.Mode == 1 && Near(Bad.Blocks[0].Joint.TargetSpeedDegS, 360.0f, 1e-3f)
					&& Near(Bad.Blocks[0].Joint.MaxExtensionCm, 600.0f, 1e-3f) && Near(Bad.Blocks[0].Joint.TargetExtensionCm, 600.0f, 1e-3f)
					&& Bad.Blocks[0].Joint.SteerActuator == 1 && FMath::IsFinite(Bad.Blocks[0].JointState.AngleDeg) && FMath::IsFinite(Bad.Blocks[0].JointState.ExtensionCm)
					&& Bad.Blocks[0].JointState.ExtensionCm <= 600.0f + 1e-3f;
				Check(bSame && bDet && bPlain && bOld && bCorrupt, TEXT("Stage 6.0 joints: persistence - joint settings + current pose round-trip through ExportStructureJson/ImportStructureJson deterministically; plain blocks emit no joint keys; old JSON without joint fields loads with defaults; corrupt out-of-range values are clamped on import"));
			}
			else
			{
				Check(false, TEXT("Stage 6.0 joints: persistence test skipped - wood_block missing from the registry"));
			}
			(void)R;
		}

		// ============================================================ 18) vehicle hinge steering (headless StepVehiclePhysics)
		{
			const FExoBlockDef* Wheel1 = ExoBlocks::Find(FName(TEXT("wheel_1x1")));
			const FExoBlockDef* Seat = ExoBlocks::Find(FName(TEXT("pilot_seat")));
			const FExoBlockDef* Wood = ExoBlocks::Find(FName(TEXT("wood_block")));
			const FExoBlockDef* Iron = ExoBlocks::Find(FName(TEXT("iron_sheathing")));
			if (Wheel1 && Seat && Wood && Iron)
			{
				FRig Rig;
				// base part: 4 x 3 wood floor (x=0..3), seat + iron ballast on top, rear axle wheels at x=0
				for (int32 x = 0; x < 4; ++x) { for (int32 y = 0; y < 3; ++y) { Rig.Add(Wood->Id, FIntVector(x, y, 1)); } }
				Rig.Add(Seat->Id, FIntVector(1, 1, 2));
				Rig.Add(Iron->Id, FIntVector(0, 1, 2));
				Rig.Add(Iron->Id, FIntVector(2, 1, 2));
				Rig.Add(Wheel1->Id, FIntVector(0, -1, 1));
				Rig.Add(Wheel1->Id, FIntVector(0, 3, 1));
				// steering hinge (axis Z, steering actuator), +X head side = front section
				const int32 Hinge = Rig.Add(TEXT("jt_hinge_a"), FIntVector(4, 1, 1));
				// head part: 2 x 3 wood floor (x=5..6) + front axle wheels at x=5
				for (int32 x = 5; x < 7; ++x) { for (int32 y = 0; y < 3; ++y) { Rig.Add(Wood->Id, FIntVector(x, y, 1)); } }
				const int32 FW1 = Rig.Add(Wheel1->Id, FIntVector(5, -1, 1));
				const int32 FW2 = Rig.Add(Wheel1->Id, FIntVector(5, 3, 1));
				Rig.Finish();
				FExoStructure& S = Rig.S;
				FExoJointSettings& HJ = S.Blocks[Hinge].Joint;
				HJ.Axis = 2;
				HJ.SteerActuator = 1;
				HJ.SteerMaxDeg = 30.0f;
				HJ.SpeedDegS = 120.0f;
				FExoJointGraph G;
				BuildGraph(S, G);
				const bool bGraph = G.Groups.Num() == 2 && !G.Groups[1].bFlip && G.Groups[1].MovingBlocks.Num() == 8
					&& G.BlockGroup[FW1] == 1 && G.BlockGroup[FW2] == 1 && G.BlockGroup[Hinge] == 0;

				ExoVeh::RefreshVehicleBasics(S, INDEX_NONE);
				TArray<int32> Units;
				ExoVeh::CollectVehicleUnitBlocks(S, Units);
				for (const int32 u : Units)
				{
					S.Blocks[u].Vehicle.DrivePowerKW = 8.0f;
					S.Blocks[u].Vehicle.MaxSpeedKmh = 45.0f;
					S.Blocks[u].Vehicle.SteerMode = 2; // fixed wheels: steering must come from the hinge
					S.Blocks[u].InPowerW = 8000.0f;
				}
				auto FlatTerrain = [](float, float, float& OutH) { OutH = 0.0f; return true; };
				auto NoWater = [](float, float, float&) { return false; };
				const float FixedDt = 1.0f / 60.0f;
				// settle 1 s without input
				for (int32 s = 0; s < 60; ++s)
				{
					ExoJoints::TickStructure(S, FixedDt, false, 0.0f, &G);
					ExoVeh::StepVehiclePhysics(S, FixedDt, FlatTerrain, INDEX_NONE, NoWater);
				}
				const float Yaw0 = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(S.Rotation.RotateVector(FVector(1, 0, 0)).Y), static_cast<float>(S.Rotation.RotateVector(FVector(1, 0, 0)).X)));
				// drive forward + steer full left for 2 s
				S.Vehicle.Throttle = 1.0f;
				S.Vehicle.Steer = 1.0f;
				S.Vehicle.Brake = 0.0f;
				for (int32 s = 0; s < 120; ++s)
				{
					ExoJoints::TickStructure(S, FixedDt, true, S.Vehicle.Steer, &G);
					ExoVeh::StepVehiclePhysics(S, FixedDt, FlatTerrain, INDEX_NONE, NoWater);
					for (const int32 u : Units) { S.Blocks[u].InPowerW = 8000.0f; }
				}
				const FVector Fwd = S.Rotation.RotateVector(FVector(1, 0, 0));
				const float Yaw1 = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(Fwd.Y), static_cast<float>(Fwd.X)));
				const float YawDelta = Yaw1 - Yaw0;
				// normalize to (-180, 180]
				const float TurnDeg = FMath::UnwindDegrees(YawDelta);
				const float HingeAngle = S.Blocks[Hinge].JointState.AngleDeg;
				const float FrontSteer = S.Blocks[FW1].VehicleState.SteerDeg;
				const bool bTurnedLeft = TurnDeg <= -15.0f; // steer +1 = left = negative yaw (forward X -> -Y)
				const bool bHinge = HingeAngle < -10.0f && FrontSteer > 10.0f;
				// steer right for 4 s more: reversal
				S.Vehicle.Steer = -1.0f;
				for (int32 s = 0; s < 240; ++s)
				{
					ExoJoints::TickStructure(S, FixedDt, true, S.Vehicle.Steer, &G);
					ExoVeh::StepVehiclePhysics(S, FixedDt, FlatTerrain, INDEX_NONE, NoWater);
					for (const int32 u : Units) { S.Blocks[u].InPowerW = 8000.0f; }
				}
				const float HingeAngleR = S.Blocks[Hinge].JointState.AngleDeg;
				const float FrontSteerR = S.Blocks[FW1].VehicleState.SteerDeg;
				const bool bRight = HingeAngleR > 10.0f && FrontSteerR < -10.0f;
				UE_LOG(LogExoWorld, Display, TEXT("ExoJoints steertest: units=%d turn=%.1f deg hinge=%.1f steer=%.1f | right: hinge=%.1f steer=%.1f graph=%d"), Units.Num(), TurnDeg, HingeAngle, FrontSteer, HingeAngleR, FrontSteerR, bGraph ? 1 : 0);
				Check(bGraph && bTurnedLeft && bHinge && bRight, TEXT("Stage 6.0 joints: vehicle steering hinge (headless StepVehiclePhysics, fixed-steer wheels) - steering hinge on the rover front section + Steer=+1 (left) and throttle: hinge turns the front section, front wheels get >10 deg effective steer and the rover yaws left by >= 15 deg within 2 s; steering right reverses hinge and wheel steer"));
			}
			else
			{
				Check(false, TEXT("Stage 6.0 joints: vehicle hinge steering test requires registry defs wheel_1x1, pilot_seat, wood_block, iron_sheathing"));
			}
		}

		// ============================================================ 19) graph API details (IsBlockInGroupSubtree, signature, test defs cleanup)
		{
			FRig Rig;
			Rig.Add(TEXT("jt_heavy"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_heavy"), FIntVector(1, 0, 0));
			Rig.Add(TEXT("jt_rotor_a"), FIntVector(2, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Rig.Finish();
			const uint32 Sig0 = JointTopologySignature(Rig.S);
			const uint32 SigSame = JointTopologySignature(Rig.S);
			Rig.S.Blocks[2].Joint.Axis = 2;
			const uint32 SigAxis = JointTopologySignature(Rig.S);
			Rig.S.Version = 5;
			const uint32 SigVer = JointTopologySignature(Rig.S);
			FExoJointGraph G;
			BuildGraph(Rig.S, G);
			const bool bOk = Sig0 == SigSame && Sig0 != SigAxis && SigAxis != SigVer
				&& G.IsBlockInGroupSubtree(3, 1) && !G.IsBlockInGroupSubtree(0, 1) && !G.IsBlockInGroupSubtree(3, 0)
				&& !G.IsBlockInGroupSubtree(3, 99) && !G.IsBlockInGroupSubtree(3, -1)
				&& StructureHasCompleteJoint(Rig.S);
			Rig.S.Blocks[2].Progress = 40;
			const bool bIncomplete = !StructureHasCompleteJoint(Rig.S);
			Check(bOk && bIncomplete, TEXT("Stage 6.0 joints: JointTopologySignature is stable, changes with joint Axis and structure Version; IsBlockInGroupSubtree bounds-safe; StructureHasCompleteJoint ignores incomplete joints"));
		}

		// ============================================================ 20) actor-application consistency (live QA fix)
		// The actor renders each moving group in a nested USceneComponent (child relative = ComputeGroupLocalTransform,
		// scene graph: ChildWorld = Local * ParentWorld in UE's "A * B = A first, then B") and blocks keep their rest
		// instance transforms inside the group. Verify that this scene-graph composition equals the composed delta API and
		// that hinge / rotor groups really change position AND orientation of the blocks in the moving group.
		{
			// a) hinge rig (ExoJointBuildTest hinge: 3 iron base + hinge + 3 wood arm), hinge Axis Z, angle 45 deg
			FRig Rig;
			for (int32 x = -3; x <= -1; ++x) { Rig.Add(TEXT("jt_heavy"), FIntVector(x, 0, 0)); }
			const int32 Hinge = Rig.Add(TEXT("jt_hinge_a"), FIntVector(0, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(1, 0, 0));
			const int32 BeamMid = Rig.Add(TEXT("jt_light"), FIntVector(2, 0, 0));
			Rig.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Rig.Finish();
			Rig.S.Blocks[Hinge].Joint.Axis = 2;
			Rig.S.Blocks[Hinge].JointState.AngleDeg = 45.0f;
			FExoJointGraph GH;
			BuildGraph(Rig.S, GH);
			const FTransform RestBeam = FTransform(FQuat::Identity, FVector(200.0, 0.0, 0.0)); // beam block min corner at cell (2,0,0)
			const FTransform DeltaBeam = GetBlockJointTransform(Rig.S, GH, BeamMid);
			const FTransform WorldBeam = RestBeam * DeltaBeam; // rest pose first, then the group delta (UE A * B)
			// pivot = hinge block centre (50,50,50); beam min corner (200,0,0) offset (150,-50,-50) rotated 45 deg about +Z ->
			// (141.42, 70.71, -50) -> (191.42, 120.71, 0); the block's +X axis turns to (0.7071, 0.7071, 0)
			const FVector BeamPos = WorldBeam.GetLocation();
			const FVector BeamFwd = WorldBeam.TransformVectorNoScale(FVector(1.0, 0.0, 0.0));
			const FVector BeamUp = WorldBeam.TransformVectorNoScale(FVector(0.0, 0.0, 1.0));
			const float Cos45 = FMath::Cos(FMath::DegreesToRadians(45.0f));
			const bool bHingeRig = GH.Groups.Num() == 2 && GH.BlockGroup[BeamMid] == 1
				&& NearV(BeamPos, FVector(50.0 + 200.0 * Cos45, 50.0 + 100.0 * Cos45, 0.0), 0.05)
				&& NearV(BeamFwd, FVector(Cos45, Cos45, 0.0), 1.0e-3f) && NearV(BeamUp, FVector(0.0, 0.0, 1.0), 1.0e-3f)
				&& NearV(DeltaBeam.TransformVectorNoScale(FVector(1.0, 0.0, 0.0)), FVector(Cos45, Cos45, 0.0), 1.0e-3f)
				&& NearV(GetBlockJointTransform(Rig.S, GH, 0).GetLocation(), FVector::ZeroVector, 1.0e-4f)
				&& NearV(GetBlockJointTransform(Rig.S, GH, Hinge).GetRotation().GetForwardVector(), FVector(1.0, 0.0, 0.0), 1.0e-4f);
			// angle 0 keeps the beam at rest (the live QA bug: pose never left the spawn state)
			Rig.S.Blocks[Hinge].JointState.AngleDeg = 0.0f;
			const FTransform Rest0 = RestBeam * GetBlockJointTransform(Rig.S, GH, BeamMid);
			const bool bRest = NearV(Rest0.GetLocation(), FVector(200.0, 0.0, 0.0), 1.0e-3f) && NearV(Rest0.TransformVectorNoScale(FVector(1.0, 0.0, 0.0)), FVector(1.0, 0.0, 0.0), 1.0e-4f);

			// b) nested scene-graph composition vs composed delta API: rotor (+90 about +X) -> mid -> hinge (+45 about +Z) -> beam
			FRig Nest;
			Nest.Add(TEXT("jt_heavy"), FIntVector(-2, 0, 0));
			Nest.Add(TEXT("jt_heavy"), FIntVector(-1, 0, 0));
			const int32 R1 = Nest.Add(TEXT("jt_rotor_a"), FIntVector(0, 0, 0));
			Nest.Add(TEXT("jt_light"), FIntVector(1, 0, 0));
			const int32 H2 = Nest.Add(TEXT("jt_hinge_a"), FIntVector(2, 0, 0));
			const int32 HeadA = Nest.Add(TEXT("jt_light"), FIntVector(3, 0, 0));
			Nest.Add(TEXT("jt_light"), FIntVector(4, 0, 0));
			Nest.Finish();
			Nest.S.Blocks[R1].JointState.AngleDeg = 90.0f;
			Nest.S.Blocks[H2].Joint.Axis = 2;
			Nest.S.Blocks[H2].JointState.AngleDeg = 45.0f;
			FExoJointGraph GN;
			BuildGraph(Nest.S, GN);
			// scene-graph style: World(g) = Local(g) * World(parent), parent-before-child order
			TArray<FTransform> SceneWorld;
			SceneWorld.SetNum(GN.Groups.Num());
			SceneWorld[0] = FTransform::Identity;
			bool bSceneOk = GN.Groups.Num() == 3 && GN.Groups[1].ParentGroup == 0 && GN.Groups[2].ParentGroup == 1;
			for (int32 g = 1; g < GN.Groups.Num() && bSceneOk; ++g)
			{
				const ExoJoints::FExoJointGroup& Grp = GN.Groups[g];
				// exactly what AExoStructureActor::ComputeJointGroupLocal does: kind + pivot + axis + synced pose
				const float Pos = (Grp.Kind == ExoJoints::EExoJointKind::Piston) ? Nest.S.Blocks[Grp.JointBlock].JointState.ExtensionCm : Nest.S.Blocks[Grp.JointBlock].JointState.AngleDeg;
				const FTransform Local = ComputeGroupLocalTransform(Grp.Kind, Grp.PivotLocalCm, Grp.AxisLocal, Pos);
				SceneWorld[g] = Local * SceneWorld[Grp.ParentGroup];
				const FTransform ApiDelta = GetGroupDeltaTransform(Nest.S, GN, g);
				const FVector Probes[3] = { FVector(123.0, 45.0, 67.0), FVector(350.0, 50.0, 50.0), FVector(-80.0, 200.0, 20.0) };
				for (const FVector& Probe : Probes)
				{
					bSceneOk &= NearV(SceneWorld[g].TransformPosition(Probe), ApiDelta.TransformPosition(Probe), 0.01);
				}
				bSceneOk &= NearV(SceneWorld[g].TransformVectorNoScale(FVector(0.3, 0.5, 0.8)), ApiDelta.TransformVectorNoScale(FVector(0.3, 0.5, 0.8)), 1.0e-4f);
			}
			// rotor (+90 about +X through (50,50,50)) + hinge (+45 about +Z through (250,50,50)) on the outer head block (3,0,0):
			// head block min corner (300,0,0) -> hinge RotZ45 about (250,50,50): offset (50,-50,0) -> (70.71,0,0) -> (320.71,50,0)
			// -> rotor RotX90 about (50,50,50): offset (270.71,0,-50) -> (270.71, 50, 0) -> (320.71, 100, 50)
			// orientation: the block's local +X basis = RotZ45(+X) = (0.7071,0.7071,0) then RotX90 -> (0.7071, 0, 0.7071)
			const FTransform RestHead = FTransform(FQuat::Identity, FVector(300.0, 0.0, 0.0));
			const FTransform WorldHead = RestHead * GetBlockJointTransform(Nest.S, GN, HeadA);
			const bool bNested = bSceneOk
				&& NearV(WorldHead.GetLocation(), FVector(320.71f, 100.0f, 50.0f), 0.05)
				&& NearV(WorldHead.TransformVectorNoScale(FVector(1.0, 0.0, 0.0)), FVector(Cos45, 0.0f, Cos45), 1.0e-3f)
				&& NearV(SceneWorld[2].TransformPosition(FVector(300.0, 0.0, 0.0)), FVector(320.71f, 100.0f, 50.0f), 0.05)
				&& NearV(GetBlockJointTransform(Nest.S, GN, HeadA).TransformVectorNoScale(FVector(1.0, 0.0, 0.0)), FVector(Cos45, 0.0f, Cos45), 1.0e-3f);

			// c) rotor alone: block orientation (its +Y side) rotates 90 deg about +X -> +Z; piston + child hinge still matches the API
			Nest.S.Blocks[H2].JointState.AngleDeg = 0.0f;
			const FTransform DeltaRotor = GetBlockJointTransform(Nest.S, GN, HeadA);
			const bool bRotorRot = NearV(DeltaRotor.TransformVectorNoScale(FVector(0.0, 1.0, 0.0)), FVector(0.0, 0.0, 1.0), 1.0e-3f)
				&& NearV(DeltaRotor.TransformVectorNoScale(FVector(0.0, 0.0, 1.0)), FVector(0.0, -1.0, 0.0), 1.0e-3f);
			FRig PRig;
			PRig.Add(TEXT("jt_heavy"), FIntVector(-2, 0, 0));
			PRig.Add(TEXT("jt_heavy"), FIntVector(-1, 0, 0));
			const int32 Piston = PRig.Add(TEXT("jt_piston_a"), FIntVector(0, 0, 0));
			const int32 PHinge = PRig.Add(TEXT("jt_hinge_a"), FIntVector(1, 0, 0));
			const int32 PHead = PRig.Add(TEXT("jt_light"), FIntVector(2, 0, 0));
			PRig.Finish();
			PRig.S.Blocks[Piston].JointState.ExtensionCm = 60.0f;
			PRig.S.Blocks[PHinge].Joint.Axis = 2;
			PRig.S.Blocks[PHinge].JointState.AngleDeg = 90.0f;
			FExoJointGraph GP;
			BuildGraph(PRig.S, GP);
			const bool bPistonChain = GP.Groups.Num() == 3 && GP.Groups[2].ParentGroup == 1;
			FTransform PScene = FTransform::Identity;
			bool bPistonOk = bPistonChain;
			for (int32 g = 1; g < GP.Groups.Num() && bPistonOk; ++g)
			{
				const ExoJoints::FExoJointGroup& Grp = GP.Groups[g];
				const float Pos = (Grp.Kind == ExoJoints::EExoJointKind::Piston) ? PRig.S.Blocks[Grp.JointBlock].JointState.ExtensionCm : PRig.S.Blocks[Grp.JointBlock].JointState.AngleDeg;
				const FTransform Local = ComputeGroupLocalTransform(Grp.Kind, Grp.PivotLocalCm, Grp.AxisLocal, Pos);
				// parent chain: group 1 is piston (parent 0), group 2 is hinge (parent 1)
				const FTransform ParentWorld = (Grp.ParentGroup > 0 && g > 1) ? PScene : FTransform::Identity;
				PScene = Local * ParentWorld;
				const FTransform Api = GetGroupDeltaTransform(PRig.S, GP, g);
				bPistonOk &= NearV(PScene.TransformPosition(FVector(260.0, 50.0, 50.0)), Api.TransformPosition(FVector(260.0, 50.0, 50.0)), 0.01)
					&& NearV(PScene.TransformVectorNoScale(FVector(1.0, 0.0, 0.0)), Api.TransformVectorNoScale(FVector(1.0, 0.0, 0.0)), 1.0e-4f);
			}
			// the child hinge pivot (cell (1,0,0) centre = 150,50,50) rides the piston (+60 along +X); the head block centre
			// (cell (2,0,0) centre = 250,50,50) rotates 90 deg about the pivot: offset (100,0) -> (0,100) -> (150,150,50) -> +60
			// -> (210, 150, 50)
			const bool bPistonPos = bPistonOk && NearV(GetBlockJointTransform(PRig.S, GP, PHead).TransformPosition(FVector(250.0, 50.0, 50.0)), FVector(210.0, 150.0, 50.0), 0.05);
			Check(bHingeRig && bRest && bNested && bRotorRot && bPistonPos, TEXT("Stage 6.0 joints: actor group application consistency - hinge 45 deg rotates the beam about the hinge block centre (position + orientation basis, 0 deg = rest), scene-graph composition Local(g)*World(parent) equals GetGroupDeltaTransform for nested rotor(+90)/hinge(+45) and piston(+60)/hinge(+90) chains, rotor 90 deg turns the block +Y basis to +Z"));
		}

		ClearTestDefs();
		return OutFail.Num() == 0;
	}
}
