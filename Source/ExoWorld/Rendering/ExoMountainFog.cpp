#include "Rendering/ExoMountainFog.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/ExoQualitySubsystem.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"
#include "Vegetation/ExoWindSubsystem.h"
#include "World/ExoChunkSubsystem.h"

// ============================================================================
// Console variables + command
// ============================================================================
static TAutoConsoleVariable<int32> CVarExoMountainFog(
	TEXT("Exo.Sky.MountainFog"),
	1,
	TEXT("Stage 5.5 mountain fog / low clouds around the player: 1 = on (default), 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoMountainFogStrength(
	TEXT("Exo.Sky.MountainFogStrength"),
	1.0f,
	TEXT("Multiplier on mountain fog bank density (default 1.0; 0 = none, 2 = thick)."),
	ECVF_Default);

// Stage 5.7 (OPT-RENDER): translucent overdraw budget. Every active puff is a camera-facing translucent card with
// depth fade + noise (M_MountainFog), so overlapping puffs are pure overdraw in the translucency pass.
static TAutoConsoleVariable<int32> CVarExoMountainFogMaxPuffs(
	TEXT("Exo.Sky.MountainFog.MaxPuffs"),
	-1,
	TEXT("Max simultaneously active mountain fog puffs: -1 = auto by quality preset (Low 0, Medium 10, High 16, Ultra 20), 0..48 = explicit cap."),
	ECVF_Default);

namespace
{
	FActorSpawnParameters MakeMountainFogSpawnParams()
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bNoFail = true;
		return Params;
	}

	FORCEINLINE float Hash01(int32 Gx, int32 Gy, float Salt = 0.0f)
	{
		const float V = FMath::Sin(static_cast<float>(Gx) * 12.9898f + static_cast<float>(Gy) * 78.233f + Salt * 37.719f) * 43758.5453f;
		return V - FMath::FloorToFloat(V);
	}

	int64 MakeCellKey(int32 Gx, int32 Gy)
	{
		return (static_cast<int64>(static_cast<uint32>(Gx)) << 32) | static_cast<int64>(static_cast<uint32>(Gy));
	}

	/** Shortest circular distance between two hour values (0..24). */
	float HourDist(float A, float B)
	{
		float D = FMath::Abs(A - B);
		D = FMath::Fmod(D, 24.0f);
		return D > 12.0f ? 24.0f - D : D;
	}
}

// ============================================================================
// AExoMountainFog
// ============================================================================
AExoMountainFog::AExoMountainFog()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickInterval = 0.0f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
}

AExoMountainFog* AExoMountainFog::EnsureForWorld(UWorld* World, AExoWorldEnvironment* Env)
{
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}
	for (TActorIterator<AExoMountainFog> It(World); It; ++It)
	{
		It->EnvPtr = Env;
		It->InitFog(Env);
		return *It;
	}
	FActorSpawnParameters Params = MakeMountainFogSpawnParams();
	AExoMountainFog* Fog = World->SpawnActor<AExoMountainFog>(AExoMountainFog::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Fog)
	{
		Fog->EnvPtr = Env;
		Fog->InitFog(Env);
	}
	return Fog;
}

void AExoMountainFog::InitFog(AExoWorldEnvironment* Env)
{
	if (bInitialized)
	{
		return;
	}
	bInitialized = true;
	EnvPtr = Env;

	PuffMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Sky/SM_FogPuff.SM_FogPuff"));
	PuffMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Sky/M_MountainFog.M_MountainFog"));
	if (!PuffMesh || !PuffMaterial)
	{
		// Fallback: the proven Stage 5.3 lake-mist assets (same graph / parameters).
		if (!PuffMesh)
		{
			PuffMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Water/Mist/SM_MistPuff.SM_MistPuff"));
		}
		if (!PuffMaterial)
		{
			PuffMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Water/Mist/M_MistSoft.M_MistSoft"));
		}
	}
	if (!PuffMesh || !PuffMaterial)
	{
		UE_LOG(LogExoRender, Warning, TEXT("ExoMountainFog: missing /Game/Sky/SM_FogPuff + M_MountainFog (no mesh/material fallback) - mountain fog disabled. Run Scripts/sky/build_sky_assets.py."));
		bAssetsOk = false;
		return;
	}
	bAssetsOk = true;

	const int32 Count = FMath::Clamp(MaxBanks, 0, 48);
	BankComps.Reserve(Count);
	BankMIDs.Reserve(Count);
	BankStates.SetNum(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(this, *FString::Printf(TEXT("FogBank%02d"), i));
		if (!Comp)
		{
			continue;
		}
		Comp->SetMobility(EComponentMobility::Movable);
		Comp->SetStaticMesh(PuffMesh);
		Comp->SetupAttachment(GetRootComponent());
		Comp->RegisterComponent();
		AddInstanceComponent(Comp);
		UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(PuffMaterial, this);
		Comp->SetMaterial(0, MID);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetGenerateOverlapEvents(false);
		Comp->SetCastShadow(false);
		Comp->bAffectDistanceFieldLighting = false;
		Comp->bAffectDynamicIndirectLighting = false;
		Comp->bReceivesDecals = false;
		Comp->bUseAsOccluder = false;
		Comp->SetCanEverAffectNavigation(false);
		Comp->SetVisibleInRayTracing(false);
		Comp->bVisibleInRealTimeSkyCaptures = false;
		Comp->bVisibleInReflectionCaptures = false;
		Comp->SetRenderCustomDepth(false);
		Comp->SetVisibility(false);
		Comp->SetWorldLocation(FVector(0.0f, 0.0f, -100000.0f));
		BankComps.Add(Comp);
		BankMIDs.Add(MID);

		FBankState& St = BankStates[i];
		St.Phase = Hash01(i * 7 + 3, i * 13 + 5, 1.7f) * 6.2831853f;
	}
	BankStates.SetNum(BankComps.Num());
	// Push material defaults (overridden live by PushTimeLookToMIDs): big soft banks.
	for (UMaterialInstanceDynamic* MID : BankMIDs)
	{
		if (!MID)
		{
			continue;
		}
		MID->SetScalarParameterValue(TEXT("Density"), BankDensity);
		MID->SetScalarParameterValue(TEXT("SoftPower"), 1.7f);
		MID->SetScalarParameterValue(TEXT("NearFadeStartCm"), 1200.0f);
		MID->SetScalarParameterValue(TEXT("NearFadeEndCm"), 5200.0f);
		MID->SetScalarParameterValue(TEXT("DepthFadeDistance"), 1600.0f);
		MID->SetScalarParameterValue(TEXT("NoiseScale"), 0.00055f);
		MID->SetScalarParameterValue(TEXT("NoiseSpeed"), 0.018f);
		MID->SetScalarParameterValue(TEXT("NoiseStrength"), 0.74f);
		MID->SetScalarParameterValue(TEXT("Alpha"), 1.0f);
		MID->SetScalarParameterValue(TEXT("MaxOpacity"), BankMaxOpacity);
		MID->SetScalarParameterValue(TEXT("MinEmissive"), 1.2f);
		MID->SetScalarParameterValue(TEXT("Brightness"), 2.0f);
		MID->SetVectorParameterValue(TEXT("MistColor"), FLinearColor(0.82f, 0.84f, 0.87f, 1.0f));
	}
	UE_LOG(LogExoRender, Log, TEXT("ExoMountainFog: initialized (%d pooled banks, mesh %s, material %s, grid %dx%d @ %.0f cm, interval %.2f s)."),
		BankComps.Num(), PuffMesh ? *PuffMesh->GetName() : TEXT("?"), PuffMaterial ? *PuffMaterial->GetName() : TEXT("?"),
		GridHalfCount * 2 + 1, GridHalfCount * 2 + 1, GridSpacingCm, UpdateIntervalSeconds);
}

bool AExoMountainFog::GetCameraLocation(FVector& OutLocation) const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	if (const APlayerController* PC = World->GetFirstPlayerController())
	{
		if (PC->PlayerCameraManager)
		{
			OutLocation = PC->PlayerCameraManager->GetCameraLocation();
			return true;
		}
		if (const APawn* Pawn = PC->GetPawn())
		{
			OutLocation = Pawn->GetActorLocation();
			return true;
		}
	}
	return false;
}

void AExoMountainFog::ApplySkyTime(float Hour, float NightAmt, float GoldenAmt, float SunLightFrac)
{
	CurHour = ExoTime::WrapHours(Hour);
	CurNightAmt = FMath::Clamp(NightAmt, 0.0f, 1.0f);
	CurGoldenAmt = FMath::Clamp(GoldenAmt, 0.0f, 1.0f);
	(void)SunLightFrac;

	// Fog is strongest around dawn (04:00-09:00) and evening (18:00-23:00), soft around midday, light at deep night.
	CurTimeStrength = ExoTime::ComputeMountainFogTimeStrength(CurHour);

	// Light: warm white at dawn / dusk, neutral light grey by day, dim blue-grey at night (unlit emissive is
	// pre-exposure, so the night values are scaled to stay readable next to the moonlit scene without glowing).
	const FLinearColor DayCol(0.83f, 0.85f, 0.88f, 1.0f);
	const FLinearColor GoldCol(1.00f, 0.86f, 0.70f, 1.0f);
	const FLinearColor NightCol(0.46f, 0.58f, 0.82f, 1.0f);
	FLinearColor Col = FMath::Lerp(DayCol, GoldCol, CurGoldenAmt);
	Col = FMath::Lerp(Col, NightCol, CurNightAmt * (1.0f - 0.45f * CurGoldenAmt));
	CurMistR = Col.R;
	CurMistG = Col.G;
	CurMistB = Col.B;
	const float DayBright = FMath::Lerp(2.0f, 2.05f, CurGoldenAmt);
	const float NightBright = 0.42f;
	CurBrightness = FMath::Lerp(DayBright, NightBright, CurNightAmt);
	const float DayFloor = FMath::Lerp(1.2f, 1.12f, CurGoldenAmt);
	const float NightFloor = 0.30f;
	CurMinEmissive = FMath::Lerp(DayFloor, NightFloor, CurNightAmt);
	CurMaxOpacity = BankMaxOpacity;

	const float Delta = FMath::Abs(CurMistR - PushedMistR) + FMath::Abs(CurMistG - PushedMistG) + FMath::Abs(CurMistB - PushedMistB)
		+ FMath::Abs(CurBrightness - PushedBrightness) + FMath::Abs(CurMinEmissive - PushedMinEmissive) + FMath::Abs(CurMaxOpacity - PushedMaxOpacity);
	if (Delta > 0.004f)
	{
		PushTimeLookToMIDs();
	}
}

void AExoMountainFog::PushTimeLookToMIDs()
{
	PushedMistR = CurMistR;
	PushedMistG = CurMistG;
	PushedMistB = CurMistB;
	PushedBrightness = CurBrightness;
	PushedMinEmissive = CurMinEmissive;
	PushedMaxOpacity = CurMaxOpacity;
	const FLinearColor Col(CurMistR, CurMistG, CurMistB, 1.0f);
	for (UMaterialInstanceDynamic* MID : BankMIDs)
	{
		if (!MID)
		{
			continue;
		}
		MID->SetVectorParameterValue(TEXT("MistColor"), Col);
		MID->SetScalarParameterValue(TEXT("Brightness"), CurBrightness);
		MID->SetScalarParameterValue(TEXT("MinEmissive"), CurMinEmissive);
		MID->SetScalarParameterValue(TEXT("MaxOpacity"), CurMaxOpacity);
	}
}

void AExoMountainFog::ForceRefresh()
{
	ScanTimer = 1.0e9f;
	LastScanRealTime = -1.0e9;
}

int32 AExoMountainFog::GetPuffBudget() const
{
	// Hard pool size first (MaxBanks, clamped like InitFog).
	int32 Budget = FMath::Clamp(MaxBanks, 0, FMath::Max(BankComps.Num(), 48));
	const int32 CVarMax = CVarExoMountainFogMaxPuffs.GetValueOnGameThread();
	if (CVarMax >= 0)
	{
		Budget = FMath::Min(Budget, CVarMax);
	}
	else
	{
		// Auto by quality preset (never raises the pool above MaxBanks).
		int32 Preset = 1;
		if (const UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(this))
		{
			Preset = FMath::Clamp(static_cast<int32>(Quality->GetPreset()), 0, 3);
		}
		static const int32 GPresetPuffs[4] = { 0, 10, 16, 20 };
		Budget = FMath::Min(Budget, GPresetPuffs[Preset]);
	}
	return Budget;
}

const TCHAR* AExoMountainFog::GetLastRegionName() const
{
	if (SelectedCount <= 0)
	{
		return TEXT("flat");
	}
	int32 Peaks = 0;
	int32 Valleys = 0;
	for (const FCandidate& C : Candidates)
	{
		(C.bPeakCap ? Peaks : Valleys) += 1;
	}
	if (Peaks > 0 && Valleys > 0)
	{
		return TEXT("peaks+valleys");
	}
	return Peaks > 0 ? TEXT("peaks") : TEXT("valleys");
}

void AExoMountainFog::RefreshCandidates(UExoChunkSubsystem* Chunk, const FVector& CameraLocation)
{
	const double Start = FPlatformTime::Seconds();
	Candidates.Reset();
	SelectedCount = 0;
	SampledMaxReliefCm = 0;
	SampledValleys = 0;
	SampledPeaks = 0;

	const int32 Half = FMath::Clamp(GridHalfCount, 2, 12);
	const int32 N = Half * 2 + 1;
	const float S = FMath::Max(GridSpacingCm, 500.0f);
	if (!Chunk || !Chunk->IsWorldInitialized() || CVarExoMountainFog.GetValueOnGameThread() == 0)
	{
		LastScanMs = static_cast<float>((FPlatformTime::Seconds() - Start) * 1000.0);
		return;
	}
	// Stage 5.7 perf: selection is capped by the puff budget (Low 0 / Medium 10 / High 16 / Ultra 20, or
	// Exo.Sky.MountainFog.MaxPuffs). A zero budget skips the scan entirely (no candidates, no active banks).
	const int32 PickLimit = FMath::Min(FMath::Clamp(MaxBanks, 0, 48), GetPuffBudget());
	if (PickLimit <= 0)
	{
		TimeSinceLastScan = 0.0f;
		LastScanRealTime = FPlatformTime::Seconds();
		LastScanMs = static_cast<float>((FPlatformTime::Seconds() - Start) * 1000.0);
		return;
	}

	const int32 Cgx = FMath::FloorToInt(static_cast<float>(CameraLocation.X) / S);
	const int32 Cgy = FMath::FloorToInt(static_cast<float>(CameraLocation.Y) / S);
	const int32 OrigX = Cgx - Half;
	const int32 OrigY = Cgy - Half;

	TArray<float> H;
	H.SetNumUninitialized(N * N);
	for (int32 j = 0; j < N; ++j)
	{
		const float Wy = (static_cast<float>(OrigY + j) + 0.5f) * S;
		for (int32 i = 0; i < N; ++i)
		{
			const float Wx = (static_cast<float>(OrigX + i) + 0.5f) * S;
			H[j * N + i] = Chunk->GetTerrainHeightCm(Wx, Wy);
		}
	}

	struct FRaw
	{
		int32 I;
		int32 J;
		int32 Gx;
		int32 Gy;
		float Score;
		float Relief;
		float ValleyDepth;
		float Prom;
		float Hc;
		bool bPeak;
	};
	TArray<FRaw> Raw;
	Raw.Reserve(64);

	for (int32 j = 2; j <= N - 3; ++j)
	{
		for (int32 i = 2; i <= N - 3; ++i)
		{
			const float Hc = H[j * N + i];
			float Max3 = -1.0e9f;
			float Min3 = 1.0e9f;
			for (int32 dj = -1; dj <= 1; ++dj)
			{
				for (int32 di = -1; di <= 1; ++di)
				{
					const float V = H[(j + dj) * N + (i + di)];
					Max3 = FMath::Max(Max3, V);
					Min3 = FMath::Min(Min3, V);
				}
			}
			const float Relief = Max3 - Min3;
			float Sum5 = 0.0f;
			int32 Cnt5 = 0;
			for (int32 dj = -2; dj <= 2; ++dj)
			{
				for (int32 di = -2; di <= 2; ++di)
				{
					Sum5 += H[(j + dj) * N + (i + di)];
					++Cnt5;
				}
			}
			const float Mean5 = Sum5 / static_cast<float>(Cnt5);
			const float ValleyDepth = Mean5 - Hc;
			const float Prom = Hc - Mean5;
			SampledMaxReliefCm = FMath::Max(SampledMaxReliefCm, FMath::RoundToInt(Relief));

			const int32 Gx = OrigX + i;
			const int32 Gy = OrigY + j;
			const float Hash = 0.62f + 0.38f * Hash01(Gx, Gy, 0.0f);

			// Valley / hollow bank: low local relief + clearly below the neighbourhood mean.
			if (Relief >= MinReliefCm && ValleyDepth >= MinValleyDepthCm)
			{
				const float Score = (Relief * 0.55f + ValleyDepth * 1.6f) * Hash;
				++SampledValleys;
				if (Score >= MinBankScore)
				{
					Raw.Add({ i, j, Gx, Gy, Score, Relief, ValleyDepth, Prom, Hc, false });
				}
			}
			// Peak cap / cloud on the summit: a local high point with real prominence and relief.
			if (Relief >= PeakReliefCm && Prom >= 250.0f && Hc >= Max3 - 150.0f)
			{
				const float Score = (Prom * 1.3f + Relief * 0.45f + 150.0f) * (0.56f + 0.44f * Hash01(Gx, Gy, 1.0f));
				++SampledPeaks;
				if (Score >= MinBankScore)
				{
					Raw.Add({ i, j, Gx, Gy, Score, Relief, ValleyDepth, Prom, Hc, true });
				}
			}
		}
	}

	Raw.Sort([](const FRaw& A, const FRaw& B) { return A.Score > B.Score; });

	// Greedy selection: strongest first, at least 2 cells apart (Chebyshev) so banks do not pile up.
	TArray<FRaw> Picked;
	Picked.Reserve(PickLimit);
	for (const FRaw& R : Raw)
	{
		if (Picked.Num() >= PickLimit)
		{
			break;
		}
		bool bTooClose = false;
		for (const FRaw& P : Picked)
		{
			if (FMath::Max(FMath::Abs(P.Gx - R.Gx), FMath::Abs(P.Gy - R.Gy)) < 2)
			{
				bTooClose = true;
				break;
			}
		}
		if (!bTooClose)
		{
			Picked.Add(R);
		}
	}

	const float TopScore = Picked.Num() > 0 ? Picked[0].Score : 1.0f;
	Candidates.Reserve(Picked.Num());
	CandidateKeys.Reset();
	for (const FRaw& R : Picked)
	{
		FCandidate C;
		C.CellKey = MakeCellKey(R.Gx, R.Gy);
		C.Gx = R.Gx;
		C.Gy = R.Gy;
		C.Score = R.Score;
		C.Score01 = FMath::Clamp(0.45f + 0.55f * (R.Score - MinBankScore) / FMath::Max(TopScore - MinBankScore, 350.0f), 0.0f, 1.0f);
		C.bPeakCap = R.bPeak;
		const float Cx = (static_cast<float>(R.Gx) + 0.5f) * S;
		const float Cy = (static_cast<float>(R.Gy) + 0.5f) * S;
		if (R.bPeak)
		{
			// Rounded cloud sitting on the summit / ridge (hides the very top like a cap cloud).
			const float Rxy = FMath::Clamp(1350.0f + R.Prom * 0.38f, 1500.0f, 2700.0f);
			const float Rz = FMath::Clamp(720.0f + R.Prom * 0.26f, 820.0f, 1450.0f);
			C.Radii = FVector(Rxy, Rxy * (0.85f + 0.3f * Hash01(R.Gx, R.Gy, 2.0f)), Rz);
			C.Anchor = FVector(Cx, Cy, R.Hc + Rz * 0.22f);
		}
		else
		{
			// Wide, flat valley bank hugging the hollow floor.
			const float Rxy = FMath::Clamp(1700.0f + R.Relief * 0.45f + R.ValleyDepth * 0.35f, 2200.0f, 4400.0f);
			const float Rz = FMath::Clamp(620.0f + R.ValleyDepth * 0.38f, 680.0f, 1300.0f);
			C.Radii = FVector(Rxy, Rxy * (0.80f + 0.4f * Hash01(R.Gx, R.Gy, 3.0f)), Rz);
			C.Anchor = FVector(Cx, Cy, R.Hc + Rz * 0.58f);
		}
		CandidateKeys.Add(C.CellKey);
		Candidates.Add(C);
	}
	SelectedCount = Candidates.Num();

	// --- Assign candidates to pooled banks ---------------------------------------------------------------
	// 1. Keep banks whose cell is still selected (targets refreshed in place -> smooth follow as the player moves).
	for (FBankState& St : BankStates)
	{
		if (St.bAssigned)
		{
			const FCandidate* Match = Candidates.FindByPredicate([&St](const FCandidate& C) { return C.CellKey == St.CellKey; });
			if (Match)
			{
				St.TargetLoc = Match->Anchor;
				St.TargetRadii = Match->Radii;
				St.TargetAlpha = Match->Score01;
				St.MatchedScore01 = Match->Score01;
			}
			else
			{
				St.bAssigned = false;
				St.TargetAlpha = 0.0f;
				St.MatchedScore01 = 0.0f;
			}
		}
		else
		{
			St.TargetAlpha = 0.0f;
			St.MatchedScore01 = 0.0f;
		}
	}
	// 2. New candidates take the least visible free banks.
	for (const FCandidate& C : Candidates)
	{
		const bool bAlready = BankStates.ContainsByPredicate([&C](const FBankState& St) { return St.bAssigned && St.CellKey == C.CellKey; });
		if (bAlready)
		{
			continue;
		}
		int32 BestSlot = -1;
		float BestAlpha = 1.0e9f;
		const int32 SlotLimit = FMath::Min(BankStates.Num(), PickLimit);
		for (int32 s = 0; s < SlotLimit; ++s)
		{
			const FBankState& St = BankStates[s];
			if (!St.bAssigned && St.CurAlpha < BestAlpha)
			{
				BestAlpha = St.CurAlpha;
				BestSlot = s;
				if (St.CurAlpha <= 0.01f)
				{
					break;
				}
			}
		}
		if (BestSlot < 0)
		{
			break;
		}
		FBankState& St = BankStates[BestSlot];
		St.bAssigned = true;
		St.CellKey = C.CellKey;
		St.Anchor = C.Anchor;
		St.TargetLoc = C.Anchor;
		St.TargetRadii = C.Radii;
		St.TargetAlpha = C.Score01;
		St.MatchedScore01 = C.Score01;
		St.Phase = Hash01(C.Gx, C.Gy, 4.0f) * 6.2831853f;
		// Fresh banks pop in at their cell instead of sliding across the landscape from a previous location.
		St.CurLoc = C.Anchor;
		St.CurRadii = C.Radii;
	}
	// Note: after assignment, TargetAlpha is refreshed for kept banks below (score may have changed).

	TimeSinceLastScan = 0.0f;
	LastScanMs = static_cast<float>((FPlatformTime::Seconds() - Start) * 1000.0);
	LastScanRealTime = FPlatformTime::Seconds();
}

void AExoMountainFog::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	UWorld* World = GetWorld();
	if (!bInitialized || !World)
	{
		return;
	}
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.25f);
	TimeSinceLastScan += Dt;
	DriftTime += Dt;

	// Time-of-day look from the environment (single source of truth).
	if (const AExoWorldEnvironment* Env = EnvPtr.Get())
	{
		const float Hour = Env->GetWorldTimeHours();
		const float SunEl = Env->GetSunElevationDegrees();
		const float Golden = 1.0f - FMath::SmoothStep(0.0f, 11.0f, FMath::Abs(SunEl - 2.0f));
		ApplySkyTime(Hour, Env->GetNightAmount01(), Golden, 1.0f - Env->GetNightAmount01());
	}
	// Wind direction (XY) for the slow drift.
	if (const UExoWindSubsystem* Wind = UExoWindSubsystem::Get(World))
	{
		const FVector Wd = Wind->GetWindDirection();
		const FVector Flat(Wd.X, Wd.Y, 0.0f);
		if (!Flat.IsNearlyZero(0.01f))
		{
			WindDir2D = Flat.GetSafeNormal();
		}
	}

	FVector Camera = FVector::ZeroVector;
	const bool bHasCamera = GetCameraLocation(Camera);
	const int32 MasterOn = CVarExoMountainFog.GetValueOnGameThread() != 0 ? 1 : 0;
	const float StrengthCvar = MasterOn ? FMath::Clamp(CVarExoMountainFogStrength.GetValueOnGameThread(), 0.0f, 4.0f) : 0.0f;

	// Terrain scan (throttled): only when enabled and the camera moved / interval elapsed.
	ScanTimer += Dt;
	if (ScanTimer >= FMath::Max(UpdateIntervalSeconds, 0.1f))
	{
		ScanTimer = 0.0f;
		if (bAssetsOk && bHasCamera)
		{
			UExoChunkSubsystem* Chunk = World->GetSubsystem<UExoChunkSubsystem>();
			RefreshCandidates(Chunk, Camera);
			if (!bLoggedScanOnce && SelectedCount > 0)
			{
				bLoggedScanOnce = true;
				UE_LOG(LogExoRender, Log, TEXT("ExoMountainFog: first relief scan at (%.0f, %.0f): maxRelief=%.1f m valleys=%d peaks=%d selected=%d (%s) scan %.3f ms."),
					Camera.X * 0.01f, Camera.Y * 0.01f, SampledMaxReliefCm * 0.01f, SampledValleys, SampledPeaks, SelectedCount, GetLastRegionName(), LastScanMs);
			}
		}
		else if (!bHasCamera || !World->GetSubsystem<UExoChunkSubsystem>())
		{
			Candidates.Reset();
			SelectedCount = 0;
		}
	}

	// Smooth banks: fade, ease, drift, apply.
	// Stage 5.7 perf: only the first Budget slots are allowed to render; slots above the budget are released
	// immediately (no fade) so a preset down-switch / Exo.Sky.MountainFog.MaxPuffs drop saves GPU the same frame.
	ActiveBanks = 0;
	const int32 Budget = GetPuffBudget();
	if (Budget != AppliedPuffBudget)
	{
		AppliedPuffBudget = Budget;
		UE_LOG(LogExoRender, Log, TEXT("ExoMountainFog: puff budget -> %d (pool %d, Exo.Sky.MountainFog.MaxPuffs=%d, requested %d)."),
			Budget, BankComps.Num(), CVarExoMountainFogMaxPuffs.GetValueOnGameThread(), SelectedCount);
	}
	const float DriftOmega = DriftSpeedCmS / FMath::Max(DriftAmplitudeCm, 1.0f);
	const FVector DriftPerp(-WindDir2D.Y, WindDir2D.X, 0.0f);
	const float SpatialFadeCm = static_cast<float>(FMath::Clamp(GridHalfCount, 2, 12)) * FMath::Max(GridSpacingCm, 500.0f);
	for (int32 s = 0; s < BankComps.Num(); ++s)
	{
		UStaticMeshComponent* Comp = BankComps[s];
		UMaterialInstanceDynamic* MID = BankMIDs[s];
		if (!Comp || !MID)
		{
			continue;
		}
		FBankState& St = BankStates[s];
		if (s >= Budget)
		{
			if (St.bVisible)
			{
				St.bVisible = false;
				Comp->SetVisibility(false);
			}
			St.CurAlpha = 0.0f;
			St.TargetAlpha = 0.0f;
			St.MatchedScore01 = 0.0f;
			St.bAssigned = false;
			St.LastPushedDensity = -1.0f;
			continue;
		}
		// Score comes from the last terrain scan (refreshed in RefreshCandidates) - no per-frame candidate search.
		const float Score01 = St.bAssigned ? St.MatchedScore01 : 0.0f;
		float WantAlpha = 0.0f;
		if (Score01 > 0.0f && StrengthCvar > 0.001f && bHasCamera)
		{
			const FVector2D Delta(St.Anchor.X - Camera.X, St.Anchor.Y - Camera.Y);
			const float Dist = static_cast<float>(Delta.Size());
			// Fade out toward the edge of the scanned grid and right around the camera (no fog wall in the face).
			const float EdgeFade = 1.0f - FMath::SmoothStep(SpatialFadeCm * 0.72f, SpatialFadeCm * 0.96f, Dist);
			const float NearFade = FMath::SmoothStep(900.0f, 3200.0f, Dist);
			const float TimeNoise = 0.86f + 0.14f * FMath::Sin(DriftTime * 0.09 + St.Phase * 1.3f + static_cast<float>(St.CellKey & 0xFF) * 0.37f);
			WantAlpha = FMath::Clamp(Score01 * CurTimeStrength * StrengthCvar * EdgeFade * NearFade * TimeNoise, 0.0f, 1.0f);
		}
		St.TargetAlpha = WantAlpha;
		St.CurAlpha = FMath::FInterpConstantTo(St.CurAlpha, St.TargetAlpha, Dt, FMath::Max(FadeAlphaPerSecond, 0.01f));
		St.CurLoc = FMath::VInterpTo(St.CurLoc, St.TargetLoc, Dt, MoveInterpSpeed);
		St.CurRadii = FMath::VInterpTo(St.CurRadii, St.TargetRadii, Dt, MoveInterpSpeed);

		if (St.CurAlpha > 0.004f)
		{
			++ActiveBanks;
			// Slow wind-driven drift around the anchor + a gentle vertical breath.
			const float Ph = DriftTime * DriftOmega + St.Phase;
			const FVector Drift = WindDir2D * (FMath::Sin(Ph) * DriftAmplitudeCm) + DriftPerp * (FMath::Cos(Ph * 0.7f + 1.1f) * DriftAmplitudeCm * 0.3f);
			const float Bob = FMath::Sin(DriftTime * 0.11f + St.Phase * 1.7f) * 90.0f;
			const FVector Loc = St.CurLoc + Drift + FVector(0.0f, 0.0f, Bob);
			Comp->SetWorldLocationAndRotation(Loc, FRotator(0.0f, St.Phase * 57.29578f + FMath::Sin(Ph * 0.5f) * 6.0f, 0.0f));
			// SM_FogPuff radius = 50 cm -> actor scale = radii / 50.
			Comp->SetWorldScale3D(FVector(
				FMath::Max(St.CurRadii.X, 200.0f) / 50.0f,
				FMath::Max(St.CurRadii.Y, 200.0f) / 50.0f,
				FMath::Max(St.CurRadii.Z, 150.0f) / 50.0f));
			const float Density = FMath::Clamp(BankDensity * St.CurAlpha * CurTimeStrength * StrengthCvar, 0.0f, 2.0f);
			// Skip redundant MID writes while the density is steady (fade in/out and time-of-day still update it).
			if (FMath::Abs(Density - St.LastPushedDensity) > 0.0015f)
			{
				St.LastPushedDensity = Density;
				MID->SetScalarParameterValue(TEXT("Density"), Density);
			}
			if (!St.bVisible)
			{
				St.bVisible = true;
				Comp->SetVisibility(true);
			}
		}
		else if (St.bVisible)
		{
			St.bVisible = false;
			Comp->SetVisibility(false);
			St.CurAlpha = 0.0f;
			St.bAssigned = false;
			St.MatchedScore01 = 0.0f;
			St.LastPushedDensity = -1.0f;
		}
	}
	// Release banks that faded out.
	for (FBankState& St : BankStates)
	{
		if (!St.bVisible && St.CurAlpha <= 0.004f)
		{
			St.CurAlpha = 0.0f;
			St.bAssigned = false;
		}
	}

	// Throttled diagnostic line while banks are active (every 5 s, only with the scan log enabled).
	const double NowReal = FPlatformTime::Seconds();
	if (SelectedCount > 0 && NowReal - LastLoggedStatRealTime >= 15.0 && ExoStreamLogEnabled())
	{
		LastLoggedStatRealTime = NowReal;
		LogStats(TEXT("periodic"));
	}
}

void AExoMountainFog::LogStats(const TCHAR* Reason) const
{
	UE_LOG(LogExoRender, Log,
		TEXT("ExoMountainFogStats: active=%d/%d selected=%d maxRelief=%.1f m valleys=%d peaks=%d region=%s scanMs=%.3f sinceScan=%.2fs | hour=%.2f night=%.2f golden=%.2f timeStrength=%.2f fogStrengthCvar=%.2f | color=(%.2f,%.2f,%.2f) brightness=%.2f minEmissive=%.2f maxOpacity=%.2f (%s)"),
		ActiveBanks, BankComps.Num(), SelectedCount, SampledMaxReliefCm * 0.01f, SampledValleys, SampledPeaks, GetLastRegionName(), LastScanMs, TimeSinceLastScan,
		CurHour, CurNightAmt, CurGoldenAmt, CurTimeStrength, CVarExoMountainFogStrength.GetValueOnGameThread(),
		CurMistR, CurMistG, CurMistB, CurBrightness, CurMinEmissive, CurMaxOpacity, Reason ? Reason : TEXT("log"));
}

// ============================================================================
// Console command: ExoMountainFogStats
// ============================================================================
namespace
{
	void HandleExoMountainFogStatsCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = World;
		if (!TargetWorld && GEngine)
		{
			for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
			{
				if (Ctx.World() && Ctx.World()->IsGameWorld())
				{
					TargetWorld = Ctx.World();
					break;
				}
			}
		}
		AExoMountainFog* Fog = nullptr;
		if (TargetWorld)
		{
			for (TActorIterator<AExoMountainFog> It(TargetWorld); It; ++It)
			{
				Fog = *It;
				break;
			}
		}
		if (Fog)
		{
			Fog->LogStats(TEXT("ExoMountainFogStats"));
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoMountainFogStats: no mountain fog actor in this world (Exo.Sky.MountainFog=%d Exo.Sky.MountainFogStrength=%.2f)."),
				CVarExoMountainFog.GetValueOnGameThread(), CVarExoMountainFogStrength.GetValueOnGameThread());
		}
		if (Args.Num() > 0 && Fog)
		{
			Fog->ForceRefresh();
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoMountainFogStatsCmd(
		TEXT("ExoMountainFogStats"),
		TEXT("Log the mountain fog state (active banks, terrain scan stats, time-of-day look). Optional arg: rescan now."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoMountainFogStatsCommand));
}
