#pragma once

#include "CoreMinimal.h"

/**
 * Private helpers of FExoVegetationGenerator (Stage 2, Agent 1).
 *
 * Stateless, hash-based randomness and value noise. Every value is a pure function of
 * (Seed, Salt, integer cell / continuous world position); there is no static mutable data, no
 * allocation and no dependency on chunk load order or thread. Integer mixing is done in uint32
 * and converted to [0,1) through the top 24 mantissa bits, so results are bit-reproducible.
 */
namespace ExoVegGen
{
	FORCEINLINE uint32 Mix32(uint32 H)
	{
		H ^= H >> 16;
		H *= 0x7feb352du;
		H ^= H >> 15;
		H *= 0x846ca68bu;
		H ^= H >> 16;
		return H;
	}

	/** Avalanches up to four 32-bit words into a well distributed hash. */
	FORCEINLINE uint32 Hash4(uint32 A, uint32 B, uint32 C, uint32 D)
	{
		uint32 H = 0x9e3779b9u;
		H = Mix32(H ^ A);
		H = Mix32(H + B);
		H = Mix32(H ^ C);
		H = Mix32(H + D);
		return H;
	}

	/** Uniform float in [0, 1) with 24 bits of resolution. */
	FORCEINLINE float HashToUnit01(uint32 Hash)
	{
		return static_cast<float>(Hash >> 8) * (1.0f / 16777216.0f);
	}

	/** Independent sub-stream hash (e.g. anchor X / anchor Y / yaw / scale of one cell). */
	FORCEINLINE uint32 SubHash(uint32 Hash, uint32 Sub)
	{
		return Mix32(Hash ^ (Sub * 0x9e3779b9u + 0x85ebca6bu));
	}

	/** Hash of (world seed, salt, 32-bit payload). */
	FORCEINLINE uint32 HashSeed(uint32 WorldSeed, uint32 Salt, uint32 Payload = 0u)
	{
		return Hash4(WorldSeed, Salt, Payload, 0x5bd1e995u);
	}

	/** Hash of (world seed, salt, X, Y) for integer cells or lattice points. */
	FORCEINLINE uint32 HashCell(uint32 WorldSeed, uint32 Salt, int32 X, int32 Y)
	{
		return Hash4(WorldSeed, Salt, static_cast<uint32>(X), static_cast<uint32>(Y));
	}

	FORCEINLINE float Quintic(float T)
	{
		return T * T * T * (T * (T * 6.0f - 15.0f) + 10.0f);
	}

	/** Lattice value in [0, 1) for value noise. */
	FORCEINLINE float LatticeValue(uint32 WorldSeed, uint32 Salt, int32 X, int32 Y)
	{
		return HashToUnit01(HashCell(WorldSeed, Salt, X, Y));
	}

	/** 2D value noise with quintic interpolation in [0, 1] (mean 0.5). X/Y are lattice coordinates. */
	inline float ValueNoise2D(uint32 WorldSeed, uint32 Salt, float X, float Y)
	{
		const float Fx = FMath::FloorToFloat(X);
		const float Fy = FMath::FloorToFloat(Y);
		const int32 Ix = static_cast<int32>(Fx);
		const int32 Iy = static_cast<int32>(Fy);
		const float Tx = Quintic(X - Fx);
		const float Ty = Quintic(Y - Fy);

		const float V00 = LatticeValue(WorldSeed, Salt, Ix, Iy);
		const float V10 = LatticeValue(WorldSeed, Salt, Ix + 1, Iy);
		const float V01 = LatticeValue(WorldSeed, Salt, Ix, Iy + 1);
		const float V11 = LatticeValue(WorldSeed, Salt, Ix + 1, Iy + 1);

		const float A = V00 + (V10 - V00) * Tx;
		const float B = V01 + (V11 - V01) * Tx;
		return A + (B - A) * Ty;
	}

	/**
	 * Fractal value noise in [0, 1] (normalised octave amplitudes, mean 0.5, std ~0.15 for 2 octaves).
	 * X/Y are in lattice units of the first octave; every octave is offset and rotated by 90 degrees
	 * with a different lattice scale so octaves never align.
	 */
	inline float Fbm2D(uint32 WorldSeed, uint32 Salt, float X, float Y, int32 Octaves)
	{
		float Sum = 0.0f;
		float Amp = 1.0f;
		float Norm = 0.0f;
		float Fx = X + 11.37f;
		float Fy = Y - 7.91f;
		for (int32 O = 0; O < Octaves; ++O)
		{
			const uint32 OSalt = Salt + static_cast<uint32>(O) * 0x9e37u;
			Sum += Amp * ValueNoise2D(WorldSeed, OSalt, Fx + static_cast<float>(O) * 19.13f, Fy - static_cast<float>(O) * 5.71f);
			Norm += Amp;
			Amp *= 0.5f;
			// Next octave: 2.03x frequency, rotated ~37 degrees (avoids visible lattice alignment).
			const float Nx = (Fx * 1.62f - Fy * 1.23f) + 3.1f;
			const float Ny = (Fx * 1.23f + Fy * 1.62f) - 4.7f;
			Fx = Nx;
			Fy = Ny;
		}
		return (Norm > 0.0f) ? (Sum / Norm) : 0.5f;
	}

	/** Remaps a [0,1] noise around 0.5 by Gain and clamps to [0,1]. */
	FORCEINLINE float Expand(float Value01, float Gain)
	{
		return FMath::Clamp(0.5f + (Value01 - 0.5f) * Gain, 0.0f, 1.0f);
	}
}
