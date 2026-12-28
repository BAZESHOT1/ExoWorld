// ExoWorld Stage 5 — refiner / assembler machine simulation (pure logic on FExoStructure; server authoritative).
// Implemented by Agent INDUSTRY in Construction/ExoIndustry.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoIndustrySim
{
	/**
	 * Advances refiner & assembler blocks of a structure by Dt (~10 Hz on the server):
	 *  - Refiner: consumes one refinable ore item from InputItems per recipe cycle (recipe from ExoIndustry::FindRefinerRecipe),
	 *    needs bPowered from the previous power tick, spends recipe.TimeSeconds (ProgressSeconds / ProgressTotal), adds result
	 *    to OutputItems (blocks when output full). Sets bRequestPower when it has work and power is needed.
	 *  - Assembler: processes Queue front-to-back (Queue[0] highest priority): consumes ingredients (from InputItems) at cycle
	 *    start, ProgressSeconds -> TimeSeconds, product to OutputItems (waits if output full). Queue items with Count 0 removed.
	 *    If input has no required ingredients -> MachineState NoInput / Blocked and bRequestPower=false (idle).
	 *  - Container/other blocks unaffected.
	 * Runs AFTER ExoPower::TickStructure and BEFORE ExoItemNetwork::TickStructure in the subsystem tick.
	 */
	EXOWORLD_API void TickStructure(FExoStructure& S, float Dt);

	/** Self-test helper: fills Pass/Fail lines. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
