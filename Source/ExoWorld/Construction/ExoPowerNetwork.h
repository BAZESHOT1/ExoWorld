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
	};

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
	 *  - consumers (bConsumesPower): demand = bRequestPower ? PowerUseW : 0 (only complete & enabled); bPowered set when served
	 *  - batteries: Auto = charge from surplus / discharge to cover deficit; ChargeOnly = charge only;
	 *    DischargeOnly = discharge only; limits MaxChargeW / MaxDischargeW / PowerCapWh; ChargeWh updated by Dt.
	 *  - total generation, consumption, charge, discharge, stored, capacity, balance stored on the structure.
	 * Does not modify inventories. Cheap (O(blocks)); called at ~10 Hz by the subsystem.
	 */
	EXOWORLD_API void TickStructure(FExoStructure& S, const FExoPowerEnv& Env, float Dt);

	/** Self-test helper: fills Pass/Fail lines (used by the Stage 5 selftest block). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
