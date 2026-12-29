#include "Trees/ExoAlderActor.h"
#include "Trees/ExoTreeMaterials.h"
#include "Trees/ExoTreeRegistry.h"
#include "Audio/ExoGameAudioSubsystem.h"
#include "Core/ExoLog.h"

#include "Components/CapsuleComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"
#include "Vegetation/ExoVegetationEffects.h"

namespace
{
	const TCHAR* AlderBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	const TCHAR* AlderCylinderMeshPath = TEXT("/Engine/BasicShapes/Cylinder.Cylinder");
	constexpr int32 AlderNotchSections = 3; // 0 upper bright face, 1 lower mid face, 2 deep cavity
	constexpr int32 AlderNotchCols = 8;

	FORCEINLINE float AlderSmooth01(float T)
	{
		T = FMath::Clamp(T, 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	}

	FORCEINLINE float AlderYawOfVectorXY(const FVector& V)
	{
		return FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X));
	}

	/** Simple growable mesh section buffer. */
	struct FAlderNotchBuffers
	{
		TArray<FVector> V[AlderNotchSections];
		TArray<int32> Tri[AlderNotchSections];
		TArray<FVector> N[AlderNotchSections];
		TArray<FVector2D> UV[AlderNotchSections];

		bool HasGeometry() const
		{
			int32 Total = 0;
			for (int32 i = 0; i < AlderNotchSections; ++i)
			{
				Total += Tri[i].Num();
			}
			return Total > 0;
		}
	};

	/** Appends a quad (two triangles) to Section with front faces oriented along DesiredN (UE rule: cross(C-A, B-A)). */
	void AlderAppendNotchQuad(FAlderNotchBuffers& Buf, int32 Section, const FVector& P00, const FVector& P10, const FVector& P11, const FVector& P01,
		const FVector& N00, const FVector& N10, const FVector& N11, const FVector& N01, const FVector2D& U00, const FVector2D& U10, const FVector2D& U11, const FVector2D& U01)
	{
		const FVector DesiredN = (N00 + N10 + N11 + N01).GetSafeNormal();
		auto AddTri = [&](const FVector& PA, const FVector& PB, const FVector& PC, const FVector& NA, const FVector& NB, const FVector& NC,
			const FVector2D& UA, const FVector2D& UB, const FVector2D& UC)
		{
			FVector A = PA, B = PB, C = PC;
			FVector Na = NA, Nb = NB, Nc = NC;
			FVector2D Ua = UA, Ub = UB, Uc = UC;
			const FVector Cross = FVector::CrossProduct(C - A, B - A);
			if (Cross.SizeSquared() < 1e-6)
			{
				return;
			}
			if (FVector::DotProduct(Cross, DesiredN) < 0.0)
			{
				Swap(B, C);
				Swap(Nb, Nc);
				Swap(Ub, Uc);
			}
			const int32 Base = Buf.V[Section].Num();
			Buf.V[Section].Append({ A, B, C });
			Buf.N[Section].Append({ Na.GetSafeNormal(), Nb.GetSafeNormal(), Nc.GetSafeNormal() });
			Buf.UV[Section].Append({ Ua, Ub, Uc });
			Buf.Tri[Section].Append({ Base, Base + 1, Base + 2 });
		};
		AddTri(P00, P10, P11, N00, N10, N11, U00, U10, U11);
		AddTri(P00, P11, P01, N00, N11, N01, U00, U11, U01);
	}
}

AExoAlderActor::AExoAlderActor()
{
	PrimaryActorTick.bCanEverTick = true;
	// Keep the tick function registered at spawn: runtime SetActorTickEnabled(false/true) toggles only
	// work on a registered tick function (InitStanding disables ticking until a shake or fall starts).
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
	bReplicates = false;
	SetCanBeDamaged(false);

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
	TreeMesh->SetReceivesDecals(false);
	// Stage 5.7 OPT-VEG: same Lumen / ray-tracing flags as the standing-tree HISM (AExoTreeWorldActor): modified
	// trees do not feed Lumen surface-cache cards / distance fields / ray tracing either (keeps the forest
	// consistent: felling a tree must not suddenly add Lumen cards).
	TreeMesh->bAffectDistanceFieldLighting = false;
	TreeMesh->bAffectDynamicIndirectLighting = false;
	TreeMesh->bVisibleInRayTracing = false;

	NotchMesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("NotchMesh"));
	NotchMesh->SetupAttachment(Root);
	NotchMesh->SetMobility(EComponentMobility::Movable);
	NotchMesh->bUseAsyncCooking = false;
	NotchMesh->bUseComplexAsSimpleCollision = false;
	NotchMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NotchMesh->SetGenerateOverlapEvents(false);
	NotchMesh->SetCanEverAffectNavigation(false);
	NotchMesh->SetCastShadow(false);

	Effects = CreateDefaultSubobject<UExoVegetationEffectsComponent>(TEXT("Effects"));

	LogCollision = CreateDefaultSubobject<UCapsuleComponent>(TEXT("LogCollision"));
	LogCollision->SetupAttachment(Root);
	LogCollision->SetMobility(EComponentMobility::Movable);
	LogCollision->InitCapsuleSize(26.0f, 200.0f);
	LogCollision->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	LogCollision->SetCollisionObjectType(ECC_WorldStatic);
	LogCollision->SetCollisionResponseToAllChannels(ECR_Ignore);
	LogCollision->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);
	LogCollision->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Block);
	LogCollision->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
	LogCollision->SetGenerateOverlapEvents(false);
	LogCollision->SetCanEverAffectNavigation(false);
	LogCollision->SetHiddenInGame(true);
}

void AExoAlderActor::EnableLogCollision()
{
	if (!LogCollision)
	{
		return;
	}
	// The actor root lies at the butt end of the felled trunk with local +Z along the trunk, so a
	// capsule placed on local +Z covers the lying log and blocks walking through it.
	const float Radius = FMath::Clamp(FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, 80.0f) * 0.92f, 8.0f, 90.0f);
	const float HalfSpan = FMath::Clamp(TreeHeightCm * 0.42f, 80.0f, 650.0f);
	LogCollision->SetCapsuleSize(Radius, HalfSpan + 10.0f, true);
	LogCollision->SetRelativeLocation(FVector(0.0, 0.0, HalfSpan));
	LogCollision->SetRelativeRotation(FRotator::ZeroRotator);
	LogCollision->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx lying log collision enabled (radius %.0f cm, span %.0f cm)."), static_cast<unsigned long long>(TreeId), Radius, HalfSpan * 2.0f);
}

void AExoAlderActor::DisableLogCollision()
{
	if (LogCollision)
	{
		LogCollision->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
}

// ============================================================================ Materials / mesh

UMaterialInstanceDynamic* AExoAlderActor::GetWoodMaterial(int32 Section)
{
	if (WoodMaterials.Num() < AlderNotchSections)
	{
		WoodMaterials.SetNum(AlderNotchSections);
	}
	const int32 S = FMath::Clamp(Section, 0, AlderNotchSections - 1);
	if (WoodMaterials[S])
	{
		return WoodMaterials[S];
	}
	UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, AlderBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Base)
	{
		return nullptr;
	}
	UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(Base, this);
	if (!MID)
	{
		return nullptr;
	}
	// Fresh cut alder wood: pale cream upper face, warmer mid lower face, near-black cavity.
	static const FLinearColor Colors[AlderNotchSections] = {
		FLinearColor(0.86f, 0.70f, 0.44f, 1.0f),
		FLinearColor(0.52f, 0.37f, 0.20f, 1.0f),
		FLinearColor(0.075f, 0.050f, 0.030f, 1.0f)
	};
	MID->SetVectorParameterValue(FName(TEXT("Color")), Colors[S]);
	WoodMaterials[S] = MID;
	return MID;
}

void AExoAlderActor::ApplyMeshVisual()
{
	if (!TreeMesh)
	{
		return;
	}
	UStaticMesh* Mesh = FExoTreeRegistry::LoadMesh(Variant);
	if (Mesh)
	{
		TreeMesh->SetStaticMesh(Mesh);
		TreeMesh->EmptyOverrideMaterials();
		ExoTreeMaterials::ApplyCalmOverrides(TreeMesh);
		TreeMesh->SetRelativeScale3D(FVector(TreeScale));
		TreeMesh->SetRelativeLocation(FVector::ZeroVector);
		TreeMesh->SetVisibility(true);
		return;
	}
	// Fallback (pack missing): plain engine cylinder trunk.
	if (!FallbackCylinder)
	{
		FallbackCylinder = LoadObject<UStaticMesh>(nullptr, AlderCylinderMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
	if (!FallbackBarkMaterial)
	{
		if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, AlderBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
		{
			FallbackBarkMaterial = UMaterialInstanceDynamic::Create(Base, this);
			if (FallbackBarkMaterial)
			{
				FallbackBarkMaterial->SetVectorParameterValue(FName(TEXT("Color")), FLinearColor(0.14f, 0.10f, 0.07f, 1.0f));
			}
		}
	}
	if (FallbackCylinder)
	{
		const float R = FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, 80.0f);
		TreeMesh->SetStaticMesh(FallbackCylinder);
		TreeMesh->SetRelativeScale3D(FVector(FMath::Max(R * 2.0f / 100.0f, 0.05f), FMath::Max(R * 2.0f / 100.0f, 0.05f), FMath::Max(TreeHeightCm / 100.0f, 0.5f)));
		TreeMesh->SetRelativeLocation(FVector(0.0, 0.0, TreeHeightCm * 0.5));
		if (FallbackBarkMaterial)
		{
			TreeMesh->SetMaterial(0, FallbackBarkMaterial);
		}
		TreeMesh->SetVisibility(true);
	}
	else
	{
		TreeMesh->SetVisibility(false);
	}
}

void AExoAlderActor::ClampHitZ(float& InOutZ) const
{
	float MinZ = 20.0f, MaxZ = 170.0f;
	FExoTreeRegistry::ChopBand(Variant, TreeScale, MinZ, MaxZ);
	InOutZ = FMath::Clamp(InOutZ, MinZ, MaxZ);
}

// ============================================================================ Notches

void AExoAlderActor::ClearNotches()
{
	Notches.Reset();
	if (NotchMesh)
	{
		NotchMesh->ClearAllMeshSections();
		NotchMesh->SetVisibility(false);
	}
}

void AExoAlderActor::AddNotch(float InHitZ, float InHitYawWorld, float InGrowth)
{
	ClampHitZ(InHitZ);
	const float LocalYaw = FRotator::NormalizeAxis(InHitYawWorld - TreeYawDeg);
	const float Growth = FMath::Clamp(InGrowth, 0.15f, 1.0f);

	bool bMatched = false;
	if (Notches.Num() > 0)
	{
		FNotch& Newest = Notches.Last();
		const float DYaw = FMath::Abs(FRotator::NormalizeAxis(LocalYaw - Newest.LocalYaw));
		if (DYaw <= 28.0f && FMath::Abs(InHitZ - Newest.CenterZ) <= 42.0f)
		{
			Newest.LocalYaw = FMath::Lerp(Newest.LocalYaw, LocalYaw, 0.35f);
			Newest.CenterZ = FMath::Lerp(Newest.CenterZ, InHitZ, 0.35f);
			Newest.Growth = FMath::Max(Newest.Growth, Growth);
			bMatched = true;
		}
	}
	if (!bMatched)
	{
		FNotch Rec;
		Rec.LocalYaw = LocalYaw;
		Rec.CenterZ = InHitZ;
		Rec.Growth = Growth;
		Notches.Add(Rec);
		while (Notches.Num() > MaxNotches)
		{
			Notches.RemoveAt(0);
		}
	}
	RebuildNotches();
}

void AExoAlderActor::RebuildNotches()
{
	if (!NotchMesh)
	{
		return;
	}
	FAlderNotchBuffers Buf;

	for (const FNotch& Rec : Notches)
	{
		const float G = FMath::Clamp(Rec.Growth, 0.15f, 1.0f);
		const float CenterZ = Rec.CenterZ;
		// Outer radius just proud of the measured visual bark surface (trunk radius profile table).
		const float R = FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, CenterZ) + 0.35f;
		const float HalfAngle = FMath::DegreesToRadians(FMath::Lerp(25.0f, 40.0f, G));
		const float HalfH = FMath::Clamp(R * 0.60f, 4.2f, 15.0f) * FMath::Lerp(0.72f, 1.0f, G);
		const float RApex = R * FMath::Lerp(0.66f, 0.30f, G);
		const float Slope = HalfH / FMath::Max(R - RApex, 1.0f);

		const float YawRad = FMath::DegreesToRadians(Rec.LocalYaw);
		const FVector Out(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.0);
		const FVector Tang(-FMath::Sin(YawRad), FMath::Cos(YawRad), 0.0);
		const FVector Up = FVector::UpVector;

		auto RadialAt = [&](float Phi) -> FVector
		{
			return Out * FMath::Cos(Phi) + Tang * FMath::Sin(Phi);
		};

		// Rows: u = 0 at the mouth rim, u = 1 at the apex. The first 3 bands use the face
		// materials, the inner bands use the dark cavity material.
		static const float URows[6] = { 0.0f, 0.28f, 0.52f, 0.74f, 0.88f, 1.0f };

		FVector UpperP[AlderNotchCols + 1][6];
		FVector UpperN[AlderNotchCols + 1][6];
		FVector LowerP[AlderNotchCols + 1][6];
		FVector LowerN[AlderNotchCols + 1][6];
		float PhiRim[AlderNotchCols + 1];
		float Shape[AlderNotchCols + 1];

		for (int32 j = 0; j <= AlderNotchCols; ++j)
		{
			const float T = -1.0f + 2.0f * static_cast<float>(j) / static_cast<float>(AlderNotchCols);
			PhiRim[j] = T * HalfAngle;
			Shape[j] = FMath::Sqrt(FMath::Max(0.0f, 1.0f - 0.92f * T * T));
			for (int32 r = 0; r < 6; ++r)
			{
				const float U = URows[r];
				// Upper cut face: rim at CenterZ + HalfH -> apex at CenterZ.
				{
					const float Rad = FMath::Lerp(R, RApex, U);
					const float Phi = PhiRim[j] * (1.0f - 0.22f * U);
					const float Z = CenterZ + HalfH * Shape[j] * (1.0f - U);
					UpperP[j][r] = RadialAt(Phi) * Rad + Up * Z;
					const FVector RadDir = RadialAt(Phi);
					UpperN[j][r] = (RadDir * (0.35f + 0.55f * Slope) - Up).GetSafeNormal();
				}
				// Lower cut face: apex at CenterZ -> rim at CenterZ - HalfH.
				{
					const float Rad = FMath::Lerp(RApex, R, U);
					const float Phi = PhiRim[j] * (0.78f + 0.22f * U);
					const float Z = CenterZ - HalfH * Shape[j] * U;
					LowerP[j][r] = RadialAt(Phi) * Rad + Up * Z;
					const FVector RadDir = RadialAt(Phi);
					LowerN[j][r] = (RadDir * (0.35f + 0.55f * Slope) + Up).GetSafeNormal();
				}
			}
		}

		for (int32 j = 0; j < AlderNotchCols; ++j)
		{
			for (int32 r = 0; r < 5; ++r)
			{
				const int32 SecUpper = URows[r] >= 0.70f ? 2 : 0;
				const int32 SecLower = URows[r] >= 0.70f ? 2 : 1;
				const FVector2D UV00(static_cast<float>(j), URows[r]);
				const FVector2D UV10(static_cast<float>(j + 1), URows[r]);
				const FVector2D UV11(static_cast<float>(j + 1), URows[r + 1]);
				const FVector2D UV01(static_cast<float>(j), URows[r + 1]);
				// Upper face.
				AlderAppendNotchQuad(Buf, SecUpper, UpperP[j][r], UpperP[j + 1][r], UpperP[j + 1][r + 1], UpperP[j][r + 1],
					UpperN[j][r], UpperN[j + 1][r], UpperN[j + 1][r + 1], UpperN[j][r + 1], UV00, UV10, UV11, UV01);
				// Lower face.
				AlderAppendNotchQuad(Buf, SecLower, LowerP[j][r], LowerP[j + 1][r], LowerP[j + 1][r + 1], LowerP[j][r + 1],
					LowerN[j][r], LowerN[j + 1][r], LowerN[j + 1][r + 1], LowerN[j][r + 1], UV00, UV10, UV11, UV01);
			}
		}
	}

	if (!Buf.HasGeometry())
	{
		NotchMesh->ClearAllMeshSections();
		NotchMesh->SetVisibility(false);
		return;
	}
	NotchMesh->SetVisibility(true);
	const FProcMeshTangent Tan(FVector(1.0f, 0.0f, 0.0f), false);
	for (int32 Section = 0; Section < AlderNotchSections; ++Section)
	{
		if (Buf.V[Section].Num() == 0 || Buf.Tri[Section].Num() == 0)
		{
			NotchMesh->ClearMeshSection(Section);
			continue;
		}
		TArray<FLinearColor> Colors;
		Colors.Init(FLinearColor::White, Buf.V[Section].Num());
		TArray<FProcMeshTangent> Tangents;
		Tangents.Init(Tan, Buf.V[Section].Num());
		NotchMesh->CreateMeshSection_LinearColor(Section, Buf.V[Section], Buf.Tri[Section], Buf.N[Section], Buf.UV[Section], Colors, Tangents, /*bCreateCollision*/ false, /*bSRGBConversion*/ false);
		if (UMaterialInstanceDynamic* Mat = GetWoodMaterial(Section))
		{
			NotchMesh->SetMaterial(Section, Mat);
		}
	}
}

// ============================================================================ Effects

FRotator AExoAlderActor::GetStandingRestRotation() const
{
	return ExoTreeMath::StandingRotation(TreeYawDeg);
}

void AExoAlderActor::ApplyStandingPose(const FRotator& Rot)
{
	// Root IS the actor transform, so the pose is always written as a full world transform
	// (BasePos + composed rotation); never as a bare relative rotation on Root.
	SetActorLocationAndRotation(BasePos, Rot, false, nullptr, ETeleportType::TeleportPhysics);
}

void AExoAlderActor::RestoreStandingPose()
{
	ApplyStandingPose(GetStandingRestRotation());
}

void AExoAlderActor::LogPose(const TCHAR* Phase) const
{
	const FVector L = GetActorLocation();
	const FRotator R = GetActorRotation();
	const FVector MeshScale = TreeMesh ? TreeMesh->GetRelativeScale3D() : FVector::ZeroVector;
	UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx pose[%s]: loc=(%.2f, %.2f, %.2f) rot=(pitch %.3f, yaw %.3f, roll %.3f) meshScale=%.3f restYaw=%.3f restLoc=(%.2f, %.2f, %.2f) shaking=%d."),
		static_cast<unsigned long long>(TreeId), Phase, L.X, L.Y, L.Z, R.Pitch, R.Yaw, R.Roll, MeshScale.X, TreeYawDeg, BasePos.X, BasePos.Y, BasePos.Z, bShaking ? 1 : 0);
}

void AExoAlderActor::StartShake(float InHitYawWorld, float Strength)
{
	// Tree-local horizontal axis that pushes the trunk away from the attacker.
	ShakeAxis = ExoTreeMath::StandingShakeAxisLocal(TreeYawDeg, InHitYawWorld);
	ShakeElapsed = 0.0f;
	ShakeDuration = 0.65f;
	ShakeAmplitudeDeg = FMath::Clamp(Strength, 0.35f, 1.2f);
	bShaking = true;
	SetActorTickEnabled(true);
	UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx hit shake start: restYaw=%.3f axisLocal=(%.3f, %.3f, %.3f) amp=%.2f deg duration=%.2f s."),
		static_cast<unsigned long long>(TreeId), TreeYawDeg, ShakeAxis.X, ShakeAxis.Y, ShakeAxis.Z, ShakeAmplitudeDeg, ShakeDuration);
}

void AExoAlderActor::SpawnHitFx(float InHitZ, float InHitYawWorld, uint8 Seed, bool bFellingBlow)
{
	const float Rad = FMath::DegreesToRadians(InHitYawWorld);
	const FVector Out(FMath::Cos(Rad), FMath::Sin(Rad), 0.0);
	const float R = FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, InHitZ);
	const FVector WorldPoint = BasePos + Out * (R + 2.0f) + FVector(0.0, 0.0, InHitZ);
	if (Effects)
	{
		Effects->SpawnChips(WorldPoint, Out, bFellingBlow ? 16 : FMath::RandRange(10, 14), EExoVegChipStyle::Wood, Seed, 1.0f);
	}
	const FVector SfxLoc = WorldPoint - Out * 10.0f;
	// Stage 5.5 (AUDIO): layered tree SFX from /Game/Audio/Trees (5 chop variants, round-robin, pitch jitter, 3D).
	ExoAudio::PlayTreeEvent(this, FName(TEXT("Chop")), SfxLoc, bFellingBlow ? 1.08f : 1.0f);
	if (bFellingBlow)
	{
		ExoAudio::PlayTreeEvent(this, FName(TEXT("ChopBreak")), WorldPoint, 1.0f);
	}
}

void AExoAlderActor::SpawnFallStartFx()
{
	ExoAudio::PlayTreeEvent(this, FName(TEXT("Creak")), BasePos + FVector(0.0, 0.0, 60.0), 1.0f);
	ExoAudio::PlayTreeEvent(this, FName(TEXT("Fall")), BasePos + FVector(0.0, 0.0, 120.0), 1.0f);
}

void AExoAlderActor::SpawnImpactFx()
{
	const float Rad = FMath::DegreesToRadians(FallYawDeg);
	const FVector Dir(FMath::Cos(Rad), FMath::Sin(Rad), 0.0);
	const float R = FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, 80.0f);
	if (Effects)
	{
		const uint8 Seed = static_cast<uint8>((TreeId ^ 0x5Au) & 0xFFu);
		Effects->SpawnFallImpactBurst(BasePos, Dir, TreeHeightCm, R, 26, Seed);
	}
	const FVector SfxLoc = BasePos + Dir * FMath::Min(TreeHeightCm * 0.30f, 600.0f) + FVector(0.0, 0.0, 30.0);
	ExoAudio::PlayTreeEvent(this, FName(TEXT("Impact")), SfxLoc, 1.0f);
}

// ============================================================================ API

void AExoAlderActor::InitStanding(uint64 InTreeId, uint8 InVariant, const FVector& InBasePos, float InYawDeg, float InScale, float InHealth, float InMaxHealth, uint8 InStage, float InHitZ, float InHitYawWorld, bool bPlayHitFx, uint8 HitSeed)
{
	const bool bDifferentTree = (TreeId != InTreeId);
	TreeId = InTreeId;
	Variant = FMath::Clamp(InVariant, static_cast<uint8>(0), static_cast<uint8>(FExoTreeRegistry::Num() - 1));
	TreeYawDeg = FRotator::NormalizeAxis(InYawDeg);
	TreeScale = FMath::Clamp(InScale, 0.3f, 2.0f);
	TreeHeightCm = FExoTreeRegistry::TreeHeightCm(Variant, TreeScale);
	HingeRadiusCm = FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, 15.0f);
	MaxHealth = FMath::Max(1.0f, InMaxHealth);
	Health = FMath::Clamp(InHealth, 0.0f, MaxHealth);
	Stage = InStage;
	BasePos = InBasePos;

	State = EState::Standing;
	bShaking = false;
	bFallPlayFx = false;
	bImpactFxPlayed = false;
	bSettledNotified = false;
	ShakeElapsed = 0.0f;

	if (bDifferentTree)
	{
		Notches.Reset();
	}
	DisableLogCollision();
	// Pixel-identical handoff from the HISM instance: the standing instance was placed with
	// FTransform(FRotator(0, Yaw, 0), BasePos, Scale) on the same pack mesh, so the actor carries
	// exactly that transform (yaw included) and the mesh component only applies the scale.
	ApplyStandingPose(GetStandingRestRotation());
	ApplyMeshVisual();

	// Rebuild the visible chop state from the authoritative fields (late join / reload).
	ClearNotches();
	if (InStage > 0 && InHitZ > 0.0f)
	{
		const float Growth = FMath::Clamp(0.25f + 0.75f * FMath::Clamp((1.0f - Health / MaxHealth), 0.0f, 1.0f), 0.35f, 1.0f);
		AddNotch(InHitZ, InHitYawWorld, Growth);
	}
	SetActorTickEnabled(false);
	LogPose(TEXT("standing-rest"));
	if (bPlayHitFx && InStage > 0 && InHitZ > 0.0f)
	{
		float ClampedZ = InHitZ;
		ClampHitZ(ClampedZ);
		StartShake(InHitYawWorld, 0.9f + 0.25f * InStage);
		SpawnHitFx(ClampedZ, InHitYawWorld, HitSeed, false);
	}
	UE_LOG(LogTemp, Verbose, TEXT("AlderActor %016llx standing variant=%u hp=%.0f/%.0f stage=%u notches=%d"), static_cast<unsigned long long>(TreeId), static_cast<uint32>(Variant), Health, MaxHealth, static_cast<uint32>(Stage), Notches.Num());
}

void AExoAlderActor::ApplyDamage(float InHealth, float InMaxHealth, uint8 InStage, float InHitZ, float InHitYawWorld, bool bPlayHitFx, uint8 HitSeed)
{
	if (InMaxHealth > 0.0f)
	{
		MaxHealth = InMaxHealth;
	}
	Health = FMath::Clamp(InHealth, 0.0f, FMath::Max(MaxHealth, 1.0f));
	Stage = InStage;
	if (State != EState::Standing)
	{
		return;
	}
	float Z = InHitZ;
	ClampHitZ(Z);
	const float Growth = FMath::Clamp(0.25f + 0.75f * FMath::Clamp(1.0f - Health / MaxHealth, 0.0f, 1.0f), 0.35f, 1.0f);
	AddNotch(Z, InHitYawWorld, Growth);
	if (bPlayHitFx)
	{
		StartShake(InHitYawWorld, 0.9f + 0.3f * InStage);
		SpawnHitFx(Z, InHitYawWorld, HitSeed, Health <= 0.01f || InStage >= 4);
	}
}

void AExoAlderActor::BeginFalling(float InFallYawDeg, const FVector& InRestLoc, const FRotator& InRestRot, bool bAnimate, bool bPlayFx)
{
	FallYawDeg = FRotator::NormalizeAxis(InFallYawDeg);
	RestLoc = InRestLoc;
	RestRot = InRestRot;
	HingeRadiusCm = FExoTreeRegistry::TrunkRadiusAtZ(Variant, TreeScale, 15.0f);
	ThetaRestDeg = ExoTreeMath::ThetaFromRestRotation(RestRot);
	FallDuration = ExoTreeMath::FallDurationSeconds(TreeHeightCm);
	FallElapsed = 0.0f;
	bFallPlayFx = bAnimate && bPlayFx;
	bImpactFxPlayed = false;
	bSettledNotified = false;
	bShaking = false;
	if (!bAnimate)
	{
		SnapFelled(InRestLoc, InRestRot);
		return;
	}
	State = EState::Falling;
	// The hinge fall pose (ComputeFallPose) is computed directly in world space from BasePos, so the
	// actor starts the fall upright at the base with zero rotation; the spawn yaw is irrelevant while
	// the tree is falling (it is replaced by the full hinge rotation on the very next tick).
	SetActorLocationAndRotation(BasePos, FRotator::ZeroRotator, false, nullptr, ETeleportType::TeleportPhysics);
	if (bFallPlayFx)
	{
		SpawnFallStartFx();
	}
	SetActorTickEnabled(true);
}

void AExoAlderActor::PlayHarvestFx(const FVector& NearPointCm, uint8 Seed)
{
	const FVector Up(0.0, 0.0, 1.0);
	const FVector Spread(FMath::FRandRange(-0.35f, 0.35f), FMath::FRandRange(-0.35f, 0.35f), 0.0f);
	if (Effects)
	{
		Effects->SpawnChips(NearPointCm, (Up + Spread).GetSafeNormal(), 8, EExoVegChipStyle::Wood, Seed, 0.9f);
	}
	ExoAudio::PlayTreeEvent(this, FName(TEXT("Chop")), NearPointCm, 0.85f);
}

void AExoAlderActor::SnapFelled(const FVector& InRestLoc, const FRotator& InRestRot)
{
	RestLoc = InRestLoc;
	RestRot = InRestRot;
	State = EState::Felled;
	bShaking = false;
	SetActorLocationAndRotation(RestLoc, RestRot, false, nullptr, ETeleportType::TeleportPhysics);
	EnableLogCollision();
	SetActorTickEnabled(false);
}

void AExoAlderActor::FinishFall()
{
	State = EState::Felled;
	FallElapsed = FallDuration;
	// Apply the world-space lying transform as a whole: never zero the root's relative rotation
	// separately (the root is the actor transform; zeroing it after the lying pose snapped the tree
	// back upright - the old "felled tree returns to its spawn pose" bug).
	SetActorLocationAndRotation(RestLoc, RestRot, false, nullptr, ETeleportType::TeleportPhysics);
	EnableLogCollision();
	UE_LOG(LogExoWorld, Log, TEXT("Black Alder #%016llx settled at rest (%.0f, %.0f, %.0f) theta %.1f deg after %.2f s."),
		static_cast<unsigned long long>(TreeId), RestLoc.X, RestLoc.Y, RestLoc.Z, ThetaRestDeg, FallDuration);
	if (bFallPlayFx && !bImpactFxPlayed)
	{
		bImpactFxPlayed = true;
		SpawnImpactFx();
	}
	SetActorTickEnabled(false);
	if (!bSettledNotified)
	{
		bSettledNotified = true;
		if (OnSettled)
		{
			TFunction<void(AExoAlderActor*, uint64, const FVector&, const FRotator&)> Cb = MoveTemp(OnSettled);
			OnSettled = nullptr;
			Cb(this, TreeId, RestLoc, RestRot);
		}
	}
}

void AExoAlderActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (State == EState::Falling)
	{
		FallElapsed += DeltaSeconds;
		const float U = FMath::Clamp(FallElapsed / FMath::Max(FallDuration, 0.05f), 0.0f, 1.0f);
		FVector Loc;
		FRotator Rot;
		ExoTreeMath::ComputeFallPose(BasePos, FallYawDeg, HingeRadiusCm, ThetaRestDeg, U, FallEaseExponent, Loc, Rot);
		SetActorLocationAndRotation(Loc, Rot, false, nullptr, ETeleportType::TeleportPhysics);
		if (U >= 1.0f)
		{
			FinishFall();
		}
		return;
	}

	if (bShaking && State == EState::Standing)
	{
		ShakeElapsed += DeltaSeconds;
		if (ShakeElapsed >= ShakeDuration)
		{
			bShaking = false;
			// Land EXACTLY back on the spawn pose (base position + tree yaw, zero tilt): the shake is
			// purely cosmetic and leaves no persistent rotation or offset.
			RestoreStandingPose();
			LogPose(TEXT("shake-end"));
			SetActorTickEnabled(false);
			return;
		}
		const float Decay = FMath::Exp(-ShakeElapsed * 7.0f);
		const float Env = Decay * FMath::Sin(ShakeElapsed * 2.0f * PI * 5.2f);
		const float AngleRad = FMath::DegreesToRadians(ShakeAmplitudeDeg) * Env;
		// Compose the small tree-local tilt on top of the tree yaw (Stage 5.3 fix: the old code assigned
		// a bare tilt quat to the root component, which discarded the spawn yaw and left the tree at
		// world yaw 0 after the first hit).
		ApplyStandingPose(ExoTreeMath::StandingTiltedRotation(TreeYawDeg, ShakeAxis, AngleRad));
		return;
	}

	SetActorTickEnabled(false);
}
