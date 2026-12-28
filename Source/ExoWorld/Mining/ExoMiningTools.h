#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"

/** Parameters of one selectable mining tool profile. */
struct FExoToolSpec
{
	int32 Index = 0;
	FString Name;
	FString Description;
	EExoDigProfile Profile = EExoDigProfile::Sphere;
	float RadiusCm = 90.0f;
	float LengthCm = 0.0f;
	/** Multiplies mining speed. */
	float Power = 1.0f;
	/** Minimum seconds between confirmed digs with this tool. */
	float CooldownSeconds = 0.35f;
};

/**
 * Pure helper for tool definitions and turning a surface hit into an authoritative dig shape.
 * Tool 0 = Sphere borer, 1 = Wide bore, 2 = Tunnel capsule, 3 = Directional drill.
 */
class EXOWORLD_API FExoMiningTools
{
public:
	static int32 NumTools();
	static const FExoToolSpec& Get(int32 ToolIndex);
	static FString GetName(int32 ToolIndex);

	/** Creates the dig op centered so that most of the shape lies inside the surface. */
	static FExoDigOp MakeDigOp(int32 ToolIndex, const FVector& HitPointCm, const FVector& SurfaceNormal, uint8 Seed, uint32 Sequence);

	/** Seconds of continuous mining required for one dig at the given material with the tool. */
	static float ComputeMiningTimeSeconds(EExoMaterial Material, int32 ToolIndex);

	/** Clamps a client-supplied op to the parameters allowed for the tool (anti-cheat / validation). */
	static bool SanitizeClientDigOp(const FExoDigOp& InOp, const FVector& EyeLocationCm, float MaxRangeCm, int32 ToolIndex, FExoDigOp& OutOp, FString* OutError = nullptr);
};
