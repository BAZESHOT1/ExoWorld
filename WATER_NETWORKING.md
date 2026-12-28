# ExoWorld Stage 3 — Water Networking

Event model, batching, replication and late-join design for Stage 3 water. Companion to
`NETWORKING.md` (Stage 1 terrain protocol, unchanged), `VEGETATION_NETWORKING.md` (Stage 2
vegetation, unchanged) and `WATER_PERSISTENCE.md` (`w_*.exow` storage, journal rebuild).

**Core rule (same as Stage 1/2):** the server owns the truth. Clients generate the baseline
hydrology/terrain locally from the shared `WorldSeed`, run the water simulation locally for visual
continuity, and receive compact *confirmed* water events from the server. In Stage 3 clients never
send water edits — debug fill/drain/dam commands are host-only console commands; player-facing
water building/valves are Stage 4 and will use validated client-intent RPCs modelled on
`Server_RequestDig` / `Server_RequestAxeHit`.

## 1. Scope and status

| File | Role | Status |
| --- | --- | --- |
| `Source/ExoWorld/Water/ExoWaterTypes.h` | `FExoWaterEvent`, `FExoWaterEventBatch`, `FExoWaterSyncInfo`, `EExoWaterEventType`, stats/debug types | contract, unchanged |
| `Source/ExoWorld/Networking/ExoWaterBatcher.h/.cpp` | **Implemented here:** byte-budgeted batch splitter, size estimates, relevancy filter | implemented |
| `Source/ExoWorld/World/ExoWorldManager.h/.cpp` | **Implemented here:** water journal (`WaterSequence`, `WaterEventLog`, `WaterOverlayByChunk`, `DirtyWaterKeys`), `SubmitWaterEvents`, `HandleWaterSyncRequest`, `ApplyClientWaterBatch`, `SaveWaterDirty`, water branch of `FlushNetQueues`, journal rebuild + `RebuildDeltasFromPersistence` hook | implemented |
| `Source/ExoWorld/Character/ExoPlayerController.h/.cpp` | **Implemented here:** `Server_RequestWaterSync`, `Client_ReceiveWaterEventBatch`, `Client_ReceiveWaterSyncInfo`, client water sync state + retry, Stage 3 console commands | implemented |
| `Source/ExoWorld/Character/ExoHUD.h/.cpp` | **Implemented here:** main HUD water line + client `WaterNet` line, debug view 9 `Water` (`CollectDebugCells`, velocity arrows, barriers, active region bounds) | implemented |
| `Source/ExoWorld/Water/ExoWaterSimulation.h/.cpp` | Agent A2: emits events through `DrainPendingEvents` (authority), applies confirmed events via `ApplyConfirmedEvents`, `CaptureChunkDelta`/`ApplyChunkDelta`/`RebuildDeltasFromPersistence` | subsystem API referenced; owned by A2 |
| `Source/ExoWorld/Water/ExoHydrology.h/.cpp` | Agent A3: deterministic baseline (pure function of seed+position, never replicated) | not networked |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | Self-test checks (see §11; not added here, Tests are owned by A3) | not owned by this module |

**Verification note:** this module was compiled against the Stage 3 contract headers; runtime checks
(listening server + late-join client, dedicated server, 64-player soak) belong to the integrator.

## 2. Event model

`FExoWaterEvent` is a small fixed-shape struct used both for replication and for the in-memory
journal. It is not the persisted format (persistence is delta-based, see `WATER_PERSISTENCE.md`).

| Field | Type | Meaning |
| --- | --- | --- |
| `Sequence` | `uint32` | Assigned by the server from the independent `WaterSequence` counter; `0` = unassigned (offline/local only) |
| `Type` | `uint8` | `EExoWaterEventType` (table below) |
| `Cell` | `FIntVector` | Primary 1 m water cell; also the owning-chunk key (`ExoWater::CellToChunkCoord(Cell)`) for overlay/dirty/relevancy |
| `CellB` | `FIntVector` | Secondary cell (region connected/disconnected) |
| `VolumeCm3` | `float` | Cell volume for `WaterCellsDelta`; surface Z (cm) for `WaterLevelChanged`/`WaterFlowChanged` |
| `Value` | `float` | Barrier add (1) / remove (0) for `WaterBarrierDelta`; flow speed for flow events; radius cm for dam created/destroyed; reserved (0) for cell deltas |
| `RegionId`, `RegionIdB` | `uint16` | Region ids for connected/disconnected events |
| `Cause` | `uint8` | Barrier kind for `WaterBarrierDelta`; free-form cause otherwise |
| `Flags` | `uint8` | Reserved, currently 0 |

Event types (`EExoWaterEventType` in `Water/ExoWaterTypes.h`):

| Value | Name | Populated fields | Consumer effect on client |
| --- | --- | --- | --- |
| 1 | `WaterTerrainChanged` | `Cell` | Advisory: terrain edit affects hydrology/solids in this cell; subsystem re-reads solids |
| 2 | `WaterFlowChanged` | `Cell`, `VolumeCm3`=surface Z, `Value`=speed | Flow hint (visual/debug) |
| 3 | `WaterVolumeChanged` | `Cell`, `VolumeCm3` | Single-cell volume update |
| 4 | `WaterRegionConnected` | `RegionId`, `RegionIdB`, `Cell` | Region merge (advisory) |
| 5 | `WaterRegionDisconnected` | `RegionId`, `RegionIdB`, `Cell` | Region split (advisory) |
| 6 | `WaterDamCreated` | `Cell` (dam centre), `Value`=radius cm | Dam bookkeeping/visual |
| 7 | `WaterDamDestroyed` | `Cell`, `Value`=radius cm | Dam removed |
| 8 | `WaterLevelChanged` | `Cell`, `VolumeCm3`=surface Z, `Value`=speed | Level hint |
| 9 | `WaterCellsDelta` | `Cell`, `VolumeCm3` (absolute volume, cm³) | **Authoritative cell state**: set cell volume (0 = drained baseline cell) |
| 10 | `WaterBarrierDelta` | `Cell`, `Cause`=barrier kind, `Value`=1 add / 0 remove | **Authoritative barrier state**: add/remove barrier cell |
| 11 | `WaterRegionReset` | `ChunkCoord`-like `Cell` | Reset region to baseline (reserved for compaction/resync) |

The persisted deltas map one-to-one onto two event types: every saved cell record becomes a
`WaterCellsDelta`, every saved barrier record becomes a `WaterBarrierDelta` with `Value = 1`,
`Cause = Kind`.

`FExoWaterEventBatch` (one reliable RPC): `Events[]`, `WorldSeed`, `FirstSequence`, `LastSequence`,
`bSyncBatch`, zero-based `BatchIndex` / `BatchCount` (1 when a single batch).

`FExoWaterSyncInfo` (frontier summary): `WorldSeed`, `LatestSequence`, `TotalEvents`,
`bTruncated`.

## 3. Sequence and journal design

Stage 3 adds a third independent stream; Stage 1/2 streams are untouched:

| | Terrain (Stage 1) | Vegetation (Stage 2) | Water (Stage 3) |
| --- | --- | --- | --- |
| Record | `FExoDigOp` | `FExoVegEvent` | `FExoWaterEvent` |
| Sequence counter | `ServerSequence` | `VegSequence` | `WaterSequence` |
| In-memory log | `OpLog` | `VegEventLog` | `WaterEventLog` |
| Batch type | `FExoDeltaBatch` | `FExoVegEventBatch` | `FExoWaterEventBatch` |
| Sync summary | `FExoWorldSyncInfo` | `FExoVegSyncInfo` | `FExoWaterSyncInfo` |
| Batcher | `FExoDeltaBatcher` | `FExoVegBatcher` | `FExoWaterBatcher` |
| Persistence files | `c_*.exod` | `v_*.exov` | `w_*.exow` |
| Client frontier (PC) | `LastReceivedSequence` | `LastReceivedVegSequence` | `LastReceivedWaterSequence` |
| RPCs | 4 Stage 1 RPCs | 4 Stage 2 RPCs | 3 Stage 3 RPCs (§5) |

Server side (`AExoWorldManager`):

- `WaterSequence` — monotonic sequence counter (starts at 0 per authoritative world init; reset to
  `N` when the journal is rebuilt from saved deltas after restart, see `WATER_PERSISTENCE.md` §8).
- `WaterEventLog` — `TArray<FExoWaterEvent>` in strictly ascending `Sequence` order.
- `WaterOverlayByChunk` — `TMap<int64, TArray<FExoWaterEvent>>` keyed by
  `FExoChunkKey::Pack(ExoWater::CellToChunkCoord(Ev.Cell))`; feed for persistence dirty tracking and
  diagnostics.
- `DirtyWaterKeys` — chunk keys touched since the last `SaveWaterDirty_Internal`.
- `bWaterLoggedTruncated` — set when the journal cap trimmed the oldest events.

**Event sources.** The simulation subsystem queues events internally; `AExoWorldManager::Tick`
calls `Water->DrainPendingEvents(Evs)` on every peer (authority and clients, because the subsystem
ticks locally), but only the authority calls `SubmitWaterEvents(Evs)`. Client-side pending events
are discarded — clients only apply confirmed server events.

**`SubmitWaterEvents(TArray<FExoWaterEvent>& Events)`** (authority only): for every event, assign
`Sequence = ++WaterSequence` when 0 (otherwise `WaterSequence = max(WaterSequence, Sequence)`),
append to `WaterEventLog`, append to `WaterOverlayByChunk[chunk key]`, add the chunk key to
`DirtyWaterKeys`, then trim the journal if needed. Replication is time-sliced in `FlushNetQueues`.

**Journal cap / truncation.** Water events are more numerous than dig/veg events, so the in-memory
journal is bounded: `MaxWaterEventLogEvents = 50,000` (`ExoWorldManager.cpp`). When exceeded, the
oldest `Num - 50,000 + 4,096` events are dropped, every player's `NextWaterEventIndex` is rebased by
the dropped count (clamped at 0), and `bWaterLoggedTruncated = true`. `WaterOverlayByChunk` is not
trimmed (bounded by touched chunks; persistence uses subsystem state, not the overlay). The journal
is only a replication backlog; saved `w_*.exow` deltas are the source of truth.

**Restart.** After a server restart, `RebuildWaterLogFromSave()` synthesizes one event per saved
delta record (cells then barriers, chunks sorted X/Y/Z) with fresh sequences `1..N` (the same
deterministic order every time) and `WaterSequence = N`. Sequence numbers are not persisted for
water. Clients resync from 0 after a world (re)init; see `WATER_PERSISTENCE.md` §8.

## 4. Batching (`FExoWaterBatcher`)

Mirror of `FExoVegBatcher` with water-specific constants (all public, usable by tests):

| Constant | Value | Meaning |
| --- | --- | --- |
| `MaxEventsPerBatchCap` | 24 | hard cap on events per reliable RPC |
| `EstimatedEventBytes` | 64 | conservative per-event wire estimate (payload ≈ 43 bytes: 4+1+12+12+4+4+2+2+1+1, padded for UStruct/property/array overhead) |
| `HeaderBytes` | 24 | batch/struct/array header allowance |
| `BatchByteBudget` | 1100 | serialized byte budget per batch (far below the 64 KB RPC limit) |
| `BudgetedEventsPerBatch` | 16 | `(1100 - 24) / 64`; the binding limit (16 < 24) |

- `BuildBatches(Events, WorldSeed, bSyncBatch, DesiredMaxEventsPerBatch, OutBatches)`:
  - resets `OutBatches`; empty input → no batches (never an empty batch);
  - effective events per batch = `min(clamp(DesiredMaxEventsPerBatch, 1, 24), 16)`;
  - consecutive slices, order and every event field (including `Sequence`) preserved;
  - `BatchIndex` 0..`BatchCount-1`, `BatchCount = ceil(N / effective)`;
  - `FirstSequence` / `LastSequence` from the boundary events; a boundary `Sequence == 0` falls
    back to the zero-based `BatchIndex` (same rule as `FExoDeltaBatcher`/`FExoVegBatcher`);
  - sets `WorldSeed` and `bSyncBatch` on every batch.
- `EstimateEventBytes(Event)` returns the fixed 64-byte estimate;
  `EstimateBatchBytes(Batch)` returns `24 + 64 * Events.Num()`.
- `FilterRelevantEvents(Events, CenterChunk, RadiusChunks, OutEvents)`: keeps events whose owning
  chunk `ExoWater::CellToChunkCoord(Event.Cell)` is within Chebyshev distance `<= RadiusChunks`
  (negative → 0) of `CenterChunk`; 64-bit math, order preserved, no padding. It is a building block
  for future relevancy-scoped replication; the default Stage 3 server is authoritative for the
  whole world and streams the complete journal to every synced client (water deltas are small and
  the journal is regenerated from a small number of edited chunks).

## 5. RPC contract (`AExoPlayerController`)

| RPC | Direction / kind | Payload | Server / client handler |
| --- | --- | --- | --- |
| `Server_RequestWaterSync(uint32 LastWaterSequence)` | Client → Server, Reliable, WithValidation | client's water frontier | Validate returns true. Impl → `Manager->HandleWaterSyncRequest(this, LastWaterSequence)` |
| `Client_ReceiveWaterEventBatch(const FExoWaterEventBatch& Batch)` | Server → Client, Reliable | ordered batch | seed check → order/duplicate filter by `LastReceivedWaterSequence` → `Manager->ApplyClientWaterBatch(Filtered)` |
| `Client_ReceiveWaterSyncInfo(const FExoWaterSyncInfo& Info)` | Server → Client, Reliable | frontier summary | seed check → record `LatestWaterSequence`, `TotalWaterEvents`, `bTruncated`; mark complete when frontier ≥ latest |

Client state (`AExoPlayerController`): `ObservedWaterSeed`, `LastReceivedWaterSequence`,
`LatestWaterSequence`, `TotalWaterEvents`, `WaterEventsReceived`, `WaterBatchesReceived`,
`bWaterSyncRequested`, `bWaterSyncComplete`, `bWaterSyncInfoReceived`,
`LastWaterSyncRequestTimeSeconds`, `LastWaterSyncProgressTimeSeconds`. All are reset by
`ResetWaterSyncState(Seed)` (also called from `ResetSyncState` / `ResetVegSyncState`, i.e. whenever
the world seed changes or the world is regenerated). Public getters: `GetLastReceivedWaterSequence`,
`IsWaterSyncComplete` (true on authority), `GetWaterEventsReceived`, `GetWaterBatchesReceived`,
`GetLatestWaterSequence`, `HasPendingWaterSyncRequest`.

Server per-player state (`AExoWorldManager::FExoPlayerNetState`):
`NextWaterEventIndex`, `bWaterSyncRequested`, `bWaterSyncInfoSent` (independent from the terrain
and vegetation cursors in the same struct).

**Client application rules (`Client_ReceiveWaterEventBatch_Implementation`):**

1. Ignore when the world manager is missing/not ready (Verbose log).
2. `Batch.WorldSeed != Manager->GetWorldSeed()` → Warning, ignore the batch.
3. If `ObservedWaterSeed != seed`, reset the water sync state first.
4. Empty batch → return. Otherwise count the batch (`WaterBatchesReceived++`).
5. Keep events with `Sequence == 0` (unsequenced, always pass) or `Sequence > LastReceivedWaterSequence`;
   drop everything else (duplicates from overlapping sync/live batches or retries).
   This relies on reliable, ordered RPCs and strictly increasing sequences in a batch.
6. `LatestWaterSequence = max(LatestWaterSequence, Batch.LastSequence, highest accepted sequence)`.
   If no event passed, mark complete when `bWaterSyncInfoReceived && LastReceivedWaterSequence >=
   LatestWaterSequence` and return.
7. Advance `LastReceivedWaterSequence` to the highest accepted sequence, fill the filtered batch
   (`FirstSequence`, `LastSequence`, batch metadata), add to `WaterEventsReceived`, update
   `LastWaterSyncProgressTimeSeconds`.
8. `Manager->ApplyClientWaterBatch(Filtered)` → `Water->ApplyConfirmedEvents(Batch.Events)` in order
   (authority/ready/seed checks repeated in the manager). The subsystem applies absolute volumes and
   barrier add/remove per event; ordering matters (later deltas for the same cell win).
9. After applying, `bWaterSyncComplete = bWaterSyncInfoReceived && LastReceivedWaterSequence >=
   LatestWaterSequence` (live events may push the frontier past the sync summary).

**Client sync info (`Client_ReceiveWaterSyncInfo_Implementation`):** seed/readiness check;
`LatestWaterSequence = max(...)`, `TotalWaterEvents = Info.TotalEvents`, `bWaterSyncInfoReceived =
true`, `bWaterSyncComplete = LastReceivedWaterSequence >= Info.LatestSequence`, progress time
updated. `Info.bTruncated` is logged (HUD shows the state; a truncated info is informational —
delta replay from the synthesized/full journal still converges).

## 6. Sync / late-join flow

Each client syncs the three streams strictly in order: **terrain → vegetation → water**. The PC
only starts the next stream after the previous one reported completion, so confirmed water deltas
are never applied on top of missing terrain edits or vegetation state.

1. Client joins. `AExoWorldManager` replicates seed + slot → `InitializeAsClient` → chunk subsystem
   and `Water->InitializeWorld(Seed, /*authoritative*/ false)` (client-side local prediction uses
   the deterministic baseline only).
2. `UpdateWorldSync`: `Server_RequestWorldSync(0)`; terrain batches + `Client_ReceiveSyncInfo` until
   `IsSyncComplete()`.
3. `UpdateVegSync`: `Server_RequestVegSync(0)`; vegetation batches + `Client_ReceiveVegSyncInfo`
   until `IsVegSyncComplete()`.
4. `UpdateWaterSync` (called every Tick after `UpdateVegSync`): when world + water subsystem are
   ready and `IsVegSyncComplete()`, and `!bWaterSyncRequested`, send
   `Server_RequestWaterSync(LastReceivedWaterSequence)` (0 on a fresh join) and log.
5. Server `HandleWaterSyncRequest(Requester, ClientLastWaterSeq)`:
   - finds/creates the player's `FExoPlayerNetState`, sets
     `NextWaterEventIndex = FindFirstWaterIndexAfter(WaterEventLog, ClientLastWaterSeq)` (binary
     search: first index with `Sequence > ClientLastWaterSeq`), `bWaterSyncRequested = true`,
     `bWaterSyncInfoSent = false`;
   - if already caught up (`NextWaterEventIndex >= WaterEventLog.Num()`), immediately sends
     `Client_ReceiveWaterSyncInfo` with `LatestSequence = WaterSequence`, `TotalEvents =
     WaterEventLog.Num()`, `bTruncated = bWaterLoggedTruncated || client behind the trimmed tail`
     and sets `bWaterSyncInfoSent = true`. (No batches are sent for an empty backlog; the client
     marks itself complete from the info because its frontier ≥ `LatestSequence`.)
6. Server `FlushNetQueues()` (20 Hz, `NetFlushInterval = 0.05 s`): for each player with
   `bWaterSyncRequested` (or terrain-sync-requested, see live events below), streams water batches:
   - per flush at most `MaxWaterBatchesPerFlushPerPlayer = 3` batches of
     `FExoWaterBatcher::BudgetedEventsPerBatch = 16` events → slice of up to 48 events from
     `WaterEventLog[NextWaterEventIndex..]`, `BuildBatches(..., bSyncBatch = !bWaterSyncInfoSent,
     MaxEventsPerBatch = MaxEventsPerBatchCap)`;
   - sends batches until the 3-batch budget is used, advances `NextWaterEventIndex` by the events
     actually sent, clamps the cursor to `[0, WaterEventLog.Num()]` every flush (rebase);
   - when `NextWaterEventIndex >= WaterEventLog.Num()` and `bWaterSyncRequested &&
     !bWaterSyncInfoSent`: sends `Client_ReceiveWaterSyncInfo(
     {WorldSeed, WaterSequence, WaterEventLog.Num(), bWaterLoggedTruncated})` exactly once and sets
     `bWaterSyncInfoSent = true`. Subsequent live batches carry `bSyncBatch = false`.
   - Host/local controller and players without any sync request are skipped.
7. Client retry: if not complete and no progress for `GSyncStallSeconds = 3 s` (no batch applied, no
   sync info), and at least `GSyncRetryIntervalSeconds = 1.25 s` since the last request, re-send
   `Server_RequestWaterSync(LastReceivedWaterSequence)`. The server recomputes the cursor from the
   client's frontier and resets `bWaterSyncInfoSent`, so a lost summary/request is repaired; the
   client drops already-applied sequences by its frontier, so overlapping batches are harmless.
8. Completion: `bWaterSyncComplete` is set when the sync info arrived and
   `LastReceivedWaterSequence >= LatestWaterSequence` (or on any batch that satisfies this). The
   client keeps accepting live batches afterwards (sync state stays complete; resets only on seed
   change).

**Example (saved world with 100 synthetic events):** client joins → requests water sync at 0 →
per flush the server sends 3 batches (48 events), then 3 batches (48 events), then 1 batch (4
events) + `WaterSyncInfo{Latest=100, Total=100}`. Client frontier goes 48 → 96 → 100 and marks
complete when the info arrives (ordered reliable delivery). Live events appended after that are
batched with `bSyncBatch=false` and applied on arrival.

## 7. Live events

- Authority `Tick` drains pending subsystem events and `SubmitWaterEvents` appends them to the
  journal (assigning sequences) right before the 20 Hz flush check.
- Every player state that has requested water sync (`bWaterSyncRequested`) **or** terrain sync
  (`bSyncRequested`, i.e. connected and ready) streams from `NextWaterEventIndex`; live events are
  therefore delivered on the next flush to all synced clients, 3 batches (≤ 48 events) per player
  per flush. A player that has terrain sync requested but has not yet asked for water sync gets its
  cursor advanced from 0; when its explicit water sync request arrives, `HandleWaterSyncRequest`
  recomputes the cursor from the client's reported frontier, so nothing is skipped (already-applied
  events are filtered by sequence on the client).
- Water events are idempotent/absolute per cell and barrier sets are applied add/remove by
  `Cause`/`Value`, so duplicate replay after a recompute is harmless.
- If the journal cap trims old events, cursors are rebased and `bWaterLoggedTruncated` is set; a
  client whose frontier is older than the oldest retained event gets the retained tail with
  `bTruncated = true` in the sync info. Because cell deltas are absolute volumes, the tail still
  converges state for every cell whose latest delta is in the tail; barrier add/remove events in the
  tail are self-contained. Truncation only occurs in very long sessions with tens of thousands of
  water events and is not expected in normal play.

## 8. Rate limits, budgets and failure handling

- **Flush cadence:** 20 Hz (`NetFlushInterval = 0.05 s`), same tick accumulator as terrain/veg.
- **Per-player water budget per flush:** 3 batches × 16 events = 48 events; worst-case backlog
  bandwidth ≈ `3 * (24 + 16 * 64) ≈ 3.1 KB` per flush per client ≈ 62 KB/s while catching up. When
  caught up only live events are sent (≤ 48 events per flush).
- **Backlog drain rate:** 48 events/flush × 20 flush/s = 960 events/s per client. A 50,000-event
  journal takes ≈ 52 s to drain for a client that is far behind; typical saved worlds produce a few
  hundred synthetic events (seconds to sync). Retries never re-send from 0 unless the client's
  frontier is 0, and the 1.25 s / 3 s retry gate prevents request storms.
- **Journal memory:** ≤ 50,000 events (≈ 2.7 MB at ~56 bytes/event plus overlay entries).
- **Server CPU per flush:** O(players × 48) event copies when backlogs exist, O(players) when idle.
- **Validation:** client requests carry only a sequence number (Validate returns true; the server
  clamps/recomputes the cursor). Batches from the server are validated by seed, sequence and
  subsystem-side event validation. Persistence validation is described in `WATER_PERSISTENCE.md`.
- **Error cases:** seed mismatch → Warning + ignore; world not ready → Verbose + ignore; empty
  batch → ignore; unreadable `w_*.exow` at rebuild → Warning, chunk skipped; save failure → Error,
  dirty key kept for the next save.

## 9. Server authority

- Only `HasAuthority()` peers call `SubmitWaterEvents`; clients discard `DrainPendingEvents` output.
  The client-side simulation is visual prediction and is overwritten/confirmed by
  `Water->ApplyConfirmedEvents`.
- Stage 3 has **no client → server water edit RPC**. `ExoWaterFill`, `ExoWaterDrain`, `ExoWaterDam`,
  `ExoWaterUndam` are refused on non-authority PCs with a "host only" message; `ExoWaterGravity`,
  `ExoWaterSpeed`, `ExoWaterForce`, `ExoWaterProbe` are local debug toggles (gravity/speed/force
  affect the local simulation settings; gravity/speed changes on the host are not replicated in
  Stage 3 — known limitation).
- Persistence is authority-only: `SaveWaterDirty_Internal` returns immediately without authority;
  clients never read or write `w_*.exow`.

## 10. 64-player path

- One journal, one sequence counter, one overlay map on the server. Per-player state is a single
  `FExoPlayerNetState` entry (three ints + three bools for water) in a `TMap`; there is no
  per-player event copy and no per-player queue. Adding/removing players costs O(1) memory.
- `FlushNetQueues` iterates all tracked players once per 20 Hz flush. Idle players cost a clamp and
  a comparison; backlog players cost up to 48 event copies (≈ 2.7 KB) per flush. 64 players all
  syncing at once ≈ 64 × 3.1 KB per flush ≈ 200 KB/flush ≈ 4 MB/s server egress worst case, well
  within dedicated-server budgets; once caught up egress drops to the live event rate × 64.
- RPC payloads are capped at 1100 bytes by the batcher, so a single batch never approaches the
  engine's RPC size limits and head-of-line blocking stays bounded. Reliable ordered delivery per
  client is preserved because each client has a single sequential cursor.
- Late joiners on a busy server share the same journal; their backlog is throttled per player so a
  burst of 64 joins cannot stall the tick (at most 3 RPCs per player per 50 ms flush).
- Memory per player is tiny; the dominant cost is the shared journal (≤ 50k events). Removing a
  player is detected lazily (`TWeakObjectPtr` invalid → state erased).
- Relevancy scoping is prepared (`FExoWaterBatcher::FilterRelevantEvents` keyed on
  `CellToChunkCoord(Event.Cell)`, plus per-event owning chunk) but not enabled in Stage 3: every
  client receives the complete world journal, which keeps state exact across region boundaries.

## 11. Implemented vs planned

| Feature | Status |
| --- | --- |
| Event/batch/sync-info contract (`ExoWaterTypes.h`) | contract (unchanged) |
| `FExoWaterBatcher` (BuildBatches / Estimate* / FilterRelevantEvents) | implemented |
| Water journal, sequences, overlay, dirty keys, trimming | implemented (`ExoWorldManager`) |
| `SubmitWaterEvents` from `DrainPendingEvents` (authority only) | implemented |
| `HandleWaterSyncRequest` / `ApplyClientWaterBatch` | implemented |
| 20 Hz flush, 3 batches / player / flush, sync info once caught up | implemented |
| PC RPCs + dedupe/frontier + retry + reset on seed change | implemented |
| Terrain → vegetation → water sync ordering | implemented |
| Restart journal synthesis from `w_*.exow` + `RebuildDeltasFromPersistence` | implemented |
| Water console commands (`ExoWater*`) and `ExoDebugView 9` | implemented |
| HUD water stat line + `WaterNet` line + water overlay | implemented |
| Client → server water edit intents (fill/drain/dam for remote players) | planned (Stage 4 building/valves) |
| Replicated gravity/speed/sim settings | planned (debug toggles are local today) |
| Relevancy-scoped replication using `FilterRelevantEvents` | planned |
| Region snapshots / `WaterRegionReset` compaction for >50k-event sessions | planned (hook exists) |
| `CaptureRegionSnapshot`-based late join (not needed: delta journal replay) | available on the subsystem, unused |

## 12. Tests (for the integrator / A3 self-test)

Networking is implemented without touching `Tests/`. Recommended checks:

1. **Batcher:** constants (`MaxEventsPerBatchCap == 24`, `EstimatedEventBytes == 64`,
   `HeaderBytes == 24`, `BatchByteBudget == 1100`, `BudgetedEventsPerBatch == 16`); 0 events → 0
   batches; 16 events → 1 batch (index 0, count 1, First/LastSequence match); 17 → 2 batches of
   16+1; requesting 100 events per batch is still capped at 16; order and fields preserved;
   Sequence 0 fallback to `BatchIndex`; `EstimateBatchBytes == 24 + 64*N`;
   `FilterRelevantEvents` with cells at chunk borders (including negative coordinates) and
   radius −1 / 0.
2. **RPC/handler:** unit-style call of `Client_ReceiveWaterEventBatch` is hard offline; at runtime
   verify `WaterNet SYNCED` on a client, `GetWaterEventsReceived() == server WaterEventLog.Num()`
   on a clean late join, and `GetLastReceivedWaterSequence() == GetLatestWaterSequence()`.
3. **Late join (listen server):** host edits water (`ExoWaterDam`, `ExoWaterFill`, `ExoWaterForce`),
   waits for autosave/`ExoSave`, then a second PIE client joins → its HUD shows `WaterNet SYNCED`
   with matching `WaterNet` counts; debug view 9 shows the dam and water cells.
4. **Dedicated server late join:** start a dedicated server (`-server -log`), run host-side edits
   via a connected client is not possible in Stage 3 (no client edit RPCs) — instead pre-seed the
   slot by running as listen server once (saved `w_*.exow`), restart as dedicated server on the
   same seed/slot, join with a client: server rebuilds synthetic journal (sequences 1..N) and the
   client syncs; verify log lines "Restored water journal from disk" and "Water sync request from".
5. **Retry:** block/drop the first sync info on the client (or delay) → after 3 s the client
   re-requests from its frontier and completes without duplicates (`WaterEventsReceived` unchanged
   for already-applied events).
6. **Sequence reset after restart:** save, restart authority, verify `GetServerWaterSequence() ==
   GetWaterLogCount()` (synthetic 1..N), client frontier resets to 0 and then equals N.
7. **Journal trim:** lower `MaxWaterEventLogEvents` (or submit > 50k events in a test build) →
   `bWaterLoggedTruncated` true, `IsWaterLoggedTruncated()` on manager, sync info `bTruncated`
   true, cursors rebased, client converges.
8. **64-player soak (optional):** 64 simulated PC states in `PlayerNetStates` all requesting sync;
   verify per-flush RPC count ≤ 3 per player and the backlog completes.
