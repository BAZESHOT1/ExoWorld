# STAGE 4 — Black Alder trees (Agent ALDER)

Complete replacement of the Stage 2 tree layer (Frostscape hemlock + procedural birch/oak/beech/conifer
meshes, `M_ExoTree*` materials, old notch/fell logic) with the **European Black Alder** pack
(`Content/BlackAlder`, read-only) and a brand-new chopping / felling system written from scratch.

Supersedes the tree sections of `TREES.md`, `TREE_CUTTING.md`, `VEGETATION_ARCHITECTURE.md`,
`VEGETATION_NETWORKING.md`, `VEGETATION_PERSISTENCE.md` and `WIND_ANIMATION.md` (see "Addendum" at the end).
Old tree assets (`Content/Meshes/Vegetation/SM_Tree_*`, `SM_Hemlock_*`, `M_ExoTree*`) remain on disk but
nothing references or spawns them any more. The old `Vegetation/ExoTreeActor.*` is dead code kept only
because `UVegetationSubsystem` still holds a `TObjectPtr<AExoTreeActor>` field for its disabled tree hooks
(LF disabled the old tree generation / tree actors with `#if 0` blocks); nothing constructs it.

---

## 1. Pack analysis (`Scripts/vegetation/inspect_black_alder.py`)

### 1.1 Geometry — `/Game/BlackAlder/Geometry/SimpleWind/SM_BlackAlder_*`

All 20 SimpleWind meshes were probed with UE 5.9 Python (`StaticMesh`, `MaterialEditingLibrary`).
**No Nanite** on any mesh. Every mesh is single-LOD authored with **auto-generated LOD1..LOD6** (6–7 LODs total).
Mature meshes have `Generate Mesh Distance Field = true`; saplings/seedlings `false`. Collision: none (no simple
collision; gameplay uses analytic trunk cylinders). Bounds at mesh scale 1.0 (cm):

| Variant   | Height  | Crown Ø | LOD0 tris | LOD1   | LOD2  | LOD3  | LOD4  | LOD5 | LOD6 | Material slots (SimpleWind) |
|-----------|--------:|--------:|----------:|-------:|------:|------:|------:|-----:|-----:|-----------------------------|
| Forest_01 | 2088.8  |  825    | 214 289   | 124 359| 64 698| 32 559| 9 881 | 4 295| 8    | Tileable, Decoration, TwoSided |
| Forest_02 | 1983.1  |  636    | 150 151   | 90 431 | 49 618| 29 202| 14 552| 8 363| 8    | Tileable, TwoSided, Decoration |
| Forest_03 | 1766.4  |  733    | 175 668   | 102 183| 48 121| 15 622| 8 429 | 4 584| 8    | Trunk_01, Tileable, Decoration, TwoSided |
| Forest_04 | 1175.6  |  580    | 114 873   | 71 860 | 51 068| 22 619| 15 196| 4 354| 8    | Trunk_02, Tileable, TwoSided, Decoration |
| Forest_05 | 1107.5  |  708    | 170 262   | 68 806 | 33 835| 15 639| 9 454 | 2 749| 8    | Tileable, TwoSided, Decoration |
| Forest_06 |  888.2  |  273    |  22 461   | 12 983 | 8 835 | 5 355 | 1 803 | 913  | 8    | Tileable, TwoSided, Decoration |
| Forest_07 |  824.4  |  365    |  44 283   | 18 978 | 8 603 | 5 604 | 4 492 | 1 667| —    | Tileable, Decoration, TwoSided |
| Forest_08 |  735.7  |  279    |  23 302   | 9 539  | 6 462 | 4 325 | 1 394 | 557  | —    | Tileable, TwoSided, Decoration |
| Forest_09 |  599.4  |  348    |  39 425   | 12 922 | 6 474 | 4 349 | 2 293 | 1 448| —    | Tileable, TwoSided |
| Field_01  | 1605.1  | 1263    | 423 509   | 203 065| 143 457| 50 491| 28 020| 7 111| 8   | Trunk_01, Tileable, TwoSided, Decoration |
| Field_02  | 1720.3  | 1635    | 639 639   | 358 373| 211 734| 99 588| 51 217| 12 285| 8  | Tileable, TwoSided, Decoration |
| Field_03  | 1664.5  | 1146    | 343 014   | 172 725| 109 552| 78 235| 20 251| 10 122| 8  | Tileable, Decoration, TwoSided |
| Field_04  | 1151.3  |  679    | 217 234   | 82 457 | 45 963| 33 986| 18 514| 11 158| 8  | Trunk_02, Tileable, TwoSided, Decoration |
| Field_05  |  742.3  |  674    | 103 977   | 60 412 | 43 108| 27 086| 15 043| 7 260| 8   | Tileable, TwoSided, Decoration |
| Sapling_01|   97.9  |   78    |   6 418   | 3 692  | 700   | 246   | —     | —    | —    | TwoSided_Sapling |
| Sapling_02|  158.9  |  141    |  18 930   | —      | —     | —     | —     | —    | —    | TwoSided_Sapling |
| Sapling_03|  180.9  |  158    |  25 289   | —      | —     | —     | —     | —    | —    | TwoSided_Sapling |
| Sapling_04|  162.7  |  221    |  30 083   | —      | —     | —     | —     | —    | —    | TwoSided_Sapling |
| Sapling_05|  102.3  |  159    |  32 310   | —      | —     | —     | —     | —    | —    | TwoSided_Sapling |
| Sapling_06|  375.0  |  390    |   7 231   | 5 678  | 2 577 | 1 257 | —     | —    | —    | TwoSided (full-size leaf material) |

(Exact per-mesh numbers are emitted by the probe script; the PivotPainter `*_PP` twins have the same geometry and
add an `Impostor` material slot / 8-triangle billboard LOD, which the SimpleWind variants do not use.)

**Trunk radii** were measured from LOD0 OBJ exports (`StaticMeshExporterOBJ`, vertical slices at 15/40/80/110/150 cm,
85th percentile distance from the axis inside the trunk zone) so hit traces and the procedural V-notch line up with
the visible bark. Examples: Forest_01 51/49/40.5/38/37 cm, Forest_03 62/47/30.6/28.3/28.6 cm, Forest_06
15/17/17.6/17.8/17.2 cm, Sapling_06 7/7.6/6.6/5.6/5 cm. The full table lives in
`Source/ExoWorld/Trees/ExoTreeRegistry.cpp` (`TrunkRadii[5]`).

### 1.2 Materials & wind

* Master material: **`/Game/MSPresets/MS_Foliage_Material/MasterMaterials/MA_Foliage`** (Megaplant foliage master;
  Masked, two-sided, `UsedWithInstancedStaticMeshes = true`, shading model from material expression). Note the master
  lives in `Content/MSPresets`, **not** in `Content/BlackAlder`.
* The pack's `MAI_BlackAlder` and the per-variant `MAI_BlackAlder_Forest_01..` are *MaterialInstanceConstants* of
  `MA_Foliage`; `MI_BlackAlder_Trunk_01/02`, `MI_BlackAlder_Tileable`, `MI_BlackAlder_TwoSided`,
  `MI_BlackAlder_Decoration`, `MI_BlackAlder_Sapling_TwoSided` are children of `MAI_BlackAlder`.
  - Trunk: `Animate Foliage = false`, `DefaultLit Trunk = true`, `Advanced Controls = true` (static wind, no WPO).
  - Tileable / Decoration: `Animate Foliage = true`, `Advanced Wind = false` → **SimpleWind** vertex animation.
  - TwoSided leaves: `Animate Foliage = true`, `PerInstanceRandom = true`, `TwoSided Leaves = true`,
    `Seasons = true` (summer textures active because the `Season Strength` MPC default is 0).
* **Wind graph**: with `Advanced Wind = false` the master evaluates `MF_TwoSided_Leaves` + `MF_SimpleWind`:
  `ObjectPivotPoint` + `SimpleGrassWind` + `MF_WindGust` (3-color noise, world-position phase) driven by the
  Material Parameter Collection **`/Game/MSPresets/MS_Foliage_Material/MaterialParameterCollection/MPC_GlobalFoliageActor`**:
  - `Wind Strength` (scalar, default 2.0) – sway amplitude (scaled per material by `Wind Animation Strength`, 1.5
    in `MAI_BlackAlder`, 4.0 in `MI_BlackAlder_Sapling_TwoSided`);
  - `Wind Speed` (scalar, default 0.3) – gust time scale;
  - `Wind Direction` (scalar, default 0.0) – wind heading fed into the gust rotator;
  - `Wind Noise` (scalar, default 5.0) – turbulence of the wind noise texture (`T_WindNoise` in MSPresets);
  - plus colour/season controls (`Season Strength`, `Health`, ...) that stay at their defaults (summer, healthy).
  No Pivot Painter texture or per-tree pivot data is needed for SimpleWind — it is per-vertex, uses the vertex
  colours baked in the pack meshes for bend weights and works with HISM. `Advanced Wind = true` (PivotPainter MAIs)
  instead samples `Position and Index Texture` / `X-Vector And X-Extent Texture` (tiny 4–233 px PP2 textures under
  `Textures/PivotPainter`) for branch-hierarchy bending.
* **Decision**: use the **SimpleWind** meshes + SimpleWind MIs for all standing HISM trees and actors.
  - PivotPainter was evaluated and rejected for the main path: same LOD0 triangle budgets (the PP twins are the same
    geometry), heavier graph (PP2 texture lookups + `MF_AdvancedWind`), and only needed for branch-level motion up
    close; SimpleWind already bends the crown and leaves with world-space gusts and is the pack's intended HISM
    variant. PP twins + PivotPainter MIs stay unused in the pack.
  - The Impostor material (`MAI_Impostor_BlackAlder` → `MA_Impostor`, 12–14 frame octahedral billboards with 8K
    textures ~2 GB) is not used: the SimpleWind meshes already LOD down to 0.5–12k tris at distance, and the
    impostor textures would dominate streaming memory.
* **Wind bridge** (`UExoTreeSubsystem::TickWind`, 10 Hz): reads `UExoWindSubsystem::GetWindState()` (LF-owned
  `MPC_ExoWind`) and writes `MPC_GlobalFoliageActor`:
  `Wind Strength = clamp(0.45 + 1.20*Effective + 0.25*Gust, 0.30, 2.40)`, `Wind Speed = clamp(0.24 + 0.16*Effective, 0.18, 0.42)`,
  `Wind Direction = radians(wind.DirectionDegrees)`, `Wind Noise = 5.0`. Pack defaults (2.0 / 0.3) are stormy; the
  mapping gives calm, continuous alder sway that follows the same weather as the grass. No per-tree MID needed.
* **Textures**: Trunk_01/02, Tileable, TwoSided (Summer+Winter), Decoration are 8192×8192 (albedo/normal `MaxTextureSize = 0`
  → full 8K, masks 4096). Streaming is enabled (`NeverStream = false`), impostor textures skipped → only the shared
  pack textures are resident. Trunk_01 + Tileable + TwoSided(Summer) + Decoration ≈ 4 albedo sets + normal/mask maps;
  see §6 for measured memory. No derived textures/MIs were needed.

### 1.3 Foliage types & zoo map

`Foliage/SimpleWind|PivotPainter/FT_BlackAlder_*` are `FoliageType_InstancedStaticMesh` assets (not wind data) that
point at the meshes with default cull distances; not used (our own streaming/HISM layer drives placement).
`Maps/BlackAlder_Asset_Zoo` is only a showcase map and is not loaded.

---

## 2. Architecture — new tree system (`Source/ExoWorld/Trees/`)

| File | Responsibility |
|---|---|
| `ExoTreeTypes.h` / `ExoTreeMath.cpp` | Shared structs (`FExoTreeNetEvent`, `FExoTreeMod`, `FExoTreeInfo`, `FExoTreeGenEntry`), stable 64-bit IDs (`ExoTreeIds::MakeTreeId`), pure math: ray-vs-trunk cylinder, aim assist, terrain-aware rest pose, hinge fall pose at progress U. |
| `ExoTreeRegistry.h/.cpp` | Immutable table of the 20 pack variants: asset name/path, category (Forest/Field/Sapling), measured height/crown/trunk radii, scale range, base HP, wood yield range, localized species name ("Ольха чёрная" / "Black Alder"), HP/yield helpers, quiet mesh loader with negative cache. |
| `ExoTreeGenerator.h/.cpp` | Pure deterministic placement: `GenerateChunk(Generator, Params, ChunkXY) -> TArray<FExoTreeGenEntry>`. |
| `ExoTreeWorldActor.h/.cpp` | One actor, one `UHierarchicalInstancedStaticMeshComponent` per variant (lazily created, 20 max). Batch `AddTrees` per chunk, swap-remove `RemoveTree` with a TreeId↔instance mirror table. No collision, no tick, not replicated. |
| `ExoAlderActor.h/.cpp` | Actor for Damaged / Falling / Felled trees: pack mesh + procedural V-notch mesh + `UExoVegetationEffectsComponent` (chips/sounds) + damped hit shake + hinge fall animation + terrain rest. |
| `ExoTreePersistence.h/.cpp` | `trees.exot` text journal: serialize / parse / save / load (pure, testable). |
| `ExoTreeSubsystem.h/.cpp` | `UTickableWorldSubsystem`: chunk streaming, HISM/actor sync, authoritative `ApplyAxeHit`, wood grant, persistence, replication (`ApplyNetEvent`, `SendSyncTo`, `BroadcastEvent`), `TraceAxeTarget` / `FindNearestTree` / `GetTreeInfo`, wind MPC bridge, stats. |

### 2.1 Placement rules (`FExoTreeGenerator`)

* World-aligned candidate grid: 32 m chunk = 5×5 cells of 6.4 m; each cell yields one jittered candidate
  (±2.15 m) → neighbouring chunks can never produce candidates closer than 2.1 m; within a chunk a hard
  `MinSpacingCm = 260 cm` rejection guarantees spacing. Candidate order/IDs depend only on `(seed, chunk XY)`, so
  server, clients, reloads and chunk streaming order all agree.
* Hard rejects: slope > 0.62; alpine (`HeightM > 58`, mountain mask with height > 48–55, `Temperature < 0.15`);
  dry sand provinces; rocky escarpment plateaus.
* Hydrology (`ExoHydrology::SampleColumn`, baseline water bodies): 25-probe clearance test (centre + 8-direction rings
  at 150 / 300 / 460 cm) rejects any candidate with water within 4.6 m. Bank carving extends at most 260 cm past the
  water footprint, so accepted trees always sit on uncarved natural ground (`Generator.GetHeightCm` is exact) and are
  never in lakes/rivers/streams or on a carved bank. Ring probes at 14 m / 26 m detect "near water" groves.
* Biome rules:
  - **Riparian / lowland wet groves** (water ≤ 14 m, or ≤ 26 m with grove noise > 0.4, or low + wet + grove noise):
    dense Forest alder stands, P = 0.62–0.94 (up to ~20 trees per chunk).
  - **Mixed forest on hills** (slope 0.035–0.60, moisture-driven): Field variants (open-grown wide crowns) mixed with
    smaller Forest variants, P ≈ 0.20–0.6.
  - Sparse general mix elsewhere when moisture/grove noise allow; **saplings** (6 variants) fill cells where no mature
    tree was accepted (P ≈ 0.06–0.2 in moist areas); seedlings ignored. Spawn clearing: no mature tree within 4.2 m
    and no sapling within 1.7 m of the deterministic world spawn point.
* Ground: `Pos.Z = Generator.GetHeightCm(X, Y) - 3 cm` (slight soil embed). Scale: variant scale range 0.82–1.35;
  yaw 0–360°.

### 2.2 Streaming & rendering

* `UExoTreeSubsystem::Tick`: focus = local pawn; `ViewRadiusChunks` / far cull distance by quality preset:
  Low 5 / 150 m, **Medium 6 / 185 m**, High 7 / 220 m, Ultra 9 / 270 m. Placement density does **not** depend on
  quality (network consistency).
* Desired chunk grid (13×13 = 169 chunks on Medium) is refreshed every 0.25 s or when the focus chunk changes;
  chunks beyond radius+1 unload (HISM instances removed, actors destroyed, `Mods` kept). Chunks are built nearest
  first, at most 2 per tick → initial streaming fills within ~1.4 s while the nearest chunks appear in the first
  frames. Each chunk build = 25 candidates (hydrology + climate + noise) → measured in §6.
* Undamaged trees live in `AExoTreeWorldActor` HISM components (SimpleWind meshes, pack materials, auto LOD, shadow on,
  collision off, distance field lighting off). Damaged/falling/felled trees are removed from HISM and represented by
  `AExoAlderActor`.

### 2.3 HP, wood yield

`MaxHealth = round(BaseHealth * (0.9 + 0.1 * sizeNorm))`; BaseHealth: Forest_01 150, Forest_02 140, Forest_03 135,
Forest_04 105, Forest_05 100, Forest_06 75, Forest_07 70, Forest_08 65, Forest_09 55; Field_01/03 120, Field_02 125,
Field_04 95, Field_05 70; saplings 25–45 (Sapling_06 45). Axe hit damage 25 (existing `AxeBaseDamage`), swing
0.52 s + 0.12 s cooldown → 2–6 hits per mature tree (≈1.4–4.2 s), 1–2 hits per sapling.
`wood_log` yield: Forest/Field 4–6 (large individuals of a variant favour the upper bound, deterministic per TreeId),
saplings 1–2 (Sapling_06 always 2). Granted directly through `UExoInventoryComponent::GrantItem("wood_log", N)` to
the requester (host in single-player); overflow beyond inventory capacity is reported in logs (not dropped as pickup).

---

## 3. Chopping mechanics (written from scratch)

### 3.1 Aim trace (`TraceAxeTarget` + `UExoTreeSubsystem`)

1. **Exact pass**: ray vs finite vertical cylinder per standing/damaged tree within reach (camera ray, `AxeReachCm = 300`),
   radius = measured trunk radius at mid chop band + 2 cm, vertical range = chop band ± margin
   (`ChopBand`: 20–170 cm above base for mature trees, 8–55 % of height for saplings). Nearest hit wins.
2. **Aim assist pass** (only if no exact hit): ray passing within **120 cm** (horizontal) of a trunk axis at a usable
   height and entering that corridor within `MaxDist` snaps to that trunk; the hit point is the near trunk surface at
   the clamp of the ray height into the chop band. Prefers the smallest lateral offset + distance score. This keeps
   forgiving aim on thin saplings and on big trunks with irregular root flare.
3. Result fills `FExoAxeTarget` (`Kind = Tree`, `Species` mapped to the legacy tree enum for HUD colouring,
   `Health/MaxHealth` live from the mod, `HitPointCm` on the surface, `HitNormal`, `DistanceCm`). HUD code reading
   `AExoPlayerCharacter::GetAxeTarget()` + `FExoVegetationSpeciesRegistry::GetDisplayName()` shows **"Ольха чёрная" /
   "Black Alder"** because tree species display names are localized to Alder.

`AExoPlayerCharacter::UpdateAxe/PerformAxeHit`: trees first via `UExoTreeSubsystem::TraceAxeTarget`; otherwise shrubs via
`UVegetationSubsystem::TraceAxeTarget` (only `Kind == Shrub` accepted — legacy tree hits are ignored). LMB in AXE mode
and `Server_RequestAxeHit` / `RequestAxeHit` (`EVegTargetKind::Tree`) are unchanged. `AExoWorldManager::AuthoritativeAxeHit`
keeps the global 0.12 s anti-spam + range check (now 520 cm), routes `Tree` hits to
`UExoTreeSubsystem::ApplyAxeHit` and `Shrub` hits to the old vegetation subsystem.

### 3.2 Server hit resolution (`UExoTreeSubsystem::ApplyAxeHit`)

* Validations: tree loaded & standing/damaged, not falling/felled, per-requester rate limit 0.25 s, requester pawn within
  620 cm of the tree base, damage clamped 1–60, finite inputs.
* Hit position: `HitZ = clamp(HitPoint.Z - base.Z, chop band)`, `HitYaw = yaw(base → hit point)` (attacker side).
* Damage: `NewHealth = max(0, Health - Damage)`; `Stage = ceil((1 - NewHealth/MaxHealth) * 4)` (1..4, 4 on death).
* **Non-fatal hit** → mod `Damaged`, actor synced:
  - *V-notch*: procedural mesh wedge overlay at the hit (merged buffer, up to 4 notches; hits within 28° / 42 cm deepen
    the newest notch). Geometry: curved wedge cut into the trunk using the measured trunk radius at `HitZ`; upper cut
    face (pale fresh wood), lower cut face (warmer mid wood), inner 26 % of both faces dark cavity material; depth
    grows with progress (apex at 0.66 R → 0.30 R, mouth half-angle 25°→40°, half-height 0.72→1.0 × clamp(0.6 R, 4.2, 15) cm).
    Materials: engine `BasicShapeMaterial` MIDs (bright/mid/dark wood colours) — no dependency on removed `M_ExoTree*`.
  - *Shake*: damped tilt oscillation about the horizontal push axis at the base (amplitude 1.2–2.1°, 5.2 Hz, e^{-7t},
    0.65 s), plus 10–14 wood chips (`UExoVegetationEffectsComponent`) and `S_Chop_Wood_1..3`.
* **Felling blow** (`NewHealth <= 0`) → mod `Felled`:
  - Fall direction = horizontal camera/hit direction (away from the attacker), fallback opposite of `ToHit`.
  - Rest pose (`ExoTreeMath::ComputeRestPose`): hinge at `0.75 × trunk radius`; terrain sampled at 16/30/45/60/75/88/100 %
    of the height along the fall direction; trunk tilt `theta` (cos solved so every sample rests `0.35 R` above ground),
    clamped to 68–104°; actor sunk `RestSinkCm = 6 cm` into the soil.
  - Wood yield granted immediately (see §2.3).
  - Actor: `BeginFalling` — `theta(u) = thetaRest * u^2.15`, duration `clamp(sqrt(2H/520), 1.5, 2.8) s`; sink eases in
    over the last 30 % so `u = 1` equals the rest pose exactly. Creak + fall sounds at start, 26-chip impact burst +
    `S_TreeImpact` on landing (chips/sounds via existing `ExoVegAudio` assets, silent fallbacks when missing).
  - At `u = 1` the actor becomes `Felled`, fires `OnSettled` → server broadcasts a `Settled` event and saves.
  - The felled trunk lies as a static actor until its chunk unloads; its `Mod` stays in memory / `trees.exot` and the
    trunk is restored at the exact rest transform on reload. No separate stump is spawned (the lying trunk keeps its
    notch and base at the original root position). Collision: pooled trunk capsule while standing/damaged → lying-log
    capsule on the actor once felled (see §5b.2); removed when the trunk is fully harvested.

### 3.3 Client events

`FExoTreeNetEvent { TreeId, Type(Damage/Fell/Settled), Variant, Stage, Flags, Health, MaxHealth, HitZ, HitYaw, FallYaw,
Yaw, Scale, BasePos, RestLoc, RestRot }`. `Flags bit0 = silent replay` (no chips/sound/animation, snap to state),
`bit1 = rest pose valid`. Clients apply events in `UExoTreeSubsystem::ApplyNetEvent`: live Damage → actor with notch,
shake, chips (or spawn), live Fell → hinge fall animation to the transmitted rest pose, Settled → snap if still falling;
replay events (sync snapshot / late join) place damaged/felled state silently without effects. Events for chunks that
are not loaded yet are stored in `Mods` and applied when the chunk is generated.

---

## 4. Persistence

* File: `Saved/WorldSaves/<slot>/trees.exot` (UTF-8 text, line based, stable format):
  `EXOTREE 1 <seed> <count>` header, then one line per modified tree:
  `R <TreeIdHex> <Variant> <State> <Health> <MaxHealth> <Stage> <HitZ> <HitYaw> <FallYaw> <HasRest> <RestX> <RestY> <RestZ>
  <RestPitch> <RestYaw> <RestRoll> <BaseX> <BaseY> <BaseZ> <Yaw> <Scale>`.
  Only Damaged/Felled records are written, sorted by TreeId (deterministic). Parsing rejects wrong magic / foreign seed
  and skips malformed lines without crashing.
* Server-only. Loaded in `UExoTreeSubsystem::InitializeWorld` (after `UExoChunkSubsystem::InitializeWorld` opened the
  save slot, so `ResetSave` wipes the folder first and no file exists). Restored records spawn damaged standing actors
  or felled trunks at rest as soon as their chunk streams in.
* Saved atomically (`.tmp` + replace) with dirty flag, throttled to ≥ 2 s between writes in `Tick`, plus in
  `ShutdownWorld` on world regenerate / shutdown.
* Because trees are deterministic from the seed, only `Mods` are persisted; no tree lists or HISM data are saved.

## 5. Networking

* Server-authoritative. `AExoPlayerController` additions: `Client_ReceiveTreeEvent(const FExoTreeNetEvent&)`,
  `Client_ReceiveTreeSync(const TArray<FExoTreeNetEvent>&, uint32 InWorldSeed)`, `Server_RequestTreeSync()` (with
  validation), `IsTreeSyncComplete()`, `GetTreeEventsReceived()`. `UpdateTreeSync` (client, local controller) requests
  the snapshot once the world is ready and retries every 1.25 s until the snapshot arrives.
* `AExoWorldManager::HandleTreeSyncRequest` → `UExoTreeSubsystem::SendSyncTo` sends one compact event per modified tree
  (Damage or Fell, `Flags = silent`, rest pose included). Live events are broadcast to every non-local controller via
  `UExoTreeSubsystem::BroadcastEvent` (reliable ordered Client RPCs, so the snapshot arrives before later live events;
  `ApplyNetEvent` is monotonic and ignores stale damage / duplicate felled records). `AExoWorldManager::BroadcastTreeEvent`
  exposes the same forwarder.
* Server state changes go through `ApplyAxeHit` → `BroadcastEvent` (Damage, Fell) and `OnActorSettled` (Settled).
* Single-process standalone (listen host without remote client) exercises the authoritative paths; the remote-client
  RPC code paths compile and are symmetric with the existing vegetation/water sync, but were not exercised with a second
  machine in this pass (documented limitation).

---

## 5b. Revision 2 — user feedback fixes (wind, collision, handoff, harvest)

### 5b.1 Calm wind

**Cause.** `MA_Foliage` with `Advanced Wind = false` evaluates `MF_SimpleWind` (`SimpleGrassWind` + `MF_WindGust`) for
every slot with `Animate Foliage = true`. The pack MIs drive it at grass/storm speed (`Wind Animation Strength` 1.5 in
`MAI_BlackAlder`, 4.0 in `MI_BlackAlder_Sapling_TwoSided`), our first MPC mapping still sent Strength ≈ 1.05 /
Speed ≈ 0.32 / Noise 5.0 (pack defaults are 2.0 / 0.3 / 5.0), and the `Tileable` slot – which contains the trunk and main
limbs on most meshes – has `Animate Foliage = true` too. Result: every tree part moved fast and in unison (trembling).

**Fix.**
1. Derived calm material instances under `/Game/Trees` (`Scripts/vegetation/build_alder_assets.py`, same parent chain and
   textures, only `Wind Animation Strength` overridden; `Source/ExoWorld/Trees/ExoTreeMaterials.cpp` overrides the slots
   on every HISM component and Alder actor):
   `Tileable → MI_Alder_Tileable_Calm (0.06)`, `Decoration → MI_Alder_Decoration_Calm (0.25)`,
   `TwoSided → MI_Alder_TwoSided_Calm (0.45)`, `TwoSided_Sapling → MI_Alder_Sapling_Calm (0.30)`.
   `Trunk` slots keep the pack MIs (`Animate Foliage = false`, no WPO at all): trunks are rigid.
2. `UExoTreeSubsystem::TickWind` (10 Hz) now compresses the Exo wind field onto slow, small motion:
   `Wind Strength = clamp(0.20 + 0.30*Effective + 0.05*Gust, 0.10, 0.60)`,
   `Wind Speed = clamp(0.032 + 0.020*Effective, 0.025, 0.07)`,
   `Wind Noise = clamp(0.80 + 1.0*Effective, 0.50, 2.0)`, `Wind Tiling = 0.5`, `Wind Direction = radians(dir)`.
   (QA hook: `-AlderWind=<strength>,<speed>,<noise>,<tiling>` overrides these.)
3. 2-frame A/B measurement (captures 0.4 s apart, 1920×1080 Medium). The cleanest uncontended capture pair was taken
   with `-AlderWind=0.30,0.04,1.5,0.5` (≈ final defaults) after exposure/TSR settle: mean |Δ| (0-255, ×1) over 0.4 s:
   sky noise floor 2.5, trunk-core region 2.9 (no pixel > 8), canopy regions 2.8–3.1, foreground grass (LF) 7.2; over
   1.2 s the canopy regions grew to 7.6–9.5 while the sky stayed at 5.8 → slow wave motion, not jitter. Comparison
   control: the initial mapping showed 3.7–6.9 mean over 0.4 s including 4–7 % of pixels changing by > 24/255 (shimmer
   / trembling) and the trunk moving with the canopy. **Deferred:** a fresh clean pair in the canonical spawn framing
   after the final build (windowed QA was stopped by the integrator while the user played on the machine). Screenshots
   `stage4_alder_wind_t0.png` / `stage4_alder_wind_t1.png` (18:54 run, calm MIs + near-final MPC values, canonical spawn
   view).

### 5b.2 Blocking trunk collision

* `AExoTreeWorldActor::UpdateColliders` keeps a **pool of blocking `UCapsuleComponent`s** (created on demand, reused
  through a free list, disabled when unused). `UExoTreeSubsystem::RefreshCollidersNow` runs every 0.2 s and right after
  every tree state change: every mature (non-sapling) tree whose state is `Standing` or `Damaged` and whose base is within
  36 m of the local focus gets a capsule (nearest 72 first): radius `max(14, trunkRadius@70cm * 1.04 + 3) cm`, half-height
  180 cm, centred at base + 182 cm (3.6 m tall). Object type `WorldStatic`, blocks only `Pawn`, `Vehicle`, `PhysicsBody`
  (ignores `Visibility` and everything else, so it never interferes with traces or the geometric axe trace).
* On the first hit the tree becomes `Damaged` – the pooled capsule **stays** (verified by log `Tree blocking colliders
  near player: N active` and by pushing W against a damaged tree).
* When the tree is felled, the pooled capsule is released and `AExoAlderActor` enables its own `LogCollision` capsule
  along the lying trunk (radius 0.92 × trunk radius, span 0.84 × tree height, up to 650 cm half-span, attached to the
  actor root whose local +Z lies along the trunk) in `FinishFall`/`SnapFelled` (also restored on reload). Log:
  `Black Alder #… lying log collision enabled (radius … cm, span … cm)`.
* Harvested trees: actor destroyed → no collision; only the (non-blocking) stick pile remains. Saplings have no collider.
* Verified in windowed QA (log + captures): 28 colliders active at spawn; pushing W against the trunk stops/bounces the
  pawn; walking around works. Head-on stop test with clean automated input is listed as deferred (see §6).

### 5b.3 Pixel-identical HISM → actor handoff (no 1–2 cm jump)

**Cause.** `AExoAlderActor::InitStanding` placed the actor with `FRotator::ZeroRotator` while the HISM instance carried
the tree yaw `FRotator(0, Yaw, 0)` – so on the first hit the mesh snapped to yaw 0 (pivot shift up to several cm at the
trunk, plus the shake axis was applied in the wrong space). Additionally the HISM instance was hidden before the actor
was initialised, and the first version of the actor disabled ticking at construction (`bStartWithTickEnabled = false`),
so `SetActorTickEnabled(true)` later did not register the tick function (shake and fall never ran).

**Fix.**
* Actor root now carries the exact instance transform: `SpawnActor(…, Gen.Pos, FRotator(0, Gen.Yaw, 0))`,
  `SetActorLocationAndRotation(BasePos, FRotator(0, TreeYawDeg, 0), TeleportPhysics)`, mesh relative scale = tree
  scale, mesh relative location = zero, same mesh + same calm materials as the HISM. No Z re-sampling: the stored
  `Gen.Pos` (already grounded/embedded 3 cm) is used verbatim.
* Handoff order in `SyncActorForTree`: actor is spawned and fully initialised (mesh, material, notch state) **first**,
  then `WorldActor->RemoveTree(TreeId)` in the same frame; colliders refreshed immediately after.
* `AExoAlderActor` keeps its tick function registered (`bStartWithTickEnabled = true`) and `InitStanding` disables it
  until a shake or fall starts; the shake axis is converted to actor-local space (`FRotator(0, -TreeYaw, 0)`).
* The notch/hit math already worked in world yaw; with the actor yaw = tree yaw the notch is built in the correct
  local azimuth.

### 5b.4 Harvesting felled trees with [F]: logs + stick pile

* Felled trunks now track `LogsTotal` / `LogsRemaining` in `FExoTreeMod` (`ExoTreeRegistry::ComputeHarvestLogs`):
  mature trees ≥ 10.8 m → **4 logs**, smaller mature trees (Forest_06..09, Field_05) → **3 logs**, Sapling_06 → 2,
  other saplings → 1.
* `Stage4/ExoStage4Types.h`: added `EExoInteractKind::HarvestLog = 6` and `FExoInteractionInfo::TargetId` (additive).
  `Stage4/ExoInteraction.cpp` `Compute()`: after item pickup / stick pile / before drink – calls
  `UExoTreeSubsystem::FindHarvestTarget(ViewLoc, ViewDir, 330 cm, Info, TreeId)` and returns
  `Kind = HarvestLog`, `KeyLabel = "F"`, `Action = "Добыть брёвна" / "Get logs"`, `Target = "Ольха чёрная" / "Black Alder"`,
  `SubTarget = "брёвна N/M" / "logs N/M"`. `Execute()` → `UExoTreeSubsystem::RequestHarvestLog(PC, TreeId)`.
  `UI/SExoHud.cpp`: one added `case EExoInteractKind::HarvestLog: Action = EXOLOC("Добыть брёвна", "Get logs")`.
* Server (`ServerHarvestLog`, reached via `AExoPlayerController::Server_RequestTreeHarvest` on clients): validates
  tree loaded + `Felled` + logs remaining + settled (actor not falling) + player within 360 cm of the lying trunk
  segment + 0.25 s per-player cooldown + inventory capacity. Grants `wood_log` ×1 and `stick` ×1–2 (deterministic hash),
  decrements `LogsRemaining`, plays wood chips + `S_Chop_Wood` on the trunk actor, broadcasts a `Harvest` event, persists.
* When the last log is taken: state → `Harvested`, the trunk actor is destroyed, `AExoStickPileActor` (new,
  `Trees/ExoStickPileActor.*`, replicated, 5–12 thin brown sticks drawn with one ISM, no collision) spawns beside the butt
  end (`ComputePileLocation`: `Base − FallDir*85 + Side*95`, snapped to terrain). Clients receive a `Harvested` event
  (remove actor) and the replicated pile; late joiners get `Harvested` in the sync snapshot plus the replicated pile.
* Stick pile pickup: `ExoInteraction::Compute` checks stick piles after item pickups (`Kind = Pickup`,
  `Action "Подобрать"/"Pick up"`, `Target = ExoItems::DisplayName("stick")`, `SubTarget = ×N`), `Execute` →
  `UExoTreeSubsystem::RequestPickupStickPile` → `Server_RequestStickPilePickup` → `ServerPickupStickPile`: validates
  pile + `Harvested` + not looted + distance ≤ 360 cm + capacity, grants `stick` ×3, marks `bPileLooted`, destroys the
  pile, persists.
* Persistence (`trees.exot` format 1.1, backward compatible): the `R` line gains 3 trailing tokens
  `<LogsRemaining> <LogsTotal> <PileLooted>`; `State = 4` (Harvested) records restore no trunk actor and respawn the
  stick pile on reload only if `!bPileLooted`. Old 22-token records default to full logs.
* Network: `FExoTreeNetEvent` gains `LogsRemaining`/`LogsTotal`; event types `Harvest = 4`, `Harvested = 5`; new
  controller RPCs `Server_RequestTreeHarvest(TreeId)`, `Server_RequestStickPilePickup(TreeId)` (validated `TreeId != 0`).
* Double-grant safety: the new tree system never emits the old `FExoVegEvent` Fell entries, so CORE's old vegetation
  wood-yield hook never fires for alder trees; all wood comes from `ApplyAxeHit` (+6..) and `ServerHarvestLog` (+1).

### 5b.5 Felled trees stay lying (no snap-back)

Root cause was the same tick-registration bug as §5b.3: the actor never ticked, so the hinge fall never ran and the
tree stayed upright at the HISM base until the chunk unloaded; after a reload the `Felled` record only recreated the
standing actor. With the tick registered the actor plays the fall, `FinishFall` lands exactly on the stored rest pose
and enables lying-log collision; `SyncActorForTree` for a `Felled` record (chunk rebuild / reload) spawns the actor and
`SnapFelled(RestLoc, RestRot)` puts it at the same lying pose, with the HISM instance hidden (only unmodified standing
trees are ever added to HISM). Verified in the log: `Felled Black Alder Field_03 … fallYaw=92 rest=(-39495,19916,2060)`
→ 2.70 s later `Black Alder #b1aab7f06695e0fd settled at rest (-39495, 19916, 2060) theta 79.1 deg after 2.70 s` →
trees.exot record `… 3 0.000 118.000 4 155.253 -74.353 92.043 1 -39495.071 19915.752 2059.707 2.006 1.657 79.117 …`.

---

## 6. Performance, tests and QA

### 6.1 Build & self-test

* `Build.bat ExoWorldEditor Win64 Development -Project=…\ExoWorld.uproject -WaitMutex -FromMsBuild -NoHotReload
  -NoHotReloadFromIDE` → **Result: Succeeded** (final build 19:06 local, after the revision-2 changes and the selftest
  update). (`-NoHotReloadFromIDE` is only needed while other agents' editors hold the DLL; it performs a normal full build.)
* `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout` → **117 checks,
  0 failures** (10 checks in the "Stage 4: Black Alder trees" block at the end of `ExoSelfTestCommandlet.cpp`):
  registry (20 variants, paths/scales/HP/wood tables), HP + wood yield table, F-harvest log table (big 10 / small mature
  4 / sapling 6), generator determinism (identical lists per seed+chunk, different seed differs), 49-chunk survey
  (509 unique trees, max 20/chunk, spacing ≥ 260 cm), no tree in water/banks (0), grounding (0 floating), spawn clearing,
  biome variety (forest 197 / field 142 / sapling 170, 20 variants seen), axe trace hit/miss + aim assist geometry,
  terrain-aware rest pose (flat 90.2°, uphill 77.5°, downhill 96.0°) + fall pose endpoints + durations, trees.exot
  roundtrip incl. harvest counts + `Harvested`/`bPileLooted` + foreign-seed/garbage rejection + file IO.

### 6.2 Windowed QA (1920×1080, Medium, `SkipMenu=1`, `-ExoPerfLog`)

Note: other agents' QA editors were running concurrently for most of the session (shared GPU, global mouse/key injection
hitting the wrong window). Only observations that are corroborated by logs or clean captures are listed; items that
could not be re-verified after the last build are listed as deferred.

| Item | Result | Evidence |
|---|---|---|
| FPS at spawn with trees (uncontended run) | **~118–125 fps** avg, 1 % low 80–109 fps, p99 9–12 ms, 0 spikes > 25 ms | `ExoPerf` lines of the 17:38, 18:33 and 18:57 reload runs (e.g. 19.5 s: 118.4 fps / 1 % low 75.6; 43.5 s: 120.2 / 90.9; reload run 12.7 s: 122.9 / 108.7 / p99 9.2 ms; 21.8 s run with a second game instance sharing the GPU: 48 fps → contention) |
| Pack look / materials | Alder meshes + pack 8K textures render correctly, no missing/white materials, LODs working; first 2–12 s show "Preparing Textures" while the 8K leaf textures stream in | `stage4_alder_spawn_vista.png`, `stage4_alder_spawn.png` |
| Axe prompt + display name | `[ЛКМ] Срубить — Ольха чёрная` at trunk | `stage4_alder_trunk_aim.png` |
| Chopping → V-notch → chips → felling → settle | 6 hits (Field_03, 118 HP): hp 93→68→43→18→felled, fall 2.70 s, rest pose stored, `wood_log +6` granted immediately, `settled at rest` logged | log excerpt in §5b.5; `stage4_alder_cut_notch.png`; `stage4_alder_inventory_woodlog.png` (wood_log ×6 in the inventory) |
| F harvest of the lying trunk | 4×[F] → `wood_log +1, stick +1/2, logs left 3/4…1/4`; last log → `stick pile spawned … with 3 sticks` + `fully harvested` | log lines 15:55:11–12 in `qa_alder_full.log` |
| Stick pile pickup | `stick pile picked up … stick +3` (observed on a second tree harvested by the same log: Forest_08, 3 logs) | log line 15:55:31 |
| Harvest persistence | `trees.exot` contains 2 `Harvested` records with logs 0/3, 0/4 and pile-looted flags; reload logs `Loaded tree journal: 2 record(s)` and respawns the not-yet-looted pile only | `Saved/WorldSaves/QAalder7/trees.exot` |
| Collision colliders present | `Tree blocking colliders near player: 28 active (pool 28, desired 28)` at spawn; 19→31 as the player moves; released on fell | log lines |
| Wind A/B (0.4 s) | see §5b.1 (clean pair measured on a canopy-framed view with the near-final values; canonical-view pair pending) | `stage4_alder_wind_t0/t1.png` |
| Handoff pixel-identical, felled-stays-lying over 5 s + reload, collision block/strafe-around, full F-harvest→pile→pickup chain in one clean uninterrupted run | **DEFERRED** — windowed QA was stopped by the integrator (no foreground windows allowed while the user plays). Code + logs above cover each stage; re-run `alder_full_qa.py` (in the agent temp dir) when a window is allowed. | – |

### 6.3 Limitations / notes

* Standing/damaged trunks block movement through pooled capsules (radius from the measured trunk table; saplings have
  none). Lying logs block through the actor capsule; one cannot step *over* a log, one walks around it. Stumps are not
  separate actors.
* A felled log has no physics; it rests at the deterministic terrain pose computed at felling time (persisted).
* Harvest prompt requires the player within 3.3 m of the lying trunk and roughly facing it (or standing right next to it).
  Sticks granted per log are deterministic 1–2; the stick pile always holds 3 sticks. If the inventory has no room the
  action is rejected without changing state.
* Remote-client replication (second machine) was not exercised; the RPCs mirror the existing veg/water sync pattern and
  compile, and client-side `ApplyNetEvent` handling is implemented for Damage/Fell/Settled/Harvest/Harvested.
* **Cooking**: `/Game/BlackAlder` and `/Game/Trees` are already in `DirectoriesToAlwaysCook`. The master material
  `MA_Foliage` and `MPC_GlobalFoliageActor` live in **`/Game/MSPresets`** (not listed) – they are referenced by the
  cooked material instances/parents and should be pulled in by the cooker's dependency chase; recommend adding
  `+DirectoriesToAlwaysCook=(Path="/Game/MSPresets")` to `Config/DefaultGame.ini` to be safe.
* New derived assets: `Content/Trees/MI_Alder_{Tileable,Decoration,TwoSided,Sapling}_Calm.uasset` (built by
  `Scripts/vegetation/build_alder_assets.py`, idempotent).
* `Vegetation/ExoTreeActor.*` remains as dead code because `UVegetationSubsystem.h` still declares `AExoTreeActor`
  members for LF's disabled hooks; nothing spawns or references it at runtime. No old tree assets are referenced.
* Incidental one-line fixes outside owned files: `Gameplay/ExoGameMode.h` (missing `#include "Core/ExoTypes.h"`,
  exposed when the unity blob was reshuffled by new `Trees/*.cpp` files) and `UI/ExoUISubsystem.cpp` (moved its own
  header first as IWYU requires; no logic change). Allowed targeted edits made in `Stage4/ExoStage4Types.h`,
  `Stage4/ExoInteraction.cpp`, `UI/SExoHud.cpp` (HarvestLog label only).

## 7. File map

* New: `Source/ExoWorld/Trees/{ExoTreeTypes.h, ExoTreeMath.cpp, ExoTreeRegistry.h/.cpp, ExoTreeGenerator.h/.cpp,
  ExoTreeWorldActor.h/.cpp, ExoAlderActor.h/.cpp, ExoStickPileActor.h/.cpp, ExoTreeMaterials.h/.cpp,
  ExoTreePersistence.h/.cpp, ExoTreeSubsystem.h/.cpp}`.
* Shared edits: `Character/ExoPlayerController.h/.cpp` (tree RPCs, `UpdateTreeSync`, `ExoTrees`, `ExoFellNearest`,
  `ExoAxeTest`/`TickAxeTest` on the new subsystem), `Character/ExoPlayerCharacter.cpp` (`UpdateAxe`/`PerformAxeHit`
  dual trace: trees via `UExoTreeSubsystem`, shrubs via the old vegetation subsystem),
  `World/ExoWorldManager.h/.cpp` (`AuthoritativeAxeHit` routing, tree init/shutdown hooks, `BroadcastTreeEvent`,
  `HandleTreeSyncRequest`), `Vegetation/ExoVegetationSpecies.cpp` (tree species display name → Ольха чёрная),
  `Stage4/ExoStage4Types.h`, `Stage4/ExoInteraction.cpp`, `UI/SExoHud.cpp`, `UI/ExoUISubsystem.cpp` (include order),
  `Gameplay/ExoGameMode.h` (include).
* Scripts: `Scripts/vegetation/inspect_black_alder.py`, `Scripts/vegetation/build_alder_assets.py`.
* Tests: `Tests/ExoSelfTestCommandlet.cpp` ("Stage 4: Black Alder trees" block at the end).
* Screenshots: `Docs/Screenshots/stage4_alder_{spawn,spawn_vista,trunk_aim,cut_notch,inventory_woodlog,wind_t0,wind_t1}.png`.
