# Stage 5.4 assets (Agent ASSETS) — Pilot Seat block mesh (`SM_Con_pilot_seat`)

Procedural CC0 model of the "Pilot Seat" / «Кресло пилота» control chair for mobile bases (rovers, tracked /
walker / spider-leg vehicles). Pure Python (numpy) → glTF 2.0 → UE 5.9 editor Python import; deterministic, no
downloads, no hand-made binary art. Reuses the Stage 5.2 helper library and construction material palette 1:1.

## Pipeline (run from the project root)

```powershell
# 1) generate the mesh + manifest + offline preview sheet (~1 s, no UE needed)
python Scripts\stage54\gen_pilot_seat.py
python Scripts\stage54\render_pilot_seat_preview.py
#    -> SourceArt/Stage54/SM_Con_pilot_seat.gltf
#    -> SourceArt/Stage54/manifest_pilot_seat.json
#    -> SourceArt/Stage54/qa_pilot_seat_contact_sheet.png

# 2) import into UE (idempotent; wraps Scripts/vegetation/run_ue_python.ps1, retries on editor locks)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\stage54\run_import.ps1
#    -> Content/Construction/Meshes/SM_Con_pilot_seat.uasset  (/Game/Construction/Meshes/SM_Con_pilot_seat)
#    -> Scripts/stage54/import_report.json

# 3) independent verification in a FRESH editor commandlet (reads the persisted asset from disk, imports nothing)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 `
    -Script Scripts\stage54\verify_stage54_assets.py -LogName stage54_verify
#    -> Scripts/stage54/verify_report.json
```

`run_import.ps1` calls `Scripts/vegetation/run_ue_python.ps1`
(`UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script=... -unattended -nop4 -nosplash -stdout -AllowCommandletRendering`),
copies failed-attempt logs to `Saved/Logs/ExoWorld_stage54_import_attempt<N>.log`, retries after 25 s on
lock/non-zero exit and fails fast on deterministic script errors (`[Exo54] FINISHED WITH n ERRORS`).

## Files

| File | Purpose |
|---|---|
| `gen_pilot_seat.py` | Builds `SM_Con_pilot_seat` on top of `Scripts/stage52/s52_common.py` (+ `Scripts/construction/gen_construction_assets.py` primitives `abox, obox, beam, cyl, tube, bolt, prism_xz`): base plate, pedestal, bucket seat, backrest, harness, armrests/joysticks/display, keypad console, footrest; validates bounds/cell/tris/palette; writes glTF + manifest. |
| `render_pilot_seat_preview.py` | Offline QA contact sheet (4 views) using the Stage 5.2 software rasterizer `Scripts/stage52/render_stage52_preview.py` (preview material colours, LED slots glow). |
| `import_stage54_assets.py` | UE import: checks the 9 existing `MI_Con_*` instances, imports the glTF (staging folder + rename, like Stage 5/5.2), assigns MIs per slot name, enables Nanite, writes one box collision element = mesh bounds, saves, reloads the package, verifies and writes `import_report.json`. |
| `run_import.ps1` | Retry wrapper around `run_ue_python.ps1`. |
| `verify_stage54_assets.py` | Fresh-process verification of the asset on disk: cell bounds, floor contact, manifest bounds, triangle count vs source, Nanite data, slot→existing-MI mapping, emissive HDR values, collision box, material inventory → `verify_report.json`. |
| `import_report.json`, `verify_report.json` | Results of the last runs (0 errors, 0 warnings). |

Source art: `SourceArt/Stage54/{SM_Con_pilot_seat.gltf, manifest_pilot_seat.json, qa_pilot_seat_contact_sheet.png}`.

## Mesh convention (identical to `SM_Con_base_panel` / `SM_Con_assembler_advanced`)

* Centimetres, `+X` **front** (the pilot faces +X), `+Y` right, `+Z` up; pivot `(0,0,0)` = **cell min corner**;
  authored in the 1×1×1 m construction cell, stands on `z = 0`, geometry inside `0..100` on all axes.
* glTF export `(x, y, z) cm → (x, z, y)/100 m` with winding swap (Stage 5.2 `s52_common.build_gltf`); UE read-back
  matches the manifest within 0.05 cm.
* UV0: default construction mapping (boxes 1 UV/cm, cylinders/lofts 1 tile/m) — same as the other functional blocks.
* `nanite_requested = true` (6424 tris > 2000, Stage 5/5.2 rule); 1 LOD; collision = one `KBoxElem` = mesh bounds
  (functional block convention like `SM_Con_base_panel`), no convex hull.

## Read-back result (UE 5.9, `verify_report.json`)

| Property | Value |
|---|---|
| Asset | `/Game/Construction/Meshes/SM_Con_pilot_seat` (`Content/Construction/Meshes/SM_Con_pilot_seat.uasset`, 213,400 bytes) |
| Bounds min | (10.00, 10.00, 0.00) cm |
| Bounds max | (97.25, 90.00, 98.46) cm |
| Size | 87.25 × 80.00 × 98.46 cm (height ≈ 98.5 cm, fits the 100 cm cell) |
| Triangles | 6424 (true LOD0 / Nanite triangles = 6424; non-Nanite fallback reported by the engine = 3068) |
| Nanite | enabled, valid data |
| Collision | 1 box element 87.25 × 80.0 × 98.46 cm centred at (53.62, 50.0, 49.23), `CTF_UseDefault`, 0 convex |
| Material slots | 9, all mapped 1:1 to **existing** `/Game/Construction/Materials/MI_Con_*` |

### Layout (cm, cell coordinates)

* Base plate: dark steel `x 10..90, y 10..90, z 0..6` (80×80×6) with 4 light anchor bolts at (15/85, 15/85),
  device-metal deck plate `x 18..69, y 20..80, z 6..7.5` with orange trim strip; copper conduit + junction box
  with green LED at the rear (x 19.5..25.5, y 39.5..47).
* Swivel pedestal at (50, 50): bolted flange r 15.8–17.6 on z 7.3..9.8 with 6 bolts, ribbed rubber boot (core + 3 tori,
  z 9.6..17.4), orange accent ring z 17.6..20.3 (r 8.2–10.9), gunmetal column + dark collar + chrome piston to z 29.2,
  tilt housing (x 41..63, y 40..60, z 25.2..29.6), two pivot plates, recline lever with orange knob on +Y.
* Bucket seat: pan frame `x 38.5..73.5, y 35.5..64.5, z 29.1..31.7`; rubber cushion centre pad (32×22×6.4), two raised
  side bolsters (30.5×7.6×9.8, top z 41.1), rounded front roll, orange piping strips (centre seam + inner bolster edges).
* Backrest (reclined −12° about Y, local pivot x 40, z 34.5, local z 2..54): hard `MetalDark` shell 48×52,
  rubber back cushion 36×42 with 2 bolsters, orange piping; headrest 25×10.6 on two light posts (top z 98.46) with
  orange front stripe; rear shell with diagonal orange caution stripes (5), upper/lower `DeviceMetal` ribs + bolts;
  two steel mounting brackets + cross tube.
* 4-point harness: shoulder straps down the back cushion, over the shell top and down the rear shell (visible from
  behind), light latch plates, lap straps on the cushion, diagonal pieces into a light centre buckle with orange
  release button.
* Armrests at `y 68..82` (+Y = pilot's right) and `y 18..32` (−Y): rubber pads 30×14×4.2 (top z 61.5) with orange outer
  piping, `DeviceMetal` cradle + upright bracket; tilted joystick on each armrest (ribbed rubber gaiter, light shaft,
  rubber grip, dark top cap, coloured top button, orange front trigger); left armrest button cluster (green/orange/light
  buttons); right armrest angled display: housing + neck, tilted `MetalDark` bezel, **emissive cyan screen (`LED_Cyan`)**
  with orange graph bars + header (`LED_Orange`) and green status line (`LED_Green`).
* Keypad console on the front of the base: dark wedge prism `x 68..86, y 38..62, z 6..20.5`, sloped face with
  `DeviceMetal` bezel, 2×4 keys (6 light, 1 orange, 1 green), orange LED status bar, front orange plate with green LED
  strip and 2 bolts.
* Floor-mounted footrest: 2 dark legs on z 0 at x 84.3..88.9, y 35/60..65, plate `x 84.8..97.2, y 34..66, z 7.3..9.5`
  with rubber pad, 5 light traction ribs, orange front lip, 2 bolts, small heel kick plate.

### Materials (all existing, nothing created)

| glTF slot | MI asset | Parent | Tris | Role |
|---|---|---|---|---|
| MetalDark | `MI_Con_MetalDark` | `M_Con_Metal` | 816 | base plate, back shell, tilt housing, display bezel, console body, legs |
| DeviceMetal | `MI_Con_DeviceMetal` | `M_Con_Device` | 736 | deck plate, brackets, console bezel, display neck, junction box |
| MetalOrange | `MI_Con_MetalOrange` | `M_Con_Metal` | 772 | accent ring, piping, caution stripes, headrest stripe, buttons, trim, lip |
| MetalLight | `MI_Con_MetalLight` | `M_Con_Metal` | 1412 | anchor/flange/rib bolts, column piston, buckles, keys, footrest ribs, display housing studs |
| Rubber | `MI_Con_Rubber` | `M_Con_Rubber` | 2300 | cushions, bolsters, headrest, gauntlets, straps, armrest pads, joystick grips, foot pad |
| Copper | `MI_Con_Copper` | `M_Con_Metal` | 56 | rear pedestal conduit (swept tube) |
| LED_Green | `MI_Con_LED_Green` | `M_Con_Device` | 116 | junction-box LED, key, button, display status line (HDR 0.3, 7.0, 1.3) |
| LED_Orange | `MI_Con_LED_Orange` | `M_Con_Device` | 128 | graph bars, keypad LED bar (HDR 7.0, 2.5, 0.3) |
| LED_Cyan | `MI_Con_LED_Cyan` | `M_Con_Device` | 88 | right-armrest display screen, left joystick top button (HDR 0.35, 3.6, 7.0) |

The emissive screen uses the same `MI_Con_LED_Cyan` / `MI_Con_LED_Orange` / `MI_Con_LED_Green` instances that
`SM_Con_base_panel` and `SM_Con_assembler_advanced` use for their screens / glow strips — no `MI_Con_Screen` was
needed and no new master material, MI or texture was created.

## Verification (last runs)

* `run_import.ps1`: fresh import → `SM_Con_pilot_seat` imported (2.7 s), 9 existing MIs reused, Nanite on, 6424 tris,
  box collision 87.25 × 80.0 × 98.46, verification OK, **0 errors / 0 warnings**. Repeat run → mesh reused by SHA-1,
  verification OK, 0/0.
* `verify_stage54_assets.py` (fresh commandlet, reading from disk): `ok = true`, 12/12 boolean checks true:
  `inside_cell_0_100, stands_on_floor_z0, bounds_match_manifest, height_92_100, pivot_min_corner_at_cell_origin,
  nanite_matches_request, nanite_valid, tris_match_source, tris_in_3000_6500, material_slots_ok,
  collision_box_matches_bounds, collision_ok` (`collision_ok` = 1 box element matching bounds + 0 convex); 9/9 MIs exist with valid `M_Con_*`
  parents and HDR emissive on the LED slots; `/Game/Construction/Materials` inventory = 24 assets (15 existing MIs + 9
  masters, unchanged); `/Game/Construction/Meshes` = 40 assets (39 previous + `SM_Con_pilot_seat`).
* Only `Content/Construction/Meshes/SM_Con_pilot_seat.uasset` was added under `Content/Construction`; no existing
  asset was modified.

## Limitations / notes

* Visual QA is the offline contact sheet `SourceArt/Stage54/qa_pilot_seat_contact_sheet.png` (software rasterizer with
  preview colours, no UE textures/normal maps/emissive bloom). No windowed in-engine screenshot was captured by this
  task; in UE the `MI_Con_*` textures/roughness/metallic and HDR LED emissives apply on top of the same geometry.
  The `MetalDark` / `DeviceMetal` slots render darker in UE than in the preview sheet.
* Non-Nanite fallback is engine-simplified (3068 tris vs 6424 true LOD0), same as Stage 5.2 Nanite meshes.
* Collision is a single box equal to mesh bounds (matching `SM_Con_base_panel` / `SM_Con_assembler_advanced`), so the
  whole 87×80×98 cm volume blocks movement; it is not a per-part (seat/backrest) collision.
* The `Copper` slot is a tiny detail (rear pedestal conduit); most of the visible detail uses the other 8 slots.
* UVs use the default construction mapping (`1 UV/cm` boxes), so the rubber ribbed texture repeats finely on cushions
  (reads as ribbed upholstery); no dedicated leather texture was authored (no new textures per the task).
* The model is static (no separate moving parts / pivots for steering wheel etc.); the joysticks/display are fixed
  geometry. No LODs beyond LOD0.
