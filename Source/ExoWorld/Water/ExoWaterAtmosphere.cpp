#include "Water/ExoWaterAtmosphere.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Core/ExoLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "UObject/UnrealType.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoWaterRenderer.h"
#include "Water/ExoWaterSimulation.h"
#include "Water/ExoWaterTypes.h"

namespace
{
	const TCHAR* FogAreaClassPath = TEXT("/Game/FogArea/Blueprints/BP_FogArea.BP_FogArea_C");

	TAutoConsoleVariable<int32> CVarWaterMist(
		TEXT("Exo.Water.Mist"),
		1,
		TEXT("Lake / waterfall mist from /Game/FogArea/Blueprints/BP_FogArea around the camera (0 = off, 1 = on)."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarWaterMistRadius(
		TEXT("Exo.Water.MistRadius"),
		15000.0f,
		TEXT("Mist search radius around the camera in cm (clamped 3000..30000)."),
		ECVF_Default);

	// Runtime tuning knobs for the BP_FogArea data (negative = use the AExoWaterAtmosphere UPROPERTY defaults).
	TAutoConsoleVariable<float> CVarWaterMistDensity(
		TEXT("Exo.Water.MistDensity"),
		-1.0f,
		TEXT("Override BP_FogArea general_data.Density (base, before strength scaling; default -1 = FogDataDensity 0.55)."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterMistEmissive(
		TEXT("Exo.Water.MistEmissive"),
		-1.0f,
		TEXT("Multiplier on FogDataEmissive (0.050, 0.068, 0.080); default -1 = 1.0."),
		ECVF_Default);
	TAutoConsoleVariable<float> CVarWaterMistCoverage(
		TEXT("Exo.Water.MistCoverage"),
		-1.0f,
		TEXT("Override lake mist sphere radius / lake radius (default -1 = LakeMistCoverage 0.85)."),
		ECVF_Default);

	int32 HashTargetId(int32 A, int32 B, int32 Salt)
	{
		return static_cast<int32>(HashCombine(HashCombine(GetTypeHash(A), GetTypeHash(B)), GetTypeHash(Salt)));
	}

	void HandleAtmosphereStatsCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* W = World;
		if (!W && GEngine)
		{
			W = GEngine->GetWorldContexts().Num() > 0 ? GEngine->GetWorldContexts()[0].World() : nullptr;
		}
		if (!W)
		{
			return;
		}
		AExoWaterAtmosphere* Atmo = AExoWaterAtmosphere::FindForWorld(W);
		if (!Atmo)
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphereStats: no AExoWaterAtmosphere in this world."));
			return;
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphereStats: active=%d spawnedTotal=%d slots=%d (Exo.Water.Mist=%d radius=%.0f cm)."),
			Atmo->GetActiveMistCount(), Atmo->GetSpawnedTotal(), Atmo->GetSlots().Num(),
			CVarWaterMist.GetValueOnGameThread(), CVarWaterMistRadius.GetValueOnGameThread());
		const TArray<FExoWaterMistSlot>& Slots = Atmo->GetSlots();
		for (int32 i = 0; i < Slots.Num(); ++i)
		{
			const FExoWaterMistSlot& S = Slots[i];
			UE_LOG(LogExoRender, Log, TEXT("  slot %d: actor=%s target=%d lake=%d alpha=%.2f loc=(%.0f, %.0f, %.0f) scale=%.2f strength=%.2f"),
				i, S.Actor ? *S.Actor->GetName() : TEXT("<none>"), S.bHasTarget ? 1 : 0, S.bLake ? 1 : 0, S.CurrentAlpha,
				S.Location.X, S.Location.Y, S.Location.Z, S.TargetScale, S.TargetStrength);
		}
	}

	void LogSlotDiagnostics(const FExoWaterMistSlot& S)
	{
		AActor* Actor = S.Actor;
		if (!Actor)
		{
			return;
		}
		const FVector Loc = Actor->GetActorLocation();
		const FVector Sc = Actor->GetActorScale3D();
		for (UActorComponent* Comp : Actor->GetComponents())
		{
			UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp);
			if (!Prim)
			{
				continue;
			}
			const FBoxSphereBounds Bounds = Prim->Bounds;
			FString Params;
			if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Prim->GetMaterial(0)))
			{
				float Density = -1.0f, GlobalWind = -1.0f, MaskMargin = -1.0f, NoiseInt = -1.0f;
				FLinearColor Emissive(0, 0, 0, 0), Base(0, 0, 0, 0);
				MID->GetScalarParameterValue(FName(TEXT("Density")), Density);
				MID->GetScalarParameterValue(FName(TEXT("Global Wind")), GlobalWind);
				MID->GetScalarParameterValue(FName(TEXT("Mask Margin")), MaskMargin);
				MID->GetScalarParameterValue(FName(TEXT("Base Noise Intensity")), NoiseInt);
				MID->GetVectorParameterValue(FName(TEXT("Emissive Color")), Emissive);
				MID->GetVectorParameterValue(FName(TEXT("Base Color")), Base);
				Params = FString::Printf(TEXT(" | MID Density=%.3f GlobalWind=%.2f MaskMargin=%.2f NoiseInt=%.2f Emissive=(%.3f,%.3f,%.3f) Base=(%.2f,%.2f,%.2f)"),
					Density, GlobalWind, MaskMargin, NoiseInt, Emissive.R, Emissive.G, Emissive.B, Base.R, Base.G, Base.B);
			}
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   slot actor '%s' hidden=%d loc=(%.0f, %.0f, %.0f) scale=%.2f | %s '%s' visible=%d boundsOrigin=(%.0f, %.0f, %.0f) extent=(%.0f, %.0f, %.0f) mat=%s%s"),
				*Actor->GetName(), Actor->IsHidden() ? 1 : 0, Loc.X, Loc.Y, Loc.Z, Sc.X,
				*Prim->GetClass()->GetName(), *Prim->GetName(), Prim->IsVisible() ? 1 : 0,
				Bounds.Origin.X, Bounds.Origin.Y, Bounds.Origin.Z, Bounds.BoxExtent.X, Bounds.BoxExtent.Y, Bounds.BoxExtent.Z,
				Prim->GetMaterial(0) ? *Prim->GetMaterial(0)->GetPathName() : TEXT("<none>"), *Params);
		}
	}

	FAutoConsoleCommandWithWorldAndArgs GExoWaterAtmosphereStatsCmd(
		TEXT("ExoWaterAtmosphereStats"),
		TEXT("Log the lake/waterfall mist pool state (slots, targets, alpha)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleAtmosphereStatsCommand));
}

// ===========================================================================
// AExoWaterAtmosphere
// ===========================================================================
AExoWaterAtmosphere::AExoWaterAtmosphere()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickInterval = 1.0f;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);

	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("AtmoRoot"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);
}

AExoWaterAtmosphere* AExoWaterAtmosphere::FindForWorld(const UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	for (TActorIterator<AExoWaterAtmosphere> It(World); It; ++It)
	{
		return *It;
	}
	return nullptr;
}

AExoWaterAtmosphere* AExoWaterAtmosphere::EnsureForWorld(UWorld* World)
{
	if (!World)
	{
		return nullptr;
	}
	if (World->IsNetMode(NM_DedicatedServer) || !FApp::CanEverRender())
	{
		return nullptr;
	}
	if (AExoWaterAtmosphere* Existing = FindForWorld(World))
	{
		return Existing;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	AExoWaterAtmosphere* Actor = World->SpawnActor<AExoWaterAtmosphere>(AExoWaterAtmosphere::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (Actor)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: spawned actor for world %s (net mode %d), pool=%d, search radius %.0f m."),
			*World->GetName(), static_cast<int32>(World->GetNetMode()), Actor->MaxMistActors, Actor->MistSearchRadiusCm * 0.01f);
	}
	else
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: failed to spawn actor for world %s."), *World->GetName());
	}
	return Actor;
}

void AExoWaterAtmosphere::BeginPlay()
{
	Super::BeginPlay();
	Slots.SetNum(FMath::Clamp(MaxMistActors, 1, 8));
	for (FExoWaterMistSlot& S : Slots)
	{
		S.Actor = nullptr;
	}
	LastLogTime = FPlatformTime::Seconds();
}

void AExoWaterAtmosphere::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	for (FExoWaterMistSlot& S : Slots)
	{
		if (S.Actor)
		{
			S.Actor->Destroy();
			S.Actor = nullptr;
		}
	}
	Super::EndPlay(EndPlayReason);
}

void AExoWaterAtmosphere::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this))
	{
		UpdateAtmosphere(Water, DeltaSeconds, false);
	}
	else
	{
		UpdateAtmosphere(nullptr, DeltaSeconds, false);
	}
}

int32 AExoWaterAtmosphere::GetActiveMistCount() const
{
	int32 Count = 0;
	for (const FExoWaterMistSlot& S : Slots)
	{
		if (S.Actor && S.CurrentAlpha > 0.02f)
		{
			++Count;
		}
	}
	return Count;
}

bool AExoWaterAtmosphere::GetCameraLocation(UWorld* World, FVector& OutLocation)
{
	if (APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr)
	{
		if (PC->PlayerCameraManager)
		{
			OutLocation = PC->PlayerCameraManager->GetCameraLocation();
			return true;
		}
	}
	return false;
}

UClass* AExoWaterAtmosphere::GetFogAreaClass()
{
	if (bFogClassResolved)
	{
		return FogAreaClass;
	}
	bFogClassResolved = true;
	UClass* Loaded = LoadClass<AActor>(nullptr, FogAreaClassPath);
	if (!Loaded)
	{
		Loaded = StaticLoadClass(AActor::StaticClass(), nullptr, FogAreaClassPath);
	}
	FogAreaClass = Loaded;
	if (Loaded)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: loaded FogArea Blueprint class %s (super %s, native %d)."),
			*Loaded->GetPathName(), Loaded->GetSuperClass() ? *Loaded->GetSuperClass()->GetName() : TEXT("?"), Loaded->IsNative() ? 1 : 0);
	}
	else
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: could not load %s - lake/waterfall mist disabled."), FogAreaClassPath);
	}
	return FogAreaClass;
}

void AExoWaterAtmosphere::CollectTargets(UWorld* World, UExoWaterSubsystem* Water, TArray<FExoWaterMistTarget>& OutTargets) const
{
	OutTargets.Reset();
	if (!World || !Water || !Water->IsWorldInitialized())
	{
		return;
	}
	FVector Camera = FVector::ZeroVector;
	if (!GetCameraLocation(World, Camera))
	{
		Camera = Water->GetFocusCm();
	}
	const float Radius = FMath::Clamp(FMath::Min(MistSearchRadiusCm, CVarWaterMistRadius.GetValueOnGameThread()), 1000.0f, 40000.0f);
	const double RadiusSq = static_cast<double>(Radius) * Radius;

	// --- 1. Waterfall wisps from the renderer's drop-face markers (strong drops only).
	int32 WispCount = 0;
	if (const AExoWaterWorldActor* Renderer = AExoWaterWorldActor::FindForWorld(World))
	{
		struct FWispCand
		{
			const FExoWaterfallMarker* Marker;
			double DistSq;
		};
		TArray<FWispCand> Cands;
		for (const FExoWaterfallMarker& M : Renderer->GetWaterfallMarkers())
		{
			if (M.Strength < 0.30f)
			{
				continue;
			}
			const double DX = M.Location.X - Camera.X;
			const double DY = M.Location.Y - Camera.Y;
			const double D2 = DX * DX + DY * DY;
			if (D2 <= RadiusSq)
			{
				Cands.Add({ &M, D2 });
			}
		}
		Cands.Sort([](const FWispCand& A, const FWispCand& B) { return A.Marker->Strength > B.Marker->Strength; });
		const int32 WantWisps = FMath::Clamp(FMath::Min(MaxWaterfallWisps, MaxMistActors), 0, MaxMistActors);
		TArray<FVector2D> PickedXY;
		for (int32 i = 0; i < Cands.Num() && WispCount < WantWisps; ++i)
		{
			const FExoWaterfallMarker& M = *Cands[i].Marker;
			// Drop faces along the same fall are only 1 m apart: merge markers within 4.5 m so one fall gets one wisp.
			const FVector2D XY(M.Location.X, M.Location.Y);
			bool bTooClose = false;
			for (const FVector2D& Other : PickedXY)
			{
				if (FVector2D::DistSquared(XY, Other) < FMath::Square(450.0))
				{
					bTooClose = true;
					break;
				}
			}
			if (bTooClose)
			{
				continue;
			}
			PickedXY.Add(XY);
			FExoWaterMistTarget T;
			T.Location = FVector(M.Location.X, M.Location.Y, M.Location.Z + WaterfallWispHeightCm);
			T.Scale = FMath::Clamp(WaterfallWispRadiusCm / FMath::Max(MistMeshBaseRadiusCm, 1.0f), MistScaleMin, MistScaleMax);
			T.Strength = FMath::Lerp(0.65f, 1.0f, FMath::Clamp(M.Strength, 0.0f, 1.0f));
			T.bLake = false;
			T.Id = HashTargetId(FMath::RoundToInt(M.Location.X / 50.0), FMath::RoundToInt(M.Location.Y / 50.0), 0x5F3A);
			OutTargets.Add(T);
			++WispCount;
		}
	}

	// --- 2. Baseline lakes near the camera (subsystem list, hydrology fallback).
	TArray<ExoHydrology::FDebugLake> Lakes;
	const FBox2D Box(FVector2D(Camera.X - Radius, Camera.Y - Radius), FVector2D(Camera.X + Radius, Camera.Y + Radius));
	Water->CollectLakesInBox(Box, Lakes);
	if (Lakes.Num() == 0)
	{
		ExoHydrology::CollectLakesInBox(Water->GetSeed(), Box, Lakes);
	}
	struct FLakeCand
	{
		const ExoHydrology::FDebugLake* Lake;
		double DistSq;
	};
	TArray<FLakeCand> LakeCands;
	for (const ExoHydrology::FDebugLake& L : Lakes)
	{
		if (L.RadiusCm < LakeMinRadiusCm || !FMath::IsFinite(L.SurfaceZcm))
		{
			continue;
		}
		const double DX = L.CenterCm.X - Camera.X;
		const double DY = L.CenterCm.Y - Camera.Y;
		const double D2 = DX * DX + DY * DY;
		if (D2 <= RadiusSq)
		{
			LakeCands.Add({ &L, D2 });
		}
	}
	LakeCands.Sort([](const FLakeCand& A, const FLakeCand& B) { return A.DistSq < B.DistSq; });

	for (int32 i = 0; i < LakeCands.Num() && OutTargets.Num() < MaxMistActors; ++i)
	{
		const ExoHydrology::FDebugLake& L = *LakeCands[i].Lake;
		FExoWaterMistTarget T;
		T.Location = FVector(L.CenterCm.X, L.CenterCm.Y, static_cast<double>(L.SurfaceZcm) + LakeHeightAboveSurfaceCm);
		const float CoverageOverride = CVarWaterMistCoverage.GetValueOnGameThread();
		const float Coverage = CoverageOverride > 0.0f ? CoverageOverride : LakeMistCoverage;
		T.Scale = FMath::Clamp((L.RadiusCm * Coverage) / FMath::Max(MistMeshBaseRadiusCm, 1.0f), MistScaleMin, MistScaleMax);
		T.Strength = FMath::Clamp(L.RadiusCm / 3000.0f, 0.5f, 1.0f);
		T.bLake = true;
		T.Id = HashTargetId(FMath::RoundToInt(L.CenterCm.X / 100.0), FMath::RoundToInt(L.CenterCm.Y / 100.0), 0x1A4E);
		OutTargets.Add(T);
	}
}

AActor* AExoWaterAtmosphere::SpawnFogActor(const FVector& Location, float Scale, float Strength)
{
	UWorld* World = GetWorld();
	UClass* Cls = GetFogAreaClass();
	if (!World || !Cls)
	{
		return nullptr;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	Params.bNoFail = true;
	Params.Owner = this;
	AActor* Actor = World->SpawnActor<AActor>(Cls, Location, FRotator::ZeroRotator, Params);
	if (!Actor)
	{
		UE_LOG(LogExoRender, Error, TEXT("ExoWaterAtmosphere: SpawnActor(%s) failed at (%.0f, %.0f, %.0f)."), FogAreaClassPath, Location.X, Location.Y, Location.Z);
		return nullptr;
	}
	++SpawnedTotal;
	Actor->SetCanBeDamaged(false);
	Actor->SetActorEnableCollision(false);
	// BP_FogArea's Mesh is Static by default; the mist pool moves/scales actors every tick, so switch every scene
	// component to Movable first (removes the "Mesh has to be 'Movable' if you'd like to move" warning).
	for (UActorComponent* Comp : Actor->GetComponents())
	{
		if (USceneComponent* Scene = Cast<USceneComponent>(Comp))
		{
			if (Scene->Mobility != EComponentMobility::Movable)
			{
				Scene->SetMobility(EComponentMobility::Movable);
			}
		}
	}
	Actor->SetActorHiddenInGame(true);
	Actor->SetActorScale3D(FVector(0.02f));
	Actor->SetActorLocation(Location, false, nullptr, ETeleportType::TeleportPhysics);
	LogFogActorDiagnostics(Actor);
	ApplyFogGeneralData(Actor, Strength);
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: spawned BP_FogArea #%d '%s' at (%.0f, %.0f, %.0f) scale %.2f strength %.2f."),
		SpawnedTotal, *Actor->GetName(), Location.X, Location.Y, Location.Z, Scale, Strength);
	return Actor;
}

void AExoWaterAtmosphere::LogFogActorDiagnostics(AActor* Actor)
{
	if (bLoggedSpawnDiagnostics || !Actor)
	{
		return;
	}
	bLoggedSpawnDiagnostics = true;
	UClass* Cls = Actor->GetClass();
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: BP_FogArea diagnostics: actor '%s' class %s, %d component(s)."), *Actor->GetName(), *Cls->GetPathName(), Actor->GetComponents().Num());
	for (UActorComponent* Comp : Actor->GetComponents())
	{
		if (!Comp)
		{
			continue;
		}
		FString MatInfo;
		if (UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp))
		{
			const int32 NumMats = Prim->GetNumMaterials();
			for (int32 m = 0; m < NumMats; ++m)
			{
				UMaterialInterface* Mat = Prim->GetMaterial(m);
				MatInfo += FString::Printf(TEXT(" mat%d=%s"), m, Mat ? *Mat->GetPathName() : TEXT("<none>"));
			}
		}
		UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   component '%s' (%s)%s"), *Comp->GetName(), *Comp->GetClass()->GetName(), *MatInfo);
	}
	FString DataFuncs;
	for (TFieldIterator<UFunction> It(Cls); It; ++It)
	{
		const FString Name = It->GetName();
		if (Name.Contains(TEXT("Data")) || Name.Contains(TEXT("Shape")) || Name.Contains(TEXT("Noise")))
		{
			DataFuncs += Name + TEXT(" ");
		}
	}
	UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere:   BP data functions: %s"), DataFuncs.IsEmpty() ? TEXT("<none>") : *DataFuncs);
}

void AExoWaterAtmosphere::ApplyFogGeneralData(AActor* Actor, float Strength)
{
	if (!bTuneFogData || !Actor)
	{
		return;
	}
	UFunction* Func = Actor->GetClass()->FindFunctionByName(FName(TEXT("SetGeneralData")));
	if (!Func)
	{
		if (!bLoggedMissingFunction)
		{
			bLoggedMissingFunction = true;
			UE_LOG(LogExoRender, Warning, TEXT("ExoWaterAtmosphere: BP_FogArea has no SetGeneralData UFUNCTION; keeping pack default fog general data."));
		}
		return;
	}
	FStructProperty* StructProp = nullptr;
	for (TFieldIterator<FProperty> It(Func); It; ++It)
	{
		if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			StructProp = CastField<FStructProperty>(*It);
			if (StructProp)
			{
				break;
			}
		}
	}
	if (!StructProp || !StructProp->Struct)
	{
		return;
	}
	void* Parms = FMemory::Malloc(FMath::Max<int32>(Func->ParmsSize, 16), 16);
	FMemory::Memzero(Parms, Func->ParmsSize);
	void* StructPtr = StructProp->ContainerPtrToValuePtr<void>(Parms);
	StructProp->Struct->InitializeStruct(StructPtr);

	const float DensityOverride = CVarWaterMistDensity.GetValueOnGameThread();
	const float EmissiveMul = CVarWaterMistEmissive.GetValueOnGameThread();
	const float BaseDensity = DensityOverride >= 0.0f ? DensityOverride : FogDataDensity;
	const float Density = BaseDensity * FMath::Clamp(Strength, 0.2f, 1.5f);
	FLinearColor Emissive = FogDataEmissive;
	if (EmissiveMul >= 0.0f)
	{
		Emissive.R *= EmissiveMul;
		Emissive.G *= EmissiveMul;
		Emissive.B *= EmissiveMul;
	}
	// Field names are matched loosely (case/underscore insensitive) so Blueprint struct member renaming stays safe.
	for (TFieldIterator<FProperty> Fit(StructProp->Struct); Fit; ++Fit)
	{
		FProperty* Prop = *Fit;
		FString Key = Prop->GetName().ToLower();
		Key.ReplaceInline(TEXT("_"), TEXT(""));
		if (FFloatProperty* FP = CastField<FFloatProperty>(Prop))
		{
			float* Dst = FP->ContainerPtrToValuePtr<float>(StructPtr);
			if (Key.Contains(TEXT("density"))) { *Dst = Density; }
			else if (Key.Contains(TEXT("wind")) && Key.Contains(TEXT("speed"))) { *Dst = FogDataWindSpeed; }
			else if (Key.Contains(TEXT("margin"))) { *Dst = FogDataMaskMargin; }
		}
		else if (FDoubleProperty* DP = CastField<FDoubleProperty>(Prop))
		{
			double* Dst = DP->ContainerPtrToValuePtr<double>(StructPtr);
			if (Key.Contains(TEXT("density"))) { *Dst = Density; }
			else if (Key.Contains(TEXT("wind")) && Key.Contains(TEXT("speed"))) { *Dst = FogDataWindSpeed; }
			else if (Key.Contains(TEXT("margin"))) { *Dst = FogDataMaskMargin; }
		}
		else if (FStructProperty* SP = CastField<FStructProperty>(Prop))
		{
			if (SP->Struct == TBaseStructure<FLinearColor>::Get())
			{
				FLinearColor* Dst = SP->ContainerPtrToValuePtr<FLinearColor>(StructPtr);
				if (Key.Contains(TEXT("emissive"))) { *Dst = Emissive; }
				else if (Key.Contains(TEXT("base")) && Key.Contains(TEXT("color"))) { *Dst = FogDataBaseColor; }
			}
		}
	}
	Actor->ProcessEvent(Func, Parms);
	StructProp->Struct->DestroyStruct(StructPtr);
	FMemory::Free(Parms);
}

void AExoWaterAtmosphere::UpdateAtmosphere(UExoWaterSubsystem* Water, float DeltaSeconds, bool bForce)
{
	const double Start = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const int32 WantSlots = FMath::Clamp(MaxMistActors, 1, 8);
	if (Slots.Num() != WantSlots)
	{
		const int32 OldNum = Slots.Num();
		Slots.SetNum(WantSlots);
		for (int32 i = OldNum; i < WantSlots; ++i)
		{
			Slots[i].Actor = nullptr;
		}
	}
	const float Dt = bForce ? 1.0f : FMath::Clamp(DeltaSeconds, 0.0f, 2.0f);
	const bool bEnabled = CVarWaterMist.GetValueOnGameThread() != 0;

	// --- 1. Desired targets.
	TArray<FExoWaterMistTarget> Targets;
	if (bEnabled && Water)
	{
		CollectTargets(World, Water, Targets);
	}
	LastTargetCount = Targets.Num();

	// --- 2. Keep existing actors attached to the same target (dedupe by id).
	TArray<bool> Claimed;
	Claimed.SetNumZeroed(Targets.Num());
	for (FExoWaterMistSlot& S : Slots)
	{
		S.bHasTarget = false;
		if (!S.Actor)
		{
			continue;
		}
		for (int32 t = 0; t < Targets.Num(); ++t)
		{
			if (!Claimed[t] && Targets[t].Id == S.TargetId && Targets[t].bLake == S.bLake)
			{
				Claimed[t] = true;
				S.bHasTarget = true;
				S.TargetLocation = Targets[t].Location;
				S.TargetScale = Targets[t].Scale;
				S.TargetStrength = Targets[t].Strength;
				break;
			}
		}
	}

	// --- 3. Assign unclaimed targets to empty or fully faded slots (never steal a visible mist).
	for (int32 t = 0; t < Targets.Num(); ++t)
	{
		if (Claimed[t])
		{
			continue;
		}
		const FExoWaterMistTarget& T = Targets[t];
		int32 BestSlot = INDEX_NONE;
		float BestAlpha = 0.06f; // only slots that are empty or already faded out
		for (int32 i = 0; i < Slots.Num(); ++i)
		{
			FExoWaterMistSlot& S = Slots[i];
			if (S.bHasTarget)
			{
				continue;
			}
			if (!S.Actor)
			{
				BestSlot = i;
				BestAlpha = -1.0f;
				break;
			}
			if (S.CurrentAlpha < BestAlpha)
			{
				BestSlot = i;
				BestAlpha = S.CurrentAlpha;
			}
		}
		if (BestSlot == INDEX_NONE)
		{
			continue;
		}
		FExoWaterMistSlot& S = Slots[BestSlot];
		Claimed[t] = true;
		if (!S.Actor)
		{
			S.Actor = SpawnFogActor(T.Location, T.Scale, T.Strength);
			if (!S.Actor)
			{
				continue;
			}
			S.CurrentAlpha = 0.0f;
			S.Location = T.Location;
			S.AppliedStrength = T.Strength;
			S.Actor->SetActorLocation(T.Location, false, nullptr, ETeleportType::TeleportPhysics);
			S.Actor->SetActorScale3D(FVector(0.02f));
			S.Actor->SetActorHiddenInGame(true);
		}
		else
		{
			// Reuse a faded-out actor: snap it to the new place hidden, then fade in.
			S.Location = T.Location;
			S.CurrentAlpha = 0.0f;
			S.AppliedStrength = -1.0f;
			S.Actor->SetActorHiddenInGame(true);
			S.Actor->SetActorLocation(T.Location, false, nullptr, ETeleportType::TeleportPhysics);
			S.Actor->SetActorScale3D(FVector(0.02f));
		}
		S.bHasTarget = true;
		S.bLake = T.bLake;
		S.TargetId = T.Id;
		S.TargetLocation = T.Location;
		S.TargetScale = T.Scale;
		S.TargetStrength = T.Strength;
	}

	// --- 4. Advance fades / positions / scales.
	const float FadeRate = 1.0f / FMath::Max(FadeSeconds, 0.1f);
	for (FExoWaterMistSlot& S : Slots)
	{
		if (!S.Actor)
		{
			S.CurrentAlpha = 0.0f;
			continue;
		}
		S.CurrentAlpha = FMath::FInterpConstantTo(S.CurrentAlpha, S.bHasTarget ? 1.0f : 0.0f, Dt, FadeRate);
		if (!S.bHasTarget && S.CurrentAlpha <= 0.02f)
		{
			S.CurrentAlpha = 0.0f;
			S.Actor->SetActorHiddenInGame(true);
			continue;
		}
		if (S.bHasTarget && FMath::Abs(S.AppliedStrength - S.TargetStrength) > 0.08f)
		{
			ApplyFogGeneralData(S.Actor, S.TargetStrength);
			S.AppliedStrength = S.TargetStrength;
		}
		if (S.bHasTarget)
		{
			S.Location = S.TargetLocation;
		}
		const float Scale = FMath::Max(S.TargetScale * S.CurrentAlpha, 0.02f);
		const bool bShouldHide = S.CurrentAlpha <= 0.03f;
		if (S.Actor->IsHidden() != bShouldHide)
		{
			S.Actor->SetActorHiddenInGame(bShouldHide);
		}
		if (!bShouldHide)
		{
			S.Actor->SetActorLocation(S.Location, false, nullptr, ETeleportType::TeleportPhysics);
			S.Actor->SetActorScale3D(FVector(Scale));
		}
	}

	LastUpdateMs = (FPlatformTime::Seconds() - Start) * 1000.0;
		if (bForce || (FPlatformTime::Seconds() - LastLogTime >= 20.0 && LastTargetCount > 0))
		{
			LastLogTime = FPlatformTime::Seconds();
			UE_LOG(LogExoRender, Log, TEXT("ExoWaterAtmosphere: targets=%d active=%d spawnedTotal=%d update=%.3f ms."),
				LastTargetCount, GetActiveMistCount(), SpawnedTotal, LastUpdateMs);
			if (DiagnosticsLoggedCount == 0)
			{
				DiagnosticsLoggedCount = 1;
				for (const FExoWaterMistSlot& S : Slots)
				{
					LogSlotDiagnostics(S);
				}
			}
		}
}
