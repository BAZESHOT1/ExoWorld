# Stage 5.7 PERFORMANCE OPTIMIZATION — Agent OPT-WORLD (water renderer, far terrain, voxel chunks, structures)

Scope: per-frame / steady-state CPU of the world layer (far terrain, chunk streaming) and the water renderer.
Owned files touched (nothing outside this list was modified):

| File | What changed |
|---|---|
| `Source/ExoWorld/World/ExoChunkSubsystem.h` | New `GetRecordsRevision()` (line 190), `bScheduleDirty` / `LastScheduleLeadChunk` / `LastScheduleFocusChunk` / `RecordsRevision` members (lines 270–283). |
| `Source/ExoWorld/World/ExoChunkSubsystem.cpp` | `ScheduleJobs()` now runs only when dirty (`bScheduleDirty`, lines 863–876) instead of every tick; dirty set on every state change: job slot freed (`PollJobs` line 1014, `ReleasePendingJobKey` line 1072), record applied (`ApplyJobResult` line 1273), record removed (`PumpPendingRemovals` line 798), record added (`PumpPendingApplies` line 1143, `PrimeArea` line 1445), desired set rebuilt (`RefreshDesiredChunks` line 720), world init/shutdown (lines 382, 427), focus / predictive lead chunk change (`SetStreamFocus` lines 552–559). `RecordsRevision` bumped on every `Records` add/remove/reset (lines 426, 797, 1143, 1445). |
| `Source/ExoWorld/World/ExoFarTerrainSubsystem.cpp` | `PollLoadedChunks()` uses the chunk record-set revision (`GetRecordsRevision()`) and only re-collects the footprint when it changed (lines 960–975); the 425-tile "wanted" settle scan is skipped while settled (`bWantedSettled`, lines 1467–1507); Haze/HazeStart/HazeEnd MID scalars pushed only when changed (lines 1340–1360). |
| `Source/ExoWorld/Water/ExoWaterRenderer.h` | `FExoWaterChunkRender::InputHash / bHasInputHash` (lines 100–102). |
| `Source/ExoWorld/Water/ExoWaterRenderer.cpp` | New cvar `Exo.Water.UpdateHz` (default −1 = AUTO by quality preset `1.6 / 2.8 / 4.0 / 6.5 Hz`, 0 = legacy fixed intervals, >0 explicit Hz) driving the per-chunk rebuild min interval (lines 66–79, 730–748); quantized **input hash skip**: when the quantized simulation columns of a chunk did not change, the whole mesh generation (lip foam, two smoothing passes, 67×67 Catmull-Rom sub-grid sampling, shore-SDF clipping, triangulation) is skipped, not just the GPU upload (lines 877–930). Existing geometry-hash upload skip and quality contract (0 Low / 1 Medium / 2 High / 3 Ultra, `Exo.Water.Quality`) unchanged. |
| `Docs/STAGE_5_7_OPT_WORLD.md` | This report. |

Audited, **not** modified:
* `Construction/ExoStructureActor.cpp` — BUILD-ROT's final version already skips the wheel transforms (`FExoWheelInstance::LastAngleRad/SteerDeg/TravelCm/RideHeightBlocks/bHasApplied`), skips a whole track when neither `WheelAngleRad` nor any roller travel changed, disables actor ticking when no motion / animated part remains, and only creates static ISM batches for non-moving structures. No clearly safe additional win worth touching that file.
* `Voxel/*` (`ExoChunkMesher`, `ExoChunkMeshComponent`, `ExoChunkMeshComponent`, `ExoVoxelData`) and `World/ExoChunkActor.*` — meshing already runs on worker threads (`FExoChunkBuildTask`), collision cooks asynchronously (`PollPendingCollisionCooks`), render uploads are budgeted (1–2 per frame, time-sliced) and collision-only remeshes skip the render upload (`bCollisionOnly`).
* `Water/ExoWaterSimulation.cpp`, `ExoWaterSimCore.h`, `ExoWaterAtmosphere.cpp` — simulation already steps with a fixed-step accumulator + `TickBudgetMs`, activates at most one 32 m column per tick, and the mist atmosphere polls at 4 Hz through a fixed actor pool. `ExoWaterSubsystem::Tick` is budgeted; no per-frame O(cells) scan on the game thread was found outside the budget.
* `World/ExoFarTerrainActor.*` — already sets `CastShadow=false`, `ReceivesDecals=false`, `AffectDistanceFieldLighting=false`, `AffectDynamicIndirectLighting=false`, `VisibleInRayTracing=false`, `bUseAsOccluder=false`, `NoCollision`, single PMC section (1 draw call).

---

## 1. Findings

### 1.1 Far terrain tick (measured baseline: `tickMs avg 0.653 max 12.45`, 425 tiles, all visible)

`FExoFarTerrainImpl::Tick()` runs every frame and previously did, even in the (logged) steady state:
1. `PollLoadedChunks()` → `UExoChunkSubsystem::CollectLoadedChunks()`: **every frame** it iterated all loaded chunk records, default-constructed a `FExoChunkDebugInfo` per record (FIntVector, FBox, 7 scalars), computed `ChunkOriginCm` and `FBox`, then hashed the list to discover nothing changed. This is the dominant part of the 0.65 ms average and scales with loaded chunk count (hundreds of records).
2. The "ensure wanted tiles exist / queue bakes" loop: 425 `TMap::Find` + `TSet::Contains` + `++UseSerial` per frame even when every tile was already cached and nothing was in flight.
3. Three `SetScalarParameterValue("Haze" / "HazeStart" / "HazeEnd")` calls on the far MID every frame, regardless of change.

The `max 12.45 ms` tick is **not** steady-state work: it is a `RebuildRingMesh()` tick (rebuilds the merged 425-tile mesh on ring recentre / chunk footprint change / tile batches, `ApplyFarMesh` calls `CreateMeshSection` → new scene proxy + GPU upload, `buildMs avg 0.98 max 3.12`). Those rebuilds are already throttled by `Exo.FarTerrain.BuildInterval` (0.15 s) for tile arrival and happen once per >16 m camera drift / chunk footprint change. They are left as-is (see §4).

### 1.2 Chunk subsystem idle tick

`UExoChunkSubsystem::Tick()` is well budgeted for applies/removals (1–2 per frame, time-sliced to 2.5–6 ms) and async cooking, but called `ScheduleJobs()` **every frame** unconditionally. `ScheduleJobs()`:
* iterates every loaded record, does a `DesiredChunks.Find`, calls `IsCollisionWantedForCoord()` (which calls `IsStreamMoving()` → `GetWorld()` + time check) per record;
* then iterates every desired chunk, checks `Records.Contains` and `ActiveJobKeys.Contains`, building and sorting a candidate array (allocating `Reserve(DesiredChunks.Num())`) every frame.

When the stream is settled (nothing missing, nothing to remesh) all of that produced zero jobs, every frame. This is the idle CPU cost removed by the dirty flag.

### 1.3 Water renderer

* The renderer already avoided re-uploading identical geometry (`GeometryHash` → `RebuildSkips`) and throttled per-chunk rebuilds. What it did **not** avoid: re-running the full mesh generation for a flowing chunk whose simulation cells were dirtied again (the simulation marks flowing columns dirty every sim step) but whose quantized water surface / depth / velocity / body were unchanged. Generation allocates ~10 `TArray`s (40×40 + 67×67) per rebuild and does two smoothing passes + 67×67 Catmull-Rom sampling + SDF shoreline clipping.
* Rebuild cadence was hard-coded per quality (0.60 / 0.35 / 0.25 / 0.15 s), no cvar knob.
* Quality contract kept: Low = single normal layer, no refraction bend, sparkle 0.2×, 1 chunk/update; Medium = 2 layers, 0.6× sparkle; High = 1.0×; Ultra = 1.35× sparkle, 1.35 refraction, faster cadence. `Exo.Water.Quality`, `Exo.Water.Refraction`, `Exo.Water.Render`, `Exo.Water.Sections`, `Exo.Water.RenderRadius` polling untouched.

## 2. Changes in detail

### 2.1 Chunk subsystem (`ExoChunkSubsystem.h/.cpp`)

* `RecordsRevision` (uint64, starts at 1): incremented next to every `Records.Reset()` (ShutdownWorld line 426), `Records.Remove` (PumpPendingRemovals line 797), `Records.Add` (PumpPendingApplies line 1143, PrimeArea line 1445). Exposed via `GetRecordsRevision()`.
* `bScheduleDirty` (starts true):
  * `ScheduleJobs()` early-outs when `!bScheduleDirty` (before touching `UExoWorldSettings` / any array). It is cleared once the function passes the `Jobs.Num() >= MaxJobs` early-out and begins scanning, so a full job queue re-checks (cheap) on the next tick and actually schedules as soon as a slot frees.
  * Set true in: `PollJobs` (after `Jobs.RemoveAtSwap`, covers finished + failed jobs), `ReleasePendingJobKey`, `PumpPendingRemovals` (record removed), `ApplyJobResult` (record LOD / collision / serial changed), `RefreshDesiredChunks` (desired set rebuilt), `ShutdownWorld`, `InitializeWorld`, and `SetStreamFocus` when the focus chunk or the predictive lead chunk (`StreamFocusCm + LeadOffsetCm`) changes.
  * `SetStreamFocus` compares the lead chunk against `LastScheduleLeadChunk` / focus chunk against `LastScheduleFocusChunk`, so the per-frame smoothing of the lead offset only re-arms scheduling when the lead chunk actually changes (collision-wanted is per-chunk).
* Semantics preserved: blast digging still calls `RebuildChunkNow()` synchronously (→ `ApplyJobResult` → dirty); invalidated in-flight remeshes still release their job key via `ReleasePendingJobKey` (→ dirty); focus-crossing / teleport sets desired dirty → `RefreshDesiredChunks` → dirty.

### 2.2 Far terrain (`ExoFarTerrainSubsystem.cpp`)

* `PollLoadedChunks()`: first line is now `GetRecordsRevision()`; if it equals `LastCoverageRevision` (and not forced) return false without touching `CollectLoadedChunks`. Forced re-poll happens on world reset (`ResetWorldState`, also resets `LastCoverageRevision = 0`) and `ExoFarRebuild` (`bForceCoveragePoll`). Correctness: the footprint is derived solely from the set of chunk `Records` (Coord + `ChunkExtentCm`), and the record set only changes through the four add/remove/reset sites that bump the revision. `bReady`, collision, triangles etc. are not used by the coverage. **Same-tick guarantee is kept**: the tick a chunk record is created/destroyed, the revision differs and the ring is rebuilt.
* Wanted settle fast path: `bWantedSettled` is cleared in `ResetWorldState`, `RebuildWantedList` and `ExoFarRebuild`. While set, the 425-tile scan is skipped and `PendingCount` (0) is reused. It is only set when a full scan ends with `Pending == 0 && InFlight.Num() == 0`. (LRU `LastUsedSerial` is therefore not bumped while settled — irrelevant, nothing is added to the cache until a new wanted list / bake starts, which clears settled first.)
* MID scalar writes: `Haze`, `HazeStart`, `HazeEnd` are compared against `AppliedHaze/Start/End` and only sent on change.

### 2.3 Water renderer (`ExoWaterRenderer.h/.cpp`)

* `Exo.Water.UpdateHz` (float, default −1): −1 = AUTO resolved from `UExoWorldSettings::Quality` via `ExoVegPerf::ResolveAuto` with table `{1.6, 2.8, 4.0, 6.5}` Hz (≈ the legacy 0.60 / 0.35 / 0.25 / 0.15 s intervals, rounded down slightly at Low/Medium); 0 = legacy hard-coded intervals exactly; >0 = explicit Hz (clamped 0.25–60). Effective min interval = `1 / Hz` in `UpdateFromWater`, clamped update budget logic unchanged (max 2 chunks/tick, 4.5 ms stop, Low budget 1).
* Input hash skip in `RebuildChunk()` (after the cell collection / `Cols` fill, before step 2):
  * `InputHash` = FNV offset × `SectionMask` mixed with an order-independent sum of per-cell mixed hashes over every cell in the 40×40 window with `Fill > 0.02` and finite surface. Per cell: grid X/Y, `round(SurfaceZ * 2)` (0.5 cm), `round(DepthCm)` (1 cm), `round(Velocity * 0.5)` (2 cm/s), `BodyType`, `bWaterfall`. Count is mixed in.
  * If `Render.bHasInputHash && Render.InputHash == InputHash` → `LastRebuildSeconds = StartSeconds`, `Stats.Rebuilds++`, `Stats.RebuildSkips++`, return. No smoothing / sampling / SDF / triangulation / hash of geometry. (The check is unconditional — an identical input set always produces bit-identical geometry, including on forced updates after a radius / section-mask change, since the mask is part of the hash.)
  * Why safe: the rest of `RebuildChunk` only reads `Cols` (derived from those cells), the section mask, and compile-time constants — no other `Water.*` calls exist in the function (verified: only `CollectCellsInBox` at line 820). The hash includes the section mask, so toggling `Exo.Water.Sections` still rebuilds. Quality / debug cvars only change MID scalars, never geometry (so skipping after `MarkAllDirty()` from `SetQuality` is correct).
  * Quantization means sub-0.5 cm surface / sub-cm depth / sub-2 cm/s flow jitter does not trigger a rebuild; the existing `GeometryHash` upload skip still catches any rebuild that ends up bit-identical.

## 3. Expected savings (estimates; runtime not re-measured — game was running)

| Item | Old | New (expected) | Basis |
|---|---|---|---|
| Far terrain steady tick | 0.653 ms avg (per frame), max 12.45 ms on rebuild ticks | ~0.01–0.03 ms avg (only cvars + view query + a few integer compares); rebuild max unchanged | Removed per-frame O(records) `CollectLoadedChunks` + 425-tile scan + 3 MID writes. |
| Chunk subsystem idle tick | `ScheduleJobs` O(records + desired) every frame (~0.05–0.3 ms with hundreds of records/desired chunks, plus per-frame candidate array reserve) | 0 when settled (one bool test) | Dirty-flag gating; work only on actual state change. |
| Water flowing-chunk rebuilds | Full mesh generation every 0.15–0.6 s per dirty chunk (even if unchanged) | Generation only when quantized inputs change; otherwise O(cells) hash (~40×40 cells max) | Input hash skip; also `Exo.Water.UpdateHz` knob for QA / Low-end. |
| Far terrain GPU | 42 924 tris / 28 365 verts, 1 PMC section, 1 draw call, unlit-cheap Default Lit vertex colour material, no shadows / DF / RT / decals / occlusion | unchanged (already minimal; far LOD distances untouched, 2.8 km look kept) | Audited. |

## 4. Unverified runtime items / limitations

* No windowed `-game` run was possible (the user was playing `ExoWorld.exe`); numbers in §3 are estimates from code inspection, not measured. Build + headless self-tests only.
* Far terrain `max 12.45 ms` tick: the rebuild itself (`RebuildRingMesh` + `CreateMeshSection`) was not changed; it is throttled to 0.15 s and only fires on tile arrival / ring recentre / chunk footprint change. If profiling still shows >10 ms rebuild spikes, options: (a) `Exo.FarTerrain.BuildInterval 0.3`, (b) split the merged mesh upload (adds draw calls), (c) reuse `UpdateMeshSection` when counts match. Not done here to keep the 1-draw-call design and avoid visual regressions.
* Startup 1240 ms spike: not attributed here; `UExoChunkSubsystem::PrimeArea` builds a 3×3 column × Z window synchronously by design (spawn gate needs chunks ready before the pawn is released) and was left unchanged. Chunk streaming tick budgets were already in place (2 applies/frame, 2.5–6 ms slice, async collision cook).
* `Exo.Water.UpdateHz` AUTO values at Low (1.6 Hz vs old 1.67 Hz) and Medium (2.8 Hz vs old 2.86 Hz) are marginally slower than legacy — invisible for the material-driven flow (UV flow / normals animate in the shader); set `Exo.Water.UpdateHz 0` for bit-exact legacy cadence.
* Water input-hash skip uses quantization (0.5 cm / 1 cm / 2 cm/s): tiny ripples below that resolution no longer regenerate geometry, but still animate through shader normals/UVs. To A/B it, temporarily disable the fast path (no bypass cvar was added to keep the cvar surface small).
* `ExoChunkSubsystem` dirty-flag: any future code that mutates `Records`, `DesiredChunks`, `ActiveJobKeys` or collision-wanted conditions must set `bScheduleDirty = true`; all current mutation sites do (grepped `Records.Add/Remove/Reset`, `ActiveJobKeys.Remove`, `bDesiredDirty`, `ApplyJobResult`).

## 5. Cvars

| Cvar | Default | Meaning |
|---|---|---|
| `Exo.Water.UpdateHz` | `-1` (AUTO → Low 1.6, Medium 2.8, High 4.0, Ultra 6.5 Hz; 0 = legacy 0.60/0.35/0.25/0.15 s; >0 explicit Hz) | Max rebuild frequency of one water chunk column while its simulation data changes. |

No new cvars were added for far terrain or chunks: the fixes are change-detection (steady-state cost → ~0) and do not alter output. `Exo.FarTerrain.RebuildCm`, `Exo.FarTerrain.BuildInterval`, `Exo.FarTerrain.Distance` remain the existing tunables.

## 6. A/B list for QA (in-game console, takes effect live)

1. Far terrain steady CPU: `stat unit` / `stat game` at spawn, compare with `Exo.FarTerrain 0` (far layer off) — far-terrain tick contribution should now be below noise (`ExoFarInfo` `tickMs avg` should read ≪0.1 ms in steady state, was 0.65).
2. Chunk idle: stand still in a fully loaded area, `stat game`; verify no regression in chunk arrival / gate readiness when walking fast across chunk borders (verify `Exo.Stream.Log 1` shows no new "Generating world" freezes; `gateFlickers` stays 0).
3. Water: `Exo.Water.UpdateHz 0` (legacy) vs default (AUTO) vs `Exo.Water.UpdateHz 1` (very slow) on a river — visuals should be identical at AUTO; `Exo.WaterRenderStats` should show `skips` rising while `uploads` stay low.
4. Far terrain visual: `ExoFarInfo` — `tiles=425/425 visible=425` expected around spawn as before; holes around streamed chunks unchanged (covered by `ExoFar::SelfTests`).

## 7. Verification

* Editor build (`ExoWorldEditor Win64 Development`): **Succeeded** (no warnings in the files touched here; a transient failure at 23:07 was one missing `bForce` reference in `ExoWaterRenderer.cpp`, fixed; the other errors seen in that pass were other agents' mid-edit files in `ExoSelfTestCommandlet.cpp` / `ExoUISubsystem.cpp`, which compiled cleanly on retry).
* Headless `ExoSelfTest` (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout`): **626 checks, 0 failures** (baseline was 621; the new checks come from OPT-CONFIG / integration and include the `ExoFar::SelfTests` far-terrain coverage suite and the Stage 5.7 preset-table guard). One earlier run showed 1 failure (`r.Shadow.Virtual.ResolutionLodBiasDirectional` mismatch in the Stage 5.7 preset-table guard) while OPT-CONFIG was still editing; it passed on the re-run with no changes from this agent.
