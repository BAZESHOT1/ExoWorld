#pragma once

#include "CoreMinimal.h"
#include "Core/ExoTypes.h"
#include "Networking/ExoVegEvents.h"
#include "Water/ExoWaterTypes.h"

/**
 * Persistent world deltas (versioned binary save format, Stage 3: version 5).
 *
 * Layout of <Saved>/WorldSaves/<Slot>/:
 *   world.exom          manifest (magic "EXOW", version, seed, chunk config, counts, timestamp)
 *   c_<x>_<y>_<z>.exod  compact list of FExoDigOp for one chunk (only chunks with terrain edits)
 *   v_<x>_<y>_<z>.exov  compact list of FExoVegEvent for one chunk (only chunks with vegetation edits)
 *   w_<x>_<y>_<z>.exow  compact list of water delta records for one chunk (only chunks with water edits)
 *
 * Loading a chunk = generate base from Seed + replay the chunk's ops and vegetation events + apply
 * the chunk's water delta (changed water cells + barriers). Unmodified chunks have no file. Writes are
 * atomic (temp file + move). The save format version and the per-file format versions are independent:
 * a version 5 slot still stores terrain chunk files in their unchanged format version 3 layout,
 * vegetation chunk files in format version 1 and water chunk files in format version 1.
 *
 * Binary layout (all fields little-endian; FArchive << on integer/float fields, never raw structs):
 *
 *   world.exom (manifest)
 *     uint32 Magic = 0x574F5845 ("EXOW")
 *     uint32 Version (1..CurrentVersion; CurrentVersion == 5)
 *     uint32 WorldSeed
 *     int32  ChunkCells
 *     float  VoxelSizeCm
 *     int32  SavedChunkCount       (terrain c_*.exod files)
 *     uint32 LastSequence          (version >= 2; terrain op sequence hint)
 *     int64  UnixTimestamp         (version >= 3)
 *     int32  SavedVegChunkCount    (version >= 4; vegetation v_*.exov files)
 *     int32  SavedWaterChunkCount  (version >= 5; water w_*.exow files)
 *   Sizes: v1 = 24 bytes, v2 = 28 bytes, v3 = 36 bytes, v4 = 40 bytes, v5 = 44 bytes.
 *
 *   c_<x>_<y>_<z>.exod (terrain chunk delta file, format version 3 - layout unchanged in save v4)
 *     uint32 Magic = 0x44575845 ("EXWD")
 *     uint32 Version (1..ChunkFileVersion; ChunkFileVersion == 3)
 *     int32  X, Y, Z             (chunk coordinates, must match the file name)
 *     int32  OpCount             (0..MaxOpsPerChunk)
 *     OpCount records of:
 *       float CenterX, CenterY, CenterZ
 *       float AxisX, AxisY, AxisZ
 *       float RadiusCm
 *       float LengthCm
 *       uint8 Profile
 *       uint8 Seed
 *       uint8 bCollapse          (version >= 2; 0 or 1)
 *       uint32 Sequence          (version >= 3)
 *   Header = 24 bytes. Op record = 34 bytes (v1), 35 bytes (v2), 39 bytes (v3).
 *
 *   v_<x>_<y>_<z>.exov (vegetation chunk delta file, format version 1)
 *     uint32 Magic = 0x564F5845 ("EXOV")
 *     uint32 Version (1..VegFileVersion; VegFileVersion == 1)
 *     int32  X, Y, Z             (chunk coordinates, must match the file name)
 *     int32  EventCount          (0..MaxVegEventsPerChunk)
 *     EventCount records of (in replay order, ascending Sequence):
 *       uint64 Id
 *       int32  ChunkX, ChunkY, ChunkZ   (must equal the file's chunk coordinates)
 *       uint32 Sequence
 *       uint8  Type, TargetKind, Species, Cause, Stage, Flags
 *       float  Health, HitHeightCm, HitYawDegrees, FallYawDegrees
 *       float  FinalX, FinalY, FinalZ, FinalYawDegrees, FinalPitchDegrees, FinalRollDegrees
 *   Header = 24 bytes. Event record = 70 bytes.
 *
 *   w_<x>_<y>_<z>.exow (water chunk delta file, format version 1)
 *     uint32 Magic = 0x574F5745 ("EWOW" bytes 45 57 4F 57; distinct from EXOW / EXWD / EXOV)
 *     uint32 Version (1..WaterFileVersion; WaterFileVersion == 1)
 *     int32  X, Y, Z             (32 m chunk coordinates, must match the file name)
 *     int32  RecordCount         (0..MaxWaterRecordsPerChunk)
 *     RecordCount fixed-size 20-byte records (cells first, then barriers):
 *       uint8 RecordType         (0 = water cell, 1 = barrier)
 *       uint8 Kind               (cell: 0/reserved; barrier: FExoWaterBarrierRecord::Kind)
 *       uint16 Reserved          (must be 0)
 *       int32 X, Y, Z            (1 m water cell coordinate; ExoWater::CellToChunkCoord == chunk)
 *       float Value              (cell: VolumeCm3, finite >= 0; barrier: 0)
 *   Header = 24 bytes. Record = 20 bytes. Every record must belong to the file's chunk.
 *   Cell records are absolute volumes (0 = drained baseline cell, relative to the deterministic
 *   hydrology baseline). Barrier records are the complete barrier set of the chunk. A chunk has at
 *   most one record per cell (cells) or per barrier cell (barriers).
 *
 * Save version history:
 *   1: manifest without LastSequence/UnixTimestamp/SavedVegChunkCount/SavedWaterChunkCount; op records
 *      without bCollapse/Sequence.
 *   2: adds manifest LastSequence and per-op bCollapse.
 *   3: adds manifest UnixTimestamp and per-op Sequence.
 *   4: adds manifest SavedVegChunkCount and per-chunk vegetation delta files v_*.exov.
 *      Terrain chunk files stay at format version 3; there is no terrain file format version 4.
 *   5: adds manifest SavedWaterChunkCount and per-chunk water delta files w_*.exow (current).
 *      Terrain (v3) and vegetation (v1) files are unchanged.
 * Opening an older save validates it, upgrades the manifest to CurrentVersion (missing v4/v5 fields
 * read as 0) and keeps reading older chunk files transparently (chunk files are rewritten as v3 on the
 * next SaveChunkOps, vegetation files as v1 on the next SaveChunkVegEvents and water files as v1 on
 * the next SaveChunkWaterDelta).
 *
 * Threading: LoadChunkOps/LoadChunkVegEvents/LoadChunkWaterDelta/ListSavedChunks/ListSavedVegChunks/
 * ListSavedWaterChunks are const and use only locals (safe to call from worker threads while the slot
 * stays open). Open/Close/ResetSlot/DeleteSlotContents/SaveChunkOps/DeleteChunkOps/SaveChunkVegEvents/
 * DeleteChunkVegEvents/SaveChunkWaterDelta/DeleteChunkWaterDelta mutate the object (including the
 * manifest counters) and must be serialized by the caller (expected: game thread / save worker).
 */
class EXOWORLD_API FExoWorldPersistence
{
public:
	static constexpr uint32 Magic = 0x574F5845; // "EXOW"
	static constexpr uint32 ChunkFileMagic = 0x44575845; // "EXWD"
	static constexpr uint32 VegFileMagic = 0x564F5845; // "EXOV"
	static constexpr uint32 WaterFileMagic = 0x574F5745; // "EWOW" (bytes 45 57 4F 57); distinct from EXOW/EXWD/EXOV
	static constexpr uint32 CurrentVersion = 5;

	/** Oldest save version that Open/LoadChunkOps/LoadChunkVegEvents/LoadChunkWaterDelta still accept. */
	static constexpr uint32 MinSupportedVersion = 1u;

	/** Format version written into terrain chunk files; independent of the manifest version. */
	static constexpr uint32 ChunkFileVersion = 3;

	/** Format version written into vegetation chunk files. */
	static constexpr uint32 VegFileVersion = 1;

	/** Format version written into water chunk files. */
	static constexpr uint32 WaterFileVersion = 1;

	/** Manifest byte sizes per version. */
	static constexpr int32 ManifestBytesV1 = 24;
	static constexpr int32 ManifestBytesV2 = 28;
	static constexpr int32 ManifestBytesV3 = 36;
	static constexpr int32 ManifestBytesV4 = 40;
	static constexpr int32 ManifestBytesV5 = 44;
	static constexpr int32 MaxManifestBytes = 4096;

	/** Terrain chunk file byte sizes: 24-byte header, then per-op record size depends on file version. */
	static constexpr int32 ChunkHeaderBytes = 24;
	static constexpr int32 ChunkOpBytesV1 = 34;
	static constexpr int32 ChunkOpBytesV2 = 35;
	static constexpr int32 ChunkOpBytesV3 = 39;

	/** Hard limits enforced on write and on read (terrain). */
	static constexpr int32 MaxOpsPerChunk = 1000000;
	static constexpr int64 MaxChunkFileBytes = static_cast<int64>(ChunkHeaderBytes) + static_cast<int64>(MaxOpsPerChunk) * ChunkOpBytesV3;

	/** Vegetation chunk file layout sizes and limits (format version 1). */
	static constexpr int32 VegHeaderBytes = 24;
	static constexpr int32 VegEventBytesV1 = 70;
	static constexpr int32 MaxVegEventsPerChunk = 1000000;
	static constexpr int64 MaxVegFileBytes = static_cast<int64>(VegHeaderBytes) + static_cast<int64>(MaxVegEventsPerChunk) * VegEventBytesV1;

	/** Water chunk file layout sizes and limits (format version 1). */
	static constexpr int32 WaterHeaderBytes = 24;
	static constexpr int32 WaterRecordBytesV1 = 20;
	static constexpr int32 MaxWaterRecordsPerChunk = 1000000;
	static constexpr int64 MaxWaterFileBytes = static_cast<int64>(WaterHeaderBytes) + static_cast<int64>(MaxWaterRecordsPerChunk) * WaterRecordBytesV1;

	/** Water record type tags (first byte of every 20-byte record). */
	static constexpr uint8 WaterRecordTypeCell = 0;
	static constexpr uint8 WaterRecordTypeBarrier = 1;

	static_assert(ManifestBytesV5 <= MaxManifestBytes, "Manifest v5 must fit the manifest size limit");
	static_assert(ChunkHeaderBytes == 24, "Terrain chunk header layout changed");
	static_assert(VegHeaderBytes == 24 && VegEventBytesV1 == 70, "Vegetation chunk layout constants out of sync with the serializer");
	static_assert(WaterHeaderBytes == 24 && WaterRecordBytesV1 == 20, "Water chunk layout constants out of sync with the serializer");

	FExoWorldPersistence();
	~FExoWorldPersistence();

	/**
	 * Opens (or creates) a save slot.
	 * - InSlotName is sanitized to [A-Za-z0-9_-] (max 64 chars); an empty result fails.
	 * - InRootDir may be empty to use MakeDefaultRootDir().
	 * - Existing manifest: magic/version/seed/ChunkCells/VoxelSizeCm are validated; mismatch fails.
	 * - bResetExisting wipes the slot directory (terrain and vegetation deltas) and starts fresh.
	 * Returns false and fills OutError (also GetLastError()) on failure.
	 */
	bool Open(const FString& InRootDir, const FString& InSlotName, uint32 WorldSeed, int32 InChunkCells, float InVoxelSizeCm, bool bResetExisting, FString* OutError = nullptr);
	void Close();
	bool IsOpen() const { return bOpen; }

	/** Resets the save directory for this slot (manifest + all terrain and vegetation delta files). */
	bool ResetSlot(FString* OutError = nullptr);

	const FString& GetSlotDir() const { return SlotDir; }
	uint32 GetStoredSeed() const { return StoredSeed; }
	uint32 GetStoredVersion() const { return StoredVersion; }
	FString GetLastError() const { return LastError; }

	/** Number of terrain chunk delta files currently on disk (tracked via the manifest). */
	int32 GetSavedChunkCount() const { return SavedChunkCount; }

	/** Number of vegetation chunk delta files currently on disk (tracked via the manifest, v4+). */
	int32 GetSavedVegChunkCount() const { return SavedVegChunkCount; }

	/** Number of water chunk delta files currently on disk (tracked via the manifest, v5+). */
	int32 GetSavedWaterChunkCount() const { return SavedWaterChunkCount; }

	/** Highest terrain op Sequence observed while saving into (or loaded from) this slot; advisory only. */
	uint32 GetLastSequence() const { return LastSequence; }

	// ------------------------------------------------------------------ Terrain deltas (unchanged API)

	/** Thread-safe read; returns false (and no ops) when the chunk has no saved terrain delta. */
	bool LoadChunkOps(const FIntVector& Coord, TArray<FExoDigOp>& OutOps) const;

	/** Atomic write of one chunk's terrain delta list. Writes ops in terrain file format v3. */
	bool SaveChunkOps(const FIntVector& Coord, const TArray<FExoDigOp>& Ops);

	/** Removes a terrain chunk delta file (used by regeneration/reset). Returns true if a file was removed. */
	bool DeleteChunkOps(const FIntVector& Coord);

	/** Lists saved terrain chunk coordinates by scanning c_*.exod file names (no chunk data is loaded). */
	void ListSavedChunks(TArray<FIntVector>& OutCoords) const;

	// ------------------------------------------------------------------ Vegetation deltas (Stage 2)

	/**
	 * Thread-safe read of one chunk's vegetation delta list (file v_<x>_<y>_<z>.exov, format v1).
	 * Returns false (and no events) when the chunk has no saved vegetation delta or the file is
	 * corrupt/unsupported. Events are validated (finite floats, coordinates match the file) and
	 * returned in stored order. Logs corrupt files at Verbose only.
	 */
	bool LoadChunkVegEvents(const FIntVector& Coord, TArray<FExoVegEvent>& OutEvents) const;

	/**
	 * Atomic write of one chunk's vegetation delta list (format v1). Every event must have
	 * ChunkCoord == Coord and finite floats; nothing is written if validation fails.
	 * An empty Events list deletes the file if present. Updates the manifest on file create/delete.
	 */
	bool SaveChunkVegEvents(const FIntVector& Coord, const TArray<FExoVegEvent>& Events);

	/** Removes a vegetation chunk delta file. Returns true if a file was removed. */
	bool DeleteChunkVegEvents(const FIntVector& Coord);

	/** Lists saved vegetation chunk coordinates by scanning v_*.exov file names, sorted X, Y, Z. */
	void ListSavedVegChunks(TArray<FIntVector>& OutCoords) const;

	// ------------------------------------------------------------------ Water deltas (Stage 3)

	/**
	 * Thread-safe read of one chunk's water delta file (w_<x>_<y>_<z>.exow, format v1).
	 * Returns false (and resets OutDelta) when the chunk has no saved water delta or the file is
	 * corrupt/unsupported. Records are validated (magic/version/chunk coord/type/ownership/finite
	 * non-negative cell volume/zero barrier value/no duplicate cells); cells keep their stored order
	 * followed by barriers as stored. Logs corrupt files at Verbose only.
	 */
	bool LoadChunkWaterDelta(const FIntVector& Coord, FExoWaterChunkDelta& OutDelta) const;

	/**
	 * Atomic write of one chunk's water delta (format v1). Every record must belong to Coord
	 * (ExoWater::CellToChunkCoord(Cell) == Coord); cell volumes must be finite and >= 0; barrier
	 * values are not stored (written as 0). Cell coordinates must be unique among cells and barrier
	 * cells unique among barriers. An empty delta (no cells and no barriers) deletes the file if
	 * present. Nothing is written if validation fails. Updates the manifest on file create/delete.
	 */
	bool SaveChunkWaterDelta(const FIntVector& Coord, const FExoWaterChunkDelta& Delta);

	/** Removes a water chunk delta file. Returns true if a file was removed. */
	bool DeleteChunkWaterDelta(const FIntVector& Coord);

	/** Lists saved water chunk coordinates by scanning w_*.exow file names, sorted X, Y, Z. */
	void ListSavedWaterChunks(TArray<FIntVector>& OutCoords) const;

	/** Builds the default slot directory: <ProjectSaved>/WorldSaves/<Slot>. */
	static FString MakeDefaultRootDir();

private:
	bool WriteManifest();
	bool ReadManifest(uint32& OutSeed, int32& OutCells, float& OutVoxelSize, FString* OutError);
	FString ChunkFilePath(const FIntVector& Coord) const;
	FString VegFilePath(const FIntVector& Coord) const;
	FString WaterFilePath(const FIntVector& Coord) const;

	/** Deletes everything inside SlotDir and recreates the empty directory. */
	bool DeleteSlotContents();
	/** Writes FinalPath atomically: FinalPath + ".tmp" first, then Move(..., Replace=true). */
	static bool AtomicWriteFile(const FString& FinalPath, const TArray<uint8>& Bytes);

	bool bOpen = false;
	FString RootDir;
	FString SlotDir;
	FString SlotName;
	FString LastError;
	uint32 StoredSeed = 0;
	uint32 StoredVersion = 0;
	int32 SavedCells = 0;
	float SavedVoxelSizeCm = 100.0f;
	int32 SaveCounter = 0;    // Successful terrain chunk file writes in this session (diagnostics only).
	int32 SavedChunkCount = 0; // Terrain chunk delta files currently present in the slot (mirrored in the manifest).
	uint32 LastSequence = 0;   // Max terrain op sequence seen; mirrored in the manifest on the next manifest write.
	int32 VegSaveCounter = 0;  // Successful vegetation chunk file writes in this session (diagnostics only).
	int32 SavedVegChunkCount = 0; // Vegetation chunk delta files currently present in the slot (mirrored in the manifest v4+).
	int32 WaterSaveCounter = 0; // Successful water chunk file writes in this session (diagnostics only).
	int32 SavedWaterChunkCount = 0; // Water chunk delta files currently present in the slot (mirrored in the manifest v5+).
};
