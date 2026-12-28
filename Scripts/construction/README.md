# Stage 5 construction & industrial assets (Agent BLOCKS)

Procedural high-poly meshes, tiling PBR textures, UE materials and the block registry for the
engineering construction system. Everything is generated deterministically from code (numpy/PIL)
and imported by UE editor Python into `/Game/Construction` (in `DirectoriesToAlwaysCook`).

## Pipeline (run from the project root)

```powershell
# 1) tiling PBR texture sets (7 sets x D/N/ORM) -> SourceArt/Construction/Textures (~30 s)
python Scripts\construction\gen_construction_textures.py

# 2) glTF 2.0 meshes + manifest -> SourceArt/Construction/Generated (~3 s)
python Scripts\construction\gen_construction_assets.py
#    optional: --only wood_wall   --out <dir>

# 3) UE 5.9 import (textures, masters, MIs, meshes, Nanite, collision) -> (interactive/powershell -ExecutionPolicy Bypass)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 `
    -Script Scripts\construction\import_construction_assets.py -LogName con_import
#    uses UnrealEditor-Cmd -run=pythonscript -AllowCommandletRendering (make sure no other UE editor holds the project)
#    idempotent: unchanged textures/meshes are reused (sha1), materials/MIs are rebuilt; report: SourceArt/Construction/import_report.json

# 4) block registry (C++): Source/ExoWorld/Construction/ExoBlockRegistry.cpp (ids, names, sizes, costs, flags, ports, selftests)
```

Visual QA: `ExoConDemo` (MP) builds a 14-block base from the registry; screenshot of the rendered base is in
`SourceArt/Construction/qa_con_demo_blocks.png` (windowed `-game`, QAblocks slot, screenshot of the running game).

## Files

| File | Purpose |
|---|---|
| `gen_construction_textures.py` | `T_{WoodPlanks,WoodFrame,StoneBrick,MetalPanel,DeviceMetal,SolarCells,Rubber}_{D,N,ORM}.png` (1024², WoodPlanks & StoneBrick 2048²). Normal maps are DirectX (green-down), ORM = AO/Roughness/Metallic. |
| `gen_construction_assets.py` | 25 glTF meshes + `Generated/manifest_generated.json` (tris, slots, bounds, collision mode, nanite flag). |
| `import_construction_assets.py` | UE import + material graph builder + Nanite/collision setup + `import_report.json`. |
| `../../Source/ExoWorld/Construction/ExoBlockRegistry.cpp` | `ExoBlocks` API: 16 wood/stone construction blocks + 7 functional devices. |

## Mesh conventions

* Authoring/UE space: centimetres, **+X forward, +Y right, +Z up**, pivot (0,0,0) = **min corner** of the block's
  physical box (matches `FExoStructure` cell min corner). glTF export maps `(x, y, z) cm -> (x, z, y) / 100 m`
  (Interchange imports glTF `(gx, gy, gz)` as UE `(gx, gz, gy) * 100 cm`, verified against the vegetation report) and
  swaps winding so triangles stay CCW-outward in glTF space.
* UV0: per-part planar box/cylinder mapping in **metres (1 UV = 1 m)** so textures tile per metre; solar cell tops map
  one cell to 0..1. Slots are named after the texture set (`WoodPlanks`, `MetalPanel`, `SolarCells`, `LED_Green`, ...).
* Construction family (scaled by `CellCm / 100` in the renderer, authored in a 1 m cell):
  `SM_Con_{wood,stone}_{block,wall,floor,ceiling,corner,stairs,slope,frame}`, `SM_Con_pipe`.
  wall = Y 41..59, floor = Z 0..16, ceiling = Z 84..100, corner = 25×25×100, stairs = 4×25 cm, slope = wedge z 2..98.
* Functional family (authored at real size, renderer scale 1.0): `SM_Con_container` 100³, `SM_Con_battery_large` 100³,
  `SM_Con_battery_small` 25×25×50, `SM_Con_solar_panel` 200×100×25, `SM_Con_refiner` 200×100×100,
  `SM_Con_assembler` 200×100×100.
* Tools: `SM_Tool_Mallet` (~47 cm), `SM_Tool_Pickaxe` (~68 cm), pivot at grip base.

## UE assets

* `/Game/Construction/Textures/T_*` – 21 textures.
* `/Game/Construction/Materials/` – 8 masters: `M_Con_{Wood,Stone,Metal,Solar,Device,Rubber}` (opaque PBR, params
  `BaseColorTex`, `NormalTex`, `ORMTex`, `Tint`, `RoughnessScale`, `EmissiveColor`; usage flags StaticMesh +
  InstancedStaticMeshes + Nanite), `M_Con_GreyClay` (partial stage, grey 0.36–0.38 / rough 0.85 / metal 0),
  `M_Con_FrameGhost` (frame stage, translucent two-sided orange (1.0, 0.43, 0.06), opacity 0.38, no emissive).
* `/Game/Construction/Materials/MI_Con_*` – 15 instances: `WoodPlanks`, `WoodFrame`, `StoneBrick`, `MetalPanel`,
  `MetalOrange`, `MetalDark`, `MetalLight`, `Copper`, `DeviceMetal`, `SolarCells`, `Rubber`, `LED_Green`,
  `LED_Orange`, `LED_Cyan`, `LED_Red` (painted steel shades reuse the neutral `MetalPanel` texture via `Tint`).
* `/Game/Construction/Meshes/SM_Con_*`, `/Game/Construction/Meshes/SM_Tool_*` – 25 static meshes:
  * materials assigned per slot (`MI_Con_*`), 1 LOD;
  * **Nanite ON for every mesh > 2000 triangles** (13 meshes; the real triangle count is `nanite_triangles`, the
    non-Nanite fallback may be simplified by the engine);
  * collision (set on `BodySetup.agg_geom` + `collision_trace_flag`, because the headless commandlet has no
    `StaticMeshEditorSubsystem`; the auto-generated convex hull from Interchange is cleared):
    box meshes get one simple `KBoxElem` = own bounds (full cell cube, wall 18 cm slab, floor/ceiling slab, 25×25 post,
    functional footprint incl. solar 200×100×25 and small battery 25×25×50); stairs & slopes use
    `CTF_UseComplexAsSimple` (walkable steps/ramp, no convex hull); tools have no collision.

## Block registry (`ExoBlockRegistry.cpp`)

23 definitions (`ExoBlocks::All()`), RU/EN names & descriptions, `EXOLOC` category labels. Costs (total material per
complete block, grid kind 0 = Big 1 m / 1 = Small 0.25 m):

| Category | Ids | Size Big / Small | CostBig | CostSmall |
|---|---|---|---|---|
| Wood | `wood_block`, `wood_wall`, `wood_floor`, `wood_ceiling` | (1,1,1) / (1,1,1) | 4 plank | 2 plank |
| Wood | `wood_corner`, `wood_stairs`, `wood_slope`, `wood_frame` | (1,1,1) / (1,1,1) | 3 plank + 1 stick | 1 plank + 1 stick |
| Stone | `stone_block`, `stone_wall`, `stone_floor`, `stone_ceiling` | (1,1,1) / (1,1,1) | 12 stone | 4 stone |
| Stone | `stone_corner`, `stone_frame` | (1,1,1) / (1,1,1) | 8 stone | 4 stone |
| Stone | `stone_stairs`, `stone_slope` | (1,1,1) / (1,1,1) | 10 stone | 4 stone |
| Functional | `conveyor` (Pipe, bIsPipe) | (1,1,1) / (1,1,1) | 2 frame + 1 iron_ingot | 1 frame |
| Functional | `container` (27 slots, filter All) | (1,1,1) / (4,4,4) | 4 frame + 4 plank + 2 iron_ingot | same |
| Functional | `battery_large` (2000 Wh, 500/500 W) | (1,1,1) / (4,4,4) | 4 iron_ingot + 4 copper_ingot + 2 wire + 2 frame | same |
| Functional | `battery_small` (250 Wh, 80/80 W) | (1,1,1) / (1,1,2) | 1 iron_ingot + 2 copper_ingot + 1 wire + 1 frame | same |
| Functional | `solar_panel` (500 W peak) | (2,1,1) / (8,4,1) | 4 frame + 6 copper_ingot + 2 circuit + 4 wire | same |
| Functional | `refiner` (40 W, 6/4 slots) | (2,1,1) / (8,4,4) | 4 frame + 6 iron_ingot + 4 copper_ingot + 2 circuit + 1 motor | same |
| Functional | `assembler` (60 W, 8/4 slots) | (2,1,1) / (8,4,4) | 4 frame + 8 iron_ingot + 4 copper_ingot + 2 circuit + 2 motor | same |

All blocks are `bConductive`. Refiner/assembler expose explicit item ports: input on the back face (−X, input only)
and output on the front face (+X, output only) — `(0,0,0)/−X` and `(1,0,0)/+X` on the Big grid, `(0,0,0)/−X` and
`(7,0,0)/+X` on the Small grid (offsets outside a grid's footprint are skipped by the item network). Conveyor,
container, batteries and solar panel keep the default all-face ports (container applies its filter).

`ExoBlocks::SelfTests` (9 checks, run by `ExoSelfTest`): unique ids/Find, family completeness, exact cost tables +
all ingredients resolve in `ExoItems`, functional flags/params, explicit ports on both grids, icon ids, material/mesh
paths, localized lookups and grid-kind dispatch.

## Limitations / notes

* Nanite fallback meshes (non-Nanite rendering path) may be simplified by the engine; `get_num_triangles(0)` reports
  the fallback, `nanite_triangles` / `source_tris` are the true counts.
* `EditorStaticMeshLibrary` collision helpers are no-ops in the headless commandlet; the import script writes the
  BodySetup directly (simple box element / complex-as-simple flag), verified by re-reading `BodySetup.agg_geom`.
* Material graph is intentionally simple (no parallax/POM, no WPO); LED strips use an HDR emissive parameter.
* Sun-facing normal maps are DirectX-style; if a normal map looks inverted in-engine, flip `flip_green_channel` on
  `T_*_N` in `configure_texture` (not needed as authored).
