# ExoWorld Stage 2 — Vegetation Architecture (placement, biomes, IDs)

Owner: Agent 1 (Vegetation Architecture). Source files:

| File | Role |
| --- | --- |
| `Source/ExoWorld/Vegetation/ExoVegetationTypes.h` | Shared contracts (types, `EVegetation*` enums, spawn structs, `FExoVegetationChunkData`, `ExoVegetationId::MakeId`). Owned by the integrator; **not modified by this agent**. |
| `Source/ExoWorld/Vegetation/ExoVegetationSpecies.h/.cpp` | Species registry (`FExoVegetationSpeciesRegistry::Get`, 13 species definitions). Owned by Agent 2. |
| `Source/ExoWorld/Vegetation/ExoVegetationGenerator.h` | Public generator API (`FExoVegetationGenParams`, `FExoVegetationGenerator::GenerateChunk`, `ClassifyBiome`). Fixed contract. |
| `Source/ExoWorld/Vegetation/ExoVegetationGenerator.cpp` | **Implementation** of `GenerateChunk` and `ClassifyBiome`. |
| `Source/ExoWorld/Vegetation/ExoVegGenNoise.h` | Private helper (header-only): stateless hash, hash-to-float, value noise / fBm. Not included anywhere else. |

Everything in the generator is pure data + deterministic math: no UObjects, no engine world access, no static
mutable data, no heap churn beyond a handful of `TArray`s per chunk. It can run on any worker thread and is
independent of chunk load order.

---

## 1. Data flow and integration points

```
FExoChunkBuildTask::DoWork()                       [World/ExoChunkSubsystem.cpp]
  1. Spec.Generator->GenerateChunk(Coord, *Data)   -> dense SDF + materials (Cells+3)^3
  2. FExoVoxelOps::ApplyDigOp(*Data, Op) ...       -> persisted dig ops are replayed into the grid
  3. FExoVegetationGenerator::GenerateChunk(Coord, *Data, *Spec.Generator, Spec.VegParams, *Veg)
       - reads only *Data (post-edit SDF + material grid) and WorldGenerator.SampleSurface / SampleField
       - fills FExoVegetationChunkData: Trees / Shrubs / Grass, Biome, ChunkCoord, DensityScale, GenerationMs
  4. FExoChunkMesher::Build(*Data, ...)            -> terrain mesh (unchanged)
  5. result.VegData = Veg                          -> game thread
UExoChunkSubsystem::ApplyJobResult()               -> UVegetationSubsystem::OnChunkReady(Coord, VegData)
UVegetationSubsystem                               -> builds HISM instances (AExoVegetationWorldActor) from the
                                                      immutable spawn lists; owns runtime state / persistence.
```

* `FExoVegetationGenParams` (`Seed`, `ChunkCells`, `VoxelSizeCm`, `TreeDensity`, `ShrubDensity`, `GrassDensity`) is
  copied into every job by `UVegetationSubsystem::GetGenerationParams()`.
* `Params.Seed` is the **world seed** and drives every hash, roll, noise field and ID. The generator grid itself
  (`Terrain.Cells`, `Terrain.VoxelSizeCm`, `Terrain.Coord`) is authoritative for geometry; `Params.ChunkCells` /
  `Params.VoxelSizeCm` are informational (they match in normal operation).
* `Params.*Density` are layer multipliers. `0` disables that layer completely (its loop is skipped or admits
  nothing). Values above `1` are accepted (clamped: trees `2.5`, shrubs `2.5`, grass `3.0`); acceptance is capped
  (`MaxTreeAccept 0.62`, `MaxShrubAccept 0.34`, `MaxGrassAccept 0.70`) so counts stay within the documented
  budgets. Disabling one layer never changes the other two layers.
* `Out.DensityScale` is the non-negative product `TreeDensity * ShrubDensity * GrassDensity` (informational).
* `Out.ChunkCoord = Coord`, `Out.Biome` = dominant biome (see §5), `Out.GenerationMs` = wall time of the call.

The generator never touches runtime state; cutting, felling, support loss and saved deltas are layered on top
by `UVegetationSubsystem` keyed by the stable `Id` returned here. Regenerating the same chunk with the same
terrain data and parameters yields bit-identical lists.

---

## 2. Determinism, threading, randomness

* **No static mutable state.** All state lives in stack locals / a `FVegContext` built per call. The species
  registry is read-only (function-local `static const` table built once, thread-safe). `WorldGenerator` queries
  are `const` and documented thread-safe after `Initialize()`.
* **Hashes** (`ExoVegGenNoise.h`): 32-bit avalanche `Mix32`, `Hash4(A,B,C,D)`, `HashCell(Seed, Salt, X, Y)`,
  `SubHash(H, Sub)`, and `HashToUnit01(H) = (H >> 8) / 2^24` (24 bits -> exactly representable floats). Each
  property (anchor jitter X / Y, acceptance roll, species roll, look = size / scale / yaw / variant, priority,
  material exceptions, noise lattice) has its own salt (`Salt*` enum in the `.cpp`), so streams are independent.
* **Noise fields** are world-space value-noise fBm evaluated at world XY (metres) with integer lattice hashing;
  no lookup tables, no per-chunk state, continuous across chunk seams.
* **ID does not depend on density.** ID = `ExoVegetationId::MakeId(Seed, ChunkCoord, kindByte, cellX, cellY,
  cellZ, speciesByte, variant)` where cell coordinates are the world-aligned layer-grid indices of the candidate
  cell (not jittered positions) and species/variant come from their own hash streams. Density only changes whether
  the cell is accepted. Because neighbour rules use a reference-potential tree set (Density = 1, §6), lowering
  `TreeDensity` only removes trees (strict subset with identical fields/IDs) and never changes shrubs or grass.
* **Chunk order.** Every world cell has exactly one owning chunk (§3). Neighbour lookups only use pure per-cell
  functions (hash + world-aligned climate cache + world noise), never the neighbour chunk's SDF or its accepted
  list. Results therefore do not depend on which neighbours are loaded or in which order chunks finish.

### 2.1 `ExoVegetationId::MakeId` packing note (important)

`MakeId` combines X and Y as `uint64(uint32(CellX)) | (uint64(uint32(CellY)) << 21)`. For **negative** `CellX`
bits 21..31 are set and overwrite the low 11 bits of `CellY`, so two cells with the same negative X and Y
differing by a small amount collide whenever species, variant and `CellZ` are equal. The generator therefore
feeds biased cell coordinates `Cell + 2^20` (`IdCellCoord()`), which occupy exactly the intended 21-bit field
`[0, 2^21)`. With that bias the packing is injective for every cell within ±2^20 cells of the origin (≈ ±786 km
on the 75 cm grass grid, ≈ ±6291 km on the 600 cm tree grid). IDs stay deterministic and stable. Recommended
contract fix (owner of `ExoVegetationTypes.h`): mask the fields, e.g.
`(uint64(uint32(CellX)) & 0x1FFFFF) | ((uint64(uint32(CellY)) & 0x1FFFFF) << 21)`. The biased coordinates remain
valid if that fix lands.

---

## 3. Candidate grids, ownership and seams

| Layer | World-aligned cell | Jitter of anchor inside the cell | Notes |
| --- | --- | --- | --- |
| Trees | 600 cm × 600 cm | 12 % .. 88 % on both axes (72..528 cm) | max 49 owned candidates per 32 m chunk |
| Shrubs | 300 cm × 300 cm | 12 % .. 88 % | max 144 owned candidates |
| Grass | 75 cm × 75 cm | 12 % .. 88 % | ≈ 1 820..1 840 owned candidates; 1 tuft entry per cell |

All grids are anchored at the world origin and independent of chunking: cell `(Cx, Cy)` spans
`[Cx*S, (Cx+1)*S)` (double precision). The anchor is `((Cx + Jx) * S, (Cy + Jy) * S)`.

**Ownership rules (exactly one emitting chunk per world cell):**

1. **Horizontal:** the cell is processed only by the chunk column whose horizontal bounds
   `[OriginXd, OriginXd + ChunkSize) × [OriginYd, OriginYd + ChunkSize)` contain the anchor XY (double compare).
   The loop over cells expands one cell beyond the chunk bounds, because a cell whose origin lies outside can
   still have its jittered anchor inside; all other cells are rejected by the bounds test.
2. **Vertical:** the chunk refines the top surface height `zSurf` at the anchor. It emits the plant only if
   `floor(zSurf / ChunkSize) == Coord.Z` (the chunk owning the surface layer). A chunk whose vertical layer does
   not contain the surface crossing is skipped quickly.
3. The emitted base `PosCm` is clamped into the owning chunk's horizontal bounds and vertical layer
   (`X,Y ∈ [Origin+0.25 cm, Origin+ChunkSize−0.25 cm]`, `Z ≥ OriginZ+0.01`), so every plant's `PosCm` lies in
   its `ChunkCoord` box. Neighbour chunks never evaluate the same anchor, so no plant can be emitted twice.

Because ownership is decided on the anchor (not on the emitted base), a plant near a seam is owned by the chunk
that owns its anchor cell even if the embedded base drifts a few cm along the surface normal. Chunks that are
all air, all solid, or contain no top-surface crossing in their layer return immediately (empty lists, only
`ChunkCoord`, `Biome = Grassland`, `DensityScale`, `GenerationMs` set).

**Spatial lookup for gameplay:** use `Spawn.ChunkCoord` + `Spawn.Id`; do not re-derive ownership from `PosCm`,
because `PosCm.Z` may sit up to the embed depth (5 cm for trees) below a layer boundary when the iso-surface is
within a few cm above it.

---

## 4. Per-chunk pipeline in detail

### 4.1 Fast reject + column-top cache

For each of the `Dim × Dim` sample columns (`Dim = Cells + 3`) scan the dense SDF from the top ghost sample down
to the first solid sample (`Sdf < 0`), storing `ColTop[ix,iy]` (topmost solid sample Z index, `-1` if the column
is all air). If no column has a topmost solid sample at index `1..Dim−2` (i.e. with an air sample above it inside
the grid), the chunk has no top surface in its layer and returns immediately. Cost: `Dim² × Dim` int16 compares
(≈ 43 k for 32³, well under 0.05 ms).

### 4.2 Climate cache

`WorldGenerator.SampleSurface()` is expensive (it evaluates a full 2D column model with neighbour slopes), so it
is **not** called per candidate. Instead a coarse cache is built once per surface chunk:

* world-aligned lattice, step **400 cm**, nodes at integer multiples of 400 cm (`NodeX0 * 400`, ...);
* node range covers `[Origin − 900 cm, Origin + ChunkSize + 900 cm]` on both axes (≈ 14 × 14 = 196 nodes for a
  32 m chunk, ≈ 0.6–0.8 ms);
* the 900 cm margin guarantees that every neighbour-lookup query (adjacent tree cells' anchors, which can lie up
  to `0.88 × 600 = 528 cm` outside the chunk) is bracketed by real nodes shared with the owning chunk;
* interpolation at world XY uses the global lattice coordinate `X / 400` (identical in every chunk) and
  bilinearly blends `HeightCm, MountainMask, PlateauMask, SandMask, Moisture, Temperature, ValleyMask, Erosion,
  Slope, RockLineDepthMeters`. Climate values at any world XY are therefore bit-identical across chunks, which
  makes acceptance rolls seam-consistent.

### 4.3 Ecology fields and candidate acceptance (per owned anchor)

1. Anchor jitter + ownership bounds test.
2. `FExoSurfaceSample` from the climate cache; four noise fields at world XY:
   * `Macro` — fBm 2 octaves, wavelength 95 m, expanded ×1.18 around 0.5 (large forest / steppe patches);
   * `Edge` — fBm 2 octaves, wavelength 27 m, expanded ×1.30 (ecotones, clearings, meadow openings);
   * `ForestNoise F = 0.68·Macro + 0.32·Edge` (first argument of `ClassifyBiome`);
   * `EdgeNoise E` = the `Edge` field (second argument of `ClassifyBiome`);
   * `Fine` — value noise, wavelength 9 m (clumps, gaps, patch density modulation);
   * `Wet` — value noise, wavelength 23 m (local wetness detail for species weights).
3. `EvalBiome(S, F, E)` → biome + thresholds + core factor (§5).
4. Layer acceptance probability (§6), multiplied by the layer's density param and compared to the cell's own
   acceptance roll hash (independent salt per layer).

Only candidates that pass the roll touch the SDF surface refinement, except trees which also compute biome
statistics for every owned cell (for `Out.Biome`).

### 4.4 Terrain surface resolution (SDF)

`FindTopSurface(Ctx, X, Y, OutSurfZ)` — topmost air→solid crossing at the anchor XY from the local chunk grid:

1. Take the four sample columns around (X, Y) (`fx = (X−OriginX)/V + 1`, floor, clamp). If any of them has
   `ColTop == Dim−1` (solid at the topmost grid sample: the top surface leaves the grid above this layer) →
   reject. Columns with `ColTop == −1` (all air) contribute nothing. If none has a solid sample → reject.
2. `ZHi = max over columns of world Z of the air sample directly above the topmost solid sample`
   (`OriginZ + ColTop*V`). At this height the trilinear field is a convex combination of non-negative samples,
   so `SdfAt(X, Y, ZHi) ≥ 0`; this is the "from above" guarantee that cave ceilings / undercuts are never used.
3. Walk down in half-voxel steps (50 cm) evaluating `FExoChunkData::SampleSdfCm` (trilinear, cm) until the first
   negative value (bracket), giving up at the bottom ghost sample.
4. Bisect the bracket 10 times on the trilinear field (≈ 0.05 cm resolution from a 50 cm bracket) → `zSurf`.

`ResolveSurface(Ctx, X, Y, Profile, Out)` then:

1. Reject unless `floor(zSurf / ChunkSize) == Coord.Z`.
2. SDF gradient normal from central differences at `zSurf` with ±20 cm step; reject if `|g| < 0.05`, if
   `N.z < 0.55` (roof / overhang / cliff face), or if local slope `tan = sqrt(1−Nz²)/Nz` exceeds the layer limit.
3. Base `B = P0 − N·EmbedCm` (embedded along the inward normal), clamped into the owning chunk's XY bounds and
   vertical layer.
4. Up to 5 attempts: probe `S(B)`, `S(B + Up·5)`, `S(B + Up·15)`, the layer's vertical air probe
   `S(B + Up·AirProbe)` and ground probe `S(B − Up·GroundProbe)`:
   * reject if `S(B) > +1 cm` (floating in air) or `< −(Embed+12) cm` (pushed too deep);
   * reject if `S(B+Up·15) ≤ 0` (roof within 15 cm; lifting cannot help);
   * reject if vertical probes fail (rock bulge above / void below within the probe distance);
   * if `S(B+Up·5) ≥ −1.5 cm`: run support probes and accept;
   * otherwise (`S(B+Up·5) < −1.5 cm`, buried 5 cm above the base): step `B += N·4 cm` (toward air along the SDF
     gradient), re-clamp and retry.
5. Support probes: `S(B − Up·SupportDepth) < 0` for every layer; trees additionally require
   `S(B − N·140 cm) < 0` (no cave void / overhang roof directly under the root line).

| Layer | Max slope tan | Embed | 5 cm eps | Support depth | Air probe (min air) | Ground probe (min rock) | Analytic parity probes |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Tree | 0.75 (`Nz ≥ 0.80`) | 5 cm | 1.5 cm | 90 cm (negative allowed: support probe only) + normal-line 140 cm | +55 cm (> 12 cm) | −60 cm (< −6 cm) | +50 cm air / −55 cm solid |
| Shrub | 1.00 (`Nz ≥ 0.707`) | 4 cm | 1.5 cm | 45 cm | +50 cm (> 12 cm) | −55 cm (< −6 cm) | +45 cm air / −50 cm solid |
| Grass | 0.85 (`Nz ≥ 0.762`) | 3 cm | 1.5 cm | 15 cm | +30 cm (> 4 cm) | −25 cm (< −1 cm) | — |

**Why the vertical probe margins and the analytic parity guard?** The chunk grid stores SDF samples every 1 m.
The analytic 3D rock field (`ExoWorldGenerator::EvaluateSdfMeters`: strata band + fBm rock perturbation with
amplitude up to 3.6 m) can curve by a few tens of centimetres between samples, so the trilinear interpolant and
the analytic field may disagree by ~50–80 cm in the roughest mountain rock. The vertical probes keep plants off
trilinear surfaces that disagree badly with their neighbourhood. In addition, a tree or shrub that passed every
chunk-grid check is validated once against `WorldGenerator.SampleField` at the exact probes the Stage 2
self-test uses (`base + 50 cm` air, `base − 55 cm` solid for trees; `+45 / −50 cm` for shrubs). This costs two
`SampleField` calls per fully accepted tree/shrub (≈ 0.3–0.6 ms/chunk) and guarantees the self-test's
`AirBad == 0 && GroundBad == 0` assertions. The guard is intentionally not applied to grass, so ground cover can
regrow on freshly dug surfaces where the analytic pre-edit field is stale.

### 4.5 Top material rules

`GetTopMaterial` takes the material of the topmost solid sample of the nearest sample column (round X/Y), with a
fallback to the nearest solid sample at/below `zSurf`. (The stored material exists only at 1 m samples; the
topmost solid sample is the best local proxy for "top material".)

| Layer | Soil | Sand | Stone | Ores / other |
| --- | --- | --- | --- | --- |
| Tree | allowed | only `Pine`, 30 % extra roll (isolated dry pines on sandy ground) | rejected | rejected |
| Shrub | allowed | allowed (species mix favours `ShrubLow`) | 30 % extra roll, only in Shrubland / DryScrub / Rocky / Alpine / Woodland ("rocky soil" ledges) | rejected |
| Grass | allowed (species mix) | only `GrassDry`, 85 % extra roll | rejected | rejected |

No plants on columns without a top surface, and never inside caves (the surface is always the topmost crossing
from above, plus the support probes).

### 4.6 Outputs per plant

For each emitted plant (`size01`, `scale01`, `yaw01` from the cell's look hash; registry = `FExoVegetationSpeciesRegistry::Get`):

* `Scale = 0.85 + 0.30·scale01` (0.85 .. 1.15)
* `YawDegrees = 360°·yaw01`
* `Variant = lookHash % max(1, Def.VariantCount)`
* `Size01 = size01` (0 .. 1)
* Tree: `HeightCm = lerp(Def.HeightMinCm, Def.HeightMaxCm, size01) · Scale`,
  `TrunkRadiusCm = lerp(Def.RadiusMinCm, Def.RadiusMaxCm, size01) · Scale`,
  `MaxHealth = Def.BaseHealth · (0.8 + 0.4·size01)`
* Shrub: `RadiusCm = lerp(Def.RadiusMinCm, Def.RadiusMaxCm, size01) · Scale`,
  `MaxHealth = Def.BaseHealth · (0.8 + 0.4·size01)`
* Grass: `Scale` as above, `ColorVariation = colorHash01 ∈ [0, 1]`
* `PosCm = B` (embedded base), `SurfaceNormal = N` (unit SDF gradient), `ChunkCoord = Coord`,
  `Biome = local cell biome` (tree/shrub); grass has no biome/normal fields.
* `Id = MakeId(Seed, Coord, kind, IdCellCoord(Cx), IdCellCoord(Cy), CellZ, species, Variant)` with
  `CellZ = floor(PosCm.Z / LayerCellCm)` (600 / 300 / 75 cm for tree / shrub / grass; world-aligned, see §2.1
  for the 2^20 bias).
* Tree `PosCm.Z` is on the chunk surface within the owning layer; `SurfaceNormal.Z ≥ 0.8` for trees,
  `≥ 0.707` for shrubs.

---

## 5. Ecological model and `ClassifyBiome`

`ClassifyBiome(Surface, ForestNoise, EdgeNoise)` is deterministic from the interpolated `FExoSurfaceSample` and
the two world-space noise fields (both clamped to `[0, 1]`). The generator uses the same function through
`EvalBiome`, which also returns the thresholds and the `Core` factor for density/species falloff.

Notation: `H = HeightCm/100` (m), `M = Moisture`, `T = Temperature`, `Sand = SandMask`, `Mtn = MountainMask`,
`Plat = PlateauMask`, `Slope` (rise/run, ≥ 0), `F = ForestNoise`, `E = EdgeNoise`. `smooth(a,b,x)` is the usual
cubic smoothstep clamped to `[0,1]`.

Evaluation order (first match wins):

1. **Alpine** — treeline and cold/high ground:
   `(H > 55 && Mtn > 0.15) || H > 66 || (H > 48 && T < 0.25) || (Mtn > 0.60 && H > 50 && T < 0.38)`.
   `Core = 0`.
2. **DryScrub** — dry sand provinces, never forested:
   `(Sand > 0.55 && M < 0.46) || (Sand > 0.30 && M < 0.22)`. `Core = 0`.
3. **Rocky** — steep slopes / escarpments:
   `Slope > 0.80 || (Slope > 0.55 && (Plat > 0.40 || Mtn > 0.40))`. `Core = 0`.
4. **Woodiness thresholds**:
   `Vigor = clamp(M + 0.10·(T − 0.5) − 0.40·Sand + 0.06·clamp(ValleyMask) − 0.05·Plat, 0, 1)`
   `TForest = lerp(0.66, 0.36, Vigor) − 0.06·(E − 0.5)`
   `TWood   = lerp(0.54, 0.24, Vigor) − 0.08·(E − 0.5)` (always `TWood = TForest − 0.12`)
   * `F ≥ TForest` → **forest**; `Core = smooth(0, 0.16, F − TForest)` (0 at patch edge, 1 in the core).
     Conifer index:
     `ColdHigh = 0.45·smooth(20, 55, H) + 0.35·Mtn + 0.35·clamp((0.50 − T)·2, 0, 1)`
     `WarmWet  = 0.35·clamp((M − 0.35)·2, 0, 1) + 0.20·clamp((T − 0.40)·2.5, 0, 1) − 0.25·clamp((H − 35)/25, 0, 1)`
     `C = ColdHigh + WarmWet + 0.12·(E − 0.5)`
     `C ≥ 0.64` → **ConiferForest**; `C ≥ 0.46` → **MixedForest**; otherwise **DeciduousForest**.
   * `TWood ≤ F < TForest` → **Woodland**; `Core = smooth(0, 0.12, F − TWood)`.
   * otherwise **open**: **Shrubland** if `Vigor < 0.36 || Slope > 0.30 || (E > 0.58 && Vigor < 0.55) ||
     (Mtn > 0.30 && H > 35)`, else **Grassland**. `Core = 0`.

Interpretation: `F` is the patch axis (large 95 m patches + 27 m clearings/gaps); `E` is the ecotone axis: it
nudges the thresholds by ±0.03–0.04 (more/less forest at the same climate), and also feeds the species weights
(edge species, mixed stands). `Core` measures how far inside a forest/woodland patch a cell is (0 at the lower
threshold edge, 1 in the dense interior); forests have high tree density in the core and shrubs concentrated at
the edges, while grass thins in the core and thickens toward edges and clearings. Clearings inside a forest are
regions where the 27 m noise lowers `F` below `TForest`; they classify as Woodland/Shrubland/Grassland locally
and therefore receive meadow grass, shrubs and occasional isolated trees. Open ground near a forest edge keeps
Woodland, producing the birch/pine-dominated ecotone.

`Out.Biome` (chunk dominant biome) is the mode of the biome histogram over all owned 600 cm tree-grid anchors
(ties → lower enum value). In ecotone chunks (e.g. a chunk half Alpine, half ConiferForest) individual plants
carry the biome of their own cell; the chunk label is only a coarse overlay/debug hint.

---

## 6. Density model and ecotone behaviour

Per-candidate acceptance probability = `clamp(Base(biome, Core/Fine) · modifiers · DensityParam, 0, MaxAccept)`.
The candidate's own hash roll is fixed, so the same cell is accepted/rejected identically in every chunk.

### 6.1 Trees (600 cm grid, ≈ 36–49 owned candidates per 32 m chunk, `MaxTreeAccept = 0.62`)

| Biome | Base acceptance | Tree mean / p50 / p90 / max (measured, 847 surface chunks) |
| --- | --- | --- |
| ConiferForest | `lerp(0.21, 0.47, Core)` | 6.68 / 7 / 12 / 19 |
| MixedForest | `lerp(0.19, 0.43, Core)` | 4.74 / 4 / 10 / 15 |
| DeciduousForest | `lerp(0.18, 0.41, Core)` | 5.55 / 6 / 10 / 14 |
| Woodland | `lerp(0.070, 0.155, Core)` | 2.37 / 2 / 5 / 8 |
| Shrubland | `0.024` | 0.72 / 0 / 2 / 5 |
| Grassland | `0.013` | 1.46 / 1 / 3 / 6 (chunk labels include ecotone cells) |
| DryScrub | `0.010` | 0.00 (rare dry pine, see below) |
| Rocky | `0.010` | 1.09 / 0 / 3 / 6 |
| Alpine | `0` | 0 in pure Alpine cells (ecotone chunks can contain trees from non-Alpine cells) |

Modifiers: `AltFade = 1 − 0.55·smooth(46, 55, H)` (treeline thinning), `SlopeFade = 1 − 0.55·smooth(0.38, 0.75,
Slope)`, `PatchMod = 0.85 + 0.30·Fine` (local clumping / gaps), `× clamp(TreeDensity, 0, 2.5)`.

**Spacing suppression.** Two tree cells in adjacent 600 cm cells can have nearly coincident anchors. Each
accepted candidate checks the 8 neighbouring cells' *reference potentials* (same pure function with Density = 1):
if a higher-priority (hash) potential tree anchor is closer than **340 cm**, the candidate is suppressed. Both
cells compute the same rule regardless of which chunk owns them, so the minimum distance between any two emitted
trees is ≥ 340 cm across chunk borders (measured minimum 341.2 cm) and no neighbour chunk data is needed. The
suppression rate is small (≈ 4 % of accepted candidates). A tree whose higher-priority neighbour later fails
terrain validation is still suppressed (slight density loss at rock/cliff edges, deterministic).

**Sampling (`PickWeighted` over species weights, then × `Def.DensityWeight`).** `Wet = clamp(0.7·(M−0.35)·1.8 +
0.3·WetNoise, 0, 1)`, `Dry = clamp((0.55−M)·2.2, 0, 1)`, `Cold = clamp((0.50−T)·2, 0, 1)`,
`Warm = clamp((T−0.45)·2.2, 0, 1)`, `Alt = smooth(28, 54, H)`, `EdgeMix = 0.5·(1−Core) + 0.5·E`:

| Biome | Spruce | Fir | Pine | Birch | Oak | Beech |
| --- | --- | --- | --- | --- | --- | --- |
| ConiferForest | `0.40+0.35W+0.25C+0.20A` | `0.25+0.25C+0.25A+0.25E+0.15W` | `0.10+0.40D+0.30S+0.20E+0.15Sand` | `0.08+0.30E·W` | – | – |
| MixedForest | `0.22+0.30C+0.18A` | `0.15+0.22C+0.18A+0.12W` | `0.18+0.25D+0.22S+0.10Sand` | `0.16+0.35E+0.18W` | `0.12+0.25Warm+0.20D` | `0.14+0.22W+0.15Warm` |
| DeciduousForest | `0.03+0.12C` | `0.02+0.08C` | `0.05+0.18D+0.15S` | `0.20+0.40E+0.25W` | `0.24+0.25Warm+0.22D+0.10E` | `0.30+0.30W` |
| Woodland | `0.07+0.18C` | `0.05+0.12C` | `0.22+0.32D+0.22S+0.12Sand` | `0.32+0.25E+0.20W` | `0.20+0.22Warm+0.12D` | `0.10+0.12W` |
| Shrubland | `0.08+0.12C` | `0.04+0.06C` | `0.38+0.30D+0.20S+0.12Sand` | `0.22+0.25W+0.12E` | `0.24+0.18Warm` | `0.04+0.05W` |
| Grassland | `0.05+0.08C` | `0.03+0.05C` | `0.10+0.10D` | `0.34+0.25W+0.10E` | `0.32+0.20Warm` | `0.16+0.12W` |
| DryScrub | `0.02` | `0.01` | `0.70+0.15S` | `0.04` | `0.15+0.10Warm` | `0.01` |
| Rocky | `0.08+0.10C` | `0.05+0.06C` | `0.72+0.12S` | `0.10+0.10W` | `0.05+0.04Warm` | `0.02` |

(`S = clamp(Slope)`, `Sand = clamp(SandMask)`, `E = EdgeMix` in the table.) Material then filters: Soil only,
plus the rare Pine-on-Sand exception. Measured species shares by dominant biome (36 000+ trees, seed 12346):
ConiferForest Spruce 39 % / Fir 41 % / Pine 9 % / Birch 9 %; MixedForest Spruce 17 / Fir 22 / Pine 14 / Birch
21 / Oak 11 / Beech 15; DeciduousForest Birch 32 / Oak 26 / Beech 29 / Pine 7 / Spruce+Fir 6; Woodland Birch 32
/ Fir 21 / Oak 17 / Spruce 11 / Beech 10 / Pine 9.

### 6.2 Shrubs (300 cm grid, ≈ 121–144 owned candidates, `MaxShrubAccept = 0.34`)

| Biome | Base acceptance | Measured shrubs mean (max) |
| --- | --- | --- |
| ConiferForest | `lerp(0.035, 0.20, 1−Core)` | 6.65 (27) |
| MixedForest | `lerp(0.050, 0.24, 1−Core)` | 5.86 (22) |
| DeciduousForest | `lerp(0.050, 0.24, 1−Core)` | 8.15 (26) |
| Woodland | `0.13 + 0.11·Core` | 13.12 (30) |
| Shrubland | `0.19 + 0.12·Fine` | 11.43 (27) |
| DryScrub | `0.11 + 0.12·Fine` | 4.33 (9) in the hills sample; 14.3 (25) in dry sand chunks (§9 bucket 6) |
| Grassland | `0.035 + 0.035·Fine` | 10.08 (17) in ecotone chunks |
| Rocky | `0.050 + 0.030·Fine` | 2.95 (13) |
| Alpine | `0.050` | 7.00 (9) in ecotone chunks; 1.25 (3) in pure Alpine chunks |

Modifiers: `× (1 − 0.35·smooth(0.45, 0.75, Slope))`, `× clamp(ShrubDensity, 0, 2.5)`. Acceptance is evaluated
before terrain/material checks; the terrain rules of §4 then reject slopes > 1.0, Stone except the 30 % open-biome
roll, and air/void checks.

**Tree clearance.** After terrain, material and analytic checks, a shrub is rejected if a *reference-potential*
tree base (Density = 1) lies within **170 cm** (checks the 3×3 tree cells around the shrub; pure function, so it
works across chunk seams). Measured minimum distance between emitted trees and shrubs: 170.5 cm. The clearance is
independent of `TreeDensity`, so shrubs never move when tree density changes.

Species weights (`Low/Thicket/Tall/Broad`; `EdgeMix = 0.5·(1−Core)+0.5·E`; on Sand `Low ×2.2`, others `×0.6`):

| Biome | ShrubLow | ShrubThicket | ShrubTall | ShrubBroad |
| --- | --- | --- | --- | --- |
| ConiferForest | `0.30+0.25D` | `0.15+0.20E` | `0.30+0.20W` | `0.12+0.15W` |
| MixedForest | `0.18+0.20D` | `0.25+0.20E` | `0.22+0.15W` | `0.22+0.20W` |
| DeciduousForest | `0.16+0.15D` | `0.25+0.15E` | `0.10+0.10W` | `0.36+0.25W` |
| Woodland | `0.30+0.20D` | `0.32+0.15E` | `0.14+0.10W` | `0.16+0.15W` |
| Shrubland | `0.42+0.20D` | `0.30+0.10E` | `0.10+0.05W` | `0.12+0.15W` |
| Grassland | `0.45+0.15D` | `0.28+0.10E` | `0.12+0.05W` | `0.12+0.15W` |
| DryScrub | `0.72` | `0.14+0.08E` | `0.06` | `0.05` |
| Rocky | `0.75` | `0.10` | `0.03` | `0.05` |
| Alpine | `0.82` | `0.10` | `0.02` | `0.04` |

(`D = Dry`, `W = Wet`.) Measured shares: DryScrub `ShrubLow` 144/172; Alpine 19 Low / 6 Thicket / 5 Tall / 5
Broad; DeciduousForest Broad 502, Thicket 460; Woodland Thicket 464 / Low 469; Shrubland Low 397 / Thicket 279.

### 6.3 Grass (75 cm grid, ≈ 1 820 owned candidates, one tuft per cell, hard cap 1 400, `MaxGrassAccept = 0.70`)

| Biome | Base acceptance | Measured grass mean (max) |
| --- | --- | --- |
| Grassland | `0.56 + 0.16·Fine` | 838 (1 116) |
| DeciduousForest | `lerp(0.16, 0.60, 1−Core)` | 365 (947) |
| MixedForest | `lerp(0.13, 0.58, 1−Core)` | 243 (830) |
| ConiferForest | `lerp(0.07, 0.34, 1−Core)` | 216 (766) |
| Woodland | `0.40 + 0.14·Fine` | 561 (1 033) |
| Shrubland | `0.30 + 0.14·Fine` | 396 (913) |
| DryScrub | `0.16 + 0.08·Fine` | 83 (160) in the hills sample; 269 (361) in dry sand chunks |
| Rocky | `0.05 + 0.03·Fine` | 106 (448) |
| Alpine | `0.10 + 0.06·Fine` | 67 (130) in pure Alpine chunks |

Modifiers: `× (0.85 + 0.30·Fine)` (tuft clumping), `× (1 − 0.35·smooth(0.45, 0.85, Slope))`,
`× clamp(GrassDensity, 0, 3)`, then clamped to `0.70`. On Sand the acceptance gets an extra `0.85` roll and the
species is forced to `GrassDry`; Stone/ore/air are rejected.

Species weights (`Meadow / Tall / Dry`, × `Def.DensityWeight`; `EdgeMix = 0.5·(1−Core)+0.5·E`):

| Biome | GrassMeadow | GrassTall | GrassDry |
| --- | --- | --- | --- |
| ConiferForest | `0.48+0.15W` | `0.18+0.25W` | `0.22+0.15D` |
| MixedForest | `0.48+0.15E` | `0.24+0.30W` | `0.14+0.25D` |
| DeciduousForest | `0.48+0.15E` | `0.28+0.30W` | `0.10+0.22D` |
| Woodland | `0.50` | `0.20+0.25W+0.10E` | `0.20+0.30D` |
| Grassland | `0.52+0.15E` | `0.16+0.35W` | `0.14+0.30D` |
| Shrubland | `0.44` | `0.16+0.25W` | `0.32+0.25D` |
| DryScrub | `0.12` | `0.05` | `1.00` |
| Rocky | `0.42` | `0.10` | `0.40` |
| Alpine | `0.55` | `0.12` | `0.32` |

Measured grass shares: Grassland 59 % Meadow / 30 % Tall / 11 % Dry; DeciduousForest 57 / 33 / 10; DryScrub
chunks 82–93 % Dry (Soil patches keep some meadow/tall); ConiferForest 55 / 30 / 15.

### 6.4 Species × biome summary matrix

| Biome | Trees | Shrubs | Grass |
| --- | --- | --- | --- |
| ConiferForest | Spruce, Fir (dominant); Pine on dry/rocky/edges; Birch at moist edges | Tall (moist/understory), Low, Thicket/ Broad at edges | Meadow, Tall; Dry in needles/dry spots |
| MixedForest | Spruce, Fir, Pine + Birch, Oak, Beech (balanced) | Thicket, Broad, Tall, Low | Meadow, Tall (clearings) |
| DeciduousForest | Birch (edges/moist), Beech (moist), Oak (warmer/drier); rare Pine/Spruce/Fir | Broad, Thicket, Low | Meadow, Tall (clearings/edges) |
| Woodland | Birch (edges), Pine (dry/rocky), Oak (warm), Beech, some Fir/Spruce | Thicket, Low | Meadow, Tall, Dry |
| Shrubland | rare isolated Pine / Birch / Oak | Low dominant, Thicket | Meadow, Dry, some Tall |
| Grassland | 0–3 isolated Birch / Oak / Beech (ecotone cells can add more) | sparse Low / Thicket | dense Meadow + Tall (up to ~1 100 tufts) |
| DryScrub | practically none (rare Pine on sandy soil, 30 % roll) | Low dominant, some Thicket | GrassDry dominant (up to ~360) |
| Rocky | rare Pine, some Birch/Spruce/Fir on soil pockets | sparse Low | sparse Meadow/Dry |
| Alpine | none | sparse Low | alpine Meadow / Dry, sparse |

---

## 7. IDs

```
Id = ExoVegetationId::MakeId(
        WorldSeed, ChunkCoord, kindByte,           // Tree=0, Shrub=1, Grass=2
        CellX + 2^20, CellY + 2^20, CellZ,         // layer-grid cell indices (§2.1)
        speciesByte, Variant)
```

* `CellX, CellY` are the 600 / 300 / 75 cm grid cell indices (not the jittered anchor).
* `CellZ = floor(PosCm.Z / LayerCellCm)`.
* `Variant = lookHash % max(1, VariantCount)`; species comes from the biome/climate/noise roll.
* IDs are 64-bit, never 0, identical on every machine/thread (integer mixing + 24-bit float conversion), and
  independent of density parameters, jitter-free and stable across reloads. Tree/shrub IDs are persisted;
  grass IDs exist for debug/instancing only.
* `MakeId` encodes `ChunkCoord`, so the same cell index in another chunk layer would be a different ID; layer
  ownership guarantees each world cell is emitted by exactly one chunk.

---

## 8. Performance

Measured with an offline harness (MSVC 14.44 `/O2 /std:c++20`, single thread, real `ExoWorldGenerator`,
`ExoChunkData`, geology and species registry sources compiled against a small shim; seed 12346; 32³ chunks,
100 cm voxels). "Surface chunk" = call that produced at least one plant; 847 surface chunks out of 2 500 layer
calls in a 25 × 25 chunk-column area (4 vertical layers −1..2):

| Metric | Value |
| --- | --- |
| Surface-chunk time, mean | **1.66 ms** |
| p50 / p95 / p99 | 1.63 / 2.29 / 2.81 ms |
| Max (best run) | 3.5 ms (single OS-scheduling outliers up to ~10 ms were observed in some runs) |
| All-layer call mean (incl. skipped chunks) | 0.85 ms |
| Empty / sub-surface / above-surface chunk (fast reject) | < 0.05 ms |

Where the time goes (surface chunk, 32³): climate cache ≈ 196 `SampleSurface` calls ≈ 0.6–0.8 ms; SDF refinement
(≈ 1 200 grass surface lookups × ~15 `SampleSdfCm` calls, shrubs ≈ 120 × 15, trees ≈ 40 × 15) ≈ 0.3–0.5 ms;
analytic parity guard (≈ 25 `SampleField` calls for accepted trees + shrubs) ≈ 0.3–0.6 ms; hash noise, species
picking and spawn filling ≈ 0.1–0.2 ms. Budget target was 6–10 ms; the implementation is well below it.

Allocations per call: `ColTop` (`Dim²` int16), climate grid (`NX·NY` samples), output arrays (reserved 16 / 40 /
1 024 and reused via `FExoVegetationChunkData::Reset()`). No per-candidate heap use, no world-generation calls in
inner loops. Scaling: `Cells` 16 → ≈ 0.4×, 64 → ≈ 4× (linear in area); chunks without a top surface skip the
climate cache and all layers.

---

## 9. Verification (offline harness, real sources)

Scenario results (seed 12346; 625 chunk columns, 4 layers, 847 non-empty surface chunks):

* **IDs:** 0 duplicates among all trees, shrubs and grass (≈ 9 900 plants, built before the bias fix had 295
  duplicates — this is how the `MakeId` packing issue was found).
* **Ownership:** 0 plants outside their chunk's XY bounds / vertical layer; cross-chunk tree pairs closer than
  340 cm: 0 (min 341.2 cm); min tree–shrub base distance 170.5 cm (0 pairs < 150 cm).
* **Terrain:** 0 failures of SDF clearance probes (`+15 / +5 cm`, support, slope limits); 0 violations of the
  self-test's analytic probes (`SampleField(base+50) > 0`, `SampleField(base−55) < 0` for trees; ±45/−50 for
  shrubs) over ≈ 9 900 plants.
* **Determinism:** 153 repeated calls bit-identical (all fields compared).
* **Density:** `TreeDensity = ShrubDensity = GrassDensity = 0` disables exactly the corresponding layer and
  leaves the other two lists unchanged; 50 % density gives a strict subset (identical IDs and fields, 0 extra
  plants).
* **Non-default grids:** `Cells = 16` (chunk 16 m) and `Cells = 32, Voxel = 50 cm` (chunk 16 m): valid
  ownership, unique IDs, deterministic.
* **Post-edit terrain:** 8 chunks with a 3.2 m dig sphere applied via `FExoVoxelOps::ApplyDigOp` before
  generation: regenerated lists pass all checks, no plants left at the removed tree location.
* **Self-test parity:** seed 20261227, spawn-centred 5×5×2 layers (same setup as `ExoSelfTestCommandlet`):
  25 trees / 410 shrubs / 10 815 grass; analytic probes 0 bad of 435 samples (self-test requires trees > 15,
  duplicate IDs 0, ownership errors 0, air/ground violations 0).

Per-biome chunk expectations (radius 12 run, 847 non-empty chunks, mean / max):

| Dominant biome | Chunk share | Trees | Shrubs | Grass |
| --- | --- | --- | --- | --- |
| ConiferForest | 20.2 % | 6.68 / 19 | 6.65 / 27 | 216 / 766 |
| MixedForest | 19.4 % | 4.74 / 15 | 5.86 / 22 | 243 / 830 |
| DeciduousForest | 20.9 % | 5.55 / 14 | 8.15 / 26 | 365 / 947 |
| Woodland | 13.0 % | 2.37 / 8 | 13.12 / 30 | 561 / 1033 |
| Shrubland | 9.0 % | 0.72 / 5 | 11.43 / 27 | 396 / 913 |
| Grassland | 3.1 % | 1.46 / 6 | 10.08 / 17 | 838 / 1116 |
| DryScrub | 0.7 % | 0.00 / 0 | 4.33 / 9 | 83 / 160 |
| Rocky | 13.2 % | 1.09 / 6 | 2.95 / 13 | 106 / 448 |
| Alpine | 0.6 % | 1.00 / 3 | 7.00 / 9 | 251 / 324 |
| **All surface chunks** | 100 % | **4.00 / 19** | **7.68 / 30** | **317 / 1116** |

Representative areas found by scanning the world (`Mode 4`, 12 chunks each):

| Area | Trees mean / max | Shrubs mean / max | Grass mean / max |
| --- | --- | --- | --- |
| Mountain forest belt (≈ 35–52 m, slope < 0.45) | 1.75 / 4 | 7.5 / 15 | 190 / 416 |
| Flat moist lowland plains | 7.42 / 15 (Mixed 9.0, Deciduous 9.2, Grassland 0.5) | 10.5 / 26 | 577 / 1157 (Grassland 1066) |
| Dry sand (DryScrub) | 0.00 / 0 | 14.3 / 25 | 269 / 361 (93 % GrassDry) |
| Alpine (mountain tops > 55 m) | 0.08 / 1 | 1.25 / 3 | 67 / 130 |

This matches the targets: forest patches up to ~12–19 trees (99 % of forest chunks ≤ 15), open grassland 0–1
isolated trees in pure cells (ecotone chunks can carry a few more from adjacent woodland/forest cells), mixed
region average ≈ 4–7 trees/chunk, shrubs up to 30/chunk, grass up to ~1 150 tufts (hard cap 1 400).

How to re-run: the harness is not part of the repository. It lives in the agent's temp folder
(`%LOCALAPPDATA%\Temp\opencode\veg_test`) with `build.bat` (MSVC 14.44 + a ~300-line `CoreMinimal.h` shim) and
`veg_test_main.cpp` (modes `0` sweep, `1` density, `2` layers/cells/voxel, `4` representative areas, `6` dig,
`7` self-test mimic, `8` analytic-vs-trilinear profile).

---

## 10. Debug information and tuning

* `FExoVegetationChunkData::Biome` = dominant biome (mode over owned tree anchors; see §5). Show it in chunk
  debug overlays (`EExoDebugView::Vegetation`) and compare with `EVegetationBiome` colours.
* `GenerationMs` is recorded by the generator itself (inside the job) and also measured by
  `UExoChunkSubsystem` (`FExoChunkJobResult::VegMs`); `UVegetationSubsystem` exposes `LastVegGenMs/AvgVegGenMs`.
* Spawns carry `Biome`, `ChunkCoord`, `Variant`, `Scale`, `Yaw`, ids; `PosCm` is the embedded base and
  `SurfaceNormal` the SDF normal, which can be drawn as a short arrow in debug views.
* Tuning knobs (all at the top of `ExoVegetationGenerator.cpp`): grid sizes and climate step/margin, spacing
  constants, acceptance clamps, layer profiles (slope/embed/probes), hash salts, noise wavelengths in
  `SampleCellNoise`, `EvalBiome` thresholds, per-biome acceptance and species weight tables.
* A quick sanity check without the editor: call `GenerateChunk` on a generated chunk and verify the invariants
  of §9 (ownership, analytic probes, duplicates).

---

## 11. Caveats and known limitations

1. **`MakeId` negative-X overlap** (§2.1): the shared helper loses bits for negative cell X; the generator
   compensates by biasing cell coordinates by 2^20. If the contract is fixed later, keep the bias (still valid)
   or recompute IDs — changing IDs is a save-format change for trees/shrubs.
2. **Material resolution is 1 m.** The top material is read from the topmost solid sample of the nearest sample
   column. On thin-soil mountain slopes the top sample can already be Stone where the surface looks soil-like;
   such spots are simply rejected (slightly sparser forest on thin soils).
3. **Trilinear vs analytic SDF.** The chunk stores 1 m samples; the analytic rock field can disagree by several
   tens of cm in rough rock. Trees/shrubs are guarded against `WorldGenerator.SampleField` probes; grass is not
   (it follows the edited chunk grid, so it can occasionally sit inside an analytic rock bulge on extreme
   mountain slopes, which the self-test does not check).
4. **Analytic guard after digging.** `SampleField` reflects the unedited terrain. On chunks regenerated with
   dig ops, trees/shrubs on carved surfaces where the pre-edit rock was within ~50 cm above the new base are
   rejected; grass still colonises the new surface. This is conservative and only affects dig scars.
5. **Dominant biome on ecotone chunks** can differ from individual plants' biomes (e.g. a mostly-Alpine chunk
   can hold a few conifers from its lower, non-Alpine cells). `Spawn.Biome` is the local cell biome.
6. **Pine on sand** is intentionally rare (needs a Pine species roll × 30 % roll × low DryScrub/Shrubland
   acceptance); many DryScrub chunks have zero trees.
7. **DryScrub grass mix on soil:** `GrassDry` is 82–93 % in DryScrub chunks; soil pockets keep some meadow/tall
   (deliberate, dry grass weight is further scaled by `DensityWeight = 0.7` in the species registry).
8. **Runtime thinning** (`UVegetationSubsystem::SetDensityScales`) filters the already-generated lists by ID
   hash; it is independent of `Params.*Density`, which is a generation-time (quality preset) multiplier.
9. **`Params.ChunkCells` / `Params.VoxelSizeCm`** are informational; geometry uses `Terrain.Cells` /
   `Terrain.VoxelSizeCm` / `Terrain.Coord`. `Params.Seed` must equal the world seed given to
   `FExoWorldGenerator::Initialize`.
10. **Chunk units are assumed to be the same as the terrain generator's** (`Terrain.GetOriginCm()`), i.e.
    `Coord` passed to `GenerateChunk` equals `Terrain.Coord` (always true in `FExoChunkBuildTask`).
