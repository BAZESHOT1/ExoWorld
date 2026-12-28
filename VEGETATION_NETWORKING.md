# ExoWorld Stage 2 — Vegetation Networking

Event model, batching, replication and late-join design for Stage 2 vegetation edits. Companion to
`NETWORKING.md` (Stage 1 terrain protocol, which stays unchanged) and `VEGETATION_PERSISTENCE.md`
(`v_*.exov` storage, replay semantics).

**Core rule (same as Stage 1):** the server owns the truth. Clients generate the base vegetation
locally from the shared `WorldSeed` and only receive compact *confirmed* events. Clients never send
results or health values — only intent (one axe hit) and sync requests. No mesh, HISM instance, actor
transform list or terrain data is replicated for vegetation; even a `Settled` transform travels as one
70-byte-class event.

## 1. Scope and status

| File | Role | Status |
| --- | --- | --- |
| `Source/ExoWorld/Networking/ExoVegEvents.h` | Event/batch/sync payload contract (`FExoVegEvent`, `FExoVegEventBatch`, `FExoVegSyncInfo`, enums) | contract, unchanged |
| `Source/ExoWorld/Networking/ExoVegBatcher.h/.cpp` | **Implemented here:** byte-budgeted splitting into reliable batches, size estimates, relevancy filter | implemented |
| `Source/ExoWorld/Networking/ExoVegSyncTracker.h` | **Implemented here (optional):** header-only client dedupe / gap tracker for vegetation batches (mirror of `FExoNetSyncTracker`) | implemented (header-only; not wired by default) |
| `Source/ExoWorld/World/ExoWorldManager.h/.cpp` | Integrator-owned server/client flow: `VegSequence`, `VegEventLog`, `SubmitVegetationEvents`, `AuthoritativeAxeHit`, `HandleVegSyncRequest`, `ApplyClientVegBatch`, `SaveVegDirty`, veg branch of `FlushNetQueues` | implemented by integrator (described in §5–§7 as present in the current tree) |
| `Source/ExoWorld/Character/ExoPlayerController.h/.cpp` | Integrator-owned RPC declarations/handlers: `Server_RequestAxeHit`, `Server_RequestVegSync`, `Client_ReceiveVegEventBatch`, `Client_ReceiveVegSyncInfo` and the client-side veg sync state | integrator-owned; the manager already calls `PC->Client_ReceiveVegEventBatch(...)` / `PC->Client_ReceiveVegSyncInfo(...)`. RPC declarations/handlers were **not yet present** in `Character/` when this document was written — the contract in §5 is what the manager expects |
| `Source/ExoWorld/Vegetation/ExoVegetationSubsystem.*` | Emits events on the authority, applies them on clients (`ApplyClientVegEvents`) and replays baselines (`ApplyBaselineVegEvent`) | integrator / vegetation agents |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | Batcher / persistence checks (Agent 8) | not owned by this module |

**Verification note:** this module produced compile-ready code and was checked by inspection only; no
editor/game build, PIE session, dedicated-server run or network test was executed while writing it.
Runtime checks belong to the integrator and Agent 8.

## 2. Event model

Events are small, self-contained facts about one plant (`FExoVegEvent` in `Networking/ExoVegEvents.h`).
Only *changes* relative to the deterministic baseline are emitted. A single event can serve both
replication and persistence (the same struct is written to `v_*.exov` and sent in batches).

| Field | Type | Meaning |
| --- | --- | --- |
| `Id` | `uint64` | Stable deterministic plant ID (`ExoVegetationId::MakeId`) — the only plant reference on the wire |
| `ChunkCoord` | `FIntVector` | Owning chunk (chunk of the base position at generation time); used for persistence grouping and relevancy filtering |
| `Sequence` | `uint32` | Assigned by the server from the independent `VegSequence` counter; `0` = unassigned (offline/local only) |
| `Type` | `uint8` | `EVegEventType` |
| `TargetKind` | `uint8` | `EVegTargetKind`: `Tree` (0), `Shrub` (1) |
| `Species` | `uint8` | `EVegetationSpecies` (lets clients sanity-check the target and pick effects) |
| `Cause` | `uint8` | `EVegRemovalCause`: `Chopped`, `SupportLost`, `DugOut`, `Debug` |
| `Stage` | `uint8` | Damage visual stage 0..4 (`Damage`) |
| `Flags` | `uint8` | Bit 0: `Final*` transform fields are valid |
| `Health` | `float` | Remaining health after the event (`Fell` carries 0) |
| `HitHeightCm`, `HitYawDegrees` | `float` | Where the axe bit into the trunk (`Damage`; drives notch visuals) |
| `FallYawDegrees` | `float` | World yaw direction the tree tips towards (`Fell`) |
| `FinalLocation`, `FinalYaw/Pitch/RollDegrees` | `FVector_NetQuantize` + 3 floats | Authoritative resting transform (`Settled`, `Flags` bit 0) |

Event types (`EVegEventType`):

| Value | Name | Populated fields | Consumer effect |
| --- | --- | --- | --- |
| 1 | `Damage` | `Id`, `ChunkCoord`, `TargetKind=Tree`, `Species`, `Stage`, `Health`, `HitHeightCm`, `HitYawDegrees` | Update health/stage/notch and hit effects; tree stays standing (HISM hides it and a damaged `AExoTreeActor` may take over). |
| 2 | `Fell` | `Id`, `ChunkCoord`, `TargetKind=Tree`, `Species`, `Cause`, `FallYawDegrees`, `Health=0` | Tree starts falling around its base in direction `FallYawDegrees`; leave the standing HISM set; spawn/keep a felled-tree actor. |
| 3 | `Settled` | `Id`, `ChunkCoord`, `TargetKind=Tree`, `Species`, `Flags` bit 0 + `Final*` | Felled tree reached its rest transform on the (possibly edited) terrain; actor snaps to the authoritative final transform and remains with collision. |
| 4 | `ShrubRemoved` | `Id`, `ChunkCoord`, `TargetKind=Shrub`, `Species`, `Cause` | Remove shrub visuals/collision. |
| 5 | `Unstable` | `Id`, `ChunkCoord`, `TargetKind=Tree`, `Species`, `Cause=SupportLost` | Advisory hint (support weakened, tree still standing); debug/visual only. |
| 6, 7 | `LogCreated`, `TreeDestroyed` | — | Reserved for Stage 4 resources; never emitted in Stage 2. |

Ordering invariants within one plant: health never increases; `Damage` precedes `Fell`, `Fell` precedes
`Settled`; once `Settled` is applied no further event for that tree is expected in Stage 2; a
`ShrubRemoved` is terminal. `Unstable` may appear before `Fell(SupportLost)`.

Event sources on the server (`UVegetationSubsystem`, Vegetation/):

- `AuthoritativeAxeHit` → `Damage` events, and `Fell(Cause=Chopped)` when health reaches 0;
- fall simulation completion (`HandleFallSettled`) → `Settled` with `SetFinalTransform(...)`;
- `OnTerrainEditedAuthoritative` (after confirmed terrain dig ops) → `Unstable`, `Fell(SupportLost)`
  and `ShrubRemoved(Cause=DugOut)` for plants that lost support/were dug out;
- debug/test felling → `Fell`/possibly `Settled` with `Cause=Debug`.

All of them reach `AExoWorldManager::SubmitVegetationEvents(TArray<FExoVegEvent>&)`, which is the single
entry point that assigns sequences, logs, persists and queues for replication.

## 3. Sequence and log design (separate `VegSequence` + `VegEventLog`)

Stage 1 uses one terrain log: `ServerSequence` + `OpLog` (`FExoDigOp`, `FExoDeltaBatch`, RPCs
`Server_RequestDig` / `Server_RequestWorldSync` / `Client_ReceiveDeltaBatch` / `Client_ReceiveSyncInfo`).
Stage 2 adds a **parallel, completely independent** stream for vegetation:

| | Terrain (Stage 1, unchanged) | Vegetation (Stage 2, new) |
| --- | --- | --- |
| Record | `FExoDigOp` | `FExoVegEvent` |
| Sequence counter | `ServerSequence` | `VegSequence` |
| In-memory log | `OpLog` | `VegEventLog` (ascending `Sequence`) |
| Batch type | `FExoDeltaBatch` | `FExoVegEventBatch` |
| Sync summary | `FExoWorldSyncInfo` | `FExoVegSyncInfo` |
| Batcher | `FExoDeltaBatcher` | `FExoVegBatcher` |
| Persistence files | `c_*.exod` (unchanged) | `v_*.exov` |
| Client frontier | `LastReceivedSequence` (PC) | separate veg frontier, e.g. `LastVegSequence` (PC) |
| RPCs | 4 Stage 1 RPCs | 4 Stage 2 RPCs (§5) |

Why separate rather than one unified log:

- **Stage 1 protocol and save files stay untouched.** Terrain batches, sequence numbers, late-join
  cursor and tests keep working exactly as before; a client that is only terrain-aware still syncs.
- **Different rates and sizes.** Dig ops are 30–40 bytes and frequent; vegetation events are larger
  (fixed 88-byte estimate), bursty (axe hits, fall completion, terrain-support sweeps emitting several
  events at once) and far less frequent in steady state.
- **Different ordering requirement.** Terrain ops are independent carves; vegetation has per-plant
  causal chains (`Damage…` → `Fell` → `Settled`) that must be applied in emission order.
- **Different scaling strategy.** Terrain relevancy is center-chunk based; vegetation relevancy is by
  owning chunk plus a fall-out margin; vegetation events are compactable per plant without touching
  terrain.

Server state (in `AExoWorldManager`, integrator-owned):

- `VegSequence` — highest assigned vegetation sequence; monotonic, never 0 once an event exists.
- `VegEventLog` — `TArray<FExoVegEvent>` sorted by ascending `Sequence`. It is simultaneously the
  authoritative history, the persistence source for dirty chunks, the late-join backlog and the live
  replication queue (per-player `NextVegEventIndex` cursor).
- `VegOverlayByChunk` (`TMap<int64, TArray<FExoVegEvent>>`, key = `FExoChunkKey::Pack(ChunkCoord)`) and
  `DirtyVegKeys` — the per-chunk pending events written by `SaveVegDirty_Internal` via
  `LoadChunkVegEvents` + append + `SaveChunkVegEvents`.
- `bVegLoggedTruncated` — reported as `FExoVegSyncInfo::bTruncated`; always `false` in Stage 2 (no log
  cap enabled yet).
- `LastAxeRequestTime` — per-controller axe rate limiting.

`SubmitVegetationEvents` (server/standalone only) assigns `Ev.Sequence = ++VegSequence` to events with
`Sequence == 0` (events arriving with a sequence only raise `VegSequence` to at least that value),
appends each event to `VegEventLog`, adds it to `VegOverlayByChunk[Pack(Ev.ChunkCoord)]` and marks the
chunk key dirty. No separate outbound queue exists: each syncing player's cursor over `VegEventLog` *is*
the queue (same design as Stage 1 ops).

On server start `RebuildVegLogFromSave` loads `v_*.exov` files (`ListSavedVegChunks` +
`LoadChunkVegEvents`), dedupes by `Sequence` (ignoring `Sequence == 0`), sorts ascending, sets
`VegSequence = max(Sequence)`, and replays the log into `UVegetationSubsystem::ApplyBaselineVegEvent` so
the live vegetation state matches the save before any player joins. New events therefore always get a
sequence above everything persisted; no sequence is reused within a slot.

Client state: the client keeps its own vegetation frontier, independent from terrain. Either a simple
ordered frontier (`LastVegSequence`: drop events with `Sequence != 0 && Sequence <= LastVegSequence`,
apply the rest in order, set frontier to max applied) or `FExoVegSyncTracker` (§6.4) which adds
out-of-order tolerance and gap detection inside a 256-sequence window. The integrator's stated
preference is the simple ordered frontier; both satisfy the same wire contract because the server
sends the log strictly in order.

## 4. Batching — `FExoVegBatcher` (`Networking/ExoVegBatcher.h/.cpp`)

Implemented, header-documented, static-only, no UE networking calls. Public constants:

| Constant | Value | Meaning |
| --- | --- | --- |
| `MaxEventsPerBatchCap` | 32 | Hard cap on events per RPC regardless of the request |
| `MinEventsPerBatch` | 1 | Floor for clamped requests |
| `EstimatedEventBytes` | 88 | Fixed conservative serialized size of one `FExoVegEvent` on the wire (RPC/UStruct/array overhead included; the fields themselves total ~70 bytes) |
| `HeaderBytes` | 24 | Allowance for `WorldSeed`, `First/LastSequence`, `bSyncBatch`, `BatchIndex/BatchCount`, array/struct headers |
| `BatchByteBudget` | 1100 | Byte budget for one `FExoVegEventBatch` RPC |
| `BudgetedEventsPerBatch` | 12 | `(1100 - 24) / 88 = 12` (24 + 12×88 = 1080 ≤ 1100; 13 events = 1168 > 1100) |

API:

```cpp
static void BuildBatches(const TArray<FExoVegEvent>& Events, uint32 WorldSeed, bool bSyncBatch,
                         int32 MaxEventsPerBatch, TArray<FExoVegEventBatch>& OutBatches);
static int32 EstimateEventBytes(const FExoVegEvent& Event);   // always EstimatedEventBytes (88)
static int32 EstimateBatchBytes(const FExoVegEventBatch& Batch); // HeaderBytes + sum of event estimates
static void FilterRelevantEvents(const TArray<FExoVegEvent>& Events, const FIntVector& ViewerChunk,
                                 int32 RelevancyRadiusChunks, TArray<FExoVegEvent>& OutEvents);
```

`BuildBatches` semantics (mirrors `FExoDeltaBatcher::BuildBatches`):

- `OutBatches` is reset first. Empty input → no batches (an empty batch is never emitted).
- Effective limit = `min(clamp(MaxEventsPerBatch, 1, 32), 12)`. The byte budget is always the binding
  limit (max 12 events per batch); the manager's request of 32 therefore yields 12-event batches:
  24 events → 2 batches (12 + 12), 25 events → 3 batches (12 + 12 + 1).
- Events are copied into **consecutive** slices in their original order, preserving every field and
  their `Sequence` values (for vegetation this preserves `Damage` → `Fell` → `Settled` order).
- Every batch receives `WorldSeed`, `bSyncBatch`, zero-based `BatchIndex`, `BatchCount` (per
  `BuildBatches` call, describing that slice — not the whole backlog), and `FirstSequence` /
  `LastSequence` taken from the first / last event of the batch. If a boundary event has
  `Sequence == 0` (unassigned; only offline/local use), that field falls back to the zero-based
  `BatchIndex`, like the terrain batcher.
- `EstimateBatchBytes(Batch)` = `24 + 88 * Batch.Events.Num()` (≤ 1080 for any batch produced by
  `BuildBatches`).
- `EstimateEventBytes` is deliberately a fixed per-event estimate regardless of which fields are set,
  so the budget arithmetic is predictable and testable.
- `FilterRelevantEvents(Events, ViewerChunk, RelevancyRadiusChunks, OutEvents)`: resets `OutEvents`,
  keeps events whose `ChunkCoord` is within exact **Chebyshev** distance ≤ `RelevancyRadiusChunks` of
  `ViewerChunk` (negative radius treated as 0; 64-bit deltas, no coordinate overflow), order preserved,
  no padding. `OutEvents` must not alias `Events`. It is implemented and ready but **not called by the
  Stage 2 flush loop** (broadcast, see §10).

## 5. RPC surface and manager API

All four new RPCs are **reliable** and declared on `AExoPlayerController` (integrator-owned
`Character/ExoPlayerController.*`). The names and payloads follow `STAGE_2_AUDIT.md` §2 and the calls
present in `World/ExoWorldManager.cpp`:

| RPC | Direction | Payload | Purpose / manager entry point |
| --- | --- | --- | --- |
| `Server_RequestAxeHit` | client → server (`WithValidation`) | Target plant `Id` (`uint64`), `EVegTargetKind`, hit point (world cm), hit direction, requested damage, cosmetic hit seed (`uint8`) — exact parameter types as declared in `ExoPlayerController.h` | Ask the server to validate one axe hit. Handler resolves the pawn and calls `AExoWorldManager::AuthoritativeAxeHit(TargetId, TargetKind, HitPoint, HitDirection, Damage, Seed, Requester)`. |
| `Server_RequestVegSync(uint32 ClientLastVegSequence)` | client → server (`WithValidation`) | Client's highest contiguous applied vegetation sequence (0 for a fresh join) | Ask for every vegetation event after `ClientLastVegSequence` plus `FExoVegSyncInfo`. Handler calls `AExoWorldManager::HandleVegSyncRequest(Requester, ClientLastVegSequence)`. Also used to recover from a gap or stalled sync. |
| `Client_ReceiveVegEventBatch(const FExoVegEventBatch& Batch)` | server → client | 1..12 confirmed events + `WorldSeed`, `FirstSequence`, `LastSequence`, `bSyncBatch`, `BatchIndex`, `BatchCount` | Both backlog/sync batches (`bSyncBatch = true`) and live batches (`false`). Sent by the manager's flush loop as `PC->Client_ReceiveVegEventBatch(Batch)`. |
| `Client_ReceiveVegSyncInfo(const FExoVegSyncInfo& Info)` | server → client | `WorldSeed`, `LatestSequence` (= `VegSequence`), `TotalEvents` (= `VegEventLog.Num()`), `bTruncated` | Summary sent when the backlog has been flushed (after the last sync batch), or immediately when there is nothing to send. Sent as `PC->Client_ReceiveVegSyncInfo(Info)`. |

Manager functions backing the contract (present in `World/ExoWorldManager.h/.cpp`):

```cpp
uint32 GetServerVegSequence() const;  // VegSequence
int32  GetVegLogCount() const;        // VegEventLog.Num()
void   AuthoritativeAxeHit(uint64 TargetId, EVegTargetKind TargetKind, const FVector& HitPoint,
                           const FVector& HitDirection, float Damage, uint8 Seed, AExoPlayerController* Requester);
void   HandleVegSyncRequest(AExoPlayerController* Requester, uint32 ClientLastVegSequence);
void   SubmitVegetationEvents(TArray<FExoVegEvent>& Events);   // server: assign sequences, log, dirty
void   ApplyClientVegBatch(const FExoVegEventBatch& Batch);     // client: forward deduped events to subsystem
void   SaveVegDirty();                                         // force flush of dirty v_*.exov files
```

Client handler rules (intended, mirroring the Stage 1 handlers):

- `Client_ReceiveVegBatch`: ignore while the client world is not ready; drop batches whose
  `WorldSeed != ObservedWorldSeed` (warning, once) or that contain no events; dedupe via the veg
  frontier or `FExoVegSyncTracker`; forward **only new events**, in batch order, to
  `AExoWorldManager::ApplyClientVegBatch(Batch)` (the manager itself drops wrong-seed/empty/authority
  calls); update `LastVegSequence`; if a gap is detected (`FirstSequence > frontier + 1` or tracker
  `NeedsResync`), request a veg sync from the frontier (throttled, one outstanding request).
- `Client_ReceiveVegSyncInfo`: adopt/validate `WorldSeed`; `LatestServerVegSequence =
  max(LatestServerVegSequence, Info.LatestSequence)`; store `TotalEvents`; if `Info.bTruncated`, log a
  warning and request a resync (truncation is never set in Stage 2); the veg sync is complete when the
  applied frontier reaches `LatestSequence` with no pending gap.
- The host's own events are never sent back to the host: `FlushNetQueues` skips
  `PC->IsLocalController()`; the authority applies vegetation changes locally through the subsystem
  before `SubmitVegetationEvents`.

`FExoVegEventBatch` ordering metadata (`FirstSequence`, `LastSequence`, `BatchIndex`, `BatchCount`)
allows the client to log/verify ranges; the authoritative per-event key is `FExoVegEvent::Sequence`.

## 6. Flows

### 6.1 Live event (authoritative axe hit / fall settled / support loss)

1. Client `AExoPlayerCharacter` (axe mode) traces the local deterministic plants via
   `UVegetationSubsystem::TraceAxeTarget`, plays the cosmetic swing, and calls
   `AExoPlayerController::RequestAxeHit(...)`; the PC sends `Server_RequestAxeHit(...)` (the host applies
   directly through `AExoWorldManager::AuthoritativeAxeHit`).
2. Server `AuthoritativeAxeHit` (manager) gate-keeps the request (§9), then calls
   `UVegetationSubsystem::AuthoritativeAxeHit(TargetId, Kind, HitPoint, Direction, ClampedDamage, Seed)`.
3. The subsystem mutates the authoritative plant, spawns/updates the damaged or falling tree actor,
   and produces events (`Damage`, and `Fell` at zero health) which it submits through
   `AExoWorldManager::SubmitVegetationEvents(Events)`.
4. `SubmitVegetationEvents` assigns `Sequence = ++VegSequence` to each event, appends to `VegEventLog`
   in emission order, records them in `VegOverlayByChunk` and marks `DirtyVegKeys` (persisted on the
   next autosave / manual save / `EndPlay` — see `VEGETATION_PERSISTENCE.md` §8).
5. When the server simulated fall finishes, `UVegetationSubsystem::HandleFallSettled` builds a
   `Settled` event with `SetFinalTransform(...)` (sets `Flags` bit 0) and submits it the same way. Its
   `Sequence` is greater than the `Fell` event's, so `VegEventLog` keeps `Fell` before `Settled`.
6. The next 20 Hz flush (`AExoWorldManager::FlushNetQueues`, `NetFlushInterval = 0.05 s`) sends the new
   log entries to each syncing remote player: up to 24 events are copied from
   `NextVegEventIndex`, `FExoVegBatcher::BuildBatches(Subset, WorldSeed, bSync, 32, Built)` produces
   batches of ≤ 12 events, each is sent as `Client_ReceiveVegEventBatch`, and the cursor advances by
   the subset size (see §6.2).
7. Clients dedupe, call `AExoWorldManager::ApplyClientVegBatch(Batch)`, which forwards
   `Batch.Events` to `UVegetationSubsystem::ApplyClientVegEvents`. The subsystem applies the event in
   order: `Damage` updates health/stage and hit effects; `Fell` starts the client-side fall playback
   (same deterministic curve/duration as the server) or switches the tree to a falling actor; `Settled`
   snaps the actor to `FinalLocation` / `FinalYaw/Pitch/Roll` and ends the playback; `ShrubRemoved`
   removes the shrub; `Unstable` updates the hint. Server-side fall timing is a simulation detail; the
   `Settled` event is the authoritative rest transform, so a client whose local playback ended earlier
   or later converges at `Settled`.

### 6.2 Server flush branch (as implemented in `AExoWorldManager::FlushNetQueues`)

`FlushNetQueues` runs every `NetFlushInterval = 0.05 s` when the net mode is not standalone, for each
non-local controller in `PlayerNetStates`:

```
if (State.bVegSyncRequested) {
    State.NextVegEventIndex = clamp(State.NextVegEventIndex, 0, VegEventLog.Num());
    VegBatchesThisFlush = 0;
    while (State.NextVegEventIndex < VegEventLog.Num()
           && VegBatchesThisFlush < MaxBatchesPerFlushPerPlayer /* 2 */) {
        Count  = min(24, VegEventLog.Num() - State.NextVegEventIndex);
        Subset = VegEventLog[NextVegEventIndex .. +Count);
        FExoVegBatcher::BuildBatches(Subset, WorldSeed, !State.bVegSyncInfoSent, 32, Built);
        for (Batch : Built) { PC->Client_ReceiveVegEventBatch(Batch); ++VegBatchesThisFlush; }
        State.NextVegEventIndex += Count;
    }
    if (State.NextVegEventIndex >= VegEventLog.Num() && !State.bVegSyncInfoSent) {
        PC->Client_ReceiveVegSyncInfo({ WorldSeed, VegSequence, VegEventLog.Num(), bVegLoggedTruncated });
        State.bVegSyncInfoSent = true;
    }
}
```

Consequences:

- `bSyncBatch = !bVegSyncInfoSent`: every batch sent before the sync summary is flagged as backlog
  (`true`), every batch after it is live (`false`). As in Stage 1, `BatchIndex`/`BatchCount` describe
  one `BuildBatches` call (one ≤ 24-event subset), not the whole backlog.
- A 24-event subset becomes exactly 2 batches (12 + 12) and consumes the per-flush batch allowance of
  `MaxBatchesPerFlushPerPlayer = 2`. Throughput is therefore up to **24 events per 50 ms per player**
  (≈ 480 events/s) — far above realistic vegetation event rates, and the backlog drains quickly
  (1000 events ≈ 2.1 s per player).
- The flush loop is identical in shape to the terrain loop (terrain: 22 ops per subset, up to 2
  batches, `bSync = !bSyncInfoSent`), just with the vegetation log/cursor/batcher. The two streams do
  not block or reorder each other; a client may receive terrain and vegetation batches interleaved.
- Backlog and live events form **one ordered stream** from `NextVegEventIndex`; new events appended
  while a backlog drains are picked up by the same cursor after the older ones, with `bSyncBatch =
  false` once the sync summary has been sent.
- Vegetation batches are sent only to players with `bVegSyncRequested == true` (set by
  `HandleVegSyncRequest`); a client that has not requested a veg sync yet receives nothing (no
  unsolicited events before its baseline request).

### 6.3 Late join / resync

1. Client connects; the replicated `ReplicatedSeed` reaches `AExoWorldManager::OnRep_ReplicatedWorld`
   → `InitializeAsClient` (local deterministic terrain + vegetation from the seed; the client never
   opens the save slot) and `UVegetationSubsystem::InitializeWorld(Seed, /*bAuthoritative*/ false)`.
2. Client PC initializes its veg sync state (veg frontier `0`, `bVegSyncInfoReceived = false`). On the
   first tick with the client world ready and no outstanding sync request, the PC sends
   `Server_RequestVegSync(LastVegSequence)` (0 on a fresh join, or its current frontier when
   re-requesting).
3. Server `HandleVegSyncRequest(Requester, ClientLastVegSequence)`:
   - `NextVegEventIndex = FindFirstVegIndexAfter(VegEventLog, ClientLastVegSequence)` (binary search:
     first event with `Sequence > ClientLastVegSequence`; 0 if `ClientLastVegSequence == 0`);
   - `bVegSyncRequested = true`, `bVegSyncInfoSent = false`;
   - if nothing remains (`NextVegEventIndex >= VegEventLog.Num()`), `Client_ReceiveVegSyncInfo` is
     sent immediately and `bVegSyncInfoSent = true`.
4. `FlushNetQueues` (next 20 Hz tick) streams the backlog from that index: `bVegSyncBatch = true`
   batches of ≤ 12 events, strictly in `VegEventLog` order, at most 24 events per flush; when the
   cursor reaches the end it sends `Client_ReceiveVegSyncInfo { WorldSeed, LatestSequence =
   VegSequence, TotalEvents = VegEventLog.Num(), bTruncated = false }` and sets `bVegSyncInfoSent`.
   Events submitted during the drain are appended and sent after the older ones, now with
   `bSyncBatch = false`.
5. Client receives each batch in order: dedupe/frontier check → new events →
   `ApplyClientVegBatch` → `UVegetationSubsystem::ApplyClientVegEvents`. The subsystem establishes
   baseline state:
   - For an already-settled tree the backlog contains `Damage…`, `Fell`, `Settled`; the actor is
     created/placed directly at the `Settled` final transform (no need to replay the fall animation
     for a fall that happened minutes ago; the subsystem may skip live-effect playback when
     `Batch.bSyncBatch` is true, or simply converge at `Settled`);
   - For a tree that is still falling server-side at join time, the backlog contains `Fell` only; the
     client shows the tree falling (or snaps to the deterministic resting pose) and later receives the
     live `Settled` batch with the authoritative final transform and snaps to it;
   - For a standing damaged tree, the last `Damage` event sets health/stage/notch;
   - `ShrubRemoved` hides the shrub.
   The `Fell` → `Settled` order is never inverted because both are appended to `VegEventLog` in
   emission order and all batches are consecutive slices delivered over reliable ordered RPCs.
   If a `Settled` ever arrives without a preceding `Fell` (possible only with a future compacted
   baseline or if `Fell` is dropped), the client must still spawn/place the rested tree at the
   `Final*` transform.
6. Sync completion: when `LastVegSequence >= LatestServerVegSequence` (from the veg sync info) and no
   gap is pending, the veg sync is complete. Until then, HUD/debug may show vegetation sync as
   pending; gameplay continues (vegetation is cosmetic until the tables/props arrive).
7. Gap/stall recovery: if the frontier does not advance, or a batch has `FirstSequence > frontier + 1`
   (or `FExoVegSyncTracker::NeedsResync()` is set), the PC re-sends
   `Server_RequestVegSync(LastVegSequence)` from the contiguous frontier (throttled to one outstanding
   request, e.g. ≥ 1 s apart). `HandleVegSyncRequest` simply repositions the server cursor, so repeated
   requests are cheap. World change (`RegenerateWorld`) resets both sides' veg logs, frontier and sync
   flags, and the client re-requests from 0 after re-initialising with the new seed.
8. `FExoVegSyncInfo::bTruncated` is always false in Stage 2; no log cap is enabled. If a future cap
   sets it, the client must treat the history below the truncation point as missing and rely on a
   compacted baseline (see §10), exactly like the terrain truncation plan.

### 6.4 `FExoVegSyncTracker` (optional, `Networking/ExoVegSyncTracker.h`)

Header-only value type mirroring `FExoNetSyncTracker` for `FExoVegEventBatch`; no UE networking calls,
no globals, single-thread use. API highlights:

| Member | Meaning |
| --- | --- |
| `Reset()` / `Reset(uint32 InWorldSeed, uint32 InitialFrontier = 0)` | Clear state; optionally pin the seed and set the contiguous frontier (0 for a fresh world). |
| `bool AcceptBatch(const FExoVegEventBatch&, TArray<FExoVegEvent>& OutNewEvents)` | Resets `OutNewEvents`, returns only events not applied before, in batch order. Empty batch → `false`. Seed mismatch → `false` + `NeedsResync`. A sequence gap still returns the new events and sets `NeedsResync`. |
| `GetLastAppliedSequence()` / `GetLatestSeenSequence()` | Contiguous frontier / highest sequence seen. |
| `NeedsResync()` / `RequestResync()` / `ClearNeedsResync()` | Sticky gap/seed/truncation flag and owner-driven set/clear. |
| `HasPendingGap()` / `GetOldestMissingSequence()` / `CountBufferedSequences()` | Gap introspection for HUD/resync decisions. |
| `IsSequenceApplied(uint32)` | Dedupe query. |

Window: 256 sequences above the frontier, 4 × 64-bit words; events with `Sequence == 0` are treated as
unsequenced (always returned, never tracked), same as the terrain tracker. A simple ordered frontier
is sufficient for the strictly ordered server stream described above; the tracker is there for gap
detection, out-of-order tolerance and unit tests, and can be swapped in without changing the wire
format. Both trackers are independent — do not feed terrain sequences into the veg tracker or vice
versa.

## 7. Server authority and anti-cheat

Implemented gate-keeping on the authority (`AExoWorldManager::AuthoritativeAxeHit`, as present in
`World/ExoWorldManager.cpp`):

- Authority and readiness: returns immediately unless `HasAuthority()`, world ready, `TargetId != 0`,
  and `UVegetationSubsystem` is initialised.
- Per-controller rate limit: at least **0.12 s** between axe requests (`LastAxeRequestTime`). The
  timestamp is refreshed before the later checks, so a request rejected for range/finiteness still
  consumes its slot (prevents a request flood from being a free probe loop).
- Reach: the requester's eye (pawn location + 60 cm up) must be within **480 cm** of the claimed
  `HitPoint` (server-side pawn position, never a client-supplied origin). Out-of-range requests are
  dropped (Verbose log).
- Input sanity: `Damage` must be finite, `HitPoint`/`HitDirection` must be finite (`ContainsNaN`
  checks); `Damage` is clamped to **1..60**; a zero-length direction falls back to forward.
- The authoritative effect is computed only by `UVegetationSubsystem::AuthoritativeAxeHit(TargetId,
  Kind, HitPoint, Direction, ClampedDamage, Seed)`: it resolves the plant from the deterministic
  registry, verifies kind/species/state and hit validity (standing tree/shrub, living, reachable hit
  point), applies the health change, and returns `false` without emitting events when the hit is
  rejected. Clients never send events, health values, final transforms, sequence numbers or chunk
  coordinates.
- **Server-assigned identity:** `SubmitVegetationEvents` discards/ignores client intent state and
  assigns `Sequence`; `Cause`, `FallYawDegrees`, `Settled` transforms and `Flags` are produced by the
  server subsystem (fall simulation + terrain sampling), never taken from a client message.
- **Transport validation:** `Server_RequestAxeHit` / `Server_RequestVegSync` are `WithValidation`
  (parameter bounds like `TargetId != 0`, finite floats, damage range) and repeat the checks inside the
  manager. `Client_ReceiveVegEventBatch` tolerates duplicates, stale/wrong-seed/empty batches.
- **Client trust boundary:** incoming batches are dropped when the world is not ready or
  `Batch.WorldSeed != WorldSeed`; already-applied sequences are skipped before reaching the
  subsystem. A client cannot be tricked into applying events for another seed or re-applying old ones.
- **Persistence validation:** `SaveChunkVegEvents` re-validates count, chunk coordinates and
  finiteness before writing; a malformed event never reaches disk.

Planned hardening (not implemented in Stage 2):

- Derive damage and fall eligibility on the server from the equipped axe and tree species instead of
  accepting a clamped client `Damage`; reject hits when no axe is equipped or the player is dead /
  frozen.
- Per-target cooldown and line-of-sight checks against terrain/other trees; clamp `HitPoint` to the
  target's trunk/shrub bounds rather than trusting any point within 480 cm of the eye.
- Token-bucket per-controller rate limits (burst + sustained) for axe hits and sync requests, plus a
  global cap on support-loss events per confirmed dig (one large collapse should not emit hundreds of
  events in one tick).
- `_Validate` bodies that reject malformed parameters before deserialisation work.
- Veg log cap (`MaxVegLogEvents`) with `bTruncated = true` and the compacted baseline path (§10).

## 8. Bandwidth and CPU estimates

- One batch: 24-byte header allowance + 12 × 88 = **1080 bytes** estimated worst-case (actual event
  payload ≈ 70 bytes + UE struct/array headers, so the estimate is conservative).
- Live steady state: one axe hit on a tree = one `Damage` event (~1 batch only if alone; batchers
  coalesce pending events in the flush window). Felling a tree adds `Fell` + later `Settled` (2 more
  events). A typical hit is well under 200 bytes on the wire.
- Backlog drain: up to 2 batches per 50 ms per player = ~2.2 KB per flush ≈ 43 KB/s worst case while
  draining; a 1000-event log drains in ~42 flushes (≈ 2.1 s) per player.
- Server CPU per flush is trivial: copying ≤ 24 events and slicing them into 2 batches per syncing
  player, at 20 Hz. Relevancy filtering for 64 players is O(players × pending events) when enabled.
- Memory: each `FExoVegEvent` lives in `VegEventLog` plus a copy in `VegOverlayByChunk` for dirty
  chunks; the log grows by one entry per emitted event for the lifetime of the session (see §10).

## 9. Ordering, duplicates and gaps (summary)

| Situation | Behaviour (server log + intended client handling) |
| --- | --- |
| Same batch delivered twice / event already applied | Sequence ≤ frontier (or already in the tracker window) → skipped; nothing re-applied. |
| `Fell` and `Settled` in the same batch or consecutive batches | Applied in order: `Fell` starts the fall, `Settled` snaps to the final transform; order is preserved by consecutive slicing and reliable ordered RPCs. |
| Late join while a tree is still falling | Backlog contains `Fell` only; the client starts/snap-shows the fall and converges when the live `Settled` arrives. |
| `Settled` without a preceding `Fell` (only possible with future baselines/compaction) | Client places the rested tree directly at the `Final*` transform. |
| Batch arrives with `FirstSequence > frontier + 1` | Events still applied (world stays as close as possible), resync requested from the frontier (throttled); tracker sets `NeedsResync`. |
| Client frontier behind after reconnect to the same server | Server session log is monotonic and complete; `Server_RequestVegSync(frontier)` returns everything after it. After a server restart the log is rebuilt from `v_*.exov` with the same sequences (`VegSequence = max saved`), so a client from the previous session can also continue from its frontier if the slot was saved (unsaved tail events are lost with the server crash, like terrain). |
| World seed changes (`RegenerateWorld`) | Replicated seed change → client re-initialises world + vegetation, resets veg frontier/sync flags, requests from 0; server clears `VegEventLog`, `VegSequence`, overlays and dirty keys. |
| Event with `Sequence == 0` | Should not occur from a server (`SubmitVegetationEvents` assigns sequences); treated as unsequenced by the tracker and ignored by the server's save rebuild. |
| Batch `WorldSeed` mismatch | Dropped before apply; the tracker flags `NeedsResync`; when the replicated seed itself changed, the client re-initialises from the new seed. |

## 10. Scaling to 64 players (roadmap)

Stage 2 (like Stage 1) is a **broadcast** design: every player with `bVegSyncRequested` receives every
event from its cursor onward. This is intentional for the small co-op target and keeps the Stage 2
protocol simple. The data model already supports the 64-player steps:

1. **Per-viewer relevancy (helper implemented, not wired).** `FExoVegBatcher::FilterRelevantEvents`
   keeps events by owning chunk within a Chebyshev radius of the viewer's chunk. The flush loop would
   pass a viewer chunk derived from the authoritative pawn position (never from a client-supplied
   value) with **one extra chunk of margin**: `Settled::FinalLocation` and visible fall arcs of trees
   owned by a neighbouring chunk can extend into the viewer's chunks, and terrain-support events near a
   chunk border can affect plants the viewer can see. A simple per-player cursor cannot skip
   out-of-radius events without creating artificial gaps; the production scheduler keeps per-player
   sync/live queues, treats "applied or permanently out of interest" as the frontier, and on chunk
   boundary transitions sends the relevant backlog for newly entered chunks (events are idempotent, so
   re-sending them is safe). All events are still persisted globally, regardless of who was nearby.
2. **Compaction / baseline (biggest win for vegetation).** Unlike terrain carves, vegetation events
   are state transitions of independent plants, so superseded events can be folded without losing
   final state: per plant, the latest `Damage` (or `Fell`/`Settled`/`ShrubRemoved`) dominates older
   `Damage`/`Unstable` entries. A periodic compactor can rewrite a compacted baseline (e.g. one
   "current state" record per modified plant per chunk) with a `BaselineSequence`, drop folded events
   from `VegEventLog` and from the `v_*.exov` files (new format version), and start late joiners from
   that baseline (`FExoVegSyncTracker::Reset(Seed, BaselineSequence)`), with `Info.bTruncated`/
   `LatestSequence` keeping the contract. This bounds memory/disk/backlog by the number of modified
   plants rather than the number of axe hits.
3. **Packed wire format.** The 88-byte estimate is deliberately conservative. A dedicated packed
   event (varint `Id` delta or 64-bit raw; chunk coord implied by the owning plant when derivable;
   floats quantised or half-precision; `FinalLocation` as chunk-relative quantised vector) could reach
   ~48–60 bytes and raise the batch limit to ~16–18 events per 1100-byte budget. The disk format stays
   full-precision v1 until a file version v2 is introduced; adjust `EstimatedEventBytes` and tests
   together.
4. **Backpressure and budgets.** Per-player byte/token budget per tick, at most 1–2 KB per 50 ms per
   player (already the effective ceiling: 2 batches × 1080 bytes), round-robin scheduling across
   players so one player's backlog cannot starve others, and a cap on `VegEventLog` length
   (`MaxVegLogEvents`) with `FExoVegSyncInfo::bTruncated = true` feeding the baseline path.
5. **Event flood control at the source.** Support-loss sweeps after a large collapse can emit many
   events in one tick; coalesce per plant (only the final state per tick, e.g. `Fell(SupportLost)` for
   a tree, one `ShrubRemoved` per shrub) and rate-limit support-loss events per dig. Since replays are
   order-dependent only per plant, coalescing within one tick preserves semantics.
6. **Transport alternative.** `FFastArraySerializer` items for the event log would give built-in
   reliability, per-connection ack and delta compression; the batcher/tracker logic is independent of
   the transport and would remain the unit-tested core.

## 11. Implemented vs planned

| Area | Implemented (this module / Stage 2 tree) | Planned / integrator-owned |
| --- | --- | --- |
| Event payloads | `FExoVegEvent`, `FExoVegEventBatch`, `FExoVegSyncInfo`, enums (contract) | Stage 4 event types `LogCreated`/`TreeDestroyed` |
| Batching | `FExoVegBatcher::BuildBatches` (≤ 12 events by 1100-byte budget, ≤ 32 requested cap), `EstimateEventBytes` (88), `EstimateBatchBytes`, `FilterRelevantEvents` | Packed event wire format; adaptive budget |
| Client sync state | Optional `FExoVegSyncTracker` (dedupe, 256-sequence window, gap flag) | PC-side simple frontier or tracker wiring + HUD/status (integrator) |
| Server authority | `AExoWorldManager`: `VegSequence`/`VegEventLog`, `SubmitVegetationEvents`, `AuthoritativeAxeHit` (0.12 s cooldown, 480 cm reach, damage clamp 1..60, finite checks), `HandleVegSyncRequest`, 20 Hz veg flush branch, `SaveVegDirty`; subsystem validates target/health | Tool-stat damage, per-target cooldown, LOS, token buckets, sync throttling, event coalescing, log cap |
| RPC surface | Manager calls `Client_ReceiveVegEventBatch` / `Client_ReceiveVegSyncInfo` and exposes the handler entry points | `AExoPlayerController` declarations/bodies for the four veg RPCs and client handler state (integrator) |
| Late join | Server backlog cursor from `FindFirstVegIndexAfter(VegEventLog, ClientLastVegSequence)`, sync batches flagged `bSyncBatch=true`, sync info last | Relevancy-ordered sync, baseline snapshot for late joiners, party HUD indicators |
| Persistence | `v_*.exov` format v1 + manifest v4 (`VEGETATION_PERSISTENCE.md`) | Compacted baseline file format, async save worker |
| Scaling | Broadcast to all syncing players; `FilterRelevantEvents` ready | Per-viewer relevancy + interest transitions, compaction, packed batches, 64-player soak tests |

## 12. What was and was not verified

- **Done here:** code written against the Stage 2 contracts (`ExoVegEvents.h`) and the integrator's
  current `AExoWorldManager` usage (the exact `FExoVegBatcher::BuildBatches(Subset, WorldSeed,
  !State.bVegSyncInfoSent, 32, Built)` call and persistence calls in `World/ExoWorldManager.cpp`);
  constants and layouts documented from the actual constants in the headers.
- **Not done here:** no UBT build, no PIE/listen-server/dedicated-server run, no multi-client network
  test, no bandwidth measurement, and no unit test execution (the integrator builds and Agent 8 runs
  the self-test/network checks). Statements about client-side play/snap behavior describe the intended
  subsystem contract (`UVegetationSubsystem::ApplyClientVegEvents`) and the RPC flow the manager expects;
  confirm the final `AExoPlayerController` wiring and subsystem implementation against this document
  after integration.
