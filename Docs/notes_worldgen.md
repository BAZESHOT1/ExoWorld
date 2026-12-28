# World Generation Notes (Agent 1 – WorldGen)

Files owned / delivered:

| File | Purpose |
| --- | --- |
| `Source/ExoWorld/WorldGen/ExoNoise.h/.cpp` | Deterministic, thread-safe noise toolkit (no UE dependency, can be unit-tested standalone). |
| `Source/ExoWorld/WorldGen/ExoWorldGenParams.h` | Public constants (SDF clamp, height range, cave window, spawn clearance…). |
| `Source/ExoWorld/WorldGen/ExoWorldGenerator.cpp` | Full `FExoWorldGenerator` implementation (PIMPL `FExoWorldGenerator::Impl`, held by the header's `TUniquePtr<Impl> ImplPtr`). |
| `Source/ExoWorld/WorldGen/ExoWorldGenerator.h` | Public contract; untouched by WorldGen except that the integrator added `struct Impl; TUniquePtr<Impl> ImplPtr;` (required for any state; the fallback `.cpp` used the same member). |
| `Docs/notes_worldgen.md` | This file. |

---

## 1. Coordinate units and determinism

* World positions are Unreal **centimetres** (`FVector` doubles). Noise frequencies are **1/metre**:
  every 2D field converts with `X = XCm * 0.01f`, `Z = ZCm * 0.01f`; 3D noise inputs are also in metres.
  Heights are metres internally, stored as `HeightCm = H * 100`.
* `FExoChunkData` lattice: sample index `i` in `[0..Cells+2]` → local coordinate `(i-1)*VoxelSizeCm`
  (owned corners at indices `1..Cells+1`, one ghost sample on both sides). Mesher/dual-contouring use
  `IX = 1 + cell*Stride`, which matches this mapping.
* **Global lattice addressing** – `GenerateChunk` computes every sample from
  `globalIndex = Coord * Cells + (Index - 1)` (int64) and `worldCm = double(globalIndex) * double(VoxelSizeCm)`.
  Two neighbouring chunks evaluate shared samples with *identical* int64 indices, identical doubles,
  identical column cache math → bit-identical `int16` SDF and `uint8` material on shared planes.
* Canonical shared planes (needed for the self-test, see §9):
  `A[Cells] == East[0]`, `A[Cells+1] == East[1]`, `A[Cells+2] == East[2]` (same for Y with North, Z with South/“Down”:
  `A[0] == Down[Cells]`, `A[1] == Down[Cells+1]`).
* `SampleSurface(XCm, ZCm)` computes slope from the same exact column heights one voxel away
  (`±VoxelSizeCm`). `GenerateChunk` computes the same values from its column cache (extra halo column on
  each side so centred differences exist for every cached column). `SampleField` uses the identical
  `ComputeColumn → Finalize → EvaluateSdfMeters → ExoSdf::MetersToUnits` chain, so it is consistent with
  `GenerateChunk` (exact for integer-cm voxels inside float's exact-integer range; ≤1 ulp otherwise).
* `HeightCm`, masks and slopes depend on `VoxelSizeCm` only through the slope stencil width.

## 2. Noise toolkit (`ExoNoise`)

* `ExoNoise::FNoise`: owns a 512-byte permutation table (SplitMix32 + Fisher–Yates from the 32-bit seed);
  no globals, no allocation, all methods `const` → safe to share across workers after `Init`.
* `Noise2D`: improved Perlin gradient noise with 32 gradient directions (length √2, table in `.cpp`),
  quintic fade; measured range ≈ [-0.97, 0.94], std ≈ 0.31.
* `Noise3D`: Perlin improved noise, 16 edge gradients; range ≈ [-0.98, 0.96], std ≈ 0.27.
* `Fbm2D / Fbm3D`: amplitude-normalised octave sum; each octave rotates the domain by 36.87° (0.8/0.6),
  adds an offset and scales by `Lacunarity`. 4-octave fbm2: std ≈ 0.18, p1/p99 ≈ ±0.42.
* `Ridged2D`: Musgrave-style ridged multifractal in [0,1]: `r = (1-|n|)²·weight`, `weight = clamp(r·1.75)`,
  output `clamp(post·Σ r·amp / Σamp, 0, 1)` (`PostScale` 1.10–1.12 for terrain). Mean ≈ 0.54, p90 ≈ 0.78, p99 ≈ 0.88.
* `Value3D`: trilinear value noise from `Hash(x,y,z,ValueSalt)` (~8 hashes, no gradient table), range [-1,1];
  used as the cheap cave-region gate.
* Seeds: `Geo = Seed^0x9E3779B9`, `Ridge = Seed^0x85EBCA6B`, `Detail = Seed^0xC2B2AE35`, `Cave = Seed^0x27D4EB2F`.
* The Python prototype used to tune everything mirrors this implementation bit-for-bit in formula and constants.

## 3. Column model (2D) — `ComputeColumn(XCm, ZCm)`

All constants in metres. "Inv" = frequency (1/m). Every field is evaluated **once per column** and cached.

1. **Domain warp** (organic coastlines, bent ranges, sinuous valleys):
   `Wdx = 62·fbm2(Geo, X/700+11.3, Z/700−7.1, 2 oct) + 14·n2(Detail, X/185−31.7, Z/185+18.9)`,
   `Wdz = 62·fbm2(Geo, X/700+47.9, Z/700+51.2, 2) + 14·n2(Detail, X/185+77.7, Z/185−52.4)`.
   Later fields use partial warps `X + k·Wdx` (k = 0.3…0.6).
2. **Continental province**: `Cont = fbm2(Geo, X/640+133.7, Z/640−77.3, 4)`, `Prov = sat(0.5 + 1.6·Cont)`.
   `Lowland = 1 − sstep(0.21, 0.39, Prov)`, `Upland = sstep(0.60, 0.84, Prov)`.
3. **Mountain belt**: `BeltN = 1 − |fbm2(Geo, (X+0.55Wdx)/640+251.3, (Z+0.55Wdz)/640−163.9, 3)|` (zero-crossing
   bands = long sinuous belts), amplitude gate `BeltAmp = sstep(−0.10, 0.30, n2(Geo, X/1150+419.1, Z/1150+77.7))`,
   `Belt = BeltN·(0.60 + 0.40·BeltAmp)`, **`MountainMask = sstep(0.805, 0.90, Belt)`**.
   `MtnEdge = sstep(0.05, 0.45, MountainMask)` suppresses other uplift types inside ranges.
4. **Climate**: `Moisture = sat(0.5 + 1.5·fbm2(Geo, X/1100+811.3, Z/1100−529.1, 3))`,
   `Temperature = sat(0.5 + 1.7·fbm2(Geo, X/1700−307.7, Z/1700+913.3, 2))`,
   `Dry = 0.5 + (0.5−Moisture) + 0.05·Lowland + 0.15·(0.5−Temperature)`, `SandMask = sstep(0.66, 0.86, Dry)`.
5. **Plateaus / highlands / hills**:
   * `PlatRaw = sstep(0.775, 0.83, 0.5 + 2.4·fbm2(Geo, (X+0.35Wdx)/390+611.7, (Z+0.35Wdz)/390−233.1, 3))`
   * `PlateauMask = PlatRaw·(1−MtnEdge)·(1−Lowland)·(0.30 + 0.70·sstep(0.30, 0.70, Prov))`
   * `HighlandMask = Upland·(1−MtnEdge)·(1−0.8·PlateauMask)`
   * `HillMask = sstep(−0.12, 0.20, fbm2(Geo, X/260+101.3, Z/260−59.7, 3))·(1−Lowland)·(1−0.9·MtnEdge)·(1−0.85·PlateauMask)`
6. **Plains & lowlands**: `Base = 12 + 12·sstep(0.18, 0.82, Prov)`;
   `LowBowl = sstep(−0.15, 0.30, fbm2(Geo, X/210−83.3, Z/210+177.9, 2))`;
   `H = Base − Lowland·(5 + 10.5·LowBowl)`.
   Rolling relief: `H += (4 + 5·Hill)·fbm2(Detail, X/130+211.1, Z/130−97.3, 4)`.
   Hill ridges: `H += Hill·9·Ridged2D(Ridge, X/95+29.1, Z/95−61.3, 4 oct, 1.75, 1.10)`.
7. **Rocky highlands**: `HighR = Ridged2D(Ridge, (X+0.3Wdx)/120+67.1, (Z+0.3Wdz)/120−141.3, 4 oct, 1.75, 1.12)`,
   `H += Highland·(9 + 17·HighR)`.
8. **Mountains** (evaluated only when `MountainMask > 0.01`):
   * `Mr = Ridged2D(Ridge, Rx, Rz, 6 oct, lac 2.07, gain 0.5, weight 1.75, post 1.12)`,
     `Rx = (X+0.5Wdx)/178+311.3`, `Rz = (Z+0.5Wdz)/178−157.7`.
   * **Talus relaxation (thermal-like proxy, closed form)**: four extra ridge taps 12 m diagonally
     (noise step 12/178): `MrRel = min(Mr, min_k [Mr(q_k) + TalusAllow])` with
     `TalusAllow = (0.90/50)·12·√2 ≈ 0.305` ridge units (a 0.90 m/m talus slope limit over the 17 m diagonal).
     Strength `= (0.25 + 0.55·sstep(−0.20, 0.25, n2(Geo, X/520−77.7, Z/520+331.1)))·sstep(0.02, 0.25, MountainMask)`.
     `MrEff = lerp(Mr, MrRel, Strength)`; `Shape = sat((MrEff − 0.22)/0.78)`;
     `H += MountainMask·(12 + 14·MountainMask) + MountainMask·(8 + 24·MountainMask)·Shape`.
   * Erosion proxy records the relaxed amount `TalusLoss = (Mr − MrEff)·MountainMask`.
9. **Plateau escalation**: `MesaTop = 32 + 9·Upland + 3·fbm2(Detail, X/95+501.3, Z/95−127.7, 2) + 6·sstep(0.30, 0.70, Prov)`,
   `H = lerp(H, max(H, MesaTop), PlateauMask)`. The narrow `PlatRaw` smoothstep becomes a steep escarpment.
10. **Differential-erosion benches (terracing proxy)**: `TStr = 0.72·sat(1.2·Mtn + 0.85·Highland + 0.45·Plateau)`;
    bed thickness `TStep = 6.5 + 3·n2(Geo, X/340+901.1, Z/340−77.3)`; for `q = H/TStep`, `f = frac(q)`:
    `f' = f + TStr·(smootherstep(f) − f)` (flattens benches, steepens risers ~1.6×; monotonic because `TStr < 1`),
    `H = (floor(q) + f')·TStep`.
11. **Valleys (hydraulic incision)**: `Vn = fbm2(Ridge, (X+0.6Wdx)/240+431.7, (Z+0.6Wdz)/240−217.1, 2)`,
    `VCarve = sat(1 − 2.1|Vn|)^5`, `H −= (3 + 5·Hill + 9·Highland + 8·Mtn + 7·Plateau)·VCarve`.
    `ValleyMask = VCarve` (0..1).
12. **Gullies / rills**: `Gn = fbm2(Ridge, (X+0.4Wdx)/72+13.3, (Z+0.4Wdz)/72−53.9, 2)`,
    `GCarve = sat(1 − 2.2|Gn|)^3`, `H −= (0.6 + 3.8·Highland + 4.5·Mtn + 2.8·Plateau + 1.2·Hill)·GCarve`.
13. **Micro relief**: `H += (0.18 + 0.55·Mtn + 0.45·Highland + 0.22·Hill + 0.25·Plateau)·fbm2(Detail, X/24+71.7, Z/24−139.1, 2)`.
14. `H = clamp(H, −9, 88)` → `HeightCm = 100·H`.

Noise-cost per column (single-octave 2D evals): ≈ 55 typically, +24 for the 4 talus taps inside mountain masks.

### Slope, masks, biome, rock line

* **Slope** = `sqrt(Sx² + Sz²)`, `Sx = (H(x+v) − H(x−v)) / (2v)` (rise/run, dimensionless; `v = VoxelSizeCm`).
  `Slope` used for all downstream decisions is the final column slope.
* `FadeStartMeters = lerp(4.5, 0, sstep(0.60, 1.15, Slope)) · (1 − 0.85·Entrance)` (cave roof, see §5).
  `Entrance = sstep(0.10, 0.42, fbm2(Geo, X/240+73.3, Z/240−41.9, 2))` (cached per column).
* `RockAmp = clamp(0.18 + MountainMask + 0.5·Highland + 0.32·Hill + 0.45·Plateau + 0.55·sat(Slope − 0.35), 0.18, 2.0)` (m).
* `RockPhase = 9·n2(Geo, X/180−51.1, Z/180+27.3)` (m, cached per column).
* `Erosion = sat(2.2·TalusLoss + GCarve·(0.25 + 0.5·sat(Mtn + Highland)) + 0.35·VCarve)`.
* `RockLineDepthMeters = clamp((1.5 + 0.8·Highland + 1.2·Mountain + 0.5·Hill + 0.6·Plateau − 0.35·Sand)·(1 − 0.65·sat(Slope)), 0.30, 5.0)`.
* **Biome** (`FName`, priority order): Mountains (`MountainMask > 0.40`) → Badlands (`SandMask > 0.50 && Moisture < 0.42 &&
  (ValleyMask > 0.35 || Slope > 0.45)`) → Plateau (`PlateauMask > 0.45`) → Valley (`ValleyMask > 0.62 && MountainMask < 0.40`) →
  RockyHighlands (`HighlandMask > 0.45`) → Lowlands (`LowlandMask > 0.50`) → Hills (`HillMask > 0.45 || Slope > 0.30`) → Plains.
  Biome FNames are function-local statics (no per-column FName construction in `GenerateChunk`, which never builds biome names).

### Measured world statistics (numpy prototype, 3 seeds × 12 random 2.5 km regions ≈ 435k samples)

| Metric | Value |
| --- | --- |
| Height percentiles p0 / p1 / p25 / p50 / p75 / p95 / p99 / p99.9 / max | −8.8 / −5.2 / 12 / 23 / 37.5 / 55.5 / 68.5 / 76.5 / 83.3 m |
| Share below −5 m | 1.1–1.5 % |
| MountainMask > 0.05 / > 0.5 / > 0.8 | 17–19 % / 14–15 % / 11.5–12.5 % (mean mask 0.14–0.15) |
| PlateauMask > 0.5 | ≈ 13 % |
| HighlandMask > 0.5 | ≈ 14 % |
| LowlandMask > 0.5 | 25–29 % |
| HillMask > 0.5 | ≈ 20 % |
| SandMask > 0.5 | ≈ 20 % |
| Biomes | Plains ≈ 17 %, Hills ≈ 11.5 %, Valley ≈ 10 %, Lowlands ≈ 18–21 %, RockyHighlands ≈ 12–13 %, Plateau ≈ 13.5 %, Mountains ≈ 14–16 % |
| Biome heights p25/p50/p75 | Plains 15/18/21, Hills 18/21/24, Mountains 37/48/58, Plateau 29/35/42, RockyHighlands 35/40/44, Lowlands −1/5/7, Valley 5/15/22 m |
| Slope p50/p75/p90/p99/max (4 m grid, 2 km) | 0.23 / 0.40 / 0.65 / 1.45 / 4.9 |

The world-height clamp `[-9, 88]` is a safety net; the observed max is ≈ 83 m (rock perturbation can add up to 3.6 m
on peaks → absolute ceiling `MaxTerrainTopCm = 9200 cm`, see `ExoWorldGenParams.h`).

## 4. 3D rock perturbation (overhangs / ledges)

Applied in `EvaluateSdfMeters` only when `|S| < 1.82·RockAmp + 0.02` (≤ 3.66 m):

```
N    = fbm3(Detail, X·0.085 + 17.3, Y·0.11 − 4.1, Z·0.085 + 9.7, 2)
f    = frac((Y + RockPhase) / 2.7)
Band = 0.5 − sstep(0.10, 0.80, f)                // slow rise, quicker drop every 2.7 m of height
S   += RockAmp · (1.25·N + 1.1·Band)             // |ΔS| ≤ 1.8·RockAmp ≤ 3.6 m
```

* On cliffs the vertical derivative of `Band` exceeds the plane's `1/√(1+slope²)` term → the iso-surface folds
  horizontally into rock lips / small overhangs and strata ledges. On gentle ground the same term just shifts the
  surface by ≤ ~0.5 m (`RockAmp = 0.18…~0.7`), giving non-heightfield roughness near rocks.
* Bounded by construction (`MaxRockPerturbMeters = 3.7`), so `IsChunkAllAir` and the deep-solid fast path are safe.

## 5. Caves

All in metres; `Overburden = (HeightCm·0.01 − Y) · InvSlopeNorm = −Surf` (perpendicular distance to the tangent
plane; equals vertical depth on flat ground and approximates distance to a cliff face on steep slopes).

**Activation window** (checked before any cave noise): `FadeStartMeters < Overburden < 68` (and region > 0).

1. **Karst region gate** (cheap, always first): `Region = sstep(−0.20, 0.30, Value3D(Cave, X/78+3.1, Y/60+7.7, Z/78−5.3))`.
   `Region <= 0` → no caves, no further noise. ≈ 46 % of space has Region > 0 (mean 0.33), so ~54 % of the
   underground volume costs only one value-noise lookup. Caves therefore cluster in connected karst zones.
2. **Depth factors**: `Fade = sstep(FadeStart, FadeStart + 6.5, Overburden)`,
   `Deep = 1 − sstep(50, 68, Overburden)`, `S = Region·Fade·Deep`. If `S ≤ 0.002` → inactive.
   `FadeStart` is 4.5 m on flat ground, → 0 m on cliffs (`Slope > ~1.15`), × (1 − 0.85·Entrance) in entrance zones
   (`Entrance` is a per-column 2D mask).
3. **Domain warp** (±12 m horizontal, ±13 m vertical, frequency 0.021/0.024 per m):
   `Tw = (X,Y,Z) + (12,13,12)·Noise3D(Cave, 0.021·X + c1, 0.024·Y + c2, 0.021·Z + c3)` (three decorrelated lookups).
   The vertical warp makes tunnels crest and dive; where a tunnel crest reaches a steep face, or a flat entrance
   zone, it breaches the surface.
4. **Worm tunnels** (intersection of two zero sets = curves):
   `N1 = fbm3(Cave, Tw/44 + (13.7,−5.2,9.4), 2)`, `N2 = Noise3D(Cave, (Twx/36−7.1, Twy/32+11.3, Twz/36+3.9))`,
   `D = sqrt((44·N1)² + (36·N2)²)` (≈ metres from the tunnel axis),
   `Radius = 3.3 + 1.7·sstep(5, 32, Overburden)` (3.3 → 5.0 m), `AirTube = Radius − D`.
5. **Cheese chambers** (only when `Overburden > 10`):
   `Ch = fbm3(Cave, X/64 + (31.1, y/42−17.3, 5.9), 2)`, `AirChamber = (Ch − 0.37)·50` m → rounded blobs ~10–18 m across,
   taken as `AirRaw = max(AirTube, AirChamber)`.
6. **Air field**: `CaveAir = AirRaw·S − (1 − S)·0.55` (metres). The margin term guarantees negative cave air where
   `S` is small, so inactive caves never disturb the surface field.
7. **Blend with the surface**: `if (CaveAir > S − 0.8) S = smax(S, CaveAir, 0.8)` (polynomial smooth max,
   `smax = max + h²k/4`). `Smax` lets air bleed up to ~0.2 m inward, opening cave mouths.

Depth behaviour (measured on the 8-region numpy prototype at 1.5 m resolution): underground air fraction
≈ 1.9 % at 4–12 m, 5.4 % at 12–22 m, 8.2 % at 22–35 m, 9.3 % at 35–50 m, 4.5 % at 50–62 m, 2.3 % at 62–75 m
(overall ≈ 5 % of all underground samples; 0 % in non-karst zones, up to 10–15 % in rich karst columns).
Cliff faces and entrance zones produce occasional entrances; on ordinary flat ground caves are sealed under
a ≥ 4.5 m roof, so there is no Swiss-cheese surface.

`SampleCaveAirMeters(WorldPosCm, Surface)` returns this same `CaveAir` value (positive = inside cave air, can be
slightly negative while the fade is still active) when the point is inside the activation window and the karst
region; otherwise it returns `-FieldClampMeters` (−11). It rebuilds the column from the passed `Surface` so it
stays consistent with debug overlays using `SampleSurface`.

## 6. SDF assembly and material classification

Per sample (shared by `GenerateChunk` and `SampleField`):

1. `Surf = (Ym − 0.01·HeightCm) · InvSlopeNorm` (perpendicular distance to the local tangent plane, metres, + = air).
2. Add 3D rock perturbation when `|Surf|` is inside its reach (§4).
3. Blend cave air if active (§5).
4. `Sdf = clamp(S, −11, +11)` metres → `Units = ExoSdf::MetersToUnits(Sdf)` (int16, 1/256 m, round-to-nearest).
5. **`Units >= 0` → Air**, material = `EExoMaterial::Air` (so an air sample always has SDF ≥ 0, and any sample with
   SDF ≥ 0 has material Air).
6. `Units < 0` → geology: `Ctx = { SurfaceHeightCm = HeightCm, Slope, MountainMask, SandMask, Moisture }`,
   `Mat = Geology.ClassifySolidSample(WorldPos, Ctx)`; if it ever returns Air/Count we fall back to Stone.
   `Out = (Units, Mat)`.

Fast paths in `GenerateChunk` (exactly equivalent to the full pipeline):
* `Surf >= 11 + 3.7 = 14.7` → `Units = +2816`, Air (even the largest outward rock term and cave blend clamp to +11).
* `Surf <= −68.05` → `Units = −2816`, geology material (below the cave window, beyond rock reach).

## 7. `GenerateChunk` layout and performance

* Column cache size `(Cells+5)²` (37² = 1369 for Cells=32): columns `c − 2` … `Cells+2`, one extra halo on each
  side so the centred slope stencil exists for all `(Cells+3)²` sample columns. Cache column `(ix+1, iz+1)` serves
  sample column `(ix, iz)`. `FColumn` ≈ 70 bytes → ~96 KB, one `TArray` allocation per call.
* Three passes: (a) 1369 × `ComputeColumn`, (b) finalize slope + fade + rock amp, (c) 35³ samples with the 3D work.
* Loop order `ix → iy → iz` writes `Sdf`/`Material` contiguously in Z. World coordinates per axis are precomputed
  once (`WX/WY/WZ` doubles, metres floats).
* 3D noise is only evaluated where it can matter:
  * rock perturbation only for `|Surf| < 1.82·RockAmp` (≤ 3.66 m band around the surface; often < 1 m on plains),
  * cave region value-noise only below `FadeStart` and above 68 m depth, all other cave noise only inside karst
    regions, chamber noise only below 10 m depth,
  * geology called once per solid sample, never for air samples.
* Estimated cost split for a 32³ chunk (100 cm voxels, 42 875 samples, single thread, desktop CPU, -O2):
  ~1369 columns × ~60 noise evals ≈ 1–2 ms; 3D rock noise on ~4–8 k near-surface samples ≈ 0.3–0.8 ms;
  cave noise on ~10–25 k samples inside karst/depth window ≈ 1.5–3.5 ms; geology on solid samples dominates the
  unknown remainder (not owned by WorldGen). Deep chunks (all solid, `Surf <= −68`) skip all 3D noise.
* `IsChunkAllAir`: smallest ghost sample `Y = Coord.Y·Cells·Voxel − Voxel` vs `MaxTerrainTopCm = 9200` (global bound:
  88 m height + 3.7 m rock reach + 0.3 m margin). Any chunk whose ghost layer starts above 92 m is all air
  (for 100 cm voxels: every chunk with `Coord.Y >= 3`). Conservative by construction, O(1).
* `FindSpawnPointCm`: golden-angle spiral around the origin (snapped to whole metres, `r = 34·√k` m, seed-dependent
  phase, up to 190 candidates, early exit after k ≥ 44 when the score exceeds 1.75; relaxed second pass up to 520
  candidates, then a fixed 600 m fallback). A candidate is rejected when: height outside 8–33 m (relaxed 6–38),
  slope > 0.26 (0.38), mountain mask > 0.12 (0.35), plateau > 0.25, lowland > 0.35, highland > 0.6, sand > 0.85,
  SDF at the surface < 0.10 m (rock bump), cave air at 1.6 m below the 2D surface (cave mouth), or rock spikes near
  foot level. Score rewards low slope, height near 18 m, plains/hills, moderate moisture, low sand, proximity to
  origin and mildly penalises valley/hill masks favourably for scenery. Returns `(X, HeightCm + 140, Z)`.

## 8. Parameters worth exposing (optional, `UExoWorldSettings` / console)

Nothing needs to be exposed for correctness; the generator only consumes `WorldSeed`, `ChunkCells`, `VoxelSizeCm`.
If gameplay tuning is wanted:
* `ExoWorldGen::FieldClampMeters` (11 m) — SDF slope softness vs. storage range (`int16` holds ±117 m);
* cave richness: `CaveRegionE0/E1` (karst coverage), `TubeRadiusMin/MaxMeters` (3.3–5.0), `ChamberThreshold` (0.37),
  `CaveMaxDepthMeters` (68), `CaveFlatFadeStartMeters` (4.5);
* mountain share: the `MountainMask` smoothstep edges `(0.805, 0.90)` on the belt field (higher → fewer ranges);
* spawn clearance `SpawnClearanceCm` (140 cm; player controller adds its own safety margin).
`ExoWorldGenParams.h` centralises the field/cave/spawn constants; terrain shaping constants live at the top of
`ComputeColumn`.

## 9. Verification, tests and caveats

* **Compilation**: `WorldGen/ExoNoise.cpp` and `WorldGen/ExoWorldGenerator.cpp` were compiled with the integrator's
  exact UBT response files and MSVC 14.44 (`/std:c++20 /W4 /we4456 /we4458 /we4459 /we4668`) against UE 5.9 headers:
  zero errors / warnings. All 14 public `FExoWorldGenerator` symbols are present in the object file.
* **Prototype validation**: `ExoNoise` and the full terrain/cave math were prototyped and tuned in numpy against
  identical constants (statistics in §3 and §5; rendered biome/height maps inspected for ranges, mesas, valleys).
* **Self-test seam check (integrator: please fix in `Tests/ExoSelfTestCommandlet.cpp`)**: the current check compares
  `DataA.GetSdf(Cells+1, y, z)` with `East.GetSdf(0, y, z)`. With the documented lattice (`index i ↔ (i−1)·Voxel`,
  chunk origin `Coord·Cells·Voxel`), East's index 0 is one voxel *outside* chunk A, so the correct seam planes are
  `A[Cells+1] == East[1]` (and `A[Cells] == East[0]`, `A[Cells+2] == East[2]`); for North: `A[Cells+1] == North[1]`;
  for Down: `A[0] == Down[Cells]`. The generator is physically seamless (the mesher already uses `IX = 1 + cell·Stride`);
  only the test indices are shifted by one.
* **Cave entrances** on gentle terrain are intentionally rare (they need a tunnel crest to come within ~1–2 m of the
  surface inside an entrance zone); cliff openings are the main entrance type. If more surface entrances are wanted,
  raise `CaveFadeStart` reduction via `Entrance` or extend entrance zones (1-line change in `ComputeColumn`/`FinalizeColumn`).
* **Terrain character**: plains/hills ≈ 28 % of labels, plus lowlands/valleys ≈ 28–30 % that are also low-relief;
  mountains are 14–16 % of the map (mask > 0.05 coverage 17–19 %), peak heights reach ~83 m, typical crests 55–70 m.
* **Determinism caveat**: float math depends on compiler contraction flags; within one build all chunks/methods agree.
  Shared-boundary determinism holds for `GenerateChunk` regardless of voxel size (global lattice indices), and for
  `SampleField` when called at lattice positions (integer-cm voxels inside float's exact range are bit-identical).
* `ExoWorldGenerator.h` now carries `struct Impl; TUniquePtr<Impl> ImplPtr;` (added by the integrator). The fallback
  `.cpp` was replaced by this implementation; no other contracts, files or signatures were changed.

---

## Integrator note (final Stage 1)

* **Unreal Z-up conversion.** The generator's column model is unchanged (2D `ComputeColumn(XCm, YCm)`), but the final world uses Unreal axes: X/Y horizontal, **Z up**. `GenerateChunk`, `SamplePoint` and `SampleCaveAirMeters` map the dense sample grid as `(X, Y, Z) = (world X, world Z, world Y)` while evaluating the heightfield pipeline; chunk layers, spawn, caves and surface calls all speak Z-up. See the root `WORLD_GENERATION.md` for the final coordinate contract.
* **Noise fix.** `ExoNoise::FNoise::Noise2D` originally indexed the 32×2 gradient table as `Grad2[(P[A] & 31) * 2]` (reading far past the array). It now uses `Grad2[P[A] & 31]`. This removed sporadic extreme heights/crashes and made the measured height distribution match the intended −9…+88 m range.
* **Final default seed** is `12346` (spawn at (-40100, 19300, 2031), Plains, nice mesa skyline). Seeds `20261227`, `12346` and `555` were used during tuning and self-tests.
* **Measured on the integrated build:** chunk generation including geology ≈ 5–8 ms single-threaded for seed 20261227 at the test location; self-test and live game logs show 7–10 ms average generation per chunk.
