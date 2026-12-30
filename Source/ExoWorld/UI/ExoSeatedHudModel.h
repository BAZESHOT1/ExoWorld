// ExoWorld Stage 6.0 (Agent SEAT-HUD) — pure pilot-seat cockpit HUD model (no UObject / Slate / world deps).
//
// BuildModel(const FExoSeatedHudInput&) turns a snapshot of the seated player's structure (power + vehicle telemetry,
// server-replicated values) into formatted HUD state:
//   * energy section: battery charge (stored / capacity, %, colour bucket), generation (total + solar / wind / hydro
//     breakdown), consumption, net balance (+/- W), charge / discharge state, supply limit (gen + battery discharge);
//   * drive section: speed + direction, throttle / steer / brake, drive power supplied vs requested, unit contacts,
//     tilt (upZ), auto-hold;
//   * prioritized diagnostics ("почему крафт плохо едет"): no power, no ground contact, inverted, power deficit,
//     steering disabled (fixed wheels without a steering hinge actuator), no drive units, unfinished drive units,
//     steep tilt, low power per mass, parking brake, auto-hold — plus a healthy status when nothing is wrong.
//
// Runtime caller: SExoHud::PaintSeatedHint (UI/SExoHud.cpp). Self-tests: ExoSeatedHud::SelfTests(OutPass, OutFail),
// wired into Tests/ExoSelfTestCommandlet.cpp next to ExoSeat::SelfTests.
#pragma once

#include "CoreMinimal.h"

namespace ExoSeatedHud
{
	// ==================================================================================== tuning constants
	/** Charge fraction above which the battery bar is "high" (accent orange / green). */
	inline constexpr float HighChargeFraction = 0.50f;
	/** Charge fraction at / above which the battery bar is "mid" (amber); below is "low" (red). */
	inline constexpr float LowChargeFraction = 0.20f;

	/** Drive power supplied / requested below this ratio counts as a power deficit diagnostic. */
	inline constexpr float DeficitSupplyRatio = 0.95f;
	/** Ignore tiny drive requests (idle-only) when looking for a power deficit. */
	inline constexpr float DeficitRequestMinW = 5.0f;

	/** upZ (world up . structure up) below this: craft is considered upside down. */
	inline constexpr float InvertedUpZ = 0.50f;
	/** upZ below this (but above InvertedUpZ): strong roll / tilt warning (~32 deg). */
	inline constexpr float SteepTiltUpZ = 0.85f;

	/** Estimated max drive power per mass below this (W/kg == kW/t) is reported as a heavy / underpowered craft. */
	inline constexpr float LowPowerPerMassWPerKg = 4.0f;

	/** Auto-hold is reported only when the driver is idle: |throttle| below this and |speed| below the threshold. */
	inline constexpr float AutoHoldIdleInput = 0.05f;
	inline constexpr float AutoHoldIdleSpeedKmh = 1.0f;
	/** Hand brake (Space) above this is reported as the parking brake. */
	inline constexpr float ParkingBrakeThreshold = 0.50f;
	/** Speed below this is displayed as "stopped". */
	inline constexpr float StoppedSpeedKmh = 0.5f;
	/** A battery with more than this much energy can supply discharge power. */
	inline constexpr float BatteryNonEmptyWh = 0.5f;

	// ==================================================================================== enums
	enum class EChargeBucket : uint8
	{
		Low = 0,   // < 20 % (red)
		Mid = 1,   // 20..50 % (amber)
		High = 2,  // > 50 % (accent orange / green)
	};

	enum class EDiagSeverity : uint8
	{
		Info = 0,
		Warn = 1,
		Critical = 2,
	};

	/** Diagnostic ids; the numeric value IS the priority (lower = shown first). */
	enum class EDiagId : uint8
	{
		NoPower = 0,
		NoContacts = 1,
		Inverted = 2,
		PowerDeficit = 3,
		SteerDisabled = 4,
		NoUnits = 5,
		IncompleteDrives = 6,
		SteepTilt = 7,
		LowPowerPerMass = 8,
		ParkingBrake = 9,
		AutoHold = 10,
	};

	// ==================================================================================== input / output
	/** Snapshot of the seated player's structure. All values are sanitized (NaN / inf -> 0 / safe defaults). */
	struct FInput
	{
		// ---- energy (FExoStructure power snapshot)
		float StoredWh = 0.0f;
		float CapacityWh = 0.0f;
		float GenW = 0.0f;             // gross generation total (solar + wind + hydro)
		float GenSolarW = 0.0f;
		float GenWindW = 0.0f;
		float GenHydroW = 0.0f;
		float UseW = 0.0f;             // actual consumption total
		float DischargeW = 0.0f;       // battery discharge now (+)
		float ChargeW = 0.0f;          // battery charging now (+)
		float BatteryMaxDischargeW = 0.0f; // sum of MaxDischargeW of complete batteries

		// ---- drive
		float DriveRequestW = 0.0f;    // sum RequestedPowerW of complete wheel / track blocks
		float DriveSuppliedW = 0.0f;   // sum InPowerW of complete wheel / track blocks
		float SpeedKmh = 0.0f;         // signed forward speed (+ = forward)
		float Throttle = 0.0f;         // -1..1
		float Steer = 0.0f;            // -1..1 (+ = left)
		float Brake = 0.0f;            // 0..1
		int32 UnitCount = 0;           // complete wheel / track blocks
		int32 ContactCount = 0;        // complete units with ground contact right now
		int32 WheelCount = 0;          // complete wheel blocks (fixed-steer check)
		int32 FixedSteerWheelCount = 0; // wheels with SteerMode == fixed (2) or MaxSteerDeg <= 0
		int32 IncompleteDriveCount = 0; // wheel / track blocks with Progress < 100
		bool bSteerActuatorPresent = false; // complete hinge with SteerActuator == 1
		bool bAutoHoldSetting = false; // at least one drive unit has AutoHold enabled (and DriveMode != off)
		float UpZ = 1.0f;              // world up dot structure up (-1..1)
		float MassKg = 0.0f;           // structure total mass
		float EstMaxPowerW = 0.0f;     // S.Vehicle.EstMaxPowerW (estimated max drive draw)
		bool bHasVehicleParts = false; // structure has at least one complete wheel / track

		// ---- presentation
		bool bRussian = true;
	};

	struct FDiagnostic
	{
		EDiagId Id = EDiagId::NoPower;
		EDiagSeverity Severity = EDiagSeverity::Info;
		int32 Priority = 0; // == static_cast<int32>(Id); lower shown first
		FString Text;
	};

	struct FModel
	{
		// ---- energy section
		float Charge01 = 0.0f;         // clamped 0..1
		int32 ChargePct = 0;           // rounded 0..100
		EChargeBucket ChargeBucket = EChargeBucket::Low;
		float GenW = 0.0f;             // sanitized generation now (W)
		float UseW = 0.0f;             // sanitized consumption now (W)
		int32 UnitCount = 0;           // sanitized complete drive units
		int32 ContactCount = 0;        // sanitized ground-contact units (<= UnitCount)
		float NetW = 0.0f;             // GenW + DischargeW - UseW - ChargeW (same formula as FExoStructure::BalanceW)
		float SupplyLimitW = 0.0f;     // GenW + usable battery discharge limit
		FString Title;                 // "КРЕСЛО ПИЛОТА" / "PILOT SEAT"
		FString ChargeCaption;         // "ЗАРЯД" / "CHARGE"
		FString ChargeText;            // "1.20 / 2.00 кВт·ч"
		FString ChargePctText;         // "62 %"
		FString GenText;               // "Выработка 1.20 кВт"
		FString GenBreakdownText;      // "Солнце 800 Вт · Ветер 300 Вт · Гидро 100 Вт"
		FString UseText;               // "Расход 900 Вт"
		FString NetText;               // "Баланс +300 Вт" / "Баланс -300 Вт"
		FString SupplyText;            // "Предел отдачи 2.50 кВт"
		FString StateText;             // "Заряд" / "Разряд" / "Избыток" / "Дефицит" / "Норма"

		// ---- drive section
		bool bShowDrive = false;       // structure is (or is being built as) a vehicle
		bool bShowSpeed = false;       // bShowDrive (speed / inputs shown in the cockpit header)
		FString DriveCaption;          // "ХОДОВАЯ" / "DRIVETRAIN"
		FString SpeedValueText;        // "42"
		FString SpeedUnitText;         // "км/ч"
		FString DirBadgeText;          // "Вперёд" / "Назад" / "Стоит"
		float ThrottleClamped = 0.0f;  // -1..1
		float SteerClamped = 0.0f;     // -1..1
		float BrakeClamped = 0.0f;     // 0..1
		FString PowerText;             // "Привод 1.20 / 3.00 кВт (40 %)"
		int32 DriveRatioPct = 0;       // supplied / requested * 100 (0 when no request)
		FString ContactText;           // "Опоры 3/4"
		FString TiltText;              // "Крен 12°"
		FString StatusPillText;        // "Активен" / "Не активен"

		// ---- diagnostics (sorted by Priority ascending = most important first)
		TArray<FDiagnostic> Diagnostics;
		bool bHealthy = false;         // drive section active and no Warn / Critical diagnostics
		FString HealthText;            // "Ходовая в норме — готов к движению" / "Ходовая не установлена"
		int32 WarningCount = 0;        // Warn + Critical count
		FString FooterHintText;        // "F/Esc — покинуть кресло · K — панель · W/S — газ · A/D — руль · Пробел — тормоз"
	};

	// ==================================================================================== formatting helpers
	/** "850 Вт" / "1.25 кВт" / "1.50 МВт" (RU) or W / kW / MW (EN). Always non-negative input expected. */
	FString FormatPowerW(float Watts, bool bRu);
	/** Signed power: "+300 Вт" / "-1.25 кВт" / "0 Вт". */
	FString FormatSignedPowerW(float Watts, bool bRu);
	/** "500 Вт·ч" / "1.25 кВт·ч" (RU) or Wh / kWh (EN). */
	FString FormatEnergyWh(float Wh, bool bRu);
	/** Truncates far-from-zero values for compact display: "%.1f Вт/кг (%.1f кВт/т)". */
	FString FormatPowerPerMass(float WPerKg, bool bRu);

	// ==================================================================================== model
	/** Builds the complete cockpit HUD model from a raw snapshot (pure, deterministic, NaN-safe). */
	FModel BuildModel(const FInput& In);

	/** Pure authoring/regression self-tests (>= 14 checks). Appends labels to OutPass / OutFail. */
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
