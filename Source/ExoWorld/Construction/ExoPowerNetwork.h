// ExoWorld Stage 5 — electrical power network simulation (pure logic on FExoStructure; server authoritative).
// Implemented by Agent POWER; Stage 5.8 (Agent POWER-GEN): realistic solar / wind models + hydro generator.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"
#include "Construction/ExoPowerGen.h"

namespace ExoPower
{
	struct FExoPowerEnv
	{
		/** Unit vector pointing TOWARDS the sun in world space (from the sun-lit surface towards the sun). */
		FVector SunDirWorld = FVector(0.3, 0.2, 0.9).GetSafeNormal();
		/** 0..1 global daylight factor (0 night, 1 clear daylight); smooth atmospheric ramp of the sky rig. */
		float Daylight01 = 1.0f;
		/** Stage 5.8: environment wind speed in m/s at the 10 m reference height (from UExoWindSubsystem; default 6 m/s). */
		float WindSpeedMps = 6.0f;
		/** Stage 5.8: cloud cover 0..1 (0 clear). Combined (max) with the Exo.Power.CloudCover cvar in TickStructure. */
		float CloudCover01 = 0.0f;
		/** Stage 5.8: reference height (cm) at which WindSpeedMps applies (power-law shear to the hub height above ground). */
		float WindRefHeightCm = ExoPowerGen::WindHubRefHeightCm;
		/**
		 * Stage 5.8 hydro/ground world samplers, filled by UExoConstructionSubsystem::SimTick (UExoWaterSubsystem +
		 * UExoChunkSubsystem). Empty = no water / no terrain (hydro generators produce 0 W in pure-logic tests unless
		 * the test installs its own lambda). Both are optional TFunctions so ExoPowerNetwork stays pure logic.
		 */
		TFunction<bool(float XCm, float YCm, float& OutSurfaceZcm, float& OutSpeedCmS)> WaterColumnAt;
		TFunction<bool(float XCm, float YCm, float& OutGroundZcm)> GroundZAt;
	};

	// ------------------------------------------------------------------------------------------------ solar (Stage 5.8)
	/**
	 * Solar panel output (see Construction/ExoPowerGen.h for the formula):
	 *   OutPowerW = PowerPeakW * Daylight * [(1-D) * max(0, N·L) * Attn(elev) * (1 - CloudAtten*Cloud)
	 *                                         + D * SkyView(N) * Attn(elev) * (1 + 0.25*Cloud)] * SolarScale
	 *   N = Structure.Rotation * LocalRot * Up (panel normal), L = SunDirWorld, D = SolarDiffuse (0.12),
	 *   Attn = 0.7^(AM^0.678)/0.7 (Kasten-Young air mass). Clear noon (N = L = Up): factor == 1.0 -> PowerPeakW.
	 * OutPowerW is gross; line loss (LineLoss) is applied once when delivering to the structure grid.
	 */
	EXOWORLD_API float SolarPanelOutputW(const FExoBlockDef& Def, const FVector& PanelNormalWorld, const FVector& SunDirWorld,
		float Daylight01, float CloudCover01, bool bEnabledAndComplete, float DiffuseFraction = 0.12f, float CloudAtten = 0.75f, float Scale = 1.0f);

	// ------------------------------------------------------------------------------------------------ wind (Stage 5.8)
	/**
	 * Wind turbine model (details in ExoPowerGen.h): hub speed v_hub = v_ref * (h_hub_above_ground / 10 m)^0.143,
	 * cubic power curve with cut-in 2.5 m/s, rated 10.5 m/s, cut-out 25 m/s (smooth edges),
	 * OutPowerW = PowerPeakW * Curve(v_hub) * (1 - LineLoss) * WindScale (already net of line loss).
	 * Legacy helper names kept for the self-test commandlet; they delegate to ExoPowerGen.
	 */
	constexpr float WindCutInMps = ExoPowerGen::WindCutInMps;
	constexpr float WindRatedMps = ExoPowerGen::WindRatedMps;
	constexpr float WindCutOutMps = ExoPowerGen::WindCutOutMps;
	/** Shear factor at a hub height above ground (cm): (h/1000cm)^0.143 clamped 0.55..1.50. */
	EXOWORLD_API float WindHeightFactor(float HubHeightAboveGroundCm);
	/** Power curve at the HUB wind speed (m/s): 0 outside (cut-in, cut-out), cubic ramp, 1.0 rated plateau. */
	EXOWORLD_API float WindCurve(float HubSpeedMps);
	/** Output in W; HubHeightAboveGroundCm is sheared from the reference wind speed WindSpeedAtRefMps (10 m wind). */
	EXOWORLD_API float WindTurbineOutputW(const FExoBlockDef& Def, float HubHeightAboveGroundCm, float WindSpeedAtRefMps, bool bEnabledAndComplete);

	// ------------------------------------------------------------------------------------------------ hydro (Stage 5.8)
	/**
	 * Samples the water columns on the two opposite faces of the block along its local flow axis (local +X; the
	 * local -X and +X faces are the intake/outlet, swapped by LocalRot / structure Rotation). 3 columns per face
	 * (across the width) at 60 cm outside the face (fallback rings at 160 / 260 cm when the first ring is dry or
	 * inside another structure). The higher wet side is the upstream side; both sides must be wet, the block bottom
	 * must be at least 0.5 m below the higher water surface; MaxFlowSpeedCmS = strongest current around the block.
	 * Returns an all-dry sample when Env.WaterColumnAt is not set.
	 */
	EXOWORLD_API ExoPowerGen::FHydroSample SampleHydro(const FExoStructure& S, const FExoBlockInstance& Inst, const FExoBlockDef& Def, const FExoPowerEnv& Env);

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
	 *  - producers (solar): OutPowerW = SolarPanelOutputW (cosine incidence + atmospheric attenuation + diffuse sky)
	 *  - producers (wind turbine): OutPowerW = WindTurbineOutputW (sheared hub wind, cubic curve, net of line loss)
	 *  - producers (hydro generator): OutPowerW = HydroTurbineOutputW (head |Z_up - Z_down| + run-of-river current,
	 *    net of line loss; sampled through Env.WaterColumnAt / Env.GroundZAt)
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
