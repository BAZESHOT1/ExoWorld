// ExoWorld Stage 5 — electrical power network simulation (pure logic on FExoStructure; server authoritative).
// Implemented by Agent POWER in Construction/ExoPowerNetwork.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoPower
{
	struct FExoPowerEnv
	{
		/** Unit vector pointing TOWARDS the sun in world space (from the sun-lit surface towards the sun). */
		FVector SunDirWorld = FVector(0.3, 0.2, 0.9).GetSafeNormal();
		/** 0..1 global daylight factor (0 night, 1 clear noon); multiplies solar output. */
		float Daylight01 = 1.0f;
		/** Stage 5.2: real wind speed in m/s at hub height (from UExoWindSubsystem; default 6 m/s). */
		float WindSpeedMps = 6.0f;
	};

	/**
	 * Stage 5.2 wind turbine output model (documented + tested):
	 *   HubWorldZ = world Z of the block min corner + LocalRot.RotateVector(RotorOffsetCm) (+ structure rotation/origin).
	 *   HeightFactor = clamp(1 + (HubWorldZcm - 200) / 2000 * 0.45, 0.55, 1.75)     (2 m -> 1.0, clamped max 1.75)
	 *   WindCurve    = clamp((V - 2.5) / (11.0 - 2.5), 0, 1)^1.5, 0 when V >= 28 m/s (cut-out) or V <= 2.5 (cut-in)
	 *   OutPowerW    = (enabled && complete) ? PowerPeakW * WindCurve * HeightFactor * (1 - LineLoss) : 0
	 * OutPowerW is already net of line loss, so it is delivered as-is into the component balance (never consumed).
	 */
	constexpr float WindCutInMps = 2.5f;
	constexpr float WindRatedMps = 11.0f;
	constexpr float WindCutOutMps = 28.0f;
	EXOWORLD_API float WindHeightFactor(float HubWorldZcm);
	EXOWORLD_API float WindCurve(float WindSpeedMps);
	EXOWORLD_API float WindTurbineOutputW(const FExoBlockDef& Def, float HubWorldZcm, float WindSpeedMps, bool bEnabledAndComplete);

	/** Transmission loss fraction (0.02 = 2 % lost in the structure grid). */
	constexpr float LineLoss = 0.02f;

	/**
	 * Recomputes per-block PowerComponent ids: connected components of COMPLETE conducting blocks
	 * (Progress >= 100 && Def.bConductive), face-adjacent through occupied cells. Incomplete blocks never conduct.
	 * Call on structure changes (add/remove/complete/split/merge).
	 */
	EXOWORLD_API void RebuildComponents(FExoStructure& S);

	/**
	 * Power balance for the whole structure (each connected component is balanced independently):
	 *  - producers (solar): OutPowerW = Enabled && complete ? PowerPeakW * max(0, dot(worldNormal, SunDir)) * Daylight : 0
	 *  - producers (wind turbine, Stage 5.2): OutPowerW = WindTurbineOutputW (wind speed + hub height, already net of line loss)
	 *  - consumers (bConsumesPower): demand = bRequestPower ? PowerUseW : 0 (only complete & enabled); bPowered set when served
	 *    (RequestedPowerW is informational only; the power sim always uses Def.PowerUseW: 40 refiner, 60 assembler, 120 advanced)
	 *  - batteries: Auto = charge from surplus / discharge to cover deficit; ChargeOnly = charge only;
	 *    DischargeOnly = discharge only; limits MaxChargeW / MaxDischargeW / PowerCapWh; ChargeWh updated by Dt.
	 *  - total generation, consumption, charge, discharge, stored, capacity, balance stored on the structure.
	 * Does not modify inventories. Cheap (O(blocks)); called at ~10 Hz by the subsystem.
	 */
	EXOWORLD_API void TickStructure(FExoStructure& S, const FExoPowerEnv& Env, float Dt);

	/** Self-test helper: fills Pass/Fail lines (used by the Stage 5 selftest block). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
