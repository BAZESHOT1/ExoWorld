# Stage 5.4 — Dynamic structures (mass / centre of mass / buoyancy) and Pilot Seat (BACKEND)

User request:
- **#4**: structures not connected to the ground by a single block automatically become dynamic (movable) with
  **Weight** (sum of block + inventory mass) and **buoyancy** (real per-block buoyancy physics with a centre of mass) —
  the foundation for rovers, mobile bases and robots.
- **#3**: new control block **Pilot Seat** (`pilot_seat`): sit in it with F and open its menu; it shows everything the base
  panel shows but is meant for mobile bases (wheels, tracks, legs later).

Owned files changed: `Construction/ExoConstructionSubsystem.h/.cpp`, `Construction/ExoStructureActor.h/.cpp`,
`Construction/ExoConstructionPersistence.cpp`, `Construction/ExoBaseSummary.h/.cpp` (pure `ExoDyn` helpers + selftests),
`Character/ExoPlayerController.h/.cpp`, `Character/ExoPlayerCharacter.h/.cpp` (seated state only),
`Stage4/ExoInteraction.cpp` (PilotSeat prompt + seated gate), `STAGE_5_4_DYNAMICS.md` (new).
Not edited: `ExoConstructionTypes.h`, `ExoBlockRegistry.*`, `UI/*`, `Water/*`, `Stage4/ExoBuildComponent.*`,
`Construction/ExoGridMath.*`, `ExoGridSnap.h`, `ExoStructureOps.h`, `Tests/ExoSelfTestCommandlet.cpp`.

## 1. Mass / weight / centre of mass (pure helpers in `ExoDyn`, `Construction/ExoBaseSummary.h/.cpp`)

`FExoStructure` fields already in the contract are filled by `ExoDyn::RecomputeMassProperties(S)`:

| Field | Formula |
|---|---|
| `BlockMassKg` | Σ over physical blocks (`Progress > 0`; frames at 0 are ghosts) of `Def.MassKg`, fallback when `MassKg <= 0`: occupied cell bbox volume (m³) × **600 kg/m³** |
| `InventoryMassKg` | Σ over every block's `InputItems` + `OutputItems` of `ExoItems::Find(ItemId)->MassKg × Count` (items are attributed to the block's centre) |
| `TotalMassKg` | `BlockMassKg + InventoryMassKg` |
| `CenterOfMassLocalCm` | Σ m_i × localCentre_i / TotalMass (blocks: centre of the occupied cell box; inventory mass uses its storage block centre). Falls back to the local bounds centre when total mass is 0 |
| `BuoyancyVolumeCm3` | Σ `Def.BuoyancyVolumeCm3` (fallback when 0: occupied cell bbox volume cm³) |
| `GravityForceN` | `TotalMassKg × 9.81` |

Refresh points: every structure mutation (`MarkDynamicsDirty` in add/upgrade/remove/split/merge/place/move-item/queue-item
moves, load, `InstallLoadedStructures`), plus a ~2 Hz periodic refresh in `TickDynamics` (inventory changes from industry /
item network every tick), plus every physics substep for dynamic structures.

## 2. Grounded vs dynamic classification

`ExoDyn::IsStructureGrounded(S, TerrainHeightAt, 12 cm, bOutTerrainKnown)`:
- collect the world AABBs of all physical blocks (`ExoStructureOps::BlockWorldBounds`);
- `LowestZ` = minimum block bottom; sample terrain height at the centre + 4 XY corners of every block whose bottom is within
  12 cm of `LowestZ`; grounded if `LowestZ <= max(terrain samples) + 12 cm`;
- **terrain unknown** (chunk subsystem not initialized, or no sample valid) → treated as **grounded** (no runaway physics);
- no physical blocks (e.g. frames only) → grounded.

`UExoConstructionSubsystem::TickDynamics(Dt)` (called from `SimTick`, 10 Hz):
- classifies dirty structures / all structures at 2 Hz / every dynamic structure every tick;
- flip to dynamic: zero velocities, `bGrounded=false; bDynamic=true`, log
  `Con: structure %d became DYNAMIC (mass %.1f kg, buoyancy %.0f cm3)`, `BroadcastStructureSync`;
- flip to grounded: zero velocities, `ClearBuoyancy`, keep resting `OriginCm`/`Rotation`, log
  `Con: structure %d became GROUNDED (...)`, `NotifyWaterConstructionChanged(bounds)`, `BroadcastStructureSync`;
- a dynamic structure that touches terrain during physics (`StepDynamicPhysics` returns true and classification says
  grounded) immediately becomes grounded and logs `Con: structure %d landed -> GROUNDED (...)`.

## 3. Buoyancy physics (`ExoDyn::ComputeBuoyancy` / `StepDynamicPhysics`, 10 Hz with 2 substeps of Dt/2)

Constants (`ExoDyn`): `WaterDensityKgM3 = 1000`, `GravityMS2 = 9.81`, `GroundToleranceCm = 12`, `MaxTiltDeg = 30`,
`MaxAngularVelocityDegS = 75`, `WaterDragCoefficient = 1.1`, `WaterLinearDamping = 1.2 /s`, `AirLinearDamping = 0.15 /s`,
`WaterAngularDamping = 4.0 /s`, `AirAngularDamping = 0.8 /s`, `MetacentricStiffness = 22 /s²`, sleep thresholds
`1.0 cm/s`, `0.4 deg/s`, `3 N`, `MaxLinearSpeedCmS = 3000 cm/s`.

**Submersion & forces** (`ComputeBuoyancy(S, WaterSurfaceAt, &CoBLocal)`):
- per physical block, world AABB `[zmin, zmax]`, water surface `Zs` sampled at the block's XY:
  `frac = clamp((Zs - zmin) / max(1, zmax - zmin), 0, 1)`, `V_sub_i = BuoyancyVolume_i × frac`;
- `SubmergedVolumeCm3 = Σ V_sub_i`, `SubmergedFraction = V_sub / max(1, BuoyancyVolumeCm3)`,
  centre of buoyancy = Σ V_sub_i × centre_i / Σ V_sub_i (local);
- `BuoyancyForceN = 1000 × 9.81 × V_sub × 1e-6`, `GravityForceN = TotalMassKg × 9.81`,
  `NetForceN = BuoyancyForceN − GravityForceN` (positive up).

**Water surface source in the subsystem**: the ring sampler `WaterAtForStructure` samples
`UExoWaterSubsystem::GetColumnSurface` at **8 points 2.5 m outside the structure bounds** and averages the wet ones (dry
ring → no water). Reason: RIVERS' watertight construction treats the structure's own solid cells as walls and displaces
their water, so sampling the structure's own columns reads dry cells once it enters the water; the ring sees the free
surface around the body. Terrain height comes from `UExoChunkSubsystem::GetTerrainHeightCm(X, Y)`.

**One substep** (`StepDynamicPhysics(S, TerrainHeightAt, WaterSurfaceAt, dt)`):
1. `RecomputeMassProperties`; `ComputeBuoyancy`; `Mass = max(1, TotalMassKg)`; `SubFrac = clamp(SubmergedFraction,0,1)`.
2. Linear: `v.z += (NetForceN / Mass) × 100 × dt` (N/kg → cm/s²); linear damping `v *= exp(-lerp(0.15, 1.2, SubFrac) dt)`;
   quadratic drag when in water: `F_d = 0.5 ρ Cd A_ref |v|²` with `A_ref = max(V_sub, 0.02 V_full)^(2/3)` (m²), applied as a
   velocity decrement clamped to |v|; clamp |v| ≤ 3000 cm/s.
3. Angular (world-space angular velocity vector, deg/s): inertia scalar `I = Σ m_i (|r_i|² + d_i²/6)` (kg·m², `r_i` from
   CoM, `d_i` = block box diagonal); buoyancy torque about the CoM `(CoB − CoM) × (0,0,BuoyancyForceN)` → `α = τ / I`;
   waterplane restoring `α += AxisN × k_meta × tiltRad × SubFrac` where `AxisN = normalize(Up × WorldUp)` rotates `Up`
   toward upright; angular damping `ω *= exp(-lerp(0.8, 4.0, SubFrac) dt)`; clamp |ω| ≤ 75 deg/s.
4. **Sleep**: floating (`SubFrac > 0.02`), |v| < 1 cm/s, |ω| < 0.4 deg/s, |NetForceN| < 3 N → zero velocities and skip
   integration until the force balance changes (water level, mass, load).
5. Integrate rotation about the centre of mass: `CoM_w = Origin + R·CoM_local`, `dQ = AxisAngle(ω, |ω| dt)`,
   `R' = dQ·R`, `Origin' = CoM_w + dQ·(Origin − CoM_w) + v·dt`.
6. Tilt clamp: if tilt from world up > 30°, rotate about the CoM back to 30° and halve ω.
7. Terrain collision: after integration sample terrain at the lowest block's centre + 4 corners; penetration
   `terrainZ − lowestZ > 0` → `Origin.Z += penetration`, `v.z = max(0, v.z)`, `ω *= 0.25`; within 12 cm of terrain →
   report contact (caller grounds the structure). No horizontal terrain collision yet; horizontal motion is damped.
8. NaN / non-finite guard: velocities zeroed, position kept.

No water + dynamic → free fall (`NetForceN = −GravityForceN`) until terrain contact → grounded.

## 4. Motion sync + client interpolation

- `ExoDyn::MakeMotionSyncEvent(S)` → `FExoConEvent{Type = StructureMotionSync (12), GridId = Id, IntA = GridKind,
  VecA = OriginCm, RotA = Rotation, FloatA..C = LinearVelocity, FloatD = |AngularVelocity|}`.
- Authority (`TickDynamics`): emitted at most once per SimTick (10 Hz) only when origin moved > 0.15 cm, rotation changed
  > 2e-4 rad or speed > 2 cm/s; the local authority actor is also fed `SetMotionTarget` (EmitEvent does not echo to the
  listen host). Moving solids notify the water construction masks (`NotifyWaterConstructionChanged(old ∪ new bounds)`)
  throttled to every 25 cm of travel; landing/grounding always notifies.
- Client (`HandleEvent` → `StructureMotionSync`): `ExoDyn::ApplyMotionSyncEvent` updates `OriginCm`/`Rotation`/velocity,
  calls `AExoStructureActor::SetMotionTarget(origin, rotation, speed, angSpeed)` and notifies water for old ∪ new bounds.
- `AExoStructureActor`: `SetMotionTarget` (snap when > 200 cm away), `Tick` interpolates actor transform toward the target
  with `α = 1 − exp(−12 dt)` (location lerp + quaternion slerp), snaps when within 0.15 cm / 1.5e-4 rad and stops ticking
  when neither rotors nor motion are active. `SyncFromStructure` always refreshes the motion target (never fights the
  interpolation; first sync / far teleport snaps). `CachedWorldBounds` follows the interpolated translation.

## 5. Persistence

`structures.exost` additive structure-level fields (defaults in brackets for older saves):
`"dynamic"` [false], `"grounded"` [true] (grounded wins over a stale dynamic flag), `"blockMassKg"`, `"inventoryMassKg"`,
`"totalMassKg"`, `"com": {x,y,z}`, `"buoyancyVolumeCm3"`, `"submergedVolumeCm3"`, `"submergedFraction"`,
`"buoyancyForceN"`, `"gravityForceN"`, `"netForceN"`, `"linearVelocity": {x,y,z}`, `"angularVelocity": {x,y,z}`.
The live `origin` / `rotation` are always saved, so a dynamic structure reloads at its last transform; `LoadFromDisk` /
`InstallLoadedStructures` mark everything dirty so the next dynamics tick recomputes masses, restores grounding and lets
a saved mid-air dynamic structure resume falling. Export → import → export stays byte-identical.

## 6. Pilot seat (server authoritative)

- **Request**: `EExoConRequestType::SitSeat = 19` (`A = StructureId, B = BlockIndex, C = 1 sit / 0 stand`), handled by
  `UExoConstructionSubsystem::HandleSitSeat` (dispatched from `HandleRequestServer`; `Server_ConRequest_Validate` upper
  bound extended to `SitSeat`).
- **Sit validation** (server): player alive & not seated; structure/block exist; block is complete and
  `Def.Family == PilotSeat`; `CanUseStructure(S, PC)`; reach ≤ 500 cm (+100 slack) from the eye to the seat block centre;
  the seat is not occupied by another seated player. On success the player is seated, crouched, and the pawn is teleported
  (`TeleportPhysics`, zero velocity, `MOVE_None` via `SetSeatedState(true)`) so the camera (`CrouchedCameraZ = 46`)
  sits at the seat eye point = block world AABB centre + 20 cm. Log `Con: SitSeat player %d sat in seat structure=%d block=%d ...`.
- **Stand**: always allowed while seated. The player is placed beside the seat: block centre + structure-local +Y × 90 cm,
  `Z = terrain height + 90 + 4 cm` (falls back to the structure base when terrain is unknown), `UnCrouch`, seated state
  cleared, movement restored. Log `Con: SitSeat player ... stood up from seat structure=%d block=%d -> (...)`.
- **Auto-stand**: seat block removed / structure split/merged away / loaded saves without the seat
  (`ValidateSeatedPlayers` after removals, merges, loads and every 0.5 s), player death (`NotifyPlayerDied`), respawn
  (`Server_RequestRespawn`). Standing up never needs reach or a valid seat.
- **Seated character state** (`AExoPlayerCharacter`): `bSeatedState` + `SetSeatedState(bool)` mirror the Stage 5.2 dead
  state — `CanProcessInput()` false, `Tick` skips gameplay updates (movement, axe/mining/mallet/build) and stops movement,
  `CharacterMovement` disabled (`MOVE_None`, no gravity). `GetCrouchedCameraZ()` exposes the camera offset.
- **Riding**: `UpdateSeatedRiders(S)` re-parks seated players on the seat eye point whenever their dynamic structure moves
  (so a pilot rides a floating / falling platform; the seat eye yaw is not rotated with the structure yet).
- **Controller API** (`AExoPlayerController`): `RequestSitSeat(StructureId, BlockIndex, bSit)` (authority → direct
  subsystem request, client → `Server_ConRequest`), `IsSeated()`, `GetSeatedStructureId()`, `GetSeatedBlockIndex()`,
  server `SetSeatedState_Server(...)` + `Client_OnPilotSeatChanged(bool bSeated, int32 StructureId, int32 BlockIndex)`
  (executes locally on the listen host; the owner client mirrors the state, sets the pawn seated state and calls
  `UExoUISubsystem::OpenPilotPanel/ClosePilotPanel` through a detection idiom). While seated, `HandleUIInteract` (F) with the
  pilot panel closed stands the player up.
- **Interaction** (`ExoInteraction`): complete `PilotSeat` block → `EExoInteractKind::SitSeat`, key `F`,
  action `Сесть`/`Sit`, target = block name («Кресло пилота»), sub-target `Панель пилота`/`Pilot panel`; `Execute` calls
  `PC->RequestSitSeat(StructureId, BlockIndex, true)`. While seated `Compute` returns invalid (no world prompts).
- **UI**: UI-BASE's pilot panel (SExoBasePanel in pilot mode) shows the base summary with the dynamics card (weight,
  buoyancy, submerged fraction, forces, centre of mass, "Динамическая структура") using the synced structure fields.

## 7. QA exec commands (on `AExoPlayerController`)

`ExoDynInfo` (logs every structure: dynamic/grounded, masses, CoM, buoyancy volume, submerged volume/fraction, forces,
velocities, tilt, origin, terrain/water Z under it), `ExoDynTest [0 wood|1 stone|2 mixed] [0 ground|1 over water]` (spawns a
3×3 platform of completed blocks 3 m above the ground / above a searched water spot with all 5 footprint columns wet,
teleports the player to a vantage point), `ExoPilotTest` (3×3 wood platform + completed `pilot_seat` 3 m above ground),
`ExoSitSeat [sid] [block]`, `ExoStandUp`.

## 8. Selftests (`ExoDyn::SelfTests`, called from `ExoBase::SelfTests` → wired in `ExoSelfTest`)

All 9 checks pass:
1. data: `wood_block`/`stone_block`/`container`/`pilot_seat` defs resolve with MassKg + BuoyancyVolumeCm3 (wood lighter than water, stone heavier than its displacement).
2. mass/CoM/buoyancy volume: container with iron_ore ×10 + plank ×5 + wood block → exact Block/Inventory/Total mass, weighted CoM X, frame (Progress 0) ignored, volume sum, gravity force.
3. grounded: lowest face within 12 cm of terrain (0 and +10 cm grounded, +15 cm dynamic), unknown terrain → grounded, raised terrain grounds, frame-only grounded.
4. submerged fraction & forces: 30 % / 0 % / 100 % cases, `BuoyancyForceN = ρ g V_sub`, net = buoy − gravity, volume-weighted centre of buoyancy.
5. wood 1 m cube dropped from 3 m into deep water: converges to `SubmergedFraction = mass/(ρV)` (±0.05), |NetForce| small, draft ≈ 18 cm, no NaN, sleeps (no further drift).
6. stone 1 m cube: sinks (net < 0), lands on the bed at zmin = terrain (−400), grounded, fully submerged.
7. angular: rolled 20° floating 2-block raft restores toward upright (tilt clamped ≤ 30°, |ω| ≤ 75 deg/s, final tilt < 12°); CoB offset torque lowers the raised side (+Y torque).
8. transitions + sync + JSON: airborne cube falls (~g), lands and grounds, loses support → dynamic again; `StructureMotionSync` payload + `ApplyMotionSyncEvent`; JSON round-trip of all dynamic fields (stable re-export), legacy JSON defaults to grounded.
9. pilot seat helpers: eye = block centre + 20 cm, stand = block centre + local +Y 90 cm at terrain + half-height; yaw-90° structure rotates the stand point.

## 9. Build / QA evidence

- Editor build: `Result: Succeeded` (through concurrent agents' transient errors and Live Coding locks).
- `ExoSelfTest`: my Stage 5.4 dynamics/pilot-seat checks all `[PASS]`; the only remaining failures in the last run
  (467 checks, 13 failures) are RIVERS' in-progress `Stage 5.4 rivers ...` / `Stage 5.2 rivers ...` hydrology checks (not
  this work). All Stage 5.2 base, Stage 5.3 watertight, build-snap and UI checks pass.
- Windowed QA (1600×900 `-game`, slot `QADYN54g`, lake at (-49483, -5935), `Exo.UI.QAScript`):
  ```
  ExoDynTest: created structure 1 with 9 block(s) (wood over water) at origin (-49300, -6100, 1944), baseZ=1643.2
  Con: structure 1 became DYNAMIC (mass 1620.0 kg, buoyancy 9000000 cm3)
  [19 s later] ExoDynInfo: struct #1 DYNAMIC mass=1620.0 kg CoM=(150,150,50) buoyVol=9000000 sub=1620229 (18.0%)
      Fbuoy=15894.5 Fgrav=15892.2 Fnet=2.3 N vel=(0,0,0) angVel=0 tilt=0.0 origin=(-49300,-6100,1615.6) terrainZ=512.7 waterZ=1600.0
  ExoDynTest: created structure 2 with 9 block(s) (stone over water) ...
  Con: structure 2 became DYNAMIC (mass 9900.0 kg, buoyancy 9000000 cm3)
  [6 s later] ExoDynInfo: struct #2 DYNAMIC mass=9900.0 kg sub=9000000 (100.0%) Fbuoy=88290.0 Fgrav=97119.0 Fnet=-8829.0 N vel=(0,0,-63.7)
  Con: structure 2 became GROUNDED (mass 9900.0 kg, origin -48700.0, -6900.0, 807.9)      (lake bed, terrain 733.3)
  ExoPilotTest: created structure 3 with 9 blocks + pilot_seat block=9 at origin (-48400, -7100, 1573)
  Con: SitSeat player 256 sat in seat structure=3 block=9 'pilot_seat' (seat eye -48250.0, -6950.0, 1767.2).
  [pilot panel open on the floating platform] ExoDynInfo: struct #3 DYNAMIC mass=1705.0 kg sub=1654821 (16.5%) ...
  Con: SitSeat player ExoPlayerController_0 stood up from seat structure=3 block=9 -> (-48250, -6860, 916).
  ```
  The wood 3×3 platform fell 3 m into the lake, plunged and settled at **18.0 % submerged** with `NetForceN = +2.3 N`
  (equilibrium for 1620 kg / 9 m³ = 18.0 %), the stone 3×3 platform followed **NetForceN = −8829 N** down to the lake bed and
  grounded, and the pilot-seat platform floated with the player seated (pilot panel showing «Вес 1705 кг», «Плавучесть 15 %
  1.47 м³ / 10 м³», «Архимед 14.4 кН / Тяжесть 16.7 кН / Баланс −2.33 кН», «Динамическая структура (не связана с землёй)»).
- Screenshots: `Docs/Screenshots/stage54_dyn_wood_float.png` (wood platform floating at the lake surface),
  `stage54_dyn_stone_sink.png` (stone platform awash/sinking), `stage54_pilot_seat_sit.png` (pilot panel open on the
  floating seat).

## 10. Limitations / notes

- Buoyancy is per-block with a structure-wide water surface sampled on a ring 2.5 m outside the bounds (see §3): tilted
  bodies use vertical AABB spans (approximate submerged volume), not exact clipped geometry. RIVERS' watertight
  construction displaces water from the structure's own cells, which raises the ring level around a floating body slightly
  (emergent Archimedes-style rise, the platform floats ~15 cm above the far-field water line).
- Water columns are only queried where the water simulation is initialized and loaded (near the player / active region);
  a dynamic structure far from the loaded water region sees no water and may fall until it becomes active.
- No horizontal collision with terrain or other structures; no propulsion / thrusters / wheels / legs yet (the pilot seat
  is the control point for them; a seated player rides a moving structure). Movement is horizontal-damped; a dynamic
  structure drifting horizontally is not stopped by terrain.
- One player per seat; seated players look in the current view direction (mouse look is blocked while seated since the
  character input is gated); the pilot panel is the interaction surface. `Client_OnPilotSeatChanged` opens/closes
  `UExoUISubsystem::OpenPilotPanel/ClosePilotPanel` through a compilation-time detection idiom (UI-BASE's methods are
  present and used).
- Seated state is mirrored on the owner via a Client RPC; remote clients see the crouched pose at the seat (the
  authority pawn is crouched and replicated). If the structure keeps moving, seated pawn positions are updated each tick
  on the server (teleport), which replicates to clients.
- `pilot_seat` has no mesh dependency in code; if `/Game/Construction/Meshes/SM_Con_pilot_seat` is missing the block falls
  back to the cube mesh in `AExoStructureActor` like any other block.
