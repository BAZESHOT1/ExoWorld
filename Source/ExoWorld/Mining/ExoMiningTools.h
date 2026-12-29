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
 * Tool 0 = Sphere borer (tool_borer), 1 = Wide bore (tool_widebore), 2 = Tunnel capsule (tool_tunnel),
 * 3 = Directional drill (tool_directional), 4 = Pickaxe (tool_pickaxe; slower than drills, small radius).
 * Indices 0..3 are the crafted drills; index 4 is the basic hand pickaxe from the starting kit.
 */
class EXOWORLD_API FExoMiningTools
{
public:
	/** Tool spec indices (stable input / inventory mapping contract, Stage 5.1). */
	static constexpr int32 PulseBorerToolIndex = 0;
	static constexpr int32 WideBoreToolIndex = 1;
	static constexpr int32 TunnelCutterToolIndex = 2;
	static constexpr int32 DirectionalDrillToolIndex = 3;
	static constexpr int32 PickaxeToolIndex = 4;
	static constexpr int32 NumToolSpecs = 5;

	static int32 NumTools();
	static const FExoToolSpec& Get(int32 ToolIndex);
	static FString GetName(int32 ToolIndex);

	/** Inventory item id backing a tool spec ("tool_borer" / "tool_widebore" / "tool_tunnel" / "tool_directional" / "tool_pickaxe"); nullptr for an invalid index. */
	static const TCHAR* ItemIdForTool(int32 ToolIndex);

	/** Tool spec index for an inventory item id; INDEX_NONE when the item is not a mining tool. */
	static int32 ToolIndexForItem(FName ItemId);

	/** Creates the dig op centered so that most of the shape lies inside the surface. */
	static FExoDigOp MakeDigOp(int32 ToolIndex, const FVector& HitPointCm, const FVector& SurfaceNormal, uint8 Seed, uint32 Sequence);

	/** Seconds of continuous mining required for one dig at the given material with the tool. */
	static float ComputeMiningTimeSeconds(EExoMaterial Material, int32 ToolIndex);

	/** Clamps a client-supplied op to the parameters allowed for the tool (anti-cheat / validation). */
	static bool SanitizeClientDigOp(const FExoDigOp& InOp, const FVector& EyeLocationCm, float MaxRangeCm, int32 ToolIndex, FExoDigOp& OutOp, FString* OutError = nullptr);
};
