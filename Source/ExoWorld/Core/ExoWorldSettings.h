#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Core/ExoTypes.h"
#include "ExoWorldSettings.generated.h"

/**
 * Project-wide tunables. Loaded from Config/DefaultGame.ini ([ExoWorldSettings]) and overridable
 * from the command line / URL options by AExoGameMode. Chunk size and view distance are never
 * hard-coded in subsystems.
 */
UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "ExoWorld Settings"))
class EXOWORLD_API UExoWorldSettings : public UObject
{
	GENERATED_BODY()

public:
	static const UExoWorldSettings* Get() { return GetDefault<UExoWorldSettings>(); }

	UPROPERTY(Config, EditAnywhere, Category = "World")
	int32 WorldSeed = 12346;

	UPROPERTY(Config, EditAnywhere, Category = "World", meta = (ClampMin = "8", ClampMax = "64"))
	int32 ChunkCells = 32;

	UPROPERTY(Config, EditAnywhere, Category = "World", meta = (ClampMin = "50.0", ClampMax = "400.0"))
	float VoxelSizeCm = 100.0f;

	UPROPERTY(Config, EditAnywhere, Category = "World")
	int32 MinChunkY = -2;

	UPROPERTY(Config, EditAnywhere, Category = "World")
	int32 MaxChunkY = 3;

	UPROPERTY(Config, EditAnywhere, Category = "Streaming", meta = (ClampMin = "2", ClampMax = "24"))
	int32 ViewRadiusChunks = 6;

	/**
	 * LOD 0 applies up to and including this many chunks (Chebyshev distance from the focus chunk).
	 * The Stage 1 High preset meshes the entire default 6-chunk view bubble at full resolution so
	 * there are no LOD seams in the playable area; lower LODs take over at larger radii (Ultra or
	 * custom view distances).
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	int32 LOD0Radius = 6;
	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	int32 LOD1Radius = 8;
	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	int32 LOD2Radius = 10;

	/**
	 * Chunks within this Chebyshev radius (in horizontal chunk columns) get complex collision.
	 * This is intentionally independent of the render LOD: collision is only cooked around the
	 * player while distant chunks remain render-only.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Streaming", meta = (ClampMin = "0", ClampMax = "3"))
	int32 CollisionRadiusChunks = 1;

	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	int32 MaxChunkBuildJobs = 3;

	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	int32 MaxChunkApplyPerTick = 2;

	/** Chunks below the surface that are always generated so caves and tunnels stay loaded. */
	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	int32 SubSurfaceDepthMeters = 36;

	UPROPERTY(Config, EditAnywhere, Category = "Streaming")
	bool bCollideWithLOD1 = false;

	UPROPERTY(Config, EditAnywhere, Category = "Gameplay")
	float InteractRangeCm = 520.0f;

	UPROPERTY(Config, EditAnywhere, Category = "Gameplay")
	int32 MaxActiveFragments = 80;

	UPROPERTY(Config, EditAnywhere, Category = "Gameplay")
	float FragmentLifetimeSeconds = 22.0f;

	UPROPERTY(Config, EditAnywhere, Category = "Save")
	FString SaveSlot = TEXT("Stage1");

	UPROPERTY(Config, EditAnywhere, Category = "Save")
	bool bAutoLoadSave = true;

	UPROPERTY(Config, EditAnywhere, Category = "Save")
	bool bAutoSave = true;

	UPROPERTY(Config, EditAnywhere, Category = "Save")
	float AutoSaveIntervalSeconds = 20.0f;

	/**
	 * Default quality preset (Stage 3.1): Medium is the default — 100 FPS @ 1080p target on the QA machine with a
	 * 100 % screen percentage (see STAGE_3_1_PERFORMANCE.md). Overridable per launch with ?Quality=Low|Medium|High|Ultra
	 * (or -Quality=...) and live with the Exo.Quality console variable / ExoQuality command.
	 * Drives chunk view radius (ExoChunkSubsystem), vegetation density + LOD distances (ExoVegetationSubsystem)
	 * and, through UExoQualitySubsystem, the renderer and water cvars.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Quality")
	EExoQualityPreset Quality = EExoQualityPreset::Medium;

	UPROPERTY(Config, EditAnywhere, Category = "Physics")
	int32 InstabilityRadiusCells = 4;

	UPROPERTY(Config, EditAnywhere, Category = "Physics")
	bool bEnableCollapses = true;
};
