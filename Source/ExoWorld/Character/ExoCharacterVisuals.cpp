// ExoWorld Stage 5.1/5.2 (Agent CHAR) — first-person Survival-Character arm + held-item viewmodel + third-person
// remote-player body. See Character/ExoCharacterVisuals.h for the overview and the QA-only console variables.

#include "Character/ExoCharacterVisuals.h"

#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionTypes.h"
#include "Core/ExoLog.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoStage4Types.h"

#include "Animation/AnimSequence.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Camera/CameraComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "ReferenceSkeleton.h"

// ============================================================================ QA console variables (harmless in normal play)

static TAutoConsoleVariable<int32> CVarExoCharShowRemoteBody(
	TEXT("Exo.Char.ShowRemoteBody"), 0,
	TEXT("QA only: 1 = also show the third-person remote body on the locally controlled pawn (default 0; other players always see it)."),
	ECVF_Cheat);

static TAutoConsoleVariable<int32> CVarExoCharDebugThirdPerson(
	TEXT("Exo.Char.DebugThirdPerson"), 0,
	TEXT("QA only: 1 = move the local camera in front of the pawn, looking back at the remote body (default 0)."),
	ECVF_Cheat);

static TAutoConsoleVariable<int32> CVarExoCharNoFpArm(
	TEXT("Exo.Char.NoFpArm"), 0,
	TEXT("QA only: 1 = disable the Survival Character first-person arm (used to verify the old static-mesh fallback)."),
	ECVF_Cheat);

namespace
{
	AExoPlayerCharacter* FindLocalExoCharacterWorld(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			return Cast<AExoPlayerCharacter>(PC->GetPawn());
		}
		return nullptr;
	}
}

// ============================================================================ QA-only console commands

// Exo.Char.QAPinBlock <hotbar 0..7> <blockId|empty>  — pin/clear a construction block on the local inventory + select it.
static FAutoConsoleCommandWithWorldAndArgs GExoCharQAPinBlock(
	TEXT("Exo.Char.QAPinBlock"),
	TEXT("QA only: pin a construction block to a hotbar cell (Exo.Char.QAPinBlock <hotbar 0..7> <blockId>; empty blockId clears)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		AExoPlayerCharacter* Char = FindLocalExoCharacterWorld(World);
		AExoPlayerController* PC = Char ? Cast<AExoPlayerController>(Char->GetController()) : nullptr;
		UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
		if (!Inv || Args.Num() < 1)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] QAPinBlock: usage Exo.Char.QAPinBlock <hotbar 0..7> <blockId>"));
			return;
		}
		const int32 Cell = FMath::Clamp(FCString::Atoi(*Args[0]), 0, UExoInventoryComponent::NumHotbar - 1);
		if (Args.Num() >= 2)
		{
			Inv->AssignBlockHotbar_Server(Cell, FName(*Args[1]));
			Inv->SelectHotbar_Server(Cell);
			UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] QAPinBlock: cell %d <- '%s'"), Cell, *Args[1]);
		}
		else
		{
			Inv->ClearHotbar_Server(Cell);
			UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] QAPinBlock: cell %d cleared"), Cell);
		}
	}));

// ---------------------------------------------------------------------------- QA-only deferred script runner
// Lets windowed QA runs drive the local player without stealing desktop focus (other agents' UE windows may be
// open). Launch with:  -ExoCharQAFile=<absolute path to a UTF-8 text file>  (one command per line):
//   wait <sec> | hotbar <0..7> | give <item>:<count> | clear <cell> | pin <cell> <blockId> | item <cell> <itemId> [count]
//   build <blockId> | build off | rotate_yaw <steps> | remote <0|1> | thirdperson <0|1> | log <tag>
// Every mutating step is followed by a short delay; `log <tag>` prints "[ExoChar] QA MARK <tag> <held info>" so an
// external screenshot driver can sync on the log. QA-only; never touched in normal play.
namespace ExoQA
{
	TArray<FString> GSteps;
	int32 GStepIndex = 0;
	double GNextStepTime = 0.0;
	double GStartTime = 0.0;
	FTSTicker::FDelegateHandle GTicker;
	// Simulated held inputs for the body QA (applied every frame by Tick; no desktop focus needed).
	float GMoveForward = 0.0f;
	float GMoveRight = 0.0f;
	bool bQSprintHeld = false;
	bool bQCrouchHeld = false;
	double GJumpReleaseTime = -1.0;

	AExoPlayerCharacter* FindLocalChar()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			UWorld* World = Ctx.World();
			if (World && (Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE))
			{
				if (AExoPlayerCharacter* Char = FindLocalExoCharacterWorld(World))
				{
					return Char;
				}
			}
		}
		return nullptr;
	}

	void Stop()
	{
		if (AExoPlayerCharacter* Char = FindLocalChar())
		{
			if (bQSprintHeld)
			{
				Char->SprintReleased();
			}
			if (bQCrouchHeld)
			{
				Char->CrouchReleased();
			}
		}
		GMoveForward = 0.0f;
		GMoveRight = 0.0f;
		bQSprintHeld = false;
		bQCrouchHeld = false;
		if (GTicker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(GTicker);
			GTicker.Reset();
		}
	}

	FString CurrentInfoString(const AExoPlayerCharacter* Char)
	{
		const UExoCharacterVisuals* V = Char ? Char->GetCharacterVisuals() : nullptr;
		if (!V)
		{
			return TEXT("no-visuals");
		}
		return FString::Printf(TEXT("held=%s item=%s mesh=%s remoteVisible=%d clip=%d ghostYaw=%.0f %s"),
			*V->GetHeldSourceLabel(), *V->GetHeldItemId().ToString(), *V->GetHeldMeshPath(), V->IsRemoteBodyVisible() ? 1 : 0, V->GetRemoteClipIndex(),
			V->GetDebugGhostYaw(), *V->BuildQaDiagString());
	}

	void ExecuteStep(const FString& Line)
	{
		TArray<FString> Tokens;
		Line.ParseIntoArray(Tokens, TEXT(" "), true);
		if (Tokens.Num() == 0)
		{
			return;
		}
		const FString Cmd = Tokens[0].ToLower();
		AExoPlayerCharacter* Char = FindLocalChar();
		AExoPlayerController* PC = Char ? Cast<AExoPlayerController>(Char->GetController()) : nullptr;
		UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;
		UExoBuildComponent* Build = PC ? PC->GetBuildSystem() : nullptr;
		if (Cmd == TEXT("wait") && Tokens.Num() >= 2)
		{
			GNextStepTime = FPlatformTime::Seconds() + FCString::Atof(*Tokens[1]);
			return;
		}
		if (Cmd == TEXT("hotbar") && Tokens.Num() >= 2 && Inv)
		{
			const int32 Cell = FMath::Clamp(FCString::Atoi(*Tokens[1]), 0, UExoInventoryComponent::NumHotbar - 1);
			Inv->SelectHotbar_Server(Cell);
		}
		else if (Cmd == TEXT("give") && Tokens.Num() >= 2 && Inv)
		{
			FString Id = Tokens[1];
			FString CountStr;
			if (!Id.Split(TEXT(":"), &Id, &CountStr))
			{
				Id.Split(TEXT(" "), &Id, &CountStr);
			}
			Inv->GrantItem(FName(*Id), CountStr.IsEmpty() ? 1 : FMath::Max(1, FCString::Atoi(*CountStr)));
		}
		else if (Cmd == TEXT("clear") && Tokens.Num() >= 2 && Inv)
		{
			Inv->ClearHotbar_Server(FMath::Clamp(FCString::Atoi(*Tokens[1]), 0, UExoInventoryComponent::NumHotbar - 1));
		}
		else if (Cmd == TEXT("pin") && Tokens.Num() >= 3 && Inv)
		{
			const int32 Cell = FMath::Clamp(FCString::Atoi(*Tokens[1]), 0, UExoInventoryComponent::NumHotbar - 1);
			Inv->AssignBlockHotbar_Server(Cell, FName(*Tokens[2]));
			Inv->SelectHotbar_Server(Cell);
		}
		else if (Cmd == TEXT("item") && Tokens.Num() >= 3 && Inv)
		{
			const int32 Cell = FMath::Clamp(FCString::Atoi(*Tokens[1]), 0, UExoInventoryComponent::NumHotbar - 1);
			const FName Id(*Tokens[2]);
			const int32 Count = Tokens.Num() >= 4 ? FMath::Max(1, FCString::Atoi(*Tokens[3])) : 1;
			Inv->GrantItem(Id, Count);
			const int32 Slot = Inv->FindSlotWithItem(Id);
			if (Slot != INDEX_NONE)
			{
				Inv->AssignHotbar_Server(Cell, Slot);
				Inv->SelectHotbar_Server(Cell);
			}
		}
		else if (Cmd == TEXT("build") && Tokens.Num() >= 2 && Build)
		{
			if (Tokens[1].ToLower() == TEXT("off"))
			{
				Build->ExitBuildMode();
			}
			else
			{
				Build->EnterBuildMode(FName(*Tokens[1]));
			}
		}
		else if (Cmd == TEXT("rotate_yaw") && Tokens.Num() >= 2 && Build)
		{
			Build->RotateYaw(FCString::Atoi(*Tokens[1]));
		}
		else if (Cmd == TEXT("yaw") && Tokens.Num() >= 2 && PC)
		{
			// QA: add degrees to the local control yaw (turns the pawn; the third-person QA camera turns with it).
			FRotator R = PC->GetControlRotation();
			R.Yaw += FCString::Atof(*Tokens[1]);
			PC->SetControlRotation(R);
		}
		else if (Cmd == TEXT("move") && Tokens.Num() >= 3)
		{
			// QA: hold movement input (world axes via the pawn's own MoveForward/MoveRight handlers) until changed.
			GMoveForward = FCString::Atof(*Tokens[1]);
			GMoveRight = FCString::Atof(*Tokens[2]);
		}
		else if (Cmd == TEXT("sprint") && Char)
		{
			const bool bWant = Tokens.Num() >= 2 && FCString::Atoi(*Tokens[1]) != 0;
			if (bWant != bQSprintHeld)
			{
				bQSprintHeld = bWant;
				if (bWant)
				{
					Char->SprintPressed();
				}
				else
				{
					Char->SprintReleased();
				}
			}
		}
		else if (Cmd == TEXT("crouch") && Char)
		{
			const bool bWant = Tokens.Num() >= 2 && FCString::Atoi(*Tokens[1]) != 0;
			if (bWant != bQCrouchHeld)
			{
				bQCrouchHeld = bWant;
				if (bWant)
				{
					Char->CrouchPressed();
				}
				else
				{
					Char->CrouchReleased();
				}
			}
		}
		else if (Cmd == TEXT("jump") && Char)
		{
			// ACharacter::Jump only arms bPressedJump; releasing in the same frame would cancel it (JumpReleased →
			// StopJumping clears bPressedJump), so the release is delayed to the next frames.
			Char->JumpPressed();
			GJumpReleaseTime = FPlatformTime::Seconds() + 0.12;
		}
		else if (Cmd == TEXT("remote"))
		{
			if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.Char.ShowRemoteBody")))
			{
				Var->Set(Tokens.Num() >= 2 ? FCString::Atoi(*Tokens[1]) : 0, ECVF_SetByCode);
			}
		}
		else if (Cmd == TEXT("thirdperson"))
		{
			if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.Char.DebugThirdPerson")))
			{
				Var->Set(Tokens.Num() >= 2 ? FCString::Atoi(*Tokens[1]) : 0, ECVF_SetByCode);
			}
		}
		else if (Cmd == TEXT("log"))
		{
			const FString Tag = Tokens.Num() >= 2 ? Tokens[1] : FString(TEXT("-"));
			UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] QA MARK %s %s"), *Tag, *CurrentInfoString(Char));
		}
		// Heavy steps (inventory / build state) settle for ~0.85 s; motion / QA-control steps continue immediately.
		const bool bHeavy = Cmd == TEXT("hotbar") || Cmd == TEXT("give") || Cmd == TEXT("clear") || Cmd == TEXT("pin") || Cmd == TEXT("item") || Cmd == TEXT("build") || Cmd == TEXT("rotate_yaw");
		GNextStepTime = FPlatformTime::Seconds() + (bHeavy ? 0.85 : (Cmd == TEXT("log") ? 0.02 : 0.03));
	}

	bool Tick(float DeltaTime)
	{
		const double Now = FPlatformTime::Seconds();
		if (Now - GStartTime > 300.0 || GStepIndex >= GSteps.Num())
		{
			Stop();
			return false;
		}
		AExoPlayerCharacter* Char = FindLocalChar();
		if (Char && GJumpReleaseTime > 0.0 && Now >= GJumpReleaseTime)
		{
			GJumpReleaseTime = -1.0;
			Char->JumpReleased();
		}
		if (Char && (GMoveForward != 0.0f || GMoveRight != 0.0f))
		{
			if (GMoveForward != 0.0f)
			{
				Char->MoveForward(GMoveForward);
			}
			if (GMoveRight != 0.0f)
			{
				Char->MoveRight(GMoveRight);
			}
		}
		if (Now < GNextStepTime)
		{
			return true;
		}
		const UExoCharacterVisuals* V = Char ? Char->GetCharacterVisuals() : nullptr;
		if (!V || !V->IsRemoteBodyReady())
		{
			return true; // pawn / assets not ready yet
		}
		ExecuteStep(GSteps[GStepIndex++]);
		return true;
	}

	void StartFromCommandLine()
	{
		const FString CmdLine = FCommandLine::Get();
		const FString Key = TEXT("-ExoCharQAFile=");
		int32 Pos = CmdLine.Find(Key, ESearchCase::IgnoreCase);
		if (Pos == INDEX_NONE)
		{
			return;
		}
		FString Path = CmdLine.Mid(Pos + Key.Len());
		if (Path.StartsWith(TEXT("\"")))
		{
			Path = Path.Mid(1);
			const int32 EndQuote = Path.Find(TEXT("\""));
			if (EndQuote != INDEX_NONE)
			{
				Path = Path.Left(EndQuote);
			}
		}
		else
		{
			int32 Space = INDEX_NONE;
			if (Path.FindChar(TEXT(' '), Space))
			{
				Path = Path.Left(Space);
			}
		}
		Path.TrimQuotesInline();
		if (!FFileHelper::LoadFileToStringArray(GSteps, *Path))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] QA script file could not be read: %s"), *Path);
			return;
		}
		GSteps.RemoveAll([](const FString& S) { const FString T = S.TrimStartAndEnd(); return T.IsEmpty() || T.StartsWith(TEXT("#")); });
		GStepIndex = 0;
		GNextStepTime = FPlatformTime::Seconds() + 0.5;
		GStartTime = FPlatformTime::Seconds();
		GTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&Tick), 0.0f);
		UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] QA script loaded: %s (%d steps)"), *Path, GSteps.Num());
	}
}

// Exo.Char.QAInfo — log the local pawn's held viewmodel, FP arm, and remote body state.
static FAutoConsoleCommandWithWorld GExoCharQAInfo(
	TEXT("Exo.Char.QAInfo"),
	TEXT("QA only: log the local pawn's held viewmodel / FP arm / remote body state."),
	FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
	{
		AExoPlayerCharacter* Char = FindLocalExoCharacterWorld(World);
		UExoCharacterVisuals* V = Char ? Char->GetCharacterVisuals() : nullptr;
		if (!V)
		{
			UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] QAInfo: no local ExoPlayerCharacter."));
			return;
		}
		UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] QAInfo: held source=%s item=%s mesh=%s | fpArm=%d | remoteBody visible=%d clip=%d | %s"),
			*V->GetHeldSourceLabel(), *V->GetHeldItemId().ToString(), *V->GetHeldMeshPath(), V->IsFpArmReady() ? 1 : 0, V->IsRemoteBodyVisible() ? 1 : 0,
			V->GetRemoteClipIndex(), *V->BuildQaDiagString());
	}));

// ============================================================================ UExoRemoteBodyComponent (procedural crouch)

UExoRemoteBodyComponent::UExoRemoteBodyComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	bEnableUpdateRateOptimizations = false;
}

void UExoRemoteBodyComponent::CacheCrouchBones()
{
	bCrouchBonesCached = false;
	UpperBones.Reset();
	bLegBone.Reset();
	PelvisIdx = INDEX_NONE;
	for (int32 s = 0; s < 2; ++s)
	{
		ThighIdx[s] = CalfIdx[s] = FootIdx[s] = INDEX_NONE;
	}
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	if (!Mesh)
	{
		return;
	}
	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	const int32 Num = Ref.GetNum();
	if (Num <= 0)
	{
		return;
	}
	auto Find = [&Ref](const TCHAR* Name) { return Ref.FindBoneIndex(FName(Name)); };
	PelvisIdx = Find(TEXT("pelvis"));
	ThighIdx[0] = Find(TEXT("thigh_l"));
	ThighIdx[1] = Find(TEXT("thigh_r"));
	CalfIdx[0] = Find(TEXT("calf_l"));
	CalfIdx[1] = Find(TEXT("calf_r"));
	FootIdx[0] = Find(TEXT("foot_l"));
	FootIdx[1] = Find(TEXT("foot_r"));
	if (PelvisIdx == INDEX_NONE || ThighIdx[0] == INDEX_NONE || ThighIdx[1] == INDEX_NONE || CalfIdx[0] == INDEX_NONE || CalfIdx[1] == INDEX_NONE || FootIdx[0] == INDEX_NONE || FootIdx[1] == INDEX_NONE)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s: crouch bones missing (pelvis/thigh/calf/foot) - procedural crouch disabled."), *GetName());
		return;
	}

	// Leg bones: every descendant of thigh_l / thigh_r.
	bLegBone.Init(false, Num);
	for (int32 i = 0; i < Num; ++i)
	{
		int32 P = Ref.GetParentIndex(i);
		while (P != INDEX_NONE)
		{
			if (P == ThighIdx[0] || P == ThighIdx[1])
			{
				bLegBone[i] = true;
				break;
			}
			P = Ref.GetParentIndex(P);
		}
	}
	// Upper body: descendants of pelvis (pelvis included) that are not leg bones.
	for (int32 i = 0; i < Num; ++i)
	{
		if (bLegBone[i] || i == 0)
		{
			continue;
		}
		int32 P = (i == PelvisIdx) ? PelvisIdx : Ref.GetParentIndex(i);
		bool bUnderPelvis = (i == PelvisIdx);
		while (!bUnderPelvis && P != INDEX_NONE)
		{
			if (P == PelvisIdx)
			{
				bUnderPelvis = true;
				break;
			}
			P = Ref.GetParentIndex(P);
		}
		if (bUnderPelvis)
		{
			UpperBones.Add(i);
		}
	}

	// Facing from the reference pose: ankle -> toe of the left foot, horizontal.
	const TArray<FTransform>& Local = Ref.GetRefBonePose();
	TArray<FTransform> CS;
	CS.SetNum(Num);
	for (int32 i = 0; i < Num; ++i)
	{
		const int32 P = Ref.GetParentIndex(i);
		CS[i] = (P == INDEX_NONE) ? Local[i] : Local[i] * CS[P];
	}
	const int32 BallL = Find(TEXT("ball_l"));
	if (BallL != INDEX_NONE)
	{
		FVector F = CS[BallL].GetTranslation() - CS[FootIdx[0]].GetTranslation();
		F.Z = 0.0;
		if (F.Normalize())
		{
			Forward2D = F;
		}
	}
	bCrouchBonesCached = true;
	UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s procedural crouch rig: bones=%d upper=%d legBones=%d forward=(%.2f,%.2f) pelvisZ=%.1f hipZ=%.1f kneeZ=%.1f ankleZ=%.1f"),
		*GetName(), Num, UpperBones.Num(), bLegBone.FilterByPredicate([](bool B) { return B; }).Num(), Forward2D.X, Forward2D.Y,
		CS[PelvisIdx].GetTranslation().Z, CS[ThighIdx[0]].GetTranslation().Z, CS[CalfIdx[0]].GetTranslation().Z, CS[FootIdx[0]].GetTranslation().Z);
}

void UExoRemoteBodyComponent::ApplyCrouchPose()
{
	if (!bCrouchBonesCached || CrouchAlpha <= 0.0005f)
	{
		return;
	}
	const TArray<FTransform>& ReadTransforms = GetComponentSpaceTransforms();
	const int32 Num = ReadTransforms.Num();
	if (Num == 0 || Num != bLegBone.Num() || PelvisIdx >= Num || ThighIdx[0] >= Num || ThighIdx[1] >= Num || CalfIdx[0] >= Num || CalfIdx[1] >= Num || FootIdx[0] >= Num || FootIdx[1] >= Num)
	{
		return;
	}
	// The read buffer holds the pose that the renderer / GPU skin cache consumes later this frame
	// (SendRenderDynamicData_Concurrent); modify it in place after the animation evaluation.
	TArray<FTransform>& T = const_cast<TArray<FTransform>&>(ReadTransforms);

	const float A = FMath::Clamp(CrouchAlpha, 0.0f, 1.0f);
	const FVector Fwd = Forward2D;
	const FQuat LeanQ(FVector::CrossProduct(FVector::UpVector, Fwd).GetSafeNormal(), FMath::DegreesToRadians(CrouchLeanDeg * A));
	const FVector PelvisP = T[PelvisIdx].GetTranslation();
	const FVector Offset = -Fwd * (CrouchBackShiftCm * A) - FVector(0.0, 0.0, CrouchDropCm * A);

	// Save the leg joints of the animated pose before the upper body is moved.
	FTransform Thigh0[2], Calf0[2];
	FVector Hip0[2], Knee0[2], Ankle0[2];
	for (int32 s = 0; s < 2; ++s)
	{
		Thigh0[s] = T[ThighIdx[s]];
		Calf0[s] = T[CalfIdx[s]];
		Hip0[s] = Thigh0[s].GetTranslation();
		Knee0[s] = Calf0[s].GetTranslation();
		Ankle0[s] = T[FootIdx[s]].GetTranslation();
	}

	// 1) Upper body (pelvis, spine, arms, head, backpack): rigid lowering + forward lean about the pelvis.
	for (int32 i : UpperBones)
	{
		const FTransform& X = T[i];
		const FVector P = PelvisP + Offset + LeanQ.RotateVector(X.GetTranslation() - PelvisP);
		T[i] = FTransform(LeanQ * X.GetRotation(), P, X.GetScale3D());
	}

	// 2) Legs: two-bone IK from the lowered hip to the planted ankle, knee pushed along the facing direction.
	for (int32 s = 0; s < 2; ++s)
	{
		const FVector H = PelvisP + Offset + LeanQ.RotateVector(Hip0[s] - PelvisP);
		const FVector A0 = Ankle0[s];
		const float L1 = FVector::Dist(Knee0[s], Hip0[s]);
		const float L2 = FVector::Dist(A0, Knee0[s]);
		FVector D = A0 - H;
		float d = static_cast<float>(D.Size());
		if (L1 < 1.0f || L2 < 1.0f || d < 1.0f)
		{
			continue;
		}
		const float MaxD = (L1 + L2) * 0.997f;
		const float MinD = FMath::Abs(L1 - L2) + 1.0f;
		d = FMath::Clamp(d, MinD, MaxD);
		const FVector N = D.GetSafeNormal();
		FVector Perp = Fwd - N * FVector::DotProduct(Fwd, N);
		if (!Perp.Normalize())
		{
			Perp = FVector::CrossProduct(N, FVector::UpVector).GetSafeNormal();
			if (Perp.IsNearlyZero())
			{
				Perp = FVector::UpVector;
			}
		}
		const float a = (d * d + L1 * L1 - L2 * L2) / (2.0f * d);
		const float h = FMath::Sqrt(FMath::Max(L1 * L1 - a * a, 0.0f));
		const FVector K = H + N * a + Perp * h;

		// Thigh: rotate about the hip so hip->knee follows the IK solution; the knee lands on K.
		const FQuat QThigh = FQuat::FindBetweenNormals((Knee0[s] - Hip0[s]).GetSafeNormal(), (K - H).GetSafeNormal());
		T[ThighIdx[s]] = FTransform(QThigh * Thigh0[s].GetRotation(), H + QThigh.RotateVector(Thigh0[s].GetTranslation() - Hip0[s]), Thigh0[s].GetScale3D());
		// Calf: rotate about the knee so knee->ankle reaches the planted ankle.
		const FQuat QCalf = FQuat::FindBetweenNormals((A0 - Knee0[s]).GetSafeNormal(), (A0 - K).GetSafeNormal());
		T[CalfIdx[s]] = FTransform(QCalf * Calf0[s].GetRotation(), K + QCalf.RotateVector(Calf0[s].GetTranslation() - Knee0[s]), Calf0[s].GetScale3D());
		// Foot / ball / toes are left untouched: the foot stays planted exactly where the clip placed it.
	}
	MarkRenderDynamicDataDirty();
}

void UExoRemoteBodyComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	if (CrouchAlpha > 0.0005f && bCrouchBonesCached)
	{
		// With a.ParallelAnimEvaluation=1 the pose evaluation is still running as a task when Super::TickComponent
		// returns. Wait for it and finalize (PostAnimEvaluation → buffer flip) so the crouch is applied to THIS
		// frame's final component-space transforms (the read buffer consumed by the renderer later this frame).
		if (IsRunningParallelEvaluation())
		{
			HandleExistingParallelEvaluationTask(true, true);
		}
		ApplyCrouchPose();
	}
}

// ============================================================================ UExoFpArmComponent (first-person arm)

UExoFpArmComponent::UExoFpArmComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	bEnableUpdateRateOptimizations = false;
}

void UExoFpArmComponent::SetupArmMask()
{
	bArmMaskReady = false;
	bVisibleBone.Reset();
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	if (!Mesh)
	{
		return;
	}
	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	const int32 Num = Ref.GetNum();
	const int32 RootArm = Ref.FindBoneIndex(FName(TEXT("upperarm_r")));
	if (RootArm == INDEX_NONE || Num <= 0)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s: upperarm_r bone not found - FP arm mask disabled."), *GetName());
		return;
	}
	bVisibleBone.Init(false, Num);
	int32 VisibleCount = 0;
	for (int32 i = 0; i < Num; ++i)
	{
		int32 P = i;
		while (P != INDEX_NONE)
		{
			if (P == RootArm)
			{
				bVisibleBone[i] = true;
				++VisibleCount;
				break;
			}
			P = Ref.GetParentIndex(P);
		}
	}
	bArmMaskReady = true;
	UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s FP arm mask: %d of %d bones visible (upperarm_r chain from bone %d)."), *GetName(), VisibleCount, Num, RootArm);
	ApplyArmMask();
}

void UExoFpArmComponent::ApplyArmMask()
{
	if (!bArmMaskReady)
	{
		return;
	}
	const TArray<FTransform>& ReadT = GetComponentSpaceTransforms();
	if (ReadT.Num() != bVisibleBone.Num())
	{
		return;
	}
	TArray<FTransform>& T = const_cast<TArray<FTransform>&>(ReadT);
	bool bChanged = false;
	for (int32 i = 0; i < T.Num(); ++i)
	{
		if (!bVisibleBone[i] && !T[i].GetScale3D().IsNearlyZero(0.00005))
		{
			// Collapse every non-arm bone: its skinned vertices degenerate to the bone origin (nothing is drawn).
			T[i].SetScale3D(FVector(0.0001, 0.0001, 0.0001));
			bChanged = true;
		}
	}
	if (bChanged)
	{
		MarkRenderDynamicDataDirty();
	}
}

void UExoFpArmComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	ApplyArmMask();
}

// ============================================================================ constants / tables

namespace
{
	// ------------------------------------------------------------------ old camera-space rest poses (fallback only, when the FP arm asset is unavailable)
	const FVector GBlockFallbackLoc(49.0, 14.0, -23.0);
	const FRotator GBlockFallbackRot(-6.0f, 166.0f, -14.0f);
	const FVector GItemFallbackLoc(46.0, 19.0, -20.0);
	const FRotator GItemFallbackRot(16.0f, -32.0f, 10.0f);
	const FVector GHandFallbackLoc(43.0, 25.0, -31.0);
	const FRotator GHandFallbackRot(12.0f, 172.0f, 6.0f);
	constexpr float GBlockHeldSizeCm = 16.0f;
	constexpr float GItemHeldSizeCm = 11.5f;
	constexpr float GHandFallbackScale = 0.95f;

	// ------------------------------------------------------------------ item → mesh table
	struct FItemMeshRow
	{
		const TCHAR* Id;
		const TCHAR* Mesh;
		float SizeCm; // 0 = default GItemHeldSizeCm
		float Swing;  // swing envelope strength
	};

	const TCHAR* const GItemDir = TEXT("/Game/Characters/Items/");
	const TCHAR* const GConMeshDir = TEXT("/Game/Construction/Meshes/");

	const FItemMeshRow GItemRows[] = {
		{ TEXT("berries"), TEXT("SM_Item_Berries"), 11.0f, 0.30f },
		{ TEXT("mushroom"), TEXT("SM_Item_Mushroom"), 11.0f, 0.30f },
		{ TEXT("wood_log"), TEXT("SM_Item_WoodLog"), 17.0f, 0.25f },
		{ TEXT("plank"), TEXT("SM_Item_Plank"), 18.0f, 0.25f },
		{ TEXT("stick"), TEXT("SM_Item_Stick"), 19.0f, 0.30f },
		{ TEXT("frame"), TEXT("SM_Item_Frame"), 14.0f, 0.30f },
		{ TEXT("stone"), TEXT("SM_Item_Stone"), 11.0f, 0.30f },
		{ TEXT("plant_fiber"), TEXT("SM_Item_Fiber"), 14.0f, 0.30f },
		{ TEXT("nail"), TEXT("SM_Item_Nail"), 9.0f, 0.30f },
		{ TEXT("wire"), TEXT("SM_Item_Wire"), 11.0f, 0.30f },
		{ TEXT("circuit"), TEXT("SM_Item_Circuit"), 10.5f, 0.30f },
		{ TEXT("motor"), TEXT("SM_Item_Motor"), 13.0f, 0.25f },
		{ TEXT("gear"), TEXT("SM_Item_Gear"), 11.0f, 0.30f },
		{ TEXT("steel_plate"), TEXT("SM_Item_Plate"), 15.0f, 0.30f },
		{ TEXT("water_skin"), TEXT("SM_Item_WaterSkin"), 14.0f, 0.30f },
		{ TEXT("soil"), TEXT("SM_Item_Pile"), 11.0f, 0.30f },
		{ TEXT("sand"), TEXT("SM_Item_Pile"), 11.0f, 0.30f },
		{ TEXT("iron_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("copper_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("gold_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("silver_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("uranium_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("cobalt_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("philonite_ingot"), TEXT("SM_Item_Ingot"), 12.0f, 0.30f },
		{ TEXT("iron_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
		{ TEXT("copper_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
		{ TEXT("gold_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
		{ TEXT("silver_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
		{ TEXT("uranium_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
		{ TEXT("cobalt_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
		{ TEXT("philonite_ore"), TEXT("SM_Item_Ore"), 10.5f, 0.30f },
	};

	struct FToolRow
	{
		const TCHAR* Id;
		const TCHAR* MeshPath;
		float Scale;
		float Swing;
		bool bDrill;
	};

	const FToolRow GToolRows[] = {
		{ TEXT("tool_axe"), TEXT("/Game/Meshes/Vegetation/SM_Axe.SM_Axe"), 0.75f, 1.0f, false },
		{ TEXT("tool_mallet"), TEXT("/Game/Construction/Meshes/SM_Tool_Mallet.SM_Tool_Mallet"), 0.82f, 1.0f, false },
		{ TEXT("tool_pickaxe"), TEXT("/Game/Construction/Meshes/SM_Tool_Pickaxe.SM_Tool_Pickaxe"), 0.70f, 0.85f, false },
		{ TEXT("tool_borer"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_1.SM_Tool_Drill_1"), 0.62f, 0.85f, true },
		{ TEXT("tool_widebore"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_2.SM_Tool_Drill_2"), 0.56f, 0.85f, true },
		{ TEXT("tool_tunnel"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_3.SM_Tool_Drill_3"), 0.52f, 0.85f, true },
		{ TEXT("tool_directional"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_4.SM_Tool_Drill_4"), 0.46f, 0.85f, true },
	};

	bool IsTintableItem(FName ItemId)
	{
		const FString S = ItemId.ToString();
		return S.EndsWith(TEXT("_ingot")) || S.EndsWith(TEXT("_ore")) || ItemId == FName(TEXT("soil")) || ItemId == FName(TEXT("sand"));
	}

	// ------------------------------------------------------------------ Survival Character assets (user-supplied, /Game/Survival_Character)
	const TCHAR* const GBodyMeshPath = TEXT("/Game/Survival_Character/Meshes/SK_Survival_Character.SK_Survival_Character");
	const TCHAR* const GAnimDir = TEXT("/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/");
	const TCHAR* const GCharTintableMatPath = TEXT("/Game/Characters/Materials/MI_Char_Tintable.MI_Char_Tintable");
	const TCHAR* const GCubeMeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* const GBasicShapeMatPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	const TCHAR* const GHandFallbackMeshPath = TEXT("/Game/Characters/Items/SM_Item_Hand.SM_Item_Hand");

	enum ERemoteClip : int32
	{
		Clip_Idle = 0,   // MM_Idle
		Clip_Walk,       // MM_Walk_InPlace
		Clip_Run,        // MM_Run_Fwd
		Clip_Jump,       // MM_Jump (one-shot)
		Clip_Fall,       // MM_Fall_Loop
		Clip_Land,       // MM_Land (one-shot)
		Clip_Count
	};

	const TCHAR* const GClipAssets[Clip_Count] = {
		TEXT("MM_Idle"), TEXT("MM_Walk_InPlace"), TEXT("MM_Run_Fwd"), TEXT("MM_Jump"), TEXT("MM_Fall_Loop"), TEXT("MM_Land"),
	};
	const TCHAR* const GClipLabels[Clip_Count] = {
		TEXT("MM_Idle"), TEXT("MM_Walk_InPlace"), TEXT("MM_Run_Fwd"), TEXT("MM_Jump"), TEXT("MM_Fall_Loop"), TEXT("MM_Land"),
	};

	FString SurvivalAnimPath(const TCHAR* AssetName)
	{
		return FString::Printf(TEXT("%s%s.%s"), GAnimDir, AssetName, AssetName);
	}

	bool IsGaitClip(int32 Clip)
	{
		return Clip == Clip_Walk || Clip == Clip_Run;
	}

	/** FP arm base pose (camera space): the forearm points forward / slightly left / slightly up from the lower right. */
	const FVector GFpArmHandTarget(50.0, 20.0, -18.0);           // desired camera-space position of the hand bone
	const FVector GFpArmForward(0.87, -0.31, 0.16);               // desired forearm direction (elbow → hand)
	const FVector GFpArmUp(0.12, 0.36, 0.92);                     // desired "back of the forearm" up axis
}

// ============================================================================ lifecycle

void UExoCharacterVisuals::Initialize(AExoPlayerCharacter* InOwner)
{
	Owner = InOwner;
	InitRemoteBody();
	if (Owner && Owner->ToolMesh)
	{
		// First-person viewmodel: owner-only, no shadow, no collision.
		Owner->ToolMesh->SetOnlyOwnerSee(true);
		Owner->ToolMesh->SetOwnerNoSee(false);
		Owner->ToolMesh->SetCastShadow(false);
		Owner->ToolMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Owner->ToolMesh->SetGenerateOverlapEvents(false);
		Owner->ToolMesh->SetReceivesDecals(false);
	}
	RefreshHeldVisual();
	ExoQA::StartFromCommandLine();
}

void UExoCharacterVisuals::InitRemoteBody()
{
	bRemoteBodyInitialized = true;
	AExoPlayerCharacter* C = Owner;
	if (!C)
	{
		return;
	}
	UExoRemoteBodyComponent* Body = Cast<UExoRemoteBodyComponent>(C->GetRemoteBodySkeletal());

	// Survival Character (user-supplied Fab asset): real human mesh + clothing + backpack, materials already authored.
	BodyMesh = LoadObject<USkeletalMesh>(nullptr, GBodyMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	BodyAnims.Reset();
	for (int32 i = 0; i < Clip_Count; ++i)
	{
		BodyAnims.Add(LoadObject<UAnimSequence>(nullptr, *SurvivalAnimPath(GClipAssets[i]), nullptr, LOAD_NoWarn | LOAD_Quiet));
	}

	if (Body && BodyMesh)
	{
		Body->SetSkeletalMesh(BodyMesh);
		Body->SetAnimationMode(EAnimationMode::AnimationSingleNode);
		Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Body->SetGenerateOverlapEvents(false);
		Body->SetCanEverAffectNavigation(false);
		Body->SetCastShadow(true);
		Body->SetReceivesDecals(false);
		Body->SetOwnerNoSee(false);
		Body->SetOnlyOwnerSee(false);
		Body->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		Body->bEnableUpdateRateOptimizations = false;
		// Survival Character is authored in cm (bounds z 0..187 cm) and faces +Y like the template mannequin:
		// yaw -90 turns it to the pawn forward (+X); scale 1; feet at the capsule bottom (relative Z = -half height).
		Body->SetRelativeRotation(FRotator(0.0f, -90.0f, 0.0f));
		Body->SetRelativeScale3D(FVector(1.0, 1.0, 1.0));
		Body->CacheCrouchBones();

		int32 LoadedAnims = 0;
		for (const TObjectPtr<UAnimSequence>& A : BodyAnims)
		{
			if (A)
			{
				++LoadedAnims;
			}
		}
		UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s remote body ready: Survival Character %s anims=%d/%d."),
			*C->GetName(), *BodyMesh->GetName(), LoadedAnims, Clip_Count);
	}
	else
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s remote body asset missing (%s); keeping the cylinder proxy."), *C->GetName(), GBodyMeshPath);
	}

	// The Survival Character's materials are already assigned on the mesh (11 slots: body, eyes, hair, gloves, jacket,
	// jeans, shoes, backpack); nothing to override here.
	CacheRefPose(BodyMesh);
	InitFpArm();

	// Legacy cylinder proxy: only a fallback when the skeletal mesh could not be loaded.
	if (C->RemoteBodyMesh)
	{
		C->RemoteBodyMesh->SetVisibility(BodyMesh == nullptr);
	}
}

void UExoCharacterVisuals::CacheRefPose(USkeletalMesh* Mesh)
{
	RefPoseCS.Reset();
	BoneIndexByName.Reset();
	bRefPoseCached = false;
	if (!Mesh)
	{
		return;
	}
	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	const int32 Num = Ref.GetNum();
	if (Num <= 0)
	{
		return;
	}
	const TArray<FTransform>& Local = Ref.GetRefBonePose();
	RefPoseCS.SetNum(Num);
	for (int32 i = 0; i < Num; ++i)
	{
		const int32 P = Ref.GetParentIndex(i);
		RefPoseCS[i] = (P == INDEX_NONE) ? Local[i] : Local[i] * RefPoseCS[P];
		BoneIndexByName.Add(Ref.GetBoneName(i), i);
	}
	bRefPoseCached = true;
}

FTransform UExoCharacterVisuals::GetRefCS(int32 BoneIdx) const
{
	return RefPoseCS.IsValidIndex(BoneIdx) ? RefPoseCS[BoneIdx] : FTransform::Identity;
}

int32 UExoCharacterVisuals::FindBone(const TCHAR* Name) const
{
	const int32* Found = BoneIndexByName.Find(FName(Name));
	return Found ? *Found : INDEX_NONE;
}

void UExoCharacterVisuals::InitFpArm()
{
	bFpArmReady = false;
	AExoPlayerCharacter* C = Owner;
	UExoFpArmComponent* Arm = C ? Cast<UExoFpArmComponent>(C->GetFpArmSkeletal()) : nullptr;
	if (!C || !Arm || !BodyMesh)
	{
		if (C && C->GetFpArmSkeletal())
		{
			C->GetFpArmSkeletal()->SetVisibility(false);
		}
		return;
	}

	const int32 UpperR = FindBone(TEXT("upperarm_r"));
	const int32 LowerR = FindBone(TEXT("lowerarm_r"));
	const int32 HandR = FindBone(TEXT("hand_r"));
	const int32 MidR = FindBone(TEXT("middle_01_r"));
	const int32 FootL = FindBone(TEXT("foot_l"));
	const int32 BallL = FindBone(TEXT("ball_l"));
	if (!bRefPoseCached || UpperR == INDEX_NONE || LowerR == INDEX_NONE || HandR == INDEX_NONE || MidR == INDEX_NONE)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s FP arm: right-arm bones missing in the Survival Character skeleton; using the SM_Item_Hand fallback."), *C->GetName());
		Arm->SetVisibility(false);
		return;
	}

	// Reference-pose geometry (component space, cm).
	FpHandCS = RefPoseCS[HandR];
	const FVector HandP = FpHandCS.GetTranslation();
	const FVector ElbowP = RefPoseCS[LowerR].GetTranslation();
	const FVector FingerP = RefPoseCS[MidR].GetTranslation();
	RefForearmDir = (HandP - ElbowP).GetSafeNormal();
	if (RefForearmDir.IsNearlyZero())
	{
		RefForearmDir = FVector(1.0, 0.0, 0.0);
	}
	RefFingerDir = (FingerP - HandP).GetSafeNormal();
	if (RefFingerDir.IsNearlyZero())
	{
		RefFingerDir = RefForearmDir;
	}
	RefFacing = FVector(0.0, 1.0, 0.0);
	if (FootL != INDEX_NONE && BallL != INDEX_NONE)
	{
		FVector F = RefPoseCS[BallL].GetTranslation() - RefPoseCS[FootL].GetTranslation();
		F.Z = 0.0;
		if (F.Normalize())
		{
			RefFacing = F;
		}
	}
	// Arm frame in component space (T-pose): X = along the forearm toward the hand, Z = up (orthogonalised), Y = Z × X.
	FVector XAxis = RefForearmDir;
	FVector ZAxis = FVector::UpVector - XAxis * FVector::DotProduct(FVector::UpVector, XAxis);
	if (!ZAxis.Normalize())
	{
		ZAxis = FVector(1.0, 0.0, 0.0) - XAxis * XAxis.X;
		ZAxis.Normalize();
	}
	const FQuat QArmFrame = FRotationMatrix::MakeFromXZ(XAxis, ZAxis).ToQuat();
	// Palm anchor: centre of the palm / grip point (hand bone + ~5.5 cm toward the fingers).
	FpPalmAnchorCS = HandP + XAxis * 5.5f;
	// Everything the hand carries is expressed in the hand-bone frame: local = HandCS^-1 * ArmFrame.
	FpArmFrameInHand = FTransform(FpHandCS.GetRotation().Inverse() * QArmFrame);
	FpPalmAnchorHand = FpHandCS.InverseTransformPosition(FpPalmAnchorCS);

	// Find the camera-space arm transform: map the T-pose arm frame onto the desired first-person forearm direction.
	const FVector DesiredX = GFpArmForward.GetSafeNormal();
	FVector DesiredZ = GFpArmUp - DesiredX * FVector::DotProduct(GFpArmUp, DesiredX);
	DesiredZ.Normalize();
	const FQuat QDesired = FRotationMatrix::MakeFromXZ(DesiredX, DesiredZ).ToQuat();
	const FQuat QArmRel = QDesired * QArmFrame.Inverse();
	ArmRestRotation = QArmRel.Rotator();
	ArmRestLocation = GFpArmHandTarget - QArmRel.RotateVector(HandP);
	FpArmCurrentLoc = ArmRestLocation;
	FpArmCurrentRot = ArmRestRotation;

	Arm->SetSkeletalMesh(BodyMesh);
	Arm->SetRelativeLocationAndRotation(ArmRestLocation, ArmRestRotation);
	Arm->SetRelativeScale3D(FVector(1.0, 1.0, 1.0));
	Arm->SetOnlyOwnerSee(true);
	Arm->SetOwnerNoSee(false);
	Arm->SetCastShadow(false);
	Arm->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Arm->SetGenerateOverlapEvents(false);
	Arm->SetCanEverAffectNavigation(false);
	Arm->SetReceivesDecals(false);
	Arm->SetForceRefPose(true);
	Arm->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	Arm->bEnableUpdateRateOptimizations = false;
	Arm->SetupArmMask();
	Arm->SetVisibility(true);
	bFpArmReady = Arm->IsArmMaskReady();

	UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s FP arm ready=%d: facing=(%.2f,%.2f) handCS=(%.1f,%.1f,%.1f) forearmDir=(%.2f,%.2f,%.2f) fingerDir=(%.2f,%.2f,%.2f) armRelLoc=(%.1f,%.1f,%.1f) armRelRot=(P%.1f,Y%.1f,R%.1f)"),
		*C->GetName(), bFpArmReady ? 1 : 0, RefFacing.X, RefFacing.Y, HandP.X, HandP.Y, HandP.Z, RefForearmDir.X, RefForearmDir.Y, RefForearmDir.Z,
		RefFingerDir.X, RefFingerDir.Y, RefFingerDir.Z, ArmRestLocation.X, ArmRestLocation.Y, ArmRestLocation.Z, ArmRestRotation.Pitch, ArmRestRotation.Yaw, ArmRestRotation.Roll);
}

FString UExoCharacterVisuals::BuildQaDiagString() const
{
	const AExoPlayerCharacter* C = Owner;
	FString Out;
	if (const USkeletalMeshComponent* Body = C ? C->GetRemoteBodySkeletal() : nullptr)
	{
		const FVector Loc = Body->GetComponentLocation();
		const FBoxSphereBounds B = Body->Bounds;
		Out += FString::Printf(TEXT("bodyLoc=(%.0f,%.0f,%.0f) bodyExt=(%.1f,%.1f,%.1f) bodyScale=%.2f bodyVis=%d mats=%d crouch=%.2f "),
			Loc.X, Loc.Y, Loc.Z, B.BoxExtent.X, B.BoxExtent.Y, B.BoxExtent.Z, Body->GetComponentScale().X, Body->IsVisible() ? 1 : 0, Body->GetNumMaterials(), CrouchAlpha);
	}
	if (const USkeletalMeshComponent* Arm = C ? C->GetFpArmSkeletal() : nullptr)
	{
		const FVector Loc = Arm->GetComponentLocation();
		Out += FString::Printf(TEXT("armVis=%d armLoc=(%.1f,%.1f,%.1f) "), Arm->IsVisible() ? 1 : 0, Loc.X, Loc.Y, Loc.Z);
	}
	if (const UStaticMeshComponent* Tool = C ? C->ToolMesh.Get() : nullptr)
	{
		const FVector Loc = Tool->GetComponentLocation();
		FString CamRel = TEXT("none");
		if (C && C->Camera)
		{
			const FVector R = C->Camera->GetComponentTransform().InverseTransformPosition(Tool->Bounds.Origin);
			CamRel = FString::Printf(TEXT("(%.1f,%.1f,%.1f)"), R.X, R.Y, R.Z);
		}
		Out += FString::Printf(TEXT("toolVis=%d toolScale=%.3f toolLoc=(%.0f,%.0f,%.0f) itemCam=%s "), Tool->IsVisible() ? 1 : 0, Tool->GetComponentScale().X, Loc.X, Loc.Y, Loc.Z, *CamRel);
	}
	if (C && C->Camera && C->GetFpArmSkeletal() && bFpArmReady)
	{
		const FTransform CamInv = C->Camera->GetComponentTransform().Inverse();
		const FVector PalmCam = CamInv.TransformPosition(C->GetFpArmSkeletal()->GetComponentTransform().TransformPosition(FpPalmAnchorCS));
		const FVector HandCam = CamInv.TransformPosition(C->GetFpArmSkeletal()->GetComponentTransform().TransformPosition(FpHandCS.GetTranslation()));
		Out += FString::Printf(TEXT("handCam=(%.1f,%.1f,%.1f) palmCam=(%.1f,%.1f,%.1f) "), HandCam.X, HandCam.Y, HandCam.Z, PalmCam.X, PalmCam.Y, PalmCam.Z);
	}
	return Out;
}

// ============================================================================ remote body (third person)

void UExoCharacterVisuals::UpdateRemoteBody(float DeltaSeconds)
{
	AExoPlayerCharacter* C = Owner;
	if (!C)
	{
		return;
	}
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	USkeletalMeshComponent* Body = C->GetRemoteBodySkeletal();
	const bool bLocal = C->IsLocallyControlled();
	const bool bShowForOwner = CVarExoCharShowRemoteBody.GetValueOnGameThread() != 0;
	const bool bHasBody = Body && BodyMesh != nullptr;
	const bool bVisible = bHasBody && (!bLocal || bShowForOwner);
	bRemoteBodyVisible = bVisible;

	// Procedural crouch weight (no crouch clip in the Survival Character pack): smooth toward bIsCrouched.
	CrouchAlpha = FMath::FInterpTo(CrouchAlpha, C->bIsCrouched ? 1.0f : 0.0f, Dt, 9.0f);
	if (UExoRemoteBodyComponent* RBody = Cast<UExoRemoteBodyComponent>(Body))
	{
		RBody->SetCrouchAlpha(bVisible ? CrouchAlpha : 0.0f);
	}

	if (Body)
	{
		const bool bWasVisible = Body->IsVisible();
		if (bWasVisible != bVisible)
		{
			Body->SetVisibility(bVisible, true);
		}
		if (bVisible)
		{
			// Feet at the capsule bottom: the capsule centre moves while crouching (SmoothedHalfHeight), so the body
			// follows automatically; the crouch pose keeps the feet on the ground.
			const UCapsuleComponent* Capsule = C->GetCapsuleComponent();
			const float HalfHeight = Capsule ? Capsule->GetScaledCapsuleHalfHeight() : 90.0f;
			const FVector DesiredLoc(0.0f, 0.0f, -HalfHeight);
			if (!Body->GetRelativeLocation().Equals(DesiredLoc, 0.05f))
			{
				Body->SetRelativeLocation(DesiredLoc);
			}
			UpdateRemoteBodyAnimation(Body, Dt);
		}
	}
	if (C->RemoteBodyMesh)
	{
		const bool bFallback = !bHasBody;
		if (C->RemoteBodyMesh->IsVisible() != bFallback)
		{
			C->RemoteBodyMesh->SetVisibility(bFallback);
		}
	}

	if (bLocal)
	{
		UpdateQaCamera();
	}
}

void UExoCharacterVisuals::UpdateRemoteBodyAnimation(USkeletalMeshComponent* Body, float DeltaSeconds)
{
	AExoPlayerCharacter* C = Owner;
	if (!C || !Body || BodyAnims.Num() < Clip_Count)
	{
		return;
	}
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	if (Dt <= 0.0f)
	{
		return;
	}

	const UCharacterMovementComponent* Move = C->GetCharacterMovement();
	const FVector Vel = C->GetVelocity();
	const float Speed2D = static_cast<float>(Vel.Size2D());
	const bool bSwim = C->IsSwimming();
	const bool bFalling = Move && Move->IsFalling() && !bSwim;
	const bool bAirborne = bFalling || bSwim;
	const bool bCrouched = C->bIsCrouched;

	// Landing recovery: a short MM_Land one-shot when touching down after a real fall/jump.
	if (bAirborne)
	{
		bWasAirborne = true;
	}
	else if (bWasAirborne)
	{
		bWasAirborne = false;
		if (Vel.Z > -600.0f)
		{
			LandTimer = 0.40f;
		}
	}
	LandTimer = FMath::Max(0.0f, LandTimer - Dt);

	int32 Clip = Clip_Idle;
	float Rate = 1.0f;
	bool bLoop = true;
	if (bSwim)
	{
		Clip = Clip_Fall; // no swim clip: floating pose
		Rate = 0.7f;
	}
	else if (bFalling)
	{
		if (Vel.Z > 40.0f)
		{
			Clip = Clip_Jump; // one-shot take-off; holds the last frame while still rising
			Rate = 1.0f;
			bLoop = false;
		}
		else
		{
			Clip = Clip_Fall;
			Rate = 1.0f;
		}
	}
	else if (bCrouched)
	{
		// No crouch clip in the asset: normal idle / walk clip + the procedural crouch in UExoRemoteBodyComponent.
		if (Speed2D > 25.0f)
		{
			Clip = Clip_Walk;
			Rate = FMath::Clamp(Speed2D / 110.0f, 0.6f, 1.6f);
		}
		else
		{
			Clip = Clip_Idle;
			Rate = 0.85f;
		}
	}
	else if (LandTimer > 0.0f)
	{
		Clip = Clip_Land;
		Rate = 1.5f;
		bLoop = false;
	}
	else if (Speed2D > 680.0f)
	{
		Clip = Clip_Run;
		Rate = FMath::Clamp(Speed2D / 470.0f * 1.12f, 0.9f, 2.0f);
	}
	else if (Speed2D > 350.0f)
	{
		Clip = Clip_Run;
		Rate = FMath::Clamp(Speed2D / 470.0f, 0.8f, 1.55f);
	}
	else if (Speed2D > 25.0f)
	{
		Clip = Clip_Walk;
		Rate = FMath::Clamp(Speed2D / 150.0f, 0.65f, 1.75f);
	}
	else
	{
		Clip = Clip_Idle;
	}

	// Advance the normalised stride phase while a looping gait clip is active (carried over between walk and run).
	if (CurrentClip >= 0 && IsGaitClip(CurrentClip) && CurrentClipLength > 0.05f)
	{
		GaitPhase01 = FMath::Fmod(GaitPhase01 + Dt * CurrentRate / CurrentClipLength, 1.0f);
		if (GaitPhase01 < 0.0f)
		{
			GaitPhase01 += 1.0f;
		}
	}

	if (Clip != CurrentClip)
	{
		UAnimSequence* NewAnim = BodyAnims[Clip];
		if (NewAnim)
		{
			const float NewLen = FMath::Max(0.05f, static_cast<float>(NewAnim->GetPlayLength()));
			const bool bCarryPhase = IsGaitClip(Clip) && CurrentClip >= 0 && IsGaitClip(CurrentClip);
			if (IsGaitClip(Clip) && !bCarryPhase)
			{
				GaitPhase01 = 0.0f;
			}
			// Single-node playback: switch the asset, set rate + loop, start playing, then align the stride phase.
			Body->SetAnimation(NewAnim);
			Body->SetPlayRate(Rate);
			Body->Play(bLoop);
			if (bCarryPhase)
			{
				Body->SetPosition(GaitPhase01 * NewLen, false);
			}
			CurrentClip = Clip;
			CurrentClipLength = NewLen;
			UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s remote body clip -> %s (speed=%.0f crouch=%d air=%d vz=%.0f rate=%.2f loop=%d)"),
				*C->GetName(), GClipLabels[Clip], Speed2D, bCrouched ? 1 : 0, bAirborne ? 1 : 0, static_cast<float>(Vel.Z), Rate, bLoop ? 1 : 0);
		}
	}
	if (Body->GetAnimationMode() == EAnimationMode::AnimationSingleNode)
	{
		if (!FMath::IsNearlyEqual(CurrentRate, Rate, 0.01f))
		{
			Body->SetPlayRate(Rate);
			CurrentRate = Rate;
		}
		if (bCurrentLoop != bLoop && CurrentClip == Clip)
		{
			if (UAnimSingleNodeInstance* Single = Body->GetSingleNodeInstance())
			{
				Single->SetLooping(bLoop);
			}
			bCurrentLoop = bLoop;
		}
		// The imported clips have loop=false: wrap the play position ourselves for looping clips.
		if (bLoop && CurrentClip == Clip)
		{
			const float Pos = Body->GetPosition();
			if (CurrentClipLength > 0.05f && Pos >= CurrentClipLength)
			{
				Body->SetPosition(FMath::Fmod(Pos, CurrentClipLength), false);
			}
		}
	}
}

void UExoCharacterVisuals::UpdateQaCamera()
{
	AExoPlayerCharacter* C = Owner;
	if (!C || !C->Camera)
	{
		return;
	}
	const bool bDebugTP = CVarExoCharDebugThirdPerson.GetValueOnGameThread() != 0;
	UCameraComponent* Cam = C->Camera;
	if (bDebugTP)
	{
		// QA only: camera in front of the pawn (capsule space +X = forward) looking back at the body.
		if (Cam->bUsePawnControlRotation || !bDebugThirdPersonActive)
		{
			Cam->bUsePawnControlRotation = false;
		}
		const FVector CamLoc(250.0f, 80.0f, 28.0f);
		const FVector LookAt(0.0f, 0.0f, 14.0f);
		const FRotator CamRot = FRotationMatrix::MakeFromX(LookAt - CamLoc).Rotator();
		Cam->SetRelativeLocationAndRotation(CamLoc, CamRot);
		bDebugThirdPersonActive = true;
	}
	else if (bDebugThirdPersonActive)
	{
		Cam->bUsePawnControlRotation = true;
		Cam->SetRelativeLocation(FVector(0.0f, 0.0f, C->CurrentCameraZ));
		bDebugThirdPersonActive = false;
	}
	if (C->ToolMesh)
	{
		// Hide the first-person item and arm in the QA third-person view (restored next frame by UpdateHeldVisual).
		C->ToolMesh->SetVisibility(!bDebugTP && bHeldShowRequested, true);
	}
	if (USkeletalMeshComponent* Arm = C->GetFpArmSkeletal())
	{
		const bool bShowArm = bFpArmReady && !bDebugTP && CVarExoCharNoFpArm.GetValueOnGameThread() == 0;
		if (Arm->IsVisible() != bShowArm)
		{
			Arm->SetVisibility(bShowArm, true);
		}
	}
}

// ============================================================================ held viewmodel (first person)

UStaticMesh* UExoCharacterVisuals::LoadMeshCached(const FString& Path)
{
	if (Path.IsEmpty() || Path == TEXT("None"))
	{
		return nullptr;
	}
	if (TObjectPtr<UStaticMesh>* Found = MeshCache.Find(Path))
	{
		return Found->Get();
	}
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
	MeshCache.Add(Path, Mesh);
	if (!Mesh)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] held viewmodel mesh missing: %s"), *Path);
	}
	return Mesh;
}

UMaterialInstanceDynamic* UExoCharacterVisuals::GetTintMID(const FString& Key, const FLinearColor& Color, bool bMatte)
{
	if (TObjectPtr<UMaterialInstanceDynamic>* Found = TintMIDs.Find(Key))
	{
		return Found->Get();
	}
	UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GCharTintableMatPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Base)
	{
		Base = LoadObject<UMaterialInterface>(nullptr, GBasicShapeMatPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
	UMaterialInstanceDynamic* MID = Base ? UMaterialInstanceDynamic::Create(Base, this) : nullptr;
	if (MID)
	{
		// Item tints are authored as display colours; lift them slightly so metals/ores read in daylight.
		MID->SetVectorParameterValue(FName(TEXT("Tint")), FLinearColor(FMath::Min(Color.R * 1.15f, 1.0f), FMath::Min(Color.G * 1.15f, 1.0f), FMath::Min(Color.B * 1.15f, 1.0f), 1.0f));
		MID->SetVectorParameterValue(FName(TEXT("Color")), Color);
		// Ingots are polished metal; ores / soil / sand read as matte rock and earth.
		MID->SetScalarParameterValue(FName(TEXT("Metallic")), bMatte ? 0.08f : 0.75f);
		MID->SetScalarParameterValue(FName(TEXT("Roughness")), bMatte ? 0.82f : 0.36f);
	}
	TintMIDs.Add(Key, MID);
	return MID;
}

void UExoCharacterVisuals::BuildItemDesc(FName ItemId, FHeldDesc& Out) const
{
	Out = FHeldDesc();
	Out.ItemId = ItemId;
	Out.Source = TEXT("hotbar_item");
	Out.Style = EExoHeldStyle::SmallItem;
	Out.SwingScale = 0.30f;
	const FString Id = ItemId.ToString();
	const FExoItemDef* Def = ExoItems::Find(ItemId);
	Out.FallbackTint = Def ? Def->Tint : FLinearColor(0.6f, 0.6f, 0.6f);

	// 1) tools (grip-pivot meshes)
	for (const FToolRow& Row : GToolRows)
	{
		if (Id == Row.Id)
		{
			Out.Key = FString::Printf(TEXT("tool:%s"), Row.Id);
			Out.MeshPath = Row.MeshPath;
			Out.Style = EExoHeldStyle::ToolGrip;
			Out.TargetSizeCm = 0.0f;
			Out.FixedScale = Row.Scale;
			Out.SwingScale = Row.Swing;
			Out.bTool = true;
			Out.bDrill = Row.bDrill;
			Out.bAxeMaterials = (Id == TEXT("tool_axe"));
			return;
		}
	}

	// 2) pre-built block items → construction meshes
	if (Id == TEXT("wood_block_item") || Id == TEXT("stone_block_item"))
	{
		const TCHAR* Mesh = (Id == TEXT("wood_block_item")) ? TEXT("SM_Con_wood_block") : TEXT("SM_Con_stone_block");
		Out.Key = FString::Printf(TEXT("itemblock:%s"), Mesh);
		Out.MeshPath = FString::Printf(TEXT("%s%s.%s"), GConMeshDir, Mesh, Mesh);
		Out.Style = EExoHeldStyle::Block;
		Out.TargetSizeCm = GBlockHeldSizeCm;
		Out.SwingScale = 0.30f;
		return;
	}

	// 3) Stage 5.1 small item meshes (table)
	for (const FItemMeshRow& Row : GItemRows)
	{
		if (Id == Row.Id)
		{
			const FString MeshName(Row.Mesh);
			if (MeshName == TEXT("SM_Item_Pile") || MeshName == TEXT("SM_Item_Ore") || MeshName == TEXT("SM_Item_Ingot"))
			{
				Out.Key = FString::Printf(TEXT("item:%s:%s"), Row.Mesh, *Id);
				Out.bTintable = true;
			}
			else
			{
				Out.Key = FString::Printf(TEXT("item:%s"), Row.Mesh);
			}
			Out.MeshPath = FString::Printf(TEXT("%s%s.%s"), GItemDir, Row.Mesh, Row.Mesh);
			Out.Style = EExoHeldStyle::SmallItem;
			Out.TargetSizeCm = Row.SizeCm > 0.0f ? Row.SizeCm : GItemHeldSizeCm;
			if (Out.bTintable)
			{
				Out.Tint = Out.FallbackTint;
				// Ores, soil and sand are matte rock/earth; only ingots (and the generic cube fallback) are metallic.
				Out.bMatteTint = (MeshName == TEXT("SM_Item_Pile") || MeshName == TEXT("SM_Item_Ore"));
			}
			Out.SwingScale = Row.Swing;
			return;
		}
	}

	// 4) Stage 5.2 components / new items: use the item's world mesh (WorldMeshPath) when the registry provides one.
	if (Def && !Def->WorldMeshPath.IsEmpty())
	{
		FString WorldPath = Def->WorldMeshPath;
		if (!WorldPath.Contains(TEXT(".")))
		{
			FString Pkg = WorldPath;
			int32 Slash = INDEX_NONE;
			if (WorldPath.FindLastChar(TEXT('/'), Slash))
			{
				Pkg = WorldPath.Mid(Slash + 1);
			}
			WorldPath = FString::Printf(TEXT("%s.%s"), *Def->WorldMeshPath, *Pkg);
		}
		Out.Key = FString::Printf(TEXT("worldmesh:%s"), *WorldPath);
		Out.MeshPath = WorldPath;
		Out.Style = EExoHeldStyle::SmallItem;
		Out.TargetSizeCm = 12.0f;
		Out.SwingScale = 0.25f;
		return;
	}

	// 5) generic fallback: a small tinted cube carrying the item colour
	Out.Key = FString::Printf(TEXT("cube:%s"), *Id);
	Out.MeshPath = GCubeMeshPath;
	Out.Style = EExoHeldStyle::SmallItem;
	Out.TargetSizeCm = 8.0f;
	Out.bTintable = true;
	Out.Tint = Out.FallbackTint;
}

void UExoCharacterVisuals::BuildBlockDesc(FName BlockId, bool bGhost, float GhostYawDeg, const FString& Source, FHeldDesc& Out) const
{
	Out = FHeldDesc();
	ExoBlocks::EnsureInit();
	const FExoBlockDef* Def = ExoBlocks::Find(BlockId);
	Out.Source = Source;
	Out.ItemId = BlockId;
	Out.Style = EExoHeldStyle::Block;
	Out.SwingScale = 0.30f;
	Out.TargetSizeCm = GBlockHeldSizeCm;
	if (Def && !Def->MeshCompletePath.IsEmpty())
	{
		Out.MeshPath = Def->MeshCompletePath;
	}
	else
	{
		Out.MeshPath = FString::Printf(TEXT("%sSM_Con_wood_block.SM_Con_wood_block"), GConMeshDir);
	}
	Out.bGhostTint = bGhost;
	Out.GhostYawDeg = GhostYawDeg;
	Out.Key = FString::Printf(TEXT("block:%s:%s"), *BlockId.ToString(), bGhost ? TEXT("ghost") : TEXT("solid"));
}

UExoCharacterVisuals::FHeldGrip UExoCharacterVisuals::GetHeldGrip(EExoHeldStyle Style, bool bAxe, bool bDrill) const
{
	// Coordinates: arm frame (origin = palm anchor; +X = along the forearm toward the fingers, +Y = arm side, +Z = arm up).
	// Tool meshes: pivot at the grip, +Z along the barrel, +X = front / cutting edge side (+Y on SM_Axe).
	FHeldGrip G;
	switch (Style)
	{
	case EExoHeldStyle::ToolGrip:
		if (bAxe)
		{
			G.Pos = FVector(1.5, -1.2, 2.5);
			G.Rot = FRotator(-34.0, 0.0, -16.0);
		}
		else if (bDrill)
		{
			G.Pos = FVector(1.0, -0.6, 2.0);
			G.Rot = FRotator(-72.0, 0.0, 10.0);
		}
		else
		{
			// Mallet & pickaxe: barrel up-forward like the axe, slightly more upright.
			G.Pos = FVector(1.0, -0.8, 2.0);
			G.Rot = FRotator(-38.0, 0.0, 8.0);
		}
		break;
	case EExoHeldStyle::Block:
		// Held out in front of the hand toward the centre of the view, top face tilted toward the camera.
		G.Pos = FVector(11.0, -5.2, 6.4);
		G.Rot = FRotator(-24.0, 24.0, -10.0);
		break;
	case EExoHeldStyle::SmallItem:
	default:
		// Resting in the palm in front of the fist.
		G.Pos = FVector(5.0, -3.5, 6.0);
		G.Rot = FRotator(-20.0, 15.0, 8.0);
		break;
	}
	return G;
}

void UExoCharacterVisuals::ResolveHeld()
{
	FHeldDesc Desc;
	Desc.Source = TEXT("none");
	AExoPlayerCharacter* C = Owner;
	AExoPlayerController* PC = C ? C->GetExoController() : nullptr;
	UExoBuildComponent* Build = PC ? PC->GetBuildSystem() : nullptr;
	UExoInventoryComponent* Inv = PC ? PC->GetInventory() : nullptr;

	// Priority: build-mode block > hotbar pinned block > selected hotbar item > empty hand.
	bool bResolved = false;
	if (Build && Build->IsInBuildMode())
	{
		const FName BlockId = Build->GetSelectedBlockId();
		if (!BlockId.IsNone())
		{
			const float GhostYaw = Build->GetPreviewRotation().Rotator().Yaw;
			BuildBlockDesc(BlockId, true, GhostYaw, TEXT("build_block"), Desc);
			bResolved = true;
		}
	}
	if (!bResolved && Inv)
	{
		const FName Pinned = Inv->GetHotbarBlockId(Inv->GetSelectedHotbar());
		if (!Pinned.IsNone())
		{
			BuildBlockDesc(Pinned, false, 0.0f, TEXT("pinned_block"), Desc);
			bResolved = true;
		}
	}
	if (!bResolved && Inv)
	{
		const FExoItemStack Stack = Inv->GetSelectedHotbarStack();
		if (!Stack.IsEmpty())
		{
			BuildItemDesc(Stack.ItemId, Desc);
			bResolved = true;
		}
	}
	if (!bResolved)
	{
		// Empty hand: the Survival Character's arm itself (no item mesh); the old static SM_Item_Hand is only a
		// fallback when the arm asset failed to load.
		Desc = FHeldDesc();
		Desc.Source = TEXT("empty_hand");
		if (!bFpArmReady || CVarExoCharNoFpArm.GetValueOnGameThread() != 0)
		{
			Desc.Key = TEXT("hand_fallback");
			Desc.MeshPath = GHandFallbackMeshPath;
			Desc.Style = EExoHeldStyle::ToolGrip;
			Desc.FixedScale = GHandFallbackScale;
			Desc.SwingScale = 0.8f;
		}
	}

	HeldSource = Desc.Source;
	HeldItemId = Desc.ItemId;

	if (Desc.Key != AppliedKey)
	{
		RebuildHeld(Desc);
	}
	else if (Desc.bGhostTint)
	{
		AppliedGhostYaw = Desc.GhostYawDeg;
	}
	AppliedGhostTint = Desc.bGhostTint;
}

void UExoCharacterVisuals::RebuildHeld(const FHeldDesc& Desc)
{
	AExoPlayerCharacter* C = Owner;
	UStaticMeshComponent* Tool = C ? C->ToolMesh.Get() : nullptr;
	if (!Tool)
	{
		return;
	}

	AppliedKey = Desc.Key;
	AppliedStyle = Desc.Style;
	AppliedFixedScale = Desc.FixedScale;
	AppliedSwingScale = Desc.SwingScale;
	AppliedTargetSizeCm = Desc.TargetSizeCm;
	AppliedGhostTint = Desc.bGhostTint;
	AppliedGhostYaw = Desc.GhostYawDeg;
	AppliedMatteTint = Desc.bMatteTint;
	AppliedAxe = Desc.bAxeMaterials;
	AppliedDrill = Desc.bDrill;
	AppliedBoundsOffset = FVector::ZeroVector;
	AppliedBaseScale = FVector::OneVector;

	// Empty hand with the FP arm: no item mesh at all.
	if (Desc.Key.IsEmpty())
	{
		Tool->SetStaticMesh(nullptr);
		Tool->SetVisibility(false);
		HeldMeshPath.Reset();
		bHeldShowRequested = false;
		return;
	}

	UStaticMesh* Mesh = LoadMeshCached(Desc.MeshPath);
	if (!Mesh && Desc.MeshPath != GCubeMeshPath)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s held mesh '%s' for '%s' failed to load; using the tinted-cube fallback."),
			*C->GetName(), *Desc.MeshPath, *Desc.ItemId.ToString());
		Mesh = LoadMeshCached(GCubeMeshPath);
		AppliedStyle = EExoHeldStyle::SmallItem;
		AppliedTargetSizeCm = 8.0f;
	}
	HeldMeshPath = Mesh ? Desc.MeshPath : FString();
	bHeldShowRequested = Mesh != nullptr;

	Tool->SetStaticMesh(Mesh);
	Tool->EmptyOverrideMaterials();
	GhostMIDs.Reset();
	if (!Mesh)
	{
		Tool->SetVisibility(false);
		return;
	}

	// ---- material overrides
	if (Desc.bAxeMaterials)
	{
		if (!AxeHandleMID)
		{
			if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/Vegetation/MI_CutWood.MI_CutWood"), nullptr, LOAD_NoWarn | LOAD_Quiet))
			{
				AxeHandleMID = UMaterialInstanceDynamic::Create(Base, this);
				if (AxeHandleMID)
				{
					AxeHandleMID->SetVectorParameterValue(FName(TEXT("BaseColorTint")), FLinearColor(0.085, 0.060, 0.042, 1.0));
					AxeHandleMID->SetScalarParameterValue(FName(TEXT("RoughnessBias")), 0.40f);
					AxeHandleMID->SetScalarParameterValue(FName(TEXT("SwayAmplitudeCm")), 0.0f);
				}
			}
		}
		if (!AxeHeadMID)
		{
			if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/MI_iron.MI_iron"), nullptr, LOAD_NoWarn | LOAD_Quiet))
			{
				AxeHeadMID = UMaterialInstanceDynamic::Create(Base, this);
				if (AxeHeadMID)
				{
					AxeHeadMID->SetVectorParameterValue(FName(TEXT("BaseColorTint")), FLinearColor(0.085, 0.095, 0.115, 1.0));
					AxeHeadMID->SetScalarParameterValue(FName(TEXT("RoughnessBias")), 0.45f);
					AxeHeadMID->SetScalarParameterValue(FName(TEXT("MetallicScale")), 0.65f);
					AxeHeadMID->SetScalarParameterValue(FName(TEXT("BaseColorGain")), 0.85f);
				}
			}
		}
		// The authored axe materials clip to white ~45 cm from the camera: darkened walnut + gunmetal MIDs.
		const int32 HandleSlot = Tool->GetMaterialIndex(FName(TEXT("Handle")));
		const int32 HeadSlot = Tool->GetMaterialIndex(FName(TEXT("AxeHead")));
		if (AxeHandleMID)
		{
			Tool->SetMaterial(HandleSlot != INDEX_NONE ? HandleSlot : 0, AxeHandleMID);
		}
		if (AxeHeadMID)
		{
			Tool->SetMaterial(HeadSlot != INDEX_NONE ? HeadSlot : 1, AxeHeadMID);
		}
	}
	if (Desc.bTintable)
	{
		UMaterialInstanceDynamic* TintMID = GetTintMID(Desc.Key, Desc.Tint, Desc.bMatteTint);
		int32 TintSlot = Tool->GetMaterialIndex(FName(TEXT("CharTintable")));
		if (TintMID && TintSlot == INDEX_NONE && Tool->GetNumMaterials() > 0)
		{
			TintSlot = 0; // single-slot meshes (ingot / ore / pile) or the BasicShapeMaterial cube fallback
		}
		if (TintMID && TintSlot != INDEX_NONE)
		{
			Tool->SetMaterial(TintSlot, TintMID);
		}
	}
	if (Desc.bGhostTint)
	{
		ApplyGhostOverrides();
	}

	// ---- scale / pivot normalisation
	const FBoxSphereBounds Bounds = Mesh->GetBounds();
	const FVector SizeCm = Bounds.BoxExtent * 2.0;
	const float MaxDim = static_cast<float>(FMath::Max3(SizeCm.X, SizeCm.Y, SizeCm.Z));
	if (Desc.Style == EExoHeldStyle::ToolGrip)
	{
		// Grip pivot authored at the origin: explicit per-tool scale, no centring.
		const float Scale = Desc.FixedScale > 0.0f ? Desc.FixedScale : 1.0f;
		AppliedBaseScale = FVector(Scale, Scale, Scale);
	}
	else
	{
		// Block / item pivots are not at the visual centre: scale to the hand-held size and centre on the bounds.
		const float Target = AppliedTargetSizeCm > 0.0f ? AppliedTargetSizeCm : GItemHeldSizeCm;
		const float Scale = MaxDim > 0.01f ? Target / MaxDim : 1.0f;
		AppliedBaseScale = FVector(Scale, Scale, Scale);
		AppliedBoundsOffset = Bounds.Origin * Scale;
	}

	UE_LOG(LogExoWorld, Verbose, TEXT("[ExoChar] %s held viewmodel: %s [%s] mesh=%s size=(%.1f,%.1f,%.1f) scale=%.3f ghost=%d"),
		*C->GetName(), *Desc.ItemId.ToString(), *Desc.Source, *HeldMeshPath, SizeCm.X, SizeCm.Y, SizeCm.Z, AppliedBaseScale.X, Desc.bGhostTint ? 1 : 0);
}

void UExoCharacterVisuals::ApplyGhostOverrides()
{
	UStaticMeshComponent* Tool = Owner ? Owner->ToolMesh.Get() : nullptr;
	UStaticMesh* Mesh = Tool ? Tool->GetStaticMesh() : nullptr;
	if (!Tool || !Mesh)
	{
		return;
	}
	const int32 NumMats = Tool->GetNumMaterials();
	GhostMIDs.SetNum(NumMats);
	for (int32 Slot = 0; Slot < NumMats; ++Slot)
	{
		UMaterialInstanceDynamic* MID = nullptr;
		// UMaterialInstanceDynamic::Create on an MI parent walks up to the M_Con_* master, which exposes EmissiveColor.
		if (UMaterialInterface* Base = Mesh->GetMaterial(Slot))
		{
			MID = UMaterialInstanceDynamic::Create(Base, this);
			if (MID)
			{
				MID->SetVectorParameterValue(FName(TEXT("EmissiveColor")), FLinearColor(0.085f, 0.038f, 0.010f, 1.0f));
			}
		}
		GhostMIDs[Slot] = MID;
		if (MID)
		{
			Tool->SetMaterial(Slot, MID);
		}
	}
}

void UExoCharacterVisuals::RefreshHeldVisual()
{
	ResolveHeld();
}

void UExoCharacterVisuals::UpdateFpArmTransform(float DeltaSeconds, bool bViewmodelVisible)
{
	AExoPlayerCharacter* C = Owner;
	if (!C)
	{
		return;
	}
	USkeletalMeshComponent* Arm = C->GetFpArmSkeletal();
	UCameraComponent* Cam = C->Camera;
	if (!Arm || !Cam)
	{
		return;
	}
	const bool bShowArm = bFpArmReady && CVarExoCharNoFpArm.GetValueOnGameThread() == 0;
	if (Arm->IsVisible() != bShowArm)
	{
		Arm->SetVisibility(bShowArm, true);
	}
}

void UExoCharacterVisuals::UpdateHeldVisual(float DeltaSeconds)
{
	AExoPlayerCharacter* C = Owner;
	UStaticMeshComponent* Tool = C ? C->ToolMesh.Get() : nullptr;
	USkeletalMeshComponent* Arm = C ? C->GetFpArmSkeletal() : nullptr;
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	if (!C || !Tool)
	{
		return;
	}

	// Selection may change any frame (hotbar key, build mode enter/exit, block pinned, preview rotation).
	ResolveHeld();

	const bool bDebugTP = CVarExoCharDebugThirdPerson.GetValueOnGameThread() != 0;
	const bool bShowArmSkel = bFpArmReady && Arm != nullptr && CVarExoCharNoFpArm.GetValueOnGameThread() == 0 && !bDebugTP;
	if (Arm)
	{
		if (Arm->IsVisible() != bShowArmSkel)
		{
			Arm->SetVisibility(bShowArmSkel, true);
		}
	}
	const bool bShowItem = bHeldShowRequested && Tool->GetStaticMesh() != nullptr && !bDebugTP;
	if (Tool->IsVisible() != bShowItem)
	{
		Tool->SetVisibility(bShowItem, true);
	}
	if (bDebugTP)
	{
		return;
	}

	// ------------------------------------------------------------------ motion envelopes
	// Swing envelope s in [-1..1]: negative = wind-up (raised / back), positive = strike (down / forward).
	float SwingS = 0.0f;
	if (C->bAxeSwinging)
	{
		const float Duration = FMath::Max(C->AxeSwingDuration, 0.05f);
		const float P = FMath::Clamp(C->AxeSwingTimer / Duration, 0.0f, 1.0f);
		const float HitFrac = FMath::Clamp(C->AxeHitTime / Duration, 0.15f, 0.85f);
		if (P < HitFrac)
		{
			const float A = FMath::Clamp(P / HitFrac, 0.0f, 1.0f);
			SwingS = -FMath::SmoothStep(0.0f, 1.0f, A); // wind-up
		}
		else
		{
			const float Q = FMath::Clamp((P - HitFrac) / (1.0f - HitFrac), 0.0f, 1.0f);
			if (Q < 0.42f)
			{
				SwingS = FMath::Lerp(-1.0f, 1.0f, FMath::SmoothStep(0.0f, 1.0f, Q / 0.42f)); // strike
			}
			else
			{
				SwingS = FMath::Lerp(1.0f, 0.0f, FMath::SmoothStep(0.0f, 1.0f, (Q - 0.42f) / 0.58f)); // recover
			}
		}
	}

	const float Time = C->GetWorld() ? C->GetWorld()->GetTimeSeconds() : 0.0f;
	const float Speed2D = static_cast<float>(C->GetVelocity().Size2D());
	const float MoveAmount = FMath::Clamp(Speed2D / FMath::Max(1.0f, C->SprintSpeed), 0.0f, 1.0f);
	const float BobPhase = Time * (C->bSprintHeld ? 11.0f : 8.0f);
	const float BobY = FMath::Sin(BobPhase) * 1.5f * MoveAmount;
	const float BobZ = -FMath::Abs(FMath::Cos(BobPhase)) * 1.7f * MoveAmount;
	const float Sway = FMath::Sin(Time * 1.35f);
	const float Sway2 = FMath::Sin(Time * 0.9f + 0.7f);

	const bool bToolStyle = (AppliedStyle == EExoHeldStyle::ToolGrip);
	const bool bMining = !C->bAxeMode && C->bMiningHeld && C->bTargetMineable;
	const float Charge = bMining ? FMath::Clamp(C->MiningProgress, 0.0f, 1.0f) : 0.0f;
	const float Activity = bMining ? (0.35f + 0.65f * Charge) : 0.0f;
	const float JitterSeed = Time * 43.0f + C->ToolIndex * 1.7f;
	float JitterY = FMath::Sin(JitterSeed) * 0.9f * Activity;
	float JitterZ = FMath::Sin(JitterSeed * 1.31f + 0.7f) * 0.7f * Activity;
	float JitterX = -Activity * 1.2f;
	float JitterPitch = Activity * 1.5f;
	float JitterRoll = Activity * 2.2f * FMath::Sin(JitterSeed * 0.83f);
	if (bToolStyle && AppliedDrill && Activity > 0.0f)
	{
		// Drills: high-frequency bit recoil + barrel chatter.
		const float Fast = Time * 71.0f + C->ToolIndex;
		JitterX += FMath::Sin(Fast) * 1.1f * Activity;
		JitterY += FMath::Sin(Fast * 1.7f) * 0.55f * Activity;
		JitterPitch += FMath::Sin(Fast * 2.3f) * 1.4f * Activity;
	}

	// ------------------------------------------------------------------ grip pose + per-style sway/dip
	const FHeldGrip Grip = GetHeldGrip(AppliedStyle, AppliedAxe, AppliedDrill);
	FVector ItemRotAdd = FVector::ZeroVector; // pitch, yaw, roll added to the grip rotation (item/arm sway)
	const float SwingScale = AppliedSwingScale;
	FVector ArmDeltaLoc = FVector::ZeroVector;
	FRotator ArmDeltaRot = FRotator::ZeroRotator;
	if (bToolStyle || !bFpArmReady || CVarExoCharNoFpArm.GetValueOnGameThread() != 0)
	{
		// Tools (or the static-mesh fallback): the whole arm swings with the axe/mallet envelope.
		const float S = bToolStyle ? 1.0f : 0.8f;
		ArmDeltaLoc.X += (SwingS * 4.5f - 1.6f) * SwingScale * S + JitterX * 0.55f;
		ArmDeltaLoc.Y += BobY * 0.8f + SwingS * 2.2f * SwingScale * S + JitterY * 0.55f;
		ArmDeltaLoc.Z += BobZ * 0.8f + (-FMath::Max(SwingS, 0.0f) * 4.0f + FMath::Max(-SwingS, 0.0f) * 4.5f) * SwingScale * S + JitterZ * 0.55f;
		ArmDeltaRot.Pitch += SwingS * 27.0f * SwingScale * S + JitterPitch * 0.55f;
		ArmDeltaRot.Yaw += -SwingS * 8.0f * SwingScale * S;
		ArmDeltaRot.Roll += -SwingS * 16.0f * SwingScale * S + JitterRoll * 0.55f;
		if (bToolStyle && AppliedDrill && Activity > 0.0f)
		{
			const float Fast = Time * 71.0f + C->ToolIndex;
			ArmDeltaRot.Pitch += FMath::Sin(Fast * 2.3f) * 0.8f * Activity;
		}
	}
	else
	{
		// Blocks / items: the arm holds steadier; the item dips on swing / dig kick and sways gently.
		ArmDeltaLoc.X += -C->ToolKick * 1.2f - FMath::Abs(SwingS) * 1.0f;
		ArmDeltaLoc.Y += BobY * 0.7f;
		ArmDeltaLoc.Z += BobZ * 0.7f - C->ToolKick * 1.0f - FMath::Abs(SwingS) * 1.4f;
		ArmDeltaRot.Pitch += C->ToolKick * 3.0f + SwingS * 4.0f;
		ItemRotAdd.X += C->ToolKick * 6.0f + SwingS * 8.0f + Sway * 1.2f;
		ItemRotAdd.Y += Sway2 * 1.6f + (AppliedGhostTint ? AppliedGhostYaw : 0.0f);
		ItemRotAdd.Z += Sway * 1.0f - SwingS * 5.0f;
	}

	// ------------------------------------------------------------------ FP arm transform (base pose + envelope)
	const bool bUseFpArm = bFpArmReady && Arm != nullptr && CVarExoCharNoFpArm.GetValueOnGameThread() == 0;
	if (bUseFpArm)
	{
		FpArmCurrentLoc = ArmRestLocation + ArmDeltaLoc;
		FpArmCurrentRot = ArmRestRotation + ArmDeltaRot;
		Arm->SetRelativeLocationAndRotation(FpArmCurrentLoc, FpArmCurrentRot);
	}

	if (!bShowItem)
	{
		return;
	}

	// ------------------------------------------------------------------ attach the held mesh to the hand bone
	const float Scale = AppliedBaseScale.X;
	if (bUseFpArm)
	{
		// Hand bone world transform = arm component transform × hand bone component-space transform (ref pose).
		const FTransform ArmCompWorld = Arm->GetComponentTransform();
		const FTransform HandWorld = FpHandCS * ArmCompWorld;
		// Per-category grip in hand-bone space (arm frame: X along forearm, Z up) → world.
		// FpArmFrameInHand = HandCS^-1 * QArmFrame already maps arm-frame vectors straight into hand-bone local space.
		FQuat GripRotInHand = FpArmFrameInHand.GetRotation() * Grip.Rot.Quaternion();
		FVector GripPosInHand = FpPalmAnchorHand + FpArmFrameInHand.GetRotation().RotateVector(Grip.Pos);
		if (AppliedStyle != EExoHeldStyle::ToolGrip)
		{
			// Item sway / preview-yaw / swing dip expressed in the arm frame, applied to the grip rotation.
			const FQuat AddRot = FRotator(ItemRotAdd.X, ItemRotAdd.Y, ItemRotAdd.Z).Quaternion();
			GripRotInHand = GripRotInHand * AddRot;
		}
		const FTransform GripWorld = FTransform(GripRotInHand, GripPosInHand) * HandWorld;
		const FVector BoundsOffset = GripWorld.GetRotation().RotateVector(AppliedBoundsOffset);
		Tool->SetWorldLocationAndRotation(GripWorld.GetLocation() - BoundsOffset, GripWorld.GetRotation());
		Tool->SetWorldScale3D(FVector(Scale, Scale, Scale));
		return;
	}

	// ----- fallback (FP arm asset missing): old camera-space presentation on the ToolMesh component (child of Camera).
	FVector RestLoc = GItemFallbackLoc;
	FRotator RestRot = GItemFallbackRot;
	if (AppliedStyle == EExoHeldStyle::Block)
	{
		RestLoc = GBlockFallbackLoc;
		RestRot = GBlockFallbackRot;
	}
	else if (AppliedStyle == EExoHeldStyle::ToolGrip)
	{
		RestLoc = GHandFallbackLoc;
		RestRot = GHandFallbackRot;
	}
	if (AppliedStyle == EExoHeldStyle::ToolGrip)
	{
		// Static-mesh hand fallback: camera-space axe-like envelope.
		FVector Location = RestLoc;
		Location.X += SwingS * 9.0f * SwingScale - 2.0f * SwingScale;
		Location.Y += BobY + SwingS * 4.0f * SwingScale;
		Location.Z += BobZ + (-FMath::Max(SwingS, 0.0f) * 7.5f + FMath::Max(-SwingS, 0.0f) * 7.5f) * SwingScale;
		FRotator Rotation = RestRot;
		Rotation.Pitch += SwingS * 50.0f * SwingScale;
		Rotation.Yaw += -SwingS * 11.0f * SwingScale;
		Rotation.Roll += -SwingS * 26.0f * SwingScale;
		Tool->SetRelativeLocationAndRotation(Location, Rotation);
		Tool->SetRelativeScale3D(FVector(Scale, Scale, Scale));
		return;
	}
	FRotator Rotation = RestRot;
	Rotation.Pitch += C->ToolKick * 8.0f + SwingS * 10.0f + Sway * 1.2f;
	Rotation.Yaw += Sway2 * 1.6f + (AppliedGhostTint ? AppliedGhostYaw : 0.0f);
	Rotation.Roll += Sway * 1.0f - SwingS * 6.0f;
	FVector Location = RestLoc - Rotation.RotateVector(AppliedBoundsOffset);
	Location.X += -C->ToolKick * 3.0f - FMath::Abs(SwingS) * 2.0f;
	Location.Y += BobY;
	Location.Z += BobZ - C->ToolKick * 2.4f - FMath::Abs(SwingS) * 3.0f;
	Tool->SetRelativeLocationAndRotation(Location, Rotation);
	Tool->SetRelativeScale3D(FVector(Scale, Scale, Scale));
}
