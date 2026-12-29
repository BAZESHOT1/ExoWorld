# Stage 5.6 — Far-terrain phantom brown sheets fix (Agent FARTERRAIN follow-up)

User report (RU): *«В мире есть какие-то фантомные коричневые текстуры без коллизии — найди их причину и убери»*
(phantom brown textures without collision in the world). The Stage 5.5 far-terrain screenshots
(`Docs/Screenshots/stage55_far_terrain_high_vantage.png`, `stage55_far_terrain_after_sprint.png`,
`stage55_far_hill_000.png`) show exactly that artefact: flat, smooth, soil-brown low-poly sheets ("aprons")
lying **over the real voxel terrain / right next to the player**, with no collision. They are geometry of the
Stage 5.5 far-terrain ring (`World/ExoFarTerrainSubsystem.*`, `AExoFarTerrainActor`, `/Game/Far/M_FarTerrain`),
which by design has no collision and uses smooth generator column heights.

No windowed QA / `-ExoFarQA` / `-game` run was started for this follow-up (the user was playing the packaged
game); verification = Editor build + headless `ExoSelfTest` + the pure coverage self-tests below.

---

## 1. Root cause (read from `Source/ExoWorld/World/ExoFarTerrainSubsystem.cpp` before the fix)

The far ring was assembled in `FExoFarTerrainImpl::RebuildRingMesh` with these rules:

1. **Straddling quads were kept.** `PollReadyChunks` built a set of ready chunk columns and a terrain quad was
   skipped only when **all four corners** were inside ready chunks. Every quad straddling the boundary of the
   streamed footprint (up to a full quad: 16 m at LOD0, 32 m at LOD1, 64 m at LOD2) was therefore emitted.
   Far terrain is the generator's *smooth column height* (`FExoWorldGenerator::SampleSurface`) minus
   `Exo.FarTerrain.ZBias` = **45 cm**, while the real voxel surface differs from that column height by ±0.2–2 m
   on rough rock / strata / slopes (3D rock perturbation, carved banks, 1 m voxels). Wherever the real surface
   dips below `column − 45 cm`, the far quad **pokes through / hovers over the loaded voxel terrain** as a flat
   brown sheet floating just above the ground — with no collision because the far actor has none. This is
   exactly what the Stage 5.5 screenshots show at the loaded-chunk boundary (the "smooth aprons between loaded
   rock ledges" noted in `STAGE_5_5_FARTERRAIN.md` §5.4) and what a player sees while walking: the boundary
   ring of the streamed world travels with the player.
2. **The hole lagged the stream.** The footprint was polled at most every 0.2 s, and only chunks with
   `bReady == true` counted. `UExoChunkSubsystem::CollectLoadedChunks()` returns every `Records` entry (each
   has a spawned `AExoChunkActor` with the render mesh — `bReady` is `false` only on a freshly created record
   just before `ApplyJobResult` sets it, i.e. effectively all records are visible) while **in-flight** chunks
   (job not yet applied) have no record at all. With the 0.2 s throttle plus the 16 m ring-recentre hysteresis a
   far quad could stay over a newly appeared chunk for up to ~0.2 s, and quads of the *previously* loaded
   footprint stayed until the next poll. While sprinting / on teleport the leading edge of the streamed world
   is in flight for several frames; there the far mesh (smooth brown, no collision) is right at the player's
   feet until the chunk pops in.
3. **Skirts inside the footprint.** All four border skirts of every wanted tile were emitted unconditionally
   (`GetSkirtIndices`), including tiles completely covered by the streamed world: 8–19 m tall brown walls along
   the 256 m tile borders hanging down from `column − 45 cm` inside loaded chunks.
4. **Water quads** used the same all-four-corners rule, and **the fully covered tiles were still appended**
   (vertices + skirts) even when every quad was skipped.

Coordinate spaces were checked and are consistent: `Info.Coord.X/Y` are chunk coordinates in units of
`ChunkExtentCm = cells × voxel = 32 × 100 = 3200 cm` (the same `ChunkExtentCm` the far subsystem reads from
`GetGenerator()`), and tile origin `TX × 25600 cm` is an exact multiple of 3200 cm (8 chunk columns per tile).

## 2. Fix (all in `World/ExoFarTerrainSubsystem.cpp` + header/stats; no other runtime file changed)

Invariant now enforced: **no far-terrain triangle (terrain quad, water quad or skirt segment) shares positive XY
area with any loaded chunk column that has a visible chunk actor.** Because far tiles are 256 m and chunk columns
32 m aligned to the same grid and LOD spacings are 16/32/64 m, every far quad lies on the chunk lattice, so the
rule is exact and needs no partial-quad clamping:

* **`FFarChunkCoverage` (new, pure):** hash set of loaded chunk columns `(CX, CY)` + `ExtentCm`.
  * `OverlapsRect(X0,Y0,X1,Y1)` — true iff the rectangle shares **positive area** with any loaded column cell
    (1–4 hash lookups on the aligned grid; touching along an edge/vertex is not an overlap).
  * `CoversRect(...)` — true iff every cell the rectangle touches is loaded.
  * `IsSkirtSegmentAllowed(Side, K, N, TileX0, TileY0, Spacing)` — a border skirt segment is emitted only when
    the chunk columns on **both** sides of that tile-border segment are unloaded (no skirt inside the
    footprint, none hanging into it at the hole boundary).
  * `AddPoint`/`IsPointLoaded`, `FloorCell` — floor-division identical to `UExoChunkSubsystem::FloorDivChunk`.
* **`PollLoadedChunks` (replaces `PollReadyChunks`):**
  * includes **every** record returned by `CollectLoadedChunks` (not only `bReady`);
  * polled **every tick** (no 0.2 s throttle), with a reused `PollScratch` array (no per-tick allocation);
    a cheap hash of the record keys short-circuits unchanged footprints;
  * when the visible footprint changes, the ring is rebuilt **in the same tick** (`bRingDirty = true`).
  * In-flight chunks have no actor yet, so they are not in the footprint: the far layer keeps filling those
    columns (no void flicker) and the very same tick the chunk is applied the footprint grows and the ring is
    rebuilt without any quad over that column.
* **`RebuildRingMesh`:**
  * a tile with `Coverage.CoversRect(tile)` is skipped as a whole → `CoveredTiles++`, **no vertices, no skirts,
    no water** (new `Stats.CoveredTiles`; `tiles=visible+covered/wanted` in logs, steady-state condition and
    `IsSteady()` updated accordingly — the ring no longer counts covered tiles as "visible");
  * only tiles overlapping the footprint run the per-quad tests (`bOverlapsLoaded`);
  * terrain quads: skipped when `Coverage.OverlapsRect(quad)` (any loaded cell in the quad, not "all four
    corners"); water quads likewise on their XY rectangle;
  * skirts: emitted per segment via the new `FarEmitSkirtSegment(...)` only when
    `Coverage.IsSkirtSegmentAllowed(...)` (the old unconditional `GetSkirtIndices` list is gone; the winding
    helper is shared);
  * `ZBias` default stays −45 cm: since no quad overlaps a loaded column any more, it is no longer asked to hide
    poke-through; the far terrain simply starts at the loaded boundary. (Tunable `Exo.FarTerrain.ZBias`.)
  * rim lift and the rest of the horizon logic are unchanged — outside the streamed footprint the ring still
    covers everything to 1.7–3.6 km.
* Stats/log: `ExoFarTerrain: tiles=%d/%d visible=%d covered=%d …` (`tiles` now = visible + covered).

### Why no hole appears at the boundary

The loaded region is a union of 32 m column cells. Quads whose cells are loaded are removed; quads in unloaded
cells remain. Along the boundary the far mesh therefore ends exactly on the outer faces of the boundary chunk
columns → it starts flush at the loaded world's edge, with zero overlap and zero gap.

### What a player should see now

* Far terrain only **beyond** the streamed chunks: no brown sheets over / at the player's feet inside the loaded
  world, no tile-border skirt walls inside loaded columns.
* At the loaded boundary the voxel terrain ends and the far terrain continues from the same edge (a step of up
  to the rock-perturbation difference ± ~1–2 m instead of the old overlapping aprons).
* While a chunk is still in flight at the streaming frontier, the far layer still fills that column (as in
  Stage 5.5, so the void never shows); it is removed on the exact tick the chunk actor appears.

## 3. Self-tests (pure; `namespace ExoFar`)

Declared in `World/ExoFarTerrainSubsystem.h`:

```cpp
#include "World/ExoFarTerrainSubsystem.h"
namespace ExoFar { EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail); }
```

Implemented at the end of `World/ExoFarTerrainSubsystem.cpp` (no world/asset access; safe in the commandlet).
**Integrator wiring (optional, `Tests/ExoSelfTestCommandlet.cpp` is yours):** add
`ExoFar::SelfTests(P55, F55);` next to `ExoAudio::SelfTests(P55, F55);` / `ExoMovement::SelfTests(P55, F55);`
in the Stage 5.5 block (the Stage 5.6 vehicle line is right below it). Not wired by this agent, so the
`ExoSelfTest` check count is unchanged until you add that line.

Checks (21 total):

| # | Check |
|---|---|
| 1 | LOD0 16 m quad fully inside one loaded column → skipped (`OverlapsRect` true) |
| 2 | LOD1 32 m quad covering one loaded column → skipped |
| 3 | Quad touching a loaded column only along an edge → kept |
| 4 | Quad in an unloaded column → kept (void outside the stream stays filled) |
| 5 | Unaligned quad straddling a loaded chunk boundary → skipped |
| 6 | LOD2 64 m quad (2×2 cells) with only one loaded cell → skipped (old all-corners rule kept it) |
| 7 | LOD2 64 m quad over 2×2 unloaded cells → kept |
| 8 | In-flight column: quad kept before the column exists, skipped once the chunk column is added |
| 9–11 | Tile rule: 8×8-column tile fully inside footprint → `CoversRect` true (skipped incl. skirts/water); outside → false; one cell removed → false |
| 12–17 | Skirt segments: covered tile border → not emitted; hole boundary (one side loaded) → not emitted; east border next to loaded column → not emitted; outside footprint → emitted; partially covered tile: hole-side skirt suppressed, outer skirt emitted |
| 18 | Border coordinates assign to the `+` side column (consistent floor division) |
| 19 | Simulated LOD1 tile with one loaded column: 63 of 64 quads emitted, none overlaps a loaded column |
| 20–21 | LOD0 invariant on a partially covered tile: 240 of 256 emitted quads, zero overlapping loaded cells, zero unloaded cells left empty (no gap, no overlap) |

## 4. Verification

* **Editor build** (`Build.bat ExoWorldEditor Win64 Development … -WaitMutex -FromMsBuild -NoHotReload
  -NoHotReloadFromIDE`, `UE_SDKS_ROOT=D:\BuildTools`): **Succeeded** (`Saved/Logs/far_phantom_build.log`,
  `Binaries/Win64/UnrealEditor-ExoWorld.dll` relinked 21:59). A first link attempt failed only on another
  agent's in-flight `ISocketSubsystem::Get` reference from `UExoUISubsystem` (`Sockets` module missing in
  `ExoWorld.Build.cs` at that moment); the owner added `"Sockets"` to `Build.cs` at 21:57:59 and the link
  succeeded — no change to `Build.cs` or `ExoUISubsystem.*` was made by this agent.
* **Headless `ExoSelfTest`** (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4
  -nosplash -stdout -FullStdOutLogOutput` → `Saved/Logs/selftest_stage6_far.log`): **exit 0, `=== Self-test
  finished: 566 checks, 0 failures ===`** (603 `[PASS]` log lines including per-suite summaries, 0 `[FAIL]`). The new
  `ExoFar::SelfTests` are not wired into the commandlet yet, so the 566-check count is unchanged, see §3.
* **Not verified visually:** no windowed game / `ExoFarQA` run was performed (instructed not to: user in game).
  The absence of far triangles over loaded columns follows from the coverage rule and the self-tests; the
  in-game look at the loaded boundary (small step where the voxel terrain ends) and the streaming-frontier
  behaviour (far filler removed the tick a chunk appears) still need a normal play check / next QA window.

## 5. Other brown, no-collision visuals checked (not modified)

* `Trees/ExoAlderActor.*`: `TreeMesh` and `NotchMesh` procedural components are `NoCollision` by design (player
  collision is the separate `LogCollision` capsule; notch wedges are the chopped-out timber faces attached to the
  felled tree actor). No stray free-floating sheet logic found; they are spawned/removed with the tree.
* `Trees/ExoTreeWorldActor.*` / `Vegetation/*`: visual HISM/ISM instances on the chunk-derived vegetation data
  (no collision by design; removed on chunk unload / tree events). No concrete bug spotted in a quick scan.
* The reported artefact (flat soil-brown low-poly sheets, no collision, right over the real terrain / at the
  player's feet) matches the Stage 5.5 far-terrain boundary geometry shown in the QA screenshots; that is what
  this fix removes. If any brown no-collision plane is still seen after this build, it would have to come from
  a tree/vegetation visual rather than the far ring (the far ring can no longer produce geometry over a loaded
  chunk column).

## 6. Constants / knobs (unchanged unless noted)

| Item | Value |
|---|---|
| `Exo.FarTerrain.ZBias` | −45 cm (default, unchanged) |
| Chunk column extent used by coverage | `ChunkExtentCm = 32 × 100 = 3200 cm` (from the generator) |
| Footprint poll | every tick, reused `PollScratch`, same-tick rebuild on change |
| Tile size / LODs / radii / rim / haze | unchanged from Stage 5.5 (`STAGE_5_5_FARTERRAIN.md`) |
| New stats fields | `FExoFarTerrainStats::CoveredTiles` (tiles skipped as fully covered); `Stats.ReadyChunks` now = loaded chunk columns in the footprint |
