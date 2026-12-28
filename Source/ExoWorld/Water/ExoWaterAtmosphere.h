#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ExoWaterAtmosphere.generated.h"

class UExoWaterSubsystem;

/**
 * Stage 3 - lake / waterfall mist & fog using the user-supplied /Game/FogArea pack (Agent A4).
 * See WATER_RENDERING.md "FogArea integration".
 *
 * AExoWaterAtmosphere is a local-only, visual-only actor (spawned by AExoWorldEnvironment::BeginPlay via
 * EnsureForWorld; never on dedicated servers / null RHI). It ticks at ~1 Hz and:
 *   1. collects baseline lakes within MistSearchRadiusCm of the camera through
 *      UExoWaterSubsystem::CollectLakesInBox (with an ExoHydrology::CollectLakesInBox fallback) and strong
 *      waterfall markers from AExoWaterWorldActor::GetWaterfallMarkers();
 *   2. keeps a small pool (MaxMistActors, default 6) of /Game/FogArea/Blueprints/BP_FogArea actors positioned over
 *      lake centres (Z = lake surface + LakeHeightAboveSurfaceCm, uniformly scaled radius / MistScaleDivisor clamped
 *      to [MistScaleMin, MistScaleMax]) and as smaller wisps at waterfall plunge points;
 *   3. dedupes by target id (same lake keeps its actor), retargets free/wisp slots, and fades actors in/out by
 *      scaling + hiding so nothing pops; out-of-range slots are released.
 *
 * The pack's BP is a Blueprint actor whose meshes / dynamic material instances are created at runtime and driven
 * by a few struct properties; from C++ we configure it through its own BlueprintCallable setter UFUNCTIONs
 * (SetGeneralData / SetNoiseData...) via reflection + ProcessEvent, so the pack's material reaction (volume
 * material M_FogArea, additive, scene-colour-after-tonemapping) stays intact.
 */
struct FExoWaterMistTarget
{
	FVector Location = FVector::ZeroVector;
	float Scale = 1.0f;
	float Strength = 1.0f;
	bool bLake = true;
	int32 Id = 0;
};

/** Pooled BP_FogArea slot. */
USTRUCT()
struct FExoWaterMistSlot
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TObjectPtr<AActor> Actor = nullptr;

	FVector Location = FVector::ZeroVector;
	FVector TargetLocation = FVector::ZeroVector;
	float TargetScale = 1.0f;
	float TargetStrength = 1.0f;
	float AppliedStrength = -1.0f;
	/** 0..1 faded scale factor. */
	float CurrentAlpha = 0.0f;
	bool bHasTarget = false;
	bool bLake = true;
	int32 TargetId = 0;
};

UCLASS()
class EXOWORLD_API AExoWaterAtmosphere : public AActor
{
	GENERATED_BODY()

public:
	AExoWaterAtmosphere();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

	/** Returns the atmosphere actor for World, spawning it locally when missing (null on dedicated server / null RHI). */
	static AExoWaterAtmosphere* EnsureForWorld(UWorld* World);
	static AExoWaterAtmosphere* FindForWorld(const UWorld* World);

	/** One atmosphere update; called from Tick at ~1 Hz (public so tests/tools can force a refresh). */
	void UpdateAtmosphere(UExoWaterSubsystem* Water, float DeltaSeconds, bool bForce);

	/** Number of currently visible mist actors (alpha > 0.02). */
	int32 GetActiveMistCount() const;
	int32 GetSpawnedTotal() const { return SpawnedTotal; }
	const TArray<FExoWaterMistSlot>& GetSlots() const { return Slots; }

	// ------------------------------------------------------------------ Tunables
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	int32 MaxMistActors = 6;

	/** Lakes whose centre lies within this XY radius of the camera are considered (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistSearchRadiusCm = 15000.0f;

	/** Ignore puddles smaller than this radius (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeMinRadiusCm = 700.0f;

	/** Mist actor centre is placed this far above the lake surface (cm). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeHeightAboveSurfaceCm = 70.0f;

	/**
	 * Radius (cm) of the BP_FogArea 'Mesh' at actor scale 1 (measured at runtime: bounds extent 50 cm, i.e. a 1 m
	 * sphere). Verified by LogSlotDiagnostics: scale 3.5 -> extent 175 cm.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistMeshBaseRadiusCm = 50.0f;

	/** Mist sphere radius = lake radius * this coverage; actor scale = radius / MistMeshBaseRadiusCm. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float LakeMistCoverage = 0.85f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistScaleMin = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float MistScaleMax = 80.0f;

	/** At most this many waterfall wisps are spawned (they take slots from the lake budget). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	int32 MaxWaterfallWisps = 2;

	/** Radius of one waterfall mist puff (cm) -> actor scale = radius / MistMeshBaseRadiusCm (default 300 -> scale 6). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float WaterfallWispRadiusCm = 300.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float WaterfallWispHeightCm = 130.0f;

	/** Full fade-in / fade-out duration (s) driven by scale + visibility. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float FadeSeconds = 2.0f;

	/** Apply our own cool morning-mist GeneralData to each spawned BP_FogArea (else keep the pack defaults). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	bool bTuneFogData = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float FogDataDensity = 0.75f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	FLinearColor FogDataEmissive = FLinearColor(0.050f, 0.068f, 0.080f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	FLinearColor FogDataBaseColor = FLinearColor(0.88f, 0.94f, 1.0f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float FogDataWindSpeed = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ExoWorld|WaterMist")
	float FogDataMaskMargin = 3.0f;

private:
	UClass* GetFogAreaClass();
	AActor* SpawnFogActor(const FVector& Location, float Scale, float Strength);
	void ApplyFogGeneralData(AActor* Actor, float Strength);
	void LogFogActorDiagnostics(AActor* Actor);
	void CollectTargets(UWorld* World, UExoWaterSubsystem* Water, TArray<FExoWaterMistTarget>& OutTargets) const;
	static bool GetCameraLocation(UWorld* World, FVector& OutLocation);

	UPROPERTY(Transient)
	TArray<FExoWaterMistSlot> Slots;

	UPROPERTY(Transient)
	TObjectPtr<UClass> FogAreaClass;

	bool bFogClassResolved = false;
	bool bLoggedSpawnDiagnostics = false;
	bool bLoggedMissingFunction = false;
	int32 DiagnosticsLoggedCount = 0;
	int32 SpawnedTotal = 0;
	int32 LastTargetCount = 0;
	double LastUpdateMs = 0.0;
	double LastLogTime = 0.0;
};
