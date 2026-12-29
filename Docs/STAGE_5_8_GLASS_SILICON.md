# Stage 5.8 — Glass blocks + silicon chain (soil → sand → silicon → glass / microchips / processors)

Agent: **GLASS-SILICON** (content). No git commits were made.

User request (RU): «Добавь блоки стекла. Добавь возможность выработки материалов из земли и песка (из песка получается кремний - материал для крафта стекла и еще нескольких продвинутых компонентов, например микросхем)».

## 1. End-to-end chain

```
dig soil / sand (bare hands or any tool; existing EExoMaterial::Soil/Sand dig drops)
  soil x2 --refiner (refine_soil, 2 s, 20 W)--> sand x1
  sand x2 --refiner (refine_silicon, 3 s, 25 W)--> silicon x1
  silicon x2 --assembler (asm_glass, 3 s, 25 W)--> glass x1
  silicon x2 + wire x1 --assembler (asm_solar_cell, 3 s, 25 W)--> solar_cell x2
  gold_ingot x1 + wire x2 + silicon x1 --assembler (asm_circuit, 4 s, 30 W)--> circuit x1 (Микросхема / Circuit)
  silicon x2 + circuit x1 + wire x2 --advanced assembler (asm_processor, 8 s, 50 W)--> processor x1
  glass x2 (big) / glass x1 (small) --mallet--> glass_block
  glass x1 --mallet--> glass_wall
  circuit (microchip) is required by the existing advanced recipes: asm_servo_drive, asm_energy_cell,
  asm_philonite_core, asm_gyro_stabilizer, asm_ion_thruster (and the new asm_processor)
```

Dig drop mapping was **already present** and needed no change: `ExoWorldManager.cpp` `ItemIdForRemovedMaterial()` maps `EExoMaterial::Soil -> "soil"`, `EExoMaterial::Sand -> "sand"` (plus stone/ores); Stage 5.5 spills them as real `AExoItemPickupActor` chunks (`SM_Chunk_soil` / `SM_Chunk_sand`, see `ExoPickupsSelfTest`). The pickaxe description already says bare hands can dig loose soil and sand, so both inputs are obtainable from the first minute.

## 2. New items (`Stage4/ExoItemRegistry.cpp`)

All are `EExoItemCategory::Component`, stack 99, no `SM_Comp_*` world mesh (dropped instances use the existing tinted-cube pickup fallback, like ingots). Icons are vector glyphs in `UI/ExoUIStyle.cpp` (`DrawIcon`) drawn on the standard rounded slot tile (no atlas cell needed).

| Id | RU | EN | IconId | Mass kg | Tint (RGB) | Role |
|---|---|---|---|---|---|---|
| `silicon` | Кремний | Silicon | `silicon` | 1.2 | 0.56, 0.64, 0.76 | refiner product from sand; feedstock for glass, solar cells, microchips, processors |
| `glass` | Стекло | Glass | `glass` | 0.8 | 0.56, 0.84, 0.86 | assembler product from silicon; glass block/wall ingredient |
| `solar_cell` | Кремниевый фотоэлемент | Photovoltaic Cell | `solar_cell` | 0.25 | 0.16, 0.30, 0.62 | silicon-based power component (assembler, 2 per craft) |
| `processor` | Процессор | Processor | `processor` | 0.4 | 0.30, 0.56, 0.92 | top-tier silicon component (advanced assembler), ready for future automation/vehicle recipes |

Item registry total: 51 → **55** (`ExoItems::All().Num()`). Existing item ids, order and the 13 player crafting recipes are unchanged; no player hand recipe was added (all new production is machine-based).

## 3. Recipes (`Construction/ExoIndustryRegistry.cpp`)

All existing recipes keep their ids, order and ingredients, except `asm_circuit` which now additionally needs `silicon x1` (machine, time, power, output unchanged). New recipes are appended inside their machine groups; overall order: 9 refiner, 12 regular assembler, 7 rare advanced assembler.

| Id | RU name | EN name | Machine | Inputs | Output | Time s | Power W | Status |
|---|---|---|---|---|---|---|---|---|
| `refine_soil` | Промывка грунта | Soil Washing | `refiner` | soil ×2 | sand ×1 | 2.0 | 20 | new (appended after the 7 ore recipes) |
| `refine_silicon` | Восстановление кремния | Silicon Reduction | `refiner` | sand ×2 | silicon ×1 | 3.0 | 25 | new |
| `asm_glass` | Стекло | Glass | `assembler` | silicon ×2 | glass ×1 | 3.0 | 25 | new |
| `asm_solar_cell` | Кремниевый фотоэлемент | Photovoltaic Cell | `assembler` | silicon ×2 + wire ×1 | solar_cell ×2 | 3.0 | 25 | new |
| `asm_circuit` | Микросхема | Circuit | `assembler` | gold_ingot ×1 + wire ×2 + **silicon ×1** | circuit ×1 | 4.0 | 30 | modified (silicon added) |
| `asm_processor` | Процессор | Processor | `assembler_advanced` | silicon ×2 + circuit ×1 + wire ×2 | processor ×1 | 8.0 | 50 | new |

Recipe totals: 23 → **28** = 9 refiner + 12 regular assembler (`RecipesForBlock(assembler) = 12`) + 7 rare advanced (`RecipesForBlock(assembler_advanced) = 19`, `AssemblerRecipes() = 19`). Recipe API / UI pickers are data-driven (`ExoIndustry::RecipesForBlock`, `RecipeName`, `GetRecipeIngredients`), so the new rows appear automatically in the refiner / assembler / advanced assembler panels with RU/EN names, ingredient icons and counts; no widget code was changed.

Known balance/design note: `solar_cell` and `processor` are new craftable components; no existing block cost or existing rare recipe was altered (so existing saves, QA demo queues and old test expectations for the 6 rare recipes remain valid). `circuit` (Микросхема / Circuit) is the silicon-based microchip and is already consumed by 5 advanced recipes (`asm_servo_drive`, `asm_energy_cell`, `asm_philonite_core`, `asm_gyro_stabilizer`, `asm_ion_thruster`) plus `asm_processor`, and by the `assembler_advanced` (2), `solar_panel` (2), `base_panel` (2), `pilot_seat` (1), `refiner` (2), `assembler` (2) and drill recipes.

## 4. Glass blocks (`Construction/ExoBlockRegistry.cpp`, `ExoConstructionTypes.h`)

New enum value `EExoBlockFamily::Glass` appended at the end of `EExoBlockFamily` (after `Track`; additive only, no existing values changed).

| Id | RU | EN | Family / Category | Cells Big / Small | CostBig | CostSmall | Mass kg | Vol cm³ | IconId | Mesh |
|---|---|---|---|---|---|---|---|---|---|---|
| `glass_block` | Стеклянный блок | Glass Block | Glass / Construction | (1,1,1) / (1,1,1) | glass ×2 | glass ×1 | 1300 | 1,000,000 | `block_glass` | `SM_Con_glass_block` |
| `glass_wall` | Стеклянная стена | Glass Wall | Glass / Construction | (1,1,1) / (1,1,1) | glass ×1 | glass ×1 | 420 | 180,000 | `wall_glass` | `SM_Con_glass_wall` |

Both are non-functional solid construction blocks: `bFunctional=false`, `bConductive=true` (all completed blocks conduct power in the current power model; documented simplification), no storage/ports/power, dry-mass density above water (they sink). Descriptions state that glass lets light through and casts no shadow. Block registry total: 39 → **41** definitions; Construction category 18 → **20**.

## 5. Glass visuals (`ExoStructureActor.*`, scripts, Content)

* **Generator**: `Scripts/construction/gen_glass_assets.py` (reuses the Stage 5 primitives from `gen_construction_assets.py`; does not touch `manifest_generated.json`). Outputs `SourceArt/Construction/Generated/SM_Con_glass_block.gltf` (572 tris), `SM_Con_glass_wall.gltf` (264 tris), `manifest_glass.json`. Authoring: 1 m cell, min-corner pivot; `glass_block` = bevelled full glass cube (1.2..98.8 cm, slot `Glass`) inside a 12-beam 4.8 cm steel edge frame (slot `MetalDark`); `glass_wall` = 18 cm glass slab (Y 41..59) in a steel perimeter frame with a central mullion.
* **Importer**: `Scripts/construction/import_glass_assets.py` (headless UE Python via `Scripts/vegetation/run_ue_python.ps1`, log `Saved/Logs/ExoWorld_glass_import.log`, report `SourceArt/Construction/glass_import_report.json`). Builds `/Game/Construction/Materials/M_Con_Glass`, imports both meshes into `/Game/Construction/Meshes/`, assigns `Glass -> M_Con_Glass`, `MetalDark -> MI_Con_MetalDark`, simple box collision from bounds (100×100×100 / 100×18×100), Nanite OFF for both translucent meshes.
* **Material `M_Con_Glass`**: Translucent, two-sided, Default Lit, translucency lighting mode **Surface Forward Shading** (`TLM_SurfacePerPixelLighting`), usage flags StaticMesh + InstancedStaticMeshes, Nanite off. BaseColor `Tint` (0.55, 0.82, 0.84, cyan-green); Opacity = `lerp(OpacityCore 0.24, OpacityEdge 0.72, Fresnel)` → clear centre, brighter rim (reads as glass from grazing angles); Roughness 0.06, Metallic 0, Specular 0.85. No refraction (keeps the material robust with Lumen/SSR/TSR and ISM sorting).
* **Block visuals** (`Construction/ExoStructureActor.cpp/.h`):
  * `ExoConVisuals::IsConstructionFamily` now includes `Glass` so the meshes scale by grid cell size (Big ×1.0, Small ×0.25) like wood/stone.
  * Complete glass blocks use the mesh's own materials (`UseMaterialPath` stays empty) instead of a stage override; partial stage (1..99) still shows `M_Con_GreyClay`, frame stage (0) shows `M_Con_FrameGhost`.
  * `GetOrCreateIsm(..., bool bNoShadow = false)` gained a no-shadow variant (key includes the flag). Complete glass ISMs are created with `bNoShadow = true` → `SetCastShadow(false)` + `bCastDynamicShadow(false)`; collision remains `QueryAndPhysics` / `WorldStatic` (solid glass), so players collide with and can strike/stand on glass. No shadows are cast by glass (light passes through; avoids dark opaque VSM translucent shadows).
  * Glass instances share one ISM per mesh (all glass blocks in a structure), so no per-block sorting is attempted; block is a single closed bevelled cube with a 2-sided material.

## 6. Icons / UI

* `UI/ExoUIStyle.cpp` (`DrawIcon`): added vector glyphs `silicon` (faceted crystal cluster), `glass` (tilted pane with shine strokes), `solar_cell` (3×2 framed panel), `processor` (chip with pins + die), `block_glass` (isometric glass cube outline with reflections), `wall_glass` (upright framed pane). These are drawn on the existing rounded slot-tile fallback of `DrawItemIcon` (same path as `block_iron` etc.); the procedural icon atlas was not extended. No `SExo*` widget code was touched — recipes, items and build-menu tiles are data-driven.

## 7. Persistence / compatibility

* No persistence code or snapshot layout was changed (`ExoConstructionPersistence.cpp` untouched). Items and blocks are referenced by `FName` id in inventories, queues and structures, so saves with existing ids continue to load.
* New ids are appended; existing block/recipe/item ids keep their meaning. `asm_circuit` now needs 1 silicon for new cycles (a cycle already running in a save keeps its `CurrentRecipe` id and finishes).
* Structures with `glass_block` / `glass_wall` store only the def id + cell/rot/progress like any other block; unknown def ids in old builds are skipped defensively as before.

## 8. Self-tests added / updated

* `Stage4/ExoItemRegistry.cpp` (`ExoItems::Stage5SelfTests`): item count 51 → 55; new check for the 4 silicon-chain items (Component category, IconId == id, RU name, non-empty description, positive mass, stack 99, no WorldMeshPath).
* `Construction/ExoIndustry.cpp` (industry selftests): recipe counts 28 = 9/12/7; `FindRefinerRecipe(soil/sand)`; refiner table extended; `asm_circuit` now 3 ingredients; exact regular/rare tables extended with `asm_glass`, `asm_solar_cell`, `asm_processor`; API matrix counts 9/12/19; `AssemblerRecipes` order/count 19 with `RecipesProducing(glass/processor)`; unit tests for `asm_circuit` supply silicon; missing-input test now supplies silicon as the last missing ingredient.
* `Construction/ExoBlockRegistry.cpp` (`ExoBlocks::SelfTests`): 41 defs; category counts (Construction 20, 21 functional); vehicle `None` part count 35; icon table + count 41; glass costs in the exact cost table; new check **6b** for `glass_block` / `glass_wall` (family/category, RU/EN names, mesh/icon, 1×1×1 cells, solid non-functional conductive flags, no power/storage/ports, costs, mass/buoyancy, sinking).
* `Tests/ExoSelfTestCommandlet.cpp`: item counts 55 (twice), recipe counts 28 (9/12/7), exact recipe tables (circuit + silicon, asm_glass, asm_solar_cell, asm_processor), recipe API counts 9/12/19, `IsRefinerInput(soil/sand)`, `IsAssemblerIngredient(silicon/solar_cell)`, block registry 41, category table + counts (41 defs, Construction 20), physical mass check 41 defs.

## 9. Build / selftest status

* Asset generation: `python Scripts\construction\gen_glass_assets.py` → OK (`SM_Con_glass_block` 572 tris, `SM_Con_glass_wall` 264 tris, bounds/pivot checks OK). Headless UE Python import `Scripts\vegetation\run_ue_python.ps1 -Script Scripts\construction\import_glass_assets.py -LogName glass_import` → exit 0, `M_Con_Glass` compiled with 0 errors, both meshes imported with slots `Glass -> M_Con_Glass`, `MetalDark -> MI_Con_MetalDark`, box collision (100×100×100 / 100×18×100), Nanite off. Tracked assets: `Content/Construction/Materials/M_Con_Glass.uasset`, `Content/Construction/Meshes/SM_Con_glass_block.uasset`, `Content/Construction/Meshes/SM_Con_glass_wall.uasset` (Content/Construction is tracked in git; no user-pack dirs touched); sources: `SourceArt/Construction/Generated/SM_Con_glass_*.gltf`, `manifest_glass.json`, `SourceArt/Construction/glass_import_report.json`.
* Editor build (UE 5.9, `Build.bat ExoWorldEditor Win64 Development ... -WaitMutex -FromMsBuild -NoHotReload`): **Succeeded** (final `Result: Succeeded`; `Binaries\Win64\UnrealEditor-ExoWorld.dll` relinked at 23:50:25). Several earlier build attempts failed only on concurrent agents' half-written files (`ExoConstructionTypes.h`, `ExoBaseSummary.*`, `ExoConstructionSubsystem.cpp`, `ExoCineLook.cpp`); retried until their edits settled — none of the final errors were in this agent's files.
* Headless selftest (`UnrealEditor-Cmd.exe ... -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`, log `Saved/Logs/selftest_glass.log`, run 23:50): **`Self-test finished: 638 checks, 5 failures`**. All 5 remaining failures are `Stage 5.8 dynamics` physics checks owned by the concurrent ExoDyn agent (`ExoDyn::SelfTests` in `Construction/ExoBaseSummary.cpp`), e.g. free tumbling in air, 50-deg slope sliding, OBB water-plane clipping, sloped water plane, structure-vs-structure landing. This agent's suites are green:
  * `Stage 5 blocks selftests: 14 passed, 0 failed` (incl. new glass check)
  * `Stage 5 industry selftests: 53 passed, 0 failed`
  * `Stage 5 crafting selftests: 12 passed, 0 failed` (incl. 4 silicon-chain items, 55 items total)
  * `Stage 5.2/5.8 data`: items 55 / player recipes 13; industry recipes 28 (9/12/7); recipe API matrix (refiner 9, assembler 12, advanced 19, container 0), `AssemblerRecipes` 19, `RecipesProducing(ion_thruster/glass/processor/solar_cell)` 1/1/1/1; blocks 41; categories Construction 20 / Storage 6 / Production 3 / Energy 4 / Control 2 / Movement 6; all 41 defs positive mass/buoyancy.
  * Baseline before this stage was 626 checks; total is now 638 (the extra checks include the ExoDyn agent's new dynamics checks). No failure in any glass/silicon/recipe/block/item/crafting check.

## 11. Files changed

* `Source/ExoWorld/Stage4/ExoItemRegistry.cpp` — 4 new component items + item selftest count/check (55 items).
* `Source/ExoWorld/Construction/ExoIndustryRegistry.cpp/.h` — 5 new recipes, `asm_circuit` + silicon, header comment.
* `Source/ExoWorld/Construction/ExoBlockRegistry.cpp/.h` — `glass_block`, `glass_wall` + selftests/counts.
* `Source/ExoWorld/Construction/ExoConstructionTypes.h` — additive `EExoBlockFamily::Glass` enum value only.
* `Source/ExoWorld/Construction/ExoStructureActor.cpp/.h` — Glass scale family, no-shadow complete glass ISM (`GetOrCreateIsm(..., bNoShadow)`), comments.
* `Source/ExoWorld/UI/ExoUIStyle.cpp` — 6 vector icon glyphs in `DrawIcon` (`silicon`, `glass`, `solar_cell`, `processor`, `block_glass`, `wall_glass`).
* `Source/ExoWorld/Construction/ExoIndustry.cpp` — selftest updates (counts, tables, circuit inputs, API indices).
* `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` — item/recipe/block/category count and table updates.
* `Scripts/construction/gen_glass_assets.py`, `Scripts/construction/import_glass_assets.py` — new asset generator/importer.
* `SourceArt/Construction/Generated/SM_Con_glass_block.gltf`, `SM_Con_glass_wall.gltf`, `manifest_glass.json`; `SourceArt/Construction/glass_import_report.json`.
* `Content/Construction/Materials/M_Con_Glass.uasset`, `Content/Construction/Meshes/SM_Con_glass_block.uasset`, `Content/Construction/Meshes/SM_Con_glass_wall.uasset`.
* `Docs/STAGE_5_8_GLASS_SILICON.md` — this document.

## 10. Unverified / notes

* In-game look of glass (opacity/rim brightness under the project's Lumen/TSR/SSR settings, translucency sorting with overlapping glass blocks, no-shadow look indoors) was **not** visually verified in a windowed session (not allowed for this agent); material compiled with 0 errors and reported stats (1768 pixel instructions, 5 samplers) are in `SourceArt/Construction/glass_import_report.json`.
* UI layout of the new recipe rows in the refiner / assembler / advanced assembler panels and build-menu tile icons (`block_glass`, `wall_glass`) was not screenshot-verified; they are driven by the existing data-driven lists.
* Balance numbers (2 soil → 1 sand, 2 sand → 1 silicon, 2 silicon → 1 glass, 2 glass per 1 m glass block) are first-pass and may need tuning after playtesting.
* `solar_cell` and `processor` are craftable but not yet required by any existing block/recipe (no existing recipe/cost was changed beyond `asm_circuit`).
* `bConductive = true` for glass: glass participates in the power network as a conductor because the current power model treats every completed construction block as conductive.
