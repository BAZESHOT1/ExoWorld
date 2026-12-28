# ExoWorld — Water Physics (Stage 3)

Buoyancy, hydrodynamic drag, floating/sinking debris, test probes and the player's water locomotion
(wading, swimming, diving, climbing out). This document covers:

| File | Responsibility |
| --- | --- |
| `Source/ExoWorld/Water/ExoWaterPhysics.h/.cpp` | Pure buoyancy/drag helpers (no UObject) + `UExoWaterBuoyancyComponent` for physics actors. |
| `Source/ExoWorld/Physics/ExoDebrisField.h/.cpp` | Pooled Chaos fragments: water forces while in water, `SpawnWaterProbe()` test bodies. |
| `Source/ExoWorld/Character/ExoPlayerCharacter.h/.cpp` | Player water state machine (Dry / Wading / Swimming), wading slowdown + current, 3D swimming, diver camera flags. |
| `WATER_PHYSICS.md` | This document. |

Water sampling comes from `UExoWaterSubsystem` (`Water/ExoWaterSimulation.h`):
`QueryWaterAt(WorldPosCm)` returns `FExoWaterQueryResult` = `bInWater`, `WaterSurfaceZcm` (free surface
elevation), `SubmersionCm` (how deep the queried point is below the surface), `ColumnDepthCm`
(surface to terrain bed at this XY), `Velocity` (flow, cm/s), `FlowSpeedCmS`, `bWaterfall`.

---

## 1. Units & constants

ExoWorld is Unreal-native: **centimetres, seconds, kilograms, radians**, Z up.

| Quantity | Unit | Notes |
| --- | --- | --- |
| Force | `kg·cm/s²` | Unreal force unit. **1 N = 1 kg·m/s² = 100 kg·cm/s².** |
| Torque | `kg·cm²/s²` | Unreal torque unit. |
| Water density ρ | `1000 kg/m³ = 0.001 kg/cm³` | 1 litre = 1000 cm³ = 1 kg. |
| Gravity g | `980 cm/s²` | `ExoWaterPhysics::GravityCmS2`; matches UE default gravity. |

Constants in `namespace ExoWaterPhysics`:

| Constant | kg/m³ | Behaviour |
| --- | --- | --- |
| `WaterDensityKgM3` | 1000 | |
| `AirDensityKgM3` | 1.2 | |
| `WoodDensityKgM3` | 600 | floats: equilibrium 60 % submerged |
| `CutWoodDensityKgM3` | 620 | floats: 62 % submerged (axe chips / timber) |
| `MetalDensityKgM3` | 7800 | generic structural metal, sinks |
| `SandDensityKgM3` | 1500 | sinks (registry default 1500) |
| `SoilDensityKgM3` | 1600 | sinks (registry default 1600) |
| `StoneDensityKgM3` | 2600 | sinks (registry default 2600) |
| `IronDensityKgM3` | 4300 | sinks (registry default) |
| `CopperDensityKgM3` | 4100 | |
| `GoldDensityKgM3` | 6600 | |
| `SilverDensityKgM3` | 4600 | |
| `UraniumDensityKgM3` | 6200 | |
| `CobaltDensityKgM3` | 4900 | |
| `PhiloniteDensityKgM3` | 3600 | |

`GetWaterDensityKgM3()` returns 1000; `GetMaterialDensityKgM3(EExoMaterial)` maps every
`EExoMaterial` to the table above (same numbers as `FExoMaterialRegistry` defaults, so debris mass and
buoyancy agree). Nothing in the *terrain* material palette is lighter than water, so all dig/collapse
fragments sink; floating wood is represented by objects/probes with `WoodDensityKgM3` (600) or
`CutWoodDensityKgM3` (620).

---

## 2. Buoyancy & drag model

### 2.1 Body — `FExoBuoyancyBody`

| Field | Unit | Meaning |
| --- | --- | --- |
| `MassKg` | kg | Mass. Density = `MassKg / (VolumeCm3 * 1e-6)` kg/m³. |
| `VolumeCm3` | cm³ | Envelope volume (1 m³ = 1,000,000 cm³). |
| `HeightCm` | cm | Vertical extent used for the submerged fraction. `0` → derived as `VolumeCm3^(1/3)` (equal-volume cube side). |
| `CenterOfMassOffsetCm` | cm (world) | Vector from the geometric centre to the centre of mass; drives the righting torque. |
| `DragAreaCm2` | cm² | Reference cross-section for quadratic drag. |
| `WaterDragCoeff` | – | Quadratic drag coefficient Cd (~0.5 sphere, ~1.1 tumbling chunk). |
| `LinearDragCoeff` | 1/s | Extra Stokes-like linear drag rate (keeps slow motion stable, lets floaters settle onto the water velocity). |
| `AngularDragCoeff` | 1/s | Linear angular drag rate. |
| `FloatHeightOffsetCm` | cm | Optional vertical shift of the body centre for the submerged-fraction estimate (0 for all current users). |

### 2.2 Submerged fraction

`ComputeSubmergedFraction(Body, BodyCenterZ, Water)`:

```
BodyBottom = BodyCenterZ + FloatHeightOffsetCm - HeightCm / 2
BodyTop    = BodyCenterZ + FloatHeightOffsetCm + HeightCm / 2
BedZ       = WaterSurfaceZcm - ColumnDepthCm
SubTop     = min(BodyTop, WaterSurfaceZcm)
SubBottom  = max(BodyBottom, BedZ)
SubmergedFraction = clamp((SubTop - SubBottom) / HeightCm, 0, 1)
```

This is the prompt's formula `clamp((SurfaceZ - (CenterZ - Height/2)) / Height, 0, 1)`, extended to
clip against the terrain bed (`BedZ`) so a body resting on a shallow bed cannot be "submerged" into
solid ground. If `BodyBottom >= BedZ` (every floating object and every body resting on the bed) both
forms are identical. `SubmergedFraction = 0` when the column is dry (`ColumnDepthCm <= 0`).

### 2.3 Forces — `ComputeBuoyancyAndDrag(Body, BodyCenterCm, LinearVelocityCmS, Water, InGravityCmS2, Out)`

```
ρ  = 0.001 kg/cm³                        (water density in Unreal units)
Vd = VolumeCm3 * SubmergedFraction        (displaced volume, cm³)
g  = InGravityCmS2                        (980)

BuoyancyForce = (0, 0, +ρ * Vd * g)                    [kg·cm/s²]
WeightForce   = (0, 0, -MassKg * g)                    [kg·cm/s²]
RelVel        = LinearVelocityCmS - Water.Velocity     [cm/s]
QuadRate      = 0.5 * ρ * WaterDragCoeff * DragAreaCm2 * |RelVel| * SubmergedFraction   [kg/s]
LinRate       = MassKg * LinearDragCoeff * SubmergedFraction                            [kg/s]
DragForce     = -RelVel * (QuadRate + LinRate)                                          [kg·cm/s²]
NetForce      = BuoyancyForce + WeightForce + DragForce
LinearAccelerationCmS2 = NetForce / MassKg
```

Additional output fields: `SubmergedFraction`, `SubmergedVolumeCm3`, `BodyDensityKgM3`,
`EquilibriumSubmergedFraction` (= density / 1000), `DragDampingPerSec` (linearized drag rate
`(QuadRate + LinRate) / MassKg`, useful for stability estimates), `bInWater`, `bFloating` (partly in
water **and** density < 1000).

When the body is dry the result is zeroed except `WeightForce = -MassKg*g` and
`LinearAccelerationCmS2 = (0,0,-g)`.

**Equilibrium.** In still water, a floating body stops sinking when buoyancy equals weight:

```
ρ * Vd * g = MassKg * g  →  SubmergedFraction_eq = MassKg / (ρ * VolumeCm3) = density / 1000
```

Wood 600 kg/m³ floats with 60 % of its height below the surface; a 40 cm cube sits with its centre
4 cm below the surface. A body denser than water has `f_eq > 1` and cannot float: it sinks with a
reduced initial acceleration `g * (1 - 1000 / density)` and a terminal speed set by drag. Example
(40 cm cube, stone 2600 kg/m³, Cd 1.15): initial submerged acceleration 603 cm/s² instead of 980,
terminal sink speed ≈ 273 cm/s instead of free fall; in water its speed is capped at ~2.7 m/s.

### 2.4 Angular terms

`ComputeAngularDragTorque(Body, AngularVelocityRadS, SubmergedFraction, OutTorque)`:

```
R       = (3 * VolumeCm3 / (4π))^(1/3)      (equal-volume sphere radius, cm)
Inertia = 0.4 * MassKg * R²                  (solid sphere 2/5 m r²)
Torque  = -AngularVelocityRadS * AngularDragCoeff * SubmergedFraction * Inertia
```

`ComputeBuoyancyAndDrag` also returns `BuoyancyTorque = (-CenterOfMassOffsetCm) × BuoyancyForce`
(buoyancy acts at the geometric centre, weight at the COM) — a righting/tipping moment when the centre
of mass is offset sideways from the geometric centre. The pure linear helper returns zero
`AngularDragTorque` (it has no angular velocity input); call `ComputeAngularDragTorque` from the
integration side.

### 2.5 Application rule: who applies weight?

`NetForce` includes the weight for standalone math / tests / custom integrators. **Inside Unreal,
Chaos already applies gravity (`WeightForce`) to simulating primitives**, so the in-engine helpers
(`UExoWaterBuoyancyComponent`, `AExoDebrisField::ApplyWaterForces`) add only
`BuoyancyForce + DragForce` (plus angular drag torque) with `AddForce(F, NAME_None, false)` /
`AddTorqueInRadians(T, NAME_None, false)`. The component exposes `bApplyWeightForce` for bodies whose
own gravity is disabled — set it only then, otherwise the weight would be counted twice.

`AddForce`/`AddTorqueInRadians` are called with `bAccelChange = false`, i.e. in force units
(kg·cm/s², kg·cm²/s²), matching the helper output.

---

## 3. `UExoWaterBuoyancyComponent` (Stage 4 buildings, props, floats)

`Water/ExoWaterPhysics.h/.cpp` — a `UActorComponent` that can be added to **any** actor whose root
component is a physics-simulating `UPrimitiveComponent`:

```cpp
UExoWaterBuoyancyComponent* Buoyancy = Actor->AddComponentByClass(UExoWaterBuoyancyComponent::StaticClass(), false, FTransform::Identity, false);
Buoyancy->bUseMaterialDensity = true;     // optional: mass = GetMaterialDensityKgM3(Material) * Volume
Buoyancy->Material = EExoMaterial::Soil;  // used with bUseMaterialDensity
Buoyancy->WaterDragCoeff = 1.1f;          // optional tuning (Cd)
```

Tick behaviour (`TG_PrePhysics`):
1. First tick / after `InvalidateBody()`: `RefreshBodyFromOwner()` resolves the owner's root primitive
   and auto-sizes anything left at 0:
   * `VolumeCm3` → world AABB volume × `BoundsVolumeFill` (0.6),
   * `HeightCm` → AABB Z size,
   * `DragAreaCm2` → AABB XY footprint × `BoundsVolumeFill`,
   * `MassKg` → `Material density × Volume` when `bUseMaterialDensity`, else `Primitive->GetMass()`
     (the Chaos mass), else water density × volume.
2. Body centre = `Primitive->GetCenterOfMass() - Rotate(CenterOfMassOffsetCm)` (the local COM offset is
   rotated with the body so the righting torque has a real lever arm).
3. `QueryWaterAt(BodyCenter)`; dry column (`ColumnDepthCm <= MinWaterColumnDepthCm`) or zero submerged
   fraction → zero result, no forces (one cheap query per tick, auto-dormant in air).
4. `ComputeBuoyancyAndDrag(...)` → `AddForce(BuoyancyForce + DragForce)` (plus `WeightForce` only if
   `bApplyWeightForce`), optional `AddTorqueInRadians(angular drag)`.
5. Sleeping rigid bodies are woken only when there is a non-zero force/torque to apply, so a floater
   at equilibrium in still water sleeps normally.

Debug accessors: `GetBody()`, `GetLastResult()`, `IsInWater()`, `GetSubmergedFraction()`,
`IsBodyInitialized()`.

Recommended usage for Stage 4: buildings/floats that should float use a wood-like density
(`bUseMaterialDensity` with a material lighter than 1000, or explicit `MassKg` giving density < 1000);
stone/soil/metal structures sink unless placed on the bed/barrier. Watertight compartment flooding is
not modelled (single body per component).

---

## 4. Debris buoyancy (`AExoDebrisField`)

Every active pooled fragment (dig debris, collapse chunks, water probes) is processed in
`AExoDebrisField::Tick` (tick group `TG_PrePhysics`):

1. The water subsystem is resolved once per tick (`UExoWaterSubsystem::Get(this)`; null-safe — dry
   worlds cost nothing). Inactive slots are skipped, so pooled/inactive fragments cost zero.
2. `ApplyWaterForces` for each active slot:
   * `QueryWaterAt(ComponentLocation)`; if `ColumnDepthCm <= 1.0` → no forces.
   * Body from the slot (built once at `ActivateSlot`, no per-tick allocation):
     * volume: ellipsoid `4/3π·(50·sx)(50·sy)(50·sz)` cm³ for rock-chunk meshes (native radius 50 cm);
       exact cube `sx·sy·sz` m³ for probes (engine cube, 1 m side);
     * mass: Chaos mass actually set on the body (debris: material density × volume clamped 4..600 kg;
       probes: density × volume clamped 0.5..3000 kg);
     * `HeightCm`: `100·(sx·sy·sz)^(1/3)` (equivalent-sphere diameter) for debris, `100·sz` for probes;
     * `DragAreaCm2`: `VolumeCm3^(2/3)` for debris, `10000·sx·sy` for probes;
     * `WaterDragCoeff = 1.15`, `LinearDragCoeff = 0.7`, `AngularDragCoeff = 2.6`.
   * `ComputeBuoyancyAndDrag(...)`; `AddForce(BuoyancyForce + DragForce)`.
   * `ComputeAngularDragTorque(...)`; `AddTorqueInRadians(...)` for water spin damping on top of the
     Chaos angular damping set at activation (0.35 / 1.10 for rock, 0.75 / 1.85 for soil/sand, 0.05 /
     0.30 for probes).
3. **Sleep / wake logic** (important for floating and for performance):
   * `Comp->IsAnyRigidBodyAwake()` — if awake, forces are simply added.
   * If asleep, the body is woken only when the water really pushes it: net upward force
     `BuoyancyZ + WeightZ > 2 % of weight` (e.g. a submerged wooden chip rising) or moving water /
     significant relative drag (`FlowSpeedCmS > 5` or drag > 2 % weight while not pressed to the bed).
     A rock resting on a lake bed or a wooden chip at equilibrium in still water stays asleep at zero
     cost; a chip in a river is woken by the flow and drifts with the current.
4. Lifetime, `CullDistant`, `RecycleAll` are unchanged: floating fragments live until their lifetime
   expires (22 s default for dig debris, 60 s for probes), then `DeactivateSlot` turns physics/collision
   off, hides the component and returns it to the free list. Pool exhaustion still steals the oldest
   active slot.
5. `GetInWaterCount()` reports how many active fragments had water forces applied on the last tick.

Result: soil/sand/stone/ore fragments sink visibly slower than in air and settle on the bed; wooden
chips/probes with density < 1000 bob at the surface (equilibrium fraction = density/1000), follow the
water velocity and get carried by rivers. Because the dig material palette has no wood, floating chips
come from probes or any future debris spawned with `DensityOverrideKgM3 < 1000`.

### 4.1 `SpawnWaterProbe` (console `ExoWaterProbe`)

```cpp
int32 AExoDebrisField::SpawnWaterProbe(const FVector& LocationCm, float DensityKgM3, float SizeCm = 40.0f);
```

* Uses one pooled slot (same free list / oldest-steal policy); returns the slot index or `INDEX_NONE`
  (uninitialised field, null pool).
* Mesh: `/Engine/BasicShapes/Cube` (falls back to the rock mesh list when missing), scale = `SizeCm/100`.
* `DensityKgM3` clamped 50..30000 (default 1000 if non-finite); `SizeCm` clamped 10..200 (40 default).
  Mass = density × SizeCm³ (kg); the equilibrium submerged fraction is exactly `density / 1000`.
* Lifetime 60 s, spawned at rest, stone material slot, low Chaos damping (water forces dominate).
* No separate cap: probes share the debris pool, and a full pool recycles the oldest active fragment.

Suggested manual probe densities: **600** floats (~60 % submerged), **1000** neutral (hangs wherever
it is fully submerged, drifts with current), **2600** sinks (~273 cm/s terminal).

Console usage (command registered by the HUD/controller agent, Agent A7):

```
ExoWaterProbe                 // probe at the crosshair / in front of the camera with default density
ExoWaterProbe 600             // density kg/m^3
ExoWaterProbe 600 30          // density + size cm
```

The command forwards to `Manager->GetDebrisField()->SpawnWaterProbe(Location, Density, SizeCm)`.
A probe spawned above a river/lake falls in, splashes, then bobs (density 600) or sinks (2600); a
probe spawned in a river flow drifts downstream.

---

## 5. Character water movement (`AExoPlayerCharacter`)

Only `Character/ExoPlayerCharacter.h/.cpp` are touched; `ExoPlayerController`, `ExoHUD`, input
bindings and `DefaultInput.ini` are unchanged. Existing inputs are reused: **Move (WASD), Sprint,
Jump (Space), Crouch (Ctrl) / CrouchToggle (C), LMB (axe/mining), R, Q**.

### 5.1 Sampling (every Tick, before `UpdateMovementSpeed`)

`UpdateWaterMovement(DeltaSeconds)` runs on the locally controlled pawn (and on the authority copy of
a pawn; skipped while frozen / in `MOVE_None` / without the water subsystem). It reads:

* `FeetQ` = `QueryWaterAt(feet + 2 cm)` (just above the capsule bottom),
* `MidQ` = `QueryWaterAt(capsule centre)`,
* `HeadQ` = `QueryWaterAt(camera location)`.

The column with the largest `ColumnDepthCm` among the three wins (queries above the surface may report
no column). From it:

```
ColumnDepth    = max column depth reported (cm)
SurfaceZ       = its free surface elevation (cm)
FlowVelocity   = its velocity (cm/s), sanitized
FeetSubmersion = clamp(SurfaceZ - (ActorZ - halfHeight), 0, ColumnDepth)
Depth01        = clamp(FeetSubmersion / WadingFullDepthCm, 0, 1)
bCameraUnderwater = ColumnDepth > 1 && HeadQ.SubmersionCm > 0 && cameraZ < SurfaceZ
```

Capsule: 36 cm radius, 90 cm half-height standing (180 cm tall), 52 cm half-height crouched.

### 5.2 State machine

`EExoPlayerWaterState { Dry = 0, Wading = 1, Swimming = 2 }`.

```
                    ColumnDepth > 105 && FeetSubmersion > 60
        Dry/Wading ─────────────────────────────────────────────▶ Swimming
            ▲   │                                                    │
            │   │ FeetSubmersion > 5 (in wet column)                │ ColumnDepth <= 92
            │   ▼                                                    │ OR (FeetSubmersion <= 95 && touching ground)
            └── Wading ◀─────────────────────────────────────────────┘   (feet still wet → Wading, else Dry)
```

| State | Enter when | Behaviour | Leave when |
| --- | --- | --- | --- |
| **Dry** | column dry / feet out of water | Land controls completely unchanged (walk 560, sprint 880, crouch 260, jump 470, friction 8, braking 2048, gravity 1). | feet submerged > 1 cm (wet column) → Wading. |
| **Wading** | `ColumnDepth > 1` and `1 < FeetSubmersion` and not deep enough to swim | Speed slowdown, reduced friction/braking/acceleration, slight buoyancy, vertical water resistance, current push, no jump when deep. Crouch/axe/mining work normally. | `ColumnDepth > 105 && FeetSubmersion > 60` → Swimming; feet out → Dry. |
| **Swimming** | deep water (`ColumnDepth > 105 cm` and feet submerged > 60 cm) and not standing on ground in ≤ 95 cm of water | `MOVE_Flying`, gravity 0, manual 3D velocity control, buoyancy spring to the surface line, Space rises, Ctrl/C dives, W follows camera pitch, current push. | `ColumnDepth <= 92 cm` (stands up as the water becomes shallow / shore shelf), or touching ground with feet ≤ 95 cm below the surface (submerged ledge / shoreline), or column dry. Touching the bed of *deep* water keeps the player swimming. |

Hysteresis and anti-flicker:
* enter swimming at 105 cm column depth, leave at ≤ 92 cm (a 13 cm band prevents flicker at the shoreline);
* the grounded exit uses a 12 cm downward line trace (`ECC_WorldStatic`) below the capsule bottom, so it
  only fires when the capsule is actually resting on terrain;
* a player standing on the bottom or on a submerged boulder in water shallower than 95 cm keeps wading
  (the water below the ledge may be deeper than 105 cm, but the player is not swimming), and after a
  grounded exit swimming cannot re-enter for `SwimReentryCooldownSeconds` (0.35 s) so an upward hop
  cannot bounce the state on and off.

### 5.3 Wading

Applied every tick while Wading (restored exactly in Dry):

| Parameter | Land | Wading at depth 0 | Wading at full depth (Depth01 = 1) |
| --- | --- | --- | --- |
| `MaxWalkSpeed` / `MaxWalkSpeedCrouched` | Walk 560 / Sprint 880 / Crouch 260 | ×1.0 | × `WadingDeepSpeedScale` = **0.45** (lerp 1.0 → 0.45 by `Depth01`; Walk 252, Sprint 396, Crouch 117) |
| `GroundFriction` | 8.0 | 8.0 | 2.5 |
| `BrakingDecelerationWalking` | 2048 cm/s² | 2048 | 480 |
| `MaxAcceleration` | 2400 cm/s² | 2400 | 1100 |
| `GravityScale` | 1.0 | 1.0 | 0.78 (slight buoyancy; scaled by `Depth01·1.25`) |
| Jump | allowed | allowed | disabled when `FeetSubmersion > 55 cm` |

Vertical water resistance (feet submerged > 10 cm, airborne): downward speed is capped/absorbed toward
`WadeEntryMaxFallSpeedCmS = 380` and damped toward 0, so dropping into shallow water lands softly.

Current push (feet submerged > 10 cm, horizontal flow):

```
Push    = WadingCurrentPush (0.5) * clamp(Depth01 * 1.5, 0.2, 1.0)
ΔV/tick = FlowVelocityXY * Push * WadingCurrentResponse (6.0 /s) * dt
```

With the reduced ground friction/braking, a river (e.g. 200–300 cm/s) carries a wading player
downstream at up to the reduced wading speed when no input is held; holding W still walks at the
reduced wading speed (CalcVelocity clamps to `MaxWalkSpeed`), so crossing a stream is slower than
walking on land. Horizontal speed is additionally bounded to `MaxWalkSpeed + |Flow|·Push`.

### 5.4 Swimming

On entering Swimming (`EnterSwimming`):
* `UnCrouch()` if crouched/crouch wanted; land crouch toggle cleared; capsule back to full 180 cm.
* `CharacterMovement->SetMovementMode(MOVE_Flying)`, `GravityScale = 0`, `BrakingDecelerationFlying = 0`
  (so CalcVelocity leaves our velocity untouched), `MaxFlySpeed = max(SwimMaxFlySpeed, 2·SwimSprintSpeed)`
  (headroom; no `AddMovementInput` is issued while swimming), pending walk input/acceleration cleared.
* **Fall impact absorb**: downward velocity clamped to `-SwimEntryMaxDownSpeedCmS` (−330 cm/s), X/Y
  scaled ×0.88. There is no fall damage in the game; the cap only prevents a plunge from shooting the
  player to the lake bed. The out-of-world kill plane (`Z < -9000` → respawn) is untouched.

While Swimming, every tick:

```
FloatTargetZ = SurfaceZ - SwimFloatDepthCm (20 cm)        // capsule centre; ~61 % submerged, eye +48 cm above water
UpDown       = (Jump held ? +1 : 0) - (Ctrl held || C toggled ? 1 : 0)
UpInput      = UpDown, except Space is ignored when Loc.Z >= FloatTargetZ - 2 (buoyancy holds the surface line)

Wish         = CamForward * ForwardInput + CamRight * RightInput     (camera pitch included; normalized if > 1)
TargetSpeed  = bSprintHeld ? SwimSprintSpeed (390) : SwimSpeed (290)

if UpInput != 0:  TargetZ = UpInput * SwimVerticalSpeed (200 cm/s)          // Space / Ctrl override the vertical look
else:             ErrorZ  = FloatTargetZ - Loc.Z                              // + when deeper than the float line
                  DiveScale = clamp(1 - 1.25 * max(0, -Wish.Z), 0.2, 1.0)    // looking down eases the spring
                  BuoyVel = clamp(ErrorZ * SwimFloatVelGain (2.2 /s), -SwimFloatDownSpeed (90), SwimFloatRiseSpeed (150)) * DiveScale
                  TargetZ = Wish.Z * TargetSpeed + BuoyVel
TargetZ      = clamp(TargetZ, -max(SwimSpeed, SwimVerticalSpeed) - 20, SwimVerticalSpeed * 1.05)

TargetVel    = (Wish.X * TargetSpeed + FlowX * 0.55, Wish.Y * TargetSpeed + FlowY * 0.55, TargetZ)
if bWaterfall: TargetVel.Z += FlowZ * 0.35                                  // vertical waterfall carry
TargetVel.Z  = clamp(TargetVel.Z, -600, 400)

Response     = input held ? SwimVelocityResponse (5.5 /s) : SwimCoastResponse (3.0 /s)
Velocity     = VInterpTo(Velocity, TargetVel, dt, Response)
```

Design notes:
* **Surface float line**: the capsule centre settles at `SurfaceZ - 20 cm`. Head/camera stays above
  water (equilibrium eye height ≈ +48 cm above the surface). Below the surface, releasing input lets
  the buoyancy spring carry the player up at up to 150 cm/s; Space accelerates the rise to 200 cm/s
  (plus spring) until the float line, where Space stops adding speed. Pressing Space cannot launch the
  player out of the water.
* **Diving**: Ctrl (hold) or C (toggle) = descend at 200 cm/s; looking down and holding W also dives
  (the buoyancy spring is reduced to as little as 20 % when looking straight down), so the camera can
  be put under water (`IsUnderwaterCamera()` becomes true once the camera drops below the surface).
* **3D look swimming**: W follows the camera's look vector (pitch included), D strafes along camera
  right; Sprint raises the speed to 390 cm/s.
* **Current**: horizontal flow is added at 55 % of the water velocity (faster in rivers/waterfalls);
  waterfall columns additionally push vertically at 35 %.
* **Subtle camera bob**: purely visual `SwimBobOffsetCm` (≤ `SwimBobAmplitudeCm` = 1.4 cm, ~1.6–4.0 Hz
  depending on speed), added to the existing smoothed crouch/stand camera Z in `UpdateCameraHeight`.
  Zero on land and while wading.
* **Clipping**: all movement goes through `CharacterMovement`'s swept `MOVE_Flying` integration, so the
  capsule still collides with terrain and cannot tunnel through lake beds or banks.

On leaving Swimming (`ExitSwimming`): `GravityScale = 1`, `BrakingDecelerationFlying`/`MaxFlySpeed`
restored, `SetMovementMode(MOVE_Falling)` (CharacterMovement switches to `Walking` on the first ground
contact, exactly like the world-readiness unfreeze), upward velocity capped at +120 cm/s, crouch toggle
cleared, swim inputs zeroed. The next tick is ordinary Wading or Dry physics, so walking out onto a
bank or shallow shelf restores land movement immediately.

### 5.5 Reset paths

`ResetWaterState(bRestoreMovementMode)` resets the state, samples, camera flag, swim bob/inputs, crouch
toggle and all land movement parameters (friction, braking, acceleration, gravity, flying params) and
optionally switches `MOVE_Flying` → `MOVE_Falling`. It is called from:
* `UpdateWorldReadiness()` when the pawn freezes (`bRestoreMovementMode = false`, then `MOVE_None`),
* `PerformRespawn()` (kill plane / server respawn),
* `NotifyTeleported()` (controller `ExoTeleport`, world regeneration).

### 5.6 Getters (for HUD/debug; do not require HUD changes)

| Method | Returns |
| --- | --- |
| `IsInWater()` | `WaterState != Dry` (Wading or Swimming) |
| `IsWading()` / `IsSwimming()` | state predicates |
| `GetWaterState()` | `EExoPlayerWaterState` (Dry / Wading / Swimming) |
| `IsUnderwaterCamera()` | true when the camera position is below the local water surface |
| `GetWaterSubmersionCm()` | feet (capsule bottom) depth below the surface, cm (0 dry; clamped to column depth) |
| `GetWaterDepthCm()` | column depth at the player's XY, cm |
| `GetWaterSurfaceZcm()` | local free surface elevation (world Z); −1e9 when dry |
| `GetWaterFlowVelocity()` | sampled flow velocity at the player, cm/s |
| `GetCurrentSwimSpeed()` | active swim speed limit (290, or 390 with Sprint); 0 when not swimming |
| `GetWadeSpeedScale()` | current wading speed multiplier (1 dry → 0.45 at full wading depth) |

All are `BlueprintPure` under `ExoWorld|Water`. Axe mode / mining are untouched and remain usable while
wading or swimming (LMB, R, Q behave as on land).

### 5.7 Character tuning constants

| Property (`ExoWorld|Water`) | Default | Purpose |
| --- | --- | --- |
| `WadingDeepSpeedScale` | 0.45 | Speed multiplier at full wading depth |
| `WadingFullDepthCm` | 100 | Feet submersion for Depth01 = 1 |
| `WadingNoJumpSubmersionCm` | 55 | No jumping deeper than this |
| `WadingGroundFriction` / `WadingBrakingDeceleration` / `WadingMaxAcceleration` | 2.5 / 480 / 1100 | Reduced footing at full wading depth |
| `WadingGravityScale` | 0.78 | Slight buoyancy while wading |
| `WadingCurrentPush` / `WadingCurrentResponse` | 0.5 / 6.0 | Current push strength / build-up |
| `WadeEntryMaxFallSpeedCmS` | 380 | Downward speed cap in shallow water |
| `SwimEnterColumnDepthCm` / `SwimEnterFeetSubmersionCm` | 105 / 60 | Enter swimming |
| `SwimExitColumnDepthCm` / `SwimExitGroundedSubmersionCm` | 92 / 95 | Leave swimming (shallow column / standing up) |
| `SwimSpeed` / `SwimSprintSpeed` | 290 / 390 | Horizontal swim speeds, cm/s |
| `SwimVerticalSpeed` | 200 | Space rise / Ctrl dive speed, cm/s |
| `SwimFloatDepthCm` | 20 | Capsule centre depth at the float line (~61 % submerged) |
| `SwimFloatVelGain` / `SwimFloatRiseSpeed` / `SwimFloatDownSpeed` | 2.2 / 150 / 90 | Buoyancy spring |
| `SwimVelocityResponse` / `SwimCoastResponse` | 5.5 / 3.0 | Velocity smoothing (input / coasting) |
| `SwimEntryMaxDownSpeedCmS` | 330 | Plunge impact absorb |
| `SwimCurrentPush` / `SwimCurrentVerticalPush` | 0.55 / 0.35 | Current carry (horizontal / waterfall vertical) |
| `SwimBobAmplitudeCm` | 1.4 | Subtle camera bob |
| `SwimMaxFlySpeed` | 560 | Minimal `MaxFlySpeed` headroom (effective = max(this, 2×SwimSprintSpeed)) |
| `SwimReentryCooldownSeconds` | 0.35 | Pause before swimming can re-enter after standing up on a submerged ledge |

---

## 6. Performance

* **Pure helpers**: a few dozen float operations, no allocations, no UObject access.
* **Debris**: per active fragment per tick: one `QueryWaterAt` (dry columns stop there) + one
  `ComputeBuoyancyAndDrag` + `AddForce`/`AddTorqueInRadians` when submerged. Pooled and allocation-free;
  inactive slots are skipped entirely. At most `Capacity` (≤ 256, default 80) fragments are touched.
  Sleeping bodies in still water stay asleep (wake logic in §4); a river keeps floating debris awake,
  which is the intended physical behaviour.
* **Component**: one water query + one force application per tick while in water; zero in air, and
  sleeping bodies are only woken when there is a real push.
* **Character**: three `QueryWaterAt` calls per tick (feet, centre, camera) + one short ground trace
  only while swimming (and only once the exit condition's depth test allows it — the trace is evaluated
  every swimming tick when `FeetSubmersion <= 95`; cheap). No new input bindings, no UObject churn.

---

## 7. Limitations & notes

* **Single-column sampling**: the character and bodies query the water column at one point; a body
  straddling a waterfall lip or a 1 m cell wall can see the column change abruptly. The character's
  three-point sampling and 13 cm swim hysteresis absorb most cell-boundary steps.
* **No rotational buoyancy from the water surface**: `ComputeBuoyancyAndDrag` models a single vertical
  extent; heave is simulated, pitch/roll righting only via `CenterOfMassOffsetCm`. Floating debris
  tumbles with angular drag instead of orienting itself flat on the surface.
* **Volume approximation**: debris uses an equal-volume ellipsoid for mass/volume and the geometric
  mean of the scale axes for height; probes use exact cube geometry. Multi-cell compartments (e.g. a
  flooded hull) are not modelled — one component = one body.
* **Debris mass clamp**: dig/collapse debris keeps the original 4..600 kg Chaos clamp, so a small wood
  piece cannot appear in dig debris (no wood material exists in terrain); probes use faithful mass.
* **Character exit**: leaving the water requires a shallow shelf (`ColumnDepth <= 92 cm`) or touching
  ground in ≤ 95 cm of water. A vertical quay wall with deep water at its base cannot be climbed with
  swim inputs (there is no mantle/climb-out move). Swim-up cannot fly out of the water; Space is
  limited to the float line.
* **No fall damage**: none exists; entering water only caps plunge velocity.
* **Networking**: water locomotion is computed in Tick from deterministic water queries. The owning
  client and the server (for listened/dedicated pawns) both run `UpdateWaterMovement`; while swimming
  the velocity is driven manually (`MOVE_Flying`, no `AddMovementInput`), so for remote clients the
  server copy cannot see their input vector and only preserves their horizontal motion + buoyancy.
  Standalone and listen-server host play are exact; remote-client swimming in multiplayer relies on
  CharacterMovement corrections. This should be revisited with a custom `UCharacterMovementComponent`
  (`PhysCustom`/saved-move) if competitive multiplayer swimming is ever required.
* **HUD/audio/underwater post-process** are not part of this stage's files: `IsUnderwaterCamera()`,
  `GetWaterState()`, `GetWaterSubmersionCm()`, `GetCurrentSwimSpeed()` are exposed for the HUD and
  renderer agents to consume.

---

## 8. Verification

### 8.1 Offline math check

`ExoWaterPhysics` formulas were mirrored 1:1 in a Python numeric harness (same constants, same
equations, 240 Hz explicit integration) and 30 checks passed (`ALL OK`), including:

* submerged fraction: 0.5 at surface level, 1.0 deep, 0.0 above, bed clipping (20 cm column, 40 cm cube → 0.5);
* wood 600 kg/m³ 40 cm cube dropped from 60 cm: settles at SF = 0.6001, centre −4.01 cm (equilibrium
  −4.00 cm), peak rebound +130 cm/s, settled bob peak-to-peak 0.21 cm, equilibrium = density/1000;
* neutral 1000 kg/m³: fully submerged buoyancy = weight exactly (62 720 = 62 720 kg·cm/s²); half
  submerged net force = −31 360 = half the weight;
* stone 2600 kg/m³: initial submerged acceleration −603.08 cm/s² (= −980·(1 − 1000/2600)) vs −980 in air;
  terminal sink speed −272.98 cm/s matches the analytic drag balance (272.98 cm/s);
* drag direction: resting body in +Y flow is pushed +Y; moving body in still water is dragged −Y; no
  drag when at rest in still water; body released in a 200 cm/s current reaches 194 cm/s in 3 s;
* angular drag: torque = −ω·AngularDragCoeff·SF·0.4·m·R² (exact match), zero when dry;
* righting torque from COM offset: (−offset) × Buoyancy (exact match);
* probes 500 / 800 / 2000 kg/m³: SF 0.5001 / 0.8000, 2000 sinks to the bed;
* density table: wood < 1000 < stone < metal, every ground/ore material heavier than water.

### 8.2 Build

* UBT Editor build (`ExoWorldEditor Win64 Development`): **Result: Succeeded** — `ExoWaterPhysics.cpp`,
  `ExoDebrisField.cpp` and `ExoPlayerCharacter.cpp` compile without errors or warnings of their own
  and the module links (`Binaries/Win64/UnrealEditor-ExoWorld.dll`).
* Early in the stage the build was blocked by `UExoWaterSubsystem`'s incomplete private `FImpl` in the
  UHT-generated constructor; that was fixed in the water simulation header/source (user-declared
  constructor/destructor defined in `ExoWaterSimulation.cpp`).

### 8.3 In-game checklist (for the live test)

1. **Land unchanged**: walk, sprint, crouch (Ctrl/C), jump, axe swing, mine on dry ground exactly as before.
2. **Enter shallow water**: wade in; speed drops progressively to ~45 % at ~1 m depth; at > 55 cm Space
   does not jump; in a river the player is nudged downstream when standing still.
3. **Deep water**: walk past ~1.05 m depth → swimming; the player floats to the surface with head/eye
   above water, subtle camera bob; land-mode HUD values (if any) unchanged.
4. **Swim**: W follows the look direction (look down + W dives, look up + W surfaces), D strafes;
   Sprint speeds up; `IsUnderwaterCamera()` / state getters report Swimming.
5. **Dive / surface**: Ctrl or C dives at ~2 m/s, camera goes under; release → buoyancy brings the
   player back to the float line; Space rises faster and stops at the surface (no flying out of water).
6. **Exit**: swim to a sloping bank / shallow shelf → at ≤ 92 cm column depth (or touching a submerged
   ledge ≤ 95 cm deep) the player switches to Wading/Walking, restores walk/sprint/jump/friction, and
   climbs out; jumping into water from height is absorbed (downward speed capped, no launch to the bed).
7. **Debris**: dig in/over water or run `ExoDig` near a riverbank: stone/soil fragments sink slower,
   tumble less and settle; floating probes (density 600) bob at the surface, get carried downstream in
   a river and go to sleep in still water.
8. **`ExoWaterProbe`**: `ExoWaterProbe 600` → floats ~60 % submerged and drifts with flow;
   `ExoWaterProbe 1000` → neutral, stays submerged; `ExoWaterProbe 2600` → sinks to the bed;
   `GetInWaterCount()` / debris HUD counts reflect active wet fragments; probes expire after 60 s.
9. **Teleport / world regeneration / respawn** while swimming: the pawn returns to dry land movement
   (not stuck flying).
