# Stage 6.0 — Building blocks quality, seamless wall merge, new blocks (plates, doors, garage door, window, mech)

Agent: **BLOCK-GEN**. No git commits. Scope: block registry, pure merge logic, structure actor rendering, UI icons,
F-prompts for doors, asset scripts + Content assets, selftests. Mech joint **logic** (joint tick, render groups of the
moving heads/rods, persistence) is owned by **MECH-JOINTS**; this agent ships the definitions + meshes + conventions.

## 1. New block definitions (`Construction/ExoBlockRegistry.cpp`, appended after `hydro_generator`; existing 44 defs untouched)

| Id | RU / EN | Family / Category | Big cells | Small cells | CostBig | CostSmall | Mass kg / Vol cm³ | Mesh (complete) | Icon |
|---|---|---|---|---|---|---|---|---|---|
| `plate_wood` | Деревянная плита / Wood Plate | Plate / Construction | 1×1×1 | 4×4×4 | plank ×2 | plank ×1 | 26 / 120 000 (floats) | `SM_Con_plate_wood` | `block_plate_wood` |
| `plate_stone` | Каменная плита / Stone Plate | Plate / Construction | 1×1×1 | 4×4×4 | stone ×4 | stone ×2 | 265 / 120 000 (sinks) | `SM_Con_plate_stone` | `block_plate_stone` |
| `plate_metal` | Металлическая плита / Metal Plate | Plate / Construction | 1×1×1 | 4×4×4 | steel_plate ×2 | steel_plate ×1 | 190 / 120 000 (sinks) | `SM_Con_plate_metal` | `block_plate_metal` |
| `door_wood` | Деревянная дверь / Wood Door | Door / Construction | 1×1×2 | 4×4×8 | plank ×4, stick ×1, fasteners ×1 | plank ×2, stick ×1 | 55 / 2 000 000 | `SM_Con_door_wood` (+ `_leaf`) | `block_door_wood` |
| `door_metal` | Металлическая дверь / Metal Door | Door / Construction | 1×1×2 | 4×4×8 | steel_plate ×3, metal_grid ×1, fasteners ×2 | steel_plate ×1, fasteners ×1 | 130 / 2 000 000 | `SM_Con_door_metal` (+ `_leaf`) | `block_door_metal` |
| `garage_door` | Гаражные ворота / Garage Door | GarageDoor / Construction | 3×1×3 | big-grid only (`bBigGridOnly`, no CostSmall) | steel_plate ×8, metal_grid ×4, motor ×1, wire ×2, fasteners ×6 | — | 420 / 9 000 000 | `SM_Con_garage_door` (+ `_leaf`) | `block_garage_door` |
| `glass_window` | Окно / Window | Window / Construction | 1×1×1 | 4×4×4 | glass ×1, steel_plate ×1 | glass ×1 | 95 / 200 000 | `SM_Con_glass_window` | `block_window` |
| `mech_rotor` | Ротор / Rotor | Rotor / Control | 1×1×1 | 4×4×4 | steel_plate ×2, motor ×1, circuit ×1, wire ×2 | steel_plate ×1, motor ×1, circuit ×1, wire ×1 | 48 / 1 000 000 | `SM_Con_mech_rotor` (+ `SM_Con_mech_rotor_head`) | `block_rotor` |
| `mech_piston` | Поршень / Piston | Piston / Control | 1×1×1 | 4×4×4 | steel_plate ×2, motor ×1, wire ×1, fasteners ×2 | steel_plate ×1, motor ×1, fasteners ×1 | 42 / 1 000 000 | `SM_Con_mech_piston` (+ `SM_Con_mech_rod`) | `block_piston` |
| `mech_hinge` | Шарнир / Hinge | Hinge / Control | 1×1×1 | 4×4×4 | steel_plate ×1, motor ×1, fasteners ×2, wire ×1 | steel_plate ×1, motor ×1, fasteners ×1 | 38 / 1 000 000 | `SM_Con_mech_hinge` (+ `SM_Con_mech_hinge_head`) | `block_hinge` |

Registry total: 44 → **54** definitions (Construction 20 → 27, Control 2 → 5, functional 24 → 27). All blocks are
`bConductive = true` (existing power convention). Doors, garage door and window are non-functional Construction blocks
(no power/storage/ports) like walls. Mech blocks are functional Control devices with no power/items (`bFunctional=true`,
`PowerUseW=0`); MECH-JOINTS owns their runtime behaviour and may extend flags in `ExoConstructionTypes.h`.

Enum families `Plate, Door, GarageDoor, Window, Rotor, Piston, Hinge` were appended to `EExoBlockFamily` by MECH-JOINTS
(shared contract; this agent did not edit `ExoConstructionTypes.h`).

Framed window id (`glass_window`) contains `glass`, so the interior lighting probe treats it as sky-transparent. It is
rendered like `glass_block`/`glass_wall`: complete stage keeps the mesh's own materials (`Glass → M_Con_Glass`,
`MetalDark → MI_Con_MetalDark`), `bNoShadow` ISM (no shadow casting), box collision from mesh bounds (solid, watertight
cell occupancy like any construction block).

## 2. Wall merge (`Construction/ExoBlockMerge.h/.cpp` + `AExoStructureActor`)

Pure, world-free logic (`ExoBlockMerge::ComputeRuns(const FExoStructure&, TArray<FRun>&, TArray<uint8>& Handled)`):

* **Merge classes** (material × shape, id based, deterministic):
  * `WoodBlock` <- `wood_block`, `StoneBlock` <- `stone_block`, `MetalBlock` <- `iron_sheathing` → flush cube, runs along **X, Y, Z**.
  * `WoodWall` <- `wood_wall`, `StoneWall` <- `stone_wall` → flush 18 cm slab, runs along **X and Z** in one Y plane.
  * `WoodPlate` <- `plate_wood`, `StonePlate` <- `plate_stone`, `MetalPlate` <- `plate_metal` → flush 12 cm slab, runs along **X and Z** in one Y plane (plate = vertical panel in the XZ plane, thickness 12 cm along Y, centred Y 44..56 cm; yaw 90° via block rotation is NOT merged — falls back to legacy mesh).
  * `WoodFloor` <- `wood_floor`, `StoneFloor` <- `stone_floor` → flush 16 cm slab (Z 0..16), runs along **X and Y** in one Z plane.
  * `WoodCeiling` <- `wood_ceiling`, `StoneCeiling` <- `stone_ceiling` → flush 16 cm slab (Z 84..100), runs along **X and Y** in one Z plane.
  * Everything else (`corner, stairs, slope, frame, pipe, glass_block, glass_wall, glass_window, doors, garage_door, mech_*, wheels, tracks, functional devices`, unknown old-save ids) is **never merged**.
* **Eligibility**: complete (`Progress >= 100`), identity `LocalRot` (|W| ≥ 0.9995), footprint 1×1×1 cells on the structure grid. Frame (0) and partial (1..99) stages keep legacy meshes + grey clay / ghost materials.
* **Algorithm**: candidates sorted lexicographically by cell; for each class (enum order) → each allowed axis (X, Y, Z) → each unhandled candidate that has no unhandled same-class candidate at `Cell - Axis` (run start), extend along `+Axis` while the next cell holds an unhandled same-class candidate. Runs of length ≥ 2 are emitted and marked; every remaining candidate is emitted as a length-1 run at the end (Axis 0). Deterministic: same snapshot → identical runs/order.
* **Rendering** (`ExoStructureActor.cpp`): each run (including length 1) becomes **ONE** ISM instance of the flush per-cell mesh (`SM_Con_merge_{cube,wall,plate,floor,ceiling}`, 12 triangles, exact full-cell bounds, bevel 0 → zero gaps) scaled by `(Size.X, Size.Y, Size.Z) * CellCm/100`, positioned at `Start * CellCm`, with a seamless material `MI_Con_Merge_*`. Blocks covered by a handled run are skipped in the per-block loop; partial/frame/rotated/non-mergeable blocks keep the legacy path.
* **Seamless material** `M_Con_Merge` (triplanar, built by `import_block_assets.py`): `P = (WorldPosition - ObjectPositionWS) * 0.01` gives structure-origin-relative coordinates in metres (identical for every ISM instance of the actor → texture continuous across blocks and runs, independent of instance scale, no stretched UVs, no swimming when the actor moves); box projection weights from `|VertexNormalWS|^4`; samples the existing tileable 1 m PBR sets (`T_WoodPlanks`, `T_StoneBrick`, `T_MetalPanel` D + ORM) three times and blends. Normal map is intentionally not sampled (flat normal) to keep the graph simple/robust; AO/Roughness/Metallic come from the ORM maps. Instances: `MI_Con_Merge_WoodPlanks`, `MI_Con_Merge_StoneBrick`, `MI_Con_Merge_MetalPanel`, `MI_Con_Merge_MetalDark` (all `Tint`/`RoughnessScale` tunable).
* **Collision**: merged-run ISM is created with `bCollision = true`; the mesh's single box collider (`BodySetup` box from bounds: 100×100×100 / 100×18×100 / 100×12×100 / 100×16×100) scales with the instance transform → one solid box covering every merged cell. Run count is exposed as `AExoStructureActor::GetMergedRunCount()` (a 5-wall row = 1 instance instead of 5).
* **Fallback**: if `SM_Con_merge_*` or `MI_Con_Merge_*` is missing, merge classes are treated as unavailable and the block renders through the legacy mesh path (nothing disappears). Because single blocks are rendered through the merge mesh too, a lone plate/floor/block looks identical to a merged run.

Legacy quality note: existing wood/stone/block/wall/floor/ceiling complete blocks are replaced visually by the flush + triplanar PBR look; stairs/slopes/corners/frames/inventory meshes keep their old geometry and `MI_Con_*` PBR materials (no new textures were required — the 1 m tileable D/ORM sets from Stage 5 are reused).

## 3. Doors, garage door, window — meshes & animation conventions

All construction-family meshes are authored in **cell centimetres** (1 m per cell) with the min-corner pivot and scaled by
`CellCm/100` (Big 1.0, Small 0.25). From door `MeshCompletePath` the actor derives the leaf path by inserting `_leaf`
before the `.` (`SM_Con_door_wood_leaf`, `SM_Con_door_metal_leaf`, `SM_Con_garage_door_leaf`).

* **Door frame** (`SM_Con_door_wood`, `SM_Con_door_metal`, 100×100×200 cm box): two jambs X 0..8 / 92..100, Y 38..62,
  header Z 192..200, threshold Z 0..5. Opening X 8..92, Z 5..192. Imported with **no collision** (visual only).
* **Door leaf** (`SM_Con_door_wood_leaf`, `SM_Con_door_metal_leaf`): pivot on the hinge axis at the bottom of the hinge
  edge; leaf spans X 0..82 cm (width), Y −3..3 (thickness), Z 0..186 (height). The actor places it at block-local
  `(9, 50, 5)` cm and swings it about local +Z by **−100° × open01** (0 = closed → leaf covers X 9..91 in the opening,
  1 = open → swung aside toward −Y). Movable `UStaticMeshComponent` per complete door block, box collision from bounds;
  collision enabled while `open01 < 0.25`, disabled when more open (player can pass). Animation ~0.35 s constant speed.
* **Garage frame** (`SM_Con_garage_door`, 300×100×300 cm box): side tracks X 0..14 / 286..300 (Y 38..62), header/drum box
  X 0..300, Y 34..66, Z 282..300, inner guide strips, drive motor box under the header (X 256..284, Z 262..282), drive
  shaft and orange stripes. Imported with **no collision** (visual only).
* **Garage leaf** (`SM_Con_garage_door_leaf`): authored at the block min corner pivot; 4 sectional steel panels
  X 15..285, Y 42.5..57.5, Z 0..280, MDARK seams, RUBBER bottom seal, MORANGE band, 4 glazed portholes on both faces.
  Roll-up animation: Z scale `1 → 0.08`, translation Z `0 → 282*0.92` cm (anchored at the 282 cm lintel, collapses
  upward into the header), ~1.0 s constant speed; collision enabled while `open01 < 0.25` (box from leaf bounds).
* **State & interaction**: server open state = `FExoBlockInstance::bEnabled` (**false = open**, true = closed); toggling
  reuses the existing `EExoConRequestType::ToggleBlock` → `HandleToggleBlock` (no subsystem change was needed; persists
  automatically). `ComputeVisualHash` includes `bEnabled` for Door/GarageDoor so a toggle triggers a sync rebuild; the
  leaf keeps its last open fraction in `DoorOpenByBlock` and animates to the new target; on first spawn the leaf is
  placed directly at the authoritative pose. `Stage4/ExoInteraction.cpp`: aiming at a complete door/garage block shows
  `[F] Открыть / Закрыть` (`Open / Close`) + block name (mallet hint appended); `Execute` sends `ToggleBlock` via
  `UExoConstructionSubsystem::SendRequest` instead of opening a control panel.
* **Window** (`SM_Con_glass_window`, 100×100×100 cm): steel frame Y 39..61, glass pane Y 46..54 (Glass slot), cross
  mullions, protruding sill Y 36..64, latch. Box collision from bounds; complete stage keeps mesh materials, no shadow.
* Mech devices are drawn statically by the structure actor as normal functional-block ISMs (base mesh = `MeshCompletePath`,
  box collision, scale 1 on both grids). Their moving parts are MECH-JOINTS' render groups — conventions in §5.

## 4. Assets: scripts & outputs

* `Scripts/construction/gen_block_assets.py` — pure Python glTF generator (reuses `gen_construction_assets.py` helpers),
  outputs 21 glTF files into `SourceArt/Construction/Generated/` + `manifest_blocks.json` (runs in ~0.5 s, bounds checks):
  * merge tiles: `SM_Con_merge_cube` (12 tris), `_wall`, `_plate`, `_floor`, `_ceiling` (12 tris each, flush bevelled-0 boxes, slot `Merge`);
  * plate previews: `SM_Con_plate_wood` (440 tris), `SM_Con_plate_stone` (308), `SM_Con_plate_metal` (936);
  * doors: `SM_Con_door_wood` (396), `SM_Con_door_metal` (608), `SM_Con_door_wood_leaf` (648), `SM_Con_door_metal_leaf` (1488);
  * garage: `SM_Con_garage_door` (962), `SM_Con_garage_door_leaf` (1540);
  * window: `SM_Con_glass_window` (564);
  * mech: `SM_Con_mech_rotor` (1528), `SM_Con_mech_rotor_head` (1056), `SM_Con_mech_piston` (1184), `SM_Con_mech_rod` (628),
    `SM_Con_mech_hinge` (1148), `SM_Con_mech_hinge_head` (972). Hard-surface detail: bolted housings, stator drum + fins,
    clevis cheeks with bearing bosses, tie rods, hazard-orange bands, glands/ports.
* `Scripts/construction/import_block_assets.py` — headless UE Python (`.\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\construction\\import_block_assets.py -LogName block_import`):
  builds `M_Con_Merge` + `MI_Con_Merge_*`, imports all 21 meshes to `/Game/Construction/Meshes/`, assigns `MI_Con_*`/`M_Con_Glass`
  slots (see `SLOT_MAT`), sets collision (`box` from bounds for merge tiles, plates, window, leaves, mech; `none` for door/garage
  frames), Nanite off, writes `SourceArt/Construction/block_import_report.json`.
* No new textures/materials besides `M_Con_Merge` + 4 instances.
* UI icons (`UI/ExoUIStyle.cpp` `DrawIcon`, vector fallback on the standard slot tile): `block_plate_wood`, `block_plate_stone`,
  `block_plate_metal`, `block_door_wood`, `block_door_metal`, `block_garage_door`, `block_window`, `block_rotor`, `block_piston`,
  `block_hinge`. Build menu is data-driven by `Category` (plates/doors/garage/window → Construction, mech → Control).

## 5. Mech mesh conventions for MECH-JOINTS (exact paths, pivots, axes)

| Def | Base mesh (`MeshCompletePath`) | Moving mesh (existing `RotorMeshPath` field) | `RotorOffsetCm` | `RotorAxis` (block-local) |
|---|---|---|---|---|
| `mech_rotor` | `/Game/Construction/Meshes/SM_Con_mech_rotor.SM_Con_mech_rotor` | `/Game/Construction/Meshes/SM_Con_mech_rotor_head.SM_Con_mech_rotor_head` | (50, 50, 50) | (1, 0, 0) |
| `mech_piston` | `/Game/Construction/Meshes/SM_Con_mech_piston.SM_Con_mech_piston` | `/Game/Construction/Meshes/SM_Con_mech_rod.SM_Con_mech_rod` | (100, 50, 50) (rod port on +X face) | (1, 0, 0) (extension axis) |
| `mech_hinge` | `/Game/Construction/Meshes/SM_Con_mech_hinge.SM_Con_mech_hinge` | `/Game/Construction/Meshes/SM_Con_mech_hinge_head.SM_Con_mech_hinge_head` | (50, 50, 50) | (0, 1, 0) (tilt axis; head face along +X) |

* All mech meshes are authored in **centimetres, 1 m cell, scale 1 on both grids** (like lamps/pilot seat), base meshes
  with min-corner pivot (0,0,0). `RotorMaxRadPerSec = 0` for all three (the actor's wind/hydro rotor tick ignores them;
  MECH-JOINTS drives their motion).
* **Rotor**: base = mounting plate X 0..10 + stator drum (axis +X through y=z=50) + fins + gland. Head mesh pivot is at
  the rotor axis centre = cell centre; it spans X −14..+35 around the pivot, radius 34 (flange/bolt circle radius 25,
  6 bolts, orange ring). Render at `BaseXf * Rotate(Axis=(1,0,0), angle)` with base offset (50,50,50) cm — identical in
  form to the existing `ComputeRotorBaseTransform` / `ComputeRotorInstanceTransform` helpers.
* **Piston**: base = actuator housing X 0..10 / 86..96 caps, body 30..70 in Y/Z, tie rods, orange band, rear lugs (Y 12..90),
  rod guide collar on the **+X face centred at cell-space (100, 50, 50)**. Rod mesh pivot = rod base (0,0,0), collar
  X 0..15 r 17, rod X 15..93 radius 11, rod end eye X 87..100 (pin along Y at X 94). Place rod at cell-local (100, 50, 50)
  (scaled by block/mesh scale) with axis (1,0,0) and **scale X = extension_cm / 100** (extension in mesh cm, 0 = retracted
  inside the housing, 100 = one metre out).
* **Hinge**: base = mounting plate X 0..12 + motor housing (orange band) + two clevis cheeks (Y 22..28 / 72..78, X 12..66,
  Z 28..72) with bearing bosses on the axis Y through cell-space **(50, 50, 50)** (bosses Y 18..31 / 69..82, radius 18.5).
  Head mesh pivot = (0,0,0) = cell centre; hub drum along Y ±22 (caps ±24.5), arm +X 0..36, flange X 36..44 (±22 Y/Z),
  nose to X 52. Rotate the head about **local Y** (β) at offset (50,50,50): positive rotation tilts the +X head toward −Z
  (pitch down), ±90° allowed; MECH may expose X/Y/Z axis choice but Y is the authored default.
* The static base ISMs are already emitted by `AExoStructureActor` (family not in the old rotor condition → no duplicate
  spinning instance from the wind/hydro rotor path). MECH render groups should add the head/rod instances only.

## 6. Selftests / build

* `ExoBlocks::SelfTests` updated: 54 unique/lookup-able defs, category counts (Construction 27, Control 5, functional 27,
  non-vehicle 48), icon list (54), plus a new Stage 6.0 check for the 10 new defs and mech `RotorMeshPath/RotorOffsetCm/RotorAxis`
  conventions.
* `ExoBlockMerge::SelfTests` (wired in `Tests/ExoSelfTestCommandlet.cpp` as suite `blockmerge`): class/path/axis mapping;
  empty + single block; runs of 3 and 5; wood/stone mix split; gap and door splits; door in wall row; vertical Z runs;
  2×2 floor / ceiling Y row; plate runs (4 wood, stone singleton, 3 metal along Z); perpendicular/different-plane walls;
  block beam along Y + iron_sheathing; partial/frame/rotated/unknown/glass_window/mech_rotor fallback; mixed grid cell
  spacing; determinism (6 checks).
* `Tests/ExoSelfTestCommandlet.cpp` counts 44 → 54 updated (registry count, category table +10 entries, category counts).

## 7. Performance notes

* A straight N-cell wall/floor/plate row = 1 ISM instance instead of N (draw calls + per-instance transform cost drop;
  merge meshes are 12 tris vs 264–2000+ tris of the legacy detailed meshes, so even single blocks are much cheaper).
* `M_Con_Merge` costs 6 texture samples + ~30 ALU ops per pixel, no Nanite, opaque, no shadow trickery; it replaces the
  legacy single-sample master on merged blocks. Rotated/partial/frame blocks stay on legacy materials.
* Door/garage leaves are individual movable components (1 per complete door block, ~a handful per base), tick only while
  transitioning (`bDoorAnimating`), tick disables itself once settled when no rotors/wheels/tracks/motion are active.

## 8. Unverified / tuning items

* No windowed/editor visual run by this agent: in-game look of the triplanar `M_Con_Merge` (projection weights, AO/rough
  from ORM, no triplanar normal map) and the flush seams after import should be checked visually by the integrator.
* `SourceArt/Construction/block_import_report.json`: `ok = true`, 21 meshes, 4 merge instances, 0 errors, 0 warnings;
  `M_Con_Merge` compiled (`compile_errors = []`, 3 samplers, 236 pixel instructions / 147 vertex instructions). Collision
  read-back: merge tiles / plates / leaves / window / mech = 1 box each; door & garage frames = none (0 boxes). Actual
  in-engine shading still needs a visual check (windowed Editor screenshot) — not done by this agent.
* Build/selftest status at hand-off: all BLOCK-GEN translation units (`ExoBlockRegistry.cpp`, `ExoBlockMerge.cpp`,
  `ExoStructureActor.cpp`, `ExoInteraction.cpp`, `ExoUIStyle.cpp`, `ExoSelfTestCommandlet.cpp`) compile with 0 errors.
  The full `ExoWorldEditor` link + headless `ExoSelfTest` run was blocked at hand-off by other agents' in-flight
  compilation errors in `Water/ExoWaterRenderer.cpp`, `Water/ExoWaterAtmosphere.cpp`, `WorldGen/ExoWorldGenerator.cpp`
  (not touched by this agent). The integrator must re-run the Editor build and `ExoSelfTest` once those are green; the
  expected registry/commandlet totals are 54 defs (see §6).
* Door swing direction (−Y, −100°) and garage roll-up (Z-scale collapse under the 282 cm lintel) are authored choices;
  hinge side is the −X jamb for both doors (LocalRot yaw mirrors the whole block around the cell min corner).
* `M_Con_Merge` uses WorldPosition − ObjectPositionWS: textures rotate with the actor when a dynamic structure rotates
  (slight swim during rotation); static bases are unaffected.
* Door leaves rely on the frame ISM having no collision and the leaf carrying the collision; when open, only the jambs
  are non-colliding (player can walk through the 84 cm doorway). Mallet dismantle / upgrade of door blocks uses the
  existing cell-box trace, unchanged.
* Mech head/rod rendering, joint behaviour and driver UI are MECH-JOINTS' scope; only base meshes are visible until their
  render groups land (defs carry `RotorMeshPath/RotorOffsetCm/RotorAxis` as listed in §5).
