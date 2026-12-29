#include "Mining/ExoMiningTools.h"
#include "Geology/ExoMaterialRegistry.h"

namespace
{
	/** Returned for materials that cannot be mined at all. Large enough to be treated as "never". */
	constexpr float GUnmineableSeconds = 1.0e9f;

	/** Client ops may overshoot the tool radius/length by this fraction before being rejected. */
	constexpr float GRadiusTolerance = 1.06f;
	constexpr float GLengthTolerance = 1.08f;

	/**
	 * Tool table. Index order is part of the input / save contract (CycleTool walks it).
	 *  0 Pulse Borer      : starter sphere, quick cooldown
	 *  1 Wide Bore        : large sphere, more power, slow cooldown, destabilises weak roofs
	 *  2 Tunnel Cutter    : capsule along the dig axis, best mining power
	 *  3 Directional Drill: narrow, deep directional bore
	 *  4 Pickaxe          : Stage 5.1 basic mining tool (radius 110 cm, Power 0.625 = 1.6x the base mining time)
	 */
	const FExoToolSpec* GetSpecs()
	{
		static const FExoToolSpec Specs[] =
		{
			{
				0, TEXT("Pulse Borer"),
				TEXT("Compact pulse borer. Balanced sphere carve for precise prospecting and steady mining."),
				EExoDigProfile::Sphere, 90.0f, 0.0f, 1.0f, 0.32f
			},
			{
				1, TEXT("Wide Bore"),
				TEXT("Wide-bore emitter. Big sphere with more power; weak roofs and sand give way quickly."),
				EExoDigProfile::Sphere, 135.0f, 0.0f, 1.3f, 0.55f
			},
			{
				2, TEXT("Tunnel Cutter"),
				TEXT("Capsule cutter that drives a straight tunnel along the dig direction. Highest power."),
				EExoDigProfile::Capsule, 82.0f, 220.0f, 1.6f, 0.55f
			},
			{
				3, TEXT("Directional Drill"),
				TEXT("Focused directional drill that reaches deep into a rock face with little collateral."),
				EExoDigProfile::Directional, 75.0f, 260.0f, 1.45f, 0.5f
			},
			{
				4, TEXT("Pickaxe"),
				TEXT("Basic hand pick. Small sphere carve; 1.6x slower than the base mining time and far slower than powered drills."),
				EExoDigProfile::Sphere, 110.0f, 0.0f, 0.625f, 0.35f
			}
		};
		return Specs;
	}

	constexpr int32 GNumToolSpecs = FExoMiningTools::NumToolSpecs;

	/** Inventory item ids parallel to the spec table (indices 0..4). */
	const TCHAR* const GToolItemIds[GNumToolSpecs] =
	{
		TEXT("tool_borer"),
		TEXT("tool_widebore"),
		TEXT("tool_tunnel"),
		TEXT("tool_directional"),
		TEXT("tool_pickaxe")
	};

	FORCEINLINE bool IsFiniteVector(const FVector& V)
	{
		return FMath::IsFinite(V.X) && FMath::IsFinite(V.Y) && FMath::IsFinite(V.Z);
	}

	FORCEINLINE bool Reject(FString* OutError, FExoDigOp& OutOp, const TCHAR* Message)
	{
		if (OutError)
		{
			*OutError = Message;
		}
		OutOp = FExoDigOp();
		return false;
	}
}

int32 FExoMiningTools::NumTools()
{
	return GNumToolSpecs;
}

const FExoToolSpec& FExoMiningTools::Get(int32 ToolIndex)
{
	const FExoToolSpec* Specs = GetSpecs();
	int32 Index = ToolIndex;
	if (Index < 0 || Index >= GNumToolSpecs)
	{
		// Unknown indices fall back deterministically to the starter tool; callers validate with NumTools().
		Index = 0;
	}
	return Specs[Index];
}

FString FExoMiningTools::GetName(int32 ToolIndex)
{
	return Get(ToolIndex).Name;
}

const TCHAR* FExoMiningTools::ItemIdForTool(int32 ToolIndex)
{
	if (ToolIndex < 0 || ToolIndex >= GNumToolSpecs)
	{
		return nullptr;
	}
	return GToolItemIds[ToolIndex];
}

int32 FExoMiningTools::ToolIndexForItem(FName ItemId)
{
	if (ItemId.IsNone())
	{
		return INDEX_NONE;
	}
	for (int32 Index = 0; Index < GNumToolSpecs; ++Index)
	{
		if (ItemId == FName(GToolItemIds[Index]))
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

FExoDigOp FExoMiningTools::MakeDigOp(int32 ToolIndex, const FVector& HitPointCm, const FVector& SurfaceNormal, uint8 Seed, uint32 Sequence)
{
	const FExoToolSpec& Spec = Get(ToolIndex);

	// Axis points from the surface into the solid. Invalid / zero normals fall back to straight down.
	FVector Axis(0.0, 0.0, -1.0);
	FVector Normal = SurfaceNormal;
	if (IsFiniteVector(Normal) && !Normal.IsNearlyZero(1.0e-4))
	{
		Normal.Normalize();
		Axis = -Normal;
	}

	FVector Center = HitPointCm;
	switch (Spec.Profile)
	{
	case EExoDigProfile::Capsule:
		// Shift along the axis so the front lobe starts at the hit point and most of the capsule is buried.
		Center = HitPointCm + Axis * (Spec.LengthCm * 0.35f);
		break;
	case EExoDigProfile::Directional:
		// Lead with the nose: only half a radius of the shape protrudes in front of the hit point.
		Center = HitPointCm + Axis * (Spec.RadiusCm * 0.5f);
		break;
	case EExoDigProfile::Sphere:
	default:
		Center = HitPointCm;
		break;
	}

	FExoDigOp Op;
	Op.Center = FVector_NetQuantize(Center);
	Op.Axis = FVector_NetQuantizeNormal(Axis);
	Op.RadiusCm = Spec.RadiusCm;
	Op.LengthCm = Spec.LengthCm;
	Op.Profile = static_cast<uint8>(Spec.Profile);
	Op.Seed = Seed;
	Op.Sequence = Sequence;
	Op.bCollapse = false;
	return Op;
}

float FExoMiningTools::ComputeMiningTimeSeconds(EExoMaterial Material, int32 ToolIndex)
{
	if (Material == EExoMaterial::Air || Material == EExoMaterial::Count)
	{
		return GUnmineableSeconds;
	}

	const FExoMaterialDef& Def = FExoMaterialRegistry::Get(Material);
	if (!Def.Mining.bMineable || !FExoMaterialRegistry::IsMineable(Material))
	{
		return GUnmineableSeconds;
	}

	const float RawTime = Def.Mining.MiningTimeSeconds;
	if (!FMath::IsFinite(RawTime) || RawTime < 0.0f)
	{
		return GUnmineableSeconds;
	}

	const float Power = FMath::Max(Get(ToolIndex).Power, 0.1f);
	return RawTime / Power;
}

bool FExoMiningTools::SanitizeClientDigOp(const FExoDigOp& InOp, const FVector& EyeLocationCm, float MaxRangeCm, int32 ToolIndex, FExoDigOp& OutOp, FString* OutError)
{
	if (ToolIndex < 0 || ToolIndex >= GNumToolSpecs)
	{
		return Reject(OutError, OutOp, TEXT("Invalid tool selection."));
	}
	const FExoToolSpec& Spec = Get(ToolIndex);

	if (!IsFiniteVector(EyeLocationCm) || !FMath::IsFinite(MaxRangeCm))
	{
		return Reject(OutError, OutOp, TEXT("Invalid eye location or range."));
	}

	if (!IsFiniteVector(InOp.Center))
	{
		return Reject(OutError, OutOp, TEXT("Dig center is not finite."));
	}
	if (!IsFiniteVector(InOp.Axis))
	{
		return Reject(OutError, OutOp, TEXT("Dig axis is not finite."));
	}
	if (!FMath::IsFinite(InOp.RadiusCm) || InOp.RadiusCm <= 0.0f)
	{
		return Reject(OutError, OutOp, TEXT("Dig radius is invalid."));
	}
	if (!FMath::IsFinite(InOp.LengthCm) || InOp.LengthCm < 0.0f)
	{
		return Reject(OutError, OutOp, TEXT("Dig length is invalid."));
	}

	// Additive fill profiles are host-authoritative building ops; never accept them from a client
	// mining request, regardless of the selected tool.
	if (InOp.IsFillProfile() || InOp.Profile > static_cast<uint8>(EExoDigProfile::Directional))
	{
		return Reject(OutError, OutOp, TEXT("Fill profiles are not allowed in mining requests."));
	}

	// Shape profile must match the selected tool exactly (raw byte, so out-of-range profiles are rejected).
	const uint8 ExpectedProfile = static_cast<uint8>(Spec.Profile);
	if (InOp.Profile != ExpectedProfile || InOp.GetProfile() != Spec.Profile)
	{
		return Reject(OutError, OutOp, TEXT("Dig profile does not match the selected tool."));
	}

	// Radius: small deviations within tolerance are accepted, anything beyond is rejected; the
	// authoritative shape always uses the server-side spec so a client cannot shrink or grow it.
	if (InOp.RadiusCm > Spec.RadiusCm * GRadiusTolerance)
	{
		return Reject(OutError, OutOp, TEXT("Dig radius exceeds the tool radius."));
	}

	if (Spec.Profile == EExoDigProfile::Sphere)
	{
		if (InOp.LengthCm > 1.0f)
		{
			return Reject(OutError, OutOp, TEXT("Sphere tools do not use a length."));
		}
	}
	else
	{
		if (InOp.LengthCm <= 0.0f)
		{
			return Reject(OutError, OutOp, TEXT("Dig length is missing."));
		}
		if (InOp.LengthCm > Spec.LengthCm * GLengthTolerance)
		{
			return Reject(OutError, OutOp, TEXT("Dig length exceeds the tool length."));
		}
	}

	// Axis: reject zero / degenerate vectors, otherwise normalise (FVector_NetQuantizeNormal also enforces bounds).
	if (InOp.Axis.SizeSquared() < 0.25)
	{
		return Reject(OutError, OutOp, TEXT("Dig axis is degenerate."));
	}
	FVector Axis = InOp.Axis;
	Axis.Normalize();

	// Range: the shape centre must lie within interaction range plus one tool radius of the eye.
	const FVector Center = InOp.Center;
	const double RangeLimit = static_cast<double>(FMath::Max(MaxRangeCm, 0.0f)) + static_cast<double>(Spec.RadiusCm);
	if (FVector::DistSquared(Center, EyeLocationCm) > RangeLimit * RangeLimit)
	{
		return Reject(OutError, OutOp, TEXT("Dig center is out of range."));
	}

	// Emit the canonical, server-authored shape. Seed / Sequence are preserved for determinism.
	FExoDigOp Clean;
	Clean.Center = FVector_NetQuantize(Center);
	Clean.Axis = FVector_NetQuantizeNormal(Axis);
	Clean.RadiusCm = Spec.RadiusCm;
	Clean.LengthCm = (Spec.Profile == EExoDigProfile::Sphere) ? 0.0f : Spec.LengthCm;
	Clean.Profile = ExpectedProfile;
	Clean.Seed = InOp.Seed;
	Clean.Sequence = InOp.Sequence;
	// Client-supplied ops are never collapses; collapse ops are authored by the server solver only.
	Clean.bCollapse = false;

	OutOp = Clean;
	if (OutError)
	{
		OutError->Reset();
	}
	return true;
}
