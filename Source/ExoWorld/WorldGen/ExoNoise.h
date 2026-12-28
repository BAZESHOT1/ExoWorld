#pragma once

#include <cstdint>

/**
 * ExoNoise - deterministic, thread-safe procedural noise toolkit (no Unreal dependencies).
 *
 * Design:
 *  - Every FNoise instance owns a 512-byte permutation table derived only from its 32-bit seed
 *    (SplitMix32 + Fisher-Yates). There is no global state and no allocation after construction,
 *    so instances are safe to share across worker threads once initialised.
 *  - Noise2D/Noise3D are improved Perlin gradient noise with quintic interpolation, roughly in
 *    [-1, 1] (measured 2D std ~0.31, 3D std ~0.27). 2D uses 32 evenly spaced gradient directions
 *    (length sqrt(2)) to avoid the directional bias of the classic 8-direction table.
 *  - Fbm2D/Fbm3D normalise by the amplitude sum and rotate + offset the domain every octave.
 *  - Ridged2D is a Musgrave-style ridged multifractal in [0, 1] (sharp crests, weighted detail).
 *  - Value3D is cheap trilinear value noise (used as a coarse region gate for caves).
 *
 * Determinism: results depend only on (seed, X, Y, Z). Inputs are float; callers that need
 * bit-identical results at shared chunk boundaries must pass bit-identical coordinates.
 * No heap allocation, no virtual calls, no locks: safe for tens of millions of samples.
 */
namespace ExoNoise
{
	class FNoise
	{
	public:
		FNoise() { Init(0u); }
		explicit FNoise(uint32_t InSeed) { Init(InSeed); }

		/** Rebuilds the permutation table for a new seed. Not thread-safe against concurrent readers. */
		void Init(uint32_t InSeed);

		uint32_t GetSeed() const { return Seed; }

		/** 2D gradient noise, roughly [-1, 1]. */
		float Noise2D(float X, float Y) const;

		/** 3D gradient noise, roughly [-1, 1]. */
		float Noise3D(float X, float Y, float Z) const;

		/** Normalised fractal Brownian motion (~[-0.7, 0.7] typical, never beyond [-1, 1]). */
		float Fbm2D(float X, float Y, int32_t Octaves, float Lacunarity = 2.0f, float Gain = 0.5f) const;
		float Fbm3D(float X, float Y, float Z, int32_t Octaves, float Lacunarity = 2.0f, float Gain = 0.5f) const;

		/**
		 * Ridged multifractal in [0, 1]: 1 - |noise| at every octave, squared and weighted so
		 * small-scale detail concentrates on the crests. PostScale > 1 pushes crests toward 1.
		 */
		float Ridged2D(float X, float Y, int32_t Octaves, float Lacunarity = 2.0f, float Gain = 0.5f, float WeightMul = 1.75f, float PostScale = 1.0f) const;

		/** Trilinear value noise, roughly [-1, 1] (std ~0.33). Cheap (~8 hashes, no gradient table). */
		float Value3D(float X, float Y, float Z) const;

		/** Murmur-style 32-bit hash mixing up to four words. */
		static uint32_t Hash(uint32_t A, uint32_t B = 0u, uint32_t C = 0u, uint32_t D = 0u);

		/** Derived stream seeds: returns a well-mixed seed from a world seed and a stream salt. */
		static uint32_t MixSeed(uint32_t InSeed, uint32_t Salt);

	private:
		uint32_t Seed = 0u;
		uint32_t ValueSalt = 0u;
		uint8_t Perm[512];
	};
}
