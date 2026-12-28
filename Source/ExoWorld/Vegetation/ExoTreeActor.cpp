#include "Vegetation/ExoTreeActor.h"

#include "Vegetation/ExoVegetationEffects.h"
#include "Vegetation/ExoVegetationRenderLibrary.h"
#include "Vegetation/ExoVegetationSpecies.h"
#include "Vegetation/ExoVegetationSubsystem.h"
#include "Networking/ExoVegEvents.h"
#include "Core/ExoLog.h"

#include "Components/CapsuleComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"

namespace
{
	const TCHAR* GCutWoodMaterialPath = TEXT("/Game/Materials/Vegetation/MI_CutWood.MI_CutWood");
	const TCHAR* GBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	const TCHAR* GCylinderMeshPath = TEXT("/Engine/BasicShapes/Cylinder.Cylinder");

	/** pi / 2: angle at which the tree top (+Z local) is horizontal. */
	constexpr float GHalfPi = 1.57079632679489661923f;

	/** Fallback notch / chip colour: warm light wood. */
	const FLinearColor GWoodFallbackColor(0.55f, 0.38f, 0.20f);
	/** Fallback trunk material colour (bark brown). */
	const FLinearColor GBarkFallbackColor(0.16f, 0.11f, 0.07f);

	/** Material sections of one notch mesh (also the material palette indices, see GetNotchSectionMaterial). */
	constexpr int32 GNotchSectionBrightWood = 0; // fresh pale wood: only the sunlit upper chop face
	constexpr int32 GNotchSectionMidWood = 1;    // dark brown: transition + lower rim of the gash
	constexpr int32 GNotchSectionDeepWood = 2;   // deep shadowed cavity (main body of the gash)
	constexpr int32 GNotchSectionBarkLip = 3;    // dark bark rim ring around the mouth
	constexpr int32 GNotchSectionApexVoid = 4;   // near-black apex strip of the wedge
	constexpr int32 GNotchNumSections = 5;
	/** Extra palette entries used by the butt cap (weathered sawn end: core / mid rings / rim + cracks + sleeve). */
	constexpr int32 GPaletteButtCore = 5;
	constexpr int32 GPaletteButtMid = 6;
	constexpr int32 GPaletteButtRim = 7;
	constexpr int32 GButtCapNumSections = 3;
	constexpr int32 GNotchPaletteCount = 8;

	FORCEINLINE EVegetationSpecies ClampSpecies(uint8 InSpecies)
	{
		const int32 Index = FMath::Clamp(static_cast<int32>(InSpecies), 0, static_cast<int32>(EVegetationSpecies::Count) - 1);
		return static_cast<EVegetationSpecies>(Index);
	}

	// ------------------------------------------------------------------------------------------
	// Visual trunk profile (STAGE 2.5)
	//
	// The notch geometry needs the radius of the VISUAL trunk mesh, which is not the same number as
	// the gameplay FExoPlant::TrunkRadiusCm.
	//
	// Broadleaf (oak/beech/birch) still use our procedural meshes: the generator picks Size01 and
	// Scale independently, so gameplay radius / mesh radius varies by up to ~1.8x. The table below
	// mirrors Scripts/vegetation/gen_vegetation_meshes.py (BROADLEAF -> Trunk(H, r0, top_r,
	// taper_exp, leader_t, flare, root_h)); heights and r0 are in metres at mesh scale 1.0, Bias
	// compensates the per-asset rng variance + final height-normalisation so that the notch seam
	// (radius = R + BackGap) never sinks into the bark.
	//
	// Conifers (spruce/fir/pine) use the Frostscape hemlock meshes (SM_Hemlock_A..F, normalised to our
	// species size through the manifest "scale" + gameplay Scale). Their trunk radius at chest height
	// (120..160 cm) is ~0.75..0.85 x the base radius, so the conifer branch of
	// ComputeNotchVisualRadiusCm anchors the SAME species taper shape at 0.80 x gameplay base radius
	// at chest height instead of using Bias * mesh r0. The table rows for conifers still supply that
	// taper shape (taper exponent / leader / flare / root zone).
	// ------------------------------------------------------------------------------------------
	struct FTrunkVisualProfile
	{
		float HeightM = 12.2f;
		float BaseRadiusM = 0.165f;
		float TopRadiusM = 0.015f;
		float TaperExp = 1.05f;
		float LeaderT = 0.93f;
		float Flare = 0.22f;
		float RootZoneM = 1.4f;
		float Bias = 1.03f;
	};

	FTrunkVisualProfile GetTrunkVisualProfile(EVegetationSpecies InSpecies)
	{
		switch (InSpecies)
		{
		case EVegetationSpecies::Oak:    return { 14.6f, 0.48f, 0.030f, 1.05f, 0.72f, 0.30f, 2.0f, 1.02f };
		case EVegetationSpecies::Beech:  return { 16.4f, 0.38f, 0.025f, 1.05f, 0.88f, 0.24f, 1.8f, 1.04f };
		case EVegetationSpecies::Birch:  return { 12.2f, 0.165f, 0.015f, 1.05f, 0.93f, 0.22f, 1.4f, 1.03f };
		case EVegetationSpecies::Spruce: return { 25.5f, 0.40f, 0.022f, 0.86f, 0.985f, 0.22f, 1.6f, 1.00f };
		case EVegetationSpecies::Fir:    return { 17.5f, 0.33f, 0.022f, 0.86f, 0.985f, 0.20f, 1.5f, 1.00f };
		case EVegetationSpecies::Pine:   return { 20.0f, 0.36f, 0.040f, 0.90f, 0.955f, 0.24f, 1.7f, 1.00f };
		default:                         return FTrunkVisualProfile();
		}
	}

	/** Unbiased species taper shape (cm) at local height LocalZcm for a mesh scaled by Scale. */
	float ComputeTrunkShapeCm(const FTrunkVisualProfile& P, float Scale, float LocalZcm)
	{
		const float S = FMath::Clamp(Scale, 0.15f, 4.0f);
		const float MeshHeightCm = FMath::Max(1.0f, P.HeightM * 100.0f * S);
		const float R0 = P.BaseRadiusM * 100.0f * S;
		const float TopR = P.TopRadiusM * 100.0f * S;
		const float T = FMath::Clamp(LocalZcm / MeshHeightCm, 0.0f, 1.0f);
		const float U = FMath::Clamp(T / FMath::Max(0.05f, P.LeaderT), 0.0f, 1.0f);
		float R = TopR + (R0 - TopR) * FMath::Pow(1.0f - U, P.TaperExp);
		// Average root flare / buttress swell near the ground (lobes add on top, baked into Bias).
		const float FlareU = FMath::Clamp(1.0f - LocalZcm / FMath::Max(1.0f, P.RootZoneM * 100.0f * S), 0.0f, 1.0f);
		R *= 1.0f + P.Flare * 0.55f * FMath::Pow(FlareU, 1.8f);
		return R;
	}

	/** Mean visual trunk radius (cm) of our procedural broadleaf meshes (shape * calibration Bias). */
	float ComputeTrunkVisualRadiusCm(const FTrunkVisualProfile& P, float Scale, float LocalZcm)
	{
		return FMath::Clamp(ComputeTrunkShapeCm(P, Scale, LocalZcm) * P.Bias, 2.0f, 300.0f);
	}

	/** Radius (cm) of the open bottom ring of the trunk mesh (covers the hole when the tree lies down). */
	float ComputeTrunkBaseOpeningRadiusCm(const FTrunkVisualProfile& P, float Scale)
	{
		const float S = FMath::Clamp(Scale, 0.15f, 4.0f);
		return FMath::Clamp(P.BaseRadiusM * 100.0f * S * (1.0f + 1.02f * P.Flare), 3.0f, 300.0f);
	}

	/** Chest height (cm) where the Frostscape hemlock trunk is ~0.80 x its base radius. */
	constexpr float GConiferChestHeightCm = 140.0f;
	constexpr float GConiferChestRadiusFrac = 0.80f;

	/** Damage stage 1..4 -> notch growth 0..1 (stage 1 thin shallow bite, stage 4 deep felling wedge). */
	float NotchGrowthForStage(uint8 Stage)
	{
		switch (Stage)
		{
		case 0: return 0.0f;
		case 1: return 0.30f;
		case 2: return 0.56f;
		case 3: return 0.80f;
		default: return 1.0f;
		}
	}

	// ------------------------------------------------------------------------------------------
	// Procedural notch mesh (STAGE 2.5, pass 2): a flush, recessed-looking axe GASH over the opaque
	// trunk mesh. The trunk is a Nanite / procedural mesh that cannot be carved, so the "hole" is an
	// overlay lying 0.3..1.0 cm in front of the bark whose colour and normals do the carving:
	//   * only the top ~32 % of the mouth is fresh pale wood (the sunlit upper chop face);
	//   * the whole lower/apex area is near-black deep shadowed wood (reads as the empty cut);
	//   * a thin dark bark rim ring frames the lens and doubles as the <= 1 cm lip (no raised collar).
	//
	// Local space of the notch component == tree root space (origin on the trunk axis at the base,
	// +Z up). Frame at the hit: U = horizontal outward direction towards the attacker, Tang = Z x U,
	// Up = Z. The mouth is a lens on an assumed trunk cylinder of radius R at CenterZ (R from the
	// species visual profile, NOT from gameplay radius):
	//   phi in [-A, +A]   (A = 34 deg at stage 1 -> 50 deg at stage 4: 68..100 degree gash)
	//   half height h(a) = Hm * (1 - a^2)^0.58, a = phi / A, Hm = min(R*lerp(0.30,0.46,G), 0.30R + 9)
	// The gutter runs from R + BackGap at the apex line to R + RimOut at the rim, BackGap <= 0.66 cm,
	// RimOut <= 0.96 cm -> visually flush with the bark (no bowl, no protruding collar).
	//
	// Sections (materials, see GetNotchSectionMaterial): 0 bright wood (top 32 %), 1 dark brown
	// (transition + lower rim), 2 deep shadow cavity, 3 dark bark rim ring, 4 near-black apex strip.
	// Vertex normals are smooth analytic grid normals biased radially outward (so the gash follows the
	// trunk curvature instead of shading like a flat plate); vertex colour R = G = 0, B = AO ramp;
	// UVs in cm / 18. Winding is fixed per triangle with UE's rule front normal = cross(C - A, B - A),
	// so every face is front-facing towards the outside (M_ExoTreeBark is single sided).
	// ------------------------------------------------------------------------------------------
	struct FNotchBuffers
	{
		TArray<FVector> V[GNotchNumSections];
		TArray<int32> Tri[GNotchNumSections];
		TArray<FVector> N[GNotchNumSections];
		TArray<FVector2D> UV[GNotchNumSections];
		TArray<FLinearColor> Col[GNotchNumSections];
		TArray<FProcMeshTangent> Tan[GNotchNumSections];

		bool HasGeometry() const
		{
			int32 Total = 0;
			for (int32 i = 0; i < GNotchNumSections; ++i)
			{
				Total += Tri[i].Num();
			}
			return Total > 0;
		}
	};

	/** Smooth grid normal from finite differences, oriented along Fallback (used when degenerate). */
	FVector NotchGridNormal(const FVector& DPhi, const FVector& DAcross, const FVector& Fallback)
	{
		const FVector FallbackN = Fallback.GetSafeNormal();
		FVector N = FVector::CrossProduct(DPhi, DAcross);
		if (!N.Normalize() || FMath::Abs(FVector::DotProduct(N, FallbackN)) < 0.12)
		{
			return FallbackN.IsNearlyZero() ? FVector::UpVector : FallbackN;
		}
		return FVector::DotProduct(N, FallbackN) < 0.0 ? -N : N;
	}

	void AppendQuadToSection(
		FNotchBuffers& Buf, int32 Section,
		const FVector& P00, const FVector& P10, const FVector& P11, const FVector& P01,
		const FVector& N00, const FVector& N10, const FVector& N11, const FVector& N01,
		const FVector& TangentHint,
		const FVector2D& UV00, const FVector2D& UV10, const FVector2D& UV11, const FVector2D& UV01,
		float AO00, float AO10, float AO11, float AO01)
	{
		Section = FMath::Clamp(Section, 0, GNotchNumSections - 1);
		const FVector DesiredOut = (N00 + N10 + N11 + N01).GetSafeNormal();
		auto AddTri = [&](const FVector& PA, const FVector& PB, const FVector& PC,
			const FVector& NA, const FVector& NB, const FVector& NC, float BA, float BB, float BC,
			const FVector2D& UA, const FVector2D& UB, const FVector2D& UC)
		{
			FVector A = PA;
			FVector B = PB;
			FVector C = PC;
			FVector Na = NA;
			FVector Nb = NB;
			FVector Nc = NC;
			FVector2D Ua = UA;
			FVector2D Ub = UB;
			FVector2D Uc = UC;
			float Bb = BB;
			float Bc = BC;
			const FVector FaceN = FVector::CrossProduct(C - A, B - A);
			if (FaceN.Size() < 1e-2)
			{
				return; // collapsed corner triangle
			}
			if (FVector::DotProduct(FaceN, DesiredOut) < 0.0)
			{
				Swap(B, C);
				Swap(Nb, Nc);
				Swap(Ub, Uc);
				Swap(Bb, Bc);
			}
			FVector TanAxis = TangentHint - DesiredOut * FVector::DotProduct(DesiredOut, TangentHint);
			if (!TanAxis.Normalize())
			{
				TanAxis = FVector::CrossProduct(FVector::UpVector, DesiredOut).GetSafeNormal();
			}
			if (TanAxis.IsNearlyZero())
			{
				TanAxis = FVector::ForwardVector;
			}
			const FProcMeshTangent Tan(TanAxis, false);
			const int32 Base = Buf.V[Section].Num();
			const FVector Ps[3] = { A, B, C };
			const FVector Ns[3] = { Na.GetSafeNormal(), Nb.GetSafeNormal(), Nc.GetSafeNormal() };
			const FVector2D Us[3] = { Ua, Ub, Uc };
			const float Bs[3] = { BA, Bb, Bc };
			for (int32 i = 0; i < 3; ++i)
			{
				Buf.V[Section].Add(Ps[i]);
				Buf.N[Section].Add(Ns[i]);
				Buf.UV[Section].Add(Us[i]);
				Buf.Col[Section].Add(FLinearColor(0.0f, 0.0f, FMath::Clamp(Bs[i], 0.0f, 1.0f), 1.0f));
				Buf.Tan[Section].Add(Tan);
			}
			Buf.Tri[Section].Add(Base);
			Buf.Tri[Section].Add(Base + 1);
			Buf.Tri[Section].Add(Base + 2);
		};

		AddTri(P00, P10, P11, N00, N10, N11, AO00, AO10, AO11, UV00, UV10, UV11);
		AddTri(P00, P11, P01, N00, N11, N01, AO00, AO11, AO01, UV00, UV11, UV01);
	}

	void BuildNotchMeshData(
		float VisualRadiusCm, float HeightCm, float WorldHitYawDegrees, float TreeYawDeg, float CenterZArg, float Growth01, FNotchBuffers& Buf)
	{
		constexpr int32 NumCols = 14;
		constexpr int32 NumRows = 11;
		const float R = FMath::Clamp(VisualRadiusCm, 4.0f, 260.0f);
		const float G = FMath::Clamp(Growth01, 0.0f, 1.0f);
		const float Zc = FMath::Clamp(CenterZArg, 20.0f, FMath::Max(30.0f, HeightCm - 30.0f));

		// Gash size: stage 1 narrow shallow cut -> stage 4 deep felling cut; the trunk stays visible on
		// both sides of the cut at every stage.
		const float MouthHalfAngle = FMath::DegreesToRadians(FMath::Lerp(34.0f, 50.0f, G));
		const float MouthHalfHeight = FMath::Min(R * FMath::Lerp(0.30f, 0.46f, G), 0.30f * R + 9.0f);

		// Flush relief: the cut lies <= 1 cm in front of the bark (BackGap along the apex line, RimOut at
		// the rim); no bulge and no raised collar. The recess is painted by colour + normals.
		const float BackGap = FMath::Clamp(0.012f * R + 0.24f, 0.30f, 0.66f);
		const float LipExtra = FMath::Clamp(0.008f * R + 0.14f, 0.18f, 0.30f);
		const float RimOut = BackGap + LipExtra;
		const float LipBorderAngle = 1.07f;
		const float LipBorderHeight = FMath::Clamp(0.045f * R + 0.55f, 0.8f, 2.2f);
		const float CollarOuterR = R * 0.965f; // outer edge of the dark rim ring sits at / just inside the bark
		const float ShapePow = 0.58f;

		// Subsystem convention: HitYawDegrees = YawFromVectorXY(HitPoint - TreeBase), i.e. the world yaw
		// pointing from the trunk centre towards the cut / attacker side. Convert to tree-local yaw.
		const float LocalOutYawRad = FMath::DegreesToRadians(FRotator::NormalizeAxis(WorldHitYawDegrees - TreeYawDeg));
		const FVector U(FMath::Cos(LocalOutYawRad), FMath::Sin(LocalOutYawRad), 0.0);
		const FVector Tang = FVector::CrossProduct(FVector::UpVector, U).GetSafeNormal();
		const FVector Up = FVector::UpVector;

		auto RadialDir = [&](float Phi) -> FVector
		{
			return (U * FMath::Cos(Phi) + Tang * FMath::Sin(Phi)).GetSafeNormal();
		};
		auto CylPoint = [&](float Phi, float Rad, float Z) -> FVector
		{
			return RadialDir(Phi) * Rad + Up * Z;
		};

		struct FCol
		{
			float A = 0.0f;      // -1..1 across the mouth
			float Phi = 0.0f;    // azimuth around the trunk from U
			float H = 0.0f;      // mouth half height at this column
			float ArcCm = 0.0f;  // arc length from the mouth centre
		};
		FCol Cols[NumCols + 1];
		for (int32 j = 0; j <= NumCols; ++j)
		{
			const float A = -1.0f + 2.0f * static_cast<float>(j) / static_cast<float>(NumCols);
			FCol C;
			C.A = A;
			C.Phi = A * MouthHalfAngle;
			C.H = MouthHalfHeight * FMath::Pow(FMath::Max(0.0f, 1.0f - A * A), ShapePow);
			C.ArcCm = C.Phi * R;
			Cols[j] = C;
		}

		// Rows from the top rim (b = +1) to the bottom rim (b = -1). Only the top 32 % (b >= 0.36) is fresh
		// pale wood (the sunlit upper chop face); below it the gash is the dark shadowed cavity, closed by a
		// dark-brown lower rim. The apex strip (|b| <= 0.10) is near-black.
		const float RowB[NumRows] = { 1.0f, 0.80f, 0.58f, 0.36f, 0.20f, 0.06f, -0.10f, -0.30f, -0.54f, -0.78f, -1.0f };
		const int32 RowSection[NumRows - 1] = {
			GNotchSectionBrightWood, GNotchSectionBrightWood, GNotchSectionBrightWood,
			GNotchSectionMidWood,
			GNotchSectionDeepWood, GNotchSectionApexVoid, GNotchSectionDeepWood,
			GNotchSectionDeepWood, GNotchSectionMidWood, GNotchSectionMidWood };
		auto AOForRow = [](float B) -> float
		{
			if (B >= 0.36f)
			{
				return FMath::Lerp(0.78f, 1.0f, (B - 0.36f) / 0.64f); // lit upper face
			}
			if (B >= -0.54f)
			{
				return FMath::Lerp(0.28f, 0.78f, FMath::Clamp((B + 0.54f) / 0.90f, 0.0f, 1.0f)); // shadowed cavity
			}
			return FMath::Lerp(0.50f, 0.28f, FMath::Clamp((-0.54f - B) / 0.46f, 0.0f, 1.0f)); // dark lower rim
		};

		const float TexScale = 1.0f / 18.0f;

		// ---- 1) Cut surface (pale wood): NumRows-1 bands x NumCols quads with smooth grid normals.
		FVector RowPts[NumCols + 1][NumRows];
		for (int32 j = 0; j <= NumCols; ++j)
		{
			for (int32 r = 0; r < NumRows; ++r)
			{
				const float B = RowB[r];
				const float S = FMath::Abs(B);
				const float Rad = R + BackGap + LipExtra * FMath::Pow(S, 1.6f);
				RowPts[j][r] = CylPoint(Cols[j].Phi, Rad, Zc + B * Cols[j].H);
			}
		}
		FVector RowN[NumCols + 1][NumRows];
		for (int32 j = 0; j <= NumCols; ++j)
		{
			const FVector Radial = RadialDir(Cols[j].Phi);
			for (int32 r = 0; r < NumRows; ++r)
			{
				const int32 J0 = FMath::Max(j - 1, 0);
				const int32 J1 = FMath::Min(j + 1, NumCols);
				const int32 R0 = FMath::Max(r - 1, 0);
				const int32 R1 = FMath::Min(r + 1, NumRows - 1);
				const FVector DPhi = RowPts[J1][r] - RowPts[J0][r];
				const FVector DB = RowPts[j][R1] - RowPts[j][R0];
				const float B = RowB[r];
				// Shade normal: follows the trunk curve (radial) and tilts up on the lit upper face / down into
				// the shadowed cavity, so the gash reads as a curved cut surface instead of a flat plate.
				const float TiltUp = B > 0.36f ? 0.55f * B : 0.30f * B;
				const FVector Bias = (Radial + Up * TiltUp).GetSafeNormal();
				const FVector Analytic = NotchGridNormal(DPhi, DB, Bias);
				RowN[j][r] = (Analytic * 0.55 + Bias * 0.45).GetSafeNormal();
			}
		}
		for (int32 r = 0; r < NumRows - 1; ++r)
		{
			const float BTop = RowB[r];
			const float BBot = RowB[r + 1];
			const float AOTop = AOForRow(BTop);
			const float AOBot = AOForRow(BBot);
			for (int32 j = 0; j < NumCols; ++j)
			{
				const FCol& C0 = Cols[j];
				const FCol& C1 = Cols[j + 1];
				const float U0 = C0.ArcCm * TexScale + 3.0f;
				const float U1 = C1.ArcCm * TexScale + 3.0f;
				const float V00 = (Zc + BTop * C0.H) * TexScale;
				const float V10 = (Zc + BTop * C1.H) * TexScale;
				const float V11 = (Zc + BBot * C1.H) * TexScale;
				const float V01 = (Zc + BBot * C0.H) * TexScale;
				AppendQuadToSection(Buf, RowSection[r],
					RowPts[j][r], RowPts[j + 1][r], RowPts[j + 1][r + 1], RowPts[j][r + 1],
					RowN[j][r], RowN[j + 1][r], RowN[j + 1][r + 1], RowN[j][r + 1],
					Tang,
					FVector2D(U0, V00), FVector2D(U1, V10), FVector2D(U1, V11), FVector2D(U0, V01),
					AOTop, AOTop, AOBot, AOBot);
			}
		}

		// ---- 2) Dark bark rim ring: thin flush band from just inside the bark surface to the wood rim (top
		// and bottom). Width ~2 cm, lip <= 1 cm - it frames the gash, it is not a raised collar.
		const float OuterAngle = MouthHalfAngle * LipBorderAngle;
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const float Sign = Side == 0 ? 1.0f : -1.0f;
			const int32 RimRow = Side == 0 ? 0 : NumRows - 1;
			FVector StripPts[2][NumCols + 1];
			FVector StripN[2][NumCols + 1];
			for (int32 j = 0; j <= NumCols; ++j)
			{
				const float A = Cols[j].A;
				const float PhiO = A * OuterAngle;
				const float Shape = FMath::Pow(FMath::Max(0.0f, 1.0f - A * A), ShapePow);
				const float HOut = (MouthHalfHeight + LipBorderHeight) * Shape;
				StripPts[0][j] = CylPoint(PhiO, CollarOuterR, Zc + Sign * HOut);
				StripPts[1][j] = RowPts[j][RimRow];
			}
			for (int32 j = 0; j <= NumCols; ++j)
			{
				const int32 J0 = FMath::Max(j - 1, 0);
				const int32 J1 = FMath::Min(j + 1, NumCols);
				const FVector DPhi = StripPts[1][J1] - StripPts[1][J0] + (StripPts[0][J1] - StripPts[0][J0]);
				const FVector DAcross = StripPts[1][j] - StripPts[0][j];
				const FVector Fallback = (RadialDir(Cols[j].A * OuterAngle * 0.96f) + Up * (Sign * 0.14f)).GetSafeNormal();
				const FVector N = (NotchGridNormal(DPhi, DAcross, Fallback) * 0.5 + Fallback * 0.5).GetSafeNormal();
				StripN[0][j] = N;
				StripN[1][j] = N;
			}
			for (int32 j = 0; j < NumCols; ++j)
			{
				const float A0 = Cols[j].A;
				const float A1 = Cols[j + 1].A;
				const float PhiO0 = A0 * OuterAngle;
				const float PhiO1 = A1 * OuterAngle;
				const float Shape0 = FMath::Pow(FMath::Max(0.0f, 1.0f - A0 * A0), ShapePow);
				const float Shape1 = FMath::Pow(FMath::Max(0.0f, 1.0f - A1 * A1), ShapePow);
				const float ZOut0 = Zc + Sign * (MouthHalfHeight + LipBorderHeight) * Shape0;
				const float ZOut1 = Zc + Sign * (MouthHalfHeight + LipBorderHeight) * Shape1;
				const float U0 = PhiO0 * R * TexScale + 3.0f;
				const float U1 = PhiO1 * R * TexScale + 3.0f;
				const float VRim0 = (Zc + Sign * Cols[j].H) * TexScale;
				const float VRim1 = (Zc + Sign * Cols[j + 1].H) * TexScale;
				AppendQuadToSection(Buf, GNotchSectionBarkLip,
					StripPts[0][j], StripPts[0][j + 1], StripPts[1][j + 1], StripPts[1][j],
					StripN[0][j], StripN[0][j + 1], StripN[1][j + 1], StripN[1][j],
					Tang,
					FVector2D(U0, ZOut0 * TexScale), FVector2D(U1, ZOut1 * TexScale), FVector2D(U1, VRim1), FVector2D(U0, VRim0),
					0.45f, 0.45f, 0.85f, 0.85f);
			}
		}
	}

	/**
	 * Weathered sawn butt end (radius ~0.84 x base ring): closes the open bottom of the trunk mesh and hides
	 * the hollow interior. Buffer sections 0 = heartwood rings, 1 = mid rings, 2 = dark rim ring + radial
	 * cracks + a short dark inner sleeve that plugs the ring gap up to the bark wall. RebuildButtCap maps
	 * component sections 0..2 to palette entries GPaletteButtCore / GPaletteButtMid / GPaletteButtRim.
	 */
	void BuildButtCapMeshData(float RadiusCm, FNotchBuffers& Buf)
	{
		constexpr int32 Segs = 22;
		constexpr int32 NumRings = 6;
		const float Rc = FMath::Clamp(RadiusCm, 4.0f, 260.0f);
		const FVector Origin(0.0f, 0.0f, 0.5f);
		const FVector Normal(0.0f, 0.0f, -1.0f); // local -Z: faces away from the trunk (towards the stump once felled)
		const float TexScale = 1.0f / 25.0f;
		const FProcMeshTangent Tan(FVector(1.0f, 0.0f, 0.0f), false);
		const float RingR[NumRings] = { 0.0f, 0.34f, 0.60f, 0.80f, 0.93f, 1.0f };
		const float RingAO[NumRings] = { 0.96f, 0.90f, 0.80f, 0.66f, 0.42f, 0.24f };
		const int32 RingSection[NumRings - 1] = { 0, 0, 1, 1, 2 }; // heartwood / mid / dark rim

		auto AddCapTri = [&](int32 Section, FVector A, FVector B, FVector C, float BA, float BB, float BC, const FVector& Nrm)
		{
			const FVector FaceN = FVector::CrossProduct(C - A, B - A);
			if (FaceN.Size() < 1e-3)
			{
				return;
			}
			if (FVector::DotProduct(FaceN, Nrm) < 0.0)
			{
				Swap(B, C);
				Swap(BB, BC);
			}
			const int32 Base = Buf.V[Section].Num();
			const FVector Ps[3] = { A, B, C };
			const float Bs[3] = { BA, BB, BC };
			for (int32 k = 0; k < 3; ++k)
			{
				Buf.V[Section].Add(Ps[k]);
				Buf.N[Section].Add(Nrm);
				Buf.UV[Section].Add(FVector2D(0.5f + Ps[k].X * TexScale, 0.5f + Ps[k].Y * TexScale));
				Buf.Col[Section].Add(FLinearColor(0.0f, 0.0f, Bs[k], 1.0f));
				Buf.Tan[Section].Add(Tan);
			}
			Buf.Tri[Section].Add(Base);
			Buf.Tri[Section].Add(Base + 1);
			Buf.Tri[Section].Add(Base + 2);
		};

		// 1) Concentric end-grain rings with a strong radial AO ramp (bright core -> near-black rim).
		for (int32 Ring = 0; Ring < NumRings - 1; ++Ring)
		{
			const int32 Section = RingSection[Ring];
			const float Ra = RingR[Ring] * Rc;
			const float Rb = RingR[Ring + 1] * Rc;
			for (int32 i = 0; i < Segs; ++i)
			{
				const float A0 = 2.0f * PI * static_cast<float>(i) / static_cast<float>(Segs);
				const float A1 = 2.0f * PI * static_cast<float>(i + 1) / static_cast<float>(Segs);
				const FVector D0(FMath::Cos(A0), FMath::Sin(A0), 0.0f);
				const FVector D1(FMath::Cos(A1), FMath::Sin(A1), 0.0f);
				const FVector P00 = Origin + D0 * Ra;
				const FVector P01 = Origin + D1 * Ra;
				const FVector P10 = Origin + D0 * Rb;
				const FVector P11 = Origin + D1 * Rb;
				AddCapTri(Section, P00, P10, P11, RingAO[Ring], RingAO[Ring + 1], RingAO[Ring + 1], Normal);
				AddCapTri(Section, P00, P11, P01, RingAO[Ring], RingAO[Ring + 1], RingAO[Ring], Normal);
			}
		}

		// 2) A few dark radial drying cracks (thin tapered strips slightly in front of the cap face).
		const float CrackAngles[6] = { 12.0f, 68.0f, 127.0f, 196.0f, 253.0f, 311.0f };
		const float CrackBend[6] = { 0.07f, -0.05f, 0.06f, -0.08f, 0.05f, -0.06f };
		const float CrackStart[6] = { 0.085f, 0.07f, 0.10f, 0.075f, 0.09f, 0.065f };
		const float CrackEnd[6] = { 0.88f, 0.92f, 0.86f, 0.90f, 0.84f, 0.91f };
		constexpr int32 CrackSegs = 3;
		const FVector CrackOrigin(0.0f, 0.0f, 0.40f);
		for (int32 c = 0; c < 6; ++c)
		{
			const float BaseAng = FMath::DegreesToRadians(CrackAngles[c]);
			const float R0 = CrackStart[c] * Rc;
			const float R1 = CrackEnd[c] * Rc;
			float PrevA = 0.0f;
			float PrevB = 0.0f;
			float PrevR = R0;
			for (int32 s = 0; s <= CrackSegs; ++s)
			{
				const float T = static_cast<float>(s) / static_cast<float>(CrackSegs);
				const float Rad = FMath::Lerp(R0, R1, T);
				const float Mid = BaseAng + CrackBend[c] * FMath::Sin(PI * T);
				const float HalfW = FMath::Lerp(0.050f, 0.008f, T);
				const float AngA = Mid - HalfW;
				const float AngB = Mid + HalfW;
				const FVector Pa = CrackOrigin + FVector(FMath::Cos(AngA), FMath::Sin(AngA), 0.0f) * Rad;
				const FVector Pb = CrackOrigin + FVector(FMath::Cos(AngB), FMath::Sin(AngB), 0.0f) * Rad;
				if (s > 0)
				{
					const FVector Pa0 = CrackOrigin + FVector(FMath::Cos(PrevA), FMath::Sin(PrevA), 0.0f) * PrevR;
					const FVector Pb0 = CrackOrigin + FVector(FMath::Cos(PrevB), FMath::Sin(PrevB), 0.0f) * PrevR;
					AddCapTri(2, Pa0, Pb0, Pb, 0.30f, 0.30f, 0.30f, Normal);
					AddCapTri(2, Pa0, Pb, Pa, 0.30f, 0.30f, 0.30f, Normal);
				}
				PrevA = AngA;
				PrevB = AngB;
				PrevR = Rad;
			}
		}

		// 3) Dark inner sleeve: from the cap rim (z = 0.5 cm) into the trunk (z = +12 cm), flaring to 1.20 Rc
		// (= the base ring radius) so it meets the bark wall from inside without poking through the flare,
		// hiding the ring gap left by the smaller cap radius.
		{
			const float SleeveZ0 = 0.5f;
			const float SleeveZ1 = 12.0f;
			const float SleeveR0 = Rc;
			const float SleeveR1 = Rc * 1.20f;
			for (int32 i = 0; i < Segs; ++i)
			{
				const float A0 = 2.0f * PI * static_cast<float>(i) / static_cast<float>(Segs);
				const float A1 = 2.0f * PI * static_cast<float>(i + 1) / static_cast<float>(Segs);
				const FVector D0(FMath::Cos(A0), FMath::Sin(A0), 0.0f);
				const FVector D1(FMath::Cos(A1), FMath::Sin(A1), 0.0f);
				const FVector P00 = D0 * SleeveR0 + FVector(0.0f, 0.0f, SleeveZ0);
				const FVector P01 = D1 * SleeveR0 + FVector(0.0f, 0.0f, SleeveZ0);
				const FVector P10 = D0 * SleeveR1 + FVector(0.0f, 0.0f, SleeveZ1);
				const FVector P11 = D1 * SleeveR1 + FVector(0.0f, 0.0f, SleeveZ1);
				const FVector N0 = (-D0 - FVector(0.0f, 0.0f, 0.30f)).GetSafeNormal();
				const FVector N1 = (-D1 - FVector(0.0f, 0.0f, 0.30f)).GetSafeNormal();
				AppendQuadToSection(Buf, 2, P00, P01, P11, P10, N0, N0, N1, N1, FVector(1.0f, 0.0f, 0.0f),
					FVector2D(0.0f, 0.0f), FVector2D(0.2f, 0.0f), FVector2D(0.2f, 0.5f), FVector2D(0.0f, 0.5f),
					0.35f, 0.35f, 0.15f, 0.15f);
			}
		}
	}
}

// ============================================================================ Construction

AExoTreeActor::AExoTreeActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
	bReplicates = false;
	SetCanBeDamaged(false);
	SetActorTickEnabled(false);
	SetLifeSpan(0.0f); // lives until the subsystem destroys it on chunk unload

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);

	TreeMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("TreeMesh"));
	TreeMesh->SetupAttachment(Root);
	TreeMesh->SetMobility(EComponentMobility::Movable);
	TreeMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TreeMesh->SetGenerateOverlapEvents(false);
	TreeMesh->SetCanEverAffectNavigation(false);
	TreeMesh->SetCastShadow(true);
	TreeMesh->bUseAsOccluder = false;
	TreeMesh->SetReceivesDecals(true);

	TrunkCollision = CreateDefaultSubobject<UCapsuleComponent>(TEXT("TrunkCollision"));
	TrunkCollision->SetupAttachment(Root);
	TrunkCollision->SetMobility(EComponentMobility::Movable);
	TrunkCollision->InitCapsuleSize(25.0f, 100.0f);
	TrunkCollision->SetCollisionProfileName(TEXT("BlockAll"));
	TrunkCollision->SetCollisionObjectType(ECC_WorldStatic);
	TrunkCollision->SetCollisionResponseToAllChannels(ECR_Block);
	TrunkCollision->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	TrunkCollision->SetGenerateOverlapEvents(false);
	TrunkCollision->SetCanEverAffectNavigation(false);
	TrunkCollision->SetHiddenInGame(true);
	// Collision stays off until a standing / felled configuration enables it.
	TrunkCollision->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	Effects = CreateDefaultSubobject<UExoVegetationEffectsComponent>(TEXT("Effects"));
}

// ============================================================================ Visual mesh

void AExoTreeActor::ApplyTreeMeshVisual(uint8 InSpecies, uint8 InVariant, float InScale)
{
	if (!TreeMesh)
	{
		return;
	}
	const EVegetationSpecies SpeciesEnum = ClampSpecies(InSpecies);
	const float SafeScale = FMath::Clamp(InScale, 0.15f, 4.0f);

	FExoVegetationRenderLibrary::EnsureLoaded();
	const FExoVegetationRenderLibrary::FMeshEntry Entry = FExoVegetationRenderLibrary::GetMeshEntry(SpeciesEnum, InVariant, /*bLow*/ false);
	UStaticMesh* Mesh = Entry.MeshPath.IsEmpty() ? nullptr : FExoVegetationRenderLibrary::LoadMesh(Entry.MeshPath);
	if (Mesh)
	{
		TreeMesh->SetStaticMesh(Mesh);
		TreeMesh->EmptyOverrideMaterials(); // use the materials that came with the manifest mesh
		// Frostscape-native trees (Hemlock): re-skin with our calm-wind material instances (same shared table as
		// the HISM visuals) so standing, chopped and felled hemlocks render with our materials and slow wind.
		if (FExoVegetationRenderLibrary::IsFrostscapeOverrideMesh(Entry.MeshPath))
		{
			FExoVegetationRenderLibrary::ApplyFrostscapeMaterialOverrides(TreeMesh);
		}
		// Same convention as the HISM visuals (AExoVegetationWorldActor::AddInstanceInternal): instance
		// scale = Scale * manifest Entry.Scale (normalises large source meshes such as the Frostscape
		// hemlocks); ground offset is a world-space lift in cm at the base contact point (not scaled).
		const float EntryScale = FMath::Clamp(Entry.Scale, 0.05f, 20.0f);
		const float MeshScale = FMath::Clamp(SafeScale * EntryScale, 0.05f, 8.0f);
		TreeMesh->SetRelativeScale3D(FVector(MeshScale));
		TreeMesh->SetRelativeLocation(FVector(0.0, 0.0, Entry.GroundOffsetCm));
		TreeMesh->SetVisibility(true);
		bFallbackTrunkMesh = false;
		RebuildButtCap();
		return;
	}

	// Fallback (manifest / assets missing): plain scaled engine cylinder trunk sized to the gameplay metrics.
	bFallbackTrunkMesh = true;
	if (!FallbackCylinderMesh)
	{
		FallbackCylinderMesh = LoadObject<UStaticMesh>(nullptr, GCylinderMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
	if (!FallbackCylinderMesh)
	{
		TreeMesh->SetVisibility(false);
		RebuildButtCap();
		return;
	}
	if (!BarkFallbackMaterial)
	{
		if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
		{
			UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Base, this);
			if (MID)
			{
				MID->SetVectorParameterValue(FName(TEXT("Color")), GBarkFallbackColor);
			}
			BarkFallbackMaterial = MID;
		}
	}

	TreeMesh->SetStaticMesh(FallbackCylinderMesh);
	const float DiameterScale = FMath::Clamp((2.0f * TreeTrunkRadiusCm) / 100.0f, 0.06f, 4.0f);
	const float HeightScale = FMath::Clamp(TreeHeightCm / 100.0f, 0.5f, 60.0f);
	TreeMesh->SetRelativeScale3D(FVector(DiameterScale, DiameterScale, HeightScale));
	TreeMesh->SetRelativeLocation(FVector(0.0, 0.0, TreeHeightCm * 0.5));
	if (BarkFallbackMaterial)
	{
		TreeMesh->SetMaterial(0, BarkFallbackMaterial);
	}
	TreeMesh->SetVisibility(true);
	RebuildButtCap();
}

// ============================================================================ Collision helpers

void AExoTreeActor::DisableTrunkCollision()
{
	if (TrunkCollision)
	{
		TrunkCollision->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
}

void AExoTreeActor::ConfigureStandingCollision()
{
	if (!TrunkCollision)
	{
		return;
	}
	// Lower 90% of the trunk blocks the player (camera/character) while the tree is standing.
	const float Radius = FMath::Clamp(TreeTrunkRadiusCm * 0.85f, 6.0f, 160.0f);
	const float HalfHeight = FMath::Max(FMath::Clamp(TreeHeightCm * 0.45f, 40.0f, 2400.0f), Radius + 2.0f);
	TrunkCollision->SetCapsuleSize(Radius, HalfHeight, true);
	TrunkCollision->SetRelativeLocationAndRotation(FVector(0.0, 0.0, HalfHeight), FRotator::ZeroRotator);
	TrunkCollision->SetCollisionObjectType(ECC_WorldStatic);
	TrunkCollision->SetCollisionResponseToAllChannels(ECR_Block);
	TrunkCollision->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	TrunkCollision->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	TrunkCollision->SetGenerateOverlapEvents(false);
}

void AExoTreeActor::ConfigureFelledCollision()
{
	if (!TrunkCollision)
	{
		return;
	}
	// The root now lies on the ground with its local +Z pointing along the fall direction, so a
	// capsule at (0, 0, HalfHeight) spans from the base pivot along the fallen trunk.
	const float Radius = FMath::Clamp(TreeTrunkRadiusCm * 0.9f, 6.0f, 160.0f);
	const float SpanLength = FMath::Clamp(FMath::Min(TreeHeightCm * 0.70f, 900.0f), 140.0f, 900.0f);
	const float HalfHeight = FMath::Max(SpanLength * 0.5f, Radius + 2.0f);
	TrunkCollision->SetCapsuleSize(Radius, HalfHeight, true);
	TrunkCollision->SetRelativeLocationAndRotation(FVector(0.0, 0.0, HalfHeight), FRotator::ZeroRotator);
	TrunkCollision->SetCollisionObjectType(ECC_WorldStatic);
	// Blocks characters (Pawn), physics bodies, visibility and everything else.
	TrunkCollision->SetCollisionResponseToAllChannels(ECR_Block);
	TrunkCollision->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	TrunkCollision->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	TrunkCollision->SetGenerateOverlapEvents(false);
}

// ============================================================================ Notch meshes

float AExoTreeActor::ClampNotchZ(float InZ) const
{
	return FMath::Clamp(InZ, 35.0f, FMath::Max(40.0f, TreeHeightCm - 100.0f));
}

float AExoTreeActor::ComputeNotchVisualRadiusCm(float LocalZcm) const
{
	const float Rg = FMath::Clamp(TreeTrunkRadiusCm, 4.0f, 200.0f);
	if (bFallbackTrunkMesh)
	{
		return Rg;
	}
	const EVegetationSpecies SpeciesEnum = ClampSpecies(Species);
	const FTrunkVisualProfile& P = GetTrunkVisualProfile(SpeciesEnum);
	const float Z = FMath::Max(0.0f, LocalZcm);
	if (FExoVegetationSpeciesRegistry::Get(SpeciesEnum).bConifer)
	{
		// Conifers = Frostscape hemlock meshes normalised to species size: visible trunk radius at chest
		// height (120..160 cm) is ~0.75..0.85 x base radius. Keep the species taper shape but anchor it
		// at 0.80 x the gameplay base radius at chest height (so the bite matches the hemlock trunk).
		const float ShapeZ = ComputeTrunkShapeCm(P, TreeScale, Z);
		const float ShapeChest = FMath::Max(ComputeTrunkShapeCm(P, TreeScale, GConiferChestHeightCm), 1e-3f);
		const float R = GConiferChestRadiusFrac * Rg * (ShapeZ / ShapeChest);
		return FMath::Clamp(R, Rg * 0.22f, Rg * 1.15f);
	}
	const float Rv = ComputeTrunkVisualRadiusCm(P, TreeScale, Z);
	// Guard against inconsistent gameplay radius data (direct SnapFelled defaults, extreme sizes).
	return FMath::Clamp(Rv, Rg * 0.5f, Rg * 1.35f);
}

UMaterialInterface* AExoTreeActor::GetNotchSectionMaterial(int32 Section)
{
	Section = FMath::Clamp(Section, 0, GNotchPaletteCount - 1);
	if (NotchSectionMaterials.Num() < GNotchPaletteCount)
	{
		NotchSectionMaterials.SetNum(GNotchPaletteCount);
	}
	if (NotchSectionMaterials[Section])
	{
		return NotchSectionMaterials[Section];
	}

	// Absolute BaseColorTint overrides on top of MI_CutWood (Wood095 scan). The gash relies on value
	// contrast: only the sunlit upper chop face is pale fresh wood; the cavity is near-black deep brown
	// (reads as a hole); the butt end is a dark weathered sawn face, always darker than the chop wood.
	static const FLinearColor Tints[GNotchPaletteCount] = {
		FLinearColor(1.00f, 0.86f, 0.64f, 1.0f),  // 0 fresh pale wood (sunlit upper chop face only)
		FLinearColor(0.19f, 0.13f, 0.08f, 1.0f),  // 1 dark brown (transition + lower rim of the gash)
		FLinearColor(0.060f, 0.038f, 0.022f, 1.0f), // 2 deep shadowed cavity
		FLinearColor(0.10f, 0.07f, 0.045f, 1.0f), // 3 dark bark rim ring
		FLinearColor(0.020f, 0.013f, 0.008f, 1.0f), // 4 near-black apex void
		FLinearColor(0.42f, 0.34f, 0.24f, 1.0f),  // 5 butt end heartwood
		FLinearColor(0.30f, 0.24f, 0.17f, 1.0f),  // 6 butt end mid rings
		FLinearColor(0.14f, 0.10f, 0.07f, 1.0f)   // 7 butt end rim, cracks, inner sleeve
	};
	// Shadowed palette entries are also made rough / desaturated so they read as a dark hollow instead of
	// a glossy brown surface (parameters exist on M_ExoTreeBark; ignored by the BasicShapeMaterial fallback).
	auto TuneShadow = [Section](UMaterialInstanceDynamic* MID)
	{
		if (!MID)
		{
			return;
		}
		if (Section == GNotchSectionDeepWood || Section == GNotchSectionApexVoid)
		{
			MID->SetScalarParameterValue(FName(TEXT("RoughnessBias")), 0.18f);
			MID->SetScalarParameterValue(FName(TEXT("Desaturation")), 0.55f);
			MID->SetScalarParameterValue(FName(TEXT("AOStrength")), 1.0f);
		}
		else if (Section == GNotchSectionBarkLip || Section == GNotchSectionMidWood || Section == GPaletteButtRim)
		{
			MID->SetScalarParameterValue(FName(TEXT("RoughnessBias")), 0.10f);
			MID->SetScalarParameterValue(FName(TEXT("Desaturation")), 0.35f);
		}
	};

	if (UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, GCutWoodMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
	{
		if (UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Parent, this))
		{
			MID->SetVectorParameterValue(FName(TEXT("BaseColorTint")), Tints[Section]);
			TuneShadow(MID);
			NotchSectionMaterials[Section] = MID;
			return MID;
		}
	}

	// Fallback: BasicShapeMaterial MID with the same warm-wood palette (matches MI_CutWood's intent).
	if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
	{
		if (UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Base, this))
		{
			const FLinearColor& T = Tints[Section];
			MID->SetVectorParameterValue(FName(TEXT("Color")), FLinearColor(T.R * GWoodFallbackColor.R, T.G * GWoodFallbackColor.G, T.B * GWoodFallbackColor.B, 1.0f));
			NotchSectionMaterials[Section] = MID;
			return MID;
		}
	}
	return nullptr;
}

UProceduralMeshComponent* AExoTreeActor::EnsureNotchMesh(int32 Index)
{
	if (Index < 0 || Index >= MaxNotches || !Root)
	{
		return nullptr;
	}
	while (NotchMeshes.Num() <= Index)
	{
		NotchMeshes.Add(nullptr);
	}
	if (NotchMeshes[Index])
	{
		return NotchMeshes[Index];
	}

	UProceduralMeshComponent* Comp = NewObject<UProceduralMeshComponent>(this, NAME_None, RF_Transient);
	if (!Comp)
	{
		return nullptr;
	}
	// Notch visuals: no collision, no async cooking; they DO cast shadows so the raised rim / recessed
	// cut read as real relief under direct sunlight.
	Comp->bUseAsyncCooking = false;
	Comp->bUseComplexAsSimpleCollision = false;
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCastShadow(true);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetupAttachment(Root);
	AddInstanceComponent(Comp);
	Comp->RegisterComponent();
	Comp->SetRelativeTransform(FTransform::Identity);
	NotchMeshes[Index] = Comp;
	return Comp;
}

UProceduralMeshComponent* AExoTreeActor::EnsureButtCapMesh()
{
	if (ButtCapMesh || !Root)
	{
		return ButtCapMesh;
	}
	UProceduralMeshComponent* Comp = NewObject<UProceduralMeshComponent>(this, NAME_None, RF_Transient);
	if (!Comp)
	{
		return nullptr;
	}
	Comp->bUseAsyncCooking = false;
	Comp->bUseComplexAsSimpleCollision = false;
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetGenerateOverlapEvents(false);
	Comp->SetCastShadow(false);
	Comp->SetCanEverAffectNavigation(false);
	Comp->SetupAttachment(Root);
	AddInstanceComponent(Comp);
	Comp->RegisterComponent();
	Comp->SetRelativeTransform(FTransform::Identity);
	ButtCapMesh = Comp;
	return Comp;
}

void AExoTreeActor::RebuildButtCap()
{
	UProceduralMeshComponent* Mesh = EnsureButtCapMesh();
	if (!Mesh)
	{
		return;
	}
	const EVegetationSpecies SpeciesEnum = ClampSpecies(Species);
	const float Rg = FMath::Clamp(TreeTrunkRadiusCm, 4.0f, 200.0f);
	// The sawn end covers 0.84 x the trunk base ring (the dark inner sleeve plugs the remaining ring gap).
	constexpr float CapRadiusFrac = 0.84f;
	float BaseRingRadius;
	if (bFallbackTrunkMesh)
	{
		BaseRingRadius = Rg;
	}
	else if (FExoVegetationSpeciesRegistry::Get(SpeciesEnum).bConifer)
	{
		// Hemlock base radius == gameplay base radius (chest height is 0.80 x base).
		BaseRingRadius = Rg * 1.02f;
	}
	else
	{
		// Broadleaf procedural meshes: base ring = un-flared r0 + flare (see generator).
		BaseRingRadius = ComputeTrunkBaseOpeningRadiusCm(GetTrunkVisualProfile(SpeciesEnum), TreeScale);
	}
	FNotchBuffers Buf;
	BuildButtCapMeshData(BaseRingRadius * CapRadiusFrac, Buf);
	if (!Buf.HasGeometry())
	{
		Mesh->ClearAllMeshSections();
		Mesh->SetVisibility(false);
		return;
	}
	Mesh->SetVisibility(true);
	for (int32 Section = 0; Section < GButtCapNumSections; ++Section)
	{
		if (Buf.V[Section].Num() == 0 || Buf.Tri[Section].Num() == 0)
		{
			Mesh->ClearMeshSection(Section);
			continue;
		}
		Mesh->CreateMeshSection_LinearColor(Section, Buf.V[Section], Buf.Tri[Section], Buf.N[Section], Buf.UV[Section], Buf.Col[Section], Buf.Tan[Section], /*bCreateCollision*/ false, /*bSRGBConversion*/ false);
		if (UMaterialInterface* Mat = GetNotchSectionMaterial(GPaletteButtCore + Section))
		{
			Mesh->SetMaterial(Section, Mat);
		}
	}
}

void AExoTreeActor::ClearNotches()
{
	NotchRecords.Reset();
	for (UProceduralMeshComponent* Mesh : NotchMeshes)
	{
		if (Mesh)
		{
			Mesh->ClearAllMeshSections();
			Mesh->SetVisibility(false);
		}
	}
}

void AExoTreeActor::AddOrUpdateNotch(float HitHeightCm, float HitYawDegrees, uint8 Stage)
{
	if (Stage == 0)
	{
		ClearNotches();
		return;
	}

	const float CenterZ = ClampNotchZ(HitHeightCm > 0.0f ? HitHeightCm : 120.0f);
	const float WorldYaw = FRotator::NormalizeAxis(HitYawDegrees);
	// Stage 1..4 -> growth 0.30..1.0 (thin shallow bite -> deep felling wedge).
	const float Growth = NotchGrowthForStage(Stage);

	// A hit within ~28 degrees and ~45 cm of the newest notch deepens the same cut; otherwise it
	// opens a new notch next to it. Older notches freeze at the size they had when the axe moved on.
	bool bMatchedNewest = false;
	if (NotchRecords.Num() > 0)
	{
		FNotchRecord& Newest = NotchRecords.Last();
		const float DYaw = FMath::Abs(FRotator::NormalizeAxis(WorldYaw - Newest.WorldHitYawDegrees));
		if (DYaw <= 28.0f && FMath::Abs(CenterZ - Newest.CenterZ) <= 45.0f)
		{
			Newest.WorldHitYawDegrees = WorldYaw;
			Newest.CenterZ = CenterZ;
			Newest.Growth = FMath::Max(Newest.Growth, Growth);
			bMatchedNewest = true;
		}
	}
	if (!bMatchedNewest)
	{
		FNotchRecord Rec;
		Rec.WorldHitYawDegrees = WorldYaw;
		Rec.CenterZ = CenterZ;
		Rec.Growth = Growth;
		NotchRecords.Add(Rec);
		while (NotchRecords.Num() > MaxNotches)
		{
			NotchRecords.RemoveAt(0); // drop the oldest cut (component slots are rebuilt in order)
		}
	}
	RebuildNotchMeshes();
}

void AExoTreeActor::RebuildNotchMeshes()
{
	if (!Root)
	{
		return;
	}

	for (int32 i = 0; i < NotchRecords.Num(); ++i)
	{
		UProceduralMeshComponent* Mesh = EnsureNotchMesh(i);
		if (!Mesh)
		{
			continue;
		}
		const FNotchRecord& Rec = NotchRecords[i];
		const float VisualRadius = ComputeNotchVisualRadiusCm(Rec.CenterZ);
		FNotchBuffers Buf;
		BuildNotchMeshData(VisualRadius, TreeHeightCm, Rec.WorldHitYawDegrees, TreeYawDegrees, Rec.CenterZ, Rec.Growth, Buf);
		if (!Buf.HasGeometry())
		{
			Mesh->ClearAllMeshSections();
			Mesh->SetVisibility(false);
			continue;
		}
		Mesh->SetVisibility(true);
		for (int32 Section = 0; Section < GNotchNumSections; ++Section)
		{
			if (Buf.V[Section].Num() == 0 || Buf.Tri[Section].Num() == 0)
			{
				Mesh->ClearMeshSection(Section);
				continue;
			}
			Mesh->CreateMeshSection_LinearColor(Section, Buf.V[Section], Buf.Tri[Section], Buf.N[Section], Buf.UV[Section], Buf.Col[Section], Buf.Tan[Section], /*bCreateCollision*/ false, /*bSRGBConversion*/ false);
			if (UMaterialInterface* Mat = GetNotchSectionMaterial(Section))
			{
				Mesh->SetMaterial(Section, Mat);
			}
		}
	}

	// Hide unused slots.
	for (int32 i = NotchRecords.Num(); i < NotchMeshes.Num(); ++i)
	{
		if (NotchMeshes[i])
		{
			NotchMeshes[i]->ClearAllMeshSections();
			NotchMeshes[i]->SetVisibility(false);
		}
	}
}

// ============================================================================ Effects

void AExoTreeActor::SpawnHitEffects(float CenterZ, float LocalOutYawRad, uint8 Stage, float NewHealth)
{
	const FRotator TreeRot(0.0f, TreeYawDegrees, 0.0f);
	const FVector LocalOut(FMath::Cos(LocalOutYawRad), FMath::Sin(LocalOutYawRad), 0.0);
	const FVector WorldOut = TreeRot.RotateVector(LocalOut).GetSafeNormal();
	// Emit chips from the visible bite surface (visual trunk radius, not the gameplay capsule radius).
	const FVector WorldPoint = GetActorLocation() + WorldOut * (ComputeNotchVisualRadiusCm(CenterZ) + 2.0f) + FVector(0.0, 0.0, CenterZ);

	if (Effects)
	{
		const uint8 Seed = static_cast<uint8>((TreeId ^ (static_cast<uint64>(Stage) * 131u) ^ (static_cast<uint64>(FMath::RoundToInt(CenterZ)) * 7u)) & 0xFFu);
		Effects->SpawnChips(WorldPoint, WorldOut, FMath::RandRange(10, 16), EExoVegChipStyle::Wood, Seed, 1.0f);
	}

	// Slightly in front of the surface (towards the attacker) so the chop reads clearly.
	const FVector SfxLoc = WorldPoint - WorldOut * 12.0f;
	ExoVegAudio::PlayRandomVegSound(this, TEXT("S_Chop_Wood"), 1, 3, SfxLoc, 0.95f);
	if (NewHealth <= 0.01f || Stage >= 4)
	{
		ExoVegAudio::PlayRandomVegSound(this, TEXT("S_Chop_Break"), 1, 2, WorldPoint, 1.0f);
	}
}

void AExoTreeActor::PlayImpactEffects(const FVector& RestLocation, const FRotator& RestRotation)
{
	// Local +Z of the felled actor lies along the fallen trunk; flatten it for the ground burst.
	const FVector TrunkDir = RestRotation.RotateVector(FVector::UpVector);
	FVector FlatDir(TrunkDir.X, TrunkDir.Y, 0.0);
	if (!FlatDir.Normalize())
	{
		FlatDir = FRotator(0.0f, FallYawDegrees, 0.0f).Vector();
	}
	if (Effects)
	{
		const uint8 Seed = static_cast<uint8>((TreeId ^ 0x5Au) & 0xFFu);
		Effects->SpawnFallImpactBurst(RestLocation, FlatDir, TreeHeightCm, TreeTrunkRadiusCm, 26, Seed);
	}
	const FVector SfxLoc = RestLocation + FlatDir * FMath::Min(TreeHeightCm * 0.30f, 500.0f) + FVector(0.0, 0.0, 30.0);
	ExoVegAudio::PlayRandomVegSound(this, TEXT("S_TreeImpact"), 1, 2, SfxLoc, 1.0f, 0.05f);
}

// ============================================================================ InitStanding

void AExoTreeActor::InitStanding(uint64 InTreeId, uint8 InSpecies, uint8 InVariant, const FVector& InBaseLocationCm, float YawDegrees, float InScale, float InHeightCm, float InTrunkRadiusCm, float InMaxHealth, float InHealth, uint8 InDamageStage, float InLastHitHeightCm, float InLastHitYawDegrees)
{
	const bool bDifferentTree = (TreeId != InTreeId);
	TreeId = InTreeId;
	Species = InSpecies;
	Variant = InVariant;
	TreeScale = FMath::Clamp(InScale, 0.15f, 4.0f);
	TreeHeightCm = FMath::Clamp(InHeightCm, 80.0f, 6000.0f);
	TreeTrunkRadiusCm = FMath::Clamp(InTrunkRadiusCm, 4.0f, 200.0f);
	TreeYawDegrees = FRotator::NormalizeAxis(YawDegrees);
	MaxHealth = FMath::Max(1.0f, InMaxHealth);
	Health = FMath::Clamp(InHealth, 0.0f, MaxHealth);
	DamageStage = InDamageStage;
	LastHitHeightCm = InLastHitHeightCm;
	LastHitYawDegrees = FRotator::NormalizeAxis(InLastHitYawDegrees);
	BaseLocationCm = InBaseLocationCm;

	State = EExoTreeActorState::Standing;
	SetActorTickEnabled(false);
	bFallPlayEffects = false;
	bSettledNotified = false;
	bFallSoundPlayed = false;

	if (bDifferentTree)
	{
		// Re-used actor: drop state that belonged to the previous tree.
		NotchRecords.Reset();
		TreeMesh->SetStaticMesh(nullptr);
	}
	SetActorLocationAndRotation(BaseLocationCm, FRotator(0.0f, TreeYawDegrees, 0.0f), false, nullptr, ETeleportType::TeleportPhysics);
	ApplyTreeMeshVisual(Species, Variant, TreeScale);
	ConfigureStandingCollision();

	// Rebuild the visible chop state from the authoritative fields (used for live hits, late join, reload).
	// LastHitHeightCm > 0 means the tree was actually chopped; falling trees that lost their root support
	// arrive here with Stage = 4 and LastHitHeightCm = 0 and must not show a fake axe cut.
	ClearNotches();
	if (DamageStage > 0 && InLastHitHeightCm > 0.0f)
	{
		AddOrUpdateNotch(LastHitHeightCm, LastHitYawDegrees, DamageStage);
	}

	UE_LOG(LogExoWorld, Verbose, TEXT("TreeActor %016llx standing: %s v%u yaw=%.0f hp=%.0f/%.0f stage=%u hitZ=%.0f hitYaw=%.0f visualR=%.1f"),
		static_cast<unsigned long long>(TreeId), *FExoVegetationSpeciesRegistry::GetKey(ClampSpecies(Species)), Variant,
		TreeYawDegrees, Health, MaxHealth, DamageStage, LastHitHeightCm, LastHitYawDegrees,
		ComputeNotchVisualRadiusCm(ClampNotchZ(LastHitHeightCm > 0.0f ? LastHitHeightCm : 120.0f)));
}

// ============================================================================ ApplyDamageVisual

void AExoTreeActor::ApplyDamageVisual(float InHealth, float InMaxHealth, uint8 InStage, float InHitHeightCm, float InHitYawDegrees, bool bPlayEffects)
{
	if (InMaxHealth > 0.0f)
	{
		MaxHealth = InMaxHealth;
	}
	Health = FMath::Clamp(InHealth, 0.0f, FMath::Max(MaxHealth, 1.0f));
	DamageStage = InStage;

	if (State != EExoTreeActorState::Standing)
	{
		// Falling / felled trees are driven by the fall animation, not by further hit notches.
		return;
	}

	const float HitZ = ClampNotchZ(InHitHeightCm > 0.0f ? InHitHeightCm : 120.0f);
	const float HitYaw = FRotator::NormalizeAxis(InHitYawDegrees);
	LastHitHeightCm = HitZ;
	LastHitYawDegrees = HitYaw;

	AddOrUpdateNotch(HitZ, HitYaw, InStage);

	if (bPlayEffects)
	{
		// HitYawDegrees = world yaw from the trunk centre towards the hit point (attacker side).
		const float LocalOutYawRad = FMath::DegreesToRadians(FRotator::NormalizeAxis(HitYaw - TreeYawDegrees));
		SpawnHitEffects(HitZ, LocalOutYawRad, InStage, Health);
	}
}

// ============================================================================ BeginFalling / Tick / FinishFall

bool AExoTreeActor::ResolveFallRest(FVector& OutLoc, FRotator& OutRot) const
{
	// Shared deterministic terrain resolver (pure SDF sampling); false when the subsystem/world is not ready.
	if (UVegetationSubsystem* Veg = UVegetationSubsystem::Get(this))
	{
		if (Veg->IsWorldInitialized())
		{
			return Veg->ComputeFelledRestTransform(ClampSpecies(Species), TreeHeightCm, TreeTrunkRadiusCm, BaseLocationCm, FallYawDegrees, OutLoc, OutRot);
		}
	}
	return false;
}

void AExoTreeActor::BeginFalling(uint64 InTreeId, uint8 InSpecies, uint8 InVariant, const FVector& InBaseLocationCm, float YawDegrees, float InScale, float HeightCm, float TrunkRadiusCm, float InFallYawDegrees, uint8 InCause, bool bPlayEffects)
{
	const bool bTreeChanged = (TreeId != InTreeId);
	if (bTreeChanged)
	{
		ClearNotches();
		if (TreeMesh)
		{
			TreeMesh->SetStaticMesh(nullptr);
		}
		LastHitHeightCm = 0.0f;
		LastHitYawDegrees = 0.0f;
	}

	TreeId = InTreeId;
	Species = InSpecies;
	Variant = InVariant;
	TreeScale = FMath::Clamp(InScale, 0.15f, 4.0f);
	TreeHeightCm = FMath::Clamp(HeightCm, 80.0f, 6000.0f);
	TreeTrunkRadiusCm = FMath::Clamp(TrunkRadiusCm, 4.0f, 200.0f);
	TreeYawDegrees = FRotator::NormalizeAxis(YawDegrees);
	FallYawDegrees = FRotator::NormalizeAxis(InFallYawDegrees);
	FallCause = InCause;
	BaseLocationCm = InBaseLocationCm;
	State = EExoTreeActorState::Falling;
	Health = 0.0f;
	MaxHealth = FMath::Max(MaxHealth, 1.0f);
	DamageStage = 4;

	if (!TreeMesh || !TreeMesh->GetStaticMesh())
	{
		ApplyTreeMeshVisual(Species, Variant, TreeScale);
	}
	// Fatal hit = stage 4: make sure the falling trunk shows the final deep cut. The fatal hit goes
	// straight to StartFellingServer -> SyncTreeActor -> BeginFalling without ApplyDamageVisual, and a
	// tree that stood only at stage 2/3 would otherwise fall with a half-sized notch. Re-applying the
	// newest hit position at stage 4 deepens that notch (or adds it on a freshly spawned actor whose
	// InitStanding already built it - idempotent). Support-loss falls without an axe hit keep no notch.
	if (LastHitHeightCm > 0.0f)
	{
		AddOrUpdateNotch(LastHitHeightCm, LastHitYawDegrees, 4);
	}
	DisableTrunkCollision();

	// Fall geometry: world rotation about Axis = Z x FallDir by +theta tips local +Z towards FallDir.
	BaseRotationQuat = FRotator(0.0f, TreeYawDegrees, 0.0f).Quaternion();
	const FVector FallDirRaw = FRotator(0.0f, FallYawDegrees, 0.0f).Vector();
	const FVector FallDir = FVector(FallDirRaw.X, FallDirRaw.Y, 0.0).GetSafeNormal();
	FallAxis = FVector::CrossProduct(FVector::UpVector, FallDir).GetSafeNormal();
	if (FallAxis.IsNearlyZero())
	{
		FallAxis = FVector::RightVector;
	}

	// Time to impact from effective tipping gravity: T = sqrt(2 H / g_eff), clamped to 1.6..4.2 s
	// (12 m -> 2.31 s, 22 m -> 3.13 s with g_eff = 450 cm/s^2).
	FallDuration = FMath::Clamp(FMath::Sqrt(2.0f * TreeHeightCm / FallGravityCm), FallMinDuration, FallMaxDuration);
	FallElapsed = 0.0f;
	bSupportLostFall = (InCause == static_cast<uint8>(EVegRemovalCause::SupportLost));
	// Support-loss falls get a short pre-lean bump and a decaying wobble; both are smooth bumps that
	// are exactly zero at u = 0 and u = 1, so neither start nor landing pops. Chopped falls: no wobble.
	FallPreLeanRad = bSupportLostFall ? 0.075f : 0.0f;
	FallWobbleRad = bSupportLostFall ? 0.022f : 0.0f;
	bFallPlayEffects = bPlayEffects;
	bFallSoundPlayed = false;
	bSettledNotified = false;
	bImpactEffectsPlayed = false;

	// Resolve the rest pose ONCE and cache it. The tick pose is built as a pure function of u whose
	// limit at u = 1 is exactly this pose, so FinishFall can apply the cache without any landing snap.
	// Server and clients run the same pure-SDF ComputeFelledRestTransform with the same inputs.
	FVector RestLoc = BaseLocationCm;
	FRotator RestRot = FRotator::ZeroRotator;
	bFallRestResolved = ResolveFallRest(RestLoc, RestRot);
	if (!bFallRestResolved)
	{
		ComputeFallbackRest(RestLoc, RestRot);
	}
	FallRestLocationCm = RestLoc;
	FallRestRotation = RestRot;
	FallRestQuat = RestRot.Quaternion().GetNormalized();

	// Start from dead upright (or the cached rest pose if the duration is degenerate); zero lean-in pop.
	ApplyFallPose(0.0f);
	SetActorTickEnabled(true);

	if (bPlayEffects)
	{
		const FVector SfxLoc = BaseLocationCm + FVector(0.0, 0.0, FMath::Min(TreeHeightCm * 0.35f, 420.0f));
		ExoVegAudio::PlayRandomVegSound(this, TEXT("S_TreeCreak"), 1, 2, SfxLoc, 0.9f, 0.07f);
	}

	UE_LOG(LogExoWorld, Log, TEXT("Tree %016llx (%s) falling: fallYaw=%.0f treeYaw=%.0f height=%.0f radius=%.0f gravity=%.0f duration=%.2fs cause=%u rest=(%.1f, %.1f, %.1f) rot=(p%.1f y%.1f r%.1f) resolver=%s%s"),
		static_cast<unsigned long long>(TreeId), *FExoVegetationSpeciesRegistry::GetKey(ClampSpecies(Species)),
		FallYawDegrees, TreeYawDegrees, TreeHeightCm, TreeTrunkRadiusCm, FallGravityCm, FallDuration, InCause,
		RestLoc.X, RestLoc.Y, RestLoc.Z, RestRot.Pitch, RestRot.Yaw, RestRot.Roll,
		bFallRestResolved ? TEXT("terrain") : TEXT("fallback"),
		bPlayEffects ? TEXT("") : TEXT(" (silent)"));
}

void AExoTreeActor::ApplyFallPose(float U)
{
	const float Uc = FMath::Clamp(U, 0.0f, 1.0f);
	// Tipping weight w(u) = u^p: slow lean, accelerating slam, w(0) = 0, w(1) = 1, monotonic.
	const float W = FMath::Pow(Uc, FallEaseExponent);

	// Rotation: great-circle slerp from upright to the cached rest quaternion (the terrain-following
	// rest tilt is already inside FallRestQuat, so the hinge axis is always fall-plane horizontal).
	// Slerp(Q0, QRest, 1) returns QRest exactly -> zero rotational discontinuity at u = 1.
	FQuat Rot = FQuat::Slerp(BaseRotationQuat, FallRestQuat, W);
	if (bSupportLostFall)
	{
		// Pre-lean bump + decaying wobble, both multiplied by sin(pi u) powers => exactly 0 at u=0 and u=1.
		const float Sine = FMath::Sin(PI * Uc);
		if (Sine > 0.0f)
		{
			const float Sway = FallPreLeanRad * FMath::Pow(Sine, 0.85f)
				+ FallWobbleRad * FMath::Sin(FallElapsed * 9.0f) * FMath::Pow(Sine, 1.5f) * (1.0f - Uc);
			Rot = FQuat(FallAxis, Sway) * Rot;
		}
	}
	Rot.Normalize();

	// Position: smooth grounded path from the old base to the bedded rest root. The -DigIn*sin^2(pi u)
	// dip lets the butt/roots grind a few cm into the soil mid-fall; sin^2 vanishes at u=0 and u=1,
	// and at u=1 the lerp weight is 1, so the limit is exactly FallRestLocationCm (zero position snap).
	const float DigIn = FMath::Clamp(TreeTrunkRadiusCm * 0.42f, 2.5f, 22.0f);
	const float Sine = FMath::Sin(PI * Uc);
	FVector Pos = FMath::Lerp(BaseLocationCm, FallRestLocationCm, W);
	Pos.Z -= DigIn * Sine * Sine;
	SetActorLocationAndRotation(Pos, Rot, false, nullptr, ETeleportType::TeleportPhysics);
}

void AExoTreeActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (State != EExoTreeActorState::Falling)
	{
		// Chips are animated by UExoVegetationEffectsComponent; nothing to integrate here.
		return;
	}

	FallElapsed += FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	const float U = FMath::Clamp(FallElapsed / FMath::Max(FallDuration, 0.05f), 0.0f, 1.0f);
	if (U >= 1.0f)
	{
		FinishFall();
		return;
	}

	ApplyFallPose(U);

	// Whoosh once the upper half is really moving.
	if (bFallPlayEffects && !bFallSoundPlayed && U > 0.5f)
	{
		bFallSoundPlayed = true;
		const float W = FMath::Pow(U, FallEaseExponent);
		const FVector SfxLoc = FMath::Lerp(BaseLocationCm, FallRestLocationCm, W) + FVector(0.0, 0.0, TreeHeightCm * 0.42f);
		ExoVegAudio::PlayRandomVegSound(this, TEXT("S_TreeFall"), 1, 2, SfxLoc, 0.95f, 0.05f);
	}
}

void AExoTreeActor::ComputeFallbackRest(FVector& OutLoc, FRotator& OutRot) const
{
	// Fallback when the subsystem has no terrain resolver (e.g. unit tests): keep the base pivot in
	// place and rotate local +Z by 90 degrees about Z x FallDir onto the fall direction.
	OutLoc = BaseLocationCm;
	const FQuat TiltQuat(FallAxis, GHalfPi);
	OutRot = (TiltQuat * BaseRotationQuat).Rotator();
}

void AExoTreeActor::FinishFall()
{
	// 1) Rest transform: the pose cached in BeginFalling (resolved once via the shared deterministic
	//    terrain resolver, or the quaternion fallback). ApplyFallPose's limit at u = 1 is exactly this
	//    pose, so applying it here cannot pop: rotation slerp ends on FallRestQuat, DigIn*sin^2(pi)=0.
	const FVector RestLoc = FallRestLocationCm;
	const FRotator RestRot = FallRestRotation;
	const bool bResolved = bFallRestResolved;

	// 2) State + transform + collision before anything can observe the settled tree.
	State = EExoTreeActorState::Felled;
	SetActorTickEnabled(false);
	SetActorLocationAndRotation(RestLoc, RestRot, false, nullptr, ETeleportType::TeleportPhysics);
	ConfigureFelledCollision();

	// 3) Impact feedback (once per played fall) at the rest pose.
	const bool bPlayImpact = bFallPlayEffects && !bImpactEffectsPlayed;
	if (bPlayImpact)
	{
		PlayImpactEffects(RestLoc, RestRot);
	}
	bImpactEffectsPlayed = true;

	UE_LOG(LogExoWorld, Log, TEXT("Tree %016llx (%s) felled: rest=(%.0f, %.0f, %.0f) rot=(p%.0f y%.0f r%.0f) resolver=%s elapsed=%.2fs duration=%.2fs"),
		static_cast<unsigned long long>(TreeId), *FExoVegetationSpeciesRegistry::GetKey(ClampSpecies(Species)),
		RestLoc.X, RestLoc.Y, RestLoc.Z, RestRot.Pitch, RestRot.Yaw, RestRot.Roll,
		bResolved ? TEXT("terrain") : TEXT("fallback"), FallElapsed, FallDuration);

	// 4) Notify the subsystem exactly once. Nothing may touch 'this' after the callback: the subsystem
	//    may reposition (SnapFelled) or destroy this actor while handling the settled event.
	if (!bSettledNotified)
	{
		bSettledNotified = true;
		if (OnSettledCallback)
		{
			OnSettledCallback(this, TreeId, RestLoc, RestRot);
		}
	}
}

// ============================================================================ SnapFelled (sync / late join / persistence)

void AExoTreeActor::SnapFelled(uint64 InTreeId, uint8 InSpecies, uint8 InVariant, const FVector& FinalLocationCm, const FRotator& FinalRotation, float InScale, bool bPlayImpact)
{
	const bool bSameFelledTree = (State == EExoTreeActorState::Felled && TreeId == InTreeId);
	const bool bTreeChanged = (TreeId != InTreeId);

	if (bTreeChanged)
	{
		ClearNotches();
		TreeId = InTreeId;
		Species = InSpecies;
		Variant = InVariant;
		TreeScale = FMath::Clamp(InScale, 0.15f, 4.0f);
		if (Effects)
		{
			Effects->ClearChips();
		}
	}
	else
	{
		Species = InSpecies;
		Variant = InVariant;
		if (InScale > 0.0f)
		{
			TreeScale = FMath::Clamp(InScale, 0.15f, 4.0f);
		}
	}

	// SnapFelled does not receive height / radius: derive conservative defaults from the species
	// registry when this actor never saw InitStanding / BeginFalling (direct sync placement).
	if (TreeHeightCm <= 0.0f || bTreeChanged)
	{
		const FExoSpeciesDef& Def = FExoVegetationSpeciesRegistry::Get(ClampSpecies(Species));
		TreeHeightCm = FMath::Clamp(0.5f * (Def.HeightMinCm + Def.HeightMaxCm) * TreeScale, 80.0f, 6000.0f);
		TreeTrunkRadiusCm = FMath::Clamp(0.5f * (Def.RadiusMinCm + Def.RadiusMaxCm) * TreeScale, 4.0f, 200.0f);
	}

	State = EExoTreeActorState::Felled;
	SetActorTickEnabled(false);
	bSettledNotified = true; // instant placement never fires the fall-complete callback
	bFallPlayEffects = false;
	Health = 0.0f;
	DamageStage = 4;

	if (!bSameFelledTree || !TreeMesh || !TreeMesh->GetStaticMesh())
	{
		ApplyTreeMeshVisual(Species, Variant, TreeScale);
	}
	if (!ButtCapMesh)
	{
		RebuildButtCap();
	}
	SetActorLocationAndRotation(FinalLocationCm, FinalRotation, false, nullptr, ETeleportType::TeleportPhysics);
	ConfigureFelledCollision();

	if (bPlayImpact && !bSameFelledTree)
	{
		PlayImpactEffects(FinalLocationCm, FinalRotation);
	}

	UE_LOG(LogExoWorld, Verbose, TEXT("TreeActor %016llx snapped felled: %s v%u rest=(%.0f, %.0f, %.0f) rot=(p%.0f y%.0f r%.0f) impact=%d"),
		static_cast<unsigned long long>(TreeId), *FExoVegetationSpeciesRegistry::GetKey(ClampSpecies(Species)), Variant,
		FinalLocationCm.X, FinalLocationCm.Y, FinalLocationCm.Z, FinalRotation.Pitch, FinalRotation.Yaw, FinalRotation.Roll, bPlayImpact ? 1 : 0);
}

// ============================================================================ Callback registration

void AExoTreeActor::SetOnSettled(TFunction<void(AExoTreeActor*, uint64, const FVector&, const FRotator&)> InCallback)
{
	OnSettledCallback = MoveTemp(InCallback);
}
