// ExoWorld Stage 5 — construction persistence (Agent MP).
// Save file: Saved/WorldSaves/<slot>/structures.exost (UTF-8 JSON, atomic tmp + move).
// JSON layout (version 1):
//   { version:1, nextId:N, structures:[ { id, owner, access, origin{x,y,z}, rotation{x,y,z,w}, gridKind,
//       blocks:[ { index, def, cell{x,y,z}, localRot{x,y,z,w}, progress, enabled, batteryMode, chargeWh,
//                  machineState, currentRecipe, progressSeconds, progressTotal, requestedPowerW?,
//                  inputItems:[{id,count}...], outputItems:[{id,count}...], queue:[{id,count}...], filter,
//                  (runtime power snapshot: requestPower, powered, outPowerW, inPowerW, chargeW, dischargeW, powerComponent) } ],
//       (runtime power snapshot: power{gen,use,charge,discharge,stored,capacity,balance}, version) } ] }
// Unknown block def ids are skipped on import; inventories are resized to the block definition slot counts.
#include "Construction/ExoConstructionPersistence.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoBlockRegistry.h"
#include "Core/ExoLog.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include <type_traits>
#include <utility>

namespace
{
	constexpr int32 GConFormatVersion = 1;

	/** Detection idiom: FExoBlockInstance::RequestedPowerW is optional (only persisted when the field exists). */
	template <typename T, typename = void>
	struct THasRequestedPowerW : std::false_type {};

	template <typename T>
	struct THasRequestedPowerW<T, std::void_t<decltype(std::declval<T&>().RequestedPowerW)>> : std::true_type {};

	/** Keeps only [A-Za-z0-9_-], max 64 chars (mirrors the save-slot folder sanitizer used by inventory persistence). */
	FString SanitizeSlotFolder(const FString& InSlot)
	{
		FString Out;
		Out.Reserve(FMath::Min(InSlot.Len(), 64));
		for (const TCHAR C : InSlot)
		{
			const bool bAlpha = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z'));
			const bool bDigit = C >= TEXT('0') && C <= TEXT('9');
			if (bAlpha || bDigit || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
				if (Out.Len() >= 64)
				{
					break;
				}
			}
		}
		return Out;
	}

	bool ResolveStructuresPath(const FString& SaveSlot, FString& OutPath)
	{
		const FString Slot = SanitizeSlotFolder(SaveSlot);
		if (Slot.IsEmpty())
		{
			return false;
		}
		OutPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), Slot, TEXT("structures.exost"));
		return true;
	}

	bool ParseJsonObject(const FString& Text, TSharedPtr<FJsonObject>& OutRoot)
	{
		OutRoot.Reset();
		if (Text.IsEmpty())
		{
			return false;
		}
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		return FJsonSerializer::Deserialize(Reader, OutRoot) && OutRoot.IsValid();
	}

	/** Compact single-line JSON (also used for StructureSync blobs). */
	FString WriteJson(const TSharedRef<FJsonObject>& Root)
	{
		FString Out;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Root, Writer);
		return Out;
	}

	// ------------------------------------------------------------------------------------------------ small readers

	int32 ReadInt(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, int32 Default)
	{
		int32 Value = Default;
		if (O.IsValid() && O->TryGetNumberField(Key, Value))
		{
			return Value;
		}
		return Default;
	}

	float ReadFloat(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, float Default)
	{
		double Value = static_cast<double>(Default);
		if (O.IsValid() && O->TryGetNumberField(Key, Value) && FMath::IsFinite(Value))
		{
			return static_cast<float>(Value);
		}
		return Default;
	}

	bool ReadBool(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, bool bDefault)
	{
		bool bValue = bDefault;
		if (O.IsValid() && O->TryGetBoolField(Key, bValue))
		{
			return bValue;
		}
		// Tolerate 0/1 numbers written by older tools.
		int32 NumValue = 0;
		if (O.IsValid() && O->TryGetNumberField(Key, NumValue))
		{
			return NumValue != 0;
		}
		return bDefault;
	}

	FString ReadString(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, const FString& Default = FString())
	{
		FString Value;
		if (O.IsValid() && O->TryGetStringField(Key, Value))
		{
			return Value;
		}
		return Default;
	}

	// ------------------------------------------------------------------------------------------------ writers

	TSharedRef<FJsonObject> Vec3ToJson(const FVector& V)
	{
		const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("x"), V.X);
		O->SetNumberField(TEXT("y"), V.Y);
		O->SetNumberField(TEXT("z"), V.Z);
		return O;
	}

	TSharedRef<FJsonObject> IntVecToJson(const FIntVector& V)
	{
		const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("x"), V.X);
		O->SetNumberField(TEXT("y"), V.Y);
		O->SetNumberField(TEXT("z"), V.Z);
		return O;
	}

	TSharedRef<FJsonObject> QuatToJson(const FQuat& Q)
	{
		const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("x"), Q.X);
		O->SetNumberField(TEXT("y"), Q.Y);
		O->SetNumberField(TEXT("z"), Q.Z);
		O->SetNumberField(TEXT("w"), Q.W);
		return O;
	}

	TSharedRef<FJsonObject> StackToJson(const FExoItemStack& Stack)
	{
		const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		if (!Stack.IsEmpty())
		{
			O->SetStringField(TEXT("id"), Stack.ItemId.ToString());
			O->SetNumberField(TEXT("count"), Stack.Count);
		}
		else
		{
			O->SetStringField(TEXT("id"), FString());
			O->SetNumberField(TEXT("count"), 0);
		}
		return O;
	}

	/** Sorted unique positive player id array (deterministic JSON for the stable export -> import -> export round-trip). */
	TArray<TSharedPtr<FJsonValue>> PlayerIdsToJsonArray(const TArray<int32>& Ids)
	{
		TArray<int32> Sorted = Ids;
		Sorted.Sort();
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (int32 i = 0; i < Sorted.Num(); ++i)
		{
			if (Sorted[i] > 0 && (i == 0 || Sorted[i] != Sorted[i - 1]))
			{
				Arr.Add(MakeShared<FJsonValueNumber>(Sorted[i]));
			}
		}
		return Arr;
	}

	/** Stage 5.2: reads an optional player id array; tolerates missing field, ignores non-positive / non-numeric entries. */
	void ReadPlayerIdsArray(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, TArray<int32>& Out)
	{
		Out.Reset();
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		if (!O.IsValid() || !O->TryGetArrayField(Key, Arr) || !Arr)
		{
			return;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Arr)
		{
			double Num = 0.0;
			if (Value.IsValid() && Value->TryGetNumber(Num) && FMath::IsFinite(Num))
			{
				const int32 Id = static_cast<int32>(FMath::RoundToInt(Num));
				if (Id > 0)
				{
					Out.AddUnique(Id);
				}
			}
		}
		Out.Sort();
	}

	TArray<TSharedPtr<FJsonValue>> StacksToJsonArray(const TArray<FExoItemStack>& Stacks)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		Arr.Reserve(Stacks.Num());
		for (const FExoItemStack& Stack : Stacks)
		{
			Arr.Add(MakeShared<FJsonValueObject>(StackToJson(Stack)));
		}
		return Arr;
	}

	// ------------------------------------------------------------------------------------------------ readers (structs)

	bool JsonToVec3(const TSharedPtr<FJsonObject>& O, FVector& Out)
	{
		if (!O.IsValid())
		{
			return false;
		}
		double X = 0.0, Y = 0.0, Z = 0.0;
		if (!O->TryGetNumberField(TEXT("x"), X) || !O->TryGetNumberField(TEXT("y"), Y) || !O->TryGetNumberField(TEXT("z"), Z))
		{
			return false;
		}
		if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z))
		{
			return false;
		}
		Out = FVector(X, Y, Z);
		return true;
	}

	bool JsonToIntVec(const TSharedPtr<FJsonObject>& O, FIntVector& Out)
	{
		if (!O.IsValid())
		{
			return false;
		}
		int32 X = 0, Y = 0, Z = 0;
		if (!O->TryGetNumberField(TEXT("x"), X) || !O->TryGetNumberField(TEXT("y"), Y) || !O->TryGetNumberField(TEXT("z"), Z))
		{
			return false;
		}
		Out = FIntVector(X, Y, Z);
		return true;
	}

	bool JsonToQuat(const TSharedPtr<FJsonObject>& O, FQuat& Out)
	{
		if (!O.IsValid())
		{
			return false;
		}
		double X = 0.0, Y = 0.0, Z = 0.0, W = 1.0;
		if (!O->TryGetNumberField(TEXT("x"), X) || !O->TryGetNumberField(TEXT("y"), Y)
			|| !O->TryGetNumberField(TEXT("z"), Z) || !O->TryGetNumberField(TEXT("w"), W))
		{
			return false;
		}
		if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z) || !FMath::IsFinite(W))
		{
			return false;
		}
		Out = FQuat(X, Y, Z, W);
		const double LenSq = Out.SizeSquared();
		if (LenSq < 1.0e-12 || !FMath::IsFinite(LenSq))
		{
			Out = FQuat::Identity;
		}
		else if (FMath::Abs(LenSq - 1.0) > 1.0e-5)
		{
			// Only renormalize when noticeably off unit length so our own snapshots round-trip bit-exactly.
			Out.Normalize();
		}
		return true;
	}

	void ReadStackArray(const TSharedPtr<FJsonObject>& BO, const TCHAR* PrimaryKey, const TCHAR* FallbackKey, TArray<FExoItemStack>& Out)
	{
		Out.Reset();
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		if (!BO->TryGetArrayField(PrimaryKey, Arr) && (FallbackKey == nullptr || !BO->TryGetArrayField(FallbackKey, Arr)))
		{
			return;
		}
		if (!Arr)
		{
			return;
		}
		Out.Reserve(Arr->Num());
		for (const TSharedPtr<FJsonValue>& Value : *Arr)
		{
			FExoItemStack Stack;
			if (Value.IsValid() && Value->Type == EJson::Object)
			{
				const TSharedPtr<FJsonObject> SO = Value->AsObject();
				if (SO.IsValid())
				{
					const FString IdStr = ReadString(SO, TEXT("id"));
					const int32 Count = ReadInt(SO, TEXT("count"), 0);
					if (!IdStr.IsEmpty() && Count > 0)
					{
						Stack.ItemId = FName(*IdStr);
						Stack.Count = Count;
					}
				}
			}
			Out.Add(Stack);
		}
	}

	// ------------------------------------------------------------------------------------------------ structure object

	/** Stage 6.0: true when the joint settings equal the documented defaults (plain blocks stay byte-identical). */
	bool IsDefaultJointSettings(const FExoJointSettings& S)
	{
		const FExoJointSettings D;
		return S.Mode == D.Mode && S.TargetSpeedDegS == D.TargetSpeedDegS && S.AccelDegS2 == D.AccelDegS2
			&& S.TargetAngleDeg == D.TargetAngleDeg && S.SpeedDegS == D.SpeedDegS && S.Axis == D.Axis
			&& S.MaxExtensionCm == D.MaxExtensionCm && S.TargetExtensionCm == D.TargetExtensionCm && S.ExtendSpeedCmS == D.ExtendSpeedCmS
			&& S.SteerActuator == D.SteerActuator && S.SteerMaxDeg == D.SteerMaxDeg;
	}

	bool IsDefaultJointState(const FExoJointState& S)
	{
		return S.AngleDeg == 0.0f && S.AngularSpeedDegS == 0.0f && S.ExtensionCm == 0.0f && S.ExtensionSpeedCmS == 0.0f
			&& S.bMoving == 0 && S.bFlip == 0 && S.bHasHead == 0 && S.MovingMassKg == 0.0f && S.BaseMassKg == 0.0f;
	}

	TSharedRef<FJsonObject> BlockToJsonObject(const FExoBlockInstance& B)
	{
		const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("index"), B.Index);
		O->SetStringField(TEXT("def"), B.DefId.ToString());
		O->SetObjectField(TEXT("cell"), IntVecToJson(B.Cell));
		O->SetObjectField(TEXT("localRot"), QuatToJson(B.LocalRot));
		O->SetNumberField(TEXT("progress"), static_cast<int32>(B.Progress));
		O->SetBoolField(TEXT("enabled"), B.bEnabled);
		O->SetNumberField(TEXT("batteryMode"), static_cast<int32>(B.BatteryMode));
		O->SetNumberField(TEXT("chargeWh"), B.ChargeWh);
		O->SetNumberField(TEXT("machineState"), static_cast<int32>(B.MachineState));
		O->SetStringField(TEXT("currentRecipe"), B.CurrentRecipe.IsNone() ? FString() : B.CurrentRecipe.ToString());
		O->SetNumberField(TEXT("progressSeconds"), B.ProgressSeconds);
		O->SetNumberField(TEXT("progressTotal"), B.ProgressTotal);
		if constexpr (THasRequestedPowerW<FExoBlockInstance>::value)
		{
			O->SetNumberField(TEXT("requestedPowerW"), static_cast<double>(B.RequestedPowerW));
		}
		O->SetBoolField(TEXT("requestPower"), B.bRequestPower);
		// Runtime power snapshot (extra; keeps clients/UI informative right after a full sync).
		O->SetBoolField(TEXT("powered"), B.bPowered);
		O->SetNumberField(TEXT("outPowerW"), B.OutPowerW);
		O->SetNumberField(TEXT("inPowerW"), B.InPowerW);
		O->SetNumberField(TEXT("chargeW"), B.ChargeW);
		O->SetNumberField(TEXT("dischargeW"), B.DischargeW);
		O->SetNumberField(TEXT("powerComponent"), B.PowerComponent);
		O->SetArrayField(TEXT("inputItems"), StacksToJsonArray(B.InputItems));
		O->SetArrayField(TEXT("outputItems"), StacksToJsonArray(B.OutputItems));

		TArray<TSharedPtr<FJsonValue>> QueueArr;
		QueueArr.Reserve(B.Queue.Num());
		for (const FExoQueueItem& Q : B.Queue)
		{
			const TSharedRef<FJsonObject> QO = MakeShared<FJsonObject>();
			QO->SetStringField(TEXT("id"), Q.RecipeId.IsNone() ? FString() : Q.RecipeId.ToString());
			QO->SetNumberField(TEXT("count"), Q.Count);
			QueueArr.Add(MakeShared<FJsonValueObject>(QO));
		}
		O->SetArrayField(TEXT("queue"), QueueArr);
		O->SetNumberField(TEXT("filter"), static_cast<int32>(B.Filter));

		// Stage 5.6 additive field: per-block vehicle (wheel / track) settings. Written only when initialized so normal
		// building blocks keep byte-identical JSON; old save files without the object load with bInit = false -> defaults.
		if (B.Vehicle.bInit)
		{
			const TSharedRef<FJsonObject> VO = MakeShared<FJsonObject>();
			VO->SetBoolField(TEXT("init"), true);
			VO->SetNumberField(TEXT("stiffness"), B.Vehicle.Stiffness);
			VO->SetNumberField(TEXT("nonlinearity"), B.Vehicle.Nonlinearity);
			VO->SetNumberField(TEXT("rideHeight"), B.Vehicle.RideHeightBlocks);
			VO->SetNumberField(TEXT("tirePressure"), B.Vehicle.TirePressure);
			VO->SetNumberField(TEXT("grip"), B.Vehicle.Grip);
			VO->SetNumberField(TEXT("maxSpeedKmh"), B.Vehicle.MaxSpeedKmh);
			VO->SetNumberField(TEXT("drivePowerKW"), B.Vehicle.DrivePowerKW);
			VO->SetNumberField(TEXT("driveMode"), static_cast<int32>(B.Vehicle.DriveMode));
			VO->SetNumberField(TEXT("steerMode"), static_cast<int32>(B.Vehicle.SteerMode));
			VO->SetNumberField(TEXT("maxSteerDeg"), B.Vehicle.MaxSteerDeg);
			// Stage 5.8 additive track steering fields (old saves without them load with the FExoVehicleSettings defaults)
			VO->SetNumberField(TEXT("trackSteerStrength"), B.Vehicle.TrackSteerStrength);
			VO->SetNumberField(TEXT("trackPivotSteer"), static_cast<int32>(B.Vehicle.TrackPivotSteer));
			VO->SetNumberField(TEXT("trackSteerMode"), static_cast<int32>(B.Vehicle.TrackSteerMode));
			// Stage 5.9 additive driving-feel fields (old saves without them load with 1.0 / 1.0 / 1 / 1)
			VO->SetNumberField(TEXT("steerResponse"), B.Vehicle.SteerResponse);
			VO->SetNumberField(TEXT("brakeStrength"), B.Vehicle.BrakeStrength);
			VO->SetNumberField(TEXT("autoHold"), static_cast<int32>(B.Vehicle.AutoHold));
			VO->SetNumberField(TEXT("speedSteerLimit"), static_cast<int32>(B.Vehicle.SpeedSteerLimit));
			O->SetObjectField(TEXT("vehicle"), VO);
		}

		// Stage 6.0 additive fields: mechanism (rotor / piston / hinge) settings + current pose. Written for joint blocks
		// (Family Rotor / Piston / Hinge) and whenever non-default joint data is present, so normal building blocks keep
		// byte-identical JSON; old saves without the objects load with the documented defaults.
		{
			const FExoBlockDef* JointDef = ExoBlocks::Find(B.DefId);
			const bool bJointBlock = JointDef && ExoJoints::IsJointFamily(JointDef->Family);
			if (bJointBlock || !IsDefaultJointSettings(B.Joint) || !IsDefaultJointState(B.JointState))
			{
				const TSharedRef<FJsonObject> JO = MakeShared<FJsonObject>();
				JO->SetNumberField(TEXT("mode"), static_cast<int32>(B.Joint.Mode));
				JO->SetNumberField(TEXT("targetSpeed"), B.Joint.TargetSpeedDegS);
				JO->SetNumberField(TEXT("accel"), B.Joint.AccelDegS2);
				JO->SetNumberField(TEXT("targetAngle"), B.Joint.TargetAngleDeg);
				JO->SetNumberField(TEXT("speed"), B.Joint.SpeedDegS);
				JO->SetNumberField(TEXT("axis"), static_cast<int32>(B.Joint.Axis));
				JO->SetNumberField(TEXT("maxExtension"), B.Joint.MaxExtensionCm);
				JO->SetNumberField(TEXT("targetExtension"), B.Joint.TargetExtensionCm);
				JO->SetNumberField(TEXT("extendSpeed"), B.Joint.ExtendSpeedCmS);
				JO->SetNumberField(TEXT("steerActuator"), static_cast<int32>(B.Joint.SteerActuator));
				JO->SetNumberField(TEXT("steerMax"), B.Joint.SteerMaxDeg);
				O->SetObjectField(TEXT("joint"), JO);
				const TSharedRef<FJsonObject> JC = MakeShared<FJsonObject>();
				JC->SetNumberField(TEXT("angle"), B.JointState.AngleDeg);
				JC->SetNumberField(TEXT("angularSpeed"), B.JointState.AngularSpeedDegS);
				JC->SetNumberField(TEXT("extension"), B.JointState.ExtensionCm);
				JC->SetNumberField(TEXT("extendSpeed"), B.JointState.ExtensionSpeedCmS);
				JC->SetNumberField(TEXT("moving"), static_cast<int32>(B.JointState.bMoving));
				JC->SetNumberField(TEXT("flip"), static_cast<int32>(B.JointState.bFlip));
				JC->SetNumberField(TEXT("hasHead"), static_cast<int32>(B.JointState.bHasHead));
				JC->SetNumberField(TEXT("movingMass"), B.JointState.MovingMassKg);
				JC->SetNumberField(TEXT("baseMass"), B.JointState.BaseMassKg);
				O->SetObjectField(TEXT("jointCur"), JC);
			}
		}
		return O;
	}

	TSharedRef<FJsonObject> StructureToJsonObject(const FExoStructure& S)
	{
		const TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("id"), S.Id);
		O->SetNumberField(TEXT("owner"), S.OwnerPlayerId);
		O->SetNumberField(TEXT("access"), static_cast<int32>(S.AccessMode));
		O->SetObjectField(TEXT("origin"), Vec3ToJson(S.OriginCm));
		O->SetObjectField(TEXT("rotation"), QuatToJson(S.Rotation));
		O->SetNumberField(TEXT("gridKind"), static_cast<int32>(S.GridKind));

		const TSharedRef<FJsonObject> Pow = MakeShared<FJsonObject>();
		Pow->SetNumberField(TEXT("gen"), S.TotalGenW);
		Pow->SetNumberField(TEXT("use"), S.TotalUseW);
		Pow->SetNumberField(TEXT("charge"), S.TotalChargeW);
		Pow->SetNumberField(TEXT("discharge"), S.TotalDischargeW);
		Pow->SetNumberField(TEXT("stored"), S.StoredWh);
		Pow->SetNumberField(TEXT("capacity"), S.CapacityWh);
		Pow->SetNumberField(TEXT("balance"), S.BalanceW);
		O->SetObjectField(TEXT("power"), Pow);
		O->SetNumberField(TEXT("version"), static_cast<double>(S.Version));

		// Stage 5.2 additive fields: respawn point {enabled, x, y, z} + per-player permission id arrays.
		const TSharedRef<FJsonObject> Resp = MakeShared<FJsonObject>();
		Resp->SetBoolField(TEXT("enabled"), S.bHasRespawnPoint);
		Resp->SetNumberField(TEXT("x"), S.RespawnLocationCm.X);
		Resp->SetNumberField(TEXT("y"), S.RespawnLocationCm.Y);
		Resp->SetNumberField(TEXT("z"), S.RespawnLocationCm.Z);
		O->SetObjectField(TEXT("respawn"), Resp);
		O->SetArrayField(TEXT("allowedUse"), PlayerIdsToJsonArray(S.AllowedUsePlayers));
		O->SetArrayField(TEXT("allowedBuild"), PlayerIdsToJsonArray(S.AllowedBuildPlayers));

		// Stage 5.4 additive fields: dynamic structure state (grounding, masses, centre of mass, buoyancy, velocities).
		// The current OriginCm / Rotation are already saved above, so a dynamic structure persists at its live transform.
		O->SetBoolField(TEXT("dynamic"), S.bDynamic);
		O->SetBoolField(TEXT("grounded"), S.bGrounded);
		O->SetNumberField(TEXT("blockMassKg"), S.BlockMassKg);
		O->SetNumberField(TEXT("inventoryMassKg"), S.InventoryMassKg);
		O->SetNumberField(TEXT("totalMassKg"), S.TotalMassKg);
		O->SetObjectField(TEXT("com"), Vec3ToJson(S.CenterOfMassLocalCm));
		O->SetNumberField(TEXT("buoyancyVolumeCm3"), S.BuoyancyVolumeCm3);
		O->SetNumberField(TEXT("submergedVolumeCm3"), S.SubmergedVolumeCm3);
		O->SetNumberField(TEXT("submergedFraction"), S.SubmergedFraction);
		O->SetNumberField(TEXT("buoyancyForceN"), S.BuoyancyForceN);
		O->SetNumberField(TEXT("gravityForceN"), S.GravityForceN);
		O->SetNumberField(TEXT("netForceN"), S.NetForceN);
		O->SetObjectField(TEXT("linearVelocity"), Vec3ToJson(S.LinearVelocity));
		O->SetObjectField(TEXT("angularVelocity"), Vec3ToJson(S.AngularVelocity));

		TArray<TSharedPtr<FJsonValue>> BlockArr;
		BlockArr.Reserve(S.Blocks.Num());
		for (const FExoBlockInstance& B : S.Blocks)
		{
			BlockArr.Add(MakeShared<FJsonValueObject>(BlockToJsonObject(B)));
		}
		O->SetArrayField(TEXT("blocks"), BlockArr);
		return O;
	}

	/** Parses a structure object. Requires a valid positive id and a "blocks" array; unknown def ids are skipped. */
	bool StructureFromJsonObject(const TSharedPtr<FJsonObject>& O, FExoStructure& Out)
	{
		if (!O.IsValid())
		{
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* BlockArr = nullptr;
		if (!O->TryGetArrayField(TEXT("blocks"), BlockArr) || !BlockArr)
		{
			return false;
		}
		const int32 Id = ReadInt(O, TEXT("id"), 0);
		if (Id <= 0)
		{
			return false;
		}

		FExoStructure Tmp;
		Tmp.Id = Id;
		Tmp.OwnerPlayerId = ReadInt(O, TEXT("owner"), 0);
		Tmp.AccessMode = static_cast<uint8>(FMath::Clamp(ReadInt(O, TEXT("access"), 1), 0, 2));
		const TSharedPtr<FJsonObject>* OriginPtr = nullptr;
		if (O->TryGetObjectField(TEXT("origin"), OriginPtr) && OriginPtr)
		{
			FVector Origin = FVector::ZeroVector;
			if (JsonToVec3(*OriginPtr, Origin))
			{
				Tmp.OriginCm = Origin;
			}
		}
		const TSharedPtr<FJsonObject>* RotPtr = nullptr;
		if (O->TryGetObjectField(TEXT("rotation"), RotPtr) && RotPtr)
		{
			FQuat Rot = FQuat::Identity;
			if (JsonToQuat(*RotPtr, Rot))
			{
				Tmp.Rotation = Rot;
			}
		}
		Tmp.GridKind = static_cast<uint8>(FMath::Clamp(ReadInt(O, TEXT("gridKind"), 0), 0, 1));
		Tmp.Version = static_cast<uint32>(FMath::Max<int32>(0, ReadInt(O, TEXT("version"), 0)));
		Tmp.bDirtyPower = 0;
		const TSharedPtr<FJsonObject>* PowPtr = nullptr;
		if (O->TryGetObjectField(TEXT("power"), PowPtr) && PowPtr)
		{
			const TSharedPtr<FJsonObject>& Pow = *PowPtr;
			Tmp.TotalGenW = ReadFloat(Pow, TEXT("gen"), 0.0f);
			Tmp.TotalUseW = ReadFloat(Pow, TEXT("use"), 0.0f);
			Tmp.TotalChargeW = ReadFloat(Pow, TEXT("charge"), 0.0f);
			Tmp.TotalDischargeW = ReadFloat(Pow, TEXT("discharge"), 0.0f);
			Tmp.StoredWh = ReadFloat(Pow, TEXT("stored"), 0.0f);
			Tmp.CapacityWh = ReadFloat(Pow, TEXT("capacity"), 0.0f);
			Tmp.BalanceW = ReadFloat(Pow, TEXT("balance"), 0.0f);
		}
		// Stage 5.2 additive fields (missing in older saves -> no respawn point, empty permission lists).
		const TSharedPtr<FJsonObject>* RespPtr = nullptr;
		if (O->TryGetObjectField(TEXT("respawn"), RespPtr) && RespPtr && RespPtr->IsValid())
		{
			Tmp.bHasRespawnPoint = ReadBool(*RespPtr, TEXT("enabled"), false);
			double RX = 0.0, RY = 0.0, RZ = 0.0;
			if ((*RespPtr)->TryGetNumberField(TEXT("x"), RX) && (*RespPtr)->TryGetNumberField(TEXT("y"), RY) && (*RespPtr)->TryGetNumberField(TEXT("z"), RZ)
				&& FMath::IsFinite(RX) && FMath::IsFinite(RY) && FMath::IsFinite(RZ))
			{
				Tmp.RespawnLocationCm = FVector(RX, RY, RZ);
			}
		}
		ReadPlayerIdsArray(O, TEXT("allowedUse"), Tmp.AllowedUsePlayers);
		ReadPlayerIdsArray(O, TEXT("allowedBuild"), Tmp.AllowedBuildPlayers);
		// Stage 5.4 additive dynamic fields (missing in older saves -> grounded static structure, zero mass fields).
		Tmp.bDynamic = ReadBool(O, TEXT("dynamic"), false);
		Tmp.bGrounded = ReadBool(O, TEXT("grounded"), true);
		if (Tmp.bDynamic && Tmp.bGrounded)
		{
			Tmp.bDynamic = false; // grounded wins over a stale dynamic flag
		}
		Tmp.BlockMassKg = FMath::Max(0.0f, ReadFloat(O, TEXT("blockMassKg"), 0.0f));
		Tmp.InventoryMassKg = FMath::Max(0.0f, ReadFloat(O, TEXT("inventoryMassKg"), 0.0f));
		Tmp.TotalMassKg = FMath::Max(0.0f, ReadFloat(O, TEXT("totalMassKg"), 0.0f));
		const TSharedPtr<FJsonObject>* ComPtr = nullptr;
		if (O->TryGetObjectField(TEXT("com"), ComPtr) && ComPtr)
		{
			FVector Com = FVector::ZeroVector;
			if (JsonToVec3(*ComPtr, Com))
			{
				Tmp.CenterOfMassLocalCm = Com;
			}
		}
		Tmp.BuoyancyVolumeCm3 = FMath::Max(0.0f, ReadFloat(O, TEXT("buoyancyVolumeCm3"), 0.0f));
		Tmp.SubmergedVolumeCm3 = FMath::Max(0.0f, ReadFloat(O, TEXT("submergedVolumeCm3"), 0.0f));
		Tmp.SubmergedFraction = FMath::Clamp(ReadFloat(O, TEXT("submergedFraction"), 0.0f), 0.0f, 1.0f);
		Tmp.BuoyancyForceN = ReadFloat(O, TEXT("buoyancyForceN"), 0.0f);
		Tmp.GravityForceN = ReadFloat(O, TEXT("gravityForceN"), 0.0f);
		Tmp.NetForceN = ReadFloat(O, TEXT("netForceN"), 0.0f);
		const TSharedPtr<FJsonObject>* LinVelPtr = nullptr;
		if (O->TryGetObjectField(TEXT("linearVelocity"), LinVelPtr) && LinVelPtr)
		{
			FVector Vel = FVector::ZeroVector;
			if (JsonToVec3(*LinVelPtr, Vel))
			{
				Tmp.LinearVelocity = Vel;
			}
		}
		const TSharedPtr<FJsonObject>* AngVelPtr = nullptr;
		if (O->TryGetObjectField(TEXT("angularVelocity"), AngVelPtr) && AngVelPtr)
		{
			FVector AngVel = FVector::ZeroVector;
			if (JsonToVec3(*AngVelPtr, AngVel))
			{
				Tmp.AngularVelocity = AngVel;
			}
		}

		int32 SkippedUnknown = 0;
		int32 SkippedOverlap = 0;
		for (const TSharedPtr<FJsonValue>& Value : *BlockArr)
		{
			if (!Value.IsValid() || Value->Type != EJson::Object)
			{
				continue;
			}
			const TSharedPtr<FJsonObject> BO = Value->AsObject();
			if (!BO.IsValid())
			{
				continue;
			}
			const FString DefStr = ReadString(BO, TEXT("def"));
			if (DefStr.IsEmpty())
			{
				continue;
			}
			const FName DefId(*DefStr);
			const FExoBlockDef* Def = ExoBlocks::Find(DefId);
			if (!Def)
			{
				++SkippedUnknown; // unknown / removed block definition: skip the block
				continue;
			}
			const FIntVector Size = ExoBlocks::SizeCellsFor(*Def, Tmp.GridKind);
			if (Size.X <= 0 || Size.Y <= 0 || Size.Z <= 0)
			{
				++SkippedUnknown;
				continue;
			}

			FExoBlockInstance B;
			B.DefId = DefId;
			const TSharedPtr<FJsonObject>* CellPtr = nullptr;
			if (BO->TryGetObjectField(TEXT("cell"), CellPtr) && CellPtr)
			{
				JsonToIntVec(*CellPtr, B.Cell);
			}
			const TSharedPtr<FJsonObject>* LocalRotPtr = nullptr;
			if (BO->TryGetObjectField(TEXT("localRot"), LocalRotPtr) && LocalRotPtr)
			{
				FQuat LocalRot = FQuat::Identity;
				if (JsonToQuat(*LocalRotPtr, LocalRot))
				{
					B.LocalRot = LocalRot;
				}
			}
			B.Progress = static_cast<uint8>(FMath::Clamp(ReadInt(BO, TEXT("progress"), 0), 0, 100));
			B.bEnabled = ReadBool(BO, TEXT("enabled"), true);
			B.BatteryMode = static_cast<EExoBatteryMode>(FMath::Clamp(ReadInt(BO, TEXT("batteryMode"), 0), 0, 2));
			B.ChargeWh = FMath::Max(0.0f, ReadFloat(BO, TEXT("chargeWh"), 0.0f));
			B.MachineState = static_cast<EExoMachineState>(FMath::Clamp(ReadInt(BO, TEXT("machineState"), 0), 0, static_cast<int32>(EExoMachineState::Blocked)));
			const FString RecipeStr = ReadString(BO, TEXT("currentRecipe"));
			B.CurrentRecipe = RecipeStr.IsEmpty() ? NAME_None : FName(*RecipeStr);
			B.ProgressSeconds = FMath::Max(0.0f, ReadFloat(BO, TEXT("progressSeconds"), 0.0f));
			B.ProgressTotal = FMath::Max(0.0f, ReadFloat(BO, TEXT("progressTotal"), 0.0f));
			if constexpr (THasRequestedPowerW<FExoBlockInstance>::value)
			{
				B.RequestedPowerW = FMath::Max(0.0f, ReadFloat(BO, TEXT("requestedPowerW"), 0.0f));
			}
			B.bRequestPower = ReadBool(BO, TEXT("requestPower"), false);
			B.bPowered = ReadBool(BO, TEXT("powered"), false);
			B.OutPowerW = FMath::Max(0.0f, ReadFloat(BO, TEXT("outPowerW"), 0.0f));
			B.InPowerW = FMath::Max(0.0f, ReadFloat(BO, TEXT("inPowerW"), 0.0f));
			B.ChargeW = ReadFloat(BO, TEXT("chargeW"), 0.0f);
			B.DischargeW = ReadFloat(BO, TEXT("dischargeW"), 0.0f);
			B.PowerComponent = ReadInt(BO, TEXT("powerComponent"), -1);
			B.Filter = static_cast<EExoItemFilter>(FMath::Clamp(ReadInt(BO, TEXT("filter"), 0), 0, static_cast<int32>(EExoItemFilter::Misc)));

			// Stage 5.6: per-block vehicle settings (optional; absent in old saves -> bInit stays false -> defaults at runtime).
			const TSharedPtr<FJsonObject>* VehPtr = nullptr;
			if (BO->TryGetObjectField(TEXT("vehicle"), VehPtr) && VehPtr && VehPtr->IsValid())
			{
				const FExoVehicleSettings Defaults = B.Vehicle;
				FExoVehicleSettings& VS = B.Vehicle;
				VS.bInit = true;
				VS.Stiffness = ReadFloat(*VehPtr, TEXT("stiffness"), Defaults.Stiffness);
				VS.Nonlinearity = ReadFloat(*VehPtr, TEXT("nonlinearity"), Defaults.Nonlinearity);
				VS.RideHeightBlocks = ReadFloat(*VehPtr, TEXT("rideHeight"), Defaults.RideHeightBlocks);
				VS.TirePressure = ReadFloat(*VehPtr, TEXT("tirePressure"), Defaults.TirePressure);
				VS.Grip = ReadFloat(*VehPtr, TEXT("grip"), Defaults.Grip);
				VS.MaxSpeedKmh = ReadFloat(*VehPtr, TEXT("maxSpeedKmh"), Defaults.MaxSpeedKmh);
				VS.DrivePowerKW = ReadFloat(*VehPtr, TEXT("drivePowerKW"), Defaults.DrivePowerKW);
				VS.DriveMode = static_cast<uint8>(FMath::Clamp(ReadInt(*VehPtr, TEXT("driveMode"), Defaults.DriveMode), 0, 3));
				VS.SteerMode = static_cast<uint8>(FMath::Clamp(ReadInt(*VehPtr, TEXT("steerMode"), Defaults.SteerMode), 0, 3));
				VS.MaxSteerDeg = ReadFloat(*VehPtr, TEXT("maxSteerDeg"), Defaults.MaxSteerDeg);
				// Stage 5.8 track steering fields: absent in pre-5.8 saves -> defaults (strength 1.0, pivot on, mode auto)
				VS.TrackSteerStrength = ReadFloat(*VehPtr, TEXT("trackSteerStrength"), Defaults.TrackSteerStrength);
				VS.TrackPivotSteer = static_cast<uint8>(FMath::Clamp(ReadInt(*VehPtr, TEXT("trackPivotSteer"), Defaults.TrackPivotSteer), 0, 1));
				VS.TrackSteerMode = static_cast<uint8>(FMath::Clamp(ReadInt(*VehPtr, TEXT("trackSteerMode"), Defaults.TrackSteerMode), 0, 3));
				// Stage 5.9 driving-feel fields: absent in pre-5.9 saves -> defaults (1.0 / 1.0 / on / on)
				VS.SteerResponse = ReadFloat(*VehPtr, TEXT("steerResponse"), Defaults.SteerResponse);
				VS.BrakeStrength = ReadFloat(*VehPtr, TEXT("brakeStrength"), Defaults.BrakeStrength);
				VS.AutoHold = static_cast<uint8>(FMath::Clamp(ReadInt(*VehPtr, TEXT("autoHold"), Defaults.AutoHold), 0, 1));
				VS.SpeedSteerLimit = static_cast<uint8>(FMath::Clamp(ReadInt(*VehPtr, TEXT("speedSteerLimit"), Defaults.SpeedSteerLimit), 0, 1));
				// Clamp every continuous field into its legal range (corrupt / hand-edited saves).
				VS.Stiffness = ExoVeh::ClampFieldValue(EExoVehicleField::Stiffness, VS.Stiffness);
				VS.Nonlinearity = ExoVeh::ClampFieldValue(EExoVehicleField::Nonlinearity, VS.Nonlinearity);
				VS.RideHeightBlocks = ExoVeh::ClampFieldValue(EExoVehicleField::RideHeight, VS.RideHeightBlocks);
				VS.TirePressure = ExoVeh::ClampFieldValue(EExoVehicleField::TirePressure, VS.TirePressure);
				VS.Grip = ExoVeh::ClampFieldValue(EExoVehicleField::Grip, VS.Grip);
				VS.MaxSpeedKmh = ExoVeh::ClampFieldValue(EExoVehicleField::MaxSpeedKmh, VS.MaxSpeedKmh);
				VS.DrivePowerKW = ExoVeh::ClampFieldValue(EExoVehicleField::DrivePowerKW, VS.DrivePowerKW);
				VS.MaxSteerDeg = ExoVeh::ClampFieldValue(EExoVehicleField::MaxSteerDeg, VS.MaxSteerDeg);
				VS.TrackSteerStrength = ExoVeh::ClampFieldValue(EExoVehicleField::TrackSteerStrength, VS.TrackSteerStrength);
				VS.TrackPivotSteer = static_cast<uint8>(ExoVeh::ClampFieldValue(EExoVehicleField::TrackPivotSteer, static_cast<float>(VS.TrackPivotSteer)));
				VS.TrackSteerMode = static_cast<uint8>(ExoVeh::ClampFieldValue(EExoVehicleField::TrackSteerMode, static_cast<float>(VS.TrackSteerMode)));
				VS.SteerResponse = ExoVeh::ClampFieldValue(EExoVehicleField::SteerResponse, VS.SteerResponse);
				VS.BrakeStrength = ExoVeh::ClampFieldValue(EExoVehicleField::BrakeStrength, VS.BrakeStrength);
				VS.AutoHold = static_cast<uint8>(ExoVeh::ClampFieldValue(EExoVehicleField::AutoHold, static_cast<float>(VS.AutoHold)));
				VS.SpeedSteerLimit = static_cast<uint8>(ExoVeh::ClampFieldValue(EExoVehicleField::SpeedSteerLimit, static_cast<float>(VS.SpeedSteerLimit)));
			}

			// Stage 6.0: mechanism (rotor / piston / hinge) joint settings + current pose (optional; absent in old saves ->
			// defaults). Every value is clamped into the legal range (corrupt / hand-edited saves).
			{
				const EExoJointKind JointKind = ExoJoints::KindForFamily(Def->Family);
				const TSharedPtr<FJsonObject>* JointPtr = nullptr;
				if (BO->TryGetObjectField(TEXT("joint"), JointPtr) && JointPtr && JointPtr->IsValid())
				{
					const FExoJointSettings JointDefaults;
					FExoJointSettings& JS = B.Joint;
					JS.Mode = static_cast<uint8>(FMath::Clamp(ReadInt(*JointPtr, TEXT("mode"), JointDefaults.Mode), 0, 1));
					JS.TargetSpeedDegS = ReadFloat(*JointPtr, TEXT("targetSpeed"), JointDefaults.TargetSpeedDegS);
					JS.AccelDegS2 = ReadFloat(*JointPtr, TEXT("accel"), JointDefaults.AccelDegS2);
					JS.TargetAngleDeg = ReadFloat(*JointPtr, TEXT("targetAngle"), JointDefaults.TargetAngleDeg);
					JS.SpeedDegS = ReadFloat(*JointPtr, TEXT("speed"), JointDefaults.SpeedDegS);
					JS.Axis = static_cast<uint8>(FMath::Clamp(ReadInt(*JointPtr, TEXT("axis"), JointDefaults.Axis), 0, 2));
					JS.MaxExtensionCm = ReadFloat(*JointPtr, TEXT("maxExtension"), JointDefaults.MaxExtensionCm);
					JS.TargetExtensionCm = ReadFloat(*JointPtr, TEXT("targetExtension"), JointDefaults.TargetExtensionCm);
					JS.ExtendSpeedCmS = ReadFloat(*JointPtr, TEXT("extendSpeed"), JointDefaults.ExtendSpeedCmS);
					JS.SteerActuator = static_cast<uint8>(FMath::Clamp(ReadInt(*JointPtr, TEXT("steerActuator"), JointDefaults.SteerActuator), 0, 1));
					JS.SteerMaxDeg = ReadFloat(*JointPtr, TEXT("steerMax"), JointDefaults.SteerMaxDeg);
				}
				const TSharedPtr<FJsonObject>* CurPtr = nullptr;
				if (BO->TryGetObjectField(TEXT("jointCur"), CurPtr) && CurPtr && CurPtr->IsValid())
				{
					FExoJointState& CS = B.JointState;
					CS.AngleDeg = ReadFloat(*CurPtr, TEXT("angle"), 0.0f);
					CS.AngularSpeedDegS = ReadFloat(*CurPtr, TEXT("angularSpeed"), 0.0f);
					CS.ExtensionCm = ReadFloat(*CurPtr, TEXT("extension"), 0.0f);
					CS.ExtensionSpeedCmS = ReadFloat(*CurPtr, TEXT("extendSpeed"), 0.0f);
					CS.bMoving = static_cast<uint8>(FMath::Clamp(ReadInt(*CurPtr, TEXT("moving"), 0), 0, 1));
					CS.bFlip = static_cast<uint8>(FMath::Clamp(ReadInt(*CurPtr, TEXT("flip"), 0), 0, 1));
					CS.bHasHead = static_cast<uint8>(FMath::Clamp(ReadInt(*CurPtr, TEXT("hasHead"), 0), 0, 1));
					CS.MovingMassKg = ReadFloat(*CurPtr, TEXT("movingMass"), 0.0f);
					CS.BaseMassKg = ReadFloat(*CurPtr, TEXT("baseMass"), 0.0f);
				}
				if (JointKind != EExoJointKind::None)
				{
					ExoJoints::ClampSettings(JointKind, B.Joint);
				}
				else
				{
					// non-joint block carrying stray joint data: clamp every field into its legal range
					for (int32 f = 0; f < static_cast<int32>(EExoJointField::Count); ++f)
					{
						const EExoJointField Field = static_cast<EExoJointField>(f);
						ExoJoints::SetField(Field, ExoJoints::GetField(Field, B.Joint), B.Joint);
					}
				}
				ExoJoints::ClampState(JointKind, B.Joint, B.JointState);
			}

			// Inventories: parsed entries first, then resized to the definition slot counts (empty slots included).
			ReadStackArray(BO, TEXT("inputItems"), TEXT("input"), B.InputItems);
			ReadStackArray(BO, TEXT("outputItems"), TEXT("output"), B.OutputItems);
			B.InputItems.SetNum(FMath::Max(0, Def->InputSlots));
			B.OutputItems.SetNum(FMath::Max(0, Def->OutputSlots));

			const TArray<TSharedPtr<FJsonValue>>* QueueArr = nullptr;
			if (BO->TryGetArrayField(TEXT("queue"), QueueArr) && QueueArr)
			{
				for (const TSharedPtr<FJsonValue>& QV : *QueueArr)
				{
					if (!QV.IsValid() || QV->Type != EJson::Object)
					{
						continue;
					}
					const TSharedPtr<FJsonObject> QO = QV->AsObject();
					if (!QO.IsValid())
					{
						continue;
					}
					const FString QId = ReadString(QO, TEXT("id"));
					const int32 QCount = ReadInt(QO, TEXT("count"), 0);
					if (!QId.IsEmpty() && QCount > 0)
					{
						FExoQueueItem Item;
						Item.RecipeId = FName(*QId);
						Item.Count = QCount;
						B.Queue.Add(Item);
					}
				}
			}

			// Occupancy: reject corrupt snapshots where two blocks claim the same lattice cell.
			bool bOverlap = false;
			for (int32 Dz = 0; Dz < Size.Z && !bOverlap; ++Dz)
			{
				for (int32 Dy = 0; Dy < Size.Y && !bOverlap; ++Dy)
				{
					for (int32 Dx = 0; Dx < Size.X; ++Dx)
					{
						if (Tmp.CellToBlock.Contains(B.Cell + FIntVector(Dx, Dy, Dz)))
						{
							bOverlap = true;
							break;
						}
					}
				}
			}
			if (bOverlap)
			{
				++SkippedOverlap;
				continue;
			}

			B.Index = Tmp.Blocks.Num();
			for (int32 Dz = 0; Dz < Size.Z; ++Dz)
			{
				for (int32 Dy = 0; Dy < Size.Y; ++Dy)
				{
					for (int32 Dx = 0; Dx < Size.X; ++Dx)
					{
						Tmp.CellToBlock.Add(B.Cell + FIntVector(Dx, Dy, Dz), B.Index);
					}
				}
			}
			Tmp.Blocks.Add(MoveTemp(B));
		}

		if (SkippedUnknown > 0 || SkippedOverlap > 0)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist: structure #%d imported with %d block(s); skipped %d unknown def(s), %d overlapping block(s)."),
				Tmp.Id, Tmp.Blocks.Num(), SkippedUnknown, SkippedOverlap);
		}
		Out = MoveTemp(Tmp);
		return true;
	}
}

// ================================================================================================ public API

FString ExoConPersist::ExportStructureJson(const FExoStructure& S)
{
	return WriteJson(StructureToJsonObject(S));
}

bool ExoConPersist::ImportStructureJson(const FString& Json, FExoStructure& Out)
{
	TSharedPtr<FJsonObject> Root;
	if (!ParseJsonObject(Json, Root))
	{
		return false;
	}
	// Tolerate a single-element wrapper such as {"structure": {...}} (not produced by ExportStructureJson).
	const TSharedPtr<FJsonObject>* Inner = nullptr;
	if (!Root->HasField(TEXT("blocks")) && Root->TryGetObjectField(TEXT("structure"), Inner) && Inner && Inner->IsValid())
	{
		Root = *Inner;
	}
	FExoStructure Parsed;
	if (!StructureFromJsonObject(Root, Parsed))
	{
		return false;
	}
	Out = MoveTemp(Parsed);
	return true;
}

FString ExoConPersist::ExportJson(const UExoConstructionSubsystem& Sub)
{
	const TMap<int32, TSharedPtr<FExoStructure>>& Structures = Sub.GetStructures();
	TArray<int32> Ids;
	Ids.Reserve(Structures.Num());
	for (const TPair<int32, TSharedPtr<FExoStructure>>& Pair : Structures)
	{
		if (Pair.Value.IsValid())
		{
			Ids.Add(Pair.Key);
		}
	}
	Ids.Sort();

	int32 MaxId = 0;
	TArray<TSharedPtr<FJsonValue>> StructureArr;
	StructureArr.Reserve(Ids.Num());
	for (const int32 Id : Ids)
	{
		const TSharedPtr<FExoStructure>& S = Structures.FindRef(Id);
		if (!S.IsValid())
		{
			continue;
		}
		MaxId = FMath::Max(MaxId, S->Id);
		StructureArr.Add(MakeShared<FJsonValueObject>(StructureToJsonObject(*S)));
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("version"), GConFormatVersion);
	Root->SetNumberField(TEXT("nextId"), MaxId + 1);
	Root->SetArrayField(TEXT("structures"), StructureArr);
	return WriteJson(Root);
}

bool ExoConPersist::Save(const UExoConstructionSubsystem& Sub, const FString& SaveSlot)
{
	FString Path;
	if (!ResolveStructuresPath(SaveSlot, Path))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::Save: invalid save slot '%s'."), *SaveSlot);
		return false;
	}
	const FString Dir = FPaths::GetPath(Path);
	if (!IFileManager::Get().MakeDirectory(*Dir, true))
	{
		if (!IFileManager::Get().DirectoryExists(*Dir))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::Save: could not create directory '%s'."), *Dir);
			return false;
		}
	}

	const FString Json = ExportJson(Sub);
	const FString TempPath = Path + TEXT(".tmp");
	if (!FFileHelper::SaveStringToFile(Json, *TempPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::Save: failed to write '%s'."), *TempPath);
		return false;
	}
	// Atomic replace (move over the previous file).
	if (!IFileManager::Get().Move(*Path, *TempPath, true, true))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::Save: failed to move '%s' -> '%s'."), *TempPath, *Path);
		IFileManager::Get().Delete(*TempPath, false, true, true);
		return false;
	}
	UE_LOG(LogExoWorld, Verbose, TEXT("ExoConPersist::Save: wrote %d structure(s), %d chars to '%s'."), Sub.GetStructures().Num(), Json.Len(), *Path);
	return true;
}

bool ExoConPersist::ParseFile(const FString& SaveSlot, TArray<TSharedPtr<FExoStructure>>& OutStructures)
{
	OutStructures.Reset();
	FString Path;
	if (!ResolveStructuresPath(SaveSlot, Path))
	{
		return false;
	}
	if (!IFileManager::Get().FileExists(*Path))
	{
		return false;
	}
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *Path))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::ParseFile: could not read '%s'."), *Path);
		return false;
	}
	TSharedPtr<FJsonObject> Root;
	if (!ParseJsonObject(Text, Root))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::ParseFile: corrupt JSON in '%s' (%d chars)."), *Path, Text.Len());
		return false;
	}
	const TArray<TSharedPtr<FJsonValue>>* StructureArr = nullptr;
	if (!Root->TryGetArrayField(TEXT("structures"), StructureArr) || !StructureArr)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::ParseFile: '%s' has no structures array."), *Path);
		return false;
	}

	TSet<int32> SeenIds;
	for (const TSharedPtr<FJsonValue>& Value : *StructureArr)
	{
		if (!Value.IsValid() || Value->Type != EJson::Object)
		{
			continue;
		}
		FExoStructure Parsed;
		if (!StructureFromJsonObject(Value->AsObject(), Parsed))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::ParseFile: skipped a corrupt structure entry in '%s'."), *Path);
			continue;
		}
		if (SeenIds.Contains(Parsed.Id))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("ExoConPersist::ParseFile: skipped duplicate structure #%d in '%s'."), Parsed.Id, *Path);
			continue;
		}
		SeenIds.Add(Parsed.Id);
		OutStructures.Add(MakeShared<FExoStructure>(MoveTemp(Parsed)));
	}
	return true;
}

bool ExoConPersist::Load(UExoConstructionSubsystem& Sub, const FString& SaveSlot)
{
	TArray<TSharedPtr<FExoStructure>> Loaded;
	if (!ParseFile(SaveSlot, Loaded))
	{
		return false; // no file / corrupt file: leave the subsystem untouched (empty world)
	}
	Sub.InstallLoadedStructures(MoveTemp(Loaded));
	UE_LOG(LogExoWorld, Log, TEXT("ExoConPersist::Load: loaded %d structure(s) from slot '%s'."), Sub.GetStructures().Num(), *SaveSlot);
	return true;
}
