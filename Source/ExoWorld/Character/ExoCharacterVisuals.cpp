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

static TAutoConsoleVariable<FString> CVarExoCharQAPose(
	TEXT("Exo.Char.QAPose"), FString(TEXT("")),
	TEXT("QA only: freeze the first-person arm on a swing-track frame, e.g. 'axe:0.30', 'mallet:0.4615', 'pickswing:0.30', 'pickstrike:0.215', 'pickcharge:1'; empty = off."),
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
		else if (Cmd == TEXT("aim") && PC && Tokens.Num() >= 2)
		{
			// QA: set the control pitch (negative = look down at the ground) and optionally add yaw.
			FRotator R = PC->GetControlRotation();
			R.Pitch = FCString::Atof(*Tokens[1]);
			if (Tokens.Num() >= 3)
			{
				R.Yaw += FCString::Atof(*Tokens[2]);
			}
			PC->SetControlRotation(R);
		}
		else if (Cmd == TEXT("mine") && Char)
		{
			// QA: press / release LMB (mining charge or axe swing depending on the held mode).
			if (Tokens.Num() >= 2 && FCString::Atoi(*Tokens[1]) != 0)
			{
				Char->MinePressed();
			}
			else
			{
				Char->MineReleased();
			}
		}
		else if (Cmd == TEXT("mode") && Char && Tokens.Num() >= 2)
		{
			// QA: 'mode axe' / 'mode mine' (explicit carried tool mode; ownership sync may still adjust it).
			Char->SetAxeMode(Tokens[1].ToLower() == TEXT("axe"));
		}
		else if (Cmd == TEXT("qapose"))
		{
			// QA: freeze the swing tracks on a given track frame ("axe:0.30"); no argument clears the override.
			if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("Exo.Char.QAPose")))
			{
				Var->Set(Tokens.Num() >= 2 ? *Tokens[1] : TEXT(""), ECVF_SetByCode);
			}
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
		const bool bInstant = Cmd == TEXT("log") || Cmd == TEXT("move") || Cmd == TEXT("sprint") || Cmd == TEXT("crouch") || Cmd == TEXT("jump") || Cmd == TEXT("yaw") || Cmd == TEXT("aim") || Cmd == TEXT("mine") || Cmd == TEXT("mode") || Cmd == TEXT("qapose") || Cmd == TEXT("remote") || Cmd == TEXT("thirdperson");
		GNextStepTime = FPlatformTime::Seconds() + (bHeavy ? 0.85 : (bInstant ? 0.03 : 0.02));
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

// ============================================================================ UExoFpArmComponent (first-person arm + finger posing)

UExoFpArmComponent::UExoFpArmComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	bEnableUpdateRateOptimizations = false;
}

FTransform UExoFpArmComponent::RotateAbout(const FVector& Pivot, const FQuat& Q, const FTransform& X)
{
	return FTransform(Q * X.GetRotation(), Pivot + Q.RotateVector(X.GetTranslation() - Pivot), X.GetScale3D());
}

FTransform UExoFpArmComponent::GetRefCS(int32 BoneIdx) const
{
	return RefCS.IsValidIndex(BoneIdx) ? RefCS[BoneIdx] : FTransform::Identity;
}

FTransform UExoFpArmComponent::GetPalmFrameCS() const
{
	if (!bArmMaskReady)
	{
		return PalmFrameRefCS;
	}
	const FQuat QhandArm = DesiredPose.ExtraWristRot * DesiredPose.HandRot.Quaternion();
	if (QhandArm.IsIdentity(1e-5))
	{
		return PalmFrameRefCS;
	}
	// Rotate the reference palm frame about the wrist joint by the hand rotation (arm-frame euler → component space).
	const FQuat QhandCS = ArmFrameQuat * QhandArm * ArmFrameQuat.Inverse();
	const FVector Wrist = HandRefCS.GetTranslation();
	return FTransform(QhandCS * PalmFrameRefCS.GetRotation(), Wrist + QhandCS.RotateVector(PalmFrameRefCS.GetTranslation() - Wrist), FVector::OneVector);
}

void UExoFpArmComponent::SetupArmMask()
{
	bArmMaskReady = false;
	bVisibleBone.Reset();
	ArmChainBones.Reset();
	HandSubtree.Reset();
	RefCS.Reset();
	HandIdx = INDEX_NONE;
	ThumbBaseIdx = INDEX_NONE;
	for (int32 g = 0; g < 5; ++g)
	{
		FingerBones[g].Reset();
		FingerWeights[g].Reset();
		FingerCurlAxes[g].Reset();
	}
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	if (!Mesh)
	{
		return;
	}
	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	const int32 Num = Ref.GetNum();
	const int32 RootArm = Ref.FindBoneIndex(FName(TEXT("upperarm_r")));
	HandIdx = Ref.FindBoneIndex(FName(TEXT("hand_r")));
	if (RootArm == INDEX_NONE || HandIdx == INDEX_NONE || Num <= 0)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s: upperarm_r / hand_r bones not found - FP arm disabled."), *GetName());
		return;
	}
	auto IsUnder = [&Ref](int32 Bone, int32 Ancestor)
	{
		int32 P = Bone;
		while (P != INDEX_NONE)
		{
			if (P == Ancestor)
			{
				return true;
			}
			P = Ref.GetParentIndex(P);
		}
		return false;
	};
	bVisibleBone.Init(false, Num);
	for (int32 i = 0; i < Num; ++i)
	{
		if (IsUnder(i, RootArm))
		{
			bVisibleBone[i] = true;
			ArmChainBones.Add(i);
			if (IsUnder(i, HandIdx))
			{
				HandSubtree.Add(i);
			}
		}
	}
	// Reference pose in component space (cm) for every bone.
	const TArray<FTransform>& Local = Ref.GetRefBonePose();
	RefCS.SetNum(Num);
	for (int32 i = 0; i < Num; ++i)
	{
		const int32 P = Ref.GetParentIndex(i);
		RefCS[i] = (P == INDEX_NONE) ? Local[i] : Local[i] * RefCS[P];
	}
	HandRefCS = RefCS[HandIdx];

	// ---- finger chains: thumb, index, middle, ring, pinky (right-hand "_r" bones below hand_r).
	static const TCHAR* const GGroupNames[5] = { TEXT("thumb"), TEXT("index"), TEXT("middle"), TEXT("ring"), TEXT("pinky") };
	for (int32 g = 0; g < 5; ++g)
	{
		const FString Prefix = FString::Printf(TEXT("%s_"), GGroupNames[g]);
		for (int32 i = 0; i < Num; ++i)
		{
			const FString Name = Ref.GetBoneName(i).ToString();
			if (Name.StartsWith(Prefix) && Name.EndsWith(TEXT("_r")) && IsUnder(i, HandIdx))
			{
				FingerBones[g].Add(i);
			}
		}
		FingerBones[g].Sort([&Ref](int32 A, int32 B)
		{
			int32 P = B;
			while (P != INDEX_NONE)
			{
				if (P == A)
				{
					return true;
				}
				P = Ref.GetParentIndex(P);
			}
			return false;
		});
	}
	auto FindByName = [&Ref](const TCHAR* Name) { return Ref.FindBoneIndex(FName(Name)); };

	// Palm normal from the reference geometry: the direction in which the middle finger bends from phalanx 1 to
	// phalanx 2 (a relaxed hand is slightly curled toward the palm).
	FVector PalmN = FVector(0.0, 0.0, 1.0);
	FVector FingerDir = FVector(1.0, 0.0, 0.0);
	{
		const int32 M1 = FindByName(TEXT("middle_01_r"));
		const int32 M2 = FindByName(TEXT("middle_02_r"));
		const int32 M3 = FindByName(TEXT("middle_03_r"));
		if (M1 != INDEX_NONE && M2 != INDEX_NONE && M3 != INDEX_NONE)
		{
			const FVector P1 = RefCS[M1].GetTranslation(), P2 = RefCS[M2].GetTranslation(), P3 = RefCS[M3].GetTranslation();
			const FVector D1 = (P2 - P1).GetSafeNormal();
			const FVector D2 = (P3 - P2).GetSafeNormal();
			FingerDir = D1;
			FVector Bend = D2 - D1 * FVector::DotProduct(D1, D2);
			if (Bend.Normalize())
			{
				PalmN = Bend;
			}
		}
	}
	if (FMath::Abs(FVector::DotProduct(PalmN, FingerDir)) > 0.5)
	{
		// Fallback when the reference fingers are perfectly straight: across-palm layout.
		const int32 I1 = FindByName(TEXT("index_01_r"));
		const int32 P1 = FindByName(TEXT("pinky_01_r"));
		const FVector K = (I1 != INDEX_NONE && P1 != INDEX_NONE) ? (RefCS[I1].GetTranslation() - RefCS[P1].GetTranslation()).GetSafeNormal() : FVector(0.0, 1.0, 0.0);
		PalmN = FVector::CrossProduct(FingerDir, K).GetSafeNormal();
		if (PalmN.IsNearlyZero())
		{
			PalmN = FVector(0.0, 0.0, 1.0);
		}
	}
	PalmNormalRef = PalmN;

	// Arm frame in component space: X = forearm direction (hand - elbow), Z = up ⊥ X, Y = Z × X.
	const int32 LowerR = FindByName(TEXT("lowerarm_r"));
	const FVector Wrist = HandRefCS.GetTranslation();
	const FVector Forearm = (LowerR != INDEX_NONE) ? (Wrist - RefCS[LowerR].GetTranslation()).GetSafeNormal() : FingerDir;
	FVector ZAx = FVector::UpVector - Forearm * FVector::DotProduct(FVector::UpVector, Forearm);
	if (!ZAx.Normalize())
	{
		ZAx = FVector(1.0, 0.0, 0.0) - Forearm * Forearm.X;
		ZAx.Normalize();
	}
	ArmFrameQuat = FRotationMatrix::MakeFromXZ(Forearm, ZAx).ToQuat();
	PalmNormalArm = ArmFrameQuat.Inverse().RotateVector(PalmN);
	// Roll about the arm X axis that turns the reference palm normal to arm-frame +Z (palm up).
	SupinateRollDeg = FMath::RadiansToDegrees(FMath::Atan2(PalmNormalArm.Y, PalmNormalArm.Z));

	// Palm frame (reference pose): origin = palm anchor (between wrist and knuckles, 2 cm out of the palm),
	// X = wrist → knuckles (finger direction), Z = palm normal, Y = Z × X.
	FVector KnuckleMid = Wrist + FingerDir * 9.0;
	{
		const int32 I1 = FindByName(TEXT("index_01_r"));
		const int32 P1 = FindByName(TEXT("pinky_01_r"));
		if (I1 != INDEX_NONE && P1 != INDEX_NONE)
		{
			KnuckleMid = (RefCS[I1].GetTranslation() + RefCS[P1].GetTranslation()) * 0.5;
		}
	}
	const FVector PalmX = (KnuckleMid - Wrist).GetSafeNormal();
	FVector PalmZ = PalmN - PalmX * FVector::DotProduct(PalmN, PalmX);
	if (!PalmZ.Normalize())
	{
		PalmZ = PalmN;
	}
	const FQuat QPalm = FRotationMatrix::MakeFromXZ(PalmX, PalmZ).ToQuat();
	const FVector PalmAnchor = Wrist + (KnuckleMid - Wrist) * 0.55 + PalmZ * 2.0;
	PalmFrameRefCS = FTransform(QPalm, PalmAnchor, FVector::OneVector);

	// Curl axis per phalanx (component space): dir × palmNormal; a rotation about +axis bends the finger toward the palm.
	for (int32 g = 0; g < 5; ++g)
	{
		const int32 Count = FingerBones[g].Num();
		for (int32 k = 0; k < Count; ++k)
		{
			FVector Dir = FVector::ZeroVector;
			if (k + 1 < Count)
			{
				Dir = (RefCS[FingerBones[g][k + 1]].GetTranslation() - RefCS[FingerBones[g][k]].GetTranslation()).GetSafeNormal();
			}
			else if (k > 0)
			{
				Dir = (RefCS[FingerBones[g][k]].GetTranslation() - RefCS[FingerBones[g][k - 1]].GetTranslation()).GetSafeNormal();
			}
			if (Dir.IsNearlyZero())
			{
				Dir = FingerDir;
			}
			FVector Axis = FVector::CrossProduct(Dir, PalmN).GetSafeNormal();
			if (Axis.IsNearlyZero())
			{
				Axis = FVector::CrossProduct(FingerDir, PalmN).GetSafeNormal();
			}
			FingerCurlAxes[g].Add(Axis);
			// Metacarpals stay rigid with the palm; phalanges curl: proximal 0.85, middle 1.15, distal 0.80.
			const FString Name = Ref.GetBoneName(FingerBones[g][k]).ToString();
			float W = 0.0f;
			if (Name.Contains(TEXT("_01_")))
			{
				W = 0.85f;
			}
			else if (Name.Contains(TEXT("_02_")))
			{
				W = 1.15f;
			}
			else if (Name.Contains(TEXT("_03_")))
			{
				W = 0.80f;
			}
			FingerWeights[g].Add(W);
		}
	}
	ThumbBaseIdx = FingerBones[0].Num() > 0 ? FingerBones[0][0] : INDEX_NONE;

	bArmMaskReady = true;
	UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s FP arm mask: %d of %d bones (hand subtree %d); fingers thumb=%d index=%d middle=%d ring=%d pinky=%d; palmN=(%.2f,%.2f,%.2f) palmNArm=(%.2f,%.2f,%.2f) supinateRoll=%.1f anchor=(%.1f,%.1f,%.1f)"),
		*GetName(), ArmChainBones.Num(), Num, HandSubtree.Num(), FingerBones[0].Num(), FingerBones[1].Num(), FingerBones[2].Num(), FingerBones[3].Num(), FingerBones[4].Num(),
		PalmNormalRef.X, PalmNormalRef.Y, PalmNormalRef.Z, PalmNormalArm.X, PalmNormalArm.Y, PalmNormalArm.Z, SupinateRollDeg, PalmAnchor.X, PalmAnchor.Y, PalmAnchor.Z);
	DesiredPose = FExoFpHandPose();
	ApplyArmPose();
}

void UExoFpArmComponent::ApplyArmPose()
{
	if (!bArmMaskReady)
	{
		return;
	}
	const TArray<FTransform>& ReadT = GetComponentSpaceTransforms();
	const int32 Num = ReadT.Num();
	if (Num != RefCS.Num())
	{
		return;
	}
	TArray<FTransform>& T = const_cast<TArray<FTransform>&>(ReadT);

	// 1) Arm chain = cached reference pose; everything else collapsed (scale 0.0001 → its vertices degenerate).
	for (int32 i = 0; i < Num; ++i)
	{
		if (bVisibleBone[i])
		{
			T[i] = RefCS[i];
		}
		else
		{
			FTransform X = T[i];
			X.SetScale3D(FVector(0.0001, 0.0001, 0.0001));
			T[i] = X;
		}
	}

	const FExoFpHandPose& Pose = DesiredPose;

	// 2) Wrist rotation (arm-frame quaternion: base palm orientation × extra swing wrist snap) about the wrist joint,
	//    applied to hand_r and every descendant (metacarpals, fingers).
	const FQuat QhandArm = Pose.ExtraWristRot * Pose.HandRot.Quaternion();
	const FQuat QhandCS = ArmFrameQuat * QhandArm * ArmFrameQuat.Inverse();
	if (!QhandArm.IsIdentity(1e-5))
	{
		const FVector Wrist = HandRefCS.GetTranslation();
		for (int32 i : HandSubtree)
		{
			T[i] = RotateAbout(Wrist, QhandCS, T[i]);
		}
	}

	// 3) Thumb opposition: rotate the whole thumb chain about the (hand-rotated) palm normal at the thumb base.
	if (FMath::Abs(Pose.ThumbOppose) > 0.05f && FingerBones[0].Num() > 0)
	{
		const FVector AxisCS = QhandCS.RotateVector(PalmNormalRef);
		const FVector Pivot = T[FingerBones[0][0]].GetTranslation();
		const FQuat Qopp(AxisCS, FMath::DegreesToRadians(Pose.ThumbOppose));
		for (int32 B : FingerBones[0])
		{
			T[B] = RotateAbout(Pivot, Qopp, T[B]);
		}
	}

	// 4) Finger curls: per chain from the distal phalanx back to the proximal one; each rotation is about the
	//    (hand-rotated) curl axis of that phalanx at its current joint position and carries all distal phalanges.
	for (int32 g = 0; g < 5; ++g)
	{
		const int32 Count = FingerBones[g].Num();
		for (int32 k = Count - 1; k >= 0; --k)
		{
			const float Angle = Pose.Curl[g] * FingerWeights[g][k];
			if (FMath::Abs(Angle) < 0.01f)
			{
				continue;
			}
			const FVector AxisCS = QhandCS.RotateVector(FingerCurlAxes[g][k]);
			const FQuat Q(AxisCS, FMath::DegreesToRadians(Angle));
			const FVector Pivot = T[FingerBones[g][k]].GetTranslation();
			for (int32 j = k; j < Count; ++j)
			{
				T[FingerBones[g][j]] = RotateAbout(Pivot, Q, T[FingerBones[g][j]]);
			}
		}
	}
	MarkRenderDynamicDataDirty();
}

void UExoFpArmComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	ApplyArmPose();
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
	const int32 FootL = FindBone(TEXT("foot_l"));
	const int32 BallL = FindBone(TEXT("ball_l"));
	if (!bRefPoseCached || UpperR == INDEX_NONE || LowerR == INDEX_NONE || HandR == INDEX_NONE)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("[ExoChar] %s FP arm: right-arm bones missing in the Survival Character skeleton; using the SM_Item_Hand fallback."), *C->GetName());
		Arm->SetVisibility(false);
		return;
	}

	Arm->SetSkeletalMesh(BodyMesh);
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
	Arm->SetRelativeScale3D(FVector(1.0, 1.0, 1.0));
	// Caches the reference pose, the upperarm_r chain, the finger chains, palm frame and arm frame.
	Arm->SetupArmMask();
	Arm->SetVisibility(true);
	bFpArmReady = Arm->IsArmMaskReady();
	if (!bFpArmReady)
	{
		return;
	}

	// Reference-pose geometry (component space, cm) used for the camera-space arm placement.
	FpHandCS = RefPoseCS[HandR];
	FpPalmFrameRef = Arm->GetPalmFrameRefCS();
	FpSupinateRoll = Arm->GetSupinateRollDeg();
	const FVector HandP = FpHandCS.GetTranslation();
	const FVector ElbowP = RefPoseCS[LowerR].GetTranslation();
	RefForearmDir = (HandP - ElbowP).GetSafeNormal();
	if (RefForearmDir.IsNearlyZero())
	{
		RefForearmDir = FVector(1.0, 0.0, 0.0);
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
	// Arm frame in component space (X = forearm toward the hand, Z = up ⊥ X); camera-space base pose maps the arm
	// frame onto GFpArmForward / GFpArmUp with the hand bone at GFpArmHandTarget (cm from the camera).
	FVector XAxis = RefForearmDir;
	FVector ZAxis = FVector::UpVector - XAxis * FVector::DotProduct(FVector::UpVector, XAxis);
	if (!ZAxis.Normalize())
	{
		ZAxis = FVector(1.0, 0.0, 0.0) - XAxis * XAxis.X;
		ZAxis.Normalize();
	}
	const FQuat QArmFrame = FRotationMatrix::MakeFromXZ(XAxis, ZAxis).ToQuat();
	const FVector DesiredX = GFpArmForward.GetSafeNormal();
	FVector DesiredZ = GFpArmUp - DesiredX * FVector::DotProduct(GFpArmUp, DesiredX);
	DesiredZ.Normalize();
	const FQuat QDesired = FRotationMatrix::MakeFromXZ(DesiredX, DesiredZ).ToQuat();
	const FQuat QArmRel = QDesired * QArmFrame.Inverse();
	ArmRestRotation = QArmRel.Rotator();
	ArmRestLocation = GFpArmHandTarget - QArmRel.RotateVector(HandP);
	FpArmCurrentLoc = ArmRestLocation;
	FpArmCurrentRot = ArmRestRotation;
	Arm->SetRelativeLocationAndRotation(ArmRestLocation, ArmRestRotation);
	FpShoulderCam = ArmRestLocation + QArmRel.RotateVector(RefPoseCS[UpperR].GetTranslation());
	FpArmToCam = QDesired;
	{
		const FQuat QPalmCS = FpPalmFrameRef.GetRotation();
		const FQuat QInvArm = QArmFrame.Inverse();
		FpPalmXArm = QInvArm.RotateVector(QPalmCS.GetAxisX());
		FpPalmYArm = QInvArm.RotateVector(QPalmCS.GetAxisY());
		FpPalmZArm = QInvArm.RotateVector(QPalmCS.GetAxisZ());
	}

	// Camera-space palm axes at rest (for logs / grip tuning): palm frame axes are authored in component space.
	const FTransform& PalmRef = FpPalmFrameRef;
	const FVector PalmXCam = QArmRel.RotateVector(PalmRef.GetRotation().GetAxisX());
	const FVector PalmYCam = QArmRel.RotateVector(PalmRef.GetRotation().GetAxisY());
	const FVector PalmNCam = QArmRel.RotateVector(PalmRef.GetRotation().GetAxisZ());
	const FVector AnchorCam = QArmRel.RotateVector(PalmRef.GetTranslation() - HandP) + GFpArmHandTarget;
	UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] %s FP arm ready=1: handCS=(%.1f,%.1f,%.1f) forearmDir=(%.2f,%.2f,%.2f) armRelLoc=(%.1f,%.1f,%.1f) armRelRot=(P%.1f,Y%.1f,R%.1f) supinate=%.1f anchorCam=(%.1f,%.1f,%.1f) palmXCam=(%.2f,%.2f,%.2f) palmYCam=(%.2f,%.2f,%.2f) palmNCam=(%.2f,%.2f,%.2f)"),
		*C->GetName(), HandP.X, HandP.Y, HandP.Z, RefForearmDir.X, RefForearmDir.Y, RefForearmDir.Z, ArmRestLocation.X, ArmRestLocation.Y, ArmRestLocation.Z,
		ArmRestRotation.Pitch, ArmRestRotation.Yaw, ArmRestRotation.Roll, FpSupinateRoll, AnchorCam.X, AnchorCam.Y, AnchorCam.Z, PalmXCam.X, PalmXCam.Y, PalmXCam.Z,
		PalmYCam.X, PalmYCam.Y, PalmYCam.Z, PalmNCam.X, PalmNCam.Y, PalmNCam.Z);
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
		Out += FString::Printf(TEXT("armVis=%d armLoc=(%.1f,%.1f,%.1f) handPose=%s swing=%s "), Arm->IsVisible() ? 1 : 0, Loc.X, Loc.Y, Loc.Z, HandPoseLabel, SwingLabel);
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
		if (C && C->Camera && Tool->GetStaticMesh())
		{
			const FQuat CamRotInv = C->Camera->GetComponentTransform().GetRotation().Inverse();
			const FQuat ToolRot = Tool->GetComponentTransform().GetRotation();
			const FVector TZ = CamRotInv.RotateVector(ToolRot.GetAxisZ());
			const FVector TX = CamRotInv.RotateVector(ToolRot.GetAxisX());
			Out += FString::Printf(TEXT("itemZ=(%.2f,%.2f,%.2f) itemX=(%.2f,%.2f,%.2f) "), TZ.X, TZ.Y, TZ.Z, TX.X, TX.Y, TX.Z);
		}
	}
	if (C && C->Camera && C->GetFpArmSkeletal() && bFpArmReady)
	{
		const FTransform CamInv = C->Camera->GetComponentTransform().Inverse();
		const UExoFpArmComponent* ArmComp = Cast<UExoFpArmComponent>(C->GetFpArmSkeletal());
		const FVector PalmCam = CamInv.TransformPosition(ArmComp->GetComponentTransform().TransformPosition(ArmComp->GetPalmFrameCS().GetTranslation()));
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

UExoCharacterVisuals::FHeldHandSpec UExoCharacterVisuals::GetHeldHandSpec(EExoHeldStyle Style, bool bAxe, bool bDrill, bool bGhostBlock, float GhostYawDeg) const
{
	// Palm frame: X = wrist → knuckles (finger direction), Y = Z × X (across the palm, pinky → index side), Z = palm
	// normal (out of the palm). GripInPalm = item transform relative to the palm axes (cm / quaternion).
	FHeldHandSpec Spec;
	const FVector Xp(1.0, 0.0, 0.0), Yp(0.0, 1.0, 0.0), Zp(0.0, 0.0, 1.0);
	const bool bIsPick = (HeldItemId == FName(TEXT("tool_pickaxe")));

	// Rotation that maps the tool's local +Z (handle / barrel) onto Hdir and its working axis (local +X, or local +Y
	// for SM_Axe / SM_Tool_Mallet / SM_Tool_Pickaxe whose head axis is local Y) onto Edir.
	auto MakeGripRot = [](const FVector& Hdir, const FVector& Edir, bool bFrontIsY) -> FQuat
	{
		const FVector H = Hdir.GetSafeNormal();
		FVector E = Edir - H * FVector::DotProduct(Edir, H);
		if (!E.Normalize())
		{
			E = FVector::CrossProduct(H, FVector(0.0, 0.0, 1.0)).GetSafeNormal();
			if (E.IsNearlyZero())
			{
				E = FVector(1.0, 0.0, 0.0);
			}
		}
		if (bFrontIsY)
		{
			const FVector X = FVector::CrossProduct(E, H).GetSafeNormal();
			return FRotationMatrix::MakeFromXY(X, E).ToQuat();
		}
		return FRotationMatrix::MakeFromZX(H, E).ToQuat();
	};

	// Wrist rotation (arm-frame euler) that maps a source palm axis onto a desired camera-space direction, plus an
	// optional twist about that axis.
	auto MakeWrist = [this](const FVector& SourceArm, const FVector& DesiredCam, float TwistDeg) -> FRotator
	{
		const FVector D = FpArmToCam.Inverse().RotateVector(DesiredCam.GetSafeNormal());
		FQuat Q = FQuat::FindBetweenNormals(SourceArm.GetSafeNormal(), D);
		if (FMath::Abs(TwistDeg) > 0.01f)
		{
			Q = FQuat(D, FMath::DegreesToRadians(TwistDeg)) * Q;
		}
		return Q.Rotator();
	};

	switch (Style)
	{
	case EExoHeldStyle::ToolGrip:
	{
		// Closed hammer grip: the handle runs through the fist along the across-palm axis (+Y palm, toward the thumb /
		// index side where the tool head / barrel points). The wrist turns the whole hand so that axis points
		// forward/up like a tool held at the ready; the fingers curl around the handle and the thumb wraps over it.
		Spec.Hand.Curl[0] = 46.0f;   // thumb
		Spec.Hand.Curl[1] = 62.0f;   // index
		Spec.Hand.Curl[2] = 66.0f;   // middle
		Spec.Hand.Curl[3] = 68.0f;   // ring
		Spec.Hand.Curl[4] = 70.0f;   // pinky
		Spec.Hand.ThumbOppose = 30.0f;
		if (bAxe)
		{
			// Axe: handle up-forward over the right side, head cheek toward the camera, cutting edge forward.
			Spec.Hand.HandRot = MakeWrist(FpPalmYArm, FVector(0.52, 0.22, 0.83), 0.0f);
			Spec.GripInPalm = FTransform(MakeGripRot(Yp, -Zp * 0.75f + Xp * 0.35f, true), FVector(0.4, 0.0, 1.8));
		}
		else if (bDrill)
		{
			// Drills: barrel pointing forward-up, local +X (top / LED side) facing the camera.
			Spec.Hand.HandRot = MakeWrist(FpPalmYArm, FVector(0.86, -0.02, 0.51), 0.0f);
			Spec.GripInPalm = FTransform(MakeGripRot(Yp, Zp * 0.6f - Xp * 0.3f, false), FVector(0.4, 0.0, 1.8));
		}
		else if (bIsPick)
		{
			// Pickaxe: handle up-forward, pick tips facing forward-out.
			Spec.Hand.HandRot = MakeWrist(FpPalmYArm, FVector(0.52, 0.16, 0.84), 0.0f);
			Spec.GripInPalm = FTransform(MakeGripRot(Yp, Xp * 0.7f - Zp * 0.5f, true), FVector(0.4, 0.0, 1.8));
		}
		else
		{
			// Mallet: handle upright, head in the classic hammer profile.
			Spec.Hand.HandRot = MakeWrist(FpPalmYArm, FVector(0.34, 0.08, 0.94), 0.0f);
			Spec.GripInPalm = FTransform(MakeGripRot(Yp, Xp, true), FVector(0.4, 0.0, 1.8));
		}
		break;
	}
	case EExoHeldStyle::Block:
	{
		// Open palm (supinated): fingers gently cupped upward, the block hovers 2.5 cm above the palm surface with its
		// +Z up along the palm normal and its footprint rotated to the build preview yaw.
		Spec.Hand.HandRot = MakeWrist(FpPalmZArm, FVector(0.10, 0.30, 0.95), 0.0f);
		Spec.Hand.Curl[0] = 10.0f;
		Spec.Hand.Curl[1] = 18.0f;
		Spec.Hand.Curl[2] = 20.0f;
		Spec.Hand.Curl[3] = 22.0f;
		Spec.Hand.Curl[4] = 24.0f;
		Spec.Hand.ThumbOppose = 10.0f;
		const float YawRad = FMath::DegreesToRadians(bGhostBlock ? GhostYawDeg : 0.0f);
		const FVector Edir(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.0);
		const float HalfHeight = static_cast<float>(AppliedHalfExtent.Z);
		const FQuat Tilt = FRotator(-8.0, 0.0, 0.0).Quaternion(); // tip the top slightly toward the viewer
		Spec.GripInPalm = FTransform(Tilt * MakeGripRot(Zp, Edir, false), FVector(0.5, 0.0, 2.0 + HalfHeight + 2.5f));
		break;
	}
	case EExoHeldStyle::SmallItem:
	default:
	{
		// Cupped fingers holding a small object in the palm: the palm faces up toward the camera.
		Spec.Hand.HandRot = MakeWrist(FpPalmZArm, FVector(0.12, 0.60, 0.79), 0.0f);
		Spec.Hand.Curl[0] = 30.0f;
		Spec.Hand.Curl[1] = 44.0f;
		Spec.Hand.Curl[2] = 48.0f;
		Spec.Hand.Curl[3] = 52.0f;
		Spec.Hand.Curl[4] = 56.0f;
		Spec.Hand.ThumbOppose = 24.0f;
		const float HalfHeight = static_cast<float>(AppliedHalfExtent.Z);
		Spec.GripInPalm = FTransform(FRotator(-18.0, 22.0, 6.0).Quaternion(), FVector(1.0, -0.5, 3.6 + HalfHeight * 0.5f));
		break;
	}
	}
	return Spec;
}

UExoCharacterVisuals::FSwingSample UExoCharacterVisuals::SampleActiveSwing(float DeltaSeconds, const TCHAR*& OutLabel, float& OutPickCharge)
{
	AExoPlayerCharacter* C = Owner;
	FSwingSample Result;
	OutLabel = TEXT("rest");
	OutPickCharge = 0.0f;
	if (!C)
	{
		return Result;
	}
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);

	auto Key = [](float T, const FVector& Pos, const FRotator& Rot, const FRotator& Wrist, float Curl)
	{
		FSwingKey K;
		K.T = T;
		K.ArmPos = Pos;
		K.ArmRot = Rot;
		K.WristRot = Wrist;
		K.CurlAdd = Curl;
		return K;
	};
	// Catmull-Rom interpolation over the keys (C1-continuous, no velocity jumps at the keys).
	auto Eval = [](const TArray<FSwingKey>& Keys, float T) -> FSwingSample
	{
		FSwingSample R;
		const int32 N = Keys.Num();
		if (N == 0)
		{
			return R;
		}
		T = FMath::Clamp(T, 0.0f, 1.0f);
		int32 i1 = 0;
		while (i1 < N - 2 && T > Keys[i1 + 1].T)
		{
			++i1;
		}
		const FSwingKey& K0 = Keys[FMath::Max(i1 - 1, 0)];
		const FSwingKey& K1 = Keys[i1];
		const FSwingKey& K2 = Keys[FMath::Min(i1 + 1, N - 1)];
		const FSwingKey& K3 = Keys[FMath::Min(i1 + 2, N - 1)];
		const float u = FMath::Clamp((T - K1.T) / FMath::Max(K2.T - K1.T, 1e-4f), 0.0f, 1.0f);
		auto CR = [u](float P0, float P1, float P2, float P3)
		{
			const float u2 = u * u;
			const float u3 = u2 * u;
			return 0.5f * (2.0f * P1 + (-P0 + P2) * u + (2.0f * P0 - 5.0f * P1 + 4.0f * P2 - P3) * u2 + (-P0 + 3.0f * P1 - 3.0f * P2 + P3) * u3);
		};
		auto CRv = [&CR](const FVector& A, const FVector& B, const FVector& Cc, const FVector& D)
		{
			return FVector(CR(static_cast<float>(A.X), static_cast<float>(B.X), static_cast<float>(Cc.X), static_cast<float>(D.X)),
				CR(static_cast<float>(A.Y), static_cast<float>(B.Y), static_cast<float>(Cc.Y), static_cast<float>(D.Y)),
				CR(static_cast<float>(A.Z), static_cast<float>(B.Z), static_cast<float>(Cc.Z), static_cast<float>(D.Z)));
		};
		auto CRr = [&CR](const FRotator& A, const FRotator& B, const FRotator& Cc, const FRotator& D)
		{
			return FRotator(CR(A.Pitch, B.Pitch, Cc.Pitch, D.Pitch), CR(A.Yaw, B.Yaw, Cc.Yaw, D.Yaw), CR(A.Roll, B.Roll, Cc.Roll, D.Roll));
		};
		R.ArmPos = CRv(K0.ArmPos, K1.ArmPos, K2.ArmPos, K3.ArmPos);
		R.ArmRot = CRr(K0.ArmRot, K1.ArmRot, K2.ArmRot, K3.ArmRot);
		R.WristRot = CRr(K0.WristRot, K1.WristRot, K2.WristRot, K3.WristRot);
		R.CurlAdd = FMath::Max(0.0f, CR(K0.CurlAdd, K1.CurlAdd, K2.CurlAdd, K3.CurlAdd));
		return R;
	};

	// ------------------------------------------------------------------ keyframe tracks (times normalised 0..1)
	// ArmPos: camera-space cm offset of the arm component; ArmRot: camera-space degree offset of the arm component
	// (Pitch + = arm/tool tilts up, Yaw + = swings left, Roll + = tilts right); WristRot: extra wrist rotation in the
	// arm frame; CurlAdd: extra finger curl (grip tightens through the strike).
	// Axe chop (swing progress T = AxeSwingTimer / AxeSwingDuration, 0.52 s; impact at Hit = 0.4615 = AxeHitTime 0.24 s).
	// ArmRot = rotation of the whole arm about the shoulder (camera-space degrees), WristRot = extra wrist snap about
	// the wrist joint (camera-space axes), ArmPos = camera-space cm offset, CurlAdd = extra grip tightening.
	// 0.00 rest → 0.16 lift → 0.30 cocked overhead-right (arm +14°, wrist cocked +18° → tool +32°) → 0.42 fast
	// down-strike with wrist snap → 0.4615 impact (arm −6°, wrist −84° → tool −90°: the head sweeps from overhead
	// down to the lower-centre in front of the player) → 0.52 overshoot / recoil → 0.66 follow-through → 0.84 eased
	// return → 1.0 rest. ArmPos.Z rises through the strike so the hand stays in frame instead of diving below it.
	static const TArray<FSwingKey> AxeKeys = {
		Key(0.00f, FVector(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), 0.0f),
		Key(0.16f, FVector(-1.0, 1.5, 0.5), FRotator(8.0, -3.0, 3.0), FRotator(8.0, 0.0, 3.0), 4.0f),
		Key(0.30f, FVector(-2.0, 3.0, -3.0), FRotator(14.0, -7.0, 6.0), FRotator(18.0, 0.0, 5.0), 10.0f),
		Key(0.38f, FVector(-1.5, 2.0, -2.0), FRotator(11.0, -5.0, 4.0), FRotator(12.0, 0.0, 3.0), 12.0f),
		Key(0.42f, FVector(1.0, -1.0, 3.0), FRotator(2.0, 1.0, -2.0), FRotator(-24.0, 0.0, -8.0), 14.0f),
		Key(0.4615f, FVector(4.0, -3.0, 9.0), FRotator(-6.0, 4.0, -8.0), FRotator(-84.0, 0.0, -22.0), 14.0f),
		Key(0.52f, FVector(4.0, -3.0, 9.0), FRotator(-8.0, 4.0, -9.0), FRotator(-88.0, 0.0, -25.0), 10.0f),
		Key(0.66f, FVector(2.5, -2.0, 5.0), FRotator(-5.0, 2.0, -5.0), FRotator(-42.0, 0.0, -10.0), 6.0f),
		Key(0.84f, FVector(1.0, -0.7, 1.5), FRotator(-2.0, 1.0, -2.0), FRotator(-12.0, 0.0, -3.0), 2.0f),
		Key(1.00f, FVector(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), 0.0f),
	};
	// Mallet taps: short raised tap, wrist-led impact at 0.4615 (tool −55°), small bounce, recover.
	static const TArray<FSwingKey> MalletKeys = {
		Key(0.00f, FVector(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), 0.0f),
		Key(0.18f, FVector(-1.0, 1.0, 0.0), FRotator(6.0, -2.0, 2.0), FRotator(8.0, 0.0, 3.0), 4.0f),
		Key(0.34f, FVector(-2.0, 2.0, -2.0), FRotator(11.0, -5.0, 4.0), FRotator(16.0, 0.0, 4.0), 8.0f),
		Key(0.41f, FVector(1.0, -1.0, 0.0), FRotator(0.0, 1.0, -1.0), FRotator(-8.0, 0.0, -3.0), 10.0f),
		Key(0.4615f, FVector(3.0, -2.0, 2.0), FRotator(-13.0, 3.0, -6.0), FRotator(-42.0, 0.0, -10.0), 12.0f),
		Key(0.53f, FVector(3.0, -2.0, 2.0), FRotator(-15.0, 3.0, -7.0), FRotator(-46.0, 0.0, -11.0), 8.0f),
		Key(0.68f, FVector(2.0, -1.0, 0.5), FRotator(-8.0, 2.0, -3.0), FRotator(-18.0, 0.0, -4.0), 4.0f),
		Key(1.00f, FVector(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), 0.0f),
	};
	// Pickaxe swung in axe mode: overhead pick swing, impact at 0.4615 (tool −92°).
	static const TArray<FSwingKey> PickSwingKeys = {
		Key(0.00f, FVector(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), 0.0f),
		Key(0.17f, FVector(-1.5, 2.0, 0.0), FRotator(5.0, -4.0, 4.0), FRotator(6.0, 0.0, 3.0), 5.0f),
		Key(0.30f, FVector(-3.0, 4.0, -6.0), FRotator(7.0, -8.0, 7.0), FRotator(10.0, 0.0, 5.0), 9.0f),
		Key(0.41f, FVector(1.0, -1.0, 3.0), FRotator(2.0, 1.0, -2.0), FRotator(-24.0, 0.0, -8.0), 12.0f),
		Key(0.4615f, FVector(4.0, -3.0, 8.0), FRotator(-7.0, 4.0, -8.0), FRotator(-85.0, 0.0, -20.0), 14.0f),
		Key(0.53f, FVector(4.0, -3.0, 8.0), FRotator(-8.0, 4.0, -9.0), FRotator(-82.0, 0.0, -22.0), 10.0f),
		Key(0.70f, FVector(2.5, -2.0, 4.0), FRotator(-4.0, 2.0, -4.0), FRotator(-36.0, 0.0, -8.0), 5.0f),
		Key(1.00f, FVector(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), FRotator(0.0, 0.0, 0.0), 0.0f),
	};
	// Pickaxe mining down-strike (0.42 s, driven by PickStrikeTimer): starts at the raised pose, sharp strike to the
	// aimed ground point with a wrist flick (impact at T=0.215 ≈ 0.09 s after MiningProgress crosses 0.92 → the dig
	// fires at / right after impact), recoil bounce, and back up to the raised pose so repeat cycles chain smoothly.
	static const TArray<FSwingKey> PickStrikeKeys = {
		Key(0.00f, FVector(-3.0, 4.0, -6.0), FRotator(6.0, -8.0, 7.0), FRotator(10.0, 0.0, 5.0), 8.0f),
		Key(0.14f, FVector(0.0, -1.0, 2.0), FRotator(2.0, 0.0, -1.0), FRotator(-22.0, 0.0, -6.0), 12.0f),
		Key(0.215f, FVector(4.0, -3.0, 8.0), FRotator(-7.0, 4.0, -8.0), FRotator(-86.0, 0.0, -20.0), 14.0f),
		Key(0.36f, FVector(4.0, -3.0, 7.0), FRotator(-4.0, 4.0, -6.0), FRotator(-58.0, 0.0, -12.0), 10.0f),
		Key(0.62f, FVector(1.0, -1.0, 1.0), FRotator(-1.0, 0.0, -1.0), FRotator(-12.0, 0.0, -3.0), 8.0f),
		Key(1.00f, FVector(-3.0, 4.0, -6.0), FRotator(6.0, -8.0, 7.0), FRotator(10.0, 0.0, 5.0), 8.0f),
	};
	static const FSwingKey PickChargeKey = Key(0.0f, FVector(-3.0, 4.0, -6.0), FRotator(6.0, -8.0, 7.0), FRotator(10.0, 0.0, 5.0), 8.0f);

	// ------------------------------------------------------------------ QA override: freeze on a track frame
	const FString QAPoseStr = CVarExoCharQAPose.GetValueOnGameThread().TrimStartAndEnd();
	if (!QAPoseStr.IsEmpty())
	{
		FString TrackName, PhaseStr;
		if (QAPoseStr.Split(TEXT(":"), &TrackName, &PhaseStr))
		{
			const float Phase = FCString::Atof(*PhaseStr);
			TrackName = TrackName.ToLower();
			OutLabel = TEXT("qa_pose");
			if (TrackName == TEXT("axe"))
			{
				return Eval(AxeKeys, Phase);
			}
			if (TrackName == TEXT("mallet"))
			{
				return Eval(MalletKeys, Phase);
			}
			if (TrackName == TEXT("pickswing"))
			{
				return Eval(PickSwingKeys, Phase);
			}
			if (TrackName == TEXT("pickstrike"))
			{
				return Eval(PickStrikeKeys, Phase);
			}
			if (TrackName == TEXT("pickcharge"))
			{
				Result.ArmPos = PickChargeKey.ArmPos;
				Result.ArmRot = PickChargeKey.ArmRot;
				Result.WristRot = PickChargeKey.WristRot;
				Result.CurlAdd = PickChargeKey.CurlAdd;
				return Result;
			}
		}
		return Result;
	}

	const bool bToolHeld = (AppliedStyle == EExoHeldStyle::ToolGrip);
	const bool bIsPickaxe = (HeldItemId == FName(TEXT("tool_pickaxe")));
	const bool bPickMining = bToolHeld && bIsPickaxe && !C->bAxeMode;
	AExoPlayerController* PC = C ? C->GetExoController() : nullptr;
	UExoBuildComponent* Build = PC ? PC->GetBuildSystem() : nullptr;
	const bool bInBuildMode = Build && Build->IsInBuildMode();
	const bool bMining = !C->bAxeMode && C->bMiningHeld && C->bTargetMineable;

	// ---------------------------------------------------------------- pickaxe mining: charge pose + down-strike
	if (bPickMining)
	{
		if (bMining)
		{
			// Start the down-strike slightly before the dig completes (MiningProgress crosses 0.92) so the pick lands
			// on the target at the moment ToolKick fires (MiningProgress reaching 1 on the next frames).
			if (PickStrikeTimer < 0.0f && C->MiningProgress >= 0.92f)
			{
				PickStrikeTimer = 0.0f;
				UE_LOG(LogExoWorld, Log, TEXT("[ExoChar] pickaxe strike start (MiningProgress=%.2f)"), C->MiningProgress);
			}
			if (PickStrikeTimer >= 0.0f)
			{
				PickStrikeTimer += Dt;
				const float T = PickStrikeTimer / PickStrikeDuration;
				if (T >= 1.0f)
				{
					PickStrikeTimer = -1.0f;
				}
				else
				{
					Result = Eval(PickStrikeKeys, T);
					OutLabel = TEXT("pick_strike");
					return Result;
				}
			}
			OutLabel = TEXT("pick_charge");
			OutPickCharge = 1.0f;
			return Result;
		}
		// not mining: release any pending strike/charge (the caller smooths back to rest)
		PickStrikeTimer = -1.0f;
		return Result;
	}
	PickStrikeTimer = -1.0f;

	if (!bToolHeld || bInBuildMode)
	{
		return Result;
	}

	// ---------------------------------------------------------------- mouse-swing envelope (axe / mallet / tools swung in axe mode)
	if (C->bAxeSwinging)
	{
		const float Duration = FMath::Max(C->AxeSwingDuration, 0.05f);
		const float T = FMath::Clamp(C->AxeSwingTimer / Duration, 0.0f, 1.0f);
		if (AppliedAxe)
		{
			Result = Eval(AxeKeys, T);
			OutLabel = TEXT("axe_chop");
		}
		else if (bIsPickaxe)
		{
			Result = Eval(PickSwingKeys, T);
			OutLabel = TEXT("pick_swing");
		}
		else
		{
			const float A = AppliedDrill ? 0.55f : 1.0f;
			Result = Eval(MalletKeys, T);
			Result.ArmPos *= A;
			Result.ArmRot *= A;
			Result.WristRot *= A;
			OutLabel = AppliedDrill ? TEXT("drill_swing") : TEXT("mallet_tap");
		}
		return Result;
	}

	// ---------------------------------------------------------------- drills while mining: sustained push + recoil pulses
	if (bMining && AppliedDrill)
	{
		OutLabel = TEXT("drill");
		return Result;
	}
	return Result;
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
	AppliedHalfExtent = FVector::ZeroVector;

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
		AppliedHalfExtent = Bounds.BoxExtent * Scale;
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

void UExoCharacterVisuals::UpdateHeldVisual(float DeltaSeconds)
{
	AExoPlayerCharacter* C = Owner;
	UStaticMeshComponent* Tool = C ? C->ToolMesh.Get() : nullptr;
	UExoFpArmComponent* Arm = C ? Cast<UExoFpArmComponent>(C->GetFpArmSkeletal()) : nullptr;
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	if (!C || !Tool)
	{
		return;
	}

	// Selection may change any frame (hotbar key, build mode enter/exit, block pinned, preview rotation).
	ResolveHeld();

	const bool bDebugTP = CVarExoCharDebugThirdPerson.GetValueOnGameThread() != 0;
	const bool bUseFpArm = bFpArmReady && Arm != nullptr && CVarExoCharNoFpArm.GetValueOnGameThread() == 0;
	const bool bShowArmSkel = bUseFpArm && !bDebugTP;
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

	// ------------------------------------------------------------------ motion sources: swing track / mining / drills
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
		// Drills: high-frequency barrel chatter + a backward recoil pulse every time a dig lands (ToolKick).
		const float Fast = Time * 71.0f + C->ToolIndex;
		JitterX += FMath::Sin(Fast) * 1.3f * Activity - C->ToolKick * 4.5f;
		JitterY += FMath::Sin(Fast * 1.7f) * 0.6f * Activity;
		JitterPitch += FMath::Sin(Fast * 2.3f) * 1.5f * Activity + C->ToolKick * 3.0f;
		JitterRoll += FMath::Sin(Fast * 1.3f + 0.4f) * 1.1f * Activity;
	}

	// ---- sampled swing track + smoothing (no snapping when a swing is interrupted / released)
	const TCHAR* TrackLabel = TEXT("rest");
	float PickChargeTarget = 0.0f;
	FSwingSample Target = bToolStyle ? SampleActiveSwing(Dt, TrackLabel, PickChargeTarget) : FSwingSample();
	SwingLabel = bToolStyle ? TrackLabel : TEXT("rest");
	if (PickChargeTarget > 0.0f)
	{
		// Pickaxe raised / charging pose (poised over the shoulder while the dig charges).
		Target.ArmPos += FVector(-3.0, 4.0, -6.0) * PickChargeTarget;
		Target.ArmRot += FRotator(6.0, -8.0, 7.0) * PickChargeTarget;
		Target.WristRot += FRotator(10.0, 0.0, 5.0) * PickChargeTarget;
		Target.CurlAdd += 8.0f * PickChargeTarget;
	}
	const float SmoothRate = 26.0f;
	SmoothArmPos = FMath::VInterpTo(SmoothArmPos, Target.ArmPos, Dt, SmoothRate);
	SmoothArmRot = FMath::RInterpTo(SmoothArmRot, Target.ArmRot, Dt, SmoothRate);
	SmoothWristRot = FMath::RInterpTo(SmoothWristRot, Target.WristRot, Dt, SmoothRate);
	SmoothCurlAdd = FMath::FInterpTo(SmoothCurlAdd, Target.CurlAdd, Dt, SmoothRate);
	SmoothPickCharge = FMath::FInterpTo(SmoothPickCharge, PickChargeTarget, Dt, 9.0f);

	// ---- secondary motion: arm bob / breathing, tool jitter, item sway
	FVector ArmDeltaLoc = SmoothArmPos;
	FRotator ArmDeltaRot = SmoothArmRot;
	FVector ItemRotAdd = FVector::ZeroVector; // palm-frame item rotation add (pitch, yaw, roll)
	ArmDeltaLoc.Y += BobY * 0.8f;
	ArmDeltaLoc.Z += BobZ * 0.8f + FMath::Sin(Time * 1.6f) * 0.35f;
	ArmDeltaRot.Pitch += FMath::Sin(Time * 1.25f) * 0.55f;
	if (bToolStyle)
	{
		if (bMining)
		{
			// mining vibration on top of the pickaxe tracks (weak during the charge pose, stronger for drills)
			const float W = AppliedDrill ? 0.7f : (FCString::Stricmp(SwingLabel, TEXT("pick_strike")) == 0 ? 0.3f : 0.75f);
			ArmDeltaLoc.X += JitterX * W;
			ArmDeltaLoc.Y += JitterY * W;
			ArmDeltaLoc.Z += JitterZ * W;
			ArmDeltaRot.Pitch += JitterPitch * W;
			ArmDeltaRot.Roll += JitterRoll * W;
		}
		ArmDeltaRot.Roll += Sway * 0.8f;
	}
	else
	{
		// Blocks / small items: the arm holds steadier; the item dips on dig/swing kick and sways gently.
		ArmDeltaLoc.X += -C->ToolKick * 1.0f;
		ArmDeltaLoc.Z += -C->ToolKick * 0.8f;
		ArmDeltaRot.Pitch += C->ToolKick * 2.5f;
		ItemRotAdd.X += C->ToolKick * 5.0f + Sway * 1.2f;
		ItemRotAdd.Y += Sway2 * 1.6f;
		ItemRotAdd.Z += Sway * 1.0f;
	}

	// ------------------------------------------------------------------ hand pose for the held category
	const float GhostYaw = (AppliedGhostTint && AppliedStyle == EExoHeldStyle::Block) ? AppliedGhostYaw : 0.0f;
	FHeldHandSpec Spec;
	if (AppliedStyle == EExoHeldStyle::None)
	{
		// Empty hand: relaxed, slightly curled fingers.
		Spec = FHeldHandSpec();
		Spec.Hand.HandRot = FRotator(4.0, 0.0, 6.0);
		Spec.Hand.Curl[0] = 12.0f;
		Spec.Hand.Curl[1] = 22.0f;
		Spec.Hand.Curl[2] = 26.0f;
		Spec.Hand.Curl[3] = 28.0f;
		Spec.Hand.Curl[4] = 30.0f;
		Spec.Hand.ThumbOppose = 8.0f;
		HandPoseLabel = TEXT("empty");
	}
	else
	{
		Spec = GetHeldHandSpec(AppliedStyle, AppliedAxe, AppliedDrill, AppliedGhostTint, GhostYaw);
		HandPoseLabel = (AppliedStyle == EExoHeldStyle::ToolGrip) ? TEXT("grip") : (AppliedStyle == EExoHeldStyle::Block ? TEXT("palm") : TEXT("small"));
	}
	// swing wrist snap + grip tightening on top of the base hand pose (extra wrist rotation composed in arm-frame axes)
	// wrist deltas are authored in camera-space axes; convert to the arm frame used by the hand pose
	const FQuat WristCam = FRotator(SmoothWristRot.Pitch, SmoothWristRot.Yaw, SmoothWristRot.Roll).Quaternion();
	const FQuat ExtraWrist = FpArmToCam.Inverse() * WristCam * FpArmToCam;
	for (int32 g = 0; g < 5; ++g)
	{
		Spec.Hand.Curl[g] += SmoothCurlAdd * (g == 0 ? 0.5f : 1.0f);
	}

	// ------------------------------------------------------------------ apply arm transform + finger pose
	// The swing rotation is applied about the SHOULDER joint (upperarm_r), not about the mesh origin (the root sits
	// ~1.2 m behind the camera), so the arm arcs naturally around the shoulder and the sleeve stays in place.
	if (bUseFpArm)
	{
		const FQuat QDelta = ArmDeltaRot.Quaternion();
		FpArmCurrentRot = (QDelta * ArmRestRotation.Quaternion()).Rotator();
		FpArmCurrentLoc = FpShoulderCam + QDelta.RotateVector(ArmRestLocation - FpShoulderCam) + ArmDeltaLoc;
		Arm->SetRelativeLocationAndRotation(FpArmCurrentLoc, FpArmCurrentRot);
		Spec.Hand.ExtraWristRot = ExtraWrist;
		Arm->SetFingerPose(Spec.Hand);
	}

	if (!bShowItem)
	{
		return;
	}

	// ------------------------------------------------------------------ attach the held mesh to the palm frame
	const float Scale = AppliedBaseScale.X;
	if (bUseFpArm)
	{
		// PalmWorld = arm world × current palm frame (palm frame already includes the wrist rotation of Spec.Hand).
		const FTransform ArmWorld = Arm->GetComponentTransform();
		const FTransform PalmWorld = Arm->GetPalmFrameCS() * ArmWorld;
		FTransform Grip = Spec.GripInPalm;
		if (AppliedStyle != EExoHeldStyle::ToolGrip)
		{
			// item sway / kick dip in the item's own frame
			Grip.SetRotation(Grip.GetRotation() * FRotator(ItemRotAdd.X, ItemRotAdd.Y, ItemRotAdd.Z).Quaternion());
		}
		const FTransform GripWorld = Grip * PalmWorld;
		const FVector BoundsOffset = GripWorld.GetRotation().RotateVector(AppliedBoundsOffset);
		Tool->SetWorldLocationAndRotation(GripWorld.GetLocation() - BoundsOffset, GripWorld.GetRotation());
		Tool->SetWorldScale3D(FVector(Scale, Scale, Scale));
		return;
	}

	// ----- fallback (FP arm asset missing or Exo.Char.NoFpArm 1): camera-space rest poses on the ToolMesh component.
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
	FVector Location = RestLoc + ArmDeltaLoc - FVector(C->ToolKick * 3.0f, 0.0f, C->ToolKick * 2.4f);
	Location.Y += BobY;
	Location.Z += BobZ;
	FRotator Rotation = RestRot + ArmDeltaRot + FRotator(C->ToolKick * 8.0f, ItemRotAdd.Y + GhostYaw, Sway * 1.0f);
	if (AppliedStyle == EExoHeldStyle::ToolGrip)
	{
		// static hand fallback: camera-space swing envelope on top of the sampled track
		float S = 0.0f;
		if (C->bAxeSwinging)
		{
			const float Duration = FMath::Max(C->AxeSwingDuration, 0.05f);
			const float P = FMath::Clamp(C->AxeSwingTimer / Duration, 0.0f, 1.0f);
			const float HitFrac = FMath::Clamp(C->AxeHitTime / Duration, 0.15f, 0.85f);
			if (P < HitFrac)
			{
				S = -FMath::SmoothStep(0.0f, 1.0f, P / HitFrac);
			}
			else
			{
				const float Q = (P - HitFrac) / (1.0f - HitFrac);
				S = Q < 0.42f ? FMath::Lerp(-1.0f, 1.0f, FMath::SmoothStep(0.0f, 1.0f, Q / 0.42f)) : FMath::Lerp(1.0f, 0.0f, FMath::SmoothStep(0.0f, 1.0f, (Q - 0.42f) / 0.58f));
			}
		}
		Location += FVector(S * 8.0f, S * 3.5f, -FMath::Abs(S) * 6.0f);
		Rotation += FRotator(S * 46.0f, -S * 9.0f, -S * 22.0f);
	}
	else
	{
		Location -= Rotation.RotateVector(AppliedBoundsOffset);
	}
	Tool->SetRelativeLocationAndRotation(Location, Rotation);
	Tool->SetRelativeScale3D(FVector(Scale, Scale, Scale));
}
