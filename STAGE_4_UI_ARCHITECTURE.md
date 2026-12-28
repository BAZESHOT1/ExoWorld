# STAGE 4 — UI, Gameplay Core & Asset Overhaul Architecture (contract)

This document is the coordination contract for the Stage 4 work (main menu, HUD, chat, inventory, crafting,
building UI, Stage 4 gameplay core, Light Foliage vegetation, Black Alder trees, Russian/English localization).
Reference visual: `Downloads/дизайн интерфейса ExoWorld.png` (copied to `Docs/Reference/exoworld_ui_reference.png`).

## 1. Design language — «ExoWorld Minimal Dark Glass»

- Dark graphite translucent panels (`ExoUI::ColPanel` alpha 0.80, slots 0.78), thin grey borders (white @ 10%),
  soft shadows, small corner radii (8–12 px at 1080p), white/light-grey Roboto text, single orange accent
  `#FF7300` (`ColAccent`) — active tabs, selected items, primary buttons, interaction badge, progress fill.
  No glow, no sci-fi clutter, no emoji. Panels stay translucent so the world is visible behind them.
- Reference layout (1920×1080): compass circle top-left (~120 px), network pill right of it ("3 nodes" + wifi icon →
  we show real data only), three stat bars under the compass (heart red / drop cyan-blue / bolt orange),
  center interaction prompt (`[F] Добыть` + object name), bottom-center hotbar (8 slots, selected slot orange border),
  right-side inventory window (~700×560 px) with header (orange bag icon + title + ×), tabs (Все / Крафт / Строительство,
  orange underline on active), 6-column item grid + detail pane on the right, footer key hints.
- Main menu: big `ExoWorld` logo left (Exo white, World orange, thin orange arc above), vertical buttons with icons
  (Продолжить — primary orange fill; Загрузить; Сетевая игра; Настройки; Персонаж; Выход), version bottom-left;
  the live 3D game world (spawn vista, slow camera drift) fills the background with a subtle dark gradient on the left.
- Pages: Settings (sidebar categories Графика/Звук/Управление/Сеть/Интерфейс + chips/sliders/toggles, Сбросить/Применить),
  Saves (list with thumbnail placeholder/photo-like gradient, name, date, size, buttons Назад/Удалить/Загрузить + «Новый мир»),
  Network (host: seed + slot + «Создать сервер»; join: IP address + «Подключиться»; status/error lines),
  Character (display name + accent palette + preview silhouette + «Сохранить»).
- All UI text uses `EXOLOC(Ru, En)` (`UI/ExoLocalization.h`): Russian is primary/default, English secondary; the
  language is switched live in Настройки → Интерфейс → Язык (Русский / English) and persisted.
- Scaling: every widget computes `S = ExoUI::Scale(LocalSize)` = `clamp(min(W/1920, H/1080), 0.5, 4.0)`; all sizes
  in the layout are reference pixels multiplied by S and anchored to edges/centers so 16:9, 16:10, 21:9, 4K work.

## 2. Module ownership (do not edit files owned by another agent)

| Area | Files | Owner |
|---|---|---|
| Contracts (done) | `Stage4/ExoStage4Types.h`, `ExoItemRegistry.h`, `ExoBuildingRegistry.h`, `ExoInventoryComponent.h`, `ExoProfileComponent.h`, `ExoChatComponent.h`, `ExoBuildBlockActor.h`, `ExoBuildComponent.h`, `ExoItemPickupActor.h`, `ExoBuildingSubsystem.h`, `ExoInteraction.h`, `UI/ExoUIStyle.h`, `UI/ExoUISubsystem.h`, `UI/ExoUIWidgets.h`, `UI/ExoLocalization.*` | Integrator |
| Integrator glue (done) | `Character/ExoPlayerController.*` (components + key routing), `Gameplay/ExoGameMode.*` (`ShouldSkipMainMenu`, `bPauseable`), `Config/DefaultInput.ini` (F→L headlamp), `World/ExoChunkSubsystem.cpp` `RefreshDesiredChunks` fix (hide/water Z window — keep!) | Integrator |
| Gameplay core | `Stage4/ExoItemRegistry.cpp`, `ExoBuildingRegistry.cpp`, `ExoInventoryComponent.cpp`, `ExoProfileComponent.cpp`, `ExoItemPickupActor.cpp`, `ExoBuildComponent.cpp`, `ExoBuildBlockActor.cpp`, `ExoBuildingSubsystem.cpp`, `ExoInteraction.cpp`; hooks in `Voxel/ExoVoxelData.*`, `World/ExoWorldManager.cpp` (`AuthoritativeApplyDig`, `SubmitVegetationEvents`) | Agent CORE |
| UI foundation + main menu | `UI/ExoUIStyle.cpp`, `UI/ExoUISubsystem.cpp`, `UI/SExoMainMenu.cpp` | Agent UI-FOUNDATION |
| HUD + chat | `UI/SExoHud.cpp`, `Stage4/ExoChatComponent.cpp` | Agent HUD-CHAT |
| Inventory / craft / build window | `UI/SExoInventory.cpp` | Agent INVENTORY-UI |
| Light Foliage + hitches | `Vegetation/*` (grass/shrub layers, world actor, wind, render library), `World/ExoChunkSubsystem.*` (streaming hitching; keep the Z-window fix), `Scripts/vegetation/*`, `Tests/ExoSelfTestCommandlet.cpp` vegetation block, docs | Agent LF |
| Black Alder trees | `Trees/*` (new), `Vegetation/ExoTreeActor.*`, tree-specific parts of `Vegetation/ExoVegetationGenerator/Subsystem/Types/WorldActor/Species`, `Character/ExoPlayerCharacter.*` (axe sections), `World/ExoWorldManager.cpp` (`AuthoritativeAxeHit`), `Tests/ExoSelfTestCommandlet.cpp` tree block, docs | Agent ALDER |

Rules: edit only owned files; targeted `edit` calls on shared files; never revert another agent's lines; rebuild with
`Build.bat ExoWorldEditor Win64 Development "-Project=...\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReload`
(`$env:UE_SDKS_ROOT='D:\BuildTools'`), retry on transient errors/links caused by other agents. Run `ExoSelfTest` when the
module links (`UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`).
Windowed QA uses `UnrealEditor.exe <uproject> "/Game/Maps/ExoWorld?SaveSlot=QAxxx&ResetSave=1&SkipMenu=1" -game -windowed -ResX=1920 -ResY=1080 ...`
(QA must pass `SkipMenu=1` to bypass the main menu; without it the main menu is shown). Third-party packs
(`Content/Light_Foliage`, `Content/BlackAlder`, `Content/MSPresets`, `Content/Frostscape`, `Content/FogArea`,
`Content/PebblesStonePack`) are read-only and git-ignored.

## 3. Stage 4 gameplay core (`Stage4/*.cpp`) — Agent CORE

- Registry: ~24 items. Required ids: `soil`, `sand`, `stone`, `wood_log`, `plank`, `stick`, `plant_fiber`, `iron_ore`,
  `copper_ore`, `gold_ore`, `silver_ore`, `uranium_ore`, `cobalt_ore`, `philonite_ore`, `iron_ingot`, `copper_ingot`,
  `nail`, `frame`, `wood_block_item`, `stone_block_item`, `tool_axe`, `tool_pickaxe`, `tool_mallet`, `water_skin`(optional).
  Icon ids from `ExoUIStyle.h` (`ore_iron`, `stone`, `log`, `plank`, `ingot`, ...). Names/descriptions localized through
  `ExoItems::DisplayName/Description` (RU + EN via `ExoLoc::Tr`).
- Recipes (`ExoItems::Recipes()`): `plank` ← 1 `wood_log` (×2), `stick` ← 1 `plank` (×2), `frame` ← 2 `plank` + 2 `stick`,
  `wood_block_item` ← 4 `plank`, `stone_block_item` ← 4 `stone`, `iron_ingot` ← 2 `iron_ore`, `copper_ingot` ← 2 `copper_ore`,
  `nail` ← 1 `iron_ingot` (×4), `tool_mallet` ← 2 `plank` + 1 `stone`, `tool_axe` ← 2 `stick` + 2 `iron_ingot`,
  `tool_pickaxe` ← 2 `stick` + 3 `iron_ingot`. (Categories: "Материалы", "Инструменты".)
- Blocks (`ExoBuilding::Blocks()`): Wood: `wood_block` (100 cm, 4 plank), `wood_panel` (50 cm, 2 plank);
  Stone: `stone_block` (100 cm, 4 stone), `stone_brick` (25 cm, 1 stone); Frame: `frame_block` (100 cm, 2 frame),
  `frame_small` (50 cm, 1 frame). Icons `block_wood`/`block_stone`/`frame`.
- `UExoInventoryComponent`: 48 slots, 8 hotbar cells, server-authoritative operations, owner-only replication
  (`COND_OwnerOnly` for Slots/Hotbar/SelectedHotbar), `_Validate` where sensible, `OnInventoryChanged`/`OnHotbarChanged`
  fired on server after mutation and on owner clients in OnRep. New players start with: `tool_axe` ×1, `tool_pickaxe` ×1,
  `wood_block_item` ×6, `stone_block_item` ×4, hotbar[0]=slot of axe, hotbar[1]=pickaxe, hotbar[2]=wood block item,
  hotbar[3]=stone block item (or similar sensible defaults). Discard/purge overflow: drop at feet as pickup.
  Persistence: `Saved/WorldSaves/<slot>/player_<PlayerId>.exop` (simple line/JSON text; `ExportStateJson/ImportStateJson`);
  load after world ready (server), save throttled (≤ every 3 s when dirty) + EndPlay.
- `AExoItemPickupActor`: Engine cube mesh (`/Engine/BasicShapes/Cube`) 16–22 cm, tinted MID from item tint;
  replicated ItemId/Count/bClaimed, `SetReplicateMovement(true)`; server `Tick` integrates simple gravity against terrain
  height (`UExoChunkSubsystem::GetTerrainHeightCm`), rests, auto-claims on walk-over within 140 cm (owner PC pick up) or
  via `[F]` interaction within 320 cm (`ExoInteraction`).
- Resource acquisition: add optional out-parameter to `FExoVoxelOps::ApplyDigOp` (count removed solid cells per material,
  `int32 OutRemovedByMaterial[16]` default nullptr); in `AExoWorldManager::AuthoritativeApplyDig` grant items for removed
  materials: Soil→`soil`, Sand→`sand`, Stone→`stone`, Iron→`iron_ore`, Copper→`copper_ore`, Gold→`gold_ore`, Silver→`silver_ore`,
  Uranium→`uranium_ore`, Cobalt→`cobalt_ore`, Philonite→`philonite_ore` at ~1 item per 6–9 removed cells (min 1 per op when
  ≥1 removed) — via requester's (or local host's) `UExoInventoryComponent::GrantItem`. In `AExoWorldManager::SubmitVegetationEvents`
  (or right after `AuthoritativeAxeHit` creates events) grant `wood_log` on felled trees (e.g. 4–6) and `plant_fiber`/`stick`
  on shrub destruction to the requester/host.
- `UExoProfileComponent`: default display name "Выживший"; server Tick stats: Energy −7/s while sprinting & moving, +10/s after
  0.8 s idle of sprint; Water −0.10/s (≈16 min from 100), +30 on drink (cooldown 1.2 s, only when water source within reach —
  validated in `ExoInteraction`); Health +1.2/s when Water > 35 and Health < 100, −0.8/s when Water ≤ 0 (floor 1.0). Replicate
  stats owner-only; profile (DisplayName/AccentIndex/TeamId) to all (`COND_None`). Persist `profile.exop` in slot folder.
  `RequestSetProfile` sanitises (trim, 1..20 chars, strip control chars, default fallback).
- `UExoBuildComponent` + `AExoBuildBlockActor` + `UExoBuildingSubsystem`: local build mode, ghost cube (Engine Cube,
  translucent-look tinted green/red via BasicShapeMaterial MID, scale = SizeCm/100 * 0.97), aim trace 700 cm from camera
  (terrain collision; fallback terrain height 400 cm ahead), grid snap 100/25 cm, yaw 0/90/180/270, validity (reach ≤700,
  no overlap ±2 cm, affordable). Server placement validates id/distance (≤800)/overlap/cost (ConsumeItem), spawns
  `AExoBuildBlockActor` via `UExoBuildingSubsystem::SpawnBlockServer`, marks dirty, saves to `Saved/WorldSaves/<slot>/blocks.exob`
  (binary; write throttled ≤2 s + EndPlay; load on ready, server only). Actors: replicated BlockId/Stage/Yaw/SizeCm with
  `OnRep_State` → `RebuildVisuals()`: stage 0 = 12 frame beams (`UInstancedStaticMeshComponent` with `/Engine/BasicShapes/Cube`,
  section 2.5–3.5 cm thick), stage 1 = frame + body cube scaled 0.55 with partial height, stage 2 = full body cube (SizeCm) with
  tint from block category (wood brown, stone grey, frame light tan); Box collision matching SizeCm for all stages (BlockAll).
  `Server_RequestUpgradeBlock` validates distance ≤350 cm & stage < 2 → Stage++ (rep notify). `ExoInteraction`: compute pickup
  (nearest within 320 cm & ~8° of view), drink (view ray hit water within 280 cm via `UExoWaterSubsystem::RaycastWater` or
  `QueryWaterAt` at camera/feet, or pawn in water), upgrade block (`UExoBuildingSubsystem::FindBlockInReach` 320 cm, stage<2).
  `Execute` performs pickup/drink/upgrade via the request APIs. Return localized Action/Target strings via `ExoLoc::Tr`.
- Tests: extend `Tests/ExoSelfTestCommandlet.cpp` with a new "Stage 4 core" block at the END of the file/function (after existing
  blocks; other agents edit their own blocks — append yours only): registry non-empty & recipe results/ingredients resolve,
  inventory add/merge/split/move/swap/drop/craft/hotbar, craft atomicity & insufficient resources rejected, export/import JSON
  round-trip, building registry costs resolve, etc. (pure logic; no world needed where possible).

## 4. UI details — HUD (Agent HUD-CHAT) & Inventory (Agent INVENTORY-UI) & Main menu (Agent UI-FOUNDATION)

- Widgets are `SLeafWidget`/`SCompoundWidget` subclasses that custom-paint in `OnPaint` using `ExoUI` helpers and get
  mouse/key events (`OnMouseButtonDown/Up`, `OnMouseMove`, `OnKeyDown`, `OnKeyChar`, `OnMouseWheel`) in **local widget
  coordinates** (`FGeometry::AbsoluteToLocal`); `ComputeDesiredSize` returns `(1920, 1080)` scaled? — fill the viewport
  (viewport adds them with `AddViewportWidgetContent(..., ZOrder)` and the viewport stretches them to full screen, so
  `AllottedGeometry.GetLocalSize()` = viewport pixels; use `ExoUI::Scale(LocalSize)`).
- UISubsystem (`UI-Foundation`) creates widgets lazily via `ExoUI::Create*Widget(this)`, adds/removes them from the
  game viewport (`GEngine->GameViewport->AddViewportWidgetContent` / `RemoveViewportWidgetContent`), and owns input mode:
  Gameplay → `FInputModeGameOnly`, cursor hidden, `SetIgnoreMoveInput(false)`, `SetIgnoreLookInput(false)`, keyboard focus
  on game viewport. Inventory/Chat/Menu → cursor shown, `SetIgnoreMoveInput(true)`, `SetIgnoreLookInput(true)`,
  `FlushPressedKeys`, focus on the widget (so Slate key events arrive), `SetPause(true)` only for Paused in standalone.
- Chat (Enter): opens an input line in the HUD chat panel (bottom-left above the hotbar), widget gets keyboard focus,
  `OnKeyChar` appends printable characters (Cyrillic + Latin work via TCHAR), Backspace deletes, Enter sends via
  `UExoChatComponent::SendChat(Channel, Text, Target)` and keeps the chat input open (spec: chat stays available; a second
  Enter on empty input closes it; Escape closes), Tab / clicking channel chips cycles Общий → Локальный → Команда → Личные.
  Direct channel: the input text is parsed as `<имя> <текст>` or `/w <имя> <текст>` (TargetName passed separately) — show a
  hint "Кому: Имя — текст". Character input blocked while chat open. Messages list: last 8 lines visible (fade older),
  history scroll via mouse wheel when cursor over the panel (or Up/Down PgUp/PgDn when input focused); each line:
  `[HH:MM]` grey + channel badge + orange sender name + white text; system notices grey italic-ish. Cyrillic fine.
- Compass: circle ~120 px top-left, N/E/S/W + NE/SE/SW/NW ticks, orange view-direction triangle at center, smoothly rotates
  with camera yaw (PC control rotation), north marker stays cardinally correct (N = -Y or +X? Use world +X = East, +Y = South
  convention consistently: yaw 0 looks +X = East → compass rotates accordingly).
- Stats block under compass: heart red / drop cyan / bolt orange, bar width ~90 px + numeric value (round), real values from
  `UExoProfileComponent`.
- Network pill next to compass: status dot + wifi icon + text: standalone → "Локально" (green dot); listen host → "Хост · N
  игроков"; client connected → "В сети · N"; connecting → "Подключение…"; disconnected → "Нет соединения" (red). Real data
  from `GetNetMode()`, `GetWorld()->GetGameState()` player count / PlayerArray, `APlayerState::GetPingInMilliseconds()` (seconds).
- Interaction prompt near center-bottom (above hotbar): dark pill `[F] Действие` + object name; from
  `ExoInteraction::Compute` for Pickup/Drink/UpgradeBlock; for ChopTree/MineTerrain use `AExoPlayerCharacter`
  (`GetAxeTarget()` + `UVegetationSubsystem::TraceAxeTarget` style data; simpler: if `IsAxeMode()` and axe target valid →
  `[ЛКМ] Срубить` + species name; if mining target valid → `[ЛКМ] Добыть` + material localized name). Fade in/out 0.15 s.
- Hotbar: 8 slots bottom-center, 58 px cells, number top-left, icon, count bottom-right; selected orange border; reads
  `UExoInventoryComponent::GetHotbarStack/GetSelectedHotbar`; refresh on `OnHotbarChanged/OnInventoryChanged`.
- Build HUD (only when `PC->GetBuildSystem()->IsInBuildMode()`): compact hint panel bottom-center/right: grid "Сетка: 1 м / 0.25 м",
  keys: `G` — сетка (call `ToggleGridSize`), `V` — горизонт. привязка (`ToggleHorizontalSnap`), `R` — поворот (`RotateBlock`),
  `ЛКМ` — установить (`ConfirmPlacement`), `Esc` — выход (`ExitBuildMode`); status "Можно установить" green / reason red
  (`GetPreviewInvalidReason`). Input: when build mode active and gameplay not blocked, HUD widget handles these keys — coordinate
  by having HUD widget grab keyboard focus only while build mode active? Simpler: `SExoHud` reads key events when focused; for
  build hotkeys bind in PC? PC is integrator-owned; HUD agent handles build keys via Slate: when build mode active, UISubsystem
  focuses the HUD widget with an input mode that still allows mouse look? No — mouse look needs game capture. Alternative: HUD
  agent adds key polling in `SExoHud::Tick` using `FSlateApplication::Get().GetModifierKeys()` / `PC->IsInputKeyDown(EKeys::G)` —
  `APlayerController::IsInputKeyDown` or `WasInputKeyJustPressed(EKeys::G/V/R/LeftMouseButton)` works while GameOnly! Use
  `PC->WasInputKeyJustPressed(EKeys::G)` etc. in `SExoHud::Tick` (set `SetCanTick(true)`; ensure per-frame). Same for hotbar? Hotbar
  is already handled by PC bindings.
- Old canvas `AExoHUD` (debug overlay, generating banner, debug views): keep debug view rendering only when `EExoDebugView != Off`
  or debug overlay visible; hide the old info panel/help/crosshair/menu when the new Slate HUD is active. UI-FOUNDATION edits
  `ExoHUD.cpp` minimally: at top of `DrawHUD()`, if `UExoUISubsystem` exists and state != Boot and `!bDebugVisible && DebugView == Off`
  → draw nothing (return). Keep `bDebugVisible` (F3) debug overlay. F1 hide HUD toggles `bHudHidden` (keep).

## 5. Light Foliage (Agent LF)

- Pack: `/Game/Light_Foliage/Meshes/SM_Grass_01..08`, `SM_Bush_01..05`, `SM_Shrub_01..02`, `SM_Flowers_01`,
  `SM_Rock_01..08`; materials `/Game/Light_Foliage/Materials/MI_Grass_01..08`, `MI_Bush_01..05`, `MI_Shrub`,
  `MI_Flower_01/02`, `MI_Branch`, masters in `Materials/Master_Materials/` (`M_Master_Foliage`, `M_Master_Rock`, `M_Landscape`).
- Replace **all** grass and shrub/small-plant visuals and placement meshes with Light Foliage assets (old procedural grass
  clumps `SM_Grass_grass_*` and old shrubs no longer spawned). Keep our `UVegetationSubsystem` placement/density/biome
  logic and gameplay (flood hiding, digging regeneration) but map species/variants to pack meshes; add flowers as a sparse
  grass-tier visual variant if cheap. Rocks in the pack are optional decoration (do not replace voxel rock).
- Wind/animation: inspect `M_Master_Foliage` (MaterialEditingLibrary) — find how it animates (WPO from Pivot Painter
  textures? SimpleGrassWind? material parameters/MPC?). Drive it from `UExoWindSubsystem` (set MPC if referenced, or create
  MIs under `/Game/Vegetation/LF/` with our own parameters and update a small set of MIDs/MPC each 20 Hz tick); make sure the
  animation is calm and runs only near the camera if parameters allow; verify no twitching. Trees are out of scope here
  (Agent ALDER replaces them).
- Performance: keep/improve Medium 1080p ≥ 100 FPS; pack meshes may be heavier than our clumps — use pack material LODs /
  cull distances from quality presets; use `M_ExoGrassFar`-equivalents? If pack materials are too heavy at distance, create
  simplified MIs from the pack base color with 1 sample; report.
- Hitch fix: walking across chunk boundaries still shows 1–2 frames of 25–35 ms (see `STAGE_3_1_PERFORMANCE.md`). Profile
  with `-ExoPerfLog` while walking (`game_input.py hold <pid> w 5000`), find the per-chunk-apply spikes (chunk actor/mesh
  apply, HISM AddInstance per instance, vegetation visuals, hydrology/water hooks, persistence flush, GC) and eliminate:
  batch `AddInstances` per chunk, apply ≤1 chunk per frame while moving (or spread heavy apply across frames), avoid
  per-instance component churn, pre-schedule neighbor chunks earlier, etc. Measure before/after p99/max frame times and
  spike counts; document in `STAGE_3_1_PERFORMANCE.md` addendum / `STAGE_4_VEGETATION.md`.
- Keep the integrator's `RefreshDesiredChunks` Z-window/hydrology fix in `ExoChunkSubsystem.cpp` (fixes endless
  "Generating world..." far from spawn in deep lakes / on cliffs) and add a selftest/streaming check if feasible.
- Selftest vegetation block currently asserts things about our procedural grass meshes/counts — update to the new pack-driven
  expectations (keep strong checks: density, green correlation, slope/floating checks, dig-regeneration determinism).

## 6. Black Alder trees (Agent ALDER)

- Pack: `Content/BlackAlder` (`/Game/BlackAlder/...`): `Geometry/SimpleWind/SM_BlackAlder_{Forest_01..09, Field_01..05,
  Sapling_01..06, Seedling_01..02}`, `Geometry/PivotPainter/*_PP` twins, `Materials/SimpleWind/MAI_BlackAlder` + `MI_*`,
  `Materials/PivotPainter/.../MAI_*/MI_*`, `Materials/Impostor/*`, `Foliage/SimpleWind|PivotPainter/FT_BlackAlder_*`,
  4K/8K textures under `Textures/`, zoo map `Maps/BlackAlder_Asset_Zoo.umap`.
- Task: **remove all old trees and tree logic** (Frostscape `SM_Hemlock_*`, procedural `SM_Tree_*` birch/oak/beech/conifer
  fallbacks, our `M_ExoTree*` foliage/bark tree materials, old tree gen/fall/felling logic) and use the Black Alder trees
  (mature: Forest_* / Field_*; optionally Sapling_* for young trees) with the pack's own materials/wind/impostors where
  suitable (inspect SimpleWind vs PivotPainter: SimpleWind is likely WPO wind without per-instance pivot textures → suitable
  for HISM; or per-tree actors for mature trees + HISM/impostor for distant forest). Write a **new from-scratch chopping
  system** for them: per-tree health, hit detection on trunk (aim trace), V-notch/progressive cut visuals or chips + shake,
  felling (animated fall around base hinge with terrain-aware rest like the reference feel), wood item drops through
  Stage 4 (`ExoItems` `wood_log`), persistence/network via existing veg event journal or a new tree journal, felled state
  restored after reload. Keep axes/tools (`AExoPlayerCharacter` axe mode, `Server_RequestAxeHit` or a new RPC on PC/Manager).
- Coordinate with LF agent: LF owns grass/shrub layers in `Vegetation/*`; ALDER may edit `Vegetation/ExoTreeActor.*`,
  `ExoVegetationSpecies.*`, `ExoVegetationTypes.h` (tree structs only), tree paths in `ExoVegetationGenerator.cpp`,
  `ExoVegetationSubsystem.*`, `ExoVegetationWorldActor.*`, `ExoWindSubsystem.*`, `Character/ExoPlayerCharacter.*` (axe),
  `World/ExoWorldManager.cpp` (`AuthoritativeAxeHit`), `Scripts/vegetation/*`, `Content/Vegetation/render_manifest.json`.
  Prefer new files under `Source/ExoWorld/Trees/` for the new tree system. Do not touch `RefreshDesiredChunks` fix. Rebuild,
  run selftest, QA windowed (`SkipMenu=1`), measure FPS (Medium 1080p ≥ 100), take screenshots.
- Also update docs: `TREES.md`, `TREE_CUTTING.md`, `VEGETATION_ARCHITECTURE.md`, `WIND_ANIMATION.md` addendum, assets sources
  (Black Alder + Light Foliage packs: paid/user packs, not in public git).

## 7. Tests & QA plan (integrator)

- `ExoSelfTest`: existing 90 checks + Stage 4 core block + updated vegetation/tree checks; 0 failures.
- Windowed 1920×1080 Medium (`SkipMenu=1`): HUD (compass, stats, network pill, prompt, hotbar), inventory tabs/drag/split/
  drop, crafting, building tab → place frame, upgrade with F, B quick menu, chat (RU Cyrillic + EN), main menu pages
  (saves/settings/network/character), language switch, 4K/21:9 resize sanity, walking hitch metrics, tree chopping/felling,
  Light Foliage look/FPS, new-streaming far-walk check (no endless "Generating world...").
- Packaged `.exe` rebuilt with `Scripts/package.ps1` (cook picks up `/Game/Light_Foliage` + `/Game/BlackAlder` via
  `DirectoriesToAlwaysCook` — integrator updates `Config/DefaultGame.ini`).
