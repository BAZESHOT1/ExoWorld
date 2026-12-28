// ExoWorld Stage 4 — placed building blocks registry + persistence (Agent CORE).
#include "Stage4/ExoBuildingSubsystem.h"
#include "Stage4/ExoBuildBlockActor.h"
#include "Stage4/ExoBuildingRegistry.h"
#include "Core/ExoLog.h"
#include "World/ExoWorldManager.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/MemoryReader.h"
#include "Stats/Stats.h"

namespace
{
	/** blocks.exob: uint32 Magic, uint32 Version, int32 Count, Count x { FString BlockId, float X,Y,Z,Yaw,Size, int32 Stage }. */
	constexpr uint32 GBlockFileMagic = 0x424F5845; // "EXOB"
	constexpr uint32 GBlockFileVersion = 1;
	constexpr int32 GBlockFileMaxRecords = 100000;
	/** Overlap tolerance: blocks that only touch (or interpenetrate by <= 2 cm) are allowed. */
	constexpr float GBlockOverlapToleranceCm = 2.0f;
	/** Server save throttle. */
	constexpr double GBlockAutosaveIntervalSeconds = 2.0;

	FBox ExoBuildingShrinkBoundsForOverlap(const FBox& Bounds, float ToleranceCm)
	{
		FVector Min = Bounds.Min + FVector(ToleranceCm);
		FVector Max = Bounds.Max - FVector(ToleranceCm);
		if (Min.X > Max.X || Min.Y > Max.Y || Min.Z > Max.Z)
		{
			const FVector Center = Bounds.GetCenter();
			Min = Center;
			Max = Center;
		}
		return FBox(Min, Max);
	}

	FString SanitizeBuildingSlotFolder(const FString& InSlot)
	{
		FString Out;
		Out.Reserve(FMath::Min(InSlot.Len(), 64));
		for (const TCHAR C : InSlot)
		{
			const bool bAlpha = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z'));
			const bool bDigit = C >= TEXT('0') && C <= TEXT('9');
			if (bAlpha || bDigit || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
				if (Out.Len() >= 64)
				{
					break;
				}
			}
		}
		return Out;
	}
}

UExoBuildingSubsystem* UExoBuildingSubsystem::Get(const UObject* WorldContext)
{
	if (!WorldContext)
	{
		return nullptr;
	}
	UWorld* World = WorldContext->GetWorld();
	return World ? World->GetSubsystem<UExoBuildingSubsystem>() : nullptr;
}

void UExoBuildingSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bLoaded = false;
	bDirty = false;
	bHasPendingSave = false;
	LastSaveRealTime = -1000.0;
	CachedSlot.Reset();
}

void UExoBuildingSubsystem::Deinitialize()
{
	if (IsAuthority() && bLoaded)
	{
		SaveToDisk();
	}
	Super::Deinitialize();
}

bool UExoBuildingSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

bool UExoBuildingSubsystem::IsTickable() const
{
	const UWorld* World = GetWorld();
	return !IsTemplate() && World != nullptr && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE);
}

TStatId UExoBuildingSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoBuildingSubsystem, STATGROUP_Tickables);
}

bool UExoBuildingSubsystem::IsAuthority() const
{
	const UWorld* World = GetWorld();
	return World && World->GetNetMode() != NM_Client;
}

void UExoBuildingSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (!IsAuthority() || !GetWorld())
	{
		return;
	}
	AExoWorldManager* Manager = AExoWorldManager::Find(GetWorld());
	if (!Manager || !Manager->IsWorldReady())
	{
		return;
	}
	if (!bLoaded)
	{
		LoadFromDisk();
	}
	if (bDirty)
	{
		const double Now = FPlatformTime::Seconds();
		if (bHasPendingSave || Now - LastSaveRealTime >= GBlockAutosaveIntervalSeconds)
		{
			SaveToDisk();
		}
	}
}

// ============================================================================ spawning / queries

AExoBuildBlockActor* UExoBuildingSubsystem::SpawnBlockServer(FName BlockId, const FVector& LocationCm, float YawDeg, float SizeCm, int32 Stage)
{
	if (!IsAuthority() || !GetWorld())
	{
		return nullptr;
	}
	const FExoBuildBlockDef* Def = ExoBuilding::Find(BlockId);
	if (!Def)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("Building: SpawnBlockServer rejected unknown block id '%s'."), *BlockId.ToString());
		return nullptr;
	}
	if (LocationCm.ContainsNaN() || !FMath::IsFinite(YawDeg) || !FMath::IsFinite(SizeCm))
	{
		return nullptr;
	}
	const float ResolvedSize = SizeCm > 0.0f ? FMath::Clamp(SizeCm, 10.0f, 500.0f) : Def->SizeCm;
	const float ResolvedYaw = FRotator::NormalizeAxis(YawDeg);
	const int32 ResolvedStage = FMath::Clamp(Stage, 0, 2);

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AExoBuildBlockActor* Block = GetWorld()->SpawnActor<AExoBuildBlockActor>(
		AExoBuildBlockActor::StaticClass(), FTransform(FRotator(0.0f, ResolvedYaw, 0.0f), LocationCm), Params);
	if (!Block)
	{
		return nullptr;
	}
	Block->InitBlockServer(BlockId, ResolvedYaw, ResolvedSize, ResolvedStage);
	MarkDirty();
	return Block;
}

bool UExoBuildingSubsystem::RemoveBlockServer(AExoBuildBlockActor* Block)
{
	if (!IsAuthority() || !IsValid(Block))
	{
		return false;
	}
	Block->Destroy();
	MarkDirty();
	return true;
}

void UExoBuildingSubsystem::GetAllBlocks(TArray<AExoBuildBlockActor*>& Out) const
{
	Out.Reset();
	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<AExoBuildBlockActor> It(World); It; ++It)
		{
			if (IsValid(*It))
			{
				Out.Add(*It);
			}
		}
	}
}

bool UExoBuildingSubsystem::OverlapsExisting(const FBox& Bounds, const AExoBuildBlockActor* Ignore) const
{
	const FBox Probe = ExoBuildingShrinkBoundsForOverlap(Bounds, GBlockOverlapToleranceCm);
	TArray<AExoBuildBlockActor*> Blocks;
	GetAllBlocks(Blocks);
	for (const AExoBuildBlockActor* Block : Blocks)
	{
		if (!Block || Block == Ignore)
		{
			continue;
		}
		if (Block->GetBlockBounds().Intersect(Probe))
		{
			return true;
		}
	}
	return false;
}

AExoBuildBlockActor* UExoBuildingSubsystem::FindBlockAt(const FVector& LocationCm, float ToleranceCm, bool bRequireUpgradeable) const
{
	TArray<AExoBuildBlockActor*> Blocks;
	GetAllBlocks(Blocks);
	AExoBuildBlockActor* Best = nullptr;
	double BestDistSq = TNumericLimits<double>::Max();
	for (AExoBuildBlockActor* Block : Blocks)
	{
		if (!Block || (bRequireUpgradeable && Block->Stage >= 2))
		{
			continue;
		}
		const FBox Box = Block->GetBlockBounds().ExpandBy(static_cast<double>(FMath::Max(0.0f, ToleranceCm)));
		if (Box.IsInside(LocationCm))
		{
			const double DistSq = FVector::DistSquared(Block->GetBlockCenter(), LocationCm);
			if (DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				Best = Block;
			}
		}
	}
	return Best;
}

AExoBuildBlockActor* UExoBuildingSubsystem::FindBlockInReach(const FVector& OriginCm, const FVector& Direction, float MaxDistCm, FVector* OutHitCm, bool bRequireUpgradeable) const
{
	if (OutHitCm)
	{
		*OutHitCm = OriginCm;
	}
	FVector Dir = Direction;
	if (!Dir.Normalize() || MaxDistCm <= 0.0f)
	{
		return nullptr;
	}
	TArray<AExoBuildBlockActor*> Blocks;
	GetAllBlocks(Blocks);
	AExoBuildBlockActor* Best = nullptr;
	double BestT = static_cast<double>(MaxDistCm) + 1.0;

	for (AExoBuildBlockActor* Block : Blocks)
	{
		if (!Block || (bRequireUpgradeable && Block->Stage >= 2))
		{
			continue;
		}
		// Small forgiveness margin so edges of blocks are easy to target.
		const FBox Box = Block->GetBlockBounds().ExpandBy(4.0);
		double TMin = 0.0;
		double TMax = static_cast<double>(MaxDistCm);
		bool bHit = true;
		for (int32 Axis = 0; Axis < 3 && bHit; ++Axis)
		{
			const double O = OriginCm[Axis];
			const double D = Dir[Axis];
			const double Min = Box.Min[Axis];
			const double Max = Box.Max[Axis];
			if (FMath::Abs(D) < 1e-8)
			{
				if (O < Min || O > Max)
				{
					bHit = false;
				}
				continue;
			}
			double T1 = (Min - O) / D;
			double T2 = (Max - O) / D;
			if (T1 > T2)
			{
				Swap(T1, T2);
			}
			TMin = FMath::Max(TMin, T1);
			TMax = FMath::Min(TMax, T2);
			if (TMin > TMax)
			{
				bHit = false;
			}
		}
		if (bHit && TMin >= 0.0 && TMin <= static_cast<double>(MaxDistCm) && TMin < BestT)
		{
			BestT = TMin;
			Best = Block;
		}
	}

	if (Best && OutHitCm)
	{
		*OutHitCm = OriginCm + Dir * BestT;
	}
	return Best;
}

// ============================================================================ persistence

bool UExoBuildingSubsystem::ResolveSaveFilePath(FString& OutPath) const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	if (const AExoWorldManager* Manager = AExoWorldManager::Find(World))
	{
		if (Manager->IsWorldReady())
		{
			const FString Slot = SanitizeBuildingSlotFolder(Manager->GetSaveSlot());
			if (!Slot.IsEmpty())
			{
				CachedSlot = Slot;
			}
		}
	}
	if (CachedSlot.IsEmpty())
	{
		return false;
	}
	OutPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), CachedSlot, TEXT("blocks.exob"));
	return true;
}

void UExoBuildingSubsystem::SaveToDisk()
{
	if (!IsAuthority())
	{
		return;
	}
	FString Path;
	if (!ResolveSaveFilePath(Path))
	{
		return;
	}

	TArray<AExoBuildBlockActor*> Blocks;
	GetAllBlocks(Blocks);

	FBufferArchive Ar;
	uint32 Magic = GBlockFileMagic;
	uint32 Version = GBlockFileVersion;
	int32 Count = 0;
	Ar << Magic << Version << Count; // placeholder count, patched below
	for (const AExoBuildBlockActor* Block : Blocks)
	{
		if (!Block || Block->BlockId.IsNone())
		{
			continue;
		}
		FString IdString = Block->BlockId.ToString();
		const FVector Loc = Block->GetBlockCenter();
		float X = static_cast<float>(Loc.X);
		float Y = static_cast<float>(Loc.Y);
		float Z = static_cast<float>(Loc.Z);
		float Yaw = Block->YawDegrees;
		float Size = Block->SizeCm;
		int32 Stage = Block->Stage;
		Ar << IdString << X << Y << Z << Yaw << Size << Stage;
		++Count;
	}
	// Patch the record count (header layout: uint32 magic, uint32 version, int32 count).
	if (Ar.Num() >= static_cast<int32>(sizeof(uint32) * 2 + sizeof(int32)))
	{
		FMemory::Memcpy(Ar.GetData() + sizeof(uint32) * 2, &Count, sizeof(int32));
	}

	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
	const FString TempPath = Path + TEXT(".tmp");
	if (!FFileHelper::SaveArrayToFile(Ar, *TempPath))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Building: failed to write '%s'."), *TempPath);
		return;
	}
	if (!IFileManager::Get().Move(*Path, *TempPath, true, true))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Building: failed to move '%s' -> '%s'."), *TempPath, *Path);
		return;
	}
	LastSaveRealTime = FPlatformTime::Seconds();
	bDirty = false;
	bHasPendingSave = false;
	UE_LOG(LogExoSave, Verbose, TEXT("Building: saved %d block(s) to %s."), Count, *Path);
}

void UExoBuildingSubsystem::LoadFromDisk()
{
	if (!IsAuthority() || bLoaded)
	{
		return;
	}
	FString Path;
	if (!ResolveSaveFilePath(Path))
	{
		return;
	}
	bLoaded = true;
	if (!IFileManager::Get().FileExists(*Path))
	{
		bDirty = false;
		return;
	}

	TArray<uint8> Data;
	if (!FFileHelper::LoadFileToArray(Data, *Path) || Data.Num() < static_cast<int32>(sizeof(uint32) * 2 + sizeof(int32)))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Building: '%s' is empty or unreadable; ignoring."), *Path);
		bDirty = false;
		return;
	}

	FMemoryReader Reader(Data, true);
	uint32 Magic = 0;
	uint32 Version = 0;
	int32 Count = 0;
	Reader << Magic << Version << Count;
	if (Reader.IsError() || Magic != GBlockFileMagic || Version != GBlockFileVersion || Count < 0 || Count > GBlockFileMaxRecords)
	{
		UE_LOG(LogExoSave, Warning, TEXT("Building: '%s' has an unsupported header (magic %u version %u count %d); ignoring."), *Path, Magic, Version, Count);
		bDirty = false;
		return;
	}

	int32 Spawned = 0;
	int32 Skipped = 0;
	for (int32 I = 0; I < Count; ++I)
	{
		FString IdString;
		float X = 0.0f, Y = 0.0f, Z = 0.0f, Yaw = 0.0f, Size = 0.0f;
		int32 Stage = 0;
		Reader << IdString << X << Y << Z << Yaw << Size << Stage;
		if (Reader.IsError())
		{
			UE_LOG(LogExoSave, Warning, TEXT("Building: '%s' is truncated after %d of %d record(s)."), *Path, I, Count);
			break;
		}
		const FName BlockId(*IdString);
		if (!ExoBuilding::Find(BlockId) || !FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z)
			|| !FMath::IsFinite(Yaw) || !FMath::IsFinite(Size))
		{
			++Skipped;
			continue;
		}
		if (SpawnBlockServer(BlockId, FVector(X, Y, Z), Yaw, Size, Stage))
		{
			++Spawned;
		}
		else
		{
			++Skipped;
		}
	}
	bDirty = false;
	bHasPendingSave = false;
	LastSaveRealTime = FPlatformTime::Seconds();
	UE_LOG(LogExoSave, Log, TEXT("Building: loaded %d block(s) from %s (%d skipped)."), Spawned, *Path, Skipped);
}
