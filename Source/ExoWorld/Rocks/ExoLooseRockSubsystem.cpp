#include "Rocks/ExoLooseRockSubsystem.h"
#include "Rocks/ExoLooseRockWorldActor.h"

#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "UI/ExoLocalization.h"
#include "Water/ExoHydrology.h"
#include "Water/ExoWaterTypes.h"
#include "World/ExoChunkSubsystem.h"
#include "World/ExoWorldManager.h"

#include "Camera/PlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace
{
	// Stage 5.5 loose-rock scale-in A/B switch: 1 = rocks streamed in near the player scale in smoothly.
	TAutoConsoleVariable<int32> CVarExoRockSpawnAnim(
		TEXT("Exo.Rock.SpawnAnim"),
		1,
		TEXT("Stage 5.5: 1 = loose rocks streamed in near the player scale in (0.22 -> 1.0 over 0.35-0.6 s, default); 0 = legacy instant insertion (A/B QA)."),
		ECVF_Default);

	/** Authoritative per-requester minimum interval between accepted pick requests (anti-spam, real seconds). */
	constexpr double RockPickRateLimitSeconds = 0.05;
	/** Throttled persistence write interval after a pick (real seconds). */
	constexpr double RockPersistMinIntervalSeconds = 1.0;
	/** Scatter attempts per regular rock before it is dropped from the chunk. */
	constexpr int32 RockMaxScatterAttempts = 6;

	// Hash salts (keep stable: changing them changes every rock id / position for existing saves).
	constexpr uint32 RockSaltCount = 1;
	constexpr uint32 RockSaltPosU = 2;
	constexpr uint32 RockSaltPosV = 3;
	constexpr uint32 RockSaltId = 4;
	constexpr uint32 RockSaltVariant = 5;
	constexpr uint32 RockSaltYaw = 6;
	constexpr uint32 RockSaltScale = 7;
	constexpr uint32 RockSaltEmbed = 8;
	constexpr uint32 RockSaltSpawnAngle = 9;
	constexpr uint32 RockSaltSpawnRadius = 10;
	constexpr uint32 RockSaltSpawnId = 11;

	/** Approximate mesh height (cm) of SM_LooseRock_1..5 at scale 1.0 (kept in sync with Scripts/rocks/gen_loose_rocks.py). */
	constexpr float GRockVariantHeightCm[ExoLooseRocks::NumVariants] = { 10.0f, 9.4f, 15.5f, 11.5f, 18.0f };

	FORCEINLINE uint64 RockMix64(uint64 Z)
	{
		Z += 0x9E3779B97F4A7C15ull;
		Z = (Z ^ (Z >> 30)) * 0xBF58476D1CE4E5B9ull;
		Z = (Z ^ (Z >> 27)) * 0x94D049BB133111EBull;
		return Z ^ (Z >> 31);
	}
}

// ============================================================================ Pure helpers (ExoLooseRocks)

namespace ExoLooseRocks
{
	uint64 Hash(uint32 Seed, int32 ChunkX, int32 ChunkY, int32 Index, uint32 Salt)
	{
		uint64 H = RockMix64(static_cast<uint64>(Seed) ^ 0xCBF29CE484222325ull);
		const uint64 ChunkBits = (static_cast<uint64>(static_cast<uint32>(ChunkX)) << 32) | static_cast<uint64>(static_cast<uint32>(ChunkY));
		H = RockMix64(H ^ ChunkBits);
		const uint64 IndexBits = (static_cast<uint64>(static_cast<uint32>(Index)) << 32) | static_cast<uint64>(Salt);
		return RockMix64(H ^ IndexBits);
	}

	float Rand01(uint64 HashValue)
	{
		// Top 53 bits -> [0, 1) double, rounded to float.
		return static_cast<float>(static_cast<double>(HashValue >> 11) * (1.0 / 9007199254740992.0));
	}

	int32 MakeRockId(uint64 HashValue)
	{
		int32 Id = static_cast<int32>(HashValue & 0x7FFFFFFFull);
		if (Id == 0)
		{
			Id = 1;
		}
		return Id;
	}

	int32 PickAmountFor(int32 RockId)
	{
		return 1 + (RockId & 1);
	}

	FIntPoint WorldToChunk(const FVector& WorldPosCm)
	{
		return FIntPoint(FMath::FloorToInt(static_cast<float>(WorldPosCm.X) / ChunkSizeCm), FMath::FloorToInt(static_cast<float>(WorldPosCm.Y) / ChunkSizeCm));
	}

	bool IsSlopeGentle(float CenterHeightCm, float HeightXP, float HeightXM, float HeightYP, float HeightYM)
	{
		if (!FMath::IsFinite(CenterHeightCm) || !FMath::IsFinite(HeightXP) || !FMath::IsFinite(HeightXM) || !FMath::IsFinite(HeightYP) || !FMath::IsFinite(HeightYM))
		{
			return false;
		}
		const float Dx = (HeightXP - HeightXM) / (2.0f * SlopeProbeCm);
		const float Dy = (HeightYP - HeightYM) / (2.0f * SlopeProbeCm);
		return FMath::Sqrt(Dx * Dx + Dy * Dy) < MaxSlopeTan;
	}

	FTransform MakeRockTransform(const FExoLooseRockGen& Rock)
	{
		return FTransform(FRotator(0.0f, Rock.YawDeg, 0.0f), Rock.LocationCm, FVector(Rock.Scale));
	}

	void ScatterChunk(uint32 Seed, const FIntPoint& ChunkCoord, const FVector& SpawnPointCm,
		TFunctionRef<float(float X, float Y)> HeightAtCm, TFunctionRef<bool(float X, float Y)> IsWaterAt, TArray<FExoLooseRockGen>& OutRocks)
	{
		const double OriginX = static_cast<double>(ChunkCoord.X) * static_cast<double>(ChunkSizeCm);
		const double OriginY = static_cast<double>(ChunkCoord.Y) * static_cast<double>(ChunkSizeCm);
		const double Size = static_cast<double>(ChunkSizeCm);

		TSet<int32> UsedIds;
		auto AllocateId = [&UsedIds](uint64 H) -> int32
		{
			int32 Id = MakeRockId(H);
			while (UsedIds.Contains(Id))
			{
				Id = (Id + 1) & 0x7FFFFFFF;
				if (Id == 0)
				{
					Id = 1;
				}
			}
			UsedIds.Add(Id);
			return Id;
		};

		// Shared validation + placement. Returns false when the spot is water / too steep / invalid.
		auto TryPlace = [&](double X, double Y, int32 Id, uint8 Variant, uint8 Source, uint64 VariantHash, uint64 YawHash, uint64 ScaleHash, uint64 EmbedHash, FExoLooseRockGen& Out) -> bool
		{
			// Skip baseline water cells: the centre and 4 cardinal probes keep rocks off shorelines / banks.
			if (IsWaterAt(static_cast<float>(X), static_cast<float>(Y))
				|| IsWaterAt(static_cast<float>(X + WaterProbeCm), static_cast<float>(Y))
				|| IsWaterAt(static_cast<float>(X - WaterProbeCm), static_cast<float>(Y))
				|| IsWaterAt(static_cast<float>(X), static_cast<float>(Y + WaterProbeCm))
				|| IsWaterAt(static_cast<float>(X), static_cast<float>(Y - WaterProbeCm)))
			{
				return false;
			}
			const float GroundZ = HeightAtCm(static_cast<float>(X), static_cast<float>(Y));
			const float Hxp = HeightAtCm(static_cast<float>(X + SlopeProbeCm), static_cast<float>(Y));
			const float Hxm = HeightAtCm(static_cast<float>(X - SlopeProbeCm), static_cast<float>(Y));
			const float Hyp = HeightAtCm(static_cast<float>(X), static_cast<float>(Y + SlopeProbeCm));
			const float Hym = HeightAtCm(static_cast<float>(X), static_cast<float>(Y - SlopeProbeCm));
			if (!IsSlopeGentle(GroundZ, Hxp, Hxm, Hyp, Hym))
			{
				return false;
			}

			const int32 V = FMath::Clamp(static_cast<int32>(VariantHash % static_cast<uint64>(NumVariants)), 0, NumVariants - 1);
			const float YawDeg = Rand01(YawHash) * 360.0f;
			const float Scale = ScaleMin + Rand01(ScaleHash) * (ScaleMax - ScaleMin);
			const float Embed = EmbedMinCm + Rand01(EmbedHash) * (EmbedMaxCm - EmbedMinCm);
			const float Height = GRockVariantHeightCm[V];
			Out = FExoLooseRockGen();
			Out.Id = Id;
			Out.Variant = static_cast<uint8>(V);
			Out.Source = Source;
			Out.GroundZ = GroundZ;
			Out.EmbedCm = Embed;
			Out.YawDeg = YawDeg;
			Out.Scale = Scale;
			Out.HeightCm = Height;
			Out.LocationCm = FVector(X, Y, static_cast<double>(GroundZ) - static_cast<double>(Embed));
			Out.CenterCm = FVector(X, Y, static_cast<double>(GroundZ) - static_cast<double>(Embed) + 0.45 * static_cast<double>(Height) * static_cast<double>(Scale));
			return true;
		};

		// ---- 1) Regular scatter: 1..3 rocks per chunk.
		const int32 Count = MinRocksPerChunk + static_cast<int32>(Hash(Seed, ChunkCoord.X, ChunkCoord.Y, 0, RockSaltCount) % static_cast<uint64>(MaxRocksPerChunk - MinRocksPerChunk + 1));
		for (int32 RockIndex = 0; RockIndex < Count; ++RockIndex)
		{
			const uint64 VariantHash = Hash(Seed, ChunkCoord.X, ChunkCoord.Y, 100 + RockIndex, RockSaltVariant);
			const uint64 YawHash = Hash(Seed, ChunkCoord.X, ChunkCoord.Y, 100 + RockIndex, RockSaltYaw);
			const uint64 ScaleHash = Hash(Seed, ChunkCoord.X, ChunkCoord.Y, 100 + RockIndex, RockSaltScale);
			const uint64 EmbedHash = Hash(Seed, ChunkCoord.X, ChunkCoord.Y, 100 + RockIndex, RockSaltEmbed);
			for (int32 Attempt = 0; Attempt < RockMaxScatterAttempts; ++Attempt)
			{
				const int32 Slot = 100 + RockIndex * 8 + Attempt;
				const float U = Rand01(Hash(Seed, ChunkCoord.X, ChunkCoord.Y, Slot, RockSaltPosU));
				const float V = Rand01(Hash(Seed, ChunkCoord.X, ChunkCoord.Y, Slot, RockSaltPosV));
				// Keep a small margin from the chunk border so rocks never straddle chunk seams.
				const double X = OriginX + (0.04 + 0.92 * static_cast<double>(U)) * Size;
				const double Y = OriginY + (0.04 + 0.92 * static_cast<double>(V)) * Size;
				const int32 Id = AllocateId(Hash(Seed, ChunkCoord.X, ChunkCoord.Y, 100 + RockIndex, RockSaltId));
				FExoLooseRockGen Rock;
				if (TryPlace(X, Y, Id, 0, /*Source*/ 0, VariantHash, YawHash, ScaleHash, EmbedHash, Rock))
				{
					OutRocks.Add(Rock);
					break;
				}
			}
		}

		// ---- 2) Spawn hero rocks: up to NumSpawnRocks on a 7..13 m ring around the spawn point.
		// Every candidate is derived from the spawn chunk's hash, so whichever chunk contains the candidate
		// generates exactly that rock (deterministic, independent of streaming order).
		if (!SpawnPointCm.IsNearlyZero())
		{
			const FIntPoint SpawnChunk = WorldToChunk(SpawnPointCm);
			const bool bNearSpawnChunk =
				OriginX - static_cast<double>(SpawnZoneHalfExtentCm) <= SpawnPointCm.X && SpawnPointCm.X <= OriginX + Size + static_cast<double>(SpawnZoneHalfExtentCm)
				&& OriginY - static_cast<double>(SpawnZoneHalfExtentCm) <= SpawnPointCm.Y && SpawnPointCm.Y <= OriginY + Size + static_cast<double>(SpawnZoneHalfExtentCm);
			if (bNearSpawnChunk)
			{
				for (int32 K = 0; K < NumSpawnRocks; ++K)
				{
					// Exactly one candidate per K: cardinal direction +-22 deg jitter, radius 7..13 m.
					const float AngleJitter = (Rand01(Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltSpawnAngle)) - 0.5f) * 44.0f;
					const float AngleRad = (static_cast<float>(K) * 90.0f + AngleJitter) * (PI / 180.0f);
					const float Radius = SpawnRingMinCm + Rand01(Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltSpawnRadius)) * (SpawnRingMaxCm - SpawnRingMinCm);
					const double X = SpawnPointCm.X + FMath::Cos(AngleRad) * static_cast<double>(Radius);
					const double Y = SpawnPointCm.Y + FMath::Sin(AngleRad) * static_cast<double>(Radius);
					if (WorldToChunk(FVector(X, Y, 0.0)) != ChunkCoord)
					{
						continue; // this candidate belongs to a neighbouring chunk (which runs the same loop)
					}
					const uint64 VariantHash = Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltVariant);
					const uint64 YawHash = Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltYaw);
					const uint64 ScaleHash = Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltScale);
					const uint64 EmbedHash = Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltEmbed);
					const int32 Id = AllocateId(Hash(Seed, SpawnChunk.X, SpawnChunk.Y, 2000 + K, RockSaltSpawnId));
					FExoLooseRockGen Rock;
					if (TryPlace(X, Y, Id, 0, /*Source*/ 1, VariantHash, YawHash, ScaleHash, EmbedHash, Rock))
					{
						OutRocks.Add(Rock);
					}
				}
			}
		}
	}

	void ScatterChunkWithWorld(uint32 Seed, const FIntPoint& ChunkCoord, const FVector& SpawnPointCm, const UExoChunkSubsystem* Chunks, TArray<FExoLooseRockGen>& OutRocks)
	{
		OutRocks.Reset();
		if (!Chunks || !Chunks->IsWorldInitialized())
		{
			return;
		}
		auto HeightAt = [Chunks](float X, float Y) -> float
		{
			return Chunks->GetTerrainHeightCm(X, Y);
		};
		auto IsWaterAt = [Seed](float X, float Y) -> bool
		{
			return ExoHydrology::SampleColumn(Seed, X, Y).Type != EExoWaterBody::None;
		};
		ScatterChunk(Seed, ChunkCoord, SpawnPointCm, HeightAt, IsWaterAt, OutRocks);
	}
}

// ============================================================================ Persistence (ExoLooseRockPersistence)

namespace ExoLooseRockPersistence
{
	FString FileName()
	{
		return TEXT("rocks.exost");
	}

	FString Serialize(uint32 Seed, const TSet<int32>& PickedIds)
	{
		TArray<int32> Sorted;
		Sorted.Reserve(PickedIds.Num());
		for (const int32 Id : PickedIds)
		{
			if (Id > 0)
			{
				Sorted.Add(Id);
			}
		}
		Sorted.Sort();
		FString Out;
		Out.Reserve(48 + Sorted.Num() * 14);
		Out += FString::Printf(TEXT("EXOROCK 1 %u %d\n"), Seed, Sorted.Num());
		for (const int32 Id : Sorted)
		{
			Out += FString::Printf(TEXT("R %d\n"), Id);
		}
		return Out;
	}

	bool Parse(const FString& Text, uint32 ExpectedSeed, TSet<int32>& OutPicked)
	{
		OutPicked.Reset();
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		if (Lines.Num() == 0)
		{
			return false;
		}
		bool bHeaderOk = false;
		for (const FString& RawLine : Lines)
		{
			const FString Line = RawLine.TrimStartAndEnd();
			if (Line.IsEmpty())
			{
				continue;
			}
			TArray<FString> Tokens;
			Line.ParseIntoArray(Tokens, TEXT(" "), true);
			if (Tokens.Num() == 0)
			{
				continue;
			}
			if (Tokens[0] == TEXT("EXOROCK"))
			{
				if (bHeaderOk || Tokens.Num() < 4 || Tokens[1] != TEXT("1"))
				{
					return false;
				}
				const uint32 FileSeed = static_cast<uint32>(FCString::Strtoui64(*Tokens[2], nullptr, 10));
				if (FileSeed != ExpectedSeed)
				{
					return false;
				}
				bHeaderOk = true;
				continue;
			}
			if (!bHeaderOk)
			{
				return false;
			}
			if (Tokens[0] != TEXT("R") || Tokens.Num() < 2)
			{
				continue; // malformed record line: skip
			}
			const int64 Id64 = FCString::Strtoi64(*Tokens[1], nullptr, 10);
			if (Id64 <= 0 || Id64 > 0x7FFFFFFFll)
			{
				continue;
			}
			OutPicked.Add(static_cast<int32>(Id64));
		}
		return bHeaderOk;
	}

	bool SaveToFile(const FString& Path, uint32 Seed, const TSet<int32>& PickedIds)
	{
		const FString Text = Serialize(Seed, PickedIds);
		const FString TempPath = Path + TEXT(".tmp");
		if (FFileHelper::SaveStringToFile(Text, *TempPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			if (IFileManager::Get().Move(*Path, *TempPath, /*bReplace*/ true, /*bEvenIfReadOnly*/ true))
			{
				return true;
			}
			IFileManager::Get().Delete(*TempPath, false, true, true);
		}
		// Fallback: direct write.
		return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	bool LoadFromFile(const FString& Path, uint32 ExpectedSeed, TSet<int32>& OutPicked)
	{
		OutPicked.Reset();
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *Path))
		{
			return false;
		}
		return Parse(Text, ExpectedSeed, OutPicked);
	}
}

// ============================================================================ Subsystem plumbing

void UExoLooseRockSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UExoLooseRockSubsystem::Deinitialize()
{
	ShutdownWorld();
	Super::Deinitialize();
}

bool UExoLooseRockSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoLooseRockSubsystem::IsTickable() const
{
	// Always tick in game worlds so the subsystem can lazily initialise once the world manager and
	// chunk subsystem are ready (it becomes a cheap no-op when the world is shut down).
	return !IsTemplate();
}

TStatId UExoLooseRockSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoLooseRockSubsystem, STATGROUP_Tickables);
}

UExoLooseRockSubsystem* UExoLooseRockSubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UExoLooseRockSubsystem>() : nullptr;
}

void UExoLooseRockSubsystem::InitializeWorld(uint32 InSeed, bool bInAuthoritative)
{
	ShutdownWorld();

	UWorld* World = GetWorld();
	UExoChunkSubsystem* ChunksSub = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!ChunksSub || !ChunksSub->IsWorldInitialized())
	{
		return; // chunk subsystem not ready yet: Tick retries lazily
	}

	WorldSeed = InSeed;
	bAuthoritative = bInAuthoritative;
	bWorldInitialized = true;
	bDirty = false;
	FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	PendingChunks.Reset();
	StreamRefreshTimer = 0.0;
	LastSaveRealTime = -1000.0;
	LastPickRealTime.Reset();
	PickEventsReceived = 0;
	StoneGrantedTotal = 0;
	SlotDir.Reset();

	const FVector Spawn = ChunksSub->FindSpawnPointCm();
	if (FMath::IsFinite(Spawn.X) && FMath::IsFinite(Spawn.Y))
	{
		SpawnPointCm = Spawn;
	}
	else
	{
		SpawnPointCm = FVector(0.0, 0.0, 300.0);
	}

	ViewRadiusChunks = 6;
	if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
	{
		switch (Settings->Quality)
		{
		case EExoQualityPreset::Low:    ViewRadiusChunks = 5; break;
		case EExoQualityPreset::Medium: ViewRadiusChunks = 6; break;
		case EExoQualityPreset::High:   ViewRadiusChunks = 7; break;
		case EExoQualityPreset::Ultra:  ViewRadiusChunks = 9; break;
		default: break;
		}
	}

	EnsureWorldActor();

	int32 Restored = 0;
	if (bAuthoritative)
	{
		if (FExoWorldPersistence* Persistence = ChunksSub->GetPersistence())
		{
			if (Persistence->IsOpen())
			{
				SlotDir = Persistence->GetSlotDir();
			}
		}
		if (!SlotDir.IsEmpty() && LoadFromDisk())
		{
			Restored = PickedRocks.Num();
		}
		bDirty = false;
	}
	UE_LOG(LogExoWorld, Log, TEXT("Loose rock subsystem initialized: seed=%u auth=%d slot='%s' restored=%d picked rock(s), radius %d chunks, spawn (%.0f, %.0f)."),
		WorldSeed, bAuthoritative ? 1 : 0, *SlotDir, Restored, ViewRadiusChunks, SpawnPointCm.X, SpawnPointCm.Y);
}

void UExoLooseRockSubsystem::ShutdownWorld()
{
	if (bWorldInitialized && bAuthoritative && bDirty && !SlotDir.IsEmpty())
	{
		SaveToDisk();
	}
	if (WorldActor)
	{
		WorldActor->ClearAllRocks();
		WorldActor->Destroy();
		WorldActor = nullptr;
	}
	Chunks.Reset();
	LoadedRocks.Reset();
	PickedRocks.Reset();
	PendingChunks.Reset();
	LastPickRealTime.Reset();
	FocusChunk = FIntPoint(INT32_MAX, INT32_MAX);
	SpawnPointCm = FVector::ZeroVector;
	WorldSeed = 0;
	bWorldInitialized = false;
	bAuthoritative = false;
	bDirty = false;
	SlotDir.Reset();
	PickEventsReceived = 0;
	StoneGrantedTotal = 0;
}

void UExoLooseRockSubsystem::EnsureWorldActor()
{
	if (WorldActor || !GetWorld())
	{
		return;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	WorldActor = GetWorld()->SpawnActor<AExoLooseRockWorldActor>(AExoLooseRockWorldActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!WorldActor)
	{
		UE_LOG(LogExoWorld, Error, TEXT("Loose rock subsystem: failed to spawn AExoLooseRockWorldActor."));
	}
}

AExoPlayerController* UExoLooseRockSubsystem::FindLocalController() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get()))
		{
			if (PC->IsLocalController())
			{
				return PC;
			}
		}
	}
	return nullptr;
}

FVector UExoLooseRockSubsystem::ComputeFocus() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return FVector::ZeroVector;
	}
	if (const AExoPlayerController* LocalPC = FindLocalController())
	{
		if (const APawn* Pawn = LocalPC->GetPawn())
		{
			return Pawn->GetActorLocation();
		}
		if (LocalPC->PlayerCameraManager)
		{
			return LocalPC->PlayerCameraManager->GetCameraLocation();
		}
	}
	if (const UExoChunkSubsystem* ChunksSub = World->GetSubsystem<UExoChunkSubsystem>())
	{
		return ChunksSub->GetStreamFocusCm();
	}
	return SpawnPointCm;
}

// ============================================================================ Tick

void UExoLooseRockSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Lazy initialisation / seed change detection (the world manager does not call us directly).
	UExoChunkSubsystem* ChunksSub = World->GetSubsystem<UExoChunkSubsystem>();
	if (!bWorldInitialized)
	{
		AExoWorldManager* Manager = AExoWorldManager::Find(World);
		if (Manager && Manager->IsWorldReady() && ChunksSub && ChunksSub->IsWorldInitialized())
		{
			InitializeWorld(Manager->GetWorldSeed(), Manager->IsAuthoritative());
		}
		if (!bWorldInitialized)
		{
			return;
		}
	}
	else if (ChunksSub && ChunksSub->IsWorldInitialized() && ChunksSub->GetWorldSeed() != WorldSeed)
	{
		// Seed changed without an explicit hook (ExoSeed / ExoResetWorld): restart cleanly.
		ShutdownWorld();
		return;
	}

	if (!WorldActor)
	{
		EnsureWorldActor();
	}
	if (WorldActor)
	{
		// Stage 5.5: small scale-in for rocks streamed in close to the player (cvar Exo.Rock.SpawnAnim, A/B).
		WorldActor->SetSpawnAnimationEnabled(CVarExoRockSpawnAnim.GetValueOnGameThread() != 0);
		WorldActor->SetGrowthFocus(ComputeFocus());
		WorldActor->AdvanceSpawnAnimation(DeltaTime);
	}

	TickStreaming(DeltaTime);

	// Persistence: throttled write after a pick.
	if (bAuthoritative && bDirty)
	{
		const double NowReal = FPlatformTime::Seconds();
		if (NowReal - LastSaveRealTime >= RockPersistMinIntervalSeconds)
		{
			SaveToDisk();
		}
	}

	// Highlight safety: hide the shell when the UI blocks gameplay, the local player is gone, or the
	// highlighted rock disappeared (picked / unloaded). FindRockTarget normally drives it every frame.
	if (WorldActor && WorldActor->GetHighlightRockId() != 0)
	{
		const int32 HighlightId = WorldActor->GetHighlightRockId();
		const AExoPlayerController* LocalPC = FindLocalController();
		if (!LocalPC || !LocalPC->GetPawn() || LocalPC->IsGameplayBlockedByUI() || !LoadedRocks.Contains(HighlightId) || PickedRocks.Contains(HighlightId))
		{
			WorldActor->SetHighlightRock(0);
		}
	}
}

// ============================================================================ Streaming

void UExoLooseRockSubsystem::TickStreaming(float DeltaSeconds)
{
	const double StreamStart = FPlatformTime::Seconds();
	const FVector Focus = ComputeFocus();
	const FIntPoint NewFocus = ExoLooseRocks::WorldToChunk(Focus);
	StreamRefreshTimer += DeltaSeconds;
	if (NewFocus != FocusChunk)
	{
		RefreshDesiredChunks(Focus);
	}

	int32 Built = 0;
	while (PendingChunks.Num() > 0 && Built < MaxChunkBuildsPerTick)
	{
		const FIntPoint Coord = PendingChunks[0];
		PendingChunks.RemoveAt(0, 1, EAllowShrinking::No);
		const double BuildStart = FPlatformTime::Seconds();
		BuildChunk(Coord);
		const double BuildMs = (FPlatformTime::Seconds() - BuildStart) * 1000.0;
		if (ExoStreamLogEnabled() && BuildMs >= 1.0)
		{
			UE_LOG(LogExoWorld, Log, TEXT("ExoStreamRocks: chunk (%d,%d) built in %.2fms t=%.3f"), Coord.X, Coord.Y, BuildMs, GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0);
		}
		++Built;
	}
	const double StreamMs = (FPlatformTime::Seconds() - StreamStart) * 1000.0;
	if (ExoStreamLogEnabled() && StreamMs >= 2.0)
	{
		UE_LOG(LogExoWorld, Log, TEXT("ExoStreamRocks: t=%.3f tick=%.2fms built=%d pending=%d loadedRocks=%d"), GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, StreamMs, Built, PendingChunks.Num(), LoadedRocks.Num());
	}
	if (bLogStreamingDone && PendingChunks.Num() == 0)
	{
		bLogStreamingDone = false;
		UE_LOG(LogExoWorld, Log, TEXT("Loose rocks streamed around (%.0f, %.0f): %d rock(s) in %d chunk(s), %d ISM instance(s), %d picked locally, focus chunk (%d, %d)."),
			Focus.X, Focus.Y, LoadedRocks.Num(), Chunks.Num(), WorldActor ? WorldActor->GetInstanceCount() : 0, PickedRocks.Num(), FocusChunk.X, FocusChunk.Y);
	}
}

void UExoLooseRockSubsystem::RefreshDesiredChunks(const FVector& Focus)
{
	FocusChunk = ExoLooseRocks::WorldToChunk(Focus);
	bLogStreamingDone = true;

	// 1) Unload chunks that fell outside the hysteresis radius (ViewRadiusChunks + 1).
	const int32 UnloadRadius = ViewRadiusChunks + 1;
	TArray<int64> ToUnload;
	for (const TPair<int64, FChunkRuntime>& Pair : Chunks)
	{
		if (ChebyshevDistance(Pair.Value.Coord, FocusChunk) > UnloadRadius)
		{
			ToUnload.Add(Pair.Key);
		}
	}
	for (const int64 Key : ToUnload)
	{
		UnloadChunk(Key);
	}

	// 2) Queue every missing chunk within ViewRadiusChunks, nearest first (deterministic tie-break).
	PendingChunks.Reset();
	for (int32 Dy = -ViewRadiusChunks; Dy <= ViewRadiusChunks; ++Dy)
	{
		for (int32 Dx = -ViewRadiusChunks; Dx <= ViewRadiusChunks; ++Dx)
		{
			const FIntPoint Coord(FocusChunk.X + Dx, FocusChunk.Y + Dy);
			if (!Chunks.Contains(PackChunk(Coord)))
			{
				PendingChunks.Add(Coord);
			}
		}
	}
	PendingChunks.Sort([this](const FIntPoint& A, const FIntPoint& B)
	{
		const int64 DA = FMath::Square(static_cast<int64>(A.X - FocusChunk.X)) + FMath::Square(static_cast<int64>(A.Y - FocusChunk.Y));
		const int64 DB = FMath::Square(static_cast<int64>(B.X - FocusChunk.X)) + FMath::Square(static_cast<int64>(B.Y - FocusChunk.Y));
		if (DA != DB)
		{
			return DA < DB;
		}
		if (A.X != B.X)
		{
			return A.X < B.X;
		}
		return A.Y < B.Y;
	});
}

bool UExoLooseRockSubsystem::BuildChunk(const FIntPoint& Coord)
{
	const int64 Key = PackChunk(Coord);
	if (Chunks.Contains(Key))
	{
		return true;
	}
	UExoChunkSubsystem* ChunksSub = GetWorld() ? GetWorld()->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	if (!ChunksSub || !ChunksSub->IsWorldInitialized() || ChunksSub->GetWorldSeed() != WorldSeed)
	{
		return false;
	}

	FChunkRuntime Runtime;
	Runtime.Coord = Coord;
	ExoLooseRocks::ScatterChunkWithWorld(WorldSeed, Coord, SpawnPointCm, ChunksSub, Runtime.Rocks);
	Chunks.Add(Key, MoveTemp(Runtime));
	const FChunkRuntime& Stored = Chunks.FindChecked(Key);

	for (const FExoLooseRockGen& Rock : Stored.Rocks)
	{
		if (Rock.Id == 0 || PickedRocks.Contains(Rock.Id) || LoadedRocks.Contains(Rock.Id))
		{
			continue;
		}
		FLoadedRock Loaded;
		Loaded.Gen = Rock;
		Loaded.ChunkKey = Key;
		LoadedRocks.Add(Rock.Id, Loaded);
		AddRockVisual(Rock);
	}
	return true;
}

void UExoLooseRockSubsystem::UnloadChunk(int64 Key)
{
	const FChunkRuntime* Runtime = Chunks.Find(Key);
	if (!Runtime)
	{
		return;
	}
	for (const FExoLooseRockGen& Rock : Runtime->Rocks)
	{
		RemoveRockVisual(Rock.Id);
		LoadedRocks.Remove(Rock.Id);
	}
	Chunks.Remove(Key);
}

void UExoLooseRockSubsystem::AddRockVisual(const FExoLooseRockGen& Rock)
{
	if (WorldActor)
	{
		WorldActor->AddRock(Rock.Id, Rock.Variant, ExoLooseRocks::MakeRockTransform(Rock));
	}
}

void UExoLooseRockSubsystem::RemoveRockVisual(int32 RockId)
{
	if (WorldActor)
	{
		WorldActor->RemoveRock(RockId);
	}
}

void UExoLooseRockSubsystem::SetHighlightRock(int32 RockId) const
{
	if (WorldActor)
	{
		WorldActor->SetHighlightRock(RockId);
	}
}

// ============================================================================ Interaction API

bool UExoLooseRockSubsystem::IsRockAvailable(int32 RockId) const
{
	return RockId != 0 && LoadedRocks.Contains(RockId) && !PickedRocks.Contains(RockId);
}

bool UExoLooseRockSubsystem::GetRockById(int32 RockId, FExoLooseRockGen& OutRock) const
{
	if (const FLoadedRock* Found = LoadedRocks.Find(RockId))
	{
		OutRock = Found->Gen;
		return true;
	}
	return false;
}

bool UExoLooseRockSubsystem::FindNearestRock(const FVector& PositionCm, float MaxDistanceCm, FExoLooseRockGen& OutRock, float& OutDistCm) const
{
	bool bFound = false;
	double BestDistSq = static_cast<double>(MaxDistanceCm) * static_cast<double>(MaxDistanceCm);
	for (const TPair<int32, FLoadedRock>& Pair : LoadedRocks)
	{
		const FExoLooseRockGen& Rock = Pair.Value.Gen;
		if (PickedRocks.Contains(Rock.Id))
		{
			continue;
		}
		const double DistSq = FVector::DistSquared(PositionCm, Rock.CenterCm);
		if (DistSq <= BestDistSq)
		{
			BestDistSq = DistSq;
			OutRock = Rock;
			bFound = true;
		}
	}
	if (bFound)
	{
		OutDistCm = static_cast<float>(FMath::Sqrt(BestDistSq));
	}
	return bFound;
}

void UExoLooseRockSubsystem::CollectNearestRocks(const FVector& PositionCm, float MaxDistanceCm, int32 MaxCount, TArray<FExoLooseRockGen>& OutRocks, TArray<float>& OutDistsCm) const
{
	OutRocks.Reset();
	OutDistsCm.Reset();
	if (MaxCount <= 0)
	{
		return;
	}
	const double MaxDistSq = static_cast<double>(MaxDistanceCm) * static_cast<double>(MaxDistanceCm);
	TArray<TPair<double, const FExoLooseRockGen*>> Candidates;
	for (const TPair<int32, FLoadedRock>& Pair : LoadedRocks)
	{
		const FExoLooseRockGen& Rock = Pair.Value.Gen;
		if (Rock.Id == 0 || PickedRocks.Contains(Rock.Id))
		{
			continue;
		}
		const double DistSq = FVector::DistSquared(PositionCm, Rock.CenterCm);
		if (DistSq <= MaxDistSq)
		{
			Candidates.Add(TPair<double, const FExoLooseRockGen*>(DistSq, &Rock));
		}
	}
	Candidates.Sort([](const TPair<double, const FExoLooseRockGen*>& A, const TPair<double, const FExoLooseRockGen*>& B)
	{
		if (A.Key != B.Key)
		{
			return A.Key < B.Key;
		}
		return A.Value->Id < B.Value->Id;
	});
	const int32 Num = FMath::Min(MaxCount, Candidates.Num());
	for (int32 I = 0; I < Num; ++I)
	{
		OutRocks.Add(*Candidates[I].Value);
		OutDistsCm.Add(static_cast<float>(FMath::Sqrt(Candidates[I].Key)));
	}
}

int32 UExoLooseRockSubsystem::GetHighlightRockId() const
{
	return WorldActor ? WorldActor->GetHighlightRockId() : 0;
}

int32 UExoLooseRockSubsystem::GetGrowingInstanceCount() const
{
	return WorldActor ? WorldActor->GetGrowingInstanceCount() : 0;
}

void UExoLooseRockSubsystem::DebugRegrowNearFocus(int32 RadiusChunks)
{
	if (!bWorldInitialized || !WorldActor)
	{
		return;
	}
	const FVector Focus = ComputeFocus();
	const FIntPoint FC = ExoLooseRocks::WorldToChunk(Focus);
	TArray<int64> ToUnload;
	for (const TPair<int64, FChunkRuntime>& Pair : Chunks)
	{
		if (ChebyshevDistance(Pair.Value.Coord, FC) <= RadiusChunks)
		{
			ToUnload.Add(Pair.Key);
		}
	}
	for (const int64 Key : ToUnload)
	{
		UnloadChunk(Key);
	}
	RefreshDesiredChunks(Focus);
	UE_LOG(LogExoWorld, Log, TEXT("Exo.Rock.Regrow: unloaded %d chunk(s) around focus (%.0f,%.0f) radius=%d: pending=%d growing=%d (Exo.Rock.SpawnAnim=%d)"),
		ToUnload.Num(), Focus.X, Focus.Y, RadiusChunks, PendingChunks.Num(), WorldActor->GetGrowingInstanceCount(), CVarExoRockSpawnAnim.GetValueOnGameThread());
}

static void ExoRockRegrowCommand(const TArray<FString>& Args, UWorld* World)
{
	UExoLooseRockSubsystem* Rocks = World ? World->GetSubsystem<UExoLooseRockSubsystem>() : nullptr;
	if (!Rocks || !Rocks->IsWorldInitialized())
	{
		return;
	}
	const int32 Radius = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, 6) : 1;
	Rocks->DebugRegrowNearFocus(Radius);
}

static FAutoConsoleCommandWithWorldAndArgs GExoRockRegrowCmd(
	TEXT("Exo.Rock.Regrow"),
	TEXT("Stage 5.5 QA: Exo.Rock.Regrow [radiusChunks=1] - unloads and reloads loose-rock chunks around the local player so the scale-in animation can be observed."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&ExoRockRegrowCommand));

FExoLooseRockStats UExoLooseRockSubsystem::GetStats() const
{
	FExoLooseRockStats S;
	S.Seed = WorldSeed;
	S.bAuthoritative = bAuthoritative;
	S.bInitialized = bWorldInitialized;
	S.LoadedChunks = Chunks.Num();
	S.PendingChunks = PendingChunks.Num();
	S.LoadedRocks = LoadedRocks.Num();
	S.VisibleInstances = WorldActor ? WorldActor->GetInstanceCount() : 0;
	S.PickedCount = PickedRocks.Num();
	S.PickEventsReceived = PickEventsReceived;
	S.StoneGrantedTotal = StoneGrantedTotal;
	S.HighlightRockId = GetHighlightRockId();
	S.FocusCm = ComputeFocus();
	return S;
}

bool UExoLooseRockSubsystem::FindRockTarget(AExoPlayerController* PC, FExoInteractionInfo& OutInfo) const
{
	if (!PC || !bWorldInitialized)
	{
		return false;
	}
	// Highlight + aim query are local-player-only visuals: never drive them from a remote/dedicated controller.
	if (!PC->IsLocalController())
	{
		return false;
	}
	// UI open (menu / inventory / chat / control panel): no rock target and no highlight.
	if (PC->IsGameplayBlockedByUI() || PC->IsMenuOpen())
	{
		SetHighlightRock(0);
		return false;
	}
	UWorld* World = GetWorld();
	if (!World || LoadedRocks.Num() == 0)
	{
		SetHighlightRock(0);
		return false;
	}

	FVector ViewLoc = FVector::ZeroVector;
	FRotator ViewRot = FRotator::ZeroRotator;
	PC->GetPlayerViewPoint(ViewLoc, ViewRot);
	if (ViewLoc.IsNearlyZero())
	{
		if (const APawn* Pawn = PC->GetPawn())
		{
			ViewLoc = Pawn->GetActorLocation() + FVector(0.0, 0.0, 68.0);
			ViewRot = PC->GetControlRotation();
		}
		else
		{
			SetHighlightRock(0);
			return false;
		}
	}
	FVector Dir = ViewRot.Vector();
	if (!Dir.Normalize())
	{
		Dir = FVector::ForwardVector;
	}

	const double ReachSq = static_cast<double>(ExoLooseRocks::PickReachCm) * static_cast<double>(ExoLooseRocks::PickReachCm);
	const double CosCone = FMath::Cos(FMath::DegreesToRadians(static_cast<double>(ExoLooseRocks::PickConeDegrees)));
	const double CosAssist = FMath::Cos(FMath::DegreesToRadians(static_cast<double>(ExoLooseRocks::PickAssistConeDegrees)));

	int32 BestId = 0;
	double BestDot = -2.0;
	double BestDistSq = 0.0;
	for (const TPair<int32, FLoadedRock>& Pair : LoadedRocks)
	{
		const FExoLooseRockGen& Rock = Pair.Value.Gen;
		if (Rock.Id == 0 || PickedRocks.Contains(Rock.Id))
		{
			continue;
		}
		const FVector To = Rock.CenterCm - ViewLoc;
		const double DistSq = To.SizeSquared();
		if (DistSq > ReachSq || DistSq < 1.0)
		{
			continue;
		}
		const double Dist = FMath::Sqrt(DistSq);
		const double CosLimit = Dist <= static_cast<double>(ExoLooseRocks::PickAssistDistCm) ? CosAssist : CosCone;
		const double Dot = FVector::DotProduct(Dir, To / Dist);
		if (Dot < CosLimit)
		{
			continue;
		}
		// Best aimed rock wins (largest dot); ties resolve to the nearest rock (stable id tie-break).
		const bool bBetter = Dot > BestDot + 1e-9
			|| (FMath::Abs(Dot - BestDot) <= 1e-9 && (DistSq < BestDistSq - 1e-6 || (FMath::Abs(DistSq - BestDistSq) <= 1e-6 && Rock.Id < BestId)));
		if (BestId == 0 || bBetter)
		{
			BestId = Rock.Id;
			BestDot = Dot;
			BestDistSq = DistSq;
		}
	}

	if (BestId == 0)
	{
		SetHighlightRock(0);
		return false;
	}
	const FLoadedRock* Best = LoadedRocks.Find(BestId);
	if (!Best)
	{
		SetHighlightRock(0);
		return false;
	}
	const FExoLooseRockGen& Rock = Best->Gen;

	OutInfo.bValid = true;
	OutInfo.Kind = EExoInteractKind::PickRock;
	OutInfo.KeyLabel = TEXT("F");
	OutInfo.Action = EXOLOC("Подобрать", "Pick up");
	OutInfo.Target = EXOLOC("Камень", "Stone");
	OutInfo.SubTarget = EXOLOC("+1–2 камня", "+1–2 stone");
	OutInfo.WorldLocation = Rock.CenterCm;
	OutInfo.Actor = nullptr;
	OutInfo.TargetId = static_cast<uint64>(Rock.Id);
	OutInfo.StructureId = 0;
	OutInfo.BlockIndex = -1;
	OutInfo.Progress01 = 0.0f;

	SetHighlightRock(BestId);
	return true;
}

void UExoLooseRockSubsystem::RequestPickRock(AExoPlayerController* PC, int32 RockId)
{
	if (!PC || RockId <= 0)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (PC->HasAuthority() && World->GetNetMode() != NM_Client)
	{
		ServerPickRock(PC, RockId);
		return;
	}
	if (PC->IsLocalController())
	{
		PC->Server_RequestPickRock(RockId);
	}
}

bool UExoLooseRockSubsystem::ServerPickRock(AExoPlayerController* Requester, int32 RockId)
{
	if (!Requester || RockId <= 0 || !bWorldInitialized || !bAuthoritative)
	{
		return false;
	}
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client)
	{
		return false;
	}
	const FLoadedRock* Found = LoadedRocks.Find(RockId);
	if (!Found)
	{
		return false; // unknown / not streamed on the server / already picked
	}
	if (PickedRocks.Contains(RockId))
	{
		return false;
	}

	// Per-requester anti-spam (real seconds).
	const double NowReal = FPlatformTime::Seconds();
	if (const double* Last = LastPickRealTime.Find(Requester))
	{
		if (NowReal - *Last < RockPickRateLimitSeconds)
		{
			return false;
		}
	}
	LastPickRealTime.Add(Requester, NowReal);

	// Distance check: camera (or pawn eye fallback) to the rock centre <= 350 cm.
	FVector ViewLoc = FVector::ZeroVector;
	FRotator ViewRot = FRotator::ZeroRotator;
	Requester->GetPlayerViewPoint(ViewLoc, ViewRot);
	if (ViewLoc.IsNearlyZero())
	{
		if (const APawn* Pawn = Requester->GetPawn())
		{
			ViewLoc = Pawn->GetActorLocation() + FVector(0.0, 0.0, 68.0);
		}
		else
		{
			return false;
		}
	}
	const double Dist = FVector::Dist(ViewLoc, Found->Gen.CenterCm);
	if (!FMath::IsFinite(Dist) || Dist > static_cast<double>(ExoLooseRocks::ServerMaxPickDistanceCm))
	{
		UE_LOG(LogExoWorld, Verbose, TEXT("Rock pick rejected: id=%d too far (%.0f cm > %.0f cm) for %s."),
			RockId, Dist, static_cast<double>(ExoLooseRocks::ServerMaxPickDistanceCm), *Requester->GetName());
		return false;
	}

	// Commit: mark picked, hide locally, grant stone x (1 + (Id & 1)).
	const int32 Amount = ExoLooseRocks::PickAmountFor(RockId);
	const FIntPoint RockChunk = ExoLooseRocks::WorldToChunk(Found->Gen.LocationCm);
	PickedRocks.Add(RockId);
	RemoveRockVisual(RockId);
	LoadedRocks.Remove(RockId);
	bDirty = true;

	int32 Leftover = 0;
	int32 StoneNow = 0;
	if (UExoInventoryComponent* Inventory = Requester->GetInventory())
	{
		Leftover = Inventory->GrantItem(FName(TEXT("stone")), Amount);
		StoneNow = Inventory->CountItem(FName(TEXT("stone")));
		if (Amount - FMath::Max(0, Leftover) > 0)
		{
			Inventory->NotifyOwnerPickup(FName(TEXT("stone")), Amount - FMath::Max(0, Leftover)); // Stage 5.5: pickup feed line
		}
	}
	StoneGrantedTotal += FMath::Max(0, Amount - FMath::Max(0, Leftover));

	// Notify every remote controller (live clients + the remote requester); the host's own copy is already updated.
	int32 Notified = 0;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get()))
		{
			if (!PC->IsLocalController())
			{
				PC->Client_ReceiveRockPick(RockId);
				++Notified;
			}
		}
	}

	UE_LOG(LogExoWorld, Log, TEXT("Rock picked: id=%d variant=%d chunk=(%d, %d) amount=%d leftover=%d stone_now=%d by=%s server=%s (picked total %d, remote notified %d)."),
		RockId, static_cast<int32>(Found->Gen.Variant), RockChunk.X, RockChunk.Y, Amount, FMath::Max(0, Leftover), StoneNow,
		*Requester->GetName(), *GetName(), PickedRocks.Num(), Notified);
	return true;
}

void UExoLooseRockSubsystem::HandlePickEvent(int32 RockId)
{
	if (RockId <= 0)
	{
		return;
	}
	PickedRocks.Add(RockId);
	if (LoadedRocks.Contains(RockId))
	{
		RemoveRockVisual(RockId);
		LoadedRocks.Remove(RockId);
	}
	if (WorldActor && WorldActor->GetHighlightRockId() == RockId)
	{
		WorldActor->SetHighlightRock(0);
	}
	++PickEventsReceived;
	UE_LOG(LogExoWorld, Verbose, TEXT("Rock pick event applied: id=%d (picked total %d, loaded %d)."), RockId, PickedRocks.Num(), LoadedRocks.Num());
}

void UExoLooseRockSubsystem::HandleSyncRequest(AExoPlayerController* Requester)
{
	if (!Requester || !bWorldInitialized || !bAuthoritative)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client)
	{
		return;
	}
	TArray<int32> Ids;
	Ids.Reserve(PickedRocks.Num());
	for (const int32 Id : PickedRocks)
	{
		if (Id > 0)
		{
			Ids.Add(Id);
		}
	}
	Ids.Sort();
	for (const int32 Id : Ids)
	{
		Requester->Client_ReceiveRockPick(Id);
	}
	Requester->Client_ReceiveRockSyncDone(Ids.Num());
	UE_LOG(LogExoNet, Log, TEXT("Rock sync: sent %d picked rock id(s) to %s."), Ids.Num(), *Requester->GetName());
}

// ============================================================================ Persistence

bool UExoLooseRockSubsystem::SaveToDisk()
{
	if (!bAuthoritative || SlotDir.IsEmpty())
	{
		return false;
	}
	const FString Path = FPaths::Combine(SlotDir, ExoLooseRockPersistence::FileName());
	if (!ExoLooseRockPersistence::SaveToFile(Path, WorldSeed, PickedRocks))
	{
		UE_LOG(LogExoWorld, Warning, TEXT("Loose rocks: failed to save %s"), *Path);
		return false;
	}
	bDirty = false;
	LastSaveRealTime = FPlatformTime::Seconds();
	return true;
}

bool UExoLooseRockSubsystem::LoadFromDisk()
{
	if (SlotDir.IsEmpty())
	{
		return false;
	}
	const FString Path = FPaths::Combine(SlotDir, ExoLooseRockPersistence::FileName());
	TSet<int32> Loaded;
	if (!ExoLooseRockPersistence::LoadFromFile(Path, WorldSeed, Loaded))
	{
		return false;
	}
	PickedRocks = MoveTemp(Loaded);
	return true;
}
