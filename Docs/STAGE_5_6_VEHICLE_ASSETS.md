# Stage 5.6 — Vehicle block assets (VEH-ASSETS)

Agent VEH-ASSETS deliverable: 16 block meshes in `/Game/Construction/Meshes` for the six new drivable vehicle blocks in
build category **«Движение» / "Movement"** (3 wheels with suspension, 3 caterpillar tracks), the mesh pipeline under
`Scripts/vehicles/`, plus the six block definitions in `Construction/ExoBlockRegistry.cpp`.

No new materials, textures or master materials were created: every mesh uses the existing Stage 5 construction material
instances (`MI_Con_MetalPanel`, `MI_Con_MetalOrange`, `MI_Con_MetalDark`, `MI_Con_MetalLight`, `MI_Con_DeviceMetal`,
`MI_Con_Rubber`) assigned 1:1 per glTF material slot.

## 1. Geometry contract (what Agent VEH-ACTOR can rely on)

Units are centimetres, +X = forward / rolling direction, +Y = right, +Z = up. All numbers below were verified against the
imported `.uasset` bounds (see `Scripts/vehicles/verify_report.json`).

| Mesh | Pivot / space | Axis | Bounds (min .. max, cm) | Key dimensions |
|---|---|---|---|---|
| `SM_Con_wheel_1` | origin at wheel centre | spin around Y | (-50, -27.5, -50) .. (50, 27.5, 50) | diameter 100, width 55 |
| `SM_Con_wheel_3` | origin at wheel centre | spin around Y | (-150, -82.5, -150) .. (150, 82.5, 150) | diameter 300, width 165 |
| `SM_Con_wheel_5` | origin at wheel centre | spin around Y | (-250, -137.5, -250) .. (250, 137.5, 250) | diameter 500, width 275 |
| `SM_Con_wheelsusp_1` | cell space, pivot (0,0,0) = cell min corner | – | (4.3, 0.5, 15.3) .. (95.7, 97.0, 100.0) | inside 0..100 cube, top face at z = 100 |
| `SM_Con_wheelsusp_3` | cell space | – | (12.9, 1.5, 45.9) .. (287.1, 291.0, 300.0) | inside 0..300 cube, top face at z = 300 |
| `SM_Con_wheelsusp_5` | cell space | – | (21.5, 2.5, 76.5) .. (478.5, 485.0, 500.0) | inside 0..500 cube, top face at z = 500 |
| `SM_Con_trackpad` | origin at link centre | Y (track width) | (-12, -50, -4) .. (12, 50, 4) | 24 (pitch, X) × 100 (Y) × 8 (Z); +Z = outer grouser face, -Z = guide horn |
| `SM_Con_trackroller` | origin at wheel centre | spin around Y | (-24, -50, -24) .. (24, 50, 24) | radius 24, width 100, centre groove for the guide horn |
| `SM_Con_tracksprocket` | origin at sprocket centre | spin around Y | (-34, -50, -34) .. (34, 50, 34) | radius 34, width 100, 12 teeth × 2 rows |
| `SM_Con_trackidler` | origin at idler centre | spin around Y | (-28, -50, -28) .. (28, 50, 28) | radius 28, width 100 |
| `SM_Con_trackframe_1x5` | cell space, pivot (0,0,0) | – | (0, 0, 8) .. (500, 100, 100) | housing only, 5 × 1 × 1 m |
| `SM_Con_trackframe_2x9` | cell space | – | (0, 0, 8) .. (900, 200, 100) | housing only, 9 × 2 × 1 m |
| `SM_Con_trackframe_3x16` | cell space | – | (0, 0, 8) .. (1600, 300, 100) | housing only, 16 × 3 × 1 m |
| `SM_Con_track_1x5` | cell space | – | (0, 0, 0.02) .. (500, 100, 100) | full preview / icon assembly, 5 × 1 × 1 m |
| `SM_Con_track_2x9` | cell space | – | (0, 0, 0.11) .. (900, 200, 100) | full preview / icon assembly, 9 × 2 × 1 m |
| `SM_Con_track_3x16` | cell space | – | (0, 0, 0.02) .. (1600, 300, 100) | full preview / icon assembly, 16 × 3 × 1 m |

### Wheel + suspension placement (per block, D = 100 / 300 / 500 cm)
* Model matrix of the block mesh (mount + wheel) = block min corner, cell space → world, **scale 1 on both grids**
  (`ExoConVisuals::MeshScaleForDef` already returns 1 for `Wheel` / `Track` because `IsConstructionFamily` is
  `Family <= Pipe`; no change to `ExoConVisuals.h` was needed — the implementation lives in `ExoStructureActor.cpp`).
* Wheel centre inside the cell = `(D/2, D/2, D/2)` → wheel instance location = block origin + `(D/2, D/2, D/2)` (cm),
  wheel spin axis = local +Y (roll around +Y for forward motion along +X: a positive rotation about +Y moves the top of
  the wheel toward +X, i.e. rolling forward).
* Tire occupies `|y − D/2| ≤ 0.275·D` in the cell (y ∈ [0.225D, 0.775D]) and the full circle of radius D/2 around the
  wheel centre in XZ. The static suspension mesh keeps everything outside the tire: ceiling subframe rails at
  y ∈ [0.04D, 0.19D] / [0.81D, 0.96D], arms, knuckle, coil-over spring/damper, CV axle and the hub carrier all on the
  outer (−Y) side up to y ≤ 0.21D, plus two end cross beams whose only geometry inside the tire width is at the
  ceiling where the tire has already curved away (verified in the generator: zero suspension points inside the tire
  cylinder, except the concentric axle stub / hub flange of radius ≤ 0.088D that enters the wheel hub bore).
* The steering knuckle / hub carrier sits beside the wheel centre at `(D/2, ~0.17D, D/2)` (it cannot sit at y = D/2
  without intersecting the tire); the hub flange + CV axle stub reaches toward the wheel hub centre
  (cell y = 0.216D..0.30D, radius 0.045D), so it visually plugs into the rotating wheel hub.

### Track placement inside the cell (L × W × 100 cm, X = length, Y = width, Z = up)
* `SM_Con_trackframe_*` = static housing drawn by the structure actor ISM: top deck (z 91.5..100, full L × W footprint,
  mounting plates + flush bolts + cross ribs on top), and two end hulls occupying **x ∈ [0, 34]** and **x ∈ [L−34, L]**
  (z 8..91.5, inset in Y by 1.6 cm; orange hazard plates reach x = 0 and x = L). The belt loop silhouette
  **x ∈ [35, L−35], z ∈ [0, 90]** is completely free of housing geometry (validated by the generator on all vertices
  and triangle centroids).
* The frame contains **no** belt pads, road wheels, sprocket or idler: those are dynamic instances owned by the actor
  (`SM_Con_trackpad`, `SM_Con_trackroller`, `SM_Con_tracksprocket`, `SM_Con_trackidler`).
* Belt: pads are 8 cm thick, +Z is the outer ground face; a pad placed with its centre at z = 4 on the bottom run
  touches the ground at z = 0, with its inner face at z = 8. Road rollers (r = 24) sit with their centre at z = 32 and
  touch the pad inner face at z = 8. Sprocket (r = 34) / idler (r = 28) centres follow from the same belt-centreline
  radii (pad centreline radius = tip radius + 4 cm → 38 cm around the sprocket, 32 cm around the idler).
* Reference layout used by the preview meshes (only as a visual guide; the actor simulation is free to use its own):
  sprocket centre `(80, W/2, 42)`, idler centre `(L−74, W/2, 36)`, rollers at `z = 32` evenly spaced between
  `x = 146` and `x = L−134` (3 / 5 / 8 rollers for 1x5 / 2x9 / 3x16), bottom run `z = 4`, pads pitch 24 cm along the
  loop, total belt x extent ≈ [35, L−35], top of the belt ≈ 84–90. For W = 200/300 the preview places 2/3 copies of
  the 100 cm wide sprocket/idler/roller side by side across Y and stretches the pads in Y (the actor scales
  `SM_Con_trackpad` along Y to the track width and repeats the 100 cm wide rotating parts W/100 times).
* The preview loop is lifted by ≤ 0.11 cm so that the polygonal belt corners on the sprocket/idler arcs never dip
  below z = 0 (preview bounds min z = 0.02 / 0.11 / 0.02 cm).

## 2. Mesh table (triangles, bounds, material slots)

16 meshes, 98,510 triangles total. Slots map 1:1 to existing `/Game/Construction/Materials/MI_Con_<slot>` instances.

| Mesh | Kind | Tris | Bounds min .. max (cm) | Slots | Nanite |
|---|---|---|---|---|---|
| `SM_Con_wheel_1` | wheel_dynamic | 4248 | (-50, -27.5, -50) .. (50, 27.5, 50) | Rubber, MetalOrange, MetalPanel, DeviceMetal, MetalDark, MetalLight | off |
| `SM_Con_wheel_3` | wheel_dynamic | 5416 | (-150, -82.5, -150) .. (150, 82.5, 150) | Rubber, MetalOrange, MetalPanel, DeviceMetal, MetalDark, MetalLight | off |
| `SM_Con_wheel_5` | wheel_dynamic | 5592 | (-250, -137.5, -250) .. (250, 137.5, 250) | Rubber, MetalOrange, MetalPanel, DeviceMetal, MetalDark, MetalLight | off |
| `SM_Con_wheelsusp_1` | wheel_suspension | 3314 | (4.3, 0.5, 15.3) .. (95.7, 97.0, 100.0) | MetalPanel, MetalDark, MetalOrange, MetalLight, DeviceMetal, Rubber | off |
| `SM_Con_wheelsusp_3` | wheel_suspension | 3734 | (12.9, 1.5, 45.9) .. (287.1, 291.0, 300.0) | MetalPanel, MetalDark, MetalOrange, MetalLight, DeviceMetal, Rubber | off |
| `SM_Con_wheelsusp_5` | wheel_suspension | 4214 | (21.5, 2.5, 76.5) .. (478.5, 485.0, 500.0) | MetalPanel, MetalDark, MetalOrange, MetalLight, DeviceMetal, Rubber | off |
| `SM_Con_track_1x5` | track_preview | 9476 | (0, 0, 0.02) .. (500, 100, 100) | MetalPanel, MetalOrange, MetalLight, MetalDark, DeviceMetal, Rubber | on |
| `SM_Con_track_2x9` | track_preview | 19104 | (0, 0, 0.11) .. (900, 200, 100) | MetalPanel, MetalOrange, MetalLight, MetalDark, DeviceMetal, Rubber | on |
| `SM_Con_track_3x16` | track_preview | 36372 | (0, 0, 0.02) .. (1600, 300, 100) | MetalPanel, MetalOrange, MetalLight, MetalDark, DeviceMetal, Rubber | on |
| `SM_Con_trackframe_1x5` | track_frame | 1580 | (0, 0, 8) .. (500, 100, 100) | MetalPanel, MetalOrange, MetalLight, MetalDark, DeviceMetal | off |
| `SM_Con_trackframe_2x9` | track_frame | 1668 | (0, 0, 8) .. (900, 200, 100) | MetalPanel, MetalOrange, MetalLight, MetalDark, DeviceMetal | off |
| `SM_Con_trackframe_3x16` | track_frame | 1932 | (0, 0, 8) .. (1600, 300, 100) | MetalPanel, MetalOrange, MetalLight, MetalDark, DeviceMetal | off |
| `SM_Con_trackpad` | track_pad | 132 | (-12, -50, -4) .. (12, 50, 4) | Rubber, MetalDark | off |
| `SM_Con_trackroller` | track_roller | 576 | (-24, -50, -24) .. (24, 50, 24) | Rubber, DeviceMetal, MetalLight, MetalOrange | off |
| `SM_Con_tracksprocket` | track_sprocket | 672 | (-34, -50, -34) .. (34, 50, 34) | DeviceMetal, MetalPanel, MetalDark, MetalOrange, MetalLight | off |
| `SM_Con_trackidler` | track_idler | 480 | (-28, -50, -28) .. (28, 50, 28) | MetalDark, MetalLight, MetalOrange, DeviceMetal | off |

Design notes:
* **Wheels** (`SM_Con_wheel_*`): rubber tire carcass with rounded shoulder tori and orange sidewall rings; 24 / 40 / 48
  chunky off-road tread lugs in two staggered rows (12 / 20 / 24 per row, row A aligned to 0/90/180/270° so the
  normalised diameter is exact in X and Z); recessed steel rim with orange lip rings, 6 / 8 / 8 spokes (one orange pair),
  hub + flange + orange centre caps, 5 / 6 / 6 lug nuts per side, brake disc and hat behind the spokes. The wheels are
  also the full preview / icon meshes (`MeshCompletePath`).
* **Suspension** (`SM_Con_wheelsusp_*`): ceiling subframe with two side rails (orange trim strips) and two end cross
  beams with 12 flush ceiling bolts; rear drop strut with foot plate and orange band; upper A-arm (two rail pivot
  brackets + beams + upper ball joint); lower trailing wishbone with ball joint; steering knuckle/hub carrier and
  steering-arm stub; hub, flange, CV axle stub; CV axle with inner joint, rubber boot and shaft; coil-over with dark
  damper body, orange lower collar, light piston rod, two spring seats and an orange helix spring with 9 / 10 / 11 coils.
* **Tracks**: previews reuse the exact same frame, pad, roller, sprocket and idler geometry as the standalone meshes
  (pads placed along the loop by arc length, pitch 24 cm; 38 / 71 / 130 pads). Frames: deck slab + 2 orange edge trims
  + two steel mounting plates (4 flush bolts each) + 2 / 3 / 6 transverse cross ribs with orange top markers + two end
  hulls (bevel-less prisms with a sloped lower nose) with orange/dark end plates, corner bolts and three diagonal orange
  hazard stripes per side, per end.
* Collision: one simple box element equal to the mesh bounds on every mesh (the vehicle simulation is analytic and does
  not use mesh collision; the box only keeps preview / placement traces sane).
* Nanite is enabled only on the three full preview assemblies (> 9k tris). Dynamic parts, wheels, suspension and frames
  stay regular static meshes (cheap ISM instances, updated per frame for spinning wheels/pads).

## 3. Block registry (`Source/ExoWorld/Construction/ExoBlockRegistry.cpp`)

39 definitions total (33 previous + 6 new). Category `EExoBlockCategory::Movement` = 5, `CategoryLabel` → «Движение» /
"Movement". All six: `bFunctional = true`, `bConductive = true`, `bConsumesPower = true`, `PowerUseW = 0.0f` (real draw
comes from the vehicle simulation `RequestedPowerW`), no storage, no power storage, no ports, `bIsPipe = false`,
`bGeneratesPower = false`; `PartialMaterialPath` / `FrameMaterialPath` are the standard GreyClay / FrameGhost materials
from `MakeBase`.

| Id | RU / EN name | Family | Big cells | Small cells | Part | SizeBlocks | WidthBlocks | MeshCompletePath | VehicleMountMeshPath | IconId |
|---|---|---|---|---|---|---|---|---|---|---|
| `wheel_1x1` | Колесо 1×1 / Wheel 1×1 | Wheel | (1,1,1) | (4,4,4) | Wheel | 1 | 1 | `SM_Con_wheel_1` | `SM_Con_wheelsusp_1` | `block_wheel_1x1` |
| `wheel_3x3` | Колесо 3×3 / Wheel 3×3 | Wheel | (3,3,3) | (12,12,12) | Wheel | 3 | 1 | `SM_Con_wheel_3` | `SM_Con_wheelsusp_3` | `block_wheel_3x3` |
| `wheel_5x5` | Колесо 5×5 / Wheel 5×5 | Wheel | (5,5,5) | (20,20,20) | Wheel | 5 | 1 | `SM_Con_wheel_5` | `SM_Con_wheelsusp_5` | `block_wheel_5x5` |
| `track_1x5` | Гусеница 1×5 / Track 1×5 | Track | (5,1,1) | (20,4,4) | Track | 5 | 1 | `SM_Con_track_1x5` | `SM_Con_trackframe_1x5` | `block_track_1x5` |
| `track_2x9` | Гусеница 2×9 / Track 2×9 | Track | (9,2,1) | (36,8,4) | Track | 9 | 2 | `SM_Con_track_2x9` | `SM_Con_trackframe_2x9` | `block_track_2x9` |
| `track_3x16` | Гусеница 3×16 / Track 3×16 | Track | (16,3,1) | (64,12,4) | Track | 16 | 3 | `SM_Con_track_3x16` | `SM_Con_trackframe_3x16` | `block_track_3x16` |

(Mesh paths above are short names; the defs store `/Game/Construction/Meshes/<Name>.<Name>` via `MeshAssetPath`.)

Tints: wheels steel grey `(0.62, 0.65, 0.70)`; tracks orange accent `(0.90, 0.45, 0.16)`.

Mass / buoyancy (Stage 5.4 physical properties): wheel 1×1 60 kg / 1,000,000 cm³; 3×3 480 kg / 27,000,000 cm³;
5×5 1400 kg / 125,000,000 cm³; track 1×5 520 kg / 5,000,000 cm³; 2×9 1900 kg / 18,000,000 cm³; 3×16 5200 kg /
48,000,000 cm³.

Costs (all item ids exist in `ExoItemRegistry.cpp`; Big grid is ~2.3–3.5× the Small grid in total units):

| Id | CostBig | CostSmall |
|---|---|---|
| `wheel_1x1` | steel_plate 2, motor 1, gear 2, fasteners 4 (9) | steel_plate 1, motor 1, gear 1, fasteners 1 (4) |
| `wheel_3x3` | steel_plate 6, motor 2, servo_drive 1, gear 4, fasteners 8 (21) | steel_plate 2, motor 1, gear 1, fasteners 2 (6) |
| `wheel_5x5` | steel_plate 14, motor 4, servo_drive 2, gear 8, fasteners 16, metal_grid 2 (46) | steel_plate 4, motor 2, servo_drive 1, gear 2, fasteners 4, metal_grid 1 (14) |
| `track_1x5` | steel_plate 8, motor 2, servo_drive 1, gear 4, fasteners 8, metal_pipe 2 (25) | steel_plate 3, motor 1, gear 1, fasteners 2, metal_pipe 1 (8) |
| `track_2x9` | steel_plate 13, motor 3, servo_drive 2, gear 6, fasteners 12, metal_pipe 4, metal_grid 2 (42) | steel_plate 4, motor 1, servo_drive 1, gear 2, fasteners 4, metal_pipe 1 (13) |
| `track_3x16` | steel_plate 20, motor 6, servo_drive 4, gear 10, fasteners 20, metal_pipe 6, metal_grid 4, energy_cell 1 (71) | steel_plate 6, motor 2, servo_drive 1, gear 3, fasteners 6, metal_pipe 2, metal_grid 1 (21) |

Descriptions RU/EN: suspension+wheel / caterpillar unit; attaches only by its top mounting face to a structural block
underneath; driven from the Pilot Seat; all parameters (suspension stiffness, ground clearance, tire pressure/grip,
max speed, drive power, steering, direction) are configured in the pilot/base panel; consumes power under load.

### Registry self-test updates (`ExoBlocks::SelfTests`, all in `ExoBlockRegistry.cpp`)
* Section 1 (ids): 33 → 39 definitions (message lists "6 vehicle Stage 5.6").
* Section 3 (costs): added exact cost checks for all 6 vehicle defs on both grids (the generic "every ingredient resolves
  in ExoItems" loop already covered them).
* Section 4 (role categories): `CategoryForFamily` maps `Wheel`/`Track` → `Movement`; `CatCounts` has 6 buckets
  (18 / 6 / 3 / 4 / 2 / 6); functional count 15 → 21; new `Movement` branch (must consume power with `PowerUseW == 0`,
  no generation/storage/items/ports, `VehiclePart != None`, mount mesh set, `VehicleSizeBlocks/WidthBlocks ≥ 1`); 6 new rows
  in the contract table (`Exp`).
* Section 5c: "all 33 defs have MassKg/BuoyancyVolumeCm3" → 39.
* New section 5d (Stage 5.6): exact RU/EN names, family/category, Big/Small sizes (Small = Big × 4), `VehiclePart`,
  `VehicleSizeBlocks`/`VehicleWidthBlocks`, complete + mount mesh paths, icon ids, description keywords, flags,
  mass/buoyancy, non-empty costs with Big > Small, `EExoVehiclePart` counts None 33 / Wheel 3 / Track 3, Movement label
  in both languages.
* Section 6 (icons): 6 new icon rows, `UE_ARRAY_COUNT(Icons) == 39`.
* Section 7 (labels): loops categories 0..Movement and checks the «Движение» / "Movement" label.

Stage 5 blocks self-test suite: 12 → 13 passing lines (+1 new line in section 5d; 6 existing lines had their counts /
messages updated in place). Full headless `-run=ExoSelfTest` after the change: **542 checks, 0 failures**.
(Pass condition of 5d also checks `EExoVehiclePart` counts None 33 / Wheel 3 / Track 3 and the «Движение»/Movement
label; the message appends ` <id>:0x<mask>` per failing def for debugging.)

### Verification results of this run
* `Scripts/vehicles/import_report.json`: ok = true, 16/16 meshes imported + verified, 0 errors, 0 warnings, 6 existing
  `MI_Con_*` instances reused, 0 new materials, Nanite on for `SM_Con_track_1x5/2x9/3x16` only, 98,510 source tris total.
* `Scripts/vehicles/verify_report.json` (fresh commandlet): ok = true, 16/16 meshes ok, 0 errors.
* Build: `ExoWorldEditor Win64 Development` succeeded with `Construction/ExoBlockRegistry.cpp` compiled and linked.
* Headless `-run=ExoSelfTest`: exit 0, `=== Self-test finished: 542 checks, 0 failures ===`, Stage 5 blocks suite 13/13.

## 4. Pipeline usage

```
# 1) generate glTFs + manifest (numpy only, deterministic, ~1.5 s)
python Scripts/vehicles/gen_vehicle_assets.py            # -> SourceArt/Vehicles/SM_Con_*.gltf + manifest_vehicles.json
python Scripts/vehicles/gen_vehicle_assets.py --only SM_Con_wheel_1   # debug single mesh (no manifest rewrite)

# 2) import into UE 5.9 (headless commandlet, ~80 s first run, skips unchanged meshes by glTF sha1 on re-runs)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/vehicles/run_import.ps1 [-MaxAttempts 10 -WaitSeconds 25 -LogName stage56_vehicles_import]
#    -> /Game/Construction/Meshes/SM_Con_* + Scripts/vehicles/import_report.json (import + inline verify pass)
#    retries on UE project-lock/instance conflicts, fails fast on "[Exo56] FINISHED WITH n ERRORS"

# 3) independent verification in a fresh commandlet (reads the persisted .uasset packages)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/vegetation/run_ue_python.ps1 -Script Scripts/vehicles/verify_vehicle_assets.py -LogName stage56_vehicles_verify
#    -> Scripts/vehicles/verify_report.json
```

Files:
* `Scripts/vehicles/gen_vehicle_assets.py` — procedural geometry (reuses `Scripts/stage52/s52_common.py` primitives and
  glTF writer) + generator-side validation (palette, bounds, tri ranges, tire clearance for `wheelsusp_*`, belt-loop
  silhouette clearance for `trackframe_*`, pad-vs-hull clearance for track previews).
* `Scripts/vehicles/import_vehicle_assets.py` — UE import/finalize/verify (staging + rename, MI_Con_* slot mapping,
  Nanite flag, box collision, 16-mesh report).
* `Scripts/vehicles/verify_vehicle_assets.py` — standalone verification of the saved packages.
* `Scripts/vehicles/run_import.ps1` — lock-retrying wrapper around `Scripts/vegetation/run_ue_python.ps1`.
* `Scripts/vehicles/import_report.json`, `Scripts/vehicles/verify_report.json` — last run results.
* `SourceArt/Vehicles/SM_Con_*.gltf` + `SourceArt/Vehicles/manifest_vehicles.json` — source glTFs and manifest
  (bounds, tri counts, slots, per-mesh `checks` block used by both UE scripts).

Report files are regenerated by the scripts; the manifest `checks.kind` field drives all kind-specific pivot checks
(`wheel_dynamic`, `wheel_suspension`, `track_preview`, `track_frame`, `track_pad`, `track_roller`, `track_sprocket`,
`track_idler`).

## 5. Limitations and notes for the integrator

* **Track preview tri count**: the full preview assemblies carry real belt pads (38 / 71 / 130 links × 132 tris), so
  `SM_Con_track_3x16` is ~36k tris (Nanite on). They are preview/icon-only and should never be instanced by the
  structure actor (the actor uses `SM_Con_trackframe_*` + `SM_Con_trackpad/roller/sprocket/idler`).
* **Preview loop lift**: the preview belt is raised ≤ 0.11 cm so polygonal belt corners on the sprocket/idler arcs
  never dip below z = 0; bounds min z is 0.02 / 0.11 / 0.02 cm instead of an exact 0. The standalone parts
  (`trackpad`, `sprocket`, `idler`, `roller`) and the frame have exact mathematical bounds.
* **Coil-over spring** is a swept helix (9 / 10 / 11 coils; 876 / 1296 / 1776 tris) — single sided, integrated in the
  static suspension mesh (no separate animated spring mesh).
* **Hub carrier location**: the steering knuckle sits just outside the tire width at y ≈ 0.17D, not at y = D/2, because
  the dynamic tire occupies |y − D/2| ≤ 0.275D; the axle stub reaches into the wheel hub bore (radius ≤ 0.088D).
* **No LODs** are authored (single LOD per mesh, as for the other Stage 5 construction meshes).
* **Collision**: every mesh has a single box element equal to its bounds; wheels/track parts are not meant for
  physics collision queries (the vehicle simulation is analytic).
* **Wheel diameter normalisation**: lug box corners would overshoot the nominal radius, so the wheel geometry is
  uniformly scaled in X/Z after generation so the outer lug corners land exactly on diameter D (lugs are ~0.5–1 %
  below the nominal tip radius at their flat crest — imperceptible, guarantees exact bounds).

### Other places in the repo that enumerate categories / families / block counts (NOT owned by VEH-ASSETS)
These were found by grep and must be updated by their owners / the integrator if the new category/family/defs need
first-class handling (none were modified here):
* `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` — asserts `ExoBlocks::All().Num() == 33` (lines ~3244, ~3333),
  block→category table with 33 rows (~3293–3335; needs 6 `Movement` rows and new counts 39), and "all 33 defs have
  MassKg/BuoyancyVolumeCm3 > 0" (~3337–3376). **Explicitly off-limits for this agent.**
* `Source/ExoWorld/UI/SExoInventory.cpp` — hard-coded category labels switch (line ~110: `Energy`, `Control`, else
  fallback) and loops `for (i = 0; i <= (int32)EExoBlockCategory::Control; ++i)` (~1413, ~1549–1552, ~3194 with
  `BuildFilter` clamps). The new "Движение" filter tab and its RU/EN label need adding there.
* `Source/ExoWorld/UI/SExoBasePanel.cpp` — block family label switch (`BasePanel`, `PilotSeat`, ...) and family lists;
  add `Wheel` / `Track` labels if vehicle parts show up in the base panel block lists.
* `Source/ExoWorld/UI/ExoUISubsystem.cpp` / `Audio/ExoGameAudioSubsystem.cpp` — family-based icon / audio material
  classifications (fall through to defaults for `Wheel`/`Track` today).
* `Source/ExoWorld/Stage4/ExoInteraction.cpp` — interaction prompts switch on `PilotSeat`/`BasePanel`; decide whether
  vehicle parts need a prompt (settings live in the pilot panel, so probably not).
* `Source/ExoWorld/Construction/ExoConVisuals.h` — only a doc comment lists families authored inside a 1 m cube;
  `MeshScaleForDef` (implemented in `Construction/ExoStructureActor.cpp`, Agent VEH-ACTOR) already returns 1 for
  `Wheel`/`Track`, which is what the vehicle meshes need. No code change required.
