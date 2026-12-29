#include "Water/ExoWaterAudio.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/AudioComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundWave.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"

DEFINE_LOG_CATEGORY(LogExoWaterAudio);

namespace ExoWaterAudio
{
	const TCHAR* const StreamLoopName = TEXT("S_Water_Stream_Loop");
	const TCHAR* const LakeWavesLoopName = TEXT("S_Water_LakeWaves_Loop");
	const TCHAR* const WaterfallLoopName = TEXT("S_Water_Fall_Loop");
	const TCHAR* const UnderwaterLoopName = TEXT("S_Water_Underwater_Loop");
	const TCHAR* const EarPressureLoopName = TEXT("S_Water_EarPressure_Loop");
	const TCHAR* const DiveSplashName = TEXT("S_Water_Dive_Splash");
	const TCHAR* const FrogCroakNames[3] = { TEXT("S_Frog_Croak_1"), TEXT("S_Frog_Croak_2"), TEXT("S_Frog_Croak_3") };

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		auto Check = [&OutPass, &OutFail](bool bCond, const FString& Label)
		{
			(bCond ? OutPass : OutFail).Add(Label);
		};

		// ---- smooth distance gain curve ----
		const float G0 = ComputeDistanceGain(0.0f, 150.0f, 1500.0f);
		const float GFull = ComputeDistanceGain(150.0f, 150.0f, 1500.0f);
		const float GHalf = ComputeDistanceGain(825.0f, 150.0f, 1500.0f);
		const float GEdge = ComputeDistanceGain(1500.0f, 150.0f, 1500.0f);
		const float GBeyond = ComputeDistanceGain(2600.0f, 150.0f, 1500.0f);
		// monotonic non-increasing + C1: tiny steps near both ends (no abrupt on/off)
		const float G825a = ComputeDistanceGain(824.0f, 150.0f, 1500.0f);
		const float G825b = ComputeDistanceGain(826.0f, 150.0f, 1500.0f);
		const float G1490 = ComputeDistanceGain(1490.0f, 150.0f, 1500.0f);
		const float G260 = ComputeDistanceGain(260.0f, 150.0f, 1500.0f);
		// Steepest slope of smootherstep is 1.875 / span: 2 cm at the midpoint changes the gain by ~0.0028 (0.3%).
		const bool bCurve = FMath::IsNearlyEqual(G0, 1.0f) && FMath::IsNearlyEqual(GFull, 1.0f)
			&& FMath::IsNearlyEqual(GHalf, 0.5f, 1e-4f)
			&& FMath::IsNearlyEqual(GEdge, 0.0f, 1e-6f) && GBeyond == 0.0f
			&& G825a > G825b && FMath::Abs(G825a - G825b) < 0.004f
			&& G1490 > 0.0f && G1490 < 0.001f
			&& (GFull - G260) < 0.025f;
		Check(bCurve, TEXT("Stage 5.5 water audio: distance gain is smootherstep (1.0 within full radius, 0.5 at midpoint, 0 at/beyond audible radius; near-flat near and soft landing -> no abrupt on/off)"));

		// ---- exponential gain envelope (attack / release) ----
		float AttackGain = 0.0f;
		float ReleaseGain = 1.0f;
		int32 Attack90Frames = -1;
		int32 Release10Frames = -1;
		const float Dt = 1.0f / 60.0f;
		for (int32 f = 0; f < 300; ++f)
		{
			AttackGain = StepGainEnvelope(AttackGain, 1.0f, Dt, 0.45f, 0.60f);
			ReleaseGain = StepGainEnvelope(ReleaseGain, 0.0f, Dt, 0.45f, 0.60f);
			if (Attack90Frames < 0 && AttackGain >= 0.90f) Attack90Frames = f + 1;
			if (Release10Frames < 0 && ReleaseGain <= 0.10f) Release10Frames = f + 1;
		}
		const float Attack90 = Attack90Frames * Dt;
		const float Release10 = Release10Frames * Dt;
		// single big frame step never jumps the whole way (no click)
		const float OneFrame = StepGainEnvelope(0.0f, 1.0f, 0.016f, 0.45f, 0.60f);
		const bool bEnv = Attack90Frames > 0 && Attack90 >= 0.6f && Attack90 <= 1.5f
			&& Release10Frames > 0 && Release10 >= 1.0f && Release10 <= 2.0f
			&& OneFrame > 0.0f && OneFrame < 0.06f
			&& StepGainEnvelope(0.0f, 1.0f, 0.0f, 0.45f, 0.60f) == 0.0f
			&& StepGainEnvelope(1.0f, 0.0f, 100.0f, 0.45f, 0.60f) == 0.0f;
		Check(bEnv, FString::Printf(TEXT("Stage 5.5 water audio: exponential gain envelope (tau attack 0.45 s -> 90%% in %.2f s; tau release 0.60 s -> 10%% in %.2f s; no frame-rate hard jump)"), Attack90, Release10));

		// ---- distance low-pass ----
		const float LpfNear = ComputeDistanceLowPassHz(1.0f);
		const float LpfFar = ComputeDistanceLowPassHz(0.0f);
		const float LpfMid = ComputeDistanceLowPassHz(0.5f);
		const float LpfHi = ComputeDistanceLowPassHz(0.8f);
		const bool bLpf = FMath::IsNearlyEqual(LpfNear, 20000.0f, 1.0f) && FMath::IsNearlyEqual(LpfFar, 3000.0f, 1.0f)
			&& LpfFar < LpfMid && LpfMid < LpfHi && LpfHi < LpfNear;
		Check(bLpf, TEXT("Stage 5.5 water audio: distance low-pass darkens far water (20 kHz near -> 3 kHz at audible radius, monotonic)"));
	}
}

namespace
{
	/** Seconds between water sampling / target recomputation. Volume + pitch are still interpolated every frame. */
	constexpr float GWaterAudioUpdateInterval = 0.12f;
	/** Stage 5.5 gain envelope time constants (seconds) for ambient loops (see ExoWaterAudio::StepGainEnvelope). */
	constexpr float GWaterLoopAttackTau = 0.45f;   // ~90% in 1.04 s, ~95% in 1.35 s
	constexpr float GWaterLoopReleaseTau = 0.60f;  // ~10% in 1.38 s, ~5% in 1.80 s (region unload / source lost crossfade)
	/** Time constants for the 2D surface <-> underwater / ear-pressure crossfade layers. */
	constexpr float GWater2DAttackTau = 0.22f;
	constexpr float GWater2DReleaseTau = 0.32f;
	/** Pitch smoothing time constant (seconds). */
	constexpr float GWaterPitchTau = 0.33f;
	/** Surface forms gain below this are treated as silent -> the loop fades out and is stopped. */
	constexpr float GWaterVoiceStopGain = 0.001f;
	/** Target gain needed to start a stopped loop. */
	constexpr float GWaterVoiceStartGain = 0.0015f;
	/** How much of the surface loops is removed while fully underwater (1 -> 0.20 = x0.2, muffled). */
	constexpr float GWaterAudioUnderwaterDuck = 0.80f;
	/** Low-pass cutoff on surface voices underwater (Hz) at zero pressure; divided by (1 + 1.6 * pressure). */
	constexpr float GWaterAudioUnderwaterLpfHz = 520.0f;
	/** Stage 5.5 distance low-pass on ambient loops: 20 kHz near -> 3 kHz at the audible radius. */
	constexpr float GWaterDistanceLpfNearHz = 20000.0f;
	constexpr float GWaterDistanceLpfFarHz = 3000.0f;
	/** Headroom above 0 for component volume (0 on an active sound can be treated as inaudible by some mixers). */
	constexpr float GWaterAudioMinComponentVolume = 0.0001f;

	/** Smoothstep helper for 0..1 transitions inside targets (e.g. stream/lake ducking); C1 continuous. */
	FORCEINLINE float SmoothStep01(float Edge0, float Edge1, float X)
	{
		const float T = FMath::Clamp((X - Edge0) / FMath::Max(Edge1 - Edge0, 1.0e-3f), 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	}

	const FVector& ZeroLoc() { static const FVector Z = FVector::ZeroVector; return Z; }

	TArray<FExoWaterAudioVoiceDesc> MakeVoiceDescs()
	{
		TArray<FExoWaterAudioVoiceDesc> D;
		D.SetNum(static_cast<int32>(EExoWaterAudioVoice::Count));
		// Stage 5.5 base volumes were 0.34 / 0.25 / 0.46 / 0.34 / 0.40 / 0.60 / 0.16 (stream / lake / waterfall /
		// underwater / ear-pressure / splash / frogs). Stage 5.6 follow-up (user feedback "water is still too loud"):
		// every water voice is another 8x quieter (x0.125, -18.06 dB).
		constexpr float WaterMaster = 0.125f; // 1/8
		D[static_cast<int32>(EExoWaterAudioVoice::Stream)] = { TEXT("stream"), ExoWaterAudio::StreamLoopName, true, 1500.0f, 0.34f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::LakeWaves)] = { TEXT("lake"), ExoWaterAudio::LakeWavesLoopName, true, 2000.0f, 0.25f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::Waterfall)] = { TEXT("waterfall"), ExoWaterAudio::WaterfallLoopName, true, 4600.0f, 0.46f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::Underwater)] = { TEXT("underwater"), ExoWaterAudio::UnderwaterLoopName, false, 0.0f, 0.34f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::EarPressure)] = { TEXT("earpressure"), ExoWaterAudio::EarPressureLoopName, false, 0.0f, 0.40f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::DiveSplash)] = { TEXT("splash"), ExoWaterAudio::DiveSplashName, false, 0.0f, 0.60f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::Frog0)] = { TEXT("frog0"), ExoWaterAudio::FrogCroakNames[0], true, 1800.0f, 0.16f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::Frog1)] = { TEXT("frog1"), ExoWaterAudio::FrogCroakNames[1], true, 1800.0f, 0.16f * WaterMaster };
		D[static_cast<int32>(EExoWaterAudioVoice::Frog2)] = { TEXT("frog2"), ExoWaterAudio::FrogCroakNames[2], true, 1800.0f, 0.16f * WaterMaster };
		return D;
	}

	const TArray<FExoWaterAudioVoiceDesc>& GetVoiceDescs()
	{
		static const TArray<FExoWaterAudioVoiceDesc> Descs = MakeVoiceDescs();
		return Descs;
	}

	TAutoConsoleVariable<int32> CVarWaterAudioEnabled(
		TEXT("Exo.Water.Audio"),
		1,
		TEXT("Water audio master switch (1 = on, 0 = all water voices stopped). Local/cosmetic; never runs on dedicated servers."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWaterAudioDebug(
		TEXT("Exo.Water.AudioDebug"),
		0,
		TEXT("1 = log a water audio state summary (depth, pressure, voice volumes/pitches) every 2 s."),
		ECVF_Default);

	FAutoConsoleCommandWithWorld GExoWaterAudioStatusCmd(
		TEXT("ExoWaterAudioStatus"),
		TEXT("Logs the water audio subsystem state: depth, ear pressure, active voices, volumes, pitches."),
		FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
		{
			if (!World)
			{
				return;
			}
			if (UExoWaterAudioSubsystem* Audio = World->GetSubsystem<UExoWaterAudioSubsystem>())
			{
				Audio->LogStatus(TEXT("console"));
			}
		}));
}

// ===========================================================================
// Lifecycle
// ===========================================================================

UExoWaterAudioSubsystem::UExoWaterAudioSubsystem()
{
}

void UExoWaterAudioSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	for (int32 i = 0; i < NumVoices; ++i)
	{
		VoiceStates[i] = FExoWaterAudioVoiceState();
		VoiceTargetLocations[i] = FVector::ZeroVector;
		bVoiceHasLocation[i] = false;
	}
	bWasEnabled = true;
	bLoggedCvarOff = false;
	bLoggedDedicatedSkip = false;
	bLoggedMissingWorld = false;
}

void UExoWaterAudioSubsystem::Deinitialize()
{
	StopAllVoices(TEXT("Deinitialize"), false);
	TeardownAudioPool();
	Super::Deinitialize();
}

bool UExoWaterAudioSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoWaterAudioSubsystem::IsTickable() const
{
	if (IsTemplate())
	{
		return false;
	}
	const UWorld* World = GetWorld();
	return World != nullptr && World->IsGameWorld() && !World->IsNetMode(NM_DedicatedServer);
}

TStatId UExoWaterAudioSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoWaterAudioSubsystem, STATGROUP_Tickables);
}

UExoWaterAudioSubsystem* UExoWaterAudioSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject || !GEngine)
	{
		return nullptr;
	}
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
	return World ? World->GetSubsystem<UExoWaterAudioSubsystem>() : nullptr;
}

const FExoWaterAudioVoiceDesc& UExoWaterAudioSubsystem::GetVoiceDesc(int32 VoiceIndex)
{
	const TArray<FExoWaterAudioVoiceDesc>& Descs = GetVoiceDescs();
	return Descs[FMath::Clamp(VoiceIndex, 0, Descs.Num() - 1)];
}

// ===========================================================================
// Pool / assets
// ===========================================================================

bool UExoWaterAudioSubsystem::EnsureAudioPool()
{
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		return false;
	}
	if (OwnerActor && VoiceComponents.Num() == NumVoices)
	{
		return true;
	}

	if (!OwnerActor)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bNoFail = true;
		Params.ObjectFlags |= RF_Transient;
		// Plain AActor has no root: create a movable scene root the UAudioComponents can attach to.
		OwnerActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
		if (!OwnerActor)
		{
			UE_LOG(LogExoWaterAudio, Warning, TEXT("could not spawn the hidden water-audio owner actor; water audio stays silent."));
			return false;
		}
		USceneComponent* Root = NewObject<USceneComponent>(OwnerActor, TEXT("ExoWaterAudioRoot"), RF_Transient);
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
		if (!bRngSeeded)
		{
			// Local-only cosmetic randomness (frog timing / offsets / croak variants): seed per session.
			Rng.Initialize(static_cast<int32>(FPlatformTime::Cycles64() & 0x7fffffff));
			bRngSeeded = true;
		}
	}
	if (!OwnerRoot)
	{
		return false;
	}

	VoiceComponents.SetNum(NumVoices);
	int32 Created = 0;
	for (int32 i = 0; i < NumVoices; ++i)
	{
		if (!VoiceComponents[i])
		{
			VoiceComponents[i] = CreateVoiceComponent(i, GetVoiceDesc(i), nullptr);
			if (VoiceComponents[i])
			{
				++Created;
			}
		}
	}
	if (Created > 0 || VoiceComponents.Num() == NumVoices)
	{
		UE_LOG(LogExoWaterAudio, Log, TEXT("audio pool ready: %d voices (5 target loops, 1 splash one-shot, 3 spatial frog one-shots), owner %s, %s"),
			VoiceComponents.Num(), *OwnerActor->GetName(), World->IsNetMode(NM_Standalone) ? TEXT("standalone/listen server") : TEXT("client"));
	}
	return VoiceComponents.Num() == NumVoices;
}

UAudioComponent* UExoWaterAudioSubsystem::CreateVoiceComponent(int32 VoiceIndex, const FExoWaterAudioVoiceDesc& Desc, USoundWave* Sound)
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
	Comp->bAllowSpatialization = Desc.bSpatial;
	Comp->bOverrideAttenuation = Desc.bSpatial;
	if (Desc.bSpatial)
	{
		// Spatialised (3D panning / distance-driven listener update) WITHOUT engine distance attenuation:
		// GWaterAudio code owns the distance gain (closeness curve per voice) so audible ranges, crossfades
		// and log volumes are exact and predictable. Extents/falloff are filled for diagnostics only.
		FSoundAttenuationSettings& A = Comp->AttenuationOverrides;
		A.bAttenuate = false;
		A.bSpatialize = true;
		A.DistanceAlgorithm = EAttenuationDistanceModel::NaturalSound;
		A.AttenuationShape = EAttenuationShape::Sphere;
		A.AttenuationShapeExtents = FVector(FMath::Max(Desc.RangeCm * 0.15f, 50.0f), 0.0f, 0.0f);
		A.FalloffDistance = FMath::Max(Desc.RangeCm * 0.85f, 100.0f);
		A.dBAttenuationAtMax = -60.0f;
	}
	Comp->bEnableLowPassFilter = false;
	Comp->LowPassFilterFrequency = 20000.0f;
	Comp->SetupAttachment(OwnerRoot);
	OwnerActor->AddInstanceComponent(Comp);
	Comp->RegisterComponent();
	if (Sound)
	{
		Comp->SetSound(Sound);
	}
	Comp->SetVolumeMultiplier(GWaterAudioMinComponentVolume);
	Comp->SetPitchMultiplier(1.0f);
	(void)VoiceIndex;
	return Comp;
}

void UExoWaterAudioSubsystem::TeardownAudioPool()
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
	DiveSplashSound = nullptr;
	for (int32 i = 0; i < 3; ++i)
	{
		FrogSounds[i] = nullptr;
	}
	SoundCache.Reset();
	bRngSeeded = false;
}

USoundWave* UExoWaterAudioSubsystem::LoadSoundAsset(const TCHAR* SoundName)
{
	if (!SoundName || !*SoundName)
	{
		return nullptr;
	}
	const FName Key(SoundName);
	if (TObjectPtr<USoundWave>* Found = SoundCache.Find(Key))
	{
		return Found->Get();
	}
	if (MissingSoundsLogged.Contains(Key))
	{
		return nullptr;
	}
	const FString Path = FString::Printf(TEXT("/Game/Audio/Water/%s.%s"), SoundName, SoundName);
	USoundWave* Sound = LoadObject<USoundWave>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Sound)
	{
		MissingSoundsLogged.Add(Key);
		UE_LOG(LogExoWaterAudio, Warning, TEXT("sound asset missing: %s - this voice stays silent (run Scripts/water/build_water_audio_assets.py)."), *Path);
		return nullptr;
	}
	SoundCache.Add(Key, Sound);
	UE_LOG(LogExoWaterAudio, Log, TEXT("sound asset loaded: %s (%.2f s, looping=%d)"), *Path, Sound->Duration, Sound->bLooping ? 1 : 0);
	return Sound;
}

void UExoWaterAudioSubsystem::ApplyVoiceLowPass(int32 VoiceIndex, bool bEnabled, float CutoffHz)
{
	if (!VoiceComponents.IsValidIndex(VoiceIndex))
	{
		return;
	}
	UAudioComponent* Comp = VoiceComponents[VoiceIndex];
	if (!Comp)
	{
		return;
	}
	FExoWaterAudioVoiceState& S = VoiceStates[VoiceIndex];
	const float Clamped = bEnabled ? FMath::Clamp(CutoffHz, 150.0f, 20000.0f) : 20000.0f;
	if (S.bLowPassEnabled == bEnabled && S.AppliedLowPassHz > 0.0f
		&& (!bEnabled || FMath::Abs(Clamped - S.AppliedLowPassHz) <= FMath::Max(1.0f, S.AppliedLowPassHz * 0.02f)))
	{
		return;
	}
	S.bLowPassEnabled = bEnabled;
	S.AppliedLowPassHz = Clamped;
	Comp->bEnableLowPassFilter = bEnabled;
	Comp->LowPassFilterFrequency = Clamped;
	if (S.bStarted)
	{
		Comp->SetLowPassFilterEnabled(bEnabled);
		if (bEnabled)
		{
			Comp->SetLowPassFilterFrequency(Clamped);
		}
	}
}

void UExoWaterAudioSubsystem::StopAllVoices(const TCHAR* Reason, bool bLog)
{
	int32 Stopped = 0;
	for (int32 i = 0; i < NumVoices; ++i)
	{
		if (VoiceComponents.IsValidIndex(i) && VoiceComponents[i])
		{
			if (VoiceStates[i].bStarted)
			{
				++Stopped;
			}
			VoiceComponents[i]->Stop();
		}
		VoiceStates[i] = FExoWaterAudioVoiceState();
	}
	if (bLog)
	{
		UE_LOG(LogExoWaterAudio, Log, TEXT("all voices stopped (%s, %d were active)"), Reason, Stopped);
	}
}

// ===========================================================================
// Per-frame update
// ===========================================================================

void UExoWaterAudioSubsystem::Tick(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	const double Now = static_cast<double>(World->GetTimeSeconds());
	CurrentWorldTime = Now;

	// ---- Master switch (Exo.Water.Audio 0/1) ------------------------------------------------------
	if (CVarWaterAudioEnabled.GetValueOnGameThread() == 0)
	{
		if (bWasEnabled || !bLoggedCvarOff)
		{
			bWasEnabled = false;
			if (!bLoggedCvarOff)
			{
				bLoggedCvarOff = true;
				UE_LOG(LogExoWaterAudio, Log, TEXT("water audio disabled (Exo.Water.Audio 0)."));
			}
			StopAllVoices(TEXT("Exo.Water.Audio 0"), false);
			for (int32 i = 0; i < NumVoices; ++i)
			{
				VoiceTargetLocations[i] = FVector::ZeroVector;
				bVoiceHasLocation[i] = false;
			}
			bCameraUnderwater = false;
			UnderwaterAmount = 0.0f;
			EarPressure = 0.0f;
			RawEarPressure = 0.0f;
			CurrentSubmersionCm = 0.0f;
			SurfaceFactor = 1.0f;
			bFrogScheduleArmed = false;
			bHasStream = bHasLake = bHasWaterfall = false;
			UpdateAccumulator = 0.0f;
		}
		return;
	}
	if (!bWasEnabled)
	{
		bWasEnabled = true;
		bLoggedCvarOff = false;
		UE_LOG(LogExoWaterAudio, Log, TEXT("water audio enabled (Exo.Water.Audio 1)."));
	}

	// ---- Water world + local camera --------------------------------------------------------------
	UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);
	if (!Water || !Water->IsWorldInitialized())
	{
		if (VoiceStates[0].bStarted || VoiceStates[1].bStarted || VoiceStates[2].bStarted || VoiceStates[3].bStarted)
		{
			StopAllVoices(TEXT("water world not initialised"), true);
			bCameraUnderwater = false;
			UnderwaterAmount = 0.0f;
			EarPressure = 0.0f;
			RawEarPressure = 0.0f;
			CurrentSubmersionCm = 0.0f;
			bFrogScheduleArmed = false;
		}
		if (!bLoggedMissingWorld)
		{
			bLoggedMissingWorld = true;
			UE_LOG(LogExoWaterAudio, Log, TEXT("waiting for an initialised water world..."));
		}
		return;
	}
	if (bLoggedMissingWorld)
	{
		bLoggedMissingWorld = false;
		UE_LOG(LogExoWaterAudio, Log, TEXT("water world ready; scanning around the local camera every %.2f s."), GWaterAudioUpdateInterval);
	}

	APlayerController* PC = World->GetFirstPlayerController();
	APlayerCameraManager* CamMgr = PC ? PC->PlayerCameraManager : nullptr;
	if (!CamMgr)
	{
		return;
	}
	const FVector CamPos = CamMgr->GetCameraLocation();

	UpdateAccumulator += Dt;
	if (UpdateAccumulator >= GWaterAudioUpdateInterval)
	{
		UpdateAccumulator = FMath::Fmod(UpdateAccumulator, GWaterAudioUpdateInterval);
		SampleAndSetTargets(*Water, CamPos, Now);
	}

	// ---- Smoothed state (every frame) ------------------------------------------------------------
	// Exponential followers (Stage 5.5): no abrupt 0<->1 steps on surface/underwater transitions.
	UnderwaterAmount = FMath::Clamp(ExoWaterAudio::StepGainEnvelope(UnderwaterAmount, bCameraUnderwater ? 1.0f : 0.0f, Dt, GWater2DAttackTau, GWater2DReleaseTau), 0.0f, 1.0f);
	EarPressure = FMath::Clamp(ExoWaterAudio::StepGainEnvelope(EarPressure, RawEarPressure, Dt, 0.30f, 0.50f), 0.0f, 1.0f);

	UpdateVoiceVolumes(Dt);
	UpdateOneShotVoices(Now);

	// ---- Optional periodic state log (Exo.Water.AudioDebug 1) -----------------------------------
	if (CVarWaterAudioDebug.GetValueOnGameThread() != 0 && Now >= NextPeriodicLogTime)
	{
		NextPeriodicLogTime = Now + 2.0;
		LogStatus(TEXT("periodic"));
	}
}

// ===========================================================================
// Sampling: camera depth, surface ring, waterfall scan, targets
// ===========================================================================

void UExoWaterAudioSubsystem::SampleAndSetTargets(UExoWaterSubsystem& Water, const FVector& CamPos, double WorldTime)
{
	if (!EnsureAudioPool())
	{
		return;
	}

	// ------------------------------------------------------------------ 1) Camera: underwater / depth / pressure
	const FExoWaterQueryResult CamQ = Water.QueryWaterAt(CamPos);
	const float Submersion = (CamQ.bInWater && CamQ.SubmersionCm > 0.0f) ? CamQ.SubmersionCm : 0.0f;
	const float ColumnDepth = CamQ.bInWater ? CamQ.ColumnDepthCm : 0.0f;
	const float RawPressure = ExoWaterAudio::ComputeEarPressureFromSubmersion(Submersion);
	const bool bNowUnderwater = Submersion > 0.0f;

	CurrentSubmersionCm = Submersion;
	CurrentColumnDepthCm = ColumnDepth;
	RawEarPressure = RawPressure;

	if (bNowUnderwater && !bCameraUnderwater)
	{
		bCameraUnderwater = true;
		UnderwaterEnterTime = WorldTime;
		DiveMaxSubmersionCm = Submersion;
		DiveMaxPressure = RawPressure;
		LastLoggedUnderwaterPressure = RawPressure;
		UE_LOG(LogExoWaterAudio, Log,
			TEXT("DIVE: camera UNDERWATER - submersion %.0f cm (column depth %.0f cm), ear pressure %.2f, surface Z %.0f cm, camera (%.0f, %.0f, %.0f)"),
			Submersion, ColumnDepth, RawPressure, CamQ.WaterSurfaceZcm, CamPos.X, CamPos.Y, CamPos.Z);
		TriggerDiveSplash(CamPos, WorldTime);
	}
	else if (!bNowUnderwater && bCameraUnderwater)
	{
		bCameraUnderwater = false;
		UE_LOG(LogExoWaterAudio, Log, TEXT("SURFACE: camera ABOVE water - dive time %.1f s, max submersion %.0f cm, max ear pressure %.2f"),
			static_cast<float>(WorldTime - UnderwaterEnterTime), DiveMaxSubmersionCm, DiveMaxPressure);
	}
	if (bNowUnderwater)
	{
		DiveMaxSubmersionCm = FMath::Max(DiveMaxSubmersionCm, Submersion);
		DiveMaxPressure = FMath::Max(DiveMaxPressure, RawPressure);
		if (FMath::Abs(RawPressure - LastLoggedUnderwaterPressure) >= 0.08f)
		{
			LastLoggedUnderwaterPressure = RawPressure;
			const float EarPressureBaseVol = 0.40f * 0.125f; // Stage 5.5: ear-pressure layer base (was 0.65); Stage 5.6: 8x quieter (0.05)
			UE_LOG(LogExoWaterAudio, Log,
				TEXT("DEPTH: camera submersion %.0f cm (column %.0f cm) -> ear pressure %.2f | ear layer target vol %.2f pitch %.2f, underwater loop pitch %.2f"),
				Submersion, ColumnDepth, RawPressure,
				EarPressureBaseVol * (0.15f + 0.50f * RawPressure), FMath::Lerp(1.0f, 0.70f, RawPressure), FMath::Lerp(1.0f, 0.88f, RawPressure));
		}
	}

	// ------------------------------------------------------------------ 2) Surface ring: streams and lakes
	bool bStreamFound = false;
	float StreamGain = 0.0f;
	float StreamBestDist = 0.0f;
	float StreamBestSpeed = 0.0f;
	FVector StreamBestLoc = FVector::ZeroVector;

	bool bLakeFound = false;
	float LakeGain = 0.0f;
	float LakeBestDist = 0.0f;
	FVector LakeBestLoc = FVector::ZeroVector;
	float LakeBestSurfaceZ = CamPos.Z;

	NearestCalmDistanceCm = 1.0e9f;
	NearestCalmSurfaceZcm = CamPos.Z;

	auto ConsiderColumn = [&](float X, float Y)
	{
		float SurfZ = 0.0f;
		uint8 Body = 0;
		float Speed = 0.0f;
		if (!Water.GetColumnSurface(X, Y, SurfZ, Body, Speed))
		{
			return;
		}
		const FVector Loc(X, Y, SurfZ + 25.0f);
		const float Dist = static_cast<float>(FVector::Dist(CamPos, Loc));
		const EExoWaterBody BodyE = static_cast<EExoWaterBody>(Body);

		const bool bFlowing = (BodyE == EExoWaterBody::Stream || BodyE == EExoWaterBody::River
			|| (Speed >= 15.0f && BodyE != EExoWaterBody::Waterfall));
		if (bFlowing)
		{
			// Stage 5.5: smootherstep distance gain - full within 150 cm, gentle fall, zero at 1500 cm.
			const float Gain = ExoWaterAudio::ComputeDistanceGain(Dist, 150.0f, 1500.0f);
			if (Gain > StreamGain)
			{
				StreamGain = Gain;
				StreamBestDist = Dist;
				StreamBestSpeed = FMath::Max(StreamBestSpeed, Speed);
				StreamBestLoc = Loc;
				bStreamFound = true;
			}
			return;
		}
		if (BodyE == EExoWaterBody::Waterfall)
		{
			return; // vertical falls are covered by the waterfall loop (UpdateWaterfallCandidate)
		}
		// Still / slow water: lake waves + frog habitat.
		const bool bCalm = Speed < 10.0f;
		if (bCalm)
		{
			if (Dist < NearestCalmDistanceCm)
			{
				NearestCalmDistanceCm = Dist;
				NearestCalmSurfaceZcm = SurfZ;
			}
			// Stage 5.5: smootherstep distance gain - full within 200 cm, gentle fall, zero at 2000 cm.
			float Gain = ExoWaterAudio::ComputeDistanceGain(Dist, 200.0f, 2000.0f);
			if (BodyE == EExoWaterBody::Underground)
			{
				Gain *= 0.6f;
			}
			if (Gain > LakeGain)
			{
				LakeGain = Gain;
				LakeBestDist = Dist;
				LakeBestLoc = Loc;
				LakeBestSurfaceZ = SurfZ;
				bLakeFound = true;
			}
		}
	};

	// Stage 5.5: 4th ring at 1600 cm so the lake's smooth 2 m audible radius is actually sampled before the
	// source drops out (the voice then releases over ~1.8 s instead of stepping at the 12 m ring edge).
	const float RingRadii[4] = { 400.0f, 800.0f, 1200.0f, 1600.0f };
	constexpr int32 NumRings = UE_ARRAY_COUNT(RingRadii);
	const int32 NumAngles = 16;
	ConsiderColumn(CamPos.X, CamPos.Y);
	for (int32 Ring = 0; Ring < NumRings; ++Ring)
	{
		const float Radius = RingRadii[Ring];
		const float AngleOffset = 0.5f * static_cast<float>(Ring) * (2.0f * PI / NumAngles);
		for (int32 a = 0; a < NumAngles; ++a)
		{
			const float Angle = AngleOffset + (2.0f * PI * static_cast<float>(a)) / static_cast<float>(NumAngles);
			ConsiderColumn(CamPos.X + FMath::Cos(Angle) * Radius, CamPos.Y + FMath::Sin(Angle) * Radius);
		}
	}

	bHasStream = bStreamFound && StreamGain > 0.0004f;
	StreamLocation = StreamBestLoc;
	StreamDistanceCm = StreamBestDist;
	StreamSpeedCmS = StreamBestSpeed;

	bHasLake = bLakeFound && LakeGain > 0.0004f;
	LakeLocation = LakeBestLoc;
	LakeDistanceCm = LakeBestDist;
	LakeSurfaceZcm = LakeBestSurfaceZ;

	// Stage 5.5: targets = lowered base volumes (see MakeVoiceDescs) x smooth distance gain.
	float StreamTarget = bHasStream ? ExoWaterAudio::ComputeDistanceGain(StreamBestDist, 150.0f, 1500.0f) * GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::Stream)).BaseVolume : 0.0f;
	float LakeTarget = 0.0f;
	if (bHasLake)
	{
		float LakeGainT = ExoWaterAudio::ComputeDistanceGain(LakeBestDist, 200.0f, 2000.0f);
		LakeTarget = LakeGainT * GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::LakeWaves)).BaseVolume;
	}
	if (bHasStream)
	{
		// River mouth / stream beside a lake: do not stack both surface beds at full level. Stage 5.5: the duck
		// factor blends smoothly between 600..850 cm instead of switching at 700 cm (no target step).
		LakeTarget *= FMath::Lerp(0.5f, 1.0f, SmoothStep01(600.0f, 850.0f, StreamBestDist));
	}
	const float StreamPitch = 0.92f + 0.18f * FMath::Clamp(StreamBestSpeed / 120.0f, 0.0f, 1.0f);
	const float LakePitch = 1.0f;

	// ------------------------------------------------------------------ 3) Waterfall source
	UpdateWaterfallCandidate(Water, CamPos, Water.GetSeed());
	float FallTarget = 0.0f;
	float FallGain = 0.0f;
	float FallPitch = 1.0f;
	if (bHasWaterfall)
	{
		// Stage 5.5: smootherstep distance gain - full within 450 cm, gentle fall, zero at 4600 cm.
		FallGain = ExoWaterAudio::ComputeDistanceGain(WaterfallDistanceCm, 450.0f, 4600.0f);
		if (FallGain > 0.0004f)
		{
			FallTarget = GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::Waterfall)).BaseVolume * FallGain;
			FallPitch = 0.97f + 0.06f * FMath::Clamp(WaterfallDistanceCm / 4600.0f, 0.0f, 1.0f);
		}
	}

	// ------------------------------------------------------------------ 4) Targets (loops + 2D underwater layers)
	const float UnderAmt = UnderwaterAmount; // smoothed crossfade from previous frames
	const float SurfaceScale = 1.0f - GWaterAudioUnderwaterDuck * UnderAmt; // 1 -> 0.20 while submerged
	SurfaceFactor = SurfaceScale;

	const float UnderwaterTarget = UnderAmt * GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::Underwater)).BaseVolume;
	const float UnderwaterPitch = FMath::Lerp(1.0f, 0.88f, EarPressure);
	const float EarTarget = UnderAmt * GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::EarPressure)).BaseVolume * (0.15f + 0.50f * EarPressure);
	const float EarPitch = FMath::Lerp(1.0f, 0.70f, EarPressure);

	auto SetLoopTarget = [&](EExoWaterAudioVoice Voice, float Volume, float Gain01, float Closeness01, float Pitch, const FVector* Location, bool bHasLocation)
	{
		const int32 i = static_cast<int32>(Voice);
		VoiceStates[i].TargetVolume = FMath::Clamp(Volume, 0.0f, 2.0f);
		VoiceStates[i].TargetGain = FMath::Clamp(Gain01, 0.0f, 1.0f);
		VoiceStates[i].TargetCloseness = FMath::Clamp(Closeness01, 0.0f, 1.0f);
		VoiceStates[i].TargetPitch = FMath::Clamp(Pitch, 0.25f, 3.0f);
		bVoiceHasLocation[i] = bHasLocation;
		if (Location)
		{
			VoiceTargetLocations[i] = *Location;
		}
	};

	SetLoopTarget(EExoWaterAudioVoice::Stream, StreamTarget * SurfaceScale, bHasStream ? StreamGain : 0.0f, bHasStream ? StreamGain : 0.0f, StreamPitch, &StreamLocation, bHasStream);
	SetLoopTarget(EExoWaterAudioVoice::LakeWaves, LakeTarget * SurfaceScale, bHasLake ? LakeGain : 0.0f, bHasLake ? LakeGain : 0.0f, LakePitch, &LakeLocation, bHasLake);
	SetLoopTarget(EExoWaterAudioVoice::Waterfall, FallTarget * SurfaceScale, bHasWaterfall ? FallGain : 0.0f, bHasWaterfall ? FallGain : 0.0f, FallPitch, &WaterfallLocation, bHasWaterfall);
	SetLoopTarget(EExoWaterAudioVoice::Underwater, UnderwaterTarget, UnderAmt, 1.0f, UnderwaterPitch, nullptr, false);
	SetLoopTarget(EExoWaterAudioVoice::EarPressure, EarTarget, UnderAmt, 1.0f, EarPitch, nullptr, false);

	// ------------------------------------------------------------------ 5) Frogs (quiet, random, near calm water)
	const bool bFrogHabitat = !bNowUnderwater && UnderAmt < 0.4f && NearestCalmDistanceCm < 2400.0f;
	if (bFrogHabitat)
	{
		if (!bFrogScheduleArmed)
		{
			bFrogScheduleArmed = true;
			NextFrogTime = WorldTime + static_cast<double>(Rng.FRandRange(1.0f, 2.5f));
		}
		else if (WorldTime >= NextFrogTime)
		{
			TriggerFrog(Water, CamPos, WorldTime);
			NextFrogTime = WorldTime + static_cast<double>(Rng.FRandRange(3.0f, 8.5f));
		}
	}
	else
	{
		bFrogScheduleArmed = false;
	}
}

void UExoWaterAudioSubsystem::UpdateWaterfallCandidate(UExoWaterSubsystem& Water, const FVector& CamPos, uint32 Seed)
{
	const double Now = CurrentWorldTime;

	// ---- Baseline hydrology grid scan around the camera at 2 Hz: a 5 m coarse grid over 61 m x 61 m (625 columns)
	//      plus a 1 m fine grid over 25 m x 25 m (625 columns, deduped by distance). Fall columns are only 1-4 m wide,
	//      so the coarse grid alone aliases in and out as the camera moves; the fine grid + 2.5 s hysteresis keeps
	//      the nearest fall locked while walking around it. ExoHydrology::SampleColumn is pure and tile-cached.
	if (Now >= NextWaterfallScanTime)
	{
		NextWaterfallScanTime = Now + 0.5;
		bBaselineFallFound = false;
		BaselineFallCells = 0;
		BaselineFallDistCm = 1.0e9f;
		auto ScanGrid = [&](float Step, float Radius)
		{
			const int32 N = FMath::FloorToInt(Radius / Step);
			for (int32 iy = -N; iy <= N; ++iy)
			{
				const float Y = CamPos.Y + static_cast<float>(iy) * Step;
				for (int32 ix = -N; ix <= N; ++ix)
				{
					const float X = CamPos.X + static_cast<float>(ix) * Step;
					const float D = static_cast<float>(FVector2D::Distance(FVector2D(CamPos.X, CamPos.Y), FVector2D(X, Y)));
					if (D > Radius || D >= BaselineFallDistCm)
					{
						continue;
					}
					const FExoHydroSample S = ExoHydrology::SampleColumn(Seed, X, Y);
					if (S.Type != EExoWaterBody::Waterfall)
					{
						continue;
					}
					++BaselineFallCells;
					BaselineFallDistCm = D;
					bBaselineFallFound = true;
					BaselineFallLocation = FVector(X, Y, S.SurfaceZcm);
				}
			}
		};
		ScanGrid(500.0f, 6000.0f);
		ScanGrid(100.0f, 1200.0f);
		if (bBaselineFallFound)
		{
			bHysteresisFallValid = true;
			HysteresisFallLocation = BaselineFallLocation;
			HysteresisFallDistCm = BaselineFallDistCm;
			HysteresisFallTime = Now;
		}
		else if (bHysteresisFallValid && (Now - HysteresisFallTime) <= 2.5)
		{
			// Keep the last known fall for one or two scans (narrow column slipped between samples).
			// Distance is recomputed from the current camera so a teleport cannot leave a ghost source behind.
			bBaselineFallFound = true;
			BaselineFallLocation = HysteresisFallLocation;
			BaselineFallDistCm = static_cast<float>(FVector2D::Distance(FVector2D(CamPos.X, CamPos.Y), FVector2D(HysteresisFallLocation.X, HysteresisFallLocation.Y)));
		}
		else
		{
			bHysteresisFallValid = false;
		}
	}

	// ---- Live simulation cells flagged CF_Waterfall inside the active region around the camera.
	bool bLiveFound = false;
	float LiveDist = 1.0e9f;
	FVector LiveLoc = FVector::ZeroVector;
	{
		TArray<FExoWaterCellView> Cells;
		const FBox Box(FVector(CamPos.X - 4800.0, CamPos.Y - 4800.0, CamPos.Z - 6000.0),
			FVector(CamPos.X + 4800.0, CamPos.Y + 4800.0, CamPos.Z + 4000.0));
		Water.CollectCellsInBox(Box, Cells);
		for (const FExoWaterCellView& C : Cells)
		{
			if (!C.bWaterfall)
			{
				continue;
			}
			// Ignore flagged cells that are far above/below the camera (e.g. deep-basin interior cells or
			// underground pockets in the active region): only falls within ~16 m below / 9 m above count.
			if (C.SurfaceZcm < CamPos.Z - 1600.0f || C.SurfaceZcm > CamPos.Z + 900.0f)
			{
				continue;
			}
			const FVector P = ExoWater::CellCenterCm(C.Cell);
			const float D = static_cast<float>(FVector2D::Distance(FVector2D(CamPos.X, CamPos.Y), FVector2D(P.X, P.Y)));
			if (D < LiveDist)
			{
				LiveDist = D;
				bLiveFound = true;
				LiveLoc = FVector(P.X, P.Y, C.SurfaceZcm);
			}
		}
	}

	const bool bBaselineNear = bBaselineFallFound && BaselineFallDistCm <= 4600.0f;
	const bool bUseLive = bLiveFound && (!bBaselineNear || LiveDist <= BaselineFallDistCm + 300.0f);
	if (bUseLive)
	{
		bHasWaterfall = LiveDist <= 4600.0f;
		WaterfallLocation = LiveLoc;
		WaterfallDistanceCm = LiveDist;
		WaterfallSource = FString::Printf(TEXT("live sim cell (CF_Waterfall) at (%.0f, %.0f, %.0f)"), LiveLoc.X, LiveLoc.Y, LiveLoc.Z);
	}
	else if (bBaselineNear)
	{
		bHasWaterfall = true;
		WaterfallLocation = BaselineFallLocation;
		WaterfallDistanceCm = BaselineFallDistCm;
		WaterfallSource = FString::Printf(TEXT("hydrology Waterfall column at (%.0f, %.0f, %.0f)"), BaselineFallLocation.X, BaselineFallLocation.Y, BaselineFallLocation.Z);
	}
	else
	{
		bHasWaterfall = false;
		WaterfallDistanceCm = 0.0f;
		WaterfallSource.Reset();
	}

	// Log once when a fall enters / leaves the 46 m audio radius or the representative cell moves > 5 m.
	if (bHasWaterfall != bWasWaterfallNear
		|| (bHasWaterfall && FVector::Dist2D(WaterfallLocation, LastLoggedFallLocation) > 500.0))
	{
		bWasWaterfallNear = bHasWaterfall;
		if (bHasWaterfall)
		{
			LastLoggedFallLocation = WaterfallLocation;
			UE_LOG(LogExoWaterAudio, Log, TEXT("waterfall source: %s, %.0f cm from camera (scan: %d hydrology fall columns, %s)"),
				*WaterfallSource, WaterfallDistanceCm, BaselineFallCells, bLiveFound ? TEXT("live cell available") : TEXT("no live fall cell"));
		}
		else
		{
			UE_LOG(LogExoWaterAudio, Log, TEXT("waterfall source out of range (> 46 m; scan found %d fall columns) - fall loop target 0"), BaselineFallCells);
		}
	}
}

void UExoWaterAudioSubsystem::TriggerFrog(UExoWaterSubsystem& Water, const FVector& CamPos, double WorldTime)
{
	int32 Slot = -1;
	for (int32 i = 0; i < 3; ++i)
	{
		if (!VoiceStates[static_cast<int32>(EExoWaterAudioVoice::Frog0) + i].bStarted)
		{
			Slot = i;
			break;
		}
	}
	if (Slot < 0)
	{
		UE_LOG(LogExoWaterAudio, Verbose, TEXT("frog: all 3 slots still busy - skipping this call"));
		return;
	}

	const int32 Variant = Rng.RandRange(0, 2);
	USoundWave* Croak = FrogSounds[Variant];
	if (!Croak)
	{
		Croak = LoadSoundAsset(ExoWaterAudio::FrogCroakNames[Variant]);
	}
	if (!Croak)
	{
		return;
	}
	FrogSounds[Variant] = Croak;

	// Random offset 4.5-18 m around the camera, near the water level.
	const float Angle = Rng.FRandRange(0.0f, 2.0f * PI);
	const float Radius = Rng.FRandRange(450.0f, 1800.0f);
	const float X = CamPos.X + FMath::Cos(Angle) * Radius;
	const float Y = CamPos.Y + FMath::Sin(Angle) * Radius;
	float Z = NearestCalmSurfaceZcm + Rng.FRandRange(10.0f, 45.0f);
	float SurfZ = 0.0f;
	uint8 Body = 0;
	float Speed = 0.0f;
	if (Water.GetColumnSurface(X, Y, SurfZ, Body, Speed)
		&& Speed < 30.0f && static_cast<EExoWaterBody>(Body) != EExoWaterBody::Waterfall
		&& FMath::Abs(SurfZ - NearestCalmSurfaceZcm) < 120.0f)
	{
		// Only accept a column whose surface is at the same level as the calm water beside the camera: deep
		// basins can contain partially filled / lower surface columns, and frogs must stay at the waterline.
		Z = SurfZ + Rng.FRandRange(5.0f, 30.0f);
	}
	const FVector Loc(X, Y, Z);
	const float DistToCam = static_cast<float>(FVector::Dist(CamPos, Loc));
	// Stage 5.5: quieter frogs (0.12-0.30 -> 0.08-0.19, ~-3.6 dB; the 0.16 base desc is the reference level).
	const float FrogBase = GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::Frog0)).BaseVolume; // 0.16
	const float Volume = FrogBase * Rng.FRandRange(0.50f, 1.19f);
	const float Pitch = Rng.FRandRange(0.90f, 1.10f);
	const float Duration = FMath::Max(0.3f, Croak->Duration);
	const int32 Voice = static_cast<int32>(EExoWaterAudioVoice::Frog0) + Slot;
	if (StartOneShot(Voice, Croak, Volume, Pitch, &Loc, WorldTime, Duration))
	{
		VoiceStates[Voice].SampleVariant = Variant + 1;
		LastFrogSpawnTime = WorldTime;
		UE_LOG(LogExoWaterAudio, Log,
			TEXT("frog croak '%s' at (%.0f, %.0f, %.0f), %.0f cm from camera, vol %.2f, pitch %.2f, slot %d (next in 3.0-8.5 s)"),
			ExoWaterAudio::FrogCroakNames[Variant], Loc.X, Loc.Y, Loc.Z, DistToCam, Volume, Pitch, Slot);
	}
}

void UExoWaterAudioSubsystem::TriggerDiveSplash(const FVector& CamPos, double WorldTime)
{
	if (!DiveSplashSound)
	{
		DiveSplashSound = LoadSoundAsset(ExoWaterAudio::DiveSplashName);
	}
	if (!DiveSplashSound)
	{
		return;
	}
	const float Pitch = Rng.FRandRange(0.96f, 1.04f);
	const float Volume = GetVoiceDesc(static_cast<int32>(EExoWaterAudioVoice::DiveSplash)).BaseVolume; // Stage 5.5: 0.60 (was 0.85)
	if (StartOneShot(static_cast<int32>(EExoWaterAudioVoice::DiveSplash), DiveSplashSound, Volume, Pitch, nullptr, WorldTime, DiveSplashSound->Duration))
	{
		UE_LOG(LogExoWaterAudio, Log, TEXT("splash: one-shot '%s' started (2D at the listener, vol %.2f, pitch %.2f)"), ExoWaterAudio::DiveSplashName, Volume, Pitch);
	}
}

bool UExoWaterAudioSubsystem::StartOneShot(int32 VoiceIndex, USoundWave* Sound, float Volume, float Pitch, const FVector* Location, double WorldTime, float DurationSeconds)
{
	if (!Sound || !VoiceComponents.IsValidIndex(VoiceIndex))
	{
		return false;
	}
	UAudioComponent* Comp = VoiceComponents[VoiceIndex];
	if (!Comp)
	{
		return false;
	}
	FExoWaterAudioVoiceState& S = VoiceStates[VoiceIndex];

	if (Comp->IsPlaying())
	{
		Comp->Stop();
	}
	Comp->SetSound(Sound);
	if (Location)
	{
		Comp->SetWorldLocation(*Location);
	}
	const float V = FMath::Clamp(Volume, 0.001f, 4.0f);
	const float P = FMath::Clamp(Pitch, 0.25f, 3.0f);
	Comp->SetVolumeMultiplier(V);
	Comp->SetPitchMultiplier(P);
	Comp->SetLowPassFilterEnabled(false);
	Comp->Play();

	S.bStarted = true;
	S.CurrentVolume = V;
	S.TargetVolume = V;
	S.CurrentGain = 1.0f;
	S.TargetGain = 1.0f;
	S.CurrentCloseness = 1.0f;
	S.TargetCloseness = 1.0f;
	S.AppliedVolume = V;
	S.CurrentPitch = P;
	S.TargetPitch = P;
	S.AppliedPitch = P;
	S.OneShotEndTime = WorldTime + static_cast<double>(DurationSeconds / FMath::Max(P, 0.25f)) + 0.30;
	S.StopDelay = 0.0f;
	S.bLowPassEnabled = false;
	S.AppliedLowPassHz = 20000.0f;
	return true;
}

// ===========================================================================
// Per-frame voice mixing
// ===========================================================================

void UExoWaterAudioSubsystem::UpdateVoiceVolumes(float Dt)
{
	const int32 NumLoopVoices = static_cast<int32>(EExoWaterAudioVoice::DiveSplash); // 0..4
	for (int32 i = 0; i < NumLoopVoices; ++i)
	{
		FExoWaterAudioVoiceState& S = VoiceStates[i];
		UAudioComponent* Comp = VoiceComponents.IsValidIndex(i) ? VoiceComponents[i].Get() : nullptr;
		const FExoWaterAudioVoiceDesc& Desc = GetVoiceDesc(i);
		const bool bIsAmbientSource = (i <= static_cast<int32>(EExoWaterAudioVoice::Waterfall));

		// Stage 5.5 smoothing: exponential gain followers (no linear slew, no steps).
		//   ambient source loops : attack tau 0.45 s (~90% in 1.04 s, ~95% in 1.35 s), release tau 0.60 s (~10% in 1.38 s, ~5% in 1.80 s)
		//   2D underwater / ear  : attack tau 0.22 s, release tau 0.32 s
		const float AttackTau = bIsAmbientSource ? GWaterLoopAttackTau : GWater2DAttackTau;
		const float ReleaseTau = bIsAmbientSource ? GWaterLoopReleaseTau : GWater2DReleaseTau;
		S.CurrentVolume = FMath::Clamp(ExoWaterAudio::StepGainEnvelope(S.CurrentVolume, S.TargetVolume, Dt, AttackTau, ReleaseTau), 0.0f, 2.0f);
		S.CurrentGain = FMath::Clamp(ExoWaterAudio::StepGainEnvelope(S.CurrentGain, S.TargetGain, Dt, AttackTau, ReleaseTau), 0.0f, 1.0f);
		S.CurrentCloseness = FMath::Clamp(ExoWaterAudio::StepGainEnvelope(S.CurrentCloseness, S.TargetCloseness, Dt, AttackTau, ReleaseTau), 0.0f, 1.0f);
		S.CurrentPitch = ExoWaterAudio::StepGainEnvelope(S.CurrentPitch, S.TargetPitch, Dt, GWaterPitchTau, GWaterPitchTau);

		if (!S.bStarted)
		{
			if (S.TargetVolume > GWaterVoiceStartGain && Comp)
			{
				USoundWave* Sound = LoadSoundAsset(Desc.SoundName);
				if (!Sound)
				{
					// Missing asset: load helper already logged once; keep the voice silent.
					S.TargetVolume = 0.0f;
					S.CurrentVolume = 0.0f;
					S.TargetGain = 0.0f;
					S.CurrentGain = 0.0f;
					continue;
				}
				Comp->SetSound(Sound);
				if (Desc.bSpatial && bVoiceHasLocation[i])
				{
					Comp->SetWorldLocation(VoiceTargetLocations[i]);
					S.LastLocation = VoiceTargetLocations[i];
				}
				// Always start from silence: the envelope fades the loop in over ~1.3 s (no audible switch-on).
				S.CurrentVolume = 0.0f;
				if (bIsAmbientSource)
				{
					S.CurrentGain = 0.0f;
					S.CurrentCloseness = 0.0f;
				}
				S.CurrentPitch = FMath::Clamp(S.CurrentPitch, 0.25f, 3.0f);
				Comp->SetVolumeMultiplier(GWaterAudioMinComponentVolume);
				Comp->SetPitchMultiplier(S.CurrentPitch);
				Comp->Play();
				S.bStarted = true;
				S.AppliedVolume = 0.0f;
				S.AppliedPitch = S.CurrentPitch;
				S.StopDelay = 0.0f;
				S.bLowPassEnabled = false;
				S.AppliedLowPassHz = -1.0f;
				UE_LOG(LogExoWaterAudio, Log,
					TEXT("voice START '%s' (%s, %s): target vol %.3f (gain %.2f -> follower tau attack %.2f s / release %.2f s), pitch %.2f, source (%.0f, %.0f, %.0f)"),
					Desc.Label, Desc.SoundName, Desc.bSpatial ? TEXT("spatial") : TEXT("2D"),
					S.TargetVolume, S.TargetGain, AttackTau, ReleaseTau, S.TargetPitch,
					VoiceTargetLocations[i].X, VoiceTargetLocations[i].Y, VoiceTargetLocations[i].Z);
			}
			continue;
		}

		if (Comp)
		{
			// Fine-grained volume application (threshold 0.0004 so quiet fades stay smooth in the mixer).
			if (FMath::Abs(S.CurrentVolume - S.AppliedVolume) > 0.0004f)
			{
				Comp->SetVolumeMultiplier(FMath::Max(S.CurrentVolume, GWaterAudioMinComponentVolume));
				S.AppliedVolume = S.CurrentVolume;
			}
			if (FMath::Abs(S.CurrentPitch - S.AppliedPitch) > 0.0015f)
			{
				Comp->SetPitchMultiplier(FMath::Clamp(S.CurrentPitch, 0.25f, 3.0f));
				S.AppliedPitch = S.CurrentPitch;
			}
			if (Desc.bSpatial && bVoiceHasLocation[i] && !VoiceTargetLocations[i].Equals(S.LastLocation, 1.0f))
			{
				Comp->SetWorldLocation(VoiceTargetLocations[i]);
				S.LastLocation = VoiceTargetLocations[i];
			}

			// Low-pass for surface voices (Stage 5.5): smooth distance low-pass (20 kHz near -> 3 kHz at the
			// audible radius: far water is both quieter and duller) combined with the underwater / ear-pressure
			// low-pass (520 Hz at full submersion, lower with depth pressure).
			if (bIsAmbientSource)
			{
				float Cutoff = ExoWaterAudio::ComputeDistanceLowPassHz(S.CurrentCloseness, GWaterDistanceLpfNearHz, GWaterDistanceLpfFarHz);
				if (UnderwaterAmount > 0.02f || EarPressure > 0.02f)
				{
					float UnderCutoff = FMath::Lerp(20000.0f, GWaterAudioUnderwaterLpfHz, FMath::Clamp(UnderwaterAmount, 0.0f, 1.0f));
					UnderCutoff /= (1.0f + 1.6f * FMath::Clamp(EarPressure, 0.0f, 1.0f));
					Cutoff = FMath::Min(Cutoff, UnderCutoff);
				}
				Cutoff = FMath::Clamp(Cutoff, 180.0f, 20000.0f);
				const bool bWantLpf = Cutoff < 19000.0f;
				ApplyVoiceLowPass(i, bWantLpf, Cutoff);
			}
		}

		// Fade-out completion: the exponential release brings the loop to inaudible first (target 0 -> ~1.8 s to
		// 5%), only then the component is stopped. A source that vanishes (region unload / out of range / waterfall
		// lost) therefore crossfades out smoothly instead of cutting.
		if (S.TargetVolume <= GWaterVoiceStartGain && S.CurrentVolume <= 0.0012f)
		{
			S.CurrentVolume = 0.0f;
			S.CurrentGain = 0.0f;
			S.StopDelay += Dt;
			if (S.StopDelay >= 0.30f)
			{
				if (Comp)
				{
					Comp->Stop();
				}
				UE_LOG(LogExoWaterAudio, Log, TEXT("voice STOP  '%s' (%s): target silent, released to 0"), Desc.Label, Desc.SoundName);
				S.bStarted = false;
				S.CurrentVolume = 0.0f;
				S.TargetVolume = 0.0f;
				S.CurrentGain = 0.0f;
				S.TargetGain = 0.0f;
				S.AppliedVolume = 0.0f;
				S.StopDelay = 0.0f;
				S.bLowPassEnabled = false;
				S.AppliedLowPassHz = -1.0f;
				if (Comp)
				{
					Comp->bEnableLowPassFilter = false;
					Comp->LowPassFilterFrequency = 20000.0f;
				}
			}
		}
		else
		{
			S.StopDelay = 0.0f;
		}
	}
}

void UExoWaterAudioSubsystem::UpdateOneShotVoices(double WorldTime)
{
	for (int32 i = static_cast<int32>(EExoWaterAudioVoice::DiveSplash); i < NumVoices; ++i)
	{
		FExoWaterAudioVoiceState& S = VoiceStates[i];
		if (!S.bStarted)
		{
			continue;
		}
		if (WorldTime >= S.OneShotEndTime)
		{
			UAudioComponent* Comp = VoiceComponents.IsValidIndex(i) ? VoiceComponents[i].Get() : nullptr;
			if (Comp)
			{
				Comp->Stop();
			}
			if (i >= static_cast<int32>(EExoWaterAudioVoice::Frog0))
			{
				UE_LOG(LogExoWaterAudio, Verbose, TEXT("one-shot slot %d ('%s') finished after %.2f s"), i, GetVoiceDesc(i).Label, static_cast<float>(S.OneShotEndTime));
			}
			S.bStarted = false;
			S.CurrentVolume = 0.0f;
			S.TargetVolume = 0.0f;
			S.AppliedVolume = 0.0f;
			S.OneShotEndTime = -1.0;
			S.SampleVariant = -1;
		}
	}
}

// ===========================================================================
// Public accessors / diagnostics
// ===========================================================================

float UExoWaterAudioSubsystem::GetVoiceVolume(EExoWaterAudioVoice Voice) const
{
	const int32 i = static_cast<int32>(Voice);
	return (i >= 0 && i < NumVoices) ? VoiceStates[i].CurrentVolume : 0.0f;
}

float UExoWaterAudioSubsystem::GetVoicePitch(EExoWaterAudioVoice Voice) const
{
	const int32 i = static_cast<int32>(Voice);
	return (i >= 0 && i < NumVoices) ? VoiceStates[i].CurrentPitch : 1.0f;
}

bool UExoWaterAudioSubsystem::IsVoiceStarted(EExoWaterAudioVoice Voice) const
{
	const int32 i = static_cast<int32>(Voice);
	return (i >= 0 && i < NumVoices) ? VoiceStates[i].bStarted : false;
}

int32 UExoWaterAudioSubsystem::GetStartedVoiceCount() const
{
	int32 Count = 0;
	for (int32 i = 0; i < NumVoices; ++i)
	{
		if (VoiceStates[i].bStarted)
		{
			++Count;
		}
	}
	return Count;
}

FString UExoWaterAudioSubsystem::BuildStatusString() const
{
	FString S = FString::Printf(
		TEXT("pool=%s underwater=%d submersion=%.0fcm column=%.0fcm pressure=%.2f(raw %.2f) uwCrossfade=%.2f surfaceScale=%.2f started=%d env=exp(attackTau %.2fs/2D %.2fs, releaseTau %.2fs/2D %.2fs; 90%% %.2fs/%.2fs)"),
		IsAudioPoolReady() ? TEXT("ready") : TEXT("none"),
		bCameraUnderwater ? 1 : 0, CurrentSubmersionCm, CurrentColumnDepthCm, EarPressure, RawEarPressure,
		UnderwaterAmount, SurfaceFactor, GetStartedVoiceCount(),
		GWaterLoopAttackTau, GWater2DAttackTau, GWaterLoopReleaseTau, GWater2DReleaseTau,
		GWaterLoopAttackTau * 2.3026f, GWaterLoopReleaseTau * 2.3026f);

	// Stage 5.5: status shows the smoothed gain envelope (current -> target) next to vol (current / target) + LPF.
	auto LoopText = [this](EExoWaterAudioVoice V) -> FString
	{
		const int32 i = static_cast<int32>(V);
		return FString::Printf(TEXT("%s[%s vol %.3f/%.3f gain %.2f->%.2f pitch %.2f%s]"), GetVoiceDesc(i).Label,
			VoiceStates[i].bStarted ? TEXT("on") : TEXT("off"), VoiceStates[i].CurrentVolume, VoiceStates[i].TargetVolume,
			VoiceStates[i].CurrentGain, VoiceStates[i].TargetGain, VoiceStates[i].CurrentPitch,
			VoiceStates[i].bLowPassEnabled ? *FString::Printf(TEXT(" lpf %.0fHz"), VoiceStates[i].AppliedLowPassHz) : TEXT(""));
	};

	S += FString::Printf(TEXT(" | stream dist=%.0fcm speed=%.0fcm/s"), bHasStream ? StreamDistanceCm : -1.0f, bHasStream ? StreamSpeedCmS : 0.0f);
	S += TEXT(" ") + LoopText(EExoWaterAudioVoice::Stream);
	S += FString::Printf(TEXT(" | lake dist=%.0fcm"), bHasLake ? LakeDistanceCm : -1.0f);
	S += TEXT(" ") + LoopText(EExoWaterAudioVoice::LakeWaves);
	S += FString::Printf(TEXT(" | waterfall dist=%.0fcm%s%s"), bHasWaterfall ? WaterfallDistanceCm : -1.0f,
		bHasWaterfall ? TEXT(" ") : TEXT(""), bHasWaterfall ? *WaterfallSource : TEXT("(none within 46 m)"));
	S += TEXT(" ") + LoopText(EExoWaterAudioVoice::Waterfall);
	S += TEXT(" | ") + LoopText(EExoWaterAudioVoice::Underwater);
	S += TEXT(" | ") + LoopText(EExoWaterAudioVoice::EarPressure);

	const int32 SplashIdx = static_cast<int32>(EExoWaterAudioVoice::DiveSplash);
	S += FString::Printf(TEXT(" | splash[%s vol %.2f]"), VoiceStates[SplashIdx].bStarted ? TEXT("on") : TEXT("off"), VoiceStates[SplashIdx].CurrentVolume);
	int32 FrogsOn = 0;
	for (int32 i = 0; i < 3; ++i)
	{
		const int32 V = static_cast<int32>(EExoWaterAudioVoice::Frog0) + i;
		if (VoiceStates[V].bStarted)
		{
			++FrogsOn;
		}
	}
	S += FString::Printf(TEXT(" | frogs active=%d/3 (calm water nearest %.0f cm)"), FrogsOn, NearestCalmDistanceCm > 1.0e6f ? -1.0f : NearestCalmDistanceCm);
	return S;
}

void UExoWaterAudioSubsystem::LogStatus(const TCHAR* Reason) const
{
	UE_LOG(LogExoWaterAudio, Log, TEXT("[%s] %s"), Reason ? Reason : TEXT("status"), *BuildStatusString());
}
