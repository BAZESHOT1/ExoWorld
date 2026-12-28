# WIND_ANIMATION.md — global wind model, MPC contract and vegetation material animation

Stage 2 / Agent 3 (Wind & Animation). Owner files:

| File | Role |
|---|---|
| `Source/ExoWorld/Vegetation/ExoWindSubsystem.h` | Public contract: `FExoWindState`, `UExoWindSubsystem` (clock, model, override API, MPC bridge). |
| `Source/ExoWorld/Vegetation/ExoWindSubsystem.cpp` | Full implementation + global `ExoWind` console command. |
| `Source/ExoWorld/Vegetation/ExoVegetationTypes.h` (`ExoVegetationAssets`) | Contract for the MPC asset path and parameter names (read-only for this subsystem). |
| `WIND_ANIMATION.md` | This document: model, MPC contract, **material recipes for Agent 6**. |

The wind subsystem never touches meshes, materials or instances. It only produces one deterministic,
world-wide wind state per tick and writes it to `MPC_ExoWind`. Every tree, shrub and grass material reads
the same collection, so bark, foliage and grass always move together in the same wind.

---

## 1. Integration contract (what the rest of the code must do)

| Caller | Call | When |
|---|---|---|
| Integrator (`AExoWorldManager` / `UVegetationSubsystem` world init & regenerate) | `UExoWindSubsystem::Get(World)->InitializeForWorld(Seed)` | On every world start, on save load, and on `ExoSeed` / `ExoResetWorld`, **on server and on clients** (wind is a client-local visual). |
| HUD / debug | `GetWindState()`, `GetWindDirection()`, `GetWindStrength()`, `HasOverride()` | Any time, game thread. `FExoVegetationStats::WindDirectionDegrees/WindStrength` mirror the state. |
| Debug console / tools | `SetWindOverride(DirDeg, Strength)`, `ClearWindOverride()` | Any time. |
| Anyone with a world context | `UExoWindSubsystem::Get(WorldContextObject)` | Null-safe (returns `nullptr` for null context / no world). |

Current wiring in the Stage 2 tree: `UVegetationSubsystem::InitializeWorld(...)` calls `Wind->InitializeForWorld(InSeed)`;
`AExoHUD` reads `GetWindState()` / `HasOverride()` for the HUD line; `AExoPlayerController::ExoWind(dir, strength)` wraps
`SetWindOverride` / `ClearWindOverride`; `UVegetationSubsystem::GetStats()` copies the state into
`FExoVegetationStats::WindDirectionDegrees/WindStrength`.

Lifecycle details:

* `Initialize()` resets all state and quietly preloads `/Game/Vegetation/MPC_ExoWind.MPC_ExoWind` with
  `LoadObject<UMaterialParameterCollection>(..., LOAD_NoWarn | LOAD_Quiet)`. A missing asset is not an error.
* `InitializeForWorld(Seed)` resets `ElapsedSeconds` to 0, **clears any active override**, sets the seed, loads/assigns the MPC
  if needed, computes the state at `t = 0` and pushes it once. Calling it again (regenerate) restarts the clock.
* `DoesSupportWorldType` accepts `EWorldType::Game` and `EWorldType::PIE` only.
* `IsTickable()` returns `bInitializedForWorld` (same pattern as `UExoChunkSubsystem`). **The world manager must call
  `InitializeForWorld` or the engine will not tick the subsystem.** If `Tick` is called directly before that (tests, tools),
  it lazily runs `InitializeForWorld` with `UExoWorldSettings::WorldSeed` (default `12346`).
* `Deinitialize()` drops the MPC pointer, clears the flags and unregisters ticking.
* If the MPC asset is missing, the model keeps running and `Tick` retries the load every 2 s; a single `Warning` is logged
  (plus one `Log` line when it is finally found). If the asset exists but a parameter name is missing or has the wrong
  type (vector vs scalar), the first failed push logs one `Warning` listing the offending names (re-checked every 5 s).
* No `FMath::Rand`, no random streams, no per-instance state: wind depends only on `(Seed, ElapsedSeconds)` and the override.

---

## 2. Natural wind model

Everything below is evaluated in `double` from `T = ElapsedSeconds` and `Seed`. Nothing is integrated, so the wind is
frame-rate independent and identical for two worlds with the same seed at the same elapsed time.

### 2.1 Seeded knobs

`H01(Channel)` = deterministic uniform `[0, 1)` value hashed from `(Seed, Channel)` (Murmur3-style 64-bit mix,
top 53 bits → double). Channels are listed so the model can be re-implemented or checked in tests:

| Channel | Knob | Range |
|---|---|---|
| 1 | base bearing | 0..360° |
| 2, 3, 4, 5 | slow wander amplitude / period / phase / second-harmonic phase | 35..60°, 25..60 s |
| 6, 7, 8, 9, 10 | fast meander amplitude / period A / period B / phases | 4.5..9.5°, 3.1..5.3 s, 1.2..2.1 s |
| 11..16 | steady-strength swell: periods A/B/C & phases | 47..83 s, 17..29 s, 6.7..11.3 s |
| 17..20 | gust breathing ambience: periods & phases | 5.0..9.0 s, 2.7..4.2 s |
| 30, 31, 32, 33 (per pulse k) | jitter, amplitude, rise time, decay time | see 2.4 |

### 2.2 Direction (degrees, 0° = +X, 90° = +Y — the direction the wind blows **towards**)

```
BaseBearing = H01(1) * 360
WanderDeg   = lerp(35, 60, H01(2))          WanderPeriod = lerp(25, 60, H01(3)) s
MeanderDeg  = lerp(4.5, 9.5, H01(6))        Meander periods = lerp(3.1, 5.3, H01(7)) / lerp(1.2, 2.1, H01(8)) s

theta       = 2*pi * T / WanderPeriod + 2*pi*H01(4)
SlowWander  = 0.78 * sin(theta) + 0.22 * sin(1.6180339887 * theta + 2*pi*H01(5))      // -1..1
FastMeander = 0.62 * sin(2*pi*T/Ta + 2*pi*H01(9)) + 0.38 * sin(2*pi*T/Tb + 2*pi*H01(10))

DirectionDeg = wrap360( BaseBearing + WanderDeg * SlowWander + MeanderDeg * FastMeander )
Direction    = (cos(DirectionDeg), sin(DirectionDeg), 0)
```

The wind drifts around the seed's base bearing by up to ±35..60° over 25..60 s, with a small faster wobble on top.
Measured over 15 min: ±42..67° deviation from the base bearing, peak ~0.4° per 60 fps frame (~9.6°/s RMS).

### 2.3 Steady strength (0.22 .. 0.55)

```
Swell = 0.55 * sin(2*pi*T/P1 + p1) + 0.30 * sin(2*pi*T/P2 + p2) + 0.15 * sin(2*pi*T/P3 + p3)   // -1..1
Strength = lerp(0.22, 0.55, 0.5 + 0.5 * tanh(1.5 * Swell))
```

`Strength` is the steady breeze component. It never drops to zero ("calm" = ~0.22..0.30, sustained lulls of 10–40 s come
from the slow 47..83 s swell) and never exceeds 0.55. **There is no coupling to time of day**: the sun in
`AExoWorldEnvironment` is cosmetic, so the model has no clock to read; calm periods are the seeded lulls instead.
Measured range: 0.236..0.534 (mean ≈ 0.385).

### 2.4 Gust envelope (0 .. 1)

Two additive layers, then clamped:

**a) Layered-sine "breathing" ambience (0 .. 0.32):**

```
Breath = 0.16 * (1 + 0.62 * sin(2*pi*T/Pa + pa) + 0.38 * sin(2*pi*T/Pb + pb))     Pa = 5.0..9.0 s, Pb = 2.7..4.2 s
```

**b) Hash-driven gust pulses.** Pulse `k` (`k = 0, 1, 2, ...`) is a single wind gust with its own start time, amplitude,
sharp-ish rise and exponential decay:

```
Start_k     = 1.7 + k * 6.5 + (2*H01(30, k) - 1) * 1.25      seconds; consecutive pulses are ALWAYS 4..9 s apart
Amplitude_k = 0.42 + 0.58 * H01(31, k)^1.5                   0.42..1.0 (biased towards moderate gusts)
Rise_k      = lerp(0.35, 0.80, H01(32, k))                   seconds
Decay_k     = lerp(1.10, 2.60, H01(33, k))                   seconds

age = T - Start_k
Envelope(age) = 1 - (1 - age/Rise_k)^2                       for 0 <= age < Rise_k   (fast onset, zero slope at the peak)
              = exp(-(age - Rise_k) / Decay_k)               for age >= Rise_k       (exponential tail)
Envelope      = 0                                            for age < 0 or age > 16 s
```

**c) Combine:**

```
Gust = clamp( Breath + sum_k Amplitude_k * Envelope(T - Start_k), 0, 1 )     // newest 5 pulses evaluated; older tails < 1e-3
```

The first pulse fires 0.45..2.95 s after world start. Measured: pulse gaps 4.1..8.9 s; Gust mean ≈ 0.38, peaks reach 1.0,
lulls ≈ 0.02..0.10; the step per 10 ms is ≤ 0.06 (rise), so the envelope is smooth.

### 2.5 Effective strength and speed

```
EffectiveStrength   = clamp(Strength + Gust * 0.55, 0, 1.5)     // GustBoost = 0.55
SpeedMetersPerSecond = EffectiveStrength * 14                    // HUD/debug only, 0..21 m/s
```

Typical (seed 12346, 15 min): `EffectiveStrength` 0.27..1.07, mean ≈ 0.59 → 3.8..15.0 m/s. The 1.5 cap is only reachable
through an override. `FExoWindState` fields: `Direction` (unit XY, Z = 0), `Strength`, `Gust`, `EffectiveStrength`,
`TimeSeconds`, `DirectionDegrees` [0, 360), `SpeedMetersPerSecond`.

---

## 3. Overrides and debug

### 3.1 C++ API (`UExoWindSubsystem`)

```cpp
UExoWindSubsystem* Wind = UExoWindSubsystem::Get(World);
Wind->SetWindOverride(90.0f, 1.2f);   // wind blows towards +Y at effective strength 1.2
Wind->HasOverride();                  // true
Wind->ClearWindOverride();            // back to the natural evolution
Wind->SetWindOverride(0.0f, -1.0f);   // negative strength also clears
```

While an override is active:

| State field | Value |
|---|---|
| `Direction` / `DirectionDegrees` | `(cos d, sin d, 0)` with `d = wrap360(DirDeg)` |
| `EffectiveStrength` | `Strength` argument clamped to `0..1.5` (the MPC `WindStrength` and `|WindDir|`) |
| `Strength` | `clamp(Strength, 0, 1)` (so HUD "base wind" never shows > 1) |
| `Gust` | `0` (so material flutter drops to its baseline turbulence factor `0.35`) |
| `TimeSeconds` | still advances with `ElapsedSeconds`; material phases keep running, only amplitudes/direction freeze |

`SetWindOverride` and `ClearWindOverride` apply immediately (state recomputed and MPC pushed), so callers never see a
stale value before the next tick. `InitializeForWorld` clears the override. Non-finite direction → 0°; non-finite
strength → clear.

### 3.2 Console command `ExoWind`

There are two entry points with the same name and compatible semantics:

**a) `AExoPlayerController::ExoWind(DirectionDegrees, Strength)` (`UFUNCTION(Exec)`, in-game on the local player).**
Advertised by the HUD hint and `ExoHelp`. Takes **two** numeric arguments; `Strength < 0` clears, otherwise the direction is
normalised and the strength clamped to `0..1.5` and passed to `SetWindOverride`. Prints a toast (`ExoWind: override dir
.. deg, strength .. (0..1.5).`).

**b) Global console command registered by `ExoWindSubsystem.cpp`** (`FAutoConsoleCommandWithWorldAndArgs`, no Character
code required, works in the dedicated-server console / commandlet / PIE as well; output goes to `LogExoWorld`):

| Command | Effect |
|---|---|
| `ExoWind` | Print current state: `ExoWind [auto|override]: dir 162.5 deg (x=.. y=..) strength .. gust .. effective .. speed .. m/s time .. s` |
| `ExoWind <strength>` | Override strength `0..1.5`, keeping the current wind direction. Negative clears. |
| `ExoWind <dirDeg> <strength>` | Override direction (world degrees, 0=+X, 90=+Y) and strength `0..1.5`. Negative clears. |
| `ExoWind clear` (also `auto`, `off`, `reset`, `natural`, `stop`) | `ClearWindOverride()` |

In practice a two-number command entered in the in-game console is consumed by the PlayerController Exec (a); the
no-argument form, the single-strength form and the `clear` keywords fall through to the global command (b).
Examples: `ExoWind 90 1.5` (strong blow towards +Y), `ExoWind 0 0.35` (gentle breeze towards +X), `ExoWind 270 1.0`
(blow towards −Y, i.e. from +Y), `ExoWind 0 -1` or `ExoWind clear` (resume natural wind), `ExoWind` (log the live state).

---

## 4. `MPC_ExoWind` contract (Agent 6 must create this asset)

Asset: `/Game/Vegetation/MPC_ExoWind` (object path `/Game/Vegetation/MPC_ExoWind.MPC_ExoWind`), class
`UMaterialParameterCollection`, **7 parameters, exact names and exact types** (names are the constants in
`ExoVegetationAssets`, `ExoVegetationTypes.h`):

| Parameter | Type | Units | Range (natural) | Written value |
|---|---|---|---|---|
| `WindDir` | **Vector** (float4, use `.xy`) | dimensionless | `|XY|` = `WindStrength` | `Direction.xy * EffectiveStrength`, `Z = 0`, `W = 1` |
| `WindStrength` | **Scalar** | dimensionless | 0..1.5 (natural ≈ 0.25..1.1) | `EffectiveStrength` = `clamp(Strength + 0.55*Gust, 0, 1.5)` |
| `Gust` | **Scalar** | 0..1 | 0..1 (natural mean ≈ 0.38) | gust envelope (0 during override) |
| `WindTime` | **Scalar** | seconds | ≥ 0 | `ElapsedSeconds` of the wind clock (0 at `InitializeForWorld`) |
| `PlayerPos` | **Vector** | world cm | — | local player pawn location (capsule center), else camera POV, else last rendered view; `(0, 0, -1000000)` until a player is seen |
| `PlayerPushRadius` | **Scalar** | cm | 190 | constant `190.0` |
| `PlayerPushStrength` | **Scalar** | 0..1 | 0.85 | constant `0.85` |

Notes:

* Vector parameters are pushed as `FLinearColor(X, Y, Z, 1)` — **raw values, no gamma**. `PlayerPos` can be several
  thousand cm; a scalar/vector mix-up is detected and logged (see §1).
* `WindDir` carries the direction **and** the strength. Two equivalent ways to decode in a material:
  * unit direction: `WDir = WindDir.xy / max(WindStrength, 0.001)`;
  * already-scaled bend vector: `WindVec = WindDir.xy` (magnitude = `WindStrength`).
  In the recipes below `WindVec = WindDir.xyz` and `WindStrength` are separate inputs, and `WDir` is recomputed so the
  direction stays unit even when strength is 0.
* `WindStrength` already includes `Gust * 0.55`. Use `Gust` only for **extra turbulence weighting on flutter**
  (`Turbulence = 0.35 + 0.65 * Gust`), not as the primary bend amplitude.
* Reset defaults in the asset (used before the subsystem's first push or if the asset is edited in the editor):
  `WindDir = (0.35, 0, 0, 1)`, `WindStrength = 0.35`, `Gust = 0.15`, `WindTime = 0`, `PlayerPos = (0, 0, -1000000, 1)`,
  `PlayerPushRadius = 190`, `PlayerPushStrength = 0.85`.
* Read the values in materials with a `CollectionParameter` node (`Collection = MPC_ExoWind`, `ParameterName = WindDir`
  etc.); vector parameters come out as float4, scalar parameters as float.
* Creating the asset in the editor: *Content Browser → Content/Vegetation → Add → Materials → Material Parameter
  Collection*, name it `MPC_ExoWind`; add the 3 vector parameters under **Vector Parameters** and the 4 scalar parameters
  under **Scalar Parameters** (casing/spelling exactly as in the table).
* Creating it from a script (`unreal.MaterialParameterCollectionFactoryNew` + `create_asset("MPC_ExoWind", "/Game/Vegetation",
  unreal.MaterialParameterCollection, factory)`): set `vector_parameters` to 3 × `CollectionVectorParameter` (`parameter_name`,
  `default_value`) and `scalar_parameters` to 4 × `CollectionScalarParameter` (`parameter_name`, `default_value`), then
  `save_asset`. Verify the result with `get_editor_property("vector_parameters")` / `get_scalar_parameter_names()`.
* Runtime verification: the first tick after `InitializeForWorld` logs `ExoWind: material parameter collection loaded`
  or a single warning with the missing/mistyped names. `ExoWind` prints the live state to compare against.
* Anything without a player context (dedicated server, `-nullrhi`) still computes and logs, and pushes to the world's
  collection instance when one exists; no crash if it does not.

---

## 5. Recommended material animation (for Agent 6)

Everything in this chapter is a **recommendation/contract for `Content/Materials/Vegetation/*` and `MPC_ExoWind`**; the
C++ subsystem only guarantees the 7 MPC values above.

### 5.1 Design rules (short version)

1. **One shared bend, separate flutter.** All material slots of one tree mesh must compute the *identical* bend
   displacement (same function, same parameters) so foliage never separates from branches; only foliage materials add
   flutter on top. Put the bend into a Material Function (`MF_ExoWindBend`) used by bark, foliage, shrub and (scaled) tree-trunk materials.
2. **Pinned root, flexible top.** Displacement must be 0 at the base and grow superlinearly with height:
   `BendMask = H^2` with `H = saturate(localZ / RefHeightCm)`. This is what separates a swaying tree from a rigid
   rubbery pole. Never displace the root ring.
3. **Lean downwind, don't swing symmetrically.** Bias every oscillation around a downwind mean (`Along = 0.78 + 0.22
   sin + 0.10 sin` → 0.46..1.10): trees and grass stay bent away from the wind and relax, instead of oscillating
   through vertical like a metronome.
4. **Slow wood, fast leaves.** Trunk/canopy bend uses 0.14–0.27 Hz (0.63–1.70 rad/s) sines; leaf flutter uses
   0.7–1.3 Hz (4.3–8.3 rad/s) sines. Never drive flutter from the trunk frequency or the trunk from flutter frequencies.
5. **Drive time from `WindTime`, never from the material `Time` node.** `Time` ignores the wind clock reset/slowdown
   and desynchronises from `UExoWindSubsystem`; `WindTime` is the shared clock (seconds).
6. **Clamp amplitudes** so no vertex moves more than ~1–2 % of tree height in bend (plus a few cm of flutter), and grass
   tips never move more than ~0.6 × their height. See the table in §5.7.
7. **Per-instance variation must be coherent across LODs.** Detailed and low-detail meshes live in *different* HISM
   components, so `PerInstanceRandom` differs between them. Derive the phase from the **instance origin** (identical for
   both LOD instances) as shown below; `PerInstanceRandom` may only add a tiny flutter offset that is not visible at the
   LOD swap distance. Grass HISM instances also get their phase from their origin (+ a downwind travelling wave).
8. **WPO is world-space displacement in cm** (the material pin `World Position Offset` is added to the world position of
   each vertex). Wind displacement is horizontal in world XY (`Z = 0`, except the optional arc droop for grass); meshes
   are assumed upright with +Z up (HISM base transforms from Agent 5 are upright with yaw).
9. **Motion must not depend on frame rate or camera.** No camera-facing tricks, no distance-dependent amplitude
   switches (dithering between two amplitudes pops); use LOD-specific materials if you need cheaper far motion.
10. **No WPO on shadows/collision proxies** other than what the engine automatically does (shadow depth reuses the same
    material/WPO, which is correct). Gameplay collision never moves with the wind.

### 5.2 Inputs available to the WPO function

| Input | Source | Meaning |
|---|---|---|
| `WindVec` | MPC `WindDir` (`.xyz`) | direction × strength; magnitude = `WindStrength` |
| `WindStrength` | MPC `WindStrength` | 0..1.5 effective amplitude |
| `Gust` | MPC `Gust` | 0..1 turbulence envelope |
| `WindTime` | MPC `WindTime` | seconds |
| `PlayerPos` | MPC `PlayerPos` (`.xyz`) | player capsule centre, world cm |
| `PushRadius` | MPC `PlayerPushRadius` | cm (190) |
| `PushStrength` | MPC `PlayerPushStrength` | 0..1 (0.85) |
| `RefHeightCm` | **scalar parameter per material/MI** | the mesh's **local-space** Z extent in cm (mesh height; e.g. 1200 for a 12 m tree). Used to normalise `H`. |
| `SwayScale` | scalar parameter per species | fraction of height the top moves at `WindStrength = 1` (Table §5.7) |
| `GrassBend` | scalar parameter per species | grass only: fraction of height the tip leans at `WindStrength = 1` (Table §5.7) |
| `FlutterScale` | scalar parameter per species | fraction of height of leaf flutter at `WindStrength = 1`, `Turbulence = 1` |
| `FoliageSlot` | scalar parameter (constant) | 1 on foliage/grass materials, 0 on bark/wood materials |
| `UseVertexMask` | scalar parameter (0/1) | 1 for procedural fallback meshes that carry the vertex-colour masks (§5.3) |
| `MaxWorldPositionOffsetDisplacement` | Material property | must be non-zero to extend culling bounds; also acts as a per-axis clamp (§5.9) |

`RefHeightCm` must be the **local** height of the mesh the material sits on (from the StaticMesh local bounds), not
the species' real-world height: `H = saturate(LocalZ / RefHeightCm)` must reach 1 at the top of the mesh. If a species has
detailed and low-LOD variants with different local heights, give each its own MI with the matching `RefHeightCm` and the
same physical amplitudes (Table §5.7 lists the top displacement in cm so both LODs can be matched).

### 5.3 Vertex colour mask contract (procedural fallback) and imported models

**Path A — imported models (Poly Haven / any glTF without authored colours):** `UseVertexMask = 0`. Masks come from the
mesh-local height only (`H`), and bark/leaf separation comes from material slots: bark material `FoliageSlot = 0`,
leaf material `FoliageSlot = 1`.

**Path B — procedural fallback meshes (Agent 2 generator):** bake a linear (float) colour attribute `COLOR_0` exported as
vertex colour, with this meaning:

| Channel | Name | Value per vertex |
|---|---|---|
| R | `SwayMask` | `saturate(localZ / Height)^2` — 0 at the root ring, 1 at the top/tips. Same as `H^2`, so both paths agree; generator may multiply extra weights (e.g. thinner outer branches) as long as the root stays 0. |
| G | `FoliageMask` | `0` on wood/bark/trunk geometry, `1` on leaves/needles/fronds/grass blades. Used only when `UseVertexMask = 1` (single-material meshes) or for grass (always 1). |
| B | `PhaseJitter` | per-vertex/per-card pseudo-random `0..1` (e.g. hash of the leaf-card centre). Used only to decorrelate flutter; an all-white default is harmless because it enters as `B * 2π`. |
| A | — | `1` (opaque; masked materials use the material opacity mask, not vertex alpha). |

Set `UseVertexMask = 1` on MIs for these meshes. If glTF/Interchange drops `COLOR_0` (verify in the StaticMesh editor →
Vertex Colors), either re-export it as a float colour attribute or use Path A (`UseVertexMask = 0`) — the height formula
alone still animates the mesh. Byte colours may pass through an sRGB conversion on import: R is then closer to
`sRGB(H^2)` (slightly larger mid-trunk bend) and G/B stay 0/1 or get skewed phase; this only changes the look mildly, not
correctness. Prefer float colours for exact pivots.

All formulas below work with both paths; the vertex-colour terms are multiplied by `UseVertexMask` (or the `lerp` shown),
and degrade gracefully when colours are all white.

### 5.4 Shared tree/shrub bend — `MF_ExoWindBend` (WPO output, world cm)

Used unchanged by every material on a tree/shrub mesh (bark, foliage, procedural single material). Parameters:
`RefHeightCm`, `SwayScale`, plus the MPC inputs.

```
LocalPos  = instance-space (mesh-local) vertex position, cm              // Parameters.PositionInstanceSpace
OriginAbs = instance origin in absolute world space, cm                 // GetObjectWorldPosition(Parameters)

H         = saturate(LocalPos.z / max(RefHeightCm, 1))
BendMask  = lerp(H*H, VertexColor.r, UseVertexMask)                      // 0 at root, 1 at the top
WDir      = WindVec.xy / max(WindStrength, 1e-3)                         // unit downwind direction (0 when strength = 0)
Perp      = (-WDir.y, WDir.x)

Phase     = dot(OriginAbs.xy, (0.0137, 0.0211))                          // radians; origin-based -> identical for detailed/low LOD
S1        = sin(WindTime * 0.90 + Phase)
S2        = sin(WindTime * 1.70 + Phase * 1.7 + 1.3)
Along     = 0.78 + 0.22 * S1 + 0.10 * S2                                 // 0.46..1.10, mean 0.78, never negative
Cross     = 0.16 * sin(WindTime * 0.63 + Phase * 0.6 + 0.7) * (0.4 + 0.6 * Gust)   // -0.16..0.16

TopCm     = RefHeightCm * SwayScale * WindStrength * BendMask            // top displacement at W = 1 is exactly RefHeightCm*SwayScale
OffsetXY  = TopCm * (WDir * Along + Perp * Cross)
WPO       = (OffsetXY.x, OffsetXY.y, 0)
```

Why it reads well: the quadratic mask bends the trunk smoothly instead of shearing it; the 0.90 / 1.70 rad/s pair
(periods 7.0 s and 3.7 s) is slow and slightly irregular; the cross-wind wobble is small and livelier in gusts; the
along-wind component is always positive, so the crown leans downwind and relaxes back without ever lurching upwind.
Shrubs use the same function with a larger `SwayScale` (§5.7).

### 5.5 Foliage flutter — `MF_ExoWindFlutter` (added on top of the bend in foliage materials)

```
Phase   = dot(OriginAbs.xy, (0.0137, 0.0211))                            // same as bend
Seed    = dot(LocalPos, (0.0110, 0.0130, 0.0170)) + Phase + VertexColor.b * 6.2831853    // cm; per-leaf phase
T       = WindTime

F.x = sin(T * 5.1 + Seed)             + 0.5 * sin(T * 8.3 + Seed * 1.7 + 1.1)
F.y = sin(T * 4.3 + Seed * 1.3 + 2.0) + 0.5 * sin(T * 7.1 + Seed * 0.7 + 0.4)
F.z = 0.6 * sin(T * 6.2 + Seed * 2.1 + 0.9)
F  /= 1.5                                                                // components in about [-1, 1]

Turbulence = 0.35 + 0.65 * Gust                                          // livelier in gusts; 0.35 during an override (Gust = 0)
FlutterCm  = RefHeightCm * FlutterScale * WindStrength * Turbulence
Flutter    = F * FlutterCm + (WDir, 0) * (FlutterCm * 0.75 * (0.6 + 0.4 * sin(T * 2.3 + Seed)))

FlutterMask = lerp(FoliageSlot, VertexColor.g, UseVertexMask)            // 1 on leaf materials; VC.g on single-material meshes
WPO         = WPO_Bend + Flutter * FlutterMask
```

* The `(T*5.1, T*8.3)`, `(T*4.3, T*7.1)`, `(T*6.2)` rad/s triple gives 0.7–1.3 Hz leaf shimmer with three decorrelated
  axes; roughly 1–3 cm of leaf-tip flutter in a normal breeze (`WindStrength ≈ 0.6`, `Gust ≈ 0.4`) and up to about
  8–10 cm on a 12 m broadleaf at a full gust (`Gust = 1`, `WindStrength ≈ 1.0`).
* Because `Seed` includes `dot(LocalPos, …)`, individual leaf cards and needle clusters move out of phase while vertices of
  one card stay nearly in phase (coherent card, no torn leaves). `VertexColor.b * 2π` adds card-level randomness for
  procedural meshes and is a harmless full turn on all-white colours.
* Frequencies above ~2 Hz (12 rad/s) look like buzzing and smear under TSR — stay in the range above.
* Conifers: `FlutterScale ≈ 0.003–0.004` (needles/fronds move less), broadleaf/birch: `0.006–0.007`; shrubs `0.012–0.015`.

### 5.6 Grass bend + player push (single material, no bark/foliage split)

Grass blades/cards need a much larger bend than wood (they lie over), a downwind travelling wave so gusts visibly roll
across a meadow, and the player push. Parameters: `RefHeightCm` (clump height, local cm), `GrassBend`.

```
LocalPos  = instance-space vertex position, cm
OriginAbs = instance origin in absolute world space, cm

H         = saturate(LocalPos.z / max(RefHeightCm, 1))
BendMask  = lerp(H*H, VertexColor.r, UseVertexMask)
WDir      = WindVec.xy / max(WindStrength, 1e-3)
Perp      = (-WDir.y, WDir.x)

// Per-clump random phase from the origin + a downwind travelling wave (wavelength 2*pi/0.0012 ≈ 52 m)
Rand      = frac(sin(dot(OriginAbs.xy, (0.0137, 0.0211))) * 43758.5453)
Phase     = Rand * 6.2831853 + dot(OriginAbs.xy, WDir) * 0.0012

Wobble    = 0.55 * sin(WindTime * 1.9 + Phase)
          + 0.25 * sin(WindTime * 3.3 + Phase * 1.6 + 0.8)
          + 0.20 * sin(WindTime * 4.7 + Phase * 2.3 + 2.1)                 // -1..1, three blended gust-wave frequencies
BendFactor= 0.35 + 0.80 * (0.5 + 0.5 * Wobble)                             // 0.35..1.15, mean 0.75, always leaning downwind
Side      = 0.18 * sin(WindTime * 2.6 + Phase * 0.7)

TopCm     = RefHeightCm * GrassBend * BendFactor * WindStrength
OffsetXY  = TopCm * (WDir + Perp * Side) * BendMask

// Player push: 3D distance from the player capsule centre to the clump's mid height, smooth falloff, away from the player
ClumpMid  = OriginAbs + (0, 0, RefHeightCm * 0.5)
Dist      = distance(ClumpMid, PlayerPos)
PushFade  = saturate(1 - Dist / max(PushRadius, 1))
PushFade  = PushFade * PushFade * (3 - 2 * PushFade)                       // 1 at the player, 0 slope at PushRadius
ToClump   = OriginAbs.xy - PlayerPos.xy
PushDir   = ToClump / max(length(ToClump), 1.0)                            // safe when the player is exactly above the clump
OffsetXY += PushDir * (RefHeightCm * 0.60 * PushFade * PushStrength * BendMask)

// Arc-preserving droop (optional but recommended): a bent blade loses a little height instead of stretching
ArcDropCm = -0.5 * dot(OffsetXY, OffsetXY) / max(LocalPos.z, 0.25 * RefHeightCm)
WPO       = (OffsetXY.x, OffsetXY.y, clamp(ArcDropCm, -0.35 * RefHeightCm, 0))
```

* Push reference: `PushRadius = 190 cm`, `PushStrength = 0.85`. The player capsule centre sits ~90 cm above the ground,
  so a 30 cm clump has `Dist ≈ sqrt(horizontal² + 65²)` → grass is pushed out to ≈ 178 cm horizontal, at the feet the tip
  moves `0.60 × 0.85 = 51 %` of the clump height away from the player. Walk-throughs part the grass smoothly, and it
  springs back through the `PushFade` smoothstep as the player leaves.
* Push is additive to the wind, so grass still parts when `WindStrength = 0` (`ExoWind 0 0`).
* Before any local player has been observed `PlayerPos = (0, 0, -1000000)` → `Dist` is huge → `PushFade = 0`; no phantom
  push around the world origin.
* `GrassBend` per species: meadow 0.55, tall 0.45, dry 0.60.
* Two-sided masked cards work normally; WPO is applied before rasterisation and does not affect the opacity mask.

### 5.7 Amplitude guidance (fill these into the species MIs)

`SwayScale`/`FlutterScale`/`GrassBend` are fractions of mesh height; the "top at W=1" columns are `RefHeight × scale` in world cm
(`Along` can add +10 % on top of that, and `W = 1.5` override multiplies by 1.5).

| Species group | Typical RefHeightCm | SwayScale | Top move at W=1 (example) | FlutterScale | Flutter at W=1, Gust=1 (example) | MaxWPO (cm) |
|---|---|---|---|---|---|---|
| Spruce / Fir / Pine (stiff conifer) | 1200–1800 | 0.016 | 19–29 cm | 0.0035 | 4–6 cm | 60 |
| Birch (flexible) | 1000–1400 | 0.028 | 28–39 cm | 0.007 | 7–10 cm | 60 |
| Oak / Beech (broadleaf) | 1100–1600 | 0.021 | 23–34 cm | 0.006 | 7–10 cm | 60 |
| Shrubs (low / thicket / tall / broad) | 60–180 | 0.035 | 2–6 cm | 0.014 | 1–2.5 cm | 35 |
| GrassMeadow / GrassDry | 30–55 | GrassBend 0.55 / 0.60 | 17–33 cm (tip) | — | — | 45 |
| GrassTall | 60–110 | GrassBend 0.45 | 27–50 cm (tip) | — | — | 55 |

Interpretation: at the natural mean `WindStrength ≈ 0.6` a 12 m tree crown moves 6–14 cm, a 12 m broadleaf crown
6–15 cm, a 1.2 m shrub ≈ 1–2 cm, 40 cm grass ≈ 5–17 cm, and at a `Gust = 1` peak the leaf flutter reaches ±3–8 cm on
trees. Combined with `ExoWind 90 1.5` you should be able to see all channels clearly but nothing should look torn or
folded. Set `MaxWorldPositionOffsetDisplacement` to roughly 1.5–2× the largest single-channel displacement for the
material (it pads bounds so canopy tips are not culled at the screen edge, and clamps runaway values).

### 5.8 Reference Custom HLSL (copy-paste, vertex shader Custom node)

All snippets use only accessors that exist for both vertex and pixel `Parameters` in UE 5.9
(`Engine/Shaders/Private/MaterialTemplate.ush`): `GetPositionInstanceSpace(Parameters)`, `GetWorldPosition(Parameters)`,
`GetObjectWorldPosition(Parameters)` (instance origin for instanced meshes), `WSSubtractDemote(A, B)`, `MakeWSVector(x, y, z)`,
`Parameters.VertexColor`. That keeps the Custom node valid if the compiler also instantiates it outside the base vertex shader
(e.g. pixel-shader WPO paths). The exact per-instance behaviour of `GetObjectWorldPosition` is defined in the vertex shader,
which is where HISM base-pass, shadow-depth and velocity passes evaluate WPO; the node is intended for the WPO pin only.
Inputs are graph pins wired from `CollectionParameter` nodes and scalar parameters; output type `float3`.

**A. Tree / shrub bend** — Custom node inputs: `WindVec(float3), WindStrength(float), Gust(float), WindTime(float),
RefHeightCm(float), SwayScale(float), UseVertexMask(float)`; set the vertex-colour pin with the `VertexColor` node.

```hlsl
float3 LocalPos  = GetPositionInstanceSpace(Parameters);
float3 OriginAbs = WSSubtractDemote(GetObjectWorldPosition(Parameters), MakeWSVector(0.0f, 0.0f, 0.0f));
float3 VC        = Parameters.VertexColor.rgb;

float  H         = saturate(LocalPos.z / max(RefHeightCm, 1.0f));
float  BendMask  = lerp(H * H, VC.r, UseVertexMask);
float2 WDir      = WindVec.xy / max(WindStrength, 1e-3f);
float2 Perp      = float2(-WDir.y, WDir.x);

float  Phase     = dot(OriginAbs.xy, float2(0.0137f, 0.0211f));            // radians, identical for detailed & low LOD
float  Along     = 0.78f + 0.22f * sin(WindTime * 0.90f + Phase) + 0.10f * sin(WindTime * 1.70f + Phase * 1.7f + 1.3f);
float  Cross     = 0.16f * sin(WindTime * 0.63f + Phase * 0.6f + 0.7f) * (0.4f + 0.6f * Gust);
float  TopCm     = RefHeightCm * SwayScale * WindStrength * BendMask;
float2 OffsetXY  = TopCm * (WDir * Along + Perp * Cross);
return float3(OffsetXY, 0.0f);
```

**B. Foliage flutter** — Custom node inputs as A minus `SwayScale`, plus `FlutterScale(float)`, `FoliageSlot(float)`,
`UseVertexMask(float)`, `BendWPO(float3)` (the output of A); output `float3 WPO = BendWPO + Flutter * FoliageMask`.
The `Seed` uses the same `Phase` expression as A.

```hlsl
float3 LocalPos  = GetPositionInstanceSpace(Parameters);
float3 OriginAbs = WSSubtractDemote(GetObjectWorldPosition(Parameters), MakeWSVector(0.0f, 0.0f, 0.0f));
float3 VC        = Parameters.VertexColor.rgb;

float2 WDir      = WindVec.xy / max(WindStrength, 1e-3f);
float  Phase     = dot(OriginAbs.xy, float2(0.0137f, 0.0211f));            // must match the bend
float  Seed      = dot(LocalPos, float3(0.0110f, 0.0130f, 0.0170f)) + Phase + VC.b * 6.2831853f;
float  T         = WindTime;

float3 F;
F.x = sin(T * 5.1f + Seed)               + 0.5f * sin(T * 8.3f + Seed * 1.7f + 1.1f);
F.y = sin(T * 4.3f + Seed * 1.3f + 2.0f) + 0.5f * sin(T * 7.1f + Seed * 0.7f + 0.4f);
F.z = 0.6f * sin(T * 6.2f + Seed * 2.1f + 0.9f);
F  /= 1.5f;

float  Turbulence = 0.35f + 0.65f * Gust;
float  FlutterCm  = RefHeightCm * FlutterScale * WindStrength * Turbulence;
float3 Flutter    = F * FlutterCm + float3(WDir, 0.0f) * (FlutterCm * 0.75f * (0.6f + 0.4f * sin(T * 2.3f + Seed)));
float  FoliageMask= lerp(FoliageSlot, VC.g, UseVertexMask);

return BendWPO + Flutter * FoliageMask;
```

Single-material procedural trees can use one Custom node combining A and B (`return Bend + Flutter * lerp(FoliageSlot, VC.g, UseVertexMask);`
with `FoliageSlot = 1`, `UseVertexMask = 1`). Two-material trees use A in the bark material and A+B in the foliage material with
identical `RefHeightCm` and `SwayScale`.

**C. Grass bend + player push** — Custom node inputs: `WindVec(float3), WindStrength(float), Gust(float), WindTime(float),
PlayerPos(float3), PushRadius(float), PushStrength(float), RefHeightCm(float), GrassBend(float), UseVertexMask(float)`.

```hlsl
float3 LocalPos  = GetPositionInstanceSpace(Parameters);
float3 OriginAbs = WSSubtractDemote(GetObjectWorldPosition(Parameters), MakeWSVector(0.0f, 0.0f, 0.0f));
float3 VC        = Parameters.VertexColor.rgb;

float  H         = saturate(LocalPos.z / max(RefHeightCm, 1.0f));
float  BendMask  = lerp(H * H, VC.r, UseVertexMask);
float2 WDir      = WindVec.xy / max(WindStrength, 1e-3f);
float2 Perp      = float2(-WDir.y, WDir.x);

float  Rand      = frac(sin(dot(OriginAbs.xy, float2(0.0137f, 0.0211f))) * 43758.5453f);
float  Phase     = Rand * 6.2831853f + dot(OriginAbs.xy, WDir) * 0.0012f;   // per clump + downwind travelling wave

float  Wobble    = 0.55f * sin(WindTime * 1.9f + Phase)
                 + 0.25f * sin(WindTime * 3.3f + Phase * 1.6f + 0.8f)
                 + 0.20f * sin(WindTime * 4.7f + Phase * 2.3f + 2.1f);
float  BendFactor= 0.35f + 0.80f * (0.5f + 0.5f * Wobble);                  // 0.35..1.15, mean 0.75
float  Side      = 0.18f * sin(WindTime * 2.6f + Phase * 0.7f);

float  TopCm     = RefHeightCm * GrassBend * BendFactor * WindStrength;
float2 OffsetXY  = TopCm * (WDir + Perp * Side) * BendMask;

float3 ClumpMid  = OriginAbs + float3(0.0f, 0.0f, RefHeightCm * 0.5f);
float  Dist      = distance(ClumpMid, PlayerPos);
float  PushFade  = saturate(1.0f - Dist / max(PushRadius, 1.0f));
PushFade         = PushFade * PushFade * (3.0f - 2.0f * PushFade);
float2 ToClump   = OriginAbs.xy - PlayerPos.xy;
float2 PushDir   = ToClump / max(length(ToClump), 1.0f);
OffsetXY        += PushDir * (RefHeightCm * 0.60f * PushFade * PushStrength * BendMask);

float  ArcDropCm = -0.5f * dot(OffsetXY, OffsetXY) / max(LocalPos.z, 0.25f * RefHeightCm);
return float3(OffsetXY, clamp(ArcDropCm, -0.35f * RefHeightCm, 0.0f));
```

**D. Pure node-graph fallback** (if a Custom node is not preferred): every helper above has a node equivalent —
`Local Position` (Local Origin = *Instance*) → `ComponentMask` for `H`; `Object Position` / `World Position` (or the
`PerInstanceRandom` node only for non-LOD-critical jitter); `CollectionParameter` nodes for the 7 MPC values;
`Sine` + `Multiply`/`Add` for the wave sums; `Length`, `Normalize` (guard with `max(len, 1)`), `Saturate`, `Lerp`,
`VertexColor`. The mathematical result must be identical to A/B/C; the Custom node is simply shorter and keeps bend and
flutter in sync between materials.

### 5.9 Engine/material settings that matter

* **Culling bounds / clamp:** set `MaxWorldPositionOffsetDisplacement` (Material Details → World Position Offset) to the
  per-material value from Table §5.7 (trees 60, shrubs 35, grass 45–55). `0` means "no clamp **and no bounds extension**":
  swaying canopy tips near the screen edge can be culled with a visible pop. Non-zero values also clamp each axis, so do
  not set it below the largest displacement you expect at `ExoWind 90 1.5`.
* **Velocity / TSR / motion blur:** opaque WPO is re-evaluated in the velocity pass automatically, so motion vectors stay
  correct. Keep displacements moderate (tens of cm) and avoid high flutter frequencies; both prevent TSR ghosting. Motion
  blur is disabled in the project post-process, nothing to do there.
* **Two-sided / masked leaf cards:** unchanged — WPO runs before rasterisation; `Two Sided` and `Masked` blend modes are
  required for flat leaf/grass cards (and let shadows match).
* **HISM / LODs:** the world actor (`AExoVegetationWorldActor`) uses separate detailed and low HISM components per
  species/variant. Use the same material function and the same `RefHeightCm`/scale parameters on both LODs and derive phases
  from the instance origin so dithered LOD transitions cross-fade two identical poses. Far LODs may drop flutter
  (`FlutterScale = 0` MI) to save vertex ALU without visible popping at distance.
* **No Material `Time` node, no SceneColor/SceneDepth/PDO** in the WPO path. WPO only reads MPC uniforms, vertex attributes
  and scalar parameters — no texture samples, so the cost is a few dozen ALU ops per vertex in base pass, shadow depth and
  velocity passes.
* **MPC vs Material Instances:** all wind data travels through one collection instance per world (7 uniforms, updated
  from one place per frame); never drive wind from per-instance MIDs or per-tick component updates.
* **Nanite:** vegetation HISM meshes are regular static meshes, not Nanite. If a future mesh enables Nanite, WPO still
  works but is evaluated per cluster (and `MaxWorldPositionOffsetDisplacement` becomes mandatory); keep vegetation
  non-Nanite for Stage 2.
* **Scalability:** wind cost is per-vertex WPO on visible instances; the existing grass/tree far cull distances bound the
  instance count. There is no CPU cost beyond one `Tick` (≈ 10 sin + 15 hash ops) and 7 parameter sets per frame, even
  with tens of thousands of instances.

---

## 6. Rubbery-motion checklist (review these on screen)

- [ ] **Roots pinned:** at `ExoWind 90 1.5` no trunk base, shrub base or grass root ring leaves the ground; canopy moves,
      root vertices do not (BendMask = 0 at `localZ = 0`).
- [ ] **Trees lean, not wobble symmetrically:** crowns sit downwind in a steady breeze (`ExoWind 40 1.0`) and flex more
      during gusts; they never swing far upwind of vertical.
- [ ] **Trunks bend, not shear:** displacement grows quadratically with height (`H^2`); the trunk curves smoothly, the
      whole upper part moves together, no S-shaped kink.
- [ ] **No leaf/trunk separation:** bark and leaf slots of the same mesh use the identical bend (compare silhouette at
      `ExoWind 90 1.5`); branches stay attached to the trunk.
- [ ] **Flutter is fast but small:** at `ExoWind 40 0.35` leaves barely shimmer; at `ExoWind 40 1.2` they visibly flutter
      without the crown looking like it is boiling or vibrating.
- [ ] **Flutter is local:** only leaf vertices move quickly; no large wood vertices use the flutter term.
- [ ] **Grass waves roll:** a single gust peak travels across a meadow as a wave band, not all clumps at once, and not as
      a static lean with random jitter.
- [ ] **Grass at rest just leans:** between gusts grass relaxes towards upright (`BendFactor` minimum 0.35, never
      negative/upwind swing).
- [ ] **Player push:** walking through grass parts it ahead of the capsule out to ~1.8 m, with no push through walls of
      elevation (3D distance uses `RefHeightCm * 0.5`), no push when `PlayerPos` is the no-player sentinel, and a smooth
      return (no snap) when the player leaves the radius. Stand still in grass: clumps around the feet stay parted.
- [ ] **No LOD pop in phase:** watch a tree at the detailed/low switch distance while `ExoWind 90 1.2`: the pose is the
      same before and after the cross-fade (origin-based phase), not a jump to a different sway angle.
- [ ] **Override behaves as documented:** `ExoWind 135 1.0` freezes direction at 135° and amplitude at 1.0, `Gust` becomes
      0 (flutter drops to 0.35×); `ExoWind clear` resumes seamlessly from the current natural state.
- [ ] **Nothing moves that shouldn't:** rocks, soil, logs, felled trees, stumps and tree actors (non-vegetation materials)
      do not read the MPC; placement does not jitter; collision stays where the visual base is.

---

## 7. Verification / debug quick reference

| Check | How |
|---|---|
| Subsystem running | `ExoWind` in console (or log line `ExoWind: initialized for world seed N (...)`) |
| MPC found / parameters valid | Log: `ExoWind: material parameter collection loaded (...)`; a missing/mistyped parameter logs one `Warning` naming it |
| Model ranges | `ExoWind` repeatedly: `strength` 0.22..0.55, `gust` 0..1, `effective` = `strength + 0.55 × gust` in 0.25..1.1 (natural), `speed` = `effective × 14` m/s |
| Determinism | Two worlds with the same seed show the same `ExoWind` values at the same `time`; calling `InitializeForWorld(Seed)` restarts `time` at 0 |
| Override | `ExoWind 90 1.5`, `ExoWind 0.35`, `ExoWind clear`; `HasOverride()` / state as in §3 |
| Missing MPC tolerance | With `Content/Vegetation/MPC_ExoWind` absent: one warning, no crash, wind still updates in `ExoWind`; log success once the asset appears (≤ 2 s later) |
| Material reads | In PIE, watch a tree/grass MI at `ExoWind 90 1.5` then `ExoWind 0 0` (grass should stand unless the player is inside it) |
| Player push | Walk through grass at `ExoWind 0 0` (calm override) — push must still work; teleport far away and confirm LastPlayerPosition is replaced on the next tick (push follows the pawn, never lags behind after a teleport) |

---

## 8. Caveats and known limits

* **`InitializeForWorld` is required for engine ticking.** `IsTickable()` is `bInitializedForWorld`; if the world manager
  never calls `InitializeForWorld`, `Tick` is never invoked by the engine and materials keep the MPC defaults (static
  wind). `Tick` lazy-initialises from `UExoWorldSettings::WorldSeed` only when called directly (tests/tools). Clients must
  call it too — the wind is not replicated (each machine simulates the same deterministic wind from the replicated seed).
* **No time-of-day coupling.** `AExoWorldEnvironment::SetTimeOfDay` is cosmetic and nothing feeds it back; "calm nights"
  are represented by the seeded slow lulls of `Strength`. If a day/night wind bias is wanted later, it needs an explicit
  time-of-day source on the server.
* **Gust pulses are stateless.** Only the newest 5 pulses are evaluated (older tails are < 1e-3); the 16 s cutoff and the
  32-bit pulse index mean the model is defined for any elapsed time in practice (2^32 pulses ≈ 800 years).
* **Float time in materials.** `WindTime` is a 32-bit float carrying the elapsed seconds of the wind clock; phase
  multipliers in materials are ≤ ~8 rad/s, so precision stays fine for multi-hour sessions (~0.001 s resolution at
  10 000 s → ~0.008 rad). Long-running dedicated/standalone sessions are unaffected on the CPU side (double clock).
* **Player position is the local pawn, not a replicated entity.** Remote players do not push grass; on a listen host the
  host's pawn is used. Before the first pawn/camera exists `PlayerPos = (0, 0, -1000000)` (no push anywhere).
* **Override is local and non-persistent.** It is not replicated, not saved, and is cleared by `InitializeForWorld`
  (world regenerate). `Gust = 0` while overridden, so flutter runs at its baseline 0.35 turbulence factor.
* **MPC parameters are matched by name and type at runtime.** A renamed or mistyped parameter in the asset is reported
  once in the log and skipped; nothing crashes, but that channel is missing in materials (e.g. a scalar `WindDir` makes
  every direction-dependent bend zero).
* **Materials are owned by Agent 6.** The formulas in §5 are the recommended implementation; deviations are fine as long
  as the MPC contract in §4 and the coherence rules in §5.1 (shared bend, origin-based phase, amplitude limits) are kept.

---

## 9. Stage 2.5 round 3 addendum — slow natural WPO, near-only animation, Nanite broadleaf, Frostscape mapping

User feedback after the Frostscape integration: tree/grass shaking (especially conifers) was too fast and sharp,
only the conifers visibly animated (broadleaf Nanite trees showed no wind at all), and animation should run only on
near grass and near tree foliage to save FPS. This addendum updates the material-side formulas (§5.4 / §5.8) for
the Stage 2.5 masters `M_ExoTreeBark`, `M_ExoTreeFoliage`, `M_ExoGrass` and documents the Frostscape bridge values.
The `MPC_ExoWind` contract (§4) and the deterministic wind model (§3) are **unchanged**; all WPO is still a pure
function of `WindTime` and the wind state (no per-frame randomness, frame-rate independent, identical on both LODs
because the phase comes from instance / world position and `WindTime`, not from frame count).

### 9.1 `MPC_ExoWind` → Frostscape `MPC_GlobalWind` mapping (`UExoWindSubsystem::PushToFrostscapeWindCollection`)

| `MPC_GlobalWind` scalar | before | after (round 3) | effect |
|---|---|---|---|
| `Wind Speed` | `0.22 + 0.16·Eff` (0.30 typical) | **`0.06 + 0.05·Eff`** (0.085 typical, 0.06..0.135) | Pivot Painter phase speed ~3.5× slower: slow bough / grass sway instead of twitching |
| `Wind Strength` | `clamp(Eff·5, 0, 12)` (2.5 typical, 7.5 max) | **`clamp(1.2 + 2.2·Eff, 0.5, 4.5)`** (2.3 typical, 4.5 max) | gentler displacement, smooth rise with EffectiveStrength |
| `Wind Noise` | 5.0 | **4.0** | broader noise cells → coherent movement |
| `Wind Tiling` | 0.5 | **0.85** | broader spatial tiling → waves instead of local jitter |
| `Wind Direction` | `DirectionDegrees` | `DirectionDegrees` (unchanged) | wind direction in degrees |
| `MPC_Season.WinterAmount` | 0.0 | 0.0 (unchanged) | snow slots stay off |

`Eff = State.EffectiveStrength` (0..1.5, typical 0.45..0.75). The mapping drives the Frostscape **native** Pivot
Painter 2.0 materials on `SM_Hemlock_A..F` (conifers), `SM_Bush_*` / `SM_Fern_*` (shrubs) and `SM_Grass_A/B`
(grass in the manifest). The pack content is read-only, so its motion is calmed **globally** through this mapping
and cannot be camera-distance-faded from our materials; our own masters below fade WPO to zero with distance.

### 9.2 New WPO formulas (`M_ExoTreeBark`, `M_ExoTreeFoliage`, `M_ExoGrass`)

Common definitions (all frequencies ≤ ~0.15 Hz for sway and ≤ ~1 Hz for leaf/blade flutter — no >2 Hz jitter, no raw
`sin × WindStrength` amplitude snapping):

```hlsl
windN  = saturate(WindStrength);                 // 0..1 (EffectiveStrength 0..1.5 clamped)
gustN  = smoothstep(0.0, 1.0, Gust);             // smooth slow gust envelope (already 0.35–2.6 s attack/decay)
omega  = 0.55 * SwayFrequencyScale;              // rad/s -> 0.0875 Hz main sway (1.73x harmonic -> 0.15 Hz)
camDist = distance(WorldPos, CameraPositionWS);
fade   = 1.0 - smoothstep(WindFadeStartCm, WindFadeEndCm, camDist);   // near-only animation, smooth, no pop
```

**Tree foliage (`HLSL_FOLIAGE_WPO`)** — slow travelling crown sway + gentle flutter:

```hlsl
w     = saturate(max(VC.r, LocalPos.z / HeightCm));        // sway weight (vertex mask, height fallback)
swayW = pow(w, 1.6);
bp    = WindTime*omega - dot(WorldPos.xy, dir)*0.0016 + LocalPos.z*0.0006 + Rand*2π;   // wave travels along wind
swayA = sin(bp) + 0.30*sin(bp*1.73 + 1.3);                 // 0.088 Hz + 0.15 Hz
swayB = sin(bp*0.83 + 2.1);                                // cross sway 0.073 Hz
amp   = SwayAmplitudeCm * (0.30 + 0.70*windN) * (0.72 + 0.38*gustN);
off   = dir*(amp*swayW*swayA) + perp*(amp*0.35*swayW*swayB);

fw    = VC.g > 0.02 ? saturate(VC.g) : saturate(LocalPos.z / HeightCm);   // flutter mask (robust fallback)
fl    = FlutterAmplitudeCm * (0.55 + 0.45*windN) * (0.35 + 0.65*gustN) * fw;
fp    = WindTime*(FlutterFrequency*SwayFrequencyScale) + phase*3 + dot(LocalPos.xy, (0.012, 0.007)) + LocalPos.z*0.015;
off  += dir*(fl*0.70*(sin(fp) + 0.35*sin(fp*1.37 + 1.1))) + perp*(fl*0.55*sin(fp*0.83 + 2.3));
WPO   = float3(off.xy, 0) * fade;
```

**Tree bark (`HLSL_BARK_WPO`)** — small lean, same wave/phase as foliage, quadratic cantilever profile, no flutter:

```hlsl
w = saturate(max(VC.r, LocalPos.z / HeightCm)); swayW = w*w;
off = dir*(amp*swayW*swayA) + perp*(amp*0.30*swayW*swayB);   // amp as above, SwayAmplitudeCm = 3.2–5.5 cm
WPO = float3(off.xy, 0) * fade;
```

**Grass (`HLSL_GRASS_WPO`)** — rolling meadow wave + soft cross sway + subtle flutter + player push:

```hlsl
w     = saturate(max(VC.r, LocalPos.z / HeightCm)); bendW = pow(w, 1.7);
omegaW = 0.80 * SwayFrequencyScale;                          // 0.127 Hz wave
wavePhase = WindTime*omegaW - dot(WorldPos.xy, dir)*0.0062 + Rand*2π*0.35;   // ~10 m wavelength, rolls along wind
wave  = 0.5 + 0.5*sin(wavePhase + 0.6*sin(wavePhase*0.5 + randPhase));
amp   = BendAmplitudeCm * (0.35 + 0.65*windN) * (0.65 + 0.35*gustN);
off   = dir*(amp*bendW*(0.55 + 0.45*wave)) + perp*(amp*0.15*bendW*sin(WindTime*omegaW*0.85 + ...));
fl    = FlutterAmplitudeCm * (0.50 + 0.50*windN) * (0.40 + 0.60*gustN) * w;
off  += dir*(fl*0.75*sin(fp)) + perp*(fl*0.45*sin(fp*0.83 + 1.7));            // FlutterFrequency 3.4–3.6 rad/s ≈ 0.55 Hz
// player push (radial away from PlayerPos, smooth falloff, radius/strength unchanged from MPC_ExoWind)
push  = pw * PlayerPushStrength * 24.0 * pow(w, 1.5); off += pdir * push;
drop  = 0.28 * length(off) * w;                                               // keeps blade length
WPO   = float3(off.xy, -drop) * fade;
```

**New parameters (all three masters; per-MI overrides in `build_all_mis`)**

| Parameter | Bark def. | Foliage def. | Grass def. | Meaning |
|---|---|---|---|---|
| `WindFadeStartCm` | 4000 | 4000 | 1100 | full WPO inside this camera distance |
| `WindFadeEndCm` | 10000 | 10000 | 3400 | WPO fades to zero here (smoothstep over 60 m trees / 23 m grass) |
| `SwayFrequencyScale` | 1.0 | 1.0 | 1.0 | multiplies all WPO angular frequencies (0.5 = half speed) |

**MI wind values (max strong-gust amplitudes; typical breeze is ~0.45× of the max):**

| MI family | `SwayAmplitudeCm` / `BendAmplitudeCm` | `FlutterAmplitudeCm` | `FlutterFrequency` (rad/s) | `WindFadeStartCm` / `WindFadeEndCm` |
|---|---|---|---|---|
| `MI_Foliage_{spruce,fir,pine}` | 14 / 13 / 15 | 1.7 / 1.7 / 1.9 | 2.8 / 2.8 / 3.0 | 4000 / 10000 |
| `MI_Foliage_{birch,oak,beech}` | 18 / 19 / 18 | 1.9 / 2.0 / 2.0 | 3.4 / 3.8 / 3.6 | 4000 / 10000 |
| `MI_Bark_{spruce,fir,pine}` | 3.8 / 3.4 / 3.8 | — | — | 4000 / 10000 |
| `MI_Bark_{birch,oak,beech}` | 2.6 / 4.5 / 3.8 | — | — | 4000 / 10000 |
| `MI_Foliage_shrub_*` | 6–11 | 1.2–1.5 | 3.0–3.2 | 2500 / 8500 |
| `MI_Bark_shrub` | 1.5 | — | — | 2500 / 8500 |
| `MI_CutWood`, `MI_VegetationDebris` | 0 | — | — | (unchanged) |
| `MI_Grass_grass_{meadow,tall,dry}` | 19 / 26 / 20 | 2.0 / 2.2 / 2.0 | 3.6 / 3.4 / 3.6 | 1100 / 3400 |

Resulting motion (worst-case peak when sway components align; a typical breeze `EffectiveStrength ≈ 0.5`,
`Gust ≈ 0.15` is ~0.45× of the strong-gust amplitude): crown tip sway ≈ 8–12 cm typical, 19–27 cm in a strong
gust (`EffectiveStrength` 1.0, `Gust` 1.0) for the 15–25 m trees, 19–22 cm worst case for the conifer fallbacks;
leaf flutter ≤ ~1 cm typical, 2.5–3.0 cm at strong gust; bark lean ≈ 1.6–2.4 cm typical, 3.7–6.4 cm strong gust;
shrub sway 4–7 cm typical / 8.6–15.7 cm strong gust; grass tip bend ≈ 10–14 cm typical, 22–30 cm strong gust;
player push unchanged at ≤ ~20 cm. Beyond 100 m (trees) / 34 m (grass) / 85 m (shrubs) WPO is exactly zero →
far HISM / Nanite trees and far grass are static (the vertex shader still evaluates the material WPO, but the
displacement is 0 so there is no vertex movement or shadow-cascade churn).

### 9.3 Broadleaf Nanite WPO — root cause and fix

* Root cause (runtime log `Saved/Logs` / QA log): `LogMaterial: Warning: Material /Game/Materials/Vegetation/MI_Bark_birch.MI_Bark_birch missing usage flag Nanite! Default Material will be used in game.` (same for `MI_Foliage_birch`, `MI_Bark/Foliage_oak`, `MI_Bark/Foliage_beech`). The Stage 2.5 round-2 Nanite switch enabled Nanite on `SM_Tree_{birch,oak,beech}_{0,1,lod}`, but the masters did not have `bUsedWithNanite`, so on those meshes the engine substituted the default material — the foliage WPO never ran (and neither did our textures/shading on the Nanite path).
* Fix in `import_vegetation_assets.py`: `_prep_master(..., used_with_nanite=True)` on `M_ExoTreeBark` and `M_ExoTreeFoliage` (false on `M_ExoGrass`); both masters also set `always_evaluate_world_position_offset = True` and `max_world_position_offset_displacement = 12 / 45 cm` (grass 65 cm) so WPO is always evaluated and the culling / Nanite bounds include the sway; `LocalZ / HeightCm` and `VC.g` fallbacks guarantee movement even if vertex colours were ever lost. `verify_vegetation_assets.py` checks `used_with_nanite` on all three masters.
* Vertex-colour masks (`COLOR_0`) import correctly on the Nanite meshes (`SM_Tree_oak_0` bark R 0–1 / G 0–0.5 / B 0.6–0.99, foliage R 0.72–1 / G 0.79–1 / B 0.62–0.95), so the masks work once the Nanite material permutation is used.

### 9.4 Round 4 — Frostscape Pivot Painter 2.0 wind frozen, grass moved to our procedural clumps

After round 3 the user still saw fast twitching: conifers jerked with the **trunk** ("as if being chopped") and the
grass (Frostscape `SM_Grass_A/B` + native `MI_Grass_A/B`) jerked too. Both come from the read-only Frostscape
pack's Pivot Painter 2.0 wind driven by `MPC_GlobalWind`.

**What the pack's graph actually does** (read-only dump via `MaterialEditingLibrary.get_material_function_expressions`,
logs `Saved/Logs/ExoWorld_probe_frost_graph*.log`): `M_Foliage` → `MF_PivotPaint2_Wind` → four `MF_WindLevel` calls
(PP2 hierarchy levels 1–4, textures `T_<mesh>_PP_Index` / `_PP_Xext`) + `MF_WindGust`.
* `Wind Strength` (MPC) × per-level constants `0.05 / 0.1 / 0.1 / 0.1` × `Local Wind Strength 1..4` (1.0) → rotation
  angles (rad) applied around the PP2 pivots with `RotateAboutAxis` — i.e. it rotates the **whole mesh hierarchy
  including the trunk**; at Strength 2.3 a 20 m hemlock tips by metres.
* `Wind Speed`, `Wind Tiling`, `Wind Direction` feed `MF_WindGust` (time × speed drives the rotating gust direction /
  noise UV scroll); `Wind Noise`, `Stiffness 1..4` (2.0) set turbulence amplitude/damping.
So no reasonable `MPC_GlobalWind` setting yields a slow natural sway of our hemlock hierarchy — the fix is to stop
the pack's WPO from running:

1. `AExoVegetationWorldActor::EnsureComponent` disables WPO on every **Frostscape-native** HISM component (manifest
   mesh path starts with `/Game/Frostscape/`): `SetEvaluateWorldPositionOffset(false)`,
   `SetEvaluateWorldPositionOffsetInRayTracing(false)`, `MarkRenderStateDirty()`; one-shot log line
   `AExoVegetationWorldActor: WPO disabled on Frostscape-native components (first: '...')`. In UE 5.9 this also
   removes the Nanite vertex-programmable-raster WPO path for those meshes. Conifers (`SM_Hemlock_A..F`), ferns
   (`SM_Fern_*`) and bushes (`SM_Bush_*`) are now **static** (calm, no trunk/crown twitching).
2. `UExoWindSubsystem::PushToFrostscapeWindCollection` is pinned to zero amplitude: `Wind Strength = 0.0`,
   `Wind Speed = 0.02 + 0.02·Eff`, `Wind Noise = 4.0`, `Wind Tiling = 0.85`, `Wind Direction = State.DirectionDegrees`
   (unchanged), `MPC_Season.WinterAmount = 0`; the log line now reads
   `ExoWind: Frostscape MPC_GlobalWind active (dir …, strength 0.00, speed …, noise 4.0, tiling 0.85)`. This freezes
   any other Frostscape-native mesh/material that might still read `MPC_GlobalWind`.
3. **Grass** in `render_manifest.json` now uses **our imported procedural clumps**
   `SM_Grass_grass_{meadow,tall,dry}_{0,1,lod}` with `M_ExoGrass` (see §9.2: rolling wave 0.127 Hz, soft flutter
   ≤ 0.57 Hz, player push, near-only fade 11→34 m). Entries: detailed `_0`, `_1`; low `_lod`; `ground_offset_cm`
   from bounds (0.0); `scale = nominal height / mesh height` (meadow 1.143 / 1.0 / 1.143, tall 1.096 / 1.0 /
   1.089, dry 1.334 / 1.0 / 1.331). Frostscape `SM_Grass_A/B` stay imported but are not in the manifest.
4. Animated wind now exists only on our materials: broadleaf Nanite trees (bark + foliage, sway 0.088–0.15 Hz,
   flutter ≤ 0.8 Hz, fade 40→100 m) and procedural grass (fade 11→34 m); Frostscape conifers/ferns/bushes are static.

**Round 4 verification (windowed, slot `QAWind4`, seed 12346, 1280×720, spawn view 40000/19900/1970, static camera):**
runtime log `Saved/Logs/stage25_wind_game_r4.log`: `ExoWind: Frostscape MPC_GlobalWind active (dir 159.0 deg,
strength 0.00, speed 0.030, noise 4.0, tiling 0.85)`; `AExoVegetationWorldActor: WPO disabled on Frostscape-native
components (first: '/Game/Frostscape/Meshes/SM_Fern_B.SM_Fern_B')…`; no material/shader/usage-flag warnings.
Same spawn view, 0.29 s interval diff (mean |ΔRGB| / share of pixels changing >8): dark tree zone incl. conifers
7.14 / 21.0 % (round 3, PP2 wind on) → **1.56 / 4.1 %** (round 4); broadleaf canopy right 16.26 / 38.1 % → 4.19 /
11.3 % (remaining motion = our slow sway); grass foreground 6.64 / 28.5 % → 6.89 / 23.9 % (slow 0.127 Hz wave +
0.54 Hz soft flutter). HUD FPS 77 (round 4) vs 65 (round 3). Screenshots: `Saved/Screenshots/WindowsEditor/
ScreenShot00002/3.png` (copies `Saved/Logs/stage25_wind_r4_frame0/1.png`), PrintWindow frames in `windqa2/`.

### 9.5 Round 5 - Frostscape-native conifers, ferns and bushes re-skinned with our calm-wind materials

User feedback after round 4: the conifers / ferns / bushes were now static and should animate with the same calm
wind as the rest of the vegetation. The pack's native materials cannot be edited (`Content/Frostscape/` is
read-only, its PP2 wind rotates the whole hierarchy), so instead the Frostscape-native meshes are **re-skinned at
runtime with material instances of our own masters** (`M_ExoTreeBark` / `M_ExoTreeFoliage`, `MPC_ExoWind`, exactly
the wind model the broadleaf trees already use). The pack's native wind stays frozen (`MPC_GlobalWind Strength =
0.0` in `UExoWindSubsystem::PushToFrostscapeWindCollection`, unchanged), and the native `Snow` slot stays native
(invisible while `MPC_Season.WinterAmount = 0`).

**1. Derived textures** (`Scripts/vegetation/make_frostscape_derived_textures.py` -> `SourceArt/Vegetation/
FrostscapeDerived/*.png`, 2048x2048, 10 files / 39.3 MB, imported to `/Game/Textures/Vegetation/Frostscape/`).
The read-only pack stores foliage PBR as `T_<set>_Basecolor` (RGB only) + `T_<set>_ORSSA` (R occlusion mask,
G roughness, B thin detail, A opacity mask); our masters expect one RGBA base texture (`BaseColorTex.a` =
opacity mask), a normal map and one ARM texture. The script (re)builds the derived PNGs from one-off PNG exports
of the pack's 4K textures (`unreal.TextureExporterPNG`, raw exports kept only in the temp folder, not committed):

| Derived texture | Source (pack) | Channels | Import kind | Mean (0-255) |
|---|---|---|---|---|
| `T_FS_HemlockLeaves_D` | `T_HemlockLeaves_Basecolor` + `.ORSSA.A` | RGB albedo, A opacity mask | `BC_ALPHA` (sRGB, keep alpha) | RGB 16.9 / 20.0 / 6.9, A 39.8 |
| `T_FS_HemlockLeaves_N` | `T_HemlockLeaves_Normal` | RGB tangent normal (DirectX) | `N_DX` (linear, TC_NORMALMAP, no green flip) | 126.9 / 128.7 / 247.6 |
| `T_FS_HemlockLeaves_ARM` | `T_HemlockLeaves_ORSSA` | R AO, G roughness, B = 0 (unused) | `DATA` (linear) | 54.9 / 140.3 / 0 |
| `T_FS_HemlockBark_D` | `T_HemlockBark_Basecolor` | RGB albedo | `BC` (sRGB) | 101.4 / 83.0 / 62.9 |
| `T_FS_HemlockBark_N` | `T_HemlockBark_Normal` | RGB tangent normal | `N_DX` | 183.7 / 185.2 / 249.2 |
| `T_FS_HemlockBark_ARM` | `T_HemlockBark_ORM` | R AO, G roughness, B metal (=0) | `DATA` | 243.9 / 166.9 / 0 |
| `T_FS_HemlockBark_H` | `T_HemlockBark_ORM.R` | grayscale height proxy (AO cavities) | `DATA` | 243.9 |
| `T_FS_VegAtlas_D` | `T_VegAtlas_Basecolor` + `.ORSSA.A` | RGB albedo, A opacity mask (ferns + bushes) | `BC_ALPHA` | RGB 9.3 / 10.5 / 5.6, A 23.3 |
| `T_FS_VegAtlas_N` | `T_VegAtlas_Normal` | RGB tangent normal | `N_DX` | 141.4 / 140.3 / 234.7 |
| `T_FS_VegAtlas_ARM` | `T_VegAtlas_ORSSA` | R AO, G roughness, B = 0 | `DATA` | 32.9 / 215.0 / 0 |

All three meshes are 4096^2 RGBA in the pack, downscaled to 2048 (LANCZOS); the raw 4K exports (183 MB) stay out
of the repo. `verify_vegetation_assets.py` checks the 10 textures (present, sRGB for base colour, linear for
N/ARM/H, TC_NORMALMAP + flip_green_channel False for `N_DX`, `compression_no_alpha` False on `_D`).

**2. UV scale** - the pack's meshes use `UV0 * 2` on leaves/ferns/bushes and `UV0 * 5` on bark (native material
parameters). Bark is covered by the existing `M_ExoTreeBark` `BarkTileUV = (5, 5)`. `M_ExoTreeFoliage` gained a
`UVScale` vector parameter (default `(1, 1, 1)`, `HLSL_FOLIAGE_UV`: `UV0.xy * UVScale.xy`) that now feeds the
`BaseColorTex` / `NormalTex` / `ARMTex` UV inputs; the existing foliage/shrub MIs explicitly set `(1, 1, 1)`
(identical sampling to before, master stats moved 230 V / 284 -> 286 P because of the extra multiply) and the
three Frostscape leaf MIs use `(2, 2, 1)`.

**3. Five new material instances** (`import_vegetation_assets.py` -> `/Game/Materials/Vegetation/`, 24 -> 29 MIs,
total 32 with the far-grass MIs of §9.6):

| MI | Parent | Textures | Vectors | Key scalars (sway / height / flutter / fade) |
|---|---|---|---|---|
| `MI_Bark_hemlock` | `M_ExoTreeBark` | `T_FS_HemlockBark_{D,N,ARM,H}` | `BarkTileUV (5,5,1)`, tint (1.0,0.98,0.95) | Sway 4.0 cm, Height 2100, BarkDetailScale 0.8, BarkRelief 0.45, Normal 1.15, fade 4000 -> 10000 cm |
| `MI_Bark_bush` | `M_ExoTreeBark` | `T_FS_HemlockBark_{D,N,ARM,H}` | `BarkTileUV (5,5,1)`, tint (0.95,0.93,0.88) | Sway 1.5 cm, Height 190, BarkRelief 0.35, fade 2500 -> 8500 cm |
| `MI_Foliage_hemlock` | `M_ExoTreeFoliage` | `T_FS_HemlockLeaves_{D,N,ARM}` | `UVScale (2,2,1)`, SubsurfaceTint (0.86,1.05,0.55) | Sway 15 cm, Height 2100, Flutter 1.8 cm / 2.8, OpacityMask 1.0, Subsurface 0.55, AOAlbedo 0.42, Normal 1.3, InstVar 0.2, TopLight 0.12, fade 4000 -> 10000 cm |
| `MI_Foliage_fern` | `M_ExoTreeFoliage` | `T_FS_VegAtlas_{D,N,ARM}` | `UVScale (2,2,1)`, tint (1.0,1.02,0.94), SubsurfaceTint (0.95,1.08,0.45) | Sway 8 cm, Height 55, Flutter 1.4 cm / 3.2, OpacityMask 1.0, Subsurface 0.65, Normal 1.2, fade 2500 -> 8500 cm |
| `MI_Foliage_bush` | `M_ExoTreeFoliage` | `T_FS_VegAtlas_{D,N,ARM}` | `UVScale (2,2,1)`, tint (0.90,0.93,0.85), SubsurfaceTint (0.95,1.08,0.45) | Sway 10 cm, Height 185, Flutter 1.5 cm / 3.0, OpacityMask 1.0, Subsurface 0.65, Normal 1.2, fade 2500 -> 8500 cm |

Foliage sway/flutter frequencies are the same as the other foliage MIs (slow 0.09-0.15 Hz sway, flutter <= 0.8 Hz
via `SwayFrequencyScale 1.0` + `FlutterFrequency`); the wind formulas are unchanged (§9.2). `HeightCm` only
normalises `LocalZ / HeightCm`; the per-instance scale from the manifest is applied by the HISM.

**4. Runtime override** (`Source/ExoWorld/Vegetation/ExoVegetationRenderLibrary.{h,cpp}`:
`IsFrostscapeOverrideMesh(MeshPath)` + `ApplyFrostscapeMaterialOverrides(UStaticMeshComponent*)`):
* `IsFrostscapeOverrideMesh` returns true for mesh base names `SM_Hemlock*`, `SM_Fern*`, `SM_Bush*`.
* `ApplyFrostscapeMaterialOverrides` loads the MIs quietly (`LOAD_NoWarn | LOAD_Quiet`) and loops the mesh's
  static material slots by **slot name** (not index, the order differs per mesh): slots containing `snow` are
  skipped (native snow stays), `leaf*` -> `MI_Foliage_hemlock` / `MI_Foliage_fern` / `MI_Foliage_bush`,
  `bark*` / `wood*` / `stem*` / `trunk*` -> `MI_Bark_hemlock` / `MI_Bark_bush`; returns the overridden count.
  `SM_Hemlock_*` = 2 slots (Leafs + Bark), `SM_Fern_*` = 1 slot (Leafs), `SM_Bush_*` = 2 slots (Bark + Leafs);
  the Snow slot (3rd on hemlocks/bushes, 2nd on ferns) stays untouched.
* `AExoVegetationWorldActor::EnsureComponent` (after registration / `ApplyCullDistances`): for every manifest
  mesh path under `/Game/Frostscape/` it keeps `SetEvaluateWorldPositionOffsetInRayTracing(false)`; override
  meshes get the materials applied, `SetEvaluateWorldPositionOffset(true)`, `MarkRenderStateDirty()` and a
  one-shot-per-family log line; any other `/Game/Frostscape/` mesh falls back to `SetEvaluateWorldPositionOffset(false)`
  (static). HUD stats unchanged (components, instances, handles identical - only materials/WPO flags change).
* `AExoTreeActor::ApplyTreeMeshVisual` (felled / standing tree actors): after `EmptyOverrideMaterials()` on the
  manifest mesh, the same `IsFrostscapeOverrideMesh` / `ApplyFrostscapeMaterialOverrides` pair is called, so a
  felled hemlock trunk keeps `MI_Bark_hemlock` and the cut notch keeps `MI_CutWood` (notch material is assigned
  separately on the notch mesh). `MPC_GlobalWind` bridging and `PushToFrostscapeWindCollection` are unchanged
  (`strength 0.00`).
* `verify_vegetation_assets.py`: texture floor 55 -> 65, derived-texture property checks, `UVScale` added to
  `M_ExoTreeFoliage` vectors, the 5 new MIs added to the expected list (32 MIs total), wind-rule checks
  (`tree_foliage` for `MI_Foliage_hemlock`, `tree_bark` for `MI_Bark_hemlock`, `shrub_foliage` for
  `MI_Foliage_fern` / `MI_Foliage_bush`), `OpacityMaskStrength == 1.0` on the three foliage MIs and
  `.../Textures/Vegetation/Frostscape/` texture paths on all five.

**5. Verification** (import `Saved/Logs/stage25_wind_r5_import.log`, verify `Saved/Logs/stage25_wind_r5_verify.log`):
* Import: `Imported 65 vegetation textures`, `Built 32 material instances`, `Imported/finalized 40/40 meshes
  (reused imports: 40)` (9 rev4 grass glTFs of Agent I were re-imported in the earlier 14:04 run, 0 warnings),
  `DONE in 39.9s (errors=0)`. Master compiles: `M_ExoTreeBark` 212 V / 285 P / 5 samplers, `M_ExoTreeFoliage`
  230 V / 286 P / 4 samplers, `M_ExoGrass` 246 V / 306 P / 4 samplers, `M_ExoGrassFar` 158 V / 210 P / 2 samplers
  (1 pixel sample, see §9.6).
* Verify: `RESULT: PASS - all vegetation assets verified (0 warnings)`; Masters 4/4, MIs 32/32, textures 65,
  manifest 39 entries / 31 unique meshes (21 Frostscape native, all Nanite; 18 imported), 39+SM_Axe/40 imported
  meshes, Sounds 15/15. Both masters still `used_with_nanite = True`, `always_evaluate_world_position_offset =
  True`, WPO wired to MPC_ExoWind (max displacement 12 cm bark / 45 cm foliage).
* Runtime (windowed 1280x720, slot `QAFS4`, seed 12346, spawn 40000/19900/1970, static camera; log
  `Saved/Logs/stage25_wind_r5_game.log`, frames `Saved/Logs/stage25_wind_r5_frame0/1.png`):
  `ExoWind: initialized for world seed 12346 (dir 159.0 deg, strength 0.420, gust 0.143, effective 0.499)`,
  `Frostscape-native Fern mesh '/Game/Frostscape/Meshes/SM_Fern_B.SM_Fern_B' re-skinned with our calm-wind
  materials (1 slot(s), WPO on)`, `... Bush mesh '/Game/Frostscape/Meshes/SM_Bush_C.SM_Bush_C' ... (2 slot(s),
  WPO on)`, `... Hemlock mesh '/Game/Frostscape/Meshes/SM_Hemlock_D.SM_Hemlock_D' ... (2 slot(s), WPO on)`; no
  `missing usage flag`, no `LogMaterial` warnings/errors, `MPC_GlobalWind` still `strength 0.00` (0.030 speed).
* Look: A/B crops (`Saved/Logs/stage25_wind_r5_ab_forest_r4_top_r5_bottom.png`,
  `stage25_wind_r5_ab_left_r4_left_r5_right.png`): the re-skinned hemlock crowns read almost identical to the
  round-4 native Frostscape render (same needle-frond silhouette, full opacity cut-out, no black/missing-alpha
  cards, no wrong UV tiling), slightly brighter highlights (our subsurface/top-light terms) and no default/grey
  material.
* Motion (`Saved/Logs/stage25_wind_r5_diffmap_r4_top_r5_bottom.png`, `stage25_wind_r5_metrics.txt`): the F12
  diff map (crop x 240-760, y 0-340, x6 gain) shows that the left dark canopies, which were mostly black in
  round 4 (native material + WPO off), now carry thin leaf-edge outlines over the whole crown while the trunk
  stays still - slow gentle sway, no trunk rotation (round-3 PP2 twitch = whole-crown jump, 7.14 / 21.0 % in
  the centre-left zone). Same-view 0.3 s frame-pair stats (mean |dRGB| / share of pixels > 8) for the clean
  first round-5 capture (`stage25_wind_r5a_frame0/1_clean_scene.png`, 271 chunks, 93 240 grass instances, HUD
  FPS 74 vs round-4 77): canopy right 5.23 / 14.4 % (round 4: 3.86 / 11.4 %), canopy centre 1.17 / 3.0 %
  (1.39 / 3.5 %), trees left band 2.14 / 6.1 % (2.38 / 7.1 %), centre-left dark trees 1.70 / 4.5 % (1.98 /
  5.5 %), grass foreground 7.38 / 26.4 % (8.61 / 29.8 %); hemlock-zone boxes (thr > 6): left dark canopy
  1.21 / 4.6 % (1.82 / 7.0 %), hemlock crown 1.37 / 5.6 % (2.49 / 9.5 %), right-of-HUD canopy 2.05 / 7.0 %
  (1.88 / 6.1 %); F12 pair (1.3 s): hemlock-zone boxes 2.70-4.50 mean / 11.2-13.8 %, broadleaf 12.45 / 33.8 %.
  The motion stays in the same gentle order of magnitude as the already-calmed broadleaf sway (and well below
  round 3), not static and not twitchy. The final capture on the newest shared build (slot `QAFS4`, log above)
  was taken while other agents were changing world/quality settings (193 chunks, 347 trees, 56 885 grass
  instances, HUD FPS 45-56 with 2-3 concurrent editor/game processes; see caveats below): its F12 hemlock-zone
  boxes show 0.98-1.44 mean / 2.6-4.8 % (> 6), centre-left dark trees 0.84 / 1.5 % at 0.3 s and 1.28 / 2.8 %
  over the F12 pair - still gentle nonzero motion; the lower magnitude tracks the smaller scene streamed at
  that moment, not a change of the wind.

**Caveats**
* Derived textures are 2048^2 (half the pack's 4K), built once from raw PNG exports; re-running
  `make_frostscape_derived_textures.py` needs those raw exports in a `--raw` folder (not in the repo).
* `T_FS_HemlockBark_H` is an AO-based height proxy (no height map in the pack); bark relief is therefore subtle.
* Normal maps are taken as DirectX (green down), like the pack's own material expects; no flip.
* The Snow slot is intentionally left native: it does not sway and relies on `MPC_Season.WinterAmount = 0`.
* The native pack materials are now unused by the hemlock/fern/bush components, but the pack's `MPC_GlobalWind`
  bridge stays frozen at 0 so nothing else starts twitching.
* FPS comparisons across rounds are noisy because other agents changed grass meshes/density and world/quality
  settings between captures (93 240 -> 56 885 grass instances, chunks 271 -> 193, `r.Lumen.DiffuseIndirect.Allow`
  toggled, 1-3 concurrent UnrealEditor processes). Round-5 build FPS at the spawn view: 74 (first capture, vs 77
  round 4) / 45-56 (later captures under heavy machine load). The dark near-grass blades visible in the latest
  captures come from the near detailed grass (`M_ExoGrass`) under those shared quality changes: a temporary red
  tint on all `MI_Grass_*_far` changed no visible pixel in that view, so the far-grass material is not involved.

### 9.6 Static far-LOD grass material (`M_ExoGrassFar`, Stage 3.1 performance helper)

`M_ExoGrassFar` is a deliberately minimal master for the low-LOD grass HISM components: Masked, TwoSided,
Default Lit (NOT Two-Sided Foliage, no subsurface), **one** base-colour/opacity texture sample (`BaseColorTex`,
same texture as the matching near grass MI), constant roughness 0.86, metallic 0, base colour = texture RGB x
`BaseColorTint` x `lerp(1, VC.b, AOAlbedoStrength)` (`HLSL_LITE_TINT`), opacity = `lerp(1, A, OpacityMaskStrength)`
(`HLSL_OPACITY`, MIs use 0.0 = opaque), **no Normal/ARM textures, no WPO, no MPC references, no
PerInstanceRandom**. `always_evaluate_world_position_offset = False`, `used_with_nanite = False`,
`used_with_static_mesh = True`, `used_with_instanced_static_meshes = True`. Compile stats: 158 V / 210 P
instructions, 2 samplers (base texture + engine shared sampler), 1 pixel sample (near `M_ExoGrass`: 246 V /
306 P, 4 samplers, 3 pixel samples, WPO). Three MIs reuse the near grass texture/tint/opacity so far grass
matches near grass:
`/Game/Materials/Vegetation/MI_Grass_meadow_far` (`T_grass_bermuda_01_D`, tint 0.68/1.15/0.78),
`MI_Grass_tall_far` (`T_grass_medium_02_D`, tint 0.52/0.82/0.46),
`MI_Grass_dry_far` (`T_grass_medium_02_dry_D`, tint 0.95/1.05/0.68).
The runtime assignment of these MIs to the low-LOD grass components is owned by the performance pass
(`AExoVegetationWorldActor::EnsureComponent`, `bGrass && bLow`, naming convention
`MI_Grass_<meadow|tall|dry>_far`; verified in the game log: `far grass component 'grass_meadow' uses
/Game/Materials/Vegetation/MI_Grass_meadow_far...` for meadow/tall/dry). `verify_vegetation_assets.py` checks
the master (compiles, no WPO input, no MPC parameters, `used_with_nanite=False`, `used_with_static_mesh=True`,
max 1 pixel sample / 2 samplers) and that the three far MIs exist under `M_ExoGrassFar`, share BaseColorTex,
BaseColorTint and OpacityMaskStrength with their near twins and expose no wind parameters.
