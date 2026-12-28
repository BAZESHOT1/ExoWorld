# ExoWorld Stage 2 — Vegetation Persistence

Design and reference for persisting vegetation deltas in `FExoWorldPersistence` (save format **version 4**).
Companion documents: `NETWORKING.md` (Stage 1 terrain format, still valid for `c_*.exod`) and
`VEGETATION_NETWORKING.md` (event model, replication, late join).

## 1. Scope and file map

| File | Role | Status |
| --- | --- | --- |
| `Source/ExoWorld/Networking/ExoVegEvents.h` | `FExoVegEvent`, `FExoVegEventBatch`, `FExoVegSyncInfo` contracts (Agent 7 / integrator contract) | exists, unchanged by this work |
| `Source/ExoWorld/Persistence/ExoWorldPersistence.h/.cpp` | **Implemented here:** manifest v4, `v_<x>_<y>_<z>.exov` read/write/delete/list, manifest counters, v1–v3 migration. All Stage 1 terrain methods unchanged in semantics and formats. | implemented |
| `Source/ExoWorld/World/ExoWorldManager.h/.cpp` | Integrator-owned call sites: `RebuildVegLogFromSave`, `SaveVegDirty_Internal`, `SubmitVegetationEvents`, `DirtyVegKeys` / `VegOverlayByChunk`. | implemented by integrator (described in §8; not owned by this module) |
| `Source/ExoWorld/Vegetation/ExoVegetationSubsystem.h/.cpp` | Integrator/Agent 4–5: baseline replay (`ApplyBaselineVegEvent`) and live client apply (`ApplyClientVegEvents`). | subsystem API referenced in §7–8; not owned by this module |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | Stage 1 self-test; vegetation checks added by Agent 8. | not owned by this module |

**Core rule:** the saved world is *deterministic generation + deltas*. Terrain deltas are `FExoDigOp`
records in `c_*.exod`; vegetation deltas are `FExoVegEvent` records in `v_*.exov`. No mesh, HISM
instance, health array or actor state is ever written. Unmodified chunks have no file.

## 2. Directory layout

```
<ProjectSaved>/WorldSaves/<Slot>/
    world.exom              manifest, 40 bytes at version 4 (v1=24, v2=28, v3=36)
    c_<x>_<y>_<z>.exod      terrain delta list for one edited chunk (format version 3, unchanged)
    v_<x>_<y>_<z>.exov      vegetation delta list for one edited chunk (format version 1, new)
    *.tmp                   transient atomic-write temp files (ignored by readers, removed on reset)
```

- `<Slot>` is sanitized exactly as in Stage 1: `[A-Za-z0-9_-]`, max 64 chars. `..`, `.` and path
  separators can never appear in a slot name or in a coordinate file name.
- `x`, `y`, `z` are signed chunk coordinates in canonical decimal (no leading zeros, no `+`), the same
  strict parser used for `c_*.exod`; a `v_*.exov.tmp` file is never listed.
- Terrain and vegetation files are independent: deleting all `v_*.exov` files of a slot loses only
  vegetation edits; terrain edits are untouched, and vice versa.
- `ResetSlot`, `Open(..., bResetExisting = true)` and a first `Open` on a directory without a manifest
  delete the whole slot directory (`DeleteSlotContents`), so **all `v_*.exov` files are removed** by a
  reset and both manifest counters return to 0.

## 3. Encoding rules

- All multi-byte fields are little-endian, written field-by-field through `FArchive`
  (`FMemoryWriter` / `FMemoryReader`) with `<<` on `uint8`, `int32`, `uint32`, `uint64`, `float`,
  `int64` — the same convention as the Stage 1 terrain files. No raw struct dumps, no compiler padding,
  no `bool` (flags are `uint8`), no `FString`.
- `FVector_NetQuantize FinalLocation` is stored as three 32-bit floats (`FinalX/Y/Z`), like all other
  float fields; angles are in degrees, lengths/positions in centimetres.
- File sizes are **exact**: a reader rejects any file whose size differs from
  `VegHeaderBytes + EventCount * VegEventBytesV1`.
- Writers and readers share the same validation predicate (`AreVegEventValuesFinite`), so a file
  written by `SaveChunkVegEvents` always loads back.
- Atomic writes: bytes go to `<final>.tmp` via `FFileHelper::SaveArrayToFile`, then
  `IFileManager::Move(Final, Temp, Replace=true, EvenIfReadOnly=true)`. A crash leaves either the old
  or the new complete file plus a stray `.tmp` that readers ignore and `ResetSlot` cleans.

## 4. Manifest — `world.exom` (version 4)

| Offset | Size | Type | Field | Notes |
| --- | --- | --- | --- | --- |
| 0 | 4 | `uint32` | `Magic` | `0x574F5845` = `"EXOW"` (bytes `45 58 4F 57`) |
| 4 | 4 | `uint32` | `Version` | 1..4; current = **4** |
| 8 | 4 | `uint32` | `WorldSeed` | must match the requested seed on `Open` |
| 12 | 4 | `int32` | `ChunkCells` | must match on `Open` (1..4096) |
| 16 | 4 | `float` | `VoxelSizeCm` | must match within 0.01 cm on `Open` |
| 20 | 4 | `int32` | `SavedChunkCount` | number of terrain `c_*.exod` files |
| 24 | 4 | `uint32` | `LastSequence` | **v ≥ 2**; highest terrain op sequence seen by the save layer (advisory) |
| 28 | 8 | `int64` | `UnixTimestamp` | **v ≥ 3**; UTC unix seconds of the manifest write |
| 36 | 4 | `int32` | `SavedVegChunkCount` | **v ≥ 4**; number of vegetation `v_*.exov` files |

Sizes: v1 = 24 bytes, v2 = 28 bytes, v3 = 36 bytes, **v4 = 40 bytes**. The v4 layout is byte-for-byte
the v3 layout with one appended field, so a v4 reader reads v3 with `SavedVegChunkCount = 0`, and a
minimal v3-era reader can still read the first 36 bytes if it ignores the trailing field (it would
reject the file size today; the migration below is the supported path). Files larger than 4096 bytes
are rejected.

Manifest count rules (both counters behave identically):

- `SaveChunkOps` / `SaveChunkVegEvents` create: the file is written atomically first, then the matching
  counter is incremented and the manifest is rewritten atomically (40 bytes). Replacing an existing
  file does **not** rewrite the manifest.
- `DeleteChunkOps` / `DeleteChunkVegEvents`: the file is removed, the matching counter is decremented
  (clamped at 0) and the manifest is rewritten. Returns `true` only if a file existed.
- `Open(fresh/reset)` and `ResetSlot` set both counters to 0 and rewrite the manifest.
- `SavedVegChunkCount` is validated on read to be `0..1,000,000`. It is a mirrored counter, not a
  source of truth: if the process crashes between a file write/delete and the manifest rewrite, the
  count can be stale. `ListSavedVegChunks` / `ListSavedChunks` scan the directory and are always exact.
- `SavedChunkCount` (terrain) and `SavedVegChunkCount` (vegetation) are completely separate:
  `GetSavedChunkCount()` still counts only `c_*.exod` files (Stage 1 self-test expects 2 saved terrain
  chunks), `GetSavedVegChunkCount()` counts only `v_*.exov` files. `LastSequence` is terrain-only.

### 4.1 Version history and migration

| Version | Changes |
| --- | --- |
| 1 | Manifest through `SavedChunkCount`; op records without `bCollapse`/`Sequence`. |
| 2 | Manifest gains `LastSequence`; op records gain `bCollapse`. |
| 3 | Manifest gains `UnixTimestamp`; op records gain `Sequence`. |
| 4 (current) | Manifest gains `SavedVegChunkCount`; separate vegetation delta files `v_*.exov` (format v1). Terrain `c_*.exod` files stay at format version 3 — there is no terrain file version 4. |

`CurrentVersion = 4`; `MinSupportedVersion = 1`. `ChunkFileVersion = 3` and `VegFileVersion = 1` are
separate constants because the manifest version no longer equals the terrain file version.

Opening an older save (`Open` with `bResetExisting = false`):

1. `ReadManifest` accepts manifest versions 1..4. Missing v2/v3/v4 fields read as 0. Exact size is
   checked per version (24/28/36/40).
2. Seed, `ChunkCells` and `VoxelSizeCm` are validated against the requested configuration; a mismatch
   fails `Open` (never silently loads a different world).
3. On a match, a v1/v2/v3 manifest is upgraded by rewriting it as v4 (40 bytes):
   `SavedVegChunkCount = 0`, timestamp = rewrite time, terrain counters/`LastSequence` preserved. If
   the write fails, the slot still opens at the old version with a warning. Slots written by the
   original v3 build therefore appear as v4 with zero vegetation files after the first successful
   `Open`.
4. `LoadChunkOps` reads v1/v2/v3 terrain files transparently (as before) and `SaveChunkOps` rewrites
   a chunk as terrain format **3** (`ChunkFileVersion`), so terrain bytes produced by a v4 slot are
   identical to those of a v3 slot.
5. `LoadChunkVegEvents` only knows file format version 1. A v1/v2/v3 slot has no `v_*.exov` files, so
   `ListSavedVegChunks` returns nothing and `SavedVegChunkCount == 0`.
6. Manifests or data files with version 0, unknown version (> 4 for manifest, > 3 for `c_*.exod`,
   > 1 for `v_*.exov`), wrong magic, truncated/oversized/extra bytes or inconsistent coordinates are
   rejected. `Open` fails with a message; `LoadChunkVegEvents` returns `false` and logs at `Verbose`.
   A corrupt manifest is never auto-repaired unless the caller passes `bResetExisting = true`.

## 5. Terrain delta file — `c_<x>_<y>_<z>.exod` (unchanged)

Still header magic `0x44575845` `"EXWD"`, version 1..3 (written as 3), 24-byte header, ops of 34/35/39
bytes, exact layout and validation as documented in `NETWORKING.md` §4.4. Version 4 changed nothing in
this file; the only difference is that the slot manifest may now be 40 bytes instead of 36. All Stage 1
methods (`LoadChunkOps`, `SaveChunkOps`, `DeleteChunkOps`, `ListSavedChunks`, `GetSavedChunkCount`,
`GetLastSequence`) keep their signatures, byte formats and semantics.

## 6. Vegetation delta file — `v_<x>_<y>_<z>.exov` (format version 1)

Files are per owning chunk: chunk coordinate = `FExoVegEvent::ChunkCoord`, i.e. the chunk of the plant's
base position at generation time (a felled tree's `FinalLocation` may lie in a neighbouring chunk; the
event is still stored under the owning chunk). One file per chunk holds every vegetation event that
currently applies to that chunk's plants, in stored replay order (ascending `Sequence` as written by
the manager).

### 6.1 Header (24 bytes)

| Offset | Size | Type | Field | Notes |
| --- | --- | --- | --- | --- |
| 0 | 4 | `uint32` | `Magic` | `0x564F5845` = `"EXOV"` (little-endian bytes `45 58 4F 56`) |
| 4 | 4 | `uint32` | `Version` | `1` (`VegFileVersion`, only supported value) |
| 8 | 4 | `int32` | `X` | chunk X, must match file name and requested `Coord.X` |
| 12 | 4 | `int32` | `Y` | chunk Y |
| 16 | 4 | `int32` | `Z` | chunk Z |
| 20 | 4 | `int32` | `EventCount` | `0..1,000,000` (`MaxVegEventsPerChunk`) |

### 6.2 Event record (70 bytes each, fixed, little-endian)

| Record offset | Size | Type | Field | `FExoVegEvent` member |
| --- | --- | --- | --- | --- |
| 0 | 8 | `uint64` | `Id` | `Id` (stable deterministic plant ID) |
| 8 | 4 | `int32` | `ChunkX` | `ChunkCoord.X` — must equal the file's `X` |
| 12 | 4 | `int32` | `ChunkY` | `ChunkCoord.Y` — must equal the file's `Y` |
| 16 | 4 | `int32` | `ChunkZ` | `ChunkCoord.Z` — must equal the file's `Z` |
| 20 | 4 | `uint32` | `Sequence` | `Sequence` (server `VegSequence`; 0 = unassigned/offline) |
| 24 | 1 | `uint8` | `Type` | `Type` (`EVegEventType`: 1 Damage, 2 Fell, 3 Settled, 4 ShrubRemoved, 5 Unstable, 6–7 reserved) |
| 25 | 1 | `uint8` | `TargetKind` | `TargetKind` (`EVegTargetKind`: 0 Tree, 1 Shrub) |
| 26 | 1 | `uint8` | `Species` | `Species` (`EVegetationSpecies`) |
| 27 | 1 | `uint8` | `Cause` | `Cause` (`EVegRemovalCause`: 0 Chopped, 1 SupportLost, 2 DugOut, 3 Debug) |
| 28 | 1 | `uint8` | `Stage` | `Stage` (Damage visual stage 0..4) |
| 29 | 1 | `uint8` | `Flags` | `Flags` (bit 0 = `Final*` fields valid) |
| 30 | 4 | `float` | `Health` | `Health` |
| 34 | 4 | `float` | `HitHeightCm` | `HitHeightCm` |
| 38 | 4 | `float` | `HitYawDegrees` | `HitYawDegrees` |
| 42 | 4 | `float` | `FallYawDegrees` | `FallYawDegrees` |
| 46 | 4 | `float` | `FinalX` | `FinalLocation.X` |
| 50 | 4 | `float` | `FinalY` | `FinalLocation.Y` |
| 54 | 4 | `float` | `FinalZ` | `FinalLocation.Z` |
| 58 | 4 | `float` | `FinalYawDegrees` | `FinalYawDegrees` |
| 62 | 4 | `float` | `FinalPitchDegrees` | `FinalPitchDegrees` |
| 66 | 4 | `float` | `FinalRollDegrees` | `FinalRollDegrees` |
| **70** | | | **end of record** | |

All fields of `FExoVegEvent` are stored explicitly, in this order. The chunk coordinate is **not**
derived from the file name; it is stored per event and must match both the header and the requested
coordinate (a mismatch rejects the file / the save). Total file size = `24 + 70 * EventCount` bytes;
maximum accepted size `MaxVegFileBytes = 24 + 1,000,000 * 70 = 70,000,024` bytes (larger files are
rejected before reading).

### 6.3 Validation

On **read** (`LoadChunkVegEvents`) a file is rejected — returns `false`, `OutEvents` stays empty, one
`LogExoSave` `Verbose` line, no shared state touched — when:

- the file does not exist (silent `false`, normal case);
- size on disk is `< 24`, `> MaxVegFileBytes`, or (after reading) differs from `24 + 70 * EventCount`;
- magic ≠ `0x564F5845`, version ≠ 1;
- header coordinate ≠ requested `Coord`, or `EventCount` is outside `0..1,000,000`;
- any event's stored chunk coordinate ≠ `Coord`;
- any float field (`Health`, `HitHeightCm`, `HitYawDegrees`, `FallYawDegrees`, `FinalX/Y/Z`,
  `FinalYaw/Pitch/RollDegrees`) is NaN or infinite.

Enum-like bytes (`Type`, `TargetKind`, `Species`, `Cause`, `Stage`, `Flags`) are **not** range
validated by persistence: they are stored and returned verbatim so future event types and flag bits
(e.g. Stage 4 `LogCreated`/`TreeDestroyed`) can round-trip through an unchanged file format. Readers
that interpret events ignore unknown types.

On **write** (`SaveChunkVegEvents`), the same checks run before any byte reaches the disk: count
≤ 1,000,000, every `Event.ChunkCoord == Coord`, every float finite. A rejected write returns `false`,
sets `LastError`, logs one `Error`, and leaves any existing file untouched.

Empty `Events` list = delete the file (`DeleteChunkVegEvents`); if no file exists it is a no-op that
returns `true`. A zero-event v1 file is accepted by the reader and returns an empty array. A file is
never written when a chunk has zero events.

## 7. Replay: reconstructing vegetation state

Loading a chunk reproduces the world as follows:

1. Generate the chunk's terrain from `WorldSeed` and replay `c_<x>_<y>_<z>.exod` ops (Stage 1).
2. Generate the chunk's deterministic vegetation list from `WorldSeed` + chunk coordinate: every tree
   starts `Standing` with its species max health, every shrub present.
3. Apply that chunk's `v_<x>_<y>_<z>.exov` events **in stored order** (equivalently global ascending
   `Sequence`; the manager's server rebuild sorts all events across files by `Sequence`). Terrain must
   be replayed first because support evaluation and settled transforms depend on the edited relief.
4. Apply the same global log to the live runtime as baseline modifications with
   `UVegetationSubsystem::ApplyBaselineVegEvent` (no live effects, no fall animation, no sound).

Semantics of a single event when replayed onto a plant's baseline state:

| `Type` | Fields used | Effect on the reconstructed plant state |
| --- | --- | --- |
| `Damage` (1) | `Health`, `Stage`, `HitHeightCm`, `HitYawDegrees`, `Species` | Standing tree: remaining health = `Health`, visual damage stage = `Stage`, last chop position on trunk = (`HitHeightCm`, `HitYawDegrees`). State is Damaged (while health > 0); HISM instance stays visible (or is swapped for a damaged look). |
| `Unstable` (5) | `Species`, `Cause` | Standing tree remains standing; records the "support weakened" hint (`bUnstable`) used by debug/visuals. Superseded by any later `Fell`/`Settled`. Advisory only. |
| `Fell` (2) | `FallYawDegrees`, `Cause`, `Species`; `Health` = 0 | Tree starts falling: leaves the standing HISM set, becomes a simulated / posed felled tree around its base with fall direction `FallYawDegrees`, cause `Chopped` or `SupportLost`. Health is 0. |
| `Settled` (3) | `Flags` bit 0 + `FinalLocation`, `FinalYawDegrees`, `FinalPitchDegrees`, `FinalRollDegrees` | Felled tree reaches its final rest transform. State becomes Felled with `HasFinalTransform()` true; the tree stays in the world as an actor with collision at the recorded transform. Without `Flags` bit 0 the event is treated as "fell without final transform" and ignored for transforms. |
| `ShrubRemoved` (4) | `Cause`, `Species` | Shrub is removed: hidden from the shrub HISM set, state Removed. |
| `LogCreated` (6), `TreeDestroyed` (7) | reserved | Never emitted in Stage 2. Stored/loaded verbatim; a v1 reader passes them to the subsystem, which is expected to ignore event types it does not implement. |

Rules that follow from the event model:

- **Per plant, the last event wins for the fields it carries.** `Damage` events are cumulative only
  through their stored `Health`/`Stage` (the latest Damage carries the current health); replay is
  idempotent and order-dependent only through the stored list order.
- **`Fell` then `Settled`.** A tree felled during play normally produces `Fell`, then, when the fall
  finishes (server simulation), `Settled` with the rest transform. A save taken while a tree is still
  falling contains `Fell` without `Settled`: on reload the tree is felled/falling at its base with
  `FallYawDegrees`; the owning subsystem is expected to settle it deterministically (or keep it in the
  resting pose derived from `FallYawDegrees`) rather than leaving it floating. `Settled` always arrives
  after its `Fell` in `VegEventLog` order and therefore after it in the replayed file(s).
- **`ShrubRemoved` is terminal** for a shrub; no later event for the same ID is expected.
- **Events are never edited or deleted individually.** A chunk's file is rewritten with the full
  current list for that chunk (`LoadChunkVegEvents` + append + `SaveChunkVegEvents`), and only when a
  new event's `Sequence` exceeds the max already on disk.
- **Global order.** `AExoWorldManager::RebuildVegLogFromSave` loads every listed `v_*.exov`, dedupes by
  `Sequence` (`Sequence > 0` only), sorts ascending, sets `VegSequence = max(Sequence)` so new events
  continue above the persisted history, and replays the sorted log through
  `ApplyBaselineVegEvent`. A sequence number is never reused within a slot.
- **Durability window.** Events are persisted on the autosave tick (same `AutoSaveIntervalSeconds`,
  default 20 s, as terrain), on manual save (`F5` / `ExoSave` → `SaveNow`), and in `EndPlay`. A hard
  crash can lose up to one autosave interval of vegetation edits (and of terrain edits); the files
  themselves are never left half-written (atomic replace).

## 8. Integration call sites

### 8.1 `AExoWorldManager` (integrator-owned; current implementation in `World/ExoWorldManager.cpp`)

| Function | Persistence interaction |
| --- | --- |
| `InitializeAuthoritative` → `RebuildVegLogFromSave` | After `UExoChunkSubsystem::InitializeWorld` opened the slot and `RebuildServerOpLogFromSave` rebuilt terrain: `Persistence->ListSavedVegChunks(Coords)` → `LoadChunkVegEvents(Coord, Events)` per coord → dedupe by `Sequence`, sort → `VegSequence = MaxSeq` → `ApplyBaselineVegEvent` per event. Clears `VegEventLog`, `VegOverlayByChunk`, `DirtyVegKeys` first. |
| `SubmitVegetationEvents(TArray<FExoVegEvent>&)` | Server/standalone only. Assigns `Ev.Sequence = ++VegSequence` when 0, appends to `VegEventLog` (replication source), adds to `VegOverlayByChunk[FExoChunkKey::Pack(Ev.ChunkCoord)]` and `DirtyVegKeys`. Emitted by `UVegetationSubsystem` for axe hits, support loss (`Unstable`, `Fell(SupportLost)`, `ShrubRemoved(DugOut)` / `DugOut`), fall settlement (`Settled`) and debug felling. |
| `SaveVegDirty_Internal` / `SaveVegDirty()` | For each dirty key: unpack `Coord`; `LoadChunkVegEvents(Coord, Existing)`; append overlay events whose `Sequence` is greater than the max already on disk; `SaveChunkVegEvents(Coord, Existing)`; clear the dirty key on success. Called from `Tick` autosave when `DirtyVegKeys.Num() > 0`, from `SaveNow` (F5 / `ExoSave`), from `RegenerateWorld`/reset paths and from `EndPlay`. |
| `AuthoritativeAxeHit` / `HandleVegSyncRequest` / `ApplyClientVegBatch` | No direct persistence; confirmed events reach persistence only through `SubmitVegetationEvents`. Clients never open the save slot (`InitializeAsClient` does not touch `Persistence`). |
| `RegenerateWorld` / `Open(..., bResetExisting)` | A reset/regeneration wipes the slot (terrain + vegetation files and both counters). |
| `GetServerVegSequence()` / `GetVegLogCount()` | Diagnostics/HUD over the in-memory `VegSequence` and `VegEventLog`. |

### 8.2 `UVegetationSubsystem` hooks (Vegetation/, not owned by this module)

- **Emitting (authority):** `AuthoritativeAxeHit` and `OnTerrainEditedAuthoritative` produce
  `FExoVegEvent`s and hand them to `AExoWorldManager::SubmitVegetationEvents`; fall completion
  (`HandleFallSettled`) produces the `Settled` event with `SetFinalTransform(...)` (which sets
  `Flags` bit 0). The manager assigns sequences and persists them.
- **Baseline replay:** `ApplyBaselineVegEvent(const FExoVegEvent&)` on the server (and, once
  snapshots/baselines are replicated in a later stage, on clients) records the event into the plant's
  `FPlantMod` without sound/particles/fall animation. It must accept events for plants whose chunk has
  not been generated yet (the mod is keyed by plant ID; chunk data arrives later from the background
  job).
- **Client apply:** `ApplyClientVegEvents(const TArray<FExoVegEvent>&)` applies live/backlog events
  received from the network. It never reads or writes save files.

### 8.3 Persistence API summary (all Stage 1 signatures kept)

```cpp
// Unchanged Stage 1 API (semantics and file formats unchanged):
bool Open(const FString& InRootDir, const FString& InSlotName, uint32 WorldSeed,
          int32 InChunkCells, float InVoxelSizeCm, bool bResetExisting, FString* OutError = nullptr);
void Close();
bool IsOpen() const;
bool ResetSlot(FString* OutError = nullptr);
const FString& GetSlotDir() const;
uint32 GetStoredSeed() const;
uint32 GetStoredVersion() const;            // now 4 after Open of any v1..v4 slot
FString GetLastError() const;
int32 GetSavedChunkCount() const;           // terrain c_*.exod files only
uint32 GetLastSequence() const;             // terrain op sequence hint only
bool LoadChunkOps(const FIntVector& Coord, TArray<FExoDigOp>& OutOps) const;
bool SaveChunkOps(const FIntVector& Coord, const TArray<FExoDigOp>& Ops);
bool DeleteChunkOps(const FIntVector& Coord);
void ListSavedChunks(TArray<FIntVector>& OutCoords) const;
static FString MakeDefaultRootDir();

// New in Stage 2 (save format 4):
bool LoadChunkVegEvents(const FIntVector& Coord, TArray<FExoVegEvent>& OutEvents) const;   // thread-safe
bool SaveChunkVegEvents(const FIntVector& Coord, const TArray<FExoVegEvent>& Events);
bool DeleteChunkVegEvents(const FIntVector& Coord);
void ListSavedVegChunks(TArray<FIntVector>& OutCoords) const;                              // thread-safe
int32 GetSavedVegChunkCount() const;                                                       // v_*.exov files only

// New constants:
static constexpr uint32 VegFileMagic = 0x564F5845; // "EXOV"
static constexpr uint32 CurrentVersion = 4;        // manifest
static constexpr uint32 ChunkFileVersion = 3;      // terrain c_*.exod format (unchanged)
static constexpr uint32 VegFileVersion = 1;        // vegetation v_*.exov format
static constexpr int32 ManifestBytesV4 = 40;
static constexpr int32 VegHeaderBytes = 24;
static constexpr int32 VegEventBytesV1 = 70;
static constexpr int32 MaxVegEventsPerChunk = 1000000;
static constexpr int64 MaxVegFileBytes = 24 + 1000000LL * 70; // 70,000,024
```

Behaviour details of the new methods:

- `LoadChunkVegEvents`: `OutEvents` is always reset first. Missing file → `false`, no log. Open slot
  not required beyond `IsOpen()`. Corrupt/unsupported/oversized file → `false`, `OutEvents` empty, one
  `Verbose` log line. Valid file → `true` + events in stored order. `const`; uses only locals
  (`OutEvents`, a local byte buffer, the immutable `SlotDir` string), so it is safe to call from worker
  threads while the slot stays open — same threading contract as `LoadChunkOps`.
- `SaveChunkVegEvents`: requires an open slot; validates count/coords/finiteness before writing; empty
  list deletes the file; writes format v1 atomically; increments `SavedVegChunkCount` and rewrites the
  manifest only when a new file is created; updates `VegSaveCounter` (diagnostics); resets `LastError`
  on success, sets it and logs `Error` on failure. Like `SaveChunkOps`, it mutates object state and
  must be serialized by the caller (game thread / single save worker).
- `DeleteChunkVegEvents`: requires an open slot; returns `false` if no file existed; removes the file,
  decrements the counter, rewrites the manifest. Used by "clear this chunk's vegetation deltas" and
  internally by `SaveChunkVegEvents(Coord, {})`.
- `ListSavedVegChunks`: scans only `v_*.exov` names, strict canonical integer parse, rejects `.tmp`
  and malformed names, returns coordinates sorted by X, then Y, then Z. `const`, thread-safe.
- `GetSavedVegChunkCount`: returns the manifest-mirrored vegetation file count (0 for v1–v3 slots
  before migration and for slots with no vegetation edits).

Threading summary: `LoadChunkOps`, `LoadChunkVegEvents`, `ListSavedChunks`, `ListSavedVegChunks` and
the getters are `const`/local-only and safe concurrently while the slot stays open. `Open`, `Close`,
`ResetSlot`, `SaveChunkOps`, `DeleteChunkOps`, `SaveChunkVegEvents`, `DeleteChunkVegEvents` mutate
object fields (both manifest counters) and must be serialized by the caller. Temp file names are fixed
(`*.tmp`), so never run two writers on the same slot concurrently.

## 9. Performance

- **Size:** 70 bytes per event + 24-byte header. One axe hit emits one `Damage` event for most hits
  and `Fell` (+ later `Settled`) at the end: roughly 70–140 bytes per hit, ~200 bytes per felled tree
  spread over its owning chunk. A chunk with 20 modified trees (one `Damage` + `Fell` + `Settled`
  each) is `24 + 60 * 70 = 4,224 bytes ≈ 4.1 KB`. Event logs are tiny compared with terrain `c_*.exod`
  files and 32 m chunk geometry.
- **Write cost:** one `LoadChunkVegEvents` + one atomic tmp+move per dirty vegetation chunk, only on
  the autosave/manual-save cadence; the 40-byte manifest is rewritten only when a chunk's vegetation
  file appears or disappears. No per-event writes.
- **Read cost:** one file read per listed chunk on server start (`ListSavedVegChunks` is a single
  directory scan with a strict name parse). Loading is O(total persisted vegetation events).
- **Replay cost:** applying one event is a map lookup by plant ID plus a struct update (no geometry,
  no HISM rebuild until the chunk's spawn data arrives — the subsystem applies pending mods when it
  builds chunk visuals).
- **Memory in the manager:** `VegEventLog` holds every event since slot creation (same unresolved
  growth model as the terrain `OpLog`; see §10 and `VEGETATION_NETWORKING.md` for compaction plans).

## 10. Limitations and known constraints

1. **No log compaction/snapshot yet.** Every `Damage` event is persisted for the lifetime of the slot,
   including superseded hits on the same tree. Files and the replicated backlog grow with activity, not
   with the number of modified plants. Planned: fold superseded per-plant `Damage` events into a
   periodic compacted baseline file (`v_*.exov` format v2 or a `b_*.exov` baseline) with a
   `BaselineSequence` starting frontier, and drop the folded events.
2. **No checksum/CRC.** Corruption detection is structural: magic, version, exact size, coordinate
   consistency, finite floats. Bit flips that keep the file structurally valid are not detected.
3. **Enum bytes are not validated** (see §6.3). A structurally valid file containing an unknown
   `Type`/`Cause`/`Stage` is loaded and passed through; the replay layer must ignore unknown event
   types. This is deliberate forward-compatibility for Stage 4 events.
4. **Counter drift on crash.** `SavedVegChunkCount` / `SavedChunkCount` are mirrored in the manifest
   after the file write/delete; a crash in between leaves a stale count until the next create/delete
   or reopen (readers use the manifest; `ListSavedVegChunks` / `ListSavedChunks` are always exact).
5. **No cross-file transactions.** Each chunk file and the manifest are atomic individually; a save
   that touches several chunks is not atomic as a group. Replay is idempotent and order is defined by
   `Sequence`, so a partially completed save still replays consistently.
6. **Float32 storage.** `FinalLocation` and all floats are stored as IEEE-754 float32; positions are
   accurate to well under a millimetre at world scale, far below the 1 cm precision used by
   `FVector_NetQuantize` on the wire. `Sequence` is `uint32`; wraparound is not handled (same as
   terrain ops).
7. **`Unstable` is advisory.** It restores a debug/visual hint only; whether a standing tree with
   `Unstable` is shown as unstable after reload is up to the vegetation subsystem (support is not
   re-simulated from terrain at load time).
8. **Owner-chunk only.** A felled tree whose rest position crosses into another chunk is still stored
   under its base/owning chunk. Persistence does not split or duplicate events across chunks.
9. **No per-slot concurrency.** Saving is synchronous on the game thread (autosave/manual save); an
   async save worker or dirty batching at a higher rate is a later optimization.
10. **Compatibility with pre-v4 slots.** A v3 slot upgraded by `Open` gets `SavedVegChunkCount = 0`
    and a v4 manifest; its terrain files remain byte-identical to v3 and are read unchanged. There is
    no down-conversion: a slot written by this build (40-byte manifest) is rejected by the old v3
    reader until its manifest is replaced.
