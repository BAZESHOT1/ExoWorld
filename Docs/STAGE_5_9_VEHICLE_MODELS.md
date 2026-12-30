# Stage 5.9 — Detailed vehicle models (wheels, suspensions, caterpillar tracks)

Agent **VEH-MODELS** deliverable: rework of all 16 Stage 5.6 vehicle block meshes (`/Game/Construction/Meshes/SM_Con_wheel_*`,
`SM_Con_wheelsusp_*`, `SM_Con_track*`) from simple placeholder geometry to detailed hard-surface models — wheels in the
spirit of Space Engineers (deep-dish beadlock off-road wheel) but more detailed, suspensions with a real coil-over tower
and control arms, and non-toy caterpillar track links / road wheels / toothed sprocket / idler / tank side-frame, plus rebuilt
preview assemblies.

**No Source / UI / Config files were modified** and **no new materials or textures were created**: every mesh still maps
1:1 onto the six existing `/Game/Construction/Materials/MI_Con_*` instances (`MetalPanel`, `MetalOrange`, `MetalDark`,
`MetalLight`, `DeviceMetal`, `Rubber`). All mesh names, asset paths, pivots, axes, bounds, collision-box mode and Nanite flags
are identical to `Docs/STAGE_5_6_VEHICLE_ASSETS.md`, so `Construction/ExoStructureActor.cpp` (wheel/suspension/track ISMs),
`ExoBlockRegistry.cpp` and QA keep working without any code change.

> **Update (Stage 6 follow-up, section 8):** the six wheel/suspension meshes (`SM_Con_wheel_*`, `SM_Con_wheelsusp_*`)
> were redesigned again in the Space-Engineers Wheel-Suspension style (see section 8 for the current tris/bounds and
> design; the wheel/suspension rows in sections 1–2 describe the earlier Stage 5.9 revision). Track meshes are unchanged.

## 1. Old → new mesh table

16 meshes, **98,510 → 175,507 triangles** (×1.78) in Stage 5.9; **171,788 triangles** after the Stage 6 wheel/suspension
redesign (section 8). Bounds are the imported `.uasset` bounds (cm) verified by a fresh
headless commandlet (`Scripts/vehicles/verify_report.json`).

| Mesh | Old tris | New tris | × | Bounds min .. max (cm) | Slots (existing `MI_Con_*`) | Nanite | `.uasset` old → new |
|---|---:|---:|---:|---|---|---|---|
| `SM_Con_wheel_1` | 4,248 | **8,160** | 1.92 | (-50, -27.5, -50) .. (50, 27.5, 50) | Rubber, MetalOrange, MetalPanel, MetalLight, DeviceMetal, MetalDark | off | 161 → 228 KB |
| `SM_Con_wheel_3` | 5,416 | **10,168** | 1.88 | (-150, -82.5, -150) .. (150, 82.5, 150) | Rubber, MetalOrange, MetalPanel, MetalLight, DeviceMetal, MetalDark | off | 175 → 247 KB |
| `SM_Con_wheel_5` | 5,592 | **11,408** | 2.04 | (-250, -137.5, -250) .. (250, 137.5, 250) | Rubber, MetalOrange, MetalPanel, MetalLight, DeviceMetal, MetalDark | off | 179 → 276 KB |
| `SM_Con_wheelsusp_1` | 3,314 | **7,655** | 2.31 | (0.61, 0.50, 12.80) .. (97.0, 96.14, 100.0) | MetalPanel, MetalLight, MetalDark, MetalOrange, DeviceMetal, Rubber | off | 166 → 237 KB |
| `SM_Con_wheelsusp_3` | 3,734 | **7,751** | 2.08 | (1.82, 1.50, 38.40) .. (291.0, 288.35, 300.0) | MetalPanel, MetalLight, MetalDark, MetalOrange, DeviceMetal, Rubber | off | 175 → 237 KB |
| `SM_Con_wheelsusp_5` | 4,214 | **7,847** | 1.86 | (3.03, 2.50, 64.0) .. (485.0, 480.58, 500.0) | MetalPanel, MetalLight, MetalDark, MetalOrange, DeviceMetal, Rubber | off | 185 → 244 KB |
| `SM_Con_track_1x5` | 9,476 | **17,082** | 1.80 | (0, 0, 0.01) .. (500, 100, 100) | MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal, Rubber | **on** | 195 → 344 KB |
| `SM_Con_track_2x9` | 19,104 | **29,128** | 1.52 | (0, -0.00, 0.01) .. (900, 200, 100) | MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal, Rubber | **on** | 262 → 385 KB |
| `SM_Con_track_3x16` | 36,372 | **50,422** | 1.39 | (0, 0, 0.01) .. (1600, 300, 100) | MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal, Rubber | **on** | 432 → 504 KB |
| `SM_Con_trackframe_1x5` | 1,580 | **7,440** | 4.71 | (0, 0, 8) .. (500, 100, 100) | MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal | off | 117 → 189 KB |
| `SM_Con_trackframe_2x9` | 1,668 | **7,588** | 4.55 | (0, 0, 8) .. (900, 200, 100) | MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal | off | 118 → 199 KB |
| `SM_Con_trackframe_3x16` | 1,932 | **8,032** | 4.16 | (0, 0, 8) .. (1600, 300, 100) | MetalPanel, MetalOrange, MetalDark, MetalLight, DeviceMetal | off | 122 → 200 KB |
| `SM_Con_trackpad` | 132 | **144** | 1.09 | (-12, -50, -4) .. (12, 50, 4) | MetalDark, Rubber, DeviceMetal | off | 82 → 86 KB |
| `SM_Con_trackroller` | 576 | **744** | 1.29 | (-24, -50, -24) .. (24, 50, 24) | Rubber, DeviceMetal, MetalDark, MetalOrange | off | 101 → 105 KB |
| `SM_Con_tracksprocket` | 672 | **1,176** | 1.75 | (-34, -50, -34) .. (34, 50, 34) | MetalPanel, DeviceMetal, MetalLight, MetalOrange, MetalDark | off | 105 → 114 KB |
| `SM_Con_trackidler` | 480 | **762** | 1.59 | (-28, -50, -28) .. (28, 50, 28) | Rubber, MetalDark, MetalLight, MetalOrange | off | 98 → 105 KB |

Totals: `.uasset` size 2.67 MB → 3.70 MB (largest: `SM_Con_track_3x16` 504 KB); glTF sources
`SourceArt/Vehicles/SM_Con_*.gltf` 10.2 MB → 17.9 MB. Triangle budgets enforced by the generator: wheels 7–18k,
suspensions 7–18k, frames 3.5–9k, previews 15–80k, pad 100–220, roller 450–760, sprocket 800–1350, idler 400–820.

## 2. Design description per mesh

### 2.1 Wheels `SM_Con_wheel_1/3/5` (dynamic, origin = wheel centre, spin around +Y)
Space-Engineers-style heavy off-road wheel with a deep dish, built around the exact Stage 5.6 envelope
(`diameter D`, `width 0.55·D`, Y-symmetric, bounds normalised to ±D/2 / ±0.275·D):
* **Tire**: revolved carcass (smooth normals, 25-point closed cross-section, 40/52/60 radial segments) with bead, two
  sidewall ribs and rounded shoulders; carcass radius 0.974·R so the lugs stand out. Axis `0/90/180/270°` vertices are
  preserved by the radial-segment count, so the outer lug corners still define the exact X/Z diameter after normalisation.
* **Tread**: two staggered rows of bevelled chevron lugs (12/16/20 per row, ±13° tilt, 0.944..1.000·R, 0.315·R wide)
  plus 12/16/20 low shoulder lugs per side wrapping the shoulder — 48/64/80 tread blocks total.
* **Sidewall**: orange accent ring sitting in the sidewall groove (torus, both sides).
* **Rim**: deep-dish closed revolve (barrel r = 0.505·R, flange lip r = 0.592·R at |y| = 0.42..0.49·R, dish down to the
  spoke plane at |y| = 0.215·R → 0.235·R recess), orange **beadlock rings** (torus r = 0.560·R) with 12/14/16 hex
  **beadlock bolts** per side.
* **Wheel face**: 8/10 heavy radial spokes per side (two opposite spokes in orange as the rim accent, the other side
  rotated by half a pitch), ventilated **brake rotor** (steel ring r 0.40..0.497·R + dark vent ring + dark hat) visible
  behind the spokes, hub cylinder, hub flange, orange hub ring, dark centre cap with orange centre, 6/8/8 hex **lug nuts**
  per side, **valve stems** (dark stem + rubber cap) on the rim dish.
* Removed the Stage 5.6 "rounded shoulder torus" toy look; everything is crisp bevelled boxes / smooth revolves.

### 2.2 Suspensions `SM_Con_wheelsusp_1/3/5` (static, cell space 0..D, top face z = D)
Space-Engineers-style suspension tower, everything on the outer (−Y) side at `y ≤ 0.212·D` except the concentric hub:
* **Ceiling subframe**: two bolted side rails (y 0.043..0.187·D and 0.813..0.957·D) with raised light mounting plates
  and 6 flush hex bolts each (tips at z = D), orange inner trim strips, 8 side rivets per rail, two dark end cross beams
  with light clamp strips and 4 flush bolts each, and 4 diagonal corner gussets.
* **Drop tower**: bevelled tower shell with a dark recessed web panel, 4 light **vent slats** over the panel, an orange
  **hazard band** near the bottom, 6 face bolts, a device **foot clevis** block at the bottom and 2 diagonal braces to the
  rail.
* **Upper A-arm**: two rail pivot brackets (device pivot blocks, pivot bolts with hex caps), two beams to the ball joint,
  a light web plate tying the beams, ball joint sphere with rubber boot + orange clamp ring.
* **Lower trailing wishbone**: two legs in a V from the foot clevis to the lower ball joint, light pivot bushings with
  orange end caps, a light web brace, ball joint sphere with rubber boot + orange clamp ring.
* **Steering knuckle / hub carrier**: bevelled carrier block, top/bottom ball-joint ears with clamp bolts, rear steering
  arm with track-rod end (ball joint + rubber boot), 20-sided bearing hub, light **hub flange** (r = 0.088·D) with a
  **6-stud circle**, **CV axle stub** (r = 0.045·D reaching y = 0.300·D, dark end cap) plugging into the rotating wheel
  hub, 4 knuckle face bolts.
* **CV axle**: inner tulip joint sphere + dark collar, **ribbed rubber bellows boot** (revolved 12-band bellows with
  smooth normals, r 0.022..0.074·D), two dark clamp rings and the light shaft.
* **Coil-over**: top mount bracket with two ears + pivot bolt + hex caps, lower clevis + eye, dark damper body, device
  seal head, orange collar, device preload ring, light piston rod, two light spring seats with dark retainers, rubber bump
  stop, **orange helix spring** (10/11/12 coils, 8 points per coil, 6-sided swept tube, true helix) and a **piggyback
  reservoir** (light cylinder, device end caps, orange band, two dark clamps) offset 0.060·D from the damper axis.
* **Hydraulics / electrics**: rubber **brake hose** (6-point swept tube, 5 sides) routed tower → wishbone → knuckle with
  3 light clips; **sensor block** on the knuckle front-top with orange pin and a dark cable up to the rail.
* **Splash guard**: two-segment curved inner-fender arc (arc-plate, r 0.512..0.540·D, angles 118°..155° in the XZ plane,
  y 0.190..0.210·D — outside the tire sidewall, inside the cell) with an orange end tip and a strut to the rail.
* **Step rung** on the tower outer face near the bottom.

### 2.3 Track pads `SM_Con_trackpad` (origin = link centre, 24 × 100 × 8, +Z = outer ground face)
144 tris (was 132) — cheap for 38/71/130 instances per preview and up to ~137 instances × 2 tracks in a 3×16 vehicle:
* steel shoe plate (−11.4..11.4 X, −49.4..49.4 Y, z −1.8..1.8, MetalDark);
* outer face: **centre steel grouser bar** reaching z = +4 (x ±2.6), **two rubber contact pads** reaching y = ±50 and
  z = +3.3 (x 3.4..8.0), **two raised steel end-connector plates** (x ±(8.4..11.2), z 1.8..2.3);
* inner face: **stepped guide horn** (base 10.4 × 8.4 cm at z −2.6..−1.8, tip 6.8 × 5.6 cm at z −4.0..−2.6) → −4 bound;
* **hinge-pin knuckles** at both X ends (device hex cylinders r = 1.2 at x = ±10.8, y ±48.6, z = 0.4) → ±12 bound, adjacent
  links meet exactly at x = ±12 so the pins read as a continuous hinge line at the 24 cm pitch.
* Geometry rules: tall parts (z > 2.3) stay within |x| ≤ 8.0 so the rigid 24 cm link wraps the r = 32 cm (idler) and
  r = 38 cm (sprocket) belt arcs with < 0.25 cm corner dip → preview loop lift back to 0.010–0.104 cm (Stage 5.6:
  0.02–0.11 cm).

### 2.4 Road roller `SM_Con_trackroller` (origin = centre, spin Y, r 24, width 100)
744 tris (was 576): rubber tire band revolved around Y (12-point closed profile, 14 segments, smooth) with rounded
shoulders, tread wear grooves at |y| ≈ 15..16 cm and a **centre guide-horn groove** (radius 18.5 cm for |y| < 6.8 cm);
per side a steel side disc at y = ±48.6..±50.3, a dark hub collar and an **orange hub cap** protruding to the sidewall
(bounds normalised to exactly ±24 / ±50); dark centre drum between the halves.

### 2.5 Drive sprocket `SM_Con_tracksprocket` (origin = centre, spin Y, r 34, width 100, 12 teeth × 2 rows)
1,176 tris (was 672): two **extruded 12-tooth rings** (22 cm wide rows at |y| 22..44; flat-shaded trapezoid teeth:
root radius 26.2 cm, tip radius 34.0 cm, ±6.5° tip land, 4° root valley, tooth 0 centred at 0° so X/Z bounds are exact
after Y/XZ normalisation), a chamfered **backing web disc** (r 6..26.8) per side with a **6-bolt circle** on the web
face, light hubs, **orange hub caps** reaching y = ±50, dark central drum with chamfered ends and an **orange centre
band** (visible between the rows through the open sides). Rollers/idler/sprocket all remain 100 cm wide modules that the
actor scales in Y by W/100.

### 2.6 Idler `SM_Con_trackidler` (origin = centre, spin Y, r 28, width 100)
762 tris (was 480): rubber rim revolved around Y (12-point closed profile, 12 segments) with **centre guide-horn groove**
(r 23.2 cm for |y| < 7.2 cm) and rounded shoulders; per side a **dished steel disc** (open revolve: lip → flat face →
dish → hub boss), a **5-bolt circle** on the face, an **orange hub cap**; dark central hub drum.

### 2.7 Track frame `SM_Con_trackframe_1x5/2x9/3x16` (static housing, cell space, pivot = cell min corner)
7,440 / 7,588 / 8,032 tris (was 1,580 / 1,668 / 1,932). **Deck** (z 91.5..100, full L × W footprint): bevelled slab,
orange edge trims, dark deck skin with 16 flush light rivets, two light mounting plates at 0.10 L / 0.90 L (z 97..100,
8 flush dark bolts + flush dark hatch plate + 4 orange lifting-eye bolts each), 2/3/6 device cross members with orange
top markers and flange bolts, two **cable conduits** (dark 8-sided tubes at z ≈ 98.65, y = 0.31 W / 0.69 W) with light
clamps at both ends, one raised dark deck hatch with orange handle. **End hulls** (only `x ∈ [0, 34]` and `[L−34, L]`,
`z ∈ [8, 91.5]`, y 2..W−2 inside the deck): dark prismatic hull body with sloped lower nose; longitudinal light stiffener
bands under the deck; **3 bolted side armour panels per side** (y 0.75..2.35 / W−2.35..W−0.75) with 4 light hex bolts
each, **2 dark vertical I-beam ribs** at the panel joints with bolts, **3 diagonal orange hazard stripes** on the middle
panel per side, 4 diagonal **gusset braces** from the deck underside to the armour corners, **2 vent grilles** per side on
the upper shoulder; **end face** (x = 0 / x = L): light upper access panel with dark ID plate, **orange hazard plate**
with 2 dark bars, device service hatch, light lower tensioner/skid cover; flush hex bolts ending exactly at the cell
end; **2 pairs of tensioner / final-drive adjuster caps** (dark cylinder + orange centre tip reaching x = 0 / x = L) with
cover bolts; **4 orange-free tow shackle rings** – 2 dark torus shackle rings per end on light brackets (in the XZ plane,
x 0.2..9.2 from the end); **return-roller brackets** with bolts at the bottom hull edge (x ≤ 34 / ≥ L−34).
Validated: bounds `(0,0,8)..(L,W,100)`, 0 vertices/centroids inside the belt loop silhouette
`x ∈ [35, L−35], z ∈ [0, 90]`.

### 2.8 Preview assemblies `SM_Con_track_1x5/2x9/3x16` (cell space, full assembly, Nanite ON)
17,082 / 29,128 / 50,422 tris (was 9,476 / 19,104 / 36,372): the new frame + closed belt of the new pads (38 / 71 / 130
links, pitch 24 cm, scaled in Y to W), the new toothed sprocket and idler (1 / 2 / 3 copies across Y), and 3 / 5 / 8
road-wheel rows × 1 / 2 / 3 widths. Reference layout unchanged: sprocket `(80, W/2, 42)`, idler `(L−74, W/2, 36)`, rollers
`z = 32` evenly between `x = 146` and `x = L−134`. Loop lift 0.103 / 0.010 / 0.104 cm (polygon dip of the arc pads,
computed from the real pad vertices), bounds `(0, 0, 0.01)..(L, W, 100)`, belt x extent 37.98..462.02 / 37.96..862.05 /
37.99..1562.01, belt max z 83.9–84.0 (deck clearance 7.5 cm).

## 3. Contract preserved (what the generator + UE scripts verify)

| Contract item | Status |
|---|---|
| Mesh names, asset paths, 16 meshes | unchanged |
| Material slots → existing `MI_Con_*` instances, no new materials | 6 instances reused, 0 new |
| Wheel bounds `(±D/2, ±0.275D, ±D/2)`, X/Z diameter exactly D, Y-symmetric | exact (imported bounds equal to 0.00 cm) |
| `SM_Con_trackpad` bounds `(-12,-50,-4)..(12,50,4)` | exact |
| Roller ±24/±50/±24, sprocket ±34/±50/±34, idler ±28/±50/±28, all centred at origin, axle Y | exact |
| Suspension inside `0..D`, top face `z = D`, pivot cell min corner | bounds within `(0.61,0.5,12.8)..(97,96.14,100)` etc., top exactly D (bolt/plate tips at z = D) |
| Zero suspension points inside the rotating tire cylinder except concentric axle stub/hub flange (r ≤ 0.088·D + 0.2 cm, reaching y = 0.300·D) | **0** intrusion points (vertices + triangle centroids, 0.25 cm margin); generator check tightened from 0.11·D to 0.088·D + 0.2 cm |
| Frame bounds `(0,0,8)..(L,W,100)`, belt loop silhouette free | exact, **0** points inside `x ∈ [35.3, L−35.3], z < 90.5` |
| Preview bounds `(0,0,≤0.30)..(L,W,100)`, pads clear of hull/deck | `(0,0,0.01)..(L,W,100)`, 0 pad points touching hull/deck |
| Nanite ON only for `SM_Con_track_1x5/2x9/3x16` | verified (`nanite_on` = those 3 only, valid Nanite data) |
| One box collision element = mesh bounds | 16/16 (`collision_boxes = 1`, conforms to bounds) |
| Source geometry quality | 0 degenerate triangles, 0 flipped triangles (winding vs normal), 0 non-unit normals on all 16 meshes |

New checks added to `verify_vehicle_assets.py` (and inlined into `import_vehicle_assets.py`): every mesh must carry the
generator's `checks` block and the verify script fails if `degenerate_tris`, `flipped_tris`, `bad_normals` are missing or
non-zero, or if `tire_intrusion_points` (suspensions) / `belt_loop_points_inside` (frames) are non-zero. The manifest now
stores these values plus triangle budgets and preview belt metrics, and the report JSONs are stage `5.9`.

## 4. Pipeline usage (unchanged commands)

```
# 1) generate glTFs + manifest + generator-side validation (numpy only, deterministic, ~6 s)
python Scripts/vehicles/gen_vehicle_assets.py
python Scripts/vehicles/gen_vehicle_assets.py --only SM_Con_wheel_3   # single mesh debug (no manifest rewrite)

# 2) import into UE 5.9 (headless commandlet; skips meshes whose glTF sha1 did not change)
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/vehicles/run_import.ps1 -LogName stage59_vehicles_import
#    -> /Game/Construction/Meshes/SM_Con_* + Scripts/vehicles/import_report.json

# 3) independent verification in a fresh headless commandlet
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/vegetation/run_ue_python.ps1 -Script Scripts/vehicles/verify_vehicle_assets.py -LogName stage59_vehicles_verify
#    -> Scripts/vehicles/verify_report.json
```

Files:
* `Scripts/vehicles/gen_vehicle_assets.py` — rewritten geometry (`revolve`, `extrude_y`, `arc_plate_y`, `bolt_circle`,
  `hex_bolt`, `radial_box_tilt`, `normalize_centred` helpers + new wheel / suspension / pad / roller / sprocket / idler /
  frame / preview builders) and strengthened validation (geometry quality, tightened tire rule, frame tri budget, etc.).
* `Scripts/vehicles/import_vehicle_assets.py`, `Scripts/vehicles/verify_vehicle_assets.py` — stage strings 5.9 and the
  new manifest geometry-guarantee checks (the `[Exo56]` / `[Exo56V]` log prefixes are kept so `run_import.ps1` continues
  to detect script errors).
* `SourceArt/Vehicles/SM_Con_*.gltf`, `SourceArt/Vehicles/manifest_vehicles.json` — regenerated sources.
* `Content/Construction/Meshes/SM_Con_{wheel,wheelsusp,track,trackframe,trackpad,trackroller,tracksprocket,trackidler}*.uasset` — re-imported (16/16 fresh).
* `Scripts/vehicles/import_report.json`, `Scripts/vehicles/verify_report.json` — stage 5.9 results.

## 5. Verification results (this run)

* Generator: `16 meshes ... validation OK`, 0 problems; 0 degenerate / flipped triangles / bad normals; 0 tire-cylinder
  and 0 belt-loop intrusions (all recorded in `manifest_vehicles.json`).
* Headless import (`stage59_vehicles_import.log`, 132.6 s): 16/16 fresh imports (4 re-imported after the pad tweak, 12
  reused by glTF sha1), 6 existing `MI_Con_*` reused, 0 new materials, 0 errors, 0 warnings; inline verification 16/16 OK.
* Independent headless verification (`stage59_vehicles_verify.log`): 16/16 meshes OK, 0 errors, 175,507 triangles,
  Nanite on `SM_Con_track_1x5/2x9/3x16` only.
* Offline software renders of the generated glTFs (wheel 1/3/5 both sides, suspension 1/3 both sides, pad both faces,
  roller, sprocket, idler, frame 1x5/2x9, preview 1x5/2x9/3x16) were inspected and look as described in section 2.
* No Editor C++ build and no `ExoSelfTest` were run (no code was changed).

## 6. What to check in the live game (not verified here — no windowed game/editor was launched)

* **Wheels**: wheel centre placement in the cell, spin around Y in the correct rolling direction (tread chevrons should
  rotate like a real tire), steering yaw, both wheel faces (the inner side has the same spoke/beadlock/hub detail).
* **Suspension**: hub flange/axle stub visually plugging into the rotating wheel hub for 1×1, 3×3, 5×5 wheels; coil-over
  and wishbone not clipping the tire through full travel/steer (geometry contract guarantees no intersection at rest;
  suspension is static so large wheel travel may show gaps/overlap as before).
* **Track pads**: grouser side (+Z) facing outward/ground, guide horn (−Z) facing the rollers/sprocket and running in
  the roller/idler centre grooves; hinge pins lining up link to link (pitch 24 cm, X scale = LoopLen / (24·NumPads) is ≈1);
  pads not visually clipping the deck (top run z ≈ 84 + pad ≈ 8 cm under the deck at 91.5) or the hull ends.
* **Sprocket / idler / rollers**: teeth read as 12 per row and engage the pads on the rear arc; orange band/caps visible
  from the side; rollers at z = 34 with W/100 Y-scale look continuous at width seams for 2×9 / 3×16 (each 100 cm module is
  self-contained; the seam shows the side discs/hub caps of adjacent modules, as intended).
* **Frames**: end hulls (x 0..34, L−34..L) wrap the sprocket/idler arcs without touching the belt; hazard stripes on the
  side armour face outboard; deck items (plates, hatches, conduit clamps, cross members; max z = 100) do not z-fight with
  structures placed on top; tow rings / adjuster caps on the end faces do not stick out of the cell.
* **Preview / icon meshes**: ghost placement, inventory icon and built preview of 1×5 / 2×9 / 3×16 tracks (Nanite on,
  belt sitting on z ≈ 0).
* **Performance in a dense vehicle** (e.g. 3×16 tracks × 2 sides + several 5×5 wheels): pads 144 tris (was 132), roller
  744 (was 576), sprocket 1,176 (was 672), idler 762 (was 480), wheels 8–11k (was 4–5.6k), suspension 7.7–7.8k (was
  3.3–4.2k), frame ISM 7.4–8.0k per block (was 1.6–1.9k, drawn as ISM, Nanite off). Expect a moderate GPU/instance cost
  increase on wheels/suspensions/frames while per-frame transform updates are unchanged; check frame time in the densest
  vehicle and with several vehicles on screen.
* **Material look**: all meshes only use the existing `MI_Con_*` palette — check that the tuned accent balance (orange
  beadlock rings, sidewall rings, hub caps, hazard bands/stripes, spring) reads well under the project's lighting.

## 7. Notes / limitations / integrator follow-ups

* **No Source changes needed** — no `Source/*`, `UI/*`, `Config/*` file was touched. The actor code's assumptions
  (mesh paths, pivots, sizes, pad ±12/±50/±4 envelope, roller/idler/sprocket radii and widths, guide-horn groove at
  |y| < 6–7 cm, frame free zone) still hold.
* **Reference preview loop vs actor loop**: the actor's runtime belt loop is a stadium (R_End = 40, XMargin = 40,
  ZBot = 10, ZTop = 90) while the preview/icon meshes keep the Stage 5.6 reference layout (sprocket at x = 80, z = 42;
  idler at L−74, z = 36) — unchanged, the preview is not used at runtime.
* **Sprocket tooth count / phase**: teeth are now polygon teeth on two 22 cm rows; tooth 0 sits at angle 0°. The actor
  spins the sprocket by `WheelAngleRad` (belt travel / 0.40 m) as before — tooth-to-pad phase is purely visual and was
  not tuned in-engine.
* **Tri counts** vs the suggested ranges: wheels 8.2–11.4k (target ~10–18k, small 1×1 slightly below), suspensions
  7.7–7.8k (target ~8–16k), frames 7.4–8.0k, previews 17–50k (target 30–80k for 1×5/2×9 slightly lower), pad 144,
  roller 744, sprocket 1,176, idler 762 — all inside the generator budgets and chosen to balance the many track
  instances against visual detail.
* **No LODs** authored (single LOD per mesh as before); collision stays a single box per mesh.
* **Not verified in-engine**: lighting/material appearance with the real `MI_Con_*` materials (only offline preview
  colours were rendered), runtime animation/placement (sections 6), packaged build.
* No git commits were made (workspace is not a git repo anyway).

---

## 8. Stage 6 — SE-style wheel-suspension redesign (follow-up: "полностью переделай модельки колес, как в Space Engineers")

The six wheel/suspension meshes (`SM_Con_wheel_1/3/5`, `SM_Con_wheelsusp_1/3/5`) were **fully redesigned** in the
Space-Engineers Wheel-Suspension idiom; the ten caterpillar-track meshes (`SM_Con_track*`, `SM_Con_trackframe_*`,
`SM_Con_trackpad/roller/sprocket/idler`) are **byte-identical to Stage 5.9** (generation code untouched, imported as
reused by glTF sha1). No materials/slots were added, no Source/UI/Config files touched, same names/paths/pivots/axes/bounds.

### 8.1 Tris & bounds (Stage 5.9 → Stage 6)

| Mesh | Stage 5.9 tris | Stage 6 tris | Bounds min .. max (cm) | Slots | `.uasset` |
|---|---:|---:|---|---|---|
| `SM_Con_wheel_1` | 8,160 | **7,028** | (-50, -27.5, -50) .. (50, 27.5, 50) | Rubber, MetalPanel, DeviceMetal, MetalLight, MetalOrange | 201 KB |
| `SM_Con_wheel_3` | 10,168 | **8,492** | (-150, -82.5, -150) .. (150, 82.5, 150) | Rubber, MetalPanel, DeviceMetal, MetalLight, MetalOrange | 198 KB |
| `SM_Con_wheel_5` | 11,408 | **9,660** | (-250, -137.5, -250) .. (250, 137.5, 250) | Rubber, MetalPanel, DeviceMetal, MetalLight, MetalOrange | 216 KB |
| `SM_Con_wheelsusp_1` | 7,655 | **7,934** | (0.49, 2.16, 28.50) .. (99.51, 96.50, 100.0) | MetalPanel, MetalLight, MetalDark, MetalOrange, DeviceMetal, Rubber | 252 KB |
| `SM_Con_wheelsusp_3` | 7,751 | **8,030** | (1.46, 6.47, 85.49) .. (298.54, 289.50, 300.0) | MetalPanel, MetalLight, MetalDark, MetalOrange, DeviceMetal, Rubber | 248 KB |
| `SM_Con_wheelsusp_5` | 7,847 | **8,126** | (2.43, 10.78, 142.49) .. (497.57, 482.50, 500.0) | MetalPanel, MetalLight, MetalDark, MetalOrange, DeviceMetal, Rubber | 246 KB |

Totals now: **16 meshes, 171,788 tris** (was 175,507 in Stage 5.9); wheel+suspension `.uasset` 1.36 MB. Wheel/suspension
triangle budgets unchanged (7–18k each); Nanite still off for all six.

### 8.2 New wheel design (`SM_Con_wheel_*`) — Space-Engineers industrial wheel

* **Tire**: massive flat-shouldered carcass (smooth closed revolve, 21-point profile, 44/56/64 segments, flat tread base
  at 0.95·R, chamfered shoulders, smooth sidewall bulge, half-width 0.55·R = 0.275·D) — no ribbed sidewall, no orange
  sidewall rings, no beadlock rings.
* **Tread**: large chevron blocks in two rows (14/18/22 per row, h = 0.035..0.315·R), both rows tilted ±17° in the same
  phase so they meet at the centreline as V-shaped chevrons ("ёлочка"), block length ≈ 60 % of the pitch with wide
  grooves between them, radial 0.934..1.000·R, crisp bevels; plus 14/18/22 shoulder lugs per side (h = 0.37..0.54·R,
  0.868..0.972·R) phase-shifted to continue the chevrons over the shoulder.
* **Rim**: heavy steel dished rim (closed revolve, 12-point profile: outer flange lip r = 0.630·R at |y| = 0.36..0.468·R,
  dish down to the barrel at r = 0.505·R) with **5 wide heavy spokes per side** (radial 0.195..0.560·R, 0.22·R wide,
  recessed at |y| = 0.225·R, bevel 0.045·R) — clean industrial sunburst, no orange spokes.
* **Brakes**: device **brake drum** behind the spokes (body r 0.30..0.40·R, |y| ≤ 0.045·R + dark outer lip ring to
  0.465·R, |y| ≤ 0.085·R) visible through the spoke windows on both sides.
* **Hub**: large light hub body r = 0.235·R, device face boss r = 0.198·R, **8-bolt circle** (r = 0.150·R), 12-sided
  light centre cap with an **orange centre marking**, and a restrained **orange hub ring** (thin torus around the hub
  base) — the only orange on the wheel.

### 8.3 New suspension design (`SM_Con_wheelsusp_*`) — SE suspension housing with fender

* **Ceiling mounting ring frame** (z = D−t .. D, t = 8 + 0.02·D cm): two broad metal side plates (y 0.035..0.195·D and
  0.805..0.965·D) + two dark end cross plates (x 0.035..0.155·D / 0.845..0.965·D), open in the middle above the tire;
  raised light saddle plates, 5 flush dark bolts + 2 orange bolts per side plate, 2 bolts per cross plate, orange
  markers on the cross plates, dark underside ribs, corner gusset blocks and trim strips. All bolt tips at z = D.
* **Cast housing block** (rear, x 0.060..0.285·D, y 0.050..0.180·D, z 0.335·D..zt): massive bevelled block with top collar,
  rear gusset web, orange hazard band, dark web panel with 3 light louvre bars, 4 face bolts, 2 front truss ribs, lower
  data plate, lifting eye (torus), bottom device clevis + swing-arm pivot boss (cylinder along X with orange end caps).
* **Fender / cowl (SE-style)**:
  * outer arch shell over the wheel's upper half — arc plate around the Y axis at the wheel centre, r 0.431..0.500·D
    (0.862..1.000·R), angles 8°..172°, y 0.194..0.220·D (just outside the tire sidewall band y ≥ 0.225·D), with a dark
    rolled inner lip (r 0.425..0.448·D, y 0.190..0.214·D), an orange top band (60°..120°), 6 arch rivets, a short front
    mud flap (−12°..8°) and a longer rear mud flap (172°..200°), both with orange tips;
  * two full-width **tread shoulder cowls** wrapping over the tire shoulders: r 0.505..0.535·D (> tire radius 0.5·D),
    angles 26°..64° and 116°..154°, y 0.06..0.94·D, each with an orange stripe (r 0.532..0.542·D, 34°..56° / 124°..146°);
  * 6 radial spars (y 0.147..0.197·D, r 0.415..0.532·D) tying the arch to the cowls and 2 hanger blocks tying the arch
    to the ceiling side plates.
* **Running gear**: chunky trailing **swing arm** from the pivot boss (0.262, 0.112, 0.358)·D to the knuckle (0.466,
  0.150, 0.478)·D (0.074 × 0.086·D section) with dark + light I-beam flanges and an **orange hazard sleeve** near the
  pivot; **upper radius rod** from the housing boss (0.262, 0.120, 0.720)·D to the knuckle top ball joint with rubber
  boot; **steering knuckle / hub carrier** (device block 0.436..0.566 × 0.140..0.206 × 0.352..0.648·D) with two dark
  arm ears, **caliper housing** with orange stripe, steering arm with track-rod end ball joint + rubber boot and a short
  tie rod; bearing hub (r 0.115·D) + hub flange (r 0.088·D) with 6 studs + concentric axle stub to y = 0.300·D with dark
  cap and a **ribbed rubber CV bellows boot** (revolved, r ≤ 0.074·D) between flange and wheel hub.
* **Coil-over** (ceiling bracket at (0.310, 0.085, zt−0.016)·D → swing arm clevis at ≈(0.334, 0.090, 0.452)·D): dark top
  bracket, device ears, pivot bolt with hex caps, dark damper body, device seal head, orange collar, device preload ring,
  two dark threaded lock collars, helper divider ring, light piston rod, rubber bump stop, two light spring seats with
  dark retainers and an **orange helix spring** (10/11/12 coils, 8 pts per coil, 6-sided swept tube), plus a short
  **piggyback reservoir** (light canister, device end caps, orange band, 2 dark clamps, rubber link hose).
* **Brake hose** (rubber swept tube, 2 light clips) from the housing to the knuckle + **sensor block** with orange pin.

### 8.4 Contract & verification (Stage 6 run)

* Generator validation: `16 meshes ... validation OK`; wheel bounds exactly `(±D/2, ±0.275D, ±D/2)`; suspension inside
  `0..D` with top face at z = D; **0** suspension vertices/centroids inside the tire cylinder (same 0.25 cm margin rule,
  only the concentric hub flange/studs/axle stub/CV boot with r ≤ 0.088·D + 0.2 cm enters the hub bore); 0 degenerate,
  0 flipped, 0 non-unit normals on all 16; track checks unchanged and still 0 belt-loop points inside the frame silhouette.
* Headless import (`stage59_vehicles_import.log`, 32.3 s, attempt 1): 6 fresh imports (the 3 wheels + 3 suspensions),
  10 reused by glTF sha1 (all track meshes), 16/16 verified OK, 0 errors, 0 warnings, 6 existing `MI_Con_*` reused,
  0 new materials, Nanite on only `SM_Con_track_1x5/2x9/3x16`.
* Fresh-commandlet `verify_vehicle_assets.py`: 16/16 meshes OK, 0 errors, 171,788 tris, stage 5.9 reports regenerated
  (`Scripts/vehicles/import_report.json`, `verify_report.json`).
* Offline software renders inspected: wheels 1/3/5 from both sides and suspension+wheel composites for 1×1 and 3×3 from
  outer / tire / front angles (SE-style wheel in the fender cowl reads correctly, wheel face visible below the arch).
* Still **not verified in-engine**: live-game lighting with real `MI_Con_*`, wheel spin/steer/travel animation with the
  new fender cowls (the static fender clears the tire cylinder at rest by construction: cowls at r ≥ 0.505·D, arch at
  y ≤ 0.220·D outside the tire width; the wheel itself never exceeds radius 0.5·D), icon/preview rendering, packaged build.
