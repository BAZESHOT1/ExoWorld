# ExoWorld Geology & Resources

Owner: Agent 3 (Geology & Resources). Source lives in `Source/ExoWorld/Geology/`:

| File | Purpose |
| --- | --- |
| `ExoMaterialTypes.h`, `ExoMaterialDataAsset.h`, `ExoMaterialRegistry.h`, `ExoGeologyModel.h` | Public contracts (fixed fields; unchanged). |
| `ExoMaterialRegistry.cpp` | Built-in definitions for all 11 materials, thread-safe lookup, Data Asset overrides, validation. |
| `ExoGeologyModel.cpp` | Deterministic matrix lithology + volumetric ore bodies on a 24 m prospect grid. |
| `ExoGeologyInternal.h` | Private glue between the two `.cpp` files (prospect cell size, registry version counter, canonical ore list). |

All geometry is in **metres** inside the model (converted from Unreal centimetres at the API boundary) and is derived from
UI/asset-facing **metres below the local surface** for depth bands.

---

## 1. Material registry

`FExoMaterialRegistry` keeps every `FExoMaterialDef` in a function-local static (thread-safe initialisation).
`Get(Id)` is lock-free: the active table is `Defaults[Id]` unless an override flag (an `std::atomic<bool>`, stored with
release/acquire ordering after/before the payload is written/cleared) redirects to `Overrides[Id]`. Invalid enum values
fall back to the neutral Air entry. `GetDefault(Id)` always returns the built-in definition.

Helpers: `IsSolid` (anything but Air), `IsOre` (true for Iron, Copper, Gold, Silver, Uranium, Cobalt, Philonite),
`IsMineable` (from `Mining.bMineable`), `GetKey` / `FromKey` (case-insensitive, trims whitespace, also accepts
`"EExoMaterial::Iron"`; unknown keys return `Air`), `GetDebugColor`.

### 1.1 Identity and physical properties

Colors are linear RGB for debug/UI (`Color`); `Tint` is the render tint described in 1.2.

| Id | Key | Display name | Type | Color (R, G, B) | Density kg/m³ | Hardness | Toughness | Strength MPa | Friction | Restitution | Support span m | Cohesion m |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | `air` | Air | None | 0, 0, 0 (A=0) | 1.2 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| 1 | `soil` | Soil | Soil | 0.24, 0.15, 0.08 | 1500 | 1.5 | 0.35 | 0.4 | 0.86 | 0.02 | 2.4 | 0.60 |
| 2 | `sand` | Sand | Sand | 0.76, 0.64, 0.42 | 1600 | 1.2 | 0.15 | 0.08 | 0.65 | 0.01 | 1.6 | 0.35 |
| 3 | `stone` | Stone | Rock | 0.46, 0.47, 0.49 | 2600 | 5.0 | 1.00 | 70 | 0.78 | 0.04 | 4.8 | 2.60 |
| 4 | `iron` | Iron | Ore | 0.76, 0.34, 0.12 | 4300 | 5.9 | 1.15 | 95 | 0.80 | 0.05 | 5.00 | 2.80 |
| 5 | `copper` | Copper | Ore | 0.13, 0.64, 0.50 | 4100 | 5.7 | 1.20 | 88 | 0.78 | 0.06 | 5.10 | 2.90 |
| 6 | `gold` | Gold | Ore | 0.96, 0.74, 0.14 | 6600 | 6.4 | 1.45 | 120 | 0.74 | 0.07 | 5.50 | 3.30 |
| 7 | `silver` | Silver | Ore | 0.80, 0.84, 0.88 | 4600 | 6.2 | 1.28 | 105 | 0.76 | 0.06 | 5.20 | 3.00 |
| 8 | `uranium` | Uranium | Ore | 0.62, 0.86, 0.12 | 6200 | 6.8 | 1.55 | 132 | 0.80 | 0.04 | 5.70 | 3.45 |
| 9 | `cobalt` | Cobalt | Ore | 0.14, 0.34, 0.88 | 4900 | 6.5 | 1.38 | 116 | 0.80 | 0.05 | 5.35 | 3.15 |
| 10 | `philonite` | Philonite | Crystal | 0.70, 0.22, 0.96 | 3600 | 7.4 | 1.80 | 155 | 0.62 | 0.12 | 6.00 | 3.80 |

`MassPerCubicMeterKg` equals `DensityKgM3` for every built-in material. Colors: soil brown, sand tan, stone grey, iron
rust-orange, copper teal-green, gold yellow, silver pale steel, uranium yellow-green, cobalt blue, philonite violet-magenta.

### 1.2 Mining and render properties

| Key | Mineable | Mining time s | Tool wear | Fragment scale | Fragments / dig | Impact sound | Tint (R, G, B) | Texture scale cm | Normal | Roughness | Metallic | Macro var. | Emissive |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `air` | no | 0 | 0 | 0 | 0 | `Impact_Air` | 1, 1, 1 | 100 | 0 | 1.00 | 0 | 0 | – |
| `soil` | yes | 0.45 | 0.35 | 0.75 | 3 | `Impact_Soil` | 0.30, 0.19, 0.09 | 220 | 0.60 | 1.15 | 0 | 0.30 | – |
| `sand` | yes | 0.30 | 0.20 | 0.60 | 4 | `Impact_Sand` | 0.72, 0.60, 0.38 | 160 | 0.45 | 1.25 | 0 | 0.28 | – |
| `stone` | yes | 1.90 | 1.00 | 1.00 | 3 | `Impact_Stone` | 0.44, 0.45, 0.47 | 320 | 1.00 | 1.00 | 0 | 0.22 | – |
| `iron` | yes | 2.20 | 1.25 | 0.95 | 3 | `Impact_Iron` | 0.70, 0.30, 0.11 | 240 | 1.15 | 0.95 | 0.65 | 0.26 | – |
| `copper` | yes | 2.40 | 1.35 | 0.95 | 3 | `Impact_Copper` | 0.15, 0.62, 0.48 | 230 | 1.10 | 0.90 | 0.72 | 0.28 | – |
| `gold` | yes | 3.10 | 1.75 | 0.85 | 2 | `Impact_Gold` | 0.96, 0.74, 0.18 | 200 | 1.00 | 0.80 | 0.92 | 0.18 | – |
| `silver` | yes | 2.60 | 1.45 | 0.90 | 3 | `Impact_Silver` | 0.82, 0.85, 0.89 | 220 | 1.05 | 0.85 | 0.82 | 0.20 | – |
| `uranium` | yes | 3.50 | 2.00 | 0.90 | 3 | `Impact_Uranium` | 0.58, 0.86, 0.14 | 220 | 1.20 | 0.92 | 0.35 | 0.30 | (0.45, 0.85, 0.12) × 0.25 |
| `cobalt` | yes | 2.90 | 1.60 | 0.90 | 3 | `Impact_Cobalt` | 0.14, 0.34, 0.88 | 220 | 1.15 | 0.88 | 0.70 | 0.26 | – |
| `philonite` | yes | 4.00 | 2.30 | 0.80 | 2 | `Impact_Philonite` | 0.68, 0.22, 0.96 | 180 | 1.35 | 0.55 | 0.25 | 0.36 | (0.62, 0.18, 1.00) × 6.0 |

`Render.AssetKey` always equals the canonical `Key`. `Uranium` carries a faint self-glow (0.25) so deep pods read in the
dark; `Philonite` is the strongly emissive material (6.0). Mining time rises in the order
Stone < Iron < Copper < Silver < Cobalt < Gold < Uranium < Philonite (2.2 s → 4.0 s); support spans rise from 5.0 m to
6.0 m in the same order.

### 1.3 Ore geology defaults

Depth is positive metres below the local surface. `Probability` is the per-cell qualification probability (section 4.1).

| Ore | Form | Host rock | Depth band m | Probability | Radius min–max m | Concentration | Inclusion density | Vein length min–max m | Vein thickness m | Secondary form | Secondary weight |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Iron | Pod | Stone | 3 – 55 | 0.55 | 1.4 – 2.8 | 0.55 | 0.65 | 6 – 14 | 1.10 | Disseminated | 0.35 |
| Copper | Vein | Stone | 4 – 48 | 0.42 | 0.9 – 1.6 | 0.60 | 0.45 | 8 – 18 | 0.95 | Disseminated | 0.40 |
| Silver | Vein | Stone | 8 – 64 | 0.26 | 0.8 – 1.4 | 0.62 | 0.40 | 7 – 16 | 0.80 | Disseminated | 0.30 |
| Gold | Vein | Stone | 12 – 64 | 0.20 | 0.7 – 1.2 | 0.68 | 0.35 | 5 – 12 | 0.70 | Disseminated | 0.50 |
| Cobalt | Pod | Stone | 16 – 64 | 0.18 | 0.9 – 1.7 | 0.58 | 0.55 | 6 – 12 | 0.70 | Disseminated | 0.45 |
| Uranium | Pod | Stone | 22 – 64 | 0.13 | 1.0 – 1.8 | 0.64 | 0.40 | 5 – 10 | 0.60 | Disseminated | 0.25 |
| Philonite | CrystalGeode | Stone | 28 – 64 | 0.08 | 1.1 – 2.1 | 0.70 | 0.60 | 4 – 8 | 0.50 | None | 0.00 |

All non-ore materials have `Ore.Form == None` (no deposit is ever generated for them). Field meanings:

* **Concentration** – ore purity: higher values give larger, smoother, more continuous bodies and (for veins) conserve
  thickness; lower values give rougher, more ragged/patchy boundaries. Range 0..1.
* **InclusionDensity** – number/size of satellite inclusions or disseminated halo pods around the main body. Range 0..2.
* **SecondaryForm / SecondaryWeight** – second, rarer habit blended around the primary body. `Disseminated` is fully
  implemented for every primary form (satellite pods around pods and geodes, a disseminated halo along veins). Other
  secondary forms are approximated by compact secondary pods.
* **DepositRadiusMin/Max** – semi-axis scale (metres) of pods/disseminated clusters/geodes; also scales the inclusions.
* **VeinLengthMin/Max, VeinThickness** – polyline length range and nominal tube radius for `Vein` deposits.

---

## 2. Matrix lithology (`ClassifyMatrix`)

`ClassifyMatrix` returns `Soil`, `Sand` or `Stone` from the sample position and `FExoGeologyContext`
(`SurfaceHeightCm`, `Slope` as rise/run, `MountainMask`, `SandMask`, `Moisture` – masks are 0..1).

1. **Fast path**: `DepthMeters > 18` → `Stone` (no noise evaluated). This covers the bulk of solid samples.
2. **3D warp**: two low-frequency value-noise samples (wavelength ≈ 14 m) give
   `DepthW = max(Depth, 0) + 0.36 · WarpA` and an edge perturbation `0.12 · WarpB`, so layer contacts undulate instead of
   forming flat slabs.
3. **Topsoil** (0.3–2.7 m measured, nominal 0.75–2.25 m):
   `SoilT = lerp(0.75, 2.25, Moisture) · lerp(1, 0.38, MountainMask) · lerp(1, 0.10, smoothstep(0.45, 1.10, Slope))`.
   Moisture deepens soil; mountains thin it; steep slopes drive it toward zero so ridges and cliffs show **exposed stone**.
   `DepthW < SoilT + 0.12·WarpB` → `Soil`.
4. **Sandy facies** (high `SandMask`, dry, flat):
   `Aridity = clamp((0.62 − Moisture)/0.34, 0, 1)`, `Flat = 1 − smoothstep(0.22, 0.55, Slope)`,
   `Sandiness = smoothstep(0.32, 0.78, SandMask · (0.35 + 0.65·Aridity) · Flat)`.
   Sandy columns lose up to 78 % of their soil cap (dry sand reaches the surface), then
   `Sand` continues for a **top sand layer of 1.5–4 m** plus **1.5–6 m of deeper semi-consolidated "sandstone-ish" sand**
   (total sand thickness ≈ 3–11 m depending on `Sandiness`, modulated ±20–40 % by the warp noise). Below that: `Stone`.
5. Everything else is `Stone`. `ClassifyMatrix` never returns Air; for callers that pass a point above the surface it
   behaves as if depth were 0 (surface material).

Typical measured profiles (offline harness, 0.25 m step):

| Context | Soil | Sand |
| --- | --- | --- |
| Loam plains (Moisture 0.5, Slope 0.05) | 1.5 m | – |
| Wet lowland (Moisture 0.95) | 2.25 m | – |
| Dry plains (Moisture 0.10) | 0.75–1.0 m | – |
| Mountain (Moisture 0.5, Mountain 1.0, Slope 0.3) | 0.5–0.75 m | – |
| Steep cliff (Moisture 0.9, Slope 1.2) | 0.25 m | – |
| Desert sand (SandMask 0.9, Moisture 0.15, Slope 0.05) | 0.25 m cap | 7.5–9.0 m total |
| Semi-arid sand (SandMask 0.65, Moisture 0.4) | 1.0 m | 4.3–5.5 m total |
| Wet sand margin (SandMask 0.8, Moisture 0.6) | 1.6 m | – (too wet to be sandy) |

---

## 3. Ore bodies

`ClassifySolidSample(pos, ctx)` = matrix first, then ore; ore **replaces matrix, never air** and the function never
returns `Air`. Worldgen should call it only for samples whose SDF is negative. `SampleOre(pos, depth, ctx)` returns just
the ore (or `Air`); it evaluates the matrix internally for host-rock gating. `DepthMeters` is always
`(Context.SurfaceHeightCm − Z) / 100`.

An ore can only appear when **all** of these hold:

* `max(Ore.MinDepthMeters, 1.5) ≤ DepthMeters ≤ Ore.MaxDepthMeters` (ore is always buried by at least 1.5 m);
* the matrix at that sample equals `Ore.HostRock` (all built-ins use `Stone`; soil and sandy columns therefore never
  contain ore unless an override explicitly configures `HostRock = Sand` or `Soil` – strict host match);
* the sample is inside a deposit body generated below.

### 3.1 Forms

Every deposit is one primary body plus satellite pods. SDFs are negative inside, evaluated in the deposit's local frame
(metres relative to the centre) with smooth value-noise boundary perturbation.

| Form | Geometry | Notable parameters |
| --- | --- | --- |
| **Pod** | Warped tri-axial ellipsoid (semi-axes `R · 0.85–1.25` horizontal, `R · 0.70–1.10` vertical, scaled by `0.85 + 0.30·Concentration`). Boundary radius factor `1 + 0.30·N1 + 0.16·Roughness·N2`, where `Roughness = 0.35 + 0.90·(1 − Concentration)`: high concentration → smooth solid core, low concentration → ragged, patchy shell. | `DepositRadiusMin/Max`, `Concentration`, `InclusionDensity`, secondary `Disseminated` weight. |
| **Disseminated** | Smaller main pod (`0.60–0.85 R`) surrounded by a 3D cloud of **4–9 irregular pods** (5–10 bodies total), each `0.20–0.50 R` radius at `0.65–1.95 R` distance (slightly flattened vertically). | `DepositRadiusMin/Max`, `InclusionDensity`. |
| **Vein** | Polyline of **2–4 tubular segments** (3–5 nodes) through the cell: a random unit axis (vertical component × 0.72), endpoints on the axis, interior nodes laterally jittered by up to `0.045·Length`; per-node radius `Thick · 0.70–1.22` (end nodes tapered ×0.72). SDF = closest distance to the polyline minus `R + 0.24·R·N1 + 0.10·Thick·N2` (pinch-and-swell, wiggly tube). A **disseminated halo** of 0–6 small pods sits around random polyline points. | `VeinLengthMin/Max`, `VeinThicknessMeters`, `InclusionDensity`, secondary `Disseminated` weight. |
| **CrystalGeode** (Philonite) | Hollow-ish geode of ellipsoid semi-axes `0.90–1.12 R` (Z `0.80–1.04`): (a) a **crystal-lined outer rim** between normalized radii `Edge − RimWidth` and `Edge`, `Edge = 1 + 0.20·N1 + 0.10·Roughness·N2`, `RimWidth = 0.22 + 0.10·Concentration`; (b) a **faceted octahedral crystal core** (rotated frame, semi-axes `0.34–0.46 R · (0.85–1.40)`, L1-norm SDF giving flat triangular facets); (c) **5–6 radial crystal spikes** (tapered capsules from the centre to `0.62–0.84` of the shell radius, base radius `0.20–0.30 R` tapering to 34 %); (d) 0–3 small crystal clusters growing on the outside. | `DepositRadiusMin/Max`, `Concentration` (rim width/smoothness), `InclusionDensity`. |

Satellites use lumpy-sphere SDFs (`dist − R·(1 + 0.33·Noise)`). If two deposits from different cells overlap, the sample
takes the ore of the deposit it is deepest inside (smallest SDF, then lower enum value as a deterministic tie-break).

### 3.2 What each ore looks like

* **Iron** – common lumpy ellipsoid pods with 1–4 satellite pods.
* **Copper** – long (8–18 m) tilted veins, radius ≈1 m, with a disseminated halo of 1–3 pods.
* **Silver** – 7–16 m veins, slightly thinner, sparse halo.
* **Gold** – thin 5–12 m veins with a comparatively rich disseminated halo (secondary weight 0.5).
* **Cobalt** – compact deep pods with a strong disseminated halo.
* **Uranium** – deep pods (radius up to ~1.8 m) with a faint glow.
* **Philonite** – rare deep crystal geodes: hollow-ish crystal rim + faceted glowing crystal core + radial spikes.

---

## 4. Prospect grid model

### 4.1 Cells and selection

* The world is partitioned into a **24 m cubic grid aligned to the world origin** (cell = `floor(pos_m / 24)`), fully
  independent of chunking and LOD.
* For each cell and each of the 7 ores, an independent 64-bit hash `H(seed, cell, oreSalt)` gives `U ∈ [0, 1)`.
  The ore **qualifies** when `U < Probability`. Among qualifying ores the one with the smallest `U / Probability`
  wins; if none qualifies the cell is empty. Hence **each cell hosts at most one deposit**, common ores stay common and
  rare ores stay rare, and evaluation is stateless and branch-light.
* The winner's deposit centre is placed inside the cell with deterministic random offsets, leaving ≥ 2.88 m to the X/Y
  faces and ≥ 2.4 m to the Z faces. Its geometry parameters come from a SplitMix64 stream seeded by
  `H(seed, cell, shapeSalt)`.
* **Deposit positions are absolute in world space.** Depth bands are applied per sample, so a deposit is visible only
  where the sample's depth lies inside the ore's band. Near a band edge only the in-band portion of a body appears;
  cells whose deposit lies entirely outside every band for the local terrain look "hosted" internally but yield nothing
  (this is how deep-only ores stay out of shallow strata).

### 4.2 Sampling a point

`SampleOre` (and therefore `ClassifySolidSample`):

1. Reject impossible depths via the cached per-ore rule table: `Depth < max(MinDepth, 1.5)` or `Depth > MaxDepth`
   for every ore → `Air` without touching cells. (Built-in ore zone is 3–64 m, so deep and near-surface samples bail out
   immediately.)
2. Build the eligibility set for this depth/host and the maximum *overflow* = how far a deposit of an eligible ore can
   reach outside its own cell AABB (`BodyReach − 2.4 m`; 13.7 m worst case with the built-in parameters, set by the
   18 m copper veins).
3. Iterate the **3×3×3 neighbouring cells**. A cell is skipped if its box distance to the sample exceeds the overflow
   (so typically only 1–7 cells of 27 are examined). For the rest, look up the cell's cached header; skip if empty,
   depth-ineligible for its ore, or if the point is outside its conservative AABB.
4. Only for headers that pass do we fetch the cold deposit body and evaluate its SDF (form + satellites). New bodies
   are generated lazily when a cell is first touched.

Because a body's reach is bounded and the search covers all cells within one cell, bodies cross cell boundaries (and
chunk boundaries) seamlessly.

### 4.3 `QueryOrePotential(Ore, pos, depth)`

Debug/HUD score in 0..1, `0` outside the ore's depth band (and for non-ore materials). Inside the band it fades in/out
over 1.5 m at the band edges, starts from a regional background `0.30 · Probability`, and rises toward
`(0.55 + 0.45 · Probability) · (1 − dist / 8 m)` near the AABBs of nearby cached deposits of that ore (1 at the AABB).
It only walks the 27 cached headers — no SDF evaluation.

---

## 5. Expected ore distribution

### 5.1 Depth bands and effective per-cell host probabilities

Raw `Probability` values (0.55, 0.42, 0.26, 0.20, 0.18, 0.13, 0.08) are per-ore qualification probabilities. Because a
cell hosts at most one ore, the most probable ores win a larger share of the contested cells, and the effective
probability that a cell hosts ore *i* is roughly `0.44–0.54 × P_i` (exact value:
`∫₀¹ P_i · Π_{j≠i}(1 − P_j·x) dx`). Measured over 67 600 cells per layer with the built-in definitions:

| Layer (flat surface, z = 0) | Iron | Copper | Silver | Gold | Cobalt | Uranium | Philonite | Empty |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Any cell (deep, all bands eligible) | 29.6 % | 21.1 % | 12.5 % | 9.0 % | 8.1 % | 5.9 % | 3.5 % | 10.3 % |
| Depth 0–24 m, deposit centre inside its band | 28.6 % | 19.7 % | 8.8 % | 4.4 % | 2.4 % | 0 % | 0 % | – |
| Depth 24–48 m | 29.6 % | 21.1 % | 12.5 % | 9.0 % | 8.1 % | 5.9 % | 3.2 % | – |
| Depth 48–72 m | 7.1 % | 0 % | 8.8 % | 6.4 % | 5.8 % | 4.1 % | 2.5 % | – |

"Deposit centre inside its band" is conservative: a body centred just outside its band still shows its in-band part.
Roughly **90 % of all 24 m cells host one deposit**, but only ~64 % of surface-layer cells produce visible ore because
deep-only ores occasionally win shallow cells (the price of a depth-independent, perfectly cacheable cell choice).

### 5.2 Measured abundance (built-in seed 20261227, flat loam plains, 1 m sample grid)

192 × 192 × 68 m region = 2 506 752 samples (`ClassifySolidSample`):

| Material | Samples | % of all samples |
| --- | --- | --- |
| Stone | 2 447 988 | 97.66 % |
| Soil | 54 976 | 2.19 % |
| Iron | 2 377 | 0.095 % |
| Copper | 625 | 0.025 % |
| Silver | 399 | 0.016 % |
| Cobalt | 162 | 0.006 % |
| Uranium | 101 | 0.004 % |
| Gold | 98 | 0.004 % |
| Philonite | 26 | 0.001 % |
| **All ore** | **3 788** | **0.151 %** |

Ore share of ore samples: Iron 62.8 %, Copper 16.5 %, Silver 10.5 %, Cobalt 4.3 %, Uranium 2.7 %, Gold 2.6 %,
Philonite 0.7 %. By depth slice (4 m):

| Depth m | Iron | Copper | Gold | Silver | Uranium | Cobalt | Philonite | Ore % of slice |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 0–4 | 61 | 0 | 0 | 0 | 0 | 0 | 0 | 0.17 |
| 4–8 | 136 | 22 | 0 | 0 | 0 | 0 | 0 | 0.43 |
| 8–12 | 170 | 48 | 0 | 39 | 0 | 0 | 0 | 0.70 |
| 12–16 | 219 | 72 | 13 | 38 | 0 | 0 | 0 | 0.93 |
| 16–20 | 100 | 52 | 12 | 51 | 0 | 13 | 0 | 0.62 |
| 20–24 | 132 | 79 | 11 | 24 | 0 | 17 | 0 | 0.71 |
| 24–28 | 81 | 37 | 0 | 17 | 19 | 6 | 0 | 0.43 |
| 28–32 | 154 | 101 | 0 | 30 | 1 | 2 | 0 | 0.78 |
| 32–36 | 154 | 80 | 20 | 16 | 0 | 32 | 22 | 0.88 |
| 36–40 | 205 | 49 | 9 | 35 | 37 | 6 | 4 | 0.94 |
| 40–44 | 208 | 42 | 14 | 14 | 0 | 9 | 0 | 0.78 |
| 44–48 | 201 | 43 | 7 | 16 | 0 | 0 | 0 | 0.72 |
| 48–52 | 240 | 0 | 3 | 20 | 0 | 0 | 0 | 0.71 |
| 52–56 | 316 | 0 | 0 | 8 | 21 | 28 | 0 | 1.01 |
| 56–60 | 0 | 0 | 3 | 39 | 15 | 7 | 0 | 0.17 |
| 60–64 | 0 | 0 | 6 | 52 | 8 | 42 | 0 | 0.29 |
| 64–68 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0.00 |

Reading the table: iron fades out below 55 m, copper below 48 m, gold is absent above 12 m, cobalt above 16 m, uranium
above 22 m, philonite above 28 m; nothing exists past 64 m. Typical deposit volumes (offline measurement): iron pods
≈ 44 m³, copper veins ≈ 38 m³, silver ≈ 17 m³, gold ≈ 12 m³, cobalt ≈ 13 m³, uranium ≈ 15 m³, philonite geodes ≈ 14 m³.

Estimated per 32 m chunk (python mirror, 1 m grid, 20 random chunks per layer): 4–5 deposits intersect a chunk;
surface chunks (0–32 m) ≈ 60 ore samples (iron ~39, copper ~12, silver ~7, gold ~4, uranium ~1.5, cobalt ≈ 0–1);
mid chunks (32–64 m) ≈ 48 ore samples spread more evenly across iron, copper, silver, gold, uranium, cobalt and the
occasional philonite geode (~2 samples). Ore is therefore findable but not ubiquitous — raise `Probability` in Data
Assets if a denser world is wanted (see 4.1 for the effective rate).

---

## 6. Determinism and threading

* `ClassifyMatrix` and `SampleOre` depend only on the function arguments plus `Seed` and the active registry
  definitions. No streaming order, chunk coordinates or LOD enter the computation, so shared chunk-boundary samples are
  bit-identical as long as worldgen passes the same `FExoGeologyContext` (its surface masks/slope are expected to be
  positional).
* Per-thread caches (`thread_local`, fixed size, no heap) never affect results: cache entries are tagged with a 64-bit
  mix of `(Seed, registryVersion)` and are rebuilt on any mismatch. Consequently `Initialize(newSeed)` needs no
  invalidation, overwriting seeds or calling `SetOverride` later is safe, and multiple worker threads with different
  models/seeds can share the same registry.
* `FExoGeologyModel` itself holds only `Seed`; all methods are `const` and re-entrant. No static mutable state exists
  outside the thread-local cache and the registry's atomic version counter.
* Changing the hash salts, cell size or the geometry formulas relocates ore: treat them as a world-format change.

---

## 7. Performance

Per-thread layout: 128-entry direct-mapped cache split into a compact **header array** (~56 B × 128 ≈ 7 KB: tag, cell
coords, AABB, ore slot) and a cold **body array** (~0.6 KB × 128: full SDF description). The 27-cell neighbourhood scan
only touches headers. A second cached struct holds the per-ore rules (depth bands, host bitmask, overflow reach) so
samples never call into the registry on the fast path.

Work per solid sample:

* Matrix: 0 noise calls below 18 m depth; 2 value-noise samples (16 lattice hashes) near the surface.
* Ore: 1 compare outside the global 3–64 m window; inside it ~7 float compares, then 1–7 header probes; SDF evaluation
  only when the sample lies inside a deposit's conservative AABB.
* No allocations, no virtual calls, no locks. Body build (hash selection + geometry) runs once per touched cell
  (~20–60 cells per chunk) and costs a few hundred nanoseconds.

Measured with the offline harness (MSVC 14.44 `/O2`, 35³ = 42 875 dense samples = 32 m chunk + ghosts, single thread,
shipping `.cpp` sources):

| Chunk layer | Best of 6 passes | Per sample |
| --- | --- | --- |
| All samples inside the ore window (depth 24–58 m, worst case) | 2.9 ms | 68 ns |
| Depth 56–91 m (partly in window) | 0.8 ms | 19 ns |
| Depth 88–123 m (no ore) | 0.34 ms | 8 ns |

The harness also verified: 0 mismatches for repeated same-seed calls, 0 mismatches on a chunk-boundary plane, 0
mismatches across 4 worker threads, override invalidation (disabling/re-enabling an ore, sand-hosted ore), depth-band
containment and all registry/geometry assertions.

---

## 8. Extending materials and using Data Assets

### 8.1 Data Asset overrides (no code changes)

1. Create a Data Asset of class `UExoMaterialDataAsset` at `/Game/Data/Materials/DA_<key>` (for example
   `DA_iron`) and fill its `Material` struct.
2. On world startup, on the **game thread before chunk jobs start**, call
   `FExoMaterialRegistry::LoadDataAssetOverrides()`. Missing packages are skipped silently (the project runs fully on
   built-ins). Existing assets are loaded with `LoadObject<UExoMaterialDataAsset>`.
3. Validation (warnings go to `LogExoGeo`):
   * `Air` cannot be overridden; ids outside `1..Count−1` are rejected.
   * `Key` must be the canonical key for `Id` (e.g. `iron`); empty or mismatching keys are warned about and replaced by
     the canonical key. Enum-style names are accepted by `FromKey`.
   * A Data Asset whose declared `Material.Id` differs from its file name is applied to the **declared** id with a
     warning; invalid declared ids are rejected.
   * Numeric ranges are clamped (probability, concentration, weights, friction, restitution, etc.; negative times,
     densities, radii, thicknesses; `Max < Min` depth/radius/length pairs are swapped) with one warning per field.
   * Deposits whose reach exceeds the 44 m lookup envelope produce a warning (keep `VeinLengthMax ≤ ~60 m` and
     `DepositRadiusMax ≤ ~10 m`).
4. `SetOverride(Def)` applies the same validation for one definition; `ResetOverrides()` restores all built-ins. Both
   bump the registry version, which invalidates the geology thread-local caches automatically.

Example uses: denser ore (`Ore.Probability`), deeper/shallower bands, sand-hosted deposits (`Ore.HostRock = Sand`),
re-tuned mining times or colours, smoke-testing a form by setting another ore's `Ore.Form`.

### 8.2 Adding a new material or ore type (code change)

The enum `EExoMaterial` is part of the save/net format: append new values **before `Count`** and never reorder existing
ones. Then:

1. `Geology/ExoMaterialRegistry.cpp`: add the canonical key/display/enum-name entries to `kRegCanonicalKeys`,
   `kRegDisplayNames`, `kRegEnumNames`, and a definition block in `RegBuildDefaults` (`RegSetIdentity`, `RegSetPhysical`,
   `RegSetMining`, `RegSetRender`, and `RegSetOre` if it is an ore). Sizes are derived from `EExoMaterial::Count`.
2. `Geology/ExoGeologyInternal.h`: append the material to `OreMaterials` (size `NumOres`), add it to
   `IsOreMaterial`, and add a salt to `kGeoOreSalts` in `ExoGeologyModel.cpp` (same order).
3. `Geology/ExoGeologyModel.cpp`: pick/form logic is data-driven from the registry `FExoOreGeologyDef`; a new ore
   automatically uses one of the existing forms (`Pod`, `Vein`, `Disseminated`, `CrystalGeode`). Only a genuinely new
   form needs a branch in `GeoBuildDeposit` (summary) and `GeoEvalDeposit` (SDF), plus `GeoBodyReachMeters` /
   `GeoMaxOverflow` sanity.
4. Rendering / mining / UI read everything from the registry; add matching surface assets under the material's
   `Render.AssetKey` as needed. `FExoMaterialRegistry::GetDebugColor` and `IsOre` pick up the new entry automatically
   once `IsOreMaterial` is updated.

### 8.3 Caveats / notes for integrators

* Call `ClassifySolidSample` only for solid samples (`SDF < 0`); it never returns `Air`, but it does not carve caves.
* `FExoGeologyContext.SurfaceHeightCm` must be the same for a shared sample in neighbouring chunks; `Slope`,
  `Moisture`, `SandMask`, `MountainMask` feed the matrix only (ore placement is absolute in world space), while
  `SurfaceHeightCm` also shifts depth bands via `DepthMeters`.
* Sand columns suppress ore because the built-in ores are stone-hosted; this is intentional host-rock behaviour.
* At 1 m voxel sampling, philonite's thin crystal rim/spikes can occasionally be under-sampled; its core, rim and
  satellite clusters carry the formation. `InclusionDensity` and `DepositRadiusMin/Max` can be raised via override if a
  bolder geode is desired.
* `Ore.HostRock` other than `Stone` requires the matching matrix to exist there (e.g. `Sand`-hosted ore only shows in
  sandy facies); `HostRock` values that are not Soil/Sand/Stone fall back to Stone.
* The offline sanity harness (`geo_test_main.cpp` + shim UE headers + `build.bat`, kept in the agent's temp folder, not
  in the repository) compiled the shipping `.cpp` files against a minimal UE API shim; a full Unreal build with real
  engine headers/UHT remains the integrator's check.

---

## Integrator update — final Stage 1 integration

* **World axes:** `FExoGeologyContext::SurfaceHeightCm` is the terrain height along **Z**; `ClassifySolidSample(WorldPosCm, Context)` expects Unreal world coordinates (X/Y horizontal, Z up) and computes depth as `(SurfaceHeightCm - WorldPosCm.Z) / 100`. The generator calls it only for solid samples, passing the cached column context; the material grid stores `EExoMaterial` as `uint8` per sample.
* **Built-in defaults active:** no `DA_*` Data Assets exist in `/Game/Data/Materials`, so all runs used the built-in registry values documented above. `LoadDataAssetOverrides()` completes with `0 applied, 0 rejected, 10 built-in defaults remain`. Registering Data Assets later requires no code change.
* **Headless self-test (seed 20261227, 75 chunks = 5×5 surface layer Z=0 + 5×5×2 deep layers Z=-2..-1):** 5.7 ms/chunk average generation; surface counts: soil 49,136 / sand 0 / stone 427,356 samples in this region; all 7 ore types were observed across the sampled volume: iron, copper, gold, silver, uranium, cobalt, philonite (38 philonite samples in the deep layers). The 25-chunk surface sample happened to land in a low-sand region; sand bodies exist elsewhere in the world (see the distribution tables above).
* **Ore geometry integration:** ore is stored as a material override on solid samples, so carved surfaces reveal the real 3D distribution; mesher sections split by material (MI_iron, MI_copper, …) and vertex color B flags ore for material effects. Self-test output and in-game stone pit show material sections switching from soil to stone as digging proceeds. Potential future enhancement: per-ore micro-displacement and crystal meso-geometry, outlined in ROADMAP.md.
* **LOD material reprojection** in `ExoChunkMesher` (see VOXEL_ENGINE.md) preserves topsoil/ore materials at coarse LODs so remote terrain does not turn into a soil/stone checkerboard.
