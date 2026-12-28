# ExoWorld Networking & Persistence Architecture

Stage 1 design reference for multiplayer world edits, late-join sync, and the on-disk delta save format.

Modules covered by this document:

| File | Role | Status |
| --- | --- | --- |
| `Source/ExoWorld/Networking/ExoNetTypes.h` | `FExoDeltaBatch`, `FExoWorldSyncInfo` RPC payloads | exists (unchanged) |
| `Source/ExoWorld/Networking/ExoDeltaBatcher.h/.cpp` | Splits op lists into bounded reliable RPC batches, per-viewer relevancy filter, byte estimate | implemented |
| `Source/ExoWorld/Networking/ExoNetSyncTracker.h` | Header-only client-side dedupe / gap detection / resync flag | implemented |
| `Source/ExoWorld/Persistence/ExoWorldPersistence.h/.cpp` | Versioned, atomic, per-chunk delta save | implemented |
| `AExoWorldManager`, `AExoPlayerController`, `UExoChunkSubsystem` | Authority, sequencing, cursor-based batch flush, RPCs, chunk regeneration | implemented by integrator (`World/`, `Character/`); sections 2–3 describe the integrated Stage 1 behavior |

**Core rule:** the server owns the truth (the ordered log of `FExoDigOp`). Clients never send results, only
*intent*. Geometry is never replicated: every machine generates the base world locally from the shared
`Seed` and replays the same ops, so the network carries only small op records (tens of bytes each).

---

## 1. Authority model

- **Server-authoritative edits.** Only the server assigns `FExoDigOp::Sequence`, decides whether an edit is
  valid, mutates the authoritative world, persists it, and broadcasts the *confirmed* op.
- **Client sends intent, not a result.** A client that digs sends an `FExoDigOp` describing the tool use it
  wants (shape, profile, aim) with `Sequence = 0`. It does not choose the final radius/volume, does not
  compute world state, and does not tell the server which chunks changed. In Stage 1 the client applies
  **no optimistic world edit**; the edit appears when the server's confirmed op comes back (sub-100 ms on a
  LAN / RadminVPN link, which is acceptable for a co-op mining game). Cosmetic feedback (tool animation,
  sound, particles) can play locally immediately.
- **Server validation.** Before accepting an intent the server checks finite values, profile whitelist,
  rate limit, reach distance from the pawn, and clamps radius/length to server-side limits; it assigns the
  sequence, the cosmetic seed and `bCollapse = false`. (Recomputing radius/length from the player's tool
  stats is planned; Stage 1 clamps within global limits.) Rejected intents are dropped.
- **Confirmed ops are batched and replicated reliably** (`FExoDeltaBatch`) at a fixed cadence of about
  **20 Hz** (0.05 s). Stage 1 sends every confirmed op to every syncing/caught-up client; per-viewer
  relevancy (`FilterRelevantOps`) is the scaling step for 64 players.
- **Client regenerates locally.** `UExoChunkSubsystem` already owns deterministic generation and meshing.
  Replaying an op = the same SDF carve the server did; the chunk is remeshed from the local SDF grid.
  No chunk mesh, SDF buffer or voxel data is ever transmitted in Stage 1.
- **Persistence is server-side only.** `FExoWorldPersistence` writes the confirmed op log to disk as
  per-chunk delta files (`c_x_y_z.exod`). Clients do not write save files in networked play; a standalone /
  listen-server host is the server and saves exactly like a dedicated server.

```
Client (intent)                      Server (authority)                         Clients
AExoPlayerController                 AExoWorldManager                           AExoPlayerController
Server_RequestDig(Op)  ──────────►   validate → Sequence=++ServerSequence → apply to world
                                     append to OpLog; record ops on touched chunks (dirty)
                                     flush dirty chunks (autosave, atomic) ─►  WorldSaves/<Slot>/c_x_y_z.exod
                                     20 Hz flush: per player, slice OpLog from cursor,
                                            FExoDeltaBatcher::BuildBatches
Client_ReceiveDeltaBatch(Batch) ◄──  reliable RPC to each non-local player     FExoNetSyncTracker::AcceptBatch
apply new ops to local chunks                                                   UExoChunkSubsystem remesh
```

---

## 2. Components and contracts

### 2.1 `AExoPlayerController` (RPC surface, owned by integrator)

All gameplay RPCs are **reliable**; dig requests and batches are small enough that reliability + ordering
on the actor's control channel is the simplest correct transport for Stage 1.

| RPC | Direction | Payload | Purpose |
| --- | --- | --- | --- |
| `Server_RequestDig(FExoDigOp Request)` | client → server | Intent op. `Sequence` ignored (server sets it); `Center`, `Axis`, `Profile` from aim; radius/length are hints clamped/recomputed from the tool. | Ask the server to perform a dig / tool use. |
| `Server_RequestWorldSync(uint32 ClientLastSequence)` | client → server | Client's highest contiguous applied sequence (0 for a fresh client). | Ask for every op after `ClientLastSequence` plus the `FExoWorldSyncInfo` summary. Also used to recover from a detected gap. |
| `Client_ReceiveSyncInfo(FExoWorldSyncInfo Info)` | server → client | `WorldSeed`, `LatestSequence`, `TotalOps`, `bDeltaLogTruncated`. | Summary sent once the backlog has been flushed (or immediately when there is nothing to send). |
| `Client_ReceiveDeltaBatch(FExoDeltaBatch Batch)` | server → client | 1..22 confirmed ops plus sequencing/batch metadata. | Both live batches (`bSyncBatch = false`) and backlog/sync batches (`bSyncBatch = true`). |

All four RPCs are `Reliable`; the `Server_*` ones are `WithValidation` and also validate inside the
implementation. `Client_ReceiveDeltaBatch` must tolerate duplicate, stale, wrong-seed and empty batches
(the tracker does).

### 2.2 `AExoWorldManager` (replicated actor, owned by integrator)

Stage 1 implementation lives in `World/ExoWorldManager.h/.cpp`. Authoritative state (server):

- `WorldSeed`, `ChunkCells`, `VoxelSizeCm` (from `UExoWorldSettings` / `UExoChunkSubsystem`),
  `ChunkExtentCm = ChunkCells * VoxelSizeCm`.
- `ServerSequence` / `NextSequence`: highest assigned op sequence, monotonic, never 0. Seeded from the
  highest nonzero sequence loaded from disk (`RebuildServerOpLogFromSave`).
- `OpLog`: `TArray<FExoDigOp>` in ascending `Sequence` order (the single source for late-join backlog and
  live replication). The per-chunk op lists kept by `UExoChunkSubsystem` are what get persisted.
- Save state: `FExoWorldPersistence Persistence` owned by `UExoChunkSubsystem`; dirty chunk keys are
  flushed by `UExoChunkSubsystem::FlushDirtyChunks()` on a timer (`AutoSaveIntervalSeconds`) and on
  `SaveNow()` / `EndPlay`.
- Replication state: `PlayerNetStates` (`NextOpIndexToSend`, `bSyncRequested`, `bSyncInfoSent`,
  `LastSendTime` per controller), `NetFlushInterval = 0.05` (20 Hz), `MaxOpsPerNetBatch = 24`,
  `MaxBatchesPerFlushPerPlayer = 2`, and `bLoggedTruncated` (op-log cap flag reported in
  `FExoWorldSyncInfo::bDeltaLogTruncated`).
- Client world identity is replicated as `ReplicatedSeed` + `ReplicatedSlot`
  (`DOREPLIFETIME`, `OnRep_ReplicatedWorld`): a client initializes its local deterministic world from
  the server seed and never opens the save slot. `Batch.WorldSeed` is checked against the local seed
  before applying; a mismatch drops the batch (the tracker rejects mismatches and flags `NeedsResync`).

### 2.3 `UExoChunkSubsystem` (owned by integrator)

- Generates chunk SDF data deterministically from `(WorldSeed, Coord, ChunkCells, VoxelSizeCm)`.
- On load (server): `CollectOpsForChunk(Coord)` combines `FExoWorldPersistence::LoadChunkOps(Coord, Ops)`
  with the in-memory `OverlayOps` for that chunk, and the generation job replays them before the first
  mesh build, so loaded chunks match the saved world.
- On confirmed op (`ApplyDigOp` / `ApplyRemoteBatch`): the SDF carve is applied to every loaded chunk whose
  bounds (plus ghost padding) the dig overlaps, the op is appended to the per-chunk overlay list
  (`RecordOverlayOp`) of every chunk it touches, and touched chunks are remeshed under the subsystem's
  per-frame budget. On the authority, touched chunks become dirty (`DirtyOpKeys`).
- **Persistence granularity:** an op is stored in the delta file of *every* chunk it touches (usually 1,
  more for digs near chunk borders or large collapse ops). `FlushDirtyChunks()` reloads the existing file
  with `LoadChunkOps`, appends ops whose `Sequence` is new (or 0), and rewrites the file with
  `SaveChunkOps`. On server restart `AExoWorldManager::RebuildServerOpLogFromSave()` loads all chunk files,
  dedupes by `Sequence` and sorts, restoring the global `OpLog`.
- **Relevancy granularity:** `FExoDeltaBatcher::FilterRelevantOps` assigns an op to the chunk containing
  its center (`floor(Center / ChunkExtentCm)`). Because a carve can reach into neighbouring chunks, an
  interest-managed server should give the relevancy radius one chunk of margin beyond the maximum dig
  reach, or filter by the op's carve bounds.

### 2.4 `FExoDeltaBatcher` (implemented)

Constants (in `ExoDeltaBatcher.cpp`): 64 ops hard cap, 1100-byte per-batch budget, 24-byte header
allowance, 48-byte conservative per-op estimate. A serialized `FExoDigOp` is roughly 36–44 bytes
(`FVector_NetQuantize` center, `FVector_NetQuantizeNormal` axis, two floats, profile/seed/collapse,
sequence), so the budget is deliberately conservative.

- `BuildBatches(Ops, WorldSeed, bSyncBatch, MaxOpsPerBatch, OutBatches)`
  - `OutBatches` is reset. Empty input returns no batches (never an empty batch).
  - Effective ops per batch = `min(clamp(MaxOpsPerBatch, 1, 64), 22)` where `22 = (1100 - 24) / 48`.
    With the default request of 32 ops this yields 22 ops / 1080 estimated bytes per batch.
  - Splits into **consecutive** slices, preserving op order and op `Sequence` values.
  - Each batch gets `WorldSeed`, `bSyncBatch`, zero-based `BatchIndex`, `BatchCount`, and
    `FirstSequence` / `LastSequence` taken from the first / last op's `Sequence`. If an op's `Sequence` is
    0 (unassigned), its batch index is used for that field instead.
- `FilterRelevantOps(Ops, ViewerChunk, RelevancyRadiusChunks, ChunkExtentCm, OutOps)`
  - Keeps ops whose center chunk is within exact **Chebyshev** distance `<= RelevancyRadiusChunks` of
    `ViewerChunk` (negative radius treated as 0; `ChunkExtentCm <= 0` falls back to
    `32 * 100 = 3200 cm`). Negative coordinates round down (`floor`), so the chunk grid is continuous.
  - Order preserved. No padding is added.
- `EstimateBatchBytes(Batch)` = `24 + 48 * Batch.Ops.Num()`.

The **server must assign nonzero `Sequence` values to confirmed ops**; the zero-sequence fallback exists
only for offline/local use and is not deduplicable (see tracker).

### 2.5 `FExoNetSyncTracker` (implemented, `Networking/ExoNetSyncTracker.h`)

Header-only, no UE networking calls, plain value type (no globals, no locks; use on one thread).

| Member | Meaning |
| --- | --- |
| `static constexpr uint32 WindowBits = 256` | Number of sequences above the frontier tracked individually. |
| `Reset()` | Clears everything; the seed is adopted from the first accepted batch. |
| `Reset(uint32 InWorldSeed, uint32 InitialFrontier = 0)` | Clears everything, pins the seed, sets the contiguous frontier (0 for a fresh world; snapshot `LatestSequence` once snapshots exist). |
| `bool AcceptBatch(const FExoDeltaBatch& Batch, TArray<FExoDigOp>& OutNewOps)` | Resets `OutNewOps`, fills it with the batch's ops not applied before (batch order). Returns `OutNewOps.Num() > 0`. Empty batch → `false`, no change. Seed mismatch → `false`, sets `NeedsResync`. A sequence gap → ops are still returned as new and `NeedsResync` is set. |
| `bool HasWorldSeed()`, `uint32 GetWorldSeed()` | Whether a seed is pinned and which one. |
| `uint32 GetLastAppliedSequence()` | Contiguous frontier: every sequenced op `<=` it has been applied. |
| `uint32 GetLatestSeenSequence()` | Highest op sequence ever accepted. |
| `bool NeedsResync()` | Sticky flag: gap, 256-window overflow, seed mismatch, or explicit `RequestResync()`. |
| `void RequestResync()` / `void ClearNeedsResync()` | Owner-driven set/clear (e.g. set on `bDeltaLogTruncated`, clear when sync is complete and no gap remains). |
| `bool HasPendingGap()` | `LatestSeenSequence > LastAppliedSequence`. |
| `uint32 GetOldestMissingSequence()` | `LastAppliedSequence + 1` while a gap is pending, else 0. |
| `int32 CountBufferedSequences()` | Accepted-but-not-yet-contiguous sequences currently held in the window. |
| `bool IsSequenceApplied(uint32 Sequence)` | Dedupe query (`<= frontier` or set in window; 0 is never "applied"). |

Semantics in detail:

- Ops are deduped by their own `FExoDigOp::Sequence`. Ops with `Sequence == 0` are treated as unsequenced:
  always returned as new, never tracked, never advance the frontier.
- Out-of-order delivery inside the 256-sequence window is supported: an op above the frontier is remembered
  in a 64×4 bit window; when the missing sequence(s) arrive, the frontier slides forward over everything
  contiguous.
- Receiving an op with `Sequence != LastAppliedSequence + 1` sets `NeedsResync`. This includes a late
  joiner receiving live batches before its backlog has arrived; the flag is cleared by the manager once
  the sync completes (`HasPendingGap() == false`).
- Sequences more than 256 above the frontier are applied (returned in `OutNewOps`) but cannot be remembered;
  `NeedsResync` stays set. A resync (full backlog replay) is the recovery path.

Typical client-side use:

```cpp
FExoNetSyncTracker Tracker;

// On client world (re)initialisation from the replicated seed:
Tracker.Reset(ObservedWorldSeed, /*InitialFrontier*/ 0);

// on Client_ReceiveDeltaBatch(Batch)  (the Stage 1 PlayerController path):
TArray<FExoDigOp> NewOps;
if (Batch.WorldSeed == ObservedWorldSeed && Tracker.AcceptBatch(Batch, NewOps))
{
    for (const FExoDigOp& Op : NewOps) { WorldManager->ApplyClientBatch(/* filtered ops */); }
}
// Recovery when a gap is detected (NeedsResync) or the server reports truncation:
if (Tracker.NeedsResync() && !bSyncRequested)
{
    RequestWorldSync(Tracker.GetLastAppliedSequence()); // Server_RequestWorldSync; single outstanding request
}

// on Client_ReceiveSyncInfo(Info):
if (Info.WorldSeed != ObservedWorldSeed) { /* re-init client world from Info.WorldSeed, Reset tracker */ }
if (Info.bDeltaLogTruncated)              { Tracker.RequestResync(); /* history was truncated: needs a full baseline */ }
// Sync is complete when every op up to Info.LatestSequence has been applied contiguously:
if (Tracker.GetLastAppliedSequence() >= Info.LatestSequence && !Tracker.HasPendingGap())
{
    Tracker.ClearNeedsResync();
}
```

In Stage 1 the server sends a player's backlog and subsequent live ops as one strictly ordered stream
(single `NextOpIndexToSend` cursor, `Client_ReceiveSyncInfo` last), so a normal late join never opens a
gap. `NeedsResync` then only reflects genuinely missing history (e.g. a future truncated op log) or a
sequence jump that requires asking for a sync from the gap.

---

## 3. End-to-end flows

### 3.1 World start (standalone / listen host / dedicated server)

1. Resolve config: `WorldSeed` (URL `?Seed=`), `Slot`, `bResetExisting`, `ChunkCells` (default 32),
   `VoxelSizeCm` (default 100). `ChunkExtentCm = ChunkCells * VoxelSizeCm` (default 3200 cm).
2. `FExoWorldPersistence::Open(MakeDefaultRootDir(), Slot, Seed, ChunkCells, VoxelSizeCm, bReset, &Err)`.
   - Fresh slot → manifest written. Existing slot → manifest validated; seed/chunk config mismatch is an
     error (never silently load a different world). `bReset = true` wipes the slot and starts fresh.
3. `ListSavedChunks(Coords)` → for each coord `LoadChunkOps(Coord, Ops)`. Because an op is saved in every
   chunk it touches, the same op can appear in several files: dedupe by `Op.Sequence` (ignore `Sequence == 0`
   entries from pre-v3 files) and sort ascending to rebuild `OpLog` (as
   `AExoWorldManager::RebuildServerOpLogFromSave` does).
4. `NextSequence = max(1, highest loaded op.Sequence + 1)` (use `uint64` math so 0xFFFFFFFF only wraps on
   purpose).
5. `UExoChunkSubsystem` generates base chunks from seed and replays the loaded ops before the first mesh.
6. Server begins ticking its 20 Hz replication flush timer.

Server-side dig (from a local or remote player):

1. `Server_RequestDig(Intent)` → controller resolves the player's pawn, tool and aim; validates (section 5).
2. Build the authoritative `FExoDigOp Confirmed`: server-computed shape values, `Sequence = NextSequence++`,
   random `Seed` byte (cosmetic fragments), `bCollapse = false`.
3. `ChunkSubsystem->ApplyDigOp(Confirmed)` carves the SDF of every touched chunk and records the op in
   each touched chunk's overlay list (dirty on the authority). If the dig changed nothing, the op is
   discarded. Then the stability solver may produce collapse ops: each becomes another confirmed op
   (`bCollapse = true`, sphere profile, own sequence) that is applied and appended to `OpLog`.
4. Append each confirmed op to `OpLog` (ascending `Sequence`). `UExoChunkSubsystem` keeps the per-chunk
   overlay lists and dirty keys (`DirtyOpKeys`).
5. Persist: `UExoChunkSubsystem::FlushDirtyChunks()` calls `LoadChunkOps` + `SaveChunkOps(Coord, Ops)` for
   each dirty chunk (atomic per-chunk write). `AExoWorldManager::Tick` runs it on the autosave timer
   (`AutoSaveIntervalSeconds`, default 20 s; clamped to at least 2 s, only when chunks are dirty); the
   player controller / manager also call it for manual save (F5 / `ExoSave`) and `EndPlay`. A chunk whose
   op list becomes empty is saved with an empty array → file deleted. (Per-op immediate flushing is safe
   too; writes are atomic.)
6. Replication needs no separate queue in Stage 1: `OpLog` is the pending queue and each player's
   `NextOpIndexToSend` cursor marks what it has already been sent.

### 3.2 Replication flush (~20 Hz, Stage 1 as integrated)

`AExoWorldManager::Tick` calls `FlushNetQueues()` every `NetFlushInterval = 0.05 s` when not standalone.
For each player with `bSyncRequested == true` (non-local controllers only; the host applies its own digs
directly):

1. While `NextOpIndexToSend < OpLog.Num()` and fewer than `MaxBatchesPerFlushPerPlayer = 2` batches were
   sent this flush:
   - take the next `Min(MaxOpsPerNetBatch = 24, remaining)` ops as `Subset`,
   - `FExoDeltaBatcher::BuildBatches(Subset, WorldSeed, bSync, MaxOpsPerNetBatch, Built)` where
     `bSync = !bSyncInfoSent` (backlog batches are flagged sync, later live batches are not). Because of
     the byte budget, a 24-op subset becomes two batches (22 + 2 ops), so one loop iteration can consume
     the whole 2-batch allowance,
   - send every batch in `Built` via `Client_ReceiveDeltaBatch` (in order),
   - advance `NextOpIndexToSend += Subset.Num()`.
   `BatchIndex`/`BatchCount` describe the batches produced by one `BuildBatches` call (i.e. one subset),
   not the whole backlog.
2. When `NextOpIndexToSend >= OpLog.Num()` and `bSyncInfoSent` is still false, send
   `Client_ReceiveSyncInfo { WorldSeed, LatestSequence = ServerSequence, TotalOps = OpLog.Num(),
   bDeltaLogTruncated = bLoggedTruncated }` and set `bSyncInfoSent = true`. New digs later extend `OpLog`
   and are picked up by the same cursor with `bSyncBatch = false`.

Notes and limits of the Stage 1 loop:

- No `FilterRelevantOps` call yet: every syncing player receives every op from its cursor onward
  (broadcast). The filter is implemented and tested-ready so per-viewer relevancy is a drop-in change for
  64 players.
- Pacing is per flush: at most 2 batch RPCs per player per 50 ms (≈ 40 batch RPCs/s, ≤ ~44 ops/s per
  player, so the 20 Hz dig input rate fits comfortably).
- Ordering: ops are sent strictly in `OpLog` order, so a live joined player's frontier advances without
  gaps. There is no explicit per-player server-side byte budget beyond `MaxBatchesPerFlushPerPlayer`.

### 3.3 Client receives a batch

1. `AExoPlayerController::Client_ReceiveDeltaBatch(Batch)` (reliable, ordered).
2. Reject when `Batch.WorldSeed != ObservedWorldSeed` or `Batch.Ops.Num() == 0`.
3. `Tracker.AcceptBatch(Batch, NewOps)`. If it returns `false` → duplicate/stale/empty: ignore, do not
   re-apply. Ops already at or below the contiguous frontier are skipped by the tracker.
4. Forward `NewOps` to `AExoWorldManager::ApplyClientBatch` → `UExoChunkSubsystem::ApplyRemoteBatch(ops)`
   (carve SDF, mark dirty, remesh under the subsystem's per-frame budget, sample material for debris).
5. Bookkeeping: `LastReceivedSequence = Tracker.GetLastAppliedSequence()`; if the tracker reports
   `NeedsResync()` (gap / jump), the controller requests a sync from the current frontier (throttled,
   one outstanding request). The echo of the host's own dig is never sent back to the host
   (`IsLocalController()` players are skipped by the server's flush loop).

### 3.4 Late join / resync (Stage 1 as integrated)

1. A joining client receives `ReplicatedSeed` / `ReplicatedSlot` on `AExoWorldManager`
   (`OnRep_ReplicatedWorld`) and initializes its local deterministic world locally
   (`InitializeAsClient` → `UExoChunkSubsystem::InitializeWorld(..., bAuthoritative = false)`; the client
   never opens the save slot). The tracker starts from `Reset(Seed, 0)`.
2. On the first `AExoPlayerController::UpdateWorldSync` tick after the client world is ready
   (`!bSyncRequested`), the controller sets `bSyncRequested = true` and sends
   `Server_RequestWorldSync(LastReceivedSequence)` — 0 on a fresh join, or the highest contiguous
   applied sequence if the controller already holds a frontier.
3. Server (`AExoWorldManager::HandleSyncRequest`): looks up the first op in `OpLog` with
   `Sequence > ClientLastSequence` (`FindFirstOpIndexAfter`, binary search — `OpLog` is sorted by
   sequence) and sets `NextOpIndexToSend` to that index, `bSyncRequested = true`,
   `bSyncInfoSent = false`.
   - Nothing to send (`NextOpIndexToSend >= OpLog.Num()`): `Client_ReceiveSyncInfo` is sent immediately
     (`WorldSeed`, `LatestSequence = ServerSequence`, `TotalOps = OpLog.Num()`,
     `bDeltaLogTruncated = bLoggedTruncated`).
4. `FlushNetQueues` streams the backlog from `NextOpIndexToSend` as described in section 3.2: up to
   `MaxBatchesPerFlushPerPlayer` batch RPCs per 50 ms tick, `bSyncBatch = true`, strictly in `OpLog`
   order. `TotalOps` is the current `OpLog.Num()`; batches are slices of at most 24 ops split further by
   the batcher's byte budget (22 ops).
5. While the backlog drains, new digs by other players simply extend `OpLog`; the same cursor reaches
   them after the older ops, so the joining client receives the backlog and all live ops as **one
   ordered, gap-free stream** (no separate sync queue or interleaving in Stage 1).
6. Once the cursor reaches the end of `OpLog` and `bSyncInfoSent` is still false, the server sends
   `Client_ReceiveSyncInfo` **after** the backlog (in `FlushNetQueues`) with the current `ServerSequence`,
   `OpLog.Num()` and `bLoggedTruncated`. The client handles either order:
   - on sync info: `LatestServerSequence = max(LatestServerSequence, Info.LatestSequence)`,
     `TotalServerOps = Info.TotalOps`, `bSyncInfoReceived = true`, clears `NeedsResync` when there is no
     pending gap, and `bSyncComplete = (LastReceivedSequence >= Info.LatestSequence)`;
   - on each batch: after applying new ops it sets `LastReceivedSequence = Tracker.GetLastAppliedSequence()`
     and, if sync info has arrived and `LastReceivedSequence >= LatestServerSequence`, marks sync complete
     and clears `NeedsResync` when `!Tracker.HasPendingGap()`.
   Later digs are sent by the same cursor as ordinary `bSyncBatch = false` batches.
7. Retry/recovery (`UpdateWorldSync`): if the tracker reports `NeedsResync()` or the frontier made no
   progress for `GSyncStallSeconds = 3.0 s`, the controller re-sends
   `Server_RequestWorldSync(LastReceivedSequence)` (from the contiguous frontier), throttled to one request
   per `GSyncRetryIntervalSeconds = 1.25 s`; `ClearNeedsResync()` is called before re-requesting so the
   gap flag is re-evaluated from the answer. `Info.bDeltaLogTruncated` is logged in Stage 1 (truncation is
   not enabled, `bLoggedTruncated` is always false). If truncation were enabled, a client starting below the
   surviving suffix could never advance its frontier to `LatestServerSequence`: it would keep retrying
   (PENDING) — the fix is the snapshot baseline in section 6.3, which re-bases the frontier.
8. World change / regeneration: when `Manager->GetWorldSeed()` differs from `ObservedWorldSeed` (or
   `ResetSyncState` is called from `HandleWorldRegenerated`), counters are reset, the tracker is reset
   with `Reset(NewSeed, 0)`, and — since `!bSyncRequested` again — a fresh sync is requested from
   sequence 0 on the next tick.

Stage 1 simplifications and their scaling replacements (section 6):

- No `FilterRelevantOps` in the flush loop: every syncing player receives all ops from its cursor
  (broadcast). Replacement: per-player relevancy filtering, separate sync/live queues, paced budgets.
- `Client_ReceiveSyncInfo` arrives after the backlog (not before), so `BatchIndex`/`BatchCount` are
  per-`BuildBatches` call, not global backlog indices. A future nearby-first sync can either keep the
  "info last, completion by `LatestSequence`" rule or send info first with `TotalOps` as the target.
- No op-log truncation: `bLoggedTruncated` is currently always false, so the whole history is replayed and
  joins stay consistent as long as the server stays up.
- Relevancy-ordered priority sync: allowed by the same API (`FilterRelevantOps` on the backlog first),
  but because nearby-first ops have higher sequences the tracker will flag a gap until the rest arrives;
  the client must then suppress automatic re-requests while a sync is already in flight.

### 3.5 Duplicate and gap handling summary

| Situation | Behaviour |
| --- | --- |
| Same batch delivered twice / op present in both sync and live batches | `AcceptBatch` skips already-applied sequences; `OutNewOps` empty → no re-carve, no remesh. |
| Batch arrives out of order but within 256 sequences | Ops applied, remembered in window; frontier catches up when the hole fills. `NeedsResync` set while the hole exists. |
| Batch skips more than 256 sequences, or old history was truncated | Ops applied, `NeedsResync` set; client requests a full sync. |
| Client's seed differs from batch/server seed | Batch dropped by the controller (warning log) before reaching the manager; when the replicated server seed itself changes, the client re-initializes its world from the new seed, resets the tracker (`Reset(Seed, 0)`) and syncs from 0. |
| Sequenced op seen after reconnect within the same server session | Server sequence is monotonic for the session, so a new op always has a higher sequence; a client's tracker reset on re-join starts at 0 and receives the backlog. |

---

## 4. Save format and persistence API

### 4.1 Directory layout

```
<ProjectSaved>/WorldSaves/<Slot>/
    world.exom          manifest (36 bytes at version 3)
    world.exom.tmp      transient atomic-write temp (only during a write; removed/renamed)
    c_<x>_<y>_<z>.exod  delta list for one edited chunk (x, y, z are signed chunk coordinates)
    c_<x>_<y>_<z>.exod.tmp  transient atomic-write temp
```

- `<Slot>` is the sanitized slot name: only `[A-Za-z0-9_-]`, max 64 characters; other characters are
  stripped. An empty result fails `Open` ("Invalid save slot name"). `..`, `.` and path separators can
  never appear.
- Default root: `FExoWorldPersistence::MakeDefaultRootDir()` = `<ProjectSaved>/WorldSaves`, which maps to
  `ExoWorld/Saved/WorldSaves` in the editor and to the packaged project's saved directory in shipping
  builds (see `DirectoriesToAlwaysStageAsUFS` in `DefaultGame.ini`).
- Unmodified chunks have **no file**. Loading a chunk = deterministic base generation from the seed +
  replaying the chunk's ops.

### 4.2 Encoding rules

- All multi-byte fields are little-endian, written field-by-field through `FArchive` (`FMemoryWriter` /
  `FMemoryReader`) with `<<` on `uint8`, `int32`, `uint32`, `float`, `int64`. No raw struct dumps, no
  compiler padding, no `bool` (stored as `uint8` 0/1), no `FString`.
- All coordinates/lengths are centimetres; op `Center`/`Axis` are stored as three 32-bit floats.
- File size is always **exact**: readers reject files whose size does not equal the computed size for the
  header's version and op count. Readers reject unknown magic, versions outside `1..CurrentVersion`,
  coordinate mismatch with the file name, op counts outside `0..1,000,000`, non-finite values, negative
  radius/length, and `|center| > 1e9`. Writers run the identical validation before writing, so a file
  produced by `SaveChunkOps` always loads back.
- Atomic writes: data is written to `<final>.tmp` via `FFileHelper::SaveArrayToFile`, then
  `IFileManager::Move(Final, Temp, Replace=true, EvenIfReadOnly=true)`. A crash leaves either the old or
  the new complete file plus a stray `.tmp` that is ignored by readers and cleaned by `ResetSlot`.

### 4.3 Manifest — `world.exom`

| Offset | Size | Type | Field | Notes |
| --- | --- | --- | --- | --- |
| 0 | 4 | `uint32` | `Magic` | `0x574F5845` = `"EXOW"` (little-endian bytes `45 58 4F 57`) |
| 4 | 4 | `uint32` | `Version` | 1..3; current = 3 |
| 8 | 4 | `uint32` | `WorldSeed` | must match the requested seed on `Open` |
| 12 | 4 | `int32` | `ChunkCells` | must match on `Open` (1..4096) |
| 16 | 4 | `float` | `VoxelSizeCm` | must match within 0.01 cm on `Open` |
| 20 | 4 | `int32` | `SavedChunkCount` | number of chunk delta files; maintained by `SaveChunkOps`/`DeleteChunkOps` |
| 24 | 4 | `uint32` | `LastSequence` | **version ≥ 2**; highest op sequence seen by the save layer (advisory, see 4.6) |
| 28 | 8 | `int64` | `UnixTimestamp` | **version ≥ 3**; UTC unix seconds of the manifest write |

Sizes: v1 = 24 bytes, v2 = 28 bytes, v3 = 36 bytes. Files larger than 4096 bytes are rejected.

### 4.4 Chunk delta file — `c_<x>_<y>_<z>.exod`

Header (24 bytes):

| Offset | Size | Type | Field | Notes |
| --- | --- | --- | --- | --- |
| 0 | 4 | `uint32` | `Magic` | `0x44575845` = `"EXWD"` |
| 4 | 4 | `uint32` | `Version` | 1..3 (determines the op record layout) |
| 8 | 12 | `int32` ×3 | `X, Y, Z` | chunk coordinates; must equal the file name and the requested coord |
| 20 | 4 | `int32` | `OpCount` | 0..1,000,000 |

Then `OpCount` op records, in replay order (ascending sequence):

| Order | Size | Type | Field | Version |
| --- | --- | --- | --- | --- |
| 1 | 12 | `float` ×3 | `Center` (X, Y, Z) in cm | all |
| 2 | 12 | `float` ×3 | `Axis` (X, Y, Z), unit forward axis | all |
| 3 | 4 | `float` | `RadiusCm` | all |
| 4 | 4 | `float` | `LengthCm` | all |
| 5 | 1 | `uint8` | `Profile` (`EExoDigProfile`: 0 Sphere, 1 Capsule, 2 Directional) | all |
| 6 | 1 | `uint8` | `Seed` (cosmetic fragments) | all |
| 7 | 1 | `uint8` | `bCollapse` (0/1) | ≥ 2 |
| 8 | 4 | `uint32` | `Sequence` | ≥ 3 |

Op record sizes: v1 = 34 bytes, v2 = 35 bytes, v3 = 39 bytes. Maximum file size = 24 + 1,000,000 × 39 =
39,000,024 bytes; anything larger is rejected before reading. A file is only ever written when the chunk
has at least one op; saving an empty op list deletes the file. A zero-op v3 file (24 bytes) is accepted by
the reader and yields an empty array.

### 4.5 Version history and migration

| Version | Changes |
| --- | --- |
| 1 | Initial: manifest through `SavedChunkCount`; op records through `Seed` (no `bCollapse`, no `Sequence`). |
| 2 | Manifest gains `LastSequence`; op records gain `bCollapse`. |
| 3 (current) | Manifest gains `UnixTimestamp`; op records gain `Sequence` (needed for network dedupe of persisted ops). |

Opening an older save:

1. `Open` reads the manifest, validates magic/version/size/fields, checks seed and chunk configuration
   against the requested values (mismatch → `false` + descriptive error).
2. On match, a version 1/2 manifest is upgraded by rewriting it as version 3 (missing `LastSequence` = 0,
   timestamp = rewrite time). If that write fails, the slot still opens at the old version with a warning.
3. `LoadChunkOps` reads v1/v2 chunk files transparently (`bCollapse` = false, `Sequence` = 0 when absent).
   Files are not bulk-rewritten on open; the next `SaveChunkOps` for a chunk rewrites that chunk as v3.
   Consequence: ops loaded from a pre-v3 chunk file carry `Sequence == 0` until they are re-saved with
   server-assigned sequences; the server's `NextSequence` must still be placed above any nonzero sequence
   loaded from v3 files.
4. Manifests or chunk files with version 0 or `> 3`, wrong magic, truncated/oversized/extra data are
   rejected with an error (`Open` fails with the reason; `LoadChunkOps` returns `false` and logs at
   `Verbose`). A corrupt manifest is never auto-repaired unless the caller passes `bResetExisting = true`.

### 4.6 `FExoWorldPersistence` API reference

```cpp
bool Open(const FString& InRootDir, const FString& InSlotName, uint32 WorldSeed,
          int32 InChunkCells, float InVoxelSizeCm, bool bResetExisting, FString* OutError = nullptr);
void Close();
bool IsOpen() const;
bool ResetSlot(FString* OutError = nullptr);
const FString& GetSlotDir() const;
uint32 GetStoredSeed() const;
uint32 GetStoredVersion() const;
FString GetLastError() const;
int32 GetSavedChunkCount() const;          // added helper
uint32 GetLastSequence() const;            // added helper (advisory)
bool LoadChunkOps(const FIntVector& Coord, TArray<FExoDigOp>& OutOps) const;   // thread-safe
bool SaveChunkOps(const FIntVector& Coord, const TArray<FExoDigOp>& Ops);
bool DeleteChunkOps(const FIntVector& Coord);
void ListSavedChunks(TArray<FIntVector>& OutCoords) const;                     // thread-safe
static FString MakeDefaultRootDir();
```

Behaviour details:

- `Open`:
  - Empty `InRootDir` → `MakeDefaultRootDir()`; relative paths are converted to full paths.
  - Sanitizes the slot name, creates `<RootDir>/<Slot>`.
  - Manifest present and `bResetExisting == false`: validate + match as in 4.5.
  - `bResetExisting == true`, or the slot directory has no manifest (fresh, or orphaned chunk files from
    an interrupted creation): the slot directory contents are deleted, then a fresh manifest is written
    with `CurrentVersion`, the requested seed/config, `SavedChunkCount = 0`, `LastSequence = 0`.
  - On failure returns `false`, sets `OutError` and `GetLastError()`, logs one `LogExoSave` error, and
    leaves the object closed. Existing save files are only modified by a deliberate reset.
  - `SavedChunkCount` is taken from the manifest; use `ListSavedChunks` when the true on-disk state matters.
- `ResetSlot`: requires an open slot. Deletes the slot directory contents, keeps the seed/config retained
  from `Open`, rewrites the manifest with count 0. Does not close the slot.
- `SaveChunkOps`:
  - Empty `Ops` → deletes the chunk file if present (returns `true` if no file remains afterwards).
  - Rejects `Ops.Num() > 1,000,000` and any op with non-finite values, negative radius/length or
    `|center| > 1e9` **before** touching the disk (returns `false`, sets `LastError`).
  - Always writes a complete v3 file (atomic). Existing file → replaced in one `Move`; `SavedChunkCount`
    is unchanged and no manifest IO happens. New file → count incremented and manifest rewritten (one
    cheap extra atomic write, only on the first save of a chunk).
  - `LastSequence` is updated to the max sequence seen; it reaches the manifest at the next manifest
    rewrite (i.e. when a chunk is created or deleted, or on `ResetSlot`). It is a best-effort hint, not a
    transactionally exact high-water mark: if the op holding the highest sequence is deleted, the manifest
    keeps the old higher value; if new ops are saved to existing chunks only, the manifest keeps the older
    value. The server must derive `NextSequence` from the loaded ops (max + 1) and/or its own persisted
    state, not from this field alone.
- `LoadChunkOps`: missing file → `false` with no log (normal case). Corrupt/unsupported/oversized file →
  `false`, `OutOps` left empty, single `Verbose` log line per call (no spam), no shared mutable state.
  Returns `true` with the ops when valid.
- `DeleteChunkOps`: removes the file, decrements the count and rewrites the manifest. Returns `true` only
  when a file was actually removed.
- `ListSavedChunks`: scans only `c_*.exod` names, parses strictly (canonical signed decimal integers, no
  leading zeros/`+`/whitespace, exactly three components), ignores `.tmp` and any other file, returns
  coordinates sorted by X, then Y, then Z.
- Threading: `LoadChunkOps` / `ListSavedChunks` are safe to call concurrently while the slot stays open;
  `Open` / `Close` / `ResetSlot` / `SaveChunkOps` / `DeleteChunkOps` mutate shared state and object fields
  and must be serialized by the caller (expected: game thread, or one dedicated save worker). Temp file
  names are fixed (`*.tmp`), so never run two writers on the same slot concurrently.

### 4.7 Server save lifecycle (expected use)

1. On world start: `Open(..., bResetExisting = ResetSave)` (`SaveSlot` = slot name, `Seed` = world seed).
   On failure the current integration logs the error (`LogExoSave`) and keeps running without persistence;
   for a production server, abort startup or explicitly rerun with `-ResetSave` instead of playing unsaved.
2. Load with `ListSavedChunks` + `LoadChunkOps`; build `OpLog`/chunk map/`NextSequence`.
3. After confirmed ops (tool or collapse), mark the touched chunks dirty. `UExoChunkSubsystem::FlushDirtyChunks()`
   calls `LoadChunkOps` (merge existing) + `SaveChunkOps` for each dirty chunk; Stage 1 runs it on the
   autosave timer (default every 20 s when dirty, `AutoSaveIntervalSeconds`), on manual save (F5 /
   `ExoSave`), and on `EndPlay`. The atomic write keeps each chunk crash-safe. `DeleteChunkOps` is for regeneration workflows (e.g.
   discarding deltas for a chunk that will be rebuilt from scratch).
4. `ResetSlot` is available for an explicit "wipe this slot and keep the same seed" action (the current
   `ExoSeed` / `ExoResetWorld` commands instead regenerate into a seed-qualified slot `<Slot>_seed<Seed>`
   and call `Open` on it). `Close` on shutdown frees state.
5. Saving is deterministic per chunk: the chunk's op list is the source of truth; its order is ascending
   sequence (replay order).

---

## 5. Rate limiting, validation and abuse limits (server)

**Stage 1 as integrated (`AExoWorldManager::AuthoritativeApplyDig`):**

- RPC validation (`Server_RequestDig_Validate`, runs on both ends for remote requests): rejects NaN
  center/axis, non-finite radius/length, `RadiusCm` outside **1..300 cm**, `LengthCm` outside
  **0..640 cm**, `Profile > 2`, `Axis.SizeSquared() < 0.25`, and any request with `bCollapse == true`
  (clients may only request regular tool digs; collapse ops are authored by the server).
- Manager validation (`AuthoritativeApplyDig`): finite check on `Center`/`Axis`/`RadiusCm`/`LengthCm`;
  `Profile > 2` becomes Sphere; `RadiusCm` is clamped to **20..160 cm**; `LengthCm` to **0..320 cm**;
  Sphere forces `LengthCm = 0`; `Axis` is normalized (fallback straight down); the client `Sequence` is
  discarded and replaced by `++ServerSequence`; `bCollapse` is forced `false`.
- Reach check for remote requesters: the pawn must exist and the op center must be within
  `InteractRangeCm` (default 520 cm) `+ RadiusCm + 180 cm` of the pawn's eye position.
- Per-controller rate limit: at least **0.075 s** between dig requests (~13/s). The timestamp is
  refreshed as soon as a request passes the gate, so a request that is rejected later by validation still
  counts toward the limit. Successful digs append one tool op plus any collapse ops from
  `UExoChunkSubsystem::EvaluateStability` (each collapse op is a sphere with `bCollapse = true` and its own
  sequence; `ApplyDigOp` only records ops that actually changed a chunk).
- Client side: wrong-seed and empty batches are dropped before the tracker; duplicates and stale
  sequences are dropped by `FExoNetSyncTracker`; `Profile` is clamped on apply via
  `FExoDigOp::GetProfile()`.
- Persistence: `SaveChunkOps` re-validates every op (finite, non-negative radius/length, `|center| <= 1e9`,
  op count <= 1,000,000) before writing; a rejected op never reaches the disk.

**Planned hardening (Stage 2+):**

- Tool-stat-driven validation: recompute `RadiusCm`/`LengthCm`/`Profile` on the server from the tool the
  player actually has selected (Stage 1 accepts the client's radius/profile within the global clamps) and
  reject dead / mining-disabled states explicitly.
- Token-bucket rate limiting per player (burst + sustained) instead of the fixed 0.075 s gap, plus a
  global cap on collapse ops per second and per dig.
- `_Validate` RPC bodies that reject malformed parameters before they are deserialized further.
- Sync request throttling: one outstanding sync per player and a minimum interval (1–2 s); repeated
  `Server_RequestWorldSync` calls in Stage 1 just reset the cursor (cheap), but a hostile client could
  re-request the full backlog continuously.
- Per-player outbound budget (bytes/tick) and queue-depth caps with re-batching at send time, so the
  reliable RPC buffer can never saturate and one player's backlog cannot starve others.
- Op-log cap (`MaxOpLogOps`) with `bDeltaLogTruncated = true` and the snapshot path from section 6.3.

---

## 6. Scaling to 64 players

Stage 1 targets small co-op sessions on a host or dedicated server: broadcast-style liveness, a single
in-memory op log, synchronous per-chunk disk writes, one reliable actor channel per player. Nothing in
the data formats blocks 64 players; the following items turn the design into a 64-player server.

### 6.1 Interest management

- Relevancy radius per player, measured in chunks around the player's pawn chunk
  (`FilterRelevantOps`, Chebyshev). With 64 players spread over the world, each op is only replicated to
  players whose radius includes the op's center chunk, so per-player bandwidth scales with local activity,
  not with total server activity.
- Split replication into a costly full-fidelity set (nearby chunks) and a cheaper structural set (collapse
  ops, larger radius, lower rate) if needed. `FilterRelevantOps` can be called twice with different radii.
- Viewer chunk comes from the authoritative pawn position on the server (never a client-supplied value,
  or clamp it to the pawn's chunk ±1). Update relevancy when a player crosses a chunk boundary and send
  the chunks that just entered the radius (relevancy transition sync).
- Relevance-aware persistence: all ops are always saved, whether or not anyone was near.

### 6.2 Per-player queues and pacing

- Each player gets: a sync queue (ordered, must all be delivered), a live queue (ordered, coalescible),
  and a byte/token budget refreshed each tick. A single scheduler drains queues round-robin so one
  player's backlog cannot starve another.
- Backpressure policy: when a player's live queue exceeds a cap, keep the newest contiguous suffix (the
  tracker's gap handling will request a resync, or the scheduler coalesces pending ops before batching so
  no sequence is lost). Because batches are built from the log at send time, coalescing un-sent live ops
  never drops sequences: simply re-batch everything still pending.
- Never let UE's reliable buffer saturate: it disconnects clients when full. Pacing at ≤ 1–2 KB per
  player per 50 ms tick is well within limits (a 20 Hz flush with 32 ops ≈ 1.5 KB worst case).

### 6.3 Op-log growth, truncation and snapshot compaction

- The op log grows with player activity. Stage 1 keeps it unbounded in memory (bounded in practice by
  session length and rate limits) and sets `FExoWorldSyncInfo::bDeltaLogTruncated = true` if the server
  caps it (recommended cap for Stage 1: no truncation in normal sessions; add a configurable cap such as
  `MaxOpLogOps = 500,000`).
- Stage 2 compaction: when the log exceeds the cap or an age threshold, fold the oldest ops into a
  **compacted baseline**. Because the chunks are already persisted per chunk, the natural baseline is the
  concatenation of per-chunk delta lists (i.e. all ops that still exist after deletions/merges). If that
  set is small enough (the common case: far fewer ops than the raw history), late joiners can still be
  synced with deltas only; the in-memory log is replaced by the per-chunk lists without loss. This is
  lossless for our append-only op semantics.
- Stage 3 (true snapshot when deltas still exceed the budget): define a new save version that adds a
  baseline chunk snapshot (e.g. compressed run of carved ops or the SDF grid itself) with
  `SnapshotSequence` as the sync starting frontier (`Reset(Seed, SnapshotSequence)` on the client).
  Snapshot transfers are larger (tens of KB per chunk) and should be reserved for the truncation fallback.
  `FExoDeltaBatch::bSyncBatch`/`BatchIndex`/`BatchCount` and `FExoNetSyncTracker::Reset(Seed, Frontier)`
  already model a sync that starts from a non-zero baseline.

### 6.4 Smaller op records (quantized log / batches)

- Already in place: `FExoDigOp::Center` is `FVector_NetQuantize` (1 cm precision, 20 bits/component) and
  `Axis` is `FVector_NetQuantizeNormal` (16 bits/component) on the wire.
- Next step: a dedicated packed wire struct or custom `NetSerialize` for batches: center relative to the
  center chunk origin (e.g. 12–16 bits per axis at chunk extent 3200 cm → ~1–3 cm resolution), radius and
  length as `uint16` in 0.5 cm or `uint16` in cm (clamped), `Profile` 2 bits, `Seed` 8 bits,
  `bCollapse` 1 bit, `Sequence` varint/packed 32. This brings an op to roughly 18–24 bytes and lets the
  batcher pack ~40–50 ops per 1100-byte budget. Keep the disk format as full-precision floats (v3) and
  quantize only on the wire; adjust the batcher's per-op estimate and tests together.
- Alternative for per-player delta streams: `FFastArraySerializer` items instead of discrete RPCs, which
  gives built-in reliability, delta compression and implicit ack. This changes the transport but not the
  `FExoDeltaBatch`/tracker logic.

### 6.5 CPU, IO and memory

- Persistence: move `SaveChunkOps` to a save worker (copy the op list on the game thread; `LoadChunkOps`
  is already thread-safe) or coalesce dirty chunks at 1 Hz. Per-chunk files stay small; atomic
  replace-per-chunk is crash-safe.
- Client remesh: budget dirty-chunk remeshes per frame and prioritize by distance; decouple arrival order
  from remesh order.
- Server CPU per flush is O(players × pending ops) with the relevancy filter; for 64 players and 20 Hz
  this is trivial. The dominant cost is client meshing for sync bursts and disk writes under heavy
  digging; both are bounded by the rate limits above.
- Bandwidth sanity: ~40 bytes/op; 64 players each digging 10 ops/s locally gives ~25 KB/s generated per
  player; with all 64 in one spot the server would fan out up to ~1.6 MB/s, which is why the relevancy
  radius and rate limits exist.

---

## 7. Stage 1 status vs planned work

| Area | Stage 1 (implemented in this module) | Planned / integrator-owned |
| --- | --- | --- |
| Op payloads | `FExoDeltaBatch`, `FExoWorldSyncInfo` | Packed batch wire format (section 6.4) |
| Batching | `FExoDeltaBatcher::BuildBatches` (≤ 64 ops, ≤ 22 ops by byte budget), `FilterRelevantOps`, `EstimateBatchBytes` | Adaptive budget per platform/MTU; packed-op budget |
| Client sync state | `FExoNetSyncTracker` (dedupe, 256-seq window, gap/resync detection) | Manager-owned sync session bookkeeping, UI warning for truncation |
| RPCs & flows | `AExoPlayerController` declares the four reliable RPCs; `AExoWorldManager` runs the 20 Hz per-player cursor flush, sync-on-request, replicated seed/slot; `UExoChunkSubsystem` applies confirmed ops and remeshes | Relevancy-filtered per-player queues, byte budgets, nearby-first sync, tool-stat validation |
| Save | Full v3 format, v1/v2 manifest + chunk migration, atomic writes, count tracking, strict validation, thread-safe load/list; integrated into `UExoChunkSubsystem` (`Open`, `LoadChunkOps`, `SaveChunkOps` in `FlushDirtyChunks`, autosave + F5) | Async save worker, snapshot baseline (v4), chunk-clear compaction |
| Scaling | Relevancy filter implemented; conservative 22-op/1100-byte batches; per-player cursor | Interest-managed transitions, op-log compaction, 64-player soak tests |
| Security | Strict file parsing, op validation before save, finite/clamp/reach/0.075 s checks in `AuthoritativeApplyDig`, tracker dedupe | `_Validate` bodies, token buckets, tool-stat validation, collapse caps, sync throttling |

---

## 8. Running multiplayer

### 8.1 Dedicated server

Editor / development (separate processes on one machine or LAN):

```
"C:\Program Files\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe" ^
    "C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject" ^
    /Game/Maps/ExoWorld?Seed=123&SaveSlot=Dedicated -server -log
```

Packaged server target (`ExoWorldServer.exe`, built from a Server target; the game map is the default map):

```
ExoWorldServer.exe ExoWorld?Seed=123&SaveSlot=Dedicated -log
ExoWorldServer.exe /Game/Maps/ExoWorld?Seed=123&SaveSlot=Dedicated&ResetSave=1 -log
ExoWorldServer.exe ExoWorld -server -log -Seed=123 -SaveSlot=Dedicated -ResetSave
```

Useful switches: `-log` (console log window), `-server` (dedicated mode, no window/rendering),
`-port=7777` (default 7777), `-unattended` for service-like runs. Start the server first; it opens the
save slot, rebuilds `OpLog` from the saved chunk deltas, and begins accepting connections. Without
`ResetSave`, the slot must exist for the same `Seed` and the same `ChunkCells`/`VoxelSizeCm` settings, or
`Open` fails and the world runs without persistence (see `LogExoSave`).

### 8.2 Listen server (host plays)

Run the game normally, open the console (`` ` `` / `~`) and run:

```
open ExoWorld?listen?Seed=123
open ExoWorld?listen?Seed=123&SaveSlot=Host&ResetSave=1
```

(or launch with `ExoWorld?listen?Seed=123` as the map URL). The host is the authority and also plays; it
saves to `WorldSaves/<SaveSlot>` exactly like a dedicated server. `ResetSave=1` wipes the slot first —
use a distinct `SaveSlot` name (e.g. `HostTest`) when you do not want to erase your normal save.

### 8.3 Connecting a client

In the client's console:

```
open 127.0.0.1            # same machine
open 192.168.1.50         # host LAN IP
open 192.168.1.50:7777    # explicit port
open 26.12.34.56          # RadminVPN virtual IP of the host
```

For RadminVPN (or any VPN/LAN): every player joins the same Radmin network, the host reads its Radmin
IPv4 address, and clients `open <that-ip>`. The host must allow the engine through Windows Firewall
(UDP 7777 by default, or the chosen `-port`). No port forwarding is needed on a VPN/LAN; for plain
internet play ahead of an online subsystem, forward UDP 7777 on the host router.

### 8.4 URL options

Parsed by `AExoGameMode::ResolveConfiguration` (URL options first, then command-line overrides; anything
not given falls back to `UExoWorldSettings` in `Config/DefaultGame.ini`):

| Option | Command line | Applies to | Meaning |
| --- | --- | --- | --- |
| `listen` | n/a | host map URL | Start a listen server (engine option). |
| `Seed=<uint32>` | `-Seed=<uint32>` | server / host / standalone | World seed (default `WorldSeed = 20261227`). Clients adopt the server's seed via `ReplicatedSeed`; a client-supplied seed is ignored for authority. |
| `SaveSlot=<name>` | `-SaveSlot=<name>` | server / host / standalone | Save slot name (default `Stage1`), sanitized to `[A-Za-z0-9_-]`, max 64 chars. |
| `ResetSave=1` (or `0`) | `-ResetSave` | server / host / standalone | `Open(..., bResetExisting = true)`: wipes the slot directory and starts fresh with the requested seed. Default is `bAutoLoadSave` (true → load existing slot). Without reset, an existing slot must match `Seed`, `ChunkCells` and `VoxelSizeCm` or `Open` fails with a descriptive error. |
| `Name=<string>` | `-Name=` | client | Optional player name (engine option). |

`ChunkCells` (32), `VoxelSizeCm` (100), `AutoSaveIntervalSeconds` (20), `InteractRangeCm` (520) etc. are
`UExoWorldSettings` values in `Config/DefaultGame.ini`, not URL options; changing `ChunkCells` or
`VoxelSizeCm` makes existing slots incompatible (open fails with a mismatch error, or use `ResetSave`).
`bSyncBatch`, `FirstSequence`, etc. are protocol fields, not options. Clients never open a save slot.

### 8.5 Console commands useful for testing

```
open ExoWorld?listen?Seed=123&SaveSlot=Test&ResetSave=1   # host: fresh deterministic test world
open 192.168.1.50                                          # client joins the listen host
stat net                                                   # engine network stats
log LogExoNet Verbose                                      # batch/tracker diagnostics
log LogExoSave Verbose                                     # manifest / corrupt-file details
ExoSave                                                    # force-flush dirty chunk deltas (authority)
ExoSeed 456                                                # standalone/host: new seed, slot <Slot>_seed456
ExoResetWorld 456                                          # standalone/host: new seed and wipe that slot
```

---

## 9. Quick verification checklist for the integrator

- `Open` twice with the same seed/config keeps saved chunks; with a different seed or `ChunkCells` it
  returns `false` and the `OutError` names the mismatch.
- `SaveChunkOps(Coord, Ops)` → `LoadChunkOps(Coord)` returns identical ops (center/axis compare within
  float precision); `ListSavedChunks` lists `Coord` once; `GetSavedChunkCount()` increments only on the
  first save of a chunk.
- `SaveChunkOps(Coord, {})` or `DeleteChunkOps(Coord)` removes the file and decrements the count.
- A negative coordinate chunk, e.g. `FIntVector(-1, 0, -3)`, round-trips through file name and header.
- Truncating/corrupting a chunk file makes `LoadChunkOps` return `false` without touching other chunks.
- `BuildBatches` on 50 ops with `MaxOpsPerBatch = 64` yields 3 batches (22, 22, 6) with
  `BatchCount == 3`, `BatchIndex == 0..2`, and `FirstSequence`/`LastSequence` matching op sequences;
  empty input yields an empty array.
- `FExoNetSyncTracker`: feeding the same batch twice yields new ops only the first time; feeding batch 1
  after batch 0 clears the gap and advances `GetLastAppliedSequence` to the last sequence; feeding a batch
  with a gap keeps `NeedsResync() == true` and `HasPendingGap() == true` until the hole is filled.

---

## Integrator update — what was actually run (final Stage 1)

The design doc above is the architecture. The following parts were exercised end-to-end with real engine instances after integration:

* **Dedicated server:** `UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?Seed=777?SaveSlot=NetTest?ResetSave=1" -server -nullrhi -nosplash -abslog=...` started headless, listened on UDP 7777, initialised world seed 777, primed chunks and logged `netMode=1`. The `ExoWorldServer` UBT target exists in `Source/ExoWorldServer.Target.cs`, but this installed UE 5.9 binary distribution refuses to build `TargetType.Server` (`Server targets are not currently supported from this engine distribution`). Run the dedicated server with the editor binary `-server -nullrhi` (or cook/package with the appropriate server-enabled engine installation).
* **Client connect over IP:** a second editor process launched with `/Engine/Maps/Entry -game -windowed`, then console `open 127.0.0.1`. It travelled to `/Game/Maps/ExoWorld`, initialised its local deterministic world from replicated seed 777, sent `Server_RequestWorldSync(0)` and received `Client_ReceiveSyncInfo` (`SYNCED`). This is also the RadminVPN workflow: use the VPN peer's IP in `open <ip>`.
* **Live edit replication:** holding LMB on the client produced 4 dig operations. Client HUD showed `Net SYNCED | batches 4 | ops 4 | server seq 4`; the server applied the edits and broadcast batches; the client rebuilt the pit and spawned fragments. No client-side pre-application was needed before confirmation.
* **Late join sync:** after closing the client and launching a fresh one, `Server_RequestWorldSync(0)` received the 4-op backlog and `Client_ReceiveSyncInfo | local frontier=4 -> SYNCED`; the pit was reconstructed on the new client from compact ops.
* **Persistence in network mode:** the server autosaved chunk delta files (`c_-14_-4_0.exod`, `c_-14_-5_0.exod`, ...) and `world.exom` under `Saved/WorldSaves/NetTest`. On standalone restart, `Restored op log from disk: 3 ops, latest sequence 3` and the pit was visible again.
* **Op numbering:** sequences are per authoritative session and restored from the highest saved sequence on server start. The manager keeps an append-only in-memory `OpLog` for the current world; `MaxOpsPerNetBatch = 22` (matching the batcher's 1100-byte budget). Live batches currently go to every connected client; per-viewer relevancy filtering (`FExoDeltaBatcher::FilterRelevantOps`) is implemented but not yet wired into live flush. `bDeltaLogTruncated` is always false in Stage 1.
* **Not exercised automatically:** packet loss/duplication injection, 64 concurrent clients, snapshot compaction after log truncation. The tracker (`ExoNetSyncTracker.h`) handles gaps/duplicates and the reliable ordered RPC stream makes gaps unlikely in normal operation.
