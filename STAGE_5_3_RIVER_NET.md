# STAGE_5_3_RIVER_NET.md — Network replication of river sources (baseline suppressions + custom sources)

Follow-up to Stage 5.2 (`STAGE_5_2_RIVERS.md`): the river-source state (suppressed baseline source ids,
custom sources, `nextCustomId`) is now **server-authoritative and replicated to clients**. Files:
`Water/ExoRiverSources.h/.cpp`, `Water/ExoWaterSimulation.h/.cpp`, `Character/ExoPlayerController.h/.cpp`
(new RPCs + client sync loop only), `STAGE_5_2_RIVERS.md` §10. No Construction / UI / Rocks / Fog edits.
No git commits.

---

## 1. State that is replicated

Server runtime state per world (`ExoRiver::FRiverSourceModel` + revision):

| Field | Meaning |
|---|---|
| `seed` | world seed (`UExoWaterSubsystem::GetSeed()`); snapshots for another seed are rejected |
| `rev` | monotonic server revision: 1 at world init (loaded from `rivers.exost` or clean), +1 on every broadcast; clients use it for ordering / idempotency |
| `suppressed[]` | sorted suppressed baseline headwater source ids (`SourceId`, the stable hash of the head hydro cell) |
| `custom[]` | `{id, x, y, z, power}` custom sources (`NextCustomId` continues after the highest id) |
| `nextCustomId` | next custom source id (persisted in `rivers.exost` too) |

`rivers.exost` (disk) keeps its file format (`version:1, seed, suppressed, custom` + `nextCustomId`);
`rev` exists only in network snapshots. Reset-save still wipes the slot directory (incl. `rivers.exost`);
a client never loads `rivers.exost` — it starts from the clean baseline and waits for the server snapshot.

## 2. Protocol (RPCs on `AExoPlayerController`, reliable)

| RPC | Direction | Payload | Behaviour |
|---|---|---|---|
| `Server_RequestRiverSourceSync()` | client → server | none (`WithValidation` → true) | server calls `ExoRiver::HandleSyncRequest(Water, this)` and replies with the current snapshot (`rev` unchanged) |
| `Client_ReceiveRiverSources(const FString& Snapshot)` | server → client | JSON snapshot | client calls `ExoRiver::ApplyClientSnapshot(Water, Snapshot, &Rev)` → `UExoWaterSubsystem::ApplyRiverSourceSnapshot` |

Snapshot JSON (compact, single line, written by `ExoRiver::ExportSnapshot`):

```json
{"kind":"ExoRiverSources","version":1,"seed":12346,"rev":7,"nextCustomId":3,
 "suppressed":[1638264272],"custom":[{"id":1,"x":-41150,"y":16250,"z":1397,"power":2}]}
```

Validation (`ImportSnapshot`): `kind == "ExoRiverSources"`, `version == 1`, `seed == expected`, `rev >= 0`,
both `suppressed` and `custom` present as arrays; corrupted/empty text, wrong kind/version, foreign seed,
missing arrays and negative revisions are rejected (model unchanged). Entries are normalized exactly
like the disk parser (deduped/sorted suppressed ids, valid unique custom ids auto-assigned, finite
positions, power clamped 0.01–100 m³/s, custom sorted by id).

Classification (`ClassifySnapshot(CurrentRev, Current, Incoming, IncomingRev)`):

| Condition | Result |
|---|---|
| `IncomingRev < CurrentRev` | `Stale` → ignored |
| `IncomingRev == CurrentRev` and `ModelsEqual(Current, Incoming)` | `AlreadyCurrent` → idempotent no-op (still counts as synced; feed kept fresh for the current focus) |
| otherwise (newer revision, or same revision with different content) | `Applied` → model replaced + water mirror refreshed |

### Server-side sends (`ExoRiverSources.cpp`)

* **Mutation broadcast** — `AfterMutation` (called by `ExoRiverSourceAdd/Remove/Restore` after the model
  changed and the host applied it locally): saves `rivers.exost`, refreshes the local feed, then
  `BroadcastSnapshot(Water)` increments `rev`, serializes the model and calls
  `PC->Client_ReceiveRiverSources(Snapshot)` on every **remote** player controller
  (`!PC->IsLocalController()`). The host's authoritative state was already updated locally, so the host
  PC is not looped through the client RPC. Logs:
  `ExoRiverNet: broadcast river sources rev=N seed=S suppressed=.. custom=.. nextCustomId=.. bytes=B -> K remote client(s); host state applied locally (netmode M).`
* **World init** — `OnWorldInitialized` (authority) loads the disk state, sets `rev = 1`, then calls
  `BroadcastSnapshot` once (so any already-connected remote controller gets the loaded/clean state
  immediately; `rev` becomes 2). Logged the same way (0 remote clients on a fresh standalone host).
* **Late join / reconnect / keepalive** — `HandleSyncRequest(Water, Requester)` sends the current
  snapshot to that requester only (`Client_ReceiveRiverSources`), logging
  `ExoRiverNet: sent river source snapshot rev=.. seed=.. ... bytes=.. to <PC>.` The revision is not
  bumped by a sync request.
* **Authoritative mutations only** — `ExoRiverSourceAdd/Remove/Restore` refuse to run when the local
  runtime state is not authoritative (`"server/standalone only"`), no state is edited and nothing is
  broadcast. `ExoWaterSubsystem::ApplyRiverSourceSnapshot` on the authority is a guarded fallback
  (newer/equal revisions only, persisted like a normal mutation) and never triggered by a client RPC
  in normal play (the host PC is skipped in the broadcast loop and never requests sync).

## 3. Client sync loop (`AExoPlayerController::UpdateRiverSourceSync`, every Tick)

* Reset per seed (`ObservedRiverSourceSeed`): requested flag, complete flag, revision, counters.
* Authority: marks sync complete, sends nothing.
* Client: waits until the water event sync completed (`IsWaterSyncComplete()`), then sends
  `Server_RequestRiverSourceSync()`; repeats every **1.5 s** (`ExoRiver::SnapshotRetrySeconds`) until a
  snapshot is applied (`bRiverSourceSyncComplete`). After that a keepalive request goes out every
  **4 s** (`SnapshotKeepaliveSeconds`): the server replies with the current snapshot; if nothing changed
  the client classifies it `AlreadyCurrent` and does nothing (heals a hypothetically lost reliable
  broadcast without any client-side prediction).
* `Client_ReceiveRiverSources`: `Applied` → marks synced (or "updated" for later broadcasts), stores
  `RiverSourceRevision`, increments `RiverSourceSnapshotsReceived`, logs
  `Client river sources SYNCED/updated: rev=.. (N chars ...)`; `AlreadyCurrent` → Verbose log;
  `Stale`/`Rejected` → Warning `Client_ReceiveRiverSources ignored (...)`.
* Public getters: `IsRiverSourceSyncComplete()`, `GetRiverSourceRevision()`,
  `GetRiverSourceSnapshotsReceived()`.

## 4. What a client mirrors (client visual mirror, no authoritative mass)

`ExoRiver::ApplyClientSnapshot` (and `UExoWaterSubsystem::ApplyRiverSourceSnapshot`) replaces the
client's `FRiverSourceModel`, sets `State.Revision` and calls the same `RefreshRuntimeFeed` used on the
server: `BuildSimFeed(Seed, Focus, ClientModel)` → `UExoWaterSubsystem::SetRiverSimState(Sources,
SuppressedIds)`. On a client this updates the local, non-authoritative water state exactly like on the
server:

1. **Suppressed baseline sources** → `FImpl::SuppressedSourceIds`; the host's baseline sampling
   (`QueryTerrain` / `QueryBaselineVolCm3`) returns zero baseline water for every flow cell whose
   hydrology `FExoHydroSample::SourceId` is suppressed (`IsFlowSourceSuppressed`), and
   `IsCellBaselineSuppressed` / `IsSuppressedFlowCell` drive `FSimulation::RefreshBaselines()`, which
   drains all live cells of suppressed columns (booked as outflow/removed locally) and refills them
   when the source is restored (booked as inflow locally). `SetCellVolumeExternal` marks the affected
   render chunks dirty, so the water renderer removes / restores the river meshes.
2. **Custom sources** → `SetRiverSimState` passes them as `FSource` entries; the client's local water
   prediction (`UExoWaterSubsystem` runs the same `FSimulation::Step` visually on clients) feeds water
   at those cells, so a spring/pond appears at the custom source just like on the server. Server
   `WaterCellsDelta` events then overwrite client cell volumes as usual (`ApplyConfirmedEvent`).
3. **Restored baseline / removed custom sources** → same path re-enables baseline / removes the feed;
   `RefreshBaselines` refills or lets the water drain.
4. **Live water deltas from the server** still come through the existing Stage 3 water journal
   (`Client_ReceiveWaterEventBatch` → `ApplyConfirmedEvent`); the river source snapshot only mirrors
   the *source state* (baseline mask + source inflow). Mirrored water on clients has no authoritative
   mass (client ledger is local only and is never persisted/replicated); the server stays the single
   source of truth for saved water deltas.

Focus changes on clients call `ExoRiver::OnWaterTick` too (previously authority-only), so the feed
window (480 m around the focus) is rebuilt with the replicated model when the player moves.

## 5. Diagnostics

* `ExoRiverSourceList` now logs the role (`authority` / `client mirror`), revision, broadcasts sent,
  snapshots applied, last snapshot bytes and `nextCustomId`.
* `ExoRiver::GetRuntimeNetSummary(Water, Rev, Broadcasts, Applied, LastBytes)`,
  `ExoRiver::BuildRuntimeSnapshot(Water, &Rev)`, `GetRuntimeSnapshotRevision`.
* Server logs: `ExoRiverNet: broadcast ...`, `ExoRiverNet: sent river source snapshot ...`.
  Client logs: `ExoRiver: client world (seed N): waiting for the server river source snapshot ...`,
  `Client requesting river source sync ...`, `Client river sources SYNCED/updated ...`.

## 6. Self-tests (`ExoRiver::SelfTests`, wired through the Stage 5.2 rivers block)

* **Snapshot round-trip / guards**: Export → Import preserves seed, rev, suppressed ids, custom
  sources (id/position/power order) and `nextCustomId`; a sparse `nextCustomId` (9 after highest id 3)
  survives; empty text, invalid JSON, JSON array, foreign seed, wrong kind, wrong version, missing
  arrays and negative revision are rejected with an empty model.
* **Classification / payload change**: stale rev → `Stale`, same rev + same content → `AlreadyCurrent`,
  newer rev → `Applied`, same rev + changed content → `Applied`; a mutation changes the exported
  payload (`rev` 10→11, `nextCustomId` 2→3, string length changes).
* **Client mirror logic**: a server snapshot (suppressed baseline headwater + custom source) is
  imported into a client model; `BuildSimFeed` from the client model excludes the suppressed head and
  feeds the custom source at its power; flow columns around the suppressed head carry that `SourceId`
  in `SampleColumn` (so the baseline mask zeroes them); re-import is idempotent (`AlreadyCurrent`,
  identical feed); a foreign-seed snapshot is rejected leaving the client model empty; a newer rev 4
  snapshot supersedes rev 3 and rev 3 is then stale.

## 7. QA and limitations

* Final `ExoSelfTest`: **425 checks, 0 failures**; the two new Stage 5.3 river-net checks pass:
  * `snapshot round-trip (rev 5, seed 20261227, 2 suppressed, 2 custom, nextCustomId 3 kept sparse -> 10)
    and guards reject empty/corrupt/array/foreign-seed/wrong-kind/version/negative-rev; stale/idempotent/
    newer/changed classification 1; mutation changes the payload (rev 10 -> 11, nextCustomId 2 -> 3,
    153 -> 193 chars)`
  * `client mirror of snapshot rev 3 -> suppressed headwater #1638264272 listed + excluded from feed +
    1/1 flow column samples around its head carry that SourceId for baseline masking, custom source #1
    fed at 1.50 m^3/s, idempotent re-apply (same feed), foreign seed rejected, rev 4 snapshot supersedes
    and rev 3 is stale (9 active sources in feed, 1 suppressed id(s))`
* Windowed standalone QA (slot QA53Tight, seed 12346, `-game` → netmode 0 = standalone):
  * world init: `ExoRiverNet: broadcast river sources rev=2 seed=12346 suppressed=0 custom=0
    nextCustomId=1 bytes=104 -> 0 remote client(s); host state applied locally (netmode 0).`
  * `ExoRiverNetStatus: authority seed=12346 rev=2 broadcasts=1 snapshotsApplied=0 lastSnapshotBytes=104 …`
  * `ExoRiverSourceAdd 2` → `ExoRiverNet: broadcast river sources rev=3 seed=12346 suppressed=0 custom=1
    nextCustomId=2 bytes=162 -> 0 remote client(s); host state applied locally (netmode 0).` and
    `ExoRiverSourceList: … authority, rev 3 (broadcasts 2, snapshots applied 0, last snapshot 162 bytes),
    nextCustomId 2, active sources 9, custom 1, suppressed 0 …`; `ExoRiverNetStatus: … rev=3 broadcasts=2
    snapshotsApplied=0 lastSnapshotBytes=162 suppressed=0 custom=1 activeSources=9`.
  * Two-instance host + client QA was **not** run in this window (other agents' QA editors held Live
    Coding); the host-side broadcast/serialization/revision path is verified by the QA above and the
    client-side import/classification/mirror path by the self-tests, using the same reliable Client RPC
    + request pattern as the rock and water sync.
* Client mirror caveat: static/far water outside active columns still uses the baseline hydrology
  (same as on the server); only active-region live cells are masked/drained by suppressed sources.
* A client that has not yet received a snapshot renders the clean baseline (same as the server's
  default state) until the first snapshot arrives (typically right after water sync completes).
* Reliable RPC ordering plus the monotonic `rev` handles reordering; a missed broadcast is healed by
  the 4 s keepalive request. Snapshots for a different seed (e.g. during world travel) are ignored.
