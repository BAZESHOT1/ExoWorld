# ExoWorld — Grass & Shrubs / Instancing & Visual LOD

Owner: Agent 5 (Grass & Shrubs / Instancing & Visual LOD). Stage 2, UE 5.9, C++20.

| File | Role |
|---|---|
| `Source/ExoWorld/Vegetation/ExoVegetationRenderLibrary.cpp` | Implementation of `FExoVegetationRenderLibrary`: manifest loading, fallback naming, mesh lookup (header unchanged) |
| `Source/ExoWorld/Vegetation/ExoVegetationWorldActor.h` | Public API unchanged; private members added (`FLodDistances`, `FVisualComponent`, `FHandleRecord`, handle tables, helpers) |
| `Source/ExoWorld/Vegetation/ExoVegetationWorldActor.cpp` | Implementation of `AExoVegetationWorldActor`: lazy HISM components, handle table with swap-remove mirror, distance LOD/culling, stats |
| `GRASS_AND_SHRUBS.md` | This document |
| `Saved/Vegetation/render_manifest_sample.json` | Test fixture manifest (not shipped content; lives under `Saved/`, used through the `EXO_VEG_RENDER_MANIFEST` override) |

Nothing else was modified: no Character/World/Content/Scripts/Config edits, no other headers touched. The component is consumed by
`UVegetationSubsystem` (`ExoVegetationSubsystem.cpp`), which was read but not changed.

---

## 1. Architecture at a glance

```
background chunk job (deterministic)
  FExoVegetationGenerator::GenerateChunk -> FExoVegetationChunkData { Trees, Shrubs, Grass }
        |
game thread (UVegetationSubsystem)
  OnChunkReady -> BuildChunkVisuals: density filter (PassesDensityFilter)
      Transform = (yaw only, PosCm on terrain, uniform Scale)
        |
        v
AExoVegetationWorldActor (one actor at world origin, no tick, no replication)
  VisualComponents[]                     lazily created HISM components
    [0] HISM trees / species 0 / detail[0] / detailed  cull (0, DetailedEnd)
    [1] HISM trees / species 0 / detail[0] / low       cull (0.88*DetailedEnd, FarEnd)
    [2] HISM trees / species 0 / detail[1] / detailed  ...
    ... (only for keys that actually received an instance and whose mesh loaded)
        |
   HISM instance array (PerInstanceSMData)
        ^ mirrored 1:1 by
   FVisualComponent::IndexToHandle[i] = VisualHandle
        ^ indexed by
   Handles[VisualHandle] = { ComponentIndex, InstanceIndex, PlantId, Kind, bLow }
```

* There is **no actor per tree, shrub, grass clump or blade**. The whole world uses one `AExoVegetationWorldActor` with a small,
  fixed set of `UHierarchicalInstancedStaticMeshComponent`s (HISM).
* `AddTreeVisuals` / `AddShrubVisuals` / `AddGrassVisuals` add up to two instances per call: the detailed mesh and the low-LOD mesh.
  Both live in separate HISM components, so the engine can draw the detailed set only near the camera and the low set beyond it.
* Each added instance produces one opaque `uint64` **visual handle**. The subsystem stores handles per chunk/plant and calls
  `RemoveVisual` / `RemoveVisuals` on unload, tree felling, shrub removal, or density changes. `RemoveAllVisuals` clears everything.
* Everything in the actor and in the render library accessors runs on the **game thread**.

---

## 2. `FExoVegetationRenderLibrary` — manifest and mesh lookup

### 2.1 Loading

* `EnsureLoaded()` lazily reads `Content/Vegetation/render_manifest.json` (via `ExoVegetationAssets::RenderManifestRelativePath`)
  once per process. State lives in a function-local static cache in the `.cpp` (the header was not changed) guarded by an
  `FCriticalSection`; every public accessor (`EnsureLoaded`, `Reload`, `HasManifest`, `GetMeshEntry`, `GetMeshPath`,
  `GetGroundOffsetCm`) takes the lock, so reads are thread-safe. `Reload()` clears the cache and re-reads immediately.
* Parsing uses `FJsonSerializer` / `FJsonObject` (Json module, already in `ExoWorld.Build.cs`).
  Schema (version 1, see header): top-level objects `trees`, `shrubs`, `grass`, keyed by species key (`spruce`, `fir`, `pine`,
  `birch`, `oak`, `beech`, `shrub_low`, `shrub_thicket`, `shrub_tall`, `shrub_broad`, `grass_meadow`, `grass_tall`, `grass_dry`);
  each has `detailed: [ { "mesh": "/Game/...", "ground_offset_cm": number } ]` and `low: [ ... ]`.
  * Entry elements that are not objects, have no `"mesh"` string, or have an empty mesh are skipped with a warning; a malformed
    array element never invalidates the whole manifest.
  * `ground_offset_cm` defaults to `0` when absent or non-finite.
  * Species key and category come from the species registry (`FExoVegetationSpeciesRegistry::GetKey` / `GetKind`), not from the
    manifest.
  * Unknown extra top-level sections or keys for other categories are ignored.
  * A manifest with a `version` other than 1 is parsed best-effort with a warning, not rejected.
  * The file is considered invalid (→ fallback) when it cannot be read, is empty, is not valid JSON, or its root is not a JSON object.
* **Per-species fallback:** if the manifest is valid but a species has no object, or its `detailed` array yields zero usable entries,
  that species falls back to the naming convention. `HasManifest()` stays `true` (the manifest file was parsed).
  If `detailed` is present but `low` is missing/empty, detailed comes from the manifest and `GetMeshEntry(..., bLow=true)` returns
  the detailed entry (same mesh, same offset).
* Log lines (`LogExoWorld`):
  * `Vegetation render manifest loaded from '<path>': N species from manifest, M from fallback (D detailed + L low mesh entries).`
  * `Vegetation render manifest not found at '<path>'; using naming-convention fallback.`
  * `Vegetation render library uses naming-convention fallback under /Game/Meshes/Vegetation: D detailed + L low mesh entries for 13 species.`

### 2.2 Naming-convention fallback (no manifest / invalid manifest / species missing in manifest)

For species key `<key>` and kind prefix `SM_Tree_` / `SM_Shrub_` / `SM_Grass_` under `ExoVegetationAssets::MeshDir`
(`/Game/Meshes/Vegetation`), asset path = `<base>.<assetName>`:

| Entry | Asset name | Example (`spruce`) |
|---|---|---|
| detailed variant `i` (`0 .. VariantCount-1`, from `FExoVegetationSpeciesRegistry::VariantCount`: trees 3, shrubs 2, grass 2) | `SM_Tree_<key>_<i>` | `/Game/Meshes/Vegetation/SM_Tree_spruce_0.SM_Tree_spruce_0`, `..._1...`, `..._2...` |
| low (single entry) | `SM_Tree_<key>_lod` | `/Game/Meshes/Vegetation/SM_Tree_spruce_lod.SM_Tree_spruce_lod` |
| shrub detailed / low | `SM_Shrub_<key>_<i>` / `SM_Shrub_<key>_lod` | `/Game/Meshes/Vegetation/SM_Shrub_shrub_low_0.SM_Shrub_shrub_low_0`, `.../SM_Shrub_shrub_low_lod.SM_Shrub_shrub_low_lod` |
| grass detailed / low | `SM_Grass_<key>_<i>` / `SM_Grass_<key>_lod` | `/Game/Meshes/Vegetation/SM_Grass_grass_meadow_0.SM_Grass_grass_meadow_0`, `.../SM_Grass_grass_meadow_lod.SM_Grass_grass_meadow_lod` |

Fallback entries always have `GroundOffsetCm = 0`. The fallback returns paths **whether or not the asset exists**; the actor quietly
skips meshes that fail to load.

### 2.3 Query semantics

* `GetMeshEntry(Species, Variant, bLow)`:
  * detailed: `Detailed[min(Variant, Detailed.Num()-1)]` (variant clamped), empty entry if the array is empty.
  * low: if the `low` array is non-empty → `Low[min(Variant, Low.Num()-1)]` (so a single low entry means `low[0]` for every variant;
    manifests with per-variant low meshes also work); if `low` is empty → detailed entry as described above.
  * out-of-range species enum → empty entry (empty `MeshPath`, offset 0).
* `GetMeshPath` = `GetMeshEntry(...).MeshPath`; `GetGroundOffsetCm(MeshPath)` looks up the offset recorded for any manifest entry
  with that exact mesh path (fallback or unknown path → 0).
* `GetSpeciesKey(Species)` = `FExoVegetationSpeciesRegistry::GetKey(Species)` (empty for an out-of-range enum).
* `LoadMesh(MeshPath)` = `LoadObject<UStaticMesh>(nullptr, *MeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet)`; empty path → `nullptr`.
  It does not cache UObject pointers (the library cache never holds UObjects).
* **Testing hook:** the environment variable `EXO_VEG_RENDER_MANIFEST` (absolute path, or relative to the project directory)
  overrides the manifest location. It is only a test aid; shipping behavior uses `Content/Vegetation/render_manifest.json` unless the
  variable is set. `Saved/Vegetation/render_manifest_sample.json` is a ready fixture.

---

## 3. `AExoVegetationWorldActor` — components

### 3.1 Actor setup

Constructor: `PrimaryActorTick.bCanEverTick = false`, `bStartWithTickEnabled = false`, `bReplicates = false`,
`SetCanBeDamaged(false)`, `SetActorEnableCollision(false)`; scene root is a `USceneComponent` named `Root` (Movable, identity).
Spawned by `UVegetationSubsystem::EnsureWorldActor()` at the world origin with `AlwaysSpawn`. Not replicated: server and clients
rebuild identical visuals locally from deterministic chunk data.

`InitializeVisuals()` is a full reset: destroys all HISM components, clears handle tables and the resolution cache, forgets negative
mesh-cache entries, sets the initialized flag, calls `FExoVegetationRenderLibrary::EnsureLoaded()`, then probes the detailed variants
of all 13 species (quiet `LoadObject`, cached) and returns the number of species with at least one loadable detailed mesh.
It does not touch the LOD distances set through `SetLodDistances`. Previously returned handles become invalid (the monotonic handle
counter is **not** reset, so stale handles can never alias future instances).

### 3.2 Component keying and budget

One component per **(species, resolved manifest entry, detailed/low)**:

* "Resolved entry" is the canonical manifest array index after clamping/fallback (see `ResolveEntryIndex`). If the manifest gives a
  species fewer variants than the registry (e.g. 2 detailed entries but `VariantCount = 3`), variant 1 and 2 resolve to the same
  entry and **share one component**. If a species has no `low` entry, `GetMeshEntry(bLow=true)` returns the detailed mesh, which is a
  different lod key and therefore gets its own "low" component with the same mesh (needed so the far range still renders).
* `ComponentLookup`: `(Species << 16) | (EntryIndex << 1) | bLow` → index into `VisualComponents`.
* `ResolvedEntryCache`: `(Species << 16) | (Variant << 1) | bLow` → resolved entry index (`INDEX_NONE` = no mesh at all).
  Built lazily on the first request; at most 13 × (VariantCount × 2) entries.
* Components are created lazily in `EnsureComponent` on the first `Add*` that maps to them, and only if `LoadObject` finds the mesh.
  Failed mesh paths are remembered in `FailedMeshPaths`, so a missing asset costs one load attempt and later adds are cheap no-ops
  (no handle, no crash, verbose log line).

Component budget (HISM components, world-wide):

| Category | Species | Detailed entries | Low entries (typical manifest) | Components |
|---|---|---|---|---|
| Trees | 6 | up to 3 per species | 1 per species | 6 × 4 = 24 |
| Shrubs | 4 | up to 2 per species | 1 per species | 4 × 3 = 12 |
| Grass | 3 | up to 2 per species | 1 per species | 3 × 3 = 9 |
| **Total** | 13 | | | **45 typical** (theoretical worst with per-variant low arrays: 6×6 + 4×4 + 3×4 = 64; fewer if entries are shared or meshes missing) |

### 3.3 Component configuration (all set in `EnsureComponent`)

| Setting | Trees / shrubs | Grass |
|---|---|---|
| Class | `UHierarchicalInstancedStaticMeshComponent`, owned by the actor (`NewObject` outer = actor, `RF_Transient`) | same |
| Mobility / attachment | Movable, attached to `Root` via `SetupAttachment`, then `AddInstanceComponent` + `AddOwnedComponent` + `RegisterComponent()` | same |
| Mesh | `SetStaticMesh(mesh)` from the manifest entry — the asset carries the wind material (no per-component MID/overrides) | same |
| Collision | `SetCollisionEnabled(NoCollision)`, `bDisableCollision = true` (ISM `ShouldCreatePhysicsState` returns false → **no physics bodies, ever**) | same |
| Overlaps / navigation / decals / occluder | all off (`SetGenerateOverlapEvents(false)`, `SetCanEverAffectNavigation(false)`, `SetReceivesDecals(false)`, `bUseAsOccluder = false`) | same |
| Shadows | `SetCastShadow(true)`, `bCastDynamicShadow = true` | off (`false`) |
| Lumen distance field | `bAffectDistanceFieldLighting = true` | off (`false`) |
| Ray tracing | `bVisibleInRayTracing = true` | off (`false`) |
| Engine foliage density scaling | `bEnableDensityScaling = false` (thinning is ours; the engine must not hide instances behind the handle mirror) | same |
| `bAutoRebuildTreeOnInstanceChanges` | engine default `true` (HISM schedules its own async cluster rebuild) | same |

`RegisterComponent()` returns `void` in UE 5.9 (not `bool`); the code checks `IsRegistered()` afterwards and destroys the component
if registration failed. `ShowFlags`, lighting channels, etc. stay at engine defaults.

---

## 4. Instances, transforms and `ground_offset_cm`

`AddTreeVisuals(PlantId, Species, Variant, BaseTransform, OutVisualHandles)` → `AddVisualPair`:

1. Lazy `InitializeVisuals()` if the actor was never initialized (defensive; the subsystem calls it explicitly).
2. Reject a species whose registry kind does not match the called method (warning, no handles).
3. `AddInstanceInternal(..., bLow=false)` then `AddInstanceInternal(..., bLow=true)`; every non-zero handle is **appended** to
   `OutVisualHandles`. The array is never cleared: the subsystem accumulates all handles of a chunk, and uses a local array reset per
   plant. Per call the order is detailed first, low second (either may be absent).
4. `LastAddMs` = wall time of the whole call in milliseconds (`FPlatformTime::Seconds()` delta × 1000).

Instance transform:

```cpp
InstanceLocation  = BaseTransform.GetLocation() + FVector(0, 0, GroundOffsetCm); // world Z correction, cm
InstanceRotation  = BaseTransform.GetRotation();
InstanceScale     = BaseTransform.GetScale3D();
HISM->AddInstance(FTransform(InstanceRotation, InstanceLocation, InstanceScale), /*bWorldSpace*/ true);
```

* `BaseTransform` comes from the subsystem: yaw-only rotation, position of the plant base on the terrain, uniform plant scale.
  Rotation and scale are passed through untouched; the actor only adds the manifest `ground_offset_cm` to Z.
  (A non-uniform scale or pitch/roll would also pass through, but the subsystem does not generate them.)
* `bWorldSpace = true`: HISM converts against the component transform. The actor and its root sit at the world origin, so local and
  world values coincide, and the call remains correct if the actor is ever moved.
* Missing mesh (detailed, low, or both) → that instance is simply not added. A plant with only one valid mesh yields one handle.
* Grass `ColorVariation` and wind parameters are **not** per-instance inputs; the meshes/materials derive variation from
  `PerInstanceRandom` and the shared MPC (see §7).

---

## 5. Visual handle table and swap-remove mirror

```cpp
TArray<FVisualComponent> VisualComponents;   // ComponentIndex indexes this
struct FVisualComponent {
    TObjectPtr<UHierarchicalInstancedStaticMeshComponent> Component;
    EVegetationKind Kind;      // Tree / Shrub / Grass (registry kind)
    uint8 bLow;                // 1 = low-LOD component
    TArray<uint64> IndexToHandle; // [i] = handle of HISM instance i, 0 = dead slot
};
struct FHandleRecord { int32 ComponentIndex; int32 InstanceIndex; uint64 PlantId; EVegetationKind Kind; uint8 bLow; };
TMap<uint64, FHandleRecord> Handles;
uint64 NextHandle = 1;         // monotonic, never reset while the actor exists
```

### 5.1 Add

`AddInstanceInternal`:

1. `EnsureComponent(Species, Variant, bLow, OutGroundOffsetCm)` → component index (creates the component on demand).
2. Build the instance transform, call `Comp->AddInstance(Transform, /*bWorldSpace*/ true)`.
3. `AddInstance` appends to `PerInstanceSMData` and returns the new index, which must equal `IndexToHandle.Num()` (checked; on
   mismatch the instance is removed again and a warning is logged).
4. `Handle = NextHandle++`; `Handles.Add(Handle)` with `{ComponentIndex, InstanceIndex, PlantId, Kind, bLow}`;
   `Record.IndexToHandle.Add(Handle)`.

No linear search: `ResolvedEntryCache`, `ComponentLookup`, `Handles` and the array append are all O(1) average.

### 5.2 Remove (the important part)

Verified in the UE 5.9 engine source (`D:\Epic Games\UE_5.9\Engine\Source\Runtime\Engine\Private`):

* `UHierarchicalInstancedStaticMeshComponent::RemoveInstance(int32)` (`HierarchicalInstancedStaticMesh.cpp:2148`) calls
  `RemoveInstancesInternal`, which calls
  `UInstancedStaticMeshComponent::RemoveInstanceInternal(InstanceIndex, /*InstanceAlreadyRemoved*/ false, /*bForceRemoveAtSwap*/ true)`
  (`InstancedStaticMesh.cpp:3673`).
* With `bUseRemoveAtSwap == true` (forced for HISM) that function does
  `PerInstanceSMData.RemoveAtSwap(InstanceIndex, EAllowShrinking::No)` and the same for `PerInstanceSMCustomData`
  (`InstancedStaticMesh.cpp:3714-3718`), and `InstanceReorderTable.RemoveAtSwap(InstanceIndex)`.
* So **HISM `RemoveInstance` always swap-removes**: the last entry (`num - 1`) is moved into `InstanceIndex` and the array shrinks
  by one. `RemoveInstances` on HISM likewise forces swap-remove and pre-sorts indices descending.
* `AddInstance` is an append (`InstancedStaticMesh.cpp:3294`), `GetInstanceCount()` returns `PerInstanceSMData.Num()`,
  `ClearInstances()` empties `PerInstanceSMData`, `PerInstanceSMCustomData`, `InstanceReorderTable` and resets the HISM cluster tree
  (`HierarchicalInstancedStaticMesh.cpp:2407`, `InstancedStaticMesh.cpp:4467`), so the next `AddInstance` returns index 0.

`RemoveVisual(VisualHandle)` mirrors that exactly:

```
Found = Handles.Find(Handle)            -> not found: return (unknown / already removed / pre-reset)
copy ComponentIndex, InstanceIndex
validate component + index (< IndexToHandle.Num())
if (!Comp->RemoveInstance(InstanceIndex))      // engine refused: log warning, zero the slot, drop handle
Handles.Remove(Handle)
LastIndex = CountBefore - 1
if (InstanceIndex != LastIndex):
    MovedHandle = IndexToHandle[LastIndex]
    IndexToHandle[InstanceIndex] = MovedHandle
    Handles[MovedHandle].InstanceIndex = InstanceIndex      // patch the moved handle
IndexToHandle.Pop(EAllowShrinking::No)                          // keep capacity (chunk load/unload churn)
```

Consequences:

* Removal order is arbitrary; handles remain valid until removed. Removing the last instance is a plain pop.
* `RemoveVisuals(Handles)` loops `RemoveVisual` (unknown/duplicate handles are ignored), which makes it safe to call with stale or
  partially overlapping arrays (e.g. the subsystem's per-tree handle lists and the grass handle list).
* `RemoveAllVisuals()` calls `ClearInstances()` on every component and resets `IndexToHandle` and `Handles`; components stay
  registered and are reused by later adds. `NextHandle` keeps running.
* Lifecycle: `UVegetationSubsystem::ShutdownWorld()` calls `RemoveAllVisuals()` then `Destroy()` on the actor; components are owned
  by the actor and destroyed with it.
* **Risk / guard:** the mirror depends on the engine's forced swap-remove behaviour. `GetVisualStats()` compares
  `Comp->GetInstanceCount()` with `IndexToHandle.Num()` for every component and logs a one-shot
  `Error: handle mirror desync (HISM has X instances, table has Y)` if a future engine version changes index behaviour. If that
  ever fires, `RemoveVisual` must be adapted (or switched to `RemoveInstances` with descending indices plus the same mirror update).
  Dead slots (`0`) are only produced by the "engine refused removal" path and are skipped by stats and swap logic.

---

## 6. Distance LOD and culling

`SetLodDistances(TreeDetailedCm, TreeFarCm, ShrubDetailedCm, ShrubFarCm, GrassDetailedCm, GrassFarCm)` stores the thresholds
(sanitised to `1 .. 4,999,999` cm with `Far >= Detailed + 1`, so a `0`/negative input degrades to a 1 cm detailed range = effectively
off) and re-applies them to all existing components. New components get the current values in `EnsureComponent`.

Defaults in the actor header (used until the subsystem calls `SetLodDistances`):

| Category | Detailed end | Far (low end) | Low start (`round(0.88 × Detailed end)`) |
|---|---|---|---|
| Trees | 9500 cm (95 m) | 22000 cm | 8360 cm |
| Shrubs | 5500 cm | 14000 cm | 4840 cm |
| Grass | 3200 cm | 9500 cm | 2816 cm |

Current integration (`UVegetationSubsystem::EnsureWorldActor`) overrides them per quality preset:

| Quality | Trees detailed / far | Shrubs detailed / far | Grass detailed / far |
|---|---|---|---|
| Low | 6500 / 16000 | 3500 / 9000 | 1800 / 5500 |
| Medium | 8000 / 19000 | 4500 / 11500 | 2500 / 7500 |
| High | 9500 / 22500 | 5500 / 14500 | 3200 / 9500 |
| Ultra | 11000 / 28000 | 6500 / 17000 | 4200 / 12000 |

Applied through `UInstancedStaticMeshComponent::SetCullDistances(Start, End)`:

* **Detailed component:** `SetCullDistances(0, round(DetailedEnd))` — drawn from the camera, culled at `DetailedEnd`.
* **Low component:** `SetCullDistances(round(0.88 × DetailedEnd), round(FarEnd))` — starts while the detailed mesh is still visible
  and lives out to the far distance.

UE 5.9 behaviour worth knowing (engine source: `InstancedStaticMesh.cpp`, `HierarchicalInstancedStaticMesh.cpp`, shaders):

* `SetCullDistances` writes `InstanceStartCullDistance` / `InstanceEndCullDistance` and forwards to the scene proxy
  (`UpdateInstanceCullDistance`). HISM culls instances beyond `EndCullDistance` (scaled by the scalability `ViewDistanceScale`,
  optionally capped by `foliage.MaxEndCullDistance`, default 0 = off; `foliage.MinimumScreenSize` also applies).
* The per-instance cull fade (`InstancingFadeOutParams` = `(Start, 1/(End-Start))`, `LocalVertexFactory.ush:714`) is computed as
  `1 - saturate((distance - Start) / (End - Start))` and is exposed to materials as **PerInstanceFadeAmount**. It only has a visual
  effect if the material actually uses that node (or dithered LOD transitions). With `Start = 0` on the detailed components the
  formula degenerates to `1 - distance/DetailedEnd`, which is why **material authors should use PerInstanceFadeAmount only for the
  low-LOD materials** (or not at all); the detailed material should just hard-cull at `DetailedEnd` (masked/clipped materials).
* **Dithered LOD transition:** UE 5.9 has no `bDitheredLODTransition` / `SetDitheredLODTransition` on `UPrimitiveComponent` or
  `UInstancedStaticMeshComponent` anymore (the old flag is gone; only `SupportsDitheredLODTransitions()` driven by material
  settings remains, used by the HISM scene proxy for mesh-LOD blending). Therefore no component flag is set here; smooth
  cross-fade between our detailed and low components depends on the materials (Dithered LOD Transition material flag and/or
  PerInstanceFadeAmount). With plain opaque materials the hand-over is: low is already drawn from `0.88 × DetailedEnd`, detailed
  hard-culls at `DetailedEnd`; if both draw the same mesh (species without a low mesh) the overlap band shows both (same geometry,
  no visual artefact unless WPO phases differ).
* Static mesh internal LODs (if a mesh has several) are still selected per instance by the HISM cluster tree/screen size as usual.
* Engine foliage density scaling is disabled per component (`bEnableDensityScaling = false`), so `foliage.DensityScale` does not
  remove instances behind our back.

---

## 7. Density, quality and wind

**Density / quality (handled outside this actor, by design):**

1. *Generation time:* `FExoVegetationGenParams` (`TreeDensity`, `ShrubDensity`, `GrassDensity`, filled by
   `UVegetationSubsystem::GetGenerationParams()` from the quality preset) scales spawn counts in the background chunk job; IDs
   stay stable because they are cell hashes.
2. *Runtime thinning:* `UVegetationSubsystem::SetDensityScales(tree, shrub, grass)` (0..2) feeds `PassesDensityFilter` — a
   deterministic hash of the plant ID compared against the scale — and calls `RefreshAllChunkVisuals()`, which clears chunk
   handles and re-adds only the surviving plants. The actor sees only adds/removes; it never thins on its own.
3. *Distance LOD:* `SetLodDistances` (quality preset, §6) decides how far each category is drawn and where the low mesh takes over.

**Wind (handled by materials + `UExoWindSubsystem`, Agent 3):**

* The HISM components only call `SetStaticMesh`; they do not override materials and do not create dynamic material instances. The
  wind animation lives in the mesh materials (`WPO`) which read the shared `MPC_ExoWind` collection
  (`/Game/Vegetation/MPC_ExoWind.MPC_ExoWind`) every frame.
* `UExoWindSubsystem::Tick` computes the deterministic wind state and writes the MPC parameters from
  `ExoVegetationAssets` (`WindDir`, `WindStrength`, `Gust`, `WindTime`, `PlayerPos`, `PlayerPushRadius`, `PlayerPushStrength`).
  All instances (grass, shrubs, trees, detailed and low) share those values; per-instance phase/flutter comes from the vertex
  shader using `PerInstanceRandom` / vertex masks, so there is zero per-instance CPU cost in the actor.
* Because wind is purely material-side, grass bends identically in both LODs as long as both meshes carry the wind material.

---

## 8. Stats, timing and logs

`GetVisualStats()` iterates `VisualComponents` (at most ~45 entries) and counts handle-table slots:

| Field | Meaning |
|---|---|
| `TreeDetailedInstances`, `TreeLowInstances`, `ShrubDetailedInstances`, `ShrubLowInstances`, `GrassDetailedInstances`, `GrassLowInstances` | live instances per category and LOD |
| `TotalInstances` | sum of all of the above (a plant with both meshes counts 2) |
| `ActiveComponents` | components with at least one live instance |
| `PhysicalBodies` | always 0 (`bDisableCollision` + NoCollision) |

`UVegetationSubsystem::GetStats()` copies `ActiveComponents` → `FExoVegetationStats::HismComponents` and `TotalInstances` →
`VisualInstances` for the HUD/debug output. `GetLastAddMilliseconds()` returns the duration of the last `Add*Visuals` call (pair of
adds + bookkeeping + engine `AddInstance` calls; on the very first call for a key it also includes mesh load and component creation).

Log lines (`LogExoWorld`):

* `AExoVegetationWorldActor: visuals initialized at <actor> | manifest=yes|no (naming-convention fallback) | N/13 species with a loadable detailed mesh | lod cm: ...`
* `Vegetation world actor ready: N species with visual meshes (manifest loaded|missing, using conventions).` (subsystem)
* `AExoVegetationWorldActor: ...` warnings for wrong-category adds, registration failure, handle/instance mismatches, mirror desync
  (error); verbose for missing meshes.

---

## 9. Performance characteristics

* **No per-instance actors or components.** Fixed component set ≤ 45 (typical manifest) / ≤ 64 (worst case); each component is one
  draw for the visible instance range and one cluster-tree traversal, so the CPU draw-call cost does not grow with plant count.
* **Add:** O(1) average per instance (hash lookups + array append). First add per (species, entry, lod) additionally does one quiet
  `LoadObject` (or hits the negative cache) + component creation; resolution of the manifest entry is cached per (species, variant,
  lod). The manifest JSON is parsed once per process.
* **Remove:** O(1) average per handle (`Handles` hash + HISM swap-remove + two array ops). `RemoveVisuals` is a simple loop; a chunk
  unload with k instances costs k engine calls. Engine-side, every add/remove marks the render state dirty and requests an async HISM
  cluster rebuild; HISM coalesces this into at most one in-flight async build per component (further changes set a concurrent-change
  flag and trigger a rebuild when the current one finishes), so loading a chunk with hundreds of grass instances does not rebuild
  the cluster tree hundreds of times.
* **`ClearInstances` (RemoveAllVisuals / reinit):** O(components) engine calls.
* **`GetVisualStats`:** O(components + instance slots) — the only non-constant-time operation; called from stats/HUD queries, not
  from the add/remove hot path.
* **Memory per live instance:** 8 bytes in `IndexToHandle` + one `TMap` node for `Handles` (key + record ≈ 40-56 bytes with hash
  overhead) + engine `PerInstanceSMData` (transform matrix etc.) for each of the up-to-two LOD instances. Low LODs hold the same
  number of instances as detailed (full copy of transforms), which is the price of engine-side distance switching without
  per-instance visibility logic.
* **Rendering:** grass casts no shadows, does not light Lumen distance fields and is excluded from ray tracing; trees/shrubs cast
  shadows and contribute to distance-field lighting. Cull distances keep distant instances out of the per-view instance lists.
* **Dedicated server:** the actor and handle tables exist on the server too (the subsystem adds visuals on the authoritative
  world); without a rendering scene HISM does no GPU work. Bookkeeping stays small (one actor, hash tables).

---

## 10. Limitations and caveats

1. **HISM swap-remove dependency.** The handle mirror relies on `RemoveInstance` forcing remove-at-swap in UE 5.9 (verified in
   engine source, §5.2). Guarded by the diagnostic check in `GetVisualStats()`; see §5.2 for the fix if a future engine changes it.
2. **No per-instance collision or physics.** Standing trees/shrubs are visual only; axe targeting, durability and blocking are
   gameplay logic in `UVegetationSubsystem` / Character, felled trees become `AExoTreeActor` with real collision. Grass has no
   collision at all and is never an axe target. `PhysicalBodies` is always 0.
3. **No per-instance custom data.** `ColorVariation` (grass) and per-plant wind weight are not uploaded to HISM
   (`PerInstanceSMCustomData` is unused). Variation comes from `PerInstanceRandom` and materials. Adding custom data later means
   keeping `PerInstanceSMCustomData` in sync with swap-remove as well (the engine swaps it alongside `PerInstanceSMData`).
4. **Ground offset is Z-only.** `ground_offset_cm` shifts along world Z; there is no slope-normal alignment or XY offset.
   Rotation/scale are whatever the subsystem passes (yaw + uniform scale today).
5. **Cross-fade is material-dependent.** No dithered-LOD flag exists on the component in UE 5.9; smooth transitions require
   dithered/fade-aware materials. Detailed components use `StartCullDistance = 0`, so `PerInstanceFadeAmount` on detailed materials
   would fade them over the whole range — use that node only on low-LOD materials. Without it the switch is a hard cut at
   `DetailedEnd` (with low already visible from 88 % of the detailed range).
6. **Duplicated instances for detailed + low.** Every plant with both meshes creates two HISM instances (two handles). The stats
   count both; `VisualInstances` is therefore roughly `2 × plant count` until far-culled. `GetLastAddMilliseconds` reflects the
   pair-add cost.
7. **Manifest changes at runtime are not automatic.** `InitializeVisuals()` caches mesh resolution and negative lookups. After
   editing/re-importing assets call `FExoVegetationRenderLibrary::Reload()` and rebuild visuals (re-init the actor / refresh chunk
   visuals). Meshes are looked up by path; the actor never hot-reloads them.
8. **Per-handle removal loop.** Bulk unload of a large grass chunk calls `RemoveInstance` per handle (O(k) engine calls). If
   profiling ever shows this hot, it can be batched per component with `RemoveInstances` on descending indices (which also forces
   swap-remove in HISM) plus a single mirror pass.
9. **Single actor / no spatial origin shifting.** All instances are stored relative to the actor at the world origin. Fine for the
   current world size; origins far beyond ~10 km from (0,0,0) would lose float precision in instance matrices (standard UE world
   coordinates limitation).
10. **Game thread only.** Add/Remove/Stats/LoadMesh are not thread-safe against each other and must not be called from the chunk
    generation threads. `FExoVegetationRenderLibrary` accessors themselves are lock-protected for reads.
11. **No saved state in the actor.** It is a pure view rebuilt from chunk data; game saves never serialize it, and it does not
    exist in editor-built maps (spawned at runtime).

---

## 11. API summary

* `FExoVegetationRenderLibrary` — **no header change**; all signatures as given. Behavior added beyond the one-line comments:
  canonical entry-index sharing is done by the actor, per-species fallback, `EXO_VEG_RENDER_MANIFEST` test override,
  warning logs for malformed entries.
* `AExoVegetationWorldActor` — **public section unchanged**. Private additions in `ExoVegetationWorldActor.h`:
  `FLodDistances`, `FVisualComponent`, `FHandleRecord`, `AddVisualPair`, `AddInstanceInternal`, `EnsureComponent`,
  `ResolveEntryIndex`, `LoadMeshCached`, `ApplyCullDistances`, `DestroyAllComponents`, and members `VisualComponents`,
  `ComponentLookup`, `Handles`, `ResolvedEntryCache`, `FailedMeshPaths`, `Lods`, `NextHandle`, `bVisualsInitialized`,
  `NumSpeciesWithDetailedMesh`, `bWarnedMirrorDesync` (kept `Stats`, `LastAddMs`).
* No `UFUNCTION`/`UPROPERTY` were added or renamed; `ExoVegetationWorldActor.generated.h` only reflects the existing public API.
* No new module dependencies (Json was already present) and no new log categories.

---

## 12. Verification

### 12.1 Build status at hand-off

* `Scripts/build.ps1 -Target Editor` → **Result: Succeeded** (UHT, compile, link of `UnrealEditor-ExoWorld.dll`).
* `Scripts/build.ps1 -Target Game` → **Result: Succeeded** (both `ExoVegetationRenderLibrary.cpp` and `ExoVegetationWorldActor.cpp`
  compiled, `Binaries/Win64/ExoWorld.exe` linked). No editor-only code is used.
* Headless `-run=ExoSelfTest` loads the module and runs (at hand-off: 57 checks, 1 failure — a generator chunk-ownership check
  owned by Agent 1/8, unrelated to these files; visual/actor checks were not yet present in the self-test when this was written).
* The checks in §12.2–12.4 are the acceptance steps for Integration & QA: no real meshes/manifest existed in `Content/` at
  hand-off, so live rendering, the sample-manifest path and the swap-remove actor scenario still have to be exercised in-engine
  once the asset pipeline (Agent 6) has produced `Content/Vegetation/render_manifest.json` and meshes.

### 12.2 Library checks (no assets needed)

With no `Content/Vegetation/render_manifest.json` (fallback active):

| Call | Expected |
|---|---|
| `HasManifest()` | `false` |
| `GetMeshEntry(Spruce, 0, false).MeshPath` | `/Game/Meshes/Vegetation/SM_Tree_spruce_0.SM_Tree_spruce_0` |
| `GetMeshEntry(Spruce, 7, false).MeshPath` | `/Game/Meshes/Vegetation/SM_Tree_spruce_2.SM_Tree_spruce_2` (clamped to variant 2) |
| `GetMeshEntry(Spruce, 1, true).MeshPath` | `/Game/Meshes/Vegetation/SM_Tree_spruce_lod.SM_Tree_spruce_lod` |
| `GetMeshEntry(ShrubLow, 1, false).MeshPath` | `/Game/Meshes/Vegetation/SM_Shrub_shrub_low_1.SM_Shrub_shrub_low_1` |
| `GetMeshEntry(GrassDry, 0, true).MeshPath` | `/Game/Meshes/Vegetation/SM_Grass_grass_dry_lod.SM_Grass_grass_dry_lod` |
| `GetGroundOffsetCm(any fallback path)` | `0.0f` |
| `GetSpeciesKey(GrassMeadow)` | `grass_meadow` |
| `LoadMesh(fallback path without asset)` | `nullptr`, no warning spam |

With a manifest (set `EXO_VEG_RENDER_MANIFEST=Saved/Vegetation/render_manifest_sample.json`, restart or call `Reload()`):
`HasManifest() == true`; `GetMeshEntry(Fir, 0, false)` → `/Game/Meshes/Vegetation/SM_Tree_fir_0.SM_Tree_fir_0` with offset `-4.0`;
`GetGroundOffsetCm` of that path → `-4.0`; `GetMeshEntry(Oak, 0, true)` → falls back to the detailed oak entry (sample has an
empty low array); species absent from the manifest still use the naming convention. Invalid JSON → warning + full fallback.

### 12.3 Actor checks (with at least one real mesh or the sample fixture)

1. Spawn `AExoVegetationWorldActor` in a game world, call `InitializeVisuals()`: return value = number of species whose detailed
   mesh loaded; log line `AExoVegetationWorldActor: visuals initialized ...`.
2. Add several grass instances of one species/variant: every call appends 1 handle (detailed only), one component is created for
   that key, `GetVisualStats()` shows `GrassDetailedInstances = N`, `ActiveComponents = 1`, `PhysicalBodies = 0`.
3. With a low mesh present: both detailed and low components exist for the key; `GrassDetailedInstances = GrassLowInstances = N`,
   `TotalInstances = 2N`; `Comp->GetCullDistances()` returns `(0, round(DetailedEnd))` for the detailed component and
   `(round(0.88*DetailedEnd), round(FarEnd))` for the low component.
4. Swap-remove integrity: add instances A, B, C (handles h1, h2, h3); remove h2 (index 1); then the component must still hold 2
   instances where index 1 is C. Check through `GetInstanceTransform(1, Out, true)` that index 1 still equals C's transform, and
   that `GetVisualStats().TotalInstances` dropped by one per removed handle; remove h3 (now at index 1) and h1 afterwards → 0.
   `RemoveVisual` on an already removed handle is a silent no-op.
5. `SetLodDistances(...)` then `GetCullDistances()` on existing components reflects the new values, including components created
   later. `SetLodDistances(0, 0, ...)` saturates to 1/2 cm (effectively off) instead of failing.
6. `RemoveAllVisuals()` → stats all zero, `ActiveComponents = 0`; components stay valid; new adds start at instance index 0 again
   with strictly larger handles.
7. Missing mesh: adding for a species whose path does not resolve returns no handles and logs only verbose lines; no crash.

### 12.4 Live checks

1. Launch the game (or server + client); look for `Vegetation render manifest ...` and `AExoVegetationWorldActor: visuals
   initialized ...` in the log.
2. Fly/walk away from trees, shrubs and grass: detailed meshes disappear at the detailed distance, low meshes continue to the far
   distance and vanish there; low meshes start taking over at 88 % of the detailed distance.
3. Change Quality in settings/console (subsystem calls `SetLodDistances`): cull ranges update without reloading chunks.
4. Change density scales through debug options (`SetDensityScales`): handles are removed and re-added; stats track the new counts
   and the handle mirror stays consistent (no desync error in the log).
5. Unload/reload chunks (walk across the world): no accumulating handle count, no desync error, stable component count.
6. Check HUD/`GetStats()`: `HismComponents` stays ≤ ~45, `VisualInstances` ≈ 2 × visible plants, vegetation starts without errors.

Corresponding log lines to grep (case-insensitive): `vegetation render`, `AExoVegetationWorldActor`, `Vegetation world actor ready`.

---

## 13. Engine references (UE 5.9)

| Topic | Location |
|---|---|
| `UInstancedStaticMeshComponent::AddInstance` / `AddInstanceInternal` (append) | `Engine/Private/InstancedStaticMesh.cpp:3359`, `:3294` |
| `RemoveInstance` (base) / `RemoveInstanceInternal` (`bUseRemoveAtSwap`) | `InstancedStaticMesh.cpp:3829`, `:3673` (`:3714-3718` swap) |
| `ClearInstances` (base), `SetCullDistances`, `GetInstanceCount` | `InstancedStaticMesh.cpp:4467`, `:4536`, `:4518` |
| HISM `RemoveInstance` → `RemoveInstancesInternal` → forced swap | `Engine/Private/HierarchicalInstancedStaticMesh.cpp:2148`, `:2070`, `:2082` |
| HISM `AddInstance` / `AddInstances` / `ClearInstances` | `HierarchicalInstancedStaticMesh.cpp:2332`, `:2366`, `:2407` |
| Cull fade params (`StartCullDistance`/`EndCullDistance`) | `InstancedStaticMesh.cpp:1060` (`CalcInstancingFadeOutParams`) |
| Per-instance fade shader (`PerInstanceFadeAmount`) | `Shaders/Private/LocalVertexFactory.ush:714`, `MaterialTemplate.ush:1955` |
| Foliage cvars (`foliage.MaxEndCullDistance`, `foliage.MinimumScreenSize`, `foliage.DensityScale`) | `HierarchicalInstancedStaticMesh.cpp:85-114` |
| HISM defaults (`bEnableDensityScaling=false`, `bAutoRebuildTreeOnInstanceChanges=true`) | `HierarchicalInstancedStaticMesh.cpp:1922-1940` |
| `RegisterComponent()` returns `void` in UE 5.9 | `Engine/Classes/Components/ActorComponent.h:1326` |
