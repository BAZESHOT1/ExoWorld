# Stage 5.6 — Vehicle visuals on `AExoStructureActor` (Agent VEH-ACTOR)

Files touched: `Source/ExoWorld/Construction/ExoStructureActor.h`, `Source/ExoWorld/Construction/ExoStructureActor.cpp`.
No other files were modified (notably **not** `ExoVehicleTypes.h` / `ExoConstructionTypes.h`).

## 1. Static ISM (what the per-stage block ISM shows)

| Block | Progress 0 (frame) | Progress 1..99 (partial) | Progress 100 (complete) |
|---|---|---|---|
| Wheel (`Family == Wheel`) | `MeshCompletePath` (preview) + frame ghost material, no collision | `MeshCompletePath` (preview) + partial clay, collision | `VehicleMountMeshPath` (`SM_Con_wheelsusp_*`, static mount) + own materials, collision; fallback cube only if the mount asset is missing |
| Track (`Family == Track`) | `MeshCompletePath` (full preview) + frame ghost material, no collision | `MeshCompletePath` (full preview) + partial clay, collision | `VehicleMountMeshPath` (`SM_Con_trackframe_*`, static housing) + own materials, collision; fallback cube only if the mount asset is missing |
| All other families | unchanged | unchanged | unchanged |

`ExoConVisuals::MeshScaleForDef` (defined in `ExoStructureActor.cpp`) got an explicit `Wheel` / `Track` rule returning **1.0** on
both grids (wheel / track meshes are authored at physical size in cm: `D = VehicleSizeBlocks * 100` cm, identical cell box on the
big 100 cm and small 25 cm grid). Other families keep the old rule (construction families `CellCm(GridKind)/100`, functional 1.0).
The static instance keeps the existing transform `FTransform(Block.LocalRot, CellLocalCm, Scale)`.

## 2. Dynamic parts (complete blocks only, actor-local cm, scale 1, no collision, shadows on)

Dynamic parts live in their own ISMs (one ISM per mesh path, shared by all blocks that use it, created with
`GetOrCreateIsm(MeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ false)`), **never** in the fallback cube. If a mesh asset
is missing the part is skipped and `ExoVehActor: missing mesh <path> (structure <id>)` is logged once per actor and path.
Frame / partial vehicle blocks get **no** dynamic parts. All dynamic ISMs are cleared and rebuilt with the normal ISM rebuild
(`SyncFromStructure` when the visual hash changes, and `ClearAllInstances` / `EndPlay`).

### 2.1 Wheels

Mesh: `Def.MeshCompletePath` = `SM_Con_wheel_1/3/5` (origin = wheel centre, axle/spin axis = Y, +X forward, radius R = D/2).

```
D  = VehicleSizeBlocks * 100 cm            (1x1 -> 100, 3x3 -> 300, 5x5 -> 500), R = D/2
P  = CellLocalCm + (R, R, R - RideHeightBlocks*100 + clamp(TravelCm, -0.3R, +0.4R))
Rot = FQuat(+Z, -deg2rad(SteerDeg)) * VehicleSpinQuat(WheelAngleRad)     // steer = outer, spin = inner (wheel-local +Y)
Xf  = FTransform(Rot, P, scale 1)
```

* `CellLocalCm = Block.Cell * CellCm(GridKind)` (grid resolution handled at build time).
* `RideHeightBlocks` is clamped to `ExoVeh::MinRideHeightBlocks..MaxRideHeightBlocks` (-0.5..+2.0); positive = wheel hangs
  lower in the cell → chassis sits higher.
* `TravelCm` (+ = wheel pushed up / compressed) is clamped to `[-0.3R, +0.4R]` and added to Z.
* `SteerDeg` (+ = left) → yaw about +Z by `-SteerDeg`: in UE a positive yaw turns +X toward +Y (right), so left steer is negative.
* One ISM instance per wheel, index cached in `FExoWheelInstance::InstanceIndex`; skipped if the wheel mesh is missing.

### 2.2 Spin sign convention (wheels, rollers, sprocket, idler)

`VehicleSpinQuat(AngleRad) = FQuat(FVector(0,1,0), AngleRad)` — rotation about the axle `+Y` by `+AngleRad`.
For small positive a: `+Z → (+sin a, 0, cos a)` so the **top** of the wheel moves toward `+X` and the **bottom** (`-Z`) toward
`-X`, which is rolling forward (chassis moving `+X`). Telemetry `WheelAngleRad` is positive when rolling forward, so it is used
as-is everywhere. `VerifyVehicleSpinConventionOnce()` (called on the first ISM rebuild) checks at runtime that
`SpinQuat.RotateVector(0,0,+1).X > 0` and `SpinQuat.RotateVector(0,0,-1).X < 0` for a small positive angle and logs an error if
the engine convention ever differs.

### 2.3 Track belt loop constants (`FExoTrackLoop`, block-local cm, X = length/forward, Y = width, Z = up)

| Constant | Value (cm) | Meaning |
|---|---|---|
| `ZBot` | 10 | bottom (ground-contact) run belt centreline height |
| `ZTop` | 90 | top run belt centreline height |
| `R_End` | 40 | belt centreline radius around sprocket / idler |
| `XMargin` | 40 | `x_s = 40`, `x_i = L - 40` (sprocket / idler centres along X) |
| `PadPitch` | 24 | nominal link length of `SM_Con_trackpad` along X |
| `RollerRadius` / `SprocketRadius` / `IdlerRadius` | 24 / 34 / 28 | authored mesh radii |
| `DriveRadius` | 40 | belt travel = `WheelAngleRad * 40` cm (physics: angle = distance / 0.40 m) |
| `RollerInset` | 60 | first / last road roller inset from `x_s` / `x_i` |
| `RollerTravelMin` / `RollerTravelMax` | -12 / +24 | clamp of `RollerTravelCm` |

`L = VehicleSizeBlocks * 100`, `W = VehicleWidthBlocks * 100`. Sprocket centre `(x_s, W/2, z_s = ZBot + R_End = 50)`, idler
centre `(x_i, W/2, z_i = ZTop - R_End = 50)` (both 50 cm with the defaults, so the straight runs are horizontal).
Belt centreline = stadium in the XZ plane at `y = W/2`:

```
LoopLen = 2*(x_i - x_s) + 2*pi*R_End
```

Loop parameter `s` ∈ [0, LoopLen), traversed so **increasing s moves the bottom run toward -X**:

| Segment | s range | Position (x, z) | Tangent (+X of pad) | Outward normal (+Z of pad) |
|---|---|---|---|---|
| bottom run (x_i → x_s) | `[0, S)` | `(x_i - t, ZBot)` | `(-1, 0, 0)` | `(0, 0, -1)` |
| rear arc around `(x_s, z_s)` | `[S, S+A)` | `(x_s - R sin φ, z_s - R cos φ)`, `φ=(t-S)/R` | `(-cos φ, 0, sin φ)` | `(-sin φ, 0, -cos φ)` |
| top run (x_s → x_i) | `[S+A, 2S+A)` | `(x_s + d, ZTop)` | `(1, 0, 0)` | `(0, 0, 1)` |
| front arc around `(x_i, z_i)` | `[2S+A, 2S+2A)` | `(x_i + R sin φ, z_i + R cos φ)` | `(cos φ, 0, -sin φ)` | `(sin φ, 0, cos φ)` |

where `S = x_i - x_s`, `A = pi * R_End`. Pad rotation = `FRotationMatrix::MakeFromXZ(Tangent, Normal)` (Y stays +Y everywhere).

**Phase.** `phase = fmod(WheelAngleRad * 40, LoopLen)` cm; pad `i` sits at `s_i = fmod(phase + i * pitch, LoopLen)` with
`pitch = LoopLen / N`. For positive `WheelAngleRad` (rolling forward) the phase grows, so bottom-run pads move toward `-X`
relative to the chassis and top-run pads toward `+X` — the correct ground-contact belt direction.
Pad transform: position `CellLocalCm + (pos.x, W/2, pos.z)`, scale `(pitch / 24, W / 100, 1)` (X stretch makes the belt continuous).

**Pad count** `N = round(LoopLen / 24)`:

| Track | Def size | L (cm) | W (cm) | LoopLen (cm) | N pads | pitch (cm) | rollers K | dynamic instances (pads + rollers + sprocket + idler) |
|---|---|---|---|---|---|---|---|---|
| `SM_Con_track_1x5` | `VehicleSizeBlocks=5, VehicleWidthBlocks=1` | 500 | 100 | 1091.33 | 45 | 24.252 | 4 | 45 + 4 + 1 + 1 = **51** |
| `SM_Con_track_2x9` | 9, 2 | 900 | 200 | 1891.33 | 79 | 23.941 | 6 | 79 + 6 + 1 + 1 = **87** |
| `SM_Con_track_3x16` | 16, 3 | 1600 | 300 | 3291.33 | 137 | 24.024 | 8 | 137 + 8 + 1 + 1 = **147** |

(`N` follows `round(LoopLen / 24)` exactly; the brief's "~46" for 1x5 was rounded up, 1091.33/24 = 45.47 → 45.)

**Road rollers** (`SM_Con_trackroller`, radius 24, axis Y, width 100): `K = 4 / 6 / 8` for length blocks `<=5 / <=9 / else`
(1x5 → 4, 2x9 → 6, 3x16 → 8), evenly spaced from `x_s + 60` to `x_i - 60`:
`x = lerp(x_s + 60, x_i - 60, i/(K-1))`,
`z = CellLocalZ + ZBot + 24 + clamp(RollerTravelCm[i], -12, +24)` (+ travel = roller pushed up),
spin `VehicleSpinQuat(WheelAngleRad * 40/24)`, scale `(1, W/100, 1)`.

**Sprocket** (`SM_Con_tracksprocket`, radius 34): at `(x_s, W/2, 50)`, spin `VehicleSpinQuat(WheelAngleRad)`, scale `(1, W/100, 1)`.
**Idler** (`SM_Con_trackidler`, radius 28): at `(x_i, W/2, 50)`, spin `VehicleSpinQuat(WheelAngleRad * 40/28)`, scale `(1, W/100, 1)`.

All four track sub-meshes are shared ISMs: `SM_Con_trackpad`, `SM_Con_trackroller`, `SM_Con_tracksprocket`, `SM_Con_trackidler`
under `/Game/Construction/Meshes/`. Tracks do **not** apply `RideHeightBlocks` locally (the frame housing stays in its cell;
for tracks the ride height acts on the structure transform through physics, not on the belt geometry).

## 3. Data flow

* `SyncFromStructure(S)`:
  * **rebuild path** (first sync or visual hash changed): clears all ISMs, `ResetVehicleDynamicParts()`, rebuilds static
    instances (mount mesh for complete wheels / tracks, preview mesh for frame / partial), then builds the dynamic wheel and
    track instances with neutral poses, logs
    `ExoVehActor: structure %d vehicle parts: wheels=%d tracks=%d pads=%d rollers=%d sprockets=%d; total instances=%d, missing meshes=%d`
    (only when a complete wheel / track block exists; `total instances` = wheels + pads + rollers + sprockets + idlers,
    `missing meshes` = dynamic mesh requests skipped during this rebuild), and finally calls `ApplyVehicleRuntime(S)` so
    freshly created actors immediately show the telemetry pose.
  * **early-return path** (visual hash unchanged, e.g. 2 Hz functional sync / settings change): only calls
    `ApplyVehicleRuntime(S)` — no ISM rebuild, no visual-hash change (telemetry and `RideHeightBlocks` are not part of the hash).
* `ApplyVehicleRuntime(const FExoStructure& S)` (called by the subsystem every vehicle tick / sync and by the actor itself):
  * early-out when the actor has no wheels / tracks (normal bases: zero work, tick stays disabled);
  * copies `Block.VehicleState` + `Block.Vehicle` (settings) into `VehicleRuntimeByBlock` for the block indices the actor
    animates (validated by `DefId` and `IsComplete()`); `RideHeightBlocks` is clamped;
  * calls `UpdateVehicleDynamicTransforms()` immediately (no ISM rebuild) and enables ticking.
* `UpdateVehicleDynamicTransforms()` (called from `ApplyVehicleRuntime` and from `Tick` when the actor has vehicle parts):
  * wheels: skipped when `WheelAngleRad`, `SteerDeg`, `TravelCm` and clamped `RideHeightBlocks` equal the last applied values;
    otherwise one `UpdateInstanceTransform(..., bMarkRenderStateDirty=true)` per wheel;
  * tracks: skipped as a whole when `WheelAngleRad` and all `NumRollers` roller travels equal the last applied values; otherwise
    pads + rollers are updated per instance (`bMarkRenderStateDirty=false`) followed by one `MarkRenderStateDirty()` per ISM,
    sprocket / idler per instance with `bMarkRenderStateDirty=true`.
  * without telemetry (before the first `ApplyVehicleRuntime`) the neutral zero state is used.
* `Tick`: motion interpolation unchanged; when vehicle parts exist `UpdateVehicleDynamicTransforms()` runs (no-op when the cache
  matches), then the rotor code runs and returns as before. Tick is enabled while `Rotors.Num() > 0 || Wheels.Num() > 0 ||
  Tracks.Num() > 0` (or motion is interpolating) — in `SyncFromStructure`, `SnapActorToTransform`, `ApplyVehicleRuntime` — and
  disabled in `ClearAllInstances` and when motion finishes with no animated parts.
* `ClearAllInstances` / `EndPlay`: dynamic instances are cleared, `Wheels`, `Tracks`, counters and the runtime cache are reset.
  `MissingVehicleMeshLogged` persists for the actor lifetime (so each missing mesh is logged once) and is cleared in `EndPlay`.

## 4. Instrumentation / QA getters

* `int32 GetVehicleDynamicInstanceCount() const` — wheels + pads + rollers + sprockets + idlers currently built.
* `int32 GetVehicleWheelCount() const` — animated wheel instances (complete wheel blocks with a wheel mesh).
* `int32 GetVehicleTrackCount() const` — animated track units (complete track blocks with at least some sub-mesh built).
* Build log line (see above), missing mesh warning `ExoVehActor: missing mesh ...`, and a one-time error if the spin sign check
  ever fails.

## 5. Limitations / notes

* `Block.LocalRot` is applied to the static mount / housing ISM (existing static path) but **not** to the dynamic wheel / track
  sub-parts (their pose is defined in structure-local axes from the cell min corner, per design).
* Track sub-parts ignore `RideHeightBlocks` visually (see 2.3).
* On 3x16 tracks the last roller (`x_i - 60`, radius 24) and the idler (radius 28) can overlap by ~12 cm in X; this follows
  from the specified 60 cm roller inset and is purely cosmetic.
* Bottom belt pads extend 4 cm below the cell min Z (belt centreline at z = 10, pad half-height 4 → z = 6); the loop still
  fits the cell in X (0..L) and Z (6..94).
* Mesh assets (`SM_Con_wheel_*`, `SM_Con_wheelsusp_*`, `SM_Con_trackframe_*`, `SM_Con_trackpad`, `SM_Con_trackroller`,
  `SM_Con_tracksprocket`, `SM_Con_trackidler`) are loaded by path at runtime; when absent the static mount falls back to the
  cube and the dynamic parts are skipped (log once). No crash.
* `Construction/ExoVehicleTypes.h` (integrator-owned, not edited) currently uses `EExoBlockFamily`, `FExoStructure`,
  `FExoBlockInstance`, `FExoBlockDef` in its `namespace ExoVeh` declarations without declaring them itself. The real project
  build fails in that header for every unity chunk until the integrator adds forward declarations / reorders the include.
  `ExoStructureActor.h` forward-declares those four types before including `ExoVehicleTypes.h`, so this actor's files are
  unaffected; verified by compiling `ExoStructureActor.cpp` standalone in a shadow copy.
