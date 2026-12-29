# Stage 5.3 — watertight construction hooks (BACKEND note)

User request: «вода свободно проходит сквозь постройки игроков — исправь это. Нужно, чтобы постройки игроков имели
герметичность (например, чтобы можно было перекрыть реку или построить ГЭС)».

RIVERS owns watertight construction inside the water simulation (solid occupancy masks derived from placed blocks,
0.5 m minimum opening rule, `UExoWaterSubsystem::NotifyConstructionChanged(const FBox& WorldBoxCm)` in
`Water/ExoWaterSimulation.h/.cpp`). BACKEND (this note) wires the invalidation calls from the construction subsystem so the
water simulation is told whenever the set of solid construction blocks changes — on the authority **and** on clients.

Files changed (only these + this note):
- `Construction/ExoConstructionSubsystem.h`
- `Construction/ExoConstructionSubsystem.cpp`
- `STAGE_5_3_WATERTIGHT_HOOKS.md` (new)
- `Character/ExoPlayerController.cpp` — one QA-only addition: `ExoBaseInfo` also logs RIVERS'
  `UExoWaterSubsystem::GetConstructionStats` (`ExoBaseInfo: water construction: maskCells=… solidCells=… serial=…`) to
  verify the hooks at runtime. All Stage 5.2/5.3 gameplay code in that file is unchanged.

No `Water/*` files were edited.

## 1. Hook helper

`UExoConstructionSubsystem` (private):
- `void NotifyWaterConstructionChanged(const FBox& AffectedWorldBox)`:
  - returns immediately for an invalid box;
  - `UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(this);` -> returns when `!Water || !Water->IsWorldInitialized()`
    (so the transient subsystem used by the selftests / the persistence file API, server-only contexts and the period
    before the water world is initialized are safe no-ops);
  - calls `Water->NotifyConstructionChanged(AffectedWorldBox.ExpandBy(100 cm))` — a 100 cm margin around the affected
    block / structure bounds so water cells straddling the border are always re-read.
  - RIVERS' method landed in `Water/ExoWaterSimulation.h/.cpp` in parallel (`void UExoWaterSubsystem::NotifyConstructionChanged(const FBox& WorldBoxCm)`);
    the final code is a direct call (while the method was landing the hook was kept behind a compile-time detection
    idiom so the construction module never blocked the shared build; it was replaced by the direct call once the stub
    existed and `Water/ExoWaterSimulation.h` was verified).
- `void NotifyWaterAllStructures()`: calls the helper with `S->GetBoundsWorld()` for every structure that has blocks.
- `bool bWaterInitNotified`: one-shot latch for "all existing structures were pushed to the initialized water world";
  reset in `Initialize()`, on an authority world-key change (`ExoSeed` / `ExoResetWorld` -> `LoadFromDisk`), and on a
  client world-key change.

## 2. Authority hook points (every mutation that changes solidity/occupancy)

| Where | Box passed (before the helper's +100 cm margin) | Why |
|---|---|---|
| `AddBlockAuthoritative` | placed block world bounds | any direct authoritative add (frame is Progress 0 = non-solid for water, still notified — harmless and keeps upgrades consistent) |
| `HandlePlaceBlock` (new structure branch and add-to-existing branch — both add blocks directly, not via `AddBlockAuthoritative`) | placed block world bounds | real player placement path |
| `UpgradeBlockAuthoritative` | block world bounds (computed before `RebuildStructureGraph`) | Progress 0→25 (frame becomes solid), 25→…→100 changes solidity every hit |
| `RemoveBlockAuthoritative` — last block | old structure bounds (computed before removal) | the whole structure vanished from the solid set |
| `RemoveBlockAuthoritative` — normal removal | removed block world bounds (computed **before** the block is detached) | the block's footprint opens up for water |
| `RemoveBlockAuthoritative` — split | removed block box + kept component bounds + every new split component's bounds | ids/structure membership changed, same solids per component |
| `MergeAdjacentStructures` (single-structure exit) | the structure's bounds | covers `HandlePlaceBlock` after its explicit block notify |
| `MergeAdjacentStructures` (merge path) | merged keeper bounds (`Keeper->GetBoundsWorld()` after absorbing) | keeper + absorbed blocks in one box |
| `LoadFromDisk` (authority, after `SyncAllActors`) | every loaded structure's bounds | saved buildings are solid right after load |
| `InstallLoadedStructures` (inline header; used by `ExoConPersist::Load` and the load path) | every installed structure's bounds | persistence load without the actor path |
| `Tick` one-shot latch (`bWaterInitNotified` once `Water->IsWorldInitialized()`) | `NotifyWaterAllStructures()` | covers load ordering: structures installed before the water world came up, and late water re-init after world change |

No per-tick notifications: the one-shot latch fires exactly once per world (and once per reload/mundo change). 2 Hz
functional `StructureSync` broadcasts do not notify anything on the authority.

## 3. Client hook points (`HandleEvent` on non-authority, after applying the event)

| Event | Box passed |
|---|---|
| `StructureSync` (`StructureCreated` is never emitted separately; every client change arrives as a full `StructureSync`) | union of the old structure bounds (if it existed) and the new structure bounds -> both removed and added solids are re-read |
| `StructureRemoved` | bounds of the removed structure (captured before `Structures.Remove`) |
| `StructureMerged` | bounds of the absorbed structure `Event.IntA` (captured before removal); the keeper's full `StructureSync` that follows notifies the merged money box |
| `BlockChanged` / `BlockRemoved` / `MachineSync` / `ItemMoved` / `PowerSync` | not emitted by the server (clients always receive a full `StructureSync` right after a mutation); the accompanying `StructureSync` performs the notify |

The client also benefits from the one-shot `bWaterInitNotified` latch (if the water world on the client initializes after
the first `StructureSync` arrived, all synced structures are pushed once), and the latch is reset on a client world-key
change (seed / reset / save-slot switch -> structures reset -> re-sync -> per-event notifies again).

## 4. Why this is safe / cheap

- `NotifyWaterConstructionChanged` guards: invalid box, missing water subsystem, water world not initialized, `GetWorld()`
  null (transient test subsystems). Nothing logs or allocates when there is no water world.
- Single-block edits pass a block-sized box (~100–300 cm + 100 cm margin); placement/merge/load pass structure bounds (a
  base is at most tens of metres). Nothing passes "all structures" per tick.
- All calls are on the game thread inside the existing mutation / event-apply paths; ordering is consistent: the
  structure snapshot (`Structures`) is already updated when the notify fires, so the water simulation re-reading
  construction solids from the same subsystem snapshot sees the final state.
- `NotifyWaterConstructionChanged` is called after `BroadcastStructureSync`/`EmitEvent` in the mutation functions (or
  before it, from `MergeAdjacentStructures`/`HandlePlaceBlock`), never inside actor/ISM code.

## 5. Build / tests / QA

- Editor build: `Result: Succeeded` (final build 11:00:46 after RIVERS' `NotifyConstructionChanged` landed in
  `Water/ExoWaterSimulation.h/.cpp`; retried through other agents' in-flight edits and Live Coding locks).
- `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout` (final run):
  `=== Self-test finished: 425 checks, 0 failures ===`. (Runs that overlapped another agent's `ExoSelfTest` showed
  transient `Saved/SelfTestWorlds/SelfTest` manifest/chunk-delta failures; the clean run is 425/0. The RIVERS Stage 5.3
  watertight and rivers-net checks are included in the 425.)
- `ExoBaseSelfTest` (Stage 5.2 suite, 11 checks) stays green: the transient subsystems used by the tests have no water
  world, so the new hook is an exercised no-op there.
- **Runtime hook QA** (windowed `-game`, slot `QAWT53`, `Exo.UI.QAScript` driving the real request pipeline;
  `ExoBaseInfo` now also logs RIVERS' `GetConstructionStats`):
  ```
  Con: PlaceBlock created structure=1 'wood_wall' ... ; ... UpgradeBlock complete structure=1 block=14 'base_panel' ...
  ExoBaseInfo: water construction: maskCells=20 solidCells=20 serial=97      (after ExoConDemo: 16 blocks placed + 64 upgrades + merges)
  Con: RemoveBlock structure=1 block=14 'base_panel' cell=(6,0,1) removed, 15 blocks remain.
  ExoBaseInfo: water construction: maskCells=19 solidCells=19 serial=98      (exactly one more notification for the removed block)
  Stage 5.2 base selftests: 11 passed, 0 failed
  ```
  This shows the construction subsystem's notifications drive RIVERS' water construction masks (serial increments per
  mutation, the removed block's mask cell disappears).

## 6. Limitations

- The water simulation's watertightness itself (which blocks count as solid, 0.5 m opening rule, cell masks) is owned by
  RIVERS; this note only guarantees the invalidation notifications.
- A block that is `Progress == 0` (frame) is notified but is expected to be non-solid for water per RIVERS' rules; a
  block becomes solid on its first mallet hit (Progress 25).
- The notify box is the axis-aligned world box of the affected block(s) expanded by 100 cm; rotated structures are
  covered by their AABB (`ExoStructureOps::BlockWorldBounds` / `FExoStructure::GetBoundsWorld`).
- The hook requires `UExoWaterSubsystem::NotifyConstructionChanged(const FBox&)` from RIVERS' `Water/ExoWaterSimulation.h`
  (present in the final build; the call is direct, so a future signature change surfaces as a compile error instead of a
  silent no-op).
- RIVERS' notify adds its own +2 m query margin internally; the construction side adds +100 cm on top, so a changed block
  re-reads cells within ~3 m around its bounds (cheap per RIVERS' chunked implementation, single-block edits only).
- `UExoWaterSubsystem::RebuildConstructionMasks()` (RIVERS' full rebuild) is not called from the construction subsystem:
  the per-event notifies + the one-shot `NotifyWaterAllStructures()` push cover load/init ordering. If RIVERS' water world
  re-initializes without a construction world-key change (e.g. a manual rebuild), `NotifyWaterAllStructures()` can be
  called again from the water side by requesting a `RebuildConstructionMasks()` there.
