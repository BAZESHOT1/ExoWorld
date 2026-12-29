# Stage 5.2 assets (Agent ASSETS) — components, advanced assembler, base panel, iron blocks, pipes, wind turbine

Everything here is procedural / CC0: Python (`numpy`, `PIL`) → glTF 2.0 → Unreal Engine 5.9 editor Python import.
No internet downloads, no hand-made binary art. All scripts are deterministic (fixed RNG seeds).

## Pipeline (run from the project root)

```powershell
# 1) tiling PBR textures -> SourceArt/Stage52/Textures (~13 s)
python Scripts\stage52\gen_stage52_textures.py
#    T_Comp{Metal,Dark,Carbon,PCB}_{D,N,ORM}.png (512^2) + T_Con_Concrete_{D,N,ORM}.png (1024^2)

# 2) meshes + manifests -> SourceArt/Stage52/Generated/{Components,Blocks} (~2.5 s)
python Scripts\stage52\gen_stage52_components.py     # 16 x SM_Comp_<id>.gltf + manifest_components.json
python Scripts\stage52\gen_stage52_blocks.py         # 10 x SM_Con_<name>.gltf + manifest_blocks.json
#    (optional --only SUBSTR on either generator)

# 3) UE import (idempotent, retries when another UE process holds the project)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\stage52\run_import.ps1
#    -> Scripts/stage52/import_report.json  (asset counts, per-mesh bounds/tris/slots, verification table, errors/warnings)

# 4) independent verification in a FRESH commandlet (reads persisted assets from disk)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 `
    -Script Scripts\stage52\verify_stage52_assets.py -LogName stage52_verify
#    -> Scripts/stage52/verify_report.json

# 5) optional offline QA contact sheets (software rasterizer, no UE needed) -> SourceArt/Stage52/qa_*_contact_sheet.png
python Scripts\stage52\render_stage52_preview.py
```

`run_import.ps1` wraps `Scripts\vegetation\run_ue_python.ps1` (`UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script=... -unattended -nop4 -nosplash -stdout -AllowCommandletRendering`), copies failed attempt logs to
`Saved/Logs/ExoWorld_stage52_import_attempt<N>.log`, and retries after 25 s when the editor commandlet exits non-zero
or the log reports a project lock. Fresh import ≈ 21 s inside the commandlet (~3.5 min incl. engine start);
repeat run ≈ 7 s (all textures/meshes reused by SHA-1, materials/MIs rebuilt/collision/Nanite re-applied).

## Files

| File | Purpose |
|---|---|
| `s52_common.py` | shared geometry helpers on top of `Scripts/construction/gen_construction_assets.py`: reuses `Builder, abox, obox, beam, cyl, tube, bolt, prism_xz`; adds smooth `sphere, torus, sweep_tube, loft, annulus, gear` with per-vertex normals, centring helpers and the glTF writer (`build_gltf`, mirrored space/winding identical to Stage 5). |
| `gen_stage52_textures.py` | 4 component texture sets + 1 concrete set: `CompMetal` (neutral brushed steel, tinted per MI), `CompDark` (neutral coated/cast surface, tinted per MI), `CompCarbon` (2×2 twill carbon weave, 8 tows/tile), `CompPCB` (green solder mask, 34 routed traces, gold pads/vias, silkscreen), `Con_Concrete` (blotches, aggregate, pores, hairline cracks). ORM = AO/Roughness/Metallic; normals DirectX (green-down). |
| `gen_stage52_components.py` | 16 component meshes `SM_Comp_<id>` (centred, +Z up, 10–25 cm, 300–3500 tris) + manifest. |
| `gen_stage52_blocks.py` | 10 block meshes `SM_Con_*` + manifest, with scripted validators (cell bounds, fill/stand rules, pipe port rings on face centres, turbine hub clearance, rotor radius 46 cm). |
| `import_stage52_assets.py` | UE import: textures (SHA-1 reuse), master `M_Comp_PBR` graph, 19 `MI_Comp_*`, new `MI_Con_Concrete` (child of existing `M_Con_Stone`), 16 + 10 static meshes (slot→MI mapping, collision, Nanite), verification pass (reloads packages from disk), `import_report.json`. |
| `verify_stage52_assets.py` | fresh-process verification of all assets on disk (bounds vs manifest, triangle counts, Nanite validity, MI params, slot assignment, collision readback) → `verify_report.json`. |
| `render_stage52_preview.py` | offline z-buffer rasterizer → `SourceArt/Stage52/qa_components_contact_sheet.png`, `qa_blocks_contact_sheet.png`. |
| `run_import.ps1` | retry wrapper around `run_ue_python.ps1`. |
| `import_report.json`, `verify_report.json` | results of the last runs. |

Source art: `SourceArt/Stage52/Textures/*.png`, `SourceArt/Stage52/Generated/Components/`, `SourceArt/Stage52/Generated/Blocks/`,
contact sheets `SourceArt/Stage52/qa_components_contact_sheet.png`, `qa_blocks_contact_sheet.png`.

## Mesh conventions (verified in UE by `verify_report.json`)

* **Units**: centimetres, `+X` forward, `+Y` right, `+Z` up. glTF export maps `(x, y, z) cm → (x, z, y)/100 m` and swaps
  winding; Interchange imports back to UE `(x, y, z) cm` — identical to the Stage 5 construction pipeline (bounds in UE
  match the generator/manifest within 0.05 cm, see `bounds_dev_cm` in `import_report.json`).
* **Components** (`/Game/Components/Meshes/SM_Comp_<id>`): bounding-box centre at the origin `(0,0,0)`, `+Z` up, size
  10.7–24.5 cm on the longest axis, 504–2796 tris. No simple collision (`collision = none`, `CTF_UseDefault`), same as tools.
  UV0 box mapping = 1 tile / 25 cm (0.04 UV/cm) for boxes and 4 tiles/m for curved primitives; the PCB top face is mapped
  0..1 to show the whole `T_CompPCB` pattern.
* **Blocks** (`/Game/Construction/Meshes/SM_Con_*`): authored in a 1 m cell in cell coordinates with the pivot `(0,0,0)` at
  the **cell min corner** (like `SM_Con_wood_block`, `SM_Con_pipe`, `SM_Con_assembler`), cm units, UV0 default construction
  mapping (boxes 1 UV/cm, cylinders 1 tile/m; concrete slab 0.045 UV/cm so the 1024² concrete reads at 60 cm scale).
  * `SM_Con_iron_sheathing`, `SM_Con_iron_frame`: fill the full `0..100` cube on all axes (construction family, scaled by
    `CellCm / 100` like wood/stone blocks).
  * `SM_Con_pipe_*`: geometry lives inside the `[0..100]^3` cell; flanges sit exactly on the cell faces:
    * `pipe_corner`: `+X` (100,50,50) ↔ `+Y` (50,100,50), quarter arc R=50 centred at (100,100,50); bbox x 33..100, y 33..100, z 33..67.
    * `pipe_t`: −X (0,50,50), +X (100,50,50), +Y (50,100,50); bbox x 0..100, y 33..100, z 33..67.
    * `pipe_x`: ±X and ±Y faces; bbox 0..100, 0..100, z 33..67.
    * `pipe_corner_t`: +X (100,50,50), +Y (50,100,50), +Z (50,50,100) via a dark spherical junction (r 13.6) at (50,50,50) + 3 arms; bbox 33..100 all axes.
    Each validator checks on the face plane: inner flange ring at r = 9.2 cm and outer ring at r = 17 cm around the face centre
    (same style as `SM_Con_pipe`: 22 cm hollow steel tube, orange 5 cm bolted flanges with 8 bolts, dark collars at r = 13.6).
  * `SM_Con_wind_turbine`: 1×1×2 m cell `(100,100,200)`, pivot at cell min corner. Geometry bbox `(19,19,0)..(81.4,81.0,198.3)`:
    concrete slab 62×62×8 at z 0..8, steel foundation flange + 6 anchor bolts, tapered 18-sided tower (r 11.6 → 4.9) on
    (50,50) from z 10.9 to 184.8, orange bands / dark collars, service door, junction box with green LED, nacelle
    x 38..79.5, y 40..60, z 183.4..196.2, rotor hub mount on the hub axis ending at **x = 81.4** at (y = 50, z = 185).
    The rotor hub is at **exactly (85, 50, 185)** facing `+X`; the rotor geometry's back plane is `x = -2.3` in rotor space
    (world x = 82.7), so the static turbine ends **1.3 cm in front of the rotor back** for all static vertices within 47 cm
    of the hub axis in the YZ plane (`checks.gap_cm = 1.3` in `manifest_blocks.json`; global max static x = 81.4).
  * `SM_Con_wind_turbine_rotor`: pivot = **hub centre (0,0,0)**; hub axis `+X`; 3 twisted blades in the YZ plane at 90° (up),
    210°, 330°, radius **46.0 cm** (`max sqrt(y²+z²) = 46.007`); x range −2.3 … +6.75 (dark back plate, white hub, orange
    spinner nose); white blade sections + orange tip sections. 874 tris, no Nanite, no collision.
  * `SM_Con_assembler_advanced`: 2×1×1 m cell `(200,100,100)`, bbox `(0,0,0)..(200,99.5,100)`; ports −X input frame (x 0..8) /
    +X output hatch (x 196..200), same convention as `SM_Con_assembler`.
  * `SM_Con_base_panel`: 1×1×1 m cell `(100,100,100)`, console geometry bbox `(16.37,14,0)..(97.8,86,99.4)` standing on z=0,
    slanted screen facing `+X`/up.

## Materials

* `/Game/Components/Materials/M_Comp_PBR` (master, opaque, StaticMesh + InstancedStaticMeshes + Nanite):
  `BaseColor = BaseColorTex.RGB * Tint`, `Normal = NormalTex`, `AO = ORMTex.R`, `Roughness = ORMTex.G * RoughnessScale`,
  `Metallic = ORMTex.B * MetallicScale`, `Emissive = EmissiveColor` (linear HDR). Compiles clean (214 pixel instructions, 4 samplers).
* `/Game/Components/Materials/MI_Comp_*` — 19 instances (glTF slot `Comp_<X>` → `MI_Comp_<X>`):

| MI | Texture set | Tint (linear) | Rough × | Metal × | Emissive (HDR) | Used for |
|---|---|---|---|---|---|---|
| `MI_Comp_Steel` | CompMetal | 0.62, 0.67, 0.74 | 1.00 | 1.00 | – | brushed blue-grey steel |
| `MI_Comp_SteelLight` | CompMetal | 0.86, 0.89, 0.93 | 0.72 | 1.00 | – | polished / zinc / chrome balls |
| `MI_Comp_DarkSteel` | CompDark | 0.24, 0.27, 0.32 | 0.90 | 1.00 | – | gunmetal housings, frames |
| `MI_Comp_Iron` | CompDark | 0.40, 0.36, 0.32 | 1.15 | 0.90 | – | raw iron |
| `MI_Comp_Copper` | CompMetal | 0.95, 0.48, 0.22 | 1.05 | 1.00 | – | windings, coils, pipes |
| `MI_Comp_Brass` | CompMetal | 0.86, 0.66, 0.26 | 0.95 | 1.00 | – | cages, trim rings, nuts |
| `MI_Comp_Gold` | CompMetal | 0.95, 0.76, 0.32 | 0.75 | 1.00 | – | PCB pads / pins |
| `MI_Comp_Cobalt` | CompMetal | 0.12, 0.30, 0.82 | 0.80 | 1.00 | – | composite plate edge/inlay |
| `MI_Comp_Plastic` | CompDark | 0.085, 0.09, 0.10 | 1.10 | 0.00 | – | black plastic / ICs |
| `MI_Comp_PlasticOrange` | CompDark | 0.96, 0.36, 0.06 | 1.00 | 0.00 | – | orange plastic flanges/horns/bobbin |
| `MI_Comp_PlasticWhite` | CompDark | 0.88, 0.89, 0.90 | 1.20 | 0.00 | – | white plastic |
| `MI_Comp_PCB` | CompPCB | 1, 1, 1 | 1.00 | 1.00 | – | PCB (traces, gold pads, drills) |
| `MI_Comp_Carbon` | CompCarbon | 0.30, 0.32, 0.36 | 1.00 | 1.00 | – | woven carbon composite |
| `MI_Comp_CrystalViolet` | CompDark | 0.36, 0.12, 0.72 | 0.55 | 0.00 | 2.4, 0.55, 7.2 | philonite crystal, ion ring |
| `MI_Comp_GlowCyan` | CompDark | 0.04, 0.30, 0.42 | 0.70 | 0.00 | 0.25, 3.6, 7.0 | energy cell indicator, philonite finial |
| `MI_Comp_GlowOrange` | CompDark | 0.45, 0.15, 0.02 | 0.70 | 0.00 | 8.0, 2.6, 0.25 | coil solder ends, LED, gyro band |
| `MI_Comp_GlowUranium` | CompDark | 0.08, 0.42, 0.30 | 0.60 | 0.00 | 0.35, 6.5, 4.0 | energy cell core (uranium cyan-green) |
| `MI_Comp_GlowBlue` | CompDark | 0.06, 0.16, 0.50 | 0.60 | 0.00 | 0.5, 1.8, 8.5 | ion thruster inner glow, satellite crystals |
| `MI_Comp_Rubber` | CompDark | 0.07, 0.07, 0.075 | 1.25 | 0.00 | – | rubber pads |

* `/Game/Construction/Materials/MI_Con_Concrete` — **new** instance, parent = existing `M_Con_Stone` (not modified), overrides
  `BaseColorTex/NormalTex/ORMTex` with the new `T_Con_Concrete_*`, Tint (1,1,1), RoughnessScale 1.0. Used only by the turbine slab.
* All other block slots reuse the existing `/Game/Construction/Materials/MI_Con_*` unchanged
  (`MetalPanel, MetalOrange, MetalDark, MetalLight, Copper, DeviceMetal, Rubber, LED_Green/Orange/Cyan/Red`).

## UE import details

* **Nanite**: ON for every mesh > 2000 tris (same rule as Stage 5): components `copper_coil, bearing, fasteners,
  gyro_stabilizer, ion_thruster` (5) and blocks `iron_sheathing, iron_frame, pipe_corner, pipe_t, pipe_x, pipe_corner_t,
  wind_turbine, assembler_advanced, base_panel` (9) = 14 meshes; `rotor` (874 tris) and the other 11 components are non-Nanite.
  `get_num_triangles(0)` on Nanite meshes returns the simplified fallback; `nanite_triangles` / `source_tris` are the true counts.
* **Collision** (written directly on `BodySetup.agg_geom`, headless-safe): components & rotor = none; blocks = one `KBoxElem`
  matching the mesh bounds (like `SM_Con_pipe` / wood frame / assembler). No convex hulls remain.
* **Idempotency**: textures & meshes are reused when their source SHA-1 is unchanged (meshes still get materials/collision/Nanite
  re-applied and are re-saved); master/MIs are rebuilt in place. Re-running produces identical results (0 errors, 0 warnings).
* **AlwaysCook**: `/Game/Components` and `/Game/Construction` are both in `Config/DefaultGame.ini` `DirectoriesToAlwaysCook`
  (already present in the tree, not edited by this pipeline).
* Existing `Content/Construction` assets are never written: only `MI_Con_Concrete`, `T_Con_Concrete_*` and the 10 new
  `SM_Con_*` meshes are new files there.

## Assets

### 16 components — `/Game/Components/Meshes/SM_Comp_<id>` (slot count / tris / size cm)

| id | description | tris | size (x,y,z) cm | slots |
|---|---|---|---|---|
| steel_plate | stacked brushed plates, rib, clamp bars, rivets, dark sub-plate | 504 | 22.4 × 17.0 × 3.8 | 3 |
| gear | 14-tooth spur gear, hub/bore collars, 5 lightening holes, timing mark | 1408 | 20.8 × 20.5 × 5.5 | 4 |
| wire | copper wire on orange spool (5 turns), axle caps, clamp, loose ends | 1966 | 16.4 × 12.0 × 13.7 | 6 |
| circuit | PCB (20×13 cm), 44-pin QFP, SOIC, crystal, capacitors, gold fingers, 1×4 header | 1384 | 20.0 × 13.1 × 3.2 | 5 |
| motor | finned motor, orange bell, keyed shaft, terminal box, mounting foot | 1548 | 22.2 × 12.8 × 17.2 | 6 |
| metal_pipe | hollow pipe 24 cm, orange bolted flanges, dark collar, inner plugs | 1416 | 24.0 × 15.2 × 15.2 | 4 |
| metal_grid | 22×23.4 cm grating: frame, 14 lattice bars, fasteners, lift handles | 1120 | 22.0 × 23.4 × 2.9 | 4 |
| copper_coil | 7-turn copper winding on orange bobbin, ferrite core, leads, label, lug | 2366 | 14.9 × 12.2 × 14.1 | 6 |
| bearing | outer/inner races, 10 balls, brass cage, chamfer lips | 2376 | 16.0 × 16.0 × 3.3 | 3 |
| fasteners | tray, 2 hex bolts, 2 screws, 2 nuts + washers, 2 flat washers, cap nut | 2080 | 20.0 × 13.3 × 7.7 | 7 |
| servo_drive | finned motor + gearbox + orange cross servo horn, connectors, LEDs, flanges | 1526 | 23.4 × 11.8 × 11.9 | 7 |
| energy_cell | glowing uranium core in ribbed steel cage, copper terminals, bolts, label | 1228 | 10.7 × 10.7 × 20.7 | 7 |
| composite_plate | woven carbon plate, cobalt frame + diagonal inlay, pad, bolts, rubber feet | 684 | 24.5 × 16.6 × 3.0 | 5 |
| philonite_core | violet crystal + 2 satellite shards in kinked-bar cage, brass rings/caps | 1752 | 10.2 × 10.4 × 21.0 | 6 |
| gyro_stabilizer | 3 nested gimbal rings (steel/copper/brass) on posts, base, glowing core | 2620 | 21.9 × 18.0 × 19.6 | 8 |
| ion_thruster | copper-coiled reactor, violet glow ring, hollow flared nozzle, pipes, saddle | 2796 | 24.0 × 17.2 × 17.2 | 9 |

### 10 blocks — `/Game/Construction/Meshes/`

| asset | tris | UE bounds min → max (cm) | Nanite | collision | materials |
|---|---|---|---|---|---|
| `SM_Con_iron_sheathing` | 4284 | (0,0,0) → (100,100,100) | on | box (100³) | MetalDark, MetalPanel, MetalLight |
| `SM_Con_iron_frame` | 5008 | (0,0,0) → (100,100,100) | on | box (100³) | MetalPanel, MetalDark, MetalLight |
| `SM_Con_pipe_corner` | 2976 | (33,33,33) → (100,100,67) | on | box (own bounds) | MetalPanel, MetalOrange, MetalDark |
| `SM_Con_pipe_t` | 2984 | (0,33,33) → (100,100,67) | on | box | MetalPanel, MetalDark, MetalOrange |
| `SM_Con_pipe_x` | 3704 | (0,0,33) → (100,100,67) | on | box | MetalPanel, MetalDark, MetalOrange |
| `SM_Con_pipe_corner_t` | 3308 | (33,33,33) → (100,100,100) | on | box | MetalPanel, MetalDark, MetalOrange |
| `SM_Con_wind_turbine` | 3132 | (19,19,0) → (81.4,81.0,198.3) | on | box (62.4×62×198.3) | Concrete, MetalDark, MetalLight, MetalPanel, MetalOrange, Rubber, LED_Green, LED_Red |
| `SM_Con_wind_turbine_rotor` | 874 | (−2.3,−40.24,−23.69) → (6.75,40.24,46.0) | off | none | MetalLight, MetalOrange, MetalDark |
| `SM_Con_assembler_advanced` | 6416 | (0,0,0) → (200,99.5,100) | on | box (200×99.5×100) | MetalDark, DeviceMetal, LED_Orange, LED_Cyan, MetalOrange, MetalLight, Rubber, LED_Green, LED_Red, Copper |
| `SM_Con_base_panel` | 3184 | (16.37,14,0) → (97.8,86,99.4) | on | box (81.43×72×99.4) | MetalDark, MetalOrange, Rubber, DeviceMetal, MetalLight, LED_Cyan, LED_Orange, LED_Green, LED_Red, Copper |

## Verification results (last runs)

* `import_report.json`: fresh import after deleting all Stage 5.2 assets → 15 textures, 1 master, 20 MIs, 26 meshes,
  14 Nanite on, 26/26 verified OK, **0 errors, 0 warnings**; repeat run → all 26 meshes and 15 textures reused, 0/0.
* `verify_report.json` (fresh editor commandlet reading from disk): `/Game/Components` = 12 textures + 20 materials + 16 meshes;
  26/26 meshes OK with exact triangle counts, bounds deviation ≤ 0.05 cm vs manifest, 20/20 material instances OK with persisted
  parent/tint/roughness/metallic scale/HDR emissive/texture parameters; `M_Comp_PBR` compiles (214 pixel instructions, 4 samplers);
  `MI_Con_Concrete` parent `M_Con_Stone` with `T_Con_Concrete_*` textures.
* Note on fresh-import verification: inside the importing commandlet a newly imported non-Nanite mesh can report a reduced
  triangle count before its package is reloaded; `verify_stage52_assets.py` runs in a fresh process and the import script's
  verification step reloads each saved package first (`reload_packages`), so both report the persisted asset.

## Limitations / notes

* No in-engine (windowed UE) screenshot of the new meshes was taken by this pipeline — the Stage 5.2 QA windows belong to
  other agents and C++ was being edited concurrently. `SourceArt/Stage52/qa_*_contact_sheet.png` are offline rasterizations
  of the generated glTF (preview colours, no textures/normal maps); actual UE materials add the tiling textures, roughness/
  metallic response and HDR emissive glow, so colours are close but not pixel-identical.
* Component meshes have no collision and no LODs beyond LOD0 (they are small world-model picks / held-view items).
  Nanite is enabled for the 5 components > 2000 tris; their non-Nanite fallback is engine-simplified (e.g. ion_thruster
  2796 → 2249 tris fallback, true LOD0 2796).
* `SM_Con_iron_frame` and the pipe fittings use a single box collision equal to the mesh bounds (matching the existing
  `SM_Con_pipe` / frame convention), so players cannot walk through the frame cells; this follows the Stage 5 pipeline.
* `SM_Con_wind_turbine` rotor blades sweep beyond the 1×1×2 m cell above the nacelle (radius 46 cm around z=185 reaches
  z=231 cm); this is inherent to the contract values (hub at (85,50,185), radius 46) and is rendered by the rotor ISM.
* `M_Comp_PBR` has no parallax/POM/WPO and no per-instance UV scale parameter (UV scale is authored in the meshes).
* The carbon weave / PCB / concrete textures tile; UV scales were chosen per mesh type (see conventions) to avoid obvious
  repetition at small object scale.
