# Stage 2.5 — Green ground, dense grass, realistic trees, texture volume

Follow-up pass requested after Stage 2 (visual + logic improvements). Working notes and ownership.

## Requirements (from user)
1. Top layer of ground must be green (living turf), grass procedurally generated on the surface, from absent to very dense like in real life; blend grass and small shrubs; logic: green ground → lots of grass, brown dirt → little or no vegetation. Fab models/textures were requested: checked, see `STAGE_2_ASSET_SOURCES.md` (Fab/Quixel needs Epic account + Fab EULA, not downloadable here; stay CC0 with Poly Haven/ambientCG + procedural, document Fab candidates for manual import).
2. Trees: trunk must visibly chop on hits; falling must be realistic and settle into the ground (no root pop / snap at the end); crowns denser and more detailed, and much fuller at far distances (low LOD).
3. Textures need volume: terrain, trees, shrubs, grass — greener/turf blend, height/parallax/cavity, foliage subsurface/two-sided shading, per-instance variation.

## Shared contract
- `Source/ExoWorld/WorldGen/ExoTurfField.h` (new, integrator-owned):
  `ExoTurf::Sample(WorldSeed, Xcm, Ycm, Zcm, SlopeTan, TopMaterial)` → `{Green, Dry, Clump}`.
  - Mesher writes `UV1 = (Green, Dry)` per surface vertex; `M_ExoMaster` blends green turf layer by UV1.x and dry tint by UV1.y.
  - Vegetation generator multiplies grass/small-shrub density by the same `Green` (bare dirt → ~0).
- `FExoChunkData::WorldSeed` (new) carries the seed into background meshing/vegetation.
- `FExoMeshSection::UV1` (new) passed to `UProceduralMeshComponent::CreateMeshSection_LinearColor`.

## Workstreams / file ownership
| Agent | Scope | Owned files |
|---|---|---|
| G Ground+terrain volume | green UV1 mask, mesher/PMC UV1, turf textures, M_ExoMaster turf blend + height/parallax volume, spawn scoring prefers green meadow | WorldGen/ExoWorldGenerator.*, Voxel/ExoVoxelData.*, Voxel/ExoMeshTypes.h, Voxel/ExoChunkMesher.*, Voxel/ExoChunkMeshComponent.*, Scripts/fetch_sourceart.py, Scripts/import_assets.py, SourceArt/Textures/turf/, GROUND_AND_VOLUME.md |
| H Vegetation generation | green-driven grass/shrub density (absent→very dense), clumping, species mixing, runtime density 0..1, defaults, self-test veg section | Vegetation/ExoVegetationGenerator.cpp, ExoVegetationSpecies.cpp, ExoVegetationSubsystem.h/.cpp (except ComputeFelledRestTransform), Tests vegetation section |
| I Plant geometry | denser/refined tree crowns + much fuller tree low LOD, smaller natural root flare, light lush procedural grass clump meshes, regenerate glTFs (no UE import) | Scripts/vegetation/gen_vegetation_meshes.py, prepare_polyhaven_models.py, SourceArt/Vegetation/Generated/* |
| J Tree cutting + fall | visibly chopped trunk notches, continuous hinge-like fall that settles into the terrain (no root pop/snap), terrain-aware rest transform | Vegetation/ExoTreeActor.h/.cpp, `ComputeFelledRestTransform` in ExoVegetationSubsystem.cpp |
| K Vegetation materials + import | import new Generated meshes for grass/trees, volumetric foliage/grass/bark materials (two-sided foliage/subsurface, per-instance variation, bark detail), manifest, run import+verify | Scripts/vegetation/import_vegetation_assets.py, verify_vegetation_assets.py, Content/Meshes/Vegetation, Content/Materials/Vegetation, Content/Textures/Vegetation, Content/Vegetation/render_manifest.json |

Integrator: runs `Scripts/import_assets.py` (terrain materials) after K, rebuild, self-test, QA runs, docs (README/ARCHITECTURE/ROADMAP/STAGE_2_PERFORMANCE/STAGE_2_ASSET_SOURCES), final screenshots.

## Round 2 (after user feedback: flat far crowns, flat world, blurry image @40 FPS)
| Agent | Scope | Owned files |
|---|---|---|
| I Plant geometry | volumetric low-LOD tree puffs (3D card rosettes, outward normals, inner filler), 3D leaf rosettes in detailed crowns | gen_vegetation_meshes.py, SourceArt/Vegetation/Generated/* (marker `.gen_v3_ready`) |
| K Assets/materials | re-import v3 trees, enable Nanite on broadleaf trees (if feasible), foliage material polish | import_vegetation_assets.py, verify_vegetation_assets.py, Content/Meshes|Materials|Textures/Vegetation, render_manifest.json |
| G Terrain material | cut M_ExoMaster cost (27 samples → ~14–16 via static switches), richer/greener turf, macro variation, less pale | Scripts/import_assets.py, Content/Materials/M_ExoMaster + MI_*, GROUND_AND_VOLUME.md |
| M Rendering | crisp image (native 100% res, AA/TSR/sharpening, grain/bloom/vignette/fog), lighting depth (sun/sky/AO/VSM), perf 40→55-60+ FPS | Config/DefaultEngine.ini renderer/cvar sections, Rendering/ExoWorldEnvironment.*, RENDERING_QUALITY.md |
| J (ongoing) | notch look refinement (flush V-gash instead of pale bulge), darker/smaller butt cap | ExoTreeActor.*, ComputeFelledRestTransform |

## Serialization rules
- Only K runs UE asset import (`import_vegetation_assets.py`) during this pass; G prepares `import_assets.py` edits and waits for integrator signal to run it.
- Do not run `UnrealEditor.exe -game` / `UnrealEditor-Cmd` asset jobs while K's import is running; UBT link fails with LNK1104 while a UE process holds the DLL — retry after it exits.
- Build: `$env:UE_SDKS_ROOT='D:\BuildTools'; & 'D:\Epic Games\UE_5.9\Engine\Build\BatchFiles\Build.bat' ExoWorldEditor Win64 Development "-Project=C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReload`
- Self-test: `UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`
