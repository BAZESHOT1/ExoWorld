#include "Persistence/ExoWorldPersistence.h"

#include "Core/ExoLog.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

namespace ExoWorldPersistencePrivate
{
	const TCHAR* const ManifestFileName = TEXT("world.exom");
	const TCHAR* const ManifestTempSuffix = TEXT(".tmp");
	const TCHAR* const ChunkFilePattern = TEXT("c_*.exod");
	const TCHAR* const ChunkFilePrefix = TEXT("c_");
	const TCHAR* const ChunkFileSuffix = TEXT(".exod");
	const TCHAR* const VegFilePattern = TEXT("v_*.exov");
	const TCHAR* const VegFilePrefix = TEXT("v_");
	const TCHAR* const VegFileSuffix = TEXT(".exov");
	const TCHAR* const WaterFilePattern = TEXT("w_*.exow");
	const TCHAR* const WaterFilePrefix = TEXT("w_");
	const TCHAR* const WaterFileSuffix = TEXT(".exow");

	constexpr int32 MaxSlotNameLength = 64;
	constexpr int32 MaxChunkCells = 4096;
	constexpr float MaxVoxelSizeCm = 100000.0f;
	constexpr float VoxelSizeMatchTolerance = 0.01f;
	constexpr double MaxAbsChunkCoordinate = 1.0e9;

	/** Keeps only [A-Za-z0-9_-], truncates to MaxSlotNameLength. */
	FString SanitizeSlotName(const FString& InName)
	{
		FString Out;
		Out.Reserve(FMath::Min(InName.Len(), MaxSlotNameLength));
		for (const TCHAR C : InName)
		{
			const bool bAsciiAlpha = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z'));
			const bool bAsciiDigit = (C >= TEXT('0') && C <= TEXT('9'));
			if (bAsciiAlpha || bAsciiDigit || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
				if (Out.Len() >= MaxSlotNameLength)
				{
					break;
				}
			}
		}
		return Out;
	}

	FString ManifestPathFor(const FString& InSlotDir)
	{
		return FPaths::Combine(InSlotDir, ManifestFileName);
	}

	FString ChunkFileNameFor(const FIntVector& Coord)
	{
		return FString::Printf(TEXT("c_%d_%d_%d.exod"), Coord.X, Coord.Y, Coord.Z);
	}

	FString VegFileNameFor(const FIntVector& Coord)
	{
		return FString::Printf(TEXT("v_%d_%d_%d.exov"), Coord.X, Coord.Y, Coord.Z);
	}

	FString WaterFileNameFor(const FIntVector& Coord)
	{
		return FString::Printf(TEXT("w_%d_%d_%d.exow"), Coord.X, Coord.Y, Coord.Z);
	}

	/** Strict canonical base-10 int32 parse: optional '-', digits only, no leading zeros, no overflow. */
	bool ParseInt32Token(const FString& Token, int32& OutValue)
	{
		const int32 Len = Token.Len();
		if (Len == 0 || Len > 11)
		{
			return false;
		}

		int32 Index = 0;
		bool bNegative = false;
		if (Token[0] == TEXT('-'))
		{
			bNegative = true;
			Index = 1;
			if (Len == 1)
			{
				return false;
			}
		}

		const TCHAR FirstDigit = Token[Index];
		if (FirstDigit < TEXT('0') || FirstDigit > TEXT('9'))
		{
			return false;
		}
		if (FirstDigit == TEXT('0') && (Len - Index) > 1)
		{
			return false; // leading zero (e.g. "01")
		}
		if (bNegative && FirstDigit == TEXT('0'))
		{
			return false; // "-0"
		}

		int64 Value = 0;
		for (; Index < Len; ++Index)
		{
			const TCHAR C = Token[Index];
			if (C < TEXT('0') || C > TEXT('9'))
			{
				return false;
			}
			Value = Value * 10 + static_cast<int64>(C - TEXT('0'));
			if (Value > 2147483648LL)
			{
				return false;
			}
		}

		if (bNegative)
		{
			if (Value > 2147483648LL)
			{
				return false;
			}
			OutValue = static_cast<int32>(-Value);
		}
		else
		{
			if (Value > 2147483647LL)
			{
				return false;
			}
			OutValue = static_cast<int32>(Value);
		}
		return true;
	}

	/** Parses "<prefix><x>_<y>_<z><suffix>" (case-insensitive prefix/suffix). Temp files are rejected. */
	bool ParseCoordFileName(const FString& FileName, const TCHAR* Prefix, const TCHAR* Suffix, FIntVector& OutCoord)
	{
		const int32 PrefixLen = 2; // "c_" / "v_"
		const int32 SuffixLen = 5; // ".exod" / ".exov"
		if (FileName.Len() <= PrefixLen + SuffixLen)
		{
			return false;
		}
		if (!FileName.StartsWith(Prefix, ESearchCase::IgnoreCase) || !FileName.EndsWith(Suffix, ESearchCase::IgnoreCase))
		{
			return false;
		}

		const FString Body = FileName.Mid(PrefixLen, FileName.Len() - PrefixLen - SuffixLen);
		TArray<FString> Parts;
		Body.ParseIntoArray(Parts, TEXT("_"), false);
		if (Parts.Num() != 3)
		{
			return false;
		}

		int32 X = 0;
		int32 Y = 0;
		int32 Z = 0;
		if (!ParseInt32Token(Parts[0], X) || !ParseInt32Token(Parts[1], Y) || !ParseInt32Token(Parts[2], Z))
		{
			return false;
		}

		OutCoord = FIntVector(X, Y, Z);
		return true;
	}

	/** Parses "c_<x>_<y>_<z>.exod" (case-insensitive prefix/suffix). Temp files are rejected. */
	bool ParseChunkFileName(const FString& FileName, FIntVector& OutCoord)
	{
		return ParseCoordFileName(FileName, ChunkFilePrefix, ChunkFileSuffix, OutCoord);
	}

	/** Parses "v_<x>_<y>_<z>.exov" (case-insensitive prefix/suffix). Temp files are rejected. */
	bool ParseVegFileName(const FString& FileName, FIntVector& OutCoord)
	{
		return ParseCoordFileName(FileName, VegFilePrefix, VegFileSuffix, OutCoord);
	}

	/** Parses "w_<x>_<y>_<z>.exow" (case-insensitive prefix/suffix). Temp files are rejected. */
	bool ParseWaterFileName(const FString& FileName, FIntVector& OutCoord)
	{
		return ParseCoordFileName(FileName, WaterFilePrefix, WaterFileSuffix, OutCoord);
	}

	/** Deterministic coordinate order (X, then Y, then Z) so callers get stable results across platforms. */
	void SortCoords(TArray<FIntVector>& Coords)
	{
		Coords.Sort([](const FIntVector& A, const FIntVector& B)
		{
			if (A.X != B.X)
			{
				return A.X < B.X;
			}
			if (A.Y != B.Y)
			{
				return A.Y < B.Y;
			}
			return A.Z < B.Z;
		});
	}

	/** Values shared by the write path and the read path so a file we write always loads back. */
	bool AreOpValuesValid(double CenterX, double CenterY, double CenterZ, double AxisX, double AxisY, double AxisZ, double RadiusCm, double LengthCm)
	{
		if (!FMath::IsFinite(CenterX) || !FMath::IsFinite(CenterY) || !FMath::IsFinite(CenterZ))
		{
			return false;
		}
		if (!FMath::IsFinite(AxisX) || !FMath::IsFinite(AxisY) || !FMath::IsFinite(AxisZ))
		{
			return false;
		}
		if (!FMath::IsFinite(RadiusCm) || !FMath::IsFinite(LengthCm))
		{
			return false;
		}
		if (RadiusCm < 0.0 || LengthCm < 0.0)
		{
			return false;
		}
		if (FMath::Abs(CenterX) > MaxAbsChunkCoordinate || FMath::Abs(CenterY) > MaxAbsChunkCoordinate || FMath::Abs(CenterZ) > MaxAbsChunkCoordinate)
		{
			return false;
		}
		return true;
	}

	bool IsOpValidForDisk(const FExoDigOp& Op)
	{
		return AreOpValuesValid(Op.Center.X, Op.Center.Y, Op.Center.Z, Op.Axis.X, Op.Axis.Y, Op.Axis.Z, Op.RadiusCm, Op.LengthCm);
	}

	int32 ChunkOpBytesForVersion(uint32 Version)
	{
		switch (Version)
		{
		case 1: return FExoWorldPersistence::ChunkOpBytesV1;
		case 2: return FExoWorldPersistence::ChunkOpBytesV2;
		default: return FExoWorldPersistence::ChunkOpBytesV3;
		}
	}

	int32 ManifestBytesForVersion(uint32 Version)
	{
		switch (Version)
		{
		case 1: return FExoWorldPersistence::ManifestBytesV1;
		case 2: return FExoWorldPersistence::ManifestBytesV2;
		case 3: return FExoWorldPersistence::ManifestBytesV3;
		case 4: return FExoWorldPersistence::ManifestBytesV4;
		default: return FExoWorldPersistence::ManifestBytesV5;
		}
	}

	/** Values shared by the vegetation write and read paths so a file we write always loads back. */
	bool AreVegEventValuesFinite(const FExoVegEvent& Event)
	{
		return FMath::IsFinite(Event.Health)
			&& FMath::IsFinite(Event.HitHeightCm)
			&& FMath::IsFinite(Event.HitYawDegrees)
			&& FMath::IsFinite(Event.FallYawDegrees)
			&& FMath::IsFinite(Event.FinalLocation.X)
			&& FMath::IsFinite(Event.FinalLocation.Y)
			&& FMath::IsFinite(Event.FinalLocation.Z)
			&& FMath::IsFinite(Event.FinalYawDegrees)
			&& FMath::IsFinite(Event.FinalPitchDegrees)
			&& FMath::IsFinite(Event.FinalRollDegrees);
	}

	/** Values shared by the water write and read paths so a file we write always loads back. */
	bool IsWaterCellRecordValid(const FIntVector& ChunkCoord, const FIntVector& Cell, float VolumeCm3)
	{
		if (ExoWater::CellToChunkCoord(Cell) != ChunkCoord)
		{
			return false;
		}
		if (!FMath::IsFinite(VolumeCm3) || VolumeCm3 < 0.0f)
		{
			return false;
		}
		return true;
	}

	bool IsWaterBarrierRecordValid(const FIntVector& ChunkCoord, const FIntVector& Cell)
	{
		return ExoWater::CellToChunkCoord(Cell) == ChunkCoord;
	}

	bool IsValidChunkCells(int32 InChunkCells)
	{
		return InChunkCells > 0 && InChunkCells <= MaxChunkCells;
	}

	bool IsValidVoxelSize(float InVoxelSizeCm)
	{
		return FMath::IsFinite(InVoxelSizeCm) && InVoxelSizeCm > 0.0f && InVoxelSizeCm <= MaxVoxelSizeCm;
	}
}

FExoWorldPersistence::FExoWorldPersistence()
{
}

FExoWorldPersistence::~FExoWorldPersistence()
{
	Close();
}

FString FExoWorldPersistence::MakeDefaultRootDir()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"));
}

bool FExoWorldPersistence::Open(const FString& InRootDir, const FString& InSlotName, uint32 WorldSeed, int32 InChunkCells, float InVoxelSizeCm, bool bResetExisting, FString* OutError)
{
	using namespace ExoWorldPersistencePrivate;

	Close();
	LastError.Reset();

	auto Fail = [this, OutError](const FString& Message) -> bool
	{
		Close();
		LastError = Message;
		if (OutError)
		{
			*OutError = Message;
		}
		// Returned to the caller, which logs at the appropriate level; keep library-level validation
		// failures at Warning so unattended seed-mismatch probes do not count as engine errors.
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *Message);
		return false;
	};

	if (!IsValidChunkCells(InChunkCells))
	{
		return Fail(FString::Printf(TEXT("Invalid chunk configuration: ChunkCells=%d (expected 1..%d)"), InChunkCells, MaxChunkCells));
	}
	if (!IsValidVoxelSize(InVoxelSizeCm))
	{
		return Fail(FString::Printf(TEXT("Invalid chunk configuration: VoxelSizeCm=%.3f"), InVoxelSizeCm));
	}

	const FString SanitizedSlot = SanitizeSlotName(InSlotName);
	if (SanitizedSlot.IsEmpty())
	{
		return Fail(FString::Printf(TEXT("Invalid save slot name '%s' (allowed characters: A-Z, a-z, 0-9, '_', '-')"), *InSlotName));
	}
	if (!SanitizedSlot.Equals(InSlotName, ESearchCase::CaseSensitive))
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Save slot name '%s' sanitized to '%s'"), *InSlotName, *SanitizedSlot);
	}

	FString ResolvedRoot = InRootDir.IsEmpty() ? MakeDefaultRootDir() : InRootDir;
	ResolvedRoot = FPaths::ConvertRelativePathToFull(ResolvedRoot);
	FPaths::NormalizeDirectoryName(ResolvedRoot);

	RootDir = ResolvedRoot;
	SlotName = SanitizedSlot;
	SlotDir = FPaths::Combine(RootDir, SlotName);

	IFileManager& FileManager = IFileManager::Get();
	if (!FileManager.MakeDirectory(*SlotDir, true) && !FileManager.DirectoryExists(*SlotDir))
	{
		return Fail(FString::Printf(TEXT("Could not create save slot directory '%s'"), *SlotDir));
	}

	const FString ManifestPath = ManifestPathFor(SlotDir);
	const bool bManifestExists = FileManager.FileExists(*ManifestPath);

	if (bManifestExists && !bResetExisting)
	{
		uint32 DiskSeed = 0;
		int32 DiskCells = 0;
		float DiskVoxelSize = 0.0f;
		FString ReadError;
		if (!ReadManifest(DiskSeed, DiskCells, DiskVoxelSize, &ReadError))
		{
			return Fail(FString::Printf(TEXT("Save slot '%s' has an unreadable manifest: %s"), *SlotName, *ReadError));
		}

		if (DiskSeed != WorldSeed)
		{
			return Fail(FString::Printf(TEXT("Save slot '%s' belongs to world seed %u, not %u"), *SlotName, DiskSeed, WorldSeed));
		}
		if (DiskCells != InChunkCells)
		{
			return Fail(FString::Printf(TEXT("Save slot '%s' uses ChunkCells=%d, not %d"), *SlotName, DiskCells, InChunkCells));
		}
		if (!FMath::IsNearlyEqual(DiskVoxelSize, InVoxelSizeCm, VoxelSizeMatchTolerance))
		{
			return Fail(FString::Printf(TEXT("Save slot '%s' uses VoxelSizeCm=%.3f, not %.3f"), *SlotName, DiskVoxelSize, InVoxelSizeCm));
		}

		// Older known versions were accepted by ReadManifest; persist the upgraded manifest now that
		// the slot is known to match the requested world configuration.
		if (StoredVersion < CurrentVersion)
		{
			const uint32 OldVersion = StoredVersion;
			StoredVersion = CurrentVersion;
			if (WriteManifest())
			{
				UE_LOG(LogExoSave, Display, TEXT("Migrated save slot '%s' manifest from version %u to %u"), *SlotName, OldVersion, CurrentVersion);
			}
			else
			{
				StoredVersion = OldVersion;
				UE_LOG(LogExoSave, Warning, TEXT("Save slot '%s' opened as version %u, but the migrated manifest could not be written"), *SlotName, OldVersion);
			}
		}

		bOpen = true;
		UE_LOG(LogExoSave, Log, TEXT("Opened save slot '%s' (version %u, seed %u, %d chunk delta file(s), %d vegetation delta file(s), %d water delta file(s)) at %s"), *SlotName, StoredVersion, StoredSeed, SavedChunkCount, SavedVegChunkCount, SavedWaterChunkCount, *SlotDir);
		return true;
	}

	// Fresh slot, explicit reset, or an inherited directory without a manifest (orphaned chunk files).
	if (!DeleteSlotContents())
	{
		return Fail(FString::Printf(TEXT("Could not clear save slot directory '%s'"), *SlotDir));
	}

	StoredSeed = WorldSeed;
	StoredVersion = CurrentVersion;
	SavedCells = InChunkCells;
	SavedVoxelSizeCm = InVoxelSizeCm;
	SavedChunkCount = 0;
	SavedVegChunkCount = 0;
	SavedWaterChunkCount = 0;
	LastSequence = 0;
	SaveCounter = 0;
	VegSaveCounter = 0;
	WaterSaveCounter = 0;

	if (!WriteManifest())
	{
		return Fail(FString::Printf(TEXT("Could not write manifest for save slot '%s' at '%s'"), *SlotName, *SlotDir));
	}

	bOpen = true;
	UE_LOG(LogExoSave, Log, TEXT("%s save slot '%s' (version %u, seed %u, ChunkCells=%d, VoxelSizeCm=%.1f) at %s"),
		bResetExisting ? TEXT("Reset and created") : TEXT("Created"), *SlotName, StoredVersion, StoredSeed, SavedCells, SavedVoxelSizeCm, *SlotDir);
	return true;
}

void FExoWorldPersistence::Close()
{
	bOpen = false;
	RootDir.Reset();
	SlotDir.Reset();
	SlotName.Reset();
	StoredSeed = 0;
	StoredVersion = 0;
	SavedCells = 0;
	SavedVoxelSizeCm = 100.0f;
	SaveCounter = 0;
	SavedChunkCount = 0;
	LastSequence = 0;
	VegSaveCounter = 0;
	SavedVegChunkCount = 0;
	WaterSaveCounter = 0;
	SavedWaterChunkCount = 0;
	// LastError intentionally survives Close() so callers can still query it after a failed Open/ResetSlot.
}

bool FExoWorldPersistence::ResetSlot(FString* OutError)
{
	auto Fail = [this, OutError](const FString& Message) -> bool
	{
		LastError = Message;
		if (OutError)
		{
			*OutError = Message;
		}
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *Message);
		return false;
	};

	if (!bOpen || SlotDir.IsEmpty())
	{
		return Fail(TEXT("ResetSlot called while no save slot is open"));
	}

	if (!DeleteSlotContents())
	{
		return Fail(FString::Printf(TEXT("Could not clear save slot directory '%s'"), *SlotDir));
	}

	// StoredSeed / SavedCells / SavedVoxelSizeCm describe the slot configuration and are kept.
	SavedChunkCount = 0;
	SavedVegChunkCount = 0;
	SavedWaterChunkCount = 0;
	LastSequence = 0;
	SaveCounter = 0;
	VegSaveCounter = 0;
	WaterSaveCounter = 0;

	if (!WriteManifest())
	{
		return Fail(FString::Printf(TEXT("Could not rewrite manifest for save slot '%s' after reset"), *SlotName));
	}

	LastError.Reset();
	UE_LOG(LogExoSave, Log, TEXT("Reset save slot '%s' (seed %u kept, all terrain, vegetation and water deltas removed)"), *SlotName, StoredSeed);
	return true;
}

FString FExoWorldPersistence::ChunkFilePath(const FIntVector& Coord) const
{
	return FPaths::Combine(SlotDir, ExoWorldPersistencePrivate::ChunkFileNameFor(Coord));
}

FString FExoWorldPersistence::VegFilePath(const FIntVector& Coord) const
{
	return FPaths::Combine(SlotDir, ExoWorldPersistencePrivate::VegFileNameFor(Coord));
}

FString FExoWorldPersistence::WaterFilePath(const FIntVector& Coord) const
{
	return FPaths::Combine(SlotDir, ExoWorldPersistencePrivate::WaterFileNameFor(Coord));
}

bool FExoWorldPersistence::DeleteSlotContents()
{
	if (SlotDir.IsEmpty())
	{
		return false;
	}

	IFileManager& FileManager = IFileManager::Get();
	if (FileManager.DirectoryExists(*SlotDir))
	{
		if (!FileManager.DeleteDirectory(*SlotDir, /*RequireExists*/ false, /*Tree*/ true))
		{
			UE_LOG(LogExoSave, Warning, TEXT("Could not delete save slot directory '%s'"), *SlotDir);
		}
	}

	if (!FileManager.MakeDirectory(*SlotDir, true) && !FileManager.DirectoryExists(*SlotDir))
	{
		return false;
	}
	return FileManager.DirectoryExists(*SlotDir);
}

bool FExoWorldPersistence::AtomicWriteFile(const FString& FinalPath, const TArray<uint8>& Bytes)
{
	const FString TempPath = FinalPath + ExoWorldPersistencePrivate::ManifestTempSuffix;
	IFileManager& FileManager = IFileManager::Get();

	if (!FFileHelper::SaveArrayToFile(Bytes, *TempPath))
	{
		FileManager.Delete(*TempPath, false, true, true);
		return false;
	}

	if (!FileManager.Move(*FinalPath, *TempPath, /*Replace*/ true, /*EvenIfReadOnly*/ true))
	{
		FileManager.Delete(*TempPath, false, true, true);
		return false;
	}
	return true;
}

bool FExoWorldPersistence::WriteManifest()
{
	using namespace ExoWorldPersistencePrivate;

	if (SlotDir.IsEmpty())
	{
		return false;
	}

	TArray<uint8> Bytes;
	Bytes.Reserve(ManifestBytesV5);

	FMemoryWriter Writer(Bytes);
	uint32 OutMagic = Magic;
	uint32 OutVersion = CurrentVersion;
	uint32 OutSeed = StoredSeed;
	int32 OutCells = SavedCells;
	float OutVoxelSize = SavedVoxelSizeCm;
	int32 OutChunkCount = SavedChunkCount;
	uint32 OutLastSequence = LastSequence;
	int64 OutTimestamp = FDateTime::UtcNow().ToUnixTimestamp();
	int32 OutVegChunkCount = SavedVegChunkCount;
	int32 OutWaterChunkCount = SavedWaterChunkCount;
	Writer << OutMagic << OutVersion << OutSeed << OutCells << OutVoxelSize << OutChunkCount << OutLastSequence << OutTimestamp << OutVegChunkCount << OutWaterChunkCount;

	check(Bytes.Num() == ManifestBytesV5);

	const FString ManifestPath = ManifestPathFor(SlotDir);
	if (!AtomicWriteFile(ManifestPath, Bytes))
	{
		UE_LOG(LogExoSave, Error, TEXT("Failed to write world manifest '%s'"), *ManifestPath);
		return false;
	}

	// The manifest on disk is now CurrentVersion, even if this write was a migration from an older one.
	StoredVersion = CurrentVersion;
	return true;
}

bool FExoWorldPersistence::ReadManifest(uint32& OutSeed, int32& OutCells, float& OutVoxelSize, FString* OutError)
{
	using namespace ExoWorldPersistencePrivate;

	auto Fail = [this, OutError](const FString& Message) -> bool
	{
		LastError = Message;
		if (OutError)
		{
			*OutError = Message;
		}
		return false;
	};

	if (SlotDir.IsEmpty())
	{
		return Fail(TEXT("no save slot directory"));
	}

	const FString ManifestPath = ManifestPathFor(SlotDir);
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *ManifestPath))
	{
		return Fail(TEXT("could not read world.exom"));
	}

	if (Bytes.Num() < ManifestBytesV1)
	{
		return Fail(FString::Printf(TEXT("manifest too small (%d bytes)"), Bytes.Num()));
	}
	if (Bytes.Num() > MaxManifestBytes)
	{
		return Fail(FString::Printf(TEXT("manifest too large (%d bytes, limit %d)"), Bytes.Num(), MaxManifestBytes));
	}

	FMemoryReader Reader(Bytes);
	uint32 DiskMagic = 0;
	uint32 DiskVersion = 0;
	uint32 DiskSeed = 0;
	int32 DiskCells = 0;
	float DiskVoxelSize = 0.0f;
	int32 DiskChunkCount = 0;
	Reader << DiskMagic << DiskVersion << DiskSeed << DiskCells << DiskVoxelSize << DiskChunkCount;
	if (Reader.IsError())
	{
		return Fail(TEXT("truncated manifest header"));
	}

	if (DiskMagic != Magic)
	{
		return Fail(FString::Printf(TEXT("bad manifest magic 0x%08X (expected 0x%08X \"EXOW\")"), DiskMagic, Magic));
	}
	if (DiskVersion < MinSupportedVersion || DiskVersion > CurrentVersion)
	{
		return Fail(FString::Printf(TEXT("unsupported save version %u (supported %u..%u)"), DiskVersion, MinSupportedVersion, CurrentVersion));
	}

	uint32 DiskLastSequence = 0;
	int64 DiskTimestamp = 0;
	int32 DiskVegChunkCount = 0;
	int32 DiskWaterChunkCount = 0;
	if (DiskVersion >= 2u)
	{
		Reader << DiskLastSequence;
	}
	if (DiskVersion >= 3u)
	{
		Reader << DiskTimestamp;
	}
	if (DiskVersion >= 4u)
	{
		Reader << DiskVegChunkCount;
	}
	if (DiskVersion >= 5u)
	{
		Reader << DiskWaterChunkCount;
	}
	if (Reader.IsError())
	{
		return Fail(FString::Printf(TEXT("truncated manifest body for version %u"), DiskVersion));
	}

	const int32 ExpectedBytes = ManifestBytesForVersion(DiskVersion);
	if (Bytes.Num() != ExpectedBytes)
	{
		return Fail(FString::Printf(TEXT("manifest size mismatch: %d bytes for version %u, expected %d"), Bytes.Num(), DiskVersion, ExpectedBytes));
	}

	if (!IsValidChunkCells(DiskCells))
	{
		return Fail(FString::Printf(TEXT("manifest has invalid ChunkCells=%d"), DiskCells));
	}
	if (!IsValidVoxelSize(DiskVoxelSize))
	{
		return Fail(FString::Printf(TEXT("manifest has invalid VoxelSizeCm=%.3f"), DiskVoxelSize));
	}
	if (DiskChunkCount < 0 || DiskChunkCount > MaxOpsPerChunk)
	{
		return Fail(FString::Printf(TEXT("manifest has invalid SavedChunkCount=%d"), DiskChunkCount));
	}
	if (DiskVegChunkCount < 0 || DiskVegChunkCount > MaxVegEventsPerChunk)
	{
		return Fail(FString::Printf(TEXT("manifest has invalid SavedVegChunkCount=%d"), DiskVegChunkCount));
	}
	if (DiskWaterChunkCount < 0 || DiskWaterChunkCount > MaxWaterRecordsPerChunk)
	{
		return Fail(FString::Printf(TEXT("manifest has invalid SavedWaterChunkCount=%d"), DiskWaterChunkCount));
	}

	OutSeed = DiskSeed;
	OutCells = DiskCells;
	OutVoxelSize = DiskVoxelSize;

	StoredSeed = DiskSeed;
	StoredVersion = DiskVersion;
	SavedCells = DiskCells;
	SavedVoxelSizeCm = DiskVoxelSize;
	SavedChunkCount = DiskChunkCount;
	LastSequence = DiskLastSequence;
	SavedVegChunkCount = DiskVegChunkCount; // 0 for manifests older than version 4.
	SavedWaterChunkCount = DiskWaterChunkCount; // 0 for manifests older than version 5.

	// Older versions carry no timestamp; treat the manifest write time as the save time (informational only).
	const FDateTime SaveTime = (DiskVersion >= 3u && DiskTimestamp > 0) ? FDateTime::FromUnixTimestamp(DiskTimestamp) : FDateTime::UtcNow();
	UE_LOG(LogExoSave, Verbose, TEXT("Read manifest '%s' (version %u, seed %u, terrain chunks %d, vegetation chunks %d, water chunks %d, saved %s)"), *ManifestPath, DiskVersion, DiskSeed, DiskChunkCount, DiskVegChunkCount, DiskWaterChunkCount, *SaveTime.ToIso8601());
	return true;
}

bool FExoWorldPersistence::LoadChunkOps(const FIntVector& Coord, TArray<FExoDigOp>& OutOps) const
{
	using namespace ExoWorldPersistencePrivate;

	OutOps.Reset();
	if (!bOpen || SlotDir.IsEmpty())
	{
		return false;
	}

	const FString Path = ChunkFilePath(Coord);
	IFileManager& FileManager = IFileManager::Get();

	const int64 SizeOnDisk = FileManager.FileSize(*Path);
	if (SizeOnDisk < 0)
	{
		return false; // No delta file for this chunk: normal case, not an error.
	}
	if (SizeOnDisk < ChunkHeaderBytes || SizeOnDisk > MaxChunkFileBytes)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Ignoring chunk delta '%s': implausible size %lld bytes"), *Path, SizeOnDisk);
		return false;
	}

	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		return false;
	}

	// Re-validate after reading (another thread may have replaced the file atomically in between).
	const int32 NumBytes = Bytes.Num();
	if (NumBytes < ChunkHeaderBytes || static_cast<int64>(NumBytes) > MaxChunkFileBytes)
	{
		return false;
	}

	FMemoryReader Reader(Bytes);
	uint32 DiskMagic = 0;
	uint32 DiskVersion = 0;
	int32 X = 0;
	int32 Y = 0;
	int32 Z = 0;
	int32 OpCount = 0;
	Reader << DiskMagic << DiskVersion << X << Y << Z << OpCount;
	if (Reader.IsError())
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': truncated header"), *Path);
		return false;
	}
	if (DiskMagic != ChunkFileMagic)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': bad magic 0x%08X"), *Path, DiskMagic);
		return false;
	}
	if (DiskVersion < MinSupportedVersion || DiskVersion > ChunkFileVersion)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Chunk delta '%s': unsupported version %u (supported %u..%u)"), *Path, DiskVersion, MinSupportedVersion, ChunkFileVersion);
		return false;
	}
	if (X != Coord.X || Y != Coord.Y || Z != Coord.Z)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': header coord (%d,%d,%d) does not match (%d,%d,%d)"), *Path, X, Y, Z, Coord.X, Coord.Y, Coord.Z);
		return false;
	}
	if (OpCount < 0 || OpCount > MaxOpsPerChunk)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': invalid op count %d"), *Path, OpCount);
		return false;
	}

	const int32 OpBytes = ChunkOpBytesForVersion(DiskVersion);
	const int64 ExpectedBytes = static_cast<int64>(ChunkHeaderBytes) + static_cast<int64>(OpCount) * static_cast<int64>(OpBytes);
	if (static_cast<int64>(NumBytes) != ExpectedBytes)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': %d bytes, expected %lld for %d op(s) at version %u"), *Path, NumBytes, ExpectedBytes, OpCount, DiskVersion);
		return false;
	}

	TArray<FExoDigOp> Loaded;
	Loaded.Reserve(OpCount);
	for (int32 OpIndex = 0; OpIndex < OpCount; ++OpIndex)
	{
		float CenterX = 0.0f, CenterY = 0.0f, CenterZ = 0.0f;
		float AxisX = 0.0f, AxisY = 0.0f, AxisZ = 0.0f;
		float RadiusCm = 0.0f;
		float LengthCm = 0.0f;
		uint8 Profile = 0;
		uint8 OpSeed = 0;
		uint8 CollapseByte = 0;
		uint32 Sequence = 0;

		Reader << CenterX << CenterY << CenterZ << AxisX << AxisY << AxisZ << RadiusCm << LengthCm << Profile << OpSeed;
		if (DiskVersion >= 2u)
		{
			Reader << CollapseByte;
		}
		if (DiskVersion >= 3u)
		{
			Reader << Sequence;
		}
		if (Reader.IsError())
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': truncated op %d of %d"), *Path, OpIndex, OpCount);
			return false;
		}

		if (!AreOpValuesValid(CenterX, CenterY, CenterZ, AxisX, AxisY, AxisZ, RadiusCm, LengthCm))
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt chunk delta '%s': op %d has non-finite or out-of-range values"), *Path, OpIndex);
			return false;
		}

		FExoDigOp Op;
		Op.Center = FVector_NetQuantize(CenterX, CenterY, CenterZ);
		Op.Axis = FVector_NetQuantizeNormal(AxisX, AxisY, AxisZ);
		Op.RadiusCm = RadiusCm;
		Op.LengthCm = LengthCm;
		Op.Profile = Profile;
		Op.Seed = OpSeed;
		Op.bCollapse = (CollapseByte != 0);
		Op.Sequence = Sequence;
		Loaded.Add(Op);
	}

	OutOps = MoveTemp(Loaded);
	return true;
}

bool FExoWorldPersistence::SaveChunkOps(const FIntVector& Coord, const TArray<FExoDigOp>& Ops)
{
	using namespace ExoWorldPersistencePrivate;

	if (!bOpen || SlotDir.IsEmpty())
	{
		LastError = TEXT("SaveChunkOps called while no save slot is open");
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	if (Ops.Num() == 0)
	{
		// Clearing a chunk's deltas: delete the file if present. Nothing to do counts as success.
		if (DeleteChunkOps(Coord))
		{
			return true;
		}
		return !IFileManager::Get().FileExists(*ChunkFilePath(Coord));
	}

	if (Ops.Num() > MaxOpsPerChunk)
	{
		LastError = FString::Printf(TEXT("Chunk (%d,%d,%d) has %d ops, exceeding the limit of %d"), Coord.X, Coord.Y, Coord.Z, Ops.Num(), MaxOpsPerChunk);
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	// Validate before writing anything so a bad op can never produce a file that fails to load.
	uint32 MaxSequence = 0;
	for (int32 OpIndex = 0; OpIndex < Ops.Num(); ++OpIndex)
	{
		const FExoDigOp& Op = Ops[OpIndex];
		if (!IsOpValidForDisk(Op))
		{
			LastError = FString::Printf(TEXT("Refusing to save chunk (%d,%d,%d): op %d has non-finite or out-of-range values"), Coord.X, Coord.Y, Coord.Z, OpIndex);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
		MaxSequence = FMath::Max(MaxSequence, Op.Sequence);
	}

	TArray<uint8> Bytes;
	Bytes.Reserve(ChunkHeaderBytes + Ops.Num() * ChunkOpBytesV3);

	FMemoryWriter Writer(Bytes);
	uint32 FileMagic = ChunkFileMagic;
	uint32 Version = ChunkFileVersion; // Terrain chunk layout is unchanged by save format 4.
	int32 X = Coord.X;
	int32 Y = Coord.Y;
	int32 Z = Coord.Z;
	int32 OpCount = Ops.Num();
	Writer << FileMagic << Version << X << Y << Z << OpCount;

	for (const FExoDigOp& Op : Ops)
	{
		float CenterX = static_cast<float>(Op.Center.X);
		float CenterY = static_cast<float>(Op.Center.Y);
		float CenterZ = static_cast<float>(Op.Center.Z);
		float AxisX = static_cast<float>(Op.Axis.X);
		float AxisY = static_cast<float>(Op.Axis.Y);
		float AxisZ = static_cast<float>(Op.Axis.Z);
		float RadiusCm = Op.RadiusCm;
		float LengthCm = Op.LengthCm;
		uint8 Profile = Op.Profile;
		uint8 OpSeed = Op.Seed;
		uint8 CollapseByte = Op.bCollapse ? 1 : 0;
		uint32 Sequence = Op.Sequence;

		Writer << CenterX << CenterY << CenterZ << AxisX << AxisY << AxisZ << RadiusCm << LengthCm << Profile << OpSeed << CollapseByte << Sequence;
	}

	check(Bytes.Num() == ChunkHeaderBytes + Ops.Num() * ChunkOpBytesV3);

	const FString Path = ChunkFilePath(Coord);
	const bool bExisted = IFileManager::Get().FileExists(*Path);
	if (!AtomicWriteFile(Path, Bytes))
	{
		LastError = FString::Printf(TEXT("Failed to write chunk delta file '%s'"), *Path);
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	++SaveCounter;
	LastSequence = FMath::Max(LastSequence, MaxSequence);
	if (!bExisted)
	{
		++SavedChunkCount;
		// Refresh the manifest count (and LastSequence) only when the chunk count changes to limit IO.
		if (!WriteManifest())
		{
			UE_LOG(LogExoSave, Warning, TEXT("Chunk delta '%s' was saved but the manifest chunk count could not be refreshed"), *Path);
		}
	}

	LastError.Reset();
	return true;
}

bool FExoWorldPersistence::DeleteChunkOps(const FIntVector& Coord)
{
	if (!bOpen || SlotDir.IsEmpty())
	{
		return false;
	}

	const FString Path = ChunkFilePath(Coord);
	IFileManager& FileManager = IFileManager::Get();
	if (!FileManager.FileExists(*Path))
	{
		return false;
	}

	if (!FileManager.Delete(*Path, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true))
	{
		LastError = FString::Printf(TEXT("Failed to delete chunk delta file '%s'"), *Path);
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	SavedChunkCount = FMath::Max(0, SavedChunkCount - 1);
	if (!WriteManifest())
	{
		UE_LOG(LogExoSave, Warning, TEXT("Chunk delta '%s' was deleted but the manifest chunk count could not be refreshed"), *Path);
	}
	return true;
}

void FExoWorldPersistence::ListSavedChunks(TArray<FIntVector>& OutCoords) const
{
	using namespace ExoWorldPersistencePrivate;

	OutCoords.Reset();
	if (!bOpen || SlotDir.IsEmpty())
	{
		return;
	}

	TArray<FString> FileNames;
	IFileManager::Get().FindFiles(FileNames, *FPaths::Combine(SlotDir, ChunkFilePattern), /*Files*/ true, /*Directories*/ false);

	for (const FString& FileName : FileNames)
	{
		FIntVector Coord(0, 0, 0);
		if (ParseChunkFileName(FileName, Coord))
		{
			OutCoords.Add(Coord);
		}
	}

	// Deterministic order (X, then Y, then Z) so callers get stable results across platforms.
	SortCoords(OutCoords);
}

bool FExoWorldPersistence::LoadChunkVegEvents(const FIntVector& Coord, TArray<FExoVegEvent>& OutEvents) const
{
	using namespace ExoWorldPersistencePrivate;

	OutEvents.Reset();
	if (!bOpen || SlotDir.IsEmpty())
	{
		return false;
	}

	const FString Path = VegFilePath(Coord);
	IFileManager& FileManager = IFileManager::Get();

	const int64 SizeOnDisk = FileManager.FileSize(*Path);
	if (SizeOnDisk < 0)
	{
		return false; // No vegetation delta for this chunk: normal case, not an error.
	}
	if (SizeOnDisk < VegHeaderBytes || SizeOnDisk > MaxVegFileBytes)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Ignoring vegetation delta '%s': implausible size %lld bytes"), *Path, SizeOnDisk);
		return false;
	}

	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		return false;
	}

	// Re-validate after reading (another thread may have replaced the file atomically in between).
	const int32 NumBytes = Bytes.Num();
	if (NumBytes < VegHeaderBytes || static_cast<int64>(NumBytes) > MaxVegFileBytes)
	{
		return false;
	}

	FMemoryReader Reader(Bytes);
	uint32 DiskMagic = 0;
	uint32 DiskVersion = 0;
	int32 X = 0;
	int32 Y = 0;
	int32 Z = 0;
	int32 EventCount = 0;
	Reader << DiskMagic << DiskVersion << X << Y << Z << EventCount;
	if (Reader.IsError())
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': truncated header"), *Path);
		return false;
	}
	if (DiskMagic != VegFileMagic)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': bad magic 0x%08X"), *Path, DiskMagic);
		return false;
	}
	if (DiskVersion < 1u || DiskVersion > VegFileVersion)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Vegetation delta '%s': unsupported version %u (supported 1..%u)"), *Path, DiskVersion, VegFileVersion);
		return false;
	}
	if (X != Coord.X || Y != Coord.Y || Z != Coord.Z)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': header coord (%d,%d,%d) does not match (%d,%d,%d)"), *Path, X, Y, Z, Coord.X, Coord.Y, Coord.Z);
		return false;
	}
	if (EventCount < 0 || EventCount > MaxVegEventsPerChunk)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': invalid event count %d"), *Path, EventCount);
		return false;
	}

	const int64 ExpectedBytes = static_cast<int64>(VegHeaderBytes) + static_cast<int64>(EventCount) * static_cast<int64>(VegEventBytesV1);
	if (static_cast<int64>(NumBytes) != ExpectedBytes)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': %d bytes, expected %lld for %d event(s)"), *Path, NumBytes, ExpectedBytes, EventCount);
		return false;
	}

	TArray<FExoVegEvent> Loaded;
	Loaded.Reserve(EventCount);
	for (int32 EventIndex = 0; EventIndex < EventCount; ++EventIndex)
	{
		uint64 Id = 0;
		int32 ChunkX = 0;
		int32 ChunkY = 0;
		int32 ChunkZ = 0;
		uint32 Sequence = 0;
		uint8 Type = 0;
		uint8 TargetKind = 0;
		uint8 Species = 0;
		uint8 Cause = 0;
		uint8 Stage = 0;
		uint8 Flags = 0;
		float Health = 0.0f;
		float HitHeightCm = 0.0f;
		float HitYawDegrees = 0.0f;
		float FallYawDegrees = 0.0f;
		float FinalX = 0.0f;
		float FinalY = 0.0f;
		float FinalZ = 0.0f;
		float FinalYawDegrees = 0.0f;
		float FinalPitchDegrees = 0.0f;
		float FinalRollDegrees = 0.0f;

		// Field order is part of the on-disk contract (see ExoWorldPersistence.h, veg file format v1).
		Reader << Id << ChunkX << ChunkY << ChunkZ << Sequence
			<< Type << TargetKind << Species << Cause << Stage << Flags
			<< Health << HitHeightCm << HitYawDegrees << FallYawDegrees
			<< FinalX << FinalY << FinalZ << FinalYawDegrees << FinalPitchDegrees << FinalRollDegrees;
		if (Reader.IsError())
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': truncated event %d of %d"), *Path, EventIndex, EventCount);
			return false;
		}

		if (ChunkX != Coord.X || ChunkY != Coord.Y || ChunkZ != Coord.Z)
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': event %d chunk coord (%d,%d,%d) does not match (%d,%d,%d)"), *Path, EventIndex, ChunkX, ChunkY, ChunkZ, Coord.X, Coord.Y, Coord.Z);
			return false;
		}

		FExoVegEvent Event;
		Event.Id = Id;
		Event.ChunkCoord = FIntVector(ChunkX, ChunkY, ChunkZ);
		Event.Sequence = Sequence;
		Event.Type = Type;
		Event.TargetKind = TargetKind;
		Event.Species = Species;
		Event.Cause = Cause;
		Event.Stage = Stage;
		Event.Health = Health;
		Event.HitHeightCm = HitHeightCm;
		Event.HitYawDegrees = HitYawDegrees;
		Event.FallYawDegrees = FallYawDegrees;
		Event.FinalLocation = FVector(FinalX, FinalY, FinalZ);
		Event.FinalYawDegrees = FinalYawDegrees;
		Event.FinalPitchDegrees = FinalPitchDegrees;
		Event.FinalRollDegrees = FinalRollDegrees;
		Event.Flags = Flags;

		if (!AreVegEventValuesFinite(Event))
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt vegetation delta '%s': event %d has non-finite values"), *Path, EventIndex);
			return false;
		}

		Loaded.Add(Event);
	}

	OutEvents = MoveTemp(Loaded);
	return true;
}

bool FExoWorldPersistence::SaveChunkVegEvents(const FIntVector& Coord, const TArray<FExoVegEvent>& Events)
{
	using namespace ExoWorldPersistencePrivate;

	if (!bOpen || SlotDir.IsEmpty())
	{
		LastError = TEXT("SaveChunkVegEvents called while no save slot is open");
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	if (Events.Num() == 0)
	{
		// Clearing a chunk's vegetation deltas: delete the file if present. Nothing to do counts as success.
		if (DeleteChunkVegEvents(Coord))
		{
			return true;
		}
		return !IFileManager::Get().FileExists(*VegFilePath(Coord));
	}

	if (Events.Num() > MaxVegEventsPerChunk)
	{
		LastError = FString::Printf(TEXT("Vegetation chunk (%d,%d,%d) has %d events, exceeding the limit of %d"), Coord.X, Coord.Y, Coord.Z, Events.Num(), MaxVegEventsPerChunk);
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	// Validate before writing anything so a bad event can never produce a file that fails to load.
	for (int32 EventIndex = 0; EventIndex < Events.Num(); ++EventIndex)
	{
		const FExoVegEvent& Event = Events[EventIndex];
		if (Event.ChunkCoord != Coord)
		{
			LastError = FString::Printf(TEXT("Refusing to save vegetation chunk (%d,%d,%d): event %d belongs to chunk (%d,%d,%d)"),
				Coord.X, Coord.Y, Coord.Z, EventIndex, Event.ChunkCoord.X, Event.ChunkCoord.Y, Event.ChunkCoord.Z);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
		if (!AreVegEventValuesFinite(Event))
		{
			LastError = FString::Printf(TEXT("Refusing to save vegetation chunk (%d,%d,%d): event %d has non-finite values"), Coord.X, Coord.Y, Coord.Z, EventIndex);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
	}

	TArray<uint8> Bytes;
	Bytes.Reserve(VegHeaderBytes + Events.Num() * VegEventBytesV1);

	FMemoryWriter Writer(Bytes);
	uint32 FileMagic = VegFileMagic;
	uint32 Version = VegFileVersion;
	int32 X = Coord.X;
	int32 Y = Coord.Y;
	int32 Z = Coord.Z;
	int32 EventCount = Events.Num();
	Writer << FileMagic << Version << X << Y << Z << EventCount;

	for (const FExoVegEvent& Event : Events)
	{
		uint64 Id = Event.Id;
		int32 ChunkX = Event.ChunkCoord.X;
		int32 ChunkY = Event.ChunkCoord.Y;
		int32 ChunkZ = Event.ChunkCoord.Z;
		uint32 Sequence = Event.Sequence;
		uint8 Type = Event.Type;
		uint8 TargetKind = Event.TargetKind;
		uint8 Species = Event.Species;
		uint8 Cause = Event.Cause;
		uint8 Stage = Event.Stage;
		uint8 Flags = Event.Flags;
		float Health = Event.Health;
		float HitHeightCm = Event.HitHeightCm;
		float HitYawDegrees = Event.HitYawDegrees;
		float FallYawDegrees = Event.FallYawDegrees;
		float FinalX = static_cast<float>(Event.FinalLocation.X);
		float FinalY = static_cast<float>(Event.FinalLocation.Y);
		float FinalZ = static_cast<float>(Event.FinalLocation.Z);
		float FinalYawDegrees = Event.FinalYawDegrees;
		float FinalPitchDegrees = Event.FinalPitchDegrees;
		float FinalRollDegrees = Event.FinalRollDegrees;

		Writer << Id << ChunkX << ChunkY << ChunkZ << Sequence
			<< Type << TargetKind << Species << Cause << Stage << Flags
			<< Health << HitHeightCm << HitYawDegrees << FallYawDegrees
			<< FinalX << FinalY << FinalZ << FinalYawDegrees << FinalPitchDegrees << FinalRollDegrees;
	}

	check(Bytes.Num() == VegHeaderBytes + Events.Num() * VegEventBytesV1);

	const FString Path = VegFilePath(Coord);
	const bool bExisted = IFileManager::Get().FileExists(*Path);
	if (!AtomicWriteFile(Path, Bytes))
	{
		LastError = FString::Printf(TEXT("Failed to write vegetation delta file '%s'"), *Path);
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	++VegSaveCounter;
	if (!bExisted)
	{
		++SavedVegChunkCount;
		// Refresh the manifest count only when the file count changes to limit IO.
		if (!WriteManifest())
		{
			UE_LOG(LogExoSave, Warning, TEXT("Vegetation delta '%s' was saved but the manifest vegetation chunk count could not be refreshed"), *Path);
		}
	}

	LastError.Reset();
	return true;
}

bool FExoWorldPersistence::DeleteChunkVegEvents(const FIntVector& Coord)
{
	if (!bOpen || SlotDir.IsEmpty())
	{
		return false;
	}

	const FString Path = VegFilePath(Coord);
	IFileManager& FileManager = IFileManager::Get();
	if (!FileManager.FileExists(*Path))
	{
		return false;
	}

	if (!FileManager.Delete(*Path, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true))
	{
		LastError = FString::Printf(TEXT("Failed to delete vegetation delta file '%s'"), *Path);
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	SavedVegChunkCount = FMath::Max(0, SavedVegChunkCount - 1);
	if (!WriteManifest())
	{
		UE_LOG(LogExoSave, Warning, TEXT("Vegetation delta '%s' was deleted but the manifest vegetation chunk count could not be refreshed"), *Path);
	}
	return true;
}

void FExoWorldPersistence::ListSavedVegChunks(TArray<FIntVector>& OutCoords) const
{
	using namespace ExoWorldPersistencePrivate;

	OutCoords.Reset();
	if (!bOpen || SlotDir.IsEmpty())
	{
		return;
	}

	TArray<FString> FileNames;
	IFileManager::Get().FindFiles(FileNames, *FPaths::Combine(SlotDir, VegFilePattern), /*Files*/ true, /*Directories*/ false);

	for (const FString& FileName : FileNames)
	{
		FIntVector Coord(0, 0, 0);
		if (ParseVegFileName(FileName, Coord))
		{
			OutCoords.Add(Coord);
		}
	}

	SortCoords(OutCoords);
}

// ============================================================================
// Stage 3 — water deltas (w_<x>_<y>_<z>.exow, format version 1)
// ============================================================================

bool FExoWorldPersistence::LoadChunkWaterDelta(const FIntVector& Coord, FExoWaterChunkDelta& OutDelta) const
{
	using namespace ExoWorldPersistencePrivate;

	OutDelta = FExoWaterChunkDelta();
	OutDelta.ChunkCoord = Coord;
	if (!bOpen || SlotDir.IsEmpty())
	{
		return false;
	}

	const FString Path = WaterFilePath(Coord);
	IFileManager& FileManager = IFileManager::Get();

	const int64 SizeOnDisk = FileManager.FileSize(*Path);
	if (SizeOnDisk < 0)
	{
		return false; // No water delta for this chunk: normal case, not an error.
	}
	if (SizeOnDisk < WaterHeaderBytes || SizeOnDisk > MaxWaterFileBytes)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Ignoring water delta '%s': implausible size %lld bytes"), *Path, SizeOnDisk);
		return false;
	}

	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		return false;
	}

	// Re-validate after reading (another thread may have replaced the file atomically in between).
	const int32 NumBytes = Bytes.Num();
	if (NumBytes < WaterHeaderBytes || static_cast<int64>(NumBytes) > MaxWaterFileBytes)
	{
		return false;
	}

	FMemoryReader Reader(Bytes);
	uint32 DiskMagic = 0;
	uint32 DiskVersion = 0;
	int32 X = 0;
	int32 Y = 0;
	int32 Z = 0;
	int32 RecordCount = 0;
	Reader << DiskMagic << DiskVersion << X << Y << Z << RecordCount;
	if (Reader.IsError())
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': truncated header"), *Path);
		return false;
	}
	if (DiskMagic != WaterFileMagic)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': bad magic 0x%08X"), *Path, DiskMagic);
		return false;
	}
	if (DiskVersion < 1u || DiskVersion > WaterFileVersion)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Water delta '%s': unsupported version %u (supported 1..%u)"), *Path, DiskVersion, WaterFileVersion);
		return false;
	}
	if (X != Coord.X || Y != Coord.Y || Z != Coord.Z)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': header coord (%d,%d,%d) does not match (%d,%d,%d)"), *Path, X, Y, Z, Coord.X, Coord.Y, Coord.Z);
		return false;
	}
	if (RecordCount < 0 || RecordCount > MaxWaterRecordsPerChunk)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': invalid record count %d"), *Path, RecordCount);
		return false;
	}

	const int64 ExpectedBytes = static_cast<int64>(WaterHeaderBytes) + static_cast<int64>(RecordCount) * static_cast<int64>(WaterRecordBytesV1);
	if (static_cast<int64>(NumBytes) != ExpectedBytes)
	{
		UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': %d bytes, expected %lld for %d record(s)"), *Path, NumBytes, ExpectedBytes, RecordCount);
		return false;
	}

	FExoWaterChunkDelta Loaded;
	Loaded.ChunkCoord = Coord;
	TSet<FIntVector> SeenCells;
	TSet<FIntVector> SeenBarriers;
	for (int32 RecordIndex = 0; RecordIndex < RecordCount; ++RecordIndex)
	{
		uint8 RecordType = 0;
		uint8 Kind = 0;
		uint16 Reserved = 0;
		int32 CellX = 0;
		int32 CellY = 0;
		int32 CellZ = 0;
		float Value = 0.0f;

		// Field order is part of the on-disk contract (see ExoWorldPersistence.h, water file format v1).
		Reader << RecordType << Kind << Reserved << CellX << CellY << CellZ << Value;
		if (Reader.IsError())
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': truncated record %d of %d"), *Path, RecordIndex, RecordCount);
			return false;
		}

		if (Reserved != 0)
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': record %d has non-zero reserved field"), *Path, RecordIndex);
			return false;
		}

		const FIntVector Cell(CellX, CellY, CellZ);
		if (RecordType == WaterRecordTypeCell)
		{
			if (Kind != 0)
			{
				UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': cell record %d has non-zero kind"), *Path, RecordIndex);
				return false;
			}
			if (!IsWaterCellRecordValid(Coord, Cell, Value))
			{
				UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': cell record %d has invalid volume or belongs to another chunk"), *Path, RecordIndex);
				return false;
			}
			bool bAlreadyInSet = false;
			SeenCells.Add(Cell, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': duplicate cell record %d"), *Path, RecordIndex);
				return false;
			}
			FExoWaterCellRecord Record;
			Record.Cell = Cell;
			Record.VolumeCm3 = Value;
			Loaded.Cells.Add(Record);
		}
		else if (RecordType == WaterRecordTypeBarrier)
		{
			if (!IsWaterBarrierRecordValid(Coord, Cell) || Value != 0.0f)
			{
				UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': barrier record %d is invalid or belongs to another chunk"), *Path, RecordIndex);
				return false;
			}
			bool bAlreadyInSet = false;
			SeenBarriers.Add(Cell, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': duplicate barrier record %d"), *Path, RecordIndex);
				return false;
			}
			FExoWaterBarrierRecord Record;
			Record.Cell = Cell;
			Record.Kind = Kind;
			Loaded.Barriers.Add(Record);
		}
		else
		{
			UE_LOG(LogExoSave, Verbose, TEXT("Corrupt water delta '%s': record %d has unknown type %u"), *Path, RecordIndex, static_cast<uint32>(RecordType));
			return false;
		}
	}

	OutDelta = MoveTemp(Loaded);
	return true;
}

bool FExoWorldPersistence::SaveChunkWaterDelta(const FIntVector& Coord, const FExoWaterChunkDelta& Delta)
{
	using namespace ExoWorldPersistencePrivate;

	if (!bOpen || SlotDir.IsEmpty())
	{
		LastError = TEXT("SaveChunkWaterDelta called while no save slot is open");
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	const int32 CellCount = Delta.Cells.Num();
	const int32 BarrierCount = Delta.Barriers.Num();
	const int32 RecordCount = CellCount + BarrierCount;

	if (RecordCount == 0)
	{
		// Clearing a chunk's water deltas: delete the file if present. Nothing to do counts as success.
		if (DeleteChunkWaterDelta(Coord))
		{
			return true;
		}
		return !IFileManager::Get().FileExists(*WaterFilePath(Coord));
	}

	if (RecordCount > MaxWaterRecordsPerChunk)
	{
		LastError = FString::Printf(TEXT("Water chunk (%d,%d,%d) has %d records, exceeding the limit of %d"), Coord.X, Coord.Y, Coord.Z, RecordCount, MaxWaterRecordsPerChunk);
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	// Validate before writing anything so a bad delta can never produce a file that fails to load.
	TSet<FIntVector> SeenCells;
	SeenCells.Reserve(CellCount);
	for (int32 CellIndex = 0; CellIndex < CellCount; ++CellIndex)
	{
		const FExoWaterCellRecord& Record = Delta.Cells[CellIndex];
		if (!IsWaterCellRecordValid(Coord, Record.Cell, Record.VolumeCm3))
		{
			LastError = FString::Printf(TEXT("Refusing to save water chunk (%d,%d,%d): cell %d at (%d,%d,%d) has an invalid volume or belongs to another chunk"),
				Coord.X, Coord.Y, Coord.Z, CellIndex, Record.Cell.X, Record.Cell.Y, Record.Cell.Z);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
		bool bAlreadyInSet = false;
		SeenCells.Add(Record.Cell, &bAlreadyInSet);
		if (bAlreadyInSet)
		{
			LastError = FString::Printf(TEXT("Refusing to save water chunk (%d,%d,%d): duplicate cell record %d at (%d,%d,%d)"),
				Coord.X, Coord.Y, Coord.Z, CellIndex, Record.Cell.X, Record.Cell.Y, Record.Cell.Z);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
	}
	TSet<FIntVector> SeenBarriers;
	SeenBarriers.Reserve(BarrierCount);
	for (int32 BarrierIndex = 0; BarrierIndex < BarrierCount; ++BarrierIndex)
	{
		const FExoWaterBarrierRecord& Record = Delta.Barriers[BarrierIndex];
		if (!IsWaterBarrierRecordValid(Coord, Record.Cell))
		{
			LastError = FString::Printf(TEXT("Refusing to save water chunk (%d,%d,%d): barrier %d at (%d,%d,%d) belongs to another chunk"),
				Coord.X, Coord.Y, Coord.Z, BarrierIndex, Record.Cell.X, Record.Cell.Y, Record.Cell.Z);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
		bool bAlreadyInSet = false;
		SeenBarriers.Add(Record.Cell, &bAlreadyInSet);
		if (bAlreadyInSet)
		{
			LastError = FString::Printf(TEXT("Refusing to save water chunk (%d,%d,%d): duplicate barrier record %d at (%d,%d,%d)"),
				Coord.X, Coord.Y, Coord.Z, BarrierIndex, Record.Cell.X, Record.Cell.Y, Record.Cell.Z);
			UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
			return false;
		}
	}

	TArray<uint8> Bytes;
	Bytes.Reserve(WaterHeaderBytes + RecordCount * WaterRecordBytesV1);

	FMemoryWriter Writer(Bytes);
	uint32 FileMagic = WaterFileMagic;
	uint32 Version = WaterFileVersion;
	int32 X = Coord.X;
	int32 Y = Coord.Y;
	int32 Z = Coord.Z;
	int32 OutRecordCount = RecordCount;
	Writer << FileMagic << Version << X << Y << Z << OutRecordCount;

	for (const FExoWaterCellRecord& Record : Delta.Cells)
	{
		uint8 RecordType = WaterRecordTypeCell;
		uint8 Kind = 0;
		uint16 Reserved = 0;
		int32 CellX = Record.Cell.X;
		int32 CellY = Record.Cell.Y;
		int32 CellZ = Record.Cell.Z;
		float Value = Record.VolumeCm3;
		Writer << RecordType << Kind << Reserved << CellX << CellY << CellZ << Value;
	}
	for (const FExoWaterBarrierRecord& Record : Delta.Barriers)
	{
		uint8 RecordType = WaterRecordTypeBarrier;
		uint8 Kind = Record.Kind;
		uint16 Reserved = 0;
		int32 CellX = Record.Cell.X;
		int32 CellY = Record.Cell.Y;
		int32 CellZ = Record.Cell.Z;
		float Value = 0.0f;
		Writer << RecordType << Kind << Reserved << CellX << CellY << CellZ << Value;
	}

	check(Bytes.Num() == WaterHeaderBytes + RecordCount * WaterRecordBytesV1);

	const FString Path = WaterFilePath(Coord);
	const bool bExisted = IFileManager::Get().FileExists(*Path);
	if (!AtomicWriteFile(Path, Bytes))
	{
		LastError = FString::Printf(TEXT("Failed to write water delta file '%s'"), *Path);
		UE_LOG(LogExoSave, Error, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	++WaterSaveCounter;
	if (!bExisted)
	{
		++SavedWaterChunkCount;
		// Refresh the manifest count only when the file count changes to limit IO.
		if (!WriteManifest())
		{
			UE_LOG(LogExoSave, Warning, TEXT("Water delta '%s' was saved but the manifest water chunk count could not be refreshed"), *Path);
		}
	}

	LastError.Reset();
	return true;
}

bool FExoWorldPersistence::DeleteChunkWaterDelta(const FIntVector& Coord)
{
	if (!bOpen || SlotDir.IsEmpty())
	{
		return false;
	}

	const FString Path = WaterFilePath(Coord);
	IFileManager& FileManager = IFileManager::Get();
	if (!FileManager.FileExists(*Path))
	{
		return false;
	}

	if (!FileManager.Delete(*Path, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true))
	{
		LastError = FString::Printf(TEXT("Failed to delete water delta file '%s'"), *Path);
		UE_LOG(LogExoSave, Warning, TEXT("ExoWorldPersistence: %s"), *LastError);
		return false;
	}

	SavedWaterChunkCount = FMath::Max(0, SavedWaterChunkCount - 1);
	if (!WriteManifest())
	{
		UE_LOG(LogExoSave, Warning, TEXT("Water delta '%s' was deleted but the manifest water chunk count could not be refreshed"), *Path);
	}
	return true;
}

void FExoWorldPersistence::ListSavedWaterChunks(TArray<FIntVector>& OutCoords) const
{
	using namespace ExoWorldPersistencePrivate;

	OutCoords.Reset();
	if (!bOpen || SlotDir.IsEmpty())
	{
		return;
	}

	TArray<FString> FileNames;
	IFileManager::Get().FindFiles(FileNames, *FPaths::Combine(SlotDir, WaterFilePattern), /*Files*/ true, /*Directories*/ false);

	for (const FString& FileName : FileNames)
	{
		FIntVector Coord(0, 0, 0);
		if (ParseWaterFileName(FileName, Coord))
		{
			OutCoords.Add(Coord);
		}
	}

	SortCoords(OutCoords);
}
