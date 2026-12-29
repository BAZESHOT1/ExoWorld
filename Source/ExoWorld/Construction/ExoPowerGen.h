// ExoWorld Stage 5.8 — power generation physics (Agent POWER-GEN): solar, wind, hydro.
// Pure deterministic functions (no world access); the power tick in ExoPowerNetwork.cpp supplies the environment.
#pragma once

#include "CoreMinimal.h"
#include "Construction/ExoConstructionTypes.h"

namespace ExoPowerGen
{
	// ================================================================================================ tunables (cvars)
	/**
	 * Runtime-tunable multipliers / coefficients. Read from cvars by GetTunables() (called once per power tick);
	 * the pure model functions take the struct explicitly so self-tests are independent of cvars.
	 *   Exo.Power.SolarScale     (default 1.0)  global solar output multiplier
	 *   Exo.Power.SolarDiffuse   (default 0.12) diffuse sky fraction of clear-noon irradiance (0..0.5)
	 *   Exo.Power.SolarCloudAtten(default 0.75) fraction of direct beam removed at 100 % cloud cover
	 *   Exo.Power.CloudCover     (default 0.0)  global cloud cover 0..1 (no cloud-cover source exists in the sky rig)
	 *   Exo.Power.WindScale      (default 1.0)  global wind turbine output multiplier
	 *   Exo.Power.WindShearAlpha (default 0.143) power-law wind shear exponent
	 *   Exo.Power.HydroScale     (default 1.0)  global hydro generator output multiplier
	 */
	struct FTunables
	{
		float SolarScale = 1.0f;
		float SolarDiffuse = 0.12f;
		float SolarCloudAtten = 0.75f;
		float CloudCover = 0.0f;
		float WindScale = 1.0f;
		float WindShearAlpha = 0.143f;
		float HydroScale = 1.0f;
	};
	EXOWORLD_API FTunables GetTunables();

	// ================================================================================================ solar
	/**
	 * Physical solar model (clear-sky, normalised to 1000 W/m² module-level peak at zenith):
	 *   sinElev  = clamp(SunDir.Z, 0, 1)                    (SunDir points TOWARDS the sun)
	 *   AM       = 1 / (sinElev + 0.50572 * (elevDeg + 6.07995)^-1.6364)   (Kasten-Young air mass; 1 at zenith)
	 *   T(AM)    = 0.7 ^ (AM ^ 0.678)                       (Meinel clear-sky direct transmittance)
	 *   Attn     = T(AM) / 0.7                              (1 at zenith, falls to ~0.25 at the horizon)
	 *   Direct   = (1 - Diffuse) * max(0, N·L) * Attn * (1 - CloudAtten * Cloud)
	 *   SkyView  = (1 + N.z) / 2                            (isotropic-sky view factor: 1 horizontal, 0.5 vertical)
	 *   Diffuse  = Diffuse * SkyView * Attn * (1 + 0.25 * Cloud)
	 *   Factor   = Daylight01 * (Direct + Diffuse)
	 * At noon (L = Up, N = Up, Daylight 1, no clouds): Direct = 1 - Diffuse, Diffuse = Diffuse -> Factor = 1.0, so
	 * the model keeps the def's PowerPeakW as the clear-noon peak. Behind the panel only the diffuse part remains;
	 * at night (Daylight = 0 / sun below horizon) output is exactly 0. Bridging (broad daylight ramp) is handled by
	 * the caller's Daylight01 (0 at/below horizon, smoothstep 0..10 deg), the low-sun attenuation by Attn + cos.
	 */
	EXOWORLD_API float SolarAirMass(float SinElevation);
	EXOWORLD_API float SolarAttenuation(float SinElevation);
	EXOWORLD_API float SolarSkyView(const FVector& PanelNormalWorld);
	EXOWORLD_API float SolarFactor(const FVector& PanelNormalWorld, const FVector& SunDirWorld, float Daylight01, float CloudCover01,
		float DiffuseFraction = 0.12f, float CloudAtten = 0.75f, float Scale = 1.0f);
	EXOWORLD_API float SolarPanelOutputW(const FExoBlockDef& Def, const FVector& PanelNormalWorld, const FVector& SunDirWorld,
		float Daylight01, float CloudCover01, bool bEnabledAndComplete, float DiffuseFraction = 0.12f, float CloudAtten = 0.75f, float Scale = 1.0f);

	// ================================================================================================ wind
	/**
	 * Wind turbine model (cubic power curve + power-law shear):
	 *   Hub wind       v_hub = v_ref * shear(h),  shear = clamp((h / 10 m)^0.143, 0.55, 1.50), h = hub height above terrain
	 *   Curve(v)       = cubic((v - CutIn) / (Rated - CutIn))^3 clamped 0..1
	 *                    * smoothstep(CutIn - 0.5 .. CutIn + 0.5)        (smooth cut-in, 0 at v <= CutIn)
	 *                    * (1 - smoothstep(CutOut - 3 .. CutOut))         (smooth cut-out, 0 at v >= CutOut)
	 *   OutPowerW      = PowerPeakW * Curve(v_hub) * (1 - LineLoss) * WindScale
	 * Constants: CutIn 2.5 m/s, Rated 10.5 m/s, CutOut 25 m/s. Monotonic in v on [CutIn, Rated] and in hub height.
	 */
	constexpr float WindCutInMps = 2.5f;
	constexpr float WindRatedMps = 10.5f;
	constexpr float WindCutOutMps = 25.0f;
	constexpr float WindShearAlpha = 0.143f;
	constexpr float WindHubRefHeightCm = 1000.0f;  // 10 m reference height of the environment wind speed
	constexpr float WindHubMinHeightCm = 50.0f;    // 0.5 m
	constexpr float WindHubMaxHeightCm = 20000.0f; // 200 m
	constexpr float WindLineLoss = 0.02f;

	EXOWORLD_API float WindShearFactor(float HubHeightAboveGroundCm, float Alpha = WindShearAlpha);
	EXOWORLD_API float WindHubSpeedMps(float RefSpeedMps, float HubHeightAboveGroundCm, float Alpha = WindShearAlpha);
	EXOWORLD_API float WindPowerCurve(float HubSpeedMps);
	EXOWORLD_API float WindTurbineOutputW(const FExoBlockDef& Def, float HubHeightAboveGroundCm, float RefWindSpeedMps,
		bool bEnabledAndComplete, float Scale = 1.0f, float Alpha = WindShearAlpha, float LineLoss = WindLineLoss);

	// ================================================================================================ hydro
	/**
	 * Hydro generator model (head-driven reaction turbine with a small runner nozzle + run-of-river kinetic term):
	 *   Requirements   both faces wet (water on upstream and downstream side), block intake submerged:
	 *                  max(upstream, downstream) surface Z >= block bottom + 0.5 m (min substep) and the lower side wet.
	 *   Head H [m]     H = |Z_up - Z_down| / 100  (higher side is the upstream side, so a reversed block still works)
	 *   Head power     P_head = PowerPeakW * (H / RatedHead)^1.5       (orifice law: P = eta*rho*g*Cd*A*sqrt(2g)*H^1.5)
	 *                  RatedHead = 4.0 m -> H=1 m gives 12.5 % (375 W of 3000 W), H=2 m 35.4 %, H=4 m 100 %.
	 *   Kinetic term   P_kin  = 0.25 * 0.5 * rho * A_kin * v^3,  A_kin = 0.3 * WidthM * min(1 m, depth), v = flow speed (m/s)
	 *                  (small contribution for fast run-of-river currents when the head is ~0; zero in still water)
	 *   Output         OutPowerW = min(PowerPeakW, P_head + P_kin) * HydroScale      (never above PowerPeakW * HydroScale)
	 * Dry side / no water -> 0; H = 0 with v = 0 -> 0; strictly increasing in H up to RatedHead and in v up to rating.
	 */
	constexpr float HydroRatedHeadM = 4.0f;
	constexpr float HydroMinSubmergenceM = 0.5f;
	constexpr float HydroKineticCaptureFrac = 0.3f;
	constexpr float HydroKineticEta = 0.25f;
	constexpr float HydroWaterDensityKgM3 = 1000.0f;
	constexpr float HydroGravityMps2 = 9.81f;
	constexpr float HydroEfficiency = 0.85f;
	constexpr float HydroDischargeCoeff = 0.60f;

	struct FHydroSample
	{
		bool bUpstreamWet = false;
		bool bDownstreamWet = false;
		float UpstreamSurfaceZcm = 0.0f;   // any wet side A (median over samples)
		float DownstreamSurfaceZcm = 0.0f; // the opposite side B
		float MaxFlowSpeedCmS = 0.0f;      // strongest measured current around the block (both sides)
		float BlockBottomZcm = 0.0f;       // world Z of the block bottom
		float BlockWidthM = 3.0f;          // block size across the flow (local Y)
	};

	EXOWORLD_API float HydroHeadM(const FHydroSample& Sample);
	EXOWORLD_API float HydroKineticAreaM2(const FHydroSample& Sample, float MaxDepthBelowSurfaceM);
	/** Effective runner nozzle area A for a def (m^2) implied by PowerPeakW at HydroRatedHeadM (documentation / debug). */
	EXOWORLD_API float HydroNozzleAreaM2(float RatedW);
	EXOWORLD_API float HydroHeadPowerW(float RatedW, float HeadM);
	EXOWORLD_API float HydroTurbineOutputW(const FExoBlockDef& Def, const FHydroSample& Sample, float Scale = 1.0f);

	/** (H / RatedHead)^1.5 head factor used by HydroHeadPowerW (unclamped). */
	EXOWORLD_API float HydroHeadFactor(float HeadM);

	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}
