#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "Core/ExoTypes.h"
#include "ExoHUD.generated.h"

class AExoPlayerController;
class AExoPlayerCharacter;
class AExoWorldManager;
class UExoChunkSubsystem;
class UVegetationSubsystem;
class UExoWaterSubsystem;
class UFont;

/**
 * Canvas HUD for ExoWorld (Stage 1 + Stage 2 vegetation).
 *
 * Everything is drawn procedurally in DrawHUD() with the engine fonts, so no UMG assets are required:
 *  - Crosshair (colour-coded by mining / axe target state) + mining progress bar or axe target name + HP bar.
 *  - Top-left info panel: seed/slot, position, biome, depth, chunk/LOD, mode (AXE/MINER), aim target,
 *    tool, wind, vegetation statistics, streaming timings, memory, fragments, ops, network + vegetation
 *    sync state, FPS, ping, debug view.
 *  - Bottom-left controls strip, bottom-center toast messages.
 *  - Pause/menu overlay (Esc) with the full controls list and console hints.
 *  - Debug overlays (F3) for every EExoDebugView using the chunk subsystem snapshot and DrawDebug* helpers,
 *    plus a top-right legend.
 *
 * The HUD only polls state; the controller, character and chunk subsystem remain the source of truth.
 */
UCLASS()
class EXOWORLD_API AExoHUD : public AHUD
{
	GENERATED_BODY()

public:
	AExoHUD();

	virtual void DrawHUD() override;

private:
	// ------------------------------------------------------------------ frame cache
	void RefreshCachedRefs();

	// ------------------------------------------------------------------ sections
	void DrawCrosshairAndMining();
	void DrawInfoPanel();
	void DrawGeneratingBanner();
	void DrawHelpPanel();
	void DrawToast();
	void DrawMenu();
	void DrawDebugOverlay();
	void DrawDebugLegend(float PanelX, float PanelY, float PanelW, const TArray<FString>& ExtraLines);

	// ------------------------------------------------------------------ debug views
	void DebugChunkBounds(bool bLodColoring);
	void DebugCollision();
	void DebugInstability();
	void DebugMaterialProbe();
	void DebugSdfProbe();
	void DebugOreProbe(TArray<FString>& OutLegendLines);
	void DebugVegetation(TArray<FString>& OutLegendLines);
	void DebugWater(TArray<FString>& OutLegendLines);

	// ------------------------------------------------------------------ primitives
	void DrawShadowedText(const FString& Text, float X, float Y, UFont* Font, float Scale, const FLinearColor& Color, bool bCenterX = false, bool bShadow = true);
	void DrawScreenLine(float X0, float Y0, float X1, float Y1, const FLinearColor& Color, float Thickness = 1.0f);
	void DrawPanel(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& Border, float BorderThickness = 1.0f);
	float MeasureTextWidth(const FString& Text, UFont* Font, float Scale);
	float MeasureTextHeight(const FString& Text, UFont* Font, float Scale);
	void WrapLines(const FString& Text, UFont* Font, float Scale, float MaxWidth, TArray<FString>& OutLines);
	bool ProjectToScreen(const FVector& WorldLocation, FVector2D& OutScreen) const;
	void DrawWorldLabel(const FVector& WorldLocation, const FString& Text, UFont* Font, float Scale, const FLinearColor& Color);
	/** Word-wrapped text block; returns the total height drawn. */
	float DrawWrappedText(const FString& Text, float X, float Y, float MaxWidth, UFont* Font, float Scale, const FLinearColor& Color, float LineSpacing);

	// Debug probes
	FVector ComputeProbePointCm(float MaxDistanceCm) const;
	FColor GetMaterialProbeColor(EExoMaterial Material, bool& bOutVisible) const;
	static FColor GetLODColor(int32 LOD);
	static FVector GetBoxLabelPoint(const FBox& Bounds);
	static float GetVerticalUpComponent(const FVector& V);

	// ------------------------------------------------------------------ cached references (valid during DrawHUD)
	UPROPERTY(Transient)
	TObjectPtr<AExoPlayerController> ExoPC;

	UPROPERTY(Transient)
	TObjectPtr<AExoPlayerCharacter> ExoChar;

	UPROPERTY(Transient)
	TObjectPtr<UExoChunkSubsystem> Subsystem;

	UPROPERTY(Transient)
	TObjectPtr<AExoWorldManager> Manager;

	UPROPERTY(Transient)
	TObjectPtr<UVegetationSubsystem> Veg;

	UPROPERTY(Transient)
	TObjectPtr<UExoWaterSubsystem> Water;

	// ------------------------------------------------------------------ state
	float UIScale = 1.0f;
	float SmoothedFPS = 0.0f;
	float AnimTime = 0.0f;
};
