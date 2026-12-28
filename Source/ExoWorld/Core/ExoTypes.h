#pragma once

#include "CoreMinimal.h"
#include "ExoTypes.generated.h"

/**
 * Shared, dependency-free types for the ExoWorld simulation.
 * Units: Unreal centimetres and seconds unless a field explicitly says otherwise.
 */

namespace ExoWorldConst
{
	/** SDF storage scale. int16 samples cover roughly +/- 125 metres, far more than one chunk needs. */
	constexpr float SdfUnitsPerMeter = 256.0f;
	constexpr float SdfUnitsPerCm = SdfUnitsPerMeter / 100.0f;
	constexpr int32 MaxAbsSdf = 30000;

	constexpr int32 DefaultChunkCells = 32;
	constexpr float DefaultVoxelSizeCm = 100.0f;
	constexpr int32 MinChunkY = -2;
	constexpr int32 MaxChunkY = 3;

	/** Sample grid side = Cells + 3 (one ghost sample on every side). */
	constexpr int32 GhostSamples = 1;
}

/** Material palette. Values are persisted in saves and replicated, never reorder existing entries. */
UENUM(BlueprintType)
enum class EExoMaterial : uint8
{
	Air = 0,
	Soil = 1,
	Sand = 2,
	Stone = 3,
	Iron = 4,
	Copper = 5,
	Gold = 6,
	Silver = 7,
	Uranium = 8,
	Cobalt = 9,
	Philonite = 10,
	Count = 11
};

UENUM(BlueprintType)
enum class EExoMaterialType : uint8
{
	None,
	Soil,
	Sand,
	Rock,
	Ore,
	Crystal
};

UENUM(BlueprintType)
enum class EExoOreForm : uint8
{
	None,
	Pod,
	Vein,
	Disseminated,
	CrystalGeode
};

/**
 * Mining tool / terrain op profile. Values are persisted in saves (uint8 Profile byte) and
 * replicated; never reorder existing entries. Profiles 0..2 are subtractive mining tools reserved
 * for client requests; 4..5 are additive soil fill shapes, host-authoritative only (never accepted
 * from remote mining requests). Value 3 is intentionally left unused.
 */
UENUM(BlueprintType)
enum class EExoDigProfile : uint8
{
	Sphere = 0,
	Capsule = 1,
	Directional = 2,
	FillSphere = 4,
	FillCapsule = 5
};

UENUM(BlueprintType)
enum class EExoQualityPreset : uint8
{
	Low = 0,
	Medium = 1,
	High = 2,
	Ultra = 3
};

UENUM(BlueprintType)
enum class EExoDebugView : uint8
{
	Off = 0,
	ChunkBounds = 1,
	LOD = 2,
	MaterialProbe = 3,
	SdfProbe = 4,
	Collision = 5,
	Instability = 6,
	OreProbe = 7,
	Vegetation = 8,
	Water = 9
};

/**
 * A single authoritative world edit. This is the compact unit that is persisted,
 * replicated and replayed. All lengths are in centimetres.
 */
USTRUCT()
struct FExoDigOp
{
	GENERATED_BODY()

	/** Centre of the tool shape in world space. */
	UPROPERTY()
	FVector_NetQuantize Center = FVector::ZeroVector;

	/** Forward axis for Capsule / Directional shapes. Unit length. */
	UPROPERTY()
	FVector_NetQuantizeNormal Axis = FVector(0.0, 0.0, -1.0);

	/** Radius of the carved volume in cm. */
	UPROPERTY()
	float RadiusCm = 100.0f;

	/** Total length of the capsule / directional shape in cm (ignored for Sphere). */
	UPROPERTY()
	float LengthCm = 0.0f;

	UPROPERTY()
	uint8 Profile = 0;

	/** Deterministic seed used for cosmetic fragments. */
	UPROPERTY()
	uint8 Seed = 0;

	/** Monotonic server sequence number. Zero means "assign later". */
	UPROPERTY()
	uint32 Sequence = 0;

	/** True when the operation came from a stability collapse rather than a tool. */
	UPROPERTY()
	bool bCollapse = false;

	/** Decodes the raw persisted/replicated byte; unknown values fall back to the safe Sphere dig. */
	EExoDigProfile GetProfile() const
	{
		switch (Profile)
		{
		case static_cast<uint8>(EExoDigProfile::Sphere): return EExoDigProfile::Sphere;
		case static_cast<uint8>(EExoDigProfile::Capsule): return EExoDigProfile::Capsule;
		case static_cast<uint8>(EExoDigProfile::Directional): return EExoDigProfile::Directional;
		case static_cast<uint8>(EExoDigProfile::FillSphere): return EExoDigProfile::FillSphere;
		case static_cast<uint8>(EExoDigProfile::FillCapsule): return EExoDigProfile::FillCapsule;
		default: return EExoDigProfile::Sphere;
		}
	}

	/** True for additive fill profiles (FillSphere / FillCapsule). */
	bool IsFillProfile() const
	{
		const EExoDigProfile P = GetProfile();
		return P == EExoDigProfile::FillSphere || P == EExoDigProfile::FillCapsule;
	}
};

/** Stable 63-bit chunk key from signed chunk coordinates. */
struct FExoChunkKey
{
	static constexpr int32 Bits = 21;
	static constexpr int64 Mask = (int64(1) << Bits) - 1;

	static int64 Pack(const FIntVector& C)
	{
		return ((int64(C.X) & Mask) << (Bits * 2)) | ((int64(C.Y) & Mask) << Bits) | (int64(C.Z) & Mask);
	}

	static FIntVector Unpack(int64 Key)
	{
		auto SignExtend = [](int64 Value) -> int32
		{
			Value &= Mask;
			if (Value & (int64(1) << (Bits - 1)))
			{
				Value |= ~Mask;
			}
			return static_cast<int32>(Value);
		};
		return FIntVector(SignExtend(Key >> (Bits * 2)), SignExtend(Key >> Bits), SignExtend(Key));
	}
};

namespace ExoSdf
{
	FORCEINLINE int16 MetersToUnits(float Meters)
	{
		return static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Meters * ExoWorldConst::SdfUnitsPerMeter), -ExoWorldConst::MaxAbsSdf, ExoWorldConst::MaxAbsSdf));
	}

	FORCEINLINE int16 CmToUnits(float Cm)
	{
		return static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Cm * ExoWorldConst::SdfUnitsPerCm), -ExoWorldConst::MaxAbsSdf, ExoWorldConst::MaxAbsSdf));
	}

	FORCEINLINE float UnitsToMeters(int16 Units)
	{
		return static_cast<float>(Units) / ExoWorldConst::SdfUnitsPerMeter;
	}

	FORCEINLINE float UnitsToCm(int16 Units)
	{
		return static_cast<float>(Units) / ExoWorldConst::SdfUnitsPerCm;
	}
}
