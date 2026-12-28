# STAGE 5 — Engineering Construction, Crafting, Power Network & Industry (contract)

Space Engineers–style engineering on ExoWorld's organic terrain: local-coordinate building grids, modular high-poly
wood/stone blocks, 3 build stages with physical mallet hits spending components, unified structures (merge/split),
power network through every completed block, solar panels/batteries, item ports/conveyor pipes, refiner, assembler,
universal structure control panel. Russian primary / English secondary (`EXOLOC(Ru, En)`). Server authoritative.

**Read first:** `Construction/ExoConstructionTypes.h`, `Construction/ExoBlockRegistry.h`, `ExoIndustryRegistry.h`,
`ExoGridMath.h`, `ExoConstructionSubsystem.h`, `ExoPowerNetwork.h`, `ExoIndustry.h`, `ExoItemNetwork.h`,
`ExoConstructionPersistence.h`, plus existing `Stage4/*` & `UI/ExoUISubsystem.h`, `UI/SExoHud.cpp`, `UI/SExoInventory.cpp`.
Style: EXOWORLD Minimal Dark Glass / Orange Industrial — reuse `ExoUI` helpers/palette, no new visual language.

## 1. Shared data model (already written — do not break these headers; additive private helpers allowed)

- **Lattice**: every structure (`FExoStructure`) has a local coordinate system (`OriginCm`, `Rotation`, `GridKind`: 0 = Big
  grid cell 100 cm, 1 = Small grid cell 25 cm). Blocks occupy axis-aligned boxes of structure cells (`Cell` = min corner,
  `FExoBlockDef::SizeCellsBig` / `SizeCellsSmall` per grid kind). `FExoStructure::CellToBlock` maps every occupied cell to
  the block index. Local block orientation `FExoBlockInstance::LocalRot` (quat relative to structure axes; first block's
  orientation is baked into structure `Rotation`).
- **Stages**: `Progress` 0 = frame/sketch (ghost material, no collision, no power, no item ports), 1..99 = partially built
  (grey material, collision on), 100 = complete (PBR mesh, full collision, conducts power, functional). `IsComplete()`.
- **Requests/events**: `FExoConRequest` (client → server via `AExoPlayerController::Server_ConRequest`) and `FExoConEvent`
  (server → clients via `AExoPlayerController::Client_ReceiveConEvent`); `SendRequest/HandleRequestServer/HandleEvent` in
  `UExoConstructionSubsystem`. Full state transfers use `FExoConEvent::Blob` JSON (`ExoConPersist::ExportStructureJson`).

### 1.1 `FExoConRequest` payloads (`Type = EExoConRequestType`)
| Type | Fields |
|---|---|
| PlaceBlock | Key=BlockDefId; A=GridKind (0/1, only when creating a new structure); B=AlignMode (0 Surface,1 World,2 Structure,3 Free); C=target StructureId (0 = create new); Loc=world contact/placement point; Rot=world preview rotation (pitch,yaw,roll); D=Cell X?, E=Cell Y?, F=Cell Z? (when C != 0: snapped preview cell min corner computed client-side on the target structure lattice); G=0 |
| UpgradeBlock | A=StructureId, B=BlockIndex (mallet hit) |
| RemoveBlock | A=StructureId, B=BlockIndex |
| ToggleBlock | A=StructureId, B=BlockIndex (enabled flag) |
| SetBatteryMode | A=StructureId, B=BlockIndex, C=mode (0 Auto,1 ChargeOnly,2 DischargeOnly) |
| SetFilter | A=StructureId, B=BlockIndex, C=filter (EExoItemFilter) |
| QueueRecipe | A=StructureId, B=BlockIndex, Key=RecipeId, C=count (adds/repeats in assembler queue) |
| CancelQueue | A=StructureId, B=BlockIndex, C=queue index (-1 = clear all) |
| PrioritizeQueue | A=StructureId, B=BlockIndex, C=queue index, D=delta (-1 up, +1 down) |
| MoveItem | A=StructureId, B=BlockIndex, C=fromInv (0 block Input/Container, 1 block Output, 2 player inventory), D=fromSlot, E=toInv, F=toSlot, G=count (<=0 = whole stack) |
| SetAccess | A=StructureId, C=access mode (0 private,1 public use,2 public build) |
| ClaimStructure | A=StructureId |

Server validation for every request: world ready, access rights (`IsStructureAccessAllowed`), distance to player
(≤ 900 cm for block ops on existing structures, ≤ 600 cm for MoveItem/queue/toggle ops on a block), indices valid,
inventory has materials, item moves atomic and never duplicating items.

## 2. Ownership (only edit your files; shared files: targeted `edit`s only, never revert others)

| Agent | Files |
|---|---|
| **GRID** | `Construction/ExoGridMath.cpp`, `Construction/ExoStructure.cpp` (FExoStructure methods + merge/split helpers), `Construction/ExoConstructionSubsystem.cpp`, `Construction/ExoStructureActor.h/.cpp` (new), `Stage4/ExoBuildComponent.h/.cpp` (rewrite API, see §6). May add small fields to `ExoConstructionSubsystem.h` private section. |
| **BLOCKS** | `Scripts/construction/gen_construction_assets.py` (+ import script), `SourceArt/Construction/*`, `Content/Construction/*` (new assets), `Construction/ExoBlockRegistry.cpp`, `Scripts/construction/README` optional. (Does NOT edit Stage4 registry files.) |
| **CRAFTING** | `Stage4/ExoItemRegistry.cpp/.h` (additive), `Stage4/ExoInventoryComponent.cpp` (starting kit only), `Stage4/ExoInteraction.h/.cpp`, `Stage4/ExoStage4Types.h` (append `EExoInteractKind::UseBlock = 7` etc. only), `Character/ExoPlayerCharacter.cpp/.h` (axe/pickaxe/mallet hooks), `Tests/ExoSelfTestCommandlet.cpp` (Stage 4 core block recipe/registry assertions only). |
| **POWER** | `Construction/ExoPowerNetwork.cpp` (+ any private helpers in `Construction/ExoPowerInternal.h`). |
| **INDUSTRY** | `Construction/ExoIndustryRegistry.cpp`, `Construction/ExoIndustry.cpp`, `Construction/ExoItemNetwork.cpp`. |
| **UI** | `UI/SExoControlPanel.cpp` (new, `ExoUI::CreateControlPanelWidget`), `UI/ExoUIWidgets.h`, `UI/ExoUISubsystem.h/.cpp` (control-panel modal API), `UI/ExoUIStyle.cpp` (new item/block icons in atlas or vector fallback), `UI/SExoHud.cpp` (build hints, prompts, mallet/machine labels), `UI/SExoInventory.cpp` (Build tab → new block registry, Craft tab auto from recipes; categories Wood/Stone/Functional). |
| **MP** | `Character/ExoPlayerController.h/.cpp` (construction RPCs + `ExoConDemo` QA command + any needed console), `Construction/ExoConstructionPersistence.cpp`, `Stage4/ExoInventoryComponent.h/.cpp` (additive server slot move helpers + `NotifyInventoryChanged`), `Tests/ExoSelfTestCommandlet.cpp` (append Stage 5 block at the end), `STAGE_5_AUDIT.md` + QA/perf. Does NOT edit subsystem .cpp (coordinate via contract). |

Integrator already added `/Game/Construction` to `DirectoriesToAlwaysCook`.

## 3. Crafting & tools (Agent CRAFTING)

- **Items to add** (ids; icon ids to be drawn by UI agent — use these exact icon ids): `gold_ingot` (`ingot_gold`),
  `silver_ingot` (`ingot_silver`), `uranium_ingot` (`ingot_uranium`), `cobalt_ingot` (`ingot_cobalt`),
  `philonite_ingot` (`ingot_philonite`), `steel_plate` (`steel_plate`), `gear` (`gear`), `wire` (`wire`), `circuit`
  (`circuit`), `motor` (`motor`) — Components category, localized RU/EN names/descriptions.
- **Player crafting recipes (ExoItems::Recipes(), all ingredients in player inventory):** `plank` ← 1 `wood_log` → 6;
  `stick` ← 1 `plank` → 2; `frame` ← 2 `plank` + 2 `stick` → 1; `tool_axe` ← 2 `stick` + 3 `stone` → 1;
  `tool_pickaxe` ← 2 `stick` + 4 `stone` → 1; `tool_mallet` ← 2 `stick` + 4 `plank` → 1; `wood_block_item` ← 6 `plank`
  (optional convenience item, keep if useful); `stone_block_item` ← 12 `stone`. Remove `iron_ingot`/`copper_ingot` from the
  player crafting table (now refiner products). Update the Stage 4 core selftest block expectations accordingly
  (`plank x6`, tools new costs, etc.; keep neutral checks for the rest).
- **Starting kit** (`UExoInventoryComponent`): `tool_axe`, `tool_pickaxe`, `tool_mallet`, `wood_log` ×2, `plank` ×24,
  `stone` ×48, `frame` ×8, `iron_ingot` ×10, `copper_ingot` ×10, `wire` ×8, `gear` ×4, `steel_plate` ×4, `circuit` ×2,
  `motor` ×2, `iron_ore` ×8, `copper_ore` ×8, `gold_ore` ×4 (hotbar 0=axe,1=pickaxe,2=mallet,3=plank).
- **Tools behavior**:
  - Axe (`tool_axe` owned): woodcutting damage 34 instead of 20 (faster felling) and wood yield ×1.5 (rounded up); uses the
    existing axe swing animation/kick.
  - Pickaxe (`tool_pickaxe` owned): mining progress speed ×1.6 (vs ×0.7 without pickaxe); uses existing mining tool kick.
  - Mallet: `[ЛКМ]` when aiming at a placed block (Progress < 100) within 320 cm and the player owns `tool_mallet` →
    `PC->GetBuildSystem()->TryMalletHit(PC)` instead of an axe swing, with the existing swing/kick animation (tool mesh may
    remain the axe/basic; viewmodel mesh swap optional). Server spends components in `UpgradeBlockAuthoritative` (Agent GRID):
    total cost units T = sum(CostFor(def, gridKind)); placing the frame consumes 1 unit of the first ingredient (done at
    PlaceBlock); remaining `R_i = count_i − (i==0 ? 1 : 0)` are split over 4 hits (Progress 0→25→50→75→100): hit s (0..3)
    consumes `floor(R_i*(s+1)/4) − floor(R_i*s/4)` of each ingredient; if the player lacks any required unit the hit is
    rejected (no progress) and the HUD shows "Недостаточно ресурсов". Dose not use abstract free progress.
  - `ExoInteraction::Compute` priority: 1) `UseBlock` at functional block (bStoresItems or bIsPower/pipe? functional = any
    block with `Def.bFunctional` or `bStoresItems`; prompt `[F] Управление — <name>`; Execute → `UExoUISubsystem::OpenControlPanel(StructId, BlockIndex)`),
    2) pickups / stick pile (existing), 3) harvest logs (existing), 4) drink (existing), 5) mallet `UpgradeBlock` on
    planted block Progress<100 & owns tool_mallet (KeyLabel "ЛКМ", Action EXOLOC("Построить", "Build"),
    SubTarget "Киянка"/"Mallet"; Target = block name; also when Progress==0 "Каркас", etc.); `Execute` ignores ЛКМ items.
- `ExoItems::Stage5SelfTests(Pass, Fail)`: recipes & costs resolve, tools recipes exact, new items valid.

## 4. Blocks & assets (Agent BLOCKS)

- **Procedural high-poly generation** (`Scripts/construction/gen_construction_assets.py` using numpy; glTF/.glb or OBJ →
  `/Game/Construction` via UE Python import script; enable Nanite on meshes > 2k tris; simple/complex collision configured):
  construction meshes authored at 1 m cube cell (scaled by grid cell for small grid):
  For wood AND stone materials: `SM_Con_{wood,stone}_block` (full cube built from planks/boards or masonry bricks with
  bevels/mortar gaps/frame trim, ≥ 2–6k tris), `_wall` (0.18 m thick plank/masonry wall with posts/frame inside the 1 m
  cell), `_floor` (0.16 m thick slab/planks at cell bottom, Z 0..16 cm), `_ceiling` (slab at cell top), `_corner`
  (0.25×0.25×1 m corner post with trim), `_stairs` (4 steps of 25 cm rise/tread, collision complex-as-simple or convex),
  `_slope` (0.18–1.0 m wedge ramp), `_frame` (wooden/stone-iron scaffold frame beams 8–12 cm). Plus
  `SM_Con_pipe` (conveyor tube with flanges, 1 m), `SM_Con_container` (metal crate/container 1 m), `SM_Con_battery_large`
  (1 m industrial battery with vents/terminals/LED strip), `SM_Con_battery_small` (0.25×0.25×0.5 m cell with terminals),
  `SM_Con_solar_panel` (2×1×0.25 m frame + photovoltaic cells grid, glass-like top), `SM_Con_refiner` (2×1×1 m industrial
  machine: hopper/input port, output port, pipes, panels, glow strip), `SM_Con_assembler` (2×1×1 m machine: robotic arm /
  gantry housing, ports, panels), tool meshes `SM_Tool_Mallet`, `SM_Tool_Pickaxe` (for viewmodel swap; optional reuse axe).
  Visual ports on models where `FExoPortDef` points (refiner/assembler/container/pipe ends).
- **Materials & textures** (numpy-generated tiling PBR in `SourceArt/Construction/Textures`): `T_WoodPlanks_D/N/ORM`
  (planks, grain, nail dots), `T_WoodFrame_D/N/ORM`, `T_StoneBrick_D/N/ORM` (masonry with mortar), `T_MetalPanel_D/N/ORM`,
  `T_DeviceMetal_D/N/ORM`, `T_SolarCells_D/N/ORM` (blue cells + silver grid), `T_Rubber_D/N/ORM`. Masters built via UE Python
  (or reuse `M_ExoMaster`-style simple Material with BaseColor/Normal/Roughness params + parallax off): `M_Con_Wood`,
  `M_Con_Stone`, `M_Con_Metal`, `M_Con_Solar`, `M_Con_GreyClay` (partial stage, grey 0.35 roughness 0.8, slightly
  desaturated), `M_Con_FrameGhost` (translucent emissive-less orange-tinted outline-ish: translucent 0.35 alpha, orange
  tint, two-sided) + per-mesh MIs. Materials saved under `/Game/Construction/Materials`.
- **`Construction/ExoBlockRegistry.cpp`**: implement `ExoBlocks` API. Block defs:
  - Construction (category Wood, Stone; CostBig / CostSmall): `wood_block`/`stone_block` (Block family: cube), `wood_wall`/
    `stone_wall` (Wall), `wood_floor`/`stone_floor` (Floor), `wood_ceiling`/`stone_ceiling` (Ceiling), `wood_corner`/
    `stone_corner` (Corner), `wood_stairs`/`stone_stairs` (Stairs), `wood_slope`/`stone_slope` (Slope), `wood_frame`/
    `stone_frame` (Frame) — 16 blocks, SizeCellsBig = SizeCellsSmall = (1,1,1); costs: wood blocks & structural pieces:
    CostBig = 4 `plank` (stairs/slope/corner/frame: 3 `plank` + 1 `stick` or as sensible), CostSmall = 2 `plank` (small
    variants); stone: CostBig = 12 `stone` (stairs/slope/corner/frame sensible 8–10 `stone`), CostSmall = 4 `stone`.
    bConductive = true (completed).
  - Functional (category Functional, bFunctional = true): `conveyor` (Pipe; Big (1,1,1) cost 2 `frame`+1 `iron_ingot`,
    Small (1,1,1) cost 1 `frame`; bStoresItems=false, bIsPipe=true), `container` (Container; Big (1,1,1) / Small (4,4,4),
    cost 4 `frame`+4 `plank`+2 `iron_ingot`; bStoresItems, InputSlots=27, DefaultFilter All), `battery_large` (Battery;
    (1,1,1)/(4,4,4); cost 4 `iron_ingot`+4 `copper_ingot`+2 `wire`+2 `frame`; PowerCapWh=2000, MaxChargeW=500,
    MaxDischargeW=500, bStoresPower), `battery_small` (Battery; Big (1,1,1) / Small (1,1,2); cost 1 `iron_ingot`+2
    `copper_ingot`+1 `wire`+1 `frame`; PowerCapWh=250, MaxChargeW=80, MaxDischargeW=80), `solar_panel` (Solar; Big (2,1,1) /
    Small (8,4,1); cost 4 `frame`+6 `copper_ingot`+2 `circuit`+4 `wire`; PowerPeakW=500, bGeneratesPower), `refiner`
    (Refiner; Big (2,1,1) / Small (8,4,4); cost 4 `frame`+6 `iron_ingot`+4 `copper_ingot`+2 `circuit`+1 `motor`;
    bConsumesPower, PowerUseW=40, InputSlots=6, OutputSlots=4, bStoresItems; Ports: input on -X face cell (0,1,1)? define
    explicit Ports: input port on back face (-X), output port on +X face — coordinates relative to block min cell
    (Big)/(Small) — or rely on empty-Ports default all 6 faces), `assembler` (Assembler; same sizes; cost 4 `frame`+8
    `iron_ingot`+4 `copper_ingot`+2 `circuit`+2 `motor`; bConsumesPower, PowerUseW=60, InputSlots=8, OutputSlots=4,
    bStoresItems). Explicit ports for machines: input on -X, output on +X (cell offsets per grid kind; if too tricky leave
    Ports empty → all faces I/O works with the default rule). All functional blocks bConductive=true.
  - Icon ids: `block_wood, wall_wood, floor_wood, ceiling_wood, corner_wood, stairs_wood, slope_wood, frame, block_stone,
    wall_stone, floor_stone, ceiling_stone, corner_stone, stairs_stone, slope_stone, pipe, container, battery_large,
    battery_small, solar, refiner, assembler` (UI agent draws them). MeshCompletePath / Partial / Frame material paths
    point to `/Game/Construction/...` assets. `ExoBlocks::SelfTests`.
  - Hardcoded/legacy `ExoBuilding` registry (Stage 4) stays compiling for old code; UI/Agent GRID/3 must migrate to
    `ExoBlocks`.

## 5. Sim modules (Agent POWER / Agent INDUSTRY) — pure functions, tested headless

Implement per header docs. **Power** (`ExoPowerNetwork.cpp`): components among completed conducting blocks via cell
adjacency (use `S.CellToBlock`), solar using `Env.SunDirWorld` and panel world normal (`S.Rotation * Block.LocalRot * Up`),
consumers `bRequestPower ? (RequestedPowerW>0?RequestedPowerW:Def.PowerUseW) : 0`, batteries modes/limits, line loss,
per-block `bPowered/OutPowerW/InPowerW/ChargeW/DischargeW/ChargeWh` and structure totals (`TotalGenW, TotalUseW,
TotalChargeW, TotalDischargeW, StoredWh, CapacityWh, BalanceW`). **Industry** (`ExoIndustry.cpp` + registry):
recipes per doc: refiner recipes for all 7 ores (2–3 ore → 1 ingot, 3–6 s, 25–40 W), assembler recipes `gear` (1
iron_ingot, 2 s, 20 W), `wire` (1 copper_ingot → 2 wire, 2 s, 20 W), `steel_plate` (2 iron_ingot, 3 s, 25 W), `circuit`
(1 gold_ingot + 2 wire, 4 s, 30 W), `motor` (1 gear + 2 wire + 1 steel_plate, 5 s, 35 W). Machine tick sets
`bRequestPower`, `RequestedPowerW`, state, progress, consumes/produces items atomically; input slots accept only valid
items (InputItems holds ore/ingredients; output machine products). **Item network**: ports rule (explicit or all 6 faces
for bStoresItems/bIsPipe blocks), adjacency connections, transfer per tick with deterministic order, filters,
`AreBlocksConnected`. SelfTests functions in each file.

## 6. `UExoBuildComponent` new API (Agent GRID) — used by UI/HUD (Agent UI) & tools (Agent CRAFTING)

Keep class name & attachment on PC (`PC->GetBuildSystem()`), `OnBuildStateChanged` delegate. Replace old API with:
`EnterBuildMode(FName BlockId)`, `ExitBuildMode()`, `IsInBuildMode()`, `GetSelectedBlockId()`,
`EExoBuildAlign GetAlignMode() const`, `SetAlignMode/ CycleAlignMode(int32 Dir=1)`,
`int32 GetGridKind() const` (0 Big / 1 Small — grid of new structure / display), `ToggleGridKind()`,
`EExoBuildSnap GetSnapMode() const` (enum in header: AutoFace, Face, Edge, Corner, Center, Free), `CycleSnapMode(int32 Dir=1)`,
`bool IsHorizontalSnapEnabled() const`, `ToggleHorizontalSnap()`,
`RotateYaw(int32 Steps=1)` (+90° * steps; negative = reverse), `RotatePitch(int32 Steps=1)`, `RotateRoll(int32 Steps=1)`,
`NudgeYaw(float Degrees)` (fine, e.g. +5°), `ResetPreviewRotation()`,
`FVector GetPreviewLocationCm() const`, `FQuat GetPreviewRotation() const`, `float GetPreviewYawDeg() const`,
`int32 GetTargetStructureId() const` (0 = new structure), `FIntVector GetPreviewCell() const`,
`bool IsPreviewValid() const`, `FString GetPreviewInvalidReason() const`, `void ConfirmPlacement()`,
`bool TryMalletHit(AExoPlayerController* PC)` (finds block under crosshair ≤320 cm via subsystem TraceBlock, if
Progress<100 & player has tool_mallet → SendRequest(UpgradeBlock), returns true even if server will reject).
Ghost preview: structure actor-like preview ISM/mesh at preview transform using BlockDef mesh (frame/full) with
`M_Con_FrameGhost`/valid-green-ish tint (or ghost material), red if invalid; validity = placement cell free on target
structure (or new structure area clear near player), distance ≤700 cm, player has at least 1 unit of any required
ingredient (frame placement rule). Tick: when in build mode compute aim trace from camera (terrain collision ≤700 cm,
plus subsystem TraceBlock for snapping to blocks), update preview; must support Surface/World/Structure/Free alignment
(first block) and rotations before placing. Placement (`ConfirmPlacement`) builds `FExoConRequest{PlaceBlock}` and calls
`Subsystem->SendRequest(PC, Req)`. Server `PlaceBlock`: validates, for new structures computes basis via
`ExoGrid::ComputeFirstBasis` for Surface/World/Free (Structure align requires target structure), creates structure,
adds block with Progress=0 consuming 1 unit of first ingredient from player inventory, merges structures if adjacent to
others; for existing structure validates free cells, adds block, consumes 1 unit, merges. Events: emit StructureSync blob
(after merge emit removed/merged). Server `UpgradeBlock` per §3 cost formula; on reaching 100 calls
`ExoPower::RebuildComponents` (+ `RebuildStructureGraph`), emits sync. `RemoveBlock` splits/reindexes, emits events.
`StructureActor` renders blocks into ISMs per (mesh, material stage): complete PBR colliding ISM (`QueryAndPhysics`,
BlockAll, WorldStatic); partial grey ISM (collision on); frame ghost ISM (no collision, translucent material). Remove
instances on block remove/update. Client `HandleEvent(StructureSync)`: import JSON (ExoConPersist::ImportStructureJson),
rebuild actor instances (simple: rebuild structure actor's ISMs from state when version changed). Client on first Tick in
world: if !authority → request sync (`PC->Server_ConSyncRequest()`, retry every 2 s until structures received / 5 s
timeout). Persistence: subsystem Tick on authority when world ready: once `ExoConPersist::Load(Sub, Manager->GetSaveSlot())`
after manager ready (if no manager → skip), dirty flag on mutations → throttled `ExoConPersist::Save` every 2 s + Deinitialize.

QA: `ExoBlocks` visuals handled by Agent UI/MP screenshots.

## 7. UI (Agent UI)

- **`UExoUISubsystem` additions** (header allowed edits): `void OpenControlPanel(int32 StructureId, int32 BlockIndex)`,
  `void CloseControlPanel()`, `bool IsControlPanelOpen() const`, `int32 GetControlPanelStructureId() const`,
  `int32 GetControlPanelBlockIndex() const`, `void SetControlPanelBlock(int32 BlockIndex)`;
  `EExoInventoryTab` unchanged. Control panel behaves like inventory modal: `IsGameplayInputBlocked` includes it; input
  mode GameAndUI cursor + focus widget; Escape priority: chat → control panel → inventory → pause; `IsHudVisible` stays.
  Widget factory `ExoUI::CreateControlPanelWidget(UExoUISubsystem*)` added to `ExoUIWidgets.h`, added/removed from
  viewport (ZOrder 22) in `SyncViewportWidgets`. Must not conflict with `OnGameKey_*` while open (I/B ignored or close? —
  ignore while control panel open).
- **`SExoControlPanel.cpp`**: dark glass window (≈ 1120×640·S, centered) using ExoUI; left sidebar: structure header
  (owner name from Profile? show structure Id, grid kind "Сетка 1 м / 0.25 м", power summary Gen/Use/Battery/Balance),
  list of functional blocks of the structure (name via `ExoBlocks::DisplayName`, state dot, current W) with selection
  (orange); right: selected block panel:
  - Solar: current output (W), max peak, structure gen/use/balance, state, On/Off toggle (`ToggleBlock`).
  - Battery: charge Wh / capacity Wh, % bar, charge/discharge W, mode chips (Авто / Заряд / Разряд → `SetBatteryMode`),
    structure summary, On/Off.
  - Refiner: input inventory grid (slots from block InputItems), output grid (OutputItems), current recipe name,
    progress bar %, time, power W, state label, On/Off.
  - Assembler: queue list (recipe ×count, progress bar for front, buttons ▲ ▼ ✕ → PrioritizeQueue/CancelQueue), recipe
    picker (from `ExoIndustry::Recipes()` assembler recipes — click adds `QueueRecipe` +1), input/output inventories,
    state, On/Off.
  - Container: storage grid (InputItems), filter cycler (`SetFilter`), On/Off not needed.
  - Conveyor: network info (connected blocks count/state).
  - Player inventory column (compact 8×6 grid of 48 slots from `UExoInventoryComponent`) — drag & drop between machine
    grids and player inventory → `MoveItem` requests (player inv = 2, block input/storage = 0, block output = 1); tooltip
    item names; items icons via `ExoUI::DrawItemIcon`; close button ×; ESC hint. All data read live from
    `UExoConstructionSubsystem::GetStructures/FindStructure/GetBlock` in OnPaint (cheap for small structures); hit rects in
    widget members like SExoInventory.
- **`SExoHud.cpp`**: build HUD panel → new hints: title block name + `Сетка: 1 м / 0.25 м` (getter `GetGridKind` / for target
  structure), `Выравнивание: По поверхности / По миру / По постройке / Свободно` (`GetAlignMode`), `Привязка: Авто / Грань /
  Угол / Ребро / Центр / Свободно` (+ `Гориз. привязка: Вкл/Выкл`), `Поворот: Yaw/Pitch/Roll` (`GetPreviewRotation`),
  key rows: `G` Сетка, `Tab` Выравнивание, `H` Привязка, `V` Гориз. привязка, `R/Shift+R` Yaw ±90°, `T` Pitch 90°, `Y`
  Roll 90°, `Z/Shift+Z` Yaw ±5°, `X` Сброс, `ЛКМ` Установить, `ПКМ` Выход; status green/red `GetPreviewInvalidReason`.
  Tick polls PC->WasInputKeyJustPressed for those keys when build mode active & not blocked → call component methods
  (Shift via `PC->IsInputKeyDown(EKeys::LeftShift)`). **Interaction prompt labels**: add `EExoInteractKind::UseBlock`
  ("Управление"/"Controls", key F) and `UpgradeBlock` (already; shows Info.KeyLabel "ЛКМ", action "Построить"/"Build"),
  ensure prompt shows for these. Remove old Stage 4 build hint keys (grid toggle etc. replaced).
- **`SExoInventory.cpp`**: Build tab loads blocks from `ExoBlocks::All()` (categories: "Деревянные"/"Каменные"/
  "Функциональные" chips; family tag like "Ступени"/"Стена"…; size text shows physical size for the active grid kind
  (Big = cells*1 m, Small = cells*0.25 m; use SizeCellsBig for preview? show both: "1×1×1 м · малая сетка 0.25 м" or just
  hint) ); cost from `ExoBlocks::CostFor(def, UI-selected grid kind)` and availability via Inventory->CountItem; 3D preview
  uses generic built-in cube/box previewer as before (optionally scale by size). Button "Выбрать" →
  `PC->GetBuildSystem()->EnterBuildMode(def.Id); UI->CloseInventory();` (keep working; grid kind is chosen in build mode).
  Craft tab auto-lists new recipes from ExoItems registry (no change needed except verify). Item icon ids new ones drawn
  in `ExoUIStyle.cpp` atlas/vector (gear, wire, circuit, motor, steel_plate, ingots gold/silver/uranium/cobalt/philonite,
  block icons: wall/floor/ceiling/corner/stairs/slope/pipe/container/battery_large/battery_small/solar/refiner/assembler —
  vector DrawIcon fallback acceptable if atlas too heavy; ensure `DrawItemIcon` returns distinct recognisable icons).

## 8. Multiplayer, persistence, tests (Agent MP)

- **PC RPCs** (`Character/ExoPlayerController.h/.cpp`): `UFUNCTION(Server, Reliable) void Server_ConRequest(const FExoConRequest& Req);`
  (validate sender, forward `UExoConstructionSubsystem::HandleRequestServer(this, Req)`), `UFUNCTION(Server, Reliable) void
  Server_ConSyncRequest();` (iterate structures → `PC->Client_ReceiveConEvent(StructureSync blob event)`), `UFUNCTION(Client,
  Reliable) void Client_ReceiveConEvent(const FExoConEvent& Event);` (forward `HandleEvent`), optional client->PC call
  helper static. On world ready client: `UExoConstructionSubsystem` handles sync request itself (call `PC->Server_ConSyncRequest`).
- **`UExoInventoryComponent` additions**: `bool ServerRemoveFromSlot(int32 Slot, int32 Count, FExoItemStack& OutTaken)`,
  `int32 ServerAddToSlotServer(int32 Slot, const FExoItemStack& Stack, bool bMergeSame)` (or reuse GrantItem), `void NotifyInventoryChanged()`;
  use in `HandleRequestServer(MoveItem)` (Agent GRID calls helpers — agree names: `ServerTakeFromSlot(int32 Slot, int32 Count, FExoItemStack& OutTaken)`,
  `ServerPutToSlot(int32 Slot, const FExoItemStack& Stack)` returning leftover count, `NotifyInventoryChanged()`).
- **Persistence** (`Construction/ExoConstructionPersistence.cpp`): JSON: `{version:1, nextId, structures:[{id,owner,
  access,origin,rotation,gridKind,blocks:[{index,def,cell,localRot,progress,enabled,batteryMode,chargeWh,machineState,
  currentRecipe,progressSeconds,progressTotal,input:[{id,count}],output:[...],queue:[{id,count}],filter}]}]}`; save
  atomically (tmp+move) to `Saved/WorldSaves/<slot>/structures.exost`; robust against corrupt/unknown def ids (skip block).
  `ExportStructureJson/ImportStructureJson` for net sync (same per-structure object).
- **`ExoConDemo`** console command on PlayerController (host/standalone): builds a small demo base right in front of the
  player on flat ground: a 3×1 wooden wall row + stone floor, solar panel, 2 batteries (large + small), container, refiner,
  assembler connected by pipes, with items in the refiner input (iron_ore ×8); grants debug items? (grants via inventory
  GrantItem on host for testing). Used by QA/screenshots; log summary.
- **Tests**: append "Stage 5: engineering" block at the END of `Tests/ExoSelfTestCommandlet.cpp` using the existing Check
  helper: call `ExoBlocks::SelfTests`, `ExoGrid::SelfTests`, `ExoPower::SelfTests`, `ExoIndustrySim::SelfTests`,
  `ExoItemNetwork::SelfTests`, `ExoItems::Stage5SelfTests`, plus your persistence roundtrip (export/import JSON equality)
  and inventory slot move helper tests. Each pass/fail line from agents becomes a Check (failure → Check(false, line)).
  Run `ExoSelfTest` (total count grows; must be 0 failures).
- **QA**: windowed 1920×1080 Medium `SkipMenu=1`: `-ExecCmds="ExoConDemo"` (and placement via BuildComponent keys/QA cvar?
  Agent MP may add QA cvars `Exo.Con.QA...` in its own files or use `ExoConDemo`), screenshots of base, control panel
  (solar/battery/refiner/assembler/container), craft tab new recipes, build tab new blocks, FPS with demo base; logs of
  power/machine/items; save & reload (structures.exost restored); docs `STAGE_5_AUDIT.md` (tests, screenshots, limitations,
  perf). Also verify existing Stage 1–4 selftests still pass (117+ checks).

## 9. Build / test env

Build: `$env:UE_SDKS_ROOT='D:\BuildTools'; & 'D:\Epic Games\UE_5.9\Engine\Build\BatchFiles\Build.bat' ExoWorldEditor Win64 Development "-Project=C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReload` (retry on transient errors / other agents' in-flight files; never edit others' files). Self-test: `UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput` (currently 117 checks, 0 failures). Windowed QA: `UnrealEditor.exe <uproject> "/Game/Maps/ExoWorld?SaveSlot=QAxxx&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=<log>`; input via `Scripts/game_input.py`/`Scripts/capture_window.py` or ctypes window messages; QA cvars on subsystems exist (`Exo.UI.*`). User-facing strings via `EXOLOC(Ru, En)`.
