#pragma once

// ============================================================================
// ExoWaterWaves.h  -  Stage 5.9 lightweight surface-wave model (pure C++, no Unreal headers).
//
// Deterministic, cheap analytic waves for lakes / wide calm water bodies plus short-lived
// impact ripple rings (splashes, injected water). No PDE / heightfield solver is run:
//  - a global wind-wave "energy" envelope E in 0..1 relaxes towards the wind target with
//    exponential attack / release time constants (calm lake E = 0 -> perfectly flat);
//  - the free-surface displacement is a sum of 3 directional deep-water sine components whose
//    amplitudes scale with E, wave steepness is capped (height bounds), phase depends on
//    position, wind direction and time (deep-water dispersion omega = sqrt(g k));
//  - shoreline damping uses the column depth fade (shallow water -> smaller waves);
//  - ripple rings are radial cos packets that expand at a fixed speed and decay exponentially,
//    summed with the wind waves. Height is bounded by MaxWaveHeightCm so buoyancy / rendering
//    never see spikes; slope fields are analytic derivatives (normal tilt for the renderer).
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ExoWaterWaves
{
	using std::int32_t;

	constexpr double GravityCmS2 = 980.0;
	constexpr double MaxWaveHeightCm = 9.0;        // hard bound of |HeightCm| ever returned
	constexpr double MaxWaveSlope = 0.35;          // hard bound of |SlopeX|, |SlopeY|
	constexpr double ReferenceWindCmS = 1400.0;    // wind speed (cm/s) at which the wave energy reaches 1
	constexpr double CalmWindCmS = 150.0;          // below this wind speed there are no wind waves
	constexpr double EnergyAttackSeconds = 2.5;    // energy build-up time constant
	constexpr double EnergyReleaseSeconds = 6.0;   // energy decay time constant (wind drops -> calm lake)
	constexpr double DepthFadeFullCm = 120.0;      // water depth at which wave amplitude is 100 %
	constexpr double DepthFadeZeroCm = 10.0;       // water depth at which shoreline damping reaches 0
	constexpr int32_t MaxRipples = 32;

	/** Wave energy target 0..1 for a wind speed (cm/s). */
	inline double WindEnergyTarget(double WindSpeedCmS)
	{
		if (!(WindSpeedCmS > CalmWindCmS)) return 0.0;
		const double T = (WindSpeedCmS - CalmWindCmS) / (ReferenceWindCmS - CalmWindCmS);
		return std::clamp(T, 0.0, 1.0);
	}

	/** Exponential relaxation of the wave energy towards Target (deterministic, dt-clamped). */
	inline double RelaxEnergy(double Current, double Target, double DtSeconds)
	{
		Current = std::clamp(Current, 0.0, 1.0);
		Target = std::clamp(Target, 0.0, 1.0);
		DtSeconds = std::clamp(DtSeconds, 0.0, 0.5);
		const double Tau = (Target > Current) ? EnergyAttackSeconds : EnergyReleaseSeconds;
		const double Alpha = 1.0 - std::exp(-DtSeconds / Tau);
		double Next = Current + (Target - Current) * Alpha;
		if (Next < 1.0e-4) Next = 0.0;
		if (Next > 1.0 - 1.0e-6 && Target >= 1.0) Next = 1.0;
		return std::clamp(Next, 0.0, 1.0);
	}

	/** Shoreline depth fade 0..1 from the column water depth (cm). */
	inline double DepthFade(double ColumnDepthCm)
	{
		if (!(ColumnDepthCm > DepthFadeZeroCm)) return 0.0;
		return std::clamp((ColumnDepthCm - DepthFadeZeroCm) / (DepthFadeFullCm - DepthFadeZeroCm), 0.0, 1.0);
	}

	/** One impact ripple ring (expanding, decaying radial packet). */
	struct FRipple
	{
		float Xcm = 0.0f;
		float Ycm = 0.0f;
		float StartTime = 0.0f;     // wave clock (s)
		float AmplitudeCm = 2.0f;   // initial crest amplitude
		float RadiusCm = 900.0f;    // visible outer radius at spawn envelope
		float WavelengthCm = 260.0f;
		float DecaySeconds = 1.6f;
	};

	struct FSample
	{
		double HeightCm = 0.0;
		double SlopeX = 0.0;      // dHeight/dX (rise / run)
		double SlopeY = 0.0;
		double Foam01 = 0.0;      // whitecap / ripple crest hint 0..1
		double Energy01 = 0.0;
	};

	/** Wind-wave component: evaluates the analytic sum of 3 directional sine trains. */
	inline void EvaluateWindWaves(double Xcm, double Ycm, double TimeSeconds, double WindDirX, double WindDirY, double Energy01, double Depth01, double BaseHeightCm, FSample& InOut)
	{
		if (!(Energy01 > 0.0) || !(Depth01 > 0.0)) return;
		// Unit wind direction (fallback +X).
		double WX = WindDirX, WY = WindDirY;
		const double WL = std::sqrt(WX * WX + WY * WY);
		if (!(WL > 1.0e-6)) { WX = 1.0; WY = 0.0; } else { WX /= WL; WY /= WL; }
		const double PX = -WY, PY = WX; // perpendicular
		// Three components: primary along wind + two crossing swells (deterministic fixed wave numbers).
		struct FComp { double DirX, DirY, K, Amp, Phase; };
		const FComp Comps[3] = {
			{ WX, WY, 2.0 * 3.14159265 / 1400.0, 0.55, 0.0 },
			{ WX * 0.82 + PX * 0.57, WY * 0.82 + PY * 0.57, 2.0 * 3.14159265 / 760.0, 0.28, 1.7 },
			{ WX * 0.64 - PX * 0.77, WY * 0.64 - PY * 0.77, 2.0 * 3.14159265 / 410.0, 0.17, 4.1 }
		};
		const double AmpScale = BaseHeightCm * std::clamp(Energy01, 0.0, 1.0) * Depth01;
		double H = 0.0, SX = 0.0, SY = 0.0;
		for (int32_t i = 0; i < 3; ++i)
		{
			const FComp& C = Comps[i];
			const double Omega = std::sqrt(GravityCmS2 * C.K); // deep-water dispersion
			const double Arg = C.K * (C.DirX * Xcm + C.DirY * Ycm) - Omega * TimeSeconds + C.Phase;
			const double A = AmpScale * C.Amp;
			H += A * std::sin(Arg);
			const double D = A * C.K * std::cos(Arg);
			SX += D * C.DirX;
			SY += D * C.DirY;
		}
		InOut.HeightCm += H;
		InOut.SlopeX += SX;
		InOut.SlopeY += SY;
	}

	/** Adds one ripple ring contribution to InOut. Returns false when the ripple is fully decayed. */
	inline bool EvaluateRipple(const FRipple& R, double Xcm, double Ycm, double TimeSeconds, double Depth01, FSample& InOut)
	{
		const double Age = TimeSeconds - static_cast<double>(R.StartTime);
		const double Decay = std::max(0.05, static_cast<double>(R.DecaySeconds));
		if (Age < 0.0 || Age > Decay * 3.0) return false;
		const double DX = Xcm - static_cast<double>(R.Xcm);
		const double DY = Ycm - static_cast<double>(R.Ycm);
		const double Dist = std::sqrt(DX * DX + DY * DY);
		const double Speed = 420.0; // cm/s ring expansion
		const double Front = Speed * Age;
		const double Wavelength = std::max(40.0, static_cast<double>(R.WavelengthCm));
		const double Width = std::max(120.0, Wavelength * 1.5);
		const double Env = std::exp(-Age / Decay) * std::exp(-((Dist - Front) * (Dist - Front)) / (Width * Width));
		// Fade out beyond the nominal radius so ripples stay local.
		const double RadiusFade = std::clamp(1.0 - Dist / std::max(100.0, static_cast<double>(R.RadiusCm)), 0.0, 1.0);
		const double Amp = static_cast<double>(R.AmplitudeCm) * Env * RadiusFade * Depth01;
		if (std::fabs(Amp) < 1.0e-4) return Env > 1.0e-3;
		const double K = 2.0 * 3.14159265 / Wavelength;
		const double Arg = K * (Dist - Front);
		InOut.HeightCm += Amp * std::cos(Arg);
		if (Dist > 1.0)
		{
			const double D = -Amp * K * std::sin(Arg);
			InOut.SlopeX += D * (DX / Dist);
			InOut.SlopeY += D * (DY / Dist);
		}
		return true;
	}

	/** Clamps a sample to the hard bounds (height, slope, finite) so callers never see spikes. */
	inline void Sanitize(FSample& S)
	{
		if (!std::isfinite(S.HeightCm)) S.HeightCm = 0.0;
		if (!std::isfinite(S.SlopeX)) S.SlopeX = 0.0;
		if (!std::isfinite(S.SlopeY)) S.SlopeY = 0.0;
		S.HeightCm = std::clamp(S.HeightCm, -MaxWaveHeightCm, MaxWaveHeightCm);
		S.SlopeX = std::clamp(S.SlopeX, -MaxWaveSlope, MaxWaveSlope);
		S.SlopeY = std::clamp(S.SlopeY, -MaxWaveSlope, MaxWaveSlope);
		S.Foam01 = std::clamp(S.Foam01, 0.0, 1.0);
		S.Energy01 = std::clamp(S.Energy01, 0.0, 1.0);
	}
}
