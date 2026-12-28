#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "ExoMaterialTypes.generated.h"

/** Mechanical / physical properties. SI units are documented in the field names. */
USTRUCT(BlueprintType)
struct FExoMaterialPhysicalDef
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float DensityKgM3 = 2600.0f;

	/** Mohs-like hardness used for mining speed and tool wear. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float Hardness = 5.0f;

	/** Relative resistance to fracture (0..2). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float Toughness = 1.0f;

	/** Unconfined compressive strength in MPa. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float StrengthMPa = 60.0f;

	/** Mass of one cubic metre in kg (derived from density, explicit for fragment physics). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float MassPerCubicMeterKg = 2600.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float Friction = 0.75f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float Restitution = 0.04f;

	/** Maximum unsupported horizontal roof span in metres before local collapse. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float SupportSpanMeters = 4.5f;

	/** Maximum unsupported overhang depth in metres. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	float CohesionMeters = 2.5f;
};

USTRUCT(BlueprintType)
struct FExoMaterialMiningDef
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	bool bMineable = true;

	/** Baseline seconds to remove a 1 m sphere at tool power 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	float MiningTimeSeconds = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	float ToolWear = 1.0f;

	/** Multiplier for visual debris size. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	float FragmentScale = 1.0f;

	/** Number of pooled physical fragments released by a standard dig. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	int32 FragmentsPerDig = 2;

	/** Temporary impact sound asset key (audio stage is a later milestone). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	FName ImpactSound = TEXT("Impact_Stone");
};

USTRUCT(BlueprintType)
struct FExoMaterialRenderDef
{
	GENERATED_BODY()

	/** Key matched by the material instance / texture folder, e.g. "stone". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	FName AssetKey = TEXT("stone");

	/** Tint multiplied over the sampled base colour texture. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	FLinearColor Tint = FLinearColor::White;

	/** World size in cm of one texture tile (triplanar). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	float TextureScaleCm = 320.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	float NormalStrength = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	float RoughnessScale = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	float MetallicScale = 1.0f;

	/** Macro colour variation amplitude (0..1). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	float MacroVariation = 0.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	FLinearColor EmissiveColor = FLinearColor::Black;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	float EmissiveStrength = 0.0f;
};

/** Geological placement parameters. Depths are positive metres below the local surface. */
USTRUCT(BlueprintType)
struct FExoOreGeologyDef
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	EExoOreForm Form = EExoOreForm::None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	EExoMaterial HostRock = EExoMaterial::Stone;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float MinDepthMeters = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float MaxDepthMeters = 64.0f;

	/** Probability that a 24 m prospect cell contains this ore type when depth permits. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float Probability = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float DepositRadiusMinMeters = 0.8f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float DepositRadiusMaxMeters = 2.4f;

	/** Ore purity / volume fraction inside a deposit (0..1). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float Concentration = 0.6f;

	/** Density of small satellite inclusions around the main deposit. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float InclusionDensity = 0.4f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float VeinLengthMinMeters = 6.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float VeinLengthMaxMeters = 14.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float VeinThicknessMeters = 0.85f;

	/** A second, rarer form blended into the main form (for example disseminated pods inside a vein field). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	EExoOreForm SecondaryForm = EExoOreForm::None;

	/** Relative strength of the secondary form (0..1). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Geology")
	float SecondaryWeight = 0.25f;
};

/** Complete description of one material. Data Assets override the built-in defaults. */
USTRUCT(BlueprintType)
struct FExoMaterialDef
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Identity")
	EExoMaterial Id = EExoMaterial::Stone;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Identity")
	FString Key = TEXT("stone");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Identity")
	FString DisplayName = TEXT("Stone");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Identity")
	FString Description;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Identity")
	EExoMaterialType Type = EExoMaterialType::Rock;

	/** Native debug / UI colour. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Identity")
	FLinearColor Color = FLinearColor(0.5f, 0.5f, 0.5f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physical")
	FExoMaterialPhysicalDef Physical;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mining")
	FExoMaterialMiningDef Mining;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	FExoMaterialRenderDef Render;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ore")
	FExoOreGeologyDef Ore;
};
