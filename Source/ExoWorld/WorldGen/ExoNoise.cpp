#include "WorldGen/ExoNoise.h"

#include <cmath>

namespace
{
	inline float Fade(float T)
	{
		return T * T * T * (T * (T * 6.0f - 15.0f) + 10.0f);
	}

	/** 32 unit-square gradients scaled to length sqrt(2) (angle 2*pi*K/32). Range of the result is [-1, 1]. */
	const float Grad2[32][2] =
	{
		{ 1.414213562f, 0.000000000f }, { 1.387039845f, 0.275899379f },
		{ 1.306562965f, 0.541196100f }, { 1.175875602f, 0.785694958f },
		{ 1.000000000f, 1.000000000f }, { 0.785694958f, 1.175875602f },
		{ 0.541196100f, 1.306562965f }, { 0.275899379f, 1.387039845f },
		{ 0.000000000f, 1.414213562f }, { -0.275899379f, 1.387039845f },
		{ -0.541196100f, 1.306562965f }, { -0.785694958f, 1.175875602f },
		{ -1.000000000f, 1.000000000f }, { -1.175875602f, 0.785694958f },
		{ -1.306562965f, 0.541196100f }, { -1.387039845f, 0.275899379f },
		{ -1.414213562f, 0.000000000f }, { -1.387039845f, -0.275899379f },
		{ -1.306562965f, -0.541196100f }, { -1.175875602f, -0.785694958f },
		{ -1.000000000f, -1.000000000f }, { -0.785694958f, -1.175875602f },
		{ -0.541196100f, -1.306562965f }, { -0.275899379f, -1.387039845f },
		{ 0.000000000f, -1.414213562f }, { 0.275899379f, -1.387039845f },
		{ 0.541196100f, -1.306562965f }, { 0.785694958f, -1.175875602f },
		{ 1.000000000f, -1.000000000f }, { 1.175875602f, -0.785694958f },
		{ 1.306562965f, -0.541196100f }, { 1.387039845f, -0.275899379f }
	};

	/** Ken Perlin's 16-gradient table for 3D noise (edge vectors of a cube). */
	const float Grad3Table[16][3] =
	{
		{ 1.0f, 1.0f, 0.0f }, { -1.0f, 1.0f, 0.0f }, { 1.0f, -1.0f, 0.0f }, { -1.0f, -1.0f, 0.0f },
		{ 1.0f, 0.0f, 1.0f }, { -1.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, -1.0f }, { -1.0f, 0.0f, -1.0f },
		{ 0.0f, 1.0f, 1.0f }, { 0.0f, -1.0f, 1.0f }, { 0.0f, 1.0f, -1.0f }, { 0.0f, -1.0f, -1.0f },
		{ 1.0f, 1.0f, 0.0f }, { 1.0f, -1.0f, 0.0f }, { -1.0f, 1.0f, 0.0f }, { -1.0f, -1.0f, 0.0f }
	};

	inline float Grad3(uint8_t H, float X, float Y, float Z)
	{
		const float* G = Grad3Table[H & 15u];
		return G[0] * X + G[1] * Y + G[2] * Z;
	}

	inline float ValueHash(int32_t X, int32_t Y, int32_t Z, uint32_t Salt)
	{
		const uint32_t H = ExoNoise::FNoise::Hash(static_cast<uint32_t>(X), static_cast<uint32_t>(Y), static_cast<uint32_t>(Z), Salt);
		return static_cast<float>(static_cast<double>(H) * (2.0 / 4294967296.0) - 1.0);
	}

	// Per-octave domain rotation (36.87 degrees) and offset used by the fractal sums.
	const float OctRotC = 0.8f;
	const float OctRotS = 0.6f;
	const float OctOffX = 19.1f;
	const float OctOffY = 7.3f;
	const float OctOffZ = 3.7f;
}

uint32_t ExoNoise::FNoise::Hash(uint32_t A, uint32_t B, uint32_t C, uint32_t D)
{
	uint32_t H = (A * 0x9E3779B1u) ^ (B * 0x85EBCA77u) ^ (C * 0xC2B2AE3Du) ^ (D * 0x27D4EB2Fu);
	H ^= H >> 15;
	H *= 0x2C1B3C6Du;
	H ^= H >> 12;
	H *= 0x297A2D39u;
	H ^= H >> 15;
	return H;
}

uint32_t ExoNoise::FNoise::MixSeed(uint32_t InSeed, uint32_t Salt)
{
	return Hash(InSeed, Salt, InSeed ^ 0xA511E9B3u, Salt + 0x63D83595u);
}

void ExoNoise::FNoise::Init(uint32_t InSeed)
{
	Seed = InSeed;
	ValueSalt = Seed * 0x9E3779B9u + 0x7F4A7C15u;

	uint8_t P[256];
	for (int32_t I = 0; I < 256; ++I)
	{
		P[I] = static_cast<uint8_t>(I);
	}

	// Fisher-Yates shuffle driven by SplitMix32.
	uint32_t State = Seed;
	for (int32_t I = 255; I > 0; --I)
	{
		State += 0x9E3779B9u;
		uint32_t Z = State;
		Z = (Z ^ (Z >> 16)) * 0x85EBCA6Bu;
		Z = (Z ^ (Z >> 13)) * 0xC2B2AE35u;
		Z ^= Z >> 16;
		const int32_t J = static_cast<int32_t>(Z % static_cast<uint32_t>(I + 1));
		const uint8_t T = P[I];
		P[I] = P[J];
		P[J] = T;
	}

	for (int32_t I = 0; I < 512; ++I)
	{
		Perm[I] = P[I & 255];
	}
}

float ExoNoise::FNoise::Noise2D(float X, float Y) const
{
	const float FX = std::floor(X);
	const float FY = std::floor(Y);
	const int32_t IX = static_cast<int32_t>(FX) & 255;
	const int32_t IY = static_cast<int32_t>(FY) & 255;
	const float TX = X - FX;
	const float TY = Y - FY;
	const float U = Fade(TX);
	const float V = Fade(TY);

	const uint8_t* P = Perm;
	const int32_t A = static_cast<int32_t>(P[IX]) + IY;
	const int32_t B = static_cast<int32_t>(P[IX + 1]) + IY;

	// Grad2 is a [32][2] table: index the row (Grad2[k] decays to &Grad2[k][0]); do NOT multiply by 2.
	const float* G00 = Grad2[P[A] & 31];
	const float* G10 = Grad2[P[B] & 31];
	const float* G01 = Grad2[P[A + 1] & 31];
	const float* G11 = Grad2[P[B + 1] & 31];

	const float N00 = G00[0] * TX + G00[1] * TY;
	const float N10 = G10[0] * (TX - 1.0f) + G10[1] * TY;
	const float N01 = G01[0] * TX + G01[1] * (TY - 1.0f);
	const float N11 = G11[0] * (TX - 1.0f) + G11[1] * (TY - 1.0f);

	const float NX0 = N00 + U * (N10 - N00);
	const float NX1 = N01 + U * (N11 - N01);
	return NX0 + V * (NX1 - NX0);
}

float ExoNoise::FNoise::Noise3D(float X, float Y, float Z) const
{
	const float FX = std::floor(X);
	const float FY = std::floor(Y);
	const float FZ = std::floor(Z);
	const int32_t IX = static_cast<int32_t>(FX) & 255;
	const int32_t IY = static_cast<int32_t>(FY) & 255;
	const int32_t IZ = static_cast<int32_t>(FZ) & 255;
	const float TX = X - FX;
	const float TY = Y - FY;
	const float TZ = Z - FZ;
	const float U = Fade(TX);
	const float V = Fade(TY);
	const float W = Fade(TZ);

	const uint8_t* P = Perm;
	const int32_t A = static_cast<int32_t>(P[IX]) + IY;
	const int32_t AA = static_cast<int32_t>(P[A]) + IZ;
	const int32_t AB = static_cast<int32_t>(P[A + 1]) + IZ;
	const int32_t B = static_cast<int32_t>(P[IX + 1]) + IY;
	const int32_t BA = static_cast<int32_t>(P[B]) + IZ;
	const int32_t BB = static_cast<int32_t>(P[B + 1]) + IZ;

	const float N000 = Grad3(P[AA], TX, TY, TZ);
	const float N100 = Grad3(P[BA], TX - 1.0f, TY, TZ);
	const float N010 = Grad3(P[AB], TX, TY - 1.0f, TZ);
	const float N110 = Grad3(P[BB], TX - 1.0f, TY - 1.0f, TZ);
	const float N001 = Grad3(P[AA + 1], TX, TY, TZ - 1.0f);
	const float N101 = Grad3(P[BA + 1], TX - 1.0f, TY, TZ - 1.0f);
	const float N011 = Grad3(P[AB + 1], TX, TY - 1.0f, TZ - 1.0f);
	const float N111 = Grad3(P[BB + 1], TX - 1.0f, TY - 1.0f, TZ - 1.0f);

	const float X00 = N000 + U * (N100 - N000);
	const float X10 = N010 + U * (N110 - N010);
	const float X01 = N001 + U * (N101 - N001);
	const float X11 = N011 + U * (N111 - N011);
	const float Y0 = X00 + V * (X10 - X00);
	const float Y1 = X01 + V * (X11 - X01);
	return Y0 + W * (Y1 - Y0);
}

float ExoNoise::FNoise::Fbm2D(float X, float Y, int32_t Octaves, float Lacunarity, float Gain) const
{
	float Sum = 0.0f;
	float Amp = 1.0f;
	float Norm = 0.0f;
	for (int32_t I = 0; I < Octaves; ++I)
	{
		Sum += Amp * Noise2D(X, Y);
		Norm += Amp;
		const float NX = OctRotC * X - OctRotS * Y + OctOffX;
		const float NY = OctRotS * X + OctRotC * Y + OctOffY;
		X = NX * Lacunarity;
		Y = NY * Lacunarity;
		Amp *= Gain;
	}
	return (Norm > 0.0f) ? (Sum / Norm) : 0.0f;
}

float ExoNoise::FNoise::Fbm3D(float X, float Y, float Z, int32_t Octaves, float Lacunarity, float Gain) const
{
	float Sum = 0.0f;
	float Amp = 1.0f;
	float Norm = 0.0f;
	for (int32_t I = 0; I < Octaves; ++I)
	{
		Sum += Amp * Noise3D(X, Y, Z);
		Norm += Amp;
		const float NX = OctRotC * X - OctRotS * Y + OctOffX;
		const float NY = OctRotS * X + OctRotC * Y + OctOffY;
		const float NZ = Z * Lacunarity + OctOffZ;
		X = NX * Lacunarity;
		Y = NY * Lacunarity;
		Z = NZ;
		Amp *= Gain;
	}
	return (Norm > 0.0f) ? (Sum / Norm) : 0.0f;
}

float ExoNoise::FNoise::Ridged2D(float X, float Y, int32_t Octaves, float Lacunarity, float Gain, float WeightMul, float PostScale) const
{
	float Sum = 0.0f;
	float Amp = 1.0f;
	float Norm = 0.0f;
	float Weight = 1.0f;
	for (int32_t I = 0; I < Octaves; ++I)
	{
		float R = 1.0f - std::fabs(Noise2D(X, Y));
		R = (R < 0.0f) ? 0.0f : ((R > 1.0f) ? 1.0f : R);
		R = R * R;
		R *= Weight;
		Weight = R * WeightMul;
		if (Weight > 1.0f) { Weight = 1.0f; }
		Sum += R * Amp;
		Norm += Amp;
		const float NX = OctRotC * X - OctRotS * Y + OctOffX;
		const float NY = OctRotS * X + OctRotC * Y + OctOffY;
		X = NX * Lacunarity;
		Y = NY * Lacunarity;
		Amp *= Gain;
	}
	float Out = ((Norm > 0.0f) ? (Sum / Norm) : 0.0f) * PostScale;
	return (Out < 0.0f) ? 0.0f : ((Out > 1.0f) ? 1.0f : Out);
}

float ExoNoise::FNoise::Value3D(float X, float Y, float Z) const
{
	const float FX = std::floor(X);
	const float FY = std::floor(Y);
	const float FZ = std::floor(Z);
	const int32_t IX = static_cast<int32_t>(FX);
	const int32_t IY = static_cast<int32_t>(FY);
	const int32_t IZ = static_cast<int32_t>(FZ);
	const float TX = X - FX;
	const float TY = Y - FY;
	const float TZ = Z - FZ;
	const float U = Fade(TX);
	const float V = Fade(TY);
	const float W = Fade(TZ);

	const float C000 = ValueHash(IX, IY, IZ, ValueSalt);
	const float C100 = ValueHash(IX + 1, IY, IZ, ValueSalt);
	const float C010 = ValueHash(IX, IY + 1, IZ, ValueSalt);
	const float C110 = ValueHash(IX + 1, IY + 1, IZ, ValueSalt);
	const float C001 = ValueHash(IX, IY, IZ + 1, ValueSalt);
	const float C101 = ValueHash(IX + 1, IY, IZ + 1, ValueSalt);
	const float C011 = ValueHash(IX, IY + 1, IZ + 1, ValueSalt);
	const float C111 = ValueHash(IX + 1, IY + 1, IZ + 1, ValueSalt);

	const float X00 = C000 + U * (C100 - C000);
	const float X10 = C010 + U * (C110 - C010);
	const float X01 = C001 + U * (C101 - C001);
	const float X11 = C011 + U * (C111 - C011);
	const float Y0 = X00 + V * (X10 - X00);
	const float Y1 = X01 + V * (X11 - X01);
	return Y0 + W * (Y1 - Y0);
}
