# ExoWorld Stage 3 — Water Persistence

Design and reference for persisting water deltas in `FExoWorldPersistence` (save format **version 5**).
Companion documents: `NETWORKING.md` (Stage 1 terrain format, still valid for `c_*.exod`),
`VEGETATION_PERSISTENCE.md` (`v_*.exov`, format v4), `WATER_NETWORKING.md` (event model,
replication, late join).

## 1. Scope and file map

| File | Role | Status |
| --- | --- | --- |
| `Source/ExoWorld/Water/ExoWaterTypes.h` | `FExoWaterChunkDelta`, `FExoWaterCellRecord`, `FExoWaterBarrierRecord`, `ExoWater::CellToChunkCoord`, `FExoWaterEvent` contracts | contract, unchanged |
| `Source/ExoWorld/Persistence/ExoWorldPersistence.h/.cpp` | **Implemented:** manifest v5 (`SavedWaterChunkCount`), `w_<x>_<y>_<z>.exow` read/write/delete/list, manifest counter, v1–v4 migration. Terrain and vegetation methods/formats unchanged. | implemented |
| `Source/ExoWorld/World/ExoWorldManager.h/.cpp` | **Implemented:** `RebuildWaterLogFromSave`, `SaveWaterDirty_Internal`/`SaveWaterDirty`, `RebuildDeltasFromPersistence` call, save triggers (manual / autosave / EndPlay / world init) | implemented |
| `Source/ExoWorld/Water/ExoWaterSimulation.h/.cpp` | Agent A2: `CaptureChunkDelta`, `ApplyChunkDelta`, `DrainDirtyChunkDeltas`, `RebuildDeltasFromPersistence`, `GetStats().SavedChunkDeltas` | subsystem API referenced below; owned by A2 |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | Self-test checks (water persistence checks listed in §9 for the integrator, not yet added — Tests are owned by A3) | not owned by this module |

**Core rule:** the saved world is *deterministic generation + hydrology baseline + deltas*. The
baseline water state (rivers, streams, lakes, waterfalls) is a pure function of `(WorldSeed, cell)`
through `ExoHydrology`; nothing about it is saved. Only edits relative to that baseline are written:
changed water cells (absolute volume) and barrier/dam cells, in `w_*.exow` files keyed by the 32 m
water/voxel chunk (`ExoWater::CellToChunkCoord(Cell)`). No mesh, velocity, active-region, event
sequence or simulation state is persisted. Unmodified chunks have no file.

## 2. Directory layout

```
<ProjectSaved>/WorldSaves/<Slot>/
    world.exom              manifest, 44 bytes at version 5 (v1=24, v2=28, v3=36, v4=40)
    c_<x>_<y>_<z>.exod      terrain delta list for one edited chunk (format version 3, unchanged)
    v_<x>_<y>_<z>.exov      vegetation delta list for one edited chunk (format version 1, unchanged)
    w_<x>_<y>_<z>.exow      water delta list for one edited chunk (format version 1, new)
    *.tmp                   transient atomic-write temp files (ignored by readers, removed on reset)
```

- `<Slot>` is sanitized exactly as in Stage 1: `[A-Za-z0-9_-]`, max 64 chars.
- `x`, `y`, `z` are signed 32 m chunk coordinates in canonical decimal (no leading zeros, no `+`),
  parsed by the same strict `ParseCoordFileName` helper as `c_*` / `v_*`. A `w_*.exow.tmp` file is
  never listed, and a `*.exow` file without the `w_<x>_<y>_<z>` shape is ignored.
- The three file families are independent: deleting all `w_*.exow` files loses only water edits.
- `ResetSlot`, `Open(..., bResetExisting = true)` and a first `Open` on a directory without a
  manifest delete the whole slot directory (`DeleteSlotContents`), so **all `w_*.exow` files are
  removed** and the manifest water counter returns to 0.

## 3. Encoding rules

- All multi-byte fields are little-endian, written field-by-field through `FArchive`
  (`FMemoryWriter` / `FMemoryReader`) with `<<` on `uint8`, `uint16`, `int32`, `uint32`, `float`,
  `int64` — same convention as terrain/vegetation. No raw struct dumps, no compiler padding, no
  `bool`, no `FString`.
- File sizes are **exact**: a reader rejects any file whose size differs from
  `WaterHeaderBytes + RecordCount * WaterRecordBytesV1` (24 + N * 20 bytes).
- Writers and readers share the same validation predicates, so a file written by
  `SaveChunkWaterDelta` always loads back.
- Atomic writes: bytes go to `<final>.tmp` via `FFileHelper::SaveArrayToFile`, then
  `IFileManager::Move(Final, Temp, Replace=true, EvenIfReadOnly=true)`. A crash leaves either the
  old or the new complete file plus a stray `.tmp` that readers ignore and `ResetSlot` cleans.

## 4. Manifest — `world.exom` (version 5)

| Offset | Size | Type | Field | Notes |
| --- | --- | --- | --- | --- |
| 0 | 4 | `uint32` | `Magic` | `0x574F5845` = `"EXOW"` (bytes `45 58 4F 57`) |
| 4 | 4 | `uint32` | `Version` | 1..5; current = **5** |
| 8 | 4 | `uint32` | `WorldSeed` | must match the requested seed on `Open` |
| 12 | 4 | `int32` | `ChunkCells` | must match on `Open` (1..4096) |
| 16 | 4 | `float` | `VoxelSizeCm` | must match within 0.01 cm on `Open` |
| 20 | 4 | `int32` | `SavedChunkCount` | number of terrain `c_*.exod` files |
| 24 | 4 | `uint32` | `LastSequence` | **v ≥ 2**; highest terrain op sequence seen (advisory, terrain only) |
| 28 | 8 | `int64` | `UnixTimestamp` | **v ≥ 3**; UTC unix seconds of the manifest write |
| 36 | 4 | `int32` | `SavedVegChunkCount` | **v ≥ 4**; number of vegetation `v_*.exov` files |
| 40 | 4 | `int32` | `SavedWaterChunkCount` | **v ≥ 5**; number of water `w_*.exow` files |

Sizes: v1 = 24, v2 = 28, v3 = 36, v4 = 40, **v5 = 44 bytes**. The v5 layout is byte-for-byte the v4
layout with one appended field (`int32 SavedWaterChunkCount`). Files larger than 4096 bytes are
rejected. `CurrentVersion = 5`, `MinSupportedVersion = 1`; the per-file versions stay independent:
`ChunkFileVersion = 3`, `VegFileVersion = 1`, `WaterFileVersion = 1`.

Manifest count rules (all three counters behave identically):

- `SaveChunkOps` / `SaveChunkVegEvents` / `SaveChunkWaterDelta` create: the file is written
  atomically first, then the matching counter is incremented and the manifest is rewritten
  atomically (44 bytes). Replacing an existing file does **not** rewrite the manifest.
- `DeleteChunkOps` / `DeleteChunkVegEvents` / `DeleteChunkWaterDelta`: the file is removed, the
  matching counter is decremented (clamped at 0) and the manifest is rewritten. Returns `true` only
  if a file existed.
- `Open(fresh/reset)` and `ResetSlot` set all three counters to 0 and rewrite the manifest.
- `SavedWaterChunkCount` is validated on read to be `0..1,000,000`. It is a mirrored counter, not a
  source of truth: if the process crashes between a file write/delete and the manifest rewrite, the
  count can be stale. `ListSavedWaterChunks` scans the directory and is always exact.
- `GetSavedChunkCount()` still counts only `c_*.exod`; `GetSavedVegChunkCount()` counts only
  `v_*.exov`; `GetSavedWaterChunkCount()` counts only `w_*.exow`. `LastSequence` is terrain-only.

### 4.1 Version history and migration

| Version | Changes |
| --- | --- |
| 1 | Manifest through `SavedChunkCount`; op records without `bCollapse`/`Sequence`. |
| 2 | Manifest gains `LastSequence`; op records gain `bCollapse`. |
| 3 | Manifest gains `UnixTimestamp`; op records gain `Sequence`. |
| 4 | Manifest gains `SavedVegChunkCount`; vegetation delta files `v_*.exov` (format v1). |
| 5 (current) | Manifest gains `SavedWaterChunkCount`; water delta files `w_*.exow` (format v1). Terrain `c_*.exod` stay at format v3 and vegetation `v_*.exov` at format v1 — there is no terrain/vegetation file version bump. |

Opening an older save (`Open` with `bResetExisting = false`):

1. `ReadManifest` accepts manifest versions 1..5. Missing v2/v3/v4/v5 fields read as 0. Exact size
   is checked per version (24/28/36/40/44).
2. Seed, `ChunkCells` and `VoxelSizeCm` are validated against the requested configuration; a
   mismatch fails `Open` (never silently loads a different world).
3. On a match, a v1–v4 manifest is upgraded **in place** by rewriting it as v5 (44 bytes) with
   `SavedWaterChunkCount = 0` (and `SavedVegChunkCount = 0` when the slot predates v4); timestamp =
   rewrite time, terrain counters/`LastSequence` preserved. If the write fails, the slot still opens
   at the old version with a warning. v4 slots therefore appear as v5 with zero water files after
   the first successful `Open`.
4. `LoadChunkOps` reads v1/v2/v3 terrain files transparently and `SaveChunkOps` rewrites a chunk as
   terrain format **3**. `LoadChunkVegEvents` reads vegetation format **1**. A pre-v5 slot has no
   `w_*.exow` files, so `ListSavedWaterChunks` returns nothing and `SavedWaterChunkCount == 0`.
5. Water files written by this build are format v1; a file with version 0 or > 1, bad magic, wrong
   chunk coordinates, wrong size or invalid records is ignored (`LoadChunkWaterDelta` returns
   false and logs at Verbose only). Manifests/files with unsupported versions are rejected, never
   partially read.

## 5. Water chunk file — `w_<x>_<y>_<z>.exow` (format version 1)

Keyed by the 32 m chunk coordinate `Coord = (x, y, z)` taken from the file name. Every record must
describe a 1 m water cell that belongs to that chunk: `ExoWater::CellToChunkCoord(Cell) == Coord`
(floor division by 32, so negative coordinates work correctly).

### 5.1 Header (24 bytes)

| Offset | Size | Type | Field | Notes |
| --- | --- | --- | --- | --- |
| 0 | 4 | `uint32` | `Magic` | `0x574F5745` (bytes `45 57 4F 57`, `"EWOW"`; distinct from `0x574F5845` EXOW, `0x44575845` EXWD, `0x564F5845` EXOV) |
| 4 | 4 | `uint32` | `Version` | 1..`WaterFileVersion`; current = **1** |
| 8 | 4 | `int32` | `X` | chunk coordinate, must equal the file name |
| 12 | 4 | `int32` | `Y` | chunk coordinate, must equal the file name |
| 16 | 4 | `int32` | `Z` | chunk coordinate, must equal the file name |
| 20 | 4 | `int32` | `RecordCount` | total records (`Cells.Num() + Barriers.Num()`), `0..1,000,000` |

### 5.2 Records (20 bytes each, fixed size)

Written cells first (in `FExoWaterChunkDelta::Cells` order), then barriers (in `Barriers` order):

| Offset in record | Size | Type | Field | Cell record (`RecordType = 0`) | Barrier record (`RecordType = 1`) |
| --- | --- | --- | --- | --- | --- |
| 0 | 1 | `uint8` | `RecordType` | `0` = water cell | `1` = barrier |
| 1 | 1 | `uint8` | `Kind` | `0` (reserved) | `FExoWaterBarrierRecord::Kind` (0 generic solid/dam, 1 sealed, 2 future valve/sluice) |
| 2 | 2 | `uint16` | `Reserved` | `0` | `0` |
| 4 | 4 | `int32` | `X` | cell X (1 m lattice) | cell X |
| 8 | 4 | `int32` | `Y` | cell Y | cell Y |
| 12 | 4 | `int32` | `Z` | cell Z | cell Z |
| 16 | 4 | `float` | `Value` | `VolumeCm3` (absolute water volume, finite, ≥ 0; 1,000,000 = full cell) | `0` |

Semantics:

- **Cells** are absolute volumes relative to the deterministic baseline, not deltas of a delta. A
  record with `VolumeCm3 == 0` is meaningful: it is a baseline-water cell that the player drained /
  diverted (it must stay dry after reload instead of being refilled from hydrology). A cell that
  equals its baseline fill is omitted by `CaptureChunkDelta`.
- **Barriers** are the complete current barrier set of the chunk. Removing a dam (debug
  `ExoWaterUndam` or Stage 4 building) simply removes its record; there is no tombstone.
- One record per cell: duplicate cell coordinates within `Cells` (or within `Barriers`) are
  rejected. Files are canonical (deterministic order, no duplicates) so `Load` → `Save` round-trips
  byte-for-byte.
- An empty delta is never written: `SaveChunkWaterDelta(Coord, empty)` deletes the file if present
  and returns `true` (or returns `true` if there was nothing to delete).

### 5.3 Validation (write and read share the same rules)

Rejected on write (`SaveChunkWaterDelta` returns `false`, sets `GetLastError()`, writes nothing) and
on read (`LoadChunkWaterDelta` returns `false`, `OutDelta` is reset to empty with
`ChunkCoord = Coord`, logs Verbose):

- `RecordCount = Cells.Num() + Barriers.Num() > MaxWaterRecordsPerChunk` (1,000,000) or < 0;
- file size ≠ `24 + RecordCount * 20`, or file < 24 bytes / > `MaxWaterFileBytes`;
- magic ≠ `WaterFileMagic`, version not in `1..WaterFileVersion`, header coord ≠ requested coord;
- `Reserved != 0`; `RecordType` not 0/1; cell record with `Kind != 0`; barrier record with
  `Value != 0`;
- cell volume non-finite (`NaN`/`Inf`) or negative;
- any record whose cell does not belong to the file's 32 m chunk
  (`ExoWater::CellToChunkCoord(Cell) != Coord`);
- duplicate cell coordinate within the cell records or within the barrier records.

`LoadChunkWaterDelta` is `const`, uses only locals and is safe from worker threads while the slot is
open; save/delete/list/Open/ResetSlot mutate the object and manifest and must be serialized by the
caller (game thread / save worker).

## 6. Public API (mirrors vegetation)

| Method | Behavior |
| --- | --- |
| `bool SaveChunkWaterDelta(const FIntVector& Coord, const FExoWaterChunkDelta& Delta)` | Validates, serializes v1, writes atomically, increments `SavedWaterChunkCount` + rewrites manifest when the file is new; empty delta deletes the file. Returns false + `LastError` on any validation/IO failure. |
| `bool LoadChunkWaterDelta(const FIntVector& Coord, FExoWaterChunkDelta& OutDelta) const` | Reads `w_<x>_<y>_<z>.exow`, validates everything, fills `OutDelta` (`ChunkCoord = Coord`). Returns false when missing/corrupt/unsupported. |
| `bool DeleteChunkWaterDelta(const FIntVector& Coord)` | Deletes the file if present, decrements the manifest counter + rewrites manifest. True only if a file was removed. |
| `void ListSavedWaterChunks(TArray<FIntVector>& OutCoords) const` | Scans `w_*.exow` file names (no file contents read), returns canonical coordinates sorted X, then Y, then Z. Always exact even if the manifest counter is stale. |
| `int32 GetSavedWaterChunkCount() const` | Mirrored manifest counter (`0` for slots older than v5). |

## 7. Save policy in `AExoWorldManager`

- **Dirty tracking.** The manager keeps `TSet<int64> DirtyWaterKeys` (32 m chunk keys via
  `FExoChunkKey::Pack(ExoWater::CellToChunkCoord(Ev.Cell))`) and `WaterOverlayByChunk` (journal
  events per chunk). `SubmitWaterEvents` marks the event's chunk key dirty. `SaveWaterDirty_Internal`
  additionally drains the subsystem's own dirty chunk list (`Water->DrainDirtyChunkDeltas`) so
  simulation edits that did not pass through the manager are saved too.
- **Capture + merge.** For every dirty key the manager calls
  `Water->CaptureChunkDelta(Coord)` (the subsystem's full current delta for the chunk: changed cells
  + current barriers) and loads the existing file (if any):
  - *Cells:* existing records for other cells are kept; current records replace same-cell entries
    and are appended otherwise (per-cell merge, current wins).
  - *Barriers:* the current barrier list replaces the existing one (a removed dam disappears).
  - The merged delta is written with `SaveChunkWaterDelta`; if the merged delta is empty and a file
    exists, it is deleted. On failure the key stays dirty (retried next save) and an error is logged.
- **Save triggers.**
  1. Manual save: `ExoSave` / F5 → `AExoWorldManager::SaveNow()` → `SaveWaterDirty_Internal()`
     (alongside terrain `FlushDirtyChunks` and `SaveVegDirty_Internal`).
  2. Autosave timer in `AExoWorldManager::Tick` (authority only, `Settings->bAutoSave`, interval
     `max(2 s, AutoSaveIntervalSeconds)`); early-outs when nothing is dirty.
  3. `AExoWorldManager::EndPlay` (authority): terrain flush, vegetation, water.
  4. World init/reset (`RegenerateWorld` → `InitializeAuthoritative`): resets all water state and
     calls `Water->ShutdownWorld()` before re-initializing into the (possibly new/reset) slot.

## 8. Load and replay on restart (journal rebuild)

`AExoWorldManager::InitializeAuthoritative` (server/standalone):

1. Resets water state (`WaterEventLog`, `WaterSequence = 0`, `WaterOverlayByChunk`, `DirtyWaterKeys`,
   `bWaterLoggedTruncated = false`), calls `Water->ShutdownWorld()`.
2. `UExoChunkSubsystem::InitializeWorld(...)` opens the slot (v1–v4 upgraded to v5 in place).
3. **`Water->InitializeWorld(Seed, /*authoritative*/ true)` right after the chunk subsystem**, before
   `PrimeArea`, so active regions exist as soon as chunks stream in. (`Vegetation` init stays after.)
4. `RebuildServerOpLogFromSave()`, `RebuildVegLogFromSave()`, **`RebuildWaterLogFromSave()`**.
5. **`Water->RebuildDeltasFromPersistence()`** — the subsystem restores its saved deltas/regions
   before chunks stream in.
6. `EnsureDebrisField()`, `PrimeArea`, `SetStreamFocus`.

`RebuildWaterLogFromSave()` builds the replication journal from the saved delta files:

1. `Persistence->ListSavedWaterChunks(SavedChunks)` (sorted X, Y, Z).
2. For each chunk `Persistence->LoadChunkWaterDelta(Coord, Delta)` (unreadable files are skipped with
   a warning; remaining chunks still load).
3. For each cell record, emit one synthetic `FExoWaterEvent`: `Type = WaterCellsDelta (9)`,
   `Cell = record.Cell`, `VolumeCm3 = record.VolumeCm3`, `Value = 0`.
   For each barrier record, emit one synthetic event: `Type = WaterBarrierDelta (10)`,
   `Cell = record.Cell`, `Cause = record.Kind`, `Value = 1` (add).
4. Sequences are assigned **fresh, sequentially 1..N in file/record order** (cells first, then
   barriers; chunks in sorted order). Water files do not persist sequences (unlike `v_*.exov`), so
   `WaterSequence = N` after a restart and any previous numbering is forgotten.
5. Each synthetic event is also stored in `WaterOverlayByChunk[chunk key]`; `DirtyWaterKeys` stays
   empty (loading never marks chunks dirty) and `bWaterLoggedTruncated = false`.

**Consequences / documented policy:** after a server restart the deterministic state is identical
(the same deltas are loaded), but the sequence space restarts at 1. Clients detect the new world
state through the seed/reset flow (`ResetWaterSyncState` resets the frontier to 0 when the seed or
world changes) and re-request `Server_RequestWaterSync(0)`, receiving the synthesized journal from
the beginning. Overlapping sequences from an earlier session are irrelevant because a reconnecting
client gets a fresh PlayerController state. No separate snapshot mechanism (`CaptureRegionSnapshot`
/ `WaterRegionReset`) is needed for this path: the synthesized journal *is* the full delta state.

`InitializeAsClient` resets the same manager-side water state and calls `Water->ShutdownWorld()` /
`Water->InitializeWorld(Seed, false)` right after the chunk subsystem; clients never rebuild a
journal or read `w_*.exow` — they receive the server's synthetic and live events.

## 9. Tests (for the integrator / A3 self-test)

Water persistence is implemented without touching `Tests/` (owned by A3). Recommended checks:

1. `CurrentVersion == 5`, `ManifestBytesV5 == 44`, `WaterFileVersion == 1`,
   `WaterHeaderBytes == 24`, `WaterRecordBytesV1 == 20`, `WaterFileMagic != Magic`, and
   `WaterFileMagic != VegFileMagic`.
2. Fresh `Open` creates a 44-byte manifest (`GetSavedWaterChunkCount() == 0`,
   `ListSavedWaterChunks` empty).
3. `SaveChunkWaterDelta(Coord, Delta)` with 2 cells (one `VolumeCm3 = 0`, one `= 1,000,000`, both in
   `Coord`) and 1 barrier → file size `24 + 3*20 = 84`; `GetSavedWaterChunkCount() == 1`; reload via a
   new persistence instance (`Open` the same slot) returns identical records and `ChunkCoord ==
   Coord`; overwrite same chunk keeps count at 1; `SaveChunkWaterDelta(Coord, empty)` deletes the
   file and returns count 0.
4. Rejection cases (return false, no file created, count unchanged): record in a chunk different
   from `Coord`; negative / NaN / Inf cell volume; duplicate cell; duplicate barrier; more than
   `MaxWaterRecordsPerChunk` records (skip if too slow, or assert the constant path).
5. Corrupt-file cases (hand-craft bytes): bad magic, version 0/2, wrong header coord, truncated
   file, record count mismatch, `Reserved != 0`, unknown record type, cell `Kind != 0`, barrier
   `Value != 0` → `LoadChunkWaterDelta` returns false.
6. v4 → v5 migration: write a valid 40-byte v4 manifest (or reuse a fixture), open the slot →
   succeeds, `GetStoredVersion() == 5`, manifest size on disk 44, `GetSavedWaterChunkCount() == 0`,
   `GetSavedVegChunkCount()` preserved; v3/v2/v1 manifests upgrade the same way.
7. `ResetSlot` removes `w_*.exow` files and rewrites the manifest with count 0.
8. Manager-level (if a world fixture is available): `RebuildWaterLogFromSave` after saving 2 cells +
   1 barrier produces 3 events with sequences 1..3 (`WaterCellsDelta` ×2, `WaterBarrierDelta` ×1,
   `Cause == barrier.Kind`, `Value == 1`), `WaterSequence == 3`, overlay populated, dirty keys 0;
   `SaveWaterDirty()` after a barrier removal deletes that barrier record from `w_*.exow`.
