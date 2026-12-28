# TREES.md — Stage 2: Species Registry, Procedural Trees, Shrubs, Grass and Axe

Owner: **Agent 2 (Trees & Procedural Models)**.
Files owned by this work:

| File | Purpose |
|---|---|
| `Source/ExoWorld/Vegetation/ExoVegetationSpecies.cpp` | Built-in registry of all 13 species (implements `ExoVegetationSpecies.h`, header unchanged). |
| `Scripts/vegetation/gen_vegetation_meshes.py` | Deterministic procedural glTF 2.0 generator + validator + manifest writer. |
| `SourceArt/Vegetation/Generated/*.gltf` (46 files) + `manifest_generated.json` | Generated fallback meshes + machine-readable manifest. |
| `TREES.md` | This document. |

Related (not owned here): `Vegetation/ExoVegetationTypes.h` (species enum), `ExoVegetationSpecies.h`, `ExoVegetationRenderLibrary.*`
(manifest reader), `ExoVegetationGenerator.*` (placement), `ExoWindSubsystem.*` (wind clock), `Scripts/vegetation/import_vegetation_assets.py`
(Agent 6 import + materials), `ExoPlayerCharacter.*` (axe attachment).

---

## 1. Species registry (`FExoVegetationSpeciesRegistry`)

`ExoVegetationSpecies.cpp` stores one immutable `TArray<FExoSpeciesDef>` indexed by `EVegetationSpecies` (slot `i` always holds the
definition of enum value `i`; the table is filled by a `switch` over the enum, not by positional `Add`). The table is built exactly once
inside a function-local `static const` (C++11 magic statics → thread-safe). Every accessor is a pure read, so background chunk jobs,
worker threads and the game thread can query it concurrently. No allocation happens after the first call except the `FString` copies
returned by `GetKey` / `GetDisplayName`.

Semantics:

* `Get(Species)` — invalid enum values (≥ `Count`, e.g. a corrupt `uint8`) are clamped to **Spruce**; never returns null.
* `GetByIndex(Index)` — out-of-range indices (negative or ≥ 13) are clamped to **Spruce** (`Table[0]`).
* `IsShrub` → `ShrubLow..ShrubBroad`; `IsGrass` → `GrassMeadow..GrassDry`; `IsTree` (inline in header) → `Spruce..Beech`.
* `GetKind` / `GetKey` / `GetDisplayName` / `VariantCount` → forward to `Get(Species)` (so they inherit the Spruce fallback).
* Unknown / corrupted values therefore always behave like a Spruce tree, never crash and never return empty strings.

### 1.1 Species table (single source of truth)

World-space values at spawn scale 1.0 (cm unless noted). `VisualKey` == `Key`; asset base names are
`SM_Tree_<Key>_<v>`, `SM_Shrub_<Key>_<v>`, `SM_Grass_<Key>_<v>` (and `_lod`).

| # | Enum | Key / VisualKey | DisplayName | Kind | Conifer | Height cm | Radius cm | HP | AxeScale | Wood kg/m³ | Sway | Flutter | Collision | Variants | DensityWeight | AudioProfile |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | Spruce | `spruce` | Spruce | Tree | yes | 1700–3200 | 30–55 | 110 | 1.0 | 480 | 0.95 | 1.05 | yes | 3 | 0.90 | `conifer` |
| 1 | Fir | `fir` | Fir | Tree | yes | 1200–2300 | 26–46 | 100 | 1.0 | 470 | 0.90 | 1.10 | yes | 3 | 1.10 | `conifer` |
| 2 | Pine | `pine` | Pine | Tree | yes | 1300–2600 | 28–50 | 125 | 1.0 | 520 | 0.85 | 0.95 | yes | 3 | 0.85 | `conifer` |
| 3 | Birch | `birch` | Birch | Tree | no | 900–1600 | 16–28 | 75 | 1.0 | 650 | 1.15 | 1.30 | yes | 3 | 1.00 | `birch` |
| 4 | Oak | `oak` | Oak | Tree | no | 1100–1900 | 40–75 | 165 | 1.0 | 740 | 0.80 | 0.90 | yes | 3 | 1.05 | `broadleaf` |
| 5 | Beech | `beech` | Beech | Tree | no | 1200–2100 | 30–55 | 135 | 1.0 | 720 | 0.95 | 1.00 | yes | 3 | 1.00 | `broadleaf` |
| 6 | ShrubLow | `shrub_low` | Low Shrub | Shrub | no | 45–90 | 45–75 | 28 | 1.0 | 600 | 1.50 | 1.75 | no | 2 | 1.20 | `shrub` |
| 7 | ShrubThicket | `shrub_thicket` | Dense Thicket | Shrub | no | 80–140 | 70–110 | 36 | 1.0 | 600 | 1.30 | 1.55 | **yes** | 2 | 1.05 | `shrub` |
| 8 | ShrubTall | `shrub_tall` | Tall Shrub | Shrub | no | 140–220 | 55–90 | 45 | 1.0 | 600 | 1.20 | 1.40 | **yes** | 2 | 0.90 | `shrub` |
| 9 | ShrubBroad | `shrub_broad` | Broadleaf Shrub | Shrub | no | 90–160 | 90–130 | 40 | 1.0 | 600 | 1.40 | 1.65 | no | 2 | 0.95 | `shrub` |
| 10 | GrassMeadow | `grass_meadow` | Meadow Grass | Grass | no | 25–55 | 20–35 | 0 | 0.0 | 0 | 1.80 | 1.20 | no | 2 | 1.00 | `grass` |
| 11 | GrassTall | `grass_tall` | Tall Grass | Grass | no | 60–120 | 22–35 | 0 | 0.0 | 0 | 2.10 | 1.20 | no | 2 | 0.80 | `grass` |
| 12 | GrassDry | `grass_dry` | Dry Grass | Grass | no | 30–70 | 20–35 | 0 | 0.0 | 0 | 2.00 | 1.20 | no | 2 | 0.70 | `grass` |

Design notes / conventions:

* **Trees** all have `AxeDamageScale = 1.0`, `bHasCollision = true`, 3 variants. With axe base damage 25 HP per hit this gives
  3 hits (birch 75), 4 hits (fir 100, spruce 110, pine 125), 5–6 hits (beech 135, oak 165).
* **Shrub radius fields** are the footprint radius ranges used by placement. `bHasCollision` marks plants that take part in
  collision / axe capsule traces. The simplified collision capsule radii for the two colliding shrubs live in gameplay code
  (constant convention, documented here because `FExoSpeciesDef` has no dedicated field):
  **`shrub_thicket` capsule radius 55 cm**, **`shrub_tall` capsule radius 35 cm** (half-height follows the spawned height).
* **Grass**: `BaseHealth = 0`, `AxeDamageScale = 0`, `WoodDensityKgM3 = 0`, no collision, never an axe target, not persisted.
  `DensityWeight` 1.0 (meadow) / 0.8 (tall) / 0.7 (dry) is the relative ecological density multiplier consumed by
  `FExoVegetationGenerator`.
* `WindSwayScale` / `WindFlutterScale` are per-species amplitudes: raw (swaying) trunks for oak/pine/spruce, light fluttery birch
  (highest flutter 1.30), strongest sway for tall grass (2.10) and low/thicket shrubs (1.3–1.5).
* `AudioProfile` values are limited to the five documented profiles: `conifer`, `broadleaf`, `birch`, `shrub`, `grass`.
* The header was not modified; all field names/signatures are exactly as declared in `ExoVegetationSpecies.h`.

---

## 2. Procedural fallback meshes (`gen_vegetation_meshes.py`)

### 2.1 Regeneration

```powershell
# from the repository root, any Python 3.10+ with numpy
python Scripts/vegetation/gen_vegetation_meshes.py                        # regenerate everything + validate + manifest (~10 s)
python Scripts/vegetation/gen_vegetation_meshes.py --validate-only        # no regeneration: validate existing files & rebuild manifest
python Scripts/vegetation/gen_vegetation_meshes.py --only tree            # tree | shrub | grass | axe | all
python Scripts/vegetation/gen_vegetation_meshes.py --out <dir>            # alternative output directory
```

* Output directory: `SourceArt/Vegetation/Generated/` (46 `.gltf` files + `manifest_generated.json`, **22.1 MB total**).
* Deterministic: every asset uses `random.Random(seed_for(asset_name))` with a SHA-256 derived seed; two consecutive runs produce
  byte-identical files (verified by SHA-256 diff = 0). No timestamps or random OS state are used.
* Exit code 0 only if all 46 files exist and pass validation; the summary table with triangle counts is printed to stdout.
* Pure Python + numpy (validated with Python 3.12.10 / numpy 1.26.4); no external downloads, no other dependencies.

### 2.2 Output naming contract

| Group | Detailed | Low LOD |
|---|---|---|
| Trees (6 species × 3) | `SM_Tree_<key>_<0|1|2>.gltf` | `SM_Tree_<key>_lod.gltf` (1 per species) |
| Shrubs (4 species × 2) | `SM_Shrub_<key>_<0|1>.gltf` | `SM_Shrub_<key>_lod.gltf` |
| Grass (3 species × 2) | `SM_Grass_<key>_<0|1>.gltf` | `SM_Grass_<key>_lod.gltf` |
| Axe | `SM_Axe.gltf` | — |

`<key>` is the species key from §1.1 (`spruce`, `fir`, `pine`, `birch`, `oak`, `beech`, `shrub_low`, `shrub_thicket`,
`shrub_tall`, `shrub_broad`, `grass_meadow`, `grass_tall`, `grass_dry`).

### 2.3 glTF 2.0 layout

* **Coordinates**: glTF standard, **+Y up**, right-handed, **units = metres**. Trees/shrubs/grass have their base at the origin
  `(0, 0, 0)` with height along `+Y`; root tips and stem bases may dip a few cm below `y = 0` (hidden by terrain). Unreal Interchange
  converts glTF metres → UE centimetres (×100) and Y-up → Z-up automatically, so an imported tree is at its nominal height in cm with
  its pivot on the ground.
* **No external files**: one buffer, embedded as `data:application/octet-stream;base64,...`. Standard Interchange glTF import handles it.
* **One scene → one node (`nodes[0]`, named like the asset) → one mesh → 1–2 primitives** (`mode: 4`, triangles). One primitive per
  material, and **material index == primitive index**:

  | Asset | Primitive 0 | Primitive 1 | Materials |
  |---|---|---|---|
  | Trees, Shrubs | `Bark` (trunk, roots, branches, stems, twigs) | `Foliage` (leaves, needles, cards) | `Bark`, `Foliage` |
  | Grass | `Foliage` (blades, seed stalks, spikelets) | — | `Foliage` |
  | Axe | `Handle` (wooden haft) | `AxeHead` (steel head + eye wedge) | `Handle`, `AxeHead` |

  A single mesh with two primitives (instead of two separate nodes) is what lets UE Interchange produce **one** StaticMesh with two
  material slots (`Bark`, `Foliage`) — that is what the HISM components and the axe proxy load. The material names are the glTF
  material names, so Interchange's imported slot names are `Bark`, `Foliage`, `Handle`, `AxeHead` (and slot index order matches).
* **Attributes**: `POSITION` (VEC3 float32, with `min`/`max`), `NORMAL` (VEC3 float32, unit length), `COLOR_0` (VEC4 unsigned short
  **normalized**, RGBA linear), `TEXCOORD_0` (VEC2 float32, 0..1). Indices are `UNSIGNED_SHORT` (all primitives are below 65 535
  vertices; the writer switches to `UNSIGNED_INT` automatically if one exceeds it).
* **glTF materials** carry only preview defaults (`baseColorFactor`, `metallicFactor`, `roughnessFactor`, `doubleSided` = true for
  Foliage, false for Bark/Handle/AxeHead). `baseColorFactor` is deliberately neutral per species only for generic viewers; Agent 6
  replaces every material with its own wind-enabled material instances, so the vertex colours below are **masks**, not albedo.

### 2.4 Vertex colour contract (`COLOR_0`, linear RGBA)

| Group | R | G | B | A |
|---|---|---|---|---|
| Trees & shrubs — `Bark` | Sway weight: **0 at ground contact**, grows along trunk/stem/branch, `1.0` at branch/twig tips | Flutter weight: `0` on trunk & main stems, rises to `0.16–0.50` on branch tips/twigs | Ambient occlusion `0.55..0.95` (dark at roots/flare & inner crown, brighter outwards) | 1 |
| Trees & shrubs — `Foliage` | Sway weight of the supporting twig + `0.04..0.05` (≥ 0.85 at leaves/needles, reaches `1.0`) | Flutter weight `~0.85..1.0` (leaves, needles, cards) | Ambient occlusion `0.55..1.0` (inner/lower crown darker, outer/top brighter, ±jitter) | 1 |
| Grass — `Foliage` | Height factor: `0` at root ring → `1.0` at blade tip / seed heads | Per-blade random phase `0..1` (constant along the blade, shared by its spikelets) | Per-blade colour/dryness variation with a small gradient along the blade: meadow 0.28–0.52, tall 0.34–0.60, dry 0.72–0.95 | 1 |
| Axe — `Handle` / `AxeHead` | 0 | 0 | Shading factor: handle 0.76–1.0 (brightest mid-haft), head 0.80–1.0 (brighter toward the cutting edge), wedge 0.72 | 1 |

The validator enforces these ranges on every file: ground-contact vertices (`y < 8 mm`) must have `R ≤ 0.06` for tree/shrub assets,
`R` must reach ≥ 0.95, `G` must span trunk (≤ 0.10) to foliage (≥ 0.80), `B` must stay within `0.54..1.0`; grass must span `R` 0..1,
`G` spread ≥ 0.6 and `B` spread ≥ 0.10.

### 2.5 UV0 contract

| Geometry | UV0 |
|---|---|
| Trunk, roots, branches, twigs, shrub stems, axe handle | Cylindrical: `u` = 0..1 once around the tube, `v` = 0..1 along the full length of the piece (trunk base → top; branch root → tip; handle butt → top). |
| Leaves (diamond quads) | Leaf-shaped mapping into the full 0..1 tile: base `(0.5, 0)`, left `(0, 0.42)`, tip `(0.5, 1)`, right `(1, 0.42)`. |
| Needles (single triangles) | `(0,0)`, `(1,0)` at the base, `(0.5,1)` at the tip. |
| Low-LOD & shrub-LOD cards | Plain quad, 0..1 across width (u) and height (v), v = 0 at the bottom edge. |
| Grass blades | `u` = 0 (left edge) / 0.5 (centre fold) / 1 (right edge) across the blade; `v` = 0 at root → 1 at tip. Seed stalks/spikelets map 0..1 per piece. |
| Axe head | `u` = 0 at poll → 1 at cutting edge, `v` across blade height; wedge uses a narrow strip around `(0.03, 0.45..0.55)`. |

**Interaction with Agent 6's full-tile leaf/twig atlases.** `M_ExoTreeFoliage` samples a full-tile twig/leaf-cluster texture
(`T_Leaf_<species>_D`, 0..1 = whole tile) once per polygon using UV0 directly. With the mapping above this composes well:

* broadleaf leaf quads (28–38 cm stylised quads) display one leaf-cluster sprite each → realistic individual leaf sizes in the final render;
* conifer needle triangles (24–34 cm) display one needle-twig sprite each → feathery bough fans;
* low-LOD cards display the same atlas once per 1.2–4.5 m card (opaque or alpha-masked leaf clumps at distance);
* grass blades display a whole clump sprite per blade (bushy clump) if the generated grass is used with `MI_Grass_*`.

If a different UV convention is wanted for a custom material, it can be derived in the material without touching the meshes
(R = height/sway mask, G = flutter/phase, B = AO/dryness are independent of UVs).

### 2.6 Triangle budgets (enforced by the validator)

| Category | Budget (tris) | Actual range |
|---|---|---|
| `tree_detailed` | 6 000 – 20 000 | 9 412 – 15 984 |
| `tree_lod` | 300 – 800 | 595 – 641 |
| `shrub_detailed` | 900 – 6 500 | 2 071 – 4 876 |
| `shrub_lod` | 80 – 360 | 176 – 288 |
| `grass_detailed` | 120 – 260 | 168 – 196 |
| `grass_lod` | 50 – 90 | 63 – 80 |
| `axe` | 200 – 600 | 408 |

Additional per-species contract values: broadleaf detailed trees carry 1 700–3 500 individual leaf quads (2 tris each); conifers
carry 5 200–6 000 needle triangles (spruce/fir) or 5 202–6 000 (pine); shrub detailed 600–1 280 leaves, shrub low LOD 48–60
card quads; grass high 8–14 folded blades (14 tris each) + 0–3 seed stalks, grass low 6–7 flat blades (9 tris each) + 0–2 stalks.

---

## 3. Geometry by species

All generators use deterministic procedural construction (noise-modulated geometry, no textures, no billboards as primary geometry).
Common building blocks: curved tapered trunk with root flare & buttress lobes (`Trunk` class), surface roots aligned with the lobes,
parallel-transport tubes for branches (`add_tube` with outward CCW winding), tapered branch radii, root-embedded branch starts
(every branch starts at the trunk/stem axis so nothing floats), smooth-normal grass, bmesh-batched leaf quads/needle triangles.

### 3.1 Trees — detailed (`SM_Tree_<key>_<v>.gltf`)

| Species | Nominal heights (m) v0/v1/v2 | Crown & structure | Foliage |
|---|---|---|---|
| **Spruce** | 25.4 / 27.1 / 24.8 | Tall narrow cone, 10-sided trunk with 17 rings (denser near base), 6 lobes, flare 0.22, 6 roots, 61–65 primary boughs in 31 tiers of 2 (opposite pairs) with slight droop then up-curved tips, 5–6 thin twigs per bough. | 5 300–6 000 needle triangles as 5-needle bottlebrush fans (needle length 34 cm, slight droop) along twigs, 5 needles per 13–17 cm. |
| **Fir** | 17.7 / 18.7 / 16.4 | Dense wide cone starting low (crown base 7.5 % of H), 9-sided trunk, 6 lobes/flare 0.20, 59–63 boughs in 30 tiers, more twigs (6–7 per bough), branch tips up-curved. | 5 200–6 000 needle triangles, 4 per spray, 32 cm needles, denser and softer than spruce. |
| **Pine** | 19.8 / 22.1 / 18.0 | Long bare lower trunk (crown base 56 % of H) with 2–4 dead stubs, S-curved 10-sided trunk, 5 roots; irregular top crown of 8–10 ascending limbs (18–46° rising to 72°), 42–54 curved secondaries, 185–245 twigs. | 5 200–6 000 long-needle tufts (30–34 cm needles, 6 per tuft, drooping) on twigs. |
| **Birch** | 12.1 / 13.8 / 11.1 | Slender 8-sided trunk with more lean/curve (5 % lean, 2.2 % bend), 5 lobes/flare 0.22, 5 roots, crown base 46 % H, 7–8 ascending primaries (36–56° → 72°), 4–5 secondaries, 3–4 twigs + 2 twiglets per secondary. | 1 700–2 600 airy leaf quads (21 × 13.5 cm stylised, cluster radius 14 cm), total 9.4–12.3 k tris. |
| **Oak** | 14.6 / 16.0 / 13.1 | Wide heavy spreading crown: thick 10-sided trunk (base r ≈ 0.48 m, 7 lobes, flare 0.30, 6 long roots up to 1.9 m), crown base 30 % H, leader to 72 % H, 7–8 large limbs ascending 6–34° → up to 66°, 36–44 secondaries, 3–4 twigs + 1–2 twiglets each. | 2 400–3 500 big leaf quads (38 × 24 cm stylised, cluster radius 24 cm), 12.4–15.3 k tris. |
| **Beech** | 16.2 / 18.3 / 14.6 | Tall oval crown: 9-sided trunk (r ≈ 0.38 m, 6 lobes, flare 0.24, 6 roots), crown base 35 % H, leader to 88 % H, 8 primaries following an oval envelope (36–50° → up to 76°), 41–42 secondaries, 4–5 twigs + 1 twiglet each. | 2 500–3 500 leaf quads (32 × 18.5 cm, cluster radius 19 cm), 13.2–15.3 k tris. |

Variant differences: height ±1.5 %, random trunk lean/bend/phase, branch count (+1 on variants 1), leaf/needle count (variant 1
is the fullest, variant 2 the lightest), independent seeds. Low-poly roots, flare lobes and bark ring noise differ per variant.

### 3.2 Trees — low LOD (`SM_Tree_<key>_lod.gltf`, 595–641 tris)

* Trunk 6 sides × 5 segments (60 tris + cap) with flare/lobes; 3 short roots (3 sides, 3 segments).
* 10–12 coarse 4-sided branch tubes (3 segments + cap = 28 tris each).
* Coarse foliage cards (`BARK` untouched, `Foliage` = 3 crossed quads per cluster, 6 tris): broadleaf & pine use 3 clumps per branch
  + 1 top clump (10 3×3 + 1 = 93 quads, 186 tris); conifers (spruce, fir) use 7 360°-tiers × 4 clumps + top spire (29 clusters, 174 tris)
  so the cone reads correctly from every side.
* Height equals the detailed variant 0 (`spruce 25.5 m`, `fir 17.5 m`, `pine 20 m`, `birch 12.2 m`, `oak 14.6 m`, `beech 16.4 m`).

### 3.3 Shrubs — detailed (`SM_Shrub_<key>_<v>.gltf`)

Multi-stem clusters growing from a small root patch; each species has its own stem count, elevation, curvature, stem/wig radius,
twig & twiglet layout. Every stem and twig tube starts at its parent axis (no floating parts).

| Species | Height (m) v0/v1 | Stems | Habit | Foliage | Total tris |
|---|---|---|---|---|---|
| `shrub_low` | 0.62 / 0.70 | 7–9 | Low spreading mound: stems rise 16–38° then curve up (+18–34°), 4–5 twigs + 1–2 twiglets per stem. | 980–1 250 small leaf quads (7 × 4.7 cm). | 3 519–4 579 |
| `shrub_thicket` | 1.10 / 1.24 | 13–17 | Dense multi-stem thicket: 4-sided stems at 52–78°, 4–5 twigs + 0–1 twiglet. | 1 080–1 280 leaves (6.8 × 4.4 cm). | 4 568–4 876 |
| `shrub_tall` | 1.80 / 1.98 | 4–5 | Tall upright shoots (68–82°), long 5-sided stems, 6–8 twigs + 1 twiglet. | 880–1 080 leaves (8.4 × 5.6 cm). | 3 275–3 645 |
| `shrub_broad` | 1.22 / 1.36 | 5–6 | Broad vase-shaped bush (34–56°), thick stems, 3–4 twigs + 1–2 twiglets. | 600–780 large leaves (16.5 × 12 cm, cluster radius 8.5 cm). | 2 071–2 503 |

Leaf anchors are distributed along twigs/twiglets plus two leafy tips per main stem (so no shoot ends bare). Leaves are clamped to
stay above 7.5 cm so no leaf lies under the ground.

### 3.4 Shrubs — low LOD (`SM_Shrub_<key>_lod.gltf`, 176–288 tris)

4–6 coarse stems (4 sides × 2 segments + cap), 1–2 short twigs each, and 8–10 crossed-card foliage clusters (3 quads = 6 tris each)
placed on the highest stem tips plus random shoot tips. Heights equal variant 0.

### 3.5 Grass (`SM_Grass_<key>_<v>.gltf` and `_lod.gltf`)

| Species | Nominal height (m) v0/v1 | High: blades / stalks / tris | Low: blades / stalks / tris | Shape |
|---|---|---|---|---|
| `grass_meadow` | 0.42 / 0.45 | 12–14 folded blades, 0 stalks → 182–196 | 7 flat blades → 63 | Fine, shorter blades, gentle bends (15–48°), spread 5.5 cm. |
| `grass_tall` | 0.88 / 0.95 | 9–11 folded blades + 2 seed stalks → 168–182 | 6 flat blades + 2 stalks → 80 | Long, wide blades bending strongly outward (28–88°), 2 seed stalks with 7 spikelets each. |
| `grass_dry` | 0.50 / 0.56 | 8–10 thin blades + 3 stalks → 175–189 | 6 flat blades + 2 stalks → 80 | Sparser, thinner, stiffer blades (8–38°), 3 seed stalks with spikelets (dry tint in B). |

* High blade = 4 segments, V-folded (left/centre/right row of 3 vertices + tip), 14 triangles, 13 vertices, smooth normals.
* Low blade = 4 segments flat strip (2 vertices per row) + tip fan, 9 triangles.
* Seed stalk = thin 2-vertex strip with tip (7 tris high / 5 tris low) + diamond spikelets (2 tris each; 7 high / 4 low).
* Reported heights in the manifest are to the top of the tallest seed head (e.g. `grass_tall_1` 106 cm), blade height equals the
  nominal height above. Suggested instance scales map the nominal height into the species' world range (see §4).

### 3.6 Axe (`SM_Axe.gltf`, 408 tris)

* **Orientation (glTF space)**: handle along **+Y** (head at the +Y end), cutting edge faces **+Z**, blade plane = **YZ**, origin at
  the **mid-handle grip point**. Total length 0.777 m (handle butt `y = -0.375` → head top `y = +0.402`).
* **Handle** (`Handle` primitive, 216 tris): 9-sided oval tube (1.40× wider in Z than X) along 12 stations with a slight S-curve in Z,
  flared butt knob, taper toward the head, closed end caps. Length 0.753 m.
* **Head** (`AxeHead` primitive, 160 tris): lofted 8-sided wedge along +Z: poll at `z = -0.052` (3.0 cm half-height, 1.5 cm
  half-thickness), eye at `z ≈ 0`, cutting edge at `z = +0.162` (14 cm tall, 1.6 mm thick). Head centre `y = 0.332`.
* **Steel wedge** (in `AxeHead`, 32 tris): small oval prism driven into the handle end at the eye (`y = 0.366..0.386`), the handle
  end protrudes slightly above it like on a real axe.
* In Unreal, Interchange's Y-up → Z-up conversion makes the handle point along **+Z** (up) and the cutting edge along **±Y**; the
  first-person proxy (`GAxeRestRotation` in `ExoPlayerCharacter.cpp`) may need re-tuning once the imported mesh replaces the Stage 1
  cylinder (origin = grip, handle length 0.75 m).
* The axe was checked as closed outward shells (positive signed volume for handle, head and wedge; winding agreement 1.0).

---

## 4. Generated assets (final run)

46 files, **281 589 triangles total**, **22.10 MB total** (all budgets satisfied, 46/46 valid). `Tris` = `Bark/Foliage` for trees and
shrubs, `Handle/AxeHead` for the axe. Height = cm above ground at scale 1.0 after UE import (glTF metres × 100).

| File | Species | LOD | Tris | Tris (per primitive) | Height cm | Size kB | Generation metrics |
|---|---|---|---|---|---|---|---|
| `SM_Tree_spruce_0.gltf` | spruce | detailed | 15089 | 9389 / 5700 | 2536 | 1321 | 63 primaries, 337 twigs, 5700 needles |
| `SM_Tree_spruce_1.gltf` | spruce | detailed | 15587 | 9587 / 6000 | 2712 | 1378 | 65 primaries, 341 twigs, 6000 needles |
| `SM_Tree_spruce_2.gltf` | spruce | detailed | 14419 | 9119 / 5300 | 2480 | 1245 | 61 primaries, 327 twigs, 5300 needles |
| `SM_Tree_spruce_lod.gltf` | spruce | lod | 639 | 465 / 174 | 2550 | 40 | 12 branches, 29 card clusters |
| `SM_Tree_fir_0.gltf` | fir | detailed | 15486 | 9786 / 5700 | 1775 | 1342 | 61 primaries, 387 twigs, 5700 needles |
| `SM_Tree_fir_1.gltf` | fir | detailed | 15984 | 9984 / 6000 | 1874 | 1399 | 63 primaries, 391 twigs, 6000 needles |
| `SM_Tree_fir_2.gltf` | fir | detailed | 14644 | 9444 / 5200 | 1643 | 1246 | 59 primaries, 371 twigs, 5200 needles |
| `SM_Tree_fir_lod.gltf` | fir | lod | 639 | 465 / 174 | 1750 | 40 | 12 branches, 29 card clusters |
| `SM_Tree_pine_0.gltf` | pine | detailed | 13505 | 7907 / 5598 | 1980 | 1234 | 9 limbs, 47 secondaries, 208 twigs, 5598 needles |
| `SM_Tree_pine_1.gltf` | pine | detailed | 15025 | 9025 / 6000 | 2214 | 1345 | 10 limbs, 54 secondaries, 245 twigs, 6000 needles |
| `SM_Tree_pine_2.gltf` | pine | detailed | 12353 | 7151 / 5202 | 1796 | 1139 | 8 limbs, 42 secondaries, 185 twigs, 5202 needles |
| `SM_Tree_pine_lod.gltf` | pine | lod | 641 | 437 / 204 | 2000 | 43 | 11 branches, 34 card clusters |
| `SM_Tree_birch_0.gltf` | birch | detailed | 9823 | 5823 / 4000 | 1206 | 702 | 2000 leaves, 7 primaries, 29 secondaries |
| `SM_Tree_birch_1.gltf` | birch | detailed | 12304 | 7104 / 5200 | 1379 | 893 | 2600 leaves, 8 primaries, 35 secondaries |
| `SM_Tree_birch_2.gltf` | birch | detailed | 9412 | 6012 / 3400 | 1111 | 643 | 1700 leaves, 7 primaries, 30 secondaries |
| `SM_Tree_birch_lod.gltf` | birch | lod | 595 | 409 / 186 | 1220 | 40 | 10 branches, 31 card clusters |
| `SM_Tree_oak_0.gltf` | oak | detailed | 12755 | 6955 / 5800 | 1458 | 944 | 2900 leaves, 7 primaries, 36 secondaries |
| `SM_Tree_oak_1.gltf` | oak | detailed | 15318 | 8318 / 7000 | 1605 | 1136 | 3500 leaves, 8 primaries, 44 secondaries |
| `SM_Tree_oak_2.gltf` | oak | detailed | 12352 | 7552 / 4800 | 1312 | 858 | 2400 leaves, 7 primaries, 39 secondaries |
| `SM_Tree_oak_lod.gltf` | oak | lod | 595 | 409 / 186 | 1460 | 40 | 10 branches, 31 card clusters |
| `SM_Tree_beech_0.gltf` | beech | detailed | 13717 | 7917 / 5800 | 1621 | 985 | 2900 leaves, 8 primaries, 41 secondaries |
| `SM_Tree_beech_1.gltf` | beech | detailed | 15308 | 8308 / 7000 | 1826 | 1137 | 3500 leaves, 8 primaries, 42 secondaries |
| `SM_Tree_beech_2.gltf` | beech | detailed | 13157 | 8157 / 5000 | 1458 | 907 | 2500 leaves, 8 primaries, 41 secondaries |
| `SM_Tree_beech_lod.gltf` | beech | lod | 595 | 409 / 186 | 1640 | 40 | 10 branches, 31 card clusters |
| `SM_Shrub_shrub_low_0.gltf` | shrub_low | detailed | 3519 | 1559 / 1960 | 62 | 288 | 7 stems, 77 twigs, 980 leaves |
| `SM_Shrub_shrub_low_1.gltf` | shrub_low | detailed | 4579 | 2079 / 2500 | 70 | 371 | 9 stems, 103 twigs, 1250 leaves |
| `SM_Shrub_shrub_low_lod.gltf` | shrub_low | lod | 176 | 128 / 48 | 62 | 14 | 4 stems, 8 card clusters |
| `SM_Shrub_shrub_thicket_0.gltf` | shrub_thicket | detailed | 4568 | 2408 / 2160 | 110 | 345 | 16 stems, 106 twigs, 1080 leaves |
| `SM_Shrub_shrub_thicket_1.gltf` | shrub_thicket | detailed | 4876 | 2316 / 2560 | 124 | 386 | 15 stems, 103 twigs, 1280 leaves |
| `SM_Shrub_shrub_thicket_lod.gltf` | shrub_thicket | lod | 288 | 228 / 60 | 110 | 20 | 6 stems, 10 card clusters |
| `SM_Shrub_shrub_tall_0.gltf` | shrub_tall | detailed | 3275 | 1515 / 1760 | 180 | 264 | 5 stems, 76 twigs, 880 leaves |
| `SM_Shrub_shrub_tall_1.gltf` | shrub_tall | detailed | 3645 | 1485 / 2160 | 198 | 307 | 5 stems, 74 twigs, 1080 leaves |
| `SM_Shrub_shrub_tall_lod.gltf` | shrub_tall | lod | 230 | 176 / 54 | 180 | 17 | 4 stems, 9 card clusters |
| `SM_Shrub_shrub_broad_0.gltf` | shrub_broad | detailed | 2071 | 871 / 1200 | 122 | 174 | 5 stems, 38 twigs, 600 leaves |
| `SM_Shrub_shrub_broad_1.gltf` | shrub_broad | detailed | 2503 | 943 / 1560 | 136 | 217 | 5 stems, 43 twigs, 780 leaves |
| `SM_Shrub_shrub_broad_lod.gltf` | shrub_broad | lod | 194 | 140 / 54 | 122 | 15 | 4 stems, 9 card clusters |
| `SM_Grass_grass_meadow_0.gltf` | grass_meadow | detailed | 182 | 182 | 42 | 12 | 13 blades, 0 seed stalks |
| `SM_Grass_grass_meadow_1.gltf` | grass_meadow | detailed | 196 | 196 | 45 | 13 | 14 blades, 0 seed stalks |
| `SM_Grass_grass_meadow_lod.gltf` | grass_meadow | lod | 63 | 63 | 42 | 6 | 7 blades, 0 seed stalks |
| `SM_Grass_grass_tall_0.gltf` | grass_tall | detailed | 168 | 168 | 99 | 13 | 9 blades, 2 seed stalks |
| `SM_Grass_grass_tall_1.gltf` | grass_tall | detailed | 182 | 182 | 106 | 14 | 10 blades, 2 seed stalks |
| `SM_Grass_grass_tall_lod.gltf` | grass_tall | lod | 80 | 80 | 94 | 8 | 6 blades, 2 seed stalks |
| `SM_Grass_grass_dry_0.gltf` | grass_dry | detailed | 189 | 189 | 54 | 15 | 9 blades, 3 seed stalks |
| `SM_Grass_grass_dry_1.gltf` | grass_dry | detailed | 175 | 175 | 61 | 14 | 8 blades, 3 seed stalks |
| `SM_Grass_grass_dry_lod.gltf` | grass_dry | lod | 80 | 80 | 53 | 8 | 6 blades, 2 seed stalks |
| `SM_Axe.gltf` | axe | — | 408 | 216 / 192 | 77.7 (total length) | 17 | handle 0.753 m, head 0.214 m, blade plane YZ |

### 4.1 Suggested instance scales (from `manifest_generated.json → species`)

Nominal mesh heights are inside the species height ranges, so many instances can use scale 1.0; the generator/visual layer can map
the deterministic spawn height into `suggested_scale_range` = `[HeightMinCm, HeightMaxCm] / nominal_height_cm`:

| Species | Nominal cm | Suggested scale range | Variant detail (scale range) |
|---|---|---|---|
| spruce | 2535.8 | 0.670 – 1.262 | v1 2712.3 cm (0.627–1.180), v2 2480.1 cm (0.685–1.290) |
| fir | 1774.6 | 0.676 – 1.296 | v1 1873.8 cm (0.640–1.227), v2 1643.3 cm (0.730–1.400) |
| pine | 1980.4 | 0.656 – 1.313 | v1 2213.8 cm (0.587–1.174), v2 1795.6 cm (0.724–1.448) |
| birch | 1205.6 | 0.747 – 1.327 | v1 1378.7 cm (0.653–1.161), v2 1110.6 cm (0.810–1.441) |
| oak | 1458.0 | 0.754 – 1.303 | v1 1604.9 cm (0.685–1.184), v2 1312.0 cm (0.838–1.448) |
| beech | 1621.0 | 0.740 – 1.295 | v1 1825.7 cm (0.657–1.150), v2 1458.4 cm (0.823–1.440) |
| shrub_low | 62.0 | 0.726 – 1.452 | v1 70.0 cm (0.643–1.286) |
| shrub_thicket | 110.0 | 0.727 – 1.273 | v1 124.0 cm (0.645–1.129) |
| shrub_tall | 180.0 | 0.778 – 1.222 | v1 198.0 cm (0.707–1.111) |
| shrub_broad | 122.0 | 0.738 – 1.311 | v1 136.0 cm (0.662–1.176) |
| grass_meadow | 42–45 | 0.56 – 1.31 | v0 42.0 cm (0.595–1.310), v1 45.0 cm (0.556–1.222) |
| grass_tall | 99–106 | 0.57 – 1.21 | v0 99.0 cm (0.606–1.212), v1 106.2 cm (0.565–1.130) |
| grass_dry | 54–61 | 0.49 – 1.29 | v0 54.1 cm (0.555–1.294), v1 61.4 cm (0.489–1.140) |

For the trees the mesh trunk radius (at ground, before flare) is `spruce 0.40 m`, `fir 0.33 m`, `pine 0.36 m`, `birch 0.165 m`,
`oak 0.48 m`, `beech 0.38 m` (× instance scale), consistent with the registry radius ranges.

### 4.2 `manifest_generated.json`

Machine-readable description of the folder (version 1):

* `units`, `mesh_layout`, `vertex_color_contract` — the contract above.
* `axe` — file, orientation string, total length, triangles.
* `assets[]` — one entry per `.gltf`: `file`, `asset`, `kind`, `species`, `variant`, `lod`, `category`, `materials`, `triangles`
  (per material + `triangles_total`), `vertices`, `height_m`, `height_cm_ue`, `footprint_radius_m`, `bounds_min_m/max_m`,
  `suggested_scale_range`, `seed`, `size_bytes`, `winding_agreement`, `generation` (leaf/needle/stem/twig/card counts).
* `species{key}` — `kind`, `world_height_cm`, `world_radius_cm`, `nominal_height_m`, `suggested_scale_range`, `detailed[]`
  (variant, file, asset, triangles, height, scale range), `low[]`.
* `render_manifest_snippet` — a ready `version: 1` `render_manifest.json` body (schema expected by `FExoVegetationRenderLibrary`)
  for all 13 species pointing at `/Game/Meshes/Vegetation/<asset>` with `ground_offset_cm: 0.0`.

---

## 5. Validation & QA performed

`gen_vegetation_meshes.py` re-parses every written `.gltf` (`validate_gltf_file`) and checks:

1. JSON validity, `asset.version == "2.0"`, embedded buffer decodes and `byteLength` matches.
2. Every accessor fits its bufferView and the buffer; float accessors contain no NaN/Inf.
3. Required attributes present; attribute counts equal vertex count; index count is a multiple of 3; indices in range.
4. Unit normals (max deviation < 0.02), UVs and colours inside 0..1, **zero degenerate triangles** (area < 1e-11).
5. Primitive material order equals the expected material list.
6. Triangle count inside the category budget (§2.6).
7. Vertex-colour mask contract (§2.4) and base-at-origin (trees/shrubs/grass min y ≥ −0.09 m, no geometry far under ground).
8. Axe: origin near mid-handle, cutting edge toward +Z, +Z extent > 24 cm.

Current run: **46/46 valid, 0 degenerate triangles, 281 589 tris, 22.10 MB, ~10 s**; winding/vertex-normal agreement 1.0 on
every Bark primitive (tubes/roots are closed outward CCW shells) and 1.0 on all leaf/card/grass geometry; needle normals are
intentionally biased upward for soft shading so their agreement is ~0.59. Determinism was verified by re-running and comparing
SHA-256 of all 47 outputs (0 differences), `--validate-only` and `--only axe` were exercised, and all assets were additionally
rendered to orthographic software-shaded contact sheets (front/side/3-4 views, per species + LOD) during tuning to check
silhouettes, proportions and root/branch connectivity.

---

## 6. How Agent 6 imports the generated assets

`Scripts/vegetation/import_vegetation_assets.py` (already aligned with this contract) treats
`SourceArt/Vegetation/Generated/SM_Tree_<key>_<v>.gltf`, `SM_Tree_<key>_lod.gltf` and `SM_Axe.gltf` as the production sources
for the six tree species and the axe (Poly Haven leaf/twig/bark textures are applied on top through Agent 6's own materials):

1. `SourceArt/Vegetation/Generated` is copied/available to the UE-side script as `src_root/Generated`.
2. Each `.gltf` is imported with `unreal.AssetImportTask` (Interchange) into `/Game/Meshes/Vegetation/<asset>`; one StaticMesh
   per file with material slots `Bark` + `Foliage` (trees), `Handle` + `AxeHead` (axe).
3. `choose_slot_material` maps `Bark` → `MI_Bark_<species>`, `Foliage` → `MI_Foliage_<species>`, `Handle` → `MI_CutWood`,
   `AxeHead` → iron/debris metal MI (slot-name heuristics, with index fallback 0 = bark/handle, 1 = foliage/head).
4. Nanite is disabled, collisions stripped, bounds measured (`ground_offset_cm` should be 0 because min Z ≈ 0 after import),
   `Content/Vegetation/render_manifest.json` written, and `manifest_generated.json` assets can be cross-checked against
   `REPORT` entries (name, tri counts, heights).
5. Vertex colours: `M_ExoTreeBark` / `M_ExoTreeFoliage` / `M_ExoGrass` read `VertexColor` R (sway / grass height), G (flutter),
   B (AO / dryness tint), which match `COLOR_0` from this generator. **Import requirement**: the Interchange glTF import must keep
   mesh vertex colours (the static mesh "Color" stream). If a UE version/pipeline drops `COLOR_0` during automated import, enable
   vertex colour import on the pipeline or the masks fall back to `LocalPosition.Z / HeightCm` in Agent 6's WPO (sway still works,
   flutter/AO tint would be lost). Check the imported `SM_Tree_oak_0` in the editor (show → Vertex Colors) after the first import.

**Using the generated shrubs/grass as fallback instead of `Prepared/*.glb`.** Agent 6's current `build_mesh_specs()` takes shrubs and
grass from `SourceArt/Vegetation/Prepared/*.glb` and only trees + axe from `Generated/`. If a prepared GLB is missing or fails to
import, the drop-in fallback is to point those entries at the generated files:

* `SM_Shrub_<key>_<v>` → `Generated/SM_Shrub_<key>_<v>.gltf` (materials `Bark` + `Foliage`; per-species foliages in
  `FOL_COLORS`; with `MI_Bark_shrub` + `MI_Foliage_shrub_<...>` assigned by the existing slot rules — slot 0 `Bark` has no
  species-specific shrub MI in the current spec map, so pass `"bark": f"{MAT_DIR}/MI_Bark_shrub"` and the existing
  `"foliage"` value),
* `SM_Shrub_<key>_lod` → `Generated/SM_Shrub_<key>_lod.gltf` (same two materials),
* `SM_Grass_<key>_<v>` / `_lod` → `Generated/SM_Grass_<key>_<v>.gltf` / `_lod.gltf` (single `Foliage` primitive → `MI_Grass_<key>`).
* `manifest_generated.json → render_manifest_snippet` already contains the matching `/Game/Meshes/Vegetation/...` entries.

---

## 7. How the runtime uses the data

* **Placement (`FExoVegetationGenerator`)** queries `FExoVegetationSpeciesRegistry::Get()` for ranges, `DensityWeight`, `Kind`,
  `bConifer`, `VariantCount`, `VisualKey`, `bHasCollision`; tree/shrub heights and radii are sampled inside
  `[HeightMinCm, HeightMaxCm]` / `[RadiusMinCm, RadiusMaxCm]`; grass uses its ranges and `DensityWeight`.
* **Visuals (`AExoVegetationWorldActor` + `FExoVegetationRenderLibrary`)** load `/Game/Meshes/Vegetation/SM_<Kind>_<Key>_<variant>`
  and `..._lod` from `render_manifest.json` (falling back to the naming convention). Instance scale maps nominal mesh height to the
  spawn height (tree nominal heights already lie inside the world ranges; `AExoVegetationWorldActor` uses the spawn
  `Scale` / `HeightCm`). Detailed HISM components render near the camera, low-LOD HISM components take over at distance.
  Detailed and low-LOD trees/shrubs both keep the same two material slots (`Bark` + `Foliage`), so the same MI pair is valid for
  both LODs; the foliage material is alpha-masked and two-sided, the bark material is opaque and one-sided (which is why all bark
  tubes are closed, outward-facing shells).
* **Wind (`UExoWindSubsystem` → `MPC_ExoWind`)** drives all WPO. `M_ExoTreeBark` uses `R` (sway), `M_ExoTreeFoliage` uses `R`
  (sway) + `G` (flutter), `M_ExoGrass` uses `R` (height bend) with `WindSwayScale` / `WindFlutterScale` from the registry baked
  into the MIs.
* **Chopping / gameplay** uses `BaseHealth`, `AxeDamageScale = 1.0`, `WoodDensityKgM3` (debris/log weight feel), `bHasCollision`
  (colliding trees + thicket/tall shrubs; capsule radii 55 cm / 35 cm), `IsShrub` / `IsGrass` / `GetKind`. Damaged/felled trees are
  replaced by `AExoTreeActor` (log segments built procedurally in `ExoVegetationEffects`; the procedural tree meshes are not
  destructible at runtime). The axe mesh is attached to the first-person tool component via `SM_Axe.SM_Axe`.
* **Audio** uses `AudioProfile`: `conifer` (spruce, fir, pine — creak + needle hiss), `broadleaf` (oak, beech), `birch`, `shrub`
  (all four shrubs), `grass` (ground cover rustle). The sound synthesizer / `UExoVegetationEffects` can map profile → clips.

---

## 8. Caveats and limitations

* **Fallback quality level.** These are procedural, texture-less meshes designed to be complete and correct on their own and to
  look good with Agent 6's full-tile leaf/twig/bark atlases. Leaves/needles are stylised large (broadleaf quads 21–38 cm, needles
  24–34 cm long) so that a few thousand polygons fill a 12–25 m tree; without leaf textures the crowns read as chunky clumps, with
  full-tile leaf-cluster textures the individual rendered leaves are realistic (7–15 cm). Low-LOD foliage consists of opaque
  crossed cards (UV 0..1) and looks blocky without a masked foliage material.
* **Leaf count vs. triangles.** Hard limits in the brief (≤ 3 500 leaves, ≤ 6 000 conifer needle triangles, 6–20 k triangles per
  detailed tree) cap crown density; trees therefore read as "open forest" silhouettes rather than photoreal scans. Low-LOD tree
  budgets (≤ 800 tris) allow coarse card clusters only.
* **glTF node layout.** The brief mentioned "Bark (node 0) / Foliage (node 1)"; the generator instead writes **one node / one mesh
  with two primitives** (primitive 0 = `Bark`, primitive 1 = `Foliage`, material index == primitive index) because that is what
  makes Unreal Interchange produce a single StaticMesh with two material slots — which Agent 6's importer and the HISM components
  expect. The glTF material names are exactly `Bark`, `Foliage` / `Handle`, `AxeHead`.
* **Grass texture mapping.** If the generated grass is used with Agent 6's Poly Haven grass textures, each blade samples the whole
  clump tile once (UV 0..1 across the blade); it works as a dense clump but individual blade textures are not aligned to the blade
  shape. Agent 6's prepared Poly Haven grass GLBs are the primary grass visuals; the generated grass is the fallback.
* **Vertex colours in Unreal** depend on Interchange importing `COLOR_0` into the StaticMesh colour stream with normalized
  unsigned-short values (standard glTF). Verify on the first import; the WPO materials have a LocalPosition fallback for sway only.
* **Axe orientation** after import is +Z handle / ±Y cutting edge in UE (see §3.6); the character's `GAxeRestRotation` might need
  a small adjustment once the imported axe replaces the cylinder. The axe is the only asset with `doubleSided: false` primitives
  (solid closed shells).
* **Shrub/grass usage in Agent 6's pipeline** currently points at `Prepared/*.glb` (Poly Haven); the generated shrub/grass files
  are validated fallbacks and not yet referenced by `import_vegetation_assets.py` unless switched as described in §6.
* **Roots dip slightly below ground** (up to a few cm) and leaf geometry is clamped above 7.5 cm for shrubs; on very steep terrain
  the flat-based root flare can float on the downhill side, as with any single-pivot tree mesh (instances are placed on the
  terrain normal by the vegetation world actor).
* `ExoVegetationSpecies.cpp` has no field for the simplified shrub collision radii; 55 cm (thicket) / 35 cm (tall) are documented
  conventions for gameplay code, not registry data.

---

## Stage 4 addendum (Agent ALDER) - superseded by `STAGE_4_TREES.md`

The Stage 2 tree layer described in this document (Frostscape hemlock + procedural birch/oak/beech/conifer,
M_ExoTree* materials, old tree placement) has been **removed**. All trees are now European Black Alders from the
Content/BlackAlder pack rendered with the pack's SimpleWind meshes/materials and placed by
`Source/ExoWorld/Trees/ExoTreeGenerator.cpp`. The old `UVegetationSubsystem` tree hooks are disabled (LF).
See `STAGE_4_TREES.md` for the current architecture, placement rules, HP/yield tables and performance numbers.
