# ExoWorld Voxel / SDF Engine Notes

Owner: Agent 2 (Voxel/SDF Engine). Code lives in `Source/ExoWorld/Voxel/`:

| File | Purpose |
|---|---|
| `ExoVoxelData.h/.cpp` | Dense per-chunk SDF + material grid, world-space queries, dig shapes (`FExoVoxelOps`) |
| `ExoMeshTypes.h/.cpp` | `FExoMeshSection`, `FExoMeshBuffers` (reset/ctor), `FExoMeshBuildStats` |
| `ExoChunkMesher.h/.cpp` | Surface Nets + QEF mesher with LODs, materials, AO, skirts |
| `ExoChunkMeshComponent.h/.cpp` | `UExoChunkMeshComponent` (ProceduralMeshComponent subclass) render + collision wrapper |

Everything is deterministic (no RNG, no thread-local state, no order-dependent containers in the
output path) so chunks can be meshed on worker threads and uploaded on the game thread.

---

## 1. Algorithm choice: Marching Cubes vs Dual Contouring / Surface Nets

| | Marching Cubes (and marching tetrahedra) | Surface Nets / Dual Contouring (used) |
|---|---|---|
| Vertices | 1 per sign-changing **edge** (shared via edge hash) | 1 per sign-changing **cell** |
| Triangles | ~3-6 per surface cell; 2-5x more triangles than dual methods, slivers common | 1 quad per sign-changing **grid edge** (~2 per surface cell) |
| Sharp features | Rounds every edge/corner (vertices only on edges) | Vertex is placed anywhere in the cell, so creases can be recovered from Hermite data |
| Normals | From interpolated SDF gradient | Same, plus gradients at edge crossings feed the QEF |
| Chunk boundaries | Every chunk must hash/dedup edge vertices and stitch 2-3 cells across borders | Vertex is owned by a cell; cell data lives in a shared lattice - one ghost cell ring gives bit-identical seam geometry |
| Output size | 2-5x larger vertex/index/phys-mesh data | Compact, physics cooks faster |

**Chosen variant:** *Surface Nets with QEF vertex refinement* (a regularised Dual Contouring without
topology ambiguity resolution): one vertex per sign-changing cell, one quad per sign-changing grid
edge. Surface Nets' mass point alone rounds features; the QEF step restores them.

### 1.1 Cell vertex (per sign-changing coarse cell)

Input: the 8 corner SDF values (cm) and materials of the cell only.

1. **Hermite data**: for each of the 12 edges with a sign change, find the zero crossing
   `p = a + t (b - a)`, `t = Va / (Va - Vb)`, and the normal `n = normalize(grad F(p))` of the cell's
   trilinear interpolant at `p` (analytic gradient of the trilinear polynomial, see
   `TrilinearGradient`). For the 8 corners `c = ix + 2 iy + 4 iz`:
   `dF/dx = (1-y)(1-z)(V1-V0) + y(1-z)(V3-V2) + (1-y)z(V5-V4) + yz(V7-V6)` (cyclic for y, z).
2. **Mass point**: average of all edge crossings.
3. **QEF**: minimise `sum_i (n_i . (x - p_i))^2 + lambda |x - mass|^2`, i.e. solve the symmetric 3x3
   system `(sum n n^T + lambda I) x = sum n (n . p) + lambda * mass` with
   `lambda = 0.05 * numPlanes / 3` (about 5% pull towards the mass point). Solved in closed form via
   cofactors; singular / non-finite systems fall back to the mass point.
4. **Clamp** the vertex to `[0.001, 0.999]^3` of the cell (Dual Contouring vertices must stay
   inside their cell; this also keeps the AO/normal lookups inside the cell neighbourhood).
5. **Normal**: normalised in-cell trilinear gradient at the final vertex position. Fallbacks in
   order: gradient at the mass point -> Newell normal of the cell's crossing polygon oriented from
   the solid-corner centroid to the air-corner centroid -> solid/air centroid direction -> +Z.
6. **Material**: majority vote of the solid, non-Air corners; ties go to the material of the corner
   with the most negative SDF (deepest solid). If no solid corner has a material (inconsistent
   input) the deepest non-Air corner is used, Stone as last resort. Air never becomes a vertex
   material.
7. **AO** (vertex colour R) and **micro variation** (G) and **ore flag** (B): see section 1.3.

Because step 1-6 only read the 8 corners, a cell computed as a *ghost* by chunk A is bit-identical to
the same cell computed as *owned* by chunk B (same corner int16 values -> same float math, same
order). This is what makes LOD 0 seams exact (no cracks, no shading seams).

**Accuracy** (measured on the prototype, 1 m voxels): sphere radius ~5 m mean surface error ~3 cm,
max ~5 cm (mass point only: mean ~4.2 cm, max ~6.7 cm). A sharp box corner is reconstructed within
~0.3 voxel (in-cell gradients smear a 90 degree corner; mass point was ~0.5 voxel off). Error scales
linearly with voxel size.

### 1.2 Quad emission and winding

* For each grid vertex `(i, j, k)` owned by the chunk (`i,j,k in [0, M-1]`, see section 3) and each
  axis `a in {X,Y,Z}`: if the SDF sign of the near node (solid = `Sdf < 0`) differs from the far
  node `(i,j,k) + e_a`, the edge is a surface crossing and produces one quad from the four cells
  around the edge.
* Perpendicular axes are cyclic: `b = (a+1)%3`, `c = (a+2)%3`. Quad corners are the cells
  `V(b-,c-), V(b-,c+), V(b+,c+), V(b+,c-)`, where `+` means the cell index equals the node index
  and `-` means node index - 1.
* Winding: Unreal front faces are **clockwise seen from the front**; for a triangle `(A,B,C)` the
  visible side is `cross(C-A, B-A)`. The +`a`-facing order is
  `V(b-,c-) -> V(b-,c+) -> V(b+,c+) -> V(b+,c-)` (verified algebraically and in the prototype).
  If the near node is solid and the far node is air, air lies on the +a side -> keep that order;
  otherwise emit the reversed order `0,3,2,1`. Triangles: `(q0,q1,q2)` and `(q0,q2,q3)`.
  Result: every front face points towards air (positive SDF).
* **Tooling note**: the `FProcMeshTangent`/normal streams use `cross(C-A, B-A)`, not
  `cross(B-A, C-A)`. `KismetProceduralMeshLibrary::GenerateBoxMesh` (the PMC reference box) pairs
  the +Z top face with triangles whose `cross(B-A, C-A)` is -Z, and
  `UProceduralMeshComponent::GetPhysicsTriMeshData` sets `bFlipNormals = true` to convert PMC
  winding into the physics convention (ChaosCooking.cpp: physics wants the opposite of the rest of
  UE). So any external winding check must use `cross(C-A, B-A)` to get the visible/outward side;
  e.g. `Tests/ExoSelfTestCommandlet.cpp` currently accumulates `CrossProduct(B - A, C - A).Z` and
  therefore sees the negated value for this (correct) mesh.
* **Material per triangle**: majority vote of the three cell-vertex materials
  (`(MB == MC) ? MB : MA`; three-way ties go to A). The triangle goes to that material's section.
  Vertices are shared inside a section through a slot -> section-local index map; a vertex used by
  triangles of two different majority sections is duplicated into both sections (never per tri).
* Degenerate triangles (doubled area length^2 <= 1e-4 cm^2) are dropped before anything is emitted.
* Sections are indexed by `EExoMaterial` (0..10). Section 0 (Air) is always empty. All-air and
  all-solid chunks have a fast path (sign scan of owned coarse samples) that returns zero triangles
  without touching physics or render data.

### 1.3 Vertex attributes

| Stream | Content |
|---|---|
| Position | World cm (`FVector`, double). Ghost/owned cells use the same integer lattice, so values match exactly. |
| Normal | Unit, towards air (see 1.1 step 5). |
| Tangent | `FProcMeshTangent(cross(up, normal), false)` with `up = (0,0,1)` unless `|n.z| >= 0.9`, then `(1,0,0)`. Orthonormal, `bFlipTangentY = false`. |
| UV0 | Local chunk position normalised: `((x - origin.x) / chunkSize, (z - origin.z) / chunkSize)`. Ghost-ring vertices can be slightly outside [0,1]. Fallback only - materials are triplanar / world aligned. |
| Color.R | Ambient occlusion in `[0.35, 1]`. |
| Color.G | Deterministic micro variation in `[0, 1]`: hash of the world position quantised to 0.25 cm. |
| Color.B | `1` for ore materials (Iron, Copper, Gold, Silver, Uranium, Cobalt, Philonite), else `0` (sparkle mask). |
| Color.A | `1`. |

**Ambient occlusion** is SDF based: the coarse node lattice (cm) is sampled at
`p + n * d` for `d = {0.40, 0.85, 1.40, 2.00}` coarse voxels with weights `{0.40, 0.30, 0.20, 0.10}`
(trilinear, clamped to the grid), relative to the SDF value at `p`:
`occ = sum w_i * max(0, d_i*voxel - (sdf(p + n d_i) - sdf(p)))`, `AO = clamp(1 - 2.5 * occ / voxel, 0.35, 1)`.
Flat ground, spheres and convex edges stay at ~0.95-1.0; concave creases, cave pockets and narrow
tunnels darken towards 0.35-0.6. `Out.Bounds` is an `FBox` over all emitted vertices (including skirts).

### 1.4 Skirts (LOD > 0)

For `LOD > 0` with `bAddSkirts = true` the mesher adds hidden skirt quads:

* Collect the main triangles (global cell-slot triples) and count how often each undirected
  vertex-pair edge is used. Edges with count 1 are open boundary edges (chunk border seams).
* For each such directed boundary edge `A -> B` of a front-facing triangle in section `S`: append
  extruded copies `A' = A - N_A * drop`, `B' = B - N_B * drop` (same material section, normal, UV,
  colour, tangent) and triangles `(B, A, A')`, `(B, A', B')`. The quad continues the surface across
  the boundary edge, so its front side faces away from the chunk interior (outward / towards air).
  Verified in the prototype: 100% of skirt triangles on a flat chunk boundary face outward.
* `drop = max(150 cm, 0.75 * CoarseVoxel)` -> 150 cm at LOD1 (2 m coarse voxel), 300 cm at LOD2,
  600 cm at LOD3. Extruding along `-normal` pushes the skirt into the solid where it is hidden
  behind the surface, the same "downward/inward" effect for ground and cliffs.
* Skirts are part of the same material sections (buffer layout stays `Count` sections). Because they
  are ordinary section triangles, complex collision on a LOD > 0 component (only if the caller
  enables it, e.g. `bCollideWithLOD1`) would include them; they sit inside the solid, so this is
  harmless. LOD 0 never gets skirts.
* `Build(..., LOD, bAddSkirts, ...)` adds skirts only when `LOD > 0 && bAddSkirts` (the flag is
  ignored for LOD 0, as documented in `ExoChunkMesher.h`). Pass `bAddSkirts = true` for LOD > 0.

---

## 2. Data layout and SDF units

```
FExoChunkData:
  Coord        chunk coordinate (integer), chunk world min corner = Coord * Cells * VoxelSizeCm
  Cells        N (default 32)  -> owned cells 0..N-1, chunk size N * VoxelSizeCm
  VoxelSizeCm  V (default 100)
  Dim()        N + 3   (one ghost sample on every side)
  Sdf          int16[N+3]^3  1/256 m per unit (SdfUnitsPerMeter = 256, 1 unit = 0.390625 cm)
  Material     uint8[N+3]^3  EExoMaterial per sample (Air for non-solid samples)
  Index(x,y,z) = (x * Dim + y) * Dim + z
```

* Sample index `i` maps to local `(i - 1) * V`: index 0 = ghost at `-V`, 1..N+1 = owned corners
  `0..N*V`, N+2 = ghost at `(N+1)*V`.
* `GetOriginCm() = Coord * (N * V)` (double). `GetSampleWorldPosCm(x,y,z) = origin + (xyz - 1) * V`.
  `GetCellCenterWorldCm(x,y,z) = origin + (xyz + 0.5) * V` (owned cells 0..N-1).
* **Sign convention**: SDF is a signed distance in **cm**, **negative = solid, positive = air**
  (mesher treats `Sdf < 0` as solid, `0` counts as air). Stored units are 1/256 m, clamped to
  +/-30000 units (+/-117.19 m). Use `ExoSdf::MetersToUnits / CmToUnits / UnitsToCm` from
  `Core/ExoTypes.h`.
* `SampleSdfCm(world)` = trilinear sample of the stored grid in cm, clamped to the grid.
  `GetMaterialAtWorldCm(world)` = material of the nearest sample (round, clamped).
  `NearestIndexForWorldCm` returns the flat index and the clamped lattice coordinates.
  `CountSolidSamples()` counts samples with `Sdf < 0`.
* `Allocate` sets SDF to 0 and Air everywhere (caller/generator overwrites the samples).
* **Ghost samples**: index 0 / N+2 must be filled by the generator from the same global field, in
  particular every chunk's ghost sample on the shared face equals the neighbour's owned sample.

### 2.1 Dig operations (`FExoVoxelOps`)

`DigShapeSignedDistanceCm(p, op)` returns a signed distance **positive inside the carved volume**
(exact Euclidean distance for all three profiles):

* **Sphere** (`Profile = 0`, or anything out of range): `R - |p - Center|`.
* **Capsule** (`Profile = 1`): `R - distance(p, segment[Center - Axis*L/2, Center + Axis*L/2])`;
  `Axis` normalised defensively, `Length <= 0` behaves like a sphere.
* **Directional** (`Profile = 2`): rounded cone / teardrop, exact round-cone SDF (IQ formula),
  negated. Tail = `Center - Axis*L/2` with radius `0.35 R`, head = `Center + Axis*L/2` with radius
  `R` (the wide end is the head, in the +Axis "forward" direction). For `L < 0.65 R` the taper is
  reduced to `min(0.65 R, 0.9 L)` so the cone stays valid (`L = 0` -> sphere of radius R).

`GetDigBoundsCm(op, min, max)`: conservative AABB = bounding box of both end spheres of radius
`max(r_tail, r_head)`, padded by 100 cm + 2 cm (one default sample). Used for dirty-chunk culling.

`ApplyDigOp(Data, op)`:

1. Computes the sample index range from `GetDigBoundsCm` rounded outwards and clamped to the grid
   (covers ghost samples; the loop touches only samples in that box).
2. For each sample: `dig = DigShapeSignedDistanceCm(worldPos, op)`; **if `dig <= 0` the sample is
   never touched** (cuts are monotonic, no rounding changes outside the shape).
3. `newSdf = max(oldSdf, CmToUnits(dig))`. Only if `newSdf > oldSdf`: store it; if `newSdf >= 0`
   set `Material = Air` (samples that stay solid keep their material).
4. Returns true if any sample changed.

Properties: air only ever grows, digging is idempotent, and deleted material is not recoverable from
the chunk data (the edit log / dig op list is the authority for regenerating chunks).

---

## 3. Chunk boundary ownership (and why the ghost ring is used for quads)

At stride `S` the coarse lattice nodes sit at full sample indices `i = 1 + k S`, i.e. global sample
`Coord * N + k S`. `N` divisible by `S` makes this lattice identical for every chunk of that LOD.
A chunk owns coarse cells `0..M-1` (`M = N / S`) and computes vertices for its owned cells plus the
ghost ring `-1` (cells whose any coordinate is -1), which only needs nodes `-1..M`.

**Quad ownership**: every global lattice vertex `(gx, gy, gz)` belongs to exactly one chunk
(`floor(g / M)`). That chunk emits the (up to three) edges leaving the vertex. In local coordinates
that is vertices `i,j,k in [0, M-1]`, and the four cells around such an edge have coordinates in
`[-1, M-1]`: own cells plus the `-1` ghost ring. Per-axis ownership:

* X-edge at `(i,j,k)` -> cells `(i, j-1..j, k-1..k)`, owned iff `i in [0,M-1]`, `j, k in [0,M-1]`
* Y-edge -> cells `(i-1..i, j, k-1..k)`
* Z-edge -> cells `(i-1..i, j-1..j, k)`

Every grid edge of the world is emitted by exactly one chunk, quads that straddle a chunk border
are emitted by the chunk on the + side using its ghost-ring cell vertex, and no face is duplicated.

> **Deviation from the literal brief:** "emit a quad only when all four adjacent cells are inside
> the chunk's owned cell range" leaves 1-cell-wide gaps along every chunk border: an edge lying on
> the boundary plane has two owned and two neighbour cells, so neither chunk would emit it. The
> implementation instead treats the ghost ring `-1` as part of the emitter's cell range (exactly the
> "all four adjacent cells in [-1, M-1]" rule). The header comment "vertices are per cell ... quads
> emitted only by the chunk owning all four adjacent cells ... boundary cells are computed from a
> shared ghost layer, so the neighbouring chunk computes bit-identical vertices and normals: no
> seams" is satisfied by this rule; the literal owned-only rule is not seamless.

Consequences at **LOD 0 (`S = 1`)**: ghost samples exist for nodes `-1` and `M+1`, so ghost cells use
real data. Ghost and owned copies of a cell are bit-identical (position, normal, material, micro
variation; AO is identical too because it only samples real nodes in practice). Quads connect the
two copies seamlessly. A chunk mesh's AABB extends up to one voxel (100 cm) outside the chunk's
minimum corner on -X/-Y/-Z (the ghost cells); this is conservative and intended.

**Fast path note**: a chunk whose owned coarse samples are all air or all solid returns zero
triangles immediately - ghost cells are never referenced by an emitted edge without a sign-changing
owned edge.

---

## 4. LODs and skirts

`StrideForLOD`: LOD 0..3 -> stride 1, 2, 4, 8 (coarse voxel 1, 2, 4, 8 m at default settings).
`LODForStride` inverts it. `BuildWithStride` accepts any stride `S` with `1 <= S <= Cells`; coarse
cells are `N / S` (floor), the lattice stays aligned across chunks whenever `S` divides `N`.

At `S > 1` the coarse lattice samples (`1 + kS`) do not coincide with the single ghost sample, so
the ghost rings `k = -1` and `k = M + 1` are filled by **linear extrapolation**
`G[-1] = 2 G[0] - G[1]`, `G[M+1] = 2 G[M] - G[M-1]` along each axis (X pass, then Y over all X,
then Z over all X,Y so corners are extrapolated on every axis; values clamped to the SDF limit;
materials are clamped copies). Planar fields extrapolate exactly; curved fields incur a
second-order error. Measured ghost-vs-owned twin gap for a 5.2 m sphere (prototype):

| Stride | coarse voxel | mean gap | max gap | skirt drop |
|---|---|---|---|---|
| 1 | 100 cm | 0.0 cm | 0.0 cm | - (no skirts) |
| 2 (LOD1) | 200 cm | 44.5 cm | 76.8 cm | 150 cm |
| 4 (LOD2) | 400 cm | 203.5 cm | 285.5 cm | 300 cm |
| 8 (LOD3) | 800 cm | 548.7 cm | 558.9 cm | 600 cm |

So same-LOD chunks at LOD > 0 have small cracks at their borders (extrapolated ghost vertex vs the
neighbour's real vertex) which are covered by the skirts. The skirt drop is 0.75 coarse voxels
(>= 150 cm), larger than the measured worst-case gap at every LOD. LOD 0 is exact.

Triangle counts for a 9 m sphere inside a 32^3 chunk (prototype): LOD0 3052, LOD1 752, LOD2 188,
LOD3 44 (roughly /4 per level).

`Out.LOD` is the canonical LOD for the stride, `Out.Stride` the stride, `Out.bHasCollision` is
`NumTriangles > 0` (the buffer contains collision-capable triangles). The per-LOD collision policy
belongs to the caller: `AExoChunkActor::ApplyMeshData` computes
`bHasCollision = bCreateCollision && InMesh.bHasCollision && !IsEmpty()`, so passing
`bCreateCollision = true` for LOD 1 (when `bCollideWithLOD1` is on) gives LOD 1 collision that
includes the hidden skirt triangles.

---

## 5. API usage

```cpp
// --- Generation (worker thread) ---
FExoChunkData Data;
Data.Coord = ChunkCoord;
Data.Allocate(Cells, VoxelSizeCm);          // (Cells+3)^3, SDF = 0, Air
Generator.GenerateChunk(ChunkCoord, Data);  // fills owned + ghost samples, int16 units

// Worker-thread copy for re-meshing (keeps the main-thread authoritative array untouched):
FExoChunkData MeshCopy = Data;              // TArray copy
// ... dig edits on the game thread: FExoVoxelOps::ApplyDigOp(Data, Op) ...

// --- Meshing (any thread) ---
FExoMeshBuffers Mesh;
FExoMeshBuildStats Stats;
FExoChunkMesher::Build(Data, /*LOD*/ 0, /*bAddSkirts*/ true /* ignored for LOD 0 */, Mesh, &Stats);
// or: FExoChunkMesher::BuildWithStride(Data, Stride, bAddSkirts, Mesh, &Stats);
// Mesh is reusable: Build() calls Mesh.Reset() and keeps TArray capacities.

// Dirty-chunk culling for a dig op:
FVector OpMin, OpMax;
FExoVoxelOps::GetDigBoundsCm(Op, OpMin, OpMax);
if (FBox(OpMin, OpMax).Intersect(FBox(Data.GetBoundsMinCm(), Data.GetBoundsMaxCm()))) { ... }

// --- Upload (game thread only) ---
ChunkMeshComponent->ApplyMesh(Mesh, SectionMaterials /*[EExoMaterial::Count]*/, /*bCreateCollision*/ Mesh.LOD == 0);
```

`SectionMaterials` is indexed by `EExoMaterial`; missing/null entries leave the section with the
component's default material. Recommended mesh worker flow: snapshot `FExoChunkData` + LOD on the
game thread, mesh on a worker, hand `FExoMeshBuffers` back and call `ApplyMesh` on the game thread
(PMC cannot be called from worker threads).

---

## 6. UExoChunkMeshComponent (render + collision)

`UExoChunkMeshComponent : public UProceduralMeshComponent` (`ClassGroup=(ExoWorld)`,
`BlueprintSpawnableComponent`).

* **Sections**: one PMC section per material id (`SectionIndex == EExoMaterial`), section 0 always
  skipped. Created with `CreateMeshSection_LinearColor(..., bCreateCollision=false, bSRGBConversion=false)`
  from the mesher's linear colors; `SetMaterial(id, SectionMaterials[id])` when present. Empty
  sections are not created.
* **Mobility / profile**: Movable (safe for runtime spawn/attach/update), collision profile
  `BlockAll`, object type `WorldStatic`, overlaps disabled, navigation ignored, collision disabled
  until geometry with collision is applied.
* **Collision**: created only when `bCreateCollision && NumTriangles > 0` (the caller decides:
  LOD 0, optionally LOD 1). `bUseComplexAsSimpleCollision = true`, `bUseAsyncCooking = false`
  (edits must collide immediately). All created sections get `bEnableCollision = true` directly on
  their `FProcMeshSection` (no physics work), then `SetCollisionEnabled(QueryAndPhysics)` and one
  `SetProcMeshSection(last, copy)` triggers a single `UpdateCollision()` -> one triangle-mesh body
  setup for the whole component that includes all sections (no per-section bodies, no N cooks).
  `ClearAllMeshSections()` / `SetCollisionEnabled(NoCollision)` when empty or collision disabled.
  Note: `bUseAsyncCooking` could be enabled by the owner for far-away LOD0 chunks if the synchronous
  trimesh cook shows up in profiles.
* **State**: public `NumVertices`, `NumTriangles`, `CurrentLOD`, `CurrentStride`,
  `bMeshHasCollision` (+ `GetMeshVertexCount()`, `GetMeshTriangleCount()`, `HasMeshCollision()`,
  `ClearMesh()`).
* **Costs to expect** (not measured in-engine - no MSVC toolchain available in this environment):
  per `CreateMeshSection` call PMC rebuilds its scene proxy (`MarkRenderStateDirty`) and runs
  `UpdateCollision()` (cheap while sections have collision disabled). Complex collision cooking is
  the expensive part of an edit (tens of thousands of triangles, PhysX/Chaos trimesh cook); it is
  done once per `ApplyMesh` here, which is the minimum with PMC.

---

## 7. Performance notes

Mesher complexity is `O((N/S)^3)` cells with a small constant; the 32^3 chunk (35^3 = 42,875
coarse nodes, 33^3 = 35,937 cell slots) per stage:

| Stage | Work |
|---|---|
| Fast path | scan `(M+1)^3` owned int16 samples (sign only); all-air/all-solid chunks stop here |
| Node gather | `(M+3)^3` = 42,875 int16 -> float loads (contiguous along Z), extrapolation only for S>1 |
| Cell vertices | 35,937 cells; ~1,500-6,000 sign-changing ones do QEF (12 edges, ~4 crossings, 3x3 solve) + 4 trilinear AO taps |
| Quad pass | 35,937 nodes x 3 sign checks; ~2,000-8,000 triangles appended to sections via slot->local maps |
| Skirts | only LOD>0 (few hundred triangles, one small TMap edge count) |
| Bounds | one pass over emitted vertices |

Allocations per build: a handful of TArrays (no TMap in the hot path; the only TMap is the skirt
edge counter, LOD>0 only). Cell slot arrays are ~2 MB for a 32^3 chunk. Expected cost on one modern
core: well under the 8 ms target (order of 1-2 ms LOD0, < 0.5 ms per LOD > 0); this is an estimate,
not an in-engine measurement. Output is deterministic across runs and threads: ascending loop
order, slot maps, no pointer- or hash-order-dependent ordering. Sections share cell vertices within
a section; duplicates only across sections when a vertex is used by triangles of different majority
materials. `NumVertices`/`NumTriangles` are the sums over all sections.

Debug/verification tooling used: a Python line-by-line mirror of the mesher (`voxel_proto.py`) and
dig ops (`dig_proto.py`) exercised for manifoldness, winding, seams, LOD gaps, skirts, AO and dig
monotonicity (results quoted throughout these notes). No UE compile was possible locally
(`D:\BuildTools` and Visual Studio are absent), so the C++ has only been reviewed by hand.

---

## 8. Known limitations / integration notes

* **LOD > 0 same-LOD seams** rely on extrapolation and skirts (section 4); LOD0 is exact.
* **AO at ghost-ring vertices** uses clamped grid samples if an AO tap leaves the chunk's coarse
  grid; positions, normals, materials and colour G/B stay bit-identical across chunks, colour R may
  differ marginally on seam vertices whose normal points out of the chunk on the -X/-Y/-Z side.
* **Sharp features**: QEF uses in-cell trilinear gradients (needed for seam identity), so 90 degree
  box corners are softened by ~0.3 voxel. True Hermite normals from the generator would sharpen this
  but would require per-sample gradients.
* **S = 1 requires N >= 1**; `BuildWithStride` with `S > N` is clamped to `S = N` (one coarse cell).
  `N` not divisible by `S` leaves the remainder samples unused for that LOD.
* **Skirts and collision**: skirt triangles live in the same material sections; keep collision off
  for LOD > 0 (default `bCollideWithLOD1 = false`) or accept hidden skirt triangles in the trimesh.
* **ApplyDigOp** never removes material, never increases SDF outside the shape, and cannot restore
  material of samples that became air; chunk regeneration must replay the authoritative dig-op list.
* **Collision enable trick** in `ApplyMesh` writes `FProcMeshSection::bEnableCollision` through
  `GetProcMeshSection` and re-applies the last section to force one `UpdateCollision` pass. This is
  public PMC API but depends on PMC calling `UpdateCollision()` from `SetProcMeshSection` and
  cooking all sections with `bEnableCollision` in one pass; re-check if the plugin is upgraded.
* The component requires the ProceduralMeshComponent plugin module (already in `ExoWorld.Build.cs`).

---

## Integrator update — final Stage 1 implementation notes

The sections above describe the algorithm and prototypes. These are the changes made during engine integration; read them together with the earlier text.

1. **World axes are Z-up.** The final generator, chunk subsystem, character and HUD all use Unreal's convention: `X/Y` horizontal, `Z` up. The mesher itself is axis-agnostic. `FExoChunkData::Index(X,Y,Z) = (X*Dim + Y)*Dim + Z` and chunk layers are selected along `Z`.
2. **Corner-order fix in `BuildWithStride`.** The cell corners must follow `c = (c&1) + 2*((c>>1)&1) + 4*((c>>2)&1)` so that `Corners[c]` matches `CornerX/CornerY/CornerZ`, `EdgeCornerA/B` and `TrilinearGradient`. The first draft had X and Z swapped in the `Corners/Mats` gather, which produced correct-looking but skewed surfaces and bad vertex normals. It now gathers `[0]=I000, [1]=I100, [2]=I010, [3]=I110, [4]=I001, [5]=I101, [6]=I011, [7]=I111` (materials likewise). Self-test now verifies both winding and that `dot(vertex normal, face normal)` averages > 0.9 (measured 0.993).
3. **Crossing buffers size 12.** A checkerboard sign pattern crosses all 12 cube edges. `CrossX/Y/Z` were 8 and overflowed the stack (`__report_gsfailure`) on rare cells; they are now `[12]`.
4. **World-space extraction, local-space component.** `FExoChunkMesher` emits vertices in world centimetres so that chunk borders, QEF vertices and AO are bit-identical across actors. `UExoChunkMeshComponent::ApplyMesh` subtracts the owning chunk actor's location before uploading to PMC, so render and collision geometry sit at the actor origin + local vertices. Without this the meshes were rendered/cooked at doubled coordinates (chunks floating in the distance, collision tests missing).
5. **Deferred collision cooking.** Chunks primed in `InitGame` are cooked before the world's physics scene exists; those bodies never got attached. `AExoWorldManager` calls `UExoChunkSubsystem::RefreshAllChunkCollision()` on the first tick after play begins, which invokes `UExoChunkMeshComponent::RefreshCollision()` (re-enables section collision and calls `SetProcMeshSection` on the last section, then `RecreatePhysicsState`). Pawns wait for `IsAreaReadyForPawn()` so they never fall through. Streaming chunks generated after `BeginPlay` are cooked immediately.
6. **Collision is decoupled from render LOD.** `CollisionRadiusChunks` (default 1) determines which horizontal chunk columns (3×3 around the focus chunk) receive complex collision. Crossing a chunk boundary queues remesh jobs for the chunks entering/leaving that ring. `FChunkRecord::bCollisionApplied` tracks this independently of `bHasCollision` (which can remain false for empty chunks). LOD0Radius default is 6, so the default High view radius (6 chunks ≈ 192 m) is meshed entirely at stride 1; LOD1..3 activate for larger radii (Ultra/custom).
7. **LOD material reprojection.** Coarse nodes no longer use only the raw sample material. For `S > 1`, solid node materials scan the dense vertical column within ±S samples and adopt the material closest to the surface (topsoil/ore cover is preserved). After each coarse cell vertex is placed, the material is refined by scanning the full-resolution samples inside that coarse cell and choosing the solid sample with smallest |SDF|. This removed the soil/stone patchwork visible at distance while keeping the coarse geometry unchanged.
8. **Chunk actors and materials.** `AExoChunkActor` owns a `UExoChunkMeshComponent`; `UExoChunkSubsystem::ApplyJobResult` passes `GetMaterialInterfaces()` (MI_soil … MI_philonite loaded from `/Game/Materials/`). Empty chunks clear all sections and have no collision.
9. **Skirts / same-LOD coarse cracks.** LOD0 is exact and seam-free. LOD>0 ghost rings are extrapolated and skirts are present; these levels are intended for distant terrain beyond the default view bubble.
