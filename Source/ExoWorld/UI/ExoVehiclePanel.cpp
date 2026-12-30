// ExoWorld UI — Stage 5.9 vehicle tuning panel (Agent VEH-UI). See UI/ExoVehiclePanel.h for the overview.
#include "UI/ExoVehiclePanel.h"

#include "UI/ExoUIStyle.h"
#include "UI/ExoLocalization.h"
#include "UI/ExoUISubsystem.h"

#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "Core/ExoLog.h"

#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Layout/Clipping.h"
#include "Rendering/DrawElements.h"

namespace ExoVehPanel
{
	namespace
	{
		FORCEINLINE FLinearColor WithA(const FLinearColor& C, float Alpha)
		{
			return FLinearColor(C.R, C.G, C.B, C.A * Alpha);
		}

		bool IsRu()
		{
			return ExoLoc::GetLanguage() == EExoLanguage::Russian;
		}

		float DrawTextC(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text, float SizePx, const FLinearColor& Color, bool bBold = false, float AlignX = 0.f)
		{
			if (Text.IsEmpty())
			{
				return 0.f;
			}
			const FVector2D M = ExoUI::MeasureText(Text, SizePx, bBold);
			ExoUI::DrawText(Out, Layer, Geo, FVector2D(X, CenterY - static_cast<float>(M.Y) * 0.5f), Text, SizePx, Color, bBold, AlignX, false);
			return static_cast<float>(M.X);
		}

		FString FmtNum(float V, int32 MaxDec = 1)
		{
			if (!FMath::IsFinite(V))
			{
				return TEXT("0");
			}
			const float Rounded = FMath::RoundToFloat(V * 100.f) / 100.f;
			FString S;
			if (MaxDec <= 0 || FMath::Abs(Rounded - FMath::RoundToFloat(Rounded)) < 0.005f)
			{
				S = FString::Printf(TEXT("%d"), FMath::RoundToInt(Rounded));
			}
			else if (MaxDec == 1)
			{
				S = FString::Printf(TEXT("%.1f"), Rounded);
			}
			else
			{
				S = FString::Printf(TEXT("%.2f"), Rounded);
			}
			if (S.Contains(TEXT(".")))
			{
				while (S.EndsWith(TEXT("0")))
				{
					S.LeftChopInline(1);
				}
				if (S.EndsWith(TEXT(".")))
				{
					S.LeftChopInline(1);
				}
			}
			if (S == TEXT("-0"))
			{
				S = TEXT("0");
			}
			return S;
		}

		FString FmtPower(float W)
		{
			if (FMath::Abs(W) >= 1000.f)
			{
				return FString::Printf(TEXT("%s %s"), *FmtNum(W / 1000.f, 2), *EXOLOC("кВт", "kW"));
			}
			return FString::Printf(TEXT("%s %s"), *FmtNum(W, 0), *EXOLOC("Вт", "W"));
		}

		FString FmtWh(float Wh)
		{
			return FString::Printf(TEXT("%s %s"), *FmtNum(Wh, 1), *EXOLOC("Вт·ч", "Wh"));
		}

		FString CountNoun(int32 N, const TCHAR* Ru1, const TCHAR* Ru2, const TCHAR* Ru5, const TCHAR* En1, const TCHAR* EnN)
		{
			if (!IsRu())
			{
				return FString::Printf(TEXT("%d %s"), N, N == 1 ? En1 : EnN);
			}
			const int32 M10 = N % 10;
			const int32 M100 = N % 100;
			if (M10 == 1 && M100 != 11)
			{
				return FString::Printf(TEXT("%d %s"), N, Ru1);
			}
			if (M10 >= 2 && M10 <= 4 && (M100 < 12 || M100 > 14))
			{
				return FString::Printf(TEXT("%d %s"), N, Ru2);
			}
			return FString::Printf(TEXT("%d %s"), N, Ru5);
		}

		/** Greedy word wrap without breaking words when possible; adds an ellipsis on the last line when truncated. */
		void WrapLines(const FString& Text, float SizePx, bool bBold, float MaxW, int32 MaxLines, TArray<FString>& OutLines)
		{
			OutLines.Reset();
			if (Text.IsEmpty() || MaxLines <= 0 || MaxW <= 4.f)
			{
				return;
			}
			TArray<FString> Words;
			Text.ParseIntoArray(Words, TEXT(" "), true);
			FString Cur;
			bool bTruncated = false;
			for (int32 i = 0; i < Words.Num(); ++i)
			{
				const FString Try = Cur.IsEmpty() ? Words[i] : Cur + TEXT(" ") + Words[i];
				if (static_cast<float>(ExoUI::MeasureText(Try, SizePx, bBold).X) <= MaxW)
				{
					Cur = Try;
					continue;
				}
				if (!Cur.IsEmpty())
				{
					if (OutLines.Num() + 1 >= MaxLines)
					{
						Cur = Try;
						bTruncated = true;
						break;
					}
					OutLines.Add(Cur);
					Cur = Words[i];
				}
				else
				{
					if (OutLines.Num() + 1 >= MaxLines)
					{
						Cur = Words[i];
						bTruncated = true;
						break;
					}
					OutLines.Add(ExoUI::Ellipsize(Words[i], SizePx, bBold, MaxW));
					Cur.Empty();
				}
			}
			if (!Cur.IsEmpty())
			{
				if (OutLines.Num() >= MaxLines)
				{
					OutLines.Last() = ExoUI::Ellipsize(OutLines.Last() + TEXT(" ") + Cur, SizePx, bBold, MaxW);
				}
				else
				{
					OutLines.Add(bTruncated ? ExoUI::Ellipsize(Cur, SizePx, bBold, MaxW) : Cur);
				}
			}
			else if (bTruncated && OutLines.Num() > 0)
			{
				OutLines.Last() = ExoUI::Ellipsize(OutLines.Last() + TEXT("…"), SizePx, bBold, MaxW);
			}
		}

		uint8 KindBit(EExoVehiclePart P)
		{
			return P == EExoVehiclePart::Wheel ? 1 : (P == EExoVehiclePart::Track ? 2 : 0);
		}

		EExoVehiclePart PartOfKind(uint8 KindBitMask)
		{
			return KindBitMask == 1 ? EExoVehiclePart::Wheel : (KindBitMask == 2 ? EExoVehiclePart::Track : EExoVehiclePart::None);
		}

		FString SectionLabel(EFieldSection Section)
		{
			switch (Section)
			{
			case EFieldSection::Chassis:  return EXOLOC("ХОДОВАЯ", "CHASSIS");
			case EFieldSection::Drive:    return EXOLOC("ПРИВОД", "DRIVETRAIN");
			case EFieldSection::Steering: return EXOLOC("РУЛЕНИЕ", "STEERING");
			case EFieldSection::Extra:
			default:                      return EXOLOC("ДОПОЛНИТЕЛЬНО", "ADDITIONAL");
			}
		}
	}

	// ================================================================================================================ pure helpers
	bool IsDiscreteField(EExoVehicleField Field, int32& OutMaxIndex)
	{
		OutMaxIndex = 0;
		float Mn = 0.f, Mx = 0.f, St = 1.f;
		ExoVeh::FieldRange(Field, Mn, Mx, St);
		const float Range = Mx - Mn;
		// discrete modes: integer step >= 1 on a small integer range (0..3 modes, 0..1 toggles); continuous fields use 0.05..5 steps
		if (St >= 0.999f && Range >= 0.5f && Range <= 3.5f && FMath::Abs(Range - FMath::RoundToFloat(Range)) < 0.01f)
		{
			OutMaxIndex = FMath::RoundToInt(Mx);
			return true;
		}
		return false;
	}

	void GetFieldRange(EExoVehicleField Field, float& OutMin, float& OutMax, float& OutStep)
	{
		ExoVeh::FieldRange(Field, OutMin, OutMax, OutStep);
		if (!(OutMax > OutMin) || OutStep <= 0.f)
		{
			// unknown / not-yet-configured field: safe neutral slider range so the row still renders and works
			OutMin = 0.f;
			OutMax = 1.f;
			OutStep = 0.05f;
		}
	}

	float SnapFieldValue(EExoVehicleField Field, float Raw, bool bFine)
	{
		int32 MaxIdx = 0;
		if (IsDiscreteField(Field, MaxIdx))
		{
			return ExoVeh::ClampFieldValue(Field, FMath::RoundToFloat(Raw));
		}
		float Mn = 0.f, Mx = 1.f, St = 0.05f;
		GetFieldRange(Field, Mn, Mx, St);
		const float Step = bFine ? FMath::Max(St / 5.f, (Mx - Mn) / 1000.f) : St;
		const float Clamped = FMath::Clamp(Raw, Mn, Mx);
		const float K = FMath::RoundToFloat((Clamped - Mn) / Step);
		return ExoVeh::ClampFieldValue(Field, Mn + K * Step);
	}

	EFieldSection SectionOfField(EExoVehicleField Field)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness:
		case EExoVehicleField::Nonlinearity:
		case EExoVehicleField::RideHeight:
		case EExoVehicleField::TirePressure:
		case EExoVehicleField::Grip:
			return EFieldSection::Chassis;
		case EExoVehicleField::MaxSpeedKmh:
		case EExoVehicleField::DrivePowerKW:
		case EExoVehicleField::DriveMode:
			return EFieldSection::Drive;
		case EExoVehicleField::SteerMode:
		case EExoVehicleField::MaxSteerDeg:
		case EExoVehicleField::TrackSteerStrength:
		case EExoVehicleField::TrackPivotSteer:
		case EExoVehicleField::TrackSteerMode:
			return EFieldSection::Steering;
		default:
			// every field appended to the backend enum after the Stage 5.8 set lands in «Дополнительно»
			return EFieldSection::Extra;
		}
	}

	FString FieldLabelSafe(EExoVehicleField Field)
	{
		const bool bRu = IsRu();
		FString L = ExoVeh::FieldLabel(Field, bRu);
		if (L.IsEmpty())
		{
			L = ExoVeh::FieldLabel(Field, !bRu);
		}
		if (L.IsEmpty())
		{
			if (bRu)
			{
				L = FString::Printf(TEXT("Параметр #%d"), (int32)Field);
			}
			else
			{
				L = FString::Printf(TEXT("Parameter #%d"), (int32)Field);
			}
		}
		return L;
	}

	FString FieldHint(EExoVehicleField Field)
	{
		switch (Field)
		{
		case EExoVehicleField::Stiffness:
			return EXOLOC("Жёсткость пружин: выше — меньше крен, но жёстче удары.", "Spring firmness: higher = less body roll, harsher impacts.");
		case EExoVehicleField::Nonlinearity:
			return EXOLOC("Прогрессивность: чем выше, тем резче растёт жёсткость к полному сжатию.", "Progressive rate: higher = stiffness rises faster near full bump.");
		case EExoVehicleField::RideHeight:
			return EXOLOC("Клиренс: плюс — корпус выше, минус — ниже и устойчивее на скорости.", "Ride height: plus = higher chassis, minus = lower and more stable at speed.");
		case EExoVehicleField::TirePressure:
			return EXOLOC("Пятно контакта шины: выше — больше сцепления и меньше проскальзывания.", "Tire contact patch: higher = more grip and less wheel slip.");
		case EExoVehicleField::Grip:
			return EXOLOC("Сцепление гусеницы с грунтом: выше — больше тяги, меньше пробуксовки.", "Track grip: higher = more traction and less track slip.");
		case EExoVehicleField::MaxSpeedKmh:
			return EXOLOC("Ограничение максимальной скорости этого движителя.", "Speed limit of this unit.");
		case EExoVehicleField::DrivePowerKW:
			return EXOLOC("Макс. электрическая мощность привода; сумма по движителям идёт в «Макс. оценку».", "Max electric drive power; the sum over units feeds the «Est. max» figure.");
		case EExoVehicleField::DriveMode:
			return EXOLOC("Авто — все движители ведущие; Вперёд/Реверс — фиксированное направление; Откл — свободное колесо.", "Auto = all units drive; Forward/Reverse = fixed direction; Off = free wheel.");
		case EExoVehicleField::SteerMode:
			return EXOLOC("Авто — рулит передняя ось; Рулевое — всегда; Фиксир. — не рулит; Инверт. — обратный знак.", "Auto = front axle steers; Steer = always; Fixed = never; Inverted = reversed sign.");
		case EExoVehicleField::MaxSteerDeg:
			return EXOLOC("Максимальный угол поворота колеса: больше — меньше радиус разворота.", "Max wheel steer angle: higher = tighter turning radius.");
		case EExoVehicleField::TrackSteerStrength:
			return EXOLOC("Насколько сильно гусеницы различаются по скорости при повороте.", "How strongly track speeds differ while steering.");
		case EExoVehicleField::TrackPivotSteer:
			return EXOLOC("Разворот на месте: гусеницы крутятся навстречу друг другу без газа.", "Neutral pivot: tracks counter-rotate in place without throttle.");
		case EExoVehicleField::TrackSteerMode:
			return EXOLOC("Дифференциал — обычное руление; Разворот — только контрвращение; Инверт./Фиксир. — особые режимы.", "Differential = normal steering; Pivot = counter-rotation only; Inverted/Fixed = special modes.");
		case EExoVehicleField::SteerResponse:
			return EXOLOC("Скорость поворота колёс/гусениц: выше — руль отзывается быстрее и резче.", "Steering actuator speed: higher = the wheels/tracks steer faster and sharper.");
		case EExoVehicleField::BrakeStrength:
			return EXOLOC("Сила торможения: выше — тормоз эффективнее, но резче блокировка колёс.", "Brake force: higher = stronger braking, easier to lock the wheels.");
		case EExoVehicleField::AutoHold:
			return EXOLOC("Автозадержание: без газа и тормоза движители удерживают постройку на склоне.", "Auto hold: with no throttle and brake the units hold the structure on a slope.");
		case EExoVehicleField::SpeedSteerLimit:
			return EXOLOC("Зависимость руля от скорости: на скорости угол поворота автоматически меньше.", "Speed-sensitive steering: at high speed the steering angle is automatically reduced.");
		default:
			return EXOLOC("Дополнительный параметр ходовой (настройка движителя).", "Extra chassis parameter (unit tuning).");
		}
	}

	FString FormatFieldSafe(EExoVehicleField Field, const FExoVehicleSettings& Settings)
	{
		FString F = ExoVeh::FormatFieldValue(Field, Settings, IsRu());
		if (F.IsEmpty())
		{
			F = FString::Printf(TEXT("%.2f"), Settings.Get(Field));
		}
		return F;
	}

	FString ChipLabel(EExoVehicleField Field, int32 Value)
	{
		FExoVehicleSettings Tmp;
		Tmp.Set(Field, static_cast<float>(Value));
		FString F = ExoVeh::FormatFieldValue(Field, Tmp, IsRu());
		if (F.IsEmpty() || FMath::Abs(Tmp.Get(Field) - static_cast<float>(Value)) > 0.01f)
		{
			F = FString::Printf(TEXT("%d"), Value);
		}
		return F;
	}

	FString QuickFieldLabel(EExoVehicleField Field)
	{
		switch (Field)
		{
		case EExoVehicleField::MaxSpeedKmh:        return EXOLOC("Макс. скорость", "Max speed");
		case EExoVehicleField::DrivePowerKW:       return EXOLOC("Мощность", "Power");
		case EExoVehicleField::TirePressure:       return EXOLOC("Давление шин", "Tire pressure");
		case EExoVehicleField::Grip:               return EXOLOC("Сцепление", "Grip");
		case EExoVehicleField::MaxSteerDeg:        return EXOLOC("Угол руля", "Steer angle");
		case EExoVehicleField::TrackSteerStrength: return EXOLOC("Сила поворота", "Steer strength");
		default:                                   return FieldLabelSafe(Field);
		}
	}

	int32 PresetTargetMask(EPreset Preset)
	{
		switch (Preset)
		{
		case EPreset::Agile: return 1;
		case EPreset::Tank:  return 2;
		case EPreset::Standard:
		case EPreset::Fast:
		case EPreset::Offroad:
		default:             return 3;
		}
	}

	FString PresetLabel(EPreset Preset)
	{
		switch (Preset)
		{
		case EPreset::Standard: return EXOLOC("Стандарт", "Standard");
		case EPreset::Fast:     return EXOLOC("Быстрый", "Fast");
		case EPreset::Offroad:  return EXOLOC("Внедорожник", "Off-road");
		case EPreset::Agile:    return EXOLOC("Маневренный", "Agile");
		case EPreset::Tank:     return EXOLOC("Тягач", "Tank");
		default:                return FString();
		}
	}

	// ================================================================================================================ Stage 6.0: joint helpers
	namespace
	{
		// Discrete joint enums are stored in FExoJointSettings as uint8 / int32 / bool / float depending on the backend;
		// these templates keep JointGetField / JointSetField compiling for any of those representations.
		template <typename T> FORCEINLINE float JointToFloat(const T& V) { return static_cast<float>(V); }
		FORCEINLINE void JointFromFloat(uint8& Dst, float V) { Dst = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(V), 0, 255)); }
		FORCEINLINE void JointFromFloat(int32& Dst, float V) { Dst = FMath::RoundToInt(V); }
		FORCEINLINE void JointFromFloat(int8& Dst, float V) { Dst = static_cast<int8>(FMath::RoundToInt(V)); }
		FORCEINLINE void JointFromFloat(bool& Dst, float V) { Dst = V >= 0.5f; }
		FORCEINLINE void JointFromFloat(float& Dst, float V) { Dst = V; }
		FORCEINLINE void JointFromFloat(double& Dst, float V) { Dst = V; }
	}

	bool JointFieldIsDiscrete(ExoJoints::EExoJointField Field)
	{
		switch (Field)
		{
		case ExoJoints::EExoJointField::Mode:
		case ExoJoints::EExoJointField::Axis:
		case ExoJoints::EExoJointField::SteerActuator:
			return true;
		default:
			return ExoJoints::IsDiscreteField(Field);
		}
	}

	FString JointKindLabel(ExoJoints::EExoJointKind Kind)
	{
		switch (Kind)
		{
		case ExoJoints::EExoJointKind::Rotor:  return EXOLOC("Ротор", "Rotor");
		case ExoJoints::EExoJointKind::Piston: return EXOLOC("Поршень", "Piston");
		case ExoJoints::EExoJointKind::Hinge:  return EXOLOC("Шарнир", "Hinge");
		default:                               return EXOLOC("Механизм", "Mechanism");
		}
	}

	FString JointFieldLabelSafe(ExoJoints::EExoJointField Field)
	{
		const bool bRu = IsRu();
		FString L = ExoJoints::FieldLabel(Field, bRu);
		if (L.IsEmpty())
		{
			L = ExoJoints::FieldLabel(Field, !bRu);
		}
		if (L.IsEmpty())
		{
			L = bRu ? FString::Printf(TEXT("Параметр #%d"), static_cast<int32>(Field)) : FString::Printf(TEXT("Parameter #%d"), static_cast<int32>(Field));
		}
		return L;
	}

	FString JointFieldHint(ExoJoints::EExoJointField Field, ExoJoints::EExoJointKind Kind)
	{
		switch (Field)
		{
		case ExoJoints::EExoJointField::Mode:
			return EXOLOC("Вращение — ротор крутится с заданной скоростью; Угол — поворачивается к целевому углу.", "Spin = rotor holds the target speed; Angle = turns to the target angle.");
		case ExoJoints::EExoJointField::TargetSpeedDegS:
			return EXOLOC("Целевая скорость вращения: минус — в обратную сторону. 360°/с ≈ 60 об/мин.", "Target spin speed: negative = reverse. 360 deg/s ≈ 60 RPM.");
		case ExoJoints::EExoJointField::AccelDegS2:
			return EXOLOC("Ускорение разгона и торможения ротора.", "Rotor acceleration and braking rate.");
		case ExoJoints::EExoJointField::TargetAngleDeg:
			return (Kind == ExoJoints::EExoJointKind::Hinge)
				? EXOLOC("Угол поворота шарнира относительно нейтрали (0°).", "Hinge angle relative to neutral (0°).")
				: EXOLOC("Целевой угол поворота ротора в режиме «Угол».", "Target rotor angle in Angle mode.");
		case ExoJoints::EExoJointField::SpeedDegS:
			return EXOLOC("Скорость поворота шарнира к целевому углу.", "Hinge slew speed toward the target angle.");
		case ExoJoints::EExoJointField::Axis:
			return EXOLOC("Ось вращения шарнира в системе координат блока: X — вперёд, Y — вправо, Z — вверх.", "Hinge rotation axis in block space: X forward, Y right, Z up.");
		case ExoJoints::EExoJointField::MaxExtensionCm:
			return EXOLOC("Максимальный ход штока поршня.", "Maximum piston stroke.");
		case ExoJoints::EExoJointField::TargetExtensionCm:
			return EXOLOC("Целевое выдвижение штока (0 — втянут, макс. — выдвинут).", "Target rod extension (0 = retracted, max = extended).");
		case ExoJoints::EExoJointField::ExtendSpeedCmS:
			return EXOLOC("Скорость выдвижения и втягивания штока.", "Rod extend / retract speed.");
		case ExoJoints::EExoJointField::SteerActuator:
			return EXOLOC("Рулевой шарнир: A/D в кресле пилота поворачивают его вместе с колёсами.", "Steering hinge: A/D in the pilot seat turn it together with the wheels.");
		case ExoJoints::EExoJointField::SteerMaxDeg:
			return EXOLOC("Максимальный угол поворота рулевого шарнира.", "Maximum steering angle of the actuator hinge.");
		default:
			return EXOLOC("Параметр механизма.", "Mechanism parameter.");
		}
	}

	void GetJointFieldRange(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, float& OutMin, float& OutMax, float& OutStep)
	{
		OutMin = 0.f; OutMax = 1.f; OutStep = 0.05f;
		ExoJoints::FieldRange(Field, OutMin, OutMax, OutStep);
		// backend reports the rotor range (-3600..3600) for TargetAngleDeg; a hinge is limited to +-90 deg (ExoJoints::ClampField)
		if (Kind == ExoJoints::EExoJointKind::Hinge && Field == ExoJoints::EExoJointField::TargetAngleDeg)
		{
			OutMin = ExoJoints::MinHingeAngleDeg;
			OutMax = ExoJoints::MaxHingeAngleDeg;
			if (OutStep <= 0.f || OutStep > 5.f) { OutStep = 1.f; }
		}
		if (!(OutMax > OutMin) || OutStep <= 0.f || !FMath::IsFinite(OutMax) || !FMath::IsFinite(OutMin))
		{
			// safe neutral fallbacks per field so the row still renders and works with an older backend
			switch (Field)
			{
			case ExoJoints::EExoJointField::Mode:               OutMin = 0.f; OutMax = 1.f; OutStep = 1.f; break;
			case ExoJoints::EExoJointField::Axis:               OutMin = 0.f; OutMax = 2.f; OutStep = 1.f; break;
			case ExoJoints::EExoJointField::SteerActuator:      OutMin = 0.f; OutMax = 1.f; OutStep = 1.f; break;
			case ExoJoints::EExoJointField::TargetSpeedDegS:    OutMin = -360.f; OutMax = 360.f; OutStep = 10.f; break;
			case ExoJoints::EExoJointField::AccelDegS2:         OutMin = 10.f; OutMax = 1440.f; OutStep = 10.f; break;
			case ExoJoints::EExoJointField::TargetAngleDeg:     OutMin = (Kind == ExoJoints::EExoJointKind::Hinge) ? -90.f : -180.f; OutMax = (Kind == ExoJoints::EExoJointKind::Hinge) ? 90.f : 180.f; OutStep = 1.f; break;
			case ExoJoints::EExoJointField::SpeedDegS:          OutMin = 5.f; OutMax = 360.f; OutStep = 5.f; break;
			case ExoJoints::EExoJointField::MaxExtensionCm:     OutMin = 5.f; OutMax = 600.f; OutStep = 5.f; break;
			case ExoJoints::EExoJointField::TargetExtensionCm:  OutMin = 0.f; OutMax = 600.f; OutStep = 5.f; break;
			case ExoJoints::EExoJointField::ExtendSpeedCmS:     OutMin = 1.f; OutMax = 200.f; OutStep = 5.f; break;
			case ExoJoints::EExoJointField::SteerMaxDeg:        OutMin = 10.f; OutMax = 60.f; OutStep = 1.f; break;
			default: break;
			}
			if (!(OutMax > OutMin) || OutStep <= 0.f)
			{
				// truly unknown field id: neutral 0..1 slider so the row still renders
				OutMin = 0.f; OutMax = 1.f; OutStep = 0.05f;
			}
		}
	}

	float JointGetField(const ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field)
	{
		switch (Field)
		{
		case ExoJoints::EExoJointField::Mode:              return JointToFloat(Settings.Mode);
		case ExoJoints::EExoJointField::TargetSpeedDegS:   return JointToFloat(Settings.TargetSpeedDegS);
		case ExoJoints::EExoJointField::AccelDegS2:        return JointToFloat(Settings.AccelDegS2);
		case ExoJoints::EExoJointField::TargetAngleDeg:    return JointToFloat(Settings.TargetAngleDeg);
		case ExoJoints::EExoJointField::SpeedDegS:         return JointToFloat(Settings.SpeedDegS);
		case ExoJoints::EExoJointField::Axis:              return JointToFloat(Settings.Axis);
		case ExoJoints::EExoJointField::MaxExtensionCm:    return JointToFloat(Settings.MaxExtensionCm);
		case ExoJoints::EExoJointField::TargetExtensionCm: return JointToFloat(Settings.TargetExtensionCm);
		case ExoJoints::EExoJointField::ExtendSpeedCmS:    return JointToFloat(Settings.ExtendSpeedCmS);
		case ExoJoints::EExoJointField::SteerActuator:     return JointToFloat(Settings.SteerActuator);
		case ExoJoints::EExoJointField::SteerMaxDeg:       return JointToFloat(Settings.SteerMaxDeg);
		default:                                           return 0.f;
		}
	}

	void JointSetField(ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field, float Value)
	{
		switch (Field)
		{
		case ExoJoints::EExoJointField::Mode:              JointFromFloat(Settings.Mode, Value); break;
		case ExoJoints::EExoJointField::TargetSpeedDegS:   JointFromFloat(Settings.TargetSpeedDegS, Value); break;
		case ExoJoints::EExoJointField::AccelDegS2:        JointFromFloat(Settings.AccelDegS2, Value); break;
		case ExoJoints::EExoJointField::TargetAngleDeg:    JointFromFloat(Settings.TargetAngleDeg, Value); break;
		case ExoJoints::EExoJointField::SpeedDegS:         JointFromFloat(Settings.SpeedDegS, Value); break;
		case ExoJoints::EExoJointField::Axis:              JointFromFloat(Settings.Axis, Value); break;
		case ExoJoints::EExoJointField::MaxExtensionCm:    JointFromFloat(Settings.MaxExtensionCm, Value); break;
		case ExoJoints::EExoJointField::TargetExtensionCm: JointFromFloat(Settings.TargetExtensionCm, Value); break;
		case ExoJoints::EExoJointField::ExtendSpeedCmS:    JointFromFloat(Settings.ExtendSpeedCmS, Value); break;
		case ExoJoints::EExoJointField::SteerActuator:     JointFromFloat(Settings.SteerActuator, Value); break;
		case ExoJoints::EExoJointField::SteerMaxDeg:       JointFromFloat(Settings.SteerMaxDeg, Value); break;
		default: break;
		}
	}

	float SnapJointValue(ExoJoints::EExoJointKind Kind, const ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field, float Raw, bool bFine)
	{
		if (!FMath::IsFinite(Raw))
		{
			Raw = 0.f;
		}
		float Mn = 0.f, Mx = 1.f, St = 0.05f;
		GetJointFieldRange(Kind, Field, Mn, Mx, St);
		if (JointFieldIsDiscrete(Field))
		{
			return ExoJoints::ClampField(Field, FMath::RoundToFloat(FMath::Clamp(Raw, Mn, Mx)), Settings);
		}
		const float Step = bFine ? FMath::Min(St, FMath::Max(St / 5.f, (Mx - Mn) / 1000.f)) : St;
		const float Clamped = FMath::Clamp(Raw, Mn, Mx);
		const float K = FMath::RoundToFloat((Clamped - Mn) / Step);
		return ExoJoints::ClampField(Field, FMath::Clamp(Mn + K * Step, Mn, Mx), Settings);
	}

	FString FormatJointField(ExoJoints::EExoJointKind Kind, const ExoJoints::FExoJointSettings& Settings, ExoJoints::EExoJointField Field)
	{
		FString F = ExoJoints::FormatValue(Field, Settings, IsRu());
		if (F.IsEmpty())
		{
			const float V = JointGetField(Settings, Field);
			F = JointFieldIsDiscrete(Field) ? FString::Printf(TEXT("%d"), FMath::RoundToInt(V)) : FString::Printf(TEXT("%.1f"), V);
		}
		return F;
	}

	FString JointChipLabel(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, int32 Value)
	{
		switch (Field)
		{
		case ExoJoints::EExoJointField::Mode:
			return Value == 0 ? EXOLOC("Вращение", "Spin") : EXOLOC("Угол", "Angle");
		case ExoJoints::EExoJointField::Axis:
			return Value == 0 ? FString(TEXT("X")) : (Value == 1 ? FString(TEXT("Y")) : FString(TEXT("Z")));
		case ExoJoints::EExoJointField::SteerActuator:
			return Value != 0 ? EXOLOC("Рулевой", "Steering") : EXOLOC("Выкл", "Off");
		default:
			break;
		}
		ExoJoints::FExoJointSettings Tmp;
		ExoJoints::ApplyDefaultSettings(Kind, Tmp);
		JointSetField(Tmp, Field, static_cast<float>(Value));
		FString F = ExoJoints::FormatValue(Field, Tmp, IsRu());
		if (F.IsEmpty())
		{
			F = FString::Printf(TEXT("%d"), Value);
		}
		return F;
	}

	void GetJointFields(ExoJoints::EExoJointKind Kind, TArray<ExoJoints::EExoJointField>& OutFields)
	{
		OutFields.Reset();
		switch (Kind)
		{
		case ExoJoints::EExoJointKind::Rotor:
			OutFields = { ExoJoints::EExoJointField::Mode, ExoJoints::EExoJointField::TargetSpeedDegS, ExoJoints::EExoJointField::AccelDegS2, ExoJoints::EExoJointField::TargetAngleDeg };
			break;
		case ExoJoints::EExoJointKind::Hinge:
			OutFields = { ExoJoints::EExoJointField::Axis, ExoJoints::EExoJointField::TargetAngleDeg, ExoJoints::EExoJointField::SpeedDegS, ExoJoints::EExoJointField::SteerActuator, ExoJoints::EExoJointField::SteerMaxDeg };
			break;
		case ExoJoints::EExoJointKind::Piston:
			OutFields = { ExoJoints::EExoJointField::TargetExtensionCm, ExoJoints::EExoJointField::ExtendSpeedCmS, ExoJoints::EExoJointField::MaxExtensionCm };
			break;
		default:
			break;
		}
	}

	float JointFieldDefault(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field)
	{
		ExoJoints::FExoJointSettings D;
		ExoJoints::ApplyDefaultSettings(Kind, D);
		return JointGetField(D, Field);
	}

	void FJointSender::Send(UExoUISubsystem* UI, AExoPlayerController* PC, UExoConstructionSubsystem* Con, int32 StructureId, ExoJoints::EExoJointKind Kind, int32 Block, ExoJoints::EExoJointField Field, float Value, bool bThrottle)
	{
		if (!Con || Block < 0)
		{
			return;
		}
		Value = SnapJointValue(Kind, ExoJoints::FExoJointSettings(), Field, Value, false);
		const double Now = FPlatformTime::Seconds();
		for (FEntry& E : LastSent)
		{
			if (E.Block != Block || E.Field != Field)
			{
				continue;
			}
			if (FMath::Abs(Value - E.Value) < 0.004f)
			{
				Pending.RemoveAll([Block, Field](const FEntry& Q) { return Q.Block == Block && Q.Field == Field; });
				return;
			}
			if (bThrottle && (Now - E.Time) < 0.08)
			{
				for (FEntry& Q : Pending)
				{
					if (Q.Block == Block && Q.Field == Field)
					{
						Q.Value = Value;
						return;
					}
				}
				FEntry Q;
				Q.Block = Block;
				Q.Field = Field;
				Q.Value = Value;
				Pending.Add(Q);
				return;
			}
			break;
		}
		Con->RequestSetJointField(StructureId, Block, Field, Value);
		Pending.RemoveAll([Block, Field](const FEntry& Q) { return Q.Block == Block && Q.Field == Field; });
		bool bFound = false;
		for (FEntry& E : LastSent)
		{
			if (E.Block == Block && E.Field == Field)
			{
				E.Value = Value;
				E.Time = Now;
				bFound = true;
				break;
			}
		}
		if (!bFound)
		{
			if (LastSent.Num() >= 128)
			{
				LastSent.RemoveAt(0, 64);
			}
			FEntry E;
			E.Block = Block;
			E.Field = Field;
			E.Value = Value;
			E.Time = Now;
			LastSent.Add(E);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetJointField request struct=%d block=%d field=%d value=%.3f."), StructureId, Block, static_cast<int32>(Field), Value);
	}

	void FJointSender::Flush(UExoUISubsystem* UI, AExoPlayerController* PC, UExoConstructionSubsystem* Con, int32 StructureId)
	{
		if (Pending.Num() == 0 || !Con)
		{
			return;
		}
		const double Now = FPlatformTime::Seconds();
		TArray<FEntry> Due;
		for (int32 i = Pending.Num() - 1; i >= 0; --i)
		{
			const FEntry& Q = Pending[i];
			bool bDue = true;
			for (const FEntry& E : LastSent)
			{
				if (E.Block == Q.Block && E.Field == Q.Field)
				{
					bDue = (Now - E.Time) >= 0.08;
					break;
				}
			}
			if (bDue)
			{
				Due.Add(Q);
				Pending.RemoveAt(i);
			}
		}
		for (const FEntry& Q : Due)
		{
			Con->RequestSetJointField(StructureId, Q.Block, Q.Field, Q.Value);
			for (FEntry& E : LastSent)
			{
				if (E.Block == Q.Block && E.Field == Q.Field)
				{
					E.Value = Q.Value;
					E.Time = Now;
					break;
				}
			}
		}
	}

	namespace
	{
		struct FPresetBuilder
		{
			FExoVehicleSettings Base;
			FExoVehicleSettings T;
			EExoVehiclePart Part = EExoVehiclePart::None;

			void Init(const FExoBlockDef& Def)
			{
				Part = Def.VehiclePart;
				ExoVeh::ApplyDefaultSettings(Def, Base);
				T = Base;
			}
			bool Can(EExoVehicleField F) const
			{
				return static_cast<int32>(F) >= 0 && static_cast<int32>(F) < static_cast<int32>(EExoVehicleField::Count) && ExoVeh::IsFieldApplicable(Part, F);
			}
			void Abs(EExoVehicleField F, float V) { if (Can(F)) { T.Set(F, V); } }
			void Mul(EExoVehicleField F, float K) { if (Can(F)) { T.Set(F, Base.Get(F) * K); } }
			void Add(EExoVehicleField F, float D) { if (Can(F)) { T.Set(F, Base.Get(F) + D); } }
		};
	}

	int32 BuildPreset(EPreset Preset, EExoVehiclePart Part, const FExoBlockDef& Def, TArray<FFieldValue>& OutValues, FExoVehicleSettings* OutTarget)
	{
		OutValues.Reset();
		if (OutTarget)
		{
			*OutTarget = FExoVehicleSettings();
		}
		if (Part != EExoVehiclePart::Wheel && Part != EExoVehiclePart::Track)
		{
			return 0;
		}
		if ((PresetTargetMask(Preset) & KindBit(Part)) == 0)
		{
			return 0;
		}
		FPresetBuilder B;
		B.Init(Def);
		const bool bRu = IsRu();
		(void)bRu;
		if (Preset == EPreset::Standard)
		{
			for (int32 f = 0; f < static_cast<int32>(EExoVehicleField::Count); ++f)
			{
				const EExoVehicleField Field = static_cast<EExoVehicleField>(f);
				if (!ExoVeh::IsFieldApplicable(Part, Field))
				{
					continue;
				}
				FFieldValue FV;
				FV.Field = Field;
				FV.Value = B.Base.Get(Field);
				OutValues.Add(FV);
			}
			if (OutTarget)
			{
				*OutTarget = B.Base;
			}
			return OutValues.Num();
		}
		switch (Preset)
		{
		case EPreset::Fast:
			// speed + power, slightly firmer and lower suspension for stability
			B.Mul(EExoVehicleField::MaxSpeedKmh, 1.45f);
			B.Mul(EExoVehicleField::DrivePowerKW, 1.75f);
			B.Mul(EExoVehicleField::Stiffness, 1.25f);
			B.Abs(EExoVehicleField::Nonlinearity, 0.30f);
			B.Abs(EExoVehicleField::RideHeight, -0.20f);
			B.Abs(EExoVehicleField::TirePressure, 1.05f);
			B.Abs(EExoVehicleField::Grip, 1.00f);
			B.Abs(EExoVehicleField::MaxSteerDeg, 26.f);
			B.Abs(EExoVehicleField::TrackSteerStrength, 1.05f);
			B.Abs(EExoVehicleField::DriveMode, 0.f);
			B.Abs(EExoVehicleField::SteerMode, 0.f);
			B.Abs(EExoVehicleField::TrackPivotSteer, 1.f);
			B.Abs(EExoVehicleField::TrackSteerMode, 0.f);
			break;
		case EPreset::Offroad:
			// clearance + soft progressive springs + grip, lower top speed
			B.Add(EExoVehicleField::RideHeight, 0.40f);
			B.Mul(EExoVehicleField::Stiffness, 0.80f);
			B.Abs(EExoVehicleField::Nonlinearity, 0.75f);
			B.Abs(EExoVehicleField::TirePressure, 0.85f);
			B.Abs(EExoVehicleField::Grip, 1.40f);
			B.Mul(EExoVehicleField::MaxSpeedKmh, 0.75f);
			B.Mul(EExoVehicleField::DrivePowerKW, 1.35f);
			B.Abs(EExoVehicleField::MaxSteerDeg, 38.f);
			B.Abs(EExoVehicleField::TrackSteerStrength, 1.40f);
			B.Abs(EExoVehicleField::DriveMode, 0.f);
			B.Abs(EExoVehicleField::SteerMode, 0.f);
			B.Abs(EExoVehicleField::TrackPivotSteer, 1.f);
			B.Abs(EExoVehicleField::TrackSteerMode, 0.f);
			break;
		case EPreset::Agile:
			// wheels only: large steering angle, agile chassis
			B.Abs(EExoVehicleField::MaxSteerDeg, 42.f);
			B.Abs(EExoVehicleField::SteerMode, 0.f);
			B.Abs(EExoVehicleField::DriveMode, 0.f);
			B.Mul(EExoVehicleField::MaxSpeedKmh, 0.85f);
			B.Mul(EExoVehicleField::DrivePowerKW, 1.10f);
			B.Mul(EExoVehicleField::Stiffness, 1.05f);
			B.Abs(EExoVehicleField::RideHeight, -0.10f);
			B.Abs(EExoVehicleField::TirePressure, 1.10f);
			B.Abs(EExoVehicleField::Nonlinearity, 0.40f);
			break;
		case EPreset::Tank:
			// tracks only: strong differential steering, pivot on, high grip
			B.Abs(EExoVehicleField::TrackSteerStrength, 1.60f);
			B.Abs(EExoVehicleField::TrackPivotSteer, 1.f);
			B.Abs(EExoVehicleField::TrackSteerMode, 0.f);
			B.Abs(EExoVehicleField::DriveMode, 0.f);
			B.Abs(EExoVehicleField::Grip, 1.45f);
			B.Mul(EExoVehicleField::Stiffness, 1.20f);
			B.Add(EExoVehicleField::RideHeight, 0.10f);
			B.Abs(EExoVehicleField::Nonlinearity, 0.50f);
			B.Mul(EExoVehicleField::MaxSpeedKmh, 0.85f);
			B.Mul(EExoVehicleField::DrivePowerKW, 1.45f);
			break;
		case EPreset::Standard:
		default:
			break;
		}
		for (int32 f = 0; f < static_cast<int32>(EExoVehicleField::Count); ++f)
		{
			const EExoVehicleField Field = static_cast<EExoVehicleField>(f);
			if (!ExoVeh::IsFieldApplicable(Part, Field))
			{
				continue;
			}
			float V = B.T.Get(Field);
			if (FMath::Abs(V - B.Base.Get(Field)) < 0.002f)
			{
				continue; // unchanged from the block default
			}
			int32 MaxIdx = 0;
			V = IsDiscreteField(Field, MaxIdx) ? ExoVeh::ClampFieldValue(Field, FMath::RoundToFloat(V)) : SnapFieldValue(Field, V, false);
			B.T.Set(Field, V);
			FFieldValue FV;
			FV.Field = Field;
			FV.Value = V;
			OutValues.Add(FV);
		}
		if (OutTarget)
		{
			*OutTarget = B.T;
		}
		return OutValues.Num();
	}

	int32 RunSelfTests(TArray<FString>& OutFailures)
	{
		int32 Checks = 0;
		auto Check = [&OutFailures, &Checks](bool bCond, const TCHAR* Name)
		{
			++Checks;
			if (!bCond)
			{
				OutFailures.Add(FString(Name));
			}
		};
		auto RangeOf = [](EExoVehicleField F, float& Mn, float& Mx)
		{
			float St = 0.f;
			GetFieldRange(F, Mn, Mx, St);
		};
		// --- discrete detection
		int32 MaxIdx = 0;
		Check(IsDiscreteField(EExoVehicleField::DriveMode, MaxIdx) && MaxIdx == 3, TEXT("vehpanel: DriveMode discrete 0..3"));
		Check(IsDiscreteField(EExoVehicleField::SteerMode, MaxIdx) && MaxIdx == 3, TEXT("vehpanel: SteerMode discrete 0..3"));
		Check(IsDiscreteField(EExoVehicleField::TrackSteerMode, MaxIdx) && MaxIdx == 3, TEXT("vehpanel: TrackSteerMode discrete 0..3"));
		Check(IsDiscreteField(EExoVehicleField::TrackPivotSteer, MaxIdx) && MaxIdx == 1, TEXT("vehpanel: TrackPivotSteer discrete 0..1"));
		Check(!IsDiscreteField(EExoVehicleField::Stiffness, MaxIdx), TEXT("vehpanel: Stiffness is continuous"));
		Check(!IsDiscreteField(EExoVehicleField::MaxSpeedKmh, MaxIdx), TEXT("vehpanel: MaxSpeedKmh is continuous"));
		Check(!IsDiscreteField(EExoVehicleField::MaxSteerDeg, MaxIdx), TEXT("vehpanel: MaxSteerDeg is continuous"));
		// --- Stage 5.9 appended backend fields (auto-detected without per-field UI code)
		Check(IsDiscreteField(EExoVehicleField::AutoHold, MaxIdx) && MaxIdx == 1, TEXT("vehpanel: AutoHold auto-detected as a 0..1 toggle"));
		Check(IsDiscreteField(EExoVehicleField::SpeedSteerLimit, MaxIdx) && MaxIdx == 1, TEXT("vehpanel: SpeedSteerLimit auto-detected as a 0..1 toggle"));
		Check(!IsDiscreteField(EExoVehicleField::SteerResponse, MaxIdx), TEXT("vehpanel: SteerResponse is continuous"));
		Check(!IsDiscreteField(EExoVehicleField::BrakeStrength, MaxIdx), TEXT("vehpanel: BrakeStrength is continuous"));
		Check(SectionOfField(EExoVehicleField::SteerResponse) == EFieldSection::Extra && SectionOfField(EExoVehicleField::AutoHold) == EFieldSection::Extra, TEXT("vehpanel: appended fields land in the Extra section"));
		Check(!FieldLabelSafe(EExoVehicleField::AutoHold).IsEmpty() && !ChipLabel(EExoVehicleField::AutoHold, 1).IsEmpty() && ChipLabel(EExoVehicleField::AutoHold, 0) != ChipLabel(EExoVehicleField::AutoHold, 1), TEXT("vehpanel: AutoHold label and toggle chip captions from the backend"));
		// --- snapping
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::Stiffness, 1.03f), 1.05f, 0.0005f), TEXT("vehpanel: Snap stiffness 1.03 -> 1.05"));
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::Stiffness, 99.f), 3.0f, 0.0005f), TEXT("vehpanel: Snap stiffness clamps to 3.0"));
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::Stiffness, -5.f), 0.3f, 0.0005f), TEXT("vehpanel: Snap stiffness clamps to 0.3"));
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::DriveMode, 1.6f), 2.0f, 0.0005f), TEXT("vehpanel: Snap DriveMode 1.6 -> 2"));
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::MaxSpeedKmh, 47.f), 45.f, 0.0005f), TEXT("vehpanel: Snap speed 47 -> 45"));
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::MaxSpeedKmh, 47.f, true), 47.f, 0.0005f), TEXT("vehpanel: fine snap speed 47 stays 47 (step 5 / 5 = 1)"));
		Check(FMath::IsNearlyEqual(SnapFieldValue(EExoVehicleField::DrivePowerKW, 1.37f, true), 1.35f, 0.0005f), TEXT("vehpanel: fine snap power 1.37 -> 1.35 (step 0.25 / 5 = 0.05)"));
		// --- range fallback for unknown ids
		{
			float Mn = 0.f, Mx = 0.f, St = 0.f;
			const EExoVehicleField Unknown = static_cast<EExoVehicleField>(200);
			GetFieldRange(Unknown, Mn, Mx, St);
			Check(Mx > Mn && St > 0.f, TEXT("vehpanel: unknown field range falls back to a usable range"));
			Check(!IsDiscreteField(Unknown, MaxIdx), TEXT("vehpanel: unknown field with fallback range is continuous"));
			Check(!FieldLabelSafe(Unknown).IsEmpty(), TEXT("vehpanel: unknown field label fallback is non-empty"));
			FExoVehicleSettings Tmp;
			Tmp.Set(Unknown, 0.5f);
			Check(!FormatFieldSafe(Unknown, Tmp).IsEmpty(), TEXT("vehpanel: unknown field format fallback is non-empty"));
			Check(SectionOfField(Unknown) == EFieldSection::Extra, TEXT("vehpanel: unknown field goes to the Extra section"));
		}
		// --- sections
		Check(SectionOfField(EExoVehicleField::Stiffness) == EFieldSection::Chassis, TEXT("vehpanel: Stiffness -> Chassis"));
		Check(SectionOfField(EExoVehicleField::TirePressure) == EFieldSection::Chassis, TEXT("vehpanel: TirePressure -> Chassis"));
		Check(SectionOfField(EExoVehicleField::DrivePowerKW) == EFieldSection::Drive, TEXT("vehpanel: DrivePowerKW -> Drive"));
		Check(SectionOfField(EExoVehicleField::MaxSteerDeg) == EFieldSection::Steering, TEXT("vehpanel: MaxSteerDeg -> Steering"));
		Check(SectionOfField(EExoVehicleField::TrackSteerStrength) == EFieldSection::Steering, TEXT("vehpanel: TrackSteerStrength -> Steering"));
		// --- chip / field labels
		Check(!ChipLabel(EExoVehicleField::DriveMode, 0).IsEmpty() && ChipLabel(EExoVehicleField::DriveMode, 0) != ChipLabel(EExoVehicleField::DriveMode, 1), TEXT("vehpanel: DriveMode chip labels differ"));
		Check(!ChipLabel(EExoVehicleField::TrackPivotSteer, 1).IsEmpty(), TEXT("vehpanel: TrackPivotSteer chip label non-empty"));
		Check(!FieldLabelSafe(EExoVehicleField::Stiffness).IsEmpty(), TEXT("vehpanel: Stiffness label non-empty"));
		Check(!FieldHint(EExoVehicleField::Grip).IsEmpty(), TEXT("vehpanel: Grip hint non-empty"));
		// --- presets (use synthetic block defs so the test does not depend on registry init)
		{
			FExoBlockDef Wheel3;
			Wheel3.Id = FName(TEXT("test_wheel_3x3"));
			Wheel3.VehiclePart = EExoVehiclePart::Wheel;
			Wheel3.VehicleSizeBlocks = 3;
			Wheel3.VehicleWidthBlocks = 1;
			FExoBlockDef Track9;
			Track9.Id = FName(TEXT("test_track_2x9"));
			Track9.VehiclePart = EExoVehiclePart::Track;
			Track9.VehicleSizeBlocks = 9;
			Track9.VehicleWidthBlocks = 2;

			// Standard: all applicable fields at their defaults
			TArray<FFieldValue> Vals;
			const int32 NWheelFields = BuildPreset(EPreset::Standard, EExoVehiclePart::Wheel, Wheel3, Vals);
			Check(NWheelFields >= 9, TEXT("vehpanel: Standard preset emits all applicable wheel fields"));
			FExoVehicleSettings DefW;
			ExoVeh::ApplyDefaultSettings(Wheel3, DefW);
			bool bStdOk = true;
			TArray<EExoVehicleField> Seen;
			for (const FFieldValue& FV : Vals)
			{
				if (!ExoVeh::IsFieldApplicable(EExoVehiclePart::Wheel, FV.Field) || !FMath::IsNearlyEqual(FV.Value, DefW.Get(FV.Field), 0.0005f)) { bStdOk = false; }
				Seen.AddUnique(FV.Field);
			}
			Check(bStdOk && Seen.Num() == Vals.Num(), TEXT("vehpanel: Standard preset values equal defaults and are unique/applicable"));

			// Standard on tracks: includes Grip, excludes wheel-only fields
			const int32 NTrackFields = BuildPreset(EPreset::Standard, EExoVehiclePart::Track, Track9, Vals);
			bool bTrackStd = NTrackFields >= 7;
			for (const FFieldValue& FV : Vals)
			{
				if (FV.Field == EExoVehicleField::TirePressure || FV.Field == EExoVehicleField::SteerMode || FV.Field == EExoVehicleField::MaxSteerDeg) { bTrackStd = false; }
			}
			Check(bTrackStd, TEXT("vehpanel: Standard preset on tracks excludes TirePressure/SteerMode/MaxSteerDeg"));

			// Fast wheels: speed 55*1.45=79.75 -> 80, power 2.0*1.75=3.5, ride -0.2, all in range
			FExoVehicleSettings Tgt;
			BuildPreset(EPreset::Fast, EExoVehiclePart::Wheel, Wheel3, Vals, &Tgt);
			Check(FMath::IsNearlyEqual(Tgt.MaxSpeedKmh, 80.f, 0.01f), TEXT("vehpanel: Fast preset wheel 3x3 speed -> 80 km/h"));
			Check(FMath::IsNearlyEqual(Tgt.DrivePowerKW, 3.5f, 0.01f), TEXT("vehpanel: Fast preset wheel 3x3 power -> 3.5 kW"));
			Check(FMath::IsNearlyEqual(Tgt.RideHeightBlocks, -0.2f, 0.01f), TEXT("vehpanel: Fast preset ride height -0.2"));
			bool bRangeOk = Vals.Num() > 0;
			for (const FFieldValue& FV : Vals)
			{
				float Mn = 0.f, Mx = 1.f, St = 0.05f;
				GetFieldRange(FV.Field, Mn, Mx, St);
				if (FV.Value < Mn - 0.001f || FV.Value > Mx + 0.001f || !ExoVeh::IsFieldApplicable(EExoVehiclePart::Wheel, FV.Field)) { bRangeOk = false; }
			}
			Check(bRangeOk, TEXT("vehpanel: Fast preset values are in range and applicable"));

			// Offroad: ride +0.4, power 1.35x, speed 0.75x, tire pressure on wheels / grip on tracks
			BuildPreset(EPreset::Offroad, EExoVehiclePart::Wheel, Wheel3, Vals, &Tgt);
			Check(FMath::IsNearlyEqual(Tgt.RideHeightBlocks, 0.4f, 0.01f) && FMath::IsNearlyEqual(Tgt.DrivePowerKW, 2.75f, 0.01f) && FMath::IsNearlyEqual(Tgt.MaxSpeedKmh, 40.f, 0.01f), TEXT("vehpanel: Offroad wheel preset ride +0.4 / power 2.75 / speed 40"));
			BuildPreset(EPreset::Offroad, EExoVehiclePart::Track, Track9, Vals, &Tgt);
			Check(FMath::IsNearlyEqual(Tgt.Grip, 1.4f, 0.01f) && FMath::IsNearlyEqual(Tgt.TrackSteerStrength, 1.4f, 0.01f), TEXT("vehpanel: Offroad track preset grip 1.4 / steer strength 1.4"));

			// Agile: wheels only; Tank: tracks only
			Check(BuildPreset(EPreset::Agile, EExoVehiclePart::Wheel, Wheel3, Vals, &Tgt) > 0 && FMath::IsNearlyEqual(Tgt.MaxSteerDeg, 42.f, 0.01f), TEXT("vehpanel: Agile wheel preset emits values with steer 42"));
			Check(BuildPreset(EPreset::Agile, EExoVehiclePart::Track, Track9, Vals, &Tgt) == 0 && Vals.Num() == 0, TEXT("vehpanel: Agile preset skips tracks"));
			Check(BuildPreset(EPreset::Tank, EExoVehiclePart::Track, Track9, Vals, &Tgt) > 0 && FMath::IsNearlyEqual(Tgt.TrackSteerStrength, 1.6f, 0.01f) && Tgt.TrackPivotSteer == 1 && FMath::IsNearlyEqual(Tgt.Grip, 1.45f, 0.01f), TEXT("vehpanel: Tank track preset steer 1.6 / pivot on / grip 1.45"));
			Check(BuildPreset(EPreset::Tank, EExoVehiclePart::Wheel, Wheel3, Vals, &Tgt) == 0 && Vals.Num() == 0, TEXT("vehpanel: Tank preset skips wheels"));

			// target masks
			Check(PresetTargetMask(EPreset::Standard) == 3 && PresetTargetMask(EPreset::Fast) == 3 && PresetTargetMask(EPreset::Offroad) == 3 && PresetTargetMask(EPreset::Agile) == 1 && PresetTargetMask(EPreset::Tank) == 2, TEXT("vehpanel: preset target masks"));
			// non-vehicle part gives nothing
			FExoBlockDef Plain;
			Plain.VehiclePart = EExoVehiclePart::None;
			Check(BuildPreset(EPreset::Fast, EExoVehiclePart::None, Plain, Vals) == 0, TEXT("vehpanel: non-vehicle def emits no preset values"));
		}

		// --- Stage 6.0 (Agent PANEL-3D): 3D projection / picking / steering helpers (ExoStructure3DView.cpp)
		Checks += ExoView3D::RunSelfTests(OutFailures);

		// --- Stage 6.0: joint field helpers (labels, ranges, snapping, chips, defaults, round-trip)
		{
			using ExoJoints::EExoJointField;
			using ExoJoints::EExoJointKind;
			Check(!JointKindLabel(EExoJointKind::Rotor).IsEmpty() && JointKindLabel(EExoJointKind::Rotor) != JointKindLabel(EExoJointKind::Hinge) && JointKindLabel(EExoJointKind::Piston) != JointKindLabel(EExoJointKind::Hinge), TEXT("mech: joint kind labels differ (rotor / piston / hinge)"));
			TArray<EExoJointField> Fields;
			GetJointFields(EExoJointKind::Rotor, Fields);
			Check(Fields.Num() == 4 && Fields.Contains(EExoJointField::TargetSpeedDegS) && Fields.Contains(EExoJointField::TargetAngleDeg), TEXT("mech: rotor exposes Mode / target speed / accel / target angle"));
			GetJointFields(EExoJointKind::Hinge, Fields);
			Check(Fields.Num() == 5 && Fields.Contains(EExoJointField::SteerActuator) && Fields.Contains(EExoJointField::SteerMaxDeg), TEXT("mech: hinge exposes axis / angle / speed / steer actuator / steer max"));
			GetJointFields(EExoJointKind::Piston, Fields);
			Check(Fields.Num() == 3 && Fields.Contains(EExoJointField::TargetExtensionCm) && Fields.Contains(EExoJointField::MaxExtensionCm), TEXT("mech: piston exposes target / speed / max extension"));
			Check(JointFieldIsDiscrete(EExoJointField::Mode) && JointFieldIsDiscrete(EExoJointField::Axis) && JointFieldIsDiscrete(EExoJointField::SteerActuator), TEXT("mech: Mode / Axis / SteerActuator are discrete"));
			Check(!JointFieldIsDiscrete(EExoJointField::TargetAngleDeg) && !JointFieldIsDiscrete(EExoJointField::SteerMaxDeg) && !JointFieldIsDiscrete(EExoJointField::TargetExtensionCm), TEXT("mech: angle / steer max / extension are continuous"));
			float Mn = 0.f, Mx = 0.f, St = 0.f;
			GetJointFieldRange(EExoJointKind::Hinge, EExoJointField::SteerMaxDeg, Mn, Mx, St);
			Check(Mx > Mn && St > 0.f && Mn <= 10.001f && Mx >= 59.999f, TEXT("mech: SteerMaxDeg range covers 10..60"));
			GetJointFieldRange(EExoJointKind::Rotor, EExoJointField::TargetSpeedDegS, Mn, Mx, St);
			Check(Mn <= -359.f && Mx >= 359.f, TEXT("mech: rotor target speed range covers -360..360"));
			ExoJoints::FExoJointSettings S;
			ExoJoints::ApplyDefaultSettings(EExoJointKind::Hinge, S);
			const float Ang = SnapJointValue(EExoJointKind::Hinge, S, EExoJointField::TargetAngleDeg, 999.f, false);
			Check(Ang <= 90.001f && Ang >= 0.f, TEXT("mech: SnapJointValue clamps hinge target angle to its range"));
			const float SteerMax = SnapJointValue(EExoJointKind::Hinge, S, EExoJointField::SteerMaxDeg, 999.f, false);
			Check(SteerMax <= 60.001f && SteerMax >= 10.f - 0.001f, TEXT("mech: SnapJointValue clamps SteerMaxDeg into 10..60"));
			Check(FMath::IsNearlyEqual(SnapJointValue(EExoJointKind::Rotor, S, EExoJointField::Mode, 1.4f, false), 1.f, 0.001f), TEXT("mech: discrete Mode 1.4 snaps to 1"));
			Check(JointChipLabel(EExoJointKind::Hinge, EExoJointField::Axis, 0) == TEXT("X") && JointChipLabel(EExoJointKind::Hinge, EExoJointField::Axis, 2) == TEXT("Z"), TEXT("mech: axis chips are X / Y / Z"));
			Check(JointChipLabel(EExoJointKind::Hinge, EExoJointField::SteerActuator, 0) != JointChipLabel(EExoJointKind::Hinge, EExoJointField::SteerActuator, 1), TEXT("mech: steering actuator toggle chips differ"));
			Check(JointChipLabel(EExoJointKind::Rotor, EExoJointField::Mode, 0) != JointChipLabel(EExoJointKind::Rotor, EExoJointField::Mode, 1), TEXT("mech: rotor mode chips differ (spin / angle)"));
			{
				JointSetField(S, EExoJointField::TargetAngleDeg, 37.f);
				JointSetField(S, EExoJointField::SteerActuator, 1.f);
				JointSetField(S, EExoJointField::SteerMaxDeg, 42.f);
				Check(FMath::IsNearlyEqual(JointGetField(S, EExoJointField::TargetAngleDeg), 37.f, 0.001f) && JointGetField(S, EExoJointField::SteerActuator) >= 0.5f && FMath::IsNearlyEqual(JointGetField(S, EExoJointField::SteerMaxDeg), 42.f, 0.001f), TEXT("mech: JointSetField / JointGetField round-trip"));
				Check(ExoView3D::IsSteerActuator(S), TEXT("mech: sensor helper sees the hinge as a steering actuator after SteerActuator = 1"));
				Check(!FormatJointField(EExoJointKind::Hinge, S, EExoJointField::SteerMaxDeg).IsEmpty(), TEXT("mech: FormatJointField is non-empty"));
				S.SteerActuator = 0;
				Check(!ExoView3D::IsSteerActuator(S), TEXT("mech: SteerActuator = 0 turns the actuator off"));
			}
			Check(FMath::IsFinite(JointFieldDefault(EExoJointKind::Piston, EExoJointField::MaxExtensionCm)) && JointFieldDefault(EExoJointKind::Hinge, EExoJointField::TargetAngleDeg) == 0.f, TEXT("mech: defaults are finite and hinge default angle is 0"));
			Check(!JointFieldLabelSafe(EExoJointField::TargetExtensionCm).IsEmpty() && !JointFieldHint(EExoJointField::SteerActuator, EExoJointKind::Hinge).IsEmpty() && !JointFieldHint(EExoJointField::Axis, EExoJointKind::Hinge).IsEmpty(), TEXT("mech: joint labels and hints are non-empty"));
			const EExoJointField Unknown = static_cast<EExoJointField>(200);
			GetJointFieldRange(EExoJointKind::Rotor, Unknown, Mn, Mx, St);
			Check(Mx > Mn && St > 0.f && !JointFieldLabelSafe(Unknown).IsEmpty(), TEXT("mech: unknown joint field falls back to a usable range and label"));
		}
		return Checks;
	}

	// ================================================================================================================ FVehiclePanel: send path
	FVehiclePanel::FVehiclePanel()
	{
	}

	void FVehiclePanel::SetContext(UExoUISubsystem* InUI, AExoPlayerController* InPC, UExoConstructionSubsystem* InCon)
	{
		UI = InUI;
		PC = InPC;
		Con = InCon;
	}

	int32 FVehiclePanel::StructureId() const
	{
		const UExoUISubsystem* U = UI.Get();
		return U ? U->GetActivePanelStructureId() : 0;
	}

	void FVehiclePanel::OnPanelOpened()
	{
		SelectedBlock = -3;
		Scroll = 0.f;
		CancelDrag();
		LastClickTime = -10.0;
		LastSent.Reset();
		Pending.Reset();
		// Stage 6.0: fresh 3D view + joint selection on every open
		SelectedJoint = INDEX_NONE;
		ExoView3D::ResetCamera(Cam3D);
		Scene3D = ExoView3D::FScene();
		JLastClickTime = -10.0;
		JSender.Reset();
	}

	void FVehiclePanel::CancelDrag()
	{
		bDragActive = false;
		bScrollDrag = false;
		bOrbitActive = false;
		bOrbitMoved = false;
		bJDragActive = false;
		JDragBlock = INDEX_NONE;
		DragBlock = INDEX_NONE;
		DragKindMask = 0;
	}

	const FVehiclePanel::FSendEntry* FVehiclePanel::FindLastSent(int32 Block, EExoVehicleField Field) const
	{
		for (const FSendEntry& E : LastSent)
		{
			if (E.Block == Block && E.Field == Field)
			{
				return &E;
			}
		}
		return nullptr;
	}

	void FVehiclePanel::SendValue(int32 Block, EExoVehicleField Field, float Value, bool bThrottle)
	{
		int32 MaxIdx = 0;
		if (IsDiscreteField(Field, MaxIdx))
		{
			Value = ExoVeh::ClampFieldValue(Field, FMath::RoundToFloat(Value));
		}
		else
		{
			float Mn = 0.f, Mx = 1.f, St = 0.05f;
			GetFieldRange(Field, Mn, Mx, St);
			Value = ExoVeh::ClampFieldValue(Field, FMath::Clamp(Value, Mn, Mx));
		}
		const double Now = FPlatformTime::Seconds();
		for (FSendEntry& E : LastSent)
		{
			if (E.Block != Block || E.Field != Field)
			{
				continue;
			}
			if (FMath::Abs(Value - E.Value) < 0.004f)
			{
				// same value already requested: drop any pending duplicate
				Pending.RemoveAll([Block, Field](const FSendEntry& Q) { return Q.Block == Block && Q.Field == Field; });
				return;
			}
			if (bThrottle && (Now - E.Time) < 0.08)
			{
				// inside the throttle window: remember only the newest value for this (block, field)
				for (FSendEntry& Q : Pending)
				{
					if (Q.Block == Block && Q.Field == Field)
					{
						Q.Value = Value;
						return;
					}
				}
				FSendEntry Q;
				Q.Block = Block;
				Q.Field = Field;
				Q.Value = Value;
				Pending.Add(Q);
				return;
			}
			break;
		}
		AExoPlayerController* P = PC.Get();
		UExoConstructionSubsystem* C = Con.Get();
		if (!P || !C)
		{
			return;
		}
		FExoConRequest Req;
		Req.Type = static_cast<uint8>(EExoConRequestType::SetVehicleSettings);
		Req.A = StructureId();
		Req.B = Block;
		Req.C = static_cast<int32>(Field);
		Req.FloatA = Value;
		C->SendRequest(P, Req);
		Pending.RemoveAll([Block, Field](const FSendEntry& Q) { return Q.Block == Block && Q.Field == Field; });
		bool bFound = false;
		for (FSendEntry& E : LastSent)
		{
			if (E.Block == Block && E.Field == Field)
			{
				E.Value = Value;
				E.Time = Now;
				bFound = true;
				break;
			}
		}
		if (!bFound)
		{
			if (LastSent.Num() >= 128)
			{
				LastSent.RemoveAt(0, 64);
			}
			FSendEntry E;
			E.Block = Block;
			E.Field = Field;
			E.Value = Value;
			E.Time = Now;
			LastSent.Add(E);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: SetVehicleSettings request struct=%d block=%d field=%d value=%.3f."), Req.A, Block, Req.C, Value);
	}

	void FVehiclePanel::FlushPendingDue()
	{
		if (Pending.Num() == 0)
		{
			return;
		}
		const double Now = FPlatformTime::Seconds();
		TArray<FSendEntry> Due;
		for (int32 i = Pending.Num() - 1; i >= 0; --i)
		{
			const FSendEntry& Q = Pending[i];
			const FSendEntry* Last = FindLastSent(Q.Block, Q.Field);
			if (!Last || (Now - Last->Time) >= 0.08)
			{
				Due.Add(Pending[i]);
				Pending.RemoveAt(i);
			}
		}
		for (const FSendEntry& Q : Due)
		{
			SendValue(Q.Block, Q.Field, Q.Value, false);
		}
	}

	void FVehiclePanel::Tick(const FExoStructure& Struct)
	{
		(void)Struct;
		FlushPendingDue();
		JSender.Flush(UI.Get(), PC.Get(), Con.Get(), StructureId());
	}

	// ---- Stage 6.0: joint quick card send / drag helpers ----
	void FVehiclePanel::SendJoint(int32 Block, ExoJoints::EExoJointField Field, float Value, bool bThrottle)
	{
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		ExoJoints::FExoJointSettings Settings;
		if (const UExoConstructionSubsystem* C = Con.Get())
		{
			if (const TSharedPtr<FExoStructure> SP = C->FindStructure(StructureId()))
			{
				if (SP->Blocks.IsValidIndex(Block))
				{
					if (const FExoBlockDef* Def = ExoBlocks::Find(SP->Blocks[Block].DefId))
					{
						Kind = ExoJoints::KindForFamily(Def->Family);
					}
					Settings = SP->Blocks[Block].Joint;
				}
			}
		}
		Value = SnapJointValue(Kind, Settings, Field, Value, false);
		JSender.Send(UI.Get(), PC.Get(), Con.Get(), StructureId(), Kind, Block, Field, Value, bThrottle);
	}

	bool FVehiclePanel::IsJointFieldDragging(const FJointSliderVis& Sl, float& OutValue) const
	{
		if (bJDragActive && JDragBlock == Sl.Block && JDragField == Sl.Field)
		{
			OutValue = JDragValue;
			return true;
		}
		OutValue = Sl.CurValue;
		return false;
	}

	void FVehiclePanel::BeginJointDrag(const FJointSliderVis& Sl)
	{
		bDragActive = false;
		bScrollDrag = false;
		bJDragActive = true;
		JDragBlock = Sl.Block;
		JDragField = Sl.Field;
		JDragTrackX = Sl.Track.X;
		JDragTrackW = FMath::Max(1.f, Sl.Track.W);
		JDragMin = Sl.Min;
		JDragMax = Sl.Max;
		JDragValue = Sl.CurValue;
	}

	void FVehiclePanel::ApplyJointDragAt(const FExoStructure& S, const FVector2D& P, bool bThrottle, bool bFine)
	{
		if (!bJDragActive)
		{
			return;
		}
		const float Frac = FMath::Clamp((static_cast<float>(P.X) - JDragTrackX) / JDragTrackW, 0.f, 1.f);
		const float Raw = JDragMin + Frac * (JDragMax - JDragMin);
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		ExoJoints::FExoJointSettings Settings;
		if (S.Blocks.IsValidIndex(JDragBlock))
		{
			if (const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[JDragBlock].DefId))
			{
				Kind = ExoJoints::KindForFamily(Def->Family);
			}
			Settings = S.Blocks[JDragBlock].Joint;
		}
		const float V = SnapJointValue(Kind, Settings, JDragField, Raw, bFine);
		JDragValue = V;
		JSender.Send(UI.Get(), PC.Get(), Con.Get(), StructureId(), Kind, JDragBlock, JDragField, V, bThrottle);
	}

	void FVehiclePanel::StepJointSlider(const FExoStructure& S, const FJointSliderVis& Sl, int32 Dir, bool bFine)
	{
		const float Step = bFine ? FMath::Min(Sl.Step, FMath::Max(Sl.Step / 5.f, (Sl.Max - Sl.Min) / 1000.f)) : Sl.Step;
		ExoJoints::EExoJointKind Kind = ExoJoints::EExoJointKind::None;
		ExoJoints::FExoJointSettings Settings;
		if (S.Blocks.IsValidIndex(Sl.Block))
		{
			if (const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[Sl.Block].DefId))
			{
				Kind = ExoJoints::KindForFamily(Def->Family);
			}
			Settings = S.Blocks[Sl.Block].Joint;
		}
		const float V = SnapJointValue(Kind, Settings, Sl.Field, Sl.CurValue + static_cast<float>(Dir) * Step, bFine);
		SendJoint(Sl.Block, Sl.Field, V, false);
	}

	void FVehiclePanel::JointAction(const FExoStructure& S, const FJointBtnVis& Btn)
	{
		if (!S.Blocks.IsValidIndex(Btn.Block) || !Btn.bEnabled)
		{
			return;
		}
		const FExoBlockInstance& B = S.Blocks[Btn.Block];
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		const ExoJoints::EExoJointKind Kind = Def ? ExoJoints::KindForFamily(Def->Family) : ExoJoints::EExoJointKind::None;
		ExoJoints::FExoJointSettings St = B.Joint;
		switch (Btn.Action)
		{
		case 1: // piston extend
			SendJoint(Btn.Block, ExoJoints::EExoJointField::TargetExtensionCm, JointGetField(St, ExoJoints::EExoJointField::MaxExtensionCm), false);
			break;
		case 2: // piston retract
			SendJoint(Btn.Block, ExoJoints::EExoJointField::TargetExtensionCm, 0.f, false);
			break;
		case 3: // piston stop: hold the current extension
			SendJoint(Btn.Block, ExoJoints::EExoJointField::TargetExtensionCm, B.JointState.ExtensionCm, false);
			break;
		case 4: // rotor stop: target speed 0 and hold the current angle
			SendJoint(Btn.Block, ExoJoints::EExoJointField::TargetSpeedDegS, 0.f, false);
			SendJoint(Btn.Block, ExoJoints::EExoJointField::TargetAngleDeg, B.JointState.AngleDeg, false);
			break;
		case 5: // reset one field to the kind default
			SendJoint(Btn.Block, Btn.Field, JointFieldDefault(Kind, Btn.Field), false);
			break;
		default:
			break;
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: joint quick action struct=%d block=%d action=%d kind=%d."), StructureId(), Btn.Block, Btn.Action, static_cast<int32>(Kind));
	}

	void FVehiclePanel::DisableAllWheelSteering(const FExoStructure& S)
	{
		TArray<int32> Wheels;
		ExoView3D::CollectSteeringWheels(S, Wheels);
		for (int32 b : Wheels)
		{
			SendValue(b, EExoVehicleField::SteerMode, 2.f, false); // 2 = Fixed: the wheel no longer steers
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: disable wheel steering: SteerMode=Fixed sent for %d wheel block(s) of structure %d (actuator hinge block=%d)."),
			Wheels.Num(), StructureId(), ExoView3D::FindSteerActuatorBlock(S));
	}

	void FVehiclePanel::SelectFrom3DClick(const FExoStructure& S, const FVector2D& P)
	{
		const float Sc = FMath::Max(0.5f, L.Scale);
		const int32 Hit = ExoView3D::HitTestParts(Scene3D.Parts, P, 10.f * Sc);
		if (Hit == INDEX_NONE || !Scene3D.Parts.IsValidIndex(Hit))
		{
			// click on empty space: clear the joint selection (the wheel unit stays selected)
			if (SelectedJoint != INDEX_NONE)
			{
				SelectedJoint = INDEX_NONE;
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: selection cleared (click on empty space, parts=%d)"), Scene3D.Parts.Num());
			}
			return;
		}
		const ExoView3D::FPart2D& Part = Scene3D.Parts[Hit];
		if (!S.Blocks.IsValidIndex(Part.BlockIndex))
		{
			return;
		}
		if (ExoView3D::IsUnitKind(Part.Kind))
		{
			SelectedJoint = INDEX_NONE;
			SelectUnit(Part.BlockIndex, L.Units.Find(Part.BlockIndex));
			// bring the unit card header into view in the right column (below the quick presets card)
			Scroll = FMath::Clamp(L.QuickCard.H > 1.f ? (L.QuickCard.H - 4.f * L.Scale) : 0.f, 0.f, L.MaxScroll);
		}
		else if (ExoView3D::IsJointKind(Part.Kind))
		{
			SelectedJoint = Part.BlockIndex;
			if (L.Units.Num() == 0)
			{
				SelectedBlock = INDEX_NONE; // no units: nothing to show in the unit card
			}
		}
		else
		{
			// generic block / seat: clear the joint quick card, keep the wheel selection
			SelectedJoint = INDEX_NONE;
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: selected block=%d kind=%d -> unit=%d joint=%d (struct=%d)"),
			Part.BlockIndex, static_cast<int32>(Part.Kind), SelectedBlock, SelectedJoint, StructureId());
	}

	// ================================================================================================================ helpers
	float FVehiclePanel::DefaultOfField(const FExoStructure& S, int32 Block, EExoVehicleField Field)
	{
		if (!S.Blocks.IsValidIndex(Block))
		{
			return 0.f;
		}
		const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[Block].DefId);
		if (!Def)
		{
			return 0.f;
		}
		FExoVehicleSettings D;
		ExoVeh::ApplyDefaultSettings(*Def, D);
		return D.Get(Field);
	}

	void FVehiclePanel::ResetFieldToDefault(const FExoStructure& S, int32 Block, uint8 KindMask, EExoVehicleField Field)
	{
		if (Block != INDEX_NONE)
		{
			SendValue(Block, Field, DefaultOfField(S, Block, Field), false);
			return;
		}
		const EExoVehiclePart Part = PartOfKind(KindMask);
		for (int32 b : L.Units)
		{
			if (!S.Blocks.IsValidIndex(b))
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[b].DefId);
			if (!Def || KindBit(Def->VehiclePart) != KindMask || !ExoVeh::IsFieldApplicable(Part, Field))
			{
				continue;
			}
			SendValue(b, Field, DefaultOfField(S, b, Field), false);
		}
	}

	void FVehiclePanel::ApplyPreset(const FExoStructure& S, EPreset Preset)
	{
		const int32 Mask = PresetTargetMask(Preset);
		int32 Count = 0;
		for (int32 b : L.Units)
		{
			if (!S.Blocks.IsValidIndex(b))
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[b].DefId);
			if (!Def || (Mask & KindBit(Def->VehiclePart)) == 0)
			{
				continue;
			}
			TArray<FFieldValue> Vals;
			BuildPreset(Preset, Def->VehiclePart, *Def, Vals);
			for (const FFieldValue& FV : Vals)
			{
				SendValue(b, FV.Field, FV.Value, false);
			}
			++Count;
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: vehicle preset %d applied struct=%d units=%d."), static_cast<int32>(Preset), StructureId(), Count);
	}

	void FVehiclePanel::StepSlider(const FExoStructure& S, const FSliderVis& Sl, int32 Dir, bool bFine)
	{
		float Cur = Sl.CurValue;
		if (bDragActive && DragField == Sl.Field && ((Sl.bQuick && DragKindMask == Sl.KindMask) || (!Sl.bQuick && DragBlock == Sl.Block)))
		{
			Cur = DragValue;
		}
		const float Delta = Sl.Step * (bFine ? 0.2f : 1.f) * static_cast<float>(Dir > 0 ? 1 : -1);
		const float NewVal = SnapFieldValue(Sl.Field, Cur + Delta, bFine);
		if (Sl.bQuick)
		{
			const EExoVehiclePart Part = PartOfKind(Sl.KindMask);
			for (int32 b : L.Units)
			{
				if (!S.Blocks.IsValidIndex(b))
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[b].DefId);
				if (!Def || KindBit(Def->VehiclePart) != Sl.KindMask || !ExoVeh::IsFieldApplicable(Part, Sl.Field))
				{
					continue;
				}
				SendValue(b, Sl.Field, NewVal, false);
			}
		}
		else
		{
			SendValue(Sl.Block, Sl.Field, NewVal, false);
		}
	}

	void FVehiclePanel::SelectUnit(int32 Block, int32 UnitIdx)
	{
		if (SelectedBlock == Block)
		{
			return;
		}
		SelectedBlock = Block;
		Scroll = FMath::Min(Scroll, L.MaxScroll);
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement tab selected unit block=%d (#%d)."), Block, UnitIdx + 1);
	}

	bool FVehiclePanel::IsFieldDragging(const FSliderVis& Sl, float& OutValue) const
	{
		if (bDragActive && DragField == Sl.Field && ((Sl.bQuick && DragKindMask == Sl.KindMask) || (!Sl.bQuick && DragBlock == Sl.Block)))
		{
			OutValue = DragValue;
			return true;
		}
		return false;
	}

	void FVehiclePanel::BeginDrag(const FSliderVis& Sl)
	{
		bDragActive = true;
		bScrollDrag = false;
		DragBlock = Sl.bQuick ? INDEX_NONE : Sl.Block;
		DragKindMask = Sl.bQuick ? Sl.KindMask : 0;
		DragField = Sl.Field;
		DragTrackX = Sl.Track.X;
		DragTrackW = FMath::Max(1.f, Sl.Track.W);
		DragMin = Sl.Min;
		DragMax = Sl.Max;
		DragValue = Sl.CurValue;
	}

	void FVehiclePanel::ApplyDragAt(const FExoStructure& S, const FVector2D& P, bool bThrottle, bool bFine)
	{
		if (!bDragActive)
		{
			return;
		}
		const float Frac = FMath::Clamp((static_cast<float>(P.X) - DragTrackX) / FMath::Max(1.f, DragTrackW), 0.f, 1.f);
		const float Raw = DragMin + (DragMax - DragMin) * Frac;
		const float Val = SnapFieldValue(DragField, Raw, bFine);
		DragValue = Val;
		if (DragBlock != INDEX_NONE)
		{
			SendValue(DragBlock, DragField, Val, bThrottle);
			return;
		}
		// quick slider: edit every unit of the kind
		const EExoVehiclePart Part = PartOfKind(DragKindMask);
		for (int32 b : L.Units)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[b].DefId);
			if (!Def || KindBit(Def->VehiclePart) != DragKindMask || !ExoVeh::IsFieldApplicable(Part, DragField))
			{
				continue;
			}
			SendValue(b, DragField, Val, bThrottle);
		}
	}

	void FVehiclePanel::SetScrollFromBar(float Y)
	{
		const float Sc = L.Scale;
		const FRect& V = L.View;
		const float ContentH = V.H + L.MaxScroll;
		const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 30.f * Sc, V.H);
		const float Span = FMath::Max(1.f, V.H - ThumbH);
		const float Top = FMath::Clamp(Y - ScrollDragOffset, V.Y, V.Y + Span);
		Scroll = FMath::Clamp((Top - V.Y) / Span * L.MaxScroll, 0.f, L.MaxScroll);
	}

	void FVehiclePanel::ComputeRole(const FExoStructure& S, const TArray<int32>& Units, int32 Block, FString& OutPosition, FString& OutRole, int32& OutAxle, int32& OutSide)
	{
		OutPosition.Empty();
		OutRole.Empty();
		OutAxle = 0;
		OutSide = 0;
		if (!S.Blocks.IsValidIndex(Block))
		{
			return;
		}
		const FExoBlockInstance& B = S.Blocks[Block];
		const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
		if (!Def)
		{
			return;
		}
		FVector Fwd = S.Vehicle.ForwardLocal;
		Fwd.Z = 0.0;
		if (!Fwd.Normalize())
		{
			Fwd = FVector(1.0, 0.0, 0.0);
		}
		const FVector Left(-Fwd.Y, Fwd.X, 0.0);
		auto CenterOf = [&S](int32 Idx) -> FVector
		{
			const FExoBlockInstance& Blk = S.Blocks[Idx];
			const FExoBlockDef* D = ExoBlocks::Find(Blk.DefId);
			if (!D)
			{
				return FVector::ZeroVector;
			}
			const FVector Min = S.CellToLocalCm(Blk.Cell);
			const FIntVector Sz = (S.GridKind == 0) ? D->SizeCellsBig : D->SizeCellsSmall;
			const float CellCm = (S.GridKind == 0) ? 100.f : 25.f;
			return Min + FVector(static_cast<float>(Sz.X), static_cast<float>(Sz.Y), static_cast<float>(Sz.Z)) * (CellCm * 0.5f);
		};
		const FVector Ref = (S.Vehicle.SeatBlockIndex != INDEX_NONE && S.Blocks.IsValidIndex(S.Vehicle.SeatBlockIndex)) ? CenterOf(S.Vehicle.SeatBlockIndex) : FVector::ZeroVector;
		float MinL = 1.0e9f, MaxL = -1.0e9f;
		float LongSel = 0.f, LatSel = 0.f;
		for (int32 i = 0; i < Units.Num(); ++i)
		{
			const FVector C = CenterOf(Units[i]) - Ref;
			const float Lg = static_cast<float>(C.X * Fwd.X + C.Y * Fwd.Y);
			MinL = FMath::Min(MinL, Lg);
			MaxL = FMath::Max(MaxL, Lg);
			if (Units[i] == Block)
			{
				LongSel = Lg;
				LatSel = static_cast<float>(C.X * Left.X + C.Y * Left.Y);
			}
		}
		const float Span = MaxL - MinL;
		int32 Axle = 0; // +1 front, -1 rear, 0 center/middle
		if (Span >= 60.f)
		{
			if (LongSel >= MinL + 0.66f * Span)
			{
				Axle = 1;
			}
			else if (LongSel <= MinL + 0.34f * Span)
			{
				Axle = -1;
			}
		}
		const int32 Side = LatSel > 25.f ? 1 : (LatSel < -25.f ? -1 : 0);
		OutAxle = Axle;
		OutSide = Side;
		const bool bRu = IsRu();
		if (Def->VehiclePart == EExoVehiclePart::Wheel)
		{
			if (bRu)
			{
				if (Span < 60.f)
				{
					OutPosition = TEXT("По центру");
				}
				else
				{
					OutPosition = Axle > 0 ? TEXT("Переднее") : (Axle < 0 ? TEXT("Заднее") : TEXT("Среднее"));
					if (Side > 0) { OutPosition += TEXT(" левое"); }
					else if (Side < 0) { OutPosition += TEXT(" правое"); }
				}
			}
			else
			{
				if (Span < 60.f)
				{
					OutPosition = TEXT("Center");
				}
				else
				{
					OutPosition = Axle > 0 ? TEXT("Front") : (Axle < 0 ? TEXT("Rear") : TEXT("Middle"));
					OutPosition += Side > 0 ? TEXT(" left") : (Side < 0 ? TEXT(" right") : TEXT(" center"));
				}
			}
			const int32 Mode = FMath::Clamp<int32>(static_cast<int32>(B.Vehicle.SteerMode), 0, 3);
			if (bRu)
			{
				switch (Mode)
				{
				case 0:  OutRole = Axle > 0 ? TEXT("Рулевое (авто)") : TEXT("Ведомое (авто)"); break;
				case 1:  OutRole = TEXT("Рулевое"); break;
				case 2:  OutRole = TEXT("Фиксированное"); break;
				default: OutRole = TEXT("Инверсное"); break;
				}
			}
			else
			{
				switch (Mode)
				{
				case 0:  OutRole = Axle > 0 ? TEXT("Steering (auto)") : TEXT("Driven (auto)"); break;
				case 1:  OutRole = TEXT("Steering"); break;
				case 2:  OutRole = TEXT("Fixed"); break;
				default: OutRole = TEXT("Inverted"); break;
				}
			}
		}
		else
		{
			if (bRu)
			{
				OutPosition = Side > 0 ? TEXT("Левая гусеница") : (Side < 0 ? TEXT("Правая гусеница") : TEXT("Гусеница · центр"));
			}
			else
			{
				OutPosition = Side > 0 ? TEXT("Left track") : (Side < 0 ? TEXT("Right track") : TEXT("Center track"));
			}
			const int32 Mode = FMath::Clamp<int32>(static_cast<int32>(B.Vehicle.TrackSteerMode), 0, 3);
			if (bRu)
			{
				switch (Mode)
				{
				case 0:  OutRole = TEXT("Дифференциал"); break;
				case 1:  OutRole = TEXT("Разворот"); break;
				case 2:  OutRole = TEXT("Инверсное"); break;
				default: OutRole = TEXT("Фиксированное"); break;
				}
			}
			else
			{
				switch (Mode)
				{
				case 0:  OutRole = TEXT("Differential"); break;
				case 1:  OutRole = TEXT("Pivot"); break;
				case 2:  OutRole = TEXT("Inverted"); break;
				default: OutRole = TEXT("Fixed"); break;
				}
			}
		}
	}

	void FVehiclePanel::ComputePresetApplied(const FExoStructure& S, FPresetBtnVis& Btn) const
	{
		const int32 Mask = PresetTargetMask(Btn.Preset);
		int32 Matched = 0;
		bool bAll = true;
		for (int32 b : L.Units)
		{
			if (!S.Blocks.IsValidIndex(b))
			{
				continue;
			}
			const FExoBlockInstance& Blk = S.Blocks[b];
			const FExoBlockDef* Def = ExoBlocks::Find(Blk.DefId);
			if (!Def || (Mask & KindBit(Def->VehiclePart)) == 0)
			{
				continue;
			}
			TArray<FFieldValue> Vals;
			FExoVehicleSettings Target;
			BuildPreset(Btn.Preset, Def->VehiclePart, *Def, Vals, &Target);
			for (const FFieldValue& FV : Vals)
			{
				int32 MaxIdx = 0;
				const float Tol = IsDiscreteField(FV.Field, MaxIdx) ? 0.01f : 0.015f;
				if (FMath::Abs(Blk.Vehicle.Get(FV.Field) - Target.Get(FV.Field)) > Tol)
				{
					bAll = false;
					break;
				}
			}
			++Matched;
			if (!bAll)
			{
				break;
			}
		}
		Btn.bApplied = bAll && Matched > 0;
	}

	// ================================================================================================================ layout
	void FVehiclePanel::BuildLayout(const FExoStructure& S, const FRect& Content, float InScale, bool bInPilot)
	{
		ExoBlocks::EnsureInit();
		FLayout& O = L;
		O = FLayout();
		O.Scale = InScale;
		O.bPilot = bInPilot;
		O.bBuilt = true;
		O.Content = Content;
		const float Sc = InScale;
		const float CX = Content.X, CY = Content.Y, CW = Content.W, CB = Content.B();

		for (int32 i = 0; i < S.Blocks.Num(); ++i)
		{
			const FExoBlockInstance& B = S.Blocks[i];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (Def && B.IsComplete() && (Def->VehiclePart == EExoVehiclePart::Wheel || Def->VehiclePart == EExoVehiclePart::Track))
			{
				O.Units.Add(i);
			}
		}
		// Stage 6.0: left 3D projection column + right parameter column (below the shared full-width status card)
		O.StatusCard = FRect(CX, CY, CW, 116.f * Sc);
		const float ColGap = 12.f * Sc;
		const float LeftW = FMath::Clamp(CW * 0.42f, 340.f * Sc, 560.f * Sc);
		O.LeftCol = FRect(CX, O.StatusCard.B() + 8.f * Sc, LeftW, FMath::Max(140.f * Sc, CB - (O.StatusCard.B() + 8.f * Sc)));
		O.RightCol = FRect(CX + LeftW + ColGap, CY, FMath::Max(200.f * Sc, CW - LeftW - ColGap), CB - CY);
		O.bHasUnits = O.Units.Num() > 0;
		if (!O.bHasUnits)
		{
			SelectedBlock = -3;
			Scroll = 0.f;
			O.Selected = INDEX_NONE;
			O.Scroll = 0.f;
			// no wheels / tracks: the right column shows the friendly empty state, the 3D view + joint quick card still work
			O.View = FRect(O.RightCol.X, O.StatusCard.B() + 8.f * Sc, O.RightCol.W, FMath::Max(40.f * Sc, CB - (O.StatusCard.B() + 8.f * Sc)));
			Build3DLayout(S);
			return;
		}
		TArray<uint8> UnitKind;
		UnitKind.SetNum(O.Units.Num());
		for (int32 u = 0; u < O.Units.Num(); ++u)
		{
			const FExoBlockDef* Def = ExoBlocks::Find(S.Blocks[O.Units[u]].DefId);
			const uint8 K = KindBit(Def ? Def->VehiclePart : EExoVehiclePart::None);
			UnitKind[u] = K;
			if (K == 1) { ++O.NumWheels; }
			else if (K == 2) { ++O.NumTracks; }
		}
		if (SelectedBlock == -3)
		{
			SelectedBlock = O.Units[0];
		}
		if (SelectedBlock >= 0 && !O.Units.Contains(SelectedBlock))
		{
			SelectedBlock = O.Units[0];
		}
		O.Selected = SelectedBlock;
		O.bShowAll = (SelectedBlock == -1);

		// ================= status card (fixed, above both columns; rect set above)
		// ================= unit selector card (fixed, full width)
		const float SelY = O.StatusCard.B() + 8.f * Sc;
		{
			const float ChipH = 26.f * Sc, ChipGap = 5.f * Sc;
			float ChipX = CX + 12.f * Sc;
			const float ChipLeft = ChipX;
			const float ChipMaxX = CX + CW - 12.f * Sc;
			float RowCY = SelY + 26.f * Sc + 14.f * Sc;
			int32 Rows = 1;
			auto Place = [&](float W, FRect& OutR)
			{
				if (ChipX + W > ChipMaxX + 0.01f && ChipX > ChipLeft + 0.01f)
				{
					ChipX = ChipLeft;
					RowCY += ChipH + 5.f * Sc;
					++Rows;
				}
				OutR = FRect(ChipX, RowCY - ChipH * 0.5f, W, ChipH);
				ChipX += W + ChipGap;
			};
			{
				const FString Lbl = FString::Printf(TEXT("%s (%d)"), *EXOLOC("Все", "All"), O.Units.Num());
				FRect R;
				Place(static_cast<float>(ExoUI::MeasureText(Lbl, 11.f * Sc, true).X) + 26.f * Sc, R);
				FUnitChipVis C;
				C.Rect = R;
				C.Block = INDEX_NONE;
				C.UnitIdx = INDEX_NONE;
				C.Kind = 0;
				C.Label = Lbl;
				O.Chips.Add(C);
			}
			int32 NW = 0, NT = 0;
			for (int32 u = 0; u < O.Units.Num(); ++u)
			{
				FUnitChipVis C;
				C.Block = O.Units[u];
				C.UnitIdx = u;
				C.Kind = UnitKind[u];
				if (C.Kind == 1)
				{
					C.Ordinal = ++NW;
					C.Label = FString::Printf(TEXT("%s%d"), *EXOLOC("К", "W"), NW);
				}
				else
				{
					C.Ordinal = ++NT;
					C.Label = FString::Printf(TEXT("%s%d"), *EXOLOC("Г", "T"), NT);
				}
				const float TW = static_cast<float>(ExoUI::MeasureText(C.Label, 11.f * Sc, true).X);
				FRect R;
				Place(FMath::Max(26.f * Sc, TW) + 26.f * Sc, R);
				C.Rect = R;
				O.Chips.Add(C);
			}
			const float SelH = 26.f * Sc + static_cast<float>(Rows) * ChipH + static_cast<float>(Rows - 1) * 5.f * Sc + 10.f * Sc;
			O.SelectorCard = FRect(CX, SelY, CW, SelH);
		}

		// ================= scroll view (right column, below the unit selector)
		O.View = FRect(O.RightCol.X, O.SelectorCard.B() + 8.f * Sc, O.RightCol.W, FMath::Max(40.f * Sc, CB - (O.SelectorCard.B() + 8.f * Sc)));
		const float ItemX = O.View.X;
		const float ItemW = FMath::Max(200.f * Sc, O.View.W - 12.f * Sc);
		const float Pad = 14.f * Sc;
		const float InnerX = ItemX + Pad;
		const float InnerR = ItemX + ItemW - Pad;
		const float InnerW = InnerR - InnerX;
		float Y = O.View.Y;

		// ---------- quick card: presets + global quick sliders
		{
			const float QCY = Y;
			const float PresetRowY = Y + 10.f * Sc;
			const float BtnH = 28.f * Sc;
			const float CapW = static_cast<float>(ExoUI::MeasureText(EXOLOC("ПРЕСЕТЫ", "PRESETS"), 10.f * Sc, true).X);
			float BX = InnerX + CapW + 12.f * Sc;
			const EPreset AllPresets[5] = { EPreset::Standard, EPreset::Fast, EPreset::Offroad, EPreset::Agile, EPreset::Tank };
			for (EPreset P : AllPresets)
			{
				if (P == EPreset::Agile && O.NumWheels == 0) { continue; }
				if (P == EPreset::Tank && O.NumTracks == 0) { continue; }
				const FString Lbl = PresetLabel(P);
				const float BW = static_cast<float>(ExoUI::MeasureText(Lbl, 11.f * Sc, true).X) + 30.f * Sc;
				FPresetBtnVis Btn;
				Btn.Preset = P;
				Btn.Rect = FRect(BX, PresetRowY, BW, BtnH);
				ComputePresetApplied(S, Btn);
				O.Presets.Add(Btn);
				BX += BW + 6.f * Sc;
			}
			float QY = PresetRowY + BtnH + 10.f * Sc;
			const float TagW = 72.f * Sc;
			const float CellGap = 10.f * Sc;
			for (int32 Kind = 1; Kind <= 2; ++Kind)
			{
				if ((Kind == 1 && O.NumWheels == 0) || (Kind == 2 && O.NumTracks == 0))
				{
					continue;
				}
				EExoVehicleField QF[4];
				if (Kind == 1)
				{
					QF[0] = EExoVehicleField::MaxSpeedKmh;
					QF[1] = EExoVehicleField::DrivePowerKW;
					QF[2] = EExoVehicleField::TirePressure;
					QF[3] = EExoVehicleField::MaxSteerDeg;
				}
				else
				{
					QF[0] = EExoVehicleField::MaxSpeedKmh;
					QF[1] = EExoVehicleField::DrivePowerKW;
					QF[2] = EExoVehicleField::Grip;
					QF[3] = EExoVehicleField::TrackSteerStrength;
				}
				int32 FirstIdx = INDEX_NONE;
				for (int32 u = 0; u < O.Units.Num(); ++u)
				{
					if (UnitKind[u] == Kind)
					{
						FirstIdx = u;
						break;
					}
				}
				if (FirstIdx == INDEX_NONE)
				{
					continue;
				}
				const int32 FirstBlock = O.Units[FirstIdx];
				const FExoBlockDef* FirstDef = ExoBlocks::Find(S.Blocks[FirstBlock].DefId);
				if (!FirstDef)
				{
					continue;
				}
				FExoVehicleSettings FirstDefs;
				ExoVeh::ApplyDefaultSettings(*FirstDef, FirstDefs);
				const EExoVehiclePart Part = PartOfKind(static_cast<uint8>(Kind));
				const float AreaX = InnerX + TagW + 6.f * Sc;
				const float AreaW = InnerR - AreaX;
				const float CellW = FMath::Max(80.f * Sc, (AreaW - 3.f * CellGap) / 4.f);
				for (int32 qi = 0; qi < 4; ++qi)
				{
					const float CellX = AreaX + static_cast<float>(qi) * (CellW + CellGap);
					FSliderVis Sl;
					Sl.bQuick = true;
					Sl.KindMask = static_cast<uint8>(Kind);
					Sl.Field = QF[qi];
					Sl.Block = INDEX_NONE;
					Sl.Row = FRect(CellX, QY, CellW, 40.f * Sc);
					GetFieldRange(Sl.Field, Sl.Min, Sl.Max, Sl.Step);
					Sl.DefaultValue = FirstDefs.Get(Sl.Field);
					bool bAny = false;
					float V0 = 0.f;
					bool bMixed = false;
					for (int32 u = 0; u < O.Units.Num(); ++u)
					{
						if (UnitKind[u] != Kind || !ExoVeh::IsFieldApplicable(Part, Sl.Field))
						{
							continue;
						}
						const FExoBlockInstance& UB = S.Blocks[O.Units[u]];
						const float V = UB.Vehicle.Get(Sl.Field);
						if (!bAny)
						{
							V0 = V;
							Sl.Base = UB.Vehicle;
							bAny = true;
						}
						else if (FMath::Abs(V - V0) > 0.005f)
						{
							bMixed = true;
						}
					}
					Sl.CurValue = V0;
					Sl.bMixed = bMixed;
					Sl.bModified = FMath::Abs(V0 - Sl.DefaultValue) > 0.004f || bMixed;
					const float CY1 = QY + 27.f * Sc;
					const float BtnSz = 20.f * Sc;
					Sl.Minus = FRect(CellX, CY1 - BtnSz * 0.5f, BtnSz, BtnSz);
					Sl.Plus = FRect(CellX + CellW - BtnSz, CY1 - BtnSz * 0.5f, BtnSz, BtnSz);
					const float TrX = CellX + BtnSz + 6.f * Sc;
					const float TrW = FMath::Max(20.f * Sc, CellW - BtnSz * 2.f - 12.f * Sc);
					Sl.Track = FRect(TrX, CY1 - 5.f * Sc, TrW, 10.f * Sc);
					Sl.Hit = FRect(CellX, QY + 15.f * Sc, CellW, 26.f * Sc);
					Sl.ValueRight = CellX + CellW;
					O.Sliders.Add(Sl);
				}
				QY += 44.f * Sc;
			}
			Y = QY + 4.f * Sc;
			O.QuickCard = FRect(ItemX, QCY, ItemW, Y - QCY);
		}
		Y += 8.f * Sc;

		// ---------- unit card: all-units table or the selected unit's settings
		const float UCY = Y;
		O.UnitCard = FRect(ItemX, UCY, ItemW, 0.f);
		if (O.bShowAll)
		{
			O.TableRowH = 28.f * Sc;
			O.TableRowStride = 30.f * Sc;
			O.TableHeaderY = UCY + 10.f * Sc;
			float RY = O.TableHeaderY + 24.f * Sc;
			for (int32 u = 0; u < O.Units.Num(); ++u)
			{
				FTableRowVis Row;
				Row.Rect = FRect(InnerX, RY, InnerW, O.TableRowH);
				Row.Block = O.Units[u];
				O.TableRows.Add(Row);
				RY += O.TableRowStride;
			}
			Y = RY + 8.f * Sc;
		}
		else if (S.Blocks.IsValidIndex(SelectedBlock))
		{
			const FExoBlockInstance& SelB = S.Blocks[SelectedBlock];
			const FExoBlockDef* Def = ExoBlocks::Find(SelB.DefId);
			O.UnitHeaderH = 80.f * Sc;
			Y = UCY + O.UnitHeaderH;
			if (Def)
			{
				FExoVehicleSettings Defaults;
				ExoVeh::ApplyDefaultSettings(*Def, Defaults);
				const float ColAW = FMath::Clamp(ItemW * 0.285f, 230.f * Sc, 330.f * Sc);
				const float ColBX = InnerX + ColAW + 16.f * Sc;
				const float ColBR = InnerR;
				const float ColBW = FMath::Max(120.f * Sc, ColBR - ColBX);
				const float ResetSz = 24.f * Sc;
				for (int32 sec = 0; sec < static_cast<int32>(EFieldSection::Count); ++sec)
				{
					const EFieldSection Sec = static_cast<EFieldSection>(sec);
					TArray<EExoVehicleField> Fields;
					for (int32 f = 0; f < static_cast<int32>(EExoVehicleField::Count); ++f)
					{
						const EExoVehicleField Field = static_cast<EExoVehicleField>(f);
						if (ExoVeh::IsFieldApplicable(Def->VehiclePart, Field) && SectionOfField(Field) == Sec)
						{
							Fields.Add(Field);
						}
					}
					if (Fields.Num() == 0)
					{
						continue;
					}
					FSectionCaption Cap;
					Cap.Rect = FRect(InnerX, Y, InnerW, 26.f * Sc);
					Cap.Section = Sec;
					O.Captions.Add(Cap);
					Y += 26.f * Sc;
					for (EExoVehicleField Field : Fields)
					{
						int32 MaxIdx = 0;
						const float Live = SelB.Vehicle.Get(Field);
						const float DefVal = Defaults.Get(Field);
						const bool bMod = FMath::Abs(Live - DefVal) > 0.004f;
						if (IsDiscreteField(Field, MaxIdx))
						{
							const float RowH = 50.f * Sc;
							float Mn = 0.f, Mx = 3.f, St = 1.f;
							GetFieldRange(Field, Mn, Mx, St);
							const int32 MinIdx = FMath::RoundToInt(Mn);
							const float ChipH = 28.f * Sc;
							const float ChipCY = Y + RowH * 0.5f;
							FRowVis RV;
							RV.Row = FRect(InnerX, Y, InnerW, RowH);
							RV.LabelMaxW = ColAW;
							RV.CtrlX = ColBX;
							RV.RowCY = ChipCY;
							RV.bDiscrete = true;
							RV.Field = Field;
							O.Rows.Add(RV);
							if (bMod)
							{
								FResetVis R;
								R.Rect = FRect(ColBR - ResetSz, ChipCY - ResetSz * 0.5f, ResetSz, ResetSz);
								R.Block = SelectedBlock;
								R.Field = Field;
								R.bEnabled = true;
								O.Resets.Add(R);
							}
							float ChX = ColBX;
							const float ChMaxX = ColBR - (bMod ? ResetSz + 8.f * Sc : 0.f);
							const int32 CurIdx = FMath::RoundToInt(Live);
							for (int32 v = MinIdx; v <= MaxIdx; ++v)
							{
								const FString Lbl = ChipLabel(Field, v);
								const float ChipW = FMath::Max(46.f * Sc, static_cast<float>(ExoUI::MeasureText(Lbl, 11.f * Sc, true).X) + 24.f * Sc);
								if (ChX + ChipW > ChMaxX + 0.01f && ChX > ColBX + 0.01f)
								{
									break;
								}
								FChipVis Chip;
								Chip.Rect = FRect(ChX, ChipCY - ChipH * 0.5f, FMath::Min(ChipW, FMath::Max(30.f * Sc, ChMaxX - ChX)), ChipH);
								Chip.Block = SelectedBlock;
								Chip.Field = Field;
								Chip.Value = v;
								Chip.bActive = (CurIdx == v);
								O.ChipsField.Add(Chip);
								ChX += ChipW + 6.f * Sc;
							}
							Y += RowH;
						}
						else
						{
							const float RowH = 56.f * Sc;
							FRowVis RV;
							RV.Row = FRect(InnerX, Y, InnerW, RowH);
							RV.LabelMaxW = ColAW;
							RV.CtrlX = ColBX;
							RV.RowCY = Y + RowH * 0.5f;
							RV.bDiscrete = false;
							RV.Field = Field;
							O.Rows.Add(RV);
							FResetVis R;
							R.Rect = FRect(ColBR - ResetSz, Y + 8.f * Sc, ResetSz, ResetSz);
							R.Block = SelectedBlock;
							R.Field = Field;
							R.bEnabled = bMod;
							O.Resets.Add(R);
							FSliderVis Sl;
							Sl.Row = RV.Row;
							Sl.Block = SelectedBlock;
							Sl.bQuick = false;
							Sl.Field = Field;
							GetFieldRange(Field, Sl.Min, Sl.Max, Sl.Step);
							Sl.DefaultValue = DefVal;
							Sl.CurValue = Live;
							Sl.bModified = bMod;
							Sl.Base = SelB.Vehicle;
							const float BtnSz = 26.f * Sc;
							const float LineCY = Y + 40.f * Sc;
							Sl.Minus = FRect(ColBX, LineCY - BtnSz * 0.5f, BtnSz, BtnSz);
							Sl.Plus = FRect(ColBR - BtnSz, LineCY - BtnSz * 0.5f, BtnSz, BtnSz);
							const float TrX = ColBX + BtnSz + 10.f * Sc;
							const float TrW = FMath::Max(30.f * Sc, ColBR - BtnSz - 10.f * Sc - TrX);
							Sl.Track = FRect(TrX, LineCY - 6.f * Sc, TrW, 12.f * Sc);
							Sl.Hit = FRect(ColBX, Y + 24.f * Sc, ColBW, 32.f * Sc);
							Sl.ValueRight = ColBR - ResetSz - 8.f * Sc;
							O.Sliders.Add(Sl);
							Y += RowH;
						}
					}
				}
				const FString NoteTxt = EXOLOC(
					"Питание: движители потребляют энергию от батарей и генераторов постройки. Сумма «Мощность привода» всех движителей — это максимальный расход; если она выше запаса, тяга падает. Наведите курсор на ползунок и крутите колесо мыши для шага, Shift — точный шаг, двойной клик — сброс к стандарту.",
					"Power: units draw energy from the structure's batteries and generators. The sum of «Drive power» over all units is the peak draw; when it exceeds the supply, thrust is reduced. Hover a slider and use the mouse wheel to step, Shift = fine step, double-click = reset to default.");
				WrapLines(NoteTxt, 9.5f * Sc, false, InnerW, 3, O.NoteLines);
				O.NoteY = Y + 2.f * Sc;
				Y = O.NoteY + static_cast<float>(FMath::Max(1, O.NoteLines.Num())) * 13.f * Sc + 10.f * Sc;
			}
		}
		O.UnitCard.H = Y - UCY;
		O.ContentH = Y - O.View.Y;
		O.MaxScroll = FMath::Max(0.f, O.ContentH - O.View.H + 4.f * Sc);
		Scroll = FMath::Clamp(Scroll, 0.f, O.MaxScroll);
		O.Scroll = Scroll;

		// everything below the selector scrolls: shift by -Scroll
		auto Shift = [&O](FRect& R) { R.Y -= O.Scroll; };
		Shift(O.QuickCard);
		Shift(O.UnitCard);
		O.TableHeaderY -= O.Scroll;
		O.NoteY -= O.Scroll;
		for (FPresetBtnVis& P : O.Presets) { Shift(P.Rect); }
		for (FSliderVis& Sl : O.Sliders)
		{
			Shift(Sl.Row);
			Shift(Sl.Hit);
			Shift(Sl.Track);
			Shift(Sl.Minus);
			Shift(Sl.Plus);
		}
		for (FRowVis& R : O.Rows)
		{
			Shift(R.Row);
			R.RowCY -= O.Scroll;
		}
		for (FChipVis& C : O.ChipsField) { Shift(C.Rect); }
		for (FResetVis& R : O.Resets) { Shift(R.Rect); }
		for (FSectionCaption& C : O.Captions) { Shift(C.Rect); }
		for (FTableRowVis& T : O.TableRows) { Shift(T.Rect); }

		// Stage 6.0: the 3D column + quick card live OUTSIDE the scroll view and must be laid out for the has-units path too
		// (without this call the 3D rects stay zero-sized: nothing is painted and no mouse input reaches the 3D view).
		Build3DLayout(S);
	}

	// ================================================================================================================ Stage 6.0: 3D column layout
	static bool JointFieldVisible(ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, const ExoJoints::FExoJointSettings& Settings)
	{
		if (Kind == ExoJoints::EExoJointKind::Rotor && Field == ExoJoints::EExoJointField::TargetAngleDeg)
		{
			// the target angle only drives the rotor in Angle mode (Mode == 1); Spin mode uses the target speed
			return JointGetField(Settings, ExoJoints::EExoJointField::Mode) >= 0.5f;
		}
		return true;
	}

	void FVehiclePanel::Build3DLayout(const FExoStructure& S)
	{
		ExoBlocks::EnsureInit();
		FLayout& O = L;
		const float Sc = O.Scale;
		const FRect& LC = O.LeftCol;
		O.Card3D = LC;
		O.JSliders.Reset();
		O.JChips.Reset();
		O.JBtns.Reset();
		O.WheelSteerChips.Reset();

		// ---- validate the selected joint block (removed / incomplete / no longer a joint -> clear)
		if (SelectedJoint != INDEX_NONE)
		{
			const bool bIdx = S.Blocks.IsValidIndex(SelectedJoint) && S.Blocks[SelectedJoint].IsComplete();
			const FExoBlockDef* JDef = bIdx ? ExoBlocks::Find(S.Blocks[SelectedJoint].DefId) : nullptr;
			if (!JDef || ExoJoints::KindForFamily(JDef->Family) == ExoJoints::EExoJointKind::None)
			{
				SelectedJoint = INDEX_NONE;
			}
		}
		O.SelectedJoint = SelectedJoint;
		TArray<int32> SteeringWheels;
		ExoView3D::CollectSteeringWheels(S, SteeringWheels);
		O.NumSteeringWheels = SteeringWheels.Num();
		O.bCanDisableWheelSteer = SteeringWheels.Num() > 0;
		O.ActuatorBlock = ExoView3D::FindSteerActuatorBlock(S);

		// ---- fixed geometry of the 3D card: header (title + "Сброс"), canvas, steering strip, quick card
		const float HdrH = 28.f * Sc;
		const float StripH = 28.f * Sc;
		const float RowH = 44.f * Sc;
		O.ResetViewBtn = FRect(LC.R() - 12.f * Sc - 76.f * Sc, LC.Y + 5.f * Sc, 76.f * Sc, 20.f * Sc);
		const float QuickX = LC.X + 10.f * Sc;
		const float QuickW = FMath::Max(80.f * Sc, LC.W - 20.f * Sc);

		ExoJoints::EExoJointKind SelKind = ExoJoints::EExoJointKind::None;
		float QuickH = 56.f * Sc;
		if (SelectedJoint != INDEX_NONE)
		{
			const FExoBlockDef* JDef = ExoBlocks::Find(S.Blocks[SelectedJoint].DefId);
			SelKind = JDef ? ExoJoints::KindForFamily(JDef->Family) : ExoJoints::EExoJointKind::None;
			QuickH = 30.f * Sc;
			if (SelKind == ExoJoints::EExoJointKind::Piston)
			{
				QuickH += 34.f * Sc; // action buttons row
			}
			TArray<ExoJoints::EExoJointField> Fields;
			GetJointFields(SelKind, Fields);
			const ExoJoints::FExoJointSettings& Cur = S.Blocks[SelectedJoint].Joint;
			for (ExoJoints::EExoJointField F : Fields)
			{
				if (JointFieldVisible(SelKind, F, Cur))
				{
					QuickH += RowH;
				}
			}
			QuickH += 10.f * Sc;
		}
		else if (O.bHasUnits && SelectedBlock >= 0)
		{
			QuickH = 100.f * Sc; // wheel quick card: SteerMode chips + hint
		}
		else
		{
			QuickH = 58.f * Sc; // hint card
		}
		// keep a usable canvas (>= 110 * S) even on tiny windows
		const float MaxQuickH = FMath::Max(48.f * Sc, LC.H - HdrH - StripH - 26.f * Sc - 110.f * Sc);
		QuickH = FMath::Clamp(QuickH, 48.f * Sc, MaxQuickH);
		O.QuickCard3D = FRect(QuickX, LC.B() - 10.f * Sc - QuickH, QuickW, QuickH);
		O.SteerStrip = FRect(QuickX, O.QuickCard3D.Y - 6.f * Sc - StripH, QuickW, StripH);
		O.SteerBtn = FRect(O.SteerStrip.R() - 152.f * Sc, O.SteerStrip.Y + 2.f * Sc, 150.f * Sc, StripH - 4.f * Sc);
		O.Canvas3D = FRect(QuickX, LC.Y + HdrH + 2.f * Sc, QuickW, FMath::Max(60.f * Sc, O.SteerStrip.Y - 6.f * Sc - (LC.Y + HdrH + 2.f * Sc)));

		// ---- quick card contents
		{
			const FRect& QC = O.QuickCard3D;
			const float X0 = QC.X + 2.f * Sc;
			const float XR = QC.R() - 2.f * Sc;
			const float W = XR - X0;
			const float LabelW = FMath::Clamp(W * 0.36f, 88.f * Sc, 190.f * Sc);
			const float CtrlX = X0 + LabelW + 8.f * Sc;
			const float CtrlR = XR;
			const float CtrlW = FMath::Max(40.f * Sc, CtrlR - CtrlX);
			float Y = QC.Y + 28.f * Sc; // below the card title row

			if (SelectedJoint != INDEX_NONE && SelKind != ExoJoints::EExoJointKind::None)
			{
				const FExoBlockInstance& JB = S.Blocks[SelectedJoint];
				const ExoJoints::FExoJointSettings Cur = JB.Joint;
				ExoJoints::FExoJointSettings Defs;
				ExoJoints::ApplyDefaultSettings(SelKind, Defs);

				// header action buttons
				if (SelKind == ExoJoints::EExoJointKind::Rotor)
				{
					FJointBtnVis B;
					B.Block = SelectedJoint;
					B.Action = 4; // rotor stop
					B.bEnabled = true;
					B.Rect = FRect(QC.R() - 4.f * Sc - 72.f * Sc, QC.Y + 4.f * Sc, 72.f * Sc, 20.f * Sc);
					O.JBtns.Add(B);
				}
				else if (SelKind == ExoJoints::EExoJointKind::Piston)
				{
					const float BH = 26.f * Sc;
					const float Gap = 6.f * Sc;
					const float BW = FMath::Max(40.f * Sc, (W - 2.f * Gap) / 3.f);
					const float Tgt = JointGetField(Cur, ExoJoints::EExoJointField::TargetExtensionCm);
					const float MaxExt = JointGetField(Cur, ExoJoints::EExoJointField::MaxExtensionCm);
					struct FAct { int32 Action; const TCHAR* Ru; const TCHAR* En; bool bEn; };
					const FAct Acts[3] = {
						{ 1, TEXT("Выдвинуть"), TEXT("Extend"), Tgt < MaxExt - 0.5f },
						{ 2, TEXT("Втянуть"), TEXT("Retract"), Tgt > 0.5f },
						{ 3, TEXT("Стоп"), TEXT("Stop"), JB.JointState.bMoving != 0 },
					};
					for (int32 i = 0; i < 3; ++i)
					{
						FJointBtnVis B;
						B.Block = SelectedJoint;
						B.Action = Acts[i].Action;
						B.bEnabled = true; // always clickable (Stopping/holding the current extension is harmless)
						B.Rect = FRect(X0 + static_cast<float>(i) * (BW + Gap), Y, BW, BH);
						O.JBtns.Add(B);
					}
					Y += 34.f * Sc;
				}

				TArray<ExoJoints::EExoJointField> Fields;
				GetJointFields(SelKind, Fields);
				for (ExoJoints::EExoJointField Field : Fields)
				{
					if (!JointFieldVisible(SelKind, Field, Cur))
					{
						continue;
					}
					if (JointFieldIsDiscrete(Field))
					{
						float Mn = 0.f, Mx = 1.f, St = 1.f;
						GetJointFieldRange(SelKind, Field, Mn, Mx, St);
						const int32 MinIdx = FMath::RoundToInt(Mn);
						const int32 MaxIdx = FMath::RoundToInt(Mx);
						const int32 CurIdx = FMath::RoundToInt(JointGetField(Cur, Field));
						const float ChipH = 26.f * Sc;
						const float ChipCY = Y + RowH * 0.5f;
						float ChX = CtrlX;
						for (int32 v = MinIdx; v <= MaxIdx; ++v)
						{
							const FString Lbl = JointChipLabel(SelKind, Field, v);
							const float CW = FMath::Max(36.f * Sc, static_cast<float>(ExoUI::MeasureText(Lbl, 10.5f * Sc, true).X) + 20.f * Sc);
							if (ChX + CW > CtrlR + 0.01f)
							{
								break;
							}
							FJointChipVis Chip;
							Chip.Rect = FRect(ChX, ChipCY - ChipH * 0.5f, CW, ChipH);
							Chip.Block = SelectedJoint;
							Chip.Field = Field;
							Chip.Value = v;
							Chip.bActive = (CurIdx == v);
							O.JChips.Add(Chip);
							ChX += CW + 5.f * Sc;
						}
						Y += RowH;
					}
					else
					{
						FJointSliderVis Sl;
						Sl.Row = FRect(X0, Y, W, RowH);
						Sl.Block = SelectedJoint;
						Sl.Field = Field;
						GetJointFieldRange(SelKind, Field, Sl.Min, Sl.Max, Sl.Step);
						if (Field == ExoJoints::EExoJointField::TargetExtensionCm)
						{
							// the target stroke is limited by the piston's max stroke
							Sl.Max = FMath::Clamp(JointGetField(Cur, ExoJoints::EExoJointField::MaxExtensionCm), Sl.Min + Sl.Step, Sl.Max);
						}
						Sl.DefaultValue = JointGetField(Defs, Field);
						Sl.CurValue = FMath::Clamp(JointGetField(Cur, Field), Sl.Min, Sl.Max);
						Sl.bModified = FMath::Abs(Sl.CurValue - Sl.DefaultValue) > 0.004f;
						const float BtnSz = 22.f * Sc;
						const float LineCY = Y + 28.f * Sc;
						Sl.Minus = FRect(CtrlX, LineCY - BtnSz * 0.5f, BtnSz, BtnSz);
						Sl.Plus = FRect(CtrlR - BtnSz, LineCY - BtnSz * 0.5f, BtnSz, BtnSz);
						Sl.Track = FRect(CtrlX + BtnSz + 7.f * Sc, LineCY - 5.f * Sc, FMath::Max(20.f * Sc, CtrlW - BtnSz * 2.f - 14.f * Sc), 10.f * Sc);
						Sl.Hit = FRect(CtrlX, Y + 14.f * Sc, CtrlW, 28.f * Sc);
						Sl.ValueRight = CtrlR;
						O.JSliders.Add(Sl);
						Y += RowH;
					}
				}
			}
			else if (O.bHasUnits && SelectedBlock >= 0 && S.Blocks.IsValidIndex(SelectedBlock))
			{
				// ---- selected wheel / track quick card: per-unit steering mode right under the 3D view
				const FExoBlockInstance& WB = S.Blocks[SelectedBlock];
				const FExoBlockDef* WDef = ExoBlocks::Find(WB.DefId);
				if (WDef && WDef->VehiclePart == EExoVehiclePart::Wheel)
				{
					const float ChipH = 26.f * Sc;
					const float ChipY = QC.Y + 32.f * Sc;
					float ChX = X0;
					const int32 CurIdx = static_cast<int32>(WB.Vehicle.SteerMode);
					for (int32 v = 0; v <= 3; ++v)
					{
						const FString Lbl = ChipLabel(EExoVehicleField::SteerMode, v);
						const float CW = FMath::Max(36.f * Sc, static_cast<float>(ExoUI::MeasureText(Lbl, 10.5f * Sc, true).X) + 18.f * Sc);
						if (ChX + CW > XR + 0.01f)
						{
							break;
						}
						FChipVis Chip;
						Chip.Rect = FRect(ChX, ChipY, CW, ChipH);
						Chip.Block = SelectedBlock;
						Chip.Field = EExoVehicleField::SteerMode;
						Chip.Value = v;
						Chip.bActive = (CurIdx == v);
						O.WheelSteerChips.Add(Chip);
						ChX += CW + 4.f * Sc;
					}
				}
			}
		}

		// ---- projection + scene cache
		const int32 SelUnit = (SelectedJoint != INDEX_NONE) ? INDEX_NONE : ((O.bHasUnits && SelectedBlock >= 0) ? SelectedBlock : INDEX_NONE);
		const uint32 StructHash = ExoView3D::HashStructure(S);
		const uint32 Key = ExoView3D::MakeSceneKey(StructHash, Cam3D, FVector2D(O.Canvas3D.X, O.Canvas3D.Y), FVector2D(O.Canvas3D.W, O.Canvas3D.H), SelUnit, SelectedJoint);
		ExoView3D::BuildScene(S, Cam3D, FVector2D(O.Canvas3D.X, O.Canvas3D.Y), FVector2D(O.Canvas3D.W, O.Canvas3D.H), SelUnit, SelectedJoint, Key, Scene3D);
	}

	// ================================================================================================================ input
	EInputResult FVehiclePanel::OnMouseDown(const FExoStructure& S, const FVector2D& P, bool bShift)
	{
		if (!L.bBuilt)
		{
			return EInputResult::Handled;
		}
		const float Sc = L.Scale;
		// ---- Stage 6.0: 3D card (left column) first: reset view, steering strip, quick-card widgets, orbit / pick on the canvas
		if (L.Card3D.Contains(P))
		{
			// reset view button
			if (L.ResetViewBtn.Contains(P))
			{
				ExoView3D::ResetCamera(Cam3D);
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: reset view yaw=%.1f pitch=%.1f zoom=%.2f"), Cam3D.YawDeg, Cam3D.PitchDeg, Cam3D.Zoom);
				return EInputResult::Handled;
			}
			// disable steering on all wheels
			if (L.SteerBtn.Contains(P))
			{
				if (L.bCanDisableWheelSteer)
				{
					DisableAllWheelSteering(S);
				}
				return EInputResult::Handled;
			}
			// joint quick-card action buttons
			for (const FJointBtnVis& B : L.JBtns)
			{
				if (B.Rect.Contains(P))
				{
					CancelDrag();
					JointAction(S, B);
					return EInputResult::Handled;
				}
			}
			// joint quick-card discrete chips
			for (const FJointChipVis& Chip : L.JChips)
			{
				if (Chip.Rect.Contains(P))
				{
					CancelDrag();
					SendJoint(Chip.Block, Chip.Field, static_cast<float>(Chip.Value), false);
					return EInputResult::Handled;
				}
			}
			// selected wheel quick card: SteerMode chips
			for (const FChipVis& Chip : L.WheelSteerChips)
			{
				if (Chip.Rect.Contains(P))
				{
					CancelDrag();
					SendValue(Chip.Block, Chip.Field, static_cast<float>(Chip.Value), false);
					return EInputResult::Handled;
				}
			}
			// joint quick-card sliders: steppers + bands
			for (const FJointSliderVis& Sl : L.JSliders)
			{
				if (Sl.Minus.Contains(P))
				{
					CancelDrag();
					StepJointSlider(S, Sl, -1, bShift);
					return EInputResult::Handled;
				}
				if (Sl.Plus.Contains(P))
				{
					CancelDrag();
					StepJointSlider(S, Sl, +1, bShift);
					return EInputResult::Handled;
				}
			}
			for (const FJointSliderVis& Sl : L.JSliders)
			{
				if (Sl.Hit.Contains(P))
				{
					const double Now = FPlatformTime::Seconds();
					const bool bDbl = (Now - JLastClickTime) < 0.40 && JLastClickBlock == Sl.Block && JLastClickField == Sl.Field;
					if (bDbl)
					{
						JLastClickTime = -10.0;
						CancelDrag();
						const FExoBlockDef* Def = S.Blocks.IsValidIndex(Sl.Block) ? ExoBlocks::Find(S.Blocks[Sl.Block].DefId) : nullptr;
						const ExoJoints::EExoJointKind Kind = Def ? ExoJoints::KindForFamily(Def->Family) : ExoJoints::EExoJointKind::None;
						SendJoint(Sl.Block, Sl.Field, JointFieldDefault(Kind, Sl.Field), false);
						return EInputResult::Handled;
					}
					JLastClickTime = Now;
					JLastClickBlock = Sl.Block;
					JLastClickField = Sl.Field;
					CancelDrag();
					BeginJointDrag(Sl);
					ApplyJointDragAt(S, P, false, bShift);
					return EInputResult::Capture;
				}
			}
			// 3D canvas: start orbit drag (a click without movement selects a part on mouse-up)
			if (L.Canvas3D.Contains(P))
			{
				CancelDrag();
				bOrbitActive = true;
				bOrbitMoved = false;
				OrbitPressPos = P;
				OrbitLastPos = P;
				return EInputResult::Capture;
			}
			return EInputResult::Handled;
		}
		if (!L.bHasUnits)
		{
			return EInputResult::Handled;
		}
		const FRect& V = L.View;
		// 1. scrollbar
		if (L.MaxScroll > 0.5f && P.X >= V.R() - 11.f * Sc && P.X <= V.R() + 3.f * Sc && P.Y >= V.Y && P.Y <= V.B())
		{
			const float ContentH = V.H + L.MaxScroll;
			const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 30.f * Sc, V.H);
			const float ThumbY = V.Y + (V.H - ThumbH) * FMath::Clamp(L.Scroll / FMath::Max(L.MaxScroll, 1.f), 0.f, 1.f);
			if (P.Y >= ThumbY && P.Y <= ThumbY + ThumbH)
			{
				ScrollDragOffset = static_cast<float>(P.Y) - ThumbY;
			}
			else
			{
				ScrollDragOffset = ThumbH * 0.5f;
			}
			bDragActive = false;
			bScrollDrag = true;
			SetScrollFromBar(static_cast<float>(P.Y));
			return EInputResult::Capture;
		}
		// 2. unit selector chips
		for (const FUnitChipVis& C : L.Chips)
		{
			if (C.Rect.Contains(P))
			{
				CancelDrag();
				SelectUnit(C.Block, C.UnitIdx);
				return EInputResult::Handled;
			}
		}
		if (!V.Contains(P))
		{
			return EInputResult::Handled;
		}
		// 3. all-units table rows
		for (const FTableRowVis& Row : L.TableRows)
		{
			if (Row.Rect.Contains(P))
			{
				CancelDrag();
				SelectUnit(Row.Block, L.Units.Find(Row.Block));
				return EInputResult::Handled;
			}
		}
		const double Now = FPlatformTime::Seconds();
		// 4. preset buttons
		for (const FPresetBtnVis& Btn : L.Presets)
		{
			if (Btn.Rect.Contains(P))
			{
				CancelDrag();
				ApplyPreset(S, Btn.Preset);
				return EInputResult::Handled;
			}
		}
		// 5. reset-to-default buttons
		for (const FResetVis& Rs : L.Resets)
		{
			if (Rs.Rect.Contains(P))
			{
				CancelDrag();
				ResetFieldToDefault(S, Rs.Block, Rs.KindMask, Rs.Field);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement field reset-to-default struct=%d block=%d field=%d."), StructureId(), Rs.Block, static_cast<int32>(Rs.Field));
				return EInputResult::Handled;
			}
		}
		// 6. steppers
		for (const FSliderVis& Sl : L.Sliders)
		{
			if (Sl.Minus.Contains(P))
			{
				CancelDrag();
				StepSlider(S, Sl, -1, bShift);
				return EInputResult::Handled;
			}
			if (Sl.Plus.Contains(P))
			{
				CancelDrag();
				StepSlider(S, Sl, +1, bShift);
				return EInputResult::Handled;
			}
		}
		// 7. discrete chips
		for (const FChipVis& Chip : L.ChipsField)
		{
			if (Chip.Rect.Contains(P))
			{
				CancelDrag();
				SendValue(Chip.Block, Chip.Field, static_cast<float>(Chip.Value), false);
				return EInputResult::Handled;
			}
		}
		// 8. slider bands
		for (const FSliderVis& Sl : L.Sliders)
		{
			if (Sl.Hit.Contains(P))
			{
				const int32 TargetBlock = Sl.bQuick ? INDEX_NONE : Sl.Block;
				const uint8 TargetMask = Sl.bQuick ? Sl.KindMask : 0;
				const bool bDbl = (Now - LastClickTime) < 0.40 && LastClickField == Sl.Field && LastClickBlock == TargetBlock && LastClickMask == TargetMask;
				if (bDbl)
				{
					LastClickTime = -10.0;
					CancelDrag();
					ResetFieldToDefault(S, TargetBlock, TargetMask, Sl.Field);
					UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement slider reset-to-default struct=%d block=%d field=%d."), StructureId(), TargetBlock, static_cast<int32>(Sl.Field));
					return EInputResult::Handled;
				}
				LastClickTime = Now;
				LastClickField = Sl.Field;
				LastClickBlock = TargetBlock;
				LastClickMask = TargetMask;
				BeginDrag(Sl);
				ApplyDragAt(S, P, false, bShift);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement slider drag start struct=%d block=%d field=%d value=%.3f."), StructureId(), DragBlock, static_cast<int32>(DragField), DragValue);
				return EInputResult::Capture;
			}
		}
		return EInputResult::Handled;
	}

	EInputResult FVehiclePanel::OnMouseUp(const FExoStructure& S, const FVector2D& P)
	{
		if (bOrbitActive)
		{
			// a press without movement is a pick click; a drag already rotated the camera in OnMouseMove
			const bool bWasClick = !bOrbitMoved;
			bOrbitActive = false;
			bOrbitMoved = false;
			if (bWasClick && L.Canvas3D.Contains(P))
			{
				SelectFrom3DClick(S, P);
			}
			else if (!bWasClick)
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: orbit yaw=%.1f pitch=%.1f zoom=%.2f"), Cam3D.YawDeg, Cam3D.PitchDeg, Cam3D.Zoom);
			}
			return EInputResult::Release;
		}
		if (bJDragActive)
		{
			ApplyJointDragAt(S, P, false, false);
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: joint slider drag end block=%d field=%d value=%.3f."), JDragBlock, static_cast<int32>(JDragField), JDragValue);
			bJDragActive = false;
			JDragBlock = INDEX_NONE;
			return EInputResult::Release;
		}
		if (bDragActive)
		{
			ApplyDragAt(S, P, false, false);
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: movement slider drag end block=%d field=%d value=%.3f."), DragBlock, static_cast<int32>(DragField), DragValue);
			CancelDrag();
			return EInputResult::Release;
		}
		if (bScrollDrag)
		{
			CancelDrag();
			return EInputResult::Release;
		}
		return EInputResult::None;
	}

	bool FVehiclePanel::OnMouseMove(const FExoStructure& S, const FVector2D& P, bool bShift)
	{
		if (bOrbitActive)
		{
			if (!bOrbitMoved && FVector2D::DistSquared(P, OrbitPressPos) > FMath::Square(4.f * FMath::Max(0.5f, L.Scale)))
			{
				bOrbitMoved = true;
			}
			if (bOrbitMoved)
			{
				ExoView3D::ApplyOrbitDelta(Cam3D, static_cast<float>(P.X - OrbitLastPos.X), static_cast<float>(P.Y - OrbitLastPos.Y));
			}
			OrbitLastPos = P;
			return true;
		}
		if (bJDragActive)
		{
			ApplyJointDragAt(S, P, true, bShift);
			return true;
		}
		if (bDragActive)
		{
			ApplyDragAt(S, P, true, bShift);
			return true;
		}
		if (bScrollDrag)
		{
			SetScrollFromBar(static_cast<float>(P.Y));
			return true;
		}
		return false;
	}

	bool FVehiclePanel::OnMouseWheel(const FExoStructure& S, const FVector2D& P, float WheelDelta, bool bShift)
	{
		if (!L.bBuilt || FMath::Abs(WheelDelta) < 0.001f)
		{
			return false;
		}
		// ---- Stage 6.0: wheel over the 3D canvas zooms; over the joint quick card steps its sliders
		if (L.Canvas3D.Contains(P))
		{
			Cam3D.Zoom = FMath::Clamp(Cam3D.Zoom * FMath::Exp(WheelDelta * 0.14f), ExoView3D::MinZoom, ExoView3D::MaxZoom);
			UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: zoom=%.2f"), Cam3D.Zoom);
			return true;
		}
		if (L.Card3D.Contains(P))
		{
			for (const FJointSliderVis& Sl : L.JSliders)
			{
				if (Sl.Hit.Contains(P))
				{
					StepJointSlider(S, Sl, WheelDelta > 0.f ? 1 : -1, bShift);
					return true;
				}
			}
			return true;
		}
		if (!L.bHasUnits)
		{
			return false;
		}
		if (L.View.Contains(P))
		{
			for (const FSliderVis& Sl : L.Sliders)
			{
				if (Sl.Hit.Contains(P))
				{
					StepSlider(S, Sl, WheelDelta > 0.f ? 1 : -1, bShift);
					return true;
				}
			}
			if (L.MaxScroll > 0.f)
			{
				Scroll = FMath::Clamp(Scroll - WheelDelta * 56.f * L.Scale, 0.f, L.MaxScroll);
			}
			return true;
		}
		if (L.Content.Contains(P) && L.MaxScroll > 0.f)
		{
			Scroll = FMath::Clamp(Scroll - WheelDelta * 56.f * L.Scale, 0.f, L.MaxScroll);
			return true;
		}
		return false;
	}

	// ================================================================================================================ paint
	void FVehiclePanel::Paint(FSlateWindowElementList& Out, int32 BaseLayer, const FGeometry& Geo, const FExoStructure& S, const FVector2D& MousePos, bool bMouseInside) const
	{
		const FLayout& O = L;
		const float Sc = O.Scale;
		const int32 L0 = BaseLayer;
		const FRect& C = O.Content;
		const FExoVehicleState& Veh = S.Vehicle;
		const FVector2D MP = MousePos;
		const bool bIn = bMouseInside;

		auto Hover = [&](const FRect& R) -> bool { return bIn && R.Contains(MP); };
		auto HoverInView = [&](const FRect& R) -> bool { return bIn && R.Contains(MP) && O.View.Contains(MP); };
		auto Card = [&](const FRect& R, const FLinearColor& Fill)
		{
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), 12.f * Sc, Fill, ExoUI::ColBorder, 1.f * Sc);
		};
		auto PaintStepBtn = [&](const FRect& BR, bool bPlus, bool bHov)
		{
			ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 6.f * Sc, bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
			ExoUI::DrawIcon(Out, L0 + 4, Geo, BR.Center(), BR.W * 0.42f, FName(bPlus ? TEXT("plus") : TEXT("minus")), bHov ? ExoUI::ColText : ExoUI::ColTextDim, 1.9f * Sc);
		};
		auto PaintTrack = [&](const FSliderVis& Sl, float Val, bool bActive, bool bHovRow)
		{
			const float Frac = FMath::Clamp((Val - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
			const float DefFrac = FMath::Clamp((Sl.DefaultValue - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
			const FRect& Tr = Sl.Track;
			ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Tr.X, Tr.Y), FVector2D(Tr.W, Tr.H), Tr.H * 0.5f,
				FLinearColor(0.03f, 0.035f, 0.045f, 0.92f), bActive || bHovRow ? WithA(ExoUI::ColAccent, 0.8f) : WithA(ExoUI::ColBorderHi, 0.9f), 1.f * Sc);
			const float InnerW = Tr.W - 2.f * Sc;
			const float FW = Frac * InnerW;
			if (FW > 0.5f)
			{
				ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(Tr.X + 1.f * Sc, Tr.Y + 1.f * Sc), FVector2D(FMath::Max(FW, Tr.H - 2.f * Sc), Tr.H - 2.f * Sc),
					FMath::Max(1.f, Tr.H * 0.5f - 1.f * Sc), bActive ? ExoUI::ColAccentHi : ExoUI::ColAccent);
			}
			// default-value tick
			{
				const float DX = Tr.X + 1.f * Sc + DefFrac * InnerW;
				ExoUI::DrawRect(Out, L0 + 4, Geo, FVector2D(DX - 0.75f * Sc, Tr.Y - 3.f * Sc), FVector2D(1.5f * Sc, Tr.H + 6.f * Sc), FLinearColor(1.f, 1.f, 1.f, 0.30f));
			}
			const float HX = Tr.X + 1.f * Sc + FW;
			const float HY = Tr.Y + Tr.H * 0.5f;
			const float HR = FMath::Min(Tr.H * 0.5f + 2.f * Sc, 8.f * Sc);
			if (bActive || bHovRow)
			{
				ExoUI::DrawCircle(Out, L0 + 4, Geo, FVector2D(HX, HY), HR + 4.f * Sc, WithA(ExoUI::ColAccent, 0.28f));
			}
			ExoUI::DrawCircle(Out, L0 + 5, Geo, FVector2D(HX, HY), HR, bActive ? FLinearColor(1.f, 0.86f, 0.72f, 1.f) : FLinearColor(0.96f, 0.96f, 0.97f, 1.f), ExoUI::ColAccent, 2.f * Sc);
		};

		// ---- Stage 6.0: 3D projection column (always visible, also without wheels: joints are editable there too)
		Paint3DCard(Out, L0, Geo, S, MP, bIn);

		// ---- empty state: no complete wheel / track blocks (right column)
		if (!O.bHasUnits)
		{
			const FRect ER = O.View;
			Card(ER, FLinearColor(0.066f, 0.074f, 0.090f, 0.88f));
			const float CX = ER.X + ER.W * 0.5f;
			const float CY = ER.Y + ER.H * 0.42f;
			ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(CX - 34.f * Sc, CY - 44.f * Sc), FVector2D(68.f * Sc, 68.f * Sc), 16.f * Sc, FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.2f * Sc);
			ExoUI::DrawIcon(Out, L0 + 3, Geo, FVector2D(CX, CY - 10.f * Sc), 38.f * Sc, FName(TEXT("vehicle")), ExoUI::ColAccent, 2.0f * Sc);
			DrawTextC(Out, L0 + 3, Geo, CX, CY + 52.f * Sc, EXOLOC("Установите колёса или гусеницы под корпусом постройки", "Attach wheels or tracks underneath the structure"), 15.f * Sc, ExoUI::ColText, true, 0.5f);
			DrawTextC(Out, L0 + 3, Geo, CX, CY + 76.f * Sc, EXOLOC("Блоки «Колесо» и «Гусеница» находятся в категории строительства «Движение».", "Wheel and Track blocks live in the build menu category «Movement»."), 11.5f * Sc, ExoUI::ColTextDim, false, 0.5f);
			return;
		}

		// ======================================================== status card
		int32 Contacts = 0;
		for (int32 b : O.Units)
		{
			if (S.Blocks.IsValidIndex(b) && S.Blocks[b].VehicleState.bContact)
			{
				++Contacts;
			}
		}
		float SupplyW = FMath::Max(0.f, S.TotalGenW);
		for (const FExoBlockInstance& B : S.Blocks)
		{
			if (!B.IsComplete())
			{
				continue;
			}
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (Def && Def->bStoresPower && B.ChargeWh > 1.f)
			{
				SupplyW += FMath::Max(0.f, Def->MaxDischargeW);
			}
		}
		const float EstW = FMath::Max(0.f, Veh.EstMaxPowerW);
		const bool bAct = Veh.bVehicleActive;
		const bool bNoPower = (EstW > 1.f && SupplyW < 1.f) || (EstW > 1.f && S.CapacityWh > 1.f && S.StoredWh <= 0.5f && S.TotalGenW < 1.f);
		const bool bDeficit = !bNoPower && EstW > 1.f && SupplyW + 1.f < EstW;
		const bool bLowCharge = !bNoPower && !bDeficit && S.CapacityWh > 1.f && S.StoredWh < 0.15f * S.CapacityWh && S.TotalGenW + 1.f < EstW;
		const bool bNoContact = (Contacts == 0);
		const bool bFlipped = S.Rotation.GetUpVector().Z < 0.35f;

		{
			const FRect& R = O.StatusCard;
			Card(R, FLinearColor(0.076f, 0.084f, 0.101f, 0.90f));
			const float X0 = R.X + 16.f * Sc;
			const float Col1W = 304.f * Sc;

			// --- col 1: class + speed + mass/contacts
			FString ClassTxt;
			if (O.NumWheels > 0 && O.NumTracks == 0)
			{
				ClassTxt = FString::Printf(TEXT("%s · %s"), *EXOLOC("Колёсная", "Wheeled"), *CountNoun(O.NumWheels, TEXT("колесо"), TEXT("колеса"), TEXT("колёс"), TEXT("wheel"), TEXT("wheels")));
			}
			else if (O.NumTracks > 0 && O.NumWheels == 0)
			{
				ClassTxt = FString::Printf(TEXT("%s · %s"), *EXOLOC("Гусеничная", "Tracked"), *CountNoun(O.NumTracks, TEXT("гусеница"), TEXT("гусеницы"), TEXT("гусениц"), TEXT("track"), TEXT("tracks")));
			}
			else
			{
				ClassTxt = FString::Printf(TEXT("%s · %s + %s"), *EXOLOC("Смешанная", "Mixed"),
					*CountNoun(O.NumWheels, TEXT("колесо"), TEXT("колеса"), TEXT("колёс"), TEXT("wheel"), TEXT("wheels")),
					*CountNoun(O.NumTracks, TEXT("гусеница"), TEXT("гусеницы"), TEXT("гусениц"), TEXT("track"), TEXT("tracks")));
			}
			{
				const float PillH = 22.f * Sc;
				const float PY = R.Y + 11.f * Sc;
				ClassTxt = ExoUI::Ellipsize(ClassTxt, 11.f * Sc, true, Col1W - 38.f * Sc);
				const float PillW = static_cast<float>(ExoUI::MeasureText(ClassTxt, 11.f * Sc, true).X) + 38.f * Sc;
				ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(X0, PY), FVector2D(PillW, PillH), PillH * 0.5f, ExoUI::ColAccentSoft, ExoUI::ColAccentLine, 1.f * Sc);
				ExoUI::DrawIcon(Out, L0 + 3, Geo, FVector2D(X0 + 14.f * Sc, PY + PillH * 0.5f), 12.f * Sc, FName(TEXT("vehicle")), ExoUI::ColAccentHi, 1.6f * Sc);
				DrawTextC(Out, L0 + 3, Geo, X0 + 24.f * Sc, PY + PillH * 0.5f, ClassTxt, 11.f * Sc, ExoUI::ColAccentHi, true);
			}
			{
				const float Spd = Veh.SpeedKmh;
				const bool bMoving = FMath::Abs(Spd) > 0.5f;
				const float Scy = R.Y + 53.f * Sc;
				const FString SpdTxt = FString::Printf(TEXT("%d"), FMath::Abs(FMath::RoundToInt(Spd)));
				const float SpdW = DrawTextC(Out, L0 + 2, Geo, X0, Scy, SpdTxt, 30.f * Sc, bMoving ? ExoUI::ColText : ExoUI::ColTextDim, true);
				const float UnitX = X0 + SpdW + 6.f * Sc;
				const float UnitW = DrawTextC(Out, L0 + 2, Geo, UnitX, Scy + 8.f * Sc, EXOLOC("км/ч", "km/h"), 11.5f * Sc, ExoUI::ColTextDim, true);
				const TCHAR* DirTxt = Spd > 0.5f ? TEXT("D") : (Spd < -0.5f ? TEXT("R") : TEXT("N"));
				const FLinearColor DirCol = Spd > 0.5f ? ExoUI::ColGreen : (Spd < -0.5f ? ExoUI::ColStatOrange : ExoUI::ColTextFaint);
				const float DBS = 24.f * Sc;
				const float DBX = UnitX + UnitW + 8.f * Sc;
				ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(DBX, Scy - DBS * 0.5f), FVector2D(DBS, DBS), 7.f * Sc, WithA(DirCol, 0.16f), WithA(DirCol, 0.7f), 1.f * Sc);
				DrawTextC(Out, L0 + 3, Geo, DBX + DBS * 0.5f, Scy, DirTxt, 12.f * Sc, DirCol, true, 0.5f);
			}
			{
				const float L3Y = R.Y + 93.f * Sc;
				const FString MassTxt = FString::Printf(TEXT("%s: %s %s"), *EXOLOC("Масса", "Mass"), *FmtNum(S.TotalMassKg, S.TotalMassKg >= 100.f ? 0 : 1), *EXOLOC("кг", "kg"));
				float LX = X0 + DrawTextC(Out, L0 + 2, Geo, X0, L3Y, MassTxt, 10.5f * Sc, ExoUI::ColTextDim, false);
				const FLinearColor ConCol = Contacts == 0 ? ExoUI::ColRed : (Contacts >= O.Units.Num() ? ExoUI::ColGreen : ExoUI::ColStatOrange);
				LX += 8.f * Sc;
				LX += DrawTextC(Out, L0 + 2, Geo, LX, L3Y, TEXT("·"), 10.5f * Sc, ExoUI::ColTextFaint, false) + 8.f * Sc;
				LX += DrawTextC(Out, L0 + 2, Geo, LX, L3Y, FString::Printf(TEXT("%s: %d/%d"), *EXOLOC("Опор", "Contacts"), Contacts, O.Units.Num()), 10.5f * Sc, ConCol, true) + 8.f * Sc;
				DrawTextC(Out, L0 + 2, Geo, LX, L3Y, TEXT("·"), 10.5f * Sc, ExoUI::ColTextFaint, false);
				LX += 8.f * Sc;
				DrawTextC(Out, L0 + 2, Geo, LX, L3Y, bAct ? EXOLOC("активны", "active") : EXOLOC("не активны", "inactive"), 10.5f * Sc, bAct ? ExoUI::ColGreen : ExoUI::ColTextFaint, false);
			}

			// --- col 2: control inputs
			const float Div1X = R.X + 16.f * Sc + Col1W + 6.f * Sc;
			ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(Div1X, R.Y + 14.f * Sc), FVector2D(1.f * Sc, R.H - 28.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
			{
				const float X1 = Div1X + 8.f * Sc;
				const float W1 = 250.f * Sc;
				ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(X1, R.Y + 11.f * Sc), EXOLOC("УПРАВЛЕНИЕ", "CONTROLS"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				struct FBarRow { FString Cap; FString Val; float Frac; bool bBipolar; FLinearColor Col; };
				const FBarRow Bars[3] = {
					{ EXOLOC("ГАЗ", "THROTTLE"), FString::Printf(TEXT("%+d%%"), FMath::RoundToInt(FMath::Clamp(Veh.Throttle, -1.f, 1.f) * 100.f)), Veh.Throttle, true, ExoUI::ColAccent },
					{ EXOLOC("РУЛЬ", "STEER"), FString::Printf(TEXT("%+d%%"), FMath::RoundToInt(FMath::Clamp(Veh.Steer, -1.f, 1.f) * 100.f)), Veh.Steer, true, ExoUI::ColCyan },
					{ EXOLOC("ТОРМОЗ", "BRAKE"), FString::Printf(TEXT("%d%%"), FMath::RoundToInt(FMath::Clamp(Veh.Brake, 0.f, 1.f) * 100.f)), Veh.Brake, false, ExoUI::ColRed },
				};
				const float BarW = 148.f * Sc;
				const float TrackH = 7.f * Sc;
				for (int32 i = 0; i < 3; ++i)
				{
					const float CYb = R.Y + 37.f * Sc + static_cast<float>(i) * 24.f * Sc;
					DrawTextC(Out, L0 + 2, Geo, X1, CYb, Bars[i].Cap, 9.5f * Sc, ExoUI::ColTextDim, true);
					const float BX = X1 + 52.f * Sc;
					const FRect Bar(BX, CYb - TrackH * 0.5f, BarW, TrackH);
					ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(Bar.X, Bar.Y), FVector2D(Bar.W, Bar.H), TrackH * 0.5f, FLinearColor(0.03f, 0.035f, 0.045f, 0.9f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
					const float Inner = Bar.W - 2.f * Sc;
					if (Bars[i].bBipolar)
					{
						const float Mid = Bar.X + Bar.W * 0.5f;
						ExoUI::DrawRect(Out, L0 + 3, Geo, FVector2D(Mid - 0.5f * Sc, Bar.Y - 2.f * Sc), FVector2D(1.f * Sc, Bar.H + 4.f * Sc), ExoUI::ColBorderHi);
						const float Fv = FMath::Clamp(Bars[i].Frac, -1.f, 1.f);
						const float FW = FMath::Abs(Fv) * Inner * 0.5f;
						if (FW > 0.5f)
						{
							const float FX = Fv >= 0.f ? Mid : Mid - FW;
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(FX, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(FW, TrackH), Bar.H - 2.f * Sc), TrackH * 0.4f, Bars[i].Col);
						}
					}
					else
					{
						const float FW = FMath::Clamp(Bars[i].Frac, 0.f, 1.f) * Inner;
						if (FW > 0.5f)
						{
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Bar.X + 1.f * Sc, Bar.Y + 1.f * Sc), FVector2D(FMath::Max(FW, TrackH), Bar.H - 2.f * Sc), TrackH * 0.4f, Bars[i].Col);
						}
					}
					DrawTextC(Out, L0 + 2, Geo, X1 + W1, CYb, Bars[i].Val, 10.f * Sc, ExoUI::ColText, true, 1.0f);
				}
			}

			// --- col 3: energy
			const float Div2X = Div1X + 8.f * Sc + 250.f * Sc + 8.f * Sc;
			ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(Div2X, R.Y + 14.f * Sc), FVector2D(1.f * Sc, R.H - 28.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
			{
				const float X2 = Div2X + 10.f * Sc;
				const float W2 = R.R() - 16.f * Sc - X2;
				ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(X2, R.Y + 11.f * Sc), EXOLOC("ЭНЕРГИЯ", "POWER"), 9.5f * Sc, ExoUI::ColTextFaint, true);
				struct FWarn { FString Txt; FLinearColor Col; };
				TArray<FWarn> Warns;
				if (bNoContact) { Warns.Add({ EXOLOC("Нет опоры", "No contact"), ExoUI::ColRed }); }
				if (bFlipped) { Warns.Add({ EXOLOC("Перевёрнут", "Flipped"), ExoUI::ColRed }); }
				if (bNoPower) { Warns.Add({ EXOLOC("Нет энергии", "No power"), ExoUI::ColRed }); }
				else if (bDeficit) { Warns.Add({ FString::Printf(TEXT("%s %s"), *EXOLOC("Не хватает", "Short by"), *FmtPower(EstW - SupplyW)), ExoUI::ColStatOrange }); }
				if (bLowCharge) { Warns.Add({ EXOLOC("Низкий заряд", "Low battery"), ExoUI::ColStatOrange }); }
				{
					const float CH = 20.f * Sc;
					const float WCY = R.Y + 21.f * Sc;
					float WX = R.R() - 16.f * Sc;
					for (int32 wi = Warns.Num() - 1; wi >= 0; --wi)
					{
						const float TW = static_cast<float>(ExoUI::MeasureText(Warns[wi].Txt, 9.5f * Sc, true).X);
						const float CWd = TW + 32.f * Sc;
						if (WX - CWd < X2 + 64.f * Sc)
						{
							break;
						}
						ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(WX - CWd, WCY - CH * 0.5f), FVector2D(CWd, CH), CH * 0.5f, WithA(Warns[wi].Col, 0.16f), WithA(Warns[wi].Col, 0.75f), 1.f * Sc);
						ExoUI::DrawIcon(Out, L0 + 3, Geo, FVector2D(WX - CWd + 12.f * Sc, WCY), 10.f * Sc, FName(TEXT("warning")), Warns[wi].Col, 1.5f * Sc);
						DrawTextC(Out, L0 + 3, Geo, WX - CWd + 22.f * Sc, WCY, Warns[wi].Txt, 9.5f * Sc, Warns[wi].Col, true);
						WX -= CWd + 6.f * Sc;
					}
				}
				const float CellW = W2 / 5.f;
				struct FStat { FString Cap; FString Val; FLinearColor Col; };
				const FStat Stats[5] = {
					{ EXOLOC("Сейчас", "Now"), FmtPower(Veh.PowerW), ExoUI::ColAccentHi },
					{ EXOLOC("Средняя", "Average"), FmtPower(Veh.AvgPowerW), ExoUI::ColText },
					{ EXOLOC("Пик", "Peak"), FmtPower(Veh.PeakPowerW), ExoUI::ColStatOrange },
					{ EXOLOC("Макс. оценка", "Est. max"), FmtPower(EstW), ExoUI::ColCyan },
					{ EXOLOC("Запас", "Supply"), FmtPower(SupplyW), SupplyW + 1.f >= EstW ? ExoUI::ColGreen : (SupplyW < 1.f ? ExoUI::ColRed : ExoUI::ColStatOrange) },
				};
				for (int32 i = 0; i < 5; ++i)
				{
					const float SX = X2 + static_cast<float>(i) * CellW;
					if (i > 0)
					{
						ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(SX - 5.f * Sc, R.Y + 34.f * Sc), FVector2D(1.f * Sc, 30.f * Sc), WithA(ExoUI::ColBorder, 0.6f));
					}
					DrawTextC(Out, L0 + 2, Geo, SX, R.Y + 36.f * Sc, Stats[i].Cap, 9.f * Sc, ExoUI::ColTextFaint, true);
					DrawTextC(Out, L0 + 2, Geo, SX, R.Y + 54.f * Sc, Stats[i].Val, 13.5f * Sc, Stats[i].Col, true);
				}
				// power bar: now vs est. max (cyan tick) within max(supply, est. max)
				const float PBY = R.Y + 68.f * Sc;
				const float PBH = 8.f * Sc;
				const FRect PB(X2, PBY, W2, PBH);
				const float Denom = FMath::Max3(SupplyW, EstW, FMath::Max(Veh.PowerW, 1.f));
				ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(PB.X, PB.Y), FVector2D(PB.W, PB.H), PBH * 0.5f, FLinearColor(0.03f, 0.035f, 0.045f, 0.92f), WithA(ExoUI::ColBorderHi, 0.9f), 1.f * Sc);
				{
					const float NowFrac = FMath::Clamp(Veh.PowerW / Denom, 0.f, 1.f);
					if (NowFrac > 0.005f)
					{
						ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(PB.X + 1.f * Sc, PB.Y + 1.f * Sc), FVector2D(FMath::Max(NowFrac * (PB.W - 2.f * Sc), PBH - 2.f * Sc), PBH - 2.f * Sc), FMath::Max(1.f, PBH * 0.5f - 1.f * Sc), bDeficit || bNoPower ? ExoUI::ColStatOrange : ExoUI::ColAccent);
					}
					if (SupplyW > 0.5f && SupplyW < Denom - 0.5f)
					{
						const float Sx = PB.X + 1.f * Sc + FMath::Clamp(SupplyW / Denom, 0.f, 1.f) * (PB.W - 2.f * Sc);
						ExoUI::DrawRect(Out, L0 + 4, Geo, FVector2D(Sx - 1.f * Sc, PB.Y - 3.f * Sc), FVector2D(2.f * Sc, PB.H + 6.f * Sc), bDeficit ? ExoUI::ColRed : ExoUI::ColTextDim);
					}
					if (EstW > 0.5f)
					{
						const float Ex = PB.X + 1.f * Sc + FMath::Clamp(EstW / Denom, 0.f, 1.f) * (PB.W - 2.f * Sc);
						ExoUI::DrawRect(Out, L0 + 5, Geo, FVector2D(Ex - 0.75f * Sc, PB.Y - 3.f * Sc), FVector2D(1.5f * Sc, PB.H + 6.f * Sc), ExoUI::ColCyan);
					}
				}
				const float LCapY = R.Y + 93.f * Sc;
				FString LeftCap;
				FLinearColor LeftCol = ExoUI::ColTextDim;
				if (bNoPower)
				{
					LeftCap = EXOLOC("Энергии нет: движители не получат тягу", "No power: the drivetrain gets no thrust");
					LeftCol = ExoUI::ColRed;
				}
				else if (bDeficit)
				{
					LeftCap = FString::Printf(TEXT("%s %s — %s"), *EXOLOC("Запас ниже оценки на", "Supply is below the estimate by"), *FmtPower(EstW - SupplyW), *EXOLOC("тяга ограничена", "thrust is limited"));
					LeftCol = ExoUI::ColStatOrange;
				}
				else
				{
					LeftCap = EXOLOC("Запаса энергии хватает на полную тягу", "Power supply covers full thrust");
					LeftCol = bLowCharge ? ExoUI::ColStatOrange : ExoUI::ColGreen;
				}
				float CapMaxW = W2;
				if (S.CapacityWh > 1.f)
				{
					const FString BatTxt = FString::Printf(TEXT("%s: %s / %s (%d%%)"), *EXOLOC("Батареи", "Batteries"), *FmtWh(S.StoredWh), *FmtWh(S.CapacityWh), FMath::RoundToInt(100.f * FMath::Clamp(S.StoredWh / S.CapacityWh, 0.f, 1.f)));
					const float BatW = static_cast<float>(ExoUI::MeasureText(BatTxt, 9.5f * Sc, false).X);
					if (static_cast<float>(ExoUI::MeasureText(LeftCap, 9.5f * Sc, false).X) + BatW + 14.f * Sc <= W2)
					{
						DrawTextC(Out, L0 + 2, Geo, X2 + W2, LCapY, BatTxt, 9.5f * Sc, ExoUI::ColTextFaint, false, 1.0f);
						CapMaxW = W2 - BatW - 12.f * Sc;
					}
				}
				DrawTextC(Out, L0 + 2, Geo, X2, LCapY, ExoUI::Ellipsize(LeftCap, 9.5f * Sc, false, CapMaxW), 9.5f * Sc, LeftCol, false);
			}
		}

		// ======================================================== unit selector card
		{
			const FRect& R = O.SelectorCard;
			Card(R, FLinearColor(0.064f, 0.071f, 0.086f, 0.86f));
			const FString CapTxt = EXOLOC("ДВИЖИТЕЛИ", "VEHICLE UNITS");
			const float CapW = DrawTextC(Out, L0 + 2, Geo, R.X + 14.f * Sc, R.Y + 14.f * Sc, CapTxt, 10.f * Sc, ExoUI::ColTextFaint, true);
			// driving key legend, right-aligned on the caption row
			struct FLeg { FString Key; FString Desc; };
			const FLeg Legs[6] = {
				{ TEXT("W/S"), EXOLOC("газ / назад", "throttle / reverse") },
				{ TEXT("A/D"), EXOLOC("поворот", "steer") },
				{ EXOLOC("Пробел", "Space"), EXOLOC("тормоз", "brake") },
				{ TEXT("F"), EXOLOC("встать", "stand up") },
				{ TEXT("K"), EXOLOC("панель", "panel") },
				{ TEXT("T"), EXOLOC("фонарик", "flashlight") },
			};
			const float KeyFont = 9.f * Sc, KeyH = 17.f * Sc, DescFont = 9.5f * Sc;
			float KeyW[6];
			float TotalLegW = 0.f;
			for (int32 i = 0; i < 6; ++i)
			{
				KeyW[i] = FMath::Max(18.f * Sc, static_cast<float>(ExoUI::MeasureText(Legs[i].Key, KeyFont, true).X) + 9.f * Sc);
				TotalLegW += KeyW[i] + 4.f * Sc + static_cast<float>(ExoUI::MeasureText(Legs[i].Desc, DescFont, false).X) + (i > 0 ? 11.f * Sc : 0.f);
			}
			float LX = R.R() - 12.f * Sc - TotalLegW;
			if (LX >= R.X + 14.f * Sc + CapW + 14.f * Sc)
			{
				const float LegCY = R.Y + 14.f * Sc;
				for (int32 i = 0; i < 6; ++i)
				{
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(LX, LegCY - KeyH * 0.5f), FVector2D(KeyW[i], KeyH), 4.f * Sc, ExoUI::ColSlotHi, ExoUI::ColBorderHi, 1.f * Sc);
					DrawTextC(Out, L0 + 4, Geo, LX + KeyW[i] * 0.5f, LegCY, Legs[i].Key, KeyFont, ExoUI::ColText, true, 0.5f);
					LX += KeyW[i] + 4.f * Sc;
					LX += DrawTextC(Out, L0 + 4, Geo, LX, LegCY, Legs[i].Desc, DescFont, ExoUI::ColTextDim, false) + 11.f * Sc;
				}
			}
			// chips
			for (const FUnitChipVis& Ch : O.Chips)
			{
				const bool bSel = (Ch.Block == INDEX_NONE) ? O.bShowAll : (!O.bShowAll && Ch.Block == O.Selected);
				const bool bHov = Hover(Ch.Rect);
				const FLinearColor Fill = bSel ? ExoUI::ColAccent : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
				const FLinearColor Border = bSel ? ExoUI::ColAccentHi : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
				const FLinearColor TxtCol = bSel ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Ch.Rect.X, Ch.Rect.Y), FVector2D(Ch.Rect.W, Ch.Rect.H), Ch.Rect.H * 0.5f, Fill, Border, bSel ? 1.3f * Sc : 1.f * Sc);
				const float CCY = Ch.Rect.Y + Ch.Rect.H * 0.5f;
				if (Ch.Block == INDEX_NONE)
				{
					DrawTextC(Out, L0 + 4, Geo, Ch.Rect.X + Ch.Rect.W * 0.5f, CCY, Ch.Label, 11.f * Sc, TxtCol, true, 0.5f);
				}
				else
				{
					FLinearColor DotCol = ExoUI::ColTextFaint;
					if (S.Blocks.IsValidIndex(Ch.Block))
					{
						const FExoVehicleBlockState& VS = S.Blocks[Ch.Block].VehicleState;
						if (VS.bContact)
						{
							DotCol = FMath::Abs(VS.Slip) > 0.35f ? ExoUI::ColStatOrange : ExoUI::ColGreen;
						}
					}
					const float TW = static_cast<float>(ExoUI::MeasureText(Ch.Label, 11.f * Sc, true).X);
					const float GX = Ch.Rect.X + (Ch.Rect.W - (TW + 11.f * Sc)) * 0.5f;
					ExoUI::DrawCircle(Out, L0 + 4, Geo, FVector2D(GX + 3.f * Sc, CCY), 3.f * Sc, bSel ? FLinearColor(0.07f, 0.07f, 0.08f, 0.85f) : DotCol);
					DrawTextC(Out, L0 + 4, Geo, GX + 11.f * Sc, CCY, Ch.Label, 11.f * Sc, TxtCol, true);
				}
			}
		}

		// ======================================================== scroll view
		const FRect& V = O.View;
		Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));

		const float InnerX = O.UnitCard.X + 14.f * Sc;

		// ---- quick card: presets + global quick sliders
		{
			const FRect& QC = O.QuickCard;
			if (QC.B() > V.Y - 20.f * Sc && QC.Y < V.B() + 20.f * Sc)
			{
				Card(QC, FLinearColor(0.070f, 0.078f, 0.094f, 0.90f));
				DrawTextC(Out, L0 + 2, Geo, QC.X + 14.f * Sc, QC.Y + 24.f * Sc, EXOLOC("ПРЕСЕТЫ", "PRESETS"), 10.f * Sc, ExoUI::ColTextFaint, true);
				{
					const FString HintTxt = EXOLOC("Пресеты и быстрые ползунки применяются ко всем движителям", "Presets and quick sliders apply to all units");
					const float HW = static_cast<float>(ExoUI::MeasureText(HintTxt, 9.f * Sc, false).X);
					const float LastBtnR = O.Presets.Num() > 0 ? O.Presets.Last().Rect.R() : QC.X + 90.f * Sc;
					if (LastBtnR + 14.f * Sc + HW < QC.R() - 14.f * Sc)
					{
						DrawTextC(Out, L0 + 2, Geo, QC.R() - 14.f * Sc, QC.Y + 24.f * Sc, HintTxt, 9.f * Sc, ExoUI::ColTextFaint, false, 1.0f);
					}
				}
				for (const FPresetBtnVis& Btn : O.Presets)
				{
					const bool bHov = HoverInView(Btn.Rect);
					const FLinearColor Fill = Btn.bApplied ? FLinearColor(0.20f, 0.13f, 0.075f, 0.95f) : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
					const FLinearColor Border = Btn.bApplied ? ExoUI::ColAccent : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
					const FLinearColor TxtCol = Btn.bApplied ? ExoUI::ColAccentHi : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
					ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Btn.Rect.X, Btn.Rect.Y), FVector2D(Btn.Rect.W, Btn.Rect.H), 8.f * Sc, Fill, Border, Btn.bApplied ? 1.4f * Sc : 1.f * Sc);
					const FString Lbl = PresetLabel(Btn.Preset);
					const float BCY = Btn.Rect.Y + Btn.Rect.H * 0.5f;
					if (Btn.bApplied)
					{
						ExoUI::DrawIcon(Out, L0 + 4, Geo, FVector2D(Btn.Rect.X + 13.f * Sc, BCY), 10.f * Sc, FName(TEXT("check")), ExoUI::ColAccentHi, 1.8f * Sc);
						DrawTextC(Out, L0 + 4, Geo, Btn.Rect.X + Btn.Rect.W * 0.5f + 5.f * Sc, BCY, Lbl, 11.f * Sc, TxtCol, true, 0.5f);
					}
					else
					{
						DrawTextC(Out, L0 + 4, Geo, Btn.Rect.X + Btn.Rect.W * 0.5f, BCY, Lbl, 11.f * Sc, TxtCol, true, 0.5f);
					}
				}
				// kind tags + quick slider cells
				int32 PrevKind = 0;
				for (const FSliderVis& Sl : O.Sliders)
				{
					if (!Sl.bQuick || Sl.Row.B() < QC.Y - 2.f * Sc || Sl.Row.Y > QC.B() + 2.f * Sc)
					{
						continue;
					}
					if (Sl.KindMask != PrevKind)
					{
						PrevKind = Sl.KindMask;
						const FString Tag = Sl.KindMask == 1 ? EXOLOC("КОЛЁСА", "WHEELS") : EXOLOC("ГУСЕНИЦЫ", "TRACKS");
						DrawTextC(Out, L0 + 2, Geo, QC.X + 14.f * Sc, Sl.Row.Y + 20.f * Sc, Tag, 9.5f * Sc, ExoUI::ColStatOrange, true);
					}
					float Val = Sl.CurValue;
					const bool bDragThis = IsFieldDragging(Sl, Val);
					const bool bHovBand = bIn && Sl.Hit.Contains(MP) && V.Contains(MP) && !Sl.Minus.Contains(MP) && !Sl.Plus.Contains(MP) && !bDragActive;
					const float CY1 = Sl.Row.Y + 10.f * Sc;
					const FLinearColor LblCol = bDragThis ? ExoUI::ColAccentHi : (bHovBand ? ExoUI::ColText : ExoUI::ColTextDim);
					const float LW = DrawTextC(Out, L0 + 3, Geo, Sl.Row.X, CY1, QuickFieldLabel(Sl.Field), 10.f * Sc, LblCol, bDragThis);
					if (Sl.bMixed)
					{
						ExoUI::DrawCircle(Out, L0 + 4, Geo, FVector2D(Sl.Row.X + LW + 7.f * Sc, CY1), 2.5f * Sc, ExoUI::ColStatOrange);
					}
					FExoVehicleSettings Preview = Sl.Base;
					Preview.Set(Sl.Field, Val);
					FString ValTxt = FormatFieldSafe(Sl.Field, Preview);
					if (Sl.bMixed && !bDragThis)
					{
						ValTxt += TEXT(" *");
					}
					DrawTextC(Out, L0 + 3, Geo, Sl.ValueRight, CY1, ValTxt, 10.f * Sc, bDragThis ? ExoUI::ColAccentHi : (Sl.bModified ? ExoUI::ColAccentHi : ExoUI::ColText), true, 1.0f);
					PaintStepBtn(Sl.Minus, false, HoverInView(Sl.Minus) && !bDragActive);
					PaintStepBtn(Sl.Plus, true, HoverInView(Sl.Plus) && !bDragActive);
					PaintTrack(Sl, Val, bDragThis, bHovBand);
				}
			}
		}

		// ---- unit card
		{
			const FRect& UC = O.UnitCard;
			if (UC.B() > V.Y - 4.f * Sc && UC.Y < V.B() + 4.f * Sc)
			{
				Card(UC, FLinearColor(0.066f, 0.074f, 0.090f, 0.94f));
				if (O.bShowAll)
				{
					// ---------- all-units telemetry table
					const float TW = UC.W - 28.f * Sc;
					const float ColFrac[10] = { 0.055f, 0.255f, 0.435f, 0.510f, 0.625f, 0.730f, 0.815f, 0.900f, 1.000f, 1.0f };
					const float HeaderY = O.TableHeaderY + 12.f * Sc;
					const FString Heads[9] = {
						TEXT("#"),
						EXOLOC("ДВИЖИТЕЛЬ", "UNIT"),
						EXOLOC("ПОЛОЖЕНИЕ", "POSITION"),
						EXOLOC("ОПОРА", "CONTACT"),
						EXOLOC("НАГРУЗКА", "LOAD"),
						EXOLOC("ХОД", "TRAVEL"),
						EXOLOC("РУЛЬ", "STEER"),
						EXOLOC("СКОЛЬЖ.", "SLIP"),
						EXOLOC("ТОК", "POWER"),
					};
					for (int32 ci = 0; ci < 9; ++ci)
					{
						const float CXc = InnerX + ColFrac[ci] * TW;
						ExoUI::DrawText(Out, L0 + 2, Geo, FVector2D(CXc, HeaderY - 6.f * Sc), Heads[ci], 9.f * Sc, ExoUI::ColTextFaint, true);
					}
					ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(InnerX, O.TableHeaderY + 20.f * Sc), FVector2D(TW, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
					for (const FTableRowVis& Row : O.TableRows)
					{
						if (Row.Rect.B() < V.Y - 2.f * Sc || Row.Rect.Y > V.B() + 2.f * Sc)
						{
							continue;
						}
						if (!S.Blocks.IsValidIndex(Row.Block))
						{
							continue;
						}
						const FExoBlockInstance& Blk = S.Blocks[Row.Block];
						const FExoBlockDef* Def = ExoBlocks::Find(Blk.DefId);
						if (!Def)
						{
							continue;
						}
						const bool bHov = HoverInView(Row.Rect) && !bDragActive;
						if (bHov)
						{
							ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(Row.Rect.X - 4.f * Sc, Row.Rect.Y), FVector2D(TW + 8.f * Sc, Row.Rect.H), 6.f * Sc, FLinearColor(0.115f, 0.125f, 0.145f, 0.92f));
						}
						const float RCY = Row.Rect.Y + Row.Rect.H * 0.5f;
						const FUnitChipVis* Own = nullptr;
						for (const FUnitChipVis& Ch : O.Chips)
						{
							if (Ch.Block == Row.Block)
							{
								Own = &Ch;
								break;
							}
						}
						const FExoVehicleBlockState& VS = Blk.VehicleState;
						const bool bContact = VS.bContact != 0;
						const FLinearColor ConCol = bContact ? (FMath::Abs(VS.Slip) > 0.35f ? ExoUI::ColStatOrange : ExoUI::ColGreen) : ExoUI::ColTextFaint;
						FString Pos, Role;
						int32 Axle = 0, Side = 0;
						ComputeRole(S, O.Units, Row.Block, Pos, Role, Axle, Side);
						const float MaxW3 = (ColFrac[3] - ColFrac[2]) * TW - 8.f * Sc;
						// # chip
						if (Own)
						{
							const float PW = static_cast<float>(ExoUI::MeasureText(Own->Label, 10.f * Sc, true).X) + 14.f * Sc;
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(InnerX, RCY - 9.f * Sc), FVector2D(PW, 18.f * Sc), 9.f * Sc, FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.f * Sc);
							DrawTextC(Out, L0 + 4, Geo, InnerX + PW * 0.5f, RCY, Own->Label, 10.f * Sc, ExoUI::ColAccentHi, true, 0.5f);
						}
						DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[1] * TW, RCY, ExoUI::Ellipsize(ExoBlocks::DisplayName(Def->Id), 11.f * Sc, bHov, (ColFrac[2] - ColFrac[1]) * TW - 10.f * Sc), 11.f * Sc, bHov ? ExoUI::ColText : FLinearColor(0.92f, 0.93f, 0.95f, 1.f), bHov);
						DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[2] * TW, RCY, ExoUI::Ellipsize(Pos, 10.5f * Sc, false, MaxW3), 10.5f * Sc, ExoUI::ColTextDim, false);
						// contact dot + short text
						{
							const float CCX = InnerX + ColFrac[3] * TW;
							ExoUI::DrawCircle(Out, L0 + 3, Geo, FVector2D(CCX + 3.f * Sc, RCY), 3.f * Sc, ConCol);
							DrawTextC(Out, L0 + 3, Geo, CCX + 10.f * Sc, RCY, bContact ? EXOLOC("Да", "Yes") : EXOLOC("Нет", "No"), 10.5f * Sc, ConCol, false);
						}
						DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[4] * TW, RCY, FString::Printf(TEXT("%s %s"), *FmtNum(VS.LoadN / 1000.f, 2), *EXOLOC("кН", "kN")), 10.5f * Sc, ExoUI::ColText, false);
						DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[5] * TW, RCY, FString::Printf(TEXT("%+.1f %s"), VS.TravelCm, *EXOLOC("см", "cm")), 10.5f * Sc, ExoUI::ColText, false);
						if (Def->VehiclePart == EExoVehiclePart::Wheel)
						{
							DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[6] * TW, RCY, FString::Printf(TEXT("%+.0f°"), VS.SteerDeg), 10.5f * Sc, ExoUI::ColCyan, false);
						}
						else
						{
							DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[6] * TW, RCY, FString::Printf(TEXT("%d%%"), FMath::RoundToInt(FMath::Clamp(VS.Compression, 0.f, 1.f) * 100.f)), 10.5f * Sc, ExoUI::ColTextDim, false);
						}
						DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[7] * TW, RCY, FString::Printf(TEXT("%+.0f%%"), VS.Slip * 100.f), 10.5f * Sc, FMath::Abs(VS.Slip) > 0.35f ? ExoUI::ColStatOrange : ExoUI::ColText, false);
						DrawTextC(Out, L0 + 3, Geo, InnerX + ColFrac[8] * TW, RCY, FmtPower(VS.PowerW), 10.5f * Sc, VS.PowerW > 0.5f ? ExoUI::ColAccentHi : ExoUI::ColTextDim, false);
					}
				}
				else if (S.Blocks.IsValidIndex(O.Selected))
				{
					// ---------- selected unit
					const FExoBlockInstance& BlkB = S.Blocks[O.Selected];
					const FExoBlockDef* Def = ExoBlocks::Find(BlkB.DefId);
					if (Def)
					{
						// header
						const float HX = UC.X + 14.f * Sc;
						const float HY = UC.Y + 11.f * Sc;
						ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(HX, HY), FVector2D(42.f * Sc, 42.f * Sc), 10.f * Sc, FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.f * Sc);
						ExoUI::DrawItemIcon(Out, L0 + 3, Geo, FVector2D(HX + 21.f * Sc, HY + 21.f * Sc), 32.f * Sc, Def->IconId, Def->Tint, 1.f);
						const FUnitChipVis* OwnChip = nullptr;
						for (const FUnitChipVis& Ch : O.Chips)
						{
							if (Ch.Block == O.Selected)
							{
								OwnChip = &Ch;
								break;
							}
						}
						const float NX = HX + 52.f * Sc;
						const float Row1CY = UC.Y + 26.f * Sc;
						float TX = NX;
						TX += DrawTextC(Out, L0 + 3, Geo, TX, Row1CY, ExoBlocks::DisplayName(Def->Id), 15.f * Sc, ExoUI::ColText, true) + 8.f * Sc;
						if (OwnChip)
						{
							const float PW = static_cast<float>(ExoUI::MeasureText(OwnChip->Label, 10.5f * Sc, true).X) + 16.f * Sc;
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(TX, Row1CY - 10.f * Sc), FVector2D(PW, 20.f * Sc), 10.f * Sc, ExoUI::ColAccent, ExoUI::ColAccentHi, 1.f * Sc);
							DrawTextC(Out, L0 + 4, Geo, TX + PW * 0.5f, Row1CY, OwnChip->Label, 10.5f * Sc, FLinearColor(0.07f, 0.07f, 0.08f, 1.f), true, 0.5f);
							TX += PW + 7.f * Sc;
						}
						FString Pos, Role;
						int32 Axle = 0, Side = 0;
						ComputeRole(S, O.Units, O.Selected, Pos, Role, Axle, Side);
						auto Pill = [&](const FString& Txt, const FLinearColor& Fill, const FLinearColor& Border, const FLinearColor& TxtCol)
						{
							const float PW = static_cast<float>(ExoUI::MeasureText(Txt, 10.f * Sc, true).X) + 18.f * Sc;
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(TX, Row1CY - 10.f * Sc), FVector2D(PW, 20.f * Sc), 10.f * Sc, Fill, Border, 1.f * Sc);
							DrawTextC(Out, L0 + 4, Geo, TX + PW * 0.5f, Row1CY, Txt, 10.f * Sc, TxtCol, true, 0.5f);
							TX += PW + 6.f * Sc;
						};
						if (!Pos.IsEmpty())
						{
							Pill(Pos, FLinearColor(0.11f, 0.13f, 0.16f, 0.92f), ExoUI::ColBorderHi, ExoUI::ColText);
						}
						if (!Role.IsEmpty())
						{
							Pill(Role, FLinearColor(0.09f, 0.11f, 0.14f, 0.92f), ExoUI::ColBorder, ExoUI::ColTextDim);
						}
						// right: size + block number
						const FString SizeTxt = Def->VehiclePart == EExoVehiclePart::Wheel
							? FString::Printf(TEXT("%s %d %s"), *EXOLOC("диаметр", "diameter"), FMath::Max(1, Def->VehicleSizeBlocks), *EXOLOC("бл.", "blk"))
							: FString::Printf(TEXT("%s %d×%d %s"), *EXOLOC("размер", "size"), FMath::Max(1, Def->VehicleWidthBlocks), FMath::Max(1, Def->VehicleSizeBlocks), *EXOLOC("бл.", "blk"));
						const FString BlkPill = FString::Printf(TEXT("%s #%d"), *EXOLOC("Блок", "Block"), O.Selected);
						const float BPW = static_cast<float>(ExoUI::MeasureText(BlkPill, 10.f * Sc, true).X) + 18.f * Sc;
						const float RightEdge = UC.R() - 14.f * Sc;
						ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RightEdge - BPW, Row1CY - 10.f * Sc), FVector2D(BPW, 20.f * Sc), 10.f * Sc, FLinearColor(0.075f, 0.085f, 0.102f, 0.92f), ExoUI::ColBorder, 1.f * Sc);
						DrawTextC(Out, L0 + 4, Geo, RightEdge - BPW * 0.5f, Row1CY, BlkPill, 10.f * Sc, ExoUI::ColTextDim, true, 0.5f);
						const float SizeW = DrawTextC(Out, L0 + 3, Geo, RightEdge - BPW - 8.f * Sc, Row1CY, SizeTxt, 10.f * Sc, ExoUI::ColTextFaint, false, 1.0f);

						// live telemetry row
						const float Row2CY = UC.Y + 61.f * Sc;
						const FExoVehicleBlockState& VS = BlkB.VehicleState;
						const float* EstP = Veh.EstMaxPowerByBlock.Find(O.Selected);
						float MaxX2 = RightEdge;
						if (EstP && *EstP > 0.5f)
						{
							const FString EstTxt = FString::Printf(TEXT("%s: %s"), *EXOLOC("Оценка макс.", "Est. max"), *FmtPower(*EstP));
							const float EW = static_cast<float>(ExoUI::MeasureText(EstTxt, 9.5f * Sc, false).X);
							DrawTextC(Out, L0 + 3, Geo, RightEdge, Row2CY, EstTxt, 9.5f * Sc, ExoUI::ColTextFaint, false, 1.0f);
							MaxX2 = RightEdge - EW - 14.f * Sc;
						}
						MaxX2 = FMath::Min(MaxX2, RightEdge - BPW - 8.f * Sc - SizeW - 14.f * Sc);
						float SX2 = NX;
						auto Metric = [&](bool bDot, const FLinearColor& DotCol, const FString& Label, const FString& Value, const FLinearColor& ValCol)
						{
							const float LW = static_cast<float>(ExoUI::MeasureText(Label, 9.5f * Sc, false).X);
							const float VW = static_cast<float>(ExoUI::MeasureText(Value, 10.5f * Sc, true).X);
							const float Need = (bDot ? 9.f * Sc : 0.f) + LW + 4.f * Sc + VW + 14.f * Sc;
							if (SX2 + Need > MaxX2)
							{
								return;
							}
							if (bDot)
							{
								ExoUI::DrawCircle(Out, L0 + 3, Geo, FVector2D(SX2 + 3.f * Sc, Row2CY), 3.f * Sc, DotCol);
								SX2 += 9.f * Sc;
							}
							SX2 += DrawTextC(Out, L0 + 3, Geo, SX2, Row2CY, Label, 9.5f * Sc, ExoUI::ColTextFaint, false) + 4.f * Sc;
							SX2 += DrawTextC(Out, L0 + 3, Geo, SX2, Row2CY, Value, 10.5f * Sc, ValCol, true) + 14.f * Sc;
						};
						const bool bContact = VS.bContact != 0;
						const bool bSlipping = FMath::Abs(VS.Slip) > 0.35f;
						const FLinearColor ConCol = bContact ? (bSlipping ? ExoUI::ColStatOrange : ExoUI::ColGreen) : ExoUI::ColTextFaint;
						Metric(true, ConCol, EXOLOC("Опора", "Contact"), bContact ? EXOLOC("В опоре", "On ground") : EXOLOC("В воздухе", "Airborne"), bContact ? ConCol : ExoUI::ColTextDim);
						Metric(false, ConCol, EXOLOC("Нагрузка", "Load"), FString::Printf(TEXT("%s %s"), *FmtNum(VS.LoadN / 1000.f, 2), *EXOLOC("кН", "kN")), ExoUI::ColText);
						Metric(false, ConCol, EXOLOC("Ход", "Travel"), FString::Printf(TEXT("%+.1f %s"), VS.TravelCm, *EXOLOC("см", "cm")), ExoUI::ColText);
						if (Def->VehiclePart == EExoVehiclePart::Wheel)
						{
							Metric(false, ConCol, EXOLOC("Руль", "Steer"), FString::Printf(TEXT("%+.0f°"), VS.SteerDeg), ExoUI::ColCyan);
						}
						else
						{
							Metric(false, ConCol, EXOLOC("Сжатие", "Compress"), FString::Printf(TEXT("%d%%"), FMath::RoundToInt(FMath::Clamp(VS.Compression, 0.f, 1.f) * 100.f)), ExoUI::ColText);
						}
						Metric(false, ConCol, EXOLOC("Скольжение", "Slip"), FString::Printf(TEXT("%+.0f%%"), VS.Slip * 100.f), bSlipping ? ExoUI::ColStatOrange : ExoUI::ColText);
						Metric(false, ConCol, EXOLOC("Ток", "Power"), FmtPower(VS.PowerW), VS.PowerW > 0.5f ? ExoUI::ColAccentHi : ExoUI::ColTextDim);
						ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(UC.X + 14.f * Sc, UC.Y + O.UnitHeaderH - 6.f * Sc), FVector2D(UC.W - 28.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));

						// section captions
						for (const FSectionCaption& Cap : O.Captions)
						{
							if (Cap.Rect.B() < V.Y - 2.f * Sc || Cap.Rect.Y > V.B() + 2.f * Sc)
							{
								continue;
							}
							const FString T = SectionLabel(Cap.Section);
							const float CYC = Cap.Rect.Y + 14.f * Sc;
							const float TW = DrawTextC(Out, L0 + 2, Geo, Cap.Rect.X, CYC, T, 10.f * Sc, ExoUI::ColStatOrange, true);
							ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(Cap.Rect.X + TW + 10.f * Sc, CYC - 0.5f * Sc), FVector2D(FMath::Max(0.f, Cap.Rect.W - TW - 10.f * Sc), 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
						}

						// row labels + hints
						for (const FRowVis& RV : O.Rows)
						{
							if (RV.Row.B() < V.Y - 2.f * Sc || RV.Row.Y > V.B() + 2.f * Sc)
							{
								continue;
							}
							const bool bDragThis = bDragActive && DragBlock == O.Selected && DragField == RV.Field;
							const bool bHov = HoverInView(RV.Row) && !bDragActive;
							const FLinearColor LblCol = bDragThis ? ExoUI::ColAccentHi : (bHov ? FLinearColor(1.f, 1.f, 1.f, 1.f) : ExoUI::ColText);
							DrawTextC(Out, L0 + 3, Geo, RV.Row.X, RV.RowCY - 8.f * Sc, ExoUI::Ellipsize(FieldLabelSafe(RV.Field), 12.f * Sc, true, RV.LabelMaxW), 12.f * Sc, LblCol, true);
							DrawTextC(Out, L0 + 3, Geo, RV.Row.X, RV.RowCY + 11.f * Sc, ExoUI::Ellipsize(FieldHint(RV.Field), 9.5f * Sc, false, RV.LabelMaxW), 9.5f * Sc, HoverInView(RV.Row) ? ExoUI::ColTextDim : ExoUI::ColTextFaint, false);
						}

						// continuous sliders
						for (const FSliderVis& Sl : O.Sliders)
						{
							if (Sl.bQuick || Sl.Block != O.Selected || Sl.Row.B() < V.Y - 2.f * Sc || Sl.Row.Y > V.B() + 2.f * Sc)
							{
								continue;
							}
							float Val = Sl.CurValue;
							const bool bDragThis = IsFieldDragging(Sl, Val);
							const bool bHovBand = bIn && Sl.Hit.Contains(MP) && V.Contains(MP) && !Sl.Minus.Contains(MP) && !Sl.Plus.Contains(MP) && !bDragActive;
							FExoVehicleSettings Preview = Sl.Base;
							Preview.Set(Sl.Field, Val);
							DrawTextC(Out, L0 + 4, Geo, Sl.ValueRight, Sl.Row.Y + 19.f * Sc, FormatFieldSafe(Sl.Field, Preview), 12.5f * Sc, bDragThis ? ExoUI::ColAccentHi : (Sl.bModified ? ExoUI::ColAccentHi : ExoUI::ColText), true, 1.0f);
							PaintStepBtn(Sl.Minus, false, HoverInView(Sl.Minus) && !bDragActive);
							PaintStepBtn(Sl.Plus, true, HoverInView(Sl.Plus) && !bDragActive);
							PaintTrack(Sl, Val, bDragThis, bHovBand);
						}

						// discrete chips
						for (const FChipVis& Chip : O.ChipsField)
						{
							const float CCY = Chip.Rect.Y + Chip.Rect.H * 0.5f;
							if (CCY < V.Y - 6.f * Sc || CCY > V.B() + 6.f * Sc)
							{
								continue;
							}
							const bool bHov = HoverInView(Chip.Rect) && !bDragActive;
							const FLinearColor Fill = Chip.bActive ? ExoUI::ColAccent : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
							const FLinearColor Border = Chip.bActive ? ExoUI::ColAccentHi : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
							const FLinearColor TxtCol = Chip.bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Chip.Rect.X, Chip.Rect.Y), FVector2D(Chip.Rect.W, Chip.Rect.H), Chip.Rect.H * 0.5f, Fill, Border, Chip.bActive ? 1.3f * Sc : 1.f * Sc);
							DrawTextC(Out, L0 + 4, Geo, Chip.Rect.X + Chip.Rect.W * 0.5f, CCY, ExoUI::Ellipsize(ChipLabel(Chip.Field, Chip.Value), 11.f * Sc, true, Chip.Rect.W - 10.f * Sc), 11.f * Sc, TxtCol, true, 0.5f);
						}

						// reset-to-default buttons
						for (const FResetVis& Rs : O.Resets)
						{
							if (Rs.Rect.B() < V.Y - 2.f * Sc || Rs.Rect.Y > V.B() + 2.f * Sc)
							{
								continue;
							}
							const bool bHov = HoverInView(Rs.Rect) && !bDragActive;
							ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Rs.Rect.X, Rs.Rect.Y), FVector2D(Rs.Rect.W, Rs.Rect.H), 6.f * Sc,
								bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot, Rs.bEnabled && bHov ? WithA(ExoUI::ColAccent, 0.85f) : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder), 1.f * Sc);
							ExoUI::DrawIcon(Out, L0 + 4, Geo, Rs.Rect.Center(), Rs.Rect.W * 0.56f, FName(TEXT("rotate")), Rs.bEnabled ? (bHov ? ExoUI::ColAccentHi : ExoUI::ColText) : ExoUI::ColTextFaint, 1.8f * Sc);
						}

						// power note
						for (int32 li = 0; li < O.NoteLines.Num(); ++li)
						{
							const float NY = O.NoteY + static_cast<float>(li) * 13.f * Sc + 10.f * Sc;
							if (NY < V.Y - 10.f * Sc || NY > V.B() + 10.f * Sc)
							{
								continue;
							}
							DrawTextC(Out, L0 + 2, Geo, InnerX, NY, O.NoteLines[li], 9.5f * Sc, ExoUI::ColTextFaint, false);
						}
					}
				}
			}
		}
		Out.PopClip();

		// ---- scrollbar
		if (O.MaxScroll > 0.5f)
		{
			const float TrackW = 3.5f * Sc;
			const float TrackX = V.R() - 4.f * Sc;
			const float ContentH = V.H + O.MaxScroll;
			const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 30.f * Sc, V.H);
			const float ThumbY = V.Y + (V.H - ThumbH) * FMath::Clamp(O.Scroll / FMath::Max(O.MaxScroll, 1.f), 0.f, 1.f);
			const bool bHovBar = bIn && MP.X >= V.R() - 11.f * Sc && MP.X <= V.R() + 3.f * Sc && MP.Y >= V.Y && MP.Y <= V.B();
			ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(TrackX, V.Y), FVector2D(TrackW, V.H), TrackW * 0.5f, FLinearColor(1.f, 1.f, 1.f, 0.07f));
			ExoUI::DrawRounded(Out, L0 + 7, Geo, FVector2D(TrackX, ThumbY), FVector2D(TrackW, ThumbH), TrackW * 0.5f,
				bScrollDrag ? ExoUI::ColAccent : (bHovBar ? FLinearColor(1.f, 1.f, 1.f, 0.46f) : FLinearColor(1.f, 0.62f, 0.32f, 0.40f)));
		}
	}

	// ================================================================================================================ Stage 6.0: 3D card paint
	namespace
	{
		FString JointLiveSummary(ExoJoints::EExoJointKind Kind, const ExoJoints::FExoJointSettings& St, const ExoJoints::FExoJointState& Ss)
		{
			switch (Kind)
			{
			case ExoJoints::EExoJointKind::Rotor:
			{
				const float Rpm = Ss.AngularSpeedDegS / 6.f;
				FString T = FString::Printf(TEXT("%s %+.0f° · %+.0f°/с (%+.0f %s)"), *EXOLOC("Угол", "Angle"), Ss.AngleDeg, Ss.AngularSpeedDegS, Rpm, *EXOLOC("об/мин", "RPM"));
				if (Ss.bMoving) { T += EXOLOC(" · вращается", " · spinning"); }
				return T;
			}
			case ExoJoints::EExoJointKind::Hinge:
				return FString::Printf(TEXT("%s %+.1f° · %s %+.1f°"), *EXOLOC("Угол", "Angle"), Ss.AngleDeg, *EXOLOC("Цель", "Target"), JointToFloat(St.TargetAngleDeg));
			case ExoJoints::EExoJointKind::Piston:
				return FString::Printf(TEXT("%s %.0f / %.0f %s · %s"), *EXOLOC("Выдвижение", "Extension"), Ss.ExtensionCm, JointToFloat(St.MaxExtensionCm), *EXOLOC("см", "cm"),
					*(Ss.bMoving ? EXOLOC("в движении", "moving") : EXOLOC("стоп", "stopped")));
			default:
				return FString();
			}
		}

		FString JointBtnLabel(int32 Action)
		{
			switch (Action)
			{
			case 1: return EXOLOC("Выдвинуть", "Extend");
			case 2: return EXOLOC("Втянуть", "Retract");
			case 3: return EXOLOC("Стоп", "Stop");
			case 4: return EXOLOC("Стоп", "Stop");
			default: return FString();
			}
		}

		/** " b<block>:k<kind>@<canvas x>,<canvas y>" for the interactive parts (QA / live diagnostics; canvas px == client px at 1080p). */
		FString DescribeSceneParts(const ExoView3D::FScene& Scene)
		{
			FString T;
			for (const ExoView3D::FPart2D& Pt : Scene.Parts)
			{
				if (ExoView3D::PickPriority(Pt.Kind) <= 0)
				{
					continue;
				}
				T += FString::Printf(TEXT(" b%d:k%d@%.0f,%.0f"), Pt.BlockIndex, static_cast<int32>(Pt.Kind), Pt.Center.X, Pt.Center.Y);
				if (T.Len() > 260)
				{
					break;
				}
			}
			return T;
		}
	}

	void FVehiclePanel::Paint3DCard(FSlateWindowElementList& Out, int32 L0, const FGeometry& Geo, const FExoStructure& S, const FVector2D& MP, bool bIn) const
	{
		const FLayout& O = L;
		const float Sc = O.Scale;
		const FRect& LC = O.Card3D;
		const FRect& CV = O.Canvas3D;
		const FRect& QC = O.QuickCard3D;
		const FRect& StripR = O.SteerStrip;
		auto Hov = [&](const FRect& R) { return bIn && R.Contains(MP); };

		// ---- card frame
		ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(LC.X, LC.Y), FVector2D(LC.W, LC.H), 12.f * Sc, FLinearColor(0.060f, 0.067f, 0.082f, 0.92f), ExoUI::ColBorder, 1.f * Sc);

		// ---- header: title + selected joint chip + reset view button
		{
			const float HY = LC.Y + 15.f * Sc;
			float TX = LC.X + 14.f * Sc;
			TX += DrawTextC(Out, L0 + 8, Geo, TX, HY, EXOLOC("3D-ПРОЕКЦИЯ", "3D PROJECTION"), 10.f * Sc, ExoUI::ColTextFaint, true) + 8.f * Sc;
			if (O.SelectedJoint != INDEX_NONE && S.Blocks.IsValidIndex(O.SelectedJoint))
			{
				const FExoBlockDef* JDef = ExoBlocks::Find(S.Blocks[O.SelectedJoint].DefId);
				const ExoJoints::EExoJointKind JK = JDef ? ExoJoints::KindForFamily(JDef->Family) : ExoJoints::EExoJointKind::None;
				const FString SelTxt = FString::Printf(TEXT("%s · %s #%d"), *JointKindLabel(JK), *EXOLOC("блок", "block"), O.SelectedJoint);
				const float MaxTW = O.ResetViewBtn.X - 8.f * Sc - TX;
				DrawTextC(Out, L0 + 8, Geo, TX, HY, ExoUI::Ellipsize(SelTxt, 10.f * Sc, true, FMath::Max(20.f * Sc, MaxTW)), 10.f * Sc, ExoUI::ColAccentHi, true);
			}
			else if (O.ActuatorBlock != INDEX_NONE)
			{
				const FString SelTxt = FString::Printf(TEXT("%s #%d"), *EXOLOC("Рулевой шарнир:", "Steering hinge:"), O.ActuatorBlock);
				DrawTextC(Out, L0 + 8, Geo, TX, HY, ExoUI::Ellipsize(SelTxt, 10.f * Sc, true, FMath::Max(20.f * Sc, O.ResetViewBtn.X - 8.f * Sc - TX)), 10.f * Sc, ExoUI::ColCyan, true);
			}
			const bool bHovReset = Hov(O.ResetViewBtn);
			ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(O.ResetViewBtn.X, O.ResetViewBtn.Y), FVector2D(O.ResetViewBtn.W, O.ResetViewBtn.H), 7.f * Sc,
				bHovReset ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHovReset ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
			DrawTextC(Out, L0 + 9, Geo, O.ResetViewBtn.X + O.ResetViewBtn.W * 0.5f, O.ResetViewBtn.Y + O.ResetViewBtn.H * 0.5f, EXOLOC("Сброс", "Reset"), 9.5f * Sc, bHovReset ? ExoUI::ColText : ExoUI::ColTextDim, true, 0.5f);
		}

		// ---- canvas: dark inset + projected scene + overlays
		{
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(CV.X, CV.Y), FVector2D(CV.W, CV.H), 9.f * Sc, FLinearColor(0.028f, 0.032f, 0.044f, 0.97f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
			// projected scene + throttled paint diagnostics (faces / custom-vert count / white-brush resource handle)
			bool bHandleValid = false;
			const int32 Verts3D = ExoView3D::PaintScene(Out, L0 + 2, Geo, Scene3D, Sc, static_cast<float>(FPlatformTime::Seconds()), MP, bIn, bOrbitActive && bOrbitMoved, &bHandleValid);
			{
				const double NowLog = FPlatformTime::Seconds();
				if (NowLog - Last3DLogTime > 0.25 && (Scene3D.Key != LastLogged3DKey || Scene3D.Faces.Num() != LastLogged3DFaces))
				{
					Last3DLogTime = NowLog;
					LastLogged3DKey = Scene3D.Key;
					LastLogged3DFaces = Scene3D.Faces.Num();
					UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: scene faces=%d verts=%d handle=%s canvas=(%.0f,%.0f,%.0f,%.0f) focus=%d yaw=%.1f pitch=%.1f zoom=%.2f"),
						Scene3D.Faces.Num(), Verts3D, bHandleValid ? TEXT("valid") : TEXT("invalid"), CV.X, CV.Y, CV.W, CV.H, Scene3D.FocusBlock, Cam3D.YawDeg, Cam3D.PitchDeg, Cam3D.Zoom);
					UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: parts%s"), *DescribeSceneParts(Scene3D));
				}
			}
			// overlays
			const FString Hint = EXOLOC("ЛКМ — вращать · клик — выбрать · колесо — масштаб", "Drag — rotate · click — select · wheel — zoom");
			DrawTextC(Out, L0 + 10, Geo, CV.X + 8.f * Sc, CV.B() - 10.f * Sc, ExoUI::Ellipsize(Hint, 8.5f * Sc, false, CV.W - 16.f * Sc), 8.5f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.42f), false);
			if (Scene3D.Faces.Num() == 0)
			{
				DrawTextC(Out, L0 + 10, Geo, CV.X + CV.W * 0.5f, CV.Y + CV.H * 0.5f, EXOLOC("В постройке пока нет блоков", "The structure has no blocks yet"), 10.5f * Sc, ExoUI::ColTextDim, false, 0.5f);
			}
			else
			{
				const FString CamTxt = FString::Printf(TEXT("%d° / %d° · ×%.1f"), FMath::RoundToInt(Cam3D.YawDeg), FMath::RoundToInt(Cam3D.PitchDeg), Cam3D.Zoom);
				DrawTextC(Out, L0 + 10, Geo, CV.R() - 8.f * Sc, CV.Y + 11.f * Sc, CamTxt, 8.5f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.34f), false, 1.0f);
			}
			// orange corner ticks for a "viewport" look
			const FLinearColor Tick = WithA(ExoUI::ColAccent, 0.55f);
			const float TL = 12.f * Sc;
			ExoUI::DrawLine(Out, L0 + 10, Geo, FVector2D(CV.X + 4.f * Sc, CV.Y + 4.f * Sc + TL), FVector2D(CV.X + 4.f * Sc, CV.Y + 4.f * Sc), Tick, 1.6f * Sc);
			ExoUI::DrawLine(Out, L0 + 10, Geo, FVector2D(CV.X + 4.f * Sc, CV.Y + 4.f * Sc), FVector2D(CV.X + 4.f * Sc + TL, CV.Y + 4.f * Sc), Tick, 1.6f * Sc);
			ExoUI::DrawLine(Out, L0 + 10, Geo, FVector2D(CV.R() - 4.f * Sc, CV.B() - 4.f * Sc - TL), FVector2D(CV.R() - 4.f * Sc, CV.B() - 4.f * Sc), Tick, 1.6f * Sc);
			ExoUI::DrawLine(Out, L0 + 10, Geo, FVector2D(CV.R() - 4.f * Sc, CV.B() - 4.f * Sc), FVector2D(CV.R() - 4.f * Sc - TL, CV.B() - 4.f * Sc), Tick, 1.6f * Sc);
		}

		// ---- steering assignment strip: actuator banner + "disable steering on all wheels" action
		{
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(StripR.X, StripR.Y), FVector2D(StripR.W, StripR.H), 7.f * Sc, FLinearColor(0.070f, 0.078f, 0.094f, 0.90f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
			const float CYs = StripR.Y + StripR.H * 0.5f;
			const bool bHasAct = O.ActuatorBlock != INDEX_NONE;
			ExoUI::DrawCircle(Out, L0 + 8, Geo, FVector2D(StripR.X + 12.f * Sc, CYs), 3.5f * Sc, bHasAct ? ExoUI::ColCyan : ExoUI::ColTextFaint);
			const FString Txt = bHasAct
				? FString::Printf(TEXT("%s #%d"), *EXOLOC("Рулевой шарнир:", "Steering hinge:"), O.ActuatorBlock)
				: FString(EXOLOC("Рулевой шарнир не назначен", "No steering hinge assigned"));
			const float MaxTW = O.SteerBtn.X - 8.f * Sc - (StripR.X + 20.f * Sc);
			DrawTextC(Out, L0 + 9, Geo, StripR.X + 20.f * Sc, CYs, ExoUI::Ellipsize(Txt, 10.f * Sc, true, FMath::Max(20.f * Sc, MaxTW)), 10.f * Sc, bHasAct ? ExoUI::ColCyan : ExoUI::ColTextDim, bHasAct);
			const bool bHov = Hov(O.SteerBtn);
			const FLinearColor BF = O.bCanDisableWheelSteer ? (bHov ? FLinearColor(0.22f, 0.14f, 0.075f, 0.98f) : FLinearColor(0.14f, 0.105f, 0.07f, 0.95f)) : FLinearColor(0.075f, 0.083f, 0.10f, 0.9f);
			const FLinearColor BB = O.bCanDisableWheelSteer ? ExoUI::ColAccentLine : WithA(ExoUI::ColBorder, 0.8f);
			const FLinearColor BT = O.bCanDisableWheelSteer ? (bHov ? ExoUI::ColAccentHi : FLinearColor(1.f, 0.72f, 0.42f, 1.f)) : ExoUI::ColTextFaint;
			ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(O.SteerBtn.X, O.SteerBtn.Y), FVector2D(O.SteerBtn.W, O.SteerBtn.H), 6.f * Sc, BF, BB, 1.f * Sc);
			const FString BLbl = O.bCanDisableWheelSteer
				? FString::Printf(TEXT("%s (%d)"), *EXOLOC("Отключить руль у колёс", "Disable wheel steering"), O.NumSteeringWheels)
				: FString(EXOLOC("Руль у колёс отключён", "Wheel steering is off"));
			DrawTextC(Out, L0 + 9, Geo, O.SteerBtn.X + O.SteerBtn.W * 0.5f, CYs, ExoUI::Ellipsize(BLbl, 9.5f * Sc, true, O.SteerBtn.W - 10.f * Sc), 9.5f * Sc, BT, true, 0.5f);
		}

		// ---- quick card: selected joint fields / selected wheel steering / hint
		{
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(QC.X, QC.Y), FVector2D(QC.W, QC.H), 9.f * Sc, FLinearColor(0.072f, 0.080f, 0.097f, 0.94f), WithA(ExoUI::ColBorder, 0.95f), 1.f * Sc);
			Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(QC.W + 1.f * Sc, QC.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(QC.X, QC.Y)))));
			const float X0 = QC.X + 2.f * Sc;
			const float XR = QC.R() - 2.f * Sc;
			const float W = XR - X0;
			const float LabelW = FMath::Clamp(W * 0.36f, 88.f * Sc, 190.f * Sc);
			const float CtrlX = X0 + LabelW + 8.f * Sc;

			if (O.SelectedJoint != INDEX_NONE && S.Blocks.IsValidIndex(O.SelectedJoint))
			{
				const FExoBlockInstance& JB = S.Blocks[O.SelectedJoint];
				const FExoBlockDef* JDef = ExoBlocks::Find(JB.DefId);
				const ExoJoints::EExoJointKind Kind = JDef ? ExoJoints::KindForFamily(JDef->Family) : ExoJoints::EExoJointKind::None;
				// title + live summary
				const FString Title = FString::Printf(TEXT("%s · %s #%d"), *JointKindLabel(Kind).ToUpper(), *EXOLOC("БЛОК", "BLOCK"), O.SelectedJoint);
				DrawTextC(Out, L0 + 9, Geo, X0, QC.Y + 14.f * Sc, Title, 10.f * Sc, ExoUI::ColAccentHi, true);
				const FString Live = JointLiveSummary(Kind, JB.Joint, JB.JointState);
				const float LiveMaxW = QC.W - 24.f * Sc - (Kind == ExoJoints::EExoJointKind::Rotor ? 76.f * Sc : 0.f);
				const float TitleW = static_cast<float>(ExoUI::MeasureText(Title, 10.f * Sc, true).X);
				if (TitleW + 12.f * Sc < LiveMaxW)
				{
					DrawTextC(Out, L0 + 9, Geo, XR, QC.Y + 14.f * Sc, ExoUI::Ellipsize(Live, 9.f * Sc, false, FMath::Max(20.f * Sc, LiveMaxW - TitleW - 8.f * Sc)), 9.f * Sc, ExoUI::ColTextDim, false, 1.0f);
				}

				// action buttons (piston extend/retract/stop row, rotor stop in header)
				for (const FJointBtnVis& B : O.JBtns)
				{
					const bool bHov = Hov(B.Rect);
					const bool bPrimary = B.Action == 1 || B.Action == 4;
					const FLinearColor BF = bPrimary ? (bHov ? FLinearColor(0.22f, 0.14f, 0.075f, 0.98f) : FLinearColor(0.14f, 0.105f, 0.07f, 0.95f)) : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
					const FLinearColor BB = bPrimary ? ExoUI::ColAccentLine : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
					const FLinearColor BT = bPrimary ? (bHov ? ExoUI::ColAccentHi : FLinearColor(1.f, 0.72f, 0.42f, 1.f)) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
					ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(B.Rect.X, B.Rect.Y), FVector2D(B.Rect.W, B.Rect.H), 6.f * Sc, BF, BB, 1.f * Sc);
					DrawTextC(Out, L0 + 9, Geo, B.Rect.X + B.Rect.W * 0.5f, B.Rect.Y + B.Rect.H * 0.5f, ExoUI::Ellipsize(JointBtnLabel(B.Action), 9.5f * Sc, true, B.Rect.W - 8.f * Sc), 9.5f * Sc, BT, true, 0.5f);
				}

				// discrete chips
				for (const FJointChipVis& Chip : O.JChips)
				{
					const float CCY = Chip.Rect.Y + Chip.Rect.H * 0.5f;
					// field label for the chip row (once per row)
					bool bFirstOfRow = true;
					for (const FJointChipVis& Other : O.JChips)
					{
						if (&Other != &Chip && Other.Field == Chip.Field && FMath::IsNearlyEqual(Other.Rect.Y, Chip.Rect.Y, 0.5f))
						{
							if (Other.Rect.X < Chip.Rect.X) { bFirstOfRow = false; break; }
						}
					}
					if (bFirstOfRow)
					{
						DrawTextC(Out, L0 + 9, Geo, X0, CCY, ExoUI::Ellipsize(JointFieldLabelSafe(Chip.Field), 10.5f * Sc, true, LabelW), 10.5f * Sc, ExoUI::ColText, true);
					}
					const bool bHov = Hov(Chip.Rect);
					const FLinearColor Fill = Chip.bActive ? ExoUI::ColAccent : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
					const FLinearColor Border = Chip.bActive ? ExoUI::ColAccentHi : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
					const FLinearColor TxtCol = Chip.bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
					ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(Chip.Rect.X, Chip.Rect.Y), FVector2D(Chip.Rect.W, Chip.Rect.H), Chip.Rect.H * 0.5f, Fill, Border, Chip.bActive ? 1.3f * Sc : 1.f * Sc);
					DrawTextC(Out, L0 + 9, Geo, Chip.Rect.X + Chip.Rect.W * 0.5f, CCY, ExoUI::Ellipsize(JointChipLabel(Kind, Chip.Field, Chip.Value), 10.f * Sc, true, Chip.Rect.W - 8.f * Sc), 10.f * Sc, TxtCol, true, 0.5f);
				}

				// continuous sliders
				for (const FJointSliderVis& Sl : O.JSliders)
				{
					float Val = Sl.CurValue;
					const bool bDragThis = IsJointFieldDragging(Sl, Val);
					const float RowCY = Sl.Row.Y + 14.f * Sc;
					ExoJoints::FExoJointSettings Preview = JB.Joint;
					JointSetField(Preview, Sl.Field, Val);
					const FString ValTxt = FormatJointField(Kind, Preview, Sl.Field);
					DrawTextC(Out, L0 + 9, Geo, Sl.Row.X, RowCY, ExoUI::Ellipsize(JointFieldLabelSafe(Sl.Field), 10.5f * Sc, true, LabelW), 10.5f * Sc, bDragThis ? ExoUI::ColAccentHi : ExoUI::ColText, bDragThis);
					DrawTextC(Out, L0 + 9, Geo, Sl.ValueRight, RowCY, ExoUI::Ellipsize(ValTxt, 10.5f * Sc, true, CtrlX + 130.f * Sc - Sl.ValueRight > 40.f * Sc ? (Sl.ValueRight - CtrlX) : 120.f * Sc), 10.5f * Sc, bDragThis ? ExoUI::ColAccentHi : (Sl.bModified ? ExoUI::ColAccentHi : ExoUI::ColText), true, 1.0f);
					// steppers
					for (int32 s = 0; s < 2; ++s)
					{
						const FRect& BR = s == 0 ? Sl.Minus : Sl.Plus;
						const bool bH = Hov(BR) && !bDragThis;
						ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 6.f * Sc, bH ? ExoUI::ColSlotHi : ExoUI::ColSlot, bH ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
						ExoUI::DrawIcon(Out, L0 + 9, Geo, BR.Center(), BR.W * 0.42f, FName(s == 0 ? TEXT("minus") : TEXT("plus")), bH ? ExoUI::ColText : ExoUI::ColTextDim, 1.8f * Sc);
					}
					// track
					const FRect& Tr = Sl.Track;
					const float Frac = FMath::Clamp((Val - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
					const float DefFrac = FMath::Clamp((Sl.DefaultValue - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
					const bool bHovBand = bIn && Sl.Hit.Contains(MP) && !bDragThis && !Hov(Sl.Minus) && !Hov(Sl.Plus);
					ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(Tr.X, Tr.Y), FVector2D(Tr.W, Tr.H), Tr.H * 0.5f, FLinearColor(0.03f, 0.035f, 0.045f, 0.92f), bDragThis || bHovBand ? WithA(ExoUI::ColAccent, 0.8f) : WithA(ExoUI::ColBorderHi, 0.9f), 1.f * Sc);
					const float InnerW = Tr.W - 2.f * Sc;
					const float FW = Frac * InnerW;
					if (FW > 0.5f)
					{
						ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(Tr.X + 1.f * Sc, Tr.Y + 1.f * Sc), FVector2D(FMath::Max(FW, Tr.H - 2.f * Sc), Tr.H - 2.f * Sc), FMath::Max(1.f, Tr.H * 0.5f - 1.f * Sc), bDragThis ? ExoUI::ColAccentHi : ExoUI::ColAccent);
					}
					const float DX = Tr.X + 1.f * Sc + DefFrac * InnerW;
					ExoUI::DrawRect(Out, L0 + 9, Geo, FVector2D(DX - 0.75f * Sc, Tr.Y - 3.f * Sc), FVector2D(1.5f * Sc, Tr.H + 6.f * Sc), FLinearColor(1.f, 1.f, 1.f, 0.30f));
					const float HX = Tr.X + 1.f * Sc + FW;
					const float HY = Tr.Y + Tr.H * 0.5f;
					const float HR = FMath::Min(Tr.H * 0.5f + 2.f * Sc, 8.f * Sc);
					if (bDragThis || bHovBand) { ExoUI::DrawCircle(Out, L0 + 9, Geo, FVector2D(HX, HY), HR + 4.f * Sc, WithA(ExoUI::ColAccent, 0.28f)); }
					ExoUI::DrawCircle(Out, L0 + 10, Geo, FVector2D(HX, HY), HR, bDragThis ? FLinearColor(1.f, 0.86f, 0.72f, 1.f) : FLinearColor(0.96f, 0.96f, 0.97f, 1.f), ExoUI::ColAccent, 2.f * Sc);
				}
			}
			else if (O.bHasUnits && O.Selected >= 0 && S.Blocks.IsValidIndex(O.Selected) && O.WheelSteerChips.Num() > 0)
			{
				// ---- selected wheel: per-unit steering mode chips
				const FString Title = FString::Printf(TEXT("%s · %s #%d"), *EXOLOC("РУЛЕНИЕ КОЛЕСА", "WHEEL STEERING"), *EXOLOC("БЛОК", "BLOCK"), O.Selected);
				DrawTextC(Out, L0 + 9, Geo, X0, QC.Y + 14.f * Sc, Title, 10.f * Sc, ExoUI::ColAccentHi, true);
				for (const FChipVis& Chip : O.WheelSteerChips)
				{
					const float CCY = Chip.Rect.Y + Chip.Rect.H * 0.5f;
					const bool bHov = Hov(Chip.Rect);
					const FLinearColor Fill = Chip.bActive ? ExoUI::ColAccent : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
					const FLinearColor Border = Chip.bActive ? ExoUI::ColAccentHi : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
					const FLinearColor TxtCol = Chip.bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
					ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(Chip.Rect.X, Chip.Rect.Y), FVector2D(Chip.Rect.W, Chip.Rect.H), Chip.Rect.H * 0.5f, Fill, Border, Chip.bActive ? 1.3f * Sc : 1.f * Sc);
					DrawTextC(Out, L0 + 9, Geo, Chip.Rect.X + Chip.Rect.W * 0.5f, CCY, ExoUI::Ellipsize(ChipLabel(Chip.Field, Chip.Value), 10.f * Sc, true, Chip.Rect.W - 8.f * Sc), 10.f * Sc, TxtCol, true, 0.5f);
				}
				const FString HintTxt = EXOLOC("Фиксир. — колесо не рулит; назначьте рулевым шарнир (A/D в кресле).", "Fixed = wheel does not steer; assign a steering hinge (A/D in the seat).");
				DrawTextC(Out, L0 + 9, Geo, X0, QC.Y + 76.f * Sc, ExoUI::Ellipsize(HintTxt, 9.f * Sc, false, W), 9.f * Sc, ExoUI::ColTextFaint, false);
			}
			else
			{
				// ---- hint card
				const FString L1 = EXOLOC("Кликните по колесу, шарниру, ротору или поршню на 3D-виде —", "Click a wheel, hinge, rotor or piston in the 3D view —");
				const FString L2 = EXOLOC("их параметры появятся здесь. «Сброс» возвращает камеру.", "their parameters appear here. «Reset» restores the camera.");
				DrawTextC(Out, L0 + 9, Geo, X0, QC.Y + 18.f * Sc, ExoUI::Ellipsize(L1, 9.5f * Sc, false, W), 9.5f * Sc, ExoUI::ColTextDim, false);
				DrawTextC(Out, L0 + 9, Geo, X0, QC.Y + 36.f * Sc, ExoUI::Ellipsize(L2, 9.5f * Sc, false, W), 9.5f * Sc, ExoUI::ColTextFaint, false);
			}
			Out.PopClip();
		}
	}
}

// ====================================================================================================================
// Stage 6.0: «Механизмы» / "Mechanisms" tab (tab 5)
// ====================================================================================================================
namespace ExoMechPanel
{
	using ExoVehPanel::FRect;
	using ExoVehPanel::EInputResult;

	namespace
	{
		FORCEINLINE FLinearColor WithA(const FLinearColor& C, float Alpha)
		{
			return FLinearColor(C.R, C.G, C.B, C.A * Alpha);
		}

		float DrawTextC(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, float X, float CenterY, const FString& Text, float SizePx, const FLinearColor& Color, bool bBold = false, float AlignX = 0.f)
		{
			if (Text.IsEmpty())
			{
				return 0.f;
			}
			const FVector2D M = ExoUI::MeasureText(Text, SizePx, bBold);
			ExoUI::DrawText(Out, Layer, Geo, FVector2D(X, CenterY - static_cast<float>(M.Y) * 0.5f), Text, SizePx, Color, bBold, AlignX, false);
			return static_cast<float>(M.X);
		}

		FString MechStateLine(ExoJoints::EExoJointKind Kind, const ExoJoints::FExoJointSettings& St, const ExoJoints::FExoJointState& Ss)
		{
			switch (Kind)
			{
			case ExoJoints::EExoJointKind::Rotor:
			{
				FString T = FString::Printf(TEXT("%s %+.0f° · %+.0f°/с (%+.0f %s)"), *EXOLOC("Угол", "Angle"), Ss.AngleDeg, Ss.AngularSpeedDegS, Ss.AngularSpeedDegS / 6.f, *EXOLOC("об/мин", "RPM"));
				if (Ss.bMoving) { T += FString::Printf(TEXT(" · %s"), *EXOLOC("вращается", "spinning")); }
				return T;
			}
			case ExoJoints::EExoJointKind::Hinge:
			{
				const int32 Axis = FMath::Clamp(FMath::RoundToInt(ExoVehPanel::JointGetField(St, ExoJoints::EExoJointField::Axis)), 0, 2);
				const TCHAR* AxisTxt = Axis == 0 ? TEXT("X") : (Axis == 1 ? TEXT("Y") : TEXT("Z"));
				return FString::Printf(TEXT("%s %+.1f° · %s %+.1f° · %s %s · %s"), *EXOLOC("Угол", "Angle"), Ss.AngleDeg, *EXOLOC("Цель", "Target"), ExoVehPanel::JointGetField(St, ExoJoints::EExoJointField::TargetAngleDeg),
					*EXOLOC("Ось", "Axis"), AxisTxt, *(Ss.bMoving ? EXOLOC("движется", "moving") : EXOLOC("стоп", "stopped")));
			}
			case ExoJoints::EExoJointKind::Piston:
				return FString::Printf(TEXT("%s %.0f / %.0f %s · %+.0f %s · %s"), *EXOLOC("Выдвижение", "Extension"), Ss.ExtensionCm, ExoVehPanel::JointGetField(St, ExoJoints::EExoJointField::MaxExtensionCm), *EXOLOC("см", "cm"),
					Ss.ExtensionSpeedCmS, *EXOLOC("см/с", "cm/s"), *(Ss.bMoving ? EXOLOC("в движении", "moving") : EXOLOC("стоп", "stopped")));
			default:
				return FString();
			}
		}

		FString MechHeadLine(const ExoJoints::FExoJointState& Ss)
		{
			if (!Ss.bHasHead)
			{
				return EXOLOC("Голова: не прикреплена — подвижной части нет, блок работает как опора.", "Head: not attached — no moving part, the block acts as a mount.");
			}
			const FString Side = Ss.bFlip ? FString(EXOLOC("тяжёлая", "heavy")) : FString(EXOLOC("лёгкая", "light"));
			return FString::Printf(TEXT("%s: %s · %s: %s (%.1f %s) · %s %.1f %s"), *EXOLOC("Голова", "Head"), *EXOLOC("есть", "attached"),
				*EXOLOC("Подвижная сторона", "Moving side"), *Side, Ss.MovingMassKg, *EXOLOC("кг", "kg"), *EXOLOC("основание", "base"), Ss.BaseMassKg, *EXOLOC("кг", "kg"));
		}

		FString MechKindHint(ExoJoints::EExoJointKind Kind)
		{
			switch (Kind)
			{
			case ExoJoints::EExoJointKind::Rotor:
				return EXOLOC("Ротор вращает прикреплённые блоки: «Вращение» держит скорость, «Угол» доворачивает к целевому углу; «Стоп» обнуляет скорость и удерживает угол.", "The rotor spins attached blocks: Spin holds the speed, Angle turns to the target angle; Stop zeroes the speed and holds the angle.");
			case ExoJoints::EExoJointKind::Hinge:
				return EXOLOC("Рулевой шарнир поворачивается от A/D в кресле пилота; отключите руль у колёс, чтобы руление шло только через шарнир.", "A steering hinge follows A/D in the pilot seat; disable wheel steering so the hinge alone steers the structure.");
			case ExoJoints::EExoJointKind::Piston:
				return EXOLOC("Поршень выдвигает и втягивает шток: «Выдвинуть» — на полный ход, «Втянуть» — до нуля, «Стоп» — удерживать текущее выдвижение.", "The piston extends and retracts its rod: Extend = full stroke, Retract = zero, Stop = hold the current extension.");
			default:
				return FString();
			}
		}

		FLinearColor KindAccent(ExoJoints::EExoJointKind Kind, bool bActuator)
		{
			if (Kind == ExoJoints::EExoJointKind::Hinge && bActuator)
			{
				return ExoUI::ColCyan;
			}
			switch (Kind)
			{
			case ExoJoints::EExoJointKind::Rotor:  return FLinearColor(1.f, 0.55f, 0.18f, 1.f);
			case ExoJoints::EExoJointKind::Piston: return FLinearColor(1.f, 0.72f, 0.28f, 1.f);
			default:                               return FLinearColor(1.f, 0.45f, 0.16f, 1.f);
			}
		}

		ExoJoints::EExoJointKind KindOfBlock(const FExoStructure& S, int32 Block)
		{
			if (S.Blocks.IsValidIndex(Block))
			{
				if (const FExoBlockDef* D = ExoBlocks::Find(S.Blocks[Block].DefId))
				{
					return ExoJoints::KindForFamily(D->Family);
				}
			}
			return ExoJoints::EExoJointKind::None;
		}

		FString ActionRowLabel(ExoJoints::EExoJointKind Kind)
		{
			return Kind == ExoJoints::EExoJointKind::Piston ? FString(EXOLOC("Управление поршнем", "Piston control")) : FString(EXOLOC("Остановка вращения", "Stop spinning"));
		}
	}

	void FMechPanel::SetContext(UExoUISubsystem* InUI, AExoPlayerController* InPC, UExoConstructionSubsystem* InCon)
	{
		UI = InUI;
		PC = InPC;
		Con = InCon;
	}

	void FMechPanel::OnPanelOpened()
	{
		Scroll = 0.f;
		CancelDrag();
		LastClickTime = -10.0;
		Sender.Reset();
		// Stage 6.0 fix: fresh 3D view / selected joint on every open
		SelectedJoint = INDEX_NONE;
		ExoView3D::ResetCamera(Cam3D);
		Scene3D = ExoView3D::FScene();
	}

	void FMechPanel::CancelDrag()
	{
		bDragActive = false;
		bScrollDrag = false;
		bOrbitActive = false;
		bOrbitMoved = false;
		DragBlock = INDEX_NONE;
	}

	// Stage 6.0 fix: click on the 3D projection of the Mechanisms tab -> highlight the joint and scroll its card into view
	void FMechPanel::SelectFrom3DClick(const FExoStructure& S, const FVector2D& P)
	{
		const float Sc = FMath::Max(0.5f, L.Scale);
		const int32 Hit = ExoView3D::HitTestParts(Scene3D.Parts, P, 10.f * Sc);
		if (Hit == INDEX_NONE || !Scene3D.Parts.IsValidIndex(Hit))
		{
			if (SelectedJoint != INDEX_NONE)
			{
				SelectedJoint = INDEX_NONE;
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms selection cleared (click on empty space, parts=%d)"), Scene3D.Parts.Num());
			}
			return;
		}
		const ExoView3D::FPart2D& Part = Scene3D.Parts[Hit];
		for (int32 i = 0; i < L.Cards.Num(); ++i)
		{
			if (L.Cards[i].Block == Part.BlockIndex)
			{
				SelectedJoint = Part.BlockIndex;
				// bring the card to the top of the list (card rects are already shifted by -Scroll -> +Scroll = content Y)
				const float CardTop = L.Cards[i].Rect.Y + L.Scroll;
				Scroll = FMath::Clamp(CardTop - L.View.Y, 0.f, L.MaxScroll);
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms selected block=%d kind=%d joint=%d scroll=%.0f"), Part.BlockIndex, static_cast<int32>(Part.Kind), SelectedJoint, Scroll);
				return;
			}
		}
		// a non-joint block (wheel, frame, ...) was clicked: clear the joint highlight
		if (SelectedJoint != INDEX_NONE)
		{
			SelectedJoint = INDEX_NONE;
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms click block=%d kind=%d (not a joint)"), Part.BlockIndex, static_cast<int32>(Part.Kind));
	}

	int32 FMechPanel::StructureId() const
	{
		const UExoUISubsystem* U = UI.Get();
		return U ? U->GetActivePanelStructureId() : 0;
	}

	void FMechPanel::Tick(const FExoStructure& Struct)
	{
		(void)Struct;
		FlushPending();
	}

	void FMechPanel::FlushPending()
	{
		Sender.Flush(UI.Get(), PC.Get(), Con.Get(), StructureId());
	}

	void FMechPanel::SendJoint(int32 Block, ExoJoints::EExoJointKind Kind, ExoJoints::EExoJointField Field, float Value, bool bThrottle)
	{
		ExoJoints::FExoJointSettings Settings;
		if (const UExoConstructionSubsystem* C = Con.Get())
		{
			if (const TSharedPtr<FExoStructure> SP = C->FindStructure(StructureId()))
			{
				if (SP->Blocks.IsValidIndex(Block))
				{
					Settings = SP->Blocks[Block].Joint;
				}
			}
		}
		Value = ExoVehPanel::SnapJointValue(Kind, Settings, Field, Value, false);
		Sender.Send(UI.Get(), PC.Get(), Con.Get(), StructureId(), Kind, Block, Field, Value, bThrottle);
	}

	bool FMechPanel::IsSliderDragging(const FMechSliderVis& Sl, float& OutValue) const
	{
		if (bDragActive && DragBlock == Sl.Block && DragField == Sl.Field)
		{
			OutValue = DragValue;
			return true;
		}
		OutValue = Sl.CurValue;
		return false;
	}

	void FMechPanel::BeginDrag(const FMechSliderVis& Sl)
	{
		bDragActive = true;
		bScrollDrag = false;
		DragBlock = Sl.Block;
		DragField = Sl.Field;
		DragTrackX = Sl.Track.X;
		DragTrackW = FMath::Max(1.f, Sl.Track.W);
		DragMin = Sl.Min;
		DragMax = Sl.Max;
		DragValue = Sl.CurValue;
	}

	void FMechPanel::ApplyDragAt(const FExoStructure& S, const FVector2D& P, bool bThrottle, bool bFine)
	{
		if (!bDragActive)
		{
			return;
		}
		const float Frac = FMath::Clamp((static_cast<float>(P.X) - DragTrackX) / DragTrackW, 0.f, 1.f);
		const float Raw = DragMin + Frac * (DragMax - DragMin);
		const ExoJoints::EExoJointKind Kind = KindOfBlock(S, DragBlock);
		ExoJoints::FExoJointSettings Settings;
		if (S.Blocks.IsValidIndex(DragBlock))
		{
			Settings = S.Blocks[DragBlock].Joint;
		}
		const float V = ExoVehPanel::SnapJointValue(Kind, Settings, DragField, Raw, bFine);
		DragValue = V;
		Sender.Send(UI.Get(), PC.Get(), Con.Get(), StructureId(), Kind, DragBlock, DragField, V, bThrottle);
	}

	void FMechPanel::StepSlider(const FExoStructure& S, const FMechSliderVis& Sl, int32 Dir, bool bFine)
	{
		const float Step = bFine ? FMath::Min(Sl.Step, FMath::Max(Sl.Step / 5.f, (Sl.Max - Sl.Min) / 1000.f)) : Sl.Step;
		ExoJoints::FExoJointSettings Settings;
		if (S.Blocks.IsValidIndex(Sl.Block))
		{
			Settings = S.Blocks[Sl.Block].Joint;
		}
		const float V = ExoVehPanel::SnapJointValue(Sl.Kind, Settings, Sl.Field, Sl.CurValue + static_cast<float>(Dir) * Step, bFine);
		SendJoint(Sl.Block, Sl.Kind, Sl.Field, V, false);
	}

	void FMechPanel::SetScrollFromBar(float Y)
	{
		const float Sc = L.Scale;
		const FRect& V = L.View;
		const float ContentH = V.H + L.MaxScroll;
		const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 30.f * Sc, V.H);
		const float Span = FMath::Max(1.f, V.H - ThumbH);
		const float Top = FMath::Clamp(Y - ScrollDragOffset, V.Y, V.Y + Span);
		Scroll = FMath::Clamp((Top - V.Y) / Span * L.MaxScroll, 0.f, L.MaxScroll);
	}

	void FMechPanel::DoAction(const FExoStructure& S, const FMechBtnVis& Btn)
	{
		if (!Btn.bEnabled || !S.Blocks.IsValidIndex(Btn.Block))
		{
			return;
		}
		const FExoBlockInstance& B = S.Blocks[Btn.Block];
		const ExoJoints::EExoJointKind Kind = KindOfBlock(S, Btn.Block);
		const ExoJoints::FExoJointSettings& St = B.Joint;
		switch (Btn.Action)
		{
		case 1: SendJoint(Btn.Block, Kind, ExoJoints::EExoJointField::TargetExtensionCm, ExoVehPanel::JointGetField(St, ExoJoints::EExoJointField::MaxExtensionCm), false); break;
		case 2: SendJoint(Btn.Block, Kind, ExoJoints::EExoJointField::TargetExtensionCm, 0.f, false); break;
		case 3: SendJoint(Btn.Block, Kind, ExoJoints::EExoJointField::TargetExtensionCm, B.JointState.ExtensionCm, false); break;
		case 4:
			SendJoint(Btn.Block, Kind, ExoJoints::EExoJointField::TargetSpeedDegS, 0.f, false);
			SendJoint(Btn.Block, Kind, ExoJoints::EExoJointField::TargetAngleDeg, B.JointState.AngleDeg, false);
			break;
		default: break;
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoUI: mechanisms action struct=%d block=%d action=%d kind=%d."), StructureId(), Btn.Block, Btn.Action, static_cast<int32>(Kind));
	}

	// ------------------------------------------------------------------------------------------------ layout
	void FMechPanel::BuildLayout(const FExoStructure& Struct, const FRect& Content, float InScale)
	{
		ExoBlocks::EnsureInit();
		FLayout& O = L;
		O = FLayout();
		O.Scale = InScale;
		O.bBuilt = true;
		O.Content = Content;
		const float Sc = InScale;
		O.View = FRect(Content.X, Content.Y, Content.W, Content.H);

		// group the joint blocks: rotors, then pistons, then hinges (block order inside a kind)
		TArray<int32> Ordered;
		const ExoJoints::EExoJointKind Order[3] = { ExoJoints::EExoJointKind::Rotor, ExoJoints::EExoJointKind::Piston, ExoJoints::EExoJointKind::Hinge };
		for (ExoJoints::EExoJointKind K : Order)
		{
			for (int32 i = 0; i < Struct.Blocks.Num(); ++i)
			{
				const FExoBlockInstance& B = Struct.Blocks[i];
				if (!B.IsComplete())
				{
					continue;
				}
				const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
				if (Def && ExoJoints::KindForFamily(Def->Family) == K)
				{
					Ordered.Add(i);
					if (K == ExoJoints::EExoJointKind::Rotor) { ++O.NumRotors; }
					else if (K == ExoJoints::EExoJointKind::Piston) { ++O.NumPistons; }
					else { ++O.NumHinges; }
				}
			}
		}
		O.bHasJoints = Ordered.Num() > 0;
		if (!O.bHasJoints)
		{
			Scroll = 0.f;
			O.Scroll = 0.f;
			O.View = FRect(Content.X, Content.Y, Content.W, Content.H);
			return;
		}

		// ---- Stage 6.0 fix: left 3D projection column (same widget as the Movement tab) + right list of mechanism cards
		{
			const float ColGap = 12.f * Sc;
			const float LeftW = FMath::Clamp(Content.W * 0.40f, 320.f * Sc, 540.f * Sc);
			O.Card3D = FRect(Content.X, Content.Y, LeftW, Content.H);
			O.ResetViewBtn = FRect(O.Card3D.R() - 12.f * Sc - 76.f * Sc, O.Card3D.Y + 5.f * Sc, 76.f * Sc, 20.f * Sc);
			const float CvY = O.Card3D.Y + 32.f * Sc;
			O.Canvas3D = FRect(O.Card3D.X + 10.f * Sc, CvY, O.Card3D.W - 20.f * Sc, FMath::Max(60.f * Sc, O.Card3D.B() - 30.f * Sc - CvY));
			O.View = FRect(Content.X + LeftW + ColGap, Content.Y, FMath::Max(260.f * Sc, Content.W - LeftW - ColGap), Content.H);
			// validate the selected joint (must still be a complete joint block of this structure)
			if (SelectedJoint != INDEX_NONE && !Ordered.Contains(SelectedJoint))
			{
				SelectedJoint = INDEX_NONE;
			}
			O.SelectedJoint = SelectedJoint;
			const int32 FocusJoint = SelectedJoint;
			const uint32 StructHash = ExoView3D::HashStructure(Struct);
			const uint32 SceneKey = ExoView3D::MakeSceneKey(StructHash, Cam3D, FVector2D(O.Canvas3D.X, O.Canvas3D.Y), FVector2D(O.Canvas3D.W, O.Canvas3D.H), INDEX_NONE, FocusJoint);
			ExoView3D::BuildScene(Struct, Cam3D, FVector2D(O.Canvas3D.X, O.Canvas3D.Y), FVector2D(O.Canvas3D.W, O.Canvas3D.H), INDEX_NONE, FocusJoint, SceneKey, Scene3D);
		}

		const float ItemX = O.View.X;
		const float ItemW = FMath::Max(280.f * Sc, O.View.W - 14.f * Sc);
		const float Pad = 16.f * Sc;
		const float InnerX = ItemX + Pad;
		const float InnerR = ItemX + ItemW - Pad;
		const float InnerW = InnerR - InnerX;
		const float LabelW = FMath::Clamp(InnerW * 0.34f, 180.f * Sc, 380.f * Sc);
		const float CtrlX = InnerX + LabelW + 14.f * Sc;
		const float CtrlR = InnerR;
		const float CtrlW = FMath::Max(120.f * Sc, CtrlR - CtrlX);
		float Y = Content.Y;

		for (int32 Idx : Ordered)
		{
			const FExoBlockInstance& B = Struct.Blocks[Idx];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!Def)
			{
				continue;
			}
			const ExoJoints::EExoJointKind Kind = ExoJoints::KindForFamily(Def->Family);
			FMechCardVis Card;
			Card.Block = Idx;
			Card.Kind = Kind;
			Card.Title = ExoBlocks::DisplayName(Def->Id);
			Card.Rect = FRect(ItemX, Y, ItemW, 0.f);
			const float CardTop = Y;
			float IY = Y + 70.f * Sc; // header: title + state + head/side

			ExoJoints::FExoJointSettings Defs;
			ExoJoints::ApplyDefaultSettings(Kind, Defs);
			const ExoJoints::FExoJointSettings& Cur = B.Joint;

			// piston / rotor action buttons row in the control column
			if (Kind == ExoJoints::EExoJointKind::Piston || Kind == ExoJoints::EExoJointKind::Rotor)
			{
				const float BH = 30.f * Sc;
				const float Gap = 6.f * Sc;
				if (Kind == ExoJoints::EExoJointKind::Piston)
				{
					const float BW = FMath::Max(50.f * Sc, (CtrlW - 2.f * Gap) / 3.f);
					for (int32 i = 0; i < 3; ++i)
					{
						FMechBtnVis Btn;
						Btn.Block = Idx;
						Btn.Action = i + 1;
						Btn.bEnabled = true;
						Btn.bPrimary = (i == 0);
						Btn.Rect = FRect(CtrlX + static_cast<float>(i) * (BW + Gap), IY, BW, BH);
						O.Btns.Add(Btn);
					}
				}
				else
				{
					FMechBtnVis Btn;
					Btn.Block = Idx;
					Btn.Action = 4;
					Btn.bEnabled = true;
					Btn.bPrimary = true;
					Btn.Rect = FRect(CtrlX, IY, FMath::Min(160.f * Sc, CtrlW), BH);
					O.Btns.Add(Btn);
				}
				FMechRowVis Row;
				Row.Rect = FRect(InnerX, IY, InnerW, BH);
				Row.Block = Idx;
				Row.Kind = Kind;
				Row.LabelMaxW = LabelW;
				Row.CtrlX = CtrlX;
				Row.RowCY = IY + BH * 0.5f;
				Row.bActionRow = true;
				O.Rows.Add(Row);
				IY += BH + 8.f * Sc;
			}

			TArray<ExoJoints::EExoJointField> Fields;
			ExoVehPanel::GetJointFields(Kind, Fields);
			for (ExoJoints::EExoJointField Field : Fields)
			{
				if (!ExoVehPanel::JointFieldVisible(Kind, Field, Cur))
				{
					continue;
				}
				if (ExoVehPanel::JointFieldIsDiscrete(Field))
				{
					const float RowH = 44.f * Sc;
					FMechRowVis Row;
					Row.Rect = FRect(InnerX, IY, InnerW, RowH);
					Row.Block = Idx;
					Row.Kind = Kind;
					Row.Field = Field;
					Row.LabelMaxW = LabelW;
					Row.CtrlX = CtrlX;
					Row.RowCY = IY + RowH * 0.5f;
					Row.bDiscrete = true;
					O.Rows.Add(Row);
					float Mn = 0.f, Mx = 1.f, St = 1.f;
					ExoVehPanel::GetJointFieldRange(Kind, Field, Mn, Mx, St);
					const int32 MinIdx = FMath::RoundToInt(Mn);
					const int32 MaxIdx = FMath::RoundToInt(Mx);
					const int32 CurIdx = FMath::RoundToInt(ExoVehPanel::JointGetField(Cur, Field));
					const float ChipH = 28.f * Sc;
					float ChX = CtrlX;
					for (int32 v = MinIdx; v <= MaxIdx; ++v)
					{
						const FString Lbl = ExoVehPanel::JointChipLabel(Kind, Field, v);
						const float CW = FMath::Max(46.f * Sc, static_cast<float>(ExoUI::MeasureText(Lbl, 11.f * Sc, true).X) + 24.f * Sc);
						if (ChX + CW > CtrlR + 0.01f)
						{
							break;
						}
						FMechChipVis Chip;
						Chip.Rect = FRect(ChX, Row.RowCY - ChipH * 0.5f, CW, ChipH);
						Chip.Block = Idx;
						Chip.Field = Field;
						Chip.Value = v;
						Chip.bActive = (CurIdx == v);
						O.Chips.Add(Chip);
						ChX += CW + 6.f * Sc;
					}
					IY += RowH;
				}
				else
				{
					const float RowH = 50.f * Sc;
					FMechRowVis Row;
					Row.Rect = FRect(InnerX, IY, InnerW, RowH);
					Row.Block = Idx;
					Row.Kind = Kind;
					Row.Field = Field;
					Row.LabelMaxW = LabelW;
					Row.CtrlX = CtrlX;
					Row.RowCY = IY + RowH * 0.5f;
					Row.bDiscrete = false;
					O.Rows.Add(Row);
					FMechSliderVis Sl;
					Sl.Row = Row.Rect;
					Sl.Block = Idx;
					Sl.Kind = Kind;
					Sl.Field = Field;
					ExoVehPanel::GetJointFieldRange(Kind, Field, Sl.Min, Sl.Max, Sl.Step);
					if (Field == ExoJoints::EExoJointField::TargetExtensionCm)
					{
						Sl.Max = FMath::Clamp(ExoVehPanel::JointGetField(Cur, ExoJoints::EExoJointField::MaxExtensionCm), Sl.Min + Sl.Step, Sl.Max);
					}
					Sl.DefaultValue = FMath::Clamp(ExoVehPanel::JointGetField(Defs, Field), Sl.Min, Sl.Max);
					Sl.CurValue = FMath::Clamp(ExoVehPanel::JointGetField(Cur, Field), Sl.Min, Sl.Max);
					Sl.bModified = FMath::Abs(ExoVehPanel::JointGetField(Cur, Field) - ExoVehPanel::JointGetField(Defs, Field)) > 0.004f;
					const float BtnSz = 24.f * Sc;
					const float ResetSz = 24.f * Sc;
					const float LineCY = IY + 35.f * Sc;
					Sl.Reset = FRect(InnerR - ResetSz, IY + 8.f * Sc, ResetSz, ResetSz);
					Sl.bResetEnabled = Sl.bModified;
					Sl.Minus = FRect(CtrlX, LineCY - BtnSz * 0.5f, BtnSz, BtnSz);
					Sl.Plus = FRect(CtrlR - ResetSz - 8.f * Sc - BtnSz, LineCY - BtnSz * 0.5f, BtnSz, BtnSz);
					const float TrX = Sl.Minus.R() + 8.f * Sc;
					const float TrR = Sl.Plus.X - 8.f * Sc;
					Sl.Track = FRect(TrX, LineCY - 5.f * Sc, FMath::Max(20.f * Sc, TrR - TrX), 10.f * Sc);
					Sl.Hit = FRect(CtrlX, IY + 18.f * Sc, CtrlR - ResetSz - 8.f * Sc - CtrlX, 30.f * Sc);
					Sl.ValueRight = CtrlR - ResetSz - 8.f * Sc;
					O.Sliders.Add(Sl);
					IY += RowH;
				}
			}

			IY += 2.f * Sc;
			Card.HintRect = FRect(InnerX, IY, InnerW, 16.f * Sc);
			IY += 18.f * Sc;
			Card.Rect.H = (IY + 8.f * Sc) - CardTop;
			O.Cards.Add(Card);
			Y = Card.Rect.B() + 10.f * Sc;
		}

		O.ContentH = Y - Content.Y;
		O.MaxScroll = FMath::Max(0.f, O.ContentH - O.View.H + 4.f * Sc);
		Scroll = FMath::Clamp(Scroll, 0.f, O.MaxScroll);
		O.Scroll = Scroll;

		// shift everything by -Scroll
		auto Shift = [&O](FRect& R) { R.Y -= O.Scroll; };
		for (FMechCardVis& C : O.Cards) { Shift(C.Rect); Shift(C.HintRect); }
		for (FMechRowVis& R : O.Rows) { Shift(R.Rect); R.RowCY -= O.Scroll; }
		for (FMechSliderVis& Sl : O.Sliders) { Shift(Sl.Row); Shift(Sl.Hit); Shift(Sl.Track); Shift(Sl.Minus); Shift(Sl.Plus); Shift(Sl.Reset); }
		for (FMechChipVis& C : O.Chips) { Shift(C.Rect); }
		for (FMechBtnVis& B : O.Btns) { Shift(B.Rect); }
	}

	// ------------------------------------------------------------------------------------------------ input
	EInputResult FMechPanel::OnMouseDown(const FExoStructure& S, const FVector2D& P, bool bShift)
	{
		if (!L.bBuilt || !L.bHasJoints)
		{
			return EInputResult::Handled;
		}
		const float Sc = L.Scale;
		const FRect& V = L.View;
		// 0. Stage 6.0 fix: 3D projection column (left): reset view / orbit drag / click select
		if (L.Card3D.Contains(P))
		{
			if (L.ResetViewBtn.Contains(P))
			{
				ExoView3D::ResetCamera(Cam3D);
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms reset view yaw=%.1f pitch=%.1f zoom=%.2f"), Cam3D.YawDeg, Cam3D.PitchDeg, Cam3D.Zoom);
				return EInputResult::Handled;
			}
			if (L.Canvas3D.Contains(P))
			{
				CancelDrag();
				bOrbitActive = true;
				bOrbitMoved = false;
				OrbitPressPos = P;
				OrbitLastPos = P;
				return EInputResult::Capture;
			}
			return EInputResult::Handled;
		}
		// 1. scrollbar
		if (L.MaxScroll > 0.5f && P.X >= V.R() - 11.f * Sc && P.X <= V.R() + 3.f * Sc && P.Y >= V.Y && P.Y <= V.B())
		{
			const float ContentH = V.H + L.MaxScroll;
			const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 30.f * Sc, V.H);
			const float ThumbY = V.Y + (V.H - ThumbH) * FMath::Clamp(L.Scroll / FMath::Max(L.MaxScroll, 1.f), 0.f, 1.f);
			ScrollDragOffset = (P.Y >= ThumbY && P.Y <= ThumbY + ThumbH) ? static_cast<float>(P.Y) - ThumbY : ThumbH * 0.5f;
			bDragActive = false;
			bScrollDrag = true;
			SetScrollFromBar(static_cast<float>(P.Y));
			return EInputResult::Capture;
		}
		if (!V.Contains(P))
		{
			return EInputResult::Handled;
		}
		// 2. action buttons
		for (const FMechBtnVis& B : L.Btns)
		{
			if (B.Rect.Contains(P))
			{
				CancelDrag();
				DoAction(S, B);
				return EInputResult::Handled;
			}
		}
		// 3. discrete chips
		for (const FMechChipVis& Chip : L.Chips)
		{
			if (Chip.Rect.Contains(P))
			{
				CancelDrag();
				SendJoint(Chip.Block, KindOfBlock(S, Chip.Block), Chip.Field, static_cast<float>(Chip.Value), false);
				return EInputResult::Handled;
			}
		}
		// 4. reset-to-default buttons
		for (const FMechSliderVis& Sl : L.Sliders)
		{
			if (Sl.bResetEnabled && Sl.Reset.Contains(P))
			{
				CancelDrag();
				SendJoint(Sl.Block, Sl.Kind, Sl.Field, ExoVehPanel::JointFieldDefault(Sl.Kind, Sl.Field), false);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: mechanisms field reset-to-default struct=%d block=%d field=%d."), StructureId(), Sl.Block, static_cast<int32>(Sl.Field));
				return EInputResult::Handled;
			}
		}
		// 5. steppers
		for (const FMechSliderVis& Sl : L.Sliders)
		{
			if (Sl.Minus.Contains(P))
			{
				CancelDrag();
				StepSlider(S, Sl, -1, bShift);
				return EInputResult::Handled;
			}
			if (Sl.Plus.Contains(P))
			{
				CancelDrag();
				StepSlider(S, Sl, +1, bShift);
				return EInputResult::Handled;
			}
		}
		// 6. slider bands (double-click = reset to default)
		const double Now = FPlatformTime::Seconds();
		for (const FMechSliderVis& Sl : L.Sliders)
		{
			if (Sl.Hit.Contains(P))
			{
				const bool bDbl = (Now - LastClickTime) < 0.40 && LastClickBlock == Sl.Block && LastClickField == Sl.Field;
				if (bDbl)
				{
					LastClickTime = -10.0;
					CancelDrag();
					SendJoint(Sl.Block, Sl.Kind, Sl.Field, ExoVehPanel::JointFieldDefault(Sl.Kind, Sl.Field), false);
					return EInputResult::Handled;
				}
				LastClickTime = Now;
				LastClickBlock = Sl.Block;
				LastClickField = Sl.Field;
				CancelDrag();
				BeginDrag(Sl);
				ApplyDragAt(S, P, false, bShift);
				UE_LOG(LogExoWorld, Log, TEXT("ExoUI: mechanisms slider drag start struct=%d block=%d field=%d value=%.3f."), StructureId(), DragBlock, static_cast<int32>(DragField), DragValue);
				return EInputResult::Capture;
			}
		}
		return EInputResult::Handled;
	}

	EInputResult FMechPanel::OnMouseUp(const FExoStructure& S, const FVector2D& P)
	{
		if (bOrbitActive)
		{
			const bool bWasClick = !bOrbitMoved;
			bOrbitActive = false;
			bOrbitMoved = false;
			if (bWasClick && L.Canvas3D.Contains(P))
			{
				SelectFrom3DClick(S, P);
			}
			else if (!bWasClick)
			{
				UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms orbit yaw=%.1f pitch=%.1f zoom=%.2f"), Cam3D.YawDeg, Cam3D.PitchDeg, Cam3D.Zoom);
			}
			return EInputResult::Release;
		}
		if (bDragActive)
		{
			ApplyDragAt(S, P, false, false);
			UE_LOG(LogExoWorld, Log, TEXT("ExoUI: mechanisms slider drag end block=%d field=%d value=%.3f."), DragBlock, static_cast<int32>(DragField), DragValue);
			CancelDrag();
			return EInputResult::Release;
		}
		if (bScrollDrag)
		{
			CancelDrag();
			return EInputResult::Release;
		}
		return EInputResult::None;
	}

	bool FMechPanel::OnMouseMove(const FExoStructure& S, const FVector2D& P, bool bShift)
	{
		if (bOrbitActive)
		{
			if (!bOrbitMoved && FVector2D::DistSquared(P, OrbitPressPos) > FMath::Square(4.f * FMath::Max(0.5f, L.Scale)))
			{
				bOrbitMoved = true;
			}
			if (bOrbitMoved)
			{
				ExoView3D::ApplyOrbitDelta(Cam3D, static_cast<float>(P.X - OrbitLastPos.X), static_cast<float>(P.Y - OrbitLastPos.Y));
			}
			OrbitLastPos = P;
			return true;
		}
		if (bDragActive)
		{
			ApplyDragAt(S, P, true, bShift);
			return true;
		}
		if (bScrollDrag)
		{
			SetScrollFromBar(static_cast<float>(P.Y));
			return true;
		}
		return false;
	}

	bool FMechPanel::OnMouseWheel(const FExoStructure& S, const FVector2D& P, float WheelDelta, bool bShift)
	{
		if (!L.bBuilt || !L.bHasJoints || FMath::Abs(WheelDelta) < 0.001f)
		{
			return false;
		}
		// Stage 6.0 fix: wheel over the 3D canvas zooms; over the 3D card = handled (no list scroll)
		if (L.Canvas3D.Contains(P))
		{
			Cam3D.Zoom = FMath::Clamp(Cam3D.Zoom * FMath::Exp(WheelDelta * 0.14f), ExoView3D::MinZoom, ExoView3D::MaxZoom);
			UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms zoom=%.2f"), Cam3D.Zoom);
			return true;
		}
		if (L.Card3D.Contains(P))
		{
			return true;
		}
		if (L.View.Contains(P))
		{
			for (const FMechSliderVis& Sl : L.Sliders)
			{
				if (Sl.Hit.Contains(P))
				{
					StepSlider(S, Sl, WheelDelta > 0.f ? 1 : -1, bShift);
					return true;
				}
			}
			if (L.MaxScroll > 0.f)
			{
				Scroll = FMath::Clamp(Scroll - WheelDelta * 64.f * L.Scale, 0.f, L.MaxScroll);
			}
			return true;
		}
		return false;
	}

	// ------------------------------------------------------------------------------------------------ paint
	void FMechPanel::Paint(FSlateWindowElementList& Out, int32 BaseLayer, const FGeometry& Geo, const FExoStructure& S, const FVector2D& MousePos, bool bMouseInside) const
	{
		const FLayout& O = L;
		const float Sc = O.Scale;
		const int32 L0 = BaseLayer;
		const FRect& C = O.Content;
		const FVector2D MP = MousePos;
		const bool bIn = bMouseInside;
		auto Hover = [&](const FRect& R) -> bool { return bIn && R.Contains(MP) && O.View.Contains(MP); };
		auto Card = [&](const FRect& R, const FLinearColor& Fill)
		{
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(R.X, R.Y), FVector2D(R.W, R.H), 12.f * Sc, Fill, ExoUI::ColBorder, 1.f * Sc);
		};
		auto PaintStepBtn = [&](const FRect& BR, bool bPlus, bool bHov)
		{
			ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(BR.X, BR.Y), FVector2D(BR.W, BR.H), 6.f * Sc, bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
			ExoUI::DrawIcon(Out, L0 + 4, Geo, BR.Center(), BR.W * 0.42f, FName(bPlus ? TEXT("plus") : TEXT("minus")), bHov ? ExoUI::ColText : ExoUI::ColTextDim, 1.9f * Sc);
		};

		// ---- empty state: no rotor / piston / hinge blocks
		if (!O.bHasJoints)
		{
			Card(C, FLinearColor(0.066f, 0.074f, 0.090f, 0.88f));
			const float CX = C.X + C.W * 0.5f;
			const float CY = C.Y + C.H * 0.40f;
			ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(CX - 34.f * Sc, CY - 44.f * Sc), FVector2D(68.f * Sc, 68.f * Sc), 16.f * Sc, FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), ExoUI::ColAccentLine, 1.2f * Sc);
			ExoUI::DrawIcon(Out, L0 + 3, Geo, FVector2D(CX, CY - 10.f * Sc), 36.f * Sc, FName(TEXT("gear")), ExoUI::ColAccent, 2.0f * Sc);
			DrawTextC(Out, L0 + 3, Geo, CX, CY + 50.f * Sc, EXOLOC("Постройка не содержит роторов, поршней или шарниров", "The structure has no rotors, pistons or hinges"), 15.f * Sc, ExoUI::ColText, true, 0.5f);
			DrawTextC(Out, L0 + 3, Geo, CX, CY + 74.f * Sc, EXOLOC("Постройте блок из категории «Управление» — он появится в этом списке.", "Build a block from the «Control» category — it will appear in this list."), 11.5f * Sc, ExoUI::ColTextDim, false, 0.5f);
			return;
		}

		// ---- Stage 6.0 fix: 3D projection card (left column): orbit / zoom / click-to-select a joint
		{
			const FRect& D3 = O.Card3D;
			const FRect& CV = O.Canvas3D;
			auto Hov3 = [&](const FRect& R) { return bIn && R.Contains(MP); };
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(D3.X, D3.Y), FVector2D(D3.W, D3.H), 12.f * Sc, FLinearColor(0.060f, 0.067f, 0.082f, 0.92f), ExoUI::ColBorder, 1.f * Sc);
			// header: title + selected joint chip + reset button
			const float HY = D3.Y + 15.f * Sc;
			float TXh = D3.X + 14.f * Sc;
			TXh += DrawTextC(Out, L0 + 8, Geo, TXh, HY, EXOLOC("3D-ПРОЕКЦИЯ", "3D PROJECTION"), 10.f * Sc, ExoUI::ColTextFaint, true) + 8.f * Sc;
			if (O.SelectedJoint != INDEX_NONE && S.Blocks.IsValidIndex(O.SelectedJoint))
			{
				const FExoBlockDef* JDef = ExoBlocks::Find(S.Blocks[O.SelectedJoint].DefId);
				const ExoJoints::EExoJointKind JK = JDef ? ExoJoints::KindForFamily(JDef->Family) : ExoJoints::EExoJointKind::None;
				const FString SelTxt = FString::Printf(TEXT("%s · %s #%d"), *ExoVehPanel::JointKindLabel(JK), *EXOLOC("блок", "block"), O.SelectedJoint);
				DrawTextC(Out, L0 + 8, Geo, TXh, HY, ExoUI::Ellipsize(SelTxt, 10.f * Sc, true, FMath::Max(20.f * Sc, O.ResetViewBtn.X - 8.f * Sc - TXh)), 10.f * Sc, ExoUI::ColAccentHi, true);
			}
			const bool bHovReset = Hov3(O.ResetViewBtn);
			ExoUI::DrawRounded(Out, L0 + 8, Geo, FVector2D(O.ResetViewBtn.X, O.ResetViewBtn.Y), FVector2D(O.ResetViewBtn.W, O.ResetViewBtn.H), 7.f * Sc,
				bHovReset ? ExoUI::ColSlotHi : ExoUI::ColSlot, bHovReset ? ExoUI::ColBorderHi : ExoUI::ColBorder, 1.f * Sc);
			DrawTextC(Out, L0 + 9, Geo, O.ResetViewBtn.X + O.ResetViewBtn.W * 0.5f, O.ResetViewBtn.Y + O.ResetViewBtn.H * 0.5f, EXOLOC("Сброс", "Reset"), 9.5f * Sc, bHovReset ? ExoUI::ColText : ExoUI::ColTextDim, true, 0.5f);
			// canvas: dark inset + projected scene + overlays
			ExoUI::DrawRounded(Out, L0 + 1, Geo, FVector2D(CV.X, CV.Y), FVector2D(CV.W, CV.H), 9.f * Sc, FLinearColor(0.028f, 0.032f, 0.044f, 0.97f), WithA(ExoUI::ColBorder, 0.9f), 1.f * Sc);
			bool bHandleValid = false;
			const int32 Verts3D = ExoView3D::PaintScene(Out, L0 + 2, Geo, Scene3D, Sc, static_cast<float>(FPlatformTime::Seconds()), MP, bIn, bOrbitActive && bOrbitMoved, &bHandleValid);
			{
				const double NowLog = FPlatformTime::Seconds();
				if (NowLog - Last3DLogTime > 0.25 && (Scene3D.Key != LastLogged3DKey || (Scene3D.Faces.Num() == 0) != (LastLogged3DKey == 0)))
				{
					Last3DLogTime = NowLog;
					LastLogged3DKey = Scene3D.Key;
					UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms scene faces=%d verts=%d handle=%s canvas=(%.0f,%.0f,%.0f,%.0f) focus=%d yaw=%.1f pitch=%.1f zoom=%.2f"),
						Scene3D.Faces.Num(), Verts3D, bHandleValid ? TEXT("valid") : TEXT("invalid"), CV.X, CV.Y, CV.W, CV.H, Scene3D.FocusBlock, Cam3D.YawDeg, Cam3D.PitchDeg, Cam3D.Zoom);
					UE_LOG(LogExoWorld, Log, TEXT("ExoView3D: mechanisms parts%s"), *ExoVehPanel::DescribeSceneParts(Scene3D));
				}
			}
			DrawTextC(Out, L0 + 10, Geo, CV.X + 8.f * Sc, CV.B() - 10.f * Sc, ExoUI::Ellipsize(EXOLOC("ЛКМ — вращать · клик — выбрать механизм · колесо — масштаб", "Drag — rotate · click — select a mechanism · wheel — zoom"), 8.5f * Sc, false, CV.W - 16.f * Sc), 8.5f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.42f), false);
			if (Scene3D.Faces.Num() == 0)
			{
				DrawTextC(Out, L0 + 10, Geo, CV.X + CV.W * 0.5f, CV.Y + CV.H * 0.5f, EXOLOC("В постройке пока нет блоков", "The structure has no blocks yet"), 10.5f * Sc, ExoUI::ColTextDim, false, 0.5f);
			}
			else
			{
				const FString CamTxt = FString::Printf(TEXT("%d° / %d° · ×%.1f"), FMath::RoundToInt(Cam3D.YawDeg), FMath::RoundToInt(Cam3D.PitchDeg), Cam3D.Zoom);
				DrawTextC(Out, L0 + 10, Geo, CV.R() - 8.f * Sc, CV.Y + 11.f * Sc, CamTxt, 8.5f * Sc, FLinearColor(1.f, 1.f, 1.f, 0.34f), false, 1.0f);
			}
			// hint under the canvas
			DrawTextC(Out, L0 + 8, Geo, D3.X + 14.f * Sc, CV.B() + 15.f * Sc, ExoUI::Ellipsize(EXOLOC("Выберите механизм кликом на 3D-виде или в списке справа", "Pick a mechanism in the 3D view or in the list on the right"), 9.5f * Sc, false, D3.W - 28.f * Sc), 9.5f * Sc, ExoUI::ColTextFaint, false);
		}

		// ---- scroll view
		const FRect& V = O.View;
		Out.PushClip(FSlateClippingZone(Geo.ToPaintGeometry(FVector2D(V.W + 1.f * Sc, V.H + 1.f * Sc), FSlateLayoutTransform(FVector2D(V.X, V.Y)))));

		// cards
		for (const FMechCardVis& Cd : O.Cards)
		{
			if (Cd.Rect.B() < V.Y - 8.f * Sc || Cd.Rect.Y > V.B() + 8.f * Sc || !S.Blocks.IsValidIndex(Cd.Block))
			{
				continue;
			}
			const FExoBlockInstance& B = S.Blocks[Cd.Block];
			const FExoBlockDef* Def = ExoBlocks::Find(B.DefId);
			if (!Def)
			{
				continue;
			}
			const bool bActuator = Cd.Kind == ExoJoints::EExoJointKind::Hinge && ExoView3D::IsSteerActuator(B.Joint);
			const FLinearColor Accent = KindAccent(Cd.Kind, bActuator);
			const FRect& R = Cd.Rect;
			Card(R, bActuator ? FLinearColor(0.060f, 0.082f, 0.098f, 0.94f) : FLinearColor(0.066f, 0.074f, 0.090f, 0.93f));
			const float HX = R.X + 16.f * Sc;
			// icon tile
			ExoUI::DrawRounded(Out, L0 + 2, Geo, FVector2D(HX, R.Y + 12.f * Sc), FVector2D(40.f * Sc, 40.f * Sc), 10.f * Sc, FLinearColor(0.14f, 0.105f, 0.07f, 0.95f), WithA(Accent, 0.7f), 1.f * Sc);
			if (!Def->IconId.IsNone())
			{
				ExoUI::DrawItemIcon(Out, L0 + 3, Geo, FVector2D(HX + 20.f * Sc, R.Y + 32.f * Sc), 30.f * Sc, Def->IconId, Def->Tint, 1.f);
			}
			else
			{
				ExoUI::DrawIcon(Out, L0 + 3, Geo, FVector2D(HX + 20.f * Sc, R.Y + 32.f * Sc), 22.f * Sc, FName(TEXT("gear")), Accent, 1.9f * Sc);
			}
			const float TX = HX + 52.f * Sc;
			const float Row1CY = R.Y + 22.f * Sc;
			float CurX = TX;
			CurX += DrawTextC(Out, L0 + 3, Geo, CurX, Row1CY, ExoUI::Ellipsize(Cd.Title, 15.f * Sc, true, R.W * 0.40f), 15.f * Sc, ExoUI::ColText, true) + 8.f * Sc;
			// kind pill
			{
				const FString KTxt = ExoVehPanel::JointKindLabel(Cd.Kind).ToUpper();
				const float KW = static_cast<float>(ExoUI::MeasureText(KTxt, 9.5f * Sc, true).X) + 16.f * Sc;
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(CurX, Row1CY - 10.f * Sc), FVector2D(KW, 20.f * Sc), 10.f * Sc, WithA(Accent, 0.16f), WithA(Accent, 0.70f), 1.f * Sc);
				DrawTextC(Out, L0 + 4, Geo, CurX + KW * 0.5f, Row1CY, KTxt, 9.5f * Sc, Accent, true, 0.5f);
				CurX += KW + 6.f * Sc;
			}
			if (bActuator)
			{
				const FString ATxt = EXOLOC("РУЛЕВОЙ", "STEERING");
				const float AW = static_cast<float>(ExoUI::MeasureText(ATxt, 9.5f * Sc, true).X) + 16.f * Sc;
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(CurX, Row1CY - 10.f * Sc), FVector2D(AW, 20.f * Sc), 10.f * Sc, WithA(ExoUI::ColCyan, 0.18f), WithA(ExoUI::ColCyan, 0.8f), 1.f * Sc);
				DrawTextC(Out, L0 + 4, Geo, CurX + AW * 0.5f, Row1CY, ATxt, 9.5f * Sc, ExoUI::ColCyan, true, 0.5f);
				CurX += AW + 6.f * Sc;
			}
			// block number pill on the right
			{
				const FString BTxt = FString::Printf(TEXT("%s #%d"), *EXOLOC("Блок", "Block"), Cd.Block);
				const float BW = static_cast<float>(ExoUI::MeasureText(BTxt, 10.f * Sc, true).X) + 18.f * Sc;
				const float RX = R.R() - 16.f * Sc;
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(RX - BW, Row1CY - 10.f * Sc), FVector2D(BW, 20.f * Sc), 10.f * Sc, FLinearColor(0.075f, 0.085f, 0.102f, 0.92f), ExoUI::ColBorder, 1.f * Sc);
				DrawTextC(Out, L0 + 4, Geo, RX - BW * 0.5f, Row1CY, BTxt, 10.f * Sc, ExoUI::ColTextDim, true, 0.5f);
			}
			// live state + head / moving side
			const float Line2CY = R.Y + 43.f * Sc;
			const float Line3CY = R.Y + 58.f * Sc;
			DrawTextC(Out, L0 + 3, Geo, TX, Line2CY, ExoUI::Ellipsize(MechStateLine(Cd.Kind, B.Joint, B.JointState), 10.5f * Sc, true, R.R() - 16.f * Sc - TX), 10.5f * Sc, ExoUI::ColText, false);
			DrawTextC(Out, L0 + 3, Geo, TX, Line3CY, ExoUI::Ellipsize(MechHeadLine(B.JointState), 9.5f * Sc, false, R.R() - 16.f * Sc - TX), 9.5f * Sc, B.JointState.bHasHead ? ExoUI::ColTextDim : ExoUI::ColStatOrange, false);
			ExoUI::DrawRect(Out, L0 + 2, Geo, FVector2D(R.X + 16.f * Sc, R.Y + 67.f * Sc), FVector2D(R.W - 32.f * Sc, 1.f * Sc), WithA(ExoUI::ColBorder, 0.8f));
			// hint line
			DrawTextC(Out, L0 + 2, Geo, Cd.HintRect.X, Cd.HintRect.Y + Cd.HintRect.H * 0.5f, ExoUI::Ellipsize(MechKindHint(Cd.Kind), 9.f * Sc, false, Cd.HintRect.W), 9.f * Sc, ExoUI::ColTextFaint, false);
		}

		// row labels + hints
		for (const FMechRowVis& RV : O.Rows)
		{
			if (RV.Rect.B() < V.Y - 4.f * Sc || RV.Rect.Y > V.B() + 4.f * Sc)
			{
				continue;
			}
			if (RV.bActionRow)
			{
				DrawTextC(Out, L0 + 3, Geo, RV.Rect.X, RV.RowCY, ActionRowLabel(RV.Kind), 12.f * Sc, ExoUI::ColText, true);
				continue;
			}
			const bool bHovRow = bIn && RV.Rect.Contains(MP) && V.Contains(MP) && !bDragActive;
			DrawTextC(Out, L0 + 3, Geo, RV.Rect.X, RV.RowCY - 8.f * Sc, ExoUI::Ellipsize(ExoVehPanel::JointFieldLabelSafe(RV.Field), 12.f * Sc, true, RV.LabelMaxW), 12.f * Sc, bHovRow ? FLinearColor(1.f, 1.f, 1.f, 1.f) : ExoUI::ColText, true);
			DrawTextC(Out, L0 + 3, Geo, RV.Rect.X, RV.RowCY + 11.f * Sc, ExoUI::Ellipsize(ExoVehPanel::JointFieldHint(RV.Field, RV.Kind), 9.5f * Sc, false, RV.LabelMaxW), 9.5f * Sc, bHovRow ? ExoUI::ColTextDim : ExoUI::ColTextFaint, false);
		}

		// continuous sliders
		for (const FMechSliderVis& Sl : O.Sliders)
		{
			if (Sl.Row.B() < V.Y - 4.f * Sc || Sl.Row.Y > V.B() + 4.f * Sc)
			{
				continue;
			}
			if (!S.Blocks.IsValidIndex(Sl.Block))
			{
				continue;
			}
			const FExoBlockInstance& B = S.Blocks[Sl.Block];
			float Val = Sl.CurValue;
			const bool bDragThis = IsSliderDragging(Sl, Val);
			const bool bHovBand = bIn && Sl.Hit.Contains(MP) && V.Contains(MP) && !Sl.Minus.Contains(MP) && !Sl.Plus.Contains(MP) && !bDragActive;
			ExoJoints::FExoJointSettings Preview = B.Joint;
			ExoVehPanel::JointSetField(Preview, Sl.Field, Val);
			const FString ValTxt = ExoVehPanel::FormatJointField(Sl.Kind, Preview, Sl.Field);
			DrawTextC(Out, L0 + 4, Geo, Sl.ValueRight, Sl.Row.Y + 15.f * Sc, ValTxt, 12.5f * Sc, bDragThis ? ExoUI::ColAccentHi : (Sl.bModified ? ExoUI::ColAccentHi : ExoUI::ColText), true, 1.0f);
			PaintStepBtn(Sl.Minus, false, Hover(Sl.Minus) && !bDragActive);
			PaintStepBtn(Sl.Plus, true, Hover(Sl.Plus) && !bDragActive);
			// reset-to-default button
			{
				const bool bHov = Hover(Sl.Reset) && !bDragActive;
				ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Sl.Reset.X, Sl.Reset.Y), FVector2D(Sl.Reset.W, Sl.Reset.H), 6.f * Sc,
					bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot, Sl.bResetEnabled && bHov ? WithA(ExoUI::ColAccent, 0.85f) : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder), 1.f * Sc);
				ExoUI::DrawIcon(Out, L0 + 4, Geo, Sl.Reset.Center(), Sl.Reset.W * 0.56f, FName(TEXT("rotate")), Sl.bResetEnabled ? (bHov ? ExoUI::ColAccentHi : ExoUI::ColText) : ExoUI::ColTextFaint, 1.8f * Sc);
			}
			// track
			const FRect& Tr = Sl.Track;
			const float Frac = FMath::Clamp((Val - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
			const float DefFrac = FMath::Clamp((Sl.DefaultValue - Sl.Min) / FMath::Max(0.0001f, Sl.Max - Sl.Min), 0.f, 1.f);
			ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Tr.X, Tr.Y), FVector2D(Tr.W, Tr.H), Tr.H * 0.5f,
				FLinearColor(0.03f, 0.035f, 0.045f, 0.92f), bDragThis || bHovBand ? WithA(ExoUI::ColAccent, 0.8f) : WithA(ExoUI::ColBorderHi, 0.9f), 1.f * Sc);
			const float InnerW = Tr.W - 2.f * Sc;
			const float FW = Frac * InnerW;
			if (FW > 0.5f)
			{
				ExoUI::DrawRounded(Out, L0 + 4, Geo, FVector2D(Tr.X + 1.f * Sc, Tr.Y + 1.f * Sc), FVector2D(FMath::Max(FW, Tr.H - 2.f * Sc), Tr.H - 2.f * Sc), FMath::Max(1.f, Tr.H * 0.5f - 1.f * Sc), bDragThis ? ExoUI::ColAccentHi : ExoUI::ColAccent);
			}
			const float DX = Tr.X + 1.f * Sc + DefFrac * InnerW;
			ExoUI::DrawRect(Out, L0 + 4, Geo, FVector2D(DX - 0.75f * Sc, Tr.Y - 3.f * Sc), FVector2D(1.5f * Sc, Tr.H + 6.f * Sc), FLinearColor(1.f, 1.f, 1.f, 0.30f));
			const float HXp = Tr.X + 1.f * Sc + FW;
			const float HYp = Tr.Y + Tr.H * 0.5f;
			const float HR = FMath::Min(Tr.H * 0.5f + 2.f * Sc, 8.f * Sc);
			if (bDragThis || bHovBand) { ExoUI::DrawCircle(Out, L0 + 4, Geo, FVector2D(HXp, HYp), HR + 4.f * Sc, WithA(ExoUI::ColAccent, 0.28f)); }
			ExoUI::DrawCircle(Out, L0 + 5, Geo, FVector2D(HXp, HYp), HR, bDragThis ? FLinearColor(1.f, 0.86f, 0.72f, 1.f) : FLinearColor(0.96f, 0.96f, 0.97f, 1.f), ExoUI::ColAccent, 2.f * Sc);
		}

		// discrete chips
		for (const FMechChipVis& Chip : O.Chips)
		{
			const float CCY = Chip.Rect.Y + Chip.Rect.H * 0.5f;
			if (CCY < V.Y - 8.f * Sc || CCY > V.B() + 8.f * Sc)
			{
				continue;
			}
			const bool bHov = Hover(Chip.Rect) && !bDragActive;
			const FLinearColor Fill = Chip.bActive ? ExoUI::ColAccent : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
			const FLinearColor Border = Chip.bActive ? ExoUI::ColAccentHi : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
			const FLinearColor TxtCol = Chip.bActive ? FLinearColor(0.07f, 0.07f, 0.08f, 1.f) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
			ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Chip.Rect.X, Chip.Rect.Y), FVector2D(Chip.Rect.W, Chip.Rect.H), Chip.Rect.H * 0.5f, Fill, Border, Chip.bActive ? 1.4f * Sc : 1.f * Sc);
			DrawTextC(Out, L0 + 4, Geo, Chip.Rect.X + Chip.Rect.W * 0.5f, CCY, ExoUI::Ellipsize(ExoVehPanel::JointChipLabel(KindOfBlock(S, Chip.Block), Chip.Field, Chip.Value), 11.f * Sc, true, Chip.Rect.W - 10.f * Sc), 11.f * Sc, TxtCol, true, 0.5f);
		}

		// action buttons
		for (const FMechBtnVis& Btn : O.Btns)
		{
			const float BCY = Btn.Rect.Y + Btn.Rect.H * 0.5f;
			if (BCY < V.Y - 12.f * Sc || BCY > V.B() + 12.f * Sc)
			{
				continue;
			}
			const bool bHov = Hover(Btn.Rect) && !bDragActive;
			const FLinearColor BF = Btn.bPrimary ? (bHov ? FLinearColor(0.22f, 0.14f, 0.075f, 0.98f) : FLinearColor(0.14f, 0.105f, 0.07f, 0.95f)) : (bHov ? ExoUI::ColSlotHi : ExoUI::ColSlot);
			const FLinearColor BB = Btn.bPrimary ? ExoUI::ColAccentLine : (bHov ? ExoUI::ColBorderHi : ExoUI::ColBorder);
			const FLinearColor BT = Btn.bPrimary ? (bHov ? ExoUI::ColAccentHi : FLinearColor(1.f, 0.72f, 0.42f, 1.f)) : (bHov ? ExoUI::ColText : ExoUI::ColTextDim);
			ExoUI::DrawRounded(Out, L0 + 3, Geo, FVector2D(Btn.Rect.X, Btn.Rect.Y), FVector2D(Btn.Rect.W, Btn.Rect.H), 7.f * Sc, BF, BB, 1.f * Sc);
			const FString Lbl = Btn.Action == 1 ? EXOLOC("Выдвинуть", "Extend") : (Btn.Action == 2 ? EXOLOC("Втянуть", "Retract") : EXOLOC("Стоп", "Stop"));
			DrawTextC(Out, L0 + 4, Geo, Btn.Rect.X + Btn.Rect.W * 0.5f, BCY, ExoUI::Ellipsize(Lbl, 11.f * Sc, true, Btn.Rect.W - 10.f * Sc), 11.f * Sc, BT, true, 0.5f);
		}

		Out.PopClip();

		// ---- scrollbar
		if (O.MaxScroll > 0.5f)
		{
			const float TrackW = 3.5f * Sc;
			const float TrackX = V.R() - 4.f * Sc;
			const float ContentH = V.H + O.MaxScroll;
			const float ThumbH = FMath::Clamp(V.H * V.H / FMath::Max(ContentH, 1.f), 30.f * Sc, V.H);
			const float ThumbY = V.Y + (V.H - ThumbH) * FMath::Clamp(O.Scroll / FMath::Max(O.MaxScroll, 1.f), 0.f, 1.f);
			const bool bHovBar = bIn && MP.X >= V.R() - 11.f * Sc && MP.X <= V.R() + 3.f * Sc && MP.Y >= V.Y && MP.Y <= V.B();
			ExoUI::DrawRounded(Out, L0 + 6, Geo, FVector2D(TrackX, V.Y), FVector2D(TrackW, V.H), TrackW * 0.5f, FLinearColor(1.f, 1.f, 1.f, 0.07f));
			ExoUI::DrawRounded(Out, L0 + 7, Geo, FVector2D(TrackX, ThumbY), FVector2D(TrackW, ThumbH), TrackW * 0.5f,
				bScrollDrag ? ExoUI::ColAccent : (bHovBar ? FLinearColor(1.f, 1.f, 1.f, 0.46f) : FLinearColor(1.f, 0.62f, 0.32f, 0.40f)));
		}
	}
}

// QA: ExoVehPanelSelfTest - runs the pure-helper checks of the Stage 5.9 vehicle panel and logs the result
// (also runnable through Exo.UI.QAScript "exec ExoVehPanelSelfTest" or -ExecCmds). Not wired into ExoSelfTestCommandlet.
static FAutoConsoleCommand GExoVehPanelSelfTestCmd(
	TEXT("ExoVehPanelSelfTest"),
	TEXT("QA: run the Stage 5.9 vehicle tuning panel pure-helper self checks (presets, snapping, discrete detection, fallbacks)."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		TArray<FString> Fails;
		const int32 Checks = ExoVehPanel::RunSelfTests(Fails);
		for (const FString& F : Fails)
		{
			UE_LOG(LogExoWorld, Error, TEXT("ExoVehPanelSelfTest: [FAIL] %s"), *F);
		}
		UE_LOG(LogExoWorld, Log, TEXT("ExoVehPanelSelfTest: %d checks, %d failures."), Checks, Fails.Num());
	}));