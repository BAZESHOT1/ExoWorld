// ExoWorld Stage 5.8 — power generation physics (Agent POWER-GEN): solar, wind, hydro. Pure deterministic math.
#include "Construction/ExoPowerGen.h"
#include "HAL/IConsoleManager.h"

namespace ExoPowerGen
{
	namespace
	{
		TAutoConsoleVariable<float> CVarSolarScale(TEXT("Exo.Power.SolarScale"), 1.0f,
			TEXT("Stage 5.8: global multiplier on solar panel output (default 1.0)."), ECVF_Cheat);
		TAutoConsoleVariable<float> CVarSolarDiffuse(TEXT("Exo.Power.SolarDiffuse"), 0.12f,
			TEXT("Stage 5.8: diffuse sky fraction of clear-noon solar irradiance, 0..0.5 (default 0.12)."), ECVF_Cheat);
		TAutoConsoleVariable<float> CVarSolarCloudAtten(TEXT("Exo.Power.SolarCloudAtten"), 0.75f,
			TEXT("Stage 5.8: fraction of the direct solar beam removed at 100% cloud cover, 0..1 (default 0.75)."), ECVF_Cheat);
		TAutoConsoleVariable<float> CVarCloudCover(TEXT("Exo.Power.CloudCover"), 0.0f,
			TEXT("Stage 5.8: global cloud cover 0..1 used by the solar model (0 = clear sky; no sky-rig cloud source yet)."), ECVF_Cheat);
		TAutoConsoleVariable<float> CVarWindScale(TEXT("Exo.Power.WindScale"), 1.0f,
			TEXT("Stage 5.8: global multiplier on wind turbine output (default 1.0)."), ECVF_Cheat);
		TAutoConsoleVariable<float> CVarWindShearAlpha(TEXT("Exo.Power.WindShearAlpha"), 0.143f,
			TEXT("Stage 5.8: power-law wind shear exponent alpha, v(h) = v_ref * (h/10 m)^alpha (default 0.143)."), ECVF_Cheat);
		TAutoConsoleVariable<float> CVarHydroScale(TEXT("Exo.Power.HydroScale"), 1.0f,
			TEXT("Stage 5.8: global multiplier on hydro generator output (default 1.0)."), ECVF_Cheat);

		FORCEINLINE float ClampFinite(float V, float Lo, float Hi, float Fallback)
		{
			return FMath::Clamp(FMath::IsFinite(V) ? V : Fallback, Lo, Hi);
		}

		FORCEINLINE FVector SafeNormal(const FVector& V, const FVector& Fallback)
		{
			const FVector N = V.GetSafeNormal();
			return N.IsNearlyZero() ? Fallback : N;
		}
	}

	FTunables GetTunables()
	{
		FTunables T;
		T.SolarScale = FMath::Max(0.0f, CVarSolarScale.GetValueOnAnyThread());
		T.SolarDiffuse = FMath::Clamp(CVarSolarDiffuse.GetValueOnAnyThread(), 0.0f, 0.5f);
		T.SolarCloudAtten = FMath::Clamp(CVarSolarCloudAtten.GetValueOnAnyThread(), 0.0f, 1.0f);
		T.CloudCover = FMath::Clamp(CVarCloudCover.GetValueOnAnyThread(), 0.0f, 1.0f);
		T.WindScale = FMath::Max(0.0f, CVarWindScale.GetValueOnAnyThread());
		T.WindShearAlpha = FMath::Clamp(CVarWindShearAlpha.GetValueOnAnyThread(), 0.0f, 0.6f);
		T.HydroScale = FMath::Max(0.0f, CVarHydroScale.GetValueOnAnyThread());
		return T;
	}

	// ================================================================================================ solar
	float SolarAirMass(float SinElevation)
	{
		const float SinE = FMath::Clamp(FMath::IsFinite(SinElevation) ? SinElevation : 0.0f, 0.0f, 1.0f);
		const float ElevDeg = FMath::RadiansToDegrees(FMath::Asin(SinE));
		const float Denom = SinE + 0.50572f * FMath::Pow(ElevDeg + 6.07995f, -1.6364f);
		if (!(Denom > 1.0e-4f))
		{
			return 38.0f;
		}
		return FMath::Clamp(1.0f / Denom, 1.0f, 38.0f);
	}

	float SolarAttenuation(float SinElevation)
	{
		const float AM = SolarAirMass(SinElevation);
		const float Transmittance = FMath::Pow(0.7f, FMath::Pow(AM, 0.678f));
		return FMath::Clamp(Transmittance / 0.7f, 0.0f, 1.0f);
	}

	float SolarSkyView(const FVector& PanelNormalWorld)
	{
		const FVector N = SafeNormal(PanelNormalWorld, FVector::UpVector);
		return 0.5f * (1.0f + static_cast<float>(FMath::Clamp(N.Z, -1.0, 1.0)));
	}

	float SolarFactor(const FVector& PanelNormalWorld, const FVector& SunDirWorld, float Daylight01, float CloudCover01,
		float DiffuseFraction, float CloudAtten, float Scale)
	{
		const float Daylight = ClampFinite(Daylight01, 0.0f, 1.0f, 0.0f);
		if (Daylight <= 0.0f)
		{
			return 0.0f;
		}
		const float Diffuse = FMath::Clamp(FMath::IsFinite(DiffuseFraction) ? DiffuseFraction : 0.12f, 0.0f, 0.5f);
		const float CAtten = FMath::Clamp(FMath::IsFinite(CloudAtten) ? CloudAtten : 0.75f, 0.0f, 1.0f);
		const float Cloud = ClampFinite(CloudCover01, 0.0f, 1.0f, 0.0f);
		const float S = FMath::Max(0.0f, FMath::IsFinite(Scale) ? Scale : 1.0f);

		const FVector N = SafeNormal(PanelNormalWorld, FVector::UpVector);
		const FVector L = SafeNormal(SunDirWorld, FVector::UpVector);
		if (L.Z <= 0.0)
		{
			return 0.0f; // sun at/below the horizon: no irradiance (night regardless of the Daylight scalar)
		}
		const float SinElev = static_cast<float>(FMath::Clamp(L.Z, 0.0, 1.0));
		const float Attn = SolarAttenuation(SinElev);
		const double Dot = FVector::DotProduct(N, L);
		const float CosInc = static_cast<float>(FMath::Max(0.0, Dot));

		const float Direct = (1.0f - Diffuse) * CosInc * Attn * (1.0f - CAtten * Cloud);
		const float DiffuseTerm = Diffuse * SolarSkyView(N) * Attn * (1.0f + 0.25f * Cloud);
		const float Factor = Daylight * (Direct + DiffuseTerm) * S;
		return FMath::IsFinite(Factor) ? FMath::Max(0.0f, Factor) : 0.0f;
	}

	float SolarPanelOutputW(const FExoBlockDef& Def, const FVector& PanelNormalWorld, const FVector& SunDirWorld,
		float Daylight01, float CloudCover01, bool bEnabledAndComplete, float DiffuseFraction, float CloudAtten, float Scale)
	{
		if (!bEnabledAndComplete)
		{
			return 0.0f;
		}
		const float PeakW = FMath::Max(0.0f, Def.PowerPeakW);
		const float Out = PeakW * SolarFactor(PanelNormalWorld, SunDirWorld, Daylight01, CloudCover01, DiffuseFraction, CloudAtten, Scale);
		return FMath::IsFinite(Out) ? FMath::Max(0.0f, Out) : 0.0f;
	}

	// ================================================================================================ wind
	float WindShearFactor(float HubHeightAboveGroundCm, float Alpha)
	{
		// Raw power law, then clamp the FACTOR to [0.55, 1.50] so underground / absurd heights saturate cleanly.
		const float H = FMath::Clamp(FMath::IsFinite(HubHeightAboveGroundCm) ? HubHeightAboveGroundCm : WindHubRefHeightCm, 1.0f, 200000.0f);
		const float A = FMath::Clamp(FMath::IsFinite(Alpha) ? Alpha : WindShearAlpha, 0.0f, 0.6f);
		const float Factor = FMath::Pow(H / WindHubRefHeightCm, A);
		return FMath::Clamp(Factor, 0.55f, 1.50f);
	}

	float WindHubSpeedMps(float RefSpeedMps, float HubHeightAboveGroundCm, float Alpha)
	{
		const float Ref = FMath::IsFinite(RefSpeedMps) ? FMath::Max(0.0f, RefSpeedMps) : 0.0f;
		return Ref * WindShearFactor(HubHeightAboveGroundCm, Alpha);
	}

	float WindPowerCurve(float HubSpeedMps)
	{
		if (!FMath::IsFinite(HubSpeedMps) || HubSpeedMps <= WindCutInMps || HubSpeedMps >= WindCutOutMps)
		{
			return 0.0f;
		}
		const float Cubic = FMath::Pow(FMath::Clamp((HubSpeedMps - WindCutInMps) / (WindRatedMps - WindCutInMps), 0.0f, 1.0f), 3.0f);
		const float SmoothIn = FMath::SmoothStep(WindCutInMps - 0.5f, WindCutInMps + 0.5f, HubSpeedMps);
		const float SmoothOut = 1.0f - FMath::SmoothStep(WindCutOutMps - 3.0f, WindCutOutMps, HubSpeedMps);
		return FMath::Clamp(Cubic * SmoothIn * SmoothOut, 0.0f, 1.0f);
	}

	float WindTurbineOutputW(const FExoBlockDef& Def, float HubHeightAboveGroundCm, float RefWindSpeedMps, bool bEnabledAndComplete,
		float Scale, float Alpha, float LineLoss)
	{
		if (!bEnabledAndComplete)
		{
			return 0.0f;
		}
		const float PeakW = FMath::Max(0.0f, Def.PowerPeakW);
		const float VHub = WindHubSpeedMps(RefWindSpeedMps, HubHeightAboveGroundCm, Alpha);
		const float Loss = FMath::Clamp(FMath::IsFinite(LineLoss) ? LineLoss : WindLineLoss, 0.0f, 1.0f);
		const float S = FMath::Max(0.0f, FMath::IsFinite(Scale) ? Scale : 1.0f);
		const float Out = PeakW * WindPowerCurve(VHub) * (1.0f - Loss) * S;
		return FMath::IsFinite(Out) ? FMath::Max(0.0f, Out) : 0.0f;
	}

	// ================================================================================================ hydro
	float HydroHeadFactor(float HeadM)
	{
		if (!FMath::IsFinite(HeadM) || HeadM <= 0.0f)
		{
			return 0.0f;
		}
		return FMath::Pow(HeadM / HydroRatedHeadM, 1.5f);
	}

	float HydroHeadM(const FHydroSample& Sample)
	{
		if (!Sample.bUpstreamWet || !Sample.bDownstreamWet)
		{
			return 0.0f;
		}
		const float ZMax = FMath::Max(Sample.UpstreamSurfaceZcm, Sample.DownstreamSurfaceZcm);
		if (!(ZMax - Sample.BlockBottomZcm >= HydroMinSubmergenceM * 100.0f))
		{
			return 0.0f;
		}
		return FMath::Abs(Sample.UpstreamSurfaceZcm - Sample.DownstreamSurfaceZcm) * 0.01f;
	}

	float HydroKineticAreaM2(const FHydroSample& Sample, float MaxDepthBelowSurfaceM)
	{
		if (!Sample.bUpstreamWet && !Sample.bDownstreamWet)
		{
			return 0.0f;
		}
		const float ZMax = FMath::Max(Sample.UpstreamSurfaceZcm, Sample.DownstreamSurfaceZcm);
		const float SubmergedM = FMath::Max(0.0f, (ZMax - Sample.BlockBottomZcm) * 0.01f);
		const float DepthM = FMath::Min(FMath::Max(0.0f, MaxDepthBelowSurfaceM), SubmergedM);
		const float WidthM = FMath::Max(0.0f, Sample.BlockWidthM);
		return HydroKineticCaptureFrac * WidthM * FMath::Min(1.0f, DepthM);
	}

	float HydroNozzleAreaM2(float RatedW)
	{
		const float P = FMath::Max(0.0f, RatedW);
		// P = eta * rho * g * Cd * A * sqrt(2g) * H_rated^1.5  ->  A = P / (eta * rho * g * Cd * sqrt(2g) * H_rated^1.5)
		const float Denom = HydroEfficiency * HydroWaterDensityKgM3 * HydroGravityMps2 * HydroDischargeCoeff
			* FMath::Sqrt(2.0f * HydroGravityMps2) * FMath::Pow(HydroRatedHeadM, 1.5f);
		return Denom > 0.0f ? P / Denom : 0.0f;
	}

	float HydroHeadPowerW(float RatedW, float HeadM)
	{
		const float P = FMath::Max(0.0f, RatedW);
		const float F = HydroHeadFactor(HeadM);
		return FMath::Min(P, P * F);
	}

	float HydroTurbineOutputW(const FExoBlockDef& Def, const FHydroSample& Sample, float Scale)
	{
		const float RatedW = FMath::Max(0.0f, Def.PowerPeakW);
		if (RatedW <= 0.0f)
		{
			return 0.0f;
		}
		const float S = FMath::Max(0.0f, FMath::IsFinite(Scale) ? Scale : 1.0f);

		// Both faces must carry water and the intake must be submerged by at least HydroMinSubmergenceM.
		if (!Sample.bUpstreamWet || !Sample.bDownstreamWet)
		{
			return 0.0f;
		}
		const float ZMax = FMath::Max(Sample.UpstreamSurfaceZcm, Sample.DownstreamSurfaceZcm);
		if (!(ZMax - Sample.BlockBottomZcm >= HydroMinSubmergenceM * 100.0f))
		{
			return 0.0f;
		}

		const float HeadM = FMath::Abs(Sample.UpstreamSurfaceZcm - Sample.DownstreamSurfaceZcm) * 0.01f;
		const float PHead = RatedW * HydroHeadFactor(HeadM);

		const float SpeedMps = FMath::Max(0.0f, FMath::IsFinite(Sample.MaxFlowSpeedCmS) ? Sample.MaxFlowSpeedCmS * 0.01f : 0.0f);
		const float Area = HydroKineticAreaM2(Sample, 1.0f);
		const float PKin = HydroKineticEta * 0.5f * HydroWaterDensityKgM3 * Area * SpeedMps * SpeedMps * SpeedMps;

		const float Out = FMath::Min(RatedW, PHead + PKin) * S;
		return FMath::IsFinite(Out) ? FMath::Max(0.0f, Out) : 0.0f;
	}

	// ================================================================================================ SelfTests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bOk, const FString& Name)
		{
			const FString Line = FString(TEXT("PowerGen: ")) + Name;
			if (bOk) { OutPass.Add(Line); } else { OutFail.Add(Line); }
		};
		auto Near = [](float A, float B, float Tol) { return FMath::IsNearlyEqual(A, B, Tol); };

		// ------------------------------------------------------------------ solar
		{
			const FVector Up(0, 0, 1);
			Check(Near(SolarAirMass(1.0f), 1.0f, 0.01f) && SolarAirMass(0.2f) > 4.0f && SolarAttenuation(1.0f) == 1.0f
				&& SolarAttenuation(0.2f) < 0.55f && SolarAttenuation(0.2f) > 0.45f,
				TEXT("solar: air mass 1 at zenith, ~4.9 at 11.5 deg elevation; clear-sky attenuation normalised to 1 at zenith and falling to ~0.50 at 11.5 deg elevation"));

			const float FNoon = SolarFactor(Up, Up, 1.0f, 0.0f);
			Check(Near(FNoon, 1.0f, 0.001f) && Near(SolarFactor(Up, Up, 0.5f, 0.0f), 0.5f, 0.001f) && SolarFactor(Up, Up, 0.0f, 0.0f) == 0.0f
				&& SolarFactor(Up, FVector(0, 0, -1), 1.0f, 0.0f) == 0.0f,
				TEXT("solar: clear noon (N = L = Up, Daylight 1) factor == 1.0; scales linearly with Daylight; 0 at night / sun behind panel"));

			const float D = 0.12f;
			const FVector L45 = FVector(1, 0, 1).GetSafeNormal();
			const float Attn45 = SolarAttenuation(static_cast<float>(L45.Z)); // air mass 1.41 -> 0.910
			// Horizontal panel: direct 0.88*cos45, diffuse 0.12 * sky view 1.0 (full sky dome), both attenuated by 0.910.
			const float Want45 = ((1.0f - D) * FMath::Cos(FMath::DegreesToRadians(45.0f)) + D * 1.0f) * Attn45;
			const float F45 = SolarFactor(Up, L45, 1.0f, 0.0f);
			Check(Near(F45, Want45, 0.002f) && F45 > 0.672f && F45 < 0.679f && SolarSkyView(Up) == 1.0f && Near(SolarSkyView(FVector(1, 0, 0)), 0.5f, 1e-4f),
				TEXT("solar: sun 45 deg from vertical (air mass 1.41, attenuation 0.910) on a horizontal panel -> (0.88*cos45 + 0.12)*0.910 == 0.6755 (338 W of 500 W); sky view factor 1 horizontal / 0.5 vertical"));

			// Same 45 deg sun on a panel tilted 45 deg towards it (normal == sun direction): full cosine, attenuation 0.910.
			const float FTrack45 = SolarFactor(L45, L45, 1.0f, 0.0f);
			Check(Near(FTrack45, (1.0f - D + D * 0.5f * (1.0f + static_cast<float>(L45.Z))) * Attn45, 0.001f) && FTrack45 > 0.89f && FTrack45 < 0.90f && FTrack45 > F45 * 1.3f,
				TEXT("solar tilt: panel tilted to face the 45 deg sun (N == L) -> ~0.894 (447 W), 1.36x the horizontal panel (330 W) from the same sunlight"));

			// Tilted panel facing a low sun catches it better than a horizontal panel (orientation matters).
			const FVector LowSun = FVector(1, 0, 0.3).GetSafeNormal();
			const FVector Tilted = FVector(1, 0, 0.3).GetSafeNormal();
			const float FHorizLow = SolarFactor(Up, LowSun, 1.0f, 0.0f);
			const float FTiltLow = SolarFactor(Tilted, LowSun, 1.0f, 0.0f);
			Check(FTiltLow > FHorizLow * 1.5f && FHorizLow > 0.0f,
				TEXT("solar: low sun (17 deg) — a panel tilted toward the sun produces > 1.5x the horizontal panel (incidence cosine + attenuation)"));

			// Rolling the panel 90 deg away from the zenith sun leaves only the diffuse sky term.
			const float FEdge = SolarFactor(FVector(1, 0, 0), Up, 1.0f, 0.0f);
			Check(Near(FEdge, D * 0.5f, 0.001f) && FEdge > 0.0f && FEdge < 0.1f,
				TEXT("solar: vertical panel under zenith sun -> direct 0, only diffuse 0.12*0.5 == 0.06 (30 W of 500 W, non-zero but low)"));

			// Dawn vs noon: same panel, low sun elevation -> much lower output (both attention and cosine).
			const FVector DawnSun = FVector(0.97, 0.0, 0.24).GetSafeNormal();
			const float FDawn = SolarFactor(Up, DawnSun, 0.7f, 0.0f);
			Check(FDawn > 0.0f && FDawn < 0.15f,
				TEXT("solar: dawn (14 deg elevation, Daylight 0.7) -> factor < 0.15 (non-zero but low) vs 1.0 at noon"));

			// Clouds: attenuate direct, small diffuse boost; never zero in daylight.
			const float FCloud = SolarFactor(Up, Up, 1.0f, 1.0f);
			Check(FCloud > 0.3f && FCloud < 0.45f && FCloud < FNoon && SolarFactor(Up, Up, 1.0f, 0.5f) < FNoon,
				TEXT("solar: overcast (cloud 1.0) at noon -> factor ~0.37 (0.88*0.25 direct + 0.12*1.25 diffuse): strongly reduced, still non-zero"));

			FExoBlockDef Def;
			Def.PowerPeakW = 500.0f;
			const float OutNoon = SolarPanelOutputW(Def, Up, Up, 1.0f, 0.0f, true);
			const float OutScaled = SolarPanelOutputW(Def, Up, Up, 1.0f, 0.0f, true, 0.12f, 0.75f, 1.5f);
			Check(Near(OutNoon, 500.0f, 0.05f) && Near(OutScaled, 750.0f, 0.1f) && SolarPanelOutputW(Def, Up, Up, 1.0f, 0.0f, false) == 0.0f,
				TEXT("solar: 500 W panel at clear noon == 500 W, Scale 1.5 -> 750 W, disabled/incomplete -> 0 W"));
		}

		// ------------------------------------------------------------------ wind
		{
			Check(WindPowerCurve(0.0f) == 0.0f && WindPowerCurve(2.0f) == 0.0f && WindPowerCurve(2.5f) == 0.0f && WindPowerCurve(-4.0f) == 0.0f,
				TEXT("wind curve: 0 at/below cut-in (2.5 m/s) and for 0/negative speeds"));
			const float C3 = WindPowerCurve(3.0f);
			const float C6 = WindPowerCurve(6.0f);
			const float C8 = WindPowerCurve(8.0f);
			const float C10 = WindPowerCurve(10.0f);
			const float Want6 = FMath::Pow((6.0f - WindCutInMps) / (WindRatedMps - WindCutInMps), 3.0f);
			Check(Near(WindPowerCurve(11.0f), 1.0f, 1e-4f) && Near(WindPowerCurve(12.0f), 1.0f, 1e-4f) && Near(WindPowerCurve(21.0f), 1.0f, 1e-4f)
				&& Near(C6, Want6, 1e-4f) && C3 > 0.0f && C3 < C6 && C6 < C8 && C8 < C10 && C10 < 1.0f,
				TEXT("wind curve: cubic ((v-2.5)/(10.5-2.5))^3 -> 6 m/s 0.0837; strictly increasing 3 -> 10 m/s; plateau 1.0 from rated 10.5 to 11, 12, 21 m/s"));

			bool bMono = true;
			float Prev = 0.0f;
			for (float V = 3.0f; V <= 10.5f; V += 0.25f)
			{
				const float C = WindPowerCurve(V);
				bMono &= (C >= Prev - 1e-6f);
				Prev = C;
			}
			Check(bMono && Near(WindPowerCurve(10.5f), 1.0f, 1e-4f),
				TEXT("wind curve: monotonic over 3.0 .. 10.5 m/s (cubic ramp, no drops), exactly 1.0 at rated 10.5 m/s"));

			Check(WindPowerCurve(25.0f) == 0.0f && WindPowerCurve(26.0f) == 0.0f && WindPowerCurve(40.0f) == 0.0f
				&& WindPowerCurve(24.0f) > 0.0f && WindPowerCurve(24.0f) < 0.5f && WindPowerCurve(22.5f) > 0.9f,
				TEXT("wind curve: smooth cut-out 22 -> 25 m/s (24 m/s ~0.26), 0 at/above 25 m/s (25, 26, 40 -> 0)"));

			// Shear: v(hub) = v_ref * (h / 10 m)^0.143.
			const float S2 = WindShearFactor(200.0f);
			const float S10 = WindShearFactor(1000.0f);
			const float S42 = WindShearFactor(4200.0f);
			Check(Near(S10, 1.0f, 1e-4f) && Near(S2, FMath::Pow(0.2f, 0.143f), 1e-4f) && S2 > 0.78f && S2 < 0.81f
				&& S42 > S10 && Near(S42, FMath::Pow(4.2f, 0.143f), 1e-4f) && Near(WindShearFactor(-5000.0f), 0.55f, 1e-4f) && Near(WindShearFactor(1.0e7f), 1.5f, 1e-4f),
				TEXT("wind shear: 10 m -> 1.0, 2 m -> 0.794, 42 m -> 1.226; clamped to [0.55, 1.50] outside 0.5..200 m"));
			Check(Near(WindHubSpeedMps(8.0f, 200.0f), 8.0f * S2, 1e-4f) && WindHubSpeedMps(0.0f, 200.0f) == 0.0f && WindHubSpeedMps(-5.0f, 200.0f) == 0.0f,
				TEXT("wind hub speed: v_ref * shear(hub), negative/zero ref -> 0"));

			FExoBlockDef Def;
			Def.PowerPeakW = 450.0f;
			const float OutRated2m = WindTurbineOutputW(Def, 200.0f, 11.0f, true); // hub v = 8.73 -> curve 0.472
			const float VHub11 = 11.0f * S2;
			const float WantRated2m = 450.0f * WindPowerCurve(VHub11) * 0.98f;
			// 14 m/s at 10 m reference -> hub 11.1 m/s at 2 m -> rated.
			const float OutStorm = WindTurbineOutputW(Def, 200.0f, 14.0f, true);
			Check(Near(OutRated2m, WantRated2m, 0.02f) && OutRated2m > 180.0f && OutRated2m < 230.0f && Near(OutStorm, 450.0f * 0.98f, 0.05f),
				TEXT("wind output: 450 W def at 2 m hub — 11 m/s at 10 m -> ~208 W (hub 8.73 m/s); 14 m/s at 10 m -> hub 11.1 m/s -> rated 441 W net"));

			const float Out10m = WindTurbineOutputW(Def, 1000.0f, 11.0f, true); // hub height 10 m -> shear 1.0 -> rated
			const float Out42m = WindTurbineOutputW(Def, 4200.0f, 7.0f, true);
			const float Out2m7 = WindTurbineOutputW(Def, 200.0f, 7.0f, true);
			Check(Near(Out10m, 441.0f, 0.05f) && Out42m > Out2m7 && Near(Out2m7, 450.0f * WindPowerCurve(7.0f * S2) * 0.98f, 0.02f),
				TEXT("wind output: 11 m/s ref at 10 m hub == 441 W rated; same 7 m/s wind gives more power at a 42 m hub than at a 2 m hub (shear)"));

			Check(WindTurbineOutputW(Def, 200.0f, 14.0f, false) == 0.0f && WindTurbineOutputW(Def, 200.0f, 2.0f, true) == 0.0f
				&& WindTurbineOutputW(Def, 200.0f, 40.0f, true) == 0.0f
				&& Near(WindTurbineOutputW(Def, 200.0f, 14.0f, true, 2.0f), 450.0f * 0.98f * 2.0f, 0.1f),
				TEXT("wind output: disabled -> 0, below cut-in (2 m/s ref) -> 0, storm (40 m/s ref) -> 0, WindScale 2 doubles output"));
		}

		// ------------------------------------------------------------------ hydro
		{
			auto MakeSample = [](float ZUp, float ZDown, float SpeedCmS)
			{
				FHydroSample S;
				S.bUpstreamWet = true;
				S.bDownstreamWet = true;
				S.UpstreamSurfaceZcm = ZUp;
				S.DownstreamSurfaceZcm = ZDown;
				S.MaxFlowSpeedCmS = SpeedCmS;
				S.BlockBottomZcm = 0.0f;
				S.BlockWidthM = 3.0f;
				return S;
			};
			FExoBlockDef Def;
			Def.PowerPeakW = 3000.0f;

			FHydroSample Dry;
			Dry.BlockBottomZcm = 0.0f;
			Check(HydroTurbineOutputW(Def, Dry) == 0.0f && HydroHeadM(Dry) == 0.0f,
				TEXT("hydro: no water on either side -> 0 W, head 0"));

			FHydroSample Soaked = MakeSample(200.0f, 100.0f, 0.0f);
			Check(Near(HydroHeadM(Soaked), 1.0f, 1e-4f) && Near(HydroTurbineOutputW(Def, Soaked), 375.0f, 0.1f),
				TEXT("hydro: 1 m head (2 m vs 1 m surfaces), still water -> 3000 * (1/4)^1.5 == 375 W"));

			FHydroSample H2 = MakeSample(250.0f, 50.0f, 0.0f);
			FHydroSample H4 = MakeSample(450.0f, 50.0f, 0.0f);
			FHydroSample H8 = MakeSample(850.0f, 50.0f, 0.0f);
			Check(Near(HydroTurbineOutputW(Def, H2), 3000.0f * FMath::Pow(0.5f, 1.5f), 0.1f) && Near(HydroTurbineOutputW(Def, H4), 3000.0f, 0.1f)
				&& Near(HydroTurbineOutputW(Def, H8), 3000.0f, 0.05f),
				TEXT("hydro: 2 m head -> 1060.7 W, 4 m rated head -> 3000 W, 8 m -> clamped at rated 3000 W"));

			bool bMonoH = true;
			float PrevH = 0.0f;
			for (float Hm = 0.5f; Hm <= 4.05f; Hm += 0.25f)
			{
				const FHydroSample S = MakeSample(Hm * 100.0f, 0.0f, 0.0f);
				const float P = HydroTurbineOutputW(Def, S);
				bMonoH &= (P >= PrevH - 1e-4f) && (P > 0.0f);
				PrevH = P;
			}
			Check(bMonoH && PrevH <= 3000.0f + 0.1f && Near(HydroHeadFactor(1.0f), 0.125f, 1e-4f) && Near(HydroHeadFactor(4.0f), 1.0f, 1e-4f),
				TEXT("hydro: output strictly increases with head 0.5 .. 4 m (H^1.5) and never exceeds rated; (H/4)^1.5 = 0.125 at 1 m, 1.0 at 4 m"));

			FHydroSample Reversed = MakeSample(50.0f, 450.0f, 0.0f);
			Check(Near(HydroTurbineOutputW(Def, Reversed), 3000.0f, 0.1f) && Near(HydroHeadM(Reversed), 4.0f, 1e-4f),
				TEXT("hydro: higher water on the +X side (swapped) still yields the same 3000 W from |Z_a - Z_b|"));

			FHydroSample DryDown = MakeSample(450.0f, 50.0f, 0.0f);
			DryDown.bDownstreamWet = false;
			FHydroSample DryUp = MakeSample(450.0f, 50.0f, 0.0f);
			DryUp.bUpstreamWet = false;
			Check(HydroTurbineOutputW(Def, DryDown) == 0.0f && HydroTurbineOutputW(Def, DryUp) == 0.0f,
				TEXT("hydro: one dry side (upstream or downstream) -> 0 W"));

			FHydroSample Shallow = MakeSample(30.0f, 0.0f, 250.0f); // bottom at 0, max surface 30 cm < 50 cm min submergence
			Check(HydroTurbineOutputW(Def, Shallow) == 0.0f && HydroHeadM(Shallow) == 0.0f,
				TEXT("hydro: intake not submerged (surface < 0.5 m above block bottom) -> 0 W even with head/current"));

			FHydroSample StillLake = MakeSample(200.0f, 200.0f, 0.0f);
			Check(HydroTurbineOutputW(Def, StillLake) == 0.0f && HydroHeadM(StillLake) == 0.0f,
				TEXT("hydro: both sides at the same level, no current (lake) -> 0 W"));

			FHydroSample Rapid = MakeSample(200.0f, 200.0f, 200.0f); // 2 m/s current, zero head
			FHydroSample Faster = MakeSample(200.0f, 200.0f, 300.0f);
			const float PKin2 = HydroTurbineOutputW(Def, Rapid);
			const float PKin3 = HydroTurbineOutputW(Def, Faster);
			Check(PKin2 > 100.0f && PKin2 < 1500.0f && PKin3 > PKin2 && PKin3 <= 3000.0f,
				TEXT("hydro: run-of-river kinetic term — no head but 2 m/s current -> ~900 W (0.25*0.5*1000*0.9*8); 3 m/s -> higher, capped at rated"));

			FHydroSample Both = MakeSample(300.0f, 0.0f, 200.0f);
			const float WantBoth = FMath::Min(3000.0f, 3000.0f * FMath::Pow(0.75f, 1.5f) + 0.25f * 0.5f * 1000.0f * 0.9f * 8.0f);
			Check(HydroTurbineOutputW(Def, Both) > PKin2 && Near(HydroTurbineOutputW(Def, Both), WantBoth, 0.5f) && WantBoth > 2800.0f && WantBoth < 2900.0f,
				TEXT("hydro: head + current combine — 3 m head (1948.6 W) + 2 m/s kinetic (900 W) == 2848.6 W, below the 3000 W rated cap"));

			Check(Near(HydroNozzleAreaM2(3000.0f), 3000.0f / (0.85f * 1000.0f * 9.81f * 0.6f * FMath::Sqrt(2.0f * 9.81f) * 8.0f), 1e-5f)
				&& Near(HydroNozzleAreaM2(3000.0f), 0.01693f, 2e-4f) && Near(HydroHeadPowerW(3000.0f, 1.0f), 375.0f, 0.1f),
				TEXT("hydro: implied runner nozzle area for 3000 W at 4 m rated head == 0.0169 m^2 (pico-hydro runner, not the full 3 m channel)"));
		}
	}
}
