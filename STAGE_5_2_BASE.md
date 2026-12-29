# Stage 5.2 — Base permissions, respawn, base summary, rotor animation (BACKEND)

Owner: Agent BACKEND. Files: `Construction/ExoConstructionSubsystem.h/.cpp`, `Construction/ExoConstructionPersistence.cpp`,
NEW `Construction/ExoBaseSummary.h/.cpp`, `Construction/ExoStructureActor.h/.cpp`, `Stage4/ExoInteraction.cpp` (BasePanel branch
only), `Stage4/ExoProfileComponent.h/.cpp`, `Character/ExoPlayerController.h/.cpp`, `Character/ExoPlayerCharacter.h/.cpp`
(death state / respawn only). `ExoConstructionTypes.h`, `ExoSelfTestCommandlet.cpp`, `UI/*`, `ExoBlockRegistry` etc. untouched.
Follow-up in the same iteration: RMB-with-mallet block dismantle material refund in `RemoveBlockAuthoritative`
(`ExoBase::ComputeInvestedMaterials` / `GrantRemoveRefund`, see §7b).

## 1. Server-authoritative permission model

All checks run on the server (`UExoConstructionSubsystem`, authority side of `HandleRequestServer`); the client UI only mirrors
the synced snapshot. Player id = `PlayerState->GetPlayerId()` (helper `PlayerIdOf(PC)` in the subsystem). The controller wrappers
keep the existing "host without PlayerState owns unowned structures" special case for standalone/tests.

| Rule | Formula (pure static helpers on `UExoConstructionSubsystem`) |
|---|---|
| Can use blocks (`StructureAllowsUse(S, Pid)`) | `S.OwnerPlayerId == Pid` **or** `S.AccessMode >= 1` **or** `S.AllowedUsePlayers.Contains(Pid)` |
| Can build/destroy (`StructureAllowsBuild(S, Pid)`) | `S.OwnerPlayerId == Pid` **or** `S.AccessMode == 2` **or** `S.AllowedBuildPlayers.Contains(Pid)` |

`IsStructureAccessAllowed(S, PC, bForBuild)` keeps its signature and now delegates to `CanBuildStructure` / `CanUseStructure`
(`bForBuild=true -> CanBuild`, `false -> CanUse`); the old owner/public behaviour is unchanged.

Enforcement points:

| Request / action | Required permission |
|---|---|
| `PlaceBlock` (new structure or adding to an existing one) | location not protected (§2); adding to an existing structure also needs `CanBuild` on that structure |
| `UpgradeBlock` / `RemoveBlock` | `CanBuild` (via `ValidateBlockOp(..., bForBuild=true)` / `RemoveBlockAuthoritative`) |
| `ToggleBlock`, `SetBatteryMode`, `SetFilter`/`SetBlockFilter`, `QueueRecipe`, `CancelQueue`, `PrioritizeQueue`, `MoveItem` | `CanUse` (`ValidateBlockOp(..., bForBuild=false)`) |
| `SetAccess`, `ClaimStructure` | owner (existing rules) |
| `SetPlayerAccess` (14) | owner only (or host owning an unowned structure) |
| `SetRespawnPoint` (15) | `CanUse` |
| `AdjustQueue` (16) | `CanUse` |
| `MoveItemBetween` (17) | `CanUse` |
| `RequestPlayerList` (18) | any player |
| Terrain dig / fill ops (`RequestDig` authority path and `Server_RequestDig_Implementation`) | location not protected (§2) |

`SetPlayerAccess` (request type 14): `A=StructureId, B=target PlayerId, C=flags (bit0 use, bit1 build), D=1 grant / 0 revoke`.
Core: `ExoBase::ApplySetPlayerAccess`. `B <= 0` or `B == owner` is rejected (the owner always has full access). Grant adds the
target to the flagged lists; revoke removes it from the flagged lists, and `C == 0` revokes from both (the UI's "Отозвать").
Both arrays are kept sorted and unique. Emits `StructureSync` and marks the save dirty.

## 2. 50 m protection

`IsLocationProtectedFor(PC, WorldLocCm)` -> `IsLocationProtectedForPlayer(Pid, WorldLocCm)`:
true when **any** structure `S` with `OwnerPlayerId != 0` and `OwnerPlayerId != Pid` has `WorldLocCm` inside
`S.GetBoundsWorld()` expanded by `5000 cm` (on every axis) **and** `!StructureAllowsBuild(S, Pid)`.
- Owner's own structures and unowned (`OwnerPlayerId == 0`) structures never protect.
- A build grant (`AllowedBuildPlayers`), public build (`AccessMode == 2`) or being the owner lifts protection for that structure.
- Single player (`NM_Standalone`) is never blocked (early-out in `IsLocationProtectedFor`).
- `HandlePlaceBlock` rejects new-structure placement (block centre) and add-to-structure placement (cell centre) inside a
  protected zone before any material is consumed.
- Terrain edits: `AExoPlayerController::IsDigOpBlockedByBaseProtection(Op)` is called in `RequestDig` (authority branch) and
  `Server_RequestDig_Implementation` (remote clients). Sphere ops check `Op.Center`; capsule/directional ops check `Center`,
  the far end `Center + Axis * LengthCm` and the midpoint. Rejection: throttled log (1 per 1.5 s per controller), toast for the
  local player or `Client_NotifyProtectedDenied` for a remote client, and the op is never applied.
- Disconnect/cleanup of permission lists: split components copy the permission lists and respawn point; merging unions the
  lists (and the keeper adopts the absorbed respawn point when it has none).

## 3. New construction requests (dispatch in `HandleRequestServer`)

| Type | Request | Core implementation |
|---|---|---|
| 14 | `SetPlayerAccess` | `ExoBase::ApplySetPlayerAccess` |
| 15 | `SetRespawnPoint` | `ExoBase::ApplySetRespawnPoint(S, bAdd, Chunks)` -> `ComputeRespawnLocation` |
| 16 | `AdjustQueue` | `ExoBase::ApplyAdjustQueue(S, BlockIndex, RecipeId, Delta)` |
| 17 | `MoveItemBetween` | `ExoBase::ApplyMoveItemBetween(S, FromBlock, FromInv, FromSlot, ToBlock, ToInv, ToSlot, Count)` |
| 18 | `RequestPlayerList` | `ExoBase::BuildPlayerList` -> `PC->Client_ReceivePlayerList(Players)` |

`Server_ConRequest_Validate` upper bound extended from `ClaimStructure` (13) to `RequestPlayerList` (18).

**SetRespawnPoint**: `A=StructureId, B=1 add / 0 remove`. Add computes a safe spawn via `ComputeRespawnLocation`:
lane 1: XY = structure world bounds centre; if the centre is inside the structure bounds (normal case) four candidates are tried
at 80 cm outside the bounds: `(Max.X+80, Cy)`, `(Min.X-80, Cy)`, `(Cx, Max.Y+80)`, `(Cx, Min.Y-80)`. Ground Z comes from
`UExoChunkSubsystem::GetTerrainHeightCm(X, Y)` when the chunk world is initialized, otherwise `Bounds.Min.Z`. The candidate whose
ground height is closest to the structure base (`Bounds.Min.Z`, prefers flat ground over a cliff) wins (ties -> +X).
Final `Z = groundZ + 100 cm` (capsule half height + margin). Remove clears the flag and zeroes the stored location.
Emits `StructureSync`, dirty.

**AdjustQueue**: `A=StructureId, B=BlockIndex or -1, Key=RecipeId, C=delta`. Recipe must exist and be assembler-type
(`ExoIndustry::IsAssemblerRecipe`). `delta > 0`: clamps to 1..32, block must allow the recipe (`ExoIndustry::RecipeAllowedForBlock`)
and be `Assembler`/`AssemblerAdvanced`; with `B == -1` auto-pick: regular recipes prefer the first `Assembler` (fallback first
`AssemblerAdvanced`), advanced recipes only `AssemblerAdvanced`. Total queued items on a block are clamped to 64; the delta is
merged into the last existing entry with the same recipe id (or appended, at most 20 entries). `delta < 0`: removes up to
`|delta|` (clamped to 32) from the queue entries with that recipe from the end backwards, across all capable assemblers of the
structure (or only block `B` when given), decrementing `Count` and removing empty entries. Returns false when nothing changed.

**MoveItemBetween**: `A=StructureId, B=FromBlock, C=FromInv(0 input/container,1 output), D=FromSlot, E=ToBlock, F=ToInv, G=ToSlot,
FloatA=count (<=0 whole stack)`. Two different blocks of the same structure (B != E), inventory kinds 0/1 only. Atomic: the
destination inventory is filled from slot G upward - first merging into existing same-item stacks (up to `MaxStack` from
`ExoItems`), then filling empty slots - for at most the requested count. Only the moved amount is removed from the source slot
(leftover stays at the source); nothing is duplicated. Returns false (no change) for invalid indices, empty source or a full
destination. Emits `StructureSync`, dirty.

## 4. Player list, death and respawn

**Player list RPCs** (`AExoPlayerController`): `Server_RequestPlayerList()` (WithValidation) -> builds
`ExoBase::BuildPlayerList(World, Con)`: online `AExoPlayerController`s (PlayerId + profile `GetEffectiveName()`) with
`bOnline=true`, then offline ids that already appear in any structure's `AllowedUsePlayers`/`AllowedBuildPlayers` with
`bOnline=false` and name «Игрок #id»; sorted by id. Answer: `Client_ReceivePlayerList(const TArray<FExoPlayerInfo>&)` which caches
the list (`GetCachedPlayerList()`) and forwards to `UExoUISubsystem::SetPlayerList` when available. The same list can also be
requested through construction request 18.

**Death flow**:
1. `UExoProfileComponent` health is clamped to 0..100; dehydration now drains Health down to 0 (no floor). While dead the profile
   skips stat drain/regen and rejects drink/eat; `Server_TakeDamage` also triggers death at 0.
2. When Health reaches 0 (drain, damage, load of a 0-health save, or `Server_Kill` / `Server_RequestKill` via `ExoKill`) and
   `!bDead`: set `bDead=true` (profile) and call `PC->NotifyPlayerDied()` once (authority).
3. `AExoPlayerController::NotifyPlayerDied()`: sets `PC->bDead=true`, calls `AExoPlayerCharacter::SetDeadState(true)` (stops
   movement, `MOVE_None`, zero velocity, clears mining/axe/sprint state; `CanProcessInput()` returns false and Tick early-outs),
   flushes pressed keys, builds `ExoBase::BuildSpawnOptions(World, PC)` and calls `Client_ShowSpawnSelect(Options)` (executes
   locally on the listen host, replicated to the owning client otherwise).
4. `Client_ShowSpawnSelect_Implementation`: caches the options, sets the local dead flag, ensures the pawn dead state and calls
   UI `SetPlayerDead(true)` + `ShowSpawnSelect(Options)`.
5. `Server_RequestSpawnOptions()` (client -> server): if still dead, recomputes and re-sends options (relog / late UI).
6. `Server_RequestRespawn(StructureId)` (WithValidation): requires `bDead`. Validates through
   `ExoBase::ResolveRespawnLocation(Con, StructureId, Pid, WorldSpawn, OutLoc)`: `-1` -> world start point; otherwise the
   structure must exist, have `bHasRespawnPoint` and `CanUse`. Invalid option -> options are re-sent. On success: profile
   `ReviveAfterRespawn()` (Health=100, Water=max(Water,60), Energy=max(Energy,60), `bDead=false`), `PC->bDead=false`, pawn
   `NotifyTeleported()`, zero velocity, `SetActorLocation(Loc, false, nullptr, TeleportPhysics)`, yaw facing the base centre
   (world start keeps the current yaw), `SetDeadState(false)`, then `Client_HideSpawnSelect()` + `Client_OnRespawned()`.
7. `Client_HideSpawnSelect` hides the UI modal; `Client_OnRespawned` clears the local dead flag/pawn dead state, calls UI
   `SetPlayerDead(false)` + `HideSpawnSelect()`.
8. Kill plane (`AExoPlayerCharacter::PerformRespawn`): clears `bDeadState`, restores movement and calls
   `PC->HandleKillPlaneRespawn()` which on authority revives the profile / dead flag and hides the spawn select.

**Spawn options** (`ExoBase::BuildSpawnOptions(World, PC)` -> `BuildSpawnOptionsFor`): option 0 = world start point
(`StructureId=-1`, name EXOLOC("Точка старта","Start point"), location from `ExoBase::GetWorldSpawnLocation`: world manager
`GetSpawnPointCm()` -> chunk `FindSpawnPointCm()` -> fallback `(0,0,terrainZ+100)` or `(0,0,300)`); then every structure in
ascending id order with `bHasRespawnPoint` where `StructureAllowsUse(S, Pid)` (name «База #id» + ` — <owner name>` when the
owner is online and resolvable, location = stored respawn point, `DistanceCm` from the player, `OwnerPlayerId`).

**QA exec commands**: `ExoKill` (kills the local player through the profile authority path; `Server_RequestKill` on clients),
`ExoRespawn [structureId]` (default -1 = world start; calls the respawn request while dead), `ExoBaseInfo [structureId]`
(logs `ExoBase::GatherBase` summary + storage entries via UE_LOG and shows a toast for a specific structure),
`ExoBaseSelfTest` (runs `ExoBase::SelfTests` and logs `[PASS]/[FAIL]`; also auto-runs once with the `-ExoBaseSelfTest`
command line switch), `ExoBaseSetRespawn [sid] [0|1]` / `ExoBaseAccess [sid] <playerId> <flags> <0|1>` (send the real
`SetRespawnPoint` / `SetPlayerAccess` requests), `ExoBaseUsePanel` (aims at the first BasePanel block, logs the
`ExoInteraction::Compute` prompt and runs `Execute`/F), `ExoBaseDismantle [blockIndex]` (sends a `RemoveBlock` request and
logs the refund).

## 5. Base summary API (`Construction/ExoBaseSummary.h/.cpp`, namespace `ExoBase`)

- `FExoBaseStorage { BlockIndex, DefId, Name, InvKind (0 input/container, 1 output), SlotCount, ItemCount, MassKg }`
- `FExoBaseSummary { StructureId, BlockCount, FunctionalBlockCount, MachineCount, TotalItemsMassKg, TotalItemCount, StoredWh,
  CapacityWh, TotalGenW, TotalUseW, BalanceW, bHasRespawnPoint, RespawnLocationCm, OwnerPlayerId, AllowedUsePlayers,
  AllowedBuildPlayers, Storages }`
- `GatherBase(Con, StructureId)`: reads the synced structure snapshot (works on server and client). `BlockCount` = all blocks;
  `FunctionalBlockCount` = blocks with `Def.bFunctional`; `MachineCount` = `Refiner` + `Assembler` + `AssemblerAdvanced`;
  storages = for every block with `Def.bStoresItems`: `InputItems` (kind 0) and `OutputItems` (kind 1) when the array is
  non-empty; per-entry item count and mass = `Σ ExoItems::Find(id)->MassKg * Count` (`ExoItems::Find` fallback 0 kg).
  Energy fields are copied from the structure snapshot (`StoredWh/CapacityWh/TotalGenW/TotalUseW/BalanceW`).
- `FExoPlayerInfo`, `FExoSpawnOption` USTRUCTs (shared with the PC RPCs and the UI).
- Helpers: `ItemMassKg`, `StacksMassKg`, `ComputeRespawnLocation`, `ApplySetRespawnPoint`, `GetWorldSpawnLocation`,
  `BuildSpawnOptionsFor`, `BuildSpawnOptions`, `ResolveRespawnLocation`, `ApplyRespawnVitals`, `ApplySetPlayerAccess`,
  `ApplyAdjustQueue`, `ApplyMoveItemBetween`, `BuildPlayerList`, `SelfTests`.

## 6. Persistence (`structures.exost`)

Additive structure-level JSON fields written by `ExportStructureJson` / read by `ImportStructureJson`:
`"respawn":{"enabled":bool,"x":..,"y":..,"z":..}`, `"allowedUse":[ids]`, `"allowedBuild":[ids]`.
Export sorts/dedupes the id arrays so export -> import -> export stays byte-identical. Import tolerates missing fields (old
saves: no respawn point, empty lists), ignores non-positive/non-numeric ids and normalises the lists to sorted unique arrays.
Format version stays 1 (additive).

## 7. Wind turbine rotor rendering and power env

- `AExoStructureActor` now ticks, but only while the structure has rotor instances (`bCanEverTick=true`,
  `bStartWithTickEnabled=false`, enabled in `SyncFromStructure` when `Rotors.Num() > 0`, disabled in `ClearAllInstances`).
- `SyncFromStructure`: **every** call (even when the visual hash matches) refreshes `RotorTargetSpeedByBlock` for complete
  turbine blocks: `TargetSpeed = Def.RotorMaxRadPerSec * clamp(OutPowerW / max(1, Def.PowerPeakW * 0.98), 0, 1.15)` with
  `OutPowerW` treated as 0 when the block is disabled or incomplete (`AExoStructureActor::ComputeRotorTargetSpeedRad`).
  The ISM rebuild still happens only when the visual hash changes (hash ignores `OutPowerW`/power state).
- Rotor rendering: for every complete `WindTurbine` block with `Def.RotorMeshPath` and `Def.RotorMaxRadPerSec > 0` (and the
  rotor mesh asset actually loads), one instance is added to a rotor ISM created through `GetOrCreateIsm(RotorMeshPath, "",
  collision=false, frameStyle=true)` (no collision, no shadow, movable; material from the mesh itself; keyed by mesh path so one
  ISM is shared per rotor mesh). Transform math (`AExoStructureActor::ComputeRotorBaseTransform` /
  `ComputeRotorInstanceTransform`; note UE's `A * B` applies `A` first and then `B`, i.e. `B` is the parent):
  `Base = FTransform(FQuat::Identity, Def.RotorOffsetCm) * FTransform(Block.LocalRot, CellLocalCm, Scale)` (hub pose in
  actor space: `Cell + LocalRot * (Scale * RotorOffsetCm)`, rotation = block rotation) and per frame
  `Xf = FTransform(FQuat(Def.RotorAxis, Angle)) * Base` (spin around the rotor axis in the hub frame; the hub never moves).
  Block angles/speeds survive ISM rebuilds (keyed by block index; stale keys pruned).
- `Tick`: cheap early-out when `Rotors.Num() == 0`; otherwise `CurrentSpeed = Lerp(CurrentSpeed, TargetSpeed, 1-exp(-dt/1.5))`
  (≈1.5 s time constant), `Angle = Fmod(Angle + CurrentSpeed*dt, 2π)`, one
  `UpdateInstanceTransform(i, Xf, bWorldSpace=false, bMarkRenderStateDirty=true, bTeleport=false)` per rotor instance.
  A first implementation used `Base * Spin`, which in UE's convention rotated the hub position around the block origin (the
  rotor orbited instead of spinning); caught in windowed QA (two frames 0.7 s apart) and fixed; the pose math is now covered
  by the `ExoBase::SelfTests` rotor check (hub fixed, blade tip stays on the 46 cm circle, yawed block rotates the hub offset).
- Power env: `SimTick` fills `Env.WindSpeedMps` from `UExoWindSubsystem::Get(World)->GetWindState().SpeedMetersPerSecond`
  (clamped >= 0, default 6 m/s when the wind subsystem is absent) - preserved from the DATA integration; `FExoPowerEnv` has no
  other new fields required by `ExoPower::TickStructure`.

## 7b. Block removal material refund (Stage 5.2 follow-up, RMB mallet dismantle)

TOOLS sends the existing `FExoConRequest{Type = RemoveBlock (3), A = StructureId, B = BlockIndex}` when the mallet is in
hand and RMB is pressed on a placed block. The server handler (`HandleRemoveBlock` -> `RemoveBlockAuthoritative`) keeps
its access/range validation (needs `CanBuild`: owner, public build or `AllowedBuildPlayers`; reach 900 cm + 100 slack) and,
only after those checks pass and only for player removals, refunds the materials actually invested in the block:

- `ExoBase::ComputeInvestedMaterials(Cost, Progress, Out)` mirrors the placement + `UpgradeBlock` mallet cost formula:
  - placement frame = 1 unit of the frame ingredient (first cost entry, `ExoStructureOps::FrameIngredientIndex`);
  - hits applied `h = clamp(Progress / 25, 0, 4)` (0 % -> 0, 1..24 % -> 0, 25..49 % -> 1, 50..74 % -> 2, 75..99 % -> 3,
    100 % -> 4);
  - `invested_i = [i == frame] + floor(max(0, C_i - [i == frame]) * h / 4)`. This equals placement + the sum of the first
    `h` `GetMalletStepCost` steps (telescoping), so at Progress 100 the refund is the exact full block cost and at 25 % it
    is the placement unit plus `floor(R/4)` of every other ingredient; a 0 % frame refunds only 1 unit of the first
    ingredient.
- `ExoBase::GrantRemoveRefund(Inventory, Refund, &Overflow)` calls `UExoInventoryComponent::GrantItem` per ingredient
  (merges into existing stacks, then fills empty slots, notifies). Items that do not fit are returned as overflow; the
  subsystem then drops each overflow stack as a regular `AExoItemPickupActor` in front of the player
  (`InitPickupServer`, same fallback as the inventory's own overflow drop) so nothing is lost silently. Without a world/pawn
  (tests) the overflow is logged as a warning.
- `By == nullptr` (system/world removals) -> no refund. Rejected removals (access/range) return before any refund/removal.
  The refund is granted once per accepted removal (before the block is detached; all failure checks already happened).
- Log per ingredient: `Con: RemoveBlock refund structure=%d block=%d '%s' progress=%d -> %s x%d`.
- This applies to every removal path that passes `By != nullptr` (RMB mallet dismantle, any `RemoveBlock` request, QA
  commands).

## 8. BasePanel interaction

`ExoInteraction::Compute`: a complete block with `Def.Family == BasePanel` produces the `UseBlock` prompt with key `F`,
Action `EXOLOC("Управление","Control")`, Target = block display name (e.g. «Панель управления базой») and SubTarget
`EXOLOC("Сводка базы, крафт, доступ","Base overview, crafting, access")`. All other functional blocks keep `OpenControlPanel`.
`ExoInteraction::Execute`: for a BasePanel block calls `UExoUISubsystem::OpenBasePanel(StructureId, BlockIndex)` (guarded so it
is skipped when the base panel or any control panel is already open); other blocks keep `OpenControlPanel`. The mallet-in-hand
hint behavior (bHasMallet/mallet in hand only) is untouched.

## 9. Self-tests (`ExoBase::SelfTests(OutPass, OutFail)`)

Wired by the integrator into `Tests/ExoSelfTestCommandlet.cpp` (not edited here); also runnable in-game through the
`ExoBaseSelfTest` exec command / `-ExoBaseSelfTest` command line switch. The suite covers (11 checks):
1. Permission matrix: owner / public use / public build / per-player use & build lists; `ApplySetPlayerAccess` grant/revoke,
   sorted unique lists, duplicate grant no-op, owner untouchable, flags 0 revoke-all.
2. 50 m protection: inside at 20 m, inside at the 5000 cm expanded edge, outside beyond it, owner exempt, unowned exempt,
   build grant lifts protection for that player only, revoke restores, use-only mode does not lift, public build lifts.
3. Respawn point: `ComputeRespawnLocation` = edge + 80 cm outside bounds on +X, Z = ground + 100 (no chunk world -> bounds min
   Z as ground), add/remove toggles flag + clears location.
4. Spawn options: option 0 world start, then respawn-enabled bases in id order, usable only (granted use / public use / own),
   private bases hidden, third player sees only world + public, distance calculated.
5. Death/respawn helpers: respawn vitals (Health 100, Water/Energy >= 60), `ResolveRespawnLocation` for -1 / granted base /
   private base / no-respawn / missing / 0.
6. AdjustQueue: auto-pick regular -> Assembler, advanced -> AssemblerAdvanced, fallback to advanced-only for regular recipes,
   no advanced assembler rejects advanced, explicit refiner rejected, merge same recipe, delta clamp 32, total cap 64,
   remove from last entries backwards across capable assemblers, explicit block removal, nothing-to-remove rejected.
7. MoveItemBetween: partial move, merge up to MaxStack then next empty slot, whole stack from ToSlot, conservation (50 ore),
   full destination rejected without touching the source, output -> container, invalid requests (same block, kind 2, bad slots,
   empty source).
8. GatherBase: counts, functional/machine counts from defs, weight from `ExoItems::Find()->MassKg`, totals, energy snapshot,
   respawn/owner/lists copy, 5 storage entries (container input, assembler input+output, refiner input+output) with slot counts
   and per-entry item/mass, unknown structure -> zero summary.
9. Persistence: respawn + allowed lists round-trip (stable re-export), legacy JSON without the fields defaults, unsorted/dup
   ids normalised on import.
10. Rotor target speed: 0 at 0 W, RotorMaxRadPerSec at PowerPeakW*0.98, clamp at 1.15x, 0 when disabled or incomplete;
    rotor pose: hub offset placed by the block-local transform (rotation + scale), spin keeps the hub fixed on the blade
    circle, a yaw-90° turbine rotates its hub offset (`(85,50,185)` -> `(-50,85,185)`).
11. Block removal refund: 100 % -> full cost (wood_wall + multi-ingredient base_panel), 25 % -> frame unit + floor(R/4),
    0 %/24 % -> only 1 unit of the first ingredient, 49/74/75/99/100 % buckets, equality with placement + first h
    `GetMalletStepCost` steps, grant into real transient inventories (full and 25 % refunds), full inventory reports the
    whole refund as overflow (to be dropped as pickups), `RemoveBlockAuthoritative(..., nullptr)` removes without refund,
    rejected access (private structure owned by another player) -> block stays and nothing is refunded, accepted player
    removal (complete wood_wall, and a 25 % base_panel) refunds the invested materials into the player's inventory.

Run result: `ExoBaseSelfTest` (exec command or `-ExoBaseSelfTest` command line switch, both in
`AExoPlayerController`) -> `Stage 5.2 base selftests: 11 passed, 0 failed`.

## 10. QA evidence

**Build**: `Build.bat ExoWorldEditor Win64 Development ... -WaitMutex -FromMsBuild -NoHotReload` -> `Result: Succeeded`
(retried through Live Coding locks and other agents' in-flight UI/Water files until the shared module linked).

**Selftests**
- Commandlet `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended ...` (after the final build):
  `=== Self-test finished: 404 checks, 0 failures ===`. (Note: `ExoBase::SelfTests` is not yet wired into
  `Tests/ExoSelfTestCommandlet.cpp` - that file is owned by the integrator; a previous run before the integrator updated the
  Stage 4 "keeps health floor at 1.0" assertion failed on that legacy check, which is superseded by the Stage 5.2
  death-at-0 rule.)
- `ExoBase::SelfTests` via `-ExoBaseSelfTest` (game run) and the `ExoBaseSelfTest` exec command:
  `Stage 5.2 base selftests: 11 passed, 0 failed` (all 11 labels `[PASS] Stage 5.2 base: ...`).

**Windowed QA** (1600x900, `-game -windowed`, slot `QABase52f`, `-ExecCmds="Exo.UI.QAScript '...'"`, log lines below):
```
ExoConDemo: built structure #1 with 16 blocks (16 complete, 0 rejected, 0 stalled) at (-40000, 19700, 2100)
  block #14 base_panel cell=(6,0,1) ... | block #15 wind_turbine_small cell=(0,0,1) out=67.5W
ExoBaseInfo: structure #1 owner=256 blocks=16 functional=11 machines=2 | items=23 weight=41.70 kg | energy stored=1.7/2250.0 Wh gen=922.4 W use=40.0 W balance=302.4 W | respawn=0 ...
Stage 5.2 base selftests: 11 passed, 0 failed
Con: SetRespawnPoint structure=1 added respawn=(-39600.0, 19980.0, 2144.7) (player 256).
Con: SetPlayerAccess structure=1 target=777 flags=3 allow=1 -> use=[777] build=[777] (owner 256).
ExoBaseInfo: ... respawn=1 (-39600.0, 19980.0, 2144.7) | allowedUse=[777] allowedBuild=[777] ...
Con: SetPlayerAccess structure=1 target=777 flags=0 allow=0 -> use=[] build=[] (owner 256).
NotifyPlayerDied: ExoPlayerController_0 died -> spawn select with 2 option(s) (1 base(s) with a respawn point).
Client_ShowSpawnSelect: 2 option(s) shown to ExoPlayerController_0.
Server_RequestRespawn: ExoPlayerController_0 respawned at option=1 location=(-39600.0, 19980.0, 2144.7) yaw=-90.0.
Client_OnRespawned: ExoPlayerController_0 is alive again.
```
Screenshots (Docs/Screenshots): `stage52_base_qa_demo.png` (demo base incl. base_panel + wind turbine, gen 922 W),
`stage52_base_qa_spawnselect.png` (death screen: «Вы погибли», «Точка старта» 5 m, «База #1» 6 m, «Возродиться»),
`stage52_base_qa_respawned.png` (after respawn at the base point facing the base).

**Rotor animation QA**: three captures 0.7 s apart (`ROTOR_A/B/C`) of the same static camera: the turbine hub stays fixed
above the tower while the blades show different angles in every frame; the rotor region changes between frames (mean abs
diff ~9.2) while the rotor itself never leaves the hub. A first version composed the spin as `Base * Spin`, which in UE's
`A * B` convention (apply A, then B) rotated the hub position around the block origin (rotor orbiting); it was caught by
these captures, fixed to `Spin * Base` and is now covered by the selftest rotor-pose check.

**Base panel prompt QA** (`ExoBaseUsePanel` exec, teleports 2.3 m in front of the base_panel block, aims and presses F):
```
ExoBaseUsePanel: prompt valid=1 kind=7 key='F' action='Управление' target='Панель управления базой' sub='Сводка базы, крафт, доступ' structure=1 block=14 (expect structure=1 block=14).
ExoBaseUsePanel: PASS execute=1 basePanelOpen=1 structure=1 block=14 (expect 1/14).
```
(screenshot `Docs/Screenshots/stage52_base_qa_panel_fprompt.png`).

**Material refund**: covered by selftest check 11 (real `RemoveBlockAuthoritative` calls with a transient PlayerController +
inventory: rejected access keeps the block and refunds nothing; an accepted removal refunds the full wood_wall cost; a 25 %
base_panel refunds frame + floor(R/4); system removal `By == nullptr` removes without refund). In-game the client RMB sends
`RemoveBlock` (`UExoBuildComponent::TryMalletDismantle` -> `Sub->SendRequest(RemoveBlock{A=StructureId,B=BlockIndex})`), the
server logs `Con: RemoveBlock refund structure=... -> <item> x<count>` per ingredient and grants to the player's inventory
(overflow -> pickup at the feet). Windowed request-path QA (`ExoBaseDismantle 15` on the demo base, slot `QABase52r`):
```
ExoBaseInfo: structure #1 ... blocks=16 functional=11 ... items=23 weight=41.70 kg ... gen=924.3 W ...
Con: RemoveBlock refund structure=1 block=15 'wind_turbine_small' progress=100 -> steel_plate x2
Con: RemoveBlock refund structure=1 block=15 'wind_turbine_small' progress=100 -> motor x1
Con: RemoveBlock refund structure=1 block=15 'wind_turbine_small' progress=100 -> metal_grid x2
Con: RemoveBlock refund structure=1 block=15 'wind_turbine_small' progress=100 -> wire x1
Con: RemoveBlock refund structure=1 block=15 'wind_turbine_small' progress=100 -> fasteners x2
Con: RemoveBlock structure=1 block=15 'wind_turbine_small' cell=(0,0,1) removed, 15 blocks remain.
ExoBaseInfo: structure #1 ... blocks=15 functional=10 ... items=22 weight=40.60 kg ... gen=489.1 W ...
Stage 5.2 base selftests: 11 passed, 0 failed
```
(the refund equals the full small-wind-turbine Big cost from the registry; same run's selftest logs show system removal
`structure=91` with no refund line, accepted player removal `structure=92 'wood_wall' progress=100 -> plank x4`, rejected
private structure `93` untouched with no refund, and a 25 % `base_panel` refunding only its frame ingredient `circuit x1`).

## 11. Limitations / notes

- Server-side enforcement only for block placement/upgrade/remove/dig; the client build preview does not pre-hide protected
  zones (the server rejects with a log/toast).
- No admin/operator role exists yet: "owner" is `FExoStructure::OwnerPlayerId` (plus host owning unowned structures without a
  PlayerState); `SetPlayerAccess` is owner-only.
- Offline player names in the player list fall back to «Игрок #id» (no persistent name lookup for offline ids).
- Respawn point location is computed from the structure bounds + terrain height; it does not raycast against player-built
  caves/roofs or water (a base enclosed in a cave may want a manual placement in a future stage).
- Protection is an AABB expansion (5000 cm on each axis) of the structure block bounds.
- Rotor meshes: if `/Game/Construction/Meshes/SM_Con_wind_turbine_rotor` is missing the rotor is skipped (no placeholder cube).
- UI-BASE methods (`OpenBasePanel`, `ShowSpawnSelect`, ...) are called through compile-time detection idioms, so the backend
  compiles and works both before and after the UI headers land.
- Block removal refund: the refund goes to the remover's inventory (whoever passed the `CanBuild` check), even if the
  structure is owned by another player who granted build access; nothing is deducted from the owner. Blocks removed
  through the legacy Stage 4 `UExoBuildingSubsystem` are a separate system and are not part of this refund.
- `ExoBase::SelfTests` is not yet called from `Tests/ExoSelfTestCommandlet.cpp` (integrator wiring); it runs through
  `ExoBaseSelfTest` / `-ExoBaseSelfTest` and is ready for `RunAgentSuite`-style wiring (`ExoBase::SelfTests(Pass, Fail)`).
