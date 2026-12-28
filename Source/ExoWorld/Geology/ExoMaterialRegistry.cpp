#include "Geology/ExoMaterialRegistry.h"
#include "Geology/ExoMaterialDataAsset.h"
#include "Geology/ExoGeologyInternal.h"
#include "Core/ExoLog.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

// =====================================================================================================================
// Registry state
//
// All active data lives in function-local static storage created on first use (thread-safe magic statics).
// Overrides are written on the game thread before world jobs start; Get() stays lock-free for workers:
// the per-entry atomic flag is stored with release semantics *after* the payload is written and cleared
// *before* it is rewritten, so a reader that observes the flag also observes the complete definition.
// =====================================================================================================================

namespace
{
	constexpr int32 kRegNumMaterials = static_cast<int32>(EExoMaterial::Count);

	const TCHAR* const kRegCanonicalKeys[kRegNumMaterials] =
	{
		TEXT("air"),
		TEXT("soil"),
		TEXT("sand"),
		TEXT("stone"),
		TEXT("iron"),
		TEXT("copper"),
		TEXT("gold"),
		TEXT("silver"),
		TEXT("uranium"),
		TEXT("cobalt"),
		TEXT("philonite")
	};

	const TCHAR* const kRegDisplayNames[kRegNumMaterials] =
	{
		TEXT("Air"),
		TEXT("Soil"),
		TEXT("Sand"),
		TEXT("Stone"),
		TEXT("Iron"),
		TEXT("Copper"),
		TEXT("Gold"),
		TEXT("Silver"),
		TEXT("Uranium"),
		TEXT("Cobalt"),
		TEXT("Philonite")
	};

	const TCHAR* const kRegEnumNames[kRegNumMaterials] =
	{
		TEXT("Air"),
		TEXT("Soil"),
		TEXT("Sand"),
		TEXT("Stone"),
		TEXT("Iron"),
		TEXT("Copper"),
		TEXT("Gold"),
		TEXT("Silver"),
		TEXT("Uranium"),
		TEXT("Cobalt"),
		TEXT("Philonite")
	};

	FORCEINLINE int32 RegToIndex(EExoMaterial Id)
	{
		const int32 Index = static_cast<int32>(Id);
		return (Index >= 0 && Index < kRegNumMaterials) ? Index : 0;
	}

	FORCEINLINE const TCHAR* RegEnumName(EExoMaterial Id)
	{
		return kRegEnumNames[RegToIndex(Id)];
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Built-in definitions
	// -----------------------------------------------------------------------------------------------------------------

	void RegSetIdentity(FExoMaterialDef& D, EExoMaterial Id, EExoMaterialType Type, FLinearColor Color, const TCHAR* Description)
	{
		const int32 Index = RegToIndex(Id);
		D.Id = Id;
		D.Key = kRegCanonicalKeys[Index];
		D.DisplayName = kRegDisplayNames[Index];
		D.Description = Description;
		D.Type = Type;
		D.Color = Color;
	}

	void RegSetPhysical(FExoMaterialDef& D, float DensityKgM3, float Hardness, float Toughness, float StrengthMPa, float Friction, float Restitution, float SupportSpanMeters, float CohesionMeters)
	{
		FExoMaterialPhysicalDef& P = D.Physical;
		P.DensityKgM3 = DensityKgM3;
		P.Hardness = Hardness;
		P.Toughness = Toughness;
		P.StrengthMPa = StrengthMPa;
		P.MassPerCubicMeterKg = DensityKgM3;
		P.Friction = Friction;
		P.Restitution = Restitution;
		P.SupportSpanMeters = SupportSpanMeters;
		P.CohesionMeters = CohesionMeters;
	}

	void RegSetMining(FExoMaterialDef& D, bool bMineable, float MiningTimeSeconds, float ToolWear, float FragmentScale, int32 FragmentsPerDig, const TCHAR* ImpactSound)
	{
		FExoMaterialMiningDef& M = D.Mining;
		M.bMineable = bMineable;
		M.MiningTimeSeconds = MiningTimeSeconds;
		M.ToolWear = ToolWear;
		M.FragmentScale = FragmentScale;
		M.FragmentsPerDig = FragmentsPerDig;
		M.ImpactSound = FName(ImpactSound);
	}

	void RegSetRender(FExoMaterialDef& D, FLinearColor Tint, float TextureScaleCm, float NormalStrength, float RoughnessScale, float MetallicScale, float MacroVariation, FLinearColor EmissiveColor, float EmissiveStrength)
	{
		FExoMaterialRenderDef& R = D.Render;
		R.AssetKey = FName(*D.Key);
		R.Tint = Tint;
		R.TextureScaleCm = TextureScaleCm;
		R.NormalStrength = NormalStrength;
		R.RoughnessScale = RoughnessScale;
		R.MetallicScale = MetallicScale;
		R.MacroVariation = MacroVariation;
		R.EmissiveColor = EmissiveColor;
		R.EmissiveStrength = EmissiveStrength;
	}

	void RegSetOre(
		FExoMaterialDef& D,
		EExoOreForm Form,
		float MinDepthMeters,
		float MaxDepthMeters,
		float Probability,
		float RadiusMinMeters,
		float RadiusMaxMeters,
		float Concentration,
		float InclusionDensity,
		float VeinLengthMinMeters,
		float VeinLengthMaxMeters,
		float VeinThicknessMeters,
		EExoOreForm SecondaryForm,
		float SecondaryWeight,
		EExoMaterial HostRock = EExoMaterial::Stone)
	{
		FExoOreGeologyDef& O = D.Ore;
		O.Form = Form;
		O.HostRock = HostRock;
		O.MinDepthMeters = MinDepthMeters;
		O.MaxDepthMeters = MaxDepthMeters;
		O.Probability = Probability;
		O.DepositRadiusMinMeters = RadiusMinMeters;
		O.DepositRadiusMaxMeters = RadiusMaxMeters;
		O.Concentration = Concentration;
		O.InclusionDensity = InclusionDensity;
		O.VeinLengthMinMeters = VeinLengthMinMeters;
		O.VeinLengthMaxMeters = VeinLengthMaxMeters;
		O.VeinThicknessMeters = VeinThicknessMeters;
		O.SecondaryForm = SecondaryForm;
		O.SecondaryWeight = SecondaryWeight;
	}

	void RegBuildDefaults(FExoMaterialDef (&Out)[kRegNumMaterials])
	{
		// ---- Air ----------------------------------------------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Air)];
			RegSetIdentity(D, EExoMaterial::Air, EExoMaterialType::None, FLinearColor(0.0f, 0.0f, 0.0f, 0.0f), TEXT("Empty space."));
			RegSetPhysical(D, 1.2f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
			RegSetMining(D, false, 0.0f, 0.0f, 0.0f, 0, TEXT("Impact_Air"));
			RegSetRender(D, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), 100.0f, 0.0f, 1.0f, 0.0f, 0.0f, FLinearColor::Black, 0.0f);
		}

		// ---- Soil ---------------------------------------------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Soil)];
			RegSetIdentity(D, EExoMaterial::Soil, EExoMaterialType::Soil, FLinearColor(0.24f, 0.15f, 0.08f, 1.0f),
				TEXT("Loose dark topsoil. Easy to dig, but roofs and overhangs collapse at short spans."));
			RegSetPhysical(D, 1500.0f, 1.5f, 0.35f, 0.4f, 0.86f, 0.02f, 2.4f, 0.6f);
			RegSetMining(D, true, 0.45f, 0.35f, 0.75f, 3, TEXT("Impact_Soil"));
			RegSetRender(D, FLinearColor(0.30f, 0.19f, 0.09f, 1.0f), 220.0f, 0.6f, 1.15f, 0.0f, 0.30f, FLinearColor::Black, 0.0f);
		}

		// ---- Sand ---------------------------------------------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Sand)];
			RegSetIdentity(D, EExoMaterial::Sand, EExoMaterialType::Sand, FLinearColor(0.76f, 0.64f, 0.42f, 1.0f),
				TEXT("Dry granular sand. Fast to scoop out, almost no cohesion when left unsupported."));
			RegSetPhysical(D, 1600.0f, 1.2f, 0.15f, 0.08f, 0.65f, 0.01f, 1.6f, 0.35f);
			RegSetMining(D, true, 0.30f, 0.20f, 0.60f, 4, TEXT("Impact_Sand"));
			RegSetRender(D, FLinearColor(0.72f, 0.60f, 0.38f, 1.0f), 160.0f, 0.45f, 1.25f, 0.0f, 0.28f, FLinearColor::Black, 0.0f);
		}

		// ---- Stone --------------------------------------------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Stone)];
			RegSetIdentity(D, EExoMaterial::Stone, EExoMaterialType::Rock, FLinearColor(0.46f, 0.47f, 0.49f, 1.0f),
				TEXT("Competent grey bedrock. The default host rock for all ore deposits."));
			RegSetPhysical(D, 2600.0f, 5.0f, 1.0f, 70.0f, 0.78f, 0.04f, 4.8f, 2.6f);
			RegSetMining(D, true, 1.90f, 1.0f, 1.0f, 3, TEXT("Impact_Stone"));
			RegSetRender(D, FLinearColor(0.44f, 0.45f, 0.47f, 1.0f), 320.0f, 1.0f, 1.0f, 0.0f, 0.22f, FLinearColor::Black, 0.0f);
		}

		// ---- Iron (shallow, common pods with disseminated satellites) ------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Iron)];
			RegSetIdentity(D, EExoMaterial::Iron, EExoMaterialType::Ore, FLinearColor(0.76f, 0.34f, 0.12f, 1.0f),
				TEXT("Rust-orange iron ore. Common in shallow pods and the usual first metal find."));
			RegSetPhysical(D, 4300.0f, 5.9f, 1.15f, 95.0f, 0.80f, 0.05f, 5.0f, 2.8f);
			RegSetMining(D, true, 2.20f, 1.25f, 0.95f, 3, TEXT("Impact_Iron"));
			RegSetRender(D, FLinearColor(0.70f, 0.30f, 0.11f, 1.0f), 240.0f, 1.15f, 0.95f, 0.65f, 0.26f, FLinearColor::Black, 0.0f);
			RegSetOre(D, EExoOreForm::Pod, /*Min*/ 3.0f, /*Max*/ 55.0f, /*Prob*/ 0.55f, /*RMin*/ 1.4f, /*RMax*/ 2.8f,
				/*Conc*/ 0.55f, /*Incl*/ 0.65f, /*VeinLen*/ 6.0f, 14.0f, /*Thick*/ 1.10f, EExoOreForm::Disseminated, 0.35f);
		}

		// ---- Copper (mid-shallow veins with disseminated satellites) ------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Copper)];
			RegSetIdentity(D, EExoMaterial::Copper, EExoMaterialType::Ore, FLinearColor(0.13f, 0.64f, 0.50f, 1.0f),
				TEXT("Teal-green copper ore, carried by tilted tubular veins and their disseminated halo."));
			RegSetPhysical(D, 4100.0f, 5.7f, 1.20f, 88.0f, 0.78f, 0.06f, 5.1f, 2.9f);
			RegSetMining(D, true, 2.40f, 1.35f, 0.95f, 3, TEXT("Impact_Copper"));
			RegSetRender(D, FLinearColor(0.15f, 0.62f, 0.48f, 1.0f), 230.0f, 1.10f, 0.90f, 0.72f, 0.28f, FLinearColor::Black, 0.0f);
			RegSetOre(D, EExoOreForm::Vein, 4.0f, 48.0f, 0.42f, 0.9f, 1.6f, 0.60f, 0.45f, 8.0f, 18.0f, 0.95f, EExoOreForm::Disseminated, 0.40f);
		}

		// ---- Gold (deeper rare veins, rich disseminated halo) -------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Gold)];
			RegSetIdentity(D, EExoMaterial::Gold, EExoMaterialType::Ore, FLinearColor(0.96f, 0.74f, 0.14f, 1.0f),
				TEXT("Bright yellow native gold in thin, deep veins with a rich disseminated halo."));
			RegSetPhysical(D, 6600.0f, 6.4f, 1.45f, 120.0f, 0.74f, 0.07f, 5.5f, 3.3f);
			RegSetMining(D, true, 3.10f, 1.75f, 0.85f, 2, TEXT("Impact_Gold"));
			RegSetRender(D, FLinearColor(0.96f, 0.74f, 0.18f, 1.0f), 200.0f, 1.0f, 0.80f, 0.92f, 0.18f, FLinearColor::Black, 0.0f);
			RegSetOre(D, EExoOreForm::Vein, 12.0f, 64.0f, 0.20f, 0.7f, 1.2f, 0.68f, 0.35f, 5.0f, 12.0f, 0.70f, EExoOreForm::Disseminated, 0.50f);
		}

		// ---- Silver (mid-depth veins) -------------------------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Silver)];
			RegSetIdentity(D, EExoMaterial::Silver, EExoMaterialType::Ore, FLinearColor(0.80f, 0.84f, 0.88f, 1.0f),
				TEXT("Pale steel-grey silver ore. Forms mid-depth veins that pinch and swell along their length."));
			RegSetPhysical(D, 4600.0f, 6.2f, 1.28f, 105.0f, 0.76f, 0.06f, 5.2f, 3.0f);
			RegSetMining(D, true, 2.60f, 1.45f, 0.90f, 3, TEXT("Impact_Silver"));
			RegSetRender(D, FLinearColor(0.82f, 0.85f, 0.89f, 1.0f), 220.0f, 1.05f, 0.85f, 0.82f, 0.20f, FLinearColor::Black, 0.0f);
			RegSetOre(D, EExoOreForm::Vein, 8.0f, 64.0f, 0.26f, 0.8f, 1.4f, 0.62f, 0.40f, 7.0f, 16.0f, 0.80f, EExoOreForm::Disseminated, 0.30f);
		}

		// ---- Uranium (deep pods, faintly self-luminous) -------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Uranium)];
			RegSetIdentity(D, EExoMaterial::Uranium, EExoMaterialType::Ore, FLinearColor(0.62f, 0.86f, 0.12f, 1.0f),
				TEXT("Yellow-green uranium ore found in deep pods. Dense, tough and faintly glowing."));
			RegSetPhysical(D, 6200.0f, 6.8f, 1.55f, 132.0f, 0.80f, 0.04f, 5.7f, 3.45f);
			RegSetMining(D, true, 3.50f, 2.0f, 0.90f, 3, TEXT("Impact_Uranium"));
			RegSetRender(D, FLinearColor(0.58f, 0.86f, 0.14f, 1.0f), 220.0f, 1.20f, 0.92f, 0.35f, 0.30f, FLinearColor(0.45f, 0.85f, 0.12f, 1.0f), 0.25f);
			RegSetOre(D, EExoOreForm::Pod, 22.0f, 64.0f, 0.13f, 1.0f, 1.8f, 0.64f, 0.40f, 5.0f, 10.0f, 0.60f, EExoOreForm::Disseminated, 0.25f);
		}

		// ---- Cobalt (deep pods and disseminated halos) --------------------------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Cobalt)];
			RegSetIdentity(D, EExoMaterial::Cobalt, EExoMaterialType::Ore, FLinearColor(0.14f, 0.34f, 0.88f, 1.0f),
				TEXT("Deep blue cobalt ore. Occurs as compact deep pods surrounded by disseminated flecks."));
			RegSetPhysical(D, 4900.0f, 6.5f, 1.38f, 116.0f, 0.80f, 0.05f, 5.35f, 3.15f);
			RegSetMining(D, true, 2.90f, 1.6f, 0.90f, 3, TEXT("Impact_Cobalt"));
			RegSetRender(D, FLinearColor(0.14f, 0.34f, 0.88f, 1.0f), 220.0f, 1.15f, 0.88f, 0.70f, 0.26f, FLinearColor::Black, 0.0f);
			RegSetOre(D, EExoOreForm::Pod, 16.0f, 64.0f, 0.18f, 0.9f, 1.7f, 0.58f, 0.55f, 6.0f, 12.0f, 0.70f, EExoOreForm::Disseminated, 0.45f);
		}

		// ---- Philonite (deepest, rarest, crystalline geodes; emissive) ----------------------------------------------
		{
			FExoMaterialDef& D = Out[RegToIndex(EExoMaterial::Philonite)];
			RegSetIdentity(D, EExoMaterial::Philonite, EExoMaterialType::Crystal, FLinearColor(0.70f, 0.22f, 0.96f, 1.0f),
				TEXT("Violet-magenta energy crystal. Only grows in rare deep crystal geodes with a glowing faceted core."));
			RegSetPhysical(D, 3600.0f, 7.4f, 1.80f, 155.0f, 0.62f, 0.12f, 6.0f, 3.8f);
			RegSetMining(D, true, 4.0f, 2.30f, 0.80f, 2, TEXT("Impact_Philonite"));
			RegSetRender(D, FLinearColor(0.68f, 0.22f, 0.96f, 1.0f), 180.0f, 1.35f, 0.55f, 0.25f, 0.36f, FLinearColor(0.62f, 0.18f, 1.0f, 1.0f), 6.0f);
			RegSetOre(D, EExoOreForm::CrystalGeode, 28.0f, 64.0f, 0.08f, 1.1f, 2.1f, 0.70f, 0.60f, 4.0f, 8.0f, 0.50f, EExoOreForm::None, 0.0f);
		}
	}

	/**
	 * Registry storage. Contains std::atomic members, so it is neither copyable nor movable; it is built once in
	 * place inside the function-local static below (thread-safe C++11 magic static).
	 */
	struct FGeoRegistryState
	{
		FExoMaterialDef Defaults[kRegNumMaterials];
		FExoMaterialDef Overrides[kRegNumMaterials];
		std::atomic<bool> bHasOverride[kRegNumMaterials];

		FGeoRegistryState()
		{
			RegBuildDefaults(Defaults);
			for (int32 i = 0; i < kRegNumMaterials; ++i)
			{
				Overrides[i] = Defaults[i];
				bHasOverride[i].store(false, std::memory_order_relaxed);
			}
		}
	};

	FGeoRegistryState& RegGetState()
	{
		static FGeoRegistryState State;
		return State;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Validation
	// -----------------------------------------------------------------------------------------------------------------

	void RegCheckRange(const FString& Source, const TCHAR* Field, float& Value, float MinValue, float MaxValue)
	{
		if (FMath::IsNaN(Value) || Value < MinValue || Value > MaxValue)
		{
			const float Clamped = FMath::IsNaN(Value) ? MinValue : FMath::Clamp(Value, MinValue, MaxValue);
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: '%s' = %g is outside [%g, %g]; clamped to %g."), *Source, Field, Value, MinValue, MaxValue, Clamped);
			Value = Clamped;
		}
	}

	void RegCheckIntRange(const FString& Source, const TCHAR* Field, int32& Value, int32 MinValue, int32 MaxValue)
	{
		if (Value < MinValue || Value > MaxValue)
		{
			const int32 Clamped = FMath::Clamp(Value, MinValue, MaxValue);
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: '%s' = %d is outside [%d, %d]; clamped to %d."), *Source, Field, Value, MinValue, MaxValue, Clamped);
			Value = Clamped;
		}
	}

	/**
	 * Validates identity consistency and clamps unsafe numeric ranges. Returns false when the definition must be rejected.
	 */
	bool RegSanitizeDefinition(FExoMaterialDef& Def, const FString& Source)
	{
		const int32 Index = static_cast<int32>(Def.Id);
		if (Index <= 0 || Index >= kRegNumMaterials)
		{
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s] rejected: Id %d is not an overridable material (Air is fixed, valid ids are 1..%d)."),
				*Source, Index, kRegNumMaterials - 1);
			return false;
		}

		const FString ExpectedKey(kRegCanonicalKeys[Index]);
		if (!Def.Key.Equals(ExpectedKey, ESearchCase::CaseSensitive))
		{
			if (Def.Key.IsEmpty())
			{
				UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: empty Key for Id %s; using canonical key '%s'."),
					*Source, RegEnumName(Def.Id), *ExpectedKey);
			}
			else
			{
				UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: Id/Key mismatch — Id %s expects key '%s' but got '%s'; using '%s'."),
					*Source, RegEnumName(Def.Id), *ExpectedKey, *Def.Key, *ExpectedKey);
			}
			Def.Key = ExpectedKey;
		}

		if (Def.DisplayName.IsEmpty())
		{
			Def.DisplayName = kRegDisplayNames[Index];
		}
		if (Def.Render.AssetKey.IsNone())
		{
			Def.Render.AssetKey = FName(*Def.Key);
		}

		// Physical
		RegCheckRange(Source, TEXT("Physical.DensityKgM3"), Def.Physical.DensityKgM3, 0.0f, 30000.0f);
		RegCheckRange(Source, TEXT("Physical.Hardness"), Def.Physical.Hardness, 0.0f, 15.0f);
		RegCheckRange(Source, TEXT("Physical.Toughness"), Def.Physical.Toughness, 0.0f, 5.0f);
		RegCheckRange(Source, TEXT("Physical.StrengthMPa"), Def.Physical.StrengthMPa, 0.0f, 1000.0f);
		if (Def.Physical.MassPerCubicMeterKg <= 0.0f && Def.Physical.DensityKgM3 > 0.0f)
		{
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: 'Physical.MassPerCubicMeterKg' = %g; using DensityKgM3 (%g) instead."),
				*Source, Def.Physical.MassPerCubicMeterKg, Def.Physical.DensityKgM3);
			Def.Physical.MassPerCubicMeterKg = Def.Physical.DensityKgM3;
		}
		RegCheckRange(Source, TEXT("Physical.MassPerCubicMeterKg"), Def.Physical.MassPerCubicMeterKg, 0.0f, 30000.0f);
		RegCheckRange(Source, TEXT("Physical.Friction"), Def.Physical.Friction, 0.0f, 2.0f);
		RegCheckRange(Source, TEXT("Physical.Restitution"), Def.Physical.Restitution, 0.0f, 1.0f);
		RegCheckRange(Source, TEXT("Physical.SupportSpanMeters"), Def.Physical.SupportSpanMeters, 0.0f, 32.0f);
		RegCheckRange(Source, TEXT("Physical.CohesionMeters"), Def.Physical.CohesionMeters, 0.0f, 32.0f);

		// Mining
		RegCheckRange(Source, TEXT("Mining.MiningTimeSeconds"), Def.Mining.MiningTimeSeconds, 0.0f, 120.0f);
		RegCheckRange(Source, TEXT("Mining.ToolWear"), Def.Mining.ToolWear, 0.0f, 50.0f);
		RegCheckRange(Source, TEXT("Mining.FragmentScale"), Def.Mining.FragmentScale, 0.0f, 8.0f);
		RegCheckIntRange(Source, TEXT("Mining.FragmentsPerDig"), Def.Mining.FragmentsPerDig, 0, 16);

		// Render
		RegCheckRange(Source, TEXT("Render.TextureScaleCm"), Def.Render.TextureScaleCm, 1.0f, 10000.0f);
		RegCheckRange(Source, TEXT("Render.NormalStrength"), Def.Render.NormalStrength, 0.0f, 8.0f);
		RegCheckRange(Source, TEXT("Render.RoughnessScale"), Def.Render.RoughnessScale, 0.0f, 4.0f);
		RegCheckRange(Source, TEXT("Render.MetallicScale"), Def.Render.MetallicScale, 0.0f, 1.0f);
		RegCheckRange(Source, TEXT("Render.MacroVariation"), Def.Render.MacroVariation, 0.0f, 1.0f);
		RegCheckRange(Source, TEXT("Render.EmissiveStrength"), Def.Render.EmissiveStrength, 0.0f, 1000.0f);

		// Ore geology (only meaningful when a form is configured)
		FExoOreGeologyDef& Ore = Def.Ore;
		RegCheckRange(Source, TEXT("Ore.MinDepthMeters"), Ore.MinDepthMeters, 0.0f, 4000.0f);
		RegCheckRange(Source, TEXT("Ore.MaxDepthMeters"), Ore.MaxDepthMeters, 0.0f, 4000.0f);
		if (Ore.MaxDepthMeters < Ore.MinDepthMeters)
		{
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: Ore.MaxDepthMeters (%g) < Ore.MinDepthMeters (%g); swapped."),
				*Source, Ore.MaxDepthMeters, Ore.MinDepthMeters);
			Swap(Ore.MinDepthMeters, Ore.MaxDepthMeters);
		}
		RegCheckRange(Source, TEXT("Ore.Probability"), Ore.Probability, 0.0f, 1.0f);
		RegCheckRange(Source, TEXT("Ore.DepositRadiusMinMeters"), Ore.DepositRadiusMinMeters, 0.1f, 40.0f);
		RegCheckRange(Source, TEXT("Ore.DepositRadiusMaxMeters"), Ore.DepositRadiusMaxMeters, 0.1f, 40.0f);
		if (Ore.DepositRadiusMaxMeters < Ore.DepositRadiusMinMeters)
		{
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: Ore.DepositRadiusMaxMeters (%g) < Ore.DepositRadiusMinMeters (%g); swapped."),
				*Source, Ore.DepositRadiusMaxMeters, Ore.DepositRadiusMinMeters);
			Swap(Ore.DepositRadiusMinMeters, Ore.DepositRadiusMaxMeters);
		}
		RegCheckRange(Source, TEXT("Ore.Concentration"), Ore.Concentration, 0.0f, 1.0f);
		RegCheckRange(Source, TEXT("Ore.InclusionDensity"), Ore.InclusionDensity, 0.0f, 2.0f);
		RegCheckRange(Source, TEXT("Ore.VeinLengthMinMeters"), Ore.VeinLengthMinMeters, 0.0f, 80.0f);
		RegCheckRange(Source, TEXT("Ore.VeinLengthMaxMeters"), Ore.VeinLengthMaxMeters, 0.0f, 80.0f);
		if (Ore.VeinLengthMaxMeters < Ore.VeinLengthMinMeters)
		{
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: Ore.VeinLengthMaxMeters (%g) < Ore.VeinLengthMinMeters (%g); swapped."),
				*Source, Ore.VeinLengthMaxMeters, Ore.VeinLengthMinMeters);
			Swap(Ore.VeinLengthMinMeters, Ore.VeinLengthMaxMeters);
		}
		RegCheckRange(Source, TEXT("Ore.VeinThicknessMeters"), Ore.VeinThicknessMeters, 0.05f, 8.0f);
		RegCheckRange(Source, TEXT("Ore.SecondaryWeight"), Ore.SecondaryWeight, 0.0f, 1.0f);

		// The geology model resolves each sample against the 3x3x3 prospect cells around it. A deposit whose reach from
		// its centre exceeds ~44 m could poke further than one cell beyond its own cell and be clipped; warn authors.
		const float ReachMeters = FMath::Max(
			3.8f * FMath::Max(0.15f, FMath::Max(Ore.DepositRadiusMinMeters, Ore.DepositRadiusMaxMeters)) + 2.5f,
			0.62f * FMath::Max(1.0f, Ore.VeinLengthMaxMeters) + 2.0f * FMath::Max(0.1f, Ore.VeinThicknessMeters) + 3.0f);
		if (ReachMeters > 44.0f)
		{
			UE_LOG(LogExoGeo, Warning, TEXT("Material override [%s]: deposit reach %.1f m exceeds the 44 m lookup envelope; far tips of very large deposits may be clipped (keep VeinLengthMax <= ~60 m and DepositRadiusMax <= ~10 m)."),
				*Source, ReachMeters);
		}

		return true;
	}

	/** Writes a sanitized definition into the override slot. Callers bump the registry version. */
	void RegStoreOverride(FGeoRegistryState& State, const FExoMaterialDef& Def)
	{
		const int32 Index = RegToIndex(Def.Id);
		State.bHasOverride[Index].store(false, std::memory_order_release);
		State.Overrides[Index] = Def;
		State.bHasOverride[Index].store(true, std::memory_order_release);
	}
}

// =====================================================================================================================
// ExoGeologyInternal registry version
// =====================================================================================================================

namespace ExoGeologyInternal
{
	static std::atomic<uint32> GRegistryVersion{ 1 };

	uint32 GetRegistryVersion()
	{
		return GRegistryVersion.load(std::memory_order_acquire);
	}

	void BumpRegistryVersion()
	{
		GRegistryVersion.fetch_add(1, std::memory_order_acq_rel);
	}
}

// =====================================================================================================================
// FExoMaterialRegistry
// =====================================================================================================================

const FExoMaterialDef& FExoMaterialRegistry::Get(EExoMaterial Id)
{
	FGeoRegistryState& State = RegGetState();
	const int32 Index = RegToIndex(Id);
	if (State.bHasOverride[Index].load(std::memory_order_acquire))
	{
		return State.Overrides[Index];
	}
	return State.Defaults[Index];
}

const FExoMaterialDef& FExoMaterialRegistry::GetDefault(EExoMaterial Id)
{
	return RegGetState().Defaults[RegToIndex(Id)];
}

bool FExoMaterialRegistry::IsOre(EExoMaterial Id)
{
	return ExoGeologyInternal::IsOreMaterial(Id);
}

bool FExoMaterialRegistry::IsMineable(EExoMaterial Id)
{
	const int32 Index = RegToIndex(Id);
	if (Index == 0)
	{
		return false;
	}
	return Get(Id).Mining.bMineable;
}

FString FExoMaterialRegistry::GetKey(EExoMaterial Id)
{
	return Get(Id).Key;
}

EExoMaterial FExoMaterialRegistry::FromKey(const FString& Key)
{
	FString Trimmed = Key;
	Trimmed.TrimStartAndEndInline();

	// Accept the canonical asset keys ("iron") and tolerate enum-style names ("EExoMaterial::Iron").
	if (Trimmed.StartsWith(TEXT("EExoMaterial::"), ESearchCase::IgnoreCase))
	{
		Trimmed.RightChopInline(14);
	}

	for (int32 Index = 0; Index < kRegNumMaterials; ++Index)
	{
		if (Trimmed.Equals(kRegCanonicalKeys[Index], ESearchCase::IgnoreCase) || Trimmed.Equals(kRegEnumNames[Index], ESearchCase::IgnoreCase))
		{
			return static_cast<EExoMaterial>(Index);
		}
	}
	return EExoMaterial::Air;
}

FLinearColor FExoMaterialRegistry::GetDebugColor(EExoMaterial Id)
{
	const int32 Index = static_cast<int32>(Id);
	if (Index < 0 || Index >= kRegNumMaterials)
	{
		return FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
	}
	return Get(Id).Color;
}

void FExoMaterialRegistry::LoadDataAssetOverrides()
{
	FGeoRegistryState& State = RegGetState();
	int32 AppliedCount = 0;
	int32 RejectedCount = 0;

	for (int32 Index = 1; Index < kRegNumMaterials; ++Index)
	{
		const FString Key(kRegCanonicalKeys[Index]);
		const FString AssetName = FString::Printf(TEXT("DA_%s"), *Key);
		const FString PackageName = FString::Printf(TEXT("/Game/Data/Materials/%s"), *AssetName);

		// Optional assets: a missing package is the normal case for a content-free project, so skip quietly.
		FPackagePath PackagePath;
		if (!FPackagePath::TryFromPackageName(PackageName, PackagePath) || !FPackageName::DoesPackageExist(PackagePath))
		{
			UE_LOG(LogExoGeo, Verbose, TEXT("No optional material Data Asset at %s; built-in '%s' stays active."), *PackageName, *Key);
			continue;
		}

		const FString ObjectPath = PackageName + TEXT(".") + AssetName;
		UExoMaterialDataAsset* Asset = LoadObject<UExoMaterialDataAsset>(nullptr, ObjectPath, TEXT(""), LOAD_NoWarn | LOAD_Quiet);
		if (!Asset)
		{
			++RejectedCount;
			UE_LOG(LogExoGeo, Warning, TEXT("Material Data Asset %s could not be loaded as UExoMaterialDataAsset; built-in '%s' stays active."), *ObjectPath, *Key);
			continue;
		}

		FExoMaterialDef Def = Asset->Material;
		const int32 DeclaredIndex = static_cast<int32>(Def.Id);
		const FString Source = ObjectPath;
		if (DeclaredIndex != Index)
		{
			if (DeclaredIndex <= 0 || DeclaredIndex >= kRegNumMaterials)
			{
				++RejectedCount;
				UE_LOG(LogExoGeo, Warning, TEXT("Material Data Asset %s declares invalid Material.Id %d (expected %s / %d); ignored."),
					*Source, DeclaredIndex, RegEnumName(static_cast<EExoMaterial>(Index)), Index);
				continue;
			}
			UE_LOG(LogExoGeo, Warning, TEXT("Material Data Asset %s lives at the path for %s (%d) but declares Material.Id %s (%d); applying the override to the declared Id."),
				*Source, RegEnumName(static_cast<EExoMaterial>(Index)), Index, RegEnumName(Def.Id), DeclaredIndex);
		}

		if (!RegSanitizeDefinition(Def, Source))
		{
			++RejectedCount;
			continue;
		}

		RegStoreOverride(State, Def);
		++AppliedCount;
		UE_LOG(LogExoGeo, Log, TEXT("Applied material Data Asset override: %s -> %s (%s)."), *Source, *Def.Key, RegEnumName(Def.Id));
	}

	if (AppliedCount > 0)
	{
		ExoGeologyInternal::BumpRegistryVersion();
	}
	UE_LOG(LogExoGeo, Log, TEXT("Material Data Asset overrides finished: %d applied, %d rejected, %d built-in defaults remain."),
		AppliedCount, RejectedCount, kRegNumMaterials - 1 - AppliedCount);
}

void FExoMaterialRegistry::SetOverride(const FExoMaterialDef& Def)
{
	FExoMaterialDef Sanitized = Def;
	if (!RegSanitizeDefinition(Sanitized, TEXT("SetOverride")))
	{
		return;
	}

	RegStoreOverride(RegGetState(), Sanitized);
	ExoGeologyInternal::BumpRegistryVersion();
	UE_LOG(LogExoGeo, Log, TEXT("Material override applied: %s (Id %s)."), *Sanitized.Key, RegEnumName(Sanitized.Id));
}

void FExoMaterialRegistry::ResetOverrides()
{
	FGeoRegistryState& State = RegGetState();
	bool bAnyCleared = false;
	for (int32 Index = 0; Index < kRegNumMaterials; ++Index)
	{
		if (State.bHasOverride[Index].exchange(false, std::memory_order_acq_rel))
		{
			bAnyCleared = true;
		}
	}
	if (bAnyCleared)
	{
		ExoGeologyInternal::BumpRegistryVersion();
	}
	UE_LOG(LogExoGeo, Log, TEXT("Material overrides reset (%s)."), bAnyCleared ? TEXT("cleared") : TEXT("none active"));
}
