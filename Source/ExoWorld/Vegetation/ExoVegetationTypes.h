#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "ExoVegetationTypes.generated.h"

/**
 * STAGE 2 — shared vegetation contracts.
 *
 * World axes: X/Y horizontal, Z up, centimetres. All IDs are stable 64-bit deterministic hashes
 * of (WorldSeed, chunk, kind, cell coordinates, species, variant) and never depend on load order.
 * Tree/shrub IDs are persisted; grass IDs exist for debug/instancing only.
 */

UENUM()
enum class EVegetationSpecies : uint8
{
	// Trees (0..5)
	Spruce = 0,
	Fir = 1,
	Pine = 2,
	Birch = 3,
	Oak = 4,
	Beech = 5,
	// Shrubs (6..9)
	ShrubLow = 6,
	ShrubThicket = 7,
	ShrubTall = 8,
	ShrubBroad = 9,
	// Ground cover (10..12)
	GrassMeadow = 10,
	GrassTall = 11,
	GrassDry = 12,
	Count = 13
};

UENUM()
enum class EVegetationKind : uint8
{
	Tree = 0,
	Shrub = 1,
	Grass = 2
};

/** Runtime state of a tree or shrub. Grass is stateless. */
UENUM()
enum class EVegetationState : uint8
{
	Standing = 0,
	Unstable = 1,
	Damaged = 2,
	Falling = 3,
	Felled = 4,
	Removed = 5
};

/** Coarse ecological biome used for placement + debug overlays. */
UENUM()
enum class EVegetationBiome : uint8
{
	ConiferForest = 0,
	MixedForest = 1,
	DeciduousForest = 2,
	Woodland = 3,
	Shrubland = 4,
	Grassland = 5,
	DryScrub = 6,
	Rocky = 7,
	Alpine = 8
};

/** Deterministic spawn record for one tree. Position is the base on the terrain surface (world cm). */
struct FExoTreeSpawn
{
	uint64 Id = 0;
	EVegetationSpecies Species = EVegetationSpecies::Spruce;
	uint8 Variant = 0;
	FVector PosCm = FVector::ZeroVector;
	FVector SurfaceNormal = FVector::UpVector;
	float YawDegrees = 0.0f;
	float Scale = 1.0f;
	float HeightCm = 1000.0f;
	float TrunkRadiusCm = 30.0f;
	float MaxHealth = 100.0f;
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	EVegetationBiome Biome = EVegetationBiome::MixedForest;
};

struct FExoShrubSpawn
{
	uint64 Id = 0;
	EVegetationSpecies Species = EVegetationSpecies::ShrubLow;
	uint8 Variant = 0;
	FVector PosCm = FVector::ZeroVector;
	FVector SurfaceNormal = FVector::UpVector;
	float YawDegrees = 0.0f;
	float Scale = 1.0f;
	float RadiusCm = 80.0f;
	float MaxHealth = 30.0f;
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	EVegetationBiome Biome = EVegetationBiome::Shrubland;
};

struct FExoGrassSpawn
{
	uint64 Id = 0;
	EVegetationSpecies Species = EVegetationSpecies::GrassMeadow;
	uint8 Variant = 0;
	/** Anchor on the terrain surface, embedded along SurfaceNormal (the HISM instance is tilted to it). */
	FVector PosCm = FVector::ZeroVector;
	float YawDegrees = 0.0f;
	float Scale = 1.0f;
	float ColorVariation = 0.5f;
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	/** Stage 3.2: terrain surface normal at the anchor (clump follows the ground; Up = upright, legacy default). */
	FVector SurfaceNormal = FVector::UpVector;
	/** Stage 3.2: 50 cm candidate cell of the tuft (exact anchor = GetGrassCellAnchor(seed, CellX, CellY)); used for edit refresh. */
	int32 CellX = 0;
	int32 CellY = 0;
};

/** Deterministic per-chunk vegetation list produced by the background generation job. */
struct FExoVegetationChunkData
{
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	EVegetationBiome Biome = EVegetationBiome::Grassland;
	TArray<FExoTreeSpawn> Trees;
	TArray<FExoShrubSpawn> Shrubs;
	TArray<FExoGrassSpawn> Grass;
	float DensityScale = 1.0f;
	double GenerationMs = 0.0;

	void Reset()
	{
		Trees.Reset();
		Shrubs.Reset();
		Grass.Reset();
		GenerationMs = 0.0;
	}
};

/** Result of an axe target trace (also used for HUD focus display). */
struct FExoAxeTarget
{
	bool bHit = false;
	uint64 Id = 0;
	EVegetationKind Kind = EVegetationKind::Tree;
	EVegetationSpecies Species = EVegetationSpecies::Spruce;
	FIntVector ChunkCoord = FIntVector(0, 0, 0);
	FVector HitPointCm = FVector::ZeroVector;
	FVector HitNormal = FVector::UpVector;
	float DistanceCm = 0.0f;
	float Health = 0.0f;
	float MaxHealth = 0.0f;
};

/**
 * Deterministic vegetation IDs. Implemented inline so every module and worker thread computes the
 * same value. FNV-1a/mix style avalanche; collision probability across millions of plants is < 1e-7.
 */
namespace ExoVegetationId
{
	FORCEINLINE uint64 Mix64(uint64 X)
	{
		X ^= X >> 33;
		X *= 0xff51afd7ed558ccdULL;
		X ^= X >> 33;
		X *= 0xc4ceb9fe1a85ec53ULL;
		X ^= X >> 33;
		return X;
	}

	FORCEINLINE uint64 MakeId(uint32 WorldSeed, const FIntVector& ChunkCoord, uint8 Kind, int32 CellX, int32 CellY, int32 CellZ, uint8 Species, uint8 Variant)
	{
		uint64 H = 1469598103934665603ULL;
		H = Mix64(H ^ (static_cast<uint64>(WorldSeed) + 0x9e3779b97f4a7c15ULL));
		H = Mix64(H ^ (static_cast<uint64>(static_cast<uint32>(ChunkCoord.X)) | (static_cast<uint64>(static_cast<uint32>(ChunkCoord.Y)) << 32)));
		H = Mix64(H ^ (static_cast<uint64>(static_cast<uint32>(ChunkCoord.Z)) | (static_cast<uint64>(Kind) << 40)));
		H = Mix64(H ^ (static_cast<uint64>(static_cast<uint32>(CellX) & 0x1FFFFFu) | (static_cast<uint64>(static_cast<uint32>(CellY) & 0x1FFFFFu) << 21)));
		H = Mix64(H ^ (static_cast<uint64>(static_cast<uint32>(CellZ)) ^ (static_cast<uint64>(Species) << 24) ^ (static_cast<uint64>(Variant) << 40)));
		// Never return 0: 0 means "invalid / no target".
		return H == 0 ? 1 : H;
	}
}

namespace ExoVegetationAssets
{
	/** Relative to Content/: per-asset manifest produced by the asset pipeline. */
	inline const TCHAR* RenderManifestRelativePath = TEXT("Vegetation/render_manifest.json");
	/** Material parameter collection updated by UExoWindSubsystem. */
	inline const TCHAR* WindMpcPath = TEXT("/Game/Vegetation/MPC_ExoWind.MPC_ExoWind");
	inline const TCHAR* MeshDir = TEXT("/Game/Meshes/Vegetation");
	inline const TCHAR* MaterialDir = TEXT("/Game/Materials/Vegetation");
	inline const TCHAR* SoundDir = TEXT("/Game/Audio/Vegetation");

	/** MPC parameter names (must match the material graphs and UExoWindSubsystem). */
	inline const TCHAR* ParamWindDir = TEXT("WindDir");             // vector, XY unit direction * strength
	inline const TCHAR* ParamWindStrength = TEXT("WindStrength");   // scalar 0..1.5
	inline const TCHAR* ParamGust = TEXT("Gust");                   // scalar 0..1
	inline const TCHAR* ParamWindTime = TEXT("WindTime");           // scalar seconds
	inline const TCHAR* ParamPlayerPos = TEXT("PlayerPos");         // vector, world cm
	inline const TCHAR* ParamPlayerPushRadius = TEXT("PlayerPushRadius");     // scalar cm
	inline const TCHAR* ParamPlayerPushStrength = TEXT("PlayerPushStrength"); // scalar 0..1
}
