#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"

/**
 * Shared deterministic ground-cover field (Stage 2.5 "green earth").
 *
 * One pure function of (WorldSeed, world position, slope, top material) drives BOTH:
 *  - the terrain material mask: mesher writes UV1 = (Green, Dry) per surface vertex and
 *    M_ExoMaster blends its green turf layer over Soil/Sand by UV1.x;
 *  - the vegetation generator: grass / small-shrub density is multiplied by the same Green
 *    value, so lush green ground carries dense grass while brown dirt (Green -> 0) stays bare
 *    or nearly bare.
 *
 * No allocation, no locks, no engine world access: safe in background chunk jobs (mesher and
 * vegetation generator run on worker threads). Only the seed and position matter, so every
 * chunk seam evaluates identical values at identical world coordinates.
 */
namespace ExoTurf
{
	struct FSample
	{
		/** 0..1 living turf cover: 1 = lush green ground, 0 = bare brown dirt / rock / dry sand. */
		float Green = 0.0f;
		/** 0..1 straw / dry tint within the cover (1 on dry sand, 0.5-0.9 in parched grass patches). */
		float Dry = 0.0f;
		/** 0..1 fine clumping noise (~1.9 m), used for grass clumps and per-plant color variation. */
		float Clump = 0.0f;
	};

	namespace ExoTurfDetail
	{
		FORCEINLINE uint32 Hash32(uint32 X)
		{
			X ^= X >> 16;
			X *= 0x7feb352du;
			X ^= X >> 15;
			X *= 0x846ca68bu;
			X ^= X >> 16;
			return X;
		}

		FORCEINLINE float Hash01(uint32 Seed, int32 X, int32 Y)
		{
			uint32 H = Seed ^ (Hash32(static_cast<uint32>(X)) * 0x9e3779b1u) ^ (Hash32(static_cast<uint32>(Y)) * 0x85ebca6bu);
			H = Hash32(H);
			return static_cast<float>(H & 0x00ffffffu) * (1.0f / 16777216.0f);
		}

		FORCEINLINE float Smooth5(float T)
		{
			return T * T * T * (T * (T * 6.0f - 15.0f) + 10.0f);
		}

		/** Smooth value noise in [0, 1]; lattice coordinates are world metres / wavelength. */
		inline float ValueNoise(uint32 Seed, float X, float Y)
		{
			const float Fx = FMath::FloorToFloat(X);
			const float Fy = FMath::FloorToFloat(Y);
			const int32 Ix = static_cast<int32>(Fx);
			const int32 Iy = static_cast<int32>(Fy);
			const float Tx = Smooth5(X - Fx);
			const float Ty = Smooth5(Y - Fy);
			const float A = Hash01(Seed, Ix, Iy);
			const float B = Hash01(Seed, Ix + 1, Iy);
			const float C = Hash01(Seed, Ix, Iy + 1);
			const float D = Hash01(Seed, Ix + 1, Iy + 1);
			const float Top = A + (B - A) * Tx;
			const float Bot = C + (D - C) * Tx;
			return Top + (Bot - Top) * Ty;
		}

		/** Normalised fBm in [-1, 1] (typical magnitude 0.25-0.45). */
		inline float Fbm(uint32 Seed, float X, float Y, int32 Octaves)
		{
			float Sum = 0.0f;
			float Amp = 0.5f;
			float Freq = 1.0f;
			float Norm = 0.0f;
			for (int32 i = 0; i < Octaves; ++i)
			{
				const float V = ValueNoise(Seed + static_cast<uint32>(i) * 0x3c6ef372u, X * Freq, Y * Freq) * 2.0f - 1.0f;
				Sum += Amp * V;
				Norm += Amp;
				Amp *= 0.5f;
				Freq *= 2.03f;
			}
			return Norm > 0.0f ? Sum / Norm : 0.0f;
		}

		/** Maps a signed fBm into [0, 1] with soft expansion (std ~0.18-0.22). */
		FORCEINLINE float Expand01(float V, float Gain)
		{
			return FMath::Clamp(0.5f + 0.5f * V * Gain, 0.0f, 1.0f);
		}

		FORCEINLINE float SmoothStep01(float A, float B, float X)
		{
			const float T = FMath::Clamp((X - A) / FMath::Max(B - A, 1e-5f), 0.0f, 1.0f);
			return T * T * (3.0f - 2.0f * T);
		}
	}

	/**
	 * Evaluates the ground cover at a world position.
	 *
	 * @param WorldSeed    World seed (all noise streams are derived from it).
	 * @param XCm, YCm, ZCm World position in centimetres (Z is only used for the altitude fade).
	 * @param SlopeTan     Horizontal rise per unit run: sqrt(1 - Nz^2) / max(Nz, 0.05); pass a large
	 *                     value for downward / vertical faces (they get no green turf).
	 * @param TopMaterial  EExoMaterial of the surface cell; only Soil and Sand can carry turf.
	 */
	inline FSample Sample(uint32 WorldSeed, float XCm, float YCm, float ZCm, float SlopeTan, uint8 TopMaterial)
	{
		using namespace ExoTurfDetail;
		FSample Out;
		if (TopMaterial != static_cast<uint8>(EExoMaterial::Soil) && TopMaterial != static_cast<uint8>(EExoMaterial::Sand))
		{
			return Out;
		}

		const float Xm = XCm * 0.01f;
		const float Ym = YCm * 0.01f;
		const uint32 S = WorldSeed;

		// Large-scale pasture / bare-earth mosaic (~62 m) with a gentle domain warp so the patches
		// are not grid-aligned; medium ecotone noise (~15 m) frays the edges; fine noise (~3 m) makes
		// the border ragged so grass tufts thin out one by one towards dirt.
		const float Wx = Fbm(S ^ 0x1111u, Xm / 70.0f, Ym / 70.0f, 2) * 0.35f;
		const float Wy = Fbm(S ^ 0x2222u, Xm / 70.0f + 5.2f, Ym / 70.0f + 1.3f, 2) * 0.35f;
		const float Macro = Expand01(Fbm(S ^ 0x3333u, Xm / 62.0f + Wx, Ym / 62.0f + Wy, 3), 1.70f);
		const float Med = Expand01(Fbm(S ^ 0x4444u, Xm / 15.0f + Wx * 2.2f, Ym / 15.0f + Wy * 2.2f, 2), 1.60f);
		const float Fine = ValueNoise(S ^ 0x5555u, Xm / 3.1f, Ym / 3.1f);
		const float P = 0.5f + 0.62f * (Macro - 0.5f) + 0.36f * (Med - 0.5f) + 0.12f * (Fine - 0.5f);

		// Altitude fade: lowlands and valleys stay lush, exposed high ground turns rocky/bare.
		const float AltFade = 1.0f - SmoothStep01(4200.0f, 6200.0f, ZCm);
		// Slope fade: gentle ground carries turf, steep faces erode to bare dirt/rock.
		const float SlopeFade = 1.0f - SmoothStep01(0.55f, 1.05f, SlopeTan);

		float MatFactor = 1.0f;
		float Raw = 0.0f;
		if (TopMaterial == static_cast<uint8>(EExoMaterial::Soil))
		{
			Raw = SmoothStep01(0.42f, 0.60f, P);
		}
		else
		{
			// Sand: only scattered dry-grass oases survive, patchy and thin.
			MatFactor = 0.55f;
			Raw = SmoothStep01(0.62f, 0.84f, P);
		}
		Out.Green = FMath::Clamp(Raw * AltFade * SlopeFade * MatFactor, 0.0f, 1.0f);

		// Dry / straw tint: large-scale dry patches plus a strong bias on sand.
		const float DryNoise = Expand01(Fbm(S ^ 0x7777u, Xm / 38.0f, Ym / 38.0f, 2), 1.60f);
		float Dry = SmoothStep01(0.55f, 0.86f, DryNoise);
		if (TopMaterial == static_cast<uint8>(EExoMaterial::Sand))
		{
			Dry = FMath::Max(Dry, 0.82f + 0.18f * Fine);
		}
		Out.Dry = FMath::Clamp(Dry, 0.0f, 1.0f);
		Out.Clump = ValueNoise(S ^ 0x8888u, Xm / 1.9f, Ym / 1.9f);
		return Out;
	}

	/** Convenience wrapper used by the mesher: derives SlopeTan from the shading normal. */
	FORCEINLINE FSample SampleFromNormal(uint32 WorldSeed, float XCm, float YCm, float ZCm, const FVector& Normal, uint8 TopMaterial)
	{
		const float Nz = static_cast<float>(Normal.Z);
		const float Horiz = FMath::Sqrt(FMath::Max(0.0f, 1.0f - Nz * Nz));
		const float SlopeTan = Nz > 0.05f ? Horiz / Nz : 100.0f;
		return Sample(WorldSeed, XCm, YCm, ZCm, SlopeTan, TopMaterial);
	}
}
