# Stage 5.5 — PICKUPS (Agent PICKUPS)

Realistic rock-chunk drops for mining, one-press "take all" for felled trees / stick piles, a 1 second arming
delay for walk-over auto-pickup and a permanent top-of-screen "picked up" feed for every pickup path.

## 1. Assets — `/Game/Pickups`

Pipeline (new, reuses the proven loose-rock pipeline):

| Step | Command | Output |
|---|---|---|
| Generate glTF (pure Python + numpy) | `python Scripts/pickups/gen_chunks.py` | `SourceArt/Pickups/Generated/SM_Chunk_<id>.gltf` + `manifest_chunks.json` |
| Offline contact-sheet preview | `python Scripts/pickups/render_preview.py` | `SourceArt/Pickups/preview_chunks.png` |
| Import into UE (headless, retries on project lock) | `powershell -File Scripts/pickups/run_import.ps1` | `/Game/Pickups/Meshes/*`, `/Game/Pickups/Materials/*`, `Scripts/pickups/import_report.json`, `Scripts/pickups/verify_report.json` |
| Build retry while other editors hold Live Coding | `powershell -File Scripts/pickups/build_retry.ps1` | Editor build |

### 1.1 Chunk meshes — `/Game/Pickups/Meshes/SM_Chunk_<id>` (10)

Each chunk is a twice-subdivided icosahedron (320 base tris) displaced by 3 octaves of 3D value noise, flattened
onto a flat base, with extra geometry for the mineral content. Pivot = bottom centre (min Z = 0, XY centred), real
size 15–22 cm, 308–414 engine tris (330–428 source), 2–3 material slots.

| Mesh | Item id | Engine tris / source | Size cm (X × Y × Z) | Slots → materials |
|---|---|---|---|---|
| `SM_Chunk_soil` | `soil` | 330 / 332 | 15.5 × 17.5 × 14.4 | Soil → `MI_Rock_Soil`, Moss → `MI_Rock_Moss` (grass tufts + moss cap) |
| `SM_Chunk_sand` | `sand` | 348 / 380 | 19.4 × 20.0 × 9.6 | Sand → `MI_Pickups_Sand`, StoneB → `MI_Rock_StoneB` (3 embedded pebbles) |
| `SM_Chunk_stone` | `stone` | 308 / 320 | 18.5 × 16.4 × 13.0 | StoneA → `MI_Rock_StoneA`, StoneC → `MI_Rock_StoneC` |
| `SM_Chunk_iron_ore` | `iron_ore` | 342 / 344 | 19.5 × 15.8 × 13.7 | StoneC, Ore_Iron → `MI_Ore_Iron` (rusty vein patches + 3 nuggets) |
| `SM_Chunk_copper_ore` | `copper_ore` | 350 / 352 | 15.0 × 18.5 × 14.0 | StoneB, Ore_CopperGreen → `MI_Ore_CopperGreen`, Ore_CopperOrange → `MI_Ore_CopperOrange` (green + orange veins, 4 nuggets) |
| `SM_Chunk_gold_ore` | `gold_ore` | 350 / 352 | 17.0 × 14.6 × 12.5 | StoneA, Ore_Gold → `MI_Ore_Gold` (veins + 4 gold nuggets) |
| `SM_Chunk_silver_ore` | `silver_ore` | 334 / 336 | 14.6 × 18.0 × 13.0 | StoneC, Ore_Silver → `MI_Ore_Silver` (silvery veins + 2 nuggets) |
| `SM_Chunk_uranium_ore` | `uranium_ore` | 404 / 410 | 19.0 × 22.4 × 15.6 | StoneC, Ore_Uranium → `MI_Ore_Uranium` (5 glowing green hexagonal crystals) |
| `SM_Chunk_cobalt_ore` | `cobalt_ore` | 414 / 428 | 20.5 × 20.0 × 16.0 | StoneC, Ore_Cobalt → `MI_Ore_Cobalt` (6 blue crystals) |
| `SM_Chunk_philonite_ore` | `philonite_ore` | 406 / 410 | 20.5 × 20.6 × 16.2 | StoneC, Ore_Philonite → `MI_Ore_Philonite` (5 large violet crystals) |

(UE trims a few degenerate / duplicate triangles at build time — same as the existing `SM_LooseRock_1` 312/320.)

### 1.2 New material instances — `/Game/Pickups/Materials` (9)

Parent = existing `/Game/Rocks/Materials/M_Rock_PBR` (BaseColorTex / NormalTex / ORMTex = `T_RockStone_{D,N,ORM}`),
so the chunks share the rock PBR shading; only Tint / RoughnessScale / EmissiveColor differ:

| MI | Tint | Roughness | Emissive |
|---|---|---|---|
| `MI_Pickups_Sand` | 1.30, 1.10, 0.72 | 1.04 | – |
| `MI_Ore_Iron` | 1.20, 0.60, 0.36 | 0.80 | 0.03, 0.01, 0 |
| `MI_Ore_CopperGreen` | 0.30, 1.10, 0.80 | 0.72 | 0, 0.025, 0.018 |
| `MI_Ore_CopperOrange` | 1.35, 0.66, 0.24 | 0.68 | 0.035, 0.014, 0 |
| `MI_Ore_Gold` | 1.55, 1.18, 0.28 | 0.46 | 0.07, 0.045, 0 |
| `MI_Ore_Silver` | 0.90, 0.95, 1.06 | 0.46 | 0.025, 0.027, 0.035 |
| `MI_Ore_Uranium` | 0.40, 1.10, 0.28 | 0.62 | 0.10, 0.95, 0.18 (green glow) |
| `MI_Ore_Cobalt` | 0.18, 0.42, 1.00 | 0.56 | 0.02, 0.06, 0.24 |
| `MI_Ore_Philonite` | 0.80, 0.30, 1.00 | 0.50 | 0.55, 0.14, 1.05 (violet glow) |

`Config/DefaultGame.ini`: `+DirectoriesToAlwaysCook=(Path="/Game/Pickups")` right after `/Game/Components`.

Import evidence: `Scripts/pickups/import_report.json` → `ok=true, instances=9, meshes=10, verify_ok=10, errors=0`;
`Scripts/pickups/verify_report.json` → 10/10 meshes: engine tri count within 85–100 % of source, bounds match the
manifest (size deltas 0.0 cm), `min_z = 0.0`, slot names == glTF material names, every slot mapped to an existing MI
and every MI's parent / BaseColorTex verified.

## 2. Pickup actor — `Stage4/ExoItemPickupActor.*`

* **Visual mapping** (`ResolveVisualSpec`, cached per call; cube only as the last resort):
  1. 10 mining materials → `/Game/Pickups/Meshes/SM_Chunk_<id>` at native authored size (15–22 cm).
  2. `/Game/Characters/Items/SM_Item_*` incl. tools (mirrors `ExoCharacterVisuals.cpp` `GItemRows` / `GToolRows`:
     berries, mushroom, wood_log, plank, stick, frame, plant fiber, nail, wire, circuit, motor, gear, steel_plate,
     waterskin, all `*_ingot`, `tool_axe/mallet/pickaxe/borer/widebore/tunnel/directional`) — normalised to the
     held-item size (9–19 cm, tools 26 cm).
  3. `wood_block_item` / `stone_block_item` → `SM_Con_wood_block` / `SM_Con_stone_block` (26 cm).
  4. Everything else → `Def->WorldMeshPath` (`/Game/Components/Meshes/SM_Comp_<id>` for the craftable components),
     normalised to 14 cm.
  5. Unknown id / missing asset → the previous tinted cube (`BasicShapeMaterial` MID, 17–22 cm).
* **Rest height**: `GroundOffsetCm = max(0, (BoxExtent.Z − Origin.Z) · scale)` — chunks (bottom pivot) rest at terrain
  height exactly, centre-pivot items rest on their half height, no more fixed 9 cm cube offset.
* **Orientation**: server sets a random pose at spawn (`FRandomStream` from item id + actor unique id): yaw 0–360°,
  pitch ±8°, roll ±9°; replicated through the root component. Stack size slightly scales the visual (1.0 → 1.19×).
* **Physics**: unchanged gravity 980 cm/s², air drag 1.1, restitution 0.28, bounce stop 70 cm/s, terrain height
  from `UExoChunkSubsystem::GetTerrainHeightCm`.
* **Auto-pickup**: arming delay **1.0 s** (was 0.30 s), radius **160 cm**, and only when a player with an inventory
  is within the radius; a 0.20 s smooth magnetic fly-to-player (ease + small arc) precedes the claim, so the
  server-side `Pickup_Server` runs at ≥ 1.2 s after spawn. If the inventory is full the chunk settles back on the
  ground and retries 0.8 s later. Manual `[F]` pickup ignores the delay (still 320 cm + 8° cone).
* Log: `Pickup spawned: id=%s count=%d loc=(…) vel=(…) mesh=<path|CubeFallback> groundOffset=…`.

## 3. Mining drops → real chunk pickups (`World/ExoWorldManager.cpp`)

`GrantDigResources(Manager, Requester, RemovedByMaterial[16], DigCenterCm)` (only this function + its single call
site `GrantDigResources(this, Requester, RemovedByMaterial, Op.Center)` were touched):

* Same yield formula (`Removed / 7`, clamp 1..40 per op, shared budget across materials), still **one pickup actor per
  material** (the per-material amounts are merged into one stack; typically 1–3 actors per dig).
* Each pickup is spawned 24–70 cm (+12 cm per extra material) around the dig centre at an evenly distributed angle
  with jitter, on the post-dig terrain surface (`GetTerrainHeightCm` + 6 cm, clamped near the op centre Z), with an
  outward 40–90 cm/s + upward 70–140 cm/s toss; the actor then falls, bounces and rests on the ground.
* Yields are **no longer granted straight to the inventory** — they must be picked up with `[F]` or by the 1 s
  walk-over auto-pickup. With no world (headless tests) the function simply does nothing.
* Logs: `Dig drop: <id> x<n> spawned at (…) around dig centre (…)` followed by the actor's `Pickup spawned: …`.

## 4. Take ALL from felled trees / stick piles

* `bool UExoTreeSubsystem::ServerHarvestLogsAll(AExoPlayerController* PC, uint64 TreeId)` (new, declared next to
  `ServerHarvestLog`): identical validation (authority, loaded/initialised, `Felled`, `LogsRemaining > 0`,
  `IsFelledNow`, pawn, `ComputeTrunkNearPoint` reach ≤ 360 cm, 0.25 s rate limit, inventory) then loops over
  **all** remaining logs in one press: per log `wood_log +1` and the same deterministic `1..2` sticks
  (`Mix64(TreeId ^ LogsRemaining·φ)`), updating `LogsHarvestedTotal` / `Mod->LogsRemaining`. Stops at the first log
  that no longer fits (partial take; remaining logs stay on the trunk). Emits the same `Harvest` /
  `Harvested` net event + FX (`PlayHarvestFx`, `RemoveActorForTree`, `SpawnStickPileIfNeeded`), `MarkDirty()`, and
  logs `Black Alder #… take-all by <player>: wood_log +N, stick +M …`. Returns true when at least one log was taken.
* `Server_RequestTreeHarvest` RPC handler → `ServerHarvestLogsAll`; host `ExoInteraction::Execute` calls it directly
  (`RequestHarvestLog` / `ServerHarvestLog` stay for compatibility and now also push the feed).
* Prompt (`ExoInteraction`): felled trunk `[F] Забрать всё` / `Take all` — «Ольха чёрная · брёвна N/M»; stick pile
  `[F] Забрать все` / `Take all` — «Палка ×N» (the pile pickup already grants all sticks in one press).
* `ServerPickupStickPile` now also pushes the feed line (`stick +N`).

## 5. Top-of-screen pickup feed

* `UExoUISubsystem` (UI/ExoUISubsystem.h/.cpp): `FExoPickupFeedEntry { ItemId, Count, FirstAddedTime, LastAddedTime }`,
  `PushPickupFeed(ItemId, Count)`, `PushPickupFeedBatch(Items)`, `PrunePickupFeed()`, `HasActivePickupFeed()`,
  `GetPickupFeed()`. Duplicates of the same item added within **1.2 s** accumulate into the same line (count sums,
  display timer refreshes); max **4** lines (oldest dropped); a line holds 2.6 s then fades out over 0.35 s.
  Logs `Pickup feed: +N <id> (…)`.
* `SExoHud::PaintPickupFeed` (called from `OnPaint` right after the network pill): top-centre stack (y = 24·S below
  the top edge, clear of the compass at top-left), 36·S tall dark-glass pills with a thin orange border + left
  accent bar, `ExoUI::DrawItemIcon` item icon (same icon id/tint as the hotbar), orange bold `+N`, white
  `ExoItems::DisplayName(id)` (RU/EN). Appears with a 0.15 s fade + 10 px slide-in, holds 2.6 s, fades 0.35 s; the HUD
  already repaints every frame while visible.
* Notifications (`UExoInventoryComponent::NotifyOwnerPickup / NotifyOwnerPickupBatch`): host/standalone pushes
  directly; remote clients receive the new reliable `AExoPlayerController::Client_ReceivePickupFeed(TArray<FExoItemStack>)`
  → `PushPickupFeedBatch`. Wired into: `Pickup_Server` (actual granted amount incl. partial grants),
  `ServerHarvestLogsAll`, `ServerHarvestLog`, `ServerPickupStickPile`, `UExoLooseRockSubsystem::ServerPickRock`
  (stone actually granted), `ExoBase::GrantRemoveRefund` (dismantle refund, granted amounts only). Crafting / starting
  kit / machine IO do not push the feed.

## 6. QA hooks & commands (`AExoPlayerController`)

| Command | Purpose |
|---|---|
| `ExoPickupSpawn <itemId> [count] [forwardCm] [sideCm]` | host/standalone: spawn a pickup in front of the pawn, tossed up (e.g. `ExoPickupSpawn iron_ore 2 240 -40`) |
| `ExoPickupFeedTest <itemId> [count]` | pushes a feed line for the local player (no inventory change) |
| `ExoLookAt <pitchDeg> [yawOffsetDeg]` | QA camera pitch / yaw offset (pawn yaw follows) |
| `ExoTreeTakeAllTest` | host: teleport to the nearest settled felled trunk with logs → log the prompt → one `ExoInteraction::Execute` (take all) → verify logs = 0 and wood/sticks granted → teleport to the stick pile → prompt + pickup → PASS/FAIL logs |

`Stage4/ExoPickupsSelfTest.h/.cpp` adds `ExoPickups::SelfTests(Pass, Fail)` (chunk mapping, SM_Item/tool mapping,
component `WorldMeshPath`, cube fallback, chunk assets loadable) — optional for the integrator to wire into
`ExoSelfTestCommandlet.cpp`.

## 7. QA

Driver: `Scripts/pickups/qa_pickups.py <dig|chunks|tree>` — launches a windowed 1920×1080 Medium game with
`SkipMenu=1` and a fresh QA save slot, waits for a quiet desktop (other agents' QA windows compete for the
foreground), uses real keyboard/mouse input on the game window (`game_input.py` / `capture_window.py`) and deferred
`Exo.UI.QAScript` `exec` steps for spawning / aiming / the tree test. Screenshots → `Saved/QA/` (key ones copied to
`Docs/Screenshots/stage55_*.png`); full logs → `Saved/Logs/exo55_pickups_{dig,chunks,tree}.log`; combined excerpt →
`Saved/QA/exo55_pickups.log`; per-run summaries → `Saved/QA/stage55_pickups_*_report.txt`.

| Check | Result | Evidence |
|---|---|---|
| Editor build | **Succeeded** (see §8 for the final build status) | `Saved/Logs` UBT output / build_retry log |
| `ExoSelfTest` (headless) | **468 checks, 0 failures**; none of the checks depended on dig yields going straight into the inventory; `ExoPickups::SelfTests` is not wired yet (optional, integrator) | `Saved/QA/exo55_pickups_selftest.log` |
| Real pickaxe mining at spawn (LMB hold, pickaxe in hand, view pitch −32°) | 2 real strikes produced `Dig drop: soil x1 spawned at (…) around dig centre (…)` + `Pickup spawned: id=soil … mesh=/Game/Pickups/Meshes/SM_Chunk_soil.SM_Chunk_soil groundOffset=0.0`; inventory NOT changed at dig time (no direct grant log, no feed) | `Saved/Logs/exo55_pickups_dig.log` 15:20:25.639 / 15:20:25.699 / 15:20:26.771 |
| Dig chunk resting on the ground + `[F] Подобрать — Почва` prompt | soil clod mesh (dark soil + moss/grass cap) visible on the crater rim | `Docs/Screenshots/stage55_pickup_exodig_ground.png` |
| 1 s arming delay + 160 cm radius | 3 chunks landed 170–230 cm from the pawn and stayed on the ground for 4.9–5.1 s until the player stepped forward; an `ExoDig 100` soil chunk spawned 197 cm away and 68 cm outside the radius was auto-picked **1.19 s after spawn** (`Pickup spawned 15:20:35.866` → `Granted pickup 15:20:37.061`, = 1.0 s arming + 0.2 s magnetic fly-in); the stone chunk 256 cm from the dig centre stayed on the ground (not picked) | `Saved/QA/stage55_pickups_dig_report.txt` (`grant_delay_after_spawn_s = [4.93, 5.04, 5.13, 1.19]`, `all_grants_ge_0.9s_after_spawn = True`), `Saved/QA/exo55_pickups.log` |
| Top-of-screen feed after real mining | `Pickup feed: +1 soil (new line, lines=1)` ×3 merged into `+3 Почва` – dark-glass pill at top centre with soil icon, orange `+3`, white «Почва» | `Saved/QA/stage55_pickup_feed_d.png` = `Docs/Screenshots/stage55_pickup_feed_dig.png` |
| All 10 chunk meshes spawned via `ExoPickupSpawn` and visible on the ground | 11 actors: soil ×3, sand ×2, stone ×2, iron_ore ×2, copper_ore, gold_ore, silver_ore, uranium_ore, cobalt_ore, philonite_ore; rendered with the real chunk meshes (soil clods with grass cap, sand mounds, stone, ore veins, blue cobalt and violet philonite crystals clearly visible); `[F] Подобрать — Железная руда ×2` / `Серебряная руда` prompts | `Docs/Screenshots/stage55_pickup_chunks_ground.png`, `Docs/Screenshots/stage55_pickup_ores.png` |
| Walk-over auto-pickup of the spawned arc + multi-line feed | After the player walked forward: 9 of 11 chunks picked automatically (`soil +3`, `sand +2`, `stone +2`, `iron_ore +2`, `copper_ore +1`, `gold_ore +1`, `silver_ore +1`, `uranium_ore +1`, `wood_log +2`), the 2 farthest chunks (cobalt/philonite, > 160 cm) stayed on the ground; feed shows 4 stacked lines: `+3 Почва`, `+1 Золотая руда`, `+1 Серебряная руда`, `+1 Урановая руда` | `Saved/QA/stage55_pickup_feed_auto.png` = `Docs/Screenshots/stage55_pickup_feed.png`; `Saved/Logs/exo55_pickups_chunks.log` (`Granted pickup …` at 15:24:34, 20–23 s after spawn = the moment the player came within 160 cm) |
| Manual `[F]` before 1 s | **NOT confirmed by a manual F log** in the chunks run: the F tap at +0.33 s missed the 8° aim cone (chunk was still in flight above the view ray), so the wood_log chunk was taken by the auto-pickup at 1.18 s. Manual `[F]` uses the unchanged `ExoInteraction::Pickup → Inventory->RequestPickup → Pickup_Server` path (regression-covered by the pre-existing `[F] Подобрать` prompt shot with `Почва` / `Железная руда ×2` / `Серебряная руда`). `qa_pickups.py chunks` was updated afterwards (empty hand + pitch −45° + F at +0.66 s) but not re-run (QA windows stopped by the integrator). | `stage55_pickup_exodig2_ground.png` (pre-fix run), `Scripts/pickups/qa_pickups.py` |
| Felled tree: prompt + ONE press takes ALL logs | `ExoFellNearest` felled a Black Alder (1-log sapling at 6.6 m in this run) → `ExoTreeTakeAllTest`: `prompt valid=1 kind=6 (HarvestLog) key='F' action='Забрать всё' target='Ольха чёрная' sub='брёвна 1/1'` → `PASS take-all one press: logs 1 -> 0, wood_log +1, stick +1, execute=1 (promptOk=1)`; tree turns Harvested, trunk removed, stick pile spawned (3 sticks); feed `+1 wood_log`, `+1 stick`; net event `Harvested` broadcast as in the per-log path | `Saved/QA/stage55_pickups_tree.log` 15:29:46, `Docs/Screenshots/stage55_takeall_tree.png`, `Docs/Screenshots/stage55_takeall_feed.png` |
| Stick pile: all sticks in one press | `stick pile PASS prompt action='Забрать все' target='Палка' sub='×3' execute=1 stick +3` → pile looted/destroyed; feed `+3 stick (line total 4, lines=2)` merged into the existing stick line | `Saved/Logs/exo55_pickups_tree.log` 15:29:47; `stage55_takeall_feed.png` shows the stick pile + `[F] … Палка ×3` prompt + `+1 Бревно` / `+1 Палка` pills |
| Multi-log take-all (3–4 logs) | The QA run above hit a 1-log sapling. `ExoTreeTakeAllTest(MinLogs)` and `qa_pickups.py tree` (4 × `ExoFellNearest` + `ExoTreeTakeAllTest 3`) were extended afterwards for a 3–4-log trunk but **not re-run** (QA windows stopped). The loop logic is the same per-log grant as `ServerHarvestLog`, and `ServerHarvestLogsAll` is a single code path for any `LogsRemaining`. | `Source/ExoWorld/Trees/ExoTreeSubsystem.cpp` |

Notes / observations from the QA runs:

* The HUD prompt action for the stick pile initially still showed «Подобрать» because `SExoHud::UpdatePromptState`
  hard-coded the Pickup label; fixed (`Info.Action` is now used → «Забрать все» for the pile, «Подобрать» for item
  chunks). The tree prompt already showed «Забрать всё» in the captured screenshot.
* `ExoLookAt` was added as a QA-only camera pitch/yaw command because other agents' windows stole raw mouse input
  during the runs; all digging / F / walking in the dig and chunks runs was real keyboard/mouse input.
* Digging creates the hole first and the chunks spawn on the post-dig terrain surface around the op centre; when a
  dig is deep underground the chunk still settles on the terrain height at that XY (existing pickup physics only
  knows terrain height, not voxel caves or placed blocks).
* The first `ExoDig 80` in the very first (unfocused) run produced no yield (sphere carved only air/below-threshold
  material); the same command in the focused run spawned soil + stone normally.

## 8. Final build status & files

* **Editor build: `Result: Succeeded`** (`Scripts/build.ps1 -Target Editor`, final DLL/PDB rebuilt 18:40 after the last
  source edit — `SExoHud.cpp` prompt-action fix recompiled; earlier transient failures were only Live Coding locks
  from other agents' editors and one in-flight `Rendering/ExoWorldEnvironment.h` UHT error from another agent,
  resolved on retry).
* **`ExoSelfTest` on the final binary: `=== Self-test finished: 468 checks, 0 failures ===`**, exit code 0
  (`Saved/Logs/exo55_pickups_selftest.log`, copy in `Saved/QA/exo55_pickups_selftest.log`). No check broke because of
  the new dig-drop behaviour (none of the existing checks exercised `GrantDigResources`).
* Files added: `Scripts/pickups/{gen_chunks.py, render_preview.py, import_pickups.py, run_import.ps1,
  build_retry.ps1, qa_pickups.py}`, `SourceArt/Pickups/Generated/*` (10 glTF + manifest), `SourceArt/Pickups/preview_chunks.png`,
  `Scripts/pickups/{import_report.json, verify_report.json}`, `Content/Pickups/Meshes/SM_Chunk_*` (10),
  `Content/Pickups/Materials/MI_*` (9), `Source/ExoWorld/Stage4/ExoPickupsSelfTest.h/.cpp`, `STAGE_5_5_PICKUPS.md`.
* Files modified (Stage 5.5 changes only): `Stage4/ExoItemPickupActor.h/.cpp`, `Stage4/ExoInventoryComponent.h/.cpp`
  (`NotifyOwnerPickup*`, feed in `Pickup_Server`), `Stage4/ExoInteraction.cpp` (harvest / pile prompts, host take-all
  routing), `World/ExoWorldManager.cpp` (`GrantDigResources` + its call site + 1 include), `Trees/ExoTreeSubsystem.h/.cpp`
  (`ServerHarvestLogsAll`, feed lines in `ServerHarvestLog` / `ServerPickupStickPile`, declaration),
  `Rocks/ExoLooseRockSubsystem.cpp` (feed line in `ServerPickRock`), `Construction/ExoBaseSummary.cpp` (feed line in
  `GrantRemoveRefund`), `Character/ExoPlayerController.h/.cpp` (`Client_ReceivePickupFeed`, RPC → `ServerHarvestLogsAll`,
  `ExoPickupSpawn` / `ExoPickupFeedTest` / `ExoLookAt` / `ExoTreeTakeAllTest` + `TickTreeTakeAllTest`), `UI/ExoUISubsystem.h/.cpp`
  (pickup feed state), `UI/SExoHud.cpp` (`PaintPickupFeed`, prompt action mapping), `Config/DefaultGame.ini` (`/Game/Pickups` AlwaysCook).
* QA artifacts: `Saved/QA/stage55_pickups_{dig,chunks,tree}_report.txt`, `Saved/QA/exo55_pickups.log` (combined excerpt),
  `Saved/Logs/exo55_pickups_{dig,chunks,tree,selftest}.log`, screenshots in `Saved/QA/` and `Docs/Screenshots/stage55_pickup_*.png`,
  `Docs/Screenshots/stage55_takeall_*.png`.

## 9. Limitations / notes

* Pickup physics rests on the terrain height only (not on placed construction blocks, not inside caves) — unchanged
  from Stage 4.
* `Pickup_Server` inventory-full handling: partial grants push only the actually granted count to the feed; the
  remainder stays on the ground (or the chunk settles back and retries auto-pickup 0.8 s later).
* `NotifyOwnerPickupBatch` pushes directly on the host/standalone and via the new reliable `Client_ReceivePickupFeed`
  RPC for remote clients; not exercised in a networked run (no second client in this QA).
* `Stage4/ExoPickupsSelfTest.*` is compiled but not yet called from `ExoSelfTestCommandlet.cpp` (integrator wiring).
* The feed shows at most 4 lines; when more distinct items are picked within the 2.6 s hold window the oldest line
  is dropped (observed in the 9-item walk-over run: 4 most recent lines visible).

