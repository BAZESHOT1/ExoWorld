#include "Water/ExoWaterMist.h"

namespace
{
	FORCEINLINE float MistClamp01(float V)
	{
		return FMath::Clamp(V, 0.0f, 1.0f);
	}

	FORCEINLINE float MistSmooth01(float V)
	{
		const float T = MistClamp01(V);
		return T * T * (3.0f - 2.0f * T);
	}

	FORCEINLINE float MistLerp(float A, float B, float T)
	{
		return A + (B - A) * T;
	}

	FLinearColor MistLerpColor(const FLinearColor& A, const FLinearColor& B, float T)
	{
		return FLinearColor(MistLerp(A.R, B.R, T), MistLerp(A.G, B.G, T), MistLerp(A.B, B.B, T), 1.0f);
	}
}

namespace ExoWaterMist
{
	float ComputeGoldenAmt(float SunElevationDeg)
	{
		// Same shape as AExoMountainFog: full golden hour at ~2 deg sun elevation, gone by ~13 deg away.
		return 1.0f - MistSmooth01(FMath::Abs(SunElevationDeg - 2.0f) / 11.0f);
	}

	FExoLakeMistLook ComputeLook(float SunElevationDeg, float NightAmt01, float BrightnessScale, float OpacityScale)
	{
		const float Golden = ComputeGoldenAmt(SunElevationDeg);
		const float Night = MistClamp01(NightAmt01);

		// Day: bright cool white; golden hour: warm cream/peach; night: saturated moonlit blue-grey.
		const FLinearColor DayCol(0.90f, 0.94f, 0.99f, 1.0f);
		const FLinearColor GoldCol(1.00f, 0.84f, 0.66f, 1.0f);
		const FLinearColor NightCol(0.38f, 0.52f, 0.86f, 1.0f);
		FLinearColor Col = MistLerpColor(DayCol, GoldCol, Golden);
		Col = MistLerpColor(Col, NightCol, Night * (1.0f - 0.40f * Golden));

		// HDR-bright unlit emissive: brighter than the sunlit scene at day so the mist reads as light haze, never as a
		// dark / black smudge; warm golden hour; dim but clearly blue-grey at night (hard floor 0.36).
		// Stage 6.0 live-QA follow-up: the first pass (brightness 2.9 / MaxOpacity 0.30 / density 1.0) was almost
		// invisible on the live lake screenshots -> ~1.6x visual weight: brighter day look + MaxOpacity 0.50 + smoke
		// layer contrast (see M_LakeMist) and default density cvar 1.25.
		const float DayBright = MistLerp(3.15f, 3.20f, Golden);
		const float NightBright = 0.62f;
		const float Brightness = MistLerp(DayBright, NightBright, Night) * FMath::Clamp(BrightnessScale, 0.1f, 4.0f);
		const float DayFloor = MistLerp(1.65f, 1.55f, Golden);
		const float NightFloor = 0.36f;
		const float MinEmissive = MistLerp(DayFloor, NightFloor, Night);
		const float MaxOpacity = FMath::Clamp(0.50f * FMath::Clamp(OpacityScale, 0.0f, 4.0f), 0.02f, 0.80f);

		FExoLakeMistLook Out;
		Out.Color = Col;
		Out.Brightness = Brightness;
		Out.MinEmissive = MinEmissive;
		Out.MaxOpacity = MaxOpacity;
		return Out;
	}

	int32 ResolveEnabled(int32 Quality, int32 CvarValue)
	{
		if (CvarValue == 0)
		{
			return 0;
		}
		if (CvarValue > 0)
		{
			return 1;
		}
		return Quality >= 1 ? 1 : 0; // AUTO: Low off, Medium+ on
	}

	int32 ResolveBudget(int32 Quality, int32 CvarValue)
	{
		// Stage 6.0 live-QA follow-up: 20 / 36 / 56 -> 28 / 48 / 64 (pool max 64; more overlapping clumps = readable veil).
		static const int32 Auto[4] = { 0, 28, 48, 64 };
		const int32 Q = FMath::Clamp(Quality, 0, 3);
		const int32 Raw = CvarValue >= 0 ? CvarValue : Auto[Q];
		return FMath::Clamp(Raw, 0, 64);
	}

	float Hash01(uint32 A, uint32 B, uint32 Salt)
	{
		uint32 H = A * 0x9E3779B1u ^ (B + 0x85EBCA6Bu + (A << 6) + (A >> 2)) ^ (Salt * 0xC2B2AE35u);
		H ^= H >> 16;
		H *= 0x7FEB352Du;
		H ^= H >> 15;
		H *= 0x846CA68Bu;
		H ^= H >> 16;
		return static_cast<float>(H & 0x00FFFFFFu) / 16777216.0f;
	}

	FExoLakeMistPlacement ComputePlacement(uint32 Seed, int32 CellX, int32 CellY, float StepCm, float SurfaceZcm,
		float Depth01, float DistFade, float TimeSec)
	{
		const uint32 CX = static_cast<uint32>(CellX);
		const uint32 CY = static_cast<uint32>(CellY);
		const float Depth = MistClamp01(Depth01);
		const float Fade = MistClamp01(DistFade);
		const float Step = FMath::Max(StepCm, 100.0f);

		const float H0 = Hash01(Seed ^ CX, CY, 0x51A7u);
		const float H1 = Hash01(Seed ^ CX, CY, 0x7E11u);
		const float H2 = Hash01(Seed ^ CX, CY, 0x2C6Du);
		const float H3 = Hash01(Seed ^ CX, CY, 0x9A43u);
		const float H4 = Hash01(Seed ^ CX, CY, 0x0F5Bu);
		const float H5 = Hash01(Seed ^ CX, CY, 0xD2A9u);

		FExoLakeMistPlacement P;
		P.Phase = H0 * 6.2831853f;
		// Anchor inside the cell on a deterministic non-grid-aligned offset (constant in time; the drift is applied below).
		const float JX = (H1 - 0.5f) * 0.62f * Step;
		const float JY = (H2 - 0.5f) * 0.62f * Step;

		// Size: broad soft clumps ~4-10 m across (half extents ~1.9-5.6 m), taller/fuller over deep water, smaller at
		// the shore. Stage 6.0 live-QA follow-up: ~1.2x wider / taller than the first pass so clumps read from shore.
		const float Wide = MistLerp(255.0f, 385.0f, H3) * MistLerp(0.72f, 1.10f, Depth);
		const float RadX = Wide * MistLerp(0.95f, 1.40f, H4);
		const float RadY = Wide * MistLerp(0.72f, 1.04f, H5);
		// Flattened-but-tall billow ellipsoid: vertical half height 0.50-1.50 m (gives 2.5-3.0 m tall plumes/layers).
		float RadZ = MistLerp(64.0f, 122.0f, H2) * MistLerp(0.84f, 1.20f, Depth);
		RadZ = FMath::Clamp(RadZ, 50.0f, 150.0f);

		// Centre height above the water surface: the clump body spans ~ -10 cm (dips softly into the surface) up to
		// ~3.0 m above the water (top <= 300 cm, bottom <= 150 cm). Deep water lifts the billows a bit more.
		const float DesiredH = MistLerp(96.0f, 168.0f, H5) + Depth * (22.0f + 36.0f * H3);
		const float CentreH = FMath::Clamp(DesiredH, RadZ - 10.0f, FMath::Min(300.0f - RadZ, RadZ + 150.0f));

		// Slow bounded orbital drift (parallax) + gentle bob. Angular speed 0.045..0.105 rad/s -> a few metres/min.
		const float Omega = MistLerp(0.045f, 0.105f, H4);
		const float OrbitR = MistLerp(40.0f, 104.0f, H1) * MistLerp(0.74f, 1.14f, Depth);
		const float Theta = P.Phase + TimeSec * Omega;
		const float DriftX = FMath::Cos(Theta) * OrbitR;
		const float DriftY = FMath::Sin(Theta) * OrbitR * 0.85f;
		const float BobZ = FMath::Sin(TimeSec * MistLerp(0.16f, 0.31f, H2) + P.Phase * 1.7f) * 10.0f;

		P.OffsetCm = FVector(JX + DriftX, JY + DriftY, CentreH + BobZ);
		P.RadiiCm = FVector(RadX, RadY, RadZ);
		P.YawDeg = H0 * 360.0f + TimeSec * MistLerp(-2.2f, 2.2f, H1);
		P.DriftRadiusCm = OrbitR + 12.0f;

		// Alpha weight: varied per clump, stronger over deep water, faded smoothly at the range edge (and faded in
		// slightly for clumps right next to the camera are handled by the material's near-camera fade).
		const float PerClump = MistLerp(0.62f, 1.0f, H3);
		const float DepthWeight = MistLerp(0.56f, 1.0f, Depth);
		P.Alpha = MistClamp01(PerClump * DepthWeight * Fade * Fade);
		return P;
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		int32 Passed = 0;
		int32 Failed = 0;
		auto Check = [&OutPass, &OutFail, &Passed, &Failed](bool bCond, const TCHAR* Label)
		{
			if (bCond) { ++Passed; OutPass.Add(Label); }
			else { ++Failed; OutFail.Add(Label); }
		};

		// 1. Day look: light, bright, near-white, never dark; visible opacity cap (live-QA follow-up: >= 0.44).
		const FExoLakeMistLook Day = ComputeLook(45.0f, 0.0f);
		Check(Day.Brightness >= 2.6f && Day.MinEmissive >= 1.4f && Day.MaxOpacity >= 0.44f && Day.Color.R >= 0.85f && Day.Color.G >= Day.Color.R && Day.Color.B >= Day.Color.G
			&& (Day.Brightness * Day.Color.R) >= 2.4f,
			TEXT("Stage 6.0 lake mist day look: HDR-bright neutral white (brightness >= 2.6, floor >= 1.4, MaxOpacity >= 0.44, R>=0.85, B>=G>=R)"));

		// 2. Golden hour look: warm (red dominant), still bright.
		const FExoLakeMistLook Gold = ComputeLook(2.0f, 0.0f);
		Check(ComputeGoldenAmt(2.0f) > 0.99f && Gold.Color.R > Gold.Color.B + 0.15f && Gold.Brightness >= 2.6f,
			TEXT("Stage 6.0 lake mist golden-hour look: warm tint (R > B + 0.15) and bright (>= 2.6)"));

		// 3. Night look: blue-grey with a hard floor, never black, clearly dimmer than day.
		const FExoLakeMistLook Night = ComputeLook(-30.0f, 1.0f);
		Check(Night.MinEmissive >= 0.32f && Night.Color.B > Night.Color.R && Night.Brightness < 1.0f && Night.Brightness >= 0.50f
			&& (Night.Brightness * Night.Color.B) >= 0.30f,
			TEXT("Stage 6.0 lake mist night look: blue-grey (B > R), floor >= 0.32, brightness 0.50..1.0 (never black)"));

		// 4. Smooth day -> night transition (no jump) and monotonic dimming.
		bool bMonotone = true;
		float Prev = 1.0e9f;
		for (int32 i = 0; i <= 10; ++i)
		{
			const float N = static_cast<float>(i) / 10.0f;
			const FExoLakeMistLook L = ComputeLook(30.0f, N);
			if (i > 0 && L.Brightness > Prev + 1.0e-4f) { bMonotone = false; }
			Prev = L.Brightness;
		}
		Check(bMonotone, TEXT("Stage 6.0 lake mist look: brightness dims monotonically day -> night"));

		// 5. Budget / enabled tables.
		Check(ResolveBudget(0, -1) == 0 && ResolveBudget(1, -1) >= 24 && ResolveBudget(1, -1) <= 32
			&& ResolveBudget(2, -1) >= 40 && ResolveBudget(2, -1) <= 56 && ResolveBudget(3, -1) >= 56 && ResolveBudget(3, -1) <= 64
			&& ResolveBudget(2, 0) == 0 && ResolveBudget(2, 999) == 64,
			TEXT("Stage 6.0 lake mist budget: AUTO Low 0 / Medium 24..32 / High 40..56 / Ultra 56..64, cvar clamped 0..64"));
		Check(ResolveEnabled(0, -1) == 0 && ResolveEnabled(1, -1) == 1 && ResolveEnabled(3, 0) == 0 && ResolveEnabled(0, 1) == 1,
			TEXT("Stage 6.0 lake mist enable: AUTO off at Low, on at Medium+, explicit cvar wins"));

		// 6. Placement determinism + drift bounded + height band.
		const FExoLakeMistPlacement A = ComputePlacement(1234u, 7, -3, 420.0f, 2500.0f, 0.8f, 1.0f, 100.0f);
		const FExoLakeMistPlacement B = ComputePlacement(1234u, 7, -3, 420.0f, 2500.0f, 0.8f, 1.0f, 100.0f);
		Check(FMath::IsNearlyEqual(A.OffsetCm.X, B.OffsetCm.X, 1e-3f) && FMath::IsNearlyEqual(A.OffsetCm.Z, B.OffsetCm.Z, 1e-3f)
			&& FMath::IsNearlyEqual(A.RadiiCm.X, B.RadiiCm.X, 1e-3f) && FMath::IsNearlyEqual(A.Alpha, B.Alpha, 1e-4f),
			TEXT("Stage 6.0 lake mist placement: deterministic for the same seed / cell / time"));

		bool bHeightsOk = true;
		bool bBandOk = true;
		for (int32 i = 0; i < 32; ++i)
		{
			for (int32 D = 0; D <= 1; ++D)
			{
				const FExoLakeMistPlacement P = ComputePlacement(99u + i, i * 3 - 20, i * 7 - 40, 420.0f, 0.0f, static_cast<float>(D), 1.0f, i * 0.7f);
				const float Top = P.OffsetCm.Z + P.RadiiCm.Z;
				const float Bottom = P.OffsetCm.Z - P.RadiiCm.Z;
				// Puff body lives between ~0.2 m below (dips softly into the surface) and ~3.0 m above the water.
				if (Top > 320.0f || Top < 110.0f || Bottom < -25.0f || Bottom > 165.0f) { bHeightsOk = false; }
				// Bounded drift / orbit radius (no stray puffs).
				if (P.OffsetCm.Z > 260.0f || P.DriftRadiusCm > 135.0f || P.DriftRadiusCm < 20.0f) { bBandOk = false; }
			}
		}
		Check(bHeightsOk, TEXT("Stage 6.0 lake mist placement: clump body spans ~0.2..3.0 m above the water surface (soft base dip)"));
		Check(bBandOk, TEXT("Stage 6.0 lake mist placement: drift / height bounded (no stray puffs)"));

		// 7. Depth & range weighting: deep water denser than shore; alpha fades to 0 at the range edge.
		float ShallowSum = 0.0f, DeepSum = 0.0f;
		for (int32 i = 0; i < 64; ++i)
		{
			ShallowSum += ComputePlacement(555u, i, i * 2, 420.0f, 0.0f, 0.0f, 1.0f, 3.0f).Alpha;
			DeepSum += ComputePlacement(555u, i, i * 2, 420.0f, 0.0f, 1.0f, 1.0f, 3.0f).Alpha;
		}
		const FExoLakeMistPlacement Edge = ComputePlacement(555u, 1, 2, 420.0f, 0.0f, 1.0f, 0.0f, 3.0f);
		Check(DeepSum > ShallowSum * 1.15f && ShallowSum > 0.0f && Edge.Alpha <= 0.0001f,
			TEXT("Stage 6.0 lake mist placement: deeper water is denser than the shore and alpha fades to 0 at range edge"));

		// 8. Night + golden + day: emissive floor and colour never collapse to black.
		Check((Day.Brightness * Day.Color.GetLuminance()) > 2.5f && FMath::Min3(Night.Color.R, Night.Color.G, Night.Color.B) > 0.30f,
			TEXT("Stage 6.0 lake mist look: luminance stays well above black at day and night"));
	}
}
