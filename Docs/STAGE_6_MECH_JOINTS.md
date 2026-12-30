# Stage 6.0 — Mechanisms: Rotors, Pistons, Hinges (Agent MECH-JOINTS)

Space-Engineers-style mechanisms for ExoWorld structures: **Rotor** (continuous spin / hold angle), **Piston**
(extend to a target length at a given speed), **Hinge** (tilt ±90° about a configurable block-local axis, optional
vehicle steering actuator). All logic is pure C++ on `FExoStructure` so it is headless-testable and shared by the
server simulation, the vehicle physics, the persistence layer and the UI.

Files (phase 1):

| File | Role |
| --- | --- |
| `Construction/ExoJoints.h` / `ExoJoints.cpp` | contract, topology graph, kinematic solver, settings helpers, vehicle steering assist, QA commands (`ExoJointInfo`, `ExoJointSet`), pure selftests |
| `Construction/ExoConstructionTypes.h` | appended families `Plate, Door, GarageDoor, Window, Rotor, Piston, Hinge`; request `SetJointField = 22`; `FExoBlockInstance::Joint` + `JointState` |
| `Construction/ExoConstructionSubsystem.h/.cpp` | 20 Hz joint simulation, graph cache, `RequestSetJointField`, `HandleSetJointField`, `GetJointBlockState`, throttled `BroadcastStructureSync` while moving |
| `Construction/ExoConstructionPersistence.cpp` | additive JSON `"joint"` (settings) + `"jointCur"` (pose/state) per joint block; old saves default; import clamps |
| `Construction/ExoVehiclePhysicsExt.cpp` | steering-hinge assist in the wheel steering actuator (steer-by-wire of wheels on the hinge's moving side) |
| `Tests/ExoSelfTestCommandlet.cpp` | one line: `ExoJoints::SelfTests(P55, F55)` |

| `Construction/ExoStructureActor.h/.cpp` | phase 2: nested per-group `USceneComponent` hierarchy + group-local ISMs, joint head / piston rod instances, per-frame extrapolation, `GetJointBlockDelta` |
| `Construction/ExoConstructionSubsystem.cpp` | phase 2: seated riders follow the joint delta; `QaJointBuildTest` |
| `Character/ExoPlayerController.cpp` | phase 2: seated camera eye + yaw follow the seat block's joint delta (small additive patch in `UpdateSeatedCamera`) |

All phase-1 and phase-2 items below are implemented (see §10 for the actor / camera integration).

---

## 1. API contract (PANEL-3D / BLOCK-GEN / integrator)

```cpp
#include "Construction/ExoJoints.h"   // already pulled in by Construction/ExoConstructionTypes.h
```

* `ExoJoints::EExoJointKind { None=0, Rotor, Piston, Hinge }`, `ExoJoints::EExoJointField { Mode=0, TargetSpeedDegS,
  AccelDegS2, TargetAngleDeg, SpeedDegS, Axis, MaxExtensionCm, TargetExtensionCm, ExtendSpeedCmS, SteerActuator,
  SteerMaxDeg, Count }` (global aliases `EExoJointKind` / `EExoJointField` also exist).
* `FExoJointSettings` and `FExoJointState` are plain structs in the global namespace (also visible as
  `ExoJoints::FExoJointSettings`), stored on every block as `FExoBlockInstance::Joint` / `JointState`.
* Helpers: `KindForFamily(Family)`, `IsJointFamily(Family)`, `FieldLabel(Field, bRu)`, `FieldRange(Field, Min, Max,
  Step)`, `IsDiscreteField(Field)`, `IsFieldApplicable(Kind, Field)`, `ClampField(Field, Value, Settings)`,
  `FormatValue(Field, Settings, bRu)`, `ApplyDefaultSettings(Kind, Out)`, `ClampSettings(Kind, InOut)`, `GetField`,
  `SetField(Field, Value, InOut)`, `ClampState(Kind, Settings, InOut)`.
* Subsystem (`UExoConstructionSubsystem`):
  * `void RequestSetJointField(int32 StructureId, int32 BlockIndex, EExoJointField Field, float Value);`
    — local controller -> `SendRequest` (`SetJointField` request: `A=StructureId, B=BlockIndex, C=(int32)Field,
    FloatA=Value`); authority applies immediately, clients go through `Server_ConRequest`; without a local controller the
    authority applies directly. Same access rule as `SetVehicleSettings` (`CanUseStructure`).
  * `bool GetJointBlockState(int32 StructureId, int32 BlockIndex, FExoJointSettings& OutSettings, FExoJointState&
    OutState) const;` — false when the block is not a joint.
  * `int32 QaJointBuildTest(const FString& Kind)` — spawns a demo rig (`rotor` | `hinge` | `piston`) ~4.5 m in front of
    the local player: 3 iron base blocks on -X (stay), the mechanism block at the origin cell, a light wood arm on +X
    (moves) — rotor spins at 90 deg/s, hinge (Axis Z) swings to +45 deg at 45 deg/s, piston extends to 120 cm at 30 cm/s.
  * QA console: `ExoJointSet <sid> <block> <fieldInt> <value>` (authority), `ExoJointInfo [sid]` (logs every joint's
    settings/state/derived masses), `ExoJointBuildTest [rotor|hinge|piston]`.
* Field applicability (`IsFieldApplicable`):

| Field | Rotor | Piston | Hinge | Range | Default | Notes |
| --- | :-: | :-: | :-: | --- | --- | --- |
| `Mode` (discrete) | ✔ | – | – | 0..1 | 0 | 0 = Spin (continuous), 1 = Angle (hold target) |
| `TargetSpeedDegS` | ✔ | – | – | −360..360 °/s | 60 | signed; RPM = value / 6 |
| `AccelDegS2` | ✔ | – | – | 20..720 °/s² | 180 | rotor angular acceleration / braking (both modes) |
| `TargetAngleDeg` | ✔ | – | ✔ | rotor −3600..3600°, hinge −90..+90° | 0 | hinge target is clamped to ±90 in sim; `FieldRange` returns the rotor range, `ClampField` is kind-agnostic |
| `SpeedDegS` | ✔ | – | ✔ | 5..180 °/s | 45 | max rotation speed: hinge and rotor Angle mode |
| `Axis` (discrete) | – | – | ✔ | 0=X, 1=Y, 2=Z | 1 | block-local axis, rotated by the block `LocalRot` into structure axes |
| `MaxExtensionCm` | – | ✔ | – | 50..600 cm | 200 | lowering it also clamps `TargetExtensionCm` |
| `TargetExtensionCm` | – | ✔ | – | 0..MaxExtensionCm | 0 | `ClampField` uses `Settings.MaxExtensionCm` |
| `ExtendSpeedCmS` | – | ✔ | – | 2..100 cm/s | 20 | constant extension/retraction speed |
| `SteerActuator` (discrete) | – | – | ✔ | 0/1 | 0 | "рулевой шарнир": vehicle steering input drives the hinge |
| `SteerMaxDeg` | – | – | ✔ | 10..60° | 30 | max deflection of the steering hinge |

  Discrete fields round and clamp. `ClampField` is NaN-safe (non-finite -> 0 -> clamped). RU/EN labels: Режим/Mode,
  Целевая скорость/Target speed, Ускорение/Acceleration, Целевой угол/Target angle, Скорость поворота/Rotation speed,
  Ось вращения/Rotation axis, Макс. удлинение/Max extension, Целевое удлинение/Target extension, Скорость поршня/Piston
  speed, Рулевой шарнир/Steering hinge, Макс. угол руля/Max steer angle. `FormatValue`: "Вращение/Угол", "Spin/Angle",
  "60°/с (10 об/мин)" / "60°/s (10 rpm)", "180°/с²", "90°", "X/Y/Z", "200 см"/"200 cm", "20 см/с"/"20 cm/s",
  "Вкл/Выкл" / "On/Off".

### Mesh / geometry conventions (hardcoded in `ExoJoints.h`)

All cell-space pivots (0,0,0) = cell min corner. A joint block's acting axis is block-local **+X** through the block
centre; the **head side is the +X face** (neighbours of the +X face cells; `LocalRot` rotates it).
`ExoBlocks::MeshCompletePath` holds the base/housing mesh; head/rod meshes are constants:

| Constant | Path | Pivot / orientation |
| --- | --- | --- |
| `RotorBaseMeshPath` | `/Game/Construction/Meshes/SM_Con_mech_rotor` | block cell (from def `MeshCompletePath`) |
| `RotorHeadMeshPath` | `/Game/Construction/Meshes/SM_Con_mech_rotor_head` | pivot cell centre (50,50,50), spin axis local +X; moves with the rotor group (rotation about structure-local group axis) |
| `HingeBaseMeshPath` | `/Game/Construction/Meshes/SM_Con_mech_hinge` | block cell |
| `HingeHeadMeshPath` | `/Game/Construction/Meshes/SM_Con_mech_hinge_head` | pivot cell centre, rotation axis = selected local axis through the centre; moves with the hinge group |
| `PistonBaseMeshPath` | `/Game/Construction/Meshes/SM_Con_mech_piston` | block cell (housing at cell min corner) |
| `PistonRodMeshPath` | `/Game/Construction/Meshes/SM_Con_mech_rod` | pivot at its base end centred (Y=50, Z=50), cylinder along +X, 100 cm long; place at block-local `(100,50,50)` (`PistonRodBaseOffsetXCm`), scale X = `max(ExtensionCm / 100, 0.01)` (`PistonRodUnitLengthCm`) |

Block defs expected from BLOCK-GEN: `mech_rotor`, `mech_piston`, `mech_hinge`, families `Rotor/Piston/Hinge`, big
1×1×1 / small 4×4×4 (1 m physical). `ExoJoints` resolves mesh paths purely from the block family, never from extra def
fields.

---

## 2. Topology (pure, deterministic, `ExoJoints::BuildGraph`)

* Blocks connect by **face adjacency of their occupied cells** (`S.CellToBlock`, 6-neighbourhood; multi-cell blocks
  included).
* A block is a joint when `Progress >= 100` and `KindForFamily(Def.Family) != None`. Incomplete frames are ordinary
  blocks.
* For each joint block `J`: remove `J` from the adjacency graph. **Side A** = blocks reachable from `J`'s +X face
  neighbours (cell neighbours in the lattice direction of `LocalRot * +X`). **Side B** = blocks reachable from the other
  neighbours not already in A. If either side is empty the joint is **inactive** (`InactiveJoints`, no group, never
  moves; `bHasHead = 0`).
* **Lighter side moves**: side mass = Σ over blocks of `ExoDyn::GetBlockMassInfo` mass (def `MassKg` or bbox-volume
  fallback) + inventory mass of `InputItems`/`OutputItems` (`ExoBase::StacksMassKg`). Moving = lighter side, stationary
  = heavier side; tie -> side A moves. If B is lighter -> `bFlip = true` (moving side = B).
* **Hierarchy for nested joints**: `parent(J)` = the innermost other active joint `K` whose moving side contains the
  joint block `J` itself (smallest moving set). This generalises "stationary side of J inside M_K": a rotor mounted on the
  head of another rotor is a child of that rotor even though its own stationary side reaches the base. Sizes strictly
  increase up the chain, so the hierarchy is a forest rooted at group 0 (static root) and cycle-free.
* Group `0` = static root. Each active joint gets group `g = 1..n` (`MovingGroup = g`), ordered by joint block index.
  `Groups[g]`: `JointBlock`, `ParentGroup`, `Kind`, `bFlip`, `bHasHead`, `PivotLocalCm`, `AxisLocal`, `MovingBlocks`
  (whole moving side), `OwnBlocks` (moving blocks not inside a child group's moving side), `ChildGroups`,
  `MovingMassKg`, `BaseMassKg`.
* `BlockGroup[i]` = innermost moving group containing block `i` (0 = static). `BlockJoint[j]` = group of joint block `j`.
* Pivot / axis (structure-local rest cm): rotor & hinge pivot = block bounds centre (`BlockLocalBounds`); rotor axis =
  `LocalRot * +X`; hinge axis = `LocalRot * (X|Y|Z per Axis)`; piston axis = `LocalRot * +X`, pivot = centre + axis ·
  half block extent along X (rod base, informational - translation is along `AxisLocal`).
* Cache invalidation in the subsystem: `JointTopologySignature(S)` (blocks, cells, rotations, progress, joint `Axis`,
  inventory content, `S.Version`). The graph is rebuilt when the signature changes; joint block removal / split / merge
  / progress changes therefore rebuild automatically. Settings changes invalidate the signature explicitly.

## 3. Transforms

* `GetGroupLocalTransform(S, Graph, g)`: rotor/hinge = rotation by `JointState.AngleDeg` about `AxisLocal` through
  `PivotLocalCm` (hinge clamped ±90): `T(x) = R (x - p) + p`; piston = translation `AxisLocal * ExtensionCm`.
* `GetGroupDeltaTransform(S, Graph, g)`: composed `Local(g) ∘ Local(parent) ∘ …` in structure-local **rest**
  coordinates. Animated structure-local point = `Delta.TransformPosition(restLocal)`. The structure's own
  `OriginCm/Rotation` (dynamic structure / vehicle) is applied on top.
* `GetBlockJointTransform(S, Graph, i)` / `GetBlockJointTransform(S, i, OutDelta)`: delta of block `i`'s group (identity
  for root blocks). `GetBlockJointTransform(S, i, OutDelta)` returns true when the block is in a moving group.
* Nested: `T_child_total = T_parent * T_child_local`; pivots and axes of child joints are in the parent's rest frame
  and are carried by the parent transform.

## 4. Simulation (`ExoJoints::TickStructure`, server authority, 20 Hz fixed step 0.05 s)

No power is consumed (no power-network / demand changes; documented limitation). `Dt` clamped 0..0.25 s.

* **Rotor, Mode 0 (Spin)**: `v += clamp(TargetSpeed - v, ±Accel*Dt)` (snaps to exactly TargetSpeed when within
  0.05 deg/s); `Angle += v*Dt`, wrapped to `[-180, 180)`. `bMoving = 1` while `|v| > 0.02` or `|TargetSpeed - v| > 0.05`
  (a non-zero target spins continuously and keeps syncing; target 0 comes to a clean stop with `bMoving = 0`).
* **Rotor, Mode 1 (Angle)**: trapezoidal point-to-point drive to `clamp(TargetAngleDeg, ±3600)` with max speed
  `SpeedDegS`, acceleration `AccelDegS2`, stopping-distance limit `sqrt(2 a |dist|)` and exact arrival (no overshoot).
* **Hinge**: trapezoidal drive to `TargetAngleDeg` clamped ±90 with max speed `SpeedDegS` and acceleration
  `4 * SpeedDegS` (0.25 s to full speed). With `SteerActuator = 1` and a driver at the controls (`bDriverSteers`) the
  target is the steering override instead: `SteerInput * SteerMaxDeg * Sign`, `Sign = -1` for an up-pointing axis
  (`AxisLocal.Z >= 0`) and `+1` for a downward axis, clamped ±90 — so **Steer +1 (left) swings the head left**
  (negative rotation about +Z in UE's left-handed frame). Without a driver the manual `TargetAngleDeg` applies.
* **Piston**: `ExtensionCm` moves toward `clamp(TargetExtensionCm, 0, MaxExtensionCm)` at constant `ExtendSpeedCmS`
  (independent of Dt), stops exactly; reported `ExtensionSpeedCmS = ±ExtendSpeedCmS` while moving, 0 at target.
* Derived fields refreshed every tick for every complete joint block: `bHasHead`, `bFlip`, `MovingMassKg`, `BaseMassKg`
  from the graph, plus `bMoving`, speeds. Inactive joints: `bHasHead = 0`, speeds 0, pose kept. Irrelevant state fields
  are zeroed per kind (e.g. a hinge has no extension).
* **Subsystem (`TickJoints`)**: in `TickAuthority` after `TickVehicles`; accumulates real frame time into 0.05 s steps
  (max 4 per frame). Structures without complete joints are skipped cheaply. Driver steering for steering hinges =
  any seated player on that structure, or the QA input override (`QaVehicleInput` / `ExoVehInput`). While any joint of a
  structure is `bMoving`, `BroadcastStructureSync(Sid)` is sent at most every `0.1 s` (`JointSyncIntervalSec`); one
  final sync is sent when everything stops (and when a single state change happened, e.g. an inactive-joint reset).
  `BroadcastStructureSync` carries the full snapshot (JSON with `Joint`/`JointState`), so clients restore settings and
  pose; the visual hash ignores joint state so the local actor does not rebuild its ISM instances on every sync.
* Structures with joints still work as bases/vehicles; `S.Version` is not bumped by joint motion (avoids triggering
  power/industry recompute); the joint pose is part of the snapshot.

## 5. Persistence

`ExportStructureJson` -> per-block additive objects (written for joint-family blocks and whenever non-default joint data
is present, so plain blocks keep byte-identical JSON):

```json
"joint": {"mode":0,"targetSpeed":60,"accel":180,"targetAngle":0,"speed":45,"axis":1,
          "maxExtension":200,"targetExtension":0,"extendSpeed":20,"steerActuator":0,"steerMax":30},
"jointCur": {"angle":0,"angularSpeed":0,"extension":0,"extendSpeed":0,"moving":0,"flip":0,"hasHead":0,
             "movingMass":0,"baseMass":0}
```

Import: missing objects -> defaults; every field is clamped (`ClampSettings` per def family, `ClampState`: hinge angle
±90, rotor ±3600, piston 0..MaxExtensionCm, speeds bounded, flags 0/1, non-finite -> 0). Round-trip is deterministic.
Saved worlds restore the joint pose and settings; system state (`bMoving`) resumes from the persisted target.

## 6. Vehicle integration (hinge steering actuator)

`ExoVehiclePhysicsExt.cpp` (live 60/120 Hz `StepVehiclePhysics`): before the wheel steering actuator loop the step
calls `ExoJoints::ComputeSteerAssist(S, OutOffsetDegByBlock)` (fast-skip scan when no complete hinge with
`SteerActuator = 1` exists). For every active steering hinge, wheels/tracks inside its `MovingBlocks` subtree get the
effective steer offset

```
OffsetDeg = clamp(-clamp(AngleDeg, -90..90) * AxisLocal.Z, -45..45)     // + = left, same convention as wheel SteerDeg
```

which is added to the wheel's steering target (so `SteerMode = 2` "fixed" wheels turn with the hinge as well;
configured steering adds on top; clamped to ±45°). Tracks keep differential steering (offset not applied to tracks in
the physics, though a track block is reported by the API). Because the steering hinge angle itself follows
`S.Vehicle.Steer` through the joint simulation (`TickStructure`), a rover with the hinge on its front section steers
like a car with steer-by-wire: Steer +1 -> hinge -SteerMaxDeg about +Z -> front wheels +SteerMaxDeg left -> yaw left.
Wheels on hinges that are NOT steering actuators (manual angle) also receive their hinge angle as steer offset
(`-AngleDeg * Axis.Y/Z`); a hinge on a pitched axis (no vertical component) produces no yaw offset.

Limitations of the pragmatic approach: wheel contact points are not moved by the hinge rotation (positions stay on the
rest lattice; only their rolling direction steers), so there is no true articulated-body split of the vehicle rigid
body (one rigid body, one mass, one CoM). No extra VehicleSync floats were added — the hinge pose travels in the
structure snapshot; joint state pushes at 10 Hz while moving.

Headless selftest (`ExoJoints::SelfTests`, check 18): rover built from `wood_block`, `pilot_seat`, `iron_sheathing`,
`wheel_1x1` (all `SteerMode = 2` fixed), steering hinge block on the front section (Axis Z, `SteerActuator = 1`,
`SteerMaxDeg = 30`, `SpeedDegS = 120`), 1 s settle, then 2 s throttle 1 + steer 1: asserts hinge angle < -10°,
front wheel `SteerDeg` > 10° and yaw left ≥ 15°; then 4 s steer -1 asserts reversed hinge and wheel steer.

## 7. Limitations (documented, by design of phase 1)

* Kinematic, not free rigid-body joints: motion is driven by the state machine; no collision/occupancy of moved blocks
  (the lattice `CellToBlock` stays at rest positions, moving parts pass through other blocks / terrain / players).
* No power consumption or torque/mass limits: the lighter side always moves; any mass can be moved (only the lighter
  side selection uses mass). No joint breaking / structural stress.
* Splitting a structure or removing a joint block: settings stay with the joint block; blocks of its moving group fall
  back to the static root pose (rest lattice), the joint state keeps its angle/extension for when a group forms again.
* Inactive joints (no head or no base side) never move; their state stays at rest.
* `bFlip = 1`: the moving side is the joint's "other faces" side; the head mesh convention (+X face) does not mirror —
  phase 2 actor should rotate/mirror the head mesh for flipped joints.
* Actuator settings (`SteerActuator`, `Axis`) affect the graph/sign; changing `Axis` forces a graph rebuild.
* Structures without a joint block pay nothing (single scan `StructureHasCompleteJoint` per tick).

## 8. QA plan (phase 2 hooks)

1. `ExoJointSet <sid> <block> 4 90` (hinge TargetAngleDeg) / `ExoJointInfo <sid>` — settings apply, pose moves, stops.
2. Rotor spin: set `TargetSpeedDegS` (field 1) 120 -> state speed ramps to 120 at `AccelDegS2`; field 0 = 1 + field 3 =
   180 -> holds 180°.
3. Piston: field 7 (TargetExtensionCm) 150, field 8 (ExtendSpeedCmS) 30 -> rod extends 150 cm in 5 s, head blocks move.
4. Lighter-side test: rotor between heavy stone base and 2 light wood blocks: wood side moves; swap masses -> flip.
5. Nested: rotor on rotor head -> both angles compose in the rendered actor (phase 2).
6. Steering hinge: rover with fixed wheels + hinge (Axis 2, field 9 = 1), `ExoVehInput <sid> 1 1 0` -> turns left.
7. Save/load: settings + pose restored; old saves load with defaults.
8. Multiplayer: client `RequestSetJointField` -> server applies -> StructureSync -> client sees new settings and pose;
   moving joints sync at ~10 Hz while moving and once on stop.

## 9. Selftests

`ExoJoints::SelfTests` (pure; **20 checks, all green** in the headless `ExoSelfTest`, wired as `ExoJoints::SelfTests(P55, F55)`):
family/kind mapping; defaults/ranges/applicability; clamp/SetField; RU/EN labels/format/discrete; single rotor graph;
lighter side + flip + inventory mass; inactive joints (no head, lone joint); hinge axis + LocalRot + pivot; nested
rotor-on-rotor hierarchy; composed transforms (rotor + hinge, clamp, identity root); piston stroke/transform/limits;
rotor Spin dynamics (ramp, reverse, stop, wrap); rotor Angle + hinge ±90/speed/no overshoot/multi-turn; incomplete and
removed joint blocks; sibling joints on one base; steering actuator override + manual fallback + steering assist
offsets + axis sign; persistence round-trip/determinism/old saves/corrupt clamp; headless vehicle steering hinge
(StepVehiclePhysics, ≥15° yaw in 2 s).

---

## 10. Phase 2 — visual integration (`AExoStructureActor`, seated camera / riders)

### 10.1 Group components + group-local ISMs
* `SyncFromStructure` computes the joint topology from the fresh snapshot (`BuildJointGroups`: `ExoJoints::BuildGraph`,
  full rebuild only when the visual hash changes, i.e. when blocks / rotations / stages change). Every active joint
  group `g = 1..n` gets a `USceneComponent` (`JointGroupComps[g]`) attached to the component of its parent group
  (`ParentGroup`), root group 0 = actor `Root`. Rest pose = identity relative transform.
* Blocks with `BlockJointGroup[i] > 0` are rendered into **group-local ISMs** (`GetOrCreateJointGroupIsm(g, mesh, mat,
  collision, frameStyle, noShadow)`) attached to `JointGroupComps[g]`; their instance transforms are the same rest
  transforms as for root blocks. Root blocks keep the existing shared ISMs, merged wall runs, vehicle dynamic instances
  and dynamic door leaves untouched.
* Each frame `UpdateJointGroups(Dt)` (called from `Tick`, tick stays enabled while `JointGroups.Num() > 1`) computes
  each group's pose relative to its parent (`ComputeJointGroupLocal`: rotor/hinge = rotation about the group pivot by
  the visual angle — hinge clamped ±90; piston = translation along `AxisLocal` by the visual extension) and calls
  `SetRelativeTransform` on the group component. UE's scene graph composes child ∘ parent, which matches
  `T(g) = Local(g) ∘ T(parent)` of `ExoJoints::GetGroupDeltaTransform` — nested rotor-on-rotor / hinge-on-rotor
  subtrees move correctly through the ancestor chain.
* **Smoothness between syncs**: per joint group the actor keeps the last synced pose (`SyncedPos`, deg or cm) and speed
  (`SyncedSpeed`). Each frame `VisualPos += SyncedSpeed * Dt`, then it is pulled toward `SyncedPos` by
  `clamp(Dt * 12, 0, 1)` (rotor angles unwound mod 360; rotor snaps on > 120 deg error, hinge on > 45 deg, piston on
  > 150 cm; hinge clamped ±90, piston clamped 0..600). Authoritative 10 Hz joint syncs therefore become continuous
  motion and stop cleanly when the server pose stops changing.
* **Mechanism head / rod instances**: for every complete `Rotor` / `Piston` / `Hinge` block the base/housing mesh
  (`Def.MeshCompletePath`, e.g. `SM_Con_mech_rotor`) is rendered by the normal per-block path inside the joint block's
  own group (the joint block belongs to its parent group; mechanisms are never merge candidates).
  * Rotor / hinge: the moving head mesh (`Def.RotorMeshPath` = `SM_Con_mech_rotor_head` / `..._hinge_head`, fallback
    constants `ExoJoints::RotorHeadMeshPath` / `HingeHeadMeshPath`) is one extra instance (`bCollision=false`,
    `bFrameStyle=true`) in an ISM attached to the joint's own group `g = BlockJointOwnGroup[i]`, at the rest hub pose
    `ComputeRotorBaseTransform(Def, Block, CellLocalCm, Scale)` (`RotorOffsetCm = (50,50,50)`, rotated by `LocalRot`).
    The group component supplies the rotation about the block-centre pivot, so the head turns / tilts with its group and
    with all ancestor groups.
  * Piston: the rod mesh (`SM_Con_mech_rod`, `RotorOffsetCm = (100,50,50)`) is a group instance stretched along local +X:
    `scale = (Scale * max(ExtensionCm, 1) / 100, Scale, Scale)` updated every frame together with the group
    translation `AxisLocal * ExtensionCm` (rod pivot at the rod base; retracted = 1 cm stub).
  * `GetJointHeadInstanceCount()` = number of head/rod instances; `GetJointGroupCount()` = active groups;
    `GetBlockJointGroup(i)` = group of a block.

### 10.2 Merge runs / doors / vehicle parts inside moving groups
* BLOCK-GEN's `ExoBlockMerge::ComputeRuns` still runs on the whole snapshot; afterwards every run that touches a block
  with `BlockJointGroup > 0` is dropped and `MergeHandled` is cleared for all of its blocks. Those blocks then render
  through the legacy per-block mesh/material path inside their group ISMs (root runs keep merging unchanged; no
  duplicates, no gaps). A merged run never spans a joint boundary.
* Complete **doors / garage doors** in moving groups: no dynamic leaf component is built; the door renders its complete
  mesh as a static group instance (follows the joint motion, no swing animation). Root-group doors keep their dynamic
  leaves and animation.
* **Wheels / tracks** in moving groups: no dynamic wheel/track instance is built (avoids conflicts with VEH-CORE's
  dynamic instance code); the block renders its static mount/housing mesh (`VehicleMountMeshPath`, else the authored
  mesh) inside the group, oriented with the standard vehicle yaw/centre pivot, so it follows the joint motion.
  Root-group vehicles keep the full spin / steer / suspension / track animation and `ApplyVehicleRuntime`.
* Wind / hydro turbine rotors (`RotorMaxRadPerSec > 0`) and glazing (`Glass`, `Window` no-shadow ISM path) are
  unchanged; mech blocks have `RotorMaxRadPerSec = 0` so the turbine rotor pass ignores them.
* `ClearAllInstances()` / rebuilds destroy the group components and group ISMs and reset all joint caches.

### 10.3 Seats, camera, riders on moving groups
* Actor API: `GetJointBlockDelta(BlockIndex)` / `GetJointGroupDelta(GroupIndex)` return the composed, per-frame
  extrapolated structure-local delta (`rest -> animated`) of the block's joint group (identity for root blocks).
* `UExoConstructionSubsystem::UpdateSeatedRiders` (and the local seated camera in
  `AExoPlayerController::UpdateSeatedCamera`, ~10 lines) apply the seat block's joint delta to the seat eye point and
  seat forward vector: `LocalEye = FrameRot^-1 * (SeatEye - FrameOrigin)`, `SeatEye' = FrameOrigin + FrameRot *
  Delta(LocalEye)`, `SeatForward' = FrameRot * Delta.Forward(LocalRot * +X)`. A seat placed on a rotor / hinge /
  piston-driven group (or nested group) therefore rides and turns with it, on server proxies and on the local client,
  including the local camera yaw (the camera follows the rotating group).
* Limitation: the seat delta uses the actor's visual/extrapolated pose; on a dedicated server there is no actor, so
  riders there use the rest pose (no cameras exist on dedicated servers either).

### 10.4 Phase-2 notes / remaining limitations
* Wheels/tracks inside moving groups do not animate their wheel spin / steering / suspension (static mount mesh);
  tracks and wheels in root groups are unchanged. A steering hinge on a rover (see §6) steers the wheels via the
  physics steering assist and the wheels keep their normal dynamic instances as long as they are rendered in the
  root group; when the steering hinge makes the wheel side a moving group, the front wheels render as static mounts
  inside the group and still turn with the hinge (their `SteerDeg` steer offset is also applied, redundant but
  harmless).
* Doors inside moving groups do not animate. Complete glass / window blocks inside moving groups use the same
  own-material, no-shadow group ISM creation as on the root (empty stage material override -> the authored mesh keeps
  its `M_Con_Glass` materials; fallback cube would use the default material).
* `bFlip = 1` (moving side = B side): the head/rod mesh is always drawn on the +X face and rotates / extends with the
  moving group; it is not mirrored to the B side (visual limitation only; block motion is correct).
* Joints remain kinematic (see §7): no collision of moved blocks, no power draw, occupancy stays at rest cells.
* `ExoVehTrace` / `ExoVehInfo` / `ExoVehSet` / `ExoVehInput` / `ExoVehBuildTest` / `ExoVehTeleport` are untouched.

### 10.5 Build / test status (this pass)
* Editor build (`ExoWorldEditor Win64 Development`): **Succeeded** (one transient red window from other agents'
  in-flight water files; retried clean).
* Headless `ExoSelfTest`: **971 checks, 1 failure** — the only red row is BLOCK-GEN's
  `Stage 5 blockmerge: straight runs ... door blocks never merge (1,1,1,1,0)` (`bDoorSplit = 0`, a pure
  `ExoBlockMerge` test independent of joints: a door block id is still treated as mergeable in that test). All 19
  `Stage 6.0 joints` checks pass; `Stage 5 blocks selftests: 16 passed`, `Stage 5 grid selftests: 35 passed`,
  vehicle suites pass.
* Headless vehicle hinge steering numbers: `units=4, turn=-28.4 deg, hinge=-30.0, front steer=30.0` after 2 s;
  reversed `hinge=+30.0, steer=-30.0` after steering right.
* Not verified live (no windowed QA run in this pass): visual head/rod alignment in the actor, nested transforms on
  screen, seated camera riding a moving group, multiplayer sync latency, QA commands in a live session. Headless
  coverage: topology, transforms, solver, persistence, steering physics, selftest graph; actor rendering is covered
  only by compilation + code review.

---

## 11. Fix после live QA (`STAGE_6_LIVE_QA.md` §2.2–2.3)

Live QA found two render bugs (simulation was correct): door / garage leaves did not show ("missing door leaf mesh") and
hinge (and rotor) groups did not visibly rotate while the piston seemed to move. Root causes and fixes:

### 11.1 Door / garage leaf mesh path (`BuildDoorLeaf`, `ExoStructureActor.cpp`)
* Cause: `Def.MeshCompletePath.Replace(".", "_leaf.")` produced `/Game/.../SM_Con_door_wood_leaf.SM_Con_door_wood` -
  the package got `_leaf` but the object name stayed `SM_Con_door_wood`, so `LoadObject` resolved nothing and
  `BuildDoorLeaf` returned early (no leaf component at all).
* Fix: rename BOTH parts of `"<pkg>/<name>.<object>"` -> `"<pkg>/<name>_leaf.<object>_leaf"` (and append `_leaf` to
  package-only paths): `SM_Con_door_wood_leaf.SM_Con_door_wood_leaf`, `SM_Con_door_metal_leaf...`,
  `SM_Con_garage_door_leaf...`. Verified live: the run log has no `ExoBlockActor: missing door leaf mesh` warnings
  and the leaves render in all door / garage shots.

### 11.2 Door leaf stayed static at the closed pose / never received its pose
* Cause: after the mesh loaded, the new leaf `UStaticMeshComponent` was still at its default identity relative
  transform (actor origin) until `UpdateDoorLeaves` applied `ComputeDoorLeafTransform`. `BuildDoorLeaf` only set
  `bDoorAnimating = true` when `Open01 != Target01`, and on a toggle rebuild `Open01 = DoorOpenByBlock[block]` was
  missing (UpdateDoorLeaves had never run because the tick was disabled) -> `Open01 = Target01`, so the actor tick
  stayed off, the leaf transform / collision were never applied and the panel never moved. On a rebuild where the door
  already equalled its target (e.g. closed door re-created because `bEnabled` is part of the visual hash) the same
  problem occurred.
* Fix (`BuildDoorLeaf`): always arm the tick for at least one frame (`bDoorAnimating = true` after adding the leaf);
  `UpdateDoorLeaves` applies the pose + collision (`QueryAndPhysics` while `Open01 < 0.25`, otherwise `NoCollision`) on
  the first tick and clears the flag when nothing moves, so the actor disables its tick again when idle. Toggling now
  starts from the previous `DoorOpenByBlock` pose and animates to the new target: door leaves ~100 deg in ~0.35 s
  (speed 2.86/s); garage leaf collapses and slides up under the lintel in ~1.0 s (speed 1.0/s).

### 11.3 Hinge / rotor groups did not rotate (stale sync state)
* Cause: `ComputeVisualHash` (by design) ignores joint pose, so every `StructureSync` after the first took the
  early-return path of `SyncFromStructure`; `SyncedPos` / `SyncedSpeed` were only read in `BuildJointGroups`, so
  `VisualPos` in the actor stayed frozen at the pose of the first build (spawn angle 0). The piston "movement" in the
  first QA was only that start pose, not a live update. Nothing was wrong with the rotation math itself.
* Fix: new `AExoStructureActor::RefreshJointSyncState(S)` runs on every snapshot on the hash-equal path:
  * returns `false` (-> full rebuild) when the joint topology signature changed - `HashJointGraph` covers groups,
    parents, joint blocks, pivots, rest axes (`Axis`), moving sets and block maps (not the pose), so e.g. changing the
    hinge `Axis` via `ExoJointSet` re-parents / re-axes the groups;
  * otherwise refreshes `SyncedPos` / `SyncedSpeed` of every group from the snapshot (`AngleDeg` / `AngularSpeedDegS`
    or `ExtensionCm` / `ExtensionSpeedCmS`); `Tick -> UpdateJointGroups` extrapolates and pulls `VisualPos`, calls
    `SetRelativeTransform(ComputeJointGroupLocal(g))` on the group component (nested `USceneComponent`s compose child
    after parent) and stretches the piston rod;
  * joint-free structures keep the cheap `StructureHasCompleteJoint` check.
* Shared math: `ExoJoints::ComputeGroupLocalTransform(Kind, PivotLocalCm, AxisLocal, Pos)` is now used by both
  `ExoJoints::GetGroupLocalTransform` / `GetGroupDeltaTransform` (API, seats, camera) and
  `AExoStructureActor::ComputeJointGroupLocal`, so the rendered group pose is exactly the solver/API transform.
* New headless selftest #20 (`actor group application consistency`): hinge 45 deg rotates the beam about the hinge
  block centre (position + orientation basis; 0 deg = rest), scene-graph composition `Local(g) * World(parent)` equals
  `GetGroupDeltaTransform` for nested rotor(+90)/hinge(+45) and piston(+60)/hinge(+90) chains, rotor 90 deg turns the
  block +Y basis to +Z. `ExoJoints::SelfTests` is now 20 checks.

### 11.4 Live verification (Editor `-game`, windowed 1600x900, fresh slot `QA60Fix`)
Driver: `Scripts/qa_stage60fix.py` (same `Exo.UI.QAScript` / PrintWindow harness as `qa_stage60.py`, own output dir
`Saved/QA/stage60fix/`, log `Saved/Logs/qa_stage60fix.log`). Final run: 33/33 marks, 20 screenshots, clean shutdown
(own Editor terminated, no processes left); `Config/DefaultInput.ini` untouched.

| Shots | What is visible |
| --- | --- |
| `fix_01_doors_closed` | Block demo stand: wood door (local x=0) and metal door (x=2) both show their leaf panels inside the frames |
| `fix_02_door_wood_open` | After `ExoToggleBlock 1 8`: wooden leaf swung ~100 deg out of its frame toward the viewer, doorway open; metal door unchanged |
| `fix_03_door_wood_closed_again` | Toggle 8 again: wooden leaf back in the frame (pivot at the hinge jamb) |
| `fix_04_door_metal_opening` / `fix_05_door_metal_open` | Toggle 11: metal leaf mid-swing at 0.5 s, then fully open (grey leaf perpendicular to the wall, doorway clear) |
| `fix_06_garage_closed` | 3x3 garage door: sectional leaf with 4 windows fills the frame |
| `fix_07_garage_opening` / `fix_08_garage_open` | Toggle 21: leaf collapsed upward (~1/3 height at 0.5 s), then rolled up to a thin strip under the lintel, full opening clear |
| `fix_09_hinge_t0` → `fix_10_hinge_45` → `fix_11_hinge_-45` | Hinge rig (structure 2, Axis Z): wooden arm extended to the left at spawn, rotated away at +45 deg, swung toward the camera at -45 deg around the hinge pivot; 3 iron base blocks stay fixed; `ExoJointInfo` 45.0 -> -45.0 |
| `fix_12_rotor_t0` .. `fix_14_rotor_t2` | Rotor rig (structure 3, Spin 90 deg/s) from a 3/4 view: planked top face / X-braced side / other faces roll past as the beam spins about the +X axis through the block centre; head flange turns with it, iron base fixed |
| `fix_15_rotor_angle_p45` / `fix_16_rotor_angle_m45` | Rotor in Angle mode holding +45 deg (X-braced side face) vs -45 deg (flat panel side face) - a 90 deg roll about the rotor axis, held statically |
| `fix_17_piston_t0` → `fix_19_piston_ext` → `fix_20_piston_retract` | Piston rig (structure 4): beam flush at the housing at t0, shifted ~1 m along +X at 120 cm extension (rod collar visible between housing and beam), retracting toward 0 after `ExoJointSet 4 3 7 0` |

### 11.5 Build / tests after the fix
* Editor build (`ExoWorldEditor Win64 Development`): **Succeeded**.
* Headless `ExoSelfTest`: **972 checks, 0 failures** (was 971 / 0 before adding selftest #20; `Stage 6.0 joints`
  20 passed / 0 failed; the earlier BLOCK-GEN `blockmerge` red row is green again).
* Not covered: nested rotor+hinge rigs rendered live (covered headless by selftest #20 / transforms tests), seats and
  camera on a moving group in a live session, multiplayer joint sync latency.
