// ExoWorld Stage 6.0 (Agent SEAT-HUD) — pure pilot-seat cockpit HUD model + self-tests. See ExoSeatedHudModel.h.
#include "UI/ExoSeatedHudModel.h"

#include <limits>

namespace ExoSeatedHud
{
	namespace
	{
		FString L(bool bRu, const TCHAR* Ru, const TCHAR* En)
		{
			return bRu ? FString(Ru) : FString(En);
		}

		float Fin(float V, float Fallback = 0.0f)
		{
			return FMath::IsFinite(V) ? V : Fallback;
		}

		float FinNonNeg(float V)
		{
			return FMath::Max(0.0f, Fin(V, 0.0f));
		}

		int32 FinCount(int32 V)
		{
			return FMath::Max(0, V);
		}

		FString FmtPctInt(int32 Pct)
		{
			return FString::Printf(TEXT("%d %%"), Pct);
		}

		FString TiltDegText(float UpZ, bool bRu)
		{
			const float Clamped = FMath::Clamp(UpZ, -1.0f, 1.0f);
			const int32 Deg = FMath::RoundToInt(FMath::RadiansToDegrees(FMath::Acos(Clamped)));
			return FString::Printf(TEXT("%s %d°"), bRu ? TEXT("Крен") : TEXT("Tilt"), Deg);
		}
	}

	// ==================================================================================== formatting helpers
	FString FormatPowerW(float Watts, bool bRu)
	{
		const float A = FMath::Abs(Fin(Watts, 0.0f));
		if (A < 999.5f)
		{
			return FString::Printf(TEXT("%d %s"), FMath::RoundToInt(A), bRu ? TEXT("Вт") : TEXT("W"));
		}
		if (A < 999500.0f)
		{
			return FString::Printf(TEXT("%.2f %s"), A / 1000.0f, bRu ? TEXT("кВт") : TEXT("kW"));
		}
		return FString::Printf(TEXT("%.2f %s"), A / 1000000.0f, bRu ? TEXT("МВт") : TEXT("MW"));
	}

	FString FormatSignedPowerW(float Watts, bool bRu)
	{
		const float W = Fin(Watts, 0.0f);
		if (FMath::Abs(W) < 0.5f)
		{
			return bRu ? TEXT("0 Вт") : TEXT("0 W");
		}
		return FString::Printf(TEXT("%s%s"), W > 0.0f ? TEXT("+") : TEXT("-"), *FormatPowerW(FMath::Abs(W), bRu));
	}

	FString FormatEnergyWh(float Wh, bool bRu)
	{
		const float A = FMath::Abs(Fin(Wh, 0.0f));
		if (A < 999.5f)
		{
			return FString::Printf(TEXT("%d %s"), FMath::RoundToInt(A), bRu ? TEXT("Вт·ч") : TEXT("Wh"));
		}
		return FString::Printf(TEXT("%.2f %s"), A / 1000.0f, bRu ? TEXT("кВт·ч") : TEXT("kWh"));
	}

	FString FormatPowerPerMass(float WPerKg, bool bRu)
	{
		const float R = FinNonNeg(WPerKg);
		return FString::Printf(TEXT("%.1f %s (%.1f %s)"), R, bRu ? TEXT("Вт/кг") : TEXT("W/kg"), R, bRu ? TEXT("кВт/т") : TEXT("kW/t"));
	}

	// ==================================================================================== model
	FModel BuildModel(const FInput& In)
	{
		FModel M;
		const bool bRu = In.bRussian;

		// ---- sanitize (NaN / inf guards)
		const float StoredWh = FinNonNeg(In.StoredWh);
		const float CapacityWh = FinNonNeg(In.CapacityWh);
		const float GenW = FinNonNeg(In.GenW);
		const float GenSolarW = FinNonNeg(In.GenSolarW);
		const float GenWindW = FinNonNeg(In.GenWindW);
		const float GenHydroW = FinNonNeg(In.GenHydroW);
		const float UseW = FinNonNeg(In.UseW);
		const float DischargeW = FinNonNeg(In.DischargeW);
		const float ChargeW = FinNonNeg(In.ChargeW);
		const float BatteryMaxDischargeW = FinNonNeg(In.BatteryMaxDischargeW);
		const float DriveRequestW = FinNonNeg(In.DriveRequestW);
		const float DriveSuppliedW = FinNonNeg(In.DriveSuppliedW);
		const float SpeedKmh = Fin(In.SpeedKmh, 0.0f);
		const float Throttle = FMath::Clamp(Fin(In.Throttle, 0.0f), -1.0f, 1.0f);
		const float Steer = FMath::Clamp(Fin(In.Steer, 0.0f), -1.0f, 1.0f);
		const float Brake = FMath::Clamp(Fin(In.Brake, 0.0f), 0.0f, 1.0f);
		const int32 UnitCount = FinCount(In.UnitCount);
		const int32 ContactCount = FMath::Clamp(FinCount(In.ContactCount), 0, UnitCount);
		const int32 WheelCount = FinCount(In.WheelCount);
		const int32 FixedSteerWheelCount = FMath::Clamp(FinCount(In.FixedSteerWheelCount), 0, WheelCount);
		const int32 IncompleteDriveCount = FinCount(In.IncompleteDriveCount);
		const float UpZ = FMath::Clamp(Fin(In.UpZ, 1.0f), -1.0f, 1.0f);
		const float MassKg = FinNonNeg(In.MassKg);
		const float EstMaxPowerW = FinNonNeg(In.EstMaxPowerW);

		// ---- energy
		M.Charge01 = (CapacityWh > 0.0f) ? FMath::Clamp(StoredWh / CapacityWh, 0.0f, 1.0f) : 0.0f;
		M.ChargePct = FMath::Clamp(FMath::RoundToInt(M.Charge01 * 100.0f), 0, 100);
		M.ChargeBucket = (M.ChargePct > 50) ? EChargeBucket::High : ((M.ChargePct >= 20) ? EChargeBucket::Mid : EChargeBucket::Low);
		M.GenW = GenW;
		M.UseW = UseW;
		M.UnitCount = UnitCount;
		M.ContactCount = ContactCount;
		M.NetW = GenW + DischargeW - UseW - ChargeW;
		const float BatteryAvailW = (CapacityWh > 0.0f && StoredWh > BatteryNonEmptyWh) ? BatteryMaxDischargeW : 0.0f;
		M.SupplyLimitW = GenW + BatteryAvailW;

		M.Title = L(bRu, TEXT("КРЕСЛО ПИЛОТА"), TEXT("PILOT SEAT"));
		M.ChargeCaption = L(bRu, TEXT("ЗАРЯД"), TEXT("CHARGE"));
		M.ChargeText = FString::Printf(TEXT("%s / %s"), *FormatEnergyWh(StoredWh, bRu), *FormatEnergyWh(CapacityWh, bRu));
		M.ChargePctText = FmtPctInt(M.ChargePct);
		M.GenText = FString::Printf(TEXT("%s %s"), bRu ? TEXT("Выработка") : TEXT("Generation"), *FormatPowerW(GenW, bRu));
		M.GenBreakdownText = FString::Printf(TEXT("%s %s · %s %s · %s %s"),
			bRu ? TEXT("Солнце") : TEXT("Solar"), *FormatPowerW(GenSolarW, bRu),
			bRu ? TEXT("Ветер") : TEXT("Wind"), *FormatPowerW(GenWindW, bRu),
			bRu ? TEXT("Гидро") : TEXT("Hydro"), *FormatPowerW(GenHydroW, bRu));
		M.UseText = FString::Printf(TEXT("%s %s"), bRu ? TEXT("Расход") : TEXT("Consumption"), *FormatPowerW(UseW, bRu));
		M.NetText = FString::Printf(TEXT("%s %s"), bRu ? TEXT("Баланс") : TEXT("Balance"), *FormatSignedPowerW(M.NetW, bRu));
		M.SupplyText = FString::Printf(TEXT("%s %s"), bRu ? TEXT("Предел отдачи") : TEXT("Supply limit"), *FormatPowerW(M.SupplyLimitW, bRu));
		if (DischargeW > 1.0f)
		{
			M.StateText = L(bRu, TEXT("Разряд"), TEXT("Discharging"));
		}
		else if (ChargeW > 1.0f)
		{
			M.StateText = L(bRu, TEXT("Заряд"), TEXT("Charging"));
		}
		else if (M.NetW > 1.0f)
		{
			M.StateText = L(bRu, TEXT("Избыток"), TEXT("Surplus"));
		}
		else if (M.NetW < -1.0f)
		{
			M.StateText = L(bRu, TEXT("Дефицит"), TEXT("Deficit"));
		}
		else
		{
			M.StateText = L(bRu, TEXT("Норма"), TEXT("Stable"));
		}

		// ---- drive section
		M.bShowDrive = In.bHasVehicleParts || UnitCount > 0 || IncompleteDriveCount > 0 || DriveRequestW > 0.5f;
		M.bShowSpeed = M.bShowDrive;
		M.DriveCaption = L(bRu, TEXT("ХОДОВАЯ"), TEXT("DRIVETRAIN"));
		M.SpeedValueText = FString::Printf(TEXT("%d"), FMath::RoundToInt(FMath::Abs(SpeedKmh)));
		M.SpeedUnitText = L(bRu, TEXT("км/ч"), TEXT("km/h"));
		M.DirBadgeText = (SpeedKmh > StoppedSpeedKmh) ? L(bRu, TEXT("Вперёд"), TEXT("Forward"))
			: ((SpeedKmh < -StoppedSpeedKmh) ? L(bRu, TEXT("Назад"), TEXT("Reverse")) : L(bRu, TEXT("Стоит"), TEXT("Stopped")));
		M.ThrottleClamped = Throttle;
		M.SteerClamped = Steer;
		M.BrakeClamped = Brake;
		M.DriveRatioPct = (DriveRequestW > 0.5f) ? FMath::RoundToInt(FMath::Clamp(DriveSuppliedW / DriveRequestW, 0.0f, 2.0f) * 100.0f) : 0;
		if (DriveRequestW > 0.5f)
		{
			M.PowerText = FString::Printf(TEXT("%s %s / %s (%d %%)"), bRu ? TEXT("Привод") : TEXT("Drive"),
				*FormatPowerW(DriveSuppliedW, bRu), *FormatPowerW(DriveRequestW, bRu), M.DriveRatioPct);
		}
		else
		{
			M.PowerText = FString::Printf(TEXT("%s %s%s"), bRu ? TEXT("Привод") : TEXT("Drive"), *FormatPowerW(0.0f, bRu),
				bRu ? TEXT(" (нет запроса)") : TEXT(" (idle)"));
		}
		M.ContactText = FString::Printf(TEXT("%s %d/%d"), bRu ? TEXT("Опоры") : TEXT("Contacts"), ContactCount, UnitCount);
		M.TiltText = TiltDegText(UpZ, bRu);
		M.StatusPillText = In.bHasVehicleParts ? L(bRu, TEXT("Активен"), TEXT("Active")) : L(bRu, TEXT("Не активен"), TEXT("Inactive"));

		// ---- diagnostics
		auto PushDiag = [&M](EDiagId Id, EDiagSeverity Severity, const FString& Text)
		{
			FDiagnostic D;
			D.Id = Id;
			D.Severity = Severity;
			D.Priority = static_cast<int32>(Id);
			D.Text = Text;
			M.Diagnostics.Add(MoveTemp(D));
		};

		if (M.bShowDrive)
		{
			// 0) No power at all: no generation and no usable battery discharge.
			if (GenW < 0.5f && BatteryAvailW < 0.5f)
			{
				FString Txt;
				if (CapacityWh <= 0.0f)
				{
					Txt = L(bRu, TEXT("Нет энергии: нет батареи и генерации — постройте батарею или генератор"),
						TEXT("No power: no battery and no generation — build a battery or a generator"));
				}
				else if (StoredWh <= BatteryNonEmptyWh)
				{
					Txt = L(bRu, TEXT("Нет энергии: батарея разряжена (0 %) — включите генераторы или зарядите батареи"),
						TEXT("No power: battery is empty (0 %) — turn on generators or charge the batteries"));
				}
				else
				{
					Txt = L(bRu, TEXT("Нет энергии: нет выработки и батарея не отдаёт ток"),
						TEXT("No power: no generation and the battery is not discharging"));
				}
				PushDiag(EDiagId::NoPower, EDiagSeverity::Critical, Txt);
			}

			// 1) No ground contact.
			if (UnitCount > 0 && ContactCount <= 0)
			{
				const bool bMovingIntent = FMath::Abs(Throttle) > AutoHoldIdleInput;
				PushDiag(EDiagId::NoContacts, bMovingIntent ? EDiagSeverity::Critical : EDiagSeverity::Warn,
					FString::Printf(TEXT("%s (%d/%d)"), bRu ? TEXT("Нет опоры: колёса/гусеницы в воздухе") : TEXT("No ground contact: wheels/tracks are airborne"),
						ContactCount, UnitCount));
			}

			// 2) Upside down.
			if (UpZ < InvertedUpZ)
			{
				PushDiag(EDiagId::Inverted, EDiagSeverity::Critical,
					L(bRu, TEXT("Крафт перевёрнут — переверните его"), TEXT("Craft is upside down — flip it back")));
			}

			// 3) Power deficit: the drives request more than they receive.
			if (DriveRequestW > DeficitRequestMinW && DriveSuppliedW < DeficitSupplyRatio * DriveRequestW)
			{
				const float Ratio = FMath::Clamp(DriveSuppliedW / DriveRequestW, 0.0f, 1.0f);
				PushDiag(EDiagId::PowerDeficit, Ratio < 0.5f ? EDiagSeverity::Critical : EDiagSeverity::Warn,
					FString::Printf(TEXT("%s %s, %s (%d %%)"),
						bRu ? TEXT("Не хватает мощности: приводам нужно") : TEXT("Not enough power: drives need"),
						*FormatPowerW(DriveRequestW, bRu), *FormatPowerW(DriveSuppliedW, bRu), FMath::RoundToInt(Ratio * 100.0f)));
			}

			// 4) Steering disabled on all wheels and no steering hinge actuator.
			if (WheelCount > 0 && FixedSteerWheelCount >= WheelCount && !In.bSteerActuatorPresent)
			{
				PushDiag(EDiagId::SteerDisabled, EDiagSeverity::Warn,
					L(bRu, TEXT("Руль отключён у всех колёс — назначьте рулевой шарнир во вкладке «Движение»"),
						TEXT("Steering is disabled on all wheels — assign a steering hinge in the Drivetrain tab")));
			}

			// 5) No drive units.
			if (UnitCount <= 0)
			{
				PushDiag(EDiagId::NoUnits, IncompleteDriveCount > 0 ? EDiagSeverity::Warn : EDiagSeverity::Critical,
					L(bRu, TEXT("Нет движителей — установите колёса или гусеницы"), TEXT("No drive units — place wheels or tracks")));
			}

			// 6) Unfinished drive units.
			if (IncompleteDriveCount > 0)
			{
				PushDiag(EDiagId::IncompleteDrives, UnitCount <= 0 ? EDiagSeverity::Critical : EDiagSeverity::Warn,
					FString::Printf(TEXT("%s: %d"), bRu ? TEXT("Движители не достроены") : TEXT("Unfinished drive units"), IncompleteDriveCount));
			}

			// 7) Steep tilt (not yet inverted).
			if (UpZ >= InvertedUpZ && UpZ < SteepTiltUpZ)
			{
				const int32 Deg = FMath::RoundToInt(FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(UpZ, -1.0f, 1.0f))));
				PushDiag(EDiagId::SteepTilt, EDiagSeverity::Warn,
					FString::Printf(TEXT("%s: %d° — %s"), bRu ? TEXT("Сильный крен") : TEXT("Steep tilt"), Deg,
						bRu ? TEXT("крафт может опрокинуться") : TEXT("the craft may tip over")));
			}

			// 8) Low power per mass (heavy / underpowered craft).
			if (UnitCount > 0 && MassKg > 1.0f)
			{
				const float PowerW = EstMaxPowerW > 0.5f ? EstMaxPowerW : M.SupplyLimitW;
				const float PerKg = PowerW / MassKg;
				if (PowerW > 0.5f && PerKg < LowPowerPerMassWPerKg)
				{
					PushDiag(EDiagId::LowPowerPerMass, EDiagSeverity::Warn,
						FString::Printf(TEXT("%s: %s — %s"), bRu ? TEXT("Тяжёлый крафт") : TEXT("Heavy craft"),
							*FormatPowerPerMass(PerKg, bRu), bRu ? TEXT("мало мощности на массу") : TEXT("low power-to-mass")));
				}
			}

			// 9) Parking brake (Space).
			if (Brake > ParkingBrakeThreshold)
			{
				PushDiag(EDiagId::ParkingBrake, EDiagSeverity::Info,
					L(bRu, TEXT("Стояночный тормоз включён (Пробел)"), TEXT("Parking brake engaged (Space)")));
			}

			// 10) Auto-hold: idle driver, craft held in place.
			if (In.bAutoHoldSetting && Brake <= ParkingBrakeThreshold && FMath::Abs(Throttle) < AutoHoldIdleInput && FMath::Abs(SpeedKmh) < AutoHoldIdleSpeedKmh)
			{
				PushDiag(EDiagId::AutoHold, EDiagSeverity::Info,
					L(bRu, TEXT("Автоудержание: крафт удерживается на месте (нажмите W/S для движения)"),
						TEXT("Auto-hold: craft is held in place (press W/S to move)")));
			}
		}

		// Stable sort by priority (lower = shown first). Diagnostics are already pushed in priority order.
		M.Diagnostics.Sort([](const FDiagnostic& A, const FDiagnostic& B) { return A.Priority < B.Priority; });
		M.WarningCount = 0;
		for (const FDiagnostic& D : M.Diagnostics)
		{
			if (D.Severity >= EDiagSeverity::Warn)
			{
				++M.WarningCount;
			}
		}
		if (M.bShowDrive)
		{
			M.bHealthy = (M.WarningCount == 0);
			M.HealthText = M.bHealthy ? L(bRu, TEXT("Ходовая в норме — готов к движению"), TEXT("Drivetrain OK — ready to drive")) : FString();
		}
		else
		{
			M.bHealthy = false;
			M.HealthText = L(bRu, TEXT("Ходовая не установлена"), TEXT("No drivetrain installed"));
		}

		M.FooterHintText = L(bRu,
			TEXT("F/Esc — выйти · K — панель · W/S — газ · A/D — руль · Пробел — тормоз"),
			TEXT("F/Esc — exit · K — panel · W/S — throttle · A/D — steer · Space — brake"));
		return M;
	}

	// ==================================================================================== self-tests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bCond, const TCHAR* Label)
		{
			(bCond ? OutPass : OutFail).Add(FString(Label));
		};
		auto HasDiag = [](const FModel& M, EDiagId Id) -> const FDiagnostic*
		{
			for (const FDiagnostic& D : M.Diagnostics)
			{
				if (D.Id == Id)
				{
					return &D;
				}
			}
			return nullptr;
		};
		auto HealthyInput = []() -> FInput
		{
			FInput I;
			I.StoredWh = 800.0f; I.CapacityWh = 1000.0f;
			I.GenW = 500.0f; I.GenSolarW = 500.0f;
			I.UseW = 700.0f;
			I.BatteryMaxDischargeW = 1000.0f;
			I.DriveRequestW = 600.0f; I.DriveSuppliedW = 600.0f;
			I.SpeedKmh = 20.0f; I.Throttle = 0.8f; I.Steer = 0.1f; I.Brake = 0.0f;
			I.UnitCount = 4; I.ContactCount = 4; I.WheelCount = 4; I.FixedSteerWheelCount = 2;
			I.IncompleteDriveCount = 0; I.bSteerActuatorPresent = false; I.bAutoHoldSetting = true;
			I.UpZ = 1.0f; I.MassKg = 1000.0f; I.EstMaxPowerW = 12000.0f;
			I.bHasVehicleParts = true; I.bRussian = true;
			return I;
		};

		// 1) charge % and clamp
		{
			FInput I = HealthyInput(); I.StoredWh = 1500.0f; I.CapacityWh = 2000.0f;
			const FModel A = BuildModel(I);
			I.StoredWh = 3000.0f; const FModel B = BuildModel(I);
			I.StoredWh = -50.0f; const FModel C = BuildModel(I);
			Check(A.ChargePct == 75 && FMath::IsNearlyEqual(A.Charge01, 0.75f, 0.001f) && B.ChargePct == 100 && FMath::IsNearlyEqual(B.Charge01, 1.0f)
				&& C.ChargePct == 0 && FMath::IsNearlyEqual(C.Charge01, 0.0f) && A.ChargePctText == TEXT("75 %"),
				TEXT("ExoSeatedHud: charge % = stored / capacity, clamped to 0..100 %"));
		}

		// 2) colour buckets: > 50 high, 20..50 mid, < 20 low
		{
			FInput I = HealthyInput(); I.CapacityWh = 100.0f;
			I.StoredWh = 51.0f; const EChargeBucket B51 = BuildModel(I).ChargeBucket;
			I.StoredWh = 50.0f; const EChargeBucket B50 = BuildModel(I).ChargeBucket;
			I.StoredWh = 20.0f; const EChargeBucket B20 = BuildModel(I).ChargeBucket;
			I.StoredWh = 19.0f; const EChargeBucket B19 = BuildModel(I).ChargeBucket;
			I.StoredWh = 0.0f; const EChargeBucket B0 = BuildModel(I).ChargeBucket;
			Check(B51 == EChargeBucket::High && B50 == EChargeBucket::Mid && B20 == EChargeBucket::Mid && B19 == EChargeBucket::Low && B0 == EChargeBucket::Low,
				TEXT("ExoSeatedHud: charge buckets -> >50 % High, 20..50 % Mid, <20 % Low"));
		}

		// 3) capacity 0 edge
		{
			FInput I = HealthyInput(); I.CapacityWh = 0.0f; I.StoredWh = 500.0f;
			const FModel M = BuildModel(I);
			Check(M.ChargePct == 0 && FMath::IsNearlyEqual(M.Charge01, 0.0f) && M.ChargeBucket == EChargeBucket::Low
				&& M.ChargeText.Contains(TEXT("0")) && !M.ChargePctText.Contains(TEXT("nan"), ESearchCase::IgnoreCase),
				TEXT("ExoSeatedHud: capacity 0 -> charge 0 % (no division by zero / NaN)"));
		}

		// 4) generation breakdown sum + formatting
		{
			FInput I = HealthyInput(); I.GenSolarW = 800.0f; I.GenWindW = 300.0f; I.GenHydroW = 100.0f; I.GenW = 1200.0f;
			const FModel M = BuildModel(I);
			Check(M.GenText == FString(TEXT("Выработка 1.20 кВт"))
				&& M.GenBreakdownText == FString(TEXT("Солнце 800 Вт · Ветер 300 Вт · Гидро 100 Вт")),
				TEXT("ExoSeatedHud: generation total 1.20 kW and RU breakdown solar/wind/hydro"));
		}

		// 5) balance sign + state
		{
			FInput I = HealthyInput(); I.GenW = 1200.0f; I.UseW = 900.0f; I.DischargeW = 0.0f; I.ChargeW = 0.0f; I.StoredWh = 1000.0f;
			const FModel Pos = BuildModel(I);
			I.GenW = 500.0f; I.UseW = 800.0f;
			const FModel Neg = BuildModel(I);
			I.GenW = 0.0f; I.UseW = 2000.0f; I.DischargeW = 500.0f;
			const FModel Dis = BuildModel(I);
			I.DischargeW = 0.0f; I.GenW = 2000.0f; I.UseW = 500.0f; I.ChargeW = 500.0f;
			const FModel Chg = BuildModel(I);
			Check(FMath::IsNearlyEqual(Pos.NetW, 300.0f) && Pos.NetText == FString(TEXT("Баланс +300 Вт"))
				&& FMath::IsNearlyEqual(Neg.NetW, -300.0f) && Neg.NetText == FString(TEXT("Баланс -300 Вт"))
				&& FMath::IsNearlyEqual(Dis.NetW, -1500.0f) && Dis.NetText == FString(TEXT("Баланс -1.50 кВт")) && Dis.StateText == FString(TEXT("Разряд"))
				&& FMath::IsNearlyEqual(Chg.NetW, 1000.0f) && Chg.StateText == FString(TEXT("Заряд")),
				TEXT("ExoSeatedHud: net balance = gen + discharge - use - charge, signed text, discharge/charge state"));
		}

		// 6) supply limit = gen + usable battery discharge; EN labels
		{
			FInput I = HealthyInput(); I.GenW = 1200.0f; I.BatteryMaxDischargeW = 800.0f; I.StoredWh = 300.0f; I.CapacityWh = 1000.0f;
			const FModel With = BuildModel(I);
			I.StoredWh = 0.0f;
			const FModel Empty = BuildModel(I);
			I.bRussian = false; I.StoredWh = 500.0f;
			const FModel En = BuildModel(I);
			Check(FMath::IsNearlyEqual(With.SupplyLimitW, 2000.0f) && With.SupplyText == FString(TEXT("Предел отдачи 2.00 кВт"))
				&& FMath::IsNearlyEqual(Empty.SupplyLimitW, 1200.0f)
				&& En.Title == FString(TEXT("PILOT SEAT")) && En.SupplyText == FString(TEXT("Supply limit 2.00 kW"))
				&& En.ChargeCaption == FString(TEXT("CHARGE")) && En.NetText.StartsWith(TEXT("Balance ")),
				TEXT("ExoSeatedHud: supply limit = gen + battery discharge (0 when empty), RU/EN labels"));
		}

		// 7) healthy state: empty diagnostics, healthy text RU/EN
		{
			FInput I = HealthyInput();
			const FModel Ru = BuildModel(I);
			I.bRussian = false;
			const FModel En = BuildModel(I);
			Check(Ru.Diagnostics.Num() == 0 && Ru.bHealthy && Ru.WarningCount == 0
				&& Ru.HealthText == FString(TEXT("Ходовая в норме — готов к движению"))
				&& En.HealthText == FString(TEXT("Drivetrain OK — ready to drive")),
				TEXT("ExoSeatedHud: healthy moving craft -> empty diagnostics, OK status RU/EN"));
		}

		// 8) no power diagnostic (priority 0, critical)
		{
			FInput I = HealthyInput(); I.StoredWh = 0.0f; I.CapacityWh = 500.0f; I.GenW = 0.0f; I.GenSolarW = 0.0f; I.UseW = 0.0f;
			I.DriveRequestW = 500.0f; I.DriveSuppliedW = 0.0f;
			const FModel M = BuildModel(I);
			const FDiagnostic* D = HasDiag(M, EDiagId::NoPower);
			I.bRussian = false;
			const FModel En = BuildModel(I);
			const FDiagnostic* DE = HasDiag(En, EDiagId::NoPower);
			Check(D && D->Priority == 0 && D->Severity == EDiagSeverity::Critical && M.Diagnostics[0].Id == EDiagId::NoPower
				&& D->Text.Contains(TEXT("Нет энергии")) && D->Text.Contains(TEXT("0 %")) && DE && DE->Text.Contains(TEXT("No power")),
				TEXT("ExoSeatedHud: no power -> first diagnostic (priority 0, critical), RU/EN text"));
		}

		// 9) power deficit threshold + text (40 %)
		{
			FInput I = HealthyInput(); I.DriveRequestW = 3000.0f; I.DriveSuppliedW = 1200.0f;
			const FModel M = BuildModel(I);
			const FDiagnostic* D = HasDiag(M, EDiagId::PowerDeficit);
			I.DriveSuppliedW = 2900.0f; // 96.7 % >= 95 % -> OK
			const FModel Ok = BuildModel(I);
			I.DriveSuppliedW = 1200.0f; I.bRussian = false;
			const FModel En = BuildModel(I);
			const FDiagnostic* DE = HasDiag(En, EDiagId::PowerDeficit);
			Check(D && D->Text.Contains(TEXT("Не хватает мощности")) && D->Text.Contains(TEXT("3.00 кВт")) && D->Text.Contains(TEXT("1.20 кВт")) && D->Text.Contains(TEXT("40 %"))
				&& D->Severity == EDiagSeverity::Critical && M.PowerText == FString(TEXT("Привод 1.20 кВт / 3.00 кВт (40 %)")) && M.DriveRatioPct == 40
				&& !HasDiag(Ok, EDiagId::PowerDeficit) && Ok.bHealthy
				&& DE && DE->Text.Contains(TEXT("Not enough power")) && En.PowerText == FString(TEXT("Drive 1.20 kW / 3.00 kW (40 %)")),
				TEXT("ExoSeatedHud: power deficit when supplied < 95 % of request, exact text / ratio, no deficit at 96.7 %"));
		}

		// 10) no ground contact (N/M contacts)
		{
			FInput I = HealthyInput(); I.UnitCount = 2; I.WheelCount = 2; I.ContactCount = 0; I.Throttle = 1.0f; I.SpeedKmh = 0.0f;
			const FModel M = BuildModel(I);
			const FDiagnostic* D = HasDiag(M, EDiagId::NoContacts);
			I.Throttle = 0.0f; I.SpeedKmh = 12.0f;
			const FModel Coast = BuildModel(I);
			const FDiagnostic* DC = HasDiag(Coast, EDiagId::NoContacts);
			Check(D && D->Severity == EDiagSeverity::Critical && D->Text.Contains(TEXT("Нет опоры")) && D->Text.Contains(TEXT("(0/2)"))
				&& DC && DC->Severity == EDiagSeverity::Warn,
				TEXT("ExoSeatedHud: no ground contact (0/N) -> critical under throttle, warning while coasting"));
		}

		// 11) inverted / steep tilt / upright
		{
			FInput I = HealthyInput(); I.ContactCount = 4;
			I.UpZ = 0.3f; const FModel Inv = BuildModel(I);
			I.UpZ = 0.7f; const FModel Steep = BuildModel(I);
			I.UpZ = 0.92f; const FModel Ok = BuildModel(I);
			const FDiagnostic* DI = HasDiag(Inv, EDiagId::Inverted);
			Check(DI && DI->Severity == EDiagSeverity::Critical && !HasDiag(Inv, EDiagId::SteepTilt)
				&& HasDiag(Steep, EDiagId::SteepTilt) && !HasDiag(Steep, EDiagId::Inverted)
				&& !HasDiag(Ok, EDiagId::SteepTilt) && !HasDiag(Ok, EDiagId::Inverted) && Ok.bHealthy,
				TEXT("ExoSeatedHud: upZ < 0.5 inverted (critical), 0.5..0.85 steep tilt warning, >= 0.85 upright OK"));
		}

		// 12) steering disabled on all wheels, with and without a steering hinge actuator
		{
			FInput I = HealthyInput(); I.WheelCount = 2; I.FixedSteerWheelCount = 2; I.bSteerActuatorPresent = false;
			const FModel NoAct = BuildModel(I);
			I.bSteerActuatorPresent = true;
			const FModel WithAct = BuildModel(I);
			I.bSteerActuatorPresent = false; I.FixedSteerWheelCount = 1;
			const FModel Partial = BuildModel(I);
			const FDiagnostic* D = HasDiag(NoAct, EDiagId::SteerDisabled);
			Check(D && D->Severity == EDiagSeverity::Warn && D->Text.Contains(TEXT("Руль отключён")) && D->Text.Contains(TEXT("рулевой шарнир"))
				&& !HasDiag(WithAct, EDiagId::SteerDisabled) && WithAct.bHealthy
				&& !HasDiag(Partial, EDiagId::SteerDisabled),
				TEXT("ExoSeatedHud: all wheels fixed + no hinge actuator -> steering warning; hinge actuator or free wheel clears it"));
		}

		// 13) no drive units
		{
			FInput I = HealthyInput(); I.UnitCount = 0; I.WheelCount = 0; I.FixedSteerWheelCount = 0; I.ContactCount = 0; I.IncompleteDriveCount = 0;
			const FModel M = BuildModel(I);
			const FDiagnostic* D = HasDiag(M, EDiagId::NoUnits);
			Check(D && D->Severity == EDiagSeverity::Critical && M.Diagnostics[0].Id == EDiagId::NoUnits && D->Text.Contains(TEXT("Нет движителей"))
				&& !HasDiag(M, EDiagId::NoContacts),
				TEXT("ExoSeatedHud: structure flagged as vehicle with 0 complete units -> no drive units diagnostic"));
		}

		// 14) incomplete drive units
		{
			FInput I = HealthyInput(); I.IncompleteDriveCount = 2;
			const FModel Some = BuildModel(I);
			const FDiagnostic* D = HasDiag(Some, EDiagId::IncompleteDrives);
			I.UnitCount = 0; I.WheelCount = 0; I.FixedSteerWheelCount = 0; I.ContactCount = 0;
			const FModel None = BuildModel(I);
			const FDiagnostic* DN = HasDiag(None, EDiagId::IncompleteDrives);
			Check(D && D->Severity == EDiagSeverity::Warn && D->Text.Contains(TEXT("2")) && DN && DN->Severity == EDiagSeverity::Critical
				&& None.Diagnostics[0].Id == EDiagId::NoUnits && None.Diagnostics[1].Id == EDiagId::IncompleteDrives,
				TEXT("ExoSeatedHud: unfinished drive units reported (warning with working units, critical with none)"));
		}

		// 15) low power per mass
		{
			FInput I = HealthyInput(); I.MassKg = 4000.0f; I.EstMaxPowerW = 8000.0f; // 2.0 W/kg
			const FModel Heavy = BuildModel(I);
			const FDiagnostic* D = HasDiag(Heavy, EDiagId::LowPowerPerMass);
			I.MassKg = 1000.0f; // 8.0 W/kg
			const FModel Light = BuildModel(I);
			I.MassKg = 4000.0f; I.bRussian = false;
			const FModel En = BuildModel(I);
			const FDiagnostic* DE = HasDiag(En, EDiagId::LowPowerPerMass);
			Check(D && D->Severity == EDiagSeverity::Warn && D->Text.Contains(TEXT("Тяжёлый крафт")) && D->Text.Contains(TEXT("2.0 Вт/кг (2.0 кВт/т)"))
				&& !HasDiag(Light, EDiagId::LowPowerPerMass) && Light.bHealthy && DE && DE->Text.Contains(TEXT("Heavy craft")),
				TEXT("ExoSeatedHud: low power per mass (< 4 W/kg) warning, RU/EN, cleared at 8 W/kg"));
		}

		// 16) parking brake + auto-hold infos (never counted as warnings)
		{
			FInput I = HealthyInput(); I.Throttle = 0.0f; I.Steer = 0.0f; I.SpeedKmh = 0.0f; I.Brake = 0.0f; I.DriveRequestW = 60.0f; I.DriveSuppliedW = 60.0f;
			const FModel Hold = BuildModel(I);
			I.Brake = 1.0f;
			const FModel Parked = BuildModel(I);
			I.Brake = 0.0f; I.Throttle = 1.0f;
			const FModel Driving = BuildModel(I);
			Check(HasDiag(Hold, EDiagId::AutoHold) && !HasDiag(Hold, EDiagId::ParkingBrake) && Hold.bHealthy && Hold.WarningCount == 0
				&& HasDiag(Parked, EDiagId::ParkingBrake) && !HasDiag(Parked, EDiagId::AutoHold)
				&& !HasDiag(Driving, EDiagId::AutoHold) && Driving.Diagnostics.Num() == 0,
				TEXT("ExoSeatedHud: idle + auto-hold -> info line (still healthy); Space -> parking brake; throttle clears auto-hold"));
		}

		// 17) priority ordering of all actionable diagnostics
		{
			FInput I;
			I.StoredWh = 0.0f; I.CapacityWh = 500.0f; I.GenW = 0.0f; I.UseW = 0.0f; I.BatteryMaxDischargeW = 1000.0f;
			I.bHasVehicleParts = true; I.UnitCount = 2; I.ContactCount = 0; I.UpZ = 0.2f;
			I.DriveRequestW = 3000.0f; I.DriveSuppliedW = 0.0f;
			I.WheelCount = 2; I.FixedSteerWheelCount = 2; I.bSteerActuatorPresent = false; I.IncompleteDriveCount = 1;
			I.MassKg = 4000.0f; I.EstMaxPowerW = 6000.0f;
			const FModel M = BuildModel(I);
			const EDiagId Expect[] = { EDiagId::NoPower, EDiagId::NoContacts, EDiagId::Inverted, EDiagId::PowerDeficit, EDiagId::SteerDisabled, EDiagId::IncompleteDrives, EDiagId::LowPowerPerMass };
			bool bOrder = M.Diagnostics.Num() == 7;
			for (int32 i = 0; bOrder && i < 7; ++i)
			{
				bOrder &= (M.Diagnostics[i].Id == Expect[i]) && (M.Diagnostics[i].Priority == static_cast<int32>(Expect[i]));
			}
			Check(bOrder && !M.bHealthy && M.WarningCount == 7 && M.HealthText.IsEmpty(),
				TEXT("ExoSeatedHud: diagnostic priority order = no power > contacts > inverted > power deficit > steering > incomplete drives > low P/m"));
		}

		// 18) speed / direction badge / tilt text / compact indicator clamp
		{
			FInput I = HealthyInput(); I.SpeedKmh = 42.4f; I.Throttle = 3.0f; I.Brake = -2.0f;
			const FModel Fwd = BuildModel(I);
			I.SpeedKmh = -12.6f; I.bRussian = false;
			const FModel Rev = BuildModel(I);
			I.SpeedKmh = 0.2f;
			const FModel Stop = BuildModel(I);
			I.UpZ = 0.5f;
			const FModel Tilt = BuildModel(I);
			Check(Fwd.SpeedValueText == TEXT("42") && Fwd.DirBadgeText == TEXT("Вперёд") && Fwd.SpeedUnitText == TEXT("км/ч")
				&& FMath::IsNearlyEqual(Fwd.ThrottleClamped, 1.0f) && FMath::IsNearlyEqual(Fwd.BrakeClamped, 0.0f)
				&& Rev.SpeedValueText == TEXT("13") && Rev.DirBadgeText == TEXT("Reverse") && Rev.SpeedUnitText == TEXT("km/h")
				&& Stop.DirBadgeText == TEXT("Stopped") && Tilt.TiltText == TEXT("Tilt 60°"),
				TEXT("ExoSeatedHud: speed magnitude + forward/reverse/stopped badge RU/EN, input clamps, tilt degrees"));
		}

		// 19) units formatting helpers
		{
			const bool bOk = FormatPowerW(850.0f, true) == FString(TEXT("850 Вт"))
				&& FormatPowerW(1250.0f, true) == FString(TEXT("1.25 кВт"))
				&& FormatPowerW(1500000.0f, true) == FString(TEXT("1.50 МВт"))
				&& FormatPowerW(1250.0f, false) == FString(TEXT("1.25 kW"))
				&& FormatEnergyWh(500.0f, true) == FString(TEXT("500 Вт·ч"))
				&& FormatEnergyWh(1250.0f, false) == FString(TEXT("1.25 kWh"))
				&& FormatSignedPowerW(0.0f, true) == FString(TEXT("0 Вт"))
				&& FormatSignedPowerW(-300.0f, false) == FString(TEXT("-300 W"))
				&& FormatSignedPowerW(1250.0f, true) == FString(TEXT("+1.25 кВт"))
				&& FormatPowerPerMass(2.0f, true) == FString(TEXT("2.0 Вт/кг (2.0 кВт/т)"));
			Check(bOk, TEXT("ExoSeatedHud: formatting helpers (W/kW/MW, Wh/kWh, signed power, W/kg + kW/t, RU/EN)"));
		}

		// 20) NaN / inf guards
		{
			FInput I;
			const float NaN = std::numeric_limits<float>::quiet_NaN();
			const float Inf = std::numeric_limits<float>::infinity();
			I.StoredWh = NaN; I.CapacityWh = Inf; I.GenW = NaN; I.GenSolarW = Inf; I.UseW = NaN; I.DischargeW = Inf; I.ChargeW = NaN;
			I.BatteryMaxDischargeW = Inf; I.DriveRequestW = NaN; I.DriveSuppliedW = Inf; I.SpeedKmh = NaN; I.Throttle = NaN; I.Steer = Inf; I.Brake = NaN;
			I.UpZ = NaN; I.MassKg = Inf; I.EstMaxPowerW = NaN; I.bHasVehicleParts = true; I.UnitCount = 1; I.ContactCount = 1; I.WheelCount = 1;
			const FModel M = BuildModel(I);
			auto Safe = [](const FString& S)
			{
				return !S.Contains(TEXT("nan"), ESearchCase::IgnoreCase) && !S.Contains(TEXT("inf"), ESearchCase::IgnoreCase);
			};
			bool bSafe = Safe(M.ChargeText) && Safe(M.GenText) && Safe(M.GenBreakdownText) && Safe(M.NetText) && Safe(M.PowerText) && Safe(M.TiltText)
				&& M.ChargePct >= 0 && M.ChargePct <= 100 && FMath::IsFinite(M.NetW) && FMath::IsFinite(M.SupplyLimitW) && FMath::IsFinite(M.ThrottleClamped);
			for (const FDiagnostic& D : M.Diagnostics)
			{
				bSafe &= Safe(D.Text);
			}
			const FInput Empty;
			const FModel NoDrive = BuildModel(Empty);
			Check(bSafe && M.bShowDrive && M.TiltText == FString(TEXT("Крен 0°"))
				&& !NoDrive.bShowDrive && NoDrive.Diagnostics.Num() == 0 && !NoDrive.bHealthy
				&& NoDrive.HealthText == FString(TEXT("Ходовая не установлена")),
				TEXT("ExoSeatedHud: NaN / inf inputs sanitized (no NaN text), plain seat without drivetrain shows no drive diagnostics"));
		}
	}
}
