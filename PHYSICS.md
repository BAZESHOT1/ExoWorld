# ExoWorld — Physics & Mining

This document describes the authoritative mining pipeline, the tool profiles, the local stability
model (detachment + roof span) and the pooled Chaos debris system. It covers the code in
`Source/ExoWorld/Mining/` and `Source/ExoWorld/Physics/`:

| File | Responsibility |
| --- | --- |
| `Mining/ExoMiningTools.h/.cpp` | Tool table, dig-op construction from a surface hit, mining time, server-side validation of client ops. |
| `Mining/ExoStabilitySolver.h/.cpp` | Pure, deterministic local stability evaluation after a dig (detached blocks + roof span). |
| `Physics/ExoDebrisField.h/.cpp` | `AExoDebrisField`: one actor owning a fixed pool of simulated Chaos fragments. |
| `Docs/PHYSICS.md` | This document. |

Units are Unreal centimetres, seconds, kilograms and radians unless stated otherwise. All positions
are world-space (`X`/`Y` horizontal, `Z` up).

---

## 1. Mining pipeline

```
Player (ExoPlayerCharacter)
  └─ trace hits terrain, accumulates power * dt against ComputeMiningTimeSeconds(material, tool)
       └─ charge complete: FExoMiningTools::MakeDigOp(tool, hit, normal, seed, seq=0)
            └─ AExoPlayerController::RequestDig -> Server RPC
                 └─ AExoWorldManager::HandleDigRequest (authority)
                      ├─ (optional) FExoMiningTools::SanitizeClientDigOp  (anti-cheat / canonical shape)
                      ├─ sample dominant + extra materials BEFORE carving
                      ├─ assign Sequence, apply dig through UExoChunkSubsystem::ApplyDigOp
                      ├─ if bEnableCollapses: UExoChunkSubsystem::EvaluateStability(op)
                      │      └─ FExoStabilitySolver::Evaluate(worldQuery, op, InstabilityRadiusCells, true, seed)
                      ├─ for each CollapseOps: force Sphere + bCollapse, assign Sequence, ApplyDigOp
                      ├─ if collapse: AExoDebrisField::SpawnCollapse(Fragments, dominant)
                      ├─ AExoDebrisField::SpawnForDig(op, dominant, extras)
                      └─ op (and collapse ops) are logged, saved and replicated to clients
```

* **Authority**: only the server applies digs and stability results. Clients receive the op log and
  replay `ApplyDigOp`; `SpawnForDig` is also called on clients for cosmetic debris using the same
  deterministic seed, so every peer sees the same fragment pattern.
* **Collapse ops are ordinary dig ops** (`Profile = Sphere`, `bCollapse = true`). They are carved,
  logged, persisted and replicated exactly like player digs. The stability solver is *not* re-run
  for collapse ops, so a roof fall cannot cascade indefinitely.
* **Open-sky pits never trigger roof collapse.** The roof check looks for solid material directly
  above the dig centre; a bowl dug down from the surface has no roof, so only detached blocks can
  collapse there.

### 1.1 Tool profiles (`FExoMiningTools::Get`)

| # | Name | Profile | Radius | Length | Power | Cooldown | Role |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | Pulse Borer | Sphere | 90 cm | 0 | 1.00 | 0.32 s | Starter tool, balanced precision sphere. |
| 1 | Wide Bore | Sphere | 135 cm | 0 | 1.30 | 0.55 s | Large sphere; destabilises soil roofs when used horizontally. |
| 2 | Tunnel Cutter | Capsule | 82 cm | 220 cm | 1.60 | 0.55 s | Capsule along the dig axis, highest power, walkable tunnel. |
| 3 | Directional Drill | Directional | 75 cm | 260 cm | 1.45 | 0.50 s | Tapered bore (rounded cone, nose radius 75 cm at the hit); narrow 1.5 m roof span, deepest reach. |

Descriptions for the HUD live in the same table (`FExoToolSpec::Description`).

Shape conventions (implemented by `FExoVoxelOps::DigShapeSignedDistanceCm`):

* **Sphere** — ball of `RadiusCm` around `Center`.
* **Capsule** — segment from `Center - Axis*Length/2` to `Center + Axis*Length/2`, radius `RadiusCm`.
* **Directional** — rounded cone centred on `Center`, length `LengthCm` along `Axis`; the head
  (`Center + Axis*Length/2`) has radius `RadiusCm`, the tail tapers to `Radius - min(0.65*R, 0.9*L)`.

### 1.2 `MakeDigOp(tool, hit, normal, seed, sequence)`

* `Axis = normalize(-SurfaceNormal)` — points from the surface **into** the solid. A zero or
  non-finite normal falls back to `(0, 0, -1)`.
* Sphere: `Center = HitPoint`.
* Capsule: `Center = HitPoint + Axis * (Length * 0.35)` (front lobe protrudes ~35 % of the length,
  the rest is buried).
* Directional: `Center = HitPoint + Axis * (Radius * 0.5)` (the nose is half a radius into the
  surface, the remaining ~185 cm reach into the rock).
* `RadiusCm`/`LengthCm`/`Profile` come from the tool spec; `Seed`/`Sequence` are copied;
  `bCollapse = false`.

### 1.3 Mining time (`ComputeMiningTimeSeconds`)

```
seconds = FExoMaterialRegistry::Get(material).Mining.MiningTimeSeconds / max(tool.Power, 0.1)
```

`Air`, `Count`, non-mineable entries, negative/non-finite times return `1e9` ("never").
Registry defaults: soil 0.45 s, sand 0.30 s, stone 1.90 s, iron 2.20 s, copper 2.40 s, gold 3.10 s,
silver 2.60 s, uranium 3.50 s, cobalt 2.90 s, philonite 4.00 s (at power 1.0; data assets may
override them at boot via `LoadDataAssetOverrides`).

### 1.4 Client op validation (`SanitizeClientDigOp`)

Returns `true` and a canonical `OutOp` on success; on failure returns `false`, writes a
human-readable message to `OutError` (when provided) and clears `OutOp`.

| Check | Rule |
| --- | --- |
| Tool index | must be `0..NumTools()-1`. |
| Finite values | `Center`, `Axis`, `RadiusCm`, `LengthCm`, eye, `MaxRangeCm` must be finite. |
| Profile | raw `Profile` byte must equal the selected tool's profile exactly (no clamping of 3..255). |
| Radius | `0 < RadiusCm <= spec.RadiusCm * 1.06`; anything larger is rejected. |
| Length | Sphere: client `LengthCm` must be `<= 1` (canonicalised to 0). Capsule/Directional: `0 < LengthCm <= spec.LengthCm * 1.08`. |
| Axis | `|Axis|² >= 0.25` (rejects zero / near-zero), then normalised to unit length. |
| Range | `dist(Center, Eye) <= max(MaxRangeCm, 0) + spec.RadiusCm` (squared distance, 3D). |
| Output | `Center` (net-quantised), unit `Axis`, **server-spec** `RadiusCm`, `LengthCm`, `Profile`; `Seed` and `Sequence` preserved; `bCollapse` forced to `false` (clients can never claim a collapse). |

The shape dimensions in the accepted op are always the server-authored spec values, so a client
cannot gain reach from a smaller/larger radius; small deviations inside the tolerance are accepted
only to absorb float/quantisation drift.

---

## 2. Stability model (`FExoStabilitySolver::Evaluate`)

The solver is a pure function of `(World, DigOp, InstabilityRadiusCells, bEnableCollapses, EvalSeed)`
and is called by the server after the dig has been carved (`UExoChunkSubsystem::EvaluateStability`).
It is a lightweight *local* geotechnical heuristic, not a stress simulation.

### 2.1 Sampling lattice

* Cell size **75 cm**, world-aligned: cell centres sit at `(k + 0.5) * 75 cm`. The region is centred
  on the cell whose centre is nearest to `DigOp.Center` (within 37.5 cm).
* Radius in cells `R = clamp(max(3, InstabilityRadiusCells), 3, 7)`, region `N = 2R + 1` cells per
  axis (default `InstabilityRadiusCells = 4` → 9³ = 729 cells, ±300 cm around the dig; `R = 6` →
  13³ = 2197 cells).
* Each cell centre is sampled with `World.IsSolidAtCm`; solid cells also record
  `World.GetMaterialAtCm` (unknown/Air material on a solid sample is treated as Stone).
* Per-column top solid cell (`ColumnTop`) is recorded during sampling; it defines which air cells
  are *roofed*.
* Storage is fixed-size stack arrays (`15³ = 3375` cells max, ≈ 20 KB) — no heap allocations in the
  solver itself.

### 2.2 A) Detached components (connectivity)

1. 6-neighbour flood fill over solid lattice cells.
2. A connected solid component is **detached** when it does **not** touch the outer boundary of the
   lattice, has at least **2 cells**, and does not exceed **60 %** of the region's cells.
3. `DetachedCells` accumulates the cell count of every detached component found.
4. Up to **6 components** are converted into collapse ops; the total number of collapse ops from
   this stage is capped by the global limit of **12**.
5. Each component is clustered into `K = 1` (≤ 6 cells), `2` (≤ 14 cells) or `3` (larger) clusters
   with deterministic farthest-point seeding, then one Sphere collapse op per non-empty cluster:
   * centre = cluster centroid (net-quantised),
   * radius = `clamp(maxDistFromCentroid + 0.7 * 75, 0.85 * 75, 1.9 * 75)` = 64..142 cm,
   * `bCollapse = true`, `Profile = Sphere`, `Length = 0`, seed derived from `EvalSeed`.
6. Fragment hints: up to 5 evenly spaced cells per component (max 18 in total), jittered by
   ±0.18 cell, material from the cell, `Scale` in 0.70..1.35 (multiplier used by `SpawnCollapse`).

If any detached component produced ops, the result is finalised immediately with
`Reason = "Detached block"`; the roof check is skipped for that evaluation.

### 2.3 B) Roof span

If no detached block was found (and `bEnableCollapses` is true):

1. **Roof material**: first solid lattice cell straight above the dig centre (searching upward from
   the centre cell) gives the roof material; `ThresholdMeters = FExoMaterialRegistry::Get(roof)`
   `.Physical.SupportSpanMeters` (fallback 4.5 m, clamped 0.3..60 m if the data is broken). If no
   solid is found in the column the dig is open to the sky: **no roof collapse** (reported span 0,
   reported threshold = stone's reference value).
2. **Roofed air footprint**: for four candidate horizontal layers (`centerZ - 1, 0, +1, +2` cells)
   the solver builds the air cells that have solid material above them in the same column, then
   4-neighbour flood-fills from the roofed air cell nearest to the dig centre. Layers open to the
   sky are ignored, so pits and cliff faces do not flood the measurement. The layer with the widest
   refined span defines the roof axis, footprint centroid and extents. The footprint extent
   (long axis) is used only to distribute multiple roof-fall spheres.
3. **Span axis**:
   * If the dig axis has a horizontal component `>= 0.35` (horizontal tunnels, wall digs), the span
     is measured **perpendicular to the tunnel axis, in the horizontal plane**. The tunnel length
     is a supported arch direction, not a span.
   * Otherwise (vertical digs / bores into floors) the span is the wider horizontal footprint axis.
4. **Span value**: a fine march along the span axis straight through `DigOp.Center` in ~2.34 cm
   steps (1/32 cell) in both directions until the first solid sample; the boundary is taken as the
   midpoint between the last air and first solid probe. Accuracy ≈ ±1.2 cm per side, independent of
   lattice alignment, and automatically includes neighbouring digs merged into the same opening.
   Each side is capped at `R * 75 cm`, so huge caverns/ledges saturate at `2 * R * 75 cm`
   (R = 4 → 6.0 m, R = 3 → 4.5 m, R = 7 → 10.5 m). Reported for every evaluation:
   `SpanMeters`, `ThresholdMeters`, `FocusCm = DigOp.Center`.
5. **Trigger**:
   * `span > threshold` → collapse guaranteed.
   * `0.85 * threshold < span <= threshold` → deterministic slow-failure roll: 5 % probability
     using a hash of `(EvalSeed, quantised dig centre)` (a heavily loaded roof occasionally gives
     way a little early; a load below 85 % never does).
   * Otherwise stable.
6. **Roof-fall ops** (all `bCollapse = true`, `Profile = Sphere`, `Length = 0`, `bCollapse = true`):
   * count `1`, `2` if `span > 1.35 * threshold`, `3` if `span > 1.80 * threshold`;
   * radius = `clamp((0.62 - 0.07*i ± 0.05) * span/2, 70, 220)` cm (factor stays inside 0.45..0.75
     of the span radius);
   * centres are placed along the **roof axis** (the long axis of the footprint: tunnel direction
     for horizontal tunnels, the shorter footprint axis for vertical digs) around the centroid,
     clamped inside the footprint extent, at height `cavityTop + 0.3 * radius` where `cavityTop`
     is the mid-plane between the highest air cell and the roof cell above the dig centre;
   * the candidate centre is checked with `World.IsSolidAtCm`; if it is not in solid roof material
     it is nudged upward in 0.3-cell steps (up to 6) and then downward (up to 3), and the op is
     skipped if no solid roof is found;
   * **never carves below the dig centre**: the final centre is raised so that
     `centerZ - radius >= digCenterZ + 2 cm`;
   * fragment hints: `clamp(4 + 2 * numOps, 4, 10)` points spread across the roofed footprint,
     dropped 0.15..0.60 cell below `cavityTop`, material taken from the immediate solid cell above
     that footprint cell, `Scale` 0.85..1.75.
   * `Reason = "Roof collapse"`.

### 2.4 Return values and `bEnableCollapses = false`

* `bCollapseTriggered`, `Reason` (`""`, `"Detached block"`, `"Roof collapse"`), `CollapseOps`,
  `Fragments`, `DetachedCells`, `SpanMeters`, `ThresholdMeters`, `FocusCm`.
* With `bEnableCollapses = false`: no detached scan, `CollapseOps`/`Fragments` empty,
  `bCollapseTriggered = false`, `Reason` empty; `SpanMeters`, `ThresholdMeters`, `FocusCm` are still
  reported for HUD/debug.

### 2.5 What the player has to dig to trigger a collapse

With the registry defaults (`SupportSpanMeters`: sand 1.60, soil 2.40, stone 4.80, copper 5.10,
silver 5.20, cobalt 5.35, gold 5.50, uranium 5.70, iron 5.00, philonite 6.00; rounded values read
from `ExoMaterialRegistry.cpp`), measured spans of single digs that have solid roof above them:

| Tool | Measured span | Sand 1.60 | Soil 2.40 | Stone 4.80 | Ores 5.0..6.0 |
| --- | --- | --- | --- | --- | --- |
| 0 Pulse Borer (Sphere r 90) | 1.80 m | collapse | stable | stable | stable |
| 1 Wide Bore (Sphere r 135) | 2.70 m | collapse | **collapse** | stable | stable |
| 2 Tunnel Cutter (Capsule r 82) | 1.64 m | collapse | stable | stable | stable |
| 3 Directional Drill (cone r 75) | 1.50 m | stable | stable | stable | stable |

Consequences:

* **Surface pits dug down from the sky never collapse by roof span** (no roof). Only roofed digs
  (tunnels into walls/hills, digs under an overhang or inside a cave) count.
* **Sand** is treacherous: every sphere/capsule tool exceeds 1.6 m, so a horizontal sand tunnel
  collapses on every cut. The Directional Drill (1.5 m) is the only tool that advances a sand
  tunnel safely.
* **Soil** tolerates Pulse Borer, Tunnel Cutter and Directional Drill tunnels (1.5–1.8 m < 2.04 m
  early-failure band); the Wide Bore (2.70 m) brings the roof down. A tunnel can be widened into a
  room: two Wide Bores side by side across the span (~4.2 m) collapse with 2 roof ops.
* **Stone and ores** are stable for every single dig (and none reaches the 85 % early-failure band:
  4.08 m in stone, 4.25–5.10 m in ores). To break stone you must **merge cavities across the span
  direction**: three Wide Bores side by side (~5.7 m) exceed stone, iron, copper, silver, cobalt and
  gold; uranium (5.70) and philonite (6.00) need a fourth bore or a wider room (4 bores ≈ 7.0 m →
  2 roof ops). Three Wide Bores in a row *along* the tunnel axis do not widen the span — the roof
  strip still spans ~2.7 m across the tunnel. A cavern naturally wider than the roof material's
  support span is treated as unstable as soon as a dig is made inside it (the span saturates at
  `2 * R * 75 cm`); raise `InstabilityRadiusCells` for bigger rooms, or set it to 3 (4.5 m cap) to
  make stone never collapse.
* **Detached blocks** need a solid island completely surrounded by air within the sampled
  neighbourhood (`R * 75 cm`, default 300 cm) that does not reach the lattice boundary: e.g. cut a
  ring of air around a core with four bores, or carve around a pillar from all sides. The island
  must be at least 2 air-separated cells (≈ 150 cm structure) and at most 60 % of the sampled
  cells. Cutting around a 1-cell pillar: a single 75 cm cell is *not* detached (minimum 2 cells);
  leave a 2–3 cell pillar and remove every solid path from it to the surrounding rock within 3 m.
* Collapses in the 85–100 % band (e.g. three Wide Bores in a line at ~4.2 m in stone) only happen
  on the 5 % early-failure roll, which is deterministic per `(EvalSeed, dig centre)`.

### 2.6 Determinism and limits

* No time, RNG state, pointer values or floating-point order dependence: every random choice is an
  integer hash (`ExoHashMix`/`ExoHashCombine`) of `EvalSeed`, the quantised dig centre and cell
  indices. The same inputs always yield bit-identical results.
* Hard limits: 12 collapse ops per evaluation (6 components × 1..3 clusters, or up to 3 roof ops),
  18 detached fragment hints (5 per component), 10 roof hints, region radius 3..7 cells.
* Known simplifications: no stress/strain or progressive weakening; only the first roof solid above
  the dig centre sets the threshold; the span line is not re-checked for "roofed" cells along its
  path (an opening sideways into a cliff saturates at the cap and is treated as a wide span);
  collapse ops are not re-evaluated.

---

## 3. Debris field (`AExoDebrisField`)

One actor (`AExoDebrisField`, spawned once by `AExoWorldManager::EnsureDebrisField`) owns a fixed
pool of `UStaticMeshComponent`s. No actor or component is created per fragment.

### 3.1 Construction and pool setup

* Constructor: `PrimaryActorTick.bCanEverTick = true`, tick group `TG_PrePhysics`, a movable
  `USceneComponent` root, `SetCanBeDamaged(false)`.
* `Initialize(MaxFragments, MaterialBySlot)`:
  * `Capacity = clamp(MaxFragments, 8, 256)` (settings default `MaxActiveFragments = 80`).
  * `MaterialBySlot` is copied into a lookup table indexed by `EExoMaterial` (0..Count-1);
    `FindSlotMaterial` falls back to the Stone slot, then to the first non-null material.
  * Meshes: tries `/Game/Meshes/SM_RockChunk_0`, `_1`, `_2` (quiet load, missing ones are skipped);
    if none exist it falls back to `/Engine/BasicShapes/Icosahedron` → `Sphere` → `Cube`.
  * For each pool index: `NewObject<UStaticMeshComponent>(this)`, `Movable`,
    `AttachToComponent(Root, KeepRelativeTransform)`, default mesh, `SetSimulatePhysics(false)`,
    collision disabled, overlaps off, hidden, `RegisterComponent()`. The slot is pushed on
    `FreeList`; `ActiveCount = 0`.
  * Calling `Initialize` again tears the old pool down first (`DestroyComponent`).
* Inert pooled state: `CollisionEnabled::NoCollision`, `SetSimulatePhysics(false)`,
  `SetVisibility(false)`, `SetHiddenInGame(true)`, `SetGenerateOverlapEvents(false)`.

### 3.2 Activating a fragment (`ActivateSlot`)

1. Sanitise material (Air/Count → Stone) and read `DensityKgM3` from the registry (fallback
   2600 kg/m³).
2. Mesh variation: `RockMeshes[slotIndex % meshCount]` (only re-set when it changes). Material:
   `FindSlotMaterial(material)`.
3. Physics off, collision off, teleport to spawn location with a random orientation
   (`TeleportPhysics`), set non-uniform world scale, show the component.
4. Collision (`QueryAndPhysics`, object type `ECC_PhysicsBody`, all channels Block) with these
   overrides:

   | Channel | Response | Reason |
   | --- | --- | --- |
   | `ECC_Visibility` | Ignore | Traces/line-of-sight ignore debris. |
   | `ECC_Camera` | Ignore | Camera collision ignores debris. |
   | `ECC_WorldStatic` | Ignore | Mining surface traces trace `WorldStatic`; they must never hit flying rocks. |
   | `ECC_GameTraceChannel1` (custom "Mining") | Ignore | Same, when the mining channel is used explicitly. |
   | everything else (`Pawn`, `PhysicsBody`, `WorldDynamic`, `WorldStatic` as object, …) | Block | Characters, physics props and debris collide with each other and terrain. |

   Overlaps and hit notifications are disabled. The default `BodyInstance` body setup (simple
   collision / convex of the static mesh) is used as-is.
5. Mass: `clamp(DensityKgM3 * V, 4, 600)` kg with `V = 4/3 π (0.5 m · sx)(0.5 m · sy)(0.5 m · sz)`
   for an ellipsoid whose native semi-axis is `GBaseMeshRadiusMeters = 0.5 m` (engine sphere radius
   50 cm; authored rock chunks are expected to be ~1 m across).
6. Damping: linear 0.35 s⁻¹ / angular 1.10 s⁻¹ for rock, linear 0.75 / angular 1.85 for soil and
   sand (softer, heavier damping).
7. `SetEnableGravity(true)` → `SetSimulatePhysics(true)` → set linear & angular velocity →
   `WakeAllRigidBodies()`. Velocities are applied **after** enabling simulation so the physics body
   exists.
8. Slot bookkeeping: `Material`, `SpawnTime = WorldTime`, `Lifetime = clamp(time, 0.5, 600)`,
   `bActive = true`; `ActiveCount` increments only if the slot was inactive.

Chaos handles sleeping; sleeping fragments stay in the pool until their lifetime expires, so they
are still available as static obstacles without CPU cost.

### 3.3 Slot acquisition (`AcquireSlot`)

1. Pop from `FreeList` (LIFO) until a valid inactive slot is found.
2. Safety net: scan for any inactive slot.
3. Pool full: **steal the oldest active fragment** (`SpawnTime` minimum; ties are broken in
   round-robin order starting at `NextRoundRobin`). The stolen slot stays active, so `ActiveCount`
   is unchanged and never exceeds `Capacity`.
4. `NextRoundRobin` advances past the acquired slot.

### 3.4 `SpawnForDig(Op, DominantMaterial, ExtraMaterials)`

* RNG: `FRandomStream` re-seeded from `Op.Seed`, `Op.Sequence` and the quantised `Op.Center`
  (`ExoDebrisSeedForDig`, hash-mixed). Same op → same fragments on server and clients.
* Fragment count: `clamp(1 + round(RadiusCm / 70) + FragmentsPerDig, 2, 6)` where
  `FragmentsPerDig` comes from the dominant material (soil 3, sand 4, stone 3, ores 2–3, default
  data). Pulse/Tunnel/Directional → 5, Wide Bore → 6 with registry defaults.
* Material: dominant, except spawn indices 2, 4, … (when extras exist) cycle through
  `ExtraMaterials` (Air/Count and duplicates of the dominant are skipped).
* Position: `Op.Center + OutDir * U(0.18, 0.55) * RadiusCm`, where
  `OutDir = normalize(randomUnit * 0.75 + (-Axis) * 0.90 + (0,0,0.40))` — a random spray biased out
  of the hole toward the cavity side and upward. Spheres/capsules/directional drills therefore
  throw debris back toward the miner.
* Linear velocity: `OutDir * U(120, 320) * speedScale + Z * U(80, 200) * speedScale + (-Axis) * 60`
  cm/s. `speedScale` = 0.65 for soil/sand, 1.10 for ore/crystal, 1.0 for rock.
* Angular velocity: random axis, `U(120, 600) * speedScale` deg/s converted to rad/s.
* Size: physical radius `U(0.07, 0.17) m * (RadiusCm / 90) * FragmentScale` (clamped 3..45 cm),
  mesh uniform scale = `2 * radius / 1 m` (native mesh 1 m diameter), multiplied by non-uniform
  shape factors `(1.0, U(0.72, 1.10), U(0.60, 1.00))`.
* Lifetime: `UExoWorldSettings::FragmentLifetimeSeconds` (default 22 s, clamped 3..180) ×
  `U(0.85, 1.15)` per fragment.
* Every RNG draw is sequenced into a named local first, so results do not depend on argument
  evaluation order across compilers.

### 3.5 `SpawnCollapse(Hints, DominantMaterial)`

* Uses at most `min(Hints.Num(), 8, Capacity)` hints.
* Deterministic seed from the first hint position, hint count and first hint material.
* Each fragment: hint location + jitter (±22 cm XY, ±14 cm Z); material = hint material (Air/Count
  → dominant); chunk radius `clamp(U(0.12, 0.30) m * FragmentScale * (0.75 + 0.35 * clamp(hint.Scale,
  0.5, 2)), 0.08, 0.42) m`; shape factors `(0.70..1.05, 0.60..0.95)`; velocity =
  `normalize(randomUnit * 0.55 + (0,0,-0.85)) * U(80, 260) * (0.7 if soft) + (0,0,-40)` cm/s
  (falls down and out of the roof); angular velocity 90..360 deg/s; lifetime
  `(FragmentLifetime + 2 s) * U(0.90, 1.20)`.
* Recycles the oldest active fragments automatically when the pool is full.

### 3.6 Per-frame and lifecycle API

* `Tick(DeltaSeconds)`: `WorldTime += min(DeltaSeconds, 0.5)` (pause/debugger hitches do not wipe
  the pool; negative/NaN deltas ignored). Active slots with
  `WorldTime - SpawnTime > Lifetime` are deactivated: physics off, collision off, hidden, slot
  back on `FreeList`, `ActiveCount--`. Work is O(pool) ≤ 256, trivially skipped when
  `ActiveCount == 0`.
* `CullDistant(FocusCm, MaxDistanceCm = 6500)`: deactivates active fragments farther than
  `MaxDistanceCm` from the focus (the manager calls it with 7500 cm). O(pool).
* `RecycleAll()`: deactivates everything, resets `ActiveCount`, `NextRoundRobin`, rebuilds
  `FreeList` as `0..N-1`. Called on world reset (`AExoWorldManager`).
* Getters: `GetActiveCount()`, `GetPoolSize()`, `GetPoolCapacity()`.

---

## 4. Limits and tuning knobs

| Knob | Where | Default | Effect |
| --- | --- | --- | --- |
| Tool radius/length/power/cooldown | `Mining/ExoMiningTools.cpp` tool table | see §1.1 | Mining speed, cavity size (span), cooldown |
| `bEnableCollapses` | `UExoWorldSettings` (config) | `true` | Master switch for detached + roof collapses; diagnostics still computed |
| `InstabilityRadiusCells` | `UExoWorldSettings` (config) | `4` | Sample radius (clamped 3..7). Larger = bigger room spans before saturation, more cost; 3 caps spans at 4.5 m (stone never roof-collapses) |
| Material `Physical.SupportSpanMeters` | Material registry / Data Assets | sand 1.6, soil 2.4, stone 4.8, ores 5.0–6.0 | Roof span threshold per roof material |
| Material `Physical.DensityKgM3`, `Mining.FragmentScale`, `Mining.FragmentsPerDig` | Material registry / Data Assets | see `ExoMaterialRegistry.cpp` | Debris mass, size, count |
| `MaxActiveFragments` | `UExoWorldSettings` | `80` | Pool capacity (clamped 8..256) passed to `Initialize` |
| `FragmentLifetimeSeconds` | `UExoWorldSettings` | `22` | Debris lifetime in seconds (clamped 3..180 in the debris actor) |
| `InteractRangeCm` | `UExoWorldSettings` | `520` | Passed as `MaxRangeCm` to `SanitizeClientDigOp`; range limit = value + tool radius |
| Early-failure chance | `GEarlyRoofFailureChance` in `ExoStabilitySolver.cpp` | `0.05` | Collapse probability when span is 85–100 % of threshold |
| Solver constants | anonymous namespace in `ExoStabilitySolver.cpp` | cell 75 cm, ops ≤ 12, components ≤ 6, hints ≤ 18/10, detached ≤ 60 % | Performance/behaviour bounds |
| Debris constants | anonymous namespace in `ExoDebrisField.cpp` | `GBaseMeshRadiusMeters = 0.5`, speed ranges, damping, base radii | Tune debris feel and mass |
| Debris meshes | `/Game/Meshes/SM_RockChunk_0..2` | engine sphere fallback | Any mesh with simple collision works; author at ~1 m diameter for correct mass/visual density |

---

## 5. Performance notes

* **Solver** (synthetic benchmark with a trivial query implementation, MSVC 14.44, x64 release-like
  build): R=3 0.02 ms, R=4 0.05 ms, R=5 0.11 ms, R=7 0.18 ms per evaluation. Query counts at the
  default R=4: 729 `IsSolidAtCm` (lattice) + `GetMaterialAtCm` for solid cells + ≤ 256 centre-line
  span probes + ≤ 24 coarse boundary probes per layer (4 layers) + a handful of roof-search probes.
  Real chunk queries are trilinear SDF samples (loaded chunks) or generator field samples (streaming
  boundary), so expect a few tenths of a millisecond at R=4; R=7 is ≈ 4.6× the lattice cost. The
  solver is only called once per authoritative dig on the server.
* **Debris**: no per-fragment actor/component creation. `ActivateSlot` does a constant number of
  UObject/physics calls plus one teleport; `Tick`/`CullDistant`/`RecycleAll` are O(pool) with early
  outs; `AcquireSlot` is O(1) amortised and O(pool) only when the pool is full. Chaos sleeps
  resting bodies; until a fragment sleeps, each active body is a convex dynamic rigid body —
  keep `MaxActiveFragments` ≤ 128 on low-end targets.
* **Rendering**: components are hidden (`SetVisibility(false)` + `SetHiddenInGame(true)`) when
  inactive; no shadow/visibility cost until reused.

---

## 6. Future option: Chaos Geometry Collections

The current design (pooled convex static-mesh rigid bodies) is cheap, deterministic and works
without any authored fracture assets. For larger set-piece collapses a Chaos Geometry Collection
could be added *alongside* the pool:

* Author (or generate offline) a fractured rock/soil slab mesh (e.g. `GC_RockSlab`, 2–4 m, 12–24
  convex pieces) and spawn a `AGeometryCollectionActor` at large roof collapses
  (`CollapseOps.Num() >= 2 && RadiusCm >= 140`) instead of the single-sphere carve + pooled chunks.
* On the server, apply the damage/impulse event at the roof op centre (`GeometryCollectionComponent`
  `ApplyExternalStrain`/`CrumbleActiveClusters` or a field) so pieces detach in Chaos; replicate the
  event. Cluster unions (Chaos `FClusterUnion`) can hold the roof together until support is lost.
* Geometry Collections cannot be pooled trivially (each fracture state is a UObject + physics
  proxy); cap concurrent instances (e.g. 4) and destroy them after the debris lifetime, then put a
  few pieces back into the existing `AExoDebrisField` pool.
* Keep the current pooled path for all regular dig debris and small collapses; GCs are heavier
  (cooking, memory, replication) and less predictable on low-end hardware. The solver output
  (`CollapseOps`, `Fragments`, `Reason`, radius) already carries everything a GC spawner needs.

---

## 7. Verification

* `Mining/ExoMiningTools.cpp`, `Mining/ExoStabilitySolver.cpp` and `Physics/ExoDebrisField.cpp`
  were compiled warning-free with MSVC 14.44 (`/std:c++20 /W4`) against a minimal mock of the used
  UE API and exercised with 98 + 321 assertions covering tool specs, mining times, validation
  accept/reject cases, solver behaviour (open-sky pits, tunnels in stone/soil/sand, Wide Bore in
  soil/stone, merged bores in stone, large room, detached island, `bEnableCollapses=false`,
  determinism, benchmark) and debris pooling (constructor, capacity clamps, mesh/material fallback,
  activation collision/mass/damping/velocity, determinism, soil damping and mass, slot expiry,
  age-based stealing without exceeding capacity, collapse spawning, distant culling, recycling,
  uninitialised safety).
* Full Unreal Build Tool compilation and the `ExoSelfTest` commandlet are run by the integrator.
  Note: `Tests/ExoSelfTestCommandlet.cpp` currently evaluates the solver with the dig at
  `BoundaryPoint` (≈ 39 m away from, and 15 m above, the analytic cavity), so the local solver sees
  only open air there and correctly reports no collapse. The self-test query/dig needs to describe
  a roofed cavity around the trigger op for that check to pass (see report).

---

## Integrator update — verified behaviour (final Stage 1)

* **World is Z-up.** `FExoDigOp::Axis` points into the solid; sphere/capsule/directional conventions in `ExoVoxelData.cpp` are unchanged by the axis convention. The manager/character use world X/Y horizontal, Z vertical.
* **Unit/headless verification.** `ExoSelfTest` (43 checks, 0 failures) covers the stability solver on an enclosed cavity: `Roof collapse`, span 8.4 m vs stone threshold 4.8 m, 2 collapse spheres. All four tools sanitize correctly.
* **In-game verification.** Manual/automated runs confirmed: continuous LMB digging soil → stone, mesh + collision rebuild in the same frame, debris pool active (`frags 15/80`, HUD active/pool), pits maintained under the player, character walking/falling into the excavated pit and standing on the updated collision. Digging a large *open-sky* pit intentionally produces no roof collapse (the solver's roof model requires a roof; open pits report span 0). Roofed tunnels/cavities obey the thresholds documented above.
* **Debris visuals.** `AExoDebrisField` currently falls back to `/Engine/BasicShapes/Sphere` because `/Game/Meshes/SM_RockChunk_0..2` were not authored in Stage 1. Fragments therefore look like smooth textured pebbles rather than faceted rocks; the pool/mass/damping/lifetime logic is complete and ready for authored chunk meshes.
* **Collision timing.** Digs rebuild collision synchronously on the authoritative side; network clients rebuild after a confirmed batch. `RefreshAllChunkCollision()` handles primed chunks after the physics scene comes up (see VOXEL_ENGINE.md).
