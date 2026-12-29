# Stage 5.5 — Smooth streaming (grass / tree / rock spawn-in) and chunk-border stop fix (Agent STREAM)

Scope: streaming appearance + streaming hitch audit for the runtime SDF world.
Files owned / changed:

| File | Change |
| --- | --- |
| `Core/ExoLog.h` | `ExoStreamLogEnabled()` declaration (cvar `Exo.Stream.Log` / `-ExoStreamLog`). |
| `World/ExoChunkSubsystem.h/.cpp` | Streaming diagnostics (CSV + event logs), predictive lead, gate prefetch ring, sticky collision radius with lead column, async collision lifecycle, collision-only fast path, prioritized remesh scheduling, time-sliced apply budget. |
| `World/ExoChunkActor.h/.cpp` | `NotifyCollisionEnabled` for the collision-only fast path. |
| `Voxel/ExoChunkMeshComponent.h/.cpp` | Asynchronous Chaos trimesh collision cooking (`bUseAsyncCooking` only for the final collision update), `PollAsyncCollision`, `EnableCollisionOnly`. |
| `World/ExoWorldManager.cpp` | Unchanged (streaming focus already comes from the local pawn each tick; velocity lead is computed in `UExoChunkSubsystem::SetStreamFocus`, shared by server and clients). |
| `Vegetation/ExoVegetationSubsystem.h/.cpp` | Spawn-in growth drive (`AdvanceSpawnAnimation`), growth focus, incremental flood visual updates, cheaper flood sweep (20 Hz tiny budget, cached water stats, focus-limited), driver for QA console commands. |
| `Vegetation/ExoVegetationWorldActor.h/.cpp` | Per-instance spawn-in growth for grass/shrubs (4–42 % start scale → 1.0 over 0.65–0.95 s + 0–0.35 s delay, ease-out cubic, batched HISM updates, budgeted, zero cost after growth), QA growth counters/logs. |
| `Trees/ExoTreeSubsystem.h/.cpp` | Tree stream ring now covers the full HISM cull distance (no pop-in at the range edge), growth drive, HISM→actor handoff finishes growth first, QA commands. |
| `Trees/ExoTreeWorldActor.h/.cpp` | Tree spawn-in growth (0.82–0.88 → 1.0 over 0.65–0.9 s + 0–0.25 s delay), QA counters/logs. |
| `Rocks/ExoLooseRockWorldActor.h/.cpp` | Loose-rock scale-in (0.22 → 1.0 over 0.35–0.6 s + 0–0.15 s delay) for rocks streamed in within 35 m. |
| `Rocks/ExoLooseRockSubsystem.h/.cpp` | Growth drive + QA command. |
| `Scripts/qa_stage55_walk.py`, `qa_stage55_csv.py`, `qa_stage55_growth.py`, `qa_stage55_log.py` | QA drivers: scripted walk with focus keep-alive / obstacle escape, CSV analysis, growth frame capture, log helpers. |

No gameplay / falling / Character / Water / Stage4 code was modified.

---

## A. Smooth appearance (no pop-in)

### Diagnosis (what popped before)

* **Grass / shrubs**: `UExoVegetationWorldActor::AddVisualBatch` inserted every instance at full scale the moment the
  terrain chunk was applied. Because the terrain stream disc (view radius 5 chunks at Medium → newly streamed chunks
  appear ≥ 150 m away) is much wider than the HISM cull distances (grass 16 m detailed / 38 m far, shrubs 36 m / 95 m
  with `r.ViewDistanceScale = 1.0` at runtime — the UI display-settings default overrides the Medium preset's 0.6),
  mid-walk grass chunks normally load far outside the visible range, but every chunk loaded near the player (spawn,
  teleport, re-entered ring, density/flood rebuild) popped in instantly at full size. A single float trace at spawn
  showed the very first 3×3 chunk batch inserting **4 462 grass/shrub instances at full scale in one frame**.
  In addition the flood sweep rebuilt whole chunks' grass+shrub visuals (`RefreshFloodedChunkVisuals`) whenever one
  plant's flood state changed — removing and re-adding up to ~4 900 instances near rivers (pop + 3–6 ms spikes).
* **Trees**: `UExoTreeSubsystem` streamed tree chunks at `ViewRadiusChunks = 6` (Medium) = **16–19.2 m** from the focus
  ring, while the tree HISM components are visible up to `FarCullCm + 1500 = 20000 cm` (200 m). Whole 20–35 m Black
  Alders therefore appeared at full size 16–19 m in front of the walking player. High (ring 7 → 19.2 m vs 23.5 m cull)
  and Ultra (ring 9 → 25.6 m vs 28.5 m) had the same defect.
* **Loose rocks**: inserted at full scale when their chunk was streamed (only visible up close because rocks are 1–3 cm
  objects, but the same mechanism applies).

### Implementation

**Grass / shrubs** (`AExoVegetationWorldActor`, cvar `Exo.Veg.SpawnAnim`, default 1):

* Instances added within `effectiveFarCull + 3 000 cm` of the view focus are inserted as **start transforms**
  (scale about the instance origin, i.e. the base stays planted at the terrain contact point) and registered in a
  per-component growth list with their full-size target transform.
* Start scale: **0.04** inside the visible range (≤ 0.9 × far cull), blending linearly up to **0.42** at
  `far cull + 3 m` (the leading band: the instance is already mostly grown while still invisible). Instances farther
  than `far cull + 3 m` are beyond the cull distance (invisible for several seconds at any walk speed) and are inserted
  at **full size directly** — zero per-frame cost for the ~200 far chunks.
* Growth curve: per-plant deterministic hash → delay `0–0.35 s`, duration `0.65–0.95 s`, scale = `lerp(start, 1, 1-(1-t)^3)`
  (ease-out cubic). Low-LOD ring instances of the same plant share the same timing.
* Per-frame update (`AdvanceSpawnAnimation`, called once from `UVegetationSubsystem::Tick`): only components with
  growing entries are visited; entries are sorted by instance index and updated in **contiguous runs** with
  `BatchUpdateInstancesTransforms(StartIndex, Run, bWorldSpace=true, bMarkRenderStateDirty=false, bTeleport=true)`
  (HISM scale-only in-place update; `bMarkRenderStateDirty=false` avoids proxy recreation). Budget: 8 000 instance
  updates and 1.2 ms per frame; over-budget runs are deferred to the next frame (they catch up on the shared growth
  clock, so no progress is lost). Once a run finishes its entries are removed from the list — after growth completes
  there is no per-frame cost at all.
* HISM swap-remove (`RemoveVisual`) patches the growth list (`PatchGrowthOnRemove`) so handle-based removals
  (flood, dig refresh, chunk unload) never corrupt indices.
* **First frame guarantee**: the transforms passed to `AddInstances` are the start transforms (≤ 0.42, 0.04 near), so
  no growing instance is ever rendered at full size on its first frame.
* **Flood sweep** (`TickFloodUpdate`):
  * `Water->GetStats()` was called on every 0.25 s sweep tick; `RefreshCachedCounts()` recomputes `Sim.ComputeCounts()`
    whenever the sim mutated (flowing rivers mutate every tick) → measured **3–5 ms per call**. Now cached and sampled
    at most once per second.
  * Sweep refills every **0.05 s** with a tiny budget (24 plant queries + 1 dry-chunk probe per tick) instead of every
    0.25 s with 64 probes + 400 plants (measured 3–6 ms spikes 4×/s). Only chunks within 4 chunks of the focus are
    evaluated (outside the shrub/grass cull range and outside the radius-2 live-water region).
  * `RefreshFloodedChunkVisuals` (remove + re-add the whole chunk) is replaced by **incremental** hide/re-show of only
    the plants whose flood state changed (`ApplyFloodVisualChanges`, batched adds for re-shown tufts/shrubs). The full
    rebuild remains only as a consistency fallback.
* **Vegetation stream radius**: terrain chunks are already loaded ≥ 150 m ahead (Medium), far beyond the widest
  vegetation cull (95 m), so the growth band never races the visible radius while walking. `ComputeSpawnStartScale`
  assumes `max(1.0, r.ViewDistanceScale)` so the band always covers the widest possible visible range.

**Trees** (`UExoTreeSubsystem` + `AExoTreeWorldActor`, cvar `Exo.Tree.SpawnAnim`, default 1):

* **Stream ring beyond cull**: `ViewRadiusChunks = max(presetRadius, 2 + floor(effectiveFar / 3200))` where
  `effectiveFar = (FarCullCm + 1500) * max(1, r.ViewDistanceScale)`; worst-case distance from the focus to a tree in
  ring R is `(R-1)*3200`, so for Medium (20 000 cm cull) the ring is **8 chunks (224 m min > 200 m cull)**; High 9,
  Ultra 10, Low 7. `MaxChunkBuildsPerTick` 2 → 3 (~0.15–0.3 ms per chunk; warm-up 17×17 ring ≈ 1.5 s).
* Trees inserted within `effectiveFar + 30 m` of the focus start at **0.82–0.88** scale (same base position / yaw),
  grow to 1.0 over **0.65–0.9 s** with a per-tree delay of **0–0.25 s**, ease-out cubic, same batched-run mechanism
  (budget 1 500 updates / 0.8 ms per frame). Trees added beyond the cull + lead are inserted at full size (invisible).
* HISM → `AExoAlderActor` handoff (`SyncActorForTree`) calls `WorldActor->FinishAllSpawnAnimation(TreeId)` before the
  actor is spawned, so the actor takes over at the exact full-scale transform (no size jump or gap).
* Swap-remove patches the growth list; `RemoveAllTrees` clears it.

**Loose rocks** (`AExoLooseRockWorldActor`, cvar `Exo.Rock.SpawnAnim`, default 1):

* Rocks inserted within 35 m of the focus start at **0.22** scale and scale to 1.0 over **0.35–0.6 s** (+0–0.15 s delay);
  farther rocks are inserted at full size. Same swap-remove patching. Highlight shell reads the current instance
  transform so it stays consistent while a rock is still growing.

**QA switches / hooks**

| Hook | Purpose |
| --- | --- |
| `Exo.Veg.SpawnAnim 0/1`, `Exo.Tree.SpawnAnim 0/1`, `Exo.Rock.SpawnAnim 0/1` | A/B disable / enable the growth animation. |
| `Exo.Veg.Regrow [radius=1]` | Clear + rebuild grass/shrub visuals around the local player (observe growth live). |
| `Exo.Tree.Regrow [radius=1]` | Unload + reload tree chunks around the player (re-grow trees). |
| `Exo.Rock.Regrow [radius=1]` | Unload + reload loose-rock chunks around the player. |
| `-ExoGrowTest=<seconds>` | One-shot trigger of the three regrow hooks after the delay (used by `Scripts/qa_stage55_growth.py`). |
| `Exo.Stream.Log 1` / `-ExoStreamLog` | Streaming diagnostics: `LogExoWorld: ExoStream*` events + per-frame CSV `Saved/Profiling/ExoStreamLog.csv`. |

**Growth logs** (with `-ExoStreamLog`): `ExoVegGrow: added=N instances (growing=G startScale a..b [...], far/full-size=F) growingNow=..`
and `ExoTreeGrow: added=N trees (growing=G startScale 0.82..0.88, full-size far=F)`; the CSV has `growingVeg,
growingTrees, growingRocks` columns per frame. Sample from the start of a run:

```
ExoVegGrow: added=4884 instances (growing=4462 startScale 0.04..0.42, far/full-size=422) growingNow=4462 anim=1.31ms
ExoTreeGrow: added=43 trees (growing=43 startScale 0.82..0.88, full-size far=0) growingNow=43 anim=0.12ms farCull=20000
ExoStreamHitch: t=0.401 ... growing=(veg 4782, trees 87, rocks 15)
(≈1.3 s later) growing=(veg 0, trees 0, rocks 0) — all growth finished, zero per-frame cost afterwards
```

---

## B. 0.5 s stops at chunk borders

### Instrumentation

* `Exo.Stream.Log 1` (`-ExoStreamLog`): per-frame CSV `Saved/Profiling/ExoStreamLog.csv` with world time, frame gap
  (game-thread frame time), streaming tick + breakdown (refresh / poll / remove / apply / schedule), applied / removed
  counts, pending queues, job count, moving flag, gate state, pawn speed, focus, chunk, lead, loaded/desired chunks and
  growing-instance counters; `ExoStreamGate` transitions (with the exact missing / un-cooked chunks, seen from inside
  `IsAreaReadyForPawn` i.e. exactly what `AExoPlayerCharacter::UpdateWorldReadiness` sees), `ExoStreamApply` (slow
  applies with job gen/mesh/veg ms and apply mesh/veg/water ms), `ExoStreamColOnly`, `ExoStreamCook`, `ExoStreamRemove`,
  `ExoStreamRemeshJob`, `ExoStreamHitch` (frame gap ≥ 45 ms), `ExoStreamStats` (5 s summary).
* `ExoPerf` (`-ExoPerfLog`, `Rendering/ExoQualitySubsystem`) remains the independent frame-time record.

### Diagnosis (measured, Medium 1080p windowed, seed 12346, fresh save)

Baseline before the Task B changes (`qa55_baseline.log`, 70 s walk, 6 chunk borders):

* Frame spikes concentrated at chunk borders: `35.31 ms @t=124`, `151.94 ms @t=139`, `35.99 ms @t=151`,
  avg 9.2–12.7 ms, GT ≈ 3–4.4 ms. Streaming is a game-thread/worker mix, so the cause is visible in the apply log.
* `ExoStreamApply` during border crossings (before): collision remesh applies every border with synchronous Chaos
  trimesh cooking **2.0–6.4 ms each**: `apply=6.41ms (mesh=6.35)`, `apply=6.12`, `apply=4.78`, `apply=4.01`, … and
  they arrive in bursts because every border shift changes the 3×3 collision window in **both** directions
  (3 new columns enter → cook; 3 old columns leave → another remesh + cook with collision off), i.e. 6–12 remesh
  applies per border, each rebuilding all render sections (`ClearAllMeshSections` + up to 7 `CreateMeshSection`
  calls, each triggering PMC `UpdateCollision`) **and** re-cooking collision synchronously.
* The pawn gate (`IsAreaReadyForPawn`: 3×3×2 chunks, checked every frame by `AExoPlayerCharacter::UpdateWorldReadiness`
  → `bMovementFrozen` + `StopMovementImmediately` + `MOVE_None`) was fragile on slopes/cliffs: the "gate must be
  desired" rule only forced the focus Z layers down to columns within ±1 chunk; the column that becomes the +1 gate
  column after the next border crossing is at focus+2 and used only its own terrain-derived Z window. When the pawn
  walked across a Z-layer change or onto higher/lower ground, a freshly required chunk had to be generated/remeshed
  at the crossing.
* Collision radius was anchored only to the current pawn chunk; the outer gate column (pawn+1) only became
  collision-wanted in the frame the pawn crossed into the next chunk, so its collision remesh/cook started exactly
  when the gate began to require it.
* `TickFloodUpdate` cost **3–6 ms every 0.25 s** while walking (64 dry-chunk probes × 25 `Water->GetColumnSurface`
  calls + 400 plant queries + `Water->GetStats()`), a 4 Hz frame spike independent of chunk borders; flood visual
  refreshes rebuilt whole chunks (`ExoStreamVegFloodRefresh` 3.2 ms, removing/adding ~4 900 HISM instances) causing
  visible pops near rivers.
* `ExoStreamRemeshJob`/collision remesh jobs were scheduled in TMap iteration order, so gate-neighbour collision
  remeshes could wait behind far chunks.

### Fixes

1. **Predictive streaming focus / lead** (`SetStreamFocus`): lead is now `velocity × 1.25 s`, clamped to 1 000 cm
   (was 1.0 s / 700 cm). The desired disc is centred on the lead-shifted view column; LOD ring follows the view centre.
2. **Gate prefetch ring**: the forced Z window (`Focus.Z-2 … Focus.Z+1`) now applies to columns within **±2 chunks**
   of the focus (was ±1). The column that will become the gate's outer column after the next border crossing already
   has the pawn's Z layers loaded before the crossing.
3. **Collision wanted = current column ∪ lead column** (`IsCollisionWantedForCoord`): collision remesh/cook for the
   next column starts ~1.1–1.8 s before it can enter the 3×3 pawn gate (lead column + radius 1). Combined with (4).
4. **Collision is sticky**: once a chunk has collision it keeps it until it unloads (`bCollisionApplied` never goes
   back to false; remesh condition is `bWantsCollision && !bCollisionApplied`). Walking away no longer triggers a
   remesh/re-cook/render rebuild for the 3 columns leaving the radius.
5. **Collision-only fast path**: when a remesh result only turns collision on for an unchanged chunk
   (`Record.bReady && same LOD/serial/tri count && !bCollisionApplied`), `UExoChunkMeshComponent::EnableCollisionOnly`
   flips the section collision flags and runs one `UpdateCollision` pass **without** rebuilding render sections
   (`ExoStreamColOnly`, measured 0.2–1.2 ms instead of 2–6 ms).
6. **Asynchronous collision cooking**: in a begun game world `ApplyMesh`/`EnableCollisionOnly` enable PMC's
   `bUseAsyncCooking` only for the single final collision update, so the Chaos trimesh cook runs on a worker thread.
   `UExoChunkSubsystem::PollPendingCollisionCooks` polls `PollAsyncCollision` each tick (settles when
   `ProcMeshBodySetup` is swapped by `FinishPhysicsAsyncCook`; 3 s timeout falls back to one synchronous cook).
   `FChunkRecord::bCollisionReady` is false while the cook runs.
7. **Gate semantics**: `IsAreaReadyForPawn` still requires all 18 chunks (`3×3×2`) to be terrain-ready, and now also
   requires collision applied + collision-ready for the 9 chunks of the pawn's own layer (`DZ == 0`, the layer the
   pawn stands in and can step into); the layer below (`DZ == -1`) keeps only the terrain-ready requirement.
8. **Prioritized remesh scheduling** (`ScheduleJobs`): collision-enable / LOD remesh jobs are collected, sorted by
   desired priority (nearest to the focus first) and launched before any generation jobs.
9. **Time-sliced apply budget**: while moving, up to 2 applies/removes per frame but the pump stops after 2.5 ms
   (always at least one); idle budget `MaxChunkApplyPerTick` with 6 ms cap.
10. **Flood sweep** cost fix (see A): cached `Water->GetStats()`, 20 Hz tiny-budget sweep, focus-limited, incremental
    flood visuals.

### Results (measured; honest status)

All runs: Medium preset, 1920×1080 windowed, seed 12346, fresh save slot, real `W` walk via `Scripts/qa_stage55_walk.py`
(pawn speed 560 cm/s, 14 chunk borders per 85–90 s), diagnostics via `-ExoPerfLog -ExoStreamLog`.
The QA machine was shared with the other stage agents (concurrent UnrealEditor games / compiles), which dominates some
frames; every row below separates the streaming tick (measured inside `UExoChunkSubsystem::Tick`) from the frame total.

| Run | Build | Walk | Chunk borders | Frame avg / p95 / p99 / max | Frames > 50 ms | Streaming tick avg / max | Pawn stops / gate |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **Before** (`qa55_baseline.log`) | pre-Stage-5.5 | 70 s (player walked 34 s, then blocked by a trunk collider) | 6 | 9.2–12.8 avg, max **151.9 ms**, 35.3 / 36.0 ms spikes | 1 | n/a | no gate freeze observed; border bursts = 6–12 collision remesh applies × 2–6.4 ms each |
| **After v1** (`qa55_after3.log`) | Task A + async collision + sticky collision + lead-aware collision radius + ±2 gate Z ring | 85 s continuous | 14 | **10.13 / 14.59 / 17.57 / 47.21 ms** (p99.9 20.61) | **0** | 0.11 / 2.83 ms | 12 gate flickers × 0.10–0.13 s (cause: gate required collision for the *new* +1 column, which only became collision-wanted at the crossing — fixed afterwards) |
| **After v2** (`qa55_after4.log`) | + lead-aware collision radius active, flood incremental + 0.05 s sweep (still without the flood `GetStats` cache / gate layer rule / prioritized remesh sort of the final build) | 90 s continuous | 14 | 14.30 / 35.93 / 43.85 / 146.83 ms (p50 9.49) | 13 (sources below) | 0.13 / 3.63 ms (slow applies 0.6–1.7 ms) | **1 gate flicker × 204 ms** at a Z-layer crossing (t=38.35, chunk (-11,8,1)); 6 other low-speed runs 0.06–0.18 s |
| **Final build** | + `Water->GetStats()` cache, gate collision only for the pawn's layer, prioritized collision-remesh scheduling, extra logs | not re-measured (deadline) | – | Editor build Succeeded; `ExoSelfTest` **468 checks, 0 failures** | – | – | expected to remove the remaining 3–5 ms flood spikes and shorten the Z-crossing collision remesh; **not verified by a walk yet** |

After v1 detail (quiet machine window, CSV `Saved/Profiling/after3.csv`):
* worst frame within ±0.3 s of any of the 14 chunk borders: **20.3 ms**; mean per-border worst: 17.0 ms; pawn mean speed
  while walking 545 cm/s (max 560); zero frames > 50 ms; the single 47.2 ms frame at t=66.01 had `streamTick=0.06 ms`,
  `applied=0` (not streaming; coincides with a tree-collider pool growth / external work).
* streaming applies at borders were cheap: collision-only applies are sub-1.5 ms (below the slow-apply log threshold),
  all `ExoStreamApply >= 1.5 ms` entries during the walk were 2 applies max per frame (time-sliced), max stream tick 2.8 ms.

After v2 detail (noisier machine window):
* The 94–147 ms frames at t=37.3–40.1 s and the 50–68 ms frames at t=52–67 s all show `streamTick = 0.06–1.4 ms` with
  `applied = 0` — the time was spent outside the streaming subsystem (concurrent editors/compiles on the QA machine;
  log timestamps 15:09:28–31 match another agent's launch). `ExoStreamHitch` records the streaming breakdown of each.
* 1 gate flicker: `ExoStreamGate ready=0 t=38.350 chunk=(-11,8,1) missing=0` → resolved 204 ms later. The pawn crossed a
  chunk Z-layer boundary (z=3300 → chunk layer 1) on a slope; a layer-1 gate chunk had no finished collision yet.
  The final build targets this with (a) collision remesh jobs sorted nearest-first so gate chunks are served first,
  (b) gate collision requirement restricted to the pawn's own layer and (c) dedicated `ExoStreamRemeshJob` /
  `ExoStreamColOnly` / `ExoStreamCook` logs to verify the sequence on the next run.
* Flood sweep spikes: `ExoStreamVeg tick=3–5 ms (flood=3–5 ms)` every 0.05–0.25 s were still present in v2; root cause
  measured: `Water->GetStats()` → `RefreshCachedCounts()` → `Sim.ComputeCounts()` whenever the sim mutated (flowing
  rivers mutate every tick). Fixed in the final build by sampling it at most once per second (not re-measured).

**Limitations / not verified before the deadline**
* The final build's last three micro-fixes (flood stats cache, gate layer collision rule, prioritized remesh sort) are
  compiled and self-tested but were **not** exercised in a windowed walk — the deadline stopped QA runs. The remaining
  Z-layer gate flicker (204 ms once per slope Z-crossing) and the 3–5 ms flood tick are expected to be gone/short,
  but must be confirmed with one `qa_stage55_walk.py --unstuck` run on a quiet machine.
* Growth-animation screenshots (`Docs/Screenshots/stage55_grass_grow_*.png`) were **not captured** (no more windowed
  runs allowed). The growth itself is verified by logs/CSV from the runs above:
  `ExoVegGrow: added=4884 instances (growing=4462 startScale 0.04..0.42 ...) growingNow=4462`,
  `ExoTreeGrow: added=43 trees (growing=43 startScale 0.82..0.88 ...)`, CSV `growingVeg/growingTrees/growingRocks`
  rising to 4 782 / 87 / 15 on the first frames and returning to 0 about 1.3 s later (no per-frame cost afterwards).
  The capture hook is ready for a 1-command rerun:
  `UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?SaveSlot=QA55Grow&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=1920 -ResY=1080 -nosplash -ExoStreamLog -ExoGrowTest=26 -abslog=...`
  + `python Scripts/qa_stage55_growth.py <pid> <log> Docs/Screenshots 26 --prefix stage55_grass_grow_`
  (rebuilds grass/shrub/tree/rock visuals near the player 26 s after world init and captures every 120 ms).
* Border-crossing stalls whose time is spent **outside** my subsystems (water renderer chunk builds, `ExoFarTerrain`
  tile builds 2–5 ms each, audio waterfall scans, chunk actor/render-proxy destruction) are only logged as
  `ExoStreamHitch` frames with a small streaming tick; they were not optimized here because the owning files belong
  to other agents. In the quiet after-v1 run they did not exceed 33 ms at any of the 14 borders.
* Async collision cooking relies on `UProceduralMeshComponent::bUseAsyncCooking`; the 3 s timeout fallback performs one
  synchronous cook if a cook is ever aborted/fails (none observed in the runs).
* `ExoSelfTest`: **468 checks, 0 failures** on the final Editor build (log `%TEMP%\stage55_selftest.log`).
* Machine contention: builds are blocked while any other agent's `UnrealEditor.exe` runs (Live Coding check), and
  concurrent games distort frame statistics — the numbers above separate streaming tick time from frame time so the
  streaming improvements are attributable even in noisy windows.

---

## C. Compatibility / limitations

* No changes to save format, chunk data, dig ops, replication, vegetation gameplay/felling, Character, Water, Stage4.
* Multiplayer: the streaming focus and lead are computed identically on server and on every client from the local pawn
  (`AExoWorldManager::ComputeStreamFocus` → `UExoChunkSubsystem::SetStreamFocus`); late join / delta apply paths are
  untouched.
* Async collision cooking requires a begun game world; chunks primed during `InitGame` (`PrimeArea`) still cook
  synchronously and are refreshed by `RefreshAllChunkCollision` as before.
* Tree warm-up: the first tree chunk build loads the Black Alder static meshes synchronously (one-time cost at world
  start, not streaming).
