# Ground and Volume (Stage 2.5) — green turf mask, terrain material layers, spawn scoring

Agent G workstream. One shared deterministic field decides where the ground is green; the mesher writes it
into UV1, the material blends a green turf layer and height-driven volume by it, vegetation density (Agent H)
reads the same values, and spawn selection prefers a lush flat meadow.

## Shared contract: `Source/ExoWorld/WorldGen/ExoTurfField.h`

`ExoTurf::Sample(WorldSeed, XCm, YCm, ZCm, SlopeTan, TopMaterial) -> {Green, Dry, Clump}` (pure, allocation-free,
worker-thread safe). `ExoTurf::SampleFromNormal(seed, X, Y, Z, Normal, Material)` derives `SlopeTan`.
Public API/semantics unchanged from the integrator's header.

- Only `EExoMaterial::Soil` and `EExoMaterial::Sand` can carry turf; every other material returns `Green = 0`.
- `Green`: large ~62 m pasture/bare-earth mosaic (`Fbm(S^0x3333, x/62, y/62, 3)` domain-warped by 70 m fBm),
  medium ~15 m ecotone and ~3.1 m fine border, `P = 0.5 + 0.62*(Macro-0.5) + 0.36*(Med-0.5) + 0.12*(Fine-0.5)`:
  - Soil: `Green = smoothstep(0.42, 0.60, P) * AltFade * SlopeFade`.
  - Sand: `smoothstep(0.62, 0.84, P) * AltFade * SlopeFade * 0.55` (sparse dry-grass oases only).
  - `AltFade = 1 - smoothstep(4200, 6200 cm Z)` (lowlands lush, high ground bare).
  - `SlopeFade = 1 - smoothstep(0.55, 1.05, SlopeTan)` (steep faces erode to bare dirt/rock).
- `Dry`: ~38 m fBm patches (`smoothstep(0.55, 0.86, DryNoise)`), forced to `>= 0.82` on sand (straw/dry tint).
- `Clump`: ~1.9 m value noise (grass clumping / per-plant variation, used by vegetation, not by the material).
- Deterministic in `(seed, position)` only: seams and neighbour chunks agree bit-for-bit.

### Data plumbing
- `FExoChunkData::WorldSeed` (`Voxel/ExoVoxelData.h`) is set by `FExoWorldGenerator::GenerateChunk`
  (`Out.WorldSeed = Seed`); default copy keeps it in snapshots/remesh jobs.
- `FExoMeshSection::UV1` (`Voxel/ExoMeshTypes.h`, reset in `Reset()`): every mesh vertex carries
  `UV1 = (Green, Dry)`, computed in `ExoChunkMesher::GetOrAddSectionVertex` from world position, vertex normal,
  vertex material and `Data.WorldSeed`. LOD>0 and the remesh path go through the same lambda; skirt vertices
  (`AddExtrudedVertex`) copy the source vertex's UV1, so cracks hide under a continuous turf edge.
- `UExoChunkMeshComponent::ApplyMesh` passes `Section.UV1` as the `UV1` argument of
  `CreateMeshSection_LinearColor` (UV2/UV3 empty; the PMC tolerates an empty/short UV1 array).

## M_ExoMaster (`Scripts/import_assets.py`, rebuilt idempotently)

Turf layer textures (resolved by `resolve_turf_textures()` in `Scripts/import_assets.py`, Stage 3):
- **Primary: PebblesStonePack "PBR Wet Stony Grassland Material Pack"** (user-owned, read-only at
  `Content/PebblesStonePack/Textures`, referenced in place - never re-imported):
  `T_Grass_4K_Albedo` -> `TurfBaseColorTex` (sRGB, TC_DEFAULT verified);
  `T_Grass_4K_Normal` -> `TurfNormalTex` (srgb=False, TC_NORMALMAP verified);
  `T_Grass_4K_Roughness` -> `TurfRoughnessTex`; `T_Grass_4K_AO` -> `TurfAOTex`.
  `T_Grass_4K_Displacement` exists but is not sampled (sample budget; base soil/sand height drives parallax).
- **Pack settings caveat**: the pack ships Roughness and AO with `sRGB = True` (wrong for data maps) and
  `blueprint_get_size` reports 32x32 before load. The script detects this via `_tex_settings_ok()` and creates
  corrected derived copies `/Game/Textures/turf/T_Grass_4K_R` and `..._AO` (srgb=False, TC_DEFAULT, 4096x4096,
  duplicated + reconfigured + saved idempotently each run). Pack source files are left untouched.
  Albedo/Normal are used directly from the pack (settings correct).
- **Fallback 1: Frostscape** `/Game/Frostscape/Textures/T_GroundGrass_{Basecolor,Normal,ORM}` (packed ORM:
  R=AO, G=Roughness) - only if any PebblesStonePack turf asset is missing; uses the single `TurfORMTex` sampler.
- **Fallback 2: ambientCG `Grass001`** (CC0 1.0 Universal, https://ambientcg.com/a/Grass001), imported to
  `/Game/Textures/turf/T_Turf_{BC,N,R,AO,D}` - only if PebblesStonePack and Frostscape are both missing;
  uses the same separate `TurfRoughnessTex` + `TurfAOTex` path as PebblesStonePack.
- Log line: `Turf source: PebblesStonePack T_Grass_4K (Albedo/Normal/Roughness/AO), user-owned pack`
  plus property summaries/derived-copy warnings per texture.

Per-material `HeightTex` now defaults to the material's existing `T_<Mat>_D` displacement map
(`/Game/Textures/<mat>/`), overridden on each `MI_*`.

### Stage 2.6 optimized + enriched graph

Five static switches (`StaticBoolParameter` nodes driving plain `StaticSwitch` nodes; values set per MI with
`MaterialEditingLibrary.set_material_instance_static_switch_parameter_value`):

| Switch | Meaning | soil/sand | stone | metals (iron, copper, gold, silver, cobalt) | ores (uranium, philonite) |
|---|---|---|---|---|---|
| `UseTurf` | planar turf BC/N + R/AO (or ORM) (+4 samples on Pebbles) | **1** | 0 | 0 | 0 |
| `UseBaseAO` | sample material AO map | 0 | 0 | 0 | 0 |
| `UseMetalTex` | sample metalness map | 0 | 0 | **1** | 0 (bias only) |
| `UseTriplanarBase` | 3-tap world-aligned base+height vs 1-tap planar top-projection | 0 (planar) | **1** | **1** | **1** |
| `UseHeight` | sample `HeightTex` for parallax + cavity/AO/roughness relief | **1** | **1** | 0 | 0 |

All holder materials now rely on vertex AO (`VC.R`) + height cavity (+ turf ORM AO on green ground) instead of
the AO texture; `AOTex`/`UseBaseAO` remains in the graph for optional use. Metals/ores skip height sampling
(no parallax/cavity) to stay inside budget; soil/sand/stone keep parallax + cavity.

Measured shader cost (synchronous master recompiles per profile, logged as `[compile] profile ...`):

| Profile | Stage 2.5 | Stage 2.6 | Stage 3 (Pebbles turf + wetness) |
|---|---|---|---|
| turf soil/sand | 458 PS, 27 pixel samples | 332 PS, 7 pixel samples | **351 PS, 8 pixel samples** (+3 VS samples) |
| stone | 458 PS, 27 | ~316 PS, 15 pixel samples | **346 PS, 12 pixel samples** (+3 VS samples) |
| metals | 458 PS, 27 | 300 PS, 15 pixel samples | **317 PS, 12 pixel samples** (+3 VS samples) |
| ores (uranium/philonite) | 458 PS, 27 | 293 PS, 12 pixel samples | **310 PS, 9 pixel samples** (+3 VS samples) |

Pixel samples now equal the literal texture fetches: soil/sand = 4 planar base/height (BC/N/R/H) + 4 planar
turf (BC/N/R/AO) = 8; stone = 4 triplanar layers (BC/N/R/H) x3 = 12; metals = 4 triplanar layers
(BC/N/R/M) x3 = 12; ores = 3 triplanar layers (BC/N/R) x3 = 9. Wetness (smoothstep + roughness floor + slight desaturation) adds ~8-11 PS and 0 samples.
The 3 "vertex samples" reported in every profile are the UV channel reads (UV0/UV1/UV2), not texture fetches.

Graph layers:
1. **Height / parallax (gated by `UseHeight`)** — `H0 = HeightTex(WorldPosition).R` sampled planar (soil/sand)
   or triplanar (stone); `TangentView = normalize(CameraVectorWS - N*dot(CameraVectorWS,N))`;
   `OffsetCm = clamp(H0*ParallaxDepthCm, 0, 16)`; `P = WorldPosition - TangentView*OffsetCm`. `H0 = 0.5`,
   `P = WorldPosition`, cavity off when `UseHeight = 0`.
2. **Base PBR layers** — `BaseColorTex`, `RoughnessTex`, `NormalTex`, optional `AOTex`, optional `MetallicTex`.
   Base sampling is planar top-projection `(P.x, P.y) / TileSize` (1 sample) when `UseTriplanarBase = 0`, or
   engine `WorldAlignedTexture` triplanar (3 samples) when 1. Normal uses `WorldAlignedTexture` (not
   `WorldAlignedNormal`) + contrast boost `normalize(lerp((0,0,1), N, NormalStrength))`.
3. **Height cavity / relief** — `CavFactor = lerp(1, lerp(CavityDark, CavityBright, H0), saturate(CavityStrength*HeightRelief))`
   multiplies base and turf albedo; roughness `+(0.5-H0)*HeightRoughnessVariation*HeightRelief`;
   AO `* lerp(1, lerp(0.6,1,H0), saturate(CavityStrength*HeightRelief))` (now multiplied into total AO, gated by `UseHeight`).
4. **Macro variation (no samples)** — smooth 2-sine world-space pattern `mac01` (~8 m wavelength) gives
   `MacroTint = lerp(1-MacroVariation, 1+MacroVariation, mac01)` on albedo and
   `(mac01-0.5)*MacroRoughnessVariation` on roughness to break large-surface uniformity.
5. **Green turf layer (gated by `UseTurf`, UV1)** — `TextureCoordinate(1)` -> R = GreenMask, G = DryMask;
   `GreenBlend = saturate(GreenMask*TurfBlendStrength)`, `DryBlend = saturate(DryMask*DryTintStrength)`.
   Planar samples at `TurfTileSize` (Pebbles/ambientCG path: BC, N, Roughness, AO = 4 one-sample fetches;
   Frostscape path: BC, N, ORM = 3 fetches).
   Albedo: saturation boost around luma (`TurfSaturation` multiplier, e.g. 1.22) -> `* TurfTint` ->
   `lerp(..., TurfDryColor, DryBlend)` -> `* CavFactor * MacroTint * vertex variation * vertex AO`.
   `BaseColor = lerp(BaseShaded, TurfShaded, GreenBlend)`.
   Normal: `normalize(lerp(BaseNormal, TurfNormal, GreenBlend))` then contrast boost (`NormalStrength`).
   Roughness: `lerp(BaseRoughWithHeight, TurfRough*TurfRoughnessScale + 0.10*DryBlend, GreenBlend)` -> `Saturate`.
   AO: `(BaseAOWithHeight) * lerp(1, TurfAO, GreenBlend)` -> `Saturate`.
   `Emissive` and `Metallic` chains unchanged. `UV1.x = 0` vertices (stone/ores/metals/dug faces) get
   `GreenBlend = 0`; with `UseTurf = 0` the whole turf branch (4 samples + math) is compiled out.
6. **Wetness from UV2 (Stage 3 hydrology, ALL materials, 0 extra samples) - glare-safe version** -
   `TextureCoordinate(2)` -> R = WetMask, G = Submersion01.
   `Wet = smoothstep(0.15, 0.85, saturate(WetMask * WetnessStrength))` (soft fringe curve: half-wet
   capillary ground around rivers/lakes is only lightly wet), `Sub = saturate(Submersion01)`.
   - BaseColor (after turf blend, applied to every MI):
     `* lerp(1, WetDarkening, Wet) * lerp(1, 0.80, Sub)` then slight `Desaturation` by `WetDesaturation * Wet`.
   - Roughness (after turf blend): `* lerp(1, WetRoughnessScale, Wet)` then hard floor
     `max(Roughness, max(WetMinRoughness, 0.04))`, clamped to 1.0. With `WetRoughnessScale = 0.85` and
     `WetMinRoughness = 0.45` the wet bank gets a soft sheen, never a mirror-like white sun blowout
     (the earlier 0.45 scale + 0.04 clamp caused the blown-out glare near the river).
   - No extra texture fetches; darkening + slight desaturation are the main wet cue, gloss is subtle.
   - Non-wet vertices (UV2 = 0, e.g. if the channel is absent) get factor 1.0, so the material is unchanged
     on dry terrain.

### Material parameters (master defaults; per-MI overrides in `MATERIALS`)

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `TurfBlendStrength` | scalar | 1.0 | multiplier on UV1.x; `UseTurf = turf_blend > 0` (soil/sand 1.0, others 0.0) |
| `TurfTileSize` | vector (cm) | 220 | world tile of the planar turf layer (soil 220, sand 240) |
| `TurfBaseColorTex` / `TurfNormalTex` / `TurfRoughnessTex` / `TurfAOTex` (or `TurfORMTex` on Frostscape) | texture | PebblesStonePack `T_Grass_4K_*` | turf maps (pack -> Frostscape -> ambientCG `T_Turf_*` fallback) |
| `TurfTint` | vector | (0.72, 1.02, 0.55) | lush-green multiplier; soil (0.70, 1.04, 0.52), sand (0.76, 1.00, 0.58) |
| `TurfDryColor` | vector | (0.40, 0.31, 0.15) | darker straw colour for dry turf (UV1.y); sand (0.48, 0.38, 0.19) |
| `DryTintStrength` | scalar | 0.45 | multiplier on UV1.y -> dry blend (lower = greener); soil 0.42, sand 0.58 |
| `TurfSaturation` | scalar | 1.20 | saturation multiplier around luma (1 = neutral); soil 1.22, sand 1.14 |
| `TurfRoughnessScale` | scalar | 0.95 | scales grass roughness for natural sun sheen; soil 0.94 |
| `WetDarkening` | scalar | 0.62 | BaseColor multiplier at wetness = 1 (lerp from 1.0) |
| `WetRoughnessScale` | scalar | 0.85 | modest Roughness multiplier at wetness = 1 (lerp from 1.0) |
| `WetMinRoughness` | scalar | 0.45 | hard Roughness floor after wetness (anti-glare); metals/ores 0.35 |
| `WetDesaturation` | scalar | 0.12 | slight Desaturation of wet albedo (fraction at wetness = 1) |
| `WetnessStrength` | scalar | 1.0 | scales UV2.x wet mask (soil/sand/stone 1.0, metals/ores 0.70) |
| `MacroVariation` | scalar | 0.16 | +/- albedo multiplier of macro pattern; soil 0.18, sand 0.14, stone 0.20, metals 0.08-0.12 |
| `MacroRoughnessVariation` | scalar | 0.10 | +/- roughness swing of macro pattern |
| `NormalStrength` | scalar | 1.18 | normal contrast around (0,0,1); soil 1.28, stone 1.38, sand 1.15, metals 1.05-1.20 |
| `ParallaxDepthCm` | scalar | 6.0 | parallax depth in cm, 0 disables; offset capped at 16 cm; 0 on metals/ores |
| `HeightRelief` | scalar | 1.0 | global relief scale (cavity, roughness, AO) |
| `CavityStrength` | scalar | 0.35 | blend of height cavity map into colour/roughness/AO; soil 0.42, sand 0.32, stone 0.62 |
| `CavityDark` / `CavityBright` | scalar | 0.60 / 1.08 | albedo multiplier at height 0 / 1 (less pale wash: dark 0.50-0.74, bright 1.05-1.16) |
| `HeightRoughnessVariation` | scalar | 0.10 | +/- roughness swing across height; stone 0.18, soil 0.14 |

Colour changes: Stage 3 uses the wet-stony grassland turf with a denser tile (220/240 cm), a slightly
lighter/greener `TurfTint` (0.72, 1.02, 0.55) and lower `DryTintStrength` (0.45) so green ground reads green
while sand/dry patches still turn straw; saturation ~1.2. Soil base tint is richer brown (0.52, 0.44, 0.34),
gain 0.88; sand gain 0.94; cavity dark/bright tightened to remove the pale wash.

Per-MI highlights: soil parallax 7 cm, cavity 0.42, relief 1.05; sand parallax 4 cm, cavity 0.32, tile 240;
stone triplanar, parallax 9 cm, relief 1.30, cavity 0.62, normal 1.38; metals triplanar, no height sampling,
normal 1.05-1.15, wetness 0.70; uranium/philonite triplanar, no height sampling, strong emissive unchanged,
wetness 0.70. Materials without a `D` map fall back to `UseHeight = 0` (no parallax/cavity).

## Spawn scoring (`WorldGen/ExoWorldGenerator.cpp`, `FindSpawnPoint`)

Hard filters from Stage 1 are unchanged (height 8..33 m, slope <= 0.26, no mountains/plateaus/lowland rim,
solid ground, no cave underneath, 3.5 m cardinal clearance). The score adds a **meadow term** and softens the
old hard pull to 18 m elevation:
- Sample `ExoTurf::Sample` at the candidate and four cardinal points 5 m away, using the surface material from
  `FExoGeologyModel::ClassifySolidSample` at ground - 30 cm and the column slope.
- `Meadow = GreenAvg * (1 - smoothstep(0.05, 0.24, slope)) * (1 - 0.75 * DryAvg)`.
- `Score += 3.0 * Meadow - 1.0 * DryAvg * GreenAvg`; elevation term changed from `-0.9*|Hm-18|` to
  `-0.35*|Hm-18|` so a bare dirt patch at 18 m no longer beats a lush pasture at 12-26 m.
- Pass 0 scans up to 240 candidates (34 m golden-angle spacing, ~520 m radius, distance penalty 0.0016/m);
  early-out threshold raised from 1.75 to 4.8 (includes the up to +3.0 meadow bonus) so a merely flat dry spot
  does not stop the search before a genuinely lush meadow candidate is seen. Still deterministic; clearance
  stays `SpawnClearanceCm = 140` cm above the column surface. A `LogExoGen` line reports position, score and
  turf green/dry values on every call.

## Limitations / notes

- Soil/sand (and their turf layer) use planar top-projection sampling: 1 sample per layer, but textures can
  stretch on near-vertical soil faces (green turf and flat meadows are unaffected; steep faces fade to bare
  dirt by `SlopeFade`). Stone/ores/metals keep triplanar sampling for cliffs.
- Parallax is a single height fetch at the unshifted position (no iterative POM), so silhouette/self-occlusion
  is approximate; depth is clamped to 16 cm. Grazing angles may show slight texture swimming.
- Metals/ores have no height parallax/cavity (simpler sampling to stay within budget); stone keeps it.
- No material AO texture is sampled by default (`UseBaseAO = 0`); AO comes from vertex AO, height cavity and
  turf AO. Stone cliffs lose the baked AO map detail; re-enable `use_base_ao` per material if needed
  (+3 triplanar samples, ~20 PS).
- Turf Displacement (`T_Grass_4K_Displacement`) is not sampled; parallax/cavity on soil/sand comes from the
  underlying soil height map. Wetness needs UV2 from Agent A5's mesher; until UV2 is populated the wet branch
  evaluates to factor 1 (no visual change, no errors). Wet values are tuned glare-safe (`WetDarkening` 0.62,
  `WetRoughnessScale` 0.85, `WetMinRoughness` 0.45, `WetDesaturation` 0.12, `WetnessStrength` 1.0;
  metals/ores strength 0.70, floor 0.35); if a hard sun glint still appears on wet ground, raise
  `WetMinRoughness` toward 0.55 or raise `WetRoughnessScale` toward 0.92 rather than touching hydrology.
- Normals use `WorldAlignedTexture` instead of `WorldAlignedNormal` (saves instructions); tangent-space normals
  are Lerp-blended and normalized, not RNM/UDN blended.
- Spawn greenery is only as good as the shared field for the given seed; sand deserts stay sparse by design.
- `MEL.get_statistics(mi)` immediately after `update_material_instance` can show stale shader numbers in the
  import log; rely on the `[compile] profile ...` lines (synchronous master recompiles per switch profile).
- Turf/terrain assets and rebuilt MIs appear in `Content/` only after `Scripts/import_assets.py` runs.

## How to re-run

1. Turf maps: PebblesStonePack `T_Grass_4K_*` textures are already in `Content/PebblesStonePack/Textures`
   (primary, read-only; rough/AO get derived linear copies `/Game/Textures/turf/T_Grass_4K_{R,AO}` on import).
   Frostscape `T_GroundGrass_*` is fallback 1; the CC0 ambientCG fallback is optional:
   `python Scripts/fetch_sourceart.py turf` (legacy Python 3.12).
2. C++ build (UBT Editor Win64 Development, see STAGE_2_5_PLAN.md) — mesher/UV1/spawn changes.
3. Import assets (after integrator GO, only when no other UE asset job is running):
   `Scripts\vegetation\run_ue_python.ps1 -Script Scripts\import_assets.py -LogName import_assets`;
   inspect `[compile] M_ExoMaster` / `compile errors` in `Saved\Logs\ExoWorld_import_assets.log`.
4. Self-test: `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`.
5. Visual check: default game spawn should show green turf with dense grass; stone/ores/metals should show
   stronger cavity/parallax without any green tint; sand oases should look straw-coloured.
