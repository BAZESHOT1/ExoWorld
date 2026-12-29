// ExoWorld Stage 5.5 (Agent AUDIO) - pooled local-player construction & tree SFX + helpers.
#include "Audio/ExoGameAudioSubsystem.h"

#include "Components/AudioComponent.h"
#include "Components/SceneComponent.h"
#include "Construction/ExoBlockRegistry.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundWave.h"
#include "Water/ExoWaterAudio.h"

DEFINE_LOG_CATEGORY(LogExoAudio);

// ===========================================================================
// Pure helpers + event tables
// ===========================================================================

namespace
{
	struct FExoAudioEventParams
	{
		float Volume = 0.6f;
		float PitchJitter = 0.08f;
		float MinInterval = 0.05f;
	};

	const TCHAR* GConFolder = TEXT("/Game/Audio/Construction");
	const TCHAR* GTreeFolder = TEXT("/Game/Audio/Trees");

	const TMap<FName, FExoAudioEventParams>& GetEventParams()
	{
		static const TMap<FName, FExoAudioEventParams> Map = {
			// ---- construction: mallet hit (material x stage) ----
			{ FName(TEXT("Con.Hit.Wood.Frame")),    { 0.60f, 0.07f, 0.045f } },
			{ FName(TEXT("Con.Hit.Wood.Partial")),  { 0.72f, 0.07f, 0.045f } },
			{ FName(TEXT("Con.Hit.Wood.Final")),    { 0.86f, 0.06f, 0.045f } },
			{ FName(TEXT("Con.Hit.Stone.Frame")),   { 0.64f, 0.07f, 0.045f } },
			{ FName(TEXT("Con.Hit.Stone.Partial")), { 0.76f, 0.07f, 0.045f } },
			{ FName(TEXT("Con.Hit.Stone.Final")),   { 0.90f, 0.06f, 0.045f } },
			{ FName(TEXT("Con.Hit.Metal.Frame")),   { 0.58f, 0.07f, 0.045f } },
			{ FName(TEXT("Con.Hit.Metal.Partial")), { 0.68f, 0.07f, 0.045f } },
			{ FName(TEXT("Con.Hit.Metal.Final")),   { 0.80f, 0.06f, 0.045f } },
			// ---- construction: dismantle / break ----
			{ FName(TEXT("Con.Break.Wood")),  { 0.86f, 0.06f, 0.10f } },
			{ FName(TEXT("Con.Break.Stone")), { 0.88f, 0.06f, 0.10f } },
			{ FName(TEXT("Con.Break.Metal")), { 0.82f, 0.06f, 0.10f } },
			// ---- construction: frame placement ----
			{ FName(TEXT("Con.Place.Wood")),  { 0.60f, 0.07f, 0.05f } },
			{ FName(TEXT("Con.Place.Stone")), { 0.62f, 0.07f, 0.05f } },
			{ FName(TEXT("Con.Place.Metal")), { 0.58f, 0.07f, 0.05f } },
			// ---- construction: mallet swing whoosh ----
			{ FName(TEXT("Con.Swing")), { 0.26f, 0.08f, 0.08f } },
			// ---- trees / shrubs ----
			{ FName(TEXT("Tree.Chop")),      { 0.64f, 0.10f, 0.035f } },
			{ FName(TEXT("Tree.ChopBreak")), { 0.76f, 0.08f, 0.06f } },
			{ FName(TEXT("Tree.Creak")),     { 0.56f, 0.07f, 0.25f } },
			{ FName(TEXT("Tree.Fall")),      { 0.62f, 0.07f, 0.30f } },
			{ FName(TEXT("Tree.Impact")),    { 0.84f, 0.07f, 0.15f } },
			{ FName(TEXT("Tree.Shrub")),     { 0.56f, 0.10f, 0.04f } },
		};
		return Map;
	}

	const FExoAudioEventParams* FindEventParams(FName Key)
	{
		return GetEventParams().Find(Key);
	}

	/** Asset folder / base name / variant count / pool kind for an event key. */
	bool ResolveEventSpec(FName Key, FString& OutFolder, FString& OutBaseName, int32& OutNumVariants, EExoAudioPoolKind& OutKind)
	{
		const FString K = Key.ToString();
		OutFolder = GConFolder;
		OutKind = EExoAudioPoolKind::Action;
		if (K == TEXT("Con.Swing"))
		{
			OutBaseName = TEXT("S_Con_Swing");
			OutNumVariants = 2;
			return true;
		}
		if (K.StartsWith(TEXT("Con.Hit.")))
		{
			// Con.Hit.<Material>.<Stage>
			FString Rest = K.RightChop(8);
			FString Mat, Stage;
			if (!Rest.Split(TEXT("."), &Mat, &Stage))
			{
				return false;
			}
			OutBaseName = FString::Printf(TEXT("S_Con_Hit_%s_%s"), *Mat, *Stage);
			OutNumVariants = 3;
			return true;
		}
		if (K.StartsWith(TEXT("Con.Break.")))
		{
			OutBaseName = FString::Printf(TEXT("S_Con_Break_%s"), *K.RightChop(10));
			OutNumVariants = 3;
			return true;
		}
		if (K.StartsWith(TEXT("Con.Place.")))
		{
			OutBaseName = FString::Printf(TEXT("S_Con_Place_%s"), *K.RightChop(10));
			OutNumVariants = 3;
			return true;
		}
		OutFolder = GTreeFolder;
		OutKind = EExoAudioPoolKind::World;
		if (K == TEXT("Tree.Chop"))      { OutBaseName = TEXT("S_TreeChop"); OutNumVariants = 5; return true; }
		if (K == TEXT("Tree.ChopBreak")) { OutBaseName = TEXT("S_TreeChopBreak"); OutNumVariants = 3; return true; }
		if (K == TEXT("Tree.Creak"))     { OutBaseName = TEXT("S_TreeCreak"); OutNumVariants = 3; return true; }
		if (K == TEXT("Tree.Fall"))      { OutBaseName = TEXT("S_TreeFall"); OutNumVariants = 3; return true; }
		if (K == TEXT("Tree.Impact"))    { OutBaseName = TEXT("S_TreeImpact"); OutNumVariants = 3; return true; }
		if (K == TEXT("Tree.Shrub"))     { OutBaseName = TEXT("S_ShrubSnap"); OutNumVariants = 3; return true; }
		return false;
	}
}

namespace ExoAudio
{
	const TCHAR* MaterialName(EExoAudioMaterial Material)
	{
		switch (Material)
		{
		case EExoAudioMaterial::Stone: return TEXT("Stone");
		case EExoAudioMaterial::Metal: return TEXT("Metal");
		default: return TEXT("Wood");
		}
	}

	const TCHAR* HitStageName(EExoAudioHitStage Stage)
	{
		switch (Stage)
		{
		case EExoAudioHitStage::Frame: return TEXT("Frame");
		case EExoAudioHitStage::Final: return TEXT("Final");
		default: return TEXT("Partial");
		}
	}

	EExoAudioMaterial ClassifyBlock(FName BlockId, EExoBlockCategory Category, EExoBlockFamily Family)
	{
		const FString Id = BlockId.ToString().ToLower();
		if (Id.StartsWith(TEXT("wood_")) || Id == TEXT("frame"))
		{
			return EExoAudioMaterial::Wood;
		}
		if (Id.StartsWith(TEXT("stone_")))
		{
			return EExoAudioMaterial::Stone;
		}
		if (Id.StartsWith(TEXT("iron_")) || Id.StartsWith(TEXT("metal_")) || Id.StartsWith(TEXT("steel_")))
		{
			return EExoAudioMaterial::Metal;
		}
		// Functional devices (pipes, containers, batteries, solar, refiner, assemblers, wind turbine, base panel,
		// pilot seat) -> metal / device family.
		switch (Family)
		{
		case EExoBlockFamily::Pipe:
		case EExoBlockFamily::Container:
		case EExoBlockFamily::Battery:
		case EExoBlockFamily::Solar:
		case EExoBlockFamily::Refiner:
		case EExoBlockFamily::Assembler:
		case EExoBlockFamily::AssemblerAdvanced:
		case EExoBlockFamily::WindTurbine:
		case EExoBlockFamily::BasePanel:
		case EExoBlockFamily::PilotSeat:
			return EExoAudioMaterial::Metal;
		default:
			break;
		}
		if (Category == EExoBlockCategory::Storage || Category == EExoBlockCategory::Production
			|| Category == EExoBlockCategory::Energy || Category == EExoBlockCategory::Control)
		{
			return EExoAudioMaterial::Metal;
		}
		// Remaining construction shapes (block/wall/floor/ceiling/corner/stairs/slope without a stone_/iron_ prefix):
		if (Id.Contains(TEXT("stone")))
		{
			return EExoAudioMaterial::Stone;
		}
		if (Id.Contains(TEXT("iron")) || Id.Contains(TEXT("metal")))
		{
			return EExoAudioMaterial::Metal;
		}
		return EExoAudioMaterial::Wood;
	}

	EExoAudioMaterial ClassifyBlock(const FExoBlockDef* Def)
	{
		if (!Def)
		{
			return EExoAudioMaterial::Wood;
		}
		return ClassifyBlock(Def->Id, Def->Category, Def->Family);
	}

	EExoAudioHitStage ComputeHitStage(int32 ProgressBefore, int32 ProgressAfter)
	{
		const int32 Before = FMath::Clamp(ProgressBefore, 0, 99);
		const int32 After = FMath::Clamp(ProgressAfter < 0 ? Before + 25 : ProgressAfter, 0, 100);
		if (After <= 25)
		{
			return EExoAudioHitStage::Frame;
		}
		if (After >= 100)
		{
			return EExoAudioHitStage::Final;
		}
		return EExoAudioHitStage::Partial;
	}

	float MinIntervalForEventKey(FName EventKey)
	{
		const FExoAudioEventParams* P = FindEventParams(EventKey);
		return P ? P->MinInterval : 0.0f;
	}

	float PitchJitterForEventKey(FName EventKey)
	{
		const FExoAudioEventParams* P = FindEventParams(EventKey);
		return P ? P->PitchJitter : 0.0f;
	}

	float BaseVolumeForEventKey(FName EventKey)
	{
		const FExoAudioEventParams* P = FindEventParams(EventKey);
		return P ? P->Volume : 0.0f;
	}

	bool PlayConstructionEvent(const UObject* WorldContextObject, FName Event, const FVector& Location,
		FName BlockDefId, int32 ProgressBefore, float Strength)
	{
		UExoGameAudioSubsystem* Audio = UExoGameAudioSubsystem::Get(WorldContextObject);
		if (!Audio)
		{
			return false;
		}
		return Audio->PlayConstructionEvent(Event, Location, BlockDefId, ProgressBefore, Strength);
	}

	bool PlayTreeEvent(const UObject* WorldContextObject, FName Event, const FVector& Location, float Strength)
	{
		UExoGameAudioSubsystem* Audio = UExoGameAudioSubsystem::Get(WorldContextObject);
		if (!Audio)
		{
			return false;
		}
		return Audio->PlayTreeEvent(Event, Location, Strength);
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bCond, const FString& Label)
		{
			(bCond ? OutPass : OutFail).Add(Label);
		};

		// ---- material classification ----
		const bool bMat =
			ClassifyBlock(TEXT("wood_block"), EExoBlockCategory::Construction, EExoBlockFamily::Block) == EExoAudioMaterial::Wood
			&& ClassifyBlock(TEXT("wood_wall"), EExoBlockCategory::Construction, EExoBlockFamily::Wall) == EExoAudioMaterial::Wood
			&& ClassifyBlock(TEXT("frame"), EExoBlockCategory::Construction, EExoBlockFamily::Frame) == EExoAudioMaterial::Wood
			&& ClassifyBlock(TEXT("stone_block"), EExoBlockCategory::Construction, EExoBlockFamily::Block) == EExoAudioMaterial::Stone
			&& ClassifyBlock(TEXT("stone_stairs"), EExoBlockCategory::Construction, EExoBlockFamily::Stairs) == EExoAudioMaterial::Stone
			&& ClassifyBlock(TEXT("iron_sheathing"), EExoBlockCategory::Construction, EExoBlockFamily::Block) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("iron_frame"), EExoBlockCategory::Construction, EExoBlockFamily::Frame) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("conveyor"), EExoBlockCategory::Storage, EExoBlockFamily::Pipe) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("container"), EExoBlockCategory::Storage, EExoBlockFamily::Container) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("battery_large"), EExoBlockCategory::Energy, EExoBlockFamily::Battery) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("solar_panel"), EExoBlockCategory::Energy, EExoBlockFamily::Solar) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("refiner"), EExoBlockCategory::Production, EExoBlockFamily::Refiner) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("assembler"), EExoBlockCategory::Production, EExoBlockFamily::Assembler) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("assembler_advanced"), EExoBlockCategory::Production, EExoBlockFamily::AssemblerAdvanced) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("wind_turbine"), EExoBlockCategory::Energy, EExoBlockFamily::WindTurbine) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("base_panel"), EExoBlockCategory::Control, EExoBlockFamily::BasePanel) == EExoAudioMaterial::Metal
			&& ClassifyBlock(TEXT("pilot_seat"), EExoBlockCategory::Control, EExoBlockFamily::PilotSeat) == EExoAudioMaterial::Metal
			&& ClassifyBlock(static_cast<const FExoBlockDef*>(nullptr)) == EExoAudioMaterial::Wood;
		Check(bMat, TEXT("Stage 5.5 audio: block material classification wood_*/frame -> Wood, stone_* -> Stone, iron_*/pipes/containers/batteries/machines -> Metal"));

		// ---- hit stage from progress ----
		const bool bStages =
			ComputeHitStage(0, 25) == EExoAudioHitStage::Frame
			&& ComputeHitStage(0, -1) == EExoAudioHitStage::Frame
			&& ComputeHitStage(25, 50) == EExoAudioHitStage::Partial
			&& ComputeHitStage(50, 75) == EExoAudioHitStage::Partial
			&& ComputeHitStage(25, -1) == EExoAudioHitStage::Partial
			&& ComputeHitStage(75, 100) == EExoAudioHitStage::Final
			&& ComputeHitStage(75, -1) == EExoAudioHitStage::Final
			&& ComputeHitStage(100, 100) == EExoAudioHitStage::Final;
		Check(bStages, TEXT("Stage 5.5 audio: mallet hit stage 0->25 Frame (hollow rattle), 25->50/50->75 Partial (firm + debris), 75->100 Final (clunk + completion tick)"));

		// ---- event parameter table + asset naming ----
		const FName HitKey(TEXT("Con.Hit.Wood.Final"));
		const FName BreakKey(TEXT("Con.Break.Stone"));
		const FName ChopKey(TEXT("Tree.Chop"));
		const bool bParams =
			BaseVolumeForEventKey(HitKey) > BaseVolumeForEventKey(FName(TEXT("Con.Hit.Wood.Partial")))
			&& BaseVolumeForEventKey(FName(TEXT("Con.Hit.Wood.Partial"))) > BaseVolumeForEventKey(FName(TEXT("Con.Hit.Wood.Frame")))
			&& BaseVolumeForEventKey(HitKey) <= 1.0f
			&& MinIntervalForEventKey(HitKey) > 0.0f && MinIntervalForEventKey(ChopKey) > 0.0f
			&& MinIntervalForEventKey(BreakKey) > MinIntervalForEventKey(HitKey)
			&& PitchJitterForEventKey(ChopKey) >= 0.08f && PitchJitterForEventKey(ChopKey) <= 0.12f
			&& PitchJitterForEventKey(HitKey) >= 0.05f
			&& FMath::IsNearlyEqual(MinIntervalForEventKey(FName(TEXT("Unknown.Key"))), 0.0f);
		Check(bParams, TEXT("Stage 5.5 audio: event table - hit volume rises Frame<Partial<Final (<=1.0), min retrigger interval set, chop pitch jitter 8-12%, unknown keys ignored"));

		FString Folder, Base;
		int32 Variants = 0;
		EExoAudioPoolKind Kind = EExoAudioPoolKind::Action;
		const bool bSpec1 = ResolveEventSpec(HitKey, Folder, Base, Variants, Kind)
			&& Folder == TEXT("/Game/Audio/Construction") && Base == TEXT("S_Con_Hit_Wood_Final") && Variants == 3 && Kind == EExoAudioPoolKind::Action;
		const bool bSpec2 = ResolveEventSpec(BreakKey, Folder, Base, Variants, Kind)
			&& Base == TEXT("S_Con_Break_Stone") && Variants == 3;
		const bool bSpec3 = ResolveEventSpec(FName(TEXT("Con.Swing")), Folder, Base, Variants, Kind)
			&& Base == TEXT("S_Con_Swing") && Variants == 2;
		const bool bSpec4 = ResolveEventSpec(ChopKey, Folder, Base, Variants, Kind)
			&& Folder == TEXT("/Game/Audio/Trees") && Base == TEXT("S_TreeChop") && Variants == 5 && Kind == EExoAudioPoolKind::World;
		const bool bSpec5 = ResolveEventSpec(FName(TEXT("Tree.Impact")), Folder, Base, Variants, Kind)
			&& Folder == TEXT("/Game/Audio/Trees") && Base == TEXT("S_TreeImpact") && Variants == 3;
		const bool bSpec6 = !ResolveEventSpec(FName(TEXT("Bogus")), Folder, Base, Variants, Kind);
		Check(bSpec1 && bSpec2 && bSpec3 && bSpec4 && bSpec5 && bSpec6,
			TEXT("Stage 5.5 audio: event -> asset naming (5 tree chop variants, 3 break/impact variants, 2 swing variants; construction in /Game/Audio/Construction, trees in /Game/Audio/Trees)"));

		const bool bAtten = UExoGameAudioSubsystem::WorldFalloffCm >= 4000.0f && UExoGameAudioSubsystem::WorldFalloffCm <= 6000.0f
			&& UExoGameAudioSubsystem::ActionFalloffCm >= 2500.0f && UExoGameAudioSubsystem::ActionFalloffCm <= 4500.0f
			&& UExoGameAudioSubsystem::WorldInnerCm < UExoGameAudioSubsystem::WorldFalloffCm
			&& UExoGameAudioSubsystem::WorldLpfEndHz < 20000.0f && UExoGameAudioSubsystem::ActionLpfEndHz < 20000.0f
			&& UExoGameAudioSubsystem::NumVoices == 24 && UExoGameAudioSubsystem::NumActionVoices == 16 && UExoGameAudioSubsystem::NumWorldVoices == 8;
		Check(bAtten, TEXT("Stage 5.5 audio: pool 24 voices (16 action + 8 world); smooth NaturalSound falloff 38 m action / 55 m trees with distance low-pass (2.6 kHz / 2.0 kHz at max range)"));
	}
}

// ===========================================================================
// Console commands
// ===========================================================================

namespace
{
	FAutoConsoleCommandWithWorld GExoAudioStatusCmd(
		TEXT("ExoAudioStatus"),
		TEXT("Stage 5.5: logs the game audio subsystem state (pool, active voices, play/skip counters, last event)."),
		FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
		{
			if (!World)
			{
				return;
			}
			if (UExoGameAudioSubsystem* Audio = World->GetSubsystem<UExoGameAudioSubsystem>())
			{
				Audio->LogStatus(TEXT("console"));
			}
			else
			{
				UE_LOG(LogExoAudio, Log, TEXT("[console] game audio subsystem not available in this world."));
			}
		}));

	FAutoConsoleCommandWithWorldAndArgs GExoAudioTestCmd(
		TEXT("ExoAudioTest"),
		TEXT("Stage 5.5 QA: ExoAudioTest [all|construction|tree] - plays a demo of every construction/tree event in front of the local player."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World)
			{
				return;
			}
			UExoGameAudioSubsystem* Audio = World->GetSubsystem<UExoGameAudioSubsystem>();
			APlayerController* PC = World->GetFirstPlayerController();
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			FVector Loc = FVector::ZeroVector;
			if (Pawn)
			{
				Loc = Pawn->GetActorLocation() + Pawn->GetActorForwardVector() * 250.0 + FVector(0.0, 0.0, 40.0);
			}
			const FString Group = Args.Num() > 0 ? Args[0].ToLower() : FString(TEXT("all"));
			if (!Audio)
			{
				UE_LOG(LogExoAudio, Log, TEXT("ExoAudioTest: game audio subsystem not available."));
				return;
			}
			const int32 Started = Audio->PlayDemo(Group, Loc);
			UE_LOG(LogExoAudio, Log, TEXT("ExoAudioTest '%s': started %d demo voices at (%.0f, %.0f, %.0f)."), *Group, Started, Loc.X, Loc.Y, Loc.Z);
			Audio->LogStatus(TEXT("ExoAudioTest"));
		}));

	// Stage 5.5 QA: runs the pure audio selftests in-game (the integrator wires the same functions into ExoSelfTest).
	FAutoConsoleCommand GExoAudioSelfTestCmd(
		TEXT("ExoAudioSelfTest"),
		TEXT("Stage 5.5 QA: runs the pure game-audio + water-audio selftests (gain curve, envelope, low-pass, material/stage classification) and logs PASS/FAIL lines."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			TArray<FString> Pass;
			TArray<FString> Fail;
			ExoAudio::SelfTests(Pass, Fail);
			ExoWaterAudio::SelfTests(Pass, Fail);
			for (const FString& P : Pass)
			{
				UE_LOG(LogExoAudio, Log, TEXT("[PASS] %s"), *P);
			}
			for (const FString& F : Fail)
			{
				UE_LOG(LogExoAudio, Error, TEXT("[FAIL] %s"), *F);
			}
			UE_LOG(LogExoAudio, Log, TEXT("ExoAudioSelfTest: %d checks, %d failures (%d game audio + water audio groups)."), Pass.Num() + Fail.Num(), Fail.Num(), Pass.Num() + Fail.Num());
		}));
}

// ===========================================================================
// Lifecycle
// ===========================================================================

UExoGameAudioSubsystem::UExoGameAudioSubsystem()
{
}

void UExoGameAudioSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	for (int32 i = 0; i < NumVoices; ++i)
	{
		VoiceIsWorld[i] = false;
		VoiceStartTime[i] = -1000.0;
		VoiceEventKey[i] = NAME_None;
	}
	bRngSeeded = false;
	bLoggedDedicatedSkip = false;
}

void UExoGameAudioSubsystem::Deinitialize()
{
	TeardownPool();
	Super::Deinitialize();
}

bool UExoGameAudioSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

UExoGameAudioSubsystem* UExoGameAudioSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject || !GEngine)
	{
		return nullptr;
	}
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}
	return World->GetSubsystem<UExoGameAudioSubsystem>();
}

// ===========================================================================
// Pool / assets
// ===========================================================================

void UExoGameAudioSubsystem::EnsurePool()
{
	if (IsPoolReady())
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		if (!bLoggedDedicatedSkip)
		{
			bLoggedDedicatedSkip = true;
			UE_LOG(LogExoAudio, Verbose, TEXT("game audio skipped (not a local game/PIE world)."));
		}
		return;
	}
	if (!OwnerActor)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bNoFail = true;
		Params.ObjectFlags |= RF_Transient;
		OwnerActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
		if (!OwnerActor)
		{
			UE_LOG(LogExoAudio, Warning, TEXT("could not spawn the hidden game-audio owner actor; construction/tree SFX stay silent."));
			return;
		}
		USceneComponent* Root = NewObject<USceneComponent>(OwnerActor, TEXT("ExoGameAudioRoot"), RF_Transient);
		Root->SetMobility(EComponentMobility::Movable);
		OwnerActor->SetRootComponent(Root);
		OwnerActor->AddInstanceComponent(Root);
		Root->RegisterComponent();
		OwnerRoot = Root;
		OwnerActor->SetActorHiddenInGame(true);
		OwnerActor->SetActorEnableCollision(false);
		OwnerActor->SetCanBeDamaged(false);
		OwnerActor->SetReplicates(false);
		OwnerActor->SetActorTickEnabled(false);
	}
	if (!OwnerRoot)
	{
		return;
	}
	if (!bRngSeeded)
	{
		Rng.Initialize(static_cast<int32>(FPlatformTime::Cycles64() & 0x7fffffff));
		bRngSeeded = true;
	}
	VoiceComponents.SetNum(NumVoices);
	int32 Created = 0;
	for (int32 i = 0; i < NumVoices; ++i)
	{
		if (!VoiceComponents[i])
		{
			VoiceComponents[i] = CreateVoiceComponent(i, i >= NumActionVoices);
			if (VoiceComponents[i])
			{
				++Created;
			}
		}
	}
	if (Created > 0)
	{
		UE_LOG(LogExoAudio, Log, TEXT("audio pool ready: %d voices (%d action construction, %d world tree), owner %s, %s"),
			VoiceComponents.Num(), NumActionVoices, NumWorldVoices, *OwnerActor->GetName(),
			World->IsNetMode(NM_Standalone) ? TEXT("standalone/listen server") : TEXT("client"));
	}
}

UAudioComponent* UExoGameAudioSubsystem::CreateVoiceComponent(int32 Index, bool bWorldKind)
{
	if (!OwnerActor || !OwnerRoot)
	{
		return nullptr;
	}
	UAudioComponent* Comp = NewObject<UAudioComponent>(OwnerActor, NAME_None, RF_Transient);
	if (!Comp)
	{
		return nullptr;
	}
	Comp->bAutoActivate = false;
	Comp->bAutoDestroy = false;
	Comp->bStopWhenOwnerDestroyed = true;
	Comp->bIsUISound = false;
	Comp->bAllowSpatialization = true;
	Comp->bOverrideAttenuation = true;

	// Smooth 3D falloff: NaturalSound curve (no sharp cutoff), inner radius + falloff per pool kind, and a
	// distance low-pass (closer = brighter, far = duller/softer).
	FSoundAttenuationSettings A;
	A.bAttenuate = true;
	A.bSpatialize = true;
	A.DistanceAlgorithm = EAttenuationDistanceModel::NaturalSound;
	A.AttenuationShape = EAttenuationShape::Sphere;
	A.AttenuationShapeExtents = FVector(bWorldKind ? WorldInnerCm : ActionInnerCm, 0.0f, 0.0f);
	A.FalloffDistance = bWorldKind ? WorldFalloffCm : ActionFalloffCm;
	A.dBAttenuationAtMax = MaxAttenuationDb;
	A.bAttenuateWithLPF = true;
	A.LPFRadiusMin = bWorldKind ? WorldLpfStartCm : ActionLpfStartCm;
	A.LPFRadiusMax = bWorldKind ? WorldFalloffCm : ActionFalloffCm;
	A.LPFFrequencyAtMin = 20000.0f;
	A.LPFFrequencyAtMax = bWorldKind ? WorldLpfEndHz : ActionLpfEndHz;
	A.bEnableReverbSend = false;
	A.bEnableOcclusion = false;
	A.bEnableListenerFocus = false;
	A.bEnablePriorityAttenuation = false;

	Comp->bEnableLowPassFilter = false;
	Comp->LowPassFilterFrequency = 20000.0f;
	Comp->SetupAttachment(OwnerRoot);
	OwnerActor->AddInstanceComponent(Comp);
	Comp->RegisterComponent();
	Comp->SetAttenuationOverrides(A);
	Comp->SetVolumeMultiplier(0.0001f);
	Comp->SetPitchMultiplier(1.0f);
	VoiceIsWorld[Index] = bWorldKind;
	VoiceStartTime[Index] = -1000.0;
	return Comp;
}

void UExoGameAudioSubsystem::TeardownPool()
{
	for (int32 i = 0; i < VoiceComponents.Num(); ++i)
	{
		if (UAudioComponent* Comp = VoiceComponents[i])
		{
			Comp->Stop();
			Comp->UnregisterComponent();
		}
	}
	VoiceComponents.Reset();
	if (IsValid(OwnerActor))
	{
		OwnerActor->Destroy();
	}
	OwnerActor = nullptr;
	OwnerRoot = nullptr;
	WaveCache.Reset();
	MissingLogged.Reset();
	EventStates.Reset();
	bRngSeeded = false;
}

USoundWave* UExoGameAudioSubsystem::LoadWave(const TCHAR* Folder, const FString& SoundName)
{
	const FString Key = FString::Printf(TEXT("%s/%s"), Folder, *SoundName);
	if (TObjectPtr<USoundWave>* Found = WaveCache.Find(Key))
	{
		return Found->Get();
	}
	if (MissingLogged.Contains(Key))
	{
		return nullptr;
	}
	const FString Path = FString::Printf(TEXT("%s/%s.%s"), Folder, *SoundName, *SoundName);
	USoundWave* Wave = LoadObject<USoundWave>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Wave)
	{
		MissingLogged.Add(Key);
		UE_LOG(LogExoAudio, Warning, TEXT("sound asset missing: %s - event stays silent (run Scripts/audio/import_audio_stage55.py)."), *Path);
		return nullptr;
	}
	WaveCache.Add(Key, Wave);
	UE_LOG(LogExoAudio, Log, TEXT("sound asset loaded: %s (%.2f s, looping=%d)"), *Path, Wave->Duration, Wave->bLooping ? 1 : 0);
	return Wave;
}

bool UExoGameAudioSubsystem::PlayOnPool(EExoAudioPoolKind Kind, USoundWave* Wave, const FVector& Location, float Volume, float Pitch, FName EventKey, FName SoundName)
{
	if (!Wave)
	{
		return false;
	}
	const int32 Start = (Kind == EExoAudioPoolKind::World) ? NumActionVoices : 0;
	const int32 End = (Kind == EExoAudioPoolKind::World) ? NumVoices : NumActionVoices;
	int32 Slot = INDEX_NONE;
	double Oldest = 1.0e18;
	for (int32 i = Start; i < End; ++i)
	{
		UAudioComponent* C = VoiceComponents.IsValidIndex(i) ? VoiceComponents[i].Get() : nullptr;
		if (!C)
		{
			continue;
		}
		if (!C->IsPlaying())
		{
			Slot = i;
			break;
		}
		if (VoiceStartTime[i] < Oldest)
		{
			Oldest = VoiceStartTime[i];
			Slot = i;
		}
	}
	if (Slot == INDEX_NONE)
	{
		return false;
	}
	UAudioComponent* Comp = VoiceComponents[Slot];
	if (Comp->IsPlaying())
	{
		Comp->Stop();
	}
	Comp->SetSound(Wave);
	Comp->SetWorldLocation(Location);
	Comp->SetVolumeMultiplier(FMath::Clamp(Volume, 0.001f, 2.0f));
	Comp->SetPitchMultiplier(FMath::Clamp(Pitch, 0.25f, 3.0f));
	Comp->SetLowPassFilterEnabled(false);
	Comp->Play();
	const UWorld* World = GetWorld();
	VoiceStartTime[Slot] = World ? static_cast<double>(World->GetTimeSeconds()) : 0.0;
	VoiceEventKey[Slot] = EventKey;
	return true;
}

// ===========================================================================
// Playback
// ===========================================================================

bool UExoGameAudioSubsystem::PlayResolvedEvent(FName Key, const FVector& Location, float Strength, const FString& Desc)
{
	const FExoAudioEventParams* P = FindEventParams(Key);
	FString Folder, BaseName;
	int32 NumVariants = 0;
	EExoAudioPoolKind Kind = EExoAudioPoolKind::Action;
	if (!P || !ResolveEventSpec(Key, Folder, BaseName, NumVariants, Kind) || NumVariants <= 0)
	{
		return false;
	}
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		return false;
	}
	EnsurePool();
	if (!IsPoolReady())
	{
		return false;
	}
	const double Now = static_cast<double>(World->GetTimeSeconds());
	FEventState& St = EventStates.FindOrAdd(Key);
	if (St.NumVariants != NumVariants)
	{
		St.NumVariants = NumVariants;
		St.NextVariant = Rng.RandRange(0, NumVariants - 1);
	}
	if (P->MinInterval > 0.0f && (Now - St.LastPlayTime) < static_cast<double>(P->MinInterval))
	{
		++St.SkippedByInterval;
		++SkippedPlays;
		UE_LOG(LogExoAudio, Verbose, TEXT("ExoAudio: skip %s (min interval %.3f s, dt %.3f s)"), *Key.ToString(), P->MinInterval, static_cast<float>(Now - St.LastPlayTime));
		return false;
	}
	// Round-robin variants (random start, then next each time -> adjacent plays always differ).
	const int32 Variant = (St.NextVariant < 0 ? 0 : St.NextVariant) % NumVariants;
	St.NextVariant = (Variant + 1) % NumVariants;
	const FString SoundName = FString::Printf(TEXT("%s_%d"), *BaseName, Variant + 1);
	USoundWave* Wave = LoadWave(*Folder, SoundName);
	if (!Wave)
	{
		++MissingAssetPlays;
		return false;
	}
	const float Jitter = FMath::Abs(P->PitchJitter);
	const float Pitch = 1.0f + Rng.FRandRange(-Jitter, Jitter);
	const float Volume = FMath::Clamp(P->Volume * FMath::Clamp(Strength, 0.05f, 1.5f), 0.02f, 1.5f);
	if (!PlayOnPool(Kind, Wave, Location, Volume, Pitch, Key, FName(*SoundName)))
	{
		++SkippedPlays;
		return false;
	}
	St.LastPlayTime = Now;
	++St.Plays;
	++TotalPlays;
	LastEventString = FString::Printf(TEXT("%s sound=%s variant=%d/%d vol=%.2f pitch=%.3f at (%.0f, %.0f, %.0f)"),
		*Desc, *SoundName, Variant + 1, NumVariants, Volume, Pitch, Location.X, Location.Y, Location.Z);
	UE_LOG(LogExoAudio, Log, TEXT("ExoAudio: play %s"), *LastEventString);
	return true;
}

bool UExoGameAudioSubsystem::PlayConstructionEvent(FName Event, const FVector& Location, FName BlockDefId, int32 ProgressBefore, float Strength)
{
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		return false;
	}
	const FString Ev = Event.ToString();
	if (Ev.Equals(TEXT("Swing"), ESearchCase::IgnoreCase))
	{
		return PlayResolvedEvent(FName(TEXT("Con.Swing")), Location, Strength, TEXT("construction swing"));
	}

	const FExoBlockDef* Def = ExoBlocks::Find(BlockDefId);
	const EExoAudioMaterial Mat = Def ? ExoAudio::ClassifyBlock(Def) : EExoAudioMaterial::Wood;
	const TCHAR* MatName = ExoAudio::MaterialName(Mat);
	if (Ev.Equals(TEXT("Hit"), ESearchCase::IgnoreCase))
	{
		const EExoAudioHitStage Stage = (ProgressBefore >= 0)
			? ExoAudio::ComputeHitStage(ProgressBefore, FMath::Min(100, ProgressBefore + 25))
			: EExoAudioHitStage::Partial;
		const FName Key(*FString::Printf(TEXT("Con.Hit.%s.%s"), MatName, ExoAudio::HitStageName(Stage)));
		const FString Desc = FString::Printf(TEXT("construction hit material=%s stage=%d(%s) block='%s' progress=%d"),
			MatName, static_cast<int32>(Stage), ExoAudio::HitStageName(Stage), *BlockDefId.ToString(), ProgressBefore);
		return PlayResolvedEvent(Key, Location, Strength, Desc);
	}
	if (Ev.Equals(TEXT("Break"), ESearchCase::IgnoreCase))
	{
		const FName Key(*FString::Printf(TEXT("Con.Break.%s"), MatName));
		const FString Desc = FString::Printf(TEXT("construction break material=%s block='%s' progress=%d"), MatName, *BlockDefId.ToString(), ProgressBefore);
		return PlayResolvedEvent(Key, Location, Strength, Desc);
	}
	if (Ev.Equals(TEXT("Place"), ESearchCase::IgnoreCase))
	{
		const FName Key(*FString::Printf(TEXT("Con.Place.%s"), MatName));
		const FString Desc = FString::Printf(TEXT("construction place material=%s block='%s'"), MatName, *BlockDefId.ToString());
		return PlayResolvedEvent(Key, Location, Strength, Desc);
	}
	UE_LOG(LogExoAudio, Warning, TEXT("PlayConstructionEvent: unknown event '%s' (expected Hit/Break/Place/Swing)."), *Ev);
	return false;
}

bool UExoGameAudioSubsystem::PlayTreeEvent(FName Event, const FVector& Location, float Strength)
{
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		return false;
	}
	const FString Ev = Event.ToString();
	const FString KeyStr = FString::Printf(TEXT("Tree.%s"), *Ev);
	FString Folder, BaseName;
	int32 NumVariants = 0;
	EExoAudioPoolKind Kind = EExoAudioPoolKind::Action;
	if (!ResolveEventSpec(FName(*KeyStr), Folder, BaseName, NumVariants, Kind))
	{
		UE_LOG(LogExoAudio, Warning, TEXT("PlayTreeEvent: unknown event '%s' (expected Chop/ChopBreak/Creak/Fall/Impact/Shrub)."), *Ev);
		return false;
	}
	return PlayResolvedEvent(FName(*KeyStr), Location, Strength, FString::Printf(TEXT("tree event=%s"), *Ev));
}

int32 UExoGameAudioSubsystem::PlayDemo(const FString& Group, const FVector& Location)
{
	int32 Started = 0;
	const bool bAll = Group == TEXT("all") || Group.IsEmpty();
	if (bAll || Group == TEXT("construction"))
	{
		const FName Evs[] = { FName(TEXT("Hit")), FName(TEXT("Break")), FName(TEXT("Place")), FName(TEXT("Swing")) };
		const FName Wood(TEXT("wood_block"));
		const FName Stone(TEXT("stone_block"));
		const FName Iron(TEXT("iron_sheathing"));
		const FName Conveyor(TEXT("conveyor"));
		Started += PlayConstructionEvent(Evs[0], Location, Wood, 0) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Wood, 25) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Wood, 50) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Wood, 75) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Stone, 0) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Stone, 75) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Iron, 0) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Iron, 50) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[0], Location, Iron, 75) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[1], Location, Wood, 100) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[1], Location, Stone, 100) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[1], Location, Conveyor, 50) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[2], Location, Wood, -1) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[2], Location, Stone, -1) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[2], Location, Iron, -1) ? 1 : 0;
		Started += PlayConstructionEvent(Evs[3], Location, NAME_None, -1) ? 1 : 0;
	}
	if (bAll || Group == TEXT("tree"))
	{
		const FName Evs[] = { FName(TEXT("Chop")), FName(TEXT("ChopBreak")), FName(TEXT("Creak")), FName(TEXT("Fall")), FName(TEXT("Impact")), FName(TEXT("Shrub")) };
		for (const FName& E : Evs)
		{
			Started += PlayTreeEvent(E, Location, 1.0f) ? 1 : 0;
		}
	}
	return Started;
}

int32 UExoGameAudioSubsystem::GetActiveVoiceCount() const
{
	int32 Count = 0;
	for (const TObjectPtr<UAudioComponent>& C : VoiceComponents)
	{
		if (C && C->IsPlaying())
		{
			++Count;
		}
	}
	return Count;
}

FString UExoGameAudioSubsystem::BuildStatusString() const
{
	FString S = FString::Printf(TEXT("pool=%s voices=%d/%d (action %d, world %d) active=%d totalPlays=%d skipped=%d missingAsset=%d"),
		IsPoolReady() ? TEXT("ready") : TEXT("none"), VoiceComponents.Num(), NumVoices, NumActionVoices, NumWorldVoices,
		GetActiveVoiceCount(), TotalPlays, SkippedPlays, MissingAssetPlays);
	S += FString::Printf(TEXT(" | action cell: inner %.0f cm falloff %.0f cm LPF %.0f->%.0f Hz | world cell: inner %.0f cm falloff %.0f cm LPF %.0f->%.0f Hz | last='%s'"),
		ActionInnerCm, ActionFalloffCm, 20000.0f, ActionLpfEndHz, WorldInnerCm, WorldFalloffCm, 20000.0f, WorldLpfEndHz,
		LastEventString.IsEmpty() ? TEXT("(none)") : *LastEventString);
	return S;
}

void UExoGameAudioSubsystem::LogStatus(const TCHAR* Reason) const
{
	UE_LOG(LogExoAudio, Log, TEXT("[%s] %s"), Reason ? Reason : TEXT("status"), *BuildStatusString());
}
